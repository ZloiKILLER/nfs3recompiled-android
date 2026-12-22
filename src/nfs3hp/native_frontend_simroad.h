#ifndef NFS3HP_NATIVE_FRONTEND_SIMB_H
#define NFS3HP_NATIVE_FRONTEND_SIMB_H

#include "native_frontend.h"
#include "native_arena.h"

#include <game_extended.h>

/* native_frontend_simroad.cpp's typed functions (a car on the track: put on the road, its probes and
 * the road ahead, what it goes into, its downforce and drag, its numbers on the road, a turn by
 * three angles), which other files call as C++, and how the game's code calls each.
 * Each calls the game's other functions as
 * C++; its result is what the game's function leaves in eax, and what it leaves on the x87's stack stays
 * there. */
namespace nfs3hp
{
namespace frontend
{
namespace simroad
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x4a0aa0: the car put on node `node`, `offset` (three 16.16 words) from it, facing back or not.
u32 placeOnRoad(App* app, u32 car, u32 node, u32 offset, u32 facesBack);
// The game's 0x4a1210: eight points round the car's box against the track's walls; 1 when one hit.
u32 probeWalls(App* app, u32 car);
// The game's 0x4a1610: the road a step ahead and what it does to the car, its up brought to the
// three floats the game's code pushes -- here `wanted`, which it writes over as the game writes
// over its stack arguments.
void predictContact(App* app, u32 car, float* wanted);
// The game's 0x4a1ce0: what going into the surface of the normal `normal` (three floats) does to the car.
void reactToSurface(App* app, u32 car, const float* normal);
// The game's 0x4a21a0: a car in a tunnel that has reached its node's roof.
void hitTunnelRoof(App* app, u32 car);
// The game's 0x4a2260: the downforce and the drag.
void downforceAndDrag(App* app, u32 car);
// The game's 0x4a2690: an active car's numbers as it stands on the road.
void settle(App* app, u32 car);
// The game's 0x4a2bc0: how far across the road the car is at its node, which it leaves on the x87.
nfs::ExtendedResult offsetAcrossValue(App* app, u32 car);
// The game's 0x4a2cc0: a turn by three angles (floats' bits) as one matrix at `out`, their
// magnitudes added to the float at `total`; 1 when one of them is not nothing.
u32 turnMatrix(App* app, u32 out, u32 angleX, u32 angleY, u32 angleZ, u32 total);
// The game's 0x4a2f10: a thirty-second of the car's spin put on its frame.
void spinThirtySecond(App* app, u32 car);
// The game's 0x4a2f30: a sixty-fourth of it.
void spinSixtyFourth(App* app, u32 car);

// The same on host pointers (the caller's own, or the arena's), with the same arithmetic.
namespace host
{
// placeOnRoad on host pointers: `offset` the three 16.16 words where the caller holds them.
u32 placeOnRoad(App* app, u32 car, u32 node, const u32* offset, u32 facesBack);
// turnMatrix on host pointers: the matrix's nine floats to `out`, the float at `total` added to.
u32 turnMatrix(App* app, float* out, u32 angleX, u32 angleY, u32 angleZ, float* total);
}  // namespace host

}  // namespace simroad
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
