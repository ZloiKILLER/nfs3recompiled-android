#ifndef LIB_GAMEPAD_H_
#define LIB_GAMEPAD_H_

#include <lib/app.h>
#include <SDL3/SDL.h>
#include <array>
#include <string>
#include <vector>


namespace nfs
{

enum InputType
{
    InputType_Keyboard,
    InputType_Mouse,
    InputType_Gamepad
};

class Input
{
public:
    virtual ~Input() = default;
    virtual nfs::u32 getButtonCount() const;
    virtual nfs::u32 getAxesCount() const;
    static void poll();
};

class Keyboard : public Input
{
};

/* Standard c_dfDIMouse object offsets (from the real dinput.h): the game's
 * SetDataFormat() call is not actually parsed (see
 * nfs3hp/native_controls_host.cpp),
 * but every DirectInput game of this era uses this exact layout for the
 * built-in mouse format, so it is safe to hardcode. */
enum
{
    DIMOFS_X       = 0,
    DIMOFS_Y       = 4,
    DIMOFS_Z       = 8,
    DIMOFS_BUTTON0 = 12,
    DIMOFS_BUTTON1 = 13,
    DIMOFS_BUTTON2 = 14,
    DIMOFS_BUTTON3 = 15,
};

/* Backs both DirectInput mouse read paths.  GetDeviceState() (immediate mode)
 * wants relative motion since the previous read; GetDeviceData() (buffered
 * mode -- confirmed to be what NFS3 actually calls for the mouse, see the
 * NFS2_ASSERT this used to hard-fail in the old DirectInput emulation) wants a
 * queue of discrete per-axis/button events with real ordering.  Both are fed
 * by the same SDL mouse event watch (installed lazily on first use, so it
 * only starts capturing once the game has actually created a Mouse device),
 * so a getState() call and the next few drainBuffer() entries agree with
 * each other instead of being two independent samples of the mouse. */
class Mouse : public Input
{
public:
    virtual nfs::u32 getButtonCount() const;
    virtual nfs::u32 getAxesCount() const;

    struct MouseState
    {
        nfs::s32 dx, dy, dz;
        nfs::u32  buttons;
    };
    /* Consumes and resets the accumulated relative motion/wheel and reports
     * the buttons currently held. */
    static MouseState getState();

    struct BufferedEvent
    {
        nfs::u32  offset;   // DIMOFS_*
        nfs::s32 value;
    };
    /* Drains up to `max` queued events (oldest first) into `out`, returns how
     * many were written.  Always destructive (DIGDD_PEEK is not honoured). */
    static nfs::u32 drainBuffer(BufferedEvent* out, nfs::u32 max);

    /* For a pointer that knows where it is rather than how far it moved -- a
     * finger on the screen.  Whoever owns that pointer works out the movement
     * from where the game keeps its own cursor and posts it here, so what
     * arrives is the same shape a mouse would have produced and both read
     * paths stay in step.  `button` is 0 to 3, as DIMOFS_BUTTON0 counts them. */
    static void movePointer(nfs::s32 dx, nfs::s32 dy);
    static void pressPointer(nfs::u32 button, bool down);

    /* How many times a button has gone down, a mouse's or a pointer's, since
     * the game started: whoever wants to know of a click compares two counts. */
    static nfs::u32 presses();
    /* A click counted (presses) and handed to nobody: a tap that only says
     * "go on" where the game is not listening to its pointer. */
    static void notePress();
};

struct GamepadState
{
    nfs::u64  buttons;
    nfs::s16 axes[10];
    nfs::u8   hats[10];
};

class Gamepad : public Input
{
public:
    /* How many devices the game is told about, always, from the first
     * enumeration onwards.  The game asks for the device list exactly once at
     * startup (confirmed on device: one EnumDevices call for the whole
     * session) and stores what it binds by slot number, so a device that only
     * appears when its hardware does could never be bound afterwards.  Two
     * fixed slots cover what the game can actually use on a phone: slot 0 is
     * player one, slot 1 is the second pad for split screen.  The game itself
     * has room for sixteen (its device table at 0x5f1fb8 is indexed 0..15). */
    static const nfs::u32 kSlotCount = 2;
    /* A slot is two axes and nothing else: X steers, Y carries both pedals --
     * up accelerates, down brakes -- the classic joystick layout the game binds
     * on its own.  A pad's buttons never reach the game as buttons: in a race
     * each one is one of the car's controls, chosen per slot in the launcher, and
     * works whatever its player has that control on (setControls): the key is
     * pressed, or the slot's axis pushed.  The touch overlay's controls work player
     * one's the same way, so the overlay and the first pad are one player as far as
     * the game is concerned. */
    static const nfs::u32 kAxisSteer = 0;
    static const nfs::u32 kAxisPedals = 1;

