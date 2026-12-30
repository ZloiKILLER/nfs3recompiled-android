#include "game_settings.h"
#include "native_carstate.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend_simcameras.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_raceload.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "crt.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <optional>

#include "race_float.h"

/* The track's data and a place on it: its nodes, the road's quads around
 * them, and what the cars, the sound and the renderer ask of them.
 * The game's code calls each function here by name.
 *
 * The track's nodes: [0x5dd948] (the track's header [0x5dd938] + 8), [0x5dd940]
 * of them (the header's word at 6), 0x24 bytes each -- x, y, z in 16.16 at 0,
 * 4, 8, signed bytes of its directions from 0xd on (each the top byte of the
 * word read 3 bytes before it), nibbles at 0xe and 0x13, widths at 0x17 and
 * 0x1b.  Every 8 nodes a block of 0x5c0 bytes from 0x571370: +0x3c its strips
 * (14 bytes each, four vertices' words), +0x70 its vertices (three floats),
 * +0x74 their colours, +0x584 its first node, +0x58c its nodes' entries (8
 * bytes: the first strip's word, the strips' count at 2, a kind at 3, the
 * linked nodes' words at 4 and 6), +0x594 the strips' polygons (8 bytes, the
 * normal's index at 0, the kind's nibble at 1, 0xe off the road), +0x59c the
 * normals (12 bytes), +0x5a0 and +0x5a4 its items (20 bytes each).
 *
 * A place on the track (0x78 bytes, 0x1e words): +0 its block, +4 where it
 * is, +0x10 its node, +0x14 its strip, +0x18 its polygon, +0x1c its normal,
 * +0x20 its node's entry, +0x24 the quad's four corners in 16.16 (12 words),
 * +0x54 the four corners' vertices, +0x64 what was found, +0x68 the node
 * changed, +0x6a the strip changed, +0x6c which end it fell off, +0x70 the
 * strip across the road, +0x74 whether it is followed.
 *
 * The track's .ccm (tr%02x.ccm, [0x552e48]: a count at 4, 0x1c bytes each
 * from 8, each placed on its nearest node, at +0x18, and sorted by it) and
 * simhts.dat ([0x552e54]) are loaded with the nodes.
 *
 * Each is a typed function under a name of its own.  The arena's memory is read and written where
 * the code does; what the code keeps in its frame is C++ locals, but for a buffer handed by its
 * address to a callee with no host version, which is in the arena as deep as the code's
 * (arena::Locals).  The x87's arithmetic is fp's in the game's order, a float kept where the game
 * stores one; its compares fp::compare's bits.  The surface's switch on the track goes by the
 * targets nfs3.exe's table at 0x420814 holds.  Other typed files' functions are called as C++
 * (their headers). */
namespace nfs3hp
{
namespace trackdata
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using Float = nfs::Extended;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;
using App = nfs::App;

// The track's: the lanes' offsets, the header, its nodes, their count.
constexpr u32 kLaneSpan = 0x5dd930, kLaneShift = 0x5dd934;
constexpr u32 kHeader = 0x5dd938, kNodesToo = 0x5dd93c, kNodeCount = 0x5dd940, kNodes = 0x5dd948;
constexpr u32 kBlocks = 0x571370;  // 0x5c0 a block of 8 nodes
// The .ccm's block, its points' count and first point; simhts.dat's block.
constexpr u32 kCcm = 0x552e48, kCcmCount = 0x552e4c, kCcmPoints = 0x552e50, kSimHeights = 0x552e54;
// The searches' steps along the nodes: 11, 7 and 3 of them.
constexpr u32 kSteps = 0x552e58, kNearSteps = 0x552e88, kLinkSteps = 0x552ea8;
// The track's number, the data's path, the .ccm's and simhts.dat's names.
constexpr u32 kDataPath = 0x7a27b4;
constexpr u32 kCcmName = 0x536d7c, kSimHeightsName = 0x536d94;
// 65536 and its inverse, doubles; 0.2.
constexpr u32 kUnfixed = 0x536db4, kUnfixedToo = 0x536dbc;
constexpr double kFixed = 65536.0;  // [0x536dac]
constexpr double kNear = 0.2;  // [0x536dcc]
constexpr double kFixedToo = 65536.0;  // [0x536dd4]
constexpr double kUnfixedThree = 1.52587890625e-05;  // [0x536ddc]
constexpr double kUnfixedFour = 1.52587890625e-05;  // [0x536de4]
constexpr u32 kFixedThree = 0x536dec;
// Other typed files' functions, called as C++: sprintf and __CHP below; the loads
// and the free (0x4e0ec0, 0x4e0fe0, 0x4e1890), the ground's distance (0x41aab0), the trace
// (0x42d500) and a car's node (0x4217e0).

u16 half(App* app, u32 a) { return app->getMemory<u16>(a); }
s32 s(u32 v) { return s32(v); }
Float f32(App* app, u32 a) { return Float(app->getMemory<float>(a)); }
Float f64(App* app, u32 a) { return Float(app->getMemory<double>(a)); }
Float i32(App* app, u32 a) { return Float(s32(at(app, a))); }

/* What fcom leaves in its status word for a below b, or unordered: C0. */
constexpr u16 kBelow = 0x100;

/* The block of node `node`: kBlocks + 0x5c0 * (node >> 3), as the code works it out. */
u32 blockOffset(u32 node)
{
    const u32 eighth = u32(s(node) >> 3);
    return ((eighth * 4 - eighth) * 8 - eighth) << 6;
}

// A place on the track's fields (see above).
constexpr u32 kPlaceBlock = 0, kPlacePoint = 4, kPlaceNode = 0x10, kPlaceStrip = 0x14, kPlacePolygon = 0x18,
                kPlaceNormal = 0x1c, kPlaceEntry = 0x20, kPlaceFixed = 0x24, kPlaceCorners = 0x54,
                kPlaceFound = 0x64, kPlaceNodeChanged = 0x68, kPlaceStripChanged = 0x6a, kPlaceEnd = 0x6c,
                kPlaceAcross = 0x70, kPlaceFollowed = 0x74;
constexpr u32 kPlaceSize = 0x78;
// A block's fields: its strips, vertices, colours, first node, nodes' entries, polygons, normals,
// items' count and items.
constexpr u32 kBlockStrips = 0x3c, kBlockVertices = 0x70, kBlockColours = 0x74, kBlockFirstNode = 0x584,
                kBlockEntries = 0x58c, kBlockPolygons = 0x594, kBlockNormals = 0x59c, kBlockItemCount = 0x5a0,
                kBlockItems = 0x5a4;
constexpr u32 kVertexSize = 12, kStripSize = 14, kItemSize = 20, kEntrySize = 8, kNodeSize = 0x24;
// A polygon's kind, the byte at 1.
constexpr u32 kPolygonKind = 1;
// What +0x64 holds: nothing found on the node, or the quad under the place.
constexpr u32 kFoundNothing = 1, kFoundQuad = 2;

/* The strip's k-th word (0 to 3): a vertex's index, signed, as the code reads it -- the first
 * as a word made a dword, the others as the top half of the dword two bytes before. */
u32 stripWord(App* app, u32 strip, u32 k)
{
    return u32(s32(nfs::s16(half(app, strip + 2 * k))));
}

// A node: its place (16.16, three words), its tunnel nibbles (the byte at 0xe; 2 a tunnel), its
// vectors' signed bytes (up at 0x10, ahead at 0x14, the side at 0x18), its widths' nibbles (the
// byte at 0x13: right low, left high) and bytes (left at 0x17, right at 0x1b).
constexpr u32 kNodeTunnel = 0xe, kNodeUp = 0x10, kNodeAhead = 0x14, kNodeSide = 0x18, kNodeWidths = 0x13,
                kNodeLeftWidth = 0x17, kNodeRightWidth = 0x1b;
constexpr u8 kTunnel = 2;

/* imul edx; shl edx, 16; shr eax, 16; adc eax, edx: a and b's product in 16.16, rounded by the
 * bit shifted out. */
u32 fixedProduct(u32 a, u32 b)
{
    const std::int64_t product = std::int64_t(s(a)) * s(b);
    const u32 low = u32(product), high = u32(std::uint64_t(product) >> 32);
    return (low >> 16) + (high << 16) + ((low >> 15) & 1);
}

/* fixedProduct's high dword << 16, which fixedMul leaves in edx. */
u32 fixedHigh(u32 a, u32 b)
{
    return u32(std::uint64_t(std::int64_t(s(a)) * s(b)) >> 32) << 16;
}

/* The signed byte at `a`, as the code reads it: the top of the dword three bytes before. */
u32 signedByte(App* app, u32 a)
{
    return u32(s32(nfs::s8(byte(app, a))));
}

/* A node's vector's k-th byte at `vector`, << 9 as the code scales it: an int of 16.16. */
u32 nodeAxis(App* app, u32 node, u32 vector, u32 k)
{
    return signedByte(app, node + vector + k) << 9;
}

/* A place on the track (0x78 bytes) where its holder keeps it: its words -- the arena's, or the
 * caller's own -- and its address in the arena, 0 for the caller's own, which only what
 * searchLinks leaves in edx reads.  The functions on host pointers (trackdata::host) work on it. */
struct Place
{
    u32* words;
    u32 address;

