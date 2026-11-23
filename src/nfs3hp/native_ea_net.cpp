#include "game_settings.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_net.h"
#include "native_ea_threads.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_glue.h"
#include "native_frontend_netsession.h"
#include "native_frontend_netlibrary.h"
#include "native_frontend_netlinks.h"
#include "native_frontend_eashapes.h"
#include "native_game.h"
#include "native_arena.h"
#include "net_ids.h"
#include "native_raceload.h"
#include "crt.h"
#include "port_snd_stream_calls.h"
#include "os_threads.h"
#include <lib/app.h>

#include <SDL3/SDL.h>

#include <cstring>
#include <optional>

/* EA's network layer under the menus: packets sent, NET and CONN, the queues, LAYER.  The game's code calls each by the name it has here.
 *
 * The game's side (0x49ecb0 to 0x4a6690): the network's state is at
 * 0x7a2274 to 0x7a25b4 -- the machines in the game (their count in
 * 0x7a2274's high word, their connections from 0x7a21f0 on, machine 0 this
 * one), the player each machine is (8 words at 0x7a227a), what each player's
 * machine is doing (8 words at 0x7a22ca), the network's kind (0x7a22e4: 1 a
 * host's network, 2 two machines over a modem or cable, whose packets go
 * through the link's function at 0x7a21b8), this machine the host
 * (0x7a22da), the connection lost (0x7a22dc, 0x7a22de), the game under way
 * (0x7a22e0 3), and 7 connections of 0x6c bytes from 0x7a22e8 -- the host's
 * to a client, or a client's (the first) to its host.  A packet goes to one
 * machine's connection, or to all of them, tried again 9 times (a sleep a
 * little longer each time) before the connection counts as lost; a machine
 * lost while the game is under way is told to the others (packet 0xe).  The
 * game's NET object is at 0x7a0390 (its functions at [+4], a player's check
 * at [+8], its game at [+0xc]); the game's sessions, 0x2c bytes each, at
 * 0x55e734 ([0x55e718] of them, the current one's id at 0x55e71c).
 *
 * EA's side: NET_ (0x4f4f50 to 0x4f5040) traces its call when [0x566de0]
 * says so, and calls the NET object's function; CONN (cmn\connect.c) closes
 * and restores the connections, kept in the queues at 0x9f260c and 0x9f2628
 * (0x9f25f0: the players NET_endgame looks for); a connection's +4 is its
 * functions (+8 send, +0xc whether it counts, +0x10 close), +0x10 it open,
 * +0x24 it up, +0x30 the queue of its layers.  The queues (cmn\queue.c) are
 * 0x1c bytes: +0 how many, +4 flags (1 changed, 2 its lock its own), +8 the
 * first element, +0xc the last, +0x10 and +0x14 a priority's function and
 * its argument, +0x18 the lock (a critical section; 0 an uninitialized
 * queue, reported); an element's first dword is the next.  LAYER
 * (cmn\layer.c) hands a packet -- pieces of {length, address} -- down a
 * connection's layers from the top, each layer's packer (+4, its data +0xc)
 * calling the next; under the last the pieces are gathered into one block
 * ('FILTER') and sent by the connection's own send.
 *
 * Not network code, but in the range: EA's unpackers that the game's
 * unpacker (0x4f2560) picks by a file's first two bytes -- Huffman with
 * runs (0x30fb to 0x35fb, the 0x32fb and 0x34fb kinds delta coded after),
 * runs of bytes and nibbles (0x4afb), DXT1 blocks to 16-bit pixels (0x18fb)
 * and byte pairs (0x46fb, 0x47fb), the last with its tables in its own frame
 * and their addresses at 0xa0b030 to 0xa0b040.
 *
 * The network's functions are typed cores, called as C++, each giving back
 * what its callers read.  The
 * packets this file sends itself (a machine gone, the network closed) are its
 * own bytes, handed down as host pointers: a packet goes down the layers as
 * pieces of {length, bytes} and is gathered into the game's 'FILTER' block,
 * which the connection's send takes.  The connections', NET's and the queues'
 * functions are called as C++ by the number (net_ids.h) the records the game keeps
 * hold.  The link's function (the NPS DLL's, which the port never loads) and a
 * layer's packer (no layer is ever added) are never there, so never called.  Other files' typed functions are called as C++
 * (their headers).
 *
 * The unpackers are typed too: the byte pairs' tables and Huffman's (0x50ed50)
 * are each call's own; Huffman's are read on every call, and a run's count
 * writes over one of them as the code's does. */
