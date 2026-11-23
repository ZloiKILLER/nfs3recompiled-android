#ifndef NFS3HP_NATIVE_FRONTEND_RENDE_H
#define NFS3HP_NATIVE_FRONTEND_RENDE_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_rendereffects.cpp's typed functions (the race's drawing around the port's vertex and polygon
 * code: the skid marks, the depth buckets, the blinking quads, the particles, the
 * smoke, the effects' textures), which other files call as C++.  Each gives back what the game's
 * function leaves in eax.  A float on the stack comes as its bits. */
namespace nfs3hp
{
namespace frontend
{
namespace rendereffects
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x4c6cb0: a skid segment on the strip being laid, or a new one.
void skidAddSegment(App* app, const float* from, const float* to, u32 alphaFrom, u32 alphaTo, u32 mode);
// The game's 0x4c6f00: the skid strips near the view drawn as one list.
u32 skidMarksDraw(App* app, u32 view);
// The game's 0x4c7260: each polygon into its bucket by depth.
u32 polygonsIntoBuckets(App* app, u32 list, u32 least, u32 scale);
// The game's 0x4c73e0: the depth buckets cleared, when the polygons are sorted here.
u32 clearDepthBuckets(App* app);
// The game's 0x4c7400: a list onto the bucket of a depth.
u32 depthBucketAppend(App* app, u32 view, u32 first, u32 last, u32 depth);
// The game's 0x4c7480: each polygon of a list onto its own bucket.
u32 depthBucketsAdd(App* app, u32 list, u32 base);
// The game's 0x4c7580: the depth buckets, deepest first, as one list to *result.
void depthBucketsGather(App* app, u32* result);
// The game's 0x4c75f0: the far buckets cleared, on the card.
u32 clearFarBuckets(App* app);
// The game's 0x4c76e0: the far buckets as one list to *result.
void farBucketsGather(App* app, u32* result);
// The game's 0x4c7750: on the card, the near buckets cleared, and the depth ones when asked.
u32 clearBuckets(App* app, u32 depthToo);
// The game's 0x4c7940: a list for the frame: pending on the card, else by depth.
u32 drawListAdd(App* app, u32 first, u32 last, u32 base);
// The game's 0x4c9f70: the eight blinking lights on the track, those lit and in view.
void blinkingQuads(App* app, u32 view);
// The game's 0x4cb220: a view's fading particles a step on.
u32 fadeParticles(App* app, u32 view);
// The game's 0x4cb590: each kind of particle's textures out of sfx.fsh.
u32 loadParticleTextures(App* app, u32 file);
// The game's 0x4cb6f0: the particles' states and fades cleared.
u32 clearParticles(App* app);
// The game's 0x4cb730: the particles' states cleared.
u32 clearParticleStates(App* app);
// The game's 0x4cc540: a view's camera changed: its particles' state bytes cleared.
u32 particlesCameraChanged(App* app, u32 view);
// The game's 0x4cc5c0: the race frame's pass of the particles.
u32 particlesPass(App* app, u32 view);
// The game's 0x4cc600: the frame's pass of the drops, the list to *result.
void dropsPass(App* app, u32 view, u32* result);
// The game's 0x4d18b0: how many bits a texture's format has.
u32 formatBits(App* app, u32 format);
// The game's 0x4d3380: an 8-bit shape widened to 16 bits by its palette.
u32 expandPalettedShape(App* app, u32 shape, u32 to, u32 palette);
// The game's 0x4d4080: a shape made the texture `record`.
u32 loadShapeTexture(App* app, u32 file, u32 named, u32 format, u32 record, u32 second);
// The same of the shape named by a host string, its first four bytes, in the file at `file` (not 0).
namespace host
{
// The game's 0x4c7180: each polygon's depth; the least to *least, the scale to *scale.
void polygonDepths(App* app, u32 list, float* least, u32* scale);
// The game's 0x4c7380: a list sorted by depth, its first and last to `result`.
void polygonsSorted(App* app, u32* result, u32 list);
u32 loadShapeTexture(App* app, u32 file, const char* name, u32 format, u32 record, u32 second);
}  // namespace host
// The game's 0x4d4120: the greatest power of two up to 256 no more than the lesser.
u32 fitPowerOfTwo(App* app, u32 a, u32 b);
// The game's 0x4d4440: a bar of the cabin's strip into the buffer.
u32 copyCabinBar(App* app, u32 bar, u32 shape, u32 buffer);
// The game's 0x4d5370: sfx.fsh's textures, each to its record.
u32 loadEffectTextures(App* app);
// The game's 0x4d56b0: an empty function; eax as it came.
u32 nothing(App* app);
// The game's 0x4d56f0: sfx.fsh loaded, the round robin from its start.
u32 loadEffects(App* app);
// The game's 0x4db750: a piece of a skid mark, halved until it is short.
void skidSubdivide(App* app, u32 depth, const float* from, const float* to, u32 alphaFrom, u32 alphaTo,
                   u32 mode);
// The game's 0x4db8b0: the two sides of a mark at `centre` to `out`.
void skidStrip(App* app, const float* centre, const float* from, const float* to, const float* axle,
               float* out);
// The game's 0x4db940: a car's wheel's mark begun, laid on or ended.
void skidWheel(App* app, u32 car, u32 wheel, const u32* position, const u32* axle, u32 released,
               u32 strength);
// The game's 0x4dbcc0: the camera's horizontal angle by View Angle.
u32 defaultFieldOfView(App* app);
// The game's 0x4dd930: a puff of smoke at the point, seen from the view.
u32 smokeEmit(App* app, u32 view, u32 pointX, u32 pointY, u32 pointZ);
// The game's 0x4dedf0: the frame's pass of the sparks, the list to *result.
void sparksPass(App* app, u32 view, u32* result);

}  // namespace rendereffects
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
