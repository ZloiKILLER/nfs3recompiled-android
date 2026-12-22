#include "game_settings.h"
#include "native_ai_race.h"
#include "native_aidrive.h"
#include "native_aiplan.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simroad.h"
#include "native_frontend_simviews.h"
#include "native_ea_threads.h"
#include "native_arena.h"
#include "native_pursuit.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "crt.h"
#include "port_conv.h"
#include "port_sound_calls.h"

#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

#include "race_float.h"

/* The police of a Hot Pursuit race, native whole.
 *
 * What the code at 0x401220..0x404d12 is: not the opponents' driving (that is
 * 0x405000 on) but the cops' -- the patrol cars' driver (copDriver, a state
 * machine of twelve states at +0x70c), the pursuit of a speeder, the pull
 * over and the ticket, the roadblocks and the backup the radio calls in, the
 * cops' radio messages; and a few rules of the racers' own (the ramming
 * limits of a car class, the race leader, the catch-up speed).
 *
 * The cops are the cars of the table at 0x5efa88 ([0x5efd88] of them), each
 * with its index (+0x714) and its order -- 8 bytes at 0x56ea10 + index * 8
 * (+0x7ac): the order's kind (+0), whether it was taken (+1), a track node
 * (+2, a word), a second word (+4), a side (+6) and a flag (+7).  The racers
 * a cop may chase are those at 0x5efc48 ([0x5efda0] of them); each has its
 * pursuit, a record of 0x60 bytes at 0x56e410 + i * 0x60 (+0x628): how many
 * times it got away (+0), its worst speeding (+4), the cops who gave up
 * (+0x14), the pursuit's state (+0x1c: 0 none, 1 a chase, 2 pulled over),
 * when it started (+0x20), its radio's last call (+0x24), when the stop
 * ends (+0x28), the cops on it (+0x2c, their cars from +0x30), how many of
 * them have stopped by it (+0x50), the radio calls made (+0x54: backup 1,
 * roadblock 2, a second car 4, the stop 8), the roadblock's car (+0x58) and
 * the cop that called (+0x5c).  A cop's +0x624 is the car it chases and its
 * +0x628 that car's pursuit.  A car's: its node on the track (+0x1c), its
 * flags (+0x200: 1 a racer, 4 a player's, 8 a racer that rams; +0x620,
 * +0x621 bit 0x10 its side of the road, +0x710/+0x711 the cop's), its lane
 * (+0x638), its speeding (+0x6f0), its tickets (+0x2c8), its wanted speed
 * (+0x7b0), its speeds (+0x7c0 signed, +0x7c4), its pull-over spot (+0x8e4
 * on, +0x910 the place), the car it stopped by (+0x9a4), when it may be
 * chased again (+0x634).  [0x7d3684] is the race's clock in ticks;
 * [0x6fd4c0] that the race runs the track backwards; 0x554f10.. the race's
 * random numbers (seed * [0x554f18], the low 16 bits kept); the track's
 * nodes are 0x24 bytes at [0x5dd948], [0x5dd940] of them (their lanes at
 * +0x13, left in the high nibble, right in the low; their widths at +0x17,
 * +0x1b).
 *
 * Each function is a typed C++ core (fooOf and the like: named arguments, a
 * result, C++ locals, the vectors and matrices it hands on its own arrays).  The
 * x87's arithmetic stays fp:: in the code's order of operands, each store to a
 * float a float.  The four switches go by the targets nfs3.exe's tables hold
 * (0x403018, 0x4032a4, 0x40466c, 0x40482c).  The other typed files' functions
 * (the opponents' driving's, the radio's, the track's places, the vectors') are
 * called as C++, but where a thunk here leaves what
 * the callee leaves in a register beyond what its header gives; every other
 * function of the game's is called through its game address, its arguments in registers as
 * the code passes them. */
namespace nfs3hp
{
namespace airace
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

// The race's clock; the track run backwards; the track's nodes and their count.
constexpr u32 kClock = 0x7d3684;
constexpr u32 kNodeCount = 0x5dd940, kNodes = 0x5dd948;
// The cops and their count; the racers and theirs; the pursuits; the orders.
constexpr u32 kCops = 0x5efa88, kCopCount = 0x5efd88;
constexpr u32 kRacers = 0x5efc48, kRacerCount = 0x5efda0;
constexpr u32 kPursuits = 0x56e410, kOrders = 0x56ea10;
// The race's random numbers: the seed, the product, the multiplier.
constexpr u32 kSeed = 0x554f10, kProduct = 0x554f14, kMultiplier = 0x554f18;
// What a cop sizes up of its target each tick (0x56ea58..0x56ea6b): the
// target turning, its side, the gap in nodes, the lane against the cop's,
// behind it; the lanes' votes.
constexpr u32 kTurning = 0x56ea58, kSide = 0x56ea5c, kGap = 0x56ea60, kLaneVote = 0x56ea64,
                kBehind = 0x56ea68;
// The radio's messages by a cop's radio level (+0x71c); the tables by a
// car's tickets (16 bytes each: the gaps a cop gives up at, the stop's
// length, the next pursuit's wait); a cop's siren state (0x50 bytes each).
constexpr u32 kRadioMessages = 0x55224c, kByTickets = 0x5521ac, kSirens = 0x7dd850;
// The ramming rules of each racer (0x14 bytes each).
constexpr u32 kRamming = 0x56ea70;

u16 word(App* app, u32 a) { return app->getMemory<u16>(a); }
void putWord(App* app, u32 a, u16 value) { app->getMemory<u16>(a) = value; }

// A float or a double of the arena's as the x87 loads it.
Float f32(App* app, u32 a) { return Float(app->getMemory<float>(a)); }
Float f64(App* app, u32 a) { return Float(app->getMemory<double>(a)); }

u32 neg(u32 v) { return u32(0) - v; }

u32 imul(u32 a, u32 b) { return u32(std::int64_t(s32(a)) * std::int64_t(s32(b))); }

using i32 = std::int32_t;

// A car's fields (the cops' own among them; see the head of the file).
constexpr u32 kCarNode = 0x1c, kCarFlags = 0x200, kCarHeading = 0x210, kCarDriver = 0x220,
                kCarTickets = 0x2c8, kCarState = 0x2c4, kCarAhead = 0x4f4, kCarHandling = 0x528,
                kCarPlayerSide = 0x5f4, kCarInput = 0x620, kCarSide = 0x621, kCarChased = 0x624,
                kCarPursuit = 0x628, kCarWatch = 0x62c, kCarLane = 0x638, kCarDriverState = 0x6e0,
                kCarSpeeding = 0x6f0, kCarCopFlags = 0x710, kCarCopKind = 0x711, kCarCopIndex = 0x714,
                kCarRadioLevel = 0x71c, kCarRadioDue = 0x724, kCarOrder = 0x7ac, kCarWanted = 0x7b0,
                kCarWantedSign = 0x7b3, kCarSpeed = 0x7c4, kCarSpotOn = 0x8e4, kCarSpotSet = 0x8e8;
// A car's flags (+0x200): a racer, a player's, one that rams; +0x621's other side of the road;
// +0x711's a fast cop.
constexpr u8 kFlagRacer = 1, kFlagPlayer = 4, kFlagRams = 8, kFlagFinished = 0x20, kSideOther = 0x10,
               kCopFast = 1;
// A pursuit's fields: its state (none, a chase, pulled over), the stop's end, the cops on it, their cars.
constexpr u32 kPursuitState = 0x1c, kPursuitStopEnds = 0x28, kPursuitCopCount = 0x2c, kPursuitCops = 0x30;
constexpr u32 kNoPursuit = 0, kChase = 1, kPulledOver = 2;
// A handling record's top speed; a driver's model kind of the fast cops.
constexpr u32 kHandlingTopSpeed = 0x1c8, kDriverModel = 0x14, kFastCopModel = 0x1f8;

// A car's watch of its input's bit 0 (+0x62c): free, held; the key asked with nothing held.
constexpr u32 kWatchFree = 1, kWatchHeld = 2, kReleaseKey = 8;
constexpr u32 kStoppingSpeed = 0x56ea50, kStoppingSpeedBits = 0x4132cfdf;  // a float, 11.18
constexpr u32 kRadioOn = 0x56ea54;
constexpr i32 kTopRadioLevel = 8;
constexpr double kFastCopScale = 1.1;  // [0x536044]
constexpr i32 kFarGap = 10000;
constexpr double kRadioSpeed = 8.9406;  // [0x53604c]; the least speed the radio calls about
constexpr u32 kRadioCallTicks = 0x180;
constexpr u8 kRaceCopRadio = 0x10;
constexpr i32 kStopGap = 10;
constexpr u32 kStopTicks = 0x140;
// An order's kind, given at a node; a pursuit's counts of the cops sent (+4 + kind * 4).
constexpr u8 kOrderAtNode = 2;
constexpr u32 kOrderKind = 0, kOrderTaken = 1, kOrderNode = 2, kOrderWord = 4, kOrderSide = 6, kOrderFlag = 7;
constexpr u32 kCarOrderFrom = 0x730;
// A pursuit's count of the cops that gave up, its roadblock's car; the cops' joining.
constexpr u32 kPursuitGetaways = 0, kPursuitWorst = 4, kPursuitGaveUp = 0x14, kPursuitStarted = 0x20,
                kPursuitRadioDue = 0x24, kPursuitStoppedBy = 0x50, kPursuitCalls = 0x54, kPursuitRoadblock = 0x58,
                kPursuitCaller = 0x5c;
constexpr u32 kCarJoin1 = 0x728, kCarJoin2 = 0x72c, kCarOnPursuit = 0x734;
constexpr u8 kCopSent = 4, kCopRoadblock = 8, kCopChasing = 0x10;
constexpr u32 kSirenSize = 0x50, kFirstRadioTicks = 0x280;
// joinPursuit's kinds: by the cop's own sighting, a player's cop.
constexpr u32 kJoinSighted = 0, kJoinPlayerCop = 3;
constexpr u32 kOutOfRace = 3, kOutOfPursuits = 4;  // a car's states (+0x2c4) of one out
constexpr u32 kSpeedingBitsWanted = 0x40000000;   // 2.0's bits
constexpr i32 kPlayerCopReach = 20;
// What a cop sizes up of its target: turning, on its own side, behind; the lanes' vote.
constexpr u32 kLaneLeft = 0, kLaneSame = 1, kLaneRight = 2;
constexpr u32 kNotOnList = 8;  // more than a pursuit's list holds
constexpr u8 kSideNoGetaway = 0x40;
constexpr u8 kCopStopping = 0x80, kCopFlagsDropped = 0x6f;
constexpr u32 kCarPlace = 0x98, kCarSpotPlace = 0x910, kCarSpotHeight = 0x914, kCarHeight = 0x118,
                kCarSpotSide = 0x190, kCarSpotTurn = 0x8ec;
// The heading's turn to radians (1/1024 of a turn) above 0, and from -0x200 on; the spot's quarter
// turn and offset, right (left negated).
constexpr double kHeadingScale = 0.00097656;  // [0x536054]
constexpr double kHeadingScaleLow = 0.0009765625;  // [0x53605c]
constexpr double kHeadingStartLow = 0.5;  // [0x536064]
constexpr u32 kSpotTurnBits = 0x3e4ccccd, kSpotTurnLeftBits = 0xbe4ccccd;  // 0.2, -0.2
constexpr u32 kSpotOffsetBits = 0x40000000, kSpotOffsetLeftBits = 0xc0000000;  // 2, -2
constexpr u32 kHalfTurn = 0x200;
constexpr u32 kIdentity = 0x564498;   // a matrix, nine floats
constexpr double kNodeScale = 1.52587890625e-05;  // [0x53606c]; a node's fixed point to the world's
constexpr u32 kNodeSize = 0x24, kCarFacing = 0x1a8;
constexpr u32 kPlaceStill = 0x6c, kPlaceOnRoad = 0x14, kPlacePolygon = 0x18;  // a place on the track's
constexpr u32 kPlaceWords = 0x1e;  // a place on the track: 0x78 bytes
constexpr u8 kPolygonKindMask = 0x3f, kPolygonNoStop = 0xe;
constexpr u32 kCarTally = 0x2cc, kCarFines = 0x2d0, kCarWonAt = 0x2d4, kCarNextChase = 0x634,
                kCarStoppedBy = 0x9a4;
constexpr u32 kTicketWait = kByTickets + 8, kTicketStop = kByTickets + 0xc;
constexpr u32 kWonTicks = 0x200;
constexpr u8 kSideKeep = 0xbf;
constexpr u32 kFarBits = 0x461c4000;  // 10000
constexpr u32 kPlayerCopStopTicks = 0xc0;
// The classes' table (24 bytes a class, by a model's +0x30): two values, the rule, the kind.
constexpr u32 kModelClass = 0x30, kClassSize = 0x18, kClassValue = 0x55226c, kClassRule = 0x552274,
                kClassKind = 0x55227c, kClassValueToo = 0x552280;
constexpr u32 kRammingSize = 0x14, kCarPlaceInRace = 0x1f0;
constexpr u32 kRamGrip = 0x3f70a3d7;  // 0.94
constexpr u32 kCarForward = 0x10c, kCarAirborne = 0x164;
constexpr u32 kCarHit = 0x16c, kCarHitForce = 0x168;
constexpr u32 kHardHitBits = 0x41700000;  // 15
constexpr double kHitForce = 5.0;  // [0x53619c]
constexpr double kClassSlowing = 0.9;  // [0x5361a4]
constexpr u32 kCatchUpSpeed = 0x56ebb0;
constexpr u32 kCatchUpFastBits = 0x41a0ee49, kCatchUpSlowBits = 0x4132cfdf;  // 20.12, 11.18
// The players' cars and their count; the other racers and theirs; the leader, and whether others
// have more laps.
constexpr u32 kPlayers = 0x5efa48, kPlayerCount = 0x5efda4, kOthers = 0x5efb88, kOtherCount = 0x5efd94,
                kLeader = 0x56ebb8, kLeaderBehind = 0x56ebb4;
constexpr u32 kCarLaps = 8, kCarPlayerIndex = 0x1f4;
constexpr u8 kPursuitStoppedCall = 8;
constexpr u8 kCopToldStop = 0x10;
constexpr u32 kPursuitSize = 0x60, kPursuitsBytes = 0x600;
constexpr u32 kNodeStride = 20, kSideOrder = 0x56f230, kSideOrderSet = 0x56f228;
constexpr u32 kNodeLanes = 0x13, kNodeLeftWidth = 0x17, kNodeRightWidth = 0x1b;
constexpr double kWidthScale = 1.52587890625e-05;  // [0x5360dc]
constexpr double kLaneShare = 0.5;  // [0x5360e4]
constexpr u32 kCarSideways = 0x7b4, kCarLaneOffset = 0x654, kCarSignedSpeed = 0x7c0;
constexpr u32 kOneBits = 0x3f800000, kPatrolFactorBits = 0x3f9851ec;  // 1, 1.19
constexpr u32 kRaceCars = 0x5efcc8, kRaceCarCount = 0x5efd9c, kCarWatched = 0x6d8;
constexpr double kOncomingSpeed = 3.0;  // [0x5360d4]
constexpr i32 kSideSwitchGap = 12;
constexpr u32 kCopsWantedOver = 0x536104;  // a double: over the node's speed by it
constexpr double kHitRatio = 1.2;  // [0x5360ec]
constexpr u32 kCarDriverStep = 0x70c, kParkedStep = 6;
constexpr u32 kJoinHit = 1;
constexpr u32 kVoteLeft = 0x56eeb4, kVoteOff = 0x56eeb8, kVoteRight = 0x56eebc, kVote = 0x64;
constexpr double kParkReach = 240.0;  // [0x5360f4]
constexpr u32 kQuarterTurnBits = 0x3e800000, kThreeQuartersBits = 0x3f400000;  // 0.25, 0.75
constexpr u32 kCarOrientation = 0xc0;
constexpr u8 kSideRoadblock = 8;
constexpr u32 kSirenNode = 0x34;
constexpr u8 kCopPassed = 0x20;
constexpr i32 kPassedGap = -0x1e, kDoneGap = -0x32, kMissedGap = -0x14, kBehindGap = -5;
constexpr u32 kWaitingStep = 0xa;
constexpr u8 kOrderCutOff = 3;

constexpr u32 kCarToldSpeed = 0x7d4;
// The chase's speeds: by the gap behind and ahead for a cop told to keep by it, the target's by
// the leader's and another's, the cop's slowest before its timer, the stop's speed (-9.83), the
// target's ahead and its difference by the gap (0x5360b4, a float).
constexpr u32 kLeaderShare = 0x53609c, kOtherShare = 0x5360a4;
constexpr double kToldBehind = 5.0;  // [0x53608c]
constexpr double kToldAhead = 0.1;  // [0x536094]
constexpr double kTimerSpeed = 3.0;  // [0x5360ac]
constexpr double kAheadOver = 5.81139;  // [0x5360bc]
constexpr float kAheadByGap = 0.125f;  // [0x5360b4]
constexpr u32 kChaseLeader = 0x56ef54, kBrakeSpeedBits = 0xc11d5ac4;
constexpr i32 kTimerGap = 7, kTopGap = 8;
// The lanes' votes against (70) and for (10, 30), by the lane against the cop's.
constexpr u32 kLaneAgainst = 0x56eed8, kLaneFor = 0x56ef2c;
constexpr double kSlowTarget = 15.64605;  // [0x5360cc]
constexpr u8 kCopHolds = 2;
constexpr i32 kFarAhead = 5;
constexpr u32 kFirstCar = 0x5efac8, kCarMarked = 0x50d, kCarRamFor = 0x6e4, kCarRammed = 0x6e8;
constexpr u32 kRival = 0x56ef3c, kRivalsBetween = 0x56ef48;
constexpr double kRivalSlower = 8.9406;  // [0x536194]
constexpr u32 kRamTicks = 0xc350;
constexpr u8 kInputNoLane = 8;
constexpr u8 kRaceNoRams = 0x20;
constexpr u32 kRaceSwitches = 0x55eb2e, kCarHitUntil = 0x65c;
constexpr u32 kHitBits = 0x40000000;  // 2
constexpr u8 kFlagTimesHits = 2;
constexpr u32 kRamAsking = 0x64;

constexpr i32 kSpotReach = 0xf, kOrderReach = 5;
constexpr i32 kTimeToJoin = 0x3c0, kTimeAtOrder = 0x100;
constexpr u32 kCarWaitedAt = 0x728, kCarWaitedFrom = 0x72c;
constexpr i32 kRoadblockAhead = 0x32, kRoadblockBefore = 6, kRoadblockHeat = 4;
constexpr u8 kPursuitRoadblockCall = 2;
constexpr u32 kGiveUpGap = kByTickets, kFastGiveUpGap = kByTickets + 4;
constexpr double kNightShare = 0.8;  // [0x5360c4]
constexpr u32 kCarBraking = 0x660;
constexpr i32 kChaseGap = 0xf;
// A cop's order kinds and its driver's steps (+0x70c) for them.
constexpr u8 kOrderToNode = 0, kOrderHold = 1, kOrderRoadblock = 3, kOrderSecondCar = 4;
constexpr u32 kStepToNode = 1, kStepHold = 2, kStepAtNode = 3, kStepRoadblock = 7, kStepSecondCar = 8;
constexpr double kStoppedReach = 16.0;  // [0x536074]
constexpr double kStopReach = 20.0;  // [0x53607c]
constexpr double kStopRolling = 0.5;  // [0x536084]
constexpr u32 kCarRadioCallDue = 0x720, kCarThrottleNow = 0x508;
constexpr u8 kCopCalledStop = 0x40;
constexpr u32 kStopCallTicks = 0xc0, kStopCallSoon = 0xa0, kStopCallLate = 0xe0, kStopCallEarlier = 0x13;
constexpr i32 kLapsApart = 0x3c;
constexpr u32 kBackupAlone = 0x280, kBackupReach = 0xc8;
constexpr u8 kPursuitBackupCall = 1, kPursuitSecondCall = 4;
constexpr u8 kCopFastKind = 1;

constexpr i32 kTwoCarsHeat = 3, kTwoCarsApart = 0x190;
constexpr u8 kOrderTwoCars = 4;
constexpr u16 kCopsBoxing = 0x410;
constexpr u32 kStepNew = 0, kStepPatrol = 1, kStepToBlock = 7, kStepToSecond = 8, kStepAtSecond = 9,
                kStepParking = 0xa, kStepParked = 0xb, kStepLanes = 3, kStepOffRoad = 4, kStepChase = 5,
                kStepStop = 6;
constexpr u32 kTwoBits = 0x40000000, kSixBits = 0x40c00000, kSixAndHalfBits = 0x40d00000;  // 2, 6, 6.5
constexpr double kParkSpeed = 6.5;  // [0x5360fc]
constexpr u32 kSizingBytes = 0x14, kCallTicks = 0x140;
constexpr u8 kCopToNode = 0x20;

u32 floatBits(float f)
{
    u32 bits;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

float floatAt(App* app, u32 a) { return app->getMemory<float>(a); }
void putFloat(App* app, u32 a, float f) { app->getMemory<float>(a) = f; }

/* fcom's answers by the status word (c3, c2, c0: fp::compare's): a over b, not so for a NaN; a
 * below b, so for a NaN (jbe's and jb's after fnstsw ax; sahf). */
bool compareAbove(const Float& a, const Float& b)
{
    const u16 status = fp::compare(a, b);
    return !(status & 0x0100) && !(status & 0x4000);
}

bool compareBelow(const Float& a, const Float& b)
{
    const u16 status = fp::compare(a, b);
    return (status & 0x0100) != 0;
}

/* 0x40e120 (aiplan::nodesBetween): the gap in nodes to `node` from `from`, signed. */
i32 nodeGap(App* app, u32 node, u32 from)
{
    const i32 gap = aiplan::nodesBetween(app, node, from);
    return gap;
}

/* The gap's size as the code asks it: twice, the second negated where the first was not over 0. */
i32 nodeGapSize(App* app, u32 node, u32 from)
{
    const i32 first = nodeGap(app, node, from);
    const i32 second = nodeGap(app, node, from);
    return first > 0 ? second : i32(neg(u32(second)));
}

/* 0x40ed40 (aiplan::trafficSpeed): the speed the track asks at node. */
Float nodeSpeed(App* app, u32 node)
{
    const float speed = aiplan::trafficSpeed(app, node);
    return Float(speed);
}

/* 0x4be1a0 (simviews's): the state of key `key` of the input `input`. */
u32 keyState(App* app, u32 key, u32 input)
{
    return frontend::simviews::offBeat(app, key, input);
}

/* An order's node and second word, each a signed word. */
u32 orderNode(App* app, u32 car) { return u32(i32(at(app, at(app, car + kCarOrder))) >> 16); }
u32 orderWord(App* app, u32 car) { return u32(i32(at(app, at(app, car + kCarOrder) + 2)) >> 16); }

/* 0x4c9f50 (simviews's): cop `index`'s siren off. */
void sirenOff(App* app, u32 index)
{
    frontend::simviews::sirenOff(app, index);
}

/* __CHP: the value to an integer, towards 0, as a whole value. */
Float chop(App*, const Float& value)
{
    return fp::chop(value);
}

/* 0x4965b0 (simopponents's): the distance from the place at `from` to that at `to`. */
Float distance(App* app, u32 from, u32 to)
{
    return Float(frontend::simopponents::quickDistanceOf(app, from, to));
}

/* Its size as the code asks it: twice, the second negated where the first was not over 0. */
Float distanceSize(App* app, u32 from, u32 to)
{
    const Float first = distance(app, from, to);
    const bool positive = compareBelow(0.0, first);
    const Float second = distance(app, from, to);
    return positive ? second : -second;
}

/* 0x4205a0 (trackdata::snapPlace): the place at `place` snapped to the track (`followed`, about
 * node `node`), its place on the track (0x1e words) left at
 * `onTrack`. */
void snapToTrack(App* app, u32 place, u32 followed, u32 node, u32* onTrack)
{
    trackdata::host::snapPlace(app, vertices::vec::floats(app, place), onTrack,
                                                                followed, node);
}

/* 0x4dfde0: the matrix `matrix` a turn about y by `angle` (its bits, the word the code pushes);
 * it calls nothing of the game's. */
void yRotation(App* app, float* matrix, u32 angle)
{
    float turn;
    std::memcpy(&turn, &angle, sizeof turn);
    ea::host::rotateAboutY(app, matrix, &turn);
}

/* 0x405fd0 (aidrive::setReversing): car's driver's timer (`how`, `frames` its words). */
void setTimer(App* app, u32 car, u32 how, u32 frames)
{
    aidrive::setReversing(app, car, how, frames);
}

/* 0x405220 (aidrive::jumpBehind): car's driver reset (`putBack` its mode). */
void resetDriver(App* app, u32 car, bool putBack)
{
    aidrive::jumpBehind(app, car, putBack);
}

float floatOf(u32 bits)
{
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

/* The race's random numbers: the seed times the multiplier to 0x554f14, its low 16 bits the next
 * seed; the product's bits 8..23, read back. */
u32 nextRandom(App* app)
{
    const u32 product = imul(at(app, kSeed), at(app, kMultiplier));
    put(app, kProduct, product);
    put(app, kSeed, product & 0xffff);
    return (at(app, kProduct) & 0xffff00) >> 8;
}

/* 0x405c80 (aidrive::humanNearSliceOf): whether node is taken (a human's car near it, or 0). */
u32 nodeBlocked(App* app, u32 node)
{
    return aidrive::humanNearSliceOf(app, node);
}

/* 0x40e160 (aiplan::nodeAhead): the node `count` on from car's. */
u32 nodeOn(App* app, u32 car, u32 count)
{
    const u32 node = aiplan::nodeAhead(app, car, count);
    return node;
}

/* 0x4e0640 (the C runtime's): memset of `count` bytes at `to` to `value`. */
void clearBytes(App* app, u32 to, u32 value, u32 count)
{
    crt::memset(app, to, value, count);
}

/* A node gap the track's way: negated where it runs backwards. */
i32 alongTrack(App* app, i32 gap) { return gameSettings(app).backwards != 0 ? i32(neg(u32(gap))) : gap; }

/* 0x40f050 (aiplan::carInReach): whether the car is within reach for its ram's wait (`asking`). */
bool carInReachOf(App* app, u32 car, u32 asking)
{
    const bool within = aiplan::carInReach(app, car, asking);
    return within;
}

/* 0x40ce70 (aiplan::brakeToStopDone): car brought to a stop where it is pulled over. */
void stopCar(App* app, u32 car)
{
    aiplan::brakeToStopDone(app, car);
}

/* 0x40dd60 (aiplan::beginPlanning), 0x40ddb0 (aiplan::pickLane): car steered at its target, its
 * lanes chosen. */
void steerAtTarget(App* app, u32 car)
{
    aiplan::beginPlanning(app, car);
}

void chooseLanes(App* app, u32 car)
{
    aiplan::pickLane(app, car);
}

// The radio's message of a cop's level.
u32 radioMessage(App* app, u32 cop) { return at(app, at(app, cop + kCarRadioLevel) * 4 + kRadioMessages); }

}  // namespace

/* 0x401240: whether car's input bit 0 (+0x620) was let go: so when it has gone off since it was
 * held (the watch back from held to free), not while it is on (the watch held); with it off and
 * nothing held, so when key 8 of the car's input ([+0]) is up (0x4be1a0 says 0). */
bool wasReleased(App* app, u32 car)
{
    const u32 watch = at(app, car + kCarWatch);
    if (watch == kWatchHeld)
    {
        if (byte(app, car + kCarInput) & 1)
            return false;
        put(app, car + kCarWatch, kWatchFree);
        return true;
    }
    if (watch != kWatchFree)
        put(app, car + kCarWatch, kWatchFree);
    if (byte(app, car + kCarInput) & 1)
    {
        put(app, car + kCarWatch, kWatchHeld);
        return false;
    }
    const u32 key = keyState(app, kReleaseKey, at(app, car));
    return key == 0;
}

/* 0x4012c0: the race's cops set up: each its index (+0x714) and its order (+0x7ac, 0x56ea10 +
 * index * 8), the fast ones (their driver's model +0x14 0x1f8) marked (+0x711 bit 1); the
 * stopping speed (0x56ea50) 11.18.  The index the count stopped at: the count, 0 for none. */
u32 numberCops(App* app)
{
    u32 i = 0;
    for (; i32(i) < i32(at(app, kCopCount)); ++i)
    {
        const u32 cop = at(app, i * 4 + kCops);
        put(app, cop + kCarCopIndex, i);
        const u32 driver = at(app, cop + kCarDriver);
        put(app, cop + kCarOrder, kOrders + i * 8);
        if (placeAt<u32>(app, driver + kDriverModel) == kFastCopModel)
            putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) | kCopFast);
    }
    put(app, kStoppingSpeed, kStoppingSpeedBits);
    return i;
}

