#include "native_frontend_netlinks.h"
#include "native_frontend_netsession.h"
#include "native_ea_files.h"
#include "native_ea_net.h"
#include "crt.h"
#include "native_game.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_netlibrary.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_appwindow.h"
#include "os_threads.h"
#include "os_net.h"
#include "port_snd_stream_calls.h"
#include <nfs3hp.h>
#include "os_files.h"
#include "os_system.h"

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace nfs3hp
{
namespace
{

/* The word `index` of the words a call is handed, 0 past the last. */
inline nfs::u32 stackWord(std::initializer_list<nfs::u32> stack, std::size_t index)
{
    return index < stack.size() ? stack.begin()[index] : 0;
}

}  // namespace
}  // namespace nfs3hp

/* The last of EA's network library, native whole: the gathering's server side
 * (cmn\netgathr.c), the serial port and its thread (win\comm.c) with the
 * modem's talk over it, and the two packet layers over a stream --
 * cmn\unrely.c and cmn\packet.c, which numbers and resends besides.
 *
 * Everything stays in arena memory, where the rest of the library reads it,
 * and the calling convention is the game's: a transport's functions and a
 * connection's are reached through the tables and pointers they are kept in.
 * Windows' functions are the port's own, called as C++.
 *
 * Each function a typed core in frontend::netlinks (native_frontend_netlinks.h): its arguments, then the code as
 * it was.  A core calls another as C++, the typed cores of other files likewise; the functions the tables and pointers hold, each known from where the port fills them
 * (a transport's, a stream's, a connection's own), as C++ by the address read there; an address not
 * known is logged and not called.  A function's locals are its own; where the code hands one by address
 * to what keeps that address in the game's
 * data (a request's record at the connection's +0x18, a reply sendServerRequest waits on) or through a
 * function that takes an address of the game's memory, the frame (fe::Locals) stays in the arena. */
