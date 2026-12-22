#include "native_frontend_netsession.h"
#include "net_ids.h"
#include "crt.h"
#include "native_game.h"
#include "native_controls_pipeline.h"
#include "native_controls_queue.h"
#include "native_load_carmodels.h"
#include "native_raceload.h"
#include "game_settings.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_net.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_connect.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_glue.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_netlibrary.h"
#include "native_frontend_netlinks.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_load_cardb.h"
#include "os_window.h"
#include "port.h"
#include "port_buttons.h"
#include "port_dialogs.h"
#include "port_fields.h"
#include "port_snd_stream_calls.h"
#include "port_sound_music.h"
#include <nfs3hp.h>
#include <game_float.h>
#include "os_system.h"
#include "os_net.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>
#include <cstddef>

namespace nfs3hp
{
namespace
{

/* The values a call through a table of functions is handed, in the order the callee takes them. */
struct Handed
{
    nfs::u32 first = 0, second = 0, third = 0, fourth = 0;
};

/* The word `index` of the stack words a call is handed, 0 past the last. */
inline nfs::u32 stackWord(std::initializer_list<nfs::u32> stack, std::size_t index)
{
    return index < stack.size() ? stack.begin()[index] : 0;
}

}  // namespace
}  // namespace nfs3hp

/* The network, decompiled: what the game says over it and how it gets there.
 *
 *   the session      the host's and the machines' game setup, who is in it, the barrier
 *                    every machine waits at (0x4a6a10), the game's version compared, the
 *                    cars' files sent to whoever lacks them;
 *   the packets      a function per message kind, in the table 0x4a6440 fills, each
 *                    reading its fields in the sender's order;
 *   a race's inputs  the controls of each machine against the frame they are for;
 *   the services     NET_ and its services' table: Winsock IPX with its own socket, thread
 *                    and queues, RaceNet's NPS through the DLL's own pointers.
 *
 * All of the game's state stays in arena memory.  Every field a packet carries sits where
 * the original puts it, at the size it puts it: two phones stay in step only while their
 * bytes agree.  What each function leaves as its result is
 * kept.  Windows' functions are the port's own, called as C++; the network is the port's
 * (os_net.h).
 *
 * Each function a typed core in frontend::netsession (native_frontend_netsession.h).  A core calls the cores of
 * this file and of native_frontend_netlibrary.cpp as C++, and the typed cores of other files
 * too, the functions the network's records name as well, by the number read there (netid, in
 * net_ids.h: kindCall and the others below).  The packets a
 * function builds are its own bytes (ea::host::packetSent).  Where the code hands a local by address
 * through a function that takes an address of the game's memory (the receive path's buffers down to
 * the gathering's request record, a queue's match, a car file's read), the frame (fe::Locals) stays in
 * the arena. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

// The port's trace, native_vertices.cpp.
bool commOpenTrace(nfs::App* app);

namespace
{

using fe::Arena;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;

using App = nfs::App;

/* ---------------------------------------------------------------------------
 * What these functions share
 * ------------------------------------------------------------------------- */

// The game's clocks.
constexpr u32 kClock = 0x79c1a0, kTicks = 0x79c1a4;

// The session.  The words the original reads as `dword [a - 2] >> 16` are named at a.
constexpr u32 kPacketSetup = 0x7a2214;     // the setup packet, 0x7c bytes: its kind first
constexpr u32 kSetupNames = 0x7a2215;      // 11 bytes a machine
constexpr u32 kSetupLinks = 0x7a226d;      // a byte a machine
constexpr u32 kMachineCount = 0x7a2276;    // int16
constexpr u32 kThisMachine = 0x7a2278;     // int16, then the rest of the setup's machine numbers
constexpr u32 kMachineNumbers = 0x7a2278;  // int16[9]
constexpr u32 kSetupOther = 0x7a228c;
constexpr u32 kSetupDirty = 0x7a2296;      // int16
constexpr u32 kSetupNew = 0x7a2298;        // int16
constexpr u32 kPlayersNew = 0x7a229a;      // int16
constexpr u32 kHostBarrier = 0x7a229c;     // int16: the barrier the host has reached, for a client
constexpr u32 kMachineLinks = 0x7a21f0;    // endpoint*[8]
constexpr u32 kMachineBarriers = 0x7a22ba; // int16[8]: the barrier each machine has reached
constexpr u32 kMachineGone = 0x7a22ca;     // int16[8]
constexpr u32 kIsHost = 0x7a22da;          // int16
constexpr u32 kSessionOver = 0x7a22dc;     // int16
constexpr u32 kSessionFailed = 0x7a22de;   // int16
constexpr u32 kSessionStage = 0x7a22e0;
constexpr u32 kLinkKind = 0x7a22e4;        // 2 for RaceNet
constexpr u32 kEndpoints = 0x7a22e8;       // 0x6c bytes each
constexpr u32 kEndpointSize = 0x6c;
constexpr u32 kEndpointOffered = 0x7a22f8;
constexpr u32 kEndpointUsed = 0x7a230c;
constexpr u32 kEndpointLink = 0x7a231c;
constexpr u32 kEndpointNames = 0x7a25dc;   // 11 bytes each
constexpr u32 kNameSize = 11;

// The locks' handles.
constexpr u32 kBarrierLock = 0x55ecb8, kPlayersLock = 0x55ecb4, kSetupLock = 0x55e5b8;
constexpr u32 kInputLock = 0x560114;

// Imports, by their slots.


// A peer waiting to be let in, in the ring at 0x7a01f0: its name (11 bytes), then its address.
constexpr u32 kPendingBytes = 31;

// How much the network's library logs: 4 and above, its events.
constexpr u32 kLogLevel = 0x566de0;
constexpr s32 kEnoughLog = 4;

u32 signedWord(const Arena& arena, u32 address)
{
    return u32(s32(std::int16_t(arena.word(address))));
}

u32 widened(u32 value)
{
    return u32(s32(std::int16_t(value)));
}

/* rep movsd forwards, then rep movsb for the bytes left: the inlined memcpy. */
void copyBytes(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count >> 2);
    arena.copyBytes(to + (count & ~3u), from + (count & ~3u), count & 3);
}

/* The game's memory at `address`, for a copy into or out of a function's own bytes. */
u8* bytesAt(const Arena& arena, u32 address)
{
    return &arena.app()->getMemory<u8>(address);
}

/* A dword and a word of a function's own bytes, little-endian as the game's memory has them. */
u32 dwordOf(const u8* at)
{
    u32 value;
    std::memcpy(&value, at, 4);
    return value;
}

void putDword(u8* at, u32 value)
{
    std::memcpy(at, &value, 4);
}

void putWord(u8* at, u16 value)
{
    std::memcpy(at, &value, 2);
}

/* 0x4ea4f0 (memmove) called as C++: `count` bytes from `from` to `to`.  Its answer: copied backwards
 * (`to` inside the bytes from `from` on), `from`; forwards, the address past the bytes copied to. */
u32 moved(Arena& arena, u32 from, u32 to, u32 count)
{
    ea::moveMemory(arena.app(), to, from, count);
    const bool backwards = to > from && to < from + count;
    return backwards ? from : to + count;
}

/* Why a network call failed, as the game's log shows it. */
u32 errorNumber(os::net::Error error)
{
    return u32(error);
}

void enter(Arena& arena, u32 lock)
{
    fe::enterLock(arena, arena.dword(lock));
}

u32 leave(Arena& arena, u32 lock)
{
    return fe::leaveLock(arena, arena.dword(lock));
}

/* 0x4a60e0 called as C++ for a caller whose exit shows what it leaves: the packet sent, its result. */
u32 sendLeaving(App* app, u32 connection, u32 packet, u32 length)
{
    return ea::packetAnswer(app, connection, packet, length);
}

/* The same for a packet of the caller's own bytes. */
u32 sendLeaving(App* app, u32 connection, const u8* packet, u32 length)
{
    return ea::host::packetAnswer(app, connection, packet, length);
}

/* The record every machine's player has at 0x79f5f0. */
constexpr u32 kPlayerRecords = 0x79f5f0, kPlayerRecordSize = 0x60;

/* The byte fields of the host's settings, as the setup packet holds them, and the
 * settings they are. */
struct SettingField
{
    u32 packed, setting;
};
constexpr SettingField kSettingFields[] = {
    { 0x79f8f1, SETTINGS_ADDRESS(raceType) }, { 0x79f8f2, SETTINGS_ADDRESS(track) },
    { 0x79f8f3, SETTINGS_ADDRESS(setting504) }, { 0x79f8f4, SETTINGS_ADDRESS(laps) },
    { 0x79f8f5, SETTINGS_ADDRESS(lapsClass) }, { 0x79f8f6, SETTINGS_ADDRESS(opponentClass) },
    { 0x79f908, SETTINGS_ADDRESS(trafficLevel) }, { 0x79f909, SETTINGS_ADDRESS(noTraffic) },
    { 0x79f90a, SETTINGS_ADDRESS(mirrored) }, { 0x79f90b, SETTINGS_ADDRESS(weather) },
    { 0x79f90c, SETTINGS_ADDRESS(night) }, { 0x79f90d, SETTINGS_ADDRESS(backwards) },
};
constexpr u32 kSettingTrackPacked = 0x79f910;
constexpr u32 kSettingLastPacked = 0x79f914;

/* The settings block, through an arena. */
inline GameSettings& gs(Arena& arena)
{
    return gameSettings(arena.app());
}

// The player's record about to go out, a copy of which is kept in 0x79f5f0.
constexpr u32 kMyRecord = 0x79f918;

// The race's players, in the settings block: 0x6c bytes each.
constexpr u32 kRacePlayers = SETTINGS_ADDRESS(entries), kRacePlayerSize = 0x6c;

// The cars in a race and the flag 0x4c5720 raises on each.
constexpr u32 kCarCount = 0x5efda4, kCars = 0x5efa48, kCarsByPlayer = 0x5efac8;

// The most a packet's own numbers may count to: machines, and entries of kCarsByPlayer.
constexpr u32 kMostMachines = 8, kMostCars = 16;

void markCarsLeaving(Arena& arena)
{
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarCount)); ++i)
        arena.setDword(arena.dword(kCars + i * 4) + 0x2c4, 1);
}

/* ---------------------------------------------------------------------------
 * The functions the network's records name, called as C++ by the number they hold (net_ids.h).
 * ------------------------------------------------------------------------- */

/* A NET service's function, by the service's kind (its +4: what initService takes from the list 0x4f63d0
 * and 0x4f7830 make) and its place in the kind's functions: the IPX gathering's (cmn\netgathr.c) or TCP's
 * (win\tcp.c).  The places NET_ calls through. */
enum class Slot : u32
{
    Lister = 0x4,       // getServices: TCP's has one
    Open = 0x8,         // initService
    Close = 0xc,        // killService
    GetGames = 0x10,    // NET_getgames
    SetGame = 0x14,     // NET_setgame
    NewGame = 0x1c,     // NET_newgame
    Reopen = 0x28,      // NET_opengame
    OpenNetwork = 0x38, // sendQueued
};

u32 kindCall(Arena& arena, netid::Kind kind, Slot slot, const Handed& handed, std::initializer_list<u32> stack)
{
    App* const app = arena.app();
    const auto s = [&](std::size_t index) { return stackWord(stack, index); };
    if (kind == netid::Kind::Ipx)
    {
        switch (slot)
        {
        case Slot::Open:
            return frontend::ealibrary::netOpen(app, handed.first, handed.second, handed.fourth, s(0), s(1));
        case Slot::Close:
            return frontend::ealibrary::netClose(app, handed.first);
        case Slot::GetGames:
            return frontend::netlinks::gatherRequest(app, handed.first, handed.second, handed.third, handed.fourth);
        case Slot::SetGame:
            return frontend::netlinks::gatherJoin(app, handed.first, handed.second, handed.third);
        case Slot::NewGame:
            return frontend::netlinks::gatherNewGame(app, handed.first, handed.second, handed.third, handed.fourth);
        case Slot::Reopen:
            return frontend::netlinks::gatherReopenGame(app, handed.first);
        case Slot::OpenNetwork:
            return frontend::netlinks::gatherOpenConnection(app, handed.first, handed.second, handed.third, handed.fourth);
        case Slot::Lister:
            break;
        }
    }
    else if (kind == netid::Kind::Tcp)
    {
        switch (slot)
        {
        case Slot::Lister:
            return frontend::netlibrary::tcpExceptionSeen(app);
        case Slot::Open:
            return frontend::netlibrary::tcpHostGame(app, handed.first, handed.second, handed.third, handed.fourth, s(0), s(1));
        case Slot::Close:
            return frontend::netlibrary::tcpEndGame(app, handed.first);
        case Slot::GetGames:
        case Slot::SetGame:
        case Slot::NewGame:
        case Slot::Reopen:
            return frontend::netlibrary::returnZero(app);
        case Slot::OpenNetwork:
            return frontend::netlibrary::tcpOpenNetwork(app, handed.second, handed.third, handed.fourth);
        }
    }
    return 0;
}

/* A connection's function by its layer (its +4: what 0x4f5130 sets): the unreliable layer's, the reliable
 * one's or TCP's connection's, for gatherOpenConnection, modemOpenNetwork, serialOpenNetwork and
 * tcpOpenNetwork; their open and turn.  TCP's has no turn. */
u32 connectionOpen(Arena& arena, netid::Layer layer, const Handed& handed)
{
    App* const app = arena.app();
    switch (layer)
    {
    case netid::Layer::Unreliable:
        return frontend::netlinks::unreliableOpen(app, handed.first, handed.second, handed.third);
    case netid::Layer::Reliable:
        return frontend::netlinks::packetOpen(app, handed.first, handed.second, handed.third, handed.fourth);
    case netid::Layer::Tcp:
        return frontend::netlibrary::tcpOpenConnection(app, handed.first, handed.third);
    case netid::Layer::None:
        break;
    }
    return 0;
}

u32 connectionTurn(Arena& arena, netid::Layer layer, u32 connection)
{
    App* const app = arena.app();
    switch (layer)
    {
    case netid::Layer::Unreliable:
        return frontend::netlinks::unreliableProcess(app, connection);
    case netid::Layer::Reliable:
        return frontend::netlinks::packetProcess(app, connection);
    case netid::Layer::Tcp:
    case netid::Layer::None:
        break;
    }
    return 0;
}

/* A packet's handler by its kind, 0 to 18 (the first byte of a packet, on the wire).  The handler takes
 * what this one was handed. */
u32 packetCall(Arena& arena, u32 kind, const Handed& handed)
{
    App* const app = arena.app();
    switch (kind)
    {
    case 0:
        return frontend::netsession::versionPacket(app, handed.second);
    case 1:
        frontend::netsession::setupPacket(app, handed.second);
        return 0;
    case 2:
        return frontend::netsession::settingsPacket(app, handed.second);
    case 3:
        return frontend::netsession::playerPacket(app, handed.second);
    case 4:
        return frontend::netsession::barrierPacket(app, handed.first, handed.second);
    case 5:
        return controls::packetAppended(app, handed.second, handed.third);
    case 6:
        return u32(controls::inputReceived(app, handed.first, handed.second));
    case 7:
        return frontend::netsession::statusPacket(app, handed.second);
    case 8:
        return frontend::netsession::quitPacket(app, handed.first, handed.second);
    case 9:
        return frontend::connect::applyPlayerVector(app, handed.second);
    case 10:
        return u32(raceload::sendToOthers(app, handed.first, handed.second, handed.third));
    case 11:
        return frontend::netsession::inputPacket(app, handed.second, handed.third);
    case 12:
        return frontend::netsession::resultsPacket(app, handed.second);
    case 13:
        return frontend::netsession::playerLeftPacket(app, handed.second);
    case 14:
        return frontend::netsession::gonePacket(app, handed.second);
    case 15:
        return frontend::netsession::carFileToHost(app, handed.second);
    case 16:
        return frontend::netsession::carChunkToHost(app, handed.second, handed.third);
    case 17:
        return frontend::netsession::carFileToClient(app, handed.second);
    case 18:
        return frontend::netsession::carChunkToClient(app, handed.second, handed.third);
    }
    return 0;
}

/* An IPX gathering's game (a connection record the gathering's open, gatherOpenConnection, opened over
 * the game stream): its +0x4c the service sendQueued handed that open, one of the IPX kind, whose transport
 * (+8) is IPX's.  Their functions called as C++. */
u32 ipxSent(Arena& arena, const Handed& handed, std::initializer_list<u32> stack)  // the transport's send
{
    return frontend::netsession::ipxSend(arena.app(), handed.first, handed.second, handed.third, handed.fourth, stackWord(stack, 0));
}

u32 ipxReceived(Arena& arena, const Handed& handed, std::initializer_list<u32> stack)  // the transport's receive
{
    return frontend::netsession::ipxReceive(arena.app(), handed.first, handed.second, handed.third, handed.fourth, stackWord(stack, 0));
}