    u32 at(u32 offset) const { return words[offset / 4]; }
    void put(u32 offset, u32 value) const { words[offset / 4] = value; }
    u16 half(u32 offset) const { return reinterpret_cast<const u16*>(words)[offset / 2]; }
    void putHalf(u32 offset, u16 value) const { reinterpret_cast<u16*>(words)[offset / 2] = value; }
};

/* The place on the track at `address` in the arena. */
Place arenaPlace(App* app, u32 address)
{
    return {&app->getMemory<u32>(address), address};
}

/* The point (three 16.16 words) at `address` in the arena. */
u32* arenaPoint(App* app, u32 address)
{
    return &app->getMemory<u32>(address);
}

}  // namespace

namespace
{

/* sar edx, 31; idiv: the remainder of n by d, as the code's signed division leaves it in edx. */
u32 remainderOf(u32 n, u32 d)
{
    return u32(std::int64_t(s(n)) % std::int64_t(s(d)));
}

/* sprintf (cdecl, 0x4df690) of `format` and the words after it into the caller's `to`. */
void print(App* app, char* to, u32 format, std::initializer_list<u32> words)
{
    crt::host::sprintf(app, to, format, arena::Words(words));
}

/* 0x41aab0 (vertices::groundDistanceOf): the distance from node `node` to the point, where the
 * caller holds it (vertices::vec::groundDistance, the same work). */
u32 distance(App* app, u32 node, const u32* point)
{
    const u32 away = vertices::vec::groundDistance(&app->getMemory<u32>(node), point);
    return away;
}

/* ea::purgememadr (0x4e1890) of the block at `slot`, if there is one, and the slot cleared. */
void freeBlock(App* app, u32 slot)
{
    const u32 block = at(app, slot);
    if (block == 0)
        return;
    ea::purgeBlock(app, block);
    put(app, slot, 0);
}

}  // namespace

namespace host
{

/* 0x41e470's: the place on the track's node walked to the one nearest the point: the squares of
 * x's and z's differences (each >> 9) to the node on and the one before, round the track's end,
 * while one is nearer; the node to +0x10.  The code's 32-bit squares and sums, signed compares. */
void walkToNearest(App* app, const u32* point, Place place)
{
    const u32 nodes = at(app, kNodes);
    const u32 count = at(app, kNodeCount), last = count - 1;
    const auto span = [&](u32 index) {
        const u32 node = nodes + index * kNodeSize;
        const u32 z = u32(s(point[2] - at(app, node + 8)) >> 9);
        const u32 x = u32(s(point[0] - at(app, node)) >> 9);
        return z * z + x * x;
    };
    u32 node = place.at(kPlaceNode);
    for (u32 before = 0xffffffff; node != before;)
    {
        before = node;
        const u32 here = span(s(node) < s(last) ? node : remainderOf(node, count));
        // The next node nearer?
        if (s(node) < s(last - 1))
        {
            if (s(span(node + 1)) < s(here))
            {
                ++node;
                continue;
            }
        }
        else if (s(span(remainderOf(node + 1, count))) < s(here))
        {
            node = remainderOf(node + 1, count);
            continue;
        }
        // The node before nearer?
        if (s(node) > 0)
        {
            if (s(span(node - 1)) < s(here))
                --node;
            continue;
        }
        node += count;
        if (s(span(remainderOf(node - 1, count))) < s(here))
            --node;
        node = remainderOf(node + count, count);
    }
    place.put(kPlaceNode, node);
}

/* 0x41e420's: the place on the track moved to the node nearest the point (walkToNearest), its
 * block taken, and whether its node changed to the words at +0x68 and +0x6a: 1 or 0. */
u32 followToNearest(App* app, const u32* point, Place place)
{
    const u32 before = place.at(kPlaceNode);
    walkToNearest(app, point, place);
    place.put(kPlaceBlock, kBlocks + blockOffset(place.at(kPlaceNode)));
    const u16 changed = before != place.at(kPlaceNode) ? 1 : 0;
    place.putHalf(kPlaceNodeChanged, changed);
    place.putHalf(kPlaceStripChanged, changed);
    return changed;
}

}  // namespace host

/* followToNearest with the place where the caller holds it. */
u32 host::followToNearest(App* app, const u32* point, u32* place)
{
    return followToNearest(app, point, Place{place, 0});
}

namespace host
{

/* 0x41e3c0's: the node nearest the point (0x41aab0's distance), of every 8th, to the place on the
 * track's +0x10 (-1 for none). */
void nearestEighth(App* app, const u32* point, Place place)
{
    u32 nearest = 0x7fffffff, found = 0xffffffff;
    const u32 count = at(app, kNodeCount);
    for (u32 node = 0; s(node) < s(count); node += 8)
    {
        const u32 d = distance(app, at(app, kNodes) + node * kNodeSize, point);

        if (s(d) < s(nearest))
        {
            nearest = d;
            found = node;
        }
    }
    place.put(kPlaceNode, found);
}

}  // namespace host

// A .ccm's point: 0x1c bytes, its node at 0x18.
constexpr u32 kCcmPointSize = 0x1c, kCcmPointNode = 0x18;

/* 0x41e180's: the track's tr%02x.ccm (of [0x6fd4ac], under the data's path) loaded whole
 * (loadFileQuietly), its count of points kept at 0x552e4c and its first at 0x552e50; each point
 * placed on its nearest node (nearestEighth, then followToNearest, through a place on the track of
 * its own), the node at its +0x18, and the points sorted by it, a bubble sort.  What the code leaves
 * in eax: 0 without the file, else the count less one. */
u32 loadCcm(App* app)
{
    char name[0x298];
    u32 words[kPlaceSize / 4];
    const Place place{words, 0};
    const u32 track = gameSettings(app).track;
    print(app, name, kCcmName, {kDataPath, track, track});
    put(app, kCcmCount, 0);
    const u32 loaded = ea::host::loadQuietly(app, name, 0);

    const u32 file = loaded;
    put(app, kCcm, file);
    if (file == 0)
        return 0;
    put(app, kCcmCount, at(app, file + 4));
    put(app, kCcmPoints, file + 8);
    const auto point = [&](u32 i) { return at(app, kCcmPoints) + i * kCcmPointSize; };
    // Each point on its node.
    for (u32 i = 0; s(i) < s(at(app, kCcmCount)); ++i)
    {
        place.put(kPlaceNode, 0);
        host::nearestEighth(app, arenaPoint(app, point(i)), place);
        host::followToNearest(app, arenaPoint(app, point(i)), place);
        put(app, point(i) + kCcmPointNode, place.at(kPlaceNode));
    }
    // Sorted by their nodes.
    for (u32 pass = 0; s(at(app, kCcmCount) - 1) > s(pass); ++pass)
        for (u32 i = 0; s(i) < s(at(app, kCcmCount) - 1); ++i)
        {
            const u32 next = point(i + 1), here = point(i);
            if (s(at(app, here + kCcmPointNode)) > s(at(app, next + kCcmPointNode)))
            {
                u32 kept[kCcmPointSize / 4];
                for (u32 k = 0; k < kCcmPointSize / 4; ++k)
                    kept[k] = at(app, here + 4 * k);
                for (u32 k = 0; k < kCcmPointSize / 4; ++k)
                    put(app, here + 4 * k, at(app, next + 4 * k));
                for (u32 k = 0; k < kCcmPointSize / 4; ++k)
                    put(app, next + 4 * k, kept[k]);
            }
        }
    return at(app, kCcmCount) - 1;
}

/* 0x41e2f0's: the track's simhts.dat (of [0x6fd4ac], under the data's path) loaded whole
 * (ea::loadFile, flags 0), its block to 0x552e54 and returned. */
u32 loadHeights(App* app)
{
    char name[0x200];
    print(app, name, kSimHeightsName, {kDataPath, gameSettings(app).track});
    const u32 block = ea::host::loadWhole(app, name, 0);

    put(app, kSimHeights, block);
    return block;
}

/* 0x41e370's: the track's header taken: its nodes from +8, their count the word at +6; the .ccm
 * and simhts.dat loaded. */
void openTrack(App* app, u32 header)
{
    put(app, kHeader, header);
    put(app, kNodesToo, header + 8);
    put(app, kNodes, header + 8);
    put(app, kNodeCount, half(app, header + 6));
    loadCcm(app);
    loadHeights(app);
}

/* 0x41e3b0's: the .ccm and simhts.dat freed. */
void closeTrack(App* app)
{
    freeBlock(app, kCcm);
    freeBlock(app, kSimHeights);
}

