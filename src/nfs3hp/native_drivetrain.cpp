#include "game_settings.h"
#include "native_aiplan.h"
#include "native_controls_race.h"
#include "native_drivetrain.h"
#include "native_frontend_simopponents.h"
#include "native_arena.h"
#include "port_sound_calls.h"
#include "native_racestart.h"
#include "native_vertices.h"
#include "crt.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

#include "race_float.h"

/* A car's engine, gears and its driver's inputs, as the car physics' full
 * step (0x4ad7a3) has them each frame: the pedals and the steering eased
 * towards what the driver asks (driverInputs), or worked out for a car the
 * computer drives (computerDriver); the gears changed -- by the driver, by
 * the automatic box (automaticGears), into reverse and out of it when the car
 * stands (autoReverse), the top gears barred where the handling says
 * (gearLimit) -- the engine's revs followed and its force at the wheels
 * worked out from the torque curve (engineForce, engineTorque), and the
 * wheels' grip on their surfaces (wheelGrip).
 * The game's code calls each function here by name.
 *
 * The car is the record at eax on entry; what these functions read of it, as
 * their code uses it: +0x1c its slice of the track, +0xa4 its speed's vector,
 * +0xe4 its spin, +0x134 its grip's scale, +0x154 its heading, +0x160 the
 * track's index into the surfaces' table, +0x164 the race's stage (0
 * racing), +0x1f0 its player, +0x200 its flags (1 a player's), +0x210..+0x218
 * the computer's steering, +0x220 its driver's record (+0x24 steering eased,
 * +0x2c brake eased, +0x48 its skill, +0x54 the drag's), +0x2c4 its state (3
 * finished), +0x2e4, +0x4ec its velocity (+0x4f4 ahead), +0x504 the throttle
 * asked, +0x505 the brake asked, +0x506 the gear asked, +0x507 reversing on
 * its own, +0x508 the throttle, +0x509 the brake, +0x50a the last gear,
 * +0x50b the gear (0 reverse, 1 neutral, 2 first...), +0x50c shifting down,
 * +0x50d the clutch slipping, +0x510 the frames of a gear change (a word),
 * +0x514 the wheelspin's count, +0x518 the steering asked, +0x51c the
 * steering, +0x520 the computer's pedal, +0x528 its handling, +0x544.. its
 * gears' ratios by speed (+0x54c by gear) and the torque's (+0x56c), +0x58c
 * its drag, +0x590 the engine's revs, +0x594 and +0x598 the revs' limiter,
 * +0x5a4 its wheels' speed, +0x5b0 its slip, +0x5c8..+0x5e4 the wheels' grip,
 * +0x5e8 the steering's, +0x5ec the brake's, +0x5f0 the throttle's (0 to 1).
 * Its handling (+0x528): +0x8 the gears' count, +0x10 a gear change's
 * frames, +0x14 and +0x34 the revs a frame by the gear asked, +0x94 the
 * gears' revs by speed, +0x114 the torque's curve (by 256 revs), +0x1c0 the
 * idle's revs, +0x1c4 the top revs, +0x1c8 the speed past which the air
 * drags harder, +0x1f0 and +0x210 the pedals' steps by how far down,
 * +0x240 and +0x244 the steering's steps, +0x24c the grip's growth with
 * speed, +0x250 the engine's braking, +0x29c its kind, +0x2a4..+0x2b8 the
 * computer's speed by the bend.
 *
 * Each is a typed function under a name of its own: it gives back what the game's code leaves in eax
 * and on the x87's stack, and its status word.  Other typed files' functions are called as C++
 *; the game's constants
 * (floats and doubles in its data, 0x53dc90 to 0x53dd48) are read where the code reads them, and
 * the revs' drop by gear among its own code (0x4a78b6) read there too.  The x87's operations are
 * fp's, in the game's order, a float kept where the game stores one. */
