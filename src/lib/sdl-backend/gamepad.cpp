#include <lib/gamepad.h>
#include <lib/forcefeedback.h>
#ifdef __ANDROID__
#include <jni.h>
#endif
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>


namespace nfs
{

struct RawPad;

/* ----------------------------------------------------------------------
 * Slots.  A slot is a stable identity the game binds its controls to; the
 * physical joystick behind it comes and goes.  Slots remember an
 * SDL_JoystickID rather than a position in SDL's device array, because that
 * position is not stable: unplug the first of two pads and the second one
 * slides down to index 0.
 *
 * Hotplug works even though the Gamepad constructor turns SDL's joystick
 * events off: SDL's Android backend appends to its device list and bumps the
 * count *before* the event push it then skips, and the three-second device
 * scan (ANDROID_JoystickDetect) hangs off SDL_UpdateJoysticks, which
 * SDL_PumpEvents calls every frame regardless of whether joystick events are
 * enabled.  Only SDL_HINT_AUTO_UPDATE_JOYSTICKS could switch that off, and
 * nothing here touches it. */
struct Slot
{
    SDL_JoystickID id = 0;
    SDL_Joystick*  handle = nullptr;
    /* The same pad through SDL's gamepad layer, whenever SDL has a mapping
     * for it -- on Android that is every pad with a face button Android knows
     * by name, since SDL builds one from what the device reports. */
    SDL_Gamepad*   gamepad = nullptr;
    /* For a pad with numbered buttons, which of them is which (s_rawPads). */
    const RawPad*  raw = nullptr;
    /* A wheel's buttons are never taken for the pedals. */
    bool           wheel = false;
};

/* Filled by refreshSlots alone, on the thread that draws and as the game makes
 * its devices; read there and by the thread that reads the controls.  The lock
 * is taken before any of SDL's own, and never inside an SDL event watch, which
 * may run with SDL's joystick lock held.  A slot is read as a copy: SDL itself
 * refuses a pad closed meanwhile. */
static std::mutex s_slotMutex;
static Slot s_slots[Gamepad::kSlotCount];

static Slot slotNow(nfs::u32 slot)
{
    std::lock_guard<std::mutex> lock(s_slotMutex);
    return s_slots[slot];
}

/* Which physical pad belongs in which slot is the launcher's decision, not
 * SDL's: the player picks them in Controls -> Gamepad, and NFS3Activity
 * resolves that choice against the pads Android has attached and hands the
 * result down here whenever a pad comes or goes.  What arrives is each pad's
 * Android input-device descriptor -- the one identifier Android keeps across
 * reconnects and reboots, and which differs between two pads of one model.
 *
 * SDL never exposes that descriptor, but it keeps a fingerprint of it: the
 * Android joystick driver builds each GUID with the descriptor as the name
 * SDL_CreateJoystickGUID runs through SDL_crc16, into bytes 2-3, and nothing
 * afterwards touches those two bytes (the capability bits it adds go into
 * bytes 12-15).  So a pad is recognised by hashing the descriptor the same way
 * and comparing. */
static std::mutex  s_assignmentMutex;
static std::string s_assignment[Gamepad::kSlotCount];
static bool        s_assignmentKnown = false;
static bool        s_assignmentChanged = false;

void Gamepad::setSlotDescriptors(const char* first, const char* second)
{
    std::lock_guard<std::mutex> lock(s_assignmentMutex);
    s_assignment[0] = first ? first : "";
    s_assignment[1] = second ? second : "";
    s_assignmentKnown = true;
    s_assignmentChanged = true;
}

static bool assignmentChanged()
{
    std::lock_guard<std::mutex> lock(s_assignmentMutex);
    return s_assignmentChanged;
}

static bool joystickHasDescriptor(SDL_JoystickID id, const std::string& descriptor)
{
    if (descriptor.empty())
        return false;
    const SDL_GUID guid = SDL_GetJoystickGUIDForID(id);
    const Uint16 fingerprint = Uint16(guid.data[2] | (guid.data[3] << 8));
    return fingerprint == SDL_crc16(0, descriptor.data(), descriptor.size());
}

/* ----------------------------------------------------------------------
 * A pad Android knows no button of by name -- a PS2 pad on a USB adapter, a
 * plain USB joystick -- has its buttons numbered, 1 to 16, which SDL reports as
 * 20 to 35, and a hat as the D-pad's own 11 to 14.  Which number is which button
 * is the maker's choice.  Counted over the pads SDL's Linux table knows with the
 * same numbers: most have X, A, B, Y in a row, and the makers named here Y, B, A,
 * X with few exceptions, some of them with the triggers before the shoulders.  The
 * first row that fits is used; -1 is a button the pad does not have. */
struct RawPad
{
    Uint16 vendor, product;     // 0 fits any
    Sint8  south, east, west, north;
    Sint8  leftShoulder, rightShoulder, leftTrigger, rightTrigger;
};

static const RawPad s_rawPads[] =
{
    { 0x0810, 0xe501, 22, 21, 23, 20, 24, 26, -1, -1 },
    { 0x0810, 0,      22, 21, 23, 20, 26, 27, 24, 25 },
    { 0x0925, 0,      22, 21, 23, 20, 26, 27, 24, 25 },
    { 0x6666, 0,      22, 21, 23, 20, 26, 27, 24, 25 },
    { 0x0e8f, 0x0012, 20, 21, 22, 23, 24, 26, 25, 27 },
    { 0x0e8f, 0x1006, 22, 21, 23, 20, 26, 27, 24, 25 },
    { 0x0e8f, 0x3013, 22, 21, 23, 20, 26, 27, 24, 25 },
    { 0x11ff, 0x3341, 22, 21, 23, 20, 26, 27, 24, 25 },
    { 0x0e8f, 0,      22, 21, 23, 20, 24, 25, 26, 27 },
    { 0x11ff, 0,      22, 21, 23, 20, 24, 25, 26, 27 },
    { 0x12bd, 0,      22, 21, 23, 20, 24, 25, 26, 27 },
    { 0x2563, 0,      22, 21, 23, 20, 24, 25, 26, 27 },
    { 0,      0,      21, 22, 20, 23, 24, 25, 26, 27 },
};

static const RawPad* rawPadFor(Uint16 vendor, Uint16 product)
{
    for (const RawPad& pad : s_rawPads)
        if ((!pad.vendor || pad.vendor == vendor) && (!pad.product || pad.product == product))
            return &pad;
    return nullptr;
}

/* The number of one of a pad's buttons, -1 for none; BUTTON_INVALID asks for a trigger. */
static int rawButton(const RawPad& pad, SDL_GamepadButton button, SDL_GamepadAxis trigger)
{
    switch (button)
    {
    case SDL_GAMEPAD_BUTTON_SOUTH:          return pad.south;
    case SDL_GAMEPAD_BUTTON_EAST:           return pad.east;
    case SDL_GAMEPAD_BUTTON_WEST:           return pad.west;
    case SDL_GAMEPAD_BUTTON_NORTH:          return pad.north;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:  return pad.leftShoulder;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return pad.rightShoulder;
    case SDL_GAMEPAD_BUTTON_BACK:           return 28;
    case SDL_GAMEPAD_BUTTON_START:          return 29;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK:     return 30;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK:    return 31;
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:     return int(button);
    case SDL_GAMEPAD_BUTTON_INVALID:
        return trigger == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? pad.leftTrigger
            : trigger == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER ? pad.rightTrigger : -1;
    default:                                return -1;
    }
}

/* Whether SDL reads this pad from Android's own input, whose button numbers are
 * the ones known here, and not by itself over USB or Bluetooth (HIDAPI), which
 * leaves an 'h' in the GUID where the other keeps bits for the axes it found. */
static bool readByAndroid(SDL_JoystickID id)
{
#ifdef __ANDROID__
    return SDL_GetJoystickGUIDForID(id).data[14] != 'h';
#else
    (void)id;
    return false;
#endif
}

/* Whether a pad's buttons are numbered.  SDL makes no mapping for one, unless it
 * has more than 12 buttons: the numbers from 13 on have no bit in SDL's record of
 * what a pad has, which is then all ones, and the mapping made from that is of
 * buttons the pad never sends. */
static bool hasNumberedButtons(SDL_JoystickID id, SDL_Joystick* handle)
{
    return readByAndroid(id) && (!SDL_IsGamepad(id) || SDL_GetNumJoystickButtons(handle) > 32);
}

/* SDL's mapping of a pad ("guid,name,field:input,...") with L2 and R2 as its
 * triggers where it names none.  The one SDL makes for a pad on Android takes
 * triggers from axes alone, and on many pads those two are plain buttons, which
 * arrive as 15 and 16.  As it was, if nothing is missing. */
static std::string withTriggerButtons(std::string mapping, int buttons)
{
    static const struct { const char* field; int button; } s_triggers[] =
    {
        { "lefttrigger:", 15 }, { "righttrigger:", 16 },
    };
    const std::string known = mapping + ',';
    for (const auto& trigger : s_triggers)
    {
        const std::string input = "b" + std::to_string(trigger.button) + ',';
        if (buttons <= trigger.button || known.find(trigger.field) != std::string::npos
            || known.find(':' + input) != std::string::npos)
            continue;
        if (!mapping.empty() && mapping.back() != ',')
            mapping += ',';
        mapping += trigger.field + input;
    }
    return mapping;
}

/* Before the pad is opened as a gamepad, which reads its mapping once. */
static void mapTriggerButtons(SDL_JoystickID id, SDL_Joystick* handle)
{
    char* found = SDL_GetGamepadMappingForID(id);
    if (!found)
        return;
    const std::string mapping = found;
    SDL_free(found);
    const std::string wanted = withTriggerButtons(mapping, SDL_GetNumJoystickButtons(handle));
    const bool added = wanted != mapping;
    if (added && !SDL_SetGamepadMapping(id, wanted.c_str()))
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "gamepad: mapping not taken: %s", SDL_GetError());
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "gamepad mapping%s: %s",
                added ? ", L2/R2 added" : "", wanted.c_str());
}

