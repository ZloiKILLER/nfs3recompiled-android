#include "port_snd_stream.h"
#include "native_ea_files.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_game.h"
#include "crt.h"
#include "port_snd_stream_calls.h"

#include <cstdint>

/* EA's CD stream (cmn\cdstream.c), rewritten (port_snd_stream.h says how): a
 * ring of chunks a reader thread fills from a file, block by block, as
 * commands queued to it ask -- open a file, go on to the next, seek, stop --
 * and the SND streamer (port_snd_stream.cpp) takes chunks from, giving each
 * back when played.
 *
 * In the ring each chunk is an 8-byte header -- its id, its length with the
 * header -- and its data: -1 for an id wraps the ring to its start, -2 marks a
 * chunk given back, -3 one the reader dropped.  A command block (0x9c bytes) is
 * the file's name, then its argument, the command and the next block.
 *
 * The reader runs on a thread of its own in the game: its function is
 * readerThread, which the thread's run calls by its address. */
namespace nfs3hp
{
namespace port
{
namespace stream
{

namespace
{

constexpr Var<u32> kBlockCount{0x5645a4};
constexpr u32 kCdFile = 0x54a3d0;
constexpr u32 kEndId = 0x5343456c;  // 'SCEl', big-endian
constexpr Table<u32> kWhere{0x552190};

u32 swapped(u32 v) { return v >> 24 | (v >> 8 & 0xff00) | (v << 8 & 0xff0000) | v << 24; }

CommandBlock& block(App* app, u32 at) { return record<CommandBlock>(app, at); }

/* The stream's lock, entered and left. */
void lockStream(App* app, u32 stream)
{
    enterSection(app, cdStream(app, stream).lock);
}

void unlockStream(App* app, u32 stream)
{
    leaveSection(app, cdStream(app, stream).lock);
}

/* The reader woken: the stream's event (at +0xa8, its thread's at +0x8c). */
void wakeReader(App* app, u32 stream)
{
    ea::eventPosted(app, cdStream(app, stream).streamEvent);
}

}  // namespace

/* 0x4e68a0: chunk `chunk` of stream `stream` given back, the reader woken. */
void giveBackChunk(App* app, u32 stream, u32 chunk)
{
    record<ChunkHeader>(app, chunk).id = kGivenBack;
    wakeReader(app, stream);
}

/* 0x4e68c0: the bytes stream `stream` holds read (none for no stream). */
u32 bytesBuffered(App* app, u32 stream)
{
    return stream != 0 ? cdStream(app, stream).bytesRead : stream;
}

/* 0x4e68e0: whether the reader has nothing to do: no stream, or idle (7) with
 * no command queued. */
bool readerIsIdle(App* app)
{
    const u32 s = kStreams(app);
    return s == 0 || (cdStream(app, s).state == 7 && cdStream(app, s).queued == 0);
}

/* 0x4e6950: whether stream `stream`'s reader waits for room. */
u32 readerIsWaiting(App* app, u32 stream) { return cdStream(app, stream).waiting; }

/* 0x4e6660: the chunks given back at stream `stream`'s freed end passed over
 * -- the room they took counted out -- and a wrap followed to the ring's
 * start. */
void passFreed(App* app, u32 stream)
{
    CdStream& s = cdStream(app, stream);
    lockStream(app, stream);
    if (s.freedAt != s.readAt)
        for (;;)
        {
            if (s.freedAt == s.chunkStart)
                break;
            const u32 p = s.freedAt;
            ChunkHeader& header = record<ChunkHeader>(app, p);
            if (header.id == kGivenBack)
            {
                s.bytesPlayed -= header.size - 8;
                s.freedAt += header.size;
            }
            else if (header.id == kWrap)
            {
                if (p == s.readAt)
                    s.readAt = s.ringStart;
                s.freedAt = s.ringStart;
            }
            else
                break;
            if (s.freedAt == s.readAt)
                break;
        }
    unlockStream(app, stream);
}

/* 0x4e66e0: the room stream `stream` has to read into before the freed end,
 * or to the ring's end when that is behind or the ring empty. */
int32_t ringRoomAhead(App* app, u32 stream)
{
    passFreed(app, stream);
    const CdStream& s = cdStream(app, stream);
    u32 room = s.freedAt - s.writeAt;
    if (s.freedAt < s.writeAt || (s.freedAt == s.writeAt && s.freedAt == s.readAt))
        room = s.ringEnd - s.writeAt;
    return int32_t(room);
}

/* 0x4e6710: the room from where stream `stream` writes to the ring's end. */
int32_t ringRoomToEnd(App* app, u32 stream)
{
    passFreed(app, stream);
    return int32_t(cdStream(app, stream).ringEnd - cdStream(app, stream).writeAt);
}

/* 0x4e6720: the room at the ring's start, when the freed end has wrapped. */
int32_t ringRoomAtStart(App* app, u32 stream)
{
    passFreed(app, stream);
    const CdStream& s = cdStream(app, stream);
    return int32_t(s.freedAt > s.writeAt ? 0 : s.freedAt - s.ringStart);
}

/* 0x4e6740 (getstreamchunk): the next chunk of stream `stream` to play, whole;
 * 0 for none yet (or while a command that empties the ring waits), -2 while
 * the reader is stopped, -1 for a chunk it dropped. */
int32_t nextChunkToPlay(App* app, u32 stream)
{
    if (stream == 0)
    {
        fail(app, Where{kCdFile, 0x54a844}, 0x91b, {0x54a854}, stream);
        return 0;
    }
    CdStream& s = cdStream(app, stream);
    if (s.queued != 0)
    {
        const u32 command = block(app, s.queued).command;
        if (command == 0xb || command == 0xd || command == 0x14 || command == 0x17)
            return 0;
    }
    if (s.state == 2 || s.state == 1)
        return 0;
    if (s.state == 0xe)
        return -2;
    if (s.chunkStart == s.readAt)
        return 0;
    lockStream(app, stream);
    u32 result = 0;
    bool take = true;
    if (record<ChunkHeader>(app, s.readAt).id == kWrap)
    {
        s.readAt = s.ringStart;
        take = s.chunkStart != s.readAt;
    }
    if (take)
    {
        const u32 size = record<ChunkHeader>(app, s.readAt).size;
        const u32 write = s.chunkStart, read = s.readAt;
        const int32_t room = write >= read ? int32_t(write - read) : int32_t(s.ringEnd - read);
        if (room >= int32_t(size))
        {
            const u32 p = read;
            s.bytesRead -= size - 8;
            s.bytesPlayed += size - 8;
            s.readAt += size;
            result = p;
            if (record<ChunkHeader>(app, p).id == kDropped)
            {
                if (p == s.freedAt)
                    s.freedAt = s.readAt;
                else
                    record<ChunkHeader>(app, p).id = kGivenBack;
                result = 0xffffffff;
                wakeReader(app, kStreams(app));
            }
        }
    }
    unlockStream(app, stream);
    return int32_t(result);
}

/* 0x4e69e0: the stream's command blocks: `count` of them at `first`, chained.
 * The last (the first back for no stream). */
u32 chainBlocks(App* app, u32 first, u32 count)
{
    u32 b = first;
    const u32 s = kStreams(app);
    if (s == 0)
        return b;
    cdStream(app, s).freeBlocks = b;
    for (int32_t i = 0; i < int32_t(count - 1); ++i)
    {
        block(app, b).next = b + 0x9c;
        b += 0x9c;
    }
    block(app, b).next = 0;
    return b;
}

/* 0x4e6a20: command block `b` back on the stream's free list. */
void releaseBlock(App* app, u32 b)
{
    const u32 s = kStreams(app);
    if (s == 0)
        return;
    lockStream(app, s);
    block(app, b).next = cdStream(app, kStreams(app)).freeBlocks;
    cdStream(app, kStreams(app)).freeBlocks = b;
    unlockStream(app, kStreams(app));
}

/* 0x4e6a70: whether `count` command blocks are free. */
int32_t commandBlocksAvailable(App* app, u32 count)
{
    if (kStreams(app) == 0)
        return 0;
    lockStream(app, kStreams(app));
    u32 b = cdStream(app, kStreams(app)).freeBlocks;
    u32 n = count;
    while (n != 0 && b != 0)
    {
        b = block(app, b).next;
        --n;
    }
    unlockStream(app, kStreams(app));
    return n == 0 ? 1 : 0;
}

namespace
{

/* 0x4e6b30 (getstreamblocka): a free command block; none (0) when there is
 * none and `mind` says not to mind, an error when it minds. */
int32_t acquireBlock(App* app, u32 mind)
{
    if (kStreams(app) == 0)
        return 0;
    lockStream(app, kStreams(app));
    if (cdStream(app, kStreams(app)).freeBlocks == 0)
    {
        if (mind == 0)
        {
            unlockStream(app, kStreams(app));
            return 0;
        }
        fail(app, Where{kCdFile, 0x54a880}, 0xae6, {0x54a890}, cdStream(app, kStreams(app)).lock);
    }
    const u32 s = kStreams(app);
    const u32 b = cdStream(app, s).freeBlocks;
    cdStream(app, s).freeBlocks = block(app, b).next;
    block(app, b).next = 0;
    unlockStream(app, s);
    return int32_t(b);
}

/* streamcommanda: command `command` with argument `argument` and file `name`
 * queued to stream `stream`, the reader woken; `urgent` says to break into
 * what it does, `mind` to mind no block being free.  1, 0 for no block. */
int32_t queueCommand(App* app, u32 stream, u32 name, u32 command, u32 argument, u32 urgent,
                    u32 mind)
{
    if (kStreams(app) == 0)
    {
        if (mind != 0)
            fail(app, Where{kCdFile, 0x54a6a0}, 0x328, {0x54a6b0}, stream);
        return 0;
    }
    CdStream& s = cdStream(app, stream);
    lockStream(app, stream);
    const int32_t got = acquireBlock(app, mind);
    const u32 b = u32(got);
    if (b == 0)
    {
        unlockStream(app, stream);
        return 0;
    }
    crt::strncpy(app, b, name, 0x8fu);
    block(app, b).name[0x8e] = 0;
    block(app, b).argument = argument;
    block(app, b).command = command;
    if (s.queuedLast != 0)
    {
        block(app, s.queuedLast).next = b;
        s.queuedLast = b;
    }
    else
    {
        s.queuedLast = b;
        s.queued = b;
    }
    if (urgent != 0 && s.command == 0)
        s.command = 0xf;
    unlockStream(app, stream);
    wakeReader(app, stream);
    return 1;
}

/* purgestreamcommanda: the commands queued to stream `stream` dropped and
 * command `command` (argument `argument`, file `name`) queued alone, the
 * reader woken -- and, for those that stop it (0xb, 0xd, 0x14), waited for.
 * `mind` to mind no block being free.  1. */
int32_t replaceCommands(App* app, u32 stream, u32 name, u32 command, u32 argument, u32 mind)
{
    if (kStreams(app) == 0)
    {
        if (mind != 0)
            fail(app, Where{kCdFile, 0x54a6ec}, 0x34e, {0x54a700}, stream);
        return 0;
    }
    CdStream& s = cdStream(app, stream);
    lockStream(app, stream);
    while (s.queued != 0)
    {
        const u32 b = s.queued;
        s.queued = block(app, b).next;
        releaseBlock(app, b);
    }
    const int32_t got = acquireBlock(app, mind);
    const u32 b = u32(got);
    crt::strncpy(app, b, name, 0x8fu);
    block(app, b).name[0x8e] = 0;
    block(app, b).command = command;
    block(app, b).argument = argument;
    s.queuedLast = b;
    s.queued = b;
    if (s.file != 0 && s.command == 0)
        s.command = 0xf;
    unlockStream(app, stream);
    wakeReader(app, stream);
    if ((command == 0xb || command == 0xd || command == 0x14))
        ea::eventWaited(app, s.readerEvent);
    return 1;
}

constexpr u32 kNoName = 0x54a744;  // the name the commands by argument are queued with

}  // namespace

/* The commands by name (streamOpen, streamSeek...): a command queued with the
 * wrapper's file (or argument). */
int32_t purgeNamed(App* app, u32 stream, u32 file, Command command, bool mind)
{
    return replaceCommands(app, stream, file, u32(command), 0, mind ? 1 : 0);
}

int32_t purgeArgument(App* app, u32 stream, u32 argument, Command command, bool mind)
{
    return replaceCommands(app, stream, kNoName, u32(command), argument, mind ? 1 : 0);
}

int32_t queueNamed(App* app, u32 stream, u32 file, Command command, bool urgent, bool mind)
{
    return queueCommand(app, stream, file, u32(command), 0, urgent ? 1 : 0, mind ? 1 : 0);
}

int32_t queueArgument(App* app, u32 stream, u32 argument, Command command, bool urgent,
                     bool mind)
{
    return queueCommand(app, stream, kNoName, u32(command), argument, urgent ? 1 : 0, mind ? 1 : 0);
}

/* 0x4e4420 (initstreamstructa): stream `s` set up -- its ring (its size at
 * +0x84, where it is at +0x88), the command blocks after it, blocks of
 * `blockSize` read at once -- and its reader thread started; `first` says the
 * stream is the first. */
int32_t setUpStream(App* app, u32 stream, u32 blockSize, u32 first)
{
    u32 errorLeft = stream;  // what the last Error gave back
    if (first != 0 && kStreams(app) != 0)
    {
        const int32_t r = fail(app, Where{kCdFile, 0x54a42c}, 0x100, {0x54a440}, errorLeft);
        errorLeft = u32(r);
    }
    if (first != 0 && int32_t(blockSize) < 0x2000)
    {
        fail(app, Where{kCdFile, 0x54a42c}, 0x105, {0x54a47c}, errorLeft);
    }
    CdStream& s = cdStream(app, stream);
    kStreamWalk.set(app, stream);
    kStreams.set(app, stream);
    chainBlocks(app, stream + 0xc0, kBlockCount(app));
    s.ringSize = s.ringBytes;
    s.ringStart = s.ring;
    s.ringEnd = s.ring + s.ringBytes;
    s.first = first;
    s.freedAt = s.ringStart;
    s.readAt = s.freedAt;
    s.writeAt = s.readAt;
    s.chunkStart = s.writeAt;
    s.busy = 0;
    s.block = blockSize;
    s.file = 0;
    s.next = 0;
    s.queued = 0;
    s.queuedLast = s.queued;
    s.state = 7;
    s.command = 0;
    s.other30[2] = 0;
    s.other30[1] = s.other30[2];
    s.bytesPlayed = 0;
    s.bytesRead = s.bytesPlayed;
    s.other30[0] = 0;
    const u32 event = ea::newAutoEvent(app);
    s.readerEvent = event;
    const u32 lock = ea::newLock(app);
    s.lock = lock;
    const u32 thread =
        ea::threadStarted(app, &port::streamReaderThread, 0u, 1u, stream + 0x8c);
    if (thread == 0)
    {
        fail(app, Where{kCdFile, 0x54a42c}, 0x12d, {0x54a4ac}, thread);
    }
    ea::eventWaited(app, s.readerEvent);
    return int32_t(stream);
}

/* 0x4e45f0 (initstreama): a stream of `size` bytes (whole pages) allocated in
 * memory pool `pool` -- its ring and the stream with its command blocks, their
 * pages touched -- and set up with blocks of `blockSize`; `first` says the
 * first. */
int32_t makeStream(App* app, u32 size, u32 blockSize, u32 pool, u32 first)
{
    if (size & 0xfff)
        size = (size + 0x1000) & 0x7ffff000;
    kWhere.set(app, 0, kCdFile);
    kWhere.set(app, 1, 0x54a4ec);
    kWhere.set(app, 2, 0x188);
    const u32 ringBlock = ea::reserved(app, 0x54a4f8u, size, pool);
    const u32 ring = ringBlock;
    if (ring == 0 && first != 0)
        fail(app, Where{kCdFile, 0x54a4ec}, 0x18a, {0x54a504}, ring);
    kWhere.set(app, 1, 0x54a4ec);
    kWhere.set(app, 0, kCdFile);
    kWhere.set(app, 2, 0x18e);
    const u32 structSize = ((kBlockCount(app) * 0x9c + 0xf) & 0xfff0) + 0xc0;
    const u32 streamBlock = ea::reserved(app, 0x54a520u, structSize, pool);
    const u32 s = streamBlock;
    ea::clearBytes(app, s, structSize);
    cdStream(app, s).ring = ring;
    cdStream(app, s).ringBytes = size;
    ea::memoryTouched(app, ring, size);
    ea::memoryTouched(app, s, structSize);
    return setUpStream(app, s, blockSize, first);
}

/* 0x4e4a30 (delstreamstruct): the first stream's reader stopped (8) -- waited
 * for while it works -- and its thread, events and lock gone. */
void deleteReader(App* app, u32 stream)
{
    u32 errorLeft = stream;  // what the last Error gave back
    if (kStreams(app) == 0)
    {
        const int32_t r = fail(app, Where{kCdFile, 0x54a5a4}, 0x25d, {0x54a5b4}, errorLeft);
        errorLeft = u32(r);
    }
    const u32 first = kStreams(app);
    if (stream != first)
        return;
    CdStream& s = cdStream(app, first);
    s.command = 8;
    const u32 deadline = u32(kTimer(app)) + 0x2710;
    if (s.busy == 1)
        do
        {
            safepoint(app);
            if (kTimer(app) > int32_t(deadline))
            {
                const int32_t r = fail(app, Where{kCdFile, 0x54a5a4}, 0x273, {0x54a5f4}, errorLeft);
                errorLeft = u32(r);
            }
        } while (cdStream(app, stream).busy == 1);
    s.command = 8;
    wakeReader(app, kStreams(app));
    ea::eventWaited(app, s.readerEvent);
    ea::eventClosed(app, s.readerEvent);
    ea::lockFreed(app, s.lock);
    s.lock = 0;
    // The thread's end (the stale handle the main thread's case would go on with is 0).
    ea::endThread(app, stream + 0x8c, 0u);
    kStreams.set(app, 0);
}

/* 0x4e4b50 (delstream): stream `stream` freed -- the first with every stream
 * after it, another unlinked -- and the streams no more. */
void removeStream(App* app, u32 stream)
{
    u32 s = stream;
    u32 errorLeft = stream;  // what the last Error gave back
    if (kStreams(app) == 0)
    {
        const int32_t r = fail(app, Where{kCdFile, 0x54a638}, 0x2bc, {0x54a644}, errorLeft);
        errorLeft = u32(r);
    }
    const u32 first = kStreams(app);
    if (s == first)
    {
        deleteReader(app, first);
        u32 next = first;
        do
        {
            next = cdStream(app, next).next;
            ea::purgeBlock(app, cdStream(app, s).ring);
            ea::purgeBlock(app, s);
            s = next;
        } while (next != 0);
    }
    else
    {
        u32 c = first;
        if (cdStream(app, first).next != 0)
            while (s != cdStream(app, c).next)
            {
                c = cdStream(app, c).next;
                if (cdStream(app, c).next == 0)
                    break;
            }
        if (s != cdStream(app, c).next)
        {
            fail(app, Where{kCdFile, 0x54a638}, 0x2d9, {0x54a680}, errorLeft);
        }
        cdStream(app, c).next = cdStream(app, s).next;
        ea::purgeBlock(app, cdStream(app, s).ring);
        ea::purgeBlock(app, s);
    }
    kStreams.set(app, 0);
    kStreamWalk.set(app, 0);
}

/* 0x4e4790: the first stream made -- makeStream's, `first` 1. */
int32_t makeFirstStream(App* app, u32 size, u32 blockSize, u32 pool)
{
    return makeStream(app, size, blockSize, pool, 1);
}

/* 0x4e4b50 as the game's sound calls it: removeStream. */
void deleteCdStream(App* app, u32 stream)
{
    removeStream(app, stream);
}

namespace
{

/* The reader thread's work, on the first stream ([0x5645b8]) and the streams
 * after it (each takes the chunks whose ids its mask and id match).  Each wait
 * is for the event at +0xa8, the reader marked waiting (+0xb4) the while; a
 * command arriving (+0x24) breaks a wait off and sends the reader back to take
 * it. */
struct Reader
{
    App* app;
    u32 blockSize;  // the thread's local, the file's block size (0 before any open)