u32 ipxFlushed(Arena& arena, const Handed& handed, std::initializer_list<u32>)  // the transport's flush
{
    return frontend::netlibrary::tcpFlushQueue(arena.app(), handed.first, handed.second, handed.third);
}

u32 gatherReceived(Arena& arena, const Handed& handed, std::initializer_list<u32> stack)  // the gathering's receive
{
    return frontend::netlinks::gatherReceive(arena.app(), handed.first, handed.second, handed.third, handed.fourth, stackWord(stack, 0),
                                                                stackWord(stack, 1));
}
}  // namespace

/* ---------------------------------------------------------------------------
 * The session
 * ------------------------------------------------------------------------- */

/* 0x4c5720, each frame of a network race: whether this machine leaves the race, and how.
 * what the race asks: 1 a replay, 2 on, 3 quit, 4 restart, 5 the session is lost.  With
 * fewer than two local players only.  A key held repeats no more than the delay allows; the
 * host looks at what each machine has said and answers with the barrier that matches, and a
 * client follows what the host has said or says what it wants. */
u32 frontend::netsession::raceQuitVote(App* app, u32 vote)
{
    Arena arena(app);
    constexpr u32 kKeyRepeat = 0x7d36dc, kLastKey = 0x7d36e0;
    constexpr u32 kHostQuit = 0x7d36c4, kRaceQuits = 0x56010c;
    constexpr u32 kWaitSeconds = 20;
    constexpr u32 kAgreed = 9, kGoOn = 10, kQuit = 11, kRestart = 0x20;
    const u32 players = gs(arena).playMode;
    if (players == 0 || players == 1 || s32(gs(arena).replayMode) > 1)
        return vote;

    const u32 ticks = arena.dword(kTicks);
    // The game's code hands it the ticks in a register, which it does not read.
    u32 key = frontend::glue::nextKey(app) & 0xffff;
    if (s32(key) < 0xff)
        key = crt::toupper(arena.app(), key);
    const bool sameKey = key == arena.dword(kLastKey);
    if (key != 0 && (!sameKey || s32(ticks) > s32(arena.dword(kKeyRepeat))))
        arena.setDword(kKeyRepeat, ticks + (sameKey ? 5 : 15));
    else
        arena.setDword(kKeyRepeat, 0);
    arena.setDword(kLastKey, key);

    const auto answerGoOn = [&]() -> u32 {
        barrier(app, kWaitSeconds, kGoOn);
        raceload::messagesCleared(app);
        return 2;
    };
    const auto answerQuit = [&]() -> u32 {
        markCarsLeaving(arena);
        barrier(app, kWaitSeconds, kQuit);
        raceload::messagesCleared(app);
        return 3;
    };
    const auto answerRestart = [&]() -> u32 {
        markCarsLeaving(arena);
        barrier(app, kWaitSeconds, kRestart);
        raceload::messagesCleared(app);
        return 4;
    };

    if (arena.word(kIsHost) != 0)
    {
        // What each machine has said to the host: 11 is that it is going.
        for (u32 machine = 1; s32(machine) < s32(gs(arena).racerCount); ++machine)
        {
            if (arena.dword(kHostQuit) != 0)
            {
                vote = 1;
                break;
            }
            const u32 barrier = kMachineBarriers + machine * 2;
            const u16 said = arena.word(barrier);
            if (said == 0)
                continue;
            const bool going = said == kQuit;
            if (going)
            {
                if (arena.dword(kLinkKind) != 0)
                    ea::machineLeftAnnounced(arena.app(), machine);
                else
                    vote = 3;
            }
            enter(arena, kBarrierLock);
            if ((arena.word(barrier) == kQuit) == going)
                arena.setWord(barrier, 0);
            leave(arena, kBarrierLock);
        }
        switch (vote)
        {
        case 1:
            barrier(app, kWaitSeconds, kAgreed);
            arena.setDword(kRaceQuits, 0);
            arena.setDword(kHostQuit, 0);
            raceload::messagesCleared(app);
            barrier(app, kWaitSeconds, 1);
            return 1;
        case 2:
            return answerGoOn();
        case 3:
            return answerQuit();
        case 4:
            return answerRestart();
        case 5:
            markCarsLeaving(arena);
            barrier(app, kWaitSeconds, kQuit);
            raceload::messagesCleared(app);
            arena.setWord(kSessionOver, 1);
            return 5;
        default:
            return 0;
        }
    }

    if (vote != 5)
    {
        switch (u32(arena.word(kHostBarrier)))
        {
        case kAgreed:
            barrier(app, kWaitSeconds, kAgreed);
            arena.setDword(kRaceQuits, 0);
            raceload::messagesCleared(app);
            barrier(app, kWaitSeconds, 1);
            return 1;
        case kGoOn:
            return answerGoOn();
        case kQuit:
            return answerQuit();
        case kRestart:
            return answerRestart();
        default:
            break;
        }
    }

    // Message 8 to the host, what is wanted at +4.  Its other bytes, which the code leaves as its stack
    // had them and quitPacket does not read for these two, are 0.
    constexpr u32 kQuitMessage = 8, kMessageBytes = 12;
    if (vote == 1)
    {
        u8 message[kMessageBytes] = {};
        message[0] = kQuitMessage;
        putDword(message + 4, vote);
        ea::host::packetSent(app, 0u, message, kMessageBytes);
        return 0;
    }
    if (vote == 3 || vote == 4 || vote == 5)
    {
        u8 message[kMessageBytes] = {};
        message[0] = kQuitMessage;
        putDword(message + 4, 3);
        ea::host::packetSent(app, 0u, message, kMessageBytes);
        if (arena.dword(kLinkKind) != 0 || vote == 5)
        {
            arena.setWord(kSessionFailed, 1);
            arena.setWord(kSessionOver, 1);
            return vote;
        }
    }
    return 0;
}

/* 0x49a520, each pass of a network lobby: 1 when anything has changed that the lobby's
 * screen shows.  This machine's car against the copy the others were last sent, for the
 * host its settings too, what came in; a client takes on the host's settings here. */
u32 frontend::netsession::lobbyChanged(App* app)
{
    Arena arena(app);
    constexpr u32 kPlayersChanged = 0x7a22a8;
    const u32 joined = hostLobby(app);
    const u32 machine = widened(ea::machineOfPlayerNumber(arena.app(), signedWord(arena, kThisMachine)));
    u32 changed = 0;
    if (machine != u32(-1))
    {
        port::fields::customColoursRefreshed(app);
        // The player's four colours copied a byte at a time, then compared as one dword.
        u32 colours = 0;
        for (u32 i = 0; i < 4; ++i)
            colours |= u32(gs(arena).players[0].colour[i]) << (i * 8);
        const u32 record = load::recordAt(app, gs(arena).players[0].car);
        const u32 mine = machine * kPlayerRecordSize;
        const bool same = arena.byte(0x79f92c) == gs(arena).players[0].car
            && arena.byte(0x79f92d) == gs(arena).players[0].transmission
            && arena.byte(0x79f920) == gs(arena).networkLobby
            && crt::strcmp(arena.app(), 0x79f921, SETTINGS_ADDRESS(players[0].name)) == 0
            && joined == 0
            && arena.byte(mine + 0x79f604) == gs(arena).players[0].car
            && arena.byte(mine + 0x79f605) == gs(arena).players[0].transmission
            && arena.byte(mine + 0x79f5f8) == gs(arena).networkLobby
            && colours == arena.dword(0x79f961)
            && arena.dword(0x79f968) == arena.dword(record + 0x380);
        if (!same)
        {
            sendMyCar(app);
            changed = 1;
        }
    }
    if (arena.word(kIsHost) != 0)
    {
        bool same = true;
        for (const SettingField& field : kSettingFields)
            same = same && arena.byte(field.packed) == settingsAt<u32>(app, field.setting);
        same = same && arena.dword(kSettingTrackPacked) == gs(arena).raceSeed
            && arena.byte(kSettingLastPacked) == gs(arena).seriesVariant && joined == 0;
        if (!same)
        {
            sendSettings(app);
            changed = 1;
        }
    }
    if (arena.word(kPlayersChanged) != 0)
    {
        arena.setWord(kPlayersChanged, 0);
        changed = 1;
    }
    if (arena.word(kPlayersNew) != 0)
    {
        enter(arena, kPlayersLock);
        arena.setWord(kPlayersNew, 0);
        leave(arena, kPlayersLock);
        changed = 1;
    }
    if (arena.word(kIsHost) == 0 && arena.word(kSetupNew) != 0)
    {
        enter(arena, kSetupLock);
        arena.setWord(kSetupNew, 0);
        leave(arena, kSetupLock);
        for (const SettingField& field : kSettingFields)
            settingsAt<u32>(app, field.setting) = arena.byte(field.packed);
        gs(arena).raceSeed = arena.dword(kSettingTrackPacked);
        gs(arena).seriesVariant = arena.byte(kSettingLastPacked);
        // A car of the machines' own: found again by its id, past the four colours' places.
        if (s32(gs(arena).opponentClass) >= 4)
            gs(arena).opponentClass = load::placeById(app, arena::memory(app, u32(0x79f8f8))) + 4;
        changed = 1;
    }
    return changed;
}

/* 0x4f5c10: opens a game's IPX socket and its thread, the port, a flag and what
 * goes with it.  The state, 0x140a8 bytes, then the free list of 256 packets of 0x140 bytes,
 * the socket with broadcast and big buffers, bound and asked its own address; the thread
 * clears 0x9f3650 when it runs.  0 when anything fails. */
u32 frontend::netsession::ipxOpen(App* app, u32 portNumber, u32 flagValue, u32 withFlag)
{
    commOpenTrace(app);
    Arena arena(app);
    constexpr u32 kThreadStarting = 0x9f3650;
    constexpr u32 kWhereFile = 0x552190, kWhereFunction = 0x552194, kWhereLine = 0x552198;
    constexpr u32 kStateBytes = 0x140a8, kPacketBytes = 0x140, kPacketsBytes = 0x14000;
    // The socket's own address as the system gives it, a sockaddr_ipx (in the code's frame).
    u8 name[0x10] = {};
    const u32 port = portNumber;
    arena.setDword(kWhereFile, 0x54d21c);
    arena.setDword(kWhereLine, 0x10a);
    arena.setDword(kWhereFunction, 0x54d228);

    const u32 state = u32(ea::reserved(app, 0x54d238, kStateBytes, arena.dword(0x5643f4)));
    ea::clearBytes(arena.app(), state, kStateBytes);
    const u32 freeQueue = state + 0x70;
    netlibrary::qinit(app, freeQueue, netid::QueuePriority::Default, 0);
    netlibrary::qinit(app, state + 0x8c, netid::QueuePriority::Default, 0);
    const u32 packets = state + 0xa8;
    for (u32 packet = packets; packet != packets + kPacketsBytes; packet += kPacketBytes)
        netlibrary::qpush(app, freeQueue, packet);

    const u32 socket = os::net::open(app, os::net::Kind::ipx).value_or(os::net::kNoSocket);
    arena.setDword(state + 0x20, 1);
    arena.setDword(state + 0x58, socket);
    const u32 flag = flagValue;
    arena.setDword(state + 4, flag);
    if (flag != 0)
        arena.setDword(state, withFlag);
    if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
        netlibrary::host::commEvent(app, 0x54d228, &port, bytesAt(arena, state + 0x58), 4, 1, 0);

    u32 thread = 0;
    if (arena.dword(state + 0x58) != os::net::kNoSocket)
    {
        os::net::setBroadcast(app, arena.dword(state + 0x58), true);
        // IPX's own receiving of broadcasts the code asks off: the port's IPX has no such switch.
        // The socket waits: the receive thread sits in it until a packet comes.
        os::net::setWaits(app, arena.dword(state + 0x58), true);

        const u32 hostPort = u16(port);
        if (os::net::bind(app, arena.dword(state + 0x58), os::net::Endpoint::ipx(0, u16(hostPort)))
            == os::net::Error::none)
        {
            // Its own address, as the system gave it, for 0x4f5880; the bound port its two bytes at +0xc.
            if (const auto own = os::net::localName(app, arena.dword(state + 0x58)))
            {
                os::net::putIpx(name, *own);
                host::fromSockaddr(name, bytesAt(arena, state + 0x5c));
                const u32 boundPort = dwordOf(name + 0xc);
                arena.setDword(kThreadStarting, state);
                arena.setWord(state + 0x24, u16(boundPort));
                thread = u32(ea::threadStarted(app, [](App* app) { frontend::netsession::ipxThread(app); }, 0u, 2u,
                                             state + 8));
                while (thread != 0 && arena.dword(kThreadStarting) != 0)
                {
                    ea::sleepFor(app, 0);
                }
            }
        }
    }
    if (thread != 0)
        return state;

    if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
        netlibrary::commEvent(app, 0x54d240, 0, 0, 0, 1, 0);
    const u32 openSocket = arena.dword(state + 0x58);
    const os::net::Error closed =
        openSocket != os::net::kNoSocket ? os::net::close(app, openSocket) : os::net::Error::none;
    if (closed != os::net::Error::none)
    {
        const u32 level = arena.dword(kLogLevel);
        const u32 error = errorNumber(closed);
        if (s32(level) >= kEnoughLog)
            netlibrary::host::commEvent(app, 0x54d24c, &error, nullptr, 0, 1, 0);
    }
    ea::purgeBlock(app, state);
    return 0;
}

/* 0x4a5b00: RaceNet's NPS opened and a game looked for: the player's name or 0, the
 * port, the server and its port.  The NPS library is never there on the port (the load answers
 * 0, after its message), so nothing is opened. */
u32 frontend::netsession::npsStart(App* app, u32 name, u32 localPort, u32 server, u32 remotePort)
{
    frontend::appfiles::npsEnsureDll(app, 0);
    return 0;
}

/* 0x4a6a10: the barrier, every machine stopped until all have come to the same point.
 * the seconds to give up after (0 never, 128 ticks a second), which point: the host
 * says so and sees each machine answer, a client sees the host's word and answers it. */
u32 frontend::netsession::barrier(App* app, u32 seconds, u32 point)
{
    Arena arena(app);
    constexpr u32 kBarrierPacket = 4, kPacketBytes = 4, kGaveUp = 0xc;
    if (arena.dword(kSessionStage) == 0)
        return seconds;
    const u16 over = arena.word(kSessionOver);
    if (over != 0)
        return seconds;
    u32 giveUpAt = seconds << 7;
    if (giveUpAt != 0)
        giveUpAt += arena.dword(kTicks);
    // The packet: 4, a byte the code never writes (0 here; barrierPacket reads only the word), the point.
    u8 packet[kPacketBytes] = {};
    packet[0] = kBarrierPacket;
    putWord(packet + 2, u16(point));

    if (arena.word(kIsHost) != 0)
    {
        sendLeaving(app, 0, packet, kPacketBytes);
        for (u32 machine = 1;; ++machine)
        {
            const u32 count = signedWord(arena, kMachineCount);
            if (s32(machine) >= s32(count))
                return count;
            const u32 barrier = kMachineBarriers + machine * 2;
            const u32 link = kMachineLinks + machine * 4;
            if (arena.dword(arena.dword(link) + 0x24) == 0 || arena.word(kMachineGone + machine * 2) != 0)
            {
                arena.setWord(barrier, 0);
                continue;
            }
            bool wasDropped = false;
            for (;;)
            {
                if (signedWord(arena, barrier) == point)
                    break;
                const u32 tasks = u32(port::stream::runDueTasks(app, 0u));
                if (arena.word(kSessionOver) != 0)
                {
                    arena.setWord(barrier, 0);
                    return tasks;
                }
                if (arena.dword(arena.dword(link) + 0x24) == 0)
                {
                    arena.setWord(barrier, 0);
                    wasDropped = true;
                    break;
                }
                if (giveUpAt != 0 && s32(arena.dword(kTicks)) > s32(giveUpAt))
                {
                    putWord(packet + 2, kGaveUp);
                    arena.setWord(barrier, 0);
                    ea::host::packetSent(app, arena.dword(link), packet, kPacketBytes);
                    wasDropped = true;
                    break;
                }
            }
            if (wasDropped)
                ea::machineLeftAnnounced(arena.app(), machine);
            enter(arena, kBarrierLock);
            if (signedWord(arena, barrier) == point)
                arena.setWord(barrier, 0);
            leave(arena, kBarrierLock);
        }
    }

    for (;;)
    {
        if (signedWord(arena, kHostBarrier) == point)
        {
            enter(arena, kBarrierLock);
            if (signedWord(arena, kHostBarrier) == point)
                arena.setWord(kHostBarrier, 0);
            leave(arena, kBarrierLock);
            return sendLeaving(app, kEndpoints, packet, kPacketBytes);
        }
        port::stream::runDueTasks(app, 0u);
        if (arena.word(kSessionOver) != 0 || arena.dword(kEndpointUsed) == 0)
        {
            arena.setWord(kSessionFailed, 1);
            arena.setWord(kHostBarrier, 0);
            arena.setWord(kSessionOver, 1);
            return 0;
        }
        if (giveUpAt != 0)
        {
            const u32 ticks = arena.dword(kTicks);
            if (s32(ticks) > s32(giveUpAt))
            {
                arena.setWord(kHostBarrier, 0);
                arena.setWord(kSessionFailed, 1);
                arena.setWord(kSessionOver, 1);
                return ticks;
            }
        }
    }
}

