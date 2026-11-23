#include "port_snd_stream.h"
#include "port_snd_stream_calls.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_connect.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_appwindow.h"
#include "native_graphics.h"
#include "crt.h"

#include <SDL3/SDL.h>

#include <cstdint>

/* EA's streaming, rewritten (port_snd_stream.h says how): the system tasks
 * the game's loop and the streams run on, and the SND streamer that plays a CD
 * stream (music, a movie's sound) through a voice.  The game's coordination of
 * the stream with its file loads (iocoord.c: the stream topped up before each
 * load, so one CD drive would not seek under the music) is gone: the stream
 * reads on between a load's blocks.
 *
 * The system tasks: 16 of 0x10 bytes at 0x9ef7e8 -- the function, its period
 * in ticks, the tick it runs next, whether it runs now.
 *
 * The streamer's state (sstream.c) at 0x564670..0x56480c: the CD stream it
 * plays, the queue of chunks to play and the one playing, the voice's handle,
 * the stream's patch, its state (0 off, 1 filling, 2 playing, 3 ending, 4
 * interrupted), the voice's chunk count, the playing chunk's state, the
 * loops' ring and the file's name.
 *
 * Each function is C++ with arguments and a result, its locals C++ ones.  The
 * system tasks, which the tasks' table holds by address, are called as C++ by
 * the address there (runDueTasks). */
