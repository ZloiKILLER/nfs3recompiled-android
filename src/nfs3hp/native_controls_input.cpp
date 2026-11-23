#include "native_controls_host.h"
#include "native_controls_input.h"
#include "native_frontend_screen.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_appwindow.h"
#include "native_game.h"
#include "crt.h"
#include "native_arena.h"
#include "os_threads.h"
#include "os_system.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

/* The game's side of DirectInput: the devices found and opened, the mouse, the
 * keyboard and the joysticks read, their force-feedback effects.
 * The game's code calls each by the name it has here.
 *
 * Each is a typed function under a name of its own; the window's WM_SETCURSOR
 * handler keeps a thunk under the game's name for the window's procedure,
 * which still calls it through its table.  What the game hands DirectInput by
 * address -- a DIPROPDWORD, a DIDEVCAPS, the mouse's buffer of events -- is
 * the function's own C++ local, handed as a host pointer; what lies in the
 * game's data (the joysticks' states, the effects' records, the handles'
 * slots) as a host pointer into the game's memory.  What the game asked of
 * DirectInput -- DirectInputCreateA and each method of its objects -- it asks
 * of the port (controls::di, native_controls_host.h): there is no DirectInput
 * behind it, only the port's pads, mouse and keyboard.
 *
 * The devices: 0 to 15 the joysticks, 0x10 all of them, 0x11 the mouse, 0x12
 * the keyboard, 0x13 every one.  A joystick's record, 0x88 bytes from
 * 0x5f1ff8: its kind (1 a stick, 2 a wheel, 4 a gamepad; bit 3 force
 * feedback), its product's name at 4, the buttons it has at 0x38 (a bit
 * each), its hats at 0x3c, its axes at 0x40, at 0x48 each axis's dead zone
 * and 100 less its saturation, in percent.  An effect's record, 0x88 bytes
 * from 0x5f28f0: the DIEFFECT DirectInput is handed, its type's parameters
 * at 0x34, its envelope's at 0x68, its direction at 0x78, whether it plays
 * at 0x80, its type at 0x84. */
namespace nfs3hp
{
namespace controls
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u32;
using nfs::s32;

// DirectInput's objects: itself, the mouse's and the keyboard's devices, the
// mouse's event.
constexpr u32 kDirectInput = 0x554ee4, kMouse = 0x554ee8, kKeyboard = 0x554eec;
constexpr u32 kMouseEvent = 0x554ef0;
constexpr u32 kJoystickCount = 0x554ef8, kEffectCount = 0x554efc;
constexpr u32 kJoysticksLooked = 0x554f00;  // EnumDevices asked once
// The joysticks: their devices, 16; their records.
constexpr u32 kJoysticks = 0x5f1fb8;
constexpr u32 kJoystickRecords = 0x5f1ff8, kJoystickBytes = 0x88, kAllJoystickBytes = 0x880;
constexpr u32 kJoystickName = 0x5f1ffc, kJoystickNameEnd = 0x5f202d;
constexpr u32 kJoystickButtons = 0x5f2030, kJoystickHats = 0x5f2034, kJoystickAxes = 0x5f2038;
constexpr u32 kJoystickResolution = 0x5f203c;  // 0x4b each
constexpr u32 kJoystickDeadZone = 0x5f2040, kJoystickSaturation = 0x5f2044;  // 8 bytes an axis
// The effects: their objects, 30; their records; the axes they all share.
constexpr u32 kEffects = 0x5f2878, kEffectRecords = 0x5f28f0;
constexpr u32 kEffectAxes = 0x5f1fb0;
constexpr u32 kEffectFlags = 0x5f28f4, kEffectDuration = 0x5f28f8, kEffectPeriod = 0x5f28fc;
constexpr u32 kEffectGain = 0x5f2900, kEffectTrigger = 0x5f2904, kEffectRepeat = 0x5f2908;
constexpr u32 kEffectAxisCount = 0x5f290c, kEffectAxisList = 0x5f2910, kEffectDirections = 0x5f2914;
constexpr u32 kEffectEnvelope = 0x5f2918, kEffectParameterBytes = 0x5f291c, kEffectParameters = 0x5f2920;
constexpr u32 kEffectEnvelopeValues = 0x5f2958, kEffectDirection = 0x5f2968, kEffectDirection2 = 0x5f296c;
constexpr u32 kEffectPlaying = 0x5f2970, kEffectType = 0x5f2974;
// The game's tables, as it has them: the effects' GUIDs (their places in the game's data) by type, the parameters'
// bytes by type (the sizes createEffect's jump table picks); an axis's offset in DIJOYSTATE is its number times 4.
constexpr u32 kEffectGuids[13] = {0x56b848, 0x56b858, 0x56b868, 0x56b878, 0x56b888, 0x56b898, 0x56b8a8,
                                  0x56b8b8, 0x56b8c8, 0x56b8c8, 0x56b8d8, 0x56b8e8, 0x56b8f8};
constexpr u32 kParameterSizes[13] = {4, 8, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x18, 0x30, 0x18, 0x18, 0x18};
// The mouse: the pointer's bounds and where it is, its buttons -- held in
// the low byte, let go since in the next -- its wheel, whether the buttons
// are swapped; the game's handler of the buttons let go.
constexpr u32 kPointerLeft = 0x5f38e0, kPointerTop = 0x5f38e4;
constexpr u32 kPointerRight = 0x5f38e8, kPointerBottom = 0x5f38ec;
constexpr u32 kPointerX = 0x5f38f0, kPointerY = 0x5f38f4;
constexpr u32 kButtons = 0x5f38f8, kButtonsLetGo = 0x5f38f9, kWheel = 0x5f38fc;
constexpr u32 kButtonsSwapped = 0x5f3900;
constexpr u32 kButtonHandler = 0x56446c;
// DirectInput's GUIDs and formats.
constexpr u32 kSysMouse = 0x56b908, kDevice2Interface = 0x56b918;
constexpr u32 kMouseFormat = 0x52f020, kJoystickFormat = 0x52f300;
constexpr u32 kSetCursorMessage = 0x20;
// The devices.
constexpr u32 kAllJoysticks = 0x10, kTheMouse = 0x11, kTheKeyboard = 0x12, kEveryDevice = 0x13;
constexpr u32 kInputLost = 0x8007001e, kNotAcquired = 0x8007000c;

using App = nfs::App;
using i16 = std::int16_t;
using nfs::u8;

constexpr u32 kEffectBytes = 0x88;
constexpr u8 kForceFeedback = 8;  // in a joystick's kind
// DISFFC_: SendForceFeedbackCommand's commands.
constexpr u32 kReset = 1, kStopAll = 2, kPause = 4, kContinue = 8, kActuatorsOn = 0x10, kActuatorsOff = 0x20;
constexpr u32 kEffectsMade = 0x1e;  // the effects' records

bool isJoystick(u32 device)
{
    return s32(device) >= 0 && s32(device) < 0x10;
}

/* Joystick `joystick`'s device (0 none), and whether it has force feedback. */
u32 joystickDevice(App* app, u32 joystick)
{
    return at(app, kJoysticks + joystick * 4);
}

bool forceFeedback(App* app, u32 joystick)
{
    return byte(app, kJoystickRecords + joystick * kJoystickBytes) & kForceFeedback;
}

u32 effectObject(App* app, u32 effect)
{
    return at(app, kEffects + effect * 4);
}

/* The game's memory at `address` as a host pointer to a T, none for 0: what
 * the game hands DirectInput from its data. */
template <typename T>
T* pointer(App* app, u32 address)
{
    return address != 0 ? &app->getMemory<T>(address) : nullptr;
}

/* The DIPROPDWORD of the whole device (DIPH_DEVICE): {0x14, 0x10, 0, 0, `value`}. */
di::PropertyDword deviceRecord(u32 value)
{
    return di::PropertyDword{0x14, 0x10, 0, 0, value};
}

}  // namespace