/* 0x401320: the cops' radio on (0x56ea54). */
void radioOnOf(App* app)
{
    put(app, kRadioOn, 1);
}

/* 0x401330, 0x401350: cop's radio level (+0x71c) one down, to 0; one up, to 8. */
void lowerRadioLevel(App* app, u32 cop)
{
    const u32 level = at(app, cop + kCarRadioLevel);
    if (i32(level) > 0)
        put(app, cop + kCarRadioLevel, level - 1);
}

void raiseRadioLevel(App* app, u32 cop)
{
    const u32 level = at(app, cop + kCarRadioLevel);
    if (level < u32(kTopRadioLevel))
        put(app, cop + kCarRadioLevel, level + 1);
}

/* 0x401370: cop's top speed: its handling's (+0x528's +0x1c8), scaled by 0x536044 for a fast
 * one. */
float copTopSpeedOf(App* app, u32 cop)
{
    const u32 handling = at(app, cop + kCarHandling);
    if (byte(app, cop + kCarCopKind) & kCopFast)
        return float(fp::mul(f32(app, handling + kHandlingTopSpeed), Float(kFastCopScale)));
    return floatAt(app, handling + kHandlingTopSpeed);
}

/* 0x4013b0: the gap in nodes from car to the nearest cop, 10000 at most. */
i32 nearestCopGapOf(App* app, u32 car)
{
    i32 nearest = kFarGap;
    for (u32 i = 0; i32(i) < i32(at(app, kCopCount)); ++i)
    {
        const u32 cop = at(app, i * 4 + kCops);
        const i32 gap = nodeGapSize(app, at(app, cop + kCarNode), at(app, car + kCarNode));
        if (gap < nearest)
            nearest = gap;
    }
    return nearest;
}

/* The flips of car's wanted speed's sign (+0x7b3's top bit) the cops' code does after setting it:
 * once for the track run backwards, once for the car on the other side of the road (+0x621 bit
 * 0x10). */
void flipWantedSign(App* app, u32 car)
{
    if (gameSettings(app).backwards != 0)
        putByte(app, car + kCarWantedSign, byte(app, car + kCarWantedSign) ^ 0x80);
    if (byte(app, car + kCarSide) & kSideOther)
        putByte(app, car + kCarWantedSign, byte(app, car + kCarWantedSign) ^ 0x80);
}

/* 0x401430: cop's wanted speed (+0x7b0): its node's speed times `factor` plus `offset`, its top
 * speed at most (copTopSpeedOf), its sign flipped as flipWantedSign says. */
void setWantedSpeedOf(App* app, u32 cop, float factor, float offset)
{
    const Float speed = nodeSpeed(app, at(app, cop + kCarNode));
    putFloat(app, cop + kCarWanted, float(fp::add(fp::mul(speed, Float(factor)), Float(offset))));
    const float top = copTopSpeedOf(app, cop);
    if (compareAbove(f32(app, cop + kCarWanted), Float(top)))
        putFloat(app, cop + kCarWanted, top);
    flipWantedSign(app, cop);
}

/* Car's speeding (+0x6f0) kept at its worst: `speed` less its node's speed, if more. */
void keepWorstSpeeding(App* app, u32 car, float speed)
{
    const Float limit = nodeSpeed(app, at(app, car + kCarNode));
    const float over = float(fp::sub(Float(speed), limit));
    const bool worse = !compareAbove(f32(app, car + kCarSpeeding), Float(over));
    put(app, car + kCarSpeeding, worse ? floatBits(over) : at(app, car + kCarSpeeding));
}

/* 0x4014b0: car's speeding kept at its worst against its speed (+0x7c4); for no car nothing. */
void noteSpeedingOf(App* app, u32 car)
{
    if (car != 0)
        keepWorstSpeeding(app, car, floatAt(app, car + kCarSpeed));
}

/* 0x401500: whether car's pursuit has it pulled over. */
bool isPulledOver(App* app, u32 car)
{
    return at(app, at(app, car + kCarPursuit) + kPursuitState) == kPulledOver;
}

/* isPulledOver as 1 or 0 (native_ai_race.h). */
u32 pulledOverOf(App* app, u32 car)
{
    return isPulledOver(app, car) ? 1 : 0;
}