namespace nfs3hp
{
namespace port
{
namespace stream
{

void safepoint(App* app)
{
    app->safepoint();
}

void giveWay(App* app)
{
    app->unlockContext();
    SDL_Delay(0);
    app->lockContext();
}

// What comes further on in this file.
int32_t purgeStreamer(App* app);
void dropQueued(App* app);
int32_t startStreamVoice(App* app, u32 sampleIfUnset);

namespace
{

#pragma pack(push, 1)
// A system task: the function, its period and next tick, whether it runs.
struct Task
{
    SystemTask id;
    int32_t period;
    int32_t next;
    uint32_t running;
};

// A chunk the streamer has queued: the id of the chunk it was, now the next
// one queued; its length, and its data (the frames first).
struct Queued
{
    u32 next;
    uint32_t size;
    uint32_t frames;
    uint8_t data[1];
};
#pragma pack(pop)

// The system tasks.
constexpr Records<Task> kTasks{0x9ef7e8};
constexpr int32_t kTaskCount = 0x10;
constexpr Var<u32> kTaskDepth{0x564670};  // the tasks' nesting
constexpr Var<u32> kTaskTick{0x564674};   // the tick the tasks last ran at
constexpr Var<u32> kTaskTiming{0x56466c}, kTaskTime{0x564668};
constexpr Var<int32_t> kClock{0x79c1a0};    // the tasks' clock

// The streamer's.
constexpr Var<u32> kCdStreamOf{0x56467c};  // the CD stream it plays
constexpr Var<u32> kQueueHead{0x564680}, kQueueTail{0x564684}, kPlaying{0x564688};
constexpr Var<int32_t> kStreamHandle{0x564690};
constexpr Var<u32> kChunksPlayed{0x564694};
constexpr Var<int32_t> kChunksQueued{0x564698};
constexpr Var<u32> kBytesQueued{0x56469c};
constexpr u32 kStreamPatch = 0x5646a0;  // the stream's patch, up to 0x5c bytes
constexpr Var<uint8_t> kPatchSet{0x5646fc}, kStreamState{0x5646fd}, kNoEnd{0x5646fe}, kVoiceChunks{0x5646ff};
constexpr Var<uint8_t> kFirstHeader{0x564700};
constexpr Var<int8_t> kStreamVoice{0x564701};
constexpr Var<uint8_t> kStreamVolume{0x564702}, kStreamPan{0x564703}, kStreamBend{0x564704}, kStreamEffect{0x564705};
constexpr Var<uint16_t> kStartTries{0x564706};
constexpr Var<uint8_t> kServiceAdded{0x564708};
constexpr Var<int8_t> kFilesQueued{0x564709}, kFilesStarted{0x56470a}, kSkipHeaders{0x56470b};
constexpr Var<uint8_t> kFormatKnown{0x56470c}, kChunkState{0x56470d};
constexpr Var<int8_t> kLoopNow{0x56470e}, kLoopLast{0x56470f};
constexpr Var<int32_t> kHeadersSeen{0x564710}, kHeadersWanted{0x564714}, kBytesWanted{0x564718};
constexpr Table<int32_t> kLoops{0x56471c};
constexpr Table<uint8_t> kOldFormat{0x564774}, kNewFormat{0x564780};
constexpr u32 kStreamName = 0x56478c;        // the file's name, up to 0x80 bytes
constexpr Var<uint8_t> kStreamNameEnd{0x56480b};
constexpr Var<u32> kEndsSeen{0x564678};
constexpr Var<u32> kStreamerRestore{0xa09b30};

// The sources of the errors, and their functions.
constexpr u32 kStreamFile = 0x54ac34, kTaskFile = 0x54abf8;
constexpr Table<u32> kWhere{0x552190};

/* Integer division as the code has it: a quotient towards 0 (and, as on the
 * phone's arm64, 0 for a divisor of 0). */
int32_t quotientOf(int32_t a, int32_t b) { return b == 0 ? 0 : idiv(a, b); }

/* The time the tasks' timing goes by: what the game's code has on a machine with
 * no timestamp counter, the fallback it is handed. */
u32 timestamp(u32 fallback) { return fallback; }

}  // namespace

/* 0x4e7520 (addsystemtask): `which` run every `period` ticks, the first
 * `delay` ticks from now; in the first free slot past as many as the tasks
 * are nested.  The tick it runs first. */
int32_t scheduleTask(App* app, SystemTask which, int32_t period, u32 delay)
{
    u32 skip = kTaskDepth(app);
    kTaskDepth.set(app, skip + 1);
    int32_t slot = -1;
    for (int32_t i = 0; i < kTaskCount; ++i)
    {
        const SystemTask f = kTasks(app, i).id;
        if (f == which)
            slot = i;
        else if (f == SystemTask::None && slot == -1)
        {
            if (skip == 0)
                slot = i;
            else
                --skip;
        }
    }
    if (slot == -1)
    {
        const int32_t r = fail(app, Where{kTaskFile, 0x54ac08}, 0x60, {0x54ac18}, u32(which));
        kTaskDepth.set(app, kTaskDepth(app) - 1);
        return r;
    }
    Task& task = kTasks(app, slot);
    task.id = which;
    task.period = period;
    const u32 first = u32(kClock(app)) + delay;
    task.running = 0;
    task.next = int32_t(first);
    kTaskDepth.set(app, kTaskDepth(app) - 1);
    return int32_t(first);
}

/* 0x4e75e0: `which` no longer a task.  Its slot's offset, 0x100 for none. */
u32 unscheduleTask(App* app, SystemTask which)
{
    u32 offset = 0;
    int32_t index = 0;
    while (which != kTasks(app, index).id)
    {
        offset += 0x10;
        ++index;
        if (offset >= 0x100)
            break;
    }
    if (index < kTaskCount && kTasks(app, index).id == which)
        kTasks(app, index).id = SystemTask::None;
    return offset;
}

namespace
{

/* System task `which` run (SystemTask says whose each is).  None reads the
 * argument, the ticks it is late or where it is in the table, which the code
 * hands it.  What it gives back. */
int32_t runTask(App* app, SystemTask which)
{
    switch (which)
    {
    case SystemTask::StreamService: return serviceStreamer(app);
    case SystemTask::Pathfinder: return pathfinderTask(app);
    case SystemTask::Streams: return streamsTask(app);
    case SystemTask::ListingRedraw: return int32_t(frontend::connect::listingRedraw(app));
    case SystemTask::AsyncFiles: return int32_t(frontend::appfiles::asyncRunCallbacks(app));
    case SystemTask::NoWindow: return int32_t(frontend::appwindow::noWindowTask(app));
    case SystemTask::DriverIdle:
        graphics::driverIdled(app);
        return 0;
    case SystemTask::None:
        break;
    }
    return 0;
}

}  // namespace

/* 0x4e7630: the tasks due by the clock run, once a tick, not while one runs
 * already (runTask).  What they gave back, or-ed. */
int32_t runDueTasks(App* app, u32 argument)
{
    u32 result = 0;
    const bool timing = kTaskTiming(app) != 0;
    const u32 started = timing ? timestamp(argument) : 0;
    // The code's safepoint before the tick's test (0x4e7648), on every call.
    safepoint(app);
    // What the loop leaves: the clock, 0 after a task ran.
    u32 left = u32(kClock(app));
    if (kTaskTick(app) != u32(kClock(app)))
    {
        kTaskTick.set(app, u32(kClock(app)));
        for (int32_t i = 0; i < kTaskCount; ++i)
        {
            // The loop's safepoint, as the code's: the frame wait polls the
            // clock through here, and the timer's thread advances it only
            // with the arena's context handed over.
            safepoint(app);
            Task& task = kTasks(app, i);
            const SystemTask which = task.id;
            if (which == SystemTask::None)
                continue;
            left = u32(kClock(app));
            if (kClock(app) < task.next || task.running != 0)
                continue;
            left = 0;
            task.running = 1;
            const int32_t gave = runTask(app, which);
            result |= u32(gave);
            kTasks(app, i).next = int32_t(u32(kClock(app)) + u32(kTasks(app, i).period));
            kTasks(app, i).running = 0;
        }
    }
    if (timing)
        kTaskTime.set(app, kTaskTime(app) + (timestamp(left) - started));
    return int32_t(result);
}

/* 0x4e7720: the tasks run until `ticks` of the timer have passed or one gave
 * something back -- what it gave.  A busy wait the timer's thread ends. */
int32_t runTasksFor(App* app, u32 ticks)
{
    const int32_t until = int32_t(ticks + u32(kTimer(app)));
    u32 result = 0;
    while (kTimer(app) < until && result == 0)
    {
        safepoint(app);
        giveWay(app);
        const int32_t r = runDueTasks(app, 0);
        result = u32(r);
    }
    return int32_t(result);
}

/* 0x5017b4: the chunks the platform holds of a stream's: none here. */
int32_t platformHolds(int32_t) { return 0; }

/* 0x5016c0 (iSNDclearchunk): `frames` frames of silence at `buffer` in voice
 * `voice`'s format: XA's 8-byte header and 15 bytes a 28 frames, or PCM's
 * zeros. */
void clearChunk(App* app, u32 buffer, int32_t frames, int32_t voice)
{
    const PlatformVoice& p = kPlatform(app, voice);
    const u32 compression = p.compression;
    if (compression == 7)
    {
        const int32_t blocks = quotientOf(int32_t(u32(frames) + 0x1b), 0x1c);
        for (u32 i = 0; i < 8; i += 2)
            store<uint16_t>(app, buffer + i, 0);
        int32_t bytes = imul(blocks, 15);
        if (p.channels == 2)
            bytes = int32_t(u32(bytes) + u32(bytes));
        for (int32_t i = 0; i < bytes; ++i)
            app->getMemory<uint8_t>(buffer + 8 + u32(i)) = 0;
        return;
    }
    if (compression == 9)
        return;
    if (compression == 0)
    {
        if (p.channels == 2)
            frames = int32_t(u32(frames) + u32(frames));
        const u32 bits = p.bits;
        if (bits == 0x10)
        {
            for (int32_t i = 0; i < frames; ++i)
                store<uint16_t>(app, buffer + 2 * u32(i), 0);
        }
        else if (bits == 8 && frames > 0)
        {
            for (int32_t i = 0; i < frames; ++i)
                app->getMemory<uint8_t>(buffer + u32(i)) = 0;
        }
        return;
    }
    fail(app, Where{0x54e5e8, 0x54e5f8}, 0x4a, {0x54e608}, 0);
}

namespace
{

// The streamer's errors as the game's code returns them.
constexpr int32_t kNotStarted = -14;  // before SNDinit
constexpr int32_t kNoRoom = -13, kNotPlaying = -16, kInterrupted = -18, kBadChunk = -15;

Queued& queued(App* app, u32 chunk) { return record<Queued>(app, chunk); }

u32 cdStreamAt(App* app) { return kCdStreamOf(app); }

}  // namespace

/* 0x4e7470 (SNDstreamautovol): the stream's voice to volume `volume` over
 * `ticks`. */
int32_t fadeStream(App* app, int32_t ticks, int32_t volume)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (volume > 0x7f || volume < 0)
    {
        fail(app, Where{0x54ab74, 0x54ab84}, 0x7c, {0x54ab98, u32(volume)}, u32(ticks));
        return -8;
    }
    kStreamVolume.set(app, uint8_t(volume));
    fadeSound(app, u32(kStreamHandle(app)), ticks, volume);
    return 0;
}

/* 0x4e74f0: the stream's volume: its voice's, or what it was set to. */
int32_t streamVolume(App* app)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const int32_t volume = playingLevel(app, u32(kStreamHandle(app)));
    return volume < 0 ? int32_t(int8_t(kStreamVolume(app))) : volume;
}

/* 0x4e8944: the streamer reset: nothing queued, no voice, and its service among the tasks. */
int32_t resetStreamerState(App* app)
{
    kStreamerRestore.set(app, u32(Restore::Streamer));
    kHeadersSeen.set(app, 0);
    kChunksPlayed.set(app, 0);
    kChunksQueued.set(app, 0);
    kBytesQueued.set(app, 0);
    kQueueHead.set(app, 0);
    kQueueTail.set(app, 0);
    kStreamHandle.set(app, -1);
    kStreamState.set(app, 0);
    kLoopNow.set(app, 0);
    kLoopLast.set(app, 0);
    kLoops.set(app, kLoopLast(app), -1);
    kNoEnd.set(app, 1);
    kChunkState.set(app, 0);
    if (kServiceAdded(app) == 0)
    {
        scheduleTask(app, SystemTask::StreamService, 0, 1);
        kServiceAdded.set(app, 1);
    }
    return 0;
}

/* 0x4e7750 (SNDstreamsetup): the streamer set up on CD stream `stream`, the
 * play's options `options` (its volume, pan, bend and effect level). */
int32_t setUpStreamerWith(App* app, u32 stream, const PlayOptions& options)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (kStreamerRestore(app) != 0)
    {
        fail(app, Where{kStreamFile, 0x54ac44}, 0xb1, {0x54ac54}, stream);
        return kNotPlaying;
    }
    enterAudio(app);
    const int32_t result = platformHolds(0);
    if (result < 0)
    {
        leaveAudio(app);
        return result;
    }
    app->getMemory<uint8_t>(kStreamName) = 0;
    kFirstHeader.set(app, 1);
    Var<u32>{0x56468c}.set(app, 0);
    kStreamVolume.set(app, uint8_t(options.volume));
    kStreamPan.set(app, uint8_t(options.pan));
    kStreamBend.set(app, uint8_t(options.bend));
    kStreamEffect.set(app, uint8_t(options.effectLevel));
    kCdStreamOf.set(app, stream);
    kPatchSet.set(app, 0);
    kFilesQueued.set(app, 0);
    kFilesStarted.set(app, 0);
    kHeadersWanted.set(app, 0xf);
    kSkipHeaders.set(app, -1);
    kFormatKnown.set(app, 0);
    resetStreamerState(app);
    leaveAudio(app);
    return result;
}

