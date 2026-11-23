#include "game_settings.h"
#include "native_load_saves.h"
#include "port_view.h"
#include "port_draw2d.h"
#include "port_fields.h"
#include "port_text.h"
#include "native_collide.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend_glue.h"
#include "native_frontend_loop.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_view.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_graphics.h"
#include "native_vertices.h"
#include "crt.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include "native_arena.h"

/* The pan-and-zoom view, rewritten (port.h says how; port_view.h says what
 * it holds).  The arithmetic is double, rounded to a float where the game
 * stores a float -- no x87 stack.  Each function is a typed core; the menus'
 * widget handlers keep a thunk under the game's name. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{
namespace port
{
namespace view
{

namespace
{

using nfs::Float;

/* ---- The game's variables ---- */

constexpr Var<float> kPanBase{0x55a438};

// The view's pan: whether it is up, where it is panned to (floats), and the
// constants its keys use (a double: how much a zoom step adds; a float: how far
// the pan may go before it is put back to the edge).
constexpr Var<u32> kPanActive{0x678950};
constexpr Var<float> kPanX{0x678954};
constexpr Var<float> kPanY{0x678958};
constexpr Var<double> kZoomStep{0x53ab6c};
constexpr Var<float> kPanLimit{0x53ab74};
constexpr Var<u32> kMapX{0x55a43c}, kMapY{0x55a440};      // the map's offset, integers
constexpr Var<u32> kDragging{0x67894c};                   // 1 while the mouse drags the map
constexpr Var<u32> kDragMouseX{0x678948}, kDragMouseY{0x678944};
constexpr Var<u32> kMouseX{0x55e5e4}, kMouseY{0x55e5e8};
constexpr u32 kTranslucency = 0x7a3a58;                   // bit 1: no fades
constexpr u32 kPanEdgeLow = 0xc1200000;   // -10.0f
constexpr u32 kPanEdgeHigh = 0x41200000;  // 10.0f

// What the view's keys take: the arrows pan by 2.0, the space bar zooms.
constexpr u32 kKeyLeft = 0x4b00, kKeyRight = 0x4d00, kKeySpace = 0x20;
constexpr u32 kEnter = 0xd;

// The popup over the race's results: whether any is to be drawn, how many
// metrics an entry holds and where they are in it, and the fields of the
// record whose box it is (all words but the rows' and the first's, which are
// the high halves of dwords).
constexpr u32 kMetricValues = 0x298;               // an entry's floats
constexpr u32 kEntryKind = 0x2c4;
constexpr u32 kEntryNone = 4;
constexpr u32 kBoxLeft = 0x8, kBoxPartA = 0x3c, kBoxPartB = 0x3e, kBoxPartC = 0x40, kBoxWidth = 0x42;
constexpr u32 kBoxStep = 0x44, kBoxRows = 0x46, kBoxFirst = 0x84, kBoxTop = 0x8a;

// What it calls.
constexpr u32 kFormat = 0x53aeb4;                  // a metric's number
constexpr u32 kFont = 0x12;
constexpr u32 kBestColour = 0xffff0000, kOtherColour = 0xff007fff, kTitleColour = 0xffe440;
constexpr u32 kTitleLine = 5;                      // the language's line for the title
constexpr u32 kAlignTitle = 5, kAlignValue = 4, kAlignNumber = 3;

float bitsToFloat(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* ---- 0x4646e0, 0x469580, 0x46b030, 0x46ca70 ---- */

}  // namespace

/* The pan's base: the float given, plus one, kept as a float. */
void storedIncremented(App* app, float value)
{
    kPanBase.set(app, float(double(value) + 1.0));
}

