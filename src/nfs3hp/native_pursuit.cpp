#include "game_settings.h"
#include "native_ai_race.h"
#include "native_aidrive.h"
#include "native_aiplan.h"
#include "native_collide.h"
#include "native_ea_support.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_netsession.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_racetick.h"
#include "native_arena.h"
#include "native_load_cardb.h"
#include "native_pursuit.h"
#include "native_raceload.h"
#include "native_racestart.h"
#include "crt.h"
#include "native_trackdata.h"
#include "port_fields.h"
#include "port_menus.h"
#include "port_snd.h"
#include "port_snd_calls.h"
#include "port_snd_speech.h"

#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

#include "race_float.h"

/* Hot Pursuit's police, native whole: the cops' and the speeders' speeds in
 * a pursuit and the cop's state from frame to frame, the radio's phrases and
 * the speeches of the dispatcher and the cops ("a speeder, red Lamborghini,
 * 150+, heading for the town", "ticket", "arrest", "roadblock", "patrol",
 * "donuts", ...), and the racers' speech banks.
 *
 * A car's record (0x9a4 bytes and more) as these read it: +8 its progress
 * along the track (the leader's against it, the cop's against what it had),
 * +0x1c its node on the track, +0x98 its place, +0xa4 its speed's vector,
 * +0x10c, +0x114 its width, +0x164 the race's stage, +0x184 a slice
 * it is to be put back on, +0x1f0 its index, +0x200 its flags (1 a human's,
 * 4 a cop's, 0x20 the player's), +0x204/+0x208 its laps, +0x220 its choice
 * (+0x14 the car's model, +0x30 its pursuit class -- an index of the class
 * records at 0x552274, 0x18 bytes: +4 a flag, +8 how keen its cops are),
 * +0x2bc, +0x2c4 the player's kind of control, +0x509 the brake, +0x528 its
 * handling (+0x1cc its top speed), +0x5f4 its going backwards, +0x620 and
 * +0x621 the pursuit's flags (0x20 of +0x620: it is chased; of +0x621: 0x10
 * against the traffic, 0x40 the cop may reset it, 0x80 it is on the radio),
 * +0x624 the car a cop chases, +0x628 its pursuit record (+0x1c, +0x2c),
 * +0x638 its lane, +0x650 a countdown, +0x654, +0x660, +0x6d8 the car it
 * follows, +0x6e0 the cop's state (0 to 7, a switch's), +0x6e4 its chase's
 * count, +0x6ec, +0x700 its pace, +0x704/+0x708 the frame and the place of
 * its last progress, +0x710, +0x714 its radio's voice, +0x7b0 its target
 * speed (signed as it goes: the sign bit of +0x7b3 flipped where the track
 * runs backwards [0x6fd4c0] or the car goes against it), +0x7b4, +0x7b8,
 * +0x7bc its speed's factor, +0x7c0 its speed, +0x7c4 the speed's size,
 * +0x7d4.  The track's nodes are 0x24 bytes at [0x5dd948], [0x5dd940] of
 * them: +0x13 the lanes on either side (a nibble each), +0x17 and +0x1b the
 * road's widths either side, +0x11..+0x13 its heading's bytes.
 *
 * The pursuit's globals: 0x56eef0..0x56ef6e the chases (three: the cops'
 * cars 0x56ef38, their stages 0x56ef44, their counts 0x56ef5c, flags
 * 0x56ef68/0x56ef6e, the scores 0x56eef0, 0x56eefc, 0x56ef08, 0x56ef20,
 * 0x56ef14..0x56ef1c), 0x56eeb4..0x56eebc the lanes' times, 0x56ef3c the car
 * the cops chase, 0x56ef48 the chase's level, 0x56ebb4/0x56ebb8 the race's
 * leader and its kind.  The radio's: 0x56ec90 its phrases' names (8 bytes
 * each), 0x56ee28 each car's speech bank, 0x56ee68 and 0x5524cc each voice's
 * frames since it spoke, 0x5524c8 the frames since anyone did, 0x5524ec the
 * voice that spoke last, 0x5524f0 a car's index, 0x5524f4 a "help" pending,
 * 0x5524f8 and 0x552520 each voice's last place and its prefix, 0x552548 a
 * table of floats by a random number (0x554f10..0x554f18 its generator's
 * state), 0x7dd378 the cops' radio's distance.
 *
 * Each is a typed function (its arguments named, its locals C++'s, the arena's
 * memory where it is), called as C++.  The x87's arithmetic is fp's in the
 * code's order of operands, a float kept where the code stores one; a
 * compare's status word in ax as fp::compare has it.  Where another file's
 * callee takes a frame's address (the radar's record) the frame is in the
 * arena (arena::Locals); the lines of speech are C++ locals, left unset in
 * places the code leaves unset too.  The switches
 * go by the targets nfs3.exe's tables hold (0x409be0, 0x40a3f0, 0x40a55c,
 * 0x40aab0).  The other typed files' functions are called as C++. */
