#ifndef LIB_TIMER_H_
#define LIB_TIMER_H_

#include <lib/app.h>
#include <SDL3/SDL.h>

namespace nfs
{

nfs::u32 gameClockMs();

/* The game's time stops while the app is in the background: the clock it reads
 * (gameClockMs) stands still, and its timers wait to fire until the app is
 * back.  Otherwise the timer went on counting the game's ticks while the game
 * itself was stopped, and the game made up for all of them on its return --
 * a race went on without the player.  Called with true on the way to the
 * background, false on the way back. */
void suspendTime(bool suspended);

/* Whether it stands still: a loop that waits for the game's clock has nothing
 * to wait for until the app is back, and sleeps longer at a time. */
bool timeSuspended();

/* The game's timers, all of them on one thread made with the first: a timer goes off once, `callback` called on that
 * thread with `param` `delay` milliseconds on, and is forgotten.  The game sets the next from inside the callback, 128
 * times a second; SDL would make and drop one of its own each time. */
nfs::u32 startTimer(App* app, nfs::u32 delay, EntryFunction callback, nfs::u32 param);  // its number, 1 on
/* Whether timer `number` was still to go off; it does not any more. */
bool stopTimer(nfs::u32 number);
/* None of them goes off any more, and none is going off once it returns: for the game's end, on another thread. */
void stopTimers();

}

#endif