namespace nfs3hp
{

/* The port's trace of what is sent (native_vertices.cpp), before 0x51d810. */
bool commSendTrace(nfs::App* app, nfs::u32 connection, nfs::u32 packet, nfs::u32 length);

namespace
{

using fe::Arena;
using nfs::u32;

std::int32_t sign(u32 value)
{
    return std::int32_t(value);
}

u32 byteSwapped(u32 value)
{
    return (value >> 24) | ((value >> 8) & 0xff00) | ((value << 8) & 0xff0000) | (value << 24);
}

// The game's data.
constexpr u32 kErrorFile = 0x552190, kErrorFunction = 0x552194, kErrorLine = 0x552198;
constexpr u32 kTicksPerSecond = 0x5643d8, kMemoryType = 0x5643f4, kModemLog = 0x564454, kModemAbort = 0x564458;
constexpr u32 kPulseTicks = 0x566dd4, kPulsePeriod = 0x566dd8, kGatherTraceLevel = 0x566de0;
constexpr u32 kTraceLevel = 0x566dec, kConnectionTimeout = 0x566df0;
constexpr u32 kLeaveSerial = 0x5689dc, kRasLibrary = 0x568a34, kRasEnum = 0x568a2c, kRasProjection = 0x568a30;
constexpr u32 kPulseQueue = 0x9f25f0, kClosedConnections = 0x9f260c, kActiveConnections = 0x9f2628;
constexpr u32 kNeverTimesOut = 1000000000;

// The gathering's messages, as the transport sends them.
constexpr u32 kMessageAlive = 0xea6f6c61, kMessageAdd = 0xea616464, kMessageRequest = 0xea726571;
constexpr u32 kMessageBye = 0xea627965, kMessageGet = 0xea676574, kMessageKick = 0xea6f7574;
constexpr u32 kMessageData = 0xea646174, kMessageRefused = 0xea6e6f21;

/* A gathering's transport (its connection +8), its functions called as C++: the kind initService pairs with the
 * gathering is IPX's, whose +0x28 is 0x4f5f70, +0x2c 0x4f5f90, +0x30 0x4f5fa0, +0x34 0x4f5fc0, +0x54
 * 0x4f60b0 and +0x5c 0x4f6350. */
u32 transportStartListen(Arena& arena, u32 handle, u32 address)
{
    return frontend::netsession::ipxKey(arena.app(), handle, address);
}

u32 transportStopListen(Arena& arena)
{
    return frontend::netsession::ipxJump(arena.app());
}

u32 transportGetAddress(Arena& arena, u32 handle, u32 answer)
{
    return frontend::netsession::ipxSetName(arena.app(), handle, answer);
}

u32 transportCancel(Arena& arena, u32 handle)
{
    return frontend::netsession::ipxForgetName(arena.app(), handle);
}

/* The transport's send of `kind` to `whom`, with no data of its own (its data's address 0 and its stack word 0). */
u32 transportSend(Arena& arena, u32 handle, u32 whom, u32 kind)
{
    return frontend::netsession::ipxSend(arena.app(), handle, whom, kind, 0u, 0u);
}

/* transportSend of the caller's own `bytes` of `data`. */
u32 transportSendOwn(Arena& arena, u32 state, u32 whom, u32 kind, const std::uint8_t* data, u32 bytes)
{
    return frontend::netsession::host::ipxSend(arena.app(), state, whom, kind, data, bytes);
}

/* The transport's flush of its queue for `whom`, the message `kind` the last. */
u32 transportAck(Arena& arena, u32 handle, u32 whom, u32 kind)
{
    return frontend::netlibrary::tcpFlushQueue(arena.app(), handle, whom, kind);
}

/* A gathering's connection. */
namespace conn
{
constexpr u32 kInfo = 0x04, kHandle = 0x0c, kGame = 0x14, kRequest = 0x18, kPlayer = 0x1c;
constexpr u32 kOwnPlayer = 0x30, kRequests = 0x8c, kPulse = 0xa0, kInGame = 0xa4, kQuiet = 0xa8;
constexpr u32 kPlayerDwords = 5, kGameDwords = 13;
}

/* The game a server keeps, its players' slots after it. */
namespace game
{
constexpr u32 kOwner = 0x04, kClosed = 0x08, kAddress = 0x0c, kName = 0x3c, kUser = 0x4c, kMembers = 0x50;
constexpr u32 kInfo = 0x54, kMaxPlayers = 0x84, kSlots = 0x88, kSlotSize = 0x64, kSlotTimer = 0x5c;
constexpr u32 kBaseSize = 0xec;
}

void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

/* 0x4e7720 (waitSystemTasks): the game's tasks run until `ticks` have passed or one gave
 * something back: what it gave. */
u32 waitTasks(Arena& arena, u32 ticks)
{
    return u32(port::stream::runTasksFor(arena.app(), ticks));
}

/* 0x4e1620 (reservememadr): `size` bytes of the class `flags`, named `name`: the body. */
u32 allocate(Arena& arena, u32 name, u32 size, u32 flags)
{
    return u32(ea::reserved(arena.app(), name, size, flags));
}

/* 0x50e150 (qremove): `element` taken out of `queue`, 1 if it was there. */
u32 dequeued(Arena& arena, u32 queue, u32 element)
{
    return u32(ea::queueRemoved(arena.app(), queue, element, 0u));
}

/* 0x4ea4f0 (memmove): `count` bytes from `from` to `to`; what it returns: copied backwards (`to` inside the
 * bytes from `from` on), `from`; forwards, the address past the bytes copied to. */
u32 moved(Arena& arena, u32 from, u32 to, u32 count)
{
    ea::moveMemory(arena.app(), to, from, count);
    const bool backwards = to > from && to < from + count;
    return backwards ? from : to + count;
}

/* 0x4f5040 (NET_checkplayer): whether `player` is the NET object `net`'s; `other` is the second address the
 * object's check reads (TCP's compares the addresses of both). */
u32 playerChecked(Arena& arena, u32 net, u32 player, u32 other)
{
    return u32(ea::netPlayerChecked(arena.app(), net, player, other));
}

/* The library's trace of a connection's events, 0x512180: `what` the address of a dword to log, `data` and
 * `bytes` the data to log with it. */
u32 trace(Arena& arena, u32 text, u32 what, u32 data, u32 bytes, u32 raw, u32 id)
{
    return frontend::netlibrary::commEvent(arena.app(), text, what, data, bytes, raw, id);
}

/* trace of the caller's own dword `what`, with no data. */
u32 traceOwn(Arena& arena, u32 text, const u32* what, u32 raw, u32 id)
{
    return frontend::netlibrary::host::commEvent(arena.app(), text, what, nullptr, 0u, raw, id);
}

/* A connection's event with no data. */
u32 traceEvent(Arena& arena, u32 text, u32 raw, u32 id)
{
    return trace(arena, text, 0, 0, 0, raw, id);
}

/* A fatal message: where it is from, then the message. */
void reportError(Arena& arena, u32 file, u32 function, u32 line, u32 message)
{
    arena.setDword(kErrorFile, file);
    arena.setDword(kErrorFunction, function);
    arena.setDword(kErrorLine, line);
    ea::error(arena.app(), message, arena::Words({}));
}

void reportError(Arena& arena, u32 file, u32 function, u32 line, u32 message, u32 argument)
{
    arena.setDword(kErrorFile, file);
    arena.setDword(kErrorFunction, function);
    arena.setDword(kErrorLine, line);
    ea::error(arena.app(), message, arena::Words{argument});
}

}  // namespace

/* ---------------------------------------------------------------------------
 * cmn\netgathr.c: a server's game, and asking for one
 * ------------------------------------------------------------------------- */

/* 0x5140e0: the server's pulse, per connection: counts the game's advert
 * down, tells each player we are alive every so often and drops one that has
 * not answered in time.  Always 1. */
nfs::u32 frontend::netlinks::gatherPulse(App* app, u32 self)
{
    Arena arena(app);
    // The slot looked at and the message, which the log reads (in the code's frame).
    u32 slotNow = 0, message = 0;
    // The queue's records are NET_'s services: their +4 is their kind (net_ids.h), where nfs3.exe kept the address
    // of the kind's transport record, whose first dword (its name) is never 0.  None of a kind: nothing to pulse.
    const u32 info = netid::recordOf(netid::Kind(arena.dword(self + conn::kInfo)));
    if (info == 0 || arena.dword(info) != 0)
        return 1;
    if (arena.dword(self + conn::kQuiet) == 0 && arena.dword(self + conn::kHandle) != 0)
    {
        const u32 left = arena.dword(self + conn::kInGame);
        if (left != 0 && arena.dword(self + conn::kGame) == 0)
            arena.setDword(self + conn::kInGame, left - 1);
    }
    const u32 server = arena.dword(self + conn::kGame);
    if (server == 0 || arena.dword(server + game::kClosed) != 0 || arena.dword(server + game::kMembers) == 0)
        return 1;
    message = kMessageAlive;
    const u32 pulse = arena.dword(self + conn::kPulse);
    bool tell = false;
    if (sign(pulse) >= 2)
    {
        arena.setDword(self + conn::kPulse, pulse - 1);
    }
    else
    {
        arena.setDword(self + conn::kPulse, arena.dword(kPulsePeriod));
        if (sign(arena.dword(kGatherTraceLevel)) >= 3)
            traceOwn(arena, 0x5503bc, &message, 0, 0);
        tell = true;
    }
    const u32 slots = server + game::kSlots;
    slotNow = 0;
    for (;;)
    {
        const u32 slot = slotNow;
        if (arena.dword(server + game::kMaxPlayers) - 1 <= slot)
            return 1;
        const u32 bit = u32(1) << (nfs::u8(slotNow) & 31);
        if ((arena.dword(server + game::kMembers) & bit) != 0)
        {
            const u32 timer = slots + slot * game::kSlotSize + game::kSlotTimer;
            const u32 count = arena.dword(timer);
            arena.setDword(timer, count - 1);
            if (count == 0)
            {
                if (sign(arena.dword(kGatherTraceLevel)) >= 2)
                    traceOwn(arena, 0x5503cc, &slotNow, 1, 0);
                const u32 gone = u32(1) << (nfs::u8(slotNow) & 31);
                arena.setDword(server + game::kMembers, arena.dword(server + game::kMembers) & ~gone);
            }
            else if (tell)
            {
                transportSend(arena, arena.dword(self + conn::kHandle), slot * game::kSlotSize + slots, message);
            }
        }
        ++slotNow;
    }
}

/* 0x514260: every gathering's connection pulsed, by the queue of them. */
nfs::u32 frontend::netlinks::gatherPulseStart(App* app)
{
    return frontend::netlibrary::qiterate(app, kPulseQueue, [](App* app, u32 self, u32) { return frontend::netlinks::gatherPulse(app, self); }, 1);
}

/* 0x5143d0: a transport's address lookup waited for, the request's record
 * (0x50 bytes copied from the code's table) on the stack while it runs. */
nfs::u32 frontend::netlinks::gatherRequest(App* app, u32 self, u32 start, u32 wanted, u32 last)
{
    Arena arena(app);
    // In the arena: the request record whose address goes into the connection (self + kRequest) and the answer text for the transport.
    const fe::Locals ownFrame(arena, 0x94);
    const u32 frame = arena.locals();
    const u32 answer = frame + 0x50;
    frontend::netlibrary::gameGuidText(app, self + conn::kRequests, answer);
    arena.setDword(frame + 0x10, self);
    arena.setDword(frame + 0x14, start);
    arena.setDword(frame, 0);
    arena.setDword(frame + 0xc, last);
    arena.setDword(self + conn::kRequest, frame);
    frontend::netlibrary::setResponseTimeout(app, wanted);
    u32 address = 0;  // what the transport's lookup gave: non-zero while one is waited for
    for (bool again = true; again;)
    {
        address = transportGetAddress(arena, arena.dword(self + conn::kHandle), answer);
        for (;;)
        {
            if (u32(ea::isThreadNow(app, 0)) != 0)
            {
                if (sign(waitTasks(arena, 1)) < 0)
                {
                    again = false;
                    break;
                }
            }
            else
            {
                ea::sleepFor(app, 1);
            }
            if (frontend::netlibrary::responseTimedOut(app) != 0 || arena.dword(frame + 0x14) == 0)
            {
                again = false;
                break;
            }
            if (address == 0)
                break;
        }
    }
    if (address != 0)
        transportCancel(arena, arena.dword(self + conn::kHandle));
    arena.setDword(self + conn::kRequest, 0);
    return address;
}

/* 0x5144b0: joining a player's game: leaves the one we are in unless it is
 * that one, then asks to be added.  What the server answered. */
nfs::u32 frontend::netlinks::gatherJoin(App* app, u32 self, u32 player, u32 name)
{
    Arena arena(app);
    // The request's message, the caller's own bytes; and the session record the answer is waited on in, which the
    // game keeps the address of (the connection's request) meanwhile, so it lies in the game's memory.
    std::uint8_t message[0xac] = {};
    const arena::Locals replyRecord(app, 0x68);
    const u32 reply = replyRecord.address();
    if (arena.dword(self + conn::kInGame) != 0)
    {
        if (u32(ea::netPlayerChecked(app, self, self + conn::kPlayer, player)) != 0)
            return 1;
        ea::netGameEnded(app, self);
        arena.setDword(self + conn::kInGame, 0);
    }
    std::memcpy(message + 0x28, &app->getMemory<std::uint8_t>(self + conn::kOwnPlayer), 0x17 * 4);
    std::memcpy(message + 4, &app->getMemory<std::uint8_t>(player), conn::kPlayerDwords * 4);
    copyDwords(arena, self + conn::kPlayer, player, conn::kPlayerDwords);
    if (name != 0)
    {
        std::strncpy(reinterpret_cast<char*>(message + 0x18), &app->getMemory<char>(name), 0x10);
    }
    else
        arena.setByte(arena.dword(self + conn::kGame) + game::kName, 0);
    frontend::netlibrary::sendServerRequest(app, self, reply, kMessageAdd, message, 0x88, arena.dword(kTicksPerSecond) * 2);
    return arena.dword(reply + 4);
}

/* 0x5145b0: a game's information asked of its server, into `out`: 1 if the
 * server answered. */
nfs::u32 frontend::netlinks::gatherGameInfo(App* app, u32 self, u32 player, u32 out)
{
    Arena arena(app);
    // The request's message, the caller's own bytes; and the session record the answer is waited on in, which the
    // game keeps the address of (the connection's request) meanwhile, so it lies in the game's memory.
    std::uint8_t message[0xac] = {};
    const arena::Locals replyRecord(app, 0x60);
    const u32 reply = replyRecord.address();
    const bool joined = arena.dword(self + conn::kInGame) != 0;
    if (player == 0 ? !joined : joined)
        return 0;
    if (player != 0)
        copyDwords(arena, self + conn::kPlayer, player, conn::kPlayerDwords);
    frontend::netlibrary::sendServerRequest(app, self, reply, kMessageRequest, message, 0xac, arena.dword(kTicksPerSecond) * 2);
    copyDwords(arena, out, reply + 0x1c, conn::kGameDwords);
    return arena.dword(reply + 4) != 0 ? 1 : 0;
}

/* 0x514650: a new game served: its record made, the transport listening.  1 if so. */
nfs::u32 frontend::netlinks::gatherNewGame(App* app, u32 self, u32 info, u32 name, u32 user)
{
    Arena arena(app);
    constexpr u32 kFile = 0x5503dc, kFunction = 0x5503ec;
    const u32 maxPlayers = info + 0x30;
    if (arena.dword(maxPlayers) == 0)
        arena.setDword(maxPlayers, 0x20);
    if (arena.dword(self + conn::kInGame) != 0)
    {
        ea::netGameEnded(app, self);
        arena.setDword(self + conn::kInGame, 0);
    }
    if (arena.dword(maxPlayers) < 2)
        reportError(arena, kFile, kFunction, 0x2c5, 0x5503f8);
    if (arena.dword(maxPlayers) > 0x20)
        reportError(arena, kFile, kFunction, 0x2c7, 0x55042c, 0x20);
    const u32 size = (arena.dword(maxPlayers) - 2) * game::kSlotSize + game::kBaseSize;
    arena.setDword(kErrorFile, kFile);
    arena.setDword(kErrorFunction, kFunction);
    arena.setDword(kErrorLine, 0x2cb);
    const u32 server = allocate(arena, 0x550458, size, arena.dword(kMemoryType));
    arena.setDword(self + conn::kGame, server);
    if (server == 0)
        return 0;
    arena.setDword(server + game::kOwner, self);
    copyDwords(arena, arena.dword(self + conn::kGame) + game::kInfo, info, conn::kGameDwords);
    arena.setDword(arena.dword(self + conn::kGame) + game::kClosed, 0);
    arena.setDword(arena.dword(self + conn::kGame) + game::kMembers, 0);
    arena.setDword(arena.dword(self + conn::kGame) + game::kUser, user);
    arena.setDword(self + conn::kInGame, arena.dword(kPulseTicks));
    arena.setDword(self + conn::kPulse, arena.dword(kPulsePeriod));
    copyDwords(arena, self + conn::kPlayer, self + conn::kOwnPlayer, conn::kPlayerDwords);
    if (name != 0)
    {
        crt::strncpy(arena.app(), arena.dword(self + conn::kGame) + game::kName, name, 0x10);
    }
    else
        arena.setByte(arena.dword(self + conn::kGame) + game::kName, 0);
    frontend::netlibrary::gameGuidText(app, self + conn::kRequests, arena.dword(self + conn::kGame) + game::kAddress);
    if (transportStartListen(arena, arena.dword(self + conn::kHandle), arena.dword(self + conn::kGame) + game::kAddress) != 0)
        return 1;
    ea::purgeBlock(app, arena.dword(self + conn::kGame));
    arena.setDword(self + conn::kGame, 0);
    return 0;
}

/* 0x514820: the served game's information changed.  1, or 0 with no game. */
nfs::u32 frontend::netlinks::gatherSetGameInfo(App* app, u32 self, u32 info)
{
    Arena arena(app);
    const u32 server = arena.dword(self + conn::kGame);
    if (server == 0)
        return 0;
    copyDwords(arena, server + game::kInfo, info, conn::kGameDwords);
    return 1;
}

/* 0x514850: the served game no longer listened for; with `discard` its record goes too. */
nfs::u32 frontend::netlinks::gatherCloseGame(App* app, u32 self, u32 discard)
{
    Arena arena(app);
    const u32 server = arena.dword(self + conn::kGame);
    if (server == 0)
        return 0;
    if (arena.dword(server + game::kClosed) == 0)
    {
        transportStopListen(arena);
        arena.setByte(arena.dword(self + conn::kGame) + game::kAddress, 0);
        arena.setDword(arena.dword(self + conn::kGame) + game::kClosed, 1);
    }
    if (discard != 0)
    {
        ea::purgeBlock(app, arena.dword(self + conn::kGame));
        arena.setDword(self + conn::kGame, 0);
    }
    return 1;
}

/* 0x5148b0: a closed game listened for again, every slot's time given back. */
nfs::u32 frontend::netlinks::gatherReopenGame(App* app, u32 self)
{
    Arena arena(app);
    const u32 server = arena.dword(self + conn::kGame);
    if (server == 0 || arena.dword(server + game::kClosed) == 0)
        return 0;
    arena.setDword(server + game::kClosed, 0);
    frontend::netlibrary::gameGuidText(app, self + conn::kRequests, arena.dword(self + conn::kGame) + game::kAddress);
    const u32 listening = transportStartListen(arena, arena.dword(self + conn::kHandle),
                                               arena.dword(self + conn::kGame) + game::kAddress);
    if (listening == 0)
    {
        arena.setDword(arena.dword(self + conn::kGame) + game::kClosed, 0);
        return 0;
    }
    const u32 ticks = arena.dword(kPulseTicks);
    arena.setDword(self + conn::kPulse, 1);
    const u32 now = arena.dword(self + conn::kGame);
    for (u32 slot = 0; slot < arena.dword(now + game::kMaxPlayers) - 1; ++slot)
        arena.setDword(now + game::kSlots + slot * game::kSlotSize + game::kSlotTimer, ticks);
    return 1;
}

/* 0x514970: leaving: the served game told goodbye and thrown away, or our
 * server told we go.  Always 1. */
nfs::u32 frontend::netlinks::gatherLeave(App* app, u32 self)
{
    Arena arena(app);
    if (arena.dword(self + conn::kInGame) == 0)
        return 1;
    // The BYE (in the code's frame): its number, then this player's address; the message, which the log
    // reads.
    constexpr u32 kByeBytes = 0x18;
    const u32 byeNumber = arena.dword(kLeaveSerial);
    std::uint8_t bye[kByeBytes];
    std::memcpy(bye, &byeNumber, 4);
    std::memcpy(bye + 4, &app->getMemory<std::uint8_t>(self + conn::kPlayer), conn::kPlayerDwords * 4);
    const u32 message = kMessageBye;
    arena.setDword(kLeaveSerial, byeNumber + 1);
    const u32 server = arena.dword(self + conn::kGame);
    if (server == 0)
    {
        if (sign(arena.dword(kGatherTraceLevel)) >= 2)
            traceOwn(arena, 0x55046c, &message, 0, 0);
        transportSendOwn(arena, arena.dword(self + conn::kHandle), self + conn::kPlayer, message, bye, kByeBytes);
    }
    else
    {
        if (arena.dword(server + game::kClosed) == 0)
        {
            transportStopListen(arena);
            arena.setByte(arena.dword(self + conn::kGame) + game::kAddress, 0);
            if (sign(arena.dword(kGatherTraceLevel)) >= 2)
                traceOwn(arena, 0x550460, &message, 0, 0);
            for (u32 slot = 0;; ++slot)
            {
                const u32 now = arena.dword(self + conn::kGame);
                const u32 members = arena.dword(now + game::kMembers);
                if (members == 0 || arena.dword(now + game::kMaxPlayers) - 1 <= slot)
                    break;
                const u32 bit = u32(1) << (slot & 31);
                if ((members & bit) == 0)
                    continue;
                arena.setDword(now + game::kMembers, members & ~bit);
                transportSendOwn(arena, arena.dword(self + conn::kHandle),
                                 arena.dword(self + conn::kGame) + game::kSlots + slot * game::kSlotSize, message, bye,
                                 kByeBytes);
            }
        }
        ea::purgeBlock(app, arena.dword(self + conn::kGame));
        arena.setDword(self + conn::kGame, 0);
    }
    arena.setDword(self + conn::kInGame, 0);
    arena.setDword(self + conn::kPulse, 0);
    return 1;
}

/* 0x514af0: the players of a game, each handed to the caller's function:
 * from our own record if it is our game, asked of the server if not.  How many
 * went by, or whether the last answer came. */
nfs::u32 frontend::netlinks::gatherEnumPlayers(App* app, u32 self, u32 player, u32 callback)
{
    Arena arena(app);
    // The request's message, the caller's own bytes; and the session record the answer is waited on in, which the
    // game keeps the address of (the connection's request) meanwhile, so it lies in the game's memory.
    std::uint8_t message[0xac] = {};
    const arena::Locals replyRecord(app, 0x74);
    const u32 reply = replyRecord.address(), replyWords = reply + 4, callbackAt = reply + 0x18;
    const auto setMessageWord = [&](u32 at, u32 value) { std::memcpy(message + at, &value, sizeof value); };
    u32 wanted;
    if (player == 0 && arena.dword(self + conn::kInGame) != 0)
    {
        wanted = self + conn::kPlayer;
    }
    else
    {
        if (player == 0 || arena.dword(self + conn::kInGame) != 0)
            return 0;
        copyDwords(arena, self + conn::kPlayer, player, conn::kPlayerDwords);
        wanted = player;
    }
    if (arena.dword(self + conn::kGame) != 0
        && playerChecked(arena, self, self + conn::kPlayer, wanted) != 0)
    {
        // Our own game: the server's player and the members go to the caller's function (the kind's +0x30),
        // which the port does not call: none is known, the first of them is not taken.
        return 0;
    }
    frontend::netlibrary::sendServerRequest(app, self, reply, kMessageRequest, message, 0xac, arena.dword(kTicksPerSecond) * 2);
    if (arena.dword(replyWords) == 0)
        return 0;
    const u32 members = arena.dword(reply + 8);
    arena.setDword(callbackAt, callback);
    arena.setDword(replyWords, 1);
    setMessageWord(0x18, 0xffffffff);
    std::memcpy(message + 4, &app->getMemory<std::uint8_t>(self + conn::kPlayer), conn::kPlayerDwords * 4);
    frontend::netlibrary::sendServerRequest(app, self, reply, kMessageGet, message, 0x1c, arena.dword(kTicksPerSecond) * 2);
    u32 answered = arena.dword(replyWords) != 0 ? 1 : 0;
    if (members == 0)
        return answered;
    for (u32 index = 0;;)
    {
        if (sign(index) >= 0x1f || arena.dword(callbackAt) == 0 || answered == 0)
            return answered;
        if (((u32(1) << (index & 31)) & members) != 0)
        {
            setMessageWord(0x18, byteSwapped(index));
            frontend::netlibrary::sendServerRequest(app, self, reply, kMessageGet, message, 0x1c, arena.dword(kTicksPerSecond) * 2);
            answered = arena.dword(replyWords) != 0 ? 1 : 0;
            index &= ~(u32(1) << (index & 31));
        }
        ++index;
    }
}

/* 0x514dc0: a player thrown out of our game, or an error if it is us or not our game.  0. */
nfs::u32 frontend::netlinks::gatherKillPlayer(App* app, u32 self, u32 player)
{
    Arena arena(app);
    constexpr u32 kFile = 0x5503dc, kFunction = 0x550478;
    const u32 server = arena.dword(self + conn::kGame);
    if (server == 0)
    {
        reportError(arena, kFile, kFunction, 0x39f, 0x5504b8);
        return 0;
    }
    const u32 slot = frontend::netlibrary::findPlayerByAddress(app, server, player);
    if (slot == 0)
    {
        if (playerChecked(arena, self, player, self + conn::kOwnPlayer) != 0)
            reportError(arena, kFile, kFunction, 0x39b, 0x550488);
        return 0;
    }
    const u32 index = u32(sign(slot - (arena.dword(self + conn::kGame) + game::kSlots)) / sign(game::kSlotSize));
    transportSend(arena, arena.dword(self + conn::kHandle), slot, kMessageKick);
    const u32 keep = ~(u32(1) << (index & 31));
    const u32 now = arena.dword(self + conn::kGame);
    arena.setDword(now + game::kMembers, arena.dword(now + game::kMembers) & keep);
    return 0;
}

/* 0x514ec0: a packet connection opened over one of the two layers, its times
 * filled in from the clock's rate where it has none. */
nfs::u32 frontend::netlinks::gatherOpenConnection(App* app, u32 first, u32 connection, u32 wanted,
                                                u32 window)
{
    Arena arena(app);
    const u32 ticks = arena.dword(kTicksPerSecond);
    const netid::Layer layer = window == 0xffffffff ? netid::Layer::Unreliable : netid::Layer::Reliable;
    if (connection != 0)
    {
        if (arena.word(connection + 0x2a) == 0)
            arena.setWord(connection + 0x2a, std::uint16_t(sign(ticks) / 0x1e));
        if (arena.word(connection + 0x2c) == 0)
            arena.setWord(connection + 0x2c, std::uint16_t(sign(ticks) / 0xf));
        if (arena.word(connection + 0x2e) == 0)
            arena.setWord(connection + 0x2e, std::uint16_t(sign(ticks) / 0xf));
        arena.setWord(connection + 0x28, 0);
    }
    arena.setDword(kTicksPerSecond, ticks);
    return frontend::netsession::serviceCall(app, connection, layer, u32(netid::Stream::Game), wanted, window);
}

/* 0x514f70: what came for a request in progress handed to it, and the
 * transport told, unless it is quiet.  1 if it was data. */
nfs::u32 frontend::netlinks::gatherReceive(App* app, u32 self, u32 from, u32 kind, u32 length,
                                         u32 extraArgument, u32 acceptedArgument)
{
    Arena arena(app);
    // In the arena: the request record whose address goes into the connection (self + kRequest) while the message is delivered.
    const fe::Locals ownFrame(arena, 0x68);
    const u32 frame = arena.locals();
    const u32 kindPlace = frame + 0x50;
    const u32 extra = extraArgument, acceptedPlace = acceptedArgument;  // its stack arguments
    arena.setDword(kindPlace, kind);
    arena.setDword(frame + 0x10, self);
    if (arena.dword(self + conn::kRequest) == 0)
        arena.setDword(self + conn::kRequest, frame);
    if (sign(arena.dword(kGatherTraceLevel)) >= 5)
        trace(arena, 0x5504f8, kindPlace, length, extra, 0, 0);
    frontend::netlibrary::sessionMessage(app, arena.dword(self + conn::kRequest), from,
                                                             arena.dword(kindPlace), length, extra);
    if (arena.dword(self + conn::kRequest) == frame)
        arena.setDword(self + conn::kRequest, 0);
    if (arena.dword(self + conn::kQuiet) == 0)
        transportAck(arena, arena.dword(self + conn::kHandle), 0, kMessageData);
    arena.setDword(acceptedPlace, arena.dword(kindPlace) != kMessageRefused ? 1 : 0);
    return arena.dword(kindPlace) == kMessageData ? 1 : 0;
}

/* 0x515050: rasapi32.dll and its two functions found, once.  1 if they are there. */
nfs::u32 frontend::netlinks::loadRasApi(App* app)
{
    Arena arena(app);
    if (arena.dword(kRasLibrary) != 0)
        return 1;
    // The port has no rasapi32.dll: the load fails.
    arena.setDword(kRasLibrary, 0);
    arena.setDword(kRasProjection, 0);
    arena.setDword(kRasEnum, 0);
    return 0;
}

/* ---------------------------------------------------------------------------
 * The two packet layers over a stream
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kNextUnreliable = 0x56ac0c, kNextPacket = 0x56ac24;

/* What a packet layer asks of the stream it runs over. */
enum class StreamOp
{
    Open,
    Close,
    Ready,
    Room,
    Available,
    Read,
    Write,
};

/* A connection as the layers above see it. */
namespace link
{
constexpr u32 kState = 0x00, kLayer = 0x10, kProcess = 0x14, kDrop = 0x18, kTimedOut = 0x1c, kTimeout = 0x24;
constexpr u32 kRetries = 0x2a, kIdleRetries = 0x2c, kResendTicks = 0x2e;
}

/* What both layers begin with. */
namespace layer
{
constexpr u32 kLink = 0x00, kStream = 0x04, kMaxSize = 0x08, kOwned = 0x0c;
}

/* A stream's function, called as C++ by the stream the layer runs over (its open was handed it: the IPX
 * gathering's games, gatherOpenConnection, the modem's, modemOpenNetwork, or the serial port's,
 * serialOpenNetwork), handed the connection and after it the words the function takes (those it does not
 * take left out). */
u32 streamCall(Arena& arena, netid::Stream stream, StreamOp op, std::initializer_list<u32> arguments)
{
    nfs::App* const app = arena.app();
    const u32 connection = stackWord(arguments, 0), argument = stackWord(arguments, 1), amount = stackWord(arguments, 2);
    switch (stream)
    {
    case netid::Stream::Game:
        switch (op)
        {
        case StreamOp::Open:
            return frontend::netsession::serviceOpenGame(app, connection, argument);
        case StreamOp::Close:
            return frontend::netsession::serviceCloseGame(app, connection);
        case StreamOp::Ready:
            return frontend::netsession::gameListed(app, connection);
        case StreamOp::Room:
            return frontend::netsession::serviceRoom(app, connection);
        case StreamOp::Available:
            return frontend::netsession::serviceAsk(app, connection);
        case StreamOp::Read:
            return frontend::netsession::serviceRead(app, connection, argument, amount);
        case StreamOp::Write:
            return frontend::netsession::serviceWrite(app, connection, argument, amount);
        }
        break;
    case netid::Stream::Modem:
        switch (op)
        {
        case StreamOp::Open:
            return frontend::netlibrary::modemOpen(app, connection, argument);
        case StreamOp::Close:
            return frontend::netlibrary::modemClose(app, connection);
        case StreamOp::Ready:
            return frontend::netlibrary::modemPoll(app, connection);
        case StreamOp::Room:
            return frontend::netlibrary::modemSendReady(app, connection);
        case StreamOp::Available:
            return frontend::netlibrary::modemReceiveReady(app, connection);
        case StreamOp::Read:
            return frontend::netlibrary::modemSend(app, connection, argument, amount);
        case StreamOp::Write:
            return frontend::netlibrary::modemReceive(app, connection, argument, amount);
        }
        break;
    case netid::Stream::Serial:
        switch (op)
        {
        case StreamOp::Open:
            return frontend::netlibrary::serialOpen(app, connection, argument);
        case StreamOp::Close:
            return frontend::netlibrary::serialClose(app, connection);
        case StreamOp::Ready:
            return frontend::netlibrary::serialPoll(app, connection);
        case StreamOp::Room:
            return frontend::netlibrary::serialSendReady(app, connection);
        case StreamOp::Available:
            return frontend::netlibrary::serialReceiveReady(app, connection);
        case StreamOp::Read:
            return frontend::netlibrary::serialSend(app, connection, argument, amount);
        case StreamOp::Write:
            return frontend::netlibrary::serialReceive(app, connection, argument, amount);
        }
        break;
    case netid::Stream::None:
        break;
    }
    return 0;
}

/* A connection's own function (link::kProcess, kDrop, kTimedOut) by its number.  The connections the layers
 * are opened on are the game's endpoints (0x7a22e8 on), whose functions netsession::endpointHandlers sets -- their
 * time-out, their loss, their receive -- and serviceCall fills those it left 0 with Handler::Nothing, as a
 * layer's open does its drop while it waits. */
u32 linkCall(Arena& arena, netid::Handler handler, std::initializer_list<u32> arguments)
{
    const u32 connection = stackWord(arguments, 0), argument = stackWord(arguments, 1), amount = stackWord(arguments, 2);
    return frontend::netsession::handlerCall(arena.app(), handler, connection, argument, amount);
}
/* The unreliable layer: frame 0xfe, length, checksum, data. */
namespace plain
{
constexpr u32 kAlive = 0x0d, kId = 0x0e, kLock = 0x10, kBuffer = 0x14, kBufferSize = 0x18, kHeld = 0x1c;
constexpr u32 kIdleLeft = 0x20, kSize = 0x24;
}

/* The reliable layer: the same, numbered and acknowledged. */
namespace rely
{
constexpr u32 kId = 0x0d, kAckSent = 0x0e, kReceived = 0x10, kLock = 0x14, kFirstPacket = 0x18, kBuffer = 0x1c;
constexpr u32 kBufferSize = 0x20, kHeld = 0x24, kBad = 0x28, kIdleLeft = 0x2c, kNextSend = 0x30, kAcked = 0x34;
constexpr u32 kFree = 0x38, kUnacked = 0x54, kNextDeliver = 0x70, kNextFree = 0x74, kReceiving = 0x78;
constexpr u32 kReceivedQueue = 0x94, kSize = 0xb0;
}

/* A packet of the reliable layer, as it waits in a queue, its frame at +0xc. */
namespace packet
{
constexpr u32 kNumber = 0x04, kResend = 0x08, kFrame = 0x0c, kLength = 0x0d, kSequence = 0x0e, kAck = 0x0f;
constexpr u32 kData = 0x12, kFrameHeader = 6;
}

constexpr u32 kFrameStart = 0xfe, kSequenceMask = 0x7f, kFrameClose = 0xff, kFrameControlAck = 0xfb;

std::int32_t traceLevel(const Arena& arena)
{
    return sign(arena.dword(kTraceLevel));
}

/* A frame's checksum worked out and put in its place, big end first. */
u32 stampChecksum(Arena& arena, u32 frame, u32 length, u32 place)
{
    arena.setByte(frame + place + 1, 0);
    arena.setByte(frame + place, 0);
    const u32 sum = frontend::appfiles::blockChecksum(arena.app(), frame, length);
    const u32 high = u32(sign(sum) >> 8);
    arena.setByte(frame + place + 1, std::uint8_t(sum));
    arena.setByte(frame + place, std::uint8_t(high));
    return high;
}

/* Whether a frame's checksum is what it says, by stamping it again (`Stamp`, the layer's own stamping). */
template <auto Core>
u32 checksumGood(Arena& arena, u32 frame, u32 length, u32 place)
{
    const std::uint16_t saved = arena.word(frame + place);
    Core(arena.app(), frame, length);
    return saved == arena.word(frame + place) ? 1 : 0;
}

/* What is left of a stream's connection closed for good, once. */
u32 shutdownLayer(Arena& arena, u32 self, u32 idField, u32 shutdownText, u32 disconnectText, u32 closedText,
                    u32 duplicateText)
{
    if (traceLevel(arena) >= 2)
        traceEvent(arena, shutdownText, 1, arena.byte(self + idField));
    u32 result = dequeued(arena, kActiveConnections, arena.dword(self + layer::kLink));
    if (result == 0)
    {
        if (traceLevel(arena) >= 1)
            result = traceEvent(arena, duplicateText, 1, arena.byte(self + idField));
        return result;
    }
    const u32 connection = arena.dword(self + layer::kLink);
    if (traceLevel(arena) >= 1)
        traceEvent(arena, disconnectText, 1, arena.byte(self + idField));
    arena.setDword(connection + link::kTimeout, 0);
    const u32 ops = arena.dword(self + layer::kStream);
    streamCall(arena, netid::Stream(ops), StreamOp::Close, { connection, ops });
    linkCall(arena, netid::Handler(arena.dword(connection + link::kDrop)), { connection, connection });
    result = frontend::netlibrary::qpush(arena.app(), kClosedConnections, connection);
    if (traceLevel(arena) >= 2)
        result = traceEvent(arena, closedText, 1, arena.byte(self + idField));
    return result;
}

/* The stream read into the layer's buffer and its frames taken from there, what
 * is left moved down.  1 if any came whole; the frames count them on the frame. */
template <auto Core>
u32 receiveFrames(Arena& arena, u32 self, u32 bufferField, u32 sizeField, u32 heldField)
{
    // In the arena: the count goes to the frame's core by address (0x51bfd0's and 0x51cf30's frame).
    const fe::Locals ownFrame(arena, 0x24);
    const u32 frame = arena.locals();
    arena.setDword(frame, 0);
    const u32 connection = arena.dword(self + layer::kLink), ops = arena.dword(self + layer::kStream);
    arena.setDword(frame + 4, connection);
    arena.setDword(frame + 8, ops);
    if (netid::limitsOf(netid::Stream(ops)).reliable != 0)
        arena.setDword(self + heldField, 0);
    const u32 held = arena.dword(self + heldField), size = arena.dword(self + sizeField);
    if (size > held)
    {
        const u32 got = streamCall(arena, netid::Stream(ops), StreamOp::Read,
                                       { connection, arena.dword(self + bufferField) + held, size - held });
        arena.setDword(self + heldField, arena.dword(self + heldField) + got);
    }
    u32 left = arena.dword(self + heldField);
    if (left != 0)
    {
        u32 done = 0;
        for (;;)
        {
            const u32 used = Core(arena.app(), self, frame,
                                                           arena.dword(self + bufferField) + done, left);
            if (netid::limitsOf(netid::Stream(ops)).reliable != 0 || used == 0)
                break;
            left -= used;
            done += used;
            if (arena.dword(connection + link::kTimeout) == 0)
                break;
        }
        if (netid::limitsOf(netid::Stream(ops)).reliable == 0 && done != 0)
        {
            const u32 buffer = arena.dword(self + bufferField);
            moved(arena, buffer + done, buffer, left);
            arena.setDword(self + heldField, left);
        }
    }
    return arena.dword(frame) != 0 ? 1 : 0;
}

}  // namespace

