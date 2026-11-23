#ifndef NFS3HP_NATIVE_CONTROLS_HOST_H
#define NFS3HP_NATIVE_CONTROLS_HOST_H

#include <lib/app.h>
#include <lib/forcefeedback.h>

#include <optional>

/* What the game's side of DirectInput (native_controls_input.cpp, and the
 * menus' pointer, native_frontend_screen.cpp) asks of the port: DirectInput's
 * functions and its objects' methods, one function each, their arguments as
 * C++ -- the game's structures as host pointers into its memory or the
 * caller's own -- and DirectInput's HRESULT their result.  The port answers
 * them itself (native_controls_host.cpp), with its own pads, mouse and
 * keyboard and its force feedback: there is no DirectInput behind them, and no
 * object of it in the game's memory, only a handle the game keeps where it
 * kept the object.  A handle of the wrong kind, or none, is an invalid
 * parameter, as it was. */
namespace nfs3hp
{
namespace controls
{
namespace di
{

/* DirectInput's structures the game hands the methods below. */

// DIDEVCAPS (0x2c bytes).
struct Capabilities
{
    nfs::u32 dwSize;
    nfs::u32 dwFlags;
    nfs::u32 dwDevType;
    nfs::u32 dwAxes;
    nfs::u32 dwButtons;
    nfs::u32 dwPOVs;
    nfs::u32 dwFFSamplePeriod;
    nfs::u32 dwFFMinTimeResolution;
    nfs::u32 dwFirmwareRevision;
    nfs::u32 dwHardwareRevision;
    nfs::u32 dwFFDriverVersion;
};

// DIDEVICEOBJECTINSTANCE (0x13c bytes); its names 260 bytes, the longest path Windows had.
struct ObjectInstance
{
    nfs::u32 dwSize;
    nfs::Guid guidType;
    nfs::u32 dwOfs;
    nfs::u32 dwType;
    nfs::u32 dwFlags;
    char tszName[260];
    nfs::u32 dwFFMaxForce;
    nfs::u32 dwFFForceResolution;
    nfs::u16 wCollectionNumber;
    nfs::u16 wDesignatorIndex;
    nfs::u16 wUsagePage;
    nfs::u16 wUsage;
    nfs::u16 dwDimension;
    nfs::u16 wExponent;
    nfs::u16 wReportId;
};

// DIPROPDWORD (0x14 bytes): its DIPROPHEADER, then the value.
struct PropertyDword
{
    nfs::u32 dwSize;
    nfs::u32 dwHeaderSize;
    nfs::u32 dwObj;
    nfs::u32 dwHow;
    nfs::u32 dwData;
};

/* DirectInputCreateA: a new DirectInput's handle to `*out`. */
/* Every device and effect made let go, when the game ends. */
void shutdown();

nfs::u32 create(nfs::App* app, nfs::u32* out);

/* EnumDevices' callback: the DIDEVICEINSTANCE at `instance` in the game's memory and the word the
 * game handed EnumDevices; nonzero to go on. */
using EnumCallback = nfs::u32 (*)(nfs::App* app, nfs::u32 instance, nfs::u32 word);

/* IDirectInputA's methods on the DirectInput `input`. */
nfs::u32 release(nfs::App* app, nfs::u32 input);
nfs::u32 createDevice(nfs::App* app, nfs::u32 input, const nfs::Guid* guid, nfs::u32* out, nfs::u32 outer);
nfs::u32 enumDevices(nfs::App* app, nfs::u32 input, nfs::u32 type,
                     EnumCallback callback, nfs::u32 word, nfs::u32 flags);

/* IDirectInputDevice2A's methods on the device `device`. */
namespace device
{
nfs::u32 queryInterface(nfs::App* app, nfs::u32 device, const nfs::Guid* iid, nfs::u32* out);
nfs::u32 release(nfs::App* app, nfs::u32 device);
nfs::u32 capabilities(nfs::App* app, nfs::u32 device, Capabilities* caps);
nfs::u32 getProperty(nfs::App* app, nfs::u32 device, nfs::u32 property, PropertyDword* header);
nfs::u32 setProperty(nfs::App* app, nfs::u32 device, nfs::u32 property, const PropertyDword* header);
nfs::u32 acquire(nfs::App* app, nfs::u32 device);
nfs::u32 unacquire(nfs::App* app, nfs::u32 device);
// `size` bytes of the device's state to `data`.
nfs::u32 deviceState(nfs::App* app, nfs::u32 device, nfs::u32 size, void* data);
// Up to `*count` buffered events, `stride` bytes each, to `elements` (none: nothing taken); how many to `*count`.
nfs::u32 deviceData(nfs::App* app, nfs::u32 device, nfs::u32 stride, void* elements, nfs::u32* count,
                    nfs::u32 flags);
nfs::u32 setDataFormat(nfs::App* app, nfs::u32 device, nfs::u32 format);
nfs::u32 setEventNotification(nfs::App* app, nfs::u32 device, nfs::u32 event);
nfs::u32 setCooperativeLevel(nfs::App* app, nfs::u32 device, nfs::u32 window, nfs::u32 flags);
nfs::u32 objectInfo(nfs::App* app, nfs::u32 device, ObjectInstance* object, nfs::u32 which, nfs::u32 how);
// An effect of the kind `guid` names, made from `parameters` (the game's DIEFFECT), its handle to `*out`.
nfs::u32 createEffect(nfs::App* app, nfs::u32 device, const nfs::Guid* guid,
                      const nfs::forcefeedback::Parameters* parameters, nfs::u32* out, nfs::u32 outer);
nfs::u32 sendForceFeedbackCommand(nfs::App* app, nfs::u32 device, nfs::u32 flags);
// The pads polled.
nfs::u32 poll(nfs::App* app, nfs::u32 device);
}  // namespace device

/* IDirectInputEffect's methods on the effect `effect`. */
namespace effect
{
nfs::u32 release(nfs::App* app, nfs::u32 effect);
nfs::u32 setParameters(nfs::App* app, nfs::u32 effect, const nfs::forcefeedback::Parameters* parameters,
                       nfs::u32 flags);
nfs::u32 start(nfs::App* app, nfs::u32 effect, nfs::u32 iterations, nfs::u32 flags);
nfs::u32 stop(nfs::App* app, nfs::u32 effect);
nfs::u32 download(nfs::App* app, nfs::u32 effect);
nfs::u32 unload(nfs::App* app, nfs::u32 effect);
}  // namespace effect

}  // namespace di
}  // namespace controls
}  // namespace nfs3hp

#endif