/* 0x4e784c (SNDstreamrestore): the streamer done with: its stream purged,
 * its service gone. */
int32_t restoreStreamer(App* app)
{
    if (kInited(app) == 0 || kStreamerRestore(app) == 0)
        return kNotStarted;
    purgeStreamer(app);
    if (kServiceAdded(app) != 0)
    {
        unscheduleTask(app, SystemTask::StreamService);
        kServiceAdded.set(app, 0);
    }
    kStreamerRestore.set(app, 0);
    return 0;
}

/* 0x4e78a0 (SNDstreamqueue): file `name` queued to play, from `offset`: the
 * first starts the stream; another is read on as the stream needs it, but for
 * at most 19 files at once.  0, -13 for no room, -14 before the setup. */
int32_t queueStreamFile(App* app, u32 name, u32 offset)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (kStreamerRestore(app) == 0)
    {
        fail(app, Where{kStreamFile, 0x54aca4}, 0x1c5, {0x54acb4}, name);
        return kNotStarted;
    }
    if (kStreamState(app) == 0)
    {
        if (offset != 0)
        {
            purgeNamed(app, cdStreamAt(app), name, Command::Restart, true);
            queueArgument(app, cdStreamAt(app), offset, Command::ReadOn, false, true);
        }
        else
            purgeNamed(app, cdStreamAt(app), name, Command::Continue, true);
        enterAudio(app);
        resetStreamerState(app);
        kStreamState.set(app, 1);
        leaveAudio(app);
    }
    else
    {
        enterAudio(app);
        const bool full = int32_t(kFilesQueued(app)) + int32_t(kFilesStarted(app)) >= 0x13;
        leaveAudio(app);
        if (full)
            return kNoRoom;
        const int32_t available = commandBlocksAvailable(app, offset == 0 ? 1 : 2);
        if (available == 0)
            return kNoRoom;
        if (offset == 0)
        {
            queueNamed(app, cdStreamAt(app), name, Command::OpenNext, false, true);
        }
        else
        {
            const u32 differs = crt::strncmp(app, kStreamName, name, 0x80u);
            if (differs != 0)
                queueNamed(app, cdStreamAt(app), name, Command::QueueFile, false, true);
            queueArgument(app, cdStreamAt(app), offset, Command::ReadOn, false, true);
        }
    }
    kFilesQueued.set(app, int8_t(kFilesQueued(app) + 1));
    crt::strncpy(app, kStreamName, name, 0x80u);
    kStreamNameEnd.set(app, 0);
    return 0;
}

