#include "native_frontend_simroad.h"
#include "port_conv.h"
#include "native_racestart.h"
#include "game_settings.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_raceload.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include <nfs3hp.h>
#include <cstdint>
#include <cstring>

#include "race_float.h"

/* A car on the track, the part of the simulation at 0x4a0aa0..0x4a2f40 that was
 * still to do, decompiled:
 *
 *   placed       a car put on a node of the road, its frames and its surface
 *                worked out from the node (0x4a0aa0);
 *   the road     the probes round its box that find walls (0x4a1210), the place
 *                it is about to reach and what the road there does to it
 *                (0x4a1610), what going into something does to it and the shake
 *                of a car coming to rest (0x4a1ce0), a tunnel's roof
 *                (0x4a21a0), the downforce and the drag (0x4a2260);
 *   its numbers  how its axes lie against the road's up (0x4a2690), how far
 *                across the road it is (0x4a2bc0);
 *   its turn     a turn by three angles as a matrix (0x4a2cc0), and the steps a
 *                car's +0x614 points at, a thirty-second and a sixty-fourth of its
 *                spin (0x4a2f10, 0x4a2f30).
 *
 * A replay is the same to the bit only if every sum here is the x87's, in its
 * order, so nothing is rearranged: each fp:: call is an instruction's, its operands
 * in the order the game's code has them, a value that went through a float on
 * the stack goes through a float here, and a dword moved whole stays a dword, which
 * keeps a NaN's bits as a load through the x87 would not.
 *
 * The car's state stays in arena memory; the locals are C++'s.
 *
 * Each function a typed core in frontend::simroad (native_frontend_simroad.h).  A core of the
 * simulation's files calls another as C++, and the typed cores of other files
 * too. */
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
using nfs::u32;
using nfs::s32;

// The game's numbers.
constexpr u32 kNodes = 0x5dd948;             // the road's nodes, kNodeBytes each
constexpr u32 kRoofHeights = 0x552e54;       // floats, by node
constexpr u32 kClimbLimit = 0x5efdd8;
constexpr u32 kBounceLimit = 0x5efddc;

// Its constants: doubles,
constexpr double kFromFixed = 1.52587890625e-05;  // [0x53c7e4]; 1/65536, a copy for each of these functions
constexpr double kFromFixedProbe = 1.52587890625e-05;  // [0x53c81c]
constexpr double kFromFixedFrame = 1.52587890625e-05;  // [0x53c834]
constexpr double kFromFixedSettle = 1.52587890625e-05;  // [0x53c8bc]
constexpr double kFromFixedAcross = 1.52587890625e-05;  // [0x53c8e4]
constexpr double kProbeShareWide = 0.75;  // [0x53c7fc]
constexpr double kProbeShareHigh = 0.5;  // [0x53c804]
constexpr double kProbeShareLong = 0.8;  // [0x53c80c]
constexpr double kToFixedProbe = 65536.0;  // [0x53c814]
constexpr double kToFixedAhead = 65536.0;  // [0x53c82c]
constexpr double kTiltEdge = 0.02;  // [0x53c844]
constexpr double kTiltLowest = -0.5;  // [0x53c854]
constexpr double kBounceUpright = 0.9;  // [0x53c85c]
constexpr double kBounceShare = 0.1;  // [0x53c864]
constexpr double kBounceMost = 0.2;  // [0x53c86c]
constexpr double kBounceBase = 0.5;  // [0x53c874]
constexpr double kBoxShare = 0.75;  // [0x53c884]
constexpr double kSpinToKick = 5.0;  // [0x53c894]
constexpr double kDownforceUpright = 0.75;  // [0x53c8a4]
constexpr double kDownforceDoubled = 2.0;  // [0x53c8ac]
// and floats.
constexpr u32 kThirtySecond = 0x53c824;      // 1/32, a step ahead
constexpr u32 kTiltUpright = 0x53c83c;       // 0.9
constexpr u32 kTiltMost = 0x53c84c;          // 0.5
constexpr u32 kHitToSound = 0x53c87c;        // 4
constexpr u32 kRestSpin = 0x53c88c;          // 0.6
constexpr u32 kDragThirtySecond = 0x53c8b4;  // 1/32

// A float's bits, compared as an integer where the game does.
constexpr s32 kDownforceSpeedBits = 0x41200000;  // 10.0f
constexpr s32 kKickUprightBits = 0x3f666666;     // 0.9f
constexpr u32 kPlusOne = 0x3f800000, kMinusOne = 0xbf800000;
constexpr u32 kPlusHalf = 0x3f000000, kMinusHalf = 0xbf000000;
constexpr u32 kDragOfUp = 0x3bc49ba6;             // 0.006f
constexpr u32 kDragOfRight = 0x3b83126f;          // 0.004f
constexpr u32 kDragOfForward = 0x3b03126f;        // 0.002f
constexpr u32 kDragOfForwardNoDownforce = 0x3b83126f;  // 0.004f

