#ifndef NFS3HP_NATIVE_FRONTEND_SIMD_H
#define NFS3HP_NATIVE_FRONTEND_SIMD_H

#include "native_frontend.h"
#include "native_arena.h"

#include <game_extended.h>

#include <cstdint>
#include <optional>

/* native_frontend_simcameras.cpp's typed functions (the race cameras' steps, the shared and the 16.16
 * maths, the race's list of tasks, small things), which other files call as C++,
 * and how the game's code calls each.  Each calls
 * the game's other functions as C++; its result is what the game's function leaves in eax, and what it leaves
 * on the x87's stack and in the registers it does not save stays there.  Stack arguments the
 * function writes over are taken by their address (`words`), as the game's code pushes them. */
namespace nfs3hp
{
namespace frontend
{
namespace simcameras
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x4243a0: camera mode: behind the car.
void cameraChase(App* app, u32 camera);
// The game's 0x424690: camera mode: round the car on the race's clock.
void cameraOrbit(App* app, u32 camera);
// The game's 0x424740: camera mode: behind the car, low.
void cameraChaseLow(App* app, u32 camera);
// The game's 0x424b50: camera mode: circling the car.
void cameraCircleCar(App* app, u32 camera);
// The game's 0x424ce0: camera mode: looking round the car.
void cameraLookAround(App* app, u32 camera);
// The game's 0x424e30: camera mode: at the side of the car.
void cameraSideOfCar(App* app, u32 camera);
// The game's 0x424f30: a camera's turn eased.
void cameraEaseTurn(App* app, u32 camera);
// The game's 0x424fd0: the camera to the spot, the zoom from the distance over the float `near`.
void cameraMoveTowards(App* app, u32 camera, u32 spot, u32 near);
// The game's 0x425990: camera mode: held to the car at its offset.
void cameraBesideCar(App* app, u32 camera);
// The game's 0x425ab0: camera mode: held on the car.
void cameraOnCar(App* app, u32 camera);
// The game's 0x425b40: the camera to the spot, the zoom the floats `base` and `rate` at that distance.
void cameraGlideTowards(App* app, u32 camera, u32 spot, u32 base, u32 rate);
// The game's 0x426370: a mode's camera of a view begun.
void cameraPrepare(App* app, u32 camera, u32 view, u32 mode);
// The game's 0x4e0090: the length of `to` less `from`, in `length`.
u32 vectorDistance(App* app, u32 from, u32 to, nfs::ExtendedResult& length);
// The game's 0x4e0110: a matrix turned over, `from` to `to`.
u32 transpose(App* app, u32 from, u32 to);
// The game's 0x4e0160: the cross product a by b to `out`.
u32 cross(App* app, u32 a, u32 b, u32 out);
// The game's 0x4e01a0: the cross product made one long, to `out`.
u32 unitCross(App* app, u32 a, u32 b, u32 out);
// The game's 0x4ea930 and 0x4ea950: the sine and the cosine of the float `angle` in the game's units, which they leave on the x87.
nfs::ExtendedResult sineValue(App* app, u32 angle);
nfs::ExtendedResult cosineValue(App* app, u32 angle);
// The game's 0x4ea970: the sine and the cosine of the float at `angleAt`.
u32 sineCosine(App* app, u32 angleAt, u32 sineAt, u32 cosineAt);
// The game's 0x4ea9c0: the angle of two floats in the game's units, which it leaves on the x87 (the runtime's atan2 it calls still runs on the x87's stack).
nfs::ExtendedResult angleOfFloatsValue(App* app, u32 first, u32 second);
// The game's 0x4ea9e0: the matrix turned by the float `angle` about its first row, to `out`.
u32 rotateX(App* app, u32 matrix, u32 angle, u32 out);
// The game's 0x4eaab0: about its second row.
u32 rotateY(App* app, u32 matrix, u32 angle, u32 out);
// The game's 0x4eab80: about its third row.
u32 rotateZ(App* app, u32 matrix, u32 angle, u32 out);
// The game's 0x496a50: a frame from a triangle's three points.
u32 frameOfTriangle(App* app, u32 points, u32 out);
// The game's 0x4970c0: a 16.16 vector made one long.
u32 fixedNormalise(App* app, u32 vector);
// The game's 0x4f44e0: nine 16.16 ints turned over.
u32 fixedTranspose(App* app, u32 from, u32 to);
// The game's 0x4f4544: three 16.16 ints by nine, to `out`; edx the last sum's high word.
void fixedMatrixTimes(App* app, u32 a, u32 m, u32 out);
// The game's 0x4969c0: the height of a point dropped onto a plane: the origin and the point, six words at `words`, written over.
u32 trackPointOnPlane(App* app, u32 matrix, u32 words);
// The game's 0x4c9bc0: the place `lane` lanes across slice `index`, in floats to `out`.
u32 placeInLane(App* app, u32 index, u32 lane, u32 away, u32 out);
// The game's 0x4be1f0: a list of tasks for `most`.
u32 taskListNew(App* app, u32 most);
/* What a task of a race's list does: stored as a u32 at the task's +0x0c and at a car's +0x5f8 to +0x61c, taskRun
 * (native_frontend_racetick.cpp) switches over it.  0 is no task. */
enum class RaceTask : u32
{
    None = 0,
    CopDriverDone,
    CamerasStep,
    UpdateCarOf,
    RaceCarsUpdated,
    CopStepOf,
    CopRestartOf,
    DriveTraffic,
    AiStepCar,
    FrameCollisions,
    PlayerControls,
    ForcesFrame,
    CarTrackEnvironment,
    SpinThirtySecond,
    SpinSixtyFourth,
    PhysicsStepCar,
    LapTask,
    RoadStep,
    MoveBySpeed,
    MoveParticles,
};
// The game's 0x4be250: a task put on a list.
u32 taskListAdd(App* app, u32 list, RaceTask task, u32 argument, u32 priority);
// The game's 0x4bc910: the cameras' step and the HUD's on the race's second list.
u32 raceAddTasks(App* app);
// The game's 0x4bc8e0: out of the race's frame.
u32 raceLeaveTasks(App* app);
// The game's 0x4c45f0: the race opened.
void raceOpen(App* app);
// The game's 0x4c4740: the race started again.
void raceRestart(App* app);
// The game's 0x4c7bd0: the network's frame.
void netSendPlace(App* app, u32 halfFrame);
// The game's 0x485880: the HUD's panes' defaults.
u32 hudDefaults(App* app);
// The game's 0x439cc0: whether a car is a locked bonus car.
u32 bonusCarLocked(App* app, u32 car);
// The game's 0x49bfb0: `bits` added to the flags at 0x55e5ec.
u32 orFlags(App* app, u32 bits);
// The game's 0x4a4020: as the game ends, the web page asked for.
u32 openWebPage(App* app);
// The game's 0x4bebb0: the clip rectangle kept and set.
u32 setClipRect(App* app, u32 left, u32 top, u32 right, u32 bottom);
// The game's 0x4c7b10: the depth's offsets set (0x4c7a60), every register handed on.
u32 depthOffsets(App* app);
// The game's 0x4c9d70: the race's block cleared.
u32 raceClearA(App* app);
// The game's 0x4c9db0: the race's block cleared, under another name.
u32 raceClearB(App* app);
// The game's 0x4dbda0: the projection of a view.
u32 viewProjection(App* app, u32 camera);
// The game's 0x4dcd10: the weather's step (0x4dcdf0), every register handed on.
u32 weatherStep(App* app);
// The game's 0x4dcdd0: how hard it rains.
u32 rainAmount(App* app);

// The same on host pointers (the caller's floats, or the arena's through vertices::vec::floats),
// with the same arithmetic.
namespace host
{
// sineCosine on host pointers: the sine to `sine`, then the cosine to `cosine`, of the float at
// `angle` read each time (`sine` may be `angle`).
void sineCosine(App* app, const float* angle, float* sine, float* cosine);
// cross on host pointers: the cross product a by b to `out`, which may be either.
void cross(const float* a, const float* b, float* out);
// unitCross on host pointers.
void unitCross(const float* a, const float* b, float* out);
// rotateX, rotateY and rotateZ on host pointers: the nine floats of `matrix` turned by the float of
// `angle` into `out`, which may be `matrix`; the word the code leaves in eax.
u32 rotateX(App* app, const float* matrix, u32 angle, float* out);
u32 rotateY(App* app, const float* matrix, u32 angle, float* out);
u32 rotateZ(App* app, const float* matrix, u32 angle, float* out);
// frameOfTriangle on host pointers: the three points' nine floats, the frame's nine to `out`; the
// compare's status word where a vector had no length (the identity to `out`), else nothing.
std::optional<std::uint16_t> frameOfTriangle(App* app, const float* points, float* out);
// cameraMoveTowards and cameraGlideTowards with the spot's three floats where the caller holds them.
void cameraMoveTowards(App* app, u32 camera, const float* spot, u32 near);
void cameraGlideTowards(App* app, u32 camera, const float* spot, u32 base, u32 rate);
// trackPointOnPlane with the matrix's nine 16.16 words and the six (origin, point) where the caller holds
// them, the six written over.
u32 trackPointOnPlane(const u32* matrix, u32* words);
// fixedNormalise with the vector's three 16.16 words where the caller holds them.
u32 fixedNormalise(App* app, u32* vector);
// placeInLane with the place's three floats to `out`, where the caller holds them.
void placeInLane(App* app, u32 index, u32 lane, u32 away, float* out);
}  // namespace host

}  // namespace simcameras
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