/* 0x51bc70: an unreliable frame's checksum stamped. */
nfs::u32 frontend::netlinks::frameChecksum(App* app, u32 frame, u32 length)
{
    Arena arena(app);
    return stampChecksum(arena, frame, length, 2);
}

/* 0x51bca0: whether an unreliable frame's checksum holds. */
nfs::u32 frontend::netlinks::frameChecksumGood(App* app, u32 frame, u32 length)
{
    Arena arena(app);
    return checksumGood<frameChecksum>(arena, frame, length, 2);
}

/* 0x51bcd0: an unreliable frame's start and data. */
nfs::u32 frontend::netlinks::frameBuild(App* app, u32 out, u32 self, u32 data, u32 length)
{
    Arena arena(app);
    arena.setByte(out, kFrameStart);
    arena.setByte(out + 1, std::uint8_t(length));
    return moved(arena, data, out + 4, length);
}

/* 0x51bcf0: an unreliable frame written if the stream has room.  1 if all of it went. */
nfs::u32 frontend::netlinks::frameSend(App* app, u32 out, u32 self)
{
    Arena arena(app);
    const u32 connection = arena.dword(self + layer::kLink), ops = arena.dword(self + layer::kStream);
    const u32 size = arena.byte(out + 1) + u32(4);
    if (streamCall(arena, netid::Stream(ops), StreamOp::Room, { connection }) < size)
        return 0;
    frameChecksum(app, out, size);
    const u32 sent = streamCall(arena, netid::Stream(arena.dword(self + layer::kStream)), StreamOp::Write,
                                    { connection, out, size });
    return sent == size ? 1 : 0;
}

/* 0x51bd50: a frame of no data, its length the `code`, written if the stream has room. */
nfs::u32 frontend::netlinks::frameSendControl(App* app, u32 self, u32 code)
{
    Arena arena(app);
    // In the arena: the frame goes to frameChecksum and the stream write by address.
    const fe::Locals ownFrame(arena, 0x14);
    const u32 frame = arena.locals();
    const u32 connection = arena.dword(self + layer::kLink), ops = arena.dword(self + layer::kStream);
    if (streamCall(arena, netid::Stream(ops), StreamOp::Room, { connection }) < 4)
        return 0;
    arena.setByte(frame + 1, std::uint8_t(code));
    arena.setByte(frame, kFrameStart);
    frameChecksum(app, frame, 4);
    const u32 sent = streamCall(arena, netid::Stream(arena.dword(self + layer::kStream)), StreamOp::Write, { connection, frame, 4 });
    return sent == 4 ? 1 : 0;
}

/* 0x51bdc0: the unreliable layer's connection closed. */
nfs::u32 frontend::netlinks::unreliableShutdown(App* app, u32 self)
{
    Arena arena(app);
    return shutdownLayer(arena, self, plain::kId, 0x550cb4, 0x550cc4, 0x550cd0, 0x550cdc);
}

/* 0x51be90: the first frame found in what the stream gave: delivered, or
 * skipped.  What was used of the buffer. */
