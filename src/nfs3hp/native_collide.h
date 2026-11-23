#ifndef NFS3HP_NATIVE_COLLIDE_H
#define NFS3HP_NATIVE_COLLIDE_H

#include "native_arena.h"

/* native_collide.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace collide
{

// The game's 0x4311d0 (a car's +0x618): car's collisions for the frame; the car.
nfs::u32 frameCollisions(nfs::App* app, nfs::u32 car);
// The game's 0x431280: of the points it searches, the value of the one nearest (x, y, z).
nfs::u32 nearest(nfs::App* app, nfs::u32 x, nfs::u32 y, nfs::u32 z);
// nearest, under the name the game's callers take it by.
inline nfs::u32 nearestValue(nfs::App* app, nfs::u32 x, nfs::u32 y, nfs::u32 z)
{
    return nearest(app, x, y, z);
}
// The game's 0x431320: the track's COLL file named at `name` opened and its header checked: its handle, or 0.
nfs::u32 openColl(nfs::App* app, nfs::u32 name);
// The game's 0x4313b0: the COLL file `handle` closed; what the close gives back.
nfs::u32 closeColl(nfs::App* app, nfs::u32 handle);
// The game's 0x4313d0: the COLL file's size, its header's.
nfs::u32 collSize(nfs::App* app);
// The game's 0x4313e0: the COLL file `handle` past its header read into `to`.
void readColl(nfs::App* app, nfs::u32 handle, nfs::u32 to);
// The game's 0x431410: the COLL file's chunks' count, its header's.
nfs::u32 collCount(nfs::App* app);
// The game's 0x431420: chunk `chunk` of the COLL file's data at `data`.
nfs::u32 collChunkAt(nfs::App* app, nfs::u32 data, nfs::u32 chunk);
// The game's 0x431430 (a car's +0x600): the player's car's controls for the frame.
void controls(nfs::App* app, nfs::u32 car);
// The game's 0x4318c0: the cached render states forgotten.
void forgetStates(nfs::App* app);
// The game's 0x431aa0: the render states for 2D text.
void textStates(nfs::App* app);
// The game's 0x431b40: the render states for the race's HUD.
void hudStates(nfs::App* app);
// The game's 0x431bc0: the render states for the 2D screens.
void screenStates(nfs::App* app);
// The game's 0x431c20: a view pass's layer that draws nothing (count quads, of layer `layer`).
void layerNothing(nfs::App* app, nfs::u32 count, nfs::u32 layer);
// The game's 0x431c30: the main pass's second layer: nothing.
void secondLayerNothing(nfs::App* app, nfs::u32 layer);
// The game's 0x431c40: the main pass's first layer: nothing.
void firstLayerNothing(nfs::App* app, nfs::u32 layer);
// The game's 0x4339d0: the flat triangle at `record` drawn; the next record.
nfs::u32 flatTriangle(nfs::App* app, nfs::u32 record);
// The game's 0x4336e0: the triangles from `record` on drawn, by z for their flag; the next record.
nfs::u32 trianglesByZ(nfs::App* app, nfs::u32 record);
// The game's 0x433840: the quads from `record` on drawn, by z for their flag; the next record.
nfs::u32 quadsByZ(nfs::App* app, nfs::u32 record);
// The game's 0x4347b0: the triangles with colours of their own from `record` on drawn; the next record.
nfs::u32 ownColourTriangles(nfs::App* app, nfs::u32 record);
// The game's 0x434850: the render state of the record at `record` set; the next record.
nfs::u32 stateFromRecord(nfs::App* app, nfs::u32 record);
// The game's 0x434a90: the race's fog colour set.
void fogColour(nfs::App* app);
// The game's 0x436c40: the race's messages opened from the eight words of settings at `settings` (the
// caller's); the copy's block.
nfs::u32 openChannels(nfs::App* app, const nfs::u32* settings);
// The game's 0x436cf0: the race's messages closed, their blocks freed.
void closeChannels(nfs::App* app);
// The game's 0x436d40: every channel of the messages cleared; the messages' block.
nfs::u32 clearAllChannels(nfs::App* app);
// The game's 0x436e10: the text at `text` added to channel `channel`: 1, or 0.
nfs::u32 addText(nfs::App* app, nfs::u32 channel, nfs::u32 text);
// addText, under the name the game's callers take it by.
inline nfs::u32 addTextResult(nfs::App* app, nfs::u32 channel, nfs::u32 text)
{
    return addText(app, channel, text);
}
namespace host
{
// addText of the text where the caller holds it.
nfs::u32 addText(nfs::App* app, nfs::u32 channel, const char* text);
}  // namespace host

// The game's 0x431af0: the render states for pictures.
void picturesStated(nfs::App* app);
// The game's 0x437080: channel's lines copied; the copy.
nfs::u32 messageLinesCopied(nfs::App* app, nfs::u32 channel);
// The game's 0x434990: the race's text for the frame; eax as it leaves it.
nfs::u32 raceTextOfFrame(nfs::App* app);
// The game's 0x434a70: the frames drawn counted (eax is left as it was).
void frameCounted(nfs::App* app);
// The game's 0x434b00: the drawing made ready at the race's start.
void raceStartPrepared(nfs::App* app);
// The game's 0x430cd0: no car tested yet this frame.
void carListCleared(nfs::App* app);
// The game's 0x4349a0: whether the view is drawn mirrored, kept; that.
nfs::u32 setViewMirrored(nfs::App* app, nfs::u32 view);
// The game's 0x4349d0: setViewMirrored for the view, then the polygon list at `list` drawn.
void listDrawnMirrored(nfs::App* app, nfs::u32 view, nfs::u32 list);
// The game's 0x4371d0: the hash's seed from `seed`; the odd three times it.
nfs::u32 seedTheHash(nfs::App* app, nfs::u32 seed);
// The game's 0x434b60: the mouse's pointer drawn in the race (eax is left as it was).
void pointerDrawn(nfs::App* app);
// The game's 0x434950: the polygon list from `record` drawn, each record by its kind's drawer (eax is left as
// it was).
void drawList(nfs::App* app, nfs::u32 record);
// The set of polygon drawers a driver's abilities give: none chosen yet, the ones that draw by z, or the lists'.
enum class PolygonDrawers
{
    None,
    ByZ,
    Lists,
};
// The game's 0x434870: the set of polygon drawers drawList uses.
void polygonDrawersChosen(PolygonDrawers drawers);
// The game's 0x434a80: the race's view distance chosen (0x41d610) from the settings'.
void raceViewDistanceChosen(nfs::App* app);
}  // namespace collide

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
