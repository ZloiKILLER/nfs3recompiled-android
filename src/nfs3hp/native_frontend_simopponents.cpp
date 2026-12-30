#include "native_frontend_simopponents.h"
#include "port_conv.h"
#include "native_racestart.h"
#include "native_carstate.h"
#include "game_settings.h"
#include "native_aidrive.h"
#include "native_aiplan.h"
#include "native_ea_memory.h"
#include "native_frontend.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_hudelements.h"
#include "native_frontend_hudrecords.h"
#include "native_frontend_racetick.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "port_hud.h"
#include "crt.h"
#include <nfs3hp.h>
#include <SDL3/SDL.h>
#include <cstring>

#include "race_float.h"

/* The simulation's code that was left under 0x4a0aa0, decompiled:
 *
 *   the opponents    the pull of an engine at its speed (0x4064f0), how far the
 *                    way a driver wants to go is from the way it points
 *                    (0x4070c0), the lane votes acted on (0x40de30);
 *   the race cameras the step of each camera mode, by the modes' table
 *                    (0x426450): beside the road (0x425060, 0x425bf0), the
 *                    nearest fixed spot (0x4251f0), the animated paths (0x4253d0,
 *                    0x425640), the flyover (0x425d50), the wait of a mode that
 *                    hands on to another (0x4262a0, 0x426310); the modes a car's
 *                    state forces (0x426560) and the step of all views (0x426680);
 *   the cars         how far a car is from the players and what it does about it
 *                    (0x4a0580), its frame on the track (0x49ffa0, 0x49fee0),
 *                    set back onto the road (0x4a0140), the frame's work on it from
 *                    the race's table of a car's functions (0x4a08c0), and what
 *                    these use: a quick distance (0x4965b0), a quick length in the
 *                    plane (0x4967e0), whether a car leans over (0x49fde0).
 *
 * This runs every frame and the replays must stay identical to the bit, so the
 * x87's arithmetic is written out through fp:: in the original's order, each value
 * stored and fetched back where the original stores and fetches it: a float kept
 * in memory has lost the width one left on the x87 still has.  The state stays in
 * arena memory.
 *
 * Each function a typed core in frontend::simopponents (native_frontend_simopponents.h), its locals C++'s;
 * the flyover's are one array, for it reads on past its tables into its other locals.  A core of the simulation's files calls another as C++,
 * and the typed cores of other files too. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

namespace
{

using fe::Arena;
using Float = nfs::Extended;
using nfs::u16;
using nfs::u32;
using nfs::s32;

// ---------------------------------------------------------------------------
// The x87 as these functions read it
// ---------------------------------------------------------------------------

/* What a jump after fcom; fnstsw ax; sahf sees of fp::compare's word. */
bool jumpsAbove(u16 status) { return (status & 0x4100) == 0; }  // ja, not jbe; false unordered
bool jumpsBelow(u16 status) { return (status & 0x0100) != 0; }  // jb, not jae; true unordered
bool jumpsEqual(u16 status) { return (status & 0x4000) != 0; }  // je; true unordered

u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

float floatOf(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* A float loaded on the x87 and stored back, by way of a double in memory: the same but for
 * a signalling NaN, quieted.  Written out, for a compiler folds float(double(x)) to x. */
float throughX87(float value)
{
    const u32 bits = bitsOf(value);
    const bool signalling = (bits & 0x7f800000) == 0x7f800000 && (bits & 0x007fffff) != 0 && (bits & 0x00400000) == 0;
    return signalling ? floatOf(bits | 0x00400000) : value;
}

/* A double of the game's constants, as fld and fmul qword read it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

/* fld dword */
Float floatFrom(const Arena& arena, u32 address) { return Float(arena.floatAt(address)); }

/* fild dword */
Float integerFrom(const Arena& arena, u32 address) { return Float(s32(arena.dword(address))); }

/* The original's own absolute value, inline at each of its uses: fldz; fcomp x and
 * the sign changed only below 0, so that -0 stays -0 and a NaN's bits stay as they
 * are.  `status` is what the comparison left, for the eax some callers go on with. */
float absolute(float value, u16& status)
{
    status = fp::compare(0.0, Float(value));
    return jumpsAbove(status) ? float(-Float(value)) : value;
}

void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

/* An index past the end of a ring of `count`, brought back once. */
s32 wrapped(s32 index, s32 count) { return index >= count ? index - count : index; }

// ---------------------------------------------------------------------------
// The game's data
// ---------------------------------------------------------------------------

// The track's slices.
constexpr u32 kSliceCount = 0x5dd940;
constexpr u32 kSlices = 0x5dd948;
constexpr u32 kSliceBytes = 36;
constexpr u32 kSliceFlags = 0x0c;          // word: the road's bits, for whether a camera may stay
constexpr u32 kSliceLimits = 0x0e;         // byte: which of the road's two limits this slice holds a car to

u32 slice(const Arena& arena, u32 index) { return arena.dword(kSlices) + index * kSliceBytes; }

// The race.
constexpr u32 kCars = 0x5efa48;            // u32[]: the cars, the players first
constexpr u32 kCarsByPlace = 0x5efac8;     // u32[]
constexpr u32 kLocalCars = 0x5efda4;       // how many cars players drive here
constexpr u32 kNetworkGame = 0x7a22da;     // word

// A car.
constexpr u32 kCarPlaceOnTrack = 0x0c;     // what the track's functions take
constexpr u32 kCarNode = 0x1c;
constexpr u32 kCarDistance = 0x84;         // float: from the nearest player
constexpr u32 kCarAsleep = 0x88;           // byte: past the players' reach
constexpr u32 kCarInRace = 0x89;           // byte
constexpr u32 kCarX = 0x98, kCarY = 0x9c, kCarZ = 0xa0;
constexpr u32 kCarMatrix = 0xc0;
constexpr u32 kCarHalfWidth = 0x114, kCarHalfHeight = 0x118, kCarHalfLength = 0x11c;
constexpr u32 kCarSurface = 0x188, kCarSurfaceKind = 0x18c;
constexpr u32 kCarFlags = 0x200;           // byte

// A race camera.
constexpr u32 kCameraCar = 0x04;
constexpr u32 kCameraView = 0x0c;          // 0 or 1: the player's half of the screen
constexpr u32 kCameraX = 0x14, kCameraY = 0x18, kCameraZ = 0x1c;
constexpr u32 kCameraTarget = 0x20;
constexpr u32 kCameraMatrix = 0x2c;
constexpr u32 kCameraZoom = 0x54;
constexpr u32 kCameraNode = 0x84;
constexpr u32 kCameraSurface = 0xec;
// What a mode keeps for itself: a path's started, kind and animation; a wait's time, tick and next mode.
constexpr u32 kCameraOwn110 = 0x110, kCameraOwn114 = 0x114, kCameraOwn118 = 0x118, kCameraOwn11c = 0x11c;

constexpr u32 kCamerasOfModes = 0x552ec8;  // u32[view + mode * 2]: each mode's camera of each view
constexpr u32 kCameraNow = 0x5e10b0;       // u32[2]: each view's camera
constexpr u32 kCameraForced = 0x5e10b8;    // u32[2]: the one a forced mode has put over it, or 0
constexpr u32 kFirstCycleMode = 0x5e1054;

}  // namespace

// ---------------------------------------------------------------------------
// The opponents
// ---------------------------------------------------------------------------

/* 0x40de30: an opponent's lane votes added up and acted on. */
void frontend::simopponents::laneSteer(App* app, u32 car)
{
    Arena arena(app);
    aiplan::takeLane(arena.app(), car);
    aiplan::steerForLane(arena.app(), car);
}