/* 0x401520: cop's call on the radio about car (snd::carRadio, the message of its radio level),
 * where the race has the cops' radio (0x6fd4fc bit 0x10), the car is not pulled over and goes at
 * 0x53604c or more, and the cop's last call (+0x724) is past; the next 0x180 ticks on. */
void callAboutCar(App* app, u32 cop, u32 car)
{
    if (!(std::uint8_t(gameSettings(app).raceFlags) & kRaceCopRadio))
        return;
    if (at(app, at(app, car + kCarPursuit) + kPursuitState) == kPulledOver)
        return;
    if (compareBelow(f32(app, car + kCarSpeed), Float(kRadioSpeed)))
        return;
    if (!(i32(at(app, kClock)) > i32(at(app, cop + kCarRadioDue))))
        return;
    port::carRadioCalled(app, cop);
    put(app, cop + kCarRadioDue, at(app, kClock) + kRadioCallTicks);
}

/* 0x401580: cop's radio to the player of car about its ticket (snd::playerCopRadio): the message
 * of its radio level, the tickets the car has left ([0x6fd4bc] less +0x2c8). */
void radioTicket(App* app, u32 cop, u32 car)
{
    const u32 ticketsLeft = gameSettings(app).pursuitOutCount - at(app, car + kCarTickets);
    port::playerCopRadioCalled(app, cop, i32(ticketsLeft));
}

/* 0x4015b0: car pulled over (its pursuit's state 2, the stop's end 0x140 ticks on) when one of the
 * cops on it is less than 10 nodes away -- unless it is not chased or is marked +0x200 bit 0x20. */
void carStoppedIfCopNear(App* app, u32 car)
{
    const u32 pursuit = at(app, car + kCarPursuit);
    if (pursuit == 0 || at(app, pursuit + kPursuitState) == kNoPursuit || (byte(app, car + kCarFlags) & kFlagFinished))
        return;
    for (u32 i = 0; i32(i) < i32(at(app, pursuit + kPursuitCopCount)); ++i)
    {
        const u32 cop = at(app, pursuit + i * 4 + kPursuitCops);
        const i32 gap = nodeGapSize(app, at(app, car + kCarNode), at(app, cop + kCarNode));
        if (gap < kStopGap)
        {
            const u32 now = at(app, kClock);
            put(app, pursuit + kPursuitState, kPulledOver);
            put(app, pursuit + kPursuitStopEnds, now + kStopTicks);
            break;
        }
    }
}

/* 0x403830: car (not a player's) given an order -- its kind, node, second word, side and flag --
 * from car `from` (+0x730), not yet taken. */
void giveOrderOf(App* app, u32 car, u32 from, u8 kind, u16 node, u16 word2, u8 side, u8 flag)
{
    const u32 order = at(app, car + kCarOrder);
    if (byte(app, car + kCarFlags) & kFlagPlayer)
        return;
    put(app, car + kCarOrderFrom, from);
    putByte(app, order + kOrderTaken, 0);
    putByte(app, order + kOrderKind, kind);
    putWord(app, order + kOrderNode, node);
    putWord(app, order + kOrderWord, word2);
    putByte(app, order + kOrderSide, side);
    putByte(app, order + kOrderFlag, flag);
}

/* 0x404070: cop's word on the radio as it joins (0x40b220; 0x40b530 for a car that got away
 * before, from a cop not a player's), or as a second (0x40b330). */
void radioJoinedOf(App* app, u32 cop)
{
    const u32 chase = at(app, cop + kCarPursuit);
    if (at(app, chase + kPursuitCopCount) != 1)
        pursuit::radioPursuitOf(app, cop);
    else if (at(app, chase + kPursuitGaveUp) != 0 && (byte(app, cop + kCarFlags) & kFlagPlayer) == 0)
        pursuit::radioBackupOf(app, cop);
    else
        pursuit::radioSpottedOf(app, cop);
}

/* 0x4018b0: cop joins the pursuit of car (`kind`: 0 by its own sighting, 1 or 2 counted at the
 * pursuit's +8/+0xc, 3 for a player's cop): a cop that had an order lets it go (its siren,
 * 0x4c9f50, off where it was on, the roadblock's car of the order's pursuit cleared); the pursuit
 * started if it was not (state 1, its clock and radio's times); the cop marked as on it and added
 * to its list.  Kind 0 also keeps the car's speeding at its worst against `speed`; then the
 * radio's word (radioJoinedOf). */
void joinPursuitOf(App* app, u32 kind, u32 cop, u32 car, float speed)
{
    if (at(app, cop + kCarPursuit) != 0)
        return;
    put(app, cop + kCarJoin1, 0);
    const u8 flags = byte(app, cop + kCarFlags);
    put(app, cop + kCarJoin2, 0);
    if ((flags & kFlagPlayer) == 0 && at(app, cop + kCarOrderFrom) != 0)
    {
        if (byte(app, cop + kCarCopKind) & kCopSent)
            putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) & ~kCopSent);
        const u8 copKind = byte(app, cop + kCarCopKind);
        if (copKind & kCopRoadblock)
        {
            putByte(app, cop + kCarCopKind, copKind & ~kCopRoadblock);
            const u32 from = at(app, cop + kCarOrderFrom);
            const u32 fromPursuit = from != 0 ? at(app, from + kCarPursuit) : 0;
            if (fromPursuit != 0)
            {
                put(app, fromPursuit + kPursuitRoadblock, 0);
                const u32 index = at(app, cop + kCarCopIndex);
                if (at(app, index * kSirenSize + kSirens) != 0)
                    sirenOff(app, at(app, cop + kCarCopIndex));
            }
        }
    }
    const u32 pursuit = at(app, car + kCarPursuit);
    if (at(app, pursuit + kPursuitState) == kNoPursuit)
    {
        put(app, pursuit + kPursuitState, kChase);
        put(app, pursuit + kPursuitStopEnds, 0);
        put(app, pursuit + kPursuitCopCount, 0);
        put(app, pursuit + kPursuitStoppedBy, 0);
        put(app, pursuit + kPursuitCalls, 0);
        const u32 now = at(app, kClock);
        put(app, pursuit + kPursuitCaller, 0);
        put(app, pursuit + kPursuitStarted, now);
        put(app, pursuit + kPursuitRadioDue, now + kFirstRadioTicks);
    }
    put(app, cop + kCarOnPursuit, 1);
    put(app, cop + kCarPursuit, pursuit);
    put(app, cop + kCarChased, car);
    putByte(app, cop + kCarCopFlags, byte(app, cop + kCarCopFlags) | kCopChasing);
    const u32 count = at(app, pursuit + kPursuitCopCount);
    put(app, pursuit + count * 4 + kPursuitCops, cop);
    put(app, pursuit + kPursuitCopCount, at(app, pursuit + kPursuitCopCount) + 1);
    if (kind == kJoinSighted)
        keepWorstSpeeding(app, car, speed);
    else if (kind == kJoinPlayerCop)
        return;
    else
        put(app, pursuit + kind * 4 + 4, at(app, pursuit + kind * 4 + 4) + 1);
    radioJoinedOf(app, cop);
}

/* 0x401650: racer stops for cop `index`: the cop's roadblock mark cleared; the racer's pursuit
 * pulled over, unless the racer is out (+0x2c4 3 or 4); a cop chasing no one joins (joinPursuitOf,
 * kind 0 -- for a player's cop kind 3 and only within 20 nodes) where the racer is speeding or
 * chased; the stop's end 0x140 ticks on if any cop is on it. */
void stopForCopDone(App* app, u32 racer, u32 index)
{
    const u32 cop = at(app, index * 4 + kCops);
    putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) & ~kCopRoadblock);
    if ((byte(app, racer + kCarFlags) & kFlagRacer) == 0)
        return;
    const u32 pursuit = at(app, racer + kCarPursuit);
    put(app, pursuit + kPursuitState, kPulledOver);
    if ((byte(app, racer + kCarFlags) & kFlagRacer) && at(app, racer + kCarState) == kOutOfRace)
        return;
    if ((byte(app, racer + kCarFlags) & kFlagRacer) && at(app, racer + kCarState) == kOutOfPursuits)
        return;
    const bool wanted = i32(at(app, racer + kCarSpeeding)) > i32(kSpeedingBitsWanted)
                        || at(app, pursuit + kPursuitCopCount) != 0;
    const auto stopEnds = [&] {
        if (at(app, pursuit + kPursuitCopCount) != 0)
            put(app, pursuit + kPursuitStopEnds, at(app, kClock) + kStopTicks);
    };
    if ((byte(app, cop + kCarFlags) & kFlagPlayer) == 0)
    {
        if (!wanted && at(app, pursuit + kPursuitGaveUp) == 0)
            return;
        if (at(app, cop + kCarChased) == 0)
            joinPursuitOf(app, kJoinSighted, cop, racer, 0.0f);
        stopEnds();
        return;
    }
    if (!wanted && at(app, pursuit + kPursuitGaveUp) == 0)
        return;
    if (at(app, cop + kCarChased) != 0)
        return;
    const i32 gap = nodeGapSize(app, at(app, racer + kCarNode), at(app, cop + kCarNode));
    if (gap >= kPlayerCopReach)
        return;
    joinPursuitOf(app, kJoinPlayerCop, cop, racer, 0.0f);
    stopEnds();
}

/* 0x401780: cop sizes up the car it chases, for this tick's decisions: the car turning one way
 * (0x56ea58, its +0x4f4 over 0), on its own side of the road (0x56ea5c: a player's by +0x5f4,
 * another by +0x621 bit 0x10, against the track's way), the gap to it in nodes, signed by the
 * cop's side (0x56ea60), whether it is behind (0x56ea68), its lane against the cop's (0x56ea64: 0
 * left of it, 1 the same, 2 right).  Whether it chases one. */
bool sizeUpTargetOf(App* app, u32 cop)
{
    u32 target = at(app, cop + kCarChased);
    if (target == 0)
        return false;
    put(app, kTurning, compareBelow(0.0, f32(app, target + kCarAhead)) ? 1 : 0);
    target = at(app, cop + kCarChased);
    u32 side = byte(app, target + kCarFlags) & kFlagPlayer ? (at(app, target + kCarPlayerSide) == 0 ? 1 : 0)
                                                             : ((byte(app, target + kCarSide) & kSideOther) == 0 ? 1 : 0);
    side ^= gameSettings(app).backwards;
    put(app, kSide, side != 0 ? 1 : 0);
    const i32 gap = nodeGap(app, at(app, at(app, cop + kCarChased) + kCarNode), at(app, cop + kCarNode));
    const u8 copSide = byte(app, cop + kCarSide);
    put(app, kGap, u32(gap));
    const u32 way = (((copSide & kSideOther) == 0 ? 1u : 0u) ^ gameSettings(app).backwards) != 0 ? 1 : 0xffffffff;
    const u32 signedGap = imul(at(app, kGap), way);
    put(app, kGap, signedGap);
    put(app, kBehind, i32(signedGap) < 0 ? 1 : 0);
    const i32 ownLane = i32(at(app, cop + kCarLane));
    const i32 targetLane = i32(at(app, at(app, cop + kCarChased) + kCarLane));
    put(app, kLaneVote, targetLane < ownLane ? kLaneLeft : targetLane == ownLane ? kLaneSame : kLaneRight);
    return true;
}

/* 0x401a20: cop taken off its pursuit's list: those after it moved down one, the count one less
 * (whether it was there or not), the last slot cleared. */
void takeOffList(App* app, u32 cop)
{
    const u32 pursuit = at(app, cop + kCarPursuit);
    if (pursuit == 0)
        return;
    u32 found = kNotOnList, count = 0;
    for (u32 i = 0;; ++i)
    {
        count = at(app, pursuit + kPursuitCopCount);
        if (i32(i) >= i32(count))
            break;
        const u32 slot = pursuit + i * 4 + kPursuitCops;
        if (found != kNotOnList)
            put(app, slot - 4, at(app, slot));
        else if (cop == at(app, slot))
            found = i;
    }
    put(app, pursuit + kPursuitCopCount, count - 1);
    put(app, pursuit + (count - 1) * 4 + kPursuitCops, 0);
}

/* 0x4040b0: cop's word on the radio as it gives up (0x40b480) and its order (kind 2 at its node,
 * 6, by side 1). */
void radioGiveUpOf(App* app, u32 cop)
{
    pursuit::radioLostOf(app, cop);
    giveOrderOf(app, cop, 0, kOrderAtNode, u16(at(app, cop + kCarNode)), 6, 1, 0);
}

/* 0x401a80: cop gives up its pursuit (not one that has its target pulled over, unless the cop is
 * a player's): its word on the radio and its order (radioGiveUpOf), off the list (takeOffList); the
 * last cop off a chase the car gets away from -- unless +0x621 bit 0x40 -- counts the getaway (+0,
 * +0x14, the state back to 0) and the car's worst speeding (+4, chopped); the cop's pursuit
 * cleared, its radio level up. */
void giveUpPursuitOf(App* app, u32 cop)
{
    if (at(app, cop + kCarChased) == 0)
        return;
    const u32 pursuit = at(app, cop + kCarPursuit);
    if (pursuit == 0)
        return;
    if (at(app, pursuit + kPursuitState) == kPulledOver && (byte(app, cop + kCarFlags) & kFlagPlayer) == 0)
        return;
    radioGiveUpOf(app, cop);
    takeOffList(app, cop);
    if (at(app, pursuit + kPursuitCopCount) == 0 && (byte(app, at(app, cop + kCarChased) + kCarSide) & kSideNoGetaway) == 0)
    {
        const u32 getaways = at(app, pursuit + kPursuitGetaways);
        const u32 gaveUp = at(app, pursuit + kPursuitGaveUp);
        put(app, pursuit + kPursuitState, kNoPursuit);
        put(app, pursuit + kPursuitGetaways, getaways + 1);
        put(app, pursuit + kPursuitGaveUp, gaveUp + 1);
        const Float worst = chop(app, f32(app, at(app, cop + kCarChased) + kCarSpeeding));
        const i32 speeding = fp::toInteger<s32>(worst);
        const i32 kept = i32(at(app, pursuit + kPursuitWorst));
        put(app, pursuit + kPursuitWorst, u32(kept > speeding ? kept : speeding));
    }
    put(app, cop + kCarPursuit, 0);
    put(app, cop + kCarChased, 0);
    const u8 copFlags = byte(app, cop + kCarCopFlags);
    put(app, cop + kCarOnPursuit, 0);
    putByte(app, cop + kCarCopFlags, copFlags & ~kCopChasing);
    raiseRadioLevel(app, cop);
}

/* 0x401e20: car's pull-over spot off. */
void endPullOverOf(App* app, u32 car)
{
    put(app, car + kCarSpotSet, 0);
    put(app, car + kCarSpotOn, 0);
}

/* 0x4042b0: a player's cop drops off its pursuit (takeOffList) and is cleared of it.  Whether it
 * did: a player's. */
bool dropCopOf(App* app, u32 cop)
{
    if ((byte(app, cop + kCarFlags) & kFlagPlayer) == 0)
        return false;
    takeOffList(app, cop);
    put(app, cop + kCarPursuit, 0);
    put(app, cop + kCarChased, 0);
    put(app, cop + kCarOrderFrom, 0);
    const u8 copFlags = byte(app, cop + kCarCopFlags);
    put(app, cop + kCarOnPursuit, 0);
    putByte(app, cop + kCarCopFlags, copFlags & kCopFlagsDropped);
    return true;
}

/* 0x401b50: the spot car pulls over to, beside it on the side `left` says (0.2 of a turn's quarter
 * and 2 to the right, or the same to the left): its heading (+0x210, 1/1024 of a turn) turned by
 * that into the orientation at +0x8ec (ea::yRotation), the offset along it from its place to
 * +0x910, less its height (+0x118) at +0x914.  It calls nothing of the game's. */
void pullOverSpotOf(App* app, u32 car, bool left)
{
    float offset[3];
    const i32 heading = i32(at(app, car + kCarHeading));
    const Float angle = heading > 0 ? fp::mul(Float(heading), Float(kHeadingScale))
                                    : fp::add(fp::mul(Float(heading + i32(kHalfTurn)), Float(kHeadingScaleLow)),
                                              Float(kHeadingStartLow));
    // Through a double, as the code stores it (exact), then a float.
    const float heading32 = float(double(angle));
    const u32 turn = left ? kSpotTurnLeftBits : kSpotTurnBits;
    const u32 along = left ? kSpotOffsetLeftBits : kSpotOffsetBits;
    const float spotTurn = float(fp::add(Float(heading32), Float(floatOf(turn))));
    yRotation(app, vertices::vec::floats(app, car + kCarSpotTurn), floatBits(spotTurn));
    vertices::vec::scaleBy(1, vertices::vec::floats(app, car + kCarSpotSide), floatOf(along), offset);
    vertices::vec::offset<false>(1, vertices::vec::floats(app, car + kCarPlace), offset,
                                 vertices::vec::floats(app, car + kCarSpotPlace));
    putFloat(app, car + kCarSpotHeight, float(fp::sub(f32(app, car + kCarSpotHeight), f32(app, car + kCarHeight))));
}

