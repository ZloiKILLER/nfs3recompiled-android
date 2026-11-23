#include "native_raceload.h"
#include "port_shapes.h"
#include "port_thrash.h"
#include "port_thrash.h"
#include "native_ea_memory.h"
#include "native_graphics.h"
#include "crt.h"
#include "native_vertices.h"
#include "native_ea_formats.h"
#include "native_frontend_eashapes.h"
#include "native_game.h"
#include "port_sound_speech.h"

#include <cstdint>
#include <optional>
#include <type_traits>

/* The resizing's steps and places are the game's x87 arithmetic, each sum,
 * product and quotient rounded as the control word has it (single precision) and kept
 * as a float where the code stores one: nothing here may be fused. */
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

/* The game's shapes, rewritten (port_shapes.h): the FSH shapes of the menus'
 * art and of a race's textures turned into pixels, the menus' art made one
 * texture a shape, found by name and drawn.
 *
 * An FSH shape is a record of its own: its format byte, its width and height
 * as words at +4 and +6, its pixels from +0x10 -- 4 bits a pixel (0x7a), 8
 * through a palette (0x7b), 1555 (0x7e), 565 (0x78), 4444 (0x6d) or 8888
 * (0x7d).  What it becomes is the format the driver is asked for: 2 (8 bits),
 * 3 or 11 (1555), 4 (565), 6 (8888) or 7 (4444); a converter for each pair
 * the game knows copies it over, most of them resized to the texture's size
 * as they go, and says in a word whether the pixels have alpha.
 *
 * The integer arithmetic is the game's to the bit -- its packing of the
 * colours, its pixels left as they come out of a register's low half -- and
 * the x87's is too, operation by operation (__CHP's chop toward 0 where the
 * code calls it, the control word's rounding where it stores straight).  The
 * records stay where the game keeps them: the art's shapes at 0x8b48c0, each
 * one's entry (its texture) at 0x8b5090, the quad they are drawn with at
 * 0x563ab0.
 */
