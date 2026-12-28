#include "game_settings.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_arena.h"
#include "native_handling.h"
#include "native_vertices.h"
#include "crt.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <type_traits>

#include "race_float.h"

/* A car's handling in the race, as nfs3.exe's physics (0x4a78d6..0x4af3a1)
 * has it: its handling made for the race from the player's setup
 * (applyTuning, from the cars' loading), the automatic gearbox's choice
 * (automaticGear), the engine's revs matched to the car's speed and the
 * drive's state cleared (matchRevsToSpeed, resetDriveState), a car at rest
 * settled (settleAtRest), and an axle's tyres' forces (axleForces and what it
 * calls: tyreGrip, tyreSlide, the setup's and the steering's shares).
 *
 * The car's record, as these functions use it: +0x15c and +0x10c how fast it goes and how it is on the
 * road, +0x160 the road's state (0 dry; 1 and 2 as the code tells them),
 * +0x1f0 its player, +0x200 its flags (1 a player's), +0x220 the player's
 * setup (+0x40 seven floats as kDefaultSetup has them, +0x58 one of them),
 * +0x2c4 the race's stage for it, +0x4ec and +0x4f4 its speed along its
 * axes, +0x506..+0x51c the driver's inputs (+0x50b the gear: 0 reverse, 1
 * neutral, 2 on the gears; +0x50d the handbrake; +0x514 how long the wheel
 * has been turned, to 0x180; +0x51c the steering), +0x528 its handling,
 * +0x52c..+0x56c by the gear, +0x590 the engine's revs, +0x594 the clutch,
 * +0x5a4 the wheels' turn, +0x5b0 the throttle, +0x5c0 and +0x5c4 the front
 * and back axles' slip, +0x5f0 the brake.  The handling's record: +8 the
 * gears' count, +0x94 the gears' ratios, +0x114 the torque's curve (0x29
 * floats), +0x1c0 and +0x1c4 the revs' idle and limit, the rest of it scales
 * of the handling.  An axle's record (edx): +0 its drive, +4 its grip, +0xc
 * its wheels' angle, +0x10 and +0x18 its speed across and along, +0x1c and
 * +0x24 its forces across and along, +0x28 the front's, +0x2c its slip.
 *
 * Each is a typed core: its arguments C++ values, its locals C++'s.  The floats are the game's to
 * the bit: fp:: in the code's order and argument order, a float(...) where the code stores one.  The
 * vectors' functions (native_vertices.h's) are called as C++, on the arena's floats or the core's
 * own; the game's constants (floats and doubles in its data, 0x53dc40 to 0x53de40) are read where
 * the code reads them. */
