package dev.nfs3hp.port;

import android.content.Context;
import android.content.SharedPreferences;
import android.media.AudioAttributes;
import android.os.Build;
import android.os.SystemClock;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.provider.Settings;
import android.util.Log;
import java.util.HashSet;
import java.util.Locale;

/** The phone's vibration: what it plays of player one's force feedback (slot
 *  0) while the launcher's Controls -> Force Feedback
 *  (GamePreferences.FORCE_FEEDBACK) chose the phone -- only jolts, the
 *  engine's revs and cornering.  The pads are not played here: their two
 *  motors are mixed and driven natively through SDL (nfs::Gamepad,
 *  NFS_PAD_RUMBLE), never the phone and a pad at once. */
final class GameHaptics {
    private static final String TAG = "GameHaptics";
    /* The longest one effect is asked to run. */
    static final long HOLD_MS = 3000;


    /* The phone, apart from any pad, plays three things and nothing else.
     * - Jolts -- collisions, landings, gear changes -- as hits that fade with
     *   the game's own envelope.
     * - Cornering, as a texture while the car leans into a turn (setTurn, read
     *   from the car itself), only while the engine runs: it runs only in a race
     *   that is not paused, so a car left leaning under the pause menu does not
     *   keep the phone going.
     * - The engine, as light ticks that follow the revs and are left out below
     *   them.
     * The road rumble and the engine's steady hum are left out: sent to the
     * phone as one level they made a single buzz of the whole race, even at the
     * weakest amplitude.  A pad plays the road but not the engine's hum either
     * (forcefeedback.cpp).  Amplitudes are on Android's 0-255 scale. */
    static final int PHONE_HIT_MIN = 24, PHONE_HIT_MAX = 64;
    static final int PHONE_TURN_MIN = 10, PHONE_TURN_MAX = 36;
    static final int PHONE_TICK_MIN = 18, PHONE_TICK_MAX = 40;
    static final float PHONE_HIT_FLOOR = 0.02f, PHONE_TURN_FLOOR = 0.2f;
    /* The engine effect runs at 10 Hz plus one for every 375 rpm (sub_4719f0):
     * the ticks start at 16 Hz, 2 250 rpm, and are strongest from 30 Hz, 7 500.
     * Near the limiter the game also raises the effect's magnitude, to about 2.9
     * times what it is below 5 000 rpm, and that counts as full revs too. */
    static final float PHONE_ENGINE_FROM_HZ = 16f, PHONE_ENGINE_TO_HZ = 30f, PHONE_LIMITER_RISE = 1.92f;
    private static final long PHONE_PULSE_MS = 60, PHONE_REPEAT_MS = 40, PHONE_MIN_GAP_MS = 15, PHONE_TICK_MS = 10;
    /* How much harder a hit has to be than what is playing to go out early. */
    private static final int PHONE_HIT_RISE = 16;
    /* A motor that knows only on and off runs at full strength whatever the
     * amplitude, and a level sent again and again is a loud buzz on it.  There a
     * hit is one pulse, the harder the longer, and cornering is left out. */
    private static final long PLAIN_HIT_MIN_MS = 10, PLAIN_HIT_MAX_MS = 40, PLAIN_HIT_GAP_MS = 80;

    /* With no usage given Android counts short effects as touch feedback, and
     * plays none while that is switched off in its settings.  A game's follow
     * the media vibration setting instead, from Android 13. */
    private static final AudioAttributes GAME = new AudioAttributes.Builder()
        .setUsage(AudioAttributes.USAGE_GAME)
        .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build();
    /* Android 9 to 12 count a game's effect shorter than this as touch feedback
     * all the same. */
    private static final long TOUCH_FEEDBACK_MS = 5000;

    /** What the phone's motor was last told. */
    private static final class Output {
        int amplitude;
        long started;
        long until;
        int sends;
    }

    private final Context context;
    private final SharedPreferences preferences;
    private final Vibrator phone;
    /* Whether the phone's motor has strengths, or is only on or off. */
    private final boolean hasAmplitude;
    /* Android 9 to 12 with touch feedback switched off. */
    private boolean touchFeedbackOff;
    private final HashSet<Vibrator> active = new HashSet<>();
    private final Output phoneOutput = new Output();
    private boolean enabled;

    /* What the phone last heard of player one's effects and car. */
    private float phoneImpact, phoneEngine, phoneEngineHz, phoneEngineBase, phoneTurn;
    private long phoneTickDue;
    /* A motor without strengths: the weakest the jolt has been since the last
     * hit, which the next one has to rise from, and when that hit went out. */
    private int plainHitLow;
    private long plainHitAt;

    /* Diagnostics, debug builds only: what the native mixer hands over, what
     * the phone gets of it, and how many times the motor was actually sent
     * something. */
    private final boolean verbose;
    private long lastTrace;
    private String lastTraced = "";
    private int sends;
    private int sendsAtTrace;
    private float traceLevel, traceRoad, traceRoadHz;