namespace nfs3hp
{

/* The port's trace of what is sent (native_vertices.cpp), before 0x51d810, as its thunk has it. */
bool commSendTrace(nfs::App* app, nfs::u32 connection, nfs::u32 packet, nfs::u32 length);

namespace ea
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;
using App = nfs::App;

// Where an Error is from: the file, the function, the line.
constexpr u32 kWhereFile = 0x552190, kWhereFunction = 0x552194, kWhereLine = 0x552198;
// The game's network: its sessions -- how many, the current one's id, the
// first one's id and its flag (0x2c bytes each, 11 dwords) -- the game
// ending, its lock.
constexpr u32 kSessionCount = 0x55e718, kSessionId = 0x55e71c, kSessionIds = 0x55e734, kSessionFlags = 0x55e738;
constexpr u32 kSessionBytes = 0x2c, kSessionWords = 11;
constexpr u32 kEnding = 0x55e860, kEndingLock = 0x55e864;
// The NET object; the connections left (7 of them), the links open.
constexpr u32 kNet = 0x7a0390, kPendingPlayers = 0x7a02e8, kLinksOpen = 0x7a01e0;
// The NET object's kind (its +4) and its transport's (its +8, the one number for both); of the kind's
// functions the game shut, ended, a player killed.
constexpr u32 kNetKind = 4, kNetTransport = 8;
enum class NetSlot { ShutGame, EndGame, KillPlayer };
// The machines' connections, their count (the high word), the players' machines.
constexpr u32 kMachines = 0x7a21f0, kMachineCount = 0x7a2274, kMachinePlayers = 0x7a227a;
constexpr u32 kSetUp = 0x7a2276, kInputNotSent = 0x7a2290, kStateBlock = 0x7a2294, kStateChanged = 0x7a2296;
constexpr u32 kPlayerStates = 0x7a22ba, kMachineStates = 0x7a22ca;
constexpr u32 kStateBlockBytes = 0x26, kStatesBytes = 0x10;
constexpr u32 kNetworkHost = 0x7a22da, kConnectionLost = 0x7a22dc, kConnectionLostToo = 0x7a22de;
constexpr u32 kGameState = 0x7a22e0, kNetworkKind = 0x7a22e4, kConnections = 0x7a22e8;
// The network's kinds: a host's, two machines' over the link; the game
// under way; a machine gone, in its state.
constexpr u32 kHostNetwork = 1, kLinked = 2, kUnderWay = 3;
constexpr u16 kMachineGone = 2;
// A connection: its layer (+4: what its send and close are, and whether it counts), it open, it up, its
// layers' queue, its player; 0x6c bytes each of the 7.
constexpr u32 kConnectionLayer = 4, kConnectionOpen = 0x10, kConnectionUp = 0x24, kConnectionLayers = 0x30;
constexpr u32 kConnectionPlayer = 0x34, kConnectionBytes = 0x6c, kConnectionCount = 7;
// A packet tried again 9 times before the connection counts as lost.
constexpr u32 kTries = 9;
// The packets: a machine left (0xe, the machines' states after it, 0x12
// bytes), the network closed (4, its word 0xc after a byte, 4 bytes), the
// input (6).
constexpr u8 kMachineLeftPacket = 0xe, kClosedPacket = 4, kInputPacket = 6;
constexpr u32 kMachineLeftBytes = 0x12, kClosedBytes = 4;
constexpr u16 kClosedWord = 0xc;
// EA's: the trace's level; the connections restored; the open connections.
constexpr u32 kTraceLevel = 0x566de0, kRestoring = 0x566df4, kOpenCount = 0x566df8;
// The queues: the players, the connections, those closing.
constexpr u32 kPlayersQueue = 0x9f25f0, kConnectionsQueue = 0x9f260c, kClosingQueue = 0x9f2628;
// A queue: its count (+0), flags, first and last, a priority's function,
// its lock, the layer last handed on (a queue of layers).
constexpr u32 kQueueFlags = 4, kQueueFirst = 8, kQueueLast = 0xc, kQueuePriority = 0x10;
constexpr u32 kQueueLock = 0x18, kQueueLayer = 0x1c;
constexpr u8 kQueueChanged = 1, kOwnLock = 2;
// Where the byte pairs write to and read from.
constexpr u32 kPairOut = 0xa0b030, kPairIn = 0xa0b038;
// The game's strings: NET's, CONN's, the queues', LAYER's; the Errors' lines.
constexpr u32 kShutGameName = 0x54d138, kEndGameName = 0x54d158, kKillPlayerName = 0x54d174;
constexpr u32 kConnectC = 0x54d194, kRestoreName = 0x54d1a4, kNotRemoved = 0x54d1b4;
constexpr u32 kQueueC = 0x54fbb8, kUninitialized = 0x54fbcc, kQfreeName = 0x54fc00, kQremoveName = 0x54fc34;
constexpr u32 kQlengthName = 0x54fc3c, kQpositionName = 0x54fc44, kQfindindexName = 0x54fc78;
constexpr u32 kLayerC = 0x550194, kLayerSendName = 0x5501a0, kFilterName = 0x5501ac;
constexpr u32 kCallPackerName = 0x5501cc, kFindFailed = 0x5501e0;
constexpr u32 kRestoreLine = 0xdb, kQfreeLine = 0xf0, kQremoveLine = 0x21c, kQlengthLine = 0x245;
constexpr u32 kQpositionLine = 0x271, kQfindindexLine = 0x30f, kLayerSendLine = 0x2d, kCallPackerLine = 0x63;
u16 word16(App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

void putWord16(App* app, u32 address, u16 value)
{
    app->getMemory<u16>(address) = value;
}

/* `count` bytes from `from` to `to`, as rep movsd and rep movsb copy them: a
 * dword at a time, then the bytes left. */
void copyMemory(App* app, u32 to, u32 from, u32 count)
{
    for (u32 n = count >> 2; n != 0; --n, to += 4, from += 4)
        put(app, to, at(app, from));
    for (u32 n = count & 3; n != 0; --n, ++to, ++from)
        putByte(app, to, byte(app, from));
}

/* An Error from `file`'s `function` at `line` (set where Error reads them,
 * in that order), its words, the format first; `result` the answer the function gives
 * over.  Error leaves that value as it was: it is the result. */
u32 reportError(App* app, u32 file, u32 function, u32 line, u32 result,
                                 std::initializer_list<u32> words)
{
    put(app, kWhereFile, file);
    put(app, kWhereFunction, function);
    put(app, kWhereLine, line);
    arena::Words more({});
    for (const u32* word = words.begin() + 1; word < words.end(); ++word)
        more.word[more.count++] = *word;
    ea::error(app, *words.begin(), more);
    return result;  // Error keeps the value as the code handed it over
}

/* The queue `queue` uninitialized, as the queues report one in `function`
 * at `line`: its address and the function's name; the queue is the answer. */
u32 reportUninitialized(App* app, u32 queue, u32 function, u32 line)
{
    return reportError(app, kQueueC, function, line, queue, {kUninitialized, function, queue});
}

/* A NET object's function by its kind (its +4: what initService takes from the list 0x4f63d0 and 0x4f7830
 * make), the NET object and the argument as the call loads them: the game shut, ended, a player killed -- the
 * IPX gathering's, or TCP's, which does nothing for each. */
u32 netFunction(App* app, netid::Kind kind, NetSlot slot, u32 net, u32 argument)
{
    if (kind == netid::Kind::Ipx)
    {
        switch (slot)
        {
        case NetSlot::ShutGame:
            return frontend::netlinks::gatherCloseGame(app, net, argument);
        case NetSlot::EndGame:
            return frontend::netlinks::gatherLeave(app, net);
        case NetSlot::KillPlayer:
            return frontend::netlinks::gatherKillPlayer(app, net, argument);
        }
    }
    else if (kind == netid::Kind::Tcp)
    {
        return frontend::netlibrary::returnZero(app);
    }
    return 0;
}

/* A NET object's check of a player (by its transport, its +8: IPX's compares the nodes, TCP's the
 * addresses): the two addresses `player` and `third` compared. */
u32 checkFunction(App* app, netid::Kind transport, u32 player, u32 third)
{
    switch (transport)
    {
    case netid::Kind::Ipx:
        return frontend::netsession::sameNode(app, player, third);
    case netid::Kind::Tcp:
        return frontend::ealibrary::tcpSameAddress(app, player, third);
    case netid::Kind::None:
        break;
    }
    return 0;
}

/* A queue's priority (+0x10): what qinit and qinitpeer set, the element itself for their callers' default,
 * eamisc's sort key and the reliable layer's packet order. */
u32 priorityOf(App* app, u32 priority, u32 element)
{
    return frontend::netlibrary::queueKeyOf(app, priority, element);
}

/* A connection's send by its layer (its +4: what 0x4f5130 sets), the connection, the block and its length as
 * the call loads them.  What the send gives back; nothing else of it is read. */
u32 connectionSend(App* app, netid::Layer layer, u32 connection, u32 block, u32 length)
{
    switch (layer)
    {
    case netid::Layer::Unreliable:
        return frontend::netlinks::unreliableSend(app, connection, block, length);
    case netid::Layer::Reliable:
        // The port's trace first, which may take the call (and answers the connection as it came).
        if (nfs3hp::commSendTrace(app, connection, block, length))
            return connection;
        return frontend::netlinks::packetSubmit(app, connection, block, length);
    case netid::Layer::Tcp:
        return frontend::netlibrary::tcpSendConnection(app, connection, block, length);
    case netid::Layer::None:
        break;
    }
    return 0;
}

/* Its close, asked with the connection. */
u32 connectionClose(App* app, netid::Layer layer, u32 connection)
{
    switch (layer)
    {
    case netid::Layer::Unreliable:
        return frontend::netlinks::unreliableClose(app, connection);
    case netid::Layer::Reliable:
        return frontend::netlinks::packetClose(app, connection);
    case netid::Layer::Tcp:
        return frontend::netlibrary::tcpCloseConnection(app, connection);
    case netid::Layer::None:
        break;
    }
    return 0;
}
}  // namespace

namespace
{

/* The connection `index` of the 7. */
constexpr u32 connectionAt(u32 index)
{
    return kConnections + index * kConnectionBytes;
}

/* The sleep before try `tries` + 1 of a packet, in milliseconds. */
constexpr u32 retryWait(u32 tries)
{
    return tries * 50 + 10;
}

/* 0x49f1c0: the index of the session whose id is `id`, of [0x55e718], or -1. */
u32 findSession(App* app, u32 id)
{
    for (u32 session = 0; s32(session) < s32(at(app, kSessionCount)); ++session)
        if (at(app, kSessionIds + session * kSessionBytes) == id)
            return session;
    return 0xffffffff;
}

/* Session `session`'s flag; -1's is the dword before the first's id. */
u32 sessionFlag(App* app, u32 session)
{
    return at(app, kSessionFlags + session * kSessionBytes);
}

}  // namespace

/* 0x4a6650: the number of the machine whose connection is `connection` -- 1
 * up to the machines' count (0x7a2274's high word, signed) -- or -1; -1 for
 * none. */
u32 machineOf(App* app, u32 connection)
{
    if (connection == 0)
        return 0xffffffff;
    for (u32 machine = 1;; ++machine)
    {
        if (s32(machine) >= s32(at(app, kMachineCount)) >> 16)
            return 0xffffffff;
        if (at(app, kMachines + machine * 4) == connection)
            return machine;
    }
}

namespace
{

/* 0x4a6690: the machine whose player is `player`, of the 8 (0x7a227a), or -1. */
u32 machineOfPlayer(App* app, u16 player)
{
    for (u32 machine = 0; machine < 8; ++machine)
        if (word16(app, kMachinePlayers + machine * 2) == player)
            return machine;
    return 0xffffffff;
}

/* 0x4f4c50: NET's trace of the call named `name`, when [0x566de0] is 1 or
 * more: the network's message (0x512180, stdcall) with its name,
 * 0, 0, 0 and 0, 0 on the stack.  The result: the message's,
 * or the name untraced. */
u32 traceNet(App* app, u32 name)
{
    if (s32(at(app, kTraceLevel)) < 1)
        return name;
    const u32 result = frontend::netlibrary::commEvent(app, name, 0u, 0u, 0u, 0u, 0u);
    return result;
}

/* The NET object `net`'s function at `slot` of its functions, traced as
 * `name` first, asked with `argument`; what it gives back. */
u32 callNet(App* app, u32 net, u32 name, NetSlot slot, u32 argument)
{
    traceNet(app, name);
    return netFunction(app, netid::Kind(at(app, net + kNetKind)), slot, net, argument);
}

/* 0x4f5040: whether the player `player` is the NET object `net`'s: its check function (the
 * object's) asked with the object's game, and `third`, which it reads (two addresses compared).
 * No trace. */
u32 checkNetPlayerWith(App* app, u32 net, u32 player, u32 third)
{
    return checkFunction(app, netid::Kind(at(app, net + kNetTransport)), player, third);
}

/* 0x50dc00: the element `n` + 1 past `element` -- its next, and on -- or 0
 * past the last. */
u32 nth(App* app, u32 element, u32 n)
{
    element = at(app, element);
    if (element != 0)
    {
        for (;;)
        {
            --n;
            if (n == 0xffffffff)
                break;
            element = at(app, element);
            if (element == 0)
                break;
        }
    }
    return element;
}

/* 0x50dc20: the element `element` taken out of the queue `queue`, its lock
 * not taken (qremove's): the count one fewer, the first or the last moved
 * past it; taken out, its next 0 and the queue's flag 1 (changed) set.  1 if
 * it was there, else 0. */
u32 unlink(App* app, u32 queue, u32 element)
{
    u32 found = 0;
    const u32 count = element != 0 ? at(app, queue) : 0;
    if (count != 0)
    {
        const u32 first = at(app, queue + kQueueFirst);
        if (element == first)
        {
            found = 1;
            const u32 last = at(app, queue + kQueueLast);
            put(app, queue, count - 1);
            if (first == last)
            {
                put(app, queue + kQueueFirst, 0);
                put(app, queue + kQueueLast, at(app, queue + kQueueFirst));
            }
            else
            {
                put(app, queue + kQueueFirst, at(app, first));
            }
        }
        else
        {
            u32 before = first;
            if (at(app, first) != 0)
            {
                while (element != at(app, before))
                {
                    before = at(app, before);
                    if (at(app, before) == 0)
                        break;
                }
            }
            const u32 next = at(app, before);
            if (next != 0 && element == next)
            {
                found = 1;
                put(app, queue, at(app, queue) - 1);
                put(app, before, at(app, next));
                if (element == at(app, queue + kQueueLast))
                    put(app, queue + kQueueLast, before);
            }
        }
    }
    if (found != 0)
    {
        put(app, element, 0);
        putByte(app, queue + kQueueFlags, byte(app, queue + kQueueFlags) | kQueueChanged);
    }
    return found;
}

/* 0x50dde0, EA's qfree: the queue's lock let go -- freed (0x4eb360) if it is
 * its own -- and forgotten; an Error for a queue uninitialized.  The result:
 * the queue, or what Error or the lock's freeing left. */
u32 freeQueueLock(App* app, u32 queue)
{
    u32 result = queue;
    if (at(app, queue + kQueueLock) == 0)
    {
        result = reportUninitialized(app, queue, kQfreeName, kQfreeLine);
    }
    if ((byte(app, queue + kQueueFlags) & kOwnLock) != 0)
    {
        const auto freed = ea::lockFreed(app, at(app, queue + kQueueLock));
        result = freed;
    }
    put(app, queue + kQueueLock, 0);
    return result;
}

/* 0x50e1d0, EA's qlength: how many elements the queue holds; an Error for a
 * queue uninitialized. */
u32 queueLength(App* app, u32 queue)
{
    if (at(app, queue + kQueueLock) == 0)
        reportUninitialized(app, queue, kQlengthName, kQlengthLine);
    return at(app, queue);
}

/* 0x50e150, EA's qremove: the element taken out of the queue under its lock
 * (unlink); 1 if it was there.  Asked for none, what it gives back is
 * `forNone`, the caller's own value. */
u32 removeFromQueue(App* app, u32 queue, u32 element, u32 forNone)
{
    os::locks::enter(app, at(app, queue + kQueueLock));
    if (at(app, queue + kQueueLock) == 0)
        reportError(app, kQueueC, kQremoveName, kQremoveLine, kQremoveName, {kUninitialized, kQremoveName, queue});
    const u32 result = element != 0 ? unlink(app, queue, element) : forNone;
    os::locks::leave(app, at(app, queue + kQueueLock));
    return result;
}

/* 0x50e220, EA's qposition: under the queue's lock, the index of the
 * element, or -1.  A queue with a priority's function is looked through only
 * as far as the elements whose priority is not above the element's. */
u32 queuePosition(App* app, u32 queue, u32 element)
{
    os::locks::enter(app, at(app, queue + kQueueLock));
    if (at(app, queue + kQueueLock) == 0)
        reportError(app, kQueueC, kQpositionName, kQpositionLine, kQpositionName,
                    {kUninitialized, kQpositionName, queue});
    u32 index = 0;
    bool found = false;
    if (element != 0)
    {
        const u32 priority = at(app, queue + kQueuePriority);
        u32 current = at(app, queue + kQueueFirst);
        // The element's own priority, none without the function.
        u32 elementsPriority = 0;
        if (priority != 0)
        {
            elementsPriority = priorityOf(app, priority, element);
        }
        while (current != 0 && current != element)
        {
            if (priority != 0)
            {
                if (priorityOf(app, priority, current) > elementsPriority)
                    break;
            }
            current = at(app, current);
            ++index;
        }
        found = current == element;
    }
    if (!found)
        index = 0xffffffff;
    os::locks::leave(app, at(app, queue + kQueueLock));
    return index;
}

/* 0x50e470, EA's qfindindex: under the queue's lock, its element `index`
 * (nth past the first), or 0. */
u32 findInQueue(App* app, u32 queue, u32 index)
{
    os::locks::enter(app, at(app, queue + kQueueLock));
    if (at(app, queue + kQueueLock) == 0)
        reportError(app, kQueueC, kQfindindexName, kQfindindexLine, kQfindindexLine,
                    {kUninitialized, kQfindindexName, queue});
    u32 found = at(app, queue + kQueueFirst);
    if (found != 0 && index != 0)
        found = nth(app, at(app, queue + kQueueFirst), index - 1);
    os::locks::leave(app, at(app, queue + kQueueLock));
    return found;
}

/* A piece of a packet handed down the layers: its length and its bytes. */
struct Piece
{
    u32 length;
    const u8* bytes;
};

/* 0x5123b0, EA's LAYER_send: the `count` pieces at `pieces` gathered into one
 * block ('FILTER', the game's allocation) and sent by the connection's own
 * send (the block, its length); the block freed, and what the send gave back. */
u32 gatherAndSend(App* app, u32 connection, u32 count, const Piece* pieces)
{
    u32 total = 0;
    for (u32 i = 0; s32(i) < s32(count); ++i)
        total += pieces[i].length;
    put(app, kWhereFile, kLayerC);
    put(app, kWhereFunction, kLayerSendName);
    put(app, kWhereLine, kLayerSendLine);
    const auto block = ea::reserved(app, kFilterName, total, 0u);
    u32 to = block;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        // The code's memmove (0x4ea4f0): the piece is not in the block.
        if (pieces[i].length != 0)
            std::memcpy(&app->getMemory<u8>(to), pieces[i].bytes, pieces[i].length);
        to += pieces[i].length;
    }
    const u32 sent = connectionSend(app, netid::Layer(at(app, connection + kConnectionLayer)), connection, block, total);
    ea::purgeBlock(app, block);
    return sent;
}

/* 0x512530, EA's LAYER_callpacker: the packet -- `count` pieces at `pieces`
 * -- on the connection handed to layer `layer` of the queue `layers` (its
 * index noted at the queue's +0x1c): its packer (stdcall, with its data, the
 * queue on the stack) -- an Error, and the packer read from an element 0,
 * when qfindindex finds none.  Past the layers, sent (gatherAndSend).  What the
 * send gives back. */
u32 callPacker(App* app, u32 connection, u32 layer, u32 count, const Piece* pieces,
                               u32 layers)
{
    bool down = false;
    if (s32(layer) >= 0)
    {
        down = layer < queueLength(app, layers);
    }
    if (!down)
        return gatherAndSend(app, connection, count, pieces);
    put(app, layers + kQueueLayer, layer);
    const u32 element = findInQueue(app, layers, layer);
    if (element == 0)
        reportError(app, kLayerC, kCallPackerName, kCallPackerLine, kCallPackerName, {kFindFailed});
    // A layer's packer: nothing adds a layer to a connection's queue (connInitFilter makes it empty), so there is
    // none to call.
    return 0;
}

/* 0x512630: the packet -- `count` pieces at `pieces` -- on the connection
 * handed to the top layer of the queue `layers` (callPacker, its last). */
u32 packFromTop(App* app, u32 connection, u32 count, const Piece* pieces,
                                u32 layers)
{
    return callPacker(app, connection, queueLength(app, layers) - 1, count, pieces, layers);
}

/* 0x512770: the packet -- `count` pieces at `pieces` -- sent on the
 * connection if it is one and up, down its layers (packFromTop); else 0. */
u32 sendDownLayers(App* app, u32 connection, u32 count, const Piece* pieces)
{
    if (connection == 0 || at(app, connection + kConnectionUp) == 0)
        return 0;
    const u32 layers = at(app, connection + kConnectionLayers);
    return packFromTop(app, connection, count, pieces, layers);
}

/* 0x4f5310: a packet of `length` bytes at `packet` sent on the connection
 * through its layers (sendDownLayers, one piece). */
u32 sendOnConnection(App* app, u32 connection, const u8* packet, u32 length)
{
    const Piece piece{length, packet};
    return sendDownLayers(app, connection, 1, &piece);
}

/* 0x5126c0: the connection's queue of layers, if any, let go (qfree), freed
 * and forgotten.  The result: the free's, or the connection. */
u32 freeLayers(App* app, u32 connection)
{
    const u32 layers = at(app, connection + kConnectionLayers);
    if (layers == 0)
        return connection;
    freeQueueLock(app, layers);
    const auto freed = ea::purgeBlock(app, at(app, connection + kConnectionLayers));
    put(app, connection + kConnectionLayers, 0);
    return freed;
}

/* 0x4f5330: the connection closed, if it is one and open: its close;
 * closed, one that counts makes one open connection fewer, the last taking
 * the connections' task (0x4f5110) off (0x4f29b0); its layers freed.  What
 * the close gave back, or 0. */
u32 closeConnection(App* app, u32 connection)
{
    if (connection == 0 || at(app, connection + kConnectionOpen) == 0)
        return 0;
    const netid::Layer layer = netid::Layer(at(app, connection + kConnectionLayer));
    const u32 closed = connectionClose(app, layer, connection);
    if (closed != 0 && netid::layerTurns(layer))
    {
        const u32 open = at(app, kOpenCount);
        if (open != 0)
        {
            put(app, kOpenCount, open - 1);
            if (open - 1 == 0)
                ea::removeTimer(app, u32(netid::LowTimer::PollServices));
        }
    }
    freeLayers(app, connection);
    return closed;
}

/* 0x4f5280, EA's CONN_restore: when connections are restored, each closing
 * connection closed as long as there is a first, then each connection:
 * closed and, if its close left it in the list, removed -- an Error when it
 * was there to remove ("NOT REMOVED FROM LIST BY CLOSE"). */
void restoreConnections(App* app)
{
    if (at(app, kRestoring) == 0)
        return;
    for (;;)
    {
        const u32 closing = findInQueue(app, kClosingQueue, 0);
        if (closing == 0)
            break;
        closeConnection(app, closing);
    }
    for (;;)
    {
        const u32 connection = findInQueue(app, kConnectionsQueue, 0);
        if (connection == 0)
            return;
        closeConnection(app, connection);
        const u32 removed = removeFromQueue(app, kConnectionsQueue, connection, kConnectC);
        if (removed != 0)
            reportError(app, kConnectC, kRestoreName, kRestoreLine, kRestoreLine, {kNotRemoved, connection});
    }
}

/* 0x4f4f90, EA's NET_endgame: the NET object's game ended (its function
 * +0x2c) -- 1 without it when the object is not among the players' queue's. */
u32 endNetGame(App* app, u32 net)
{
    traceNet(app, kEndGameName);
    if (queuePosition(app, kPlayersQueue, net) == 0xffffffff)
        return 1;
    const u32 kind = at(app, net + kNetKind);
    return netFunction(app, netid::Kind(kind), NetSlot::EndGame, net, kind);
}

/* 0x49ecb0: the connection dropped, if it is one and open: closed, its
 * player (its +0x34) killed in the NET game, the machines' states changed
 * and the links open one fewer.  The result: what killing
 * gave back, or the connection. */
u32 dropConnection(App* app, u32 connection)
{
    if (connection == 0 || at(app, connection + kConnectionOpen) == 0)
        return connection;
    closeConnection(app, connection);
    const u32 killed = callNet(app, kNet, kKillPlayerName, NetSlot::KillPlayer, connection + kConnectionPlayer);
    const u32 links = at(app, kLinksOpen);
    putWord16(app, kStateChanged, 1);
    put(app, kLinksOpen, links - 1);
    return killed;
}

/* 0x49f550: the player `player` forgotten among the 7 pending (0x7a02e8)
 * unless the current session's flag is set: each pending one cleared when
 * the NET object's check says the player asked about is the pending
 * one (which the check compares with it).  The result:
 * 0 once a check was made, else the session's dword index. */
u32 forgetPending(App* app, u32 player)
{
    const u32 session = findSession(app, at(app, kSessionId));
    u32 result = session * kSessionWords;
    if (sessionFlag(app, session) != 0)
        return result;
    for (u32 i = 0; i < kConnectionCount; ++i)
    {
        if (at(app, kPendingPlayers + i * 4) == 0)
            continue;
        const u32 its = checkNetPlayerWith(app, kNet, player, at(app, kPendingPlayers + i * 4));
        result = 0;
        if (its != 0)
            put(app, kPendingPlayers + i * 4, 0);
    }
    return result;
}

u32 packetSentTo(App* app, u32 connection, const u8* packet, u32 length);

/* 0x49ecf0: machine `machine` gone: its pending player forgotten (its
 * connection's +0x34); then, unless the game is ending and for machines 0
 * to 7, under the ending's lock, a machine whose state was 0 marked gone and
 * the others told: packet 0xe, the 8 machines' states after it, 0x12 bytes,
 * sent to all.  Its second byte, which the code leaves as its stack had it
 * and no receiver reads (gonePacket reads from the third), is 0. */
u32 announceLeft(App* app, u32 machine)
{
    const auto forgotten = forgetPending(app, at(app, kMachines + machine * 4) + kConnectionPlayer);
    if (at(app, kEnding) != 0 || s32(machine) > 7 || s32(machine) < 0)
        return forgotten;
    const u32 lock = at(app, kEndingLock);
    os::locks::enter(app, lock);
    const u32 state = kMachineStates + machine * 2;
    if (word16(app, state) != 0)
    {
        // The lock's result, or the state's offset the code has there.
        os::locks::leave(app, at(app, kEndingLock));
        return machine * 2;
    }
    putWord16(app, state, kMachineGone);
    os::locks::leave(app, at(app, kEndingLock));
    u8 packet[kMachineLeftBytes] = {};
    packet[0] = kMachineLeftPacket;
    std::memcpy(packet + 2, &app->getMemory<u8>(kMachineStates), kStatesBytes);
    putWord16(app, kStateChanged, 1);
    return packetSentTo(app, 0, packet, kMachineLeftBytes);
}

/* 0x49eed0: the network game ended, if under way on a host's network: the
 * host's open connections dropped; with the game ending and the session's
 * flag, the NET game shut (1); with the flag, the NET game ended; the game
 * no longer ending. */
void endNetwork(App* app)
{
    if (at(app, kGameState) != kUnderWay)
        return;
    if (at(app, kNetworkKind) != kLinked)
    {
        if (word16(app, kNetworkHost) != 0)
        {
            for (u32 i = 0; i < kConnectionCount; ++i)
                if (at(app, connectionAt(i) + kConnectionOpen) != 0)
                    dropConnection(app, connectionAt(i));
            if (at(app, kEnding) != 0 && sessionFlag(app, findSession(app, at(app, kSessionId))) != 0)
                callNet(app, kNet, kShutGameName, NetSlot::ShutGame, 1);
        }
        if (sessionFlag(app, findSession(app, at(app, kSessionId))) != 0)
            endNetGame(app, kNet);
    }
    put(app, kEnding, 0);
}

/* 0x4a5d10: a packet sent over the two machines' link: to machine `machine`
 * -- its +0x34 byte the address -- or with 0 to all, by the link's function
 * (cdecl, 7 words).  The link's function is the NPS DLL's (npsLoadDll fills
 * its slot from the DLL), and the port has no NPS DLL to load: nothing is
 * called; 0, nothing sent. */
u32 sendLinked(App* app)
{
    NFS2_USE(app);
    return 0;
}

/* The connection counts as lost. */
void connectionLost(App* app)
{
    putWord16(app, kConnectionLostToo, 1);
    putWord16(app, kConnectionLost, 1);
}

/* 0x4a60e0: a packet of `length` bytes at `packet` sent to the connection
 * `connection`, or with 0 to all; nothing once the connection is lost.  Over
 * the link (the network's kind 2) by sendLinked.  A client's (or anyone's
 * to all on a network of kind 0) goes to its host's connection: sent,
 * [0x7a2290] is 0; not sent, the input's packet (6) on a host's network
 * leaves [0x7a2290] 1, anything else is tried 9 times more, a sleep before
 * each, and then the connection counts as lost.  A host's to one machine is
 * tried as long as its connection is up, to all to each of the 7 up; a
 * machine still not reached is announced gone while the game is under way
 * (by its number, 0x4a6650), and otherwise the connection counts as lost.
 * What the code leaves as its result. */
u32 packetSentTo(App* app, u32 connection, const u8* packet, u32 length)
{
    u32 result = connection;
    if (word16(app, kConnectionLost) != 0)
        return result;
    const u32 kind = at(app, kNetworkKind);
    if (kind == kLinked)
        return sendLinked(app);
    // The sleep before try `tries` + 1.
    const auto sleep = [&](u32 tries) { ea::sleepFor(app, retryWait(tries)); };
    // The machine of `link` announced gone.
    const auto announce = [&](u32 link) -> u32 {
        const u32 machine = u32(s32(nfs::s16(u16(machineOf(app, link)))));
        return announceLeft(app, machine);
    };
    if (word16(app, kNetworkHost) == 0 || kind == 0)
    {
        if (at(app, kConnections + kConnectionUp) == 0)
            return result;
        auto sent = sendOnConnection(app, kConnections, packet, length);
        if (sent != 0)
        {
            put(app, kInputNotSent, 0);
            return sent;
        }
        result = u32(packet[0]) << 8;
        if (packet[0] == kInputPacket)
        {
            result = at(app, kNetworkKind);
            if (result == kHostNetwork)
            {
                put(app, kInputNotSent, result);
                return result;
            }
        }
        for (u32 tries = 0; at(app, kConnections + kConnectionUp) != 0 && word16(app, kConnectionLost) == 0;)
        {
            sleep(tries);
            sent = sendOnConnection(app, kConnections, packet, length);
            result = sent;
            if (sent != 0)
            {
                put(app, kInputNotSent, 0);
                return result;
            }
            if (s32(++tries) >= s32(kTries))
                break;
        }
        connectionLost(app);
        return result;
    }
    if (connection != 0)
    {
        if (at(app, connection + kConnectionUp) == 0)
            return result;
        auto sent = sendOnConnection(app, connection, packet, length);
        result = sent;
        if (sent != 0)
            return result;
        for (u32 tries = 0; at(app, connection + kConnectionUp) != 0 && word16(app, kConnectionLost) == 0;)
        {
            sleep(tries);
            sent = sendOnConnection(app, connection, packet, length);
            result = sent;
            if (sent != 0)
                return result;
            if (s32(++tries) >= s32(kTries))
                break;
        }
        if (at(app, kGameState) != kUnderWay)
        {
            connectionLost(app);
            return result;
        }
        return announce(connection);
    }
    // To all: each of the 7 up.  The code's flag at its frame's -0xc, which
    // says not to announce or lose, is set 0 and never changed.
    for (u32 index = 0;;)
    {
        const u32 to = connectionAt(index);
        result = index * kConnectionBytes;
        if (at(app, to + kConnectionUp) != 0)
        {
            auto sent = sendOnConnection(app, to, packet, length);
            result = sent;
            if (sent == 0)
            {
                bool reached = false;
                for (u32 tries = 0;;)
                {
                    result = index * 12;
                    if (at(app, to + kConnectionUp) == 0 || word16(app, kConnectionLost) != 0)
                        break;
                    sleep(tries);
                    sent = sendOnConnection(app, to, packet, length);
                    result = sent;
                    reached = sent != 0;
                    if (reached || s32(++tries) >= s32(kTries))
                        break;
                }
                if (!reached)
                {
                    if (at(app, kGameState) == kUnderWay)
                    {
                        const auto told = announce(to);
                        result = told;
                    }
                    else
                    {
                        connectionLost(app);
                    }
                }
            }
        }
        if (nfs::s16(u16(++index)) >= 7)
            return result;
    }
}

}  // namespace

