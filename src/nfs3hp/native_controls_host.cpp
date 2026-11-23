#include "native_controls_host.h"
#include <lib/forcefeedback.h>
#include <lib/gamepad.h>
#include <lib/memmap.h>
#include <lib/window.h>
#include <SDL3/SDL.h>
#include <cstring>
#include <memory>
#include <vector>

/* The game's DirectInput calls answered by the port (native_controls_host.h):
 * what the port's DirectInput did, without DirectInput -- no COM objects, no
 * tables of methods in the game's memory.  An object the game is handed is a
 * handle: an address of the port's in the game's memory that the game keeps
 * where it kept the object, and reads its table of methods from (0, never
 * called through: the game's side of DirectInput is native and calls here).
 * Behind the handles: the pads, the mouse and the keyboard of lib/gamepad.h,
 * and the force feedback of lib/forcefeedback.h. */
namespace nfs3hp
{
namespace controls
{
namespace di
{

namespace
{

using nfs::Guid;
using nfs::s32;
using nfs::u32;

constexpr u32 kOk = 0, kFalse = 1;
constexpr u32 kNoInterface = 0x80004002, kInvalidParameter = 0x80070057;
constexpr u32 kObjectNotFound = 0x80070002, kNoAggregation = 0x80040110;

const Guid kSysKeyboard = { 0x6F1D2B61, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
const Guid kSysMouse = { 0x6F1D2B60, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
const Guid kDevice2 = { 0x5944E682, 0xC92E, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
const Guid kJoystick = { 0x4251809a, 0x67be, 0, { 'N', 'F', 'S', ' ', 'P', 'A', 'D', 0 } };
const Guid kForceDriver = { 0x4251809a, 0x67bf, 0xffff, { 'N', 'F', 'S', ' ', 'P', 'A', 'D', 0 } };

// DIDEVICEINSTANCE as the game's memory holds it, its names 260 bytes.
constexpr u32 kNameSize = 260;

struct DeviceInstance
{
    u32 dwSize;
    Guid guidInstance;
    Guid guidProduct;
    u32 dwDevType;
    char tszInstanceName[kNameSize];
    char tszProductName[kNameSize];
    Guid guidFFDriver;
    nfs::u16 wUsagePage;
    nfs::u16 wUsage;
};

static_assert(sizeof(Capabilities) == 0x2c && sizeof(ObjectInstance) == 0x13c && sizeof(PropertyDword) == 0x14,
              "DirectInput's structures as the game hands them");

constexpr u32 kAttached = 0x1, kPolledDataFormat = 0x8, kForceFeedback = 0x100;

// MAKEDIPROP's: the property is the GUID pointer itself.
constexpr u32 kDeadZone = 5, kSaturation = 6, kForceGain = 7;
constexpr u32 kHowDevice = 0, kHowByOffset = 1;

struct JoystickState
{
    s32 lX;
    s32 lY;
    s32 lZ;
    s32 lRx;
    s32 lRy;
    s32 lRz;
    s32 rglSlider[2];
    u32 rgdwPOV[4];
    nfs::u8 rgbButtons[32];
};

struct MouseState
{
    s32 lX;
    s32 lY;
    s32 lZ;
    nfs::u8 rgbButtons[4];
};

/* The kinds of object a handle stands for. */
enum class Kind
{
    DirectInput,
    Device,
    Effect,
};

/* What a handle stands for. */
struct Record
{
    bool used = false;
    Kind kind = Kind::DirectInput;
    unsigned references = 0;
    nfs::Input* input = nullptr;
    nfs::forcefeedback::Effect* effect = nullptr;
};

constexpr u32 kHandles = 256;
nfs::MemMap* s_handles = nullptr;
std::vector<Record> s_records(kHandles);
/* The devices made, until the game ends (shutdown). */
std::vector<std::unique_ptr<nfs::Input>> s_devices;

u32 handleOf(u32 index)
{
    return s_handles->getBlockStart() + 4 * index;
}

/* A new handle of `kind`; 0 when there is no room. */
u32 newHandle(nfs::App* app, Kind kind)
{
    if (!s_handles)
        s_handles = new nfs::MemMap(4 * kHandles);
    for (u32 index = 0; index < kHandles; ++index)
    {
        Record& record = s_records[index];
        if (record.used)
            continue;
        record = Record{};
        record.used = true;
        record.kind = kind;
        record.references = 1;
        app->getMemory<u32>(handleOf(index)) = 0;  // no table of methods
        return handleOf(index);
    }
    return 0;
}

/* The record a handle the game hands back stands for, of `kind`; none for
 * anything else. */
Record* recordOf(u32 handle, Kind kind)
{
    if (!s_handles || handle < s_handles->getBlockStart() || (handle - s_handles->getBlockStart()) % 4 != 0)
        return nullptr;
    const u32 index = (handle - s_handles->getBlockStart()) / 4;
    if (index >= kHandles || !s_records[index].used || s_records[index].kind != kind)
        return nullptr;
    return &s_records[index];
}

/* The effect behind an effect's handle; none for anything else. */
nfs::forcefeedback::Effect* effectOf(u32 handle)
{
    Record* record = recordOf(handle, Kind::Effect);
    return record ? record->effect : nullptr;
}

/* The axes a dead zone or saturation header names, as a range of
 * Gamepad::kDirectInputAxes: one axis by its DIJOYSTATE offset -- the only way
 * the game names one (its table at 0x434ed4 lists the offsets 0 to 28) -- or
 * all of them for the device.  False for anything else. */
bool propertyAxes(const PropertyDword* header, u32& first, u32& last)
{
    if (header->dwHow == kHowDevice && header->dwObj == 0)
    {
        first = 0;
        last = nfs::Gamepad::kDirectInputAxes - 1;
        return true;
    }
    if (header->dwHow == kHowByOffset && header->dwObj % 4 == 0
        && header->dwObj / 4 < nfs::Gamepad::kDirectInputAxes)
    {
        first = last = header->dwObj / 4;
        return true;
    }
    return false;
}

void releaseRecord(Record& record)
{
    if (record.references == 0 || --record.references != 0)
        return;
    if (record.effect)
        nfs::forcefeedback::destroy(record.effect);
    record = Record{};
}

}  // namespace

void shutdown()
{
    // The effects first: they play on the pads.
    nfs::forcefeedback::shutdown();
    s_devices.clear();
}

/* ---- DirectInput: made, a device made, the joysticks told of. ---- */

u32 create(nfs::App* app, u32* out)
{
    if (!out)
        return kInvalidParameter;
    *out = newHandle(app, Kind::DirectInput);
    return *out != 0 ? kOk : kInvalidParameter;
}

u32 release(nfs::App*, u32 input)
{
    if (Record* record = recordOf(input, Kind::DirectInput))
        releaseRecord(*record);
    return 0;
}

u32 createDevice(nfs::App* app, u32 input, const Guid* guid, u32* out, u32)
{
    if (!recordOf(input, Kind::DirectInput))
        return kInvalidParameter;
    if (!guid || !out)
        return kInvalidParameter;
    /* A device lives until the game ends, whatever the game does with its references (the pads and
     * the mouse are polled by the port); made held, then handed out. */
    std::unique_ptr<nfs::Input> made;
    if (*guid == kSysKeyboard)
        made.reset(new nfs::Keyboard);
    else if (*guid == kSysMouse)
        made.reset(new nfs::Mouse);
    else
        made.reset(new nfs::Gamepad(guid->data3));
    nfs::Input* const device = made.get();
    s_devices.push_back(std::move(made));
    const u32 handle = newHandle(app, Kind::Device);
    if (handle != 0)
        recordOf(handle, Kind::Device)->input = device;
    *out = handle;
    return kOk;
}

/* The joysticks, each to the game's callback (the instance, the game's
 * word), while it says go on: the slots, "NFS Gamepad 1" and 2 -- numbered,
 * because the game shows this list to the player (the Dead Zone screen's
 * selector), slot 1 player one -- the touch overlay and the first pad
 * together -- and slot 2 the second pad.  The instance is in the game's
 * memory, where the callback reads it. */
u32 enumDevices(nfs::App* app, u32 input, u32 type, EnumCallback callback,
                               u32 word, u32)
{
    if (!recordOf(input, Kind::DirectInput))
        return kInvalidParameter;
    if (type != 4)
        return kOk;
    nfs::MemMap memory(1024);
    DeviceInstance* device = &app->getMemory<DeviceInstance>(memory.getBlockStart());
    device->dwSize = sizeof(DeviceInstance);
    for (nfs::u16 index = 0; index < nfs::Gamepad::getCount(); ++index)
    {
        device->dwDevType = type;
        device->guidInstance = kJoystick;
        device->guidInstance.data3 = index;
        device->guidProduct = kJoystick;
        device->guidProduct.data3 = 0x1f1f;
        SDL_snprintf(device->tszInstanceName, sizeof(device->tszInstanceName), "NFS Gamepad %u", unsigned(index) + 1);
        SDL_snprintf(device->tszProductName, sizeof(device->tszProductName), "NFS Gamepad %u", unsigned(index) + 1);
        device->guidFFDriver = kForceDriver;
        device->wUsagePage = 0;
        device->wUsage = 0;
        if (callback(app, memory.getBlockStart(), word) == 0)
            break;
    }
    return kOk;
}

/* ---- A device. ---- */

namespace device
{

u32 queryInterface(nfs::App*, u32 device, const Guid* iid, u32* out)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record || !out)
        return kInvalidParameter;
    // IDirectInputDevice2: the same device.
    if (iid && *iid == kDevice2)
    {
        *out = device;
        ++record->references;
        return kOk;
    }
    *out = 0;
    return kNoInterface;
}

u32 release(nfs::App*, u32 device)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record)
        return kInvalidParameter;
    releaseRecord(*record);
    return 0;
}

u32 capabilities(nfs::App*, u32 device, Capabilities* caps)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record || !caps)
        return kInvalidParameter;
    std::memset(caps, 0, sizeof(Capabilities));
    caps->dwSize = sizeof(Capabilities);
    caps->dwFlags = kAttached | kPolledDataFormat;
    nfs::Gamepad* pad = dynamic_cast<nfs::Gamepad*>(record->input);
    if (pad && pad->hasForceFeedback())
        caps->dwFlags |= kForceFeedback;
    caps->dwDevType = 4;
    caps->dwButtons = record->input->getButtonCount();
    caps->dwAxes = record->input->getAxesCount();
    return kOk;
}

/* A joystick's axis's dead zone or saturation, to the DIPROPDWORD's value:
 * the game reads each as it opens a joystick (0x435ae0), to start its Dead
 * Zone screen from. */
u32 getProperty(nfs::App*, u32 device, u32 property, PropertyDword* header)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record)
        return kInvalidParameter;
    if (property != kDeadZone && property != kSaturation)
        return kFalse;
    const nfs::Gamepad* pad = dynamic_cast<nfs::Gamepad*>(record->input);
    u32 first, last;
    if (!header || header->dwSize < 20)
        return kInvalidParameter;
    if (!pad || !propertyAxes(header, first, last))
        return kObjectNotFound;
    const nfs::Gamepad::AxisResponse response = pad->axisResponse(first);
    header->dwData = property == kDeadZone ? response.deadZone : response.saturation;
    return kOk;
}

