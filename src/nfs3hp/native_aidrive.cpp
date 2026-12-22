#include "game_settings.h"
#include "native_ai_race.h"
#include "native_aidrive.h"
#include "native_aiplan.h"
#include "native_carstate.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_handling.h"
#include "native_pursuit.h"
#include "native_racestart.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "crt.h"
#include "port_conv.h"
#include "port_hud.h"
#include "port_sound_calls.h"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <type_traits>

#include "race_float.h"

/* The opponents' and the cops' driving, the middle of nfs3.exe's AI module
 * (0x404d30 to 0x408acb): the cops' Hot Pursuit -- their places at the start,
 * the racers they watch and clock, the siren and the roadblock a player's cop
 * calls, the pursuit started, kept up, ended and the bust, the state machine
 * that drives a cop (copDriver) -- the extra cars' (traffic and cops) coming
 * and going, the AI's tuning constants, and the computer's car's own physics:
 * its reverse timer and the stuck tests that start it, its engine's revs, its
 * pull and brake along the road, the way it heads for (its target, a slice
 * ahead, its lane), its steering on the road, backwards and off it, the step
 * that integrates its forces, the coast after the finish, the ride along with
 * the car it follows, and the per-frame step of every car the computer
 * drives (aiStep, which the car's physics calls, physics::carPhysics, where
 * its +0x200 has 2).  The game's code calls each function here by name.
 *
 * What these read of a car's record (0x9ac bytes, 0x5e1120 on): +0x1c its
 * slice on the track, +0x88 whether it is a ghost driven by its target, +0x89,
 * +0x8a whether it is held, +0x98 its place, +0xa4 its speed (world), +0xb8
 * its grip, +0xc0 its axes (a 3x3 matrix, the nose +0xd8), +0xe4 its spin,
 * +0x10c how upright it stands, +0x124 the road's axes under it, +0x160 the
 * track's kind and +0x18c its surface (0x5523d8's grip table), +0x164 the
 * race's stage (0 racing), +0x168, +0x1f0 its player, +0x200 its kind (1 a
 * racer, 2 the computer drives it, 4 a human's, 8, 0x10 traffic, 0x20 a cop),
 * +0x2bc its place in the race, +0x2c4 its state (3 finished, 4 busted),
 * +0x2e4..+0x2fc the step's acceleration and spin's change, +0x4e0..+0x4e8
 * the force in its axes, +0x4ec..+0x500 its speed and spin in its axes, the
 * driver's inputs +0x508.. (+0x509 the brake, +0x50b the gear, +0x50e the
 * siren's button, +0x512 the roadblock's), +0x528 its performance record
 * (0x5eabe0 + i * 0x4ac: gears, revs, the pull's table +0x2ec), +0x590 the
 * engine's revs, +0x5c0/+0x5c4 its skid, +0x620/+0x621 its AI flags, +0x624
 * the car it chases (a cop's) or follows, +0x628 its pursuit's record, +0x638
 * its lane, +0x64c the gear's change timer, +0x650 traffic's life, +0x658 its
 * reverses, +0x65c, +0x6d8 the player a traffic car is near, +0x6e0 a cop's
 * state, +0x6ec its timer, +0x6f0 how far over the limit a racer was clocked,
 * +0x710 a cop's flags (0x10 the siren, 0x40 the bust's grace), +0x714 its
 * roadblock, +0x720, +0x730 the racer nearest a cop, +0x734 the siren's
 * sound, +0x7b0 the speed it wants, +0x7b4 the lane's offset it wants, +0x7b8
 * the offset it has, +0x7bc its pull's share, +0x7c0 its speed along the road
 * (signed), +0x7c4 its size, +0x7c8 the offset it eases to, +0x7d0/+0x7d4 its
 * reverse's end and whether it reverses, +0x7d8 how long it has been stuck.
 *
 * Each is a typed function (the car, the cop, the slice as parameters, C++
 * locals, a result -- often what the code leaves in eax, a compare's status
 * word in ax or a callee's eax).  The x87's arithmetic is fp's, in the code's
 * order of operands, a float kept where the code stores one; a compare answers
 * as sahf and the jump read the status word (below, belowOrEqual, above: a NaN
 * below and equal).
 * The two switches go by the targets nfs3.exe's tables hold (0x404d14,
 * 0x405714).  The other typed files' functions are called as C++, the two of the AI that the port has as decompiled C++
 * (0x4064f0, 0x4070c0) among them. */
