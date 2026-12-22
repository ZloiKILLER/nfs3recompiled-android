#include "native_frontend_netlibrary.h"
#include "native_ea_files.h"
#include "native_ea_net.h"
#include "native_ea_support.h"
#include "crt.h"
#include "native_game.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_netsession.h"
#include "native_frontend_netlinks.h"
#include "native_frontend_connect.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_debugscreen.h"
#include "os_time.h"
#include "port_snd_stream_calls.h"
#include <nfs3hp.h>
#include "os_files.h"
#include "os_system.h"
#include "os_net.h"
#include "os_window.h"
#include "native_frontend_appwindow.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <optional>
#include <type_traits>
#include <utility>
#include <cstddef>

namespace nfs3hp
{
}  // namespace nfs3hp

/* EA's network library, the parts of it left:
 *
 *   TCP          win\tcp.c: the listening thread and a connection's sends and receives
 *                (0x4f6490 to 0x4f7420);
 *   IPX          win\ipx.c: Winsock opened, the advertising thread (0x4f63d0, 0x4f7830,
 *                0x5127d0 to 0x512d70);
 *   TAPI         win\tapipkt.c: the modem's line and the thread that dials (0x4f9a50 to 0x4fa780);
 *   the queues   cmn\queue.c: 0x1c bytes each, +0 how many, +4 flags (1 changed, 2 its lock
 *                its own), +8 first, +0xc last, +0x10 and +0x14 a priority's function and
 *                argument, +0x18 the lock (0x50dcd0 to 0x50e9b0);
 *   LAYER        cmn\layer.c: a packet handed up a connection's layers (0x512470 to 0x5126f0);
 *   sessions     the messages of a session's players (0x512f60 to 0x5133a0).
 *
 * All their state stays in arena memory.  Windows' functions are the port's own, called as C++; the
 * network and the serial port are the port's (os_net.h).
 *
 * Each function a typed core in frontend::netlibrary (native_frontend_netlibrary.h).  A core calls the cores of
 * this file and of native_frontend_netsession.cpp as C++, and the typed cores of other files
 * too, the functions the network's records and the queues name as well, by the number read
 * there (net_ids.h).  A function's locals are its own C++ ones: the queue walks, the layers' pieces
 * and the select sets take records of the caller's. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;

constexpr u32 kTraceLevel = 0x566de0;   // how much 0x512180 is asked to log
constexpr u32 kErrorFile = 0x552190, kErrorFunction = 0x552194, kErrorLine = 0x552198;
constexpr u32 kMemoryGroup = 0x5643f4;  // what the library's allocations are tagged with
constexpr u32 kNetLock = 0x564480;      // the sockets' critical section
constexpr u32 kNow = 0x79c1a4;
constexpr u32 kTicksPerSecond = 0x5643d8;

u32 swapped(u32 v)
{
    return (v << 24) | ((v & 0xff00) << 8) | ((v >> 8) & 0xff00) | (v >> 24);
}

void copyDwords(Arena& g, u32 to, u32 from, u32 count)
{
    g.copyDwords(to, from, count);
}

/* A number of `bytes` bytes in network order at `at`, read as the library's macro reads it:
 * a whole dword swapped and shifted down. */
u32 bigEndian(Arena& g, u32 at, u32 bytes)
{
    const u32 shift = 0x20 - bytes * 8;
    return swapped(g.dword(at)) >> (shift & 31);
}

/* A line of the log: its text, the address it is about, the data and how many bytes of it. */
void logEvent(Arena& g, u32 text, u32 what, u32 data, u32 bytes, u32 stackWord = 0)
{
    frontend::netlibrary::commEvent(g.app(), text, what, data, bytes, stackWord, stackWord);
}

/* The same line, on the arena's own thread. */
void logEventStopping(Arena& g, u32 text, u32 what, u32 data, u32 bytes, u32 stackWord = 0)
{
    frontend::netlibrary::commEvent(g.app(), text, what, data, bytes, stackWord, stackWord);
}

/* 0x4f5040 (NET_checkplayer): whether `player` is the NET object `net`'s; the object's check reads
 * `other` too (TCP's compares the addresses of both). */
u32 playerChecked(Arena& g, u32 net, u32 player, u32 other)
{
    return u32(ea::netPlayerChecked(g.app(), net, player, other));
}

/* The source position the library leaves for 0x401010 before a report. */
void setErrorAt(Arena& g, u32 file, u32 function, u32 line)
{
    g.setDword(kErrorFile, file);
    g.setDword(kErrorFunction, function);
    g.setDword(kErrorLine, line);
}

/* The session messages' four-letter types, 0x5133a0. */
constexpr u32 kMsgAdd = 0xea616464, kMsgBad = 0xea626164, kMsgBye = 0xea627965, kMsgDat = 0xea646174;
constexpr u32 kMsgDec = 0xea646563, kMsgGet = 0xea676574, kMsgNo = 0xea6e6f21, kMsgOla = 0xea6f6c61;
constexpr u32 kMsgOpn = 0xea6f706e, kMsgOut = 0xea6f7574, kMsgPly = 0xea706c79, kMsgReq = 0xea726571;
constexpr u32 kMsgRsp = 0xea727370, kMsgSrv = 0xea737276;

constexpr u32 kPulseTime = 0x566dd4, kAliveTime = 0x566dd8;
constexpr u32 kOwnPlayer = 0x1c;        // in a NET object: this player's address
constexpr u32 kPlayerRecord = 0x64;     // a player in a game: 100 bytes
constexpr u32 kPlayers = 0x88;          // in a game
constexpr u32 kPlayerMask = 0x50;       // in a game: a bit for each player present

/* An IPX gathering's send: the sessions' NET object (a session's +0x10, a served game's +4) is the gathering's
 * service, whose transport (+8) is IPX's: 0x4f60b0.  `bytes` is the length of `data`. */
u32 ipxSent(Arena& g, u32 state, u32 whom, u32 kind, u32 data, u32 bytes)
{
    return frontend::netsession::ipxSend(g.app(), state, whom, kind, data, bytes);
}

/* An endpoint's function (+0x14 its turn, +0x18 its loss, +0x20 its receive): the connections are the
 * game's endpoints (0x7a22e8 on), whose functions netsession::endpointHandlers sets and serviceCall fills with
 * Handler::Nothing where they are 0.  `endpoint` is the connection the function is of, `data` and `length`
 * the packet a receive is handed. */
u32 endpointCall(Arena& g, u32 handler, u32 endpoint, u32 data = 0, u32 length = 0)
{
    return frontend::netsession::handlerCall(g.app(), netid::Handler(handler), endpoint, data, length);
}

/* A stream's notice that something came (the modem's and the serial port's callback): what their open was
 * handed, the layer's (a Notify), called with the stream `object`. */
u32 noticeCall(Arena& g, u32 notify, u32 object)
{
    return frontend::netlinks::noticeCall(g.app(), netid::Notify(notify), object);
}

/* A peer to let in (connect.cpp's 0x49f4b0): the NET object's +0x10, which initService was handed as a
 * flag -- set or 0, which the callers test for -- called with the peer's `address`. */
u32 peerQueued(Arena& g, u32 address)
{
    return frontend::connect::queuePeer(g.app(), address);
}

}  // namespace

/* The port's own line in logcat for what 0x512180 logs (native_vertices.cpp). */
bool commEventTrace(nfs::App* app, nfs::u32 text, nfs::u32 whatAddress, nfs::u32 dataAddress, nfs::u32 bytes);

namespace
{

/* 0x512180's core: a line in the network's log, a ring of 64-byte records at [0x5689d0]: the time,
 * the dword at `what` (0 for none), how many bytes of `data`, the second stack word, flags (1 a text,
 * 2 an address, 4 data, 8 the first stack word set) and data and text after them, the two no more
 * than 0x35 bytes.  Printed too when [0x5689d4] says so.  `whatAddress` and `dataAddress` what the
 * port's trace shows of the two (their addresses in the game's memory, 0 for a function's own). */
u32 logged(nfs::App* app, u32 text, const std::uint8_t* what, const std::uint8_t* data,
           u32 bytes, u32 flagged, u32 kindWord, u32 whatAddress, u32 dataAddress)
{
    commEventTrace(app, text, whatAddress, dataAddress, bytes);
    Arena g(app);
    constexpr u32 kLog = 0x5689d0, kLogLock = 0x5689cc, kPrinted = 0x5689d4, kThreadId = 0x5689d8;
    constexpr u32 kSize = 0xa0b090, kHead = 0xa0b094, kUsed = 0xa0b098;
    const std::uint8_t kind = std::uint8_t(kindWord);
    if (g.dword(kLog) != 0)
    {
        fe::enterLock(g, g.dword(kLogLock));
        const u32 used = g.dword(kUsed), size = g.dword(kSize);
        const u32 slot = u32(s32(g.dword(kHead) + used) % s32(size));
        const u32 record = g.dword(kLog) + (slot << 6);
        if (used != size)
            g.setDword(kUsed, used + 1);
        else
            g.setDword(kHead, u32(s32(g.dword(kHead) + 1) % s32(size)));

        std::uint8_t textLength = 0;
        if (text != 0)
        {
            const u32 length = g.length(text);
            textLength = std::uint8_t(length >= 0x35 ? 0x35 : length);
        }
        std::uint8_t dataLength = 0;
        if (data != nullptr)
        {
            const s32 room = s32(0x35 - u32(textLength));
            dataLength = std::uint8_t(room > s32(bytes) ? bytes : u32(room));
        }
        g.setByte(record + 8, dataLength);
        std::uint8_t flags = flagged != 0 ? 8 : 0;
        g.setByte(record + 0xa, flags);
        g.setDword(record, g.dword(kNow));
        g.setByte(record + 9, kind);
        u32 to = record + 0xb;
        if (data != nullptr && dataLength != 0)
        {
            flags |= 4;
            g.setByte(record + 0xa, flags);
            for (std::uint8_t i = 0; i < dataLength; ++i)
                g.setByte(to++, data[i]);
        }
        if (text != 0 && textLength != 0)
        {
            flags |= 1;
            g.setByte(record + 0xa, flags);
            for (std::uint8_t i = 0; i < textLength; ++i)
                g.setByte(to++, g.byte(text + i));
            g.setByte(to, 0);
        }
        u32 first = 0;
        if (what != nullptr)
        {
            std::memcpy(&first, what, 4);
            g.setDword(record + 4, first);
            flags |= 2;
            g.setByte(record + 0xa, flags);
        }
        else
        {
            g.setDword(record + 4, 0);
        }
        if (g.dword(kPrinted) != 0)
        {
            ea::monoPrinted(g.app(), 0x55016cu,
                                                  arena::Words({ g.dword(record), g.byte(kThreadId), kind,
                                                                 flagged != 0 ? u32(0x550108) : u32(0x550110),
                                                                 first, text != 0 ? text : u32(0x550168), bytes }));
        }
        fe::leaveLock(g, g.dword(kLogLock));
    }
    return g.dword(kLog) != 0 ? 1 : 0;
}

}  // namespace

/* 0x512180: logged, `what` and `data` in the game's memory (0 for none). */
u32 frontend::netlibrary::commEvent(App* app, u32 text, u32 what, u32 data, u32 bytes, u32 flagged, u32 kindWord)
{
    return logged(app, text, what != 0 ? &app->getMemory<std::uint8_t>(what) : nullptr,
                  data != 0 ? &app->getMemory<std::uint8_t>(data) : nullptr, bytes, flagged, kindWord, what, data);
}

/* 0x512180 for a caller whose `what` or `data` is its own (null for none). */
u32 frontend::netlibrary::host::commEvent(App* app, u32 text, const void* what, const void* data, u32 bytes,
                                    u32 flagged, u32 kindWord)
{
    return logged(app, text, static_cast<const std::uint8_t*>(what), static_cast<const std::uint8_t*>(data), bytes,
                  flagged, kindWord, 0, 0);
}

/* 0x513000: how many bits a word has set. */
u32 frontend::netlibrary::countBits(App* app, u32 value)
{
    u32 count = 0;
    while (value != 0)
    {
        value &= value - 1;
        ++count;
    }
    return count;
}

/* 0x513030: this game's description `game` sent to the address `to`, `id` the id of the request.  With no request, a game that has started says nothing. */
u32 frontend::netlibrary::sendGameInfo(App* app, u32 game, u32 to, u32 id)
{
    Arena g(app);
    const u32 net = g.dword(game + 4);
    if (id == 0 && g.dword(game + 8) != 0)
        return id;
    // The reply DEC, 0xac bytes (in the code's frame, from +8): the request's id, this player's address,
    // the game's fields in network order and its name.  The bytes the code does not write (+0x5c to +0x6c,
    // +0x70 to +0xac) are 0 here, and the message's reader reads none of them.
    constexpr u32 kReplySize = 0xac;
    std::uint8_t reply[kReplySize] = {};
    const auto at = [&](u32 offset) { return reply + offset - 8; };
    const auto putDword = [&](u32 offset, u32 value) { std::memcpy(at(offset), &value, 4); };
    const auto putWord = [&](u32 offset, std::uint16_t value) { std::memcpy(at(offset), &value, 2); };
    const auto shortHigh = [&](u32 field) {
        return std::uint16_t(swapped(u32(s32(g.dword(field)) >> 16)) >> 16);
    };
    const u32 type = kMsgDec;
    putDword(8, swapped(id));
    for (u32 i = 0; i < 4; ++i)
        *at(0x50 + i) = g.byte(game + 0x74 + i);
    putWord(0x54, shortHigh(game + 0x76));
    putWord(0x56, shortHigh(game + 0x78));
    putDword(0x58, swapped(g.dword(game + 0x7c)));
    putDword(0x5c, swapped(g.dword(game + 0x80)));
    putDword(0x60, swapped(g.dword(game + 0x84)));
    putDword(0x74, swapped(g.dword(game + 0x50)));
    std::memcpy(at(0xc), &app->getMemory<std::uint8_t>(net + kOwnPlayer), 5 * 4);
    std::strncpy(reinterpret_cast<char*>(at(0x30)), arena::text(app, game + 0x54), 0x20);
    for (u32 i = 0; i < 8; ++i)
        *at(0x28 + i) = g.byte(net + 0x94 + i);
    putDword(0x20, swapped(g.dword(net + 0x8c)));
    putWord(0x24, std::uint16_t(swapped(g.word(net + 0x90)) >> 16));
    putWord(0x26, std::uint16_t(swapped(g.word(net + 0x92)) >> 16));
    if (s32(g.dword(kTraceLevel)) >= 3)
    {
        frontend::netlibrary::host::commEvent(app, 0x550264u, &type, reply, kReplySize, 0u, 0u);
    }
    // An IPX gathering's send: the NET object's record is IPX's, whose +0x54 is 0x4f60b0 (ipxSent).
    return frontend::netsession::host::ipxSend(app, g.dword(net + 0xc), to, kMsgDec,
                                                               static_cast<const std::uint8_t*>(reply), kReplySize);
}