// A car.
constexpr u32 kNode = 0x08;                  // the node it was placed on
constexpr u32 kTrackPosition = 0x0c;         // kPositionDwords of them
constexpr u32 kCurrentNode = 0x1c;
constexpr u32 kDetached = 0x88;              // byte; nonzero: the road is not looked up for it
constexpr u32 kActive = 0x89;                // byte
constexpr u32 kPlace = 0x98;                 // its point
constexpr u32 kPlaceY = 0x9c;
constexpr u32 kPlaceZ = 0xa0;
constexpr u32 kVelocity = 0xa4;
constexpr u32 kVelocityY = 0xa8;
constexpr u32 kVelocityZ = 0xac;
constexpr u32 kSpeed = 0xb8;
constexpr u32 kAcross = 0xbc;                // how far across the road
constexpr u32 kFrame = 0xc0;                 // its axes: right, up, forward
constexpr u32 kUp = 0xcc;
constexpr u32 kUpZ = 0xd4;
constexpr u32 kForward = 0xd8;
constexpr u32 kSpinX = 0xe4;
constexpr u32 kSpinY = 0xe8;
constexpr u32 kSpinZ = 0xec;
constexpr u32 kRightAgainstRoad = 0x108;     // its axes along the road's up
constexpr u32 kUpright = 0x10c;
constexpr u32 kForwardAgainstRoad = 0x110;
constexpr u32 kHalfWidth = 0x114;
constexpr u32 kHalfHeight = 0x118;
constexpr u32 kHalfLength = 0x11c;
constexpr u32 kRoadFrame = 0x124;            // the road's axes: right, up, forward
constexpr u32 kRoadUp = 0x130;
constexpr u32 kRoadForward = 0x13c;
constexpr u32 kRoadPoint = 0x148;
constexpr u32 kRoadHeight = 0x158;
constexpr u32 kClearance = 0x15c;            // over the road: not above 0, it has met it
constexpr u32 kContacts = 0x164;             // int16
constexpr u32 kSoundLevel = 0x168;
constexpr u32 kSoundBand = 0x16c;
constexpr u32 kSoundKind = 0x170;
constexpr u32 kHitPoint = 0x178;
constexpr u32 kSurfaceWhole = 0x188;
constexpr u32 kSurface = 0x18c;
constexpr u32 kFlags = 0x200;                // byte
constexpr u32 kTuning = 0x220;               // its tuning's record
constexpr u32 kData = 0x528;                 // its handling's numbers
constexpr u32 kKickX = 0x5c0;
constexpr u32 kKickY = 0x5c4;
constexpr std::uint8_t kFlagsDownforceOnce = 0x04;
constexpr std::uint8_t kFlagsNoDownforce = 0x10;
constexpr u32 kSoundKindHit = 0x10000;

constexpr u32 kTuningBounce = 0x50;
constexpr u32 kDataBounce = 0x2e0;
constexpr u32 kDataDownforce = 0x24c;

// A track position.
constexpr u32 kPositionDwords = 0x1e;
constexpr u32 kPositionPoint = 0x04;         // the point, 16.16
constexpr u32 kPositionOnRoad = 0x14;
constexpr u32 kPositionPolygon = 0x18;
constexpr u32 kPositionNormal = 0x1c;        // to three int16s
constexpr u32 kPositionOnPolygon = 0x24;     // a point of the polygon, 16.16
constexpr u32 kPositionShoulder = 0x6a;      // int16
constexpr u32 kPositionOff = 0x6c;

// A node.
constexpr u32 kNodeBytes = 36;
constexpr u32 kNodeUp = 0x10;                // three int8s, each of 512 steps of 16.16
constexpr u32 kNodeForward = 0x14;
constexpr u32 kNodeRight = 0x18;

constexpr u32 kMatrixDwords = 9;
constexpr u32 kSurfaceMask = 0x3f;
constexpr u32 kSurfaceProbesPass = 0x0e;     // with 0, a surface no wall is looked for on

/* What fp::compare's status word says, as sahf hands it to a jump: jb, its
 * opposite jae; jbe, its opposite ja. */
constexpr bool jb(std::uint16_t word) { return (word & 0x0100) != 0; }
constexpr bool jbe(std::uint16_t word) { return (word & 0x4100) != 0; }

Float loadFloat(const Arena& arena, u32 address)
{
    return Float(arena.floatAt(address));
}

void store(Arena& arena, u32 address, Float value)
{
    arena.setFloat(address, float(value));
}

/* fild dword. */
Float integerAt(const Arena& arena, u32 address)
{
    return Float(s32(arena.dword(address)));
}

/* fld dword of a float's constant. */
Float floatConstant(const Arena& arena, u32 address)
{
    return Float(arena.floatAt(address));
}

/* fstp dword to a place on the stack, then what a mov of it finds. */
u32 bitsOf(Float value)
{
    const float stored = float(value);
    u32 bits;
    std::memcpy(&bits, &stored, sizeof bits);
    return bits;
}

/* fld dword of what a mov put on the stack. */
Float fromBits(u32 bits)
{
    float stored;
    std::memcpy(&stored, &bits, sizeof stored);
    return Float(stored);
}

/* A part of a node's vector for fild: the int8 as 16.16's 512 steps, what the game's code gets from the dword it tops, shifted down and up again. */
Float nodePart(const Arena& arena, u32 node, u32 part)
{
    return Float(s32(std::int8_t(arena.byte(node + part))) * 512);
}

/* 0x4e01f0: the result in the x87's width. */
Float dotOf(Arena& arena, u32 a, u32 b)
{
    return Float(vertices::dotProduct(arena.app(), a, b));
}

/* 0x4e01f0 of two vectors the caller holds: the result in the x87's width. */
Float dotOf(const float* a, const float* b)
{
    return Float(vertices::vec::dot(a, b));
}

/* A float of those bits, as the stack hands it on. */
float floatWithBits(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* A dword moved whole into a float the caller holds, and out of one. */
void setBits(float& to, u32 bits)
{
    std::memcpy(&to, &bits, sizeof bits);
}

u32 wordOf(const float& from)
{
    u32 bits;
    std::memcpy(&bits, &from, sizeof bits);
    return bits;
}

/* The int16 at `offset` of a track position the caller holds. */
std::uint16_t halfOf(const u32* position, u32 offset)
{
    std::uint16_t half;
    std::memcpy(&half, reinterpret_cast<const unsigned char*>(position) + offset, sizeof half);
    return half;
}

}  // namespace

namespace frontend
{
namespace simroad
{
namespace host
{
namespace
{

/* The vector times the matrix, as Watcom expands it, a row added at a time: the three floats at
 * `vector` times the nine at `matrix`, to `out`, every read before any write, so `out` may be
 * either. */
void vectorByMatrix(const float* vector, const float* matrix, float* out)
{
    const Float x = Float(vector[0]), y = Float(vector[1]), z = Float(vector[2]);
    Float resultX = fp::mul(x, Float(matrix[0]));
    Float resultY = fp::mul(x, Float(matrix[1]));
    Float resultZ = fp::mul(x, Float(matrix[2]));
    resultX = fp::add(resultX, fp::mul(y, Float(matrix[3])));
    resultY = fp::add(resultY, fp::mul(y, Float(matrix[4])));
    resultZ = fp::add(resultZ, fp::mul(y, Float(matrix[5])));
    resultX = fp::add(resultX, fp::mul(z, Float(matrix[6])));
    resultY = fp::add(resultY, fp::mul(z, Float(matrix[7])));
    resultZ = fp::add(resultZ, fp::mul(z, Float(matrix[8])));
    out[0] = float(resultX);
    out[1] = float(resultY);
    out[2] = float(resultZ);
}

}  // namespace
}  // namespace host
}  // namespace simroad
}  // namespace frontend