/* 0x4c5e80, before a network race: the settings that matter sent from the host in 0xd0 byte
 * packets, kept apart on a client around it for each of the 16 players' car and colour; and
 * the player this machine is. */
u32 frontend::netsession::raceSettings(App* app)
{
    Arena arena(app);
    constexpr u32 kSettings = SETTINGS_ADDRESS(unknown185c), kSettingsEnd = SETTINGS_ADDRESS(gridSlots[16]), kSendFrom = 0x7d36d4, kSettingsPlace = 0x7d36d0;
    constexpr u32 kSettingsPacket = 5, kPacketRoom = 0xd0, kPlayers = 16, kMostRacers = 8;
    constexpr u32 kPlayerCarField = 0x14, kPlayerExtraField = 0x68;
    constexpr s32 kMaxCar = 0x31, kMostOpponents = 7;
    u8 packet[1 + kPacketRoom] = {};
    u32 kept = 0;
    arena.setDword(kSettingsPlace, 0);
    arena.setDword(kSendFrom, kSettings);
    if (arena.word(kIsHost) == 0)
    {
        kept = u32(ea::reserved(app, 0x540214, 0x6c0, 0x10));
        for (u32 i = 0; i < kPlayers; ++i)
            copyBytes(arena, kept + i * kRacePlayerSize, kRacePlayers + i * kRacePlayerSize, kRacePlayerSize);
    }
    barrier(app, 0x5a, 3);
    if (arena.word(kIsHost) != 0)
    {
        packet[0] = kSettingsPacket;
        const u32 room = kPacketRoom;
        u32 left = kSettingsEnd - kSettings;
        while (s32(left) > 0)
        {
            const u32 chunk = s32(left) < s32(room) ? left : room;
            std::memcpy(packet + 1, placeOf(app, arena.dword(kSendFrom)), chunk);
            ea::host::packetSent(app, 0u, packet, chunk + 1);
            arena.setDword(kSendFrom, arena.dword(kSendFrom) + chunk);
            left -= room;
        }
    }
    barrier(app, 0x1e, 4);
    if (arena.word(kIsHost) == 0)
    {
        // The settings are all in: no more are taken.  Their counts came off the wire and walk tables of
        // these sizes, which no honest host's go past.  The last two are compared signed, as the loops over
        // them are: below 0 they count nobody, and stay what the host has.
        arena.setDword(kSendFrom, 0);
        gs(arena).racerCount = std::min(u32(gs(arena).racerCount), kMostRacers);
        gs(arena).opponentCount = u32(std::min(s32(gs(arena).opponentCount), kMostOpponents));
        gs(arena).entryCount = u32(std::min(s32(gs(arena).entryCount), s32(kPlayers)));
        for (u32 i = 0; i < kPlayers; ++i)
        {
            const u32 at = i * kRacePlayerSize;
            const u32 car = arena.dword(kept + at + kPlayerCarField);
            if (s32(car) >= 0 && s32(car) <= kMaxCar)
                gs(arena).entries[i].car = car;
            gs(arena).entries[i].flag68 = arena.dword(kept + at + kPlayerExtraField);
        }
        ea::purgeBlock(app, kept);
    }
    u32 result = signedWord(arena, kThisMachine);
    gs(arena).localPlayer = result;
    gs(arena).viewedPlayer = result;
    if (gs(arena).networkGame != 0)
    {
        for (u32 i = 0; s32(i) < s32(gs(arena).racerCount); ++i)
        {
            if (i == gs(arena).localPlayer)
                continue;
            result = i * 12;
            gs(arena).entries[i].transmission = 1;
        }
    }
    return result;
}

/* 0x4a66c0: the host sends the machines' list, packet 1, to each of them, naming each
 * machine by its number in its own copy; then the settings. */
u32 frontend::netsession::sendSetup(App* app)
{
    Arena arena(app);
    constexpr u32 kSetupBytes = 0x7c, kEndpointsTried = 7;
    u8 packet[kSetupBytes];
    arena.setWord(kThisMachine, 0);
    arena.setWord(kMachineCount, 1);
    arena.setByte(kPacketSetup, 1);
    arena.setDword(kSetupOther, arena.dword(kLinkKind));
    arena.setWord(kSetupDirty, 0);
    arena.setByte(kSetupLinks, u8(thisLink(app)));
    arena.copyString(kSetupNames, SETTINGS_ADDRESS(players[0].name));
    for (u32 i = 0; i < kEndpointsTried; ++i)
    {
        const u32 at = i * kEndpointSize;
        if (arena.dword(kEndpointUsed + at) == 0)
            continue;
        const u32 machine = signedWord(arena, kMachineCount);
        arena.setDword(kMachineLinks + machine * 4, kEndpoints + at);
        arena.copyString(kSetupNames + machine * kNameSize, kEndpointNames + i * kNameSize);
        if (arena.dword(kLinkKind) == 2)
            arena.setByte(signedWord(arena, kMachineCount) + kSetupLinks, arena.byte(kEndpointLink + at));
        arena.setWord(kMachineCount, u16(arena.word(kMachineCount) + 1));
    }
    arena.setWord(0x7a227a, 0);
    arena.setWord(kMachineGone, 0);
    for (u32 i = 1; i < 8; ++i)
    {
        arena.setWord(kMachineGone + i * 2, 0);
        const u32 number = ea::machineOf(app, kEndpoints + (i - 1) * kEndpointSize);
        arena.setWord(kMachineNumbers + (i + 1) * 2, u16(number));
    }
    std::memcpy(packet, bytesAt(arena, kPacketSetup), kSetupBytes);
    enter(arena, kPlayersLock);
    for (u32 i = 1; s32(signedWord(arena, kMachineCount)) > s32(i); ++i)
    {
        putWord(packet + 0x64, u16(i));
        ea::host::packetSent(app, arena.dword(kMachineLinks + i * 4), packet, kSetupBytes);
    }
    leave(arena, kPlayersLock);
    return sendSettings(app);
}

/* 0x49bab0: the cars' files between the machines that need them, a machine at a time with a
 * barrier after each.  First the client's own car to the host when it is one of its own, then
 * the host's copies back out; a client only waits through the second lot. */
void frontend::netsession::exchangeCars(App* app)
{
    Arena arena(app);
    // In the arena: the two car file headers go to load::carpSendBegun (native_load_carmodels.cpp), which takes
    // them by address; the bodies are the packet's own bytes.
    const fe::Locals locals(arena, 0x38);
    constexpr u32 kWaitSeconds = 0x3c, kFirstBarrier = 0xf, kSecondBarrier = 0x17;
    constexpr u32 kPleaseWait = 0x115, kRedraws = 15;
    const u32 frame = arena.locals();
    u8 body[0xd1] = {};  // a packet: its kind, then up to 0xd0 bytes of the file
    frontend::dialogs::messageById(app, kPleaseWait);
    for (u32 i = 0; i < kRedraws; ++i)
    {
        port::buttons::screenRedrawn(app);
    }
    if (arena.word(kIsHost) != 0)
    {
        for (u32 i = 0; s32(i) < s32(signedWord(arena, kMachineCount)); ++i)
            barrier(app, kWaitSeconds, i + kFirstBarrier);
    }
    else
    {
        const u32 mine = widened(ea::machineOfPlayerNumber(arena.app(), signedWord(arena, kThisMachine)));
        const u32 car = u32(load::idOf(app, gs(arena).players[0].car));
        for (u32 i = 0; s32(i) < s32(signedWord(arena, kMachineCount)); ++i)
        {
            const u32 machine = widened(ea::machineOfPlayerNumber(arena.app(), i));
            if (machine != u32(-1) && machine == mine
                && frontend::raceloading::carIdIsPlain(app, car) != 0)
            {
                const u32 header = frame;
                arena.setByte(header, 0xf);
                const u32 file = u32(load::carpSendBegun(app, header, gs(arena).players[0].car));
                body[0] = 0x10;
                sendCarFile(app, body, file, arena.dword(header + 0x18));
            }
            barrier(app, kWaitSeconds, i + kFirstBarrier);
        }
    }
    if (arena.word(kIsHost) != 0)
    {
        for (u32 i = 0; s32(i) < s32(signedWord(arena, kMachineCount)); ++i)
        {
            const u32 machine = widened(ea::machineOfPlayerNumber(arena.app(), i));
            if (machine != u32(-1))
            {
                const u32 id = kPlayerRecords + machine * kPlayerRecordSize + 0x19;
                const u32 car = load::placeById(app, arena::memory(app, u32(id)));
                if (car == u32(-1))
                {
                    ea::error(app, 0x53c5b0u, arena::Words({}));
                }
                if (frontend::raceloading::carIdIsPlain(app, id) != 0)
                {
                    const u32 header = frame + 0x1c;
                    arena.setByte(header, 0x11);
                    const u32 file = u32(load::carpSendBegun(app, header, car));
                    body[0] = 0x12;
                    sendCarFile(app, body, file, arena.dword(header + 0x18));
                }
            }
            barrier(app, kWaitSeconds, i + kSecondBarrier);
        }
    }
    else
    {
        for (u32 i = 0; s32(i) < s32(signedWord(arena, kMachineCount)); ++i)
            barrier(app, kWaitSeconds, i + kSecondBarrier);
    }
}

/* 0x49eae0, from the host's lobby: the machines that have come and gone since last time.
 * 1 when any did.  A client has its own (0x4a69c0). */
u32 frontend::netsession::hostLobby(App* app)
{
    Arena arena(app);
    constexpr u32 kJoining = 0x55e714, kFarAway = 0xfffffff, kAcceptCount = 0x7a01e0, kAcceptRoom = 0x7a0390;
    // The one joining, as the queue has it: the name, then the address at +0xb (the code's frame); a 0
    // after them.
    u8 joiner[kPendingBytes + 1] = {};
    u16 changed = 0;
    if (arena.dword(kSessionStage) != 3)
        return 0;
    if (arena.word(kIsHost) == 0)
        return clientLobby(app);
    if (arena.dword(kLinkKind) != 2)
    {
        for (u32 i = 0; i < 7; ++i)
        {
            const u32 at = i * kEndpointSize;
            if (arena.dword(kEndpointUsed + at) == 0 && arena.dword(kEndpointOffered + at) != 0)
            {
                ea::connectionDropped(arena.app(), kEndpoints + at);
                changed = 1;
            }
        }
    }
    while (pendingEmpty(app) == 0)
    {
        host::nextPending(app, joiner);
        u32 slot = 0;
        for (; slot < 8; ++slot)
        {
            if (arena.dword(kEndpointUsed + slot * kEndpointSize) == 0)
            {
                arena::putText(app, kEndpointNames + slot * kNameSize, reinterpret_cast<const char*>(joiner));
                break;
            }
        }
        arena.setDword(kJoining, arena.dword(kTicks) + 0x280);
        const u32 endpoint = frontend::connect::host::setUpEndpoint(app, joiner + 0xb, slot);
        bool joined = true;
        if (arena.dword(kLinkKind) != 2)
        {
            if (sendQueued(app, endpoint, 0xd2, 7, kAcceptRoom) == 0)
            {
                arena.setDword(kAcceptCount, arena.dword(kAcceptCount) - 1);
                joined = false;
            }
        }
        if (joined)
        {
            arena.setWord(kMachineCount, u16(arena.word(kMachineCount) + 1));
            changed = 1;
            compareVersions(app, endpoint);
        }
        arena.setDword(kJoining, kFarAway);
    }
    changed = u16(changed | arena.word(kSetupDirty));
    if (changed != 0)
        sendSetup(app);
    return widened(changed);
}

/* 0x49e080: the host's game started, on RaceNet: the settings the launcher left at 0x7a1fa0,
 * then NPS opened with its server or with EA's own. */
u32 frontend::netsession::hostStart(App* app)
{
    Arena arena(app);
    constexpr u32 kServerName = 0x7a1fa0;
    arena.setDword(kSessionStage, 3);
    arena.setDword(kLinkKind, 2);
    gs(arena).networkGame = 1;
    gs(arena).playMode = 4;
    arena.setDword(0x55e71c, 0);
    arena.setByte(kPacketSetup, 1);
    arena.setWord(0x7a227a, 0);
    arena.copyString(kSetupNames, SETTINGS_ADDRESS(players[0].name));
    for (u32 i = 2; i <= 8; ++i)
        arena.setWord(kMachineNumbers + i * 2, 0xffff);
    frontend::connect::clearQueue(app, 0);
    sessionReset(app);
    raceload::messagesOpened(app);
    arena.setDword(0x55e860, 1);
    u32 started;
    if (arena.length(kServerName) != 0)
    {
        arena.copyString(SETTINGS_ADDRESS(players[0].name), 0x7a1fe0);
        gs(arena).raceType = arena.dword(0x7a2000);
        gs(arena).track = arena.dword(0x7a2004);
        const u32 opponents = arena.dword(0x7a200c);
        gs(arena).laps = opponents;
        gs(arena).lapsClass = opponents == 8 ? 2 : opponents == 4 ? 1 : 0;
        gs(arena).seriesVariant = arena.dword(0x7a2010);
        gs(arena).opponentClass = arena.dword(0x7a2014);
        frontend::raceloading::playerToListedCar(arena.app(), arena.dword(0x7a2008));
        // The code leaves 0 in the port's upper half and the server's name where npsStart takes it.
        const u32 port = arena.word(0x7a1ffc);
        started = npsStart(app, SETTINGS_ADDRESS(players[0].name), port, kServerName, arena.dword(0x7a1fdc));
    }
    else
    {
        started = npsStart(app, SETTINGS_ADDRESS(players[0].name), 0, 0x53c6bc, 0x1a0a);
    }
    return started != 0 ? 1 : 0;
}

/* 0x4f61f0, the IPX service's receive, stack the room in the buffer: the state, where
 * the sender's address goes, the kind of packet asked for and where the kind found goes, the room
 * in the buffer.  The first in the queue that fits; ones older than 16 ticks are thrown away. */
u32 frontend::netsession::ipxReceive(App* app, u32 state, u32 address, u32 kindPlace, u32 buffer, u32 room)
{
    Arena arena(app);
    // What the queue's match reads: the kind, the address, the state.
    PacketAsk ask = {};
    ask.kind = arena.dword(kindPlace);
    std::memcpy(ask.address, &app->getMemory<u8>(address), sizeof ask.address);
    ask.service = state;
    const u32 received = state + 0x8c;
    u32 packet = frontend::netlibrary::qfetch(app, received, &frontend::netsession::packetMatch, &ask);
    const u32 freeQueue = state + 0x70;
    while (packet != 0)
    {
        if (s32(arena.dword(kClock) + 0x10) >= s32(arena.dword(packet + 4)))
        {
            u32 size = arena.dword(packet + 8) - 4;
            if (s32(size) > s32(room))
                size = room;
            else if (s32(size) < 0)
                size = 0;
            copyBytes(arena, address, packet + 0xc, 20);
            arena.setDword(kindPlace, arena.dword(packet + 0x20));
            if (size != 0)
                ea::moveMemory(app, buffer, packet + 0x28, size);
            if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
                netlibrary::commEvent(app, 0x54d2a8, packet + 0x20, packet + 0xc, 0x14, 0, 0);
            netlibrary::qpush(app, freeQueue, packet);
            ea::eventSet(app, arena.dword(state + 0x1c));
            return size;
        }
        if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
            netlibrary::commEvent(app, 0x54d29c, packet + 0x20, packet + 0xc, 0x14, 0, 0);
        netlibrary::qpush(app, freeQueue, packet);
        ea::eventSet(app, arena.dword(state + 0x1c));
        packet = frontend::netlibrary::qfetch(app, received, &frontend::netsession::packetMatch, &ask);
    }
    arena.setDword(kindPlace, 0);
    return 0;
}

/* 0x49a8e0: this machine's player sent to the others, packet 3: its name and car by name and
 * id, its colours and what goes with it, 0x60 bytes, a copy kept at its own number. */