/* 0x4a60e0: a packet of `length` bytes at `packet` sent to the connection `connection`, or with 0 to
 * all (packetSentTo): its result. */
u32 sendPacketTo(App* app, u32 connection, const u8* packet, u32 length)
{
    return packetSentTo(app, connection, packet, length);
}

namespace
{

/* 0x4a6390: the network's state made anew: set up, the state's block, the
 * players' and the machines' states cleared (0x4e070c), this machine the
 * host, the connection not lost, no game under way; with `alsoLostToo`, the
 * second lost flag cleared too.  What the last clearing left. */
u32 resetNetworkState(App* app, u32 alsoLostToo)
{
    putWord16(app, kSetUp, 1);
    ea::clearBytes(app, kStateBlock, kStateBlockBytes);
    ea::clearBytes(app, kPlayerStates, kStatesBytes);
    // What the last clearing leaves is this one's.
    const u32 cleared = ea::clearBytes(app, kMachineStates, kStatesBytes);
    putWord16(app, kNetworkHost, 1);
    putWord16(app, kConnectionLost, 0);
    put(app, kGameState, 0);
    if (alsoLostToo != 0)
        putWord16(app, kConnectionLostToo, 0);
    return cleared;
}

/* 0x4a65e0: the network closed: the game's timers stopped; a host tells the
 * others (packet 4, 4 bytes); the connections restored; the timers stopped
 * again; the network game ended, the race's messages closed, the network's
 * locks freed (0x49a4d0); the network's state made anew, and only this
 * machine's player queued no longer (0x6fd50c).  The packet: 4, a byte the code never writes (its stack's; 0 here,
 * and barrierPacket reads only the word), the word 0xc.  What the last clearing left. */
u32 closeNetworkAt(App* app)
{
    // The game's timers run (0x4e7630) with 0.
    port::stream::runDueTasks(app, 0u);
    if (word16(app, kNetworkHost) != 0)
    {
        u8 packet[kClosedBytes] = {};
        packet[0] = kClosedPacket;
        std::memcpy(packet + 2, &kClosedWord, sizeof kClosedWord);
        packetSentTo(app, 0, packet, kClosedBytes);
    }
    restoreConnections(app);
    port::stream::runDueTasks(app, 0u);
    endNetwork(app);
    raceload::closeAllMessages(app);
    frontend::glue::freeNetworkLocks(app);
    const auto reset = resetNetworkState(app, 0);
    gameSettings(app).networkGame = 0;
    return reset;
}

/* The `n` bytes at `address`, big-endian: the dword read there, its bytes
 * swapped and shifted down, as the code reads them. */
u32 bigEndian(App* app, u32 address, u32 n)
{
    const u32 value = at(app, address);
    const u32 swapped = (value >> 24) | (value >> 8 & 0xff00) | (value << 8 & 0xff0000) | (value << 24);
    return swapped >> ((0x20 - n * 8) & 31);
}

}  // namespace

