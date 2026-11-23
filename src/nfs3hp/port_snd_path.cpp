#include "port_snd.h"
#include "port_snd_stream.h"
#include "port_snd_stream_calls.h"

#include <cstdint>

/* EA's Pathfinder (cmn\spathold.c), rewritten (port_snd.h says how): music as
 * a map of nodes, each a stretch of the stream's file, that the game steers by
 * events and a controller's value.  The map: 'PFDx', its version (0), the node
 * to start at, its nodes' count, the events' count, the rows' count, then the
 * nodes -- their row, their branches' count, the branches: the controller's
 * range (signed bytes) and the node it leads to -- then the rows of node
 * numbers by event, then each node's offset in the file, big-endian.
 *
 * Pathfinder's state lies where the game has it (0x5645c0..0x56480c); the
 * streamer it queues the stretches on (port_snd_stream.cpp) is called as C++,
 * and so is its system task, by the tasks' run.  Its top-up hook (0x4e6d94)
 * went with the stream's top-ups before loads.  Each function is C++ with
 * arguments and a result. */
namespace nfs3hp
{
namespace port
{
namespace stream
{

namespace
{

#pragma pack(push, 1)

struct Branch
{
    int8_t low, high;         // the controller's range
    uint8_t node;             // the node it leads to
};

struct Node
{
    uint8_t row;              // its row of the events' table
    uint8_t branches;         // how many
    uint8_t other2[2];
    // The branches, 3 bytes each, from +4.
};
static_assert(sizeof(Node) == 4, "a node's head");

/* An event and its kind. */
struct Event
{
    int16_t event;            // -1 none
    uint16_t kind;
};

#pragma pack(pop)

constexpr u32 kNodeSize = 0x1c;
constexpr Event kNoEvent{-1, 0};

constexpr Var<uint16_t> kBufTime{0x5645c0};        // the buffered time it asks for
constexpr Var<uint16_t> kWaitTime{0x5645c2};       // and the time it waits for
constexpr Var<int16_t> kNode{0x5645c4};            // the node playing
constexpr Var<int8_t> kController{0x5645c6};
constexpr Var<int32_t> kEnds{0x5645c8};            // the streamer's ends to wait for
constexpr Var<u32> kRows{0x5645cc}, kOffsets{0x5645d0};
constexpr u32 kNameAt = 0x5645d4;                // the file's name
constexpr Var<Event> kCurrent{0x564654}, kNext{0x564658};
constexpr Var<u32> kMap{0x56465c}, kNodes{0x564660}, kPathStream{0x564664};
constexpr Var<u32> kPathRestore{0xa09b2c};

// Its errors' source, and the functions' names.
constexpr u32 kPathFile = 0x54a8b8;
constexpr Where kInitError{kPathFile, 0x54a8c8}, kStartError{kPathFile, 0x54a98c};
constexpr Where kControlError{kPathFile, 0x54a9d4}, kEventError{kPathFile, 0x54aa48};
constexpr Where kInterruptError{kPathFile, 0x54aaa8};

// What it calls of the streamer's (endsSeen, bufferedTime, queueStreamFile,
// interruptStream, setUpStreamerWith, restoreStreamer, scheduleTask,
// unscheduleTask) is a rewrite too, called as C++.

// Its answers: before SNDinit or SNDpathinit; set up already; the map's magic
// and version; the streamer would not.
constexpr int32_t kNoPathfinder = -14, kSetUp = -1, kNoMap = -7, kBadVersion = -11, kStreamerRefused = -18;
constexpr u32 kMagic = 0x78444650;  // 'PFDx'

uint8_t byteAt(App* app, u32 at) { return app->getMemory<uint8_t>(at); }

/* The node `node`'s offset in the file (big-endian in the map). */
u32 nodeOffset(App* app, u32 node)
{
    const u32 v = app->getMemory<u32>(kOffsets(app) + 4 * node);
    return v >> 24 | (v >> 8 & 0xff00) | (v << 8 & 0xff0000) | v << 24;
}

u32 nodeAt(App* app, u32 node) { return kNodes(app) + node * kNodeSize; }

/* The node playing. */
u32 playing(App* app) { return u32(int32_t(kNode(app))); }

/* The node event `event` leads to from the node playing. */
u32 nodeAfter(App* app, u32 event)
{
    const u32 row = record<Node>(app, nodeAt(app, playing(app))).row;
    return byteAt(app, kRows(app) + u32(imul(int32_t(byteAt(app, kMap(app) + 7)), int32_t(row))) + event);
}

/* No event, none after it. */
void clearEvents(App* app)
{
    kCurrent.set(app, kNoEvent);
    kNext.set(app, kNoEvent);
}

/* 0x4e6be0's: on to the next node -- the event's, or the branch the controller
 * falls in -- and its stretch queued; the task gone once a node without
 * branches plays with no event.  The node's offset among the nodes (or
 * removeSystemTask's). */
int32_t stepOn(App* app)
{
    if (kCurrent(app).event >= 0)
    {
        kNode.set(app, int16_t(nodeAfter(app, u32(int32_t(kCurrent(app).event)))));
        kCurrent.set(app, kNext(app));
        kNext.set(app, kNoEvent);
    }
    else
    {
        const u32 node = nodeAt(app, playing(app));
        const int32_t controller = kController(app);
        for (u32 i = 0; i < record<Node>(app, node).branches; ++i)
        {
            const Branch& branch = record<Branch>(app, node + sizeof(Node) + sizeof(Branch) * i);
            if (controller >= branch.low && controller <= branch.high)
            {
                kNode.set(app, int16_t(branch.node));
                break;
            }
        }
    }
    kEnds.set(app, kEnds(app) + 1);
    queueStreamFile(app, kNameAt, nodeOffset(app, playing(app)));
    u32 result = playing(app) * kNodeSize;
    if (record<Node>(app, kNodes(app) + result).branches == 0 && kCurrent(app).event < 0)
    {
        result = unscheduleTask(app, SystemTask::Pathfinder);
    }
    return int32_t(result);
}

/* 0x4e6d68's: Pathfinder's system task: once the streamer has seen the ends
 * waited for and holds less than the time wanted, the next node.  0. */
int32_t runPathTask(App* app)
{
    const u32 ends = endsSeen(app);
    if (int32_t(ends) < kEnds(app))
        return 0;
    const u32 wanted = kWaitTime(app);
    const int32_t buffered = bufferedTime(app);
    if (buffered < int32_t(wanted))
        stepOn(app);
    return 0;
}

}  // namespace

/* 0x4e6dc8's (SNDpathinit): Pathfinder set up on map `map`.  0; -14 before
 * SNDinit, -1 when set up already, -7 for no map, -11 for its version. */
int32_t pathInit(App* app, u32 map)
{
    if (kInited(app) == 0)
        return kNoPathfinder;
    if (kMap(app) != 0)
    {
        fail(app, kInitError, 0xed, {0x54a8d4});
        return kSetUp;
    }
    kMap.set(app, map);
    if (app->getMemory<u32>(map) != kMagic)
    {
        fail(app, kInitError, 0xf9, {0x54a91c});
        return kNoMap;
    }
    if (byteAt(app, map + 4) != 0)
    {
        fail(app, kInitError, 0x103, {0x54a950});
        return kBadVersion;
    }
    kNodes.set(app, map + 0xc);
    const u32 rows = map + 0xc + byteAt(app, map + 6) * kNodeSize;
    kRows.set(app, rows);
    kPathRestore.set(app, u32(Restore::Path));
    kOffsets.set(app, rows + byteAt(app, map + 0xb) * byteAt(app, map + 7));
    return 0;
}

/* 0x4e6f0c's (SNDpathstartstream): the music started on CD stream `stream`
 * from the file named `name`, its first node's stretch queued, `time` buffered
 * ahead; Pathfinder's task and hook set.  0, -14 before SNDinit or
 * SNDpathinit. */
int32_t startPathStream(App* app, u32 stream, const char* name, u32 time)
{
    if (kInited(app) == 0)
        return kNoPathfinder;
    if (kPathRestore(app) == 0)
    {
        fail(app, kStartError, 0x1a5, {0x54a9a0});
        return kNoPathfinder;
    }
    kPathStream.set(app, stream);
    kBufTime.set(app, uint16_t(time));
    kWaitTime.set(app, uint16_t(time));
    clearEvents(app);
    kController.set(app, 0);
    kNode.set(app, int16_t(byteAt(app, kMap(app) + 5)));
    kEnds.set(app, int32_t(endsSeen(app)));
    // The name goes into the game's own buffer, which the queued file is then named by.
    for (u32 i = 0;; ++i)
    {
        const uint8_t c = uint8_t(name[i]);
        app->getMemory<uint8_t>(kNameAt + i) = c;
        if (c == 0)
            break;
    }
    kEnds.set(app, kEnds(app) + 1);
    // The play's options made by default, for the stream's setup.
    PlayOptions options;
    playDefaults(options);
    setUpStreamerWith(app, kPathStream(app), options);
    queueStreamFile(app, kNameAt, nodeOffset(app, playing(app)));
    scheduleTask(app, SystemTask::Pathfinder, 0, 1);
    return 0;
}

/* 0x4e705c's (SNDpathcontrol): the controller to `value` (0 to 127).  0; -14
 * before SNDinit or SNDpathinit, -8 out of range. */
int32_t pathControl(App* app, int32_t value)
{
    if (kInited(app) == 0)
        return kNoPathfinder;
    if (kPathRestore(app) == 0)
    {
        fail(app, kControlError, 0x23a, {0x54a9e4});
        return kNoPathfinder;
    }
    if (value < 0 || value > 0x7f)
    {
        fail(app, kControlError, 0x243, {0x54aa14});
        return kNoSound;
    }
    kController.set(app, int8_t(value));
    return 0;
}

/* 0x4e70fc's (SNDpathevent): event `event` of kind `kind`: kind 1 at once
 * (the one after it dropped), another after an event of kind 1, else in its
 * place.  0; -14 before SNDinit or SNDpathinit, -8 for no such event. */
int32_t pathEvent(App* app, int32_t event, int32_t kind)
{
    if (kInited(app) == 0)
        return kNoPathfinder;
    if (kPathRestore(app) == 0)
    {
        fail(app, kEventError, 0x2d0, {0x54aa58});
        return kNoPathfinder;
    }
    if (event < 0 || event >= int32_t(byteAt(app, kMap(app) + 7)))
    {
        fail(app, kEventError, 0x2d9, {0x54aa84});
        return kNoSound;
    }
    const Event asked{int16_t(event), uint16_t(kind)};
    if (kind == 1)
    {
        kCurrent.set(app, asked);
        kNext.set(app, kNoEvent);
    }
    else if (kCurrent(app).kind == 1)
        kNext.set(app, asked);
    else
        kCurrent.set(app, asked);
    return 0;
}

/* 0x4e7208's (SNDpatheventinterrupt): the stream cut over at once to the
 * node event `event` leads to.  0; -14 before SNDinit or SNDpathinit, -8 for
 * no such event, -18 when the streamer would not. */
int32_t pathEventInterrupt(App* app, int32_t event)
{
    if (kInited(app) == 0)
        return kNoPathfinder;
    if (kPathRestore(app) == 0)
    {
        fail(app, kInterruptError, 0x303, {0x54aac0});
        return kNoPathfinder;
    }
    if (event < 0 || event >= int32_t(byteAt(app, kMap(app) + 7)))
    {
        fail(app, kInterruptError, 0x30c, {0x54aaf8});
        return kNoSound;
    }
    enterAudio(app);
    const u32 node = nodeAfter(app, u32(event));
    const int32_t refused = interruptStream(app, kNameAt, nodeOffset(app, node));
    if (refused != 0)
    {
        leaveAudio(app);
        return kStreamerRefused;
    }
    kEnds.set(app, int32_t(endsSeen(app)));
    kNode.set(app, int16_t(node));
    clearEvents(app);
    leaveAudio(app);
    return 0;
}

/* 0x4e7388's (SNDpathrestore): Pathfinder done with: the streamer restored,
 * its task and hook gone.  0, -14 when not set up. */
int32_t pathRestore(App* app)
{
    if (kInited(app) == 0 || kPathRestore(app) == 0)
        return kNoPathfinder;
    restoreStreamer(app);
    unscheduleTask(app, SystemTask::Pathfinder);
    kMap.set(app, 0);
    kPathRestore.set(app, 0);
    return 0;
}

/* 0x4e6d68: Pathfinder's system task (runPathTask), as the tasks' run calls
 * it. */
int32_t pathfinderTask(App* app)
{
    return runPathTask(app);
}

}  // namespace stream
}  // namespace port
}  // namespace nfs3hp
