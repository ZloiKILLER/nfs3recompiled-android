#ifndef NFS3HP_PORT_SND_STREAM_CALLS_H
#define NFS3HP_PORT_SND_STREAM_CALLS_H

#include "native_arena.h"
#include "port.h"

/* port_snd_stream.cpp's typed cores that the menus call as C++.  Not in port_snd_stream.h, which names the
 * game's addresses the stream files call. */
namespace nfs3hp
{
namespace port
{
namespace stream
{

// The game's 0x4e7470 (SNDstreamautovol): the stream's voice to volume `volume` over `ticks`.
int32_t fadeStream(App* app, int32_t ticks, int32_t volume);
// The system tasks (addsystemtask's functions): what the tasks' table in the game's memory keeps of each.
enum class SystemTask : u32
{
    None = 0,
    StreamService,  // the streamer's service (port_snd_stream.cpp)
    Pathfinder,     // Pathfinder's (port_snd_path.cpp)
    Streams,        // the streams' (port_snd_strm.cpp)
    ListingRedraw,  // the network list's redraw (native_frontend_connect.cpp)
    AsyncFiles,     // the files' reader (native_frontend_appfiles.cpp)
    NoWindow,       // the window's watch (native_frontend_appwindow.cpp)
    DriverIdle,     // the graphics driver's idle (native_graphics.cpp)
};
// The game's 0x4e7520 (addsystemtask): `task` run every `period` ticks, the first `delay` ticks from now; the
// tick it runs first.
int32_t scheduleTask(App* app, SystemTask task, int32_t period, u32 delay);
// The game's 0x4e75e0: `task` no longer a task; its slot's offset, 0x100 for none.
u32 unscheduleTask(App* app, SystemTask task);
// The game's 0x4e7630: the tasks due run (`argument` what the timing takes for a timestamp); what they gave back,
// or-ed.
int32_t runDueTasks(App* app, u32 argument);
// The game's 0x4e7720 (waitSystemTasks): the tasks run until `ticks` of the timer have passed or one gave something
// back: what it gave.
int32_t runTasksFor(App* app, u32 ticks);

// The streamer (port_snd_stream.cpp), as the game's sound calls it.
// The game's 0x4e74f0 (SNDstreamgetvol): the stream's volume.
int32_t streamVolume(App* app);
// The game's 0x4e784c (SNDstreamrestore): the streamer done with.
int32_t restoreStreamer(App* app);
// The game's 0x4e7a14 (SNDstreaminterrupt): the stream cut to file `name` at `offset`.
int32_t interruptStream(App* app, u32 name, u32 offset);
// The game's 0x4e7b28 (SNDstreampurge): the stream stopped and what it held dropped.
int32_t purgeStreamer(App* app);
// The game's 0x4e8b60 (SNDstreamvol): the stream's volume to `volume`: 0, -8 for a volume past 0..127 (after the
// error), -10 before SNDinit.
int32_t setStreamVolume(App* app, int32_t volume);
// The game's 0x4e8320: the end chunks the streamer has seen.
u32 endsSeen(App* app);
// The game's 0x4e8328: the mixer's refill: the next chunk to play into the word at `data`, its frames into the word
// at `frames`: 1 once the chunk plays, 0 before.
int32_t refillChunk(App* app, u32 data, u32 frames);

// The CD streams (port_snd_cdstream.cpp).
// The game's 0x4e4790: the first CD stream made, of `size` bytes in pool `pool`, blocks of `blockSize` read at
// once: the stream.
int32_t makeFirstStream(App* app, u32 size, u32 blockSize, u32 pool);
// The game's 0x4e4b50 (delstream): CD stream `stream` freed.
void deleteCdStream(App* app, u32 stream);
// The game's 0x4e53c0 (streamreaderthread): the CD streams' reader, the function of the thread makeFirstStream
// starts, until it is told to end: the result of its last call.
int32_t readerThread(App* app);

// The game's 0x4f3a90 (port_snd_strm.cpp): the movies' streams destroyed, as SNDrestore calls it: 0.
int32_t streamsRestored(App* app);

// The packet players (port_snd_strm.cpp), as the mixer calls them.
// The game's 0x5118fc: packet player `index`'s next packet, its frames into `frames`: its data, 0 for none.
int32_t packetTaken(App* app, int32_t index, u32& frames);
// The game's 0x511998: `frames` frames of packet player `index` played, its frames callback told.
void packetFramesPlayedOf(App* app, int32_t index, u32 frames);

// The movies' sound streams (port_snd_strm.cpp), as the movie player calls them.
// The game's 0x4f3a10: the bytes a stream of `requests` requests and `packets` packets takes.
u32 streamMemoryOf(App* app, u32 requests, u32 packets);
// The game's 0x4f3a60: a stream on queue `queue`, the play's `options`, `requests` requests, `packets` packets, in
// the `size` bytes at `memory`: its index.
int32_t createQueued(App* app, u32 queue, u32 options, u32 requests, u32 packets,
                    u32 memory, u32 size);
// The game's 0x4f3a80: a request on stream `index` for time `time` of the chunks `chunks`: its handle.
int32_t requestData(App* app, u32 index, u32 time, u32 chunks);
// The game's 0x4f2f50 (SNDSTRM_requeststatus): request `handle`'s state into the four words at `out`.
int32_t requestStatusOf(App* app, u32 handle, u32 out);
// The game's 0x4f43c0 (SNDSTRM_destroy): stream `index` gone.
int32_t destroyStreamOf(App* app, int32_t index);

// Pathfinder (port_snd_path.cpp).
// The game's 0x4e6dc8 (SNDpathinit): Pathfinder set up on map `map`.
int32_t pathInit(App* app, u32 map);
// The game's 0x4e6f0c (SNDpathstartstream): the music started on CD stream `stream` from file `name`, `time`
// buffered ahead.
int32_t startPathStream(App* app, u32 stream, const char* name, u32 time);
// The game's 0x4e705c (SNDpathcontrol): the controller to `value`.
int32_t pathControl(App* app, int32_t value);
// The game's 0x4e70fc (SNDpathevent): event `event` of kind `kind`.
int32_t pathEvent(App* app, int32_t event, int32_t kind);
// The game's 0x4e7208 (SNDpatheventinterrupt): the stream cut over to event `event`'s node.
int32_t pathEventInterrupt(App* app, int32_t event);
// The game's 0x4e7388 (SNDpathrestore): Pathfinder done with.
int32_t pathRestore(App* app);

}  // namespace stream
// 0x4e53c0 as a thread's entry (port_snd_cdstream.cpp).
void streamReaderThread(nfs::App* app);
}  // namespace port

namespace movie
{

// The game's 0x495bc0 (showmad, native_movie.cpp): the movie `name` played at `quality` (`software` its "software"
// word), `skip` the flag a tap marks.
void played(nfs::App* app, const char* name, int32_t& skip, int32_t quality, int32_t software);

}  // namespace movie
}  // namespace nfs3hp

#endif
