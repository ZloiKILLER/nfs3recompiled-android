#include "native_frontend_renderformats.h"
#include "native_ea_memory.h"
#include "native_ea_files.h"
#include "native_frontend.h"
#include "native_graphics.h"
#include <nfs3hp.h>
#include <SDL3/SDL.h>

/* What the voodoo2a path reaches of the code above 0x504000, decompiled:
 *
 *   the 2D pixels   win/convshp.c's assembler loops, a row of a shape from one
 *                   format to another, out of the conversion table at 0x568394
 *                   (0x50a960, 0x50aad0), and the palette's bytes at driver
 *                   start (0x503e50);
 *   the display     0x5089d0, the mode request: the screen function's own
 *                   (graphics::videoModeSet);
 *   the font        the two allocator entries of the font table at 0x569038 that
 *                   the voodoo2a path calls, and two words of a font's record.
 *
 * All of the game's state stays in arena memory.  Each loop leaves in eax what its
 * assembler does (the pointer past the row).
 *
 * Each function is a typed core in frontend::renderformats (native_frontend_renderformats.h).  The typed cores
 * of other files are called as C++. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;

/* The palette of a shape going to 16 bits: 16-bit entries, a pair of pixels read
 * as a dword two bytes below the higher pixel's, its lower half then overwritten
 * with the lower pixel's. */
constexpr u32 kPalette16 = 0xa0ac14;
constexpr u32 kPalette32Pointer = 0x568390;  // the palette of a shape going to 32 bits

/* One pixel, or two side by side in a dword: `upper` the bits above blue. */
u32 pixels565To1555(u32 pixels, u32 upper, u32 blue)
{
    return ((pixels & upper) >> 1) | (pixels & blue);
}

u32 pixels1555To565(u32 pixels, u32 upper, u32 blue)
{
    return ((pixels & upper) << 1) | (pixels & blue);
}

u32 pixelsSwapRedBlue(u32 pixels)
{
    return ((pixels & 0x7c007c00) >> 10) | (pixels & 0x83e083e0) | ((pixels & 0x001f001f) << 10);
}

/* A count gone below zero, as `js` after its sub reads it. */
bool below(u32 count)
{
    return s32(count) < 0;
}

/* A row of 16-bit pixels through `convert`, 0x5040b8 and 0x504133: one pixel
 * first to bring the destination to four bytes, then two at a time, then what is
 * left.  It leaves eax past the source, edx past the destination, ebx below zero. */
u32 row16(Arena& arena, u32 source, u32 destination, u32 count, u32 upper, u32 blue,
            u32 (*convert)(u32, u32, u32))
{
    if ((destination & 2) != 0 && s32(count) >= 1)
    {
        arena.setWord(destination, std::uint16_t(convert(arena.word(source), upper, blue)));
        source += 2;
        destination += 2;
        count -= 1;
    }
    count -= 2;
    while (!below(count))
    {
        arena.setDword(destination, convert(arena.dword(source), upper | (upper << 16), blue | (blue << 16)));
        source += 4;
        destination += 4;
        count -= 2;
    }
    count += 1;
    while (!below(count))
    {
        arena.setWord(destination, std::uint16_t(convert(arena.word(source), upper, blue)));
        source += 2;
        destination += 2;
        count -= 1;
    }
    return source;
}

}  // namespace

/* 0x5040b8: a row of 16-bit pixels from 5:6:5 to 1:5:5:5. */
nfs::u32 frontend::renderformats::row565To1555(App* app, u32 source, u32 destination, u32 count)
{
    Arena arena(app);
    return row16(arena, source, destination, count, 0xffc0, 0x1f, pixels565To1555);
}

/* 0x504133: a row of 16-bit pixels from 1:5:5:5 to 5:6:5. */
nfs::u32 frontend::renderformats::row1555To565(App* app, u32 source, u32 destination, u32 count)
{
    Arena arena(app);
    return row16(arena, source, destination, count, 0x7fe0, 0x1f, pixels1555To565);
}

/* 0x5042c4: a row of 16-bit pixels with red and blue changed over, two at a time
 * and then the one left. */
