#include "native_controls_queue.h"
#include "native_controls_race.h"
#include "native_frontend_simcameras.h"
#include "native_game.h"
#include "native_raceload.h"
#include "native_collide.h"
#include "native_track.h"
#include "crt.h"
#include "game_settings.h"
#include "native_frontend.h"
#include "native_frontend_hudedit.h"
#include "native_trackdata.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simviews.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menulists.h"
#include "native_frontend_netsession.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_simeffects.h"
#include "native_frontend_racetick.h"
#include "native_ea_memory.h"
#include "native_ea_net.h"
#include "port_sound_racesetup.h"
#include "native_load_cardb.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "native_ai_race.h"
#include "native_aidrive.h"
#include "native_aiplan.h"
#include "native_pursuit.h"
#include "native_carstate.h"
#include "native_graphics.h"
#include "port_view.h"
#include <nfs3hp.h>
#include <game_float.h>
#include <lib/app.h>
#include <array>
#include <cstring>
#include <optional>
#include <string>

#include "race_float.h"

/* The small pieces of the simulation, decompiled:
 *
 *   the race cameras' steps  the modes of 0x426450's table not yet native: behind the
 *                            car (0x4243a0, 0x424740), round it (0x424690,
 *                            0x424b50, 0x424ce0, 0x424e30), held on it (0x425990,
 *                            0x425ab0), and what their neighbours call: the zoom from
 *                            the distance (0x424fd0, 0x425b40), a turn eased
 *                            (0x424f30), a mode begun (0x426370);
 *   shared maths             a distance, a matrix turned over, the cross product
 *                            (0x4e0090..0x4e01a0), sine and cosine of the game's angle
 *                            (0x4ea930..0x4ea9c0), a matrix turned about an axis
 *                            (0x4ea9e0, 0x4eaab0, 0x4eab80), a frame from a triangle
 *                            (0x496a50);
 *   16.16 maths              a vector made one long (0x4970c0), a matrix turned over and
 *                            a vector by a matrix (0x4f44e0, 0x4f4544), a point dropped
 *                            onto a plane (0x4969c0), a place across the road (0x4c9bc0);
 *   the race's list of tasks the list (0x4be1f0, 0x4be250), the race's own put on it
 *                            (0x4bc910), the race opened and started again (0x4c45f0,
 *                            0x4c4740, 0x4bc8e0);
 *   small things             the network's frame (0x4c7bd0), the HUD's panes' defaults
 *                            (0x485880), and a few one-line calls.
 *
 * This runs every frame and the replays must stay identical to the bit, so the x87's
 * arithmetic is written out through fp:: in the original's order, operand for operand,
 * each value stored and fetched back where the original stores and fetches it.  The state
 * stays in arena memory and the locals are C++'s, but for the frames of the two chase
 * cameras (their offset handed by address to carstate's damping) and of the network's
 * frame (its packet sent with the bytes the code leaves unwritten).  A function returns
 * only what a caller reads. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

namespace decompiled
{
void depthOffsetsSet(nfs::App* app);  // native_decompiled.cpp's, 0x4c7a60
}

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

/* fstp dword */
void store(Arena& arena, u32 address, Float value) { arena.setFloat(address, float(value)); }

void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

// ---------------------------------------------------------------------------
// The game's data
// ---------------------------------------------------------------------------


// A car.
constexpr u32 kCarFlags = 0x200;              // byte
constexpr u32 kCarPlace = 0x98;               // three floats
constexpr u32 kCarAxes = 0xc0;                // nine floats
constexpr u32 kCarGrip = 0x10c;               // a float, compared by its bits
constexpr u32 kCarLift = 0x118, kCarBack = 0x11c;
constexpr u32 kCarDriving = 0x528;
constexpr u32 kCarWheelsOff = 0x998;
constexpr u32 kCarTowed = 0x9a4;              // what a flagged car rides on
constexpr u32 kCarState = 0x2c4;
constexpr u32 kLeastGripBits = 0x3f34fdf4;    // below it the car is off the ground: compared as ints

// A race camera.
constexpr u32 kCameraCar = 0x04, kCameraTargetCar = 0x08, kCameraView = 0x0c;
constexpr u32 kCameraPlace = 0x14, kCameraTarget = 0x20;
constexpr u32 kCameraZoom = 0x54;
constexpr u32 kCameraNode = 0x84;
constexpr u32 kCameraWasAirborne = 0xfc;
constexpr u32 kCameraAirWait = 0x10c;         // frames left to wait
constexpr u32 kCameraOwn110 = 0x110, kCameraOwn114 = 0x114, kCameraOwn118 = 0x118, kCameraOwn11c = 0x11c;
constexpr u32 kCameraOwn120 = 0x120, kCameraOwn124 = 0x124, kCameraOwn128 = 0x128;

// The race.
constexpr u32 kStartShown = 0x7d36a8, kStarted = 0x7cd960, kFrozen = 0x5600ec;
constexpr u32 kLookingBack = 0x79c4a0;        // u32[2]: each view's
constexpr u32 kViewHoldsNoTarget = 0x5e1010;  // [view * 8]: nonzero, the chase's target jumps
constexpr u32 kViewInTunnel = 0x5e1014;       // [view * 8]: frames the view's been in a tunnel
constexpr u32 kCarsByPlace = 0x5efac8;

/* The race not yet under way on the screen, or its cameras frozen. */
bool cameraHeld(const Arena& arena)
{
    if (arena.dword(kStartShown) != 0 && arena.dword(kStarted) == 0)
        return true;
    return arena.dword(kFrozen) != 0;
}

// ---------------------------------------------------------------------------
// Sine and cosine of the game's angle
// ---------------------------------------------------------------------------

/* 0x4ea970: sine to `sineAt`, then cosine to `cosineAt`, of the float at `angleAt` read
 * each time: the sine's place may be the angle's.  simcameras::host::sineCosine's work on the
 * game's floats. */
void sineCosineInto(Arena& arena, u32 angleAt, u32 sineAt, u32 cosineAt)
{
    nfs::App* const app = arena.app();
    frontend::simcameras::host::sineCosine(app, vertices::vec::floats(app, angleAt), vertices::vec::floats(app, sineAt),
                                     vertices::vec::floats(app, cosineAt));
}

// ---------------------------------------------------------------------------
// Vectors and matrices
// ---------------------------------------------------------------------------

}  // namespace

namespace frontend
{
namespace simcameras
{
namespace host
{
namespace
{

/* vectorByMatrix below on host pointers (this file's): the three floats at `v` by the nine at
 * `m`, to `out`, every read before any write. */
void vectorByMatrix(const float* v, const float* m, float* out)
{
    Float sum[3];
    for (u32 axis = 0; axis < 3; ++axis)
        sum[axis] = fp::mul(Float(v[0]), Float(m[axis]));
    for (u32 row = 1; row < 3; ++row)
        for (u32 axis = 0; axis < 3; ++axis)
            sum[axis] = fp::add(sum[axis], fp::mul(Float(v[row]), Float(m[3 * row + axis])));
    for (u32 axis = 0; axis < 3; ++axis)
        out[axis] = float(sum[axis]);
}

}  // namespace
}  // namespace host
}  // namespace simcameras
}  // namespace frontend