/* 0x4064f0: the pull of an opponent's engine at its speed, onto the x87. */
nfs::ExtendedResult frontend::simopponents::enginePullOf(App* app, u32 car)
{
    Arena arena(app);
    constexpr std::uint8_t kCarLimited = 0x01, kCarInTraffic = 0x10, kCarSlowed = 0x20;
    constexpr u32 kDriving = 0x528;
    constexpr u32 kLimitShare = 0x1cc, kPullBySpeed = 0x2ec;
    constexpr u32 kThrottle = 0x7bc, kPedal = 0x7c0, kSpeed = 0x7c4;
    constexpr u32 kTwice = 0x536264, kThrice = 0x536268;
    constexpr double kMinusHalf = -0.5;  // [0x536254]
    constexpr float kTenthOff = 0.9f;  // [0x53625c]
    constexpr float kBoost = 1.3f;  // [0x536260]
    constexpr u32 kHalf = 0x53627c;
    constexpr double kMostWhenStill = 12.0;  // [0x53626c]
    constexpr double kFastEnough = 20.0;  // [0x536274]

    arena.setByte(car + 0x509, 0);
    if (arena.byte(car + kCarFlags) & kCarLimited)
    {
        // Held back between its limit and the limit's share of the throttle.
        const u32 limitBits = arena.dword(arena.dword(car + kDriving) + kLimitShare);
        const Float limit = Float(floatOf(limitBits));
        if (jumpsBelow(fp::compare(fp::mul(limit, floatFrom(arena, car + kThrottle)), floatFrom(arena, car + kPedal))))
            return Float(0.0);
        if (jumpsAbove(fp::compare(floatFrom(arena, car + kPedal), limit)))
            return Float(0.0);
    }
    // The speed in m/s, a row of the car's table.
    s32 row = fp::toInteger<s32>(fp::add(floatFrom(arena, car + kSpeed), Float(kMinusHalf)));
    if (row > 0x6f)
        row = 0x6f;
    if (row <= 0)
        row = 0;
    float pull = arena.floatAt(arena.dword(car + kDriving) + u32(row) * 4 + kPullBySpeed);
    if (gameSettings(arena).seriesRace == 0 && s32(arena.dword(car + 8)) > 100)
        pull = float(fp::mul(Float(pull), Float(kTenthOff)));
    if (gameSettings(arena).weather != 0 && row < 45)
        pull = float(fp::mul(Float(pull), Float(kTenthOff)));
    if (s32(arena.dword(car + 0x6e4)) > 0)
        pull = float(fp::mul(Float(pull), Float(kBoost)));
    // The network's catch-up: a car of no player here, far from the player.
    if (gameSettings(arena).networkGame != 0)
    {
        const u32 driver = arena.dword(car + 0x1f0);
        if (driver != gameSettings(arena).localPlayer
            && (arena.word(kNetworkGame) == 0 || s32(driver) < s32(gameSettings(arena).humanCount)))
        {
            const u32 player = arena.dword(kCars + gameSettings(arena).localPlayer * 4);
            const s32 gap = s32(arena.dword(car + kCarNode) - arena.dword(player + kCarNode));
            if (gap <= -3 || gap >= 15)
            {
                const u32 factor = gap > -8 && gap < 30 ? kTwice : kThrice;
                pull = float(fp::mul(Float(pull), floatFrom(arena, factor)));
            }
        }
    }
    if ((arena.byte(car + kCarFlags) & kCarInTraffic) && row < 2)
    {
        pull = jumpsAbove(fp::compare(Float(pull), Float(kMostWhenStill))) ? 12.0f : throughX87(pull);
    }
    if ((arena.byte(0x55eb2e) & 0x20) && (arena.byte(car + kCarFlags) & kCarSlowed)
        && jumpsAbove(fp::compare(floatFrom(arena, car + kSpeed), Float(kFastEnough))))
    {
        pull = float(fp::mul(Float(pull), doubleAt(arena, kHalf)));
    }
    return Float(pull);
}

/* 0x4070c0: how far the way the driver wants to go (0x406e50) is from the way
 * its car points, in turns, to 0x56ec60; the turn it means to make to 0x56ec64 and
 * the way itself to 0x56ec5c. */
void frontend::simopponents::headingError(App* app, u32 car)
{
    Arena arena(app);
    constexpr u32 kPlannedTurn = 0x210;
    constexpr u32 kWanted = 0x56ec64, kWay = 0x56ec5c, kError = 0x56ec60, kErrorSpare = 0x56ec68;
    constexpr double kTurnsPerPositive = 0.00097656;  // [0x5362d4]
    constexpr double kTurnsPerNegative = 0.0009765625;  // [0x5362dc]
    constexpr double kHalfTurn = 0.5;  // [0x5362e4]
    constexpr double kTurnsPerRadian = 0.159154943092;  // [0x5362ec]
    constexpr double kMinusHalfTurn = -0.5;  // [0x5362f4]
    constexpr double kMinusOne = -1.0;  // [0x5362fc]

    const u32 planned = arena.dword(car + kPlannedTurn);
    arena.setDword(kErrorSpare, 0);
    const Float wanted = s32(planned) > 0
        ? fp::mul(integerFrom(arena, car + kPlannedTurn), Float(kTurnsPerPositive))
        : fp::add(fp::mul(Float(s32(planned + 0x200)), Float(kTurnsPerNegative)), Float(kHalfTurn));
    // The values the code keeps in doubles between are rounded to them (fstp qword).
    arena.setFloat(kWanted, float(double(wanted)));

    float toGo[3];  // across, up, along
    aidrive::host::wayToGoFor(app, car, toGo);
    // IF@DATAN2's work (0x4e06d9): fpatan's angle of the across over the along.
    const Float along = Float(toGo[2]), across = Float(toGo[0]);
    const Float way = fp::mul(fp::atan(along, across), Float(kTurnsPerRadian));
    arena.setFloat(kWay, float(way));
    const Float keptWay = Float(double(way));
    if (jumpsAbove(fp::compare(0.0, keptWay)))
        arena.setFloat(kWay, float(fp::add(1.0, keptWay)));

    const Float error = fp::sub(floatFrom(arena, kWanted), floatFrom(arena, kWay));
    arena.setFloat(kError, float(error));
    if (jumpsBelow(fp::compare(error, Float(kMinusHalfTurn))))
        arena.setFloat(kError, float(fp::add(1.0, Float(double(error)))));

    const Float kept = floatFrom(arena, kError);
    if (jumpsAbove(fp::compare(kept, Float(kHalfTurn))))
        arena.setFloat(kError, float(fp::add(kept, Float(kMinusOne))));
}

// ---------------------------------------------------------------------------
// The race cameras
// ---------------------------------------------------------------------------

namespace
{

/* Whether the road's bits at either of two nodes have gone (0x423fe0). */
bool roadBroken(Arena& arena, u32 cameraNode, u32 carNode)
{
    if (carstate::roadBitsGone(arena.word(slice(arena, cameraNode) + kSliceFlags)))
        return true;
    return carstate::roadBitsGone(arena.word(slice(arena, carNode) + kSliceFlags));
}

/* The race not yet under way on the screen, or its cameras frozen. */
bool cameraHeld(const Arena& arena)
{
    constexpr u32 kStartShown = 0x7d36a8, kStarted = 0x7cd960, kFrozen = 0x5600ec;
    if (arena.dword(kStartShown) != 0 && arena.dword(kStarted) == 0)
        return true;
    return arena.dword(kFrozen) != 0;
}

/* What the two lane cameras have in common: on the road and the road gone, the side
 * from the car's damage; the place in the lane there, in 16.16, to floats in `spot` (the
 * caller's three), the second one raised by [raise] if any. */
struct LaneView
{
    u32 surface;
    bool moved;
};

LaneView laneView(Arena& arena, u32 camera, u32 sideField, u32 scaleAt, u32 raise, float* spot)
{
    constexpr u32 kCarDamage = 0x638;
    const u32 place = arena.dword(camera + kCameraCar) + kCarPlaceOnTrack;
    if (frontend::simviews::tvShotOver(arena.app(), arena.dword(camera + kCameraView)) != 0
        && roadBroken(arena, arena.dword(camera + kCameraNode), arena.dword(place + kCarNode - kCarPlaceOnTrack)))
    {
        arena.setDword(camera + sideField, s32(arena.dword(arena.dword(camera + kCameraCar) + kCarDamage)) < 7 ? 0 : 1);
    }
    u32 ints[3];
    const u32 surface = trackdata::host::laneNodePlaced(arena.app(), &arena.app()->getMemory<u32>(place), ints,
                                                        arena.dword(camera + sideField));
    const Float scale = doubleAt(arena, scaleAt);
    const Float x = fp::mul(Float(s32(ints[0])), scale);
    const Float y = fp::mul(Float(s32(ints[1])), scale);
    const Float z = fp::mul(scale, Float(s32(ints[2])));
    spot[0] = float(x);
    spot[2] = float(z);
    spot[1] = float(raise != 0 ? fp::add(y, floatFrom(arena, raise)) : y);
    const bool moved = !jumpsEqual(fp::compare(floatFrom(arena, camera + kCameraX), Float(spot[0])))
        || !jumpsEqual(fp::compare(floatFrom(arena, camera + kCameraY), Float(spot[1])))
        || !jumpsEqual(fp::compare(floatFrom(arena, camera + kCameraZ), Float(spot[2])));
    return { surface, moved };
}

}  // namespace

/* 0x425060: mode 8, beside the road near the car; a move past the place counts up,
 * and the third lets the zoom go. */
