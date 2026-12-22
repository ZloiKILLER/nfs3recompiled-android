#ifndef NFS3HP_NATIVE_EA_THREADS_H
#define NFS3HP_NATIVE_EA_THREADS_H

#include "native_arena.h"

#include <game_extended.h>

/* native_ea_threads.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace ea
{

// The game's 0x4df870, EA's removethread: `thread` ended and its handle closed, `stale` the handle
// the main thread's case goes on with: what CloseHandle gives back.
nfs::u32 endThread(nfs::App* app, nfs::u32 thread, nfs::u32 stale);
// The game's 0x4df8e0: `ms` slept: what SleepEx gives back.
nfs::u32 sleepFor(nfs::App* app, nfs::u32 ms);
// The game's 0x4df930: whether this is `thread`'s (0 the main thread; -1 any).
bool isThreadNow(nfs::App* app, nfs::u32 thread);
// The game's 0x4df740: the threads set up, once: the lock; `eax` (as the code has it) when they are up already.
nfs::u32 threadsSetUp(nfs::App* app, nfs::u32 fallback);
// The game's 0x4dfb00: an event, auto-reset: its handle.
nfs::u32 newAutoEvent(nfs::App* app);
// The game's 0x4dfc10: an event that stays set until it is reset (manual-reset): its handle.
nfs::u32 newManualEvent(nfs::App* app);
// The game's 0x4dfb20: event `event` set: what SetEvent gives back.
nfs::u32 eventPosted(nfs::App* app, nfs::u32 event);
// The game's 0x4dfb30: event `event` set: what SetEvent gives back.
nfs::u32 eventSet(nfs::App* app, nfs::u32 event);
// The game's 0x4dfb70: event `event` waited on for ever: it, or 0 if the wait failed.
nfs::u32 eventWaited(nfs::App* app, nfs::u32 event);
// The game's 0x4dfb40: whether event `event` is set (taken, if auto-reset), without waiting.
bool eventPolled(nfs::App* app, nfs::u32 event);
// The game's 0x4dfbf0: the `count` handles at `handles` waited on for ever: the one set, or 0.
nfs::u32 eventsWaited(nfs::App* app, nfs::u32 count, const nfs::u32* handles);
// The game's 0x4dfd80: the matrix at `matrix` a rotation about x by the angle at `angle`: the
// cosine's bits.
nfs::u32 rotateAboutX(nfs::App* app, nfs::u32 matrix, nfs::u32 angle);
// The game's 0x4dfde0: the matrix at `matrix` a rotation about y by the angle at `angle`: the
// cosine's bits.
nfs::u32 rotateAboutY(nfs::App* app, nfs::u32 matrix, nfs::u32 angle);
// The game's 0x4dfe40: the matrix at `matrix` a rotation about z by the angle at `angle`: the
// cosine's bits.
nfs::u32 rotateAboutZ(nfs::App* app, nfs::u32 matrix, nfs::u32 angle);
// The same three on host pointers -- the nine floats of the matrix and the angle's float the
// caller's own, or the arena's (vertices::vec::floats) -- with the same arithmetic; they call
// nothing of the game's and never stop.
namespace host
{
nfs::u32 rotateAboutX(nfs::App* app, float* matrix, const float* angle);
nfs::u32 rotateAboutY(nfs::App* app, float* matrix, const float* angle);
nfs::u32 rotateAboutZ(nfs::App* app, float* matrix, const float* angle);
}  // namespace host
// The game's 0x4eb230: a random fraction, 0 to 65535/65536.
nfs::ExtendedResult randomFractionOf(nfs::App* app);
// The game's 0x4eb2e0: a lock made: the lock, or 0.
nfs::u32 newLock(nfs::App* app);
// The game's 0x4eb360: `lock` (a token) deleted and put back on the free list: the list's head
// before.
nfs::u32 lockFreed(nfs::App* app, nfs::u32 lock);
// The game's 0x4f9070: whether a DirectDraw surface is locked.
bool surfaceIsLocked(nfs::App* app);
// The game's 0x5221f0: the machine's physical memory in bytes.
nfs::u32 physicalBytes(nfs::App* app);
// The game's 0x4dfc00: the event `event` closed (CloseHandle): Windows' answer.
nfs::u32 eventClosed(nfs::App* app, nfs::u32 event);
// What a thread made by threadStarted runs.
using ThreadMain = void (*)(nfs::App* app);
// The game's 0x4df7a0: a thread running `function`, with a stack of `stackBytes` and EA's priority `priority`,
// into the record at `record` (a stack word): 1 if it was made, else 0.
nfs::u32 threadStarted(nfs::App* app, ThreadMain function, nfs::u32 stackBytes,
                       nfs::u32 priority, nfs::u32 record);
namespace host
{
// threadStarted into a record of the caller's own: five words.
nfs::u32 threadStarted(nfs::App* app, ThreadMain function, nfs::u32 stackBytes,
                       nfs::u32 priority, nfs::u32* record);
}  // namespace host
// The game's 0x4dfc50: the event `event` pulsed (PulseEvent): Windows' answer.
nfs::u32 eventPulse(nfs::App* app, nfs::u32 event);
// The game's 0x4dfc80: the event `event` set and its handle closed: CloseHandle's answer.
nfs::u32 eventSetClosed(nfs::App* app, nfs::u32 event);
// The game's 0x4dfcf0: Windows' last error (GetLastError).
nfs::u32 lastErrorOf(nfs::App* app);

}  // namespace ea

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
