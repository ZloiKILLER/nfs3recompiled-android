#ifndef NFS3HP_PORT_LISTS_H
#define NFS3HP_PORT_LISTS_H

#include "port.h"

#include <atomic>

/* The polygon lists drawn on a thread of their own, where the game's has no time for them.
 *
 * The game makes a frame as some thirty lists of polygons, one after another -- a piece of the track, a car,
 * the smoke -- and hands each to the driver before it goes on with the next.  Two threads at it cost a phone more
 * than one, in wakes and in a second core kept awake, and gain nothing while a frame is ready in time: so the
 * lists are drawn at once, by the game's thread, as they always were, until its work takes most of the time a
 * frame has (frameDone).  From then on a list is left with the lists' thread, which draws them in the order they
 * were left, while the game works out the next -- until both threads' work together is well within that time.  Nor
 * does the second gain anything while the game's waits for the GPU or the display anyway: then that draws them itself.
 *
 * What a list reads stays where it is till it is drawn: its polygons and their corners lie in the frame's own
 * memory, taken from the front on and started over only by rendercars::arenaRewind, which waits here first.
 * What the game changes between two lists -- the render states, the clip's rectangle and edges, the fog's
 * projection -- and what it draws itself, corner by corner, waits in its place among them (post), so that each
 * meets the others as it was asked for.  Everything else the driver is asked for (port_thrash.h) waits until the
 * lists are drawn (finish), and then happens on the thread that asked. */
namespace nfs3hp
{
namespace port
{
namespace lists
{

using Work = void (*)(App* app, const u32* words);
constexpr unsigned kWords = 6;

// What was left here since the start, and what of it is done; for pending.
alignas(64) inline std::atomic<u32> s_posted{0};
alignas(64) inline std::atomic<u32> s_done{0};

/* `work` with `words` (kWords at most) left to be done after all that was left before it -- or done now, while the
 * lists' thread is not needed. */
void post(App* app, Work work, std::initializer_list<u32> words);

/* Room for `words` words (kCopied at most) that the next post's work reads, `at` their place: the work is handed
 * it among its own words and finds them with copied. */
constexpr u32 kCopied = 0x800;
u32* room(u32 words, u32& at);
const u32* copied(u32 at);

/* Whether something left here is not done yet; so it is for the lists' own drawing too. */
inline bool pending()
{
    return s_posted.load(std::memory_order_relaxed) != s_done.load(std::memory_order_acquire);
}

/* Whether this thread is the one drawing the lists just now. */
bool drawing();

/* Whether what this thread changes now has to wait its turn (post): lists are pending, and it is not their
 * own drawing that changes it. */
inline bool behind()
{
    return pending() && !drawing();
}

void finishPending();
/* Returns once all that was left here is done: the thread that asks does it itself, as soon as the lists' thread
 * is through with what it is at.  Nothing to do for the lists' own drawing. */
inline void finish()
{
    if (pending())
        finishPending();
}

/* A frame has gone out, of the `periodNs` nanoseconds each may take, and the game's thread waited `waitedNs` for the
 * GL thread to take it: whether the lists are to be drawn on their own thread from now on.  The game's thread asks,
 * once a frame. */
void frameDone(std::uint64_t periodNs, std::uint64_t waitedNs);

/* Whether the lists have their own thread and the game's no time to spare, by the last frames (frameDone): the ones
 * left at a frame's end are better drawn while it goes on than waited for. */
bool pressed();

/* How long the lists' thread drew and the others waited in finish or drew there themselves since this was
 * last asked, in nanoseconds. */
struct Times
{
    std::uint64_t drawn = 0, waited = 0;
};
Times takeTimes();

}  // namespace lists
}  // namespace port
}  // namespace nfs3hp

#endif