namespace
{
void startInput(App* app);
void stopAllEffects(App* app, u32 joystick);
void resetJoysticks(App* app);
u32 acquire(App* app, u32 device);
bool acquiredBy(u32 result);
u32 effectMethod(App* app, u32 effect, u32 (*method)(App*, u32));
u32 effectPlays(App* app, u32 effect);
u32 readZone(App* app, u32 joystick, u32 axis, u32 which);
u32 openTheMouse(App* app);
u32 cooperate(App* app, u32 device, u32 flags);
Zone axisZone(App* app, u32 joystick, u32 axis, bool read, u32 which, u32 percent);
u32 joystickAttached(App* app, u32 instance, u32 input);

/* The game's fill with zeros (nfs3hp::fillZero): `bytes` from `address`. */
void zero(App* app, u32 address, u32 bytes)
{
    ea::clearBytes(app, address, bytes);
}
}  // namespace

namespace
{

/* 0x434f20: DirectInput started, where it is not: the joysticks' records
 * cleared, their devices and the effects' none, DirectInputCreateA asked for
 * version 5, and the mouse opened (openTheMouse).  Nothing kept if it fails.
 * The eax the code leaves (`eaxBefore` where nothing is done, the HRESULT where DirectInput fails, else
 * the mouse's). */
u32 startedInput(App* app, u32 eaxBefore)
{
    if (at(app, kDirectInput) != 0)
        return eaxBefore;
    zero(app, kJoystickRecords, kAllJoystickBytes);
    for (u32 joystick = 0; joystick < 0x10; ++joystick)
    {
        put(app, kJoysticks + joystick * 4, 0);
        put(app, kJoystickResolution + joystick * kJoystickBytes, 0x4b);
    }
    for (u32 effect = 0; effect < kEffectsMade; ++effect)
        put(app, kEffects + effect * 4, 0);
    put(app, kJoystickCount, 0);
    // DirectInputCreateA(the program's module, version 5, &DirectInput, no outer)
    const u32 created = di::create(app, pointer<u32>(app, kDirectInput));
    if (created != 0)
    {
        put(app, kDirectInput, 0);
        return created;
    }
    return openTheMouse(app);
}

/* startedInput for a caller that wants no eax. */
void startInput(App* app)
{
    startedInput(app, 0);
}

}  // namespace

/* 0x434f20, called as C++. */
void startInputCore(App* app)
{
    startInput(app);
}

/* 0x434fd0: DirectInput stopped: the mouse let go and released (its event's
 * handle closed, though kept), the keyboard, each joystick, then DirectInput
 * itself; no joysticks. */
void stopInput(App* app)
{
    if (at(app, kDirectInput) != 0)
    {
        if (at(app, kMouse) != 0)
        {
            const u32 event = at(app, kMouseEvent);
            if (event != 0)
                os::events::close(event);
            di::device::unacquire(app, at(app, kMouse));
            di::device::release(app, at(app, kMouse));
            put(app, kMouse, 0);
        }
        if (at(app, kKeyboard) != 0)
        {
            di::device::unacquire(app, at(app, kKeyboard));
            di::device::release(app, at(app, kKeyboard));
            put(app, kKeyboard, 0);
        }
        for (u32 joystick = 0; joystick < 0x10; ++joystick)
        {
            if (joystickDevice(app, joystick) == 0)
                continue;
            di::device::unacquire(app, joystickDevice(app, joystick));
            di::device::release(app, joystickDevice(app, joystick));
            put(app, kJoysticks + joystick * 4, 0);
        }
        di::release(app, at(app, kDirectInput));
        put(app, kDirectInput, 0);
    }
    put(app, kJoystickCount, 0);
}

namespace
{

/* 0x4350a0: the mouse opened, DirectInput started first if it is not: the
 * buttons' swap asked of Windows (and put back), the device made, its
 * format the mouse's, exclusive in the foreground, an event for its data
 * and a buffer of 32 events (a DIPROPDWORD), the window's WM_SETCURSOR
 * handler ours (hideCursor, the old one kept); then acquired, the buttons
 * and the wheel none, the pointer's bounds the 640 by 480 screen.  1, or 0
 * when it fails. */
u32 openTheMouse(App* app)
{
    if (at(app, kDirectInput) == 0)
    {
        startInput(app);
        if (at(app, kDirectInput) == 0)
            return 0;
    }
    if (at(app, kMouse) == 0)
    {
        /* Whether the system's mouse buttons were swapped, found by swapping them and put back:
         * the port's are never swapped. */
        put(app, kButtonsSwapped, 0);
        if (di::createDevice(app, at(app, kDirectInput), pointer<nfs::Guid>(app, kSysMouse),
                             pointer<u32>(app, kMouse), 0)
            != 0)
            return 0;
        if (di::device::setDataFormat(app, at(app, kMouse), kMouseFormat) != 0)
            return 0;
        if (cooperate(app, kTheMouse, 5) == 0)  // DISCL_EXCLUSIVE | DISCL_FOREGROUND
            return 0;
        const os::Handle event = os::events::make(app, false, false);
        put(app, kMouseEvent, event);
        if (di::device::setEventNotification(app, at(app, kMouse), event) != 0)
            return 0;
        // SetProperty(the mouse, DIPROP_BUFFERSIZE, {0x14, 0x10, 0, DIPH_DEVICE, 32})
        const di::PropertyDword record = deviceRecord(0x20);
        if (di::device::setProperty(app, at(app, kMouse), 1, &record) != 0)
            return 0;
        // appwindow's: our handler of WM_SETCURSOR (setCursorHandled) takes the message's place.
        frontend::appwindow::handlerSet(app, kSetCursorMessage, frontend::appwindow::WindowHandler::SetCursor);
    }
    if (at(app, kMouse) != 0)
        acquire(app, kTheMouse);
    put(app, kButtons, 0);
    put(app, kWheel, 0);
    boundPointer(app, 0, 0, 0x280, 0x1e0);
    return 1;
}

}  // namespace