/* 0x401c20: where car pulls over: the identity (0x564498) to its +0x8ec; its node's normal, right
 * and place (the node's signed bytes and fixed point, scaled by 0x53606c); the side -- the road's
 * right of the car (its place against the node's by the normal) against the car's own facing
 * (+0x1a8 by the right) -- its spot there (pullOverSpotOf), snapped to the track
 * (trackdata::snapToTrack, which leaves the spot's place on the track in the frame); where that
 * place says the spot is no good (its +0x6c set, its +0x14 0, no polygon at +0x18, or the
 * polygon's kind -- its second byte's low six bits -- 0 or 14), the other side's.  The spot on
 * (+0x8e4, +0x8e8).  The polygon of the first side's spot where it was kept, 0 for the other
 * side's. */
u32 planPullOverOf(App* app, u32 car)
{
    float normal[3], toCar[3], place[3], right[3];
    u32 onTrack[kPlaceWords], otherOnTrack[kPlaceWords];
    const u32 node = at(app, car + kCarNode);
    u32 side = 0;
    for (u32 i = 0; i < 9; ++i)
        put(app, car + kCarSpotTurn + i * 4, at(app, kIdentity + i * 4));
    const u32 record = at(app, kNodes) + node * kNodeSize;
    const Float scale = Float(kNodeScale);
    const struct
    {
        u32 from;
        float* to;
    } bytes[] = {{0x15, &normal[0]}, {0x16, &normal[1]}, {0x17, &normal[2]},
                 {0x11, &right[0]},  {0x12, &right[1]},  {0x13, &right[2]}};
    for (const auto& b : bytes)
        *b.to = float(fp::mul(Float(i32(u32(i32(at(app, record + b.from)) >> 24) << 9)), scale));
    place[0] = float(fp::mul(Float(i32(at(app, record))), scale));
    place[1] = float(fp::mul(Float(i32(at(app, record + 4))), scale));
    place[2] = float(fp::mul(scale, Float(i32(at(app, record + 8)))));
    vertices::vec::offset<false>(1, place, vertices::vec::floats(app, car + kCarPlace), toCar);
    const Float across = Float(vertices::vec::dot(toCar, normal));
    if (compareBelow(0.0, across))
        side = 1;
    const Float facing = Float(vertices::vec::dot(vertices::vec::floats(app, car + kCarFacing), right));
    if (compareAbove(0.0, facing))
        side ^= 1;
    pullOverSpotOf(app, car, side != 0);
    snapToTrack(app, car + kCarSpotPlace, 1, node, onTrack);
    // The spot kept where its place on the track is still, on the road and on a polygon of a kind
    // not 0 nor 14.
    bool other = true;
    u32 kept = 0;
    if (onTrack[kPlaceStill / 4] == 0 && onTrack[kPlaceOnRoad / 4] != 0)
    {
        const u32 polygon = onTrack[kPlacePolygon / 4];
        if (polygon != 0 && (byte(app, polygon + 1) & kPolygonKindMask) != 0)
        {
            other = (byte(app, polygon + 1) & kPolygonKindMask) == kPolygonNoStop;
            kept = other ? 0 : polygon;
        }
    }
    if (other)
    {
        side ^= 1;
        pullOverSpotOf(app, car, side != 0);
        snapToTrack(app, car + kCarSpotPlace, 1, node, otherOnTrack);
    }
    put(app, car + kCarSpotSet, 1);
    put(app, car + kCarSpotOn, 1);
    return kept;
}

/* 0x4040e0: the pursuit of cop's target over: the radio's word (0x40b670); every cop set on that
 * car let go (its order and roadblock, its siren off, the pursuit's roadblock cleared, a new order
 * of kind 2); every cop on the pursuit off it (a timer 0x405fd0, its radio level down) -- a
 * player's reset as a driver (0x405220) with its siren off, another given a new order -- and its
 * slot cleared. */
void releaseCopsOf(App* app, u32 cop)
{
    const u32 pursuit = at(app, cop + kCarPursuit);
    pursuit::radioPatrolOf(app, cop);
    for (u32 i = 0; i32(i) < i32(at(app, kCopCount)); ++i)
    {
        const u32 other = at(app, i * 4 + kCops);
        const u8 flags = byte(app, other + kCarFlags);
        putByte(app, other + 0x8a, 0);
        if (flags & kFlagPlayer)
            continue;
        const u32 index = at(app, other + kCarCopIndex);
        if (at(app, other + kCarOrderFrom) != at(app, cop + kCarChased))
            continue;
        const u8 copKind = byte(app, other + kCarCopKind);
        put(app, other + kCarOrderFrom, 0);
        if (copKind & kCopRoadblock)
        {
            putByte(app, other + kCarCopKind, copKind & ~kCopRoadblock);
            if (at(app, index * kSirenSize + kSirens) != 0)
                sirenOff(app, index);
            put(app, pursuit + kPursuitRoadblock, 0);
        }
        const u32 side = at(app, other + kCarCopIndex) & 1;
        putWord(app, other + kCarCopFlags, u16(word(app, other + kCarCopFlags) & 0xfbef));
        put(app, other + kCarOnPursuit, 0);
        giveOrderOf(app, other, 0, kOrderAtNode, 0, 0, u8(side), 0);
    }
    for (u32 i = 0; i32(i) < i32(at(app, pursuit + kPursuitCopCount)); ++i)
    {
        const u32 on = at(app, pursuit + i * 4 + kPursuitCops);
        if (on != 0)
        {
            put(app, on + kCarPursuit, 0);
            put(app, on + kCarChased, 0);
            put(app, on + kCarOrderFrom, 0);
            const u8 copFlags = byte(app, on + kCarCopFlags);
            put(app, on + kCarOnPursuit, 0);
            putByte(app, on + kCarCopFlags, copFlags & kCopFlagsDropped);
            setTimer(app, on, 1, 0);
            lowerRadioLevel(app, on);
            if (byte(app, on + kCarFlags) & kFlagPlayer)
            {
                resetDriver(app, on, false);
                sirenOff(app, at(app, on + kCarCopIndex));
            }
            else
                giveOrderOf(app, on, 0, kOrderAtNode, 0, 0, u8(at(app, on + kCarCopIndex) & 1), 0);
        }
        put(app, pursuit + i * 4 + kPursuitCops, 0);
    }
}

/* 0x401ff0: cop gives the car it stopped its ticket: the pursuit's count and worst speeding kept,
 * the cop's tally (+0x2cc, its time at the race's limit 0x6fd4b8) and fines (+0x2d0, the speeding
 * chopped), the car's tickets one more -- out of the race at [0x6fd4bc] (+0x2c4 4) -- its speeding
 * cleared, its next pursuit's wait (0x5521b4 by its tickets); both cars' marks of the stop
 * cleared, the spot off, the cops let go (releaseCopsOf) and the pursuit ended. */
void giveTicketOf(App* app, u32 cop)
{
    const u32 car = at(app, cop + kCarChased);
    const u32 pursuit = at(app, cop + kCarPursuit);
    putByte(app, car + kCarSide, byte(app, car + kCarSide) & kSideKeep);
    const u32 getaways = at(app, pursuit + kPursuitGetaways);
    put(app, pursuit + kPursuitGaveUp, 0);
    put(app, pursuit + kPursuitGetaways, getaways + 1);
    const i32 kept = i32(at(app, pursuit + kPursuitWorst));
    const Float worst = chop(app, f32(app, car + kCarSpeeding));
    const i32 speeding = fp::toInteger<s32>(worst);
    put(app, pursuit + kPursuitWorst, u32(kept > speeding ? kept : speeding));
    const u32 tally = at(app, cop + kCarTally) + 1;
    const u32 wins = gameSettings(app).pursuitWinCount;
    put(app, cop + kCarTally, tally);
    if (tally == wins)
        put(app, cop + kCarWonAt, at(app, kClock) - kWonTicks);
    const u32 tickets = at(app, car + kCarTickets);
    const Float fine = chop(app, f32(app, car + kCarSpeeding));
    put(app, car + kCarTickets, tickets + 1);
    put(app, cop + kCarFines, at(app, cop + kCarFines) + u32(fp::toInteger<s32>(fine)));
    const u32 out = gameSettings(app).pursuitOutCount;
    const u32 now = at(app, car + kCarTickets);
    put(app, car + kCarSpeeding, 0);
    if (!(i32(now) < i32(out)))
        put(app, car + kCarState, kOutOfPursuits);
    const u32 waitAt = at(app, car + kCarTickets) << 4;
    const u32 clock = at(app, kClock);
    const u32 wait = at(app, waitAt + kTicketWait);
    put(app, car + kCarStoppedBy, 0);
    put(app, car + kCarNextChase, clock + wait);
    put(app, cop + kCarStoppedBy, 0);
    putByte(app, car + 0x8a, 0);
    endPullOverOf(app, car);
    releaseCopsOf(app, cop);
    put(app, pursuit + kPursuitCopCount, 0);
    put(app, pursuit + kPursuitStoppedBy, 0);
    put(app, pursuit + kPursuitState, kNoPursuit);
}

/* 0x401fb0: whether cop is done with a stop: so without a pursuit or a target, not while the stop
 * lasts (+0x28); at its end the ticket (giveTicketOf) and so. */
bool stopOverOf(App* app, u32 cop)
{
    const u32 pursuit = at(app, cop + kCarPursuit);
    if (pursuit != 0 && at(app, cop + kCarChased) != 0)
    {
        if (i32(at(app, kClock)) <= i32(at(app, pursuit + kPursuitStopEnds)))
            return false;
        giveTicketOf(app, cop);
    }
    return true;
}

/* 0x401e40: cop at a car pulled over: of several cops on a player's car the nearest (0x4965b0,
 * under 10000) stops by it, the others drop off (dropCopOf) -- all of them once one has; the one
 * that stops (+0x710 bit 0x80) is counted (+0x50) and the first sets the stop's end (0xc0 ticks
 * for a player's cop, else the car's tickets' wait 0x5521b8), radios a player's car its ticket
 * (radioTicket), plans its spot (planPullOverOf), and the two cars are marked as stopped by each
 * other (+0x9a4). */
void copStopsByDone(App* app, u32 cop)
{
    const u32 pursuit = at(app, cop + kCarPursuit);
    u32 stopper = cop;
    const u32 count = at(app, pursuit + kPursuitCopCount);
    const u32 car = at(app, cop + kCarChased);
    if (i32(count) > 1 && (byte(app, cop + kCarFlags) & kFlagPlayer))
    {
        float nearest = floatOf(kFarBits);
        if (at(app, pursuit + kPursuitStoppedBy) != 0)
            stopper = 0;
        else
            for (u32 i = 0; i32(i) < i32(at(app, pursuit + kPursuitCopCount)); ++i)
            {
                const u32 other = at(app, pursuit + i * 4 + kPursuitCops);
                const Float apart = distanceSize(app, other + kCarPlace, car + kCarPlace);
                const float d = float(apart);
                if (compareBelow(Float(d), Float(nearest)))
                {
                    nearest = d;
                    stopper = at(app, pursuit + i * 4 + kPursuitCops);
                }
            }
    }
    if (cop != stopper)
    {
        dropCopOf(app, cop);
        return;
    }
    const u8 copFlags = byte(app, stopper + kCarCopFlags) | kCopStopping;
    putByte(app, stopper + kCarCopFlags, copFlags);
    putByte(app, stopper + kCarCopFlags, copFlags & ~kCopChasing);
    const u32 stoppedBy = at(app, pursuit + kPursuitStoppedBy) + 1;
    put(app, pursuit + kPursuitStoppedBy, stoppedBy);
    if (stoppedBy != 1)
        return;
    const u32 ends = byte(app, stopper + kCarFlags) & kFlagPlayer
                           ? at(app, kClock) + kPlayerCopStopTicks
                           : at(app, kClock) + at(app, (at(app, car + kCarTickets) << 4) + kTicketStop);
    put(app, pursuit + kPursuitStopEnds, ends);
    if ((byte(app, car + kCarFlags) & kFlagPlayer))
        radioTicket(app, stopper, car);
    planPullOverOf(app, car);
    put(app, car + kCarStoppedBy, stopper);
    put(app, stopper + kCarStoppedBy, car);
}

/* 0x402420: cop's wanted speed in a chase: a cop told to (+0x7d4 1) keeps by the gap -- behind its
 * target, the gap times 0x53608c; else the target's speed (+0x7c0) times one and the gap by
 * 0x536094; otherwise behind it, the target's speed times 0x53609c for the leader's car (0x56ef54)
 * or 0x5360a4 for another, and, slower than 0x5360ac and more than 7 nodes off, a timer (0x405fd0)
 * and -9.83; ahead of it, its top speed, or within 8 nodes and faster than the target the target's
 * speed and 0x5360bc and the difference by the gap.  The sign flipped as flipWantedSign says. */
void chaseSpeedOf(App* app, u32 cop)
{
    const u32 target = at(app, cop + kCarChased);
    if (target == 0)
        return;
    if (at(app, cop + kCarToldSpeed) == 1)
    {
        const Float byGap = Float(i32(at(app, kGap)));
        if (at(app, kBehind) != 0)
        {
            putFloat(app, cop + kCarWanted, float(fp::mul(byGap, Float(kToldBehind))));
        }
        else
        {
            const Float share = fp::mul(byGap, Float(kToldAhead));
            put(app, cop + kCarWanted, at(app, target + kCarSignedSpeed));
            putFloat(app, cop + kCarWanted, float(fp::mul(fp::add(share, 1.0), f32(app, cop + kCarWanted))));
        }
    }
    else if (at(app, kBehind) != 0)
    {
        const u32 share = target == at(app, kChaseLeader) ? kLeaderShare : kOtherShare;
        putFloat(app, cop + kCarWanted, float(fp::mul(f32(app, target + kCarSpeed), f64(app, share))));
        if (compareBelow(f32(app, cop + kCarSpeed), Float(kTimerSpeed)))
        {
            const i32 gap = i32(at(app, kGap));
            if ((gap > 0 ? gap : i32(neg(u32(gap)))) > kTimerGap)
            {
                setTimer(app, cop, 0, 0);
                put(app, cop + kCarWanted, kBrakeSpeedBits);
            }
        }
    }
    else
    {
        const float top = copTopSpeedOf(app, cop);
        const i32 gap = i32(at(app, kGap));
        bool keepTop = gap > kTopGap;
        if (!keepTop)
            keepTop = compareAbove(f32(app, at(app, cop + kCarChased) + kCarSpeed), Float(top));
        if (keepTop)
        {
            putFloat(app, cop + kCarWanted, top);
        }
        else
        {
            const u32 chased = at(app, cop + kCarChased);
            const Float over = fp::mul(fp::mul(fp::sub(Float(top), f32(app, chased + kCarSpeed)), Float(gap)),
                                       Float(kAheadByGap));
            putFloat(app, cop + kCarWanted, float(over));
            putFloat(app, cop + kCarWanted,
                     float(fp::add(fp::add(f32(app, chased + kCarSpeed), Float(kAheadOver)), f32(app, cop + kCarWanted))));
        }
    }
    flipWantedSign(app, cop);
}

/* 0x402750: cop's votes for a lane (0x56eed8.., 0x56ef2c..) in a chase: slower than 0x5360cc and
 * not told otherwise, marked (+0x711 bit 2); behind its target, 10 for the target's lane; level
 * with it, the mark; going the other way than the target, 70 against its lane; far ahead (more
 * than 5 nodes) or the target pulled over, 10 for its lane; else, by the target's lane against the
 * cop's, 10 and 30 for its own and the next. */