/* 0x510110: EA's runs (0x4afb; 0x4b31 with a 16-bit length) unpacked from
 * `source` to `to`; the length unpacked, as the header says.  Each code
 * byte: its low 6 bits a count, its top 2 what of: 0 bytes copied, 1 a byte
 * given filled, 2 the last byte filled again (0 before any), 3 a byte given
 * and then nibbles, two to a byte, each under its high nibble.  The fills by
 * the game's memset (0x4e0640) -- the run's table (0x510100) goes to them
 * in this order. */
u32 unpackRuns(App* app, u32 source, u32 to)
{
    constexpr u32 kShortLength = 0x4b31;
    u8 fill = 0;
    u32 total, in;
    if (bigEndian(app, source, 2) == kShortLength)
    {
        total = bigEndian(app, source + 2, 2);
        in = source + 4;
    }
    else
    {
        total = bigEndian(app, source + 2, 3);
        in = source + 5;
    }
    u32 left = total;
    if (s32(total) <= 0)
        return total;
    do
    {
        const u8 code = byte(app, in);
        u32 count = code & 0x3f;
        ++in;
        switch (code >> 6)
        {
        case 0:
            copyMemory(app, to, in, count);
            in += count;
            left -= count;
            to += count;
            break;
        case 1:
            fill = byte(app, in);
            ++in;
            [[fallthrough]];
        case 2:
            crt::memset(app, to, fill, count);
            left -= count;
            to += count;
            break;
        default:
        {
            const u8 given = byte(app, in);
            ++in;
            putByte(app, to, given);
            ++to;
            const u8 high = given & 0xf0;
            left -= count;
            for (--count; s32(count) > 0;)
            {
                const u8 nibbles = byte(app, in);
                --count;
                putByte(app, to, u8(nibbles >> 4 | high));
                ++to;
                ++in;
                if (s32(count) > 0)
                {
                    --count;
                    putByte(app, to, u8((nibbles & 0xf) | high));
                    ++to;
                }
            }
            break;
        }
        }
    } while (s32(left) > 0);
    return total;
}