    u32 first() const { return kStreams(app); }
    u32 walk() const { return kStreamWalk(app); }
    CdStream& s() const { return cdStream(app, first()); }
    CdStream& w() const { return cdStream(app, walk()); }
    bool command() const { return s().command != 0; }

    void lock() { lockStream(app, first()); }
    void unlock() { unlockStream(app, first()); }
    void wait() { ea::eventWaited(app, s().streamEvent); }

    void move(u32 from, u32 to, u32 bytes)
    {
        ea::moveMemory(app, to, from, bytes);
    }

    void toEnd(u32 stream, u32& room)
    {
        room = u32(ringRoomToEnd(app, stream));
    }
    void ahead(u32 stream, u32& room)
    {
        room = u32(ringRoomAhead(app, stream));
    }
    void atStart(u32 stream, u32& room)
    {
        room = u32(ringRoomAtStart(app, stream));
    }

    /* A command block given back to the free list. */
    void release(u32 b) { releaseBlock(app, b); }

    /* Waited while `busy` says so and no command comes.  1 to go on, 2 for a
     * command. */
    template <typename Busy>
    int waitWhile(Busy busy)
    {
        for (;;)
        {
            if (command())
                break;
            bool b;
            busy(b);
            if (!b)
                break;
            s().waiting = 1;
            wait();
        }
        s().waiting = 0;
        return command() ? 2 : 1;
    }

