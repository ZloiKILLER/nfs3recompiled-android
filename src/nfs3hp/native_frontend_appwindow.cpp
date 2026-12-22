#include "native_frontend_appwindow.h"
#include "native_controls_input.h"
#include "port_snd_calls.h"
#include "native_ea_net.h"
#include "crt.h"
#include "native_game.h"
#include "native_ea_files.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_raceload.h"
#include "native_frontend.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_netlibrary.h"
#include "native_frontend_netlinks.h"
#include "native_frontend_renderformats.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_debugscreen.h"
#include "port_snd_stream_calls.h"
#include <SDL3/SDL.h>
#include <nfs3hp.h>
#include "os_time.h"
#include "os_video.h"
#include "os_window.h"
#include "os_files.h"
#include "os_system.h"
#include "native_graphics.h"
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <optional>
#include <string>
#include <strings.h>


/* The layers under the movie player and over Windows, decompiled:
 *
 *   the buffered stream  0x4cf1c0..0x4d0500: a ring of chunks filled from a queue of
 *                        files or memory blocks, what a movie reads (the magic 'STRM');
 *   EA's file library    0x4fb990..0x4fd060: operations queued per priority slot;
 *   the window           0x4cc650..0x4cdc90: the message table, its handlers, the
 *                        thread that pumps the messages, the key queue;
 *   startup checks       0x4a38c0, 0x4b5860, 0x4b5e50, 0x4b5f10, 0x4b6400..4b6590;
 *   and what is left of the graphics library, the palette, the shapes and the C runtime.
 *
 * All state stays in arena memory.  The files, modules, settings and boxes are the port's own
 * (os_files.h, os_system.h), so are the window, its events, keys and screen (os_window.h) and the
 * display (os_video.h).  What each function leaves in the registers it does not save is kept.
 *
 * Each function a typed core in frontend::appwindow (native_frontend_appwindow.h), its stack words handed to
 * it as parameters, what it calls called as C++; a pointer the game's data holds is called through
 * a switch over what it can hold.  A frame of the game's function stays where a callee of another
 * file still takes its local by address.  A register the code reads that the function took from its
 * caller is a parameter too, put back where the code reads it. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;

// The game's messages in its window's table: those the port's events become (appwindow::dispatchEvent).
constexpr u32 kDestroyMessage = 0x2, kKeyDownMessage = 0x100, kKeyUpMessage = 0x101, kCharMessage = 0x102;

// The window record the game has one of, and its globals.
constexpr u32 kWindow = 0x9f38d0;
constexpr u32 kHwnd = 0x9f3d24, kActive = 0x9f3d4c, kFullscreen = 0x9f3d2d, kInstance = 0x9f3d48;
constexpr u32 kMessageLock = 0x561290, kHandlerCount = 0x561268, kHandlers = 0x7f7060;
constexpr u32 kKeyLock = 0x7f7478, kKeyHead = 0x7f7474, kKeyTail = 0x7f747c, kKeyRoom = 0x7f7480;
constexpr u32 kKeyQueue = 0x7f6fe0, kKeysDown = 0x564818, kScanTable = 0x561298, kWantRaw = 0x7f7488;
constexpr u32 kLastScan = 0x7f748c, kHookHandle = 0x56127c, kHookWanted = 0x561280, kHookCallback = 0x561288;
constexpr u32 kHookAlt = 0x561284, kFocusCallback = 0x7f7484, kWindowReady = 0x56126c;
constexpr u32 kQuitAsked = 0x561270, kStickyKeys = 0x561274, kFilterKeys = 0x561278;
constexpr u32 kWindowHandle = 0x454, kWindowFullscreen = 0x45d, kWindowX = 0x464, kWindowY = 0x468;
constexpr u32 kGraphicsLock = 0x564480;
constexpr u32 kErrorFile = 0x552190, kErrorFunction = 0x552194, kErrorLine = 0x552198;
constexpr u32 kFillColour = 0x9f4fac;  // what the row fills write
constexpr u32 kPalette = 0xa0a814;     // the screen's palette, as bytes blue green red

/* The stream's record, then its file records, rules and channels, then the ring. */
namespace stream
{
constexpr u32 kMagic = 0x4d525453;   // 'STRM'
constexpr u32 kLock = 0x04;
constexpr u32 kFiles = 0x08, kFileCount = 0x0c, kRules = 0x10, kRuleCount = 0x14;
constexpr u32 kChannels = 0x18, kChannelCount = 0x1c, kRing = 0x20, kRingEnd = 0x24;
constexpr u32 kState = 0x28;         // 0 idle, 1 reading, 2 waiting for room
constexpr u32 kPriorityIdle = 0x2c, kPriorityBusy = 0x30, kLowWater = 0x34, kBelow = 0x38, kQueued = 0x3c;
constexpr u32 kOldest = 0x40, kParsed = 0x44, kWritten = 0x48;
constexpr u32 kFirst = 0x4c, kCurrent = 0x50, kLast = 0x54, kFree = 0x58;
constexpr u32 kPath = 0x5c, kFile = 0x160, kFilePos = 0x164, kOp = 0x168, kReadSize = 0x16c;
constexpr u32 kHeader = 0x170;
constexpr u32 kBufferSize = 0x2000;  // what one read asks for
constexpr u32 kFreed = 0xfffffffe, kWrap = 0xffffffff;
constexpr u32 kLengthMask = 0xffffff, kChannelMask = 0xff000000;
}

/* A file on the stream's queue: 0x128 bytes. */
namespace file
{
constexpr u32 kSize = 0x128;
constexpr u32 kId = 0x00, kState = 0x04, kPrevious = 0x08, kNext = 0x0c, kInMemory = 0x10, kName = 0x14;
constexpr u32 kData = 0x118, kLength = 0x11c, kEndId = 0x120, kRingPos = 0x124;
constexpr u32 kWaiting = 1, kReading = 2, kAtEnd = 3, kClosing = 4;
}

/* A channel of chunks: 16 bytes. */
namespace channel
{
constexpr u32 kSize = 0x10;
constexpr u32 kStream = 0x00, kNumber = 0x04, kBytes = 0x08, kFirstChunk = 0x0c;
}

/* The file library's slot, one per priority class: 104 bytes in the table at 0x9f4f60. */
constexpr u32 kFileSlots = 0x9f4f60, kFileSlotSize = 104;
constexpr u32 kFileFreeOps = 0x9f4f74, kSlotQueue = 0x1c, kSlotEvent = 0x54, kSlotSerial = 0x60;

/* Another thread's turn with the game, where the game's code offers it. */
void safepoint(nfs::App* app)
{
    app->safepoint();
}

/* 0x4cf1c0 on a stream's handle, as frontend::appwindow::streamCheck checks it, with what it hands out
 * given back: bad 0 when it is a stream, and then the stream and the handle. */
struct Checked
{
    u32 bad;
    u32 stream;
    u32 handle;
};

Checked checkStream(Arena& arena, u32 handle)
{
    if (handle == 0)
        return { 1, 0, 0 };
    const u32 s = arena.dword(handle);
    if (arena.dword(s) != stream::kMagic)
        return { 1, 0, 0 };
    return { 0, s, handle };
}

/* `length` bytes forward, as rep movsd and then rep movsb move them. */
void moveForward(Arena& arena, u32 to, u32 from, u32 length)
{
    const u32 dwords = length >> 2;
    for (u32 i = 0; i < dwords; ++i)
    {
        arena.setDword(to, arena.dword(from));
        to += 4;
        from += 4;
    }
    for (u32 i = 0; i < (length & 3); ++i)
        arena.setByte(to + i, arena.byte(from + i));
}

/* A chunk's length without the channel in its top byte. */
constexpr u32 lengthOf(u32 word)
{
    return word & stream::kLengthMask;
}

constexpr u32 fileSlot(u32 slot)
{
    return slot * kFileSlotSize;
}

/* A failed assertion of EA's: where it was, in the error record, and the message. */
void assertFailed(Arena& arena, u32 sourceFile, u32 function, u32 line, u32 format,
                  std::initializer_list<u32> words = {})
{
    arena.setDword(kErrorFile, sourceFile);
    arena.setDword(kErrorFunction, function);
    arena.setDword(kErrorLine, line);
    ea::error(arena.app(), format, arena::Words(words));
}

/* The lock of the message table, made the first time it is asked for. */
void messageLockMade(Arena& arena)
{
    const u32 lock = arena.dword(kMessageLock);
    if (lock == 0)
        arena.setDword(kMessageLock, u32(ea::newLock(arena.app())));
}

/* Whether the system's screen saver and its power-off timer are on, kept (kStickyKeys and
 * kFilterKeys hold them) to be turned back on when the window closes, and turned off meanwhile.
 * The port has neither: both are kept as off, and nothing is turned off or, later, on. */
void accessKeysOff(Arena& arena)
{
    arena.setDword(kStickyKeys, 0);
    arena.setDword(kFilterKeys, 0);
}

/* The mouse messages' buttons, as the game keeps them, and the place in the message: its window, its
 * keys (wParam) and its place (lParam). */
void pointerMessage(Arena& arena, u32 window, u32 keys, u32 place, u32 down)
{
    if (window != 0)
    {
        u32 buttons = 0;
        if (keys & 1)
            buttons = 1;
        if (keys & 2)
            buttons |= 2;
        if (keys & 0x10)
            buttons |= 4;
        frontend::appwindow::pointerMoved(arena.app(), place & 0xffff, (place >> 16) & 0xffff,
                                                              buttons, down);
    }
}

}

/* ---------------------------------------------------------------------------
 * The buffered stream
 * ------------------------------------------------------------------------- */

/* 0x4cf1c0: a handle to its stream, both handed out; nonzero when it is none. */
nfs::u32 frontend::appwindow::streamCheck(App* app, u32 handle, u32 streamOut, u32 handleOut)
{
    Arena arena(app);
    if (handle == 0)
        return 1;
    const u32 s = arena.dword(handle);
    if (arena.dword(s) != stream::kMagic)
        return 1;
    arena.setDword(handleOut, handle);
    arena.setDword(streamOut, s);
    return 0;
}

/* 0x4cf1f0: whether a place of the ring is between two others, the way round. */
nfs::u32 frontend::appwindow::ringBetween(App*, u32 from, u32 to, u32 place)
{
    if (from <= to)
        return place >= from && place < to ? 1 : 0;
    return place >= from || place < to ? 1 : 0;
}

/* 0x4cf220: bytes taken off what is queued; below the low water, more is asked for
 * sooner: the read in hand gets the busy priority. */
nfs::u32 frontend::appwindow::streamConsume(App* app, u32 s, u32 amount)
{
    Arena arena(app);
    enterLock(arena, arena.dword(s + stream::kLock));
    const u32 before = arena.dword(s + stream::kQueued);
    const u32 after = before - amount;
    const u32 lock = arena.dword(s + stream::kLock);
    arena.setDword(s + stream::kQueued, after);
    leaveLock(arena, lock);
    const u32 low = arena.dword(s + stream::kLowWater);
    if (s32(before) >= s32(low) && s32(after) < s32(low))
    {
        const u32 state = arena.dword(s + stream::kState);
        arena.setDword(s + stream::kBelow, 1);
        if (state == 1)
        {
            return fileOpPriority(app, arena.dword(s + stream::kOp),
                                                           arena.dword(s + stream::kPriorityBusy));
        }
    }
    return low;
}

/* 0x4cf280: a file record off the free list, its id's serial moved on; 0 when none. */
nfs::u32 frontend::appwindow::streamTakeFree(App* app, u32 s)
{
    Arena arena(app);
    constexpr u32 kSerial = 0x7f74b0, kSerialStep = 0x100;
    enterLock(arena, arena.dword(s + stream::kLock));
    const u32 taken = arena.dword(s + stream::kFree);
    if (taken != 0)
    {
        const u32 serial = arena.dword(kSerial) + kSerialStep;
        arena.setDword(s + stream::kFree, arena.dword(taken + file::kNext));
        arena.setDword(kSerial, serial);
        if (serial == 0)
            arena.setDword(kSerial, kSerialStep);
        arena.setDword(taken + file::kId, (arena.dword(taken + file::kId) & 0xff) | arena.dword(kSerial));
    }
    leaveLock(arena, arena.dword(s + stream::kLock));
    return taken;
}

/* 0x4cf2f0: a file record on the end of the queue. */
nfs::u32 frontend::appwindow::streamQueueFile(App* app, u32 s, u32 record)
{
    Arena arena(app);
    arena.setDword(record + file::kState, file::kWaiting);
    arena.setDword(record + file::kNext, 0);
    enterLock(arena, arena.dword(s + stream::kLock));
    const u32 last = arena.dword(s + stream::kLast);
    arena.setDword(record + file::kPrevious, last);
    if (last == 0)
    {
        arena.setDword(s + stream::kFirst, record);
        arena.setDword(s + stream::kCurrent, record);
    }
    else
    {
        arena.setDword(last + file::kNext, record);
    }
    arena.setDword(s + stream::kLast, record);
    return leaveLock(arena, arena.dword(s + stream::kLock));
}

/* 0x4cf340: the file record of an id, 0 when it has gone. */
nfs::u32 frontend::appwindow::streamFindFile(App* app, u32 s, u32 id)
{
    Arena arena(app);
    const u32 index = id & 0xff;
    if (s32(index) < s32(arena.dword(s + stream::kFileCount)))
    {
        const u32 record = index * file::kSize + arena.dword(s + stream::kFiles);
        if (id == arena.dword(record + file::kId) && arena.dword(record + file::kState) != 0)
            return record;
    }
    return 0;
}

/* 0x4cf380: a file record off the queue, onto the free list. */
nfs::u32 frontend::appwindow::streamUnlinkFile(App* app, u32 s, u32 record)
{
    Arena arena(app);
    const u32 first = arena.dword(s + stream::kFirst);
    if (record == first)
        arena.setDword(s + stream::kFirst, arena.dword(first + file::kNext));
    else
        arena.setDword(arena.dword(record + file::kPrevious) + file::kNext, arena.dword(record + file::kNext));
    const u32 last = arena.dword(s + stream::kLast);
    if (record == last)
        arena.setDword(s + stream::kLast, arena.dword(last + file::kPrevious));
    else
        arena.setDword(arena.dword(record + file::kNext) + file::kPrevious, arena.dword(record + file::kPrevious));
    const u32 current = arena.dword(s + stream::kCurrent);
    if (record == current)
    {
        const u32 next = arena.dword(current + file::kNext);
        arena.setDword(s + stream::kCurrent, next != 0 ? next : arena.dword(current + file::kPrevious));
    }
    arena.setDword(record + file::kState, 0);
    arena.setDword(record + file::kNext, arena.dword(s + stream::kFree));
    arena.setDword(s + stream::kFree, record);
    return s;
}

/* 0x4cf3f0: the channel a chunk's id goes to, by the rules (mask, value, channel); -2 none. */
nfs::u32 frontend::appwindow::streamClassify(App* app, u32 s, u32 chunk)
{
    Arena arena(app);
    constexpr u32 kRuleSize = 12;
    const u32 id = arena.dword(chunk);
    u32 i = 0;
    for (;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(arena.dword(s + stream::kRuleCount)))
            break;
        const u32 rule = arena.dword(s + stream::kRules) + i * kRuleSize;
        if ((arena.dword(rule) & id) == arena.dword(rule + 4))
        {
            return arena.dword(rule + 8);
        }
    }
    return 0xfffffffe;
}

