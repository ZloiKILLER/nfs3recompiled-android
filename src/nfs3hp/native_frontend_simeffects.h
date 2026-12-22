#ifndef NFS3HP_NATIVE_FRONTEND_SIME_H
#define NFS3HP_NATIVE_FRONTEND_SIME_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_simeffects.cpp's typed functions (the cars' numbered folders, the fog at a camera, the
 * root table and a quick normal, the race's effects: skid strips, wheel marks, particles, sparks,
 * puffs, drops; the views resized, the track's pieces loaded), which other files call as C++.
 * Each calls the game's other functions as C++; its result is what the game's function leaves
 * in eax, and what it leaves in the registers it does not save stays there.  A function handed a
 * record on the stack takes the address of the words the game's code pushes (`on`, `parent`): a
 * C++ caller puts them where those pushes put them. */
namespace nfs3hp
{
namespace frontend
{
namespace simeffects
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x43bcf0: the folders of the cars that came over the network removed.
u32 removeNumberedFolders(App* app);
// The game's 0x478e10: the fog's colour and distance at a view's camera.
void fogAtCamera(App* app, u32 view, u32* colourOut, u32* distanceOut);
// The game's 0x496310: the table of reciprocal roots made.
u32 makeRootTable(App* app);
// The game's 0x497500: the vector made about one long without a root, to `out`; eax the vector.
u32 quickNormal(App* app, u32 vector, u32 out);
// The game's 0x4bc8b0: the race's effects reset.
u32 effectsReset(App* app);
// The game's 0x4bc950: the race's effects freed.
u32 effectsFree(App* app);
// The game's 0x4be970: the views made larger or smaller.
void viewsResize(App* app, u32 direction);
// The game's 0x4bea40: a view made larger or smaller by `change`.
u32 viewResize(App* app, u32 view, u32 change);
// The game's 0x4c70f0: the skid strips' memory taken.
u32 skidStripsTake(App* app);
// The game's 0x4c7130: the skid strips reset.
u32 skidStripsReset(App* app);
// The game's 0x4c7150: the skid strips' memory freed.
u32 skidStripsFree(App* app);
// The game's 0x4c7b20: a race's end: nothing, eax as it came.
void effectsEndEmpty(App* app);
// The game's 0x4ca160: the strip under a car's wheels.
u32 stripUnderWheels(App* app, u32 car, u32 out);
// The game's 0x4ca4b0: a slot for a new particle.
u32 particleSlot(App* app);
// The game's 0x4ca500: the rain's drops on a player's view.
u32 dropsOnView(App* app, u32 player, const u32* on);
// The game's 0x4ca850: a particle of a kind where the thirteen words at `on` say (place, scale, three
// vectors); 0 or the particle.
u32 spawnParticle(App* app, u32 kind, const u32* on);
// The game's 0x4cab60: a dying particle's children: the particle a copy (0x80 bytes) at `parent`.
void particleChildren(App* app, const u32* parent);
// The game's 0x4cac20: sparks off a car where the words at `on` say.
u32 sparks(App* app, u32 car, u32 on);
// The game's 0x4cae00: a puff of a kind where the words at `on` say.
u32 crashPuff(App* app, u32 kind, u32 on);
// The game's 0x4caea0: the sparkle round a car as it is put back.
u32 respawnSparkle(App* app, u32 car, u32 on);
// The game's 0x4cb010: a wheel's dust of a kind off a car.
u32 wheelParticles(App* app, u32 car, u32 wheel, u32 on);
// The game's 0x4d5730: a race's end (0x4d56b0), every register handed on.
u32 effectsEndNothing(App* app);
// The game's 0x4db860: a wheel's mark cut.
u32 wheelMarkCut(App* app, u32 car, u32 wheel);
// The game's 0x4dbba0: the wheel marks reset as the race loads.
u32 wheelMarksResetAtLoad(App* app);
// The game's 0x4dbbc0: the wheel marks reset.
u32 wheelMarksReset(App* app);
// The game's 0x4dbbe0: a race's end for the marks: nothing, eax as it came.
void wheelMarksEndEmpty(App* app);
// The game's 0x4dbbf0: the track's pieces loaded.
u32 loadTrackPieces(App* app, u32 track);

// The same with the words their callers push (`on`) or the word they hand out (`out`) where the caller
// holds them.
namespace host
{
// The game's 0x4c6c70: a skid strip's segment put: the corners (12 floats) from the two sides `from` and
// `to` (six floats each), the strip's alphas (two bytes).
void skidSegmentPut(float* corners, std::uint8_t* alphas, const float* from, const float* to, u32 alphaFrom, u32 alphaTo);
// stripUnderWheels with the strip's number to `out`.
u32 stripUnderWheels(App* app, u32 car, u32* out);
// sparks with the place's three floats and the speed's float at `on`.
u32 sparks(App* app, u32 car, const u32* on);
// crashPuff with the place's three floats at `on`.
u32 crashPuff(App* app, u32 kind, const u32* on);
// respawnSparkle with the place's three floats at `on`.
u32 respawnSparkle(App* app, u32 car, const u32* on);
// wheelParticles with the point's three 16.16 words and the kind at `on`.
u32 wheelParticles(App* app, u32 car, u32 wheel, const u32* on);
}  // namespace host

}  // namespace simeffects
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