namespace
{

/* A magnitude, the two ways Watcom wrote it.  `fldz, fcomp, jbe`: what is not below
 * zero (a NaN, -0) moved as it is, the rest negated through the x87. */
u32 magnitudeBelowNegated(Float value, u32 bits)
{
    return jbe(fp::compare(0.0, value)) ? bits : bitsOf(-value);
}

/* `fldz, fcomp, jae`: what is above zero (and a NaN) moved as it is, the rest
 * negated, so that 0 comes out as -0. */
u32 magnitudeNotAboveNegated(Float value, u32 bits)
{
    return jb(fp::compare(0.0, value)) ? bits : bitsOf(-value);
}

}  // namespace

/* 0x4a0aa0: the car put on a node of the road: eax the car, edx the node, ebx its
 * offset from the node in 16.16, in the road's frame, ecx whether it faces back.
 * Its track position reset, the road's frame taken from the node, its point from the
 * offset, then what is under it. */
nfs::u32 frontend::simroad::placeOnRoad(App* app, u32 car, u32 node, u32 offset, u32 facesBack)
{
    return host::placeOnRoad(app, car, node, &app->getMemory<u32>(offset), facesBack);
}

/* placeOnRoad with the offset's three 16.16 words where the caller holds them. */
nfs::u32 frontend::simroad::host::placeOnRoad(App* app, u32 car, u32 node, const u32* offset,
                                           u32 facesBack)
{
    Arena arena(app);
    const u32 position = car + kTrackPosition;
    // In ebx all through, and left there.
    trackdata::resetPlace(app, node, position);

    const u32 nodeOffset = node * kNodeBytes;
    const u32 row = arena.dword(kNodes) + nodeOffset;
    arena.setDword(car + kNode, node);
    const Float fromFixed = Float(kFromFixed);
    store(arena, car + kRoadFrame, fp::mul(nodePart(arena, row, kNodeRight), fromFixed));
    store(arena, car + kRoadFrame + 4, fp::mul(nodePart(arena, row, kNodeRight + 1), fromFixed));
    store(arena, car + kRoadFrame + 8, fp::mul(nodePart(arena, row, kNodeRight + 2), fromFixed));
    store(arena, car + kRoadUp, fp::mul(nodePart(arena, row, kNodeUp), fromFixed));
    store(arena, car + kRoadUp + 4, fp::mul(nodePart(arena, row, kNodeUp + 1), fromFixed));
    store(arena, car + kRoadUp + 8, fp::mul(nodePart(arena, row, kNodeUp + 2), fromFixed));
    store(arena, car + kRoadForward, fp::mul(nodePart(arena, row, kNodeForward), fromFixed));
    store(arena, car + kRoadForward + 4, fp::mul(fromFixed, nodePart(arena, row, kNodeForward + 1)));
    store(arena, car + kRoadForward + 8, fp::mul(nodePart(arena, row, kNodeForward + 2), fromFixed));
    for (const u32 axis : { kRoadFrame, kRoadUp, kRoadForward })
    {
        vertices::normaliseVector(app, car + axis);
    }
    // The road's frame turned over (0x4e0110), its three rows dotted with the offset below.
    float inverse[kMatrixDwords];
    vertices::vec::transpose(vertices::vec::floats(app, car + kRoadFrame), inverse);

    float offsetFloats[3];
    offsetFloats[0] = float(fp::mul(Float(s32(offset[0])), fromFixed));
    offsetFloats[1] = float(fp::mul(Float(s32(offset[1])), fromFixed));
    offsetFloats[2] = float(fp::mul(Float(s32(offset[2])), fromFixed));
    arena.setDword(car + kAcross, wordOf(offsetFloats[0]));
    const float shiftX = float(dotOf(offsetFloats, inverse));
    const float shiftY = float(dotOf(offsetFloats, inverse + 3));
    const float shiftZ = float(dotOf(offsetFloats, inverse + 6));
    const u32 nodePoint = arena.dword(kNodes) + nodeOffset;
    store(arena, car + kPlace, fp::add(fp::mul(integerAt(arena, nodePoint), fromFixed), Float(shiftX)));
    store(arena, car + kPlaceY, fp::add(fp::mul(integerAt(arena, nodePoint + 4), fromFixed), Float(shiftY)));
    store(arena, car + kPlaceZ, fp::add(fp::mul(integerAt(arena, nodePoint + 8), fromFixed), Float(shiftZ)));

    frontend::simopponents::carTrackEnvironment(app, car);
    // Handed whether it faces back in edx too, which it does not read: there as the code has it.
    frontend::simopponents::carTrackFrame(app, car);
    port::conv::frameFromRoad(arena.app(), car, facesBack);
    port::conv::lastFrameFromRoad(arena.app(), car, facesBack);

    store(arena, car + kRoadHeight, fp::mul(integerAt(arena, arena.dword(kNodes) + nodeOffset + 4), fromFixed));
    const Float rise = port::conv::carLowestPoint(arena.app(), car);
    arena.setDword(car + kClearance, 0);
    store(arena, car + kPlaceY, fp::sub(loadFloat(arena, car + kPlaceY), rise));

    u32 surface = 1;
    if (arena.byte(car + kDetached) == 0)
    {
        // The 1 it is handed in edx stays there after it, and this function leaves edx as it is.
        surface = trackdata::placeSurface(app, position, 1);
    }
    arena.setDword(car + kSurfaceWhole, surface);
    arena.setDword(car + kSurface, surface & kSurfaceMask);
    return surface & kSurfaceMask;
}