namespace
{

/* 0x510420: a DXT1 block at `block` unpacked to 4 rows of 4 16-bit pixels
 * at `to`, `pitch` bytes apart: its two colours (5-6-5), and between them
 * two thirds and a third of the way (each channel times 0xaaaa and 0x5556,
 * 16 bits up) -- or, with the first not above the second, half way and 0.
 * The last row's last colour. */
u32 unpackBlock(App* app, u32 to, u32 pitch, u32 block)
{
    constexpr u32 kRed = 0xf800, kGreen = 0x7e0, kBlue = 0x1f;
    constexpr u32 kTwoThirds = 0xaaaa, kOneThird = 0x5556;
    u16 colours[4];
    const u32 first = word16(app, block), second = word16(app, block + 2);
    colours[0] = u16(first);
    colours[1] = u16(second);
    const u32 red0 = first & kRed, green0 = first & kGreen, blue0 = first & kBlue;
    const u32 red1 = second & kRed, green1 = second & kGreen, blue1 = second & kBlue;
    if (first > second)
    {
        colours[2] = u16(((red0 * kTwoThirds + red1 * kOneThird) >> 16 & kRed)
                           | ((green0 * kTwoThirds + green1 * kOneThird) >> 16 & kGreen)
                           | ((blue0 * kTwoThirds + blue1 * kOneThird) >> 16 & kBlue));
        colours[3] = u16(((red1 * kTwoThirds + red0 * kOneThird) >> 16 & kRed)
                           | ((green1 * kTwoThirds + green0 * kOneThird) >> 16 & kGreen)
                           | ((blue1 * kTwoThirds + blue0 * kOneThird) >> 16 & kBlue));
    }
    else
    {
        colours[2] = u16((((red0 << 15) + (red1 << 15)) >> 16 & kRed)
                           | (((green0 << 15) + (green1 << 15)) >> 16 & kGreen)
                           | (((blue1 << 15) + (blue0 << 15)) >> 16 & kBlue));
        colours[3] = 0;
    }
    for (u32 row = 0; row < 4; ++row)
    {
        const u8 codes = byte(app, block + 4 + row);
        const u32 line = to + row * pitch;
        for (u32 pixel = 0; pixel < 4; ++pixel)
            putWord16(app, line + pixel * 2, colours[codes >> (pixel * 2) & 3]);
    }
    return colours[byte(app, block + 7) >> 6];
}

}  // namespace