/* 0x4e7a14 (SNDstreaminterrupt): the stream cut to file `name` at `offset`:
 * what the reader holds past the voice's chunks dropped.  0; -18 while
 * already interrupted, -16 when not playing. */
int32_t interruptStream(App* app, u32 name, u32 offset)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (kStreamerRestore(app) == 0)
    {
        fail(app, Where{kStreamFile, 0x54ace0}, 0x21b, {0x54acf4}, name);
        return kNotStarted;
    }
    if (kStreamState(app) == 4)
        return kInterrupted;
    if (kStreamState(app) != 2)
        return kNotPlaying;
    purgeNamed(app, cdStreamAt(app), name, Command::Switch, true);
    queueArgument(app, cdStreamAt(app), offset, Command::ReadOn, false, true);
    enterAudio(app);
    u32 c = kQueueHead(app);
    for (u32 i = 0; int32_t(i) < int32_t(u32(kVoiceChunks(app)) * 3) && c != kQueueTail(app); ++i)
        c = queued(app, c).next;
    kQueueTail.set(app, c);
    c = queued(app, c).next;
    while (c != 0)
    {
        const u32 chunk = c;
        c = queued(app, c).next;
        giveBackChunk(app, cdStreamAt(app), chunk);
        kChunksQueued.set(app, kChunksQueued(app) - 1);
    }
    leaveAudio(app);
    kStreamState.set(app, 4);
    crt::strncpy(app, kStreamName, name, 0x80u);
    kStreamNameEnd.set(app, 0);
    return 0;
}

/* 0x4e7b28 (SNDstreampurge): the stream stopped -- its voice, waited for --
 * and everything it held dropped. */
