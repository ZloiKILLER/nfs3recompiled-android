#ifndef NFS3HP_NATIVE_FRONTEND_HUDX_H
#define NFS3HP_NATIVE_FRONTEND_HUDX_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_hudrecords.cpp's typed functions (the 3D letters' looks, the HUD's records, panes,
 * surface and text), which other files call as C++.  Its result is what the game's function gives back, where a caller reads it. */
namespace nfs3hp
{
namespace frontend
{
namespace hudrecords
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x474d50: the selected look's lights off.
u32 clearLights(App* app);
// The game's 0x477070: the selected look flat, in three colours.
u32 setFlat(App* app, u32 first, u32 second, u32 third);
// The game's 0x477170: the selected look lit from one direction.
u32 setDirectional(App* app, u32 colour, u32 direction);
// The game's 0x4771c0: a light added to the selected look: its number, or -2 or -1.
u32 addLight(App* app, u32 first, u32 position, u32 third, u32 second);
// The game's 0x477470: the selected look's texture.
u32 setTexture(App* app, u32 texture);
// The game's 0x484220: as a race ends, the flag that has the HUD's defaults rebuild it taken down.
void clearRebuildFlag(App* app);
// The game's 0x484260: a view's HUD on or off, its pane set afresh.
void toggleShown(App* app, u32 view);
// The game's 0x484450: the rear-view mirror on or off, in a race of one view.
void toggleRearView(App* app);
// The game's 0x485640: a view's pane, its elements and its band made afresh.
u32 rebuildView(App* app, u32 view);
// The game's 0x487340: a group of the HUD's rectangles empty.
u32 groupClearCount(App* app, u32 group);
// The game's 0x4873c0: a group's last rectangle gone, if it has one.
void groupDropLast(App* app, u32 group);
// The game's 0x48ccf0: where a view's map pane is now, and its box's colour.
u32 refreshPane(App* app, u32 view);
// The game's 0x48eb60: the zoom stepped in the views.
void stepZoom(App* app, u32 step);
// The game's 0x497590 (stdcall): the length of the vector x, y (floats' bits), which its code leaves on the x87's
// stack.
double vectorLength(App* app, u32 x, u32 y);
// The game's 0x49bef0: a surface empty, its indices in order.
u32 resetSurface(App* app, u32 surface);
// The game's 0x49bf40: `pairs` pairs of vertices taken from a surface, the first one's address put at `first`.
u32 takeVertices(App* app, u32 surface, u32 pairs, u32* first);
// The game's 0x4d10e0: a text ending at x `right`, at `y`.
void drawTextToRightEdge(App* app, u32 text, u32 right, u32 y);
// The same of a text on the host.
void drawTextToRightEdge(App* app, const char* text, u32 right, u32 y);
// The game's 0x4d1310: the two fonts' surfaces begun.
u32 beginFontSurfaces(App* app);
// The game's 0x4d14f0: how far a character (its low byte) of the font drops, at the character size.
u32 characterDrop(App* app, u32 character);

}  // namespace hudrecords
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