namespace
{

/* The three floats at `v` by the nine at `m`, to `out`: each row's three products, then
 * their sums, the first row first, as all the cameras inline it. */
void vectorByMatrix(Arena& arena, u32 v, u32 m, u32 out)
{
    nfs::App* const app = arena.app();
    frontend::simcameras::host::vectorByMatrix(vertices::vec::floats(app, v), vertices::vec::floats(app, m),
                                         vertices::vec::floats(app, out));
}

/* 0x4e0160: a by b, to `out`, which may be either (simcameras::host::cross on the game's floats). */
void crossProduct(Arena& arena, u32 a, u32 b, u32 out)
{
    nfs::App* const app = arena.app();
    frontend::simcameras::host::cross(vertices::vec::floats(app, a), vertices::vec::floats(app, b),
                                vertices::vec::floats(app, out));
}

/* The original's `imul edx; shl edx, 16; shr eax, 16; adc eax, edx`: a product in 16.16,
 * rounded by the last bit shifted out, in 32 bits. */
u32 fixedTimes(u32 a, u32 b)
{
    const std::uint64_t product = std::uint64_t(std::int64_t(s32(a)) * std::int64_t(s32(b)));
    const u32 low = u32(product), high = u32(product >> 32);
    return (high << 16) + (low >> 16) + ((low >> 15) & 1);
}

/* 0x4f4544: the three 16.16 ints at `a` by the nine at `m`, to `out`, a column at a time, a
 * 64-bit sum for each, read after the last was written: `out` may be either. */
void fixedMatrixTimesInto(const u32* a, const u32* m, u32* out)
{
    for (u32 column = 0; column < 3; ++column)
    {
        std::uint64_t sum = 0;
        for (u32 row = 0; row < 3; ++row)
            sum += std::uint64_t(std::int64_t(s32(a[row])) * std::int64_t(s32(m[3 * row + column])));
        out[column] = u32(sum >> 16);
    }
}

/* 0x4f44e0's copy: the nine ints at `from` turned over to `to`, the two apart. */
void fixedTransposeInto(const u32* from, u32* to)
{
    to[0] = from[0];
    to[1] = from[3];
    to[2] = from[6];
    to[3] = from[1];
    to[4] = from[4];
    to[5] = from[7];
    to[6] = from[2];
    to[7] = from[5];
    to[8] = from[8];
}

/* The game's 16.16 words at `address` in the arena, for these. */
u32* fixedWords(nfs::App* app, u32 address)
{
    return &app->getMemory<u32>(address);
}

// ---------------------------------------------------------------------------
// The race cameras
// ---------------------------------------------------------------------------

/* The original's absolute value, inline at each use: fldz; fcomp x, and the sign changed
 * only below 0, so that -0 stays -0 and a NaN stays as it is. */
float absolute(float value)
{
    return jumpsAbove(fp::compare(0.0, Float(value))) ? float(-Float(value)) : value;
}

/* A car off the ground, or on it again: how fast the two chase cameras follow, a float's
 * bits.  Off it, a wait begins (noting whether the car had left its wheels as it went); while
 * the wait lasts they stand still.  On the ground, the rate of the camera's own speed, and
 * unless the view looks back the offset (three floats, the caller's) damped by it. */
u32 chaseRate(Arena& arena, u32 camera, u32 car, float* offset)
{
    if (s32(arena.dword(car + kCarGrip)) < s32(kLeastGripBits))
    {
        if (arena.dword(camera + kCameraAirWait) == 0)
            arena.setDword(camera + kCameraWasAirborne, s32(arena.dword(car + kCarWheelsOff)) > 0 ? 1 : 0);
        arena.setDword(camera + kCameraAirWait, 3);
    }
    else if (arena.dword(camera + kCameraAirWait) == 0)
    {
        const u32 own = arena.dword(camera + kCameraOwn11c);
        const u32 rate = bitsOf(carstate::scaledWhereSet(arena.app(), camera, own));
        if (arena.dword(kLookingBack + arena.dword(camera + kCameraView) * 4) == 0)
            carstate::host::vectorDamped(arena.app(), car, arena.dword(camera + kCameraOwn120), offset);
        return rate;
    }
    arena.setDword(camera + kCameraAirWait, arena.dword(camera + kCameraAirWait) - 1);
    return 0;
}

/* The third float's sign turned over (the code's xor of its top byte), as a view looking back has
 * the offset. */
void turnSignOfThird(float* vector)
{
    u32 bits;
    std::memcpy(&bits, vector + 2, sizeof bits);
    bits ^= 0x80000000;
    std::memcpy(vector + 2, &bits, sizeof bits);
}

/* The end of the two chase cameras looking ahead: the target eases from where it was to the
 * point behind the car (it jumps there as a wait ends, or when the view holds none), the
 * camera stands at the car's place plus it.  The place and the point (three floats each) the
 * caller's; the target's start, the difference and its scaling locals. */
void chaseFollow(Arena& arena, u32 camera, u32 rate, const float* place, const float* point)
{
    nfs::App* const app = arena.app();
    float* const target = vertices::vec::floats(app, camera + kCameraTarget);
    float from[3], difference[3], scaled[3];
    if (arena.dword(camera + kCameraAirWait) == 1)
    {
        std::memcpy(from, point, sizeof from);
        arena.setDword(camera + kCameraAirWait, 0);
    }
    else if (arena.dword(kViewHoldsNoTarget + arena.dword(camera + kCameraView) * 8) != 0)
    {
        std::memcpy(from, point, sizeof from);
    }
    else
    {
        std::memcpy(from, target, sizeof from);
    }
    vertices::vec::offset<false>(1, point, from, difference);
    vertices::vec::scaleBy(1, difference, floatOf(rate), scaled);
    vertices::vec::offset<true>(1, from, scaled, target);
    vertices::vec::offset<true>(1, place, target, vertices::vec::floats(app, camera + kCameraPlace));
}

}  // namespace

/* 0x4243a0: behind the car, higher as its table says, set back by the car's size. */
void frontend::simcameras::cameraChase(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kDrivingLift = 0x2c0, kSizeShare = 0x536ecc;
    constexpr double kLiftUnit = 1.52587890625e-05;  // [0x536ebc]
    constexpr double kMostLift = 0.0001373291015625;  // [0x536ec4]
    constexpr double kLeastLift = 0x1.2p-13;

    float offset[3], point[3];
    std::memcpy(offset, vertices::vec::floats(app, camera + kCameraOwn110), sizeof offset);
    const u32 car = arena.dword(camera + kCameraCar);
    if (cameraHeld(arena))
        return;
    const u32 rate = chaseRate(arena, camera, car, offset);

    const Float lift = fp::mul(integerFrom(arena, arena.dword(car + kCarDriving) + kDrivingLift), Float(kLiftUnit));
    const Float added = jumpsBelow(fp::compare(lift, Float(kMostLift))) ? lift : Float(kLeastLift);
    offset[1] = float(fp::add(Float(offset[1]), added));
    const Float share = floatFrom(arena, kSizeShare);
    offset[1] = float(fp::add(fp::mul(floatFrom(arena, car + kCarLift), share), Float(offset[1])));
    offset[2] = float(fp::sub(Float(offset[2]), fp::mul(share, floatFrom(arena, car + kCarBack))));

    const bool back = arena.dword(kLookingBack + arena.dword(camera + kCameraView) * 4) != 0;
    if (back)
        turnSignOfThird(offset);
    simcameras::host::vectorByMatrix(offset, vertices::vec::floats(app, arena.dword(camera + kCameraCar) + kCarAxes), point);
    const u32 place = arena.dword(camera + kCameraCar) + kCarPlace;
    if (back)
        vertices::vec::offset<true>(1, vertices::vec::floats(app, place), point,
                                    vertices::vec::floats(app, camera + kCameraPlace));
    else
        chaseFollow(arena, camera, rate, vertices::vec::floats(app, place), point);
}

/* 0x424690: round the car (or what it rides on) on the race's clock. */
void frontend::simcameras::cameraOrbit(App* app, u32 camera)
{
    Arena arena(app);
    constexpr std::uint8_t kCarRides = 0x20;
    constexpr u32 kClock = 0x7d3684, kAcross = 0x536ed4, kUp = 0x536ed8, kAlong = 0x536edc;
    constexpr float kClockUnit = 0.00048828125f;  // [0x536ed0]

    u32 car = arena.dword(camera + kCameraCar);
    if (arena.byte(car + kCarFlags) & kCarRides)
        car = arena.dword(car + kCarTowed);
    const float x = arena.floatAt(car + kCarPlace), y = arena.floatAt(car + kCarPlace + 4), z = arena.floatAt(car + kCarPlace + 8);
    arena.setDword(camera + kCameraTargetCar, car);
    arena.setDword(camera + kCameraCar, car);
    if (cameraHeld(arena))
        return;

    const float angle = float(fp::mul(integerFrom(arena, kClock), Float(kClockUnit)));
    float sineOfAngle, cosineOfAngle;
    simcameras::host::sineCosine(app, &angle, &sineOfAngle, &cosineOfAngle);
    const Float sine = Float(sineOfAngle), cosine = Float(cosineOfAngle);
    store(arena, camera + kCameraPlace, fp::add(fp::mul(cosine, floatFrom(arena, kAcross)), Float(x)));
    store(arena, camera + kCameraPlace + 4, fp::add(fp::mul(sine, floatFrom(arena, kUp)), Float(y)));
    store(arena, camera + kCameraPlace + 8, fp::add(fp::mul(sine, floatFrom(arena, kAlong)), Float(z)));
}

/* 0x424740: behind the car and low, its own offset unless a tunnel has gone on past 32
 * frames, lower by how much the car's turned about two of its axes. */