int32_t purgeStreamer(App* app)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (kStreamerRestore(app) == 0)
    {
        fail(app, Where{kStreamFile, 0x54ad24}, 0x2b3, {0x54ad34}, 0);
        return kNotStarted;
    }
    stopSound(app, u32(kStreamHandle(app)));
    const u32 deadline = kTicks(app) + 0xc8;
    for (;;)
    {
        const int32_t stopped = soundStatus(app, u32(kStreamHandle(app)));
        if (stopped != 0)
            break;
        safepoint(app);
        if (deadline < kTicks(app))
            fail(app, Where{kStreamFile, 0x54ad24}, 0x2c6, {0x54ad60}, u32(stopped));
        runDueTasks(app, 0);
    }
    enterAudio(app);
    dropQueued(app);
    kSkipHeaders.set(app, -1);
    kFormatKnown.set(app, 0);
    kFilesQueued.set(app, 0);
    kFilesStarted.set(app, 0);
    kStreamState.set(app, 0);
    app->getMemory<uint8_t>(kStreamName) = 0;
    kPatchSet.set(app, 0);
    if (kServiceAdded(app) != 0)
    {
        unscheduleTask(app, SystemTask::StreamService);
        kServiceAdded.set(app, 0);
    }
    leaveAudio(app);
    return 0;
}

/* 0x4e7c58 (SNDstreamchunksleft): the chunks queued to play. */
int32_t chunksLeft(App* app)
{
    int32_t result = kNotStarted;
    if (kInited(app) == 0)
        return result;
    if (kStreamerRestore(app) == 0)
    {
        fail(app, Where{kStreamFile, 0x54ada4}, 0x34b, {0x54adb8}, 0);
        return result;
    }
    enterAudio(app);
    if (kStreamState(app) != 0)
    {
        result = kChunksQueued(app) + platformHolds(kVoiceChunks(app));
        if (kChunkState(app) == 2)
            --result;
    }
    leaveAudio(app);
    return result;
}

/* 0x4e7ce0 (SNDstreambuftime): the stream's buffered time in ms: its chunks
 * left times 1000 over the voice's chunks a second. */
int32_t bufferedTime(App* app)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (kStreamerRestore(app) == 0)
    {
        fail(app, Where{kStreamFile, 0x54adec}, 0x3c2, {0x54ae00}, 0);
        return kNotStarted;
    }
    enterAudio(app);
    int32_t result = kNotStarted;
    if (kStreamState(app) != 0 && kStreamState(app) != 1)
    {
        if (kVoiceChunks(app) == 0)
            fail(app, Where{kStreamFile, 0x54adec}, 0x3d3, {0x54ae30}, 0);
        const int32_t left = chunksLeft(app);
        result = quotientOf(imul(left, 1000), int32_t(kVoiceChunks(app)));
    }
    leaveAudio(app);
    return result;
}

/* 0x4e7ff8: the chunks queued and playing given back to the reader. */
void dropQueued(App* app)
{
    enterAudio(app);
    if (kQueueHead(app) != 0)
    {
        while (kQueueHead(app) != kQueueTail(app))
        {
            const u32 chunk = kQueueHead(app);
            kQueueHead.set(app, queued(app, chunk).next);
            giveBackChunk(app, cdStreamAt(app), chunk);
        }
        giveBackChunk(app, cdStreamAt(app), kQueueHead(app));
        if (kPlaying(app) != 0)
            giveBackChunk(app, cdStreamAt(app), kPlaying(app));
    }
    kQueueHead.set(app, 0);
    kQueueTail.set(app, 0);
    kPlaying.set(app, 0);
    leaveAudio(app);
}

/* 0x4e8078: a data chunk ('SCDl') queued to play.  3. */
int32_t queueData(App* app, u32 chunk)
{
    Queued& c = queued(app, chunk);
    kChunksQueued.set(app, kChunksQueued(app) + 1);
    kBytesQueued.set(app, kBytesQueued(app) + c.size);
    if (c.next != 0xffffffff)
        c.next = 0;
    if (kQueueHead(app) == 0)
    {
        kQueueHead.set(app, chunk);
        kQueueTail.set(app, chunk);
    }
    else
    {
        queued(app, kQueueTail(app)).next = chunk;
        kQueueTail.set(app, chunk);
    }
    return 3;
}

/* 0x4e80cc (iSNDparseheader): a header chunk ('SCHl'): its patch copied to
 * the stream's and resolved -- a later file's started again when its format
 * differs.  1. */
