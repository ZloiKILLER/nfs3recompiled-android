#include "port_snd_stream.h"
#include "isnd_calls.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_appwindow.h"
#include "native_game.h"
#include "port_snd_calls.h"
#include "port_snd_stream_calls.h"
#include "port_snd_voices.h"

#include <SDL3/SDL.h>
#include <lib/drawthreads.h>
#include <lib/timer.h>
#include <cstdint>

/* EA's SND library's start and end (cmn\sinit.c, win\sdriver.c) and the sound
 * thread under it, rewritten (port.h says how): SNDinit checks the mode
 * against eacsnd's, loads eacsnd and has the game's message thread start the
 * driver -- the mixer, eacsnd's own start, the sound thread that serves the
 * library 100 times a second, the audio focus handler -- and waits for it;
 * SNDrestore undoes it all.
 *
 * The driver's state at 0x9ef600: +0 eacsnd's module, +4 the sound thread
 * started, +5 the focus handler added, +6 the restore registered at exit, +7
 * the message done, +8 the mode, +0xc the driver's result, +0x10 the mode
 * asked for, +0x14 the rate, +0x16 the rate set; eacsnd's functions at
 * +0x1c on (isnd.h's kDirect*), called through arena::sound (isnd_calls.h),
 * and at +0x54 what the driver's start calls for the effect bus: the game's
 * iSNDwinsetfx (0x502ff0), once SNDfxinitbus has put it there (setBusType,
 * port_snd_fx.cpp), else 0.
 * The sound thread's server, its thread and its event are at 0x79c150.
 *
 * What the callers read of the registers: SNDinit's (eight of them, all in
 * the game's options) `mov edx, eax` at once; iSNDmessageinit's, the game's
 * message window, only eax; the others' are the library's own, which read
 * what they keep.  So each gives back its result and nothing else. */
