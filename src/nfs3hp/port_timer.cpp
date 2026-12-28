#include "native_ea_threads.h"
#include "native_frontend_ealibrary.h"
#include "native_raceload.h"
#include "port_snd_stream.h"
#include "port_timer.h"
#include "os_time.h"

#include <lib/app.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>

/* EA's timer (the game's clock, cmn\timer.c), rewritten (port.h says how): a
 * thread of its own that Windows' multimedia timer wakes through an event,
 * once a tick, and that runs the functions registered with it -- up to eight;
 * the game registers one, the race's controls' tick (raceload::countTick) --
 * and counts the game's tick (0x79c1a4) and the thread's own (0x79c1a0); the
 * multimedia timer's callback that sets the next shot, re-arming itself, and
 * wakes the thread and the sound thread; the start and stop of the whole.
 *
 * The state, from 0x79c16c: +0 the whole milliseconds counted, +4 the step of
 * a tick (16.16 milliseconds: 1000 / rate), +8 the multimedia timer's
 * resolution, +0xc the time the next tick is due, +0x10 the thread's event,
 * +0x14 its thread's slot, +0x28 the multimedia timer's id, +0x2c the fraction
 * of a millisecond left over, +0x30 whether the timer runs, +0x34 the thread's
 * ticks and +0x38 the game's tick.  The callbacks' table is at 0x79c130 (the
 * code reaches it from 0x79c12c), the rate the timer was started at is
 * 0x5643d8 (0 while it does not run -- the sound library asks for it), and the
 * flag that makes Error stop the callbacks is 0x56441c.
 *
 * What the game's callers read: the registration's, the place the search ended
 * at; the start's two callers, nothing; the thread, the callback and the
 * stop are entered from Windows or the exit functions, and read no result.
 * The thread's function and the callback stay entries by address too, as the
 * thread's run and the port's timer call them.
 *
 * Not here: 0x48eef0, 0x48ef20 and 0x48ef30 -- a count of the callbacks and
 * the busy count's increment and decrement -- which nothing calls. */