static void placeInSlot(nfs::u32 slot, SDL_JoystickID id)
{
    if (s_slots[slot].id == id)
        return;
    if (s_slots[slot].gamepad)
        SDL_CloseGamepad(s_slots[slot].gamepad);
    if (s_slots[slot].handle)
        SDL_CloseJoystick(s_slots[slot].handle);
    s_slots[slot] = Slot();
    if (!id)
        return;
    SDL_Joystick* handle = SDL_OpenJoystick(id);
    if (!handle)
        return;
    s_slots[slot].id = id;
    s_slots[slot].handle = handle;
    s_slots[slot].wheel = SDL_GetJoystickType(handle) == SDL_JOYSTICK_TYPE_WHEEL;
    if (hasNumberedButtons(id, handle))
        s_slots[slot].raw = rawPadFor(SDL_GetJoystickVendor(handle), SDL_GetJoystickProduct(handle));
    if (SDL_IsGamepad(id))
    {
        if (readByAndroid(id))
            mapTriggerButtons(id, handle);
        s_slots[slot].gamepad = SDL_OpenGamepad(id);
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "gamepad slot %u <- %s (%04x:%04x)%s",
                unsigned(slot), SDL_GetJoystickName(handle),
                unsigned(SDL_GetJoystickVendor(handle)), unsigned(SDL_GetJoystickProduct(handle)),
                s_slots[slot].raw ? ", numbered buttons" : s_slots[slot].gamepad ? "" : ", axes only");
}

static void refreshSlots()
{
    std::lock_guard<std::mutex> slots(s_slotMutex);
    int count = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&count);

    std::string wanted[Gamepad::kSlotCount];
    bool known;
    {
        std::lock_guard<std::mutex> lock(s_assignmentMutex);
        known = s_assignmentKnown;
        for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount; ++slot)
            wanted[slot] = s_assignment[slot];
        s_assignmentChanged = false;
    }

    if (known)
    {
        /* An empty slot stays empty: the launcher had no pad for it, and
         * guessing one here would undo exactly the choice it made. */
        for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount; ++slot)
        {
            SDL_JoystickID match = 0;
            for (int i = 0; i < count && !match; ++i)
                if (joystickHasDescriptor(ids[i], wanted[slot]))
                    match = ids[i];
            placeInSlot(slot, match);
        }
        SDL_free(ids);
        return;
    }

    /* Nobody has said which pad goes where -- the desktop build, where there
     * is no launcher -- so slots fill in the order pads were found. */
    for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount; ++slot)
    {
        if (!s_slots[slot].id)
            continue;
        bool stillThere = false;
        for (int i = 0; i < count; ++i)
            if (ids[i] == s_slots[slot].id) { stillThere = true; break; }
        if (!stillThere)
            placeInSlot(slot, 0);
    }
    for (int i = 0; i < count; ++i)
    {
        bool held = false;
        for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount; ++slot)
            if (s_slots[slot].id == ids[i]) { held = true; break; }
        for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount && !held; ++slot)
            if (!s_slots[slot].id) { placeInSlot(slot, ids[i]); held = true; }
    }
    SDL_free(ids);
}

/* The game's Poll, from the thread that reads its controls: the pads' state
 * and no more.  The slots are the drawing thread's to fill (Gamepad::update):
 * two threads opening and closing the same pads took one from under the other. */
void Input::poll()
{
    SDL_UpdateJoysticks();
}

/* The pads' two motors, as the PS3/Vita port of the game drives them: each
 * motor the stronger of the game's force feedback (Gamepad::rumble, mixed in
 * forcefeedback.cpp) and the race's own effects (Gamepad::raceRumble,
 * port_rumble.cpp), sent once a frame through SDL, which on Android hands them
 * to the pad's two vibrators.  While the launcher chose the phone, or nothing,
 * for force feedback (NFS_PAD_RUMBLE 0) the pads stay still.
 *
 * Every send restarts a pad's motors on Android, so a level that only drifts
 * -- a hit fading, the revs moving -- goes out in steps of 1/64 and at most
 * every 50 ms; a rise goes at once.  An unchanged level is only renewed in
 * SDL, which stops the motors a second after the last renewal: a game that
 * stalls leaves no pad shaking. */