/* 0x4a1210: eight points round the car's box looked up on the track; each on a
 * polygon with a surface, and on the far side of the polygon by its normal, is a hit
 * for 0x42ee10 to make of it.  1 when one of them hit. */
nfs::u32 frontend::simroad::probeWalls(App* app, u32 car)
{
    Arena arena(app);
    float point[8][3];

    const u32 widthBits = arena.dword(car + kHalfWidth);
    const u32 heightBits = arena.dword(car + kHalfHeight);
    const u32 lengthBits = arena.dword(car + kHalfLength);
    const Float width = loadFloat(arena, car + kHalfWidth);
    const Float height = loadFloat(arena, car + kHalfHeight);
    const Float length = loadFloat(arena, car + kHalfLength);
    const Float shareWide = Float(kProbeShareWide);
    const Float shareHigh = Float(kProbeShareHigh);
    const Float shareLong = Float(kProbeShareLong);
    // The four low corners, then four round its middle.
    point[0][0] = float(-width);
    point[0][1] = float(-height);
    setBits(point[0][2], lengthBits);
    setBits(point[1][0], widthBits);
    point[1][1] = float(-height);
    setBits(point[1][2], lengthBits);
    setBits(point[2][0], widthBits);
    point[2][1] = float(-height);
    point[2][2] = float(-length);
    point[3][0] = float(-width);
    point[3][1] = float(-height);
    point[3][2] = float(-length);
    point[4][0] = float(fp::mul(-width, shareWide));
    point[4][1] = float(fp::mul(height, shareHigh));
    point[4][2] = float(fp::mul(length, shareLong));
    point[5][0] = float(fp::mul(shareWide, width));
    point[5][1] = float(fp::mul(shareHigh, height));
    point[5][2] = float(fp::mul(length, shareLong));
    setBits(point[6][0], widthBits);
    setBits(point[6][1], heightBits);
    point[6][2] = float(fp::mul(-length, shareLong));
    point[7][0] = float(-width);
    setBits(point[7][1], heightBits);
    point[7][2] = float(fp::mul(shareLong, -length));

    const Float toFixed = Float(kToFixedProbe);
    const Float fromFixed = Float(kFromFixedProbe);
    u32 position[kPositionDwords];
    u32 fixed[3];
    float normal[3], polygonPoint[3], toPoint[3];
    u32 hit = 0;
    for (u32 i = 0; i < 8; ++i)
    {
        std::memcpy(position, &app->getMemory<u32>(car + kTrackPosition), sizeof position);
        float* const at = point[i];
        vertices::vec::transform(1, at, vertices::vec::floats(app, car + kFrame), vertices::vec::floats(app, car + kPlace), at);
        for (u32 axis = 0; axis < 3; ++axis)
            fixed[axis] = u32(fp::toInteger<s32>(fp::mul(Float(at[axis]), toFixed)));
        std::memcpy(position + kPositionPoint / 4, fixed, sizeof fixed);
        trackdata::host::bringPlace(app, fixed, position, 1u);
        const u32 surface = trackdata::host::placeSurface(app, position, 1) & kSurfaceMask;
        if (position[kPositionOnRoad / 4] == 0 || position[kPositionPolygon / 4] == 0)
            continue;
        if (position[kPositionOff / 4] != 0 || surface == 0 || surface == kSurfaceProbesPass)
            continue;

        // The polygon's normal: each int16 doubled, in 16.16.
        const u32 polygonNormal = position[kPositionNormal / 4];
        for (u32 axis = 0; axis < 3; ++axis)
        {
            const s32 part = s32(std::int16_t(arena.word(polygonNormal + 2 * axis))) * 2;
            normal[axis] = float(fp::mul(Float(part), fromFixed));
        }
        // From a point of the polygon to the probe, against that normal.
        const u32* const onPolygon = position + kPositionOnPolygon / 4;
        const Float onPolygonX = fp::mul(Float(s32(onPolygon[0])), fromFixed);
        const Float onPolygonY = fp::mul(Float(s32(onPolygon[1])), fromFixed);
        const Float onPolygonZ = fp::mul(fromFixed, Float(s32(onPolygon[2])));
        const Float pointX = Float(at[0]), pointY = Float(at[1]), pointZ = Float(at[2]);
        polygonPoint[0] = float(onPolygonX);
        toPoint[0] = float(fp::sub(pointX, Float(polygonPoint[0])));
        polygonPoint[1] = float(onPolygonY);
        polygonPoint[2] = float(onPolygonZ);
        toPoint[1] = float(fp::sub(pointY, Float(polygonPoint[1])));
        toPoint[2] = float(fp::sub(pointZ, Float(polygonPoint[2])));
        if (jbe(fp::compare(0.0, dotOf(toPoint, normal))))
            continue;
        if (raceload::host::hit(app, car, at, normal, polygonPoint))
            hit = 1;
    }
    return hit;
}

/* 0x4a1610 (ApplyPredictedTrackContactCorrection in the nfs3-re names): the point
 * a thirty-second of its speed ahead of the bottom of the car's box, on the side it
 * is going to, looked up on the track.  On a road that rises sharply against the up
 * it had, it hits that as a wall; on any other, the road's frame goes half way to the
 * one there.  A car that has met the road is put back on it, and its speed down
 * through it, past a limit, stopped.  Then its spin, to bring its up to `wanted`, the
 * three floats it is called with (a host array it writes over), or to the road's when it has met it: nothing when
 * upright and nearly there.  Its stack arguments are written over, as the game does. */
