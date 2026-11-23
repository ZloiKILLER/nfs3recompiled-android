#ifndef NFS3HP_NATIVE_FRONTEND_RENDC_H
#define NFS3HP_NATIVE_FRONTEND_RENDC_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_renderobjects.cpp's typed functions (what the race draws besides the track and the cars'
 * bodies: the cones, the lightning, a model's parts transformed, the driver's object lists, the
 * track lights' blinking, the sky's sprites and a few small ones), which other files call as C++.
 * Each gives back what the game's function gives back.  modelTransformAll and modelTransformPart give back the depth the
 * game's functions leave on the x87 (Nearest). */
namespace nfs3hp
{
namespace frontend
{
namespace renderobjects
{

using App = nfs::App;
using u32 = nfs::u32;

// What modelTransformAll and modelTransformPart give back: the nearest depth the game's function
// leaves on the x87's stack (0 for none).
struct Nearest
{
    double depth;
};

// The game's 0x491120: the colour of track light `light`, 0 while it blinks off.
u32 blinkColour(App* app, u32 light);
// The game's 0x493380: how far across slice `slice` the kind of road `kind` puts a cone, 16.16.
u32 coneSideOffset(App* app, u32 slice, u32 kind);
// The game's 0x4934c0: where a cone of `side` stands on slice `slice`, three floats to `out` (esi).
void coneEdgePoint(App* app, u32 slice, u32 side, float* out);
// The game's 0x493640: both rows of cones set out for a race.
u32 conesPlace(App* app);
// The game's 0x493a30: the car's pass of the cones counted, good or bad.
u32 coneCountPass(App* app, u32 car);
// The game's 0x493ad0: the cones near the car tested against its box, those inside knocked.
void conesHit(App* app, u32 car);
// The game's 0x493e50: every cone back up at its home.
u32 conesReset(App* app);
// The game's 0x493ef0: the cones' rows and model, as the race loads.
u32 conesLoad(App* app);
// The game's 0x493fb0: the cones' rows and model given back.
u32 conesFree(App* app);
// The game's 0x494010: every cone stepped up to the race's tick.
u32 conesStep(App* app);
// The game's 0x494170: the cones 20 slices either way of slice `centre` queued for view `view`.
u32 conesDraw(App* app, u32 view, u32 centre);
// The game's 0x494360: the lightning's table cleared.
u32 boltsClear(App* app);
// The game's 0x494390: the bolt alive's point to `out` and its brightness to `brightness`: 1, or 0 without one.
u32 boltGlow(App* app, float* out, u32* brightness);
// The game's 0x4943e0: a free node of the lightning's table, 0 for none.
u32 boltFreeNode(App* app);
// The game's 0x494420: a node one segment on from `parent` into `slot`, and the bolt on from it for `depth` more, a
// fork at `forkAt`, bent by up to the float `bend`: 1 if it made one.
u32 boltBranch(App* app, u32 parent, u32 slot, u32 depth, u32 forkAt, u32 bend);
// The game's 0x4945a0: a bolt struck at the floats x, y, z, turned by `angle`: what its tree made.
u32 boltStrike(App* app, u32 x, u32 y, u32 z, u32 angle);
// The game's 0x494630: every live node of the lightning stepped up to the race's tick.
u32 boltsStep(App* app);
// The game's 0x495600: the picture shown on the way back to the menus.
void backImage(App* app);
// The game's 0x4964d0: the float `value` points at cut to its fraction.
void wrapFraction(App* app, float* value);
// The game's 0x496550: a rough distance between the 16.16 points at `a` and `b`.
u32 approximateDistance(App* app, const u32* a, const u32* b);
// The game's 0x496bf0: the floats x and y turned by the fraction of a turn `turn`, to the floats at `outX` and
// `outY`.
u32 rotatePlane(App* app, u32 x, u32 y, u32 turn, u32 outX, u32 outY);
// The game's 0x49c410: the driver's objects started afresh.
u32 objectsBegin(App* app);
// The game's 0x49d5a0: a model's data and the model given back.
u32 modelFree(App* app, u32 model);
// The game's 0x49d5c0: all of a model's parts at their places: the nearest depth among them.
Nearest modelTransformAll(App* app, u32 model, const float* matrix1, const float* place1,
                          const float* matrix2, const float* place2, u32 environment);
// The game's 0x49d720: the alphas a model is drawn with, `high` and `low`.
u32 modelSetAlphas(App* app, u32 high, u32 low);
// The game's 0x49d750: whether a model's vertices are lit by their normals.
u32 modelSetShading(App* app, u32 shading);
// The game's 0x49d760: the direction a model is lit from, three floats at `light`.
u32 modelSetLight(App* app, u32 light);
// The game's 0x49d780: the matrix an environment map turns by, from the direction (three floats) at `direction`.
u32 modelSetEnvironment(App* app, const float* direction);
// The game's 0x49d8f0: the colour a model is lit from.
u32 modelSetColour(App* app, u32 colour);
// The game's 0x49de20: part `part` of a model transformed by up to three steps and projected, its polygons culled:
// the nearest depth of its vertices.
// The matrices and places are where the caller holds them, nullptr for a step that is absent.
Nearest modelTransformPart(App* app, u32 model, u32 part, const float* matrix0, const float* place0,
                           const float* matrix1, const float* place1, const float* matrix2, const float* place2,
                           u32 environment);
// The game's 0x4a4060: a whole number from `a` to `b`, either way round, from the game's table of random bytes.
u32 skyRandomBetween(App* app, u32 a, u32 b);
// The game's 0x4a40c0: sky sprite `sprite` put back in at an edge of the screen.
u32 skySpritePlace(App* app, u32 sprite);


// The same on two floats, two dwords and the like where the caller holds them.
namespace host
{
// The game's 0x496bf0: the floats x and y turned by the fraction of a turn `turn`, to *outX and *outY.
void rotatePlane(App* app, float x, float y, float turn, float* outX, float* outY);
// The game's 0x496f20: 1 when the points `a` and `b` (three floats each) are nearer on the ground than the float `limit`.
u32 withinFlatDistance(App* app, const float* a, const float* b, u32 limit);
// The game's 0x49c420: the objects at `pair` (two dwords) drawn for view `view` at depth `depth`, the new pair back into `pair`.
void objectsDraw(App* app, u32 view, u32* pair, u32 depth);
// The game's 0x49c470: the driver's objects' two ends to `out`.
void objectsEnd(App* app, u32* out);
// The game's 0x49c4a0: the driver's chain of objects copied, the copy's two ends to `out`.
void objectsCopy(App* app, u32* out);
// The game's 0x49d760 on a direction (three floats) the caller holds.
void modelSetLight(App* app, const float* light);
}  // namespace host

}  // namespace renderobjects
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