/* 0x4cf440: the whole chunks read so far given to their channels; 1 when the current
 * file's last chunk has come. */
nfs::u32 frontend::appwindow::streamParse(App* app, u32 s)
{
    Arena arena(app);
    const u32 current = arena.dword(s + stream::kCurrent);
    for (;;)
    {
        safepoint(app);
        const u32 chunk = arena.dword(s + stream::kParsed);
        if (s32(arena.dword(s + stream::kWritten) - chunk) < 8)
            return 0;
        const u32 length = arena.dword(chunk + 4);
        if ((length & stream::kChannelMask) != 0)
            return 0;
        /* The port's: a length no chunk can have -- shorter than its own
         * header, which this loop would take for ever without moving on, or
         * longer than the ring, which would wait for ever for room -- ends the
         * file here, as a broken or cut file must. */
        if (length < 8 || length > arena.dword(s + stream::kRingEnd) - arena.dword(s + stream::kRing) - 8)
            return 1;
        if (chunk + length > arena.dword(s + stream::kWritten))
            return 0;
        const u32 number = streamClassify(app, s, chunk);
        bool closing;
        if (s32(number) < 0)
        {
            enterLock(arena, arena.dword(s + stream::kLock));
            closing = arena.dword(current + file::kState) == file::kClosing;
            if (!closing)
            {
                arena.setDword(chunk, stream::kFreed);
                arena.setDword(s + stream::kParsed, arena.dword(s + stream::kParsed) + length);
            }
        }
        else
        {
            arena.setDword(chunk + 4, arena.dword(chunk + 4) | (number << 24));
            enterLock(arena, arena.dword(s + stream::kLock));
            closing = arena.dword(current + file::kState) == file::kClosing;
            if (!closing)
            {
                const u32 record = (number << 4) - channel::kSize + arena.dword(s + stream::kChannels);
                const u32 bytes = arena.dword(record + channel::kBytes) + length;
                arena.setDword(record + channel::kBytes, bytes);
                if (length == bytes)
                    arena.setDword(record + channel::kFirstChunk, chunk);
                arena.setDword(s + stream::kParsed, arena.dword(s + stream::kParsed) + length);
                const u32 before = arena.dword(s + stream::kQueued);
                const u32 after = length + before;
                const u32 low = arena.dword(s + stream::kLowWater);
                arena.setDword(s + stream::kQueued, after);
                if (s32(before) < s32(low) && s32(after) >= s32(low))
                    arena.setDword(s + stream::kBelow, 0);
            }
        }
        leaveLock(arena, arena.dword(s + stream::kLock));
        if (closing)
            return 0;
        if (arena.dword(chunk) == arena.dword(current + file::kEndId))
            return 1;
    }
}

/* 0x4cf570: the file's open has ended: its handle kept, reading begins. */
nfs::u32 frontend::appwindow::streamFileOpened(App* app, u32 s)
{
    Arena arena(app);
    const u32 handle = eamisc::fileOpComplete(app, arena.dword(s + stream::kOp));
    arena.setDword(s + stream::kFile, handle);
    if (handle == 0)
        return handle;
    return streamReadMore(app, s, arena.dword(s + stream::kPriorityBusy));
}

/* 0x4cf5a0: the last file's close has ended: the next one opened. */
nfs::u32 frontend::appwindow::streamFileSwitched(App* app, u32 s)
{
    Arena arena(app);
    eamisc::fileOpComplete(app, arena.dword(s + stream::kOp));
    // edx is 1 (what the code loads for the call) and the callee keeps it.
    const u32 op = fileOpOpen(app, s + stream::kPath, 1,
                                                         arena.dword(s + stream::kPriorityBusy), s);
    arena.setDword(s + stream::kOp, op);
    if (op == 0)
        return op;
    return fileOpCallback(app, op, FileOpStage::Opened);
}

/* 0x4cf5e0: a read has ended, or a memory block was copied: the chunks parsed, and on
 * to more of this file or the next. */
nfs::u32 frontend::appwindow::streamFilled(App* app, u32 s)
{
    Arena arena(app);
    const u32 current = arena.dword(s + stream::kCurrent);
    u32 got, ended;
    if (arena.dword(current + file::kInMemory) == 1)
    {
        got = arena.dword(s + stream::kReadSize);
        ended = s32(arena.dword(s + stream::kFilePos) + got) >= s32(arena.dword(current + file::kLength)) ? 1 : 0;
    }
    else
    {
        got = eamisc::fileOpComplete(app, arena.dword(s + stream::kOp));
        // edx is s (what the code loads for the call, kept by the callee), ebx as it came: s too.
        ended = s32(got) < s32(arena.dword(s + stream::kReadSize)) ? 1 : s ^ s;  // ebx is the stream, as it came
    }
    const u32 position = arena.dword(s + stream::kFilePos) + got;
    const u32 written = arena.dword(s + stream::kWritten) + got;
    arena.setDword(s + stream::kFilePos, position);
    arena.setDword(s + stream::kWritten, written);
    // The game's code hands it the end in edx, which it keeps and the test below reads.
    const u32 finished = streamParse(app, s);
    if (arena.dword(current + file::kState) == file::kClosing)
        return streamNextFile(app, s, arena.dword(s + stream::kPriorityBusy));
    if (ended == 0 && finished == 0)
        return streamReadMore(app, s, arena.dword(s + stream::kPriorityBusy));
    enterLock(arena, arena.dword(s + stream::kLock));
    if (arena.dword(current + file::kState) != file::kClosing)
        arena.setDword(current + file::kState, file::kAtEnd);
    const u32 lock = arena.dword(s + stream::kLock);
    leaveLock(arena, lock);
    return streamNextFile(app, s, arena.dword(s + stream::kPriorityBusy));
}

/* 0x4cf6b0: on to the next file of the queue: from memory at once, from a file by an
 * open, after a close when another one is open. */
nfs::u32 frontend::appwindow::streamNextFile(App* app, u32 s, u32 priority)
{
    Arena arena(app);
    enterLock(arena, arena.dword(s + stream::kLock));
    const u32 current = arena.dword(s + stream::kCurrent);
    bool none;
    if (current == 0)
    {
        none = true;
    }
    else if (arena.dword(current + file::kState) == file::kWaiting)
    {
        none = false;
    }
    else
    {
        const u32 next = arena.dword(current + file::kNext);
        none = next == 0;
        if (!none)
            arena.setDword(s + stream::kCurrent, next);
    }
    u32 record = 0;
    if (none)
    {
        arena.setDword(s + stream::kState, 0);
    }
    else
    {
        record = arena.dword(s + stream::kCurrent);
        const u32 parsed = arena.dword(s + stream::kParsed);
        arena.setDword(record + file::kState, file::kReading);
        arena.setDword(record + file::kRingPos, parsed);
    }
    const u32 lock = arena.dword(s + stream::kLock);
    fe::leaveLock(arena, lock);
    if (none)
        return s;
    arena.setDword(s + stream::kWritten, arena.dword(s + stream::kParsed));
    if (arena.dword(record + file::kInMemory) == 1)
    {
        arena.setDword(s + stream::kFilePos, 0);
    }
    else
    {
        arena.setDword(s + stream::kFilePos, arena.dword(record + file::kLength));
        const u32 path = s + stream::kPath;
        const u32 name = record + file::kName;
        if (crt::strcmp(arena.app(), name, path) != 0)
        {
            arena.copyString(path, name);
            const u32 open = arena.dword(s + stream::kFile);
            u32 op;
            FileOpStage callback;
            if (open == 0)
            {
                op = fileOpOpen(app, path, 1, priority, s);
                callback = FileOpStage::Opened;
            }
            else
            {
                op = fileOpClose(app, open, priority, s);
                callback = FileOpStage::Switched;
            }
            arena.setDword(s + stream::kOp, op);
            if (op == 0)
                return op;
            return fileOpCallback(app, op, callback);
        }
    }
    return streamReadMore(app, s, priority);
}

/* 0x4cf810: the next read into the ring: records of files read through let go, the
 * ring wrapped when the end is too near, and 0x2000 bytes asked for or copied. */
nfs::u32 frontend::appwindow::streamReadMore(App* app, u32 s, u32 priority)
{
    Arena arena(app);
    // The oldest chunk past what has been freed.
    for (;;)
    {
        safepoint(app);
        const u32 oldest = arena.dword(s + stream::kOldest);
        if (arena.dword(s + stream::kParsed) == oldest)
            break;
        const u32 id = arena.dword(oldest);
        if (id == stream::kWrap)
            arena.setDword(s + stream::kOldest, arena.dword(s + stream::kRing));
        else if (id == stream::kFreed)
            arena.setDword(s + stream::kOldest, oldest + arena.dword(oldest + 4));
        else
            break;
    }
    enterLock(arena, arena.dword(s + stream::kLock));
    // The files whose chunks have all been read.
    for (;;)
    {
        safepoint(app);
        const u32 first = arena.dword(s + stream::kFirst);
        const u32 next = arena.dword(first + file::kNext);
        if (next == 0 || arena.dword(next + file::kState) == file::kWaiting)
            break;
        if (ringBetween(app, arena.dword(s + stream::kOldest), arena.dword(s + stream::kWritten),
                                                 arena.dword(next + file::kRingPos) - 1) != 0)
            break;
        streamUnlinkFile(app, s, first);
    }
    leaveLock(arena, arena.dword(s + stream::kLock));
    const u32 oldest = arena.dword(s + stream::kOldest);
    const u32 written = arena.dword(s + stream::kWritten);
    u32 room;
    if (oldest > written)
    {
        room = oldest - written - 1;
    }
    else
    {
        room = arena.dword(s + stream::kRingEnd) - written - 8;
        if (s32(room) < s32(stream::kBufferSize))
        {
            // Too near the end: what is unparsed goes to the start, if it fits.
            const u32 parsed = arena.dword(s + stream::kParsed);
            const u32 partial = written - parsed;
            const u32 ring = arena.dword(s + stream::kRing);
            if (s32(oldest - ring) < s32(partial + 1))
            {
                arena.setDword(s + stream::kState, 2);
                return s;
            }
            moveForward(arena, ring, parsed, partial);
            arena.setDword(parsed, stream::kWrap);
            arena.setDword(parsed + 4, 8);
            arena.setDword(s + stream::kParsed, arena.dword(s + stream::kRing));
            arena.setDword(s + stream::kWritten, arena.dword(s + stream::kRing) + partial);
            room = arena.dword(s + stream::kOldest) - arena.dword(s + stream::kWritten) - 1;
        }
    }
    if (s32(room) < s32(stream::kBufferSize))
    {
        arena.setDword(s + stream::kState, 2);
        return s;
    }
    const u32 current = arena.dword(s + stream::kCurrent);
    if (arena.dword(current + file::kInMemory) == 1)
    {
        const u32 length = arena.dword(current + file::kLength);
        if (s32(arena.dword(s + stream::kFilePos) + room) > s32(length))
            room = length - arena.dword(s + stream::kFilePos);
        arena.setDword(s + stream::kReadSize, room);
        const u32 size = arena.dword(s + stream::kReadSize);
        moveForward(arena, arena.dword(s + stream::kWritten), arena.dword(current + file::kData), size);
        arena.setDword(current + file::kData, arena.dword(current + file::kData) + arena.dword(s + stream::kReadSize));
        return streamFilled(app, s);
    }
    arena.setDword(s + stream::kReadSize, stream::kBufferSize);
    const u32 op = fileOpRead(app, arena.dword(s + stream::kFile),
                                                         arena.dword(s + stream::kFilePos), arena.dword(s + stream::kWritten),
                                                         arena.dword(s + stream::kReadSize), priority, s);
    arena.setDword(s + stream::kOp, op);
    if (op == 0)
        return op;
    return fileOpCallback(app, op, FileOpStage::Filled);
}

/* 0x4cfa40: the bytes a stream's record and tables take. */
nfs::u32 frontend::appwindow::streamHeaderSize(App* app, u32 fileCount, u32 ruleCount, u32 channelCount)
{
    Arena arena(app);
    constexpr u32 kRuleSize = 12;
    const u32 files = fileCount * file::kSize + stream::kHeader;
    const u32 channels = channelCount << 4;
    const u32 rules = ruleCount * kRuleSize;
    return rules + files + channels;
}

/* 0x4cfa80: a stream made in the memory given; its first channel, or 0 when it does
 * not fit or asks too much. */
nfs::u32 frontend::appwindow::streamCreate(App* app, u32 files, u32 rules, u32 channels, u32 s,
                                        u32 memory)
{
    Arena arena(app);
    constexpr u32 kRuleSize = 12, kLeastRing = 0x6000, kMostFiles = 0x100, kMostRules = 0x10;
    const u32 room = memory - streamHeaderSize(app, files, rules, channels);
    if (s32(room) < s32(kLeastRing))
        return 0;
    if (s32(files) < 2 || s32(files) > s32(kMostFiles))
        return 0;
    if (s32(rules) < 1 || s32(rules) > s32(kMostRules))
        return 0;
    if (s32(channels) < 1 || s32(rules) < s32(channels))
        return 0;

    arena.setDword(s, stream::kMagic);
    const u32 lock = u32(ea::newLock(app));
    arena.setDword(s + stream::kState, 0);
    arena.setDword(s + stream::kLock, lock);
    arena.setDword(s + stream::kFiles, s + stream::kHeader);
    arena.setDword(s + stream::kPriorityIdle, 0x96);
    arena.setDword(s + stream::kPriorityBusy, 0x32);
    arena.setDword(s + stream::kLowWater, 0);
    arena.setDword(s + stream::kBelow, 0);
    arena.setDword(s + stream::kQueued, 0);
    arena.setDword(s + stream::kRules, arena.dword(s + stream::kFiles) + files * file::kSize);
    arena.setDword(s + stream::kFirst, 0);
    arena.setDword(s + stream::kCurrent, 0);
    arena.setDword(s + stream::kLast, 0);
    arena.setDword(s + stream::kChannels, arena.dword(s + stream::kRules) + rules * kRuleSize);
    arena.setDword(s + stream::kChannelCount, channels);
    arena.setDword(s + stream::kFileCount, files);
    arena.setDword(s + stream::kRing, arena.dword(s + stream::kChannels) + (channels << 4));
    arena.setDword(s + stream::kRingEnd, memory + s);
    const u32 ring = arena.dword(s + stream::kRing);
    arena.setDword(s + stream::kOldest, ring);
    arena.setDword(s + stream::kParsed, ring);
    arena.setDword(s + stream::kWritten, ring);
    arena.setDword(s + stream::kFree, arena.dword(s + stream::kFiles));
    arena.setDword(s + stream::kRuleCount, rules);
    crt::memset(arena.app(), s + stream::kPath, 0, stream::kFile - stream::kPath);
    arena.setDword(s + stream::kFile, 0);

    // The file records, on the free list.
    u32 record = 0;
    for (u32 i = 0;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(files))
            break;
        record = arena.dword(s + stream::kFiles) + i * file::kSize;
        arena.setDword(record + file::kId, i);
        arena.setDword(record + file::kState, 0);
        arena.setDword(record + file::kNext, arena.dword(s + stream::kFiles) + (i + 1) * file::kSize);
    }
    arena.setDword(arena.dword(s + stream::kFiles) + (files - 1) * file::kSize + file::kNext, 0);
    for (u32 i = 0;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(rules))
            break;
        const u32 rule = arena.dword(s + stream::kRules) + i * kRuleSize;
        arena.setDword(rule, 0);
        arena.setDword(rule + 4, 0);
        arena.setDword(rule + 8, 1);
    }
    u32 last = 0;
    for (u32 i = 0;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(channels))
            break;
        last = arena.dword(s + stream::kChannels) + (i << 4);
        arena.setDword(last + channel::kStream, s);
        arena.setDword(last + channel::kBytes, 0);
        arena.setDword(last + channel::kNumber, i + 1);
    }
    return arena.dword(s + stream::kChannels);
}

