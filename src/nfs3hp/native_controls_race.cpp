#include "game_settings.h"
#include "native_controls_devices.h"
#include "native_controls_input.h"
#include "native_controls_race.h"
#include "native_frontend_glue.h"
#include "native_frontend_simcameras.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "crt.h"
#include "port_snd_stream_calls.h"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <type_traits>

/* The controls read in a race, and kept in config.dat: the force-feedback
 * controller a race plays its forces on -- the four effects the game makes on
 * it, a jolt, the engine's rumble, the road's rumble, the steering's spring --
 * what each frame of a race plays on them from the player's car, and the
 * controllers found compared with config.dat's.
 *
 * Each is a typed function under a name of its own.  What they call of
 * other files' typed functions is called as C++ (their headers): the
 * controllers found and described, an axis's force and a device's gain set,
 * an effect made, started, stopped and its parameters set
 * (native_controls_input.cpp's), the device sets, vectors less another, what
 * a car is on.  An effect's numbers -- its direction, its duration, its
 * strength, its type's parameters -- are the function's own C++ locals,
 * handed as host pointers; an effect's number is handed as the code holds
 * it, -1 for none, which is passed over.  createEffects' descriptions are
 * one C++ array of 0x30 bytes of type's parameters whatever the type, past
 * what the code writes of them.  The x87's operations are
 * fp's, in the game's order, a float kept where the game stores one; its
 * compares set the status word, which the code reads. */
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
using nfs::Float;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;
using App = nfs::App;

// The race's force feedback: the controller's number, or -1; the car it is
// played from; a bump or a jump under way; then each controller's four
// effects' handles, words, 8 bytes a controller -- the jolt, the engine's
// rumble, the road's rumble, the steering's spring.  Read as dwords from two
// bytes before each and shifted down, as the code reads them.
constexpr u32 kForceController = 0x678b50, kNoController = 0xffffffff;
constexpr u32 kForceCar = 0x678b54;
constexpr u32 kBumped = 0x678b58;
constexpr u32 kAirborne = 0x678b5c;
constexpr u32 kEffects = 0x678b60, kControllerEffects = 0x10, kEffectsEach = 4;
constexpr u32 kJoltHandle = 0x678b5e, kEngineHandle = 0x678b60, kRoadHandle = 0x678b62, kSpringHandle = 0x678b64;
constexpr u32 kInputStateBytes = 0xac;
constexpr u32 kEnginePlaying = 0x678be0, kEnginePeriod = 0x678be4, kEngineMagnitude = 0x678be8;
constexpr u32 kGearKick = 0x678bec;        // frames the gear change's kick has left
constexpr u32 kSpringPlaying = 0x678bf0;
constexpr u32 kSurface = 0x678bf4;         // what the car is on
constexpr u32 kNextJolt = 0x678bf8;        // the frame a jolt may come again
// Controllers: 0x88 bytes each from 0x6fc970 -- flags (2 a wheel, 8 force
// feedback), the name at 4, its product at 0x38..0x40 (0x40 its axes' bits),
// the gain at 0x44, each axis's two forces from 0x48 -- how many, how many
// have force feedback; each force's strength, 0 off.
constexpr u32 kControllerBytes = 0x88, kControllerDwords = 0x22, kControllers = 0x10;
constexpr u32 kControllerName = 4, kControllerProduct = 0x38, kControllerAxes = 0x40, kControllerGain = 0x44;
constexpr u32 kAxisForces = 0x48, kAxisCount = 8;
constexpr std::uint8_t kWheel = 2, kForceFeedback = 8;
constexpr u32 kMicrosoft = 0x53aefc;       // "Microsoft": its devices' effects are played otherwise
// A car: its flags (0x10000 a blow from straight ahead), its place, its
// orientation, its speed and its speed ahead (both floats), its height off
// the ground (below 0 in the air), held still (a word), its steering, its
// slide, its lift, its gear (0 reverse, 1 neutral), its revs, its wheel's
// and its spring's centres, the wall it is against, its state, its handling
// (its own softer spring at 0x238), its slice, its side and its own surface.
constexpr u32 kCarFlags = 0x170, kCarPlace = 0x98, kCarOrientation = 0xc0, kCarSpeed = 0xb8;
constexpr u32 kCarSpeedAhead = 0x4f4, kCarHeight = 0x15c, kCarHeld = 0x164, kCarSteering = 0x4f8;
constexpr u32 kCarSlide = 0x500, kCarLift = 0x5c0, kCarGear = 0x50b, kCarRevs = 0x590;
constexpr u32 kCarWheel = 0x920, kCarCentre = 0x924, kCarWall = 0x99c, kCarState = 0x160;
constexpr u32 kCarHandling = 0x528, kHandlingSoftSpring = 0x238;
constexpr u32 kCarSlice = 0x1c, kCarSide = 0x7c, kCarOwnSurface = 0x18c;
constexpr u32 kFromAhead = 0x10000, kFlagsKept = 0xefff0000;
// The race.
constexpr u32 kPlayerCars = 0x5efa48;
constexpr u32 kFrame = 0x5efe00;
constexpr u32 kSteerScale = 0x5efde0, kSpringScale = 0x5efde4;
constexpr u32 kClock = 0x5efda4;
constexpr u32 kLastGear = 0x55b02c;        // 0x64: none yet
constexpr u8 kNoGear = 0x64;
constexpr u32 kJoltWait = 0x55b030;
constexpr u32 kViewMode = 0x7cd94c, kBothViews = 2;
constexpr u32 kRoadCamber = 0x79c4a5;
constexpr u32 kTimers = 0x7d3690;
constexpr u32 kSplitMode = 1, kLastMode = 4;
constexpr u32 kNoPlayer = 0xffffffff;
// DirectInput's layer (native_controls_input.cpp's): every device.
constexpr u32 kAllDevices = 0x10;
// An effect's parameters set: played (1, started if it does not play); for ever.
constexpr u32 kPlay = 1, kForEver = 0xffffff;
// The frame's forces, a task on the game's timers (its function's address the task's identifier).
constexpr u32 kForcesEvery = 0xa;
// Their constants.
constexpr double kTwo = 2.0;  // [0x53af0c]; 2: a turn, in half turns
constexpr float kTwoF = 2.0f;  // [0x53af14]
constexpr float kHalfTurnDegrees = 1.8e+02f;  // [0x53af18]; 2, float 180
constexpr double kImpactScale = 70.0;  // [0x53af1c]
constexpr double kEighth = 0.125;  // [0x53af24]
constexpr float kSteerRange = 3.25e+04f;  // [0x53af2c]
constexpr float kTenThousandF = 1e+04f;  // [0x53af30]
constexpr double kMinusTenThousand = -10000.0;  // [0x53af34]
constexpr double kSpringEighth = 0.125;  // [0x53af3c]
constexpr float kSpringRange = 1e+04f;  // [0x53af44]
constexpr double kSpringMinus = -10000.0;  // [0x53af4c]
constexpr double kMillion = 1000000.0;  // [0x53af54]
constexpr double kHalf = 0.5;  // [0x53af5c]
constexpr u32 kSpeeds = 0x53af64;          // floats: 2, 5, 10, 15, 20, 30, 40, 60, 80, 100, 140, 170, 200
constexpr double kEngineMillion = 1000000.0;  // [0x53af9c]
constexpr double kEngineHalf = 0.5;  // [0x53afa4]
constexpr u32 kToMph = 0x53afac;           // float 2.24
constexpr u32 kPlusTenThousand = 0x461c4000, kMinusTenThousandBits = 0xc61c4000, kTwoBits = 0x40000000;
constexpr s32 kTenThousand = 10000, kMinusTenThousandInt = -10000;

