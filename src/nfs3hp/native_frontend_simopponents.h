#ifndef NFS3HP_NATIVE_FRONTEND_SIMA_H
#define NFS3HP_NATIVE_FRONTEND_SIMA_H

#include "native_frontend.h"
#include "native_arena.h"

#include <game_extended.h>

/* native_frontend_simopponents.cpp's typed functions (the opponents' engine and heading, the race cameras'
 * modes, a car's place on the track), which other files call as C++.
 * Each calls the game's other functions as C++; its result is what the game's function
 * leaves in eax, and what it leaves on the x87's stack stays there. */
namespace nfs3hp
{
namespace frontend
{
namespace simopponents
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x40de30: an opponent's lane votes added up and acted on.
void laneSteer(App* app, u32 car);
// enginePull's core: the pull, which the code leaves on the x87's stack.
nfs::ExtendedResult enginePullOf(App* app, u32 car);
// The game's 0x4070c0: how far the way the driver wants to go is from the way its car points.
void headingError(App* app, u32 car);
// The game's 0x425060: camera mode 8, beside the road near the car.
void cameraBesideRoad(App* app, u32 camera);
// The game's 0x4251f0: camera mode 18, the nearest of the track's fixed spots.
void cameraNearestSpot(App* app, u32 camera);
// The game's 0x4253d0: camera mode 16, an animated path.
void cameraPlayPath(App* app, u32 camera);
// The game's 0x425640: camera mode 17, the path at a race's end.
void cameraEndPath(App* app, u32 camera);
// The game's 0x425bf0: camera mode 14, beside the road, higher up.
void cameraOverRoad(App* app, u32 camera);
// The game's 0x425d50: camera mode 9, the flyover.
void cameraFlyover(App* app, u32 camera);
// The game's 0x426290: camera mode 20's step: nothing.
void cameraStill(App* app, u32 camera);
// The game's 0x4262a0: camera mode 19, the mode it was told for a while, then the view handed on.
void cameraWaitThenHandOn(App* app, u32 camera);
// The game's 0x426310: a view under mode 19 handed straight on to the mode it was waiting for.
void cameraBackFromWait(App* app, u32 view);
// The game's 0x426450: a mode's camera of a view prepared and stepped; always true.
void cameraStep(App* app, u32 mode, u32 view);
// The game's 0x426560: the mode a view's car forces now.
void forcedMode(App* app, u32 view);
// The game's 0x426680: every view's camera stepped.
void camerasStep(App* app);
// quickDistance's core: the distance and the word it leaves (read outside).
nfs::ExtendedResult quickDistanceOf(App* app, u32 a, u32 b);
// planarLength's core: the length.
nfs::ExtendedResult planarLengthOf(App* app, u32 a, u32 b);
// The game's 0x49fde0: whether a car leans over too far: 1 or 0.
u32 carTiltedOver(App* app, u32 car);
// The game's 0x49fee0: the track's heading at a slice, as a fixed angle.
u32 sliceHeading(App* app, u32 index);
// The game's 0x49ffa0: a car in the race given the track's frame where it is, and its heading.
u32 carTrackFrame(App* app, u32 car);
// The game's 0x4a00c0: how many nodes from `node` to `from` (0x40e120).
u32 nodeGap(App* app, u32 node, u32 from);
// The game's 0x4a0140: a car moved back onto the road.  (The eax the code leaves, an address in its
// frame, no caller reads.)
void carOntoRoad(App* app, u32 car);
// The game's 0x4a0580: how far a car is from the players, and what it does about it.
void carNearPlayers(App* app, u32 car);
// The game's 0x4a08c0: the frame's work on a car's place on the track.
void carTrackEnvironment(App* app, u32 car);

// The same on host pointers (the caller's own, or the arena's), with the same arithmetic.
namespace host
{
// quickDistanceOf of the two points' three floats where the caller holds them.
nfs::ExtendedResult quickDistanceOf(App* app, const float* a, const float* b);
}  // namespace host

}  // namespace simopponents
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