namespace nfs3hp
{
namespace handling
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u16;
using nfs::u32;
using App = nfs::App;
using i32 = std::int32_t;

// The race's.
constexpr u32 kFrame = 0x7d3684;          // the race's frame
// The setup the player's is held against: seven floats, the setup's middle.
constexpr u32 kDefaultSetup = 0x55d024;

u16 half(App* app, u32 a) { return app->getMemory<u16>(a); }
nfs::Extended f32(App* app, u32 a) { return nfs::Extended(app->getMemory<float>(a)); }

auto floatAt(App* app, u32 a) { return app->getMemory<float>(a); }

// A float of the player's setup (an entry of the settings block, or other memory).
nfs::Extended setupF(App* app, u32 a) { return nfs::Extended(placeAt<float>(app, a)); }

u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* A float's bits as the int the code compares them as. */
i32 signedBits(float value) { return i32(bitsOf(value)); }

/* The float's size, as the code's "0 > x ? -x : x": a compare of the x87 that leaves neither
 * below nor equal is a plain > on every value, a NaN too (unordered sets both flags), and what
 * is not negated stays the same bits. */
float size(float value) { return 0.0 > nfs::Extended(value) ? float(-nfs::Extended(value)) : value; }

/* Over a link or in the series the setup does not count. */
bool linkOrSeries(App* app)
{
    return i32(gameSettings(app).playMode) > 1 || gameSettings(app).raceType == 1 || gameSettings(app).raceType == 2;
}

/* The C runtime's exp (0x4f8116), of a double, onto the x87. */
nfs::Extended runtimeExp(nfs::Extended power)
{
    return fp::exponent(double(power));
}

/* Watcom's chop of the value, then fistp. */
i32 chop(nfs::Extended value)
{
    return fp::toInteger<i32>(fp::chop(value));
}

// The car's record.
constexpr u32 kCarSpeed = 0xa4, kCarSpin = 0xe4, kCarRoadState = 0x10c, kCarUpAxis = 0x130, kCarRoadSpeed = 0x15c, kCarRoad = 0x160;
constexpr u32 kCarRaceStarted = 0x164, kCarPlayer = 0x1f0, kCarFlags = 0x200, kCarField20c = 0x20c, kCarSetup = 0x220, kCarRaceStage = 0x2c4;
constexpr u32 kCarSpeedAlong = 0x4f4, kCarGear = 0x50b, kCarHandbrake = 0x50d, kCarWheelTurned = 0x514, kCarSteering = 0x51c;
constexpr u32 kCarHandling = 0x528, kCarGearRevs = 0x52c, kCarGearInverse = 0x54c, kCarGearShare = 0x56c, kCarDrag = 0x58c;
constexpr u32 kCarRevs = 0x590, kCarClutch = 0x594, kCarWheelTurns = 0x59c, kCarWheelsTurn = 0x5a4, kCarThrottle = 0x5b0;
constexpr u32 kCarFrontSlip = 0x5c0, kCarBackSlip = 0x5c4, kCarBrake = 0x5f0;
constexpr std::uint8_t kCarFlagPlayer = 1, kCarFlagSetupMiddle = 2;
constexpr std::uint8_t kGearReverse = 0, kGearNeutral = 1;
constexpr u32 kRaceStageFinished = 3;
constexpr i32 kWheelFullTime = 0x180, kFullLock = 0x7f;
// The player's setup: the sliders, as kDefaultSetup holds their middles.
constexpr u32 kSetupSlider = 0x40, kSetupSliders = 7, kSetupSlipSlider = 0x58;
constexpr u32 kSliderSecond = 4, kSliderThird = 8, kSliderFourth = 0xc, kSliderFifth = 0x10, kSliderSixth = 0x14;
// The car's handling record.
constexpr u32 kHandlingShareBase = 4, kHandlingGears = 8, kHandlingRatios = 0x94, kHandlingGearShare = 0xd4, kHandlingTorque = 0x114;
constexpr u32 kHandlingRevsIdle = 0x1c0, kHandlingRevsLimit = 0x1c4, kHandlingTopSpeed = 0x1c8, kHandlingDriveCut = 0x1d4;
constexpr u32 kHandlingSideLimit = 0x23c, kHandlingDriveShare = 0x248;
constexpr i32 kTorquePoints = 0x29;
constexpr u32 kHandlingBytes = 0x4ac;
// An axle's record.
constexpr u32 kAxleDrive = 0, kAxleGrip = 4, kAxleGripShare = 8, kAxleAngle = 0xc, kAxleAcross = 0x10, kAxleAlong = 0x18;
constexpr u32 kAxleForceAcross = 0x1c, kAxleForceUp = 0x20, kAxleForceAlong = 0x24, kAxleFront = 0x28, kAxleSlip = 0x2c;
// The game's constants these read.
constexpr float kTorqueSliderShift = -1.0f;  // [0x53dc68]
constexpr float kTorqueSliderScale = -0.1f;  // [0x53dc6c]
constexpr float kFirstSliderTopShare = 0.1f;  // [0x53dc70]
constexpr float kGearShareScale = 0.1f;  // [0x53dc7c]
constexpr double kDownOneThrottle = 0.05;  // [0x53dca4]
constexpr double kUprightLowest = 0.5;  // [0x53dcc4]
constexpr float kStillBelow = 0.9f;  // [0x53dccc]
constexpr float kSlipLimitScale = 4.0f;  // [0x53ddb4]
constexpr float kSlipLimitTop = 12.0f;  // [0x53ddb8]
constexpr u32 kGripPullScale = 0x53ddc0, kGripPullTop = 0x53ddc4;
constexpr float kGripOtherShare = 0.25f;  // [0x53ddbc]
constexpr float kNeutralForceShare = 0.05f;  // [0x53ddc8]
constexpr float kSlideOtherShare = 0.25f;  // [0x53ddcc]
constexpr float kAssistSlipShare = 2.0f;  // [0x53ddd0]
constexpr float kSlideRoad1Share = 1.5f;  // [0x53ddd4]
constexpr float kSlideRoad2Share = 2.0f;  // [0x53ddd8]
constexpr u32 kSlidePullScale = 0x53dddc, kSlidePullTop = 0x53dde0;
constexpr float kHighRevsShare = 0.85f;  // [0x53dde4]
constexpr float kBrakeAlongShare = 0.5f;  // [0x53dde8]
constexpr float kClutchSlipShare = 4.0f;  // [0x53ddec]
constexpr double kLogisticShift = -0.5;  // [0x53ddf4]
constexpr double kLogisticSteep = -12.56636;  // [0x53ddfc]
constexpr double kLogisticSize = 0.8;  // [0x53de04]
constexpr float kSteeringShareScale = 0.75f;  // [0x53de0c]
constexpr u32 kReverseAngleScale = 0x53de10, kReverseForceScale = 0x53de14, kGearAngleScale = 0x53de18, kGearForceScale = 0x53de1c;
constexpr float kSideLimitScale = 2.0f;  // [0x53de20]
constexpr float kFullLockShare = 0.25f;  // [0x53de24]
constexpr float kLightBrakeShare = 0.25f;  // [0x53de28]
constexpr float kFrontSideShare = 0.8f;  // [0x53de2c]
constexpr float kBackSideShare = 1.4f;  // [0x53de30]
constexpr std::uint8_t kRaceFlagTorque = 1, kRaceFlagFirstSet = 4, kRaceFlagSimulationGrip = 0x20;
// Floats' bits the code compares as ints, so that a NaN or a negative lands where it does there.
constexpr i32 kBits0_015 = 0x3c75c28f, kBits0_02 = 0x3ca3d70a, kBits0_05 = 0x3d4ccccd, kBits0_1 = 0x3dcccccd, kBits0_15 = 0x3e19999a;
constexpr i32 kBits0_2 = 0x3e4ccccd, kBits0_25 = 0x3e800000, kBits0_5 = 0x3f000000, kBits0_85 = 0x3f59999a, kBits0_9 = 0x3f666666;
constexpr i32 kBits0_95 = 0x3f733333, kBits1 = 0x3f800000, kBits5 = 0x40a00000, kBitsSlow = 0x41566666;
constexpr u32 kBitsNotSign = 0x7fffffff;

/* The setup's slider the slip goes by. */
u32 slipSlider(App* app, u32 car) { return at(app, car + kCarSetup) + kSetupSlipSlider; }

/* How quickly the slip follows, by the slider: a constant less it by another, 0.7 over a link or
 * in the series, 0.5 at least. */
float slipPull(App* app, u32 car, u32 scale, u32 top)
{
    const float pull = linkOrSeries(app) ? 0.7f : float(fp::sub(f32(app, top), fp::mul(setupF(app, slipSlider(app, car)), f32(app, scale))));
    return signedBits(pull) > kBits0_5 ? pull : 0.5f;
}

}  // namespace

/* 0x4ac994: a logistic curve, 1 - c / (1 + exp((x + a) * b)), with Watcom's exp by address. */
float logistic(float x)
{
    const auto power = runtimeExp(fp::mul(fp::add(x, nfs::Extended(kLogisticShift)), nfs::Extended(kLogisticSteep)));
    return float(fp::sub(1.0, fp::div(nfs::Extended(kLogisticSize), fp::add(power, 1.0))));
}

/* 0x4ac9dd: the steering's share of the front's grip: 1 while the wheel has not been turned,
 * else the curve of how long it has (a whole lock's time being 1) by a constant. */
float steeringShare(App* app, u32 car)
{
    const i32 turned = i32(at(app, car + kCarWheelTurned));
    if (turned <= 0)
        return 1.0f;
    const float time = float(fp::div(nfs::Extended(turned), nfs::Extended(kWheelFullTime)));
    const auto curve = logistic(time);
    return float(fp::mul(curve, nfs::Extended(kSteeringShareScale)));
}

/* 0x4ac027: how far the slip may go, by the setup's slider: 12 - 4 * it, chopped.  Over a link
 * or in the series the slider is put to 1 first. */
i32 slipLimit(App* app, u32 slider)
{
    if (linkOrSeries(app))
        placeAt<float>(app, slider) = 1.0f;
    const float limit = float(fp::sub(nfs::Extended(kSlipLimitTop), fp::mul(setupF(app, slider), nfs::Extended(kSlipLimitScale))));
    return chop(limit);
}

/* One of the grip's curves: 1 / max(top - (slider + shift) * scale, floor). The addresses are
 * the game's constants, `lowest` the code's own value of its floor. */