u32 frontend::netsession::sendMyCar(App* app)
{
    Arena arena(app);
    arena.setByte(kMyRecord, 3);
    const u32 machine = widened(ea::machineOfPlayerNumber(arena.app(), signedWord(arena, kThisMachine)));
    arena.setDword(0x79f91c, machine);
    if (machine == u32(-1))
        return machine;
    arena.setByte(0x79f920, u8(gs(arena).networkLobby));
    arena.copyString(0x79f921, SETTINGS_ADDRESS(players[0].name));
    const u32 id = u32(load::idOf(app, gs(arena).players[0].car));
    copyBytes(arena, 0x79f931, id, 0x10);
    u32 text = u32(port::fields::carTextOf(app, gs(arena).players[0].car, std::int32_t(0)));
    crt::strncpy(arena.app(), 0x79f941, text, 0xf);
    arena.setByte(0x79f950, 0);
    text = u32(port::fields::carTextOf(app, gs(arena).players[0].car, std::int32_t(1)));
    crt::strncpy(app, 0x79f951, text, 0x10);
    arena.setByte(0x79f960, 0);
    port::fields::customColoursRefreshed(app);
    for (u32 i = 0; i < 4; ++i)
        arena.setByte(0x79f961 + i, gs(arena).players[0].colour[i]);
    const u32 record = load::recordAt(app, gs(arena).players[0].car);
    arena.setDword(0x79f968, arena.dword(record + 0x380));
    arena.setByte(0x79f92c, u8(gs(arena).players[0].car));
    arena.setByte(0x79f92d, u8(gs(arena).players[0].transmission));
    arena.setByte(0x79f92e, u8(gs(arena).players[0].digital[0]));
    arena.setByte(0x79f92f, u8(gs(arena).players[0].digital[1]));
    arena.setByte(0x79f930, u8(gs(arena).players[0].digital[2]));
    const u32 extras = frontend::raceloading::carExtras(app, gs(arena).players[0].car);
    copyBytes(arena, 0x79f96c, extras, 12);
    ea::moveMemory(app, kPlayerRecords + arena.dword(0x79f91c) * kPlayerRecordSize, kMyRecord, kPlayerRecordSize);
    return ea::packetAnswer(app, 0, kMyRecord, kPlayerRecordSize);
}

/* 0x4c8040: a player's controls for the race's frame: where they go, the player.  A
 * local player's are in the tables here, a machine's from the ring of 20 frames its packets fill,
 * valid only for the frame asked and counted for how stale they get.  0 when there are none. */
u32 frontend::netsession::playerControls(App* app, u32 out, u32 player)
{
    Arena arena(app);
    constexpr u32 kLocalControls = 0x7dd010, kWantedFrames = 0x7dd2a0, kRingFrames = 0x7dd120, kRingControls = 0x7dd110;
    const u32 cars = arena.dword(kCarCount);
    const u32 machine = player - cars;
    enter(arena, kInputLock);
    if (s32(player) < s32(arena.dword(kCarCount)))
    {
        const u32 local = kLocalControls + player * 12;
        arena.setDword(out + 8, arena.dword(local));
        arena.setWord(out + 4, arena.word(local + 4));
        const u32 car = arena.dword(kCarsByPlayer + player * 4);
        arena.setDword(out + 0x10, 1);
        arena.setWord(out + 0xc, u16(arena.word(car + 8) - arena.word(out + 4)));
        arena.setByte(car + 0x50e, (arena.byte(local + 8) >> 3) & 1);
        if (arena.word(out + 4) == 0)
        {
            arena.setDword(out + 8, 0);
            arena.setWord(out + 0xc, 0);
        }
        leave(arena, kInputLock);
        return 1;
    }
    const u32 wanted = kWantedFrames + machine * 20;
    const u32 frameWanted = arena.dword(wanted);
    arena.setDword(out, frameWanted);
    if (frameWanted == 0)
    {
        leave(arena, kInputLock);
        return 0;
    }
    const s32 inRing = (s32(frameWanted) >> 5) % 20;
    const u32 ring = u32(inRing) * 20;
    if (frameWanted != arena.dword(kRingFrames + ring))
    {
        leave(arena, kInputLock);
        return 0;
    }
    const u32 controls = kRingControls + ring + machine * 2;
    if (arena.word(controls) == 0)
    {
        leave(arena, kInputLock);
        return 0;
    }
    const u16 pressed = arena.word(wanted + 4);
    arena.setWord(out + 4, pressed);
    arena.setWord(out + 0xc, u16(arena.word(controls) - pressed));
    const u32 stale = arena.dword(wanted + 0x10) + 1;
    arena.setDword(wanted + 0x10, stale);
    arena.setDword(out + 0x10, stale);
    leave(arena, kInputLock);
    return 1;
}

namespace
{


// The services' games, 32 bytes each, and the lock over them.
constexpr u32 kServiceLock = 0x566dfc, kGameCount = 0x566e00, kGames = 0x9f2644;
constexpr u32 kGameTag = 0xea646174;
constexpr u32 kSocketLock = 0x564480;

}  // namespace

/* 0x49acd0, as a network race loads: the cars' files exchanged and every machine at the same
 * point, then each player's record made into the race's players' table. */
void frontend::netsession::playersToRace(App* app)
{
    Arena arena(app);
    exchangeCars(app);
    barrier(app, 0x1e, 0x1f);
    for (u32 i = 0; s32(i) < s32(signedWord(arena, kMachineCount)); ++i)
    {
        const u32 machine = widened(ea::machineOfPlayerNumber(arena.app(), i));
        if (machine == u32(-1))
            continue;
        const u32 record = machine * kPlayerRecordSize;
        const u32 from = kPlayerRecords + record;
        const u32 slot = i * kRacePlayerSize;
        arena.copyString(kRacePlayers + slot + 0x34, from + 9);
        RaceEntry& entry = gs(arena).entries[i];
        entry.car = load::placeById(app, arena::memory(app, u32(from + 0x19)));
        entry.transmission = arena.byte(record + 0x79f605);
        for (u32 c = 0; c < 4; ++c)
            entry.colour[c] = arena.byte(record + 0x79f639 + c);
        entry.digital[0] = arena.byte(record + 0x79f606);
        entry.digital[1] = arena.byte(record + 0x79f607);
        entry.digital[2] = arena.byte(record + 0x79f608);
        copyBytes(arena, SETTINGS_ADDRESS(entries[0].extras) + slot, record + 0x79f644, 12);
    }
    for (u32 i = 0; i < 8; ++i)
    {
        const u32 record = i * kPlayerRecordSize;
        arena.setByte(record + 0x79f5f8, 0);
        arena.setDword(record + 0x79f5f4, 0);
    }
    port::dialogs::closeDialogOf(app);
}

/* 0x4a6ce0: the game's version, packet 0: the host sends its own to a machine that joins, a
 * client waits for the host's and stops the game with an error when they differ. */
u32 frontend::netsession::compareVersions(App* app, u32 link)
{
    Arena arena(app);
    constexpr u32 kOurVersion = 0x55e898, kHostVersion = 0x55ed08, kGameQuits = 0x564819;
    constexpr u32 kSourceFile = 0x53dbdc, kVersionsDiffer = 0x53dbfc, kLine = 0x4d1;
    constexpr u32 kBackslash = 0x5c, kPacketBytes = 0x29;
    // The packet: 0, then this game's version copied (the code's frame, 0x44 bytes); the 0x29 bytes sent
    // past the version's end are 0 (the code's are what its stack had there).  The comparison and the
    // Error read the version where the game keeps it, the same text.
    u8 packet[kPacketBytes] = {};
    const u32 version = kOurVersion;
    std::strncpy(reinterpret_cast<char*>(packet + 1), arena::text(app, version), kPacketBytes - 1);
    if (arena.word(kIsHost) != 0)
    {
        ea::host::packetSent(app, link, packet, kPacketBytes);
        return 1;
    }
    while (arena.byte(kHostVersion) == 0)
    {
        port::stream::runDueTasks(app, 0u);
        if (arena.byte(kGameQuits) != 0 || arena.word(kSessionOver) != 0)
            return 0;
    }
    if (std::strcmp(arena::text(app, kHostVersion), arena::text(app, version)) == 0)
    {
        arena.setByte(kHostVersion, 0);
        return 1;
    }
    ea::networkClosed(arena.app());
    u32 file = kSourceFile;
    if (crt::strrchr(arena.app(), kSourceFile, kBackslash) != 0)
        file = crt::strrchr(arena.app(), kSourceFile, kBackslash) + 1;
    ea::error(arena.app(), kVersionsDiffer, arena::Words{1, file, kLine, kHostVersion, version});
    return 0;
}

/* 0x4f4d10, NET_initservice, stack the three that go on: the service's record, a
 * name, and what the services' open takes.  The first time, NET_'s queue and its exit;
 * then each service in the table is tried until one takes it, and its record goes on the queue. */
u32 frontend::netsession::initService(App* app, u32 service, u32 name, u32 first, u32 second, u32 onOne, u32 onTwo, u32 onThree)
{
    Arena arena(app);
    constexpr u32 kServicesQueue = 0x9f25f0, kServiceCount = 0x566de4, kReady = 0x566de8;
    constexpr u32 kServiceNames = 0x9f25d0, kServiceTables = 0x9f25b0;
    constexpr u32 kRecordBytes = 0xac;
    ea::netCallTraced(arena.app(), 0x54d0d0);
    if (arena.dword(kReady) == 0)
    {
        netlibrary::qinit(app, kServicesQueue, netid::QueuePriority::Default, 0);
        frontend::ealibrary::atexitJump(app, &frontend::netsession::exitNet);
        if (arena.dword(0x566ddc) == 0)
            arena.setDword(0x566ddc, u32((s32(arena.dword(0x5643d8)) + 9) / 10));
        arena.setDword(kReady, 1);
    }
    if (ea::queuePositionOf(arena.app(), kServicesQueue, service) != u32(-1))
        killService(app, service);
    ea::clearBytes(arena.app(), service, kRecordBytes);
    u32 counted = 0;
    u32 result = 0;
    if (s32(arena.dword(kServiceCount)) > 0)
    {
        u32 at = 0;
        u32 tried;
        do
        {
            if (result != 0)
                break;
            const netid::Kind kind = netid::Kind(arena.dword(at + kServiceNames));
            arena.setDword(service + 8, u32(kind));
            arena.setDword(service + 4, arena.dword(at + kServiceTables));
            arena.setDword(service + 0x10, name);
            // TCP's kind lists its own games, the one it is asked for; the others by their transport's GUID.
            const bool wanted = netid::Kind(arena.dword(service + 4)) == netid::Kind::Tcp
                || sameGuid(app, netid::guidOf(kind), second) != 0;
            if (wanted)
            {
                result = kindCall(arena, netid::Kind(arena.dword(service + 4)), Slot::Open,
                                  { service, first, second, onOne }, { onTwo, onThree });
            }
            tried = counted + 1;
            const u32 count = arena.dword(kServiceCount);
            at += 4;
            counted = tried;
            if (s32(tried) >= s32(count))
                break;
        } while (true);
    }
    if (result != 0)
        netlibrary::qpush(app, kServicesQueue, service);
    return result;
}

/* 0x49b9b0: a car's file sent, the packet with its kind first, the file, its size:
 * as much as a packet takes, 0xd0 bytes, with the system let run between them; then the file's
 * 300 byte tail the game keeps at 0x79f97c. */
u32 frontend::netsession::sendCarFile(App* app, u8* packet, u32 file, u32 left)
{
    Arena arena(app);
    constexpr u32 kPacketRoom = 0xd0, kTail = 0x79f97c, kTailBytes = 0x12c, kViv = 0x79f978;
    u32 filePlace = file;
    while (s32(left) > 0)
    {
        const u32 chunk = s32(left) < s32(kPacketRoom) ? left : kPacketRoom;
        if (crt::host::fread(arena.app(), packet + 1, chunk, 1, file) == 0)
            return u32(-1);
        port::stream::runDueTasks(app, 0u);
        ea::host::packetSent(app, 0, packet, chunk + 1);
        left -= chunk;
    }
    const u32 viv = arena.dword(kViv);
    if (viv != 0)
    {
        ea::host::vivClosed(app, viv, &filePlace);
    }
    else
    {
        crt::fclose(arena.app(), file);
    }
    u32 sent = 0;
    s32 tail = kTailBytes;
    do
    {
        const u32 chunk = tail < s32(kPacketRoom) ? u32(tail) : kPacketRoom;
        std::memcpy(packet + 1, &app->getMemory<u8>(kTail + sent), chunk);
        sent += chunk;
        port::stream::runDueTasks(app, 0u);
        sendLeaving(app, 0, packet, chunk + 1);
        tail -= s32(chunk);
    } while (tail > 0);
    return 0;
}

/* 0x49abd0, from the lobby: whether the race can start: 1 alone or when every machine's player
 * has its car; the host sends what it last has of everyone and all wait at barrier 1, twice. */
u32 frontend::netsession::allReady(App* app)
{
    Arena arena(app);
    constexpr u32 kStartWanted = 0x55e710;
    if (arena.dword(kSessionStage) != 0)
    {
        if (std::int16_t(arena.word(kMachineCount)) < 2)
            return 0;
        if (arena.word(kIsHost) != 0)
        {
            for (u32 i = 0; s32(i) < s32(signedWord(arena, kMachineCount)); ++i)
            {
                const u32 machine = widened(ea::machineOfPlayerNumber(arena.app(), i));
                if (machine == u32(-1))
                    return 0;
                if (arena.byte(machine * kPlayerRecordSize + 0x79f5f8) == 0)
                    return 0;
            }
            arena.setDword(kStartWanted, 1);
            if (pendingEmpty(app) == 0 || arena.word(kPlayersNew) != 0)
            {
                arena.setDword(kStartWanted, 0);
                return 0;
            }
        }
        else if (arena.word(kHostBarrier) != 1)
        {
            return 0;
        }
        if (arena.word(kIsHost) != 0)
        {
            lobbyClose(app);
            sendSettings(app);
        }
        sendMyCar(app);
        ea::clearBytes(arena.app(), kMachineGone, 0x10);
        barrier(app, 0x3c, 1);
        barrier(app, 0x1e, 1);
    }
    return 1;
}

/* 0x4c7d30, packet 13: a machine's controls for a frame, the packet, its size.  The
 * host passes it on to the others unless RaceNet does; the packed controls are unpacked and kept
 * under the lock, and machine 0's packet says which frame everyone's are for. */
u32 frontend::netsession::inputPacket(App* app, u32 packet, u32 size)
{
    Arena arena(app);
    constexpr u32 kInputRows = 0x7dd070, kRowBytes = 20, kWantedFrames = 0x7dd2a0;
    const u32 machine = arena.byte(packet + 1);
    if (machine >= kMostMachines)
    {
        packetRefused(11);
        return 0;
    }
    const u32 row = machine * kRowBytes;
    const u32 frameDone = arena.dword(kInputRows + row + 0xc);
    if (s32(frameDone) > s32(arena.dword(packet + 4)))
        return frameDone;
    // The controls unpacked: the steering, then the keys (in the code's frame).
    u8 local[8];
    if (arena.word(kIsHost) != 0 && arena.dword(kLinkKind) != 2)
    {
        for (u32 i = 1; s32(i) < s32(signedWord(arena, kMachineCount)); ++i)
        {
            if (i != machine)
            {
                ea::packetSent(app, arena.dword(kMachineLinks + i * 4), packet, size);
            }
        }
    }
    arena.setDword(kInputRows + row + 0xc, arena.dword(packet + 4));
    host::unpackControls(app, packet + 8, local);
    enter(arena, kInputLock);
    std::memcpy(bytesAt(arena, kInputRows + row), local, 8);
    u8 readyLow = arena.byte(packet + 0xc);
    arena.setByte(kInputRows + row + 8, readyLow);
    arena.setDword(kInputRows + row + 0x10, 1);
    if (machine == 0)
    {
        u32 player = 0;
        for (; s32(player) < s32(gs(arena).opponentCount); ++player)
        {
            const u32 wanted = kWantedFrames + player * kRowBytes;
            arena.setDword(wanted, arena.dword(packet + 4));
            arena.setWord(wanted + 4, arena.word(packet + player * 2 + 0xe));
            arena.setDword(wanted + 0x10, 0);
        }
    }
    return fe::leaveLock(arena, arena.dword(kInputLock));
}

/* 0x4f53f0, a service's poll, the game, where the sender's address is.  What came for
 * a game the service knows of goes to that game's handler; the rest is read off until none are
 * left, each given to the service's own receive. */
u32 frontend::netsession::servicePoll(App* app, u32 service, u32 address)
{
    Arena arena(app);
    // In the arena: the buffer, the sender's address and the tag go to ipxReceive and on to the
    // gathering's receive (gatherReceive, sessionMessage) by address.
    const fe::Locals locals(arena, 0xe0);
    constexpr u32 kPacketRoom = 0xac;
    const u32 frame = arena.locals();
    arena.setDword(frame + 0xc8, address);
    // What the poll answers when a game's handler took the packet: the handler's answer, else the service.
    u32 answer = service;
    if (arena.dword(kServiceLock) != 0)
    {
        enter(arena, kServiceLock);
        const u32 game = findGame(app, service, arena.dword(frame + 0xc8));
        if (s32(game) >= 0)
        {
            const u32 entry = arena.dword(kGames + (game << 5));
            const u32 handler = arena.dword(entry + 8);
            if (handler != 0)
                answer = frontend::netlinks::noticeCall(app, netid::Notify(handler), entry);
        }
        leave(arena, kServiceLock);
        if (s32(game) >= 0)
            return answer;
    }
    const u32 buffer = frame, from = frame + 0xac, tag = frame + 0xc0, size = frame + 0xc4;
    u32 received;
    do
    {
        copyBytes(arena, from, arena.dword(frame + 0xc8), 20);
        arena.setDword(tag, kGameTag);
        received = ipxReceived(arena, { arena.dword(service + 0xc), from, tag, buffer }, { kPacketRoom });
        if (received != 0 && arena.dword(tag) != 0)
            gatherReceived(arena, { service, from, arena.dword(tag), buffer }, { received, size });
    } while (received != 0);
    return 0;
}