nfs::u32 frontend::renderformats::rowSwapRedBlue(App* app, u32 source, u32 destination, u32 count)
{
    Arena arena(app);
    count -= 2;
    while (!below(count))
    {
        arena.setDword(destination, pixelsSwapRedBlue(arena.dword(source)));
        count -= 2;
        source += 4;
        destination += 4;
    }
    count += 1;
    while (!below(count))
    {
        arena.setWord(destination, std::uint16_t(pixelsSwapRedBlue(arena.word(source))));
        count -= 1;
        source += 2;
        destination += 2;
    }
    return source;
}

/* 0x5041ae: a row of 8-bit pixels to 32 bits through the palette at [0x568390]:
 * one pixel at least, however small the count. */
nfs::u32 frontend::renderformats::rowPal8To32(App* app, u32 source, u32 destination, u32 count)
{
    Arena arena(app);
    const u32 palette = arena.dword(kPalette32Pointer);
    bool more;
    do
    {
        const u32 index = arena.byte(source);
        more = s32(count) > 1;
        count -= 1;
        source += 1;
        destination += 4;
        arena.setDword(destination - 4, arena.dword(palette + index * 4));
    } while (more);
    return source;
}

namespace
{

/* The palette's entries for two pixels: `high`'s the upper half of a dword, `low`'s
 * the lower. */
u32 palettePair(const Arena& arena, u32 high, u32 low)
{
    return u32(arena.word(high * 2 + kPalette16)) << 16 | arena.word(low * 2 + kPalette16);
}

}  // namespace

/* 0x5041d0: a row of 8-bit pixels to 16 bits: four at a time when the destination
 * is on four bytes, then one at a time.  It reads the next four bytes ahead, the
 * two lower ones before the two pixels are written and the two upper after. */
void frontend::renderformats::rowPal8To16(App* app, u32 source, u32 destination, u32 count)
{
    Arena arena(app);
    u32 first = 0, second = 0, third = 0, fourth = 0;
    count -= 4;
    if ((destination & 2) == 0 && !below(count))
    {
        second = arena.byte(source + 1);
        first = arena.byte(source);
        fourth = arena.byte(source + 3);
        third = arena.byte(source + 2);
        do
        {
            const u32 lowPair = palettePair(arena, second, first);
            const u32 highPair = palettePair(arena, fourth, third);
            source += 4;
            destination += 8;
            first = arena.byte(source);
            third = arena.byte(source + 2);
            arena.setDword(destination - 8, lowPair);
            arena.setDword(destination - 4, highPair);
            second = arena.byte(source + 1);
            count -= 4;
            fourth = arena.byte(source + 3);
        } while (!below(count));
    }
    count += 3;
    while (!below(count))
    {
        third = arena.byte(source);
        source += 1;
        arena.setWord(destination, arena.word(third * 2 + kPalette16));
        destination += 2;
        count -= 1;
    }
}

/* 0x504335: a row of 4-bit pixels to 16 bits, each byte's high nibble first: two
 * bytes at a time when the destination is on four bytes and four pixels are left,
 * then a byte at a time, then a last nibble.  Only the two-bytes loop reads its
 * bytes in first: not entered, the source is not looked at and pixels of 0 go out,
 * as the original's do.  edx keeps its upper half until a pair is made: it came in
 * as the destination. */
nfs::u32 frontend::renderformats::rowPal4To16(App* app, u32 source, u32 destination, u32 count)
{
    Arena arena(app);
    u32 current = 0, next = 0, pair = destination;
    count -= 4;
    if ((destination & 2) == 0 && !below(count))
    {
        current = arena.byte(source);
        next = arena.byte(source + 1);
        do
        {
            pair = palettePair(arena, current >> 4, current & 0xf);
            const u32 nextPair = palettePair(arena, next >> 4, next & 0xf);
            source += 2;
            destination += 8;
            current = arena.byte(source);
            next = arena.byte(source + 1);
            arena.setDword(destination - 8, pair);
            arena.setDword(destination - 4, nextPair);
            count -= 4;
        } while (!below(count));
    }
    count += 2;
    while (!below(count))
    {
        pair = palettePair(arena, current >> 4, current & 0xf);
        source += 1;
        destination += 4;
        current = arena.byte(source);
        arena.setDword(destination - 4, pair);
        count -= 2;
    }
    count += 1;
    if (!below(count))
    {
        current &= 0xf;
        arena.setWord(destination, std::uint16_t(arena.word(current * 2 + kPalette16)));
    }
    return current;
}