void frontend::simcameras::cameraChaseLow(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kSizeShare = 0x536ee0, kCarTurnA = 0x4ec, kCarTurnB = 0x4f4;
    constexpr float kSmallerShare = 0.25f;  // [0x536ee4]
    constexpr float kDropUnit = 0.05f;  // [0x536ee8]
    constexpr float kMostDrop = 6.0f;  // [0x536eec]
    constexpr s32 kTunnelFrames = 0x20;
    constexpr u32 kTunnelUpBits = 0x3f800000, kTunnelBackBits = 0xc0500000;
    constexpr float kDropWhenMost = 6.0f;

    float offset[3], point[3], place[3];
    std::memcpy(offset, vertices::vec::floats(app, camera + kCameraOwn110), sizeof offset);
    const u32 car = arena.dword(camera + kCameraCar);
    std::memcpy(place, vertices::vec::floats(app, car + kCarPlace), sizeof place);
    if (cameraHeld(arena))
        return;

    if (s32(arena.dword(kViewInTunnel + arena.dword(camera + kCameraView) * 8)) > kTunnelFrames)
    {
        offset[0] = floatOf(0);
        offset[2] = floatOf(kTunnelBackBits);
        offset[1] = floatOf(kTunnelUpBits);
    }
    const u32 rate = chaseRate(arena, camera, car, offset);

    const Float share = floatFrom(arena, kSizeShare);
    offset[1] = float(fp::add(fp::mul(floatFrom(arena, car + kCarLift), share), Float(offset[1])));
    offset[2] = float(fp::sub(Float(offset[2]), fp::mul(share, floatFrom(arena, car + kCarBack))));

    // The larger of the two turns and a share of the smaller.
    const float turnA = absolute(arena.floatAt(car + kCarTurnA)), turnB = absolute(arena.floatAt(car + kCarTurnB));
    const float sum = float(jumpsAbove(fp::compare(Float(turnA), Float(turnB)))
                                ? fp::add(Float(turnA), Float(float(fp::mul(Float(turnB), Float(kSmallerShare)))))
                                : fp::add(Float(turnB), Float(float(fp::mul(Float(turnA), Float(kSmallerShare))))));
    const Float drop = fp::mul(Float(sum), Float(kDropUnit));
    const float dropped = jumpsAbove(fp::compare(drop, Float(kMostDrop))) ? kDropWhenMost : float(drop);
    offset[2] = float(fp::sub(Float(offset[2]), Float(dropped)));

    const bool back = arena.dword(kLookingBack + arena.dword(camera + kCameraView) * 4) != 0;
    if (back)
        turnSignOfThird(offset);
    simcameras::host::vectorByMatrix(offset, vertices::vec::floats(app, arena.dword(camera + kCameraCar) + kCarAxes), point);
    if (back)
        vertices::vec::offset<true>(1, place, point, vertices::vec::floats(app, camera + kCameraPlace));
    else
        chaseFollow(arena, camera, rate, place, point);
}

/* 0x424b50: round the car, the angle going on every so many frames. */
void frontend::simcameras::cameraCircleCar(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kRadiusAcross = kCameraOwn110, kHeight = kCameraOwn114, kRadiusAlong = kCameraOwn118, kStep = kCameraOwn11c;
    constexpr u32 kEvery = kCameraOwn120, kCount = kCameraOwn124, kAngle = kCameraOwn128;

    const u32 car = arena.dword(camera + kCameraCar);
    float place[3];
    std::memcpy(place, vertices::vec::floats(app, car + kCarPlace), sizeof place);
    if (cameraHeld(arena))
        return;

    if (s32(arena.dword(car + kCarGrip)) < s32(kLeastGripBits))
    {
        if (arena.dword(camera + kCameraAirWait) == 0)
        {
            arena.setDword(camera + kCameraWasAirborne, s32(arena.dword(car + kCarWheelsOff)) > 0 ? 1 : 0);
            vertices::vec::offset<false>(1, place, vertices::vec::floats(app, camera + kCameraPlace),
                                         vertices::vec::floats(app, camera + kCameraTarget));
        }
        arena.setDword(camera + kCameraAirWait, 0x40);
    }
    const u32 count = arena.dword(camera + kCount);
    arena.setDword(camera + kCount, count + 1);
    if (s32(count) > s32(arena.dword(camera + kEvery)))
    {
        const Float angle = fp::add(floatFrom(arena, camera + kStep), floatFrom(arena, camera + kAngle));
        arena.setDword(camera + kCount, 0);
        store(arena, camera + kAngle, angle);
    }
    float sineOfAngle, cosineOfAngle;
    simcameras::host::sineCosine(app, vertices::vec::floats(app, camera + kAngle), &sineOfAngle, &cosineOfAngle);
    const Float sine = Float(sineOfAngle), cosine = Float(cosineOfAngle);
    float offset[3], point[3];
    offset[0] = float(fp::mul(floatFrom(arena, camera + kRadiusAcross), cosine));
    offset[2] = float(fp::mul(floatFrom(arena, camera + kRadiusAlong), sine));
    offset[1] = float(fp::add(floatFrom(arena, camera + kHeight), sine));
    simcameras::host::vectorByMatrix(offset, vertices::vec::floats(app, arena.dword(camera + kCameraCar) + kCarAxes), point);
    vertices::vec::offset<true>(1, place, point, vertices::vec::floats(app, camera + kCameraPlace));
}

/* 0x424ce0: round the car by the player's keys, every other tick. */
void frontend::simcameras::cameraLookAround(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kTicks = 0x79c1a4, kKeysHeld = 0x55301c, kKeyTurn = 0x553020;
    constexpr float kAutoLeft = -0.001f;  // [0x536ef0]
    constexpr float kAutoRight = 0.001f;  // [0x536ef4]
    constexpr float kKeyUnit = 0.0001f;  // [0x536ef8]
    constexpr u32 kRadiusAcross = kCameraOwn110, kHeight = kCameraOwn114, kRadiusAlong = kCameraOwn118, kAuto = kCameraOwn11c;
    constexpr u32 kAngle = kCameraOwn120, kLastTick = kCameraOwn124;

    const u32 ticks = arena.dword(kTicks);
    if (s32(ticks - arena.dword(camera + kLastTick)) < 2)
        return;
    arena.setDword(camera + kLastTick, ticks);
    if (arena.dword(kKeysHeld) == 0 || arena.dword(kKeyTurn) != 0)
    {
        arena.setDword(camera + kAuto, 0);
        Float angle;
        if (arena.dword(kKeysHeld) != 0)
            angle = fp::add(fp::mul(integerFrom(arena, kKeyTurn), Float(kKeyUnit)), floatFrom(arena, camera + kAngle));
        else if (arena.dword(kKeyTurn) == u32(-1))
            angle = fp::add(floatFrom(arena, camera + kAngle), Float(kAutoLeft));
        else
            angle = fp::add(floatFrom(arena, camera + kAngle), Float(kAutoRight));
        store(arena, camera + kAngle, angle);
    }
    float sineOfAngle, cosineOfAngle;
    simcameras::host::sineCosine(app, vertices::vec::floats(app, camera + kAngle), &sineOfAngle, &cosineOfAngle);
    const Float sine = Float(sineOfAngle), cosine = Float(cosineOfAngle);
    float offset[3], point[3];
    offset[0] = float(fp::mul(floatFrom(arena, camera + kRadiusAcross), cosine));
    offset[2] = float(fp::mul(floatFrom(arena, camera + kRadiusAlong), sine));
    offset[1] = float(fp::add(floatFrom(arena, camera + kHeight), sine));
    const u32 car = arena.dword(camera + kCameraCar);
    simcameras::host::vectorByMatrix(offset, vertices::vec::floats(app, car + kCarAxes), point);
    vertices::vec::offset<true>(1, vertices::vec::floats(app, car + kCarPlace), point,
                                vertices::vec::floats(app, camera + kCameraPlace));
}

/* 0x424e30: at the side of the car, on the side its node says, the angle from a count of
 * the car's; it looks at where it stands. */
void frontend::simcameras::cameraSideOfCar(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kCarCount = 0x524, kCarNode = 0x1c;
    constexpr float kCountUnit = 0.0078125f;  // [0x536efc]
    constexpr float kCountBase = -0.25f;  // [0x536f00]
    constexpr u32 kRadiusAcross = kCameraOwn110, kHeight = kCameraOwn114, kRadiusAlong = kCameraOwn118, kAngle = kCameraOwn120;
    constexpr u32 kOneBits = 0x3f800000, kMinusOneBits = 0xbf800000;

    const u32 car = arena.dword(camera + kCameraCar);
    store(arena, camera + kAngle, fp::add(fp::mul(integerFrom(arena, car + kCarCount), Float(kCountUnit)), Float(kCountBase)));
    const float side = floatOf((arena.byte(car + kCarNode) & 1) ? kOneBits : kMinusOneBits);
    float sine, cosine;
    simcameras::host::sineCosine(app, vertices::vec::floats(app, camera + kAngle), &sine, &cosine);
    float offset[3], point[3];
    offset[0] = float(fp::mul(fp::mul(Float(cosine), Float(side)), floatFrom(arena, camera + kRadiusAcross)));
    offset[2] = float(fp::mul(floatFrom(arena, camera + kRadiusAlong), Float(sine)));
    std::memcpy(&offset[1], vertices::vec::floats(app, camera + kHeight), sizeof offset[1]);
    const u32 carNow = arena.dword(camera + kCameraCar);
    simcameras::host::vectorByMatrix(offset, vertices::vec::floats(app, carNow + kCarAxes), point);
    vertices::vec::offset<true>(1, vertices::vec::floats(app, carNow + kCarPlace), point,
                                vertices::vec::floats(app, camera + kCameraPlace));
    std::memcpy(vertices::vec::floats(app, camera + kCameraTarget), point, sizeof point);
}

/* 0x424f30: the camera's matrix eased, in quaternions, from the turn it holds towards the
 * one it has now, by its rate; the first time the turn is only noted.  At the second of two
 * passes while the first is the one running, the holding ends. */