/* 0x4f60b0, WINIPXSend, stack the size: the state, whom to (0 the state's own port),
 * the packet's kind and its bytes.  The kind goes first in network byte order: two
 * machines read it the same way.  1 when all of it went. */
u32 frontend::netsession::ipxSend(App* app, u32 state, u32 whom, u32 kind, u32 data, u32 bytes)
{
    return host::ipxSend(app, state, whom, kind, &app->getMemory<u8>(data), bytes);
}

/* The same with the bytes the caller's own. */
u32 frontend::netsession::host::ipxSend(App* app, u32 state, u32 whom, u32 kind, const u8* data, u32 bytes)
{
    Arena arena(app);
    constexpr s32 kMostBytes = 0x118;
    if (s32(bytes) > kMostBytes)
        bytes = u32(kMostBytes);
    // The datagram (the kind, then the bytes) and where it goes, a sockaddr_ipx: the code's frame's.
    u8 datagram[4 + kMostBytes];
    u8 to[0x10] = {};
    const u32 kindBytes = (kind >> 24) | ((kind >> 8) & 0xff00u) | ((kind << 8) & 0xff0000u) | (kind << 24);
    putDword(datagram, kindBytes);
    if (bytes != 0)
        std::memmove(datagram + 4, data, bytes);
    if (whom != 0)
        host::toSockaddr(bytesAt(arena, whom), to);
    else
        host::portToSockaddr(signedWord(arena, state + 0x24), to);
    enter(arena, kSocketLock);
    os::net::Result sent;
    try
    {
        sent = os::net::sendTo(app, arena.dword(state + 0x58), datagram, bytes + 4, os::net::ipxAt(to));
    }
    catch (const nfs::Stopped&)
    {
        // port: asked to stop while the socket took no more: the lock is given back first.
        leave(arena, kSocketLock);
        throw;
    }
    const u32 sentBytes = u32(sent.value);
    leave(arena, kSocketLock);
    if (!sent.ok())
    {
        const u32 level = arena.dword(kLogLevel);
        const u32 error = errorNumber(sent.error);
        if (s32(level) >= kEnoughLog)
            netlibrary::host::commEvent(app, 0x54d284, &error, bytesAt(arena, state + 0x58), 4, 1,
                                                           0);
    }
    else if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
    {
        netlibrary::host::commEvent(app, 0x54d290, &kind,
                                                       whom != 0 ? bytesAt(arena, whom) : nullptr, 0x14, 0, 0);
    }
    return bytes + 4 == sentBytes ? 1 : 0;
}

/* 0x4f5950, one packet off the socket: the state, the packet's room.  The sender's
 * address kept, decrypted if the session has a key; its kind is its first 4 bytes, network byte
 * order.  0 when there is none. */
u32 frontend::netsession::ipxRecvFrom(App* app, u32 state, u32 packet)
{
    Arena arena(app);
    constexpr u32 kRoom = 0x11c;
    const u32 data = packet + 0x24;
    // The sender's address, a sockaddr_ipx (in the code's frame).
    u8 from[0x10] = {};
    os::net::Endpoint sender;
    const os::net::Result got = os::net::receiveFrom(app, arena.dword(state + 0x58), arena::memory(app, data),
                                                     kRoom, sender);
    arena.setDword(packet + 8, u32(got.value));
    if (got.value <= 0)
        return 0;
    // The sender's address, where 0x512890 and 0x4f5880 read it.
    os::net::putIpx(from, sender);
    if (arena.byte(state + 0x26) != 0
        && netlibrary::ipxScanInterfaces(app, state, from, data, arena.dword(packet + 8)) != 0)
        return 0;
    arena.setDword(packet + 4, arena.dword(kClock));
    const u32 first = arena.dword(data);
    const u32 kind = (first >> 24) | ((first >> 8) & 0xff00u) | ((first << 8) & 0xff0000u) | (first << 24);
    arena.setDword(packet + 0x20, kind);
    if (kind != 0 && s32(arena.dword(packet + 8)) >= 4)
    {
        host::fromSockaddr(from, bytesAt(arena, packet + 0xc));
        if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
            netlibrary::commEvent(app, 0x54d210, packet + 0x20, packet + 0xc, 0x14, 0, 0);
        return 1;
    }
    arena.setDword(packet + 8, 0);
    arena.setDword(packet + 0x20, 0);
    return 0;
}

/* 0x4c5b00, packet 8: what a machine wants of the race, the packet, whom from.  0 the
 * start: the host fixes the frame and sends it back; 1 and 2 agreeing and going on; 3 leaving. */
u32 frontend::netsession::quitPacket(App* app, u32 from, u32 packet)
{
    Arena arena(app);
    constexpr u32 kQuitLock = 0x7d36d8, kStartFrame = 0x7d36c8, kStarted = 0x7d36c0, kHostQuit = 0x7d36c4;
    const u32 what = arena.dword(packet + 4);
    switch (what)
    {
    case 0:
    {
        u32 result;
        if (arena.word(kIsHost) != 0)
        {
            enter(arena, kQuitLock);
            if (arena.dword(kStartFrame) == 0)
            {
                const u32 frame = controls::framesMet(app);
                arena.setDword(kStartFrame, frame);
                arena.setDword(packet + 8, frame);
                ea::packetSent(app, 0, packet, 0xc);
            }
            result = leave(arena, kQuitLock);
        }
        else
        {
            result = arena.dword(packet + 8);
            arena.setDword(kStartFrame, result);
        }
        arena.setDword(kStarted, 1);
        return result;
    }
    case 1:
        if (arena.word(kIsHost) != 0)
            arena.setDword(kHostQuit, 1);
        else
            arena.setWord(kHostBarrier, 9);
        return what;
    case 2:
        arena.setWord(kHostBarrier, 10);
        return what;
    case 3:
        if (arena.word(kIsHost) != 0)
        {
            enter(arena, kBarrierLock);
            const u32 machine = widened(ea::machineOf(app, from));
            arena.setWord(kMachineBarriers + machine * 2, 11);
            return leave(arena, kBarrierLock);
        }
        arena.setWord(kHostBarrier, 11);
        return what;
    default:
        return what;
    }
}

/* 0x4f5130, NET_'s entry to a service's call, stack what goes on: the record, the
 * service's table, and what it takes.  The record's defaults filled in, the low timer
 * set going for the first that wants polling and stopped with the last.  The result of a record
 * the session refuses is a value the original never set. */
u32 frontend::netsession::serviceCall(App* app, u32 record, netid::Layer layer, u32 first, u32 second, u32 third)
{
    Arena arena(app);
    constexpr u32 kServicesUp = 0x566df4, kPolled = 0x566df8;
    if (arena.dword(kServicesUp) == 0)
        servicesReady(app);
    if (record != 0)
    {
        if (arena.word(record + 0x2a) == 0)
            arena.setWord(record + 0x2a, 2);
        if (arena.word(record + 0x2c) == 0)
            arena.setWord(record + 0x2c, 4);
        if (arena.word(record + 0x2e) == 0)
            arena.setWord(record + 0x2e, 6);
        for (const u32 field : { 0x14u, 0x1cu, 0x18u, 0x20u })
            if (arena.dword(record + field) == 0)
                arena.setDword(record + field, u32(netid::Handler::Nothing));
        arena.setDword(record + 4, u32(layer));
        if (netid::layerTurns(layer))
        {
            if (arena.dword(kPolled) == 0)
            {
                frontend::ealibrary::lowTimerAdd(app, netid::LowTimer::PollServices);
            }
            arena.setDword(kPolled, arena.dword(kPolled) + 1);
        }
    }
    u32 result = 0;  // the value the code holds here is not one the port has
    if (record == 0 || netlibrary::connInitFilter(app, record) != 0)
        result = connectionOpen(arena, layer, { record, first, second, third });
    if (record != 0 && netid::layerTurns(layer) && result == 0)
    {
        const u32 left = arena.dword(kPolled) - 1;
        arena.setDword(kPolled, left);
        if (left == 0)
        {
            ea::removeTimer(app, u32(netid::LowTimer::PollServices));
        }
    }
    return result;
}

/* 0x4a68d0, packet 1 on a client: the host's list of machines taken on whole, 0x7c bytes.  On
 * RaceNet the machines on other links become endpoints. */
void frontend::netsession::setupPacket(App* app, u32 packet)
{
    Arena arena(app);
    constexpr u32 kHadSetup = 0x7a2210, kSetupBytes = 0x7c;
    // How many machines there are and which this one is, as the game's tables are numbered by them.
    const s32 count = s32(signedWord(arena, packet + (kMachineCount - kPacketSetup)));
    const s32 mine = s32(signedWord(arena, packet + (kThisMachine - kPacketSetup)));
    if (arena.word(kIsHost) != 0 || count < 1 || count > s32(kMostMachines) || mine < 0 || mine >= count)
    {
        packetRefused(1);
        return;
    }
    if (arena.dword(kHadSetup) != 0)
        enter(arena, kPlayersLock);
    for (u32 i = 1; i <= 8; ++i)
        arena.setWord(kMachineGone - 2 + i * 2, 0);
    copyBytes(arena, kPacketSetup, packet, kSetupBytes);
    arena.setWord(kSetupDirty, 1);
    if (arena.dword(kLinkKind) == 2)
    {
        u32 slot = 0;
        for (u32 machine = 0; machine < 8; ++machine)
        {
            const u8 thisMachineLink = u8(thisLink(app));
            if (thisMachineLink == arena.byte(machine + kSetupLinks))
                continue;
            const u32 at = slot * kEndpointSize;
            u8 link = 0;
            if (s32(machine) < s32(signedWord(arena, kMachineCount)))
            {
                arena.setDword(kEndpointUsed + at, 1);
                link = arena.byte(machine + kSetupLinks);
            }
            else
            {
                arena.setDword(kEndpointUsed + at, 0);
            }
            arena.setByte(kEndpointLink + at, link);
            ++slot;
        }
    }
    if (arena.dword(kHadSetup) != 0)
        leave(arena, kPlayersLock);
    arena.setDword(kHadSetup, 1);
}

/* 0x4f54f0, a service's open of a game: the game, what goes with it.  The game is told
 * to the service, then listed among the games under the lock; 0 at once for a service down. */
u32 frontend::netsession::serviceOpenGame(App* app, u32 game, u32 with)
{
    Arena arena(app);
    constexpr u32 kOpened = 0xa8;
    const u32 service = arena.dword(game + 0x4c);
    arena.setDword(game + 8, with);
    const u32 session = arena.dword(service + 0xc);
    if (session == 0)
    {
        arena.setDword(game + 0x48, 0);
        return arena.dword(game + 0x48);
    }
    ipxFlushed(arena, { arena.dword(service + 0xc), game + 0x34, kGameTag, 0 }, {});
    if (arena.dword(kServiceLock) == 0)
        arena.setDword(kServiceLock, u32(ea::newLock(app)));
    enter(arena, kServiceLock);
    const u32 at = kGames + (arena.dword(kGameCount) << 5);
    arena.setDword(at, game);
    arena.setDword(at + 4, service);
    copyBytes(arena, at + 8, game + 0x34, 20);
    arena.setDword(service + kOpened, arena.dword(service + kOpened) + 1);
    arena.setDword(kGameCount, arena.dword(kGameCount) + 1);
    arena.setDword(game + 0x48, 0xffffffff);
    leave(arena, kServiceLock);
    return arena.dword(game + 0x48);
}

/* 0x49fb60: Windows' dial-up networking loaded and its functions found: 1 when they are all
 * there.  The port hides the modem; the game's code is kept. */
u32 frontend::netsession::rasLoad(App* app)
{
    Arena arena(app);
    constexpr u32 kRasDll = 0x7a05c0;
    if (rasLoaded(app) != 0)
        return 1;
    // The port has no dial-up DLL: the load fails and the library's word is 0.
    arena.setDword(kRasDll, 0);
    return 0;
}

/* 0x4f55e0, a service's close of a game: the game.  Taken out of the games' list under the
 * lock, the rest moved down over it, and the service told. */
u32 frontend::netsession::serviceCloseGame(App* app, u32 game)
{
    Arena arena(app);
    constexpr u32 kOpened = 0xa8;
    const u32 service = arena.dword(game + 0x4c);
    if (arena.dword(service + 0xc) == 0 || arena.dword(service + kOpened) == 0)
    {
        arena.setDword(game + 0x48, 0);
        return 1;
    }
    enter(arena, kServiceLock);
    const u32 end = arena.dword(kGameCount) << 5;
    u32 found = 0;
    if (game != arena.dword(kGames))
    {
        for (u32 at = 0; s32(at) < s32(end);)
        {
            const u32 next = arena.dword(at + kGames + 0x20);
            at += 0x20;
            ++found;
            if (next == game)
                break;
        }
    }
    const u32 last = arena.dword(kGameCount) - 1;
    arena.setDword(service + kOpened, arena.dword(service + kOpened) - 1);
    arena.setDword(kGameCount, last);
    const u32 to = kGames + (found << 5);
    ea::moveMemory(app, to, to + 0x20, (last - found) << 5);
    leave(arena, kServiceLock);
    ipxFlushed(arena, { arena.dword(service + 0xc), game + 0x34, kGameTag, 1 }, {});
    arena.setDword(game + 0x48, 0);
    return 1;
}

/* 0x49b310, packet 3: another machine's player record, 0x60 bytes, taken on unless it is this
 * machine's own; the host passes it on unless RaceNet does. */
u32 frontend::netsession::playerPacket(App* app, u32 packet)
{
    Arena arena(app);
    if (arena.word(kSessionOver) != 0)
        return 0;
    enter(arena, kPlayersLock);
    if (std::int16_t(arena.word(kThisMachine)) >= 0
        && widened(ea::machineOfPlayerNumber(arena.app(), signedWord(arena, kThisMachine))) == arena.dword(packet + 4))
    {
        return leave(arena, kPlayersLock);
    }
    const u32 machine = arena.dword(packet + 4);
    if (machine >= kMostMachines)
    {
        packetRefused(3);
        return leave(arena, kPlayersLock);
    }
    copyBytes(arena, kPlayerRecords + machine * kPlayerRecordSize, packet, kPlayerRecordSize);
    arena.setWord(kPlayersNew, 1);
    const u32 left = leave(arena, kPlayersLock);
    if (arena.word(kIsHost) == 0 || arena.dword(kLinkKind) == 2)
        return left;
    return sendLeaving(app, 0, packet, kPlayerRecordSize);
}

/* 0x49f880: dial-up networking's phone book: where its names go, 21 bytes each, or 0.  How
 * many there are, 0 when it cannot be asked.  The port has no dial-up networking (rasLoad finds no
 * library), so it cannot be asked. */
u32 frontend::netsession::rasPhoneBook(App* app, u32 names)
{
    rasLoad(app);
    return 0;
}

/* 0x4f5710, a game's read: the game, the buffer, its room.  Packets off the service
 * until one gives something for the caller; the number of bytes the last gave. */
u32 frontend::netsession::serviceRead(App* app, u32 game, u32 buffer, u32 room)
{
    Arena arena(app);
    // In the arena: the sender's address, the tag and the count go to ipxReceive and on to the
    // gathering's receive (gatherReceive, sessionMessage) by address.
    const fe::Locals locals(arena, 0x38);
    const u32 frame = arena.locals();
    const u32 service = arena.dword(game + 0x4c);
    arena.setDword(frame + 0x20, buffer);
    arena.setDword(frame + 0x1c, room);
    arena.setDword(frame + 0x24, game);
    const u32 tag = frame + 0x18, more = frame + 0x14;
    for (;;)
    {
        arena.setDword(tag, kGameTag);
        copyBytes(arena, frame, game + 0x34, 20);
        const u32 received = ipxReceived(arena, { arena.dword(service + 0xc), frame, tag, buffer }, { room });
        if (received == 0)
            return 0;
        const u32 answer = gatherReceived(arena, { service, frame, arena.dword(tag), buffer }, { received, more });
        const u32 still = arena.dword(more);
        if (still == 0)
        {
            arena.setDword(game + 0x24, 0);
        }
        else if (answer != 0 && arena.dword(game + 0x48) != 0)
        {
            arena.setDword(game + 0x48, 1);
        }
        if (answer != 0)
            return received;
    }
}

/* 0x4c7ea0, after a network race: each machine's times sent to the others, packet 12: this
 * machine's car, the host's the AI cars' as well, a barrier either side. */