namespace nfs3hp
{
namespace port
{
namespace shapes
{

namespace
{

using F = nfs::Float;

uint8_t byteAt(App* app, u32 at) { return app->getMemory<uint8_t>(at); }
uint16_t wordAt(App* app, u32 at) { return app->getMemory<uint16_t>(at); }
u32 dwordAt(App* app, u32 at) { return app->getMemory<u32>(at); }
float floatAt(App* app, u32 at) { return app->getMemory<float>(at); }
void putByte(App* app, u32 at, uint8_t value) { app->getMemory<uint8_t>(at) = value; }
void putWord(App* app, u32 at, uint16_t value) { app->getMemory<uint16_t>(at) = value; }
void putDword(App* app, u32 at, u32 value) { app->getMemory<u32>(at) = value; }
void putFloat(App* app, u32 at, float value) { app->getMemory<float>(at) = value; }

/* A word of a record, signed, as the code reads one (a dword two bytes
 * before it, shifted down). */
int32_t sword(App* app, u32 at) { return int16_t(wordAt(app, at)); }

/* a + b and a times b, wrapping, as the registers have them. */
int32_t plus(int32_t a, int32_t b) { return int32_t(u32(a) + u32(b)); }
int32_t times(int32_t a, int32_t b) { return int32_t(u32(a) * u32(b)); }

/* v halved toward 0 (mov eax, v; sar edx, 0x1f; sub eax, edx; sar eax, 1). */
int32_t halved(int32_t v) { return int32_t(u32(v) - u32(v >> 31)) >> 1; }

// An FSH shape's header.
constexpr u32 kShapeWidth = 4, kShapeHeight = 6, kShapePixels = 0x10;

// The game's variables these read and write.
constexpr u32 kArtPalette = 0x563a88;      // the palette of an 8-bit shape being converted
constexpr u32 kKeyBlack = 0x7a3a6c;        // the driver keys black: a pixel of none is kept apart
constexpr u32 kDriverFlags = 0x7a3a58;     // 1 << the driver's type: 2 softtria, 0x40 Direct3D
constexpr u32 kInRace = 0x559234;          // the menus are a race's pause screens
constexpr u32 kMenuArt = 0x559228;         // the menus' art, an FSH
constexpr u32 kArtShapes = 0x8b48c0;       // 100 of 0x14: size, the game's 32-pixel counts and offset, first entry, end
constexpr u32 kArtShapeCount = 0x8b7628;
constexpr u32 kArtEntries = 0x8b5090;        // 0x320 of 0xc: a record's entry -- its texture, size 0 (the whole shape)
constexpr u32 kArtEntryCount = 0x8b762c;
constexpr u32 kArtTextures = 0x563b34;     // 13 rows of 10 of the menus' textures
constexpr u32 kArtTexturesUsed = 0x563d44;
constexpr u32 kCorners = 0x563ab0;         // the art's quad: 4 corners of 0x20 -- x, y, z, w, colour, clip code
constexpr u32 kCornerBytes = 0x20;
constexpr u32 kShapeDepth = 0x563aa8, kShapeW = 0x563aac;  // each corner's z and w, floats
constexpr u32 kClipFar = 0x7d34f8, kClipLeft = 0x7d34fc, kClipBottom = 0x7d3500, kClipTop = 0x7d3504;
constexpr u32 kClipRight = 0x7d350c;       // the clip's rectangle: a float's bits, compared as integers

// What is not theirs: the render states, the clipper, EA's keys.
constexpr u32 kShapeBufferTag = 0x5495c4;

u32 corner(u32 i) { return kCorners + i * kCornerBytes; }

/* ---- The x87's arithmetic of the resizing ---- */

/* fild a; fild b; fdivp: a over b, kept as a float (fstp). */
float ratio(int32_t a, int32_t b) { return float(fp::div(F(a), F(b))); }

/* fild n; fmul [step]; __CHP; fistp: n steps along, toward 0. */
int32_t stepped(int32_t n, float step) { return chopped<int32_t>(fp::mul(F(n), F(step))); }

/* fld [place]; __CHP; fistp. */
int32_t whole(float place) { return chopped<int32_t>(F(place)); }

/* fld [place]; fadd [step]; fstp [place]. */
float advanced(float place, float step) { return float(fp::add(F(place), F(step))); }

/* fild a; fstp [f]; fild b; fdivr [f]; fistp: a as a float over b, rounded
 * as the control word says. */
int32_t wholeRatio(int32_t a, int32_t b)
{
    return fp::toInteger<int32_t>(fp::div(F(float(F(a))), F(b)));
}

/* fild c; fild d; fdivp; fmul [f]; fistp: c over d, times a as a float. */
int32_t wholeRatioTimes(int32_t c, int32_t d, int32_t a)
{
    return fp::toInteger<int32_t>(fp::mul(fp::div(F(c), F(d)), F(float(F(a)))));
}

/* ---- The alpha scans: 0 every pixel opaque, 1 some fully clear (keyed), 2
 * some in between ---- */

// 0x4d18e0, 4444: the top nibble.
int32_t alphaOf4444(App* app, u32 at, int32_t outer, int32_t inner)
{
    bool keyed = false;
    for (int32_t i = 0; i < outer; ++i)
        for (int32_t j = 0; j < inner; ++j, at += 2)
        {
            const u32 alpha = wordAt(app, at) & 0xf000;
            if (alpha == 0xf000)
                continue;
            if (alpha != 0)
                return 2;
            keyed = true;
        }
    return keyed ? 1 : 0;
}

// 0x4d1950, 8888: the top byte.
int32_t alphaOf8888(App* app, u32 at, int32_t outer, int32_t inner)
{
    bool keyed = false;
    for (int32_t i = 0; i < outer; ++i)
        for (int32_t j = 0; j < inner; ++j, at += 4)
        {
            const u32 alpha = dwordAt(app, at) & 0xff000000;
            if (alpha == 0xff000000)
                continue;
            if (alpha != 0)
                return 2;
            keyed = true;
        }
    return keyed ? 1 : 0;
}

/* 0x4d19b0, 4 bits: a pixel of 0 is a keyed shape.  The row's loop never
 * counts its columns -- it goes on to the first such pixel however far that
 * is, and only a width of 0 ends a row. */
int32_t alphaOfNibbles(App* app, u32 at, int32_t width, int32_t rows)
{
    for (int32_t row = 0; row < rows; ++row)
        for (u32 column = 0;; column += 2, ++at)
        {
            const u32 end = int32_t(column) < int32_t(width & 1) ? u32(width) + 1 : u32(width);
            if (end == 0)
                break;
            const uint8_t pair = byteAt(app, at);
            if (!(pair & 0x0f) || !(pair & 0xf0))
                return 1;
        }
    return 0;
}

/* 0x4d1a00, 8 bits through the palette: index 0xff, or a colour of alpha 0,
 * is a keyed pixel; with no palette, 2. */
int32_t alphaOfPaletted(App* app, u32 at, int32_t outer, int32_t inner)
{
    if (dwordAt(app, kArtPalette) == 0)
        return 2;
    bool keyed = false;
    for (int32_t i = 0; i < outer; ++i)
        for (int32_t j = 0; j < inner; ++j, ++at)
        {
            const uint8_t index = byteAt(app, at);
            if (index == 0xff)
            {
                keyed = true;
                continue;
            }
            const uint8_t alpha = byteAt(app, dwordAt(app, kArtPalette) + u32(index) * 4 + 3);
            if (alpha == 0)
                keyed = true;
            else if (alpha < 0xff)
                return 2;
        }
    return keyed ? 1 : 0;
}

// 0x4d1a90, 1555: a pixel without its top bit.
int32_t alphaOf1555(App* app, u32 at, int32_t outer, int32_t inner)
{
    for (int32_t i = 0; i < outer; ++i)
        for (int32_t j = 0; j < inner; ++j, at += 2)
            if (!(byteAt(app, at + 1) & 0x80))
                return 1;
    return 0;
}

// 0x4d1ad0, 565: the key colours 0x7c0 and 0x7e0.
int32_t alphaOf565(App* app, u32 at, int32_t outer, int32_t inner)
{
    for (int32_t i = 0; i < outer; ++i)
        for (int32_t j = 0; j < inner; ++j, at += 2)
        {
            const uint16_t pixel = wordAt(app, at);
            if (pixel == 0x7c0 || pixel == 0x7e0)
                return 1;
        }
    return 0;
}

/* ---- The converters: shape pixels `from` (srcW by srcH) into texture
 * pixels `to` (dstW by dstH); `flag` the word that says whether they have
 * alpha ---- */

typedef void (*Converter)(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW,
                          int32_t dstH, u32* flag);

/* The copy most converters make: down `dstH` rows and across `dstW`, each
 * pixel the source's at the sizes' ratios times its place, toward 0 -- the
 * column's a float stepped along the row.  `pixel` converts the source's
 * pixel at `at` into `out` and says how many bytes it wrote. */
template <class Pixel>
void resized(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
             u32 bytes, Pixel pixel)
{
    const float across = ratio(srcW, dstW);
    const float down = ratio(srcH, dstH);
    for (int32_t y = 0; y < dstH; ++y)
    {
        const u32 row = from + u32(stepped(y, down)) * u32(srcW) * bytes;
        float x = 0.0f;
        for (int32_t i = 0; i < dstW; ++i)
        {
            to += pixel(row + u32(whole(x)) * bytes, to);
            x = advanced(x, across);
        }
    }
}

/* A row of 4-bit pixels' bytes: half its width, rounded up. */
int32_t nibbleRow(int32_t width)
{
    return halved(int32_t((width & 1) ? u32(width) + 1 : u32(width)));
}

/* Pixel x of a row of 4-bit ones: the low half of byte x / 2 for an odd x,
 * the high half for an even one. */
uint8_t nibbleAt(App* app, u32 row, int32_t x)
{
    const uint8_t pair = byteAt(app, row + u32(halved(x)));
    return (x & 1) ? pair & 0xf : pair >> 4;
}

/* The 8888 key colours, a shape's transparent pixels. */
bool keyed8888(u32 pixel) { return pixel == 0xff00f800 || pixel == 0xff00fb00; }
bool keyed565(uint16_t pixel) { return pixel == 0x7c0 || pixel == 0x7e0; }
bool keyed1555(uint16_t pixel) { return pixel == 0x83e0 || pixel == 0x83c0; }

// 0x4d1b20: 4444 as it is, resized; alpha where a pixel's is 0.
void same4444(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
              u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        if (!(byteAt(app, at + 1) & 0xf0))
            *flag = 1;
        putWord(app, out, wordAt(app, at));
        return 2u;
    });
}

/* 0x4d1c00: 8888 as it is, resized; alpha with any pixel at all (the code
 * compares the top byte, in place, with 0xff). */
void same8888(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
              u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 4, [&](u32 at, u32 out) {
        if ((dwordAt(app, at) & 0xff000000) != 0xff)
            *flag = 1;
        putDword(app, out, dwordAt(app, at));
        return 4u;
    });
}

// 0x4d1ce0: 8 bits as they are, resized; alpha with index 0xff.
void same8(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
           u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 1, [&](u32 at, u32 out) {
        if (byteAt(app, at) == 0xff)
            *flag = 1;
        putByte(app, out, byteAt(app, at));
        return 1u;
    });
}

