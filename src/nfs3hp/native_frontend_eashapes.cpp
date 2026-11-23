#include "native_frontend_eashapes.h"
#include "native_ea_net.h"
#include "crt.h"
#include "native_game.h"
#include "native_ea_memory.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_netsession.h"
#include "native_frontend_renderformats.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_debugscreen.h"
#include "native_frontend_appwindow.h"
#include "native_mix.h"
#include <nfs3hp.h>
#include <lib/app.h>
#include <SDL3/SDL.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <cstddef>

/* EA's graphics library from 0x4fb800 to 0x517200 in the original's code, decompiled:
 *
 *   shapes     getshapeclut, getclutptr, getclut16aptr, convertshapetype and movdfl
 *              (win\shpclut.c, win\convshp.c, win\movdfl.c): a shape's palette, its
 *              pixels turned into the window's format, drawn clipped; the spans'
 *              converters, one for each pair of formats, reached through tables;
 *   windows    initvideowindow, readpixel and the row tables (win\vidwin.c, cmn\row.c);
 *   text       font\textpc.c: the three blitters, what each depth plots, the tables
 *              the font's alpha goes through;
 *   queues     qfetch (cmn\queue.c);
 *
 * The state stays in arena memory.
 *
 * Each function a typed core in frontend::eashapes (native_frontend_eashapes.h) with its arguments as
 * parameters and its result as its return value.  What the
 * game's code leaves in the registers it does not save is not kept: no caller reads it.  The cores
 * call one another and the typed cores of other files as C++; what the
 * game's data holds a function's address for (the span converters' tables, the blitter sets, the
 * queues' tests, the keys' handlers) is a switch over the functions that can be there.  A frame of
 * its own in the arena (arena::Locals) only where its address goes on to the span converters, which take
 * pixel addresses of the game's memory, or into the game's data. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;
using App = nfs::App;

u32 sar(u32 value, unsigned bits)
{
    return u32(s32(value) >> (bits & 31));
}

bool positive(u32 value)
{
    return s32(value) > 0;
}

// ---------------------------------------------------------------------------
// The library's data
// ---------------------------------------------------------------------------

// The library's error report: its printf to the log, and where it is told it was called from.
constexpr u32 kErrorFile = 0x552190, kErrorFunction = 0x552194, kErrorLine = 0x552198;

constexpr u32 kMemoryPool = 0x5643f4;

// The current window.
constexpr u32 kClipLeft = 0x565000, kClipTop = 0x565004, kClipRight = 0x565008, kClipBottom = 0x56500c;
constexpr u32 kWindowDepth = 0x565010;      // byte, bits a pixel
constexpr u32 kWindowType = 0x565011;       // byte, a shape type
constexpr u32 kWindowLocked = 0x565012;     // byte
constexpr u32 kWindowPixels = 0x565014;
constexpr u32 kWindowStride = 0x56501c;
constexpr u32 kRowOffsets = 0x565020, kColumnOffsets = 0x565024;
constexpr u32 kWindowPolled = 0x565028;

constexpr u32 kDepthOfType = 0x566d54;      // bytes, by a type's low 7 bits
constexpr u32 kInverseTable = 0x5650c0;     // a 15-bit colour's nearest index, or 0

// A shape: its first dword the type in the low byte and the distance to the next record
// above it, then words: width at +4, height at +6, and its pixels from +0x10.
constexpr u32 kShapePixels = 0x10;
constexpr u32 kShapeWidth = 2, kShapeHeight = 4;   // dwords whose upper half is it

u32 shapeDepth(Arena& arena, u32 shape)
{
    return arena.byte(kDepthOfType + (arena.dword(shape) & 0x7f));
}

u32 roundedDepth(u32 depth)
{
    return (depth + 1) & ~u32(1);
}

/* Error as C++, where it is told it was called from first: its format and words as the code pushes
 * them.  The game ends in it: what a function would go on to hand back after it is no result. */
void reportError(Arena& arena, u32 file, u32 function, u32 line, u32 format, std::initializer_list<u32> words = {})
{
    arena.setDword(kErrorFile, file);
    arena.setDword(kErrorFunction, function);
    arena.setDword(kErrorLine, line);
    ea::error(arena.app(), format, arena::Words(words));
}

/* rep movsd and rep movsb, as the original's inline memcpy. */
void copyRep(Arena& arena, u32 to, u32 from, u32 bytes)
{
    u32 dwords = bytes >> 2;
    while (dwords--)
    {
        arena.setDword(to, arena.dword(from));
        to += 4;
        from += 4;
    }
    u32 rest = bytes & 3;
    while (rest--)
        arena.setByte(to++, arena.byte(from++));
}

// ---------------------------------------------------------------------------
// The blends of an ARGB over a pixel, which two blitters and the spans share
// ---------------------------------------------------------------------------

/* A 1555 pixel under an ARGB of less than full alpha: the ARGB with what shows through
 * added. */
u32 blendOver1555(u32 pixel, u32 argb)
{
    const u32 spread = ((pixel & 0x7c00) << 17) + ((pixel & 0x3e0) << 9) + (pixel & 0x1f);
    const u32 inverse = (argb >> 24) ^ 0xff;
    const std::uint64_t product = std::uint64_t(spread) * inverse;
    const u32 low = u32(product), high = u32(product >> 32);
    return argb + (high << 16) + ((low >> 5) & 0xff) + ((low >> 11) & 0xff00);
}

/* The same over a 565 pixel. */
u32 blendOver565(u32 pixel, u32 argb)
{
    const u32 spread = ((pixel << 16) & 0xf8000000) + (pixel & 0x1f) + ((pixel & 0x7e0) << 8);
    const u32 inverse = (~argb) >> 24;
    const std::uint64_t product = std::uint64_t(spread) * inverse;
    const u32 low = u32(product), high = u32(product >> 32);
    return argb + (high << 16) + ((low >> 5) & 0xff) + ((low >> 11) & 0xff00);
}

u32 packTo1555(u32 argb)
{
    return ((argb & 0xf80000) >> 9) + ((argb >> 3) & 0x1f) + ((argb & 0xf800) >> 6);
}

u32 packTo565(u32 argb)
{
    return ((argb & 0xf80000) >> 8) + ((argb >> 3) & 0x1f) + ((argb & 0xfc00) >> 5);
}

constexpr u32 kOpaqueFrom = 0xfc000000;     // this much alpha and more replaces the pixel
constexpr u32 kVisibleFrom = 0x10000000;    // less than this much leaves it

}

// ---------------------------------------------------------------------------
// Small callbacks
// ---------------------------------------------------------------------------

/* 0x4fb820: qfetch's test: whether the element's key at +4 is edx. */
nfs::u32 frontend::eashapes::keyMatches(App* app, u32 element, u32 key)
{
    Arena arena(app);
    return key == arena.dword(element + 4) ? 1 : 0;
}

/* 0x4fb82b: the end of 0x4fb820, which 0x4fb850 jumps to: no match. */
nfs::u32 frontend::eashapes::noMatch(App* app)
{
    return 0;
}

/* 0x4fb830: an element's sort key: its byte at +0x11 over the upper bits of its dword at +4. */
nfs::u32 frontend::eashapes::sortKey(App* app, u32 element)
{
    Arena arena(app);
    const u32 record = element;
    return (u32(arena.byte(record + 0x11)) << 24) | (sar(arena.dword(record + 4), 5) & 0xffffff);
}

/* 0x4feffc: a hook of the library's that answers 0. */
nfs::u32 frontend::eashapes::returnZero(App* app)
{
    return 0;
}

void frontend::eashapes::nothing50d6d0(App*)
{
}

void frontend::eashapes::nothing50dbf0(App*)
{
}

// ---------------------------------------------------------------------------
// A shape's palette and a pixel of the window
// ---------------------------------------------------------------------------

/* 0x4fd1c0, getshapeclut: the palette among the records that follow a shape, or 0. */
nfs::u32 frontend::eashapes::shapeClut(App* app, u32 shape)
{
    Arena arena(app);
    u32 record = shape;
    if (record == 0)
        return 0;
    if (shapeDepth(arena, record) == 0)
        reportError(arena, 0x54e04c, 0x54e05c, 0x46, 0x54e06c, { arena.dword(record) & 0xff });
    while (record != 0)
    {
        const u32 type = arena.dword(record) & 0xff;
        if (type == 0x22 || type == 0x24 || type == 0x23 || type == 0x29 || type == 0x2a || type == 0x2c
            || type == 0x2d || type == 0x2e)
            return record;
        const u32 next = sar(arena.dword(record), 8);
        record = next != 0 ? record + next : 0;
    }
    return 0;
}

namespace
{
using Span = frontend::eashapes::Span;
using Blitters = frontend::eashapes::Blitters;
u32 moveShapeOf(App* app, const std::uint8_t* header, u32 shape, u32 x, u32 y,
                Blitters blitters, Span fixed, u32 type);
}

/* 0x4fd540: a filled rectangle, drawn by movdfl as a shape of the window's type with
 * no pixels: the colour goes in 0x9f4fac, repeated to fill a dword, for the fillers in
 * the fill set.  The shape's header is the code's frame's, made here; its pixels'
 * address nothing reads -- the fillers write the colour alone, and the set's type (0) is the
 * window's, the shape's own, so movdfl converts nothing: 0 for the shape's address. */
nfs::u32 frontend::eashapes::drawFilledRect(App* app, u32 x, u32 y, u32 width, u32 height,
                                          u32 colourWord)
{
    Arena arena(app);
    std::uint8_t header[0x10] = {};
    u32 colour = colourWord;
    const std::uint8_t depth = arena.byte(kWindowDepth);
    if (depth == 4)
    {
        colour &= 0xf;
        colour |= colour << 4;
    }
    else if (depth == 8)
    {
        colour &= 0xff;
        colour |= colour << 8;
        colour |= colour << 16;
    }
    else if (depth == 0xf || depth == 0x10)
    {
        colour &= 0xffff;
        colour |= colour << 16;
    }
    arena.setDword(0x9f4fac, colour);
    Span fixed = Span::None;
    if (arena.byte(kWindowDepth) == 0x10 && arena.dword(0x5676b0) != 0)
        fixed = Span::FillWords;
    const std::uint16_t width16 = std::uint16_t(width), height16 = std::uint16_t(height);
    const u32 type = arena.byte(kWindowType);
    std::memcpy(header + 4, &width16, sizeof width16);
    std::memcpy(header + 6, &height16, sizeof height16);
    std::memcpy(header, &type, sizeof type);
    const u32 result = moveShapeOf(app, header, 0, x, y, Blitters::Fill, fixed, 0);
    return result;
}

/* 0x503bc0, readpixel: the pixel at eax, edx of the current window; 0 outside it. */
nfs::u32 frontend::eashapes::readPixel(App* app, u32 x, u32 y)
{
    Arena arena(app);
    if (s32(x) < s32(arena.dword(kClipLeft)) || s32(x) >= s32(arena.dword(kClipRight))
        || s32(y) < s32(arena.dword(kClipTop)) || s32(y) >= s32(arena.dword(kClipBottom)))
        return 0;
    const u32 row = arena.dword(arena.dword(kRowOffsets) + y * 4);
    const u32 column = arena.dword(arena.dword(kColumnOffsets) + x * 4);
    const u32 pixel = arena.dword(kWindowPixels) + row + column;
    const std::uint8_t depth = arena.byte(kWindowDepth);
    switch (depth)
    {
    case 0xf:
    case 0x10:
        return arena.word(pixel);
    case 0x18:
        return arena.dword(pixel - 1) >> 8;
    case 0x20:
        return arena.dword(pixel);
    case 8:
        return arena.byte(pixel);
    case 4:
        break;
    default:
        reportError(arena, 0x54ebb8, 0x54ebc8, 0x89, 0x54ebd4, { arena.byte(kWindowDepth) });
        break;
    }
    return (x & 1) != 0 ? (u32(arena.byte(pixel)) >> 4) & 0xf : u32(arena.byte(pixel)) & 0xf;
}

