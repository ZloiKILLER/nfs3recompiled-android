#ifndef NFS3HP_NATIVE_FRONTEND_DIALOGS_H
#define NFS3HP_NATIVE_FRONTEND_DIALOGS_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_dialogs.cpp's functions (a question, a message and a line to type in opened,
 * their layout, the pointer on a button), which other files call as C++, and what of the game's
 * each stands for.  Each's result
 * is what the game's function gives back. */
namespace nfs3hp
{
namespace frontend
{
namespace dialogs
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x4446c0: the button highlighted, 0 for the first.
u32 focusedButton(App* app);
// The game's 0x443a90: the box round count lines, in floats at rect; the dialog starts to fade in.
u32 linesBox(App* app, u32 count, u32 lines, u32 rowBelow, u32 fieldBelow, u32 rect);
// The game's 0x443d20: the buttons' boxes in the dialog's box at rect, in a column or a row.
void placeButtons(App* app, u32 count, u32 texts, u32 column, u32 rect);
// The game's 0x444570: the pointer moved onto a button's box.
u32 pointAtButton(App* app, u32 index);
// The game's 0x4446d0: a question opened: its lines over its buttons.
u32 openQuestion(App* app, u32 lineCount, u32 lines, u32 buttonCount, u32 buttons, u32 buttonHelp,
                   u32 focus, u32 column, u32 callback);
// The game's 0x444a80: a message opened: lines and no buttons, up for time ticks.
u32 openMessage(App* app, u32 lineCount, u32 lines, u32 time, u32 keys, u32 callback);
// The game's 0x444be0: a message of one line of the language's text.
u32 messageById(App* app, u32 id);
// The game's 0x444c10: the dialog's own buffer, what was typed.
u32 editText(App* app);
// The game's 0x444c20: a dialog opened to type a line in: its lines over the field.
u32 openEdit(App* app, u32 lineCount, u32 lines, u32 buttonCount, u32 buttons, u32 focus,
               u32 source, u32 maxLength, u32 mode, u32 callback);
// The game's 0x445f00: the dialog shown at once, faded in.
u32 fadedIn(App* app);

/* A box of the layout, in floats on the 640x480 screen, as the dialogs keep theirs (0x661050). */
struct Rect
{
    float top, left, bottom, right;
};
namespace host
{
// linesBox's and buttonRowBox's, the box into `rect`.
u32 linesBox(App* app, u32 count, u32 lines, u32 rowBelow, u32 fieldBelow, Rect& rect);
u32 buttonRowBox(App* app, u32 count, u32 buttons, Rect& rect);
}  // namespace host

}  // namespace dialogs
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