void frontend::simcameras::cameraEaseTurn(App* app, u32 camera)
{
    using vertices::vec::floats;
    Arena arena(app);
    constexpr u32 kCameraMatrix = 0x2c, kHeld = kCameraOwn114, kHolds = kCameraOwn124, kRate = kCameraOwn128;
    constexpr u32 kPasses = 0x7cda58, kPass = 0x7cd94c;

    float now[4], eased[4];
    simviews::host::quatFromMatrix(app, floats(app, camera + kCameraMatrix), now);
    if (arena.dword(camera + kHolds) == 0)
    {
        std::memcpy(floats(app, camera + kHeld), now, sizeof now);
        arena.setDword(camera + kHolds, 1);
        return;
    }
    const u32 rate = arena.dword(camera + kRate);
    const u32 passes = arena.dword(kPasses);
    if (passes == 2 && s32(passes) > s32(arena.dword(kPass)))
    {
        arena.setDword(camera + kHolds, 0);
        return;
    }
    simviews::host::quatSlerp(app, floats(app, camera + kHeld), now, rate, eased);
    std::memcpy(floats(app, camera + kHeld), eased, sizeof eased);
    simviews::host::matrixFromQuat(app, eased, floats(app, camera + kCameraMatrix));
}

namespace
{

/* What 0x424fd0 and 0x425b40 begin with: the camera at the spot, and the distance from
 * its target car's place to the spot, asked once for its sign and once for itself. */
float cameraGoesTo(Arena& arena, u32 camera, u32 spot)
{
    copyDwords(arena, camera + kCameraPlace, spot, 3);
    const Float first = Float(frontend::simopponents::quickDistanceOf(
        arena.app(), arena.dword(camera + kCameraTargetCar) + kCarPlace, spot));
    const bool below = jumpsAbove(fp::compare(0.0, first));
    const Float second = Float(frontend::simopponents::quickDistanceOf(
        arena.app(), arena.dword(camera + kCameraTargetCar) + kCarPlace, spot));
    return float(below ? -second : second);
}

}  // namespace

/* 0x424fd0: the camera to the spot, the zoom the distance over the stack's float if that is
 * something and the distance is past it, else none. */
void frontend::simcameras::cameraMoveTowards(App* app, u32 camera, u32 spot, u32 near)
{
    Arena arena(app);
    const float distance = cameraGoesTo(arena, camera, spot);
    const u16 status = fp::compare(Float(distance), Float(floatOf(near)));
    if (jumpsAbove(status) && (near & 0x7fffffff) != 0)
        store(arena, camera + kCameraZoom, fp::div(Float(distance), Float(floatOf(near))));
    else
        arena.setDword(camera + kCameraZoom, 0);
}

/* cameraMoveTowards with the spot's three floats where the caller holds them: put at the camera's place
 * first, which holds the same floats then for the distances. */
void frontend::simcameras::host::cameraMoveTowards(App* app, u32 camera, const float* spot, u32 near)
{
    std::memcpy(vertices::vec::floats(app, camera + kCameraPlace), spot, 3 * sizeof(float));
    simcameras::cameraMoveTowards(app, camera, camera + kCameraPlace, near);
}

/* 0x425b40: the camera to the spot, the zoom the stack's base and rate at that distance.
 * Each fifth time it prints the two to a buffer it then forgets, the developers' trace. */
void frontend::simcameras::cameraGlideTowards(App* app, u32 camera, u32 spot, u32 base, u32 rate)
{
    Arena arena(app);
    constexpr u32 kCount = 0x553028, kFormat = 0x536f24;
    constexpr u32 kEveryFifth = 5;

    const float distance = cameraGoesTo(arena, camera, spot);
    const u32 count = arena.dword(kCount) + 1;
    const Float zoom = fp::add(fp::mul(Float(distance), Float(floatOf(rate))), Float(floatOf(base)));
    arena.setDword(kCount, count);
    store(arena, camera + kCameraZoom, zoom);
    if (count != kEveryFifth)
        return;

    const double shownDistance = double(distance), shownZoom = double(arena.floatAt(camera + kCameraZoom));
    u32 words[4];
    std::memcpy(words, &shownDistance, 8);
    std::memcpy(words + 2, &shownZoom, 8);
    // The text is only formatted for the developers' trace; nothing reads it.
    crt::host::format(app, kFormat, arena::Words{words[0], words[1], words[2], words[3]});
    arena.setDword(kCount, 0);
}

/* cameraGlideTowards with the spot where the caller holds it, as host::cameraMoveTowards. */
void frontend::simcameras::host::cameraGlideTowards(App* app, u32 camera, const float* spot, u32 base,
                                              u32 rate)
{
    std::memcpy(vertices::vec::floats(app, camera + kCameraPlace), spot, 3 * sizeof(float));
    simcameras::cameraGlideTowards(app, camera, camera + kCameraPlace, base, rate);
}

/* 0x425990: held to the car at the camera's offset, its third part's sign changed for good
 * each frame the view looks back; as the car leaves the ground the target noted, and a wait. */
void frontend::simcameras::cameraBesideCar(App* app, u32 camera)
{
    Arena arena(app);
    const u32 car = arena.dword(camera + kCameraCar);
    float place[3];
    std::memcpy(place, vertices::vec::floats(app, car + kCarPlace), sizeof place);
    if (s32(arena.dword(car + kCarGrip)) < s32(kLeastGripBits))
    {
        if (arena.dword(camera + kCameraAirWait) == 0)
        {
            arena.setDword(camera + kCameraWasAirborne, s32(arena.dword(car + kCarWheelsOff)) > 0 ? 1 : 0);
            vertices::vec::offset<false>(1, vertices::vec::floats(app, camera + kCameraPlace), place,
                                         vertices::vec::floats(app, camera + kCameraTarget));
        }
        arena.setDword(camera + kCameraAirWait, 0x40);
    }
    if (arena.dword(kLookingBack + arena.dword(camera + kCameraView) * 4) != 0)
        arena.setByte(camera + kCameraOwn118 + 3, arena.byte(camera + kCameraOwn118 + 3) ^ 0x80);
    float point[3];
    simcameras::host::vectorByMatrix(vertices::vec::floats(app, camera + kCameraOwn110),
                               vertices::vec::floats(app, arena.dword(camera + kCameraCar) + kCarAxes), point);
    vertices::vec::offset<true>(1, place, point, vertices::vec::floats(app, camera + kCameraPlace));
}

/* 0x425ab0: on the car, at the camera's offset. */
void frontend::simcameras::cameraOnCar(App* app, u32 camera)
{
    Arena arena(app);
    const u32 car = arena.dword(camera + kCameraCar);
    float point[3];
    simcameras::host::vectorByMatrix(vertices::vec::floats(app, camera + kCameraOwn110), vertices::vec::floats(app, car + kCarAxes),
                               point);
    vertices::vec::offset<true>(1, vertices::vec::floats(app, car + kCarPlace), point,
                                vertices::vec::floats(app, camera + kCameraPlace));
}

/* 0x426370: a mode about to step (its camera, the view, the mode): the frames
 * the view has both car and camera in a tunnel counted, and but for mode 8 the wait of that
 * mode's camera put back. */
void frontend::simcameras::cameraPrepare(App* app, u32 camera, u32 view, u32 mode)
{
    Arena arena(app);
    constexpr u32 kBesideRoadCameras = 0x552f08, kWaiting = 0x124, kCarNode = 0x1c;
    constexpr u32 kModeBesideRoad = 8;

    const u32 car = arena.dword(camera + kCameraCar);
    if (car != 0)
    {
        u32 inTunnel = trackdata::placeInTunnel(app, car + kCarPlace, arena.dword(car + kCarNode));
        if (inTunnel != 0)
            inTunnel = trackdata::placeInTunnel(app, camera + kCameraPlace,
                                                                       arena.dword(camera + kCameraNode));
        if (inTunnel != 0)
            arena.setDword(kViewInTunnel + view * 8, arena.dword(kViewInTunnel + view * 8) + 1);
        else
            arena.setDword(kViewInTunnel + view * 8, 0);
    }
    if (mode != kModeBesideRoad)
    {
        const u32 besideRoadCamera = arena.dword(kBesideRoadCameras + arena.dword(camera + kCameraView) * 4);
        arena.setDword(besideRoadCamera + kWaiting, 0);
    }
}

namespace
{

// ---------------------------------------------------------------------------
// The shared maths
// ---------------------------------------------------------------------------

}  // namespace

/* 0x4970c0: a vector of 16.16 made one long, in place: brought down until its squares fit,
 * the length from the square root's table by the sum's top bit, each part over it. */
nfs::u32 frontend::simcameras::fixedNormalise(App* app, u32 vector)
{
    return host::fixedNormalise(app, fixedWords(app, vector));
}