/* 0x5132a0: the player of a game at an address, his time last heard from set; 0 for none. */
u32 frontend::netlibrary::findPlayerByAddress(App* app, u32 game, u32 address)
{
    Arena g(app);
    u32 player = game + kPlayers;
    for (u32 i = 0;; ++i, player += kPlayerRecord)
    {
        if (g.dword(game + 0x84) - 1 <= i)
            return 0;
        if ((g.dword(game + kPlayerMask) & (u32(1) << (i & 31))) != 0
            && u32(ea::netPlayerChecked(app, g.dword(game + 4), address, player)) != 0)
        {
            g.setDword(game + i * kPlayerRecord + 0xe4, g.dword(kPulseTime));
            return player;
        }
    }
}

/* 0x513320: a player's record taken into a game's first empty place; his number, or 0 and a
 * printed complaint when there is none (the host has counted before this). */
u32 frontend::netlibrary::addNewPlayer(App* app, u32 game, u32 record)
{
    Arena g(app);
    for (u32 i = 0;; ++i)
    {
        if (i >= g.dword(game + 0x84) - 1)
        {
            ea::monoPrinted(g.app(), 0x55027cu, arena::Words({}));
            return 0;
        }
        const u32 bit = u32(1) << (i & 31);
        const u32 mask = g.dword(game + kPlayerMask);
        if ((mask & bit) != 0)
            continue;
        g.setDword(game + kPlayerMask, mask | bit);
        const u32 place = game + i * kPlayerRecord;
        copyDwords(g, place + kPlayers, record, 0x17);
        g.setDword(place + 0xe4, g.dword(kPulseTime));
        g.setDword(place + 0xe8, i);
        return i;
    }
}

/* 0x5133a0: a session message from an address: `session` the session waiting for answers, `from`
 * the address, `type` the type, `message` the message, `length` its length.  [+0x10] is the NET
 * object, whose +0x14 is the game this machine hosts: a host answers GET, ADD, REQ and SRV, a
 * client hears RSP, PLY, BAD and DEC; OPN, OLA, DAT, OUT and BYE go with either.  No caller reads
 * the result: 0. */
void frontend::netlibrary::sessionMessage(App* app, u32 session, u32 from, u32 type, u32 message, u32 length)
{
    Arena g(app);
    const u32 net = g.dword(session + 0x10);
    // The request's type and the reply's type, which the log shows.
    const u32 typeWord = type;
    u32 replyType = 0;
    // The reply: +0 the request's id, +4 an address, +0x18 its verdict, +0x1c a player.
    u32 reply[0x1e] = {};
    const auto send = [&](u32 size) {
        return frontend::netsession::host::ipxSend(app, g.dword(net + 0xc), from, replyType,
                                             reinterpret_cast<const std::uint8_t*>(reply), size);
    };
    const auto trace = [&](u32 level) { return s32(g.dword(kTraceLevel)) >= s32(level); };
    // The game's memory at `address`, nullptr for none.
    const auto arena = [&](u32 address) { return address != 0 ? &app->getMemory<std::uint8_t>(address) : nullptr; };
    // A line of the log: the word it is about and the bytes of the data.
    const auto log = [&](u32 text, const u32* what, const void* data, u32 bytes) {
        frontend::netlibrary::host::commEvent(app, text, what, data, bytes, 0u, 0u);
    };
    const auto logMessage = [&](u32 text) { log(text, &typeWord, arena(message), length); };
    const auto checkOwn = [&] { return playerChecked(g, net, from, net + kOwnPlayer); };

    switch (type)
    {
    case kMsgNo:
        if (trace(3))
            log(0x550380, nullptr, arena(from), 0x14);
        break;

    case kMsgOla:
    {
        const u32 game = g.dword(net + 0x14);
        if (game != 0)
        {
            const u32 player = findPlayerByAddress(app, game, from);
            if (player != 0 && trace(4))
                log(0x550388, &app->getMemory<u32>(player + 0x60), nullptr, 0);
            break;
        }
        if (g.dword(net + 0xa4) == 0 || g.dword(net + 0xa0) == 0)
            break;
        if (checkOwn() == 0)
            break;
        replyType = kMsgOla;
        g.setDword(net + 0xa4, g.dword(kPulseTime));
        // The data and its length are the game, 0 on this path.
        ipxSent(g, g.dword(net + 0xc), net + kOwnPlayer, kMsgOla, game, game);
        if (trace(4))
            log(0x550398, &typeWord, nullptr, 0);
        break;
    }

    case kMsgReq:
        if (net == 0 || g.dword(net + 0x14) == 0)
            break;
        {
            const u32 wanted = bigEndian(g, message, 4);
            const u32 game = g.dword(net + 0x14);
            sendGameInfo(app, game, from, wanted);
        }
        break;

    case kMsgSrv:
    {
        if (net == 0)
            break;
        const u32 game = g.dword(net + 0x14);
        if (game == 0)
            break;
        if (crt::strncmp(g.app(), game + 0xc, message, 0x20) != 0)
            break;
        sendGameInfo(app, g.dword(net + 0x14), from, 0u);
        break;
    }

    case kMsgOpn:
        if (trace(3))
            log(0x550378, nullptr, arena(from), 0x14);
        if (g.dword(net + 0x10) == 0)
            break;
        {
            const u32 refused = peerQueued(g, from);
            if (refused != 0)
                break;
            ipxSent(g, g.dword(net + 0xc), from, kMsgNo, 0, refused);
        }
        break;

    case kMsgOut:
    case kMsgBye:
    {
        if (trace(2))
            logMessage(0x5503a8);
        const u32 game = g.dword(net + 0x14);
        if (game == 0)
        {
            g.setDword(net + 0xa4, 0);
            g.setDword(net + 0xa0, 0);
            break;
        }
        const u32 player = findPlayerByAddress(app, game, from);
        if (player == 0)
            break;
        const u32 hosting = g.dword(net + 0x14);
        const s32 offset = s32(player - (hosting + kPlayers));
        const s32 index = offset / s32(kPlayerRecord);
        const u32 othersMask = ~(u32(1) << (u32(index) & 31));
        g.setDword(hosting + kPlayerMask, g.dword(hosting + kPlayerMask) & othersMask);
        g.setDword(player + 0x5c, 0);
        break;
    }

    case kMsgDat:
    {
        const u32 game = g.dword(net + 0x14);
        if (game != 0)
        {
            findPlayerByAddress(app, game, from);
            break;
        }
        if (checkOwn() == 0 || g.dword(net + 0xa0) == 0)
            break;
        g.setDword(net + 0xa0, g.dword(kAliveTime));
        break;
    }

    case kMsgGet:
    {
        if (g.dword(net + 0x14) == 0)
            break;
        // Answered with the player asked for, or the host himself for -1; a number past the game's places
        // (counted as addNewPlayer counts them) is nobody's.
        replyType = kMsgPly;
        std::memcpy(&reply[1], arena(message + 4), 5 * sizeof(u32));
        u32 size = 0x78;
        reply[0] = g.dword(message);
        reply[6] = g.dword(message + 0x18);
        const u32 which = bigEndian(g, message + 0x18, 4);
        if (which == 0xffffffff)
        {
            std::memcpy(&reply[7], arena(net + 0x30), 0x17 * sizeof(u32));
        }
        else if (which >= g.dword(g.dword(net + 0x14) + 0x84) - 1
                 || (g.dword(g.dword(net + 0x14) + kPlayerMask) & (u32(1) << (which & 31))) == 0)
        {
            size -= 0x5c;
            replyType = kMsgBad;
        }
        else
        {
            std::memcpy(&reply[7], arena(g.dword(net + 0x14) + which * kPlayerRecord + kPlayers), 0x17 * sizeof(u32));
        }
        if (trace(3))
            log(0x5502dc, &replyType, reply, size);
        send(size);
        break;
    }

    case kMsgAdd:
    {
        const u32 game = g.dword(net + 0x14);
        if (game == 0)
            break;
        if (g.dword(game + 8) != 0)
            break;
        const u32 known = findPlayerByAddress(app, game, from);
        replyType = kMsgRsp;
        reply[0] = g.dword(message);

        if (known != 0)
        {
            reply[6] = swapped(1);
            const s32 index = s32(known - (g.dword(net + 0x14) + kPlayers)) / s32(kPlayerRecord);
            reply[7] = swapped(u32(index));
            if (trace(4))
                log(0x55033c, &replyType, arena(from), 0x14);
        }
        else
        {
            u32 verdict = 0, text = 0;
            const u32 hosting = g.dword(net + 0x14);
            const u32 most = g.dword(hosting + 0x84) - 1;
            if (countBits(app, g.dword(hosting + kPlayerMask)) >= most)
            {
                verdict = 0xfffffffe;
                text = 0x550330;
            }
            else
            {
                const u32 password = g.dword(net + 0x14) + 0x3c;
                if (g.byte(password) != 0 && crt::strncmp(g.app(), password, message + 0x18, 0x10) != 0)
                {
                    verdict = 0xffffffff;
                    text = 0x550324;
                }
                else
                {
                    // A new player: his record is what he sent, with the address he came from.
                    const u32 record = message + 0x28;
                    const u32 slot = addNewPlayer(app, g.dword(net + 0x14), record);
                    copyDwords(g, record, from, 5);
                    const u32 now = g.dword(net + 0x14);
                    // The served game's handler: what gatherNewGame was handed, from NET_newgame's
                    // one caller (connect.cpp, kQueuePeerByName): 0x49f470, called with the record.
                    if (g.dword(now + 0x4c) != 0
                        && frontend::connect::queuePeerByName(app, record) == 0)
                    {
                        const u32 hostingNow = g.dword(net + 0x14);
                        g.setDword(hostingNow + kPlayerMask, g.dword(hostingNow + kPlayerMask) & ~(u32(1) << (slot & 31)));
                        verdict = 0xfffffffd;
                        text = 0x550318;
                    }
                    else
                    {
                        reply[6] = swapped(1);
                        reply[7] = swapped(slot);
                        std::memcpy(&reply[1], arena(message + 4), 0x14);
                        if (trace(3))
                            log(0x55030c, &replyType, arena(from), 0x14);
                    }
                }
            }
            if (text != 0)
            {
                reply[6] = swapped(verdict);
                if (trace(3))
                    log(text, &replyType, arena(from), 0x14);
            }
        }
        const u32 refused = send(0x20);
        if (refused == 0 && trace(3))
            log(0x550348, &replyType, arena(from), 0x14);
        break;
    }

    case kMsgPly:
    case kMsgBad:
    {
        if (checkOwn() == 0)
        {
            if (trace(3))
                logMessage(0x550300);
            break;
        }
        if (g.dword(net + 0xa0) != 0)
            g.setDword(net + 0xa0, g.dword(kAliveTime));
        const u32 id = bigEndian(g, message, 4);
        if (g.dword(session + 0x18) == 0 || id != g.dword(session))
        {
            if (trace(3))
                logMessage(0x5502f4);
            break;
        }
        if (trace(3))
            logMessage(0x5502e8);
        if (typeWord == kMsgPly)
        {
            // The players' callback gatherEnumPlayers keeps in its request: nothing in the port calls
            // that (the kind's +0x30), so it is dropped, as a callback that is not kept is.
            g.setDword(session + 0x18, 0);
        }
        g.setDword(session, 0);
        g.setDword(session + 4, 1);
        break;
    }

    case kMsgRsp:
    {
        if (checkOwn() == 0)
        {
            if (trace(3))
                logMessage(0x55036c);
            break;
        }
        if (bigEndian(g, message, 4) != g.dword(session))
        {
            if (trace(3))
                logMessage(0x550360);
            break;
        }
        if (trace(3))
            logMessage(0x550354);
        const u32 verdict = bigEndian(g, message + 0x18, 4);
        g.setDword(session + 4, verdict);
        g.setDword(session, 0);
        if (verdict != 1)
            break;
        copyDwords(g, net + kOwnPlayer, message + 4, 5);
        g.setDword(net + 0xa4, g.dword(kPulseTime));
        g.setDword(net + 0xa0, g.dword(kAliveTime));
        break;
    }

    case kMsgDec:
    {
        // The host's description: wanted by a session looking for games (id 0), or the
        // one asked by id, from the host this machine is with.
        const u32 id = bigEndian(g, message, 4);
        bool wanted = id == 0 && g.dword(session) == 0 && g.dword(session + 0x14) != 0;
        if (!wanted && g.dword(session + 0x14) == 0)
        {
            const u32 waitedFor = g.dword(session);
            if (waitedFor != 0 && id == waitedFor && checkOwn() != 0)
                wanted = true;
        }
        if (!wanted)
            break;
        if (g.dword(net + 0xa0) != 0 && g.dword(session + 0x14) == 0)
            g.setDword(net + 0xa0, g.dword(kAliveTime));
        g.setByte(session + 0x3c, std::uint8_t(bigEndian(g, message + 0x48, 1)));
        g.setByte(session + 0x3d, std::uint8_t(bigEndian(g, message + 0x49, 1)));
        g.setByte(session + 0x3e, std::uint8_t(bigEndian(g, message + 0x4a, 1)));
        g.setByte(session + 0x3f, std::uint8_t(bigEndian(g, message + 0x4b, 1)));
        g.setWord(session + 0x40, std::uint16_t(bigEndian(g, message + 0x4c, 2)));
        g.setWord(session + 0x42, std::uint16_t(bigEndian(g, message + 0x4e, 2)));
        g.setDword(session + 0x44, bigEndian(g, message + 0x50, 4));
        g.setDword(session + 0x48, bigEndian(g, message + 0x54, 4));
        g.setDword(session + 0x4c, bigEndian(g, message + 0x58, 4));
        crt::strncpy(app, session + 0x1c, message + 0x28, 0x20u);
        const u32 mask = bigEndian(g, message + 0x6c, 4);
        g.setDword(session + 4, 1);
        g.setDword(session + 8, mask);
        if (trace(3))
            logMessage(0x5502d0);
        if (g.dword(session + 0x14) == 0)
            break;
        // The games' callback: what gatherRequest keeps at +0x14 of its request, what NET_getgames hands
        // it from its one caller (connect.cpp, kSessionFound): 0x49f380.
        const u32 keep = frontend::connect::sessionFound(app, net, session + 0x1c, from);
        if (keep == 0)
            g.setDword(session + 0x14, 0);
        break;
    }

    default:
        if (trace(3))
            logMessage(0x5503b0);
        break;
    }
}