void frontend::simroad::predictContact(App* app, u32 car, float* wanted)
{
    Arena arena(app);
    float roadCopy[kMatrixDwords];
    std::memcpy(roadCopy, vertices::vec::floats(app, car + kRoadFrame), sizeof roadCopy);
    float direction[3];
    std::memcpy(direction, vertices::vec::floats(app, car + kVelocity), sizeof direction);
    vertices::vec::normalise(direction);

    // The bottom of the box, as far out as the direction of its speed lies.
    float scaledRight[3], scaledForward[3];
    vertices::vec::scaleBy(1, vertices::vec::floats(app, car + kFrame), floatWithBits(arena.dword(car + kHalfWidth)),
                           scaledRight);
    vertices::vec::scaleBy(1, vertices::vec::floats(app, car + kForward), floatWithBits(arena.dword(car + kHalfLength)),
                           scaledForward);
    float boxOffset[3];
    boxOffset[0] = float(dotOf(direction, scaledRight));
    boxOffset[1] = float(-loadFloat(arena, car + kHalfHeight));
    boxOffset[2] = float(dotOf(direction, scaledForward));
    frontend::simroad::host::vectorByMatrix(boxOffset, vertices::vec::floats(app, car + kFrame), boxOffset);

    // That point, a thirty-second of its speed on.
    const Float step = floatConstant(arena, kThirtySecond);
    float ahead[3];
    const Float aheadX = fp::add(loadFloat(arena, car + kPlace), Float(boxOffset[0]));
    ahead[0] = float(fp::add(aheadX, fp::mul(loadFloat(arena, car + kVelocity), step)));
    const Float aheadY = fp::add(loadFloat(arena, car + kPlaceY), Float(boxOffset[1]));
    ahead[1] = float(fp::add(aheadY, fp::mul(loadFloat(arena, car + kVelocityY), step)));
    const Float aheadZ = fp::add(loadFloat(arena, car + kPlaceZ), Float(boxOffset[2]));
    ahead[2] = float(fp::add(fp::mul(step, loadFloat(arena, car + kVelocityZ)), aheadZ));

    u32 position[kPositionDwords];
    u32 fixed[3];
    std::memcpy(position, &app->getMemory<u32>(car + kTrackPosition), sizeof position);
    const Float toFixed = Float(kToFixedAhead);
    for (u32 axis = 0; axis < 3; ++axis)
        fixed[axis] = u32(fp::toInteger<s32>(fp::mul(Float(ahead[axis]), toFixed)));
    std::memcpy(position + kPositionPoint / 4, fixed, sizeof fixed);
    trackdata::host::bringPlace(app, fixed, position, 1u);
    const u32 surface = trackdata::host::placeSurface(app, position, 1) & kSurfaceMask;

    if (position[kPositionOnRoad / 4] != 0 && position[kPositionPolygon / 4] != 0
        && halfOf(position, kPositionShoulder) != 0 && surface != 0 && surface != kSurfaceProbesPass
        && position[kPositionOff / 4] == 0)
    {
        // The road's frame there: right, up, forward.
        u32 fixedFrame[kMatrixDwords], fixedOther[3];
        trackdata::host::takeFrame(app, position, fixedFrame, fixedOther);
        const Float fromFixed = Float(kFromFixedFrame);
        float frameAhead[kMatrixDwords];
        for (u32 i = 0; i < kMatrixDwords; ++i)
            frameAhead[i] = float(fp::mul(Float(s32(fixedFrame[i])), fromFixed));
        float upAhead[3];
        std::memcpy(upAhead, frameAhead + 3, sizeof upAhead);

        // How unlike the up it has, and whether it is going into it.
        const u32 differenceBits = bitsOf(fp::sub(Float(wanted[1]), Float(upAhead[1])));
        const float closeness = float(fp::sub(1.0, fromBits(magnitudeBelowNegated(fromBits(differenceBits), differenceBits))));
        const float into = float(dotOf(vertices::vec::floats(app, car + kVelocity), upAhead));
        if (jb(fp::compare(Float(closeness), loadFloat(arena, kClimbLimit))) && !jbe(fp::compare(0.0, Float(into)))
            && !jbe(fp::compare(Float(wanted[1]), Float(upAhead[1]))))
        {
            setBits(upAhead[1], 0);
            vertices::vec::normalise(upAhead);
            // The float the code pushes for it, the reach.
            const float reach = float(fp::mul(loadFloat(arena, car + kSpeed), floatConstant(arena, kThirtySecond)));
            raceload::host::boxHits(app, car, upAhead, ahead, &reach);
        }
        else
        {
            frontend::simviews::host::matrixSlerp(app, vertices::vec::floats(app, car + kRoadFrame),
                                                                        frameAhead, kPlusHalf, roadCopy);
        }
    }

    if (!jb(fp::compare(0.0, loadFloat(arena, car + kClearance))))
    {
        float putBack[3];
        std::memcpy(wanted, roadCopy + 3, 3 * sizeof(float));
        vertices::vec::scaleBy(1, wanted,
                               floatWithBits(bitsOf(-loadFloat(arena, car + kClearance))), putBack);
        vertices::vec::offset<true>(1, vertices::vec::floats(app, car + kPlace), putBack,
                                    vertices::vec::floats(app, car + kPlace));
        arena.setDword(car + kClearance, 0);
        float inverse[kMatrixDwords], onRoad[3];
        vertices::vec::transpose(roadCopy, inverse);
        frontend::simroad::host::vectorByMatrix(vertices::vec::floats(app, car + kVelocity), inverse, onRoad);
        if (jb(fp::compare(Float(onRoad[1]), loadFloat(arena, kBounceLimit))))
            setBits(onRoad[1], 0);
        frontend::simroad::host::vectorByMatrix(onRoad, roadCopy, vertices::vec::floats(app, car + kVelocity));
    }

    // Its up, or upside down its down, against the one wanted.
    const Float sign = fromBits(jb(fp::compare(0.0, loadFloat(arena, car + kUpright))) ? kPlusOne : kMinusOne);
    const u32 aboutZBits = bitsOf(fp::sub(fp::mul(sign, loadFloat(arena, car + kUp)), Float(wanted[0])));
    const u32 aboutXBits = bitsOf(fp::sub(Float(wanted[2]), fp::mul(sign, loadFloat(arena, car + kUpZ))));
    const Float aboutZ = fromBits(aboutZBits);
    const Float aboutX = fromBits(aboutXBits);

    const Float upright = fromBits(magnitudeBelowNegated(loadFloat(arena, car + kUpright), arena.dword(car + kUpright)));
    if (!jbe(fp::compare(upright, floatConstant(arena, kTiltUpright))))
    {
        const Float edge = Float(kTiltEdge);
        const bool tilted = !jbe(fp::compare(fromBits(magnitudeNotAboveNegated(aboutZ, aboutZBits)), edge))
                            || !jbe(fp::compare(fromBits(magnitudeNotAboveNegated(aboutX, aboutXBits)), edge));
        if (!tilted)
        {
            arena.setDword(car + kSpinX, 0);
            arena.setDword(car + kSpinZ, 0);
            return;
        }
    }
    const Float most = floatConstant(arena, kTiltMost);
    const Float lowest = Float(kTiltLowest);
    const auto clamped = [&](Float value, u32 bits) -> u32 {
        if (jb(fp::compare(0.0, value)))
            return jbe(fp::compare(value, most)) ? bits : kPlusHalf;
        return jbe(fp::compare(value, lowest)) ? kMinusHalf : bits;
    };
    const u32 spinZ = clamped(aboutZ, aboutZBits);
    const u32 spinX = clamped(aboutX, aboutXBits);
    arena.setDword(car + kSpinZ, spinZ);
    arena.setDword(car + kSpinX, spinX);
}

