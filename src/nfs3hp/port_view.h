#ifndef NFS3HP_PORT_VIEW_H
#define NFS3HP_PORT_VIEW_H

#include "native_arena.h"
#include "port.h"

/* The pan-and-zoom view over the front end's and the pause screens' maps,
 * rewritten (port.h says how; port_view.cpp): the floats of a participant's
 * record that the HUD reads, the pan's base, the lap-metric popup over the
 * race's results, and the view's own pan, drawn grid and keys.
 *
 * This is the first of the x87-free layers: the arithmetic is the host's
 * doubles, rounded to a float where the game stores a float, not the x87 stack (the
 * game's single-precision race is not followed: only what is drawn sees it).
 *
 * Each is a typed core the other files call as C++. */
namespace nfs3hp
{
namespace port
{
namespace view
{

/* The typed cores the menus call as C++.  They keep their values as C++. */

// The game's 0x4646e0: the pan's base set to `value` plus one.
void storedIncremented(App* app, float value);
// The game's 0x46cf30: the lap-metric popup over the race's results for the record at `record`; the record.
int32_t metricPopupOf(App* app, u32 record);
// The game's 0x474db0: the glyphs' mesh's two triangles for a face's edge (the entries in the low bytes of `eax`,
// `edx`, `ebx`, `ecx`) when the adjacency grid still marks it, the first seven of the eight words its code is
// handed at `words`, the eighth -- the triangles' counter, which it counts down -- at `counter`
void edgeTrianglesEmitted(App* app, u32 edgeA, u32 edgeB, u32 edgeC, u32 edgeD, const u32* words,
                          u32* counter);
// The game's 0x464840: the view's grid drawn in the box at x, y of width by height, the map's offset at `mapX`
// and `mapY`, its scale at `scale`.
void gridDrawnAt(App* app, u32 x, u32 y, u32 width, u32 height, u32 mapX, u32 mapY, u32 scale);
// The game's 0x475240: the large glyphs' geometry resource for the font named at `name`, `flags` the bits its
// loads and reservations are handed (edx): read from its cache file, else made and written there; the resource
// (eax).
nfs::u32 glyphResourceAt(App* app, u32 name, u32 flags);
// The game's 0x4733c0: the colour of the object `object`'s car nearest to `target` (0xRRGGBB), its four bytes
// to the object's +0x20 (eax back as it came).
void colourNearestAt(App* app, u32 object, u32 target);
// The game's 0x4651e0: the InteriorBx view's key `key` (the key word) for the item `item`: what the code leaves in
// eax (2 for a key it took).
nfs::u32 panKeyOf(App* app, u32 item, u32 key);
// The game's 0x464fd0: the InteriorBx view's frame for the item `item`, `selected` its state as the menu hands it
// (edx): what the code leaves in eax.
nfs::u32 viewFrameOf(App* app, u32 item, u32 selected);

}  // namespace view
}  // namespace port

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