namespace nfs3hp
{
namespace pursuit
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
using s16 = nfs::s16;

// The race's: its type (3 Hot Pursuit), its mode (1 a split screen), the
// track backwards, the frame counter, the pursuit's level and switches.
constexpr u32 kRaceFrame = 0x7d3684;
constexpr u32 kNodeCount = 0x5dd940, kNodes = 0x5dd948;
// The class records of the pursuit (0x18 bytes), by the car's +0x30.
constexpr u32 kClassKind = 0x552274, kClassFlag = 0x552278, kClassKeen = 0x55227c;
// What is called directly: the game's lane votes (0x40de30); and of the typed files' those whose eax a thunk
// here leaves, which their headers give only as whether (a cop near, a node within reach, the cop
// held, the car driven on), or that the code hands words that lie in the arena (the tunnel's test,
// which takes a copy of the place).  The menu files' (the radar, the places named,
// the car put on its node and settled, the car ticketed), memset, strstr and the car's
// chosen colour are called as C++, the eax they leave given back.

u16 half(App* app, u32 a) { return app->getMemory<u16>(a); }
s32 s(u32 v) { return s32(v); }

/* 0x439790 (port::fields'): model's chosen colour for player. */
u32 chosenColour(App* app, u32 model, u32 player)
{
    const int32_t colour =
        port::fields::chosenColour(app, model, std::int32_t(player));
    return u32(colour);
}

// The game's constants as the x87 loads them.
Float f32(App* app, u32 a) { return Float(app->getMemory<float>(a)); }
Float f64(App* app, u32 a) { return Float(app->getMemory<double>(a)); }

/* The node `node`'s record: 0x24 bytes each from [0x5dd948]. */
u32 nodeRecord(App* app, u32 node)
{
    return (node * 8 + node) * 4 + at(app, kNodes);
}

// ---- For the typed functions below: no registers, C++ locals, the arena's memory where it is. ----

using i32 = std::int32_t;

// A car's fields (see the comment at the top).
constexpr u32 kCarProgress = 8, kCarNode = 0x1c, kCarSpeedSize = 0x10c, kCarWidth = 0x114, kCarRaceStage = 0x164,
                kCarIndex = 0x1f0, kCarFlags = 0x200, kCarLapsDone = 0x204, kCarLapsStart = 0x208,
                kCarChoice = 0x220, kCarControl = 0x2c4, kCarBrake = 0x509, kCarHandling = 0x528,
                kCarBackwards = 0x5f4, kCarPursuitFlags = 0x620, kCarPursuitFlagsHigh = 0x621, kCarChased = 0x624,
                kCarRecord = 0x628, kCarLane = 0x638, kCarCountdown = 0x650, kCarJitter = 0x654, kCarNight = 0x660,
                kCarFollowed = 0x6d8, kCarCopState = 0x6e0, kCarChaseCount = 0x6e4, kCarStateUntil = 0x6ec,
                kCarPace = 0x700, kCarProgressFrame = 0x704, kCarProgressPlace = 0x708, kCarReach = 0x710,
                kCarVoice = 0x714, kCarTarget = 0x7b0, kCarTargetSign = 0x7b3, kCarAcross = 0x7b4,
                kCarSide = 0x7b8, kCarFactor = 0x7bc, kCarSpeed = 0x7c0, kCarSpeedAbs = 0x7c4, kCarOut = 0x7d4;
// The choice's (+0x220) model and pursuit class, the handling's top speed, the pursuit record's.
constexpr u32 kChoiceModel = 0x14, kChoiceClass = 0x30, kHandlingTopSpeed = 0x1cc, kRecordReset = 0x1c,
                kRecordHeld = 0x2c;
// Of +0x200: a human's car, a cop's, the player's.  Of +0x620: chased.  Of +0x621: against the
// traffic, may be reset, on the radio.
constexpr u8 kFlagHuman = 1, kFlagCop = 4, kFlagPlayer = 0x20, kFlagChased = 0x20, kFlagAgainst = 0x10,
               kFlagMayReset = 0x40, kFlagOnRadio = 0x80;
// A track node's (0x24 bytes): its lanes either side (a nibble each), the road's widths either side.
constexpr u32 kNodeSize = 0x24, kNodeLanes = 0x13, kNodeLeftWidth = 0x17, kNodeRightWidth = 0x1b;
// A class record's size.
constexpr u32 kClassSize = 0x18;
// 11 as a float's bits: the target speed of a car pulled over.
constexpr u32 kPulledOverBits = 0x41300000, kOneBits = 0x3f800000;
// The chases: their cops, stages, cars, counts, flags; the scores.
constexpr u32 kChaseCops = 0x56ef38, kChaseStages = 0x56ef44, kChaseCars = 0x56ef50, kChaseCounts = 0x56ef5c,
                kChaseOn = 0x56ef68, kChaseLive = 0x56ef6e, kScoreSpeed = 0x56eef0, kScoreFree = 0x56eefc,
                kScoreStage = 0x56ef08, kScoreLeft = 0x56ef14, kScoreOwn = 0x56ef18, kScoreRight = 0x56ef1c,
                kScoreClose = 0x56ef20;
constexpr i32 kChases = 3;
// The lanes' times: the left's, the outer lanes', the right's.
constexpr u32 kLaneTimeLeft = 0x56eeb4, kLaneTimeOuter = 0x56eeb8, kLaneTimeRight = 0x56eebc;
// The cars a cop chases (0x56ef3c), the chase's level, its other level.
constexpr u32 kChasedCar = 0x56ef3c, kChaseLevel = 0x56ef48, kChaseLevelToo = 0x56ec80;
// The cops' list and count.
constexpr u32 kCops = 0x5efa88, kCopCount = 0x5efd88;
// The radio's: its load, the car of [0x5524f0], each voice's frames since it spoke.
constexpr u32 kRadioLoad = 0x7dd378, kRadioCar = 0x5524f0, kVoiceQuiet = 0x56ee68, kVoiceSpoke = 0x5524cc,
                kRadioQuiet = 0x5524c8;
constexpr i32 kVoices = 8;

float f32At(App* app, u32 a) { return app->getMemory<float>(a); }
void putFloat(App* app, u32 a, float f) { app->getMemory<float>(a) = f; }

float floatOf(u32 bits)
{
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

/* x87 compares as the jumps after fnstsw ax; sahf read them: below (carry) and below-or-equal also
 * for a NaN, above and above-or-equal not -- each as the C++ compare that agrees on every value. */
bool isBelow(const Float& a, const Float& b) { return !(a >= b); }
bool isBelowEqual(const Float& a, const Float& b) { return !(a > b); }
bool isAbove(const Float& a, const Float& b) { return a > b; }
bool isAboveEqual(const Float& a, const Float& b) { return a >= b; }

/* The sign of the car's target speed flipped, a byte as the code does it. */
void flipTarget(App* app, u32 car) { putByte(app, car + kCarTargetSign, byte(app, car + kCarTargetSign) ^ 0x80); }

/* The car's pursuit class's record's offset (its index times 0x18). */
u32 classOf(App* app, u32 car) { return placeAt<u32>(app, at(app, car + kCarChoice) + kChoiceClass) * kClassSize; }

/* The keenness of the car's class's cops. */
i32 keenness(App* app, u32 car) { return i32(at(app, classOf(app, car) + kClassKeen)); }

/* The two outer lanes of a node: 6 less its lanes on the left, its lanes on the right and 7. */
i32 outerLeft(App* app, u32 n) { return 6 - ((byte(app, n + kNodeLanes) >> 4) & 0xf); }
i32 outerRight(App* app, u32 n) { return (byte(app, n + kNodeLanes) & 0xf) + 7; }

/* What the radio's callers keep as the handle where a voice past the 8 takes one (sayCallSignOf,
 * saySpeedOf): 0 from every caller (the race's start by C++, the tasks' list). */
constexpr u32 kKeptHandle = 0;

/* 0x40f050 (aiplan::carInReach) of the car and the distance 0: whether a cop is near. */
bool copNear(App* app, u32 car)
{
    return aiplan::carInReach(app, car, 0);
}

/* 0x439780 (port::fields::customColourOf): car `car`'s custom colour's number. */
u32 customColourNumber(App* app, u32 car)
{
    const int32_t number = port::fields::customColourOf(app, car);
    return u32(number);
}

}  // namespace

// The typed functions called before they are written.
void followChasedCar(App* app, u32 car);

void resetOnTrackOf(App* app, u32 car, u32 record);

/* The target speed of the car pulled over at the roadside: 0 where it is in one of its node's outer
 * lanes (6 less the lanes on the left, or the lanes on the right and 7), else 11; its sign flipped
 * where the track runs backwards, and again where the car goes backwards. */
void stopAtRoadside(App* app, u32 car)
{
    const u32 n = nodeRecord(app, at(app, car + kCarNode));
    const i32 lane = i32(at(app, car + kCarLane));
    const bool outer = outerLeft(app, n) == lane || outerRight(app, n) == lane;
    put(app, car + kCarTarget, outer ? 0 : kPulledOverBits);
    if (gameSettings(app).backwards != 0)
        flipTarget(app, car);
    if (at(app, car + kCarBackwards) != 0)
        flipTarget(app, car);
}

/* 150 frames more to the lanes' time of where the car is: the outer lanes' where it is in one of its
 * node's outer lanes, else the left's (lanes under 7) or the right's. */
void addLaneTime(App* app, u32 car)
{
    const u32 n = nodeRecord(app, at(app, car + kCarNode));
    const i32 lane = i32(at(app, car + kCarLane));
    const bool outer = outerLeft(app, n) == lane || outerRight(app, n) == lane;
    const u32 counter = outer ? kLaneTimeOuter : lane < 7 ? kLaneTimeLeft : kLaneTimeRight;
    put(app, counter, at(app, counter) + 0x96);
}

// A car's side across the road to the road's units (a lane's width 2^15): a double.
constexpr double kSideToRoad = 65536.0;  // [0x5363dc]

/* The target speed of the car the cops stopped: 11 where it is within the track's first 20 nodes (the
 * way the track runs) with both its sides (+0x7b8 less and more its width) within the road either side
 * at its node (its lanes there times their widths), else 0; its sign flipped where the track runs
 * backwards.  (Each side's place is worked out twice, as the code does from the double it keeps.) */
void stopForCops(App* app, u32 car)
{
    const bool backwards = gameSettings(app).backwards != 0;
    const i32 index = i32(at(app, car + kCarNode));
    const bool farFromStart = backwards ? index < i32(at(app, kNodeCount) - 0x14) : index > 0x14;
    const Float side = f32(app, car + kCarSide);
    const float low = float(fp::sub(side, f32(app, car + kCarWidth)));
    const float high = float(fp::add(side, f32(app, car + kCarWidth)));
    const u32 n = nodeRecord(app, u32(index));
    const auto leftEdge = [&] {
        return i32(0u - ((byte(app, n + kNodeLanes) >> 4) & 0xf) * (u32(byte(app, n + kNodeLeftWidth)) << 15));
    };
    const auto rightEdge = [&] {
        return i32((u32(byte(app, n + kNodeRightWidth)) << 15) * (byte(app, n + kNodeLanes) & 0xf));
    };
    const Float lowPlace = fp::mul(Float(low), Float(kSideToRoad));
    i32 place = fp::toInteger<i32>(lowPlace);
    bool stop = place < leftEdge();
    if (!stop)
    {
        place = fp::toInteger<i32>(lowPlace);
        stop = place > rightEdge();
    }
    if (!stop)
    {
        const Float highPlace = fp::mul(Float(high), Float(kSideToRoad));
        place = fp::toInteger<i32>(highPlace);
        stop = place < leftEdge();
        if (!stop)
        {
            place = fp::toInteger<i32>(highPlace);
            stop = place > rightEdge() || farFromStart;
        }
    }
    put(app, car + kCarTarget, stop ? 0 : kPulledOverBits);
    if (backwards)
        flipTarget(app, car);
}

// The class factor's: by the chase's kind 0 and 1 (floats), every second and fourth quarter of 512
// frames, the keenness's step and its start, a class of keenness 1's (doubles).
constexpr float kKindZeroFactor = 0.94f;  // [0x5363e4]
constexpr float kKindOneFactor = 0.97f;  // [0x5363e8]
constexpr double kSecondQuarter = 1.05;  // [0x5363ec]
constexpr double kFourthQuarter = 0.95;  // [0x5363f4]
constexpr double kKeenStep = 0.05;  // [0x5363fc]
constexpr double kKeenOne = 0.97;  // [0x536404]

/* Whether the class's factor is 1 at once: a single player's race of type 2. */
bool knockoutAlone(App* app)
{
    return gameSettings(app).raceType == 2 && s(gameSettings(app).playMode) < 1;
}

/* The factor of the car's speed by its pursuit's class: 1 in a single player's knockout; else 1 times
 * [0x5363e4] or [0x5363e8] by its chase's kind (0x404610: 0 or 1), then times [0x5363ec] or [0x5363f4]
 * every second and fourth quarter of 512 frames where its class has no flag, then by its class's
 * keenness -- a chased car's 1 + keen * [0x5363fc] ([0x5363f4] the 1), else [0x5363f4] for 0 and
 * [0x536404] for 1. */
float classFactor(App* app, u32 car)
{
    float factor = 1.0f;
    if (knockoutAlone(app))
        return factor;
    const u32 kind = airace::classRuleOf(app, car);
    if (kind == 0)
        factor = float(fp::mul(Float(factor), Float(kKindZeroFactor)));
    else if (kind == 1)
        factor = float(fp::mul(Float(factor), Float(kKindOneFactor)));
    const i32 quarter = (s(at(app, kRaceFrame)) >> 7) & 3;
    if (at(app, classOf(app, car) + kClassFlag) == 0)
    {
        if (quarter == 1)
            factor = float(fp::mul(Float(factor), Float(kSecondQuarter)));
        if (quarter == 3)
            factor = float(fp::mul(Float(factor), Float(kFourthQuarter)));
    }
    if ((byte(app, car + kCarPursuitFlags) & kFlagChased) != 0)
    {
        const Float keen = Float(s(at(app, classOf(app, car) + kClassKeen)));
        factor = float(fp::mul(fp::add(fp::mul(keen, Float(kKeenStep)), Float(kFourthQuarter)), Float(factor)));
    }
    else
    {
        const u32 keen = at(app, classOf(app, car) + kClassKeen);
        if (keen == 0 || keen == 1)
            factor = float(fp::mul(Float(factor), Float(keen == 0 ? kFourthQuarter : kKeenOne)));
    }
    return factor;
}

// The radar's record (0x4c8040 writes it, 0x20 bytes in the frame): the car ahead's speed (a float), how
// far ahead (a signed short), its kind.
constexpr u32 kRadarSpeed = 8, kRadarAhead = 0xc, kRadarKind = 0x10;
// The radar's factor's step by the distance (a float), and the speed under which a car close behind
// brakes, as a float's bits (3).
constexpr u32 kSlowBits = 0x40400000;
constexpr float kRadarStep = 0.03f;  // [0x53640c]

/* The factor of the car's speed by the radar's word on it (0x4c8040 into the frame's record: how far
 * the car ahead is, its kind) -- 1 but where the race is a network one
 * and the car is the network's to drive: a car well behind the one ahead (past 20 nodes on the last lap,
 * 50 else) is put back on the track where the radar says (resetOnTrack, where its kind is 1); else, but
 * for a car the player steers with a pad (+0x2c4 3), 1 + (2 - the distance) * [0x53640c], no less than
 * 0 -- a human's car close behind and slow braking and let back with the traffic, marked against the
 * traffic past 30 ahead, let go under 2. */
float radarFactorOf(App* app, u32 car)
{
    const arena::Locals frame(app, 0x20, 0x18);
    const u32 record = frame - 0x20;
    if (gameSettings(app).networkGame == 0)
        return 1.0f;
    if (half(app, 0x7a22da) != 0 && s(gameSettings(app).humanCount) <= s(at(app, car + kCarIndex)))
        return 1.0f;
    const u32 word = frontend::netsession::playerControls(app, record, at(app, car + kCarIndex));
    if (word == 0)
        return 1.0f;
    const u32 lastLap = gameSettings(app).laps - 1;
    const u32 behindMost = at(app, car + kCarLapsDone) - at(app, car + kCarLapsStart) == lastLap ? 0x14 : 0x32;
    const i32 ahead = s16(half(app, record + kRadarAhead));
    if (-ahead > s(behindMost))
    {
        if (at(app, record + kRadarKind) != 1)
            return 1.0f;
        resetOnTrackOf(app, car, record);
        return 1.0f;
    }
    if (at(app, car + kCarControl) == 3)
        return 1.0f;
    if (s(gameSettings(app).humanCount) > s(at(app, car + kCarIndex)))
    {
        const i32 distance = ahead <= 0 ? -ahead : ahead;
        if (distance < 2 && s(at(app, record + kRadarSpeed)) < i32(kSlowBits))
        {
            putByte(app, car + kCarBrake, 0xff);
            put(app, car + kCarTarget, 0);
            putByte(app, car + kCarPursuitFlagsHigh, byte(app, car + kCarPursuitFlagsHigh) & ~kFlagAgainst);
        }
        else if (ahead > 0x1e)
            putByte(app, car + kCarPursuitFlagsHigh, byte(app, car + kCarPursuitFlagsHigh) | kFlagAgainst);
        else if (ahead < 2)
        {
            putByte(app, car + kCarBrake, 0);
            putByte(app, car + kCarPursuitFlagsHigh, byte(app, car + kCarPursuitFlagsHigh) & ~kFlagAgainst);
        }
    }
    const float factor = float(fp::add(fp::mul(Float(2 - ahead), Float(kRadarStep)), Float(1.0f)));
    return isAboveEqual(0.0, factor) ? 0.0f : factor;
}

// The race's leader and its kind.
constexpr u32 kLeader = 0x56ebb8, kLeaderKind = 0x56ebb4;

/* The factor of the car's speed by its place against the race's leader -- 1 without one; by the
 * leader's kind: 0 (the car behind by more than 5, 10 or 15 places, by the race's type and the series'
 * switches) 1.15 or 1.1 to catch up, 1 else; 1 (ahead by 100, 70 or 50) 0.85, 1 else; 2 by the
 * switches 0.95, 0.85, 0.8, 0.9.  No less than 1 in a knockout on track 8, no more than 1 in a race of
 * more than one player.  The leader written back as it was, as the code does. */
float leaderFactorOf(App* app, u32 car)
{
    const GameSettings& race = gameSettings(app);
    const u32 leader = at(app, kLeader);
    float factor = 1.0f;
    if (leader != 0)
    {
        const u32 kind = at(app, kLeaderKind);
        const bool series = race.raceType == 1 || race.raceType == 2;
        if (kind == 0)
        {
            const u32 lead = series && race.seriesVariant == 1 ? 5 : race.seriesRace == 1 ? 0xa : 0xf;
            if (s(lead + at(app, car + kCarProgress)) >= s(at(app, leader + kCarProgress)))
                factor = 1.0f;
            else
                factor = floatOf(series ? 0x3f933333 : 0x3f8ccccd);
        }
        else if (kind != 2)
        {
            const u32 lead = series && race.seriesVariant == 1 ? 0x64 : race.seriesRace == 1 ? 0x46 : 0x32;
            factor = s(lead + at(app, leader + kCarProgress)) <= s(at(app, car + kCarProgress)) ? floatOf(0x3f59999a) : 1.0f;
        }
        else if (race.seriesRace == 1)
            factor = floatOf(0x3f733333);
        else if (race.raceType == 3)
            factor = floatOf(0x3f59999a);
        else if (s(at(app, car + 0x2bc)) >= 6 && race.playMode == 0)
            factor = floatOf(0x3f4ccccd);
        else
            factor = floatOf(0x3f666666);
        // Each clamp through a double, as the code keeps it: 1 where the compare says so, else the factor.
        if (race.raceType == 2 && race.track == 8 && isAbove(1.0, factor))
            factor = 1.0f;
        if (s(race.playMode) > 1 && isBelow(1.0, factor))
            factor = 1.0f;
    }
    put(app, kLeader, leader);
    return factor;
}

/* The car's target speed: its node's (0x40ed40), signed as it goes (the track backwards, the car
 * against the traffic), then kept to the chased car's (followChasedCar). */
void nodeTarget(App* app, u32 car)
{
    const float speed = aiplan::trafficSpeed(app, at(app, car + kCarNode));
    putFloat(app, car + kCarTarget, speed);
    if (gameSettings(app).backwards != 0)
        flipTarget(app, car);
    if ((byte(app, car + kCarPursuitFlagsHigh) & kFlagAgainst) != 0)
        flipTarget(app, car);
    followChasedCar(app, car);
}

/* The car no longer marked chased (+0x620), but where one of the cops [0x5efa88..], [0x5efd88] of them,
 * chases it (+0x624). */
void releaseChase(App* app, u32 car)
{
    putByte(app, car + kCarPursuitFlags, byte(app, car + kCarPursuitFlags) & ~kFlagChased);
    for (i32 i = 0; i < s(at(app, kCopCount)); ++i)
    {
        const u32 chased = at(app, at(app, u32(i) * 4 + kCops) + kCarChased);
        if (car == chased)
        {
            putByte(app, chased + kCarPursuitFlags, byte(app, chased + kCarPursuitFlags) | kFlagChased);
            return;
        }
    }
}

// The computer's speed past which the pace eases it, its offset (doubles); the cops' chase speed
// against the traffic (a float).
constexpr u32 kAgainstSpeed = 0x56f224;
constexpr double kEasedPast = 67.0545;  // [0x536414]
constexpr double kEasedOffset = -67.0545;  // [0x53641c]

/* The car's target speed [+0x7b0] and its factor [+0x7bc]: the computer's speed at its node (0x40e080)
 * -- past [0x536414], with a pace +0x700 over 1, eased: (speed + [0x53641c]) * pace + [0x536414] -- or
 * [0x56f224] against the traffic; no more than its top speed times the track's pace (0x40ee80); times
 * the factors of its class, the leader, the radar (with two of 1 the game leaves) and the pace, the
 * product no more than 1 (1 where [0x6fd4fc] & 0x20); signed as it goes. */
void targetSpeedOf(App* app, u32 car)
{
    const u32 slice = at(app, car + kCarNode);
    const float pace = aiplan::trackTuningSpeed(app);
    const bool against = (byte(app, car + kCarPursuitFlagsHigh) & kFlagAgainst) != 0;
    if (!against)
    {
        const Float speed = Float(aiplan::targetSpeed(app, slice));
        putFloat(app, car + kCarTarget, float(speed));
        if (isAbove(speed, Float(kEasedPast)))
        {
            const Float carPace = f32(app, car + kCarPace);
            if (isBelow(1.0, carPace))
                putFloat(app, car + kCarTarget,
                         float(fp::add(fp::mul(fp::add(speed, Float(kEasedOffset)), carPace), Float(kEasedPast))));
        }
    }
    else
        put(app, car + kCarTarget, at(app, kAgainstSpeed));
    const float top = float(fp::mul(f32(app, at(app, car + kCarHandling) + kHandlingTopSpeed), Float(pace)));
    if (isAbove(f32(app, car + kCarTarget), top))
        putFloat(app, car + kCarTarget, top);
    const float byClass = classFactor(app, car);
    const float first = 1.0f;
    const float byLeader = leaderFactorOf(app, car);
    const float second = 1.0f;
    const float byRadar = radarFactorOf(app, car);
    const Float product = fp::mul(fp::mul(Float(byRadar),
                                          fp::mul(fp::mul(fp::mul(Float(byClass), Float(first)), Float(byLeader)), Float(pace))),
                                  Float(second));
    putFloat(app, car + kCarFactor, float(product));
    const Float kept = Float(double(product));  // through a double, as the code keeps it
    const bool over = isBelow(1.0, kept);
    putFloat(app, car + kCarFactor, float(over ? Float(1.0) : kept));
    if ((std::uint8_t(gameSettings(app).raceFlags) & 0x20) != 0)
        put(app, car + kCarFactor, kOneBits);
    putFloat(app, car + kCarTarget, float(fp::mul(f32(app, car + kCarFactor), f32(app, car + kCarTarget))));
    if (gameSettings(app).backwards != 0)
        flipTarget(app, car);
    if ((byte(app, car + kCarPursuitFlagsHigh) & kFlagAgainst) != 0)
        flipTarget(app, car);
}

// The share of the gap a chase of level 2 eases back by (a double).
constexpr double kEaseBack = 0.5;  // [0x536424]

/* The car's target speed kept to the chased car's [0x56ef3c] (not the player's) where both go the same
 * way and the target is past the chased car's speed: the chased car's speed at the chase's level 1 or
 * under, at 2 the target eased back by [0x536424] of the gap. */
void matchChased(App* app, u32 car)
{
    const u32 chased = at(app, kChasedCar);
    if (chased == 0 || (byte(app, chased + kCarFlags) & kFlagPlayer) != 0)
        return;
    const bool carBack = isAbove(0.0, f32(app, car + kCarSpeed));
    const bool chasedBack = isAbove(0.0, f32(app, chased + kCarSpeed));
    if (carBack != chasedBack)
        return;
    const Float target = f32(app, car + kCarTarget);
    const bool forwards = isBelow(0.0, target);
    const float size = forwards ? float(target) : float(-target);
    const Float gap = Float(double(fp::sub(Float(size), f32(app, chased + kCarSpeedAbs))));  // kept as a double
    if (isAboveEqual(0.0, gap))
        return;
    const u32 level = at(app, kChaseLevel);
    if (s(level) <= 1)
    {
        const u32 speed = at(app, chased + kCarSpeed);
        put(app, car + kCarTarget, speed);
        return;
    }
    if (level != 2)
        return;
    const Float back = fp::mul(gap, Float(kEaseBack));
    const Float now = f32(app, car + kCarTarget);
    const bool down = isBelow(0.0, now);
    putFloat(app, car + kCarTarget, float(down ? fp::sub(now, back) : fp::add(now, back)));
}

/* For a car of a class keener than 2 with no cop near it (0x40f050): 15 more to each chase's score
 * [0x56ef20] whose car is a cop's, on, and 1 to 9 behind -- but where the chase's level [0x56ec80] is
 * 5 or more. */
void scoreCloseCopsOf(App* app, u32 car)
{
    if (keenness(app, car) <= 2)
        return;
    if (copNear(app, car))
        return;
    if (s(at(app, kChaseLevelToo)) >= 5)
        return;
    for (u32 i = 0; i < u32(kChases); ++i)
    {
        const u32 chaser = at(app, i * 4 + kChaseCars);
        if (chaser != 0 && half(app, i * 2 + kChaseLive) != 0 && (byte(app, chaser + kCarFlags) & kFlagCop) != 0)
        {
            const i32 behind = s(0u - at(app, i * 4 + kChaseCounts));
            if (behind < 0xa && behind > 0)
                put(app, i * 4 + kScoreClose, at(app, i * 4 + kScoreClose) + 0xf);
        }
    }
}

// A frame's step of the lanes' times that have begun.
constexpr u32 kLaneTimeStep = 0x16;

/* The lanes' times that have begun, 22 on each. */
void growLaneTimesBy(App* app)
{
    for (const u32 time : {kLaneTimeLeft, kLaneTimeOuter, kLaneTimeRight})
        if (at(app, time) != 0)
            put(app, time, at(app, time) + kLaneTimeStep);
}

/* The score of the lane the car will take, 4 nodes on (0x40e160, 0x40e0c0), against its own [+0x638]:
 * 2 for a cop's (the lane walked into its node's lanes), else 6 for a chase of kind 0 (0x404610), 12 or
 * 10 by its class -- to the left's [0x56ef14], its own [0x56ef18] or the right's [0x56ef1c]; nothing
 * against the traffic, with a cop near, or without a lane. */
void scoreLaneOf(App* app, u32 car)
{
    if ((byte(app, car + kCarPursuitFlagsHigh) & kFlagAgainst) != 0)
        return;
    if (copNear(app, car))
        return;
    const u32 ahead = aiplan::nodeAhead(app, car, 4);
    const u32 laneFound = aiplan::roadKind(app, ahead);
    i32 lane = i32(laneFound);
    if (lane == 0)
        return;
    u32 score;
    if ((byte(app, car + kCarFlags) & kFlagCop) != 0)
    {
        // Walked towards the middle (7) until within the node's lanes.
        for (;;)
        {
            const u32 n = nodeRecord(app, ahead);
            if (lane >= 7 - ((byte(app, n + kNodeLanes) >> 4) & 0xf) && lane <= (byte(app, n + kNodeLanes) & 0xf) + 6)
                break;
            lane += lane >= 7 ? -1 : 1;
        }
        score = 2;
    }
    else
    {
        const u32 kind = airace::classRuleOf(app, car);
        score = kind == 0 ? 6 : keenness(app, car) > 2 ? 0xc : 0xa;
    }
    const i32 own = s(at(app, car + kCarLane));
    const u32 into = lane < own ? kScoreLeft : lane == own ? kScoreOwn : kScoreRight;
    put(app, into, at(app, into) + score);
}

/* The chases' scores where no cop is near the car (0x40f050): 5 more to [0x56eefc] for each chase
 * without a cop, -6 (-24 for the player's car, halved where the chase's flag 0x56ef68 is off) to
 * [0x56ef08] for each of stage under 3. */
void scoreChasesOf(App* app, u32 car)
{
    if (copNear(app, car))
        return;
    for (u32 i = 0; i < u32(kChases); ++i)
    {
        const u32 cop = at(app, i * 4 + kChaseCops);
        if (cop == 0)
        {
            put(app, i * 4 + kScoreFree, at(app, i * 4 + kScoreFree) + 5);
            continue;
        }
        if (s(at(app, i * 4 + kChaseStages)) >= 3)
            continue;
        i32 score = (byte(app, cop + kCarFlags) & kFlagPlayer) != 0 ? -0x18 : -6;
        if (half(app, i * 2 + kChaseOn) == 0)
        {
            score /= 2;
        }
        put(app, i * 4 + kScoreStage, at(app, i * 4 + kScoreStage) + u32(score));
    }
}

// The debug text's: its row's kind (0x4b) and column (0xf), its chase count's format ("V%d") and a blank.
constexpr u32 kDebugKind = 0x4b, kDebugColumn = 0xf, kChaseCountText = 0x53642c, kBlankText = 0x536430;

/* The car on the radio (+0x621 | 0x80) where it is of a keen class, has been chased (+0x6e4), is not
 * out (+0x7d4) and one of the chases of stage 0 to 4 is its cop's; then the debug text of its chase's
 * count ("V%d", or blank) at its index's row (0x42d520, which keeps every register). */
void radioChaseCountOf(App* app, u32 car)
{
    if (keenness(app, car) > 2 && s(at(app, car + kCarChaseCount)) > 0 && at(app, car + kCarOut) == 0
        && at(app, car + kCarChased) != 0)
    {
        for (u32 i = 0; i < u32(kChases); ++i)
        {
            if (at(app, car + kCarChased) != at(app, i * 4 + kChaseCops))
                continue;
            const i32 stage = s(at(app, i * 4 + kChaseStages));
            if (stage < 0)
                continue;
            if (stage < 5)
            {
                putByte(app, car + kCarPursuitFlagsHigh, byte(app, car + kCarPursuitFlagsHigh) | kFlagOnRadio);
                break;
            }
        }
    }
    // The debug text's call (0x42d520) is an empty function: its words pushed for it are dead.
    raceload::noHook2(app);
}

// scoreSpeeds' scales: the speed's two and its offset; the scores' by the speed past the cop's, by the
// target past it, and of the stage's (doubles).
constexpr u32 kStageOffset = 0x53644c, kTargetScore = 0x536454, kStageScore = 0x53645c;
constexpr double kStageScale = 0.8;  // [0x53643c]
constexpr double kStageScaleToo = 0.16666666666666666;  // [0x536444]

/* The chases' scores [0x56eef0] by speed, for a car of a class of 2 or under: for each chase with a
 * cop, by how much the car's speed and its target are past the cop's (times [0x53644c] and
 * [0x536454]), and where the chase's stage is under the car's speed's (|speed| * [0x53643c] *
 * [0x536444] + [0x53644c]) by [0x53645c] and [0x53644c] again. */
void scoreSpeedsOf(App* app, u32 car)
{
    if (keenness(app, car) > 2)
        return;
    const i32 stageBySpeed = fp::toInteger<i32>(fp::add(
        fp::mul(fp::mul(f32(app, car + kCarSpeedAbs), Float(kStageScale)), Float(kStageScaleToo)),
        f64(app, kStageOffset)));
    // A score where the value is over 0: the value times the scale, as an integer.
    const auto score = [&](const Float& value, u32 scale, u32 into) {
        if (isAboveEqual(0.0, value))
            return;
        put(app, into, at(app, into) + u32(fp::toInteger<i32>(fp::mul(value, f64(app, scale)))));
    };
    for (u32 i = 0; i < u32(kChases); ++i)
    {
        const u32 cop = at(app, i * 4 + kChaseCops);
        if (cop == 0)
            continue;
        const Float copSpeed = f32(app, cop + kCarSpeed);
        const i32 stage = s(at(app, i * 4 + kChaseStages));
        const float bySpeed = float(fp::sub(f32(app, car + kCarSpeed), copSpeed));
        const float byTarget = float(fp::sub(f32(app, car + kCarTarget), copSpeed));
        score(bySpeed, kStageOffset, i * 4 + kScoreSpeed);
        score(byTarget, kTargetScore, i * 4 + kScoreSpeed);
        if (stage >= stageBySpeed)
            continue;
        score(bySpeed, kStageScore, i * 4 + kScoreSpeed);
        score(byTarget, kStageOffset, i * 4 + kScoreSpeed);
    }
}

// How far behind a car a cop takes it over: 25 nodes, 12 in the rain or snow, halved at night but for a
// car with its lights (+0x660), 25 for a car marked (+0x710 & 0x10); within 0x41 nodes.
constexpr i32 kTakeOverBehind = 0x19, kTakeOverBehindWet = 0xc;
constexpr u32 kTakeOverReach = 0x41;
constexpr u32 kTakeOverCars = 0x5efc08, kTakeOverCount = 0x553078;

/* For each of the cars [0x5efc08..], [0x553078] of them: where the cop is within reach of it (0x40f000,
 * its node against the node so far behind the car, 0x40e160), the cop takes it over (0x40f100).  Gives
 * whether the last of these was taken over (0 for none). */
bool takeOverCarsOf(App* app, u32 cop)
{
    bool lastTaken = false;
    for (u32 i = 0; s(i) < s(at(app, kTakeOverCount)); ++i)
    {
        const u32 car = at(app, i * 4 + kTakeOverCars);
        if (car == 0)
            continue;
        i32 behind = gameSettings(app).weather != 0 ? kTakeOverBehindWet : kTakeOverBehind;
        if (gameSettings(app).night != 0 && at(app, car + kCarNight) == 0)
            behind /= 2;
        if ((byte(app, car + kCarReach) & 0x10) != 0)
            behind = kTakeOverBehind;
        const u32 back = aiplan::nodeAhead(app, car, u32(-behind));
        const bool reach = aiplan::nodeInRun(app, at(app, cop + kCarNode), back, kTakeOverReach);
        lastTaken = reach;
        if (reach)
        {
            const u32 taken = aiplan::answerOne(app);
            lastTaken = taken != 0;
        }
    }
    return lastTaken;
}

/* The cop back to state 1, its record's +0x1c cleared, and the car reset (0x429100) where it may be
 * (+0x621 & 0x40). */
void startResetOf(App* app, u32 cop)
{
    const u32 record = at(app, cop + kCarRecord);
    put(app, cop + kCarCopState, 1);
    put(app, record + kRecordReset, 0);
    if ((byte(app, cop + kCarPursuitFlagsHigh) & kFlagMayReset) == 0)
        return;
    racestart::resetCarOf(app, cop);
}

// The race's frames before a car stuck may be reset, and how long it is let stay so.
constexpr i32 kStuckAfter = 0x480, kStuckFor = 0x180;

/* The car's progress: where it has gained no place since [+0x708] (its record's +0x2c 0, the race past
 * 1152 frames, not a network one), 384 frames on from [+0x704] it is reset (0x429100, the frame noted);
 * else its place and the frame noted. */
void checkProgressOf(App* app, u32 car)
{
    bool stuck = s(at(app, car + kCarProgressPlace)) >= s(at(app, car + kCarProgress))
                 && at(app, at(app, car + kCarRecord) + kRecordHeld) == 0;
    const u32 now = stuck ? at(app, kRaceFrame) : 0;
    stuck = stuck && s(now) > kStuckAfter && gameSettings(app).networkGame == 0;
    if (stuck)
    {
        if (s(at(app, car + kCarProgressFrame) + kStuckFor) >= s(now))
            return;
        put(app, car + kCarProgressFrame, now);
        racestart::resetCarOf(app, car);
        return;
    }
    put(app, car + kCarProgressPlace, at(app, car + kCarProgress));
    put(app, car + kCarProgressFrame, at(app, kRaceFrame));
}

// A cop's states (+0x6e0): chasing, taking a car over, at its node's speed, stopped, pulling a car
// over at the roadside, halted, waiting.
constexpr u32 kCopChasing = 1, kCopTakingOver = 2, kCopAtNodeSpeed = 3, kCopStopped = 4, kCopPullingOver = 5,
                kCopHalted = 6, kCopWaiting = 7;
// The cop's pace from its top speed: the offset and the scale (doubles).
constexpr double kPaceOffset = -67.0545;  // [0x536464]
constexpr double kPaceScale = 0.045774224105044226;  // [0x53646c]
// A car pulled over: moving under [0x536474] it is stopped; under [0x53647c] it is ticketed (doubles).
constexpr u32 kPulledOverSlow = 0x53647c;
constexpr double kPulledOverMoving = 0.9;  // [0x536474]
// Each racer's tickets (0x14 bytes a racer), no more than 5; the frames a car is out of the race.
constexpr u32 kTickets = 0x56ea74, kMostTickets = 5, kOutFrames = 0x140;

/* The cop's step, while it is active (0x40df10) -- its radio mark cleared, then by its state [+0x6e0]:
 *   0 (and past 7): its pace from its top speed, state 1, and on as 1;
 *   1 chasing: its progress, then -- unless it is held (0x404b90) -- steered, its target speed, the
 *     scores, driven; out of the race (0x401500) state 5 for 320 frames (640 where it may be reset), a
 *     human's car on a pad state 4; state 2 where it takes over a car (takeOverCarsOf);
 *   2 the same, fewer of them, back to 1 where it takes over none;
 *   3 at its node's speed, then 1;
 *   4 stopped (stopForCops), the frame noted;
 *   5 pulled over at the roadside: once slow enough (or 320 frames on) the car's tickets counted up to
 *     5, then state 6 or reset (startResetOf);
 *   6 halted: 1 again when no longer out, reset when its record says so;
 *   7 the frame noted.
 * Always true. */
void copStepOf(App* app, u32 cop)
{
    // The car slowed for its class (airace::slowForClassOf).
    bool slowed = false;
    const auto resetHeld = [&] {
        const bool held = airace::slowForClassOf(app, cop);
        slowed = held;
    };
    // Out of the race (airace::isPulledOver): its answer.
    bool outOfRace = false;
    const auto out = [&] { outOfRace = airace::isPulledOver(app, cop); };
    // Out of the race (`out`): state 5 for 320 frames (another 320 where `longer` and the car may be
    // reset); a human's car steered with a pad (+0x2c4 3 or 4) state 4.
    const auto outOrPad = [&](u32 out, bool longer) {
        if (out != 0)
        {
            const u32 until = at(app, kRaceFrame) + kOutFrames;
            put(app, cop + kCarCopState, kCopPullingOver);
            const bool mayReset = (byte(app, cop + kCarPursuitFlagsHigh) & kFlagMayReset) != 0;
            put(app, cop + kCarStateUntil, until);
            if (longer && mayReset)
                put(app, cop + kCarStateUntil, until + kOutFrames);
        }
        const bool human = (byte(app, cop + kCarFlags) & kFlagHuman) != 0;
        if ((human && at(app, cop + kCarControl) == 3) || (human && at(app, cop + kCarControl) == 4))
            put(app, cop + kCarCopState, kCopStopped);
    };
    const auto noteFrame = [&] { put(app, cop + kCarProgressFrame, at(app, kRaceFrame)); };
    const u32 active = aiplan::stepLoading(app, cop);
    if (active == 0)
        return;
    putByte(app, cop + kCarPursuitFlagsHigh, byte(app, cop + kCarPursuitFlagsHigh) & ~kFlagOnRadio);
    switch (at(app, cop + kCarCopState))
    {
    default:  // 0x409c2e
        put(app, cop + kCarCopState, kCopChasing);
        putFloat(app, cop + kCarPace,
                 float(fp::mul(fp::add(f32(app, at(app, cop + kCarHandling) + kHandlingTopSpeed), Float(kPaceOffset)),
                               Float(kPaceScale))));
        [[fallthrough]];
    case kCopChasing:  // 0x409c56
    {
        checkProgressOf(app, cop);
        resetHeld();
        if (slowed)
            return;
        aiplan::beginPlanning(app, cop);
        releaseChase(app, cop);
        targetSpeedOf(app, cop);
        airace::rivalTickDone(app, cop);
        matchChased(app, cop);
        scoreSpeedsOf(app, cop);
        radioChaseCountOf(app, cop);
        scoreChasesOf(app, cop);
        scoreLaneOf(app, cop);
        scoreCloseCopsOf(app, cop);
        aiplan::pickLane(app, cop);
        growLaneTimesBy(app);
        frontend::simopponents::laneSteer(app, cop);
        out();
        outOrPad(outOfRace, true);
        if (takeOverCarsOf(app, cop))
            put(app, cop + kCarCopState, kCopTakingOver);
        return;
    }
    case kCopTakingOver:  // 0x409d4f
    {
        checkProgressOf(app, cop);
        resetHeld();
        if (slowed)
            return;
        aiplan::beginPlanning(app, cop);
        releaseChase(app, cop);
        targetSpeedOf(app, cop);
        scoreChasesOf(app, cop);
        aiplan::pickLane(app, cop);
        growLaneTimesBy(app);
        frontend::simopponents::laneSteer(app, cop);
        out();
        outOrPad(outOfRace, false);
        if (!takeOverCarsOf(app, cop))
            put(app, cop + kCarCopState, kCopChasing);
        return;
    }
    case kCopAtNodeSpeed:  // 0x409e08
        checkProgressOf(app, cop);
        aiplan::beginPlanning(app, cop);
        nodeTarget(app, cop);
        aiplan::pickLane(app, cop);
        frontend::simopponents::laneSteer(app, cop);
        out();
        outOrPad(outOfRace, false);
        // (0x409a80's check, always 1.)
        put(app, cop + kCarCopState, kCopChasing);
        return;
    case kCopStopped:  // 0x409e9c
        stopForCops(app, cop);
        aiplan::beginPlanning(app, cop);
        frontend::simopponents::laneSteer(app, cop);
        noteFrame();
        return;
    case kCopPullingOver:  // 0x409ec1
    {
        aiplan::findCarSlices(app, cop);
        stopAtRoadside(app, cop);
        addLaneTime(app, cop);
        frontend::simopponents::laneSteer(app, cop);
        if (half(app, cop + kCarRaceStage) != 0)
            break;
        if (!isAbove(f32(app, cop + kCarSpeedSize), Float(kPulledOverMoving)))
        {
            noteFrame();
            return;
        }
        if (!isBelow(f32(app, cop + kCarSpeedAbs), f64(app, kPulledOverSlow))
            && s(at(app, kRaceFrame)) <= s(at(app, cop + kCarStateUntil)))
            break;
        u32 tickets = at(app, at(app, cop + kCarIndex) * 0x14 + kTickets) + 1;
        if (s(tickets) >= s(kMostTickets))
            tickets = kMostTickets;
        put(app, at(app, cop + kCarIndex) * 0x14 + kTickets, tickets);
        if (at(app, at(app, cop + kCarRecord) + kRecordHeld) != 0)
        {
            put(app, cop + kCarCopState, kCopHalted);
            noteFrame();
            return;
        }
        startResetOf(app, cop);
        noteFrame();
        return;
    }
    case kCopHalted:  // 0x409fa2
        put(app, cop + kCarTarget, 0);
        aiplan::brakeToStopDone(app, cop);
        out();
        if (!outOfRace)
            put(app, cop + kCarCopState, kCopChasing);
        if (at(app, at(app, cop + kCarRecord) + kRecordHeld) == 0)
            startResetOf(app, cop);
        break;
    case kCopWaiting:  // 0x409fdb
        break;
    }
    noteFrame();
}

namespace
{

// The racers [0x5efc88..] and their count, the speech's folder, the file's name's parts ("IPspch" and
// ".viv"), "Pace", the first bank, the banks' most.
constexpr u32 kRacers = 0x5efc88, kRacerCount = 0x5efd9c, kSpeechFolder = 0x7a28b4, kBankName = 0x5364c8,
                kBankSuffix = 0x5364d0, kPaceName = 0x53652c;
// The language letters' table: by language the address of its letters in the data (nfs3.exe 0x409ff0).
constexpr u32 kLanguageLetters[7] = {0x5364b4, 0x5364b8, 0x5364bc, 0x5364c0, 0x5364c4, 0x5364b4, 0x5364b4};
constexpr u32 kFirstBank = 0xf, kTooManyBanks = 0x17, kTooManyText = 0x536534;
// Each car's speech bank, by its index.
constexpr u32 kSpeechBanks = 0x56ee28;
// The colour handed on for a custom one (whose trace, ea::traceOff, is compiled out: the words the
// code pushes for it nothing reads).
constexpr u32 kCustomColour = 0x63;
// A racer's entry in the race's settings (0x6c bytes).
constexpr u32 kEntrySize = 0x6c;
// The models with speech, 0 to 49.
constexpr i32 kLastSpeakingModel = 0x31;

}  // namespace

/* In a Hot Pursuit race (type 3), each racer's speech bank "<folder>\<car's folder>\IPspch<language
 * letter>.viv" (the letters of the table at 0x409ff0 by the speech's language) loaded as bank 15 on (0x413750) for
 * the cars of models 0 to 49 that are not police cars, its colour's nearest (0x431280, from the racer's
 * colours) handed on -- 99 where the car's colour is the model's custom one (the split screen's players,
 * or the player's: traces) or, for the others, the model's name has "Pace" in it; each racer's bank noted
 * [0x56ee28]; "too many racer banks" printed at the 23rd.  The car's name is copied first into the frame
 * as the code does it, where nothing reads it: not copied. */
void loadRacerBanksOf(App* app)
{
    if (gameSettings(app).raceType != 3)
        return;
    u32 bank = kFirstBank;
    for (u32 i = 0;; ++i)
    {
        if (s(i) >= s(at(app, kRacerCount)))
            return;
        const u32 racer = at(app, i * 4 + kRacers);
        const u32 index = at(app, racer + kCarIndex);
        const u32 model = placeAt<u32>(app, at(app, racer + kCarChoice) + kChoiceModel);
        load::nameOf(app, model);
        const auto& colour = gameSettings(app).entryAt(i * kEntrySize).colour;
        const u32 nearestColour =
            collide::nearestValue(app, colour[0], colour[1], colour[2]);
        u32 handed = nearestColour;
        if (s(model) < 0 || s(model) > kLastSpeakingModel)
            continue;
        const u32 police = load::policeFlag(app, model);
        if (police != 0)
            continue;
        std::string path = arena::text(app, kSpeechFolder);
        const auto backslashed = [&] {
            if (path.empty() || path.back() != '\\')
                path += '\\';
        };
        backslashed();
        const u32 folder = load::folderOf(app, model);
        path += arena::text(app, folder);
        backslashed();
        path += arena::text(app, kBankName);
        path += arena::text(app, kLanguageLetters[frontend::appfiles::speechLanguage()]);
        path += arena::text(app, kBankSuffix);
        const u32 playMode = gameSettings(app).playMode;
        if ((index == 0 || index == 1) && playMode == 1)
        {
            const u32 own = customColourNumber(app, model);
            const u32 custom = chosenColour(app, model, index);
            if (own == custom)
            {
                ea::traceOff(app);
                handed = kCustomColour;
            }
        }
        else if (gameSettings(app).localPlayer == index)
        {
            const u32 own = customColourNumber(app, model);
            const u32 custom = chosenColour(app, model, 0);
            if (own == custom)
            {
                ea::traceOff(app);
                handed = kCustomColour;
            }
        }
        else
        {
            const u32 name = load::nameOf(app, model);
            const u32 pace = crt::strstr(app, name, kPaceName);
            if (pace != 0)
                handed = kCustomColour;
        }
        port::voiceBankLoaded(app, path.c_str(), i32(handed), i32(bank));
        put(app, i * 4 + kSpeechBanks, bank);
        bank += 1;
        if (bank == kTooManyBanks)
        {
            ea::monoPrinted(app, kTooManyText, arena::Words{});
        }
    }
}

/* The radio's frames counted: since anyone spoke [0x5524c8], and each of the 8 voices' [0x56ee68] and
 * [0x5524cc]. */
void tickRadioFrames(App* app)
{
    put(app, kRadioQuiet, at(app, kRadioQuiet) + 1);
    for (u32 voice = 0; voice < u32(kVoices); ++voice)
    {
        const u32 quiet = at(app, voice * 4 + kVoiceQuiet) + 1;
        const u32 spoke = at(app, voice * 4 + kVoiceSpoke) + 1;
        put(app, voice * 4 + kVoiceQuiet, quiet);
        put(app, voice * 4 + kVoiceSpoke, spoke);
    }
}

namespace
{

/* The game's random number (0x4e0d88). */
u32 randomNumber(App* app)
{
    return port::nextRandom(app);
}

/* The speech's line at `line` said (0x4c85a0). */
void sayLine(App* app, const port::SpeechLine& line)
{
    port::lineSaid(app, line);
}

/* The game's random number's remainder by `by`. */
u32 randomModulo(App* app, u32 by)
{
    return randomNumber(app) % by;
}

// A line of speech as 0x4c85a0 reads it: the phrase (effect), its volume, its pan (the line's pitch),
// its side (the line's pan), the voice's handle (bank), what was handed on (player), the mark (kind),
// (a word never written,) the car (the ninth word).
void fillLine(port::SpeechLine& line, u32 phrase, u32 volume, u32 pan, u32 side, u32 voice, u32 handed, u32 mark, u32 car)
{
    line.effect = s32(phrase);
    line.volume = s32(volume);
    line.pitch = s32(pan);
    line.pan = side;
    line.bank = s32(voice);
    line.player = s32(handed);
    line.kind = s32(mark);
    line.unwritten = s32(car);
}
// The voices' handles (12 bytes each from 0x571124 by the voice), the dispatcher's, the noise's.
constexpr u32 kVoiceHandles = 0x571124, kDispatcherVoice = 0x5711cc, kNoiseVoice = 0x571160;
// The sides: a voice's, the dispatcher's; the volumes: a car's voice, the dispatcher's.
constexpr u32 kSideVoice = 0x3fff, kSideDispatcher = 0xc000, kVolumeVoice = 0x7f, kVolumeDispatcher = 0x6e;
constexpr u32 kPanMiddle = 0x40;
// The dispatcher's own phrase, and the marks: the dispatcher's own, a voice's own, any other.
constexpr u32 kDispatcherPhrase = 0x21, kMarkDispatcher = 7, kMarkVoice = 6, kMarkOther = 5;

/* A car's voice of the 8 by +0x714 mod 8 (signed, the switch at 0x40a3f0): its handle's voice (0xb to
 * 0xd) and its pan; none past it (negative). */
struct VoiceOfEight
{
    bool found;
    u32 voice;
    u32 pan;
};

VoiceOfEight voiceOfCar(App* app, u32 car)
{
    switch (s(at(app, car + kCarVoice)) % 8)
    {
    case 0:
    case 6: return {true, 0xb, 0x40};
    case 1: return {true, 0xd, 0x40};
    case 2: return {true, 0xc, 0x40};
    case 3: return {true, 0xb, 0x50};
    case 4: return {true, 0xd, 0x50};
    case 5: return {true, 0xc, 0x50};
    case 7: return {true, 0xc, 0x40};
    default: return {false, 0, 0};
    }
}

}  // namespace

/* A burst of the radio's noise (phrase 0x20 + a random 0 to 8) for the car, nothing handed on, on the
 * right or the left by `side`, at volume 127 (0x4c85a0) -- but in a replay. */
void radioNoiseOf(App* app, u32 side, u32 car)
{
    if (gameSettings(app).replayMode != 0)
        return;
    port::SpeechLine line{};
    const u32 burst = randomModulo(app, 9);
    fillLine(line, burst + 0x20, kVolumeVoice, kPanMiddle, side != 0 ? kSideVoice : kSideDispatcher,
             at(app, kNoiseVoice), 0, kMarkOther, car);
    sayLine(app, line);
}

/* The phrase said by the car (0x4c85a0), nothing handed on -- by the dispatcher (volume 110,
 * centred, its own voice [0x5711cc]) or by the car's voice of the 8 (voiceOfCar: its handle [0x571124
 * + 12 voice] and its pan), the mark 7, 6 or 5 by the phrase (0x21 the dispatcher's own); nothing in a
 * replay.  A voice past the 8 (negative) leaves in the line what the caller left in esi and edi
 * (`keptSide`, `keptVoice`) and the pan 0, as the code does. */
void sayPhraseOf(App* app, bool byVoice, u32 phrase, u32 car,
                 u32 keptSide, u32 keptVoice)
{
    if (gameSettings(app).replayMode != 0)
        return;
    u32 pan = 0;
    u32 side = kSideDispatcher, voice = keptVoice;
    if (byVoice)
    {
        const VoiceOfEight of = voiceOfCar(app, car);
        side = keptSide;
        if (of.found)
        {
            voice = of.voice;
            side = kSideVoice;
            pan = of.pan;
        }
    }
    port::SpeechLine line{};
    fillLine(line, phrase, byVoice ? kVolumeVoice : kVolumeDispatcher, byVoice ? pan : kPanMiddle, side,
             byVoice ? at(app, voice * 12 + kVoiceHandles) : at(app, kDispatcherVoice), 0,
             phrase == kDispatcherPhrase ? (byVoice ? kMarkVoice : kMarkDispatcher) : kMarkOther, car);
    sayLine(app, line);
}

/* The phrase of the car's own description said (0x4c85a0) with the speech bank's voice [0x571124 + 12
 * bank], nothing handed on -- by the dispatcher (volume 110, centred) or by the car's voice of the 8
 * (the switch at 0x40a55c: the phrase moved on by 0, 0x10 or 0x20 by the voice, its pan), the mark as
 * sayPhraseOf's; nothing in a replay.  A voice past the 8 leaves in the line what the caller left in esi
 * and edi (`keptPhrase`, `keptSide`) and the pan 0. */
void sayCarPhraseOf(App* app, bool byVoice, u32 phrase, u32 car,
                  u32 bank, u32 keptPhrase, u32 keptSide)
{
    if (gameSettings(app).replayMode != 0)
        return;
    u32 pan = 0;
    u32 said = phrase, side = kSideDispatcher;
    if (byVoice)
    {
        const VoiceOfEight of = voiceOfCar(app, car);
        said = keptPhrase;
        side = keptSide;
        if (of.found)
        {
            side = kSideVoice;
            said = phrase + (of.voice - 0xb) * 0x10;
            pan = of.pan;
        }
    }
    port::SpeechLine line{};
    fillLine(line, said, byVoice ? kVolumeVoice : kVolumeDispatcher, byVoice ? pan : kPanMiddle, side,
             at(app, bank * 12 + kVoiceHandles), 0,
             phrase == kDispatcherPhrase ? (byVoice ? kMarkVoice : kMarkDispatcher) : kMarkOther, car);
    sayLine(app, line);
}

// The radio's phrases' names: 8 bytes each, 7 letters at most.
constexpr u32 kPhraseNames = 0x56ec90, kPhraseNameLength = 7;

/* The name of the radio's phrase from the text (strncpy, 7 at most). */
void namePhraseAs(App* app, u32 phrase, u32 text)
{
    crt::strncpy(app, phrase * 8 + kPhraseNames, text, kPhraseNameLength);
}

/* The radio's phrases named at the race's start (ALLU, u24, u31, GO24, 10-4, inPrst, join, resume,
 * abort, stopped, help, sight, ambul, ticket, arrest, block, patrol, the cars Corv, Lamb, Jaguar, Merced
 * in their colours, speeder, 100+, 150+, 200+, donuts, school, town), then the racers' speech banks
 * loaded (loadRacerBanks). */
void namePhrasesOf(App* app)
{
    static const u32 kPhrases[][2] = {
        {0x536560, 0},    {0x536568, 1},    {0x53656c, 2},    {0x536570, 3},    {0x536578, 4},
        {0x536580, 5},    {0x536580, 6},    {0x536588, 7},    {0x536590, 8},    {0x536598, 9},
        {0x5365a0, 0xb},  {0x5365a8, 0xc},  {0x5365b0, 0xe},  {0x5365b8, 0xf},  {0x5365c0, 0x11},
        {0x5365c8, 0x12}, {0x5365d0, 0x13}, {0x5365d8, 0x15}, {0x5365e0, 0x16}, {0x5365e8, 0x17},
        {0x5365f0, 0x24}, {0x5365f8, 0x25}, {0x536600, 0x26}, {0x536608, 0x27}, {0x536610, 0x28},
        {0x536618, 0x29}, {0x536620, 0x2a}, {0x536628, 0x2b}, {0x536630, 0x2c}, {0x536638, 0x2d},
        {0x536640, 0x2e}, {0x536648, 0x2f}, {0x536650, 0x30}, {0x536658, 0x31}, {0x536660, 0x32},
    };
    for (const auto& phrase : kPhrases)
    {
        namePhraseAs(app, phrase[1], phrase[0]);
    }
    loadRacerBanksOf(app);
}

// The radio's load past which no message of any weight is said.
constexpr i32 kRadioFull = 0xc;

/* Whether the radio is free for a message of the weight (with the radio's load [0x7dd378], under 12):
 * 2 where the car is the radio's [0x5524f0], 1 else, 0 where it is not. */
u32 radioFreeFor(App* app, u32 weight, u32 car)
{
    if (s(weight + at(app, kRadioLoad)) >= kRadioFull)
        return 0;
    return car == at(app, kRadioCar) ? 2 : 1;
}

/* 0x40b7f0's: a message of nothing for the cop: nothing at all. */
void radioNothingFor(App*, u32)
{
}

/* The voice's frames since it spoke [0x56ee68] back to 0. */
void quietVoiceOf(App* app, u32 voice)
{
    put(app, voice * 4 + kVoiceQuiet, 0);
}

// The voice that spoke last.
constexpr u32 kLastVoice = 0x5524ec;
// A voice's phrases: its call, its unit's call, its own reply; the dispatcher's two replies.
constexpr u32 kCallSign = 0x10, kUnitCall = 0x14, kOwnReply = 0x24, kReplyAsked = 0x20, kReplyNotAsked = 0x22;

/* The car's voice's reply where it did not speak last [0x5524ec]: `asked`, now and then its unit's call
 * and then phrase 0x20; not asked, its own reply (+0x24) now and then, else now and then its unit's call
 * and then phrase 0x22 -- each by the dispatcher (sayPhraseOf). */
void sayVoicePhraseOf(App* app, u32 car, bool asked)
{
    if (at(app, kLastVoice) == at(app, car + kCarVoice))
        return;
    // The dispatcher says it, 0 handed on (no voice of the 8: nothing kept in the line).
    const auto say = [&](u32 spoken) {
        sayPhraseOf(app, false, spoken, car, 0, 0);
    };
    // Half the time and a little less: the random number's remainder by 100 past 50.
    const auto now = [&] { return randomModulo(app, 0x64) > 0x32; };
    u32 phrase = kReplyAsked;
    if (asked)
    {
        if (now())
            say(at(app, car + kCarVoice) + kUnitCall);
    }
    else
    {
        if (now())
        {
            say(at(app, car + kCarVoice) + kOwnReply);
            return;
        }
        if (now())
            say(at(app, car + kCarVoice) + kUnitCall);
        phrase = kReplyNotAsked;
    }
    say(phrase);
}

// The frames a voice keeps quiet before it gives its call again.
constexpr i32 kCallSignQuiet = 0x78;

/* The car's call sign (its voice + 0x10) said by its voice, where another spoke last or its voice has
 * been quiet 120 frames [0x5524cc], whose count starts again (a voice past the 8 takes the caller's kept
 * handle, as the code does). */
void sayCallSignOf(App* app, u32 car)
{
    const u32 voice = at(app, car + kCarVoice);
    if (at(app, kLastVoice) == voice && s(at(app, voice * 4 + kVoiceSpoke)) < kCallSignQuiet)
        return;
    put(app, at(app, car + kCarVoice) * 4 + kVoiceSpoke, 0);
    sayPhraseOf(app, true, at(app, car + kCarVoice) + kCallSign, car, 0, kKeptHandle);
}

/* The phrase said by the dispatcher, of no car (no voice of the 8: nothing kept in the line). */
void sayPhraseOnlyOf(App* app, u32 phrase)
{
    sayPhraseOf(app, false, phrase, 0, 0, 0);
}

/* The car's unit (its voice + 0x14) said by the dispatcher (nothing kept in the line). */
void sayUnitOf(App* app, u32 car)
{
    sayPhraseOf(app, false, at(app, car + kCarVoice) + kUnitCall, car, 0, 0);
}

// A "help" pending.
constexpr u32 kHelpPending = 0x5524f4;

/* The message of the kind (8 to 35, the switch at 0x40aab0) said about the car, by its voice (`whom` 1)
 * or the dispatcher (0): for 8 to 11 the chased car's description in its bank [0x56ee28] (sayCarPhraseOf,
 * phrases 0, 0x10, 0x11, 0x12; 11 by a voice with a "help" first, 0x24 on at random, unless one is
 * pending [0x5524f4]); else phrases of the kind, some picked at random of two to four (0x4e0d88): 12 and
 * 13 0x20.., 15 0x28.., 16 0x30.., 19 0x2c.. (of three), 20 0x2c.., 24 0xc.., 25 0x1e.., 26 0x1d, 27
 * 0x34../0x37.., 28 0x3a../0x33.., 29 0x31 and 30 0x32 (a "help" pending after), 31 to 33 0x37 or 0x39 to
 * 0x3b, 34 0x3c or 0x35.., 35 0x1a..; nothing for the rest. */
void sayDescriptionOf(App* app, u32 whom, u32 car, u32 kind)
{
    const bool byVoice = whom != 0;
    // A phrase said, nothing handed on (`side` -- whom but for kind 30 -- and the car kept, as the code
    // leaves them for a voice past the 8).
    const auto say = [&](u32 phrase, u32 side) {
        sayPhraseOf(app, byVoice, phrase, car, side, car);
    };
    // One of two or four phrases on from `phrase`, at random.
    const auto pick = [&](u32 mask, u32 phrase) {
        const u32 r = randomNumber(app);
        say((r & mask) + phrase, whom);
    };
    // A phrase of the chased car's own description, with its bank (pushed, ret 4).
    const auto sayCar = [&](u32 phrase) {
        const u32 bank = at(app, at(app, at(app, car + kCarChased) + kCarIndex) * 4 + kSpeechBanks);
        sayCarPhraseOf(app, byVoice, phrase, car, bank, whom, car);
    };
    if (kind - 8 > 0x1b)
        return;
    switch (kind)
    {
    case 8: sayCar(byVoice ? 0x10 : 0); break;
    case 9: sayCar(byVoice ? 0x11 : 0); break;
    case 10: sayCar(0x12); break;
    case 11:
        if (byVoice && at(app, kHelpPending) == 0)
            pick(3, 0x24);
        sayCar(byVoice ? 0x11 : 0);
        put(app, kHelpPending, 0);
        break;
    case 12:
    case 13: pick(3, 0x20); break;
    case 15: pick(3, 0x28); break;
    case 16: pick(3, 0x30); break;
    case 19: say(randomModulo(app, 3) + 0x2c, whom); break;
    case 20: pick(3, 0x2c); break;
    case 24: pick(1, 0xc); break;
    case 25: pick(1, 0x1e); break;
    case 26: say(0x1d, whom); break;
    case 27: pick(1, byVoice ? 0x37 : 0x34); break;
    case 28: pick(1, byVoice ? 0x33 : 0x3a); break;
    case 29:
    case 30:
        if (kind == 29)
            say(0x31, whom);
        else
            say(0x32, 1);
        put(app, kHelpPending, 1);
        break;
    case 31: say(byVoice ? 0x39 : 0x37, whom); break;
    case 32: say(byVoice ? 0x3a : 0x37, whom); break;
    case 33: say(byVoice ? 0x3b : 0x37, whom); break;
    case 34:
        if (byVoice)
            pick(1, 0x35);
        else
            say(0x3c, whom);
        break;
    case 35: pick(1, 0x1a); break;
    default: break;  // 14, 17, 18, 21 to 23
    }
}

// Each voice's last place said and its prefix ("100+"-like).
constexpr u32 kVoicePlace = 0x5524f8, kVoicePrefix = 0x552520;
// A place's record (0x4c8550, 0x4c8470 write it): its phrase, its distance, its kind (byte offsets of its three words).
constexpr u32 kPlacePhrase = 0, kPlaceDistance = 4, kPlaceKind = 8;
// A place's phrase said for the dispatcher (moved on by 0x20), the prefixes past 100 and 50.
constexpr u32 kPlaceAgain = 0x20, kPrefixFar = 0x7f, kPrefixNear = 0x7e;
constexpr u32 kNoPlace = 0xffffffff;

/* __CHP: the value to an integer, towards 0, as a whole value. */
Float chop(App*, Float value)
{
    return fp::chop(value);
}

/* Where the car is said to be, by its voice (`whom` 1) or the dispatcher (0): the dispatcher repeats the
 * voice's last place (with its prefix 0x20 on, the prefix's phrase first); else the place the car is
 * heading for, its node on by its speed / 6 times [0x7dd378] twice, mod the track's nodes: the nearest
 * named place there (0x4c8550, into the record: its phrase, distance, kind) -- 0 or 0x20 on at
 * random for kind 2 -- or else the next (0x4c8470), with the prefixes 0x7f and 0x7e for a road of kind 1
 * past 100 and 50; each voice's last place and prefix noted [0x5524f8], [0x552520] -- but where the same
 * voice spoke last of the same place. */
void sayLocationOf(App* app, u32 whom, u32 car)
{
    u32 record[3] = {};  // the place found: its phrase, distance and kind
    const auto voice = [&] { return at(app, car + kCarVoice); };
    // The phrase said by `whom`, nothing handed on (the car and `whom` kept, as the code has them).
    const auto say = [&](u32 phrase) {
        sayPhraseOf(app, whom != 0, phrase, car, car, whom);
    };
    if (whom == 0)
    {
        const u32 slot = at(app, car + kCarVoice) * 4;
        if (at(app, slot + kVoicePlace) != kNoPlace)
        {
            if (at(app, kLastVoice) == voice())
                return;
            const u32 prefix = at(app, slot + kVoicePrefix);
            u32 phrase = at(app, slot + kVoicePlace);
            if (prefix != 0)
            {
                say(prefix);
                phrase = at(app, voice() * 4 + kVoicePlace) + kPlaceAgain;
            }
            say(phrase);
            put(app, voice() * 4 + kVoicePlace, kNoPlace);
            return;
        }
    }
    const Float chopped = chop(app, f32(app, car + kCarSpeed));
    const i32 speed = fp::toInteger<i32>(chopped);
    const u32 size = speed > 0 ? u32(speed) : 0u - u32(speed);
    const u32 ahead = u32(std::int64_t(s(size)) / 6) * at(app, kRadioLoad);
    const u32 onto = u32(std::int64_t(s(at(app, car + kCarNode) + ahead + ahead)) % s(at(app, kNodeCount)));
    const u32 nearest = frontend::racetick::placeAtNode(app, onto, record);
    // Whether the same voice spoke last of the same place.
    const auto again = [&] {
        return at(app, kLastVoice) == voice() && record[kPlacePhrase / 4] == at(app, voice() * 4 + kVoicePlace);
    };
    if (nearest != kNoPlace)
    {
        u32 said = record[kPlacePhrase / 4];
        if (record[kPlaceKind / 4] == 2)
        {
            const u32 r = randomNumber(app);
            said = record[kPlacePhrase / 4] + ((r & 1) << 5);
        }
        if (again())
            return;
        say(said);
        put(app, voice() * 4 + kVoicePlace, said);
        put(app, voice() * 4 + kVoicePrefix, 0);
        return;
    }
    const u32 next = frontend::racetick::placeNearNode(app, onto, record);
    if (next == 0)
        return;
    if (again())
        return;
    for (const u32 prefix : {kPrefixFar, kPrefixNear})
    {
        if (!(s(record[kPlaceDistance / 4]) > (prefix == kPrefixFar ? 0x64 : 0x32) && record[kPlaceKind / 4] == 1))
            continue;
        say(prefix);
        say(record[kPlacePhrase / 4] + kPlaceAgain);
        put(app, voice() * 4 + kVoicePlace, record[kPlacePhrase / 4]);
        put(app, voice() * 4 + kVoicePrefix, prefix);
        return;
    }
    const u32 kind = record[kPlaceKind / 4];
    if (kind == 0)
    {
        say(record[kPlacePhrase / 4] + kPlaceAgain);
        put(app, voice() * 4 + kVoicePlace, record[kPlacePhrase / 4] + kPlaceAgain);
    }
    else if (kind == 2)
    {
        const u32 r = randomNumber(app);
        const u32 said = record[kPlacePhrase / 4] + ((r & 1) << 5);
        say(said);
        put(app, voice() * 4 + kVoicePlace, said);
    }
    else
    {
        say(record[kPlacePhrase / 4]);
        put(app, voice() * 4 + kVoicePlace, record[kPlacePhrase / 4]);
    }
    put(app, voice() * 4 + kVoicePrefix, 0);
}

// The speeds past which the speed is said (doubles), the phrases "200+", "150+", "100+" and the last.
constexpr u32 kSpeedSaid[] = {0x53666c, 0x536674, 0x53667c, 0x536684};
constexpr u32 kSpeedPhrases[] = {0x3f, 0x3e, 0x3d, 0x3c};

/* The speed of the car `about` said for the car, by its voice where `whom` (sayPhraseOf, a voice past
 * the 8 with the caller's kept handle, as the code does): the phrase
 * 0x3f, 0x3e, 0x3d or 0x3c past [0x53666c], [0x536674], [0x53667c], [0x536684]; none slower. */
void saySpeedOf(App* app, u32 whom, u32 about, u32 car)
{
    const Float speed = f32(app, about + kCarSpeedAbs);
    for (int k = 0; k < 4; ++k)
    {
        if (!isAbove(speed, f64(app, kSpeedSaid[k])))
            continue;
        sayPhraseOf(app, whom != 0, kSpeedPhrases[k], car, whom, kKeptHandle);
        return;
    }
}

namespace
{

// The radio's messages' steps, each as the code makes it.

void describe(App* app, u32 whom, u32 car, u32 kind)
{
    sayDescriptionOf(app, whom, car, kind);
}

void locate(App* app, u32 whom, u32 car)
{
    sayLocationOf(app, whom, car);
}

void callSign(App* app, u32 car)
{
    sayCallSignOf(app, car);
}

void reply(App* app, u32 car, bool asked)
{
    sayVoicePhraseOf(app, car, asked);
}

void dispatcher(App* app, u32 phrase)
{
    sayPhraseOnlyOf(app, phrase);
}

void unit(App* app, u32 car)
{
    sayUnitOf(app, car);
}

void noiseFor(App* app, u32 car, u32 side)
{
    radioNoiseOf(app, side, car);
}

void speedOf(App* app, u32 car)
{
    saySpeedOf(app, 1, at(app, car + kCarChased), car);
}

/* The end of a message: the car's voice the one that spoke last. */
void spokeLast(App* app, u32 car)
{
    put(app, kLastVoice, at(app, car + kCarVoice));
}

/* The chased car is a cop's. */
bool chasesCop(App* app, u32 car)
{
    return (byte(app, at(app, car + kCarChased) + kCarFlags) & kFlagCop) != 0;
}

// The frames since anyone spoke past which the dispatcher answers.
constexpr i32 kRadioLongQuiet = 0x3e8;

}  // namespace

/* A cop's sighting of the car it chases: the radio free (weight 0), the voice's quiet count cleared,
 * its call sign, the chased car's description (kind 8), where it heads, its speed now and then, the
 * noise; then the dispatcher's answer (phrase 0x10, the unit, the description, the place now and then),
 * the noise, the voice noted and the frames since anyone spoke cleared. */
void radioSpottedOf(App* app, u32 car)
{
    const u32 place = randomModulo(app, 0x64);
    const u32 speed = randomModulo(app, 0x64);
    if (radioFreeFor(app, 0, 0) == 0)
        return;
    quietVoiceOf(app, at(app, car + kCarVoice));
    callSign(app, car);
    describe(app, 1, car, 8);
    locate(app, 1, car);
    if (s(speed) > 0x32)
        speedOf(app, car);
    noiseFor(app, car, 1);
    dispatcher(app, 0x10);
    unit(app, car);
    describe(app, 0, car, 8);
    if (s(place) > 0x32)
        locate(app, 0, car);
    noiseFor(app, car, 0);
    spokeLast(app, car);
    put(app, kRadioQuiet, 0);
}

/* A cop's report that it is in pursuit of its chased car (a cop's; the radio free at weight 4): of the
 * car the radio is on (radioFreeFor 2: kind 10, short) or with its description (kind 9 or 10), place and,
 * the radio quiet for 1000 frames and free, the dispatcher's answer (phrase 0x11, the unit, kind 9, the
 * place now and then), else the voice's own reply. */
void radioPursuitOf(App* app, u32 car)
{
    const u32 free = radioFreeFor(app, 4, 1);
    if (free == 0)
        return;
    if (!chasesCop(app, car))
        return;
    quietVoiceOf(app, at(app, car + kCarVoice));
    bool answered = false;
    if (free == 2)
    {
        callSign(app, car);
        describe(app, 1, car, 0xa);
        noiseFor(app, car, 1);
    }
    else
    {
        callSign(app, car);
        const u32 pick = randomModulo(app, 0x64);
        describe(app, 1, car, pick > 0x32 ? 9 : 0xa);
        locate(app, 1, car);
        noiseFor(app, car, 1);
        if (s(at(app, kRadioQuiet)) > kRadioLongQuiet && radioFreeFor(app, 3, 1) != 0)
        {
            dispatcher(app, 0x11);
            unit(app, car);
            describe(app, 0, car, 9);
            const u32 where = randomModulo(app, 0x64);
            if (where > 0x32)
                locate(app, 0, car);
            put(app, kRadioQuiet, 0);
            answered = true;
        }
    }
    if (!answered)
        reply(app, car, true);
    noiseFor(app, car, 0);
    spokeLast(app, car);
}

// The frames a voice keeps quiet before it says it lost the car.
constexpr i32 kLostQuiet = 0x1f4;

/* A cop's report that it lost the car (a cop's chased car, the radio free at weight 3): no voice last;
 * a voice quiet under 500 frames says nothing; else, but for the car the radio is on, its call sign,
 * its reply and the description of kind 0xc, the noise, its reply asked, the noise. */
void radioLostOf(App* app, u32 car)
{
    const u32 free = radioFreeFor(app, 3, 3);
    if (free == 0)
        return;
    if (!chasesCop(app, car))
        return;
    put(app, kLastVoice, 0xffffffff);
    const u32 voice = at(app, car + kCarVoice);
    if (s(at(app, voice * 4 + kVoiceQuiet)) < kLostQuiet)
        return;
    if (free == 2)
        return;
    callSign(app, car);
    reply(app, car, false);
    describe(app, 1, car, 0xc);
    noiseFor(app, car, 1);
    reply(app, car, true);
    noiseFor(app, car, 0);
}

/* A cop's call for backup on its chased car (a cop's; the radio free at weight 3): its call sign, its
 * reply and the description of kind 0xb, the place or the speed, the noise; now and then, or the radio
 * quiet 1000 frames, the dispatcher's answer (phrase 0x11, the unit, the description, the place) where
 * the radio is free, else the voice's reply; the noise. */
void radioBackupOf(App* app, u32 car)
{
    const u32 place = randomModulo(app, 0x64);
    if (radioFreeFor(app, 3, 2) == 0)
        return;
    if (!chasesCop(app, car))
        return;
    quietVoiceOf(app, at(app, car + kCarVoice));
    callSign(app, car);
    reply(app, car, false);
    describe(app, 1, car, 0xb);
    if (s(place) > 0x32)
        locate(app, 1, car);
    else
        speedOf(app, car);
    noiseFor(app, car, 1);
    const u32 answer = randomModulo(app, 0x64);
    bool answered = false;
    if ((answer > 0x32 || s(at(app, kRadioQuiet)) > kRadioLongQuiet) && radioFreeFor(app, 3, 4) != 0)
    {
        dispatcher(app, 0x11);
        unit(app, car);
        describe(app, 0, car, 0xb);
        if (s(place) > 0x32)
            locate(app, 0, car);
        put(app, kRadioQuiet, 0);
        answered = true;
    }
    if (!answered)
        reply(app, car, true);
    noiseFor(app, car, 0);
    spokeLast(app, car);
}

/* A cop on patrol, the car it chases not a cop's (the radio free at weight 4): no voice last, its call
 * sign, its reply, the description of kind 0x13 (0x14 for a human's car on a pad), the noise, its reply
 * asked, the noise. */
void radioPatrolOf(App* app, u32 car)
{
    if (radioFreeFor(app, 4, 4) == 0)
        return;
    if (chasesCop(app, car))
        return;
    put(app, kLastVoice, 0xffffffff);
    callSign(app, car);
    reply(app, car, false);
    const u32 chased = at(app, car + kCarChased);
    const u32 kind = (byte(app, chased + kCarFlags) & kFlagHuman) != 0 && at(app, chased + kCarControl) == 4 ? 0x14 : 0x13;
    describe(app, 1, car, kind);
    noiseFor(app, car, 1);
    reply(app, car, true);
    noiseFor(app, car, 0);
}

/* A roadblock (the radio free at weight 4): no voice last, the call sign, the description of kind 0xf,
 * the place, the noise; the dispatcher's answer (phrase 0x12, the unit, kind 0x10, the place) where the
 * radio is still free, else the voice's reply; the noise. */
void radioRoadblockOf(App* app, u32 car)
{
    if (radioFreeFor(app, 4, 4) == 0)
        return;
    put(app, kLastVoice, 0xffffffff);
    callSign(app, car);
    describe(app, 1, car, 0xf);
    locate(app, 1, car);
    noiseFor(app, car, 1);
    if (radioFreeFor(app, 4, 4) != 0)
    {
        dispatcher(app, 0x12);
        unit(app, car);
        describe(app, 0, car, 0x10);
        locate(app, 0, car);
        put(app, kRadioQuiet, 0);
    }
    else
        reply(app, car, true);
    noiseFor(app, car, 0);
    spokeLast(app, car);
}

/* A message of the kind 0x1c (a ticket) or 0x1b (an arrest): the radio free at weight 3, the call
 * sign, the voice's reply and the description of the kind, the noise; the dispatcher's unit and
 * description where the radio is free at weight 2, else the voice's reply; the noise. */
void radioOfKindOf(App* app, u32 car, u32 kind)
{
    if (radioFreeFor(app, 3, 4) == 0)
        return;
    callSign(app, car);
    reply(app, car, false);
    describe(app, 1, car, kind);
    noiseFor(app, car, 1);
    if (radioFreeFor(app, 2, 4) != 0)
    {
        unit(app, car);
        describe(app, 0, car, kind);
        put(app, kRadioQuiet, 0);
    }
    else
        reply(app, car, true);
    noiseFor(app, car, 0);
    spokeLast(app, car);
}

// The messages' kinds: a ticket, an arrest.
constexpr u32 kTicketKind = 0x1c, kArrestKind = 0x1b;

/* 0x40b860's: radioOfKindOf the cop, a ticket. */
void radioTicketOf(App* app, u32 car)
{
    radioOfKindOf(app, car, kTicketKind);
}

/* 0x40b910's: radioOfKindOf the cop, an arrest. */
void radioArrestOf(App* app, u32 car)
{
    radioOfKindOf(app, car, kArrestKind);
}

/* The car stopped, `how` (the kinds 0x20, 0x1f -- said by the voice of the car -- and 0x21): the radio
 * free at weight 4, the call sign, the voice's reply, the description, the place, the noise; the radio
 * quiet 1000 frames and free, the dispatcher's phrase 0x10 and the description again, else the voice's
 * reply; the noise. */
void radioStoppedOf(App* app, u32 car, u32 how)
{
    if (radioFreeFor(app, 4, 4) == 0)
        return;
    const u32 kind = how == 1 ? 0x1f : how == 0 ? 0x20 : 0x21;
    callSign(app, car);
    reply(app, car, false);
    describe(app, 1, car, kind);
    locate(app, 1, car);
    noiseFor(app, car, 1);
    bool answered = false;
    if (s(at(app, kRadioQuiet)) > kRadioLongQuiet && radioFreeFor(app, 3, 1) != 0)
    {
        dispatcher(app, 0x10);
        describe(app, 0, car, kind);
        put(app, kRadioQuiet, 0);
        answered = true;
    }
    if (!answered)
        reply(app, car, true);
    noiseFor(app, car, 0);
    spokeLast(app, car);
}

/* An ambulance called (kind 0x22): the radio free at weight 4, the call sign, the voice's reply, the
 * description, the place, the noise; the radio quiet 1000 frames and free, the dispatcher's phrase
 * 0x10, the description, the place now and then, else the voice's reply; the noise. */
void radioAmbulanceOf(App* app, u32 car)
{
    if (radioFreeFor(app, 4, 4) == 0)
        return;
    callSign(app, car);
    reply(app, car, false);
    describe(app, 1, car, 0x22);
    locate(app, 1, car);
    noiseFor(app, car, 1);
    bool answered = false;
    if (s(at(app, kRadioQuiet)) > kRadioLongQuiet && radioFreeFor(app, 3, 1) != 0)
    {
        dispatcher(app, 0x10);
        describe(app, 0, car, 0x22);
        const u32 where = randomModulo(app, 0x64);
        if (where > 0x32)
            locate(app, 0, car);
        put(app, kRadioQuiet, 0);
        answered = true;
    }
    if (!answered)
        reply(app, car, true);
    noiseFor(app, car, 0);
    spokeLast(app, car);
}

/* Spikes laid (kind 0x19, now and then 0x1a and the place too): the radio free at weight 4, the call
 * sign, the voice's reply, the noise. */
void radioSpikesOf(App* app, u32 car)
{
    if (radioFreeFor(app, 4, 4) == 0)
        return;
    callSign(app, car);
    reply(app, car, false);
    describe(app, 1, car, 0x19);
    const u32 more = randomModulo(app, 0x64);
    if (more > 0x32)
    {
        describe(app, 1, car, 0x1a);
        locate(app, 1, car);
    }
    noiseFor(app, car, 1);
    spokeLast(app, car);
}

/* A cop's short message of the kind (the radio free at weight 3): the call sign, the voice's reply and
 * the description of the kind, the place where `place`, the noise. */
void radioShortOf(App* app, u32 car, u32 kind, bool place)
{
    if (radioFreeFor(app, 3, 4) == 0)
        return;
    callSign(app, car);
    reply(app, car, false);
    describe(app, 1, car, kind);
    if (place)
        locate(app, 1, car);
    noiseFor(app, car, 1);
    spokeLast(app, car);
}

// The short messages' kinds: a call for help (with the place), the pursuit resumed, called off.
constexpr u32 kHelpKind = 0x23, kResumeKind = 0x1d, kAbortKind = 0x1e;

/* 0x40bc30's: radioShortOf the cop, a call for help with the place. */
void radioHelpOf(App* app, u32 car)
{
    radioShortOf(app, car, kHelpKind, true);
}

/* 0x40bca0's: radioShortOf the cop, the pursuit resumed. */
void radioResumeOf(App* app, u32 car)
{
    radioShortOf(app, car, kResumeKind, false);
}

/* 0x40bd00's: radioShortOf the cop, the pursuit called off. */
void radioAbortOf(App* app, u32 car)
{
    radioShortOf(app, car, kAbortKind, false);
}

// resetOnTrack's: how far it puts a car at most; the height a car is put back at (a float), its scale
// in a tunnel (a float), the heading's scale (a double); a car's place (+0x98..+0xa0, +0x9c its height),
// its speed's vector (+0xa4..+0xac), and the frames of its settling (+0x174, +0x524).
constexpr i32 kFarthestReset = 0xc8;
constexpr u32 kResetHeight = 0x5efdd0;
constexpr float kTunnelHeight = 0.5f;  // [0x53668c]
constexpr double kHeadingScale = 1.52587890625e-05;  // [0x536694]
constexpr u32 kCarPlace = 0x98, kCarHeight = 0x9c, kCarVelocity = 0xa4, kCarResetting = 0x184,
                kCarSettleFrames = 0x174, kCarSettleFramesToo = 0x524;
// The node's heading's bytes (the top byte of the dword at +0x11, +0x12, +0x13).
constexpr u32 kNodeHeading = 0x11;
// Whether the race is under way.
constexpr u32 kRaceUnderWay = 0x7d3680;

/* The network's car put back on the track by the radar's word in the record (radarFactorOf's: how far
 * behind, cut to -200 .. 200 there): onto the node that far on (0x428d60, wrapped round the track's
 * nodes), raised by [0x5efdd0] (by [0x53668c] more in a tunnel, 0x420bf0), its speed the radar's (+8,
 * ahead of a human's car) or the computer's at the node (0x40e080) along the node's heading bytes (by
 * [0x536694]); settled (0x428970), its frames +0x174 and +0x524, and ticketed (0x4c7fd0) -- in a race
 * under way where the car is not being put back already (+0x184). */
void resetOnTrackOf(App* app, u32 car, u32 record)
{
    if (at(app, kRaceUnderWay) == 0 || at(app, car + kCarResetting) != 0)
        return;
    const auto ahead = [&] { return i32(s16(half(app, record + kRadarAhead))); };
    const auto setAhead = [&](i32 value) { app->getMemory<u16>(record + kRadarAhead) = u16(value); };
    const i32 far = ahead() <= 0 ? -ahead() : ahead();
    if (far >= kFarthestReset)
    {
        setAhead(ahead() > kFarthestReset ? kFarthestReset : ahead());
        setAhead(ahead() > -kFarthestReset ? ahead() : -kFarthestReset);
    }
    const i32 by = ahead();
    const u32 count = at(app, kNodeCount);
    i32 target = s(at(app, car + kCarNode) - u32(by));
    if (-by >= 0)
    {
        if (target >= s(count))
            target -= s(count);
    }
    else if (target < 0)
        target += s(count);
    frontend::raceloading::carPlaceOnRoad(app, car, u32(target));
    float height = f32At(app, kResetHeight);
    // The car's place as the code pushes it (+0x98, +0x9c, +0xa0), and its node.
    float place[3];
    std::memcpy(place, &app->getMemory<float>(car + kCarPlace), sizeof place);
    const u32 tunnel = trackdata::host::placeInTunnel(app, place, at(app, car + kCarNode));
    if (tunnel != 0)
        height = float(fp::mul(Float(height), Float(kTunnelHeight)));
    putFloat(app, car + kCarHeight, float(fp::add(f32(app, car + kCarHeight), Float(height))));
    float speed;
    if (s16(half(app, record + kRadarAhead)) > 0 && s(gameSettings(app).humanCount) > s(at(app, car + kCarIndex)))
        speed = f32At(app, record + kRadarSpeed);
    else
    {
        speed = aiplan::targetSpeed(app, at(app, car + kCarNode));
    }
    // The node's heading byte, signed, times 512.
    const u32 nodes = at(app, kNodes);
    const auto heading = [&](u32 k) {
        const u32 bits = u32(s(at(app, nodes + at(app, car + kCarNode) * kNodeSize + kNodeHeading + k)) >> 0x18) << 9;
        return Float(s(bits));
    };
    const Float scale = Float(kHeadingScale);
    putFloat(app, car + kCarVelocity, float(fp::mul(fp::mul(heading(0), scale), Float(speed))));
    putFloat(app, car + kCarVelocity + 4, float(fp::mul(fp::mul(heading(1), scale), Float(speed))));
    putFloat(app, car + kCarVelocity + 8, float(fp::mul(fp::mul(scale, heading(2)), Float(speed))));
    frontend::raceloading::carReset(app, car);
    put(app, car + kCarSettleFrames, 0x40);
    put(app, car + kCarSettleFramesToo, 0x20);
    frontend::netsession::clearRing(app, at(app, car + kCarIndex));
}

// The chases' scores cleared at a cop's start (20 bytes); its marks cleared then, as a word at +0x620:
// 0x80 of +0x620 and 0x20 of +0x621.
constexpr u32 kStartScores = 0x56ea58, kStartScoresSize = 0x14;
constexpr u16 kRestartMarks = 0xdf7f;

/* The cop started again, while it is active (0x40df10): the chases' scores at 0x56ea58 cleared
 * (memset), its marks of being chased and of the radio cleared, its state 1, then steered, its target
 * speed, the scores, driven. */
void copRestartOf(App* app, u32 cop)
{
    const u32 active = aiplan::stepLoading(app, cop);
    if (active == 0)
        return;
    crt::memset(app, kStartScores, 0, kStartScoresSize);
    app->getMemory<u16>(cop + kCarPursuitFlags) = u16(half(app, cop + kCarPursuitFlags) & kRestartMarks);
    if (at(app, cop + kCarCopState) != kCopChasing)
        put(app, cop + kCarCopState, kCopChasing);
    aiplan::beginPlanning(app, cop);
    targetSpeedOf(app, cop);
    scoreSpeedsOf(app, cop);
    scoreChasesOf(app, cop);
    scoreLaneOf(app, cop);
    aiplan::pickLane(app, cop);
    frontend::simopponents::laneSteer(app, cop);
}

// The traffic's top speed (a double).
constexpr double kTrafficTop = 40.0;  // [0x53669c]

/* The traffic's top speed. */
nfs::ExtendedResult trafficTopSpeed(App* app)
{
    return Float(kTrafficTop);
}

// followChasedCar's: the target's scale going the other way, the level's scale and offset by the chased
// car's speed, the chased car's speed past which it is kept to, the share's scale (doubles).
constexpr double kOppositeScale = 0.4;  // [0x5366a4]
constexpr double kLevelScale = 0.5793742757821553;  // [0x5366ac]
constexpr double kLevelOffset = -0.5;  // [0x5366b4]
constexpr double kKeptPast = 3.0;  // [0x5366bc]
constexpr double kShareScale = 10.0;  // [0x5366c4]

/* The car's target speed [+0x7b0] by the chased car's [0x56ef3c]: the two going opposite ways, times
 * [0x5366a4]; else, past the chased car's speed, kept to it -- the chased car's speed less or more its
 * share (level - [0x56ef48]) * [0x5366c4] / level, the level its speed times [0x5366ac] + [0x5366b4],
 * no less than 4 -- where the level reaches the chase's and the chased car is past [0x5366bc]. */
void followChasedCar(App* app, u32 car)
{
    const u32 chased = at(app, kChasedCar);
    if (chased == 0)
        return;
    const bool carBack = isAbove(0.0, f32(app, car + kCarSpeed));
    const bool chasedBack = isAbove(0.0, f32(app, chased + kCarSpeed));
    if (carBack != chasedBack)
    {
        putFloat(app, car + kCarTarget, float(fp::mul(f32(app, car + kCarTarget), Float(kOppositeScale))));
        return;
    }
    const Float target = f32(app, car + kCarTarget);
    const bool forwards = isBelow(0.0, target);
    const float size = forwards ? float(target) : float(-target);
    const Float gap = fp::sub(Float(size), f32(app, chased + kCarSpeedAbs));
    if (isAboveEqual(0.0, gap))
        return;
    u32 level = u32(fp::toInteger<i32>(
        fp::add(fp::mul(f32(app, chased + kCarSpeed), Float(kLevelScale)), Float(kLevelOffset))));
    if (!(s(level) > 0))
        level = 0 - level;
    if (s(level) < 4)
        level = 4;
    if (s(level) < s(at(app, kChaseLevel)))
        return;
    if (isBelow(f32(app, chased + kCarSpeedAbs), Float(kKeptPast)))
        return;
    const u32 over = level - at(app, kChaseLevel);
    const float share = float(fp::div(fp::mul(Float(s(over)), Float(kShareScale)), Float(s(level))));
    const Float now = f32(app, car + kCarTarget);
    const bool down = isBelow(0.0, now);
    const Float speed = f32(app, chased + kCarSpeed);
    putFloat(app, car + kCarTarget, float(down ? fp::sub(speed, Float(share)) : fp::add(speed, Float(share))));
}

// The speed of the car followed under which a car going backwards follows it backwards (a double).
constexpr double kFollowSlow = 13.4109;  // [0x5366cc]
// How far on the first node is looked for, and how much further each time (times the way).
constexpr i32 kFollowFirst = 0x3d, kFollowStep = 0x14;

/* The node of the car set to the first free one (0x405c80) from the car it follows [+0x6d8] (0x40e160),
 * 61 nodes on and 20 more each time -- backwards where the car followed goes backwards and the car is
 * not against the traffic, or past [0x5366cc] where it is; backwards too where the car followed goes
 * forwards no faster than that, the car with the traffic. */
void followCarOf(App* app, u32 car)
{
    const u32 followed = at(app, car + kCarFollowed);
    i32 way = 1;
    if (followed != 0)
    {
        const bool against = (byte(app, car + kCarPursuitFlagsHigh) & kFlagAgainst) != 0;
        if (at(app, followed + kCarBackwards) != 0)
            way = !against || isAbove(f32(app, followed + kCarSpeedAbs), Float(kFollowSlow)) ? -1 : 1;
        else if (against)
            way = 1;
        else
            way = isBelowEqual(f32(app, followed + kCarSpeedAbs), Float(kFollowSlow)) ? -1 : 1;
    }
    u32 on = u32(way * kFollowFirst);
    u32 ahead;
    for (;;)
    {
        ahead = aiplan::nodeAhead(app, at(app, car + kCarFollowed), on);
        on += u32(way * kFollowStep);
        const u32 taken = aidrive::humanNearSliceOf(app, ahead);
        if (taken == 0)
            break;
    }
    put(app, car + kCarNode, ahead);
}

// The race's frame from which the countdowns run; the cars still in, the cars out.
constexpr i32 kCountdownFrom = 0x780;
constexpr u32 kCarsIn = 0x5efd8c, kCarsOut = 0x56ebc0;

/* Whether the car's countdown [+0x650] runs out this frame (past 1920 frames) with fewer places left
 * (0x40ef10) than the cars still in less those out; a countdown not begun set to 2. */
bool countdownDoneOf(App* app, u32 car)
{
    if (s(at(app, kRaceFrame)) < kCountdownFrom)
        return false;
    const u32 count = at(app, car + kCarCountdown);
    if (s(count) <= 0)
    {
        put(app, car + kCarCountdown, 2);
        return false;
    }
    put(app, car + kCarCountdown, count - 1);
    if (count - 1 != 0)
        return false;
    const u32 still = at(app, kCarsIn) - at(app, kCarsOut);
    const u32 places = aiplan::trackTuningFirst(app);
    return s(still) < s(places);
}

/* The traffic's car's target speed: its node's (0x40ed40) + 1, no more than the traffic's top speed,
 * signed as it goes. */
void trafficTargetOf(App* app, u32 car)
{
    const float speed = aiplan::trafficSpeed(app, at(app, car + kCarNode));
    putFloat(app, car + kCarTarget, float(fp::add(Float(speed), 1.0)));
    const float top = float(trafficTopSpeed(app));
    const Float target = f32(app, car + kCarTarget);
    if (isAbove(target, top))
        putFloat(app, car + kCarTarget, top);
    if (gameSettings(app).backwards != 0)
        flipTarget(app, car);
    if ((byte(app, car + kCarPursuitFlagsHigh) & kFlagAgainst) != 0)
        flipTarget(app, car);
}

// The traffic's random numbers: the state, the last full product, the multiplier.
constexpr u32 kTrafficRandom = 0x554f10, kTrafficRandomFull = 0x554f14, kTrafficRandomStep = 0x554f18;
// The way the traffic drives on this track (1 or -1), the offsets a car is given across its lane (four
// floats), the width's scale and the place's offset across the lane (doubles).
constexpr u32 kTrafficWay = 0x56f230, kTrafficJitter = 0x552548;
constexpr double kLaneScale = 1.52587890625e-05;  // [0x5366d4]
constexpr double kLaneOffset = 0.5;  // [0x5366dc]

/* The traffic's random number stepped: the product of the state and the multiplier, its low half the
 * new state. */
u32 stepTrafficRandom(App* app)
{
    const u32 product = at(app, kTrafficRandom) * at(app, kTrafficRandomStep);
    put(app, kTrafficRandom, product & 0xffff);
    return product;
}

/* The traffic's car's step: its place across the road [+0x7b4] picked by the traffic's random numbers
 * within its lane's width at its node -- on the left or the right by which way it goes, the track's way
 * and [0x56f230] -- plus one of the four offsets of 0x552548 [+0x654]; its target speed (trafficTargetOf),
 * its speed [+0x7c0] and the speed's size [+0x7c4]; then driven (0x40cd80). */
void trafficStepOf(App* app, u32 car)
{
    const u32 index = at(app, car + kCarNode);
    const bool against = (byte(app, car + kCarPursuitFlagsHigh) & kFlagAgainst) != 0;
    const u32 backwards = gameSettings(app).backwards;
    const bool left = (((against ? 0u : 1u) ^ backwards) != 0 && at(app, kTrafficWay) == 1)
                      || (((against ? 1u : 0u) ^ backwards) != 0 && at(app, kTrafficWay) == 0xffffffff);
    const u32 n = nodeRecord(app, index);
    // The place across the lane: (the random's middle bytes times the lanes) / 2^16 + 1 widths of the
    // road's side (its width times [0x5366d4]), less (on the left) or more (on the right) [0x5366dc]
    // of a width.
    const u32 product = stepTrafficRandom(app);
    const u32 lanes = left ? byte(app, n + kNodeLanes) & 0xf : (byte(app, n + kNodeLanes) >> 4) & 0xf;
    const Float width =
        fp::mul(Float(s(u32(byte(app, n + (left ? kNodeRightWidth : kNodeLeftWidth))) << 15)), Float(kLaneScale));
    const Float lane = Float(s(((product & 0xffff00) >> 8) * lanes >> 0x10) + 1);
    const Float across = left ? fp::sub(fp::mul(lane, width), fp::mul(width, Float(kLaneOffset)))
                              : fp::add(fp::mul(-width, lane), fp::mul(width, Float(kLaneOffset)));
    putFloat(app, car + kCarAcross, float(across));
    const u32 jitterProduct = stepTrafficRandom(app);
    const u32 jitter = ((jitterProduct & 0xffff00) >> 8 << 2) >> 0x10;
    put(app, kTrafficRandomFull, jitterProduct);
    put(app, car + kCarJitter, at(app, jitter * 4 + kTrafficJitter));
    putFloat(app, car + kCarAcross, float(fp::add(f32(app, car + kCarJitter), f32(app, car + kCarAcross))));
    trafficTargetOf(app, car);
    const u32 full = at(app, kTrafficRandomFull);
    putFloat(app, car + kCarSpeed, float(f32(app, car + kCarTarget)));
    const Float speed = f32(app, car + kCarSpeed);
    if (isBelow(0.0, speed))
        put(app, car + kCarSpeedAbs, at(app, car + kCarSpeed));
    else
        putFloat(app, car + kCarSpeedAbs, float(-speed));
    put(app, kTrafficRandomFull, full);
    aiplan::putOnTrack(app, car);
}

}  // namespace pursuit
}  // namespace nfs3hp