namespace
{

/* ---- 0x4651e0 ---- */

/* The view's keys for the item `item`, `keyWord` the key: the left and right arrows pan the view
 * by 2.0, the space bar zooms it by a step, in the direction its pan is on; whatever the pan comes to is kept
 * to a limit (past it, to the edge of -10.0 or 10.0).  Only while the menu's item is shown and the view is
 * up.  Gives 2 for a key it took, else 0. */
u32 keyPan(App* app, u32 item, u32 keyWord)
{
    u32 shown;
    {
        shown = u32(frontend::loop::shownNow(app, item));
    }
    const u32 key = keyWord & 0xffff;
    u32 answer = 0;  // 2 for a key taken
    if (shown == 0 || kPanActive(app) == 0)
        return u32(0);
    float dx = 0.0f;  // the pan's step in both axes
    const float dy = 0.0f;
    if (key == kKeyLeft)
    {
        dx = 2.0f;
        answer = 2;
    }
    if (key == kKeyRight)
    {
        dx = -2.0f;
        answer = 2;
    }
    if (key == kKeySpace)
    {
        answer = 2;
        const double step = double(dx);
        if (0.0 > double(kPanX(app)))
            dx = float(step + step * kZoomStep(app));
        else
            dx = float(-step * kZoomStep(app) + step);
    }
    kPanX.set(app, float(double(kPanX(app)) + double(dx)));
    kPanY.set(app, float(double(kPanY(app)) + double(dy)));
    const float x = kPanX(app);
    const float magnitude = 0.0 >= double(x) ? -x : x;
    if (double(magnitude) > double(kPanLimit(app)))
    {
        const u32 edge = 0.0 > double(kPanX(app)) ? kPanEdgeLow : kPanEdgeHigh;
        kPanX.set(app, bitsToFloat(edge));
    }
    return answer;
}

/* ---- 0x474db0 ---- */

/* The mesh the large glyphs are made into: for a face (entry `face` of the
 * triangle list, three vertex numbers) and an edge of it (entries a and b of
 * the three), when the edge is still marked in the adjacency grid (width W: the
 * flag of the edge a-b at [a + W*b], and b-a at [b + W*a]), both marks are
 * cleared and two triangles are put on the list from its end -- the counter at
 * `counter` counts down: the edge with the vertex d of the face `more + face`,
 * then the other way round, with c -- with the normal of each (the cross
 * product of its two edges from its first vertex, each normalized) put in the
 * normals' list at the same number. */
void edgeTrianglesAt(App* app, u32 edgeA, u32 edgeB, u32 edgeC, u32 edgeD, const u32* words, u32* counter)
{
    const uint8_t a = uint8_t(edgeA), b = uint8_t(edgeB), c = uint8_t(edgeC), d = uint8_t(edgeD);
    const u32 flags = words[0], triangles = words[1], vertices = words[2], normals = words[3];
    const u32 width = words[4], more = words[5], face = words[6];
    const auto byteAt = [&](u32 at) -> u32 { return app->getMemory<uint8_t>(at); };
    const auto setByte = [&](u32 at, u32 value) { app->getMemory<uint8_t>(at) = uint8_t(value); };
    const auto vertex = [&](u32 number) { return vertices + 12 * number; };

    const u32 entry = triangles + 3 * face;
    const u32 vertexB = byteAt(entry + b);
    const u32 vertexAAt = entry + a;
    const u32 vertexA = byteAt(vertexAAt);
    const u32 mark = flags + vertexA + width * vertexB;
    if (app->getMemory<uint8_t>(mark) == 0)
        return;
    setByte(mark, 0);
    setByte(flags + width * vertexA + vertexB, 0);

    // The vectors from a triangle's first vertex to its second and third, each normalized (makeUnitVector,
    // 0x4e01c0); the normal, their cross product normalized into the normals' list (unitCross, 0x4e01a0).
    const auto normalOf = [&](u32 number) {
        const u32 at = triangles + 3 * number;
        const u32 first = vertex(byteAt(at)), second = vertex(byteAt(at + 1)), third = vertex(byteAt(at + 2));
        float toSecond[3], toThird[3];
        for (u32 axis = 0; axis < 3; ++axis)
            toSecond[axis] =
                float(double(load<float>(app, second + 4 * axis)) - double(load<float>(app, first + 4 * axis)));
        for (u32 axis = 0; axis < 3; ++axis)
            toThird[axis] =
                float(double(load<float>(app, third + 4 * axis)) - double(load<float>(app, first + 4 * axis)));
        vertices::vec::unit(toSecond, toSecond);
        vertices::vec::unit(toThird, toThird);
        const u32 out = normals + 12 * *counter;
        float product[3];
        frontend::simcameras::host::cross(toThird, toSecond, product);
        vertices::vec::unit(product, vertices::vec::floats(app, out));
    };

    u32 number = *counter;
    setByte(triangles + 3 * number, byteAt(entry + b));
    setByte(triangles + 3 * number + 1, byteAt(vertexAAt));
    const u32 otherFace = triangles + 3 * (more + face);
    const u32 vertexDAt = otherFace + d;
    setByte(triangles + 3 * number + 2, byteAt(vertexDAt));
    normalOf(number);
    // The second triangle, from the vertex c.
    number = *counter - 1;
    *counter = number;
    setByte(triangles + 3 * number, byteAt(otherFace + c));
    setByte(triangles + 3 * number + 1, byteAt(vertexDAt));
    setByte(triangles + 3 * number + 2, byteAt(vertexAAt));
    normalOf(number);
    *counter = *counter - 1;
}

/* ---- 0x475240 ---- */

constexpr Var<u32> kGlyphResource{0x679010};       // the resource last made or loaded
constexpr u32 kGlyphArena = 0x53b064;              // the memory class it takes its blocks from
constexpr u32 kGlyphCacheName = 0x53b060;          // the cache file's name's format
constexpr Var<float> kGlyphScale{0x53b068};
constexpr u32 kGlyphHeader = 0x2010;               // the resource's header: 255 records of 32 bytes and its bounds

/* The large glyphs' geometry resource for the font named by `name`: from the
 * cache file the font's name makes when there is one (the header's records
 * given their pointers into the bytes after it), else made from the font's own
 * file -- the glyphs in it (each: its vertices as pairs of floats, its
 * triangles as three bytes each) turned into two layers of vertices, the
 * triangles of the front and the back, and between them the quads of the edges
 * that only one triangle has, found in an adjacency grid; the vertices' normals
 * summed over the triangles that share them and normalized -- all in blocks of
 * their own, then copied into one block, put in the cache file and given back.
 * The records' fields (at base + 32 * glyph): +0x10 the vertex count, +0x11 the
 * triangle count, +0x12 and +0x13 the half and the whole of the vertices'
 * layer, +0x14 to +0x1c the bounds, +0x20 the vertices, +0x24 the triangles'
 * normals, +0x28 the vertices' normals, +0x2c the triangles.  The font's name
 * at `name` (eax), `flags` (edx) what the loads and the last reservation are
 * handed; the cache file's name a C++ buffer (the host versions of sprintf, the
 * file's check, its load and its save take it).  Gives the resource. */
u32 glyphResourceOf(App* app, u32 name, u32 flags)
{
    const auto byteAt = [&](u32 at) -> u32 { return app->getMemory<uint8_t>(at); };
    const auto setByte = [&](u32 at, u32 value) { app->getMemory<uint8_t>(at) = uint8_t(value); };
    const auto at32 = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    const auto set32 = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    const auto copy = [&](u32 to, u32 from, u32 count) {
        for (u32 i = 0; i < count; ++i)
            app->getMemory<uint8_t>(to + i) = app->getMemory<uint8_t>(from + i);
    };
    u32 result = 0;

    char cacheName[0x80];
    result = crt::host::sprintf(app, cacheName, kGlyphCacheName, arena::Words{name});
    const bool there = ea::host::fileThere(app, cacheName);
    result = there ? 1 : 0;

    if (result != 0)
    {
        // The baked resource: its records given their pointers into what follows the header.
        result = u32(ea::host::loadWhole(app, cacheName, flags));
        const u32 loaded = result;
        kGlyphResource.set(app, loaded);
        u32 cursor = loaded + kGlyphHeader;
        int32_t glyph = int32_t(byteAt(loaded));
        for (;;)
        {
            const u32 resource = kGlyphResource(app);
            const int32_t end = int32_t(byteAt(resource + 1) + byteAt(resource));
            if (glyph >= end)
                break;
            const u32 record = resource + 0x10 + (u32(glyph) << 5);
            set32(record + 0x10, cursor);
            set32(record + 0x18, cursor + 12 * byteAt(record + 3));
            cursor += 24 * byteAt(record + 3);
            set32(record + 0x1c, cursor);
            cursor += 3 * byteAt(record + 1);
            set32(record + 0x14, cursor);
            ++glyph;
            cursor += 12 * byteAt(record + 1);
        }
        return kGlyphResource(app);
    }

    // Made from the font's own file.
    u32 total = result;                                  // the bytes of the joined block
    u32 highest = 0xc4268000, lowest = 0x44268000;       // the font's bounds in y, floats' bits
    const u32 reserveFlags = (uint8_t(flags) & 0x10) != 0 ? 0 : 0x10;
    result = u32(ea::reserved(app, kGlyphArena, kGlyphHeader, reserveFlags));
    kGlyphResource.set(app, result);
    result = u32(ea::loadWhole(app, name, reserveFlags));
    const u32 source = result;
    u32 resource = kGlyphResource(app);
    setByte(resource, byteAt(source));
    total += kGlyphHeader;
    set32(resource + 4, 0x3f800000);
    u32 cursor = source + 2;
    setByte(resource + 1, byteAt(source + 1));
    u32 glyph = byteAt(source);
    // The last glyph's vertices of both layers: every glyph of this loop sets it first thing, and the loop
    // that reads it (below) runs over the same glyphs, so it never runs without it set.
    u32 both = 0;

    for (;;)
    {
        const int32_t end = int32_t(byteAt(source + 1) + byteAt(source));
        if (end <= int32_t(glyph))
            break;
        const u32 offset = glyph << 5;
        u32 record = kGlyphResource(app) + offset;
        setByte(record + 0x10, byteAt(cursor + 1));
        const u32 faces = byteAt(cursor + 1);            // its triangles
        setByte(record + 0x12, byteAt(cursor));
        const u32 layer = byteAt(cursor);                // a layer's vertices
        setByte(record + 0x13, byteAt(cursor) + byteAt(cursor));
        const u32 wide = (layer + layer) & 0xff;         // the whole layer's vertices
        cursor += 2;
        both = wide;
        if (layer == 0)
        {
            setByte(record + 0x11, 0);
            set32(record + 0x2c, 0);
            set32(record + 0x20, 0);
            ++glyph;
            continue;
        }
        // The vertices of the glyph: a block for both layers, and the bounds.
        const u32 verticesSize = 24 * wide;
        result = u32(ea::reserved(app, kGlyphArena, verticesSize, reserveFlags));
        const u32 vertices = result;
        set32(kGlyphResource(app) + offset + 0x20, vertices);
        total += verticesSize;
        u32 lowY = 0x497423f0, lowX = 0x497423f0, highY = 0xc7c34f80, highX = 0xc7c34f80;
        const u32 upperLayer = vertices + 12 * wide;
        const int32_t width = int32_t(layer);
        for (int32_t v = 0; v < width; ++v)
        {
            const u32 upper = vertices + 12 * (u32(width) + u32(v));
            const u32 lower = vertices + 12 * u32(v);
            app->getMemory<float>(upper) = float(double(load<float>(app, cursor)));
            set32(lower, at32(upper));
            set32(upper + 4, at32(cursor + 4));
            app->getMemory<float>(lower + 4) = float(double(load<float>(app, upper + 4)));
            set32(lower + 8, 0);
            set32(upper + 8, 0x3f800000);
            cursor += 8;
            const double x = double(load<float>(app, lower)), y = double(load<float>(app, lower + 4));
            if (!(x >= double(bitsToFloat(lowX))))
                lowX = at32(lower);
            else if (x > double(bitsToFloat(highX)))
                highX = at32(lower);
            if (!(y >= double(bitsToFloat(lowY))))
                lowY = at32(lower + 4);
            else if (y > double(bitsToFloat(highY)))
                highY = at32(lower + 4);
        }
        resource = kGlyphResource(app);
        record = resource + (glyph << 5);
        set32(record + 0x18, highY);
        app->getMemory<float>(record + 0x14) = float(double(bitsToFloat(highX)) * double(kGlyphScale(app)));
        set32(record + 0x1c, lowY);
        if (double(bitsToFloat(highY)) > double(bitsToFloat(highest)))
            highest = highY;
        if (!(double(bitsToFloat(lowY)) >= double(bitsToFloat(lowest))))
            lowest = lowY;

        // The adjacency grid: which edges are used once.
        const u32 grid_size = layer * layer;
        result = u32(ea::reserved(app, kGlyphArena, grid_size, reserveFlags));
        const u32 grid = result;
        result = crt::memset(app, grid, 0u, grid_size);
        u32 edges = 0;
        u32 walk = cursor;
        const u32 w = layer;
        for (int32_t t = 0; t < int32_t(faces); ++t, walk += 3)
        {
            const u32 corners[3] = {byteAt(walk), byteAt(walk + 1), byteAt(walk + 2)};
            for (int side = 0; side < 3; ++side)
            {
                const u32 from = corners[side], to = corners[(side + 1) % 3];
                // The cell of the edge's reverse, [to * w + from] -- the first side's is
                // [i1 * w + i0], and so on round the triangle -- and the edge's own.
                const u32 cell = grid + to * w + from;
                const u32 own = grid + from * w + to;
                const u32 mark = byteAt(cell);
                if (mark == 0)
                {
                    ++edges;
                    setByte(cell, 1);
                    setByte(own, 2);
                }
                else if (mark == 2)
                {
                    --edges;
                    setByte(cell, 0);
                    setByte(own, 0);
                }
            }
        }
        // The triangles of the glyph: front, back, and the edges' quads.
        const u32 trianglesCount = 2 * (faces + edges);
        result = u32(ea::reserved(app, kGlyphArena, 3 * trianglesCount, reserveFlags));
        const u32 triangles = result;
        result = u32(ea::reserved(app, kGlyphArena, 12 * trianglesCount, reserveFlags));
        const u32 normals = result;
        total += 3 * trianglesCount + 12 * trianglesCount;
        record = kGlyphResource(app) + (glyph << 5);
        set32(record + 0x24, normals);
        set32(record + 0x2c, triangles);
        setByte(record + 0x11, uint8_t(uint8_t(faces) + uint8_t(edges)) * 2);
        u32 counter = trianglesCount - 1;  // the edges' triangles, counted down from the list's end
        for (int32_t t = 0; t < int32_t(faces); ++t)
        {
            const u32 front = triangles + 3 * u32(t);
            setByte(front, byteAt(cursor));
            setByte(front + 1, byteAt(cursor + 1));
            setByte(front + 2, byteAt(cursor + 2));
            const u32 frontNormal = normals + 12 * u32(t);
            set32(frontNormal, 0);
            set32(frontNormal + 4, 0);
            set32(frontNormal + 8, 0xbf800000);
            const uint8_t shift = uint8_t(layer);
            const uint8_t behind = uint8_t(byteAt(front + 2) + shift);
            const u32 back = triangles + 3 * (u32(t) + faces);
            setByte(back, behind);
            setByte(back + 1, uint8_t(byteAt(front + 1) + shift));
            setByte(back + 2, uint8_t(byteAt(front) + shift));
            const u32 backNormal = normals + 12 * (u32(t) + faces);
            set32(backNormal, 0);
            set32(backNormal + 4, 0);
            set32(backNormal + 8, 0x3f800000);
            cursor += 3;
            // The emitter as C++, the registers set as the call sets them; the
            // counter handed by pointer.
            const u32 words[7] = {grid, triangles, vertices, normals, layer, faces, u32(t)};
            const auto emitEdges = [&](u32 edgeA, u32 edgeB, u32 edgeC, u32 edgeD) {
                return edgeTrianglesEmitted(app, edgeA, edgeB, edgeC, edgeD, &words[0], &counter);
            };
            emitEdges(0, 1, 2, 1);
            emitEdges(1, 2, 1, 0);
            emitEdges(2, 0, 0, 2);
        }
        result = u32(ea::purgeBlock(app, grid));
        // The vertices' normals: the sum of the normals of the triangles a vertex is a corner of, made one long
        // (makeUnitVector, 0x4e01c0) into the upper layer's.
        for (int32_t v = 0; v < int32_t(both); ++v)
        {
            float sum[3];
            sum[1] = 0.0f;
            sum[2] = 0.0f;
            sum[0] = 0.0f;
            const u32 count = 2 * (faces + edges);
            for (u32 q = 0; q < count; ++q)
            {
                const u32 triangle = triangles + 3 * q;
                const u32 normal = normals + 12 * q;
                if (u32(v) == byteAt(triangle) || u32(v) == byteAt(triangle + 1) || byteAt(triangle + 2) == u32(v))
                {
                    sum[0] = float(double(sum[0]) + double(load<float>(app, normal)));
                    sum[1] = float(double(sum[1]) + double(load<float>(app, normal + 4)));
                    sum[2] = float(double(sum[2]) + double(load<float>(app, normal + 8)));
                }
            }
            vertices::vec::unit(sum, vertices::vec::floats(app, upperLayer + 12 * u32(v)));
        }
        ++glyph;
    }

    // Done with the font's file; the resource is moved into one block.
    result = u32(ea::purgeBlock(app, source));
    resource = kGlyphResource(app);
    set32(resource + 8, highest);
    set32(resource + 0xc, lowest);
    result = u32(ea::reserved(app, kGlyphArena, total, flags));
    const u32 joined = result;
    copy(joined, resource, kGlyphHeader);
    result = u32(ea::purgeBlock(app, resource));
    kGlyphResource.set(app, joined);
    cursor = joined + kGlyphHeader;
    u32 moved = byteAt(joined);  // the glyph whose blocks are moved
    for (;;)
    {
        resource = kGlyphResource(app);
        const int32_t end = int32_t(byteAt(resource + 1) + byteAt(resource));
        if (end <= int32_t(moved))
            break;
        u32 offset = moved << 5;
        u32 record = resource + offset;
        if (byteAt(record + 0x12) != 0)
        {
            const u32 size = 24 * byteAt(record + 0x13);
            copy(cursor, at32(record + 0x20), size);
            result = u32(ea::purgeBlock(app, at32(resource + offset + 0x20)));
            record = kGlyphResource(app) + offset;
            set32(record + 0x20, cursor);
            set32(record + 0x28, cursor + 12 * both);
            cursor += size;
        }
        offset = moved << 5;
        record = kGlyphResource(app) + offset;
        if (byteAt(record + 0x11) != 0)
        {
            const u32 trianglesSize = 3 * byteAt(record + 0x11);
            copy(cursor, at32(record + 0x2c), trianglesSize);
            result = u32(ea::purgeBlock(app, at32(kGlyphResource(app) + offset + 0x2c)));
            record = kGlyphResource(app) + offset;
            set32(record + 0x2c, cursor);
            cursor += trianglesSize;
            const u32 normalsSize = 12 * byteAt(record + 0x11);
            copy(cursor, at32(record + 0x24), normalsSize);
            result = u32(ea::purgeBlock(app, at32(kGlyphResource(app) + offset + 0x24)));
            set32(kGlyphResource(app) + offset + 0x24, cursor);
            cursor += normalsSize;
        }
        ++moved;
    }
    result = u32(load::host::blockSaved(app, cacheName, kGlyphResource(app), total));
    return kGlyphResource(app);
}

/* ---- 0x4733c0 ---- */

constexpr u32 kFarthest = 0x459c4000;              // float 5000.0: the distance to beat
constexpr u32 kNoColour = 0xff00ff00;

/* The colour of the car of the object `object` (eax) that is nearest to the
 * target (0xRRGGBB in edx), by the length of the difference of the bytes of its
 * first three channels, the last colour left out of the count as the code has
 * it; the four bytes of the one found go to the object (+0x20 to +0x23), or the
 * default green when the car has no colour to choose from.  Each colour's bytes
 * come from port_fields' carColourBytes. */
void nearestColour(App* app, u32 object, u32 target)
{
    // The object is a cast entry, named in the settings block.
    const u32 car = placeAt<u32>(app, object + 0x14);

    const u32 count = u32(port::fields::colourCount(app, car));
    // The code goes on with ebx, ecx and edx as the call keeps them: the target (edx as it came in), 0 and 5000.0.
    u32 nearest = 0;              // the index of the nearest so far
    u32 nearestBits = kFarthest;  // its distance, a float's bits
    const int32_t lastIndex = int32_t(count - 1);
    if (!(lastIndex > 0))
    {
        placeAt<u32>(app, object + 0x20) = kNoColour;
        return;
    }
    const double red = float(double((target >> 16) & 0xff));
    const double blue = float(double(target & 0xff));
    const double green = float(double((target >> 8) & 0xff));
    // The colour's four bytes: the first channel, the second, the third, the fourth (kept from the last colour
    // taken where a colour gives none).
    std::uint8_t bytes[4] = {};
    for (int32_t index = 0; index < lastIndex; ++index)
    {
        port::fields::carColourBytes(app, car, index, 0, bytes);
        const u32 first = bytes[0];
        const u32 second = bytes[1];
        const u32 third = bytes[2];
        float difference[3];
        difference[0] = float(red - double(first));
        difference[1] = float(green - double(second));
        difference[2] = float(blue - double(third));
        // Its length (vectorLength, 0x4e06a0).
        const double distance = vertices::vec::length(difference);
        const float stored = float(distance);
        if (!(distance >= double(bitsToFloat(nearestBits))))
        {
            nearest = u32(index);
            std::memcpy(&nearestBits, &stored, sizeof nearestBits);
        }
    }
    std::uint8_t chosen[4];
    if (port::fields::carColourBytes(app, car, int32_t(nearest), 0, chosen) == 0)
        std::memcpy(placeOf(app, object + 0x20), chosen, 4);
}

/* ---- 0x464840 ---- */

constexpr Var<float> kGridWidthScale{0x53ab1c};      // times the box's width, the zoom: the grid's scale
constexpr Var<double> kGridDepth{0x53ab24};          // added to the far corners' depth
constexpr Var<double> kGridStep{0x53ab2c};           // a tile's side in texture coordinates
constexpr Var<double> kGridLimit{0x53ab34};          // how far a tile's texture runs before it is cut
constexpr u32 kGridFloor = 0x47493277;             // float: the ground's squared radius
constexpr u32 kGridDistance = 0x4362f34a;          // float: the view's distance
constexpr u32 kGridOne = 0x3f800000, kGridJustUnderOne = 0x3f7f8000;
constexpr u32 kVertex = 0x55a444, kVertexSize = 0x20, kVertexOutcode = 0x14;   // four, at 0x20 each
constexpr u32 kTileTexture = 0x678960, kTileTextureStride = 44;
constexpr Var<int32_t> kClipNearZ{0x7d34f8}, kClipMinX{0x7d34fc}, kClipMaxY{0x7d3500}, kClipMinY{0x7d3504},
    kClipMaxX{0x7d350c};
constexpr u32 kRenderTextureState = 0x2c2, kRenderTile = 1;

/* Half, towards zero, as the code halves a 32-bit integer. */
int32_t halved(int32_t value)
{
    return (value - (value >> 31)) >> 1;
}

/* A vertex's clip outcode: 0x10 behind the near plane, else the bits of the
 * sides it is out of (1 left, 2 right, 8 above, 4 below), read as the code
 * does, on the bits of the floats as signed integers. */
uint8_t outcodeOf(App* app, u32 vertex)
{
    const u32 z = app->getMemory<u32>(vertex + 0xc);
    if ((z & 0x80000000) != 0 || int32_t(z) >= kClipNearZ(app))
        return 0x10;
    uint8_t bits = 0;
    const u32 y = app->getMemory<u32>(vertex + 4);
    if ((y & 0x80000000) != 0 || int32_t(y) < kClipMinY(app))
        bits |= 8;
    else if (int32_t(y) > kClipMaxY(app))
        bits |= 4;
    const u32 x = app->getMemory<u32>(vertex);
    if ((x & 0x80000000) != 0 || int32_t(x) < kClipMinX(app))
        bits |= 1;
    else if (int32_t(x) > kClipMaxX(app))
        bits |= 2;
    return bits;
}

/* The square root the game gives for a float: simviews's squareRootOf, which leaves every register as it
 * was. */
void rootOf(App* app, float value, float& root)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    root = float(frontend::simviews::squareRootOf(app, bits));
}