namespace
{
struct Motors
{
    float large = 0, small = 0;
    bool operator==(const Motors& other) const { return large == other.large && small == other.small; }
};
constexpr float kMotorStep = 1.0f / 64.0f;
constexpr Uint64 kMotorSettleMs = 50;
constexpr Uint32 kMotorHoldMs = 1000;
std::mutex s_motorMutex;
Motors s_gameMotors[Gamepad::kSlotCount], s_raceMotors[Gamepad::kSlotCount];
struct Sent
{
    SDL_Joystick* pad = nullptr;
    Motors motors;
    Uint64 at = 0;
};
Sent s_sent[Gamepad::kSlotCount];

/* -1 until it is first asked: then NFS_PAD_RUMBLE's, until the player changes it. */
std::atomic<int> s_rumbleOn{-1};
/* The app is in the background: the pads stay still (Gamepad::suspendRumble). */
std::atomic<bool> s_rumbleHeld{false};

bool padRumbleOn()
{
    int on = s_rumbleOn.load(std::memory_order_relaxed);
    if (on < 0)
    {
        const char* value = SDL_getenv("NFS_PAD_RUMBLE");
        on = !value || *value != '0' ? 1 : 0;
        int unknown = -1;
        if (!s_rumbleOn.compare_exchange_strong(unknown, on))
            on = unknown;
    }
    return on != 0;
}

float motorStep(float level)
{
    return SDL_clamp(SDL_roundf(level / kMotorStep) * kMotorStep, 0.0f, 1.0f);
}

void pushRumble()
{
    const Uint64 now = SDL_GetTicks();
    std::lock_guard<std::mutex> lock(s_motorMutex);
    for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount; ++slot)
    {
        Sent& sent = s_sent[slot];
        SDL_Joystick* pad = slotNow(slot).handle;
        if (pad != sent.pad)
            sent = Sent{ pad, Motors(), 0 };
        if (!pad)
            continue;
        Motors want;
        if (padRumbleOn() && !s_rumbleHeld)
        {
            want.large = motorStep(SDL_max(s_gameMotors[slot].large, s_raceMotors[slot].large));
            want.small = motorStep(SDL_max(s_gameMotors[slot].small, s_raceMotors[slot].small));
        }
        if (!(want == sent.motors))
        {
            const bool rise = want.large > sent.motors.large || want.small > sent.motors.small;
            const bool stop = want.large == 0 && want.small == 0;
            if (!rise && !stop && now - sent.at < kMotorSettleMs)
                want = sent.motors;
        }
        if (want == sent.motors && want.large == 0 && want.small == 0)
            continue;
        SDL_RumbleJoystick(pad, Uint16(want.large * 65535.0f), Uint16(want.small * 65535.0f), kMotorHoldMs);
        if (!(want == sent.motors))
        {
            sent.motors = want;
            sent.at = now;
        }
    }
}

Uint32 SDLCALL stopMotors(void*, SDL_TimerID, Uint32)
{
    std::lock_guard<std::mutex> lock(s_motorMutex);
    if (!s_rumbleHeld)
        return 0;
    for (Sent& sent : s_sent)
    {
        if (!sent.pad)
            continue;
        SDL_RumbleJoystick(sent.pad, 0, 0, 0);
        sent.motors = Motors();
    }
    return 0;
}
}

void Gamepad::suspendRumble(bool away)
{
    s_rumbleHeld = away;
    /* Stopped from SDL's timer thread, for this is called in an event watch:
     * SDL holds the watches' lock there and a rumble takes the joysticks',
     * which SDL_UpdateJoysticks holds while it wants the watches'.  And not
     * left to the next frame's push: with the game's time stopped a race may
     * draw none. */
    if (away)
        SDL_AddTimer(1, stopMotors, nullptr);
}

void Gamepad::setRumbleOn(bool on)
{
    // Off: the next frame's push sends the motors 0, which stops them.
    s_rumbleOn.store(on ? 1 : 0, std::memory_order_relaxed);
}

void Gamepad::raceRumble(nfs::u32 slot, float impact, float slip)
{
    if (slot >= kSlotCount)
        return;
    std::lock_guard<std::mutex> lock(s_motorMutex);
    s_raceMotors[slot].large = SDL_clamp(impact, 0.0f, 1.0f);
    s_raceMotors[slot].small = SDL_clamp(slip, 0.0f, 1.0f);
}

SDL_Joystick* Gamepad::joystick() const
{
    return m_slot < kSlotCount ? slotNow(m_slot).handle : nullptr;
}

namespace
{
void updateButtonKeys();
}

void Gamepad::update()
{
    /* The only place slots are rescanned while the game is running: once per
     * frame from the renderer, on one thread (Input::poll).  Once a second is
     * quick enough to notice a pad being plugged in and keeps SDL_GetJoysticks'
     * allocation out of the frame loop; an assignment sent from the launcher
     * side is applied on the very next frame instead of waiting it out. */
    static Uint64 s_lastSlotScan = 0;
    const Uint64 now = SDL_GetTicks();
    /* The pads' state, once a frame, before it is read.  This used to happen
     * as a side effect of the window's wait, which ran SDL_PumpEvents -- and
     * SDL_UpdateJoysticks with it -- thousands of times a second while it
     * spun in SDL_WaitEvent (see SDL_HINT_POLL_SENTINEL in nfs3hp_main.cpp).
     * The wait now sleeps until something happens; a pad read through HIDAPI,
     * a DualSense among them, still needs its reports taken in. */
    SDL_UpdateJoysticks();
    if (assignmentChanged() || now - s_lastSlotScan >= 1000)
    {
        s_lastSlotScan = now;
        refreshSlots();
    }
    updateButtonKeys();
    forcefeedback::update();
    pushRumble();
}

nfs::u32 Input::getButtonCount() const
{
    return 0;
}

nfs::u32 Input::getAxesCount() const
{
    return 0;
}

/* ----------------------------------------------------------------------
 * Mouse.  Fed entirely by an SDL event watch rather than SDL_GetRelativeMouseState():
 * a watch runs synchronously inside SDL_PushEvent regardless of which thread
 * generated the event and regardless of whether anything is polling
 * SDL_PollEvent/WaitEvent right now, so it can back the buffered
 * (GetDeviceData) read path with real per-event ordering, not just an
 * immediate-mode accumulator.  getState() (GetDeviceState) is served from the
 * same accumulator the watch fills, so both read paths agree with each
 * other.  Installed lazily from mouseImpl()'s first call -- always after
 * SDL_Init(), since nothing reaches Mouse::getState()/drainBuffer() before
 * the game's controls ask the port for a mouse device. */
namespace
{

bool SDLCALL mouseEventWatch(void* userdata, SDL_Event* event);

struct MouseImpl
{
    SDL_Mutex*  mutex;
    float       accumDx, accumDy, accumDz;
    nfs::u32  buttons;
    nfs::u32  presses;  // buttons gone down, any of them, ever (Mouse::presses)

    static const nfs::u32 kBufferCapacity = 64;
    Mouse::BufferedEvent buffer[kBufferCapacity];
    nfs::u32  bufferHead, bufferCount;

    MouseImpl()
        :   mutex(SDL_CreateMutex())
        ,   accumDx(0.f), accumDy(0.f), accumDz(0.f)
        ,   buttons(0)
        ,   presses(0)
        ,   bufferHead(0), bufferCount(0)
    {
        /* Registered exactly once, thanks to mouseImpl()'s function-local
         * static -- see the comment above this namespace for why a watch
         * instead of SDL_GetRelativeMouseState(). */
        SDL_AddEventWatch(mouseEventWatch, nullptr);
    }