/* 0x508b80, initvideowindow: a window's record of 0x38 bytes and its two row tables. */
nfs::u32 frontend::eashapes::initVideoWindow(App* app, u32 window, u32 width, u32 height,
                                           u32 stride, u32 depthWord, u32 pixelsWord, u32 tagWord)
{
    Arena arena(app);
    u32 depth = depthWord;
    if (depth == 0)
        depth = arena.dword(0x56438c);
    if (depth == 0)
        depth = 8;
    const u32 bytesStep = roundedDepth(depth);
    ea::clearBytes(arena.app(), window, 0x38);
    arena.setDword(window, 0x57494e44);   // 'WIND'
    arena.setByte(window + 0x1e, 0xff);
    arena.setDword(window + 4, width);
    arena.setDword(window + 8, height);
    arena.setDword(window + 0x14, width);
    arena.setDword(window + 0x18, height);
    arena.setDword(window + 0x28, stride);
    arena.setByte(window + 0x1c, std::uint8_t(depth));
    arena.setByte(window + 0x1d, std::uint8_t(shapeTypeForDepth(app, depth)));
    arena.setDword(window + 0x20, pixelsWord);
    arena.setDword(window + 0x34, tagWord);
    const u32 rows = makeRow(app, u32(0), stride, u32(0), height);
    arena.setDword(window + 0x2c, rows);
    const u32 columns = makeRow(app, u32(0), bytesStep, u32(3), width);
    arena.setDword(window + 0x30, columns);
    if (rows != 0 && columns != 0)
        return columns;
    reportError(arena, 0x54f53c, 0x54f54c, 0x29, 0x54f55c, { width, height });
    return 0;
}

// ---------------------------------------------------------------------------
// The row tables: a block of 0x568380 cut into runs -- a count, the uses, the offsets
// ---------------------------------------------------------------------------

namespace
{
constexpr u32 kRowSpace = 0x568380, kRowSpaceWords = 0x56837c, kRowSpaceEnd = 0xa0a810;
}

/* 0x5098d0: the shape type of a window of this many bits a pixel, or 0. */
nfs::u32 frontend::eashapes::shapeTypeForDepth(App* app, u32 depth)
{
    switch (depth)
    {
    case 1: return 0x79;
    case 4: return 0x7a;
    case 8: return 0x7b;
    case 0xf: return 0x7e;
    case 0x10: return 0x78;
    case 0x18: return 0x7f;
    case 0x20: return 0x7d;
    default: return 0;
    }
}

/* 0x509940, initrow: the space made if it is not there, one free run in it. */
nfs::u32 frontend::eashapes::initRowTable(App* app)
{
    Arena arena(app);
    const u32 words = arena.dword(kRowSpaceWords);
    if (s32(words) < 0xcc)
        reportError(arena, 0x54f718, 0x54f724, 0x14, 0x54f72c, { words });
    if (arena.dword(kRowSpace) == 0)
    {
        arena.setDword(kErrorFile, 0x54f718);
        arena.setDword(kErrorFunction, 0x54f724);
        arena.setDword(kErrorLine, 0x15);
        arena.setDword(kRowSpace, ea::reserved(app, u32(0x54f770), arena.dword(kRowSpaceWords) << 2,
                                                                     arena.dword(kMemoryPool)));
    }
    const u32 space = arena.dword(kRowSpace);
    const u32 size = arena.dword(kRowSpaceWords);
    arena.setDword(space + 4, 0);
    arena.setDword(kRowSpaceEnd, space + (size << 2));
    arena.setDword(space, size - 2);
    return space;
}

/* 0x509a00: the space given back. */
void frontend::eashapes::freeRowTable(App* app)
{
    Arena arena(app);
    const u32 space = arena.dword(kRowSpace);
    if (space != 0)
    {
        ea::purgeBlock(app, space);
    }
    arena.setDword(kRowSpace, 0);
}

/* 0x509a30: a table of ecx offsets from eax, edx apart, each shifted right by ebx: an
 * equal one shared if there is one, else a free run taken; 0 if none is long enough. */
nfs::u32 frontend::eashapes::makeRow(App* app, u32 offset, u32 step, u32 shift, u32 count)
{
    Arena arena(app);
    const unsigned shiftBy = unsigned(shift & 0xff);
    u32 run = arena.dword(kRowSpace);
    const u32 end = arena.dword(kRowSpaceEnd);
    u32 freeRun = 0;
    if (run < end)
    {
        const u32 second = sar(step, shiftBy) + offset;
        do
        {
            const u32 size = arena.dword(run);
            if (s32(size) >= s32(count))
            {
                if (arena.dword(run + 4) == 0)
                {
                    if (freeRun == 0)
                        freeRun = run;
                }
                else if (offset == arena.dword(run + 8) && second == arena.dword(run + 0xc))
                {
                    const u32 uses = arena.dword(run + 4) + 1;
                    arena.setDword(run + 4, uses);
                    return run + 8;
                }
            }
            run += (size << 2) + 8;
        } while (run < arena.dword(kRowSpaceEnd));
    }
    if (freeRun == 0)
        return 0;
    const u32 size = arena.dword(freeRun);
    if (s32(size) >= s32(count + 8))
    {
        arena.setDword(freeRun + count * 4 + 0xc, 0);
        arena.setDword(freeRun + count * 4 + 8, size - count - 2);
    }
    else
        count = size;
    arena.setDword(freeRun, count);
    arena.setDword(freeRun + 4, 1);
    const u32 table = freeRun + 8;
    if (positive(count))
    {
        for (u32 i = 0; i != count; ++i)
        {
            arena.setDword(table + i * 4, sar(offset, shiftBy));
            offset += step;
        }
    }
    return table;
}

/* 0x509b10, removerow: a use of a table dropped; the last, its run joined to free
 * neighbours. */
nfs::u32 frontend::eashapes::removeRow(App* app, u32 table)
{
    Arena arena(app);
    const u32 entry = table;
    const u32 run = entry - 8;
    const u32 uses = arena.dword(run + 4) - 1;
    arena.setDword(run + 4, uses);
    if (uses != 0)
        return entry;
    u32 at = arena.dword(kRowSpace);
    u32 previous = 0;
    while (at < run)
    {
        previous = at;
        at += (arena.dword(at) + 2) << 2;
    }
    if (at != run)
        reportError(arena, 0x54f718, 0x54f778, 0x71, 0x54f784);
    u32 joined = at + ((arena.dword(at) + 2) << 2);
    if (joined < arena.dword(kRowSpaceEnd) && arena.dword(joined + 4) == 0)
    {
        joined = arena.dword(joined) + 2;
        arena.setDword(at, arena.dword(at) + joined);
    }
    if (previous != 0 && arena.dword(previous + 4) == 0)
    {
        joined = arena.dword(at) + 2;
        arena.setDword(previous, arena.dword(previous) + joined);
    }
    return joined;
}

/* 0x509c00: the memory manager's block that an address lies in, by its 16 heaps: the block's
 * pixels, or 0. */
nfs::u32 frontend::eashapes::findBlockHeader(App* app, u32 address, u32 data)
{
    Arena arena(app);
    for (u32 heap = 0; s32(heap) <= 0xf; ++heap)
    {
        u32 block = arena.dword((heap & 0xf) * 4 + 0x9ef5c0);
        if (block == 0)
            continue;
        block = arena.dword(block + 8);
        for (;;)
        {
            block = arena.dword(block + 8);
            if (block == 0)
                break;
            data = block + 0x10;
            if (address >= data && address < arena.dword(block + 4) + data)
                break;
        }
        if ((arena.byte(block + 3) & 0xc0) == 0)
            return data;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// A span of pixels from one format to another: from, to, how many.  These
// are what the tables at 0x568394 and 0x568494 hold, by the two types' indices.
// ---------------------------------------------------------------------------

/* 0x509c50, 0x509c60, 0x509eb0, 0x50a510: the same format: a copy, its length
 * in bytes from pixels of 4, 8, 16 and 32 bits.  The game's code jumps to memmove, which returns
 * for them: here memmove is called. */
void frontend::eashapes::copyNibbles(App* app, u32 from, u32 to, u32 count)
{
    ea::moveMemory(app, to, from, sar(count + 1, 1));
}

void frontend::eashapes::copyBytes(App* app, u32 from, u32 to, u32 count)
{
    ea::moveMemory(app, to, from, count);
}

void frontend::eashapes::copyWords(App* app, u32 from, u32 to, u32 count)
{
    ea::moveMemory(app, to, from, count + count);
}

void frontend::eashapes::copyDwords(App* app, u32 from, u32 to, u32 count)
{
    ea::moveMemory(app, to, from, count << 2);
}

/* 0x50a1c0: 24 bits, memmove called, as the four above. */
void frontend::eashapes::copyTriples(App* app, u32 from, u32 to, u32 count)
{
    ea::moveMemory(app, to, from, count * 3);
}

/* 0x509c70: bytes into nibbles, the even pixel in the low one. */
void frontend::eashapes::bytesToNibbles(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 at = to + sar(i, 1);
        const u32 value = arena.byte(from + i);
        const u32 merged = (i & 1) != 0 ? (arena.byte(at) & 0xf) | (value << 4) : (arena.byte(at) & 0xf0) | (value & 0xf);
        arena.setByte(at, std::uint8_t(merged & 0xff));
    }
}

/* 0x509cd0: nibbles into bytes. */
void frontend::eashapes::nibblesToBytes(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 packed = arena.byte(from + sar(i, 1));
        arena.setByte(to + i, std::uint8_t((i & 1) != 0 ? packed >> 4 : packed & 0xf));
    }
}

/* 0x509d20: 565 into palette indices: by the inverse table where there is one, else
 * the nearest colour one at a time. */
void frontend::eashapes::convert565ToIndex(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    const u32 table = arena.dword(kInverseTable);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.word(from);
        const u32 red = (pixel >> 11) & 0x1f, green = (pixel >> 5) & 0x3f, blue = pixel & 0x1f;
        from += 2;
        if (table == 0)
        {
            const u32 index = frontend::ealibrary::colourPack(app, 0xff000000 | (red << 19) | (green << 10) | (blue << 3));
            arena.setByte(to + i, std::uint8_t(index));
        }
        else
        {
            const u32 index = (red << 10) | ((green >> 1) << 5) | blue;
            arena.setByte(to + i, arena.byte(arena.dword(kInverseTable) + index));
        }
    }
}

/* 0x509df0: 8888 into 1555, nothing under a quarter of alpha, the top bit set on the rest. */
void frontend::eashapes::convert8888To1555Keyed(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.dword(from);
        u32 colour = 0;
        if (pixel >= 0x40000000)
            colour = ((pixel & 0xf80000) >> 9) + ((pixel >> 3) & 0x1f) + ((pixel & 0xf800) >> 6) + 0x8000;
        arena.setWord(to, std::uint16_t(colour));
        to += 2;
        from += 4;
    }
}

/* 0x509e50: the same with every pixel but 0 opaque. */
void frontend::eashapes::convert8888To1555(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.dword(from);
        u32 colour = 0;
        if (pixel != 0)
            colour = ((pixel & 0xf80000) >> 9) + ((pixel >> 3) & 0x1f) + ((pixel & 0xf800) >> 6) + 0x8000;
        arena.setWord(to, std::uint16_t(colour));
        to += 2;
        from += 4;
    }
}

