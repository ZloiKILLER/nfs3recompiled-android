#ifndef NFS3HP_NATIVE_FRONTEND_RENDF_H
#define NFS3HP_NATIVE_FRONTEND_RENDF_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_renderformats.cpp's typed functions (a row of a shape's pixels from one format to
 * another, the display mode, the font's allocator), which other files call as C++
 *.  Each gives back what the game's function leaves in eax. */
namespace nfs3hp
{
namespace frontend
{
namespace renderformats
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x5040b8: `count` 16-bit pixels at `source` from 5:6:5 to 1:5:5:5 at `destination`;
// eax past the source.
u32 row565To1555(App* app, u32 source, u32 destination, u32 count);
// The game's 0x504133: the same from 1:5:5:5 to 5:6:5.
u32 row1555To565(App* app, u32 source, u32 destination, u32 count);
// The game's 0x5041ae: `count` 8-bit pixels to 32 bits through the palette at [0x568390].
u32 rowPal8To32(App* app, u32 source, u32 destination, u32 count);
// The game's 0x5041d0: `count` 8-bit pixels to 16 bits through the palette at 0xa0ac14.
void rowPal8To16(App* app, u32 source, u32 destination, u32 count);
// The game's 0x50425d: `count` palette entries of three bytes at `entries` to ARGB words.
void rowRgb24ToArgb(App* app, u32 entries, u32 destination, u32 count);
// The game's 0x5042c4: `count` 16-bit pixels with red and blue changed over.
u32 rowSwapRedBlue(App* app, u32 source, u32 destination, u32 count);
// The game's 0x504335: `count` 4-bit pixels to 16 bits, each byte's high nibble first.
u32 rowPal4To16(App* app, u32 source, u32 destination, u32 count);
// The game's 0x5089d0: the display mode width x height x depth, through the screen's functions.
u32 setDisplayMode(App* app, u32 width, u32 height, u32 depth);
// The game's 0x518f80 (the font table's +0x14): `bytes` of the font's heap.
u32 fontAlloc(App* app, u32 bytes);
// The game's 0x518fc0 (the font table's +0x18): the block given back, a jmp to the game's free.
u32 fontFree(App* app, u32 block);
// The game's 0x525b80: two words of a font's record, `second` at +0x4c and `first` at +0x50.
u32 fontSetOrigin(App* app, u32 font, u32 second, u32 first);

}  // namespace renderformats
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
