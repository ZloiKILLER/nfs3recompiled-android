#ifndef NFS3HP_PORT_TIMER_H
#define NFS3HP_PORT_TIMER_H

#include "native_arena.h"

/* port_timer.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace port
{

// The game's 0x48eff0: the timer started at `rate` ticks a second (1 to 10000, else 100).
void timerStarted(nfs::App* app, nfs::u32 rate);
// The game's 0x48ef50: the timer stopped.
void timerStopped(nfs::App* app);
// What the timer's places keep (a word each): the functions run with every tick.  The game registers one, the
// race controls' tick (native_raceload.cpp's countTick, the game's 0x42dc60).
enum class TimerCallback : nfs::u32
{
    None = 0,
    RaceControlsTick,
};
// The game's 0x48ee30: `function` registered to run with every tick; the place the search ended at.
nfs::u32 timerCallbackAdded(nfs::App* app, TimerCallback function);
// The game's 0x48ee90: `function` no longer registered; the place the search ended at.
nfs::u32 timerCallbackRemoved(nfs::App* app, TimerCallback function);
// The game's 0x48ed00: the callbacks cleared; 8, the count of places.
nfs::u32 timerCallbacksCleared(nfs::App* app);
// 0x48eb90 and 0x48ed30 as the thread's and the timer's entries (the tick's `parameter` unused; nobody reads its
// result, 0).
void timerThread(nfs::App* app);
nfs::u32 timerTick(nfs::App* app, nfs::u32 parameter);

}  // namespace port
}  // namespace nfs3hp

#endif