void frontend::simopponents::cameraBesideRoad(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kSide = 0x130, kMoving = 0x124, kKeepZoom = 0x12c, kMoves = 0x553024, kScale = 0x536f04;
    constexpr s32 kMovesToLetGo = 3;

    if (cameraHeld(arena))
        return;
    float spot[3];
    const LaneView view = laneView(arena, camera, kSide, kScale, 0, spot);
    if (view.moved)
    {
        const u32 moves = arena.dword(kMoves) + 1;
        arena.setDword(camera + kMoving, 0);
        arena.setDword(kMoves, moves);
        if (s32(moves) < kMovesToLetGo)
        {
            arena.setDword(camera + kKeepZoom, 1);
        }
        else
        {
            arena.setDword(camera + kKeepZoom, 0);
            arena.setDword(kMoves, 0);
            arena.setDword(camera + kCameraZoom, 0);
        }
        simviews::tvNextCamera(app, arena.dword(camera + kCameraView));
    }
    simcameras::host::cameraMoveTowards(app, camera, spot, arena.dword(camera + kCameraOwn110));
    arena.setDword(camera + kCameraSurface, view.surface);
    carstate::cameraLookedAt(arena.app(), camera, camera + kCameraX);
    simcameras::cameraEaseTurn(app, camera);
}

/* 0x425bf0: mode 14, the same with a side and speeds of its own, higher up. */
void frontend::simopponents::cameraOverRoad(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kScale = 0x536f2c, kRaise = 0x536f34;

    if (cameraHeld(arena))
        return;
    float spot[3];
    const LaneView view = laneView(arena, camera, kCameraOwn11c, kScale, kRaise, spot);
    if (view.moved)
        simviews::tvNextCamera(app, arena.dword(camera + kCameraView));
    simcameras::host::cameraGlideTowards(app, camera, spot, arena.dword(camera + kCameraOwn110),
                                   arena.dword(camera + kCameraOwn114));
    arena.setDword(camera + kCameraSurface, view.surface);
    carstate::cameraLookedAt(arena.app(), camera, camera + kCameraX);
    simcameras::cameraEaseTurn(app, camera);
}

/* 0x4251f0: mode 18, the nearest of the track's fixed spots, records of 28 bytes at
 * [0x552e50]: where it stands, its surface, whether it looks at the car or holds the
 * quaternion it has, and a zoom from its angle.  None near: mode 8. */
void frontend::simopponents::cameraNearestSpot(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kSpots = 0x552e50, kSpotBytes = 28;
    constexpr u32 kSpotSurface = 0x18, kSpotFlags = 0x16, kSpotAngle = 0x12;
    constexpr std::uint8_t kLooksAtCar = 0x01, kFollows = 0x02;
    constexpr u32 kScale = 0x536f0c, kIdentity = 0x564498;
    constexpr float kLeastZoom = 0.7f;  // [0x536f14]
    constexpr u32 kCameraTargetCar = 8, kCameraLooking = 0x108;
    constexpr u32 kModeBesideRoad = 8;
    constexpr u32 kLeastZoomBits = 0x3f333333, kFollowBits = 0x40c00000;

    const u32 spot = carstate::spotNearestTo(arena.app(), arena.dword(camera + kCameraView));
    if (spot == u32(-1))
    {
        carstate::cameraModePut(arena.app(), arena.dword(camera + kCameraView), kModeBesideRoad);
        cameraStep(app, kModeBesideRoad, arena.dword(camera + kCameraView));
        return;
    }
    const u32 record = arena.dword(kSpots) + spot * kSpotBytes;
    arena.setDword(camera + kCameraSurface, arena.dword(record + kSpotSurface));
    const Float scale = doubleAt(arena, kScale);
    arena.setFloat(camera + kCameraX, float(fp::mul(integerFrom(arena, record), scale)));
    arena.setFloat(camera + kCameraY, float(fp::mul(integerFrom(arena, record + 4), scale)));
    arena.setFloat(camera + kCameraZ, float(fp::mul(scale, integerFrom(arena, record + 8))));
    if (arena.byte(record + kSpotFlags) & kLooksAtCar)
    {
        arena.setDword(camera + kCameraTargetCar, arena.dword(camera + kCameraCar));
        arena.setDword(camera + kCameraLooking, 1);
        copyDwords(arena, camera + kCameraMatrix, kIdentity, 9);
        carstate::cameraLookedAt(arena.app(), camera, camera + kCameraX);
    }
    else
    {
        arena.setDword(camera + kCameraLooking, 0);
        // The quaternion: four int16 from +0xc, each in 14.2 of 16.16.
        float quaternion[4] = {};
        for (u32 i = 0; i < 4; ++i)
        {
            const s32 part = (s32(arena.dword(record + 0x0a + 2 * i)) >> 16) * 4;
            quaternion[i] = float(i == 3 ? fp::mul(scale, Float(part)) : fp::mul(Float(part), scale));
        }
        simviews::host::matrixFromQuat(app, quaternion, vertices::vec::floats(app, camera + kCameraMatrix));
        simviews::host::matrixQuarterTurn(vertices::vec::floats(app, camera + kCameraMatrix));
    }
    const u32 again = arena.dword(kSpots) + spot * kSpotBytes;
    if (arena.byte(again + kSpotFlags) & kFollows)
    {
        simcameras::cameraMoveTowards(app, camera, camera + kCameraX, kFollowBits);
        return;
    }
    const s32 angle = (s32(arena.dword(again + kSpotAngle)) >> 16) * 512 / 360;
    u32 partA = 0, partB = 0;
    racetick::host::angleParts(app, u32(angle), &partA, &partB);
    const Float ratio = fp::div(Float(s32(partB)), Float(s32(partA)));
    const u32 zoom = jumpsBelow(fp::compare(ratio, Float(kLeastZoom))) ? kLeastZoomBits : bitsOf(float(ratio));
    arena.setDword(camera + kCameraZoom, zoom);
}

namespace
{

/* As an animated path ends: the mode the player chose if it is in the cycle, else the
 * cycle's first. */
void switchToChosenMode(Arena& arena, u32 camera)
{
    const bool inCycle = carstate::modeInTheCycle(arena.app(), gameSettings(arena).cameraMode[arena.dword(camera + kCameraView)]);
    const u32 view = arena.dword(camera + kCameraView);
    const u32 mode = inCycle ? gameSettings(arena).cameraMode[view] : arena.dword(kFirstCycleMode);
    carstate::cameraSwitched(arena.app(), mode, view);
}

}  // namespace

/* 0x4253d0: mode 16, an animated path, its pose laid over the car's body when its
 * kind (4, 5) rides on the car, its target no farther than the car's reach. */
void frontend::simopponents::cameraPlayPath(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kStarted = kCameraOwn110, kPath = kCameraOwn114, kAnimation = kCameraOwn118;
    constexpr u32 kNone = u32(-1);
    constexpr u32 kCarBody = 0x124, kCarReach = 0x120;

    // The orientation, the step's pose and place, the target, the car's place, the target's direction.
    float matrix[9], stepMatrix[9], target[3], stepPlace[3], carPlace[3], direction[3];
    if (arena.dword(camera + kStarted) == 0)
    {
        const u32 animation = aiplan::playAnimation(app, arena.dword(camera + kPath));
        arena.setDword(camera + kAnimation, animation);
        if (animation == kNone)
        {
            switchToChosenMode(arena, camera);
            return;
        }
        arena.setDword(camera + kStarted, 1);
    }
    if (arena.dword(camera + kAnimation) == kNone)
        arena.setDword(camera + kAnimation, aiplan::playAnimation(app, arena.dword(camera + kPath)));
    if (arena.dword(camera + kAnimation) == kNone)
        return;  // that start found no slot

    // Not playing (-1) or ended (0), the slot is off and the step wrote nothing: the mode is left below.
    aiplan::host::stepAnimation(app, arena.dword(camera + kAnimation), stepPlace, stepMatrix);
    if (!aiplan::animationOn(arena.app(), arena.dword(camera + kAnimation)))
    {
        aiplan::endAnimation(app, arena.dword(camera + kAnimation));
        arena.setDword(camera + kAnimation, kNone);
        switchToChosenMode(arena, camera);
        return;
    }
    const u32 path = arena.dword(camera + kPath);
    if (path == 5 || path == 4)
    {
        const u32 body = arena.dword(camera + kCameraCar) + kCarBody;
        vertices::vec::multiply(stepMatrix, vertices::vec::floats(app, body), matrix);
        // The step's place by the body: each row's three products, then their sums, the first row first.
        Float sum[3];
        for (u32 axis = 0; axis < 3; ++axis)
            sum[axis] = fp::mul(Float(stepPlace[0]), floatFrom(arena, body + 4 * axis));
        for (u32 row = 1; row < 3; ++row)
            for (u32 axis = 0; axis < 3; ++axis)
                sum[axis] = fp::add(sum[axis], fp::mul(Float(stepPlace[row]), floatFrom(arena, body + 12 * row + 4 * axis)));
        for (u32 axis = 0; axis < 3; ++axis)
            target[axis] = float(sum[axis]);
        std::memcpy(direction, target, sizeof direction);
        const Float length = Float(vertices::vec::normalise(direction));
        const float reach = float(fp::add(1.0, floatFrom(arena, arena.dword(camera + kCameraCar) + kCarReach)));
        if (jumpsBelow(fp::compare(length, Float(reach))))
        {
            vertices::vec::scaleBy(1, direction, reach, direction);
            std::memcpy(target, direction, sizeof target);
        }
    }
    else
    {
        std::memcpy(matrix, stepMatrix, sizeof matrix);
        std::memcpy(target, stepPlace, sizeof target);
    }
    const u32 car = arena.dword(camera + kCameraCar);
    std::memcpy(carPlace + 0, &app->getMemory<u32>(car + kCarX), 4);
    std::memcpy(carPlace + 1, &app->getMemory<u32>(car + kCarY), 4);
    std::memcpy(carPlace + 2, &app->getMemory<u32>(car + kCarZ), 4);
    vertices::vec::offset<true>(1, carPlace, target, vertices::vec::floats(app, camera + kCameraX));
    std::memcpy(vertices::vec::floats(app, camera + kCameraTarget), target, sizeof target);
    std::memcpy(vertices::vec::floats(app, camera + kCameraMatrix), matrix, sizeof matrix);
}