u32 frontend::netsession::sendRaceResults(App* app)
{
    Arena arena(app);
    constexpr u32 kResults = 0x224, kResultsBytes = 0xc0, kPacketBytes = 0xc4;
    if (gs(arena).networkGame == 0 || s32(gs(arena).playMode) <= 1)
        return 0;
    // The packet: 12, the player, two bytes the code never writes (0 here; resultsPacket reads from +4),
    // the car's times.
    u8 packet[kPacketBytes] = {};
    barrier(app, 0x5a, 0x22);
    packet[0] = 0xc;
    packet[1] = u8(gs(arena).localPlayer);
    std::memcpy(packet + 4, bytesAt(arena, arena.dword(kCars + gs(arena).localPlayer * 4) + kResults), kResultsBytes);
    ea::host::packetSent(app, 0u, packet, kPacketBytes);
    if (arena.word(kIsHost) != 0)
    {
        for (u32 player = gs(arena).racerCount; s32(player) < s32(gs(arena).entryCount); ++player)
        {
            packet[1] = u8(player);
            const u32 car = arena.dword(kCarsByPlayer + player * 4);
            if (car == 0)
                continue;
            std::memcpy(packet + 4, bytesAt(arena, car + kResults), kResultsBytes);
            port::stream::runDueTasks(app, 0u);
            ea::host::packetSent(app, 0u, packet, kPacketBytes);
        }
    }
    return barrier(app, 0x5a, 0x23);
}

/* 0x49aa80: the host's settings sent to the others, packet 2, 0x28 bytes. */
u32 frontend::netsession::sendSettings(App* app)
{
    Arena arena(app);
    constexpr u32 kPacket = 0x79f8f0, kOpponentCar = 0x79f8f6, kOpponentId = 0x79f8f8;
    arena.setByte(kPacket, 2);
    for (const SettingField& field : kSettingFields)
        arena.setByte(field.packed, u8(settingsAt<u32>(app, field.setting)));
    arena.setDword(kSettingTrackPacked, gs(arena).raceSeed);
    arena.setByte(kSettingLastPacked, u8(gs(arena).seriesVariant));
    const u8 car = arena.byte(kOpponentCar);
    if (car >= 4)
        copyBytes(arena, kOpponentId, u32(load::idOf(app, u32(car) - 4)), 16);
    return ea::packetAnswer(app, 0, kPacket, 0x28);
}

/* 0x4c8250, each race tick: what has come in of each machine's controls moved to where the
 * race reads them, the tick; a machine far ahead of it wakes the race's controls. */
u32 frontend::netsession::takeInputs(App* app, u32 tick)
{
    Arena arena(app);
    constexpr u32 kRows = 0x7dd070, kLocalControls = 0x7dd010, kRaceTick = 0x7d36ac;
    enter(arena, kInputLock);
    for (u32 player = 0; s32(player) < s32(gs(arena).racerCount); ++player)
    {
        if (player == gs(arena).localPlayer)
            continue;
        const u32 row = kRows + player * 20;
        if (arena.dword(row + 0x10) == 0)
            continue;
        const u32 itsTick = arena.dword(row + 0xc);
        if (s32(tick - itsTick) < 0 && s32(arena.dword(kRaceTick) + 0x20) < s32(itsTick))
        {
            raceload::raceControlsWoken(app);
        }
        const u32 local = kLocalControls + player * 12;
        copyBytes(arena, local, row, 8);
        arena.setByte(local + 8, arena.byte(row + 8));
        arena.setDword(row + 0x10, 0);
    }
    return leave(arena, kInputLock);
}

/* 0x4f5ea0: a game's IPX socket closed, the state: the thread told to end and waited for,
 * the queues and the state freed. */
u32 frontend::netsession::ipxClose(App* app, u32 state)
{
    Arena arena(app);
    if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
        netlibrary::commEvent(app, 0x54d258, 0, 0, 0, 0, 0);
    const u32 event = arena.dword(state + 0x1c);
    arena.setDword(state + 0x20, 0);
    ea::eventSet(app, event);
    const os::net::Error closed = os::net::close(app, arena.dword(state + 0x58));
    if (closed != os::net::Error::none)
    {
        const u32 error = errorNumber(closed);
        if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
            netlibrary::host::commEvent(app, 0x54d268, &error, nullptr, 0, 1, 0);
    }
    while (arena.dword(state + 0x1c) != 0)
    {
        ea::sleepFor(app, 0);
    }
    ea::queueLockFreed(arena.app(), state + 0x70);
    ea::queueLockFreed(arena.app(), state + 0x8c);
    ea::purgeBlock(app, state);
    return 1;
}

/* 0x4a5e50, the callback NPS calls with what has happened, stack the session, the message and
 * its data: 0x202 a game gone, 0x203 a player: on a client whether it is in, for the host a
 * player to take on.  Every other message is nothing. */
u32 frontend::netsession::npsMessage(App* app, u32 /*s0*/, u32 message, u32 data)
{
    Arena arena(app);
    switch (message & 0xffff)
    {
    case 0x202:
        return endpointOfLink(app, arena.dword(data));
    case 0x203:
        if (arena.word(kIsHost) == 0)
        {
            if (arena.byte(data + 0x64) != 1)
                return message;
            arena.setDword(kEndpointUsed, 1);
            const u8 link = arena.byte(data);
            arena.setByte(kEndpointLink, link);
            return link;  // nothing reads the callback's answer
        }
        else
        {
            const u32 mine = arena.dword(0x7a20a0);
            if (mine == arena.dword(data))
                return mine;
            const u32 player = arena.byte(data);
            return pendingAdd(app, data + 4, player);
        }
    default:
        return message;
    }
}

/* 0x4a6500: the session's state back to nothing: the barriers and who has gone cleared, the
 * machines' records and the setup's memory, every endpoint. */
u32 frontend::netsession::sessionReset(App* app)
{
    Arena arena(app);
    constexpr u32 kEndpointsBytes = 0x34c, kMemoryFlags = 0x5643f4;
    arena.setDword(0x566df0, 0x780);
    for (u32 i = 1; i <= 0x13; ++i)
        arena.setWord(0x7a2292 + i * 2, 0);
    for (u32 i = 1; i <= 8; ++i)
    {
        arena.setWord(0x7a22b8 + i * 2, 0);
        arena.setWord(0x7a22c8 + i * 2, 0);
    }
    arena.setDword(0x7a2210, 0);
    // The game's code hands it 8, the endpoints' size, 0x10 and 0 in its four registers, which it does
    // not read.
    makeLocks(app);
    arena.setDword(kMemoryFlags, 0x10);
    servicesReady(app);
    arena.setDword(kMemoryFlags, 0);
    ea::clearBytes(arena.app(), kEndpoints, kEndpointsBytes);
    u32 last = 0;
    for (u32 i = 0; i < 7; ++i)
        last = endpointHandlers(app, kEndpoints + i * kEndpointSize);
    return last;
}

namespace
{

/* 0x49b3e0 and 0x49b470, one for a host and one for a client: a car's file on its way, the
 * car's id, its time and how big it is.  Already here, it is done; otherwise its receiving is
 * begun, on the machine that does not send. */
u32 carFileComing(Arena& arena, u32 packet, bool received)
{
    constexpr u32 kFileDone = 0x55e5bc, kFileId = 0x79f5e0, kFileTime = 0x79faa8, kMostFile = 0x100000;
    arena.setDword(kFileDone, 0);
    if (!received)
    {
        arena.setDword(kFileDone, 1);
        return 0;
    }
    const u32 id = packet + 1;
    copyBytes(arena, kFileId, id, 0x10);
    arena.setDword(kFileTime, arena.dword(packet + 0x14));
    const u32 car = load::placeById(arena.app(), arena::memory(arena.app(), u32(id)));
    if (car != u32(-1))
    {
        arena.setDword(kFileDone, 1);
        return car;
    }
    // No car's text is that long: done, so that none of what follows is written.
    if (arena.dword(packet + 0x18) > kMostFile)
    {
        frontend::netsession::packetRefused(arena.byte(packet));
        arena.setDword(kFileDone, 1);
        return 0;
    }
    return u32(load::carpReceiveBegun(arena.app(), kFileDone, arena.dword(packet + 0x18), 0u));
}

}  // namespace

u32 frontend::netsession::carFileToHost(App* app, u32 packet)
{
    Arena arena(app);
    return carFileComing(arena, packet, arena.word(kIsHost) != 0);
}

u32 frontend::netsession::carFileToClient(App* app, u32 packet)
{
    Arena arena(app);
    return carFileComing(arena, packet, arena.word(kIsHost) == 0);
}

/* 0x49e220: joining a RaceNet game: the session reset and NPS opened, the wait for the host's
 * list, then the versions compared.  The message 0xc2 when any of it does not happen. */
u32 frontend::netsession::joinRaceNet(App* app)
{
    Arena arena(app);
    constexpr u32 kFailed = 0xc2;
    ea::networkReset(arena.app(), 1);
    arena.setWord(kIsHost, 0);
    arena.setWord(kThisMachine, 0xfffe);
    arena.setWord(kMachineCount, 0);
    const u32 started = hostStart(app);
    if (started == 0)
        return started;
    while (arena.word(kSetupDirty) == 0)
    {
        if (hostGone(app) != 0 || arena.word(kSessionOver) != 0)
        {
            frontend::dialogs::messageById(app, kFailed);
            arena.setWord(kSessionOver, 1);
            ea::networkClosed(arena.app());
            return 0;
        }
    }
    arena.setDword(kLinkKind, arena.dword(kSetupOther));
    if (compareVersions(app, 0) == 0)
    {
        // The game's code hands it 1 as a second argument, which it does not read.
        frontend::dialogs::messageById(app, kFailed);
        arena.setWord(kSessionOver, 1);
        ea::networkClosed(arena.app());
        return 0;
    }
    return 1;
}

/* 0x4a6c40, packet 4: the barrier a machine has come to.  The host notes it against that
 * machine; a client takes it as the host's, and 12 as the host having given up on it. */
u32 frontend::netsession::barrierPacket(App* app, u32 from, u32 packet)
{
    Arena arena(app);
    constexpr u32 kGaveUp = 0xc;
    if (arena.word(kIsHost) != 0)
    {
        enter(arena, kBarrierLock);
        const u32 machine = widened(ea::machineOf(app, from));
        if (s32(machine) >= 0)
        {
            arena.setWord(kMachineBarriers + machine * 2, arena.word(packet + 2));
        }
        return leave(arena, kBarrierLock);
    }
    if (arena.word(packet + 2) == kGaveUp)
    {
        if (arena.word(kSessionOver) == 0)
        {
            arena.setWord(kSessionFailed, 1);
            arena.setWord(kSessionOver, 1);
        }
        return from;
    }
    enter(arena, kBarrierLock);
    arena.setWord(kHostBarrier, arena.word(packet + 2));
    return leave(arena, kBarrierLock);
}

/* 0x4f4c70, NET_getservices: a function called with each service there is, and what
 * goes to it, how big its room is.  A service with its own list is asked for it. */
u32 frontend::netsession::getServices(App* app, u32 callback, u32 one, u32 two, u32 room)
{
    Arena arena(app);
    constexpr u32 kServiceCount = 0x566de4, kServiceNames = 0x9f25d0, kServiceTables = 0x9f25b0;
    constexpr u32 kBigEnough = 0x20;
    ea::netCallTraced(arena.app(), 0x54d0c0);
    u32 going = 1;
    if (s32(arena.dword(kServiceCount)) > 0)
    {
        for (u32 i = 0; going != 0;)
        {
            const netid::Kind kind = netid::Kind(arena.dword(kServiceTables + i * 4));
            if (kind == netid::Kind::Tcp)
            {
                going = kindCall(arena, kind, Slot::Lister, { callback, one, two, room }, {});
            }
            else if (room <= kBigEnough)
            {
                const u32 name = netid::recordOf(netid::Kind(arena.dword(kServiceNames + i * 4)));
                // The callback its one caller hands (connect.cpp, kServiceFound): 0x49f200.
                going = connect::serviceFound(app, name + 4, arena.dword(name));
            }
            ++i;
            const u32 count = arena.dword(kServiceCount);
            if (s32(i) >= s32(count))
                break;
        }
    }
    return going;
}

/* 0x4f5b10, the IPX thread, by its state in 0x9f3650: a packet taken off the free list and read
 * off the socket, onto the received list; with none free it waits for one. */
u32 frontend::netsession::ipxThread(App* app)
{
    Arena arena(app);
    constexpr u32 kThreadStarting = 0x9f3650;
    const u32 state = arena.dword(kThreadStarting);
    const u32 event = u32(ea::newAutoEvent(app));
    arena.setDword(kThreadStarting, 0);
    const u32 running = arena.dword(state + 0x20);
    arena.setDword(state + 0x1c, event);
    if (running != 0)
    {
        const u32 freeQueue = state + 0x70, received = state + 0x8c;
        do
        {
            const u32 packet = netlibrary::qpop(app, freeQueue);
            if (packet == 0)
            {
                ea::eventWaited(app, arena.dword(state + 0x1c));
            }
            else if (ipxRecvFrom(app, state, packet) == 0)
            {
                netlibrary::qpush(app, freeQueue, packet);
            }
            else
            {
                netlibrary::qbottom(app, received, packet);
                if (arena.dword(state) != 0)
                {
                    // The callback ipxOpen keeps when handed one: 0x4f53f0, which the IPX gathering's open
                    // (ealibrary::netOpen, through IPX's +0x1c) hands it with the service.
                    servicePoll(app, arena.dword(state + 4), packet + 0xc);
                }
            }
        } while (arena.dword(state + 0x20) != 0);
    }
    const u32 closed = u32(ea::eventClosed(arena.app(), arena.dword(state + 0x1c)));
    arena.setDword(state + 0x1c, 0);
    return closed;
}

/* 0x4f57c0, a game's write: the game, the bytes, how many.  A game opening says who
 * it is, every few writes, before it writes; the tick when it went, 0 when not. */
u32 frontend::netsession::serviceWrite(App* app, u32 game, u32 bytes, u32 size)
{
    Arena arena(app);
    constexpr u32 kOpenTag = 0xea6f706e;
    u32 tag = kGameTag;
    if (s32(arena.dword(game + 0x48)) < 0)
    {
        if (s32(arena.dword(game + 0x48)) >= -4)
        {
            arena.setDword(game + 0x48, arena.dword(game + 0x48) - 1);
        }
        else
        {
            tag = kOpenTag;
            const u32 service = arena.dword(game + 0x4c);
            if (ipxSent(arena, { arena.dword(service + 0xc), game + 0x34, kOpenTag, 0 }, { 0 }) != 0)
                arena.setDword(game + 0x48, 0xffffffff);
        }
    }
    const u32 service = arena.dword(game + 0x4c);
    const u32 sent = ipxSent(arena, { arena.dword(service + 0xc), game + 0x34, tag, bytes }, { size });
    return sent != 0 ? size : 0;
}

/* 0x49f790: whether dial-up networking is there: a network card, or the DLL and a connection
 * of it.  The port hides the modem: without a network card there is no dial-up networking to find. */
u32 frontend::netsession::rasAvailable(App* app)
{
    if (networkThere(app) != 0)
        return 1;
    return rasLoad(app);
}

/* 0x4f6030: whether the socket has anything: the state.  The received queue, then Winsock's
 * count of what waits. */
u32 frontend::netsession::ipxReady(App* app, u32 state)
{
    Arena arena(app);
    if (ea::queueLengthOf(arena.app(), state + 0x8c) != 0)
        return 1;
    const os::net::Result waiting = os::net::waiting(app, arena.dword(state + 0x58));
    // The answer where the log reads it: 0, or -1 when there was none.
    const u32 answer = waiting.ok() ? 0 : u32(-1);
    if (!waiting.ok())
    {
        if (s32(arena.dword(kLogLevel)) >= kEnoughLog)
            netlibrary::host::commEvent(app, 0x54d274, &answer, bytesAt(arena, state + 0x58), 4, 1, 0);
        return 0;
    }
    return waiting.value != 0 ? 1 : 0;
}

/* 0x4a5dd0: NPS let go.  Its session's number (0x55ecb0) starts at -20 and only an NPS open
 * would change it, which never happens on the port: nothing is open. */
u32 frontend::netsession::npsStop(App* app)
{
    return 0;
}

/* 0x4f4bb0: whether two GUIDs, at its two arguments, are the same. */
u32 frontend::netsession::sameGuid(App* app, u32 one, u32 other)
{
    Arena arena(app);
    const u32 first = arena.dword(other);
    if (first != arena.dword(one))
        return 0;
    const u16 second = arena.word(other + 4);
    if (second != arena.word(one + 4) || arena.word(other + 6) != arena.word(one + 6))
        return 0;
    for (u32 i = 0; i < 8; ++i)
    {
        if (arena.byte(one + 8 + i) != arena.byte(other + 8 + i))
            return 0;
    }
    return 1;
}