struct GripCurve
{
    u32 shift, scale, top, floor;
    float lowest;
};

float gripCurve(App* app, u32 slider, const GripCurve& curve)
{
    const nfs::Extended divisor = fp::sub(f32(app, curve.top), fp::mul(fp::add(setupF(app, slider), f32(app, curve.shift)), f32(app, curve.scale)));
    const float held = divisor > f32(app, curve.floor) ? float(divisor) : curve.lowest;
    return float(fp::div(1.0, held));
}

/* 0x4abd9c: the grip lost to the setup's slider, by the car's road and whether the simulation's
 * handling is on (raceFlags 0x20): on two of the roads the simulation's is cut again.  Over a
 * link or in the series the slider is put to 1 first. */
float gripLoss(App* app, u32 car, u32 slider)
{
    if (linkOrSeries(app))
        placeAt<float>(app, slider) = 1.0f;
    const u32 road = at(app, car + kCarRoad);
    if ((std::uint8_t(gameSettings(app).raceFlags) & kRaceFlagSimulationGrip) != 0)
    {
        if (road == 2)
            return float(fp::mul(gripCurve(app, slider, { 0x53dd4c, 0x53dd50, 0x53dd54, 0x53dd58, 4.0f }), f32(app, 0x53dd5c)));
        if (road == 1)
            return float(fp::mul(gripCurve(app, slider, { 0x53dd60, 0x53dd64, 0x53dd68, 0x53dd6c, 6.0f }), f32(app, 0x53dd70)));
        return gripCurve(app, slider, { 0x53dd74, 0x53dd78, 0x53dd7c, 0x53dd80, 16.0f });
    }
    if (road == 2)
        return gripCurve(app, slider, { 0x53dd84, 0x53dd88, 0x53dd8c, 0x53dd90, 4.0f });
    if (road == 1)
        return gripCurve(app, slider, { 0x53dd94, 0x53dd98, 0x53dd9c, 0x53dda0, 6.0f });
    return gripCurve(app, slider, { 0x53dda4, 0x53dda8, 0x53ddac, 0x53ddb0, 16.0f });
}

/* The axle's slip held to slipLimit. */
void holdSlip(App* app, u32 car, u32 axle)
{
    const auto limit = slipLimit(app, slipSlider(app, car));
    const float most = float(nfs::Extended(limit));
    const float slip = floatAt(app, axle + kAxleSlip);
    floatAt(app, axle + kAxleSlip) = slip > most ? most : slip;
}

/* 0x4ac094: the axle's tyres gripping: the wheels' turns counted (1 for the front, 2 the back),
 * the slip pulled towards how far the larger of the speeds across and along (with a quarter of
 * the other) is past the grip -- or 0 -- and held to slipLimit; the force across the speed across
 * by the slip's share (0.75 past the grip lost) by steeringShare, the force along the drive by
 * it, both a 20th in neutral; the slip kept back in the car. */
void gripAxle(App* app, u32 car, u32 axle)
{
    const bool front = at(app, axle + kAxleFront) != 0;
    const u32 carSlip = car + (front ? kCarFrontSlip : kCarBackSlip);
    put(app, car + kCarWheelTurns, at(app, car + kCarWheelTurns) + (front ? 1 : 2));
    floatAt(app, axle + kAxleSlip) = float(f32(app, carSlip));
    const float grip = float(fp::mul(f32(app, axle + kAxleGrip), f32(app, axle + kAxleGripShare)));
    const float across = size(floatAt(app, axle + kAxleAcross));
    const float along = size(floatAt(app, axle + kAxleAlong));
    const nfs::Extended otherShare = nfs::Extended(kGripOtherShare);
    const float speed = across > along ? float(fp::add(fp::mul(along, otherShare), across))
                                       : float(fp::add(fp::mul(across, otherShare), along));
    if (speed > grip)
    {
        const float pull = slipPull(app, car, kGripPullScale, kGripPullTop);
        floatAt(app, axle + kAxleSlip) = float(fp::add(fp::mul(f32(app, axle + kAxleSlip), pull),
                                                       fp::mul(fp::sub(speed, grip), pull)));
    }
    else
    {
        put(app, axle + kAxleSlip, 0);
    }
    holdSlip(app, car, axle);
    const float loss = gripLoss(app, car, slipSlider(app, car));
    const float kept = float(fp::sub(grip, fp::mul(grip, loss)));
    float share = 0.75f;
    if (size(speed) > size(kept))
    {
        const nfs::Extended ratio = fp::div(kept, speed);
        share = 0.0 > ratio ? float(-ratio) : float(ratio);
    }
    const float forceAcross = float(fp::mul(f32(app, axle + kAxleAcross), share));
    const auto steering = steeringShare(app, car);
    floatAt(app, axle + kAxleForceAcross) = float(fp::mul(steering, forceAcross));
    put(app, axle + kAxleForceUp, 0);
    floatAt(app, axle + kAxleForceAlong) = float(fp::mul(f32(app, axle + kAxleDrive), share));
    if (byte(app, car + kCarGear) == kGearNeutral)
    {
        floatAt(app, axle + kAxleForceAcross) = float(fp::mul(f32(app, axle + kAxleForceAcross), nfs::Extended(kNeutralForceShare)));
        floatAt(app, axle + kAxleForceAlong) = float(fp::mul(f32(app, axle + kAxleForceAlong), nfs::Extended(kNeutralForceShare)));
    }
    floatAt(app, carSlip) = float(f32(app, axle + kAxleSlip));
}

/* 0x4ac3af: the axle's tyres past their grip: the forces' larger (with a quarter of the other)
 * against the grip less what the setup loses of it.  Past it, the wheels spin or lock: with the
 * assist on the back axle and the throttle past 0.15, the slip every fourth frame and the forces
 * cut to the grip; else the slip from how far past, by the road's share, pulled in by the setup's
 * slider, and the forces cut -- along only with the assist, else by half again -- when on the
 * back, in a gear, braking hard with the revs high.  The back axle with the clutch in slips at
 * the forces' size, by 4 in first or second.  The slip held to slipLimit. */