/* 0x4cfca0: a rule of a stream that is not reading: mask, value, channel. */
nfs::u32 frontend::appwindow::streamSetRule(App* app, u32 handle, u32 number, u32 mask, u32 value,
                                         u32 target)
{
    Arena arena(app);
    constexpr u32 kRuleSize = 12;
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0 || s32(number) < 1)
        return checked.bad;
    const u32 s = checked.stream;
    const u32 rules = arena.dword(s + stream::kRuleCount);
    if (s32(number) > s32(rules))
        return s;
    u32 left = s;
    if (number == rules)
    {
        left = mask | value;
        if (left != 0)
            return left;
    }
    if (s32(target) < 1 && target != 0xffffffff && target != 0xfffffffe)
        return left;
    if (s32(target) > s32(arena.dword(s + stream::kChannelCount)))
        return s;
    if (arena.dword(s + stream::kState) != 0)
        return s;
    const u32 rule = arena.dword(s + stream::kRules) + (number - 1) * kRuleSize;
    arena.setDword(rule + 4, value);
    arena.setDword(rule + 8, target);
    arena.setDword(rule, mask);
    return rule;
}

/* 0x4cfd30: a stream closed: flushed, its read waited for, its lock and file gone. */
nfs::u32 frontend::appwindow::streamClose(App* app, u32 handle)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return checked.bad;
    streamFlush(app, handle);
    for (;;)
    {
        safepoint(app);
        if (arena.dword(checked.stream + stream::kState) != 1)
            break;
        if (ea::isThreadNow(app, 0))
        {
            port::stream::runDueTasks(app, 0);
        }
        ea::sleepFor(app, 0);
    }
    arena.setDword(checked.stream, 0);
    const u32 s = checked.stream;
    ea::lockFreed(app, arena.dword(s + stream::kLock));
    return fileCloseWait(app, arena.dword(checked.stream + stream::kFile), 0x64);
}

/* 0x4cfdd0: the low water mark: crossing it tells the read in hand. */
nfs::u32 frontend::appwindow::streamSetLowWater(App* app, u32 handle, u32 low)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return checked.bad;
    const u32 s = checked.stream;
    const u32 before = arena.dword(s + stream::kLowWater);
    arena.setDword(s + stream::kLowWater, low);
    const u32 queued = arena.dword(s + stream::kQueued);
    const u32 wasBelow = s32(queued) < s32(before) ? 1 : 0;
    const u32 isBelow = s32(queued) < s32(low) ? 1 : 0;
    if (wasBelow == isBelow)
        return queued;
    return streamSetBelow(app, handle, isBelow);
}

/* 0x4cfe30: whether the stream is below its low water; when it is, the read gets the
 * busy priority. */
nfs::u32 frontend::appwindow::streamSetBelow(App* app, u32 handle, u32 below)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return checked.bad;
    const u32 s = checked.stream;
    arena.setDword(s + stream::kBelow, below);
    if (below == 0 || arena.dword(s + stream::kState) != 1)
        return s;
    return fileOpPriority(app, arena.dword(s + stream::kOp),
                                                   arena.dword(s + stream::kPriorityBusy));
}

/* 0x4cfe70: a channel's handle, by its number from 1; 0 when there is none. */
nfs::u32 frontend::appwindow::streamChannel(App* app, u32 handle, u32 number)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return 0;
    const u32 s = checked.stream;
    if (s32(number) < 1 || s32(number) > s32(arena.dword(s + stream::kChannelCount)))
        return 0;
    const u32 channels = arena.dword(s + stream::kChannels);
    return (number << 4) - channel::kSize + channels;
}

/* 0x4cfef0: a file put on the queue; reading starts if it had stopped.  Its id, 0 when
 * there is no room. */
nfs::u32 frontend::appwindow::streamOpenFile(App* app, u32 handle, u32 name, u32 length, u32 endId)
{
    Arena arena(app);
    constexpr u32 kMostName = 0x103;
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return 0;
    const u32 s = checked.stream;
    const u32 record = streamTakeFree(app, s);
    if (record == 0)
        return 0;
    arena.setDword(record + file::kInMemory, 0);
    crt::strncpy(arena.app(), record + file::kName, name, kMostName);
    arena.setDword(record + file::kEndId, endId);
    arena.setDword(record + file::kLength, length);
    streamQueueFile(app, s, record);
    const u32 lock = arena.dword(s + stream::kLock);
    enterLock(arena, lock);
    const u32 state = arena.dword(s + stream::kState);
    if (state == 0)
        arena.setDword(s + stream::kState, 1);
    const u32 lockAgain = arena.dword(s + stream::kLock);
    leaveLock(arena, lockAgain);
    if (state == 0)
    {
        const u32 priority = arena.dword(s + stream::kBelow) != 0 ? arena.dword(s + stream::kPriorityBusy)
                                                                    : arena.dword(s + stream::kPriorityIdle);
        streamNextFile(app, s, priority);
    }
    return arena.dword(record + file::kId);
}

/* 0x4cffb0: a block of memory put on the queue; with no length given, it runs to the
 * chunk with the end id.  Its id, 0 when there is no room. */
nfs::u32 frontend::appwindow::streamOpenMemory(App* app, u32 handle, u32 data, u32 length, u32 endId)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return 0;
    const u32 s = checked.stream;
    const u32 record = streamTakeFree(app, s);
    if (record == 0)
        return 0;
    if (length == 0)
    {
        u32 chunk = data;
        for (;;)
        {
            safepoint(app);
            if (endId == arena.dword(chunk))
                break;
            const u32 size = arena.dword(chunk + 4);
            length += size;
            chunk += size;
        }
        length += arena.dword(chunk + 4);
    }
    arena.setDword(record + file::kInMemory, 1);
    arena.setDword(record + file::kData, data);
    arena.setDword(record + file::kLength, length);
    arena.setDword(record + file::kEndId, endId);
    streamQueueFile(app, s, record);
    const u32 lock = arena.dword(s + stream::kLock);
    enterLock(arena, lock);
    const u32 state = arena.dword(s + stream::kState);
    if (state == 0)
        arena.setDword(s + stream::kState, 1);
    leaveLock(arena, arena.dword(s + stream::kLock));
    if (state == 0)
        streamNextFile(app, s, 0);
    return arena.dword(record + file::kId);
}

/* 0x4d0060: a file of the queue closed: what it has in the ring taken back from every
 * channel, by freeing its chunks or marking them. */
nfs::u32 frontend::appwindow::streamCloseFile(App* app, u32 handle, u32 id)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return checked.bad;
    const u32 s = checked.stream;
    enterLock(arena, arena.dword(s + stream::kLock));
    const u32 record = streamFindFile(app, s, id);
    bool nothing;
    u32 from = 0, to = 0, oldest = 0;
    if (record == 0 || arena.dword(record + file::kState) == file::kClosing)
    {
        nothing = true;
    }
    else if (arena.dword(record + file::kState) == file::kWaiting)
    {
        streamUnlinkFile(app, s, record);
        nothing = true;
    }
    else
    {
        arena.setDword(record + file::kState, file::kClosing);
        oldest = arena.dword(s + stream::kOldest);
        from = record == arena.dword(s + stream::kFirst) ? oldest : arena.dword(record + file::kRingPos);
        const u32 next = arena.dword(record + file::kNext);
        to = next == 0 || arena.dword(next + file::kState) == file::kWaiting ? arena.dword(s + stream::kParsed)
                                                                             : arena.dword(next + file::kRingPos);
        nothing = false;
    }
    const u32 lock = arena.dword(s + stream::kLock);
    fe::leaveLock(arena, lock);
    if (nothing)
        return s;

    for (u32 index = 0;; ++index)
    {
        safepoint(app);
        if (s32(index) >= s32(arena.dword(s + stream::kChannelCount)))
            return s;
        const u32 reader = arena.dword(s + stream::kChannels) + (index << 4);
        if (s32(arena.dword(reader + channel::kBytes)) <= 0)
            continue;
        if (ringBetween(app, oldest, from, arena.dword(reader + channel::kFirstChunk)) != 0)
        {
            // The channel's reader is before these chunks: marked, for when it comes.
            const u32 mine = arena.dword(reader + channel::kNumber) << 24;
            u32 chunk = from;
            for (;;)
            {
                safepoint(app);
                if (chunk == to)
                    break;
                if (arena.dword(chunk) == stream::kWrap)
                {
                    chunk = arena.dword(s + stream::kRing);
                    continue;
                }
                const u32 length = lengthOf(arena.dword(chunk + 4));
                if ((arena.dword(chunk + 4) & stream::kChannelMask) == mine)
                {
                    enterLock(arena, arena.dword(s + stream::kLock));
                    arena.setDword(reader + channel::kBytes, arena.dword(reader + channel::kBytes) - length);
                    leaveLock(arena, arena.dword(s + stream::kLock));
                    streamConsume(app, s, length);
                    arena.setDword(chunk, stream::kFreed);
                    arena.setDword(chunk + 4, length);
                }
                chunk += length;
            }
        }
        else if (ringBetween(app, from, to, arena.dword(reader + channel::kFirstChunk)) != 0)
        {
            // Its reader is inside them: read on, past them.
            do
            {
                safepoint(app);
                const u32 chunk = streamNextChunk(app, reader);
                streamFreeChunk(app, reader, chunk);
                if (s32(arena.dword(reader + channel::kBytes)) <= 0)
                    break;
            } while (ringBetween(app, from, to, arena.dword(reader + channel::kFirstChunk)) != 0);
        }
    }
}

/* 0x4d0220: everything off a stream: its files closed, the channels emptied, the ring
 * marked free. */
nfs::u32 frontend::appwindow::streamFlush(App* app, u32 handle)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return checked.bad;
    u32 last = arena.dword(checked.stream + stream::kLast);
    if (last == 0)
        return 0;
    for (;;)
    {
        const u32 state = arena.dword(last + file::kState);
        if (state != file::kWaiting && state != file::kReading)
            break;
        streamCloseFile(app, handle, arena.dword(last + file::kId));
        safepoint(app);
        last = arena.dword(checked.stream + stream::kLast);
    }
    u32 current;
    for (;;)
    {
        safepoint(app);
        const u32 s = checked.stream;
        current = arena.dword(s + stream::kCurrent);
        const u32 first = arena.dword(s + stream::kFirst);
        if (first == current)
            break;
        streamUnlinkFile(app, s, first);
    }
    arena.setDword(current + file::kState, file::kClosing);
    const u32 s = checked.stream;
    for (u32 i = 0; s32(i) < s32(arena.dword(s + stream::kChannelCount)); ++i)
    {
        safepoint(app);
        arena.setDword(arena.dword(s + stream::kChannels) + (i << 4) + channel::kBytes, 0);
    }
    streamConsume(app, s, arena.dword(s + stream::kQueued));
    u32 chunk = arena.dword(checked.stream + stream::kOldest);
    for (;;)
    {
        safepoint(app);
        if (chunk == arena.dword(checked.stream + stream::kParsed))
            break;
        if (arena.dword(chunk) == stream::kWrap)
        {
            chunk = arena.dword(checked.stream + stream::kRing);
            continue;
        }
        const u32 length = lengthOf(arena.dword(chunk + 4));
        arena.setDword(chunk, stream::kFreed);
        arena.setDword(chunk + 4, length);
        chunk += length;
    }
    if (arena.dword(checked.stream + stream::kState) == 2)
        arena.setDword(checked.stream + stream::kState, 0);
    return chunk;
}

/* 0x4d0300: a channel's next chunk, its reader moved on past it; 0 when it has none. */
nfs::u32 frontend::appwindow::streamNextChunk(App* app, u32 handle)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return 0;
    const u32 reader = checked.handle;
    if (arena.dword(reader + channel::kBytes) == 0)
        return 0;
    const u32 chunk = arena.dword(reader + channel::kFirstChunk);
    const u32 length = lengthOf(arena.dword(chunk + 4));
    arena.setDword(chunk + 4, length);
    const u32 s = checked.stream;
    enterLock(arena, arena.dword(s + stream::kLock));
    const u32 bytes = arena.dword(reader + channel::kBytes) - length;
    arena.setDword(reader + channel::kBytes, bytes);
    leaveLock(arena, arena.dword(s + stream::kLock));
    if (s32(bytes) > 0)
    {
        const u32 mine = arena.dword(reader + channel::kNumber) << 24;
        u32 at = chunk + length;
        for (;;)
        {
            safepoint(app);
            if ((arena.dword(at + 4) & stream::kChannelMask) == mine)
                break;
            if (arena.dword(at) == stream::kWrap)
                at = arena.dword(s + stream::kRing);
            else
                at += lengthOf(arena.dword(at + 4));
        }
        arena.setDword(reader + channel::kFirstChunk, at);
    }
    return chunk;
}

/* 0x4d03c0: a chunk read and done with: if reading waited for room, on it goes. */
nfs::u32 frontend::appwindow::streamFreeChunk(App* app, u32 handle, u32 chunk)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return checked.bad;
    const u32 s = checked.stream;
    if (chunk < arena.dword(s + stream::kRing))
        return s;
    const u32 last = arena.dword(s + stream::kRingEnd) - 8;
    if (chunk > last)
        return last;
    if (arena.dword(chunk) == stream::kFreed)
        return last;
    arena.setDword(chunk, stream::kFreed);
    streamConsume(app, s, arena.dword(chunk + 4));
    enterLock(arena, arena.dword(s + stream::kLock));
    const u32 state = arena.dword(s + stream::kState);
    if (state == 2)
        arena.setDword(s + stream::kState, 1);
    leaveLock(arena, arena.dword(s + stream::kLock));
    if (state != 2)
        return s;
    const u32 priority = arena.dword(s + stream::kBelow) != 0 ? arena.dword(s + stream::kPriorityBusy)
                                                                : arena.dword(s + stream::kPriorityIdle);
    return streamReadMore(app, s, priority);
}

/* 0x4d0460: the bytes a channel has waiting. */
nfs::u32 frontend::appwindow::channelBytes(App* app, u32 handle)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return 0;
    return arena.dword(checked.handle + channel::kBytes);
}

/* 0x4d0490: the state of a channel's stream. */
nfs::u32 frontend::appwindow::channelState(App* app, u32 handle)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return 0;
    return arena.dword(checked.stream + stream::kState);
}

/* 0x4d04c0: whether a channel has come to its end: nothing waiting, nothing reading. */
nfs::u32 frontend::appwindow::channelDone(App* app, u32 handle)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return 0;
    return arena.dword(checked.stream + stream::kState) == 0
                   && arena.dword(checked.handle + channel::kBytes) == 0
               ? 1
               : 0;
}