/* The ground's grid in a box (x, y, w, h) of the screen: tiles of 16 by 16,
 * five columns of textures wide, from the map's offset (*mapX, *mapY, kept to
 * what the box shows) and the zoom (*scale, at least 1.0), each tile's corners
 * put in perspective by the roots of the ground's radius round them, clipped
 * (outcodes) and drawn.  Each value the code stores as a float is rounded to
 * one as it does; the screen's viewport is kept to be put back (port_text's
 * viewport, into C++ variables). */
void drawGridAt(App* app, u32 x, u32 y, u32 w, u32 h, u32 mapX, u32 mapY, u32 scale)
{
    const auto vertexAt = [](int index) { return kVertex + kVertexSize * u32(index); };
    const auto put = [&](u32 at, double value) -> float {
        const float stored = float(value);
        app->getMemory<float>(at) = stored;
        return stored;
    };

    const int32_t halfRange = halved(0x100 - int32_t(h));
    const double centreX = float(double(int32_t(x) + halved(int32_t(w))));
    const double centreY = float(double(halved(int32_t(h)) + int32_t(y)));
    // The viewport's left, top, width and height.
    int32_t viewLeft, viewTop, viewWidth, viewHeight;
    text::host::viewport(app, viewLeft, viewTop, viewWidth, viewHeight);
    graphics::clipSet(app, x, y, w, h);
    // The zoom, at least 1.0; the box's width times it, times the box's constant.
    if (1.0 > double(app->getMemory<float>(scale)))
        app->getMemory<u32>(scale) = kGridOne;
    const u32 scaleBits = app->getMemory<u32>(scale);
    const double zoom = float(double(int32_t(w)) * double(kGridWidthScale(app)) * double(bitsToFloat(scaleBits)));
    // The offset down the box kept within what it shows.
    if (app->getMemory<int32_t>(mapY) > halfRange)
        app->getMemory<int32_t>(mapY) = halfRange;
    if (-halfRange > app->getMemory<int32_t>(mapY))
        app->getMemory<int32_t>(mapY) = -halfRange;
    graphics::sendState(app, kRenderTextureState, 1u);
    const double distance = double(bitsToFloat(kGridDistance));
    const double floorRadius = double(bitsToFloat(kGridFloor));
    const bool translucent = (app->getMemory<uint8_t>(kTranslucency) & 2) != 0;

    int32_t row = 0;
    for (;;)
    {
        const int32_t baseY = (row << 8) + app->getMemory<int32_t>(mapY) - 0x80;
        for (int32_t column = 0; column < 5;)
        {
            const int32_t sum = app->getMemory<int32_t>(mapX) + (column << 8);
            int32_t offsetX;
            if (sum < 0)
            {
                const int32_t remainder = int32_t(0u - uint32_t(sum)) % 0x500;
                offsetX = 0x500 - remainder - 0x1a0;
            }
            else
                offsetX = sum % 0x500 - 0x1a0;
            for (int32_t line = 0; line < 16;)
            {
                const int32_t top = baseY + (line << 4);
                if (-(halved(int32_t(h)) + 0x10) <= top && !(halved(int32_t(h)) < top))
                {
                    for (int32_t tile = 0; tile < 16;)
                    {
                        const int32_t left = offsetX + (tile << 4);
                        if (left >= -176 && !(left > 160))
                        {
                            // The tile's corners, by the roots of the ground's radius round them.
                            const float a = float(double(left));
                            const double leftSquare = double(left) * double(a);
                            const float b = float(double(left + 0x10));
                            const float c = float(double(top));
                            float root1, root2;
                            rootOf(app, float(floorRadius - leftSquare), root1);
                            const float d = float(double(top + 0x10));
                            const float first = float(double(root1));
                            rootOf(app, float(floorRadius - double(b) * double(b)), root2);
                            const float second = float(double(root2));
                            if (!translucent)
                            {
                                const double inverseFirst = 1.0 / double(first), inverseSecond = 1.0 / double(second);
                                const double cScaled = double(c) * distance;
                                const float cScaledStored = float(cScaled);
                                const double dScaled = distance * double(d);
                                const float dScaledStored = float(dScaled);
                                put(vertexAt(0) + 0, ((double(a) * distance) * inverseFirst) * zoom + centreX);
                                put(vertexAt(0) + 4, (cScaled * inverseFirst) * zoom + centreY);
                                put(vertexAt(1) + 0, ((double(b) * distance) * inverseSecond) * zoom + centreX);
                                put(vertexAt(1) + 4, (double(cScaledStored) * inverseSecond) * zoom + centreY);
                                put(vertexAt(2) + 4, ((inverseSecond * dScaled) * zoom) + centreY);
                                put(vertexAt(3) + 4, centreY + (zoom * (inverseFirst * double(dScaledStored))));
                                app->getMemory<u32>(vertexAt(2) + 0) = app->getMemory<u32>(vertexAt(1) + 0);
                                app->getMemory<float>(vertexAt(3) + 0) = app->getMemory<float>(vertexAt(0) + 0);
                            }
                            else
                            {
                                put(vertexAt(0) + 0, double(a) * zoom + centreX);
                                put(vertexAt(0) + 4, double(c) * zoom + centreY);
                                put(vertexAt(1) + 0, centreX + double(b) * zoom);
                                put(vertexAt(1) + 4, double(c) * zoom + centreY);
                                put(vertexAt(2) + 0, centreX + double(b) * zoom);
                                put(vertexAt(3) + 0, double(a) * zoom + centreX);
                                const float down = put(vertexAt(2) + 4, (zoom * double(d) + centreY) + kGridDepth(app));
                                app->getMemory<float>(vertexAt(3) + 4) = down;
                            }
                            // The tile's texture coordinates, and the tile's texture.
                            const double step = kGridStep(app);
                            const double tileU = double(tile) * step, tileV = double(line) * step;
                            put(0x55a45c, tileU);
                            put(0x55a460, tileV);
                            const double farU = step + tileU;
                            put(0x55a47c, farU);
                            if (farU > kGridLimit(app))
                                app->getMemory<u32>(0x55a47c) = kGridJustUnderOne;
                            const float tileUStored = app->getMemory<float>(0x55a45c);
                            const float tileVStored = app->getMemory<float>(0x55a460);
                            const float farUStored = app->getMemory<float>(0x55a47c);
                            app->getMemory<float>(0x55a480) = tileVStored;
                            app->getMemory<float>(0x55a49c) = farUStored;
                            app->getMemory<float>(0x55a4bc) = tileUStored;
                            put(0x55a4a0, double(tileVStored) + step);
                            app->getMemory<float>(0x55a4c0) = app->getMemory<float>(0x55a4a0);
                            const int32_t tileNumber = column + 5 * row;
                            const u32 texture = app->getMemory<u32>(kTileTexture + kTileTextureStride * u32(tileNumber));
                            graphics::sendState(app, kRenderTile, texture);
                            for (int corner = 0; corner < 4; ++corner)
                                app->getMemory<uint8_t>(vertexAt(corner) + kVertexOutcode) = outcodeOf(app, vertexAt(corner));
                            vertices::quadClipped(app, vertexAt(0), vertexAt(1), vertexAt(2),
                                                                   vertexAt(3));
                        }
                        ++tile;
                    }
                }
                ++line;
            }
            ++column;
        }
        ++row;
        if (row >= 1)
            break;
    }
    graphics::clipSet(app, viewLeft, viewTop, viewWidth, viewHeight);
    collide::screenStates(app);
}