/* A dead zone or saturation for one axis or the whole device -- the Dead Zone
 * screen (0x442dd0) and the saved settings at startup (0x472b60), applied
 * by the pad's own read (Gamepad::getState) as the driver did on Windows --
 * or the force feedback's strength, Stick Volume in the Force Feedback menu
 * (0x435df0).  Each a DIPROPDWORD, 0 to 10000. */
u32 setProperty(nfs::App*, u32 device, u32 property, const PropertyDword* header)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record)
        return kInvalidParameter;
    if (nfs::App::traceApi())
        SDL_Log("[API] SetProperty prop=%u", unsigned(property));
    if (property != kDeadZone && property != kSaturation && property != kForceGain)
        return kOk;
    if (!header || header->dwSize < 20)
        return kInvalidParameter;
    const u32 value = header->dwData;
    if (value > 10000)
        return kInvalidParameter;
    nfs::Gamepad* pad = dynamic_cast<nfs::Gamepad*>(record->input);
    if (property == kForceGain)
    {
        nfs::forcefeedback::gain(pad, value);
        return kOk;
    }
    // The mouse and keyboard have no joystick axes to shape.
    if (!pad)
        return kOk;
    u32 first, last;
    if (!propertyAxes(header, first, last))
        return kObjectNotFound;
    for (u32 axis = first; axis <= last; ++axis)
    {
        nfs::Gamepad::AxisResponse response = pad->axisResponse(axis);
        (property == kDeadZone ? response.deadZone : response.saturation) = value;
        pad->setAxisResponse(axis, response);
    }
    if (nfs::App::traceApi())
        SDL_Log("[API] SetProperty %s axes %u-%u = %u", property == kDeadZone ? "deadzone" : "saturation",
                unsigned(first), unsigned(last), unsigned(value));
    return kOk;
}

