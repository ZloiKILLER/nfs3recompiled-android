package dev.nfs3hp.port;

import android.content.Context;
import android.content.SharedPreferences;

import java.util.Locale;

/**
 * What each button of each pad does.
 *
 * A pad's sticks and triggers are the game's axes; its buttons are set to
 * actions.  What is behind an action the native side finds as it is pressed:
 * the key or the axis the game has bound to it for the pad's player, player one
 * for the first pad and split screen's second player for the second.  That is
 * what lets both pads share one list of actions and one set of defaults, and
 * what a player binds in the game's Controllers screen go on working.
 *
 * A pad set to Digital drives a race as a keyboard does instead: its D-pad
 * steers, accelerates and brakes and its triggers work the pedals, whatever the
 * D-pad is set to here, and the game has them on keys (ControlProfile.wanted).
 * Only in a race: the menus are the same either way.
 *
 * Resolved here into final values for the native side, which reads them as
 * NFS_GAMEPAD<n>_<BUTTON> (s_padButtons in sdl-backend/gamepad.cpp).
 */
final class GamepadButtons
{
    /* Order and names match the native table. */
    static final String[] BUTTON_IDS = {
        "south", "east", "west", "north", "left_shoulder", "right_shoulder",
        "left_stick", "right_stick", "back", "start",
        "dpad_up", "dpad_down", "dpad_left", "dpad_right",
    };

    /* What the D-pad does in a race on a pad set to Digital, parallel to
     * BUTTON_IDS: null for a button that keeps what it is set to. */
    private static final String[] DIGITAL_ACTIONS = {
        null, null, null, null, null, null,
        null, null, null, null,
        "accelerate", "brake", "steer_left", "steer_right",
    };

    /* The triggers, which the native table lists after the buttons.  They are
     * the pedals' axis, and where the game has the pedals on keys -- always on a
     * pad set to Digital -- they press those. */
    static final String[] TRIGGER_IDS = { "left_trigger", "right_trigger" };
    private static final String[] TRIGGER_ACTIONS = { "brake", "accelerate" };

    /* The stick pushed left and right, which the native table lists last.  It
     * is the steering axis, and presses the steering's keys where the game has
     * those; on a pad set to Digital it does nothing. */
    static final String[] STICK_IDS = { "stick_left", "stick_right" };
    private static final String[] STICK_ACTIONS = { "steer_left", "steer_right" };

    static final String NONE = "none";

    static final String[] ACTION_IDS = {
        NONE, "steer_left", "steer_right", "accelerate", "brake",
        "handbrake", "gear_up", "gear_down", "camera", "horn", "look_behind",
        "recover", "spike_strip", "headlights",
        "menu_up", "menu_down", "menu_left", "menu_right", "confirm", "pause",
    };

    /* Parallel to BUTTON_IDS, and for a race: the face buttons where a driving
     * hand expects them -- the handbrake under the thumb on the right, the
     * spikes beside it, look behind where a hand rests, the camera on top --
     * Start for the pause menu, and Share for the one thing a race asks for
     * when it has gone wrong, putting the car back on the road.  Every action
     * now has a button; none of them is the one the menus need, because a
     * button means something else there (MENU_KEYS). */
    static final String[] DEFAULT_ACTIONS = {
        "look_behind", "handbrake", "spike_strip", "camera", "gear_down", "gear_up",
        "horn", "headlights", "recover", "pause",
        "menu_up", "menu_down", "menu_left", "menu_right",
    };

    /* What the same buttons send outside a race, parallel to BUTTON_IDS: the
     * face buttons a console player reaches for without looking -- the lower
     * one confirms, the right one goes back -- Start confirms as well, Share
     * goes back, and the D-pad moves the highlight.  The rest are quiet: a
     * menu has nothing for a handbrake, and a replay being watched has nothing
     * for any of them.  Fixed rather than set per button, so the screen that
     * sets up a pad stays one screen about driving. */
    private static final String[] MENU_KEYS = {
        "Return", "Escape", "", "", "", "",
        "", "", "Escape", "Return",
        "Up", "Down", "Left", "Right",
    };

    /* What the buttons were set to before they knew about menus: pause on
     * Share and confirm on Start, which a race has no use for either way, and
     * the handbrake, the spikes and the reset one button to the left of where
     * they are now.  A pad still on exactly that set is moved to the new one;
     * a pad the player has arranged themselves is left alone.  Once: from then
     * on one button set to what it was then is the player's choice too. */
    private static final String[] SUPERSEDED_ACTIONS = {
        "handbrake", "spike_strip", "recover", "camera", "gear_down", "gear_up",
        "horn", "headlights", "pause", "confirm",
        "menu_up", "menu_down", "menu_left", "menu_right",
    };

    /** Set once the pads are on the new set; goes with an export of the
     *  launcher's settings, so one from before that is moved as well. */
    static final String DEFAULTS_MOVED = "gamepad_buttons_moved";