/* 0x4d0500: how big a channel's stream's ring is. */
nfs::u32 frontend::appwindow::channelRingSize(App* app, u32 handle)
{
    Arena arena(app);
    const Checked checked = checkStream(arena, handle);
    if (checked.bad != 0)
        return 0;
    const u32 s = checked.stream;
    return arena.dword(s + stream::kRingEnd) - arena.dword(s + stream::kRing);
}

/* 0x495b60: the movie's next frame chunk from its channel; what is not one is thrown
 * away.  0 at the channel's end.  It lets other threads run at every try. */
nfs::u32 frontend::appwindow::movieNextFrame(App* app, u32 reader)
{
    Arena arena(app);
    constexpr u32 kFrameKey = 0x6d44414d, kFrameInter = 0x6544414d, kFrameBlack = 0x6b44414d;
    constexpr u32 kFramesTaken = 0x79f32c;
    for (;;)
    {
        app->unlockContext();
        SDL_Delay(0);
        app->lockContext();
        safepoint(app);
        const u32 chunk = streamNextChunk(app, reader);
        if (chunk != 0)
        {
            const u32 id = arena.dword(chunk);
            if (id == kFrameKey || id == kFrameInter || id == kFrameBlack)
            {
                arena.setDword(kFramesTaken, arena.dword(kFramesTaken) + 1);
                return chunk;
            }
            streamFreeChunk(app, reader, chunk);
        }
        if (channelDone(app, reader) != 0)
            return 0;
    }
}

/* ---------------------------------------------------------------------------
 * EA's file library
 * ------------------------------------------------------------------------- */

/* 0x4fb990: a file operation off the free list, set up; its slot's serial in its id. */
nfs::u32 frontend::appwindow::fileOpAllocate(App* app, u32 kind, u32 priorityIn, u32 target, u32 slot)
{
    Arena arena(app);
    constexpr u32 kSource = 0x54dcac, kFunction = 0x54dd10;
    if (arena.dword(kFileSlots) == 0)
    {
        assertFailed(arena, kSource, kFunction, 0xc5, 0x54dd20);
    }
    const u32 priority = priorityIn;
    if (s32(priority) < 0 || s32(priority) > 0xff)
    {
        assertFailed(arena, kSource, kFunction, 0xc8, 0x54dd64, { priority });
    }
    if (s32(slot) < 0 || slot > 0x1f)
    {
        assertFailed(arena, kSource, kFunction, 0xcb, 0x54dda0, { slot });
    }
    const u32 op = netlibrary::qpop(app, kFileFreeOps);
    const u32 record = arena.dword(kFileSlots) + fileSlot(slot);
    if (op == 0)
    {
        assertFailed(arena, kSource, kFunction, 0xd3, 0x54dddc);
        return 0;
    }
    if (arena.dword(record) == 0)
    {
        eamisc::fileDeviceStart(app, slot);
    }
    arena.setByte(op + 0x10, 0);
    arena.setDword(op + 0x14, 0);
    arena.setDword(op + 0x18, 0);
    arena.setDword(op + 0x20, 0);
    arena.setDword(op + 0x24, 0);
    arena.setDword(op + 0x28, 0);
    arena.setDword(op + 0x2c, 0);
    arena.setDword(op + 0x1c, target);
    arena.setByte(op + 0x11, std::uint8_t(priorityIn));
    const std::uint8_t flags = arena.byte(op + 0xc) & 0xf0;
    arena.setDword(op + 8, kind);
    arena.setByte(op + 0xc, flags);
    u32 token = 0;
    if (arena.dword(record) != 0)
        token = eamisc::fileLockEnter(app, record + kSlotQueue);
    arena.setDword(op + 4, (arena.dword(record + kSlotSerial) << 5) | slot);
    const u32 serial = (arena.dword(record + kSlotSerial) + 1) & 0xffffff;
    arena.setDword(record + kSlotSerial, serial);
    if (serial == 0)
        arena.setDword(record + kSlotSerial, 1);
    if (arena.dword(record) != 0)
    {
        eamisc::fileLockLeave(app, record + kSlotQueue, token);
    }
    return op;
}

/* 0x4fbb60: an operation on its slot's queue, the slot's thread told; its id. */
nfs::u32 frontend::appwindow::fileOpQueue(App* app, u32 op)
{
    Arena arena(app);
    const u32 record = arena.dword(kFileSlots) + fileSlot(arena.dword(op + 4) & 0x1f);
    if (record == 0)
        assertFailed(arena, 0x54dcac, 0x54de10, 0xfb, 0x54de20);
    netlibrary::qinsert(app, record + kSlotQueue, op);
    ea::eventSet(app, arena.dword(record + kSlotEvent));
    return arena.dword(op + 4);
}

/* 0x4fbbe0: an operation's file name, a copy of it in memory of its own. */
nfs::u32 frontend::appwindow::fileOpSetName(App* app, u32 op, u32 nameIn)
{
    Arena arena(app);
    constexpr u32 kNoName = 0x54de60;
    const u32 name = nameIn != 0 ? nameIn : kNoName;
    const u32 size = arena.length(name) + 1;
    u32 bytes = size;  // rounded up to whole pages by the allocation
    arena.setByte(op + 0xc, arena.byte(op + 0xc) | 1);
    const u32 copy = ea::host::allocatePages(app, bytes);
    arena.setDword(op + 0x2c, copy);
    ea::moveMemory(app, copy, name, size);
    return name + size;  // eax past the bytes, as the memmove leaves it
}

/* What fileOpCallback is handed (only the stream's code hands it one): the
 * stream's three -- its file opened, the last one closed, a read done -- each called on the target in ebx,
 * which is all they read.  None: nothing called, eax left as the call hands it, the id. */
nfs::u32 frontend::appwindow::fileOpEnded(App* app, FileOpStage callback, u32 id, u32 status, u32 target)
{
    NFS2_USE(status);
    switch (callback)
    {
    case FileOpStage::Opened: return streamFileOpened(app, target);
    case FileOpStage::Switched: return streamFileSwitched(app, target);
    case FileOpStage::Filled: return streamFilled(app, target);
    case FileOpStage::None: break;
    }
    return id;
}

/* 0x4fc8e0: what is to be called when an operation ends; at once when it has. */
nfs::u32 frontend::appwindow::fileOpCallback(App* app, u32 id, FileOpStage callback)
{
    Arena arena(app);
    const u32 record = arena.dword(kFileSlots) + fileSlot(id & 0x1f);
    const u32 token = arena.dword(record) != 0 ? eamisc::fileLockEnter(app, record + kSlotQueue) : 0;
    // Where the operation is: under way, queued or finished (fileOpFind always says).
    u32 pending = 0;
    const u32 op = eamisc::host::fileOpFind(app, record, id, &pending);
    u32 left = op;  // what the last call gave back
    if (op == 0)
    {
        assertFailed(arena, 0x54dcac, 0x54df38, 0x4a6, 0x54df48);
    }
    else
    {
        arena.setByte(op + 0xc, arena.byte(op + 0xc) | 4);
        if (pending != 0)
        {
            arena.setDword(op + 0x20, u32(callback));
        }
        else
        {
            arena.setDword(op + 0x20, pending);
            arena.setByte(op + 0xc, arena.byte(op + 0xc) | 8);
            const u32 priority = u32(s32(arena.dword(op + 0xd)) >> 24);
            left = fileOpEnded(app, callback, arena.dword(op + 4), priority, arena.dword(op + 0x1c));
        }
    }
    if (arena.dword(record) != 0)
        return eamisc::fileLockLeave(app, record + kSlotQueue, token);
    return left;
}

/* 0x4fc9b0: an operation still queued given another priority. */
nfs::u32 frontend::appwindow::fileOpPriority(App* app, u32 id, u32 priority)
{
    Arena arena(app);
    const u32 slots = arena.dword(kFileSlots);
    const u32 record = fileSlot(id & 0x1f) + slots;
    if (record == 0)
        return 0;
    // The priority the game's code hands it in ecx is read neither by it nor by the test (0x4fb820).
    const u32 op = netlibrary::qfetch(app, record + kSlotQueue, &eashapes::keyMatches, id);
    if (op == 0)
        return 0;
    arena.setByte(op + 0x11, std::uint8_t(priority));
    return fileOpQueue(app, op);
}

/* 0x4fca60: an operation to open a file. */
nfs::u32 frontend::appwindow::fileOpOpen(App* app, u32 name, u32 mode, u32 priority, u32 target)
{
    Arena arena(app);
    // 0x4fce50 keeps every register but eax: the priority and the target are still in edx and ebx.
    const u32 slot = fileSlotOfName(app, name);
    const u32 op = fileOpAllocate(app, 0, priority, target, slot);
    fileOpSetName(app, op, name);
    arena.setDword(op + 0x24, mode);
    return fileOpQueue(app, op);
}

/* 0x4fca90: an operation to close a file. */
nfs::u32 frontend::appwindow::fileOpClose(App* app, u32 handle, u32 priority, u32 target)
{
    Arena arena(app);
    const u32 slot = fileLockOf(app, handle);
    const u32 op = fileOpAllocate(app, 1, priority, target, slot);
    arena.setDword(op + 0x18, handle);
    return fileOpQueue(app, op);
}

/* 0x4fcab0: an operation to read a file. */
nfs::u32 frontend::appwindow::fileOpRead(App* app, u32 handle, u32 offset, u32 buffer, u32 size,
                                      u32 priority, u32 target)
{
    Arena arena(app);
    // The game's code hands it the priority and the target in edx and ebx too, which it keeps there for the
    // next call.
    const u32 slot = fileLockOf(app, handle);
    const u32 op = fileOpAllocate(app, 2, priority, target, slot);
    arena.setDword(op + 0x18, handle);
    arena.setDword(op + 0x24, offset);
    arena.setDword(op + 0x2c, buffer);
    arena.setDword(op + 0x28, size);
    return fileOpQueue(app, op);
}

/* 0x4fce50: the slot of a file's name: 0 when it has a '|', else by its drive. */
nfs::u32 frontend::appwindow::fileSlotOfName(App* app, u32 name)
{
    Arena arena(app);
    for (u32 at = name;; ++at)
    {
        safepoint(app);
        const std::uint8_t c = arena.byte(at);
        if (c == '|')
            return 0;
        if (c == 0)
            break;
    }
    return u32(ea::driveNumberOf(app, name));
}

/* 0x4fd060: a file closed and waited for. */
nfs::u32 frontend::appwindow::fileCloseWait(App* app, u32 handle, u32 priority)
{
    Arena arena(app);
    const u32 op = fileOpClose(app, handle, priority, 0);
    if (op == 0)
        return 0;
    // The operation in eax as the close leaves it; then in edx, which 0x4fc780 keeps.
    eamisc::fileOpWait(app, op);
    return eamisc::fileOpComplete(app, op);
}

/* 0x4e4230: a file's size, 0 when the handle is not of an open one or it keeps no
 * system handle; the file pointer put where asked.  Under the table's own lock. */
nfs::u32 frontend::appwindow::fileSizeAndSeek(App* app, u32 handle, u32 offset)
{
    Arena arena(app);
    constexpr u32 kTable = 0x5645a0, kCount = 0x56459c, kLocks = 0x9ef760;
    const u32 index = ~handle;
    const u32 table = arena.dword(kTable);
    if (table == 0 || s32(index) < 0 || s32(index) >= s32(arena.dword(kCount)))
        return 0;
    const u32 place = index << 5;
    if (arena.byte(table + place) == 0)
        return 0;
    const u32 lockIndex = arena.byte(table + place + 1);
    enterLock(arena, arena.dword(lockIndex * 4 + kLocks));
    const u32 entry = arena.dword(kTable) + place;
    u32 size = 0;
    if (arena.dword(entry + 0x14) == 0)
    {
        size = os::files::truncate(app, arena.dword(entry + 4)) ? 1 : 0;
        const u32 moved = os::files::seek(app, arena.dword(arena.dword(kTable) + place + 4), s32(offset),
                                          os::files::From::start)
                              .value_or(0xffffffff);
        arena.setDword(arena.dword(kTable) + place + 0x18, moved);
    }
    leaveLock(arena, arena.dword(lockIndex * 4 + kLocks));
    return size;
}

/* 0x4e4320: which lock of the table an open file's handle has; 0 when none. */
nfs::u32 frontend::appwindow::fileLockOf(App* app, u32 handle)
{
    Arena arena(app);
    const u32 index = ~handle;
    if (arena.dword(0x5645a0) == 0 || s32(index) < 0 || s32(index) >= s32(arena.dword(0x56459c)))
        return 0;
    const u32 entry = arena.dword(0x5645a0) + (index << 5);
    if (arena.byte(entry) == 0)
        return 0;
    return arena.byte(entry + 1);
}

/* ---------------------------------------------------------------------------
 * The window's messages
 * ------------------------------------------------------------------------- */

/* 0x4cc650: two handler rows, by their message: for qsort and bsearch. */
nfs::u32 frontend::appwindow::compareHandlers(App* app, u32 leftRow, u32 rightRow)
{
    Arena arena(app);
    const u32 right = arena.dword(rightRow);
    const u32 left = arena.dword(leftRow);
    return left - right;
}

/* 0x4cc660: a message's handler, 0 when it has none. */
nfs::u32 frontend::appwindow::handlerOf(App* app, u32 message)
{
    Arena arena(app);
    // The key crt::bsearch takes by arena address.
    const arena::Locals keyRecord(app, 4);
    const u32 frame = keyRecord.address();
    messageLockMade(arena);
    const u32 lock = arena.dword(kMessageLock);
    enterLock(arena, lock);
    arena.setDword(frame, message);
    const u32 row = crt::bsearch(app, frame, kHandlers, arena.dword(kHandlerCount), 8u, &frontend::appwindow::compareHandlers);
    const u32 handler = row != 0 ? arena.dword(row + 4) : 0;
    leaveLock(arena, arena.dword(kMessageLock));
    return handler;
}

/* 0x4cc6d0: a message's handler set, changed, or taken away with 0; the rows stay
 * sorted.  1 when done, 0 when the table is full or it had none to take away. */
nfs::u32 frontend::appwindow::handlerSet(App* app, u32 message, WindowHandler handlerKind)
{
    const u32 handler = u32(handlerKind);
    Arena arena(app);
    constexpr u32 kMostHandlers = 0x80, kPastEnd = 0x7fffffff;
    // The key crt::bsearch takes by arena address.
    const arena::Locals keyRecord(app, 4);
    const u32 frame = keyRecord.address();
    messageLockMade(arena);
    const u32 lock = arena.dword(kMessageLock);
    enterLock(arena, lock);
    arena.setDword(frame, message);
    const u32 row = crt::bsearch(app, frame, kHandlers, arena.dword(kHandlerCount), 8u, &frontend::appwindow::compareHandlers);
    u32 done = 0;
    if (row != 0)
    {
        if (handler == 0)
        {
            const u32 count = arena.dword(kHandlerCount);
            arena.setDword(row, kPastEnd);
            crt::qsort(arena.app(), kHandlers, count, 8, &frontend::appwindow::compareHandlers);
            arena.setDword(kHandlerCount, arena.dword(kHandlerCount) - 1);
        }
        else
        {
            arena.setDword(row + 4, handler);
        }
        done = 1;
    }
    else if (handler != 0)
    {
        const u32 count = arena.dword(kHandlerCount);
        if (count < kMostHandlers)
        {
            done = 1;
            arena.setDword(count * 8 + kHandlers, message);
            arena.setDword(count * 8 + kHandlers + 4, handler);
            arena.setDword(kHandlerCount, count + 1);
            crt::qsort(arena.app(), kHandlers, count + 1, 8, &frontend::appwindow::compareHandlers);
        }
    }
    const u32 lockAgain = arena.dword(kMessageLock);
    leaveLock(arena, lockAgain);
    return done;
}

