#ifndef NFS3HP_NATIVE_FRONTEND_SCREEN_H
#define NFS3HP_NATIVE_FRONTEND_SCREEN_H

#include "native_arena.h"

/* native_frontend_screen.cpp's typed functions (the pointer put where the keys moved the
 * selection, the screens' art loaded), which other files call as C++.  Each gives back the eax the
 * game's function leaves. */
namespace nfs3hp
{
namespace frontend
{
namespace screen
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x435230: the pointer put at x, y, inside its bounds, what the mouse has buffered taken first; the
// result setPointer hands back.
u32 placePointer(App* app, u32 x, u32 y);
// The game's 0x49bfc0: the menus' pointer to x, y on a 640 by 480 screen, and the mouse's to there.
u32 setPointer(App* app, u32 x, u32 y);
// The game's 0x440970: the screens' art for the one shown, the items' buffers made anew.
u32 loadScreenArt(App* app);

}  // namespace screen
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