namespace nfs3hp
{
namespace port
{

namespace
{

using stream::safepoint;

constexpr int32_t kCallbackCount = 8;
constexpr Table<u32> kCallbacks{0x79c130};
constexpr Var<u32> kTimeWhole{0x79c16c}, kTimeStep{0x79c170}, kTimerResolution{0x79c174}, kTimeNext{0x79c178};
constexpr Var<u32> kTimerEvent{0x79c17c}, kTimerHandle{0x79c194}, kTimeFraction{0x79c198}, kTimerRunning{0x79c19c};
constexpr Var<u32> kThreadTicks{0x79c1a0}, kClockTicks{0x79c1a4};
constexpr Var<u32> kServerEvent{0x79c168};
constexpr Var<u32> kBusy{0x55e2c4}, kResyncs{0x55e2d0}, kStarts{0x55e2d4};
constexpr Var<u32> kTimerRate{0x5643d8}, kExitFunction{0x56441c};
constexpr u32 kTimerThread = 0x79c180;  // the thread's slot, passed by address

/* The calls the timer makes.  The game's own functions (the events', the thread's, the sleep's, the
 * runtime's atexit, the low timer's signal and the functions registered) are typed cores called as C++. */
struct Calls
{
    App* app;
    /* 0x4dfb00: an event, auto-reset. */
    u32 createEvent()
    {
        return ea::newAutoEvent(app);
    }
    /* 0x4dfb20: `event` set. */
    void setEvent(u32 event)
    {
        ea::eventPosted(app, event);
    }
    /* 0x4dfb70: `event` waited on. */
    void waitEvent(u32 event)
    {
        ea::eventWaited(app, event);
    }
    /* 0x4dfc00: `event` closed. */
    void closeEvent(u32 event)
    {
        ea::eventClosed(app, event);
    }
    /* 0x4df8e0: `ms` slept. */
    void sleep(u32 ms)
    {
        ea::sleepFor(app, ms);
    }
    /* 0x4df7a0: a thread running `function`, its stack `stackBytes`, priority `priority`, into the record
     * at `record`; its handle. */
    u32 createThread(ea::ThreadMain function, u32 stackBytes, u32 priority, u32 record)
    {
        return ea::threadStarted(app, function, stackBytes, priority, record);
    }
    /* 0x4f2a78: the runtime's atexit. */
    void atExit(void (*function)(App* app))
    {
        frontend::ealibrary::atexitJump(app, function);
    }
    /* 0x4f2a60: the low timer's event signalled, if it has one. */
    void tickDone()
    {
        frontend::ealibrary::lowTimerSignal(app);
    }
    /* A registered function: the race controls' tick (native_raceload.cpp's countTick). */
    void registered(TimerCallback function)
    {
        switch (function)
        {
        case TimerCallback::RaceControlsTick:
            raceload::countTick(app);
            return;
        case TimerCallback::None:
            return;
        }
    }
    /* The game's milliseconds (os::time). */
    u32 ticks()
    {
        return os::time::ticks(app);
    }
};

/* port: the multimedia timer's calls the thread has not answered yet.  Its event is an automatic one: set twice before
 * the thread gets the context (a slow phone's game thread holds it for milliseconds) it wakes it once, and the tick
 * between was lost -- the race and its clock ran that much slower. */
u32 s_owed = 0;

/* 0x48eb90: the timer's thread: its event made, then each time the
 * multimedia timer sets it -- until the timer is stopped -- the ticks
 * counted, the time since the last turn taken into the milliseconds
 * (1193 / 65536 of the milliseconds' count: the code's fixed point), and the
 * registered functions run, until one that is not there. */
void runTimer(App* app)
{
    Calls c{app};
    u32 last = c.ticks();
    const u32 event = c.createEvent();
    int32_t fraction = 0;
    kTimerEvent.set(app, event);
    s_owed = 0;
    for (;;)
    {
        safepoint(app);
        c.waitEvent(kTimerEvent(app));
        if (kTimerRunning(app) == 0)
        {
            c.closeEvent(kTimerEvent(app));
            kTimerEvent.set(app, 0);
            kTimerRate.set(app, 0);
            return;
        }
        // Woken by a call already answered, with the one before it: none.  A second's at most, as tickTimer catches up.
        u32 owed = std::min(s_owed, 128u);
        s_owed = 0;
        kClockTicks.set(app, kClockTicks(app) + owed);
        kThreadTicks.set(app, kThreadTicks(app) + owed);
        const u32 now = c.ticks();
        fraction = int32_t(u32(fraction) + (now - last) * 0x4a9u);
        last = now;
        if (fraction > 0xffff)
        {
            kTimeWhole.set(app, kTimeWhole(app) + u32(fraction >> 16));
            fraction &= 0xffff;
        }
        for (; owed > 0; --owed)
            for (int32_t i = 0; i < kCallbackCount && kCallbacks(app, i) != 0; ++i)
            {
                safepoint(app);
                c.registered(TimerCallback(kCallbacks(app, i)));
            }
    }
}

/* 0x48ed00: the registered functions forgotten (what Error calls).  8. */
int32_t clearCallbacks(App* app)
{
    for (int32_t i = 0; i < kCallbackCount; ++i)
        kCallbacks.set(app, i, 0);
    return kCallbackCount;
}

/* 0x48ed30 (stdcall, 5 words it does not read): the multimedia timer's
 * callback, once a tick: the next tick's time moved on by a step (the
 * fraction of a tick kept), and the one-shot timer set again to go off then --
 * in a millisecond when late, the time taken again when late by more than a
 * second -- unless the timer is stopped; the timer's thread woken, and the
 * sound thread; the runtime's hook. */
void tickTimer(App* app)
{
    Calls c{app};
    const u32 sum = kTimeStep(app) + kTimeFraction(app);
    const bool running = kTimerRunning(app) != 0;
    const u32 wholeMs = u32(int32_t(sum) >> 16);
    kTimeFraction.set(app, sum & 0xffff);
    kTimeNext.set(app, kTimeNext(app) + wholeMs);
    if (running)
    {
        const u32 late = kTimeNext(app) - c.ticks();
        u32 delay = late - 1;
        if (int32_t(delay) < 1)
        {
            if (int32_t(delay) < -1000)
            {
                kTimeNext.set(app, c.ticks() + 1);
                kResyncs.set(app, kResyncs(app) + 1);
            }
            delay = 1;
        }
        // The next shot: this callback, handed 0, in `delay` ms.
        kTimerHandle.set(app, os::timers::start(app, delay, &timerTick, 0));
    }
    const u32 event = kTimerEvent(app);
    if (event != 0 && kBusy(app) == 0)
    {
        ++s_owed;
        c.setEvent(event);
    }
    const u32 server = kServerEvent(app);
    if (server != 0)
        c.setEvent(server);
    c.tickDone();
}

/* 0x48ee30: `function` registered to run with every tick -- in the first
 * free place, unless it is there already.  The place the search ended at: 8
 * when it found none, the function's own when it was there.  (The busy
 * count is raised and lowered: it ends as it was.) */
int32_t addCallback(App* app, TimerCallback id)
{
    const u32 function = u32(id);
    const u32 busy = kBusy(app);
    int32_t free = -1, i = 0;
    for (; i < kCallbackCount; ++i)
    {
        const u32 entry = kCallbacks(app, i);
        if (entry != 0 || free >= 0)
        {
            if (function == entry)
            {
                kBusy.set(app, busy);
                return i;
            }
        }
        else
            free = i;
    }
    if (free != -1)
        kCallbacks.set(app, free, function);
    kBusy.set(app, busy);
    return i;
}

/* 0x48ee90: `function` no longer registered -- the ones after it moved down a
 * place, the last place emptied.  The place the search ended at, after the
 * moving: 7 when it found it, 8 when it did not. */
int32_t removeCallback(App* app, TimerCallback id)
{
    const u32 function = u32(id);
    const u32 busy = kBusy(app);
    int32_t i = 0;
    while (i < kCallbackCount && kCallbacks(app, i) != function)
        ++i;
    if (i < kCallbackCount && kCallbacks(app, i) == function)
    {
        for (; i < kCallbackCount - 1; ++i)
            kCallbacks.set(app, i, kCallbacks(app, i + 1));
        kCallbacks.set(app, kCallbackCount - 1, 0);
    }
    kBusy.set(app, busy);
    return i;
}

/* 0x48ef50: the timer stopped, when it runs: the multimedia timer killed,
 * its period ended, the thread woken to find the flag and waited for until it
 * has closed its event; the state cleared. */
void stopClock(App* app)
{
    Calls c{app};
    if (kTimerRunning(app) != 0)
    {
        const u32 handle = kTimerHandle(app);
        kTimerRunning.set(app, 0);
        kTimerRate.set(app, 0);
        if (handle != 0)
            os::timers::stop(app, handle);
        // The port's timers keep to the millisecond: there is no period to end.
        const u32 event = kTimerEvent(app);
        if (event != 0)
            c.setEvent(event);
        for (;;)
        {
            safepoint(app);
            if (kTimerHandle(app) == 0 || kTimerEvent(app) == 0)
                break;
            c.sleep(1);
        }
    }
    kBusy.set(app, 0);
    kTimerResolution.set(app, 0);
    kTimerHandle.set(app, 0);
    kExitFunction.set(app, 0);
    kTimeFraction.set(app, 0);
}

/* 0x48eff0: the timer started at `rate` ticks a second (1 to 10000, else
 * 100): any before it stopped, the step taken from the rate, the multimedia
 * timer's capabilities asked and its resolution taken as a millisecond -- a
 * tick of less than that does not start it --, the thread made, the period
 * begun, the stop registered to run at exit, the first tick made by hand, and
 * the game's tick waited for to move on for as long as 5 ticks; if it does
 * not the timer is stopped and started again, once more. */
void startClock(App* app, u32 rate)
{
    Calls c{app};
    for (;;)
    {
        safepoint(app);
        // The stop at the top of a try.
        stopClock(app);
        int32_t ticksPerSecond = int32_t(rate);
        if (rate == 0 || ticksPerSecond < 1 || ticksPerSecond > 10000)
            ticksPerSecond = 100;
        const u32 flag = u32(ticksPerSecond);
        kTimeStep.set(app, 0x3e80000u / u32(ticksPerSecond));
        kTimeFraction.set(app, 0);
        kClockTicks.set(app, 0);
        kTimeWhole.set(app, 0);
        // The timers' shortest and longest delays asked for, into locals of the code's frame that
        // nothing reads; the resolution is 1.
        kTimerResolution.set(app, 1);
        if ((1u << 16) > kTimeStep(app))
        {
            kTimerRunning.set(app, 0);
            kTimerRate.set(app, 0);
            return;
        }
        // The timer's thread: its function, no parameter, priority 2.
        const u32 thread = c.createThread(&timerThread, 0, 2, kTimerThread);
        if (thread == 0)
        {
            kTimerRunning.set(app, 0);
            kTimerRate.set(app, 0);
            return;
        }
        // The port's timers keep to the millisecond: there is no period to begin.
        // The stop run at exit.
        c.atExit(&timerStopped);
        kTimerRate.set(app, flag);
        kTimerRunning.set(app, flag);
        if (flag != 0 && kTimerHandle(app) == 0)
        {
            // The first tick by hand: the busy count 1 meanwhile.
            const u32 busy = kBusy(app);
            kBusy.set(app, 1);
            kTimeNext.set(app, c.ticks());
            // call 0x48ed30 with five words of 0, which it does not read
            tickTimer(app);
            kBusy.set(app, busy);
        }
        // The game's tick waited for to move on, for 5 ticks of the rate at most.
        const u32 before = kClockTicks(app);
        const u32 started = c.ticks();
        const u32 deadline = started + 5 * kTimerRate(app);
        for (;;)
        {
            safepoint(app);
            if (c.ticks() >= deadline)
                break;
            if (before != kClockTicks(app))
                break;
            c.sleep(1);
        }
        if (before == kClockTicks(app))
        {
            stopClock(app);
            kStarts.set(app, kStarts(app) + 1);
            if (int32_t(kStarts(app)) < 2)
                continue;
        }
        if (kTimerRate(app) != 0)
            kExitFunction.set(app, 1);  // Error clears the callbacks (timerCallbacksCleared) before its box
        return;
    }
}

}  // namespace

/* The timer's two entries, 0x48eb90 (the thread's function) and 0x48ed30 (the multimedia timer's callback, whose
 * five words it does not read: `parameter` is unused; nobody reads its result, 0). */

void timerThread(App* app)
{
    runTimer(app);
}

nfs::u32 timerTick(App* app, nfs::u32 /*parameter*/)
{
    tickTimer(app);
    return 0;
}

/* The typed cores, for callers that call them as C++ (port_timer.h). */
void timerStarted(App* app, u32 rate)
{
    startClock(app, rate);
}

void timerStopped(App* app)
{
    stopClock(app);
}

u32 timerCallbackAdded(App* app, TimerCallback function)
{
    return u32(addCallback(app, function));
}

u32 timerCallbackRemoved(App* app, TimerCallback function)
{
    return u32(removeCallback(app, function));
}

u32 timerCallbacksCleared(App* app)
{
    return u32(clearCallbacks(app));
}

}  // namespace port
}  // namespace nfs3hp