namespace host
{

/* The vertex of the place on the track's block that its strip's k-th word names. */
u32 stripCorner(App* app, Place place, u32 k)
{
    const u32 vertices = at(app, place.at(kPlaceBlock) + kBlockVertices);
    return vertices + kVertexSize * stripWord(app, place.at(kPlaceStrip), k);
}

/* 0x41e6a0's: the place on the track's quad, the four vertices its strip names: +0x54 the
 * strip's second word's, +0x58 its first's, +0x5c its fourth's, +0x60 its third's. */
void takeQuadVertices(App* app, Place place)
{
    place.put(kPlaceCorners, stripCorner(app, place, 1));
    place.put(kPlaceCorners + 4, stripCorner(app, place, 0));
    place.put(kPlaceCorners + 8, stripCorner(app, place, 3));
    place.put(kPlaceCorners + 12, stripCorner(app, place, 2));
}

/* 0x41e720's: the quad a strip on across the road: the old +0x54 and +0x60 now +0x58 and +0x5c,
 * the new strip's second and third words' vertices +0x54 and +0x60. */
void stepQuadForward(App* app, Place place)
{
    place.put(kPlaceCorners + 4, place.at(kPlaceCorners));
    place.put(kPlaceCorners + 8, place.at(kPlaceCorners + 12));
    place.put(kPlaceCorners, stripCorner(app, place, 1));
    place.put(kPlaceCorners + 12, stripCorner(app, place, 2));
}

/* 0x41e770's: the quad a strip back: the old +0x58 and +0x5c now +0x54 and +0x60, the new strip's
 * first and fourth words' vertices +0x58 and +0x5c. */
void stepQuadBack(App* app, Place place)
{
    place.put(kPlaceCorners, place.at(kPlaceCorners + 4));
    place.put(kPlaceCorners + 12, place.at(kPlaceCorners + 8));
    place.put(kPlaceCorners + 4, stripCorner(app, place, 0));
    place.put(kPlaceCorners + 8, stripCorner(app, place, 3));
}

/* 0x41e7c0's: the quad's four vertices (three floats each) in 16.16, to the place on the track's
 * +0x24 on: each * 65536 (a double), rounded as fistp does.  The last of them, which the code
 * leaves in eax. */
u32 fixQuad(App* app, Place place)
{
    // A float's product with a power of two is exact at either precision, in a double and (or not a number an integer
    // holds) in a float.
#if defined(__aarch64__)
    int32x4_t whole[4];
    uint32x4_t fits = vdupq_n_u32(~0u);
    for (u32 k = 0; k < 4; ++k)
    {
        const float* const vertex = &app->getMemory<float>(place.at(kPlaceCorners + 4 * k));
        const float32x4_t value =
            vmulq_n_f32(vcombine_f32(vld1_f32(vertex), vld1_dup_f32(vertex + 2)), float(kFixed));
        fits = vandq_u32(fits, vcaltq_f32(value, vdupq_n_f32(0x1p31f)));
        whole[k] = vcvtnq_s32_f32(value);
    }
    if (vminvq_u32(fits) != 0) [[likely]]
    {
        s32* const to = reinterpret_cast<s32*>(place.words) + kPlaceFixed / 4;
        for (u32 k = 0; k < 3; ++k)
            vst1q_s32(to + 3 * k, whole[k]);  // the fourth lane written over by the next
        vst1_s32(to + 9, vget_low_s32(whole[3]));
        vst1q_lane_s32(to + 11, whole[3], 2);
        return u32(to[11]);
    }
#endif
    u32 last = 0;
    for (u32 k = 0; k < 12; ++k)
    {
        const float value = app->getMemory<float>(place.at(kPlaceCorners + 4 * (k / 3)) + 4 * (k % 3));
        last = u32(::fp::toInteger<s32>(double(value) * kFixed));
        place.put(kPlaceFixed + 4 * k, last);
    }
    return last;
}

/* 0x41e8d0's: the quad's vertices taken and made 16.16; fixQuad's last word. */
u32 setQuad(App* app, Place place)
{
    takeQuadVertices(app, place);
    return fixQuad(app, place);
}

/* 0x41e8f0's: the place on the track's block, of its node, and its node's entry in it (8 bytes
 * each from the block's first node).  The entry's offset, which the code leaves in eax. */
u32 takeNodeEntry(App* app, Place place)
{
    const u32 block = kBlocks + blockOffset(place.at(kPlaceNode));
    place.put(kPlaceBlock, block);
    const u32 offset = (place.at(kPlaceNode) - at(app, block + kBlockFirstNode)) * kEntrySize;
    place.put(kPlaceEntry, at(app, block + kBlockEntries) + offset);
    return offset;
}

}  // namespace host

namespace host
{

/* 0x41e940's: the place on the track at node `node`, nothing found on it; takeNodeEntry's
 * offset. */
u32 resetPlace(App* app, u32 node, Place place)
{
    place.put(kPlaceEntry, 0);
    place.put(kPlaceStrip, 0);
    place.put(kPlacePolygon, 0);
    place.put(kPlaceNormal, 0);
    place.putHalf(kPlaceNodeChanged, 0);
    place.putHalf(kPlaceStripChanged, 0);
    place.put(kPlaceEnd, 0);
    place.put(kPlaceFound, kFoundNothing);
    place.put(kPlaceAcross, 0xffffffff);
    place.put(kPlaceNode, node);
    return takeNodeEntry(app, place);
}

}  // namespace host

/* resetPlace of the place at `place` in the arena. */
u32 resetPlace(App* app, u32 node, u32 place)
{
    return host::resetPlace(app, node, arenaPlace(app, place));
}

namespace
{

// A node's entry's strips: the first's word (at 0), their count (at 2).  A polygon's kind (the
// low nibble at 1) off the road.
constexpr u32 kEntryStrips = 2;
constexpr u8 kOffRoad = 0xe;

/* The strips across the road at the place on the track's node. */
u32 stripsAcross(App* app, Place place)
{
    return byte(app, place.at(kPlaceEntry) + kEntryStrips);
}

/* The place on the track's strip and polygon across the road (+0x70) as its block has them: the
 * node's first strip's word + the strip across. */
u32 stripIndex(App* app, Place place)
{
    return half(app, place.at(kPlaceEntry)) + place.at(kPlaceAcross);
}

/* The place on the track's polygon, of its block's, to +0x18; whether it is on the road (its
 * kind not 0xe). */
bool onRoadPolygon(App* app, Place place)
{
    const u32 polygon = at(app, place.at(kPlaceBlock) + kBlockPolygons) + stripIndex(app, place) * 8;
    place.put(kPlacePolygon, polygon);
    return (byte(app, polygon + kPolygonKind) & 0xf) != kOffRoad;
}

/* Found on the road: +0x64 2, +0x6c 0, the polygon's normal (its block's + 12 * the polygon's
 * first byte) to +0x1c, and the quad made 16.16 (fixQuad). */
void takeFoundNormal(App* app, Place place)
{
    place.put(kPlaceFound, kFoundQuad);
    place.put(kPlaceEnd, 0);
    const u32 normals = at(app, place.at(kPlaceBlock) + kBlockNormals);
    const u32 first = byte(app, place.at(kPlacePolygon));
    place.put(kPlaceNormal, normals + first * kVertexSize);
    host::fixQuad(app, place);
}

/* The place on the track's strip across the road, of its block's, to +0x14, and its quad's
 * vertices taken. */
void takeStripAcross(App* app, Place place)
{
    place.put(kPlaceStrip, at(app, place.at(kPlaceBlock) + kBlockStrips) + stripIndex(app, place) * kStripSize);
    host::takeQuadVertices(app, place);
}

/* The place on the track's node walked n nodes on (or back), round the track's ends. */
void walkPlace(App* app, Place place, bool on, u32 n)
{
    for (u32 k = 0; k != n; ++k)
        if (on)
        {
            const u32 node = place.at(kPlaceNode) + 1, count = at(app, kNodeCount);
            place.put(kPlaceNode, node);
            if (s(node) >= s(count))
                place.put(kPlaceNode, 0);
        }
        else
        {
            const u32 before = place.at(kPlaceNode) - 1;
            place.put(kPlaceNode, before);
            if (s(before) < 0)
                place.put(kPlaceNode, at(app, kNodeCount) - 1);
        }
}

/* walkPlace by a step: its size, on where it is above 0. */
void walkPlaceBy(App* app, Place place, u32 step)
{
    walkPlace(app, place, s(step) > 0, s(step) > 0 ? step : 0u - step);
}

/* The steps' sum walked back, as the searches end when nothing is found: on where it is below 0. */
void walkPlaceBack(App* app, Place place, u32 sum)
{
    const u32 negated = 0u - sum;
    walkPlace(app, place, s(negated) > 0, s(negated) > 0 ? negated : sum);
}

/* The searches' point on the ground, floats. */
struct Spot
{
    float x, z;
};

/* Whether a float's product of two floats is the x87's at 24 bits: a normal float well inside the range (its
 * exponent's field 2 to 253), where the x87's wider one changes nothing. */
bool productFits(float product)
{
    u32 bits;
    std::memcpy(&bits, &product, sizeof bits);
    return (bits >> 23 & 0xff) - 2 < 252;
}

/* innerSide's rare case, and all of it in a race at 64 bits. */
[[gnu::noinline]] bool innerSideWide(float ax, float az, float bx, float bz, Spot p)
{
    const Float first = fp::mul(fp::sub(Float(ax), Float(bx)), fp::sub(Float(p.z), Float(bz)));
    const Float second = fp::mul(fp::sub(Float(az), Float(bz)), fp::sub(Float(p.x), Float(bx)));
    return (fp::compare(second, first) & kBelow) == 0;
}

/* Whether the point is on the inner side of the quad's side from the vertex at a to the one at b:
 * (a.x - b.x) * (z - b.z) not below (a.z - b.z) * (x - b.x), a NaN below -- the code's fcom and jb.
 * At 24 bits a difference of two floats and a product in range come out of floats as the x87 has them. */
inline bool innerSide(App* app, u32 a, u32 b, Spot p)
{
    const float ax = app->getMemory<float>(a), az = app->getMemory<float>(a + 8);
    const float bx = app->getMemory<float>(b), bz = app->getMemory<float>(b + 8);
    const float first = (ax - bx) * (p.z - bz), second = (az - bz) * (p.x - bx);
    if (!nfs::ExtendedMode::s_on && productFits(first) && productFits(second)) [[likely]]
        return first <= second;
    return innerSideWide(ax, az, bx, bz, p);
}

/* Whether the point is in the place on the track's quad: on the inner side of its four sides in
 * turn -- the corners at +0x58 to +0x5c, +0x54 to +0x58, +0x5c to +0x60, +0x60 to +0x54. */
bool insideQuad(App* app, Place place, Spot p)
{
    const auto corner = [&](u32 k) { return place.at(kPlaceCorners + 4 * k); };
    return innerSide(app, corner(1), corner(2), p) && innerSide(app, corner(0), corner(1), p)
           && innerSide(app, corner(2), corner(3), p) && innerSide(app, corner(3), corner(0), p);
}

/* The x87's fabs in the code's two steps on a float: only a value below 0 negated, so a NaN and
 * -0 kept to the bit. */
float sizeOf(float value)
{
    return 0.0 > Float(value) ? float(-Float(value)) : value;
}

/* __CHP (0x4dfd56): the value truncated, then fistp'd. */
u32 chopped(const Float& value)
{
    return u32(fp::toInteger<s32>(fp::chop(value)));
}

/* How far the point is from the quad's corners at +0x54 and +0x5c, along x and z: each
 * difference's size a float, as the code stores them, summed as it does, truncated (chopped). */
u32 cornersAway(App* app, Place place, Spot p)
{
    const u32 first = place.at(kPlaceCorners), third = place.at(kPlaceCorners + 8);
    if (!nfs::ExtendedMode::s_on) [[likely]]
    {
        // Differences and sums of floats: the x87's but where they are past a float, and then no integer.
        const auto away = [&](u32 corner) {
            return std::fabs(p.x - app->getMemory<float>(corner)) + std::fabs(p.z - app->getMemory<float>(corner + 8));
        };
        const float sum = away(third) + away(first);
        if (sum < 0x1p31f) [[likely]]
            return u32(s32(sum));
    }
    const Float px(p.x), pz(p.z);
    const float firstZ = sizeOf(float(fp::sub(pz, f32(app, first + 8))));
    const float firstX = sizeOf(float(fp::sub(px, f32(app, first))));
    const float firstSum = float(fp::add(Float(firstX), Float(firstZ)));
    const float thirdZ = sizeOf(float(fp::sub(pz, f32(app, third + 8))));
    const float thirdX = sizeOf(float(fp::sub(px, f32(app, third))));
    return chopped(fp::add(fp::add(Float(thirdX), Float(thirdZ)), Float(firstSum)));
}

/* The searches' point: its x and z (16.16) times a double, as floats. */
Spot pointFloats(App* app, u32 x, u32 z, u32 scale)
{
    const Float k = f64(app, scale);
    return {float(fp::mul(Float(s(x)), k)), float(fp::mul(k, Float(s(z))))};
}

}  // namespace

