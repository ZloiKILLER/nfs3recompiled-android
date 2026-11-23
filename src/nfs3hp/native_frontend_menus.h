#ifndef NFS3HP_NATIVE_FRONTEND_MENUS_H
#define NFS3HP_NATIVE_FRONTEND_MENUS_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_menus.cpp's typed function (the item lookup), which other files call as C++.  It calls
 * nothing of the game's: it cannot stop the game. */
namespace nfs3hp
{
namespace frontend
{
namespace menus
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x442a40: a screen's item by its codelink (name), 0 when it has none.
u32 findItem(App* app, u32 menu, u32 name);
// The same by a name of the host's (a codelink names it when one of its names, apart by spaces, is it).
namespace host
{
u32 findItem(App* app, u32 menu, const char* name);
}  // namespace host

}  // namespace menus
}  // namespace frontend
}  // namespace nfs3hp

#endif