namespace nfs3hp
{
namespace aidrive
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
using nfs::s32;
using App = nfs::App;
using Float = nfs::Extended;
using i32 = std::int32_t;

// The race's: the players on this machine (1 a split screen), the second
// player's index, the race run backwards, the race's frame counter, whether
// the cars move yet, a Hot Pursuit option, the track's kind of AI, the
// traffic's lane voting on.
constexpr u32 kRaceFrame = 0x7d3684;
constexpr u32 kCarsMove = 0x7d3680;
// The cars: the cops (and their count), the racers, the humans' cars, the
// first car; the track's slices and their count; the roadblocks (0x50 each);
// the surfaces' grips (by surface and track's kind); the extra cars on the
// road.
constexpr u32 kCops = 0x5efc08, kCopCount = 0x553078, kRacers = 0x5efc48, kRacerCount = 0x5efda0;
constexpr u32 kHumans = 0x5efa48, kHumanCount = 0x5efda4, kFirstCar = 0x5efac8;
constexpr u32 kSlices = 0x5dd948, kSliceCount = 0x5dd940, kRoadblocks = 0x7dd850, kSurfaceGrips = 0x5523d8;
constexpr u32 kExtraCars = 0x56ebc0, kBustSpeed = 0x56ebb0;
// The game's random numbers (seed, product, multiplier).
constexpr u32 kSeed = 0x554f10, kProduct = 0x554f14, kMultiplier = 0x554f18;
// The AI's step: its length (1/32), the substeps, the heading's error (aiHeading's), the
// speed's damping, the force and turn handed to the step (three floats).
constexpr u32 kStep = 0x56ec58, kSubsteps = 0x56ec78, kHeadingError = 0x56ec60, kDamping = 0x56ec68;
constexpr u32 kPush = 0x56ec6c, kPushY = 0x56ec70, kPushZ = 0x56ec74;
// Called as C++: the cops' sounds, the lane votes (0x40de30), the car at rest settled, the dot product; the menu
// files' -- the opponents' pull and heading, the distance of two cars, a matrix transposed, the sirens, a turn skipped
// (native_frontend_sim*.cpp).

// A car's fields, as the header has them.
constexpr u32 kCarSlice = 0x1c, kCarNose = 0xd8, kCarMoving = 0x168, kCarKind = 0x200,
                kCarAiFlags = 0x620, kCarReverses = 0x658, kCarCopFlags = 0x710, kCarSirenSound = 0x734,
                kCarSirenButton = 0x50e, kCarLaneWanted = 0x7b4, kCarLaneOffset = 0x7b8,
                kCarSpeedSize = 0x7c4, kCarEasedOffset = 0x7c8, kCarReverseEnd = 0x7d0, kCarReversing = 0x7d4;
// +0x200's kinds: traffic, a cop.
constexpr u8 kKindTraffic = 0x10, kKindCop = 0x20;
// +0x620's: the siren's button held since its press, the reverse timed.
constexpr u8 kAiSirenHeld = 0x10, kAiTimedReverse = 0x40;
// +0x620's for traffic: placed on the road; counted among the extra cars on it.
constexpr u8 kAiOnRoad = 2, kAiOnRoadExtra = 4;
// A car's: held (+0x89), its speed (+0xa4), its life as traffic (+0x650), the human it is near
// (+0x6d8), the speed it wants (+0x7b0).
constexpr u32 kCarHeld = 0x89, kCarSpeed = 0xa4, kCarLife = 0x650, kCarNearHuman = 0x6d8, kCarSpeedWanted = 0x7b0;
// +0x621's: going against the race's way.
constexpr u8 kAi2Against = 0x10;
// +0x710's: the siren on, the bust's grace.
constexpr u8 kCopSiren = 0x10, kCopGrace = 0x40;
// +0x200's other kinds: a racer, the computer drives it, a human's.
constexpr u8 kKindRacer = 1, kKindComputer = 2, kKindHuman = 4;
// +0x621's: put back on the road as its pursuit is dropped.
constexpr u8 kAi2PutBack = 0x40;
// A car's: its place (+0x98), how upright (+0x10c), the race's stage (+0x164), its state
// (+0x2c4), its other AI flags (+0x621), the car it chases (+0x624), its pursuit's record (+0x628),
// a cop's state (+0x6e0), how far over the limit a racer was clocked (+0x6f0), the bust's grace's
// end (+0x720), the racer nearest a cop (+0x730).
constexpr u32 kCarPlace = 0x98, kCarUpright = 0x10c, kCarStage = 0x164, kCarState = 0x2c4, kCarAiFlags2 = 0x621,
                kCarChased = 0x624, kCarPursuit = 0x628, kCarCopState = 0x6e0, kCarClocked = 0x6f0,
                kCarGraceEnd = 0x720, kCarNearestRacer = 0x730;
// +0x2c4's: finished, busted.
constexpr u32 kStateFinished = 3, kStateBusted = 4;
// +0x6e0's: dropped from the pursuit; the chased car at its end, a computer's and a human's.
constexpr u32 kCopStateDropped = 2, kCopStateComputerEnd = 6, kCopStateHumanEnd = 7;
// A pursuit's record: its stage (+0x1c, 2 the bust) and its frames' end (+0x28).
constexpr u32 kPursuitStage = 0x1c, kPursuitEnd = 0x28, kPursuitBusting = 2;
// The pursuit's: joined (how 2: a chase); given up is airace::giveUpPursuitOf (0x401a80).
constexpr u32 kJoinChase = 2;
// 2.0 as a float's bits: how far over the limit a racer is chased.
constexpr i32 kTwoOverBits = 0x40000000;
// The bust's reach (a double, 7), how upright the cop stands (a double), the chase's reach (a
// double, 300); the grace's and the bust's frames.
constexpr double kBustReach = 7.0;  // [0x5361b4]
constexpr double kUprightEnough = 0.5;  // [0x5361bc]
constexpr double kChaseReach = 300.0;  // [0x5361c4]
constexpr u32 kGraceFrames = 0x18, kBustFrames = 0x280;

// A slice's record (36 bytes at [kSlices]): its point (16.16 integers, +0) and its right (signed
// bytes, +0x18..+0x1a).
constexpr u32 kSliceSize = 36, kSliceRight = 0x18;

// A car's: its forward speed (+0x4f4), its brake (+0x509: 0xff on), its performance (+0x528).
constexpr u32 kCarForwardSpeed = 0x4f4, kCarBrake = 0x509, kCarPerformance = 0x528;

/* fcomp's answers as sahf and the jump read them: a NaN (unordered) sets c0 and c3, so it is
 * below and equal; written so in C++ (not a < b), they agree with the x87 on every value. */
bool below(const Float& a, const Float& b) { return !(a >= b); }
bool belowOrEqual(const Float& a, const Float& b) { return !(a > b); }
bool above(const Float& a, const Float& b) { return a > b; }

u16 half(App* app, u32 a) { return app->getMemory<u16>(a); }

// The game's floats and doubles, as the x87 loads them.
Float f32(App* app, u32 a) { return Float(app->getMemory<float>(a)); }
Float f64(App* app, u32 a) { return Float(app->getMemory<double>(a)); }

/* 0x4e01f0 (vertices::dotProduct): the dot product of the vectors at a and b. */
Float dot(App* app, u32 a, u32 b)
{
    return Float(vertices::dotProduct(app, a, b));
}

/* 0x4965b0 (simopponents's): the distance from the place at a to the place at d. */
Float distance(App* app, u32 a, u32 d)
{
    return Float(frontend::simopponents::quickDistanceOf(app, a, d));
}

/* The distance's size the code's way: fldz; fcompp; jae -- the distance worked out again either
 * way, negated where the first was not over 0 (a NaN is). */
Float distanceApart(App* app, u32 a, u32 d)
{
    const auto first = distance(app, a, d);
    const bool over = below(Float(0.0), first);
    const auto again = distance(app, a, d);
    return over ? again : -again;
}

/* A float's bits. */
u32 floatBits(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* Three dwords from `from` to `to`, as movsd thrice copies them (the direction flag clear). */
void copy3(App* app, u32 from, u32 to)
{
    for (u32 i = 0; i < 12; i += 4)
        put(app, to + i, at(app, from + i));
}

/* The same into a vector of the caller's, the bits as they are. */
void copy3(App* app, u32 from, float* to)
{
    std::memcpy(to, &app->getMemory<float>(from), 3 * sizeof(float));
}

/* 0x4e0000 (vertices::offsetVectorList<false>) and 0x4dffb0 (<true>): the vector a less (or plus)
 * b, to `to` (one vector), on vectors the caller holds (the game's through vertices::vec::floats). */
void subtractVectors(const float* a, const float* b, float* to)
{
    vertices::vec::offset<false>(1, a, b, to);
}

void addVectors(const float* a, const float* b, float* to)
{
    vertices::vec::offset<true>(1, a, b, to);
}

/* The game's floats at `address`. */
float* floatsAt(App* app, u32 address)
{
    return vertices::vec::floats(app, address);
}

/* 0x40e160 (aiplan::nodeAhead): the slice `count` on from car's. */
u32 sliceAhead(App* app, u32 car, u32 count)
{
    const u32 slice = aiplan::nodeAhead(app, car, count);
    return slice;
}

// The look ahead by the pace (stdcall: 1.7 as a float's bits, 4 to 20 slices), the slices where the
// track's kind 0 takes it as it is, the curve past which the road no longer keeps straight (a
// double, 0.7).
constexpr u32 kPaceScaleBits = 0x3fd9999a, kPaceLeast = 4, kPaceMost = 0x14;
constexpr double kStraightCurve = 0.7;  // [0x53628c]
constexpr i32 kPaceFirstSlice = 0x225, kPaceLastSlice = 0x235;

/* 0x40e1b0 (aiplan::nodeAheadBySpeed): the slice car's pace gives, 1.7 by it, 4 to 20 on. */
u32 sliceByPace(App* app, u32 car)
{
    float scale;
    std::memcpy(&scale, &kPaceScaleBits, sizeof scale);
    const u32 slice =
        aiplan::nodeAheadBySpeed(app, car, scale, i32(kPaceLeast), i32(kPaceMost));
    return slice;
}

/* 0x40ef70 (aiplan::directionDot): the road's curve at slice `at` against slice `from`. */
Float sliceCurve(App* app, u32 from, u32 to)
{
    const Float curve = aiplan::directionDot(app, from, to);
    return curve;
}

/* 0x4e0050 (vertices::scaleVectorsBy): the vector `from` scaled by `by` to `to` (one vector, the
 * caller's). */
void scaleVector(const float* from, float by, float* to)
{
    vertices::vec::scaleBy(1, from, by, to);
}

// A car's: its axes (+0xc0, nine floats), the road's axes under it (+0x124, across first).
constexpr u32 kCarAxes = 0xc0, kCarRoadAxes = 0x124;
// A car's +8.
constexpr u32 kCarEight = 8;

/* Whether car is a racer ([+0x200] 1) in `state` ([+0x2c4]: 3 finished, 4 busted). */
bool racerIn(App* app, u32 car, u32 state)
{
    return (byte(app, car + kCarKind) & kKindRacer) != 0 && at(app, car + kCarState) == state;
}

/* 0x40e120 (aiplan::nodesBetween): the gap from slice `from` to slice `to`. */
i32 sliceGap(App* app, u32 from, u32 to)
{
    const i32 gap = aiplan::nodesBetween(app, from, to);
    return gap;
}

// The slices within which a car counts as near.
constexpr i32 kNearSlices = 0x32;

/* 0x4dfd56 (__CHP): `value` chopped to an integer, towards 0. */
Float chop(App*, const Float& value)
{
    return fp::chop(value);
}

/* 0x4064f0 (simopponents's): an opponent's pull for car. */
Float pullOf(App* app, u32 car)
{
    return Float(frontend::simopponents::enginePullOf(app, car));
}

}  // namespace

// The start's slices behind the start: two, three for the fifth cop on.  A slice's record's
// lanes (+0x13, the low nibble) and its right width (+0x1b).  The place's across by the width
// (<< 15).  Its up and ahead (floats, fistp'd: 0x8000, 98304).  The cops' places by i % 4 (the
// code's table of targets).
constexpr u32 kSliceLanes = 0x13, kSliceRightWidth = 0x1b;
constexpr float kStartAhead = 98304.0f;  // [0x5361ac]
constexpr float kStartUp = 32768.0f;  // [0x5361b0]
// The code's targets that tell the places apart (nfs3.exe 0x404de6, 0x404dea, 0x404df4, 0x404dfa: the last the
// fourth place's, any other) and their table by i % 4 (nfs3.exe 0x404d14).
constexpr u32 kStartAll = 0x404de6, kStartMirrored = 0x404dea, kStartHalf = 0x404df4, kStartHalfMirrored = 0x404dfa;
constexpr u32 kStartTable[4] = {kStartAll, kStartMirrored, kStartHalf, kStartHalfMirrored};

/* The up's integer of a cop's start place, what placeCopAtStart's code leaves in eax. */
u32 startUp(App* app) { return u32(fp::toInteger<i32>(Float(kStartUp))); }

/* 0x404d30: cop's start (Hot Pursuit): found among the cops ([kCops], [kCopCount]) at index i,
 * its slice ([+0x1c]) is the start's (0, or the grid's first place's run backwards, worked out in
 * the code's frame), and the slice two behind it (three for the fifth cop on) goes to `sliceOut`;
 * its place `placeOut`: across by the slice's right width times its lanes, all of it, mirrored,
 * half of it or half of it mirrored by i % 4 (the table at 0x404d14); up 0x8000 and ahead 98304
 * whether found or not.  The grid's place (racestart::gridPlaceOf) to
 * locals. */
void host::placeCopAtStart(App* app, u32 cop, u32* sliceOut, u32* placeOut)
{
    placeOut[0] = 0;
    for (i32 i = 0; i < i32(at(app, kCopCount)); ++i)
    {
        if (at(app, kCops + u32(i) * 4) != cop)
            continue;
        put(app, cop + kCarSlice, 0);
        if (gameSettings(app).backwards != 0)
        {
            u32 gridSlice, gridWhere[3];
            racestart::host::gridPlaceOf(app, 0, &gridSlice, gridWhere);
            put(app, cop + kCarSlice, gridSlice);
        }
        else
            put(app, cop + kCarSlice, 0);
        const auto slice = sliceAhead(app, cop, i >= 4 ? u32(-3) : u32(-2));
        *sliceOut = slice;
        const u32 record = at(app, kSlices) + slice * kSliceSize;
        const u32 across = u32(i32(u32(byte(app, record + kSliceRightWidth)) << 15)
                                   * i32(byte(app, record + kSliceLanes) & 0xf));
        const u32 target = kStartTable[i % 4];
        const auto half = [](u32 value) { return u32(i32(value - u32(i32(value) >> 31)) >> 1); };
        if (target == kStartAll)
            placeOut[0] = across;
        else if (target == kStartMirrored)
        {
            placeOut[0] = across;
            placeOut[0] = u32(0) - across;
        }
        else if (target == kStartHalf)
            placeOut[0] = half(across);
        else
            placeOut[0] = half(u32(0) - across);
        break;
    }
    const u32 ahead = u32(fp::toInteger<i32>(Float(kStartAhead)));
    placeOut[2] = ahead;
    placeOut[1] = startUp(app);
}

void placeCopAtStart(App* app, u32 cop, u32 sliceOut, u32 placeOut)
{
    host::placeCopAtStart(app, cop, &app->getMemory<u32>(sliceOut), &app->getMemory<u32>(placeOut));
}

// A player's cop's roadblock button (+0x512) and its press held (+0x513), its player (+0x1f0),
// its lane (+0x638), its roadblock (+0x714).  A roadblock's record (0x50 bytes at kRoadblocks):
// up (+0), its end (+0x4c).  Its frames up.  The cops' sounds: down, still up, set up.
constexpr u32 kCarRoadblockButton = 0x512, kCarRoadblockHeld = 0x513, kCarPlayer = 0x1f0, kCarLane = 0x638,
                kCarRoadblock = 0x714;
constexpr u32 kRoadblockSize = 0x50, kRoadblockEnd = 0x4c, kRoadblockFrames = 0xc0;
constexpr u32 kSoundRoadblockDown = 0x11, kSoundRoadblockUp = 0x12, kSoundRoadblockSet = 0x10;
// The roadblock taken down and set up (a siren off and on, 0x4c9f50 and 0x4c9dd0, simviews's); the
// radio told its side (pursuit::radioStoppedOf, 0x40b9c0).

/* 0x404e40: a player's cop calls a roadblock ([+0x512], its button, once a press: [+0x513]).  Its
 * roadblock ([kRoadblocks] + 0x50 * [+0x714]) up already: taken down if its time is past
 * ([+0x4c], 0x4c9f50), and the cops' sound 0x11 or, still up, 0x12; else set up at its slice in
 * its lane for 0xc0 frames (0x4c9dd0), 0x40b9c0 told the side (0 to 2 by its lane, the other way
 * round in a race run backwards), and the sound 0x10 -- each sound only for this machine's
 * player, or when one player plays. */
void callRoadblockFor(App* app, u32 cop)
{
    const u8 button = byte(app, cop + kCarRoadblockButton);
    if (button == 0)
    {
        putByte(app, cop + kCarRoadblockHeld, 0);
        return;
    }
    if (byte(app, cop + kCarRoadblockHeld) != 0)
        return;
    const u32 index = at(app, cop + kCarRoadblock);
    const u32 block = index * kRoadblockSize;
    u32 sound = kSoundRoadblockUp;
    if (at(app, kRoadblocks + block) != 0)
    {
        if (i32(at(app, kRaceFrame)) >= i32(at(app, kRoadblocks + block + kRoadblockEnd)))
        {
            frontend::simviews::sirenOff(app, index);
            sound = kSoundRoadblockDown;
        }
    }
    else
    {
        const u32 lane = at(app, cop + kCarLane);
        u32 side = i32(lane) < 6 ? 0 : i32(lane) > 7 ? 2 : 1;
        if (gameSettings(app).backwards != 0)
            side = 2 - side;
        frontend::simviews::sirenOn(app, at(app, cop + kCarRoadblock),
                                                                   at(app, cop + kCarSlice), lane,
                                                                   at(app, kRaceFrame) + kRoadblockFrames);
        pursuit::radioStoppedOf(app, cop, side);
        sound = kSoundRoadblockSet;
    }
    if (gameSettings(app).localPlayer == at(app, cop + kCarPlayer) || i32(gameSettings(app).playMode) <= 1)
        port::copEffectPlayed(app, i32(sound));
    putByte(app, cop + kCarRoadblockHeld, 1);
}

/* 0x404f80: a player's cop's siren switched by its button ([+0x50e]), once a press ([+0x620]
 * 0x10 held): the siren's flag ([+0x710] 0x10) turned over, its sound ([+0x734]) 1 as it comes
 * on, 0 as it goes off. */
void switchSiren(App* app, u32 cop)
{
    if (byte(app, cop + kCarSirenButton) == 0)
    {
        putByte(app, cop + kCarAiFlags, byte(app, cop + kCarAiFlags) & ~kAiSirenHeld);
        return;
    }
    if ((byte(app, cop + kCarAiFlags) & kAiSirenHeld) != 0)
        return;
    const u8 flags = byte(app, cop + kCarCopFlags);
    if ((flags & kCopSiren) != 0)
    {
        put(app, cop + kCarSirenSound, 0);
        putByte(app, cop + kCarCopFlags, flags & ~kCopSiren);
    }
    else
    {
        put(app, cop + kCarSirenSound, 1);
        putByte(app, cop + kCarCopFlags, flags | kCopSiren);
    }
    putByte(app, cop + kCarAiFlags, byte(app, cop + kCarAiFlags) | kAiSirenHeld);
}

// The map's kinds of a racer: busted, finished, as it is, near, the nearest, the one chased.
constexpr u32 kMapBusted = 1, kMapFinished = 2, kMapRacer = 3, kMapNear = 4, kMapNearest = 5, kMapChased = 7;
// A gap no racer's is.  The map's label set (port::hud::labelTextSet).
constexpr i32 kNoGap = 0x186a0;

/* 0x485180: racer `index` (its record) on player's map as `kind`. */
void showOnMap(App* app, u32 player, u32 index, u32 kind, u32 racer)
{
    port::hud::labelTextSetOf(app, player, index, kind, racer);
}

/* 0x404ff0: cop watches the racers ([kRacers]): the nearest of them within 50 slices (the gap,
 * the distance of the places breaking a tie) to [+0x730]; where this machine's player drives it
 * (one player, or the camera's car, 0x422bd0) each racer goes on the map (finished, busted, near,
 * the one it chases, as it is) and, where it chases none, the nearest. */
void watchRacersFor(App* app, u32 cop)
{
    const bool onePlayer = gameSettings(app).playMode == 1;
    const u32 player = onePlayer ? at(app, cop + kCarPlayer) : 0;
    bool shown = true;
    if (!onePlayer)
    {
        const u32 camera = carstate::targetOfCamera(app, 0);
        shown = camera == cop;
    }
    put(app, cop + kCarNearestRacer, 0);
    const u32 copSlice = at(app, cop + kCarSlice);
    i32 nearestGap = kNoGap;
    u32 nearestIndex = 0;  // set where [+0x730] is, before it is read
    const auto show = [&](u32 index, u32 kind, u32 racer) {
        if (!shown)
            return;
        showOnMap(app, player, index, kind, racer);
    };
    for (i32 i = 0; i < i32(at(app, kRacerCount)); ++i)
    {
        const u32 racer = at(app, kRacers + u32(i) * 4);
        if (racerIn(app, racer, kStateFinished) || racerIn(app, racer, kStateBusted))
        {
            show(u32(i), racerIn(app, racer, kStateFinished) ? kMapFinished : kMapBusted, racer);
            continue;
        }
        const auto first = sliceGap(app, at(app, racer + kCarSlice), copSlice);
        const auto gap = sliceGap(app, at(app, racer + kCarSlice), copSlice);
        const u32 gapSlices = first > 0 ? u32(gap) : u32(0) - u32(gap);
        u32 kind = kMapRacer;
        if (i32(gapSlices) <= kNearSlices)
        {
            kind = kMapNear;
            bool nearest = false;
            if (i32(gapSlices) < nearestGap)
            {
                nearestGap = i32(gapSlices);
                nearest = true;
            }
            else if (i32(gapSlices) == nearestGap)
            {
                // As near as the nearest: the nearer of the two by distance.
                const auto mine = distanceApart(app, racer + kCarPlace, cop + kCarPlace);
                const float mineF = float(mine);
                const auto theirs =
                    distanceApart(app, at(app, cop + kCarNearestRacer) + kCarPlace, cop + kCarPlace);
                const float theirsF = float(theirs);
                nearest = below(Float(mineF), Float(theirsF));
            }
            if (nearest)
            {
                nearestIndex = u32(i);
                put(app, cop + kCarNearestRacer, racer);
            }
        }
        if (racer == at(app, cop + kCarChased))
            kind = kMapChased;
        show(u32(i), kind, racer);
    }
    const u32 nearest = at(app, cop + kCarNearestRacer);
    if (nearest != 0 && at(app, cop + kCarChased) == 0)
        show(nearestIndex, kMapNearest, nearest);
}

// A racer's place in the race (+0x2bc); none better than this.  The frames after which the cop
// jumps behind the leader.
constexpr u32 kCarRacePlace = 0x2bc;
constexpr i32 kNoPlace = 0x2710, kJumpAfterFrames = 0x480;

/* Whether the racer is out of the chase: finished or busted. */
bool racerOut(App* app, u32 racer)
{
    return racerIn(app, racer, kStateFinished) || racerIn(app, racer, kStateBusted);
}

/* 0x405220: cop put back behind the race's leader: the racer of the best place ([+0x2bc]) not
 * finished or busted; in a one-player Hot Pursuit with the option on after the first 0x480
 * frames, the cop's slice the one before the leader's; then put back on the road (0x429100) where
 * `putBack` asks it or a leader was found. */
void jumpBehind(App* app, u32 cop, bool putBack)
{
    i32 best = kNoPlace, leader = -1;
    for (i32 i = 0; i < i32(at(app, kRacerCount)); ++i)
    {
        const u32 racer = at(app, kRacers + u32(i) * 4);
        if (racerOut(app, racer))
            continue;
        const i32 place = i32(at(app, racer + kCarRacePlace));
        if (best > place)
        {
            best = place;
            leader = i;
        }
    }
    if (gameSettings(app).playMode == 0 && gameSettings(app).raceOptionPursuit != 0
        && i32(at(app, kRaceFrame)) > kJumpAfterFrames && leader > -1)
    {
        u32 slice = at(app, at(app, kRacers + u32(leader) * 4) + kCarSlice) - 1;
        if (i32(slice) < 0)
            slice += at(app, kSliceCount);
        put(app, cop + kCarSlice, slice);
    }
    if (putBack || leader > -1)
        racestart::resetCarOf(app, cop);
}

/* 0x40ed40 (aiplan::trafficSpeed): slice's speed. */
Float sliceSpeed(App* app, u32 slice)
{
    const float speed = aiplan::trafficSpeed(app, slice);
    return Float(speed);
}

// A pursuit's record: marked for the racer clocked past 2 over (+0x14).
constexpr u32 kPursuitClocked = 0x14;

/* 0x4052e0: cop clocks the racers within 50 slices of it: how far each goes over its slice's
 * speed (0x40ed40), the most of it kept in the racer's [+0x6f0]; past 2 (its bits compared as an
 * integer, as the code does), its pursuit's record ([+0x628]) marked ([+0x14] 1). */
void clockRacersFor(App* app, u32 cop)
{
    const u32 copSlice = at(app, cop + kCarSlice);
    for (i32 i = 0; i < i32(at(app, kRacerCount)); ++i)
    {
        const u32 racer = at(app, kRacers + u32(i) * 4);
        if (racerOut(app, racer))
            continue;
        const auto gap = sliceGap(app, at(app, racer + kCarSlice), copSlice);
        const u32 size = gap <= 0 ? u32(0) - u32(gap) : u32(gap);
        if (i32(size) > kNearSlices)
            continue;
        const auto speed = sliceSpeed(app, at(app, racer + kCarSlice));
        const float over = float(fp::sub(f32(app, racer + kCarSpeedSize), speed));
        const u32 clocked = belowOrEqual(f32(app, racer + kCarClocked), Float(over)) ? floatBits(over)
                                                                                    : at(app, racer + kCarClocked);
        put(app, racer + kCarClocked, clocked);
        if (i32(clocked) > kTwoOverBits)
        {
            const u32 racerPursuit = at(app, racer + kCarPursuit);
            if (at(app, racerPursuit + kPursuitClocked) == 0)
                put(app, racerPursuit + kPursuitClocked, 1);
        }
    }
}

/* 0x4053b0: a cop with its siren on and no one to chase starts after the racer nearest it
 * ([+0x730]) where it was clocked past 2 over ([+0x6f0], a float's bits compared as an integer,
 * as the code does: any NaN with its sign clear is past) and is not finished or busted
 * (0x4018b0, airace::joinPursuitOf, kind 2). */
void startChase(App* app, u32 cop)
{
    if ((byte(app, cop + kCarCopFlags) & kCopSiren) == 0 || at(app, cop + kCarChased) != 0)
        return;
    const u32 racer = at(app, cop + kCarNearestRacer);
    if (racer == 0 || i32(at(app, racer + kCarClocked)) <= kTwoOverBits || racerIn(app, racer, kStateFinished)
        || racerIn(app, racer, kStateBusted))
        return;
    airace::joinPursuitOf(app, kJoinChase, cop, racer, 0.0f);
}

/* Whether the car cop chases ([+0x624]) is at its own car's end: a human's in state 7, a
 * computer's in state 6 ([+0x6e0]) -- the code inlines it three times. */
bool chasedAtEnd(App* app, u32 cop)
{
    const u32 chased = at(app, cop + kCarChased);
    const bool human = (byte(app, chased + kCarKind) & kKindHuman) != 0;
    return at(app, chased + kCarCopState) == (human ? kCopStateHumanEnd : kCopStateComputerEnd);
}

/* 0x405430: whether cop busts the car it chases: within 7 of it, the car no faster than
 * [kBustSpeed], the race under way and the cop upright -- the first time (0x4127b0) a grace of
 * 0x18 frames ([+0x720], [+0x710] 0x40), after it the pursuit's record ([+0x628]) set to 2 with
 * 0x280 frames ([+0x28]) and the bust where the car is at its end; out of reach the grace is
 * gone, and a pursuit at 2 busts where the car is at its end and the frames are up. */
bool busts(App* app, u32 cop)
{
    if (at(app, cop + kCarChased) == 0)
        return false;
    const u32 pursuit = at(app, cop + kCarPursuit);
    if (at(app, pursuit + kPursuitStage) == kPursuitBusting && chasedAtEnd(app, cop))
        return true;
    const auto distance = distanceApart(app, at(app, cop + kCarChased) + kCarPlace, cop + kCarPlace);
    const Float apart = Float(float(distance));
    bool inReach = false;
    if (below(apart, Float(kBustReach)))
    {
        const u32 chased = at(app, cop + kCarChased);
        if (belowOrEqual(f32(app, chased + kCarSpeedSize), f32(app, kBustSpeed)) && half(app, cop + kCarStage) == 0)
            inReach = above(f32(app, cop + kCarUpright), Float(kUprightEnough));
    }
    if (inReach)
    {
        if ((byte(app, cop + kCarCopFlags) & kCopGrace) != 0)
        {
            const u32 frame = at(app, kRaceFrame);
            if (i32(frame) > i32(at(app, cop + kCarGraceEnd)))
            {
                put(app, pursuit + kPursuitStage, kPursuitBusting);
                put(app, pursuit + kPursuitEnd, frame + kBustFrames);
                if (chasedAtEnd(app, cop))
                    return true;
            }
        }
        else
        {
            // (0x4127b0 only compares the car's flags, which no caller tests.)
            put(app, cop + kCarGraceEnd, at(app, kRaceFrame) + kGraceFrames);
            putByte(app, cop + kCarCopFlags, byte(app, cop + kCarCopFlags) | kCopGrace);
        }
        return false;
    }
    putByte(app, cop + kCarCopFlags, byte(app, cop + kCarCopFlags) & ~kCopGrace);
    return at(app, pursuit + kPursuitStage) == kPursuitBusting && chasedAtEnd(app, cop)
           && i32(at(app, kRaceFrame)) > i32(at(app, pursuit + kPursuitEnd));
}

/* 0x405630: a pursuit's step: with the siren on, the car chased within 300 and not finished,
 * whether it is busted (busts); else the pursuit given up (0x401a80) and 0. */
bool chaseStep(App* app, u32 cop)
{
    bool keep = false;
    if ((byte(app, cop + kCarCopFlags) & kCopSiren) != 0)
    {
        const auto distance = distanceApart(app, at(app, cop + kCarChased) + kCarPlace, cop + kCarPlace);
        if (belowOrEqual(Float(float(distance)), Float(kChaseReach)))
            keep = !racerIn(app, at(app, cop + kCarChased), kStateFinished);
    }
    if (keep)
        return busts(app, cop);
    airace::giveUpPursuitOf(app, cop);
    return false;
}

/* 0x4056e0: car's pursuit dropped: the computer no longer drives it ([+0x200] 2), its state 2
 * ([+0x6e0]), its pursuit's record's 0; put back on the road (0x429100) where its flag says
 * ([+0x621] 0x40). */
void dropChase(App* app, u32 car)
{
    putByte(app, car + kCarKind, byte(app, car + kCarKind) & ~kKindComputer);
    const u32 pursuit = at(app, car + kCarPursuit);
    put(app, car + kCarCopState, kCopStateDropped);
    put(app, pursuit + kPursuitStage, 0);
    if ((byte(app, car + kCarAiFlags2) & kAi2PutBack) != 0)
        racestart::resetCarOf(app, car);
}

// A cop's states (+0x6e0) by the code's table of targets (0x405714): the start (and any past 7),
// driving, a racer's driving, patrolling, chasing, the bust, out of the race, the end.
constexpr u32 kCopStart = 0x40575a, kCopDriving = 0x4057af, kCopRacing = 0x4057c2, kCopPatrol = 0x40583b,
                kCopChasing = 0x405888, kCopBusting = 0x4058ea, kCopOut = 0x405920, kCopEnd = 0x4059b0;
// The table by state (nfs3.exe 0x405714).
constexpr u32 kCopStateTable[8] = {kCopStart, kCopDriving, kCopRacing, kCopPatrol, kCopChasing, kCopBusting, kCopOut,
                                   kCopEnd};
constexpr u32 kCopStateRacing = 2, kCopStatePatrol = 3, kCopStateChasing = 4, kCopStateBust = 5,
                kCopStateOut = 6, kCopStateEnd = 7;
// A cop's timer (+0x6ec), its frames out of the race; its pursuit's record's say to drop it (+0x2c).
constexpr u32 kCarCopTimer = 0x6ec, kCopOutFrames = 0x140, kPursuitKept = 0x2c;
// Upright enough (a double) and slow enough (a double) to leave the race's end.
constexpr double kCopUpright = 0.9;  // [0x5361cc]
constexpr double kCopSlow = 3.0;  // [0x5361d4]
/* 0x405740: a cop's driver, by its state [+0x6e0] through the table at 0x405714: 0 the start (3
 * for a cop, its chase cleared; 2 else); 1 driving; 2 a racer's driving (with the lanes' votes, or
 * the three slices), 6 with 0x140 frames once the pursuit's say says so; 3 patrolling and 4
 * chasing (the racers watched and clocked, the siren, the roadblock, the pursuit started -- to 4
 * -- or kept up, 5 on a bust, 3 again without one to chase); 5 the bust (back to 3 at its end); 6
 * out of the race (7 or dropped once it stands upright and slow, or its time is up); 7 the end (to
 * 2 and put back where the say is no, dropped where its record says).  The store after state 0's
 * ret (0x405791) is never reached: nothing jumps there, the table neither. */
void driveCop(App* app, u32 cop)
{
    // The cops' watch: the racers clocked and watched, the siren, the roadblock.
    const auto watch = [&] {
        airace::findLeaderOf(app, cop);
        aiplan::findCarSlices(app, cop);
        clockRacersFor(app, cop);
        watchRacersFor(app, cop);
        switchSiren(app, cop);
        callRoadblockFor(app, cop);
    };
    const u32 state = at(app, cop + kCarCopState);
    switch (state <= 7 ? kCopStateTable[state] : kCopStart)
    {
    default:  // kCopStart; its compare of the play mode for this machine's player is never used
        if ((byte(app, cop + kCarKind) & kKindCop) != 0)
        {
            put(app, cop + kCarChased, 0);
            put(app, cop + kCarCopState, kCopStatePatrol);
        }
        else
            put(app, cop + kCarCopState, kCopStateRacing);
        break;
    case kCopDriving:
        airace::findLeaderOf(app, cop);
        aiplan::findCarSlices(app, cop);
        break;
    case kCopRacing:
    {
        airace::findLeaderOf(app, cop);
        if (gameSettings(app).raceOptionLaneVotes != 0)
        {
            aiplan::beginPlanning(app, cop);
            pursuit::scoreLaneOf(app, cop);
            aiplan::pickLane(app, cop);
            pursuit::growLaneTimesBy(app);
            frontend::simopponents::laneSteer(app, cop);
        }
        else
            aiplan::findCarSlices(app, cop);
        // The pursuit's say: whether it has the car pulled over.
        if (airace::pulledOverOf(app, cop) != 0)
        {
            const u8 kind = byte(app, cop + kCarKind);
            put(app, cop + kCarCopState, kCopStateOut);
            put(app, cop + kCarCopTimer, at(app, kRaceFrame) + kCopOutFrames);
            putByte(app, cop + kCarKind, kind | kKindComputer);
        }
        break;
    }
    case kCopPatrol:
        watch();
        startChase(app, cop);
        if (at(app, cop + kCarChased) != 0)
            put(app, cop + kCarCopState, kCopStateChasing);
        break;
    case kCopChasing:
    {
        watch();
        const auto bust = chaseStep(app, cop);
        if (bust)
        {
            put(app, cop + kCarCopState, kCopStateBust);
            airace::copStopsByDone(app, cop);
        }
        if (at(app, cop + kCarChased) == 0)
            put(app, cop + kCarCopState, kCopStatePatrol);
        break;
    }
    case kCopBusting:
    {
        airace::findLeaderOf(app, cop);
        put(app, cop + kCarSpeedWanted, 0);
        aiplan::brakeToStopDone(app, cop);
        // A bust's end.
        if (airace::stopOverOf(app, cop))
            put(app, cop + kCarCopState, kCopStatePatrol);
        break;
    }
    case kCopOut:
    {
        airace::findLeaderOf(app, cop);
        aiplan::findCarSlices(app, cop);
        pursuit::stopAtRoadside(app, cop);
        pursuit::addLaneTime(app, cop);
        frontend::simopponents::laneSteer(app, cop);
        if (half(app, cop + kCarStage) != 0)
            break;
        const Float upright = f32(app, cop + kCarUpright);
        if (!above(upright, Float(kCopUpright)))
            break;
        const Float speed = f32(app, cop + kCarSpeedSize);
        if (!below(speed, Float(kCopSlow)))
        {
            if (i32(at(app, kRaceFrame)) <= i32(at(app, cop + kCarCopTimer)))
                break;
        }
        const u32 pursuit = at(app, cop + kCarPursuit);
        if (at(app, pursuit + kPursuitKept) != 0)
        {
            put(app, cop + kCarCopState, kCopStateEnd);
            break;
        }
        dropChase(app, cop);
        break;
    }
    case kCopEnd:
    {
        airace::findLeaderOf(app, cop);
        put(app, cop + kCarSpeedWanted, 0);
        aiplan::brakeToStopDone(app, cop);
        aiplan::brakeToStopDone(app, cop);
        const bool pulledOver = airace::isPulledOver(app, cop);
        if (!pulledOver)
        {
            const u8 kind = byte(app, cop + kCarKind);
            put(app, cop + kCarCopState, kCopStateRacing);
            putByte(app, cop + kCarKind, kind & ~kKindComputer);
            racestart::resetCarOf(app, cop);
        }
        const u32 pursuit = at(app, cop + kCarPursuit);
        if (at(app, pursuit + kPursuitKept) == 0)
            dropChase(app, cop);
        break;
    }
    }
}

// How near counts: the smaller gap's share (a float, a quarter) and the reach (a float, 366).
constexpr float kNearShare = 0.25f;  // [0x5361dc]
constexpr float kNearReach = 366.0f;  // [0x5361e0]

/* The size of a float the code's way: fldz; fcomp; jae -- the value itself where 0 is below it
 * (or it is a NaN), else negated. */
float sizeOf(float value)
{
    return below(Float(0.0), Float(value)) ? value : float(-Float(value));
}

/* 0x405a20: whether the place at `place` is near car (none for no car): the bigger of the two
 * gaps across the ground (x, z) and a quarter of the smaller, rounded to a float, at most 366. */
bool nearPlace(App* app, u32 place, u32 car)
{
    if (car == 0)
        return false;
    const float acrossZ = sizeOf(float(fp::sub(f32(app, place + 8), f32(app, car + kCarPlace + 8))));
    const float acrossX = sizeOf(float(fp::sub(f32(app, place), f32(app, car + kCarPlace))));
    const float near = above(Float(acrossX), Float(acrossZ))
                           ? float(fp::add(fp::mul(Float(acrossZ), Float(kNearShare)), Float(acrossX)))
                           : float(fp::add(fp::mul(Float(acrossX), Float(kNearShare)), Float(acrossZ)));
    return belowOrEqual(Float(near), Float(kNearReach));
}

/* 0x405af0: the first human's car ([kHumans]) near car's place (nearPlace), or 0.  The code
 * hands on a copy of the place in its frame: the same floats, which nothing writes meanwhile. */
u32 humanNear(App* app, u32 car)
{
    for (i32 i = 0; i < i32(at(app, kHumanCount)); ++i)
    {
        const u32 human = at(app, kHumans + u32(i) * 4);
        if (nearPlace(app, car + kCarPlace, human))
            return human;
    }
    return 0;
}

/* 0x405c80: the first human's car within 50 slices of `slice` (either way), or 0. */
u32 humanNearSliceOf(App* app, u32 slice)
{
    for (i32 i = 0; i < i32(at(app, kHumanCount)); ++i)
    {
        const auto gap = sliceGap(app, at(app, at(app, kHumans + u32(i) * 4) + kCarSlice), slice);
        const u32 size = gap <= 0 ? u32(0) - u32(gap) : u32(gap);
        if (i32(size) < kNearSlices)
            return at(app, kHumans + u32(i) * 4);
    }
    return 0;
}

/* 0x405cd0: whether traffic car (on the road, [+0x620] 2) is out of every human's sight: not
 * near the human it was near ([+0x6d8]) nor any other (humanNear, kept in [+0x6d8]).  The code
 * hands on a copy of the place in its frame, as humanNear; it also tests a cop's flag and never
 * uses it. */
bool unwatched(App* app, u32 car)
{
    if ((byte(app, car + kCarAiFlags) & kAiOnRoad) == 0 || (byte(app, car + kCarKind) & kKindTraffic) == 0)
        return false;
    if (nearPlace(app, car + kCarPlace, at(app, car + kCarNearHuman)))
        return false;
    const u32 human = humanNear(app, car);
    put(app, car + kCarNearHuman, human);
    return human == 0;
}

/* 0x40eed0 (aiplan::trackTuningDistance): traffic's life. */
u32 trafficLife(App* app)
{
    const u32 life = aiplan::trackTuningDistance(app);
    return life;
}

/* 0x405d40: extra car comes onto the road: near the first car ([+0x6d8]), its life a random
 * share (the game's random numbers, seed by multiplier) of what traffic's life gives, plus 1
 * ([+0x650]); counted among the extra cars, on the road ([+0x620] 4), [+0x89] 0. */
void trafficStartDone(App* app, u32 car)
{
    put(app, car + kCarNearHuman, at(app, kFirstCar));
    const u32 product = at(app, kSeed) * at(app, kMultiplier);
    put(app, kProduct, product);
    const u32 seed = product & 0xffff;
    put(app, kSeed, seed);
    const u32 share = (product & 0xffff00) >> 8;
    const auto life = trafficLife(app);
    put(app, car + kCarLife, ((life * share) >> 16) + 1);
    putByte(app, car + kCarHeld, 0);
    put(app, kExtraCars, at(app, kExtraCars) + 1);
    putByte(app, car + kCarAiFlags, byte(app, car + kCarAiFlags) | kAiOnRoadExtra);
}

/* 0x405dc0: extra car leaves the road: one fewer extra car, off the road ([+0x620] 4 cleared),
 * [+0x89] 1; a traffic car's (0x40c590, its kind as it came) and a cop's (0x4029c0, its kind as
 * that leaves it) own leaving. */
void takeOff(App* app, u32 car)
{
    const u8 flags = byte(app, car + kCarAiFlags) & ~kAiOnRoadExtra;
    const u8 kind = byte(app, car + kCarKind);
    putByte(app, car + kCarHeld, 1);
    put(app, kExtraCars, at(app, kExtraCars) - 1);
    putByte(app, car + kCarAiFlags, flags);
    if ((kind & kKindTraffic) != 0)
        aiplan::placeTraffic(app, car);
    if ((byte(app, car + kCarKind) & kKindCop) != 0)
    {
        airace::placeCopAtStartOf(app, car);
        return;
    }
}

/* 0x405e20: an extra car's step: a traffic car's (0x40c210), a cop's (the always-one rule,
 * airace::alwaysOneOf, 0x402c70), 0 for any other.  What the step gives. */
u32 stepExtraCar(App* app, u32 car)
{
    const u8 kind = byte(app, car + kCarKind);
    if ((kind & kKindTraffic) != 0)
    {
        const bool done = pursuit::countdownDoneOf(app, car);
        return done ? 1u : 0u;
    }
    if ((kind & kKindCop) != 0)
    {
        const u32 one = airace::alwaysOneOf(app);
        return one;
    }
    return 0;
}

/* 0x405e60: the AI's tuning, set as a race starts: the steering's gains and limits
 * (0x56ebd0..), the reversing's (0x56ec04..), the off-road's (0x56ec30..) -- floats' bits, in
 * the code's order of stores. */
constexpr u32 kDrivingConstants[][2] = {
    {0x56ebd0, 0x40e00000}, {0x56ebd4, 0x40a00000}, {0x56ebd8, 0x42000000}, {0x56ebdc, 0x42180000},
    {0x56ebe0, 0x40800000}, {0x56ebe4, 0x40200000}, {0x56ebf0, 0x40a00000}, {0x56ebe8, 0x3f4ccccd},
    {0x56ebec, 0x3f4ccccd}, {0x56ebf4, 0x41b2cfdf}, {0x56ebf8, 0x3e041893}, {0x56ebfc, 0x3c449ba6},
    {0x56ec08, 0x42180000}, {0x56ec0c, 0x40400000}, {0x56ec04, 0x41800000}, {0x56ec10, 0x40200000},
    {0x56ec14, 0x3fcccccd}, {0x56ec18, 0x3f4ccccd}, {0x56ec24, 0x3c23d70a}, {0x56ec28, 0x3ca3d70a},
    {0x56ec1c, 0x41200000}, {0x56ec30, 0x42000000}, {0x56ec34, 0x42200000}, {0x56ec38, 0x40c00000},
    {0x56ec44, 0x3f800000}, {0x56ec3c, 0x40400000}, {0x56ec40, 0x40400000}, {0x56ec48, 0x41200000},
    {0x56ec50, 0x3e4ccccd}, {0x56ec54, 0x3d23d70a},
};

void tuneDriving(App* app)
{
    for (const auto& store : kDrivingConstants)
        put(app, store[0], store[1]);
}

// setReversing's: on, off, and (any other) turned over.
constexpr u32 kReverseOn = 0, kReverseOff = 1, kReverseTurnOver = 2;

/* The reverse started: one more ([+0x658]), for `frames` where that is not 0 ([+0x7d0] its end,
 * timed in [+0x620]), else untimed. */
void startReverse(App* app, u32 car, u32 frames)
{
    put(app, car + kCarReversing, 1);
    put(app, car + kCarReverses, at(app, car + kCarReverses) + 1);
    if (frames == 0)
    {
        putByte(app, car + kCarAiFlags, byte(app, car + kCarAiFlags) & ~kAiTimedReverse);
        return;
    }
    const u32 end = at(app, kRaceFrame) + frames;
    put(app, car + kCarReverseEnd, end);
    putByte(app, car + kCarAiFlags, byte(app, car + kCarAiFlags) | kAiTimedReverse);
}

/* 0x405fd0: car's reversing, by `how`: on (kReverseOn) for `frames` where that is not 0; off;
 * any other turned over -- off where it was on (left on while its time is not up), else on. */
void setReversing(App* app, u32 car, u32 how, u32 frames)
{
    if (how == kReverseOn)
    {
        startReverse(app, car, frames);
        return;
    }
    if (how == kReverseOff)
    {
        const u8 flags = byte(app, car + kCarAiFlags);
        put(app, car + kCarReversing, 0);
        putByte(app, car + kCarAiFlags, flags & ~kAiTimedReverse);
        return;
    }
    if (at(app, car + kCarReversing) != 1)
    {
        startReverse(app, car, frames);
        return;
    }
    const u8 flags = byte(app, car + kCarAiFlags);
    put(app, car + kCarReversing, 0);
    if ((flags & kAiTimedReverse) == 0)
        return;
    if (i32(at(app, kRaceFrame)) < i32(at(app, car + kCarReverseEnd)))
        put(app, car + kCarReversing, 1);
}

/* 0x4060d0: car's reverse ended where it is timed and its time is up (setReversing off); while
 * it reverses otherwise, its eased offset ([+0x7c8]) 0. */
void reverseCheckFor(App* app, u32 car)
{
    if (at(app, car + kCarReversing) != 1)
        return;
    if ((byte(app, car + kCarAiFlags) & kAiTimedReverse) != 0
        && i32(at(app, kRaceFrame)) > i32(at(app, car + kCarReverseEnd)))
    {
        setReversing(app, car, kReverseOff, 0);
        return;
    }
    put(app, car + kCarEasedOffset, 0);
}

// The speed under which a car counts as stuck (doubles: 10 and, for the tipped test, its own),
// how far down its nose points then (a double, -0.5), the reverse's frames then.
constexpr double kStuckSpeed = 10.0;  // [0x5361ec]
constexpr double kTippedSpeed = 10.0;  // [0x5361f4]
constexpr double kTippedDown = -0.5;  // [0x5361fc]
constexpr u32 kStuckFrames = 0x80;

/* Whether car counts as moving: [+0x168]'s float not 0 (either sign), tested as bits. */
bool moving(App* app, u32 car)
{
    return (at(app, car + kCarMoving) & 0x7fffffff) != 0;
}

/* 0x406120: car, moving and slower than 10, turns its reversing over for 0x80 frames.  Whether
 * it did. */
bool reverseIfSlow(App* app, u32 car)
{
    if (!moving(app, car) || !below(f32(app, car + kCarSpeedSize), Float(kStuckSpeed)))
        return false;
    setReversing(app, car, kReverseTurnOver, kStuckFrames);
    return true;
}

/* 0x406160: as reverseIfSlow, where its nose also points down past -0.5: its dot product with
 * the vector `down` (0x4e01f0), three floats where the caller holds them. */
void host::reverseIfTipped(App* app, u32 car, const float* down)
{
    if (!moving(app, car))
        return;
    const Float speed = f32(app, car + kCarSpeedSize);
    if (!below(speed, Float(kTippedSpeed)))
        return;
    const Float nose = Float(vertices::vec::dot(floatsAt(app, car + kCarNose), down));
    if (!below(nose, Float(kTippedDown)))
        return;
    setReversing(app, car, kReverseTurnOver, kStuckFrames);
}

// The engine's: past the slice's speed by this (a double, 10) it aims high; the aims by the top
// revs (doubles: 0.4 and 0.8 high, 0.2 and 0.5 low), 200 short of the top where it is slow
// against the speed it wants (by this, a double).  The performance's gears' count (+8), a gear
// change's frames (+0x10), the gears' revs by speed (+0x94, reverse's first), its idle and top
// revs (+0x1c0, +0x1c4).  A car's gear (+0x50b), its gear change's frames (+0x64c), its revs
// (+0x590).  Nothing nearer than this (100000 as a float's bits).
constexpr double kPastSliceSpeed = 10.0;  // [0x536204]
constexpr double kAimLowFast = 0.4;  // [0x53620c]
constexpr double kSlowAgainstWanted = 20.0;  // [0x536214]
constexpr double kAimHighFast = 0.8;  // [0x53621c]
constexpr double kAimLowSlow = 0.2;  // [0x536224]
constexpr double kAimHighSlow = 0.5;  // [0x53622c]
constexpr u32 kTopShort = 0xc8;
constexpr u32 kPerformanceGears = 8, kPerformanceChangeFrames = 0x10, kPerformanceGearRevs = 0x94,
                kPerformanceIdle = 0x1c0, kPerformanceTop = 0x1c4;
constexpr u32 kCarGear = 0x50b, kCarGearChange = 0x64c, kCarRevs = 0x590;
constexpr u32 kNoneNearerBits = 0x47c35000;

/* 0x4061b0: the computer's car's engine: the revs it aims at -- its performance's top revs by 0.4
 * and 0.8 (or 200 short of them) while the speed it wants is past its slice's speed and 10, by
 * 0.2 and 0.5 else; while a gear change is under way ([+0x64c]) the first aim chopped, the
 * change's frames counted down by the substeps (__CHP keeps eax); reversing, the reverse gear's
 * revs at its speed; else the gear (2 up to [+8]) whose revs at its speed come nearest the second
 * aim, its change started ([+0x10]) where it is another; never under the idle ([+0x1c0]); the
 * revs ([+0x590]) an eighth of the way there.  Where no gear comes nearer than 100000 (a car of
 * fewer than three gears, or NaNs) the code reads its revs from a slot of its frame it never
 * set, what the call before left there; the port keeps the car's revs then (no step), and its
 * gear is the caller's `noGear`. */
void runEngine(App* app, u32 car, u32 noGear)
{
    const float wanted = sizeOf(app->getMemory<float>(car + kCarSpeedWanted));
    const auto speed = sliceSpeed(app, at(app, car + kCarSlice));
    const u32 performance = at(app, car + kCarPerformance);
    const Float top = Float(s32(at(app, performance + kPerformanceTop)));
    float firstAim, secondAim;
    if (below(fp::add(speed, Float(kPastSliceSpeed)), Float(double(wanted))))
    {
        firstAim = float(fp::mul(top, Float(kAimLowFast)));
        const float wantedSize = sizeOf(app->getMemory<float>(car + kCarSpeedWanted));
        if (below(fp::add(f32(app, car + kCarSpeedSize), Float(kSlowAgainstWanted)), Float(wantedSize)))
            secondAim = float(Float(s32(at(app, at(app, car + kCarPerformance) + kPerformanceTop) - kTopShort)));
        else
            secondAim = float(fp::mul(Float(s32(at(app, at(app, car + kCarPerformance) + kPerformanceTop))),
                                      Float(kAimHighFast)));
    }
    else
    {
        firstAim = float(fp::mul(top, Float(kAimLowSlow)));
        secondAim = float(fp::mul(top, Float(kAimHighSlow)));
    }
    u32 revs = at(app, car + kCarRevs);
    u32 gear = noGear;
    const u32 changing = at(app, car + kCarGearChange);
    if (i32(changing) > 0)
    {
        const u32 substeps = at(app, kSubsteps);
        const auto chopped = chop(app, Float(firstAim));
        revs = u32(fp::toInteger<i32>(chopped));
        put(app, car + kCarGearChange, changing - substeps);
    }
    else
    {
        if (at(app, car + kCarReversing) == 1)
        {
            gear = 0;
            const auto chopped = chop(app,
                                      fp::mul(-f32(app, performance + kPerformanceGearRevs), f32(app, car + kCarSpeedSize)));
            revs = u32(fp::toInteger<i32>(chopped));
        }
        else
        {
            float nearest;
            std::memcpy(&nearest, &kNoneNearerBits, sizeof nearest);
            for (u32 i = 2; i32(i) < i32(at(app, performance + kPerformanceGears)); ++i)
            {
                const Float inGear = fp::mul(f32(app, performance + i * 4 + kPerformanceGearRevs),
                                             f32(app, car + kCarSpeedSize));
                const float inGearF = float(inGear);
                const float off = sizeOf(float(fp::sub(inGear, Float(secondAim))));
                if (below(Float(off), Float(nearest)))
                {
                    gear = i;
                    const auto chopped = chop(app, Float(inGearF));
                    revs = u32(fp::toInteger<i32>(chopped));
                    nearest = off;
                }
            }
        }
        const u32 idle = at(app, at(app, car + kCarPerformance) + kPerformanceIdle);
        if (i32(revs) < i32(idle))
            revs = idle;
        if (u32(byte(app, car + kCarGear)) != gear)
        {
            put(app, car + kCarGearChange, at(app, at(app, car + kCarPerformance) + kPerformanceChangeFrames));
            putByte(app, car + kCarGear, u8(gear));
        }
    }
    const u32 now = at(app, car + kCarRevs);
    if (i32(revs) > i32(now))
    {
        const u32 step = u32(i32(revs - now) >> 3);
        put(app, car + kCarRevs, now + step);
        return;
    }
    if (i32(revs) < i32(now))
    {
        const u32 step = u32(i32(now - revs) >> 3);
        put(app, car + kCarRevs, at(app, car + kCarRevs) - step);
        return;
    }
}

// The brake's: none where its size is under this (a double, 0.5); doubled (a double, 2) for a cop
// and going backwards; by 1.25 (a double) where +0x200 8 asks; let off past this shortfall (a
// double, -5).  The performance's brake (+0x1d8).
constexpr u32 kBrakeDouble = 0x53623c, kBrakeEighth = 0x536244;
constexpr double kNoBrakeUnder = 0.5;  // [0x536234]
constexpr double kBrakeOffPast = -5.0;  // [0x53624c]
constexpr u32 kPerformanceBrake = 0x1d8;
// +0x200's: braking harder.
constexpr u8 kKindHarder = 8;
/* Whether car brakes already ([+0x509] 0xff) with no speed wanted (its bits 0, either sign) and
 * the shortfall under 0.5 in size: then no brake. */
bool brakesAlready(App* app, u32 car, float shortfall)
{
    return byte(app, car + kCarBrake) == 0xff && (at(app, car + kCarSpeedWanted) & 0x7fffffff) == 0
           && below(Float(sizeOf(shortfall)), Float(kNoBrakeUnder));
}

/* 0x4063e0: the computer's car's brake for `shortfall` -- 0 where it brakes already; else its
 * performance's brake, doubled for a cop and again going backwards, by 1.25 where +0x200 8 asks
 * (0x404610's say unused); the brake on ([+0x509] 0xff), let off where it moves and the
 * shortfall is past -5. */
float brakeOf(App* app, u32 car, float shortfall)
{
    if (brakesAlready(app, car, shortfall))
        return 0.0f;
    const u32 performance = at(app, car + kCarPerformance);
    putByte(app, car + kCarBrake, 0xff);
    float brake = app->getMemory<float>(performance + kPerformanceBrake);
    const u8 kind = byte(app, car + kCarKind);
    const auto scale = [&](u32 factor) { brake = float(fp::mul(Float(brake), f64(app, factor))); };
    if ((kind & kKindCop) != 0)
        scale(kBrakeDouble);
    if (above(Float(0.0), f32(app, car + kCarForwardSpeed)))
        scale(kBrakeDouble);
    if ((byte(app, car + kCarKind) & kKindHarder) != 0)
    {
        airace::classRuleOf(app, car);
        scale(kBrakeEighth);
    }
    if ((at(app, car + kCarSpeedSize) & 0x7fffffff) != 0 && above(Float(shortfall), Float(kBrakeOffPast)))
        putByte(app, car + kCarBrake, 0);
    return brake;
}

/* Whether car goes against the race's way: its +0x621 0x10, turned over on a race run backwards. */
bool againstRace(App* app, u32 car)
{
    return (((byte(app, car + kCarAiFlags2) & kAi2Against) != 0 ? 1u : 0u) ^ gameSettings(app).backwards) != 0;
}

// A car's: the force along its nose (+0x4e8), its speed along the road (+0x7c0).
constexpr u32 kCarForce = 0x4e8, kCarSpeedAlong = 0x7c0;
// More than 1 short of the speed wanted: 1.0 as a float's bits.
constexpr i32 kOneBits = 0x3f800000;

/* 0x4066c0: the computer's car's speed along the road ([+0x7c0], signed by the way it goes, the
 * sign chopped to an integer): more than 1 short of the speed it wants ([+0x7b0]) -- the
 * shortfall's bits compared as an integer, as the code does: no negative float is past, any NaN
 * with its sign clear is -- its pull (0x4064f0) into [+0x4e8] and a step's worth of it added, no
 * further than the speed wanted; else its brake (brakeOf, the shortfall handed on), negated, the
 * same way; its size to [+0x7c4]. */
void runAlongRoad(App* app, u32 car)
{
    const auto chopped = chop(app, Float(againstRace(app, car) ? -1.0 : 1.0));
    const i32 sign = fp::toInteger<i32>(chopped);
    const Float signF = Float(float(Float(sign)));
    const float shortfall = float(fp::sub(fp::mul(f32(app, car + kCarSpeedWanted), signF),
                                          fp::mul(f32(app, car + kCarSpeedAlong), signF)));
    const bool pulling = i32(floatBits(shortfall)) > kOneBits;
    Float force;
    if (pulling)
    {
        const auto pull = pullOf(app, car);
        force = pull;
    }
    else
    {
        const auto brake = brakeOf(app, car, shortfall);
        force = -Float(brake);
    }
    put(app, car + kCarForce, floatBits(float(force)));
    put(app, car + kCarSpeedAlong,
        floatBits(float(fp::add(fp::mul(fp::mul(signF, f32(app, car + kCarForce)), f32(app, kStep)),
                                f32(app, car + kCarSpeedAlong)))));
    // No further than the speed wanted, the way it goes; the code copies the bits.
    const bool notOver = belowOrEqual(f32(app, car + kCarSpeedAlong), f32(app, car + kCarSpeedWanted));
    const bool keep = (sign > 0) == pulling ? notOver : !notOver;
    put(app, car + kCarSpeedAlong, at(app, car + (keep ? kCarSpeedAlong : kCarSpeedWanted)));
    const u32 size = floatBits(sizeOf(app->getMemory<float>(car + kCarSpeedAlong)));
    put(app, car + kCarSpeedSize, size);
}

// The lane's error's scale (a double).
constexpr double kLaneErrorScale = 8.0;  // [0x536284]

/* 0x406880: how far car is from the lane's offset it wants ([+0x7b4] - [+0x7b8]), scaled. */
Float laneErrorOf(App* app, u32 car)
{
    return fp::mul(fp::sub(f32(app, car + kCarLaneWanted), f32(app, car + kCarLaneOffset)),
                   Float(kLaneErrorScale));
}

// A car's: its spin (+0xe4), a ghost's way (+0x621 0x10).
constexpr u32 kCarSpin = 0xe4;

/* 0x4068a0: the computer's car glides along the road, its speed set rather than driven (when a
 * ghost: [+0x88]): its speed along the road (runAlongRoad), its speed's vector the nose by it plus
 * the road's across by the lane's error (in locals, 0x4e0050, 0x4dffb0), no spin, its forward
 * speed [+0x4f4]; then 0x4a0980 with its way against the race's. */
void glide(App* app, u32 car)
{
    const float error = float(laneErrorOf(app, car));
    runAlongRoad(app, car);
    float across[3], nose[3];
    copy3(app, car + kCarRoadAxes, across);
    copy3(app, car + kCarNose, nose);
    scaleVector(across, error, across);
    const float speed = app->getMemory<float>(car + kCarSpeedSize);
    scaleVector(nose, speed, nose);
    addVectors(nose, across, floatsAt(app, car + kCarSpeed));
    put(app, car + kCarSpin, 0);
    put(app, car + kCarSpin + 4, 0);
    put(app, car + kCarSpin + 8, 0);
    put(app, car + kCarForwardSpeed, floatBits(float(f32(app, car + kCarSpeedAlong))));
    port::conv::frameFromRoad(app, car, againstRace(app, car) ? 1u : 0u);
}

/* 0x406980: the slice car looks ahead to: the slice its pace gives -- that one on the track's
 * kind 0 between slices 0x225 and 0x235 -- else from 4 slices on (back, against the race's way),
 * on while the road keeps straight (each slice's curve against the car's past 0.7 in size) up to
 * it. */
u32 lookAhead(App* app, u32 car)
{
    const i32 step = againstRace(app, car) ? -1 : 1;
    const u32 slice = at(app, car + kCarSlice);
    const auto paced = sliceByPace(app, car);
    if (gameSettings(app).track == 0 && i32(slice) >= kPaceFirstSlice && i32(slice) <= kPaceLastSlice)
        return paced;
    // A slice on by `by`, wrapped round the track.
    const auto on = [&](u32 from, i32 by) {
        const u32 to = from + u32(by);
        if (by >= 0)
            return i32(to) >= i32(at(app, kSliceCount)) ? to - at(app, kSliceCount) : to;
        return i32(to) < 0 ? to + at(app, kSliceCount) : to;
    };
    u32 ahead = on(slice, step * 4);
    float curve = 1.0f;
    for (;;)
    {
        const auto gap = sliceGap(app, ahead, paced);
        if (gap == 0)
            return ahead;
        // The curve's size the code's way: 0 at most (or a NaN) it is kept, else negated.
        const float size = belowOrEqual(Float(0.0), Float(curve)) ? curve : float(-Float(curve));
        if (belowOrEqual(Float(size), Float(kStraightCurve)))
            return ahead;
        ahead = on(ahead, step);
        const auto next = sliceCurve(app, slice, ahead);
        curve = float(next);
    }
}

// The slice's right's scale (a double, 1/65536).
constexpr double kRightScale = 1.52587890625e-05;  // [0x536294]

/* 0x406a80: car's speed across the road two slices on: its speed's vector (+0xa4) dotted with the
 * slice's right (by 512 and 1/65536). */
Float sidewaysSpeed(App* app, u32 car)
{
    const auto slice = sliceAhead(app, car, 2);
    const u32 record = at(app, kSlices) + slice * kSliceSize + kSliceRight;
    const auto axis = [&](u32 i) { return Float(i32(std::int8_t(byte(app, record + i))) * 512); };
    const Float scale = Float(kRightScale);
    float right[3];
    right[0] = float(fp::mul(axis(0), scale));
    right[1] = float(fp::mul(axis(1), scale));
    right[2] = float(fp::mul(scale, axis(2)));
    return Float(vertices::vec::dot(floatsAt(app, car + kCarSpeed), right));
}

/* Three floats from `from` to `to`. */
void copy3(const float* from, float* to)
{
    std::memcpy(to, from, 3 * sizeof(float));
}

/* 0x406b00: the way from car to the car it chases ([+0x624]), to `out`; whose offset it takes up
 * ([+0x7c8]).  The way is worked out in a local. */
void wayToChased(App* app, u32 car, float* out)
{
    const u32 chased = at(app, car + kCarChased);
    float way[3];
    subtractVectors(floatsAt(app, chased + kCarPlace), floatsAt(app, car + kCarPlace), way);
    put(app, car + kCarEasedOffset, at(app, at(app, car + kCarChased) + kCarLaneOffset));
    copy3(way, out);
}

// The share of the chased car's speed it is ahead by (a float, 0.4).
constexpr float kAheadShare = 0.4f;  // [0x53629c]

/* 0x406b60: the way from car to where the car it chases will be (its place plus 0.4 of its
 * speed), to `out`; its offset taken up. */
void wayToChasedAhead(App* app, u32 car, float* out)
{
    const u32 chased = at(app, car + kCarChased);
    const Float share = Float(kAheadShare);
    float ahead[3], way[3];
    ahead[0] = float(fp::mul(f32(app, chased + kCarSpeed), share));
    ahead[1] = float(fp::mul(f32(app, chased + kCarSpeed + 4), share));
    ahead[2] = float(fp::mul(share, f32(app, chased + kCarSpeed + 8)));
    addVectors(floatsAt(app, chased + kCarPlace), ahead, ahead);
    subtractVectors(ahead, floatsAt(app, car + kCarPlace), way);
    put(app, car + kCarEasedOffset, at(app, at(app, car + kCarChased) + kCarLaneOffset));
    copy3(way, out);
}

/* A slice's point (16.16 integers at the slice's record) by `scale` into `to`, three floats --
 * x and y by the scale, the scale by z, as the code's x87 has them. */
void slicePointTo(App* app, u32 slice, u32 scale, float* to)
{
    const u32 point = at(app, kSlices) + slice * kSliceSize;
    const Float by = f64(app, scale);
    const auto axis = [&](u32 i) { return Float(s32(at(app, point + i))); };
    const float x = float(fp::mul(axis(0), by)), y = float(fp::mul(axis(4), by)), z = float(fp::mul(by, axis(8)));
    to[0] = x;
    to[1] = y;
    to[2] = z;
}

/* The same into the game's floats at `to`. */
void slicePointTo(App* app, u32 slice, u32 scale, u32 to)
{
    slicePointTo(app, slice, scale, floatsAt(app, to));
}

// The slices' points' scales (doubles), and the speed by the way's length (a double, 32).
constexpr u32 kSlicePointScale = 0x5362a4, kSlowingPointScale = 0x5362ac;
constexpr double kSpeedByWay = 32.0;  // [0x5362b4]

/* 0x406c00: the way from car to its slice's point, to `out`. */
void wayToSlice(App* app, u32 car, float* out)
{
    float point[3], way[3];
    slicePointTo(app, at(app, car + kCarSlice), kSlicePointScale, point);
    subtractVectors(point, floatsAt(app, car + kCarPlace), way);
    copy3(way, out);
}

/* 0x406c90: the way from car to its slice's point, to `out`; the speed it wants ([+0x7b0]) 32 by
 * the way's length (0x4e06a0's, on the host's vector): it slows as it comes. */
void wayToSliceSlowing(App* app, u32 car, float* out)
{
    float point[3], way[3];
    slicePointTo(app, at(app, car + kCarSlice), kSlowingPointScale, point);
    subtractVectors(point, floatsAt(app, car + kCarPlace), way);
    const Float wayLength = Float(vertices::vec::length(way));
    put(app, car + kCarSpeedWanted, floatBits(float(fp::mul(wayLength, Float(kSpeedByWay)))));
    copy3(way, out);
}

// The lane's point's scale (a double), the slices where the track's kind 0 keeps left, and by
// how much (-10 as a float's bits).
constexpr u32 kLanePointScale = 0x5362bc, kKeepLeftBits = 0xc1200000;
constexpr i32 kKeepLeftFirst = 0x205, kKeepLeftLast = 0x20f;

/* 0x406d40: the way from car to its lane at the slice it looks ahead to (lookAhead), to `out`:
 * the slice's point plus the road's across by the offset it eases to (10 more to the left on the
 * track's kind 0 between slices 0x205 and 0x20f, keeping left). */
void wayToLane(App* app, u32 car, float* out)
{
    const auto slice = lookAhead(app, car);
    u32 keepLeft = 0;
    if (i32(slice) <= kKeepLeftLast && i32(slice) >= kKeepLeftFirst && gameSettings(app).track == 0
        && !belowOrEqual(Float(0.0), f32(app, car + kCarEasedOffset)))
        keepLeft = kKeepLeftBits;
    float point[3], across[3], lane[3], way[3];
    slicePointTo(app, slice, kLanePointScale, point);
    copy3(app, car + kCarRoadAxes, across);
    float keepLeftF;
    std::memcpy(&keepLeftF, &keepLeft, sizeof keepLeftF);
    const float offset = float(fp::add(f32(app, car + kCarEasedOffset), Float(keepLeftF)));
    scaleVector(across, offset, lane);
    addVectors(point, lane, lane);
    subtractVectors(lane, floatsAt(app, car + kCarPlace), way);
    copy3(way, out);
}

// A car's: a cop's flags' second byte (+0x711: 2 leading), how long it has been stuck (+0x7d8).
// +0x621's: riding with the car chased, going for it, slowing to its slice.  How near a cop leads
// (slices).  Stuck under this speed (a double, 3), unstuck past that (a double, 10); put back
// past 1000 frames stuck or 8 reverses, the slice's point after 4 or every 0x40 frames stuck.
// Whether a car is off its way (0x40f110).  The lanes a slice has (+0x13: the low nibble right,
// the high left).
constexpr u32 kCarCopFlags2 = 0x711, kCarStuck = 0x7d8;
constexpr u8 kCopLeading = 2, kAi2RidesWith = 0x80, kAi2GoesFor = 0x20, kAi2Slowing = 8;
constexpr i32 kLeadSlices = 4;
constexpr double kStuckUnder = 3.0;  // [0x5362c4]
constexpr double kUnstuckPast = 10.0;  // [0x5362cc]
constexpr i32 kStuckFramesOut = 0x3e8, kReversesOut = 8, kReversesToSlice = 4;
constexpr u8 kStuckToSlice = 0x40;
/* 0x406e50: the way car goes, to `out`, each way worked out into a local and copied.
 * Chasing a car ([+0x624]): straight at it where it rides with it ([+0x621] 0x80), where it leads
 * it (a cop with [+0x711] 2 within 4 slices: where it will be), or where [+0x621] 0x20 says; else
 * its lane.  Chasing none: its slice's point slowing where [+0x621] 8 says; where 0x40f110 says it
 * is off its way, stuck time counted ([+0x7d8], while slower than 3) -- its slice's point every
 * 0x40 of it, its lane else, put back on the road past 1000; else, not stuck: put back after 8
 * reverses ([+0x658], cleared past 10 of speed), its slice's point after 4 where its lane is past
 * the road's lanes, its lane else.  Put back on the road after 8
 * reverses, the code copies its way without working one out: what an earlier call left
 * there, 0 here. */
void host::wayToGoFor(App* app, u32 car, float* out)
{
    float toGo[3] = {};
    // A way into the local.
    const auto way = [&](void (*toward)(App*, u32, float*)) { toward(app, car, toGo); };
    if (at(app, car + kCarChased) != 0)
    {
        if ((byte(app, car + kCarAiFlags2) & kAi2RidesWith) != 0)
            way(wayToChased);
        else
        {
            bool led = false;
            if ((byte(app, car + kCarKind) & kKindCop) != 0 && (byte(app, car + kCarCopFlags2) & kCopLeading) != 0)
            {
                const auto first = sliceGap(app, at(app, car + kCarSlice), at(app, at(app, car + kCarChased) + kCarSlice));
                const auto gap = sliceGap(app, at(app, car + kCarSlice), at(app, at(app, car + kCarChased) + kCarSlice));
                const u32 size = first > 0 ? u32(gap) : u32(0) - u32(gap);
                if (i32(size) < kLeadSlices)
                {
                    led = true;
                    way(wayToChasedAhead);
                }
            }
            if (!led)
                way((byte(app, car + kCarAiFlags2) & kAi2GoesFor) != 0 ? wayToChased : wayToLane);
        }
    }
    else if ((byte(app, car + kCarAiFlags2) & kAi2Slowing) != 0)
        way(wayToSliceSlowing);
    else
    {
        const bool off = aiplan::boxedIn(app, car);
        if (off)
        {
            if (below(Float(sizeOf(app->getMemory<float>(car + kCarForwardSpeed))), Float(kStuckUnder)))
                put(app, car + kCarStuck, at(app, car + kCarStuck) + 1);
            way((byte(app, car + kCarStuck) & kStuckToSlice) != 0 ? wayToSlice : wayToLane);
            if (i32(at(app, car + kCarStuck)) > kStuckFramesOut)
            {
                racestart::resetCarOf(app, car);
                put(app, car + kCarStuck, 0);
            }
        }
        else
        {
            const Float speed = f32(app, car + kCarSpeedSize);
            put(app, car + kCarStuck, 0);
            bool lane = true;
            if (above(speed, Float(kUnstuckPast)))
                put(app, car + kCarReverses, 0);
            else if (i32(at(app, car + kCarReverses)) > kReversesOut)
            {
                racestart::resetCarOf(app, car);
                put(app, car + kCarReverses, 0);
                lane = false;
            }
            else if (i32(at(app, car + kCarReverses)) > kReversesToSlice)
            {
                const u32 lanes = byte(app, at(app, kSlices) + at(app, car + kCarSlice) * kSliceSize + kSliceLanes);
                const i32 mine = i32(at(app, car + kCarLane));
                if (6 - i32((lanes >> 4) & 0xf) > mine || i32(lanes & 0xf) + 7 < mine)
                {
                    way(wayToSlice);
                    lane = false;
                }
            }
            if (lane)
                way(wayToLane);
        }
    }
    copy3(toGo, out);
}

void wayToGoFor(App* app, u32 car, u32 out)
{
    host::wayToGoFor(app, car, floatsAt(app, out));
}

// A car's: the force in its axes (+0x4e0), the step's acceleration (+0x2e8) and spin's change
// (+0x2f4), both in the world's.
constexpr u32 kCarAxesForce = 0x4e0, kCarAcceleration = 0x2e8, kCarSpinChange = 0x2f4;

/* 0x4e0110 (simcameras's): the matrix at `matrix` transposed to `to`. */
void transpose(App* app, u32 matrix, u32 to)
{
    frontend::simcameras::transpose(app, matrix, to);
}

/* 0x4071a0: the computer's car's step integrated: the force in its axes (+0x4e0) and the push
 * handed on ([kPush], in the road's axes) into the world's (+0x2e8, through the axes transposed in
 * the code's frame), the spin's change (+0x2f4); its speed by a step of the acceleration, damped
 * ([kDamping], the substeps' times over), its spin by a step of the spin's change; each product
 * and sum in the code's order of operands. */
void integrateStep(App* app, u32 car)
{
    using vertices::vec::floats;
    float axes[9], roadAxes[9];
    vertices::vec::transpose(floats(app, car + kCarAxes), axes);
    vertices::vec::transpose(floats(app, car + kCarRoadAxes), roadAxes);
    const u32 acceleration = car + kCarAcceleration;
    for (u32 i = 0; i < 3; ++i)
    {
        const Float along = Float(vertices::vec::dot(floats(app, car + kCarAxesForce), axes + 3 * i));
        put(app, acceleration + 4 * i, floatBits(float(along)));
    }
    for (u32 i = 0; i < 3; ++i)
    {
        const Float pushed = Float(vertices::vec::dot(floats(app, kPush), roadAxes + 3 * i));
        put(app, acceleration + 4 * i, floatBits(float(fp::add(pushed, f32(app, acceleration + 4 * i)))));
    }
    Float spin[3];
    for (u32 i = 0; i < 3; ++i)
        spin[i] = Float(vertices::vec::dot(floats(app, car + kCarSpinChange), axes + 3 * i));
    const Float step = f32(app, kStep);
    const Float a0 = fp::mul(f32(app, acceleration), step), a1 = fp::mul(f32(app, acceleration + 4), step),
                a2 = fp::mul(step, f32(app, acceleration + 8));
    const u32 spinChange = car + kCarSpinChange;
    put(app, spinChange, floatBits(float(spin[0])));
    put(app, spinChange + 4, floatBits(float(spin[1])));
    put(app, spinChange + 8, floatBits(float(spin[2])));
    const u32 speed = car + kCarSpeed;
    const float vx = float(fp::add(a0, f32(app, speed))), vy = float(fp::add(a1, f32(app, speed + 4))),
                vz = float(fp::add(a2, f32(app, speed + 8)));
    put(app, speed, floatBits(vx));
    put(app, speed + 4, floatBits(vy));
    put(app, speed + 8, floatBits(vz));
    // Damped the substeps' times over, its bits not 0 (either sign).
    if ((at(app, kDamping) & 0x7fffffff) != 0)
    {
        const Float damping = f32(app, kDamping);
        for (i32 substep = 0; substep < i32(at(app, kSubsteps)); ++substep)
        {
            const float x = float(fp::mul(f32(app, speed), damping)), y = float(fp::mul(f32(app, speed + 4), damping)),
                        z = float(fp::mul(damping, f32(app, speed + 8)));
            put(app, speed + 4, floatBits(y));
            put(app, speed + 8, floatBits(z));
            put(app, speed, floatBits(x));
        }
    }
    const Float w0 = fp::mul(f32(app, spinChange), step), w1 = fp::mul(f32(app, spinChange + 4), step),
                w2 = fp::mul(step, f32(app, spinChange + 8));
    const u32 spinning = car + kCarSpin;
    const float sx = float(fp::add(w0, f32(app, spinning))), sy = float(fp::add(w1, f32(app, spinning + 4))),
                sz = float(fp::add(w2, f32(app, spinning + 8)));
    put(app, spinning + 4, floatBits(sy));
    put(app, spinning + 8, floatBits(sz));
    put(app, spinning, floatBits(sx));
}

/* The size of a float the code's other way: fldz; fcomp; ja -- the value itself where 0 is at
 * most it (or it is a NaN), else negated: -0 stays -0, where sizeOf makes it 0. */
float sizeBelow(float value)
{
    return belowOrEqual(Float(0.0), Float(value)) ? value : float(-Float(value));
}

/* The product the code inlines where a vector goes through a matrix: the vector at `v` times the
 * matrix at `m`, to `to` -- each (v0 m[j] + v1 m[3 + j]) + v2 m[6 + j], everything read before
 * the stores, as the code's x87 has it. */
void transformInto(App* app, u32 v, u32 m, u32 to)
{
    float out[3];
    for (u32 j = 0; j < 3; ++j)
        out[j] = float(fp::add(fp::add(fp::mul(f32(app, v), f32(app, m + 4 * j)),
                                       fp::mul(f32(app, v + 4), f32(app, m + 0xc + 4 * j))),
                               fp::mul(f32(app, v + 8), f32(app, m + 0x18 + 4 * j))));
    for (u32 j = 0; j < 3; ++j)
        put(app, to + 4 * j, floatBits(out[j]));
}

// A car's: its grip (+0xb8), its speed in its axes (+0x4ec across, +0x4f4 forward) and spin
// (+0x4f8, +0x4fc its yaw), its skid (+0x5c0, +0x5c4), the throttle and its two flags (+0x508,
// +0x50c, +0x50d), the steering (+0x51c), its limiter (+0x594), its slip (+0x5b0).
constexpr u32 kCarGrip = 0xb8, kCarAcross = 0x4ec, kCarSpinInAxes = 0x4f8, kCarYaw = 0x4fc, kCarSkid = 0x5c0,
                kCarSkidAhead = 0x5c4, kCarThrottle = 0x508, kCarShifting = 0x50c, kCarClutch = 0x50d,
                kCarSteering = 0x51c, kCarLimiter = 0x594, kCarSlip = 0x5b0;
// Coasting: upright from 0.9 (a float's bits, compared as an integer as the code does: no negative
// float, any NaN with its sign clear); the grip under which it is slippery (a double, 22.35); the
// forward speed's damping slippery and not, the across's, the yaw's (and the forward's halving),
// between these forward (doubles: 5 and -10), the skid's share of the speed, the yaw past which
// it skids more and the across's cut (doubles).
constexpr i32 kCoastUprightBits = 0x3f666666;
constexpr u32 kCoastSlippery = 0x53630c, kCoastGripping = 0x536314;
constexpr double kCoastGrip = 22.3515;  // [0x536304]
constexpr double kCoastAcross = 0.85;  // [0x53631c]
constexpr double kCoastHalf = 0.5;  // [0x536324]
constexpr double kCoastHalvedUnder = 5.0;  // [0x53632c]
constexpr double kCoastHalvedOver = -10.0;  // [0x536334]
constexpr double kCoastSkidShare = 0.1;  // [0x53633c]
constexpr double kCoastYawSkid = 0.2;  // [0x536344]

/* 0x407380: a finished car coasts (while racing and upright: [+0x10c] at least 0.9): its pedals,
 * steering and skid let go, the brake on, its forward speed damped (0.95, 0.98 with grip past
 * 22.35), across 0.85 and its yaw 0.5, halved again between -10 and 5 forward; a skid of a tenth
 * of its speed, more with its yaw past 0.2, its across where that is the bigger (cut to 0.2); its
 * speed and spin back to the world's through its axes.  Whether it coasted. */
bool coast(App* app, u32 car)
{
    if (half(app, car + kCarStage) != 0 || i32(at(app, car + kCarUpright)) < kCoastUprightBits)
        return false;
    for (const u32 field : {kCarSkid, kCarSkidAhead, kCarLimiter, kCarSlip, kCarSteering})
        put(app, car + field, 0);
    for (const u32 field : {kCarThrottle, kCarShifting, kCarClutch})
        putByte(app, car + field, 0);
    putByte(app, car + kCarBrake, 0xff);
    const bool slippery = below(f32(app, car + kCarGrip), Float(kCoastGrip));
    put(app, car + kCarForwardSpeed,
        floatBits(float(fp::mul(f32(app, car + kCarForwardSpeed), f64(app, slippery ? kCoastSlippery : kCoastGripping)))));
    const Float across = fp::mul(f32(app, car + kCarAcross), Float(kCoastAcross));
    const Float yaw = fp::mul(f32(app, car + kCarYaw), Float(kCoastHalf));
    const Float forward = f32(app, car + kCarForwardSpeed);
    put(app, car + kCarAcross, floatBits(float(across)));
    put(app, car + kCarYaw, floatBits(float(yaw)));
    const bool halved = below(forward, Float(kCoastHalvedUnder)) && above(forward, Float(kCoastHalvedOver));
    if (halved)
        put(app, car + kCarForwardSpeed, floatBits(float(fp::mul(forward, Float(kCoastHalf)))));
    else
        put(app, car + kCarSkidAhead,
            floatBits(float(fp::mul(Float(sizeBelow(app->getMemory<float>(car + kCarForwardSpeed))),
                                    Float(kCoastSkidShare)))));
    if (above(Float(sizeBelow(app->getMemory<float>(car + kCarYaw))), Float(kCoastYawSkid)))
        put(app, car + kCarSkidAhead,
            floatBits(float(fp::add(f32(app, car + kCarSkidAhead), Float(sizeBelow(app->getMemory<float>(car + kCarYaw)))))));
    const float acrossSize = sizeBelow(app->getMemory<float>(car + kCarAcross));
    if (above(Float(acrossSize), Float(sizeBelow(app->getMemory<float>(car + kCarForwardSpeed)))))
    {
        put(app, car + kCarSkid, floatBits(acrossSize));
        put(app, car + kCarSkidAhead, floatBits(acrossSize));
        put(app, car + kCarAcross, floatBits(float(fp::mul(f32(app, car + kCarAcross), Float(kCoastYawSkid)))));
    }
    transformInto(app, car + kCarAcross, car + kCarAxes, car + kCarSpeed);
    transformInto(app, car + kCarSpinInAxes, car + kCarAxes, car + kCarSpin);
    return true;
}

/* The clamps the steering's code inlines (fst; fcomp; jbe and the like): the x87's value at most
 * the limit -- its float where it is not over it (or a NaN), else the limit; a float at most a
 * float, the same way; and at least the limit negated, where it is not under it. */
float atMostX87(const Float& value, float limit)
{
    return belowOrEqual(value, Float(limit)) ? float(value) : limit;
}

float atMostF(float value, float limit)
{
    return belowOrEqual(Float(value), Float(limit)) ? value : limit;
}

float atLeastNegated(float value, float limit)
{
    const float negated = float(-Float(limit));
    return belowOrEqual(Float(value), Float(negated)) ? negated : value;
}

/* A float of the game's data. */
float floatAt(App* app, u32 address)
{
    return app->getMemory<float>(address);
}

// The steering's tuning (setDrivingConstants): the skid's across (7), the lane's gain and limit,
// the push's gains across and along, the heading's gain and limit, the yaw's limit and gain, the
// speed under which the turn is cut further (22.35), and by how much the lane's and the heading's.
constexpr u32 kSkidAcross = 0x56ebd0, kLaneGain = 0x56ebd4, kLaneLimit = 0x56ebd8, kPushAcrossGain = 0x56ebdc,
                kPushAlongGain = 0x56ebe0, kHeadingGain = 0x56ebe4, kHeadingLimit = 0x56ebe8, kYawLimit = 0x56ebec,
                kYawGain = 0x56ebf0, kSlowTurn = 0x56ebf4, kSlowLaneBySpeed = 0x56ebf8, kSlowHeadingBySpeed = 0x56ebfc;
// The game's constants: a half (a double), the gains' growth with the forward speed (a float,
// 0.0015), the speed past which the turn drags (a double, 44.7), the racer's drag over its
// performance's (a double), the skid's share (a double).  A car's pull's share (+0x7bc), its
// performance's drag (+0x248).
constexpr double kHalf = 0.5;  // [0x53634c]
constexpr float kGainGrowth = 0.0015f;  // [0x536354]
constexpr double kDragSpeed = 44.703;  // [0x53635c]
constexpr double kRacerDrag = 3.45;  // [0x536364]
constexpr double kSkidShare = 0.15;  // [0x53636c]
constexpr u32 kCarPullShare = 0x7bc, kPerformanceDrag = 0x248;

/* 0x4076b0: the computer's car steered on the road.  The yaw it wants: its heading's error
 * (aiHeading's, [kHeadingError]) by a gain, cut to a limit, plus its lane's error ([+0x7b8]
 * against the eased [+0x7c8]) by a gain, cut to a limit and to half its grip, cut further by its
 * speed under 22.35; its yaw's error ([+0x4fc]) by a gain and a limit: the spin's change
 * (+0x2f8).  The push sideways: its speed across the road (sidewaysSpeed) less the yaw wanted, by
 * the way it goes, cut to gains scaled where it pulls hard ([+0x7bc] past 1).  Along: its pull
 * (0x4064f0) or brake (brakeOf) by whether it wants more speed, less the turn's drag (its forward
 * speed past 44.7: the push by the speed's half, its performance's +0x248 for a racer), by the way
 * it goes; a skid past 7 across.  The push to [kPush] (in the road's axes), the forces in its own
 * axes cleared.  Each product and sum in the code's order of operands, a float where it stores
 * one. */
void steerOn(App* app, u32 car)
{
    const i32 way = againstRace(app, car) ? -1 : 1;
    const Float sideways = sidewaysSpeed(app, car);
    const float across = float(sideways);
    const float one = 1.0f;

    // The yaw wanted: the heading's, cut.
    float yawWanted = atLeastNegated(
        atMostX87(fp::mul(-f32(app, kHeadingError), f32(app, kHeadingGain)), floatAt(app, kHeadingLimit)),
        floatAt(app, kHeadingLimit));
    // The lane's, cut to its limit and to half the grip.
    const float laneLimit = floatAt(app, kLaneLimit);
    float lane = atLeastNegated(
        atMostX87(fp::mul(-fp::sub(f32(app, car + kCarLaneOffset), f32(app, car + kCarEasedOffset)),
                          f32(app, kLaneGain)),
                  laneLimit),
        laneLimit);
    const float grip = float(fp::mul(f32(app, car + kCarGrip), Float(kHalf)));
    lane = atLeastNegated(atMostF(lane, grip), grip);
    // Both cut further by the speed where it is slow.
    if (below(f32(app, car + kCarSpeedSize), f32(app, kSlowTurn)))
    {
        const float byLane = float(fp::mul(f32(app, car + kCarSpeedSize), f32(app, kSlowLaneBySpeed)));
        lane = atLeastNegated(atMostF(lane, byLane), byLane);
        const float byHeading = float(fp::mul(f32(app, car + kCarSpeedSize), f32(app, kSlowHeadingBySpeed)));
        yawWanted = atLeastNegated(atMostF(yawWanted, byHeading), byHeading);
    }
    // The spin's change: the yaw's error by its gain and limit.
    const float yawLimit = floatAt(app, kYawLimit);
    const float turn = atLeastNegated(
        atMostX87(fp::mul(-fp::sub(f32(app, car + kCarYaw), Float(yawWanted)), f32(app, kYawGain)), yawLimit),
        yawLimit);

    // The push's gains (its limit, the across's; its gain, the along's) by its forward speed by
    // 0.0015 plus 1, scaled by its pull's share where that is past 1.
    const Float growth = fp::add(fp::mul(f32(app, car + kCarForwardSpeed), Float(kGainGrowth)), Float(1.0));
    float pushLimit = float(fp::mul(f32(app, kPushAcrossGain), growth));
    float pushGain = float(fp::mul(growth, f32(app, kPushAlongGain)));
    const Float share = f32(app, car + kCarPullShare);
    if (below(Float(1.0), share))
    {
        const float gain = float(fp::mul(share, Float(pushGain)));
        pushLimit = float(fp::mul(Float(pushLimit), share));
        pushGain = gain;
    }
    // The push across: the speed across less the lane's yaw, against the way it goes.
    const float push = atLeastNegated(
        atMostX87(fp::mul(fp::mul(fp::sub(Float(across), Float(lane)), Float(-way)), Float(pushGain)), pushLimit),
        pushLimit);
    const Float wayF = Float(way);
    const Float pushed = fp::mul(Float(push), Float(one));
    const float shortfall = float(fp::sub(fp::mul(f32(app, car + kCarSpeedWanted), wayF),
                                          fp::mul(wayF, f32(app, car + kCarSpeedAlong))));
    const float acrossPush = float(pushed);

    // Along: the pull, or the brake against it.
    Float force;
    if (below(Float(0.0), Float(shortfall)))
    {
        const auto pull = pullOf(app, car);
        force = pull;
    }
    else
    {
        const auto brake = brakeOf(app, car, shortfall);
        force = -Float(brake);
    }
    float along = float(force);
    const bool braking = above(Float(0.0), Float(along));
    // The turn's drag: the push across over half the forward speed (its size the code's way, in
    // doubles), its sign by the way the push goes; for a racer its performance's own.
    const Float forward = f32(app, car + kCarForwardSpeed);
    if (above(forward, Float(sizeBelow(floatAt(app, car + kCarAcross)))) && below(Float(0.0), Float(along))
        && above(forward, Float(kDragSpeed)))
    {
        const auto overHalf = [&] {
            const Float half = fp::mul(Float(double(floatAt(app, car + kCarForwardSpeed))), Float(kHalf));
            return fp::div(Float(acrossPush), belowOrEqual(Float(0.0), half) ? half : -half);
        };
        const Float drag = above(Float(0.0), overHalf()) ? -overHalf() : overHalf();
        float dragF = float(double(drag));  // through a double, as the code stores it
        if ((byte(app, car + kCarKind) & kKindRacer) != 0)
        {
            const u32 performance = at(app, car + kCarPerformance);
            if ((at(app, performance + kPerformanceDrag) & 0x7fffffff) != 0)
                dragF = float(fp::div(Float(kRacerDrag), f32(app, performance + kPerformanceDrag)));
        }
        along = float(fp::sub(Float(along), Float(dragF)));
    }
    // Backwards the force along turned over: its sign bit flipped, as the code does.
    if (above(Float(0.0), f32(app, car + kCarForwardSpeed)))
        along = -along;
    along = float(fp::mul(Float(along), Float(one)));

    // A skid past 7 across, more of it braking.
    const Float past = Float(double(fp::sub(Float(sizeOf(across)), f32(app, kSkidAcross))));  // kept as a double
    if (below(Float(0.0), past))
    {
        put(app, car + kCarSkid, floatBits(float(fp::mul(past, Float(kSkidShare)))));
        put(app, car + kCarSkidAhead, braking ? floatBits(float(fp::mul(past, Float(kHalf)))) : 0);
    }
    else
    {
        put(app, car + kCarSkidAhead, 0);
        put(app, car + kCarSkid, 0);
    }
    put(app, car + kCarAxesForce, 0);
    const float pushAcross = float(fp::mul(Float(acrossPush), wayF));
    put(app, car + kCarAxesForce + 4, 0);
    put(app, car + kCarAxesForce + 8, 0);
    put(app, car + kCarSpinChange, 0);
    const float pushAlong = float(fp::mul(wayF, Float(along)));
    put(app, car + kCarSpinChange + 4, floatBits(turn));
    put(app, kPushY, 0);
    put(app, car + kCarSpinChange + 8, 0);
    put(app, kPush, floatBits(pushAcross));
    put(app, kPushZ, floatBits(pushAlong));
}
// The backwards steering's tuning (setDrivingConstants): the side's limit, the across's limit and
// gain, the heading's gain and limit, the yaw's limit and gain, the side's and the heading's
// shares of the grip.  The error's turn's scale and the speed wanted's cap (doubles; the cap
// 16.41, as the code's two dwords have it).
constexpr u32 kBackSideLimit = 0x56ec04, kBackAcrossLimit = 0x56ec08, kBackAcrossGain = 0x56ec0c,
                kBackHeadingGain = 0x56ec10, kBackHeadingLimit = 0x56ec14, kBackYawLimit = 0x56ec18,
                kBackYawGain = 0x56ec1c, kBackSideGrip = 0x56ec24, kBackHeadingGrip = 0x56ec28;
constexpr double kBackTurnScale = 6.283184714;  // [0x536374]
constexpr double kBackSpeedCap = 16.4109;  // [0x53637c]
constexpr std::uint64_t kBackSpeedCapBits = 0x40306930be0ded29ull;

/* 0x407c30: the computer's car steered backwards (reversing, or moving backwards): its heading's
 * error by a gain and limit, cut to its grip; the sine of the error's turn by its forward speed,
 * cut to a limit and its grip; the yaw's (+0x2f8) and the across's (+0x4e0) errors by gains and
 * limits; along, its pull or brake by the speed wanted (its size, 16.41 at most) against its
 * forward speed -- reversing, against the speed wanted backwards, negated.  The push and the
 * spin's other parts cleared. */
void steerBack(App* app, u32 car)
{
    // The heading's yaw, cut to a share of the grip.
    const float headingLimit = floatAt(app, kBackHeadingLimit);
    float heading = atLeastNegated(
        atMostX87(fp::mul(-f32(app, kHeadingError), f32(app, kBackHeadingGain)), headingLimit), headingLimit);
    const float headingGrip = sizeOf(float(fp::mul(f32(app, car + kCarGrip), f32(app, kBackHeadingGrip))));
    heading = atLeastNegated(atMostF(heading, headingGrip), headingGrip);
    // The side: the sine of the error's turn (by one more where it is under 0) by the forward
    // speed, cut to a limit and a share of the grip.
    const Float error = Float(double(floatAt(app, kHeadingError)));
    const Float sine = above(Float(0.0), error) ? -fp::sin(fp::mul(fp::add(Float(1.0), error), Float(kBackTurnScale)))
                                                : fp::sin(fp::mul(error, Float(kBackTurnScale)));
    const float sideLimit = floatAt(app, kBackSideLimit);
    float side = atLeastNegated(atMostF(float(fp::mul(sine, f32(app, car + kCarForwardSpeed))), sideLimit), sideLimit);
    const float sideGrip = sizeOf(float(fp::mul(f32(app, car + kCarGrip), f32(app, kBackSideGrip))));
    side = atLeastNegated(atMostF(side, sideGrip), sideGrip);
    // The yaw's and the across's errors by their gains and limits.
    const float yawLimit = floatAt(app, kBackYawLimit);
    const float turn = atLeastNegated(
        atMostX87(fp::mul(-fp::sub(f32(app, car + kCarYaw), Float(heading)), f32(app, kBackYawGain)), yawLimit),
        yawLimit);
    const float acrossLimit = floatAt(app, kBackAcrossLimit);
    const float acrossForce = atLeastNegated(
        atMostX87(fp::mul(-fp::sub(f32(app, car + kCarAcross), Float(side)), f32(app, kBackAcrossGain)), acrossLimit),
        acrossLimit);
    // Along: the speed wanted's size, 16.41 at most.
    const float wanted = sizeOf(floatAt(app, car + kCarSpeedWanted));
    double target = double(wanted);
    if (above(Float(wanted), Float(kBackSpeedCap)))
        std::memcpy(&target, &kBackSpeedCapBits, sizeof target);
    const float targetF = float(target);
    float force;
    if (at(app, car + kCarReversing) == 0)
    {
        const Float shortfall = fp::sub(Float(targetF), f32(app, car + kCarForwardSpeed));
        Float along;
        if (below(Float(1.0), shortfall))
        {
            const auto pull = pullOf(app, car);
            along = pull;
        }
        else
        {
            const auto brake = brakeOf(app, car, float(shortfall));
            along = -Float(brake);
        }
        force = float(along);
    }
    else
    {
        Float along;
        if (below(-Float(targetF), f32(app, car + kCarForwardSpeed)))
        {
            const auto pull = pullOf(app, car);
            along = pull;
        }
        else
        {
            const auto brake = brakeOf(app, car, 0.0f);
            along = -Float(brake);
        }
        // Its sign bit flipped, as the code does.
        force = -float(along);
    }
    put(app, car + kCarAxesForce + 4, 0);
    put(app, car + kCarAxesForce, floatBits(acrossForce));
    put(app, car + kCarSpinChange, 0);
    put(app, kPush, 0);
    put(app, car + kCarSpinChange + 8, 0);
    put(app, kPushY, 0);
    put(app, car + kCarAxesForce + 8, floatBits(force));
    put(app, kPushZ, 0);
    put(app, car + kCarSpinChange + 4, floatBits(turn));
}
// The off-road steering's tuning (setDrivingConstants): the side's limit, the across's limit and
// gain, the heading's gain and limit, the yaw's limit and gain, the side's and the heading's shares
// of the grip.  The game's constants (doubles): the heading by 10 (and the push along's share
// slipping in a race of few), the yaw's by 0.5 (and the kick), the frame's quarter steps against
// the grip, the push's shares slipping in a race of many.  The performance's pull table's first
// (+0x2ec).  A car's +8 (under 20 for the kick), its surface (+0x18c).  The skid's kick (10 as a
// float's bits).
constexpr u32 kOffSideLimit = 0x56ec30, kOffAcrossLimit = 0x56ec34, kOffAcrossGain = 0x56ec38,
                kOffHeadingGain = 0x56ec3c, kOffHeadingLimit = 0x56ec40, kOffYawLimit = 0x56ec44,
                kOffYawGain = 0x56ec48, kOffSideGrip = 0x56ec50, kOffHeadingGrip = 0x56ec54;
constexpr double kOffByTen = 10.0;  // [0x536384]
constexpr double kOffHalf = 0.5;  // [0x53638c]
constexpr double kOffQuarterSteps = 0.25;  // [0x536394]
constexpr double kOffSlideMany = 1.1;  // [0x53639c]
constexpr double kOffSlideTurn = 50.0;  // [0x5363a4]
constexpr u32 kPerformancePullFirst = 0x2ec, kCarSurface = 0x18c, kCarTrackKind = 0x160;
constexpr i32 kKickBefore = 0x14;
constexpr u32 kSkidKickBits = 0x41200000;
// The grips' table: a row of three track kinds by surface.
constexpr u32 kSurfaceRow = 12;

/* fcomp's equal as sahf's zero flag reads it: c3, set for equal and for unordered. */
bool equalOrUnordered(const Float& a, const Float& b)
{
    return !(a < b) && !(a > b);
}

/* 0x407fa0: the computer's car steered off the road (or onto it from the side): the damping off
 * ([kDamping] 1), its heading's error by a gain and limit, by 10 cut to its grip; the yaw's and the
 * across's errors by gains and limits; along, its pull (and where [+0x200] 8 asks at the first 20
 * of the race with the pull at its table's first, a random kick now and then for its player) or
 * its brake; a skid past 7 across -- on a slippery surface (its grip under 1 against the frame's
 * quarter steps) and where 0x404610 lets it, the push slipping (by 10 and 50 in a race of many). */
void steerOff(App* app, u32 car)
{
    const float scale = 1.0f;
    put(app, kDamping, floatBits(1.0f));
    // The heading's yaw, cut to a share of the grip; by 10 the side's, cut to its limit, the grip
    // and a share of it.
    const float headingLimit = floatAt(app, kOffHeadingLimit);
    const float yaw = atLeastNegated(
        atMostX87(fp::mul(-f32(app, kHeadingError), f32(app, kOffHeadingGain)), headingLimit), headingLimit);
    const float byTen = float(fp::mul(Float(yaw), Float(kOffByTen)));
    const float headingGrip = sizeOf(float(fp::mul(f32(app, car + kCarGrip), f32(app, kOffHeadingGrip))));
    const float heading = atLeastNegated(atMostF(yaw, headingGrip), headingGrip);
    const float sideLimit = floatAt(app, kOffSideLimit);
    float side = atLeastNegated(atMostF(byTen, sideLimit), sideLimit);
    side = atLeastNegated(atMostF(side, floatAt(app, car + kCarGrip)), floatAt(app, car + kCarGrip));
    const float sideGrip = sizeOf(float(fp::mul(f32(app, car + kCarGrip), f32(app, kOffSideGrip))));
    side = atLeastNegated(atMostF(side, sideGrip), sideGrip);
    // The yaw's and the across's errors by their gains and limits.
    const float yawLimit = floatAt(app, kOffYawLimit);
    float turn = atLeastNegated(
        atMostX87(fp::mul(fp::mul(-fp::sub(f32(app, car + kCarYaw), Float(heading)), f32(app, kOffYawGain)),
                          Float(kOffHalf)),
                  yawLimit),
        yawLimit);
    const float acrossLimit = floatAt(app, kOffAcrossLimit);
    float acrossForce = atLeastNegated(
        atMostX87(fp::mul(-fp::sub(f32(app, car + kCarAcross), Float(side)), f32(app, kOffAcrossGain)), acrossLimit),
        acrossLimit);
    // Along: the pull or the brake, by the speed wanted's size against the forward speed.
    const Float shortfall = fp::sub(Float(sizeOf(floatAt(app, car + kCarSpeedWanted))), f32(app, car + kCarForwardSpeed));
    float force;
    bool kicked = false;
    if (below(Float(1.0), shortfall))
    {
        const auto pull = pullOf(app, car);
        force = float(pull);
        if ((byte(app, car + kCarKind) & kKindHarder) != 0 && i32(at(app, car + kCarEight)) < kKickBefore
            && equalOrUnordered(Float(force), f32(app, at(app, car + kCarPerformance) + kPerformancePullFirst)))
        {
            // The game's random numbers: a 1 in 7 share of the 16 bits against the car's player.
            const u32 product = at(app, kSeed) * at(app, kMultiplier);
            put(app, kProduct, product);
            put(app, kSeed, product & 0xffff);
            const u32 twice = ((product & 0xffff00) >> 8) * 2;
            if (((twice * 8 - twice) >> 16) == at(app, car + kCarPlayer))
            {
                const Float half = Float(kOffHalf);
                const Float pushed = fp::add(Float(acrossForce), half);
                acrossForce = float(pushed);
                turn = float(fp::add(fp::mul(half, pushed), Float(turn)));
                kicked = true;
            }
        }
    }
    else
    {
        const auto brake = brakeOf(app, car, float(shortfall));
        force = float(-Float(brake));
    }
    // By the scale (1), and the turn by a half where that is under the scale.
    force = float(fp::mul(Float(force), Float(scale)));
    acrossForce = float(fp::mul(Float(acrossForce), Float(scale)));
    double share = double(scale);
    if (above(Float(kOffHalf), Float(double(scale))))
        share = 0.5;
    turn = float(fp::mul(Float(turn), Float(share)));
    // A skid past 7 across; slipping on a slippery surface.
    const Float past = fp::sub(Float(sizeOf(floatAt(app, car + kCarAcross))), f32(app, kSkidAcross));
    if (below(Float(0.0), past))
    {
        const u32 pastBits = floatBits(float(past));
        put(app, car + kCarSkid, pastBits);
        put(app, car + kCarSkidAhead, pastBits);
        const Float grip = Float(double(floatAt(
            app, kSurfaceGrips + at(app, car + kCarSurface) * kSurfaceRow + at(app, car + kCarTrackKind) * 4)));
        if (above(Float(1.0), grip))
        {
            const Float steps = fp::mul(Float((i32(at(app, kRaceFrame)) >> 2) & 7), Float(kOffQuarterSteps));
            if (above(steps, grip) && (byte(app, car + kCarKind) & kKindHarder) != 0)
            {
                const u32 kind = airace::classRuleOf(app, car);
                const u8 frame = byte(app, kRaceFrame);
                const bool slide = kind == 1 ? (frame & 0x20) != 0 : kind != 0 ? (frame & 0x60) == 0 : true;
                if (slide)
                {
                    const bool many = gameSettings(app).seriesRace == 1;
                    const Float across = many ? fp::mul(Float(acrossForce), Float(kOffSlideMany))
                                              : fp::mul(Float(acrossForce), Float(kOffByTen));
                    const Float turned = many ? fp::mul(Float(kOffSlideMany), Float(turn))
                                              : fp::mul(Float(turn), Float(kOffSlideTurn));
                    acrossForce = float(across);
                    turn = float(turned);
                }
            }
        }
    }
    else
    {
        put(app, car + kCarSkidAhead, 0);
        put(app, car + kCarSkid, 0);
    }
    if (kicked)
        put(app, car + kCarSkidAhead, kSkidKickBits);
    put(app, car + kCarAxesForce + 4, 0);
    put(app, car + kCarAxesForce, floatBits(acrossForce));
    put(app, car + kCarSpinChange, 0);
    put(app, kPush, 0);
    put(app, car + kCarSpinChange + 8, 0);
    put(app, kPushY, 0);
    put(app, car + kCarAxesForce + 8, floatBits(force));
    put(app, kPushZ, 0);
    put(app, car + kCarSpinChange + 4, floatBits(turn));
}
// A car's: its +8, its axes (+0xc0, nine floats), +0x204 and +0x208, its track's place (+0xc,
// 0x78 bytes).
constexpr u32 kCarTrackPlace = 0xc, kCar204 = 0x204, kCar208 = 0x208;
constexpr u32 kTrackPlaceBytes = 0x78;

/* 0x4e070c: `bytes` at `to` zeroed. */
void fillZero(App* app, u32 to, u32 bytes)
{
    ea::clearBytes(app, to, bytes);
}

/* 0x408520: car rides with the car it follows ([+0x624], read again for each, as the code does):
 * its place, axes, spin, speed and +0x204/+0x208 copied, its track's place cleared and found anew
 * at the other's slice (0x41e940), its +8 and its brake the other's. */
void rideWith(App* app, u32 car)
{
    const auto followed = [&] { return at(app, car + kCarChased); };
    if (followed() == 0)
        return;
    copy3(app, followed() + kCarPlace, car + kCarPlace);
    for (u32 i = 0; i < 9 * 4; i += 4)
        put(app, car + kCarAxes + i, at(app, followed() + kCarAxes + i));
    copy3(app, followed() + kCarSpin, car + kCarSpin);
    copy3(app, followed() + kCarSpeed, car + kCarSpeed);
    put(app, car + kCar204, at(app, followed() + kCar204));
    put(app, car + kCar208, at(app, followed() + kCar208));
    fillZero(app, car + kCarTrackPlace, kTrackPlaceBytes);
    put(app, car + kCarSlice, at(app, followed() + kCarSlice));
    put(app, car + kCarEight, at(app, followed() + kCarEight));
    trackdata::resetPlace(app, at(app, car + kCarSlice), car + kCarTrackPlace);
    putByte(app, car + kCarBrake, byte(app, followed() + kCarBrake));
}

/* 0x408870: the lane's offset car eases to ([+0x7c8]) a step toward the one it wants ([+0x7b4]),
 * no further.  The sum's compare is of the x87's value, not of the float stored. */
void easeLaneBy(App* app, u32 car, float step)
{
    const Float eased = f32(app, car + kCarEasedOffset), wanted = f32(app, car + kCarLaneWanted);
    if (eased == wanted || eased != eased || wanted != wanted)
        return;
    const bool up = below(eased, wanted);
    const Float moved = up ? fp::add(eased, Float(step)) : fp::sub(eased, Float(step));
    put(app, car + kCarEasedOffset, floatBits(float(moved)));
    const Float limit = f32(app, car + kCarLaneWanted);
    if (up ? above(moved, limit) : below(moved, limit))
    {
        put(app, car + kCarEasedOffset, at(app, car + kCarLaneWanted));
    }
}

// The step's: a car's turn skipped (0x4be1a0, its kind 0x20 and the car's first word), the step's
// length (1/32 as a float's bits).  A car's: held (+0x8a), the step's acceleration's first
// (+0x2e4), a ghost driven by its target (+0x88), its speed and spin in its axes (+0x4ec on).
// +0x620's: off the road, riding with the car it follows.  Held under this upright (a double,
// 0.9); its revs down by 500 toward the idle.
constexpr u32 kTurnKind = 0x20, kStepBits = 0x3d000000;
constexpr u32 kCarHeldStill = 0x8a, kCarStepAcceleration = 0x2e4, kCarGhost = 0x88;
constexpr u8 kAiOffRoad = 4, kAiRidesWith = 0x80;
constexpr u32 kRevsDown = 0x1f4;
constexpr double kHeldUpright = 0.9;  // [0x5363d4]

// A car's: how it lies (+0xd0; tipped under 0.3 as a float's bits, compared as an integer as the
// code does), its other kind's byte (+0x201: 2 keeps it on the road), traffic's time before it
// drives (+0x65c).  A slice's left width (+0x17).  Off the road: the heading's error past this
// share of the surface's grip (a float), slower than 0.5, its grip past 2.5 (doubles) and sliding
// where its forward speed by this (a float) is under its speed across; backwards under 13.41 (a
// double).  The lane's step eased (0.2 as a float).
constexpr u32 kCarLie = 0xd0, kCarKind2 = 0x201, kCarTrafficTime = 0x65c, kSliceLeftWidth = 0x17;
constexpr i32 kTippedBits = 0x3e99999a;
constexpr u8 kKind2OnRoad = 2;
constexpr float kOffHeadingShare = 0.04f;  // [0x5363ac]
constexpr double kOffSlow = 0.5;  // [0x5363b4]
constexpr double kOffGrip = 2.5;  // [0x5363bc]
constexpr float kOffSliding = 0.5f;  // [0x5363c4]
constexpr double kBackwardsUnder = 13.4109;  // [0x5363cc]
constexpr float kLaneStep = 0.2f;

/* 0x408600: the computer's car's physics while racing: tipped over ([+0xd0] under 0.3) settled at
 * rest (0x4aa8e7); finished or busted, the coast and its revs; else its lane eased (by 0.2), its
 * revs, its reverse's end, its heading's error (0x4070c0), no speed wanted for traffic before its
 * time ([+0x65c]); then steered backwards (reversing, or going backwards), off the road (past the
 * road's edges, the heading's error past 0.04 of the surface's grip, slower than 0.5, before its
 * time, or sliding where its grip is past 2.5), backwards again under 13.41 where [+0x201] 2 or
 * on the road, on the road else -- and the step integrated.  `noGear` the engine's gear where none comes
 * nearer. */
void runPhysics(App* app, u32 car, u32 noGear)
{
    if (half(app, car + kCarStage) != 0)
        return;
    if (i32(at(app, car + kCarLie)) < kTippedBits)
    {
        handling::settleCar(app, car);
        return;
    }
    if (racerOut(app, car))
    {
        coast(app, car);
        runEngine(app, car, noGear);
        return;
    }
    easeLaneBy(app, car, kLaneStep);
    runEngine(app, car, noGear);
    reverseCheckFor(app, car);
    frontend::simopponents::headingError(app, car);
    if (i32(at(app, kRaceFrame)) < i32(at(app, car + kCarTrafficTime)) && (byte(app, car + kCarKind) & kKindTraffic) != 0)
        put(app, car + kCarSpeedWanted, 0);
    const float grip = floatAt(
        app, kSurfaceGrips + at(app, car + kCarSurface) * kSurfaceRow + at(app, car + kCarTrackKind) * 4);
    if (at(app, car + kCarReversing) == 1 || above(Float(0.0), f32(app, car + kCarForwardSpeed)))
    {
        steerBack(app, car);
        integrateStep(app, car);
        return;
    }
    bool offRoad = false;
    if ((byte(app, car + kCarKind2) & kKind2OnRoad) == 0)
    {
        offRoad = true;
        const u32 slice = at(app, kSlices) + at(app, car + kCarSlice) * kSliceSize;
        const u8 lanes = byte(app, slice + kSliceLanes);
        const Float offset = f32(app, car + kCarLaneOffset);
        const u32 left = u32(0) - u32(i32(u32(byte(app, slice + kSliceLeftWidth)) << 15) * i32((lanes >> 4) & 0xf));
        const u32 right = u32(i32(u32(byte(app, slice + kSliceRightWidth)) << 15) * i32(lanes & 0xf));
        if (!above(Float(s32(left)), offset) && !below(Float(s32(right)), offset)
            && !below(fp::mul(Float(grip), Float(kOffHeadingShare)), Float(sizeOf(floatAt(app, kHeadingError))))
            && !below(f32(app, car + kCarSpeedSize), Float(kOffSlow))
            && i32(at(app, kRaceFrame)) >= i32(at(app, car + kCarTrafficTime)))
            offRoad = above(f32(app, car + kCarGrip), Float(kOffGrip))
                      && below(fp::mul(f32(app, car + kCarForwardSpeed), Float(kOffSliding)),
                               Float(sizeOf(floatAt(app, car + kCarAcross))));
    }
    if (offRoad)
        steerOff(app, car);
    else if (below(f32(app, car + kCarSpeedSize), Float(kBackwardsUnder)))
        steerBack(app, car);
    else
        steerOn(app, car);
    integrateStep(app, car);
}

/* 0x4088f0: the computer's car's step, each frame: nothing while 0x4be1a0 says so or it is off the
 * road ([+0x620] 4); the step's length 1/32, one substep; held ([+0x8a]) or tipped (upright under
 * 0.9): its slip and skid cleared, its revs down 500 toward the idle and settled at rest
 * (0x4aa8e7); before the cars move, its speed and spin 0; racing, its speed and spin in its own
 * axes (dot products with its axes), then it glides as a ghost ([+0x88]), rides with the car it
 * follows ([+0x620] 0x80) or drives (runPhysics, the engine's fallback gear the spin's address's
 * low byte, as the code's ebx has it there). */
void stepCar(App* app, u32 car)
{
    const u32 skipped = frontend::simviews::offBeat(app, kTurnKind, at(app, car));
    if (skipped != 0)
        return;
    put(app, kStep, kStepBits);
    put(app, kSubsteps, 1);
    const u8 flags = byte(app, car + kCarAiFlags);
    if ((flags & kAiOffRoad) != 0)
        return;
    // (A compare's status word the code leaves in ax here is overwritten on either way on.)
    if (byte(app, car + kCarHeldStill) != 0 || below(f32(app, car + kCarUpright), Float(kHeldUpright)))
    {
        put(app, car + kCarSlip, 0);
        put(app, car + kCarSkid, 0);
        put(app, car + kCarSkidAhead, 0);
        const u32 performance = at(app, car + kCarPerformance);
        put(app, car + kCarLimiter, 0);
        const u32 revs = at(app, car + kCarRevs);
        put(app, car + kCarRevs,
            i32(at(app, performance + kPerformanceIdle) + kRevsDown) < i32(revs) ? revs - kRevsDown
                                                                                 : at(app, performance + kPerformanceIdle));
        handling::settleCar(app, car);
        return;
    }
    const u32 move = at(app, kCarsMove);
    put(app, car + kCarStepAcceleration, 0);
    if (move == 0)
    {
        for (const u32 field : {kCarSpeed + 4, kCarSpeed + 8, kCarSpin, kCarSpin + 4, kCarSpin + 8, kCarSpeed})
            put(app, car + field, 0);
        return;
    }
    if (half(app, car + kCarStage) != 0)
        return;
    // Its speed and spin in its axes, each through the three axes in turn.
    u32 to = car + kCarAcross;
    for (const u32 vector : {kCarSpeed, kCarSpin})
        for (u32 axis = 0; axis < 3; ++axis)
        {
            const auto along = dot(app, car + vector, car + kCarAxes + 0xc * axis);
            put(app, to, floatBits(float(along)));
            to += 4;
        }
    if (byte(app, car + kCarGhost) != 0)
    {
        glide(app, car);
        return;
    }
    if ((byte(app, car + kCarAiFlags) & kAiRidesWith) != 0)
    {
        rideWith(app, car);
        return;
    }
    runPhysics(app, car, car + kCarSpin);
}

}  // namespace aidrive
}  // namespace nfs3hp