nfs::u32 frontend::netlinks::unreliableReceiveFrame(App* app, u32 self, u32 counted, u32 buffer,
                                                  u32 length)
{
    Arena arena(app);
    const u32 connection = arena.dword(self + layer::kLink);
    const std::uint8_t reliable = netid::limitsOf(netid::Stream(arena.dword(self + layer::kStream))).reliable;
    u32 used = 0;
    if (reliable == 0)
    {
        const u32 end = length + buffer;
        for (u32 at = buffer; at < end && arena.byte(at) != kFrameStart; ++at)
            ++used;
    }
    const u32 frame = used + buffer;
    if (arena.byte(frame) != kFrameStart)
        return length;
    u32 end = used + 4;
    if (end > length)
        return used;
    const u32 size = arena.byte(frame + 1);
    if (size > arena.dword(self + layer::kMaxSize))
        return used + (size == kFrameStart ? 1 : 2);
    end += size;
    if (end > length)
        return used;
    const u32 whole = end - used;
    if (frameChecksumGood(app, frame, whole) == 0)
        return used + 2;
    if (arena.dword(connection + link::kTimeout) != 0)
    {
        arena.setDword(connection + link::kTimeout, arena.dword(kConnectionTimeout));
        arena.setByte(self + plain::kAlive, 1);
    }
    used += whole;
    const u32 kind = arena.byte(frame + 1);
    if (kind == kFrameClose)
    {
        if (traceLevel(arena) >= 2)
            traceEvent(arena, 0x550cec, 1, arena.byte(self + plain::kId));
        unreliableShutdown(app, self);
        return used;
    }
    if (kind == 0)
        return used;
    if (traceLevel(arena) >= 3)
        trace(arena, 0x550cfc, 0, frame + 4, kind, 0, arena.byte(self + plain::kId));
    frontend::netlibrary::layerReceive(app, connection, &app->getMemory<std::uint8_t>(frame + 4), u32(arena.byte(frame + 1)));
    return used;
}

/* 0x51bfd0: all that came for the unreliable layer. */
nfs::u32 frontend::netlinks::unreliableReceive(App* app, u32 self)
{
    Arena arena(app);
    return receiveFrames<unreliableReceiveFrame>(arena, self, plain::kBuffer, plain::kBufferSize, plain::kHeld);
}

/* 0x51c0a0: the stream says something came: read while there is. */
nfs::u32 frontend::netlinks::unreliableNotify(App* app, u32 connection)
{
    Arena arena(app);
    const u32 self = arena.dword(connection + link::kLayer);
    const u32 ops = arena.dword(self + layer::kStream);
    u32 result = connection;  // what the trace of the event leaves, if there is one
    if (traceLevel(arena) >= 5)
        result = traceEvent(arena, 0x550d04, 0, arena.byte(self + plain::kId));
    if (arena.dword(connection + link::kTimeout) == 0)
        return result;
    for (;;)
    {
        if (streamCall(arena, netid::Stream(ops), StreamOp::Available, { connection }) == 0)
            return 0;
        if (unreliableReceive(app, self) == 0)
            return 0;
    }
}

/* 0x51c100: a connection opened on the unreliable layer: the layer's record
 * made unless it has one, the stream asked, and waited for until it stands or
 * has failed.  1 if it stands; with no connection, the record's size. */
nfs::u32 frontend::netlinks::unreliableOpen(App* app, u32 connection, u32 ops, u32 asked)
{
    Arena arena(app);
    constexpr u32 kFile = 0x550d10, kFunction = 0x550d20;
    u32 wanted = asked;
    if (sign(asked) < 6)
    {
        wanted = 6;
    }
    else if (sign(asked) <= 0xfa)
    {
        const u32 limit = netid::limitsOf(netid::Stream(ops)).largestFrame;
        if (limit != 0 && asked + 4 > limit)
            reportError(arena, kFile, kFunction, 0x12a, 0x550d7c);
    }
    else
    {
        reportError(arena, kFile, kFunction, 0x128, 0x550d3c, 0xfa);
    }
    if (connection != 0 && arena.dword(connection + link::kTimeout) != 0)
    {
        reportError(arena, kFile, kFunction, 0x12d, 0x550dcc);
    }
    const u32 least = netid::limitsOf(netid::Stream(ops)).leastFrame;
    if (sign(least) > sign(wanted))
        wanted = least;
    const std::uint8_t reliable = netid::limitsOf(netid::Stream(ops)).reliable;
    const u32 bufferSize = reliable != 0 ? 0xfe : 0x1fc;
    const u32 total = bufferSize + plain::kSize;
    if (connection == 0)
        return total;
    u32 owned = 0;
    u32 self = arena.dword(connection + link::kLayer);
    if (self == 0)
    {
        arena.setDword(kErrorFile, kFile);
        arena.setDword(kErrorFunction, kFunction);
        arena.setDword(kErrorLine, 0x145);
        self = allocate(arena, 0x550e04, total, arena.dword(kMemoryType));
        owned = 1;
        if (self == 0)
            return 0;
    }
    arena.setDword(connection + link::kState, 0);
    arena.setDword(connection + link::kTimeout, 0);
    const u32 oldDrop = arena.dword(connection + link::kDrop);
    arena.setDword(connection + link::kLayer, self);
    arena.setDword(connection + link::kDrop, u32(netid::Handler::Nothing));
    arena.setDword(self + layer::kLink, connection);
    arena.setDword(self + layer::kMaxSize, wanted);
    arena.setDword(self + plain::kIdleLeft, arena.word(connection + link::kRetries));
    arena.setByte(self + layer::kOwned, std::uint8_t(owned));
    arena.setDword(self + layer::kStream, ops);
    const u32 id = arena.dword(kNextUnreliable);
    arena.setWord(self + plain::kId, std::uint16_t(id));
    arena.setByte(self + plain::kAlive, 0);
    arena.setDword(kNextUnreliable, id + 1);
    const u32 lock = u32(ea::newLock(app));
    arena.setDword(self + plain::kHeld, 0);
    arena.setDword(self + plain::kLock, lock);
    arena.setDword(self + plain::kBuffer, self + plain::kSize);
    arena.setDword(self + plain::kBufferSize, bufferSize);
    if (arena.dword(kConnectionTimeout) == 0)
    {
        reportError(arena, kFile, kFunction, 0x16d, 0x550e0c);
    }
    u32 failed = 0;
    if (streamCall(arena, netid::Stream(ops), StreamOp::Open, { connection, u32(netid::Notify::Unreliable) }) == 0)
    {
        if (traceLevel(arena) >= 3)
            traceEvent(arena, 0x550e60, 0, arena.byte(self + plain::kId));
    }
    else
    {
        arena.setDword(connection + link::kTimeout, kNeverTimesOut);
        frontend::netlibrary::qpush(app, kActiveConnections, connection);
        if (traceLevel(arena) >= 1)
            traceEvent(arena, 0x550e34, 0, arena.byte(self + plain::kId));
        for (;;)
        {
            if (u32(ea::isThreadNow(app, 0)) == 0)
            {
                ea::sleepFor(app, 1);
                failed = linkCall(arena, netid::Handler(arena.dword(connection + link::kProcess)), { connection }) != 0 ? 1 : 0;
            }
            else if (sign(waitTasks(arena, 1)) < 0)
            {
                failed = 1;
            }
            else
            {
                failed = linkCall(arena, netid::Handler(arena.dword(connection + link::kProcess)), { connection }) != 0 ? 1 : 0;
            }
            if (failed != 0 && traceLevel(arena) >= 2)
                traceEvent(arena, 0x550e40, 0, arena.byte(self + plain::kId));
            if (arena.dword(connection + link::kTimeout) != 0)
                arena.setDword(connection + link::kTimeout, kNeverTimesOut);
            if (arena.dword(connection + link::kTimeout) == 0 || arena.byte(self + plain::kAlive) != 0 || failed != 0)
                break;
        }
        if (arena.dword(connection + link::kTimeout) == 0 || failed != 0)
        {
            const u32 timeout = arena.dword(connection + link::kTimeout);
            if (timeout == 0 && traceLevel(arena) >= 2)
                traceEvent(arena, 0x550e50, 0, arena.byte(self + plain::kId));
            arena.setDword(connection + link::kTimeout, 0);
            streamCall(arena, netid::Stream(ops), StreamOp::Close, { connection, ops });
        }
    }
    if (arena.dword(connection + link::kTimeout) != 0 && failed == 0)
    {
        arena.setDword(connection + link::kTimeout, arena.dword(kConnectionTimeout));
        arena.setDword(connection + link::kDrop, oldDrop);
        if (traceLevel(arena) >= 1)
            traceEvent(arena, 0x550e70, 0, arena.byte(self + plain::kId));
        return 1;
    }
    if (traceLevel(arena) >= 1)
        traceEvent(arena, 0x550e84, 0, arena.byte(self + plain::kId));
    dequeued(arena, kActiveConnections, connection);
    dequeued(arena, kClosedConnections, connection);
    if (owned != 0)
    {
        ea::purgeBlock(app, self);
        arena.setDword(connection + link::kLayer, 0);
    }
    return 0;
}

/* 0x51c510: data sent on the unreliable layer, made a frame on the stack.
 * (The original's test for no buffer is of its stack pointer, never zero.) */
nfs::u32 frontend::netlinks::unreliableSend(App* app, u32 connection, u32 data, u32 length)
{
    Arena arena(app);
    // In the arena: the frame goes to frameBuild and frameSend, which hand it to the stream by address.
    const fe::Locals ownFrame(arena, 0x110);
    const u32 frame = arena.locals();
    if (connection == 0 || arena.dword(connection + link::kTimeout) == 0)
        return 0;
    const u32 self = arena.dword(connection + link::kLayer);
    if (length > arena.dword(self + layer::kMaxSize))
    {
        reportError(arena, 0x550d10, 0x550e98, 0x1b1, 0x550eb0);
    }
    frameBuild(app, frame, self, data, length);
    frameSend(app, frame, self);
    return 1;
}

/* 0x51c5c0: the unreliable layer's turn: counts its timeout down, says it is
 * alive when it has been quiet, closes on timing out.  Always 1. */
nfs::u32 frontend::netlinks::unreliableProcess(App* app, u32 connection)
{
    Arena arena(app);
    const u32 self = arena.dword(connection + link::kLayer);
    if (traceLevel(arena) >= 5)
        traceEvent(arena, 0x550ef0, 0, arena.byte(self + plain::kId));
    const u32 left = arena.dword(connection + link::kTimeout) - 1;
    arena.setDword(connection + link::kTimeout, left);
    if (left == 0)
    {
        if (traceLevel(arena) >= 3)
            traceEvent(arena, 0x550efc, 0, arena.byte(self + plain::kId));
        arena.setDword(connection + link::kTimeout, linkCall(arena, netid::Handler(arena.dword(connection + link::kTimedOut)), { connection }));
    }
    if (arena.dword(connection + link::kTimeout) != 0)
    {
        const u32 ops = arena.dword(self + layer::kStream);
        if (streamCall(arena, netid::Stream(ops), StreamOp::Ready, { connection, ops }) != 0)
        {
            const u32 idle = arena.dword(self + plain::kIdleLeft);
            arena.setDword(self + plain::kIdleLeft, idle - 1);
            if (sign(idle) <= 0)
                frameSendControl(app, self, 0);
            return 1;
        }
    }
    if (traceLevel(arena) >= 2)
        trace(arena, 0x550f08, connection + link::kTimeout, 0, 0, 1, arena.byte(self + plain::kId));
    unreliableShutdown(app, self);
    return 1;
}

/* 0x51c690: the unreliable layer's connection closed by us: the other end told
 * if it can be, the record gone.  1 if it was there. */
nfs::u32 frontend::netlinks::unreliableClose(App* app, u32 connection)
{
    Arena arena(app);
    if (connection == 0)
        return 0;
    const u32 self = arena.dword(connection + link::kLayer);
    if (self == 0)
        return 0;
    const u32 ops = arena.dword(self + layer::kStream);
    if (traceLevel(arena) >= 1)
        traceEvent(arena, 0x550f14, 0, arena.byte(self + plain::kId));
    if (dequeued(arena, kActiveConnections, connection) == 0)
    {
        if (arena.dword(connection + link::kTimeout) != 0)
        {
            ea::monoPrinted(app, 0x550f24u, arena::Words({}));
        }
    }
    else
    {
        if (arena.dword(connection + link::kTimeout) != 0)
        {
            arena.setDword(connection + link::kTimeout, 0);
            u32 tries = 4;
            for (;;)
            {
                --tries;
                if (tries == 0xffffffff
                    || streamCall(arena, netid::Stream(ops), StreamOp::Ready, { connection }) == 0)
                    break;
                if (frameSendControl(app, self, kFrameClose) != 0)
                    tries = 0;
                else
                    frontend::appfiles::timerWait(app, 1);
            }
            frontend::appfiles::timerWait(app, 3);
            streamCall(arena, netid::Stream(ops), StreamOp::Close, { connection });
        }
        netlibrary::qpush(app, kClosedConnections, connection);
    }
    if (dequeued(arena, kClosedConnections, connection) == 0)
        return 0;
    ea::lockFreed(app, arena.dword(self + plain::kLock));
    if (arena.byte(self + layer::kOwned) != 0)
    {
        ea::purgeBlock(app, self);
        arena.setDword(connection + link::kLayer, 0);
    }
    return 1;
}

/* 0x51c7a0: a number of few bits widened, near what is expected, going on past it. */
nfs::u32 frontend::netlinks::sequenceWiden(App* app, u32 expected, u32 low, u32 mask)
{
    u32 wide = (~mask & expected) | low;
    if (wide < expected)
    {
        wide += mask + 1;
    }
    return wide;
}

/* 0x51c7c0: a reliable frame's checksum stamped. */
nfs::u32 frontend::netlinks::packetChecksum(App* app, u32 frame, u32 length)
{
    Arena arena(app);
    return stampChecksum(arena, frame, length, 4);
}

/* 0x51c7f0: whether a reliable frame's checksum holds. */
nfs::u32 frontend::netlinks::packetChecksumGood(App* app, u32 frame, u32 length)
{
    Arena arena(app);
    return checksumGood<packetChecksum>(arena, frame, length, 4);
}

/* 0x51c820: the number to acknowledge in what is sent now, the idle time starting over. */
nfs::u32 frontend::netlinks::packetAckNumber(App* app, u32 self)
{
    Arena arena(app);
    u32 number = frontend::netlibrary::qlowpriority(app, self + rely::kReceiving);
    if (number == 0xffffffff)
        number = arena.dword(self + rely::kNextFree);
    --number;
    arena.setDword(self + rely::kIdleLeft, arena.word(arena.dword(self + layer::kLink) + link::kRetries));
    if (traceLevel(arena) >= 3)
        traceOwn(arena, 0x550f68, &number, 0, arena.byte(self + rely::kId));
    return nfs::u8(number) & kSequenceMask;  // the caller reads the low byte
}

/* 0x51c890: a packet numbered and its frame's start and data made. */
nfs::u32 frontend::netlinks::packetBuild(App* app, u32 out, u32 self, u32 data, u32 length)
{
    Arena arena(app);
    const u32 queue = self + rely::kUnacked;
    const u32 locked = frontend::eamisc::fileLockEnter(app, queue);
    const u32 number = arena.dword(self + rely::kNextSend);
    arena.setDword(self + rely::kNextSend, number + 1);
    arena.setDword(out + packet::kNumber, number);
    frontend::eamisc::fileLockLeave(app, queue, locked);
    arena.setDword(out + packet::kResend, 0xffffffff);
    arena.setByte(out + packet::kFrame, kFrameStart);
    arena.setByte(out + packet::kSequence, arena.byte(out + packet::kNumber) & kSequenceMask);
    arena.setByte(out + packet::kLength, std::uint8_t(length));
    return moved(arena, data, out + packet::kData, length);
}