namespace nfs3hp
{
namespace drivetrain
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using App = nfs::App;
using i32 = std::int32_t;
using i16 = std::int16_t;

// Whether the race is under way, and its frames since the start (the start's countdown at 0x23c).
constexpr u32 kRaceUnderWay = 0x7d3680, kRaceFrames = 0x7d3684;
// The track's slices' count.
constexpr u32 kSliceCount = 0x5dd940;
// The computer's last bend, kept between frames.
constexpr u32 kComputerBend = 0x55ed84;
// The surfaces' grip, by what wheelSurface gives.
constexpr u32 kSurfaceGrip = 0x55ed30;
// The revs' drop by gear when the limiter cuts in (nfs3.exe 0x4a78b6).
constexpr i32 kRevsDrop[8] = {0x32, 0x32, 0x0a, 0x14, 0x32, 0x32, 0x32, 0x32};
// A vector's length and vectors scaled (0x4e06a0, 0x4e0050), the computer's speed at a slice (0x40e080), what a
// wheel is on (0x429b40) and the force feedback's kick (0x4714f0) are other files' (their headers), called as C++.

// A car's fields and its handling record's: see above.  The torque curve (kHandlingTorque): a float
// each 256 revs, 41 points.
constexpr u32 kCarSlice = 0x1c, kCarSpeedVector = 0xa4, kCarSpinVector = 0xe4, kCarGripScale = 0x134,
                kCarHeading = 0x154, kCarTrackKind = 0x160, kCarRaceStage = 0x164, kCarPlayer = 0x1f0,
                kCarFlags = 0x200, kCarComputerHeading = 0x210, kCarComputerBend = 0x214,
                kCarComputerSteering = 0x218, kCarDriver = 0x220, kCarState = 0x2c4,
                kCarThrottleOffState = 0x2e4, kCarVelocity = 0x4ec, kCarVelocityAhead = 0x4f4,
                kCarThrottleAsked = 0x504, kCarBrakeAsked = 0x505, kCarGearAsked = 0x506, kCarReversing = 0x507,
                kCarThrottle = 0x508, kCarBrake = 0x509, kCarLastGear = 0x50a, kCarGear = 0x50b,
                kCarShiftingDown = 0x50c, kCarClutchSlipping = 0x50d, kCarGearChangeFrames = 0x510,
                kCarWheelspin = 0x514, kCarSteeringAsked = 0x518, kCarSteering = 0x51c,
                kCarComputerPedal = 0x520, kCarHandling = 0x528, kCarRatiosBySpeed = 0x544,
                kCarRatiosByGear = 0x54c, kCarFirstGearRatio = 0x554, kCarTorqueRatios = 0x56c,
                kCarDrag = 0x58c, kCarRevs = 0x590, kCarLimiterOn = 0x594, kCarLimiterCutting = 0x598,
                kCarWheelSpeed = 0x5a4, kCarSlip = 0x5b0, kCarGripGrowth = 0x5c8, kCarWheelGrip = 0x5d8,
                kCarSteeringEased = 0x5e8, kCarBrakeEased = 0x5ec, kCarThrottleEased = 0x5f0;
constexpr u32 kHandlingGears = 8, kHandlingChangeFrames = 0x10, kHandlingDownSteps = 0x14,
                kHandlingDownStepsBraking = 0x34, kHandlingGearRevs = 0x94, kHandlingTorque = 0x114,
                kHandlingIdleRevs = 0x1c0, kHandlingTopRevs = 0x1c4, kHandlingDragSpeed = 0x1c8,
                kHandlingBrakeUp = 0x1f0, kHandlingBrakeDown = 0x210, kHandlingSteerAway = 0x240,
                kHandlingSteerBack = 0x244, kHandlingGripGrowth = 0x24c, kHandlingEngineBraking = 0x250,
                kHandlingKind = 0x29c, kHandlingBendSmall = 0x2a4, kHandlingBendMiddle = 0x2a8,
                kHandlingBendLarge = 0x2ac, kHandlingBendScales = 0x2b0;
// A driver's record: its steering and brake eased or at once, its skill.
constexpr u32 kDriverSteeringEased = 0x24, kDriverBrakeEased = 0x2c, kDriverSkill = 0x48, kDriverDrag = 0x54;
// A player's car (+0x200) and a car that finished (+0x2c4).
constexpr u32 kFlagPlayer = 1, kStateFinished = 3;
// The start's countdown, in frames.
constexpr i32 kCountdownFrames = 0x23c;
// The gears as +0x50b has them.
constexpr u32 kReverse = 0, kNeutral = 1, kFirstGear = 2;
// How near the idle the revs count as idling.
constexpr u32 kNearlyIdle = 0x32;
// The speed a car all but stands under, as bits: 0.5 as a float.
constexpr i32 kStandingSpeedBits = 0x3f000000;
// What the automatic box compares as bits: 0.9, 0.1 and 0.05 as floats.
constexpr i32 kThrottleNearlyFullBits = 0x3f666666, kSlipSomeBits = 0x3dcccccd, kSlipSmallBits = 0x3d4ccccd;
constexpr double kSlipSmallDouble = 0.05;  // [0x53dcac]

u16 half(App* app, u32 a) { return app->getMemory<u16>(a); }
void putHalf(App* app, u32 a, u16 v) { app->getMemory<u16>(a) = v; }
nfs::Extended f32(App* app, u32 a) { return nfs::Extended(app->getMemory<float>(a)); }
nfs::Extended f64(App* app, u32 a) { return nfs::Extended(app->getMemory<double>(a)); }
nfs::Extended i32At(App* app, u32 a) { return nfs::Extended(nfs::s32(at(app, a))); }

u32 floatBits(float f)
{
    u32 bits;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

nfs::Extended floatAt(u32 bits)
{
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return nfs::Extended(f);
}

/* fcom's answers (fp::compare's status word: c0 0x100, c2 0x400, c3 0x4000): a over b, not so for
 * a NaN; a below b, so for a NaN. */
bool compareAbove(const nfs::Extended& a, const nfs::Extended& b)
{
    return (fp::compare(a, b) & 0x4100) == 0;
}

bool compareBelow(const nfs::Extended& a, const nfs::Extended& b)
{
    return (fp::compare(a, b) & 0x0100) != 0;
}

/* An x87 fabs in the game's two steps: only a value under 0 is negated, so never a NaN, and the
 * rest is kept to the bit. */
float sizeOf(float value)
{
    return 0.0 > nfs::Extended(value) ? float(-nfs::Extended(value)) : value;
}

/* An int's size as the game's code has it: the lowest int stays itself. */
u32 magnitude(u32 value)
{
    return i32(value) < 0 ? 0u - value : value;
}

void putFloat(App* app, u32 a, float f) { app->getMemory<float>(a) = f; }

/* The length of the vector at `vector` (vertices', 0x4e06a0). */
nfs::Extended vectorLength(App* app, u32 vector)
{
    return nfs::Extended(vertices::vectorLength(app, vector));
}

/* __CHP: the value to an integer, towards 0, as a whole value. */
nfs::Extended chop(App*, const nfs::Extended& value)
{
    return fp::chop(value);
}

/* The track's heading at the slice (simopponents's, 0x49fee0). */
u32 sliceHeading(App* app, u32 slice)
{
    return frontend::simopponents::sliceHeading(app, slice);
}

/* The computer's speed at the slice (aiplan's, 0x40e080). */
nfs::Extended sliceSpeed(App* app, u32 slice)
{
    const float speed = aiplan::targetSpeed(app, slice);
    return nfs::Extended(speed);
}

/* Whether the car's velocity's length, as its sign has it, is under 0.5, as bits: a NaN's sign
 * decides.  The vector's length asked twice as the game's code does. */
bool isStanding(App* app, u32 car)
{
    const nfs::Extended first = vectorLength(app, car + kCarVelocity);
    const bool negative = compareAbove(0.0, first);
    const nfs::Extended second = vectorLength(app, car + kCarVelocity);
    return i32(floatBits(float(negative ? -second : second))) < kStandingSpeedBits;
}

/* Whether the car is not a player's that finished. */
bool notFinished(App* app, u32 car)
{
    return (byte(app, car + kCarFlags) & kFlagPlayer) == 0 || at(app, car + kCarState) != kStateFinished;
}

/* Whether the car's player has the automatic box. */
bool hasAutomaticBox(App* app, u32 car)
{
    return gameSettings(app).entryAt(at(app, car + kCarPlayer) * 0x6c).transmission == 1;
}

/* 0x4e0050 (vertices') on one vector, in place: scaled by the float of those bits. */
void scaleVector(App* app, u32 vector, u32 factorBits)
{
    float factor;
    std::memcpy(&factor, &factorBits, sizeof factor);
    vertices::scaleVectorsBy(app, 1, vector, factor, vector);
}

/* snd::carKnock, the gear's clunk: the pan (split screen's sides) and 0 on the stack, ecx and ebx
 * 0, kind 0xd, slot -1.  Every register but eax kept, as the callers' frames do. */
u32 knockGear(App* app, u32 pan)
{
    return u32(port::sources::knockPlayed(app, -1, 0xd, 0, 0, 0, pan));
}

}  // namespace

/* The inputs of car when the computer drives it (another's, or the player's when the game drives
 * for him).  Its steering ([+0x218], the asked +0x504 - +0x505 + 0x100, by 0x20 a frame at most)
 * and the speed it aims at: the computer's speed of the slice 7 ahead (back, when the race runs
 * backwards; 0x40e080) by the bend's scale -- the bend [kComputerBend] the track's heading 10
 * slices on or back (0x49fee0) less the car's, eased with +0x214 seven to one, against the
 * handling's +0x2a4, +0x2a8, +0x2ac.  The pedal [+0x520] (0x100 the middle) pushed towards the
 * speed, held at the revs the speed gives in between; to the throttle (+0x508) over 0xff, else to
 * the brake (+0x509).  The speed's gap compares as bits as the game's
 * does, a NaN's sign deciding; the x87's status word left as its compare leaves it. */
void driveByComputer(App* app, u32 car)
{
    constexpr i32 kLookAhead = 7, kBendLookAhead = 10;
    constexpr i32 kOneBits = 0x3f800000;
    constexpr i32 kFullTurn = 0x400, kHalfTurn = 0x200, kQuarterTurn = 0x100;
    constexpr i32 kPedalMiddle = 0x100, kSteeringStep = 0x20;
    constexpr float kUnderSpeedScale = 0.5f;  // [0x53dc90]
    constexpr float kOverSpeedScale = 0.67f;  // [0x53dc94]
    constexpr float kHeldScale = 256.0f;  // [0x53dc98]
    const u32 handling = at(app, car + kCarHandling);
    const i32 slices = i32(at(app, kSliceCount));
    const i32 slice = i32(at(app, car + kCarSlice));
    const u32 heading = at(app, car + kCarHeading);
    const i32 lookAhead = gameSettings(app).backwards != 0 ? -kLookAhead : kLookAhead;

    // The steering asked.
    i32 steering = i32(u32(byte(app, car + kCarThrottleAsked)) + 0x100 - u32(byte(app, car + kCarBrakeAsked)));

    // How far the car's heading is from the computer's line, both ways round.
    i32 off = i32(magnitude(heading - at(app, car + kCarComputerHeading)));
    const i32 otherWay = i32(u32(kFullTurn) - u32(off));
    if (otherWay < off)
        off = otherWay;

    // The track's heading 10 slices back when it faces the wrong way, else 10 on, wrapped round.
    i32 headingSlice;
    if (off > kQuarterTurn)
    {
        headingSlice = i32(u32(slice) - kBendLookAhead);
        if (headingSlice < 0)
            headingSlice = i32(u32(slices) + u32(headingSlice));
    }
    else
    {
        headingSlice = i32(u32(slice) + kBendLookAhead);
        if (headingSlice >= slices)
            headingSlice = i32(u32(headingSlice) - u32(slices));
    }
    const u32 trackHeading = sliceHeading(app, u32(headingSlice));

    // The bend, half a turn either way, eased.
    i32 bend = i32(trackHeading - heading);
    if (bend > kHalfTurn)
        bend = i32(u32(bend) - kFullTurn);
    else if (bend < -kHalfTurn)
        bend = i32(u32(bend) + kFullTurn);
    bend = i32(at(app, car + kCarComputerBend) * 7 + u32(bend)) / 8;
    put(app, kComputerBend, u32(bend));
    put(app, car + kCarComputerBend, u32(bend));

    // The bend's scale of the speed.
    u32 scale = u32(kOneBits);
    const i32 bendSize = i32(magnitude(u32(bend)));
    if (bendSize > i32(at(app, handling + kHandlingBendSmall)))
    {
        if (bendSize < i32(at(app, handling + kHandlingBendMiddle)))
            scale = at(app, handling + kHandlingBendScales);
        else if (bendSize < i32(at(app, handling + kHandlingBendLarge)))
            scale = at(app, handling + kHandlingBendScales + 4);
        else
            scale = at(app, handling + kHandlingBendScales + 8);
    }

    // The slice 7 ahead (or back), wrapped round: its speed.
    i32 speedSlice = i32(u32(slice) + u32(lookAhead));
    if (lookAhead >= 0)
    {
        if (speedSlice >= slices)
            speedSlice = i32(u32(speedSlice) - u32(slices));
    }
    else if (speedSlice < 0)
    {
        speedSlice = i32(u32(slices) + u32(speedSlice));
    }
    float target = float(sliceSpeed(app, u32(speedSlice)));
    target = float(fp::mul(nfs::Extended(target), floatAt(scale)));
    const float gap = float(fp::sub(nfs::Extended(target), f32(app, car + kCarVelocityAhead)));
    const i32 gapBits = i32(floatBits(gap));

    // The steering eased: 0x20 a frame at most.
    const i32 lastSteering = i32(at(app, car + kCarComputerSteering));
    if (steering > lastSteering)
    {
        const i32 most = i32(u32(lastSteering) + kSteeringStep);
        if (!(most > steering))
            steering = most;
    }
    else if (steering < lastSteering)
    {
        const i32 most = i32(u32(lastSteering) - kSteeringStep);
        if (most > steering)
            steering = most;
    }
    put(app, car + kCarComputerSteering, u32(steering));

    // The pedal back to the middle when it is the wrong way round.
    const bool overSpeed = compareAbove(0.0, nfs::Extended(gap));
    bool middle = false;
    if (overSpeed && i32(at(app, car + kCarComputerPedal)) > kPedalMiddle)
    {
        put(app, car + kCarComputerPedal, kPedalMiddle);
        middle = true;
    }
    if (!middle && gapBits > kOneBits && i32(at(app, car + kCarComputerPedal)) < kPedalMiddle)
        put(app, car + kCarComputerPedal, kPedalMiddle);

    // Its step: down on it under the speed, off it over, else held where the revs the speed gives
    // in the gear are.
    i32 step = 0;
    if (gapBits > kOneBits)
    {
        const i32 pushed = i32(u32(fp::toInteger<i32>(fp::mul(nfs::Extended(gap), nfs::Extended(kUnderSpeedScale)))) + 4);
        step = pushed > 0x10 ? 0x10 : pushed;
    }
    else if (overSpeed)
    {
        const i32 eased = i32(u32(fp::toInteger<i32>(fp::mul(nfs::Extended(gap), nfs::Extended(kOverSpeedScale)))) - 8);
        step = eased > -0x18 ? eased : -0x18;
    }
    else
    {
        const u32 ratio = u32(byte(app, car + kCarGear)) * 4 + handling + kHandlingGearRevs;
        const i32 revs = fp::toInteger<i32>(fp::mul(f32(app, car + kCarVelocityAhead), f32(app, ratio)));
        const i32 idle = i32(at(app, handling + kHandlingIdleRevs));
        float held = 0.0f;
        if (i32(at(app, car + kCarRevs)) > idle)
        {
            const i32 range = i32(at(app, handling + kHandlingTopRevs) - u32(idle));
            const i32 over = i32(u32(revs) - u32(idle));
            held = float(nfs::Extended(i32(std::int64_t(over) / range)));
        }
        put(app, car + kCarComputerPedal,
            u32(fp::toInteger<i32>(fp::mul(nfs::Extended(held), nfs::Extended(kHeldScale)))) + kPedalMiddle);
    }

    // The step taken (none held), as far as the steering asked lets it, 0 at least.
    i32 pedal = i32(at(app, car + kCarComputerPedal) + u32(step));
    if (pedal > steering)
        pedal = steering;
    if (pedal <= 0)
        pedal = 0;
    put(app, car + kCarComputerPedal, u32(pedal));

    // To the throttle over the middle, else to the brake.
    if (pedal >= 0xff)
    {
        const i32 throttle = pedal - kPedalMiddle;
        putByte(app, car + kCarThrottle, u8(throttle < 0 ? 0 : throttle));
        putByte(app, car + kCarBrake, 0);
    }
    else
    {
        putByte(app, car + kCarThrottle, 0);
        putByte(app, car + kCarBrake, u8(0xff - pedal));
    }
}

constexpr float kRevsToCurve = 0.00390625f;  // [0x53dc9c]; a curve point per rev
constexpr float kLastCurvePoint = 40.0f;

/* The engine's torque at `revs`: the curve between the two points either side, or the point
 * itself on one.  The line through the two points is worked out and then read at the position,
 * as the game does: this is not the same number as the two points' mix, in the last bits. */
float torqueAt(App* app, u32 car, i32 revs)
{
    float position = float(fp::mul(nfs::Extended(revs), nfs::Extended(kRevsToCurve)));
    if (position > kLastCurvePoint)
        position = kLastCurvePoint;
    else if (position < 0.0f)
        position = 0.0f;
    const u32 curve = at(app, car + kCarHandling) + kHandlingTorque;
    const auto point = [&](i32 index) { return app->getMemory<float>(curve + u32(index) * 4); };
    const float below = float(std::floor(position));
    const i32 index = i32(below);
    if (position == below)
        return point(index);
    const float low = point(index);
    const float slope = float(fp::sub(nfs::Extended(point(index + 1)), nfs::Extended(low)));
    const float start = float(fp::sub(nfs::Extended(low), fp::mul(nfs::Extended(index), nfs::Extended(slope))));
    return float(fp::add(fp::mul(nfs::Extended(slope), nfs::Extended(position)), nfs::Extended(start)));
}

/* The automatic box of car, in a forward gear: up a gear (+0x50c cleared) past seven eighths of
 * the top revs while the gear above is not the last but one (the last too, when the top gear's
 * revs at the handling's +0x1c8 are over the top), down two or one (+0x50c set) below half the
 * revs or five sixths with the slip under 0.05 -- with the throttle under 0.9 and the revs under
 * the top, only down one, and with the slip under 0.1.  The gear changed: the last kept at +0x50a,
 * the change's frames from the handling, and its clunk played for the player at this machine (each
 * car on split screen).  Returns what the game's code leaves in eax, which nothing reads.
 * The x87's status word left as its compares leave it.  The slip and the throttle compare as bits
 * as the game's do, a NaN's sign deciding. */
u32 shiftAutomatically(App* app, u32 car)
{
    const u32 handling = at(app, car + kCarHandling);
    const i32 top = i32(at(app, handling + kHandlingTopRevs));
    const i32 halfTop = top / 2;
    const i32 fiveSixths = i32(u32(top) - u32(top / 6));
    const i32 sevenEighths = i32(u32(top) - u32(top / 8));
    const u32 gear = byte(app, car + kCarGear);
    if (gear < kFirstGear)
        return car;

    // The slip, either way.  Only a value under 0 is negated: never a NaN.
    u32 slip = at(app, car + kCarSlip);
    if (compareAbove(0.0, f32(app, car + kCarSlip)))
        slip = floatBits(float(-f32(app, car + kCarSlip)));
    const bool slipSmall = i32(slip) < kSlipSmallBits;

    // The clunk's pan: split screen's sides.
    const u32 pan = gameSettings(app).playMode == 1 ? (at(app, car + kCarPlayer) != 0 ? 0xc000 : 0x3fff) : 0;

    // The top gear's revs at the speed where the air drags harder: over the top, the top gear is used.
    const u32 gears = at(app, handling + kHandlingGears);
    const nfs::Extended topGearSpeed =
        fp::mul(i32At(app, handling + kHandlingTopRevs), f32(app, gears * 4 + car + kCarRatiosBySpeed));
    const bool useTopGear = compareAbove(topGearSpeed, f32(app, handling + kHandlingDragSpeed));
    const i32 lastToShiftFrom = i32(gears - 1 - (useTopGear ? 1 : 0));

    // The gears up one, down one and down two, where there are.
    const u32 oneUp = i32(gear) < lastToShiftFrom ? gear + 1 : gear;
    const u32 oneDown = gear > kFirstGear ? gear - 1 : gear;
    const u32 twoDown = gear > kFirstGear + 1 ? gear - 2 : gear;

    // The revs at the wheels' speed in a gear.
    const auto revsIn = [&](u32 inGear) {
        return fp::toInteger<i32>(
            fp::mul(f32(app, car + kCarWheelSpeed), f32(app, inGear * 4 + handling + kHandlingGearRevs)));
    };
    const i32 revs = revsIn(gear);
    const i32 revsOneDown = revsIn(oneDown);
    const i32 revsTwoDown = revsIn(twoDown);

    const auto change = [&](u32 to, u8 down) -> u32 {
        putByte(app, car + kCarShiftingDown, down);
        putByte(app, car + kCarLastGear, u8(gear));
        putByte(app, car + kCarGear, u8(to));
        putHalf(app, car + kCarGearChangeFrames, half(app, handling + kHandlingChangeFrames));
        if (i32(gameSettings(app).playMode) >= 2)
        {
            const u32 player = at(app, car + kCarPlayer);
            if (player != gameSettings(app).localPlayer)
                return player;
        }
        return knockGear(app, pan);
    };

    const u32 revsAbove = revs < 0 ? 0u - u32(revs) : u32(revs);
    const bool hard = i32(at(app, car + kCarThrottleEased)) > kThrottleNearlyFullBits || i32(revsAbove) > top;
    if (!hard)
    {
        // Light on the throttle, under the top revs: only down one.
        const bool down = (halfTop > revsOneDown && oneDown == kFirstGear)
                          || (revsOneDown < fiveSixths && oneDown > kFirstGear && i32(slip) < kSlipSomeBits);
        if (!down)
            return u32(revsOneDown);
        return gear == oneDown ? gear : change(oneDown, 1);
    }
    // Up a gear: oneUp is the gear above here.
    if (revs > sevenEighths && i32(gear) < lastToShiftFrom)
        return change(oneUp, 0);
    // Down two.
    if (slipSmall
        && ((halfTop > revsTwoDown && twoDown == kFirstGear) || (revsTwoDown < fiveSixths && twoDown > kFirstGear))
        && gear != twoDown)
        return change(twoDown, 1);
    // Down one.  A NaN's slip counts as below 0.05 in the first compare, as bits in the second.
    const bool toFirst = halfTop > revsOneDown && oneDown == kFirstGear
                         && compareBelow(floatAt(slip), nfs::Extended(kSlipSmallDouble));
    if (!toFirst && !(revsOneDown < fiveSixths && oneDown > kFirstGear && slipSmall))
        return u32(revsOneDown);
    return gear == oneDown ? gear : change(oneDown, 1);
}

/* What gearLimit's bar compares with the car's speed: the top revs in the first forward gear's ratio. */
nfs::Extended firstGearTopSpeed(App* app, u32 car)
{
    return fp::mul(i32At(app, at(app, car + kCarHandling) + kHandlingTopRevs), f32(app, car + kCarFirstGearRatio));
}

/* Car with a manual box kept out of its fifth gear and over (to the fourth, the third the last)
 * while the top revs in the first forward gear are over its speed.  A float compare, as the x87's:
 * neither answers "above" for a NaN. */
void barTopGears(App* app, u32 car)
{
    if (firstGearTopSpeed(app, car) > f32(app, car + kCarVelocityAhead) && byte(app, car + kCarGear) > 4)
    {
        putByte(app, car + kCarGear, 4);
        putByte(app, car + kCarLastGear, 3);
    }
}

/* The car's gear asked, when it all but stands (its velocity's length under 0.5), as its driver's
 * pedals say. */
void askGearStanding(App* app, u32 car)
{
    const auto asked = [&](u8 gear) {
        putByte(app, car + kCarGearAsked, gear);
        putByte(app, car + kCarReversing, 0);
    };
    const u32 gear = byte(app, car + kCarGear);
    const u32 throttleAsked = byte(app, car + kCarThrottleAsked);
    const bool throttleOff = byte(app, car + kCarThrottle) == 0;

    // The brake held, the throttle off, in first or neutral: into reverse.
    bool standing = isStanding(app, car);
    if (standing && byte(app, car + kCarBrakeAsked) > 0x80 && throttleOff && (gear == kFirstGear || gear == kNeutral)
        && notFinished(app, car) && byte(app, car + kCarReversing) == 0)
    {
        putByte(app, car + kCarGearAsked, kReverse);
        putByte(app, car + kCarReversing, 1);
        return;
    }
    // The throttle in reverse (its brake's pedal, swapped) or in neutral: into first.
    standing = isStanding(app, car);
    if (standing && ((throttleAsked > 0x80 && gear == kReverse) || (throttleAsked != 0 && gear == kNeutral))
        && throttleOff
        && ((gear == kReverse && byte(app, car + kCarReversing) != 0)
            || (gear == kNeutral && byte(app, car + kCarReversing) == 0)))
    {
        asked(u8(kFirstGear));
        return;
    }
    // The throttle in neutral with the automatic box: into first.
    if (throttleAsked != 0 && gear == kNeutral && throttleOff && hasAutomaticBox(app, car))
    {
        asked(u8(kFirstGear));
        return;
    }
    // Off both in reverse or first, at idle: into neutral, at rest.
    standing = isStanding(app, car);
    const u32 handling = at(app, car + kCarHandling);
    if (standing && throttleOff && byte(app, car + kCarReversing) == 0 && throttleAsked < 8
        && (gear == kReverse || gear == kFirstGear)
        && i32(at(app, handling + kHandlingIdleRevs) + kNearlyIdle) > i32(at(app, car + kCarRevs)))
    {
        asked(u8(kNeutral));
        putByte(app, car + kCarBrake, 0xff);
        put(app, car + kCarVelocity, 0);
        put(app, car + kCarVelocity + 4, 0);
        put(app, car + kCarVelocity + 8, 0);
    }
}

/* Car put into reverse, and out of it, as its driver's pedals say when it all but stands: a
 * player's car with the automatic box, once the race is under way and the countdown over -- else
 * nothing (+0x507 cleared).  Reversing on its own, its pedals swapped.  Gives +0x507.  The x87's
 * status word left as its compares leave it. */
u32 reverseOnItsOwn(App* app, u32 car)
{
    if (!hasAutomaticBox(app, car) || !notFinished(app, car) || at(app, kRaceUnderWay) == 0
        || i32(at(app, kRaceFrames)) < kCountdownFrames)
    {
        putByte(app, car + kCarReversing, 0);
        return 0;
    }
    if (byte(app, car + kCarGear) != kReverse)
        putByte(app, car + kCarReversing, 0);
    if (byte(app, car + kCarGearAsked) != byte(app, car + kCarGear))
        putByte(app, car + kCarReversing, 0);
    else
        askGearStanding(app, car);
    // Reversing on its own: the throttle's pedal brakes, the brake's drives.
    if (byte(app, car + kCarReversing) != 0 && byte(app, car + kCarGear) == kReverse)
    {
        const u8 throttleAsked = byte(app, car + kCarThrottleAsked), brakeAsked = byte(app, car + kCarBrakeAsked);
        putByte(app, car + kCarBrakeAsked, throttleAsked);
        putByte(app, car + kCarThrottleAsked, brakeAsked);
    }
    return byte(app, car + kCarReversing);
}

/* A number moved towards a target: by the difference at most `step`, the sign of the difference.
 * What the two moves of the eased pedals and the steering have in common. */
i32 stepTowards(i32 difference, i32 stepUp, i32 stepDown)
{
    if (difference >= 0)
        return stepUp > difference ? difference : stepUp;
    const i32 away = i32(0u - u32(difference));
    return i32(0u - u32(stepDown > away ? away : stepDown));
}

/* The throttle (+0x508) eased towards what is asked (+0x504) by 16 a frame (down, more with its
 * driver's skill, in a single race), the brake (+0x509) towards +0x505 by the handling's steps
 * (+0x1f0 up, +0x210 down, by how far down it is, by 32) or at once.  The skill compares as bits
 * as the game's does. */
void easePedals(App* app, u32 car)
{
    constexpr i32 kThrottleStep = 0x10;
    constexpr i32 kSkillOneBits = 0x3f800000;
    constexpr float kSkillAdd = -1.0f;  // [0x53dcb4]
    constexpr float kSkillScale = 6e+01f;  // [0x53dcb8]
    const u32 driver = at(app, car + kCarDriver);
    i32 throttleDown = kThrottleStep;
    if (i32(placeAt<u32>(app, driver + kDriverSkill)) > kSkillOneBits && i32(gameSettings(app).playMode) <= 1
        && gameSettings(app).raceType != 1 && gameSettings(app).raceType != 2)
    {
        const i32 more = fp::toInteger<i32>(fp::mul(fp::add(nfs::Extended(placeAt<float>(app, driver + kDriverSkill)), nfs::Extended(kSkillAdd)), nfs::Extended(kSkillScale)));
        throttleDown = u8(u32(kThrottleStep) + u32(more));
    }
    const u8 throttle = byte(app, car + kCarThrottle);
    putByte(app, car + kCarThrottle,
            u8(throttle + stepTowards(i32(byte(app, car + kCarThrottleAsked)) - i32(throttle), kThrottleStep, throttleDown)));

    if (placeAt<u32>(app, driver + kDriverBrakeEased) == 0)
    {
        putByte(app, car + kCarBrake, byte(app, car + kCarBrakeAsked));
        return;
    }
    const u32 brake = byte(app, car + kCarBrake);
    const u32 steps = at(app, car + kCarHandling) + (brake >> 5) * 4;
    const i32 difference = i32(byte(app, car + kCarBrakeAsked)) - i32(brake);
    const i32 step = fp::toInteger<i32>(f32(app, steps + (difference >= 0 ? kHandlingBrakeUp : kHandlingBrakeDown)));
    putByte(app, car + kCarBrake, u8(brake + stepTowards(difference, step, step)));
}

/* The gear asked (+0x506; first until the countdown is over, with the automatic box) put in: by
 * the automatic box, into reverse or neutral as asked, or forward into the gear the speed gives --
 * the clunk played, +0x50c whether it went down, the force feedback's kick (0x4714f0) with a
 * manual one. */
void putGearIn(App* app, u32 car, u32 pan)
{
    const bool automatic = hasAutomaticBox(app, car);
    if (automatic && i32(at(app, kRaceFrames)) < kCountdownFrames)
        putByte(app, car + kCarGearAsked, u8(kFirstGear));
    const u8 asked = byte(app, car + kCarGearAsked);
    const u8 gear = byte(app, car + kCarGear);
    if (asked == gear)
        return;
    const u32 handling = at(app, car + kCarHandling);
    // The clunk for the player at this machine, or each on split screen.
    const auto knock = [&] {
        if (at(app, car + kCarPlayer) == gameSettings(app).localPlayer || gameSettings(app).playMode == 1)
            knockGear(app, pan);
    };
    const auto changeFrames = [&] { putHalf(app, car + kCarGearChangeFrames, half(app, handling + kHandlingChangeFrames)); };
    if (!automatic)
    {
        // The manual box: the gear asked, down or up, and the wheel's kick.
        knock();
        putByte(app, car + kCarShiftingDown, gear > asked && asked > kNeutral ? 1 : 0);
        putByte(app, car + kCarLastGear, gear);
        putByte(app, car + kCarGear, asked);
        changeFrames();
        controls::gearKick(app, car);
        return;
    }
    if (asked < kFirstGear)
    {
        // Into reverse or neutral, as asked.
        knock();
        putByte(app, car + kCarShiftingDown, 0);
        putByte(app, car + kCarLastGear, gear);
        putByte(app, car + kCarGear, asked);
        changeFrames();
    }
    else if (asked == kFirstGear && gear < kFirstGear)
    {
        // Out of reverse or neutral: into the highest gear whose revs at the top are past the speed.
        knock();
        putByte(app, car + kCarLastGear, gear);
        u32 chosen = kFirstGear;
        for (u32 inGear = kFirstGear; i32(inGear) < i32(at(app, handling + kHandlingGears)); ++inGear)
        {
            const nfs::Extended topSpeed =
                fp::mul(i32At(app, handling + kHandlingTopRevs), f32(app, inGear * 4 + car + kCarRatiosByGear));
            if (compareBelow(topSpeed, f32(app, car + kCarVelocityAhead)))
                chosen = inGear;
        }
        putByte(app, car + kCarShiftingDown, 0);
        putByte(app, car + kCarGear, u8(chosen));
        changeFrames();
    }
}

/* The steering (+0x51c) eased towards what is asked (+0x518) by the handling's steps (+0x240 away,
 * +0x244 back to the middle, when the two are either side of it) or at once. */
void easeSteering(App* app, u32 car)
{
    const u32 asked = at(app, car + kCarSteeringAsked);
    const u32 steering = at(app, car + kCarSteering);
    if (placeAt<u32>(app, at(app, car + kCarDriver) + kDriverSteeringEased) == 0)
    {
        put(app, car + kCarSteering, asked);
        return;
    }
    const u32 handling = at(app, car + kCarHandling);
    const bool back = (i32(asked) >= 0 && i32(steering) < 0) || (i32(asked) <= 0 && i32(steering) > 0);
    const i32 difference = i32(back ? 0u - steering : asked - steering);
    const i32 step = fp::toInteger<i32>(f32(app, handling + (back ? kHandlingSteerBack : kHandlingSteerAway)));
    put(app, car + kCarSteering, steering + u32(stepTowards(difference, step, step)));
}

/* A pedal's byte by 255, 1 at most, to its field.  The x87's status word left as the compare does. */
void pedalRatio(App* app, u32 car, u32 pedal, u32 ratio)
{
    constexpr float kPedalScale = 255.0f;  // [0x53dcbc]
    const nfs::Extended value = fp::div(nfs::Extended(byte(app, car + pedal)), nfs::Extended(kPedalScale));
    // Through a double, as the code stores it.
    putFloat(app, car + ratio, float(double(compareAbove(1.0, value) ? value : nfs::Extended(1.0))));
}

/* The inputs of car, each frame.  Into reverse and out (reverseOnItsOwn) first.  A player's car
 * that finished: let go, in neutral, slowing (its speed and spin by 0.98, 0x4e0050) while racing.
 * The computer's car, or the player's driven for him: computerDriver.  Else its pedals eased; a
 * gear change's frames counted down; the gear asked put in; the steering eased.  The throttle,
 * brake and steering to 0..1 at +0x5f0, +0x5ec and +0x5e8. */
void readInputs(App* app, u32 car)
{
    constexpr u32 kSlowing = 0x3f7ae148;  // 0.98, as bits
    constexpr float kSteeringScale = 0.0078125f;  // [0x53dcc0]
    const u32 pan = gameSettings(app).playMode == 1 ? (at(app, car + kCarPlayer) != 0 ? 0xc000 : 0x3fff) : 0;
    reverseOnItsOwn(app, car);
    if (!notFinished(app, car))
    {
        // Finished: let go, in neutral, slowing.
        put(app, car + kCarSteering, 0);
        putByte(app, car + kCarThrottle, 0);
        putByte(app, car + kCarShiftingDown, 0);
        putByte(app, car + kCarThrottleAsked, 0);
        putByte(app, car + kCarGearAsked, u8(kNeutral));
        putByte(app, car + kCarGear, u8(kNeutral));
        putByte(app, car + kCarClutchSlipping, 1);
        putByte(app, car + kCarBrake, 0xff);
        /* A gear change under way ends here.  The game leaves its frames, which only a car still racing
         * counts down: crossing the line in the middle of a change, the engine took it for a change up
         * that never ends, its revs climbing to the top and staying there (engineRunsFree).  In neutral
         * the revs move nothing but the sound, the gauges and the vibration, so a PC in the same race
         * still agrees. */
        putHalf(app, car + kCarGearChangeFrames, 0);
        if (half(app, car + kCarRaceStage) == 0)
            for (const u32 vector : {kCarSpeedVector, kCarSpinVector})
                scaleVector(app, car + vector, kSlowing);
    }
    else
    {
        if (gameSettings(app).raceOptionComputerDrives != 0 || gameSettings(app).raceOptionLaneVotes != 0)
        {
            driveByComputer(app, car);
        }
        else
        {
            easePedals(app, car);
        }
        // A gear change's frames counted down.
        if (i16(half(app, car + kCarGearChangeFrames)) > 0)
            putHalf(app, car + kCarGearChangeFrames, u16(half(app, car + kCarGearChangeFrames) - 1));
        if (at(app, kRaceUnderWay) != 0)
            putGearIn(app, car, pan);
        easeSteering(app, car);
    }
    // Before the race the brake held; out of a state 2 no throttle.
    if (at(app, kRaceUnderWay) == 0)
        putByte(app, car + kCarBrake, 0xff);
    if (at(app, car + kCarThrottleOffState) == 2)
        putByte(app, car + kCarThrottle, 0);
    pedalRatio(app, car, kCarThrottle, kCarThrottleEased);
    pedalRatio(app, car, kCarBrake, kCarBrakeEased);
    // The steering's, by 128 (the steering one more).
    const u32 steering = at(app, car + kCarSteering) + 1;
    const u32 size = i32(steering) < 0 ? 0u - steering : steering;
    putFloat(app, car + kCarSteeringEased, float(fp::mul(nfs::Extended(i32(size)), nfs::Extended(kSteeringScale))));
}

/* The grip of car's wheels: its scale (+0x134, 0.75 to 1) at each, by the surface each is on
 * (wheelSurface, kSurfaceGrip's) as the track's kind (+0x160) has it, 1.41 times as a simulation's;
 * and the grip growing with the speed past 10 (+0x5c8..+0x5d4, the handling's +0x24c, 1.41 times
 * as a simulation's, the back wheels' 1.5 times), else as the handling has it.  The x87's status word left as its compare leaves it.  The scale and the speed
 * compare as bits as the game's do, a NaN's sign deciding. */
void setWheelGrip(App* app, u32 car)
{
    constexpr u32 kOne = 0x3f800000, kThreeQuarters = 0x3f400000, kTen = 0x41200000;
    constexpr u32 kDoubleKind2First = 0x53dcd4, kDoubleKind2Second = 0x53dcdc, kDoubleKind1First = 0x53dce4,
                  kDoubleKind1Second = 0x53dcec;
    constexpr float kKindOtherScale = 0.25f;  // [0x53dcf4]
    constexpr float kSimulationGrip = 1.41f;  // [0x53dcf8]
    constexpr float kSimulationGrowth = 1.41f;  // [0x53dcfc]
    constexpr float kBackWheelsGrowth = 1.5f;  // [0x53dd00]
    constexpr float kSimulationBaseGrowth = 1.41f;  // [0x53dd04]
    u32 scale = at(app, car + kCarGripScale);
    if (i32(scale) > i32(kOne))
        scale = kOne;
    else if (i32(scale) < i32(kThreeQuarters))
        scale = kThreeQuarters;
    for (const u32 field : {kCarWheelGrip, kCarWheelGrip + 4, kCarWheelGrip + 0xc, kCarWheelGrip + 8})
        put(app, car + field, scale);

    // Each wheel by its surface.
    for (u32 wheel = 0; wheel < 4; ++wheel)
    {
        const u32 surface = racestart::wheelSurfaceOf(app, car, wheel);
        const u32 surfaceGrip = surface * 4 + kSurfaceGrip;
        const u32 grip = wheel * 4 + car + kCarWheelGrip;
        const u32 kind = at(app, car + kCarTrackKind);
        if (kind == 2 || kind == 1)
        {
            const u32 first = kind == 2 ? kDoubleKind2First : kDoubleKind1First;
            const u32 second = kind == 2 ? kDoubleKind2Second : kDoubleKind1Second;
            const nfs::Extended scaled =
                fp::mul(fp::mul(fp::mul(f32(app, surfaceGrip), floatAt(scale)), f64(app, first)), f64(app, second));
            putFloat(app, grip, float(double(fp::add(scaled, f32(app, grip)))));  // through a double, as the code stores it
        }
        else
        {
            const nfs::Extended scaled = fp::mul(fp::mul(f32(app, surfaceGrip), floatAt(scale)), nfs::Extended(kKindOtherScale));
            putFloat(app, grip, float(fp::add(scaled, f32(app, grip))));
        }
        putFloat(app, grip, float(fp::mul(f32(app, surfaceGrip), f32(app, grip))));
        if (gameSettings(app).raceOptionSimulation != 0 || (std::uint8_t(gameSettings(app).raceFlags) & 1) != 0)
            putFloat(app, grip, float(fp::mul(f32(app, grip), nfs::Extended(kSimulationGrip))));
    }

    // The grip with the speed, either way.  Only a value under 0 is negated: never a NaN.
    u32 speed = at(app, car + kCarVelocityAhead);
    if (compareAbove(0.0, f32(app, car + kCarVelocityAhead)))
        speed = floatBits(float(-f32(app, car + kCarVelocityAhead)));
    const u32 handling = at(app, car + kCarHandling);
    // 1 + the speed by a growth, to a wheel's field.
    const auto grow = [&](u32 field, float growth) {
        putFloat(app, car + field, float(fp::add(fp::mul(f32(app, car + kCarVelocityAhead), nfs::Extended(growth)), 1.0)));
    };
    // A field copied to another, through the x87.
    const auto copy = [&](u32 from, u32 to) { putFloat(app, car + to, float(f32(app, car + from))); };
    const auto sameAllRound = [&] {
        copy(kCarGripGrowth, kCarGripGrowth + 8);
        copy(kCarGripGrowth + 8, kCarGripGrowth + 0xc);
        copy(kCarGripGrowth + 0xc, kCarGripGrowth + 4);
    };
    if (i32(speed) > i32(kTen))
    {
        float growth = app->getMemory<float>(handling + kHandlingGripGrowth);
        if (gameSettings(app).raceOptionSimulation != 0)
            growth = float(fp::mul(nfs::Extended(growth), nfs::Extended(kSimulationGrowth)));
        grow(kCarGripGrowth, growth);
        grow(kCarGripGrowth + 4, growth);
        growth = float(fp::mul(f32(app, handling + kHandlingGripGrowth), nfs::Extended(kBackWheelsGrowth)));
        grow(kCarGripGrowth + 0xc, growth);
        grow(kCarGripGrowth + 8, growth);
    }
    else if (gameSettings(app).raceOptionSimulation != 0)
    {
        putFloat(app, car + kCarGripGrowth,
                 float(fp::add(fp::mul(f32(app, handling + kHandlingGripGrowth), nfs::Extended(kSimulationBaseGrowth)), 1.0)));
        sameAllRound();
    }
    else
    {
        putFloat(app, car + kCarGripGrowth, float(fp::add(f32(app, handling + kHandlingGripGrowth), 1.0)));
        sameAllRound();
    }
}

/* The drag: the air's by the speed cubed (past the handling's +0x1c8 harder) by the car's +0x58c
 * (its driver's in a single race). */
float engineDrag(App* app, u32 car)
{
    constexpr u32 kRaceDragBits = 0x3e7aedcb;
    constexpr float kDriverDragDivisor = 3.0f;  // [0x53dd08]
    constexpr float kDriverDragScale = 0.3675716f;  // [0x53dd0c]
    constexpr float kHarderDrag = 0.01f;  // [0x53dd10]
    const u32 handling = at(app, car + kCarHandling);
    const GameSettings& settings = gameSettings(app);
    nfs::Extended scale = floatAt(kRaceDragBits);
    if (!(i32(settings.playMode) > 1 || settings.raceType == 1 || settings.raceType == 2))
    {
        const nfs::Extended driver = nfs::Extended(placeAt<float>(app, at(app, car + kCarDriver) + kDriverDrag));
        scale = nfs::Extended(float(fp::mul(fp::div(fp::add(1.0, driver), nfs::Extended(kDriverDragDivisor)), nfs::Extended(kDriverDragScale))));
    }
    const nfs::Extended ahead = f32(app, car + kCarVelocityAhead);
    float drag = float(fp::mul(fp::mul(fp::mul(fp::mul(f32(app, car + kCarDrag), ahead), ahead), ahead), scale));
    const float speed = sizeOf(app->getMemory<float>(car + kCarVelocityAhead));
    if (nfs::Extended(speed) > f32(app, handling + kHandlingDragSpeed))
    {
        float past = float(fp::sub(nfs::Extended(speed), f32(app, handling + kHandlingDragSpeed)));
        past = float(fp::mul(nfs::Extended(past), nfs::Extended(past)));
        past = float(fp::mul(nfs::Extended(past), nfs::Extended(kHarderDrag)));
        drag = float(fp::add(nfs::Extended(drag), nfs::Extended(past)));
    }
    return drag;
}

/* The revs aimed at: the top by the throttle, the idle at least, the top at most.  "Below" in the
 * game's compare is so for a NaN too. */
i32 revsAimedAt(App* app, u32 car)
{
    const u32 handling = at(app, car + kCarHandling);
    const i32 top = i32(at(app, handling + kHandlingTopRevs));
    const nfs::Extended byThrottle = fp::mul(nfs::Extended(top), f32(app, car + kCarThrottleEased));
    const nfs::Extended idle = i32At(app, handling + kHandlingIdleRevs);
    const float aim = float(idle >= byThrottle ? idle : byThrottle);
    const nfs::Extended chopped = chop(app, nfs::Extended(aim));
    const i32 revs = fp::toInteger<i32>(chopped);
    return top > revs ? revs : top;
}

/* The engine running free, in neutral, changing gear or before the start: up 250 a frame towards
 * the aim, by the gear asked's step through a change down, by the handling's kind through a change
 * up, down 150 to the aim otherwise; the limiter off.  The revs at the idle at least. */
void engineRunsFree(App* app, u32 car, i32 aim, bool overTop)
{
    constexpr i32 kFreeUp = 0xfa, kFreeDown = 0x96;
    constexpr u32 kGearKindManyGears = 8;
    const u32 handling = at(app, car + kCarHandling);
    const i32 idle = i32(at(app, handling + kHandlingIdleRevs));
    const i32 top = i32(at(app, handling + kHandlingTopRevs));
    const auto setRevs = [&](i32 revs) { put(app, car + kCarRevs, u32(revs > idle ? revs : idle)); };
    if (half(app, car + kCarRaceStage) != 0)
        aim = i32(u32(aim) + at(app, handling + 0x1c));
    const i32 revs = i32(at(app, car + kCarRevs));
    const i16 frames = i16(half(app, car + kCarGearChangeFrames));
    if (revs < aim && frames == 0)
    {
        const i32 up = i32(u32(revs) + kFreeUp);
        setRevs(up > aim ? aim : up);
    }
    else if (frames > 0)
    {
        if (byte(app, car + kCarShiftingDown) != 0)
        {
            // Shifting down: the revs up by the gear asked's step, the clutch in.  A NaN's throttle counts as over 0.
            i32 stepped = revs;
            if (!(0.0 >= f32(app, car + kCarThrottleEased)))
            {
                const u32 table = byte(app, car + kCarBrake) > 0x40 ? kHandlingDownStepsBraking : kHandlingDownSteps;
                stepped = i32(u32(revs) + at(app, u32(byte(app, car + kCarGearAsked)) * 4 + handling + table));
            }
            setRevs(stepped > top ? top : stepped);
        }
        else
        {
            // Shifting up: the revs by the handling's kind.
            u32 step = at(app, handling + kHandlingKind) == kGearKindManyGears ? 0u - 0x19u
                         : i32(at(app, handling + kHandlingChangeFrames)) > 4    ? 0u - 0x32u
                                                                                 : 0u - 0x4bu;
            if (overTop)
                step <<= 1;
            setRevs(i32(u32(revs) - step));
        }
    }
    else if (revs >= aim)
    {
        const i32 down = i32(u32(revs) - kFreeDown);
        setRevs(down > aim ? down : aim);
    }
    put(app, car + kCarLimiterCutting, 0);
    put(app, car + kCarLimiterOn, 0);
}

/* The torque held in each gear: 10 in first, -6 at most in reverse (-6.0 by the double at
 * `reverseLimit`, a NaN's torque not over it), 8 in the others.  The first's and the others' limits
 * compare as bits as the game's do. */
float holdTorque(App* app, u32 gear, float torque, u32 reverseLimit)
{
    constexpr i32 kTenBits = 0x41200000, kEightBits = 0x41000000;
    if (gear == kFirstGear)
        return i32(floatBits(torque)) > kTenBits ? 10.0f : torque;
    if (gear == kReverse)
        return nfs::Extended(torque) > f64(app, reverseLimit) ? torque : -6.0f;
    return i32(floatBits(torque)) > kEightBits ? 8.0f : torque;
}

/* The torque's size by the gear's torque ratio, at the revs. */
float gearTorque(App* app, u32 car, u32 gear, i32 revs)
{
    return float(fp::mul(nfs::Extended(torqueAt(app, car, revs)), f32(app, gear * 4 + car + kCarTorqueRatios)));
}

/* Over the aim: the engine braking, the revs down to the wheels' -- the clutch slipping (+0x514
 * counting the wheelspin) where they would fall too low.  Gives the torque.  "Below" in the game's compare is so for a NaN too. */
float engineBraking(App* app, u32 car, u32 gear, float torque, i32 aim, i32 fromEngine, bool overTop)
{
    constexpr float kBrakingFirst = 8.0f;  // [0x53dd24]
    constexpr float kBrakingSecond = 1.024e+04f;  // [0x53dd28]
    constexpr float kSlippingScale = 1.15f;  // [0x53dd2c]
    constexpr i32 kWheelspinMost = 0x180;
    const u32 handling = at(app, car + kCarHandling);
    const i32 top = i32(at(app, handling + kHandlingTopRevs));
    const i32 idle = i32(at(app, handling + kHandlingIdleRevs));
    const u32 ratio = gear * 4 + car + kCarRatiosByGear;
    torque = float(fp::mul(-nfs::Extended(torque), f32(app, handling + kHandlingEngineBraking)));
    const nfs::Extended ahead = f32(app, car + kCarVelocityAhead);
    if (gear > kNeutral && 0.0 > ahead)
        torque = sizeOf(torque);
    else if (gear < kNeutral && !(0.0 >= ahead))
        torque = float(-nfs::Extended(sizeOf(torque)));
    const nfs::Extended chopped =
        chop(app, fp::mul(fp::mul(f32(app, ratio), nfs::Extended(kBrakingFirst)), nfs::Extended(kBrakingSecond)));
    const i32 most = fp::toInteger<i32>(chopped);
    const i32 toWheels = i32(0u - u32(fromEngine));
    const i32 revs = i32(at(app, car + kCarRevs) + u32(toWheels > most ? most : toWheels));
    if (overTop)
        put(app, car + kCarRevs, u32(top));
    else
    {
        const i32 aimed = revs > aim ? revs : aim;
        put(app, car + kCarRevs, u32(aimed > idle ? aimed : idle));
    }
    // The top revs at the speed in the gear, by 1.15: the clutch slipping under them.
    const float slipping = float(fp::mul(fp::mul(nfs::Extended(top), f32(app, ratio)), nfs::Extended(kSlippingScale)));
    const float speed = sizeOf(app->getMemory<float>(car + kCarVelocityAhead));
    if (nfs::Extended(speed) > nfs::Extended(slipping) && gear > kNeutral)
    {
        put(app, car + kCarLimiterOn, 1);
        const float topSpeed = float(fp::mul(nfs::Extended(top), f32(app, ratio)));
        torque = float(fp::mul(fp::div(nfs::Extended(topSpeed), nfs::Extended(speed)), nfs::Extended(torque)));
        putByte(app, car + kCarClutchSlipping, 1);
        // The wheelspin counted, 0x180 at most: by the track's kind.
        const u32 kind = at(app, car + kCarTrackKind);
        const i32 spin = i32(at(app, car + kCarWheelspin) + (kind == 1 ? 3 : kind == 2 ? 4 : 1));
        put(app, car + kCarWheelspin, u32(spin < kWheelspinMost ? spin : kWheelspinMost));
    }
    else if (byte(app, car + kCarClutchSlipping) == 0)
    {
        put(app, car + kCarWheelspin, 0);
    }
    return torque;
}

/* In gear, the box done: the revs the wheels give in it and the torque at them, held in each gear;
 * the limiter cutting the revs by gear (kRevsDrop) past a sixth over the wheels' in a low gear, or
 * when the wheels spin backwards; the engine braking over the aim; the revs following the wheels'
 * within 200 and the force by the throttle and the slip under it.  Below the idle the idle's torque.
 * Gives the torque. */
float engineInGear(App* app, u32 car, const float drag, i32 aim, i32 sixth, bool overTop)
{
    constexpr u32 kReverseTorque = 0x53dd14, kIdleReverseTorque = 0x53dd3c;
    constexpr double kWheelsStopped = -0.3;  // [0x53dd1c]
    constexpr float kSlipScale = 0.6f;  // [0x53dd30]
    constexpr float kSlipMost = 1.5f;  // [0x53dd34]
    constexpr i32 kReverseSpinBits = 0x3e99999a;
    constexpr i32 kNearAim = 0x7d, kNearTop = 0x12c, kLowAim = 0x7d0, kLowAimDrop = 0xc8, kFollow = 0xc8, kFollowOverBy = -300;
    const u32 handling = at(app, car + kCarHandling);
    const i32 top = i32(at(app, handling + kHandlingTopRevs));
    const i32 idle = i32(at(app, handling + kHandlingIdleRevs));
    const u32 gear = byte(app, car + kCarGear);

    // The revs the wheels give in the gear, either way.
    const i32 wheels = i32(magnitude(u32(fp::toInteger<i32>(
        fp::mul(f32(app, car + kCarVelocityAhead), f32(app, gear * 4 + handling + kHandlingGearRevs))))));
    // The torque at the top revs, held to the top, or at the revs, by the gear's.
    float torque = gearTorque(app, car, gear, overTop ? top : i32(at(app, car + kCarRevs)));
    torque = holdTorque(app, gear, torque, kReverseTorque);

    // How far the wheels' revs are from the aim, and from the engine's.
    i32 fromAim = i32(u32(aim) - u32(wheels));
    if (i32(magnitude(u32(fromAim))) < kNearAim && i32(u32(top) - kNearTop) > aim)
        fromAim = 0;
    const i32 fromEngine = i32(at(app, car + kCarRevs) - u32(wheels));
    put(app, car + kCarLimiterOn, 0);
    put(app, car + kCarLimiterCutting, 0);

    // The limiter: over the top's sixth in a low gear without a change under way, or the wheels
    // spinning backwards on the throttle.
    const bool throttleOn = byte(app, car + kCarThrottle) > 8;
    bool limit = false;
    if (fromEngine > sixth && half(app, car + kCarGearChangeFrames) == 0 && gear <= 4)
        limit = true;
    else if (gear > kNeutral && !(f32(app, car + kCarWheelSpeed) >= nfs::Extended(kWheelsStopped)) && throttleOn)
        limit = true;
    else if (gear == kReverse && i32(at(app, car + kCarWheelSpeed)) > kReverseSpinBits)
        limit = throttleOn;
    if (limit)
    {
        put(app, car + kCarLimiterOn, 1);
        const i32 drop = aim < kLowAim ? kLowAimDrop : kRevsDrop[gear];
        put(app, car + kCarRevs, at(app, car + kCarRevs) - u32(fromEngine > drop ? drop : fromEngine));
    }
    else if (fromAim < 0)
    {
        torque = engineBraking(app, car, gear, torque, aim, fromEngine, overTop);
    }
    else if (fromAim == 0)
    {
        // At the aim: the revs the wheels', the force the drag's.
        put(app, car + kCarRevs, u32(wheels > idle ? wheels : idle));
        torque = drag;
    }
    else
    {
        // Under the aim: the revs towards the wheels' by 200 a frame, the force by the throttle
        // and the slip (1.5 times at most).
        u32 revs = at(app, car + kCarRevs);
        if (fromEngine > kFollow)
            revs -= kFollow;
        else if (fromEngine < kFollowOverBy)
            revs += kFollow;
        else
            revs = u32(wheels > idle ? wheels : idle);
        const i32 held = i32(revs) > aim ? aim : i32(revs);
        put(app, car + kCarRevs, u32(held > idle ? held : idle));
        torque = float(fp::mul(nfs::Extended(torque), f32(app, car + kCarThrottleEased)));
        const float slip = sizeOf(app->getMemory<float>(car + kCarSlip));
        const float scale = float(fp::add(fp::mul(nfs::Extended(slip), nfs::Extended(kSlipScale)), 1.0));
        const float most = nfs::Extended(kSlipMost) > nfs::Extended(scale) ? scale : 1.5f;
        torque = float(fp::mul(nfs::Extended(torque), nfs::Extended(most)));
    }

    // Under the idle: the idle's torque.
    if (i32(at(app, car + kCarRevs)) < idle)
    {
        put(app, car + kCarLimiterOn, 0);
        torque = gearTorque(app, car, gear, idle);
        put(app, car + kCarRevs, u32(idle));
        torque = holdTorque(app, gear, torque, kIdleReverseTorque);
    }
    return torque;
}

/* Car's engine for the frame, and its force at the wheels.  The
 * revs held to the top (+0x50d, the clutch slipping, past a third over); the drag, the revs aimed
 * at; in neutral, changing gear or before the start the engine runs free with no force but the
 * drag, in gear (the automatic box's change first, shiftAutomatically, or barTopGears)
 * engineInGear.  The force: the torque, less the drag the way the car goes (half of it backwards
 * before the start).  The compares before the last are plain: the last one leaves the x87's
 * status word, whatever the others left; each answers as the game's does for a NaN. */
float forceAtWheels(App* app, u32 car)
{
    constexpr u32 kHalfDrag = 0x53dd48;
    constexpr float kStartReverseDrag = 0.5f;  // [0x53dd44]
    const u32 handling = at(app, car + kCarHandling);
    const i32 top = i32(at(app, handling + kHandlingTopRevs));
    const i32 sixth = top / 6;
    bool overTop = false;
    if (i32(at(app, car + kCarRevs)) > top)
    {
        overTop = true;
        if (i32(u32(top / 3) + u32(top)) < i32(at(app, car + kCarRevs)))
            putByte(app, car + kCarClutchSlipping, 1);
        put(app, car + kCarRevs, u32(top));
    }
    const float drag = engineDrag(app, car);
    const i32 aim = revsAimedAt(app, car);

    float torque = 0.0f;
    if (byte(app, car + kCarGear) == kNeutral || i16(half(app, car + kCarGearChangeFrames)) > 0
        || half(app, car + kCarRaceStage) != 0)
    {
        engineRunsFree(app, car, aim, overTop);
    }
    else
    {
        if (hasAutomaticBox(app, car))
        {
            shiftAutomatically(app, car);
        }
        else
        {
            barTopGears(app, car);
        }
        torque = engineInGear(app, car, drag, aim, sixth, overTop);
    }

    // The force: the torque less the drag the way the car goes.
    const bool backwards = compareAbove(0.0, f32(app, car + kCarVelocityAhead));
    if (half(app, car + kCarRaceStage) != 0)
        return backwards ? drag : float(fp::mul(-nfs::Extended(drag), nfs::Extended(kStartReverseDrag)));
    if (backwards)
        return float(fp::add(fp::mul(nfs::Extended(drag), f32(app, kHalfDrag)), nfs::Extended(torque)));
    return float(fp::sub(nfs::Extended(torque), nfs::Extended(drag)));
}

}  // namespace drivetrain
}  // namespace nfs3hp