    /* Caller holds mutex.  Drops the oldest entry once full -- DirectInput
     * would report a buffer-overflow flag instead, but nothing here reads
     * that flag back. */
    void pushEvent(nfs::u32 offset, nfs::s32 value)
    {
        const nfs::u32 idx = (bufferHead + bufferCount) % kBufferCapacity;
        if (bufferCount == kBufferCapacity)
            bufferHead = (bufferHead + 1) % kBufferCapacity;
        else
            ++bufferCount;
        buffer[idx].offset = offset;
        buffer[idx].value  = value;
    }
};

MouseImpl& mouseImpl()
{
    static MouseImpl s_impl;
    return s_impl;
}

bool SDLCALL mouseEventWatch(void* /*userdata*/, SDL_Event* event)
{
    MouseImpl& m = mouseImpl();
    switch (event->type)
    {
    case SDL_EVENT_MOUSE_MOTION:
        SDL_LockMutex(m.mutex);
        m.accumDx += event->motion.xrel;
        m.accumDy += event->motion.yrel;
        if (event->motion.xrel != 0.f)
            m.pushEvent(DIMOFS_X, nfs::s32(event->motion.xrel));
        if (event->motion.yrel != 0.f)
            m.pushEvent(DIMOFS_Y, nfs::s32(event->motion.yrel));
        SDL_UnlockMutex(m.mutex);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    {
        /* Only the first 4 buttons exist in the classic DIMOUSESTATE
         * layout this port hardcodes (see DIMOFS_* in gamepad.h). */
        int bit = -1;
        switch (event->button.button)
        {
        case SDL_BUTTON_LEFT:   bit = 0; break;
        case SDL_BUTTON_RIGHT:  bit = 1; break;
        case SDL_BUTTON_MIDDLE: bit = 2; break;
        case SDL_BUTTON_X1:     bit = 3; break;
        default: break;
        }
        if (bit >= 0)
        {
            const bool down = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            SDL_LockMutex(m.mutex);
            if (down) m.buttons |= (nfs::u32(1) << bit);
            else      m.buttons &= ~(nfs::u32(1) << bit);
            m.presses += down ? 1 : 0;
            m.pushEvent(DIMOFS_BUTTON0 + bit, down ? 0x80 : 0x00);
            SDL_UnlockMutex(m.mutex);
        }
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        SDL_LockMutex(m.mutex);
        m.accumDz += event->wheel.y * 120.f;
        m.pushEvent(DIMOFS_Z, nfs::s32(event->wheel.y * 120.f));
        SDL_UnlockMutex(m.mutex);
        break;
    default:
        break;
    }
    /* Let the event continue on to the normal queue -- window.cpp's message
     * pump still sees (and currently ignores) it too. */
    return true;
}

}

void Mouse::movePointer(nfs::s32 dx, nfs::s32 dy)
{
    if (!dx && !dy)
        return;
    MouseImpl& m = mouseImpl();
    SDL_LockMutex(m.mutex);
    m.accumDx += float(dx);
    m.accumDy += float(dy);
    if (dx)
        m.pushEvent(DIMOFS_X, dx);
    if (dy)
        m.pushEvent(DIMOFS_Y, dy);
    SDL_UnlockMutex(m.mutex);
}

void Mouse::pressPointer(nfs::u32 button, bool down)
{
    if (button > 3)
        return;
    MouseImpl& m = mouseImpl();
    SDL_LockMutex(m.mutex);
    if (down) m.buttons |= (nfs::u32(1) << button);
    else      m.buttons &= ~(nfs::u32(1) << button);
    m.presses += down ? 1 : 0;
    m.pushEvent(DIMOFS_BUTTON0 + button, down ? 0x80 : 0x00);
    SDL_UnlockMutex(m.mutex);
}

void Mouse::notePress()
{
    MouseImpl& m = mouseImpl();
    SDL_LockMutex(m.mutex);
    ++m.presses;
    SDL_UnlockMutex(m.mutex);
}

nfs::u32 Mouse::presses()
{
    MouseImpl& m = mouseImpl();
    SDL_LockMutex(m.mutex);
    const nfs::u32 count = m.presses;
    SDL_UnlockMutex(m.mutex);
    return count;
}

Mouse::MouseState Mouse::getState()
{
    /* mouseImpl() installs the event watch on its first call ever (from
     * either this function or drainBuffer()) -- motion before the game asks
     * for mouse state the first time is simply never captured, which is
     * fine, since nothing would have consumed it anyway. */
    MouseImpl& m = mouseImpl();

    MouseState result;
    SDL_LockMutex(m.mutex);
    result.dx = nfs::s32(m.accumDx);
    result.dy = nfs::s32(m.accumDy);
    result.dz = nfs::s32(m.accumDz);
    /* Keep the fractional remainder so slow, sub-pixel motion accumulates
     * across several reads instead of being truncated away every time. */
    m.accumDx -= float(result.dx);
    m.accumDy -= float(result.dy);
    m.accumDz -= float(result.dz);
    result.buttons = m.buttons;
    SDL_UnlockMutex(m.mutex);
    return result;
}

nfs::u32 Mouse::drainBuffer(BufferedEvent* out, nfs::u32 max)
{
    MouseImpl& m = mouseImpl();
    SDL_LockMutex(m.mutex);
    const nfs::u32 n = m.bufferCount < max ? m.bufferCount : max;
    for (nfs::u32 i = 0; i < n; ++i)
        out[i] = m.buffer[(m.bufferHead + i) % MouseImpl::kBufferCapacity];
    m.bufferHead = (m.bufferHead + n) % MouseImpl::kBufferCapacity;
    m.bufferCount -= n;
    SDL_UnlockMutex(m.mutex);
    return n;
}

nfs::u32 Mouse::getButtonCount() const
{
    return 4;
}

nfs::u32 Mouse::getAxesCount() const
{
    return 3;
}

/* Whether the touch overlay's steering buttons are what steers player one, for
 * Gamepad::touchSteering(): set while one of them is held, cleared once the
 * pad steers the slot's axis itself, left alone while nothing steers -- so the
 * wheel a button let go of still comes back to the centre the same way. */
static std::atomic<bool> s_touchSteering{false};
/* How far off the centre the pad has to steer to count, a quarter of the
 * range: a stick resting a little off-centre must not take steering back. */
static const int kPadSteerThreshold = 8192;

/* Larger magnitude wins rather than a sum, so a stick resting off-centre
 * cannot cancel a finger or a button asking for full lock, and no two sources
 * can push an axis past its range. */
static void blendAxis(GamepadState& state, nfs::u32 axis, int value)
{
    if (std::abs(value) > std::abs(int(state.axes[axis])))
        state.axes[axis] = nfs::s16(value);
}

/* What a DirectInput driver did with an axis before the game saw it, on a
 * value measured from the centre: nothing inside the dead zone, the far end
 * from the saturation point on, and a straight line between the two, so the
 * end of the dead zone is not a jump.  Left alone at the defaults, the value
 * stays exactly as read.
 *
 * A saturation at or inside the dead zone is not applied.  DirectInput would
 * make the axis a switch, but the game's Dead Zone screen cannot ask for one:
 * its two handles always stay a tenth of the travel apart (0x442ef0).  What
 * does ask for one is every config.dat written while GetProperty answered
 * nothing: the game saved the stack garbage it read back as "saturation 0"
 * (100 in the file), and the launcher took that for the game's default
 * (ControlProfile).  It sends it again at every start (0x472b60). */
static int shapeAxis(int value, const Gamepad::AxisResponse& response)
{
    if (response.deadZone == 0 && (response.saturation >= 10000 || response.saturation == 0))
        return value;
    const int full = 32767;
    const int deadZone = int(response.deadZone) * full / 10000;
    const int saturation = response.saturation > response.deadZone
        ? int(response.saturation) * full / 10000 : full;
    const int magnitude = std::min(std::abs(value), full);
    int shaped;
    if (magnitude <= deadZone)
        shaped = 0;
    else if (magnitude >= saturation)
        shaped = full;
    else
        shaped = (magnitude - deadZone) * full / (saturation - deadZone);
    return value < 0 ? -shaped : shaped;
}

Gamepad::AxisResponse Gamepad::axisResponse(nfs::u32 axis) const
{
    return axis < kDirectInputAxes ? m_axisResponse[axis] : AxisResponse();
}

void Gamepad::setAxisResponse(nfs::u32 axis, const AxisResponse& response)
{
    if (axis < kDirectInputAxes)
        m_axisResponse[axis] = response;
}

/* ----------------------------------------------------------------------
 * What a player drives with.  A slot has no buttons as far as the game is
 * concerned; each of a pad's buttons sends a keyboard key instead, and so does
 * each of the on-screen controls.  Which key is the game's to say: the launcher
 * gives a pad's button a thing to do (Controls -> Gamepad -> Buttons, handed
 * down as NFS_GAMEPAD<n>_<BUTTON> = "race:<function>"), an on-screen control is
 * one (touchControl), and the control the game has bound to that for its player
 * is looked up as it is pressed (setControls) -- player one's for the first pad
 * and the screen, the second player's for the second pad.
 *
 * Bound to a key, that key goes out; bound to a slot's axis, the press is full
 * travel along it, blended into what the pad itself reports (getState).  The
 * other way round too: the first pad's stick and triggers are the slot's two
 * axes and need nothing said, but where the game has the steering or a pedal on
 * a key -- the player's own binding, or the moment before a pad that has just
 * come is taken up (controlsTick) -- they press it, past a third of their travel.
 *
 * On a pad set to Digital the D-pad steers and works the pedals in a race,
 * whatever it is set to, and the stick does nothing (GamepadButtons.java).
 *
 * A value may also be a key's name, for what is no part of driving: pause, the
 * menus' keys.  An empty one sends nothing.
 *
 * The keys go out as SDL events, not through SDL's keyboard state: window.cpp
 * turns them into the game's key messages exactly as it does a real
 * keyboard's, while a keyboard's arrows, read off that state and blended into
 * the axes as well (getState), can never be the second pad's D-pad. */
namespace
{

struct ButtonBinding
{
    SDL_Scancode key = SDL_SCANCODE_UNKNOWN;
    int          function = -1;     // one of the player's controls (Gamepad::Controls), -1 for a key
};

// The names after "race:", in the order of Gamepad::Controls.
const char* const s_functions[Gamepad::kFunctionCount] =
{
    "steer_right", "steer_left", "accelerate", "brake", "handbrake", "gear_up", "gear_down",
    "camera", "horn", "look_behind", "recover", "spike_strip", "headlights",
};

/* Gamepad::setControls: written by the thread that draws, read there, by the
 * thread that reads the controls and by the Android UI thread. */
std::mutex s_controlsMutex;
Gamepad::Controls s_controls[Gamepad::kSlotCount];

Gamepad::Control controlOf(nfs::u32 player, int function)
{
    std::lock_guard<std::mutex> lock(s_controlsMutex);
    return s_controls[player][size_t(function)];
}

bool isControlOf(nfs::u32 player, SDL_Scancode key)
{
    std::lock_guard<std::mutex> lock(s_controlsMutex);
    for (const Gamepad::Control& control : s_controls[player])
        if (control.key == key)
            return true;
    return false;
}

struct PadButton
{
    const char*       name;         // the <BUTTON> in NFS_GAMEPAD<n>_<BUTTON>
    SDL_GamepadButton button;
    /* A trigger and the stick have no button (SDL_GAMEPAD_BUTTON_INVALID) and
     * are read off their axis instead (buttonDown). */
    SDL_GamepadAxis   axis;
    /* Only for a variable that is not set at all -- a build without the
     * launcher.  The launcher's own defaults, GamepadButtons.java. */
    const char*       race;
    const char*       menu;         // the same, for NFS_GAMEPAD<n>_<BUTTON>_UI
    int               direction = 1;    // which way along the axis counts
};

const PadButton s_padButtons[] =
{
    { "SOUTH",          SDL_GAMEPAD_BUTTON_SOUTH,          SDL_GAMEPAD_AXIS_INVALID,       "race:look_behind", "Return" },
    { "EAST",           SDL_GAMEPAD_BUTTON_EAST,           SDL_GAMEPAD_AXIS_INVALID,       "race:handbrake",   "Escape" },
    { "WEST",           SDL_GAMEPAD_BUTTON_WEST,           SDL_GAMEPAD_AXIS_INVALID,       "race:spike_strip", ""       },
    { "NORTH",          SDL_GAMEPAD_BUTTON_NORTH,          SDL_GAMEPAD_AXIS_INVALID,       "race:camera",      ""       },
    { "LEFT_SHOULDER",  SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,  SDL_GAMEPAD_AXIS_INVALID,       "race:gear_down",   ""       },
    { "RIGHT_SHOULDER", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_AXIS_INVALID,       "race:gear_up",     ""       },
    { "LEFT_STICK",     SDL_GAMEPAD_BUTTON_LEFT_STICK,     SDL_GAMEPAD_AXIS_INVALID,       "race:horn",        ""       },
    { "RIGHT_STICK",    SDL_GAMEPAD_BUTTON_RIGHT_STICK,    SDL_GAMEPAD_AXIS_INVALID,       "race:headlights",  ""       },
    { "BACK",           SDL_GAMEPAD_BUTTON_BACK,           SDL_GAMEPAD_AXIS_INVALID,       "race:recover",     "Escape" },
    { "START",          SDL_GAMEPAD_BUTTON_START,          SDL_GAMEPAD_AXIS_INVALID,       "Escape",           "Return" },
    { "DPAD_UP",        SDL_GAMEPAD_BUTTON_DPAD_UP,        SDL_GAMEPAD_AXIS_INVALID,       "Up",               "Up"     },
    { "DPAD_DOWN",      SDL_GAMEPAD_BUTTON_DPAD_DOWN,      SDL_GAMEPAD_AXIS_INVALID,       "Down",             "Down"   },
    { "DPAD_LEFT",      SDL_GAMEPAD_BUTTON_DPAD_LEFT,      SDL_GAMEPAD_AXIS_INVALID,       "Left",             "Left"   },
    { "DPAD_RIGHT",     SDL_GAMEPAD_BUTTON_DPAD_RIGHT,     SDL_GAMEPAD_AXIS_INVALID,       "Right",            "Right"  },
    /* The triggers are the pedals' axis and the stick the steering's: these
     * count only where the game has a key there (keyOf). */
    { "LEFT_TRIGGER",   SDL_GAMEPAD_BUTTON_INVALID,        SDL_GAMEPAD_AXIS_LEFT_TRIGGER,  "race:brake",       ""       },
    { "RIGHT_TRIGGER",  SDL_GAMEPAD_BUTTON_INVALID,        SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, "race:accelerate",  ""       },
    { "STICK_LEFT",     SDL_GAMEPAD_BUTTON_INVALID,        SDL_GAMEPAD_AXIS_LEFTX,         "race:steer_left",  "", -1   },
    { "STICK_RIGHT",    SDL_GAMEPAD_BUTTON_INVALID,        SDL_GAMEPAD_AXIS_LEFTX,         "race:steer_right", ""       },
};
constexpr size_t kPadButtons = SDL_arraysize(s_padButtons);

/* A trigger or the stick counts as held from a third of its travel, and as let
 * go only below a sixth: a finger resting near the point cannot chatter the key. */
const Sint16 kTriggerDown = 32767 / 3;
const Sint16 kTriggerUp = 32767 / 6;

bool numberedDown(const Slot& pad, int number)
{
    return number >= 0 && number < SDL_GetNumJoystickButtons(pad.handle) && SDL_GetJoystickButton(pad.handle, number);
}

bool buttonDown(const Slot& pad, const PadButton& button, bool held)
{
    const bool onAxis = button.button == SDL_GAMEPAD_BUTTON_INVALID;
    const int threshold = held ? kTriggerUp : kTriggerDown;
    bool down;
    if (!pad.gamepad)   // its first axis steers, as in Gamepad::getState
        down = button.axis == SDL_GAMEPAD_AXIS_LEFTX
            && SDL_GetJoystickAxis(pad.handle, 0) * button.direction > threshold;
    else if (onAxis)
        down = SDL_GetGamepadAxis(pad.gamepad, button.axis) * button.direction > threshold;
    else
        down = SDL_GetGamepadButton(pad.gamepad, button.button);
    if (down || !pad.raw || (onAxis && pad.wheel))
        return down;
    return numberedDown(pad, rawButton(*pad.raw, button.button, button.axis));
}

ButtonBinding parseBinding(const char* value)
{
    constexpr const char kRace[] = "race:";
    ButtonBinding binding;
    if (!value || !*value)
        return binding;
    if (SDL_strncmp(value, kRace, sizeof(kRace) - 1) == 0)
    {
        for (nfs::u32 i = 0; i < Gamepad::kFunctionCount; ++i)
            if (SDL_strcmp(value + sizeof(kRace) - 1, s_functions[i]) == 0)
                binding.function = int(i);
    }
    else
        binding.key = SDL_GetScancodeFromName(value);
    if (binding.function < 0 && binding.key == SDL_SCANCODE_UNKNOWN)
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "gamepad: nothing called \"%s\"", value);
    return binding;
}

/* What is on the screen, as the game layer sees it (Gamepad::context): a race
 * being driven, or a menu -- which a replay counts as, since nobody is driving
 * one either.  A button means one thing while driving and another outside it,
 * the way the on-screen controls have two layouts, and from the same signal. */
std::atomic<int> s_context{int(Gamepad::Context::Menu)};

/* Both meanings of every button of every slot: the racing one the launcher
 * sets (NFS_GAMEPAD<n>_<BUTTON>) and the one a menu and a replay get
 * (..._UI), which the launcher fixes -- the lower face button confirms, the
 * right one goes back, the D-pad moves the highlight, the rest say nothing. */
using ButtonBindings = std::array<std::array<std::array<ButtonBinding, kPadButtons>, 2>, Gamepad::kSlotCount>;

ButtonBindings& buttonBindings()
{
    static ButtonBindings s_bindings = []() {
        ButtonBindings table;
        for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount; ++slot)
        {
            std::string summary;
            for (size_t i = 0; i < kPadButtons; ++i)
            {
                char variable[72];
                SDL_snprintf(variable, sizeof(variable), "NFS_GAMEPAD%u_%s",
                             unsigned(slot) + 1, s_padButtons[i].name);
                // Unset means the default; set but empty means nothing.
                const char* value = SDL_getenv(variable);
                if (!value)
                    value = s_padButtons[i].race;
                table[slot][0][i] = parseBinding(value);
                SDL_snprintf(variable, sizeof(variable), "NFS_GAMEPAD%u_%s_UI",
                             unsigned(slot) + 1, s_padButtons[i].name);
                const char* menu = SDL_getenv(variable);
                if (!menu)
                    menu = s_padButtons[i].menu;
                table[slot][1][i] = parseBinding(menu);
                summary += ' ';
                summary += s_padButtons[i].name;
                summary += '=';
                summary += value;
                if (*menu)
                {
                    summary += '/';
                    summary += menu;
                }
            }
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "gamepad slot %u buttons (race/menu):%s",
                        unsigned(slot), summary.c_str());
        }
        return table;
    }();
    return s_bindings;
}