namespace nfs3hp
{
namespace port
{

namespace
{

using stream::safepoint;

constexpr Var<u32> kDriverModule{0x9ef600}, kDriverMode{0x9ef608}, kDriverResult{0x9ef60c}, kDriverModeAsked{0x9ef610};
constexpr Var<uint8_t> kThreadStarted{0x9ef604}, kFocusAdded{0x9ef605}, kAtExit{0x9ef606}, kMessageDone{0x9ef607};
constexpr Var<u32> kSetFx{0x9ef654};             // non-0 once the bus type is set: the driver's start applies it
constexpr Var<u32> kTicksHigh{0xa09b00};          // the high word of the 100 Hz tick's count
constexpr Var<u32> kSoundTick{0xa09b08};          // non-0: the library's 100 Hz tick (port::tickSoundFrom) is the game's tick
constexpr Table<u32> kRestores{0xa09b28};         // the Restore SNDrestore runs, in the order below
constexpr int32_t kRestoreOrder[] = {3, 4, 1, 2, 0};  // 0xa09b34, 0xa09b38, 0xa09b2c, 0xa09b30, 0xa09b28
constexpr Var<u32> kLeaveAll{0x564420};           // non-0 while the game's Error would leave the library's lock
constexpr Var<u32> kSoundRunning{0x5643d8};       // the game's timer: its rate, 0 when stopped
constexpr Var<u32> kBusType{0xa0a25c};            // the effect bus's type, which kSetFx's function gets
// The sound thread's (the game's sound server).
constexpr Var<u32> kServer{0x79c150}, kServerThread{0x79c154}, kServerEvent{0x79c168};

constexpr u32 kMessageNumber = 0x8200;            // the message the driver's start and end are sent as

constexpr Where kMessageError{0x549b10, 0x549f54};  // iSNDmessageinit's
constexpr Where kInitError{0x549b10, 0x549fbc};     // iSNDinit's
constexpr Where kVerifyError{0x54a098, 0x54a0a4};   // iSNDverifymode's

/* The bus's effect `type` applied where kSetFx is set: iSNDwinsetfx (0x502ff0),
 * which setBusType makes the function there, as C++ (applyBusEffect).  Its
 * result. */
int32_t busEffect(App* app, u32 type)
{
    return applyBusEffect(app, type);
}

/* The cores: what the game's entries below do, with their arguments and a
 * result. */

/* 0x4e217c (iSNDunloaddll): eacsnd unloaded, when it was loaded.  0. */
int32_t unloadDriver(App* app)
{
    kDriverModule.set(app, 0);

    return 0;
}

/* 0x4e2228 (SNDsetrate): the offset the library adds to a sample's priority
 * (the low word of the argument; the game's options pick 0 or -50).  0. */
void setPriorityOffset(App* app, uint16_t offset)
{
    kPriorityOffset.set(app, int16_t(offset));
}

/* 0x48ec80: the sound thread's server `server` (0 none): a first one starts the
 * thread (waited for until its event is there), none ends it (its event set
 * and the thread waited for until it is gone). */
void setServer(App* app, u32 server)
{
    kServer.set(app, server);
    if (server != 0 && kServerEvent(app) == 0)
    {
        // The thread made.
        ea::threadStarted(app, &soundThread, 0u, 3u, kServerThread.at);
        while (kServerEvent(app) == 0)
        {
            safepoint(app);
            ea::sleepFor(app, 0u);
        }
    }
    else if (kServer(app) == 0 && kServerEvent(app) != 0)
    {
        const u32 event = kServerEvent(app);
        ea::eventPosted(app, event);
        while (kServerEvent(app) != 0)
        {
            safepoint(app);
            ea::sleepFor(app, 0u);
        }
    }
}

}  // namespace

/* 0x48ec40: the sound thread: its event made, the server (0x79c150) run each
 * time the event is set, until there is none.  The result is the event's close's. */
int32_t serveSounds(App* app)
{
    const u32 made = ea::newAutoEvent(app);
    kServerEvent.set(app, made);
    for (;;)
    {
        safepoint(app);
        const u32 server = kServer(app);
        if (server == 0)
            break;
        // The server (it takes no register): what setServer sets, the only one, SoundServeHandler
        // (native_game.cpp's), as C++.
        ea::soundServed(app);
        ea::eventWaited(app, kServerEvent(app));
    }
    const u32 closed = ea::eventClosed(app, kServerEvent(app));
    kServerEvent.set(app, 0);
    return int32_t(closed);
}

namespace
{

/* 0x4e2754 (iSNDverifymode): mode `mode` (-1 any) against eacsnd's caps: its
 * format (8 before 2, 4, 1), its rate (8, 0x10, 4, 0x20, 2, 1, in the second
 * byte) and stereo (0x20000) as both have them.  0 with an error for no format
 * or no rate.  `second` goes to SNDcaps in the original (which ignores it). */
int32_t verifyMode(App* app, u32 mode, u32 second)
{
    NFS2_USE(second);
    // SNDcaps (native_game.cpp's).
    const u32 got = ea::soundCaps(app);
    const u32 caps = got;
    const u32 both = (mode == 0xffffffff ? caps : mode) & caps;
    const u32 formats = both & 0xff, rates = both & 0xff00;
    const u32 stereo = mode == 0xffffffff ? 0 : both & 0xff0000;
    if (formats == 0)
    {
        fail(app, kVerifyError, 0xfc, {0x54a0b4}, both);
        return 0;
    }
    if (rates == 0)
    {
        fail(app, kVerifyError, 0x104, {0x54a100}, both);
        return 0;
    }
    u32 result = formats & 8 ? 8 : formats & 2 ? 2 : formats & 4 ? 4 : 1;
    const u32 r = rates >> 8;
    result |= (r & 8 ? 8 : r & 0x10 ? 0x10 : r & 4 ? 4 : r & 0x20 ? 0x20 : r & 2 ? 2 : 1) << 8;
    if (stereo & 0x20000)
        result |= 0x20000;
    return int32_t(result);
}

/* The focus handler set (the game's 0x4cc860, a menu file's). */
void setFocus(App* app, u32 handler)
{
    frontend::appwindow::setFocusCallback(app, handler);
}

}  // namespace

/* 0x4e225c (iSNDmessageinit, stdcall 24): the driver's message, on the game's
 * message thread, for window `window`: `command` 0 starts the driver -- eacsnd
 * checked for the mode, the rate taken from it, the mixer and eacsnd started,
 * the sound thread and the focus handler added -- another ends it.  The
 * result in 0x9ef60c, the message done.  0; `ifBusy` is what the caller left,
 * which an error is told. */
int32_t driverMessage(App* app, u32 window, u32 command, u32 ifBusy)
{
    const auto done = [&]() -> int32_t {
        kMessageDone.set(app, 1);
        return 0;
    };
    if (command != 0)
    {
        if (kThreadStarted(app) != 0)
        {
            kThreadStarted.set(app, 0);
            setServer(app, 0);
        }
        if (kFocusAdded(app) != 0)
        {
            setFocus(app, 0);
            kFocusAdded.set(app, 0);
        }
        arena::sound<isnd::kDirectStop, &eacsnd::stop>(app);
        kDriverResult.set(app, 0);
        return done();
    }
    if (window == 0)
    {
        fail(app, kMessageError, 0x2d9, {0x549f64}, ifBusy);
    }
    const u32 mode = kDriverModeAsked(app);
    const u32 caps = arena::sound<isnd::kDirectCaps, &eacsnd::caps>(app, window);
    if (int32_t(caps) <= 0)
    {
        kDriverResult.set(app, caps);
        return done();
    }
    const u32 flags = mode >> 8;
    uint16_t rate;
    if (flags & 8)
        rate = 0x5622;
    else if (flags & 4)
        rate = 0x3e80;
    else if (flags & 0x10)
        rate = 0x7d00;
    else if (flags & 0x20)
        rate = 0xac44;
    else if (flags & 2)
        rate = 0x2b11;
    else
    {
        fail(app, kMessageError, 0x2f7, {0x549f98}, kMessageError.file);
        kDriverResult.set(app, 0xfffffff8);
        return done();
    }
    kMixRate.set(app, rate);
    kDriverMode.set(app, mode);
    if (kAtExit(app) == 0)
    {
        // The restore registered to run at exit (the runtime's atexit, through a menu file's jump).
        frontend::ealibrary::atexitJump(app, &endLibrary);
        kAtExit.set(app, 1);
    }
    // The mixer's start, with the mode.
    startMixer(app, kDriverMode(app));
    if (kSetFx(app) != 0)
    {
        busEffect(app, kBusType(app));
    }
    const u32 started = arena::sound<isnd::kDirectStart, &eacsnd::start>(app, mode, window);
    kDriverResult.set(app, started);
    if (int32_t(kDriverResult(app)) < 0)
        return done();
    if (kThreadStarted(app) == 0)
    {
        setServer(app, 1);
        kThreadStarted.set(app, 1);
    }
    if (kFocusAdded(app) == 0)
    {
        setFocus(app, 1);
        kFocusAdded.set(app, 1);
    }
    kDriverResult.set(app, 0);
    return done();
}

namespace
{

/* 0x4e253c (iSNDrestore): the driver ended by the message thread (or, with
 * none, its sound thread and focus handler taken here) and eacsnd unloaded.
 * The driver's result. */
int32_t stopSoundDriver(App* app)
{
    kMessageDone.set(app, 0);
    // The message sent (a menu file's 0x4cc7c0, with its four arguments).
    const u32 sent = frontend::appwindow::postMessage(app, kMessageNumber, 1u, 0u, 0u);
    if (sent == 0)
    {
        if (kThreadStarted(app) != 0)
        {
            kThreadStarted.set(app, 0);
            setServer(app, 0);
        }
        if (kFocusAdded(app) != 0)
        {
            setFocus(app, 0);
            kFocusAdded.set(app, 0);
        }
        kDriverResult.set(app, 0);
    }
    else
        while (kMessageDone(app) == 0)
        {
            safepoint(app);
            ea::sleepFor(app, nfs::timeSuspended() ? 50u : 0u);  // port: the window's thread sleeps till the app is back
        }
    unloadDriver(app);
    kLeaveAll.set(app, 0);
    return int32_t(kDriverResult(app));
}

/* 0x4e2450 (iSNDinit): the driver started for mode `mode`: eacsnd loaded, the
 * message sent to the game's message thread and waited for.  The driver's
 * result; -16 without the timer or the window. */
int32_t startSoundDriver(App* app, u32 mode)
{
    kDriverModeAsked.set(app, mode);
    kLeaveAll.set(app, 1);
    // iSNDloaddll (native_game.cpp's; the mode it is handed it does not read).
    ea::soundDriverLoaded(app);
    if (kSoundRunning(app) == 0)
    {
        fail(app, kInitError, 0x349, {0x549fc8}, kInitError.function);
        return int32_t(0xfffffff0);
    }
    // The game's window (AcquireWindow's core).
    const u32 window = ea::acquireWindow(app);
    if (window == 0)
    {
        fail(app, kInitError, 0x351, {0x54a004}, window);
        return int32_t(0xfffffff0);
    }
    // The message's handler (a menu file's 0x4cc6d0, stdcall).
    frontend::appwindow::handlerSet(app, kMessageNumber, frontend::appwindow::WindowHandler::SoundMessage);
    kMessageDone.set(app, 0);
    frontend::appwindow::postMessage(app, kMessageNumber, 0u, 0u, 0u);
    // The message thread's answer waited for, as the code waits: a slice
    // given up a time; port: longer with the app in the background, where the
    // window's thread sleeps till it is back.
    while (kMessageDone(app) == 0)
    {
        safepoint(app);
        ea::sleepFor(app, nfs::timeSuspended() ? 50u : 0u);
    }
    return int32_t(kDriverResult(app));
}

/* 0x4e2630 (SNDinit): the library started for mode `mode`: its voices (16 when
 * none were asked for), its tick, its lock, the master volume; the mode
 * verified, the driver started (undone when it failed).  0, or the driver's
 * error. */
int32_t startLibrary(App* app, u32 mode, u32 second)
{
    if (kInited(app) != 0)
        return 0;
    if (kVoicesUsed(app) == 0)
        kVoicesUsed.set(app, 0x10);
    if (kSoundTick(app) == 0)
        kSoundTick.set(app, 1);
    const u32 lock = ea::newLock(app);
    kLock.set(app, lock);
    kTicks.set(app, 0);
    kTicksHigh.set(app, 0);
    kMasterVolume.set(app, 0x7f);
    const int32_t verified = verifyMode(app, mode, second);
    const int32_t started = startSoundDriver(app, u32(verified));
    if (started < 0)
    {
        stopSoundDriver(app);
        return started;
    }
    kInited.set(app, 1);
    return 0;
}

}  // namespace

/* 0x4e26b4 (SNDrestore): the library ended: what registered a restore
 * restored (the game's, Pathfinder, the streamers, the effects), every sound
 * stopped, the effects' end told, the driver ended, the lock gone.  The
 * driver ended before SNDinit. */
void endLibrary(App* app)
{
    if (kInited(app) == 0)
        return;
    // What registers a restore: Pathfinder's start (0xa09b2c, SNDpathrestore) and the streamer's and the movies'
    // streams' (0xa09b30, SNDstreamrestore or SNDSTRM_restore, whichever started last); nothing puts one in the
    // other three.  Each as C++.
    for (const int32_t i : kRestoreOrder)
        if (const u32 restore = kRestores(app, i); restore != 0)
        {
            switch (Restore(restore))
            {
            case Restore::Path:
                stream::pathRestore(app);
                break;
            case Restore::Streamer:
                stream::restoreStreamer(app);
                break;
            case Restore::Streams:
                stream::streamsRestored(app);
                break;
            case Restore::None:
                break;
            }
        }
    stopAllSounds(app);
    // The banks' hook, set by SNDbankadd: removeAllBanks (0x4e8c1c) for every bank (-1), as C++ -- stray
    // buffer 0 and the held leftover, as a call by address handed them.
    if (kBankHook(app) != 0)
        removeEveryBank(app, -1);
    stopSoundDriver(app);
    kInited.set(app, 0);
    ea::lockFreed(app, kLock(app));
}

/* 0x4e2228's core: the priority offset set from `rate`'s low word; 0. */
u32 priorityOffsetSet(App* app, u32 rate)
{
    setPriorityOffset(app, uint16_t(rate));
    return 0;
}

/* 0x4e2630's core: startLibrary for `mode` and `second`. */
int32_t libraryStarted(App* app, u32 mode, u32 second)
{
    return startLibrary(app, mode, second);
}

/* The sound thread's function (0x48ec40). */
void soundThread(App* app)
{
    nfs::drawthreads::raise();
    serveSounds(app);
}

}  // namespace port
}  // namespace nfs3hp