/* 0x509ef0: 8888 into 565, nothing under a quarter of alpha, and what would come out 0 as 1. */
void frontend::eashapes::convert8888To565Keyed(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.dword(from);
        u32 colour = 0;
        if (pixel >= 0x40000000)
        {
            const u32 made = ((pixel & 0xf80000) >> 8) + ((pixel >> 3) & 0x1f) + ((pixel & 0xfc00) >> 5);
            colour = std::uint16_t(made) != 0 ? made : 1;
        }
        arena.setWord(to, std::uint16_t(colour));
        to += 2;
        from += 4;
    }
}

/* 0x509f50: 8888 into 565. */
void frontend::eashapes::convert8888To565(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.dword(from);
        arena.setWord(to, std::uint16_t(((pixel & 0xf80000) >> 8) + ((pixel >> 3) & 0x1f) + ((pixel & 0xfc00) >> 5)));
        to += 2;
        from += 4;
    }
}

/* 0x509fb0: 8888 into 4444. */
void frontend::eashapes::convert8888To4444(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 alpha = u32(arena.byte(from + 3)) >> 4, red = u32(arena.byte(from + 2)) >> 4;
        const u32 green = u32(arena.byte(from + 1)) >> 4, blue = u32(arena.byte(from)) >> 4;
        arena.setWord(to, std::uint16_t(blue | (red << 8) | (alpha << 12) | (green << 4)));
        from += 4;
        to += 2;
    }
}

namespace
{
constexpr u32 kKeyColour = 0x568388;        // the 16-bit colour that is no pixel
}

/* 0x50a020: 1555 into 4444, opaque, the key colour nothing. */
void frontend::eashapes::convert1555To4444(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.word(from);
        if (pixel == arena.dword(kKeyColour))
        {
            arena.setWord(to, 0);
        }
        else
        {
            const u32 blue = (pixel >> 1) & 0xf;
            const u32 rest = (((pixel >> 12) & 0xf) << 8) | 0xf000 | (((pixel >> 7) & 0xf) << 4);
            arena.setWord(to, std::uint16_t(blue | rest));
        }
        from += 2;
        to += 2;
    }
}

/* 0x50a0a0: 8888's colour into 565 in the low half of a dword, the alpha kept. */
void frontend::eashapes::convert8888To8565(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.dword(from);
        from += 4;
        arena.setDword(to, (pixel & 0xff000000) | (((pixel & 0xf80000) >> 8) + ((pixel >> 3) & 0x1f) + ((pixel & 0xfc00) >> 5)));
        to += 4;
    }
}

namespace
{
constexpr u32 kCurrentClut = 0x568390;
}

/* 0x50a100: palette indices into 888, by the palette at 0x568390. */
void frontend::eashapes::indexTo888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    const u32 clut = arena.dword(kCurrentClut);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 colour = (u32(arena.byte(from)) << 2) + clut;
        arena.setByte(to + 2, arena.byte(colour + 2));
        ++from;
        arena.setByte(to + 1, arena.byte(colour + 1));
        arena.setByte(to, arena.byte(colour));
        to += 3;
    }
}

/* 0x50a150: 565 into 888. */
void frontend::eashapes::convert565To888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.word(from);
        arena.setByte(to, std::uint8_t((pixel & 0x1f) << 3));
        arena.setByte(to + 1, std::uint8_t(((pixel >> 5) & 0x3f) << 2));
        arena.setByte(to + 2, std::uint8_t(((pixel >> 11) & 0x1f) << 3));
        from += 2;
        to += 3;
    }
}

/* 0x50a1e0: 8888 into 888. */
void frontend::eashapes::convert8888To888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        arena.setByte(to, arena.byte(from));
        arena.setByte(to + 1, arena.byte(from + 1));
        arena.setByte(to + 2, arena.byte(from + 2));
        from += 4;
        to += 3;
    }
}

/* 0x50a240: 1555 into 8888, opaque, the key colour nothing. */
void frontend::eashapes::convert1555To8888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.word(from);
        if (pixel == arena.dword(kKeyColour))
            arena.setDword(to, 0);
        else
            arena.setDword(to, (((pixel >> 5) & 0x1f) << 11) | (((pixel >> 10) & 0x1f) << 19) | 0xff000000 | ((pixel & 0x1f) << 3));
        from += 2;
        to += 4;
    }
}

/* 0x50a2b0: 565 into 8888, opaque, the key colour nothing. */
void frontend::eashapes::convert565To8888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.word(from);
        if (pixel == arena.dword(kKeyColour))
        {
            arena.setDword(to, 0);
        }
        else
        {
            const u32 rest = (((pixel >> 11) & 0x1f) << 19) | 0xff000000 | (((pixel >> 5) & 0x3f) << 10);
            arena.setDword(to, ((pixel & 0x1f) << 3) | rest);
        }
        from += 2;
        to += 4;
    }
}

/* 0x50a330: 4444 into 8888, each nibble doubled. */
void frontend::eashapes::convert4444To8888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 pixel = arena.word(from);
        const u32 a = (pixel >> 12) & 0xf, r = (pixel >> 8) & 0xf, g = (pixel >> 4) & 0xf, b = pixel & 0xf;
        arena.setDword(to, ((g | (g << 4)) << 8) | ((a | (a << 4)) << 24) | ((r | (r << 4)) << 16) | b | (b << 4));
        from += 2;
        to += 4;
    }
}

/* 0x50a3c0: a dword with a 1555 colour low and the alpha on top, into 8888. */
void frontend::eashapes::convert8555To8888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 alpha = arena.byte(from + 3), pixel = arena.word(from);
        arena.setDword(to, (((pixel >> 5) & 0x1f) << 11) | (((pixel >> 10) & 0x1f) << 19) | (alpha << 24) | ((pixel & 0x1f) * 8));
        from += 4;
        to += 4;
    }
}

/* 0x50a440: a dword with a 565 colour low and the alpha on top, into 8888. */
void frontend::eashapes::convert8565To8888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    if (!positive(count))
        return;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 alpha = arena.byte(from + 3), pixel = arena.word(from);
        arena.setDword(to, (((pixel >> 11) & 0x1f) << 19) | (alpha << 24) | (((pixel >> 5) & 0x3f) << 10) | ((pixel & 0x1f) * 8));
        from += 4;
        to += 4;
    }
}

/* 0x50a4c0: 888 into 8888, opaque. */
void frontend::eashapes::convert888To8888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        arena.setDword(to, (u32(arena.byte(from + 1)) << 8) | (u32(arena.byte(from + 2)) << 16) | 0xff000000 | arena.byte(from));
        from += 3;
        to += 4;
    }
}

/* 0x50afc0: palette indices into 16 bits by the table at [0x9f09b0], index 0xff no
 * pixel; a dword at a time on a dword's boundary. */
void frontend::eashapes::spanTo16Keyed(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    s32 left = s32(count);
    const u32 table = arena.dword(0x9f09b0);
    const auto colourOf = [&](std::uint8_t index) { return arena.dword(table + u32(index) * 4); };
    // A misaligned start goes a pixel at a time, as far as the first 0xff.
    if ((to & 3) != 0)
    {
        --left;
        while (left >= 0)
        {
            const std::uint8_t index = arena.byte(from);
            if (index == 0xff)
                break;
            arena.setWord(to, std::uint16_t(colourOf(index)));
            ++from;
            to += 2;
            --left;
        }
        ++left;
    }
    left -= 2;
    while (left >= 0)
    {
        const std::uint8_t first = arena.byte(from), second = arena.byte(from + 1);
        if (first == 0xff)
        {
            if (second != 0xff)
            {
                arena.setWord(to + 2, std::uint16_t(colourOf(second)));
            }
        }
        else
        {
            const u32 firstColour = colourOf(first);
            if (second == 0xff)
                arena.setWord(to, std::uint16_t(firstColour));
            else
                arena.setDword(to, (firstColour & 0xffff) | (colourOf(second) << 16));
        }
        from += 2;
        to += 4;
        left -= 2;
    }
    left += 2;
    --left;
    while (left >= 0)
    {
        const std::uint8_t index = arena.byte(from);
        if (index == 0xff)
            break;
        arena.setWord(to, std::uint16_t(colourOf(index)));
        ++from;
        to += 2;
        --left;
    }
}

