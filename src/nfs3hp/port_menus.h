#ifndef NFS3HP_PORT_MENUS_H
#define NFS3HP_PORT_MENUS_H

#include "native_arena.h"
#include "port.h"

/* The menu files and the screens they make, rewritten (port.h says how;
 * port_menus.cpp): FeData\Menus\<name>.mnu read into the table of screens and
 * the table of items, the keys of its sections looked up in the parser's
 * tables and stored into the items' fields by their kinds, a screen's
 * handlers found by its name, and the item lookup's codelink match; and the
 * path function they build the file's name with.
 *
 * Each is C++ with its arguments and its result, which the screens
 * (native_frontend_*.cpp) and the widgets call. */
namespace nfs3hp
{
namespace port
{
namespace menus
{

// 0x4529a0's core: the path at `path` ended with a '\'; 0 (backslashEnded's, below).
u32 pathBackslashed(App* app, u32 path);

/* The C++ the menus call, and what of the game's each stands for. */

// The game's 0x4429c0: whether the codelink at `codelink` names the name at `name`; 0 for none of either.  It calls
// nothing of the game's.
int32_t codelinkMatched(App* app, u32 codelink, u32 name);
namespace host
{
// The same on host strings (or the game's, by their host pointers): whether one of the codelink's names, apart by
// spaces, is `name`.
bool codelinkNames(App* app, const char* codelink, const char* name);
}  // namespace host
// The game's 0x449510: the screen named at `name` loaded, every screen let go first with `reset`.
int32_t menusLoaded(App* app, u32 name, u32 reset);
// The game's 0x4529a0: the path at `path` ended with a backslash (put there when it has none); 0.
u32 backslashEnded(App* app, u32 path);
}  // namespace menus
}  // namespace port
}  // namespace nfs3hp

#endif