/* 0x51c8f0: a packet written if the stream has room, its resend time started.
 * 1 if it went. */
nfs::u32 frontend::netlinks::packetSend(App* app, u32 out, u32 self)
{
    Arena arena(app);
    // In the arena: the frame size place goes to the stream calls by address.
    const fe::Locals ownFrame(arena, 0x28);
    const u32 sizePlace = arena.locals();
    const u32 connection = arena.dword(self + layer::kLink);
    const u32 room = streamCall(arena, netid::Stream(arena.dword(self + layer::kStream)), StreamOp::Room,
                                    { connection });
    const u32 number = out + packet::kNumber;
    const u32 needed = arena.byte(out + packet::kLength) + packet::kFrameHeader;
    bool went = false;
    if (room < needed)
    {
        if (sign(arena.dword(out + packet::kResend)) < 0)
        {
            if (traceLevel(arena) >= 3)
                trace(arena, 0x550f90, number, 0, 0, 1, arena.byte(self + rely::kId));
        }
        else if (traceLevel(arena) >= 3)
        {
            trace(arena, 0x550f98, number, 0, 0, 1, arena.byte(self + rely::kId));
        }
    }
    else
    {
        const u32 ack = packetAckNumber(app, self);
        const u32 size = arena.byte(out + packet::kLength) + packet::kFrameHeader;
        arena.setDword(sizePlace, size);
        arena.setByte(out + packet::kAck, std::uint8_t(ack));
        const u32 frame = out + packet::kFrame;
        packetChecksum(app, frame, arena.byte(out + packet::kLength) + packet::kFrameHeader);
        const u32 sent = streamCall(arena, netid::Stream(arena.dword(self + layer::kStream)), StreamOp::Write,
                                        { connection, frame, arena.dword(sizePlace) });
        const u32 expected = arena.dword(sizePlace);
        if (sent == expected)
        {
            if (traceLevel(arena) >= 3)
                trace(arena, sign(arena.dword(out + packet::kResend)) >= 0 ? 0x550f78 : 0x550f70, number,
                      out + packet::kData, arena.byte(out + packet::kLength), 0, arena.byte(self + rely::kId));
            went = true;
        }
        else if (traceLevel(arena) >= 1)
        {
            trace(arena, 0x550f80, sizePlace, frame, expected, 1, arena.byte(self + rely::kId));
        }
    }
    if (!went)
    {
        arena.setDword(out + packet::kResend, 1);
        return 0;
    }
    arena.setDword(out + packet::kResend, arena.word(connection + link::kResendTicks));
    return 1;
}

/* 0x51ca50: a frame of no data, its number the `code`, written if the stream
 * has room; `control` holds it and its resend time.  1 if it went. */
nfs::u32 frontend::netlinks::packetSendControl(App* app, u32 control, u32 self, u32 code)
{
    Arena arena(app);
    const u32 connection = arena.dword(self + layer::kLink);
    arena.setDword(control + packet::kResend, 1);
    const u32 ops = arena.dword(self + layer::kStream);
    if (streamCall(arena, netid::Stream(ops), StreamOp::Room, { connection }) < packet::kFrameHeader)
        return 0;
    const u32 ack = packetAckNumber(app, self) & 0xff;
    const u32 frame = control + packet::kFrame;
    arena.setByte(frame, kFrameStart);
    arena.setByte(control + packet::kSequence, std::uint8_t(code));
    arena.setByte(control + packet::kAck, std::uint8_t(ack));
    arena.setByte(control + packet::kLength, 0);
    packetChecksum(app, frame, packet::kFrameHeader);
    const u32 sent = streamCall(arena, netid::Stream(arena.dword(self + layer::kStream)), StreamOp::Write,
                                    { connection, frame, packet::kFrameHeader });
    const u32 whole = sent == packet::kFrameHeader ? 1 : 0;
    if (whole != 0 && code <= kSequenceMask)
        arena.setDword(control + packet::kResend, arena.word(connection + 0x2c));
    return whole;
}

/* 0x51caf0: a packet that came out of order asked for again, when its time has
 * come.  1, or what asking gave. */
nfs::u32 frontend::netlinks::packetSendNak(App* app, u32 waiting, u32 self)
{
    Arena arena(app);
    if (waiting == 0)
        return 1;
    const u32 left = arena.dword(waiting + packet::kResend);
    arena.setDword(waiting + packet::kResend, left - 1);
    if (sign(left) > 0)
        return 1;
    if (traceLevel(arena) >= 3)
        trace(arena, 0x550fa0, waiting + packet::kNumber, 0, 0, 1, arena.byte(self + rely::kId));
    os::net::sumAskedAgain(true);  // port: for debug mode's log
    return packetSendControl(app, arena.dword(self + rely::kFirstPacket), self,
                                                      arena.dword(waiting + packet::kNumber) & kSequenceMask);
}

/* 0x51cb50: what the other end has now: what it acknowledged taken off those waiting. */
nfs::u32 frontend::netlinks::packetGotAck(App* app, u32 self, u32 ack)
{
    Arena arena(app);
    const u32 acked = sequenceWiden(app, arena.dword(self + rely::kAcked), ack & 0xff,
                                                         kSequenceMask);
    if (acked < arena.dword(self + rely::kNextSend) && acked > arena.dword(self + rely::kAcked))
    {
        arena.setDword(self + rely::kAcked, acked);
        if (traceLevel(arena) >= 3)
            traceOwn(arena, 0x550fa8, &acked, 0, arena.byte(self + rely::kId));
    }
    else if (traceLevel(arena) >= 3)
    {
        traceOwn(arena, 0x550fb0, &acked, 0, arena.byte(self + rely::kId));
    }
    const u32 unacked = self + rely::kUnacked;
    for (;;)
    {
        const u32 first = frontend::netlibrary::qlowpriority(app, unacked);
        if (first > arena.dword(self + rely::kAcked))
            return first;
        const u32 done = frontend::netlibrary::qpop(app, unacked);
        if (done == 0)
            return 0;
        frontend::netlibrary::qpush(app, self + rely::kFree, done);
    }
}

/* 0x51cc00: the other end wants a packet again: its time to resend is now. */
nfs::u32 frontend::netlinks::packetGotNak(App* app, u32 self, u32 sequence)
{
    Arena arena(app);
    const u32 unacked = self + rely::kUnacked;
    const u32 first = frontend::netlibrary::qlowpriority(app, unacked);
    const u32 number = sequenceWiden(app, first, sequence & 0xff, kSequenceMask);
    const u32 found = frontend::netlibrary::qfindpriority(app, unacked, number);
    if (found == 0)
        return 0;
    u32 result = found;  // what the trace of the event leaves, if there is one
    if (traceLevel(arena) >= 3)
        result = traceOwn(arena, 0x550fb8, &number, 1, arena.byte(self + rely::kId));
    os::net::sumAskedAgain(false);  // port: for debug mode's log
    arena.setDword(found + packet::kResend, 0);
    return result;
}

/* 0x51cc80: the reliable layer's connection closed. */
nfs::u32 frontend::netlinks::packetShutdown(App* app, u32 self)
{
    Arena arena(app);
    return shutdownLayer(arena, self, rely::kId, 0x550fc0, 0x550fd0, 0x550fdc, 0x550fe8);
}

/* 0x51cd50: the first frame found in what the stream gave: its acknowledgement
 * seen to and its data kept for its turn, or a resend asked for or a close taken.
 * What was used of the buffer; frames that were not whole counted as bad. */
nfs::u32 frontend::netlinks::packetReceiveFrame(App* app, u32 self, u32 counted, u32 buffer, u32 length)
{
    Arena arena(app);
    const u32 connection = arena.dword(self + layer::kLink);
    const std::uint8_t reliable = netid::limitsOf(netid::Stream(arena.dword(self + layer::kStream))).reliable;
    u32 used = 0, whole = 0;
    if (reliable == 0)
    {
        const u32 end = length + buffer;
        for (u32 at = buffer; at < end && arena.byte(at) != kFrameStart; ++at)
            ++used;
    }
    const u32 frame = used + buffer;
    if (arena.byte(frame) != kFrameStart)
        return length;
    const auto finished = [&]() -> u32 {
        const u32 bad = arena.dword(self + rely::kBad) + (used > whole ? 1 : 0);
        arena.setDword(self + rely::kBad, bad);
        return used;
    };
    u32 end = used + packet::kFrameHeader;
    if (end > length)
        return finished();
    const u32 size = arena.byte(frame + 1);
    if (size > arena.dword(self + layer::kMaxSize))
    {
        used += size == kFrameStart ? 1 : 2;
        return finished();
    }
    end += size;
    if (end > length)
        return finished();
    const u32 bytes = end - used;
    if (packetChecksumGood(app, frame, bytes) == 0)
    {
        used += 3;
        return finished();
    }
    if (arena.dword(connection + link::kTimeout) != 0)
        arena.setDword(connection + link::kTimeout, arena.dword(kConnectionTimeout));
    arena.setDword(self + rely::kReceived, arena.dword(self + rely::kReceived) + 1);
    const u32 ack = arena.byte(frame + 3);
    used += bytes;
    if (ack <= kSequenceMask)
        packetGotAck(app, self, ack);
    whole = bytes;
    const u32 dataLength = arena.byte(frame + 1), sequence = arena.byte(frame + 2);
    if (dataLength != 0 && sequence <= kSequenceMask)
    {
        const u32 number = sequenceWiden(app, arena.dword(self + rely::kNextDeliver), sequence,
                                                              kSequenceMask);
        const u32 slot = frontend::appwindow::queueTakeByPriority(app, self + rely::kReceiving, number);
        arena.setByte(self + rely::kAckSent, 0);
        if (slot != 0)
        {
            moved(arena, frame, slot + packet::kFrame, bytes);
            frontend::netlibrary::qinsert(app, self + rely::kReceivedQueue, slot);
            arena.setDword(counted, arena.dword(counted) + 1);
            if (traceLevel(arena) >= 3)
                trace(arena, 0x550ff8, slot + packet::kNumber, slot + packet::kData, arena.byte(slot + packet::kLength),
                      0, arena.byte(self + rely::kId));
        }
    }
    else if (sequence <= kSequenceMask)
    {
        packetGotNak(app, self, sequence);
    }
    else if (sequence == kFrameClose)
    {
        if (traceLevel(arena) >= 2)
            traceEvent(arena, 0x551000, 1, arena.byte(self + rely::kId));
        packetShutdown(app, self);
    }
    return finished();
}

/* 0x51cf30: all that came for the reliable layer. */
nfs::u32 frontend::netlinks::packetReceive(App* app, u32 self)
{
    Arena arena(app);
    return receiveFrames<packetReceiveFrame>(arena, self, rely::kBuffer, rely::kBufferSize, rely::kHeld);
}

/* 0x51d000: what the reliable layer's queues keep packets in the order of. */
nfs::u32 frontend::netlinks::packetQueueKey(App* app, u32 packet)
{
    Arena arena(app);
    return arena.dword(packet + packet::kNumber);
}

/* 0x51d010: a packet's time to resend counted down.  1 when it is up. */
nfs::u32 frontend::netlinks::packetCountDown(App* app, u32 waiting)
{
    Arena arena(app);
    const u32 left = arena.dword(waiting + packet::kResend);
    if (sign(left) <= 0)
        return 1;
    arena.setDword(waiting + packet::kResend, left - 1);
    return sign(left - 1) <= 0 ? 1 : 0;
}

/* 0x51d040: a packet sent again if its time is up, else on to the next.  The
 * original goes on to 0x51c8f0 by a jump: what returns from there returns from here. */
nfs::u32 frontend::netlinks::packetResendDue(App* app, u32 waiting, u32 self)
{
    Arena arena(app);
    // Called as C++, the jump a call: 0x51c8f0's frame 4 bytes lower than the game's.
    if (sign(arena.dword(waiting + packet::kResend)) <= 0)
        return packetSend(app, waiting, self);
    return 1;
}

/* A stream's notice by its number (what a layer's open hands the stream, and the stream calls with the
 * connection): the unreliable layer's or the reliable one's. */
nfs::u32 frontend::netlinks::noticeCall(App* app, netid::Notify notify, u32 connection)
{
    switch (notify)
    {
    case netid::Notify::Unreliable:
        return unreliableNotify(app, connection);
    case netid::Notify::Reliable:
        return packetNotify(app, connection);
    case netid::Notify::None:
        break;
    }
    return 0;
}

/* 0x51d050: the stream says something came: read while there is, what is next
 * in order delivered, and a resend asked of a gap. */
nfs::u32 frontend::netlinks::packetNotify(App* app, u32 connection)
{
    Arena arena(app);
    const u32 self = arena.dword(connection + link::kLayer);
    const u32 ops = arena.dword(self + layer::kStream);
    if (traceLevel(arena) >= 5)
        traceEvent(arena, 0x551010, 0, arena.byte(self + rely::kId));
    arena.setDword(self + rely::kBad, 0);
    if (arena.dword(connection + link::kTimeout) == 0)
        return connection;
    const u32 received = self + rely::kReceivedQueue, unacked = self + rely::kUnacked;
    const u32 receiving = self + rely::kReceiving;
    for (;;)
    {
        u32 more = streamCall(arena, netid::Stream(ops), StreamOp::Available, { connection, ops });
        if (more != 0)
            more = packetReceive(app, self);
        u32 next = frontend::appwindow::queueTakeByPriority(app, received, arena.dword(self + rely::kNextDeliver));
        while (next != 0)
        {
            if (traceLevel(arena) >= 3)
                trace(arena, 0x55101c, next + packet::kNumber, next + packet::kData, arena.byte(next + packet::kLength),
                      0, arena.byte(self + rely::kId));
            if (frontend::netlibrary::layerReceive(app, connection, &app->getMemory<std::uint8_t>(next + packet::kData),
                                                               u32(arena.byte(next + packet::kLength))) == 0)
            {
                if (traceLevel(arena) >= 3)
                    trace(arena, 0x551024, next + packet::kNumber, 0, 0, 1, arena.byte(self + rely::kId));
                frontend::netlibrary::qinsert(app, received, next);
                break;
            }
            const u32 locked = frontend::eamisc::fileLockEnter(app, unacked);
            const u32 number = arena.dword(self + rely::kNextFree);
            arena.setDword(self + rely::kNextFree, number + 1);
            arena.setDword(next + packet::kNumber, number);
            arena.setDword(self + rely::kNextDeliver, arena.dword(self + rely::kNextDeliver) + 1);
            frontend::eamisc::fileLockLeave(app, unacked, locked);
            arena.setDword(next + packet::kResend, 0);
            frontend::netlibrary::qinsert(app, receiving, next);
            next = frontend::appwindow::queueTakeByPriority(app, received, arena.dword(self + rely::kNextDeliver));
        }
        if (more == 0)
            break;
    }
    u32 gap = 0;
    if (arena.byte(self + rely::kAckSent) == 0)
    {
        const u32 first = frontend::netlibrary::qlowpriority(app, received);
        if (first != 0xffffffff && first != arena.dword(self + rely::kNextDeliver))
            gap = 1;
        arena.setByte(self + rely::kAckSent, 1);
    }
    if (arena.dword(self + rely::kBad) == 0 && gap == 0)
        return 0;
    if (traceLevel(arena) >= 4)
        traceEvent(arena, arena.dword(self + rely::kBad) != 0 ? 0x55102c : 0x551034, 1, arena.byte(self + rely::kId));
    const u32 waiting = u32(ea::queueElementAt(app, receiving, 0u));
    if (waiting == 0)
        return 0;
    return packetSendNak(app, waiting, self);
}

