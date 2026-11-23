#ifndef NFS3HP_NATIVE_FRONTEND_INPA_H
#define NFS3HP_NATIVE_FRONTEND_INPA_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_racemain.cpp's functions (the race's main loop and what hangs off it: a frame's keys, a
 * network race's hold, the set-up, the controls' queues and their locks), which other files call as C++.
 * Its result is what the game's
 * function returns.  The screens' handlers among them run through their IDs
 * (menu_handlers_screens1.cpp). */
namespace nfs3hp
{
namespace frontend
{
namespace racemain
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x4c4ac0: the developer's keys while paused: the freeze, single steps and their way.
void raceDebugKeys(App* app);
// The game's 0x4c4be0: the pause menu's turn in a frame: back to the race, again, or out of it.
void pauseMenuStep(App* app);
// The game's 0x4c4e40: the race, every pass of it, until it is over.
void runRaceLoop(App* app);
// The game's 0x4c5520: the network's lock made.
void networkLockMake(App* app);
// The game's 0x4c5540: a network race's hold forgotten.
void holdClear(App* app);
// The game's 0x4c5560: the network's lock freed, the connection put back when the game is over here.
void networkLockFree(App* app);
// The game's 0x4c55a0: a network race's hold (asked for when `mayAsk`): 1 once the race goes on.
u32 networkHold(App* app, u32 mayAsk);
// The game's 0x4c62a0: what a race needs before its first frame; 1 when it is given up.
u32 raceSetUp(App* app);
// The game's 0x4c63c0: the input's locks made, the queue held stopped; not for a replay.
void inputLocksMake(App* app);
// The game's 0x4c63f0: the controls' queues back to their start.
void inputReset(App* app);
// The game's 0x4c64e0: the input's locks freed, unless the race was given up or is a replay.
void inputLocksFree(App* app);
// The game's 0x4c7b30: the queue's lock made, once.
void queueLockMake(App* app);
// The game's 0x4c7bb0: the queue's lock freed.
void queueLockFree(App* app);

}  // namespace racemain
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