int32_t takeHeader(App* app, u32 chunk)
{
    if (kSkipHeaders(app) > 0)
        kSkipHeaders.set(app, int8_t(kSkipHeaders(app) - 1));
    const u32 size = queued(app, chunk).size - 8;
    const u32 header = chunk + 8;
    if ((int32_t(size) <= 0 || int32_t(size) > 0x5c))
        fail(app, Where{kStreamFile, 0x54af34}, 0x4aa, {0x54af44, 0x5c, size}, chunk);
    if (kFirstHeader(app) != 0)
    {
        kFilesStarted.set(app, int8_t(kFilesStarted(app) + 1));
        kFilesQueued.set(app, int8_t(kFilesQueued(app) - 1));
        for (int32_t i = 0; i < 12; ++i)
            kOldFormat.set(app, i, kNewFormat(app, i));
        sampleInfo(app, header, 0x564780);
        if (kFormatKnown(app) != 0)
        {
            bool differs = false;
            for (int32_t i = 0; i < 8 && !differs; ++i)
                differs = kNewFormat(app, i) != kOldFormat(app, i);
            if (differs)
            {
                if (kStreamState(app) != 2 && kStreamState(app) != 3)
                {
                    // The sample the play reads unset: the chunk, where the code keeps it.
                    const int32_t started = startStreamVoice(app, chunk);
                    if (started < 0)
                        fail(app, Where{kStreamFile, 0x54af34}, 0x4c7, {0x54afbc}, u32(started));
                }
                kStreamState.set(app, 3);
            }
        }
        kFormatKnown.set(app, 1);
    }
    for (u32 i = 0; i < size; ++i)
        app->getMemory<uint8_t>(kStreamPatch + i) = app->getMemory<uint8_t>(header + i);
    resolvePatch(app, kStreamPatch, 0);
    kPatchSet.set(app, 1);
    giveBackChunk(app, cdStreamAt(app), chunk);
    return 1;
}

/* 0x4e8258: a loop chunk ('SCCl'): its count into the loops' ring.  2. */
int32_t queueLoop(App* app, u32 chunk)
{
    if (kLoopNow(app) != kLoopLast(app) || kLoops(app, kLoopNow(app)) > 0)
        kLoopLast.set(app, int8_t(kLoopLast(app) + 1));
    if (kLoopLast(app) >= 0x14)
        kLoopLast.set(app, 0);
    kLoops.set(app, kLoopLast(app), int32_t(queued(app, chunk).frames));
    giveBackChunk(app, cdStreamAt(app), chunk);
    return 2;
}

/* 0x4e82c4: a seek chunk ('SCLl'): the reader sent back to its offset.  4. */
int32_t takeSeek(App* app, u32 chunk)
{
    queueArgument(app, cdStreamAt(app), queued(app, chunk).frames, Command::Seek, true, true);
    giveBackChunk(app, cdStreamAt(app), chunk);
    return 4;
}

/* 0x4e82ec: an end chunk ('SCEl'): counted, the queue's last marked the end
 * unless the stream goes on.  5. */
int32_t takeEnd(App* app, u32 chunk)
{
    kEndsSeen.set(app, kEndsSeen(app) + 1);
    if (kNoEnd(app) == 0)
        queued(app, kQueueTail(app)).next = 0xffffffff;
    giveBackChunk(app, cdStreamAt(app), chunk);
    return 5;
}

/* 0x4e7f30: a chunk the reader read handed on by its id: data, a header, a
 * loop, a seek, an end; another given back.  -15 for it, -14 before SNDinit. */
int32_t handOnChunk(App* app, u32 chunk)
{
    if (kInited(app) == 0)
        return kNotStarted;
    enterAudio(app);
    int32_t result = kBadChunk;
    const u32 id = record<ChunkHeader>(app, chunk).id;
    if (id == 0x6c444353)
    {
        result = queueData(app, chunk);
    }
    else if (id == 0x6c484353 || id == 0x6c434353 || id == 0x6c4c4353 || id == 0x6c454353)
    {
        result = id == 0x6c484353   ? takeHeader(app, chunk)
                 : id == 0x6c434353 ? queueLoop(app, chunk)
                 : id == 0x6c4c4353 ? takeSeek(app, chunk)
                                    : takeEnd(app, chunk);
    }
    else
    {
        giveBackChunk(app, cdStreamAt(app), chunk);
    }
    leaveAudio(app);
    return result;
}

/* 0x4e8320: the end chunks the streamer has seen. */
u32 endsSeen(App* app) { return kEndsSeen(app); }

/* 0x4e8328: the mixer's refill: the next chunk to play into [data] and its
 * frames into [frames] -- the one playing given back first, the loops counted
 * down; a chunk's first pass silenced.  1 once the chunk plays, 0 before; at
 * the stream's end none. */
