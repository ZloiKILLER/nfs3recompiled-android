#ifndef NFS3HP_PORT_LOOP_H
#define NFS3HP_PORT_LOOP_H

#include "native_arena.h"
#include "port.h"

/* The menu loop and what it moves through, rewritten (port.h says how;
 * port_loop.cpp): the screen shown and the screens gone through, its items
 * shown, drawn and passed, the selection moved by the keys and the mouse, a
 * key handed to the item that has it, the race settings kept consistent, the
 * help box, the loop itself, and the answers of the dialogs it opens.
 *
 * Each is C++ with its arguments and its result, which the screens
 * (native_frontend_*.cpp) and the widgets call. */
namespace nfs3hp
{
namespace port
{
namespace loop
{

/* The C++ the menus call, and what of the game's each stands for.  A function that gives nothing back is void. */

// The game's 0x449df0: whether the keys go to something other than the screen.
int32_t keysTaken(App* app);
// The game's 0x44a470: the item at `it` selected, if the screen shown has it: whether it does.
int32_t selectItemOf(App* app, u32 it);
// The game's 0x449e50: whether item `offset` of the screen at `menu` can be selected.
int32_t selectableOf(App* app, int32_t offset, u32 menu);
// The game's 0x449ea0: the pointer moved onto the selected item of the screen at `menu`.
void pointAtSelectedOf(App* app, u32 menu);
// The game's 0x44a240: the Escape button of the screen at `menu`, its index to `offset` (a place in the game's
// memory).
Result escapeButtonOf(App* app, u32 menu, u32 offset);
namespace host
{
// The same, its index to `offset`, a C++ variable.
int32_t escapeButton(App* app, u32 menu, u32& offset);
}  // namespace host
// The game's 0x44a2d0: key `key` on the screen at `menu`.
int32_t handleKeyOf(App* app, u32 menu, u32 key);
// The game's 0x44a4f0: the items of the screen at `menu` drawn.
int32_t drawItemsOf(App* app, u32 menu);
// The game's 0x44a6b0: the item of the screen at `menu` under the mouse.
int32_t itemUnderMouseOf(App* app, u32 menu);
// The widget type (menu::WidgetType) of the item of the screen up at x, y of the menus' 640x480 -- the one
// itemUnderMouseOf would find there -- without selecting it; -1 for none, and while a dialog is up or the
// network screens hold the mouse.  Reads the screen's items and nothing else.
int32_t widgetUnderPoint(App* app, int32_t x, int32_t y);
// The list at x, y of the menus' 640x480 that a finger scrolls -- an open cascade or drop list, or a select list,
// not greyed nor hidden -- its item's address; 0 for none, and while a dialog is up or the network screens hold the
// mouse.
u32 listUnderPoint(App* app, int32_t x, int32_t y);
// Whether an item of widget type `type` (menu::WidgetType) does something under a finger: a button, a box to
// tick, a field, a slider, a list, the colour pickers, the HUD editor's elements -- not a text, a picture or the
// 3D model.
bool worksUnderFinger(int32_t type);
// The port's: where a finger at x, y that is on nothing that works is taken as it taps -- the nearest point inside
// the nearest item that works (worksUnderFinger), not greyed nor hidden, no further than `reach`, into toX, toY,
// all on the menus' 640x480.  False for none, and while a dialog is up, the network screens hold the mouse or an
// item has the keys.
bool nearestWorkingItem(App* app, int32_t x, int32_t y, int32_t reach, int32_t& toX, int32_t& toY);
// The port's: on a screen with a 3D model (the car's, the opponent's, the track's screens), its first closed drop
// list that can be used now (none in a locked lobby) -- the one a finger's swipe steps, as left and right do -- its
// item's address; 0 for none, and as for nearestWorkingItem.
u32 carouselList(App* app);
// The game's 0x44a8b0: a pass of the items of the screen at `menu`.
void passItemsOf(App* app, u32 menu);
// The game's 0x44aa30: the screen at `menu` left, how by `action`.
void leaveScreenOf(App* app, u32 menu, u32 action);
// The game's 0x44ab40: the screen at `menu` opened.
int32_t enterScreenOf(App* app, u32 menu);
// The game's 0x44aeb0: the screen shown.
u32 currentMenuOf(App* app);
// The game's 0x44aec0: back to the screen gone from last.
void popMenuOf(App* app);
// The game's 0x44af10: the screen shown onto the history.
void pushMenuOf(App* app);
// The game's 0x44b230: the menus from the screen named at `name`, `history` the history.
int32_t menuLoopOf(App* app, u32 name, const u32* history);
// The game's 0x44af90, 0x44b040: answer `answer` of the dialog asking for player 1's (player 2's) name, `close` the
// byte that closes it.
int32_t player1NameAnswerOf(App* app, u32 answer, u32 close);
int32_t player2NameAnswerOf(App* app, u32 answer, u32 close);
// The game's 0x44b0f0: answer `answer` of the quit question, `close` the byte that closes it.
int32_t quitAnswerOf(App* app, u32 answer, u32 close);

}  // namespace loop
}  // namespace port
}  // namespace nfs3hp

#endif