/* 0x4352d0: the pointer's bounds, and the pointer put back inside them, where
 * there is a mouse (frontend::screen::placePointer). */
void boundPointer(App* app, u32 left, u32 top, u32 right, u32 bottom)
{
    if (at(app, kMouse) == 0)
        return;
    put(app, kPointerLeft, left);
    put(app, kPointerTop, top);
    put(app, kPointerRight, right);
    const u32 y = at(app, kPointerY), x = at(app, kPointerX);
    put(app, kPointerBottom, bottom);
    frontend::screen::placePointer(app, x, y);
}

namespace
{

// DirectInput's buffer of the mouse's events: 32 DIDEVICEOBJECTDATA at most,
// an event's offset in DIMOUSESTATE at 0, its data at 4.
constexpr u32 kMostEvents = 0x20, kEventBytes = 0x10;
constexpr u32 kMouseX = 0, kMouseY = 4, kMouseWheel = 8, kFirstButton = 0xc, kLastButton = 0xf;
constexpr u32 kPressed = 0x80;         // in a button's data
constexpr u32 kButtonBits = 0xf;       // buttons 0 to 3, a bit each
constexpr u32 kLetGo = 0xf00;          // kButtons' word: those let go, its second byte

/* The game's handler of the mouse's buttons let go ([0x56446c]), handed the buttons' word, those let go
 * only: what it gives back.  The word is 1 once the game's start and its menus' end have installed the
 * game's handler (the flags' or); until then it is the game's data's start value (the library's hook
 * that answers 0), which is not 1. */
u32 buttonsLetGo(App* app, u32 letGo)
{
    if (at(app, kButtonHandler) == 1)
        return frontend::simcameras::orFlags(app, letGo);
    return frontend::eashapes::returnZero(app);
}

/* The pointer's x or y at `place` moved by `by`, put back within [low] and
 * [high]: where it moved to before it was put back. */
u32 movePointer(App* app, u32 place, u32 low, u32 high, u32 by)
{
    const u32 moved = at(app, place) + by;
    put(app, place, moved);
    if (s32(moved) < s32(at(app, low)))
        put(app, place, at(app, low));
    else if (s32(moved) > s32(at(app, high)))
        put(app, place, at(app, high));
    return moved;
}

/* The buttons, the wheel, x and y, in that order, handed out where they are
 * asked for (`buttons` and so on, not null): the last word handed out, none
 * where none was asked for. */
std::optional<u32> handOut(App* app, u32* buttons, u32* x, u32* y, u32* wheel)
{
    std::optional<u32> last;
    auto give = [&](u32* to, u32 from) {
        if (!to)
            return;
        last = at(app, from);
        *to = *last;
    };
    give(buttons, kButtons);
    give(wheel, kWheel);
    give(x, kPointerX);
    give(y, kPointerY);
    return last;
}

/* An event's word at `offset` in the mouse's buffer. */
u32 eventWord(const u8* event, u32 offset)
{
    u32 word;
    std::memcpy(&word, event + offset, sizeof word);
    return word;
}

}  // namespace

/* 0x435310: the mouse read -- what DirectInput has buffered of it, up to 32
 * events: the pointer moved within its bounds, the wheel, buttons 0 to 3
 * pressed and let go (the first two swapped as Windows has them, and the
 * other two with them) -- and handed out (handOut), the game's handler called
 * with the buttons let go.  Lost or not acquired, the mouse is acquired
 * again; read or not, what it had is handed out, the buttons none.
 *
 * What the code leaves in eax, which 0x4bc530 and 0x451500 give back as
 * theirs (their callers read none of it): the buttons' address where there is
 * no mouse; DirectInput's answer where it would not read, or how many devices
 * it acquired again; the handler's answer; else the last word handed out, or
 * without one what the last event left -- where it moved the pointer to, the
 * wheel, the button's offset -- or the buttons held where there was none. */
u32 mouseRead(App* app, u32 buttonsAt, u32 xAt, u32 yAt, u32 wheelAt)
{
    if (at(app, kMouse) == 0)
        return buttonsAt;
    return host::mouseRead(app, pointer<u32>(app, buttonsAt), pointer<u32>(app, xAt), pointer<u32>(app, yAt),
                           pointer<u32>(app, wheelAt));
}

/* mouseRead handing out to host pointers (none for those not asked for); 0
 * where there is no mouse. */
u32 host::mouseRead(App* app, u32* buttons, u32* x, u32* y, u32* wheel)
{
    const u32 mouse = at(app, kMouse);
    if (mouse == 0)
        return 0u;
    u8 events[kMostEvents * kEventBytes] = {};
    u32 count = kMostEvents;
    put(app, kWheel, 0);
    // GetDeviceData(the mouse, an event's bytes, the events, &how many, 0)
    const u32 result = di::device::deviceData(app, mouse, kEventBytes, events, &count, 0);
    if (result != 0)
    {
        put(app, kButtons, 0);
        handOut(app, buttons, x, y, wheel);
        if (result != kNotAcquired && result != kInputLost)
            return result;
        return acquire(app, kTheMouse);
    }
    u32 left = at(app, kButtons) & kButtonBits;  // those held; those let go forgotten
    put(app, kButtons, left);
    const u32 read = count;
    for (u32 i = 0; i < read; ++i)
    {
        const u8* event = events + i * kEventBytes;
        u32 offset = eventWord(event, 0);
        const u32 data = eventWord(event, 4);
        if (offset == kMouseX)
            left = movePointer(app, kPointerX, kPointerLeft, kPointerRight, data);
        else if (offset == kMouseY)
            left = movePointer(app, kPointerY, kPointerTop, kPointerBottom, data);
        else if (offset == kMouseWheel)
        {
            put(app, kWheel, data);
            left = data;
        }
        else
        {
            const bool button = offset >= kFirstButton && offset <= kLastButton;
            if (button && at(app, kButtonsSwapped) != 0)
                offset ^= 1;  // 0 and 1 swapped, 2 and 3
            if (button)
            {
                const u8 bit = u8(1 << (offset - kFirstButton));
                if (data & kPressed)
                    putByte(app, kButtons, byte(app, kButtons) | bit);
                else
                {
                    putByte(app, kButtons, byte(app, kButtons) ^ bit);
                    putByte(app, kButtonsLetGo, byte(app, kButtonsLetGo) | bit);
                }
            }
            left = offset;
        }
    }
    const std::optional<u32> handed = handOut(app, buttons, x, y, wheel);
    if ((byte(app, kButtonsLetGo) & kButtonBits) != 0)
        return buttonsLetGo(app, at(app, kButtons) & kLetGo);
    return handed.value_or(left);
}