/* 0x510760: EA's DXT1 image (0x18fb) unpacked from `source` to `to`: its
 * length unpacked (3 bytes, big-endian, at +2) and its width (2 bytes at
 * +6), the blocks after them a row of blocks at a time (unpackBlock).  With
 * `blocksToo` 0 only the length; the length either way. */
u32 unpackDxt(App* app, u32 source, u32 to, u32 blocksToo)
{
    const u32 total = bigEndian(app, source + 2, 3);
    const u32 width = bigEndian(app, source + 6, 2);
    if (blocksToo == 0)
        return total;
    if (s32(total) <= 0)
        return total;
    // A row of pixels' bytes, a row of blocks' (4 rows), the 3 rows after one.
    const u32 pitch = width * 2, blockRow = width * 8, rowsAfter = width * 6;
    u32 block = source + 8, done = 0;
    do
    {
        if (s32(width) > 0)
        {
            u32 x = 0;
            do
            {
                unpackBlock(app, to, pitch, block);
                x += 4;
                to += 8;
                block += 8;
            } while (s32(x) < s32(width));
        }
        done += blockRow;
        to += rowsAfter;
    } while (s32(done) < s32(total));
    return total;
}

namespace
{

/* The byte pairs' tables: each byte's first and second of its pair, and its
 * kind (0 none, 1 the escape, 0xff a pair). */
struct PairTables
{
    u8 lefts[0x100], rights[0x100], kinds[0x100];
};

/* 0x510820: the byte `code` (its low byte) written out ([0xa0b030] on), or
 * -- its kind not 0 -- the pair it stands for: its first byte expanded and
 * then its second.  `code`, or the last pair's second byte, is the result. */
u32 expandPair(App* app, const PairTables& tables, u32 code)
{
    while (tables.kinds[code & 0xff] != 0)
    {
        const u32 pair = code & 0xff;
        expandPair(app, tables, tables.lefts[pair]);
        code = tables.rights[pair];
    }
    const u32 out = at(app, kPairOut);
    putByte(app, out, u8(code));
    put(app, kPairOut, out + 1);
    return code;
}

}  // namespace