/* 0x4a1ce0: the car and what it is going into, edx the normal.  Going into it with
 * one of the probes (0x4a1210) hitting a wall, its clearance is gone, and upright:
 * its speed up the road's up and its spin are cut (less for what its handling and, a
 * lone player's race, its tuning ask), and the hit's sound and place set.  Then a car
 * no longer going into it: hardly turning and allowed to rest (0x49fde0), on the
 * road, it starts the idle shake (0x4296c0); else, upright, a kick from its spin. */
void frontend::simroad::reactToSurface(App* app, u32 car, const float* normal)
{
    Arena arena(app);
    const float into = float(dotOf(vertices::vec::floats(app, car + kVelocity), normal));
    if (!jbe(fp::compare(0.0, Float(into))) && probeWalls(app, car) != 0)
    {
        const Float upright = loadFloat(arena, car + kUpright);
        arena.setDword(car + kClearance, 0);
        if (!jbe(fp::compare(upright, Float(kBounceUpright))))
        {
            const u32 data = arena.dword(car + kData);
            if (data != 0)
            {
                // The share of its speed that stays.
                const Float share = Float(kBounceShare);
                const u32 race = gameSettings(arena).raceType;
                const float tuned = s32(gameSettings(arena).playMode) <= 1 && race != 1 && race != 2
                    ? float(fp::mul(fp::mul(Float(placeAt<float>(arena.app(), arena.dword(car + kTuning) + kTuningBounce)), share),
                                    loadFloat(arena, data + kDataBounce)))
                    : float(fp::mul(loadFloat(arena, data + kDataBounce), share));
                const Float wide = Float(tuned);
                const Float amount = !jbe(fp::compare(0.0, wide)) ? 0.0
                    : !jbe(fp::compare(wide, Float(kBounceMost))) ? 0.2 : wide;
                const u32 stays = bitsOf(fp::add(amount, Float(kBounceBase)));

                float inverse[kMatrixDwords], onRoad[3];
                vertices::vec::transpose(vertices::vec::floats(app, car + kRoadFrame), inverse);
                frontend::simroad::host::vectorByMatrix(vertices::vec::floats(app, car + kVelocity), inverse, onRoad);
                onRoad[1] = float(fp::mul(Float(onRoad[1]), fromBits(stays)));
                frontend::simroad::host::vectorByMatrix(onRoad, vertices::vec::floats(app, car + kRoadFrame),
                                                     vertices::vec::floats(app, car + kVelocity));
                vertices::scaleVectorsBy(app, 1, car + kSpinX, floatWithBits(stays),
                                                                car + kSpinX);
            }

            const u32 hit = magnitudeBelowNegated(Float(into), bitsOf(Float(into)));
            const Float level = fp::mul(fromBits(hit), floatConstant(arena, kHitToSound));
            arena.setDword(car + kSoundBand, 0);
            arena.setDword(car + kSoundKind, arena.dword(car + kSurface) | kSoundKindHit);
            store(arena, car + kSoundLevel, level);
            // The hit's place: three quarters to the back and to the bottom of its box.
            const Float boxShare = Float(kBoxShare);
            float scaledUp[3], scaledForward[3];
            const u32 byHeight = bitsOf(fp::mul(loadFloat(arena, car + kHalfHeight), boxShare));
            vertices::vec::scaleBy(1, vertices::vec::floats(app, car + kUp), floatWithBits(byHeight), scaledUp);
            const u32 byLength = bitsOf(fp::mul(loadFloat(arena, car + kHalfLength), boxShare));
            vertices::vec::scaleBy(1, vertices::vec::floats(app, car + kForward), floatWithBits(byLength), scaledForward);
            vertices::vec::offset<false>(1, vertices::vec::floats(app, car + kPlace), scaledForward,
                                         vertices::vec::floats(app, car + kHitPoint));
            vertices::vec::offset<false>(1, vertices::vec::floats(app, car + kHitPoint), scaledUp,
                                         vertices::vec::floats(app, car + kHitPoint));
        }
    }

    const Float resting = Float(vertices::vec::dot(vertices::vec::floats(app, car + kVelocity), normal));
    if (!jb(fp::compare(resting, loadFloat(arena, kBounceLimit))))
        return;

    const Float restSpin = floatConstant(arena, kRestSpin);
    const auto spinIsSmall = [&](u32 axis) {
        const Float value = loadFloat(arena, car + axis);
        u32 magnitude;
        if (jbe(fp::compare(0.0, value)))
            magnitude = arena.dword(car + axis);
        else
            magnitude = bitsOf(-value);
        return jb(fp::compare(fromBits(magnitude), restSpin));
    };
    if (spinIsSmall(kSpinX) && spinIsSmall(kSpinY) && spinIsSmall(kSpinZ))
    {
        if (frontend::simopponents::carTiltedOver(app, car) != 0
            && !jb(fp::compare(0.0, loadFloat(arena, car + kClearance))))
        {
            arena.setWord(car + kContacts, 0);
            racestart::startIdleShakeOf(arena.app(), car);
            return;
        }
    }
    if (s32(arena.dword(car + kUpright)) > kKickUprightBits)
    {
        const Float toKick = Float(kSpinToKick);
        const Float spinY = loadFloat(arena, car + kSpinY);
        store(arena, car + kKickY, fp::mul(spinY, toKick));
        store(arena, car + kKickX, fp::mul(toKick, spinY));
    }
}

