#ifndef NFS3HP_PORT_BUTTONS_H
#define NFS3HP_PORT_BUTTONS_H

#include "native_arena.h"
#include "port.h"

/* The menus' widgets, rewritten (port_buttons.cpp): what a screen's text,
 * image, button, cascade, drop list, select list, check box, box overlay,
 * speech, rectangle and text box do as they are shown, drawn, keyed, laid out
 * and hidden -- and what those call of their own: the lists by name, the
 * HUD's art loaded, the ready marks of a network race, the track's map and
 * its sliding glow, a shape drawn turned.
 *
 * Typed C++ functions: the widgets' handlers (menu_handlers_widgets.cpp gives
 * each its ID) and what the screens' code calls by name. */
namespace nfs3hp
{
namespace port
{
namespace buttons
{

namespace host
{
// The game's 0x44ac90: the HUD's shapes of the .fsh named `name` loaded and kept (hud.fsh's made the language's in
// a copy).
int32_t shapesLoaded(App* app, const char* name);
}  // namespace host
// The game's 0x44b170: the screen drawn again and shown; true.
void screenRedrawn(App* app);
// The game's 0x440d20: as a network game is left, if it was asked for, the screen drawn and shown until its slide
// is over.
void slideFinished(App* app);
// The game's 0x43fdd0 (a button's onClick, menu::id::joinListedGame): the network game chosen in the select list
// joined: 5, else 0.
int32_t joined(App* app);
// The game's 0x455e30: the text box `at` drawn, lit under the pointer (`lit`): 0.
int32_t textBoxDrawn(App* app, u32 at, u32 lit);
// The game's 0x456020: key `key` on the text box `at`: 2 when it scrolled, else 0.
int32_t textBoxKeyed(App* app, u32 at, u32 key);
// The game's 0x456110: the text box `at` laid out: its arrow's width.
int32_t textBoxLaidOut(App* app, u32 at);
// The game's 0x456170: as the text box `at` is shown, its arrows' shapes found.
int32_t textBoxShowing(App* app, u32 at);
// The game's 0x4561d0: as the text box `at` is hidden, its own text freed.
int32_t textBoxHiding(App* app, u32 at);
// The game's 0x456800: the track map's tile `index` made shape `shape`'s textures: their record.
int32_t mapShape(App* app, u32 shape, int32_t index);
// The game's 0x45fae0: the rectangle `at` drawn by its kind, its function (+0x54) over it: 0.
int32_t rectDrawn(App* app, u32 at);
// The game's 0x45fcd0: the text `at` drawn: 0.
int32_t textDrawn(App* app, u32 at);
// The game's 0x460070: the text `at` laid out: the width.
int32_t textLaidOut(App* app, u32 at);
// The game's 0x4600b0: as the text `at` is shown, placed and its sweep started (its result is none).
void textShowing(App* app, u32 at);
// The game's 0x460100: the image `at` drawn: the glow's or the licence's answer, else 0.
int32_t imageDrawn(App* app, u32 at);
// The game's 0x460410: the image `at` laid out.
void imageLaidOut(App* app, u32 at);
// The game's 0x460440: as the image `at` is shown, its shape found and its slide set going.
int32_t imageShowing(App* app, u32 at);
// The game's 0x4607c0: the button `at` drawn, lit under the pointer (`lit`): 0.
int32_t buttonDrawn(App* app, u32 at, u32 lit);
// The game's 0x461270: key `key` for the button item at `at`: its answer.
int32_t buttonKeyed(App* app, u32 at, u32 key);
// The game's 0x4613e0: the menu item `at` laid out (no caller reads its result).
int32_t menuItemLaidOut(App* app, u32 at);
// The game's 0x461900: as the button `at` is shown, its style and its shapes found.
int32_t buttonShowing(App* app, u32 at);
// The game's 0x461d00: the cascade `at` drawn, lit under the pointer (`lit`): 0.
int32_t cascadeDrawn(App* app, u32 at, u32 lit);
// The game's 0x462320: the cascade `at`'s pass: 5 or 6 to scroll, else 0.
int32_t cascadePassOf(App* app, u32 at);
// The game's 0x4623a0: as the cascade `at` is shown, placed, closed and its shapes found.
int32_t cascadeShowing(App* app, u32 at);
// The game's 0x4624a0: key `key` on the cascade `at`: its answer.
int32_t cascadeKeyed(App* app, u32 at, u32 key);
// The game's 0x4628d0: the cascade `at` laid out (no caller reads its result).
int32_t cascadeLaidOut(App* app, u32 at);
// The game's 0x4629c0: the check box `at` drawn, lit under the pointer (`lit`): 0.
int32_t checkDrawn(App* app, u32 at, u32 lit);
// The game's 0x462ad0: Enter on the check box `at` ticks it or not: 2, else 0.
int32_t checkKeyed(App* app, u32 at, u32 key);
// The game's 0x462b30: the check box `at` laid out: the width.
int32_t checkLaidOut(App* app, u32 at);
// The game's 0x462b90: the box overlay `at` drawn: 0.
int32_t overlayDrawn(App* app, u32 at, u32 lit);
// The game's 0x462c30: as the select list `at` is shown, emptied, its arrows' shapes found, the replays listed in
// rp3's.
int32_t selectShowing(App* app, u32 at);
// The game's 0x462ce0: as the select list `at` is hidden, its lines' texts freed.
int32_t selectHiding(App* app, u32 at);
// The game's 0x462d20: the select list `at` drawn, its arrows lit under the pointer (`lit`): 0.
int32_t selectDrawn(App* app, u32 at, u32 lit);
// The game's 0x462fa0: key `key` on the select list `at`: its answer.
int32_t selectKeyed(App* app, u32 at, u32 key);
// The game's 0x4633d0: the select list item at `at` laid out.
void selectLaidOut(App* app, u32 at);
// The port's: a finger scrolls the list `at` (an open cascade's or drop list's, or a select list's item) by
// `lines`, later lines shown for more than 0 -- the list moves as it is next drawn, as far as it goes.  0 lines
// starts a scroll afresh.
void scrollListBy(u32 at, int32_t lines);
// The port's: whether the list scrolled last went as far as it goes, or is no longer up, since it was last
// handed lines.
bool listScrollEnded();
// The port's: a finger's swipe steps the closed drop list `at` by `steps` lines, on for more than 0, as left and
// right do -- as it is next drawn.
void stepDropList(u32 at, int32_t steps);
// The game's 0x4634d0: the drop list `at` drawn, lit under the pointer (`lit`): 0.
int32_t dropDrawn(App* app, u32 at, u32 lit);
// The game's 0x463de0: the drop list `at`'s pass: 5 or 6 to scroll, else 0.
int32_t dropListPassOf(App* app, u32 at);
// The game's 0x463e60: as the drop list `at` is shown, closed and its art's shapes found.
int32_t dropShowing(App* app, u32 at);
// The game's 0x463ff0: key `key` on the drop list `at`: its answer.
int32_t listKeyed(App* app, u32 at, u32 key);
// The game's 0x464560: the drop list `at` laid out (no caller reads its result).
int32_t dropLaidOut(App* app, u32 at);
// The game's 0x4d6730: menu shape `shape` drawn turned by `angle`, scaled by `scaleBits` (a float's bits) about x, y,
// `nudge` to the left.
int32_t turnedShape(App* app, int32_t shape, int32_t x, int32_t y, int32_t nudge, int32_t angle,
                   u32 scaleBits);
// The game's 0x4d88f0: the rectangle left, top to right, bottom, `colours` at its corners.
int32_t colouredRectangleOf(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                           const u32 colours[4]);

}  // namespace buttons
}  // namespace port
}  // namespace nfs3hp

#endif
