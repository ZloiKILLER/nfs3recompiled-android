#include "native_ea_files.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_netsession.h"
#include "native_frontend_netlibrary.h"
#include "native_frontend_netlinks.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_appwindow.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_raceload.h"
#include "crt.h"
#include "native_vertices.h"
#include "os_threads.h"
#include "os_system.h"
#include "port_snd.h"
#include "port_snd_stream_calls.h"
#include "port_snd_calls.h"
#include "port_timer.h"
#include <SDL3/SDL.h>

#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include "race_float.h"

/* EA's threads, events, timers and locks: win\threads.c of EA's platform
 * library over Win32 -- and the small neighbours the linker left with it (the
 * rotation matrices, a random fraction, DirectDraw's surface lock flag, the
 * machine's memory).  The game's code calls each by the name it has here.
 *
 * Threads: set up the first time any of them is asked for, with the main
 * thread's id kept and a lock made for the game (0x564480) -- what EA keeps
 * of them for itself is the port's (whether they are set up, the main
 * thread's id).  A thread made by createThread is a record of five dwords the
 * caller keeps: its handle, its stack size, its priority (EA's, -3 to 3), 0,
 * its id; it is a host thread (os::threads), made suspended, that runs the
 * function handed over on a game thread's state of its own, and is let go.
 * Where a thread is asked for, 0 is the main thread and -1 the one asking.
 * The game's main, sound, file and network threads are made so.
 *
 * Events are the port's (os::events), auto-reset or manual; a wait is over
 * handles, giving back the handle that was set, or 0.  Times are in ms,
 * or in the game's ticks: 1000 / [0x5643d8] ms each, 100 a second where it is 0.
 *
 * Locks are the port's recursive mutexes (os::locks), each held by the game as
 * a token the port hands out (non-zero; the game stores it and tests it for 0).
 *
 * Each is a typed function under a name of its own, with a thunk under the
 * game's name where its address is still called (an event polled and a wait
 * on events, native_frontend_netlinks.cpp's; the rotation about z,
 * native_frontend_rendercars.cpp's and simroad.cpp's): it leaves the registers and
 * the x87's stack as the game's code does.  Other files' typed functions (a
 * vector made a unit long, Windows' pages got, a thread's function) as C++
 * (their headers); what the code keeps in its frame and hands
 * a callee by address is a C++ local here.  The x87's operations of the
 * rotations and the random fraction are fp's, in the game's order, a float
 * kept where the game stores one. */