// 0x4d1db0: 565 as it is, resized; no alpha.
void same565(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
             u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        putWord(app, out, wordAt(app, at));
        return 2u;
    });
}

/* 0x4d1e60: 1555 as it is, resized; alpha where a pixel's bit is clear --
 * but for a driver that keys black, which takes 0x8000 as 0x8001 and says
 * nothing of alpha. */
void same1555(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
              u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        if (dwordAt(app, kKeyBlack) != 0)
        {
            const uint16_t pixel = wordAt(app, at);
            putWord(app, out, pixel);
            if (pixel == 0x8000)
                putWord(app, out, 0x8001);
        }
        else
        {
            if (!(byteAt(app, at + 1) & 0x80))
                *flag = 1;
            putWord(app, out, wordAt(app, at));
        }
        return 2u;
    });
}

/* 0x4d1f70: 4 bits to 1555, each nibble doubled into the three colours, 0
 * transparent (and alpha); not resized -- as much of each row as both
 * widths have, the texture's row's rest left. */
void nibbles1555(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t,
                 u32* flag)
{
    const int32_t pitch = nibbleRow(srcW);
    *flag = 0;
    for (int32_t y = 0; y < srcH; ++y)
    {
        const u32 row = from + u32(times(pitch, y));
        for (int32_t x = 0; x < (srcW < dstW ? srcW : dstW); ++x, to += 2)
        {
            const uint8_t v = nibbleAt(app, row, x);
            if (v != 0)
            {
                const u32 c = uint8_t(v + v);
                putWord(app, to, uint16_t(c << 10 | 0x8000 | c << 5 | c));
            }
            else
            {
                *flag = 1;
                putWord(app, to, 0);
            }
        }
        if (srcW < dstW)
            to += u32(dstW - srcW) * 2;
    }
}

/* 0x4d2050: 4 bits to 565, the rows resized, the columns not; 0
 * transparent. */
void nibbles565(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
                u32* flag)
{
    const int32_t pitch = nibbleRow(srcW);
    *flag = 0;
    const float down = ratio(srcH, dstH);
    for (int32_t y = 0; y < dstH; ++y)
    {
        const u32 row = from + u32(times(stepped(y, down), pitch));
        for (int32_t x = 0; x < dstW; ++x, to += 2)
        {
            const uint8_t v = nibbleAt(app, row, x);
            if (v != 0)
            {
                const u32 c = uint8_t(v + v), g = uint8_t(v << 2);
                putWord(app, to, uint16_t(c << 11 | g << 5 | c));
            }
            else
            {
                *flag = 1;
                putWord(app, to, 0);
            }
        }
    }
}

// 0x4d2150: 4 bits to 4444, the nibble as alpha over white; alpha always.
void nibbles4444(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t, int32_t, u32* flag)
{
    const int32_t pitch = nibbleRow(srcW);
    *flag = 1;
    for (int32_t y = 0; y < srcH; ++y)
    {
        const u32 row = from + u32(times(pitch, y));
        for (int32_t x = 0; x < srcW; ++x, to += 2)
        {
            const uint8_t v = nibbleAt(app, row, x);
            putWord(app, to, v != 0 ? uint16_t(u32(v) << 12 | 0xfff) : 0);
        }
    }
}

// 0x4d21f0: 4 bits to 8888, the nibble as alpha over white; alpha always.
void nibbles8888(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t, int32_t, u32* flag)
{
    const int32_t pitch = nibbleRow(srcW);
    *flag = 1;
    for (int32_t y = 0; y < srcH; ++y)
    {
        const u32 row = from + u32(times(pitch, y));
        for (int32_t x = 0; x < srcW; ++x, to += 4)
        {
            const uint8_t v = nibbleAt(app, row, x);
            putDword(app, to, v != 0 ? u32(uint8_t(v << 4 | v)) << 24 | 0xffffff : 0);
        }
    }
}

/* 0x4d22b0: 8 bits through the palette to 1555, resized in whole steps --
 * the width's ratio, and the height's times the width, each rounded as the
 * control word says; alpha where a colour's top bit is set. */