/* 0x510870: EA's byte pairs (0x46fb; 0x47fb with 3 bytes more) unpacked
 * from `source` to `to`; the length unpacked, as the header says (0 for
 * none).  After the length: the escape, the pairs' count and each pair's
 * byte and its two (into the call's tables, which the code keeps in its frame
 * and their addresses at 0xa0b034 to 0xa0b040 for 0x510820, the only reader);
 * then bytes -- one of no pair as it is, a pair's expanded (expandPair), the
 * escape and the byte after it as that byte, the escape and 0 the end.  Where
 * it read to is left at 0xa0b038, where it wrote to at 0xa0b030.  A pair's
 * bytes of no pair given are 0 (the code's frame held whatever its stack had
 * there; data that reaches them is not well formed).  The length is the
 * result. */
u32 unpackPairs(App* app, u32 source, u32 to)
{
    constexpr u32 kPairsMore = 0x47fb;
    constexpr u8 kNone = 0, kEscape = 1, kPair = 0xff;
    PairTables tables = {};
    put(app, kPairOut, to);
    if (source == 0)
    {
        put(app, kPairIn, 0);
        return 0;
    }
    u32 in = source + 2;
    if ((u32(byte(app, source)) << 8 | byte(app, source + 1)) == kPairsMore)
        in += 3;
    const u32 total = u32(byte(app, in)) << 16 | u32(byte(app, in + 1)) << 8 | byte(app, in + 2);
    for (u32 i = 0; i < 0x100; ++i)
        tables.kinds[i] = kNone;
    const u8 escape = byte(app, in + 3);
    tables.kinds[escape] = kEscape;
    const u32 pairs = byte(app, in + 4);
    in += 5;
    for (u32 i = 0; s32(i) < s32(pairs); ++i, in += 3)
    {
        const u8 pair = byte(app, in);
        tables.lefts[pair] = byte(app, in + 1);
        tables.rights[pair] = byte(app, in + 2);
        tables.kinds[pair] = kPair;
    }
    put(app, kPairIn, in);
    for (;;)
    {
        in = at(app, kPairIn);
        const u8 c = byte(app, in);
        const u8 kind = tables.kinds[c];
        ++in;
        if (kind == kNone)
        {
            const u32 out = at(app, kPairOut);
            put(app, kPairIn, in);
            putByte(app, out, c);
            put(app, kPairOut, out + 1);
            continue;
        }
        put(app, kPairIn, in);
        if (nfs::s8(kind) < 0)
        {
            expandPair(app, tables, tables.lefts[c]);
            expandPair(app, tables, tables.rights[c]);
            continue;
        }
        const u8 escaped = byte(app, in);
        ++in;
        if (escaped == 0)
            break;
        const u32 out = at(app, kPairOut);
        put(app, kPairIn, in);
        putByte(app, out, escaped);
        put(app, kPairOut, out + 1);
    }
    put(app, kPairIn, in);
    return total;
}

namespace
{

/* EA's Huffman's bits, read from the top: `bits` those not yet taken,
 * left-justified, `left` how many past 16 of them (signed, below 0 once
 * they run short), `word` the bytes read so far, the last at the bottom,
 * `source` the next two.  `bits` is always `word` shifted up 16 - `left`. */
struct HuffBits
{
    App* app;
    u32 source, word, bits, left;

    /* Two bytes more, once `left` is below 0. */
    void refill()
    {
        word = word << 8 | byte(app, source);
        word = word << 8 | byte(app, source + 1);
        source += 2;
        bits = word << ((0 - left) & 31);
        left += 16;
    }

    /* The top `n` bits taken (shifts as the code's, by `n` & 31). */
    u32 take(u32 n)
    {
        const u32 value = bits >> ((0x20 - n) & 31);
        bits <<= n & 31;
        left -= n;
        if (s32(left) < 0)
            refill();
        return value;
    }

    /* A count: 1 and 2 bits as 4 to 7; else 2 + n bits after n 0s and a 1
     * (3 + n where the next 16 bits are all 0), and 1 above them; less 4.
     * `kept` not null (a run's): where the n bits are read from written there,
     * as the code keeps it before reading them. */
    u32 count(u8* kept = nullptr)
    {
        if (s32(bits) < 0)
            return take(3) - 4;
        u32 n = 2;
        if (bits >> 16 == 0)
            while (++n, take(1) == 0)
                ;
        else
        {
            do
            {
                bits += bits;
                ++n;
            } while (s32(bits) >= 0);
            left -= n - 1;
            bits += bits;
            if (s32(left) < 0)
                refill();
        }
        if (kept != nullptr)
        {
            const u32 from = source + 2;
            std::memcpy(kept, &from, 4);
        }
        u32 value;
        if (s32(n) <= 0x10)
            value = take(n);
        else
        {
            const u32 high = take(n - 0x10);
            value = high << 16 | take(0x10);
        }
        return value + (1u << (n & 31)) - 4;
    }
};

/* The tables of 0x50ed50, as the code lays them out in its frame: the
 * symbols taken, the first byte's lookup -- its symbol and its length (0x40 a
 * longer code, 0x60 the clue's) -- the symbols in their codes' order; by
 * length (+ 4 * length) the codes' counts, their limits (16 bits,
 * left-justified), their first's offset in the symbols; the clue's length,
 * the clue.  The 16-bit offset (+0x4c0) is where a run's long count keeps
 * where it reads. */
constexpr u32 kHuffUsed = 0, kHuffLookupSymbols = 0x100, kHuffLookupLengths = 0x200, kHuffSymbols = 0x300;
constexpr u32 kHuffCounts = 0x400, kHuffLimits = 0x440, kHuffOffsets = 0x480, kHuffRunSource = 0x4c0;
constexpr u32 kHuffClueLength = 0x4d0, kHuffClue = 0x540, kHuffTablesBytes = 0x554;
// A lookup's length for the clue's code.
constexpr u8 kHuffClueCode = 0x60;
// The kinds delta coded after: the sums, the sums of the sums.
constexpr u32 kHuffSums = 0x32fb, kHuffSumsOfSums = 0x34fb;

/* The dword of the tables at `offset`. */
u32 huffWord(const u8* f, u32 offset)
{
    u32 value;
    std::memcpy(&value, f + offset, 4);
    return value;
}

void putHuffWord(u8* f, u32 offset, u32 value)
{
    std::memcpy(f + offset, &value, 4);
}

/* The tables `f` read: the clue, the counts of each length from 1 on (their
 * limits and offsets with them) until a count fills the code space, the
 * symbols, and the first byte's lookup. */
void readHuffTables(HuffBits& in, u8* f)
{
    f[kHuffClue] = u8(in.take(8));
    u32 base = 0, total = 0, length = 1, shift = 0xf;
    for (;; ++length, --shift)
    {
        base += base;
        putHuffWord(f, kHuffOffsets + length * 4, base - total);
        const u32 count = in.count();
        base += count;
        total += count;
        putHuffWord(f, kHuffCounts + length * 4, count);
        const u32 limit = count == 0 ? 0 : base << (shift & 31) & 0xffff;
        putHuffWord(f, kHuffLimits + length * 4, limit);
        if (count != 0 && limit == 0)
            break;
    }
    const u32 longest = length;
    putHuffWord(f, kHuffLimits + longest * 4, 0xffffffff);
    std::memset(f + kHuffUsed, 0, 0x100);
    u8 symbol = 0xff;
    for (u32 index = 0; s32(index) < s32(total); ++index)
    {
        // How many not yet taken to skip, past the one before.
        u32 skip = in.count() + 1;
        do
        {
            ++symbol;
            if (f[kHuffUsed + symbol] == 0)
                --skip;
        } while (skip != 0);
        f[kHuffUsed + symbol] = 1;
        f[kHuffSymbols + index] = symbol;
    }
    std::memset(f + kHuffLookupLengths, 0x40, 0x100);
    u32 symbolAt = kHuffSymbols, lookupSymbol = kHuffLookupSymbols, lookupLength = kHuffLookupLengths;
    for (u32 bitsLength = 1, entriesShift = 7; s32(bitsLength) <= s32(longest); ++bitsLength, --entriesShift)
    {
        u32 count = huffWord(f, kHuffCounts + bitsLength * 4);
        if (s32(bitsLength) >= 9)
            break;
        const u32 entries = 1u << (entriesShift & 31);
        while (count-- != 0)
        {
            const u8 symbol = f[symbolAt];
            ++symbolAt;
            u8 entryLength = u8(bitsLength);
            if (f[kHuffClue] == symbol)
            {
                putHuffWord(f, kHuffClueLength, bitsLength);
                entryLength = kHuffClueCode;
            }
            for (u32 entry = 0; s32(entry) < s32(entries); ++entry)
            {
                f[lookupSymbol++] = symbol;
                f[lookupLength++] = entryLength;
            }
        }
    }
}

}  // namespace