/* 0x435600: the joysticks, looked for once -- EnumDevices for the attached
 * ones (joystickAttached), each described (describe) -- and acquired, their
 * force feedback reset, when there are any.  How many there are; 0 when
 * DirectInput will not start. */
u32 lookForJoysticks(App* app)
{
    bool look = true;
    if (at(app, kDirectInput) == 0)
    {
        startInput(app);
        if (at(app, kDirectInput) == 0)
            return 0;
    }
    else if (at(app, kJoysticksLooked) != 0)
        look = false;
    if (look)
    {
        const u32 count = at(app, kJoystickCount);
        put(app, kJoysticksLooked, 1);
        if (count == 0)
        {
            // EnumDevices(DirectInput, DIDEVTYPE_JOYSTICK, joystickAttached, DirectInput, DIEDFL_ATTACHEDONLY)
            const u32 input = at(app, kDirectInput);
            di::enumDevices(app, input, 4, joystickAttached, input, 1);
            describe(app, kAllJoysticks);
        }
        if (at(app, kJoystickCount) != 0)
        {
            acquire(app, kAllJoysticks);
            resetJoysticks(app);
        }
    }
    return at(app, kJoystickCount);
}

/* 0x435690: joystick `joystick` described, where it is not yet -- acquired;
 * whether it has force feedback, the buttons (up to 32), hats (4) and axes
 * (8) it has, by asking for each object's info, and each axis's dead zone
 * and saturation (readZone).  The DIDEVCAPS and the
 * DIDEVICEOBJECTINSTANCE DirectInput fills are its own.  Its record, or 0;
 * for all of them (0x10) each from the 15th down, joystick 0's. */
u32 describe(App* app, u32 joystick)
{
    if (s32(joystick) > 0x10 || s32(joystick) < 0)
        return 0;
    if (joystick == kAllJoysticks)
    {
        u32 record = 0;
        for (u32 each = 0x10; each-- > 0;)
            record = describe(app, each);
        return record;
    }
    if (at(app, kDirectInput) == 0)
    {
        startInput(app);
        if (at(app, kDirectInput) == 0)
            return 0;
    }
    if (joystickDevice(app, joystick) == 0)
        return 0;
    const u32 record = joystick * kJoystickBytes;
    acquire(app, joystick);
    if (at(app, record + kJoystickButtons) == 0 && at(app, record + kJoystickAxes) == 0)
    {
        // GetCapabilities(the joystick, a DIDEVCAPS of 0x2c).
        di::Capabilities caps{};
        caps.dwSize = 0x2c;
        if (di::device::capabilities(app, joystickDevice(app, joystick), &caps) != 0)
            return 0;
        if (caps.dwFlags & 0x100)  // DIDC_FORCEFEEDBACK
            app->getMemory<u8>(kJoystickRecords + record) |= kForceFeedback;
        // Each object: GetObjectInfo(the joystick, a DIDEVICEOBJECTINSTANCE of 0x13c, its offset,
        // DIPH_BYOFFSET); whether it is there.
        di::ObjectInstance info{};
        info.dwSize = 0x13c;
        auto there = [&](u32 offset) {
            return di::device::objectInfo(app, joystickDevice(app, joystick), &info, offset, 1) == 0;
        };
        // The buttons: at 0x30 on.
        for (u32 button = 0, found = 0; found < caps.dwButtons && s32(button) < 0x20; ++button)
        {
            if (there(button + 0x30))
            {
                put(app, record + kJoystickButtons, at(app, record + kJoystickButtons) | u32(1) << button);
                ++found;
            }
        }
        // The hats: at 0x20 on.
        for (u32 hat = 0, found = 0; found < caps.dwPOVs && s32(hat) < 4; ++hat)
        {
            if (there(hat * 4 + 0x20))
            {
                put(app, record + kJoystickHats, at(app, record + kJoystickHats) | u32(1) << hat);
                ++found;
            }
        }
        // The axes: at their offsets in DIJOYSTATE; each one's zones.
        for (u32 axis = 0, found = 0; found < caps.dwAxes && s32(axis) < 8; ++axis)
        {
            if (!there(axis * 4))
                continue;
            put(app, record + kJoystickAxes, at(app, record + kJoystickAxes) | u32(1) << axis);
            readZone(app, joystick, axis, 0);
            ++found;
            readZone(app, joystick, axis, 1);
        }
    }
    return kJoystickRecords + record;
}

namespace
{

}  // namespace

/* 0x4358f0: joystick `joystick` read into the DIJOYSTATE at `state` --
 * polled, its state taken -- and made the game's after it: the axes copied
 * to 0x50, the buttons pressed as bits at 0x70, the 4 hats' directions at
 * 0x74 (1 up to 8 round from north, 0 centred or none).  `state`, or 0;
 * lost or not acquired, the joystick acquired again. */
u32 readState(App* app, u32 joystick, u32 state)
{
    if (state == 0)
        return 0;
    return host::readState(app, joystick, &app->getMemory<u32>(state)) ? state : 0;
}

/* readState into a record the caller holds (kJoystickStateWords words); whether it was read. */
bool host::readState(App* app, u32 joystick, u32* state)
{
    if (!isJoystick(joystick) || joystickDevice(app, joystick) == 0)
        return false;
    u32 result = di::device::poll(app, joystickDevice(app, joystick));
    if (result != 0)
    {
        if (result == kInputLost || result == kNotAcquired)
            acquire(app, joystick);
        return false;
    }
    result = di::device::deviceState(app, joystickDevice(app, joystick), 0x50, state);
    if (result != 0)
    {
        if (result == kInputLost)
            acquire(app, joystick);
        return false;
    }
    const u8* const bytes = reinterpret_cast<const u8*>(state);
    state[0x70 / 4] = 0;
    state[0x50 / 4] = state[0];
    for (u32 i = 4; i < 0x20; i += 4)
        state[(0x50 + i) / 4] = state[i / 4];
    for (u32 button = 0; button < 0x20; ++button)
        if (bytes[0x30 + button] & 0x80)
            state[0x70 / 4] |= u32(1) << button;
    static const u32 kDirections[] = {0, 0x1194, 0x2328, 0x34bc, 0x4650, 0x57e4, 0x6978, 0x7b0c};
    for (u32 hat = 0; hat < 4; ++hat)
    {
        const u32 pov = state[0x20 / 4 + hat];
        if ((at(app, kJoystickHats + joystick * kJoystickBytes) & u32(1) << hat) && pov < 0xffff)
        {
            u32 direction = 0;
            for (u32 i = 0; i < 8; ++i)
                if (pov == kDirections[i])
                {
                    direction = i + 1;
                    break;
                }
            state[0x74 / 4 + hat] = direction;
        }
        else
            state[0x74 / 4 + hat] = 0;
    }
    return true;
}