namespace
{

/* A path's end pose, handed back in 16.16 to the caller's `placeInts` and `matrixInts`, as
 * floats to where the path's steps put theirs (the caller's too). */
void pathEndPoseAsFloats(Arena& arena, u32 path, u32* placeInts, u32* matrixInts, float* place, float* matrix)
{
    constexpr u32 kScale = 0x536f1c;
    aiplan::host::endPose(arena.app(), path, 1, placeInts, matrixInts);
    const Float scale = doubleAt(arena, kScale);
    for (u32 i = 0; i < 3; ++i)
        place[i] = float(fp::mul(Float(s32(placeInts[i])), scale));
    for (u32 i = 0; i < 9; ++i)
        matrix[i] = float(fp::mul(Float(s32(matrixInts[i])), scale));
}

}  // namespace

/* 0x425640: mode 17, the path at a race's end, its zoom fixed; when it is over, with
 * more than two players, the view handed to the first car still racing, the HUD with
 * it, else it stays on the path's end. */
void frontend::simopponents::cameraEndPath(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kPath = kCameraOwn114, kAnimation = kCameraOwn118;
    constexpr u32 kNone = u32(-1);
    constexpr u32 kEndZoomBits = 0x3f99999a;
    constexpr u32 kCarFinished = 0x2c4;
    constexpr std::uint8_t kCarDone = 0x80, kCarRacing = 0x01;
    constexpr u32 kPaneCopied = 0x7d3694, kPaneBytes = 0x1a4;
    constexpr u32 kOneBits = 0x3f800000;
    constexpr u32 kElementMap = 0x11;

    // A pose asked of the path now (16.16), the pose as floats, the pose as the path ends (16.16), and
    // the places likewise.  Every way below writes the place and the pose before they are read.
    u32 matrixInts[9], endMatrixInts[9], endPlaceInts[3], placeInts[3];
    float poseMatrix[9], posePlace[3];
    arena.setDword(camera + kCameraZoom, kEndZoomBits);
    if (arena.dword(camera + kAnimation) == kNone)
    {
        pathEndPoseAsFloats(arena, arena.dword(camera + kPath), placeInts, matrixInts, posePlace, poseMatrix);
    }
    else
    {
        aiplan::host::stepAnimation(app, arena.dword(camera + kAnimation), posePlace, poseMatrix);
        if (!aiplan::animationOn(arena.app(), arena.dword(camera + kAnimation)))
        {
            aiplan::endAnimation(app, arena.dword(camera + kAnimation));
            arena.setDword(camera + kAnimation, kNone);
            if (s32(gameSettings(arena).playMode) > 1)
            {
                s32 place = 0;
                for (; place < s32(gameSettings(arena).humanCount); ++place)
                {
                    const u32 car = arena.dword(kCarsByPlace + u32(place) * 4);
                    if (arena.dword(car + kCarFinished) != 0)
                        continue;
                    const std::uint8_t flags = arena.byte(car + kCarFlags);
                    if ((flags & kCarDone) || !(flags & kCarRacing))
                        continue;
                    gameSettings(arena).viewedPlayer = u32(place);
                    carstate::camerasAttached(arena.app(), 0, u32(place));
                    hudrecords::rebuildView(app, 0);
                    if (arena.dword(kPaneCopied) == 0)
                    {
                        // By address: it leaves edx and ebx, which the calls after it hand on.
                        ea::moveMemory(app, SETTINGS_ADDRESS(hud[6]), SETTINGS_ADDRESS(hud), kPaneBytes);
                        arena.setDword(kPaneCopied, 1);
                    }
                    gameSettings(arena).hud[0].rects[17].leftBits = 0;
                    gameSettings(arena).hud[0].rects[17].topBits = 0;
                    gameSettings(arena).hud[0].rects[17].rightBits = kOneBits;
                    gameSettings(arena).hud[0].rects[17].bottomBits = kOneBits;
                    gameSettings(arena).hud[0].mapStyle = 2;
                    gameSettings(arena).hud[0].mapScaleBits = kOneBits;
                    frontend::hudelements::rebuildElement(app, 0u, kElementMap);
                    port::hud::hudPaneSetOf(app, 0u);
                    return;
                }
                return;
            }
            pathEndPoseAsFloats(arena, arena.dword(camera + kPath), endPlaceInts, endMatrixInts, posePlace, poseMatrix);
        }
    }
    // The car's place to the camera's by the pose's place.
    const u32 carPlace = arena.dword(camera + kCameraCar) + kCarX;
    vertices::vec::offset<true>(1, vertices::vec::floats(app, carPlace), posePlace,
                                vertices::vec::floats(app, camera + kCameraX));
    std::memcpy(vertices::vec::floats(app, camera + kCameraMatrix), poseMatrix, sizeof poseMatrix);
}

/* 0x425d50: mode 9, the flyover: along the track's slices at a gear chosen from the
 * car's pace by a table of eight, jumping a few nodes on when the car has drawn ahead of
 * it or back when fallen behind; a little lower the farther from the car.  The tables
 * are copied into a local array and read there, unchecked: a pace past the last gear reads
 * on into the array's other words, so those it has written are where they were. */