int32_t refillChunk(App* app, u32 data, u32 frames)
{
    int32_t result = 0;
    // The chunk taken off the queue: the one playing given back, the counts
    // moved on, the loops' ring stepped when this loop ran out.
    const auto take = [&](u32 chunk) {
        kQueueHead.set(app, queued(app, chunk).next);
        const u32 bytes = queued(app, chunk).size;
        if (kPlaying(app) != 0)
            giveBackChunk(app, cdStreamAt(app), kPlaying(app));
        kPlaying.set(app, chunk);
        kChunksQueued.set(app, kChunksQueued(app) - 1);
        kBytesQueued.set(app, kBytesQueued(app) - bytes);
        kChunksPlayed.set(app, kChunksPlayed(app) + 1);
        kLoops.set(app, kLoopNow(app), int32_t(u32(kLoops(app, kLoopNow(app))) - 1));
        if (kLoops(app, kLoopNow(app)) <= 0)
        {
            kFilesStarted.set(app, int8_t(kFilesStarted(app) - 1));
            if (kLoopNow(app) != kLoopLast(app))
            {
                kLoopNow.set(app, int8_t(kLoopNow(app) + 1));
                if (kLoopNow(app) >= 0x14)
                    kLoopNow.set(app, 0);
            }
        }
    };
    const uint8_t state = kChunkState(app);
    if ((state == 2 || state == 1) && kQueueHead(app) != kQueueTail(app))
    {
        take(kQueueHead(app));
        kChunkState.set(app, 0);
    }
    if (kQueueHead(app) != kQueueTail(app))
    {
        const u32 chunk = kQueueHead(app);
        store<u32>(app, data, chunk + 0xc);
        store<u32>(app, frames, queued(app, chunk).frames);
        take(chunk);
        return result;
    }
    if (queued(app, kQueueHead(app)).next == 0xffffffff)
    {
        giveBackChunk(app, cdStreamAt(app), kQueueHead(app));
        store<u32>(app, data, 0);
        store<u32>(app, frames, 0);
        return result;
    }
    store<u32>(app, data, kQueueHead(app) + 0xc);
    store<u32>(app, frames, queued(app, kQueueHead(app)).frames);
    if (kChunkState(app) == 1)
    {
        clearChunk(app, load<u32>(app, data), int32_t(load<u32>(app, frames)), kStreamVoice(app));
        kChunkState.set(app, 2);
    }
    if (kChunkState(app) == 0)
        kChunkState.set(app, 1);
    if (kChunkState(app) == 2)
        result = 1;
    return result;
}

/* 0x4e89f8 (iSNDstreamstart): the stream's voice started on its patch, with
 * the stream's volume, pan, bend and effect level: its handle, its voice, its
 * chunks.  The handle; -1 while the last
 * still plays.  The patch's play reads a sample the code never set:
 * `sampleIfUnset` (playPatchFrom). */
int32_t startStreamVoice(App* app, u32 sampleIfUnset)
{
    const int32_t stopped = soundStatus(app, u32(kStreamHandle(app)));
    if (stopped == 0)
        return -1;
    if (kPatchSet(app) == 0)
        fail(app, Where{kStreamFile, 0x54b040}, 0x714, {0x54b050}, u32(stopped));
    // The play's options, every field set by default first.
    PlayOptions options;
    playDefaults(options);
    options.volume = int8_t(kStreamVolume(app));
    options.pan = int8_t(kStreamPan(app));
    options.bend = int8_t(kStreamBend(app));
    options.effectLevel = int8_t(kStreamEffect(app));
    const int32_t handle = playPatchFrom(app, kStreamPatch, options, sampleIfUnset);
    kStreamHandle.set(app, handle);
    if (kStreamHandle(app) < 0)
    {
        kStartTries.set(app, uint16_t(kStartTries(app) + 1));
        if (kStartTries(app) > 0x2710)
            fail(app, Where{kStreamFile, 0x54b040}, 0x737, {0x54b074}, u32(handle));
        return kStreamHandle(app);
    }
    kStreamVoice.set(app, int8_t(voiceOfHandle(app, u32(kStreamHandle(app)))));
    kVoiceChunks.set(app, kVoices(app, kStreamVoice(app)).timbre6c);
    kStreamState.set(app, 2);
    kPatchSet.set(app, 0);
    kStartTries.set(app, 0);
    return kStreamHandle(app);
}

/* 0x4e8b60 (SNDstreamvol): the stream's volume to `volume`. */
int32_t setStreamVolume(App* app, int32_t volume)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (volume > 0x7f || volume < 0)
    {
        fail(app, Where{0x54b0c0, 0x54b0cc}, 0x74, {0x54b0dc, u32(volume)}, u32(volume));
        return -8;
    }
    kStreamVolume.set(app, uint8_t(volume));
    setVolume(app, u32(kStreamHandle(app)), volume);
    return 0;
}

namespace
{

/* What serviceStreamer does with each chunk the reader has: the next chunk
 * taken and handed on (parsed, -1 for none to parse; an error when it is
 * negative). */
struct Chunk
{
    u32 chunk;
    int32_t parsed;
    bool error;
};

void readChunk(App* app, Chunk& c)
{
    const int32_t r = nextChunkToPlay(app, cdStreamAt(app));
    c.chunk = u32(r);
    c.parsed = -1;
    c.error = false;
    if (int32_t(c.chunk) > 0 || int32_t(c.chunk) <= -10)
    {
        const int32_t p = handOnChunk(app, c.chunk);
        c.parsed = p;
        c.error = c.parsed < 0;
    }
}

/* Whether the reader has enough of the headers to skip: false when the
 * service waits for it. */
bool readerReady(App* app)
{
    if (kSkipHeaders(app) != 0)
        return true;
    if (kBytesWanted(app) == -1)
        return false;
    if (int32_t(bytesBuffered(app, cdStreamAt(app))) < kBytesWanted(app) && readerIsWaiting(app, cdStreamAt(app)) == 0)
        return false;
    kSkipHeaders.set(app, -1);
    return true;
}

}  // namespace