u16 half(App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

void putHalf(App* app, u32 address, u16 value)
{
    app->getMemory<u16>(address) = value;
}

/* A float's bits as the x87 loads them, and a value stored as a float's. */
Float fromBits(u32 bits)
{
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return Float(f);
}

u32 bitsOf(const Float& value)
{
    const float f = float(value);
    u32 bits;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

Float floatAt(App* app, u32 address)
{
    return Float(app->getMemory<float>(address));
}

/* fistp: as the control word rounds it. */
u32 integerOf(const Float& value)
{
    return u32(fp::toInteger<s32>(value));
}

/* fcom of a with b and fnstsw ax: the status word, which the code leaves in
 * ax; ja on it (a above b, neither below, equal nor unordered), jb (below or
 * unordered). */
u16 compare(const Float& a, const Float& b)
{
    return fp::compare(a, b);
}

bool above(u16 status)
{
    return (status & 0x4100) == 0;
}

bool below(u16 status)
{
    return (status & 0x0100) != 0;
}

/* mov eax, [index*8 + slot]; sar eax, 0x10: the force controller's effect's
 * handle. */
u32 handle(App* app, u32 index, u32 slot)
{
    return u32(s32(at(app, index * 8 + slot)) >> 16);
}

/* movsx of a control's low byte: its kind; 1 an axis's half. */
constexpr u32 kAxisKind = 1;

u32 kindOf(u32 control)
{
    return u32(s32(control << 24) >> 24);
}

/* __CHP: the value rounded toward zero. */
Float chop(App* app, const Float& value)
{
    return Float(crt::chop(app, double(value)));
}

/* atan2 (simcameras's, 0x4ea9c0, stdcall) of the two words, the first on top. */
Float atan2Of(App* app, u32 first, u32 second)
{
    return Float(frontend::simcameras::angleOfFloatsValue(app, first, second));
}

/* Effect `effect`'s parameters set (0x436330, changeEffect): `how` (1
 * played), its direction at *direction, its duration at *duration (each made
 * DirectInput's in place), its strength's percent at *gain, its type's
 * parameters at `parameters`, its trigger button at *trigger -- none for
 * null; no envelope. */
void setEffect(App* app, u32 effect, u32 how, u32* direction, u32* duration, const u32* gain,
               const u32* parameters, const u32* trigger)
{
    const u32 number = u32(s32(std::int16_t(effect)));
    if (s32(number) >= 0)
    {
        controls::changeEffect(app, number, how, direction, duration, gain, parameters, trigger, nullptr);
    }
}

/* Whether controller's name has "Microsoft" in it (strstr): nonzero if so. */
u32 microsoftName(App* app, u32 controller)
{
    const u32 found = crt::strstr(
        app, controller * kControllerBytes + SETTINGS_ADDRESS(devices[0].name), kMicrosoft);
    return found;
}

}  // namespace

/* 0x471dc0: whether `car` is the one the race's forces are played from:
 * there is a force controller, no replay, and its gain is not 0. */
bool forceCar(App* app, u32 car)
{
    const u32 played = at(app, kForceCar);
    if (played == 0 || car != played)
        return false;
    const u32 controller = at(app, kForceController);
    if (controller == kNoController || gameSettings(app).replayMode != 0)
        return false;
    return gameSettings(app).deviceAt(controller * kControllerBytes).gain != 0;
}

namespace
{

/* 0x4720a0: the engine's rumble stopped, if it plays, and forgotten. */
void stopEngine(App* app)
{
    if (at(app, kEnginePlaying) != 0)
    {
        controls::stopOne(app, handle(app, at(app, kForceController), kEngineHandle));
    }
    put(app, kEnginePeriod, 0);
    put(app, kEngineMagnitude, 0);
    put(app, kEnginePlaying, 0);
}

/* 0x4720e0: the steering's spring stopped, if it plays. */
void stopSpring(App* app)
{
    if (at(app, kSpringPlaying) != 0)
    {
        controls::stopOne(app, handle(app, at(app, kForceController), kSpringHandle));
    }
    put(app, kSpringPlaying, 0);
}

/* 0x471240: the engine's rumble and the steering's spring stopped, the gear
 * change's kick, the spring and the next jolt's frame cleared. */
void stopEffects(App* app)
{
    if (at(app, kForceController) == kNoController)
        return;
    stopEngine(app);
    stopSpring(app);
    put(app, kSpringPlaying, 0);
    put(app, kNextJolt, 0);
    put(app, kGearKick, 0);
}

/* 0x470d10: every force-feedback device's gain set to `gain`, if a race has
 * a force controller. */
void setGain(App* app, u32 gain)
{
    if (at(app, kForceController) == kNoController)
        return;
    controls::gain(app, kAllDevices, gain);
}

/* 0x470c60: the force controller's gain set to `gain` and, but on a
 * Microsoft device, the engine's rumble started. */
void startEngine(App* app, u32 gain)
{
    if (at(app, kForceController) == kNoController)
        return;
    setGain(app, gain);
    const u32 microsoft = microsoftName(app, at(app, kForceController));
    if (microsoft != 0)
        return;
    controls::startOnce(app, handle(app, at(app, kForceController), kEngineHandle));
}

/* 0x470bc0: the engine's rumble set to a steady one -- 5000 for 0x72e4,
 * every axis -- on the force controller, if there is one; a Microsoft
 * device's with its duration too. */
void steadyEngine(App* app)
{
    const u32 controller = at(app, kForceController);
    u32 duration = kForEver;
    const u32 trigger = 0;
    if (controller == kNoController)
        return;
    // Its type's parameters: the magnitude, the offset, the phase, the period.
    const u32 parameters[4] = {0x1388, 0, 0, 0x72e4};
    const u32 microsoft = microsoftName(app, controller);
    setEffect(app, handle(app, at(app, kForceController), kEngineHandle), microsoft != 0 ? 3 : kPlay,
                     nullptr, &duration, nullptr, parameters, &trigger);
}

/* 0x470cb0: the engine's rumble unloaded from the force controller, and its
 * parameters set to nothing. */
void silenceEngine(App* app)
{
    const u32 trigger = 0xffffffff;
    const u32 controller = at(app, kForceController);
    if (controller == kNoController)
        return;
    controls::unloadOne(app, handle(app, controller, kEngineHandle));
    setEffect(app, handle(app, at(app, kForceController), kEngineHandle), 0, nullptr, nullptr, nullptr,
                     nullptr, &trigger);
}

/* 0x470d30: the force feedback's state cleared -- no force controller, every
 * effect's handle -1 -- then the first controller with force feedback made
 * the force controller, if any has. */
bool findController(App* app)
{
    ea::clearBytes(app, kForceController, kInputStateBytes);
    put(app, kForceController, kNoController);
    for (u32 controller = 0; controller < kControllerEffects; ++controller)
        for (u32 effect = 0; effect < kEffectsEach; ++effect)
            putHalf(app, effect * 2 + controller * 8 + kEffects, 0xffff);
    if (gameSettings(app).forceDeviceCount != 0)
        for (u32 device = 0; s32(device) < s32(gameSettings(app).deviceCount); ++device)
            if (std::uint8_t(gameSettings(app).deviceAt(device * kControllerBytes).kind) & kForceFeedback)
            {
                put(app, kForceController, device);
                return true;
            }
    return false;
}

/* 0x470dc0: the force controller found and its four effects created -- the
 * jolt, the engine's rumble, the road's rumble, the steering's spring; a
 * wheel's at 90 degrees -- and its gain set as the controller has it.  Each
 * effect's description in the one array, made over for the next. */
bool createEffects(App* app)
{
    const auto found = findController(app);
    if (!found)
        return true;
    u32 description[19] = {};  // makeEffect's description of an effect: 0x4c bytes
    const auto create = [&] { return controls::makeEffect(app, at(app, kForceController), description); };
    description[17] = 0;
    description[0] = 0;
    description[16] = 0xffffffff;
    description[1] = 0x2710;
    description[13] = 0xc8;
    description[14] = 0x2710;
    description[15] = 2;
    const bool wheel = std::uint8_t(gameSettings(app).deviceAt(at(app, kForceController) * kControllerBytes).kind) & kWheel;
    description[18] = wheel ? 0x5a : 0;
    // The jolt (a constant force).
    auto made = create();
    // The engine's rumble (type 3).
    u32 controller = at(app, kForceController);
    description[0] = 3;
    description[1] = 0x2710;
    description[4] = 0x72e4;
    description[13] = kForEver;
    putHalf(app, controller * 8 + kEffects, u16(made));
    description[2] = 0;
    description[3] = 0;
    made = create();
    // The road's rumble (type 4).
    controller = at(app, kForceController);
    description[0] = 4;
    description[1] = 0x7d0;
    description[4] = 0x186a0;
    description[13] = kForEver;
    putHalf(app, controller * 8 + kEffects + 2, u16(made));
    description[2] = 0;
    description[3] = 0;
    made = create();
    // The steering's spring (type 9).
    controller = at(app, kForceController);
    description[0] = 9;
    description[1] = 0;
    description[6] = 0;
    description[7] = 0;
    putHalf(app, controller * 8 + kEffects + 4, u16(made));
    for (const u32 local : {0x50u, 0x54u, 0x48u, 0x4cu, 0x38u, 0x3cu, 0x30u, 0x34u})
        description[(0x5c - local) / 4] = 0x2710;
    description[12] = 0;
    made = create();
    controller = at(app, kForceController);
    putHalf(app, controller * 8 + kEffects + 6, u16(made));
    setGain(app, gameSettings(app).deviceAt(at(app, kForceController) * kControllerBytes).gain);
    return true;
}

/* 0x470f40, 0x470f80, 0x470fc0, the same code thrice: every effect of the
 * force controller's stopped, if there is one. */
void stopAll(App* app)
{
    if (at(app, kForceController) == kNoController)
        return;
    stopEffects(app);
    controls::stopOne(app, handle(app, at(app, kForceController), kRoadHandle));
    controls::stopOne(app, handle(app, at(app, kForceController), kJoltHandle));
}

/* 0x471000, 0x471070: every effect stopped -- or, on a Microsoft device,
 * every device's actuators turned on or off instead (`actuatorsOn`). */
void stopAllOr(App* app, bool actuatorsOn)
{
    const u32 controller = at(app, kForceController);
    if (controller == kNoController)
        return;
    const u32 microsoft = microsoftName(app, controller);
    if (microsoft != 0)
    {
        actuatorsOn ? controls::actuatorsOnFor(app, kAllDevices)
                           : controls::actuatorsOffFor(app, kAllDevices);
        return;
    }
    stopEffects(app);
    controls::stopOne(app, handle(app, at(app, kForceController), kRoadHandle));
    controls::stopOne(app, handle(app, at(app, kForceController), kJoltHandle));
}

/* 0x4710f0: the car the force controller's player drives, to [0x678b54] and
 * returned: of the device set of the game's mode the first entry of that
 * controller (an axis, its controller in the top four bits) -- in two
 * players' mode its last, the player the entry's half says -- or 0.  The
 * port's change (the port's force feedback car change): the scan starts from
 * the player who would have had the pad, not from nobody, so a race driven on
 * keys still gets its car. */
u32 findForceCar(App* app)
{
    u32 player = kNoPlayer;
    if (at(app, kForceController) != kNoController)
    {
        const u32 mode = gameSettings(app).playMode;
        if (mode <= kLastMode)
        {
            const u32 set = controls::playersSets(gameSettings(app).playMode);
            const auto onController = [&](u32 entry) {
                const u32 control = settingsAt<u32>(app, entry * 4 + set);
                return kindOf(control) == kAxisKind && control >> 28 == at(app, kForceController);
            };
            if (mode == kSplitMode)
            {
                player = 0;  // port: player one, unless an axis on the pad says otherwise
                for (u32 entry = 0; s32(entry) < 0x1a; ++entry)
                    if (onController(entry))
                        player = s32(entry) >= 0xd ? 1 : 0;
            }
            else
            {
                player = gameSettings(app).viewedPlayer;  // port: the local player, unless an axis on the pad says otherwise
                for (u32 entry = 0; s32(entry) < 0xd; ++entry)
                    if (onController(entry))
                        player = gameSettings(app).viewedPlayer;
            }
        }
    }
    put(app, kForceCar, player != kNoPlayer ? at(app, player * 4 + kPlayerCars) : 0);
    return at(app, kForceCar);
}

/* 0x4711e0: a race's forces begun, unless a replay is shown: its car found,
 * no bump nor jump, on the road; the frame's forces (0x471e10) put on the
 * game's timers every 10; the engine's and the spring's effects stopped. */
void startForces(App* app)
{
    if (at(app, kForceController) == kNoController || gameSettings(app).replayMode != 0)
        return;
    const u32 car = findForceCar(app);
    const u32 timers = at(app, kTimers);
    put(app, kForceCar, car);
    put(app, kBumped, 0);
    put(app, kAirborne, 0);
    put(app, kSurface, 1);
    frontend::simcameras::taskListAdd(app, timers, frontend::simcameras::RaceTask::ForcesFrame, car, kForcesEvery);
    stopEffects(app);
}

}  // namespace

/* 0x471fb0: every force-feedback device's actuators off, if a race has a
 * force controller. */
void actuatorsOff(App* app)
{
    if (at(app, kForceController) == kNoController)
        return;
    controls::actuatorsOffFor(app, kAllDevices);
}

namespace
{

/* 0x472110: how fast `car` goes, in mph: its speed (0xb8; 0x4f4 once the
 * race's clock is past its start), made positive, times 2.24. */
Float carMph(App* app, u32 car)
{
    const u32 bits = s32(at(app, kClock)) > s32(gameSettings(app).localPlayer) ? at(app, car + kCarSpeedAhead)
                                                                                         : at(app, car + kCarSpeed);
    const u16 status = compare(Float(0.0), fromBits(bits));
    const u32 speed = above(status) ? bits ^ 0x80000000 : bits;  // its sign bit flipped below 0
    return fp::mul(fromBits(speed), floatAt(app, kToMph));
}

/* 0x471650: how far `car` steers, for its spring: its wheel's (0x920), or
 * while it is held (the word at 0x164) the steering scale times 0x4f8 over 8
 * -- by 32500 over the scale, -10000 to 10000 -- to *amount, and how much
 * (its size) to *size. */
void steering(App* app, u32 car, u32* amount, u32* size)
{
    u32 wheel = at(app, car + kCarWheel);
    if (half(app, car + kCarHeld) != 0)
    {
        Float held = floatAt(app, kSteerScale);
        held = fp::mul(held, floatAt(app, car + kCarSteering));
        held = fp::mul(held, Float(kEighth));
        wheel = bitsOf(held);
    }
    const Float range = fp::div(Float(kSteerRange), floatAt(app, kSteerScale));
    const u32 negated = bitsOf(-fromBits(wheel));
    const Float product = fp::mul(range, fromBits(negated));
    u32 bits = bitsOf(product);
    if (above(compare(product, Float(kTenThousandF))))
        bits = kPlusTenThousand;
    else if (below(compare(fromBits(bits), Float(kMinusTenThousand))))
        bits = kMinusTenThousandBits;
    const Float chopped = chop(app, fromBits(bits));
    *amount = integerOf(chopped);
    *size = *amount;
    if (s32(*size) < 0)
        *size = 0 - *size;
}

/* A spring's type's parameters, two DICONDITIONs -- each an offset, the
 * positive and negative coefficients, the positive and negative saturations,
 * a dead band: x's `offset` and `stiffness` for the four, y's `offsetY` and
 * `size` for the four, no dead bands. */
struct Spring
{
    u32 words[12];
};

Spring springOf(u32 offset, u32 stiffness, u32 offsetY, u32 size)
{
    return Spring{{offset, stiffness, stiffness, stiffness, stiffness, 0, offsetY, size, size, size, size, 0}};
}

/* 0x4716e0: the steering's spring of `car` played: centred where it steers,
 * as stiff as it steers far -- its own centre (0x924), or while held (0x164)
 * -0x500's times the spring's scale over 8, by 10000 over the scale; 250 to
 * 10000, a quarter of it while the car is off the ground (0x5c0 above 0) --
 * at the steering's strength. */
void steeringSpring(App* app, u32 car)
{
    u32 amount = 0, size = 0;
    u32 centre = at(app, car + kCarCentre);
    if (half(app, car + kCarHeld) != 0)
    {
        // A step at a time, as the x87's st(0): the product of two NaNs is the first's.
        Float held = -floatAt(app, car + kCarSlide);
        held = fp::mul(held, floatAt(app, kSpringScale));
        held = fp::mul(held, Float(kSpringEighth));
        centre = bitsOf(held);
    }
    steering(app, car, &amount, &size);
    const Float range = Float(kSpringRange);
    const Float scaled = fp::div(range, floatAt(app, kSpringScale));
    u32 pull = bitsOf(-fromBits(centre));
    const Float product = fp::mul(scaled, fromBits(pull));
    pull = bitsOf(product);
    if (above(compare(product, range)))
        pull = kPlusTenThousand;
    else if (below(compare(fromBits(pull), Float(kSpringMinus))))
        pull = kMinusTenThousandBits;
    const Float chopped = chop(app, fromBits(pull));
    const u32 offset = integerOf(chopped);
    u32 stiffness = offset;
    if (s32(stiffness) < 0)
        stiffness = 0 - stiffness;
    if (s32(stiffness) < 0xfa)
        stiffness = 0xfa;
    else if (s32(stiffness) > kTenThousand)
        stiffness = kTenThousand;
    if (below(compare(Float(0.0), floatAt(app, car + kCarLift))))
        stiffness = u32(s32(stiffness) >> 2);
    const Spring spring = springOf(offset, stiffness, amount, size);
    setEffect(app, handle(app, at(app, kForceController), kSpringHandle), kPlay, nullptr, nullptr,
                   &gameSettings(app).forceBodyRoll, spring.words, nullptr);
    put(app, kSpringPlaying, 1);
}

/* 0x471860: the steering's spring of `car` played as the road pulls it: its
 * centre off by what the car is on (the surface the frame's forces found) and
 * its camber -- the road's tilt while the car is off the ground, a wall's side
 * (0x99c) -- its stiffness 10000 less what the surface takes, less again for
 * the car's state (0x160); at the slide's strength. */
void slideSpring(App* app, u32 car)
{
    u32 amount = 0, size = 0;
    steering(app, car, &amount, &size);
    const u32 surface = at(app, kSurface) - 1;
    u32 stiffness = 0x2710;
    u32 side = 0;
    // What the spring does on each surface (less 1): the game's table of 15.
    enum class Slide
    {
        Plain,
        Slight,
        Soft,
        Firm,
        Reversed,
        Fixed,
    };
    static const Slide targets[15] = {Slide::Plain, Slide::Soft,  Slide::Slight, Slide::Plain, Slide::Soft,
                                      Slide::Firm,  Slide::Plain, Slide::Fixed,  Slide::Reversed, Slide::Plain,
                                      Slide::Plain, Slide::Plain, Slide::Soft,   Slide::Plain, Slide::Reversed};
    switch (surface <= 0xe ? targets[surface] : Slide::Plain)
    {
    case Slide::Slight:
        stiffness -= 0x3e8;
        if (s32(stiffness) < 0)
            stiffness = 0;
        break;
    case Slide::Soft:
        stiffness -= 0x7d0;
        if (s32(stiffness) < 0)
            stiffness = 0;
        break;
    case Slide::Firm:
        stiffness = 0x2328;
        break;
    case Slide::Reversed:
        stiffness = 0 - (stiffness - 0x7d0);
        break;
    case Slide::Fixed:
        stiffness = 0xffffe2b4;
        break;
    case Slide::Plain:
        break;
    }
    if (at(app, at(app, car + kCarHandling) + kHandlingSoftSpring) != 0)
        stiffness += s32(stiffness) < 0 ? 0x1f4 : 0xfffffe0c;
    if (below(compare(Float(0.0), floatAt(app, car + kCarLift))))
    {
        const s32 camber = s32(at(app, kRoadCamber)) >> 24;
        side = u32(camber * kTenThousand / 0x7f);
        stiffness = 0 - stiffness;
    }
    if ((byte(app, car + kCarWall) & 3) != 0 && at(app, car + kCarWall) != 3)
        side = (byte(app, car + kCarWall) & 1) != 0 ? u32(kMinusTenThousandInt) : u32(kTenThousand);
    const u32 state = at(app, car + kCarState);
    if (state == 1)
        stiffness -= 0x3e8;
    else if (state == 2)
    {
        stiffness -= 0x3e8;
        if (s32(stiffness) > 0)
            stiffness = 0 - stiffness;
    }
    if (s32(stiffness) > kTenThousand)
        stiffness = kTenThousand;
    else if (s32(stiffness) < kMinusTenThousandInt)
        stiffness = u32(kMinusTenThousandInt);
    const Spring spring = springOf(side, stiffness, amount, size);
    setEffect(app, handle(app, at(app, kForceController), kSpringHandle), kPlay, nullptr, nullptr,
                   &gameSettings(app).forceRoadGrip, spring.words, nullptr);
    put(app, kSpringPlaying, 1);
}

/* 0x4719f0: the road's rumble of `car` set by its engine's revs (0x590): its
 * period a million over (revs / 375 + 10), and a half; its magnitude 10
 * doubled each 180 revs past 5000, and 1700 -- 5000 at most -- at the road's
 * strength. */
void roadRumble(App* app, u32 car)
{
    const u32 period = u32(s32(at(app, car + kCarRevs)) / 0x177) + 0xa;
    u32 excess = at(app, car + kCarRevs) - 0x1388;
    if (s32(excess) < 0)
        excess = 0;
    const u32 doublings = u32(s32(excess) / 0xb4);
    const u32 magnitude = (0xau << (doublings & 31)) + 0x6a4;
    // Its type's parameters: the magnitude, the offset, the phase, the period.
    u32 parameters[4] = {magnitude > 0x1388 ? 0x1388 : magnitude, 0, 0, 0};
    const Float wave = fp::div(Float(kMillion), Float(s32(period)));
    const u32 effect = handle(app, at(app, kForceController), kRoadHandle);
    const Float chopped = chop(app, fp::add(wave, Float(kHalf)));
    parameters[3] = integerOf(chopped);
    setEffect(app, effect, kPlay, nullptr, nullptr, &gameSettings(app).forceEngine, parameters, nullptr);
}

/* 0x471af0: the engine's rumble of `car` set by its speed: none below 2 mph,
 * else a period and magnitude of its speed's band -- changed by what the car
 * is on, the surface 0x420840 finds (else the car's own, 0x18c; 0x11 against
 * a wall), stopped on some -- played at the engine's strength if they
 * changed. */
void engineRumble(App* app, u32 car)
{
    const Float speed = carMph(app, car);
    const u32 mph = bitsOf(speed);  // as the code stores it
    if (below(compare(speed, floatAt(app, kSpeeds))))
    {
        stopEngine(app);
        return;
    }
    // The speed's band: (magnitude, period) below each speed.
    static const u32 bands[13][2] = {
        {0x9c4, 5}, {0xbb8, 6}, {0xdac, 7}, {0xfa0, 8}, {0x1194, 9}, {0x1388, 0xa}, {0x1194, 0xb},
        {0xfa0, 0xc}, {0xfa0, 0xd}, {0xdac, 0xe}, {0xdac, 0xf}, {0xdac, 0x10}, {0xbb8, 0x11}};
    u32 band = 0;
    for (; band < 12; ++band)
        if (below(compare(fromBits(mph), floatAt(app, kSpeeds + 4 + 4 * band))))
            break;
    u32 magnitude = bands[band][0];
    u32 period = bands[band][1];
    const u32 under = trackdata::groundUnder(app, s32(at(app, car + kCarSlice)),
                                                                       s32(at(app, car + kCarSide)));
    put(app, kSurface, under);
    if (under == 0)
        put(app, kSurface, at(app, car + kCarOwnSurface));
    if (at(app, car + kCarWall) != 0)
        put(app, kSurface, 0x11);
    const u32 surface = at(app, kSurface) - 1;
    // What the rumble does on each surface (less 1): the game's table of 18.
    enum class Rumble
    {
        Stop,
        Mute,
        Quiet,
        Rough,
        Light,
        Loud,
        Short,
        Hard,
        Kick,
        Fast,
    };
    static const Rumble targets[18] = {Rumble::Stop, Rumble::Light, Rumble::Quiet, Rumble::Mute, Rumble::Rough, Rumble::Mute,
                                       Rumble::Kick, Rumble::Stop,  Rumble::Fast,  Rumble::Stop, Rumble::Mute,  Rumble::Kick,
                                       Rumble::Rough, Rumble::Stop, Rumble::Fast,  Rumble::Loud, Rumble::Hard,  Rumble::Short};
    bool play = true;
    switch (surface <= 0x11 ? targets[surface] : Rumble::Stop)
    {
    case Rumble::Stop:
        stopEngine(app);
        play = false;
        break;
    case Rumble::Mute:
        play = false;
        break;
    case Rumble::Quiet:
        period -= 2;
        magnitude -= 0x3e8;
        break;
    case Rumble::Rough:
        period += 4;
        magnitude -= 0x5dc;
        break;
    case Rumble::Light:
        ++period;
        magnitude -= 0x1f4;
        break;
    case Rumble::Loud:
        ++period;
        magnitude += 0x3e8;
        break;
    case Rumble::Short:
        period -= 5;
        magnitude -= 0x7d0;
        if (period > 5)
            period = 5;
        break;
    case Rumble::Hard:
        period -= 5;
        magnitude += 0x1770;
        if (period > 0xa)
            period = 0xa;
        break;
    case Rumble::Kick:
        period -= 5;
        magnitude += 0x7d0;
        break;
    case Rumble::Fast:
        period -= 3;
        break;
    }
    if (play && !(at(app, kEnginePlaying) != 0 && period == at(app, kEnginePeriod)
                  && magnitude == at(app, kEngineMagnitude)))
    {
        // fild qword: the period with a high dword of 0.
        const Float wave = fp::div(Float(kEngineMillion), Float(nfs::s64(nfs::u64(period))));
        // Its type's parameters: the magnitude, the offset, the phase, the period.
        u32 parameters[4] = {magnitude, 0, 0, 0};
        const u32 effect = handle(app, at(app, kForceController), kEngineHandle);
        const Float chopped = chop(app, fp::add(wave, Float(kEngineHalf)));
        parameters[3] = integerOf(chopped);
        setEffect(app, effect, kPlay, nullptr, nullptr, &gameSettings(app).forceRoad, parameters, nullptr);
        put(app, kEnginePlaying, 1);
    }
    put(app, kEngineMagnitude, magnitude);
    put(app, kEnginePeriod, period);
}

/* 0x471fd0: a jolt played at the jolts' strength, its direction at *angle
 * (degrees), how long at *duration, how hard at *hardness -- unless one
 * played less than an eighth of the last one's length ago.  A wheel's from
 * the side: ahead and behind made left or right as the frame's parity says,
 * else the side it leans to. */
void jolt(App* app, u32* angle, u32* duration, const u32* hardness)
{
    if (gameSettings(app).forceCollision == 0)
        return;
    const u32 now = at(app, kFrame);
    if (s32(now) < s32(at(app, kNextJolt)))
        return;
    const u32 wait = u32(s32(*duration) >> 3);
    const u32 next = at(app, kFrame) + wait;
    const u32 controller = at(app, kForceController);
    put(app, kNextJolt, next);
    if (std::uint8_t(gameSettings(app).deviceAt(controller * kControllerBytes).kind) & kWheel)
    {
        const u32 degrees = *angle;
        if (degrees == 0 || degrees == 0x168 || degrees == 0xb4)
            *angle = (at(app, kFrame) & 1) != 0 ? 0x5a : 0x10e;
        else if (s32(degrees) > 0 && s32(degrees) < 0xb4)
            *angle = 0x5a;
        else
            *angle = 0x10e;
    }
    setEffect(app, handle(app, at(app, kForceController), kJoltHandle), kPlay, angle, duration,
                     &gameSettings(app).forceCollision, hardness, nullptr);
}

}  // namespace

/* 0x471270: the jolt of `car` hit, the blow's place (three floats' bits) as
 * the car sees it, its strength (a float's bits): from the blow's angle round
 * the car (0 to 360 degrees), how long by its strength (400 to 1000), how
 * hard (5000 to 10000). */
void crashWith(App* app, u32 car, u32 x, u32 y, u32 z, u32 strength)
{
    u32 flags = at(app, car + kCarFlags);
    if (!forceCar(app, car))
        return;
    flags &= kFlagsKept;
    // The blow less the car's place, turned by the car's orientation's
    // transpose: as the car sees it.
    const u32 blowBits[3] = {x, y, z};
    float blow[3], vector[3], matrix[9];
    std::memcpy(blow, blowBits, sizeof blow);
    vertices::vec::offset<false>(1, blow, &app->getMemory<float>(car + kCarPlace), vector);
    vertices::vec::transpose(&app->getMemory<float>(car + kCarOrientation), matrix);
    Float sideways = fp::mul(Float(vector[0]), Float(matrix[0]));
    Float up = fp::mul(Float(vector[0]), Float(matrix[1]));
    Float ahead = fp::mul(Float(vector[0]), Float(matrix[2]));
    for (u32 row = 1; row < 3; ++row)
    {
        const Float px = fp::mul(Float(vector[row]), Float(matrix[3 * row]));
        const Float py = fp::mul(Float(vector[row]), Float(matrix[3 * row + 1]));
        const Float pz = fp::mul(Float(vector[row]), Float(matrix[3 * row + 2]));
        sideways = fp::add(sideways, px);
        up = fp::add(up, py);
        ahead = fp::add(ahead, pz);
    }
    // Its angle: atan2 of -z and x (each stored as a float first), in half turns, made 0 to 2.
    const Float angle = atan2Of(app, bitsOf(sideways), bitsOf(-Float(float(ahead))));
    u32 turn = bitsOf(angle);
    if (above(compare(Float(0.0), fromBits(turn))))
        turn = bitsOf(fp::add(fromBits(turn), Float(kTwo)));
    u32 halfTurns;
    if (above(compare(Float(0.0), fromBits(turn))))
        halfTurns = 0;
    else
        halfTurns = above(compare(fromBits(turn), Float(kTwoF))) ? kTwoBits : turn;
    // In degrees, 0 to 360.
    u32 degrees = integerOf(fp::mul(fromBits(halfTurns), Float(kHalfTurnDegrees)));
    if (s32(degrees) < 0)
        degrees = 0;
    else if (s32(degrees) > 0x168)
        degrees = 0x168;
    // How long: 70 times the strength, 400 to 1000.
    const Float longer = fp::mul(fromBits(strength), Float(kImpactScale));
    u32 duration = integerOf(longer);
    if (duration < 0x190)
        duration = 0x190;
    else if (duration > 0x3e8)
        duration = 0x3e8;
    // How hard: 1000 times the strength, 5000 to 10000.
    u32 hardness = integerOf(fromBits(strength)) * 1000;
    if (s32(hardness) < 0x1388)
        hardness = 0x1388;
    else if (s32(hardness) > kTenThousand)
        hardness = kTenThousand;
    // A blow from straight ahead (the car's flag): at 0 degrees.
    if (flags == kFromAhead)
        degrees = 0;
    jolt(app, &degrees, &duration, &hardness);
}

/* 0x471440: the jolt of `car` bumped, at its speed: from the right (45
 * degrees) for `side` above 0, else the left (315); the faster the shorter
 * (600 less twice the mph, 200 at least) and the harder (7000 and 16 times
 * the mph, 10000 at most); a softer, shorter one for `softness` 0, a softer
 * one for 2.  None at 0 mph. */
void bump(App* app, u32 car, u32 side, u32 softness)
{
    if (!forceCar(app, car))
        return;
    const Float chopped = chop(app, carMph(app, car));
    const u32 mph = integerOf(chopped);
    if (mph == 0)
        return;
    u32 duration = 0x258 - (mph + mph);
    if (duration < 0xc8)
        duration = 0xc8;
    u32 hardness = (mph << 4) + 0x1b58;
    if (s32(hardness) > kTenThousand)
        hardness = kTenThousand;
    u32 direction = s32(side) > 0 ? 0x2d : 0x13b;
    if (softness == 0)
    {
        duration = duration >> 1;
        hardness = u32(s32(hardness) >> 1);
    }
    if (softness == 2)
        hardness = u32(s32(hardness) >> 1);
    jolt(app, &direction, &duration, &hardness);
}

/* 0x4714f0: the kick of `car`'s gear changed, its gear at 0x50b against the
 * last one's: into neutral or reverse a short rumble (once its speed ahead,
 * at 0x4f4, is past 1), into a gear a jolt from ahead (from behind shifting
 * down) as long and as hard as its engine's revs (0x590) say.  None below a
 * speed of 0.1, nor for the race's first gear. */
void gearKick(App* app, u32 car)
{
    const u8 lastGear = byte(app, kLastGear);
    if (!forceCar(app, car))
        return;
    if (byte(app, kLastGear) == kNoGear)
    {
        putByte(app, kLastGear, byte(app, car + kCarGear));
        return;
    }
    const u32 ahead = at(app, car + kCarSpeedAhead);
    if (s32(ahead) < 0x3dcccccd)  // 0.1f's bits
        return;
    const u8 gear = byte(app, car + kCarGear);
    putByte(app, kLastGear, gear);
    if (gear < 2)
    {
        if (gear == 1 || s32(ahead) <= 0x3f800000)  // 1.0f's bits
            return;
        put(app, kGearKick, 0x20);
        // Its type's parameters: the magnitude, the offset, the phase, the period.
        const u32 parameters[4] = {0x1388, 0, 0, 0x9c40};
        setEffect(app, handle(app, at(app, kForceController), kEngineHandle), kPlay, nullptr, nullptr,
                       nullptr, parameters, nullptr);
        put(app, kEnginePlaying, 1);
        return;
    }
    u32 direction = lastGear > gear ? 0xb5 : 1;
    const s32 revs = s32(at(app, car + kCarRevs));
    const u32 kick[4][2] = {{0x64, 0x1068}, {0x96, 0x1450}, {0xc8, 0x1838}, {0xfa, 0x1c20}};
    const int step = revs < 0x7d0 ? 0 : revs < 0xbb8 ? 1 : revs < 0xfa0 ? 2 : 3;
    u32 duration = kick[step][0];
    const u32 hardness = kick[step][1];
    jolt(app, &direction, &duration, &hardness);
}

/* 0x471e10: a frame of the race's forces, on the game's timers: none while
 * two players race but in one view; while the car is off the ground (0x15c
 * below 0) the engine and the spring stopped, once; while bumped (0x164) a
 * jolt once it is over; then the gear change's kick counted down, the
 * engine's rumble, the steering's or the slide's spring, the road's
 * rumble -- each at its strength. */
bool forcesFrame(App* app)
{
    const u32 car = at(app, kForceCar);
    if (!forceCar(app, car) || car != at(app, kForceCar))
        return true;
    const auto stopBoth = [&] {
        stopEngine(app);
        stopSpring(app);
        return true;
    };
    if (s32(gameSettings(app).replayMode) > 1 && at(app, kViewMode) != kBothViews)
        return stopBoth();
    if (above(compare(Float(0.0), floatAt(app, car + kCarHeight))))
    {
        if (at(app, kAirborne) != 0)
            return true;
        if (!stopBoth())
            return false;
        put(app, kAirborne, 1);
        return true;
    }
    put(app, kAirborne, 0);
    if (half(app, car + kCarHeld) != 0)
    {
        if (!stopBoth())
            return false;
        put(app, kBumped, 1);
        return true;
    }
    if (at(app, kBumped) != 0)
    {
        const u32 hardness = 0x2710;
        u32 duration = 0x1f4;
        u32 direction = (at(app, kFrame) & 1) != 0 ? 0x2d : 0x13b;
        jolt(app, &direction, &duration, &hardness);
        put(app, kJoltWait, 2);
        put(app, kBumped, 0);
    }
    const u32 kick = at(app, kGearKick);
    if (kick != 0)
    {
        put(app, kGearKick, kick - 1);
        if (kick - 1 == 0)
            stopEngine(app);
    }
    if (at(app, kBumped) == 0 && at(app, kAirborne) == 0 && gameSettings(app).forceRoad != 0)
        engineRumble(app, car);
    const u32 wait = at(app, kJoltWait);
    if (s32(wait) > 0)
        put(app, kJoltWait, wait - 1);
    else
    {
        if (gameSettings(app).forceBodyRoll != 0)
        {
            steeringSpring(app, car);
        }
        else if (gameSettings(app).forceRoadGrip != 0)
            slideSpring(app, car);
        put(app, kJoltWait, 0);
    }
    if (gameSettings(app).forceEngine != 0)
        roadRumble(app, car);
    return true;
}

namespace
{

/* repne scasb's count from `from`: the bytes before the first 0 (the game's
 * code runs with the direction flag clear). */
u32 lengthOf(App* app, u32 from)
{
    u32 length = 0;
    while (byte(app, from + length) != 0)
        ++length;
    return length;
}

}  // namespace

/* 0x472b60: the controllers found compared with config.dat's, as it is
 * loaded: each of the 16 DirectInput found copied over config.dat's record
 * where they differ -- its kind, its product, its name -- else its axes'
 * forces config.dat set handed on; the ones with force feedback counted and
 * their gain set; the records of controllers not found cleared.  Then the
 * force effects made, the device sets made afresh if the controllers
 * changed, and the menus told. */
bool loadDevices(App* app)
{
    const u32 before = gameSettings(app).deviceCount;
    // (The code has the count config.dat has in edx at the call, which the callee does not read.)
    const u32 found = controls::lookForJoysticks(app);
    gameSettings(app).deviceCount = found;
    gameSettings(app).forceDeviceCount = 0;
    bool changed = before != found;
    port::stream::runDueTasks(app, 0u);
    for (u32 controller = 0; s32(controller) < s32(kControllers); ++controller)
    {
        // DirectInput's record of it, and config.dat's.
        const auto theirs = controls::describe(app, controller);
        port::stream::runDueTasks(app, 0u);
        const u32 record = theirs;
        const u32 mine = controller * kControllerBytes + SETTINGS_ADDRESS(devices);
        if (record == 0)
        {
            ea::clearBytes(app, mine, kControllerBytes);
            continue;
        }
        bool same = false;
        if (settingsAt<u32>(app, mine) == at(app, record) && at(app, record + kControllerProduct) == settingsAt<u32>(app, mine + kControllerProduct)
            && at(app, record + kControllerProduct + 4) == settingsAt<u32>(app, mine + kControllerProduct + 4)
            && at(app, record + kControllerAxes) == settingsAt<u32>(app, mine + kControllerAxes))
        {
            const u32 length = lengthOf(app, record + kControllerName);
            const u32 compared = crt::strncmp(
                app, mine + kControllerName, record + kControllerName, length);
            same = compared == 0;
        }
        if (!same)
        {
            // DirectInput's record over config.dat's.
            changed = true;
            for (u32 i = 0; i < kControllerDwords; ++i)
                settingsAt<u32>(app, mine + i * 4) = at(app, record + i * 4);
        }
        else
        {
            // The same controller: each of its 8 axes config.dat has forces
            // for, their two handed on where they differ.
            for (u32 axis = 0; s32(axis) < s32(kAxisCount); ++axis)
            {
                if (((1u << (axis & 31)) & settingsAt<u32>(app, mine + kControllerAxes)) == 0)
                    continue;
                for (u32 force = 0; force < 2; ++force)
                {
                    const u32 wanted = settingsAt<u32>(app, mine + axis * 8 + kAxisForces + force * 4);
                    if (wanted != at(app, record + axis * 8 + kAxisForces + force * 4))
                        controls::zoneSet(app, controller, axis, force, wanted);
                }
            }
        }
        // One with force feedback counted, its gain set.
        if (byte(app, record) & kForceFeedback)
        {
            gameSettings(app).forceDeviceCount = gameSettings(app).forceDeviceCount + 1;
            controls::gain(app, controller, settingsAt<u32>(app, mine + kControllerGain));
        }
    }
    {
        if (!createEffects(app))
            return false;
    }
    if (changed)
    {
        controls::defaultSets(app, 0u);
        controls::defaultSets(app, 1u);
    }
    // The menus told.
    frontend::glue::noteDigitalControls(app);
    return true;
}

namespace
{

}  // namespace

/* The typed cores for callers that call them as C++ (native_controls_race.h). */
void forcesStopped(App* app)
{
    stopAll(app);
}

void forcesStoppedOrActuatorsOn(App* app)
{
    stopAllOr(app, true);
}

void forcesStoppedOrActuatorsOff(App* app)
{
    stopAllOr(app, false);
}

void forceCarFound(App* app)
{
    findForceCar(app);
}

void raceForcesStarted(App* app)
{
    startForces(app);
}

}  // namespace controls
}  // namespace nfs3hp