void frontend::simopponents::cameraFlyover(App* app, u32 camera)
{
    Arena arena(app);
    // The game's two tables (in its code) of a gear's pace and of the steps it holds.
    constexpr u32 kPaceOfGear[] = {0x40800000, 0x41200000, 0x41a00000, 0x42200000, 0x42700000, 0x42a00000, 0x42e00000, 0x430c0000};
    constexpr u32 kStepsOfGear[] = {0x40, 0x20, 0x10, 0x8, 0x6, 0x4, 0x3, 0x2};
    constexpr u32 kGears = 8;
    constexpr u32 kCounting = 0x7d3680;
    constexpr u32 kStep = 0x553004, kNode = 0x55300c, kGear = 0x553014;
    constexpr u32 kCarPace = 0x7c0;
    constexpr float kPaceClose = 5.0f;  // [0x536f38]
    constexpr double kPaceCloseBack = -5.0;  // [0x536f3c]
    constexpr float kJumpNear = 3.0f;  // [0x536f44]
    constexpr float kJumpMiddle = 15.0f;  // [0x536f48]
    constexpr double kJumpBackNear = -8.0;  // [0x536f4c]
    constexpr u32 kScale = 0x536f54, kQuarter = 0x536f5c, kMostDrop = 0x536f60;
    constexpr float kHeight = 5.0f;  // [0x536f38]
    constexpr u32 kMostDropBits = 0x40600000;
    constexpr u32 kLocalPaces = 0x00 / 4, kLocalSteps = 0x20 / 4;
    constexpr u32 kLocalPace = 0x88 / 4, kLocalOffGear = 0xa0 / 4;
    constexpr s32 kCarAhead = 1, kCarBehind = 2;
    constexpr u32 kRoadKept = 9;

    u32 local[(24 + 0xb0) / 4] = {};  // the tables, then the function's other words
    for (u32 i = 0; i < kGears; ++i)
        local[kLocalPaces + i] = kPaceOfGear[i];
    for (u32 i = 0; i < kGears; ++i)
        local[kLocalSteps + i] = kStepsOfGear[i];
    const u32 car = arena.dword(camera + kCameraCar);
    if (cameraHeld(arena))
        return;
    const auto view = [&] { return arena.dword(camera + kCameraView); };
    const auto gearPace = [&] { return Float(floatOf(local[kLocalPaces + arena.dword(kGear + view() * 4)])); };

    if (arena.dword(kCounting) != 0)
        arena.setDword(kStep + view() * 4, arena.dword(kStep + view() * 4) + 1);

    s32 off = 0;
    if (arena.dword(kStep + view() * 4) == local[kLocalSteps + arena.dword(kGear + view() * 4)])
    {
        arena.setDword(kStep + view() * 4, 0);
        arena.setDword(kNode + view() * 4,
                       u32(wrapped(s32(arena.dword(kNode + view() * 4) + 1), s32(arena.dword(kSliceCount)))));
        const u32 paceBits = arena.dword(car + kCarPace);
        local[kLocalPace] = paceBits;
        const Float pace = Float(floatOf(paceBits));
        const s32 gap = s32(arena.dword(car + kCarNode) - arena.dword(kNode + view() * 4));
        const float offGear = float(fp::sub(pace, gearPace()));
        local[kLocalOffGear] = bitsOf(offGear);
        if (gap > 7
            || (gap > 4 && jumpsBelow(fp::compare(Float(offGear), Float(kPaceClose)))
                && jumpsBelow(fp::compare(0.0, Float(offGear)))))
        {
            off = kCarAhead;
        }
        else if (gap < -6
                 || (gap < -4 && jumpsAbove(fp::compare(Float(offGear), Float(kPaceCloseBack)))
                     && jumpsAbove(fp::compare(0.0, Float(offGear)))))
        {
            off = kCarBehind;
        }
        if (off != 0)
        {
            u32 gear = 0;
            while (jumpsAbove(fp::compare(pace, Float(floatOf(local[kLocalPaces + gear])))))
                ++gear;
            arena.setDword(kGear + view() * 4, gear);
            const float paceOff = float(fp::sub(pace, gearPace()));
            if (simviews::tvShotOver(app, view()) != 0)
            {
                s32 node;
                if (off == kCarAhead)
                {
                    const s32 jump = jumpsBelow(fp::compare(Float(paceOff), Float(kJumpNear))) ? 3
                                      : jumpsBelow(fp::compare(Float(paceOff), Float(kJumpMiddle))) ? 5 : 7;
                    node = wrapped(s32(arena.dword(car + kCarNode)) + jump, s32(arena.dword(kSliceCount)));
                }
                else
                {
                    const s32 jump = jumpsAbove(fp::compare(Float(paceOff), Float(kJumpBackNear))) ? 3 : 5;
                    node = s32(arena.dword(car + kCarNode)) - jump;
                    if (node < 0)
                        node += s32(arena.dword(kSliceCount));
                }
                arena.setDword(kNode + view() * 4, u32(node));
                simviews::tvStartShot(app, view(), kRoadKept);
            }
        }
    }
    if (simviews::tvShotOver(app, view()) != 0
        && (off != 0 || roadBroken(arena, arena.dword(camera + kCameraNode), arena.dword(car + kCarNode))))
    {
        simviews::tvNextCamera(app, view());
        return;
    }

    // Between this node's slice and the next's, by the steps gone.
    const u32 nodeNow = arena.dword(kNode + view() * 4);
    const u32 nodeNext = u32(wrapped(s32(nodeNow + 1), s32(arena.dword(kSliceCount))));
    const u32 from = slice(arena, nodeNow);
    const u32 to = slice(arena, nodeNext);
    const s32 steps = s32(local[kLocalSteps + arena.dword(kGear + view() * 4)]);
    const Float scale = doubleAt(arena, kScale);
    const Float stepsGone = integerFrom(arena, kStep + view() * 4);
    const auto along = [&](u32 axis, bool scaleFirst) {
        const s32 each = s32(arena.dword(to + axis) - arena.dword(from + axis)) / steps;
        const Float start = scaleFirst ? fp::mul(scale, integerFrom(arena, from + axis)) : fp::mul(integerFrom(arena, from + axis), scale);
        const float eachOn = float(fp::mul(Float(each), scale));
        return float(fp::add(start, fp::mul(stepsGone, Float(eachOn))));
    };
    arena.setFloat(camera + kCameraX, along(0, false));
    arena.setFloat(camera + kCameraY, along(4, false));
    arena.setFloat(camera + kCameraZ, along(8, true));

    // How far from the car, the longer way and a quarter of the shorter.
    const u32 carNow = arena.dword(camera + kCameraCar);
    const auto offBy = [&](u32 carField, u32 cameraField) {
        return float(fp::sub(floatFrom(arena, carNow + carField), floatFrom(arena, camera + cameraField)));
    };
    // A way's size.
    const auto sizeOf = [&](float offValue) {
        u16 own;
        return absolute(offValue, own);
    };
    const float awayX = sizeOf(offBy(kCarX, kCameraX));
    const float awayZ = sizeOf(offBy(kCarZ, kCameraZ));
    Float sum;
    if (jumpsAbove(fp::compare(Float(awayX), Float(awayZ))))
    {
        const float quarter = float(fp::mul(Float(sizeOf(offBy(kCarZ, kCameraZ))), floatFrom(arena, kQuarter)));
        sum = fp::add(Float(sizeOf(offBy(kCarX, kCameraX))), Float(quarter));
    }
    else
    {
        const float quarter = float(fp::mul(Float(sizeOf(offBy(kCarX, kCameraX))), floatFrom(arena, kQuarter)));
        sum = fp::add(Float(sizeOf(offBy(kCarZ, kCameraZ))), Float(quarter));
    }
    const float distance = float(sum);
    const float drop = float(fp::mul(Float(distance), floatFrom(arena, kQuarter)));
    const bool overMost = jumpsBelow(fp::compare(floatFrom(arena, kMostDrop), Float(drop)));
    const u32 dropBits = overMost ? kMostDropBits : bitsOf(drop);
    const Float height = fp::sub(Float(kHeight), Float(floatOf(dropBits)));
    arena.setFloat(camera + kCameraY, float(fp::add(height, floatFrom(arena, camera + kCameraY))));
}

/* 0x4262a0: mode 19, runs the mode it was told for a while, then hands the view on. */
void frontend::simopponents::cameraWaitThenHandOn(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kWaiting = kCameraOwn118, kNextMode = kCameraOwn11c;
    constexpr u32 kTime = kCameraOwn110, kTick = kCameraOwn114;
    constexpr s32 kOneBits = 0x3f800000;  // compared as an integer
    if (arena.dword(camera + kWaiting) == 0)
        return;
    const u32 next = arena.dword(camera + kNextMode);
    if (next == 0)
        return;
    if (s32(arena.dword(camera + kTime)) > kOneBits)
    {
        carstate::cameraModePut(arena.app(), arena.dword(camera + kCameraView), next);
        cameraStep(app, arena.dword(camera + kNextMode), arena.dword(camera + kCameraView));
        return;
    }
    cameraStep(app, next, arena.dword(camera + kCameraView));
    arena.setFloat(camera + kTime, float(fp::add(floatFrom(arena, camera + kTick), floatFrom(arena, camera + kTime))));
}

/* 0x426310: a view under mode 19 handed straight on to the mode it was waiting for. */
void frontend::simopponents::cameraBackFromWait(App* app, u32 view)
{
    Arena arena(app);
    constexpr u32 kWaitCameras = 0x552f60, kWaitMode = 0x13;
    const u32 now = arena.dword(kCameraNow + view * 4);
    if (now == 0)
        return;
    const u32 mode = arena.dword(now);
    if (mode != kWaitMode)
        return;
    const u32 waiting = arena.dword(kWaitCameras + view * 4);
    carstate::cameraModePut(arena.app(), view, arena.dword(waiting + kCameraOwn11c));
    const u32 camera = arena.dword(kCameraNow + view * 4);
    cameraStep(app, camera != 0 ? arena.dword(camera) : 0, view);
}

/* 0x426450: a mode's camera of a view prepared (0x426370) and stepped.  It leaves
 * edx the mode less one, as a jump table's index, for no caller's use. */
