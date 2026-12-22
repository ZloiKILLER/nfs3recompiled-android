#ifndef NFS3HP_PORT_TEXT_H
#define NFS3HP_PORT_TEXT_H

#include "native_arena.h"
#include "port.h"

/* The menus' text and the 2D drawing under it, rewritten (port.h says how;
 * port_text.cpp): a line of the language's text by its number, the font a
 * text is measured and drawn in -- the 3D card's, a quad of the font's
 * texture a character, in a race's pause screens and the HUD; the 2D
 * screens' otherwise --, the fonts' quads queued and drawn, the text scale,
 * a text placed on the menus' 640 by 480 screen and on the screen's own, a
 * text wrapped into a box, the menus' key from the keyboard and the mouse.
 *
 * Each is a typed C++ function under the name it has here. */
namespace nfs3hp
{
namespace port
{
namespace text
{

/* The typed cores, a text or a record by its address in the game's memory. */

// The game's 0x452020: how wide `text` is in font `font` (5 for none).
int32_t menuTextWidth(App* app, u32 text, u32 font);
// The game's 0x452100: the 2D screens' font set to `font`.
void selectFontOf(App* app, u32 font);
// The game's 0x452190: `text` in `font` at x, y, aligned by `align` (1..5), in `colour`.
int32_t menuTextDrawn(App* app, u32 text, int32_t x, int32_t y, u32 font, int32_t align,
                     u32 colour);
// The game's 0x4d1340: both fonts' queued quads drawn.
int32_t fontsDrawn(App* app);
// The game's 0x4d1400: the text scale kept; the scale (a float's bits).
u32 keepTextScaleOf(App* app);
// The game's 0x4d1410: the text scale kept put back.
void restoreTextScaleOf(App* app);
// The game's 0x4d1750: language `language`'s text loaded (0..6): the block, or the language past them.
int32_t loadedLanguageText(App* app, int32_t language);
// The game's 0x4d1850: line `number` of the language's text, or a name past them (`handed` passed on to those).
int32_t lineText(App* app, int32_t number, u32 handed);
// 0x451400 and 0x451440 as plain functions: x on the 640 wide menu screen, y on the 480 high one, to the screen's own.
int32_t screenX(App* app, int32_t x);
int32_t screenY(App* app, int32_t y);
// The game's 0x4513c0: the menus' text's colour set to `colour` (the carried value left as it came).
void textColourSet(App* app, u32 colour);
// The game's 0x451960: the menus' key now, a held one repeating when `repeating`.
int32_t menuKeyOf(App* app, u32 repeating);

/* Those whose code leaves a value on the x87's stack (Watcom's float result): the value comes back
 * as a double. */
struct Width
{
    double value;
};

/* What 0x4d06f0 is handed: the character's number (0xe0 a font, from the space), its square of the
 * font's texture, where it goes (x a float), its colour, whether it is only measured. */
struct Character
{
    u32 number;
    int32_t textureX, textureY;
    float x;
    int32_t y;
    int32_t width, height;
    u32 colour;
    int32_t measured;
};

// The game's 0x4d1390 (stdcall 4): the text scale set to `scale` (a float's bits); the one before (the carried value kept).
double textScaleSet(App* app, u32 scale);
// The game's 0x4d1430: how wide `text` is, in whole pixels.
Width textMeasured(App* app, u32 text);
// The game's 0x4d1480: `text` measured, its last character's overhang added.
Width textMeasuredWithOverhang(App* app, u32 text);
// The game's 0x4d1000: `text` at x, y in the font's colour, or only measured; how wide.
Width textDrawn(App* app, u32 text, int32_t x, int32_t y);

// The game's 0x49bcd0: the next free vertex of `list`: its number to `numberAt`, its address to `vertexAt`; the
// address.
u32 quadTaken(App* app, u32 list, u32* vertexAt, u32* numberAt);
// The game's 0x49bd30 (stdcall 4): the quad a, b, c, d queued on `list` (`d` the stack's word).
int32_t quadQueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d);
// The game's 0x49bdc0 (stdcall 4): the quad taken off `list`'s queue.
int32_t quadUnqueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d);
// The game's 0x49be40: `list`'s quads drawn.
int32_t quadsFlushed(App* app, u32 list);

// The game's 0x4d1540 and 0x4d1590: character `character`'s height (less one) and its drop, in pixels of the font as drawn.
int32_t characterHeight(App* app, u32 character);
int32_t characterDrop(App* app, u32 character);
// The game's 0x4beb80: the screen's viewport left, top, width and height put at the four places; the height.
u32 viewportOf(App* app, u32 leftAt, u32 topAt, u32 widthAt, u32 heightAt);

/* ---- The same as C++ for the menus' code ----
 *
 * A text by its host pointer (a string of the game's memory as well, by &app->getMemory<char>(address)),
 * C++ variables where the cores above put their answers at addresses. */
namespace host
{
// lineText's: line `number` of the language's text (its address in the game's memory), or a name past them
// (`handed` passed on to those).
int32_t lineText(App* app, int32_t number, u32 handed = 0);
// The same as a host pointer to the line.
const char* lineString(App* app, int32_t number);
// loadedLanguageText's: language `language`'s text loaded (0..6), the file's name made on the host.
int32_t loadedLanguageText(App* app, int32_t language);
// menuTextWidth's, menuTextDrawn's, and the game's 0x451590 (`text` at x, y of the menus' screen), of a host
// string (null: none -- 5 wide, nothing drawn).
int32_t menuTextWidth(App* app, const char* text, u32 font);
int32_t menuTextDrawn(App* app, const char* text, int32_t x, int32_t y, u32 font, int32_t align,
                     u32 colour);
int32_t textDrawnAt(App* app, const char* text, int32_t x, int32_t y);
// fontsDrawn's: both fonts' queued quads drawn.
int32_t fontsDrawn(App* app);
// The port's: the texts a race's pause screen draws on a screen narrower than 4:3 stand in the middle of
// the rows `top` to `top` + `height` of the menus' 480 (a button's box), not at their own y, until it is
// called again with a height of 0.
void textCentredIn(int32_t top, int32_t height);
// The 3D card's font's text measured, measured with its overhang, drawn (textMeasured's ...).  An empty host
// string's last character, which the code reads before the text, is 0.
Width textMeasured(App* app, const char* text);
Width textMeasuredWithOverhang(App* app, const char* text);
Width textDrawn(App* app, const char* text, int32_t x, int32_t y);
// The game's 0x4d06f0 (stdcall 0x18): a character of the fonts queued, unless only measured; how far the next
// goes.  Its x moves as the code moves it, in `ch` (by value: not handed back).
Width characterDrawn(App* app, Character ch);
// The game's 0x451530: the screen behind the menus dimmed by `shade`, a float's bits (a race's pause screens
// put theirs there instead, in `shade`).
void dimmed(App* app, u32& shade);
// menuKeyOf's: the menus' key now, a held one repeating when `repeating`.
int32_t menuKey(App* app, u32 repeating);
// The game's 0x451500: the mouse read to the four places of the game's memory.
void mouseRead(App* app, u32 buttons, u32 x, u32 y, u32 wheel);
// The menus' pointer put where the mouse was last read to be, what the mouse has buffered left alone; not while
// a click waits for the menu, which is for where it was made.
void pointerFollowed(App* app);
// A race's pause opens: a click made before it is not its menu's, nor the one a button still held ends in.
void clicksForgotten(App* app);
// quadQueued's, quadUnqueued's.
int32_t quadQueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d);
int32_t quadUnqueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d);
// The game's 0x451b20: no menu key held.
void resetMenuKey(App* app);
// The game's 0x452110: the menus' end -- nothing to do.
void menusEnd(App* app);

