#ifndef LIB_DRAWTHREADS_H_
#define LIB_DRAWTHREADS_H_

#include <cstdint>
#include <vector>

namespace nfs
{

/* Which threads the picture waits for, and their place among the game's others.
 *
 * SDL starts the game's thread at Android's priority for a display's (-4), and every thread started from it
 * inherits that: the timer, the race's controls, the file reader and the rest, each woken some 200 times a
 * second for a moment's work, stood level with the threads a frame is made on, and the phone put them all on
 * the same few cores -- the drawing waited for one of them a millisecond a frame on an S20+.  The threads a
 * frame is made on, and the sound's, are one step up, at Android's urgent display priority, and the others stay
 * where they were.  Nothing is bound to a core: that is the phone's to choose. */
namespace drawthreads
{

/* This thread makes part of every frame: raised, and named to Android's performance hint (PerformanceHint). */
void join();
/* This thread raised as those are, no part of a frame: the sound's. */
void raise();
/* This thread is neither: put back at the priority SDL gave the game, if it inherited a higher one. */
void settle();

/* The threads that have joined, by their ids; `count` how many there are now, cheap to ask for every frame. */
std::vector<std::int32_t> ids();
unsigned count();

}

}

#endif