void frontend::simopponents::cameraStep(App* app, u32 mode, u32 view)
{
    Arena arena(app);
    // What steps a camera of a mode (1 to 0x18); none for the modes that are only waited in.
    enum class Step : unsigned char
    {
        None,
        Chase,
        ChaseLevel,
        ChaseLow,
        ChaseBehind,
        CircleCar,
        BesideRoad,
        Flyover,
        BesideCar,
        OnCar,
        OverRoad,
        PlayPath,
        EndPath,
        NearestSpot,
        WaitThenHandOn,
        Still,
        Orbit,
        LookAround,
        SideOfCar,
    };
    static constexpr Step kStepOfMode[24] = {
        Step::Chase, Step::ChaseLevel, Step::ChaseLow, Step::ChaseBehind,
        Step::ChaseLow, Step::ChaseBehind, Step::CircleCar, Step::BesideRoad,
        Step::Flyover, Step::BesideCar, Step::OnCar, Step::OnCar,
        Step::OnCar, Step::OverRoad, Step::None, Step::PlayPath,
        Step::EndPath, Step::NearestSpot, Step::WaitThenHandOn, Step::Still,
        Step::Orbit, Step::None, Step::LookAround, Step::SideOfCar,
    };
    const u32 camera = arena.dword(kCamerasOfModes + mode * 8 + view * 4);
    simcameras::cameraPrepare(app, camera, view, mode);
    const u32 row = mode - 1;
    if (row > 0x17 || kStepOfMode[row] == Step::None)
        return;
    switch (kStepOfMode[row])
    {
    case Step::Chase:
        carstate::chaseCamera(app, camera);
        break;
    case Step::ChaseLevel:
        carstate::chaseLevelCamera(app, camera);
        break;
    case Step::ChaseLow:
        simcameras::cameraChaseLow(app, camera);
        break;
    case Step::ChaseBehind:
        simcameras::cameraChase(app, camera);
        break;
    case Step::CircleCar:
        simcameras::cameraCircleCar(app, camera);
        break;
    case Step::BesideRoad:
        cameraBesideRoad(app, camera);
        break;
    case Step::Flyover:
        cameraFlyover(app, camera);
        break;
    case Step::BesideCar:
        simcameras::cameraBesideCar(app, camera);
        break;
    case Step::OnCar:
        simcameras::cameraOnCar(app, camera);
        break;
    case Step::OverRoad:
        cameraOverRoad(app, camera);
        break;
    case Step::PlayPath:
        cameraPlayPath(app, camera);
        break;
    case Step::EndPath:
        cameraEndPath(app, camera);
        break;
    case Step::NearestSpot:
        cameraNearestSpot(app, camera);
        break;
    case Step::WaitThenHandOn:
        cameraWaitThenHandOn(app, camera);
        break;
    case Step::Still:
        cameraStill(app, camera);
        break;
    case Step::Orbit:
        simcameras::cameraOrbit(app, camera);
        break;
    case Step::LookAround:
        simcameras::cameraLookAround(app, camera);
        break;
    case Step::SideOfCar:
        simcameras::cameraSideOfCar(app, camera);
        break;
    case Step::None:
        break;
    }
}

/* 0x426560: the mode a view's car forces now: the attract's, a wreck's, a finish's,
 * one of being stopped or of having left the track; forcing none ends mode 0x18's. */
void frontend::simopponents::forcedMode(App* app, u32 view)
{
    Arena arena(app);
    constexpr u32 kAttract = 0x7d36a0, kAttractOff = 0x559264;
    constexpr u32 kCarWrecked = 0x9a4, kCarFinished = 0x99c, kCarStopped = 0x184, kCarLeftTrack = 0x524;
    constexpr u32 kWreckCameras = 0x552f70;
    constexpr u32 kModeAttract = 0x17, kModeWreck = 0x15, kModeFinished = 7, kModeStopped = 0x14, kModeOffTrack = 0x18;

    const u32 forcedAt = kCameraForced + view * 4;
    const u32 nowAt = kCameraNow + view * 4;
    const u32 forced = arena.dword(forcedAt);
    const u32 car = arena.dword((forced != 0 ? forced : arena.dword(nowAt)) + kCameraCar);
    const u32 forcedBefore = forced != 0 ? arena.dword(forced) : 0;
    u32 mode = 0;
    if (arena.dword(kAttract) != 0 && arena.dword(kAttractOff) == 0)
    {
        mode = kModeAttract;
        cameraBackFromWait(app, view);
    }
    else if (arena.dword(car + kCarWrecked) != 0)
    {
        mode = kModeWreck;
        arena.setDword(arena.dword(kWreckCameras + view * 4) + kCameraCar,
                       arena.dword((forced != 0 ? forced : arena.dword(nowAt)) + kCameraCar));
    }
    else if (arena.dword(car + kCarFinished) != 0)
    {
        mode = kModeFinished;
    }
    else if (s32(arena.dword(car + kCarStopped)) > 0)
    {
        mode = kModeStopped;
    }
    else if (arena.dword(car + kCarLeftTrack) != 0 && gameSettings(arena).viewedPlayer == gameSettings(arena).localPlayer)
    {
        mode = kModeOffTrack;
        cameraBackFromWait(app, view);
    }
    carstate::overrideModePut(arena.app(), view, mode);
    if (forcedBefore != kModeOffTrack || mode != 0)
        return;
    const u32 camera = arena.dword(nowAt);
    const u32 back = camera != 0 ? arena.dword(camera) : 0;
    carstate::cameraModePut(arena.app(), view, kModeOffTrack);
    carstate::cameraSwitched(arena.app(), back, view);
}

/* 0x426680: every view's camera stepped; a car at the end of its race first given
 * mode 17, the end path, unless a path of its own is going. */
void frontend::simopponents::camerasStep(App* app)
{
    Arena arena(app);
    constexpr u32 kPathMode = 0x10, kEndMode = 0x11, kBlendMode = 0x13;
    constexpr u32 kCarRaceState = 0x2c4, kRaceOver = 3;
    constexpr std::uint8_t kCarRacing = 0x01;
    constexpr u32 kWonPath = 6, kLostPath = 1;
    constexpr u32 kNone = u32(-1);

    const s32 lastView = gameSettings(arena).playMode == 1 ? 1 : 0;
    for (s32 index = 0; index <= lastView; ++index)
    {
        const u32 view = u32(index);
        const u32 camera = arena.dword(kCameraNow + view * 4);
        const u32 car = arena.dword(camera + kCameraCar);
        const u32 mode = arena.dword(camera);
        const u32 onPath = mode == kPathMode || mode == kEndMode ? arena.dword(camera + kCameraOwn11c) : 0;
        if ((arena.byte(car + kCarFlags) & kCarRacing) && arena.dword(car + kCarRaceState) == kRaceOver && onPath == 0)
        {
            carstate::cameraSwitched(arena.app(), kEndMode, view);
            /* port: at once where the switch would be a blend.  What follows wrote the path's words over the blend's own,
             * and for the finish's first tick the view was mode 1's, from wherever that camera had last stood. */
            if (arena.dword(arena.dword(kCameraNow + view * 4)) == kBlendMode)
                carstate::cameraModePut(arena.app(), view, kEndMode);
            const u32 ending = arena.dword(kCameraNow + view * 4);
            arena.setDword(ending + kCameraOwn11c, 1);
            const u32 animation = arena.dword(ending + kCameraOwn118);
            if (animation != kNone)
            {
                aiplan::endAnimation(app, animation);
                arena.setDword(ending + kCameraOwn118, kNone);
            }
            const u32 path = gameSettings(arena).backwards != 0 ? kWonPath : kLostPath;
            arena.setDword(ending + kCameraOwn114, path);
            arena.setDword(ending + kCameraOwn118, aiplan::playAnimation(app, path));
        }
        forcedMode(app, view);
        const u32 forced = arena.dword(kCameraForced + view * 4);
        const u32 shown = forced != 0 ? forced : arena.dword(kCameraNow + view * 4);
        cameraStep(app, shown != 0 ? arena.dword(shown) : 0, view);
    }
}

// ---------------------------------------------------------------------------
// Distances
// ---------------------------------------------------------------------------

/* 0x4965b0: the distance between two points, without a root: the
 * longest way and a quarter of each other's, onto the x87. */
nfs::ExtendedResult frontend::simopponents::quickDistanceOf(App* app, u32 a, u32 b)
{
    return host::quickDistanceOf(app, vertices::vec::floats(app, a), vertices::vec::floats(app, b));
}