/* 0x4cc7c0: a message to the game's window, sent or posted; 1 when it went. */
nfs::u32 frontend::appwindow::postMessage(App* app, u32 message, u32 lParam, u32 wParam, u32 send)
{
    Arena arena(app);
    const u32 hwnd = arena.dword(kHwnd);
    if (hwnd == 0)
        return 0;
    /* Sent, the message would be handled before this returns: the port has no sending, so a
     * message to send is dropped -- the window's procedure never sees it -- and said to have gone. */
    if (send == 0)
        os::window::post(hwnd, message, wParam, lParam);
    return 1;
}

/* 0x4cc860: who is told when the window gets or loses the focus. */
nfs::u32 frontend::appwindow::setFocusCallback(App* app, u32 callback)
{
    Arena arena(app);
    arena.setDword(kFocusCallback, callback);
    return callback;
}

/* 0x4cc870: the system task that leaves the game when there is no window. */
nfs::u32 frontend::appwindow::noWindowTask(App* app)
{
    eadisplay::bitmapDrawToScreen(app);
    port::stream::unscheduleTask(app, port::stream::SystemTask::NoWindow);
    ealibrary::exitGameNow(app);
    return 0;
}

/* 0x4cc890: the system's cursor put at a place of the window.  The port has no system cursor --
 * the game's own pointer is all there is -- so nothing is moved; 0, as the cursor set after it
 * answers. */
nfs::u32 frontend::appwindow::movePointer(App* app, u32 window, u32 x, u32 y)
{
    NFS2_USE(app);
    NFS2_USE(window);
    NFS2_USE(x);
    NFS2_USE(y);
    return 0;
}

namespace
{

/* The keys the phone's keyboard gave while the game's queue was full, oldest first: it holds 31, and a word
 * corrected or a text pasted comes all at once, where the original's keys came one by one.  Under the
 * queue's lock. */
struct WaitingKey { u32 key, scan, flags; };
std::deque<WaitingKey> s_waitingKeys;
constexpr std::size_t kMostWaiting = 512;

bool queueFull(const Arena& arena)
{
    return (arena.dword(kKeyTail) + 1) % arena.dword(kKeyRoom) == arena.dword(kKeyHead);
}

}  // namespace

/* The port's own: the keys waiting put on the queue as it has room, by who takes a key off it (glue::nextKey),
 * the queue's lock held. */
void frontend::appwindow::waitingKeysQueued(App* app)
{
    Arena arena(app);
    while (!s_waitingKeys.empty() && !queueFull(arena))
    {
        const WaitingKey next = s_waitingKeys.front();
        s_waitingKeys.pop_front();
        const u32 tail = arena.dword(kKeyTail);
        arena.setByte(tail * 4 + kKeyQueue + 1, std::uint8_t(next.scan));
        arena.setByte(tail * 4 + kKeyQueue, std::uint8_t(next.flags));
        arena.setWord(tail * 4 + kKeyQueue + 2, std::uint16_t(next.key));
        arena.setDword(kKeyTail, (tail + 1) % arena.dword(kKeyRoom));
    }
}

/* 0x4cc8e0: a key on the queue, the oldest dropped when it is full -- but what the phone's keyboard types,
 * which waits for room. */
nfs::u32 frontend::appwindow::pushKey(App* app, u32 key, u32 scan, u32 flags)
{
    Arena arena(app);
    if (os::window::phoneKeyboardUp())
    {
        const u32 keysLock = arena.dword(kKeyLock);
        enterLock(arena, keysLock);
        const bool waits = (!s_waitingKeys.empty() || queueFull(arena)) && s_waitingKeys.size() < kMostWaiting;
        if (waits)
            s_waitingKeys.push_back({ key, scan, flags });
        fe::leaveLock(arena, keysLock);
        if (waits)
            return 0;  // nobody reads the answer
    }
    const u32 tail = arena.dword(kKeyTail);
    const u32 extended = (flags & 0xffff00ffu) | ((scan & 0xff) << 8);
    const u32 lock = arena.dword(kKeyLock);
    enterLock(arena, lock);
    arena.setByte(tail * 4 + kKeyQueue + 1, std::uint8_t(extended >> 8));
    arena.setByte(tail * 4 + kKeyQueue, std::uint8_t(extended));
    const u32 room = arena.dword(kKeyRoom);
    std::int64_t next = s32(arena.dword(kKeyTail) + 1);
    u32 quotient = u32(next / s32(room));
    arena.setDword(kKeyTail, u32(next % s32(room)));
    u32 left = arena.dword(kKeyHead);
    const u32 newTail = arena.dword(kKeyTail);
    arena.setWord(tail * 4 + kKeyQueue + 2, std::uint16_t(key));
    if (left == newTail)
    {
        next = s32(arena.dword(kKeyHead) + 1);
        quotient = u32(next / s32(room));
        left = u32(next % s32(room));
        arena.setDword(kKeyHead, left);
    }
    const u32 lockAgain = arena.dword(kKeyLock);
    fe::leaveLock(arena, lockAgain);
    return quotient;
}

/* 0x4ccaa0: the key code of the arrows and the function keys, from a key-down message's
 * virtual key; 0 for anything else.  The game's code's jumps are one table. */
nfs::u32 frontend::appwindow::keyOfMessage(App*, u32 message, u32 virtualKey)
{
    constexpr u32 kKeyDown = 0x100, kSystemKeyDown = 0x104;
    if (message != kSystemKeyDown && message != kKeyDown)
        return 0;
    switch (virtualKey)
    {
    case 0x21: case 0x69: return 0x4900;          // page up
    case 0x22: case 0x63: return 0x5100;          // page down
    case 0x23: case 0x61: return 0x4f00;          // end
    case 0x24: case 0x67: return 0x4700;          // home
    case 0x25: case 0x64: return 0x4b00;          // left
    case 0x26: case 0x68: return 0x4800;          // up
    case 0x27: case 0x66: return 0x4d00;          // right
    case 0x28: case 0x62: return 0x5000;          // down
    case 0x2d: case 0x60: return 0x5200;          // insert
    case 0x2e: return 0x5300;                     // delete
    case 0x65: return 0x4c00;                     // the keypad's middle
    case 0x70: return 0x3b00;                     // F1..F12
    case 0x71: return 0x3c00;
    case 0x72: return 0x3d00;
    case 0x73: return 0x3e00;
    case 0x74: return 0x3f00;
    case 0x75: return 0x4000;
    case 0x76: return 0x4100;
    case 0x77: return 0x4200;
    case 0x78: return 0x4300;
    case 0x79: return 0x4400;
    case 0x7a: return 0x8700;
    case 0x7b: return 0x8800;
    default: return 0;
    }
}

/* 0x4ccc70: the low-level keyboard hook: Alt+Tab, Alt+Esc, Ctrl+Esc and the Windows
 * keys told to the game instead of the system.  The port sets no system hook (onSetFocus,
 * hookOn), so nothing calls it. */
nfs::u32 frontend::appwindow::keyboardHook(App* app, u32 code, u32 wParam, u32 lParam)
{
    Arena arena(app);
    constexpr u32 kVkTab = 9, kVkEscape = 0x1b, kVkControl = 0x11;
    u32 swallowed = 0;
    if (code == 0 && arena.dword(kActive) != 0)
    {
        if (arena.dword(kHookAlt) != 0 && (std::uint8_t(lParam >> 24) & 0x20) != 0)
        {
            if (wParam == kVkTab)
            {
                arena.setDword(0x559448, 1);
                swallowed = 1;
            }
            else if (wParam == kVkEscape)
            {
                swallowed = 1;
            }
        }
        else
        {
            if (os::window::keyDown(kVkControl))
            {
                if (wParam == kVkEscape)
                    swallowed = 1;
            }
            else if (wParam == 0x5b || wParam == 0x5c || wParam == 0x5d || wParam == 0x2c)
            {
                swallowed = 1;
            }
        }
        // The game's callback for a key swallowed (what hookOn was given) is 0 from its one caller (gamesession): none is
        // told.
    }
    if (swallowed != 0)
        return 1;
    // The next hook's answer: the port has no other hook, so 0.
    return 0;
}

namespace
{

/* Who is told of the focus (kFocusCallback is not 0 when the sound driver is up, eax 1 or 0): the sound
 * driver's audiofocushandler, called as C++. */
void focusTold(Arena& arena, u32 focus)
{
    ea::audioFocusSet(arena.app(), focus);
}

/* The display's change: one more counted (the game's data has a hook for it, set from the start, which
 * nothing writes), called as C++. */
void displayChanged(Arena& arena)
{
    frontend::eamisc::ddrawNoteChange(arena.app());
}

}  // namespace

/* 0x4ccd60: the window has the focus: hook and callback. */
nfs::u32 frontend::appwindow::onSetFocus(App* app, u32 window, u32 hwnd, u32, u32, u32, u32*)
{
    Arena arena(app);
    if (window != 0)
    {
        if (hwnd == arena.dword(kHwnd))
        {
            const u32 wanted = arena.dword(kHookWanted);
            arena.setDword(kActive, 1);
            /* The keyboard hook (keyboardHook, 0x4ccc70) set: the port has no system hook to set -- Alt+Tab
             * and the Windows keys never reach a system -- so its handle stays 0. */
            if (wanted != 0 && arena.dword(kHookHandle) == 0)
                arena.setDword(kHookHandle, 0);
            if (arena.dword(kFocusCallback) != 0)
                focusTold(arena, 1);
        }
    }
    return 0;
}

/* 0x4ccdd0: the window has lost the focus: the hook off, the keys let go. */
nfs::u32 frontend::appwindow::onKillFocus(App* app, u32, u32 hwnd, u32, u32, u32, u32*)
{
    Arena arena(app);
    if (hwnd == arena.dword(kHwnd))
    {
        arena.setDword(kActive, 0);
        // The keyboard hook taken off: the port sets none (onSetFocus), its handle is 0.
        if (arena.dword(kFocusCallback) != 0)
            focusTold(arena, 0);
        // The system's cursor shown again: the port has none, the game's own pointer is all there is.
        ea::clearBytes(arena.app(), kKeysDown, 0x80);
    }
    return 0;
}

/* 0x4cce40: WM_CLOSE: PostQuitMessage(0), the window's thread told to stop. */
nfs::u32 frontend::appwindow::onClose(App*, u32 window, u32, u32, u32, u32, u32*)
{
    if (window != 0)
        os::window::quit();
    return 1;
}

/* 0x4cce60: the game's own message to close the window: the thread does it. */
nfs::u32 frontend::appwindow::onQuitAsked(App* app, u32 window, u32, u32, u32, u32, u32*)
{
    Arena arena(app);
    if (window != 0)
        arena.setDword(kQuitAsked, 1);
    return 1;
}

/* 0x4cce80: a message said to be handled, and no more. */
nfs::u32 frontend::appwindow::onDestroy(App*, u32, u32, u32, u32, u32, u32*)
{
    return 0;
}

/* 0x4cce90: WM_SYSCOMMAND: closing, sizing and the screen saver are nobody's in a
 * fullscreen window. */
nfs::u32 frontend::appwindow::onSysCommand(App* app, u32 window, u32, u32, u32 wParam, u32, u32*)
{
    Arena arena(app);
    const u32 command = wParam;
    if (command == 0xf060 || command == 0xf020 || command == 0xf030 || command == 0xf120)
        return 0;
    return arena.byte(window + kWindowFullscreen);
}

/* 0x4cced0: WM_SETTINGCHANGE: in fullscreen, they are turned off again. */
nfs::u32 frontend::appwindow::onSettingChange(App* app, u32 window, u32, u32, u32, u32, u32* result)
{
    Arena arena(app);
    if (window != 0 && arena.byte(window + kWindowFullscreen) != 0)
        accessKeysOff(arena);
    *result = 0;
    return 0;
}

/* 0x4ccf50: the window was moved or sized: its place kept, the resize told. */
nfs::u32 frontend::appwindow::onMoved(App* app, u32 window, u32 hwnd, u32, u32, u32, u32*)
{
    Arena arena(app);
    if (window != 0 && arena.byte(window + kWindowFullscreen) == 0)
    {
        const os::window::Area client = os::window::clientArea(arena.dword(window + kWindowHandle));
        arena.setDword(window + kWindowX, u32(client.left));
        arena.setDword(window + kWindowY, u32(client.top));
        displayChanged(arena);
    }
    return 0;
}

/* 0x4ccfc0: WM_CHAR: the character on the key queue, as many times as it repeats. */
nfs::u32 frontend::appwindow::onChar(App* app, u32 window, u32, u32, u32 wParam, u32 lParam, u32*)
{
    Arena arena(app);
    const u32 character = wParam, flags = lParam;
    if (window != 0)
    {
        s32 count = s32(flags & 0xffff);
        const s32 room = s32(arena.dword(kKeyRoom));
        if (count > room)
            count = room;
        for (--count; count != -1; --count)
        {
            safepoint(app);
            pushKey(app, character, (flags >> 16) & 0x7f, (flags >> 24) & 1);
        }
    }
    return 1;
}

/* 0x4cd020: WM_KEYDOWN: the key down in the table, and on the queue when it is one
 * the game asks for by scan code or an arrow or function key. */
nfs::u32 frontend::appwindow::onKeyDown(App* app, u32 window, u32, u32 message, u32 wParam, u32 lParam,
                                     u32*)
{
    Arena arena(app);
    const u32 virtualKey = wParam, flags = lParam;
    if (window == 0)
        return 1;
    s32 count = s32(flags & 0xffff);
    const s32 room = s32(arena.dword(kKeyRoom));
    if (count > room)
        count = room;
    arena.setDword(kLastScan, (flags >> 16) & 0x7f);
    const u32 table = arena.dword(kScanTable);
    if (table != 0)
        arena.setDword(kLastScan, arena.byte(table + arena.dword(kLastScan)));
    arena.setByte(arena.dword(kLastScan) + kKeysDown, 1);
    u32 key = 0;
    if (arena.dword(kWantRaw) == 0)
    {
        key = keyOfMessage(app, message, virtualKey);
        if (key == 0)
            return 0;
    }
    for (--count; count != -1; --count)
    {
        safepoint(app);
        pushKey(app, key, arena.dword(kLastScan), (flags >> 24) & 1);
    }
    return 1;
}

/* 0x4cd0e0: WM_KEYUP: the key up in the table; the two shifts go together. */
nfs::u32 frontend::appwindow::onKeyUp(App* app, u32 window, u32, u32, u32, u32 lParam, u32*)
{
    Arena arena(app);
    if (window != 0)
    {
        u32 scan = (lParam >> 16) & 0x7f;
        const u32 table = arena.dword(kScanTable);
        if (table != 0)
        {
            scan = arena.byte(table + scan);
        }
        if (scan == 0x2a || scan == 0x36)
        {
            arena.setByte(kKeysDown + 0x2a, 0);
            arena.setByte(kKeysDown + 0x36, 0);
        }
        else
        {
            arena.setByte(scan + kKeysDown, 0);
        }
    }
    return 0;
}