/* ---------------------------------------------------------------------------
 * cmn\queue.c: the queues
 * ------------------------------------------------------------------------- */
namespace
{

constexpr u32 kQueueFile = 0x54fbb8, kQueueUninitialized = 0x54fbcc;  // "cmn\queue.c", "%s - UNINITIALIZED QUEUE %08x USED.\n"
constexpr u32 kQCount = 0, kQFlags = 4, kQFirst = 8, kQLast = 0xc, kQPriority = 0x10, kQPriorityArg = 0x14, kQLock = 0x18;

/* A queue with no lock is reported, and the code goes on with it: what Error gives back, `handedBack` what it
 * gives back when it is already under way. */
u32 reportQueue(Arena& g, u32 function, u32 line, u32 queue, u32 handedBack)
{
    setErrorAt(g, kQueueFile, function, line);
    return ea::errorLeaves(g.app(), handedBack, kQueueUninitialized,
                                                arena::Words{function, queue});
}

void setChanged(Arena& g, u32 queue)
{
    g.setByte(queue + kQFlags, std::uint8_t(g.byte(queue + kQFlags) | 1));
}

/* A queue's priority of an element: what its +0x10 (a QueuePriority, set by qinit and qinitpeer) orders by. */
u32 queuePriority(Arena& g, u32 queue, u32 element)
{
    return frontend::netlibrary::queueKeyOf(g.app(), g.dword(queue + kQPriority), element);
}

}  // namespace

/* What a queue (+0x10, a QueuePriority) orders `element` by: the element itself by default, the file
 * requests' sort key, the reliable layer's packet order.  A queue not made has none: 0. */
u32 frontend::netlibrary::queueKeyOf(App* app, u32 priority, u32 element)
{
    switch (netid::QueuePriority(priority))
    {
    case netid::QueuePriority::Default:
        return element;
    case netid::QueuePriority::SortKey:
        return frontend::eashapes::sortKey(app, element);
    case netid::QueuePriority::PacketKey:
        return frontend::netlinks::packetQueueKey(app, element);
    case netid::QueuePriority::None:
        break;
    }
    return 0;
}

/* 0x50dcd0: qinit: the queue `queue` with a lock of its own, `priority` its priority (none: the default). */
u32 frontend::netlibrary::qinit(App* app, u32 queue, netid::QueuePriority priority, u32 argument)
{
    Arena g(app);
    const u32 lock = u32(ea::newLock(app));
    g.setDword(queue + kQCount, 0);
    g.setDword(queue + kQFlags, 2);
    g.setDword(queue + kQFirst, 0);
    g.setDword(queue + kQLast, 0);
    g.setDword(queue + kQLock, lock);
    g.setDword(queue + kQPriority, u32(priority != netid::QueuePriority::None ? priority : netid::QueuePriority::Default));
    const u32 lockSet = g.dword(queue + kQLock);
    g.setDword(queue + kQPriorityArg, argument);
    u32 result = lock;  // the lock, or what the report leaves
    if (lockSet == 0)
        result = reportQueue(g, 0x54fbc4, 0x8b, queue, queue);
    return result;
}

/* 0x50dd60: qinitpeer: a queue that shares the lock of the queue `peer`. */
u32 frontend::netlibrary::qinitpeer(App* app, u32 queue, netid::QueuePriority priority, u32 argument, u32 peer)
{
    Arena g(app);
    const u32 sharedLock = g.dword(peer + kQLock);
    g.setDword(queue + kQCount, 0);
    g.setDword(queue + kQFlags, 0);
    g.setDword(queue + kQFirst, 0);
    g.setDword(queue + kQLast, 0);
    g.setDword(queue + kQLock, sharedLock);
    g.setDword(queue + kQPriority, u32(priority != netid::QueuePriority::None ? priority : netid::QueuePriority::Default));
    const u32 lockSet = g.dword(queue + kQLock);
    g.setDword(queue + kQPriorityArg, argument);
    u32 result = queue;  // the queue, or what the report leaves
    if (lockSet == 0)
        result = reportQueue(g, 0x54fbf4, 0xc7, queue, queue);
    return result;
}

/* 0x50de50: qpush: an element at the head. */
u32 frontend::netlibrary::qpush(App* app, u32 queue, u32 element)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fc08, 0x128, queue, queue);
    if (element != 0)
    {
        g.setDword(element, g.dword(queue + kQFirst));
        g.setDword(queue + kQFirst, element);
        g.setDword(queue + kQCount, g.dword(queue + kQCount) + 1);
        if (g.dword(element) == 0)
            g.setDword(queue + kQLast, element);
        setChanged(g, queue);
    }
    return fe::leaveLock(g, g.dword(queue + kQLock));
}

/* 0x50ded0: qbottom: an element at the tail. */
u32 frontend::netlibrary::qbottom(App* app, u32 queue, u32 element)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fc10, 0x13c, queue, queue);
    if (element != 0)
    {
        const u32 last = g.dword(queue + kQLast);
        g.setDword(element, 0);
        g.setDword(queue + kQLast, element);
        g.setDword(queue + kQCount, g.dword(queue + kQCount) + 1);
        if (last != 0)
            g.setDword(last, element);
        else
            g.setDword(queue + kQFirst, element);
        setChanged(g, queue);
    }
    return fe::leaveLock(g, g.dword(queue + kQLock));
}

/* 0x50df60: qpop: the element at the head, taken off; 0 for none. */
u32 frontend::netlibrary::qpop(App* app, u32 queue)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fc18, 0x17b, queue, 0);
    const u32 first = g.dword(queue + kQFirst);
    if (first != 0)
    {
        if (first == g.dword(queue + kQLast))
        {
            g.setDword(queue + kQLast, 0);
            g.setDword(queue + kQFirst, 0);
        }
        else
        {
            g.setDword(queue + kQFirst, g.dword(first));
        }
        g.setDword(queue + kQCount, g.dword(queue + kQCount) - 1);
        g.setDword(first, 0);
    }
    setChanged(g, queue);
    fe::leaveLock(g, g.dword(queue + kQLock));
    return first;
}

/* 0x50dff0: qpoplast: the element at the tail, taken off; 0 for none. */
u32 frontend::netlibrary::qpoplast(App* app, u32 queue)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fc20, 0x190, queue, 0);
    const u32 last = g.dword(queue + kQLast);
    if (last != 0)
    {
        const u32 first = g.dword(queue + kQFirst);
        g.setDword(queue + kQCount, g.dword(queue + kQCount) - 1);
        if (last == first)
        {
            g.setDword(queue + kQFirst, 0);
            g.setDword(queue + kQLast, 0);
        }
        else
        {
            // The tail walks up from the head to the element before the last.
            g.setDword(queue + kQLast, first);
            for (;;)
            {
                const u32 at = g.dword(queue + kQLast);
                const u32 next = g.dword(at);
                if (next == last)
                {
                    g.setDword(at, 0);
                    break;
                }
                g.setDword(queue + kQLast, next);
            }
        }
        g.setDword(last, 0);
    }
    setChanged(g, queue);
    fe::leaveLock(g, g.dword(queue + kQLock));
    return last;
}

/* 0x50e0a0: qinsert: an element in the order of the queue's priority function. */
u32 frontend::netlibrary::qinsert(App* app, u32 queue, u32 element)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (element == 0)
        return fe::leaveLock(g, g.dword(queue + kQLock));
    const u32 priority = queuePriority(g, queue, element);
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fc2c, 0x1d8, queue, queue);
    g.setDword(queue + kQCount, g.dword(queue + kQCount) + 1);
    u32 at = g.dword(queue + kQFirst), before = 0;
    while (at != 0 && queuePriority(g, queue, at) < priority)
    {
        before = at;
        at = g.dword(at);
    }
    g.setDword(element, at);
    if (before != 0)
        g.setDword(before, element);
    else
        g.setDword(queue + kQFirst, element);
    if (at == 0)
        g.setDword(queue + kQLast, element);
    setChanged(g, queue);
    return fe::leaveLock(g, g.dword(queue + kQLock));
}

/* 0x50e2d0: qlowpriority: the priority of the element at the head, -1 for none. */
u32 frontend::netlibrary::qlowpriority(App* app, u32 queue)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fc50, 0x2b9, queue, 0);
    u32 priority = 0xffffffff;
    if (g.dword(queue + kQFirst) != 0)
        priority = queuePriority(g, queue, g.dword(queue + kQFirst));
    fe::leaveLock(g, g.dword(queue + kQLock));
    return priority;
}

/* 0x50e3f0: qfind: the first element the function `match` says yes to, `argument` its argument. */
u32 frontend::netlibrary::qfind(App* app, u32 queue, Match match, u32 argument)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fc70, 0x303, queue, queue);
    u32 at = g.dword(queue + kQFirst);
    while (at != 0 && match != nullptr && match(app, at, argument) == 0)
        at = g.dword(at);
    fe::leaveLock(g, g.dword(queue + kQLock));
    return at;
}

namespace
{

/* qfetch's work, `test` the function asked of each element (none: the first is taken). */
template <class Test>
u32 fetchedBy(nfs::App* app, u32 queue, bool haveTest, Test test)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
    {
        setErrorAt(g, kQueueFile, 0x54fc94, 0x36a);
        ea::error(app, kQueueUninitialized, arena::Words{ 0x54fc94, queue });
    }
    u32 element = g.dword(queue + kQFirst);
    while (element != 0 && haveTest)
    {
        if (test(element) != 0)
            break;
        element = g.dword(element);
    }
    if (element != 0)
    {
        if (ea::queueUnlinked(app, queue, element) == 0)
        {
            setErrorAt(g, kQueueFile, 0x54fc94, 0x373);
            ea::error(app, 0x54fc9c, arena::Words({}));
            element = 0;
        }
    }
    fe::leaveLock(g, g.dword(queue + kQLock));
    return element;
}

}  // namespace

/* 0x50e5a0: qfetch: under the queue's lock, the first element `test` says yes to, taken off the queue
 * (0 for none). */
u32 frontend::netlibrary::qfetch(App* app, u32 queue, Match test, u32 argument)
{
    return fetchedBy(app, queue, test != nullptr, [&](u32 element) { return test(app, element, argument); });
}

/* qfetch with a test that takes the caller's own record. */
u32 frontend::netlibrary::qfetch(App* app, u32 queue, HostMatch test, const void* context)
{
    return fetchedBy(app, queue, test != nullptr, [&](u32 element) { return test(app, element, context); });
}

/* 0x50e500: qfindpriority: the element of exactly a priority; 0 for none. */
u32 frontend::netlibrary::qfindpriority(App* app, u32 queue, u32 priority)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fc84, 0x321, queue, 0);
    u32 at = g.dword(queue + kQFirst);
    while (at != 0 && queuePriority(g, queue, at) < priority)
        at = g.dword(at);
    if (at != 0 && queuePriority(g, queue, at) != priority)
        at = 0;
    fe::leaveLock(g, g.dword(queue + kQLock));
    return at;
}

namespace
{

/* qiterate's work, `visit` the function called on each element. */
template <class Visiting>
u32 iteratedBy(nfs::App* app, u32 queue, Visiting visit)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    const u32 wasChanged = g.dword(queue + kQFlags) & 1;
    g.setByte(queue + kQFlags, std::uint8_t(g.byte(queue + kQFlags) & 0xfe));
    fe::leaveLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fda4, 0x3f6, queue, queue);
    u32 called = 0;
    for (u32 at = g.dword(queue + kQFirst); at != 0 && (g.byte(queue + kQFlags) & 1) == 0; at = g.dword(at))
    {
        if (visit(at) == 0)
            setChanged(g, queue);
        ++called;
    }
    fe::enterLock(g, g.dword(queue + kQLock));
    if ((g.byte(queue + kQFlags) & 1) == 0)
        called = 0xffffffff;
    g.setDword(queue + kQFlags, g.dword(queue + kQFlags) | wasChanged);
    fe::leaveLock(g, g.dword(queue + kQLock));
    return called;
}

/* qsafeiterate's work: iteratedBy with the lock held all along. */
template <class Visiting>
u32 safelyIteratedBy(nfs::App* app, u32 queue, Visiting visit)
{
    Arena g(app);
    fe::enterLock(g, g.dword(queue + kQLock));
    if (g.dword(queue + kQLock) == 0)
        reportQueue(g, 0x54fdb0, 0x414, queue, 0);
    const u32 called = iteratedBy(app, queue, visit);
    fe::leaveLock(g, g.dword(queue + kQLock));
    return called;
}

}  // namespace

/* 0x50e8e0: qiterate: a function on each element until the queue changes, outside the lock;
 * -1 when it came to the end with no change, else how many it was called for.  A function that
 * answers 0 counts as a change: the walk stops there. */
u32 frontend::netlibrary::qiterate(App* app, u32 queue, Visit function, u32 argument)
{
    return iteratedBy(app, queue, [&](u32 element) { return function(app, element, argument); });
}