/* 0x4a21a0: a car in a tunnel (0x420bf0) that has reached its node's roof: its
 * box against the road's point, moved up by that height, facing down, and the spin
 * that gives it clamped (0x4a20c0). */
void frontend::simroad::hitTunnelRoof(App* app, u32 car)
{
    Arena arena(app);
    const u32 node = arena.dword(car + kCurrentNode);
    if (trackdata::placeInTunnel(app, car + kPlace, node) == 0)
        return;
    const Float roof = fromBits(arena.dword(arena.dword(kRoofHeights) + node * 4));
    float down[3];
    for (u32 axis = 0; axis < 3; ++axis)
        setBits(down[axis], arena.dword(car + kRoadUp + 4 * axis) ^ 0x80000000u);
    if (!jb(fp::compare(fp::add(loadFloat(arena, car + kRoadHeight), roof), loadFloat(arena, car + kPlaceY))))
        return;
    float point[3];
    std::memcpy(point, vertices::vec::floats(app, car + kRoadPoint), sizeof point);
    point[1] = float(fp::add(Float(point[1]), roof));
    // The reach the code pushes for it: the dword 0.
    const float reach = floatWithBits(0);
    raceload::host::boxHits(app, car, down, point, &reach);
    port::conv::clampSpin(arena.app(), car);
}

/* 0x4a2260: the downforce and the drag.  Upright and at a speed, going forward, a
 * car is pressed down its own up by its handling's number and its speed forward,
 * doubled unless its flags say.  With its wheels on something, it then loses speed in
 * the world's x and z, by the square of each, the more the more its axes lie along
 * that one. */
namespace
{

/* Its body, a function of its own as it was before the core: fp:: is the host's arithmetic, which
 * of two NaNs keeps the one the compiler happens to put first, and laid out inside the core a pair
 * of NaNs of opposite signs came out the other way round. */
void downforceAndDragIn(nfs::App* app, Arena& arena, u32 car)
{
    const u32 data = arena.dword(car + kData);
    if (data == 0)
        return;

    if (!(arena.byte(car + kFlags) & kFlagsNoDownforce)
        && !jbe(fp::compare(loadFloat(arena, car + kUpright), Float(kDownforceUpright)))
        && s32(arena.dword(car + kSpeed)) > kDownforceSpeedBits)
    {
        u32 downforce = arena.dword(data + kDataDownforce);
        const float forward = float(dotOf(arena, car + kVelocity, car + kForward));
        if (!(arena.byte(car + kFlags) & kFlagsDownforceOnce))
            downforce = bitsOf(fp::mul(fromBits(downforce), Float(kDownforceDoubled)));
        float inverse[kMatrixDwords], onCar[3];
        vertices::vec::transpose(vertices::vec::floats(app, car + kFrame), inverse);
        frontend::simroad::host::vectorByMatrix(vertices::vec::floats(app, car + kVelocity), inverse, onCar);
        if (jb(fp::compare(0.0, Float(forward))))
            onCar[1] = float(fp::sub(Float(onCar[1]), fp::mul(fromBits(downforce), Float(forward))));
        frontend::simroad::host::vectorByMatrix(onCar, vertices::vec::floats(app, car + kFrame),
                                             vertices::vec::floats(app, car + kVelocity));
    }

    if (arena.word(car + kContacts) == 0)
        return;

    const Float velocityX = loadFloat(arena, car + kVelocity);
    const Float velocityZ = loadFloat(arena, car + kVelocityZ);
    const Float ofUp = fromBits(kDragOfUp);
    const Float ofRight = fromBits(kDragOfRight);
    const Float ofForward = fromBits(arena.byte(car + kFlags) & kFlagsNoDownforce ? kDragOfForwardNoDownforce : kDragOfForward);
    const auto part = [&](u32 offset) {
        return fromBits(magnitudeBelowNegated(loadFloat(arena, car + offset), arena.dword(car + offset)));
    };
    const Float rightX = part(kFrame), rightZ = part(kFrame + 8);
    const Float upX = part(kUp), upZ = part(kUp + 8);
    const Float forwardX = part(kForward);
    const u32 forwardZBits = magnitudeBelowNegated(loadFloat(arena, car + kForward + 8), arena.dword(car + kForward + 8));
    const Float forwardZ = fromBits(forwardZBits);
    const Float dragX = fp::add(fp::add(fp::mul(ofUp, upX), fp::mul(ofRight, rightX)), fp::mul(ofForward, forwardX));
    const Float dragZ = fp::add(fp::add(fp::mul(ofUp, upZ), fp::mul(ofRight, rightZ)), fp::mul(ofForward, forwardZ));
    const Float scaledX = fp::mul(dragX, fp::mul(velocityX, velocityX));
    const Float scaledZ = fp::mul(dragZ, fp::mul(velocityZ, velocityZ));
    const Float step = floatConstant(arena, kDragThirtySecond);
    const u32 lossX = bitsOf(fp::mul(scaledX, step));
    const u32 lossZ = bitsOf(fp::mul(step, scaledZ));

    // Against the speed.
    u32 changeX = lossX;
    if (jb(fp::compare(0.0, loadFloat(arena, car + kVelocity))))
        changeX = bitsOf(-fromBits(lossX));
    store(arena, car + kVelocity, fp::add(loadFloat(arena, car + kVelocity), fromBits(changeX)));
    u32 changeZ = lossZ;
    if (jb(fp::compare(0.0, loadFloat(arena, car + kVelocityZ))))
        changeZ = bitsOf(-fromBits(lossZ));
    store(arena, car + kVelocityZ, fp::add(loadFloat(arena, car + kVelocityZ), fromBits(changeZ)));
}

}  // namespace

void frontend::simroad::downforceAndDrag(App* app, u32 car)
{
    Arena arena(app);
    downforceAndDragIn(app, arena, car);
}