/* 0x4cd130: a mouse button pressed. */
nfs::u32 frontend::appwindow::onMouseDown(App* app, u32 window, u32, u32, u32 wParam, u32 lParam,
                                       u32*)
{
    Arena arena(app);
    pointerMessage(arena, window, wParam, lParam, 1);
    return 0;
}

/* 0x4cd190: a mouse button let go, or the mouse moved. */
nfs::u32 frontend::appwindow::onMouseUp(App* app, u32 window, u32, u32, u32 wParam, u32 lParam, u32*)
{
    Arena arena(app);
    pointerMessage(arena, window, wParam, lParam, 0);
    return 0;
}

/* 0x4cd1f0: WM_PAINT: painted with nothing, under the graphics' lock.  The port never asks its
 * window to be painted, and its window is always in front: the system's painting is nothing. */
nfs::u32 frontend::appwindow::onPaint(App* app, u32 window, u32 hwnd, u32, u32, u32, u32* result)
{
    Arena arena(app);
    NFS2_USE(hwnd);
    if (window != 0 && arena.dword(window + kWindowHandle) != 0)
    {
        enterLock(arena, arena.dword(kGraphicsLock));
        const u32 lock = arena.dword(kGraphicsLock);
        leaveLock(arena, lock);
        if (arena.byte(window + kWindowFullscreen) == 0)
            displayChanged(arena);
        *result = 1;
    }
    return 1;
}

/* 0x4cd2a0: WM_ERASEBKGND of the fullscreen window: said to be done. */
nfs::u32 frontend::appwindow::onEraseBackground(App* app, u32 window, u32 hwnd, u32, u32, u32, u32*)
{
    Arena arena(app);
    if (window != 0)
    {
        if (hwnd == arena.dword(window + kWindowHandle) && arena.byte(window + kWindowFullscreen) != 0)
            return 1;
    }
    return 0;
}