void slideAxle(App* app, u32 car, u32 axle)
{
    const bool front = at(app, axle + kAxleFront) != 0;
    const float across = size(floatAt(app, axle + kAxleForceAcross));
    const float along = size(floatAt(app, axle + kAxleForceAlong));
    const nfs::Extended otherShare = nfs::Extended(kSlideOtherShare);
    const float force = across > along ? float(fp::add(across, float(fp::mul(along, otherShare))))
                                       : float(fp::add(along, float(fp::mul(across, otherShare))));
    floatAt(app, axle + kAxleSlip) = float(f32(app, car + (front ? kCarFrontSlip : kCarBackSlip)));
    const float grip = floatAt(app, axle + kAxleGrip);
    const float kept = float(fp::sub(grip, fp::mul(gripLoss(app, car, slipSlider(app, car)), grip)));
    const float loss = gripLoss(app, car, slipSlider(app, car));
    put(app, axle + kAxleSlip, 0);
    const u32 forceAcross = axle + kAxleForceAcross, forceAlong = axle + kAxleForceAlong, slip = axle + kAxleSlip;
    if (force > kept)
    {
        const bool assist = gameSettings(app).raceOptionSimulation != 0 && !front;
        if (assist && i32(at(app, car + kCarThrottle)) > kBits0_15)
        {
            const float cut = (bitsOf(force) & kBitsNotSign) != 0 ? float(fp::div(kept, force)) : 1.0f;
            if (i32(at(app, kFrame)) % 4 == 0)
                put(app, slip, 0);
            else
                floatAt(app, slip) = float(fp::mul(kept, nfs::Extended(kAssistSlipShare)));
            if (byte(app, car + kCarGear) > 2)
                floatAt(app, forceAcross) = float(fp::mul(f32(app, forceAcross), cut));
            floatAt(app, forceAlong) = float(fp::mul(f32(app, forceAlong), cut));
        }
        else
        {
            if (signedBits(size(floatAt(app, car + kCarSpeedAlong))) > kBits5 || at(app, car + kCarClutch) != 0)
                floatAt(app, slip) = float(fp::sub(force, kept));
            const nfs::Extended past = fp::mul(fp::sub(force, kept), loss);
            const nfs::Extended held = fp::mul(kept, loss);
            const float least = held > past ? float(past) : float(held);
            const u32 road = at(app, car + kCarRoad);
            float lost = least;
            if (road == 1)
                lost = float(fp::mul(least, nfs::Extended(kSlideRoad1Share)));
            else if (road == 2)
                lost = float(fp::mul(least, nfs::Extended(kSlideRoad2Share)));
            const float room = float(fp::sub(kept, lost));
            const float forceSize = size(force);
            const float cut = forceSize > room && (bitsOf(force) & kBitsNotSign) != 0 ? float(fp::div(room, forceSize)) : 1.0f;
            const float pull = slipPull(app, car, kSlidePullScale, kSlidePullTop);
            floatAt(app, slip) = float(fp::add(fp::mul(f32(app, slip), pull), fp::mul(fp::sub(force, kept), pull)));
            if (!front && byte(app, car + kCarGear) == 2 && i32(at(app, car + kCarField20c)) >= kBits0_95
                && i32(at(app, car + kCarBrake)) >= kBits0_85)
            {
                const nfs::Extended high = fp::mul(nfs::Extended(i32(at(app, at(app, car + kCarHandling) + kHandlingRevsLimit))), nfs::Extended(kHighRevsShare));
                // fcompp's "not below" is >= on every value: unordered sets below.
                if (nfs::Extended(i32(at(app, car + kCarRevs))) >= high)
                {
                    floatAt(app, forceAcross) = float(fp::mul(f32(app, forceAcross), cut));
                    if (gameSettings(app).raceOptionSimulation != 0)
                        floatAt(app, forceAlong) = float(fp::mul(f32(app, forceAlong), cut));
                    else
                        floatAt(app, forceAlong) = float(fp::mul(fp::mul(cut, nfs::Extended(kBrakeAlongShare)), f32(app, forceAlong)));
                }
            }
        }
    }
    if (!front && at(app, car + kCarClutch) == 1)
    {
        floatAt(app, slip) = force;
        const std::uint8_t gear = byte(app, car + kCarGear);
        if (gear >= 2 && gear <= 3)
            floatAt(app, slip) = float(fp::mul(f32(app, slip), nfs::Extended(kClutchSlipShare)));
    }
    holdSlip(app, car, axle);
}

/* The 2D turn of the words at x and y by the axle's wheels' angle (renderobjects's, 0x496bf0). */
void turnByWheels(App* app, u32 axle, u32 x, u32 y)
{
    frontend::renderobjects::rotatePlane(app, at(app, x), at(app, y), at(app, axle + kAxleAngle), x, y);
}

/* The game's sine of a float (simcameras's, 0x4ea930). */
nfs::Extended sine(App* app, float angle)
{
    return nfs::Extended(frontend::simcameras::sineValue(app, bitsOf(angle)));
}

/* The force across a sliding axle's tyres: the sine, taken twice as the code does, of the slip's
 * angle by a scale, by the grip and a scale, made positive. */
float sideForce(App* app, float angle, float grip, u32 angleScale, u32 forceScale)
{
    const float scaled = float(fp::mul(angle, f32(app, angleScale)));
    const auto forOnce = [&]() -> nfs::Extended {
        return fp::mul(fp::mul(sine(app, scaled), grip), f32(app, forceScale));
    };
    const auto first = forOnce();
    const auto again = forOnce();
    return 0.0 > first ? float(-again) : float(again);
}

/* 0x4aca4f: the axle's tyres' forces.  Its grip less what the setup loses; its speeds turned into
 * the wheels' way when they are turned; the drive held back where the wheels would turn the car
 * the other way braking (and the mark of it); the drive by the handling's +0x248; the wheel's time
 * turned counted to a whole lock's while the handbrake is on.  With the handbrake on the back axle,
 * or on the front with the mark and the drive past the grip, gripping (gripAxle).  Else sliding:
 * the force across from the slip angle through a sine by the grip -- in reverse and in a gear each
 * its own -- held to the handling's +0x23c by 2, a part at full lock slow or when hardly braking,
 * held to the speed across, 0 on the front stopped with the handbrake, by a share for the axle;
 * then past the grip (slideAxle), the forces turned back, the slip kept in the car. */