namespace
{

/* 0x435ae0: joystick `joystick`'s axis `axis`'s dead zone (`which` 0) or
 * saturation asked of DirectInput (axisZone), in percent, kept in its record
 * -- the saturation as 100 less it.  What was asked. */
u32 readZone(App* app, u32 joystick, u32 axis, u32 which)
{
    const Zone zone = axisZone(app, joystick, axis, true, which, 0);
    const u32 record = joystick * kJoystickBytes + axis * 8;
    if (which == 0)
        put(app, record + kJoystickDeadZone, zone.percent);
    else
        put(app, record + kJoystickSaturation, 100 - zone.percent);
    return zone.percent;
}

}  // namespace

/* 0x435b40: joystick `joystick`'s axis `axis`'s dead zone (`which` 0) or
 * saturation (`which` 1: `percent` as 100 less it) set to `percent`
 * (axisZone). */
Zone setZone(App* app, u32 joystick, u32 axis, u32 which, u32 percent)
{
    return axisZone(app, joystick, axis, false, which, which == 1 ? 100 - percent : percent);
}

namespace
{

/* 0x435b60: the joysticks with force feedback reset (DISFFC_RESET)
 * (resetEach), looked for first when there are none. */
void resetEach(App* app)
{
    for (u32 joystick = 0; s32(joystick) < s32(at(app, kJoystickCount)); ++joystick)
    {
        const u32 device = joystickDevice(app, joystick);
        if (device != 0 && forceFeedback(app, joystick))
            di::device::sendForceFeedbackCommand(app, device, kReset);
    }
}

void resetJoysticks(App* app)
{
    if (at(app, kJoystickCount) == 0)
    {
        lookForJoysticks(app);
    }
    resetEach(app);
}

}  // namespace

namespace
{

/* 0x435bc0: joystick `joystick`'s autocentring on (`on` not 0) or off
 * (DIPROP_AUTOCENTER), where it has force feedback; every joystick's for all
 * of them (0x10) or every device (0x13). */
void autocenter(App* app, u32 joystick, u32 on)
{
    if (joystick == kAllJoysticks || joystick == kEveryDevice)
    {
        for (u32 each = 0; each < 0x10; ++each)
            autocenter(app, each, on);
        return;
    }
    if (!isJoystick(joystick) || joystickDevice(app, joystick) == 0 || !forceFeedback(app, joystick))
        return;
    const di::PropertyDword record = deviceRecord(on != 0 ? 1 : 0);
    di::device::setProperty(app, joystickDevice(app, joystick), 9, &record);
}

}  // namespace

namespace
{

/* 0x435c60, 0x435cc0, 0x435d90: force-feedback command `command` to joystick
 * `joystick` (SendForceFeedbackCommand), where it has force feedback; to
 * every joystick for all of them (0x10) or every device (0x13). */
void commandJoystick(App* app, u32 joystick, u32 command)
{
    if (joystick == kAllJoysticks || joystick == kEveryDevice)
    {
        for (u32 each = 0; each < 0x10; ++each)
            commandJoystick(app, each, command);
        return;
    }
    if (!isJoystick(joystick) || joystickDevice(app, joystick) == 0 || !forceFeedback(app, joystick))
        return;
    di::device::sendForceFeedbackCommand(app, joystickDevice(app, joystick), command);
}

}  // namespace

/* 0x435d20: joystick `joystick`'s effects stopped (stopAllEffects) and its
 * actuators on (DISFFC_SETACTUATORSON), where it has force feedback; every
 * joystick's for all of them (0x10) or every device (0x13). */
void actuatorsOnFor(App* app, u32 joystick)
{
    if (joystick == kAllJoysticks || joystick == kEveryDevice)
    {
        for (u32 each = 0; each < 0x10; ++each)
            actuatorsOnFor(app, each);
        return;
    }
    if (!isJoystick(joystick) || joystickDevice(app, joystick) == 0 || !forceFeedback(app, joystick))
        return;
    stopAllEffects(app, joystick);
    di::device::sendForceFeedbackCommand(app, joystickDevice(app, joystick), kActuatorsOn);
}

/* 0x435d90's core: joystick `joystick`'s actuators off (commandJoystick of
 * DISFFC_SETACTUATORSOFF). */
void actuatorsOffFor(App* app, u32 joystick)
{
    commandJoystick(app, joystick, kActuatorsOff);
}

namespace
{

/* effectMethod for an effect's number as a signed word (none below 0). */
void effectKeeping(App* app, u32 effect, u32 (*method)(App*, u32))
{
    const u32 number = u32(s32(i16(effect)));
    if (s32(number) >= 0)
        effectMethod(app, number, method);
}

}  // namespace

/* 0x435df0: joystick `joystick`'s force-feedback gain set to `percent`
 * (DIPROP_FFGAIN in hundredths: 100 most, 0 for less than none), where it
 * has force feedback, the effects unloaded around it and downloaded again;
 * every joystick's for all of them (0x10) or every device (0x13). */
void gain(App* app, u32 joystick, u32 percent)
{
    if (joystick == kAllJoysticks || joystick == kEveryDevice)
    {
        for (u32 each = 0; each < 0x10; ++each)
            gain(app, each, percent);
        return;
    }
    if (!isJoystick(joystick) || joystickDevice(app, joystick) == 0 || !forceFeedback(app, joystick))
        return;
    const di::PropertyDword record =
        deviceRecord(s32(percent) > 100 ? 10000 : s32(percent) >= 0 ? percent * 100 : 0);
    for (u32 effect = 0; s32(effect) < s32(at(app, kEffectCount)); ++effect)
        effectKeeping(app, effect, di::effect::unload);
    di::device::setProperty(app, joystickDevice(app, joystick), 7, &record);
    for (u32 effect = 0; s32(effect) < s32(at(app, kEffectCount)); ++effect)
        effectKeeping(app, effect, di::effect::download);
}

/* 0x435f10: an effect made on joystick `joystick` from the description
 * `description` (words) -- its type at byte 0, its type's parameters (0x30 bytes) at 4,
 * its duration in ms (0xffffff for ever) at 0x34, gain at 0x38, axes (0 x,
 * 1 y, else both) at 0x3c, trigger button (-1 none) at 0x40, repeat at
 * 0x44, direction in degrees at 0x48 -- into the next effect's record, a
 * DIEFFECT, created (CreateEffect) and unloaded straight away.  Its number,
 * or -1: no room for it, no force feedback, a type past 12, or DirectInput
 * would not.  As the code leaves it at the call, edx the description. */