/* 0x4cd2d0: the window's procedure: the table's handler, else the system's. */
nfs::u32 frontend::appwindow::windowProc(App* app, u32 hwnd, u32 message, u32 wParam, u32 lParam)
{
    Arena arena(app);
    // The key crt::bsearch takes by arena address.
    const arena::Locals keyRecord(app, 4);
    const u32 frame = keyRecord.address();
    arena.setDword(frame, message);
    u32 answer = 0;
    const u32 row = crt::bsearch(app, frame, kHandlers, arena.dword(kHandlerCount), 8u, &frontend::appwindow::compareHandlers);
    u32 handled = 0;
    if (row != 0)
    {
        // What handlerSet was given (the driver's record that holds it is not
        // read for it): openWindow's own, the device change's (0x4b5ff0), the sound driver's
        // (port::driverMessage) and the cursor's (controls::setCursorHandled), each called as C++ on the six words.  Another is not
        // called: the message is the port's.
        const WindowHandler handler = WindowHandler(arena.dword(row + 4));
        u32* const result = &answer;
        switch (handler)
        {
        case WindowHandler::SetFocus: handled = onSetFocus(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::KillFocus: handled = onKillFocus(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::Moved: handled = onMoved(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::Close: handled = onClose(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::Destroy: handled = onDestroy(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::Paint: handled = onPaint(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::EraseBackground:
            handled = onEraseBackground(app, kWindow, hwnd, message, wParam, lParam, result);
            break;
        case WindowHandler::SettingChange:
            handled = onSettingChange(app, kWindow, hwnd, message, wParam, lParam, result);
            break;
        case WindowHandler::SysCommand: handled = onSysCommand(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::QuitAsked: handled = onQuitAsked(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::Char: handled = onChar(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::KeyDown: handled = onKeyDown(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::KeyUp: handled = onKeyUp(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::MouseDown: handled = onMouseDown(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::MouseUp: handled = onMouseUp(app, kWindow, hwnd, message, wParam, lParam, result); break;
        case WindowHandler::DeviceAnswer: handled = deviceAnswer(app, kWindow, hwnd, message, wParam, lParam, 0u); break;
        case WindowHandler::SoundMessage:
        {
            // The sound driver's message: the window the second word, the command the fifth; eax the caller's, 0.
            handled = u32(nfs3hp::port::driverMessage(app, hwnd, lParam, 0u));
            break;
        }
        case WindowHandler::SetCursor:
            handled = controls::setCursorHandled(app, kWindow, hwnd, message, wParam, lParam, 0u);
            break;
        case WindowHandler::None: break;
        }
    }
    if (handled != 0)
        return answer;
    // What no handler takes is the port's: 0, and the window's destroy lets the window go.
    if (message == kDestroyMessage)
        os::window::destroy(hwnd);
    return 0;
}

/* The port's event given to the window's procedure as the game's message in its table: a key as
 * its key-down or key-up, a character as its character message, each with its virtual key or
 * character first and then, as the handlers read it, the times it counts in the low half and the
 * scan code above; the window let go as its destroy; the game's own messages as it posted them. */
nfs::u32 frontend::appwindow::dispatchEvent(App* app, const os::window::Event& event)
{
    using Kind = os::window::Event::Kind;
    u32 message = event.message, first = event.first, second = event.second;
    switch (event.kind)
    {
    case Kind::key:
        message = event.down ? kKeyDownMessage : kKeyUpMessage;
        first = event.key;
        second = event.repeats | (event.scan << 16);
        break;
    case Kind::character:
        message = kCharMessage;
        first = event.character;
        second = event.repeats | (event.scan << 16);
        break;
    case Kind::closed:
        message = kDestroyMessage;
        first = 0;
        second = 0;
        break;
    case Kind::message:
        break;
    case Kind::stop:
        return 0;
    }
    return windowProc(app, event.window, message, first, second);
}

/* 0x4cd350: the window created, fullscreen or framed; its handle.  With none it stays
 * as it is; the arrows and such of the scan table's three keyboards are set up. */
nfs::u32 frontend::appwindow::createWindow(App* app, u32 window)
{
    Arena arena(app);
    constexpr u32 kTitle = 0x5612a4;
    u32 width, height;
    if (arena.byte(window + kWindowFullscreen) != 0)
    {
        arena.setDword(window + kWindowX, 0);
        arena.setDword(window + kWindowY, 0);
        width = u32(os::window::kScreenWidth);
        height = u32(os::window::kScreenHeight);
    }
    else
    {
        /* Framed: where it was, or a new one where the system puts it, its client area the size
         * asked.  The port's window has no frame round its client area to make room for. */
        const bool placed = arena.dword(window + kWindowHandle) != 0;
        arena.setDword(window + kWindowX, placed ? arena.dword(window + kWindowX) : 0xffffe000);
        arena.setDword(window + kWindowY, placed ? arena.dword(window + kWindowY) : 0xffffe000);
        width = arena.dword(window + 0x14);
        height = arena.dword(window + 0x18);
    }
    const u32 created =
        os::window::open(app, arena::text(app, arena.dword(kTitle)), std::int32_t(width), std::int32_t(height));
    if (created != 0)
    {
        // The system's cursor hidden: the port has none, the game's own pointer is all there is.
        arena.setDword(0x564814, 0);
        if (arena.dword(kScanTable) == 0)
        {
            appfiles::lockKeySet(app, 0, 0);
            appfiles::lockKeySet(app, 1, 0);
            appfiles::lockKeySet(app, 2, 0);
        }
    }
    return created;
}

/* 0x4cd4e0: the window's thread: makes the window, tells who waits, pumps its
 * messages until it is gone. */
nfs::u32 frontend::appwindow::windowThread(App* app)
{
    Arena arena(app);
    const u32 hwnd = createWindow(app, kWindow);
    arena.setDword(kWindowReady, u32(ea::newAutoEvent(app)));
    ea::eventWaited(app, arena.dword(kWindowReady));
    ea::eventClosed(app, arena.dword(kWindowReady));
    const std::uint8_t fullscreen = arena.byte(kFullscreen);
    arena.setDword(kHwnd, hwnd);
    arena.setDword(kQuitAsked, 0);
    arena.setDword(kWindowReady, 0);
    // The client area's place on the screen; the window brought to the front and made active is
    // what the port's window always is.
    if (fullscreen == 0)
    {
        const os::window::Area client = os::window::clientArea(hwnd);
        arena.setDword(0x9f3d34, u32(client.left));
        arena.setDword(0x9f3d38, u32(client.top));
    }
    else
    {
        arena.setDword(0x9f3d34, 0);
        arena.setDword(0x9f3d38, 0);
    }
    arena.setDword(kActive, 1);
    for (;;)
    {
        safepoint(app);
        if (hwnd != arena.dword(kHwnd))
            break;
        /* The port's events, as the window's messages were: the characters a key types come from
         * the port as events of their own, so nothing turns keys into them here. */
        const os::window::Event event = os::window::wait(app);
        if (event.kind != os::window::Event::Kind::stop)
        {
            enterLock(arena, arena.dword(kMessageLock));
            dispatchEvent(app, event);
            leaveLock(arena, arena.dword(kMessageLock));
        }
        else
        {
            // As 0x4f9070 below: the thread's answer is what the loop's last call left in eax.
            port::stream::scheduleTask(app, port::stream::SystemTask::NoWindow, 1, 10u);
        }
        if (arena.dword(kQuitAsked) != 0)
        {
            const u32 surface = arena.dword(kWindow);
            arena.setDword(kQuitAsked, 0);
            if (surface != 0 && arena.dword(0x9f38e0) != 0)
            {
                ealibrary::ddrawDisposeDisplay(app, kWindow);
            }
            os::window::close(arena.dword(kHwnd));
            arena.setDword(kHwnd, 0);
        }
        /* In fullscreen, the system's cursor hidden while the game has the focus, else the window
         * brought back to the front unless it is minimised: the port has no system cursor, and its
         * window is never minimised and always in front, so there is nothing to do. */
    }
    return 0;  // the window thread's exit code, which nothing reads
}

/* 0x4cd6c0: the game's window, opened or changed for a mode: the class and the
 * handlers the first time, its thread each time; its handle. */
nfs::u32 frontend::appwindow::openWindow(App* app, u32 width, u32 height, u32 isFullscreen)
{
    Arena arena(app);
    static constexpr struct { u32 message; WindowHandler handler; } kHandlersOfWindow[] = {
        { 7, WindowHandler::SetFocus }, { 8, WindowHandler::KillFocus }, { 5, WindowHandler::Moved }, { 3, WindowHandler::Moved }, { 0x10, WindowHandler::Close }, { 2, WindowHandler::Destroy },
        { 0xf, WindowHandler::Paint }, { 0x14, WindowHandler::EraseBackground }, { 0x1a, WindowHandler::SettingChange }, { 0x112, WindowHandler::SysCommand }, { 0x466, WindowHandler::QuitAsked },
        { 0x102, WindowHandler::Char }, { 0x100, WindowHandler::KeyDown }, { 0x104, WindowHandler::KeyDown }, { 0x101, WindowHandler::KeyUp }, { 0x105, WindowHandler::KeyUp },
        { 0x201, WindowHandler::MouseDown }, { 0x207, WindowHandler::MouseDown }, { 0x204, WindowHandler::MouseDown }, { 0x203, WindowHandler::MouseDown }, { 0x209, WindowHandler::MouseDown },
        { 0x206, WindowHandler::MouseDown }, { 0x202, WindowHandler::MouseUp }, { 0x208, WindowHandler::MouseUp }, { 0x205, WindowHandler::MouseUp }, { 0x200, WindowHandler::MouseUp },
    };
    constexpr u32 kClassMade = 0x7f7490, kClassName = 0x5612a4;
    constexpr u32 kWidth = 0x9f38e4, kHeight = 0x9f38e8, kThreadRecord = 0x7f7460;
    u32 thread[5] = {};  // the window thread's record: its handle, stack size, priority, 0 and id
    if (arena.dword(kMessageLock) == 0)
        arena.setDword(kMessageLock, ea::newLock(app));
    if (arena.byte(kClassMade) == 0)
    {
        arena.setDword(kInstance, os::kProgramModule);
        if (arena.dword(kClassName) == 0)
        {
            const u32 names = arena.dword(0x9f38c0);
            arena.setDword(kClassName, names != 0 ? arena.dword(names) : 0x5612ac);
        }
        /* The window's class registered, its procedure 0x4cd2d0: the port keeps no classes -- the
         * window's thread hands the port's events to that procedure itself (dispatchEvent). */
        arena.setDword(kKeyLock, ea::newLock(app));
        arena.setDword(kKeyRoom, 0x20);
        arena.setDword(kKeyHead, 0);
        arena.setDword(kKeyTail, 0);
        arena.setByte(kClassMade, 1);
        for (const auto& row : kHandlersOfWindow)
            handlerSet(app, row.message, row.handler);
    }
    else if (arena.dword(kHwnd) != 0 && isFullscreen != arena.byte(kFullscreen))
    {
        centreWindow(app, width, height);
        return 1;
    }
    arena.setByte(kFullscreen, std::uint8_t(isFullscreen));
    arena.setDword(kWidth, width);
    arena.setDword(kActive, 1);
    arena.setDword(kHeight, height);
    if (ea::host::threadStarted(app, [](App* app) { frontend::appwindow::windowThread(app); }, 0u, 1u, thread) == 0)
        return 0;
    while (arena.dword(kWindowReady) == 0)
    {
        safepoint(app);
        port::stream::runDueTasks(app, 0);
        ea::sleepFor(app, 0);
    }
    if (arena.dword(kHwnd) != 0)
        closeWindow(app);
    // The event stays in edx after the call, as the game's code has it, for the end below when the wait does not
    // run; the thread it hands in eax is not read.
    const u32 ready = arena.dword(kWindowReady);
    ea::eventPosted(app, ready);
    while (arena.dword(kWindowReady) != 0)
    {
        safepoint(app);
        ea::sleepFor(app, 0u);
        port::stream::runDueTasks(app, 0u);
    }
    const std::uint8_t fullscreen = arena.byte(kFullscreen);
    std::memcpy(&app->getMemory<u32>(kThreadRecord), thread, sizeof thread);
    if (fullscreen != 0)
    {
        accessKeysOff(arena);
    }
    else
    {
        // Brought to the front, as the port's window always is, and centred.
        centreWindow(app, width, height);
        arena.setDword(kStickyKeys, 0);
        arena.setDword(kFilterKeys, 0);
    }
    return arena.dword(kHwnd);
}

/* 0x4cdaa0: the window closed: the keys the system had put back, and waited for. */
nfs::u32 frontend::appwindow::closeWindow(App* app)
{
    Arena arena(app);
    if (arena.dword(kHwnd) == 0)
        return 0;
    // The screen saver and the power-off timer turned back on if they were: the port has neither
    // (accessKeysOff), so they never were.
    u32 left = postMessage(app, 0x466, 0, 0, 0);  // what the last call gave back
    while (arena.dword(kHwnd) != 0)
    {
        safepoint(app);
        ea::sleepFor(app, 0);
        left = u32(port::stream::runDueTasks(app, 0));
    }
    return left;
}

/* 0x4cdb10: the window put at a place with a size of client area; what came kept.  The port's
 * window is the screen: it is neither moved nor sized, and what comes is its client area. */
nfs::u32 frontend::appwindow::placeWindow(App* app, u32 left, u32 top, u32 width, u32 height)
{
    Arena arena(app);
    NFS2_USE(left);
    NFS2_USE(top);
    NFS2_USE(width);
    NFS2_USE(height);
    const os::window::Area client = os::window::clientArea(arena.dword(kHwnd));
    arena.setDword(0x9f38e4, u32(client.right - client.left));
    arena.setDword(0x9f3d34, u32(client.left));
    arena.setDword(0x9f3d38, u32(client.top));
    const u32 clientHeight = u32(client.bottom - client.top);
    arena.setDword(0x9f38e8, clientHeight);
    return clientHeight;
}

/* 0x4cdbd0: the window centred on the screen. */
nfs::u32 frontend::appwindow::centreWindow(App* app, u32 width, u32 height)
{
    Arena arena(app);
    const s32 spareY = s32(u32(os::window::kScreenHeight) - height);
    const u32 top = u32(spareY / 2);
    const s32 spareX = s32(u32(os::window::kScreenWidth) - width);
    const u32 left = u32(spareX / 2);
    return placeWindow(app, left, top, width, height);
}

/* 0x4cdc50: the keyboard hook off, in fullscreen. */
nfs::u32 frontend::appwindow::hookOff(App* app)
{
    Arena arena(app);
    // The port sets no hook (hookOn): its handle is 0, so there is none to take off.
    NFS2_USE(arena);
    return 0;
}

/* 0x4cdc90: the keyboard hook on, with who is told. */
nfs::u32 frontend::appwindow::hookOn(App* app, u32 alt, u32 callback)
{
    Arena arena(app);
    arena.setDword(kHookCallback, callback);
    const u32 hook = arena.dword(kHookHandle);
    arena.setDword(kHookAlt, alt);
    if (hook == 0)
    {
        /* The keyboard hook (keyboardHook, 0x4ccc70) set: the port has no system hook to set -- Alt+Tab and
         * the Windows keys never reach a system -- so its handle stays 0, and so does the answer. */
        arena.setDword(kHookHandle, 0);
        arena.setDword(kHookWanted, 1);
        return 0;
    }
    return 0;
}

/* 0x4fb470: the mouse: the place held inside the clip, the system's cursor put back
 * when it was outside, the place, buttons and the click kept under the table's lock. */
nfs::u32 frontend::appwindow::pointerMoved(App* app, u32 x, u32 y, u32 buttons, u32 click)
{
    Arena arena(app);
    constexpr u32 kClipLeft = 0x9f4f4c, kClipTop = 0x9f4f50, kClipRight = 0x9f4f44, kClipBottom = 0x9f4f40;
    constexpr u32 kButtons = 0x9f4f54, kLastX = 0x9f4f3c, kLastY = 0x9f4f38;
    if (arena.dword(0x564368) == 0 || arena.dword(kMessageLock) == 0)
        return x;

    const s32 left = s32(arena.dword(kClipLeft));
    u32 heldX = arena.dword(kClipRight);
    if ((s32(x) > left ? s32(x) : left) < s32(heldX))
        heldX = s32(x) <= left ? u32(left) : x;
    const s32 top = s32(arena.dword(kClipTop));
    const u32 bottom = arena.dword(kClipBottom);
    u32 heldY = u32(s32(y) > top ? s32(y) : top);
    if (s32(heldY) >= s32(bottom))
        heldY = bottom;
    enterLock(arena, arena.dword(kMessageLock));
    arena.setDword(kButtons, buttons);
    if (heldX != x || heldY != y)
        movePointer(app, kWindow, heldX, heldY);
    if (heldX != arena.dword(kLastX) || heldY != arena.dword(kLastY))
    {
        arena.setDword(kLastX, heldX);
        arena.setDword(kLastY, heldY);
    }
    const u32 lock = arena.dword(kMessageLock);
    fe::leaveLock(arena, lock);
    u32 result = heldY;
    if (click != 0)
    {
        // The button handler ([0x56446c]) is 1 once menustart's and the graphics' start have installed the game's
        // (the flags' or, on the buttons); until then it is the game's data's start value, the library's hook
        // that answers 0.
        if (arena.dword(0x56446c) == 1)
            result = simcameras::orFlags(app, buttons);
        else
            result = eashapes::returnZero(app);
    }
    return result;
}

/* ---------------------------------------------------------------------------
 * Startup checks
 * ------------------------------------------------------------------------- */

/* 0x4a38c0: whether the game's window is up already. */
nfs::u32 frontend::appwindow::alreadyRunning(App* app)
{
    // A window of the game's class is looked for: the port runs one game, so there is none.
    return 0;
}

/* 0x4a38f0: the file version of the game's exe (its version resource's FileVersion, "27, 2.0": the version a
 * network race compares between machines), its text into the buffer given, as much as `length` holds; 1. */
nfs::u32 frontend::appwindow::versionText(App* app, u32 buffer, u32 length)
{
    Arena arena(app);
    static constexpr char kVersion[] = "27, 2.0";
    const u32 count = sizeof(kVersion) < length ? u32(sizeof(kVersion)) : length;
    for (u32 i = 0; i < count; ++i)
        arena.setByte(buffer + i, nfs::u8(kVersion[i]));
    return 1;
}

/* 0x4b56d0: an import's answer, no more. */
nfs::u32 frontend::appwindow::tickCount(App* app)
{
    Arena arena(app);
    return os::time::ticks(arena.app());
}

/* The tables below have the game's six languages; past them the code would read past its frame.
 * English then. */
static u32 ofSixLanguages(u32 language)
{
    return language < 6 ? language : 0;
}

/* 0x4b5860: DirectX 5 and a sound or graphics library there, or the game says so in
 * the player's language and leaves.  The message's text is a host string; the tables of the
 * texts and formats the code copies are C++'s. */
nfs::u32 frontend::appwindow::checkLibrary(App* app, u32 library, u32 languageAsked)
{
    Arena arena(app);
    constexpr u32 kLibraries = 0x55fd68, kTitle = 0x53ec28;
    // The messages, a language's each: arena addresses of the texts (nfs3.exe 0x4b5580, 0x4b5598).
    static constexpr u32 kNeedsDirectX[6] = { 0x53ec2c, 0x53ec80, 0x53ecdc, 0x53ed44, 0x53edac, 0x53ee0c };
    static constexpr u32 kNoLibrary[6] = { 0x53ee68, 0x53ee8c, 0x53eec0, 0x53eeec, 0x53ef24, 0x53ef54 };
    const u32 language = ofSixLanguages(languageAsked);
    const auto formatted = [&](u32 format, const arena::Words& words) {
        std::string text = crt::host::format(app, format, words);
        return text;
    };
    if (s32(directXVersion(app)) < 5)
    {
        const std::string text = formatted(kNeedsDirectX[language], arena::Words({}));
        os::messageBox(text.c_str(), arena::text(app, kTitle), os::Box::plain);
        ealibrary::exitGameNow(app);
    }
    const u32 place = library << 2;
    // The port has one driver, voodoo2a.dll; a table entry of any other name is a library it does not have.
    if (strcasecmp(arena::text(app, arena.dword(place + kLibraries)), "voodoo2a.dll") != 0)
    {
        const std::string text = formatted(kNoLibrary[language], arena::Words{arena.dword(place + kLibraries)});
        os::messageBox(text.c_str(), arena::text(app, kTitle), os::Box::plain);
        ealibrary::exitGameNow(app);
    }
    return 1;  // the library loaded and let go: 1, as the code is told
}

/* 0x4b5e50: a message of two tables, by the language, and the game leaves. */
nfs::u32 frontend::appwindow::fatalMessage(App* app, u32 languageAsked)
{
    Arena arena(app);
    const u32 language = ofSixLanguages(languageAsked);
    // The texts, then the titles (arena addresses of them; nfs3.exe 0x4b55c8, 0x4b55e0).
    static constexpr u32 tables[12] = { 0x53f064, 0x53f0a0, 0x53f0e4, 0x53f064, 0x53f064, 0x53f064, 0x53f134, 0x53f13c, 0x53f144, 0x53f154, 0x53f160, 0x53f16c };
    os::messageBox(arena::text(app, tables[language]),
                   arena::text(app, tables[6 + language]), os::Box::error);
    return ealibrary::exitGameNow(app);
}

/* 0x4b5f10: enough memory and disk for the game, or the player is asked.  The boxes have one
 * button and no answer (0): the game goes on. */
nfs::u32 frontend::appwindow::checkMemory(App* app, u32 languageAsked)
{
    Arena arena(app);
    const u32 language = ofSixLanguages(languageAsked);
    constexpr u32 kEnoughMemory = 0x1000000;
    /* The boxes' tables: the disk's texts and titles (nfs3.exe 0x4b5658, 0x4b5670), then the
     * memory's (0x4b5628, 0x4b5640): arena addresses of the texts. */
    static constexpr u32 tables[24] = { 0x53f614, 0x53f680, 0x53f714, 0x53f7b8, 0x53f854, 0x53f8d0, 0x53f134, 0x53f13c, 0x53f144, 0x53f154, 0x53f160, 0x53f16c, 0x53f580, 0x53f200, 0x53f2cc, 0x53f38c, 0x53f444, 0x53f4d8, 0x53f134, 0x53f13c, 0x53f144, 0x53f154, 0x53f160, 0x53f16c };
    // The memory free and what more could be had, as the port tells them: all of it, each.
    const u32 total = os::memory::kPhysicalBytes + os::memory::kPhysicalBytes;
    // The hook's words (the memory in megabytes, twice) are dropped: it does nothing.
    raceload::noHook(app);
    if (total < kEnoughMemory)
    {
        os::messageBox(arena::text(app, tables[12 + language]),
                       arena::text(app, tables[18 + language]), os::Box::error);
    }
    const u32 room = raceloading::diskHasRoom(app, 0x100000);
    if (room != 0)
        return room;
    // eax the answer the box leaves: none, 0.
    os::messageBox(arena::text(app, tables[language]),
                   arena::text(app, tables[6 + language]), os::Box::error);
    return 0;
}

/* 0x4b5ff0: the answer to the Direct3D device enumeration's question. */
nfs::u32 frontend::appwindow::deviceAnswer(App*, u32, u32, u32, u32 question, u32, u32)
{
    return question == 0 || question == 1 ? 0x424d5144 : 1;
}

/* The game's settings (its registry key, SOFTWARE\\Electronic Arts\\Need For Speed III) as the port's install
 * has them: the THRASH driver "voodoo2", its description "3Dfx Voodoo 2", D3D device 0. */

/* 0x4b6400: the 3D device's name ("Thrash Driver") into the buffer, and its memory ("D3D Device", 0) into
 * [0x55fdbc]; the memory. */
nfs::u32 frontend::appwindow::thrashDevice(App* app, char* buffer)
{
    Arena arena(app);
    std::strcpy(buffer, "voodoo2");
    arena.setDword(0x55fdbc, 0);
    return 0;
}

/* 0x4b64c0: the 3D device's description ("3D Device Description") into the buffer; 0, it is there. */
nfs::u32 frontend::appwindow::thrashDescription(App* app, u32 buffer)
{
    arena::putText(app, buffer, "3Dfx Voodoo 2");
    return 0;
}

/* 0x4b6590: what DirectX there is: ddraw.dll's interfaces asked for one by one: 0 none, 1, 3
 * or 5.  The code asks the system's version first, for none older than NT 5: the port's is newer
 * (it has always told NT 5.1).  The port's display (os_video.h) is all the game asks of
 * DirectDraw, each interface's part of it: 5. */
nfs::u32 frontend::appwindow::directXVersion(App* app)
{
    return 5;
}

/* ---------------------------------------------------------------------------
 * What is left of the graphics library, the palette and the runtime
 * ------------------------------------------------------------------------- */

/* 0x4ea665: entry `index` of a table, or 0 past its end. */
nfs::u32 frontend::appwindow::tableEntry(App* app, u32 table, u32 index, u32* out)
{
    Arena arena(app);
    if (index < arena.dword(table + 8))
    {
        const u32 value = arena.dword(table + index * 8 + 0x10);
        *out = value;
        return value;
    }
    *out = 0;
    return table;
}

/* 0x4f2460: a shape's hot spots, the attachment of type 0x7c in its chain; 0 when none.
 * A shape of a kind not known is said to be wrong. */
nfs::u32 frontend::appwindow::shapeHotspots(App* app, u32 shape)
{
    Arena arena(app);
    constexpr u32 kShapeKinds = 0x566d54, kHotspots = 0x7c;
    if (shape == 0)
        return 0;
    if (arena.byte((arena.dword(shape) & 0x7f) + kShapeKinds) == 0)
        assertFailed(arena, 0x54cad4, 0x54cae4, 0x31, 0x54caf8, { arena.dword(shape) & 0xff });
    for (;;)
    {
        safepoint(app);
        if (shape == 0)
            return 0;
        if ((arena.dword(shape) & 0xff) == kHotspots)
            return shape + 8;
        const s32 step = s32(arena.dword(shape)) >> 8;
        shape = step == 0 ? 0 : shape + u32(step);
    }
}

/* 0x4f87a0: the graphics' screen lock let go and its driver slot back. */
nfs::u32 frontend::appwindow::releaseDriverSlot(App* app)
{
    Arena arena(app);
    const u32 slot = arena.dword(0x564a68);
    arena.setDword(0x564a6c, 0);

    graphics::driverSlotUsed(app, 0);
    return graphics::driverSlotKept(app, slot);
}

/* 0x4f9120: whether the game has the focus and a window; else 0x4f9088 says. */
nfs::u32 frontend::appwindow::hasFocus(App* app)
{
    Arena arena(app);
    if (arena.dword(kActive) != 0 && arena.dword(kHwnd) != 0)
        return 1;
    return ealibrary::lineNoFlag(app);
}

/* 0x4f9360: the video buffers given back. */
nfs::u32 frontend::appwindow::videoClose(App* app)
{
    Arena arena(app);
    constexpr u32 kOpen = 0x567194, kSurface = 0x567190;
    if (arena.dword(kOpen) == 0)
        return 0;
    freeSurface(app, arena.dword(kSurface));
    arena.setDword(kSurface, 0);
    const u32 left = releaseVideoBuffers(app);
    arena.setDword(kOpen, 0);
    return left;
}

/* 0x4fb060: a block of memory the race kept, let go. */
nfs::u32 frontend::appwindow::freeKeptBlock(App* app)
{
    Arena arena(app);
    const u32 block = arena.dword(0x5650c0);
    if (block == 0)
        return 0;
    const u32 left = u32(ea::purgeBlock(app, block));
    arena.setDword(0x5650c0, 0);
    return left;
}

/* 0x4fd490: a row filled, its length halved. */
nfs::u32 frontend::appwindow::fillHalved(App* app, u32 to, u32 count)
{
    Arena arena(app);
    return ea::fillPattern(app, to, u32(s32(count) >> 1), arena.dword(kFillColour));
}

/* 0x4fd4b0: a row filled, the count as it is. */
nfs::u32 frontend::appwindow::fillSame(App* app, u32 to, u32 count)
{
    Arena arena(app);
    return ea::fillPattern(app, to, count, arena.dword(kFillColour));
}

/* 0x4fd4c0: a row filled, the count doubled. */
nfs::u32 frontend::appwindow::fillDoubled(App* app, u32 to, u32 count)
{
    Arena arena(app);
    return ea::fillPattern(app, to, count + count, arena.dword(kFillColour));
}

/* 0x4fd520: a row filled, the count times four. */
nfs::u32 frontend::appwindow::fillQuadrupled(App* app, u32 to, u32 count)
{
    Arena arena(app);
    return ea::fillPattern(app, to, count << 2, arena.dword(kFillColour));
}

/* 0x4fd4e0: 16-bit pixels of the fill colour. */
nfs::u32 frontend::appwindow::fillWords(App* app, u32 upper, u32 to, u32 count)
{
    Arena arena(app);
    u32 at = to, left = count, colour = 0;
    do
    {
        safepoint(app);
        at += 2;
        colour = arena.word(kFillColour);
        arena.setWord(at - 2, std::uint16_t(colour));
        --left;
    } while (left != 0);
    return (upper & 0xffff0000u) | colour;
}

/* 0x4fd500: 24-bit pixels of the fill colour. */
nfs::u32 frontend::appwindow::fillTriples(App* app, u32 to, u32 count)
{
    Arena arena(app);
    u32 at = to, left = count, high = 0;
    do
    {
        safepoint(app);
        arena.setWord(at, arena.word(kFillColour));
        high = arena.dword(kFillColour) >> 16;
        at += 3;
        arena.setByte(at - 1, std::uint8_t(high));
        --left;
    } while (left != 0);
    return high;
}

/* 0x503b00: an int shifted left into 64 bits at esi. */
nfs::u32 frontend::appwindow::shiftTo64(App* app, u32 value, u32 by, u32 out)
{
    Arena arena(app);
    u32 low, high;
    if (s32(by) >= 0x20)
    {
        low = 0;
        high = value << ((by - 0x20) & 31);
    }
    else if (by == 0)
    {
        low = value;
        high = u32(s32(value) >> 31);
    }
    else
    {
        low = value << (by & 31);
        high = u32(s32(value) >> ((0x20 - by) & 31));
    }
    arena.setDword(out, low);
    arena.setDword(out + 4, high);
    return out;
}

/* 0x503cd0: palette entries given to the window's surface, read back unless it is
 * in fullscreen. */
void frontend::appwindow::paletteToSurface(App* app, u32 surface, u32 first, u32 count)
{
    Arena arena(app);
    constexpr u32 kColours = 0x30, kLockDepth = 0x43c, kLowest = 0x430, kHighest = 0x432;
    const u32 window = surface != 0 ? surface : kWindow;
    arena.setDword(0x5643e4, arena.dword(0x5643e4) + 1);
    if (arena.dword(0x564364) != 7 || s32(arena.dword(window + 0x1c)) > 8)
        return;
    const u32 last = first + count - 1;
    const u32 locked = arena.dword(window + kLockDepth) != 0 ? 1 : 0;
    u32 in = first * 4 + kPalette, out = window + kColours + first * 4;
    for (s32 i = 0; i < s32(count); ++i)
    {
        safepoint(app);
        arena.setDword(out, (u32(arena.byte(in)) << 16) | (u32(arena.byte(in + 1)) << 8) | arena.byte(in + 2));
        in += 4;
        out += 4;
    }
    if ((s32(arena.dword(window + 0x42e)) >> 16) > s32(first))
        arena.setWord(window + kLowest, std::uint16_t(first));
    if ((s32(arena.dword(window + kLowest)) >> 16) < s32(last))
        arena.setWord(window + kHighest, std::uint16_t(last));
    // The window's two descriptions kept in the arena while the palette is drawn: appfiles::windowRestore hands the
    // first on to the game's bitmap lock.
    const arena::Locals kept(app, 0x70);
    const u32 frame = kept.address();
    if (locked != 0)
    {
        appfiles::windowSave(app, frame);
        eadisplay::bitmapDrawToScreen(app);
    }
    ealibrary::ddrawApplyPalette(app, window);
    if (arena.byte(window + 0x45d) == 0)
    {
        u32 to = first * 4 + kPalette, from = window + kColours + first * 4;
        for (s32 i = 0; i < s32(count); ++i)
        {
            safepoint(app);
            arena.setByte(to + 2, arena.byte(from));
            arena.setByte(to + 1, std::uint8_t(arena.dword(from) >> 8));
            const u32 red = (arena.dword(from) >> 16) & 0xff;
            arena.setByte(to, std::uint8_t(red));
            to += 4;
            from += 4;
        }
    }
    if (locked != 0)
    {
        appfiles::windowRestore(app, frame);
    }
}

/* 0x503e50: palette entries set from bytes red green blue. */
void frontend::appwindow::paletteSet(App* app, u32 first, u32 count, u32 from)
{
    Arena arena(app);
    renderformats::rowRgb24ToArgb(app, from, first * 4 + kPalette, count);
    paletteToSurface(app, kWindow, first, count);
}

namespace
{

/* A queue's priority of `entry` (its +0x10, a QueuePriority: what qinit and qinitpeer set): netlibrary's one
 * order; a queue not made has the entry itself. */
u32 priorityOf(Arena& arena, u32 priority, u32 entry)
{
    if (priority == 0)
        return entry;
    return frontend::netlibrary::queueKeyOf(arena.app(), priority, entry);
}

}  // namespace

/* 0x50e800: the queue's first entry of a priority taken off it, 0 when it has none. */
nfs::u32 frontend::appwindow::queueTakeByPriority(App* app, u32 queue, u32 wanted)
{
    Arena arena(app);
    constexpr u32 kSource = 0x54fbb8, kFunction = 0x54fd58;
    constexpr u32 kFirstEntry = 8, kPriorityOf = 0x10, kQueueLock = 0x18;
    enterLock(arena, arena.dword(queue + kQueueLock));
    if (arena.dword(queue + kQueueLock) == 0)
        assertFailed(arena, kSource, kFunction, 0x3ac, 0x54fbcc, { kFunction, queue });
    u32 entry = arena.dword(queue + kFirstEntry);
    while (entry != 0)
    {
        safepoint(app);
        if (priorityOf(arena, arena.dword(queue + kPriorityOf), entry) >= wanted)
            break;
        entry = arena.dword(entry);
    }
    u32 taken = 0;
    if (entry != 0 && priorityOf(arena, arena.dword(queue + kPriorityOf), entry) == wanted)
    {
        if (ea::queueUnlinked(arena.app(), queue, entry) != 0)
        {
            taken = entry;
        }
        else
        {
            assertFailed(arena, kSource, kFunction, 0x3b5, 0x54fd68);
        }
    }
    leaveLock(arena, arena.dword(queue + kQueueLock));
    return taken;
}

/* 0x517580: the graphics closed when they are open. */
nfs::u32 frontend::appwindow::graphicsClose(App* app)
{
    Arena arena(app);
    if (arena.dword(0x564364) == 0)
        return 0;
    graphicsPalette(app, 0);
    graphics::driverClosed(app, true);
    arena.setDword(0x564364, 0);
    arena.setDword(0x564418, 0);
    return 0;
}

/* 0x5175b0: the system's request to close, from whichever thread.  port: SDL's word for the main thread, not
 * ea::isThreadNow's, which says yes on every one: an Error on the music's thread closed the driver under the
 * main one drawing with it. */
nfs::u32 frontend::appwindow::graphicsAskClose(App* app)
{
    Arena arena(app);
    if (SDL_IsMainThread())
    {
        graphicsClose(app);
        return 0;
    }
    const u32 lock = arena.dword(kGraphicsLock);
    if (lock == 0)
        return 0;
    enterLock(arena, lock);
    const u32 hwnd = arena.dword(kHwnd);
    const u32 answer = arena.dword(kGraphicsLock);
    // The window minimised: the port's window is the screen and is not minimised by the game.
    NFS2_USE(hwnd);
    return answer;
}

/* 0x517920: the screen's palette, or a shape's, given to the driver. */
nfs::u32 frontend::appwindow::graphicsPalette(App* app, u32 surface)
{
    Arena arena(app);
    if (arena.dword(0xa18220) != 0)
    {
        graphics::frameLockReleased(app);
    }
    if (arena.dword(0x9f3d0c) != 0)
    {
        ealibrary::ddrawUnlockBitmap(app, kWindow);
    }
    if (surface != 0)
    {
        const std::uint8_t mode = arena.byte(surface + 0x1e);
        if (mode != 0 && mode != 0xff)
        {
            return graphics::frameBufferLocked(app, surface, mode);
        }
        const u32 palette = arena.dword(surface + 0x34);
        if (palette != 0)
        {
            // The palette in edx, where the call takes the surface; ebx as the game's code has it (the surface).
            return ealibrary::ddrawLockBitmap(app, kWindow, palette, surface);
        }
    }
    return 1;
}

namespace
{

/* A block given back through the driver's table (nfs3.exe's 0x569038, which nothing writes): its +0x18, the
 * font's allocator's free, called as C++ on the block in eax. */
u32 driverFree(Arena& arena, u32 block)
{
    return frontend::renderformats::fontFree(arena.app(), block);
}

}  // namespace

/* 0x519140: the video's two buffers given back through the driver's table. */
nfs::u32 frontend::appwindow::releaseVideoBuffers(App* app)
{
    Arena arena(app);
    constexpr u32 kFirst = 0x569058, kSecond = 0x56905c;
    u32 freed = 0;
    const u32 first = arena.dword(kFirst);
    if (first != 0)
    {
        freed = driverFree(arena, first);
        arena.setDword(kFirst, 0);
    }
    const u32 second = arena.dword(kSecond);
    if (second != 0)
    {
        freed = driverFree(arena, second);
        arena.setDword(kSecond, 0);
    }
    arena.setDword(0x569054, 0);
    arena.setDword(0x569060, 0);
    return freed;
}

/* 0x51a170: a surface given back through the driver's table. */
nfs::u32 frontend::appwindow::freeSurface(App* app, u32 surface)
{
    Arena arena(app);
    freeSurfaceCache(app, surface);
    return driverFree(arena, surface);
}

/* 0x5244f0: the system's tasks, the idle task of the graphics. */
nfs::u32 frontend::appwindow::graphicsIdle(App* app)
{
    return u32(port::stream::runDueTasks(app, 0));
}

/* 0x524500: the display `object` (os_video.h) taken as the library's own, or with none the
 * library's let go; 0, nothing left of it. */
nfs::u32 frontend::appwindow::setDirectDraw(App* app, u32 object)
{
    Arena arena(app);
    constexpr u32 kUses = 0x9f3d3c;
    if (object != 0)
    {
        arena.setDword(kWindow, object);
        arena.setDword(kUses, arena.dword(kUses) + 1);
        return 0;
    }
    os::video::closeDisplay(arena.dword(kWindow));
    const u32 uses = arena.dword(kUses) + 1;
    arena.setDword(kWindow, 0);
    arena.setDword(kUses, uses);
    return 0;
}

/* 0x524550: the graphics' lock taken or let go, as the argument says. */
nfs::u32 frontend::appwindow::graphicsLock(App* app, u32 taking)
{
    Arena arena(app);
    if (taking != 0)
    {
        enterLock(arena, arena.dword(kGraphicsLock));
    }
    else
    {
        const u32 lock = arena.dword(kGraphicsLock);
        leaveLock(arena, lock);
    }
    arena.setDword(0x567180, taking);
    return taking;
}

/* 0x5245a0: a message of the driver's: an error, on the monochrome screen, in the log,
 * or to the debugger, by its level. */
nfs::u32 frontend::appwindow::driverMessage(App* app, u32 level, u32 text)
{
    Arena arena(app);
    switch (level)
    {
    case 0:
        ea::error(app, text, arena::Words({}));
        return level;  // Error leaves eax as it was
    case 1:
        ea::monoPrinted(app, text, arena::Words({}));
        return text;
    case 2:
        return ea::messageOf(app, text);
    case 3:
        os::debugText(arena::text(app, text));
        return text;  // the debugger's log leaves eax as the code set it
    default:
        return text;
    }
}

/* 0x5245f0: the driver's event: the resize callback told on the second kind. */
nfs::u32 frontend::appwindow::driverEvent(App* app, u32 kind, u32)
{
    Arena arena(app);
    if (kind == 2)
    {
        displayChanged(arena);
    }
    return kind;
}

/* 0x524620: the driver closed without its window, for an error. */
nfs::u32 frontend::appwindow::closeDriverOnly(App* app)
{
    Arena arena(app);
    graphics::driverClosed(app, true);
    arena.setDword(0x564418, 0);
    return 0;
}

/* 0x5247c0: the screen's size and depth, with the defaults; the graphics started when
 * they are not. */
nfs::u32 frontend::appwindow::setScreenSize(App* app, u32 widthIn, u32 heightIn, u32 depthIn)
{
    Arena arena(app);
    const u32 width = widthIn != 0 ? widthIn : 0x280;
    const u32 height = heightIn != 0 ? heightIn : 0x1e0;
    const u32 depth = depthIn != 0 ? depthIn : 0x10;
    arena.setDword(0x56438c, depth);
    const u32 originX = arena.dword(0x56439c);
    arena.setDword(0x564384, width);
    arena.setDword(0x5643a4, width - originX);
    const u32 originY = arena.dword(0x5643a0);
    arena.setDword(0x564388, height);
    const u32 room = height - originY;
    arena.setDword(0x5643a8, room);
    if (arena.dword(0x564364) != 0)
        return originY;
    // originY, room and originX, which the game's code hands it in eax, edx and ebx, are not read.
    return eashapes::initRowTable(app);
}

/* 0x525600: what a surface keeps on the side, given back. */
nfs::u32 frontend::appwindow::freeSurfaceCache(App* app, u32 surface)
{
    Arena arena(app);
    if (arena.dword(surface + 0x54) == 0)
        return surface;
    // What a surface keeps on the side is given back through the driver's table (its +8), whose entry is unrun
    // code of the game's that stops it -- as it does here.
    SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[GFX] unrun code reached: freeSurfaceCache (a surface's cache, 0x525600)");
    std::abort();
}

/* 0x525630: the next byte of a text, its pointer moved. */
nfs::u32 frontend::appwindow::nextByte(App* app, u32 place)
{
    Arena arena(app);
    const u32 at = arena.dword(place);
    const u32 character = arena.byte(at);
    arena.setDword(place, at + 1);
    return character;
}

/* 0x525650: a character through the table of the printable ones. */
nfs::u32 frontend::appwindow::mapCharacter(App* app, u32 character)
{
    Arena arena(app);
    if (s32(character) < 0x20 || s32(character) > 0x7f)
        return character;
    return arena.word(character * 2 + 0x56afb8);
}

/* 0x525670: the next character of a text: two bytes with the top bit set, else one
 * through the table. */
nfs::u32 frontend::appwindow::nextCharacter(App* app, u32 place)
{
    Arena arena(app);
    u32 at = arena.dword(place);
    const u32 first = arena.byte(at);
    ++at;
    if ((first & 0x80) != 0)
    {
        const u32 second = arena.byte(at);
        arena.setDword(place, at + 1);
        return (first << 8) | second;
    }
    const u32 mapped = mapCharacter(app, first);
    arena.setDword(place, at);
    return mapped & 0xffff;
}

/* 0x52e420: the text driver started with the screen's saved two values. */
nfs::u32 frontend::appwindow::textStart(App* app)
{
    Arena arena(app);
    return debugscreen::setClip(app, 0, 0, arena.dword(0x564ff8), arena.dword(0x564ffc));
}

}