namespace nfs3hp
{
namespace ea
{

namespace
{

using arena::at;
using arena::put;
using nfs::u32;
using nfs::s32;
using App = nfs::App;

// The lock made for the game; the game's ticks a second (0: 100).
constexpr u32 kGameLock = 0x564480, kTicksPerSecond = 0x5643d8, kDefaultTicks = 100;
// A thread's record: its handle, stack size, priority, 0, id.
constexpr u32 kHandle = 0, kStackSize = 4, kPriority = 8, kUnused = 0xc, kThreadId = 0x10;
// The threads as the functions are handed them: the main thread, the one asking.
constexpr u32 kTheMainThread = 0, kThisThread = 0xffffffff;
// The error code lastErrorText says (never set), and its text.
constexpr u32 kErrorCode = 0x9ef5bc, kNotImplemented = 0x549900;
// Where an Error is from (Error's file, function and line), and its texts.
constexpr u32 kWhereFile = 0x552190, kWhereFunction = 0x552194, kWhereLine = 0x552198;
constexpr u32 kThreadsFile = 0x549868;
constexpr u32 kCreateThreadName = 0x549878, kCreateThreadText = 0x549888, kCreateThreadLine = 0x9f;
constexpr u32 kRemoveThreadName = 0x5498c0, kRemoveThreadText = 0x5498d0, kRemoveThreadLine = 0xdc;
// DirectDraw's surfaces locked: the screen's, another's.
constexpr u32 kScreenLocked = 0x9f3d0c, kSurfaceLocked = 0x567180;
// The identity matrix, 1/65536 (a double).
constexpr u32 kIdentity = 0x564498, kOneIn65536 = 0x54b734;
constexpr u32 kOne = 0x3f800000;
// A matrix: 3 by 3 floats, by rows.
constexpr u32 kMatrixBytes = 0x24;

/* What EA keeps of its threads for itself: whether they are set up, and the main thread's id. */
bool s_threadsReady = false;
u32 s_mainThreadId = 0;

/* Error (0x401010) from win\threads.c's `function` at `line` with `text`:
 * where it is from set first, edx and ecx the file's and the function's
 * names as the code hands them over. */
void threadsError(App* app, u32 function, u32 line, u32 text)
{
    put(app, kWhereFile, kThreadsFile);
    put(app, kWhereFunction, function);
    put(app, kWhereLine, line);
    ea::error(app, text, arena::Words({}));
}

/* `ticks` of the game's in ms: times 1000 (as the code works it out, by
 * shifts and adds, so to 32 bits) over the ticks a second (100 where they are
 * 0), signed. */
u32 ticksToMs(App* app, u32 ticks)
{
    u32 rate = at(app, kTicksPerSecond);
    if (rate == 0)
        rate = kDefaultTicks;
    const std::int64_t ms = s32(ticks * 1000);
    return u32(ms / s32(rate));
}

/* What a wait gives: the handle that was set, or 0; and what the code is handed back of it, which
 * its callers find in ebx: the index of the one set, 0x102 when the time was up, -1 when the wait
 * failed. */
struct Wait
{
    u32 set;
    u32 result;
};

/* A wait on the `count` handles at `handles`, `ms` at most (os::kForever: for ever) (os::events):
 * the handle that was set, else 0. */
Wait waitForHandles(App* app, u32 count, const u32* handles, u32 ms)
{
    const auto wait = os::events::waitAny(app, handles, count, ms);
    switch (wait.ended)
    {
    case os::events::Ended::set:
        return Wait{handles[wait.index], wait.index};
    case os::events::Ended::timeUp:
        return Wait{0, 0x102};
    case os::events::Ended::failed:
        break;
    }
    return Wait{0, 0xffffffff};
}

/* The threads set up: the main thread's id kept (its thread block's, os::threads::currentId) and
 * the game's lock made: the lock back, as eax.  ecx and edx kept. */
u32 setUpThreads(App* app)
{
    s_mainThreadId = os::threads::currentId(app);
    s_threadsReady = true;
    const auto lock = ea::newLock(app);
    put(app, kGameLock, lock);
    return lock;
}

/* The threads set up if they are not yet, as each of their functions does
 * first, eax 0 handed over. */
void threadsReady(App* app)
{
    if (s_threadsReady)
        return;
    setUpThreads(app);
}

/* `thread` given EA's priority `priority`: the port runs every thread at
 * one priority (os::threads), so nothing is set; 1, a priority set, as the
 * code is told.  ecx kept. */
u32 setPriority(App* app, u32 thread, u32 priority)
{
    NFS2_USE(thread);
    NFS2_USE(priority);
    threadsReady(app);
    return 1;
}

/* EA's createthread: a thread running `function`, with a stack of
 * `stackBytes` and EA's priority `priority`, into the record's five words at `record` --
 * made suspended (its id kept), its priority set, let go, and this
 * thread's time given up.  1 if it was made, else 0.  Made while a DirectDraw
 * surface is locked, an Error says to unlock it first, and it is made all the
 * same.  The thread runs `function` on a game thread's state of
 * its own, its stack the port's 1 MB whatever `stackBytes` asks.  ecx left the
 * handle. */
u32 startThread(App* app, ThreadMain function, u32 stackBytes, u32 priority, u32* record)
{
    const bool locked = ea::surfaceIsLocked(app);
    if (locked)
    {
        threadsError(app, kCreateThreadName, kCreateThreadLine, kCreateThreadText);
    }
    threadsReady(app);
    NFS2_ASSERT(stackBytes <= 1024 * 1024);
    const os::threads::Started started = os::threads::start(
        app, [app, function]() { function(app); }, true);
    const u32 id = started.id;
    const u32 handle = started.handle;
    if (handle != 0)
    {
        record[kUnused / 4] = 0;
        record[kHandle / 4] = handle;
        record[kStackSize / 4] = stackBytes;
        record[kPriority / 4] = priority;
        record[kThreadId / 4] = id;
        setPriority(app, 0, priority);
        os::threads::resume(app, handle);
        os::threads::sleep(app, 0);
    }
    return handle != 0 ? 1 : 0;
}

}  // namespace

/* EA's removethread: `thread` ended and its handle closed: what CloseHandle
 * gives back.  None is the main thread, which an Error says cannot be removed
 * -- and then the code goes on with `stale`, the handle ebx held as it was
 * called (a bug of the game's, kept).  ebx, ecx and edx kept. */
u32 endThread(App* app, u32 thread, u32 stale)
{
    u32 handle = stale;
    if (thread == kTheMainThread)
    {
        // As deep as the code calls Error, ebx, ecx, edx and esi pushed: Error's own frame goes to its
        // callees.
        threadsError(app, kRemoveThreadName, kRemoveThreadLine, kRemoveThreadText);
    }
    else if (thread == kThisThread)
    {
        handle = os::threads::current(app);
    }
    else
    {
        handle = at(app, thread + kHandle);
    }
    os::threads::stop(app, handle);
    os::threads::close(handle);
    return 1;  // a handle let go: 1, as the code is told
}

/* `ms` slept (os::threads), eax the ms as the code has them there: 0, what
 * the code is told of a sleep.  ecx and edx kept. */
u32 sleepFor(App* app, u32 ms)
{
    os::threads::sleep(app, ms);
    return 0;
}

/* Whether this is `thread` (the main thread; any, for this one), by its id.
 * ecx and edx kept. */
bool isThreadNow(App* app, u32 thread)
{
    const u32 id = os::threads::currentId(app);
    threadsReady(app);
    if (thread == kTheMainThread)
        return id == s_mainThreadId;
    if (thread == kThisThread)
        return true;
    return id == at(app, thread + kThreadId);
}

namespace
{

/* The priority of `thread`, EA's: 0, normal, the one the port runs every
 * thread at (os::threads).  ecx and edx kept. */
u32 priorityOf(App* app, u32 thread)
{
    NFS2_USE(thread);
    threadsReady(app);
    return 0;
}

}  // namespace

u32 eventSet(App* app, u32 event)
{
    return os::events::set(app, event) ? 1 : 0;
}

namespace
{

u32 eventReset(App* app, u32 event)
{
    return os::events::reset(app, event) ? 1 : 0;
}

u32 eventPulsed(App* app, u32 event)
{
    os::events::pulse(app, event);
    return 1;
}

u32 handleClosed(App* app, u32 event)
{
    NFS2_USE(app);
    os::events::close(event);
    return 1;  // a handle let go: 1, as the code is told
}

/* The system's error set: the port keeps no error's code, so nothing is; 0. */
u32 lastErrorSet(App* app, u32 code)
{
    NFS2_USE(app);
    NFS2_USE(code);
    return 0;
}

/* An event, not set, unnamed: manual-reset or not.  ecx and edx kept. */
u32 newEvent(App* app, u32 manual)
{
    return os::events::make(app, manual != 0, false);
}

/* Whether `event` is set within `ms` (taken, if auto-reset): whether the handle the wait gives
 * back is it -- so an event of 0, which is no event, is said to be set by the wait failing. */
bool eventSetWithin(App* app, u32 event, u32 ms)
{
    return waitForHandles(app, 1, &event, ms).set == event;
}

}  // namespace

/* Whether `event` is set, without waiting.  edx kept. */
bool eventPolled(App* app, u32 event)
{
    return eventSetWithin(app, event, 0);
}

/* The `count` handles at `handles` waited on for ever: the one set, or 0. */
u32 eventsWaited(App* app, u32 count, const u32* handles)
{
    return waitForHandles(app, count, handles, os::kForever).set;
}

/* `event` waited on for ever: it, or 0 if the wait failed.  edx kept. */
u32 eventWaited(App* app, u32 event)
{
    return waitForHandles(app, 1, &event, os::kForever).set;
}

namespace
{

/* `event` set and its handle let go: 1.  ecx and edx kept. */
u32 eventSetAndClosed(App* app, u32 event)
{
    os::events::set(app, event);
    os::events::close(event);
    return 1;
}

/* EA's stub: the error's code (0x9ef5bc's low word, which nothing sets) --
 * with `buffer`, "[%5d] sorry, not implemented" printed into it first.  The
 * edx the code pushes above sprintf's arguments is a word sprintf never
 * reads. */
u32 errorText(App* app, u32 buffer)
{
    if (buffer != 0)
    {
        crt::sprintf(app, buffer, kNotImplemented,
                                                       arena::Words({at(app, kErrorCode) & 0xffff}));
    }
    return at(app, kErrorCode) & 0xffff;
}

void putFloat(App* app, u32 address, float value)
{
    app->getMemory<float>(address) = value;
}

/* fld; fchs; fstp: the float of `bits` negated through the x87. */
float negated(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return float(-nfs::Extended(value));
}

/* A turn's sine and cosine, as bits. */
struct Turn
{
    u32 sine;
    u32 cosine;
};

/* The sine and cosine of the float the caller holds at `angle` (0x4ea970), kept as the floats
 * the code stores. */
Turn turnOfFloat(App* app, const float* angle)
{
    float sine, cosine;
    frontend::simcameras::host::sineCosine(app, angle, &sine, &cosine);
    Turn turn;
    std::memcpy(&turn.sine, &sine, sizeof turn.sine);
    std::memcpy(&turn.cosine, &cosine, sizeof turn.cosine);
    return turn;
}

/* The sine and cosine of the angle at `angle` (the rotation's argument), as
 * the rotations work them out -- the code keeps them in its frame below the
 * ebx, ecx and edx it pushes; here they are turnOfFloat's own. */
Turn turnOf(App* app, u32 angle)
{
    return turnOfFloat(app, vertices::vec::floats(app, angle));
}

/* The word of those bits at m[k], as mov dword moves it. */
void putBits(float* m, u32 k, u32 bits)
{
    std::memcpy(m + k, &bits, sizeof bits);
}

/* The rotation about x of `turn` into the nine floats at `m`, in the code's order. */
void aboutX(float* m, const Turn& turn)
{
    putBits(m, 0, kOne);
    putBits(m, 1, 0);
    putBits(m, 2, 0);
    putBits(m, 3, 0);
    putBits(m, 4, turn.cosine);
    putBits(m, 6, 0);
    putBits(m, 5, turn.sine);
    m[7] = negated(turn.sine);
    putBits(m, 8, turn.cosine);
}

/* The rotation about y of `turn` into the nine floats at `m`, in the code's order. */
void aboutY(float* m, const Turn& turn)
{
    putBits(m, 1, 0);
    putBits(m, 0, turn.cosine);
    putBits(m, 3, 0);
    putBits(m, 4, kOne);
    putBits(m, 5, 0);
    m[2] = negated(turn.sine);
    putBits(m, 7, 0);
    putBits(m, 6, turn.sine);
    putBits(m, 8, turn.cosine);
}

/* The rotation about z of `turn` into the nine floats at `m`, in the code's order. */
void aboutZ(float* m, const Turn& turn)
{
    putBits(m, 0, turn.cosine);
    putBits(m, 2, 0);
    putBits(m, 1, turn.sine);
    m[3] = negated(turn.sine);
    putBits(m, 5, 0);
    putBits(m, 6, 0);
    putBits(m, 7, 0);
    putBits(m, 8, kOne);
    putBits(m, 4, turn.cosine);
}

}  // namespace

/* The matrix at `matrix` (3 by 3 floats, by rows) a rotation about x by the
 * angle at `angle`: the cosine's bits back, which the code leaves in eax. */
u32 rotateAboutX(App* app, u32 matrix, u32 angle)
{
    const Turn turn = turnOf(app, angle);
    aboutX(vertices::vec::floats(app, matrix), turn);
    return turn.cosine;
}

/* rotateAboutX on host pointers: the sine and cosine kept as floats of its own, not in a frame. */
u32 host::rotateAboutX(App* app, float* matrix, const float* angle)
{
    const Turn turn = turnOfFloat(app, angle);
    aboutX(matrix, turn);
    return turn.cosine;
}

/* The matrix at `matrix` a rotation about y by the angle at `angle`: the
 * cosine's bits back. */
u32 rotateAboutY(App* app, u32 matrix, u32 angle)
{
    const Turn turn = turnOf(app, angle);
    aboutY(vertices::vec::floats(app, matrix), turn);
    return turn.cosine;
}

/* rotateAboutY on host pointers, as rotateAboutX's. */
u32 host::rotateAboutY(App* app, float* matrix, const float* angle)
{
    const Turn turn = turnOfFloat(app, angle);
    aboutY(matrix, turn);
    return turn.cosine;
}

/* The matrix at `matrix` a rotation about z by the angle at `angle`: the
 * cosine's bits back. */
u32 rotateAboutZ(App* app, u32 matrix, u32 angle)
{
    const Turn turn = turnOf(app, angle);
    aboutZ(vertices::vec::floats(app, matrix), turn);
    return turn.cosine;
}

/* rotateAboutZ on host pointers, as rotateAboutX's. */
u32 host::rotateAboutZ(App* app, float* matrix, const float* angle)
{
    const Turn turn = turnOfFloat(app, angle);
    aboutZ(matrix, turn);
    return turn.cosine;
}

namespace
{

/* The matrix at `matrix` a rotation by the angle at `angle` about the axis at
 * `axis` (made a unit long first, 0x4e01c0): with s and c its sine and
 * cosine, t 1 - c, x y z the axis, t x x + c, t x y + s z, t x z - s y;
 * t x y - s z, t y y + c, t y z + s x; t x z + s y, t y z - s x, t z z + c --
 * t x kept as the float the code stores and reloads.  An angle of 0 (either
 * sign) gives the identity (0x564498).  eax as the calls leave it. */
void rotateAboutAxis(App* app, u32 axis, u32 angle, u32 matrix)
{
    if ((at(app, angle) & 0x7fffffff) == 0)
    {
        for (u32 i = 0; i < kMatrixBytes; i += 4)
            put(app, matrix + i, at(app, kIdentity + i));
        return;
    }
    // The sine, the cosine and the axis made a unit long, which the code keeps
    // in its frame below the ecx, esi and edi it pushes.
    float sine, cosine;
    frontend::simcameras::host::sineCosine(app, vertices::vec::floats(app, angle), &sine, &cosine);
    float unit[3];
    vertices::vec::unit(vertices::vec::floats(app, axis), unit);
    const nfs::Extended s = nfs::Extended(sine), c = nfs::Extended(cosine);
    const nfs::Extended x = nfs::Extended(unit[0]), y = nfs::Extended(unit[1]), z = nfs::Extended(unit[2]);
    const nfs::Extended sx = fp::mul(s, x);
    const nfs::Extended sy = fp::mul(s, y);
    const nfs::Extended sz = fp::mul(s, z);
    const nfs::Extended t = fp::sub(1.0, c);
    const nfs::Extended tx = fp::mul(t, x);
    const nfs::Extended ty = fp::mul(t, y);
    const float txKept = float(tx);
    const nfs::Extended txx = fp::mul(tx, x);
    const nfs::Extended tz = fp::mul(t, z);
    putFloat(app, matrix, float(fp::add(txx, c)));
    putFloat(app, matrix + 4, float(fp::add(fp::mul(nfs::Extended(txKept), y), sz)));
    putFloat(app, matrix + 8, float(fp::sub(fp::mul(nfs::Extended(txKept), z), sy)));
    putFloat(app, matrix + 0xc, float(fp::sub(fp::mul(ty, x), sz)));
    putFloat(app, matrix + 0x10, float(fp::add(fp::mul(ty, y), c)));
    putFloat(app, matrix + 0x14, float(fp::add(fp::mul(ty, z), sx)));
    putFloat(app, matrix + 0x18, float(fp::add(sy, fp::mul(tz, x))));
    putFloat(app, matrix + 0x1c, float(fp::sub(fp::mul(tz, y), sx)));
    putFloat(app, matrix + 0x20, float(fp::add(fp::mul(tz, z), c)));
}

}  // namespace

/* A random fraction, 0 to 65535/65536: eaRandom's (0x4e0d88, the SND
 * library's next random number) low word, as a 64-bit integer, times the
 * double 1/65536. */
nfs::ExtendedResult randomFractionOf(App* app)
{
    const u32 drawn = port::nextRandom(app);
    return fp::mul(nfs::Extended(drawn & 0xffff), nfs::Extended(app->getMemory<double>(kOneIn65536)));
}

/* A lock made: the port's lock (os::locks) and its token, which the game keeps in its records.
 * 0 if there was no room.  ecx and edx kept. */
u32 newLock(App* app)
{
    threadsReady(app);
    return os::locks::make();
}

/* `lock` (none: nothing) deleted, the next to be made again: the one that was next before back
 * (0 for none).  ecx and edx kept. */
u32 lockFreed(App* app, u32 lock)
{
    NFS2_USE(app);
    if (lock == 0)
        return 0;
    return os::locks::remove(lock);
}

/* Whether a DirectDraw surface is locked: the screen's, or another's. */
bool surfaceIsLocked(App* app)
{
    return at(app, kScreenLocked) != 0 || at(app, kSurfaceLocked) != 0;
}

/* The machine's physical memory in bytes, as the port tells it.  ecx and edx
 * kept. */
u32 physicalBytes(App* app)
{
    NFS2_USE(app);
    return os::memory::kPhysicalBytes;
}

/* 0x4df740: setUpThreads, once: eax left the lock (as it was, set up
 * already). */
u32 threadsSetUp(App* app, u32 fallback)
{
    if (!s_threadsReady)
        return setUpThreads(app);
    return fallback;
}

/* 0x4dfb00's core: newEvent, auto-reset. */
u32 newAutoEvent(App* app)
{
    return newEvent(app, 0);
}

/* 0x4dfc10's core: newEvent, manual-reset. */
u32 newManualEvent(App* app)
{
    return newEvent(app, 1);
}

/* 0x4dfb20's core: eventSet of `event`, handed in edx. */
u32 eventPosted(App* app, u32 event)
{
    return eventSet(app, event);
}

/* 0x4dfc00's and 0x4dfcf0's typed cores (native_ea_threads.h): as their thunks run them. */
u32 eventClosed(App* app, u32 event)
{
    return handleClosed(app, event);
}

u32 lastErrorOf(App* app)
{
    NFS2_USE(app);
    return 0;
}

u32 threadStarted(App* app, ThreadMain function, u32 stackBytes, u32 priority, u32 record)
{
    return startThread(app, function, stackBytes, priority, &app->getMemory<u32>(record));
}

u32 host::threadStarted(App* app, ThreadMain function, u32 stackBytes, u32 priority, u32* record)
{
    return startThread(app, function, stackBytes, priority, record);
}

u32 eventPulse(App* app, u32 event)
{
    return eventPulsed(app, event);
}

u32 eventSetClosed(App* app, u32 event)
{
    return eventSetAndClosed(app, event);
}

}  // namespace ea
}  // namespace nfs3hp