namespace
{

/* A span through the converter or blitter `target`, as movdfl, convertShape and the two steps call one:
 * `from`, `to` and `count`.  What they call through is chosen by the conversion tables (kKeyedSpans,
 * kPlainSpans, converterFor's too) and the blitter sets movdfl's callers choose among (kBlitterSets), or is
 * put by the port's code in a set's one blitter for every depth (spanTo16Keyed, fillWords, blendSpanPalette565)
 * and in the two steps' slots, or is the two steps (spanTwoSteps): each called as C++, the MMX set's 8-bit
 * one (the memmove's forward copy with its two addresses swapped) as mix::copiedForward.  None (where a set
 * has no blitter for the window's depth) draws nothing. */
void spanBy(Arena& arena, Span target, u32 from, u32 to, u32 count)
{
    App* const app = arena.app();
    switch (target)
    {
    // The conversions by type.
    case Span::Row565To1555: frontend::renderformats::row565To1555(app, from, to, count); break;
    case Span::Row1555To565: frontend::renderformats::row1555To565(app, from, to, count); break;
    case Span::RowPal8To32: frontend::renderformats::rowPal8To32(app, from, to, count); break;
    case Span::RowPal8To16: frontend::renderformats::rowPal8To16(app, from, to, count); break;
    case Span::RowSwapRedBlue: frontend::renderformats::rowSwapRedBlue(app, from, to, count); break;
    case Span::RowPal4To16: frontend::renderformats::rowPal4To16(app, from, to, count); break;
    case Span::CopyNibbles: frontend::eashapes::copyNibbles(app, from, to, count); break;
    case Span::CopyBytes: frontend::eashapes::copyBytes(app, from, to, count); break;
    case Span::BytesToNibbles: frontend::eashapes::bytesToNibbles(app, from, to, count); break;
    case Span::NibblesToBytes: frontend::eashapes::nibblesToBytes(app, from, to, count); break;
    case Span::Convert565ToIndex: frontend::eashapes::convert565ToIndex(app, from, to, count); break;
    case Span::Convert8888To1555Keyed: frontend::eashapes::convert8888To1555Keyed(app, from, to, count); break;
    case Span::Convert8888To1555: frontend::eashapes::convert8888To1555(app, from, to, count); break;
    case Span::CopyWords: frontend::eashapes::copyWords(app, from, to, count); break;
    case Span::Convert8888To565Keyed: frontend::eashapes::convert8888To565Keyed(app, from, to, count); break;
    case Span::Convert8888To565: frontend::eashapes::convert8888To565(app, from, to, count); break;
    case Span::Convert8888To4444: frontend::eashapes::convert8888To4444(app, from, to, count); break;
    case Span::Convert1555To4444: frontend::eashapes::convert1555To4444(app, from, to, count); break;
    case Span::IndexTo888: frontend::eashapes::indexTo888(app, from, to, count); break;
    case Span::Convert565To888: frontend::eashapes::convert565To888(app, from, to, count); break;
    case Span::CopyTriples: frontend::eashapes::copyTriples(app, from, to, count); break;
    case Span::Convert8888To888: frontend::eashapes::convert8888To888(app, from, to, count); break;
    case Span::Convert1555To8888: frontend::eashapes::convert1555To8888(app, from, to, count); break;
    case Span::Convert565To8888: frontend::eashapes::convert565To8888(app, from, to, count); break;
    case Span::Convert4444To8888: frontend::eashapes::convert4444To8888(app, from, to, count); break;
    case Span::Convert888To8888: frontend::eashapes::convert888To8888(app, from, to, count); break;
    case Span::CopyDwords: frontend::eashapes::copyDwords(app, from, to, count); break;
    // ealibrary's keyed blitters and its moves.
    case Span::CopyNibblesKeyed: frontend::ealibrary::copyNibblesKeyed(app, from, to, count); break;
    case Span::CopyBytesKeyed: frontend::ealibrary::copyBytesKeyed(app, from, to, count); break;
    case Span::CopyWordsKeyed: frontend::ealibrary::copyWordsKeyed(app, from, to, count); break;
    case Span::CopyTriplesKeyed: frontend::ealibrary::copyTriplesKeyed(app, from, to, count); break;
    case Span::CopyLongsKeyed: frontend::ealibrary::copyLongsKeyed(app, from, to, count); break;
    case Span::MemMoveHalfBytes: frontend::ealibrary::memMoveHalfBytes(app, from, to, count); break;
    case Span::MemMoveBytes: frontend::ealibrary::memMoveBytes(app, from, to, count); break;
    case Span::MemMoveWords: frontend::ealibrary::memMoveWords(app, from, to, count); break;
    case Span::MemMoveTriples: frontend::ealibrary::memMoveTriples(app, from, to, count); break;
    case Span::MemMoveLongs: frontend::ealibrary::memMoveLongs(app, from, to, count); break;
    // appfiles's MMX set, and the memmove's forward copy.
    case Span::MixD4Bit: frontend::appfiles::mixD4Bit(app, from, to, count); break;
    case Span::MixD16Bit: frontend::appfiles::mixD16Bit(app, from, to, count); break;
    case Span::MixD24Bit: frontend::appfiles::mixD24Bit(app, from, to, count); break;
    case Span::MixD32Bit: frontend::appfiles::mixD32Bit(app, from, to, count); break;
    case Span::CopiedForward: mix::copiedForward(app, to, from, count); break;
    // The fill's set.
    case Span::FillHalved: frontend::appwindow::fillHalved(app, to, count); break;
    case Span::FillSame: frontend::appwindow::fillSame(app, to, count); break;
    case Span::FillDoubled: frontend::appwindow::fillDoubled(app, to, count); break;
    case Span::FillTriples: frontend::appwindow::fillTriples(app, to, count); break;
    case Span::FillQuadrupled: frontend::appwindow::fillQuadrupled(app, to, count); break;
    case Span::FillWords: frontend::appwindow::fillWords(app, from, to, count); break;
    // The alpha set.
    case Span::Nothing:
        frontend::eashapes::nothing50d6d0(app);
        break;
    case Span::BlendSpanIndexed: frontend::eashapes::blendSpanIndexed(app, from, to, count); break;
    case Span::BlendSpan1555: frontend::eashapes::blendSpan1555(app, from, to, count); break;
    case Span::BlendSpan565: frontend::eashapes::blendSpan565(app, from, to, count); break;
    case Span::BlendSpan888: frontend::eashapes::blendSpan888(app, from, to, count); break;
    case Span::BlendSpan8888: frontend::eashapes::blendSpan8888(app, from, to, count); break;
    case Span::BlendSpanPalette565: frontend::eashapes::blendSpanPalette565(app, from, to, count); break;
    // What the port puts in a set's slots, and the two steps.
    case Span::SpanTo16Keyed: frontend::eashapes::spanTo16Keyed(app, from, to, count); break;
    case Span::SpanTwoSteps: frontend::eashapes::spanTwoSteps(app, from, to, count); break;
    // The palettes' steps (convertColours) that are no table's.
    case Span::Convert8565To8888: frontend::eashapes::convert8565To8888(app, from, to, count); break;
    case Span::Convert8555To8888: frontend::eashapes::convert8555To8888(app, from, to, count); break;
    case Span::Convert8888To8565: frontend::eashapes::convert8888To8565(app, from, to, count); break;
    case Span::None: break;
    }
}

}  // namespace

/* 0x50b080: a span through two converters, by a buffer in the frame: to the middle
 * format by [0xa0b018], then to the window's by [0xa0b014]. */
void frontend::eashapes::spanTwoSteps(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    // The middle format's pixels: the converters take their pixels by arena address.
    const arena::Locals buffer(app, 0x1908);
    const u32 frame = buffer.address();
    spanBy(arena, Span(arena.dword(0xa0b018)), from, frame, count);
    spanBy(arena, Span(arena.dword(0xa0b014)), frame, to, count);
}

// ---------------------------------------------------------------------------
// Palettes and conversion: win\convshp.c
// ---------------------------------------------------------------------------

namespace
{
// The conversions by the type to go from and the type to go to (a type's index by depthIndex, from * 8 + to): the
// keyed ones, and the plain.
constexpr Span kKeyedSpans[64] = {
    Span::CopyNibbles, Span::NibblesToBytes, Span::RowPal4To16, Span::RowPal4To16,
    Span::NibblesToBytes, Span::NibblesToBytes, Span::NibblesToBytes, Span::RowPal4To16,
    Span::BytesToNibbles, Span::CopyBytes, Span::RowPal8To16, Span::RowPal8To16,
    Span::IndexTo888, Span::RowPal8To32, Span::RowPal8To16, Span::RowPal8To16,
    Span::Row1555To565, Span::Row1555To565, Span::CopyWords, Span::Row1555To565,
    Span::Row1555To565, Span::Convert1555To8888, Span::Convert1555To8888, Span::RowSwapRedBlue,
    Span::Convert565ToIndex, Span::Convert565ToIndex, Span::Row565To1555, Span::CopyWords,
    Span::Convert565To888, Span::Convert565To8888, Span::Convert1555To4444, Span::Row565To1555,
    Span::Convert888To8888, Span::Convert888To8888, Span::Convert888To8888, Span::Convert888To8888,
    Span::CopyTriples, Span::Convert888To8888, Span::Convert888To8888, Span::Convert888To8888,
    Span::Convert8888To565Keyed, Span::Convert8888To565Keyed, Span::Convert8888To1555Keyed, Span::Convert8888To565Keyed,
    Span::Convert8888To888, Span::CopyDwords, Span::Convert8888To4444, Span::Convert8888To1555Keyed,
    Span::Convert4444To8888, Span::Convert4444To8888, Span::Convert4444To8888, Span::Convert4444To8888,
    Span::Convert4444To8888, Span::Convert4444To8888, Span::CopyWords, Span::Convert4444To8888,
    Span::RowSwapRedBlue, Span::RowSwapRedBlue, Span::RowSwapRedBlue, Span::RowSwapRedBlue,
    Span::RowSwapRedBlue, Span::RowSwapRedBlue, Span::RowSwapRedBlue, Span::CopyWords,
};
constexpr Span kPlainSpans[64] = {
    Span::CopyNibbles, Span::NibblesToBytes, Span::RowPal4To16, Span::RowPal4To16,
    Span::NibblesToBytes, Span::NibblesToBytes, Span::NibblesToBytes, Span::RowPal4To16,
    Span::BytesToNibbles, Span::CopyBytes, Span::RowPal8To16, Span::RowPal8To16,
    Span::IndexTo888, Span::RowPal8To32, Span::RowPal8To16, Span::RowPal8To16,
    Span::Row1555To565, Span::Row1555To565, Span::CopyWords, Span::Row1555To565,
    Span::Row1555To565, Span::Convert1555To8888, Span::Convert1555To8888, Span::RowSwapRedBlue,
    Span::Convert565ToIndex, Span::Convert565ToIndex, Span::Row565To1555, Span::CopyWords,
    Span::Convert565To888, Span::Convert565To8888, Span::Convert1555To4444, Span::Row565To1555,
    Span::Convert888To8888, Span::Convert888To8888, Span::Convert888To8888, Span::Convert888To8888,
    Span::CopyTriples, Span::Convert888To8888, Span::Convert888To8888, Span::Convert888To8888,
    Span::Convert8888To565, Span::Convert8888To565, Span::Convert8888To1555, Span::Convert8888To565,
    Span::Convert8888To888, Span::CopyDwords, Span::Convert8888To4444, Span::Convert8888To1555,
    Span::Convert4444To8888, Span::Convert4444To8888, Span::Convert4444To8888, Span::Convert4444To8888,
    Span::Convert4444To8888, Span::Convert4444To8888, Span::CopyWords, Span::Convert4444To8888,
    Span::RowSwapRedBlue, Span::RowSwapRedBlue, Span::RowSwapRedBlue, Span::RowSwapRedBlue,
    Span::RowSwapRedBlue, Span::RowSwapRedBlue, Span::RowSwapRedBlue, Span::CopyWords,
};

constexpr u32 kBetweenTypes = 0x568594;     // bytes: the type to go through
constexpr u32 kNeutralClut = 0xa0a814;      // the library's 256 colours
constexpr u32 kClutBuffer = 0xa0ac14;       // a 16-bit palette made here

/* A palette's colours through the converter the code picks among these of this file, as C++. */
void convertColours(App* app, Span converter, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    spanBy(arena, converter, from, to, count);
}
}

/* The answers of 0x50a570's three ends, which it jumps to. */
nfs::u32 frontend::eashapes::depthIndex16(App*)
{
    return 3;
}

nfs::u32 frontend::eashapes::depthIndex32(App*)
{
    return 5;
}

nfs::u32 frontend::eashapes::depthIndex15(App*)
{
    return 2;
}

/* 0x50a570: a pixel format's index in the converters' tables, by its shape type; -1 for none. */
nfs::u32 frontend::eashapes::depthIndex(App* app, u32 type)
{
    switch (type)
    {
    case 0x40: case 0x7a: return 0;
    case 0x41: case 0x7b: return 1;
    case 0x7e: return 2;
    case 0x78: return 3;
    case 0x43: case 0x7f: return 4;
    case 0x7d: return 5;
    case 0x6d: return 6;
    case 0x42: return 7;
    default: return 0xffffffff;
    }
}

/* 0x50a5d0, getclutptr: a shape's palette as 8888, made at edx from whatever its
 * record holds; the neutral palette for a shape with none. */
nfs::u32 frontend::eashapes::clutPointer(App* app, u32 shape, u32 out)
{
    Arena arena(app);
    // A 256-colour row of 16-bit colours, which the converters take by arena address.
    const arena::Locals row(app, 0x200);
    const u32 frame = row.address();
    const u32 record = shapeClut(app, shape);
    if (record == 0)
        return kNeutralClut;
    const u32 data = record + kShapePixels;
    if ((arena.dword(record) & 0xff) == 0x2a)
        return data;
    const u32 count = sar(arena.dword(record + kShapeWidth), 16);
    arena.setDword(out + 0x3fc, 0);
    const u32 type = arena.dword(record) & 0xff;
    switch (type)
    {
    case 0x24:
        frontend::eamisc::paletteFrom8Bits(app, count, data, out);
        break;
    case 0x29:
        convertColours(app, Span::Convert565To8888, data, out, count);
        break;
    case 0x2d:
        convertColours(app, Span::Convert1555To8888, data, out, count);
        break;
    case 0x2c:
        convertColours(app, Span::Convert8565To8888, data, out, count);
        break;
    case 0x2e:
        convertColours(app, Span::Convert8555To8888, data, out, count);
        break;
    case 0x22:
        frontend::eamisc::paletteFrom6Bits(app, count, data, out);
        break;
    case 0x23:
        frontend::renderformats::rowSwapRedBlue(app, data, frame, u32(0x100));
        convertColours(app, Span::Convert1555To8888, frame, out, u32(0x100));
        break;
    default:
        reportError(arena, 0x54f7a8, 0x54f7b8, 0x313, 0x54f7c4, { type });
        break;
    }
    return out;
}