namespace
{

/* A palette entry: the three bytes after `at` turned round, alpha full whatever the
 * byte at `at` was. */
u32 argbAfter(const Arena& arena, u32 at)
{
    const u32 v = arena.dword(at);
    return (v << 24) | ((v & 0xff00) << 8) | ((v >> 8) & 0xff00) | (v >> 24) | 0xff000000;
}

}  // namespace

/* 0x50425d: `count` palette entries of three bytes each to ARGB words: four at a
 * time, each two of them read before they are written, then one at a time. */
void frontend::renderformats::rowRgb24ToArgb(App* app, u32 entries, u32 destination, u32 count)
{
    Arena arena(app);
    u32 at = entries - 1;
    count -= 4;
    while (!below(count))
    {
        const u32 entry0 = argbAfter(arena, at);
        const u32 entry1 = argbAfter(arena, at + 3);
        arena.setDword(destination, entry0);
        arena.setDword(destination + 4, entry1);
        const u32 entry2 = argbAfter(arena, at + 6);
        const u32 entry3 = argbAfter(arena, at + 9);
        arena.setDword(destination + 8, entry2);
        arena.setDword(destination + 12, entry3);
        count -= 4;
        at += 12;
        destination += 16;
    }
    count += 3;
    while (!below(count))
    {
        arena.setDword(destination, argbAfter(arena, at));
        count -= 1;
        at += 3;
        destination += 4;
    }
}

/* ---- The display ---- */

/* 0x5089d0: the display mode eax x edx x ebx.  The screen's functions are in place from the driver's start on
 * (0x4f8830, before the graphics start, for every driver), so the screen's function does it all; the rest of the
 * original, DirectDraw's (win\initgrf.c: the defaults, the mode looked for and looked for again), never runs. */
nfs::u32 frontend::renderformats::setDisplayMode(App* app, u32 width, u32 height, u32 depth)
{
    return graphics::videoModeSet(app, width, height, depth);
}

namespace
{

/* ---- The font's allocator ---- */

constexpr u32 kErrorFile = 0x552190, kErrorFunction = 0x552194, kErrorLine = 0x552198;
constexpr u32 kFontFile = 0x550780;         // "font\fontpc.c"
constexpr u32 kFontFunction = 0x550790;     // "FONT_softfalloc"
constexpr u32 kFontMemoryName = 0x5507a0;   // "THRASHFONT"
constexpr u32 kFontAllocLine = 0x127;
constexpr u32 kFontHeap = 0x5643f4;

}  // namespace

/* 0x518f80, the font table's +0x14: `bytes` of the font's heap, with the place the
 * game's messages name set first. */
nfs::u32 frontend::renderformats::fontAlloc(App* app, u32 bytes)
{
    Arena arena(app);
    arena.setDword(kErrorFile, kFontFile);
    arena.setDword(kErrorLine, kFontAllocLine);
    const u32 heap = arena.dword(kFontHeap);
    arena.setDword(kErrorFunction, kFontFunction);
    // The game's code hands it the function's name in ecx too, as it stored it just before, which
    // reservememadr does not read.
    return ea::reserved(app, kFontMemoryName, bytes, heap);
}

/* 0x518fc0, the font table's +0x18: free, a jmp to it, so what it leaves is left.
 * It runs a return slot lower on the stack than from the jmp, which it does not see. */
nfs::u32 frontend::renderformats::fontFree(App* app, u32 block)
{
    return ea::purgeBlock(app, block);
}

/* 0x525b80: two words of a font's record, 0 and 0 as 0x519f10 makes it. */
nfs::u32 frontend::renderformats::fontSetOrigin(App* app, u32 font, u32 second, u32 first)
{
    Arena arena(app);
    arena.setDword(font + 0x50, first);
    arena.setDword(font + 0x4c, second);
    return font;
}

}