u32 acquire(nfs::App*, u32 device)
{
    return recordOf(device, Kind::Device) ? kOk : kInvalidParameter;
}

/* Let go of: a pad's effects stop. */
u32 unacquire(nfs::App*, u32 device)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record)
        return kInvalidParameter;
    nfs::forcefeedback::command(dynamic_cast<nfs::Gamepad*>(record->input), 2);
    return kOk;
}

/* The device's state now: a pad's two axes -- X steers, Y is both pedals --
 * the axes it does not have centred, every hat centred and no buttons (a
 * pad's buttons reach the game as keys, sdl-backend/gamepad.cpp); the mouse's
 * movement since the last read and its buttons; nothing for the keyboard. */
u32 deviceState(nfs::App* app, u32 device, u32 size, void* data)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record || !data)
        return kInvalidParameter;
    app->unlockContext();
    nfs::Gamepad* pad = dynamic_cast<nfs::Gamepad*>(record->input);
    nfs::Mouse* mouse = pad ? nullptr : dynamic_cast<nfs::Mouse*>(record->input);
    std::memset(data, 0, size);
    if (pad && size >= sizeof(JoystickState))
    {
        JoystickState* state = static_cast<JoystickState*>(data);
        const nfs::GamepadState now = pad->getState();
        state->lX = 0x7fff + now.axes[nfs::Gamepad::kAxisSteer];
        state->lY = 0x7fff + now.axes[nfs::Gamepad::kAxisPedals];
        state->lZ = state->lRx = state->lRy = state->lRz = 0x7fff;
        for (int pov = 0; pov < 4; ++pov)
            state->rgdwPOV[pov] = u32(-1);
    }
    else if (mouse && size >= sizeof(MouseState))
    {
        MouseState* state = static_cast<MouseState*>(data);
        const nfs::Mouse::MouseState now = nfs::Mouse::getState();
        state->lX = now.dx;
        state->lY = now.dy;
        state->lZ = now.dz;
        for (int button = 0; button < 4; ++button)
            state->rgbButtons[button] = (now.buttons & (u32(1) << button)) ? 0x80 : 0x00;
    }
    app->lockContext();
    return kOk;
}

