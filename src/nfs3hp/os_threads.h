#ifndef NFS3HP_OS_THREADS_H
#define NFS3HP_OS_THREADS_H

#include "os_system.h"

#include <functional>

/* The port's threads, locks and events, as the game's code needs them: host threads (SDL's),
 * recursive mutexes and condition variables, kept by the port.  The game's threads share one
 * context (the application's, lockContext / unlockContext) and take turns with it: whatever can
 * wait -- a lock another thread holds, an event, a sleep, a thread's end -- lets the context go
 * while it waits and takes it back after, so the thread it waits for can run.  Those take the
 * thread's state, and throw nfs::Stopped when the thread has been asked to stop (stopIfAsked):
 * it goes no further.
 *
 * What the game holds of a thread or an event is a number of the port's own (os::Handle), from
 * a range of its own: threads::close and events::close let them go.  A lock is held by a token
 * of the port's own (locks::make). */
namespace nfs3hp
{
namespace os
{

/* The milliseconds of a wait that has no end: the game's -1. */
constexpr nfs::u32 kForever = 0xffffffff;

/* ---- Locks ---- */

namespace locks
{

/* The game's locks: each is a recursive mutex the port keeps in a table of its own, and the game
 * holds it by a token, a non-zero 32-bit number it only stores, tests for 0 and hands back (0 is
 * none).  Nothing of the lock is in the game's memory.  A token never made (0 as well) is one lock
 * shared by every such token, said once in the log. */

/* A lock made: its token (one not held), or 0 when there is no room for another. */
nfs::u32 make();

/* The lock of `token` let go of: its token is the next one made.  The token of the lock let go of
 * before it (0: none) back. */
nfs::u32 remove(nfs::u32 token);

/* The lock `section` (a token) taken: at once when nobody else holds it, else the context let go
 * while it waits.  A thread asked to stop while it waited goes no further, and does not hold it. */
void enter(App* app, nfs::u32 section);

/* The lock `section` given back, then the context let go and taken back: a thread that waits
 * for the lock gets its turn. */
void leave(App* app, nfs::u32 section);

/* A lock the game holds by handle, named `name`, taken by the thread that asks when `held`: its
 * handle.  Its name is its own: it never finds another's, so nothing else can ever wait for it,
 * and the port keeps no mutex for it -- only its handle. */
Handle named(App* app, const char* name, bool held);

}  // namespace locks

/* ---- Threads ---- */

namespace threads
{

/* A thread made: its handle and its id. */
struct Started
{
    Handle handle;
    nfs::u32 id;
};

/* A thread that runs `body`, C++, waiting to be resumed when `suspended`.  The body runs on a game
 * thread state of its own (nfs::thisThread) as the application sets one up for the game's threads:
 * 1 MB of room in the game's memory for its records, its floating-point environment fresh, and the
 * application's context taken for it while it runs. */
Started start(App* app, std::function<void()> body, bool suspended);

/* The thread `thread` made suspended let go to run. */
void resume(App* app, Handle thread);

/* The thread `thread` asked to stop and waited for until it has ended. */
void stop(App* app, Handle thread);

/* The thread that asks ends here (nfs::Stopped, caught at its top). */
[[noreturn]] void exit();

/* A handle of a thread (start's, resume's, or current's) let go; false for one that is not a
 * thread's.  The thread whose last handle goes is stopped and waited for, as when the game ends. */
bool close(Handle thread);

/* Every thread start made and still held asked to stop and waited for, in the order they were
 * made: the game's end, before anything the threads use is let go.  With one still running after 3 s
 * the process ends there. */
void shutdown();

/* A handle of the thread that asks, a new one each time (the game lets each go). */
Handle current(App* app);

/* The id of the thread that asks, as the game's own threads code sees it: the port does not keep the
 * thread id the original's thread block had (fs:[4]), so it is 0 on every thread.  EA's threads code
 * (native_ea_threads.cpp) compares it with the ids it kept: "the main thread" is then every thread, and no
 * thread record is the thread that asks. */
nfs::u32 currentId(App* app);

/* The port's id of the host thread that asks: a thread's of start's, its id; 1 for any other (the
 * game's main thread, the timer's and SDL's sound threads).  A thread told to stop while it waits for
 * the window's events is woken by it (nfs::g_threadStopEvent). */
nfs::u32 hostId();

/* `ms` slept, the context let go meanwhile. */
void sleep(App* app, nfs::u32 ms);

/* The port runs every thread at one priority: none is set, each is said to be normal. */

}  // namespace threads

/* ---- Events ---- */

namespace events
{

/* An event, set or not (`set`).  A wait that finds it set clears it, unless it is `manual`.
 * `name` (none: nullptr) is its own: it never finds another's. */
Handle make(App* app, bool manual, bool set, const char* name = nullptr);

/* A handle of an event let go; false for one that is not an event's. */
bool close(Handle event);

/* The event `event` set: false when `event` is no event. */
bool set(App* app, Handle event);

/* The port never resets an event: the game's code that would is never reached.  Asked anyway, it
 * says so in the log: false. */
bool reset(App* app, Handle event);

/* The event `event` set for the threads that wait on it now, and cleared once they have seen it;
 * with none waiting it stays as it is. */
void pulse(App* app, Handle event);

/* How a wait ends: an event set (`index` its place among those waited on, the first found), the
 * time up with none set, or a handle among them that is no event. */
enum class Ended
{
    set,
    timeUp,
    failed,
};

struct Wait
{
    Ended ended;
    nfs::u32 index;
};

/* The `count` events at `handles` waited on until one is set, `ms` at most (kForever: for ever, 0:
 * a look without waiting); the context let go meanwhile. */
Wait waitAny(App* app, const Handle* handles, nfs::u32 count, nfs::u32 ms);

/* The event `event` waited on, the same way. */
Wait wait(App* app, Handle event, nfs::u32 ms);

}  // namespace events

}  // namespace os
}  // namespace nfs3hp

#endif