AxleEnd axleTyres(App* app, u32 car, u32 axle)
{
    const u32 handling = at(app, car + kCarHandling);
    put(app, axle + kAxleSlip, 0);
    const float grip = floatAt(app, axle + kAxleGrip);
    const float kept = float(fp::sub(grip, fp::mul(gripLoss(app, car, slipSlider(app, car)), grip)));
    const bool wheelsTurned = (at(app, axle + kAxleAngle) & kBitsNotSign) != 0;
    if (wheelsTurned)
        turnByWheels(app, axle, axle + kAxleAcross, axle + kAxleAlong);

    bool heldBack = false;
    const float drive = floatAt(app, axle + kAxleDrive);
    const float along = floatAt(app, axle + kAxleAlong);
    const bool lightBrake = i32(at(app, car + kCarBrake)) <= kBits0_25;
    const std::uint8_t gear = byte(app, car + kCarGear);
    // Each "below" of the code is !(>=) on every value: unordered sets it.
    if (0.0 > nfs::Extended(drive) && 0.0 > nfs::Extended(along))
    {
        if (lightBrake || gear != kGearReverse)
        {
            floatAt(app, axle + kAxleDrive) = drive > along ? drive : along;
            heldBack = true;
        }
    }
    else if (!(0.0 >= nfs::Extended(drive)) && !(0.0 >= nfs::Extended(along)))
    {
        if (lightBrake || gear <= kGearNeutral)
        {
            floatAt(app, axle + kAxleDrive) = drive > along ? along : drive;
            heldBack = true;
        }
    }
    floatAt(app, axle + kAxleDrive) = float(fp::mul(f32(app, handling + kHandlingDriveShare), f32(app, axle + kAxleDrive)));

    const bool handbrake = byte(app, car + kCarHandbrake) != 0;
    if (handbrake)
    {
        const u32 road = at(app, car + kCarRoad);
        const u32 time = at(app, car + kCarWheelTurned) + (road == 1 ? 3 : road == 2 ? 4 : 1);
        put(app, car + kCarWheelTurned, i32(time) < kWheelFullTime ? time : u32(kWheelFullTime));
    }
    else
    {
        put(app, car + kCarWheelTurned, 0);
    }

    const bool front = at(app, axle + kAxleFront) != 0;
    const auto drivePastGrip = [&] { return size(floatAt(app, axle + kAxleDrive)) > floatAt(app, axle + kAxleGrip); };
    if ((handbrake && !front) || (handbrake && front && heldBack && drivePastGrip()))
    {
        gripAxle(app, car, axle);
        return AxleEnd::Gripped;
    }

    if (heldBack && drivePastGrip() && !handbrake && byte(app, handling + kHandlingDriveCut) != 0)
    {
        const nfs::Extended limit = f32(app, axle + kAxleGrip);
        const nfs::Extended held = f32(app, axle + kAxleDrive);
        if (held > limit)
            floatAt(app, axle + kAxleDrive) = float(limit);
        else if (-limit > held)
            floatAt(app, axle + kAxleDrive) = float(-limit);
        floatAt(app, axle + kAxleSlip) = i32(at(app, kFrame)) % 4 == 0 ? 3.0f : 0.0f;
    }

    const nfs::Extended turned = frontend::simcameras::angleOfFloatsValue(
        app, at(app, axle + kAxleAcross), bitsOf(size(floatAt(app, axle + kAxleAlong))));
    const float angle = float(turned);
    float side = gear == kGearReverse ? sideForce(app, angle, kept, kReverseAngleScale, kReverseForceScale)
                                      : sideForce(app, angle, kept, kGearAngleScale, kGearForceScale);
    const nfs::Extended most = fp::mul(f32(app, handling + kHandlingSideLimit), nfs::Extended(kSideLimitScale));
    if (!(most >= nfs::Extended(side)))
        side = float(most);

    const i32 brakeBits = signedBits(size(floatAt(app, car + kCarBrake)));
    const bool slow = signedBits(size(floatAt(app, car + kCarSpeedAlong))) < kBitsSlow;
    const i32 steering = i32(at(app, car + kCarSteering));
    const i32 steeringSize = steering < 0 ? i32(0u - u32(steering)) : steering;
    if (brakeBits < kBits0_02 && slow && steeringSize >= kFullLock)
        side = float(fp::mul(side, nfs::Extended(kFullLockShare)));
    else if (brakeBits < kBits0_015 && slow)
        side = float(fp::mul(side, nfs::Extended(kLightBrakeShare)));

    const float across = floatAt(app, axle + kAxleAcross);
    if (0.0 > nfs::Extended(across))
        side = !(-nfs::Extended(side) >= nfs::Extended(across)) ? across : float(-nfs::Extended(side));
    else
        side = across > side ? side : across;
    if (front)
    {
        if (handbrake && signedBits(size(floatAt(app, car + kCarSpeedAlong))) < kBits0_5)
            side = 0.0f;
        floatAt(app, axle + kAxleForceAcross) = float(fp::mul(side, nfs::Extended(kFrontSideShare)));
    }
    else
    {
        floatAt(app, axle + kAxleForceAcross) = float(fp::mul(side, nfs::Extended(kBackSideShare)));
    }
    put(app, axle + kAxleForceUp, 0);
    floatAt(app, axle + kAxleForceAlong) = float(f32(app, axle + kAxleDrive));

    slideAxle(app, car, axle);
    if (wheelsTurned)
        turnByWheels(app, axle, axle + kAxleForceAcross, axle + kAxleForceAlong);
    floatAt(app, car + (front ? kCarFrontSlip : kCarBackSlip)) = float(f32(app, axle + kAxleSlip));
    return AxleEnd::Slid;
}

/* fcomp's "not equal" on every value: unordered sets the flag too, so a NaN does not differ. */
bool differs(nfs::Extended a, nfs::Extended b) { return a < b || a > b; }

/* A float held at a bound, compared as the code does, as its bits' int. */
void holdBitsAtLeast(App* app, u32 a, i32 bits)
{
    const u32 value = at(app, a);
    put(app, a, i32(value) > bits ? value : u32(bits));
}

void holdBitsAtMost(App* app, u32 a, i32 bits)
{
    const u32 value = at(app, a);
    put(app, a, i32(value) > bits ? u32(bits) : value);
}

/* The setup's seven sliders back to their middle. */
void setupToMiddle(App* app, u32 setup)
{
    for (u32 i = 0; i < kSetupSliders; ++i)
        placeAt<u32>(app, setup + kSetupSlider + i * 4) = at(app, kDefaultSetup + i * 4);
}

/* The torque curve moved about its middle by the first slider. */
void tuneTorqueCurve(App* app, u32 handling, u32 sliders)
{
    const i32 middle = i32(at(app, handling + kHandlingRevsLimit) + at(app, handling + kHandlingRevsIdle)) / 2 / 256 + 3;
    const i32 top = i32(at(app, handling + kHandlingRevsLimit)) / 256 + 3;
    for (i32 i = 0; i < kTorquePoints; ++i)
    {
        const u32 point = handling + kHandlingTorque + u32(i) * 4;
        const float part = float(fp::mul(fp::mul(fp::add(setupF(app, sliders), nfs::Extended(kTorqueSliderShift)), nfs::Extended(kTorqueSliderScale)), f32(app, point)));
        const nfs::Extended position = fp::div(nfs::Extended(i32(u32(middle) - u32(i))), nfs::Extended(i32(u32(top) - u32(middle))));
        const float move = float(fp::mul(position, part));
        floatAt(app, point) = float(fp::add(f32(app, point), move));
    }
    const nfs::Extended share = fp::add(fp::mul(fp::sub(setupF(app, sliders), f32(app, kDefaultSetup)), nfs::Extended(kFirstSliderTopShare)), 1.0);
    floatAt(app, handling + kHandlingTopSpeed) = float(fp::mul(share, f32(app, handling + kHandlingTopSpeed)));
}