namespace host
{

/* 0x41e990's: the road's quad under the point looked for about the place on the track's node --
 * across the road from the strip it was on (or the middle one) outwards, the quad's four sides'
 * tests, then inwards from the strip before; off either end, the end at +0x6c; on to the next
 * strip while its corners come no nearer (cornersAway) or the polygon there is off the road --
 * then the nodes on and back by 0x552e58's steps (1, -2, 3, ...), 11 of them.  Found: the polygon,
 * its normal and the quad in 16.16 taken, 1, edx the polygon's byte.  Else the node as it was, no
 * strip or polygon, 0, edx as the steps walked back leave it. */
Searched searchQuad(App* app, const u32* point, Place place)
{
    const Spot p = pointFloats(app, point[0], point[2], kUnfixed);
    place.put(kPlaceStrip, 0);
    place.put(kPlacePolygon, 0);
    takeNodeEntry(app, place);
    u32 sum = 0, start;
    const u32 across = place.at(kPlaceAcross);
    if (s(across) >= 0 && s(stripsAcross(app, place) - 1) > s(across) && place.at(kPlaceEnd) == 0)
        start = across;
    else
    {
        const u32 last = stripsAcross(app, place) - 1;
        start = u32(s(last - u32(s(last) >> 31)) >> 1);
        place.put(kPlaceAcross, start);
    }
    place.put(kPlaceEnd, 0);
    place.put(kPlaceAcross, start);
    for (u32 k = 0; s(k) < 0xb; ++k)
    {
        takeNodeEntry(app, place);
        place.put(kPlaceAcross, start);
        const u32 strips = stripsAcross(app, place);
        if (s(strips - 1) < s(place.at(kPlaceAcross)))
            place.put(kPlaceAcross, strips - 2);
        u32 nearest = 0x7fffffff;
        takeStripAcross(app, place);
        // Outwards.
        while (s(stripsAcross(app, place) - 1) >= s(place.at(kPlaceAcross)))
        {
            if (insideQuad(app, place, p) && onRoadPolygon(app, place))
            {
                takeFoundNormal(app, place);
                return Searched{1};
            }
            if (stripsAcross(app, place) - 1 == place.at(kPlaceAcross))
            {
                if (place.at(kPlaceEnd) == 0
                    && innerSide(app, place.at(kPlaceCorners + 4), place.at(kPlaceCorners + 8), p))
                    place.put(kPlaceEnd, 2);
                break;
            }
            const u32 away = cornersAway(app, place, p);

            if (s(nearest) < s(away) && onRoadPolygon(app, place))
                break;
            nearest = away;
            place.put(kPlaceAcross, place.at(kPlaceAcross) + 1);
            place.put(kPlaceStrip, place.at(kPlaceStrip) + kStripSize);
            stepQuadForward(app, place);
        }
        // Inwards, from the strip before the one it started at.
        place.put(kPlaceAcross, start - 1);
        nearest = 0x7fffffff;
        takeStripAcross(app, place);
        while (s(place.at(kPlaceAcross)) >= 0)
        {
            if (insideQuad(app, place, p) && onRoadPolygon(app, place))
            {
                takeFoundNormal(app, place);
                return Searched{1};
            }
            if (place.at(kPlaceAcross) == 0)
            {
                if (place.at(kPlaceEnd) == 0
                    && innerSide(app, place.at(kPlaceCorners + 12), place.at(kPlaceCorners), p))
                    place.put(kPlaceEnd, 1);
                break;
            }
            const u32 away = cornersAway(app, place, p);

            if (s(nearest) < s(away) && onRoadPolygon(app, place))
                break;
            nearest = away;
            place.put(kPlaceStrip, place.at(kPlaceStrip) - kStripSize);
            place.put(kPlaceAcross, place.at(kPlaceAcross) - 1);
            stepQuadBack(app, place);
        }
        // The next node of the steps.
        const u32 step = at(app, kSteps + k * 4);
        walkPlaceBy(app, place, step);
        sum += step;
    }
    // None: the steps walked back.
    walkPlaceBack(app, place, sum);
    takeNodeEntry(app, place);
    place.put(kPlaceStrip, 0);
    place.put(kPlacePolygon, 0);
    return Searched{0};
}

}  // namespace host

/* searchQuad with the place where the caller holds it. */
Searched host::searchQuad(App* app, const u32* point, u32* place)
{
    return searchQuad(app, point, Place{place, 0});
}