    static void migrateDefaults(SharedPreferences preferences)
    {
        if (preferences.getBoolean(DEFAULTS_MOVED, false))
            return;
        for (int slot = 0; slot < GamepadSlots.COUNT; ++slot)
        {
            boolean asShipped = true;
            for (int button = 0; button < BUTTON_IDS.length && asShipped; ++button)
            {
                String saved = preferences.getString(preferenceKey(slot, BUTTON_IDS[button]), null);
                asShipped = saved == null || saved.equals(SUPERSEDED_ACTIONS[button]);
            }
            if (asShipped)
                reset(preferences, slot);
        }
        preferences.edit().putBoolean(DEFAULTS_MOVED, true).apply();
    }

    private GamepadButtons() {}

    static String preferenceKey(int slot, String buttonId)
    {
        return "gamepad" + (slot + 1) + "_button_" + buttonId;
    }

    static String action(SharedPreferences preferences, int slot, int button)
    {
        String action = preferences.getString(preferenceKey(slot, BUTTON_IDS[button]),
            DEFAULT_ACTIONS[button]);
        for (String known : ACTION_IDS)
            if (known.equals(action))
                return action;
        return DEFAULT_ACTIONS[button];
    }

    static void setAction(SharedPreferences preferences, int slot, int button, String action)
    {
        preferences.edit().putString(preferenceKey(slot, BUTTON_IDS[button]), action).apply();
    }

    static void reset(SharedPreferences preferences, int slot)
    {
        SharedPreferences.Editor edit = preferences.edit();
        for (String button : BUTTON_IDS)
            edit.remove(preferenceKey(slot, button));
        edit.apply();
    }

    /** Whether the pad in this slot drives a race on keys (Digital) rather than
     *  on its stick and triggers (Analog, the default). */
    static boolean digital(SharedPreferences preferences, int slot)
    {
        return preferences.getBoolean(GamePreferences.GAMEPAD_DIGITAL[slot], false);
    }

    static void setDigital(SharedPreferences preferences, int slot, boolean digital)
    {
        preferences.edit().putBoolean(GamePreferences.GAMEPAD_DIGITAL[slot], digital).apply();
    }

    /** What a button does in a race on a pad set to Digital, in place of what
     *  it is set to; null for a button that keeps its own. */
    static String digitalAction(int button)
    {
        return DIGITAL_ACTIONS[button];
    }

    /** What a button does while a race is driven (NFS_GAMEPAD&lt;n&gt;_&lt;BUTTON&gt;):
     *  what it is set to, or on a pad set to Digital the D-pad's driving. */
    static String raceValue(SharedPreferences preferences, int slot, int button)
    {
        boolean driving = digital(preferences, slot) && DIGITAL_ACTIONS[button] != null;
        return environmentValue(driving ? DIGITAL_ACTIONS[button] : action(preferences, slot, button));
    }

    /** Everything a slot's pad does in a race, in the native table's order:
     *  BUTTON_IDS, TRIGGER_IDS, STICK_IDS. */
    static String[] raceValues(SharedPreferences preferences, int slot)
    {
        String[] values = new String[BUTTON_IDS.length + TRIGGER_IDS.length + STICK_IDS.length];
        int at = 0;
        for (int button = 0; button < BUTTON_IDS.length; ++button)
            values[at++] = raceValue(preferences, slot, button);
        for (String action : TRIGGER_ACTIONS)
            values[at++] = environmentValue(action);
        for (String action : STICK_ACTIONS)
            values[at++] = digital(preferences, slot) ? "" : environmentValue(action);
        return values;
    }

    static String environmentName(int slot, String buttonId)
    {
        return "NFS_GAMEPAD" + (slot + 1) + "_" + buttonId.toUpperCase(Locale.ROOT);
    }

    /** The same button outside a race: the native side reads this one while a
     *  menu or a replay is on the screen (NFS_GAMEPAD&lt;n&gt;_&lt;BUTTON&gt;_UI). */
    static String menuEnvironmentName(int slot, String buttonId)
    {
        return environmentName(slot, buttonId) + "_UI";
    }

    static String menuEnvironmentValue(int button)
    {
        return MENU_KEYS[button];
    }

    /** "race:" and an action of driving, for the native side to look up what the
     *  game has bound to it; an SDL key name; or "" for a button that does
     *  nothing. */
    static String environmentValue(String action)
    {
        if (ControlProfile.function(action) >= 0)
            return "race:" + action;
        switch (action)
        {
        case "menu_up":     return "Up";
        case "menu_down":   return "Down";
        case "menu_left":   return "Left";
        case "menu_right":  return "Right";
        case "confirm":     return "Return";
        case "pause":       return "Escape";
        default:            return "";
        }
    }

    /* Labels live in res/values/mapping_labels.xml, index-parallel to the id
     * arrays above; only the ids are ever stored. */
    static String[] buttonLabels(Context context)
    {
        return context.getResources().getStringArray(R.array.pad_button_labels);
    }

    static String[] actionLabels(Context context)
    {
        return context.getResources().getStringArray(R.array.pad_action_labels);
    }
}