/* 0x50e9b0: qsafeiterate: qiterate with the lock held all along. */
u32 frontend::netlibrary::qsafeiterate(App* app, u32 queue, Visit function, u32 argument)
{
    return safelyIteratedBy(app, queue, [&](u32 element) { return function(app, element, argument); });
}

/* qsafeiterate with a function that takes the caller's own record. */
u32 frontend::netlibrary::qsafeiterate(App* app, u32 queue, HostVisit function, void* context)
{
    return safelyIteratedBy(app, queue, [&](u32 element) { return function(app, element, context); });
}

/* ---------------------------------------------------------------------------
 * cmn\layer.c: a packet handed up a connection's layers
 * ------------------------------------------------------------------------- */

/* 0x512470: under the last layer: the `pieceCount` pieces at `pieces`, {length, bytes} each,
 * gathered into one block for the connection's own function. */
u32 frontend::netlibrary::layerReceiveLast(App* app, u32 connection, u32 pieceCount, const Piece* pieces)
{
    Arena g(app);
    const s32 count = s32(pieceCount);
    u32 total = 0;
    for (s32 i = 0; i < count; ++i)
        total += pieces[i].length;
    setErrorAt(g, 0x550194, 0x5501b4, 0x4a);
    const u32 block = u32(ea::reserved(app, 0x5501c4, total, 0));
    u32 to = block;
    for (s32 i = 0; i < count; ++i)
    {
        const Piece& piece = pieces[i];
        if (piece.length != 0)
            std::memcpy(&app->getMemory<std::uint8_t>(to), piece.bytes, piece.length);
        to += piece.length;
    }
    const u32 result = endpointCall(g, g.dword(connection + 0x20), connection, block, total);
    ea::purgeBlock(app, block);
    return result;
}

/* 0x5125b0: to the layer of an index in the queue of layers on the stack, or past the last. */
u32 frontend::netlibrary::layerCallUnpacker(App* app, u32 first, u32 index, u32 second, const Piece* pieces,
                                      u32 layers)
{
    Arena g(app);
    if (s32(index) >= 0 && index < ea::queueLengthOf(g.app(), layers))
    {
        g.setDword(layers + 0x1c, index);
        const u32 layer = ea::queueElementAt(g.app(), layers, index);
        if (layer == 0)
        {
            setErrorAt(g, 0x550194, 0x5501f4, 0x78);
            ea::error(app, 0x5501e0u, arena::Words({}));
        }
        // A layer's unpacker: nothing adds a layer to a connection's queue (connInitFilter makes it empty), so
        // there is none to call.
        return 0;
    }
    return layerReceiveLast(app, first, second, pieces);
}

/* 0x512650: from the top of a connection's layers `layers`: the `count` pieces at `pieces`. */
u32 frontend::netlibrary::layerReceiveFromTop(App* app, u32 first, u32 count, const Piece* pieces, u32 layers)
{
    Arena g(app);
    return layerCallUnpacker(app, first, 0, count, pieces, layers);
}

/* 0x512660: CONN_initfilter: a connection's queue of layers. */
u32 frontend::netlibrary::connInitFilter(App* app, u32 connection)
{
    Arena g(app);
    setErrorAt(g, 0x550194, 0x550208, 0x9a);
    const u32 queue = u32(ea::reserved(app, 0x5501c4, 0x20, g.dword(kMemoryGroup)));
    g.setDword(connection + 0x30, queue);
    qinit(app, queue, netid::QueuePriority::Default, 0);
    return g.dword(connection + 0x30) != 0 ? 1 : 0;
}

/* 0x5126f0: a packet `packet` of `length` bytes received on a connection: one piece for the layers. */
u32 frontend::netlibrary::layerReceive(App* app, u32 connection, const std::uint8_t* packet, u32 length)
{
    Arena g(app);
    // The one piece: its length and where it is.
    const Piece piece = { length, packet };
    return layerReceiveFromTop(app, connection, 1u, &piece, g.dword(connection + 0x30));
}

/* ---------------------------------------------------------------------------
 * win\tcp.c: connections over TCP, and Winsock opened for IPX and TCP
 * ------------------------------------------------------------------------- */
namespace
{

using os::net::Error;

// Why a network call failed, as the game's log shows it.
u32 errorNumber(Error error)
{
    return u32(error);
}

// What a send says when the socket cannot take it now, and should be tried again.
bool sendLater(Error error)
{
    return error == Error::wouldBlock || error == Error::noBuffers;
}

constexpr u32 kOpenQueue = 0x9f2628, kFreeQueue = 0x9f260c;  // connections up, connections done with
constexpr u32 kMaxPacket = 0x9f37e8;   // word; the largest datagram the network told of, 0 for none (the port's never tells)
constexpr u32 kListener = 0x9f37f0;    // what the TCP thread listens with
constexpr u32 kNetCount = 0x566de4, kNetNames = 0x9f25d0, kNetTables = 0x9f25b0;

// A TCP connection's fields.
constexpr u32 kConnFunctions = 4, kConnBuffer = 0x10, kConnReady = 0x14, kConnClosing = 0x18, kConnUp = 0x24;
constexpr u32 kConnAddress = 0x34, kConnSocket = 0x48, kConnNet = 0x4c;

/* The errors with which a connection gives up for good, of those a socket that has not yet
 * connected may say; any other leaves it to try on.  accessDenied is the port's: what the
 * system refuses now it refuses the next time too.  (The local network Android 17 keeps from an app does
 * not end here: a TCP connection there only times out.) */
bool connectFailed(Error error)
{
    switch (error)
    {
    case Error::fault: case Error::invalid: case Error::accessDenied:
    case Error::familyNotSupported: case Error::addressInUse: case Error::addressNotAvailable:
    case Error::networkDown: case Error::networkUnreachable:
    case Error::isConnected: case Error::connectionRefused: case Error::hostDown: case Error::hostUnreachable:
        return true;
    default:
        return false;
    }
}

/* What 0x4f63d0 and 0x4f7830 share: the network's kind added to the list (what its name and its table
 * are, in the one number). */
void addNetKind(Arena& g, netid::Kind kind)
{
    const u32 count = g.dword(kNetCount);
    g.setDword(kNetNames + count * 4, u32(kind));
    g.setDword(kNetTables + count * 4, u32(kind));
    g.setDword(kNetCount, count + 1);
}

}  // namespace

/* 0x4f6350: what is queued for an address flushed: `packet` a packet whose first 20 bytes are the
 * address, or 0, `rest` the rest for 0x4f5ac0 by way of the frame. */
u32 frontend::netlibrary::tcpFlushQueue(App* app, u32 owner, u32 packet, u32 rest)
{
    Arena g(app);
    frontend::netsession::PacketAsk ask = {};
    ask.logged = rest;
    ask.kind = rest;
    if (packet != 0)
    {
        std::memcpy(ask.address, &app->getMemory<std::uint8_t>(packet), sizeof ask.address);
        ask.service = owner;
    }
    if (s32(g.dword(kTraceLevel)) >= 4)
        frontend::netlibrary::host::commEvent(app, 0x54d2b4, &ask.logged,
                                        packet != 0 ? &app->getMemory<std::uint8_t>(packet) : nullptr, 0x14, 0u, 0u);
    qsafeiterate(app, owner + 0x8c, &frontend::netsession::markPacket, &ask);
    ea::eventSet(app, g.dword(owner + 0x1c));
    return 1;
}

/* 0x4f63d0: IPX's kind of network, once: Winsock tried, and the list told if it will do.
 * `remember` what to remember; the kind's record, or 0.  The code tries it between Winsock's start and
 * its end, which the host's sockets do not need. */
u32 frontend::netlibrary::ipxOpenWinsock(App* app, u32 remember)
{
    Arena g(app);
    constexpr u32 kOpened = 0x566e84, kRemembered = netid::recordOf(netid::Kind::Ipx), kRecord = netid::guidOf(netid::Kind::Ipx);
    if (g.dword(kNetLock) == 0)
        g.setDword(kNetLock, u32(ea::newLock(app)));
    if (g.dword(kOpened) == 0)
    {
        const u32 found = netsession::ipxOpen(app, 0, 0, 0);
        if (found != 0)
        {
            g.setDword(kOpened, 1);
            netsession::ipxClose(app, found);
            addNetKind(g, netid::Kind::Ipx);
            if (remember != 0)
                g.setDword(kRemembered, remember);
        }
    }
    return g.dword(kOpened) != 0 ? kRecord : 0;
}

/* 0x4f7830: the same for TCP: Windows has a network, Winsock starts and a socket can be made
 * (the host's sockets need no start). */
u32 frontend::netlibrary::tcpOpenWinsock(App* app, u32 remember)
{
    Arena g(app);
    constexpr u32 kOpened = 0x566f48, kRemembered = netid::recordOf(netid::Kind::Tcp), kRecord = netid::guidOf(netid::Kind::Tcp);
    if (g.dword(kNetLock) == 0)
        g.setDword(kNetLock, u32(ea::newLock(app)));
    if (g.dword(kOpened) == 0 && os::window::kNetworkPresent)
    {
        if (const std::optional<os::Handle> probe = os::net::open(app, os::net::Kind::tcp))
        {
            addNetKind(g, netid::Kind::Tcp);
            os::net::close(app, *probe);
            g.setDword(kOpened, 1);
            if (remember != 0)
                g.setDword(kRemembered, remember);
        }
    }
    return g.dword(kOpened) != 0 ? kRecord : 0;
}

/* 0x4f6490: a TCP socket bound to a port, -1 for none. */
u32 frontend::netlibrary::tcpListenSocket(App* app, u32 port)
{
    const std::optional<os::Handle> socket = os::net::open(app, os::net::Kind::tcp);
    if (!socket)
        return os::net::kNoSocket;
    // Any address of this machine's.
    if (os::net::bind(app, *socket, os::net::Endpoint::inet(0, std::uint16_t(port))) == Error::none)
        return *socket;
    os::net::close(app, *socket);
    return os::net::kNoSocket;
}

/* 0x4f6510: a socket made non-blocking, reusable and without Nagle's delay; and, the port's own, one that
 * fails soon after its other end has gone without a word, where the race would stand still for minutes. */
u32 frontend::netlibrary::tcpSetSocketOptions(App* app, u32 socket)
{
    os::net::setWaits(app, socket, false);
    os::net::setLiveness(app, socket);
    // The code asks for the address to be reused too: the port's TCP sockets always are, and a
    // port in use is never shared.
    return os::net::setNoDelay(app, socket, true) == Error::none ? 0 : 0xffffffff;
}

/* 0x4f6570: one connection into select's three sets, for qsafeiterate: `context` the SelectFrame of
 * 0x4f68c0 (the listener, the read, write and except sets and the connections so added). */
u32 frontend::netlibrary::tcpFillSelectSets(App* app, u32 connection, void* context)
{
    Arena g(app);
    SelectFrame& sets = *static_cast<SelectFrame*>(context);
    constexpr u32 kMost = 0x40;
    if (netid::Layer(g.dword(connection + kConnFunctions)) != netid::Layer::Tcp || g.dword(connection + kConnSocket) == 0xffffffff
        || connection == g.dword(sets.listener + 0x38))
        return 1;
    const u32 added = sets.added;
    sets.added = added + 1;
    sets.connections[added] = connection;
    const u32 socket = g.dword(connection + kConnSocket);
    if (sets.reading.count < kMost)
        sets.reading.sockets[sets.reading.count++] = socket;
    if (sets.excepting.count < kMost)
        sets.excepting.sockets[sets.excepting.count++] = socket;
    if (g.word(g.dword(connection + kConnBuffer) + 6) != 0)
    {
        if (sets.writing.count < kMost)
            sets.writing.sockets[sets.writing.count++] = socket;
    }
    return 1;
}

/* 0x4f6640: a packet read from a connection's socket when it has all come: a length of two
 * bytes in network order, peeked at, then the whole of it peeked at and handed to the layers;
 * taken off the socket when they have used it.  1 when the connection is dead. */
u32 frontend::netlibrary::tcpReceivePacket(App* app, u32 listener, u32 connection)
{
    Arena g(app);
    std::uint8_t data[0x424] = {};
    const u32 buffer = g.dword(connection + kConnBuffer);
    const auto receive = [&](u32 bytes, bool peek) {
        return os::net::receive(app, g.dword(connection + kConnSocket), data, bytes, peek);
    };
    fe::enterLock(g, g.dword(kNetLock));
    u32 dead = 0;
    const auto readFailed = [&](const os::net::Result& got) {
        if (got.value == 0)
            dead = 1;
        else if (!got.ok() && got.error != Error::wouldBlock)
            dead = 1;
    };
    const os::net::Result peeked = receive(2, true);
    if (peeked.value == 0 || (!peeked.ok() && peeked.error != Error::wouldBlock))
    {
        dead = 1;
    }
    else if (peeked.value >= 2)
    {
        u32 head;
        std::memcpy(&head, data, sizeof head);
        const u32 size = swapped(head) >> 16;
        if (s32(size) > s32(u32(g.word(buffer + 4))))
        {
            dead = 1;
        }
        else
        {
            os::net::Result got = receive(size + 2, true);
            if (u32(got.value) == size + 2)
            {
                if (s32(g.dword(kTraceLevel)) >= 4)
                    logEventStopping(g, 0x54d2c8, 0, connection + kConnAddress, 0x14);
                if (layerReceive(app, connection, data + 2, size) != 0)
                    got = receive(size + 2, false);
            }
            readFailed(got);
        }
    }
    fe::leaveLock(g, g.dword(kNetLock));
    return dead;
}

/* 0x4f67b0: what is left of a connection's packet sent.  1 when the connection is dead. */
u32 frontend::netlibrary::tcpSendPending(App* app, u32 connection)
{
    Arena g(app);
    const u32 buffer = g.dword(connection + kConnBuffer);
    if (g.word(buffer + 6) == 0)
        return 0;
    fe::enterLock(g, g.dword(kNetLock));
    const os::net::Result sent = os::net::send(app, g.dword(connection + kConnSocket),
                                               arena::memory(app, g.dword(buffer + 8)), g.word(buffer + 6));
    u32 dead = 0;
    if (!sent.ok())
    {
        if (!sendLater(sent.error))
        {
            dead = 1;
            g.setWord(buffer + 6, 0);
        }
    }
    else if (sent.value > 0)
    {
        g.setWord(buffer + 6, std::uint16_t(g.word(buffer + 6) - u32(sent.value)));
        g.setDword(buffer + 8, g.dword(buffer + 8) + u32(sent.value));
    }
    fe::leaveLock(g, g.dword(kNetLock));
    return dead;
}