void votePursuitLaneOf(App* app, u32 cop)
{
    const auto vote = [&](u32 table, u32 amount) {
        const u32 at_ = at(app, kLaneVote) * 4 + table;
        put(app, at_, at(app, at_) + amount);
    };
    const u32 target = at(app, cop + kCarChased);
    if (target == 0)
        return;
    const u32 pursuit = at(app, cop + kCarPursuit);
    if (compareBelow(f32(app, target + kCarSpeed), Float(kSlowTarget)) && at(app, cop + kCarToldSpeed) == 0)
        putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) | kCopHolds);
    if (at(app, kBehind) != 0)
    {
        vote(kLaneFor, 0xa);
        return;
    }
    if (at(app, kGap) == 0)
    {
        putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) | kCopHolds);
        return;
    }
    const bool targetBack = compareAbove(0.0, f32(app, at(app, cop + kCarChased) + kCarSignedSpeed));
    const bool copBack = compareAbove(0.0, f32(app, cop + kCarSignedSpeed));
    if (copBack != targetBack)
    {
        vote(kLaneAgainst, 0x46);
        return;
    }
    if (i32(at(app, kGap)) > kFarAhead || at(app, pursuit + kPursuitState) == kPulledOver)
    {
        vote(kLaneFor, 0xa);
        return;
    }
    const auto add = [&](u32 slot, u32 amount) { return at(app, kLaneFor + slot * 4) + amount; };
    switch (at(app, kLaneVote))
    {
    case kLaneLeft:
    {
        const u32 next = add(1, 0x1e), own = add(0, 0xa);
        put(app, kLaneFor + 4, next);
        put(app, kLaneFor, own);
        break;
    }
    case kLaneSame:
    {
        const u32 own = add(1, 0xa), right = add(2, 0x1e), left = add(0, 0x1e);
        put(app, kLaneFor + 4, own);
        put(app, kLaneFor + 8, right);
        put(app, kLaneFor, left);
        break;
    }
    case kLaneRight:
    {
        const u32 own = add(2, 0xa), next = add(1, 0x1e);
        put(app, kLaneFor + 8, own);
        put(app, kLaneFor + 4, next);
        break;
    }
    default:
        break;
    }
}

/* 0x404840: racer's rivalry, each tick: between ticks 0x480 and 0x4c0, where the first car is
 * marked (+0x50d) in the last 3 nodes, it rams the first player's car for 50000 ticks; a racer
 * that rams counts its wait (+0x6e4) down, looks for its rival (0x40deb0) and, its rival near
 * (0x56ef3c, no more than one between, 0x56ef48) and itself slower by 0x536194 than it wants, its
 * wait over (0x40f050) -- its lane by the rival (0x40de50) unless +0x620 bit 8 -- against a
 * player's car now and then (the clock's 0xc0 bits) a cop chase's sound (snd::copChaseSet) of a
 * random kind of four. */
void rivalTickDone(App* app, u32 racer)
{
    const i32 now = i32(at(app, kClock));
    if (now > 0x480 && now < 0x4c0)
    {
        const u32 first = at(app, kFirstCar);
        if (byte(app, first + kCarMarked) != 0)
        {
            const i32 node = i32(at(app, first + kCarNode));
            if (i32(at(app, kNodeCount) - 3) < node && node < i32(at(app, kNodeCount)))
            {
                const u32 player = at(app, kPlayers);
                put(app, racer + kCarRamFor, kRamTicks);
                put(app, racer + kCarChased, player);
            }
        }
    }
    if ((byte(app, racer + kCarFlags) & kFlagRams) == 0)
        return;
    const u32 wait = at(app, racer + kCarRamFor);
    if (i32(wait) > 0)
        put(app, racer + kCarRamFor, wait - 1);
    aiplan::endHorn(app, racer);
    if (at(app, kRival) == 0 || i32(at(app, kRivalsBetween)) > 1)
        return;
    const bool belowZero = compareBelow(0.0, f32(app, racer + kCarWanted));
    const u32 wanted = belowZero ? at(app, racer + kCarWanted) : floatBits(float(-f32(app, racer + kCarWanted)));
    if (!compareBelow(fp::add(f32(app, racer + kCarSpeed), Float(kRivalSlower)), Float(floatOf(wanted))))
        return;
    const bool inReach = carInReachOf(app, racer, 0);
    if (inReach)
        return;
    if ((byte(app, racer + kCarInput) & kInputNoLane) == 0)
    {
        aiplan::soundHorn(app, racer);
    }
    if ((byte(app, at(app, kRival) + kCarFlags) & kFlagPlayer) == 0 || (byte(app, kClock) & 0xc0))
        return;
    // jmp [kind * 4 + 0x40482c]: 0x4049a6, 0x4049b7, 0x4049c8, 0x4049d9.
    const u32 kind = ((nextRandom(app) * 20) >> 16) & 3;
    static constexpr struct
    {
        u32 target;
        i32 chase, distance;
    } kSounds[] = {{3, 0x18, 8}, {3, 0x10, 5}, {2, 0x50, 8}, {1, 0x64, 8}};
    port::copChaseSetOf(app, racer, kSounds[kind].target, kSounds[kind].chase,
                                                   kSounds[kind].distance);
}

/* 0x404560: whether car's order is new (now taken) or was taken. */
bool takeNewOrder(App* app, u32 car)
{
    const u32 order = at(app, car + kCarOrder);
    if (byte(app, order + kOrderTaken) != 0)
        return false;
    putByte(app, order + kOrderTaken, 1);
    return true;
}

/* 0x404610: car's class's rule (0x552274 by its model's +0x30), 1 in place of 0 in the race's
 * modes 1 and 2 (0x6fd3b8). */
u32 classRuleOf(App* app, u32 car)
{
    const u32 kind = placeAt<u32>(app, at(app, car + kCarDriver) + kModelClass);
    const u32 race = gameSettings(app).raceType;
    const u32 rule = at(app, kind * kClassSize + kClassRule);
    return (race == 1 || race == 2) && rule == 0 ? 1 : rule;
}

/* 0x404690: racer's (not a player's) ramming rules, its record at 0x56ea70 + 0x14 by its place
 * (+0x1f0): 0.94, 0, and by its class's kind (0x55227c, the table at 0x40466c) the hits it takes
 * (0x6e/0x64/0x3c/0x14/15/0xa), the ticks it waits after them (0x40..0xc0) and its level (5, 4, 3,
 * 1), one less in the race's mode of 0x6fd4f0 1.  Its place read again for each record's word, as
 * the code does. */
void setRammingRulesOf(App* app, u32 racer)
{
    if (byte(app, racer + kCarFlags) & kFlagPlayer)
        return;
    const auto record = [&] { return at(app, racer + kCarPlaceInRace) * kRammingSize + kRamming; };
    put(app, record(), kRamGrip);
    put(app, record() + 4, 0);
    put(app, record() + 8, 0xf);
    put(app, record() + 0xc, 0x3c);
    const u32 kind = at(app, placeAt<u32>(app, at(app, racer + kCarDriver) + kModelClass) * kClassSize + kClassKind);
    u32 hits = 0xf, wait = 0, level = 0;
    // jmp [kind * 4 + 0x40466c]: 0x404734, 0x404745, 0x404756, 0x404767, 0x404778, 0x404784.
    switch (kind > 5 ? 2 : kind)
    {
    case 0: wait = 0x40; level = 5; hits = 0x6e; break;
    case 1: wait = 0x60; level = 4; hits = 0x64; break;
    case 2: wait = 0x60; level = 3; hits = 0x3c; break;
    case 3: wait = 0x80; level = 1; hits = 0x14; break;
    case 4: wait = 0x80; level = 1; break;
    default: wait = 0xc0; level = 1; hits = 0xa; break;
    }
    put(app, record() + 8, hits);
    put(app, record() + 0xc, wait);
    if (gameSettings(app).seriesRace == 1)
        level -= 1;
    put(app, record() + 0x10, level);
}

/* 0x4047f0, 0x404810: a value of the class of the model (+0x30): the table's at 0x55226c, at
 * 0x552280. */
u32 classValueOf(App* app, u32 model)
{
    return at(app, placeAt<u32>(app, model + kModelClass) * kClassSize + kClassValue);
}

u32 classValueTooOf(App* app, u32 model)
{
    return at(app, placeAt<u32>(app, model + kModelClass) * kClassSize + kClassValueToo);
}

/* 1, whatever it is asked. */
u32 alwaysOneOf(App* app)
{
    (void)app;
    return 1;
}

/* 0x402c80: whether car goes backwards (+0x10c below 0) on the ground (+0x164 0): 0 over its
 * speed, so not for a NaN, as jbe after fcomp has it. */
bool isReversing(App* app, u32 car)
{
    return Float(0.0) > f32(app, car + kCarForward) && word(app, car + kCarAirborne) == 0;
}

/* 0x4028e0: car onto the side of the road toward node (+0x621 bit 0x10 set where the node is
 * behind it).  The gap. */
i32 sideTowardNodeOf(App* app, u32 car, u32 node)
{
    const i32 gap = nodeGap(app, node, at(app, car + kCarNode));
    if (gap >= 0)
        putByte(app, car + kCarSide, byte(app, car + kCarSide) & ~kSideOther);
    else
        putByte(app, car + kCarSide, byte(app, car + kCarSide) | kSideOther);
    return gap;
}

/* 0x403000: car onto the side of the road toward its order's node.  The gap. */
i32 sideOfOrderOf(App* app, u32 car)
{
    return sideTowardNodeOf(app, car, orderNode(app, car));
}

/* 0x40f000: whether car at `node` is at node `at` with the second word `word2` (0x40f000). */
u32 atNode(App* app, u32 node, u32 target, u32 word2)
{
    const bool there = aiplan::nodeInRun(app, node, target, word2);
    return there ? 1u : 0u;
}

/* 0x402fd0: whether car is at its order's node (0x40f000, the order's node and second word). */
u32 atOrderNodeOf(App* app, u32 car)
{
    const u32 word2 = orderWord(app, car);
    return atNode(app, at(app, car + kCarNode), orderNode(app, car), word2);
}

/* 0x404b90: racer slowed for its class (its wanted speed by 0x5361a4): touched by a car (+0x16c)
 * -- in the race mode of 0x6fd4f0 1 hard enough (15, as bits) -- either the hit's force over
 * 0x53619c (chopped), or its class's rule 0 (classRuleOf) and now and then (the clock's bits 5..7
 * 0).  Whether it was. */
bool slowForClassOf(App* app, u32 car)
{
    i32 slowed = 0;
    if (at(app, car + kCarHit) == 0
        || (gameSettings(app).seriesRace == 1 && i32(at(app, car + kCarHitForce)) < i32(kHardHitBits)))
        return false;
    if (compareAbove(f32(app, car + kCarHitForce), Float(kHitForce)))
    {
        const Float force = chop(app, f32(app, car + kCarHitForce));
        slowed = fp::toInteger<s32>(force);
    }
    if (classRuleOf(app, car) == 0)
        slowed |= ((i32(at(app, kClock)) >> 5) & 7) == 0 ? 1 : 0;
    if (slowed == 0)
        return false;
    putFloat(app, car + kCarWanted, float(fp::mul(f32(app, car + kCarWanted), Float(kClassSlowing))));
    return true;
}

/* 0x404c50: the catch-up speed (0x56ebb0): 20.12 while fewer players (0x6fd518) than 0x6fd520,
 * else 11.18. */
void setCatchUpSpeed(App* app)
{
    const u32 humans = gameSettings(app).humanCount;
    put(app, kCatchUpSpeed, i32(humans) < i32(gameSettings(app).opponentCount) ? kCatchUpFastBits : kCatchUpSlowBits);
}

/* 0x404c80: the leader among the players' cars (0x5efa48, [0x5efda4]), asked by the last of them
 * (+0x1f4): the one of the most laps (+8; a finished one's 1) to 0x56ebb8; then by the other
 * racers (0x5efb88, [0x5efd94]) how many have more laps -- 0x56ebb4 1 some, 2 all, 0 none. */
void findLeaderOf(App* app, u32 car)
{
    const u32 others = at(app, kOtherCount);
    i32 most = 0;
    if (at(app, kPlayerCount) - 1 == at(app, car + kCarPlayerIndex))
        for (u32 i = 0; i32(i) < i32(at(app, kPlayerCount)); ++i)
        {
            const u32 player = at(app, i * 4 + kPlayers);
            if (byte(app, player + kCarFlags) & kFlagFinished)
                put(app, player + kCarLaps, 1);
            const i32 laps = i32(at(app, player + kCarLaps));
            if (!(most > laps))
            {
                most = laps;
                put(app, kLeader, player);
            }
        }
    u32 behind = 0;
    if (others != 0)
    {
        u32 more = 0;
        for (u32 i = 0; i32(i) < i32(others); ++i)
            if (most < i32(at(app, at(app, i * 4 + kOthers) + kCarLaps)))
            {
                behind = 1;
                more += 1;
            }
        if (more == others)
            behind = 2;
    }
    put(app, kOtherCount, others);
    put(app, kLeaderBehind, behind);
}

/* 0x403910: cop's word on the radio that its target has stopped (0x40bc30), once for the pursuit
 * (+0x54 bit 8). */
void radioStoppedOf(App* app, u32 cop)
{
    if (byte(app, at(app, at(app, cop + kCarChased) + kCarPursuit) + kPursuitCalls) & kPursuitStoppedCall)
        return;
    pursuit::radioHelpOf(app, cop);
    const u32 pursuit = at(app, at(app, cop + kCarChased) + kCarPursuit);
    putByte(app, pursuit + kPursuitCalls, byte(app, pursuit + kPursuitCalls) | kPursuitStoppedCall);
}

/* 0x403950: cop's word on the radio that it stopped (0x40bba0), once (+0x711 bit 0x10). */
void radioStopOf(App* app, u32 cop)
{
    if (byte(app, cop + kCarCopKind) & kCopToldStop)
        return;
    pursuit::radioSpikesOf(app, cop);
    putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) | kCopToldStop);
}

/* 0x403870: the cops spread round the track at the race's start: each its order of kind 2 at a
 * node a share of the track on from the last, less a random quarter of it, the side by its
 * index. */
void spreadCopsOf(App* app)
{
    const i32 share = i32(at(app, kNodeCount)) / i32(at(app, kCopCount) + 1);
    u32 node = 0;
    for (u32 i = 0; i32(i) < i32(at(app, kCopCount)); ++i)
    {
        const u32 r = nextRandom(app);
        node += u32(share) - (imul(r, u32(share >> 2)) >> 16);
        giveOrderOf(app, at(app, i * 4 + kCops), 0, kOrderAtNode, u16(node), 5, u8(i & 1), 0);
    }
}

/* 0x403970: the race's pursuits cleared (0x56e410, 16 of 0x60 bytes) and each racer given its
 * own; the cops spread (spreadCopsOf). */
void initPursuitsOf(App* app)
{
    clearBytes(app, kPursuits, 0, kPursuitsBytes);
    for (u32 i = 0; i32(i) < i32(at(app, kRacerCount)); ++i)
        put(app, at(app, i * 4 + kRacers) + kCarPursuit, kPursuits + i * kPursuitSize);
    spreadCopsOf(app);
}

/* 0x403270: car on patrol: steered at its target (0x40dd60), its wanted speed by `factor` and
 * `offset` (setWantedSpeedOf), clear of the others (0x40bff0), its lanes (0x40ddb0), steered
 * (0x40de30). */
void drivePatrolOf(App* app, u32 car, float factor, float offset)
{
    steerAtTarget(app, car);
    setWantedSpeedOf(app, car, factor, offset);
    pursuit::followChasedCar(app, car);
    chooseLanes(app, car);
    frontend::simopponents::laneSteer(app, car);
}

/* 0x402a00: cop put at its order's node (the first of them free, 0x405c80, 20 nodes on each time,
 * 0x40e160): its sideways place (+0x7b4) a random share of the side's lanes (the node's +0x13)
 * and width (+0x1b right, +0x17 left, by 0x5360dc and 0x5360e4) -- the side the order (0x56f230,
 * 0x56f228) and the car's say -- plus 1; the patrol's speed (setWantedSpeedOf 1.19, 0) its speed
 * too, the chase off (0x40cd80), a random radio level 0..2. */