    void resume() {
        enabled=true;
        touchFeedbackOff=Build.VERSION.SDK_INT>=28&&Build.VERSION.SDK_INT<=32
            &&Settings.System.getInt(context.getContentResolver(),Settings.System.HAPTIC_FEEDBACK_ENABLED,1)==0;
    }
    void pause() { enabled=false;stop(); }

    /** One mixed level and nothing else: the phone plays it as a jolt. */
    void setLevel(int slot,float level) {
        setEffects(slot,level,level,0,0,0,0);
    }

    /** Called by the native Force Feedback mixer, which names the slot: the
     *  mixed level, and the jolts, road and engine it is made of
     *  (nfs::Gamepad::RumbleDetail).  The phone belongs to player one: slot 1,
     *  the second pad's, never reaches it. */
    void setEffects(int slot,float level,float impact,float road,float roadHz,float engine,float engineHz) {
        if(!enabled||slot!=0)return;
        phoneImpact=impact;
        phoneEngine=engine;
        phoneEngineHz=engine>0?engineHz:0;
        phoneEngineBase=engine>0?(phoneEngineBase>0?Math.min(phoneEngineBase,engine):engine):0;
        traceLevel=level;traceRoad=road;traceRoadHz=roadHz;
        drivePhone(SystemClock.uptimeMillis());
        if(level>0)trace(level,impact,road,roadHz,engine,engineHz);
    }

    /** How hard player one's car corners, 0 to 1, about every 40 ms while a race
     *  is drawn (NFS3Activity.onPhoneTick): the phone's cornering, and the clock
     *  its engine ticks keep time by. */
    void setTurn(float turn) {
        if(!enabled)return;
        phoneTurn=turn>0?Math.min(1f,turn):0;
        drivePhone(SystemClock.uptimeMillis());
        if(phoneTurn>0||phoneEngineHz>0)trace(traceLevel,phoneImpact,traceRoad,traceRoadHz,phoneEngine,phoneEngineHz);
    }

    /* The phone's steady part is re-sent as a short effect about every 40 ms
     * while it lasts, the way 0.72 played everything: each send restarts the
     * motor, which is what makes a lasting level a texture instead of a flat
     * hum.  A clearly harder hit goes out early, but never sooner than 15 ms
     * after the last send.  With nothing steady to play, the engine ticks. */
    private void drivePhone(long now) {
        if (phone == null) return;
        if (!phoneOn()) {
            if (phoneOutput.amplitude > 0) cancel(phone);
            phoneOutput.amplitude = 0;
            return;
        }
        final int hold = phoneHold();
        if (!hasAmplitude) {
            plainHitLow = Math.min(plainHitLow, hold);
            if (hold >= plainHitLow + PHONE_HIT_RISE && now - plainHitAt >= PLAIN_HIT_GAP_MS) {
                final long length = PLAIN_HIT_MIN_MS
                    + Math.round((PLAIN_HIT_MAX_MS - PLAIN_HIT_MIN_MS) * Math.min(1f, phoneImpact));
                if (pulse(phone, length, hold)) {
                    plainHitLow = hold;
                    plainHitAt = phoneOutput.started = now;
                    phoneOutput.until = now + length;
                    phoneOutput.sends++;
                    sends++;
                }
            }
            // The engine ticks again once the jolt is over.
            if (hold > 0 || now < phoneOutput.until) return;
        } else if (hold > 0) {
            final long since = now - phoneOutput.started;
            if (phoneOutput.amplitude > 0
                && (since < PHONE_MIN_GAP_MS
                    || (since < PHONE_REPEAT_MS && hold < phoneOutput.amplitude + PHONE_HIT_RISE))) return;
            if (pulse(phone, PHONE_PULSE_MS, hold)) {
                phoneOutput.amplitude = hold;
                phoneOutput.started = now;
                phoneOutput.until = now + PHONE_PULSE_MS;
                phoneOutput.sends++;
                sends++;
            }
            return;
        }
        if (phoneOutput.amplitude > 0) {
            cancel(phone);
            phoneOutput.amplitude = 0;
        }
        final float revs = engineRevs();
        if (revs <= 0 || now < phoneTickDue) return;
        if (pulse(phone, PHONE_TICK_MS, Math.round(PHONE_TICK_MIN + (PHONE_TICK_MAX - PHONE_TICK_MIN) * revs))) {
            phoneOutput.started = now;
            phoneOutput.until = now + PHONE_TICK_MS;
            phoneOutput.sends++;
            sends++;
            // A tick every third engine cycle: 4 to 12 a second.
            phoneTickDue = now + Math.round(1000f / Math.max(4f, Math.min(12f, phoneEngineHz / 3f)));
        }
    }

