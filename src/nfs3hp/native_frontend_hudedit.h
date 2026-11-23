#ifndef NFS3HP_NATIVE_FRONTEND_HUDEDIT_H
#define NFS3HP_NATIVE_FRONTEND_HUDEDIT_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_hudedit.cpp's functions (the HUD's screens: hud, and the race's pause screens that drag
 * it about), which other files call as C++.  Its result is what the game's function leaves in eax.  The screens' handlers among them run
 * through their IDs (menu_handlers_screens1.cpp). */
namespace nfs3hp
{
namespace frontend
{
namespace hudedit
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x44de00: done's key handler: Enter keeps the places as they are.
u32 doneKey(App* app, u32 item, u32 menu, u32 key);
// The game's 0x44de20: reset's key handler: Enter takes the defaults from disc.
u32 resetKey(App* app, u32 item, u32 menu, u32 key);
// The game's 0x44de80: a pause screen of the HUD as it opens.
u32 layoutEnter(App* app, u32 menu);
// The game's 0x44dfd0: a pause screen of the HUD as it closes.
u32 layoutExit(App* app);
// The game's 0x45ca90: an element's item put where its rectangle has it.
u32 placeElement(App* app, u32 item);
// The game's 0x45dae0: the speedometer on hud's miniature, in its form.
u32 showSpeedometer(App* app, u32 player, u32 cop, u32 menu);
// The game's 0x45deb0: the tachometer on hud's miniature, in its form.
u32 showTachometer(App* app, u32 player, u32 cop, u32 menu);
// The game's 0x45e160: the rear view's buttons and lists greyed out.
u32 greyMirrors(App* app, u32 menu);
// The game's 0x45e210: a cop's opponents' names and split times greyed out.
u32 greyOpponentNames(App* app, u32 menu);
// The game's 0x45e310: the images in their places on hud's miniature.
u32 placeImages(App* app, u32 menu);
// The game's 0x45e3d0: only this player's and cop's controls shown, and their images.
u32 showScreenItems(App* app, u32 menu, u32 player, u32 cop);
// The game's 0x45e960: hud as it opens: the records kept, the miniature, the lists.
u32 hudEnter(App* app, u32 menu);
// The game's 0x45f160: hud as it closes: the records back, or the lists into them.
u32 hudExit(App* app, u32 menu);
// The game's 0x45f300: the miniature's art by whose HUD is on.
u32 setScreenArt(App* app, u32 menu, u32 player, u32 cop);
// The game's 0x45f4c0: hud's every pass: the items for what has changed.
u32 hudFrame(App* app, u32 menu);
// The game's 0x485680: the rectangles' defaults for this language, from disc.
u32 loadDefaults(App* app);

}  // namespace hudedit
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