/* The racing half is written again by the thread that draws, when the launcher
 * changed it over the running game (takeRaceButtons); it is read there and by
 * the thread that reads the controls. */
std::mutex s_bindingsMutex;

ButtonBinding buttonBinding(nfs::u32 slot, size_t button, Gamepad::Context context)
{
    const ButtonBindings& table = buttonBindings();
    std::lock_guard<std::mutex> lock(s_bindingsMutex);
    /* Over a race the menu is the pause menu, and the button that opened it
     * closes it: the one that is Escape while driving stays Escape. */
    if (context == Gamepad::Context::Pause && table[slot][0][button].key == SDL_SCANCODE_ESCAPE)
        return table[slot][0][button];
    return table[slot][context == Gamepad::Context::Race ? 0 : 1][button];
}

/* The key a button of a slot's pad presses now, unknown for none.  A stick or a
 * trigger bound where the game has an axis has nothing to press: it is that axis
 * by itself.  And in split screen a pad never sends a key the other player drives
 * with: a D-pad's arrows would steer the other car. */
SDL_Scancode keyOf(nfs::u32 slot, size_t button, Gamepad::Context context)
{
    const ButtonBinding binding = buttonBinding(slot, button, context);
    if (binding.function >= 0)
        return controlOf(slot, binding.function).key;
    if (context == Gamepad::Context::Race && binding.key != SDL_SCANCODE_UNKNOWN && isControlOf(1 - slot, binding.key))
        return SDL_SCANCODE_UNKNOWN;
    return binding.key;
}