/* 0x4f5390: which of the services' games a packet is for, the service, the sender's
 * address: -1 for none. */
u32 frontend::netsession::findGame(App* app, u32 service, u32 address)
{
    Arena arena(app);
    if (s32(arena.dword(kGameCount)) <= 0)
        return u32(-1);
    for (u32 i = 0; s32(i) < s32(arena.dword(kGameCount)); ++i)
    {
        const u32 at = i << 5;
        if (service == arena.dword(kGames + 4 + at)
            && u32(ea::netPlayerChecked(app, service, address, arena.dword(kGames + at) + 0x34)) != 0)
            return i;
    }
    return u32(-1);
}

/* 0x49f810: whether the machine has a network: Windows' word for it, or Winsock opening -- a
 * socket made and closed between Winsock's start and its end, which the host's sockets do not
 * need. */
u32 frontend::netsession::networkThere(App* app)
{
    if (os::window::kNetworkPresent)
        return 1;
    const std::optional<os::Handle> socket = os::net::open(app, os::net::Kind::tcp);
    if (!socket)
        return 0;
    os::net::close(app, *socket);
    return 1;
}

/* 0x4c7fd0: a machine's ring of controls emptied, the player; for a local one nothing. */
u32 frontend::netsession::clearRing(App* app, u32 player)
{
    Arena arena(app);
    constexpr u32 kRingControls = 0x7dd110;
    if (s32(player) < s32(arena.dword(kCarCount)))
        return player;
    enter(arena, kInputLock);
    for (u32 i = 0; i < 20; ++i)
        arena.setWord(kRingControls + (player - arena.dword(kCarCount)) * 2 + i * 20, 0);
    return leave(arena, kInputLock);
}

/* 0x4f5a30, a service's listing asked for and answered: the state, whom to, the
 * name asked after.  When it is this game's, the name goes back with its terminator. */
u32 frontend::netsession::ipxAnswerName(App* app, u32 state, u32 whom, u32 name)
{
    Arena arena(app);
    constexpr u32 kNameTag = 0xea737276;
    const u32 differs = crt::strncmp(arena.app(), name, state + 0x26, 0x30);
    if (differs != 0)
        return differs;
    return ipxSend(app, state, whom, kNameTag, name, arena.length(name) + 1);
}

/* 0x49f730: the next one waiting to join, off the ring of 6 at 0x7a01f0, 31 bytes each, to the caller's address. */
u32 frontend::netsession::nextPending(App* app, u32 to)
{
    return host::nextPending(app, bytesAt(Arena(app), to));
}

/* The same into the caller's own kPendingBytes. */
u32 frontend::netsession::host::nextPending(App* app, u8* to)
{
    constexpr u32 kRingAt = 0x7a01e4, kRingCount = 0x7a01ec, kRing = 0x7a01f0;
    constexpr s32 kRingSize = 6;
    const u32 ringAt = app->getMemory<u32>(kRingAt);
    std::memcpy(to, &app->getMemory<u8>(kRing + ringAt * kPendingBytes), kPendingBytes);
    const s32 next = s32(ringAt + 1);
    app->getMemory<u32>(kRingCount) = app->getMemory<u32>(kRingCount) - 1;
    app->getMemory<u32>(kRingAt) = u32(next % kRingSize);
    return u32(next / kRingSize);
}

/* 0x49ee50, as a host's lobby closes: no one else may join: its game shut, unless RaceNet's. */
u32 frontend::netsession::lobbyClose(App* app)
{
    Arena arena(app);
    u32 answer = 0;
    if (arena.word(kIsHost) == 0 || arena.word(kSessionOver) != 0 || arena.dword(0x55e860) == 0 || arena.dword(kSessionStage) != 3)
        return answer;
    if (arena.dword(kLinkKind) != 2)
    {
        // The session's place in the games' table, then what shutting its game answers.
        answer = ea::sessionIndexOf(arena.app(), arena.dword(0x55e71c)) * 11;
        if (arena.dword(0x55e738 + answer * 4) != 0)
            answer = u32(ea::netGameShut(app, 0x7a0390, 0));
    }
    arena.setDword(0x55e710, 0);
    arena.setDword(0x55e860, 0);
    return answer;
}

/* 0x4a5f30: the endpoint of a link's number: 0 for none. */
u32 frontend::netsession::endpointOfLink(App* app, u32 link)
{
    Arena arena(app);
    for (u32 i = 0; i < 8; ++i)
    {
        const u32 at = i * kEndpointSize;
        if (arena.byte(kEndpointLink + at) == link)
            return kEndpoints + at;
    }
    return 0;
}

/* 0x477f60, a race's loading step: its messages cleared, the controls started, and in a network
 * race the settings exchanged, unless asked to stop along the way. */
u32 frontend::netsession::raceLoadStep(App* app)
{
    Arena arena(app);
    clearInputCounts(app);
    raceload::raceSlotsCleared(app);
    frontend::raceloading::stopCheck(app);
    if (u16(frontend::raceloading::stopCheck(app)) == 0)
    {
        controls::raceControlsStarted(app);
    }
    const u32 stop = frontend::raceloading::stopCheck(app);
    if (u16(stop) != 0)
        return stop;
    const u32 kind = gs(arena).raceType;
    const u32 players = gs(arena).playMode;
    if (players == 0 || players == 1 || gs(arena).replayMode != 0)
        return kind;
    return raceSettings(app);
}

/* 0x49b2b0, packet 2: the host's settings, 0x28 bytes, kept for the lobby to take on. */
u32 frontend::netsession::settingsPacket(App* app, u32 packet)
{
    Arena arena(app);
    if (arena.word(kSessionOver) != 0)
        return 0;
    enter(arena, kSetupLock);
    copyBytes(arena, 0x79f8f0, packet, 0x28);
    arena.setWord(kSetupNew, 1);
    return leave(arena, kSetupLock);
}

/* 0x4f5ac0, a walk over the received queue: a packet, the kind and sender asked after:
 * one that is theirs is marked for throwing away. */
u32 frontend::netsession::markPacket(App* app, u32 packet, void* asked)
{
    Arena arena(app);
    const PacketAsk& ask = *static_cast<const PacketAsk*>(asked);
    if (arena.dword(packet + 0x20) == ask.kind)
    {
        bool theirs = ask.service == 0;
        if (!theirs)
        {
            theirs = host::sameNode(&app->getMemory<u8>(packet + 0xc), reinterpret_cast<const u8*>(ask.address));
        }
        if (theirs)
            arena.setDword(packet + 4, 0);
    }
    return 1;
}

/* 0x49ede0, as a host's lobby opens: its game made known, unless RaceNet's. */
u32 frontend::netsession::lobbyOpen(App* app)
{
    Arena arena(app);
    u32 answer = 0;
    if (arena.word(kIsHost) == 0 || arena.word(kSessionOver) != 0 || arena.dword(0x55e860) != 0 || arena.dword(kSessionStage) != 3)
        return answer;
    if (arena.dword(kLinkKind) != 2)
    {
        // The session's place in the games' table, then what opening its game answers.
        answer = ea::sessionIndexOf(arena.app(), arena.dword(0x55e71c)) * 11;
        if (arena.dword(0x55e738 + answer * 4) != 0)
            answer = openGame(app, 0x7a0390);
    }
    arena.setDword(0x55e860, 1);
    return answer;
}

/* 0x4f4e60, NET_killservice: the record, 0 when NET_ does not have it. */
u32 frontend::netsession::killService(App* app, u32 service)
{
    Arena arena(app);
    constexpr u32 kServicesQueue = 0x9f25f0;
    ea::netCallTraced(arena.app(), 0x54d0e0);
    if (ea::queuePositionOf(arena.app(), kServicesQueue, service) == u32(-1))
        return 0;
    const u32 result = kindCall(arena, netid::Kind(arena.dword(service + 4)), Slot::Close, { service, service }, {});
    // The service is the element the queue takes out; 0 is what it gives back for one not there.
    ea::queueRemoved(app, kServicesQueue, service, 0u);
    return result;
}

/* 0x4a69c0: a client's lobby: 1 when the host's list has come since last asked. */
u32 frontend::netsession::clientLobby(App* app)
{
    Arena arena(app);
    if (arena.word(kSetupDirty) == 0)
        return 0;
    enter(arena, kPlayersLock);
    arena.setWord(kSetupDirty, 0);
    leave(arena, kPlayersLock);
    return 1;
}

/* 0x4f5a80, the match of a walk over the received queue: 0 for the packet asked for, not too old. */
u32 frontend::netsession::packetMatch(App* app, u32 packet, const void* asked)
{
    Arena arena(app);
    const PacketAsk& ask = *static_cast<const PacketAsk*>(asked);
    if (s32(arena.dword(kClock) + 0x10) < s32(arena.dword(packet + 4)) || arena.dword(packet + 0x20) != ask.kind)
        return 1;
    return host::sameNode(reinterpret_cast<const u8*>(ask.address), &app->getMemory<u8>(packet + 0xc)) ? 1 : 0;
}

/* 0x4a6470, an endpoint's call when its machine is lost: the host notes which, on a client the
 * session is over. */
u32 frontend::netsession::endpointLost(App* app, u32 endpoint)
{
    Arena arena(app);
    arena.setWord(kSetupDirty, 1);
    if (arena.dword(kSessionStage) == 3 && arena.word(kIsHost) != 0)
    {
        const u32 machine = widened(ea::machineOf(app, endpoint));
        if (s32(machine) > -1)
            ea::machineLeftAnnounced(arena.app(), machine);
        return 0;
    }
    arena.setWord(kSessionFailed, 1);
    arena.setWord(kSessionOver, 1);
    return 0;
}

/* 0x4f5ba0, IPX's start: Winsock 1.1 opened; the most a datagram may be, 0x2000 unless it says.
 * The host's sockets need no start: it always opens. */
u32 frontend::netsession::ipxStartup(App* app)
{
    // The code reads the largest datagram from WSAStartup's WSADATA (iMaxUdpDg, +0x188 of its
    // frame); the host tells of none (0, as netlibrary's kMaxPacket), so the code's own 0x2000.
    return 0x2000;
}

/* 0x49e320: one more waiting to join: who, its link. */
u32 frontend::netsession::pendingAdd(App* app, u32 who, u32 link)
{
    Arena arena(app);
    // The peer's address, which enqueuePeer copies 0x14 bytes of: only the first is set.
    u8 peer[0x14] = {};
    constexpr u32 kStartWanted = 0x55e710, kAcceptCount = 0x7a01e0;
    peer[0] = u8(link);
    if (arena.dword(kStartWanted) != 0)
        return 0;
    const u32 count = arena.dword(kAcceptCount);
    if (s32(count) >= 7)
        return 0;
    arena.setDword(kAcceptCount, count + 1);
    frontend::connect::host::enqueuePeer(app, who, peer);
    return 1;
}

/* 0x4c4190, a packet of what the host's race says, 0x14 bytes. */
u32 frontend::netsession::statusPacket(App* app, u32 packet)
{
    Arena arena(app);
    copyBytes(arena, 0x7d3650, packet, 0x14);
    arena.setWord(0x7a22a2, 1);
    return 0x14;
}

/* 0x4f5230: NET_'s two lists and its exit, once. */
u32 frontend::netsession::servicesReady(App* app)
{
    Arena arena(app);
    constexpr u32 kServicesUp = 0x566df4;
    const u32 up = arena.dword(kServicesUp);
    if (up != 0)
        return 0;
    netlibrary::qinit(app, 0x9f2628, netid::QueuePriority::Default, 0);
    netlibrary::qinit(app, 0x9f260c, netid::QueuePriority::Default, 0);
    const u32 result = frontend::ealibrary::atexitJump(app, &frontend::netsession::closeServices);
    arena.setDword(kServicesUp, 1);
    return result;
}

/* 0x4f5fe0: whether two addresses, at its two arguments, have the same 8 bytes from their +4. */
u32 frontend::netsession::sameNode(App* app, u32 first, u32 second)
{
    return host::sameNode(&app->getMemory<u8>(first), &app->getMemory<u8>(second)) ? 1 : 0;
}

/* The same for two addresses the caller holds. */
bool frontend::netsession::host::sameNode(const u8* first, const u8* second)
{
    for (u32 i = 4; i < 12; ++i)
        if (first[i] != second[i])
            return false;
    return true;
}

/* 0x49ec70, each frame: the machines the host has marked as going, 2, dropped and marked gone, 1. */
u32 frontend::netsession::dropGone(App* app)
{
    Arena arena(app);
    // What the last connection dropped answers, 0 when none was.
    u32 answer = 0;
    for (u32 machine = 1; s32(machine) < s32(gs(arena).racerCount); ++machine)
    {
        if (arena.word(kMachineGone + machine * 2) != 2)
            continue;
        answer = u32(ea::connectionDropped(arena.app(), arena.dword(kMachineLinks + machine * 4)));
        arena.setWord(kMachineGone + machine * 2, 1);
    }
    return answer;
}

/* 0x49fb10: whether dial-up networking's DLL and all its functions are there. */
u32 frontend::netsession::rasLoaded(App* app)
{
    Arena arena(app);
    for (const u32 place : { 0x7a05c0u, 0x7a05c8u, 0x7a05ccu, 0x7a05d0u, 0x7a05d4u, 0x7a05d8u, 0x7a05dcu })
        if (arena.dword(place) == 0)
            return 0;
    return 1;
}

/* 0x4f5900: a sockaddr_ipx to everyone: the port, where it goes.  The code's after: past
 * the port's two bytes (its memmove's). */
u32 frontend::netsession::portToSockaddr(App* app, u32 port, u32 to)
{
    host::portToSockaddr(port, bytesAt(Arena(app), to));
    return to + 0xe;
}

/* The same into a caller's own bytes. */
void frontend::netsession::host::portToSockaddr(u32 port, u8* to)
{
    constexpr u16 kAfIpx = 6;
    putWord(to, kAfIpx);
    std::memset(to + 2, 0, 4);
    std::memset(to + 6, 0xff, 6);
    std::memcpy(to + 0xc, &port, 2);
}

/* 0x49edb0, the packet of which machines have gone: 16 bytes after its two. */
u32 frontend::netsession::gonePacket(App* app, u32 packet)
{
    Arena arena(app);
    copyBytes(arena, kMachineGone, packet + 2, 0x10);
    return 0x10;
}

/* 0x4f58c0: NET_'s address made a sockaddr_ipx: the address, where it goes.  The answer
 * after: past the socket's two bytes (its last memmove's, the two never overlapping). */
u32 frontend::netsession::toSockaddr(App* app, u32 from, u32 to)
{
    const Arena arena(app);
    host::toSockaddr(bytesAt(arena, from), bytesAt(arena, to));
    return to + 0xe;
}

/* The same between a caller's own bytes. */
void frontend::netsession::host::toSockaddr(const u8* from, u8* to)
{
    constexpr u16 kAfIpx = 6;
    std::memmove(to + 2, from, 4);
    std::memmove(to + 6, from + 4, 6);
    std::memmove(to + 0xc, from + 0xa, 2);
    putWord(to, kAfIpx);
}

/* 0x4a64c0, an endpoint's time-out: a host waiting on someone joining past their time, or the
 * game stopping. */
u32 frontend::netsession::endpointTimedOut(App* app)
{
    Arena arena(app);
    if (arena.word(kIsHost) != 0 && arena.dword(kSessionStage) == 3
        && s32(arena.dword(kTicks)) > s32(arena.dword(0x55e714)))
        return 1;
    return arena.byte(0x564819) != 0 ? 1 : 0;
}

/* 0x4c7f90, packet 12: a car's times, 0xc0 bytes into it; the host passes it on. */
u32 frontend::netsession::resultsPacket(App* app, u32 packet)
{
    Arena arena(app);
    const u32 player = arena.byte(packet + 1);
    const u32 car = player < kMostCars ? arena.dword(kCarsByPlayer + player * 4) : 0;
    if (car == 0)
    {
        packetRefused(12);
        return 0;
    }
    const u32 copied = moved(arena, packet + 4, car + 0x224, 0xc0);
    if (arena.word(kIsHost) == 0)
        return copied;
    return sendLeaving(app, 0, packet, 0xc4);
}

/* 0x4c8310, this machine's controls for its packet, where they go: its car's steering cut to
 * an integer, then its pressed keys.  Eax is left as it came. */
u32 frontend::netsession::packControls(App* app, u32 out)
{
    Arena arena(app);
    const u32 player = gs(arena).localPlayer;
    // fld dword, then 0x4dfd56 (__CHP) and fistp: cut towards zero.
    const nfs::Float lateral = nfs::Float(arena.floatAt(arena.dword(kCars + player * 4) + 0x7c0));
    const std::int32_t steering =
        fp::toInteger<nfs::s32>(crt::chop(app, double(lateral)));
    arena.setWord(out, u16(u32(steering)));
    arena.setWord(out + 2, arena.word(arena.dword(kCars + player * 4) + 8));
    return out;
}