nfs::u32 frontend::simcameras::host::fixedNormalise(App* app, u32* vector)
{
    constexpr s32 kMostPart = 0x1000000;
    constexpr u32 kMostSquares = 0x40000000;
    constexpr u32 kRootScale = 0x5661c4, kRootBase = 0x566248;

    s32 x = s32(vector[0]), y = s32(vector[1]), z = s32(vector[2]);
    const auto over = [](s32 part) {
        // neg, on 0x80000000 too, which stays below and so passes.
        const u32 size = part > 0 ? u32(part) : 0u - u32(part);
        return s32(size) > kMostPart;
    };
    while (over(x) || over(y) || over(z))
    {
        x >>= 1;
        y >>= 1;
        z >>= 1;
    }
    u32 xx = fixedTimes(u32(x), u32(x));
    u32 yy = fixedTimes(u32(y), u32(y));
    u32 zz = fixedTimes(u32(z), u32(z));
    while ((xx >> 2) + (yy >> 2) + (zz >> 2) > kMostSquares)
    {
        x >>= 1;
        y >>= 1;
        z >>= 1;
        xx = fixedTimes(u32(x), u32(x));
        yy = fixedTimes(u32(y), u32(y));
        zz = fixedTimes(u32(z), u32(z));
    }
    u32 length = xx + yy + zz;
    if (length != 0)
    {
        const u32 top = u32(31 - __builtin_clz(length));
        const std::uint64_t scaled = std::uint64_t(length) * app->getMemory<u32>(kRootScale + top * 4);
        length = u32(scaled >> 16) + app->getMemory<u32>(kRootBase + top * 4);
    }
    if (length == 0)
        return 0;
    // Two divisions of 64 bits by 32, whole part then fraction, as idiv's low halves.
    const auto over16 = [&](s32 part) {
        const std::int64_t by = s32(length);
        const u32 whole = u32(std::int64_t(part) / by);
        const s32 rest = s32(std::int64_t(part) % by);
        return u32((std::int64_t(rest) * 0x10000) / by) + (whole << 16);
    };
    vector[0] = over16(x);
    vector[1] = over16(y);
    const u32 lastPart = over16(z);
    vector[2] = lastPart;
    return lastPart;
}

/* 0x4969c0: the height of the stack's point dropped onto the plane through the stack's
 * origin that the matrix eax holds flat: to the matrix's frame, its second part cleared,
 * back; the y of that, in eax. */
nfs::u32 frontend::simcameras::trackPointOnPlane(App* app, u32 matrix, u32 words)
{
    return host::trackPointOnPlane(fixedWords(app, matrix), fixedWords(app, words));
}

nfs::u32 frontend::simcameras::host::trackPointOnPlane(const u32* m, u32* words)
{
    u32* const origin = words;
    u32* const point = words + 3;
    for (u32 i = 0; i < 3; ++i)
        point[i] = point[i] - origin[i];
    u32 turned[9], local[3], back[3];
    fixedTransposeInto(m, turned);
    fixedMatrixTimesInto(point, turned, local);
    local[1] = 0;
    fixedMatrixTimesInto(local, m, back);
    return back[1] + origin[1];
}

/* 0x496a50: a frame from a triangle's three points at eax: its middle point to the first,
 * the normal, to the third, each made one long, to edx; any of no length, the identity. */
nfs::u32 frontend::simcameras::frameOfTriangle(App* app, u32 points, u32 out)
{
    using vertices::vec::floats;
    const std::optional<u16> none = host::frameOfTriangle(app, floats(app, points), floats(app, out));
    // With a vector of no length the compare's status word; none of its callers reads the result.
    return none ? u32(*none) : out;
}

std::optional<u16> frontend::simcameras::host::frameOfTriangle(App* app, const float* points, float* out)
{
    constexpr u32 kIdentity = 0x564498;
    float toFirst[3], toThird[3], normal[3];
    for (u32 i = 0; i < 3; ++i)
        toFirst[i] = float(fp::sub(Float(points[i]), Float(points[3 + i])));
    for (u32 i = 0; i < 3; ++i)
        toThird[i] = float(fp::sub(Float(points[6 + i]), Float(points[3 + i])));
    simcameras::host::cross(toFirst, toThird, normal);
    for (float* const vector : { toFirst, normal, toThird })
    {
        const float length = vertices::vec::normalise(vector);
        const u16 status = fp::compare(0.0, Float(length));
        if (jumpsEqual(status))
        {
            std::memcpy(out, vertices::vec::floats(app, kIdentity), 9 * sizeof(float));
            return status;
        }
    }
    std::memcpy(out, toFirst, sizeof toFirst);
    std::memcpy(out + 3, normal, sizeof normal);
    std::memcpy(out + 6, toThird, sizeof toThird);
    return std::nullopt;
}

/* 0x4c9bc0: the place edx lanes across the slice eax, in floats to esi: the slice's centre,
 * out along its side by the lane's share (0x4c9a80), by half the road's width at that side,
 * one way or the other as ebx says; put on the track (0x420650). */
nfs::u32 frontend::simcameras::placeInLane(App* app, u32 index, u32 lane, u32 away, u32 out)
{
    host::placeInLane(app, index, lane, away, vertices::vec::floats(app, out));
    return out;
}

void frontend::simcameras::host::placeInLane(App* app, u32 index, u32 lane, u32 away, float* out)
{
    Arena arena(app);
    constexpr u32 kSlices = 0x5dd948, kSliceBytes = 36;
    constexpr u32 kSliceSideBytes = 0x15, kSliceWidthNear = 0x17, kSliceWidthFar = 0x1b;
    constexpr s32 kFirstFarLane = 7;
    constexpr u32 kWidthUnit = 0x18000;
    constexpr double kScale = 1.52587890625e-05;  // [0x540358]
    constexpr u32 kPlaceDwords = 0x78 / 4;  // a place on the track

    const u32 offset = index * kSliceBytes;
    const u32 slice = arena.dword(kSlices) + offset;
    const u32 centre[3] = { arena.dword(slice), arena.dword(slice + 4), arena.dword(slice + 8) };
    u32 side[3];
    for (u32 i = 0; i < 3; ++i)
        side[i] = u32(s32(arena.dword(slice + kSliceSideBytes + i)) >> 24) << 9;

    const u32 share = racetick::laneOffset(app, index, lane);
    u32 point[3];
    for (u32 i = 0; i < 3; ++i)
        point[i] = centre[i] + fixedTimes(share, side[i]);

    const u32 sliceNow = arena.dword(kSlices) + offset;
    const u32 width = u32(arena.byte(sliceNow + (s32(lane) < kFirstFarLane ? kSliceWidthNear : kSliceWidthFar))) << 15;
    s32 across = s32(fixedTimes(width, kWidthUnit));
    if (away == 0)
        across = s32(0u - u32(across));
    const u32 half = u32(across / 2);
    for (u32 i = 0; i < 3; ++i)
        point[i] = point[i] + fixedTimes(half, side[i]);

    /* 0x420650 (placeAt): the point's three 16.16 words put on the track, its y written over, as
     * the code reads them back with fild.  Not 0x4205a0 (snapPlace), which takes floats: handed
     * these words as floats it gave back float bits, read as 16.16 -- both ends of a spike strip
     * the same point far off the road, a strip of no width, never drawn and never hit. */
    u32 record[kPlaceDwords];
    trackdata::host::placeAt(app, point, 1u, index, record);

    const Float scale = Float(kScale);
    const Float x = fp::mul(Float(s32(point[0])), scale);
    const Float y = fp::mul(Float(s32(point[1])), scale);
    const Float z = fp::mul(scale, Float(s32(point[2])));
    const float placed[3] = { float(x), float(y), float(z) };
    std::memcpy(out, placed, sizeof placed);
}

namespace
{

// ---------------------------------------------------------------------------
// The race's list of tasks
// ---------------------------------------------------------------------------

/* A list: its most entries, its count, from +8 entries of 16 bytes, priority first, then the
 * function and its argument.  An unused one's priority is 0x7ffe. */
constexpr u32 kListCount = 4, kListEntries = 8, kEntryBytes = 16;
constexpr u32 kEntryPriority = 0, kEntryFunction = 4, kEntryArgument = 8;

}  // namespace

/* 0x4be1f0: a list for edx entries, from the game's memory. */
nfs::u32 frontend::simcameras::taskListNew(App* app, u32 most)
{
    Arena arena(app);
    constexpr u32 kName = 0x5401b0, kHeaderBytes = 0x18, kUnused = 0x7ffe;

    const u32 list = ea::reserved(app, kName, (most << 4) + kHeaderBytes, 0);
    arena.setDword(list + kListCount, 0);
    arena.setDword(list, most);
    for (s32 i = 0; i < s32(arena.dword(list)); ++i)
    {
        const u32 entry = list + kListEntries + u32(i) * kEntryBytes;
        arena.setDword(entry + kEntryPriority, kUnused);
        arena.setDword(entry + kEntryFunction, 0);
    }
    return list;
}

/* 0x4be250: a task and its argument put in by priority, before the first of a greater
 * one, those after it moved up.  The registers left are the walk's. */