// Gamepad::setRaceButtons, until the next frame takes them; empty: nothing new.
std::mutex s_newButtonsMutex;
std::vector<std::string> s_newButtons[Gamepad::kSlotCount];

/* What the launcher changed over the running game.  A button held as it changes
 * lets its old key go by itself (updateButtonKeys). */
void takeRaceButtons()
{
    for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount; ++slot)
    {
        std::vector<std::string> values;
        {
            std::lock_guard<std::mutex> lock(s_newButtonsMutex);
            values.swap(s_newButtons[slot]);
        }
        if (values.size() != kPadButtons)
            continue;
        std::array<ButtonBinding, kPadButtons> race;
        std::string summary;
        for (size_t i = 0; i < kPadButtons; ++i)
        {
            race[i] = parseBinding(values[i].c_str());
            summary += std::string(" ") + s_padButtons[i].name + '=' + values[i];
        }
        ButtonBindings& table = buttonBindings();
        {
            std::lock_guard<std::mutex> lock(s_bindingsMutex);
            table[slot][0] = race;
        }
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "gamepad slot %u buttons in a race, from the launcher:%s",
                    unsigned(slot), summary.c_str());
    }
}

/* How many held buttons, across both pads and the screen, are keeping each key
 * down.  Two pads can share a key -- both D-pads send the arrows -- and the key
 * must stay down until the last of them lets go.  The pads' go out from the
 * thread that draws and the screen's from the Android UI thread. */
std::mutex s_keysMutex;
Uint8 s_keyHolders[SDL_SCANCODE_COUNT];

void pushKey(SDL_Scancode key, bool down, bool repeat)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.timestamp = SDL_GetTicksNS();
    event.key.scancode = key;
    event.key.key = SDL_GetKeyFromScancode(key, SDL_KMOD_NONE, false);
    event.key.down = down;
    event.key.repeat = repeat;
    SDL_PushEvent(&event);
}

void sendKey(SDL_Scancode key, bool down)
{
    if (key == SDL_SCANCODE_UNKNOWN)
        return;
    std::lock_guard<std::mutex> lock(s_keysMutex);
    Uint8& holders = s_keyHolders[key];
    if (down ? holders++ != 0 : (holders == 0 || --holders != 0))
        return;
    pushKey(key, down, false);
}

/* The on-screen controls of player one's, by function: held, and the key each
 * has down.  A control held as its key changes takes the new one. */
std::atomic<bool> s_touchHeld[Gamepad::kFunctionCount];
std::mutex s_touchMutex;
SDL_Scancode s_touchSent[Gamepad::kFunctionCount] = {};

void updateTouchKey(nfs::u32 function)
{
    std::lock_guard<std::mutex> lock(s_touchMutex);
    const SDL_Scancode key = s_touchHeld[function] ? controlOf(0, int(function)).key : SDL_SCANCODE_UNKNOWN;
    SDL_Scancode& sent = s_touchSent[function];
    if (sent == key)
        return;
    sendKey(sent, false);
    sendKey(key, true);
    sent = key;
}

