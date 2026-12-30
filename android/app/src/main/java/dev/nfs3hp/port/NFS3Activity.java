package dev.nfs3hp.port;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.hardware.display.DisplayManager;
import android.hardware.input.InputManager;
import android.os.Bundle;
import android.system.Os;
import android.util.Log;
import android.view.SurfaceHolder;
import android.view.ViewGroup;
import android.widget.RelativeLayout;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

/**
 * The actual game.  A plain SDLActivity subclass -- the defaults
 * (getMainSharedObject/getLibraries -> {"SDL3","main"}, getMainFunction ->
 * "SDL_main") already match what the CMake build produces (see the ANDROID
 * branch of add_game_exe() in the root CMakeLists.txt), so nothing needs
 * overriding here.
 *
 * Only ever started by LauncherActivity, once DataImporter confirms the game
 * data (fedata/ and gamedata/) is present under getExternalFilesDir(null) --
 * see src/nfs3hp/nfs3hp_main.cpp, which reads SDL_GetAndroidExternalStoragePath()
 * for the data directory.
 *
 * Diagnostics: Android does not pass adb-shell environment variables down to
 * an app process, but Java and the native code it loads share one process
 * address space -- Os.setenv() here lands in the same environment table
 * SDL_getenv()/getenv() reads from native code, as long as it runs before the
 * native thread starts (SDLActivity only spins that up later, from
 * surfaceCreated()). This is how NFS_TRACE_API (lib/app.h) and NFS_TRACE_MSG's
 * runtime cousins get toggled on device without a wrap.sh or a rebuild:
 *   adb shell am start -n dev.nfs3hp.port/.SplashActivity --ez trace_api true
 */
public class NFS3Activity extends SDLActivity
{
    private static final String TAG = "NFS3Activity";
    private TouchControlsOverlay touchControlsOverlay;
    private GameSurface gameSurface;
    private GameHaptics haptics;
    /* Off, the screen does nothing in the game: no on-screen controls and no
     * touch mouse (GamePreferences.TOUCH_ENABLED).  Read once in onCreate --
     * only the launcher changes it. */
    private boolean touchEnabled = true;
    /* The launcher's touch settings or its Gamepads screen is open over the
     * game (openSettings): onResume reads what they changed. */
    private boolean settingsOpen;
    /* How the players drive as things are: by the pads there are and the
     * launcher's settings.  The game's thread reads it too (onControlsChanged). */
    private volatile ControlProfile.Wanted driving;
    /* A finger works the game's pointer as a touchpad rather than putting it
     * where it lands (GamePreferences.TOUCH_POINTER). */
    private boolean touchpadPointer;
    /* The frame rate mode the player chose (NFS_FPS_CAP): GamePreferences.FPS_NORMAL, 64 a second,
     * or FPS_UNLIMITED, 0, the display's refresh. */
    private int fpsCap = GamePreferences.FPS_NORMAL;
    /* Lets the Wi-Fi hand the game broadcasts: how an IPX race is found. */
    private android.net.wifi.WifiManager.MulticastLock multicastLock;

    /* The game is safely launched again because its process ends with it
     * (onDestroy): a second SDL main in one process dies in SDLThread.  Without
     * this opt-in SDL's stock glue would call System.exit(0) as the next
     * activity starts, were there ever one in the same process. */
    @Override
    protected boolean allowActivityRecreation()
    {
        return true;
    }

    /* Language of the launcher, chosen in the picker on the main screen.
     * LocaleHelper returns the context unchanged while the setting is
     * "system". */
    @Override
    protected void attachBaseContext(android.content.Context base)
    {
        super.attachBaseContext(LocaleHelper.wrap(base));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState)
    {
        SharedPreferences preferences = GamePreferences.get(this);
        /* Debug mode (the launcher's Advanced screen, DebugOptions): the log
         * open and the switches the game reads as it starts.  Off, the game
         * writes nothing to the log and starts as a player has it.  Said
         * first, before anything here has a line to write. */
        boolean debug = DebugOptions.enabled(preferences, getIntent());
        AppLog.setEnabled(debug);
        AppLog.useFile(this, "game-java.log", true);
        haptics=new GameHaptics(this);
        touchEnabled = preferences.getBoolean(GamePreferences.TOUCH_ENABLED, true);
        touchpadPointer = touchpadChosen(preferences);
        /* How the players are about to drive, into the settings before the game
         * reads them: it notes there whether the steering is on keys or on a
         * pad's axes.  Changed as the game runs, they go in then
         * (onControlsChanged). */
        boolean padForPlayerOne = GamepadSlots.resolve(preferences)[0] != null;
        driving = ControlProfile.wanted(preferences, padForPlayerOne);
        java.io.File dataRoot = getExternalFilesDir(null);
        if (dataRoot != null)
            ControlProfile.driveWith(dataRoot, driving);
        AppLog.i(TAG, driving + (padForPlayerOne ? ", pad in slot 1" : ", no pad"));

        /* What every pad button does, for both slots: an action of its player's,
         * a key, or nothing -- on a pad set to Digital, the D-pad's driving. */
        for(int slot=0;slot<GamepadSlots.COUNT;slot++)
        {
            String[] race=GamepadButtons.raceValues(preferences,slot);
            int at=0;
            for(int button=0;button<GamepadButtons.BUTTON_IDS.length;button++)
            {
                setEnv(GamepadButtons.environmentName(slot,GamepadButtons.BUTTON_IDS[button]),race[at++]);
                /* And what the same button sends while a menu or a replay is on
                 * the screen, where driving actions mean nothing. */
                setEnv(GamepadButtons.menuEnvironmentName(slot,GamepadButtons.BUTTON_IDS[button]),
                    GamepadButtons.menuEnvironmentValue(button));
            }
            // The triggers and the stick: nothing in the menus.
            for(String[] ids:new String[][]{GamepadButtons.TRIGGER_IDS,GamepadButtons.STICK_IDS})
                for(String id:ids)
                {
                    setEnv(GamepadButtons.environmentName(slot,id),race[at++]);
                    setEnv(GamepadButtons.menuEnvironmentName(slot,id),"");
                }
        }

        String orientation = preferences.getString(GamePreferences.ORIENTATION,
            GamePreferences.ORIENTATION_AUTO);
        fpsCap = GamePreferences.frameRate(preferences);
        setEnv("NFS_ORIENTATION", orientation);
        setEnv("NFS_FPS_CAP", Integer.toString(fpsCap));
        /* The languages of the game's texts and voices (GameLanguages); empty,
         * the data's own.  The game takes them once, as it starts. */
        setEnv("NFS_GAME_LANGUAGE", preferences.getString(GamePreferences.GAME_LANGUAGE, ""));
        setEnv("NFS_GAME_SPEECH", preferences.getString(GamePreferences.GAME_SPEECH, ""));
        // --ez show_fps true|false from adb wins for that one start, as the Advanced screen's switches do.
        setEnv("NFS_SHOW_FPS", getIntent().getBooleanExtra("show_fps",
            preferences.getBoolean(GamePreferences.SHOW_FPS, false)) ? "1" : "0");
        /* A finger on the menus, as the phone's own lists take one (nfs3hp_main.cpp, pointerTick): how far
         * it may wander and still tap, in pixels, and the screen's pixels to a millimetre (by the panel's own
         * dots per inch, or the density's where a phone reports nonsense). */
        setEnv("NFS_TOUCH_SLOP", Integer.toString(android.view.ViewConfiguration.get(this).getScaledTouchSlop()));
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        float dpi = (metrics.xdpi + metrics.ydpi) / 2f;
        if (!(dpi > 100f && dpi < 1200f))
            dpi = metrics.densityDpi;
        setEnv("NFS_PIXELS_PER_MM", String.format(java.util.Locale.ROOT, "%.3f", dpi / 25.4f));
        /* The TCP/IP port of a network race, which every player has to share
         * (nfs3hp::networkPort). */
        setEnv("NFS_NET_PORT", Integer.toString(preferences.getInt(GamePreferences.NETWORK_PORT,
            GamePreferences.NETWORK_PORT_MODERN)));
        /* Whether the pads vibrate: Controls -> Force Feedback set to the gamepad.
         * Their two motors are mixed and driven natively, through SDL
         * (nfs::Gamepad); the phone stays GameHaptics'. */
        setEnv("NFS_PAD_RUMBLE", GamePreferences.FORCE_FEEDBACK_GAMEPAD.equals(
            GamePreferences.forceFeedback(preferences)) ? "1" : "0");
        /* An IPX race is found by a broadcast on the Wi-Fi, which many phones
         * drop while the screen is on as well as off, unless an app holds the
         * multicast lock.  Held while the game runs; the system lets it go with
         * the process. */
        android.net.wifi.WifiManager wifi =
            (android.net.wifi.WifiManager)getApplicationContext().getSystemService(Context.WIFI_SERVICE);
        if (wifi != null)
        {
            try
            {
                multicastLock = wifi.createMulticastLock("nfs3hp-lan");
                multicastLock.setReferenceCounted(false);
                multicastLock.acquire();
            }
            catch (RuntimeException e)
            {
                AppLog.w(TAG, "no multicast lock: " + e);
            }
        }
        /* Percent in the settings, a multiplier in the blit shader.  Formatted
         * with the root locale on purpose: a comma decimal separator would not
         * survive SDL_atof on the other side. */
        setEnv("NFS_GAMMA", String.format(java.util.Locale.ROOT, "%.3f",
            ScreenAdjustment.gamma(ScreenAdjustment.gammaPercent(preferences))));
        setEnv("NFS_BRIGHTNESS", String.format(java.util.Locale.ROOT, "%.3f",
            ScreenAdjustment.brightness(ScreenAdjustment.brightnessPercent(preferences))));
        setEnv("NFS_CONTRAST", String.format(java.util.Locale.ROOT, "%.3f",
            ScreenAdjustment.contrast(ScreenAdjustment.contrastPercent(preferences))));
        /* The phone's own output rate, for the game's sound (audio.cpp): a stream
         * at any other rate is resampled inside Android, off its low-latency
         * path, and on some phones that alone delays the sound by a quarter of a
         * second or more.  Logged with what the sound goes out through, since
         * Bluetooth adds a delay of its own whatever the rate. */
        android.media.AudioManager audio=(android.media.AudioManager)getSystemService(AUDIO_SERVICE);
        if(audio!=null) {
            String nativeRate=audio.getProperty(android.media.AudioManager.PROPERTY_OUTPUT_SAMPLE_RATE);
            if(nativeRate!=null)setEnv("NFS_AUDIO_RATE",nativeRate);
            AppLog.i(TAG,"sound: the phone's own rate "+nativeRate+" Hz, a burst of "
                +audio.getProperty(android.media.AudioManager.PROPERTY_OUTPUT_FRAMES_PER_BUFFER)
                +" frames, "+(bluetoothOutput(audio)?"a Bluetooth output connected":"no Bluetooth output"));
        }
        // The native side's log and SDL's (nfs3hp_main.cpp, sdl_quiet.h).
        setEnv("NFS_LOG", debug ? "1" : "0");
        // Named in the crash records (port_log_file.cpp).
        try
        {
            android.content.pm.PackageInfo info = getPackageManager().getPackageInfo(getPackageName(), 0);
            setEnv("NFS_VERSION", info.versionName + " (" + info.versionCode + ")");
        }
        catch (Exception ignored)
        {
        }
        if (debug)
        {
            for (DebugOptions.Option[] group : DebugOptions.ALL)
                for (DebugOptions.Option option : group)
                    if (DebugOptions.value(preferences, getIntent(), option) != option.byDefault)
                        for (int i = 0; i + 1 < option.environment.length; i += 2)
                            setEnv(option.environment[i], option.environment[i + 1]);
            if (getIntent().getBooleanExtra("auto_replay", false))
                setEnv("NFS_AUTO_REPLAY", "1");
            // The sound device's buffer in frames, to measure how short it can be: --ei audio_frames 480.
            int audioFrames = getIntent().getIntExtra("audio_frames", 0);
            if (audioFrames > 0)
                setEnv("NFS_AUDIO_FRAMES", Integer.toString(audioFrames));
        }

        /* The Display screen's choice (GamePreferences.screenOrientation).
         * This has to agree with the SDL_HINT_ORIENTATIONS set natively in
         * nfs3hp_main.cpp: SDL applies the hint through setOrientationBis()
         * afterwards, so a disagreement means the hint wins and the choice
         * here is silently undone. */
        setRequestedOrientation(GamePreferences.screenOrientation(preferences));

        desktopWindow();
        /* The picture beside the camera's cutout too: Android 9 and 10 leave a black strip there unless asked.
         * From Android 11 on SDL asks for it itself (SDLActivity, COMMAND_CHANGE_WINDOW_STYLE), but the window's
         * first layout is made without it: asked for here, that one has its full size. */
        if (android.os.Build.VERSION.SDK_INT >= 28)
        {
            android.view.WindowManager.LayoutParams attributes = getWindow().getAttributes();
            attributes.layoutInDisplayCutoutMode = android.os.Build.VERSION.SDK_INT >= 30
                ? android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                : android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(attributes);
        }
        super.onCreate(savedInstanceState);
        running = true;
        densityDpi = getResources().getConfiguration().densityDpi;
        // Android would end the game's process in the background, and the race with it.
        GameKeepAlive.start(this);
        attachTouchControls();
        watchKeyboardHeight();
        pushGamepadSlots();
        ((InputManager) getSystemService(Context.INPUT_SERVICE))
            .registerInputDeviceListener(gamepadListener, null);
        ((DisplayManager) getSystemService(Context.DISPLAY_SERVICE)).registerDisplayListener(displayListener, null);
        // Called at once with the outputs there are, then on every change.
        if (audio != null)
            audio.registerAudioDeviceCallback(audioOutputs, null);
    }

