#ifndef NFS3HP_PORT_SHAPES_H
#define NFS3HP_PORT_SHAPES_H

#include "native_arena.h"
#include "port.h"

/* The game's shapes, rewritten (port.h says how): an FSH shape turned into a
 * texture's pixels -- its alpha scanned, a format the driver takes chosen,
 * its pixels converted and resized into it -- a shape made a texture of its
 * own, the menus' art made one texture a shape, found by its name and
 * drawn by one quad; the textures let go of.
 *
 * Each function is C++ with arguments and a result; what they call that is
 * not theirs -- the driver's functions, the game's allocator, its render
 * states, its trace -- they call as C++ too. */
namespace nfs3hp
{
namespace port
{
namespace shapes
{

/* Shape `shape` turned into pixels at `target` + 0x10, the size kept at
 * `target` + 4 and + 6: at most `limit` a side (0 for its own size), in the
 * format in `*format` -- kept if the driver takes it and it holds the
 * shape's alpha, else chosen and written there.  `*flag` is where the
 * converters say whether the pixels have alpha.  The height. */
int32_t shapeToPixelsOf(App* app, u32 target, u32 shape, u32* flag, int32_t limit, u32* format);

/* 0x4d1ce0 (stdcall 0xc): the 8-bit pixels at `from` (`width` by `height`) resized into `to`, `a` and `b` the
 * size, `*c` the alpha flag they set. */
void pixelsConverted8(App* app, u32 to, u32 from, int32_t width, int32_t height, int32_t a, int32_t b,
                      u32* c);

/* The menus' shape named at `name` (4 characters): its record, found or made
 * from the menus' art; 0 for none. */
int32_t shapeNamed(App* app, u32 name);

/* Art record `record` drawn at `x`, `y` in `colour`, by one quad. */
int32_t drawArt(App* app, int32_t record, int32_t x, int32_t y, u32 colour);

/* The typed cores -- shapeNamed (0x4d5db0) and drawArt (0x4d7160) above, and these. */

// The game's 0x4d5c40: the textures let go of.
int32_t texturesLetGo(App* app);
// The game's 0x4d6070: shape `shape` made a texture into the record at `out`, at most `size` a side, in the format
// `format`.
int32_t textureOf(App* app, u32 out, u32 shape, int32_t size, u32 format);
// The game's 0x4d6390: the art shape `shape` made textures, `again` the record to fill again (0 a new one);
// the record.
int32_t artTexturesOf(App* app, u32 shape, int32_t again);
// The game's 0x4d7990: art record `record` drawn at x, y, opaque.
int32_t drawShapeOf(App* app, int32_t record, int32_t x, int32_t y);

/* ---- The same as C++ for the menus' code ----
 *
 * A name by its host pointer, C++ variables where 0x4d66f0 puts its words. */
namespace host
{
// shapeNamed's: the menus' shape named by the first four bytes at `name`.
int32_t shapeNamed(App* app, const char* name);
// drawArt's, drawShapeOf's.
int32_t drawArt(App* app, int32_t record, int32_t x, int32_t y, u32 colour);
int32_t drawShape(App* app, int32_t record, int32_t x, int32_t y);
// artTexturesOf's.
int32_t artTextures(App* app, u32 shape, int32_t again);
// textureOf's: `out` the record's place for the texture.
int32_t texture(App* app, u32 out, u32 shape, int32_t size, u32 format);
// texturesLetGo's.
int32_t texturesLetGo(App* app);
// The game's 0x4d66f0: record `record`'s width and height.
void shapeSize(App* app, int32_t record, int16_t& width, int16_t& height);
}  // namespace host

}  // namespace shapes
}  // namespace port
}  // namespace nfs3hp

#endif