/* 0x4a2690: an active car's numbers as it stands on the road: its axes along the
 * road's up, its frame following (0x4a0f30, 0x4a1090), and how far across the road
 * it is.  The vector that takes for the road's right is all of one byte of the node,
 * its first, where 0x4a0aa0 takes three: so the game has it. */
void frontend::simroad::settle(App* app, u32 car)
{
    Arena arena(app);
    if (arena.byte(car + kActive) == 0 || arena.byte(car + kDetached) != 0)
        return;
    // The road's up, copied.
    float upFloats[3];
    std::memcpy(upFloats, vertices::vec::floats(app, car + kRoadUp), sizeof upFloats);
    store(arena, car + kRightAgainstRoad, dotOf(vertices::vec::floats(app, car + kFrame), upFloats));
    store(arena, car + kUpright, dotOf(vertices::vec::floats(app, car + kUp), upFloats));
    store(arena, car + kForwardAgainstRoad, dotOf(vertices::vec::floats(app, car + kForward), upFloats));
    port::conv::followFrame(arena.app(), car, upFloats, arena.dword(car + kUpright));
    port::conv::easeFrame(arena.app(), car);

    const Float fromFixed = Float(kFromFixedSettle);
    const u32 point = arena.dword(kNodes) + arena.dword(car + kCurrentNode) * kNodeBytes;
    float nodePoint[3] = {};
    nodePoint[0] = float(fp::mul(integerAt(arena, point), fromFixed));
    nodePoint[1] = float(fp::mul(integerAt(arena, point + 4), fromFixed));
    nodePoint[2] = float(fp::mul(integerAt(arena, point + 8), fromFixed));
    float fromNode[3] = {};
    vertices::vec::offset<false>(1, vertices::vec::floats(app, car + kPlace), nodePoint, fromNode);

    const Float side = nodePart(arena, arena.dword(kNodes) + arena.dword(car + kCurrentNode) * kNodeBytes, kNodeRight);
    float nodeSide[3] = {};
    nodeSide[0] = float(fp::mul(side, fromFixed));
    nodeSide[1] = float(fp::mul(side, fromFixed));
    nodeSide[2] = float(fp::mul(fromFixed, side));
    store(arena, car + kAcross, dotOf(fromNode, nodeSide));
}

/* 0x4a2bc0: how far across the road the car is at its node: its point from the
 * node's, along the road's right.  The answer stays on the x87. */
nfs::ExtendedResult frontend::simroad::offsetAcrossValue(App* app, u32 car)
{
    const Arena arena(app);
    const u32 point = arena.dword(kNodes) + arena.dword(car + kCurrentNode) * kNodeBytes;
    const Float fromFixed = Float(kFromFixedAcross);
    const float nodePoint[3] = {float(fp::mul(integerAt(arena, point), fromFixed)),
                                float(fp::mul(integerAt(arena, point + 4), fromFixed)),
                                float(fp::mul(fromFixed, integerAt(arena, point + 8)))};
    float fromNode[3];
    vertices::vec::offset<false>(1, vertices::vec::floats(app, car + kPlace), nodePoint, fromNode);
    return vertices::vec::dot(vertices::vec::floats(app, car + kRoadFrame), fromNode);
}

/* 0x4a2cc0: a turn by three angles, the stack's first three, as one matrix at `out`,
 * their magnitudes added to the float the fourth points at; 1 when one of them is not
 * nothing.  The turn about y is worked out in any case. */
nfs::u32 frontend::simroad::turnMatrix(App* app, u32 out, u32 angleX, u32 angleY, u32 angleZ,
                                       u32 total)
{
    return host::turnMatrix(app, vertices::vec::floats(app, out), angleX, angleY, angleZ,
                            vertices::vec::floats(app, total));
}

/* turnMatrix on host pointers: the matrix to `out` and the float at `total` where the caller holds
 * them. */
nfs::u32 frontend::simroad::host::turnMatrix(App* app, float* out, u32 angleX, u32 angleY, u32 angleZ, float* total)
{
    const Float x = fromBits(magnitudeNotAboveNegated(fromBits(angleX), angleX));
    const Float y = fromBits(magnitudeNotAboveNegated(fromBits(angleY), angleY));
    const Float z = fromBits(magnitudeNotAboveNegated(fromBits(angleZ), angleZ));
    *total = float(fp::add(fp::add(fp::add(x, y), z), Float(*total)));

    // The angles as the code pushes them for the turns, which take their addresses.
    const float aboutY = floatWithBits(angleY), aboutX = floatWithBits(angleX), aboutZ = floatWithBits(angleZ);
    float yOnly[kMatrixDwords], xOnly[kMatrixDwords], yAndX[kMatrixDwords], zOnly[kMatrixDwords];
    ea::host::rotateAboutY(app, yOnly, &aboutY);
    u32 turned = jb(fp::compare(0.0, y)) ? 1 : 0;
    if (jb(fp::compare(0.0, x)))
    {
        ea::host::rotateAboutX(app, xOnly, &aboutX);
        vertices::vec::multiply(xOnly, yOnly, yAndX);
        turned = 1;
    }
    else
    {
        std::memcpy(yAndX, yOnly, sizeof yAndX);
    }
    if (jb(fp::compare(0.0, z)))
    {
        ea::host::rotateAboutZ(app, zOnly, &aboutZ);
        vertices::vec::multiply(yAndX, zOnly, out);
        turned = 1;
    }
    else
    {
        std::memcpy(out, yAndX, sizeof yAndX);
    }
    return turned;
}

/* 0x4a2f10 and 0x4a2f30: what a car's +0x614 points at: a thirty-second of its
 * spin put on its frame, and a sixty-fourth (0x4a2e20). */
void frontend::simroad::spinThirtySecond(App* app, u32 car)
{
    Arena arena(app);
    port::conv::spinStep(arena.app(), car, 0x20);
}

void frontend::simroad::spinSixtyFourth(App* app, u32 car)
{
    Arena arena(app);
    port::conv::spinStep(arena.app(), car, 0x40);
}

}