namespace host
{

/* 0x41f090's: the road's quad under the point (x and z, 16.16) looked for from the place on the
 * track's node -- across the road from the first strip outwards, then the nodes on and back by
 * 0x552e88's steps, 7 of them -- the quad's sides tested in turn.  Found: the polygon, its normal
 * and the quad in 16.16, 1; else the node as it was, no strip or polygon, 0. */
u32 searchNearby(App* app, u32 x, u32 z, Place place)
{
    const Spot p = pointFloats(app, x, z, kUnfixedToo);
    place.put(kPlaceStrip, 0);
    place.put(kPlacePolygon, 0);
    place.put(kPlaceEnd, 0);
    u32 sum = 0;
    for (u32 k = 0; s(k) < 7; ++k)
    {
        takeNodeEntry(app, place);
        place.put(kPlaceAcross, 0);
        takeStripAcross(app, place);
        while (s(stripsAcross(app, place) - 1) >= s(place.at(kPlaceAcross)))
        {
            if (insideQuad(app, place, p) && onRoadPolygon(app, place))
            {
                takeFoundNormal(app, place);
                return 1;
            }
            place.put(kPlaceStrip, place.at(kPlaceStrip) + kStripSize);
            place.put(kPlaceAcross, place.at(kPlaceAcross) + 1);
            stepQuadForward(app, place);
        }
        // Across the road: the next node of the steps.
        const u32 step = at(app, kNearSteps + k * 4);
        walkPlaceBy(app, place, step);
        sum += step;
    }
    walkPlaceBack(app, place, sum);
    takeNodeEntry(app, place);
    place.put(kPlaceStrip, 0);
    place.put(kPlacePolygon, 0);
    return 0;
}

// A node's entry's links: the nodes' words at 4 and 6, -1 for none.
constexpr u32 kEntryLinks = 4;
constexpr u16 kNoLink = 0xffff;

/* 0x41f330's: the road's quad under the point looked for on the nodes the place on the track's
 * node (set to `node`) links to: for each of 0x552ea8's steps (0, 1, -2) along the nodes, of the
 * node's two links the nearer one (0x41aab0's distance, unsigned) followed and searched
 * (followToNearest, searchQuad) -- 1 when found; else the place as it was put back, without an
 * entry.  Whether one was found. */
bool searchLinks(App* app, const u32* point, Place place, u32 node)
{
    place.put(kPlaceAcross, 0xffffffff);
    place.put(kPlaceNode, node);
    for (u32 k = 0; s(k) < 3; ++k)
    {
        const u32 step = at(app, kLinkSteps + k * 4);
        const bool on = s(step) > 0;
        for (u32 n = on ? step : 0u - step; n != 0; --n)
        {
            if (on)
            {
                const u32 next = place.at(kPlaceNode) + 1, count = at(app, kNodeCount);
                place.put(kPlaceNode, next);
                if (s(next) >= s(count))
                    place.put(kPlaceNode, 0);
            }
            else
            {
                const u32 before = place.at(kPlaceNode) - 1;
                place.put(kPlaceNode, before);
                if (s(before) < 0)
                    place.put(kPlaceNode, at(app, kNodeCount) - 1);
            }
        }
        takeNodeEntry(app, place);
        const auto link = [&](u32 which) {
            return half(app, place.at(kPlaceEntry) + kEntryLinks + 2 * which);
        };
        if (link(0) == kNoLink && link(1) == kNoLink)
            continue;
        // The place kept; the nearer link.
        u32 kept[kPlaceSize / 4];
        for (u32 w = 0; w < kPlaceSize / 4; ++w)
            kept[w] = place.at(4 * w);
        u32 away[2] = {0xffffffff, 0xffffffff};
        for (u32 w = 0; w < 2; ++w)
            if (link(w) != kNoLink)
            {
                const u32 linked = u32(s32(nfs::s16(link(w))));
                const u32 d = distance(app, at(app, kNodes) + linked * kNodeSize, point);

                away[w] = d;
            }
        place.put(kPlaceNode, u32(s32(nfs::s16(link(away[0] < away[1] ? 0 : 1)))));
        followToNearest(app, point, place);
        const Searched searched = searchQuad(app, point, place);

        if (searched.found != 0)
            return true;
        // Not there: the place as it was, without its entry.
        for (u32 w = 0; w < kPlaceSize / 4; ++w)
            place.put(4 * w, kept[w]);
        place.put(kPlaceEntry, 0);
        takeNodeEntry(app, place);
    }
    return false;
}

// How far from its node a point may be before its node is looked for afresh: 1.0 in 16.16.
constexpr u32 kFarFromNode = 0x10000;

/* 0x41f500's: the place on the track for the point, where searchQuad and searchLinks found
 * nothing: off an end of the road (+0x6c 1 the first strip, else the last), that end's strip and
 * polygon taken as found (setQuad), ebx the polygon; more than 1.0 (0x41aab0's distance) from its
 * node, the node looked for afresh and searched (nearestEighth, walkToNearest, searchQuad); still
 * no strip, a place a 32nd of the way from the point to the node searched (searchNearby), ebx the
 * point's z, and 0x42d500 traced "c" if it is found there. */
void fallbackQuad(App* app, const u32* point, Place place)
{
    if (place.at(kPlaceEnd) != 0)
    {
        place.put(kPlaceAcross, place.at(kPlaceEnd) == 1 ? 0 : stripsAcross(app, place) - 1);
        const u32 block = place.at(kPlaceBlock);
        place.put(kPlaceStrip, at(app, block + kBlockStrips) + stripIndex(app, place) * kStripSize);
        const u32 polygon = at(app, block + kBlockPolygons) + stripIndex(app, place) * 8;
        place.put(kPlaceFound, kFoundQuad);
        place.put(kPlacePolygon, polygon);
        const u32 normals = at(app, place.at(kPlaceBlock) + kBlockNormals);
        place.put(kPlaceNormal, normals + byte(app, place.at(kPlacePolygon)) * kVertexSize);
        setQuad(app, place);
    }
    const u32 d =
        distance(app, at(app, kNodes) + place.at(kPlaceNode) * kNodeSize, point);

    if (s(d) > s(kFarFromNode))
    {
        nearestEighth(app, point, place);
        walkToNearest(app, point, place);
        searchQuad(app, point, place);
    }
    if (place.at(kPlaceStrip) != 0)
        return;
    const auto node = [&] { return at(app, kNodes) + place.at(kPlaceNode) * kNodeSize; };
    const u32 x = point[0] + u32(s(at(app, node()) - point[0]) >> 5);
    const u32 pointZ = point[2];
    const u32 z = pointZ + u32(s(at(app, node() + 8) - pointZ) >> 5);
    if (searchNearby(app, x, z, place) != 0)
    {
        // The trace's word the code pushes (its text, 0x536dc4) is not written: it reads nothing.
        raceload::noHook(app);
    }
}

/* 0x41f650's: the place on the track found for the point: its nearest node followed
 * (followToNearest), its quad searched for (searchQuad, then searchLinks from the node it was at,
 * then fallbackQuad); +0x68 whether the node changed, +0x6a whether it or the strip did; the
 * first, a word made a dword, in eax. */
u32 locatePlace(App* app, const u32* point, Place place)
{
    const u32 strip = place.at(kPlaceStrip), node = place.at(kPlaceNode);
    followToNearest(app, point, place);
    const Searched searched = searchQuad(app, point, place);

    if (searched.found == 0)
    {
        if (!searchLinks(app, point, place, node))
            fallbackQuad(app, point, place);
    }
    place.putHalf(kPlaceNodeChanged, node != place.at(kPlaceNode) ? 1 : 0);
    const bool changed = strip != place.at(kPlaceStrip) || place.half(kPlaceNodeChanged) != 0;
    place.putHalf(kPlaceStripChanged, changed ? 1 : 0);
    return u32(s32(nfs::s16(place.half(kPlaceNodeChanged))));
}

}  // namespace host

namespace
{

/* A side of the place on the track's quad in 16.16 (corners at `a` and `b`, offsets of its +0x24
 * on): the point on its inner side when (a.x - b.x) * (z - b.z) is not above (a.z - b.z) *
 * (x - b.x), each a fixedProduct; the first product (ebx) and the second's high word (edx), as the
 * code leaves them. */
struct Side
{
    bool inside;
    u32 first;
    u32 high;
};

Side sideOf(Place place, const u32* point, u32 a, u32 b)
{
    const u32 first = fixedProduct(place.at(a) - place.at(b), point[2] - place.at(b + 8));
    const u32 across = place.at(a + 8) - place.at(b + 8), along = point[0] - place.at(b);
    return {s(first) <= s(fixedProduct(across, along)), first, fixedHigh(across, along)};
}

}  // namespace

namespace host
{

/* 0x41f6e0's: the place on the track brought to the point, followed (kept at +0x74) or not.
 * Followed and on a quad still -- the point on the inner side of its four sides, in 16.16
 * (sideOf) -- nothing changed, 0; else found again (locatePlace), the point copied to +4.  Not
 * followed: the place reset to the point and its nearest node (followToNearest), 1 if the
 * node changed. */
u32 bringPlaceTo(App* app, const u32* point, Place place, u32 followed)
{
    place.put(kPlaceFollowed, followed);
    if (followed == 0)
    {
        place.put(kPlaceEntry, 0);
        place.put(kPlaceStrip, 0);
        place.put(kPlacePolygon, 0);
        place.put(kPlaceFound, kFoundNothing);
        place.put(kPlaceAcross, 0xffffffff);
        for (u32 k = 0; k < 3; ++k)
            place.put(kPlacePoint + 4 * k, point[k]);
        return followToNearest(app, point, place);
    }
    // The quad's sides in turn, corner by corner: +0x30 to +0x3c, +0x24 to +0x30, +0x3c to +0x48,
    // +0x48 to +0x24.
    static constexpr u32 kSides[4][2] = {{0x30, 0x3c}, {0x24, 0x30}, {0x3c, 0x48}, {0x48, 0x24}};
    bool inside = place.at(kPlaceStrip) != 0;
    for (const auto& corners : kSides)
        if (inside)
            inside = sideOf(place, point, corners[0], corners[1]).inside;
    if (inside)
    {
        place.putHalf(kPlaceNodeChanged, 0);
        place.putHalf(kPlaceStripChanged, 0);
        return 0;
    }
    const u32 located = locatePlace(app, point, place);

    for (u32 k = 0; k < 3; ++k)
        place.put(kPlacePoint + 4 * k, point[k]);
    return located;
}

}  // namespace host

/* bringPlace with the point and the place where the caller holds them. */
u32 host::bringPlace(App* app, const u32* point, u32* place, u32 followed)
{
    return bringPlaceTo(app, point, Place{place, 0}, followed);
}

// findMatchingQuad's ways: a node on, a node back, the strip on, the strip back.
constexpr u32 kMatchNodeOn = 4, kMatchNodeBack = 8, kMatchStripOn = 2, kMatchStripBack = 1;

/* The up's y where the place on the track is: its normal's second word doubled, or its node's byte
 * at 0x11 << 9 without a strip. */
u32 upHeight(App* app, Place place)
{
    if (place.at(kPlaceStrip) == 0)
        return nodeAxis(app, at(app, kNodes) + place.at(kPlaceNode) * kNodeSize, kNodeUp, 1);
    return stripWord(app, place.at(kPlaceNormal), 1) * 2;
}

/* Whether corner `a` (a vertex, three floats) is within 0.2 of corner `b` along x, y and z: each
 * difference's size a float, as the code stores it, below the double (a NaN within). */
bool cornersNear(App* app, u32 a, u32 b)
{
    for (u32 k = 0; k < 12; k += 4)
    {
        const float size = sizeOf(float(fp::sub(f32(app, a + k), f32(app, b + k))));
        if ((fp::compare(Float(size), Float(kNear)) & kBelow) == 0)
            return false;
    }
    return true;
}