void palette1555(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
                 u32* flag)
{
    *flag = 0;
    const u32 palette = dwordAt(app, kArtPalette);
    if (palette == 0)
        return;
    const int32_t across = wholeRatio(srcW, dstW);
    const int32_t down = wholeRatioTimes(srcH, dstH, srcW);
    for (int32_t y = 0; y < dstH; ++y, from += u32(down))
    {
        u32 at = from;
        for (int32_t x = 0; x < dstW; ++x, at += u32(across), to += 2)
        {
            const u32 colour = palette + u32(byteAt(app, at)) * 4;
            const u32 a = (byteAt(app, colour + 3) >> 7) & 1, r = (byteAt(app, colour + 2) >> 3) & 0x1f;
            const u32 g = (byteAt(app, colour + 1) >> 3) & 0x1f, b = (byteAt(app, colour) >> 3) & 0x1f;
            putWord(app, to, uint16_t(a << 15 | r << 10 | g << 5 | b));
            if (a != 0)
                *flag = 1;
        }
    }
}

// 0x4d23f0: 8 bits through the palette to 565, resized; no alpha.
void palette565(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
                u32* flag)
{
    *flag = 0;
    const u32 palette = dwordAt(app, kArtPalette);
    if (palette == 0)
        return;
    resized(app, to, from, srcW, srcH, dstW, dstH, 1, [&](u32 at, u32 out) {
        const u32 colour = palette + u32(byteAt(app, at)) * 4;
        const u32 r = byteAt(app, colour + 2) >> 3, g = byteAt(app, colour + 1) >> 2, b = byteAt(app, colour) >> 3;
        putWord(app, out, uint16_t(r << 11 | g << 5 | b));
        return 2u;
    });
}

/* 0x4d2510: 8 bits through the palette to 4444, resized; index 0xff
 * transparent; alpha with that or a colour not opaque. */
void palette4444(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
                 u32* flag)
{
    *flag = 0;
    const u32 palette = dwordAt(app, kArtPalette);
    if (palette == 0)
        return;
    resized(app, to, from, srcW, srcH, dstW, dstH, 1, [&](u32 at, u32 out) {
        const uint8_t index = byteAt(app, at);
        if (index == 0xff)
        {
            *flag = 1;
            putWord(app, out, 0);
            return 2u;
        }
        const u32 colour = palette + u32(index) * 4;
        const u32 r = byteAt(app, colour + 2) >> 4, g = byteAt(app, colour + 1) >> 4, b = byteAt(app, colour) >> 4;
        const u32 a = byteAt(app, colour + 3) >> 4;
        putWord(app, out, uint16_t(a << 12 | r << 8 | g << 4 | b));
        if (a != 0xf)
            *flag = 1;
        return 2u;
    });
}

/* 0x4d2690: 8 bits through the palette to 8888 (the palette's colour as it
 * is), resized; index 0xff transparent; alpha with that or a colour not
 * opaque. */
void palette8888(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
                 u32* flag)
{
    *flag = 0;
    const u32 palette = dwordAt(app, kArtPalette);
    if (palette == 0)
        return;
    resized(app, to, from, srcW, srcH, dstW, dstH, 1, [&](u32 at, u32 out) {
        const uint8_t index = byteAt(app, at);
        if (index == 0xff)
        {
            *flag = 1;
            putDword(app, out, 0);
            return 4u;
        }
        const u32 colour = palette + u32(index) * 4;
        const u32 a = byteAt(app, colour + 3);
        putDword(app, out, a << 24 | u32(byteAt(app, colour + 2)) << 16 | u32(byteAt(app, colour + 1)) << 8
                               | byteAt(app, colour));
        if (a != 0xff)
            *flag = 1;
        return 4u;
    });
}

/* 0x4d27e0: 8888 to 4444, resized in whole steps; the key colours
 * transparent; a driver that keys black gets a pixel of alpha but no colour
 * with blue 1.  Alpha with a key or a pixel not opaque. */
void argb4444(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
              u32* flag)
{
    *flag = 0;
    const int32_t across = wholeRatio(srcW, dstW);
    const int32_t down = wholeRatioTimes(srcH, dstH, srcW);
    for (int32_t y = 0; y < dstH; ++y, from += u32(down) * 4)
    {
        u32 at = from;
        for (int32_t x = 0; x < dstW; ++x, at += u32(across) * 4, to += 2)
        {
            const u32 pixel = dwordAt(app, at);
            if (keyed8888(pixel))
            {
                *flag = 1;
                putWord(app, to, 0);
                continue;
            }
            const u32 a = (pixel & 0xf0000000) >> 16, r = (pixel & 0xf00000) >> 12, g = (pixel & 0xf000) >> 8;
            u32 b = (pixel & 0xf0) >> 4;
            if (dwordAt(app, kKeyBlack) != 0 && a != 0 && r == 0 && g == 0 && b == 0)
                b = 1;
            putWord(app, to, uint16_t(a | r | g | b));
            if (a != 0xf000)
                *flag = 1;
        }
    }
}

/* 0x4d2940: 8888 to 565, resized, each colour times the alpha; the key
 * colours black.  Alpha with a key. */
void argb565(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
             u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 4, [&](u32 at, u32 out) {
        const u32 pixel = dwordAt(app, at);
        if (keyed8888(pixel))
        {
            *flag = 1;
            putWord(app, out, 0);
            return 2u;
        }
        const u32 a = pixel >> 24;
        const u32 r = ((pixel & 0xff0000) * a) >> 0x1b, g = ((pixel & 0xff00) * a) >> 0x12;
        const u32 b = ((pixel & 0xff) * a) >> 0xb;
        putWord(app, out, uint16_t(r << 11 | g << 5 | b));
        return 2u;
    });
}

/* 0x4d2a80: 8888 to 1555, resized; the key colours, and a pixel without the
 * alpha's top bit, transparent.  Alpha with either. */
void argb1555(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
              u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 4, [&](u32 at, u32 out) {
        const u32 pixel = dwordAt(app, at);
        if (keyed8888(pixel))
        {
            *flag = 1;
            putWord(app, out, 0);
            return 2u;
        }
        const u32 a = pixel >> 31, r = (pixel & 0xf80000) >> 0x13, g = (pixel & 0xf800) >> 0xb;
        const u32 b = (pixel & 0xf8) >> 3;
        putWord(app, out, uint16_t(a << 15 | r << 10 | g << 5 | b));
        if (a == 0)
        {
            putWord(app, out, 0);
            *flag = 1;
        }
        return 2u;
    });
}