/* The mouse's buffered events, oldest first, at most as many as the game has
 * room for: the 16-byte DIDEVICEOBJECTDATA of DirectX 3 the game passes (its
 * offset, its value; the time and sequence left 0, never read); how many to
 * the count.  No buffer: nothing taken. */
u32 deviceData(nfs::App*, u32 device, u32 stride, void* elements, u32* count, u32)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record || !count)
        return kInvalidParameter;
    if (!dynamic_cast<nfs::Mouse*>(record->input))
    {
        *count = 0;
        return kOk;
    }
    if (!elements || stride < 3 * sizeof(u32))
        return kOk;
    constexpr u32 kMost = 32;
    nfs::Mouse::BufferedEvent events[kMost];
    const u32 taken = nfs::Mouse::drainBuffer(events, *count < kMost ? *count : kMost);
    for (u32 i = 0; i < taken; ++i)
    {
        nfs::u8* element = static_cast<nfs::u8*>(elements) + i * stride;
        std::memset(element, 0, stride);
        const u32 fields[2] = {events[i].offset, u32(events[i].value)};
        std::memcpy(element, fields, sizeof fields);
    }
    *count = taken;
    return kOk;
}

/* The game's formats are the standard ones. */
u32 setDataFormat(nfs::App*, u32 device, u32)
{
    return recordOf(device, Kind::Device) ? kOk : kInvalidParameter;
}