/* One gear's numbers in the car, from its ratio in the handling and the fourth slider. */
void tuneGear(App* app, u32 car, u32 handling, u32 sliders, u32 gear, bool tuned)
{
    const u32 ratio = handling + kHandlingRatios + gear * 4;
    const u32 shareBase = handling + kHandlingGearShare + gear * 4;
    const u32 inverse = car + kCarGearInverse + gear * 4;
    const u32 share = car + kCarGearShare + gear * 4;
    if ((std::uint8_t(gameSettings(app).raceFlags) & kRaceFlagTorque) != 0)
        holdBitsAtLeast(app, shareBase, kBits1);
    if (tuned && differs(setupF(app, sliders + kSliderFourth), f32(app, kDefaultSetup + kSliderFourth)))
        floatAt(app, ratio) = float(fp::mul(setupF(app, sliders + kSliderFourth), f32(app, ratio)));
    if ((at(app, ratio) & kBitsNotSign) != 0)
        floatAt(app, inverse) = float(fp::div(1.0, f32(app, ratio)));
    else
        floatAt(app, inverse) = 0.01f;
    floatAt(app, share) = float(fp::mul(fp::div(f32(app, ratio), f32(app, handling + kHandlingShareBase)), nfs::Extended(kGearShareScale)));
    floatAt(app, share) = float(fp::mul(f32(app, shareBase), f32(app, share)));
    const nfs::Extended revs = fp::mul(nfs::Extended(i32(at(app, handling + kHandlingRevsLimit))), f32(app, inverse));
    floatAt(app, car + kCarGearRevs + gear * 4) = float(fp::div(1.0, revs));
}

/* 0x4a78d6: the car's handling made for the race from the player's setup (seven sliders), when
 * the raceload makes the car.  The setup put back to the middle for a car with flag 2, over a link
 * and in the series.  A human player's car takes the handling's second set unless raceFlags has 4.
 * Each slider off its middle -- but over a link or in the series -- moves its part of the handling,
 * held to its range: the third +0x23c, +0x234 and +0x258; the second +0x1dc (the computer-drives
 * option a 20th more); the fifth +0x254 (a 20th less) and +0x294 by its square root; the sixth
 * +0x24c and +0x1c8; the first the torque's curve about its middle and +0x1c8; the simulation's
 * handling (raceFlags 1) has the curve and +0x1c8 by a constant and each gear's +0xd4 held to 1.
 * Then by the gear: its ratio by the fourth, its inverse (a 100th for none), its share, the limit's
 * revs by it; +0x1c8 by the fourth; the top gear's drag (+0x58c) from the torque at the top speed.
 * Always true. */
