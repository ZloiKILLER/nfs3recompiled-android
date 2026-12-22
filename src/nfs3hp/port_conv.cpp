#include "port_conv.h"

#include "native_frontend_simopponents.h"
#include "native_frontend_simroad.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_handling.h"
#include "native_trackdata.h"
#include "native_vertices.h"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>

#include "race_float.h"

/* A car against the road: thirteen functions of nfs3.exe's simulation (0x49fe70..0x4a2f03) as typed
 * C++, each under a name of its own:
 *
 *   carNodeNow         0x49fe70  its place on the track brought to its point
 *   carHeightOverRoad  0x4a00d0  how high its point is over the road's plane
 *   carLowestPoint     0x4a0440  how high its lowest corner is over it
 *   frameFromRoad      0x4a0980  the road's frame as its own (+0xc0), facing back or not
 *   lastFrameFromRoad  0x4a0a10  the same as the frame it follows (+0x190)
 *   scaleHandling      0x4a0d20  its record set up for a race: sizes, mass, inertia, its start
 *   followFrame        0x4a0f30  the frame it follows brought onto the road's up
 *   easeFrame          0x4a1090  its four corners at the road, from the frame it follows
 *   clampSpin          0x4a20c0  its spin held to 2.4 either way
 *   putOnRoad          0x4a2630  put on the road
 *   roadStep           0x4a2830  a step of it on the road
 *   moveBySpeed        0x4a2c60  moved by its speed over a step
 *   spinStep           0x4a2e20  its spin put on its frame
 *
 * The car's record stays in the game's memory (its offsets below).  The floats are the x87's to the
 * bit at a race's single precision: each fp:: is an instruction's, its operands in the code's order
 * (fdivr's turned round), a value the code keeps on the x87 a double between them, a float(...)
 * where the code stores one, every constant read from its address; a compare answers as fnstsw,
 * sahf and the jump read it -- a NaN below and equal, so ja is a plain >, jae a plain >= and jbe
 * their negation -- and a float's bits are compared as an integer where the code does.  The code's
 * locals are C++ arrays, handed to the vectors' functions and to simroad's predictContact and
 * reactToSurface on host pointers (vertices::vec).  The other files' typed functions are called as C++, and these call one
 * another the same way.
 * Each returns what the code leaves in eax (a callee's, a sign: what each function says; 0 where
 * the code leaves an address in a frame that nothing reads) and the float on the x87 where it
 * leaves one. */

#if defined(_MSC_VER)
#pragma fp_contract(off)
#elif defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