/* ---- 0x464fd0 ---- */

/* fistp after Watcom's __CHP: the value towards zero, or the x87's "integer
 * indefinite" past the integer's range. */
int32_t chopToInteger(double value)
{
    if (!(value > -2147483649.0 && value < 2147483648.0))
        return int32_t(0x80000000);
    return int32_t(value);
}

/* The view's frame for the object `object` (eax), `panFlag` the pan's state the menu hands: the mouse read as a
 * key, the view's mode set up, and -- where the menu shows the view -- the pan applied to the map's offset,
 * the frame and then the grid drawn in the 320 by 192 box over the object, and the mouse's drag turned into
 * the offset: pressing starts it (the pan back to 0, the mouse noted, bit 2 of the object's flag byte set),
 * moving while held shifts the offset by the mouse's move, letting go clears the bit.  Gives what the mouse
 * call left as the pan state. */
u32 frameOfView(App* app, u32 object, u32 panFlag)
{

    u32 key;
    key = u32(frontend::glue::mouseKey(app));
    // the mouse call keeps the pan state the frame came in with.
    const u32 mouseFlag = 0;
    const u32 enterHeld = key == kEnter ? 1 : 0;
    frontend::view::loadInterior(app);
    kPanActive.set(app, panFlag);
    u32 shown;
    shown = u32(frontend::loop::shownNow(app, object));
    if (shown != 0)
    {
        // The map's offset, moved by the pan; each as the integer the code chops it to.
        const double x = double(int32_t(kMapX(app))) + double(kPanX(app));
        const double y = double(int32_t(kMapY(app))) + double(kPanY(app));
        kMapX.set(app, u32(chopToInteger(x)));
        kMapY.set(app, u32(chopToInteger(y)));
        const u32 colour = panFlag != 0 ? 0xffffe440 : 0xff000040;
        const bool translucent = (app->getMemory<uint8_t>(kTranslucency) & 2) != 0;
        const u32 left = u32(int16_t(app->getMemory<uint16_t>(object + 6)));
        const u32 top = u32(int16_t(app->getMemory<uint16_t>(object + 8)));
        if (translucent)
        {
            graphics::sendState(app, 6u, 1u);
        }
        draw2d::outline(app, int32_t(left), int32_t(top), 0x140, 0xc0, colour);
        if (translucent)
        {
            graphics::sendState(app, 6u, 0u);
        }
        gridDrawnAt(app, left, top, u32(0x140), u32(0xc0), kMapX.at, kMapY.at, kPanBase.at);
        if (kDragging(app) == 0)
        {
            if (enterHeld != 0 && kPanActive(app) != 0)
            {
                kPanX.set(app, 0.0f);
                kPanY.set(app, 0.0f);
                kDragMouseX.set(app, kMouseX(app));
                kDragMouseY.set(app, kMouseY(app));
                kDragging.set(app, 1);
                app->getMemory<uint8_t>(object + 5) = uint8_t(app->getMemory<uint8_t>(object + 5) | 4);
            }
        }
        else if (enterHeld == 0)
        {
            kDragging.set(app, 0);
            app->getMemory<uint8_t>(object + 5) = uint8_t(app->getMemory<uint8_t>(object + 5) & 0xfb);
        }
        else
        {
            kMapX.set(app, kMapX(app) + (kMouseX(app) - kDragMouseX(app)));
            kMapY.set(app, kMapY(app) + (kMouseY(app) - kDragMouseY(app)));
            kDragMouseX.set(app, kMouseX(app));
            kDragMouseY.set(app, kMouseY(app));
        }
    }
    return mouseFlag;
}

