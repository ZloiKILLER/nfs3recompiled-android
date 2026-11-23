#ifndef NFS3HP_PORT_DIALOGS_H
#define NFS3HP_PORT_DIALOGS_H

#include "native_arena.h"
#include "port.h"

/* The dialogs over the screens, rewritten (port.h says how; port_dialogs.cpp):
 * the dialog up and its kind, what it draws -- its box, its lines, its buttons,
 * the field typed in, a list's entries, the help box over it -- the pointer
 * on its buttons and entries, each kind's keys and its pass (a question, a
 * message, a line to type in, a list to tick), a list opened and its entries
 * laid out, and the dialog's own keys and pass, which hand an answer to its
 * callback.
 *
 * Each is C++ with its arguments and its result, which the screens and the
 * menu loop call.  What opens a question, a message and a line to type in, and
 * lays out their boxes, is native_frontend_dialogs.cpp's. */
namespace nfs3hp
{
namespace port
{
namespace dialogs
{

/* The C++ the menus call, and what of the game's each stands for. */

// The game's 0x4438b0: whether a dialog is up (the low byte of the result; the rest as it came).
uint8_t dialogShownOf(App* app);
// The game's 0x444a60: the message to go on the next pass.
void endMessageOf(App* app);
// The game's 0x445150: the list entry highlighted (-1 for none).
u32 listFocusOf(App* app);
// The game's 0x445750: a list opened -- its lines, entries, ticks, the entries' help, its buttons, their help, the
// focus, one above the other with `column`, the callback.
int32_t openListOf(App* app, u32 lineCount, u32 lines, int32_t entryCount, u32 names, u32 ticks,
                  u32 entryHelp, int32_t buttonCount, u32 buttons, u32 buttonHelp, int32_t focus, u32 column,
                  u32 callback);
// The game's 0x445de0: the dialogs' shapes found among the front end's (the result: the last one found).
int32_t loadDialogArtOf(App* app);
// The game's 0x445e60: key `key` for the dialog up.
int32_t dialogKeyOf(App* app, u32 key);
// The game's 0x445f10: the dialog closed.
void closeDialogOf(App* app);
// The game's 0x445f50: a pass of the dialog up.
int32_t dialogPassOf(App* app);

}  // namespace dialogs
}  // namespace port
}  // namespace nfs3hp

#endif