    /** The phone's steady part right now, 0 for none: a jolt, or cornering
     *  while the engine runs, whichever is stronger.  Only a jolt on a motor
     *  without strengths. */
    int phoneHold() {
        int hold = 0;
        if (phoneImpact > PHONE_HIT_FLOOR)
            hold = Math.round(PHONE_HIT_MIN + (PHONE_HIT_MAX - PHONE_HIT_MIN) * Math.min(1f, phoneImpact));
        if (hasAmplitude && phoneEngineHz > 0 && phoneTurn > PHONE_TURN_FLOOR)
            hold = Math.max(hold, Math.round(PHONE_TURN_MIN + (PHONE_TURN_MAX - PHONE_TURN_MIN)
                * Math.min(1f, (phoneTurn - PHONE_TURN_FLOOR) / (1f - PHONE_TURN_FLOOR))));
        return hold;
    }

    /** How far up its revs the engine is, 0 to 1: by the rate its effect runs
     *  at, or full once the game raises its magnitude at the limiter. */
    float engineRevs() {
        if (phoneEngineHz <= 0) return 0;
        final float rate = (phoneEngineHz - PHONE_ENGINE_FROM_HZ) / (PHONE_ENGINE_TO_HZ - PHONE_ENGINE_FROM_HZ);
        final float limiter = phoneEngineBase > 0 ? (phoneEngine / phoneEngineBase - 1f) / PHONE_LIMITER_RISE : 0;
        return Math.max(0f, Math.min(1f, Math.max(rate, limiter)));
    }

    GameHaptics(Context context) {
        this.context = context;
        preferences = GamePreferences.get(context);
        phone = (Vibrator) context.getSystemService(Context.VIBRATOR_SERVICE);
        hasAmplitude = phone != null && phone.hasAmplitudeControl();
        verbose = AppLog.enabled();
        reportPhone();
    }

    /** Rate-limited so the log itself cannot change the timing it is measuring, and silent while
     *  nothing but the count of sends changes: that goes on to the next line. */
    private void trace(float level, float impact, float road, float roadHz, float engine, float engineHz) {
        if (!verbose) return;
        long now = SystemClock.uptimeMillis();
        if (now - lastTrace < 500) return;
        lastTrace = now;
        final String phonePlaying = !phoneOn() ? "off"
            : phoneHold() > 0 ? "hold " + phoneHold()
            : engineRevs() > 0 ? String.format(Locale.ROOT, "ticks revs=%.2f", engineRevs()) : "silent";
        final String values = String.format(Locale.ROOT,
            "level=%.3f impact=%.3f road=%.3f@%.2fHz engine=%.3f@%.2fHz turn=%.2f phone=%s",
            level, impact, road, roadHz, engine, engineHz, phoneTurn, phonePlaying);
        if (values.equals(lastTraced)) return;
        lastTraced = values;
        AppLog.i(TAG, values + " sends=" + (sends - sendsAtTrace));
        sendsAtTrace = sends;
    }

    private void reportPhone() {
        if (!verbose) return;
        AppLog.i(TAG, "output -> phone, vibrator=" + (phone != null && phone.hasVibrator())
            + " amplitudeControl=" + hasAmplitude);
    }

    private void cancel(Vibrator vibrator) {
        if (vibrator == null) return;
        try { vibrator.cancel(); } catch (RuntimeException disconnected) { }
        active.remove(vibrator);
    }

    /** Whether the phone is where the game's effects are felt.  Any thread. */
    boolean phoneOn() {
        return GamePreferences.FORCE_FEEDBACK_PHONE.equals(GamePreferences.forceFeedback(preferences));
    }

    /** One effect on the phone, while it is the chosen output. */
    boolean phonePulse(long duration, int amplitude) {
        return phoneOn() && pulse(phone, duration, amplitude);
    }

    private boolean pulse(Vibrator vibrator, long duration, int amplitude) {
        try {
            if (vibrator == null || !vibrator.hasVibrator()) return false;
            if(amplitude<=0) { vibrator.cancel();active.remove(vibrator);return false; }
            final long length = Math.max(1, Math.min(HOLD_MS, duration));
            final int strength = Math.max(1, Math.min(255, amplitude));
            // A silence after it makes the effect too long to be touch feedback.
            vibrator.vibrate(touchFeedbackOff
                ? VibrationEffect.createWaveform(new long[] { length, TOUCH_FEEDBACK_MS }, new int[] { strength, 0 }, -1)
                : VibrationEffect.createOneShot(length, strength), GAME);
            active.add(vibrator);
            return true;
        } catch (RuntimeException unavailable) {
            return false;
        }
    }

    void stop() {
        for (Vibrator vibrator : active) {
            try { vibrator.cancel(); } catch (RuntimeException disconnected) { }
        }
        active.clear();
        // Nothing is playing any more, so the next level of any size is sent.
        phoneOutput.amplitude = 0;
        phoneImpact = phoneEngine = phoneEngineHz = phoneEngineBase = phoneTurn = 0;
        phoneTickDue = 0;
        plainHitLow = 0;
    }
}