/* 0x41f870's: the place on the track `from` copied to `to` and moved by `way`: a node on or back,
 * then every strip across the road whose quad has two or more corners within 0.2 of from's
 * (cornersNear); the strip on, or the strip back (its quad stepped as forward, as the code does).
 * 1 when found on a polygon with a height (upHeight), else 0.  Both places where the caller holds
 * them.  (The code also leaves a word in edx, which no caller reads.) */
u32 host::matchQuad(App* app, u32 way, const u32* from, u32* to)
{
    const Place place{to, 0};
    for (u32 k = 0; k < kPlaceSize / 4; ++k)
        to[k] = from[k];
    const auto corner = [](const u32* words, u32 i) { return words[kPlaceCorners / 4 + i]; };
    if (way == kMatchNodeOn || way == kMatchNodeBack)
    {
        walkPlace(app, place, way == kMatchNodeOn, 1);
        takeNodeEntry(app, place);
        place.put(kPlaceAcross, 0);
        while (s(stripsAcross(app, place) - 1) >= s(place.at(kPlaceAcross)))
        {
            takeStripAcross(app, place);
            if (onRoadPolygon(app, place))
            {
                // The code also tests the two places' corners' addresses (+0x24) against 0: never 0.
                u32 near = 0;
                for (u32 j = 0; j < 4; ++j)
                    for (u32 i = 0; i < 4; ++i)
                        if (corner(to, i) != 0 && corner(from, j) != 0
                            && cornersNear(app, corner(to, i), corner(from, j)))
                            ++near;
                if (s(near) >= 2)
                {
                    takeFoundNormal(app, place);
                    return upHeight(app, place) != 0 ? 1u : 0u;
                }
            }
            place.put(kPlaceAcross, place.at(kPlaceAcross) + 1);
        }
        return 0;
    }
    if (way == kMatchStripOn)
    {
        takeNodeEntry(app, place);
        takeStripAcross(app, place);
        const u32 across = place.at(kPlaceAcross);
        if (s(stripsAcross(app, place) - 1) <= s(across))
            return 0;
        place.put(kPlaceStrip, place.at(kPlaceStrip) + kStripSize);
        place.put(kPlaceAcross, place.at(kPlaceAcross) + 1);
        stepQuadForward(app, place);
        if (!onRoadPolygon(app, place))
            return 0;
        takeFoundNormal(app, place);
        return upHeight(app, place) != 0 ? 1u : 0u;
    }
    if (way == kMatchStripBack)
    {
        takeNodeEntry(app, place);
        place.put(kPlaceStrip, at(app, place.at(kPlaceBlock) + kBlockStrips) + stripIndex(app, place) * kStripSize);
        takeQuadVertices(app, place);
        if (s(place.at(kPlaceAcross)) <= 0)
            return 0;
        const u32 strip = place.at(kPlaceStrip) - kStripSize;
        const u32 across = place.at(kPlaceAcross) - 1;
        place.put(kPlaceStrip, strip);
        place.put(kPlaceAcross, across);
        stepQuadForward(app, place);
        if (!onRoadPolygon(app, place))
            return 0;
        takeFoundNormal(app, place);
        return upHeight(app, place) != 0 ? 1u : 0u;
    }
    return 0;
}

// How far past a side the point may be: -1.5 in 16.16.
constexpr u32 kSideSlack = 0xfffe8000;
// quadEdgeFlags's bits: the two sides, the two ends.
constexpr u32 kPastFirstSide = 1, kPastSecondSide = 2, kPastFirstEnd = 4, kPastSecondEnd = 8;

/* 0x41fd60's: which edges of `other`'s quad (+0x24 on, 16.16) the point is past, for the place on
 * the track `place`: their polygons the same, only their ends' (+0x6c of each, or'd); else also
 * bits 1 and 2 the two sides (within -1.5) and 4 and 8 the ends -- (a.x - b.x) * (z - b.z) less
 * (a.z - b.z) * (x - b.x), fixedProducts -- and to `height` the point's height under the place's
 * quad's middle (its four corners' y's quarter less the point's). */
Edges host::edgesPast(const u32* point, const u32* other, const u32* place, u32* height)
{
    const auto word = [](const u32* words, u32 offset) { return words[offset / 4]; };
    u32 flags = word(place, kPlaceEnd) | word(other, kPlaceEnd);
    if (word(place, kPlacePolygon) == word(other, kPlacePolygon))
        return {flags, word(place, kPlacePolygon)};
    const u32* const quad = other + kPlaceFixed / 4;
    const auto past = [&](u32 a, u32 b) {
        const u32 first = fixedProduct(word(quad, a) - word(quad, b), point[2] - word(quad, b + 8));
        const u32 second = fixedProduct(point[0] - word(quad, b), word(quad, a + 8) - word(quad, b + 8));
        return first - second;
    };
    if (s(past(0xc, 0x18)) >= s(kSideSlack))
        flags |= kPastFirstSide;
    if (s(past(0x24, 0)) >= s(kSideSlack))
        flags |= kPastSecondSide;
    if (s(past(0, 0xc)) >= 0)
        flags |= kPastFirstEnd;
    if (s(past(0x18, 0x24)) >= 0)
        flags |= kPastSecondEnd;
    const u32* const corners = place + kPlaceFixed / 4;
    const u32 firstTwo = word(corners, 4) + word(corners, 0x10);
    const u32 sum = word(corners, 0x28) + (word(corners, 0x1c) + firstTwo);
    *height = u32(s(sum) >> 2) - point[1];
    return {flags, firstTwo};
}

/* 0x41ff10's: the items of the place on the track's block. */
u32 itemCount(App* app, u32 place)
{
    return at(app, at(app, place + kPlaceBlock) + kBlockItemCount);
}

// An item's size (a word at 0xc) and its kind (0x13's low nibble): halved, doubled.
constexpr u32 kItemSizeWord = 0xc, kItemKind = 0x13;
constexpr u8 kItemHalved = 1, kItemDoubled = 2;

/* 0x41ff20's: the item `index` of the place on the track's block (20 bytes each): its first 12
 * bytes to `to`, its size's word to `size` -- halved where its kind is 1, doubled where it is 2.
 * The place, `to` and `size` where the caller holds them.  False past the items. */
bool host::takeItem(App* app, const u32* place, u32 index, u32* to, u16* size)
{
    const u32 block = place[kPlaceBlock / 4];
    if (s(index) >= s(at(app, block + kBlockItemCount)))
        return false;
    const u32 items = at(app, block + kBlockItems);
    const u32 item = items + index * kItemSize;
    for (u32 k = 0; k < 3; ++k)
        to[k] = at(app, item + 4 * k);
    u16 word = half(app, item + kItemSizeWord);
    *size = word;
    if ((byte(app, item + kItemKind) & 0xf) == kItemHalved)
    {
        word = u16(nfs::s16(word) >> 1);
        *size = word;
    }
    if ((byte(app, item + kItemKind) & 0xf) == kItemDoubled)
        *size = u16(*size * 2);
    return true;
}

/* 0x41ffa0's: the lanes' span and shift, for lanePosition. */
void setLanes(App* app, u32 span, u32 shift)
{
    put(app, kLaneSpan, span);
    put(app, kLaneShift, shift);
}

/* 0x41ffd0's: a place in a lane, to `out` (16.16), from the place on the track: the node half the
 * lanes' span (0x5dd930, halved towards 0) on from its node, then back to a multiple of the span
 * (the code's signed remainder), round the track's ends; that node's place moved out to its side
 * by its width -- right (the nibble at 0x13 by the byte at 0x1b << 15, along the vector at 0x18)
 * or left (the nibble at 0x13's top by the byte at 0x17) -- in 16.16 products, and along its
 * vector at 0x10 by the shift (0x5dd934), plain products.  The lane's node. */
u32 lanePlace(App* app, const u32* place, u32* out, u32 right)
{
    const u32 span = at(app, kLaneSpan), count = at(app, kNodeCount);
    const u32 half = u32(s(span - u32(s(span) >> 31)) >> 1);
    u32 ahead = half + place[kPlaceNode / 4];
    if (s(half) >= 0)
    {
        if (s(ahead) >= s(at(app, kNodeCount)))
            ahead -= at(app, kNodeCount);
    }
    else if (s(ahead) < 0)
        ahead += at(app, kNodeCount);
    const u32 back = remainderOf(0u - ahead, span);
    u32 lane = ahead + back;
    if (s(back) >= 0)
    {
        if (s(lane) >= s(count))
            lane -= count;
    }
    else if (s(lane) < 0)
        lane += at(app, kNodeCount);
    const auto node = [&] { return at(app, kNodes) + lane * kNodeSize; };
    u32 position[3];
    for (u32 k = 0; k < 3; ++k)
        position[k] = at(app, node() + 4 * k);
    for (u32 k = 0; k < 3; ++k)
    {
        const u32 axis = nodeAxis(app, node(), kNodeSide, k);
        const u8 widths = byte(app, node() + kNodeWidths);
        if (right != 0)
            position[k] += fixedProduct((widths & 0xf) * (u32(byte(app, node() + kNodeRightWidth)) << 15), axis);
        else
            position[k] -= fixedProduct((u32(byte(app, node() + kNodeLeftWidth)) << 15) * (widths >> 4), axis);
    }
    const u32 shift = at(app, kLaneShift);
    u32 step[3];
    for (u32 k = 0; k < 3; ++k)
        step[k] = nodeAxis(app, node(), kNodeUp, k) * shift;
    for (u32 k = 0; k < 3; ++k)
        out[k] = position[k] + step[k];
    return lane;
}