struct SlotButtons
{
    SDL_JoystickID pad = 0;
    bool           held[kPadButtons] = {};
    bool           sent[kPadButtons] = {};    // its key went down and has not come up
    /* Which key that was.  A button held across the end of a race sends one
     * key and would otherwise be let go of by another, leaving the first one
     * down for good. */
    SDL_Scancode   sentAs[kPadButtons] = {};
    Uint64         repeatAt[kPadButtons] = {};  // when a held arrow is next sent again (repeatArrow)
    Uint64         numbersSeen = 0;             // which numbered buttons are in the log (logNumberedButtons)
};
SlotButtons s_slotButtons[Gamepad::kSlotCount];

/* A D-pad's arrow held in a menu sends its key again and again, as a keyboard's does: a slider goes a
 * hundredth at a press, and would take a hundred of them from end to end.  Never while driving. */
constexpr Uint64 kArrowRepeatAfterMs = 400, kArrowRepeatEveryMs = 40;

bool repeatingArrow(SDL_Scancode key)
{
    return key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_RIGHT || key == SDL_SCANCODE_UP || key == SDL_SCANCODE_DOWN;
}

void repeatArrow(SDL_Scancode key, Uint64& at)
{
    const Uint64 now = SDL_GetTicks();
    if (now < at)
        return;
    at = now + kArrowRepeatEveryMs;
    pushKey(key, true, true);
}

/* Each button of a pad with numbered ones, once, as it is first pressed: what its row in
 * s_rawPads should be, from the log of a player whose buttons are mixed up. */
void logNumberedButtons(nfs::u32 slot, const Slot& pad, Uint64& seen)
{
    const int count = SDL_min(SDL_GetNumJoystickButtons(pad.handle), 64);
    for (int i = 0; i < count; ++i)
    {
        if ((seen >> i & 1) || !SDL_GetJoystickButton(pad.handle, i))
            continue;
        seen |= Uint64(1) << i;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "gamepad slot %u: button %d of %04x:%04x", unsigned(slot), i,
                    unsigned(SDL_GetJoystickVendor(pad.handle)), unsigned(SDL_GetJoystickProduct(pad.handle)));
    }
}

void updateButtonKeys()
{
    const Gamepad::Context context = Gamepad::Context(s_context.load(std::memory_order_relaxed));
    static Gamepad::Context s_contextBefore = context;
    const bool sameContext = s_contextBefore == context;
    s_contextBefore = context;
    // The first frame resolves and logs every binding, before anything is pressed.
    buttonBindings();
    takeRaceButtons();
    // The on-screen controls held as the game's own changed.
    for (nfs::u32 function = 0; function < Gamepad::kFunctionCount; ++function)
        updateTouchKey(function);
    for (nfs::u32 slot = 0; slot < Gamepad::kSlotCount; ++slot)
    {
        SlotButtons& buttons = s_slotButtons[slot];
        const Slot source = slotNow(slot);
        /* A pad that leaves its slot -- unplugged, or handed to the other
         * player -- lets go of whatever it held, or the key would stay down. */
        if (buttons.pad != source.id)
        {
            for (size_t i = 0; i < kPadButtons; ++i)
            {
                if (buttons.sent[i])
                    sendKey(buttons.sentAs[i], false);
                buttons.held[i] = buttons.sent[i] = false;
            }
            buttons.pad = source.id;
            buttons.numbersSeen = 0;
        }
        if (!source.handle)
            continue;
        if (source.raw)
            logNumberedButtons(slot, source, buttons.numbersSeen);
        for (size_t i = 0; i < kPadButtons; ++i)
        {
            const SDL_Scancode key = keyOf(slot, i, context);
            /* A key that is down goes up as soon as it stops being what this
             * button means -- a race gave way to a menu under a thumb that
             * never moved.  Another key in the same race is the same thing done
             * with the game's controls changed, and takes over. */
            bool anew = false;
            if (buttons.sent[i] && buttons.sentAs[i] != key)
            {
                sendKey(buttons.sentAs[i], false);
                buttons.sent[i] = false;
                anew = sameContext;
            }
            const bool down = buttonDown(source, s_padButtons[i], buttons.held[i]);
            const bool changed = down != buttons.held[i] || anew;
            buttons.held[i] = down;
            if (down && !buttons.sent[i] && changed)
            {
                sendKey(key, true);
                buttons.sentAs[i] = key;
                buttons.sent[i] = true;
                buttons.repeatAt[i] = SDL_GetTicks() + kArrowRepeatAfterMs;
            }
            else if (!down && buttons.sent[i])
            {
                sendKey(buttons.sentAs[i], false);
                buttons.sent[i] = false;
            }
            else if (buttons.sent[i] && repeatingArrow(buttons.sentAs[i]))
            {
                // Held on from a race into a menu it waits as long as one pressed there.
                if (context == Gamepad::Context::Race)
                    buttons.repeatAt[i] = SDL_GetTicks() + kArrowRepeatAfterMs;
                else
                    repeatArrow(buttons.sentAs[i], buttons.repeatAt[i]);
            }
        }
    }
}

}

void Gamepad::setRaceButtons(nfs::u32 slot, std::vector<std::string> values)
{
    if (slot >= kSlotCount)
        return;
    std::lock_guard<std::mutex> lock(s_newButtonsMutex);
    s_newButtons[slot] = std::move(values);
}

void Gamepad::setControls(nfs::u32 player, const Controls& controls)
{
    if (player >= kSlotCount)
        return;
    std::lock_guard<std::mutex> lock(s_controlsMutex);
    s_controls[player] = controls;
}

void Gamepad::touchControl(nfs::u32 function, bool down)
{
    if (function >= kFunctionCount)
        return;
    s_touchHeld[function] = down;
    updateTouchKey(function);
}

void Gamepad::context(Context context)
{
    s_context.store(int(context), std::memory_order_relaxed);
}

Gamepad::Gamepad(nfs::u32 gamepadIndex)
    :   m_slot(gamepadIndex)
{
    refreshSlots();
    SDL_SetJoystickEventsEnabled(false);
}

Gamepad::~Gamepad()
{
    forcefeedback::detach(this);
    /* The slot outlives the device object: the joystick handle belongs to the
     * slot table, which survives the game releasing and recreating its
     * devices. */
}

nfs::u32 Gamepad::getCount()
{
    return kSlotCount;
}

/* The shape a slot reports never changes, whatever is or is not plugged in.
 * The game keeps a description of every device in config.dat and compares it
 * with what it finds at each start; on any difference it throws its control
 * bindings away and generates new ones.  So a slot is always the same two
 * axes and no buttons -- which is also exactly what the launcher's control
 * profile describes when it writes that file (ControlProfile.java). */
nfs::u32 Gamepad::getButtonCount() const
{
    return 0;
}

nfs::u32 Gamepad::getAxesCount() const
{
    return 2;
}

bool Gamepad::touchSteering()
{
    return s_touchSteering;
}