/* 0x50a830, getclut16aptr: the same with the colours in 565, the alpha kept. */
nfs::u32 frontend::eashapes::clut16aPointer(App* app, u32 shape, u32 out)
{
    Arena arena(app);
    // The palette in 8888, which the converters take by arena address.
    const arena::Locals palette(app, 0x400);
    const u32 frame = palette.address();
    const u32 record = shapeClut(app, shape);
    if (record == 0)
    {
        convertColours(app, Span::Convert8888To8565, kNeutralClut, out, u32(0x100));
        return out;
    }
    const u32 data = record + kShapePixels;
    if ((arena.dword(record) & 0xff) == 0x2c)
        return data;
    const u32 count = sar(arena.dword(record + kShapeWidth), 16);
    arena.setDword(out + 0x3fc, 0);
    const u32 type = arena.dword(record) & 0xff;
    switch (type)
    {
    case 0x24:
        frontend::eamisc::paletteFrom8Bits(app, count, data, frame);
        break;
    case 0x29:
        convertColours(app, Span::Convert565To8888, data, frame, count);
        break;
    case 0x2d:
        convertColours(app, Span::Convert1555To8888, data, frame, count);
        break;
    case 0x2e:
        convertColours(app, Span::Convert8555To8888, data, frame, count);
        break;
    case 0x2a:
        convertColours(app, Span::Convert8888To8565, data, out, count);
        return out;
    case 0x22:
        frontend::eamisc::paletteFrom6Bits(app, count, data, frame);
        break;
    case 0x23:
        frontend::renderformats::rowSwapRedBlue(app, data, out, count);
        convertColours(app, Span::Convert565To8888, out, frame, count);
        break;
    default:
        reportError(arena, 0x54f7a8, 0x54f82c, 0x397, 0x54f83c, { type });
        return out;
    }
    convertColours(app, Span::Convert8888To8565, frame, out, count);
    return out;
}

/* 0x50a960: the converter from a shape's type straight to edx, or 0 where there is
 * none; for a shape with a palette going to more than 8 bits, the palette readied too,
 * in 0xa0ac14 at the target's depth. */
frontend::eashapes::Span frontend::eashapes::converterFor(App* app, u32 shape, u32 target, u32 keyed)
{
    Arena arena(app);
    const u32 type = arena.dword(shape) & 0xff;
    const u32 fromIndex = depthIndex(app, type);
    const u32 slot = fromIndex * 8 + depthIndex(app, target);
    const u32 between = arena.byte(kBetweenTypes + slot);
    if (target != between)
        return Span::None;
    const u32 from = depthIndex(app, type) * 8;
    const u32 where = from + depthIndex(app, target);
    const Span converter = where < 64 ? (keyed != 0 ? kKeyedSpans : kPlainSpans)[where] : Span::None;
    const u32 fromDepth = shapeDepth(arena, shape);
    const u32 toDepth = arena.byte(kDepthOfType + (between & 0x7f));
    if (s32(fromDepth) > 8 || s32(toDepth) <= 8)
        return converter;
    const u32 clut = clutPointer(app, shape, kClutBuffer);
    arena.setDword(kCurrentClut, clut);
    const u32 colours = u32(1) << (fromDepth & 31);
    Span convert = Span::None;
    if (target == 0x6d)
        convert = Span::Convert8888To4444;
    else if (toDepth == 0xf)
        convert = keyed != 0 ? Span::Convert8888To1555Keyed : Span::Convert8888To1555;
    else if (toDepth == 0x10)
        convert = keyed != 0 ? Span::Convert8888To565Keyed : Span::Convert8888To565;
    if (convert != Span::None)
        convertColours(app, convert, clut, kClutBuffer, colours);
    return converter;
}

/* 0x50aad0, convertshapetype: a new shape of the type edx, from the shape at eax,
 * through as many types between as it takes (at most 10), each step in memory of its
 * own, freed once the next is made.  ebx asks for keyed colours, ecx for the keyed
 * table of converters.  What is at the end of each is checked: 'PHSC'. */
nfs::u32 frontend::eashapes::convertShape(App* app, u32 shape, u32 target, u32 keyed, u32 mode)
{
    Arena arena(app);
    constexpr u32 kSentinel = 0x50485343;
    // The between-type, kept from the last try; the first try's report prints a slot the code
    // never set: 0 here.
    u32 betweenKept = 0;
    const u32 firstClut = shapeClut(app, shape);
    u32 previous = 0;
    for (u32 tries = 10;;)
    {
        const u32 fromIndex = depthIndex(app, arena.dword(shape) & 0xff);
        const u32 toIndex = depthIndex(app, target);
        if (s32(fromIndex) < 0)
            reportError(arena, 0x54f7a8, 0x54f868, 0x3fb, 0x54f87c, { arena.dword(shape) & 0xff });
        if (s32(toIndex) < 0)
            reportError(arena, 0x54f7a8, 0x54f868, 0x3fd, 0x54f8b4, { betweenKept });
        const u32 tableFrom = depthIndex(app, arena.dword(shape) & 0xff) * 8;
        const u32 tableWhere = tableFrom + depthIndex(app, target);
        const Span convert = tableWhere < 64 ? (mode != 0 ? kKeyedSpans : kPlainSpans)[tableWhere] : Span::None;
        const u32 betweenFrom = depthIndex(app, arena.dword(shape) & 0xff) * 8;
        const u32 betweenWhere = betweenFrom + depthIndex(app, target);
        const u32 between = arena.byte(kBetweenTypes + betweenWhere);
        betweenKept = between;
        if (between == 0)
            reportError(arena, 0x54f7a8, 0x54f868, 0x409, 0x54f8fc, { arena.dword(shape) & 0xff, target });

        const u32 fromDepth = shapeDepth(arena, shape);
        const u32 toDepth = arena.byte(kDepthOfType + (between & 0x7f));
        const u32 width = sar(arena.dword(shape + kShapeWidth), 16);
        const u32 height = sar(arena.dword(shape + kShapeHeight), 16);
        const u32 stride = frontend::debugscreen::shapeRowBytes(app, shape);
        const u32 rowBytes = sar((width * roundedDepth(toDepth) + 7) & ~u32(7), 3);

        // A palette's shape going to more than 8 bits: its colours at the new depth.
        if (s32(fromDepth) <= 8 && s32(toDepth) > 8)
        {
            const u32 colours = u32(1) << (fromDepth & 31);
            if (keyed != 0)
            {
                for (u32 i = 0; s32(i) < s32(colours); ++i)
                    arena.setDword(kClutBuffer + i * 4, arena.dword(u32(arena.byte(0x56ae64 + i)) * 4 + kNeutralClut));
                arena.setDword(kCurrentClut, kClutBuffer);
            }
            else
                arena.setDword(kCurrentClut, clutPointer(app, firstClut, kClutBuffer));
            Span step = Span::None;
            if (target == 0x6d)
                step = Span::Convert8888To4444;
            else if (toDepth == 0xf)
                step = mode != 0 ? Span::Convert8888To1555Keyed : Span::Convert8888To1555;
            else if (toDepth == 0x10)
                step = mode != 0 ? Span::Convert8888To565Keyed : Span::Convert8888To565;
            if (step != Span::None)
                convertColours(app, step, arena.dword(kCurrentClut), kClutBuffer, colours);
            keyed = 0;
        }

        // The new shape's memory named "<from>to<to>".
        const std::string name = crt::host::format(app, 0x54f970, arena::Words{fromDepth, toDepth});
        const u32 pixelBytes = height * rowBytes;
        arena.setDword(kErrorFile, 0x54f7a8);
        arena.setDword(kErrorFunction, 0x54f868);
        arena.setDword(kErrorLine, 0x43e);
        const u32 made = ea::host::reserved(app, name.c_str(), pixelBytes + 0x14, arena.dword(kMemoryPool));
        arena.setDword(made + pixelBytes + 0x10, kSentinel);

        arena.setDword(made, between & 0xff);
        arena.setWord(made + 4, std::uint16_t(width));
        arena.setWord(made + 6, std::uint16_t(height));
        arena.setWord(made + 8, arena.word(shape + 8));
        arena.setWord(made + 0xa, arena.word(shape + 0xa));
        // Each read before its write: the memory made may be where the shape was.
        const u32 flagsLow = arena.dword(shape + 0xc) & 0xfff;
        arena.setWord(made + 0xc, arena.word(made + 0xc) & 0xf000);
        arena.setDword(made + 0xc, arena.dword(made + 0xc) | flagsLow);
        const u32 flagsHigh = arena.dword(shape + 0xc) & 0xfff0000;
        arena.setWord(made + 0xe, arena.word(made + 0xe) & 0xf000);
        const u32 header = arena.dword(made + 0xc) | flagsHigh;
        arena.setDword(made + 0xc, header);

        u32 from = shape + kShapePixels, to = made + kShapePixels;
        for (u32 row = 0; s32(row) < s32(height); ++row)
        {
            spanBy(arena, convert, from, to, width);
            to += rowBytes;
            from += stride;
        }
        if (arena.dword(made + pixelBytes + 0x10) != kSentinel)
        {
            reportError(arena, 0x54f7a8, 0x54f868, 0x461,
                        0x54f978, { width, height, fromDepth, width, height, toDepth });
        }
        if (previous != 0)
        {
            ea::purgeBlock(app, previous);
        }
        shape = made;
        previous = made;
        if ((arena.dword(made) & 0xff) == target || --tries == 0)
            return made;
    }
}

// ---------------------------------------------------------------------------
// movdfl: win\movdfl.c
// ---------------------------------------------------------------------------

/* 0x50b0b0, movdfl: a shape drawn at edx, ebx through the blitter set `blitters` -- by depth, or the
 * one `fixed` for all (None for none) --, a type to draw it as (`type`, 0 for the window's), and how keyed
 * the set is -- clipped to the window, converted as it goes where there is a converter and first
 * where there is not. */
nfs::u32 frontend::eashapes::moveShape(App* app, u32 shape, u32 x, u32 y, Blitters blitters, Span fixed,
                                  u32 type)
{
    return moveShapeOf(app, &app->getMemory<std::uint8_t>(shape), shape, x, y, blitters, fixed, type);
}