u32 makeEffect(App* app, u32 joystick, const u32* description)
{
    constexpr u32 kNone = 0xffffffff, kForever = 0xffffff, kNoButton = 0xffffffff;
    if (s32(at(app, kEffectCount)) >= s32(kEffectsMade) || !isJoystick(joystick)
        || joystickDevice(app, joystick) == 0 || !forceFeedback(app, joystick))
        return kNone;
    const u32 number = at(app, kEffectCount), record = number * kEffectBytes;
    const u32 duration = description[13];
    put(app, record + kEffectDuration, duration == kForever ? 0xffffffff : duration * 1000);  // in microseconds
    put(app, record + kEffectGain, description[14]);
    const u32 button = description[16];
    put(app, record + kEffectTrigger, button == kNoButton ? button : button + 0x30);  // its offset in DIJOYSTATE
    put(app, record + kEffectRepeat, description[17]);
    put(app, record + kEffectDirection, description[18] * 100);
    // Its axes: x, y, or both.
    const u32 axes = description[15];
    if (axes == 0)
    {
        put(app, record + kEffectAxisList, kEffectAxes);
        put(app, kEffectAxes, 0);
        put(app, record + kEffectAxisCount, 1);
    }
    else if (axes == 1)
    {
        put(app, record + kEffectAxisCount, 1);
        put(app, record + kEffectAxisList, kEffectAxes);
        put(app, kEffectAxes, 4);
    }
    else
    {
        put(app, record + kEffectAxisList, kEffectAxes);
        put(app, record + kEffectAxisCount, 2);
        put(app, kEffectAxes, 0);
        put(app, kEffectAxes + 4, 4);
    }
    // Its type's parameters, to the record.
    for (u32 i = 0; i < 0x30; i += 4)
        put(app, kEffectRecords + 0x34 + record + i, description[1 + i / 4]);
    // The rest of the DIEFFECT.
    const u32 effect = kEffectRecords + record;
    put(app, effect, 0x34);                        // its size
    put(app, record + kEffectFlags, 0x22);         // DIEFF_OBJECTOFFSETS | DIEFF_POLAR
    put(app, record + kEffectPeriod, 0x7d0);
    put(app, record + kEffectDirection2, 0);
    put(app, record + kEffectEnvelope, 0);
    put(app, record + kEffectPlaying, 0);
    put(app, record + kEffectParameters, effect + 0x34);
    put(app, record + kEffectDirections, effect + 0x78);
    put(app, record + kEffectParameters, effect + 0x34);
    const u32 type = description[0];
    put(app, record + kEffectType, type);
    if (type > 0xc)
        return kNone;
    // The parameters' size by the type.
    put(app, record + kEffectParameterBytes, kParameterSizes[type]);
    // CreateEffect(the joystick, its type's GUID, the record, &the effect, none)
    const u32 device = joystickDevice(app, joystick);
    const u32 created = di::device::createEffect(app, device, pointer<nfs::Guid>(app, kEffectGuids[type]),
                                                 pointer<nfs::forcefeedback::Parameters>(app, effect),
                                                 pointer<u32>(app, kEffects + number * 4), 0);
    if (created != 0)
        return kNone;
    effectKeeping(app, number, di::effect::unload);
    put(app, kEffectCount, number + 1);
    return number;
}

/* 0x4361e0: effect `effect` (0 or more) started, once (Start(1, 0)): it
 * plays where DirectInput says so.  What the code leaves in eax; never
 * nothing, nothing in it stops the game. */
u32 startOnce(App* app, u32 word)
{
    const u32 effect = u32(s32(i16(word)));
    if (s32(effect) < 0)
        return word;
    const u32 result = di::effect::start(app, effectObject(app, effect), 1, 0);
    put(app, kEffectPlaying + effect * kEffectBytes, result == 0 ? 1 : 0);
    return effect * kEffectBytes;
}

/* 0x436230: effect `effect` (0 or more) stopped; it plays no more.  What the
 * code leaves in eax; never nothing, nothing in it stops the game. */
u32 stopOne(App* app, u32 word)
{
    const u32 effect = u32(s32(i16(word)));
    if (s32(effect) < 0)
        return word;
    di::effect::stop(app, effectObject(app, effect));
    put(app, kEffectPlaying + effect * kEffectBytes, 0);
    return effect * 17;
}

/* What startOnce leaves of effect `effect` (0 or more): whether its record
 * says it plays. */
bool effectStarted(App* app, u32 effect)
{
    return at(app, kEffectPlaying + effect * kEffectBytes) != 0;
}

namespace
{

/* 0x436270: joystick `joystick`'s effects all stopped (DISFFC_STOPALL), where
 * it has force feedback, and none of the 30 plays; each joystick there is
 * for all of them (0x10) or every device (0x13). */
void stopAllEffects(App* app, u32 joystick)
{
    if (joystick == kAllJoysticks || joystick == kEveryDevice)
    {
        for (u32 each = 0; s32(each) < s32(at(app, kJoystickCount)); ++each)
            stopAllEffects(app, each);
        return;
    }
    if (!isJoystick(joystick))
        return;
    const u32 device = joystickDevice(app, joystick);
    if (device == 0 || !forceFeedback(app, joystick))
        return;
    di::device::sendForceFeedbackCommand(app, device, kStopAll);
    for (u32 effect = 0; effect < kEffectsMade; ++effect)
        put(app, kEffectPlaying + effect * kEffectBytes, 0);
}

/* eax as stopEffects' code leaves it for `joystick` (the last joystick's for
 * all of them): the last effect's number times 17 where it stopped them, the
 * joystick's times 17 where it is there, else its number. */
u32 stopEffectsLeft(App* app, u32 joystick)
{
    if (joystick == kAllJoysticks || joystick == kEveryDevice)
    {
        const u32 count = at(app, kJoystickCount);
        return s32(count) > 0 ? stopEffectsLeft(app, count - 1) : joystick;
    }
    if (!isJoystick(joystick) || joystickDevice(app, joystick) == 0)
        return joystick;
    return forceFeedback(app, joystick) ? (kEffectsMade - 1) * 17 : joystick * 17;
}

/* 0x4362f0, 0x436310: method `method` (di::effect's Download, Unload) of
 * effect `effect`'s (0 or more): its HRESULT. */
u32 effectMethod(App* app, u32 effect, u32 (*method)(App*, u32))
{
    return method(app, effectObject(app, effect));
}

}  // namespace

/* 0x436310's core: effect `effect` (0 or more) unloaded from its joystick
 * (effectMethod of Unload): its HRESULT; never nothing, nothing in it stops
 * the game. */
u32 unloadOne(App* app, u32 word)
{
    const u32 effect = u32(s32(i16(word)));
    if (s32(effect) < 0)
        return word;
    return effectMethod(app, effect, di::effect::unload);
}