    /* Until the room to the ring's end (stream `stream`) is all its room. */
    int waitTillEndRoomFree(u32 stream)
    {
        return waitWhile([&](bool& busy) {
            u32 a, b;
            toEnd(stream, a);
            ahead(stream, b);
            busy = a != b;
        });
    }

    /* Until more than `bytes` are free ahead (roomAhead), of stream `stream`. */
    int waitTillAhead(u32 stream, u32 bytes, bool signedCompare = true)
    {
        return waitWhile([&](bool& busy) {
            u32 a;
            ahead(stream, a);
            busy = signedCompare ? int32_t(a) <= int32_t(bytes) : a <= bytes;
        });
    }

    /* Until more than `bytes` are free at the ring's start (roomAtStart). */
    int waitTillStart(u32 stream, u32 bytes, bool signedCompare = true)
    {
        return waitWhile([&](bool& busy) {
            u32 a;
            atStart(stream, a);
            busy = signedCompare ? int32_t(a) <= int32_t(bytes) : a <= bytes;
        });
    }

    /* The blocks read into `to`, tried again (a ms between) until read.  False
     * when they were not: a command waits, or the file gives nothing more (cut
     * short, or gone) and the reader is idle. */
    bool readBlocks(u32 to)
    {
        for (int32_t tries = 0;; ++tries)
        {
            const u32 read =
                ea::blocksRead(app, s().file, to, s().blocksAtOnce);
            if (read != 0)
                return true;
            if (command())
                return false;
            if (tries == 200)
            {
                s().state = 7;
                return false;
            }
            ea::sleepFor(app, 1u);
        }
    }