GamepadState Gamepad::getState() const
{
    GamepadState result;
    memset(&result, 0, sizeof(result));

    /* A pad is read by polling its live state.  SDL's joystick and gamepad
     * *events* are no use here: the constructor turns joystick events off
     * (the game enumerates its DirectInput devices before a frame is drawn),
     * and SDL3 derives gamepad events from joystick events, so neither ever
     * arrives -- but the state queried below stays current regardless. */
    /* The game's dead zone and saturation go on what the pad itself reports,
     * before the buttons and the touch overlay are blended in: those only ever
     * ask for the centre or full travel, which no dead zone changes anyway. */
    const AxisResponse& steerResponse = m_axisResponse[kAxisSteer];
    const AxisResponse& pedalResponse = m_axisResponse[kAxisPedals];
    const Slot slot = m_slot < kSlotCount ? slotNow(m_slot) : Slot();
    if (slot.gamepad)
    {
        result.axes[kAxisSteer] = nfs::s16(shapeAxis(
            SDL_GetGamepadAxis(slot.gamepad, SDL_GAMEPAD_AXIS_LEFTX), steerResponse));
        /* Both triggers share one axis, the way combined pedals did on wheels
         * of the time: the right trigger pulls it up, towards accelerate, the
         * left one down, towards brake.  SDL's standard layout rests a trigger
         * at 0 and takes it to 32767, so the difference always fits -- and
         * pressing both cancels out, as those pedals did.  Each trigger is
         * half of that axis, from its centre to one end, so the pedals' dead
         * zone goes on each before they are combined: on the difference it
         * would swallow a light press of one whenever the other rested on its
         * trigger too. */
        result.axes[kAxisPedals] = nfs::s16(
              shapeAxis(SDL_GetGamepadAxis(slot.gamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER), pedalResponse)
            - shapeAxis(SDL_GetGamepadAxis(slot.gamepad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), pedalResponse));
    }
    else if (SDL_Joystick* pad = slot.handle)
    {
        /* A device SDL has no gamepad mapping for: its first two axes, where
         * a plain joystick keeps them. */
        const int axes = SDL_GetNumJoystickAxes(pad);
        if (axes > 0)
            result.axes[kAxisSteer] = nfs::s16(shapeAxis(SDL_GetJoystickAxis(pad, 0), steerResponse));
        if (axes > 1)
            result.axes[kAxisPedals] = nfs::s16(shapeAxis(SDL_GetJoystickAxis(pad, 1), pedalResponse));
    }
    // The triggers of a pad with numbered buttons are two of them.
    if (slot.raw && !slot.wheel)
        blendAxis(result, kAxisPedals, 32767 * (int(numberedDown(slot, slot.raw->leftTrigger))
                                                - int(numberedDown(slot, slot.raw->rightTrigger))));

    /* Presses bound to this slot's axes, full travel each: the pads' buttons,
     * then the on-screen controls and a keyboard's arrows.  While a race is
     * driven, and not in a menu, which reads the axes as arrows of its own and
     * hears those presses as keys.  The two ways of an axis at once are
     * neither. */
    if (Context(s_context.load(std::memory_order_relaxed)) != Context::Race)
        return result;
    int pushed[2] = {};
    const auto push = [this, &pushed](nfs::u32 player, nfs::u32 function) {
        const Control control = controlOf(player, int(function));
        if (control.device == int(m_slot) && control.axis < SDL_arraysize(pushed))
            pushed[control.axis] += control.direction;
    };
    const auto blend = [&result, &pushed]() {
        for (nfs::u32 axis = 0; axis < SDL_arraysize(pushed); ++axis)
        {
            blendAxis(result, axis, 32767 * SDL_clamp(pushed[axis], -1, 1));
            pushed[axis] = 0;
        }
    };
    for (nfs::u32 player = 0; player < kSlotCount; ++player)
    {
        const Slot pad = slotNow(player);
        for (size_t i = 0; i < kPadButtons && pad.handle; ++i)
        {
            const ButtonBinding binding = buttonBinding(player, i, Context::Race);
            // A stick and a trigger are the axes already.
            if (binding.function >= 0 && s_padButtons[i].button != SDL_GAMEPAD_BUTTON_INVALID
                && buttonDown(pad, s_padButtons[i], false))
                push(player, nfs::u32(binding.function));
        }
    }
    blend();
    const bool padSteers = std::abs(int(result.axes[kAxisSteer])) > kPadSteerThreshold;
    static const SDL_Scancode s_arrows[] =  // kSteerRight on
        { SDL_SCANCODE_RIGHT, SDL_SCANCODE_LEFT, SDL_SCANCODE_UP, SDL_SCANCODE_DOWN };
    const bool* keyboard = SDL_GetKeyboardState(nullptr);
    for (nfs::u32 function = 0; function < kFunctionCount; ++function)
        if (s_touchHeld[function] || (function < SDL_arraysize(s_arrows) && keyboard[s_arrows[function]]))
            push(0, function);
    if (m_slot == 0 && (pushed[kAxisSteer] != 0 || padSteers))
        s_touchSteering = pushed[kAxisSteer] != 0;
    blend();
    return result;
}


}


#ifdef __ANDROID__
namespace {
// SDL supplies an attached JNIEnv on every calling thread. No global Activity refs.
void androidForceFeedback(nfs::u32 slot,float strength,const nfs::Gamepad::RumbleDetail& detail) {
    JNIEnv* env=static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity=static_cast<jobject>(SDL_GetAndroidActivity());
    if(!env||!activity)return;
    jclass cls=env->GetObjectClass(activity);
    jmethodID method=env->GetMethodID(cls,"onForceFeedback","(IFFFFFF)V");
    if(method)env->CallVoidMethod(activity,method,jint(slot),jfloat(strength),jfloat(detail.impact),
                                  jfloat(detail.road),jfloat(detail.roadHz),jfloat(detail.engine),jfloat(detail.engineHz));
    if(env->ExceptionCheck())env->ExceptionClear();
    env->DeleteLocalRef(cls);env->DeleteLocalRef(activity);
}
}

#endif
bool nfs::Gamepad::hasForceFeedback() const {
#ifdef __ANDROID__
    /* Yes, for both slots, whatever is plugged in.  A pad's vibration belongs
     * to the game now -- Options -> Controllers -> Force Feedback, with Stick
     * Volume at zero as the off switch -- and the game asks this once, at
     * startup: an answer that followed the hardware would leave a pad
     * connected later without force feedback for the whole session.  The
     * pads' motors go out through SDL (pushRumble), quiet unless the launcher
     * chose the gamepad; the phone's motor keeps its own switch and strength
     * in the launcher, applied in GameHaptics. */
    return true;
#else
    SDL_Joystick* pad=joystick();
    return pad&&SDL_GetBooleanProperty(SDL_GetJoystickProperties(pad),SDL_PROP_JOYSTICK_CAP_RUMBLE_BOOLEAN,false);
#endif
}
void nfs::Gamepad::rumble(float strength) {
    rumble(strength,RumbleDetail());
}
void nfs::Gamepad::rumble(float strength,const RumbleDetail& detail) {
    /* The pad's two motors, sent with the race's own on the next frame
     * (pushRumble). */
    if(m_slot<kSlotCount) {
        std::lock_guard<std::mutex> lock(s_motorMutex);
        s_gameMotors[m_slot].large=detail.large;s_gameMotors[m_slot].small=detail.small;
    }
#ifdef __ANDROID__
    // The phone, player one's alone, picks its own from the rest (GameHaptics).
    if(m_slot==0)androidForceFeedback(m_slot,strength,detail);
#else
    (void)strength;
#endif
}
void nfs::Gamepad::phoneTick(float turn) {
#ifdef __ANDROID__
    JNIEnv* env=static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity=static_cast<jobject>(SDL_GetAndroidActivity());
    if(!env||!activity)return;
    jclass cls=env->GetObjectClass(activity);
    jmethodID method=env->GetMethodID(cls,"onPhoneTick","(F)V");
    if(method)env->CallVoidMethod(activity,method,jfloat(turn));
    if(env->ExceptionCheck())env->ExceptionClear();
    env->DeleteLocalRef(cls);env->DeleteLocalRef(activity);
#else
    (void)turn;
#endif
}