/* 0x4f6870: a dead connection closed and off the open queue, told to its owner. */
void frontend::netlibrary::tcpConnectionDropped(App* app, u32 connection)
{
    Arena g(app);
    os::net::close(app, g.dword(connection + kConnSocket));
    g.setDword(connection + kConnSocket, os::net::kNoSocket);
    // The last word is what qremove gives back for an element not there: 0.
    const u32 removed = u32(ea::queueRemoved(app, kOpenQueue, connection, 0u));
    if (removed == 0)
        return;
    g.setDword(connection + kConnUp, 0);
    endpointCall(g, g.dword(connection + kConnClosing), connection);
    qpush(app, kFreeQueue, connection);
}

/* 0x4f68c0: the TCP thread: selects over the listening socket, a connection going up and the
 * connections open, accepts, receives and sends, until the listener says stop.  Its frame is
 * what 0x4f6570 fills. */
void frontend::netlibrary::tcpServerThread(App* app)
{
    Arena g(app);
    constexpr u32 kStop = 0x46, kRunning = 0x47, kGame = 0x3c, kAccepted = 0x1c, kPeerAddress = 0x20;
    constexpr u32 kAcceptedBy = 0x34, kListenSocket = 0x18, kConnecting = 0x38;
    SelectFrame frame = {};
    const u32 listener = g.dword(kListener);
    frame.listener = listener;
    g.setByte(listener + kRunning, 1);
    while (g.byte(listener + kStop) == 0)
    {
        // A socket accepted and not yet taken up: closed when it has waited too long, or
        // the game does not want more.
        const u32 game = g.dword(listener + kGame);
        const u32 wants = game != 0 ? g.dword(game + 0x10) : 0;
        const u32 accepted = g.dword(listener + kAccepted);
        if (accepted != 0xffffffff)
        {
            bool stale = true;
            // The game is the NET object tcpHostGame hands tcpOpen: its +0x10 the peers' function (peerQueued).
            if (wants == 0 || peerQueued(g, listener + kPeerAddress) != 0)
                stale = s32(g.dword(kNow)) > s32(g.dword(listener + kAcceptedBy));
            if (stale)
            {
                os::net::close(app, g.dword(listener + kAccepted));
                g.setDword(listener + kAccepted, os::net::kNoSocket);
            }
        }
        frame.reading.count = 0;
        frame.writing.count = 0;
        frame.excepting.count = 0;
        frame.added = 0;
        if (g.dword(listener + kAccepted) == 0xffffffff)
        {
            frame.reading.count = 1;
            frame.reading.sockets[0] = g.dword(listener + kListenSocket);
        }
        else
        {
            ea::sleepFor(app, 1);
        }
        const u32 going = g.dword(listener + kConnecting);
        if (going != 0)
        {
            const u32 inWrite = frame.writing.count;
            if (inWrite < 0x40)
            {
                frame.writing.count = inWrite + 1;
                frame.writing.sockets[inWrite] = g.dword(going + kConnSocket);
            }
            const u32 inExcept = frame.excepting.count;
            if (inExcept < 0x40)
            {
                frame.excepting.count = inExcept + 1;
                frame.excepting.sockets[inExcept] = g.dword(g.dword(listener + kConnecting) + kConnSocket);
            }
        }
        qsafeiterate(app, kOpenQueue, &frontend::netlibrary::tcpFillSelectSets, &frame);
        fe::enterLock(g, g.dword(kNetLock));
        fe::leaveLock(g, g.dword(kNetLock));
        // A wait of 25 milliseconds at most.
        if (os::net::select(app, &frame.reading, &frame.writing, &frame.excepting, 25).ok())
        {
            if (os::net::contains(frame.reading, g.dword(listener + kListenSocket)))
            {
                const std::optional<os::net::Accepted> accepted = os::net::accept(app, g.dword(listener + kListenSocket));
                g.setDword(listener + kAccepted, accepted ? accepted->socket : os::net::kNoSocket);
                if (!accepted)
                {
                    // A listener that is gone ends the thread, and with it the open connections.  Any other
                    // failure is of the one connecting, or of room for one more: tried again.
                    const Error why = os::net::lastError();
                    if (why == Error::notSocket || why == Error::invalid)
                        g.setByte(listener + kStop, 1);
                    else
                        ea::sleepFor(app, 10);
                }
                else
                {
                    // The peer's address, its first word cleared, kept in the listener.
                    os::net::putInet(app, listener + kPeerAddress, accepted->peer);
                    g.setWord(listener + kPeerAddress, 0);
                    tcpSetSocketOptions(app, g.dword(listener + kAccepted));
                    g.setDword(listener + kAcceptedBy, g.dword(kNow) + (g.dword(kTicksPerSecond) << 2));
                }
            }
            const u32 connecting = g.dword(listener + kConnecting);
            if (connecting != 0)
            {
                if (os::net::contains(frame.excepting, g.dword(connecting + kConnSocket)))
                {
                    g.setDword(connecting + kConnUp, 0);
                    g.setDword(listener + kConnecting, 0);
                }
                else if (os::net::contains(frame.writing, g.dword(connecting + kConnSocket)))
                {
                    g.setDword(connecting + kConnUp, 1);
                    g.setDword(listener + kConnecting, 0);
                }
            }
            for (s32 i = 0; i < s32(frame.added); ++i)
            {
                const u32 connection = frame.connections[i];
                u32 dead = 0;
                if (g.dword(connection + kConnSocket) != os::net::kNoSocket && connection != connecting)
                {
                    if (os::net::contains(frame.reading, g.dword(connection + kConnSocket)))
                        dead = tcpReceivePacket(app, listener, connection);
                    if (os::net::contains(frame.writing, g.dword(connection + kConnSocket)))
                        dead |= tcpSendPending(app, connection);
                    if (os::net::contains(frame.excepting, g.dword(connection + kConnSocket)))
                        dead |= tcpExceptionSeen(app);
                }
                if (dead != 0 && connection != 0)
                    tcpConnectionDropped(app, connection);
            }
        }
    }
    g.setByte(listener + kRunning, 0);
}

/* 0x4f6c50: a connection opened over TCP: with no address, by waiting for someone to connect
 * to the thread; with one, by connecting there, the two ends' sockets racing, what is accepted
 * from that address winning.  1 when it is up. */
u32 frontend::netlibrary::tcpOpenConnection(App* app, u32 connection, u32 room)
{
    Arena g(app);
    constexpr u32 kAccepted = 0x1c, kPeerAddress = 0x20, kConnecting = 0x38;
    if (connection == 0)
        return room + 0xe;
    const u32 given = g.dword(connection + kConnBuffer);
    u32 buffer = given;
    if (given == 0)
    {
        const u32 size = room + 0xe;
        setErrorAt(g, 0x54d2d0, 0x54d2dc, 0x1ac);
        buffer = u32(ea::reserved(g.app(), 0x54d2f0u, size, g.dword(kMemoryGroup)));
    }
    g.setDword(buffer, g.dword(connection + kConnBuffer) == 0 ? 1 : 0);
    const u32 maximum = g.word(kMaxPacket);
    g.setWord(buffer + 6, 0);
    g.setDword(buffer + 8, 0);
    // The most a packet may be, sent or received, is what the buffer has room for.
    g.setWord(buffer + 4, std::uint16_t(maximum != 0 ? std::min(maximum - 2, room) : room));
    const u32 listener = g.dword(g.dword(connection + kConnNet) + 0xc);
    g.setDword(connection + kConnUp, 0);
    const std::uint16_t family = g.word(connection + kConnAddress);
    g.setDword(connection + kConnBuffer, buffer);

    const auto ready = [&] { return endpointCall(g, g.dword(connection + kConnReady), connection); };
    const auto oneSecond = [&](u32 ticks) {
        const s32 each = s32(0x3e8) / s32(ticks);
        ea::sleepFor(app, u32(each));
    };

    bool waiting = family == 0;  // no address, or given up
    if (waiting)
    {
        while (g.dword(listener + kAccepted) == 0xffffffff)
        {
            if (u32(ea::isThreadNow(app, 0)) != 0)
            {
                if (s32(u32(port::stream::runDueTasks(app, 0u))) < 0)
                    break;
            }
            else
            {
                ea::sleepFor(app, 0);
            }
            if (ready() != 0)
                break;
            oneSecond(g.dword(kTicksPerSecond));
        }
    }

    bool takeAccepted = false;
    if (g.dword(listener + kAccepted) != 0xffffffff)
    {
        takeAccepted = waiting
            || playerChecked(g, g.dword(connection + kConnNet), connection + kConnAddress, listener + kPeerAddress) != 0;
    }
    if (takeAccepted)
    {
        fe::enterLock(g, g.dword(kNetLock));
        g.setDword(connection + kConnSocket, g.dword(listener + kAccepted));
        copyDwords(g, connection + kConnAddress, listener + kPeerAddress, 5);
        g.setDword(connection + kConnUp, 1);
        g.setDword(listener + kAccepted, 0xffffffff);
        fe::leaveLock(g, g.dword(kNetLock));
    }
    else if (!waiting)
    {
        const auto giveUp = [&] {
            waiting = true;
            g.setDword(listener + kConnecting, 0);
            g.setDword(connection + kConnUp, 0);
        };
        g.setDword(listener + kConnecting, connection);
        const u32 address = connection + kConnAddress;
        while (!waiting)
        {
            if (u32(ea::isThreadNow(app, 0)) != 0)
            {
                if (s32(u32(port::stream::runDueTasks(app, 0u))) < 0)
                {
                    giveUp();
                    if (g.dword(listener + kConnecting) != 0)
                        continue;
                    break;
                }
            }
            else
            {
                ea::sleepFor(app, 0);
            }
            if (ready() != 0)
            {
                giveUp();
                if (g.dword(listener + kConnecting) != 0)
                    continue;
                break;
            }
            const u32 socket = tcpListenSocket(app, 0);
            const u32 until = os::time::ticks(g.app()) + 0x3e8;
            if (socket == 0xffffffff)
            {
                waiting = true;
                if (g.dword(listener + kConnecting) != 0)
                    continue;
                break;
            }
            tcpSetSocketOptions(app, socket);
            // The socket waits on nothing: the connection is under way, or refused at once.
            const os::net::Error error = os::net::connect(app, socket, os::net::inetAt(app, address));
            if (error == Error::wouldBlock)
            {
                g.setDword(connection + kConnSocket, socket);
                while (g.dword(listener + kConnecting) != 0)
                {
                    if (until <= os::time::ticks(g.app()))
                        break;
                    bool failed = false;
                    if (u32(ea::isThreadNow(app, 0)) != 0)
                        failed = s32(u32(port::stream::runDueTasks(app, 0u))) < 0;
                    else
                    {
                        ea::sleepFor(app, 0);
                    }
                    if (failed || ready() != 0)
                    {
                        giveUp();
                    }
                    else
                    {
                        oneSecond(g.dword(kTicksPerSecond));
                    }
                }
            }
            else if (connectFailed(error))
            {
                giveUp();
            }
            if (g.dword(connection + kConnUp) != 0)
            {
                if (g.dword(listener + kConnecting) != 0)
                    continue;
                break;
            }
            os::net::close(app, socket);
            if (g.dword(listener + kConnecting) == 0)
                break;
            // port: an attempt may fail at once, and the next one begins at once; the original went straight round.
            ea::sleepFor(app, 1);
        }
    }

    if (g.dword(connection + kConnUp) == 0 && g.dword(buffer) != 0)
    {
        g.setDword(connection + kConnBuffer, 0);
        ea::purgeBlock(app, buffer);
    }
    else if (g.dword(connection + kConnUp) != 0)
    {
        qpush(app, kOpenQueue, connection);
    }
    return g.dword(connection + kConnUp);
}

/* 0x4f7030: a packet sent on a connection: its length in network order before it, into the
 * connection's buffer, and what the socket will not take now left there.  0 while a packet
 * before it is still going, or when the socket is not connected yet. */
u32 frontend::netlibrary::tcpSendConnection(App* app, u32 connection, u32 data, u32 length)
{
    Arena g(app);
    const u32 buffer = g.dword(connection + kConnBuffer);
    const u32 room = g.word(buffer + 4);
    if (length > room)
    {
        setErrorAt(g, 0x54d2d0, 0x54d2f8, 0x22e);
        ea::error(app, 0x54d30cu, arena::Words({ room }));
    }
    if (g.word(buffer + 6) != 0)
        return 0;
    fe::enterLock(g, g.dword(kNetLock));
    g.setWord(buffer + 0xc, std::uint16_t(swapped(length) >> 16));
    ea::moveMemory(app, buffer + 0xe, data, length);
    const u32 whole = length + 2;
    g.setDword(buffer + 8, buffer + 0xc);
    g.setWord(buffer + 6, std::uint16_t(whole));
    const os::net::Result sent = os::net::send(app, g.dword(connection + kConnSocket),
                                               arena::memory(app, g.dword(buffer + 8)), whole & 0xffff);
    if (!sent.ok())
    {
        // The error where the log reads it (the code's frame).
        const u32 error = errorNumber(sent.error);
        if (s32(g.dword(kTraceLevel)) >= 4)
            host::commEvent(app, 0x54d344u, &error,
                                                     &app->getMemory<std::uint8_t>(connection + kConnSocket), 4u, 1u, 0u);
        if (sendLater(sent.error))
        {
            g.setWord(buffer + 6, 0);
            fe::leaveLock(g, g.dword(kNetLock));
            return 0;
        }
    }
    else if (sent.value > 0)
    {
        g.setWord(buffer + 6, std::uint16_t(g.word(buffer + 6) - u32(sent.value)));
        g.setDword(buffer + 8, g.dword(buffer + 8) + u32(sent.value));
        if (s32(g.dword(kTraceLevel)) >= 4)
            logEvent(g, 0x54d350, 0, connection + kConnAddress, 0x14);
    }
    fe::leaveLock(g, g.dword(kNetLock));
    return 1;
}