/* 0x4e85a8 (iSNDstreamservice): the streamer's system task, by its state:
 * filling (the chunks parsed until the headers wanted are in, then the voice
 * started), playing (chunks parsed), ending (the voice
 * stopped when the chunks run out), interrupted (the queue dropped and the
 * new file's chunks parsed). */
int32_t serviceStreamer(App* app)
{
    const u32 locked = ea::surfaceIsLocked(app) ? 1u : 0u;
    if (locked != 0)
        return 0;
    enterAudio(app);
    // Done: the lock left.
    const auto done = [&]() -> int32_t {
        leaveAudio(app);
        return 0;
    };
    const uint8_t state = kStreamState(app);
    if (state == 1)
    {
        for (;;)
        {
            safepoint(app);
            if (kFirstHeader(app) == 0 && kHeadersSeen(app) >= kHeadersWanted(app))
                return done();
            if (!readerReady(app))
                return done();
            Chunk c;
            readChunk(app, c);
            if (int32_t(c.chunk) <= 0 && int32_t(c.chunk) > -10 && c.chunk != 0)
            {
                if (kHeadersSeen(app) == 0 || kFirstHeader(app) == 0)
                    return done();
                startStreamVoice(app, 0);
                return done();
            }
            if (c.chunk != 0)
            {
                if (c.error)
                {
                    fail(app, Where{kStreamFile, 0x54b000}, 0x61c, {0x54b014}, u32(c.parsed));
                }
                else if (c.parsed == 3)
                    kHeadersSeen.set(app, kHeadersSeen(app) + 1);
                else if (c.parsed == 1 && kStreamState(app) != 1)
                    return done();
            }
            if (int32_t(c.chunk) > 0 || int32_t(c.chunk) <= -10)
                continue;
            if (kFirstHeader(app) == 0)
                return done();
            bool start = kHeadersSeen(app) >= kHeadersWanted(app);
            if (!start && kHeadersSeen(app) != 0)
                start = readerIsWaiting(app, cdStreamAt(app)) != 0;
            if (!start)
            {
                if (kHeadersSeen(app) == 0)
                    return done();
                if (!readerIsIdle(app))
                    return done();
            }
            startStreamVoice(app, 0);
            return done();
        }
    }
    if (state == 2)
    {
        for (;;)
        {
            safepoint(app);
            if (!readerReady(app))
                return done();
            Chunk c;
            readChunk(app, c);
            if (c.parsed == 1 || !(int32_t(c.chunk) > 0 || int32_t(c.chunk) <= -10))
                break;
        }
        return done();
    }
    if (state == 3)
    {
        const int32_t left = chunksLeft(app);
        if (left > 0)
            return done();
        stopSound(app, u32(kStreamHandle(app)));
        const int32_t stopped = soundStatus(app, u32(kStreamHandle(app)));
        if (stopped == 0)
            return done();
        kFilesStarted.set(app, int8_t(kFilesStarted(app) - 1));
        dropQueued(app);
        resetStreamerState(app);
        kStreamState.set(app, 1);
        return done();
    }
    if (state == 4)
    {
        if (int32_t(bytesBuffered(app, cdStreamAt(app))) <= 0x1388)
            return done();
        if (kQueueHead(app) != 0)
        {
            while (kQueueHead(app) != kQueueTail(app))
            {
                const u32 chunk = kQueueHead(app);
                kQueueHead.set(app, queued(app, chunk).next);
                if (chunk != kPlaying(app))
                    giveBackChunk(app, cdStreamAt(app), chunk);
            }
            giveBackChunk(app, cdStreamAt(app), kQueueHead(app));
        }
        kQueueHead.set(app, 0);
        kQueueTail.set(app, 0);
        kFilesQueued.set(app, 1);
        kFilesStarted.set(app, 0);
        kHeadersSeen.set(app, 0);
        kChunksPlayed.set(app, 0);
        kChunksQueued.set(app, 0);
        kBytesQueued.set(app, 0);
        kLoopNow.set(app, 0);
        kLoopLast.set(app, 0);
        kLoops.set(app, kLoopLast(app), -1);
        kChunkState.set(app, 0);
        for (;;)
        {
            safepoint(app);
            const int32_t chunk = nextChunkToPlay(app, cdStreamAt(app));
            if (chunk > 0 || chunk <= -10)
            {
                handOnChunk(app, u32(chunk));
                continue;
            }
            break;
        }
        kStreamState.set(app, 2);
        return done();
    }
    return done();
}

}  // namespace stream
}  // namespace port
}  // namespace nfs3hp
