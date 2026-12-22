#include "native_frontend_rendereffects.h"
#include "crt.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_collide.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_simeffects.h"
#include "native_graphics.h"
#include "native_vertices.h"
#include "native_render.h"
#include "port_snd.h"
#include <nfs3hp.h>
#include <cstring>
#include <iterator>

/* What the race's drawing does around the port's vertex and polygon code,
 * decompiled:
 *
 *   the skid marks         a wheel's sliding laid down as segments, shared out
 *                          among 64 strips of 16 (0x4db940, 0x4db8b0,
 *                          0x4db750, 0x4c6cb0), and drawn (0x4c6f00);
 *   the depth buckets      polygons sorted by depth without the card's z-buffer
 *                          (0x4c7180, 0x4c7260, 0x4c7380, 0x4c7400,
 *                          0x4c7480, 0x4c7580, 0x4c76e0, 0x4c7940), and
 *                          the frame's clearing of them;
 *   the blinking quads     eight lights on the track (0x4c9f70);
 *   the particles          their fade, their tables cleared, a camera's change
 *                          (0x4cb220, 0x4cb6f0, 0x4cb730, 0x4cc540),
 *                          and the race frame's passes over them, the drops' and
 *                          the sparks' (0x4cc5c0, 0x4cc600, 0x4dedf0);
 *   the smoke              a puff at a point of a view's (0x4dd930);
 *   the textures           a shape made a texture (0x4d4080), an 8-bit shape
 *                          widened (0x4d3380), a bar of the cabin's strip
 *                          (0x4d4440), and sfx.fsh's load (0x4d5370,
 *                          0x4cb590, 0x4d56f0).
 *
 * Their state stays in arena memory, where the port's functions read it.
 *
 * Each function is a typed core in frontend::rendereffects (native_frontend_rendereffects.h), in a frame of its
 * own where it hands a buffer of its frame to a function that takes it by address (fe::Locals).  A
 * core of this round's three files (rendercars, rendereffects, raceloading) calls another as C++, and
 * the typed cores of other files too; native_vertices.h's among them. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

/* The port's View Angle (the port's View Angle change), in nfs3hp_main.cpp. */
nfs::u32 viewAngleFor(nfs::App* app, nfs::u32 angle);

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::u32;
using nfs::s32;
using std::uint8_t;

/* A value's low byte and its second byte replaced, the rest as it is.  Kept for the answers that other
 * files' callers hand on as their own (fadeParticles' and loadShapeTexture's): the full word is part of
 * what they give back. */
constexpr u32 withLow(u32 value, uint8_t low)
{
    return (value & 0xffffff00u) | low;
}

constexpr u32 withHigh(u32 value, uint8_t high)
{
    return (value & 0xffff00ffu) | (u32(high) << 8);
}