nfs::u32 frontend::simcameras::taskListAdd(App* app, u32 list, RaceTask task, u32 argument, u32 priority)
{
    Arena arena(app);
    const u32 count = arena.dword(list + kListCount) + 1;
    arena.setDword(list + kListCount, count);
    s32 slot = 0;
    for (s32 i = 0; i < s32(arena.dword(list + kListCount)); ++i)
    {
        slot = i;
        if (s32(priority) >= s32(arena.dword(list + kListEntries + u32(i) * kEntryBytes + kEntryPriority)))
            continue;
        s32 last = s32(arena.dword(list + kListCount) - 1);
        while (last > i)
        {
            copyDwords(arena, list + kListEntries + u32(last) * kEntryBytes, list + kListEntries + u32(last - 1) * kEntryBytes, 4);
            --last;
        }
        break;
    }
    const u32 entry = list + kListEntries + u32(slot) * kEntryBytes;
    arena.setDword(entry + kEntryPriority, priority);
    arena.setDword(entry + kEntryFunction, u32(task));
    arena.setDword(entry + kEntryArgument, argument);
    return argument;
}

namespace
{

constexpr u32 kRaceTasksA = 0x7d3690, kRaceTasksB = 0x7d368c;

}  // namespace

/* 0x4c45f0: the race opened: its flags cleared; once only, its lists and all its parts set up. */
void frontend::simcameras::raceOpen(App* app)
{
    Arena arena(app);
    constexpr u32 kFlagsOff[] = { 0x7d3694, 0x7d369c, 0x7d36a0, 0x7d36a8, 0x7d36ac, 0x7d36b0, 0x7d36a4, 0x7d3680, 0x7d3684 };
    constexpr u32 kFlagOn = 0x7d3698;
    constexpr u32 kNameA = 0x5401ec, kNameB = 0x5401f4, kFormat = 0x5401fc, kGlyphsDirectory = 0x7a2934;
    constexpr u32 kAlreadyOpen = 0x55e88c;
    constexpr u32 kMostTasks = 0x90, kCarLoadPriority = 8;

    for (const u32 flag : kFlagsOff)
        arena.setDword(flag, 0);
    arena.setDword(kFlagOn, 1);
    raceloading::stopCheck(app);
    if (arena.dword(kAlreadyOpen) != 0)
        return;
    arena.setDword(kRaceTasksA, taskListNew(app, kMostTasks));
    arena.setDword(kRaceTasksB, taskListNew(app, kMostTasks));
    taskListAdd(app, arena.dword(kRaceTasksA), RaceTask::RaceCarsUpdated, 0, kCarLoadPriority);
    raceloading::stopCheck(app);
    {
        const std::string path = crt::host::format(app, kFormat, arena::Words{kGlyphsDirectory});
        // The glyphs' loader takes the path by address: in the arena while it runs.
        const arena::LocalText pathText(app, path.c_str());
        port::view::glyphResourceAt(app, pathText.address(), 0u);
    }
    raceloading::stopCheck(app);
    collide::seedTheHash(arena.app(), gameSettings(arena).raceSeed);
    raceloading::stopCheck(app);
    raceload::carTasksAdded(app);
    raceloading::stopCheck(app);
    controls::raceForcesStarted(app);
    raceloading::stopCheck(app);
    // Each called in turn, as the code calls them.  The empty hooks the code calls between them --
    // 0x404660, 0x401220, 0x40c150, 0x408ad0 and 0x404c40 (push ebp, mov ebp, esp, pop ebp, ret) -- do
    // nothing and are left out.
    aidrive::tuneDriving(app);
    aiplan::setupTuning(app);
    aiplan::keepTrafficSide(app);
    airace::radioOnOf(app);
    pursuit::namePhrasesOf(app);
    renderobjects::conesLoad(app);
    raceClearA(app);
    raceloop::standingsStart(app);
    port::raceSoundInitOf(app);
    menulists::racePauseMenuBegin(app);
    raceAddTasks(app);
}

/* 0x4c4740: the race started again: the HUD's pane put back if one was copied, its flags
 * cleared, all its parts told. */
void frontend::simcameras::raceRestart(App* app)
{
    Arena arena(app);
    constexpr u32 kPaneCopied = 0x7d3694, kPaneBytes = 0x1a4;
    constexpr u32 kFlagsOff[] = { 0x7d36a0, 0x7d36a8, 0x7d36ac, 0x7d36b0, 0x7d36a4, 0x7d3680, 0x7d3684, 0x7d369c };
    constexpr u32 kTickNow = 0x79c4ac, kTickAtStart = 0x7d3688;

    if (arena.dword(kPaneCopied) != 0)
    {
        // By address: it leaves edx, which the calls below hand on.
        ea::moveMemory(app, SETTINGS_ADDRESS(hud), SETTINGS_ADDRESS(hud[6]), kPaneBytes);
        arena.setDword(kPaneCopied, 0);
    }
    const u32 kind = gameSettings(arena).replayMode;
    for (const u32 flag : kFlagsOff)
        arena.setDword(flag, 0);
    if (kind == 0)
        gameSettings(arena).lastTickRaced = 0;
    collide::seedTheHash(arena.app(), gameSettings(arena).raceSeed);
    // Each called in turn, as the code calls them.  The empty hooks the code calls between them --
    // 0x401230, 0x40c140, 0x408ae0, 0x404650 and 0x405fb0 (push ebp, mov ebp, esp, pop ebp, ret) -- do
    // nothing and are left out.
    raceloading::copKeepLight(app);
    raceload::restartCars(app);
    aiplan::cacheRoad(app);
    aiplan::clearSensed(app);
    airace::numberCops(app);
    airace::setCatchUpSpeed(app);
    airace::initPursuitsOf(app);
    renderobjects::conesReset(app);
    raceClearB(app);
    simeffects::effectsReset(app);
    raceloop::standingsStart(app);
    controls::forcesStoppedOrActuatorsOn(app);
    const u32 tick = arena.dword(kTickNow);
    arena.setDword(kTickAtStart, tick);
}

/* 0x4c7bd0: on a network, the frame's packet: 0xb, this player, the frame, a stamp, its
 * controls and every car's last; or, a game that does not send all its cars, those kept by
 * frame in a ring of 20 under the lock.  A player past the race's end is told on. */
void frontend::simcameras::netSendPlace(App* app, u32 halfFrame)
{
    Arena arena(app);
    constexpr u32 kThisPlayer = 0x7a2276, kSendsAll = 0x7a22da;
    constexpr u32 kNetCars = 0x5efb88, kCarStamp = 8;
    constexpr u32 kLock = 0x560114;
    constexpr u32 kRingFrames = 0x7dd120, kRingCars = 0x7dd110, kRingBytes = 20;
    constexpr s32 kRingLength = 20;
    constexpr u32 kPacketType = 0x0b, kWholePacket = 0x1c, kShortPacket = 0x0e, kMostCars = 7;
    constexpr u32 kLocalStamp = 0x08, kLocalCars = 0x0c;
    constexpr u32 kFinished = 3;

    if (s32(gameSettings(arena).replayMode) > 1)
        return;
    const u32 players = gameSettings(arena).playMode;
    if (players == 1 || players == 0 || gameSettings(arena).networkGame == 0)
        return;

    // The packet, as sent: its type, the player, the half frame, a stamp, then the cars' words.
    std::uint8_t packet[0x20] = {};
    const auto putWord = [&](u32 at, u32 value) {
        const std::uint16_t word = std::uint16_t(value);
        std::memcpy(packet + at, &word, sizeof word);
    };
    packet[0] = kPacketType;
    packet[1] = arena.byte(kThisPlayer + 2);
    std::memcpy(packet + 4, &halfFrame, sizeof halfFrame);
    {
        // The stamp: netsession::packControls writes it by arena address.
        const arena::Locals stamp(app, 4);
        netsession::packControls(app, stamp.address());
        std::memcpy(packet + kLocalStamp, &app->getMemory<std::uint8_t>(stamp.address()), 4);
    }
    const u32 player = u32(s32(arena.dword(kThisPlayer)) >> 16);
    std::uint8_t controlsTaken[4] = {};
    controls::controlsCopied(app, player, controlsTaken);
    packet[kLocalCars] = controlsTaken[3];

    u32 bytes;
    if (arena.word(kSendsAll) != 0)
    {
        for (s32 i = 0; i < s32(gameSettings(arena).opponentCount); ++i)
        {
            const u32 car = arena.dword(kNetCars + u32(i) * 4);
            putWord(kLocalCars + 2 * u32(i + 1), arena.word(car + kCarStamp));
        }
        bytes = kWholePacket - 2 * (kMostCars - gameSettings(arena).opponentCount);
    }
    else
    {
        const u32 slot = u32((s32(halfFrame) >> 5) % kRingLength);
        fe::enterLock(arena, arena.dword(kLock));
        arena.setDword(kRingFrames + slot * kRingBytes, halfFrame);
        for (s32 i = 0; i < s32(gameSettings(arena).opponentCount); ++i)
        {
            const u32 car = arena.dword(kNetCars + u32(i) * 4);
            arena.setWord(kRingCars + slot * kRingBytes + 2 * u32(i), arena.word(car + kCarStamp));
        }
        fe::leaveLock(arena, arena.dword(kLock));
        bytes = kShortPacket;
    }
    ea::host::packetSent(app, 0, packet, bytes);
    const u32 car = arena.dword(kCarsByPlace + gameSettings(arena).localPlayer * 4);
    if (arena.dword(car + kCarState) != kFinished)
        return;
    netsession::sendPlayerGone(app, gameSettings(arena).localPlayer);
}