void tuneHandling(App* app, u32 car)
{
    if ((byte(app, car + kCarFlags) & kCarFlagSetupMiddle) != 0)
        setupToMiddle(app, at(app, car + kCarSetup));
    if (linkOrSeries(app))
        setupToMiddle(app, at(app, car + kCarSetup));
    const u32 setup = at(app, car + kCarSetup);
    const u32 sliders = setup + kSetupSlider;
    const u32 handling = at(app, car + kCarHandling);
    const bool tuned = !linkOrSeries(app);
    const bool computerDrives = gameSettings(app).raceOptionComputerDrives != 0;

    const u32 entry = at(app, car + kCarPlayer) * 0x6c;
    if (gameSettings(app).entryAt(entry).transmission == 1 && (std::uint8_t(gameSettings(app).raceFlags) & kRaceFlagFirstSet) == 0)
    {
        put(app, handling + 8, at(app, handling + 0xc));
        floatAt(app, handling + 0x1b8) = float(f32(app, handling + 0x1bc));
        for (u32 i = 0; i < 8; ++i)
        {
            floatAt(app, handling + i * 4 + 0x54) = float(f32(app, handling + i * 4 + 0x74));
            floatAt(app, handling + i * 4 + 0xd4) = float(f32(app, handling + i * 4 + 0xf4));
            floatAt(app, handling + i * 4 + 0x94) = float(f32(app, handling + i * 4 + 0xb4));
        }
    }

    const u32 third = sliders + kSliderThird;
    if (differs(setupF(app, third), f32(app, kDefaultSetup + kSliderThird)) && tuned)
    {
        floatAt(app, handling + 0x23c) = float(fp::mul(setupF(app, third), f32(app, handling + 0x23c)));
        const float grip = float(fp::add(fp::mul(fp::sub(setupF(app, third), f32(app, kDefaultSetup + kSliderThird)), f32(app, 0x53dc4c)), f32(app, kDefaultSetup + kSliderThird)));
        floatAt(app, handling + 0x234) = float(fp::mul(f32(app, handling + 0x234), grip));
        holdBitsAtLeast(app, handling + 0x234, 0x3eeb851f);
        holdBitsAtMost(app, handling + 0x234, 0x3f0f5c29);
        const float away = float(fp::mul(fp::sub(1.0, setupF(app, third)), f32(app, 0x53dc50)));
        const float scaled = float(fp::mul(away, f32(app, handling + 0x258)));
        floatAt(app, handling + 0x258) = float(fp::add(f32(app, handling + 0x258), scaled));
    }

    const u32 second = sliders + kSliderSecond;
    if (differs(setupF(app, second), f32(app, kDefaultSetup + kSliderSecond)) && tuned)
        floatAt(app, handling + 0x1dc) = float(fp::sub(f32(app, handling + 0x1dc), setupF(app, second)));
    if (computerDrives && tuned)
        floatAt(app, handling + 0x1dc) = float(fp::add(f32(app, handling + 0x1dc), f32(app, 0x53dc54)));
    holdBitsAtMost(app, handling + 0x1dc, 0x3f400000);
    holdBitsAtLeast(app, handling + 0x1dc, 0x3e99999a);

    const u32 fifth = sliders + kSliderFifth;
    if (differs(setupF(app, fifth), f32(app, kDefaultSetup + kSliderFifth)) && tuned)
    {
        floatAt(app, handling + 0x254) = float(fp::mul(setupF(app, fifth), f32(app, handling + 0x254)));
        holdBitsAtLeast(app, handling + 0x254, 0x3e99999a);
        holdBitsAtMost(app, handling + 0x254, 0x3f333333);
        const nfs::Extended root = frontend::simviews::squareRootOf(app, placeAt<u32>(app, fifth));
        floatAt(app, handling + 0x294) = float(fp::div(f32(app, handling + 0x294), nfs::Extended(root)));
    }
    if (computerDrives && tuned)
        floatAt(app, handling + 0x254) = float(fp::add(f32(app, handling + 0x254), f32(app, 0x53dc58)));

    const u32 sixth = sliders + kSliderSixth;
    if (differs(setupF(app, sixth), f32(app, kDefaultSetup + kSliderSixth)) && tuned)
    {
        const float scale = float(fp::add(fp::mul(fp::add(setupF(app, sixth), f32(app, 0x53dc5c)), f32(app, 0x53dc60)), 1.0));
        floatAt(app, handling + 0x24c) = float(fp::mul(f32(app, handling + 0x24c), scale));
        const nfs::Extended share = fp::add(fp::mul(fp::sub(setupF(app, sixth), f32(app, kDefaultSetup)), f32(app, 0x53dc64)), 1.0);
        floatAt(app, handling + kHandlingTopSpeed) = float(fp::div(f32(app, handling + kHandlingTopSpeed), share));
    }

    if (differs(setupF(app, sliders), f32(app, kDefaultSetup)) && tuned)
        tuneTorqueCurve(app, handling, sliders);

    if ((std::uint8_t(gameSettings(app).raceFlags) & kRaceFlagTorque) != 0)
    {
        for (i32 i = 0; i < kTorquePoints; ++i)
        {
            const u32 point = handling + kHandlingTorque + u32(i) * 4;
            floatAt(app, point) = float(fp::mul(f32(app, point), f32(app, 0x53dc74)));
        }
        floatAt(app, handling + kHandlingTopSpeed) = float(fp::mul(f32(app, handling + kHandlingTopSpeed), f32(app, 0x53dc78)));
    }

    for (u32 gear = 0; i32(gear) < i32(at(app, handling + kHandlingGears)); ++gear)
        tuneGear(app, car, handling, sliders, gear, tuned);

    if (differs(setupF(app, sliders + kSliderFourth), f32(app, kDefaultSetup + kSliderFourth)) && tuned)
        floatAt(app, handling + kHandlingTopSpeed) = float(fp::div(f32(app, handling + kHandlingTopSpeed), setupF(app, sliders + kSliderFourth)));

    // The top gear's drag, from the torque at the revs of the top speed.
    const u32 gears = at(app, handling + kHandlingGears) << 2;
    const i32 revs = fp::toInteger<i32>(fp::mul(f32(app, handling + kHandlingTopSpeed), f32(app, handling + gears + 0x90)));
    // port: past the curve's end the record's own numbers are read, as the code does, but none outside the record.
    constexpr i32 kFirstPoint = -i32(kHandlingTorque / 4), kLastPoint = i32((kHandlingBytes - kHandlingTorque) / 4) - 1;
    const i32 point = std::clamp(revs / 256, kFirstPoint, kLastPoint);
    float drag = floatAt(app, handling + kHandlingTorque + (u32(point) << 2));
    drag = float(fp::mul(drag, f32(app, car + gears + 0x568)));
    drag = float(fp::div(drag, f32(app, handling + gears + 0xd0)));
    if (tuned)
    {
        const nfs::Extended slider = fp::div(fp::add(1.0, setupF(app, setup + 0x54)), f32(app, 0x53dc80));
        floatAt(app, car + kCarDrag) = float(fp::div(drag, slider));
    }
    else
    {
        floatAt(app, car + kCarDrag) = float(fp::div(drag, f32(app, 0x53dc84)));
    }
    const nfs::Extended cube = fp::mul(fp::mul(fp::mul(f32(app, handling + kHandlingTopSpeed), f32(app, 0x53dc88)), f32(app, handling + kHandlingTopSpeed)), f32(app, handling + kHandlingTopSpeed));
    floatAt(app, car + kCarDrag) = float(fp::div(f32(app, car + kCarDrag), cube));
    floatAt(app, car + kCarDrag) = float(fp::mul(f32(app, car + kCarDrag), f32(app, 0x53dc8c)));
    // port: none for a top gear without a ratio or a top speed of 0 (a damaged file's), where the divisions give no
    // number: the car's place became none at the race's start, and every other car's two steps later.
    if (!std::isfinite(float(floatAt(app, car + kCarDrag))))
        floatAt(app, car + kCarDrag) = 0.0f;
}

/* 0x4a8bb9: the automatic gearbox's choice: 0 in reverse or neutral or for no change, 2 for a
 * player's car finished, else the gear it changes to.  The revs each gear would turn at (the
 * wheels' turn by its ratio) against the limit's 5/6 and 7/8 (up, but not past the top), and half
 * the limit (down: by one or two, by the throttle) -- with the wheels on the limit, or the brake
 * past 0.9, these; else only down by one. */
