#ifndef NFS3HP_NATIVE_FRONTEND_LOOP_H
#define NFS3HP_NATIVE_FRONTEND_LOOP_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_loop.cpp's functions (what the menu loop leaves to the main menu's code: a
 * screen's items shown, whether an item is, the shown screen's name), which other files call as
 * C++, and what of the game's each stands for.  Its result is what the game's function leaves in eax. */
namespace nfs3hp
{
namespace frontend
{
namespace loop
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x44a960: every item's handler as the screen (menu) opens, the items not for now greyed out and hidden.
u32 showItems(App* app, u32 menu);
// The game's 0x44a660: whether an item is shown: in the pause screens only one marked for them.
u32 shownNow(App* app, u32 item);
// The game's 0x44ae00: the name of the screen shown, 0 for none.
u32 currentMenuName(App* app);

}  // namespace loop
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