/* 0x51d270: a connection opened on the reliable layer: the record made unless
 * it has one, its packets made and queued, the stream asked, and waited for until
 * it stands or has failed.  1 if it stands; with no connection, the record's size. */
nfs::u32 frontend::netlinks::packetOpen(App* app, u32 connection, u32 ops, u32 asked, u32 windowBits)
{
    Arena arena(app);
    constexpr u32 kFile = 0x55103c, kFunction = 0x55104c;
    u32 wanted = asked;
    if (sign(asked) < 6)
    {
        wanted = 6;
    }
    else if (sign(asked) <= 0xfa)
    {
        const u32 limit = netid::limitsOf(netid::Stream(ops)).largestFrame;
        if (limit != 0 && asked + packet::kFrameHeader > limit)
        {
            reportError(arena, kFile, kFunction, 0x207, 0x5510a4);
        }
    }
    else
    {
        reportError(arena, kFile, kFunction, 0x205, 0x551064, 0xfa);
    }
    if (connection != 0 && arena.dword(connection + link::kTimeout) != 0)
        reportError(arena, kFile, kFunction, 0x20a, 0x5510f4);
    if (sign(windowBits) < 2)
        windowBits = 2;
    else if (sign(windowBits) > 7)
        windowBits = 7;
    const u32 least = netid::limitsOf(netid::Stream(ops)).leastFrame;
    if (sign(least) > sign(wanted))
        wanted = least;
    const u32 half = u32(sign(u32(1) << (windowBits & 31)) / 2);
    const u32 bufferSize = netid::limitsOf(netid::Stream(ops)).reliable == 0 ? 0x200 : 0x100;
    const u32 step = (wanted + 0x15) & 0xfffffffc;
    const u32 total = step * (half + half - 1) + rely::kSize + bufferSize;
    if (connection == 0)
        return total;
    u32 owned = 0;
    u32 self = arena.dword(connection + link::kLayer);
    if (self == 0)
    {
        arena.setDword(kErrorFile, kFile);
        arena.setDword(kErrorFunction, kFunction);
        arena.setDword(kErrorLine, 0x22b);
        owned = 1;
        self = allocate(arena, 0x55112c, total, arena.dword(kMemoryType));
        if (self == 0)
        {
            return 0;
        }
    }
    u32 place = self + rely::kSize;
    arena.setDword(connection + link::kState, 0);
    arena.setDword(connection + link::kTimeout, 0);
    const u32 oldDrop = arena.dword(connection + link::kDrop);
    arena.setDword(connection + link::kLayer, self);
    arena.setDword(connection + link::kDrop, u32(netid::Handler::Nothing));
    arena.setDword(self + layer::kLink, connection);
    arena.setDword(self + layer::kMaxSize, wanted);
    arena.setDword(self + rely::kIdleLeft, arena.word(connection + link::kRetries));
    arena.setByte(self + layer::kOwned, std::uint8_t(owned));
    arena.setDword(self + layer::kStream, ops);
    const u32 id = arena.dword(kNextPacket);
    arena.setByte(self + rely::kId, std::uint8_t(id));
    arena.setDword(kNextPacket, id + 1);
    arena.setDword(self + rely::kReceived, 0);
    const u32 lock = u32(ea::newLock(app));
    arena.setDword(self + rely::kNextSend, 1);
    arena.setDword(self + rely::kAcked, 0);
    arena.setDword(self + rely::kLock, lock);
    frontend::netlibrary::qinit(app, self + rely::kFree, netid::QueuePriority::Default, 0);
    frontend::netlibrary::qinit(app, self + rely::kUnacked, netid::QueuePriority::PacketKey, self);
    arena.setDword(self + rely::kNextDeliver, 1);
    arena.setDword(self + rely::kNextFree, 1);
    frontend::netlibrary::qinit(app, self + rely::kReceiving, netid::QueuePriority::PacketKey, self);
    frontend::netlibrary::qinit(app, self + rely::kReceivedQueue, netid::QueuePriority::PacketKey, self);
    for (u32 i = half - 1; i != 0; --i)
    {
        const u32 at = place;
        arena.setDword(at, 0);
        arena.setDword(at + packet::kNumber, 0);
        arena.setDword(at + packet::kResend, 0);
        place += step;
        frontend::netlibrary::qpush(app, self + rely::kFree, at);
    }
    for (u32 i = half - 1; i != 0; --i)
    {
        const u32 at = place;
        arena.setDword(at, 0);
        place += step;
        const u32 number = arena.dword(self + rely::kNextFree);
        arena.setDword(self + rely::kNextFree, number + 1);
        arena.setDword(at + packet::kNumber, number);
        arena.setDword(at + packet::kResend, 0);
        frontend::netlibrary::qinsert(app, self + rely::kReceiving, at);
    }
    arena.setDword(self + rely::kHeld, 0);
    arena.setDword(self + rely::kBuffer, place + step);
    arena.setDword(self + rely::kFirstPacket, place);
    arena.setDword(self + rely::kBufferSize, bufferSize);
    if (arena.dword(kConnectionTimeout) == 0)
    {
        reportError(arena, kFile, kFunction, 0x276, 0x551134);
    }
    u32 failed = 0;
    if (streamCall(arena, netid::Stream(ops), StreamOp::Open, { connection, u32(netid::Notify::Reliable) }) == 0)
    {
        if (traceLevel(arena) >= 3)
            traceEvent(arena, 0x551188, 0, arena.byte(self + rely::kId));
    }
    else
    {
        arena.setDword(connection + link::kTimeout, kNeverTimesOut);
        frontend::netlibrary::qpush(app, kActiveConnections, connection);
        if (traceLevel(arena) >= 1)
            traceEvent(arena, 0x55115c, 0, arena.byte(self + rely::kId));
        for (;;)
        {
            if (u32(ea::isThreadNow(app, 0)) == 0)
            {
                ea::sleepFor(app, 1);
                failed = linkCall(arena, netid::Handler(arena.dword(connection + link::kProcess)), { connection }) != 0 ? 1 : 0;
            }
            else if (sign(waitTasks(arena, 1)) < 0)
            {
                failed = 1;
            }
            else
            {
                failed = linkCall(arena, netid::Handler(arena.dword(connection + link::kProcess)), { connection }) != 0 ? 1 : 0;
            }
            if (failed != 0 && traceLevel(arena) >= 2)
                traceEvent(arena, 0x551168, 0, arena.byte(self + rely::kId));
            if (arena.dword(connection + link::kTimeout) != 0)
                arena.setDword(connection + link::kTimeout, kNeverTimesOut);
            if (arena.dword(connection + link::kTimeout) == 0)
                break;
            const u32 received = arena.dword(self + rely::kReceived);
            if (received != 0 || received != failed)
                break;
        }
        if (arena.dword(connection + link::kTimeout) == 0 || failed != 0)
        {
            if (arena.dword(connection + link::kTimeout) == 0 && traceLevel(arena) >= 2)
                traceEvent(arena, 0x551178, 0, arena.byte(self + rely::kId));
            arena.setDword(connection + link::kTimeout, 0);
            streamCall(arena, netid::Stream(ops), StreamOp::Close, { connection, ops });
        }
    }
    if (arena.dword(connection + link::kTimeout) != 0)
    {
        if (failed == 0)
        {
            arena.setDword(connection + link::kTimeout, arena.dword(kConnectionTimeout));
            arena.setDword(connection + link::kDrop, oldDrop);
            if (traceLevel(arena) >= 1)
                traceEvent(arena, 0x551198, 0, arena.byte(self + rely::kId));
            return 1;
        }
    }
    if (traceLevel(arena) >= 1)
        traceEvent(arena, 0x5511ac, 0, arena.byte(self + rely::kId));
    dequeued(arena, kActiveConnections, connection);
    dequeued(arena, kClosedConnections, connection);
    if (owned != 0)
    {
        ea::purgeBlock(app, self);
        arena.setDword(connection + link::kLayer, 0);
    }
    return 0;
}

/* 0x51d810: data sent on the reliable layer: a free packet taken, numbered, sent
 * and kept until acknowledged.  The port's trace of it first. */
nfs::u32 frontend::netlinks::packetSubmit(App* app, u32 connection, u32 data, u32 length)
{
    Arena arena(app);
    constexpr u32 kFile = 0x55103c, kFunction = 0x5511c0;
    if (connection == 0 || arena.dword(connection + link::kTimeout) == 0)
        return 0;
    const u32 self = arena.dword(connection + link::kLayer);
    const u32 free = frontend::netlibrary::qpop(app, self + rely::kFree);
    if (length > arena.dword(self + layer::kMaxSize))
    {
        reportError(arena, kFile, kFunction, 0x2ba, 0x5511d4);
    }
    if (free == 0)
    {
        if (traceLevel(arena) >= 2)
            trace(arena, 0x55125c, 0, data, length, 1, arena.byte(self + rely::kId));
        return 0;
    }
    packetBuild(app, free, self, data, length);
    packetSend(app, free, self);
    frontend::netlibrary::qinsert(app, self + rely::kUnacked, free);
    if (arena.dword(self + rely::kNextSend) == 0)
    {
        reportError(arena, kFile, kFunction, 0x2c6, 0x551208);
    }
    return 1;
}

/* 0x51d8f0: the reliable layer's turn: counts its timeout down, resends what is
 * due, says it is alive when it has been quiet, closes on timing out.  Always 1. */
nfs::u32 frontend::netlinks::packetProcess(App* app, u32 connection)
{
    Arena arena(app);
    const u32 self = arena.dword(connection + link::kLayer);
    if (traceLevel(arena) >= 5)
        traceEvent(arena, 0x551268, 0, arena.byte(self + rely::kId));
    const u32 left = arena.dword(connection + link::kTimeout) - 1;
    arena.setDword(connection + link::kTimeout, left);
    if (left == 0)
    {
        if (traceLevel(arena) >= 3)
            traceEvent(arena, 0x551274, 0, arena.byte(self + rely::kId));
        arena.setDword(connection + link::kTimeout, linkCall(arena, netid::Handler(arena.dword(connection + link::kTimedOut)), { connection }));
    }
    if (arena.dword(connection + link::kTimeout) != 0)
    {
        const u32 ops = arena.dword(self + layer::kStream);
        if (streamCall(arena, netid::Stream(ops), StreamOp::Ready, { connection, ops }) != 0)
        {
            frontend::netlibrary::qsafeiterate(app, self + rely::kUnacked,
                                          [](App* app, u32 waiting, u32) { return packetCountDown(app, waiting); }, self);
            frontend::netlibrary::qiterate(app, self + rely::kUnacked, &frontend::netlinks::packetResendDue, self);
            const u32 idle = arena.dword(self + rely::kIdleLeft);
            arena.setDword(self + rely::kIdleLeft, idle - 1);
            if (sign(idle) <= 0)
                packetSendControl(app, arena.dword(self + rely::kFirstPacket), self, kFrameControlAck);
            return 1;
        }
    }
    if (traceLevel(arena) >= 2)
        trace(arena, 0x551280, connection + link::kTimeout, 0, 0, 1, arena.byte(self + rely::kId));
    packetShutdown(app, self);
    return 1;
}

/* 0x51d9e0: the reliable layer's connection closed by us: the other end told if
 * it can be, the record gone.  1 if it was there. */