/* 0x485880: the HUD's six panes to their defaults, after the screen's own (0x485680). */
nfs::u32 frontend::simcameras::hudDefaults(App* app)
{
    Arena arena(app);
    constexpr u32 kPaneBytes = 0x1a4;
    constexpr u32 kDriverType = 0x7a3a58;
    constexpr std::uint8_t kDriverFlagTwo = 0x02;
    constexpr u32 kFourBits = 0x40800000, kOneBits = 0x3f800000;

    frontend::hudedit::loadDefaults(app);
    const u32 one = 1;
    gameSettings(arena).cameraMode[0] = one;
    gameSettings(arena).cameraMode[1] = one;
    const bool flagTwo = (arena.byte(kDriverType) & kDriverFlagTwo) != 0;
    const u32 style = gameSettings(arena).language != 0 ? 3 : 1;
    for (u32 i = 0; i < 6; ++i)
    {
        HudRecord& pane = gameSettings(arena).hud[i];
        const bool odd = (i & 1) != 0;
        pane.shown = one;
        pane.opponentName = i == 0 ? (flagTwo ? 1 : 0) : odd ? 0 : one;
        const u32 firstTwo = i < 2 && !flagTwo ? 1 : 0;
        pane.opponentList = firstTwo;
        pane.rearView = firstTwo;
        pane.mapScaleBits = odd ? kOneBits : kFourBits;
        pane.splitTimeForm = 3;
        pane.speedometerForm = style;
        pane.tachometerForm = 1;
        pane.mapStyle = odd ? 2 : 1;
    }
    return 2;
}

namespace
{

/* The nine floats a turn about an axis reads: its own if it writes elsewhere, a copy (`copy`) if it turns
 * one in place. */
const float* turnSource(const float* matrix, const float* out, float (&copy)[9])
{
    if (matrix != out)
        return matrix;
    std::memcpy(copy, out, sizeof copy);
    return copy;
}

/* The bits of the float at `at`, as mov dword moves them. */
u32 wordAt(const float* at)
{
    u32 bits;
    std::memcpy(&bits, at, sizeof bits);
    return bits;
}

void putWord(float* at, u32 bits)
{
    std::memcpy(at, &bits, sizeof bits);
}

/* 0x4ea930's and 0x4ea950's: the x87's whole width, not rounded. */
Float sineOf(nfs::App* app, float angle)
{
    constexpr u32 kSineUnit = 0x54b6b0;
    return fp::sin(fp::mul(Float(angle), Float(app->getMemory<double>(kSineUnit))));
}

Float cosineOf(nfs::App* app, float angle)
{
    constexpr u32 kCosineUnit = 0x54b6b8;
    return fp::cos(fp::mul(Float(angle), Float(app->getMemory<double>(kCosineUnit))));
}

}  // namespace

/* 0x4c9d70, 0x4c9db0: the 0x280 bytes at 0x7dd850 cleared, as a race opens and starts again. */
nfs::u32 frontend::simcameras::raceClearB(App* app)
{
    Arena arena(app);
    constexpr u32 kBlock = 0x7dd850, kBytes = 0x280;
    return ea::clearBytes(arena.app(), kBlock, kBytes);
}

// ---------------------------------------------------------------------------
// The shared maths
// ---------------------------------------------------------------------------

/* 0x4e0090: the length of edx less eax (0x4e06a0), on the x87.  The code leaves in eax the
 * difference's address in its frame, which no caller reads: 0 here. */
nfs::u32 frontend::simcameras::vectorDistance(App* app, u32 from, u32 to, nfs::ExtendedResult& length)
{
    const Arena arena(app);
    float difference[3];
    for (u32 i = 0; i < 3; ++i)
        difference[i] = float(fp::sub(floatFrom(arena, to + 4 * i), floatFrom(arena, from + 4 * i)));
    length = vertices::vec::length(difference);
    return 0;
}

/* 0x4e0110: a matrix turned over, eax to edx, which may be the same: the order of the
 * moves is what lets it. */
nfs::u32 frontend::simcameras::transpose(App* app, u32 from, u32 to)
{
    vertices::vec::transpose(vertices::vec::floats(app, from), vertices::vec::floats(app, to));
    return from;
}

/* 0x4e0160's work on host pointers: a by b, to `out`, which may be either -- every product
 * read before the first write. */
void frontend::simcameras::host::cross(const float* a, const float* b, float* out)
{
    const Float x1 = fp::mul(Float(a[1]), Float(b[2]));
    const Float y1 = fp::mul(Float(a[2]), Float(b[0]));
    const Float z1 = fp::mul(Float(a[0]), Float(b[1]));
    const Float x2 = fp::mul(Float(a[2]), Float(b[1]));
    const Float y2 = fp::mul(Float(a[0]), Float(b[2]));
    const Float z2 = fp::mul(Float(a[1]), Float(b[0]));
    const Float x = fp::sub(x1, x2);
    const Float y = fp::sub(y1, y2);
    const Float z = fp::sub(z1, z2);
    out[0] = float(x);
    out[1] = float(y);
    out[2] = float(z);
}

/* 0x4e0160: a by b, to ebx. */
nfs::u32 frontend::simcameras::cross(App* app, u32 a, u32 b, u32 out)
{
    Arena arena(app);
    crossProduct(arena, a, b, out);
    return a + 0x0c;
}

/* 0x4e01a0: the cross product made one long (0x4e01c0), to ebx.  The code leaves in eax the
 * product's address in its frame, which no caller reads: 0 here. */
nfs::u32 frontend::simcameras::unitCross(App* app, u32 a, u32 b, u32 out)
{
    host::unitCross(vertices::vec::floats(app, a), vertices::vec::floats(app, b), vertices::vec::floats(app, out));
    return 0;
}

void frontend::simcameras::host::unitCross(const float* a, const float* b, float* out)
{
    float product[3];
    cross(a, b, product);
    vertices::vec::unit(product, out);
}

/* 0x4ea930, 0x4ea950: the sine, the cosine, of the stack's float, on the x87. */
nfs::ExtendedResult frontend::simcameras::sineValue(App* app, u32 angle)
{
    constexpr u32 kSineUnit = 0x54b6b0;
    return fp::sin(fp::mul(Float(floatOf(angle)), Float(app->getMemory<double>(kSineUnit))));
}

nfs::ExtendedResult frontend::simcameras::cosineValue(App* app, u32 angle)
{
    constexpr u32 kCosineUnit = 0x54b6b8;
    return fp::cos(fp::mul(Float(floatOf(angle)), Float(app->getMemory<double>(kCosineUnit))));
}

/* 0x4ea970's work on host pointers: 0x4ea930's sine to `sine`, then 0x4ea950's cosine to
 * `cosine`, of the float at `angle` read each time -- `sine` may be `angle`. */
void frontend::simcameras::host::sineCosine(App* app, const float* angle, float* sine, float* cosine)
{
    *sine = float(sineValue(app, bitsOf(*angle)));
    *cosine = float(cosineValue(app, bitsOf(*angle)));
}

/* 0x4ea970: the sine and the cosine of the float at eax, to edx and ebx. */
nfs::u32 frontend::simcameras::sineCosine(App* app, u32 angleAt, u32 sineAt, u32 cosineAt)
{
    Arena arena(app);
    sineCosineInto(arena, angleAt, sineAt, cosineAt);
    return angleAt;
}

/* 0x4ea9c0: the angle of the stack's two floats in the game's units, on the x87. */
nfs::ExtendedResult frontend::simcameras::angleOfFloatsValue(App* app, u32 first, u32 second)
{
    constexpr u32 kUnitsPerRadian = 0x54b6c0;
    Arena arena(app);
    // IF@DATAN2's work (0x4e06d9): fpatan's angle of the first over the second.
    return fp::mul(fp::atan(floatOf(second), floatOf(first)), doubleAt(arena, kUnitsPerRadian));
}

/* 0x4ea9e0: the matrix at eax turned by the stack's angle about its first row, to the
 * stack's second. */
nfs::u32 frontend::simcameras::rotateX(App* app, u32 matrix, u32 angleBits, u32 out)
{
    return host::rotateX(app, vertices::vec::floats(app, matrix), angleBits, vertices::vec::floats(app, out));
}

nfs::u32 frontend::simcameras::host::rotateX(App* app, const float* matrix, u32 angleBits, float* out)
{
    float copy[9];
    const float* const m = turnSource(matrix, out, copy);
    const float angle = floatOf(angleBits);
    const Float s = Float(float(sineOf(app, angle))), c = Float(float(cosineOf(app, angle)));
    putWord(out, wordAt(m));
    putWord(out + 1, wordAt(m + 1));
    const u32 result = wordAt(m + 2);
    putWord(out + 2, result);
    for (u32 i = 0; i < 3; ++i)
        out[3 + i] = float(fp::add(fp::mul(Float(m[3 + i]), c), fp::mul(Float(m[6 + i]), s)));
    for (u32 i = 0; i < 3; ++i)
        out[6 + i] = float(fp::sub(fp::mul(Float(m[6 + i]), c), fp::mul(Float(m[3 + i]), s)));
    return result;
}

