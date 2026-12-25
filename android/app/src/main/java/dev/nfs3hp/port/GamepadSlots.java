package dev.nfs3hp.port;

import android.content.SharedPreferences;
import android.view.InputDevice;
import android.view.MotionEvent;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/**
 * Which physical pad is Gamepad 1 and which is Gamepad 2.
 *
 * The game always sees two DirectInput devices, and what a pad's buttons do is
 * set per slot (GamepadButtons). The one thing neither can know is which of the
 * pads Android has attached belongs to which player, and that is all this
 * decides.
 *
 * Pads are remembered by their Android input-device descriptor: the device id
 * changes every time a Bluetooth pad reconnects and the name is the same for
 * two pads of one model, but the descriptor survives reconnects and reboots and
 * tells identical pads apart. The native side recognises the same descriptor
 * through the fingerprint SDL keeps of it in the joystick GUID.
 *
 * Assignments describe hardware on this particular phone, so they are left out
 * of the launcher-settings export on purpose, like the data-set keys.
 */
final class GamepadSlots
{
    static final int COUNT = 2;

    private static final String[] DESCRIPTOR = { "gamepad_slot_1", "gamepad_slot_2" };
    /* Kept beside the descriptor only to name a pad that is not connected
     * right now; the descriptor itself means nothing to a player. */
    private static final String[] NAME = { "gamepad_slot_1_name", "gamepad_slot_2_name" };

    private GamepadSlots() {}

    /** A pad as the resolver needs it -- nothing Android-specific, so the
     *  rules below can be checked without real hardware. */
    static final class Pad
    {
        final int id;
        final String descriptor;
        final String name;

        Pad(int id, String descriptor, String name)
        {
            this.id = id;
            this.descriptor = descriptor;
            this.name = name;
        }
    }

    /** "" while the slot is automatic. */
    static String assigned(SharedPreferences preferences, int slot)
    {
        return preferences.getString(DESCRIPTOR[slot], "");
    }

    static String assignedName(SharedPreferences preferences, int slot)
    {
        return preferences.getString(NAME[slot], "");
    }

    /** Pins a pad to a slot. A pad belongs to one player at a time, so if the
     *  other slot had it, that slot goes back to automatic. */
    static void assign(SharedPreferences preferences, int slot, String descriptor, String name)
    {
        SharedPreferences.Editor edit = preferences.edit();
        for (int other = 0; other < COUNT; ++other)
        {
            if (other != slot && descriptor.equals(assigned(preferences, other)))
                edit.remove(DESCRIPTOR[other]).remove(NAME[other]);
        }
        edit.putString(DESCRIPTOR[slot], descriptor).putString(NAME[slot], name).apply();
    }

    static void useAutomatic(SharedPreferences preferences, int slot)
    {
        preferences.edit().remove(DESCRIPTOR[slot]).remove(NAME[slot]).apply();
    }

    static boolean isGamepad(InputDevice device)
    {
        return claimsGamepad(device) && !isFingerprintSensor(device.getName()) && !isSystemsOwn(device);
    }

    /** Whether Android calls it a gamepad, as it does some things that are none:
     *  those are no keyboard to type on either. */
    static boolean claimsGamepad(InputDevice device)
    {
        if (device == null || device.isVirtual())
            return false;
        String descriptor = device.getDescriptor();
        return descriptor != null && !descriptor.isEmpty()
            && (device.supportsSource(InputDevice.SOURCE_GAMEPAD)
                || device.supportsSource(InputDevice.SOURCE_JOYSTICK));
    }

    // The names logged already: isGamepad is asked at every press.
    private static final Set<String> refused = Collections.synchronizedSet(new HashSet<>());

    private static void refuse(String name, String why)
    {
        if (refused.add(name))
            AppLog.i("GamepadSlots", "not a gamepad: " + name + why);
    }

    /* On some phones the fingerprint sensor reports itself as a joystick.  SDL
     * leaves such a device out by the same name (SDL_gamepad.c): counted here,
     * it would hold a slot and the game would never hear from it. */
    static boolean isFingerprintSensor(String name)
    {
        if (name == null || !name.startsWith("uinput-"))
            return false;
        refuse(name, "");
        return true;
    }

    /* A device the system makes for itself with a pad's buttons among its keys:
     * a TV box's voice search, "virtual-search", held Gamepad 2 on an X3, and
     * would have been Gamepad 1 with no pad attached.  It has no maker's and no
     * product's number, which a pad over USB or Bluetooth tells, and no stick;
     * a virtual pad with a stick stays a pad.  The hat is not counted, as in
     * SDL's own mask of the axes. */
    private static boolean isSystemsOwn(InputDevice device)
    {
        if (device.getVendorId() != 0 || device.getProductId() != 0)
            return false;
        int axes = 0;
        for (InputDevice.MotionRange range : device.getMotionRanges())
        {
            if ((range.getSource() & InputDevice.SOURCE_CLASS_JOYSTICK) != 0
                && range.getAxis() != MotionEvent.AXIS_HAT_X && range.getAxis() != MotionEvent.AXIS_HAT_Y)
                ++axes;
        }
        if (axes >= 2)
            return false;
        refuse(String.valueOf(device.getName()), String.format(Locale.ROOT, " (0000:0000, axes: %d)", axes));
        return true;
    }