// 0x4d2be0: 565 to 1555, resized; the key colours transparent (and alpha).
void rgb1555(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
             u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        const uint16_t pixel = wordAt(app, at);
        if (keyed565(pixel))
        {
            putWord(app, out, 0);
            *flag = 1;
            return 2u;
        }
        const u32 r = (pixel & 0xf800) >> 0xb, g = (pixel & 0x7c0) >> 6, b = pixel & 0x1f;
        putWord(app, out, uint16_t(r << 10 | 0x8000 | g << 5 | b));
        return 2u;
    });
}

// 0x4d2d20: 565 to 4444, resized; the key colours transparent (and alpha).
void rgb4444(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
             u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        const uint16_t pixel = wordAt(app, at);
        if (keyed565(pixel))
        {
            putWord(app, out, 0);
            *flag = 1;
            return 2u;
        }
        const u32 r = (pixel & 0x7800) >> 0xb, g = (pixel & 0x3c0) >> 6, b = pixel & 0xf;
        putWord(app, out, uint16_t(r << 8 | 0xf000 | g << 4 | b));
        return 2u;
    });
}

/* 0x4d2e60: 565 to 8888, resized (green's bits taken from 0xfc0, one too
 * high); the key colours transparent (and alpha). */
void rgb8888(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
             u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        const uint16_t pixel = wordAt(app, at);
        if (keyed565(pixel))
        {
            putDword(app, out, 0);
            *flag = 1;
            return 4u;
        }
        const u32 r = (pixel & 0xf800) >> 8, g = (pixel & 0xfc0) >> 3, b = (pixel & 0x1f) << 3;
        putDword(app, out, 0xff000000 | r << 16 | g << 8 | b);
        return 4u;
    });
}

// 0x4d2fb0: 1555 to 565, resized; the key colours transparent (and alpha).
void argb1555To565(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW, int32_t dstH,
                   u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        const uint16_t pixel = wordAt(app, at);
        if (keyed1555(pixel))
        {
            putWord(app, out, 0);
            *flag = 1;
            return 2u;
        }
        const u32 r = (pixel & 0x7c00) >> 0xa, g = (pixel & 0x3e0) >> 4, b = pixel & 0x1f;
        putWord(app, out, uint16_t(r << 11 | g << 5 | b));
        return 2u;
    });
}

// 0x4d30f0: 1555 to 4444, resized; the key colours transparent (and alpha).
void argb1555To4444(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW,
                    int32_t dstH, u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        const uint16_t pixel = wordAt(app, at);
        if (keyed1555(pixel))
        {
            putWord(app, out, 0);
            *flag = 1;
            return 2u;
        }
        const u32 r = (pixel & 0x7c00) >> 0xb, g = (pixel & 0x3e0) >> 6, b = (pixel & 0x1f) >> 1;
        putWord(app, out, uint16_t(r << 8 | 0xf000 | g << 4 | b));
        return 2u;
    });
}

// 0x4d3230: 1555 to 8888, resized; the key colours transparent (and alpha).
void argb1555To8888(App* app, u32 to, u32 from, int32_t srcW, int32_t srcH, int32_t dstW,
                    int32_t dstH, u32* flag)
{
    *flag = 0;
    resized(app, to, from, srcW, srcH, dstW, dstH, 2, [&](u32 at, u32 out) {
        const uint16_t pixel = wordAt(app, at);
        if (keyed1555(pixel))
        {
            putDword(app, out, 0);
            *flag = 1;
            return 4u;
        }
        const u32 r = (pixel & 0x7c00) >> 7, g = (pixel & 0x3e0) >> 2, b = (pixel & 0x1f) << 3;
        putDword(app, out, 0xff000000 | r << 16 | g << 8 | b);
        return 4u;
    });
}

/* The converter for a shape's kind (1 the 4 bits', 2 the palette's, 3 1555,
 * 4 565, 6 8888, 7 4444) and the texture's format: the two levels of jmp
 * [eax*4 + table] at 0x4d36c4 on.  None for a pair the game does not know. */
Converter converterFor(int32_t kind, u32 format)
{
    switch (kind)
    {
    case 1:
        switch (format)
        {
        case 3: case 11: return nibbles1555;
        case 4: return nibbles565;
        case 6: return nibbles8888;
        case 7: return nibbles4444;
        }
        break;
    case 2:
        switch (format)
        {
        case 2: return same8;
        case 3: case 11: return palette1555;
        case 4: return palette565;
        case 6: return palette8888;
        case 7: return palette4444;
        }
        break;
    case 3:
        switch (format)
        {
        case 3: case 11: return same1555;
        case 4: return argb1555To565;
        case 6: return argb1555To8888;
        case 7: return argb1555To4444;
        }
        break;
    case 4:
        switch (format)
        {
        case 3: case 11: return rgb1555;
        case 4: return same565;
        case 6: return rgb8888;
        case 7: return rgb4444;
        }
        break;
    case 6:
        switch (format)
        {
        case 3: case 11: return argb1555;
        case 4: return argb565;
        case 6: return same8888;
        case 7: return argb4444;
        }
        break;
    case 7:
        if (format == 7)
            return same4444;
        break;
    }
    return nullptr;
}

/* ---- The menus' art: one texture a shape, drawn by one quad ---- */

/* A corner's clip code into its +0x14, as the menus' quads work it out: 0x10
 * for a w behind the far edge, else 8 above, 4 below, 1 left of, 2 right of
 * the rectangle -- each a float's bits compared as integers, a negative one
 * counting as short. */