    /* Whether the game is up, for its own process.  The launcher runs in
     * another one and asks the system instead (GameProcess.running): it writes
     * the game's settings file, which the game keeps in memory and writes back
     * whole, so a change made underneath it would be lost. */
    private static volatile boolean running;

    static boolean isRunning()
    {
        return running;
    }

    @Override
    protected void onDestroy()
    {
        running = false;
        GameKeepAlive.stop(this);
        ((InputManager) getSystemService(Context.INPUT_SERVICE))
            .unregisterInputDeviceListener(gamepadListener);
        ((DisplayManager) getSystemService(Context.DISPLAY_SERVICE)).unregisterDisplayListener(displayListener);
        android.media.AudioManager audio = (android.media.AudioManager) getSystemService(AUDIO_SERVICE);
        if (audio != null)
            audio.unregisterAudioDeviceCallback(audioOutputs);
        unwatchWifi();
        if (multicastLock != null && multicastLock.isHeld())
            multicastLock.release();
        /* The game's process ends with its activity, whatever ended that: the
         * game left, swiped away, or the activity made anew by Android.  SDL
         * and the machine under it are set up once per process; a second race
         * in the same one died in SDLThread before it drew anything.  Ending
         * here means the next race starts in a process of its own, as the first
         * one did, and the launcher -- another process since this was split off
         * -- stays up.
         *
         * With the game's main still running it ends before SDL's onDestroy,
         * which asks that thread to quit and waits a second for it: in the
         * background the game's time stands still, so it never answers.  In a
         * network game the time runs on: the game answers, and tells the other
         * machines that it leaves. */
        if (!mSDLMainFinished && !gameAnswers())
            endProcess();
        super.onDestroy();
        endProcess();
    }

    private static boolean gameAnswers()
    {
        try
        {
            return !nativeTimeStands();
        }
        catch (UnsatisfiedLinkError e)
        {
            return false;  // the native side was never loaded
        }
    }

    /* System.exit where it ends the process there and then, and is on Android's
     * record as the app's own exit.  Before Android 11 it ran the native side's
     * destructors first, under threads still using what they destroy. */
    private static void endProcess()
    {
        if (android.os.Build.VERSION.SDK_INT >= 30)
            System.exit(0);
        else
            android.os.Process.killProcess(android.os.Process.myPid());
    }

    /* A new display size can leave the window its pixels, and then nothing else
     * tells the on-screen controls that their scale has changed. */
    private int densityDpi;

    @Override
    public void onConfigurationChanged(android.content.res.Configuration newConfig)
    {
        super.onConfigurationChanged(newConfig);
        tellDisplayRate();  // the window may be on another display now
        tellRotation();
        if (densityDpi == newConfig.densityDpi)
            return;
        densityDpi = newConfig.densityDpi;
        if (touchControlsOverlay != null)
            touchControlsOverlay.refreshSettings();
    }

    /* The rate the game's display runs at, told to the game whenever it changes: SDL reads it once, as the
     * surface comes, and the display takes up the rate asked for (GameSurface.surfaceChanged) only later.  And
     * how it is turned: half round, from one landscape to the other, it changes no configuration, and SDL would
     * learn of it only from the accelerometer (GameSurface.enableSensor).  On the UI thread. */
    private final DisplayManager.DisplayListener displayListener = new DisplayManager.DisplayListener()
    {
        @Override public void onDisplayAdded(int id) {}
        @Override public void onDisplayRemoved(int id) {}
        @Override public void onDisplayChanged(int id) { tellDisplayRate(); tellRotation(); }
    };

