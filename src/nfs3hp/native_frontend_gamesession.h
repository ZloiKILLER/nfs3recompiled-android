#ifndef NFS3HP_NATIVE_FRONTEND_LOOPA_H
#define NFS3HP_NATIVE_FRONTEND_LOOPA_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_gamesession.cpp's typed functions (the game's start and end, a race's session and its
 * loading, the ghost and its poses, the panel behind the menus' items), which other files call as
 * C++.  Each calls the game's other functions; its result is what the game's function leaves
 * in eax. */
namespace nfs3hp
{
namespace frontend
{
namespace gamesession
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x43bcb0: always 1, what the loading screen asks.
u32 loadingScreenFlag(App* app);
// The game's 0x459410: the frame of a menu's item, in the colour `colour`.
u32 itemFrame(App* app, u32 item, u32 colour);
// The game's 0x475b10: the 3D font let go.
u32 freeLoadedBlock(App* app);
// The game's 0x4777d0: the ghost's recording written to the file `name`, by one player alone.
u32 saveGhost(App* app, u32 name);
// The port's: that failed after the last race: ghost.gst, if there is one, is an older race's.
bool ghostNotSaved();
// The game's 0x477830: a pose's rotation from a matrix (nine 16.16 words).
void poseSetRotation(App* app, u32 pose, const u32* matrix);
// The game's 0x477850: a pose's position, three 16.16 words, into `out`.
void posePosition(App* app, u32 pose, u32* out);
// The game's 0x4778c0: a position (x, y, z floats' bits, the slice's and the car's words) stored in a pose.
void poseSetPosition(App* app, u32 pose, u32 x, u32 y, u32 z, u32 slice, u32 car);
// The game's 0x477990: the position and matrix `fraction` of the way between two poses.
void poseBetween(App* app, u32 from, u32 to, u32 fraction, u32* positionOut, u32* matrixOut);
// The game's 0x4779e0: the recording's pose of an index, or 0 past its end.
u32 recordedAt(App* app, u32 index);
// The game's 0x477a10: the loaded ghost's pose of an index, past its end the last but one.
u32 loadedAt(App* app, u32 index);
// The game's 0x477a50: a recording begun with the race's settings, unless this game records none.
void recordingStart(App* app);
// The game's 0x477b50: a ghost's file read; 1, or 0 when it is not there, too long or not valid.
u32 loadGhost(App* app, const char* name);
// The game's 0x477c20: a car's pose recorded at this tick.
void recordCar(App* app, u32 car);
// The game's 0x477d90: the loaded ghost's pose at this tick, or `ticksBehind` ticks before it; 1, or 0 with none
// loaded.
u32 playbackPose(App* app, u32* positionOut, u32* matrixOut, float ticksBehind = 0.0f);
// The game's 0x495190: the loading bar's four corners scaled by the view's size.
void barScale(App* app, u32 corner0, u32 corner1, u32 corner2, u32 corner3);
// The game's 0x4a3390: the game's start.
void gameStart(App* app);
// The game's 0x4a33a0: the game's end.
void gameEnd(App* app);
// The game's 0x4a33b0: what a race's loop does each time it goes round.
void raceRestart(App* app);
// The game's 0x4a3400: a race set up and loaded; 1 when it was stopped, else 0.
u32 raceLoad(App* app);
// The game's 0x4a3690: a whole race (`mode` 1 starts it finished, `replay` reads the config again); the menus' answer.
u32 raceSession(App* app, u32 mode, u32 replay);
// The game's 0x4a6f70: nothing, called as the game ends.
void nothingToEnd(App* app);
// The game's 0x4a7080: a flat quad of one colour, its corners (x, y) and the colour.
void panelQuad(App* app, u32 x0, u32 y0, u32 x1, u32 y1, u32 x2, u32 y2, u32 x3, u32 y3,
               u32 colour);
// The game's 0x4a7310: a quad of a texture, its corners, their places on the texture (floats' bits), the texture
// and the colour.
void panelTexturedQuad(App* app, u32 x0, u32 y0, u32 x1, u32 y1, u32 x2, u32 y2, u32 x3,
                       u32 y3, u32 u0, u32 v0, u32 u1, u32 v1, u32 u2, u32 v2, u32 u3, u32 v3,
                       u32 texture, u32 colour);
// The game's 0x4a75e0: the panel behind the menus' items, sized by the view.
void panelDraw(App* app);
// The game's 0x4b6020: the game started: screen, driver, heap, timer, keys, cars, config, sound, network, tables.
void gameInit(App* app);
// The game's 0x4b62a0: whether the install's kind is "remote".
u32 installIsRemote(App* app);
// The game's 0x4b6a30: a rotation and a position `fraction` of the way between two (16.16).
void blend(App* app, u32 rotationFrom, u32 rotationTo, u32 positionFrom, u32 positionTo,
           u32 fraction, u32 rotationOut, u32 positionOut);
// The game's 0x4b6ca0: the matrix of a rotation of four words.
void matrixOfRotation(App* app, u32 rotation, u32 out);
// The game's 0x4b6d90: the second rotation negated when that brings it nearer the first.
void rotationNearest(App* app, u32 rotation, u32 other);
// The game's 0x4b6e80: the rotation of a matrix (nine 16.16 words), four words at `out`.
void rotationOfMatrix(App* app, const u32* matrix, u32 out);

// The same on host pointers (the caller's own, or the arena's), with the same arithmetic.
namespace host
{
// blend on host pointers: rotations of four words, positions of three 16.16 words.
void blend(const nfs::u16* rotationFrom, const nfs::u16* rotationTo, const u32* positionFrom, const u32* positionTo,
           u32 fraction, nfs::u16* rotationOut, u32* positionOut);
// matrixOfRotation on host pointers: the rotation's four words to the matrix's nine.
void matrixOfRotation(const nfs::u16* rotation, u32* out);
}  // namespace host

}  // namespace gamesession
}  // namespace frontend
}  // namespace nfs3hp

#endif