    Gamepad(nfs::u32 gamepadIndex);
    ~Gamepad();

    virtual nfs::u32 getButtonCount() const;
    virtual nfs::u32 getAxesCount() const;

    static nfs::u32 getCount();

    /* Which physical pad goes in each slot, as the Android input-device
     * descriptor the launcher resolved; an empty string leaves the slot
     * empty.  Called from the Android UI thread whenever a pad comes or goes
     * (NFS3Activity.nativeSetGamepadSlots) and applied on the next frame.
     * Until it has been called at all -- the desktop build never calls it --
     * slots fill in the order pads are found. */
    static void setSlotDescriptors(const char* first, const char* second);
    /* What a slot's pad does in a race, one value for each button, trigger and
     * way of the stick in the order of the launcher's table
     * (GamepadButtons.raceValues), as NFS_GAMEPAD<n>_<BUTTON> says it at the
     * start: chosen anew while the game runs.  Called from the Android UI
     * thread and applied on the next frame. */
    static void setRaceButtons(nfs::u32 slot, std::vector<std::string> values);

    /* What a player drives with, in the order of the game's control sets: the
     * steering's two ways, right first, the pedals, then the handbrake, the
     * gears, the camera, the horn, look behind, recover, the spike strip and the
     * headlights. */
    static const nfs::u32 kFunctionCount = 13;
    static const nfs::u32 kSteerRight = 0, kSteerLeft = 1, kAccelerate = 2, kBrake = 3;
    /* What the game has bound to one of them: a key, or one way along a slot's
     * axis, or nothing. */
    struct Control
    {
        SDL_Scancode key = SDL_SCANCODE_UNKNOWN;
        int          device = -1;       // the slot whose axis it is, -1 for no axis
        nfs::u32     axis = 0;          // kAxisSteer or kAxisPedals
        int          direction = 0;     // -1 or +1 along it
    };
    using Controls = std::array<Control, kFunctionCount>;
    /* A player's controls as the game has them now, from the game layer on the
     * thread that draws, as they change; the second player's nothing but in
     * split screen.  A pad's button and an on-screen control say what they do,
     * not which key: the key or the axis comes from here, so one bound to
     * another key in the game's Controllers screen, or moved between keys and
     * axes while the game runs, goes on working. */
    static void setControls(nfs::u32 player, const Controls& controls);
    /* An on-screen control of player one's pressed or let go.  From the Android
     * UI thread; the key it is goes out at once. */
    static void touchControl(nfs::u32 function, bool down);