u32 setEventNotification(nfs::App*, u32 device, u32)
{
    return recordOf(device, Kind::Device) ? kOk : kInvalidParameter;
}

u32 setCooperativeLevel(nfs::App*, u32 device, u32, u32)
{
    return recordOf(device, Kind::Device) ? kOk : kInvalidParameter;
}

u32 objectInfo(nfs::App*, u32 device, ObjectInstance* object, u32, u32)
{
    if (!recordOf(device, Kind::Device) || !object)
        return kInvalidParameter;
    std::memset(object, 0, sizeof(ObjectInstance));
    object->dwSize = sizeof(ObjectInstance);
    return kOk;
}

u32 createEffect(nfs::App* app, u32 device, const Guid* guid, const nfs::forcefeedback::Parameters* parameters,
                 u32* out, u32 outer)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record)
        return kInvalidParameter;
    if (outer != 0)
        return kNoAggregation;
    if (!out)
        return nfs::forcefeedback::kInvalid;
    *out = 0;
    if (!guid)
        return nfs::forcefeedback::kUnsupported;
    nfs::forcefeedback::Effect* effect;
    const u32 result = nfs::forcefeedback::create(app, dynamic_cast<nfs::Gamepad*>(record->input), *guid,
                                                        parameters, &effect);
    if (result != kOk)
        return result;
    const u32 handle = newHandle(app, Kind::Effect);
    if (handle == 0)
    {
        nfs::forcefeedback::destroy(effect);
        return nfs::forcefeedback::kUnsupported;
    }
    recordOf(handle, Kind::Effect)->effect = effect;
    *out = handle;
    return kOk;
}

u32 sendForceFeedbackCommand(nfs::App*, u32 device, u32 flags)
{
    Record* record = recordOf(device, Kind::Device);
    if (!record)
        return kInvalidParameter;
    if (flags != 1 && flags != 2 && flags != 4 && flags != 8 && flags != 16 && flags != 32)
        return kInvalidParameter;
    nfs::forcefeedback::command(dynamic_cast<nfs::Gamepad*>(record->input), flags);
    return kOk;
}

u32 poll(nfs::App* app, u32 device)
{
    if (!recordOf(device, Kind::Device))
        return kInvalidParameter;
    app->unlockContext();
    nfs::Gamepad::poll();
    app->lockContext();
    return kOk;
}

}  // namespace device

/* ---- An effect. ---- */

namespace effect
{

u32 release(nfs::App*, u32 effect)
{
    if (Record* record = recordOf(effect, Kind::Effect))
        releaseRecord(*record);
    return 0;
}

u32 setParameters(nfs::App* app, u32 effect, const nfs::forcefeedback::Parameters* parameters, u32 flags)
{
    nfs::forcefeedback::Effect* played = effectOf(effect);
    if (!played || !parameters)
        return nfs::forcefeedback::kInvalid;
    return nfs::forcefeedback::setParameters(app, played, *parameters, flags);
}

u32 start(nfs::App*, u32 effect, u32 iterations, u32 flags)
{
    nfs::forcefeedback::Effect* played = effectOf(effect);
    return played ? nfs::forcefeedback::start(played, iterations, flags) : nfs::forcefeedback::kInvalid;
}

u32 stop(nfs::App*, u32 effect)
{
    nfs::forcefeedback::Effect* played = effectOf(effect);
    return played ? nfs::forcefeedback::stop(played) : nfs::forcefeedback::kInvalid;
}

u32 download(nfs::App*, u32 effect)
{
    nfs::forcefeedback::Effect* played = effectOf(effect);
    return played ? nfs::forcefeedback::download(played) : nfs::forcefeedback::kInvalid;
}

u32 unload(nfs::App*, u32 effect)
{
    nfs::forcefeedback::Effect* played = effectOf(effect);
    return played ? nfs::forcefeedback::unload(played) : nfs::forcefeedback::kInvalid;
}

}  // namespace effect

}  // namespace di
}  // namespace controls
}  // namespace nfs3hp