/* 0x4f71a0: a connection closed for good and its buffer freed if it was its own. */
u32 frontend::netlibrary::tcpCloseConnection(App* app, u32 connection)
{
    Arena g(app);
    if (u32(ea::queueRemoved(app, kOpenQueue, connection, 0)) != 0)
    {
        os::net::shutdown(app, g.dword(connection + kConnSocket));
        ea::sleepFor(app, 1);
        os::net::close(app, g.dword(connection + kConnSocket));
        g.setDword(connection + kConnSocket, os::net::kNoSocket);
        g.setDword(connection + kConnUp, 0);
        qpush(app, kFreeQueue, connection);
    }
    if (u32(ea::queueRemoved(app, kFreeQueue, connection, 0)) == 0)
        return 0;
    const u32 buffer = g.dword(connection + kConnBuffer);
    if (g.dword(buffer) != 0)
    {
        ea::purgeBlock(app, buffer);
        g.setDword(connection + kConnBuffer, 0);
    }
    return 1;
}

/* 0x4f7220: whether two addresses are the same: a dword, two words and 8 bytes. */
u32 frontend::netlibrary::tcpSameAddressParts(App* app, u32 first, u32 second)
{
    Arena g(app);
    if (g.dword(second) != g.dword(first))
        return 0;
    if (g.word(second + 4) != g.word(first + 4) || g.word(second + 6) != g.word(first + 6))
        return 0;
    for (u32 i = 0; i < 8; ++i)
        if (g.byte(first + 8 + i) != g.byte(second + 8 + i))
            return 0;
    return 1;
}

/* 0x4f7280: a game hosted over a network: `player` the player's address, `address` what it is opened
 * with, `port` the port it listens on, `gameName` the game's name and `playerName` the player's. */
u32 frontend::netlibrary::tcpHostGame(App* app, u32 net, u32 player, u32 address, u32 port, u32 gameName, u32 playerName)
{
    Arena g(app);
    constexpr u32 kOpenResult = 0x566f44, kAddressBytes = 0x10;
    if (tcpSameAddressParts(app, address, netid::guidOf(netid::Kind(g.dword(net + 8)))) == 0)
        return 0;
    netsession::servicesReady(app);
    // The NET object's transport (+8) is TCP's, which initService pairs with this kind.
    const u32 opened = tcpStartWinsock(app);
    g.setDword(kOpenResult, opened);
    if (opened == 0)
        return 0;
    // The port is the one handed (ecx): on port 0 the system picks one, which nobody joining knows.  The third word is 0.
    const u32 game = ealibrary::tcpOpen(app, port, net, 0u);
    g.setDword(net + 0xc, game);
    if (game == 0)
        return 0;
    ealibrary::tcpLocalName(app, game, net + 0x30);
    g.setDword(net + 0x9c, 1);
    g.setDword(net + 0x14, 0);
    ea::moveMemory(app, net + 0x8c, player, kAddressBytes);
    crt::strncpy(g.app(), net + 0x44, gameName, 0x33);
    crt::strncpy(g.app(), net + 0x78, playerName, 0x13);
    return g.dword(kOpenResult);
}

/* 0x4f7320: the game of a NET object ended: its players told, its game closed. */
u32 frontend::netlibrary::tcpEndGame(App* app, u32 net)
{
    Arena g(app);
    const u32 game = g.dword(net + 0xc);
    if (game == 0)
        return 1;
    if (g.dword(net + 0xa0) != 0)
    {
        ea::netGameEnded(app, net);
    }
    // The NET object's transport (+8) is TCP's (tcpHostGame).
    ealibrary::tcpClose(app, game);
    g.setDword(net + 0x9c, 0);
    g.setDword(net + 0xc, 0);
    return tcpStopWinsock(app);
}

/* 0x4f7370: what the kinds' tables hold for a function a kind has no need of. */
u32 frontend::netlibrary::returnZero(App* app)
{
    return 0;
}

/* 0x4f7380: a network over TCP: 0x4f5130 with this kind's layer. */
u32 frontend::netlibrary::tcpOpenNetwork(App* app, u32 settings, u32 first, u32 second)
{
    Arena g(app);
    if (settings != 0)
        g.setWord(settings + 0x28, 1);
    return netsession::serviceCall(app, settings, netid::Layer::Tcp, 0, first, second);
}

/* 0x4f73a0: Winsock started for one more user, a socket's limit read once; the largest packet
 * a connection will carry, 0 when Winsock will not start -- which the host's sockets, needing no
 * start, never are. */
u32 frontend::netlibrary::tcpStartWinsock(App* app)
{
    Arena g(app);
    constexpr u32 kUsers = 0x566e88;
    if (const std::optional<os::Handle> socket = os::net::open(app, os::net::Kind::tcp))
    {
        frontend::ealibrary::netLocalAddress(app, 0xa0b120);
        os::net::close(app, *socket);
    }
    g.setDword(kUsers, g.dword(kUsers) + 1);
    const u32 maximum = g.word(kMaxPacket);
    if (maximum == 0)
        return 0x400;
    const u32 room = maximum - 2;
    return s32(room) <= 0x400 ? room : 0x400;
}

/* 0x4f7420: one user of Winsock less, stopped with the last (the host's sockets have nothing to
 * let go); 0 when it was not started or would not stop. */
u32 frontend::netlibrary::tcpStopWinsock(App* app)
{
    Arena g(app);
    constexpr u32 kUsers = 0x566e88;
    const u32 users = g.dword(kUsers);
    if (users == 0)
        return 0;
    g.setDword(kUsers, users - 1);
    return 1;
}

/* ---------------------------------------------------------------------------
 * win\tapipkt.c: the modem, through TAPI, and the serial port's table
 * ------------------------------------------------------------------------- */
namespace
{

constexpr u32 kTapiFile = 0x54da88;
constexpr u32 kLineApp = 0x9f4d74, kDeviceCount = 0x9f4d90, kApiVersion = 0x9f4d8c, kDevCaps = 0x9f4d88;
constexpr u32 kModemCount = 0x9f4d80, kModems = 0x9f4d94, kModemSettings = 0x9f4d84, kLine = 0x9f4da0, kCall = 0x9f4da4;
constexpr u32 kModemHandle = 0x9f4da8, kModemState = 0x9f4d9c, kThreadStarting = 0x9f4d98, kThreadId = 0x9f4d70;
constexpr u32 kChosenDevice = 0x5671a8, kModemCallback = 0x5671ac, kSerialCallback = 0x9f4eac;
constexpr u32 kCommConfig = 0x9f4d78, kAnswerMode = 0x9f4d7c, kCommDcb = 0x9f3d60, kCommClass = 0x54db40;
constexpr u32 kReportStream = 0x564454, kReportText = 0x56abb4;
constexpr u32 kApiLow = 0x10004;       // the version of TAPI asked for, low and high
constexpr u32 kStateConnected = 9;

void fileReport(Arena& g, u32 text)
{
    g.setDword(kReportText, text);
    ea::reportedAt(g.app(), kReportStream, 1u, text, arena::Words({}));
}

/* The modem's thread told to stop: its loop's flag cleared, and its message queue would get
 * WM_USER+200 (0x4c8) -- the port has no thread's own messages, so the thread sees the
 * flag the next time its wait ends. */
void postQuit(Arena& g, u32 settings)
{
    g.setDword(settings + 0x34, 0);
}

/* What 0x4fa550 and 0x4fa780 share: the timeouts a network's settings leave at 0 taken from
 * the ticks of a second, and its kind. */
void fillTimeouts(Arena& g, u32 settings, u32 ticks, s32 second, std::uint16_t kind)
{
    if (settings == 0)
        return;
    if (g.word(settings + 0x2a) == 0)
        g.setWord(settings + 0x2a, std::uint16_t(s32(ticks) / 16));
    if (g.word(settings + 0x2c) == 0)
        g.setWord(settings + 0x2c, std::uint16_t(s32(ticks) / second));
    if (g.word(settings + 0x2e) == 0)
        g.setWord(settings + 0x2e, std::uint16_t(s32(ticks) / second));
    g.setWord(settings + 0x28, kind);
}

/* 0x4fa500 and 0x4fa730: bytes sent on an object's port, a failure's count made positive. */
u32 portSend(Arena& g, u32 object, u32 length, u32 buffer)
{
    const u32 port = g.dword(object + 0x38);
    const u32 result = frontend::netlinks::serialRead(g.app(), port, buffer, length);
    return s32(result) < 0 ? 0 - result : result;
}

/* 0x4fa530 and 0x4fa760: bytes received. */
u32 portReceive(Arena& g, u32 object, u32 length, u32 buffer)
{
    const u32 port = g.dword(object + 0x38);
    return frontend::netlinks::serialWriteWhole(g.app(), port, buffer, length);
}

}  // namespace

/* 0x4f9a50: the modem of an index chosen, the list made first if it has not been. */
u32 frontend::netlibrary::tapiSelectModem(App* app, u32 index)
{
    Arena g(app);
    if (g.dword(kModems) == 0)
        tapiEnumerateModems(app);
    if (s32(index) >= s32(g.dword(kModemCount)))
    {
        setErrorAt(g, kTapiFile, 0x54daec, 0x176);
        ea::error(g.app(), 0x54dafc, arena::Words({}));
        return 0;
    }
    g.setDword(kChosenDevice, g.dword(g.dword(kModems) + index * 8));
    return 1;
}

/* 0x4f9ac0: TapiEnumerateModems: the list of the lines that are modems, 20 places of a device
 * and its name; how many. */
u32 frontend::netlibrary::tapiEnumerateModems(App* app)
{
    Arena g(app);
    constexpr u32 kListBytes = 0xa0, kCapsDatamodem = 0x10;
    g.setDword(kModemCount, 0);
    const u32 window = ea::acquireWindow(app);
    // The window's module, for TAPI: the port's windows have none of their own, 0.
    NFS2_USE(window);
    const u32 instance = 0;
    if (frontend::debugscreen::lineInitialize(app, kLineApp, instance, 0x4f9500, 0, kDeviceCount) != 0)
        return 0;
    if (g.dword(kDeviceCount) == 0)
    {
        ea::sleepFor(app, 0x1f4);
        if (frontend::debugscreen::lineShutdown(app, g.dword(kLineApp)) != 0)
            fileReport(g, 0x54da70);
        return 0;
    }
    if (g.dword(kModems) != 0)
    {
        for (u32 at = 0; at != kListBytes; at += 8)
        {
            const u32 name = g.dword(g.dword(kModems) + at + 4);
            if (name != 0)
            {
                ea::purgeBlock(app, name);
            }
        }
        ea::purgeBlock(app, g.dword(kModems));
        g.setDword(kModems, 0);
    }
    setErrorAt(g, kTapiFile, 0x54db14, 0x1a9);
    g.setDword(kModems, u32(ea::reserved(app, 0x54db28, kListBytes, g.dword(kMemoryGroup))));
    for (u32 at = 0; at != kListBytes; at += 8)
    {
        g.setDword(g.dword(kModems) + at + 4, 0);
        g.setDword(g.dword(kModems) + at, 0);
    }
    std::uint8_t extension[0x10] = {};  // the line's extension id, which TAPI would fill
    for (u32 device = 0; device < g.dword(kDeviceCount); ++device)
    {
        if (frontend::debugscreen::lineNegotiateAPIVersion(app, g.dword(kLineApp), device, kApiLow,
                                                                          kApiLow, kApiVersion, extension) != 0)
            continue;
        if (tapiGetDevCaps(app, device) != 0 || (g.byte(g.dword(kDevCaps) + 0x3c) & kCapsDatamodem) == 0)
            continue;
        const u32 caps = g.dword(kDevCaps);
        setErrorAt(g, kTapiFile, 0x54db14, 0x1c1);
        const u32 name = u32(ea::reserved(app, 0x54db34, g.dword(caps + 0x20) + 1, g.dword(kMemoryGroup)));
        const u32 place = g.dword(kModems) + (g.dword(kModemCount) << 3);
        g.setDword(place + 4, name);
        const u32 caps2 = g.dword(kDevCaps);
        crt::strncpy(g.app(), g.dword(place + 4), g.dword(caps2 + 0x24) + caps2, g.dword(caps2 + 0x20));
        const u32 place2 = g.dword(kModems) + (g.dword(kModemCount) << 3);
        g.setByte(g.dword(place2 + 4) + g.dword(g.dword(kDevCaps) + 0x20), 0);
        g.setDword(place2, device);
        g.setDword(kModemCount, g.dword(kModemCount) + 1);
    }
    ea::sleepFor(app, 0x1f4);
    if (frontend::debugscreen::lineShutdown(app, g.dword(kLineApp)) != 0)
        fileReport(g, 0x54da70);
    return g.dword(kModemCount);
}

/* 0x4f9d20: the chosen line opened, its comm's settings seen to when asked for. */
u32 frontend::netlibrary::tapiOpenLine(App* app)
{
    Arena g(app);
    const u32 device = g.dword(kChosenDevice);
    std::uint8_t extension[0x10] = {};  // the line's extension id, which TAPI would fill
    if (device == 0xffffffff)
        return 0;
    if (frontend::debugscreen::lineNegotiateAPIVersion(app, g.dword(kLineApp), device, kApiLow,
                                                                      kApiLow, kApiVersion, extension) != 0)
        return 0;
    if (tapiGetDevCaps(app, g.dword(kChosenDevice)) != 0)
        return 0;
    const u32 mode = g.dword(kAnswerMode) != 0 ? 4 : 1;
    const u32 app_ = g.dword(kLineApp);
    if (frontend::debugscreen::lineOpen(app, app_, g.dword(kChosenDevice), kLine, g.dword(kApiVersion), 0, 0,
                                                       mode, 0x10, 0) != 0)
        return 0;
    if (g.dword(kCommConfig) != 0)
    {
        tapiSetCommConfig(app);
        const u32 caps = g.dword(kDevCaps);
        frontend::debugscreen::lineSetStatusMessages(app, g.dword(kLine), g.dword(caps + 0x80), 0);
    }
    return 1;
}