void clipCode(App* app, u32 at)
{
    const u32 w = dwordAt(app, at + 0xc);
    uint8_t code = 0;
    if ((w & 0x80000000) || int32_t(w) >= int32_t(dwordAt(app, kClipFar)))
        code = 0x10;
    else
    {
        const u32 y = dwordAt(app, at + 4);
        if ((y & 0x80000000) || int32_t(y) < int32_t(dwordAt(app, kClipTop)))
            code |= 8;
        else if (int32_t(y) > int32_t(dwordAt(app, kClipBottom)))
            code |= 4;
        const u32 x = dwordAt(app, at);
        if ((x & 0x80000000) || int32_t(x) < int32_t(dwordAt(app, kClipLeft)))
            code |= 1;
        else if (int32_t(x) > int32_t(dwordAt(app, kClipRight)))
            code |= 2;
    }
    putByte(app, at + 0x14, code);
}

/* 0x4d70f0: the art's quad drawn: on softtria as one quad of the driver's
 * under state 0x2bf, otherwise through the clipper. */
int32_t drawArtQuad(App* app)
{
    u32 r;
    if (byteAt(app, kDriverFlags) & 2)
    {
        graphics::sendState(app, 0x2bf, 2);
        driver::drawQuad(app, corner(0), corner(1), corner(2), corner(3));
        r = graphics::stateAnswer(app, 0x2bf, 0);
        return int32_t(r);
    }
    // The clipper lays its frame at esp, under the return address's slot.
    r = vertices::quadClipped(app, corner(0), corner(1), corner(2), corner(3));
    return int32_t(r);
}

}  // namespace

/* The menus' art: a shape made one texture of its own size (driver::pictureTexture; 565 with
 * its black see-through, as the code's 1555 has it, but every colour bit kept; 8 bits through
 * its palette) and drawn by one quad (drawArt).  Its record as the code fills it -- size, the
 * 32-pixel counts and offset the game's code read, its first and end entry -- with one entry,
 * size 0, for "the whole of it".  `again` a record to fill again: taken when it holds a whole one.
 * nullopt: not taken (no room, or a shape no picture takes); else the record. */
std::optional<int32_t> wholeArtOf(App* app, u32 shape, int32_t again)
{
    if (!driver::pictureTaken(app, shape))
        return std::nullopt;
    if (again > 0)
    {
        const u32 record = kArtShapes + u32(again) * 0x14;
        const u32 entry = kArtEntries + u32(sword(app, record + 0xc)) * 0xc;
        if (sword(app, entry + 4) != 0 || !driver::pictureUpdate(app, dwordAt(app, entry), shape, true))
            return std::nullopt;
        putWord(app, record, wordAt(app, shape + kShapeWidth));
        putWord(app, record + 2, wordAt(app, shape + kShapeHeight));
        return again;
    }
    const u32 entry = dwordAt(app, kArtEntryCount);
    const int32_t index = int32_t(dwordAt(app, kArtShapeCount));
    if (entry >= 0x320 || index >= 100)
        return std::nullopt;
    const u32 texture = driver::pictureTexture(app, shape, true);
    if (texture == 0)
        return std::nullopt;
    const u32 record = kArtShapes + u32(index) * 0x14;
    const auto in32 = [](int32_t pixels) {
        const int32_t v = plus(pixels, 0x1f);
        return plus(v, v < 0 ? 0x1f : 0) >> 5;
    };
    const int32_t across = in32(sword(app, shape + kShapeWidth)), down = in32(sword(app, shape + kShapeHeight));
    putWord(app, record, wordAt(app, shape + kShapeWidth));
    putWord(app, record + 2, wordAt(app, shape + kShapeHeight));
    putWord(app, record + 4, uint16_t(across));
    putWord(app, record + 6, uint16_t(down));
    putWord(app, record + 8, uint16_t(halved(int32_t((u32(across) << 5) - u32(sword(app, shape + kShapeWidth))))));
    putWord(app, record + 0xa, uint16_t(halved(int32_t((u32(down) << 5) - u32(sword(app, shape + kShapeHeight))))));
    putWord(app, record + 0xc, uint16_t(entry));
    putWord(app, record + 0xe, uint16_t(entry + 1));
    const u32 at = kArtEntries + entry * 0xc;
    putDword(app, at, texture);
    putWord(app, at + 4, 0);
    putWord(app, at + 6, 0);
    putWord(app, at + 8, 0);
    putDword(app, kArtShapeCount, u32(index) + 1);
    putDword(app, kArtEntryCount, entry + 1);
    return index;
}

/* 0x4d6390: the menus' art shape `shape` made one texture of its own size
 * (wholeArtOf): a new record (`again` 0 or below) gets its size and its one
 * entry, record `again` has its texture filled afresh.  The record, or 0
 * with a log line for a shape that cannot be a picture. */
int32_t artTexturesOf(App* app, u32 shape, int32_t again)
{
    if (const std::optional<int32_t> whole = wholeArtOf(app, shape, again))
        return *whole;
    SDL_Log("[ART] not a picture: shape %08x kind %02x", unsigned(shape), unsigned(byteAt(app, shape)));
    return 0;
}

/* 0x4d6070: shape `shape` made a texture of its own, at most `size` pixels
 * a side: turned into pixels in a buffer of its own, a texture of their size
 * allocated into [out] and, when there is one, filled.  The format, asked
 * for and given back. */
int32_t textureOf(App* app, u32 out, u32 shape, int32_t size, u32 format)
{
    // The format's word and the alpha flag (shapeToPixelsOf and its converters write them).
    u32 formatWord = format, flagWord = 0;
    // port: a shape of 512 a side or more at 512 (port_thrash.h)
    size = driver::texture512Side(size, sword(app, shape + kShapeWidth));
    const u32 pixels = ea::reserved(app, kShapeBufferTag, u32(times(size, size)) * 4 + 0x14, 0x10);
    shapeToPixelsOf(app, pixels, shape, &flagWord, size, &formatWord);
    const u32 kept = formatWord;
    const u32 width = u32(sword(app, pixels + kShapeWidth)), height = u32(sword(app, pixels + kShapeHeight));
    const u32 texture = driver::tAlloc(app, width, height, kept, 0, 0);
    putDword(app, out, texture);
    if (texture != 0)
        driver::tUpdate(app, texture, pixels + kShapePixels, 0);
    ea::purgeBlock(app, pixels);
    return int32_t(formatWord);
}