/* 0x420230's: the frame of the place on the track, to `axes` (nine words: the side, the up and the
 * ahead vectors, the side the up's cross the ahead's in 16.16 products) -- on a strip and on the
 * road (not off an end): the up and the ahead its normal's words doubled where it was found on
 * the quad (+0x64 2), else the node's bytes << 9; off the strip all nine the node's -- and its
 * quad's first corner (or the node's place, off the strip) copied to `corner`.  What the code
 * leaves in edx: the last product's high word, or the node's offset off the strip. */
u32 takeFrame(App* app, u32 place, u32 axes, u32 corner)
{
    return host::takeFrame(app, &app->getMemory<u32>(place), &app->getMemory<u32>(axes), &app->getMemory<u32>(corner));
}

/* takeFrame with the place, the axes and the corner where the caller holds them. */
u32 host::takeFrame(App* app, const u32* place, u32* axes, u32* corner)
{
    const auto field = [&](u32 offset) { return place[offset / 4]; };
    const u32 found = field(kPlaceFound) == kFoundQuad ? 1 : 0;
    const auto node = [&] { return at(app, kNodes) + field(kPlaceNode) * kNodeSize; };
    const u32* from;
    u32 left;
    if (field(kPlaceStrip) != 0 && field(kPlaceEnd) == 0)
    {
        // The up (+0xc) and the ahead (+0x18): the normal's six words, or the node's bytes.
        static constexpr u32 kNodeBytes[6] = {kNodeUp, kNodeUp + 1, kNodeUp + 2, kNodeAhead, kNodeAhead + 1,
                                                kNodeAhead + 2};
        for (u32 k = 0; k < 6; ++k)
        {
            const bool normal = found != 0 && field(kPlaceStrip) != 0;
            const u32 word = normal ? stripWord(app, field(kPlaceNormal), k) * 2
                                      : signedByte(app, node() + kNodeBytes[k]) << 9;
            axes[3 + k] = word;
        }
        const auto axis = [&](u32 k) { return axes[k]; };
        axes[0] = fixedProduct(axis(4), axis(8)) - fixedProduct(axis(5), axis(7));
        axes[1] = fixedProduct(axis(5), axis(6)) - fixedProduct(axis(3), axis(8));
        axes[2] = fixedProduct(axis(3), axis(7)) - fixedProduct(axis(4), axis(6));
        left = fixedHigh(axis(4), axis(6));
        from = place + kPlaceFixed / 4;
    }
    else
    {
        // The side, the up and the ahead: the node's bytes at 0x18, 0x10 and 0x14 on.
        static constexpr u32 kNodeBytes[9] = {kNodeSide, kNodeSide + 1, kNodeSide + 2, kNodeUp, kNodeUp + 1,
                                                kNodeUp + 2, kNodeAhead, kNodeAhead + 1, kNodeAhead + 2};
        const u32 nodes = at(app, kNodes);
        for (u32 k = 0; k < 9; ++k)
            axes[k] = signedByte(app, nodes + field(kPlaceNode) * kNodeSize + kNodeBytes[k]) << 9;
        left = field(kPlaceNode) * kNodeSize;
        from = &app->getMemory<u32>(nodes + left);
    }
    u32 kept[3];
    for (u32 k = 0; k < 3; ++k)
        kept[k] = from[k];
    for (u32 k = 0; k < 3; ++k)
        corner[k] = kept[k];
    return left;
}

namespace
{

/* 0x4969c0 (stdcall, six words: the corner's three, the point's three, the corner's first lowest):
 * the height of the surface at the point by the frame's axes (nine words), all three where the
 * caller holds them (simcameras's trackPointOnPlane, which reads the axes and writes only its six words). */
u32 surfaceHeight(const u32* axes, const u32* corner, const u32* point)
{
    u32 words[6] = {corner[0], corner[1], corner[2], point[0], point[1], point[2]};
    return frontend::simcameras::host::trackPointOnPlane(axes, words);
}

}  // namespace

/* 0x420650's: the point (16.16) put on the track near node `node`: a place on the track made
 * afresh (zeroed, resetPlace, the point at its +4), brought there (bringPlace, followed or not), its
 * frame taken (takeFrame: its axes and a corner), and the height of the surface there (0x4969c0) to
 * the point's y; the point copied to the place's +4 again and the place (0x78 bytes) to `out`.  The
 * place, the axes and the corner are the code's locals. */
namespace host
{

void placeAt(App* app, u32* point, u32 followed, u32 node, u32* out)
{
    u32 words[kPlaceSize / 4] = {};
    const Place place{words, 0};
    resetPlace(app, node, place);
    for (u32 k = 0; k < 3; ++k)
        place.put(kPlacePoint + 4 * k, point[k]);
    bringPlaceTo(app, point, place, followed);
    u32 axes[9], corner[3];
    takeFrame(app, words, axes, corner);
    point[1] = surfaceHeight(axes, corner, point);
    for (u32 k = 0; k < 3; ++k)
        place.put(kPlacePoint + 4 * k, point[k]);
    for (u32 k = 0; k < kPlaceSize / 4; ++k)
        out[k] = words[k];
}

}  // namespace host

void placeAt(App* app, u32 point, u32 followed, u32 node, u32 out)
{
    host::placeAt(app, arenaPoint(app, point), followed, node, &app->getMemory<u32>(out));
}

/* 0x4205a0's: the place (three floats) snapped to the road: made 16.16 (* 65536, fistp's
 * rounding), put on the track (placeAt), and its place there written back as floats; the place on
 * the track (0x78 bytes) copied to `out`.  The fixed point and the place on the track are the
 * code's locals. */
void host::snapPlace(App* app, float* place, u32* out, u32 followed, u32 node)
{
    u32 fixed[3], found[kPlaceSize / 4];
    for (u32 k = 0; k < 3; ++k)
        fixed[k] = u32(fp::toInteger<s32>(fp::mul(Float(place[k]), Float(kFixedToo))));
    host::placeAt(app, fixed, followed, node, found);
    const Float unfixed = Float(kUnfixedThree);
    place[0] = float(fp::mul(Float(s32(fixed[0])), unfixed));
    place[1] = float(fp::mul(Float(s32(fixed[1])), unfixed));
    place[2] = float(fp::mul(unfixed, Float(s32(fixed[2]))));
    for (u32 k = 0; k < kPlaceSize / 4; ++k)
        out[k] = found[k];
}

void snapPlace(App* app, u32 place, u32 out, u32 followed, u32 node)
{
    host::snapPlace(app, &app->getMemory<float>(place), &app->getMemory<u32>(out), followed, node);
}

// The light where there is no quad: grey, opaque.
constexpr u32 kNoColour = 0xff7f7f7f;

/* 0x4206f0's: the light where the place on the track is (followed, and on a strip): its quad's
 * four vertices' colours (its block's +0x74, by the strip's words) averaged byte by byte, the
 * sums shifted and masked as the code does, opaque; else grey. */
u32 placeColour(App* app, u32 place, u32 followed)
{
    return host::placeColour(app, &app->getMemory<u32>(place), followed);
}

/* placeColour with the place where the caller holds it. */
u32 host::placeColour(App* app, const u32* place, u32 followed)
{
    if (followed == 0 || place[kPlaceStrip / 4] == 0)
        return kNoColour;
    const u32 colours = at(app, place[kPlaceBlock / 4] + kBlockColours);
    const u32 strip = place[kPlaceStrip / 4];
    u32 corner[4];
    for (u32 k = 0; k < 4; ++k)
        corner[k] = at(app, colours + stripWord(app, strip, k) * 4);
    const auto average = [&](u32 mask) {
        const u32 sum = (corner[0] & mask) + (corner[1] & mask) + (corner[2] & mask) + (corner[3] & mask);
        return u32(s(sum) >> 2) & mask;
    };
    return 0xff000000 | average(0xff0000) | average(0xff00) | average(0xff);
}

// What the surface is taken as without a polygon.
constexpr u32 kNoSurface = 1;

/* 0x4207e0's: the kind of the polygon the place on the track is on, or 1 without one; followed
 * and on no strip, +0x74 -1 and 1. */
u32 placeSurface(App* app, u32 place, u32 followed)
{
    return host::placeSurface(app, &app->getMemory<u32>(place), followed);
}

/* placeSurface with the place where the caller holds it. */
u32 host::placeSurface(App* app, u32* place, u32 followed)
{
    if (followed != 0 && place[kPlaceStrip / 4] == 0)
    {
        place[kPlaceFollowed / 4] = 0xffffffff;
        return kNoSurface;
    }
    const u32 polygon = place[kPlacePolygon / 4];
    return polygon != 0 ? byte(app, polygon + kPolygonKind) : kNoSurface;
}

// The special grounds groundUnder finds.
constexpr u32 kGroundNone = 0, kGroundFirst = 0x10, kGroundSecond = 0x11, kGroundThird = 0x12;

/* 0x420840's: what is under a car at node `node` across lane `lane`, by the track ([0x6fd4ac], the
 * targets of nfs3.exe's table at 0x420814): the nodes of each track's special ground -- 0x10, 0x11
 * or 0x12 -- or 0. */