void placeCopOf(App* app, u32 cop)
{
    u32 node = orderNode(app, cop);
    for (;;)
    {
        put(app, cop + kCarNode, node);
        const u32 blocked = nodeBlocked(app, node);
        if (blocked == 0)
            break;
        const u32 next = nodeOn(app, cop, kNodeStride);
        node = next;
    }
    if (at(app, kSideOrderSet) != 0)
        putByte(app, cop + kCarSide, byte(app, cop + kCarSide) & ~kSideOther);
    const u32 backwards = gameSettings(app).backwards;
    bool right = (((byte(app, cop + kCarSide) & kSideOther) == 0 ? 1u : 0u) ^ backwards) != 0 && at(app, kSideOrder) == 1;
    if (!right)
        right = (((byte(app, cop + kCarSide) & kSideOther) != 0 ? 1u : 0u) ^ backwards) != 0
                && at(app, kSideOrder) == 0xffffffff;
    const u32 record = at(app, kNodes) + node * kNodeSize;
    Float sideways;
    if (right)
    {
        const Float width = fp::mul(Float(i32(u32(byte(app, record + kNodeRightWidth)) << 15)), Float(kWidthScale));
        const u32 r = nextRandom(app);
        const u32 lanes = byte(app, record + kNodeLanes) & 0xf;
        const u32 share = (imul(lanes, r) >> 16) + 1;
        sideways = fp::sub(fp::mul(Float(i32(share)), width), fp::mul(width, Float(kLaneShare)));
    }
    else
    {
        const Float width = fp::mul(Float(i32(u32(byte(app, record + kNodeLeftWidth)) << 15)), Float(kWidthScale));
        const u32 r = nextRandom(app);
        const u32 lanes = (byte(app, record + kNodeLanes) >> 4) & 0xf;
        const u32 share = (imul(r, lanes) >> 16) + 1;
        sideways = fp::add(fp::mul(-width, Float(i32(share))), fp::mul(width, Float(kLaneShare)));
    }
    putFloat(app, cop + kCarSideways, float(sideways));
    put(app, cop + kCarLaneOffset, kOneBits);
    putFloat(app, cop + kCarSideways, float(fp::add(f32(app, cop + kCarLaneOffset), f32(app, cop + kCarSideways))));
    setWantedSpeedOf(app, cop, floatOf(kPatrolFactorBits), 0.0f);
    put(app, cop + kCarSignedSpeed, at(app, cop + kCarWanted));
    const u32 speed = compareBelow(0.0, f32(app, cop + kCarSignedSpeed))
                            ? at(app, cop + kCarSignedSpeed)
                            : floatBits(float(-f32(app, cop + kCarSignedSpeed)));
    put(app, cop + kCarSpeed, speed);
    const u8 copFlags = byte(app, cop + kCarCopFlags);
    put(app, cop + kCarChased, 0);
    putByte(app, cop + kCarCopFlags, copFlags & ~kCopChasing);
    put(app, cop + kCarOnPursuit, 0);
    aiplan::putOnTrack(app, cop);
    put(app, cop + kCarRadioLevel, (nextRandom(app) * 3) >> 16);
}

/* 0x4029c0: cop placed at the race's start: its side cleared, the last player's car of the race
 * (0x5efcc8, [0x5efd9c] of them) its watch (+0x6d8), then placeCopOf. */
void placeCopAtStartOf(App* app, u32 cop)
{
    putByte(app, cop + kCarSide, byte(app, cop + kCarSide) & ~kSideOther);
    for (u32 i = at(app, kRaceCarCount) - 1; i32(i) >= 0; --i)
    {
        const u32 car = at(app, i * 4 + kRaceCars);
        if (byte(app, car + kCarFlags) & kFlagPlayer)
        {
            put(app, cop + kCarWatched, car);
            break;
        }
    }
    placeCopOf(app, cop);
}

/* 0x402910: cop going the other way than the car it chases (both faster than 0x5360d4): onto the
 * car's side once it is 12 nodes past it. */
void keepSideOfTargetOf(App* app, u32 cop)
{
    const u32 target = at(app, cop + kCarChased);
    if (target == 0)
        return;
    if (compareBelow(f32(app, target + kCarSpeed), Float(kOncomingSpeed)))
        return;
    const bool targetBack = compareAbove(0.0, f32(app, at(app, cop + kCarChased) + kCarSignedSpeed));
    const bool copBack = compareAbove(0.0, f32(app, cop + kCarSignedSpeed));
    if (copBack == targetBack)
        return;
    const i32 gap =
        nodeGap(app, at(app, cop + kCarNode), at(app, at(app, cop + kCarChased) + kCarNode));
    const i32 along = alongTrack(app, gap);
    if (at(app, kSide) != 0)
    {
        if (along < kSideSwitchGap)
            putByte(app, cop + kCarSide, byte(app, cop + kCarSide) & ~kSideOther);
    }
    else if (along > -kSideSwitchGap)
        putByte(app, cop + kCarSide, byte(app, cop + kCarSide) | kSideOther);
}

/* 0x403f80: how many more cops racer wants (0 for none), cop asking (0 none): none for a racer
 * out of the race; all of them for the car the cop was set on; for one that never got away and is
 * not over its node's speed by 0x536104 nor speeding past 2 (as bits), none; else up to a third of
 * the cops (at least 1) -- all but one of them for a player's car -- less those on it. */
u32 copsWantedOf(App* app, u32 cop, u32 racer)
{
    i32 third = i32(at(app, kCopCount)) / 3;
    if (!(third > 1))
        third = 1;
    i32 allButOne = i32(at(app, kCopCount) - 1);
    if (!(allButOne > 1))
        allButOne = 1;
    const bool player = (at(app, racer + kCarFlags) & kFlagPlayer) != 0;
    if (at(app, racer + kCarState) == kOutOfPursuits)
        return 0;
    const u32 pursuit = at(app, racer + kCarPursuit);
    if (cop != 0 && racer == at(app, cop + kCarOrderFrom))
        return at(app, kCopCount);
    if (at(app, pursuit + kPursuitGaveUp) == 0)
    {
        const Float speed = nodeSpeed(app, at(app, racer + kCarNode));
        const Float limit = fp::add(speed, f64(app, kCopsWantedOver));
        if (!compareAbove(f32(app, racer + kCarSpeed), limit)
            && !(i32(at(app, racer + kCarSpeeding)) > i32(kSpeedingBitsWanted)))
            return 0;
    }
    const u32 more = u32(player ? allButOne : third) - at(app, pursuit + kPursuitCopCount);
    return i32(more) > 0 ? more : 0;
}

/* 0x402cb0: cop (not a player's) hit by racer: if the racer is no slower than 0x5360ec of the cop
 * (or the cop near still) and may be chased, a cop on another player's car -- not one with its
 * target pulled over that is parked (+0x70c 6) or alone -- gives that one up for this one; a free
 * cop takes it on where it wants to (copsWantedOf); each with its radio level up and
 * joinPursuitOf kind 1. */
void copHitByCarOf(App* app, u32 cop, u32 racer)
{
    if ((byte(app, racer + kCarFlags) & kFlagRacer) == 0 || (byte(app, cop + kCarFlags) & kFlagPlayer))
        return;
    if (!compareAbove(1.0, f32(app, cop + kCarSpeed))
        && !compareAbove(fp::div(f32(app, racer + kCarSpeed), f32(app, cop + kCarSpeed)), Float(kHitRatio)))
        return;
    if (i32(at(app, kClock)) <= i32(at(app, racer + kCarNextChase)))
        return;
    if (at(app, cop + kCarChased) != 0)
    {
        const u32 pursuit = at(app, cop + kCarPursuit);
        if (at(app, pursuit + kPursuitState) == kPulledOver
            && (at(app, cop + kCarDriverStep) == kParkedStep || at(app, pursuit + kPursuitCopCount) == 0))
            return;
        if (racer == at(app, cop + kCarChased) || (byte(app, racer + kCarFlags) & kFlagPlayer) == 0)
            return;
        giveUpPursuitOf(app, cop);
        raiseRadioLevel(app, cop);
        joinPursuitOf(app, kJoinHit, cop, racer, 0.0f);
        return;
    }
    const u32 wanted = copsWantedOf(app, cop, racer);
    if (wanted == 0)
        return;
    raiseRadioLevel(app, cop);
    joinPursuitOf(app, kJoinHit, cop, racer, 0.0f);
}

/* A node's record, its lanes to the left (the high nibble of +0x13) and to the right (the low). */
u32 nodeRecord(App* app, u32 node) { return at(app, kNodes) + node * kNodeSize; }
i32 lanesLeft(App* app, u32 record) { return i32((byte(app, record + kNodeLanes) >> 4) & 0xf); }
i32 lanesRight(App* app, u32 record) { return i32(byte(app, record + kNodeLanes) & 0xf); }

/* 0x402d90: car's lane votes against the road's edge: 100 against (0x56eeb8) a lane off the
 * node's lanes; else 100 for the lane to the left (0x56eeb4, a lane below 7) or the right
 * (0x56eebc). */
void voteRoadLaneOf(App* app, u32 car)
{
    const u32 record = nodeRecord(app, at(app, car + kCarNode));
    const i32 lane = i32(at(app, car + kCarLane));
    const bool off = 6 - lanesLeft(app, record) > lane || !(lanesRight(app, record) + 7 >= lane);
    const u32 vote = off ? kVoteOff : lane < 7 ? kVoteLeft : kVoteRight;
    put(app, vote, at(app, vote) + kVote);
}

/* 0x402f70: whether car's lane is off its node's lanes. */
bool laneOffRoadOf(App* app, u32 car)
{
    const u32 record = nodeRecord(app, at(app, car + kCarNode));
    const i32 lane = i32(at(app, car + kCarLane));
    return 7 - lanesLeft(app, record) > lane || lanesRight(app, record) + 6 < lane;
}

/* 0x403180: cop parks at its roadblock, unless a racer is within 0x5360f4: put down there
 * (0x4a0980), turned across the road (a quarter or three quarters of a turn by the order's +7,
 * ea::yRotation into a matrix of its own, the orientation by it with 0x4e0280), settled (0x4a2690),
 * its wanted speed 0, its mark of the roadblock (+0x621 bit 8) off, stopped (0x40ce70). */
void parkCopOf(App* app, u32 cop)
{
    float turn[9];
    for (u32 i = 0; i32(i) < i32(at(app, kRacerCount)); ++i)
    {
        const Float apart = distanceSize(app, cop + kCarPlace, at(app, i * 4 + kRacers) + kCarPlace);
        if (compareBelow(Float(float(apart)), Float(kParkReach)))
            return;
    }
    port::conv::frameFromRoad(app, cop, u32(gameSettings(app).backwards));
    const u32 angle = byte(app, at(app, cop + kCarOrder) + kOrderFlag) != 0 ? kQuarterTurnBits : kThreeQuartersBits;
    yRotation(app, turn, angle);
    vertices::vec::multiply(vertices::vec::floats(app, cop + kCarOrientation), turn,
                            vertices::vec::floats(app, cop + kCarOrientation));
    frontend::simroad::settle(app, cop);
    const u8 side = byte(app, cop + kCarSide);
    put(app, cop + kCarWanted, 0);
    putByte(app, cop + kCarSide, side & ~kSideRoadblock);
    stopCar(app, cop);
}

/* 0x403d30: cop at its roadblock with its siren off: the siren on (0x4c9dd0: its index, its node,
 * lane 6 or 7, the clock), the roadblock's side on the radio (0x40b9c0: a side 0..2 by the
 * index's two low bits, mirrored with the lane where the track runs backwards), its count of them
 * (+0x710's low nibble) one up to 15, its mark of passing off. */
void roadblockSirenOf(App* app, u32 cop)
{
    if (at(app, at(app, cop + kCarCopIndex) * kSirenSize + kSirens) != 0)
        return;
    const u32 index = at(app, cop + kCarCopIndex);
    u32 lane = index & 1 ? 6 : 7, side = index & 1 ? 0 : 2;
    if (index & 2)
        side = 1;
    if (gameSettings(app).backwards != 0)
    {
        side = 2 - side;
        lane = 0xe - lane;
    }
    frontend::simviews::sirenOn(app, at(app, cop + kCarCopIndex), at(app, cop + kCarNode), lane, at(app, kClock));
    pursuit::radioStoppedOf(app, cop, side);
    if (i32(at(app, cop + kCarCopFlags) & 0xf) < 0xf)
        put(app, cop + kCarCopFlags, at(app, cop + kCarCopFlags) + 1);
    putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) & ~kCopPassed);
}

/* The new order of kind 2 by cop's index a watch ends with. */
void orderAfterWatch(App* app, u32 cop)
{
    giveOrderOf(app, cop, 0, kOrderAtNode, 0, 0, u8(at(app, cop + kCarCopIndex) & 1), 0);
}

/* 0x403df0: cop at a roadblock watches the car it is set for (+0x730) against the siren's node
 * (+0x34 of its siren's record): within 30 nodes past it, the radio's word that the car passed
 * (0x40bca0, once, +0x711 bit 0x20); 50 nodes past it (but not a quarter of the track), the siren
 * off, the roadblock done (the pursuit's roadblock car cleared) and a new order of kind 2 by its
 * index. */
void watchRoadblockOf(App* app, u32 cop)
{
    const u32 index = at(app, cop + kCarCopIndex);
    const u32 carNode = at(app, at(app, cop + kCarOrderFrom) + kCarNode);
    const i32 gap = nodeGap(app, at(app, index * kSirenSize + kSirens + kSirenNode), carNode);
    const i32 along = alongTrack(app, gap);
    if (along < 0 && along > kPassedGap)
    {
        const u8 copKind = byte(app, cop + kCarCopKind);
        if ((copKind & kCopPassed) == 0)
        {
            putByte(app, cop + kCarCopKind, copKind | kCopPassed);
            pursuit::radioResumeOf(app, cop);
        }
    }
    if (along > kDoneGap)
        return;
    const i32 quarter = -(i32(at(app, kNodeCount)) / 4);
    if (along < quarter)
        return;
    sirenOff(app, index);
    const u8 copKind = byte(app, cop + kCarCopKind);
    const u32 car = at(app, cop + kCarOrderFrom);
    putByte(app, cop + kCarCopKind, copKind & ~kCopRoadblock);
    if (car != 0)
    {
        const u32 pursuit = at(app, car + kCarPursuit);
        if (cop == at(app, pursuit + kPursuitRoadblock))
            put(app, pursuit + kPursuitRoadblock, 0);
    }
    orderAfterWatch(app, cop);
}

/* 0x403ed0: cop waiting as a second car watches its car (+0x730): 5 nodes past it (but not a
 * quarter of the track), its wait over -- within 20 nodes, parked (step 10), the radio's word that
 * it missed (0x40bd00) -- and a new order of kind 2 by its index. */
void watchSecondCarOf(App* app, u32 cop)
{
    const u32 car = at(app, cop + kCarOrderFrom);
    const i32 gap = nodeGap(app, at(app, cop + kCarNode), at(app, car + kCarNode));
    const i32 along = alongTrack(app, gap);
    if (along > kBehindGap)
        return;
    const i32 quarter = -(i32(at(app, kNodeCount)) / 4);
    if (along < quarter)
        return;
    if (along < 0 && along > kMissedGap && at(app, cop + kCarDriverStep) == kWaitingStep)
        pursuit::radioAbortOf(app, cop);
    putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) & ~kCopSent);
    putByte(app, cop + kCarSide, byte(app, cop + kCarSide) & ~kSideRoadblock);
    orderAfterWatch(app, cop);
}

/* 0x404340: cop sent to cut off car: an order of kind 3 at the node midway between them, wrapped
 * round the track, 8 and flag 0. */
void sendCopAheadOf(App* app, u32 cop, u32 car)
{
    const u32 copNode = at(app, cop + kCarNode);
    const i32 gap = nodeGap(app, at(app, car + kCarNode), copNode);
    const i32 half = (gap - (gap >> 31)) >> 1;
    u32 node = u32(half) + copNode;
    if (half >= 0)
    {
        const u32 count = at(app, kNodeCount);
        if (i32(node) >= i32(count))
            node -= count;
    }
    else if (i32(node) < 0)
        node += at(app, kNodeCount);
    giveOrderOf(app, cop, car, kOrderCutOff, u16(node), 8, 0, 0);
}

/* 0x402e10: cop looks for a speeder: of the racers that may be chased and are in the race, within
 * 15 nodes, each's speeding noted (noteSpeedingOf), the one the most cops are wanted for
 * (copsWantedOf); the cop joins its pursuit (joinPursuitOf kind 0) right away where its siren is
 * off and it was not told to wait (+0x711 bit 4) -- else unless it has waited less than 0x3c0
 * ticks (+0x72c) and the car is its order's, within 5 nodes, and has not been 0x100 ticks there
 * (+0x728).  No one found, both waits off. */