namespace nfs3hp
{
namespace port
{
namespace conv
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using Float = nfs::Extended;
using i32 = std::int32_t;
using u16 = std::uint16_t;
using u8 = std::uint8_t;

// The race's frame, and the frames at its start in which a car is left alone.
constexpr u32 kRaceFrame = 0x7d3684;
constexpr i32 kStartFrames = 0x200;
// The road's up's y from which a car no longer climbs (a float of the race's).
constexpr u32 kClimbLimit = 0x5efdd8;

// The game's constants: doubles,
constexpr double kToFixed = 65536.0;  // [0x53c7a4]; 65536: a point to the track's 16.16
constexpr double kBoxInertia = 0.0833333;  // [0x53c7ec]; 1/12
constexpr double kSpinLeast = -2.4;  // [0x53c89c]
constexpr double kStandsUpright = 0.6;  // [0x53c8c4]
constexpr double kFallStep = -0.3065625;  // [0x53c8d4]; -0.3065625: a step's gravity off the road
constexpr double kTurnedMost = 0.03125;  // [0x53c8f4]; 1/32
// floats,
constexpr float kFollowUpright = 0.9f;  // [0x53c7f4]
constexpr float kHalfUpright = 0.5f;  // [0x53c7f8]
constexpr float kQuarter = 0.25f;  // [0x53c8cc]
constexpr float kGravityStep = -0.3065625f;  // [0x53c8dc]
constexpr float kStep = 0.015625f;  // [0x53c8ec]; 1/64: a step's share of a second
// and three floats of 0 in the code's segment, under 0x49fde0.

// Floats' bits, where the code compares them as integers or moves them whole.
constexpr i32 kBits0_1 = 0x3dcccccd, kBits0_6 = 0x3f19999a, kBits0_8 = 0x3f4ccccd, kBits0_9 = 0x3f666666;
constexpr i32 kBits2_4 = 0x4019999a;
constexpr u32 kBitsMinus2_4 = 0xc019999a, kBitsOne = 0x3f800000, kBits100 = 0x42c80000;
constexpr u32 kBits1000 = 0x447a0000, kBitsNoRoad = 0xc6fa0000;  // -32000
constexpr u32 kBitsNotSign = 0x7fffffff;

// A car's record.
constexpr u32 kNumber = 0x00;
constexpr u32 kTrackPosition = 0x0c;        // its place on the track (trackdata's)
constexpr u32 kMoving = 0x20;
constexpr u32 kDetached = 0x88;             // byte: nonzero, the road is not looked up for it
constexpr u32 kActive = 0x89;               // byte
constexpr u32 kSpinHeld = 0x8a;             // byte: nonzero, its spin is not put on its frame
constexpr u32 kLeftRoad = 0x8b;             // byte: 1 the step it is clear of the road with no contacts counted
constexpr u32 kStepsToOrthonormal = 0x8c;   // byte: the spin's steps until its frame is made orthonormal again
constexpr u32 kTurned = 0x94;               // the sizes of the spin's turns since then
constexpr u32 kPlace = 0x98;                // its point
constexpr u32 kPlaceY = 0x9c;
constexpr u32 kVelocity = 0xa4;
constexpr u32 kVelocityY = 0xa8;
constexpr u32 kVelocityZ = 0xac;
constexpr u32 kMass = 0xb0;
constexpr u32 kInverseMass = 0xb4;
constexpr u32 kSpeed = 0xb8;
constexpr u32 kAcross = 0xbc;               // how far across the road
constexpr u32 kFrame = 0xc0;                // its axes: right, up, forward
constexpr u32 kUp = 0xcc;
constexpr u32 kForward = 0xd8;
constexpr u32 kSpin = 0xe4;                 // about x, y and z
constexpr u32 kInertia = 0xf0;              // about its three axes
constexpr u32 kInverseInertia = 0xfc;
constexpr u32 kRightAgainstRoad = 0x108;    // its axes along the road's up
constexpr u32 kUpright = 0x10c;
constexpr u32 kForwardAgainstRoad = 0x110;
constexpr u32 kHalfWidth = 0x114;
constexpr u32 kHalfHeight = 0x118;
constexpr u32 kHalfLength = 0x11c;
constexpr u32 kRadius = 0x120;              // the half sizes' length
constexpr u32 kRoadFrame = 0x124;           // the road's axes: right, up, forward
constexpr u32 kRoadUp = 0x130;
constexpr u32 kRoadForward = 0x13c;
constexpr u32 kRoadPoint = 0x148;
constexpr u32 kRoadHeight = 0x158;
constexpr u32 kClearance = 0x15c;           // its lowest corner over the road
constexpr u32 kContacts = 0x164;            // int16 (simroad's name)
constexpr u32 kSound = 0x168;               // four dwords
constexpr u32 kStopped = 0x184;
constexpr u32 kSurfaceWhole = 0x188;
constexpr u32 kSurface = 0x18c;
constexpr u32 kFollowed = 0x190;            // the frame it follows: right, up, forward
constexpr u32 kFollowedUp = 0x19c;
constexpr u32 kFollowedForward = 0x1a8;
constexpr u32 kCorners = 0x1b4;             // four points: the front less and plus the right, the back likewise
constexpr u32 kFlags = 0x200;               // byte
constexpr u32 kRecordCleared = 0x1e4;       // the bytes of it cleared for a race
constexpr u8 kFlagsHuman = 0x04;            // as the sounds and the HUD tell a human's car
constexpr u8 kFlagsOnRoadPoint = 0x40;      // put on the road at its point's height
constexpr u32 kVectorBytes = 12;
constexpr u32 kFrameDwords = 9;

Float f32(App* app, u32 address) { return Float(app->getMemory<float>(address)); }
float floatAt(App* app, u32 address) { return app->getMemory<float>(address); }
void setFloat(App* app, u32 address, float value) { app->getMemory<float>(address) = value; }
u16 half(App* app, u32 address) { return app->getMemory<u16>(address); }
void putHalf(App* app, u32 address, u16 value) { app->getMemory<u16>(address) = value; }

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

/* `count` dwords from `from` to `to`, as movsd moves them (the direction flag clear). */
void copyDwords(App* app, u32 to, u32 from, u32 count)
{
    for (u32 i = 0; i < count; ++i)
        put(app, to + 4 * i, at(app, from + 4 * i));
}

/* fistp without __CHP: rounded as the control word says, to nearest. */
i32 stored(Float value)
{
    return fp::toInteger<i32>(value);
}

/* The code's size of a float, "0 >= x ? -x : x": negated through the x87 when 0 is not below it (+0
 * to -0), else the dword as it is (a NaN's bits too). */
float sizeOf(App* app, u32 address)
{
    const float value = floatAt(app, address);
    return 0.0 >= Float(value) ? float(-Float(value)) : value;
}

/* The game's floats at `address`, where the vector functions take them. */
float* floats(App* app, u32 address)
{
    return vertices::vec::floats(app, address);
}

/* 0x4e01f0: the dot product of the vectors `a` and `b`, as wide as the x87 holds it. */
Float dot(const float* a, const float* b)
{
    return Float(vertices::vec::dot(a, b));
}

}  // namespace

/* 0x49fe70: the car's place on the track (+0xc) brought to its point -- the point's floats by 65536
 * as integers (fistp) -- and followed along the road unless the car is detached from it.  True. */
void carNodeNow(App* app, u32 car)
{
    u32 point[3];
    for (u32 axis = 0; axis < 3; ++axis)
        point[axis] = u32(stored(fp::mul(f32(app, car + kPlace + 4 * axis), Float(kToFixed))));
    const u32 followed = 1 - u32(byte(app, car + kDetached));
    trackdata::host::bringPlace(app, point, &app->getMemory<u32>(car + kTrackPosition), followed);
}

/* 0x4a00d0: how high the car's point is over the road, on the x87: groundHeight's of it on the plane of
 * the road's frame (+0x124) at the road's point (+0x148) -- or -32000 when the road's up has its y's
 * bits not past 0.1's.  The height, on the x87's stack. */
nfs::ExtendedResult carHeightOverRoad(App* app, u32 car)
{
    if (i32(at(app, car + kRoadUp + 4)) <= kBits0_1)
        return Float(floatOf(kBitsNoRoad));
    const float height = vertices::groundHeightAt(
        app, car + kRoadFrame, floatAt(app, car + kRoadPoint), floatAt(app, car + kRoadPoint + 4),
        floatAt(app, car + kRoadPoint + 8), floatAt(app, car + kPlace), floatAt(app, car + kPlace + 4),
        floatAt(app, car + kPlace + 8));
    return Float(height);
}

/* 0x4a0440: how high the car's lowest corner is over the road, on the x87: its point's height over the
 * road's point along the road's up, plus each half size by its axis's share of that up, taken the way
 * down (by 1 where the product is below 0, else by -1); 100 for a stopped car.  The height, on the
 * x87's stack. */
nfs::ExtendedResult carLowestPoint(App* app, u32 car)
{
    float fromRoad[3] = {}, up[3], point[3];  // fromRoad starts as the zero vector (nfs3.exe 0x49fdd0)
    if (at(app, car + kStopped) != 0)
        return Float(floatOf(kBits100));
    std::memcpy(up, floats(app, car + kRoadUp), sizeof up);
    const float acrossDown = float(fp::mul(dot(up, floats(app, car + kFrame)), f32(app, car + kHalfWidth)));
    const float upDown = float(fp::mul(dot(up, floats(app, car + kUp)), f32(app, car + kHalfHeight)));
    const float alongDown = float(fp::mul(dot(up, floats(app, car + kForward)), f32(app, car + kHalfLength)));
    const i32 acrossSign = 0.0 > Float(acrossDown) ? 1 : -1;
    const i32 upSign = 0.0 > Float(upDown) ? 1 : -1;
    const i32 alongSign = 0.0 > Float(alongDown) ? 1 : -1;
    std::memcpy(point, floats(app, car + kPlace), sizeof point);
    vertices::vec::offset<false>(1, point, floats(app, car + kRoadPoint), fromRoad);
    const Float height = dot(up, fromRoad);
    const Float down = fp::add(fp::add(fp::mul(Float(upSign), Float(upDown)), fp::mul(Float(acrossSign), Float(acrossDown))),
                               fp::mul(Float(alongSign), Float(alongDown)));
    return Float(float(fp::add(height, down)));
}

namespace
{

/* The road's frame (+0x124) as a frame of the car's at `to`: copied as it is, or, when it faces back,
 * its right and forward turned round (through the x87) and its up moved whole. */
void roadFrameTo(App* app, u32 car, u32 to, u32 facesBack)
{
    if (facesBack == 0)
    {
        copyDwords(app, to, car + kRoadFrame, kFrameDwords);
        return;
    }
    for (u32 i = 0; i < kVectorBytes; i += 4)
        setFloat(app, to + i, float(-f32(app, car + kRoadFrame + i)));
    copyDwords(app, to + kVectorBytes, car + kRoadUp, 3);
    for (u32 i = 0; i < kVectorBytes; i += 4)
        setFloat(app, to + 2 * kVectorBytes + i, float(-f32(app, car + kRoadForward + i)));
}

}  // namespace

/* 0x4a0980: the road's frame as the car's (+0xc0). */
void frameFromRoad(App* app, u32 car, u32 facesBack)
{
    roadFrameTo(app, car, car + kFrame, facesBack);
}

/* 0x4a0a10: the road's frame as the one the car follows (+0x190). */
void lastFrameFromRoad(App* app, u32 car, u32 facesBack)
{
    roadFrameTo(app, car, car + kFollowed, facesBack);
}

namespace
{

/* 0x4a0d20 (stdcall: the four words `words`): the car's record cleared and set up for a race: its
 * number; its half sizes (the second to fourth words) and their length (the square root of the sum of
 * their squares, a float on the stack); its mass (the first word, 1000 for a 0 of either sign) and its
 * inverse; a box's moments of inertia about its axes (the sum of the other two half sizes' squares by
 * the mass and 1/12) and their inverses; the rest of its state as a race starts it.  eax what it puts
 * in its whole surface (1). */
u32 setUpForRace(App* app, u32 car, u32 number, const u32* words)
{
    ea::clearBytes(app, car, kRecordCleared);
    const Float width = Float(floatOf(words[1])), height = Float(floatOf(words[2])), length = Float(floatOf(words[3]));
    const Float widthSquared = fp::mul(width, width);
    put(app, car + kNumber, number);
    put(app, car + kHalfWidth, words[1]);
    const Float heightSquared = fp::mul(height, height);
    put(app, car + kHalfHeight, words[2]);
    const Float sum = fp::add(widthSquared, heightSquared);
    put(app, car + kHalfLength, words[3]);
    const Float lengthSquared = fp::mul(length, length);
    const float squares = float(fp::add(sum, lengthSquared));
    const Float radius = frontend::simviews::squareRootOf(app, bitsOf(squares));
    setFloat(app, car + kRadius, float(radius));
    put(app, car + kMass, words[0]);
    if ((words[0] & kBitsNotSign) == 0)
        put(app, car + kMass, kBits1000);

    const Float mass = f32(app, car + kMass);
    const Float inverseMass = fp::div(1.0, mass);
    const Float share = Float(kBoxInertia);
    const Float inertiaX = fp::mul(fp::add(lengthSquared, heightSquared), fp::mul(mass, share));
    setFloat(app, car + kInertia, float(inertiaX));
    const Float inverseX = fp::div(1.0, inertiaX);
    const Float inertiaY = fp::mul(fp::add(lengthSquared, widthSquared), fp::mul(mass, share));
    setFloat(app, car + kInertia + 4, float(inertiaY));
    const Float inverseY = fp::div(1.0, inertiaY);
    const Float inertiaZ = fp::mul(fp::add(heightSquared, widthSquared), fp::mul(share, mass));
    setFloat(app, car + kInertia + 8, float(inertiaZ));
    const Float inverseZ = fp::div(1.0, inertiaZ);

    put(app, car + kMoving, 0);
    put(app, car + 0x2c, 0);
    putByte(app, car + kDetached, 0);
    for (u32 i = 0; i < kVectorBytes; i += 4)
        put(app, car + kVelocity + i, 0);
    for (u32 i = 0; i < kVectorBytes; i += 4)
        put(app, car + kSpin + i, 0);
    put(app, car + kRightAgainstRoad, 0);
    put(app, car + kUpright, kBitsOne);
    put(app, car + kForwardAgainstRoad, 0);
    putHalf(app, car + kContacts, 0);
    putByte(app, car + kLeftRoad, 0);
    put(app, car + kSurfaceWhole, 1);
    put(app, car + kClearance, 0);
    put(app, car + 0x90, kBitsOne);
    put(app, car + kAcross, 0);
    for (u32 i = 0; i < 0x10; i += 4)
        put(app, car + kSound + i, 0);
    put(app, car + kStopped, 0);
    const u32 surface = at(app, car + kSurfaceWhole);
    put(app, car + kSurface, surface);
    setFloat(app, car + kInverseMass, float(inverseMass));
    setFloat(app, car + kInverseInertia, float(inverseX));
    setFloat(app, car + kInverseInertia + 4, float(inverseY));
    setFloat(app, car + kInverseInertia + 8, float(inverseZ));
    putHalf(app, car + 0x166, 0);
    putByte(app, car + kActive, 1);
    putByte(app, car + kSpinHeld, 0);
    put(app, car + kTurned, 0);
    putByte(app, car + kStepsToOrthonormal, 0);
    return surface;
}

}  // namespace

/* 0x4a0d20 for the calls as C++, its four words at `words` in the game's memory: the game never stops
 * in it. */
void scaleHandling(App* app, u32 car, u32 number, u32 words)
{
    setUpForRace(app, car, number, &app->getMemory<u32>(words));
}

/* 0x4a0d20 with its four words where the caller holds them. */
void host::scaleHandling(App* app, u32 car, u32 number, const u32* words)
{
    setUpForRace(app, car, number, words);
}

/* 0x4a0f30 (stdcall: `upright`, a float's bits, its kUpright): the frame the car follows (+0x190)
 * brought onto the road's up at `up` (copied to its up row, +0x19c).  A car not a human's upright past
 * 0.9 follows its own frame as it is.  Else, upright under 0.5 (or not a number) with its right along
 * the road's up past 0.5 either way, the right is the up across its forward and the forward the right
 * across the up; otherwise the forward is its right across the up and the right the up across that;
 * each made of length 1 (the lengths dropped).  True. */
void followFrame(App* app, u32 car, const float* up, u32 upright)
{
    const Float uprightness = Float(floatOf(upright));
    if ((byte(app, car + kFlags) & kFlagsHuman) == 0 && uprightness > Float(kFollowUpright))
    {
        copyDwords(app, car + kFollowed, car + kFrame, kFrameDwords);
        std::memcpy(&app->getMemory<u32>(car + kFollowedUp), up, 3 * sizeof(float));
        return;
    }
    std::memcpy(&app->getMemory<u32>(car + kFollowedUp), up, 3 * sizeof(float));
    if (!(uprightness >= Float(kHalfUpright)))
    {
        // The right's share of the road's up, the code's size of it: worked out again for its value.
        const Float toUp = dot(floats(app, car + kFrame), up);
        const Float share = 0.0 >= toUp ? -dot(floats(app, car + kFrame), up)
                                        : dot(floats(app, car + kFrame), up);
        const float acrossUp = float(share);
        if (Float(acrossUp) > Float(kHalfUpright))
        {
            frontend::simcameras::cross(app, car + kFollowedUp, car + kForward, car + kFollowed);
            vertices::normaliseVector(app, car + kFollowed);
            frontend::simcameras::cross(app, car + kFollowed, car + kFollowedUp, car + kFollowedForward);
            vertices::normaliseVector(app, car + kFollowedForward);
            return;
        }
    }
    frontend::simcameras::cross(app, car + kFrame, car + kFollowedUp, car + kFollowedForward);
    vertices::normaliseVector(app, car + kFollowedForward);
    frontend::simcameras::cross(app, car + kFollowedUp, car + kFollowedForward, car + kFollowed);
    vertices::normaliseVector(app, car + kFollowed);
}

/* 0x4a1090: the car's four corners (+0x1b4) about its base, by the frame it follows: the forward by
 * its half length and the right by its half width.  The base is its point brought down the road's up
 * by its half height and its clearance when it stands upright past 0.8 (its bits as an integer), else
 * its point at the road's height.  The last corner is worked out twice, its floats and then by
 * vec::offset, as the code has it. */
void easeFrame(App* app, u32 car)
{
    namespace vec = vertices::vec;
    float along[3], across[3], base[3], end[3];
    vec::scaleBy(1, floats(app, car + kFollowedForward), floatAt(app, car + kHalfLength), along);
    vec::scaleBy(1, floats(app, car + kFollowed), floatAt(app, car + kHalfWidth), across);
    if (i32(at(app, car + kUpright)) > kBits0_8)
    {
        const float drop = float(fp::sub(-f32(app, car + kHalfHeight), f32(app, car + kClearance)));
        float down[3], place[3];
        vec::scaleBy(1, floats(app, car + kRoadUp), drop, down);
        std::memcpy(place, floats(app, car + kPlace), sizeof place);
        vec::offset<true>(1, place, down, base);
    }
    else
    {
        std::memcpy(base, floats(app, car + kPlace), sizeof base);
        std::memcpy(&base[1], floats(app, car + kRoadHeight), sizeof base[1]);
    }
    vec::offset<true>(1, base, along, end);
    vec::offset<false>(1, end, across, floats(app, car + kCorners));
    vec::offset<true>(1, end, across, floats(app, car + kCorners + kVectorBytes));
    vec::offset<false>(1, base, along, end);
    vec::offset<false>(1, end, across, floats(app, car + kCorners + 2 * kVectorBytes));
    const u32 last = car + kCorners + 3 * kVectorBytes;
    for (u32 i = 0; i < 3; ++i)
        setFloat(app, last + 4 * i, float(fp::add(Float(end[i]), Float(across[i]))));
    vec::offset<true>(1, end, across, floats(app, last));
}

/* 0x4a20c0: the car's spin about each axis (+0xe4..+0xec) held to 2.4 either way: under -2.4 (or not a
 * number) -2.4, its bits past 2.4's as an integer 2.4 (a negative one stays). */
void clampSpin(App* app, u32 car)
{
    for (u32 i = 0; i < kVectorBytes; i += 4)
    {
        const u32 spin = car + kSpin + i;
        if (f32(app, spin) >= Float(kSpinLeast))
        {
            const u32 now = at(app, spin);
            put(app, spin, i32(now) > kBits2_4 ? u32(kBits2_4) : now);
        }
        else
            put(app, spin, kBitsMinus2_4);
    }
}

namespace
{

/* 0x4a2630: the car put on the road: its y (+0x9c) the road's point's where its flags say (0x40), else
 * its height over the road and its half height; its contacts (+0x164), +0x8b and its speed up cleared. */
void putOnRoad(App* app, u32 car)
{
    if ((byte(app, car + kFlags) & kFlagsOnRoadPoint) != 0)
        put(app, car + kPlaceY, at(app, car + kRoadPoint + 4));
    else
    {
        const Float height = carHeightOverRoad(app, car);
        const Float halfHeight = f32(app, car + kHalfHeight);
        setFloat(app, car + kPlaceY, float(height));
        setFloat(app, car + kPlaceY, float(fp::add(halfHeight, f32(app, car + kPlaceY))));
    }
    putHalf(app, car + kContacts, 0);
    putByte(app, car + kLeftRoad, 0);
    put(app, car + kVelocityY, 0);
}

}  // namespace

/* 0x4a2830: a step of an active car's on the road, past the race's first 0x200 frames.  Detached from
 * the road, it is put on it (putOnRoad).  Else: its downforce and drag; its road height (+0x158), a
 * tunnel's roof, its clearance (+0x15c); its contacts to 1 when they are 0, unless carTiltedOver
 * answers nonzero and the road's up's y is 0.6 or more; its speed (+0xb8): the larger size of its
 * speeds in x and z and a quarter of the other.  Gravity: with contacts counted, on its speed up; else by the frame it follows,
 * split along its three axes -- the up's part on its speed, the right's and the forward's as well on a
 * road steeper than it climbs, else the forward's when it stands upright past 0.9.  Then, clear of the
 * road (clearance 0.6 or more: its bits as an integer), its contacts counted up (+0x8b set as they
 * start) and its spin held; else, with contacts counted, what the surface does to it (reactToSurface, a
 * human's car's revs matched to its speed first), without, the road a step ahead (predictContact, on
 * the copy of the road's up the code pushes).  eax the last callee's, or the car. */
void roadStep(App* app, u32 car)
{
    if (i32(at(app, kRaceFrame)) < kStartFrames || byte(app, car + kActive) == 0)
        return;
    if (byte(app, car + kDetached) != 0)
    {
        putOnRoad(app, car);
        return;
    }
    frontend::simroad::downforceAndDrag(app, car);
    const Float height = carHeightOverRoad(app, car);
    setFloat(app, car + kRoadHeight, float(height));
    frontend::simroad::hitTunnelRoof(app, car);
    const Float lowest = carLowestPoint(app, car);
    setFloat(app, car + kClearance, float(lowest));
    u32 roadUp[3];
    std::memcpy(roadUp, &app->getMemory<u32>(car + kRoadUp), sizeof roadUp);
    const u32 tilted = frontend::simopponents::carTiltedOver(app, car);
    if ((tilted == 0 || !(Float(floatOf(roadUp[1])) >= Float(kStandsUpright))) && half(app, car + kContacts) == 0)
        putHalf(app, car + kContacts, 1);

    const float sizeX = sizeOf(app, car + kVelocity), sizeZ = sizeOf(app, car + kVelocityZ);
    const bool alongX = Float(sizeX) > Float(sizeZ);
    const float leading = alongX ? sizeX : sizeZ, other = alongX ? sizeZ : sizeX;
    const float share = float(fp::mul(Float(other), Float(kQuarter)));
    const float speed = float(fp::add(Float(leading), Float(share)));
    const u16 contacts = half(app, car + kContacts);
    setFloat(app, car + kSpeed, speed);

    if (contacts != 0)
    {
        setFloat(app, car + kVelocityY, float(fp::add(f32(app, car + kVelocityY), Float(kFallStep))));
    }
    else
    {
        const Float gravity = Float(kGravityStep);
        const float rightShare = float(fp::mul(f32(app, car + kFollowed + 4), gravity));
        const float upShare = float(fp::mul(f32(app, car + kFollowedUp + 4), gravity));
        const float forwardShare = float(fp::mul(gravity, f32(app, car + kFollowedForward + 4)));
        float right[3], up[3], forward[3];
        vertices::vec::scaleBy(1, floats(app, car + kFollowed), rightShare, right);
        vertices::vec::scaleBy(1, floats(app, car + kFollowedUp), upShare, up);
        vertices::vec::scaleBy(1, floats(app, car + kFollowedForward), forwardShare, forward);
        for (u32 i = 0; i < 3; ++i)
            setFloat(app, car + kVelocity + 4 * i, float(fp::add(f32(app, car + kVelocity + 4 * i), Float(up[i]))));
        if (!(Float(floatOf(roadUp[1])) >= f32(app, kClimbLimit)))
        {
            for (u32 i = 0; i < 3; ++i)
                setFloat(app, car + kVelocity + 4 * i,
                         float(fp::add(fp::add(Float(right[i]), Float(forward[i])), f32(app, car + kVelocity + 4 * i))));
        }
        else if (i32(at(app, car + kUpright)) > kBits0_9)
        {
            for (u32 i = 0; i < 3; ++i)
                setFloat(app, car + kVelocity + 4 * i, float(fp::add(f32(app, car + kVelocity + 4 * i), Float(forward[i]))));
        }
    }

    const i32 clearance = i32(at(app, car + kClearance));
    putByte(app, car + kLeftRoad, 0);
    if (clearance >= kBits0_6)
    {
        if (half(app, car + kContacts) == 0)
            putByte(app, car + kLeftRoad, 1);
        putHalf(app, car + kContacts, u16(half(app, car + kContacts) + 1));
        clampSpin(app, car);
        return;
    }
    if (half(app, car + kContacts) == 0)
    {
        float pushed[3];
        std::memcpy(pushed, roadUp, sizeof pushed);
        frontend::simroad::predictContact(app, car, pushed);
        return;
    }
    if ((byte(app, car + kFlags) & kFlagsHuman) != 0)
    {
        handling::matchToSpeed(app, car);
    }
    float normal[3];
    std::memcpy(normal, roadUp, sizeof normal);
    frontend::simroad::reactToSurface(app, car, normal);
}

/* 0x4a2c60: an active car moved by its speed (+0xa4) over a step, 1/64 of a second. */
void moveBySpeed(App* app, u32 car)
{
    if (byte(app, car + kActive) == 0)
        return;
    const Float step = Float(kStep);
    const Float x = fp::mul(f32(app, car + kVelocity), step);
    const Float y = fp::mul(f32(app, car + kVelocityY), step);
    const Float z = fp::mul(step, f32(app, car + kVelocityZ));
    const Float placeX = fp::add(x, f32(app, car + kPlace));
    const Float placeY = fp::add(y, f32(app, car + kPlace + 4));
    const Float placeZ = fp::add(z, f32(app, car + kPlace + 8));
    setFloat(app, car + kPlace + 4, float(placeY));
    setFloat(app, car + kPlace + 8, float(placeZ));
    setFloat(app, car + kPlace, float(placeX));
}

/* 0x4a2e20: the car's spin put on its frame for one of `steps` steps a second, once the race is past
 * its first 0x200 frames, for an active car whose spin is not held: a turn by the spin's three over
 * `steps` as a matrix (turnMatrix, their sizes added to +0x94); when it turns at all, the frame turned
 * by it, and made orthonormal again (+0x94 to 0, the countdown +0x8c to `steps`) when the turns since
 * add up past 1/32 or the countdown runs out; then the car settled.  True. */
void spinStep(App* app, u32 car, u32 steps)
{
    if (byte(app, car + kActive) == 0 || byte(app, car + kSpinHeld) != 0 || i32(at(app, kRaceFrame)) < kStartFrames)
        return;
    float turn[9];
    const Float share = fp::div(1.0, Float(i32(steps)));
    const float aboutZ = float(fp::mul(f32(app, car + kSpin + 8), share));
    const float aboutY = float(fp::mul(f32(app, car + kSpin + 4), share));
    const float aboutX = float(fp::mul(share, f32(app, car + kSpin)));
    const u32 turned = frontend::simroad::host::turnMatrix(app, turn, bitsOf(aboutX), bitsOf(aboutY), bitsOf(aboutZ),
                                                        floats(app, car + kTurned));
    if (turned != 0)
    {
        vertices::vec::multiply(floats(app, car + kFrame), turn, floats(app, car + kFrame));
        bool orthonormal = f32(app, car + kTurned) > Float(kTurnedMost);
        if (!orthonormal)
        {
            const u8 remaining = u8(byte(app, car + kStepsToOrthonormal) - 1);
            putByte(app, car + kStepsToOrthonormal, remaining);
            orthonormal = remaining == 0;
        }
        if (orthonormal)
        {
            frontend::simviews::matrixOrthonormalise(app, car + kFrame, 10);
            put(app, car + kTurned, 0);
            putByte(app, car + kStepsToOrthonormal, u8(steps));
        }
    }
    frontend::simroad::settle(app, car);
}

}  // namespace conv
}  // namespace port
}  // namespace nfs3hp