/* A float from its bits, as a stack argument holds it. */
float floatOfBits(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* A float of the game's, as fld dword reads it. */
double floatOf(const Arena& arena, u32 address)
{
    return arena.floatAt(address);
}

/* A double of the game's constants, as fld and fmul qword read it. */
double doubleOf(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* What a jump after fcomp a, b takes: the word's c3, c2 and c0, unordered all of them. */
bool jumpsBelow(double a, double b)            // jb
{
    return (fp::compare(a, b) & 0x100) != 0;
}

bool jumpsBelowOrEqual(double a, double b)     // jbe
{
    return (fp::compare(a, b) & 0x4100) != 0;
}

/* `count` dwords from one place to another, as movsd moves them. */
void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

/* An index held to a table of `last` and one. */
u32 clampedBucket(s32 index, s32 last)
{
    return index < 0 ? 0 : index > last ? u32(last) : u32(index);
}

// The registers a function's pushes keep; the rest it leaves as they fall.

// The race's data.
constexpr u32 kDisplayFlags = 0x7a3a58;      // byte; bit 2 a card with alpha
constexpr u32 kDrawnOnCard = 0x7a3a60;       // 0: polygons sorted here, no z-buffer
constexpr u32 kFrameTime = 0x7d3684;
constexpr u32 kVertexCode = 0x14;            // a corner's clip code, a byte

/* ---------------------------------------------------------------------------
 * The skid marks: 0x4db940, 0x4db8b0, 0x4db750, 0x4c6cb0, 0x4c6f00
 * ------------------------------------------------------------------------- */

constexpr u32 kSkidStrips = 0x560110;        // the strips' block
constexpr u32 kSkidStripBytes = 0x340;
constexpr u32 kSkidStripNow = 0x7d5754;      // the one being laid
constexpr u32 kSkidStripsUsed = 0x7d5758;    // how many have been, 64 at most
constexpr u32 kSkidDrawnAt = 0x7d5750;       // the time they were last drawn
constexpr s32 kSkidStripsMost = 0x40;
constexpr u32 kSkidSegmentsMost = 0x10;

// A strip.
constexpr u32 kStripOrigin = 0;              // a point, three floats
constexpr u32 kStripCount = 0xc;             // its segments
constexpr u32 kStripCorners = 0x10;          // four corners of 12 bytes a segment
constexpr u32 kStripCornersBytes = 48;
constexpr u32 kStripTextures = 0x310;        // a byte a segment: which texture
constexpr u32 kStripAlphas = 0x320;          // two bytes a segment: how dark at its ends

constexpr float kSkidLift = 0.075f;  // [0x540218]; how far above the road they lie
constexpr float kSkidFarApart = 4194304.0f;  // [0x54021c]; past this from the origin, a new strip
constexpr u32 kSkidTextures = 0x8b41c8;      // a texture's record, by a segment's byte

/* What 0x4c6cb0 asks of one axis: whether the two are as far apart as its bound. */
bool farApartOnAxis(float origin, float point, double bound)
{
    const float difference = float(fp::sub(double(origin), double(point)));
    const float size = jumpsBelowOrEqual(0.0, difference) ? difference : float(-double(difference));
    return !jumpsBelow(size, bound);
}

u32 skidStripOf(const Arena& arena, u32 index)
{
    return arena.dword(kSkidStrips) + index * kSkidStripBytes;
}

}  // namespace

/* 0x4c6cb0: a segment from `from` to `to` (two sides each, six floats, where the caller holds
 * them) with its ends' alphas, on the strip being laid, or a new one when that one is full
 * or far from here; `mode` 0 lays none, 2 is the textures' second pair. */
void frontend::rendereffects::skidAddSegment(App* app, const float* from, const float* to, u32 alphaFrom, u32 alphaTo, u32 mode)
{
    Arena arena(app);
    float toSides[6], fromSides[6];
    const double lift = double(kSkidLift);
    std::memcpy(toSides, to, sizeof toSides);
    toSides[1] = float(fp::add(double(to[1]), lift));
    toSides[4] = float(fp::add(double(to[4]), lift));
    std::memcpy(fromSides, from, sizeof fromSides);
    fromSides[1] = float(fp::add(double(from[1]), lift));
    fromSides[4] = float(fp::add(lift, double(from[4])));
    if (mode == 0)
        return;

    u32 strip = skidStripOf(arena, arena.dword(kSkidStripNow));
    bool newStrip = arena.dword(strip + kStripCount) == kSkidSegmentsMost;
    if (!newStrip)
    {
        const double bound = double(kSkidFarApart);
        const float* origin = vertices::vec::floats(app, strip);
        newStrip = farApartOnAxis(origin[0], to[0], bound) || farApartOnAxis(origin[1], to[1], bound)
                   || farApartOnAxis(origin[2], to[2], bound);
    }
    if (newStrip)
    {
        const u32 used = arena.dword(kSkidStripsUsed);
        if (s32(used) < kSkidStripsMost)
        {
            arena.setDword(kSkidStripNow, used);
            arena.setDword(kSkidStripsUsed, used + 1);
        }
        else
        {
            const u32 now = arena.dword(kSkidStripNow);
            arena.setDword(kSkidStripNow, s32(now) < kSkidStripsMost - 1 ? now + 1 : 0);
        }
        strip = skidStripOf(arena, arena.dword(kSkidStripNow));
        arena.setDword(strip + kStripCount, 0);
    }
    if (newStrip || arena.dword(strip + kStripCount) == 0)
        std::memcpy(&app->getMemory<float>(strip + kStripOrigin), to, 3 * sizeof(float));

    const u32 count = arena.dword(strip + kStripCount);
    const u32 corners = strip + kStripCorners + count * kStripCornersBytes, alphas = strip + kStripAlphas + 2 * count;
    frontend::simeffects::host::skidSegmentPut(&app->getMemory<float>(corners), &app->getMemory<std::uint8_t>(alphas), fromSides,
                                         toSides, alphaFrom & 0xff, alphaTo & 0xff);
    const u32 random = port::nextRandom(app);
    uint8_t texture = uint8_t(random & 1);
    const u32 countNow = arena.dword(strip + kStripCount);
    if (mode == 2)
    {
        texture = uint8_t(texture + 2);
    }
    arena.setByte(strip + kStripTextures + countNow, texture);
    arena.setDword(strip + kStripCount, arena.dword(strip + kStripCount) + 1);
}

/* 0x4db750: a piece of the mark from `from` to `to` (six floats each, where the caller holds them),
 * halved until it is short (14) or three times halved, its alpha going from one end's to the other's. */
void frontend::rendereffects::skidSubdivide(App* app, u32 depth, const float* from, const float* to, u32 alphaFrom, u32 alphaToWord, u32 mode)
{
    Arena arena(app);
    const uint8_t alphaToIn = uint8_t(alphaToWord);
    constexpr u32 kShortEnough = 0x41600000;  // 14.0f
    constexpr u32 kHalf = 0x54970c;           // a double
    constexpr s32 kDeepest = 3;
    const uint8_t alphaTo = mode == 2 ? uint8_t(0) : alphaToIn;
    const u32 alphaEnd = alphaFrom & 0xff;
    if (frontend::renderobjects::host::withinFlatDistance(app, from, to, kShortEnough) != 0
        || s32(depth) >= kDeepest)
    {
        skidAddSegment(app, from, to, alphaEnd, u32(alphaTo), mode);
        return;
    }

    float middle[6] = {};
    const double half = doubleOf(arena, kHalf);
    for (u32 at = 0; at < 6; ++at)
    {
        const double sum = fp::add(double(from[at]), double(to[at]));
        middle[at] = float(at == 5 ? fp::mul(half, sum) : fp::mul(sum, half));
    }
    const u32 alphaMiddle = ((u32(alphaTo) + alphaEnd) >> 1) & 0xff;
    skidSubdivide(app, depth + 1, from, middle, alphaEnd, alphaMiddle, mode);
    skidSubdivide(app, depth + 1, middle, to, alphaMiddle, u32(alphaTo), mode);
}

/* 0x4db8b0: the two sides of a mark at `centre`, as wide across the way from
 * `from` to `to` and the wheel's axle `axle`, six floats to `out`. */
void frontend::rendereffects::skidStrip(App* app, const float* centre, const float* from, const float* to, const float* axle, float* out)
{
    Arena arena(app);
    constexpr double kHalfWidth = 0.18;  // [0x549714]
    float way[3] = {};
    float across[3] = {};
    way[0] = float(fp::sub(double(to[0]), double(from[0])));
    way[1] = float(fp::sub(double(to[1]), double(from[1])));
    way[2] = float(fp::sub(double(to[2]), double(from[2])));
    vertices::vec::normalise(way);
    frontend::simcameras::host::cross(way, axle, across);

    const double width = kHalfWidth;
    out[0] = float(fp::sub(double(centre[0]), fp::mul(double(across[0]), width)));
    out[1] = float(fp::sub(double(centre[1]), fp::mul(double(across[1]), width)));
    out[2] = float(fp::sub(double(centre[2]), fp::mul(double(across[2]), width)));
    out[3] = float(fp::add(fp::mul(double(across[0]), width), double(centre[0])));
    out[4] = float(fp::add(fp::mul(double(across[1]), width), double(centre[1])));
    out[5] = float(fp::add(fp::mul(width, double(across[2])), double(centre[2])));
}

namespace
{

// A wheel's mark as it is laid.
constexpr u32 kWheelMarks = 0x8b7ba0;
constexpr u32 kWheelMarksPerCar = 0xd0;
constexpr u32 kWheelMarkBytes = 0x34;
constexpr u32 kMarkTime = 0;
constexpr u32 kMarkSides = 4;                // two sides, three floats each
constexpr u32 kMarkPoint = 0x1c;             // where it last was
constexpr u32 kMarkAlpha = 0x28;             // a byte
constexpr u32 kMarkSliding = 0x2c;           // whether it was, at its last call
constexpr u32 kMarkFresh = 0x30;             // nothing laid since it started

}  // namespace

/* 0x4db940: a car's wheel at `position` and with axle `axle` (three 16.16 integers each, where
 * the caller holds them), sliding or not as `released` is clear or set, as hard as `strength`: a
 * mark begun, laid on or ended. */
void frontend::rendereffects::skidWheel(App* app, u32 car, u32 wheel, const u32* position, const u32* axle, u32 released, u32 strength)
{
    Arena arena(app);
    constexpr double kToFloat = 1.52587890625e-05;  // [0x54971c]
    constexpr double kToAlpha = 65536.0;  // [0x549724]
    constexpr u32 kLayFrom = 0x3f000000;      // 0.5f: moved this far, more is laid
    constexpr u32 kEndFrom = 0x3e4ccccd;      // 0.2f
    float sides[6] = {};
    float axleNow[3] = {};
    float here[3] = {};

    const double toFloat = kToFloat;
    for (u32 at = 0; at < 3; ++at)
        here[at] = float(fp::mul(s32(position[at]), toFloat));
    for (u32 at = 0; at < 2; ++at)
        axleNow[at] = float(fp::mul(s32(axle[at]), toFloat));
    axleNow[2] = float(fp::mul(toFloat, s32(axle[2])));
    const u32 mark = kWheelMarks + (car & 0xf) * kWheelMarksPerCar + wheel * kWheelMarkBytes;

    // How hard, from 0 to 1, to an alpha of 0 to 255 by 143 >> 16.
    const u32 given = strength;
    const u32 atLeastZero = jumpsBelowOrEqual(0.0, floatOfBits(strength)) ? given : 0;
    float least;
    std::memcpy(&least, &atLeastZero, sizeof least);
    const float bounded = jumpsBelowOrEqual(1.0, least) ? 1.0f : least;
    const s32 scaled = fp::toInteger<s32>(fp::mul(bounded, kToAlpha));
    const u32 alpha = u32(s32(u32(scaled) * 143u) >> 16);

    if (released == 0)
    {
        const u32 since = arena.dword(kFrameTime) - arena.dword(mark + kMarkTime);
        if (s32(since) <= 0)
            return;
    }
    const u32 now = arena.dword(kFrameTime);
    const u32 sliding = arena.dword(mark + kMarkSliding);
    arena.setDword(mark + kMarkTime, now);
    if (sliding == 0)
    {
        if (released != 0)
            return;
        arena.setDword(mark + kMarkSliding, 1);
        std::memcpy(&app->getMemory<float>(mark + kMarkSides), here, sizeof here);
        std::memcpy(&app->getMemory<float>(mark + kMarkSides + 12), here, sizeof here);
        std::memcpy(&app->getMemory<float>(mark + kMarkPoint), here, sizeof here);
        arena.setDword(mark + kMarkFresh, 1);
        arena.setByte(mark + kMarkAlpha, 0);
        return;
    }

    const float* point = vertices::vec::floats(app, mark + kMarkPoint);
    float* markSides = &app->getMemory<float>(mark + kMarkSides);
    // Nonzero when the mark's point is within `limit` of here.
    const auto nearHere = [&](u32 limit) {
        return frontend::renderobjects::host::withinFlatDistance(app, point, here, limit);
    };
    if (released != 0)
    {
        // The wheel has stopped sliding: the last of the mark, fading out.
        if (arena.dword(mark + kMarkFresh) == 0 && nearHere(kEndFrom) == 0)
        {
            skidStrip(app, here, point, here, axleNow, sides);
            skidSubdivide(app, 0u, markSides, sides, u32(arena.byte(mark + kMarkAlpha)), 0u, 2u);
            std::memcpy(markSides, sides, 3 * sizeof(float));
            std::memcpy(markSides + 3, sides + 3, 3 * sizeof(float));
            std::memcpy(&app->getMemory<float>(mark + kMarkPoint), here, sizeof here);
        }
        arena.setDword(mark + kMarkSliding, 0);
        return;
    }

    // Sliding on: laid on when it has moved far enough.
    if (nearHere(kLayFrom) != 0)
        return;
    skidStrip(app, here, point, here, axleNow, sides);
    if (arena.dword(mark + kMarkFresh) != 0)
    {
        skidStrip(app, point, point, here, axleNow, markSides);
        arena.setDword(mark + kMarkFresh, 0);
    }
    skidSubdivide(app, 0u, markSides, sides, u32(arena.byte(mark + kMarkAlpha)), alpha & 0xff, 1u);
    arena.setDword(mark + kMarkSliding, 1);
    std::memcpy(markSides, sides, 3 * sizeof(float));
    std::memcpy(markSides + 3, sides + 3, 3 * sizeof(float));
    std::memcpy(&app->getMemory<float>(mark + kMarkPoint), here, sizeof here);
    arena.setByte(mark + kMarkAlpha, uint8_t(alpha));
}

namespace
{

// A polygon of the lists.
constexpr u32 kPolygonNext = 0;
constexpr u32 kPolygonKind = 4;              // a word: 0 and 2 quads, 1 and 3 triangles
constexpr u32 kPolygonLayer = 6;             // a word
constexpr u32 kPolygonCorners = 8;           // four pointers
constexpr u32 kPolygonTexture = 0x18;
constexpr u32 kPolygonDepth = 0x1c;          // a float
constexpr u32 kPolygonBytes = 0x20;
constexpr u32 kVertexBytes = 0x20;
constexpr u32 kVertexDepth = 8;              // a float
constexpr u32 kVertexColour = 0x10;

}  // namespace

/* 0x4c6f00: the strips near the view, newest first, drawn as one list. */
nfs::u32 frontend::rendereffects::skidMarksDraw(App* app, u32 view)
{
    Arena arena(app);
    constexpr u32 kNearEnough = 0x42480000;   // 50.0f
    constexpr u32 kViewPosition = 8, kViewCamera = 0x38, kViewMatrix = 0x44;
    constexpr u32 kSkidDepth = 0x7dcfec;
    constexpr u32 kOpaque = 0xffffff;
    u32 first = 0, last = 0;
    if (gameSettings(arena).effectsLevel == 2)
        return view;

    for (u32 index = arena.dword(kSkidStripsUsed); --index != u32(-1);)
    {
        const u32 strip = skidStripOf(arena, index);
        if (frontend::renderobjects::host::withinFlatDistance(app, vertices::vec::floats(app, strip),
                                                      vertices::vec::floats(app, view + kViewPosition), kNearEnough) == 0)
            continue;
        const u32 corners = arena.dword(strip + kStripCount) << 2;
        if (corners == 0)
            continue;
        u32 vertices;
        if (rendercars::host::arenaTake(app, &vertices, corners << 5) == 0)
            continue;
        u32 segment = arena.dword(strip + kStripCount);
        vertices::objectVerticesOf(app, std::int32_t(corners), strip + kStripCorners, view + kViewMatrix,
                                                         view + kViewCamera, vertices);
        collide::layerNothing(app, segment, 5u);
        u32 texture = strip + kStripTextures, alpha = strip + kStripAlphas;
        while (--segment != u32(-1))
        {
            u32 polygon;
            if (rendercars::host::arenaTake(app, &polygon, kPolygonBytes) != 0)
            {
                if (first == 0)
                    first = polygon;
                else
                    arena.setDword(last, polygon);
                arena.setDword(polygon + kPolygonNext, 0);
                last = polygon;
                arena.setWord(polygon + kPolygonKind, 0);
                arena.setWord(polygon + kPolygonLayer, 0);
                for (u32 corner = 0; corner < 4; ++corner)
                    arena.setDword(polygon + kPolygonCorners + 4 * corner, vertices + corner * kVertexBytes);
                arena.setDword(polygon + kPolygonTexture, arena.dword(kSkidTextures + 4 * arena.byte(texture)));
                const u32 colourNear = (u32(arena.byte(alpha)) << 24) | kOpaque;
                arena.setDword(vertices + kVertexBytes + kVertexColour, colourNear);
                arena.setDword(vertices + kVertexColour, colourNear);
                const u32 colourFar = (u32(arena.byte(alpha + 1)) << 24) | kOpaque;
                arena.setDword(vertices + 3 * kVertexBytes + kVertexColour, colourFar);
                arena.setDword(vertices + 2 * kVertexBytes + kVertexColour, colourFar);
            }
            ++texture;
            alpha += 2;
            vertices += 4 * kVertexBytes;
        }
    }
    if (last != 0)
        arena.setDword(last, 0);
    vertices::bucketsDepthedInto(arena.app(), first, arena.dword(kSkidDepth));
    const u32 now = arena.dword(kFrameTime);
    arena.setDword(kSkidDrawnAt, now);
    return now;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The depth buckets: without the z-buffer polygons go back to front
 * ------------------------------------------------------------------------- */

constexpr u32 kDepthHeads = 0x7d5f5c;        // first and last of a list, by depth, 2000 of them
constexpr u32 kDepthLast = 0x7d5f60;
constexpr u32 kDepthBytes = 0x3e80;
constexpr u32 kDepthDeepest = 0x7d9dd4;
constexpr s32 kDepthMost = 0x7cf;
constexpr u32 kDepthBias = 0x7dcfdc;         // a float
constexpr u32 kSortHeads = 0x7d9ddc;         // 0x4c7380's, 800 of them
constexpr u32 kSortLast = 0x7d9de0;
constexpr u32 kSortBytes = 0x1900;
constexpr u32 kFarHeads = 0x7db6dc;          // 800 of them, on the card
constexpr u32 kFarBytes = 0x1900;
constexpr u32 kFarDeepest = 0x7dcfd4;
constexpr u32 kNearBuckets = 0x7d575c;
constexpr u32 kNearBytes = 0x800;
constexpr u32 kPendingList = 0x7d5f54;       // first and last

}  // namespace

/* 0x4c7180: each polygon's depth, the average of its corners'; the least of
 * them at `least`, and at `scale` 799 over their range, so that 0x4c7260 finds
 * each its place among 800. */
void frontend::rendereffects::host::polygonDepths(App* app, u32 list, float* least, u32* scale)
{
    Arena arena(app);
    constexpr u32 kQuarter = 0x540224, kThird = 0x540228;
    constexpr float kBucketsLast = 799.0f;  // [0x54022c]
    constexpr u32 kFarthest = 0x497423f0, kNearest = 0xc97423f0;                      // 1e6 and -1e6
    *least = floatOfBits(kFarthest);
    float most = floatOfBits(kNearest);   // the game's [ebp-8]
    u32 polygon = list;
    for (; polygon != 0; polygon = arena.dword(polygon + kPolygonNext))
    {
        const std::uint16_t kind = arena.word(polygon + kPolygonKind);
        double depth;
        const u32 corners = polygon + kPolygonCorners;
        if (kind == 0 || kind == 2)
        {
            depth = fp::add(floatOf(arena, arena.dword(corners) + kVertexDepth), floatOf(arena, arena.dword(corners + 4) + kVertexDepth));
            depth = fp::add(depth, floatOf(arena, arena.dword(corners + 8) + kVertexDepth));
            depth = fp::add(depth, floatOf(arena, arena.dword(corners + 0xc) + kVertexDepth));
            depth = fp::mul(depth, floatOf(arena, kQuarter));
        }
        else if (kind == 1 || kind == 3)
        {
            depth = fp::add(floatOf(arena, arena.dword(corners) + kVertexDepth), floatOf(arena, arena.dword(corners + 4) + kVertexDepth));
            depth = fp::add(depth, floatOf(arena, arena.dword(corners + 8) + kVertexDepth));
            depth = fp::mul(depth, floatOf(arena, kThird));
        }
        else
            continue;
        const float average = float(depth);
        if (jumpsBelow(average, *least))
            *least = average;
        if (!jumpsBelowOrEqual(average, most))
            most = average;
        arena.setFloat(polygon + kPolygonDepth, average);
    }
    const float range = float(fp::sub(most, *least));
    u32 rangeBits;
    std::memcpy(&rangeBits, &range, sizeof rangeBits);
    if ((rangeBits & 0x7fffffff) == 0)
        *scale = polygon;
    else
    {
        const float scaled = float(fp::div(double(kBucketsLast), range));
        std::memcpy(scale, &scaled, sizeof scaled);
    }
}

/* 0x4c7260: each polygon into its bucket by depth, each bucket kept in order. */
nfs::u32 frontend::rendereffects::polygonsIntoBuckets(App* app, u32 list, u32 least, u32 scale)
{
    Arena arena(app);
    u32 left = list;
    for (u32 polygon = list; polygon != 0;)
    {
        const u32 next = arena.dword(polygon + kPolygonNext);
        const std::uint16_t kind = arena.word(polygon + kPolygonKind);
        left = next;
        if (kind <= 3)
        {
            const float depth = arena.floatAt(polygon + kPolygonDepth);
            const u32 bucket = u32(fp::toInteger<s32>(fp::mul(fp::sub(depth, floatOfBits(least)), floatOfBits(scale))));
            u32 head = arena.dword(kSortHeads + bucket * 8);
            u32 tail = arena.dword(kSortLast + bucket * 8);
            u32 before = 0;
            u32 at = head;
            while (at != 0 && !jumpsBelow(depth, arena.floatAt(at + kPolygonDepth)))
            {
                before = at;
                at = arena.dword(at + kPolygonNext);
            }
            if (at == head)
            {
                arena.setDword(polygon + kPolygonNext, head);
                head = polygon;
                if (tail == 0)
                    tail = polygon;
            }
            else if (at == 0)
            {
                arena.setDword(polygon + kPolygonNext, at);
                arena.setDword(tail, polygon);
                tail = polygon;
            }
            else
            {
                arena.setDword(before, polygon);
                arena.setDword(polygon + kPolygonNext, at);
            }
            arena.setDword(kSortHeads + bucket * 8, head);
            arena.setDword(kSortLast + bucket * 8, tail);
            left = bucket;
        }
        polygon = next;
    }
    return left;
}

/* 0x4c7380: a list sorted by depth, by the buckets: its first and last to `result`. */
void frontend::rendereffects::host::polygonsSorted(App* app, u32* result, u32 list)
{
    Arena arena(app);
    float least = 0.0f;                    // the least depth, and the scale of the buckets
    u32 scale = 0, leastBits;
    ea::clearBytes(arena.app(), kSortHeads, kSortBytes);
    polygonDepths(app, list, &least, &scale);
    std::memcpy(&leastBits, &least, sizeof leastBits);
    polygonsIntoBuckets(app, list, leastBits, scale);
    vertices::gatherSortedList(app, result);  // the list's head and tail
}

/* 0x4c7400: a list onto the bucket of a depth: `first`, `last`, `depth`.  `view` when the driver
 * draws on the card, else 0 (the code leaves the place of the joined list in its frame, which
 * nothing reads). */
nfs::u32 frontend::rendereffects::depthBucketAppend(App* app, u32 view, u32 first, u32 last, u32 depth)
{
    Arena arena(app);
    const float depthValue = floatOfBits(depth);
    constexpr u32 kBucketsPerUnit = 0x540230;  // a float
    if (arena.dword(kDrawnOnCard) != 0)
        return view;
    const double place = fp::mul(fp::add(depthValue, floatOf(arena, kDepthBias)), floatOf(arena, kBucketsPerUnit));
    const u32 bucket = clampedBucket(fp::toInteger<s32>(place), kDepthMost) * 8;
    u32 joined[2];
    rendercars::host::joinLists(app, joined, arena.dword(kDepthHeads + bucket), arena.dword(kDepthLast + bucket), first, last);
    arena.setDword(kDepthHeads + bucket, joined[0]);
    arena.setDword(kDepthHeads + bucket + 4, joined[1]);
    return 0;
}

/* 0x4c7480: each polygon of a list onto its own bucket, by its corners' depth
 * less `base`. */
nfs::u32 frontend::rendereffects::depthBucketsAdd(App* app, u32 list, u32 base)
{
    Arena arena(app);
    constexpr u32 kQuarter = 0x540234, kThird = 0x540244;    // doubles
    constexpr u32 kBucketsPerUnit = 0x54023c;                // a float
    u32 left = list;
    if (arena.dword(kDrawnOnCard) != 0)
        return left;
    for (u32 polygon = list; polygon != 0;)
    {
        const u32 next = arena.dword(polygon + kPolygonNext);
        const std::uint16_t kind = arena.word(polygon + kPolygonKind);
        arena.setDword(polygon + kPolygonNext, 0);
        u32 bucket = 0;
        const u32 corners = polygon + kPolygonCorners;
        if (kind == 0 || kind == 1)
        {
            double depth = fp::add(floatOf(arena, arena.dword(corners) + kVertexDepth), floatOf(arena, arena.dword(corners + 4) + kVertexDepth));
            depth = fp::add(depth, floatOf(arena, arena.dword(corners + 8) + kVertexDepth));
            if (kind == 0)
            {
                depth = fp::add(depth, floatOf(arena, arena.dword(corners + 0xc) + kVertexDepth));
                depth = fp::mul(depth, doubleOf(arena, kQuarter));
            }
            else
                depth = fp::mul(depth, doubleOf(arena, kThird));
            depth = fp::sub(depth, double(floatOfBits(base)));
            depth = fp::add(depth, floatOf(arena, kDepthBias));
            depth = fp::mul(depth, floatOf(arena, kBucketsPerUnit));
            bucket = clampedBucket(fp::toInteger<s32>(depth), kDepthMost);
        }
        bucket *= 8;
        if (arena.dword(kDepthHeads + bucket) != 0)
            arena.setDword(arena.dword(kDepthLast + bucket), polygon);
        else
            arena.setDword(kDepthHeads + bucket, polygon);
        arena.setDword(kDepthLast + bucket, polygon);
        left = bucket;
        polygon = next;
    }
    return left;
}

/* 0x4c7580: the depth buckets, deepest first, as one list, to `result`. */
void frontend::rendereffects::depthBucketsGather(App* app, u32* result)
{
    Arena arena(app);
    u32 emptied[2];
    rendercars::host::emptyList(emptied);
    u32 first = emptied[0], last = emptied[1];
    if (arena.dword(kDrawnOnCard) == 0)
    {
        u32 bucket = kDepthDeepest;
        for (u32 i = 0; i < 2000; ++i, bucket -= 8)
        {
            if (first == 0)
            {
                first = arena.dword(bucket);
                last = arena.dword(bucket + 4);
                continue;
            }
            const u32 head = arena.dword(bucket);
            if (head != 0)
            {
                arena.setDword(last, head);
                last = arena.dword(bucket + 4);
            }
        }
    }
    result[0] = first;
    result[1] = last;
}

/* 0x4c76e0: the same of the far buckets, on the card. */
void frontend::rendereffects::farBucketsGather(App* app, u32* result)
{
    Arena arena(app);
    u32 emptied[2];
    rendercars::host::emptyList(emptied);
    u32 first = emptied[0], last = emptied[1];
    if (arena.dword(kDrawnOnCard) != 0)
    {
        u32 bucket = kFarDeepest;
        for (u32 i = 0; i < 800; ++i, bucket -= 8)
        {
            const u32 head = arena.dword(bucket);
            if (head == 0)
                continue;
            if (first != 0)
                arena.setDword(last, head);
            else
                first = head;
            last = arena.dword(bucket + 4);
        }
    }
    result[0] = first;
    result[1] = last;
}

/* 0x4c7940: a list for the frame: on the card with the list pending, else by
 * depth (0x4c7480).  On the card 0 (the code leaves the place of the joined list in its
 * frame, which nothing reads). */
nfs::u32 frontend::rendereffects::drawListAdd(App* app, u32 first, u32 last, u32 base)
{
    Arena arena(app);
    if (first == 0)
        return 0;
    if (arena.dword(kDrawnOnCard) == 0)
        return depthBucketsAdd(app, first, base);
    u32 joined[2];
    rendercars::host::joinLists(app, joined, arena.dword(kPendingList), arena.dword(kPendingList + 4), first, last);
    arena.setDword(kPendingList, joined[0]);
    arena.setDword(kPendingList + 4, joined[1]);
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The blinking quads: 0x4c9f70
 * ------------------------------------------------------------------------- */

}  // namespace

/* 0x4c9f70: the eight lights of the table at 0x7dd850, those lit and in view,
 * each a quad with the texture 0x7ddad0. */
void frontend::rendereffects::blinkingQuads(App* app, u32 view)
{
    Arena arena(app);
    // The four corners the vertices' library makes at an address in the arena.
    const arena::Locals cornersRecord(app, 4 * 0x20);
    constexpr u32 kLights = 0x7dd850, kLightBytes = 0x50, kLightCount = 8;
    constexpr u32 kLightCorners = 4, kLightAcross = 0x48, kLightOnUntil = 0x4c;
    constexpr double kTooFar = 150.0;  // [0x540378]
    constexpr u32 kLightTexture = 0x7ddad0, kViewCamera = 0x38, kViewMatrix = 0x44, kDepth = 0x7dcfe0;
    constexpr u32 kColour = 0xffffffff;
    constexpr u32 kFirstV = 0x3ca3d70a, kOneV = 0x3f800000, kLastV = 0x3f7ae148;   // 0.02, 1, 0.98
    const u32 corners = cornersRecord.address();
    u32 list[2];

    rendercars::host::emptyList(list);
    rendercars::openListStart(app);
    for (u32 i = 0; i < kLightCount; ++i)
    {
        const u32 light = kLights + i * kLightBytes;
        if (arena.dword(light) == 0)
            continue;
        const u32 now = arena.dword(kFrameTime), until = arena.dword(light + kLightOnUntil);
        if (s32(now) < s32(until) && ((until - now) & 0x10) != 0)
            continue;
        vertices::objectVerticesOf(app, 4, light + kLightCorners, view + kViewMatrix, view + kViewCamera,
                                                         corners);
        if (!jumpsBelowOrEqual(floatOf(arena, corners + kVertexDepth), kTooFar))
            continue;
        const u32 out = u32(arena.byte(corners + kVertexCode)) & arena.byte(corners + kVertexBytes + kVertexCode)
                          & arena.byte(corners + 2 * kVertexBytes + kVertexCode) & arena.byte(corners + 3 * kVertexBytes + kVertexCode);
        if (out != 0)
            continue;
        u32 quad;
        if (rendercars::host::openListTake(app, &quad, 0xa0u) == 0)
            continue;
        const u32 across = arena.dword(light + kLightAcross);
        const u32 places[4][2] = { { 0, kFirstV }, { across, kFirstV }, { across, kOneV }, { 0, kLastV } };
        for (u32 corner = 0; corner < 4; ++corner)
        {
            const u32 from = corners + corner * kVertexBytes, to = quad + kPolygonBytes + corner * kVertexBytes;
            copyDwords(arena, to, from, 8);
            arena.setDword(to + kVertexColour, kColour);
            arena.setDword(to + 0x18, places[corner][0]);
            arena.setDword(to + 0x1c, places[corner][1]);
        }
        arena.setWord(quad + kPolygonKind, 0);
        arena.setWord(quad + kPolygonLayer, 0xa);
        arena.setDword(quad + kPolygonTexture, kLightTexture);
        for (u32 corner = 0; corner < 4; ++corner)
            arena.setDword(quad + kPolygonCorners + 4 * corner, quad + kPolygonBytes + corner * kVertexBytes);
    }
    rendercars::host::openListClose(app, list);
    rendercars::host::drawListAt(app, view, list, arena.dword(kDepth));
}

namespace
{

/* ---------------------------------------------------------------------------
 * The particles
 * ------------------------------------------------------------------------- */

constexpr u32 kParticleStates = 0x7ddfd0;    // by view and particle: its bytes
constexpr u32 kParticleStatesBytes = 0x12c00;
constexpr u32 kFades = 0x7f0bd0;             // a table of 200 a view
constexpr u32 kFadesBytes = 0x6400;
constexpr u32 kFadesPerView = 0x3200;
constexpr u32 kFadeBytes = 0x40;
constexpr u32 kFadeCount = 0x7f6fd0;         // by view: how many are alive
constexpr u32 kParticleCameras = 0x7f6fd8;   // by view: the camera they were drawn from

}  // namespace

/* 0x4cb220: a view's fading particles a step on: alpha in proportion to the
 * time left, those gone cleared, the living counted. */
nfs::u32 frontend::rendereffects::fadeParticles(App* app, u32 view)
{
    Arena arena(app);
    constexpr u32 kFadeLeft = 0, kFadeKind = 4, kFadeAlpha = 0x2b;
    constexpr u32 kKindLife = 0x560bcc, kKindAlpha = 0x560bdf;
    constexpr u32 kPerFadeTable = 200;
    arena.setDword(kFadeCount + view * 4, 0);
    u32 left = 0;
    for (u32 i = 0; i < kPerFadeTable; ++i)
    {
        const u32 fade = kFades + view * kFadesPerView + i * kFadeBytes;
        left = i << 6;
        const u32 time = arena.dword(fade + kFadeLeft);
        if (time == 0)
            continue;
        const u32 kind = arena.dword(fade + kFadeKind) << 7;
        const s32 life = s32(arena.dword(kKindLife + kind));
        const u32 whole = arena.byte(kKindAlpha + kind);
        arena.setDword(kFadeCount + view * 4, arena.dword(kFadeCount + view * 4) + 1);
        const s32 alpha = s32(whole * time) / life;
        arena.setByte(fade + kFadeAlpha, uint8_t(alpha));
        const uint8_t alphaNow = arena.byte(fade + kFadeAlpha);
        arena.setDword(fade + kFadeLeft, alphaNow != 0 ? arena.dword(fade + kFadeLeft) - 1 : 0);
        left = withHigh(u32(alpha), alphaNow);
    }
    return left;
}

namespace
{

/* sprintf's text of the format at `format` with `words`, made on the host. */
std::string formatted(nfs::App* app, u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(app, format, words);
    return text;
}

/* 0x4d4080 of the shape the host string `name` names in the file at `file`.  With no file the
 * code takes the name's own address for the shape: the name in the arena while it runs, then. */
u32 namedShapeTexture(nfs::App* app, u32 file, const std::string& name, u32 format,
                      u32 record, u32 second)
{
    if (file != 0)
        return frontend::rendereffects::host::loadShapeTexture(app, file, name.c_str(), format,
                                                                               record, second);
    const arena::LocalText named(app, name.c_str());
    return frontend::rendereffects::loadShapeTexture(app, file, named.address(), format, record,
                                                                     second);
}

/* 0x4cb590: each kind of particle's textures out of sfx.fsh, the night's when
 * it is night, and their lit forms; each name made on the host as sprintf makes it. */
const ArenaString kParticleNames[] = {
    { 0x540428, "SN%02d" },
    { 0x540430, "SP%02d" },
    { 0x540438, "SL%02d" },
};

}  // namespace

nfs::u32 frontend::rendereffects::loadParticleTextures(App* app, u32 file)
{
    Arena arena(app);
    constexpr u32 kKindCount = 0xe;
    constexpr u32 kKindHasTexture = 0x560b64, kKindHasLit = 0x560bc8;
    constexpr u32 kTextures = 0x7ddd68, kLitTextures = 0x7ddb00, kTextureBytes = 0x2c;
    constexpr u32 kFormat = 0x20;
    u32 left = 0;
    for (u32 kind = 0; kind < kKindCount; ++kind)
    {
        raceloading::stopCheck(app);
        if (arena.dword(kKindHasTexture + (kind << 7)) != 0)
        {
            const u32 format = gameSettings(arena).night != 0 ? kParticleNames[0].address : kParticleNames[1].address;
            const std::string name = formatted(app, format, arena::Words{kind});
            namedShapeTexture(app, file, name, kFormat, kTextures + kind * kTextureBytes, 0u);
        }
        left = kind << 7;
        if (arena.dword(kKindHasLit + left) != 0)
        {
            const std::string name = formatted(app, kParticleNames[2].address, arena::Words{kind});
            left = namedShapeTexture(app, file, name, kFormat, kLitTextures + kind * kTextureBytes, 0u);
        }
    }
    return left;
}

/* 0x4cc540: a view's camera changed, or its particles told to forget: each
 * particle's two state bytes for this view cleared.  What counts as the camera
 * is its kind, with [0x79c4a0] a camera of kinds 2 to 4 only its top byte. */
nfs::u32 frontend::rendereffects::particlesCameraChanged(App* app, u32 view)
{
    Arena arena(app);
    constexpr u32 kCameraLocked = 0x79c4a0, kForget = 0x552ff4;
    constexpr u32 kStateBytes = 0x7de048, kParticleCount = 0x258;
    const u32 mode = carstate::modeOfCamera(app, view);
    u32 camera = mode;
    if (s32(mode) <= 4 && s32(mode) >= 2 && arena.dword(kCameraLocked + view * 4) != 0)
        camera &= 0xff000000u;
    u32 left = view * 4;
    if (camera != arena.dword(kParticleCameras + left) || arena.dword(kForget + left) != 0)
    {
        for (u32 i = 0; i < kParticleCount; ++i)
        {
            arena.setByte(kStateBytes + (i << 7) + view * 2, 0);
            arena.setByte(kStateBytes + 1 + (i << 7) + view * 2, 0);
        }
        left = kParticleCount;
    }
    arena.setDword(kParticleCameras + view * 4, camera);
    return left;
}

/* 0x4cc5c0: the race frame's pass of the particles. */
nfs::u32 frontend::rendereffects::particlesPass(App* app, u32 view)
{
    Arena arena(app);
    constexpr u32 kViewIndex = 4, kViewMatrix = 0x44, kDepth = 0x7dd000;
    if (gameSettings(arena).effectsLevel == 2)
        return view;
    u32 list[2] = {};  // the particles' list: its head and tail
    particlesCameraChanged(app, arena.dword(view + kViewIndex));
    vertices::particlesOf(app, view, view + kViewMatrix, list);
    return vertices::bucketsSortedInto(arena.app(), list[0], arena.dword(kDepth));
}

namespace
{

/* What the race frame's passes leave: the list, to `result`. */
void handBackList(const u32 (&list)[2], u32* result)
{
    result[0] = list[0];
    result[1] = list[1];
}

}  // namespace

/* 0x4cc600: the frame's pass of the drops, on the first pass only, unless the
 * view has none. */
void frontend::rendereffects::dropsPass(App* app, u32 view, u32* result)
{
    Arena arena(app);
    u32 list[2] = {};  // the drops' list: its head and tail
    if (s32(gameSettings(arena).effectsLevel) >= 1)
    {
        rendercars::host::emptyList(list);
    }
    else
    {
        rendercars::openListStart(app);
        if (arena.dword(view) == 0)
            vertices::dropsOf(app, view);
        rendercars::host::openListClose(app, list);
    }
    handBackList(list, result);
}

/* 0x4dedf0: the frame's pass of the sparks, by the weather's kind of them. */
void frontend::rendereffects::sparksPass(App* app, u32 view, u32* result)
{
    Arena arena(app);
    constexpr u32 kSparkKind = 0x8ca22c;
    u32 list[2] = {};  // the sparks' list: its head and tail
    rendercars::openListStart(app);
    if (arena.dword(view) == 0 && arena.dword(kSparkKind) != 0 && gameSettings(arena).effectsLevel != 2)
    {
        frontend::simcameras::viewProjection(app, view);
        const u32 kind = arena.dword(kSparkKind);
        if (kind == 1 || kind == 2)
        {
            render::sparksDrawn(app, view);
        }
        frontend::simviews::setView(app, view);
    }
    rendercars::host::openListClose(app, list);
    handBackList(list, result);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The smoke: 0x4dd930
 * ------------------------------------------------------------------------- */

}  // namespace

/* 0x4dd930: a puff at the point on the stack, seen from the view: in a free
 * place of the view's table, on the screen by 1/z, its life and size partly
 * chance.  1 when one was made. */
nfs::u32 frontend::rendereffects::smokeEmit(App* app, u32 view, u32 pointX, u32 pointY, u32 pointZ)
{
    Arena arena(app);
    constexpr u32 kHudOff = 0x7d36a0;
    constexpr u32 kPuffsPerView = 0x190, kPuffBytes = 0x14;
    constexpr u32 kPuffX = 0x8c08c0, kPuffY = 0x8c08c4, kPuffLife = 0x8c08c8, kPuffSize = 0x8c08cc, kPuffTurn = 0x8c08d0;
    constexpr u32 kPuffCount = 0x8ca278, kPuffLifeMost = 0x8ca27c, kPuffSizeMost = 0x8ca280;
    constexpr u32 kHalf = 0x5497d4;     // a double
    constexpr u32 kViewIndex = 4, kViewCamera = 0x38, kViewMatrix = 0x44;
    if (arena.dword(kHudOff) != 0)
        return 0;
    const u32 viewIndex = arena.dword(view + kViewIndex);
    const u32 table = viewIndex * kPuffsPerView;
    s32 place = 0;
    for (;; ++place)
    {
        if (place >= s32(arena.dword(kPuffCount)))
            return 0;
        if (arena.dword(table + u32(place) * kPuffBytes + kPuffLife) == 0)
            break;
    }
    const u32 puff = table + u32(place) * kPuffBytes;

    // The point by the view's matrix, its row at a time, then the camera's place.
    const u32 matrix = view + kViewMatrix;
    const double px = floatOfBits(pointX), py = floatOfBits(pointY), pz = floatOfBits(pointZ);
    const double xx = fp::mul(px, floatOf(arena, matrix)), xy = fp::mul(px, floatOf(arena, matrix + 4)), xz = fp::mul(px, floatOf(arena, matrix + 8));
    const double yx = fp::mul(py, floatOf(arena, matrix + 0xc)), yy = fp::mul(py, floatOf(arena, matrix + 0x10)), yz = fp::mul(py, floatOf(arena, matrix + 0x14));
    const double sumX = fp::add(xx, yx), sumY = fp::add(xy, yy), sumZ = fp::add(xz, yz);
    const double zx = fp::mul(pz, floatOf(arena, matrix + 0x18)), zy = fp::mul(pz, floatOf(arena, matrix + 0x1c)), zz = fp::mul(pz, floatOf(arena, matrix + 0x20));
    const float rotatedX = float(fp::add(sumX, zx)), rotatedY = float(fp::add(sumY, zy)), rotatedZ = float(fp::add(sumZ, zz));
    const float x = float(fp::add(rotatedX, floatOf(arena, view + kViewCamera)));
    const float y = float(fp::add(rotatedY, floatOf(arena, view + kViewCamera + 4)));
    const float z = float(fp::add(rotatedZ, floatOf(arena, view + kViewCamera + 8)));

    const double inverse = z != 0.0f ? fp::div(1.0, z) : 65535.0;
    const float scale = float(inverse);
    const s32 quarter = s32(arena.dword(kPuffLifeMost)) >> 2;
    const u32 spread = quarter > 1 ? u32(quarter) : 1;
    const u32 lessLife = port::nextRandom(app) % spread;
    arena.setFloat(puff + kPuffX, float(fp::mul(x, scale)));
    arena.setFloat(puff + kPuffY, float(fp::mul(scale, y)));
    arena.setDword(puff + kPuffLife, arena.dword(kPuffLifeMost) - lessLife);

    const double chance = double(ea::randomFractionOf(app));
    const double size = fp::mul(chance, floatOf(arena, kPuffSizeMost));
    const double least = fp::mul(floatOf(arena, kPuffSizeMost), doubleOf(arena, kHalf));
    const float sizeFloat = float(size);
    double chosen;
    if (jumpsBelow(size, least))
        chosen = least;
    else if (!jumpsBelowOrEqual(sizeFloat, arena.floatAt(kPuffSizeMost)))
        chosen = floatOf(arena, kPuffSizeMost);
    else
        chosen = sizeFloat;
    arena.setFloat(puff + kPuffSize, float(chosen));

    arena.setFloat(puff + kPuffTurn, float(ea::randomFractionOf(app)));
    return 1;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The textures
 * ------------------------------------------------------------------------- */

// A shape: its width and height, words, and its pixels.
constexpr u32 kShapeWidth = 4, kShapeHeight = 6, kShapePixels = 0x10;
constexpr uint8_t kShapeType16 = 0x6d;

// A texture's record.
constexpr u32 kTextureWidth = 0, kTextureHeight = 2, kTextureHandle = 4, kTextureFlags = 0x28, kTextureRoundRobin = 0x29;
constexpr uint8_t kTextureAdditive = 2, kTextureOwnPalette = 4;
constexpr u32 kRoundRobinNext = 0x563a8c;    // the next texture's place, a byte

}  // namespace

/* 0x4d3380: an 8-bit shape widened to 16 bits in place of the buffer `to`, by
 * its palette; 0xff transparent; the shape's kind made 0x6d. */
nfs::u32 frontend::rendereffects::expandPalettedShape(App* app, u32 shape, u32 to, u32 palette)
{
    Arena arena(app);
    constexpr uint8_t kTransparent = 0xff;
    const s32 width = std::int16_t(arena.word(shape + kShapeWidth));
    const s32 height = std::int16_t(arena.word(shape + kShapeHeight));
    const s32 pixels = s32(u32(width) * u32(height));
    u32 from = shape + kShapePixels;
    u32 out = to;
    for (s32 i = 0; i < pixels; ++i, ++from, out += 2)
    {
        const uint8_t index = arena.byte(from);
        if (index == kTransparent)
        {
            arena.setWord(out, 0);
            continue;
        }
        const u32 colour = arena.dword(palette + u32(index) * 4);
        const u32 red = ((colour & 0xf00000) >> 12) | 0x8000;
        const u32 green = (colour & 0xf000) >> 8;
        const u32 blue = (colour & 0xf0) >> 4;
        arena.setWord(out, std::uint16_t(red | green | blue));
    }
    arena.setByte(shape, 0);
    arena.setByte(shape, kShapeType16);
    return shape;
}

namespace
{

/* 0x4d4080: a shape, by its name in a file or at edx with no file, made the
 * texture `record`, additive if its comment says so, with a place of the round
 * robin unless it brought its own palette. */
const ArenaString kAdditive = { 0x54943c, "<additive>" };

/* 0x4d4080's, the shape what `find` gives, called with its frame made. */
template <typename Find>
u32 shapeTextureLoaded(nfs::App* app, Find find, u32 format, u32 record, u32 second)
{
    Arena arena(app);
    u32 ownPalette = 0;  // the word the picture's conversion sets when the shape brings its own palette
    const u32 shape = find();
    arena.setWord(record + kTextureWidth, arena.word(shape + kShapeWidth));
    arena.setWord(record + kTextureHeight, arena.word(shape + kShapeHeight));
    arena.setByte(record + kTextureFlags, 0);
    arena.setDword(record + kTextureHandle, render::squareTextureMade(app, shape, &ownPalette, record, format, second));

    u32 left = frontend::ealibrary::shapeFindHotspot(app, shape);
    if (left != 0)
    {
        left = crt::strstr(arena.app(), left, kAdditive.address);
        if (left != 0)
        {
            const uint8_t flags = uint8_t(arena.byte(record + kTextureFlags) | kTextureAdditive);
            left = withHigh(left, flags);
            arena.setByte(record + kTextureFlags, flags);
            ownPalette = 1;
        }
    }
    if (ownPalette != 0)
    {
        const uint8_t flags = uint8_t(arena.byte(record + kTextureFlags) | kTextureOwnPalette);
        arena.setByte(record + kTextureRoundRobin, 0xff);
        arena.setByte(record + kTextureFlags, flags);
        return left;
    }
    const uint8_t place = arena.byte(kRoundRobinNext);
    arena.setByte(record + kTextureRoundRobin, place);
    const uint8_t next = uint8_t(place + 1);
    arena.setByte(kRoundRobinNext, next);
    return withLow(left, next);
}

}  // namespace

nfs::u32 frontend::rendereffects::loadShapeTexture(App* app, u32 file, u32 named, u32 format, u32 record, u32 second)
{
    return shapeTextureLoaded(app, [&] {
        return file != 0 ? frontend::ealibrary::shapeFileFind(app, file, named) : named;
    }, format, record, second);
}

/* The same of the shape named by a host string's four bytes in the file at `file`. */
nfs::u32 frontend::rendereffects::host::loadShapeTexture(App* app, u32 file, const char* name, u32 format,
                                                   u32 record, u32 second)
{
    return shapeTextureLoaded(app, [&] {
        return frontend::ealibrary::host::shapeFileFind(app, file, name);
    }, format, record, second);
}

/* 0x4d4440: a bar of the cabin's strip, the record `bar` of 36 at 0x792090: a
 * rectangle of the shape's 16-bit pixels into `buffer`, on its side if it says so.
 * port: 32-bit pixels too, of a shape whose type says 8888. */
nfs::u32 frontend::rendereffects::copyCabinBar(App* app, u32 bar, u32 shape, u32 buffer)
{
    Arena arena(app);
    constexpr u32 kBars = 0x792094;    // the record's fields from here
    constexpr u32 kStride = 0, kToX = 4, kToY = 8, kFromX = 0xc, kFromY = 0x10, kWidth = 0x14, kHeight = 0x18, kOnItsSide = 0x1c;
    const u32 index = bar * 9;
    const u32 fields = kBars + index * 4;
    const u32 bytes = arena.byte(shape) == 0x7d ? 4 : 2;  // a pixel's
    const auto copyPixel = [&](u32 out, u32 pixel) {
        if (bytes == 4)
            arena.setDword(out, arena.dword(pixel));
        else
            arena.setWord(out, arena.word(pixel));
    };
    u32 to = buffer + (arena.dword(fields + kToY) * arena.dword(fields + kStride) + arena.dword(fields + kToX)) * bytes;
    const s32 shapeWidth = std::int16_t(arena.word(shape + kShapeWidth));
    u32 from = shape + kShapePixels
               + (arena.dword(fields + kFromY) * u32(shapeWidth) + arena.dword(fields + kFromX)) * bytes;
    s32 row = 0;
    if (arena.dword(fields + kOnItsSide) != 0)
    {
        for (; row < s32(arena.dword(fields + kHeight)); ++row)
        {
            for (s32 column = 0; column < s32(arena.dword(fields + kWidth)); ++column)
            {
                const s32 across = std::int16_t(arena.word(shape + kShapeWidth));
                const u32 pixel = from + (u32(across) * u32(column) + u32(row)) * bytes;
                copyPixel(to + u32(column) * bytes, pixel);
            }
            to += arena.dword(fields + kStride) * bytes;
        }
    }
    else
    {
        for (; row < s32(arena.dword(fields + kHeight)); ++row)
        {
            for (s32 column = 0; column < s32(arena.dword(fields + kWidth)); ++column)
                copyPixel(to + u32(column) * bytes, from + u32(column) * bytes);
            to += arena.dword(fields + kStride) * bytes;
            from += u32(s32(std::int16_t(arena.word(shape + kShapeWidth)))) * bytes;
        }
    }
    return index;
}

namespace
{

/* 0x4d5370: sfx.fsh's textures, each to its record: the lines, the shadow,
 * the skid marks, the font, the glows, the sparks, the particles' and the
 * pointer's and dials'; the loading bar on through 36 to 39. */
const ArenaString kSfxStrings[] = {
    { 0x549458, "%ssfx.fsh" },
    { 0x549464, "lin%d" },
    { 0x54946c, "shad" },
    { 0x549474, "skd0" },
    { 0x54947c, "skd1" },
    { 0x549484, "skd2" },
    { 0x54948c, "skd3" },
    { 0x549494, "fntc" },
    { 0x54949c, "glw0" },
    { 0x5494a4, "glw1" },
    { 0x5494ac, "glw2" },
    { 0x5494b4, "glw3" },
    { 0x5494bc, "glw4" },
    { 0x5494c4, "spk8" },
    { 0x5494cc, "spkb" },
    { 0x5494d4, "mous" },
    { 0x5494dc, "c080" },
    { 0x5494e4, "c090" },
    { 0x5494ec, "c100" },
    { 0x5494f4, "c110" },
};

}  // namespace

nfs::u32 frontend::rendereffects::loadEffectTextures(App* app)
{
    Arena arena(app);
    constexpr u32 kSfxFolder = 0x7a2934;
    constexpr u32 kLines = 0x8b4420, kLineCount = 10, kLineList = 0x8b41a0, kTextureBytes = 0x2c;
    constexpr u32 kShadow = 0x8b45d8, kShadowPointer = 0x8b4898;
    constexpr u32 kSkidRecords[] = { 0x8b4604, 0x8b4630, 0x8b465c, 0x8b4688 };
    constexpr u32 kFont = 0x67901c;
    constexpr u32 kGlows[] = { 0x8b47bc, 0x8b47e8, 0x8b4814, 0x8b4840, 0x8b486c };
    constexpr u32 kSparkTexture = 0x7ddad0;
    constexpr u32 kMouse = 0x8b41d8;
    constexpr u32 kDials[] = { 0x8b4338, 0x8b4364, 0x8b4390, 0x8b43bc };
    constexpr u32 kGlowSecond = 7, kFormat16 = 0x20, kFormatWide = 0x40, kFormat256 = 0x80;
    constexpr u32 kBlendState = 0xd;
    constexpr u32 kProgress36 = 0x42100000, kProgress37 = 0x42140000, kProgress38 = 0x42180000, kProgress39 = 0x421c0000;
    constexpr uint8_t kCardWithAlpha = 2, kKeepFlag = 8;
    const auto texture = [&](u32 file, u32 shape, u32 format, u32 record, u32 second) {
        return frontend::rendereffects::loadShapeTexture(app, file, shape, format, record, second);
    };
    // The bar's per cent, a float's bits, the bar handed its address.
    const auto progress = [&](u32 perCent) {
        graphics::loadingProgress(app, &perCent);
    };

    // The names made on the host as sprintf makes them.
    const std::string sfx = formatted(app, 0x549458, arena::Words{kSfxFolder});
    // Its flags in edx, as the call before leaves it.
    const u32 loaded = ea::host::loadWhole(app, sfx.c_str(), 0);
    const u32 file = loaded;
    progress(kProgress36);
    for (u32 line = 0; line < kLineCount; ++line)
    {
        raceloading::stopCheck(app);
        const std::string name = formatted(app, 0x549464, arena::Words{line});
        const u32 record = kLines + line * kTextureBytes;
        namedShapeTexture(app, file, name, kFormat16, record, 0);
        arena.setByte(record + kTextureFlags, uint8_t(arena.byte(record + kTextureFlags) | kTextureOwnPalette));
        arena.setDword(kLineList + line * 4, record);
    }
    texture(file, 0x54946c, kFormat16, kShadow, 0);
    arena.setDword(kShadowPointer, kShadow);
    for (u32 skid = 0; skid < 4; ++skid)
    {
        texture(file, 0x549474 + skid * 8, kFormat16, kSkidRecords[skid], 0);
        arena.setDword(kSkidTextures + skid * 4, kSkidRecords[skid]);
    }
    progress(kProgress37);
    raceloading::stopCheck(app);
    texture(file, 0x549494, kFormat16, kFont, 0);
    raceloading::stopCheck(app);
    texture(file, 0x54949c, kFormatWide, kGlows[0], kGlowSecond);
    texture(file, 0x5494a4, kFormat16, kGlows[1], kGlowSecond);
    graphics::sendState(app, kBlendState, 0u);
    texture(file, 0x5494ac, kFormat256, kGlows[2], kGlowSecond);
    graphics::sendState(app, kBlendState, 1u);
    texture(file, 0x5494b4, kFormat16, kGlows[3], kGlowSecond);
    texture(file, 0x5494bc, kFormatWide, kGlows[4], kGlowSecond);
    if ((arena.byte(kDisplayFlags) & kCardWithAlpha) != 0)
    {
        const u32 shape = frontend::ealibrary::shapeFileFind(app, file, 0x5494c4u);
        render::paletteTextured(app, shape, kSparkTexture);
    }
    else
        texture(file, 0x5494cc, kFormat16, kSparkTexture, 0);
    progress(kProgress38);
    loadParticleTextures(app, file);
    progress(kProgress39);
    texture(file, 0x5494d4, kFormat16, kMouse, 0);
    u32 left = 0;
    for (u32 dial = 0; dial < 4; ++dial)
        left = texture(file, 0x5494dc + dial * 8, kFormat16, kDials[dial], 0);
    if (file != 0)
        left = ea::purgeBlock(app, file);
    for (const u32 glow : { kGlows[0], kGlows[4], kGlows[3] })
        arena.setByte(glow + kTextureFlags, uint8_t(arena.byte(glow + kTextureFlags) | kKeepFlag));
    return left;
}

/* 0x4d56f0: sfx.fsh loaded, the round robin from its start. */
nfs::u32 frontend::rendereffects::loadEffects(App* app)
{
    Arena arena(app);
    arena.setByte(kRoundRobinNext, 0);
    raceloading::stopCheck(app);
    loadEffectTextures(app);
    return raceloading::stopCheck(app);
}

/* 0x4c73e0: the depth buckets cleared, when the polygons are sorted here. */
nfs::u32 frontend::rendereffects::clearDepthBuckets(App* app)
{
    Arena arena(app);
    if (arena.dword(kDrawnOnCard) == 0)
    {
        ea::clearBytes(arena.app(), kDepthHeads, kDepthBytes);
    }
    return 0;  // nothing: the thunk leaves eax as it came
}

/* 0x4c75f0: the far buckets cleared, on the card. */
nfs::u32 frontend::rendereffects::clearFarBuckets(App* app)
{
    Arena arena(app);
    if (arena.dword(kDrawnOnCard) != 0)
    {
        ea::clearBytes(arena.app(), kFarHeads, kFarBytes);
    }
    return 0;  // nothing: the thunk leaves eax as it came
}

/* 0x4c7750: on the card, the near buckets cleared, and the depth ones when `depthToo`. */
nfs::u32 frontend::rendereffects::clearBuckets(App* app, u32 depthToo)
{
    Arena arena(app);
    if (arena.dword(kDrawnOnCard) != 0)
    {
        if (depthToo != 0)
        {
            ea::clearBytes(arena.app(), kDepthHeads, kDepthBytes);
        }
        ea::clearBytes(arena.app(), kNearBuckets, kNearBytes);
    }
    return depthToo;
}

/* 0x4cb6f0: the particles' states and fades cleared. */
nfs::u32 frontend::rendereffects::clearParticles(App* app)
{
    Arena arena(app);
    ea::clearBytes(arena.app(), kParticleStates, kParticleStatesBytes);
    const u32 left = ea::clearBytes(arena.app(), kFades, kFadesBytes);
    arena.setDword(kFadeCount, 0);
    arena.setDword(kFadeCount + 4, 0);
    return left;
}

/* 0x4cb730: the particles' states cleared. */
nfs::u32 frontend::rendereffects::clearParticleStates(App* app)
{
    Arena arena(app);
    return ea::clearBytes(arena.app(), kParticleStates, kParticleStatesBytes);
}

/* 0x4d18b0: how many bits a texture's format has. */
nfs::u32 frontend::rendereffects::formatBits(App* app, u32 format)
{
    static_cast<void>(app);
    return format == 2 ? 8 : format == 6 ? 0x20 : 0x10;
}

/* 0x4d4120: the greatest power of two up to 256 no more than the lesser of the two, 1 at least. */
nfs::u32 frontend::rendereffects::fitPowerOfTwo(App* app, u32 a, u32 b)
{
    static_cast<void>(app);
    const s32 least = s32(a) > s32(b) ? s32(b) : s32(a);
    for (s32 power = 0x100; power >= 2; power >>= 1)
        if (least >= power)
            return u32(power);
    return 1;
}

/* 0x4d56b0: an empty function; eax as it came (the thunk's). */
nfs::u32 frontend::rendereffects::nothing(App* app)
{
    static_cast<void>(app);
    return 0;
}

/* 0x4dbcc0: the camera's horizontal angle by View Angle: 75 narrow, else 90 or the port's 105. */
nfs::u32 frontend::rendereffects::defaultFieldOfView(App* app)
{
    return gameSettings(app).viewAngle == 1 ? 75 : viewAngleFor(app, 90);
}

}