    bool hasForceFeedback() const;
    /* The parts a device's force feedback is made of, beside the one level it
     * mixes down to: the jolts, and the two textures the game keeps going --
     * its sine, the engine, and its square, the road -- at full weight, each
     * with the rate it runs at, which the phone picks from (GameHaptics); and
     * the pad's two motors, as the PS3/Vita port of the game mixes them, the
     * engine left out (forcefeedback.cpp): `large` the low, heavy one, `small`
     * the fast one. */
    struct RumbleDetail
    {
        float impact;
        float road;
        float roadHz;
        float engine;
        float engineHz;
        float large;
        float small;
        RumbleDetail() : impact(0), road(0), roadHz(0), engine(0), engineHz(0), large(0), small(0) {}
        bool operator==(const RumbleDetail& other) const
        {
            return impact == other.impact && road == other.road && roadHz == other.roadHz
                && engine == other.engine && engineHz == other.engineHz
                && large == other.large && small == other.small;
        }
        bool operator!=(const RumbleDetail& other) const { return !(*this == other); }
    };
    void rumble(float strength);
    void rumble(float strength, const RumbleDetail& detail);
    /* DirectInput's dead zone and saturation for each of the eight DIJOYSTATE
     * axes, lX at offset 0 to the second slider at 28, in its own units: 0 to
     * 10000 of the way from the centre to either end.  The game's Dead Zone
     * screen sets them per axis (DIPROP_DEADZONE, DIPROP_SATURATION), reads
     * them back when it opens a device and applies its saved ones at startup;
     * on Windows the driver did the rest, here getState() does.  A new device
     * starts where a DirectInput one does: no dead zone, saturation at the end. */
    static const nfs::u32 kDirectInputAxes = 8;
    struct AxisResponse
    {
        nfs::u32 deadZone = 0;
        nfs::u32 saturation = 10000;
    };
    AxisResponse axisResponse(nfs::u32 axis) const;
    void setAxisResponse(nfs::u32 axis, const AxisResponse& response);
    GamepadState getState() const;
    /* Once a frame, from the renderer: follows pads as they come and go, turns
     * their buttons into the keys the game has their controls on, runs the
     * force-feedback mixer and sends the pads' two motors. */
    static void update();
    /** What is on the screen, which decides what a pad's buttons mean: while a
     *  race is being driven they are the racing set the launcher put on them,
     *  and everywhere else -- the menus, the pause screen, a replay being
     *  watched -- the lower face button confirms, the right one goes back, the
     *  D-pad moves the highlight and the rest are quiet.  The same two states
     *  the on-screen controls have layouts for, from the same signal, set from
     *  the game layer once a frame (nfs3hp_main.cpp).  Pause is the menu over a
     *  race: the menu's buttons, except that the button which opened it -- the
     *  racing set's Escape, Start out of the box -- closes it again. */
    enum class Context { Race, Menu, Pause };
    static void context(Context context);
    /* Whether the touch overlay's steering buttons, or a keyboard's arrows, are
     * what steers player one on the first slot's axis: true from the moment one
     * is held, false once the first pad steers that axis itself (its stick, or a
     * button set to steer), and unchanged while nothing steers.  Kept up to date
     * as the game reads the first slot; the game layer gives those buttons the
     * game's own keyboard steering by it (nfs3hp_main.cpp). */
    static bool touchSteering();
    /* About every 40 ms while a race is drawn, from the game layer: how hard
     * player one's car is cornering, 0 to 1, for the phone's own vibration
     * (GameHaptics).  No pad plays it; the desktop build does nothing with it. */
    static void phoneTick(float turn);
    /* While a race is driven, from the game layer (port_rumble.cpp), as they
     * change: the race's own effects for a slot's pad, 0 to 1 each -- a hit
     * that fades, on the large motor, and the car sliding, on the small one --
     * each motor the stronger of them and the game's force feedback. */
    static void raceRumble(nfs::u32 slot, float impact, float slip);
    /* Whether the pads play force feedback at all, as the player chooses it in
     * the game's Force Feedback screens (port_controls_menu.cpp); NFS_PAD_RUMBLE
     * says it at the start. */
    static void setRumbleOn(bool on);
    /* The app to the background and back: the pads' motors stopped, and kept
     * still until it is back.  From an event watch (nfs3hp_main.cpp). */
    static void suspendRumble(bool away);
private:
    /* Which physical joystick backs this slot is resolved on every read, not
     * captured here: SDL's device order shifts as pads come and go, and a
     * handle taken once at construction would either go stale or, worse,
     * silently start reporting a different pad. */
    SDL_Joystick* joystick() const;

    nfs::u32 m_slot;
    AxisResponse m_axisResponse[kDirectInputAxes];
};

}

#endif