    private void tellRotation()
    {
        int rotation = getCurrentRotation();
        if (rotation == mCurrentRotation)
            return;
        try
        {
            onNativeRotationChanged(rotation);
            mCurrentRotation = rotation;
        }
        catch (UnsatisfiedLinkError notLoaded)
        {
            // As in tellDisplayRate.
        }
    }

    private void tellDisplayRate()
    {
        android.view.Display display = android.os.Build.VERSION.SDK_INT >= 30
            ? getDisplay() : getWindowManager().getDefaultDisplay();
        if (display == null)
            return;  // just taken away: the window goes to another one, and is told
        try
        {
            nativeDisplayRate(display.getRefreshRate());
        }
        catch (UnsatisfiedLinkError notLoaded)
        {
            // SDLActivity could not load the game library, and says so itself.
        }
    }

    /* The game over, its activity stays until the launcher is on the screen.
     *
     * Android may have ended the launcher's process while a race was on, and
     * then takes seconds to start it again.  An activity already finishing has
     * no say in how the screen lies, and the launcher none before its window is
     * up, so for those seconds the screen turned to portrait and back.  So the
     * launcher is asked for first, with the game's black window left in front of
     * it holding landscape, and the game finishes once it is covered (onStop).
     *
     * Only for the game's own end (mSDLMainFinished) with the player looking at
     * it; anything else finishes at once, as does a launcher that would not
     * start or has not come up in LEAVE_MS. */
    private static final long LEAVE_MS = 10000;
    private boolean inFront;
    private boolean leaving;
    private final Runnable leaveAnyway = this::finishNow;

    @Override
    public void finish()
    {
        // SDL's thread calls this as the game's main returns (SDLMain).
        runOnUiThread(this::finishBehindLauncher);
    }

    private void finishBehindLauncher()
    {
        if (leaving)
            return;
        if (!mSDLMainFinished || !inFront || isFinishing() || DesktopMode.active(this))
        {
            finishNow();
            return;
        }
        leaving = true;
        // Nothing left to press: the game no longer listens.
        if (touchControlsOverlay != null)
            touchControlsOverlay.setVisibility(android.view.View.GONE);
        try
        {
            startActivity(new android.content.Intent(this, LauncherActivity.class)
                .setFlags(android.content.Intent.FLAG_ACTIVITY_REORDER_TO_FRONT
                    | android.content.Intent.FLAG_ACTIVITY_NO_ANIMATION));
        }
        catch (RuntimeException refused)
        {
            AppLog.w(TAG, "the launcher not asked for: " + refused);
            finishNow();
            return;
        }
        backHandler.postDelayed(leaveAnyway, LEAVE_MS);
    }

    private void finishNow()
    {
        backHandler.removeCallbacks(leaveAnyway);
        super.finish();
    }

    @Override
    protected void onStop()
    {
        super.onStop();
        if (leaving)
            finishNow();
    }

    /* Tells the native side which physical pad sits in each game slot.  It is
     * resolved here, by the launcher's rules, rather than natively, so the pad
     * the game reads and the pad GameHaptics vibrates are always the same one:
     * both come from GamepadSlots.  Sent again on every attach and detach, so a
     * pad switched on mid-race joins its slot on the next frame, and the game's
     * controls move onto its axes, or back onto keys (onControlsChanged). */
    private void pushGamepadSlots()
    {
        GamepadSlots.Pad[] pads = gamepadSlots.update(GamepadSlots.assigned(GamePreferences.get(this)),
            GamepadSlots.attached(), splitScreenRacing);
        firstPlayersPad = pads[0] == null ? -1 : pads[0].id;
        driving = ControlProfile.wanted(GamePreferences.get(this), pads[0] != null);
        try
        {
            nativeSetGamepadSlots(pads[0] == null ? "" : pads[0].descriptor,
                                  pads[1] == null ? "" : pads[1].descriptor);
            nativeControlsChanged();
        }
        catch (UnsatisfiedLinkError notLoaded)
        {
            // SDLActivity could not load the game library, and says so itself.
        }
    }

    private static boolean touchpadChosen(SharedPreferences preferences)
    {
        return GamePreferences.TOUCH_POINTER_TOUCHPAD.equals(
            preferences.getString(GamePreferences.TOUCH_POINTER, GamePreferences.TOUCH_POINTER_TAP));
    }

    private final GamepadSlots.InGame gamepadSlots = new GamepadSlots.InGame();
    private boolean splitScreenRacing;  // onSplitScreenRacing

    private final InputManager.InputDeviceListener gamepadListener =
        new InputManager.InputDeviceListener()
    {
        @Override public void onInputDeviceAdded(int deviceId) { pushGamepadSlots(); }
        @Override public void onInputDeviceRemoved(int deviceId) { pushGamepadSlots(); }
        @Override public void onInputDeviceChanged(int deviceId) { pushGamepadSlots(); }
    };

    /* The game's 3D setup is heard through a model of the head only in
     * headphones (port_snd_binaural.h); on the phone's speaker it pans as it
     * always did.  Told again whenever an output comes or goes. */
    private final android.media.AudioDeviceCallback audioOutputs = new android.media.AudioDeviceCallback()
    {
        @Override public void onAudioDevicesAdded(android.media.AudioDeviceInfo[] added) { pushHeadphones(); }
        @Override public void onAudioDevicesRemoved(android.media.AudioDeviceInfo[] removed) { pushHeadphones(); }
    };

    private Boolean headphonesTold;

    private void pushHeadphones()
    {
        android.media.AudioManager audio = (android.media.AudioManager) getSystemService(AUDIO_SERVICE);
        if (audio == null)
            return;
        boolean on = headphonesOut(audio);
        if (headphonesTold != null && headphonesTold == on)
            return;
        headphonesTold = on;
        AppLog.i(TAG, "sound: " + (on ? "headphones out, 3D by the head model" : "no headphones, 3D panned"));
        try
        {
            nativeSetHeadphones(on);
        }
        catch (UnsatisfiedLinkError notLoaded)
        {
            // SDLActivity could not load the game library, and says so itself.
        }
    }

    private static boolean headphonesType(int type)
    {
        return type == android.media.AudioDeviceInfo.TYPE_WIRED_HEADPHONES
            || type == android.media.AudioDeviceInfo.TYPE_WIRED_HEADSET
            || type == android.media.AudioDeviceInfo.TYPE_USB_HEADSET
            || type == android.media.AudioDeviceInfo.TYPE_BLUETOOTH_A2DP
            || type == 23 /* TYPE_HEARING_AID, API 28 */
            || type == 26 /* TYPE_BLE_HEADSET, API 31 */;
    }

    /* Whether the game's sound goes to headphones: where Android routes it, on
     * Android 13 and later; before that, whether any are connected -- media go
     * to them whenever they are. */
    private static boolean headphonesOut(android.media.AudioManager audio)
    {
        if (android.os.Build.VERSION.SDK_INT >= 33)
        {
            try
            {
                android.media.AudioAttributes game = new android.media.AudioAttributes.Builder()
                    .setUsage(android.media.AudioAttributes.USAGE_GAME).build();
                java.util.List<android.media.AudioDeviceInfo> route = audio.getAudioDevicesForAttributes(game);
                if (route != null && !route.isEmpty())
                {
                    for (android.media.AudioDeviceInfo device : route)
                        if (headphonesType(device.getType()))
                            return true;
                    return false;
                }
            }
            catch (RuntimeException unknown)
            {
                // Fall back to what is connected.
            }
        }
        for (android.media.AudioDeviceInfo device : audio.getDevices(android.media.AudioManager.GET_DEVICES_OUTPUTS))
            if (headphonesType(device.getType()))
                return true;
        return false;
    }