/* ---- 0x46cf30 ---- */

/* The popup over the race's results for the participant whose box the pointer
 * is in, the record `record`: the metrics of that participant's entry, a line
 * of text each, the highest in red.  It works on a box of four int16 (left, top,
 * width, height), stepped down the rows until the pointer is in one; the index of the
 * highest metric is kept in a local.  When none is above zero the original reads that
 * index unwritten, what the stack held; here it is none, no line in red.  The box and
 * the lines' text are in the arena, where glue's pointerInBox and the menus' text drawing
 * take them by address. */
void popupMetrics(App* app, u32 record)
{
    const arena::Locals record_(app, 0x108);
    const u32 text = record_.address();           // 0x100 bytes
    const u32 box = text + 0x100;                 // four int16
    u32 best = 0, bestValue = 0;                  // the highest metric's number, and its value (a float's bits)
    const auto word = [&](u32 at) -> uint16_t { return app->getMemory<uint16_t>(at); };
    const auto field = [&](int index) -> int32_t { return int16_t(word(box + 2 * u32(index))); };
    const auto recordWord = [&](u32 offset) -> uint16_t { return word(record + offset); };

    if (gameSettings(app).raceType == 3)
        return;
    // The box: the record's parts added up, as 16 bits.
    app->getMemory<uint16_t>(box + 2) =
        uint16_t(recordWord(kBoxTop) + recordWord(kBoxPartA) + recordWord(kBoxPartB) + recordWord(kBoxPartC));
    app->getMemory<uint16_t>(box) = uint16_t(recordWord(kBoxLeft) + recordWord(kBoxStep));
    app->getMemory<uint16_t>(box + 4) = uint16_t(recordWord(kBoxWidth) + 1);
    app->getMemory<uint16_t>(box + 6) = uint16_t(recordWord(kBoxStep) + 1);
    const int32_t rows = int16_t(recordWord(kBoxRows));
    int32_t step = 0;
    for (; step < rows; ++step)
    {
        const u32 inBox = frontend::glue::pointerInBox(app, box);
        if (inBox != 0)
            break;
        app->getMemory<uint16_t>(box) = uint16_t(word(box) + recordWord(kBoxStep));
    }
    if (step >= rows)
        return;
    // The entry of the participant that row is for.
    u32 entry;
    entry = u32(frontend::menuscreens::resultsNth(app, 0,
                                                                 u32(step + int16_t(recordWord(kBoxFirst))), 0, 0));
    if (entry == 0 || app->getMemory<u32>(entry + kEntryKind) == kEntryNone)
        return;
    const u32 metrics = gameSettings(app).laps;
    bestValue = 0;
    best = 0xffffffff;  // none
    for (int32_t j = 0; j < int32_t(metrics); ++j)
    {
        const u32 at = entry + u32(j) * 4 + kMetricValues;
        float bestFloat;
        std::memcpy(&bestFloat, &bestValue, sizeof bestFloat);
        if (double(load<float>(app, at)) > double(bestFloat))
        {
            best = u32(j);
            bestValue = load<u32>(app, at);
        }
    }
    // The panel behind the metrics, and the title over them.
    static const uint32_t kPanelColours[4] = {0xa0000040, 0xa0000040, 0xd0222222, 0xd0222222};
    draw2d::drawFieldBoxOf(
            app, int32_t(field(1) + 2), int32_t(field(0) + 2), int32_t(field(2) - 3),
            int32_t(metrics * 15 + 0x20), kPanelColours);
    const u32 titleY = u32(field(1) + field(2) / 2), titleX = u32(field(0) + 8);
    const u32 line = u32(text::lineText(app, std::int32_t(kTitleLine), titleY));
    text::menuTextDrawn(app, line, int32_t(titleY), int32_t(titleX), kFont,
                                                  int32_t(kAlignTitle), kTitleColour);
    // A line to a metric: its value, written to the buffer and drawn, then its number.
    u32 rowY = u32(field(0) + 0x18);
    for (int32_t j = 0; j < int32_t(metrics); ++j)
    {
        const u32 at = entry + u32(j) * 4;
        // The callee keeps ebx, which holds the best one's number.
        const u32 bestNumber = best;
        u32 metricResult;
        metricResult = u32(frontend::menuwidgets::metricText(app, load<float>(app, at + kMetricValues),
                                                                       text));
        const u32 valueColour = u32(j) == bestNumber ? kBestColour : kOtherColour;
        const u32 valueY = u32(field(1) + field(2) - 8);
        text::menuTextDrawn(app, text, int32_t(valueY), int32_t(rowY), kFont,
                                                      int32_t(kAlignValue), valueColour);
        crt::sprintf(app, text, kFormat, arena::Words{u32(j + 1)});
        const u32 numberColour = u32(j) == best ? kBestColour : kOtherColour;
        const u32 numberY = u32(field(1) + 8);
        text::menuTextDrawn(app, text, int32_t(numberY), int32_t(rowY), kFont,
                                                      int32_t(kAlignNumber), numberColour);
        rowY += 0xf;
    }
}

}  // namespace