u32 groundUnder(App* app, s32 node, s32 lane)
{
    const u32 track = gameSettings(app).track;
    // node in (from, to), as the code's cmp eax, from; jle; cmp eax, to; jl.
    const auto in = [&](s32 from, s32 to) { return node > from && node < to; };
    switch (track <= 8 ? track : 1)
    {
    case 0:  // 0x42085d
    {
        if (in(0x25a, 0x260))
            return kGroundFirst;
        bool found = false;
        if (lane == 2)
            found = in(0x21d, 0x227);
        else if (lane == 3)
            found = in(0x215, 0x21e) || in(0x234, 0x238);
        else if (lane == 5)
        {
            if (in(0x22d, 0x235))
                return kGroundSecond;
        }
        else if (lane == 6)
            found = in(0x22d, 0x235);
        else if (lane == 7)
            found = in(0x1f1, 0x1f8) || in(0x212, 0x216);
        else if (lane == 8)
            found = in(0x1f7, 0x209) || in(0x20f, 0x213);
        if (!found && lane <= 4)
        {
            found = in(0x1f2, 0x209) || in(0x20f, 0x216) || in(0x237, 0x240);
            if (!found && lane <= 3)
            {
                found = in(0x212, 0x22c);
                if (!found && lane <= 2)
                    found = in(0x208, 0x210);
            }
        }
        if (!found && lane >= 5)
        {
            found = in(0x21d, 0x227);
            if (!found && lane >= 6)
            {
                found = in(0x208, 0x210) || in(0x215, 0x21e) || in(0x226, 0x22c) || in(0x234, 0x238);
                if (!found && lane >= 7)
                {
                    found = in(0x22b, 0x22e) || in(0x237, 0x240);
                    if (!found && lane >= 9)
                        found = in(0x22d, 0x235);
                }
            }
        }
        return found ? kGroundThird : kGroundNone;
    }
    case 2:  // 0x420a83
        if (lane == 4 && (in(0x3cd, 0x3d7) || in(0x3b7, 0x3c1) || in(0x40b, 0x417)))
            return kGroundSecond;
        return kGroundNone;
    case 3:  // 0x420acc
        if (lane == 3)
            return node == 0x557 || node == 0x556 || node == 0x553 || node == 0x554 ? kGroundSecond : kGroundNone;
        return in(0x41a, 0x42c) ? kGroundThird : kGroundNone;
    case 6:  // 0x420b16
        if (lane == 4 && (in(0x424, 0x42e) || in(0x43a, 0x444) || in(0x478, 0x484)))
            return kGroundSecond;
        return kGroundNone;
    case 7:  // 0x420b5c
        return lane == 3 && (node == 0x643 || node == 0x644) ? kGroundSecond : kGroundNone;
    case 8:  // 0x420b80
        if (node > 0x3c3 || node < 0xd6)
            return kGroundFirst;
        if (lane > 7 && lane < 0xb && in(0x305, 0x35b))
            return kGroundThird;
        if (lane == 2 && in(0x2a4, 0x2e1))
            return kGroundSecond;
        if ((lane == 9 || lane == 0xb) && in(0x364, 0x37d))
            return kGroundSecond;
        return kGroundNone;
    default:  // 1, 4, 5 (0x420bde) and past the table
        return kGroundNone;
    }
}

namespace
{

/* The node's tunnel kind from its nibbles: the low one asked first (else the high one) or the
 * other way round; 1 for a tunnel, else 0. */
u32 tunnelBy(u8 nibbles, bool lowFirst)
{
    const u8 low = nibbles & 0xf, high = u8(nibbles >> 4) & 0xf;
    const u8 asked = lowFirst ? (low != 0 ? low : high) : (high != 0 ? high : low);
    return asked == kTunnel ? 1 : 0;
}

/* carstate::cameraNode (0x4217e0): car `index`'s node. */
u32 carNode(App* app, u32 index)
{
    const u32 node = carstate::nodeOfCamera(app, index);
    return node;
}

}  // namespace

/* 0x420bf0's: whether the place (three floats, where the caller holds them) is in a tunnel by node
 * `node`: the place less the node's (its x, y and z made floats, 0x4e0000), dotted with its side
 * vector (0x4e01f0), picks the side -- 0 below the product (or a NaN) the low nibble is asked
 * first.  The vectors are the code's locals.  1 or 0. */
u32 host::placeInTunnel(App* app, const float* place, u32 node)
{
    const u32 offset = node * kNodeSize;
    const Float unfixed = Float(kUnfixedFour);
    float nodePlace[3], difference[3], side[3];
    for (u32 k = 0; k < 3; ++k)
        nodePlace[k] = float(fp::mul(i32(app, at(app, kNodes) + offset + 4 * k), unfixed));
    vertices::vec::offset<false>(1, place, nodePlace, difference);
    for (u32 k = 0; k < 3; ++k)
        side[k] = float(fp::mul(Float(s(nodeAxis(app, at(app, kNodes) + offset, kNodeSide, k))), unfixed));
    const Float dot = Float(vertices::vec::dot(side, difference));
    const bool rightOf = (fp::compare(0.0, dot) & kBelow) != 0;
    return tunnelBy(byte(app, at(app, kNodes) + offset + kNodeTunnel), rightOf);
}

/* placeInTunnel of the place at `place` in the arena. */
u32 placeInTunnel(App* app, u32 place, u32 node)
{
    const u32 tunnel = host::placeInTunnel(app, &app->getMemory<float>(place), node);
    return tunnel;
}

// A car's index, its place and heading (floats), and how far round the node to look.
constexpr u32 kCarIndex = 4, kCarPlace = 8, kCarHeading = 0x2c;
constexpr u32 kLookNodes = 2;

/* 0x420d60's: whether the car is in a tunnel two nodes on (or back) from its node (0x4217e0): its
 * place and heading (floats) made 16.16 (each * 65536, fistp's rounding); the place less its
 * node's, dotted with the node's side vector in 16.16 products, picks which nibble is asked first
 * (the low one where it is above 0); the heading along the node's ahead vector (the track
 * reversed at 0x6fd4c0 turning it) picks two on or two back.  The code keeps a flag at 0 that
 * would look back too: never set, it is left out.  1 or 0. */
u32 carInTunnel(App* app, u32 car)
{
    const u32 found = carNode(app, at(app, car + kCarIndex));

    const u32 node = found;
    const auto fixed = [&](u32 field) {
        return u32(fp::toInteger<s32>(fp::mul(f32(app, car + field), f64(app, kFixedThree))));
    };
    u32 place[3], heading[3];
    for (u32 k = 0; k < 3; ++k)
        place[k] = fixed(kCarPlace + 4 * k);
    for (u32 k = 0; k < 3; ++k)
        heading[k] = fixed(kCarHeading + 4 * k);
    const u32 offset = node * kNodeSize;
    const auto nodeAt = [&] { return at(app, kNodes) + offset; };
    u32 difference[3];
    for (u32 k = 0; k < 3; ++k)
        difference[k] = place[k] - at(app, nodeAt() + 4 * k);
    u32 axis[3];
    for (u32 k = 0; k < 3; ++k)
        axis[k] = nodeAxis(app, nodeAt(), kNodeSide, k);
    const u32 across = fixedProduct(axis[0], difference[0]) + fixedProduct(axis[1], difference[1])
                        + fixedProduct(axis[2], difference[2]);
    u32 along = 0;
    for (u32 k = 0; k < 3; ++k)
        along += fixedProduct(heading[k], signedByte(app, nodeAt() + kNodeAhead + k));
    const bool reversed = gameSettings(app).backwards != 0;
    const bool back = (!reversed && s(along) < 0) || (reversed && s(along) > 0);
    u32 looked;
    if (!back)
    {
        looked = node + kLookNodes;
        if (s(looked) >= s(at(app, kNodeCount)))
            looked -= at(app, kNodeCount);
    }
    else
    {
        looked = node - kLookNodes;
        if (s(looked) < 0)
            looked += at(app, kNodeCount);
    }
    return tunnelBy(byte(app, at(app, kNodes) + looked * kNodeSize + kNodeTunnel), s(across) > 0);
}

// A car's node (a dword).
constexpr u32 kCarTrackNode = 0x1c;
// A node's entry's kind, the byte at 3.
constexpr u32 kEntryKind = 3;

/* 0x4211c0's: the kind of the track at the car's node -- the byte at 3 of its entry in its block.
 * The code works out the sum of the car's speeds' sizes (+0xa4, +0xac) * 65536, fistp's it to its
 * stack and drops it: the nodes ahead it counts are 0 (negated for a car going backwards, still 0),
 * so the node is the car's own, wrapped at the track's end.  Nothing of that sum is seen, so it is
 * not worked out here. */
u32 carTrackKind(App* app, u32 car)
{
    u32 node = at(app, car + kCarTrackNode);
    if (s(node) >= s(at(app, kNodeCount)))
        node -= at(app, kNodeCount);
    const u32 block = kBlocks + blockOffset(node);
    const u32 entries = at(app, block + kBlockEntries);
    return byte(app, entries + (node - at(app, block + kBlockFirstNode)) * kEntrySize + kEntryKind);
}

/* The typed cores the game's other code calls (native_trackdata.h), under the game's addresses. */
u32 host::laneNodePlaced(App* app, const u32* place, u32* out, u32 right)
{
    return lanePlace(app, place, out, right);
}

u32 carAgainstTrack(App* app, u32 car)
{
    return carInTunnel(app, car);
}

u32 trackKindUnderCar(App* app, u32 car)
{
    return carTrackKind(app, car);
}

}  // namespace trackdata
}  // namespace nfs3hp