namespace
{

// A blitter set: the span of each window depth (4, 8, 15, 16, 24 and 32 bits), and how keyed it is (0 not,
// 1 keyed, 2 colours with the converters of the keyed table, 3 alpha).
struct BlitterSet
{
    Span byDepth[6];
    u32 keyed;
};

constexpr BlitterSet kBlitterSets[] = {
    // EabKeyed
    { { Span::CopyNibblesKeyed, Span::CopyBytesKeyed, Span::CopyWordsKeyed, Span::CopyWordsKeyed,
        Span::CopyTriplesKeyed, Span::CopyLongsKeyed }, 0 },
    // EabMemMove
    { { Span::MemMoveHalfBytes, Span::MemMoveBytes, Span::MemMoveWords, Span::MemMoveWords,
        Span::MemMoveTriples, Span::MemMoveLongs }, 0 },
    // Mmx
    { { Span::MixD4Bit, Span::CopiedForward, Span::MixD16Bit, Span::MixD16Bit, Span::MixD24Bit,
        Span::MixD32Bit }, 2 },
    // Fill
    { { Span::FillHalved, Span::FillSame, Span::FillDoubled, Span::FillDoubled, Span::FillTriples,
        Span::FillQuadrupled }, 0 },
    // Alpha
    { { Span::Nothing, Span::BlendSpanIndexed, Span::BlendSpan1555, Span::BlendSpan565, Span::BlendSpan888,
        Span::BlendSpan8888 }, 3 },
};

/* movdfl's body: the shape's header -- its type's dword, the width and height in the upper halves of
 * the dwords at +2 and +4 -- read at `header` in host memory, `shape` its address for the converters
 * and its pixels (+0x10). */
u32 moveShapeOf(App* app, const std::uint8_t* header, u32 shape, u32 x, u32 y,
                Blitters blitters, Span fixedSpan, u32 type)
{
    Arena arena(app);
    const BlitterSet& set = kBlitterSets[int(blitters)];
    constexpr u32 kFirstStep = 0xa0b018, kSecondStep = 0xa0b014;
    const auto headerDword = [&](u32 offset) {
        u32 value;
        std::memcpy(&value, header + offset, sizeof value);
        return value;
    };
    const auto depthOfShape = [&] { return u32(arena.byte(kDepthOfType + (headerDword(0) & 0x7f))); };
    // The blitter.  A window depth not in the table sets none, and the code would call what its
    // frame held in the slot; the port's window is one of the table's depths, and 0 here.
    Span blitterKept = Span::None;
    if (depthOfShape() == 0)
        reportError(arena, 0x54f9ac, 0x54f9bc, 0x26, 0x54f9c4, { headerDword(0) & 0xff });
    Span fixed = fixedSpan;
    u32 wanted = arena.byte(kWindowType);
    arena.setDword(kFirstStep, 0);
    if (type != 0)
        wanted = type;
    if (wanted == 0)
        reportError(arena, 0x54f9ac, 0x54f9bc, 0x2f, 0x54f9ec, { wanted });
    u32 converted = 0;
    if (fixed == Span::None && (headerDword(0) & 0xff) != wanted)
    {
        const u32 keyedConverter = set.keyed == 2 ? 0 : 1;
        fixed = frontend::eashapes::converterFor(app, shape, wanted, keyedConverter);
        if (fixed == Span::None)
        {
            const u32 mode = set.keyed == 2 ? 0 : 1;
            const u32 keyed = set.keyed == 1 ? 1 : 0;
            converted = frontend::eashapes::convertShape(app, shape, wanted, keyed, mode);
            shape = converted;
            header = &app->getMemory<std::uint8_t>(converted);
        }
        else if (set.keyed != 2)
        {
            arena.setDword(kFirstStep, u32(fixed));
            fixed = Span::None;
        }
    }

    u32 from = shape + kShapePixels;
    u32 width = sar(headerDword(kShapeWidth), 16);
    const u32 heightWord = headerDword(kShapeHeight);
    const u32 depth = roundedDepth(depthOfShape());
    const u32 rowBytes = sar(width * depth, 3);
    u32 fromSkip = frontend::debugscreen::host::shapeRowBytes(app, header) - rowBytes;
    u32 height = sar(heightWord, 16);

    u32 result = arena.dword(kClipTop) - y;
    if (positive(result))
    {
        from += rowBytes * result;
        y += result;
        height -= result;
    }
    result = y + height - arena.dword(kClipBottom);
    if (positive(result))
        height -= result;
    result = arena.dword(kClipLeft) - x;
    if (positive(result))
    {
        const u32 skipped = sar(result * depth, 3);
        from += skipped;
        width -= result;
        x += result;
        fromSkip += skipped;
    }
    result = x + width - arena.dword(kClipRight);
    if (positive(result))
    {
        width -= result;
        fromSkip += sar(result * depth, 3);
    }

    if (positive(width) && positive(height))
    {
        const u32 pixels = arena.dword(kWindowPixels);
        const u32 fromBytes = sar(depth * width, 3);
        const u32 toBytes = sar(roundedDepth(arena.byte(kWindowDepth)) * width, 3);
        u32 to = arena.dword(arena.dword(kRowOffsets) + (y << 2)) + arena.dword(arena.dword(kColumnOffsets) + (x << 2));
        const u32 toSkip = arena.dword(kWindowStride) - toBytes;

        if (fixed != Span::None)
            blitterKept = fixed;
        else
        {
            switch (arena.byte(kWindowDepth))
            {
            case 4: blitterKept = set.byDepth[0]; break;
            case 8: blitterKept = set.byDepth[1]; break;
            case 0xf: blitterKept = set.byDepth[2]; break;
            case 0x10: blitterKept = set.byDepth[3]; break;
            case 0x18: blitterKept = set.byDepth[4]; break;
            case 0x20: blitterKept = set.byDepth[5]; break;
            default: break;
            }
            if (arena.dword(kFirstStep) != 0)
            {
                arena.setDword(kSecondStep, u32(blitterKept));
                blitterKept = Span::SpanTwoSteps;
            }
        }
        const Span blitter = blitterKept;
        const u32 toStep = toBytes + toSkip, fromStep = fromBytes + fromSkip;

        if (arena.dword(kWindowPolled) != 0)
        {
            // The window's owner is let at the messages every so many pixels.
            u32 sinceLast = 0;
            for (u32 rows = height; rows != 0; --rows)
            {
                spanBy(arena, blitter, from, pixels + to, width);
                result = fromStep;
                to += toStep;
                from += fromStep;
                sinceLast += width;
                const u32 every = arena.dword(0x5643ec);
                if (s32(sinceLast) > s32(every))
                {
                    sinceLast = 0;
                    result = frontend::appfiles::windowReshow(app);
                    if (result == 0)
                        return 0;
                }
            }
        }
        else if (toSkip == 0 && fromSkip == 0 && blitter != Span::SpanTwoSteps)
        {
            // Without gaps: one long span.
            spanBy(arena, blitter, from, pixels + to, width * height);
            result = toBytes * height;
            from += height * fromBytes;
        }
        else
        {
            for (u32 rows = height; rows != 0; --rows)
            {
                spanBy(arena, blitter, from, pixels + to, width);
                result = toStep;
                to += toStep;
                from += fromStep;
            }
        }
    }

    if (converted != 0)
        result = ea::purgeBlock(app, converted);
    return result;
}

}  // namespace

// ---------------------------------------------------------------------------
// Text: font\textpc.c
// ---------------------------------------------------------------------------

/* 0x50b540: a string's next byte: `pointer` moved past it. */
nfs::u32 frontend::eashapes::nextByte(const std::uint8_t*& pointer)
{
    return *pointer++;
}

/* 0x50b560: a character's glyph number by the font's table, for ' ' to 0x7f. */
nfs::u32 frontend::eashapes::charWidthEntry(App* app, u32 character)
{
    Arena arena(app);
    if (s32(character) < 0x20 || s32(character) > 0x7f)
        return character;
    return arena.word(character * 2 + 0x568594);
}

/* 0x50b580: a string's next character: two bytes with the top bit of the first set,
 * else one, through 0x50b560. */
nfs::u32 frontend::eashapes::nextChar(App* app, const std::uint8_t*& pointer)
{
    const u32 first = *pointer++;
    if ((first & 0x80) != 0)
        return ((first << 8) | *pointer++) & 0xffff;
    return charWidthEntry(app, first) & 0xffff;
}

namespace
{
constexpr u32 kFontPalette = 0x567280;      // the 16 ARGBs of the font's nibbles, then its blend table
constexpr u32 kFontColours = 0x567228;      // the 16 colours plotted
constexpr u32 kFontColour = 0x567220;
}

/* 0x50b5c0: a line of a 4-bit font in alpha: a fast loop for 15 and 16 bits fully
 * inside the window, 0x5239ec for 8 bits, and else plotted pixel by pixel.  Stack: the
 * first row, the width and height in pixels, the bytes a row. */
void frontend::eashapes::textAlpha(App* app, u32 x, u32 y, u32 fontShape, u32 xOffset,
                                     u32 firstRow, u32 width, u32 height, u32 stride)
{
    Arena arena(app);
    u32 font = fontShape + kShapePixels + firstRow * stride + sar(xOffset - sar(xOffset, 31), 1);
    const u32 rowBytes = sar(width + 1, 1);
    const u32 palette = arena.dword(kFontPalette);
    const auto colourOf = [&](u32 nibble) { return arena.dword(palette + nibble * 4); };

    const auto inside = [&] {
        if (arena.byte(kWindowLocked) != 0)
            return false;
        if (s32(x) < s32(arena.dword(kClipLeft)) || s32(x) >= s32(arena.dword(kClipRight)))
            return false;
        if (s32(y) < s32(arena.dword(kClipTop)) || s32(y) >= s32(arena.dword(kClipBottom)))
            return false;
        const u32 right = x + width;
        if (s32(right) < s32(arena.dword(kClipLeft)) || s32(right) >= s32(arena.dword(kClipRight)))
            return false;
        const u32 bottom = y + height;
        if (s32(bottom) < s32(arena.dword(kClipTop)) || s32(bottom) >= s32(arena.dword(kClipBottom)))
            return false;
        return true;
    };

    if (inside())
    {
        const u32 skip = stride - rowBytes;
        const std::uint8_t depth = arena.byte(kWindowDepth);
        if (depth == 0x10 || depth == 0xf)
        {
            const bool is565 = depth == 0x10;
            u32 row = y, rows = height;
            const auto blendNibble = [&](u32 to, u32 nibble) {
                u32 argb = colourOf(nibble);
                if (argb < kVisibleFrom)
                    return;
                if (argb < kOpaqueFrom)
                    argb = is565 ? blendOver565(arena.word(to), argb) : blendOver1555(arena.word(to), argb);
                arena.setWord(to, std::uint16_t(is565 ? packTo565(argb) : packTo1555(argb)));
            };
            do
            {
                u32 to = arena.dword(arena.dword(kColumnOffsets) + x * 4) + arena.dword(arena.dword(kRowOffsets) + row * 4)
                    + arena.dword(kWindowPixels);
                u32 bytes = rowBytes;
                do
                {
                    blendNibble(to, u32(arena.byte(font)) >> 4);
                    to += 2;
                    blendNibble(to, arena.byte(font) & 0xf);
                    to += 2;
                    ++font;
                } while (--bytes != 0);
                ++row;
                font += skip;
            } while (--rows != 0);
            return;
        }
        if (depth == 8)
        {
            const u32 toSkip = arena.dword(kWindowStride) - rowBytes * 2;
            const u32 rowAt = arena.dword(arena.dword(kRowOffsets) + (y << 2));
            const u32 to = arena.dword(kWindowPixels) + rowAt + x;
            // 0x5239ec's seven words, as the code pushes them for it.
            u32 words[] = { palette + 0x40, font, to, rowBytes, height, skip, toSkip };
            frontend::debugscreen::blend4To8(app, words);
            return;
        }
    }

    if (!positive(height))
        return;
    const u32 skip = stride - rowBytes, lastRow = y + height;
    u32 column = 0;
    for (u32 row = y; s32(row) < s32(lastRow); ++row)
    {
        column = 0;
        if (positive(width))
        {
            do
            {
                const u32 packed = arena.byte(font);
                ++font;
                const u32 high = sar(packed, 4), low = packed & 0xf;
                if (high != 0)
                {
                    frontend::debugscreen::putPixel(app, x + column, row, colourOf(high));
                }
                if (low != 0)
                {
                    frontend::debugscreen::putPixel(app, x + 1 + column, row, colourOf(low));
                }
                column += 2;
            } while (s32(column) < s32(width));
        }
        font += skip;
    }
}