/* 0x4f5880: a sockaddr_ipx made NET_'s address: the sockaddr, where it goes.  The answer
 * after: past the socket's two bytes (its last memmove's, the two never overlapping). */
u32 frontend::netsession::fromSockaddr(App* app, u32 from, u32 to)
{
    const Arena arena(app);
    host::fromSockaddr(bytesAt(arena, from), bytesAt(arena, to));
    return to + 0xc;
}

/* The same between a caller's own bytes. */
void frontend::netsession::host::fromSockaddr(const u8* from, u8* to)
{
    std::memmove(to, from + 2, 4);
    std::memmove(to + 4, from + 6, 6);
    std::memmove(to + 0xa, from + 0xc, 2);
}

/* 0x49e2e0: hosting a RaceNet game: the session reset and NPS opened. */
u32 frontend::netsession::hostRaceNet(App* app)
{
    Arena arena(app);
    ea::networkReset(arena.app(), 1);
    arena.setWord(kIsHost, 1);
    arena.setWord(kThisMachine, 0);
    arena.setWord(kMachineCount, 1);
    return hostStart(app) != 0 ? 1 : 0;
}

/* 0x4c81c0, in a network race with one local player on odd ticks: what has come in taken. */
u32 frontend::netsession::takeInputsOnTick(App* app, u32 tick)
{
    Arena arena(app);
    const u32 players = gs(arena).playMode;
    if (s32(gs(arena).replayMode) > 1 || players == 1 || players == 0 || gs(arena).networkGame == 0 || (tick & 1) == 0)
        return tick;
    return takeInputs(app, tick);
}

/* 0x4f4c10, at the game's exit: every service NET_ has killed, and its queue freed. */
void frontend::netsession::exitNet(App* app)
{
    Arena arena(app);
    constexpr u32 kReady = 0x566de8, kServicesQueue = 0x9f25f0;
    if (arena.dword(kReady) == 0)
        return;
    for (;;)
    {
        const u32 service = u32(ea::queueElementAt(app, kServicesQueue, 0));
        if (service == 0)
            break;
        killService(app, service);
    }
    ea::queueLockFreed(arena.app(), kServicesQueue);
    arena.setDword(kReady, 0);
}

/* A packet of `kind` that cannot be used -- a number in it past its table, too few bytes, or come when or
 * where none is awaited -- dropped: said in the log, once for each kind. */
void frontend::netsession::packetRefused(u32 kind)
{
    static u32 s_said = 0;
    const u32 bit = u32(1) << (kind & 31);
    if ((s_said & bit) != 0)
        return;
    s_said |= bit;
    SDL_Log("[NET] packet kind %u refused", unsigned(kind));
}

/* 0x4a6440, an endpoint's receive: a packet by its first byte, 0 to 18, to its handler, while the session
 * lasts. */
u32 frontend::netsession::dispatchPacket(App* app, u32 from, u32 packet, u32 size)
{
    Arena arena(app);
    constexpr u32 kPacketKinds = 0x13;
    // The shortest is a kind and one byte.  An empty one has no kind to read, and the kinds that count the
    // bytes after it would count from -1.
    if (size < 2)
    {
        packetRefused(size != 0 ? arena.byte(packet) : 0);
        return 1;
    }
    const u8 kind = arena.byte(packet);
    if (arena.word(kSessionOver) == 0 && kind < kPacketKinds)
    {
        // The handler takes what this one was handed, the kind as a fourth word.
        packetCall(arena, kind, { from, packet, size, kind });
    }
    return 1;
}

/* 0x4c7e50: packet 13's first two bytes sent, the player in its low byte. */
u32 frontend::netsession::sendPlayerGone(App* app, u32 player)
{
    const u8 packet[2] = { 0xd, u8(player) };
    return ea::host::packetAnswer(app, 0u, packet, 2);
}

/* 0x49fc50: dial-up networking's DLL let go and its functions forgotten (there is none). */
u32 frontend::netsession::rasFree(App* app)
{
    // No DLL was ever loaded (rasLoad), so there is none to let go.
    NFS2_USE(app);
    return 0;
}

/* 0x4a65b0, while a client waits for the host: the system let run, and whether it has timed
 * out; with the game stopping it stays here until the other thread is through. */
u32 frontend::netsession::hostGone(App* app)
{
    Arena arena(app);
    constexpr u32 kGameQuits = 0x564819;
    port::stream::runDueTasks(app, 0u);
    const u32 gone = endpointTimedOut(app);
    if (gone != 0)
    {
        while (arena.byte(kGameQuits) != 0)
            app->safepoint();
    }
    return gone;
}

/* 0x4f5850: a service's call to send, by its table: the game, the service. */
u32 frontend::netsession::sendQueued(App* app, u32 game, u32 first, u32 second, u32 service)
{
    Arena arena(app);
    if (game != 0)
    {
        arena.setDword(game + 0x48, 0);
        arena.setDword(game + 0x4c, service);
    }
    return kindCall(arena, netid::Kind(arena.dword(service + 4)), Slot::OpenNetwork, { service, game, first, second }, {});
}

/* 0x49a490: the session's three locks made and the players' records emptied. */
u32 frontend::netsession::makeLocks(App* app)
{
    Arena arena(app);
    arena.setDword(kSetupLock, u32(ea::newLock(app)));
    arena.setDword(kPlayersLock, u32(ea::newLock(app)));
    arena.setDword(kBarrierLock, u32(ea::newLock(app)));
    return ea::clearBytes(arena.app(), kPlayerRecords, 0x300u);
}

/* 0x4a5ef0, NPS's callback with a packet, on the stack: its link, its data, its size: to that
 * link's endpoint's receive. */
u32 frontend::netsession::npsReceived(App* app, u32 /*s0*/, u32 /*s1*/, u32 link, u32 /*s3*/, u32 data, u32 size)
{
    Arena arena(app);
    const u32 endpoint = endpointOfLink(app, link);
    if (endpoint == 0)
        return 0;
    return handlerCall(app, netid::Handler(arena.dword(endpoint + 0x20)), endpoint, data, size & 0xffff);
}

/* 0x4f5bf0: Winsock closed: 1 when it did.  The host's sockets have nothing to let go. */
u32 frontend::netsession::winsockClose(App* app)
{
    return 1;
}

/* 0x4f6010: the socket's own address, 20 bytes, to the address handed. */
u32 frontend::netsession::ipxOwnAddress(App* app, u32 state, u32 to)
{
    Arena arena(app);
    copyBytes(arena, to, state + 0x5c, 20);
    return 1;
}

namespace
{

/* NET_'s calls, each to the service's table by its place, what it was called with going on (the
 * service first, then the three words handed over). */
u32 callThroughTable(Arena& arena, u32 service, u32 name, Slot slot, u32 second, u32 third, u32 fourth)
{
    ea::netCallTraced(arena.app(), name);
    return kindCall(arena, netid::Kind(arena.dword(service + 4)), slot, { service, second, third, fourth }, {});
}

}  // namespace

u32 frontend::netsession::getGames(App* app, u32 service, u32 callback, u32 lookFor, u32 byte)
{
    Arena arena(app);
    return callThroughTable(arena, service, 0x54d0f0, Slot::GetGames, callback, lookFor, byte);
}

/* The joiner gets the service as a fourth word too. */
u32 frontend::netsession::setGame(App* app, u32 service, u32 endpoint, u32 byte, u32 /*kept*/)
{
    Arena arena(app);
    return callThroughTable(arena, service, 0x54d100, Slot::SetGame, endpoint, byte, service);
}

u32 frontend::netsession::newGame(App* app, u32 service, u32 name, u32 byte, u32 handler)
{
    Arena arena(app);
    return callThroughTable(arena, service, 0x54d11c, Slot::NewGame, name, byte, handler);
}

u32 frontend::netsession::openGame(App* app, u32 service)
{
    Arena arena(app);
    ea::netCallTraced(arena.app(), 0x54d148);
    // The kind's number is in the fourth place of the call, where the code leaves its table.
    const u32 kind = arena.dword(service + 4);
    return kindCall(arena, netid::Kind(kind), Slot::Reopen, { service, service, 0, kind }, {});
}

/* 0x4f5050: a service's poll through its table, when it has one; the service's record, the
 * three words as they came. */
u32 frontend::netsession::servicePollCall(App* app, u32 service, u32 first, u32 second, u32 third)
{
    Arena arena(app);
    // Of the two kinds the service's +8 can be, only TCP's has a lookup: 0x4f7670.
    if (netid::Kind(arena.dword(service + 8)) != netid::Kind::Tcp)
        return 0;
    return ealibrary::tcpResolve(app, arena.dword(service + 0xc), first, second, third);
}

/* 0x4f56e0: whether a game's service is up, and what it can take: 0x566e20's word when it is. */
u32 frontend::netsession::serviceRoom(App* app, u32 game)
{
    Arena arena(app);
    // A game's service is IPX's (see ipxSent): its +0x4c is 0x4f5fd0.
    const u32 up = answerYes(app);
    return up != 0 ? u32(arena.word(0x566e20)) : 0;
}

/* 0x4f5700: a game's service asked through its table's +0x50. */
u32 frontend::netsession::serviceAsk(App* app, u32 game)
{
    Arena arena(app);
    const u32 service = arena.dword(game + 0x4c);
    // A game's service is IPX's (see ipxSent): its +0x50 is 0x4f6030.
    return ipxReady(app, arena.dword(service + 0xc));
}

/* 0x4f5fa0: the game's name kept, 0x30 bytes at most, and given to the socket's key: the
 * state, the name. */
u32 frontend::netsession::ipxSetName(App* app, u32 state, u32 name)
{
    Arena arena(app);
    crt::strncpy(arena.app(), state + 0x26, name, 0x30);
    return netlibrary::ipxBroadcastOpen(app, arena.dword(state + 0x58));
}

/* 0x477fd0, a race's loading step: its music prepared, outside a replay. */
u32 frontend::netsession::raceMusicStep(App* app)
{
    Arena arena(app);
    if (gs(arena).installIsRemote != 0)
        return 0;
    // The race's music picked for the track.
    port::raceMusicPrepared(app, gs(arena).track);
    return frontend::raceloading::stopCheck(app);
}

/* 0x49f680: whether nobody waits to join. */
u32 frontend::netsession::pendingEmpty(App* app)
{
    Arena arena(app);
    return arena.dword(0x7a01ec) != 0 ? 0 : 1;
}

/* 0x4f5f50: the socket's port number, in the machine's order, out of the state's network order. */
u32 frontend::netsession::ipxPort(App* app, u32 state)
{
    Arena arena(app);
    const u32 value = arena.dword(state + 0x24);
    const u32 swapped = (value >> 24) | ((value >> 8) & 0xff00u) | ((value << 8) & 0xff0000u) | (value << 24);
    return swapped >> 16;
}

/* 0x4c45d0: the controls' two counts cleared. */
u32 frontend::netsession::clearInputCounts(App* app)
{
    Arena arena(app);
    arena.setDword(0x7d368c, 0);
    arena.setDword(0x7d3690, 0);
    return 0;
}

/* 0x4c8350, a packet's controls unpacked, the packed, the room: the steering as a float,
 * the keys pressed zero extended. */
u32 frontend::netsession::unpackControls(App* app, u32 packed, u32 out)
{
    return host::unpackControls(app, packed, bytesAt(Arena(app), out));
}

/* The same into the caller's own bytes. */
u32 frontend::netsession::host::unpackControls(App* app, u32 packed, u8* out)
{
    const float steering = float(nfs::Float(nfs::s32(std::int16_t(app->getMemory<u16>(packed)))));
    std::memcpy(out, &steering, 4);
    const u32 keys = app->getMemory<u16>(packed + 2);
    putDword(out + 4, keys);
    return keys;
}

/* 0x4f5110, the low timer's poll: NET_'s services walked. */
u32 frontend::netsession::pollServices(App* app)
{
    Arena arena(app);
    return netlibrary::qiterate(app, 0x9f2628, [](App* app, u32 service, u32) { return frontend::netsession::pollOne(app, service); }, 0);
}

/* 0x4f56c0: whether a game is listed and its service still has any. */
u32 frontend::netsession::gameListed(App* app, u32 game)
{
    Arena arena(app);
    if (arena.dword(game + 0x48) != 0 && arena.dword(arena.dword(game + 0x4c) + 0x9c) != 0)
        return 1;
    return 0;
}

/* 0x4f5f70: a key asked of the socket's library: the state, the room. */
u32 frontend::netsession::ipxKey(App* app, u32 state, u32 room)
{
    Arena arena(app);
    return netlibrary::ipxStartServer(app, state, state + 0x5c, room);
}

namespace
{

/* 0x49b500 and 0x49b520: a chunk of a car's file: past its kind byte, the packet and its size. */
u32 carFileChunk(Arena& arena, u32 packet, u32 size)
{
    constexpr u32 kFileDone = 0x55e5bc;
    return u32(load::carpChunkReceived(arena.app(), kFileDone, packet + 1, size - 1));
}

}  // namespace

u32 frontend::netsession::carChunkToHost(App* app, u32 packet, u32 size)
{
    Arena arena(app);
    return carFileChunk(arena, packet, size);
}

u32 frontend::netsession::carChunkToClient(App* app, u32 packet, u32 size)
{
    Arena arena(app);
    return carFileChunk(arena, packet, size);
}

/* 0x4a6410: an endpoint's handlers: lost, receive and time-out. */
u32 frontend::netsession::endpointHandlers(App* app, u32 endpoint)
{
    Arena arena(app);
    arena.setDword(endpoint + 0x18, u32(netid::Handler::Lost));
    arena.setDword(endpoint + 0x20, u32(netid::Handler::Receive));
    arena.setDword(endpoint + 0x1c, 0);
    arena.setDword(endpoint + 0x14, u32(netid::Handler::TimedOut));
    return endpoint;
}

/* 0x4a6df0, packet 0: the host's version, 0x28 bytes after its kind. */
u32 frontend::netsession::versionPacket(App* app, u32 packet)
{
    Arena arena(app);
    return moved(arena, packet + 1, 0x55ed08, 0x28);
}

/* 0x4c7e80, the packet that a player has left: its car marked as gone. */
u32 frontend::netsession::playerLeftPacket(App* app, u32 packet)
{
    Arena arena(app);
    const u32 player = arena.byte(packet + 1);
    const u32 car = player < kMostCars ? arena.dword(kCarsByPlayer + player * 4) : 0;
    if (car == 0)
    {
        packetRefused(13);
        return 0;
    }
    arena.setDword(car + 0x2c4, 3);
    return 0;
}

/* 0x4f50c0, at the game's exit: the services' connections undone and NET_'s two lists freed. */
void frontend::netsession::closeServices(App* app)
{
    Arena arena(app);
        if (arena.dword(0x566df4) == 0)
        return;
    ea::connectionsRestored(arena.app());
    ea::queueLockFreed(arena.app(), 0x9f2628);
    ea::queueLockFreed(arena.app(), 0x9f260c);
}

/* 0x4f50f0: one of NET_'s services polled when its table has a poll. */
u32 frontend::netsession::pollOne(App* app, u32 service)
{
    Arena arena(app);
    const netid::Layer layer = netid::Layer(arena.dword(service + 4));
    if (netid::layerTurns(layer))
        connectionTurn(arena, layer, service);
    return 1;
}

/* 0x4a5af0: this machine's link, the low byte of the NPS state's first word. */
u32 frontend::netsession::thisLink(App* app)
{
    Arena arena(app);
    return arena.byte(0x7a20a0);
}

/* 0x4f5fc0: the game's name forgotten. */
u32 frontend::netsession::ipxForgetName(App* app, u32 state)
{
    Arena arena(app);
    arena.setByte(state + 0x26, 0);
    return 1;
}

/* An endpoint's function by its number (what endpointHandlers and serviceCall store at +0x14, +0x18 and
 * +0x20): its turn, its loss, its receive, or the default that does nothing.  `data` and `length` are the packet a
 * receive is handed. */
u32 frontend::netsession::handlerCall(App* app, netid::Handler handler, u32 endpoint, u32 data, u32 length)
{
    switch (handler)
    {
    case netid::Handler::TimedOut:
        return endpointTimedOut(app);
    case netid::Handler::Lost:
        return endpointLost(app, endpoint);
    case netid::Handler::Receive:
        return dispatchPacket(app, endpoint, data, length);
    case netid::Handler::Nothing:
        return answerNo(app);
    case netid::Handler::None:
        break;
    }
    return 0;
}

/* 0x4f5fd0: nothing to do, a service's table's "yes". */
u32 frontend::netsession::answerYes(App* app)
{
    return 1;
}

/* 0x4f50b0: nothing to do, a record's default for what it was not given. */
u32 frontend::netsession::answerNo(App* app)
{
    return 0;
}

/* 0x4f5f90: on to 0x512d70, a service's table's jump. */
u32 frontend::netsession::ipxJump(App* app)
{
    Arena arena(app);
    return netlibrary::ipxStopServer(app);
}

}  // namespace nfs3hp