void spotSpeederOf(App* app, u32 cop)
{
    const u32 copNode = at(app, cop + kCarNode);
    i32 most = 0;
    i32 speederGap = 0;
    u32 speeder = 0;
    for (u32 i = 0; i32(i) < i32(at(app, kRacerCount)); ++i)
    {
        const u32 racer = at(app, i * 4 + kRacers);
        if (i32(at(app, kClock)) <= i32(at(app, racer + kCarNextChase)))
            continue;
        if ((byte(app, racer + kCarFlags) & kFlagRacer) && at(app, racer + kCarState) == kOutOfRace)
            continue;
        if ((byte(app, racer + kCarFlags) & kFlagRacer) && at(app, racer + kCarState) == kOutOfPursuits)
            continue;
        const i32 gap = nodeGap(app, at(app, racer + kCarNode), copNode);
        const i32 size = gap > 0 ? gap : i32(neg(u32(gap)));
        if (size > kSpotReach)
            continue;
        noteSpeedingOf(app, racer);
        const u32 wanted = copsWantedOf(app, cop, racer);
        if (i32(wanted) <= most)
            continue;
        most = i32(wanted);
        speeder = racer;
        speederGap = gap;
    }
    if (speeder == 0)
    {
        put(app, cop + kCarWaitedAt, 0);
        put(app, cop + kCarWaitedFrom, 0);
        return;
    }
    const u32 index = at(app, cop + kCarCopIndex);
    if (at(app, index * kSirenSize + kSirens) != 0 || (byte(app, cop + kCarCopKind) & kCopSent))
    {
        if (at(app, cop + kCarWaitedFrom) == 0)
            put(app, cop + kCarWaitedFrom, at(app, kClock));
        if (!(i32(at(app, kClock) - at(app, cop + kCarWaitedFrom)) > kTimeToJoin))
        {
            if (speeder != at(app, cop + kCarOrderFrom))
                return;
            if ((speederGap > 0 ? speederGap : i32(neg(u32(speederGap)))) >= kOrderReach)
                return;
            if (at(app, cop + kCarWaitedAt) == 0)
                put(app, cop + kCarWaitedAt, at(app, kClock));
            if (!(i32(at(app, kClock) - at(app, cop + kCarWaitedAt)) > kTimeAtOrder))
                return;
        }
    }
    joinPursuitOf(app, kJoinSighted, cop, speeder, 0.0f);
}

/* 0x4039c0: cop calls in a roadblock, unless the race has no cops of its own (0x6fd51c), it chases
 * no one, the pursuit has one, or the pursuit is not yet hot enough (cops, getaways, tickets and
 * time over 4): the first time only the radio call at 0x40b910 , +0x54 bit 2, the caller +0x5c);
 * then the free cop (not a player's, no order) ahead of the target more than 50 nodes and least
 * far (under three quarters of the track) gets the order (kind 0 with 3, 6 nodes before it) and is
 * the roadblock.  Whether it got one. */
bool callRoadblockOf(App* app, u32 cop)
{
    i32 nearest = i32(at(app, kNodeCount) * 3) / 4;
    u32 roadblock = 0;
    if (gameSettings(app).copCount != 0)
        return false;
    const u32 target = at(app, cop + kCarChased);
    if (target == 0)
        return false;
    const u32 pursuit = at(app, cop + kCarPursuit);
    if (at(app, pursuit + kPursuitRoadblock) != 0)
        return false;
    const u32 heat = at(app, pursuit + kPursuitGaveUp) + (at(app, pursuit + kPursuitCopCount) - 1)
                       + (at(app, target + kCarTickets) - 2)
                       + u32(i32(at(app, kClock) - at(app, pursuit + kPursuitStarted)) >> 11);
    if (i32(heat) < kRoadblockHeat)
        return false;
    if ((byte(app, pursuit + kPursuitCalls) & kPursuitRoadblockCall) == 0)
    {
        pursuit::radioArrestOf(app, cop);
        const u32 own = at(app, cop + kCarPursuit);
        putByte(app, own + kPursuitCalls, byte(app, own + kPursuitCalls) | kPursuitRoadblockCall);
        put(app, pursuit + kPursuitCaller, cop);
        return false;
    }
    const u32 targetNode = at(app, target + kCarNode);
    for (u32 i = 0; i32(i) < i32(at(app, kCopCount)); ++i)
    {
        const u32 other = at(app, i * 4 + kCops);
        if ((byte(app, other + kCarFlags) & kFlagPlayer) || at(app, other + kCarChased) != 0
            || (byte(app, other + kCarCopKind) & kCopRoadblock))
            continue;
        const u32 ahead = alongTrack(app, i32(at(app, other + kCarNode) - targetNode));
        if (i32(ahead) <= kRoadblockAhead || i32(ahead) >= nearest)
            continue;
        roadblock = other;
        nearest = i32(ahead);
    }
    if (roadblock == 0)
        return false;
    u32 node = at(app, roadblock + kCarNode) - kRoadblockBefore;
    if (i32(node) < 0)
        node += at(app, kNodeCount);
    putByte(app, roadblock + kCarCopKind, byte(app, roadblock + kCarCopKind) & ~kCopSent);
    giveOrderOf(app, roadblock, at(app, cop + kCarChased), 0, u16(node), 3, 0, 0);
    putByte(app, roadblock + kCarCopKind, byte(app, roadblock + kCarCopKind) | kCopRoadblock);
    put(app, pursuit + kPursuitRoadblock, roadblock);
    return true;
}

i32 sideOfOrderOf(App* app, u32 car);
u32 atOrderNodeOf(App* app, u32 car);

/* 0x4025c0: cop after the car it chases: too far behind (more than the car's tickets allow,
 * 0x5521ac or for a fast cop 0x5521b0) or the car out of the race, it gives up (giveUpPursuitOf),
 * a timer (0x405fd0), its side flipped and the patrol's speed (setWantedSpeedOf 1.19, 0); pulled
 * over or within 15 nodes, the chase's speed (chaseSpeedOf); ahead of the car, onto the car's side
 * and the patrol's speed; otherwise its top speed and a timer -- at night (0x6fd4c8) 0x5360c4 of
 * it for a player's car not braking (+0x660). */
void pursueTargetOf(App* app, u32 cop)
{
    const auto patrol = [&] { return setWantedSpeedOf(app, cop, floatOf(kPatrolFactorBits), 0.0f); };
    const u32 target = at(app, cop + kCarChased);
    if (target == 0)
        return patrol();
    const i32 signedGap = i32(at(app, kGap));
    const u32 gap = signedGap > 0 ? u32(signedGap) : neg(u32(signedGap));
    const u32 pursuit = at(app, cop + kCarPursuit);
    bool giveUp = (byte(app, target + kCarFlags) & kFlagRacer) && at(app, target + kCarState) == kOutOfRace;
    if (!giveUp)
    {
        const u32 table = byte(app, cop + kCarCopKind) & kCopFast ? kFastGiveUpGap : kGiveUpGap;
        giveUp = gap > at(app, (at(app, target + kCarTickets) << 4) + table);
    }
    if (giveUp)
    {
        giveUpPursuitOf(app, cop);
        setTimer(app, cop, 1, 0);
        putByte(app, cop + kCarSide, byte(app, cop + kCarSide) | kSideOther);
        return patrol();
    }
    if (at(app, pursuit + kPursuitState) == kPulledOver || !(i32(gap) > kChaseGap))
    {
        chaseSpeedOf(app, cop);
        return;
    }
    if (at(app, kBehind) != 0)
    {
        if (at(app, kSide) != 0)
            putByte(app, cop + kCarSide, byte(app, cop + kCarSide) | kSideOther);
        else
            putByte(app, cop + kCarSide, byte(app, cop + kCarSide) & ~kSideOther);
        return patrol();
    }
    putFloat(app, cop + kCarWanted, copTopSpeedOf(app, cop));
    setTimer(app, cop, 1, 0);
    flipWantedSign(app, cop);
    if (gameSettings(app).night == 0)
        return;
    const u32 chased = at(app, cop + kCarChased);
    if ((byte(app, chased + kCarFlags) & kFlagPlayer) == 0 || at(app, chased + kCarBraking) != 0)
        return;
    putFloat(app, cop + kCarWanted, float(fp::mul(f32(app, cop + kCarWanted), Float(kNightShare))));
}

/* 0x403030: cop takes its order, by the table at 0x403018: 0 to its node (step 3 there, else on
 * toward it, step 1); 1 step 2; 3 a roadblock at its node (step 7, the roadblock's radio
 * 0x40b7f0); 4 to its node for a second car (step 8; 10 once there); any other its side by the
 * order's (+6), step 1. */
void takeOrderOf(App* app, u32 cop)
{
    const u32 order = at(app, cop + kCarOrder);
    const auto mark = [&](u32 step) {
        put(app, cop + kCarOnPursuit, 1);
        const u8 copFlags = byte(app, cop + kCarCopFlags);
        put(app, cop + kCarDriverStep, step);
        putByte(app, cop + kCarCopFlags, copFlags | kCopChasing);
    };
    // jmp [kind * 4 + 0x403018]: 0x403075, 0x4030a9, 0x40304e, 0x4030ba, 0x40310e.
    switch (byte(app, order + kOrderKind))
    {
    case kOrderToNode:
    {
        const u32 there = atOrderNodeOf(app, cop);
        if (there == 0)
        {
            sideOfOrderOf(app, cop);
            put(app, cop + kCarDriverStep, kStepToNode);
        }
        else
            put(app, cop + kCarDriverStep, kStepAtNode);
        return;
    }
    case kOrderHold:
        put(app, cop + kCarDriverStep, kStepHold);
        return;
    case kOrderRoadblock:
    {
        const u32 there = atOrderNodeOf(app, cop);
        if (there != 0)
            return;
        sideOfOrderOf(app, cop);
        if (at(app, cop + kCarDriverStep) == kStepRoadblock)
            return;
        const u8 copFlags = byte(app, cop + kCarCopFlags);
        put(app, cop + kCarDriverStep, kStepRoadblock);
        putByte(app, cop + kCarCopFlags, copFlags | kCopChasing);
        put(app, cop + kCarOnPursuit, 1);
        pursuit::radioNothingFor(app, cop);
        return;
    }
    case kOrderSecondCar:
    {
        const u32 there = atOrderNodeOf(app, cop);
        if (there != 0)
        {
            mark(kWaitingStep);
            return;
        }
        sideOfOrderOf(app, cop);
        if (at(app, cop + kCarDriverStep) != kStepSecondCar)
            mark(kStepSecondCar);
        return;
    }
    default:
        if (byte(app, order + kOrderSide) == 0)
            putByte(app, cop + kCarSide, byte(app, cop + kCarSide) & ~kSideOther);
        else
            putByte(app, cop + kCarSide, byte(app, cop + kCarSide) | kSideOther);
        put(app, cop + kCarDriverStep, kStepToNode);
        return;
    }
}

/* 0x403b20: cop calls in two cars to box in a player's car, unless the race has no roadblocks
 * (0x55eb2e bit 0x20, 0x6fd51c) or the pursuit is not hot enough (over 3): the radio's call once
 * (0x40b860, +0x54 bit 4, the caller +0x5c); the two free cops ahead of the car more than 50
 * nodes (under three quarters of the track), the nearest two, if within 400 nodes of each other,
 * each get the order (kind 4, the node midway between them, the farther flagged) and are marked
 * (+0x710 0x410, +0x734).  Whether they did. */
bool callTwoCarsOf(App* app, u32 cop)
{
    i32 nearestAhead = i32(at(app, kNodeCount) * 3) / 4;
    u32 nearest = 0, runnerUp = 0;
    if (byte(app, kRaceSwitches) & kRaceNoRams)
        return false;
    if (gameSettings(app).copCount != 0)
        return false;
    const u32 target = at(app, cop + kCarChased);
    if (target == 0 || (byte(app, target + kCarFlags) & kFlagPlayer) == 0)
        return false;
    const u32 pursuit = at(app, cop + kCarPursuit);
    const u32 heat = at(app, pursuit + kPursuitGaveUp) + (at(app, pursuit + kPursuitCopCount) - 1)
                       + at(app, target + kCarTickets)
                       + u32(i32(at(app, kClock) - at(app, pursuit + kPursuitStarted)) >> 11);
    if (i32(heat) < kTwoCarsHeat)
        return false;
    if ((byte(app, pursuit + kPursuitCalls) & kPursuitSecondCall) == 0)
    {
        pursuit::radioTicketOf(app, cop);
        const u32 own = at(app, cop + kCarPursuit);
        putByte(app, own + kPursuitCalls, byte(app, own + kPursuitCalls) | kPursuitSecondCall);
        put(app, pursuit + kPursuitCaller, cop);
    }
    const u32 targetNode = at(app, at(app, cop + kCarChased) + kCarNode);
    for (u32 i = 0; i32(i) < i32(at(app, kCopCount)); ++i)
    {
        const u32 other = at(app, i * 4 + kCops);
        if ((byte(app, other + kCarFlags) & kFlagPlayer) || at(app, other + kCarChased) != 0)
            continue;
        const u8 otherKind = byte(app, other + kCarCopKind);
        if ((otherKind & kCopRoadblock) || (otherKind & kCopSent))
            continue;
        const i32 gap = nodeGap(app, at(app, other + kCarNode), targetNode);
        const i32 ahead = alongTrack(app, gap);
        if (ahead <= kRoadblockAhead || ahead >= nearestAhead)
            continue;
        if (nearest != 0)
            runnerUp = nearest;
        nearest = other;
        nearestAhead = ahead;
    }
    if (nearest == 0 || runnerUp == 0)
        return false;
    const i32 apart = nodeGap(app, at(app, runnerUp + kCarNode), at(app, nearest + kCarNode));
    if (apart >= kTwoCarsApart)
        return false;
    const i32 half = (apart - (apart >> 31)) >> 1;
    u32 node = u32(half) + at(app, nearest + kCarNode);
    if (half >= 0)
    {
        const u32 count = at(app, kNodeCount);
        if (i32(node) >= i32(count))
            node -= count;
    }
    else if (i32(node) < 0)
        node += at(app, kNodeCount);
    const auto mark = [&](u32 car) {
        const u16 copFlags = word(app, car + kCarCopFlags);
        put(app, car + kCarOnPursuit, 1);
        putWord(app, car + kCarCopFlags, copFlags | kCopsBoxing);
    };
    giveOrderOf(app, runnerUp, at(app, cop + kCarChased), kOrderTwoCars, u16(node), 0, 0, 1);
    mark(runnerUp);
    giveOrderOf(app, nearest, at(app, cop + kCarChased), kOrderTwoCars, u16(node), 0, 0, 0);
    mark(nearest);
    return true;
}

/* 0x402110's test of whether car has stopped for the cops: its driver's state (+0x6e0) 7 for a
 * player's car, 6 for another. */
bool hasStoppedForCops(App* app, u32 car)
{
    return at(app, car + kCarDriverState) == (byte(app, car + kCarFlags) & kFlagPlayer ? 7u : 6u);
}

/* 0x402110: whether cop has its target stopped or is still at it: with the car pulled over and
 * stopped (hasStoppedForCops), so once it is within 0x536074; otherwise the cop near enough (1 or
 * 2 times 0x53607c, by the cops already stopped by it), the car slow (0x56ea50), on the ground
 * (+0x164) and the cop's +0x10c over 0x536084: the first time it calls the stop on the radio
 * (callAboutCar; its next call 0xa0..0xe0 ticks on by the car's lap against the leader's) and
 * marks it (+0x710 bit 0x40); later, past that time, it pulls the car over (state 2, 0x140 ticks)
 * and has it if the car has stopped; a player's car not yet braking (+0x508 under 12) gets 0x13
 * ticks less.  Else the mark cleared and, pulled over, so once the car has stopped and the stop is
 * past. */