/* 0x4d5c40: every texture let go of (THRASH_treset) and the menus' art's
 * table of them emptied. */
int32_t texturesLetGo(App* app)
{
    driver::tReset(app);
    for (u32 row = 0; row < 0xd; ++row)
        for (u32 column = 0; column < 0xa; ++column)
            putDword(app, kArtTextures + row * 0x28 + column * 4, 0);
    putDword(app, kArtTexturesUsed, 0);
    return 0x30;
}

/* 0x4d37a0: what the driver takes (THRASH_about's record: its sizes at +0x10
 * on, its formats at +0x30, its texture memory at +0x70; without one, sizes
 * of 2 to 256 in a record of the code's own, the rest of it 0)
 * decides the size -- at most `limit`, halved while that is wider than the
 * shape -- and the format: the one asked for if the driver takes it and it
 * holds the shape's alpha (the scans say which), else 8888 for 32-bit art
 * within the driver's texture memory, else by the alpha among 1555, 4444,
 * 565 and the others the driver takes, else the first it takes at all.  Then
 * the converter for the shape's kind and the format.  A shape of no known
 * format has kind 0 and no alpha here (the original reads both unwritten,
 * what its stack held there). */
int32_t shapeToPixelsOf(App* app, u32 target, u32 shape, u32* flag, int32_t limit, u32* format)
{
    const u32 about = driver::about(app);
    const int32_t shapeWidth = sword(app, shape + kShapeWidth);
    const u32 asked = *format;
    if (asked != 3 && asked != 4 && asked != 7 && asked != 6 && asked != 0)
        *format = 0;
    // The record of what the driver takes: the driver's, or one of the code's own, sizes of 2 to 256, the rest 0.
    u32 own[0x78 / 4] = {};
    if (about == 0)
    {
        own[0x1c / 4] = 2;
        own[0x10 / 4] = 2;
        own[0x20 / 4] = 0x100;
        own[0x14 / 4] = 0x100;
    }
    const auto recordDword = [&](u32 offset) { return about != 0 ? dwordAt(app, about + offset) : own[offset / 4]; };
    const auto recordByte = [&](u32 offset) {
        return about != 0 ? byteAt(app, about + offset) : uint8_t(own[offset / 4] >> (8 * (offset & 3)));
    };
    const auto field = [&](u32 offset) { return int32_t(recordDword(offset)); };
    int32_t width, height;
    if (limit != 0)
    {
        int32_t least = field(0x10);
        if (least <= field(0x1c))
            least = field(0x1c);
        int32_t most = field(0x14);
        if (most >= field(0x20))
            most = field(0x20);
        if (most >= limit)
            most = limit;
        width = most;
        while (shapeWidth < width && least <= width)
            width >>= 1;
        if (least > width)
            width = least;
        height = width;
    }
    else
    {
        width = sword(app, shape + kShapeWidth);
        height = sword(app, shape + kShapeHeight);
    }
    const auto formats = [&]() { return recordDword(0x30); };
    if (*format != 0 && dwordAt(app, formats() + *format * 4) == 0)
        *format = 0;
    // The shape's kind and its alpha, by its format.
    int32_t kind = 0, alpha = 0;
    const u32 pixels = shape + kShapePixels;
    const int32_t w = sword(app, shape + kShapeWidth), h = sword(app, shape + kShapeHeight);
    switch (byteAt(app, shape))
    {
    case 0x7a: kind = 1; alpha = alphaOfNibbles(app, pixels, w, h); break;
    case 0x7b: kind = 2; alpha = alphaOfPaletted(app, pixels, w, h); break;
    case 0x7d: kind = 6; alpha = alphaOf8888(app, pixels, w, h); break;
    case 0x6d: kind = 7; alpha = alphaOf4444(app, pixels, w, h); break;
    case 0x7e: kind = 3; alpha = alphaOf1555(app, pixels, w, h); break;
    case 0x78: kind = 4; alpha = alphaOf565(app, pixels, w, h); break;
    default: break;
    }
    // A format the driver takes and that keeps alpha: bit 2 of its word says it would not.
    const auto takes = [&](u32 f) { return dwordAt(app, formats() + f * 4) != 0; };
    const auto keeps = [&](u32 f) { return takes(f) && !(byteAt(app, formats() + f * 4) & 4); };
    const auto offers = [&](u32 f) { return (byteAt(app, formats() + f * 4) & 1) != 0; };
    bool choose = *format == 0;
    if (!choose && alpha != 0 && (byteAt(app, formats() + *format * 4) & 4))
    {
        *format = 0;
        choose = true;
    }
    if (choose)
    {
        if (kind == 6 && offers(6)
            && ((recordByte(0x75) & 0x80) || ((recordByte(0x74) & 1) && field(0x70) > 0x200000)
                || field(0x70) > 0x400000))
            *format = 6;
        else
        {
            if (kind == 2 && takes(2))
                *format = 2;
            else if (kind == 7)
                *format = 7;
            else if (alpha == 0)
            {
                if (offers(4))
                    *format = 4;
                else if (offers(0xb))
                    *format = 0xb;
                else if (offers(3))
                    *format = 3;
                else if (offers(7))
                    *format = 7;
            }
            else if (alpha == 1)
            {
                if (keeps(3))
                    *format = 3;
                else if (keeps(7))
                    *format = 7;
                else if (keeps(6))
                    *format = 6;
            }
            else if (alpha == 2)
            {
                if (keeps(7))
                    *format = 7;
                else if (keeps(6))
                    *format = 6;
            }
            // Still none: the first the driver takes at all.
            if (*format == 0)
            {
                for (const u32 f : {4u, 0xbu, 3u, 7u, 6u})
                    if (takes(f))
                    {
                        *format = f;
                        break;
                    }
            }
        }
    }
    if (u32(kind) - 1 <= 6)
        if (const Converter convert = converterFor(kind, *format))
            convert(app, target + kShapePixels, pixels, w, h, width, height, flag);
    putWord(app, target + kShapeWidth, uint16_t(width));
    putWord(app, target + kShapeHeight, uint16_t(height));
    return height;
}