/* 0x4eaab0: about its second row. */
nfs::u32 frontend::simcameras::rotateY(App* app, u32 matrix, u32 angleBits, u32 out)
{
    return host::rotateY(app, vertices::vec::floats(app, matrix), angleBits, vertices::vec::floats(app, out));
}

nfs::u32 frontend::simcameras::host::rotateY(App* app, const float* matrix, u32 angleBits, float* out)
{
    float copy[9];
    const float* const m = turnSource(matrix, out, copy);
    const float angle = floatOf(angleBits);
    const Float s = Float(float(sineOf(app, angle))), c = Float(float(cosineOf(app, angle)));
    out[0] = float(fp::sub(fp::mul(Float(m[0]), c), fp::mul(Float(m[6]), s)));
    out[1] = float(fp::sub(fp::mul(Float(m[1]), c), fp::mul(Float(m[7]), s)));
    out[2] = float(fp::sub(fp::mul(Float(m[2]), c), fp::mul(Float(m[8]), s)));
    putWord(out + 3, wordAt(m + 3));
    putWord(out + 4, wordAt(m + 4));
    const u32 result = wordAt(m + 5);
    putWord(out + 5, result);
    out[6] = float(fp::add(fp::mul(Float(m[6]), c), fp::mul(Float(m[0]), s)));
    out[7] = float(fp::add(fp::mul(Float(m[1]), s), fp::mul(Float(m[7]), c)));
    out[8] = float(fp::add(fp::mul(Float(m[2]), s), fp::mul(Float(m[8]), c)));
    return result;
}

/* 0x4eab80: about its third row. */
nfs::u32 frontend::simcameras::rotateZ(App* app, u32 matrix, u32 angleBits, u32 out)
{
    return host::rotateZ(app, vertices::vec::floats(app, matrix), angleBits, vertices::vec::floats(app, out));
}

nfs::u32 frontend::simcameras::host::rotateZ(App* app, const float* matrix, u32 angleBits, float* out)
{
    float copy[9];
    const float* const m = turnSource(matrix, out, copy);
    const float angle = floatOf(angleBits);
    const Float s = Float(float(sineOf(app, angle))), c = Float(float(cosineOf(app, angle)));
    out[0] = float(fp::add(fp::mul(Float(m[3]), s), fp::mul(Float(m[0]), c)));
    out[1] = float(fp::add(fp::mul(Float(m[1]), c), fp::mul(Float(m[4]), s)));
    out[2] = float(fp::add(fp::mul(Float(m[2]), c), fp::mul(Float(m[5]), s)));
    for (u32 i = 0; i < 3; ++i)
        out[3 + i] = float(fp::sub(fp::mul(Float(m[3 + i]), c), fp::mul(Float(m[i]), s)));
    putWord(out + 6, wordAt(m + 6));
    putWord(out + 7, wordAt(m + 7));
    const u32 result = wordAt(m + 8);
    putWord(out + 8, result);
    return result;
}

/* 0x4f44e0: nine ints turned over, eax to edx; the two the same, in place. */
nfs::u32 frontend::simcameras::fixedTranspose(App* app, u32 from, u32 to)
{
    Arena arena(app);
    if (from != to)
    {
        fixedTransposeInto(fixedWords(app, from), fixedWords(app, to));
        return arena.dword(from + 0x20);
    }
    u32 swapped = 0;
    for (const auto& pair : { std::array<u32, 2>{ 0x04, 0x0c }, std::array<u32, 2>{ 0x08, 0x18 }, std::array<u32, 2>{ 0x14, 0x1c } })
    {
        const u32 first = arena.dword(from + pair[0]);
        swapped = arena.dword(from + pair[1]);
        arena.setDword(from + pair[1], first);
        arena.setDword(from + pair[0], swapped);
    }
    return from;
}

/* 0x4f4544: three 16.16 ints by nine, to `out`. */
void frontend::simcameras::fixedMatrixTimes(App* app, u32 a, u32 m, u32 out)
{
    fixedMatrixTimesInto(fixedWords(app, a), fixedWords(app, m), fixedWords(app, out));
}

// ---------------------------------------------------------------------------
// The race's list of tasks
// ---------------------------------------------------------------------------

/* 0x4bc910: the cameras' step and the HUD's, on the race's second list, at 100. */
nfs::u32 frontend::simcameras::raceAddTasks(App* app)
{
    constexpr u32 kPriority = 0x64;
    Arena arena(app);
    taskListAdd(app, arena.dword(kRaceTasksB), RaceTask::CamerasStep, 0, kPriority);
    return taskListAdd(app, arena.dword(kRaceTasksB), RaceTask::MoveParticles, 0, kPriority);
}

/* 0x4bc8e0: out of the race's frame: its end, the game kept alive, a flag down. */
nfs::u32 frontend::simcameras::raceLeaveTasks(App* app)
{
    constexpr u32 kDrawing = 0x7a3d10;
    Arena arena(app);
    simviews::raceFrameEnd(app);
    // The game's code writes edx, zeroed before the call, which keeps it.
    raceloading::stopCheck(app);
    arena.setDword(kDrawing, 0);
    raceloading::stopCheck(app);
    return rendercars::arenaRewind(app);
}

// ---------------------------------------------------------------------------
// One-line calls
// ---------------------------------------------------------------------------

/* 0x439cc0: whether a car is a locked bonus car: none without its record. */
nfs::u32 frontend::simcameras::bonusCarLocked(App* app, u32 car)
{
    const u32 record = load::recordAt(app, car);
    // The record in eax, as the call before left it there.
    return record != 0 ? load::bonusLocked(app, record) : record;
}

/* 0x49bfb0: eax's bits added to the flags at 0x55e5ec. */
nfs::u32 frontend::simcameras::orFlags(App* app, u32 bits)
{
    constexpr u32 kFlags = 0x55e5ec;
    Arena arena(app);
    arena.setDword(kFlags, arena.dword(kFlags) | bits);
    return bits;
}

/* 0x4a4020: as the game ends, the web page the choice at 0x55e894 asks for. */
nfs::u32 frontend::simcameras::openWebPage(App* app)
{
    constexpr u32 kChoice = 0x55e894, kHomePage = 0x53ce9c, kDownloadPage = 0x53ceb8;
    Arena arena(app);
    const u32 choice = arena.dword(kChoice);
    if (choice != 1 && choice != 2)
        return choice;
    track::openWithShell(app, choice == 1 ? kHomePage : kDownloadPage);
    return 1;
}

/* 0x4bebb0: the clip rectangle kept and set (0x4bebe0, handed the four as they came). */
nfs::u32 frontend::simcameras::setClipRect(App* app, u32 left, u32 top, u32 right, u32 bottom)
{
    constexpr u32 kKept = 0x7cda60;
    Arena arena(app);
    arena.setDword(kKept, left);
    arena.setDword(kKept + 4, top);
    arena.setDword(kKept + 8, right);
    arena.setDword(kKept + 0x0c, bottom);
    return graphics::clipSet(app, left, top, right, bottom);
}

/* 0x4c7b10: under another name, the depth's offsets set (0x4c7a60), every register as it came; eax as
 * 0x4c7a60 leaves it: 4.0's bits when the driver's word at 0x7a3a60 is set, else the 0 the call hands it. */
nfs::u32 frontend::simcameras::depthOffsets(App* app)
{
    constexpr u32 kDriverOnCard = 0x7a3a60, kFloat4 = 0x40800000;
    Arena arena(app);
    const bool wordSet = arena.dword(kDriverOnCard) != 0;
    decompiled::depthOffsetsSet(app);
    return wordSet ? kFloat4 : 0;
}

nfs::u32 frontend::simcameras::raceClearA(App* app)
{
    constexpr u32 kBlock = 0x7dd850, kBytes = 0x280;
    Arena arena(app);
    return ea::clearBytes(arena.app(), kBlock, kBytes);
}

/* 0x4dbda0: the projection of a view (0x4bed20): the view's own half of the screen with
 * two players, else the whole screen's. */
nfs::u32 frontend::simcameras::viewProjection(App* app, u32 camera)
{
    constexpr u32 kViews = 0x7cda80, kWholeScreen = 0x7cdb88, kHalfAngle = 0x78;
    Arena arena(app);
    const u32 view = gameSettings(arena).playMode == 1 ? (arena.dword(camera + 4) << 5) + kViews : kWholeScreen;
    return raceloop::useWithProjection(app, view, kHalfAngle, gameSettings(arena).mirrored);
}

/* 0x4dcd10: under another name, the weather's step (0x4dcdf0), every register as it came. */
nfs::u32 frontend::simcameras::weatherStep(App* app)
{
    return racetick::weatherStart(app);
}

/* 0x4dcdd0: how hard it rains, none without the weather on. */
nfs::u32 frontend::simcameras::rainAmount(App* app)
{
    constexpr u32 kRain = 0x8ca22c;
    Arena arena(app);
    return gameSettings(arena).weather != 0 ? arena.dword(kRain) : 0;
}

}
