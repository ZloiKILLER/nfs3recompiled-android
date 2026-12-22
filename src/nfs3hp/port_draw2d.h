#ifndef NFS3HP_PORT_DRAW2D_H
#define NFS3HP_PORT_DRAW2D_H

#include "native_arena.h"
#include "port.h"

/* The game's 2D drawing, rewritten (port.h says how): what the menus, the
 * race's HUD and its pause screens draw with -- rectangles plain, shaded and
 * framed, lines, the 640 by 480 quads scaled to the screen, the screen quad's
 * clip codes; the 2D screens' font made, its characters and texts drawn
 * (upright, turned and scaled, the titles that sweep in); the menus' pointer.
 *
 * Each function is a typed core under its own name, its result what the
 * game's code leaves in eax.  No caller of the game's reads more of what
 * these leave (port_draw2d.cpp says where that was looked into).  The cores
 * call each other and what is not theirs -- the render state, the clipped
 * quad and line, the 640 by 480 places, the shapes, EA's bitmaps and files --
 * as C++.
 *
 * The x87's arithmetic is the game's to the bit: each product and sum through
 * fp::, in the order and with the operands the code has, at single precision;
 * a value stored as a float where the code stores one. */
namespace nfs3hp
{
namespace port
{
namespace draw2d
{

/* ---- The typed cores ---- */

/* The clip codes of the four corners of each of `count` quads -- four vertex
 * numbers each, from `quads` -- among the vertices at `vertices`: the number
 * of quads done. */
int32_t clipCodes(App* app, int32_t count, u32 vertices, u32 quads);

/* The screen quad: the rectangle from (left, top) to (right, bottom), a
 * colour at each corner from the top left clockwise -- placed from 640 by 480
 * near the eye on a race's pause screens, at the 2D screens' depth otherwise. */
int32_t shadedRectangle(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                       const uint32_t colours[4]);
/* That rectangle shaded from `from` at its left to `to` at its right. */
int32_t gradient(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                uint32_t from, uint32_t to);
/* The rectangle at (x, y), `width` by `height`, in one colour. */
int32_t filled(App* app, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t colour);
/* A frame a pixel wide around it. */
int32_t outline(App* app, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t colour);
/* It with a colour at each corner. */
int32_t shadedBox(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                 const uint32_t colours[4]);
/* The menus' raised panel: it dark, its top and left edges light, its right
 * and bottom black. */
int32_t panel(App* app, int32_t x, int32_t y, int32_t width, int32_t height);
/* A field to type in: it shaded, its edges sunk in. */
int32_t fieldBox(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                const uint32_t colours[4]);
/* A line from (x0, y0) to (x1, y1), shaded from `from` to `to`. */
int32_t line(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t from, uint32_t to);
// The game's 0x4d8ac0: fieldBox, but nothing on a race's pause screens (x back).
int32_t drawFieldBoxOf(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                      const uint32_t colours[4]);
// The game's 0x4d8ed0: line, but nothing on a race's pause screens (x0 back).
int32_t drawLineOf(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t from,
                  uint32_t to);
// The game's 0x4d8b80: tileRectangle, but nothing on a race's pause screens (the shape back).
int32_t drawTileRectangleOf(App* app, int32_t shape, int32_t left, int32_t right, int32_t top,
                           int32_t bottom, uint32_t from, uint32_t to);
/* A menu shape's first tile's texture over the rectangle from (left, top) to
 * (right, bottom), shaded from `from` at its left to `to` at its right. */
int32_t tileRectangle(App* app, int32_t shape, int32_t left, int32_t right, int32_t top,
                     int32_t bottom, uint32_t from, uint32_t to);

/* The place of character `c` among the 2D screens' accented ones (0xe0 on). */
int32_t accented(App* app, u32 c);
/* A character of the 2D screens' font drawn into its bitmap at the font's
 * next place, its square noted under `index`: how wide it is. */
int32_t glyph(App* app, u32 text, int32_t index);
/* The 2D screens' font made: its characters drawn into a bitmap from the
 * language's .ffn files and their squares noted, the bitmap a texture. */
int32_t makeScreenFont(App* app);
/* The 2D screens started afresh: the screens' states, the textures, the
 * font, the menu shapes known. */
int32_t resetScreens(App* app);

/* A character of the 2D screens' font: its square of the texture at (u, v),
 * `width` by `height`, drawn at (x, y) in `colour` -- unless `measure`.  How
 * far on the next one goes. */
int32_t screenCharacter(App* app, int32_t u, int32_t v, int32_t x, int32_t y, int32_t width,
                       int32_t height, uint32_t colour, u32 measure);
/* It turned by `turn` (a cosine, 0x400 a turn) and scaled by `scale`. */
int32_t turnedCharacter(App* app, int32_t u, int32_t v, int32_t x, int32_t y, int32_t width,
                       int32_t height, uint32_t colour, u32 measure, int32_t turn, uint32_t scale);
/* A text on a 2D screen at (x, y) -- its width, or 0 on a race's pause
 * screens; `measure` only measures it. */
int32_t screenText(App* app, u32 text, int32_t x, int32_t y, u32 measure);
/* It turned and scaled, in a colour of its own. */
int32_t turnedText(App* app, u32 text, int32_t x, int32_t y, uint32_t scale, int32_t turn,
                  uint32_t colour);
/* A screen's title sweeping in, a character at a time: 1 while it does, 0
 * once it is through and on a card with alpha; `start` starts it again. */
int32_t titleText(App* app, u32 text, int32_t x, int32_t y, u32 start);

/* port: what a pause screen's art keeps its own shape by.  The 640 by 480 of those screens go over the whole of the
 * race's picture, stretched across and down apart, while their text keeps the shape of a 4:3 screen: `across` is
 * what a width is taken by on a picture wider than 4:3, `down` what a height is on a narrower one.  1 on a 4:3
 * picture and on the screens with no race behind them. */
struct ArtScale
{
    float across = 1.0f, down = 1.0f;
};
ArtScale pauseArtScale(App* app);

/* port: how a quad keeps it, in the 640 by 480 measure: its corners left of `left` and those right of `right` go
 * nearer to them, by `across`, and all of them nearer to the row `middle`, by `down`. */
struct ArtShape
{
    float left = 0.0f, right = 0.0f, middle = 0.0f;
    ArtScale scale;
};

/* A quad of the menus' art in 640 by 480 measure, scaled to the screen. */
struct ArtQuad
{
    int32_t x[4], y[4];
    uint32_t u[4], v[4];  // floats' bits
    uint32_t texture, colour;
    ArtShape shape = {};
};
int32_t texturedQuad(App* app, const ArtQuad& quad);
/* A quad in 640 by 480 measure, a colour at each corner. */
struct ShadedQuad
{
    int32_t x[4], y[4];
    uint32_t colour[4];
    ArtShape shape = {};
};
int32_t shadedQuad(App* app, const ShadedQuad& quad);
/* The menus' pointer, its picture moved on with the clock. */
int32_t pointer(App* app);

/* ---- The same as C++ for the menus' code ----
 *
 * A text by its host pointer (a string of the game's memory as well, by
 * &app->getMemory<char>(address)). */
namespace host
{
int32_t shadedRectangle(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                       const uint32_t colours[4]);
int32_t gradient(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom, uint32_t from,
                uint32_t to);
int32_t filled(App* app, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t colour);
int32_t outline(App* app, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t colour);
int32_t shadedBox(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                 const uint32_t colours[4]);
int32_t panel(App* app, int32_t x, int32_t y, int32_t width, int32_t height);
// drawFieldBoxOf's, drawLineOf's, drawTileRectangleOf's: nothing on a race's pause screens.
int32_t drawFieldBox(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                    const uint32_t colours[4]);
int32_t drawLine(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t from, uint32_t to);
int32_t drawTileRectangle(App* app, int32_t shape, int32_t left, int32_t right, int32_t top,
                         int32_t bottom, uint32_t from, uint32_t to);
int32_t accented(App* app, u32 c);
int32_t resetScreens(App* app);
int32_t screenCharacter(App* app, int32_t u, int32_t v, int32_t x, int32_t y, int32_t width,
                       int32_t height, uint32_t colour, u32 measure);
// The 2D screens' text, turned text and title, of a host string.
int32_t screenText(App* app, const char* text, int32_t x, int32_t y, u32 measure);
int32_t turnedText(App* app, const char* text, int32_t x, int32_t y, uint32_t scale, int32_t turn,
                  uint32_t colour);
int32_t titleText(App* app, const char* text, int32_t x, int32_t y, u32 start);
int32_t texturedQuad(App* app, const ArtQuad& quad);
int32_t shadedQuad(App* app, const ShadedQuad& quad);
// The game's 0x4dab90: the menus' pointer drawn.
int32_t pointerDrawn(App* app);
}  // namespace host

}  // namespace draw2d
}  // namespace port
}  // namespace nfs3hp

#endif