/* 0x4d5db0: the shapes known searched by name (strncmp, as the code
 * compares), else -- after a tick -- the shape found in the menus' art and
 * made textures, its name kept.  The registers the clock's wait is handed
 * are those the last comparison left, the entry's without one. */
int32_t shapeNamed(App* app, u32 name)
{
    return host::shapeNamed(app, &app->getMemory<char>(name));
}

/* The same of a name of the host's (its first four bytes). */
int32_t host::shapeNamed(App* app, const char* name)
{
    for (int32_t i = 0; i < int32_t(dwordAt(app, kArtShapeCount)); ++i)
    {
        const char* known = &app->getMemory<char>(kArtShapes + u32(i) * 0x14 + 0x10);
        if (crt::host::strncmp(app, known, name, 4) == 0)
            return i;
    }
    descriptionServed(app);
    const u32 shape = ea::host::shapeLocated(app, dwordAt(app, kMenuArt), name);
    if (shape == 0)
        return 0;
    const int32_t record = artTexturesOf(app, shape, 0);
    if (record != 0)
    {
        // strncpy's four: the name's characters to its 0, the rest 0.
        const u32 to = kArtShapes + u32(record) * 0x14 + 0x10;
        bool ended = false;
        for (u32 i = 0; i < 4; ++i)
        {
            ended = ended || name[i] == 0;
            putByte(app, to + i, ended ? 0 : uint8_t(name[i]));
        }
    }
    return record;
}

/* 0x4d7160: not on a race's pause screens; a trace line for a record
 * without a texture.  The record's texture as one quad of the shape's size at
 * (x, y), at the menus' depth, clipped and drawn.  What the code leaves in
 * eax: the record's end entry. */
int32_t drawArt(App* app, int32_t record, int32_t x, int32_t y, u32 colour)
{
    if (dwordAt(app, kInRace) != 0)
        return record;
    const u32 at = kArtShapes + u32(record) * 0x14;
    const int32_t first = sword(app, at + 0xc);
    if (first == -1)
    {
        raceload::noHook(app);
        return int32_t(ea::waitKey(app));
    }
    // Each corner's depth and w, and the colour.
    const F depth = F(floatAt(app, kShapeDepth)), w = F(floatAt(app, kShapeW));
    putFloat(app, corner(3) + 8, float(depth));
    putFloat(app, corner(3) + 0xc, float(w));
    for (u32 c = 3; c < 4; --c)
        putDword(app, corner(c) + 0x10, colour);
    const F lastW = F(floatAt(app, corner(3) + 0xc));
    for (u32 c = 2; c < 3; --c)
    {
        putDword(app, corner(c) + 8, dwordAt(app, corner(c + 1) + 8));
        putFloat(app, corner(c) + 0xc, float(lastW));
    }
    // Its one entry: the texture, the whole shape at (x, y).
    const u32 entry = kArtEntries + u32(first) * 0xc;
    const F across = F(sword(app, at)), down = F(sword(app, at + 2));
    const F left = F(x);
    putFloat(app, corner(3), float(left));
    putFloat(app, corner(0), float(left));
    const F right = fp::add(F(floatAt(app, corner(0))), across);
    putFloat(app, corner(2), float(right));
    putFloat(app, corner(1) + 4, float(F(y)));
    const u32 texture = dwordAt(app, entry);
    const F rightAgain = F(floatAt(app, corner(2))), topAgain = F(floatAt(app, corner(1) + 4));
    putFloat(app, corner(1), float(rightAgain));
    const F bottom = fp::add(down, topAgain);
    putFloat(app, corner(0) + 4, float(topAgain));
    putFloat(app, corner(3) + 4, float(bottom));
    putFloat(app, corner(2) + 4, float(bottom));
    graphics::sendState(app, 1, texture);
    for (u32 c = 0; c < 4; ++c)
        clipCode(app, corner(c));
    drawArtQuad(app);
    return int32_t(sword(app, at + 0xe));
}

/* 0x4d1ce0 (stdcall 0xc): the 8-bit converter as C++. */
void pixelsConverted8(App* app, u32 to, u32 from, int32_t width, int32_t height, int32_t a, int32_t b,
                      u32* c)
{
    same8(app, to, from, width, height, a, b, c);
}

/* 0x4d7990's: art record `record` drawn at x, y, opaque -- 0x4d7160's. */
int32_t drawShapeOf(App* app, int32_t record, int32_t x, int32_t y)
{
    return drawArt(app, record, x, y, 0xffffffff);
}

/* ---- The same as C++ for the menus' code (port_shapes.h, host) ---- */

int32_t host::drawArt(App* app, int32_t record, int32_t x, int32_t y, u32 colour)
{
    return shapes::drawArt(app, record, x, y, colour);
}

int32_t host::drawShape(App* app, int32_t record, int32_t x, int32_t y)
{
    return shapes::drawArt(app, record, x, y, 0xffffffff);
}

int32_t host::artTextures(App* app, u32 shape, int32_t again)
{
    return artTexturesOf(app, shape, again);
}

int32_t host::texture(App* app, u32 out, u32 shape, int32_t size, u32 format)
{
    return textureOf(app, out, shape, size, format);
}

int32_t host::texturesLetGo(App* app)
{
    return shapes::texturesLetGo(app);
}

void host::shapeSize(App* app, int32_t record, int16_t& width, int16_t& height)
{
    if (record < 0 || record >= 100)
    {
        width = 0;
        height = 0;
        return;
    }
    const u32 at = kArtShapes + u32(record) * 0x14;
    width = int16_t(wordAt(app, at));
    height = int16_t(wordAt(app, at + 2));
}

}  // namespace shapes
}  // namespace port
}  // namespace nfs3hp