bool targetStoppingOf(App* app, u32 cop)
{
    const u32 target = at(app, cop + kCarChased);
    if (target == 0)
        return false;
    const u32 pursuit = at(app, cop + kCarPursuit);
    const auto apart = [&] {
        return distanceSize(app, at(app, cop + kCarChased) + kCarPlace, cop + kCarPlace);
    };
    if (at(app, pursuit + kPursuitState) == kPulledOver && hasStoppedForCops(app, target))
    {
        const Float d = apart();
        if (compareBelow(Float(float(d)), Float(kStoppedReach)))
            return true;
    }
    const float reach =
        float(fp::mul(Float(i32(at(app, pursuit + kPursuitStoppedBy)) < 3 ? 1 : 2), Float(kStopReach)));
    const Float d = apart();
    bool close = compareBelow(Float(float(d)), Float(reach));
    if (close)
        close = !compareAbove(f32(app, at(app, cop + kCarChased) + kCarSpeed), f32(app, kStoppingSpeed));
    if (close)
        close = word(app, cop + kCarAirborne) == 0;
    if (close)
        close = compareAbove(f32(app, cop + kCarForward), Float(kStopRolling));
    if (close)
    {
        if ((byte(app, cop + kCarCopFlags) & kCopCalledStop) == 0)
        {
            const u32 car = at(app, cop + kCarChased);
            u32 wait = kStopCallTicks;
            if ((byte(app, car + kCarFlags) & kFlagPlayer) == 0)
            {
                const i32 laps = i32(at(app, car + kCarLaps) - at(app, at(app, kLeader) + kCarLaps));
                if (laps > kLapsApart)
                    wait = kStopCallSoon;
                else if (laps < -kLapsApart)
                    wait = kStopCallLate;
            }
            callAboutCar(app, cop, at(app, cop + kCarChased));
            const u32 due = at(app, kClock) + wait;
            const u8 copFlags = byte(app, cop + kCarCopFlags);
            put(app, cop + kCarRadioCallDue, due);
            putByte(app, cop + kCarCopFlags, copFlags | kCopCalledStop);
            return false;
        }
        const u32 now = at(app, kClock);
        const u32 due = at(app, cop + kCarRadioCallDue);
        if (i32(now) > i32(due))
        {
            put(app, pursuit + kPursuitState, kPulledOver);
            put(app, pursuit + kPursuitStopEnds, now + kStopTicks);
            return hasStoppedForCops(app, at(app, cop + kCarChased));
        }
        const u32 car = at(app, cop + kCarChased);
        if ((byte(app, car + kCarFlags) & kFlagPlayer) && byte(app, car + kCarThrottleNow) < 0xc)
            put(app, cop + kCarRadioCallDue, due - kStopCallEarlier);
        return false;
    }
    putByte(app, cop + kCarCopFlags, byte(app, cop + kCarCopFlags) & ~kCopCalledStop);
    if (at(app, pursuit + kPursuitState) != kPulledOver)
        return false;
    if (!hasStoppedForCops(app, at(app, cop + kCarChased)))
        return false;
    return i32(at(app, kClock)) > i32(at(app, pursuit + kPursuitStopEnds));
}

/* 0x4043a0: cop calls backup for its target where more cops are wanted (copsWantedOf): the first
 * time, after 0x280 ticks alone, the radio call at 0x40b720 , +0x54 bit 1); then of the free cops
 * not at roadblocks, the fast ones (+0x711 bit 1) ahead of the target within 8 times its tickets'
 * gap are each sent to cut it off (sendCopAheadOf), and of the others the nearest on the other
 * side of it than the cop, within 200 nodes and twice the gap, is sent -- unless it is setting up
 * a roadblock (step 7). */
void callBackupOf(App* app, u32 cop)
{
    i32 nearest = kBackupReach;
    u32 chosen = 0;
    const u32 target = at(app, cop + kCarChased);
    if (target == 0)
        return;
    const u32 wanted = copsWantedOf(app, 0, target);
    if (wanted == 0)
        return;
    const u32 pursuit = at(app, cop + kCarPursuit);
    const u8 calls = byte(app, pursuit + kPursuitCalls);
    if ((calls & (kPursuitBackupCall | kPursuitRoadblockCall | kPursuitSecondCall)) == 0
        && i32(at(app, kClock) - at(app, pursuit + kPursuitStarted)) > i32(kBackupAlone)
        && at(app, pursuit + kPursuitCopCount) == 1)
    {
        pursuit::radioRoadblockOf(app, cop);
        putByte(app, pursuit + kPursuitCalls, byte(app, pursuit + kPursuitCalls) | kPursuitBackupCall);
    }
    const u32 targetNode = at(app, target + kCarNode);
    const i32 own = nodeGap(app, at(app, cop + kCarNode), targetNode);
    for (u32 i = 0; i32(i) < i32(at(app, kCopCount)); ++i)
    {
        const u32 other = at(app, i * 4 + kCops);
        if ((byte(app, other + kCarFlags) & kFlagPlayer) || at(app, other + kCarChased) != 0)
            continue;
        const u8 otherKind = byte(app, other + kCarCopKind);
        if ((otherKind & kCopRoadblock) || (otherKind & kCopSent))
            continue;
        const i32 gap = nodeGap(app, at(app, other + kCarNode), targetNode);
        const u32 size = gap > 0 ? u32(gap) : neg(u32(gap));
        if (byte(app, other + kCarCopKind) & kCopFastKind)
        {
            if (at(app, other + kCarDriverStep) == kStepRoadblock)
                continue;
            if (gameSettings(app).backwards != 0 && gap >= 0)
                continue;
            if (gameSettings(app).backwards == 0 && gap < 0)
                continue;
            if ((at(app, (at(app, target + kCarTickets) << 4) + kByTickets) << 3) < size)
                continue;
            sendCopAheadOf(app, other, target);
            continue;
        }
        if (i32(u32(own) ^ u32(gap)) >= 0)
            continue;
        if (i32(size) >= nearest)
            continue;
        if (at(app, (at(app, target + kCarTickets) << 4) + kByTickets) * 2 < size)
            continue;
        chosen = other;
        nearest = i32(size);
    }
    if (chosen != 0 && at(app, chosen + kCarDriverStep) != kStepRoadblock)
    {
        sendCopAheadOf(app, chosen, target);
        return;
    }
}

/* 0x4032e0: a cop's driver, each tick, where its driver is ready (0x40df10): the tick's sizing up
 * cleared (0x56ea58..), its slow mark off; backwards on the ground, the radio's word of the stop
 * (radioStopOf), else that word's mark off; its roadblock watched where its siren is on
 * (watchRoadblockOf) and its second car's where it waits (watchSecondCarOf); a new order taken
 * (takeOrderOf).  Then by its step (+0x70c, the table at 0x4032a4): 1 patrol, chasing whoever it
 * spots (spotSpeederOf; step 5 once it chases, else the order again); 7 and 8 to the order's node
 * (to 1, or 9, where it is there); 9 at the node, slowly (10 once stopped, the spikes' radio); 10
 * parked at a roadblock (parkCopOf; 11 when it cannot, else steering on); 11 stopped; 2 patrol to
 * the order's node; 3 driving the road's lanes (4 off the road, the roadblock's siren); 4 stopped;
 * 5 the chase (sizeUpTargetOf, keepSideOfTargetOf, pursueTargetOf, the target's speeding,
 * votePursuitLaneOf, targetStoppingOf -- step 6 and copStopsByDone once it has the car; the stop's
 * word, or now and then backup, a roadblock or a second car on the radio); 6 at the stop
 * (stopOverOf; 1 after); any other 1.  Chasing someone, every patrolling step goes to 5. */
bool copDriverDone(App* app, u32 cop)
{
    const auto patrol = [&](u32 factor, u32 offset) {
        drivePatrolOf(app, cop, floatOf(factor), floatOf(offset));
    };
    const auto chasing = [&] { return at(app, cop + kCarChased) != 0; };
    const auto step = [&](u32 s) { put(app, cop + kCarDriverStep, s); };
    const u32 ready = aiplan::stepLoading(app, cop);
    if (ready == 0)
        return true;
    clearBytes(app, kTurning, 0, kSizingBytes);
    putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) & ~kCopHolds);
    if (isReversing(app, cop))
        radioStopOf(app, cop);
    else
        putByte(app, cop + kCarCopKind, byte(app, cop + kCarCopKind) & ~kCopToldStop);
    if (at(app, at(app, cop + kCarCopIndex) * kSirenSize + kSirens) != 0)
        watchRoadblockOf(app, cop);
    if ((byte(app, cop + kCarCopKind) & kCopSent))
        watchSecondCarOf(app, cop);
    if (takeNewOrder(app, cop))
        takeOrderOf(app, cop);
    const u32 now = at(app, cop + kCarDriverStep);
    // jmp [step * 4 + 0x4032a4]: 0x403380, 0x40338a, 0x4035f1, 0x403654, 0x4036d1,
    // 0x403707, 0x4037f4, 0x4033c5, 0x40343d, 0x403496, 0x40350b, 0x4035a8.
    switch (now > kStepParked ? kStepNew : now)
    {
    case kStepNew:
        step(kStepPatrol);
        [[fallthrough]];
    case kStepPatrol:
    {
        patrol(kPatrolFactorBits, 0);
        spotSpeederOf(app, cop);
        if (chasing())
        {
            step(kStepChase);
            return true;
        }
        takeOrderOf(app, cop);
        return true;
    }
    case kStepToBlock:
    case kStepToSecond:
    case kStepAtSecond:
    case kStepHold:
    {
        const bool slow = now == kStepAtSecond;
        if (now == kStepHold)
            patrol(kPatrolFactorBits, 0);
        else if (slow)
            patrol(0, kSixBits);
        else
            patrol(kTwoBits, 0);
        spotSpeederOf(app, cop);
        const u32 target = at(app, cop + kCarChased);
        if (target != 0)
        {
            step(kStepChase);
            if (now != kStepHold)
                return true;
        }
        const u32 there = atOrderNodeOf(app, cop);
        if (now == kStepHold)
        {
            if (there != 0)
            {
                putByte(app, cop + kCarCopFlags, byte(app, cop + kCarCopFlags) & ~kCopToNode);
                return true;
            }
            if (byte(app, cop + kCarCopFlags) & kCopToNode)
                return true;
        }
        else if (there != 0)
        {
            if (now == kStepToSecond)
            {
                step(kStepAtSecond);
                return true;
            }
            if (now == kStepAtSecond)
            {
                if (compareAbove(f32(app, cop + kCarSpeed), Float(kParkSpeed)))
                    return true;
                step(kStepParking);
                pursuit::radioAmbulanceOf(app, cop);
                return true;
            }
            const u32 order = at(app, cop + kCarOrder);
            putByte(app, order + kOrderKind, kOrderAtNode);
            step(kStepPatrol);
            const u8 copFlags = byte(app, cop + kCarCopFlags);
            put(app, cop + kCarOnPursuit, target);
            putByte(app, cop + kCarCopFlags, copFlags & ~kCopChasing);
            return true;
        }
        sideOfOrderOf(app, cop);
        if (now == kStepHold)
            putByte(app, cop + kCarCopFlags, byte(app, cop + kCarCopFlags) | kCopToNode);
        return true;
    }
    case kStepParking:
    case kStepParked:
    {
        if (now == kStepParking)
        {
            const u32 there = atOrderNodeOf(app, cop);
            if (there != 0)
            {
                putByte(app, cop + kCarSide, byte(app, cop + kCarSide) | kSideRoadblock);
                parkCopOf(app, cop);
                if (byte(app, cop + kCarSide) & kSideRoadblock)
                {
                    steerAtTarget(app, cop);
                    chooseLanes(app, cop);
                    frontend::simopponents::laneSteer(app, cop);
                }
                else
                    step(kStepParked);
            }
            else
            {
                putByte(app, cop + kCarSide, byte(app, cop + kCarSide) & ~kSideRoadblock);
                sideOfOrderOf(app, cop);
                patrol(0, kSixBits);
            }
        }
        spotSpeederOf(app, cop);
        if (now == kStepParked)
        {
            stopCar(app, cop);
            stopCar(app, cop);
            stopCar(app, cop);
        }
        if (chasing())
        {
            const u8 side = byte(app, cop + kCarSide);
            step(kStepChase);
            putByte(app, cop + kCarSide, side & ~kSideRoadblock);
        }
        return true;
    }
    case kStepLanes:
    {
        steerAtTarget(app, cop);
        setWantedSpeedOf(app, cop, 0.0f, floatOf(kSixAndHalfBits));
        voteRoadLaneOf(app, cop);
        aiplan::scoreObstacles(app, cop);
        aiplan::scoreCars(app, cop);
        aiplan::penaliseCloseCars(app);
        frontend::simopponents::laneSteer(app, cop);
        if (laneOffRoadOf(app, cop))
        {
            const u8 copKind = byte(app, cop + kCarCopKind);
            step(kStepOffRoad);
            if ((copKind & kCopRoadblock))
                roadblockSirenOf(app, cop);
        }
        if (chasing())
            step(kStepChase);
        return true;
    }
    case kStepOffRoad:
    {
        put(app, cop + kCarWanted, 0);
        stopCar(app, cop);
        spotSpeederOf(app, cop);
        if (chasing())
            step(kStepChase);
        return true;
    }
    case kStepChase:
    {
        steerAtTarget(app, cop);
        sizeUpTargetOf(app, cop);
        keepSideOfTargetOf(app, cop);
        pursueTargetOf(app, cop);
        noteSpeedingOf(app, at(app, cop + kCarChased));
        chooseLanes(app, cop);
        votePursuitLaneOf(app, cop);
        frontend::simopponents::laneSteer(app, cop);
        const bool stopped = targetStoppingOf(app, cop);
        if (stopped)
        {
            step(kStepStop);
            copStopsByDone(app, cop);
            return true;
        }
        const u32 target = at(app, cop + kCarChased);
        if (target == 0)
        {
            step(kStepPatrol);
            return true;
        }
        if (isReversing(app, target))
        {
            radioStoppedOf(app, cop);
            return true;
        }
        if (gameSettings(app).copCount != 0)
            return true;
        const u32 pursuit = at(app, cop + kCarPursuit);
        if (i32(at(app, kClock) - at(app, pursuit + kPursuitRadioDue)) <= i32(kCallTicks))
            return true;
        const u32 clock = at(app, kClock);
        const u32 caller = at(app, pursuit + kPursuitCaller);
        put(app, pursuit + kPursuitRadioDue, clock);
        if (cop == caller)
            put(app, pursuit + kPursuitCaller, 0);
        else
        {
            const bool roadblock = callRoadblockOf(app, cop);
            if (roadblock)
                return true;
            const bool twoCars = callTwoCarsOf(app, cop);
            if (twoCars)
                return true;
        }
        callBackupOf(app, cop);
        return true;
    }
    case kStepStop:
    {
        put(app, cop + kCarWanted, 0);
        stopCar(app, cop);
        const bool over = stopOverOf(app, cop);
        if (over)
            step(kStepPatrol);
        return true;
    }
    }
    return true;
}

/* 0x404a00: car touched by the car at +0x16c: a cop (bit 0x20) hit hard (over 2, as bits) by a
 * racer, copHitByCarOf; a racer that rams (bit 8) touching a player's car in the race mode of
 * 0x6fd4f0 1 -- not where the race's switch 0x55eb2e has bit 0x20, its wait (+0x6e4) not over or
 * the other out -- its ram's wait (0x40f050, 100) over: its count of hits on that car (+0x6e8) one
 * more, past the rules' (0x56ea70 by its place) its wait from them, none against a racer that rams
 * in the race's modes 1 and 2; a car that times its hits (bit 2) the time it was hit until
 * (+0x65c): the force (fistp) by 16 from an out player's, by 7 (twice for a player's) from
 * another. */
void carContactDone(App* app, u32 car)
{
    const u32 other = at(app, car + kCarHit);
    if ((byte(app, other + kCarFlags) & kFlagRacer) && (byte(app, car + kCarFlags) & kFlagFinished)
        && i32(at(app, car + kCarHitForce)) > i32(kHitBits))
    {
        copHitByCarOf(app, car, other);
    }
    bool ram = (byte(app, kRaceSwitches) & kRaceNoRams) == 0 && !(i32(at(app, car + kCarRamFor)) > 0);
    if (ram)
    {
        const u8 flags = byte(app, other + kCarFlags);
        ram = (flags & kFlagPlayer) && (byte(app, car + kCarFlags) & kFlagRams) && (flags & kFlagFinished) == 0
              && gameSettings(app).seriesRace == 1;
    }
    if (ram)
    {
        const bool inReach = carInReachOf(app, car, kRamAsking);
        if (!inReach)
        {
            put(app, car + kCarRamFor, 0);
            if (other != at(app, car + kCarChased))
            {
                put(app, car + kCarRammed, 0);
                put(app, car + kCarChased, other);
            }
            put(app, car + kCarRammed, at(app, car + kCarRammed) + 1);
            const u32 rules = at(app, car + kCarPlaceInRace) * kRammingSize + kRamming;
            if (i32(at(app, car + kCarRammed)) > i32(at(app, rules + 8)))
            {
                const u32 wait = at(app, rules + 0xc);
                put(app, car + kCarRammed, 0);
                put(app, car + kCarRamFor, wait);
            }
            if (byte(app, other + kCarFlags) & kFlagRams)
            {
                const u32 race = gameSettings(app).raceType;
                if (race == 1 || race == 2)
                    put(app, car + kCarRamFor, 0);
            }
        }
    }
    if (byte(app, car + kCarFlags) & kFlagTimesHits)
    {
        const u8 flags = byte(app, other + kCarFlags);
        u32 force = u32(fp::toInteger<s32>(f32(app, car + kCarHitForce)));
        u32 by;
        if ((flags & kFlagFinished) && (flags & kFlagPlayer))
            by = force << 4;
        else
        {
            if (byte(app, other + kCarFlags) & kFlagPlayer)
                force += force;
            by = force * 7;
        }
        put(app, car + kCarHitUntil, at(app, kClock) + by);
    }
}

}  // namespace airace
}  // namespace nfs3hp