/* 0x50ba90: the same plotted by 0x523b00 from the font's own colours. */
void frontend::eashapes::textPlotted(App* app, u32 x, u32 y, u32 fontShape, u32 xOffset,
                                       u32 firstRow, u32 width, u32 height, u32 stride)
{
    Arena arena(app);
    if (!positive(height))
        return;
    const u32 half = sar(xOffset - sar(xOffset, 31), 1);
    u32 line = fontShape + kShapePixels + stride * firstRow;
    const u32 lastRow = y + height;
    u32 row = y;
    do
    {
        u32 font = line + half;
        u32 column = 0;
        if (positive(width))
        {
            do
            {
                const u32 packed = arena.byte(font);
                ++font;
                const u32 high = sar(packed, 4), low = packed & 0xf;
                if (high != 0)
                {
                    frontend::debugscreen::writePixel(app, x + column, row,
                                                                     arena.dword(high * 4 + kFontColours));
                }
                if (low != 0)
                {
                    frontend::debugscreen::writePixel(app, x + 1 + column, row,
                                                                     arena.dword(low * 4 + kFontColours));
                }
                column += 2;
            } while (s32(column) < s32(width));
        }
        line += stride;
        ++row;
    } while (s32(row) < s32(lastRow));
}

/* 0x50bb80: a line of a 1-bit font: a byte of its mask at a time through what plots
 * eight pixels of this depth.  Stack: the first row, the width and height in bits, the
 * bytes a row. */
nfs::u32 frontend::eashapes::textMono(App* app, u32 x, u32 y, u32 font, u32 bitOffset,
                                    u32 rowWord, u32 widthWord, u32 heightWord, u32 strideWord)
{
    Arena arena(app);
    u32 width = widthWord;
    u32 height = heightWord;
    // What plots eight pixels at the window's depth (0x50c220, 0x50c270, 0x50c2c0, 0x50c350):
    // the next eight's place.
    std::uint8_t plotDepth = 0;
    switch (arena.byte(kWindowDepth))
    {
    case 8: plotDepth = 8; break;
    case 0xf:
    case 0x10: plotDepth = 16; break;
    case 0x18: plotDepth = 24; break;
    case 0x20: plotDepth = 32; break;
    default:
        reportError(arena, 0x54fa18, 0x54fa28, 0xf1, 0x54fa34, { arena.byte(kWindowDepth) });
        return 0;
    }
    const auto plot = [&](u32 bits, u32 colour, u32 to) -> u32 {
        switch (plotDepth)
        {
        case 8: return plotMask8(app, bits, colour, to);
        case 16: return plotMask16(app, bits, colour, to);
        case 24: return plotMask24(app, bits, colour, to);
        default: return plotMask32(app, bits, colour, to);
        }
    };
    const u32 clipLeft = arena.dword(kClipLeft);
    const u32 leftClip = s32(x) < s32(clipLeft) ? clipLeft - x : 0;
    u32 row = s32(y) < s32(arena.dword(kClipTop)) ? arena.dword(kClipTop) - y : 0;
    if (s32(x + width) > s32(arena.dword(kClipRight)))
        width = arena.dword(kClipRight) - x;
    if (s32(height + y) > s32(arena.dword(kClipBottom)))
        height = arena.dword(kClipBottom) - y;
    if (s32(width) < 0 || s32(height) < 0 || s32(leftClip) >= s32(width))
        return leftClip;
    if (s32(row) >= s32(height))
        return leftClip;
    const u32 stride = strideWord;
    const u32 aligned = leftClip & ~u32(7);
    u32 line = font + kShapePixels + (rowWord + row) * stride + sar(bitOffset + aligned, 3);
    const u32 rowAt = arena.dword(arena.dword(kRowOffsets) + (y + row) * 4);
    x += aligned;
    u32 to = arena.dword(kWindowPixels) + rowAt + arena.dword(arena.dword(kColumnOffsets) + 4) * x;
    width -= aligned;
    const u32 wholeBytes = sar(width, 3);
    const u32 restBits = width - (wholeBytes << 3);
    const std::uint8_t firstMask = std::uint8_t(sar(0xff, unsigned(leftClip & 7)));
    const std::uint8_t lastMask = std::uint8_t(0xff << (std::uint8_t(8 - std::uint8_t(restBits)) & 31));
    for (;;)
    {
        const u32 thisRow = row;
        ++row;
        if (s32(thisRow) >= s32(height))
        {
            return thisRow;
        }
        std::uint8_t mask = firstMask;
        u32 source = line;
        u32 at = to;
        if (wholeBytes != 0)
        {
            at = plot(u32(arena.byte(source) & firstMask), arena.dword(kFontColour), at);
            mask = 0xff;
            ++source;
            for (u32 bytes = wholeBytes - 1; bytes != 0; --bytes)
            {
                const u32 bits = arena.byte(source);
                ++source;
                at = plot(bits, arena.dword(kFontColour), at);
            }
        }
        if (restBits != 0)
            plot(u32(arena.byte(source) & mask & lastMask), arena.dword(kFontColour), at);
        line += stride;
        to += arena.dword(kWindowStride);
    }
}

/* 0x50bdf0: for each palette index and each of 16 ARGBs, the index nearest the ARGB
 * over that colour: the table the 8-bit blitter works from. */
nfs::u32 frontend::eashapes::blendTable(App* app, u32 table, u32 palette)
{
    Arena arena(app);
    const u32 colours = table;
    std::uint8_t red[256], green[256], blue[256];
    for (u32 i = 0; i != 256; ++i)
    {
        const u32 colour = arena.dword(kNeutralClut + i * 4);
        red[i] = std::uint8_t(colour >> 16);
        green[i] = std::uint8_t(colour >> 8);
        blue[i] = std::uint8_t(colour);
    }
    const auto over = [](std::int32_t under, std::int32_t show, std::int32_t top) {
        const std::int32_t value = under * show / 0xff + top;
        return value > 0xff ? 0xff : value;
    };
    for (u32 index = 0; index != 256; ++index)
    {
        for (u32 k = 0; k != 16; ++k)
        {
            const u32 colour = colours + k * 4;
            const std::int32_t alpha = arena.byte(colour + 3);
            u32 nearest = index;
            if (alpha != 0)
            {
                const std::int32_t show = 0xff - alpha;
                const std::int32_t r = over(red[index], show, arena.byte(colour + 2));
                const std::int32_t g = over(green[index], show, arena.byte(colour + 1));
                const std::int32_t b = over(blue[index], show, arena.byte(colour));
                nearest = frontend::ealibrary::colourPack(app, (u32(alpha) << 24) | (u32(r) << 16) | (u32(g) << 8) | u32(b));
            }
            arena.setByte(palette + ((k << 8) | index), std::uint8_t(nearest));
        }
    }
    return 3 * 256;
}

/* 0x50bfd0: the font's 16 ARGBs, a colour faded in over alpha; the blend table for 8 bits. */
nfs::u32 frontend::eashapes::fadeTable(App* app, u32 colour)
{
    Arena arena(app);
    const u32 table = arena.dword(kFontPalette);
    const u32 argb = colourToArgb(app, colour);
    const std::int32_t blue = argb & 0xff, green = (argb >> 8) & 0xff, red = (argb >> 16) & 0xff;
    for (std::int32_t i = 0; i != 16; ++i)
    {
        const u32 entry = table + u32(i) * 4;
        arena.setByte(entry + 3, std::uint8_t(i * 0xff / 0xf));
        arena.setByte(entry + 2, std::uint8_t(i * red / 0xf));
        arena.setByte(entry + 1, std::uint8_t(i * green / 0xf));
        arena.setByte(entry, std::uint8_t(i * blue / 0xf));
    }
    if (arena.byte(kWindowDepth) > 8)
        return table + 0x40;
    return blendTable(app, table, arena.dword(kFontPalette) + 0x40);
}

namespace
{
/* Whether 0x50c180 calls nothing: neither colours given nor a fade. */
bool textPaletteCallsNothing(App* app)
{
    return arena::at(app, 0x5672a4) == 0 && !(arena::at(app, 0x56720c) != 0 && arena::at(app, 0x567208) == 4);
}
}

/* 0x50c0d0, inittextdraw: the font's tables made and filled, its blitter chosen.  No result of
 * its own: what 0x50c180 gives back, which where it calls nothing is the block just made (0 if
 * none was). */
nfs::u32 frontend::eashapes::initTextDraw(App* app)
{
    Arena arena(app);
    u32 made = 0;
    if (arena.dword(kFontPalette) == 0)
    {
        constexpr u32 kBytes = 0x1040;
        arena.setDword(0x567284, kBytes);
        arena.setDword(kErrorFile, 0x54fa18);
        arena.setDword(kErrorFunction, 0x54fa60);
        arena.setDword(kErrorLine, 0x150);
        made = ea::reserved(app, u32(0x54fa70), kBytes, arena.dword(kMemoryPool));
        arena.setDword(kFontPalette, made);
    }
    const bool paletteCalledNothing = textPaletteCallsNothing(app);
    const u32 coloured = textPalette(app);
    const u32 result = paletteCalledNothing ? made : coloured;
    ealibrary::GlyphDraw blitter = ealibrary::GlyphDraw::Alpha;
    if (arena.dword(0x567208) == 1)
        blitter = ealibrary::GlyphDraw::Mono;
    else if (arena.dword(0x56720c) == 0)
        blitter = ealibrary::GlyphDraw::Plotted;
    arena.setDword(0x567288, u32(blitter));
    return result;
}

/* 0x50c180: the font's colours for its kind: copied where they are given, faded where not.  No
 * result of its own: what 0x50bdf0 or 0x50bfd0 gives back, 0 for none (and where it calls
 * nothing, which its thunk does). */
nfs::u32 frontend::eashapes::textPalette(App* app)
{
    Arena arena(app);
    if (arena.dword(0x5672a4) != 0)
    {
        ea::moveMemory(app, arena.dword(kFontPalette), kFontColours, u32(0x40));
        if (arena.byte(kWindowDepth) > 8)
            return 0;
        const u32 table = arena.dword(kFontPalette);
        return blendTable(app, table, table + 0x40);
    }
    if (arena.dword(0x56720c) != 0 && arena.dword(0x567208) == 4)
        return fadeTable(app, arena.dword(kFontColour));
    return 0;
}

/* 0x50c1e0: the font's tables given back.  No result: purgememadr's, or with no tables eax as
 * it came, which its thunk does. */
nfs::u32 frontend::eashapes::freeTextDraw(App* app)
{
    Arena arena(app);
    const u32 table = arena.dword(kFontPalette);
    u32 left = 0;
    if (table != 0)
    {
        left = ea::purgeBlock(app, table);
        arena.setDword(kFontPalette, 0);
        arena.setDword(0x567284, 0);
    }
    arena.setDword(0x567288, 0);
    return left;
}

/* 0x50c220, 0x50c270, 0x50c2c0, 0x50c350: the set bits of al's eight pixels at
 * ebx in the colour edx, at 8, 16, 24 and 32 bits; the next eight's place. */
nfs::u32 frontend::eashapes::plotMask8(App* app, u32 bits, u32 colour, u32 to)
{
    Arena arena(app);
    for (u32 pixel = 0; pixel != 8; ++pixel)
        if ((bits & (0x80 >> pixel)) != 0)
            arena.setByte(to + pixel, std::uint8_t(colour));
    return to + 8;
}

nfs::u32 frontend::eashapes::plotMask16(App* app, u32 bits, u32 colour, u32 to)
{
    Arena arena(app);
    for (u32 pixel = 0; pixel != 8; ++pixel)
        if ((bits & (0x80 >> pixel)) != 0)
            arena.setWord(to + pixel * 2, std::uint16_t(colour));
    return to + 0x10;
}