/* 0x4f9df0: the line's comm port asked for, its DCB read into 0x9f3d60 and the handle closed. */
u32 frontend::netlibrary::tapiGetCommHandleConfig(App* app)
{
    Arena g(app);
    constexpr u32 kBytes = 0x1f40;
    // The line's device id, which TAPI would fill: its size first, a word at +0x14 where the comm handle is.
    u32 id[kBytes / 4 + 2] = {};
    id[0] = kBytes;
    if (frontend::debugscreen::lineGetID(app, g.dword(kLine), 0, 0, 1, id, kCommClass) != 0)
        return 0;
    u32 handle;
    std::memcpy(&handle, reinterpret_cast<const std::uint8_t*>(id) + id[0x14 / 4], sizeof handle);
    const bool read = os::serial::settings(app, handle).has_value();
    os::files::close(handle);  // the comm port is a file (os::serial)
    // The port's ports have no settings to read: the configuration at kCommDcb is never filled.
    if (!read)
        return 0;
    g.setDword(kCommConfig, kCommDcb + 0x3c);
    return 1;
}

/* 0x4f9ea0: the chosen device's configuration read, its low three bits of settings cleared,
 * and set again. */
u32 frontend::netlibrary::tapiSetCommConfig(App* app)
{
    Arena g(app);
    constexpr u32 kBytes = 0x1f40;
    // The device's configuration, which TAPI would fill: its room first, then what it needs, the part to set
    // at +0x14.
    u32 config[kBytes / 4 + 2] = {};
    config[0] = kBytes;
    if (frontend::debugscreen::lineGetDevConfig(app, g.dword(kChosenDevice), config, kCommClass) != 0
        || config[1] > config[0])
        return 0;
    std::uint8_t* const data = reinterpret_cast<std::uint8_t*>(config) + config[0x14 / 4];
    std::uint8_t& settings = data[0x3c + 0x20];
    settings = std::uint8_t(settings & 0xf8);
    const u32 result = frontend::debugscreen::lineSetDevConfig(app, g.dword(kChosenDevice), data,
                                                                         config[0x10 / 4], kCommClass);
    return result != 0 ? 1 : 0;
}

/* 0x4f9f30: TapiGetDevCaps: a device's capabilities in [0x9f4d88], the block made as large as
 * it says it needs; TAPI's error, or 0. */
u32 frontend::netlibrary::tapiGetDevCaps(App* app, u32 device)
{
    Arena g(app);
    const auto drop = [&] {
        ea::purgeBlock(app, g.dword(kDevCaps));
        g.setDword(kDevCaps, 0);
    };
    if (g.dword(kDevCaps) != 0)
        drop();
    setErrorAt(g, kTapiFile, 0x54db50, 0x25a);
    u32 size = 0xf0;
    u32 block = u32(ea::reserved(app, 0x54db60, size, g.dword(kMemoryGroup)));
    g.setDword(kDevCaps, block);
    g.setDword(block, size);
    for (;;)
    {
        const u32 caps = g.dword(kDevCaps);
        const u32 error = frontend::debugscreen::lineGetDevCaps(app, g.dword(kLineApp), device,
                                                                         g.dword(kApiVersion), 0, caps);
        if (error != 0)
        {
            drop();
            return error;
        }
        size = g.dword(g.dword(kDevCaps) + 4);
        if (size <= g.dword(g.dword(kDevCaps)))
            return 0;
        ea::purgeBlock(app, g.dword(kDevCaps));
        setErrorAt(g, kTapiFile, 0x54db50, 0x26f);
        block = u32(ea::reserved(app, 0x54db60, size, g.dword(kMemoryGroup)));
        g.setDword(kDevCaps, block);
        g.setDword(block, size);
    }
}

/* 0x4fa030: TapiMakeCall: a number dialled on the open line. */
u32 frontend::netlibrary::tapiMakeCall(App* app, u32 number)
{
    Arena g(app);
    if (number == 0 || g.dword(kLine) == 0)
        return 0;
    setErrorAt(g, kTapiFile, 0x54db70, 0x287);
    const u32 parameters = u32(ea::reserved(app, 0x54db80, 0x70, g.dword(kMemoryGroup)));
    crt::memset(g.app(), parameters, 0, 0x70);
    g.setDword(parameters, 0x70);
    g.setDword(parameters + 4, 1);
    g.setDword(parameters + 0x10, 0x10);
    g.setDword(parameters + 0x2c, 0xbb8);
    const u32 result = frontend::debugscreen::lineMakeCall(app, g.dword(kLine), kCall, number, 0, parameters);
    ea::purgeBlock(app, parameters);
    if (s32(result) < 0)
    {
        g.setDword(kModemState, 0xf);
        return 0;
    }
    return 1;
}

/* 0x4fa0f0: TapiGetModemHandle: the comm handle of the call in [0x9f4da8]; 0, or -1. */
u32 frontend::netlibrary::tapiGetModemHandle(App* app)
{
    Arena g(app);
    setErrorAt(g, kTapiFile, 0x54db94, 0x2aa);
    u32 block = u32(ea::reserved(app, 0x54dba8, 0x18, g.dword(kMemoryGroup)));
    g.setDword(block, 0x18);
    for (;;)
    {
        if (frontend::debugscreen::lineGetID(app, 0, 0, g.dword(kCall), 4, arena::memory(app, block), kCommClass) != 0)
        {
            ea::purgeBlock(app, block);
            return 0xffffffff;
        }
        const u32 needed = g.dword(block + 4);
        if (needed <= g.dword(block))
        {
            g.setDword(kModemHandle, g.dword(block + g.dword(block + 0x14)));
            ea::purgeBlock(app, block);
            return 0;
        }
        ea::purgeBlock(app, block);
        setErrorAt(g, kTapiFile, 0x54db94, 0x2bd);
        block = u32(ea::reserved(app, 0x54dba8, needed, g.dword(kMemoryGroup)));
        g.setDword(block, needed);
    }
}

/* 0x4fa1d0: the call dropped. */
void frontend::netlibrary::tapiHangUp(App* app)
{
    Arena g(app);
    if (g.dword(kCall) != 0)
    {
        constexpr u32 kDropText = 0x54dbb8;
        frontend::debugscreen::lineDrop(app, g.dword(kCall), 0, 0);
        fileReport(g, kDropText);
    }
}

/* 0x4fa210: the modem's thread: the modem chosen, TAPI set up, the number dialled, and
 * the port's events handed to the window's procedure until told to stop; then the line hung
 * up. */
u32 frontend::netlibrary::tapiThread(App* app)
{
    Arena g(app);
    if (tapiSelectModem(app, g.dword(g.dword(kModemSettings) + 0x3c)) == 0)
    {
        g.setDword(kModemState, 0x80000002);
        g.setDword(kModemSettings, 0);
        return 0;
    }
    const u32 state = frontend::appfiles::tapiSetup(
        app, u32(g.dword(g.dword(kModemSettings) + 0x68) == 0 ? 1 : 0));
    g.setDword(kModemState, state);
    if (g.dword(kModemState) == 0)
    {
        g.setDword(kModemState, 2);
        const u32 number = g.dword(g.dword(kModemSettings) + 0x68);
        const u32 up = number == 0 || tapiMakeCall(app, number) != 0 ? 1 : 0;
        g.setDword(g.dword(kModemSettings) + 0x34, up);
        g.setDword(kThreadStarting, 0);
        while (g.dword(g.dword(kModemSettings) + 0x34) != 0)
        {
            const os::window::Event event = os::window::wait(app);
            if (event.kind == os::window::Event::Kind::stop)
            {
                ea::sleepFor(app, 1);
            }
            else
            {
                frontend::appwindow::dispatchEvent(app, event);
            }
        }
        tapiHangUp(app);
    }
    return frontend::ealibrary::lineShutdown(app);
}

/* 0x4fa310: a modem connection opened: the thread started and waited for, then the object's
 * function (+0x14) until it says stop or the thread has done; the port opened on the handle. */
u32 frontend::netlibrary::modemOpen(App* app, u32 settings, u32 callback)
{
    Arena g(app);
    g.setDword(kModemSettings, settings);
    g.setDword(kModemCallback, callback);
    g.setDword(kModemState, 0);
    g.setDword(settings + 0x38, 0xffffffff);
    g.setDword(settings + 0x34, 0);
    g.setDword(kThreadStarting, 1);
    const auto oneSecond = [&] {
        const s32 ticks = s32(g.dword(kTicksPerSecond));
        ea::sleepFor(app, u32(s32(0x3e8) / ticks));
    };
    if (u32(ea::threadStarted(app, [](App* app) { frontend::netlibrary::tapiThread(app); }, 0u, 1u,
                              0x9f4d60u)) == 0)
    {
        g.setDword(kModemState, 1);
    }
    else
    {
        while (g.dword(kThreadStarting) != 0)
            oneSecond();
        while (g.dword(kThreadStarting) == 0)
        {
            if (endpointCall(g, g.dword(settings + 0x14), settings) != 0)
                break;
            if (u32(ea::isThreadNow(app, 0)) != 0)
            {
                if (s32(u32(port::stream::runDueTasks(app, 0u))) < 0)
                    break;
            }
            else
            {
                ea::sleepFor(app, 0);
            }
            oneSecond();
        }
        if (g.dword(kThreadStarting) == 0 || g.dword(kModemState) != kStateConnected)
            postQuit(g, settings);
    }
    if (g.dword(settings + 0x34) != 0 && g.dword(kModemState) == kStateConnected && g.dword(kModemHandle) != 0)
        g.setDword(settings + 0x38, frontend::netlinks::serialOpenHandle(app, 0xffffffff,
                                                                                            g.dword(kModemHandle)));
    return g.dword(settings + 0x34);
}

/* 0x4fa450: a modem connection closed: the thread told. */
u32 frontend::netlibrary::modemClose(App* app, u32 settings)
{
    Arena g(app);
    postQuit(g, settings);
    return 1;
}

/* 0x4fa480: a modem connection polled: told to close unless connected; the callback with
 * what has come; whether it is still up. */
u32 frontend::netlibrary::modemPoll(App* app, u32 object)
{
    Arena g(app);
    if (g.dword(kModemState) != kStateConnected)
    {
        postQuit(g, object);
    }
    else if (g.dword(kModemCallback) != 0 && modemReceiveReady(app, object) != 0)
    {
        noticeCall(g, g.dword(kModemCallback), object);
    }
    return g.dword(object + 0x34);
}

/* 0x4fa4e0: whether the modem's port will take more. */
u32 frontend::netlibrary::modemSendReady(App* app, u32 object)
{
    Arena g(app);
    return frontend::netlinks::serialOutRoom(app, g.dword(object + 0x38));
}

/* 0x4fa4f0: whether the modem's port has something. */
u32 frontend::netlibrary::modemReceiveReady(App* app, u32 object)
{
    Arena g(app);
    return frontend::netlinks::serialInCount(app, g.dword(object + 0x38));
}

/* 0x4fa500: bytes sent over the modem. */
u32 frontend::netlibrary::modemSend(App* app, u32 object, u32 length, u32 buffer)
{
    Arena g(app);
    return portSend(g, object, length, buffer);
}

/* 0x4fa530: bytes received over the modem. */
u32 frontend::netlibrary::modemReceive(App* app, u32 object, u32 length, u32 buffer)
{
    Arena g(app);
    return portReceive(g, object, length, buffer);
}

/* 0x4fa550: a network over the modem: 0x4f5130 with the modem's stream. */
u32 frontend::netlibrary::modemOpenNetwork(App* app, u32 settings, u32 second, u32 mode)
{
    Arena g(app);
    const u32 ticks = g.dword(kTicksPerSecond);
    fillTimeouts(g, settings, ticks, 4, 6);
    g.setDword(kTicksPerSecond, ticks);
    return netsession::serviceCall(app, settings,
                                                      mode == 0xffffffff ? netid::Layer::Unreliable : netid::Layer::Reliable,
                                                      u32(netid::Stream::Modem), second, mode);
}

/* 0x4fa5f0: a modem's name by its index, 0 for none. */
u32 frontend::netlibrary::modemName(App* app, u32 index)
{
    Arena g(app);
    if (g.dword(kModems) == 0)
        tapiEnumerateModems(app);
    if (s32(index) < 0 || index >= g.dword(kModemCount))
        return 0;
    return g.dword(g.dword(kModems) + index * 8 + 4);
}

/* 0x4fa620: a connection over a serial port opened, with the speed and so on in its settings. */
u32 frontend::netlibrary::serialOpen(App* app, u32 settings, u32 callback)
{
    Arena g(app);
    constexpr u32 kPortOffset = 0x38, kSerialTrace = 0x566dec, kSerialFlag = 0x564458;
    const auto port = [&] { return g.dword(settings + kPortOffset); };
    g.setDword(kSerialCallback, callback);
    g.setDword(settings + 0x34, 0);
    g.setDword(kSerialFlag, 0);
    frontend::netlinks::serialOpen(app, port());
    if (frontend::netlinks::serialIsOpen(app, port()) == 0)
    {
        if (s32(g.dword(kSerialTrace)) >= 1)
            commEvent(app, 0x54dbd8, settings + kPortOffset, 0, 0, 1, 0);
        return g.dword(settings + 0x34);
    }
    frontend::netlinks::serialSet(app, port(), g.dword(settings + 0x40), g.dword(settings + 0x44),
                                                    g.dword(settings + 0x48), g.dword(settings + 0x4c));
    frontend::netlinks::serialDropInput(app, port());
    frontend::netlinks::serialDropOutput(app, port());
    if (frontend::netlinks::modemAttention(app, port()) != 0)
    {
        frontend::netlinks::serialClose(app, port());
        return 0;
    }
    g.setDword(settings + 0x34, 1);
    return g.dword(settings + 0x34);
}

