#ifndef NFS3HP_NATIVE_FRONTEND_WATB_H
#define NFS3HP_NATIVE_FRONTEND_WATB_H

#include "native_frontend.h"
#include "native_arena.h"
#include <cstdint>

/* native_frontend_eashapes.cpp's typed functions (EA's graphics library: shapes, their palettes and
 * converters, the windows' row tables, the font's blitters, the queues), which other files call as
 * C++.
 *
 * Each takes its arguments as parameters, in the order of the registers the game's function takes
 * them in, its stack words after them, and hands back its result; what the game's code leaves in the
 * registers it does not save is not kept. */
namespace nfs3hp
{
namespace frontend
{
namespace eashapes
{

using App = nfs::App;
using u32 = nfs::u32;

// The span functions of the library's blitters and converters, by name: what the conversion tables, the
// blitter sets and the two steps' slots hold (a slot in the game's memory holds the number, 0 for none),
// and what spanBy calls.
enum class Span : u32
{
    None = 0,
    // The conversions by type.
    Row565To1555,
    Row1555To565,
    RowPal8To32,
    RowPal8To16,
    RowSwapRedBlue,
    RowPal4To16,
    CopyNibbles,
    CopyBytes,
    BytesToNibbles,
    NibblesToBytes,
    Convert565ToIndex,
    Convert8888To1555Keyed,
    Convert8888To1555,
    CopyWords,
    Convert8888To565Keyed,
    Convert8888To565,
    Convert8888To4444,
    Convert1555To4444,
    IndexTo888,
    Convert565To888,
    CopyTriples,
    Convert8888To888,
    Convert1555To8888,
    Convert565To8888,
    Convert4444To8888,
    Convert888To8888,
    CopyDwords,
    // ealibrary's keyed blitters and its moves.
    CopyNibblesKeyed,
    CopyBytesKeyed,
    CopyWordsKeyed,
    CopyTriplesKeyed,
    CopyLongsKeyed,
    MemMoveHalfBytes,
    MemMoveBytes,
    MemMoveWords,
    MemMoveTriples,
    MemMoveLongs,
    // appfiles's MMX set, and the memmove's forward copy.
    MixD4Bit,
    MixD16Bit,
    MixD24Bit,
    MixD32Bit,
    CopiedForward,
    // The fill's set.
    FillHalved,
    FillSame,
    FillDoubled,
    FillTriples,
    FillQuadrupled,
    FillWords,
    // The alpha set.
    Nothing,
    BlendSpanIndexed,
    BlendSpan1555,
    BlendSpan565,
    BlendSpan888,
    BlendSpan8888,
    BlendSpanPalette565,
    // What the port puts in a set's slots, and the two steps.
    SpanTo16Keyed,
    SpanTwoSteps,
    // The palettes' steps that are no table's.
    Convert8565To8888,
    Convert8555To8888,
    Convert8888To8565,
};

// The blitter sets movdfl's callers choose among: each a function of a span for every window depth (4, 8,
// 15, 16, 24 and 32 bits) and how keyed the set is.
enum class Blitters
{
    EabKeyed,    // ealibrary's keyed copies
    EabMemMove,  // ealibrary's moves
    Mmx,         // appfiles's copies
    Fill,        // eashapes's fills
    Alpha,       // eashapes's alpha blends
};

// The game's 0x4fb820: qfetch's test: whether the element's key at +4 is edx.
u32 keyMatches(App* app, u32 element, u32 key);
// The game's 0x4fb82b: the end of 0x4fb820 that 0x4fb850 jumps to: 0, no match.
u32 noMatch(App* app);
// The game's 0x4fb830: an element's sort key: its byte at +0x11 over the upper bits of its dword at +4.
u32 sortKey(App* app, u32 element);
// The game's 0x4feffc: a hook of the library's that answers 0.
u32 returnZero(App* app);
// The game's 0x4fd1c0: the palette among the records that follow a shape, or 0.
u32 shapeClut(App* app, u32 shape);
// The game's 0x4fd540: a filled rectangle of `colour`, drawn by movdfl as a shape of the window's type with no pixels.
u32 drawFilledRect(App* app, u32 x, u32 y, u32 width, u32 height, u32 colour);
// The game's 0x503bc0: the pixel at `x`, `y` of the current window; 0 outside it.  edx left the pixel's place.
u32 readPixel(App* app, u32 x, u32 y);
// The game's 0x508b80: a window's record of 0x38 bytes and its two row tables.
u32 initVideoWindow(App* app,
                      u32 window, u32 width, u32 height, u32 stride, u32 depth, u32 pixels, u32 tag);
// The game's 0x5098d0: the shape type of a window of this many bits a pixel, or 0.
u32 shapeTypeForDepth(App* app, u32 depth);
// The game's 0x509940: the space made if it is not there, one free run in it.
u32 initRowTable(App* app);
// The game's 0x509a00: the space given back.
void freeRowTable(App* app);
// The game's 0x509a30: a table of `count` offsets from `offset`, `step` apart, each shifted right by `shift`.
u32 makeRow(App* app, u32 offset, u32 step, u32 shift, u32 count);
// The game's 0x509b10: a use of a row table dropped; the last, its run joined to free neighbours.
u32 removeRow(App* app, u32 table);
// The game's 0x509c00: the memory manager's block that `address` lies in, by its 16 heaps: its pixels, or 0.
u32 findBlockHeader(App* app, u32 address, u32 data);
// The game's 0x50a1c0: a span of 24-bit pixels copied (memmove's ebx and edx left).
void copyTriples(App* app, u32 from, u32 to, u32 count);
// The game's 0x509c70: bytes into nibbles, the even pixel in the low one.
void bytesToNibbles(App* app, u32 from, u32 to, u32 count);
// The game's 0x509cd0: nibbles into bytes.
void nibblesToBytes(App* app, u32 from, u32 to, u32 count);
// The game's 0x509d20: 565 into palette indices: by the inverse table where there is one, else the nearest.
void convert565ToIndex(App* app, u32 from, u32 to, u32 count);
// The game's 0x509df0: 8888 into 1555, nothing under a quarter of alpha, the top bit set on the rest.
void convert8888To1555Keyed(App* app, u32 from, u32 to, u32 count);
// The game's 0x509e50: the same with every pixel but 0 opaque.
void convert8888To1555(App* app, u32 from, u32 to, u32 count);
// The game's 0x509ef0: 8888 into 565, nothing under a quarter of alpha, and what would come out 0 as 1.
void convert8888To565Keyed(App* app, u32 from, u32 to, u32 count);
// The game's 0x509f50: 8888 into 565.
void convert8888To565(App* app, u32 from, u32 to, u32 count);
// The game's 0x509fb0: 8888 into 4444.
void convert8888To4444(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a020: 1555 into 4444, opaque, the key colour nothing.
void convert1555To4444(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a0a0: 8888's colour into 565 in the low half of a dword, the alpha kept.
void convert8888To8565(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a100: palette indices into 888, by the palette at 0x568390.
void indexTo888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a150: 565 into 888.
void convert565To888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a1e0: 8888 into 888.
void convert8888To888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a240: 1555 into 8888, opaque, the key colour nothing.
void convert1555To8888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a2b0: 565 into 8888, opaque, the key colour nothing.
void convert565To8888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a330: 4444 into 8888, each nibble doubled.
void convert4444To8888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a3c0: a dword with a 1555 colour low and the alpha on top, into 8888.
void convert8555To8888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a440: a dword with a 565 colour low and the alpha on top, into 8888.
void convert8565To8888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a4c0: 888 into 8888, opaque.
void convert888To8888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50afc0: palette indices into 16 bits by the table at [0x9f09b0], index 0xff no pixel.
void spanTo16Keyed(App* app, u32 from, u32 to, u32 last);
// The game's 0x50b080: a span through two converters, by a buffer in the frame.
void spanTwoSteps(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a570: a pixel format's index in the converters' tables, by its shape type; -1 for none.
u32 depthIndex(App* app, u32 type);
// The game's 0x50a5d0: a shape's palette as 8888, made at `out` from whatever its record holds.
u32 clutPointer(App* app, u32 shape, u32 out);
// The game's 0x50a830: the same with the colours in 565, the alpha kept.
u32 clut16aPointer(App* app, u32 shape, u32 out);
// The game's 0x50a960: the converter from a shape's type straight to `target`, or 0 where there is none.
Span converterFor(App* app, u32 shape, u32 target, u32 keyed);
// The game's 0x50aad0: a new shape of the type `target`, from the shape at `shape`.
u32 convertShape(App* app, u32 shape, u32 target, u32 keyed, u32 mode);
// The game's 0x50b0b0: a shape drawn at `x`, `y` through the blitters at `blitters`, clipped (movdfl).
u32 moveShape(App* app, u32 shape, u32 x, u32 y, Blitters blitters, Span fixed = Span::None,
              u32 type = 0);
// The game's 0x50b540: a string's next byte: `pointer` moved past it.
u32 nextByte(const std::uint8_t*& pointer);
// The game's 0x50b560: a character's glyph number by the font's table, for ' ' to 0x7f.
u32 charWidthEntry(App* app, u32 character);
// The game's 0x50b580: a string's next character: two bytes with the top bit of the first set, else one.
u32 nextChar(App* app, const std::uint8_t*& pointer);
// The game's 0x50b5c0: a line of a 4-bit font in alpha.
void textAlpha(App* app,
                u32 x, u32 y, u32 font, u32 xOffset, u32 firstRow, u32 width, u32 height, u32 stride);
// The game's 0x50ba90: a line of a 4-bit font plotted by 0x523b00 from the font's own colours.
void textPlotted(App* app,
                  u32 x, u32 y, u32 font, u32 xOffset, u32 firstRow, u32 width, u32 height, u32 stride);
// The game's 0x50bb80: a line of a 1-bit font, a byte of its mask at a time.
u32 textMono(App* app,
               u32 x, u32 y, u32 font, u32 bitOffset, u32 firstRow, u32 width, u32 height, u32 stride);
// The game's 0x50bdf0: for each palette index and each of 16 ARGBs, the index nearest the ARGB over it.
u32 blendTable(App* app, u32 table, u32 palette);
// The game's 0x50bfd0: the font's 16 ARGBs, a colour faded in over alpha; the blend table for 8 bits.
u32 fadeTable(App* app, u32 colour);
// The game's 0x50c0d0: the font's tables made and filled, its blitter chosen.
u32 initTextDraw(App* app);
// The game's 0x50c180: the font's colours for its kind: copied where they are given, faded where not.
u32 textPalette(App* app);
// The game's 0x50c1e0: the font's tables given back.
u32 freeTextDraw(App* app);
// The game's 0x50c220: the set bits of `bits`' eight pixels at `to` in `colour`, 8 bits: the next eight's place.
u32 plotMask8(App* app, u32 bits, u32 colour, u32 to);
// The game's 0x50c270: the same at 16 bits.
u32 plotMask16(App* app, u32 bits, u32 colour, u32 to);
// The game's 0x50c2c0: the same at 24 bits.
u32 plotMask24(App* app, u32 bits, u32 colour, u32 to);
// The game's 0x50c350: the same at 32 bits.
u32 plotMask32(App* app, u32 bits, u32 colour, u32 to);
// The game's 0x50c3a0: a colour of the current window's depth as an ARGB.
u32 colourToArgb(App* app, u32 colour);
// The game's 0x50c584: a key's handler called, at most one at a time, by the code in al or, al 0, the scan code in ah.
u32 dispatchKey(App* app, u32 code);
// The debug keys' handlers: what a key is bound to by registerKey, stored in the handler table (0 a free slot).
enum class DebugKey : u32
{
    None = 0,
    ViewerFirst = 1,    // the memory viewer's first way in
    ViewerSecond = 2,   // its second
    Pause = 3,
    ExitConfirm = 4,
    DisplayFlag = 6,  // 5 was the screen saved as snap.tga
};
// The game's 0x50c5d4: a handler given a number, a free one or its own, and the key `key` set to it.
u32 registerKey(App* app, u32 key, DebugKey handler);
// The game's 0x50d6e0: ARGBs over palette indices, each result the nearest index.
void blendSpanIndexed(App* app, u32 from, u32 to, u32 count);
// The game's 0x50d7e0: ARGBs over 1555 pixels.
void blendSpan1555(App* app, u32 from, u32 to, u32 count);
// The game's 0x50d880: ARGBs over 565 pixels.
void blendSpan565(App* app, u32 from, u32 to, u32 count);
// The game's 0x50d910: ARGBs over 888 pixels.
void blendSpan888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50d9c0: ARGBs over ARGBs; over nothing, the ARGB as it is.
void blendSpan8888(App* app, u32 from, u32 to, u32 count);
// The game's 0x50daa0: palette indices over 565 pixels, by a palette of the alpha over 565.
void blendSpanPalette565(App* app, u32 from, u32 to, u32 count);
// The game's 0x50db30: a shape in alpha by movdfl with the table at 0x5688a8.
void drawAlphaShape(App* app, u32 shape, u32 x, u32 y);

/* Where the game's code jumps to another function, which returns for it (memmove,
 * __allocPOSIXHandle's), these call it.  The rest are the game's functions with no frame of their own:
 * ends of others, hooks, __LDcvt's digits. */
// The game's 0x50d6d0: a hook that does nothing.
void nothing50d6d0(App* app);
// The game's 0x50dbf0: a hook that does nothing.
void nothing50dbf0(App* app);
// The game's 0x509c50: a span of `count` 4-bit pixels from `from` to `to`, by memmove: no result, 0.
void copyNibbles(App* app, u32 from, u32 to, u32 count);
// The game's 0x509c60: the same of 8-bit pixels.
void copyBytes(App* app, u32 from, u32 to, u32 count);
// The game's 0x509eb0: the same of 16-bit pixels.
void copyWords(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a510: the same of 32-bit pixels.
void copyDwords(App* app, u32 from, u32 to, u32 count);
// The game's 0x50a543: 0x50a570's end for a 16-bit type: 3.
u32 depthIndex16(App* app);
// The game's 0x50a550: its end for a 32-bit type: 5.
u32 depthIndex32(App* app);
// The game's 0x50a559: its end for a 15-bit type: 2.
u32 depthIndex15(App* app);

}  // namespace eashapes
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