nfs::u32 frontend::eashapes::plotMask24(App* app, u32 bits, u32 colour, u32 to)
{
    Arena arena(app);
    for (u32 pixel = 0; pixel != 8; ++pixel)
        if ((bits & (0x80 >> pixel)) != 0)
        {
            arena.setByte(to + pixel * 3 + 1, std::uint8_t(colour >> 8));
            arena.setByte(to + pixel * 3 + 2, std::uint8_t(colour));
            arena.setByte(to + pixel * 3, std::uint8_t(colour >> 16));
        }
    return to + 0x18;
}

nfs::u32 frontend::eashapes::plotMask32(App* app, u32 bits, u32 colour, u32 to)
{
    Arena arena(app);
    for (u32 pixel = 0; pixel != 8; ++pixel)
        if ((bits & (0x80 >> pixel)) != 0)
            arena.setDword(to + pixel * 4, colour);
    return to + 0x20;
}

/* 0x50c3a0, getargb: a colour of the current window's depth as an ARGB. */
nfs::u32 frontend::eashapes::colourToArgb(App* app, u32 colour)
{
    Arena arena(app);
    const std::uint8_t depth = arena.byte(kWindowDepth);
    if (depth == 0xf)
    {
        if ((colour & 0xffff0000) != 0)
            reportError(arena, 0x54fa7c, 0x54fa8c, 0x90, 0x54fa94, { depth, colour, colour });
        const u32 alpha = (colour & 0x8000) != 0 ? 0xff : 0;
        return (alpha << 24) | ((sar(colour, 10) & 0x1f) << 19) | ((sar(colour, 5) & 0x1f) << 11) | ((colour & 0x1f) << 3);
    }
    if (depth == 0x10)
    {
        if ((colour & 0xffff0000) != 0)
            reportError(arena, 0x54fa7c, 0x54fa8c, 0xa4, 0x54faf4, { depth, colour, colour });
        const u32 alpha = colour != 0 ? 0xff : 0;
        return (alpha << 24) | ((sar(colour, 11) & 0x1f) << 19) | ((sar(colour, 5) & 0x3f) << 10) | ((colour & 0x1f) << 3);
    }
    if (depth == 0x18 || depth == 0x20)
        return colour;
    if (s32(colour) < 0 || s32(colour) >= 0x100)
        reportError(arena, 0x54fa7c, 0x54fa8c, 0xb8, 0x54fb54, { arena.byte(kWindowDepth), colour, colour });
    return arena.dword(colour * 4 + kNeutralClut);
}

/* 0x50c584: a key's handler called, at most one at a time, by the code in al or, with
 * al 0, the scan code in ah; the tables hold the handler's number, 0 for none. */
nfs::u32 frontend::eashapes::dispatchKey(App* app, u32 code)
{
    constexpr u32 kNotInHandler = 0x56879a;
    Arena arena(app);
    const u32 key = code;
    const u32 free = arena.dword(kNotInHandler) - 1;
    arena.setDword(kNotInHandler, free);
    u32 number = 0;
    if (free == 0)
    {
        if (std::uint8_t(key) != 0)
            number = arena.byte((key & 0x7f) + 0x568694);
        else
        {
            u32 scan = (key >> 8) & 0xff;
            if (s32(scan) >= 0x84)
                scan = 0x84;
            number = arena.byte(scan + 0x568714);
        }
        if (number != 0)
        {
            // The handlers registerKey was given: eamisc::debugKeysBind's six (none reads the key or its
            // number, eax and edx at the call).
            switch (DebugKey(arena.dword((number - 1) * 4 + 0x56879e)))
            {
            case DebugKey::ViewerFirst: eamisc::debugKeyViewerFirst(app); break;
            case DebugKey::ViewerSecond: eamisc::debugKeyViewerSecond(app); break;
            case DebugKey::Pause: eamisc::debugKeyPause(app); break;
            case DebugKey::ExitConfirm: ealibrary::exitConfirm(app); break;
            case DebugKey::Screenshot: eamisc::debugKeyScreenshot(app); break;
            case DebugKey::DisplayFlag: eamisc::debugKeyDisplayFlag(app); break;
            default: break;
            }
            arena.setDword(kNotInHandler, arena.dword(kNotInHandler) + 1);
            return 0;
        }
    }
    arena.setDword(kNotInHandler, arena.dword(kNotInHandler) + 1);
    return key;
}

/* 0x50c5d4: a handler given a number, a free one or its own, and the key eax set to it. */
nfs::u32 frontend::eashapes::registerKey(App* app, u32 key, DebugKey handlerKey)
{
    const u32 handler = u32(handlerKey);
    Arena arena(app);
    constexpr u32 kHandlers = 0x56879e;
    u32 number = 0;
    for (u32 i = 0; i != 0x40; ++i)
    {
        const u32 slot = kHandlers + i * 4;
        if (arena.dword(slot) == handler)
        {
            number = i + 1;
            break;
        }
        if (arena.word(slot) == 0)
        {
            arena.setDword(slot, handler);
            number = i + 1;
            break;
        }
    }
    if (number == 0)
    {
        return handler;
    }
    if (std::uint8_t(key) != 0)
    {
        if (s32(key) <= 0x7f)
            arena.setByte(key + 0x568694, std::uint8_t(number));
    }
    else
    {
        const u32 scan = (key >> 8) & 0xff;
        if (s32(scan) <= 0x84)
            arena.setByte(scan + 0x568714, std::uint8_t(number));
    }
    return number;
}

// ---------------------------------------------------------------------------
// Spans in alpha, drawn by 0x50db30
// ---------------------------------------------------------------------------

/* 0x50d6e0: ARGBs over palette indices, each result the nearest index. */
void frontend::eashapes::blendSpanIndexed(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    do
    {
        const std::uint8_t alpha = arena.byte(from + 3);
        if (alpha != 0)
        {
            u32 blended = colourToArgb(app, u32(arena.byte(to)));
            if ((blended & 0xff000000) != 0)
            {
                const u32 under = blended;
                const u32 show = std::uint8_t(0xff - alpha);
                const u32 red = std::uint8_t(arena.byte(from + 2) + sar(((under >> 16) & 0xff) * show, 8));
                const u32 green = std::uint8_t(arena.byte(from + 1) + sar(((under >> 8) & 0xff) * show, 8));
                const u32 blue = std::uint8_t(arena.byte(from) + sar((under & 0xff) * show, 8));
                blended = (green << 8) | (red << 16) | blue;
            }
            const u32 index = frontend::ealibrary::colourPack(app, blended);
            arena.setByte(to, std::uint8_t(index));
        }
        ++to;
        from += 4;
    } while (--count != 0);
}

/* 0x50d7e0: ARGBs over 1555 pixels. */
void frontend::eashapes::blendSpan1555(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    do
    {
        u32 argb = arena.dword(from);
        if (argb >= kVisibleFrom)
        {
            if (argb < kOpaqueFrom)
                argb = blendOver1555(arena.word(to), argb);
            arena.setWord(to, std::uint16_t(packTo1555(argb)));
        }
        to += 2;
        from += 4;
    } while (--count != 0);
}

/* 0x50d880: ARGBs over 565 pixels. */
void frontend::eashapes::blendSpan565(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    do
    {
        u32 argb = arena.dword(from);
        if (argb >= kVisibleFrom)
        {
            if (argb < kOpaqueFrom)
                argb = blendOver565(arena.word(to), argb);
            arena.setWord(to, std::uint16_t(packTo565(argb)));
        }
        to += 2;
        from += 4;
    } while (--count != 0);
}

/* 0x50d910: ARGBs over 888 pixels. */
void frontend::eashapes::blendSpan888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    do
    {
        const std::uint8_t alpha = arena.byte(from + 3);
        if (alpha != 0)
        {
            const u32 show = std::uint8_t(0xff - alpha);
            const std::uint8_t two = std::uint8_t(arena.byte(from + 2) + sar(arena.byte(to + 2) * show, 8));
            const std::uint8_t one = std::uint8_t(arena.byte(from + 1) + sar(arena.byte(to + 1) * show, 8));
            const std::uint8_t zero = std::uint8_t(arena.byte(from) + sar(arena.byte(to) * show, 8));
            arena.setByte(to + 1, one);
            arena.setByte(to + 2, two);
            arena.setByte(to, zero);
        }
        to += 3;
        from += 4;
    } while (--count != 0);
}

/* 0x50d9c0: ARGBs over ARGBs; over nothing, the ARGB as it is. */
void frontend::eashapes::blendSpan8888(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    do
    {
        const std::uint8_t alpha = arena.byte(from + 3);
        if (alpha != 0)
        {
            std::uint8_t two = arena.byte(from + 2), one = arena.byte(from + 1), zero = arena.byte(from);
            std::uint8_t outAlpha = alpha;
            const std::uint8_t underAlpha = arena.byte(to + 3);
            if (underAlpha != 0)
            {
                const u32 show = std::uint8_t(0xff - alpha);
                two = std::uint8_t(two + sar(arena.byte(to + 2) * show, 8));
                one = std::uint8_t(one + sar(arena.byte(to + 1) * show, 8));
                zero = std::uint8_t(zero + sar(arena.byte(to) * show, 8));
                outAlpha = std::uint8_t(0xff - sar(show * (0xff - u32(underAlpha)), 8));
            }
            arena.setByte(to + 3, outAlpha);
            arena.setByte(to + 2, two);
            arena.setByte(to + 1, one);
            arena.setByte(to, zero);
        }
        to += 4;
        from += 4;
    } while (--count != 0);
}

/* 0x50daa0: palette indices over 565 pixels, by a palette of the alpha over 565 at
 * [0xa0b020] (0x50a830's). */
void frontend::eashapes::blendSpanPalette565(App* app, u32 from, u32 to, u32 count)
{
    Arena arena(app);
    do
    {
        const u32 scaled = u32(arena.byte(from)) * 4;
        u32 shown = arena.dword(arena.dword(0xa0b020) + scaled);
        ++from;
        if (shown >= kVisibleFrom)
        {
            if (shown < kOpaqueFrom)
            {
                const u32 argb = shown;
                const u32 pixel = arena.word(to);
                const u32 spread = ((pixel << 16) & 0xf8000000) + (pixel & 0x1f) + ((pixel & 0x7e0) << 8);
                const std::uint64_t product = std::uint64_t(spread) * ((~argb) >> 24);
                const u32 low = u32(product), high = u32(product >> 32);
                shown = argb + ((high << 8) & 0xf800) + ((low >> 16) & 0x7e0) + ((low >> 8) & 0x1f);
            }
            arena.setWord(to, std::uint16_t(shown));
        }
        to += 2;
    } while (--count != 0);
}

/* 0x50db30: a shape in alpha by movdfl with the alpha set: an 8-bit one on a
 * 16-bit window through its palette and 0x50daa0. */
void frontend::eashapes::drawAlphaShape(App* app, u32 shape, u32 x, u32 y)
{
    Arena arena(app);
    // The shape's palette in 565, whose address goes into the game's data (0xa0b020) for the blit.
    const arena::Locals palette(app, 0x400);
    const u32 frame = palette.address();
    Span blitter16 = Span::None;
    u32 type = 0x7d;
    if (shapeDepth(arena, shape) == 8 && arena.byte(kWindowDepth) == 0x10)
    {
        arena.setDword(0xa0b020, clut16aPointer(app, shape, frame));
        blitter16 = Span::BlendSpanPalette565;
        type = 0x7b;
    }
    moveShape(app, shape, x, y, Blitters::Alpha, blitter16, type);
}

}