    /* Which way the window has to lie.  SDL asks Android for it once the game's
     * window exists, from that window's size and SDL_HINT_ORIENTATIONS, and the
     * manifest asks for landscape before that: right for a phone, where the
     * screen is the game's.
     *
     * On a desktop -- Samsung DeX -- the game is a window on a monitor, and an
     * activity that insists on a shape gets a window of that shape: the system
     * lays it inside the task's window and leaves the rest of it showing what
     * was there before, which is the launcher behind the game.  So there the
     * request is let go and the window is the player's: it opens across the
     * display (the manifest's <layout>) and is resized from the frame after
     * that.  What the game draws still fills whatever the window becomes. */
    private void desktopWindow()
    {
        if (!DesktopMode.active(this))
            return;
        AppLog.i(TAG, "desktop mode: the window's shape is the player's");
        setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED);
    }

    @Override
    public void setOrientationBis(int w, int h, boolean resizable, String hint)
    {
        if (DesktopMode.active(this))
        {
            desktopWindow();
            return;
        }
        super.setOrientationBis(w, h, resizable, hint);
    }

    /* On a desktop the window has a size and a frame of its own. */
    @Override
    protected boolean startsFullscreen()
    {
        return !DesktopMode.active(this);
    }

    @Override
    protected SDLSurface createSDLSurface(Context context)
    {
        gameSurface = new GameSurface(context);
        /* A pad's press takes Android out of touch mode, and the focused view --
         * this one, the whole window -- then wears the system's focus
         * highlight: a green line round the screen for as long as the pad is
         * used.  The game highlights its own items. */
        gameSurface.setDefaultFocusHighlightEnabled(false);
        return gameSurface;
    }

    @Override
    protected void onResume()
    {
        super.onResume();
        inFront = true;
        if (leaving)
        {
            // Back in front with the game over: the launcher did not cover it.
            finishNow();
            return;
        }
        if(haptics!=null)haptics.resume();
        attachTouchControls();
        if(settingsOpen){
            settingsOpen=false;
            // The settings were written in the launcher's process: read again here.
            SharedPreferences preferences=GamePreferences.get(this);
            touchpadPointer=touchpadChosen(preferences);
            if(touchControlsOverlay!=null)touchControlsOverlay.refreshSettings();
            for(int slot=0;slot<GamepadSlots.COUNT;slot++)
                nativeSetGamepadButtons(slot,GamepadButtons.raceValues(preferences,slot));
            pushGamepadSlots();
        }
    }

    @Override
    protected void onPause()
    {
        inFront = false;
        if (touchControlsOverlay != null)
            touchControlsOverlay.releaseAll();
        if (gameSurface != null) gameSurface.cancelPointer();
        if(haptics!=null)haptics.pause();
        super.onPause();
    }

    /* The phone's keyboard's height, in window pixels, to the game, which raises
     * the chat's message box just over it (renderer.cpp): from the window's
     * insets on Android 11 and later, from what the window has left to show
     * before that, both on every change.  The layout's own insets go on to its
     * views untouched. */
    private int keyboardHeight=-1;

    private void watchKeyboardHeight()
    {
        if (mLayout == null)
            return;
        final android.view.View layout=mLayout;
        layout.setOnApplyWindowInsetsListener((v,insets)->{
            if(android.os.Build.VERSION.SDK_INT>=30)
                tellKeyboardHeight(insets.getInsets(android.view.WindowInsets.Type.ime()).bottom);
            else
                tellKeyboardHeight(visibleFrameKeyboard(v));
            return v.onApplyWindowInsets(insets);
        });
        if(android.os.Build.VERSION.SDK_INT<30)
            layout.getViewTreeObserver().addOnGlobalLayoutListener(
                ()->tellKeyboardHeight(visibleFrameKeyboard(layout)));
    }

    /* Before Android 11: how much of the window's bottom the keyboard hides. */
    private static int visibleFrameKeyboard(android.view.View v)
    {
        android.graphics.Rect frame=new android.graphics.Rect();
        v.getWindowVisibleDisplayFrame(frame);
        int[] at=new int[2];
        v.getLocationInWindow(at);
        int hidden=at[1]+v.getHeight()-frame.bottom;
        // Under a fifth of the window: the navigation bar or nothing, not a keyboard.
        return hidden>v.getHeight()/5?hidden:0;
    }

    private void tellKeyboardHeight(int pixels)
    {
        pixels=Math.max(0,pixels);
        if(pixels==keyboardHeight)
            return;
        keyboardHeight=pixels;
        AppLog.i(TAG,"phone keyboard: "+pixels+" pixels tall");
        nativeKeyboardHeight(pixels);
    }

    private void attachTouchControls()
    {
        if (mLayout == null || !touchEnabled)
            return;

        if (touchControlsOverlay == null)
        {
            touchControlsOverlay = new TouchControlsOverlay(this);
            touchControlsOverlay.setRaceControls(raceGears, raceSpikes);
        }

        if (touchControlsOverlay.getParent() != mLayout)
        {
            if (touchControlsOverlay.getParent() instanceof ViewGroup)
                ((ViewGroup) touchControlsOverlay.getParent()).removeView(touchControlsOverlay);
            RelativeLayout.LayoutParams params = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
            mLayout.addView(touchControlsOverlay, params);
        }
        touchControlsOverlay.bringToFront();
        touchControlsOverlay.requestApplyInsets();
        touchControlsOverlay.resumeIdleTimer();
    }

    /* Which motor an effect reaches used to be guessed from whatever the player
     * touched last, and the guess could be wrong in a way nothing could
     * recover from: hold a pad whose vibration is switched off while the phone's
     * is on, and the effect was routed to the pad and then dropped there.  The
     * game now names the device slot the effect belongs to, so no guessing is
     * needed and these handlers no longer steer the output. */
    private boolean movieTouch;
    private boolean movieTap;
    private float movieDownX,movieDownY;
    private long movieDownAt;

    /* A keyboard with letters on it, plugged in or paired -- not the phone's own
     * volume keys, and not the on-screen keyboard's keys either. */
    private static boolean isRealKeyboard(android.view.InputDevice device) {
        return device!=null&&!device.isVirtual()&&!GamepadSlots.claimsGamepad(device)
            &&!GamepadSlots.isFingerprintSensor(device.getName())
            &&device.getKeyboardType()==android.view.InputDevice.KEYBOARD_TYPE_ALPHABETIC;
    }

    /* With a real keyboard at hand the phone's is never wanted: the name is
     * typed on the one there is. */
    private static boolean realKeyboardConnected() {
        for(int id:android.view.InputDevice.getDeviceIds())
            if(isRealKeyboard(android.view.InputDevice.getDevice(id)))return true;
        return false;
    }

    @Override public boolean dispatchTouchEvent(android.view.MotionEvent event) {
        if(leaving)return true;
        /* MAD playback has its own event loop and never sees the menu pointer.
         * Claim only gestures that began while a movie was playing. A short,
         * stationary tap requests the player's normal cleanup/exit path. */
        if(isScreenTouch(event)) {
            int action=event.getActionMasked();
            if(action==android.view.MotionEvent.ACTION_DOWN&&nativeMoviePlaying()) {
                movieTouch=true;movieTap=true;
                movieDownX=event.getX();movieDownY=event.getY();movieDownAt=event.getEventTime();
                return true;
            }
            if(movieTouch) {
                if(action==android.view.MotionEvent.ACTION_POINTER_DOWN)
                    movieTap=false;
                else if(action==android.view.MotionEvent.ACTION_MOVE) {
                    float slop=android.view.ViewConfiguration.get(this).getScaledTouchSlop();
                    if(Math.hypot(event.getX()-movieDownX,event.getY()-movieDownY)>slop)
                        movieTap=false;
                } else if(action==android.view.MotionEvent.ACTION_UP) {
                    float slop=android.view.ViewConfiguration.get(this).getScaledTouchSlop();
                    if(movieTap&&event.getEventTime()-movieDownAt<=300
                        &&Math.hypot(event.getX()-movieDownX,event.getY()-movieDownY)<=slop)
                        nativeSkipMovie();
                    movieTouch=false;
                } else if(action==android.view.MotionEvent.ACTION_CANCEL)
                    movieTouch=false;
                return true;
            }
        }
        /* Only the screen presses the on-screen controls.  A pointer driven from
         * elsewhere -- a mouse, or the DualSense touchpad, which Android turns
         * into a mouse pointer but reports with a finger tool type -- goes
         * straight to the game, or it would press whichever control the pointer
         * happened to be over. */
        if(isExternalPointer(event))
            return forwardPointer(event);
        if(touchControlsOverlay!=null&&isScreenTouch(event))
            touchControlsOverlay.onScreenTouch(event);
        return super.dispatchTouchEvent(event);
    }

    /* Told apart by source, not by tool type: a touchpad pointer and a finger on
     * the screen both report TOOL_TYPE_FINGER. */
    static boolean isScreenTouch(android.view.MotionEvent event) {
        return event.isFromSource(android.view.InputDevice.SOURCE_TOUCHSCREEN);
    }

    static boolean isExternalPointer(android.view.MotionEvent event) {
        return !isScreenTouch(event)
            &&(event.isFromSource(android.view.InputDevice.SOURCE_MOUSE)
               ||event.isFromSource(android.view.InputDevice.SOURCE_TOUCHPAD));
    }

    /* A real pointer -- a mouse, or a touchpad Android drives as one -- is the
     * game's pointer the way a finger is: where it is on the screen, and which
     * buttons are down (nativeMousePointer).  It used to go to SDL as a mouse
     * and reach the game as the distance it moved, which counts in pixels of the
     * phone's screen while the game's cursor counts in the 640 across a menu, so
     * the two parted company at once.  It is not the finger's pointer either:
     * its buttons are real, so a press is a press, and it keeps working in a
     * race, where a finger does not. */
    private boolean implicitPrimary;
    boolean forwardPointer(android.view.MotionEvent event) {
        tracePointer(event);
        int buttons=mouseButtons(event.getButtonState());
        switch(event.getActionMasked()) {
        case android.view.MotionEvent.ACTION_DOWN:
            // A tap on a touchpad is a click that reports no button; it means the primary one.
            implicitPrimary=buttons==0;
            break;
        case android.view.MotionEvent.ACTION_MOVE:
            break;
        case android.view.MotionEvent.ACTION_UP:
        case android.view.MotionEvent.ACTION_CANCEL:
            implicitPrimary=false;buttons=0;
            break;
        default:
            return true;
        }
        if(implicitPrimary)buttons|=1;
        nativeMousePointer(event.getX(),event.getY(),buttons);
        return true;
    }

    /* Android's button state as the native side counts buttons: bit 0 left,
     * 1 right, 2 middle. */
    private static int mouseButtons(int state) {
        int buttons=0;
        if((state&android.view.MotionEvent.BUTTON_PRIMARY)!=0)buttons|=1;
        if((state&android.view.MotionEvent.BUTTON_SECONDARY)!=0)buttons|=2;
        if((state&android.view.MotionEvent.BUTTON_TERTIARY)!=0)buttons|=4;
        return buttons;
    }

    /* The first player's pad, as GamepadSlots resolves the slots, kept from every
     * attach and detach; -1 for none.  Only that pad puts the on-screen controls
     * away: the second player drives split screen with a pad of their own while
     * the first drives with the screen, and a press of theirs must not take the
     * first player's controls out from under their thumbs.  The controls then
     * follow their own auto-hide setting, as they do with no pad at all. */
    private int firstPlayersPad = -1;

    private boolean fromFirstPlayersPad(android.view.InputDevice device) {
        return device != null && device.getId() == firstPlayersPad && GamepadSlots.isGamepad(device);
    }

    /* A gamepad in the player's hands: the on-screen controls get out of the way
     * at the first press, and come back with the next touch on the screen. */
    @Override public boolean dispatchKeyEvent(android.view.KeyEvent event) {
        if(leaving)return false;
        if(touchControlsOverlay!=null&&event.getAction()==android.view.KeyEvent.ACTION_DOWN
           &&fromFirstPlayersPad(event.getDevice()))
            touchControlsOverlay.hideForGamepad();
        if(isSystemBack(event)) {
            systemBack(event);
            return true;
        }
        boolean handled=super.dispatchKeyEvent(event);
        typeCharacter(event);
        return handled;
    }

    /* What a real keyboard types, after its key.  SDL drops the character unless
     * its text input is on, and that is on only while the phone's own keyboard
     * is asked for; SDL then sends the character itself. */
    private static void typeCharacter(android.view.KeyEvent event) {
        if(event.getAction()==android.view.KeyEvent.ACTION_DOWN&&isRealKeyboard(event.getDevice())
           &&SDLActivity.isTextInputEvent(event)&&!nativeKeyboardActive())
            nativeTypedCharacter(event.getUnicodeChar());
    }

    /* The system's back -- the gesture, or the navigation bar's button -- is the
     * game's Esc, in its menus and in a race alike: it leaves a screen, and in a
     * race it opens the pause menu.  SDL used to take the key for a key of its
     * own, AC_BACK, which the game knows nothing of, so back did nothing at all.
     * A back button on a gamepad stays the pad's, which the player maps
     * themselves, and a mouse's stays out of it as SDL keeps it. */
    private static boolean isSystemBack(android.view.KeyEvent event) {
        return event.getKeyCode()==android.view.KeyEvent.KEYCODE_BACK
            &&!GamepadSlots.isGamepad(event.getDevice())
            &&!event.isFromSource(android.view.InputDevice.SOURCE_MOUSE);
    }

    /* With the keyboard up, back puts it away, as it does everywhere else, and
     * leaves the screen being typed into where it is.  One put away with its own
     * key is gone, though SDL is not told and still takes text: back only ends
     * that, and is Esc at once.
     *
     * Esc stays down for ESCAPE_HOLD_MS at least.  The back gesture reports its
     * key going down and up together, once the gesture is over, and a race does
     * not wait for key messages: it looks at which keys are down once a frame,
     * so an Esc let go before the next frame never paused it, while the menus,
     * which read the messages, took it.  The overlay's pause button holds its
     * key as long for the same reason. */
    private static final long ESCAPE_HOLD_MS=100;
    private final android.os.Handler backHandler=new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable escapeUp=()->SDLActivity.onNativeKeyUp(android.view.KeyEvent.KEYCODE_ESCAPE);
    private boolean backClosesKeyboard;
    private long escapeDownAt;
    private void systemBack(android.view.KeyEvent event) {
        switch(event.getAction()) {
        case android.view.KeyEvent.ACTION_DOWN:
            if(event.getRepeatCount()>0)return;
            boolean takingText=nativeKeyboardActive();
            backClosesKeyboard=takingText&&keyboardShown();
            if(!backClosesKeyboard) {
                if(takingText)nativeToggleKeyboard();
                backHandler.removeCallbacks(escapeUp);
                escapeDownAt=android.os.SystemClock.uptimeMillis();
                SDLActivity.onNativeKeyDown(android.view.KeyEvent.KEYCODE_ESCAPE);
            }
            break;
        case android.view.KeyEvent.ACTION_UP:
            if(backClosesKeyboard) {
                if(nativeKeyboardActive())nativeToggleKeyboard();
            } else {
                long held=android.os.SystemClock.uptimeMillis()-escapeDownAt;
                backHandler.postDelayed(escapeUp,Math.max(0,ESCAPE_HOLD_MS-held));
            }
            backClosesKeyboard=false;
            break;
        default:
            break;
        }
    }

    /* Whether the phone's keyboard is on the screen.  A floating one takes no
     * height, so from Android 11 on Android is asked, not its height. */
    private boolean keyboardShown() {
        if(android.os.Build.VERSION.SDK_INT<30)return keyboardHeight>0;
        android.view.WindowInsets insets=getWindow().getDecorView().getRootWindowInsets();
        return insets!=null&&insets.isVisible(android.view.WindowInsets.Type.ime());
    }

    private static final int[] GAMEPAD_AXES={
        android.view.MotionEvent.AXIS_X,android.view.MotionEvent.AXIS_Y,
        android.view.MotionEvent.AXIS_Z,android.view.MotionEvent.AXIS_RZ,
        android.view.MotionEvent.AXIS_HAT_X,android.view.MotionEvent.AXIS_HAT_Y,
        android.view.MotionEvent.AXIS_LTRIGGER,android.view.MotionEvent.AXIS_RTRIGGER,
        android.view.MotionEvent.AXIS_GAS,android.view.MotionEvent.AXIS_BRAKE,
    };

    /* A stick, trigger or hat on a gamepad, pushed well past its resting noise. */
    static boolean isGamepadMotion(android.view.MotionEvent event) {
        if(!event.isFromSource(android.view.InputDevice.SOURCE_JOYSTICK)||!GamepadSlots.isGamepad(event.getDevice()))return false;
        for(int axis:GAMEPAD_AXES)if(Math.abs(event.getAxisValue(axis))>.5f)return true;
        return false;
    }

    @Override public boolean dispatchGenericMotionEvent(android.view.MotionEvent event) {
        if(leaving)return true;
        if(touchControlsOverlay!=null&&isGamepadMotion(event)&&fromFirstPlayersPad(event.getDevice()))touchControlsOverlay.hideForGamepad();
        /* The rest of a real pointer: moving with no button down, and buttons
         * pressed while another is held, which Android reports here rather than
         * as a touch.  The wheel still goes to SDL, which the game's DirectInput
         * mouse reads as its own. */
        if(isExternalPointer(event)) {
            int action=event.getActionMasked();
            switch(action) {
            case android.view.MotionEvent.ACTION_HOVER_ENTER:
            case android.view.MotionEvent.ACTION_HOVER_MOVE:
            case android.view.MotionEvent.ACTION_BUTTON_PRESS:
            case android.view.MotionEvent.ACTION_BUTTON_RELEASE:
                tracePointer(event);
                nativeMousePointer(event.getX(),event.getY(),
                    mouseButtons(event.getButtonState())|(implicitPrimary?1:0));
                return true;
            case android.view.MotionEvent.ACTION_SCROLL:
                tracePointer(event);
                SDLActivity.onNativeMouse(0,action,event.getAxisValue(android.view.MotionEvent.AXIS_HSCROLL),
                    event.getAxisValue(android.view.MotionEvent.AXIS_VSCROLL),false);
                return true;
            default:
                return true;
            }
        }
        return super.dispatchGenericMotionEvent(event);
    }

    /* Debug mode: which pointers actually arrive, once per kind, so a device
     * that routes differently from the DualSense shows up in the log. */
    private String lastPointerTrace;
    private void tracePointer(android.view.MotionEvent event) {
        if(!AppLog.enabled())return;
        android.view.InputDevice device=event.getDevice();
        String kind="source=0x"+Integer.toHexString(event.getSource())+" tool="+event.getToolType(0)
            +" device="+(device==null?"?":device.getName());
        if(kind.equals(lastPointerTrace))return;
        lastPointerTrace=kind;
        AppLog.i(TAG,"external pointer "+kind+" action="+event.getActionMasked()+" buttons="+event.getButtonState());
    }

    /** JNI entry point, invoked only for effects issued by the game.  `slot` is
     *  the DirectInput device the effect was created on: 0 is player one, 1
     *  the second pad.  Only the phone plays them here (GameHaptics, slot 0);
     *  the pads are driven natively. */
    public void onForceFeedback(int slot, float level, float impact, float road, float roadHz,
                                float engine, float engineHz) {
        if(!phoneListens())return;
        long sent=android.os.SystemClock.uptimeMillis();
        /* `level` is everything mixed; the rest splits it into jolts and the
         * game's two textures with their rates (nfs::Gamepad::RumbleDetail),
         * of which the phone picks out what suits it.  A level
         * that waited too long for the UI thread is dropped, but a stop never is:
         * an effect runs for seconds until it is told otherwise. */
        runOnUiThread(()->{if(haptics!=null&&(!(level>0)||android.os.SystemClock.uptimeMillis()-sent<100))
            haptics.setEffects(slot,level,impact,road,roadHz,engine,engineHz);});
    }

    /* Whether what the phone's motor could play is for the UI thread at all: not while the effects are felt nowhere or
     * on the pad, or it was woken up to a hundred times a second for nothing.  The log's lines want them all. */
    private boolean phoneListens() {
        return haptics!=null&&(haptics.phoneOn()||AppLog.enabled());
    }

    /** JNI entry point, about every 40 ms while a race is drawn: how hard player
     *  one's car corners, 0 to 1, for the phone's own vibration.  A tick that
     *  waited too long for the UI thread is dropped; the next is on its way. */
    public void onPhoneTick(float turn) {
        if(!phoneListens())return;
        long sent=android.os.SystemClock.uptimeMillis();
        runOnUiThread(()->{if(haptics!=null&&android.os.SystemClock.uptimeMillis()-sent<100)haptics.setTurn(turn);});
    }

    /** JNI entry point: gamma, brightness and contrast as percentages, left
     *  changed on the game's graphics screens (port_display.cpp).  They are read
     *  back and handed to the game the next time it starts. */
    public void onDisplayAdjusted(int gamma, int brightness, int contrast) {
        GamePreferences.get(this).edit()
            .putInt(GamePreferences.GAMMA, gamma)
            .putInt(GamePreferences.BRIGHTNESS, brightness)
            .putInt(GamePreferences.CONTRAST, contrast)
            .commit();
    }

    /** The Controllers screens' Touchscreen button (port_controls_menu.cpp): the
     *  launcher's touch settings over the game, by themselves; Back there comes
     *  back here, and onResume reads what was changed. */
    public void openTouchSettings() {
        openSettings(LauncherActivity.OVER_GAME_TOUCH);
    }

    /** Their Gamepads button: the launcher's Gamepads screen, likewise. */
    public void openGamepadSettings() {
        openSettings(LauncherActivity.OVER_GAME_GAMEPADS);
    }

    private void openSettings(String screen) {
        runOnUiThread(()->{
            settingsOpen=true;
            startActivity(new android.content.Intent(this,LauncherActivity.class)
                .putExtra(LauncherActivity.EXTRA_OVER_GAME,screen)
                .putExtra(LauncherActivity.EXTRA_GAME_PADS,gamepadSlots)
                .putExtra(LauncherActivity.EXTRA_GAME_SPLIT_SCREEN,splitScreenRacing));
        });
    }

    /** Where the game's effects are felt, for the Force Feedback screens'
     *  Vibration button (port_controls_menu.cpp): the launcher's setting. */
    public String forceFeedbackOutput() {
        return GamePreferences.forceFeedback(GamePreferences.get(this));
    }

    /** The Vibration button pressed: the launcher's setting changed, as its
     *  Force Feedback screen would, and kept at once for it to read; the phone
     *  stops what it was playing when it is no longer the output. */
    public void onForceFeedbackChosen(String output) {
        SharedPreferences preferences=GamePreferences.get(this);
        GamePreferences.setForceFeedback(preferences,output);
        preferences.edit().commit();
        if(!GamePreferences.FORCE_FEEDBACK_PHONE.equals(output))
            runOnUiThread(()->{if(haptics!=null)haptics.stop();});
    }

    /** JNI entry point: the TCP/IP port chosen on the connection screen
     *  (port_connect.cpp).  Written at once, as this process ends with the game. */
    public void onNetworkPortChosen(int port) {
        GamePreferences.get(this).edit().putInt(GamePreferences.NETWORK_PORT, port).commit();
    }

    /* Android 17 keeps an app from every address of the Wi-Fi it is on, TCP and
     * UDP, to and from it, until the player allows that: no race with a phone or
     * a PC beside this one, only over the internet.  Earlier Androids have no
     * such permission. */
    private static final String LOCAL_NETWORK = "android.permission.ACCESS_LOCAL_NETWORK";
    private static final int LOCAL_NETWORK_REQUEST = 0x4c4e;
    private static final int LOCAL_NETWORK_API = 37;
    private boolean askingLocalNetwork, localNetworkExplained;

    /** Whether the Wi-Fi's own addresses are open to the game (port_connect.cpp). */
    public boolean localNetworkAllowed() {
        return android.os.Build.VERSION.SDK_INT < LOCAL_NETWORK_API
            || checkSelfPermission(LOCAL_NETWORK) == android.content.pm.PackageManager.PERMISSION_GRANTED;
    }

    /** The game's Connect Players opened (port_connect.cpp): the local network is
     *  asked for here, where it is clear what for, and never of a player who
     *  races alone. */
    public void onConnectPlayers() {
        runOnUiThread(()->{
            if(!isFinishing())watchWifi();
            if(askingLocalNetwork||isFinishing()||localNetworkAllowed())return;
            askingLocalNetwork=true;
            requestPermissions(new String[]{LOCAL_NETWORK},LOCAL_NETWORK_REQUEST);
        });
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        if(requestCode!=LOCAL_NETWORK_REQUEST){
            super.onRequestPermissionsResult(requestCode,permissions,grantResults);
            return;
        }
        askingLocalNetwork=false;
        boolean allowed=localNetworkAllowed();
        AppLog.i(TAG,"local network "+(allowed?"allowed":"refused"));
        /* Refused twice, Android answers for the player without asking, so what
         * is lost and where to allow it is said here -- once a game: a race over
         * the internet needs none of it. */
        if(allowed||localNetworkExplained||isFinishing())return;
        localNetworkExplained=true;
        new android.app.AlertDialog.Builder(this,android.R.style.Theme_DeviceDefault_Dialog_Alert)
            .setTitle(R.string.local_network_title)
            .setMessage(R.string.local_network_message)
            .setNegativeButton(android.R.string.cancel,null)
            .setPositiveButton(R.string.update_permission_open,(dialog,which)->{
                try {
                    startActivity(new android.content.Intent(
                        android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                        android.net.Uri.parse("package:"+getPackageName())));
                } catch(android.content.ActivityNotFoundException e) {
                    AppLog.w(TAG,"no settings screen: "+e);
                }
            }).show();
    }

    /* The Wi-Fi, for a connection to a machine on it (nativeSetWifiNetwork).
     * Ordinarily Android sends all the game's traffic over it and there is
     * nothing to tell.  But a Wi-Fi without the internet -- a router by itself,
     * another phone's hotspot -- is passed over for the mobile network, and a
     * machine on that Wi-Fi is not found from there.  Watched only from the
     * first Connect Players on; nothing here changes a network. */
    private android.net.ConnectivityManager.NetworkCallback wifiWatch, defaultWatch;
    private android.net.Network wifi;
    private boolean defaultIsWifi;  // or a cable, which reaches the same machines; a VPN over either as well
    private long wifiTold;

    private static boolean overWifi(android.net.NetworkCapabilities capabilities) {
        return capabilities!=null&&(capabilities.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)
            ||capabilities.hasTransport(android.net.NetworkCapabilities.TRANSPORT_ETHERNET));
    }

    private void watchWifi() {
        android.net.ConnectivityManager networks=getSystemService(android.net.ConnectivityManager.class);
        if(networks==null||wifiWatch!=null)return;
        defaultWatch=new android.net.ConnectivityManager.NetworkCallback() {
            @Override public void onCapabilitiesChanged(android.net.Network network,
                                                        android.net.NetworkCapabilities capabilities) {
                defaultIsWifi=overWifi(capabilities);
                tellWifi();
            }
            @Override public void onLost(android.net.Network network) {
                defaultIsWifi=false;
                tellWifi();
            }
        };
        wifiWatch=new android.net.ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(android.net.Network network) {
                wifi=network;
                AppLog.i(TAG,"network: Wi-Fi connected"+(wifiGone==0?"":" again, after "
                    +(android.os.SystemClock.elapsedRealtime()-wifiGone)+" ms"));
                wifiGone=0;
                tellWifi();
            }
            @Override public void onLost(android.net.Network network) {
                if(!network.equals(wifi))return;
                wifi=null;
                wifiGone=android.os.SystemClock.elapsedRealtime();
                AppLog.i(TAG,"network: Wi-Fi lost");
                tellWifi();
            }
        };
        try {
            // Known before the first callback, or the Wi-Fi's own would be taken for one passed over.
            defaultIsWifi=overWifi(networks.getNetworkCapabilities(networks.getActiveNetwork()));
            networks.registerDefaultNetworkCallback(defaultWatch,backHandler);
            networks.registerNetworkCallback(new android.net.NetworkRequest.Builder()
                .addTransportType(android.net.NetworkCapabilities.TRANSPORT_WIFI)
                .removeCapability(android.net.NetworkCapabilities.NET_CAPABILITY_INTERNET).build(),
                wifiWatch,backHandler);
        } catch(RuntimeException refused) {
            AppLog.w(TAG,"the Wi-Fi not watched: "+refused);
        }
        if(AppLog.enabled())backHandler.post(wifiSaid);
    }

    /* Debug mode's log: how good the Wi-Fi is, looked at every five seconds
     * from the first Connect Players on and written when it has changed, for a
     * network race that goes in jerks.  Nothing of which network it is. */
    private static final long WIFI_SAY_MS=5000;
    private long wifiGone;  // when it was lost, 0 while it is there
    private int saidFrequency, saidSignal, saidSpeed;
    private final Runnable wifiSaid=this::sayWifi;

    @SuppressWarnings("deprecation")  // the one way that Android 8 to 17 all have
    private void sayWifi() {
        if(wifiWatch==null)return;
        android.net.wifi.WifiManager manager=
            (android.net.wifi.WifiManager)getApplicationContext().getSystemService(Context.WIFI_SERVICE);
        android.net.wifi.WifiInfo info=wifi==null||manager==null?null:manager.getConnectionInfo();
        if(info!=null&&info.getFrequency()>0
                &&(info.getFrequency()!=saidFrequency||Math.abs(info.getRssi()-saidSignal)>=4
                    ||info.getLinkSpeed()!=saidSpeed)) {
            saidFrequency=info.getFrequency();
            saidSignal=info.getRssi();
            saidSpeed=info.getLinkSpeed();
            AppLog.i(TAG,"network: Wi-Fi at "+saidFrequency+" MHz, signal "+saidSignal+" dBm, link "+saidSpeed+" Mbit/s");
        }
        backHandler.postDelayed(wifiSaid,WIFI_SAY_MS);
    }

    private void tellWifi() {
        long handle=wifi==null||defaultIsWifi?0:wifi.getNetworkHandle();
        if(handle==wifiTold)return;
        wifiTold=handle;
        AppLog.i(TAG,handle!=0?"network: a Wi-Fi that is not the default network":"network: no Wi-Fi passed over");
        try {
            nativeSetWifiNetwork(handle);
        } catch(UnsatisfiedLinkError notLoaded) {
            // SDLActivity could not load the game library, and says so itself.
        }
    }

    private void unwatchWifi() {
        if(wifiWatch==null)return;
        android.net.ConnectivityManager networks=getSystemService(android.net.ConnectivityManager.class);
        for(android.net.ConnectivityManager.NetworkCallback watch:
                new android.net.ConnectivityManager.NetworkCallback[]{defaultWatch,wifiWatch}) {
            try {
                networks.unregisterNetworkCallback(watch);
            } catch(IllegalArgumentException notRegistered) {
                // Refused in watchWifi.
            }
        }
        wifiWatch=defaultWatch=null;
        backHandler.removeCallbacks(wifiSaid);
    }

    /** Whether the player is driving, from the game itself (nfs3hp_main.cpp):
     *  the on-screen controls carry the racing layout while a race is running
     *  with nothing over it, and the menu layout the rest of the time -- in the
     *  front end, and while a menu stands over a race. */
    public void onGameDriving(boolean driving) {
        runOnUiThread(()->{if(touchControlsOverlay!=null)touchControlsOverlay.setMenuMode(!driving);});
    }

    /** Two players race on one screen, from the game itself (nfs3hp_main.cpp),
     *  its pause included: meanwhile each pad keeps its player
     *  (GamepadSlots.InGame).  The race over, the slots go by the usual rule
     *  again, so a player who is left with one pad drives with it. */
    public void onSplitScreenRacing(boolean on) {
        runOnUiThread(()->{
            if(splitScreenRacing==on)return;
            splitScreenRacing=on;
            if(!on)pushGamepadSlots();
        });
    }

    /** The game is taking text (nfs3hp_main.cpp, textEntryTick): a name, an
     *  address, a chat message.  The phone's keyboard comes up at once, of the
     *  kind the text wants, however the box was opened, and goes away when the
     *  typing is over, so a player never has to ask for it.  Raised through
     *  SDL, as the overlay's own keyboard button is -- a keyboard raised behind
     *  SDL's back deletes but types nothing -- and from the UI thread, which is
     *  where that has to happen.  Never while a real keyboard is connected.
     *  Going away is unconditional. */
    public void onTextEntry(boolean typing) {
        runOnUiThread(()->{
            if(typing&&realKeyboardConnected())return;
            if(typing!=nativeKeyboardActive())nativeToggleKeyboard();
        });
    }

    /** A finger on the picture while the game's name box is up (nfs3hp_main.cpp):
     *  on the line being typed in, the keyboard comes back if it was put away;
     *  anywhere else it goes away, as a tap beside a field does everywhere.  The
     *  tap still reaches the game, so one on Ok or Cancel does what it says as
     *  well. */
    public void onTextFieldTap(boolean inside) {
        runOnUiThread(()->{
            boolean wanted=inside&&!realKeyboardConnected();
            if(wanted!=nativeKeyboardActive())nativeToggleKeyboard();
            else if(wanted&&mTextEdit!=null) {
                // Put away with the keyboard's own button, which SDL is not told of: shown again.
                mTextEdit.requestFocus();
                ((android.view.inputmethod.InputMethodManager)getSystemService(INPUT_METHOD_SERVICE))
                    .showSoftInput(mTextEdit,0);
            }
        });
    }

    /** The game has made a new player's settings (nfs3hp_main.cpp): it found
     *  no settings file, or none it would take, and has chosen what suits the
     *  machine.  The phone's go over them here, in the block the game keeps,
     *  as an import puts them into a settings file that came with the data;
     *  the game then saves the file itself.  On the game's thread, before its
     *  first menu is drawn.  Returns whether the block was changed. */
    public boolean onFirstSettings(byte[] config) {
        boolean laid=ControlProfile.firstStart(config,driving,getExternalFilesDir(null));
        AppLog.i(TAG,laid?"a new player's settings: the phone's, "+driving
            :"a new player's settings: not a settings block, left as the game made it");
        return laid;
    }

    /** The game's Reset to Defaults (native_frontend_options.cpp): its own
     *  defaults for two pads suit neither the touch controls nor the second
     *  player, so the port's go over them in the block the game keeps, for one
     *  player or for split screen, whichever its Controllers screen shows.  On
     *  the game's thread.  Returns whether the block was changed. */
    public boolean onControlsReset(byte[] config,boolean splitScreen) {
        boolean laid=ControlProfile.reset(config,driving,splitScreen);
        AppLog.i(TAG,(splitScreen?"split screen's controls":"the controls")+" reset to the port's, "+driving);
        return laid;
    }

    /** How the players drive has changed since the game's controls were laid, or
     *  may have (controlsTick in nfs3hp_main.cpp): they are brought after it in
     *  the block the game keeps, or in what an open Controllers screen would put
     *  back.  On the game's thread.  Returns whether the block was changed. */
    public boolean onControlsChanged(byte[] config) {
        boolean laid=ControlProfile.lay(config,driving);
        if(laid)AppLog.i(TAG,"the game's controls: "+driving);
        return laid;
    }

    /* Which of the racing layout's buttons player one's car can use, from the
     * game (nfs3hp_main.cpp): the gears only with a manual gearbox, the spike
     * strip only in a police car.  Kept for an overlay made afterwards. */
    private boolean raceGears=true,raceSpikes=true;
    public void onRaceControls(boolean gears,boolean spikes) {
        runOnUiThread(()->{
            raceGears=gears;raceSpikes=spikes;
            if(touchControlsOverlay!=null)touchControlsOverlay.setRaceControls(gears,spikes);
        });
    }

    /** Invoked by the menu overlay. SDL's hidden edit view forwards committed
     * text as SDL_TEXT_INPUT, which the Win32 bridge exposes as WM_CHAR. */
    /* The same button opens and closes, and both ways go through SDL rather
     * than SDLActivity.showTextInput(): raising the Android keyboard on its own
     * leaves SDL's text input inactive, and SDL then drops every character while
     * still passing backspace through as a key event.  Which way to go is asked
     * of SDL too, not remembered here -- the system back key closes the keyboard
     * as well, and a flag kept privately in Java would go stale exactly then,
     * leaving a button that does nothing. */
    void showTouchKeyboard() {
        nativeToggleKeyboard();
    }

    /* A finger on the game's picture, in window pixels: TouchPointer.LANDED,
     * MOVED, LIFTED or TAKEN_AWAY.  The game decides what it does by what is
     * under it, and moves its own pointer there -- see nfs3hp_main.cpp. */
    private static native void nativeScreenTouch(int action, float x, float y);
    private static native boolean nativeMoviePlaying();
    private static native boolean nativeTimeStands();
    private static native boolean nativeSkipMovie();
    /* The finger on the touchpad instead: how far it slid, in window pixels,
     * and whether it holds the button (bit 0). */
    private static native void nativeTouchpad(float dx, float dy, int buttons);
    /* A real mouse, in window pixels, with its buttons: bit 0 left, 1 right,
     * 2 middle. */
    private static native void nativeMousePointer(float x, float y, int buttons);
    private static native void nativeToggleKeyboard();
    private static native boolean nativeKeyboardActive();
    private static native void nativeKeyboardHeight(int pixels);
    /* The game's window has the focus, or has lost it to the notification
     * shade, a system window or another app beside it. */
    private static native void nativeWindowFocus(boolean focus);
    /* A character typed on a real keyboard, as Unicode has it. */
    private static native void nativeTypedCharacter(int character);
    private static native void nativeSetGamepadSlots(String first, String second);
    /* What a slot's pad does in a race (GamepadButtons.raceValues), chosen anew over the running game. */
    private static native void nativeSetGamepadButtons(int slot, String[] values);
    /* How the players drive may have changed: the game asks onControlsChanged on one of its next frames. */
    private static native void nativeControlsChanged();
    /* One of the racing layout's controls, by what it is for (ControlProfile.function), pressed or let go:
     * the game has it as whatever is bound to that. */
    static native void nativeTouchControl(int function, boolean down);
    private static native void nativeSetHeadphones(boolean on);
    /* The display's refresh rate as it is now, in Hz. */
    private static native void nativeDisplayRate(float hz);
    /* Network.getNetworkHandle() of the Wi-Fi while it is not the default
     * network, else 0. */
    private static native void nativeSetWifiNetwork(long handle);

    /* Whether sound can be going out over Bluetooth: Android sends media there
     * whenever such an output is connected. */
    private static boolean bluetoothOutput(android.media.AudioManager audio) {
        for(android.media.AudioDeviceInfo device:audio.getDevices(android.media.AudioManager.GET_DEVICES_OUTPUTS)) {
            int type=device.getType();
            if(type==android.media.AudioDeviceInfo.TYPE_BLUETOOTH_A2DP
               ||type==android.media.AudioDeviceInfo.TYPE_BLUETOOTH_SCO
               ||type==26/* TYPE_BLE_HEADSET, API 31 */||type==27/* TYPE_BLE_SPEAKER */)
                return true;
        }
        return false;
    }

    private void setEnv(String name, String value)
    {
        try
        {
            Os.setenv(name, value, true);
            AppLog.i(TAG, "set " + name + "=" + value);
        }
        catch (Exception e)
        {
            AppLog.w(TAG, "Os.setenv(" + name + ") failed", e);
        }
    }

    /* The display's fastest refresh at the resolution it runs at, in frames a second (Android 11
     * and later). */
    @android.annotation.TargetApi(30)
    private float fastestRefresh()
    {
        android.view.Display display = getDisplay();
        android.view.Display.Mode current = display.getMode();
        float fastest = current.getRefreshRate();
        for (android.view.Display.Mode mode : display.getSupportedModes())
        {
            if (mode.getPhysicalWidth() == current.getPhysicalWidth()
                && mode.getPhysicalHeight() == current.getPhysicalHeight())
                fastest = Math.max(fastest, mode.getRefreshRate());
        }
        return fastest;
    }

    private final class GameSurface extends SDLSurface
    {
        final TouchPointer pointer;
        final TouchpadPointer touchpad;
        GameSurface(Context context)
        {
            super(context);
            pointer = new TouchPointer(NFS3Activity::nativeScreenTouch);
            touchpad = new TouchpadPointer(this, NFS3Activity::nativeTouchpad);
        }

        void cancelPointer() {
            pointer.cancel();
            touchpad.cancel();
        }

        /* No accelerometer: nothing in the game reads it, and its fifty events a second were each worked through on
         * the UI thread and handed to SDL all race long.  SDL has the screen's turning half round from it as well:
         * that comes from the display itself (tellRotation). */
        @Override protected void enableSensor(int type, boolean enabled) {}

        /* No system arrow over the game.  The game draws its own cursor, and a
         * finger puts it exactly where it touched, so Android's pointer would be
         * a second cursor sitting somewhere else. */
        @Override public android.view.PointerIcon onResolvePointerIcon(android.view.MotionEvent event, int pointerIndex) {
            return android.view.PointerIcon.getSystemIcon(getContext(), android.view.PointerIcon.TYPE_NULL);
        }

        @Override public boolean onTouch(android.view.View v, android.view.MotionEvent event) {
            /* A real pointer never gets this far: dispatchTouchEvent hands it
             * to the game first.  Touch switched off: the finger is taken here,
             * so SDL does not turn it into a mouse of its own either. */
            if(!touchEnabled)
                return true;
            if(event.getToolType(0)==android.view.MotionEvent.TOOL_TYPE_MOUSE)
                return super.onTouch(v,event);
            // A finger, or a stylus, which works the pointer as a finger does.
            return touchpadPointer?touchpad.onTouch(event):pointer.onTouch(event);
        }

        /* Told here, not to the activity: Samsung's Android keeps from an activity
         * in front that the notification shade has taken its window's focus
         * (DecorView), and tells the views. */
        @Override public void onWindowFocusChanged(boolean focus) {
            super.onWindowFocusChanged(focus);
            if(!focus)cancelPointer();
            if(haptics!=null){if(focus)haptics.resume();else haptics.pause();}
            nativeWindowFocus(focus);
        }

        @Override
        public void surfaceCreated(SurfaceHolder holder)
        {
            super.surfaceCreated(holder);
            post(NFS3Activity.this::attachTouchControls);
        }

        @Override
        public void surfaceChanged(SurfaceHolder holder, int format, int width, int height)
        {
            // The game over, SDL would take a surface made again for a new game's and start one (handleNativeState).
            if (leaving)
                return;
            super.surfaceChanged(holder, format, width, height);
            post(NFS3Activity.this::attachTouchControls);
            /* Normal: the game keeps 64 frames a second by the clock
             * (Renderer::paceFrame), and the display is asked for the same, so
             * it picks the refresh that suits it best.  Unlimited: the display
             * is asked for its fastest refresh, which the game then draws at. */
            if (android.os.Build.VERSION.SDK_INT >= 30)
            {
                try
                {
                    holder.getSurface().setFrameRate(fpsCap > 0 ? fpsCap : fastestRefresh(),
                        fpsCap > 0 ? android.view.Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE
                                   : android.view.Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
                }
                catch (RuntimeException e)
                {
                    AppLog.w(TAG, "display rate not set: " + e);
                }
            }
            tellDisplayRate();  // as it is till the one asked for is there (displayListener)
        }
    }
}