/* 0x46cf30's, as C++ (port_view.h): popupMetrics for the record `record`; the record. */
int32_t metricPopupOf(App* app, u32 record)
{
    popupMetrics(app, record);
    return int32_t(record);
}

/* 0x475240's, as C++ (port_view.h): glyphResourceOf for the font named at `name` (eax), `flags` (edx) as the
 * code hands them. */
u32 glyphResourceAt(App* app, u32 name, u32 flags)
{
    return glyphResourceOf(app, name, flags);
}

/* 0x4733c0's, as C++ (port_view.h): nearestColour for the object `object` (eax) and the colour `target`
 * (edx). */
void colourNearestAt(App* app, u32 object, u32 target)
{
    nearestColour(app, object, target);
}

/* 0x4651e0's and 0x464fd0's, as C++ (port_view.h): the view's key, the view's frame. */
u32 panKeyOf(App* app, u32 item, u32 key)
{
    return keyPan(app, item, key);
}

u32 viewFrameOf(App* app, u32 item, u32 selected)
{
    return frameOfView(app, item, selected);
}

/* 0x474db0's and 0x464840's, as C++ (port_view.h). */
void edgeTrianglesEmitted(App* app, u32 edgeA, u32 edgeB, u32 edgeC, u32 edgeD, const u32* words,
                          u32* counter)
{
    edgeTrianglesAt(app, edgeA, edgeB, edgeC, edgeD, words, counter);
}

void gridDrawnAt(App* app, u32 x, u32 y, u32 width, u32 height, u32 mapX, u32 mapY, u32 scale)
{
    drawGridAt(app, x, y, width, height, mapX, mapY, scale);
}

}  // namespace view
}  // namespace port
}  // namespace nfs3hp