    /** Physical gamepads attached right now, in Android device-id order --
     *  which is the order Android handed them out, oldest connection first. */
    static List<Pad> attached()
    {
        int[] ids = InputDevice.getDeviceIds();
        Arrays.sort(ids);
        List<Pad> pads = new ArrayList<>();
        for (int id : ids)
        {
            InputDevice device = InputDevice.getDevice(id);
            if (isGamepad(device))
                pads.add(new Pad(id, device.getDescriptor(), device.getName()));
        }
        return pads;
    }

    /**
     * The pad each slot gets. Pinned slots go first and take only their own
     * pad: a pinned slot whose pad is missing stays empty rather than grabbing
     * another one, so if the second player's pad drops out mid-race the first
     * player's pad is not handed over to them. Automatic slots then share what
     * is left, in connection order.
     */
    static Pad[] resolve(String[] assigned, List<Pad> attached)
    {
        Pad[] slots = new Pad[COUNT];
        boolean[] taken = new boolean[attached.size()];
        for (int slot = 0; slot < COUNT; ++slot)
        {
            if (assigned[slot].isEmpty())
                continue;
            for (int i = 0; i < attached.size(); ++i)
            {
                if (!taken[i] && attached.get(i).descriptor.equals(assigned[slot]))
                {
                    slots[slot] = attached.get(i);
                    taken[i] = true;
                    break;
                }
            }
        }
        int next = 0;
        for (int slot = 0; slot < COUNT; ++slot)
        {
            if (!assigned[slot].isEmpty())
                continue;
            while (next < attached.size() && taken[next])
                ++next;
            if (next < attached.size())
            {
                slots[slot] = attached.get(next);
                taken[next] = true;
                ++next;
            }
        }
        return slots;
    }

    static Pad[] resolve(SharedPreferences preferences)
    {
        return resolve(assigned(preferences), attached());
    }

    /** What each slot is pinned to, "" while it is automatic. */
    static String[] assigned(SharedPreferences preferences)
    {
        String[] assigned = new String[COUNT];
        for (int slot = 0; slot < COUNT; ++slot)
            assigned[slot] = assigned(preferences, slot);
        return assigned;
    }

    /**
     * The slots of a running game, from one attach or detach to the next.
     *
     * While two players race on one screen the pads keep their slots: resolve()
     * fills the slots from the first one up, so when the first player's pad fell
     * asleep the second player's would drive the first one's car. An automatic
     * slot then waits for the pad it had. Another pad takes its place only if it
     * was attached after that one left, so a spare pad that lay there all along
     * does not take the car of a pad that is about to wake up. Pinned slots
     * are as in resolve(), and so is everything outside such a race: a player
     * left with one pad drives with it, whichever it is. But the pads of two
     * players, both still there, never change places.
     *
     * Slots pinned or let go in the launcher, over such a race too, go once by
     * the usual rule: as the Gamepads screen showed them.  That screen, opened
     * over the game, goes by a copy of this (LauncherActivity.pads).
     */
    static final class InGame implements java.io.Serializable
    {
        // The descriptor each slot had last, kept through a split-screen race while its pad is away.
        private final String[] last = { "", "" };
        // The ids of the pads attached the last time: a pad that comes back has a new one.
        private final HashSet<Integer> seen = new HashSet<>();
        private String[] pinned;  // what the slots were pinned to the last time

        InGame() {}

        InGame(InGame other)
        {
            System.arraycopy(other.last, 0, last, 0, COUNT);
            seen.addAll(other.seen);
            pinned = other.pinned;
        }

        Pad[] update(String[] assigned, List<Pad> attached, boolean splitScreen)
        {
            boolean changed = pinned != null && !Arrays.equals(pinned, assigned);
            if (changed)
                splitScreen = false;
            pinned = assigned.clone();
            Pad[] slots = splitScreen ? keep(assigned, attached) : resolve(assigned, attached);
            // A pad that came back during the race is the newest one after it: the two players stay as they raced.
            if (!splitScreen && !changed && assigned[0].isEmpty() && assigned[1].isEmpty()
                && !last[0].equals(last[1]))
            {
                List<Pad> free = new ArrayList<>(attached);
                Pad first = take(free, last[0]), second = take(free, last[1]);
                if (first != null && second != null)
                    slots = new Pad[] { first, second };
            }
            for (int slot = 0; slot < COUNT; ++slot)
            {
                if (slots[slot] != null)
                    last[slot] = slots[slot].descriptor;
                else if (!splitScreen)
                    last[slot] = "";
            }
            seen.clear();
            for (Pad pad : attached)
                seen.add(pad.id);
            return slots;
        }

        private Pad[] keep(String[] assigned, List<Pad> attached)
        {
            Pad[] slots = new Pad[COUNT];
            List<Pad> free = new ArrayList<>(attached);
            for (int slot = 0; slot < COUNT; ++slot)
                if (!assigned[slot].isEmpty())
                    slots[slot] = take(free, assigned[slot]);
            for (int slot = 0; slot < COUNT; ++slot)
                if (assigned[slot].isEmpty())
                    slots[slot] = take(free, last[slot]);
            free.removeIf(pad -> seen.contains(pad.id));
            for (int slot = 0; slot < COUNT; ++slot)
                if (slots[slot] == null && assigned[slot].isEmpty() && !free.isEmpty())
                    slots[slot] = free.remove(0);
            return slots;
        }

        private static Pad take(List<Pad> free, String descriptor)
        {
            for (int i = 0; i < free.size(); ++i)
                if (free.get(i).descriptor.equals(descriptor))
                    return free.remove(i);
            return null;
        }
    }

    static InputDevice device(Pad pad)
    {
        return pad == null ? null : InputDevice.getDevice(pad.id);
    }
}