    /* The file of the command taken opened -- its block size the local -- or,
     * not found, traced and the reader idle.  `opened` false for that. */
    void open(bool& opened, u32 line)
    {
        if (s().file != 0)
            ea::slotClosed(app, s().file);
        const u32 found = ea::host::blockOpened(
            app, s().doing, &app->getMemory<u32>(first() + 0x1c), &app->getMemory<u32>(first() + 0x50),
            &app->getMemory<u32>(first() + 0x58), &blockSize);
        opened = found != 0;
        if (!opened)
        {
            ea::monoPrinted(app, 0x54a764u, arena::Words({ s().doing }));
            release(s().doing);
            s().file = 0;
            s().state = 7;
            return;
        }
        release(s().doing);
        lock();
        const u32 size = blockSize;
        if (int32_t(size) > int32_t(s().block))
        {
            s().blocksAtOnce = 1;
            if (int32_t(size) > int32_t(s().ringSize))
                fail(app, Where{kCdFile, 0x54a788}, line, {0x54a79c, size, s().ringSize}, 0);
            if (int32_t(size + size) > int32_t(s().ringSize))
                ea::monoPrinted(app, 0x54a7d0u, arena::Words({}));
            s().block = size;
        }
        else
        {
            s().blocksAtOnce = u32(idiv(int32_t(s().block), int32_t(size)));
            s().block = size * s().blocksAtOnce;
        }
        s().fileWanted = s().fileStart;
        s().fileEnd = s().fileStart + s().fileLength;
    }
};

}  // namespace

/* 0x4e53c0 (streamreaderthread): the reader of the CD streams, on a thread of
 * its own: the commands taken -- open a file, go on, seek, stop -- and the
 * file read block by block into the rings, each chunk to the stream whose mask
 * takes its id, the reader waiting while a ring is full.  Its local, the
 * file's block size, lives as long as it runs:
 * openblockhandle (ea::host::blockOpened) writes it, on an open that
 * succeeds, and a seek reads it as it lies (0 before any open). */
int32_t readerThread(App* app)
{
    Reader r{app, 0};
    const u32 event = ea::newAutoEvent(app);
    r.s().streamEvent = event;
    ea::eventPosted(app, r.s().readerEvent);
    bool ending = false;  // the chunk read is the end's
    for (;;)
    {
        safepoint(app);
        r.lock();
        if (r.s().command == 8)
            r.s().state = 8;
        else if (r.s().command == 0xf)
            r.s().state = 7;
        r.s().command = 0;
        r.unlock();
        const u32 state = r.s().state;
        if (state == 1 || state == 0x11 || state == 0x12 || state == 0x13)
        {
            bool opened;
            r.open(opened, 0x577);
            if (!opened)
                continue;
            if (r.s().state == 1 || r.s().state == 0x12)
            {
                r.s().chunkStart = r.s().readAt;
                r.s().bytesRead = 0;
            }
            r.s().writeAt = r.s().chunkStart;
            r.s().state = r.s().state == 0x13 || r.s().state == 0x12 ? 7 : 0x10;
            r.unlock();
            continue;
        }
        if (state == 7)
        {
            passFreed(app, r.first());
            if (r.s().queued == 0)
            {
                r.wait();
                continue;
            }
            r.lock();
            /* port: a break-off asked for since the loop's head (0xf, set with the block queued: replaceCommands)
             * has nothing left to break off, and is answered by the block taken here.  Left standing it stopped
             * the command just taken before it was done, and its giver waited for good.  8, the end, stays. */
            if (r.s().command == 0xf)
                r.s().command = 0;
            const u32 c = r.s().queued;
            r.s().queued = block(app, c).next;
            r.s().doing = c;
            if (r.s().queued == 0)
                r.s().queuedLast = 0;
            r.s().state = block(app, c).command;
            r.s().fileWanted = r.s().fileStart + block(app, c).argument;
            const u32 k = block(app, c).command;
            if (!(k == 0xd || k == 0x14 || k == 1 || k == 0x11 || k == 0x12 || k == 0x13))
                r.release(c);
            r.unlock();
            continue;
        }
        if (state == 8)
        {
            if (r.s().file != 0)
                ea::slotClosed(app, r.s().file);
            r.s().file = 0;
            ea::eventClosed(app, r.s().streamEvent);
            const u32 posted = ea::eventPosted(app, r.s().readerEvent);
            return int32_t(posted);
        }
        bool reading = state == 2 || state == 0x10;
        if (state == 0xd || state == 0x14 || state == 0xb)
        {
            if (state != 0xb)
            {
                bool opened;
                r.open(opened, 0x5a5);
                if (!opened)
                {
                    // The command is done with all the same: its giver waits for this.
                    ea::eventPosted(app, r.s().readerEvent);
                    continue;
                }
                r.unlock();
            }
            kStreamWalk.set(app, r.first());
            r.lock();
            while (r.walk() != 0)
            {
                CdStream& w = r.w();
                w.freedAt = w.ringStart;
                w.readAt = w.freedAt;
                w.writeAt = w.readAt;
                w.chunkStart = w.writeAt;
                w.bytesPlayed = 0;
                w.bytesRead = w.bytesPlayed;
                kStreamWalk.set(app, w.next);
            }
            r.unlock();
            if (r.s().state == 0x14)
            {
                r.s().state = 7;
                ea::eventPosted(app, r.s().readerEvent);
                continue;
            }
            r.s().state = 2;
            ea::eventPosted(app, r.s().readerEvent);
            reading = true;
        }
        int go = 1;
        if (reading)
        {
            // A read started: from the chunk's start at the offset asked, the
            // part of the first block before it skipped.
            r.lock();
            if (r.s().state == 2)
            {
                r.s().chunkStart = r.s().readAt;
                r.s().writeAt = r.s().chunkStart;
                r.s().bytesRead = 0;
            }
            else
                r.s().writeAt = r.s().chunkStart;
            r.s().filePlace = r.s().fileWanted;
            r.unlock();
            const u32 sought =
                ea::blocksSought(app, r.s().file, r.s().filePlace);
            const u32 at0 = sought;
            r.lock();
            r.s().skip = r.s().filePlace - at0;
            r.s().chunkHeld = r.s().block - r.s().skip;
            r.unlock();
            u32 room;
            r.toEnd(r.first(), room);
            if (int32_t(room) <= int32_t(r.s().block))
            {
                if ((go = r.waitTillEndRoomFree(r.first())) != 1)
                {
                    continue;
                }
                if ((go = r.waitTillStart(r.first(), r.blockSize)) != 1)
                {
                    continue;
                }
                r.lock();
                record<ChunkHeader>(app, r.s().chunkStart).id = kWrap;
                r.s().chunkStart = r.s().ringStart;
                r.s().writeAt = r.s().chunkStart;
                r.unlock();
            }
            if ((go = r.waitTillAhead(r.first(), r.s().block)) != 1)
            {
                continue;
            }
            if (!r.readBlocks(r.s().writeAt))
                continue;
            r.lock();
            r.s().filePlace += r.s().chunkHeld;
            if (r.s().skip != 0)
                r.move(r.s().chunkStart + r.s().skip, r.s().chunkStart, r.s().chunkHeld);
            r.s().writeAt += r.s().chunkHeld;
            r.s().state = 3;
            r.unlock();
        }
        else if (state != 3)
            continue;
        // State 3: a chunk's header in, its whole read and handed to its
        // stream's ring.
        if (r.s().chunkHeld < 8)
        {
            u32 room;
            r.toEnd(r.first(), room);
            if (int32_t(room) <= int32_t(r.s().block))
            {
                if ((go = r.waitTillEndRoomFree(r.first())) != 1
                    || (go = r.waitTillStart(r.walk(), r.s().chunkHeld)) != 1)
                {
                    continue;
                }
                r.lock();
                r.move(r.s().chunkStart, r.s().ringStart, r.s().chunkHeld);
                record<ChunkHeader>(app, r.s().chunkStart).id = kWrap;
                r.s().chunkStart = r.s().ringStart;
                r.s().writeAt = r.s().chunkStart;
                r.s().writeAt += r.s().chunkHeld;
                r.unlock();
            }
            if ((go = r.waitTillAhead(r.first(), r.s().block)) != 1)
            {
                continue;
            }
            if (!r.readBlocks(r.s().writeAt))
                continue;
            r.lock();
            r.s().writeAt += r.s().block;
            r.s().filePlace += r.s().block;
            r.s().chunkHeld += r.s().block;
            r.unlock();
        }
        if (swapped(record<ChunkHeader>(app, r.s().chunkStart).id) == kEndId && r.s().queued != 0)
        {
            r.s().state = 7;
            continue;
        }
        r.lock();
        r.s().chunkLength = record<ChunkHeader>(app, r.s().chunkStart).size;
        r.s().chunkLeft = r.s().chunkLength - r.s().chunkHeld;
        kStreamWalk.set(app, r.s().next);
        while (r.walk() != 0)
        {
            const u32 id = swapped(record<ChunkHeader>(app, r.s().chunkStart).id);
            if ((id & r.w().mask) == r.w().id)
                break;
            kStreamWalk.set(app, r.w().next);
        }
        if (r.walk() == 0)
            kStreamWalk.set(app, r.first());
        r.unlock();
        const u32 length = r.s().chunkLength;
        if (length < 8 || int32_t(r.w().ringSize) / 2 < int32_t(length))
        {
            if (r.s().first == 0)
            {
                // A chunk that cannot be: every stream's ring given an empty
                // chunk of the stream's id, and the reader idle.
                r.lock();
                kStreamWalk.set(app, r.first());
                while (r.walk() != 0)
                {
                    CdStream& w = r.w();
                    record<ChunkHeader>(app, w.chunkStart).id = w.id;
                    record<ChunkHeader>(app, w.chunkStart).size = 8;
                    w.chunkStart += 8;
                    w.writeAt = w.chunkStart;
                    kStreamWalk.set(app, w.next);
                }
                r.unlock();
                r.s().state = 7;
                continue;
            }
            fail(app, Where{kCdFile, 0x54a788}, 0x638,
                      {0x54a800, r.s().chunkLength, r.w().ringSize, r.s().filePlace}, 0);
        }
        // The chunk to its stream.
        if (r.first() == r.walk())
            ending = swapped(record<ChunkHeader>(app, r.s().chunkStart).id) == kEndId;
        else
        {
            ending = false;
            const u32 wk = r.walk();
            u32 room;
            r.toEnd(wk, room);
            if (room <= r.s().chunkLength + r.s().block + 8)
            {
                if ((go = r.waitTillEndRoomFree(wk)) != 1 || (go = r.waitTillAhead(wk, 8, false)) != 1
                    || (go = r.waitTillStart(wk, r.s().chunkLength + r.s().block + 8, false)) != 1)
                {
                    continue;
                }
                r.lock();
                record<ChunkHeader>(app, cdStream(app, wk).chunkStart).id = kWrap;
                cdStream(app, wk).chunkStart = cdStream(app, wk).ringStart;
                cdStream(app, wk).writeAt = cdStream(app, wk).chunkStart;
                r.unlock();
            }
            if (int32_t(r.s().chunkLeft) >= 0)
            {
                if ((go = r.waitTillAhead(wk, r.s().chunkHeld)) != 1)
                {
                    continue;
                }
                r.lock();
                r.move(r.s().chunkStart, cdStream(app, wk).chunkStart, r.s().chunkHeld);
                cdStream(app, wk).writeAt = cdStream(app, wk).chunkStart + r.s().chunkHeld;
                r.s().writeAt = r.s().chunkStart;
                r.s().chunkHeld = 0;
            }
            else
            {
                if ((go = r.waitTillAhead(wk, r.s().chunkLength)) != 1)
                {
                    continue;
                }
                r.lock();
                r.move(r.s().chunkStart, cdStream(app, wk).chunkStart, r.s().chunkLength);
                cdStream(app, wk).writeAt = cdStream(app, wk).chunkStart + r.s().chunkLength;
                r.s().chunkHeld = 0u - r.s().chunkLeft;
                r.move(r.s().chunkLength + r.s().chunkStart, r.s().chunkStart, r.s().chunkHeld);
                r.s().writeAt -= r.s().chunkLength;
            }
            r.unlock();
        }
        // What is left of the chunk read on into its stream's ring: room made at
        // the ring's start first when the end has too little.
        if (int32_t(r.s().chunkLeft) > 0)
        {
            const u32 wk = r.walk();
            u32 room;
            r.toEnd(wk, room);
            if (room <= r.s().chunkLeft + r.s().block + 8)
            {
                if ((go = r.waitTillEndRoomFree(wk)) != 1 || (go = r.waitTillStart(wk, r.s().chunkHeld)) != 1)
                {
                    continue;
                }
                r.lock();
                r.move(cdStream(app, wk).chunkStart, cdStream(app, wk).ringStart, r.s().chunkHeld);
                record<ChunkHeader>(app, cdStream(app, wk).chunkStart).id = kWrap;
                cdStream(app, wk).writeAt = cdStream(app, wk).ringStart + r.s().chunkHeld;
                cdStream(app, wk).chunkStart = cdStream(app, wk).ringStart;
                r.unlock();
            }
        }
        while (int32_t(r.s().chunkLeft) > 0)
        {
            const u32 wk = r.walk();
            if ((go = r.waitTillAhead(wk, r.s().block)) != 1)
                break;
            if (!r.readBlocks(cdStream(app, wk).writeAt))
                break;
            r.lock();
            r.s().filePlace += r.s().block;
            cdStream(app, wk).writeAt += r.s().block;
            r.s().chunkLeft -= r.s().block;
            r.unlock();
        }
        if (r.command() || r.s().state == 7)
            continue;
        // The chunk done: its stream's write end past it.
        r.lock();
        const u32 wk = r.walk();
        cdStream(app, wk).chunkStart += r.s().chunkLength;
        cdStream(app, wk).bytesRead += r.s().chunkLength - 8;
        if (ending)
        {
            r.s().state = 7;
            r.unlock();
            continue;
        }
        r.unlock();
        if (wk == r.first())
        {
            r.lock();
            r.s().chunkHeld = cdStream(app, wk).writeAt - cdStream(app, wk).chunkStart;
            r.unlock();
        }
        else if (r.s().chunkHeld == 0)
        {
            const u32 over = cdStream(app, wk).writeAt - cdStream(app, wk).chunkStart;
            u32 room;
            r.toEnd(r.first(), room);
            if (int32_t(room) <= int32_t(over))
            {
                if ((go = r.waitTillEndRoomFree(r.first())) != 1 || (go = r.waitTillStart(r.first(), over)) != 1)
                {
                    continue;
                }
                r.lock();
                record<ChunkHeader>(app, r.s().chunkStart).id = kWrap;
                r.s().chunkStart = r.s().ringStart;
                r.s().writeAt = r.s().chunkStart;
                r.unlock();
            }
            if ((go = r.waitTillAhead(r.first(), r.w().writeAt - r.w().chunkStart)) != 1)
            {
                continue;
            }
            r.lock();
            const u32 ww = r.walk();
            r.s().chunkHeld = cdStream(app, ww).writeAt - cdStream(app, ww).chunkStart;
            r.move(cdStream(app, ww).chunkStart, r.s().chunkStart, r.s().chunkHeld);
            cdStream(app, ww).writeAt = cdStream(app, ww).chunkStart;
            r.s().writeAt = r.s().chunkStart + r.s().chunkHeld;
            r.unlock();
        }
        // On: the next chunk while the file has more and no command waits; at
        // the file's end every ring given a dropped-chunk mark.
        if (int32_t(r.s().filePlace - r.s().chunkHeld) < int32_t(r.s().fileEnd))
            continue;
        if (r.s().queued != 0)
        {
            r.s().state = 7;
            continue;
        }
        kStreamWalk.set(app, r.first());
        while (r.walk() != 0)
        {
            const u32 ww = r.walk();
            const int g = r.waitWhile([&](bool& busy) {
                u32 a;
                r.ahead(ww, a);
                busy = a + cdStream(app, ww).chunkHeld <= 8;
            });
            if (g == 2)
                break;
            kStreamWalk.set(app, cdStream(app, ww).next);
        }
        r.lock();
        kStreamWalk.set(app, r.first());
        while (r.walk() != 0)
        {
            const u32 ww = r.walk();
            record<ChunkHeader>(app, cdStream(app, ww).chunkStart).id = kDropped;
            record<ChunkHeader>(app, cdStream(app, ww).chunkStart).size = 8;
            cdStream(app, ww).chunkStart += 8;
            cdStream(app, ww).writeAt = cdStream(app, ww).chunkStart;
            kStreamWalk.set(app, cdStream(app, ww).next);
        }
        r.unlock();
        r.s().state = 7;
    }
}

}  // namespace stream

/* The reader as the thread's entry (0x4e53c0). */
void streamReaderThread(App* app)
{
    stream::readerThread(app);
}

}  // namespace port
}  // namespace nfs3hp