/* quickDistanceOf on host pointers: the two points' three floats where the caller holds them. */
nfs::ExtendedResult frontend::simopponents::host::quickDistanceOf(App* app, const float* a, const float* b)
{
    constexpr u32 kQuarter = 0x53bedc;
    u16 status;
    const float dx = absolute(float(fp::sub(Float(a[0]), Float(b[0]))), status);
    const float dy = absolute(float(fp::sub(Float(a[1]), Float(b[1]))), status);
    const float dz = absolute(float(fp::sub(Float(a[2]), Float(b[2]))), status);
    const Float quarter = Float(app->getMemory<float>(kQuarter));
    const float flat = float(jumpsAbove(fp::compare(Float(dx), Float(dy)))
                                 ? fp::add(fp::mul(Float(dy), quarter), Float(dx))
                                 : fp::add(fp::mul(Float(dx), quarter), Float(dy)));
    status = fp::compare(Float(flat), Float(dz));
    const float whole = float(jumpsAbove(status) ? fp::add(fp::mul(Float(dz), quarter), Float(flat))
                                                 : fp::add(fp::mul(Float(flat), quarter), Float(dz)));
    return Float(whole);
}

/* 0x4967e0: a length in the plane without a root, of two sizes on the stack: the
 * larger and a share of the smaller, the share by how near the smaller comes. */
nfs::ExtendedResult frontend::simopponents::planarLengthOf(App* app, u32 aBits, u32 bBits)
{
    Arena arena(app);
    const float a = floatOf(aBits), b = floatOf(bBits);
    constexpr u32 kQuarter = 0x53bee4, kHalf = 0x53bef4;
    constexpr double kThreeQuarters = 0.75;  // [0x53bf04]
    constexpr u32 kShareSmall = 0x53beec, kShareLess = 0x53befc, kShareMore = 0x53bf0c, kShareLarge = 0x53bf14;
    const bool firstLarger = jumpsAbove(fp::compare(Float(a), Float(b)));
    const Float larger = Float(firstLarger ? a : b);
    const Float smaller = Float(firstLarger ? b : a);
    u32 share = kShareLarge;
    if (jumpsAbove(fp::compare(fp::mul(larger, doubleAt(arena, kQuarter)), smaller)))
        share = kShareSmall;
    else if (jumpsAbove(fp::compare(fp::mul(larger, doubleAt(arena, kHalf)), smaller)))
        share = kShareLess;
    else if (jumpsAbove(fp::compare(fp::mul(larger, Float(kThreeQuarters)), smaller)))
        share = kShareMore;
    return Float(float(fp::add(fp::mul(smaller, doubleAt(arena, share)), larger)));
}

// ---------------------------------------------------------------------------
// The cars on the track
// ---------------------------------------------------------------------------

/* 0x49fde0: whether a car leans over too far: with the race's hazard (0x6fd4a0) and a
 * car that has it (flag 4), past -0.9 or past 0.5 as integers read the float. */
nfs::u32 frontend::simopponents::carTiltedOver(App* app, u32 car)
{
    Arena arena(app);
    constexpr u32 kLean = 0x10c;
    constexpr std::uint8_t kHazardCar = 0x04;
    constexpr u32 kMost = 0x53c79c;
    constexpr double kMostBack = -0.9;  // [0x53c794]
    constexpr s32 kHalfBits = 0x3f000000;
    if (gameSettings(arena).raceOptionHazard != 0 && (arena.byte(car + kCarFlags) & kHazardCar))
    {
        if (jumpsBelow(fp::compare(floatFrom(arena, car + kLean), Float(kMostBack))))
            return 1;
        return s32(arena.dword(car + kLean)) > kHalfBits ? 1 : 0;
    }
    u16 status;
    const float size = absolute(arena.floatAt(car + kLean), status);
    return jumpsAbove(fp::compare(Float(size), floatFrom(arena, kMost))) ? 1 : 0;
}

/* 0x49fee0: the track's heading at a slice, as a fixed angle: atan2 of the way to the
 * next slice, cut to an integer. */
nfs::u32 frontend::simopponents::sliceHeading(App* app, u32 index)
{
    Arena arena(app);
    constexpr u32 kScale = 0x53c7ac;
    constexpr double kToFixed = 1024.0;  // [0x53c7b4]
    const u32 next = u32(wrapped(s32(index + 1), s32(arena.dword(kSliceCount))));
    const u32 from = slice(arena, index);
    const u32 to = slice(arena, next);
    const Float scale = doubleAt(arena, kScale);
    const Float x = fp::mul(Float(s32(arena.dword(to) - arena.dword(from))), scale);
    const Float z = fp::mul(scale, Float(s32(arena.dword(to + 8) - arena.dword(from + 8))));
    const Float angle = simcameras::angleOfFloatsValue(app, bitsOf(float(x)), bitsOf(float(z)));
    return u32(fp::toInteger<s32>(fp::chop(fp::mul(angle, Float(kToFixed)))));
}

/* 0x49ffa0: a car in the race given the track's frame where it is (0x420230, in
 * 16.16) as floats, and its heading. */
nfs::u32 frontend::simopponents::carTrackFrame(App* app, u32 car)
{
    Arena arena(app);
    constexpr u32 kCarAxes = 0x124, kCarCentre = 0x148, kCarHeading = 0x154;
    constexpr u32 kScale = 0x53c7bc;
    if (arena.byte(car + kCarInRace) == 0)
        return car;
    u32 axes[9], centre[3];
    trackdata::host::takeFrame(app, &app->getMemory<u32>(car + kCarPlaceOnTrack), axes, centre);
    const Float scale = doubleAt(arena, kScale);
    for (u32 i = 0; i < 3; ++i)
        arena.setFloat(car + kCarCentre + 4 * i, float(fp::mul(Float(s32(centre[i])), scale)));
    for (u32 i = 0; i < 9; ++i)
    {
        const Float value = Float(s32(axes[i]));
        arena.setFloat(car + kCarAxes + 4 * i, float(i == 8 ? fp::mul(scale, value) : fp::mul(value, scale)));
    }
    const u32 heading = sliceHeading(app, arena.dword(car + kCarNode));
    arena.setDword(car + kCarHeading, heading);
    return heading;
}

/* 0x4a0140: a car moved back onto the road: its eight corners (0x4e0430) held
 * against the road's plane at its slice and its two limits, each limit only where the
 * slice holds a car to it, by the corner past one the most.  (The eax the code leaves, an
 * address in its frame, no caller reads.) */
void frontend::simopponents::carOntoRoad(App* app, u32 car)
{
    Arena arena(app);
    constexpr u32 kScale = 0x53c7c4;
    constexpr u32 kSliceNormal = 0x15, kSliceAbove = 0x20, kSliceBelow = 0x1c;

    float corners[8][3];
    const auto minus = [&](u32 field) { return bitsOf(float(-floatFrom(arena, car + field))); };
    const auto plus = [&](u32 field) { return arena.dword(car + field); };
    const u32 corner[8][3] = {
        { minus(kCarHalfWidth), plus(kCarHalfHeight), plus(kCarHalfLength) },
        { plus(kCarHalfWidth), plus(kCarHalfHeight), plus(kCarHalfLength) },
        { plus(kCarHalfWidth), plus(kCarHalfHeight), minus(kCarHalfLength) },
        { minus(kCarHalfWidth), plus(kCarHalfHeight), minus(kCarHalfLength) },
        { minus(kCarHalfWidth), minus(kCarHalfHeight), plus(kCarHalfLength) },
        { plus(kCarHalfWidth), minus(kCarHalfHeight), plus(kCarHalfLength) },
        { plus(kCarHalfWidth), minus(kCarHalfHeight), minus(kCarHalfLength) },
        { minus(kCarHalfWidth), minus(kCarHalfHeight), minus(kCarHalfLength) },
    };
    std::memcpy(corners, corner, sizeof corners);
    const u32 node = arena.dword(car + kCarNode);
    vertices::vec::transform(8, corners[0], vertices::vec::floats(app, car + kCarMatrix),
                             vertices::vec::floats(app, car + kCarX), corners[0]);

    const u32 road = slice(arena, node);
    const Float scale = doubleAt(arena, kScale);
    float normal[3];
    for (u32 i = 0; i < 3; ++i)
    {
        // A signed byte of the slice, in 7.9 of 16.16.
        const s32 part = (s32(arena.dword(road + kSliceNormal + i)) >> 24) * 512;
        normal[i] = float(fp::mul(Float(part), scale));
    }
    const float centre[3] = { float(fp::mul(integerFrom(arena, road), scale)),
                              float(fp::mul(scale, integerFrom(arena, road + 4))),
                              float(fp::mul(integerFrom(arena, road + 8), scale)) };
    const float above = float(fp::mul(integerFrom(arena, road + kSliceAbove), scale));
    const float below = float(-fp::mul(scale, integerFrom(arena, road + kSliceBelow)));

    float most = 0.0f;
    for (u32 i = 0; i < 8; ++i)
    {
        float arm[3];
        for (u32 axis = 0; axis < 3; ++axis)
            arm[axis] = float(fp::sub(Float(corners[i][axis]), Float(centre[axis])));
        const Float height = Float(vertices::vec::dot(normal, arm));
        const float kept = float(height);
        const std::uint8_t limits = arena.byte(slice(arena, node) + kSliceLimits);
        float past = 0.0f;
        if (jumpsAbove(fp::compare(height, Float(above))) && (limits & 0x0f))
            past = float(fp::sub(Float(above), Float(kept)));
        else if (jumpsBelow(fp::compare(Float(kept), Float(below))) && ((limits >> 4) & 0x0f))
            past = float(fp::sub(Float(below), Float(kept)));
        u16 status;
        const float pastSize = absolute(past, status);
        const float mostSize = absolute(most, status);
        if (jumpsAbove(fp::compare(Float(pastSize), Float(mostSize))))
            most = past;
    }
    vertices::vec::scaleBy(1, normal, most, normal);
    arena.setFloat(car + kCarX, float(fp::add(Float(normal[0]), floatFrom(arena, car + kCarX))));
    arena.setFloat(car + kCarY, float(fp::add(Float(normal[1]), floatFrom(arena, car + kCarY))));
    arena.setFloat(car + kCarZ, float(fp::add(Float(normal[2]), floatFrom(arena, car + kCarZ))));
}