/* 0x4fa6d0: a serial connection closed: nothing but that it is. */
u32 frontend::netlibrary::serialClose(App* app, u32 object)
{
    Arena g(app);
    g.setDword(object + 0x34, 0);
    return 1;
}

/* 0x4fa6e0: a serial connection polled: the callback with what has come; whether it is up. */
u32 frontend::netlibrary::serialPoll(App* app, u32 object)
{
    Arena g(app);
    if (g.dword(kSerialCallback) != 0 && serialReceiveReady(app, object) != 0)
        noticeCall(g, g.dword(kSerialCallback), object);
    return g.dword(object + 0x34);
}

/* 0x4fa710: whether the serial port will take more. */
u32 frontend::netlibrary::serialSendReady(App* app, u32 object)
{
    Arena g(app);
    return frontend::netlinks::serialOutRoom(app, g.dword(object + 0x38));
}

/* 0x4fa720: whether the serial port has something. */
u32 frontend::netlibrary::serialReceiveReady(App* app, u32 object)
{
    Arena g(app);
    return frontend::netlinks::serialInCount(app, g.dword(object + 0x38));
}

/* 0x4fa730: bytes sent over the serial port. */
u32 frontend::netlibrary::serialSend(App* app, u32 object, u32 length, u32 buffer)
{
    Arena g(app);
    return portSend(g, object, length, buffer);
}

/* 0x4fa760: bytes received over the serial port. */
u32 frontend::netlibrary::serialReceive(App* app, u32 object, u32 length, u32 buffer)
{
    Arena g(app);
    return portReceive(g, object, length, buffer);
}

/* 0x4fa780: a network over a serial port: 0x4f5130 with the serial port's stream. */
u32 frontend::netlibrary::serialOpenNetwork(App* app, u32 settings, u32 second, u32 mode)
{
    Arena g(app);
    const u32 ticks = g.dword(kTicksPerSecond);
    fillTimeouts(g, settings, ticks, 10, 3);
    g.setDword(kTicksPerSecond, ticks);
    return netsession::serviceCall(app, settings,
                                                      mode == 0xffffffff ? netid::Layer::Unreliable : netid::Layer::Reliable,
                                                      u32(netid::Stream::Serial), second, mode);
}

/* ---------------------------------------------------------------------------
 * win\ipx: games looked for, advertised by a thread over a TCP/IP socket of IPX's family
 * ------------------------------------------------------------------------- */
namespace
{

constexpr u32 kAdvertRunning = 0xa0b0b8, kAdvertDone = 0xa0b0b4, kAdvertSocket = 0xa0b0bc, kAdvertPacket = 0xa0b0d2;
constexpr u32 kIpxSocket = 0x452, kGameProtocol = 0x8be;

}  // namespace

/* 0x5127d0: a broadcast asking for games sent on a socket: IPX's address, all ones. */
u32 frontend::netlibrary::ipxBroadcastOpen(App* app, u32 socket)
{
    Arena g(app);
    // The packet (in the code's frame): the version 1 and the game's protocol, in network order.
    const std::uint16_t packet[2] = { std::uint16_t(swapped(1) >> 16), std::uint16_t(swapped(kGameProtocol) >> 16) };
    fe::enterLock(g, g.dword(kNetLock));
    const os::net::Result sent = os::net::sendTo(app, socket, packet, 4,
                                                 os::net::Endpoint::ipxEveryone(std::uint16_t(kIpxSocket)));
    fe::leaveLock(g, g.dword(kNetLock));
    return sent.ok() ? 1 : 0;
}

/* 0x512890: a list of games read from a packet: 64 bytes each after two of a version; those of
 * this game handed to 0x4f5a30.  1 when the packet was such a list. */
u32 frontend::netlibrary::ipxScanInterfaces(App* app, u32 owner, const std::uint8_t* header, u32 data,
                                      u32 size)
{
    Arena g(app);
    constexpr u32 kEntry = 0x40;
    // The sender's IPX socket, in network order in its address.
    std::uint16_t socket;
    std::memcpy(&socket, header + 0xc, 2);
    if (os::net::networkOrder(std::uint16_t(kIpxSocket)) != socket)
        return 0;
    const u32 version = bigEndian(g, data, 2);
    if (version != 2)
        return 0;
    u32 left = (size - version) >> 6;
    u32 entry = data + version;
    for (;;)
    {
        --left;
        if (left == 0xffffffff)
            return 1;
        if (bigEndian(g, entry, 2) == kGameProtocol)
            netsession::ipxAnswerName(app, owner, entry + 0x32, entry + 2);
        entry += kEntry;
    }
}

/* 0x512940: the game's advertisement sent to an address (a sockaddr_ipx). */
void frontend::netlibrary::ipxAdvertiseTo(App* app, const std::uint8_t* to)
{
    Arena g(app);
    fe::enterLock(g, g.dword(kNetLock));
    os::net::sendTo(app, g.dword(kAdvertSocket), arena::memory(app, kAdvertPacket), 0x42, os::net::ipxAt(to));
    fe::leaveLock(g, g.dword(kNetLock));
}

/* 0x512980: whether a packet asks for games: type 1, this game's protocol or any.  `data` has 6 bytes at least. */
u32 frontend::netlibrary::ipxIsRequest(App* app, const std::uint8_t* data)
{
    // Two bytes in network order, as the library's macro reads them: a whole dword swapped and shifted down.
    const auto twoBytes = [&](u32 at) {
        u32 word;
        std::memcpy(&word, data + at, sizeof word);
        return swapped(word) >> 16;
    };
    const u32 kind = twoBytes(0);
    const u32 protocol = twoBytes(2);
    return kind == 1 && (protocol == kGameProtocol || protocol == 0xffff) ? 1 : 0;
}

/* 0x5129e0: an IPX socket for the advertising thread, broadcast and larger buffers on, bound
 * at the game's port; -1 for none. */
u32 frontend::netlibrary::ipxServerSocket(App* app, u32 address)
{
    const std::optional<os::Handle> socket = os::net::open(app, os::net::Kind::ipx);
    if (!socket)
        return os::net::kNoSocket;
    os::net::setBroadcast(app, *socket, true);
    // IPX's own receiving of broadcasts the code asks on: the port's IPX has no such switch.
    if (os::net::bind(app, *socket, os::net::Endpoint::ipx(0, std::uint16_t(kIpxSocket))) == Error::none)
    {
        // Its own address, as the system gave it, to `address`.
        if (const auto own = os::net::localName(app, *socket))
        {
            os::net::putIpx(app, address, *own);
            return *socket;
        }
    }
    os::net::close(app, *socket);
    return os::net::kNoSocket;
}

/* 0x512ad0: the advertising thread: it answers requests that come, and sends the game to all
 * every minute; one last time, with the game gone, if it ever did.  No caller reads the result: 0. */
void frontend::netlibrary::ipxServerThread(App* app)
{
    Arena g(app);
    // The packet that came, the address it came from, and the address to everyone (a sockaddr_ipx).
    std::uint8_t data[0x200] = {}, from[0x10] = {}, everyone[0x34] = {};
    const auto ticks = [&] { return frontend::ealibrary::lowTimerTicks(app); };
    const auto advertise = [&](const std::uint8_t* to) { ipxAdvertiseTo(app, to); };
    u32 next = ticks() + 4;
    everyone[0] = 6;
    const u32 port = os::net::networkOrder(std::uint16_t(kIpxSocket));
    netsession::host::portToSockaddr(u32(s32(std::int16_t(port))), everyone);
    g.setDword(kAdvertRunning, 1);
    u32 sentAny = 0;
    do
    {
        os::net::SocketSet set{};
        set.count = 1;
        set.sockets[0] = g.dword(kAdvertSocket);
        // The wait the code asks for is the timer's count `next` taken as milliseconds; none
        // once that is not above 0.
        const os::net::Result ready = os::net::select(app, &set, nullptr, nullptr, u32(s32(next) > 0 ? next : 0));
        if (!ready.ok())
        {
            g.setDword(kAdvertRunning, 0);
            break;
        }
        if (ready.value != 0)
        {
            fe::enterLock(g, g.dword(kNetLock));
            os::net::Endpoint sender;
            const os::net::Result got = os::net::receiveFrom(app, g.dword(kAdvertSocket), data, 0x200, sender);
            if (got.ok())
                os::net::putIpx(from, sender);
            fe::leaveLock(g, g.dword(kNetLock));
            if (got.value == 4 && ipxIsRequest(app, data) != 0)
                advertise(from);
        }
        if (g.dword(kAdvertRunning) != 0 && next < ticks())
        {
            sentAny = 1;
            advertise(everyone);
            next = ticks() + 0xea60;
        }
    } while (g.dword(kAdvertRunning) != 0);
    if (sentAny != 0)
    {
        g.setWord(0xa0b112, std::uint16_t(swapped(0x10) >> 16));
        advertise(everyone);
    }
    g.setDword(kAdvertDone, 1);
}

/* 0x512c80: the game advertised: the socket, the packet of its name and id, and the thread,
 * waited for. */
u32 frontend::netlibrary::ipxStartServer(App* app, u32 owner, u32 id, u32 name)
{
    Arena g(app);
    if (g.dword(kAdvertRunning) != 0)
        return g.dword(kAdvertRunning);
    const u32 socket = ipxServerSocket(app, 0xa0b0c4);
    g.setDword(kAdvertSocket, socket);
    if (socket == 0xffffffff)
        return g.dword(kAdvertRunning);
    g.setDword(0xa0b0c0, owner);
    g.setWord(kAdvertPacket, std::uint16_t(swapped(2) >> 16));
    g.setWord(0xa0b0d4, std::uint16_t(swapped(kGameProtocol) >> 16));
    g.setWord(0xa0b112, std::uint16_t(swapped(1) >> 16));
    crt::strncpy(app, 0xa0b0d6u, name, 0x30u);
    copyDwords(g, 0xa0b106, id, 3);
    g.setDword(kAdvertDone, 0);
    if (u32(ea::threadStarted(app, &frontend::netlibrary::ipxServerThread, 0u, 1u, 0xa0b0a0u)) != 0)
    {
        while (g.dword(kAdvertRunning) == 0 && g.dword(kAdvertDone) == 0)
        {
            ea::sleepFor(app, 1);
        }
    }
    if (g.dword(kAdvertDone) != 0)
        os::net::close(app, g.dword(kAdvertSocket));
    return g.dword(kAdvertRunning);
}

/* 0x512d70: the advertising stopped: the socket closed and the thread waited for. */
u32 frontend::netlibrary::ipxStopServer(App* app)
{
    Arena g(app);
    if (g.dword(kAdvertRunning) != 0)
    {
        const u32 socket = g.dword(kAdvertSocket);
        g.setDword(kAdvertRunning, 0);
        os::net::close(app, socket);
        while (g.dword(kAdvertDone) == 0)
        {
            ea::sleepFor(app, 1);
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 * Sessions
 * ------------------------------------------------------------------------- */

/* 0x512f60: a game's GUID as the text that names its shared memory. */
u32 frontend::netlibrary::gameGuidText(App* app, u32 guid, u32 text)
{
    Arena g(app);
    return crt::sprintf(g.app(), text, 0x55022c, arena::Words{g.dword(guid), g.word(guid + 4), g.word(guid + 6), g.byte(guid + 8), g.byte(guid + 9), g.byte(guid + 0xa), g.byte(guid + 0xb), g.byte(guid + 0xc), g.byte(guid + 0xd), g.byte(guid + 0xe), g.byte(guid + 0xf)});
}

/* 0x512fc0: when an answer stops being waited for: `ticks` from now. */
u32 frontend::netlibrary::setResponseTimeout(App* app, u32 ticks)
{
    Arena g(app);
    const u32 until = ticks + g.dword(0x79c1a0);
    g.setDword(0x5689e0, until);
    return until;
}

/* 0x512fd0: whether that time has come. */
u32 frontend::netlibrary::responseTimedOut(App* app)
{
    Arena g(app);
    return s32(g.dword(0x79c1a0) - g.dword(0x5689e0)) < 0 ? 0 : 1;
}

/* 0x512ff0: what a table holds for a function that always says no. */
u32 frontend::netlibrary::returnZeroToo(App* app)
{
    return 0;
}

/* 0x513190: a request sent to the session's server and waited for, sent again each time round:
 * `game` the game, `session` the session (a record of the game's memory: the game keeps its address while the
 * answer is waited for), `type` the type, `message` the message (the caller's), its first dword the
 * new id, `length` its length and `patience` how long to wait.  No caller reads the result: 0. */
void frontend::netlibrary::sendServerRequest(App* app, u32 game, u32 session, u32 type, std::uint8_t* message, u32 length, u32 patience)
{
    Arena g(app);
    constexpr u32 kNextId = 0x5689dc, kPatience = 0x566ddc;
    const u32 typeWord = type;
    g.setDword(session + 4, 0);
    g.setDword(session + 0x10, game);
    const u32 id = g.dword(kNextId);
    g.setDword(session, id);
    g.setDword(kNextId, id + 1);
    const u32 idBytes = swapped(id);
    std::memcpy(message, &idBytes, sizeof idBytes);
    if (s32(g.dword(kTraceLevel)) >= 3)
        frontend::netlibrary::host::commEvent(app, 0x550270, &typeWord, message, length, 0u, 0u);
    g.setDword(game + 0x18, session);
    setResponseTimeout(app, patience);
    if (g.dword(session + 4) == 0)
    {
        u32 delay = 1;
        for (;;)
        {
            if (responseTimedOut(app) != 0)
                break;
            if (frontend::netsession::host::ipxSend(app, g.dword(game + 0xc), game + 0x1c, type, message, length) != 0)
                delay = g.dword(kPatience);
            if (u32(ea::isThreadNow(app, 0)) != 0)
            {
                if (s32(u32(port::stream::runTasksFor(app, delay))) < 0)
                    break;
            }
            else
            {
                ea::sleepFor(app, delay);
            }
            if (g.dword(session + 4) != 0)
                break;
        }
    }
    g.setDword(game + 0x18, 0);
}

/* 0x4f6860: nothing to do for an exception on a socket; it counts as handled. */
u32 frontend::netlibrary::tcpExceptionSeen(App* app)
{
    return 1;
}

}