/* 0x50ed50: EA's Huffman with runs (0x30fb, 0x32fb and 0x34fb -- each with
 * the packed length too when odd) unpacked from `source` to `to`, its tables
 * read first; the length unpacked, as the header says (0 for no source).  The
 * bits are read from the top, 16 at a time (HuffBits): the clue byte; how
 * many codes of each length, from 1 bit until they fill the code space; the
 * symbols, each as how many not yet taken to skip; then codes -- up to 8
 * bits looked up by their first byte, longer ones by the limits of each
 * length -- each a byte, or the clue's code: then a count, a run of the byte
 * before that long, or with 0 a bit: 1 the end, 0 a byte as it is.  0x32fb's
 * bytes are the sums of those unpacked, 0x34fb's the sums of their sums.  A
 * 16-bit code's offset (the tables' +0x4c0) is where a run's long count
 * keeps where it reads: kept, the game's own clash.  The tables are the
 * call's own (the code keeps them in its frame and reads them every time its
 * one caller asks, with the tables read; what is read of them is what this call wrote).
 * A byte is written before the bits after a short code are read further, a
 * longer code's after, as the code goes. */
u32 unpackHuffman(App* app, u32 source, u32 to)
{
    if (source == 0)
        return 0;
    u8 f[kHuffTablesBytes] = {};
    const u32 start = to;
    HuffBits in{app, source + 4, bigEndian(app, source, 4), 0, 0};
    in.bits = in.word << 16;
    u32 type = in.word >> 16;
    if ((type & 0x100) != 0)
    {
        // The packed length skipped.
        in.word = bigEndian(app, source + 4, 4);
        in.source = source + 8;
        in.left = 8;
        in.bits = in.word << 8;
    }
    type &= ~u32(0x100);
    const u32 high = in.take(8);
    const u32 length = in.take(0x10) | high << 16;
    readHuffTables(in, f);
    for (;;)
    {
        const u8 first = u8(in.bits >> 24);
        const u32 bitsLength = f[kHuffLookupLengths + first];
        if (s32(in.left - bitsLength) >= -0x10)
        {
            // A short code: its byte, then the bits after it.
            putByte(app, to, f[kHuffLookupSymbols + first]);
            ++to;
            in.bits <<= bitsLength & 31;
            in.left -= bitsLength;
            if (s32(in.left) < 0)
                in.refill();
            continue;
        }
        u32 n;
        if (bitsLength == kHuffClueCode)
            n = huffWord(f, kHuffClueLength);
        else
        {
            const u32 top = in.bits >> 16;
            n = 8;
            do
                ++n;
            while (top >= huffWord(f, kHuffLimits + n * 4));
        }
        const u32 code = in.take(n);
        const u8 symbol = f[kHuffSymbols + (code - huffWord(f, kHuffOffsets + n * 4))];
        if (symbol != f[kHuffClue])
        {
            putByte(app, to, symbol);
            ++to;
            continue;
        }
        const u32 run = in.count(f + kHuffRunSource);
        if (run != 0)
        {
            const u8 again = byte(app, to - 1);
            const u32 end = to + run;
            do
                putByte(app, to++, again);
            while (to < end);
            continue;
        }
        if (in.take(1) != 0)
            break;
        putByte(app, to, u8(in.take(8)));
        ++to;
    }
    // The sums.
    const u32 end = start + length;
    u32 sum = 0, sumOfSums = 0;
    if (type == kHuffSums)
        for (u32 at = start; at < end; ++at)
        {
            sum += byte(app, at);
            putByte(app, at, u8(sum));
        }
    else if (type == kHuffSumsOfSums)
        for (u32 at = start; at < end; ++at)
        {
            sum += byte(app, at);
            sumOfSums += sum;
            putByte(app, at, u8(sumOfSums));
        }
    return length;
}

/* ---- The typed cores of native_ea_net.h's list for the game's other code: the
 * functions above. ---- */

u32 sessionIndexOf(App* app, u32 id)
{
    return findSession(app, id);
}

u32 connectionDropped(App* app, u32 connection)
{
    return dropConnection(app, connection);
}

u32 machineLeftAnnounced(App* app, u32 machine)
{
    return announceLeft(app, machine);
}

u32 networkReset(App* app, u32 alsoLostToo)
{
    return resetNetworkState(app, alsoLostToo);
}

u32 networkClosed(App* app)
{
    return closeNetworkAt(app);
}

u32 machineOfPlayerNumber(App* app, u32 player)
{
    return machineOfPlayer(app, u16(player));
}

u32 netCallTraced(App* app, u32 name)
{
    return traceNet(app, name);
}

void connectionsRestored(App* app)
{
    if (at(app, kRestoring) == 0)
        return;
    return restoreConnections(app);
}

u32 queueUnlinked(App* app, u32 queue, u32 element)
{
    return unlink(app, queue, element);
}

u32 queueLockFreed(App* app, u32 queue)
{
    return freeQueueLock(app, queue);
}

u32 queueLengthOf(App* app, u32 queue)
{
    return queueLength(app, queue);
}

void networkGameEnded(App* app)
{
    return endNetwork(app);
}

u32 netGameEnded(App* app, u32 net)
{
    return endNetGame(app, net);
}

u32 netGameShut(App* app, u32 net, u32 how)
{
    return callNet(app, net, kShutGameName, NetSlot::ShutGame, how);
}

u32 netPlayerChecked(App* app, u32 net, u32 player, u32 third)
{
    return checkNetPlayerWith(app, net, player, third);
}

u32 queueRemoved(App* app, u32 queue, u32 element, u32 forNone)
{
    return removeFromQueue(app, queue, element, forNone);
}

u32 queuePositionOf(App* app, u32 queue, u32 element)
{
    return queuePosition(app, queue, element);
}

u32 queueElementAt(App* app, u32 queue, u32 index)
{
    return findInQueue(app, queue, index);
}

}  // namespace ea
}  // namespace nfs3hp
