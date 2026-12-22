#ifndef NFS3HP_NATIVE_CONTROLS_PIPELINE_H
#define NFS3HP_NATIVE_CONTROLS_PIPELINE_H

#include "native_arena.h"

/* native_controls_pipeline.cpp's typed functions that other files call as C++, and
 * how the game's code calls each. */
namespace nfs3hp
{
namespace controls
{

// The game's 0x48f550: a frame of the race's controls: the joysticks read, each player's four bytes
// made from the table of actions, the function keys into their ring, and handed on.
void readControls(nfs::App* app);

// The game's 0x48f1f0: the players' controls bound to the devices; eax as the code leaves it.
nfs::u32 playersBound(nfs::App* app);
// The game's 0x48f4f0: the race's controls started; eax as the code leaves it.
nfs::u32 raceControlsStarted(nfs::App* app);
// port: whether the player is away, the app in the background.  A network race goes on without them, and their
// car is sent no throttle, no brake and wheels straight.  From any thread.
void playerAway(bool away);

}  // namespace controls
}  // namespace nfs3hp

#endif