namespace
{

/* A way from a car to a player, as 0x4a0580 sizes it: above 0 as it is, else its sign
 * changed -- so here 0 changes too, and a NaN does not. */
float sizeOfWay(Arena& arena, u32 car, u32 player, u32 field)
{
    const float off = float(fp::sub(floatFrom(arena, car + field), floatFrom(arena, player + field)));
    return jumpsBelow(fp::compare(0.0, Float(off))) ? off : float(-Float(off));
}

/* The longer of two sizes and a quarter of the shorter. */
float planeDistance(Arena& arena, float x, float z)
{
    constexpr u32 kQuarter = 0x53c7cc;
    return float(jumpsAbove(fp::compare(Float(x), Float(z))) ? fp::add(fp::mul(Float(z), floatFrom(arena, kQuarter)), Float(x))
                                                             : fp::add(fp::mul(Float(x), floatFrom(arena, kQuarter)), Float(z)));
}

}  // namespace

/* 0x4a0580: how far a car is from the players of a one-machine race of at most two:
 * the larger of its distance and the nodes to go, six a node.  Far (366), it stays
 * asleep and stopped; near again, it wakes on the road. */
void frontend::simopponents::carNearPlayers(App* app, u32 car)
{
    Arena arena(app);
    constexpr double kNodeScale = 6.0;  // [0x53c7d4]
    constexpr double kFar = 366.0;  // [0x53c7dc]
    constexpr u32 kLocalMost = 2;
    constexpr u32 kCarSpinA = 0xe4, kCarSpinB = 0xec;
    constexpr u32 kCarRest = 0x158, kCarUnder = 0x15c, kCarTiltA = 0x168, kCarTiltB = 0x16c;

    const u32 players = gameSettings(arena).playMode;
    if (players != 0)
    {
        arena.setByte(car + kCarAsleep, 0);
        arena.setDword(car + kCarDistance, 0);
        return;
    }
    if (s32(arena.dword(kLocalCars)) > s32(kLocalMost))
    {
        arena.setByte(car + kCarAsleep, 0);
        arena.setDword(car + kCarDistance, players);
        return;
    }
    const auto playerAt = [&] { return arena.dword(kCars + gameSettings(arena).localPlayer * 4); };
    const auto otherAt = [&] { return arena.dword(kCars + (1 - gameSettings(arena).localPlayer) * 4); };
    {
        const float awayX = sizeOfWay(arena, car, playerAt(), kCarX);
        const float awayZ = sizeOfWay(arena, car, playerAt(), kCarZ);
        arena.setFloat(car + kCarDistance, planeDistance(arena, awayX, awayZ));
    }
    s32 nodes = s32(nodeGap(app, arena.dword(car + kCarNode), arena.dword(playerAt() + kCarNode)));
    if (arena.dword(kLocalCars) == kLocalMost)
    {
        const float otherX = sizeOfWay(arena, car, otherAt(), kCarX);
        const float otherZ = sizeOfWay(arena, car, otherAt(), kCarZ);
        const float other = planeDistance(arena, otherX, otherZ);
        if (!jumpsAbove(fp::compare(Float(other), floatFrom(arena, car + kCarDistance))))
            arena.setFloat(car + kCarDistance, other);
        const s32 toOther =
            s32(nodeGap(app, arena.dword(car + kCarNode), arena.dword(otherAt() + kCarNode)));
        if (toOther <= nodes)
            nodes = toOther;
    }
    const Float byNodes = fp::mul(Float(nodes), Float(kNodeScale));
    const Float distance = floatFrom(arena, car + kCarDistance);
    const Float reach = jumpsAbove(fp::compare(distance, byNodes)) ? distance : byNodes;
    arena.setFloat(car + kCarDistance, float(reach));
    std::uint64_t reachBits;
    std::memcpy(&reachBits, &reach, sizeof reachBits);
    const u16 status = fp::compare(reach, Float(kFar));
    if (jumpsAbove(status))
    {
        if (arena.byte(car + kCarAsleep) != 1)
        {
            arena.setDword(car + kCarSurface, 1);
            arena.setDword(car + kCarSurfaceKind, arena.dword(car + kCarSurface));
        }
        arena.setDword(car + kCarSpinA, 0);
        arena.setDword(car + kCarSpinB, 0);
    }
    else if (arena.byte(car + kCarAsleep) != 0)
    {
        arena.setByte(car + kCarAsleep, 0);
        port::conv::carNodeNow(arena.app(), car);
        carTrackFrame(app, car);
        carOntoRoad(app, car);
        const Float over = port::conv::carHeightOverRoad(arena.app(), car);
        arena.setDword(car + kCarSurface, 1);
        arena.setDword(car + kCarTiltA, 0);
        arena.setDword(car + kCarTiltB, 0);
        arena.setFloat(car + kCarRest, float(over));
        const Float raised = fp::add(over, floatFrom(arena, car + kCarHalfHeight));
        arena.setDword(car + kCarSurfaceKind, arena.dword(car + kCarSurface));
        arena.setFloat(car + kCarY, float(raised));
        const Float under = port::conv::carLowestPoint(arena.app(), car);
        arena.setDword(car + kCarUnder, 0);
        arena.setFloat(car + kCarY, float(fp::sub(floatFrom(arena, car + kCarY), under)));
        racestart::clearRespawnOf(arena.app(), car);
    }
    arena.setByte(car + kCarAsleep, 0);
}

/* 0x4a08c0: the frame's work on a car's place on the track, from the race's table of a
 * car's functions: the rain over it outside a tunnel, how near the players, its node and
 * frame; awake, its surface. */
void frontend::simopponents::carTrackEnvironment(App* app, u32 car)
{
    Arena arena(app);
    constexpr u32 kCarRain = 0x160, kCarStopped = 0x184, kCarMoving = 0x20, kCarWantsFrame = 0x76;
    if (arena.byte(car + kCarInRace) == 0)
        return;
    const u32 rainy = gameSettings(arena).weather;
    if (rainy != 0)
    {
        arena.setDword(car + kCarRain, simcameras::rainAmount(app));
        const u32 tunnel = trackdata::placeInTunnel(app, car + kCarX, arena.dword(car + kCarNode));
        if (tunnel != 0)
            arena.setDword(car + kCarRain, 0);
    }
    else
    {
        arena.setDword(car + kCarRain, rainy);
    }
    carNearPlayers(app, car);
    if (arena.dword(car + kCarStopped) != 0 && arena.dword(car + kCarMoving) == 0)
        return;
    port::conv::carNodeNow(arena.app(), car);
    if (arena.word(car + kCarWantsFrame) != 0)
        carTrackFrame(app, car);
    if (arena.byte(car + kCarAsleep) == 0)
    {
        const u32 surface = trackdata::placeSurface(app, car + kCarPlaceOnTrack, 1);
        arena.setDword(car + kCarSurface, surface);
        arena.setDword(car + kCarSurfaceKind, surface & 0x3f);
    }
}

/* 0x4a00c0: how many nodes from eax to edx (0x40e120), under another name. */
nfs::u32 frontend::simopponents::nodeGap(App* app, u32 node, u32 from)
{
    Arena arena(app);
    // By address: it leaves edx (the track's count) for this function's callers, which restores nothing.
    return u32(aiplan::nodesBetween(arena.app(), node, from));
}

/* 0x426290: mode 20's step: nothing. */
void frontend::simopponents::cameraStill(App*, u32)
{
}

}