namespace
{

// DIEP_: what SetParameters is told changed.
constexpr u32 kNewDuration = 1, kNewGain = 4, kNewTrigger = 8, kNewDirection = 0x40, kNewEnvelope = 0x80;
constexpr u32 kNewParameters = 0x100;
constexpr u32 kEffectParameterValues = 0x5f2924;  // the type's parameters, where kEffectParameters points
constexpr u32 kMostDegrees = 360, kLongest = 1500, kForEver = 0xffffff;  // ms
constexpr u32 kInfinite = 0xffffffff, kNominalMax = 10000;              // INFINITE, DI_FFNOMINALMAX
constexpr u32 kNoTrigger = 0xffffffff, kButtonOffset = 0x30;          // DIEB_NOTRIGGER, DIJOFS_BUTTON0
constexpr s32 kTriggerButtons = 0x20;
// changeEffect's `how`: started where it does not play; the same only where
// something changed; downloaded where nothing changed.
constexpr u32 kPlay = 1, kPlayChanged = 2, kDownloadSame = 3;

/* repe cmpsb: whether `bytes` at `a` in the game's memory are those at `b`. */
bool sameBytes(App* app, u32 a, const u8* b, u32 bytes)
{
    for (u32 i = 0; i < bytes; ++i)
        if (byte(app, a + i) != b[i])
            return false;
    return true;
}

/* rep movsd, then rep movsb of what is left: `bytes` from `from` to `to` in
 * the game's memory. */
void copyBytes(App* app, u32 to, const u8* from, u32 bytes)
{
    for (u32 n = bytes >> 2; n != 0; --n, from += 4, to += 4)
    {
        u32 word;
        std::memcpy(&word, from, sizeof word);
        put(app, to, word);
    }
    for (u32 n = bytes & 3; n != 0; --n, ++from, ++to)
        putByte(app, to, *from);
}

}  // namespace

/* 0x436330: effect `effect` (0 or more) changed where it is asked to (not
 * null), each word asked for made DirectInput's in place as it goes:
 * *direction its direction in degrees (0 to 360) into hundredths, *duration
 * its duration in ms (1500 most, 0xffffff for ever) into microseconds, *gain
 * its gain in percent, its type's parameters at `parameters`, *trigger its
 * trigger button (-1 none), its envelope's 4 words at `envelope`.  What
 * changed set (SetParameters), and with `how` 1 or 2 it is started where it
 * does not play; where nothing changed, with 1 started so, with 3
 * downloaded.  Whether anything changed; never nothing, nothing in it stops
 * the game. */
bool changeEffect(App* app, u32 effect, u32 how, u32* direction, u32* duration,
                                 const u32* gain, const void* parameters, const u32* trigger, const u32* envelope)
{
    const u32 record = effect * kEffectBytes;
    u32 changed = 0;
    if (direction)
    {
        const u32 degrees = *direction;
        if (s32(degrees) > s32(kMostDegrees))
            *direction = kMostDegrees;
        else if (s32(degrees) < 0)
            *direction = 0;
        *direction = *direction * 100;
        if (at(app, kEffectDirection + record) != *direction)
        {
            changed |= kNewDirection;
            put(app, kEffectDirection + record, *direction);
        }
    }
    if (duration)
    {
        const u32 ms = *duration;
        if (ms == kForEver)
            *duration = kInfinite;
        else
        {
            if (ms > kLongest)
                *duration = kLongest;
            *duration = *duration * 1000;
        }
        if (*duration != at(app, kEffectDuration + record))
        {
            changed |= kNewDuration;
            put(app, kEffectDuration + record, *duration);
        }
    }
    if (gain)
    {
        const u32 percent = *gain * 100;
        const u32 most = percent > kNominalMax ? kNominalMax : percent;
        if (most != at(app, kEffectGain + record))
        {
            changed |= kNewGain;
            put(app, kEffectGain + record, most);
        }
    }
    const u8* bytes = static_cast<const u8*>(parameters);
    if (bytes && !sameBytes(app, kEffectParameterValues + record, bytes, at(app, kEffectParameterBytes + record)))
    {
        changed |= kNewParameters;
        copyBytes(app, kEffectParameterValues + record, bytes, at(app, kEffectParameterBytes + record));
    }
    if (trigger)
    {
        const u32 button = *trigger;
        if (s32(button) < kTriggerButtons)
        {
            changed |= kNewTrigger;
            put(app, kEffectTrigger + record, button == kNoTrigger ? button : button + kButtonOffset);
        }
    }
    if (envelope)
    {
        const u32 held = kEffectEnvelopeValues + record;
        const bool same = envelope[0] == at(app, held) && envelope[1] == at(app, held + 4)
                          && at(app, held + 8) == envelope[2] && envelope[3] == at(app, held + 0xc);
        if (!same)
        {
            changed |= kNewEnvelope;
            for (u32 i = 0; i < 4; ++i)
                put(app, held + 4 * i, envelope[i]);
        }
    }
    // effectPlaying, then startEffect where it does not play.
    auto startIfStill = [&] {
        if (effectPlays(app, effect) == 0)
            startOnce(app, effect);
    };
    if (changed == 0)
    {
        if (how == kPlay)
            startIfStill();
        if (how == kDownloadSame)
            effectMethod(app, effect, di::effect::download);
        return false;
    }
    // SetParameters(the effect, its record, what changed)
    di::effect::setParameters(app, effectObject(app, effect),
                              pointer<nfs::forcefeedback::Parameters>(app, kEffectRecords + record), changed);
    if (how == kPlay || how == kPlayChanged)
        startIfStill();
    return true;
}

namespace
{

/* The game's window (AcquireWindow). */
u32 gameWindow(App* app)
{
    const u32 window = ea::acquireWindow(app);
    return window;
}

/* 0x436610: device `device`'s cooperative level `flags` with the game's
 * window (SetCooperativeLevel, the window asked again for it); each
 * joystick's for all of them (0x10).  1, or 0 where DirectInput would not or
 * there is no window; 1 for a device that is not there.  As the code leaves
 * it at the call, edx a joystick's device, else `flags`. */
u32 cooperate(App* app, u32 device, u32 flags)
{
    const u32 window = gameWindow(app);
    if (window == 0)
        return 0;
    auto level = [&](u32 slot) -> u32 {
        const u32 again = gameWindow(app);
        return di::device::setCooperativeLevel(app, at(app, slot), again, flags) != 0 ? 0 : 1;
    };
    if (s32(device) < 0x10)
    {
        const u32 slot = kJoysticks + device * 4;
        if (at(app, slot) != 0)
            return level(slot);
    }
    else if (device == kAllJoysticks)
    {
        for (u32 each = 0; each < 0x10; ++each)
            cooperate(app, each, flags);
    }
    else if (device == kTheMouse)
        return level(kMouse);
    else if (device == kTheKeyboard)
        return level(kKeyboard);
    return 1;
}

}  // namespace