/* What 0x451cd0 is handed, on the host: the text, its font, colour and place (y moves a line down as each
 * is drawn), how wide a line may be; where the widest line, the height of the box and the lines go (null
 * for nowhere); whether it is only measured; how many lines are drawn, from which. */
struct Box
{
    const char* text;
    u32 font, colour;
    int32_t x, y;
    int32_t width;
    int32_t* widest;
    int32_t* height;
    int32_t* lines;
    int32_t measureOnly;
    int32_t count, first;
};
// The game's 0x451cd0: `b`'s text wrapped into its box, b.y moved down as the lines are drawn.  An empty
// text's widest line is 0 (the code reads its local of the last line's width there unset).
void wrappedText(App* app, Box& b);
// The game's 0x451fc0 (every line drawn, `measureOnly` 0) and 0x451ff0 (only measured).
void wrappedBoxDrawn(App* app, const char* text, u32 font, u32 colour, int32_t x, int32_t y,
                     int32_t width, int32_t* widest, int32_t* height, int32_t* lines, int32_t measureOnly);
void boxMeasured(App* app, const char* text, u32 font, int32_t width, int32_t* widest,
                 int32_t* height, int32_t* lines);
// viewportOf's: the screen's viewport; the height.
u32 viewport(App* app, int32_t& left, int32_t& top, int32_t& width, int32_t& height);
}  // namespace host
}  // namespace text
}  // namespace port
}  // namespace nfs3hp

#endif