u32 gearChoice(App* app, u32 car)
{
    const std::uint8_t gear8 = byte(app, car + kCarGear);
    if (gear8 < 2)
        return 0;
    if ((byte(app, car + kCarFlags) & kCarFlagPlayer) != 0 && at(app, car + kCarRaceStage) == kRaceStageFinished)
        return 2;
    const u32 gear = gear8;
    const u32 handling = at(app, car + kCarHandling);
    const i32 limit = i32(at(app, handling + kHandlingRevsLimit));
    const i32 halfLimit = limit / 2;
    const i32 fiveSixths = i32(u32(limit) - u32(limit / 6));
    const i32 sevenEighths = i32(u32(limit) - u32(limit / 8));
    const float throttle = size(floatAt(app, car + kCarThrottle));
    const u32 gears = at(app, handling + kHandlingGears);
    const nfs::Extended lastGearTop = fp::mul(nfs::Extended(limit), f32(app, car + (gears << 2) + kCarGearInverse - 8));
    const u32 topGear = gears - 1 - (lastGearTop > f32(app, handling + kHandlingTopSpeed) ? 1 : 0);
    const bool belowTop = i32(gear) < i32(topGear);
    const u32 upGear = belowTop ? gear + 1 : gear;
    const u32 downOne = gear8 > 2 ? gear - 1 : gear;
    const u32 downTwo = gear8 > 3 ? gear - 2 : gear;
    const auto revsIn = [&](u32 inGear) {
        return fp::toInteger<i32>(fp::mul(f32(app, car + kCarWheelsTurn), f32(app, handling + kHandlingRatios + (inGear << 2))));
    };
    const i32 revs = revsIn(gear);
    const i32 revsDownOne = revsIn(downOne);
    const i32 revsDownTwo = revsIn(downTwo);
    const i32 revsSize = revs < 0 ? i32(0u - u32(revs)) : revs;

    // Down to a gear not the one it is in: the choice; else no change.
    const auto to = [&](u32 target) { return gear != target ? target : 0; };
    if (i32(at(app, car + kCarBrake)) <= kBits0_9 && revsSize <= limit)
    {
        if ((halfLimit > revsDownOne && downOne == 2)
            || (revsDownOne < fiveSixths && i32(downOne) > 2 && signedBits(throttle) < kBits0_1))
            return to(downOne);
        return 0;
    }
    if (revs > sevenEighths && belowTop)
        return to(upGear);
    const bool easedOff = signedBits(throttle) < kBits0_05;
    if (((halfLimit > revsDownTwo && downTwo == 2) || (revsDownTwo < fiveSixths && i32(downTwo) > 2)) && easedOff && gear != downTwo)
        return downTwo;
    // fcomp's "below" is !(>=) on every value: unordered sets it.
    if ((halfLimit > revsDownOne && downOne == 2 && !(nfs::Extended(throttle) >= nfs::Extended(kDownOneThrottle)))
        || (revsDownOne < fiveSixths && i32(downOne) > 2 && easedOff))
        return to(downOne);
    return 0;
}

/* A dot product (vertices', 0x4e01f0), as the x87 leaves it stored to a float. */
float dot(App* app, u32 a, u32 b)
{
    return float(vertices::dotProduct(app, a, b));
}

/* 0x4aa4f4: the car's speeds along its axes (dot products of its speed with two of its axes); the
 * clutch, the throttle and the axles' slip cleared.  The code then has a matching of the revs to
 * the speed which it cannot reach: its test wants neutral, its next the gear not neutral. */
void matchToSpeed(App* app, u32 car)
{
    floatAt(app, car + 0x4ec) = dot(app, car + kCarSpeed, car + 0x190);
    floatAt(app, car + kCarSpeedAlong) = dot(app, car + kCarSpeed, car + 0x1a8);
    put(app, car + kCarClutch, 0);
    put(app, car + kCarThrottle, 0);
    put(app, car + kCarFrontSlip, 0);
    put(app, car + kCarBackSlip, 0);
}

/* 0x4aa79f: the car's drive put back: +0x506 and the gear 2, +0x507 0 (the code has this for a
 * human player's car and for the others, the same) and its forces, speeds along the axes, the
 * clutch, the throttle and the axles' slip cleared. */
void resetDrive(App* app, u32 car)
{
    putByte(app, car + 0x506, 2);
    putByte(app, car + kCarGear, 2);
    putByte(app, car + 0x507, 0);
    for (const u32 cleared : { 0x2e8u, 0x2ecu, 0x2f0u, 0x2f4u, 0x2f8u, 0x2fcu, 0x4ecu, 0x4f0u, 0x4f4u, 0x4f8u, 0x4fcu, 0x500u,
                                 kCarClutch, kCarThrottle, kCarFrontSlip, kCarBackSlip, 0x2e4u })
        put(app, car + cleared, 0);
}

/* One vector scaled (vertices', 0x4e0050) into the result. */
void scaleVector(const float* vector, float scale, float* result)
{
    vertices::vec::scaleBy(1, vector, scale, result);
}

/* One vector less the other, or with it added, in place (vertices', 0x4e0000 and 0x4dffb0). */
template <bool Add>
void vectorWith(float* vector, const float* other)
{
    vertices::vec::offset<Add>(1, vector, other, vector);
}

/* A vector's part along the up axis taken off, scaled by `keep`, and put back: `part` the
 * caller's vector the steps work in. */
void dampUpPart(float* vector, const float* up, float* part, float along, float keep, const float* scaleFrom,
                float* scaleTo)
{
    scaleVector(up, along, part);
    vectorWith<false>(vector, part);
    scaleVector(scaleFrom, keep, scaleTo);
    vectorWith<true>(vector, part);
}

/* 0x4aa8e7: the car settled when it is all but stopped and upright: its speed's and its spin's
 * parts off the up axis damped -- by 0.94 and 0.98 at the race's start, else by 0.98 and 0.998
 * unless it hardly moves (two of the speeds' sizes under the constant). */
void settleCarDamped(App* app, u32 car)
{
    const u32 up = car + kCarUpAxis;
    if (i32(at(app, car + kCarRoadSpeed)) > kBits0_2)
        return;
    const nfs::Extended upward = f32(app, up + 4);
    const nfs::Extended lowest = nfs::Extended(kUprightLowest);
    if (!(upward >= lowest))
        return;
    const float rolling = floatAt(app, car + kCarRoadState);
    const auto speedUp = dot(app, car + 0xc0, up);
    const auto spinUp = dot(app, car + 0xd8, up);
    const float rollingSize = size(rolling), speedSize = size(speedUp), spinSize = size(spinUp);
    float keepSpeed = 0.94f, keepSpin = 0.98f;
    if (half(app, car + kCarRaceStarted) != 0)
    {
        const nfs::Extended still = nfs::Extended(kStillBelow);
        const nfs::Extended lastSum = fp::add(speedSize, spinSize);
        if (!(fp::add(rollingSize, speedSize) > still) && !(fp::add(rollingSize, spinSize) > still) && !(lastSum > still))
            return;
        keepSpeed = 0.98f;
        keepSpin = 0.998f;
    }
    // The vector the steps work in, the code's local.
    float part[3];
    const u32 speed = car + kCarSpeed, spin = car + kCarSpin;
    float* const speedAt = vertices::vec::floats(app, speed);
    float* const spinAt = vertices::vec::floats(app, spin);
    const float* const upAt = vertices::vec::floats(app, up);
    const auto alongSpeed = dot(app, up, speed);
    dampUpPart(speedAt, upAt, part, alongSpeed, keepSpeed, speedAt, speedAt);
    const auto alongSpin = dot(app, up, spin);
    dampUpPart(spinAt, upAt, part, alongSpin, keepSpin, part, part);
}

/* settleCarDamped; the value is 0 (no caller reads it). */
u32 settleCar(App* app, u32 car)
{
    settleCarDamped(app, car);
    return 0;
}

}  // namespace handling
}  // namespace nfs3hp