nfs::u32 frontend::netlinks::packetClose(App* app, u32 connection)
{
    Arena arena(app);
    if (connection == 0)
        return 0;
    const u32 self = arena.dword(connection + link::kLayer);
    if (self == 0)
        return 0;
    const u32 ops = arena.dword(self + layer::kStream);
    if (traceLevel(arena) >= 1)
        traceEvent(arena, 0x55128c, 0, arena.byte(self + rely::kId));
    if (dequeued(arena, kActiveConnections, connection) == 0)
    {
        if (arena.dword(connection + link::kTimeout) != 0)
        {
            ea::monoPrinted(app, 0x55129cu, arena::Words({}));
        }
    }
    else
    {
        if (arena.dword(connection + link::kTimeout) != 0)
        {
            arena.setDword(connection + link::kTimeout, 0);
            u32 tries = 4;
            for (;;)
            {
                --tries;
                if (tries == 0xffffffff
                    || streamCall(arena, netid::Stream(ops), StreamOp::Ready, { connection }) == 0)
                    break;
                if (packetSendControl(app, arena.dword(self + rely::kFirstPacket), self,
                                                              kFrameClose) != 0)
                    tries = 0;
                else
                    frontend::appfiles::timerWait(app, 1);
            }
            frontend::appfiles::timerWait(app, 3);
            streamCall(arena, netid::Stream(ops), StreamOp::Close, { connection });
        }
        netlibrary::qpush(app, kClosedConnections, connection);
    }
    if (dequeued(arena, kClosedConnections, connection) == 0)
        return 0;
    ea::queueLockFreed(arena.app(), self + rely::kFree);
    ea::queueLockFreed(arena.app(), self + rely::kUnacked);
    ea::queueLockFreed(arena.app(), self + rely::kReceiving);
    ea::queueLockFreed(arena.app(), self + rely::kReceivedQueue);
    ea::lockFreed(app, arena.dword(self + rely::kLock));
    if (arena.byte(self + layer::kOwned) != 0)
    {
        ea::purgeBlock(app, self);
        arena.setDword(connection + link::kLayer, 0);
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 * win\comm.c: the serial ports, their thread, and a modem's talk
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kModemWait = 0x56aab8, kModemAttentionText = 0x56aabc, kModemTable = 0x56aac0, kModemRowSize = 12;
constexpr u32 kModemResponseText = 0x56abb4, kModemRows = 0x56abb8, kModemConnected = 0x56abbc;
constexpr u32 kModemEcho = 0x56abb0, kOpenPorts = 0x56abc0, kPortsEvent = 0x56abc4, kPortsLock = 0x56abc8;
constexpr u32 kBaudRates = 0x56abcc, kClockTicks = 0x79c1a0, kClockSeconds = 0x79c1a4;
constexpr u32 kModemEchoBuffer = 0xa0b160, kPorts = 0xa0b1a0, kThreadHandle = 0xa0b1e0;
constexpr u32 kModemFailed = 0xfffffffd, kSourceFile = 0x550b9c;

/* A serial port's record, 0x450 bytes, with its two rings of 0x200. */
namespace serial
{
constexpr u32 kCommand = 0x00, kHandle = 0x04, kReading = 0x08, kInFirst = 0x0c, kInCount = 0x10, kInGot = 0x14;
constexpr u32 kInOverlapped = 0x18, kInEvent = 0x28, kInRing = 0x2c, kWriting = 0x22c, kOutFirst = 0x230;
constexpr u32 kOutCount = 0x234, kOutSent = 0x238, kOutOverlapped = 0x23c, kOutEvent = 0x24c, kOutRing = 0x250;
constexpr u32 kRecordSize = 0x450, kRingSize = 0x200, kRingMask = 0x1ff;
constexpr u32 kCommandWake = 1, kCommandDropInput = 2, kCommandDropOutput = 3, kCommandClose = 4;
}

u32 portRecord(const Arena& arena, u32 number)
{
    return arena.dword(kPorts + number * 4);
}

/* The ports' lock, made the first time it is asked for. */
void ensurePortsLock(Arena& arena)
{
    if (arena.dword(kPortsLock) == 0)
        arena.setDword(kPortsLock, u32(ea::newLock(arena.app())));
}

void enterPorts(Arena& arena)
{
    fe::enterLock(arena, arena.dword(kPortsLock));
}

u32 leavePorts(Arena& arena)
{
    return fe::leaveLock(arena, arena.dword(kPortsLock));
}

/* The modem's patience, a quarter of a second, worked out once. */
void ensureModemWait(Arena& arena)
{
    if (arena.dword(kModemWait) == 0)
        arena.setDword(kModemWait, u32(sign(arena.dword(kTicksPerSecond)) / 4));
}

/* A line for the modem's log file. */
void modemLog(Arena& arena, u32 text)
{
    if (arena.dword(kModemLog) != 0)
        static_cast<void>(ea::reportedAt(arena.app(), kModemLog, 1u, text, arena::Words({})));
}

/* Time let pass, as a thread or not.  False if the game's tasks say stop. */
bool modemPause(Arena& arena, u32 ticks)
{
    if (u32(ea::isThreadNow(arena.app(), 0)) == 0)
    {
        ea::sleepFor(arena.app(), ticks);
        return true;
    }
    return sign(waitTasks(arena, ticks)) >= 0;
}

}  // namespace

/* 0x51a470: a modem's answer read a character at a time until one of the table's
 * words is in it or it ends in a number.  Its number; -1 for none, -3 when told to stop. */
nfs::u32 frontend::netlinks::modemResponse(App* app, u32 number, u32 timeout)
{
    Arena arena(app);
    // In the arena: the received text goes to serialWaitIn by address.
    const fe::Locals ownFrame(arena, 0x54);
    const u32 text = arena.locals();
    if (arena.dword(kModemWait) == 0)
    {
        ensureModemWait(arena);
    }
    arena.setDword(kModemResponseText, 0);
    const u32 deadline = arena.dword(kClockSeconds) + timeout;
    u32 firstDigit = 0, last = text - 1, count = 0;
    do
    {
        if (sign(arena.dword(kClockSeconds)) >= sign(deadline) || arena.dword(kModemAbort) != 0)
            break;
        if (serialWaitIn(app, number, 1, text + count, 1) != 0)
        {
            ++last;
            const std::uint8_t got = arena.byte(text + count);
            ++count;
            bool digit = false;
            if (got < 0x20)
                arena.setByte(text + count - 1, 0x5f);
            else if (got >= 0x30 && got <= 0x39)
                digit = true;
            if (firstDigit == 0 && digit)
                firstDigit = last;
            arena.setByte(text + count, 0);
            std::int32_t row = -1;
            for (u32 column = 0; column < 2; ++column)
            {
                for (row = sign(arena.dword(kModemRows)) - 1; row >= 0; --row)
                {
                    const u32 entry = kModemTable + u32(row) * kModemRowSize;
                    if (crt::strstr(arena.app(), text, arena.dword(entry + column * 4)) == 0)
                        continue;
                    arena.setDword(kModemConnected, arena.dword(kModemConnected) | (column > 0 ? 1 : 0));
                    if (arena.dword(kModemLog) != 0)
                    {
                        static_cast<void>(ea::reportedAt(arena.app(), kModemLog, 1u, 0x550adcu,
                                                                                arena::Words({ text, arena.dword(entry) })));
                    }
                    if (!modemPause(arena, arena.dword(kModemWait)))
                    {
                        arena.setDword(kModemAbort, 1);
                        return kModemFailed;
                    }
                    const u32 word = arena.dword(entry);
                    arena.setDword(kModemResponseText, word);
                    return crt::atoi(app, arena.dword(entry + 8));
                }
            }
            if (firstDigit != 0 && !digit && arena.dword(kModemConnected) != 0)
            {
                const std::int32_t said = sign(crt::atoi(arena.app(), firstDigit));
                const std::int32_t code = said >= 10 ? 1 : said >= 0 ? said : -1;
                if (arena.dword(kModemLog) != 0 && code >= 0)
                    static_cast<void>(ea::reportedAt(arena.app(), kModemLog, 1u, 0x550adcu,
                        arena::Words({ firstDigit, arena.dword(kModemTable + u32(code) * kModemRowSize) })));
                if (code >= 0)
                    arena.setDword(kModemResponseText, arena.dword(kModemTable + u32(row) * kModemRowSize));
                if (!modemPause(arena, arena.dword(kModemWait)))
                {
                    arena.setDword(kModemAbort, 1);
                    return kModemFailed;
                }
                return u32(code);
            }
        }
        u32 stop = 0;
        if (u32(ea::isThreadNow(app, 0)) != 0)
            stop = sign(u32(port::stream::runDueTasks(app, 0u))) < 0 ? 1 : 0;
        else
        {
            ea::sleepFor(app, 0);
        }
        arena.setDword(kModemAbort, arena.dword(kModemAbort) | stop);
    } while (sign(count) < 0x29);
    return arena.dword(kModemAbort) != 0 ? kModemFailed : 0xffffffff;
}

/* 0x51a7b0: a command said to the modem, with or without its input thrown away
 * first, and its echo waited for.  1 if it came. */
nfs::u32 frontend::netlinks::modemCommand(App* app, u32 number, u32 command, u32 drop)
{
    Arena arena(app);
    const u32 length = arena.length(command);
    arena.setDword(kModemEcho, 0);
    if (sign(length) > 0x31)
        return 0;
    if (drop != 0)
        serialDropOutput(app, number);
    const auto stopped = [&]() -> u32 {
        arena.setDword(kModemAbort, 1);
        return 0;
    };
    if (arena.dword(kModemAbort) != 0)
        return stopped();
    const bool thread = u32(ea::isThreadNow(app, 0)) != 0;
    const std::int32_t ticks = sign(arena.dword(kTicksPerSecond));
    const u32 tenth = u32(ticks / 10);
    if (!thread)
    {
        ea::sleepFor(app, tenth);
    }
    else if (sign(waitTasks(arena, tenth)) < 0)
    {
        return stopped();
    }
    serialDropInput(app, number);
    frontend::netlinks::serialWrite(app, number, length, command);
    frontend::netlinks::serialWrite(app, number, 1, 0x550b04);
    const u32 start = arena.dword(kClockSeconds);
    const std::int32_t rate = sign(arena.dword(kTicksPerSecond));
    const u32 deadline = start + u32(rate / 5);
    u32 got = 0;
    while (sign(arena.dword(kClockSeconds)) < sign(deadline) && arena.dword(kModemEcho) == 0 && arena.dword(kModemAbort) == 0)
    {
        got += frontend::netlinks::serialWaitIn(app, number, 1, kModemEchoBuffer + got, 1);
        arena.setByte(got + kModemEchoBuffer, 0);
        arena.setDword(kModemEcho, crt::strstr(arena.app(), kModemEchoBuffer, command));
    }
    if (arena.dword(kModemLog) != 0)
    {
        const u32 echo = arena.dword(kModemEcho);
        if (echo != 0)
            static_cast<void>(ea::reportedAt(arena.app(), kModemLog, 1u, 0x550b08u, arena::Words({ echo })));
        else
            static_cast<void>(ea::reportedAt(arena.app(), kModemLog, 1u, 0x550b1cu, arena::Words({})));
    }
    return arena.dword(kModemEcho) != 0 ? 1 : 0;
}

/* 0x51a930: the modem's attention got: the escape, its setup words, then AT and
 * what it answers.  1 if it did. */
nfs::u32 frontend::netlinks::modemAttention(App* app, u32 number)
{
    Arena arena(app);
    const auto stopped = [&]() -> u32 {
        arena.setDword(kModemAbort, 1);
        return 0;
    };
    const auto oneAndAHalf = [&]() -> u32 {
        return u32(sign(arena.dword(kTicksPerSecond) * 3) / 2);
    };
    modemLog(arena, 0x550b3c);
    ensureModemWait(arena);
    if (arena.dword(kModemAbort) != 0)
        return stopped();
    {
        const bool thread = u32(ea::isThreadNow(app, 0)) != 0;
        if (!thread)
        {
            ea::sleepFor(app, oneAndAHalf());
        }
        else if (sign(waitTasks(arena, oneAndAHalf())) < 0)
            return stopped();
    }
    serialWrite(app, number, 3, 0x550b58);
    if (arena.dword(kModemAbort) != 0)
        return stopped();
    {
        const bool thread = u32(ea::isThreadNow(app, 0)) != 0;
        if (!thread)
        {
            ea::sleepFor(app, oneAndAHalf());
        }
        else if (sign(waitTasks(arena, oneAndAHalf())) < 0)
            return stopped();
    }
    const u32 attention = arena.dword(kModemAttentionText);
    serialWrite(app, number, arena.length(attention), attention);
    if (arena.dword(kModemAbort) != 0)
        return stopped();
    if (!modemPause(arena, arena.dword(kModemWait)))
        return stopped();
    serialDropInput(app, number);
    bool fine = modemCommand(app, number, 0x550b5c, 0) != 0;
    if (fine)
        fine = modemResponse(app, number, arena.dword(kTicksPerSecond) * 2) == 0;
    if (!fine)
    {
        modemLog(arena, 0x550b74);
        return 0;
    }
    modemLog(arena, 0x550b60);
    return 1;
}

/* 0x51ab40: at the game's end, every port still open closed. */
void frontend::netlinks::serialCloseAll(App* app)
{
    Arena arena(app);
    for (u32 number = 0; number < 0x10 && arena.dword(kOpenPorts) != 0; ++number)
        serialClose(app, number);
}

/* 0x51ab70: a command left for a port's thread, which is woken. */
nfs::u32 frontend::netlinks::serialCommand(App* app, u32 number, u32 command)
{
    Arena arena(app);
    enterPorts(arena);
    const u32 record = portRecord(arena, number);
    if (record != 0)
    {
        arena.setDword(record + serial::kCommand, command);
        ea::eventSet(app, arena.dword(kPortsEvent));
    }
    return leavePorts(arena);
}

/* 0x51abc0: the port's reads started until its ring is full, then its writes until none is left. */
nfs::u32 frontend::netlinks::serialStartIo(App* app, u32 record)
{
    Arena arena(app);
    enterPorts(arena);
    while (arena.dword(record + serial::kReading) == 0)
    {
        const u32 count = arena.dword(record + serial::kInCount);
        if (sign(count) >= sign(serial::kRingSize))
            break;
        const u32 at = (arena.dword(record + serial::kInFirst) + count) & serial::kRingMask;
        const u32 first = arena.dword(record + serial::kInFirst);
        const u32 top = sign(at) >= sign(first) ? serial::kRingSize : first;
        for (u32 i = 0; i < 4; ++i)
            arena.setDword(record + serial::kInOverlapped + 4 * i, 0);
        // How many came, into the record (left as it is for a handle that is no file).
        u32 got = arena.dword(record + serial::kInGot);
        const bool read = os::files::read(app, arena.dword(record + serial::kHandle),
                                          arena::memory(app, at + record + serial::kInRing), top - at, got);
        arena.setDword(record + serial::kInGot, got);
        if (!read)
        {
            // A read that did not finish is under way: the port gives no error to say otherwise.
            arena.setDword(record + serial::kReading, 1);
            break;
        }
        arena.setDword(record + serial::kInCount, arena.dword(record + serial::kInCount) + arena.dword(record + serial::kInGot));
    }
    while (arena.dword(record + serial::kWriting) == 0)
    {
        const u32 count = arena.dword(record + serial::kOutCount);
        if (sign(count) <= 0)
            break;
        const u32 first = arena.dword(record + serial::kOutFirst);
        const u32 length = sign(count + first) > sign(serial::kRingSize) ? serial::kRingSize - first : count;
        for (u32 i = 0; i < 4; ++i)
            arena.setDword(record + serial::kOutOverlapped + 4 * i, 0);
        // How many went, into the record (left as it is for a handle that is no file).
        u32 sentNow = arena.dword(record + serial::kOutSent);
        const bool written = os::files::write(app, arena.dword(record + serial::kHandle),
                                              arena::memory(app, first + record + serial::kOutRing), length, sentNow);
        arena.setDword(record + serial::kOutSent, sentNow);
        if (!written)
        {
            // A write that did not finish is under way: the port gives no error to say otherwise.
            arena.setDword(record + serial::kWriting, 1);
            break;
        }
        const u32 sent = arena.dword(record + serial::kOutSent);
        arena.setDword(record + serial::kOutCount, arena.dword(record + serial::kOutCount) - sent);
        arena.setDword(record + serial::kOutFirst, (arena.dword(record + serial::kOutFirst) + sent) & serial::kRingMask);
    }
    return leavePorts(arena);
}

/* 0x4dfb40: whether the event `event` is set (taken, if auto-reset), without waiting. */
bool eventIsSet(Arena& arena, u32 event)
{
    const bool set = ea::eventPolled(arena.app(), event);
    return set;
}

/* 0x51ad70: the port's reads and writes under way looked at, those done taken in. */
nfs::u32 frontend::netlinks::serialFinishIo(App* app, u32 record)
{
    Arena arena(app);
    enterPorts(arena);
    if (arena.dword(record + serial::kReading) != 0 && eventIsSet(arena, arena.dword(record + serial::kInEvent)))
    {
        if (const std::optional<u32> bytes = os::serial::finished(app, arena.dword(record + serial::kHandle), true))
        {
            if (*bytes != 0)
                arena.setDword(record + serial::kInCount, arena.dword(record + serial::kInCount) + *bytes);
            arena.setDword(record + serial::kReading, 0);
        }
        else
        {
            // Still under way only by the error that says so, which the port does not give.
            arena.setDword(record + serial::kReading, 0);
        }
    }
    if (arena.dword(record + serial::kWriting) != 0 && eventIsSet(arena, arena.dword(record + serial::kOutEvent)))
    {
        if (const std::optional<u32> bytes = os::serial::finished(app, arena.dword(record + serial::kHandle), false))
        {
            if (*bytes != 0)
            {
                arena.setDword(record + serial::kOutCount, arena.dword(record + serial::kOutCount) - *bytes);
                arena.setDword(record + serial::kOutFirst, (arena.dword(record + serial::kOutFirst) + *bytes) & serial::kRingMask);
            }
            arena.setDword(record + serial::kWriting, 0);
        }
        else
        {
            // Still under way only by the error that says so, which the port does not give.
            arena.setDword(record + serial::kWriting, 0);
        }
    }
    return leavePorts(arena);
}

/* 0x51aeb0: the thread's wait: for its command event and every port's work under way. */
nfs::u32 frontend::netlinks::serialWaitEvents(App* app)
{
    Arena arena(app);
    // The handles waited on (the code's frame, 0x90 bytes): the command event, then each port's two.
    u32 events[0x90 / 4] = {};
    u32 count = 1;
    events[0] = arena.dword(kPortsEvent);
    for (u32 number = 0; number < 0x10; ++number)
    {
        const u32 record = portRecord(arena, number);
        if (record == 0)
            continue;
        if (arena.dword(record + serial::kReading) != 0)
        {
            ++count;
            events[count - 1] = arena.dword(record + serial::kInEvent);
        }
        if (arena.dword(record + serial::kWriting) != 0)
        {
            ++count;
            events[count - 1] = arena.dword(record + serial::kOutEvent);
        }
    }
    return u32(ea::eventsWaited(app, count, static_cast<const u32*>(events)));
}

/* 0x51af10: the ports' thread: waits, sees to what is done and to the commands
 * left for each port, starts what can be, while any port is open. */
nfs::u32 frontend::netlinks::serialThread(App* app)
{
    Arena arena(app);
    arena.setDword(kPortsEvent, u32(ea::newAutoEvent(app)));
    while (arena.dword(kOpenPorts) != 0)
    {
        serialWaitEvents(app);
        for (u32 number = 0; number < 0x10; ++number)
        {
            const u32 record = portRecord(arena, number);
            if (record == 0)
                continue;
            serialFinishIo(app, record);
            if (arena.dword(record + serial::kCommand) != 0)
            {
                enterPorts(arena);
                const u32 command = arena.dword(record + serial::kCommand);
                if (command == serial::kCommandDropInput)
                {
                    os::serial::drop(app, arena.dword(record + serial::kHandle), true, false);
                    serialFinishIo(app, record);
                    arena.setDword(record + serial::kInFirst, 0);
                    arena.setDword(record + serial::kInCount, 0);
                }
                else if (command == serial::kCommandDropOutput)
                {
                    os::serial::drop(app, arena.dword(record + serial::kHandle), false, true);
                    serialFinishIo(app, record);
                    arena.setDword(record + serial::kOutFirst, 0);
                    arena.setDword(record + serial::kOutCount, 0);
                }
                else if (command == serial::kCommandClose)
                {
                    os::serial::drop(app, arena.dword(record + serial::kHandle), true, true);
                    serialFinishIo(app, record);
                    os::files::close(arena.dword(record + serial::kHandle));  // the port is a file (os::serial)
                    ea::eventClosed(arena.app(), arena.dword(record + serial::kInEvent));
                    ea::eventClosed(arena.app(), arena.dword(record + serial::kOutEvent));
                    arena.setDword(kPorts + number * 4, 0);
                }
                arena.setDword(record + serial::kCommand, 0);
                leavePorts(arena);
            }
            if (portRecord(arena, number) != 0)
                serialStartIo(app, record);
        }
    }
    const u32 closed = u32(ea::eventClosed(arena.app(), arena.dword(kPortsEvent)));
    arena.setDword(kPortsEvent, 0);
    return closed;
}

/* 0x51b030: whether a port's number is one that is open. */
nfs::u32 frontend::netlinks::serialIsOpen(App* app, u32 number)
{
    Arena arena(app);
    const std::int32_t index = sign(number);
    return index >= 0 && index < 0x10 && portRecord(arena, u32(index)) != 0 ? 1 : 0;
}

/* 0x51b1c0: what a port has received thrown away, by its thread. */
nfs::u32 frontend::netlinks::serialDropInput(App* app, u32 number)
{
    Arena arena(app);
    if (serialIsOpen(app, number) == 0)
        return 0;
    return serialCommand(app, number, serial::kCommandDropInput);
}

/* 0x51b1e0: what a port has yet to send thrown away, by its thread. */
nfs::u32 frontend::netlinks::serialDropOutput(App* app, u32 number)
{
    Arena arena(app);
    if (serialIsOpen(app, number) == 0)
        return 0;
    return serialCommand(app, number, serial::kCommandDropOutput);
}

/* 0x51b200: a port closed: its thread told and waited for, its record freed;
 * with the last of them the thread's lock goes too. */
nfs::u32 frontend::netlinks::serialClose(App* app, u32 number)
{
    Arena arena(app);
    ensurePortsLock(arena);
    enterPorts(arena);
    u32 result;  // what the last call leaves: the record's release, or the ports' lock left
    if (serialIsOpen(app, number) != 0)
    {
        const u32 record = portRecord(arena, number);
        serialCommand(app, number, serial::kCommandClose);
        leavePorts(arena);
        while (portRecord(arena, number) != 0)
        {
            ea::sleepFor(app, 1);
        }
        result = u32(ea::purgeBlock(app, record));
        arena.setDword(kOpenPorts, arena.dword(kOpenPorts) - 1);
    }
    else
    {
        result = leavePorts(arena);
    }
    if (arena.dword(kOpenPorts) != 0)
        return result;
    serialCommand(app, number, 0);
    const u32 freed = u32(ea::lockFreed(app, arena.dword(kPortsLock)));
    arena.setDword(kPortsLock, 0);
    return freed;
}

/* 0x51b2f0: a port made of a handle already open, in the number asked or, for -1,
 * the last free; with the first of them the thread starts.  Its number, or -1. */
nfs::u32 frontend::netlinks::serialOpenHandle(App* app, u32 number, u32 handle)
{
    Arena arena(app);
    if (number == 0xffffffff)
    {
        number = 0xf;
        const u32 top = arena.dword(kPorts + 0x3c);
        if (top != 0)
        {
            u32 at = 0x3c, seen;
            do
            {
                if (sign(at) < 0)
                    break;
                seen = arena.dword(kPorts - 4 + at);
                at -= 4;
                --number;
            } while (seen != 0);
        }
        if (sign(number) < 0)
            return 0xffffffff;
    }
    arena.setDword(kOpenPorts, arena.dword(kOpenPorts) + 1);
    if (arena.dword(kOpenPorts) == 1)
    {
        frontend::ealibrary::atexitJump(app, &frontend::netlinks::serialCloseAll);
        ensurePortsLock(arena);
        const u32 thread = u32(ea::threadStarted(app, [](App* app) { frontend::netlinks::serialThread(app); }, 0u, 2u,
                                               kThreadHandle));
        if (thread == 0)
        {
            ea::lockFreed(app, arena.dword(kPortsLock));
            arena.setDword(kPortsLock, 0);
            arena.setDword(kOpenPorts, arena.dword(kOpenPorts) - 1);
            return 0xffffffff;
        }
    }
    arena.setDword(kErrorFile, kSourceFile);
    arena.setDword(kErrorFunction, 0x550ba8);
    arena.setDword(kErrorLine, 0x248);
    const u32 record = u32(ea::reserved(app, 0x550bbc, serial::kRecordSize, arena.dword(kMemoryType)));
    arena.setDword(record + serial::kReading, 0);
    arena.setDword(record + serial::kHandle, handle);
    arena.setDword(record + serial::kInEvent, os::events::make(app, true, false));
    arena.setDword(record + serial::kInFirst, 0);
    arena.setDword(record + serial::kInCount, 0);
    arena.setDword(record + serial::kWriting, 0);
    const u32 outEvent = os::events::make(app, true, false);
    arena.setDword(record + serial::kOutFirst, 0);
    arena.setDword(record + serial::kOutEvent, outEvent);
    arena.setDword(record + serial::kOutCount, 0);
    // A read gives up after 25 milliseconds in all, whatever it asked for.
    os::serial::setReadTimeout(app, handle, 0x19);
    arena.setDword(kPorts + number * 4, record);
    serialCommand(app, number, 1);
    return number;
}

/* 0x51b480: a port opened by its number.  Its number, -1 if it would not; open already, nothing. */
nfs::u32 frontend::netlinks::serialOpen(App* app, u32 number)
{
    Arena arena(app);
    if (sign(number) < 0 || sign(number) >= 0x10)
        reportError(arena, kSourceFile, 0x550bc8, 0x269, 0x550bd4, number);
    // The system's error is cleared here (the port keeps none); an open port gives 0.
    if (portRecord(arena, number) != 0)
        return 0;
    const std::string name = crt::host::format(app, 0x550bf4, arena::Words{number + 1});
    // COMn: a file of that name, if any, in the data's root; -1 for none.
    const u32 handle = os::files::open(app, name.c_str(), os::files::Access::readWrite,
                                       os::files::Create::openExisting)
                           .value_or(0xffffffff);
    if (handle == 0xffffffff)
        return handle;
    return serialOpenHandle(app, number, handle);
}

/* 0x51b530: data written to a port, if all of it fits.  What went. */
nfs::u32 frontend::netlinks::serialWriteWhole(App* app, u32 number, u32 length, u32 data)
{
    Arena arena(app);
    ensurePortsLock(arena);
    enterPorts(arena);
    u32 went = 0;
    if (serialIsOpen(app, number) != 0 && sign(serialOutRoom(app, number)) >= sign(length))
        went = serialWrite(app, number, length, data);
    leavePorts(arena);
    return went;
}

/* 0x51b5f0: as much data as there is room for put in a port's ring, its thread
 * told.  What went. */
nfs::u32 frontend::netlinks::serialWrite(App* app, u32 number, u32 length, u32 data)
{
    Arena arena(app);
    u32 first = 0, second = 0;
    ensurePortsLock(arena);
    enterPorts(arena);
    if (serialIsOpen(app, number) != 0)
    {
        const u32 count = arena.dword(portRecord(arena, number) + serial::kOutCount);
        if (sign(count + length) > sign(serial::kRingSize))
            length = serial::kRingSize - count;
        const u32 record = portRecord(arena, number);
        const u32 at = (arena.dword(record + serial::kOutFirst) + arena.dword(record + serial::kOutCount)) & serial::kRingMask;
        first = length;
        if (sign(at + length) > sign(serial::kRingSize))
        {
            first = serial::kRingSize - at;
            second = length - first;
        }
        if (first != 0)
            ea::moveMemory(app, portRecord(arena, number) + serial::kOutRing + at, data, first);
        if (second != 0)
            ea::moveMemory(app, portRecord(arena, number) + serial::kOutRing, data + first, second);
        const u32 now = portRecord(arena, number);
        arena.setDword(now + serial::kOutCount, arena.dword(now + serial::kOutCount) + second + first);
        serialCommand(app, number, 1);
    }
    leavePorts(arena);
    return second + first;
}

/* 0x51b710: a port's speed, parity, stop bits and word's length.  The speed is
 * the table's for a small number. */
nfs::u32 frontend::netlinks::serialSet(App* app, u32 number, u32 speed, u32 parity, u32 stopBits,
                                     u32 wordBits)
{
    Arena arena(app);
    ensurePortsLock(arena);
    enterPorts(arena);
    if (serialIsOpen(app, number) == 0)
    {
        reportError(arena, kSourceFile, 0x550c00, 0x356, 0x550c0c);
    }
    else if (std::optional<os::serial::LineSettings> line = os::serial::settings(app, arena.dword(portRecord(arena, number) + serial::kHandle)))
    {
        // Binary, no flow control (what the code clears of the line's flags), and as asked.
        if (sign(speed) <= 0x10)
            speed = arena.dword(kBaudRates + speed * 4);
        line->speed = speed;
        line->wordBits = std::uint8_t(std::uint8_t(wordBits) + 5);
        line->twoStopBits = stopBits == 1;
        line->parity = parity == 1 ? os::serial::Parity::odd : parity == 3 ? os::serial::Parity::even : os::serial::Parity::none;
        os::serial::setSettings(app, arena.dword(portRecord(arena, number) + serial::kHandle), *line);
    }
    return leavePorts(arena);
}

/* 0x51b8a0: how much a port has received. */
nfs::u32 frontend::netlinks::serialInCount(App* app, u32 number)
{
    Arena arena(app);
    ensurePortsLock(arena);
    enterPorts(arena);
    u32 count = 0;
    if (serialIsOpen(app, number) != 0)
        count = arena.dword(portRecord(arena, number) + serial::kInCount);
    leavePorts(arena);
    return count;
}

/* 0x51b900: how much room a port has to send. */
nfs::u32 frontend::netlinks::serialOutRoom(App* app, u32 number)
{
    Arena arena(app);
    ensurePortsLock(arena);
    enterPorts(arena);
    u32 room = 0;
    if (serialIsOpen(app, number) != 0)
        room = serial::kRingSize - arena.dword(portRecord(arena, number) + serial::kOutCount);
    leavePorts(arena);
    return room;
}

/* 0x51b970: what a port has received copied out, left in the ring.  How much. */
nfs::u32 frontend::netlinks::serialPeek(App* app, u32 number, u32 length, u32 out)
{
    Arena arena(app);
    u32 first = 0, second = 0;
    ensurePortsLock(arena);
    enterPorts(arena);
    if (serialIsOpen(app, number) != 0)
    {
        const u32 available = arena.dword(portRecord(arena, number) + serial::kInCount);
        if (sign(length) > sign(available))
            length = available;
        const u32 record = portRecord(arena, number);
        const u32 at = arena.dword(record + serial::kInFirst);
        first = length;
        if (sign(at + length) > sign(serial::kRingSize))
        {
            second = length - (serial::kRingSize - at);
            first = length - second;
        }
        if (first != 0)
        {
            const u32 now = portRecord(arena, number);
            ea::moveMemory(app, out, arena.dword(now + serial::kInFirst) + now + serial::kInRing, first);
        }
        if (second != 0)
            ea::moveMemory(app, out + first, portRecord(arena, number) + serial::kInRing, second);
    }
    leavePorts(arena);
    return second + first;
}

/* 0x51ba50: what a port has received taken out of the ring, its thread told.  How much. */
nfs::u32 frontend::netlinks::serialRead(App* app, u32 number, u32 length, u32 out)
{
    Arena arena(app);
    ensurePortsLock(arena);
    enterPorts(arena);
    const u32 got = serialPeek(app, number, length, out);
    if (got != 0)
    {
        const u32 record = portRecord(arena, number);
        arena.setDword(record + serial::kInCount, arena.dword(record + serial::kInCount) - got);
        const u32 now = portRecord(arena, number);
        arena.setDword(now + serial::kInFirst, (got + arena.dword(now + serial::kInFirst)) & serial::kRingMask);
        serialCommand(app, number, 1);
    }
    leavePorts(arena);
    return got;
}

/* 0x51bbd0: what is wanted from a port read once it is there or the time is up.  How much. */
nfs::u32 frontend::netlinks::serialWaitIn(App* app, u32 number, u32 length, u32 out, u32 timeout)
{
    Arena arena(app);
    if (sign(length) > sign(serial::kRingSize))
        reportError(arena, kSourceFile, 0x550c58, 0x471, 0x550c68, serial::kRingSize);
    if (serialIsOpen(app, number) == 0)
        return 0;
    const u32 deadline = arena.dword(kClockTicks) + timeout;
    while (sign(length) > sign(arena.dword(portRecord(arena, number) + serial::kInCount))
           && sign(deadline) > sign(arena.dword(kClockTicks)))
        ea::sleepFor(app, 0);
    const u32 got = serialRead(app, number, length, out);
    return got;
}

}  // namespace nfs3hp