namespace
{

/* 0x4368c0: whether Acquire's HRESULT says the device is acquired: DI_OK, or
 * S_FALSE (it was). */
bool acquiredBy(u32 result)
{
    return result == 0 || result == 1;
}

/* 0x4366e0: device `device` acquired (Acquire), where DirectInput is started
 * and the device is there: whether it is (acquiredBy); for all the joysticks
 * (0x10) how many are, for every device (0x13) the mouse's, the keyboard's
 * and that added up; 0 past 0x13. */
u32 acquire(App* app, u32 device)
{
    if (at(app, kDirectInput) == 0)
        return 0;
    if (device == kEveryDevice)
    {
        const u32 mouse = acquire(app, kTheMouse);
        const u32 keyboard = acquire(app, kTheKeyboard);
        const u32 joysticks = acquire(app, kAllJoysticks);
        return joysticks + (mouse + keyboard);
    }
    auto one = [&](u32 object) -> u32 {
        if (object == 0)
            return 0;
        return acquiredBy(di::device::acquire(app, object)) ? 1 : 0;
    };
    if (device == kTheMouse)
        return one(at(app, kMouse));
    if (device == kTheKeyboard)
        return one(at(app, kKeyboard));
    if (device == kAllJoysticks)
    {
        u32 acquired = 0;
        for (u32 joystick = 0; joystick < 0x10; ++joystick)
        {
            if (joystickDevice(app, joystick) == 0)
                continue;
            if (one(joystickDevice(app, joystick)) != 0)
                ++acquired;
        }
        return acquired;
    }
    if (s32(device) > 0x13)
        return 0;
    return one(joystickDevice(app, device));
}

/* 0x436800: device `device` let go (Unacquire), where it is there; each
 * joystick for all of them (0x10), the mouse, the keyboard and the joysticks
 * for every device (0x13). */
void letGo(App* app, u32 device)
{
    if (device == kEveryDevice)
    {
        for (const u32 each : {kTheMouse, kTheKeyboard, kAllJoysticks})
            letGo(app, each);
        return;
    }
    if (device == kAllJoysticks)
    {
        for (u32 each = 0; each < 0x10; ++each)
            letGo(app, each);
        return;
    }
    const u32 object = device == kTheMouse      ? at(app, kMouse)
                         : device == kTheKeyboard ? at(app, kKeyboard)
                         : isJoystick(device)     ? joystickDevice(app, device)
                                                  : 0;
    if (object != 0)
        di::device::unacquire(app, object);
}

}  // namespace

namespace
{

/* 0x4368f0: whether effect `effect` plays: not for none (below 0), nor for
 * one whose type is 0 (a constant force); else its record's flag. */
u32 effectPlays(App* app, u32 effect)
{
    if (s32(effect) < 0)
        return 0;
    const u32 record = effect * kEffectBytes;
    return at(app, record + kEffectType) == 0 ? 0 : at(app, record + kEffectPlaying);
}

}  // namespace

/* 0x436930: the window's WM_SETCURSOR handler while the mouse is open: no system cursor, which the
 * port has none of anyway (the game's own pointer is all there is); 1. */
u32 setCursorHandled(App*, u32, u32, u32, u32, u32, u32)
{
    return 1;
}

namespace
{

/* 0x436980: EnumDevices' callback for each joystick attached, `instance` its
 * DIDEVICEINSTANCE in the game's memory, `input` the DirectInput it was
 * handed: the next record named after its product (strncpy, 0x32
 * characters, ended), its kind from its subtype (a wheel 2, a gamepad 4,
 * else 1); the device made, its format a joystick's, its
 * IDirectInputDevice2 kept, exclusive in the background -- one more
 * joystick.  1 to go on, 0 to stop when the cooperative level fails. */
u32 joystickAttached(App* app, u32 instance, u32 input)
{
    u32 made = 0;  // the device made
    const u32 count = at(app, kJoystickCount), record = count * kJoystickBytes;
    putByte(app, kJoystickName + record, 0);
    // tszProductName
    crt::strncpy(app, kJoystickName + record, instance + 0x12c, 0x32);
    putByte(app, kJoystickNameEnd + record, 0);
    const u8 subtype = byte(app, instance + 0x25);  // dwDevType's
    put(app, kJoystickRecords + record, subtype == 4 ? 4 : subtype == 6 ? 2 : 1);  // a gamepad, a wheel, a stick
    // CreateDevice(DirectInput, its guidInstance, &the device, none)
    if (di::createDevice(app, input, pointer<nfs::Guid>(app, instance + 4), &made, 0) != 0)
        return 1;
    // SetDataFormat(the device, a joystick's).
    if (di::device::setDataFormat(app, made, kJoystickFormat) != 0)
    {
        di::device::release(app, made);
        return 1;
    }
    // QueryInterface(the device, IID_IDirectInputDevice2A, &the joystick's)
    if (di::device::queryInterface(app, made, pointer<nfs::Guid>(app, kDevice2Interface),
                                   pointer<u32>(app, kJoysticks + count * 4))
        != 0)
    {
        di::device::release(app, made);
        return 1;
    }
    if (cooperate(app, count, 9) == 0)  // DISCL_EXCLUSIVE | DISCL_BACKGROUND
        return 0;
    di::device::release(app, made);
    put(app, kJoystickCount, at(app, kJoystickCount) + 1);
    return 1;
}

}  // namespace

namespace
{

/* 0x436b10: joystick `joystick`'s dead zone (`which` 0) or saturation of
 * axis `axis` -- 8 the whole device -- asked for (`read`) or set to
 * `percent` (0 to 100), a DIPROPDWORD in hundredths (DIPROP_DEADZONE,
 * DIPROP_SATURATION).  In percent, or -1 for no such joystick or axis, or
 * where DirectInput would not (the remainder then none); never nothing,
 * nothing in it stops the game. */
Zone axisZone(App* app, u32 joystick, u32 axis, bool read, u32 which, u32 percent)
{
    if (!isJoystick(joystick) || s32(axis) > 8 || joystickDevice(app, joystick) == 0)
        return Zone{0xffffffff, std::nullopt};
    // (For all the joysticks the code would ask each: never, the number is a joystick's here.)
    // Its value: what GetProperty answers (it writes it wherever it answers 0 or more), or what is set.
    di::PropertyDword record = deviceRecord(0);
    if (axis != 8)
    {
        record.dwObj = axis * 4;
        record.dwHow = 1;  // DIPH_BYOFFSET
    }
    const u32 property = which == 0 ? 5 : 6;
    const u32 device = joystickDevice(app, joystick);
    u32 result;
    if (read)
        result = di::device::getProperty(app, device, property, &record);
    else
    {
        const s32 clamped = s32(percent) < 0 ? 0 : s32(percent) > 100 ? 100 : s32(percent);
        record.dwData = u32(clamped) * 100;
        result = di::device::setProperty(app, device, property, &record);
    }
    if (s32(result) < 0)
        return Zone{0xffffffff, std::nullopt};
    const s32 hundredths = s32(record.dwData);
    return Zone{u32(hundredths / 100), u32(hundredths % 100)};
}

}  // namespace

}  // namespace controls
}  // namespace nfs3hp
