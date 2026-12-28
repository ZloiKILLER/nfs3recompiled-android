#include "native_frontend_raceloading.h"
#include "port_fields.h"
#include "native_load_carmodels.h"
#include "native_load_saves.h"
#include "native_ai_race.h"
#include "crt.h"
#include "native_ea_net.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_aiplan.h"
#include "native_collide.h"
#include "native_decompiled.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend.h"
#include "native_frontend_fx.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_menustart.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_netsession.h"
#include "native_frontend_rendersky.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_showcase.h"
#include "native_frontend_simroad.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_simeffects.h"
#include "native_frontend_racetick.h"
#include "native_handling.h"
#include "native_load_cardb.h"
#include "native_graphics.h"
#include "native_raceload.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "native_render.h"
#include "port_hud.h"
#include "port_view.h"
#include <nfs3hp.h>
#include <game_float.h>
#include <SDL3/SDL.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "race_float.h"

/* What a race's loading does around the track and the cars' files, decompiled:
 *
 *   the cast         who is in the race: the players, the opponents, the cops and the
 *                    traffic, each an entry of the table at 0x6fd52c, chosen from the
 *                    race's seed so that every machine of a network game agrees;
 *   the cars in it   a car's lists, its reset, the free place beside the road;
 *   the car list     the lists the car menus filter, kept cars freed and removed;
 *   kept files       a saved race's cars by their ids, the replay read with the
 *                    settings kept, a copy of a file, room on the disk;
 *   the horizon      the sizes of the sixteen pieces of the sky's horizon;
 *   small steps      the loader's calls in their order, each followed by the check for
 *                    a stop asked for.
 *
 * All of the game's state stays in arena memory.  What each function leaves in eax and
 * in the registers it does not save is kept.
 *
 * Each function a typed core in frontend::raceloading (native_frontend_raceloading.h), its locals C++'s;
 * arena room only where a callee still takes an address in the game's memory.  It calls the
 * typed cores of this and the other files as C++. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

namespace
{

using fe::Arena;
using Float = nfs::Extended;
using nfs::u32;
using nfs::s32;

// The game's functions, by address.

// The cast, each player's settings and the kinds of race.
constexpr u32 kNetworkCounts = 0x7a2274;     // the words at +2, the players, and +4, the first's seat
constexpr u32 kDefaultTuning = 0x55d024;     // seven floats
constexpr u32 kNoExtras = 0x56448c;          // three words
constexpr u32 kRaceFlags = 0x55eb2e;         // kRaceFlagAllCops, the developer's all cops race
constexpr std::uint8_t kRaceFlagAllCops = 0x20;
constexpr u32 kLastRandomColour = 0x679000;

/* An entry of the cast. */
constexpr u32 kEntrySize = 0x6c;
constexpr u32 kEntryPlace = 0x10;
constexpr u32 kEntryCar = 0x14;
constexpr u32 kEntryKind = 0x18;             // bits: 1 a person, 2 an opponent, 4 traffic, 8 a cop
constexpr u32 kEntryKindOfDriver = 0x1c;
constexpr u32 kEntryColour = 0x20;           // four bytes
constexpr u32 kEntryName = 0x34;             // 11 characters
constexpr u32 kEntryTuning = 0x40;           // seven floats
constexpr u32 kEntryExtras = 0x5c;           // three words
constexpr u32 kEntryFlag8 = 0x68;
constexpr std::uint8_t kEntryIsCop = 8;

u32 entryAt(u32 place)
{
    return SETTINGS_ADDRESS(entries) + place * kEntrySize;
}

/* The game's data a name of the settings block may point into: an entry of the cast, a player's
 * settings.  placeAt finds the block wherever it is kept, else the arena. */
u32 getd(const Arena& arena, u32 address)
{
    return placeAt<u32>(arena.app(), address);
}

void putd(Arena& arena, u32 address, u32 value)
{
    placeAt<u32>(arena.app(), address) = value;
}

std::uint8_t getb(const Arena& arena, u32 address)
{
    return placeAt<std::uint8_t>(arena.app(), address);
}

void putb(Arena& arena, u32 address, std::uint8_t value)
{
    placeAt<std::uint8_t>(arena.app(), address) = value;
}

/* A double of the game's constants, as fld and fmul qword read it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

float floatOf(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* What a jump after `fcom a, b; fnstsw ax; sahf` reads: jb, and jbe.  Unordered sets
 * every flag, so it counts as both. */
bool isBelow(nfs::u16 status)
{
    return (status & 0x100) != 0;
}

bool isBelowOrEqual(nfs::u16 status)
{
    return (status & 0x4100) != 0;
}

/* rep movsd: forwards, a dword at a time. */
void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

/* A word in arena memory, sign extended: what `mov eax, [address - 2]; sar eax, 16` gives. */
s32 signedWord(const Arena& arena, u32 address)
{
    return s32(std::int16_t(arena.word(address)));
}

/* ---------------------------------------------------------------------------
 * The cast
 * ------------------------------------------------------------------------- */

constexpr u32 kUsedCounts = 0x678c00;        // per kind of choice, 256 bytes: how often each was chosen
constexpr u32 kSeedBytes = 0x552938;         // 256 bytes, the race's numbers
constexpr u32 kClassSizes = 0x5555f8;        // how many cars in each of four classes
constexpr u32 kClassCars = 0x5552d8;         // [class][50] of records, by class
constexpr u32 kClassCarIdOffset = 0x31c;

/* A network player's entry, its car set by the network. */
void entryFromNetwork(nfs::App* app, Arena& arena, u32 entry)
{
    putd(arena, entry + kEntryKind, 1);
    copyDwords(arena, entry + kEntryTuning, kDefaultTuning, 7);
    const u32 flag = frontend::raceloading::carIsKept(app, getd(arena, entry + kEntryCar));
    putd(arena, entry + kEntryFlag8, flag);
}

/* The four sides, from the race's numbers at the stage's four places. */
constexpr u32 GameSettings::* kSides[4] = { &GameSettings::backwards, &GameSettings::mirrored, &GameSettings::night, &GameSettings::weather };

void chooseSides(nfs::App* app, Arena& arena, s32 stage)
{
    const u32 base = u32(stage) * 4;
    for (u32 i = 0; i < 4; ++i)
        gameSettings(arena).*kSides[i] = u32(s32(frontend::raceloading::rosterSeedByte(app, base + i)) % 2);
}

void noSides(Arena& arena)
{
    for (u32 i = 0; i < 4; ++i)
        gameSettings(arena).*kSides[i] = 0;
}

void clearCounts(Arena& arena)
{
    for (u32 GameSettings::*count : { &GameSettings::racerCount, &GameSettings::humanCount, &GameSettings::copCount,
                                        &GameSettings::opponentCount, &GameSettings::pursuerCount, &GameSettings::trafficCount,
                                        &GameSettings::entryCount })
        gameSettings(arena).*count = 0;
}

/* The default tuning and no extras, as the cast's computer-driven entries have them. */
void copyDefaultsAndExtras(Arena& arena, u32 entry)
{
    copyDwords(arena, entry + kEntryTuning, kDefaultTuning, 7);
    copyDwords(arena, entry + kEntryExtras, kNoExtras, 3);
}

/* A random colour number, as the all-cops race has it: never 0, 2 or 3. */
u32 allCopsColour(Arena& arena)
{
    for (;;)
    {
        const u32 random = crt::rand(arena.app());
        const u32 colour = random & 7;
        if (colour != 0 && colour != 2 && colour != 3)
            return colour;
    }
}

}

/* 0x473340: nothing chosen yet. */
nfs::u32 frontend::raceloading::rosterClearUsed(App* app)
{
    Arena arena(app);
    return ea::clearBytes(arena.app(), kUsedCounts, 0x400);
}

/* 0x473360: eax the kind of choice, edx which of the race's numbers, ebx how many there
 * are: the least chosen of them from that number on, marked chosen; in edx as well. */
nfs::u32 frontend::raceloading::rosterPickLeastUsed(App* app, u32 kind, u32 index, u32 spanWord)
{
    Arena arena(app);
    const s32 span = s32(spanWord);
    const s32 start = s32(rosterSeedByte(app, index)) % span;
    const u32 counts = kUsedCounts + (kind << 8);
    s32 pick = start;
    s32 level = 0;
    while (level < s32(getb(arena, counts + u32(pick))))
    {
        pick = (pick + 1) % span;
        if (pick == start)
            ++level;
    }
    putb(arena, counts + u32(pick), std::uint8_t(getb(arena, counts + u32(pick)) + 1));
    return u32(pick);
}

/* 0x4733b0: eax the kind of choice, edx the one to mark. */
nfs::u32 frontend::raceloading::rosterMarkUsed(App* app, u32 kind, u32 pick)
{
    Arena arena(app);
    const u32 row = kind << 8;
    putb(arena, pick + row + kUsedCounts, std::uint8_t(getb(arena, pick + row + kUsedCounts) + 1));
    return row;
}

/* 0x4734d0: an opponent's car: a car of the class chosen, or the one car chosen. */
nfs::u32 frontend::raceloading::rosterPickOpponentCar(App* app, u32 index)
{
    Arena arena(app);
    const u32 chosen = gameSettings(arena).opponentClass;
    if (s32(chosen) >= 4)
        return chosen - 4;
    const u32 pick = rosterPickLeastUsed(app, 1u, index, getd(arena, kClassSizes + 4 * chosen));
    const u32 classNow = gameSettings(arena).opponentClass;
    const s32 inClass = s32(getd(arena, kClassSizes + 4 * classNow));
    const u32 car = carInClass(app, u32(s32(pick) % inClass), classNow);
    const s32 inClassNow = s32(getd(arena, kClassSizes + 4 * gameSettings(arena).opponentClass));
    rosterMarkUsed(app, 1u, u32(s32(pick) % inClassNow));
    return car;
}

/* 0x473550: an opponent's driver, of seven. */
nfs::u32 frontend::raceloading::rosterPickOpponentDriver(App* app, u32 index)
{
    Arena arena(app);
    return rosterPickLeastUsed(app, 2u, index, 7u);
}

/* 0x473570: a cop's driver, of eight after the seven. */
nfs::u32 frontend::raceloading::rosterPickCopDriver(App* app, u32 index)
{
    Arena arena(app);
    return rosterPickLeastUsed(app, 3u, index, 8u) + 7;
}

/* 0x4735c0: a car of the traffic on this track: a table of a count and the cars,
 * track by track; 50 past the tracks. */
nfs::u32 frontend::raceloading::rosterPickTrafficCar(App* app, u32 index)
{
    Arena arena(app);
    static const u32 kTables[11] = { 0x55b040, 0x55b04c, 0x55b064, 0x55b06f, 0x55b040, 0x55b04c,
                                       0x55b064, 0x55b06f, 0x55b058, 0x55b080, 0x55b078 };
    const u32 track = gameSettings(arena).track;
    if (track > 10)
        return 0x32;
    const u32 table = kTables[track];
    const u32 pick = rosterPickLeastUsed(app, 0u, index, u32(getb(arena, table)));
    return getb(arena, pick + table + 1);
}

/* 0x4736c0: a tournament's finalist in the car its winner has. */
nfs::u32 frontend::raceloading::rosterEntryFinalist(App* app, u32 entry)
{
    Arena arena(app);
    constexpr u32 kWinnersCar = 0x6fdc30;
    putd(arena, entry + kEntryCar, getd(arena, kWinnersCar));
    putd(arena, entry + kEntryKindOfDriver, 1);
    const u32 extras = carExtras(app, getd(arena, entry + kEntryCar));
    copyDwords(arena, entry + kEntryExtras, extras, 3);
    putd(arena, entry + kEntryFlag8, 0);
    copyDwords(arena, entry + kEntryTuning, kDefaultTuning, 7);
    return extras;
}

/* 0x473710: a person's entry: eax the entry, edx its place, ebx which player. */
nfs::u32 frontend::raceloading::rosterEntryHuman(App* app, u32 entry, u32 place, u32 player)
{
    Arena arena(app);
    // Past the two players, what esi held: no caller has more.
    const u32 settings = player == 0 ? SETTINGS_ADDRESS(players[0].car) : player == 1 ? SETTINGS_ADDRESS(players[1].car) : 0;
    putd(arena, entry + kEntryFlag8, 0);
    putd(arena, entry + kEntryCar, getd(arena, settings));
    putd(arena, entry + kEntryKindOfDriver, getd(arena, settings + 0x18));
    if (getb(arena, kRaceFlags) & kRaceFlagAllCops)
    {
        char id[0x10] = {};
        load::makeId(app, id, 0xfu);
        const u32 copCar = load::placeById(app, id);
        putd(arena, entry + kEntryCar, copCar);
        const u32 colour = allCopsColour(arena);
        putd(arena, kLastRandomColour, colour);
        std::uint8_t bytes[4] = {};
        port::fields::carColourBytes(app, getd(arena, entry + kEntryCar), s32(colour), 0, bytes);
        for (u32 i = 0; i < 4; ++i)
            putb(arena, entry + kEntryColour + i, bytes[i]);
    }
    else
    {
        for (u32 i = 0; i < 4; ++i)
            putb(arena, entry + kEntryColour + i, getb(arena, settings + 0x4b + i));
    }
    putd(arena, entry + kEntryKind, 1);
    copyDwords(arena, entry + 0x24, settings + 0x20, 3);
    crt::strncpy(arena.app(), entry + kEntryName, settings + 0x40, 0xb);
    putd(arena, entry + kEntryPlace, place);
    const bool ownTuning = s32(gameSettings(arena).playMode) <= 1 && gameSettings(arena).raceType != 1 && gameSettings(arena).raceType != 2;
    copyDwords(arena, entry + kEntryTuning, ownTuning ? settings + 0x50 : kDefaultTuning, 7);
    const u32 extras = carExtras(app, getd(arena, entry + kEntryCar));
    copyDwords(arena, entry + kEntryExtras, extras, 3);
    return extras;
}

/* 0x473890: a cop's entry: eax the entry, edx the race's number for it, ebx nonzero for
 * the pursuit's own car, else the track's. */
nfs::u32 frontend::raceloading::rosterEntryCop(App* app, u32 entry, u32 index, u32 pursuit)
{
    Arena arena(app);
    if (pursuit != 0)
        putd(arena, entry + kEntryCar, getb(arena, kRaceFlags) & kRaceFlagAllCops ? 0x1f9 : 0x1f8);
    else
    {
        static const u32 kCarOfTrack[9] = { 0x1f4, 0x1f5, 0x1f6, 0x1f7, 0x1f4, 0x1f5, 0x1f6, 0x1f7, 0x1f4 };
        const u32 track = gameSettings(arena).track;
        putd(arena, entry + kEntryCar, track > 8 ? 0x1f4 : kCarOfTrack[track]);
    }
    putd(arena, entry + kEntryKindOfDriver, 1);
    putd(arena, entry + kEntryKind, 8);
    putd(arena, entry + 0x30, rosterPickCopDriver(app, index));
    const u32 name = airace::classValueOf(arena.app(), entry);
    crt::strncpy(arena.app(), entry + kEntryName, name, 0xb);
    copyDefaultsAndExtras(arena, entry);
    return entry;
}

/* 0x473960: an opponent's entry: eax the entry, edx its place, which is also which of
 * the race's numbers it goes by. */
nfs::u32 frontend::raceloading::rosterEntryOpponent(App* app, u32 entry, u32 place)
{
    Arena arena(app);
    const u32 car = rosterPickOpponentCar(app, place);
    putd(arena, entry + kEntryKindOfDriver, 1);
    putd(arena, entry + kEntryFlag8, 0);
    putd(arena, entry + kEntryCar, car);
    putd(arena, entry + kEntryKind, 2);
    putd(arena, entry + 0x30, rosterPickOpponentDriver(app, place));
    putd(arena, entry + kEntryPlace, place);
    const u32 name = airace::classValueOf(arena.app(), entry);
    crt::strncpy(arena.app(), entry + kEntryName, name, 0xb);
    if (getb(arena, kRaceFlags) & kRaceFlagAllCops)
    {
        char id[0x10] = {};
        load::makeId(app, id, 0xfu);
        const u32 copCar = load::placeById(app, id);
        putd(arena, entry + kEntryCar, copCar);
        u32 colour;
        do
            colour = allCopsColour(arena);
        while (colour == getd(arena, kLastRandomColour));
        std::uint8_t bytes[4] = {};
        port::fields::carColourBytes(app, getd(arena, entry + kEntryCar), s32(colour), 0, bytes);
        for (u32 i = 0; i < 4; ++i)
            putb(arena, entry + kEntryColour + i, bytes[i]);
    }
    else
    {
        const u32 colour = airace::classValueTooOf(app, entry);  // 0x404810's core
        port::view::colourNearestAt(app, entry, colour);
    }
    copyDefaultsAndExtras(arena, entry);
    return entry;
}

/* 0x473a70: a traffic car's entry: eax the entry, edx which of the race's numbers. */
nfs::u32 frontend::raceloading::rosterEntryTraffic(App* app, u32 entry, u32 index)
{
    Arena arena(app);
    const u32 car = rosterPickTrafficCar(app, index);
    putd(arena, entry + kEntryKind, 4);
    putd(arena, entry + kEntryKindOfDriver, 1);
    putb(arena, entry + kEntryName, 0);
    putd(arena, entry + kEntryFlag8, 0);
    putd(arena, entry + kEntryCar, car);
    copyDefaultsAndExtras(arena, entry);
    return car;
}

/* 0x473ac0: a tournament's seven tracks in the race's order: of nine, two left out,
 * from the first four when [0x6fd470] is set, else from the next four. */
nfs::u32 frontend::raceloading::rosterTournamentTracks(App* app)
{
    Arena arena(app);
    bool present[9];
    for (bool& one : present)
        one = true;
    u32 index = 0x138;
    for (u32 toRemove = 2; toRemove != 0;)
    {
        const bool first = gameSettings(arena).seriesVariant != 0;
        const s32 number = s32(rosterSeedByte(app, index));
        ++index;
        const s32 track = first ? number % 4 : number % 4 + 4;
        if (present[track])
        {
            present[track] = false;
            --toRemove;
        }
    }
    u32 track = 0;
    for (u32 stage = 0; stage < 7; ++track)
    {
        if (!present[track])
            continue;
        gameSettings(arena).knockout.tracks[stage] = std::uint16_t(track);
        ++stage;
    }
    return track;
}

/* 0x473b70: the grid: `countWord` entries, `ranks` each one's rank by a table of 16, or 0 for as
 * they stand. */
nfs::u32 frontend::raceloading::rosterGridOrder(App* app, u32 countWord, u32 ranks)
{
    Arena arena(app);
    const s32 count = s32(countWord);
    s32 i = 0;
    if (ranks == 0)
    {
        for (; i < count; ++i)
            gameSettings(arena).gridSlots[u32(i)] = u32(i);
        return u32(i);
    }
    u32 lastRank = u32(count);
    u32 next = 0;
    for (s32 rank = 0; rank < 0x10; ++rank)
    {
        for (i = 0; i < count; ++i)
        {
            const u32 who = getd(arena, entryAt(u32(i)) + kEntryPlace);
            const s32 hers = s32(placeAt<std::int16_t>(app, ranks + who * 2));
            lastRank = u32(hers);
            if (hers == rank)
                gameSettings(arena).gridSlots[u32(i)] = next++;
        }
    }
    return lastRank;
}

/* 0x473bf0: BuildRegularRaceRoster: the people, then the opponents, then the traffic. */
nfs::u32 frontend::raceloading::rosterBuildRegular(App* app)
{
    Arena arena(app);
    clearCounts(arena);
    ea::clearBytes(arena.app(), SETTINGS_ADDRESS(playersDone), 8);
    copyDwords(arena, SETTINGS_ADDRESS(raceOptionComputerDrives), SETTINGS_ADDRESS(chosenOptions), 6);
    gameSettings(arena).raceOptionPursuit = 0;
    u32 place = 0;
    const u32 mode = gameSettings(arena).playMode;
    if (mode == 0)
    {
        gameSettings(arena).localPlayer = 0;
        gameSettings(arena).viewedPlayer = 0;
        rosterEntryHuman(app, entryAt(place), place, 0u);
        ++place;
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
    }
    else if (mode == 1)
    {
        gameSettings(arena).localPlayer = 0;
        gameSettings(arena).viewedPlayer = 0;
        rosterEntryHuman(app, u32(SETTINGS_ADDRESS(entries)), 0u, 0u);
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
        rosterEntryHuman(app, u32(SETTINGS_ADDRESS(entries) + kEntrySize), 1u, 1u);
        place = 2;
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
    }
    else if (mode <= 4)
    {
        const u32 view = u32(signedWord(arena, kNetworkCounts + 4));
        gameSettings(arena).localPlayer = view;
        gameSettings(arena).viewedPlayer = view;
        for (s32 i = 0; i < signedWord(arena, kNetworkCounts + 2); ++i)
        {
            entryFromNetwork(app, arena, entryAt(place));
            ++place;
            gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
        }
    }
    const u32 strength = gameSettings(arena).trafficLevel;
    if (s32(strength) < 2)
        gameSettings(arena).opponentCount = strength != 0 ? 1 : 0;
    else
        gameSettings(arena).opponentCount = 8 - gameSettings(arena).humanCount;
    for (s32 i = 0; i < s32(gameSettings(arena).opponentCount); ++i)
    {
        rosterEntryOpponent(app, entryAt(place), place);
        ++place;
    }
    if (gameSettings(arena).noTraffic == 0)
    {
        const s32 room = s32(8 - (gameSettings(arena).opponentCount + gameSettings(arena).humanCount));
        gameSettings(arena).trafficCount = room < 0 ? 0 : u32(room);
        for (s32 i = 0; i < s32(gameSettings(arena).trafficCount); ++i)
        {
            rosterEntryTraffic(app, entryAt(place), place);
            ++place;
        }
    }
    const u32 humans = gameSettings(arena).humanCount;
    gameSettings(arena).racerCount = humans;
    gameSettings(arena).entryCount = gameSettings(arena).opponentCount + humans + gameSettings(arena).trafficCount;
    const u32 result = rosterGridOrder(app, humans + gameSettings(arena).opponentCount, 0u);
    if (gameSettings(arena).playMode != 0)
    {
        gameSettings(arena).cheatTrack = 0;
        gameSettings(arena).raceFlags = 0;
    }
    return result;
}

/* 0x473ee0: the tournament's stage: its people, those of them out by now in the winner's
 * car, the opponents; the stage's track. */
nfs::u32 frontend::raceloading::rosterBuildTournament(App* app)
{
    Arena arena(app);
    gameSettings(arena).seriesRace = 1;
    ea::clearBytes(arena.app(), SETTINGS_ADDRESS(raceOptionComputerDrives), 0x1c);
    if (gameSettings(arena).knockout.stage == 0)
    {
        rosterTournamentTracks(app);
        for (u32 i = 0; i < 0x10; ++i)
            gameSettings(arena).knockout.places[i] = std::uint16_t(i);
        gameSettings(arena).knockout.stillIn[0] = 0x10;  // the game's loop goes one word past the table
        for (u32 i = 0; i < 0x10; ++i)
            gameSettings(arena).knockout.stillIn[i] = 1;
        ea::clearBytes(arena.app(), SETTINGS_ADDRESS(playersDone), 8);
    }
    if (gameSettings(arena).seriesVariant == 1)
        chooseSides(app, arena, std::int32_t(gameSettings(arena).knockout.stage));
    else
        noSides(arena);
    clearCounts(arena);
    gameSettings(arena).laps = 2;

    u32 place = 0;     // where in the table
    u32 who = 0;       // whose place on the tournament's table
    s32 outOf = 0;    // how many of those are out
    const u32 mode = gameSettings(arena).playMode;
    const auto person = [&](u32 player) {
        const u32 entry = entryAt(place);
        rosterEntryHuman(app, entry, who, player);
        putd(arena, entry + kEntryPlace, who);
        if (gameSettings(arena).knockout.stillIn[who] == 0)
        {
            ++outOf;
            rosterEntryFinalist(app, entry);
        }
    };
    if (mode == 0)
    {
        gameSettings(arena).localPlayer = 0;
        gameSettings(arena).viewedPlayer = 0;
        person(0);
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
        ++place;
        ++who;
    }
    else if (mode == 1)
    {
        gameSettings(arena).localPlayer = 0;
        gameSettings(arena).viewedPlayer = 0;
        person(0);
        place = 1;
        who = 1;
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
        person(1);
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
        place = 2;
        who = 2;
    }
    else if (mode <= 4)
    {
        const u32 view = u32(signedWord(arena, kNetworkCounts + 4));
        gameSettings(arena).localPlayer = view;
        gameSettings(arena).viewedPlayer = view;
        for (s32 i = 0; i < signedWord(arena, kNetworkCounts + 2); ++i)
        {
            const s32 machine = s32(std::int16_t(ea::machineOfPlayerNumber(arena.app(), u32(i))));
            if (machine == -1)
                continue;
            const u32 entry = entryAt(place);
            putd(arena, entry + kEntryKind, 1);
            putd(arena, entry + kEntryPlace, u32(machine));
            copyDwords(arena, entry + kEntryTuning, kDefaultTuning, 7);
            const u32 flag = carIsKept(app, getd(arena, entry + kEntryCar));
            putd(arena, entry + kEntryFlag8, flag);
            if (gameSettings(arena).knockout.stillIn[u32(machine)] == 0)
            {
                ++outOf;
                rosterEntryFinalist(app, entry);
            }
            gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
            ++place;
        }
        who = 8;
    }
    const s32 others = s32(8 - gameSettings(arena).humanCount);
    for (s32 i = 0; i < others; ++i)
    {
        const bool still = gameSettings(arena).knockout.stillIn[who] != 0;
        rosterEntryOpponent(app, entryAt(place), who);
        ++who;
        if (still)
        {
            ++place;
            gameSettings(arena).opponentCount = gameSettings(arena).opponentCount + 1;
        }
        else
            ++outOf;
    }
    while (std::int32_t(gameSettings(arena).knockout.stage) > outOf)
    {
        gameSettings(arena).opponentCount = gameSettings(arena).opponentCount - 1;
        ++outOf;
    }
    const u32 humans = gameSettings(arena).humanCount;
    gameSettings(arena).racerCount = humans;
    const u32 racing = humans + gameSettings(arena).opponentCount;
    gameSettings(arena).entryCount = racing;
    rosterGridOrder(app, racing, u32(SETTINGS_ADDRESS(knockout.places)));
    const u32 track = u32(std::int32_t(gameSettings(arena).knockout.tracks[u32(std::int32_t(gameSettings(arena).knockout.stage))]));
    gameSettings(arena).raceFlags = 0;
    gameSettings(arena).cheatTrack = 0;
    gameSettings(arena).track = track;
    return track;
}

/* 0x474310: knockout: the stage's track, the people, the opponents. */
nfs::u32 frontend::raceloading::rosterBuildKnockout(App* app)
{
    Arena arena(app);
    constexpr u32 kStageTrack = 0x55d004;
    gameSettings(arena).seriesRace = 1;
    gameSettings(arena).track = arena.dword(kStageTrack + 4 * u32(std::int32_t(gameSettings(arena).tournament.stage)));
    ea::clearBytes(arena.app(), SETTINGS_ADDRESS(raceOptionComputerDrives), 0x1c);
    if (gameSettings(arena).tournament.stage == 0)
    {
        for (u32 i = 0; i < 0x10; ++i)
            gameSettings(arena).tournament.places[i] = std::uint16_t(i);
        gameSettings(arena).tournament.raceScores[0] = 0x10;  // the game's loop goes one word past the table
        ea::clearBytes(arena.app(), SETTINGS_ADDRESS(playersDone), 8);
    }
    clearCounts(arena);
    gameSettings(arena).laps = s32(gameSettings(arena).playMode) > 1 ? 2 : 4;
    if (gameSettings(arena).seriesVariant == 1)
        chooseSides(app, arena, std::int32_t(gameSettings(arena).tournament.stage));
    else
        noSides(arena);

    u32 place = 0;
    u32 who = 0;
    const u32 mode = gameSettings(arena).playMode;
    if (mode == 0)
    {
        gameSettings(arena).localPlayer = 0;
        gameSettings(arena).viewedPlayer = 0;
        rosterEntryHuman(app, entryAt(place), who, 0u);
        ++who;
        ++place;
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
    }
    else if (mode == 1)
    {
        gameSettings(arena).localPlayer = 0;
        gameSettings(arena).viewedPlayer = 0;
        rosterEntryHuman(app, u32(SETTINGS_ADDRESS(entries)), 0u, 0u);
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
        rosterEntryHuman(app, u32(SETTINGS_ADDRESS(entries) + kEntrySize), 1u, 1u);
        who = 2;
        place = 2;
        gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
    }
    else if (mode <= 4)
    {
        const u32 view = u32(signedWord(arena, kNetworkCounts + 4));
        gameSettings(arena).localPlayer = view;
        gameSettings(arena).viewedPlayer = view;
        for (s32 i = 0; i < signedWord(arena, kNetworkCounts + 2); ++i)
        {
            const s32 machine = s32(std::int16_t(ea::machineOfPlayerNumber(arena.app(), u32(i))));
            if (machine == -1)
                continue;
            const u32 entry = entryAt(place);
            putd(arena, entry + kEntryPlace, u32(machine));
            entryFromNetwork(app, arena, entry);
            ++place;
            gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
        }
        who = 8;
    }
    const s32 others = s32(8 - gameSettings(arena).humanCount);
    for (s32 i = 0; i < others; ++i)
    {
        rosterEntryOpponent(app, entryAt(place), who);
        gameSettings(arena).opponentCount = gameSettings(arena).opponentCount + 1;
        ++place;
        ++who;
    }
    const u32 humans = gameSettings(arena).humanCount;
    gameSettings(arena).racerCount = humans;
    const u32 racing = humans + gameSettings(arena).opponentCount;
    gameSettings(arena).entryCount = racing;
    const u32 result = rosterGridOrder(app, racing, u32(SETTINGS_ADDRESS(tournament.places)));
    gameSettings(arena).raceFlags = 0;
    gameSettings(arena).cheatTrack = 0;
    return result;
}

/* 0x474640: BuildHotPursuitRoster: who drives a police car decides who the rest are. */
nfs::u32 frontend::raceloading::rosterBuildHotPursuit(App* app)
{
    Arena arena(app);
    clearCounts(arena);
    if (arena.byte(kRaceFlags) & kRaceFlagAllCops)
    {
        const u32 now = crt::time(app, 0u);   // time
        crt::srand(app, now);
          // srand, of it
        gameSettings(arena).seriesRace = 1;
    }
    gameSettings(arena).raceOptionComputerDrives = 0;
    gameSettings(arena).raceOptionLaneVotes = 0;
    gameSettings(arena).raceOptionCones = 0;
    gameSettings(arena).raceOptionCopRadio = 0;
    gameSettings(arena).raceOptionHazard = 0;
    gameSettings(arena).raceOptionPursuit = gameSettings(arena).pursuitOption;
    gameSettings(arena).raceOptionSimulation = 0;
    ea::clearBytes(arena.app(), SETTINGS_ADDRESS(playersDone), 8);

    const auto countKind = [&](bool police) {
        u32& count = police ? gameSettings(arena).copCount : gameSettings(arena).humanCount;
        count = count + 1;
    };
    const auto markCop = [&](u32 entry) { putb(arena, entry + kEntryKind, getb(arena, entry + kEntryKind) | kEntryIsCop); };
    u32 place = 0;
    const u32 mode = gameSettings(arena).playMode;
    if (mode == 0)
    {
        gameSettings(arena).localPlayer = 0;
        gameSettings(arena).viewedPlayer = 0;
        const u32 entry = entryAt(0);
        rosterEntryHuman(app, entry, 0u, 0u);
        const bool police = load::policeFlag(app, gameSettings(arena).players[0].car) != 0;
        if (police)
        {
            markCop(entry);
            gameSettings(arena).pursuerCount = 0;
            gameSettings(arena).opponentCount = 6;
            gameSettings(arena).trafficCount = 1;
            gameSettings(arena).copCount = gameSettings(arena).copCount + 1;
        }
        else
        {
            gameSettings(arena).pursuerCount = 6;
            gameSettings(arena).trafficCount = 4;
            gameSettings(arena).opponentCount = 1;
            gameSettings(arena).humanCount = gameSettings(arena).humanCount + 1;
        }
        if (arena.byte(kRaceFlags) & kRaceFlagAllCops)
        {
            gameSettings(arena).trafficCount = 3;
            gameSettings(arena).noTraffic = 0;
            gameSettings(arena).pursuerCount = 2;
        }
        if (police)
        {
            gameSettings(arena).pursuitWinCount = gameSettings(arena).opponentCount;
            gameSettings(arena).pursuitOutCount = 1;
        }
        else
        {
            gameSettings(arena).pursuitWinCount = 0x64;
            gameSettings(arena).pursuitOutCount = gameSettings(arena).laps + 1;
        }
        place = 1;
    }
    else if (mode == 1)
    {
        gameSettings(arena).localPlayer = 0;
        gameSettings(arena).viewedPlayer = 0;
        rosterEntryHuman(app, u32(SETTINGS_ADDRESS(entries)), 0u, 0u);
        if (load::policeFlag(app, gameSettings(arena).players[0].car) != 0)
        {
            countKind(true);
            markCop(SETTINGS_ADDRESS(entries));
        }
        else
            countKind(false);
        const u32 second = entryAt(1);
        rosterEntryHuman(app, second, 1u, 1u);
        if (load::policeFlag(app, gameSettings(arena).players[1].car) != 0)
        {
            markCop(second);
            countKind(true);
        }
        else
            countKind(false);
        place = 2;
        const u32 skill = gameSettings(arena).laps + 1;
        if (gameSettings(arena).humanCount == 2)
        {
            gameSettings(arena).pursuitOutCount = skill;
            gameSettings(arena).opponentCount = 0;
            gameSettings(arena).trafficCount = 4;
            gameSettings(arena).pursuitWinCount = 0x64;
            gameSettings(arena).pursuerCount = 6;
        }
        else if (gameSettings(arena).copCount == 2)
        {
            gameSettings(arena).opponentCount = 6;
            gameSettings(arena).trafficCount = 0;
            gameSettings(arena).pursuitWinCount = 3;
            gameSettings(arena).pursuitOutCount = 1;
            gameSettings(arena).pursuerCount = 0;
        }
        else
        {
            gameSettings(arena).pursuitWinCount = skill;
            gameSettings(arena).pursuitOutCount = skill;
            gameSettings(arena).opponentCount = 0;
            gameSettings(arena).trafficCount = 6;
            gameSettings(arena).pursuerCount = 0;
        }
    }
    else if (mode <= 4)
    {
        const u32 view = u32(signedWord(arena, kNetworkCounts + 4));
        gameSettings(arena).localPlayer = view;
        gameSettings(arena).viewedPlayer = view;
        for (s32 i = 0; i < signedWord(arena, kNetworkCounts + 2); ++i)
        {
            const u32 entry = entryAt(place);
            entryFromNetwork(app, arena, entry);
            if (load::policeFlag(app, getd(arena, entry + kEntryCar)) != 0)
            {
                markCop(entry);
                countKind(true);
            }
            else
                countKind(false);
            ++place;
        }
        const u32 cops = gameSettings(arena).copCount;
        const u32 humans = gameSettings(arena).humanCount;
        if (cops == 0)
        {
            gameSettings(arena).trafficCount = gameSettings(arena).noTraffic == 0 && s32(humans) < 4 ? 1 : 0;
            const s32 room = s32(8 - gameSettings(arena).trafficCount - gameSettings(arena).humanCount);
            const s32 capped = room > 6 ? 6 : room;
            gameSettings(arena).pursuerCount = capped > 0 ? u32(capped) : 0;
        }
        else if (humans == 0)
        {
            gameSettings(arena).trafficCount = gameSettings(arena).noTraffic == 0 && s32(cops) < 6 ? 1 : 0;
            const s32 room = s32(8 - gameSettings(arena).trafficCount - gameSettings(arena).copCount);
            const s32 capped = room > 6 ? 6 : room;
            gameSettings(arena).opponentCount = capped > 1 ? u32(capped) : 1;
        }
        else if (gameSettings(arena).noTraffic == 0)
        {
            const s32 room = s32(8 - humans - cops);
            const s32 capped = room > 4 ? 4 : room;
            gameSettings(arena).trafficCount = capped > 0 ? u32(capped) : 0;
        }
        const u32 skill = gameSettings(arena).laps + 1;
        gameSettings(arena).pursuitWinCount = skill;
        gameSettings(arena).pursuitOutCount = skill;
    }
    for (s32 i = 0; i < s32(gameSettings(arena).opponentCount); ++i)
    {
        rosterEntryOpponent(app, entryAt(place), place);
        ++place;
    }
    for (s32 i = 0; i < s32(gameSettings(arena).pursuerCount); ++i)
    {
        const bool chasing = (arena.byte(kRaceFlags) & kRaceFlagAllCops) || (i & 3) == 0;
        rosterEntryCop(app, entryAt(place), place, chasing ? 1u : 0u);
        ++place;
    }
    if (gameSettings(arena).noTraffic == 0)
    {
        for (s32 i = 0; i < s32(gameSettings(arena).trafficCount); ++i)
        {
            rosterEntryTraffic(app, entryAt(place), place);
            ++place;
        }
    }
    else
        gameSettings(arena).trafficCount = 0;
    const u32 humans = gameSettings(arena).humanCount;
    const u32 opponents = gameSettings(arena).opponentCount;
    const u32 racers = humans + gameSettings(arena).copCount;
    gameSettings(arena).racerCount = racers;
    gameSettings(arena).entryCount = racers + gameSettings(arena).pursuerCount + opponents + gameSettings(arena).trafficCount;
    rosterGridOrder(app, humans + opponents, 0u);
    gameSettings(arena).cheatTrack = 0;
    gameSettings(arena).raceFlags = gameSettings(arena).raceFlags & 0x10;
    return u32(0);
}

/* 0x474c60: the race's number at eax on from its seed, 0 to 255. */
nfs::u32 frontend::raceloading::rosterSeedByte(App* app, u32 index)
{
    Arena arena(app);
    return arena.byte(kSeedBytes + u32(s32(gameSettings(arena).raceSeed + index) % 0x100));
}

/* 0x474ca0: the race's cast, by the kind of race, seeded by the race's seed; the track's
 * records, the cars' ids. */
nfs::u32 frontend::raceloading::rosterBuild(App* app)
{
    Arena arena(app);
    frontend::netsession::barrier(app, 0x3cu, 0xdu);
    load::classListsBuilt(app);
    rosterClearUsed(app);
    ea::randomSeeded(app, gameSettings(arena).raceSeed);
    gameSettings(arena).lastTickRaced = 0;
    // The kind's builder, as the code's table of four has them.
    switch (gameSettings(arena).raceType)
    {
    case 0:
        rosterBuildRegular(app);
        break;
    case 1:
        rosterBuildKnockout(app);
        break;
    case 2:
        rosterBuildTournament(app);
        break;
    case 3:
        rosterBuildHotPursuit(app);
        break;
    default:
        break;
    }
    const s32 holder = s32(std::int16_t(
        menuscreens::recordsHolder(app, u32(std::int32_t(std::int16_t(gameSettings(arena).track))))));
    gameSettings(arena).recordsHolder = u32(holder);
    gameSettings(arena).recordsHolderKept = u32(holder);
    return savedNameEntries(app, u32(SETTINGS_ADDRESS(fileSize)));
}

/* ---------------------------------------------------------------------------
 * The cars in a race
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kCarEvents = 0x7dc;            // how many of up to 8, then 0x18 bytes each
constexpr u32 kCarOfRoster = 0x220;          // the car's entry of the cast
constexpr u32 kCarListFlags = 0x200;         // byte: which lists it joined
constexpr u32 kCarSlice = 0x1c;
constexpr u32 kCarLane = 0x638;

constexpr u32 kRaceCarCount = 0x5efd9c;
constexpr u32 kRaceCars = 0x5efac8;
constexpr u32 kSliceCount = 0x5dd940;
constexpr u32 kSlices = 0x5dd948;
constexpr u32 kSliceSize = 36;

}

/* 0x4283d0: the race's cars loaded, a stop looked for around each step: 1 when stopped. */
nfs::u32 frontend::raceloading::raceCarSteps(App* app)
{
    Arena arena(app);
    constexpr u32 kStopAsked = 0x55e88c;
    const auto stopped = [&] {
        stopCheck(app);
        return arena.dword(kStopAsked) != 0;
    };
    if (stopped())
        return 1;
    copLoadModel(app);
    if (stopped())
        return 1;
    decompiled::resetHandlingTunings(app);
    if (stopped())
        return 1;
    raceload::raceCarsLoaded(app);
    if (stopped())
        return 1;
    raceload::timeStepPicked(app);
    if (stopped())
        return 1;
    return 0;
}

/* 0x4284e0: an event added to a car, while it has room for one: eax the car; edx, ebx,
 * ecx and the stack's first its fields, the second a time of 0 to 10 turned to 16.16, the
 * third the last field. */
nfs::u32 frontend::raceloading::carAddEvent(App* app, u32 car, u32 a, u32 b, u32 c, u32 d, u32 time, u32 e)
{
    Arena arena(app);
    const u32 count = arena.dword(car + kCarEvents);
    if (s32(count) >= 8)
        return car;
    const Float given = Float(floatOf(time));
    Float clamped;
    if (!isBelowOrEqual(fp::compare(0.0, given)))
        clamped = 0.0;
    else if (!isBelowOrEqual(fp::compare(given, doubleAt(arena, 0x537198))))
        clamped = 10.0;
    else
        clamped = given;
    const u32 event = car + 0x7e0 + count * 0x18;
    arena.setDword(event, a);
    arena.setDword(event + 4, b);
    arena.setDword(event + 8, c);
    arena.setDword(event + 0xc, d);
    arena.setDword(event + 0x10, u32(fp::toInteger<s32>(fp::mul(clamped, doubleAt(arena, 0x5371a0)))));
    arena.setDword(event + 0x14, e);
    arena.setDword(car + kCarEvents, count + 1);
    return count * 3;
}

/* 0x4285f0: a car's block of driving state at +0x224 cleared. */
nfs::u32 frontend::raceloading::carClearDriving(App* app, u32 car)
{
    Arena arena(app);
    const u32 block = car + 0x224;
    arena.setDword(block + 4, 0);
    arena.setDword(block + 8, 0);
    arena.setDword(block + 0xc, 0);
    arena.setDword(block + 0x10, 0);
    arena.setDword(block + 0x14, 0x200);
    for (u32 at = 0x3c; at <= 0x68; at += 4)
        arena.setDword(block + at, 0);
    arena.setDword(block, 0);
    for (u32 i = 1; i <= 8; ++i)
    {
        arena.setDword(block + 0x18 + 4 * i, 0);
        arena.setDword(block + 0x70 + 4 * i, 0);
    }
    arena.setDword(block + 0x94, 0);
    arena.setDword(block + 0x98, 0);
    arena.setDword(block + 0x9c, 0);
    arena.setDword(block + 0xa0, 0);
    for (u32 at = 0xa8; at <= 0xbc; at += 4)
        arena.setDword(block + at, 0);
    return block;
}

/* 0x428700: a car put on the race's lists its entry's kind says. */
nfs::u32 frontend::raceloading::carJoinLists(App* app, u32 car)
{
    Arena arena(app);
    constexpr u32 kAllB = 0x5efcc8, kAllC = 0x5efc88;
    constexpr u32 kHumansList = 0x5efa48, kHumansCount = 0x5efda4;
    constexpr u32 kCopsListA = 0x5efa88, kCopsCount = 0x5efd88;
    constexpr u32 kCopsListB = 0x5efc08, kCopsCountB = 0x553078;
    constexpr u32 kRacersList = 0x5efc48, kRacersCount = 0x5efda0;
    constexpr u32 kPeopleList = 0x5efd08, kPeopleCount = 0x553074;
    constexpr u32 kOthersList = 0x5efb08, kOthersCount = 0x5efd98;
    constexpr u32 kAiList = 0x5efb88, kAiCount = 0x5efd94;
    constexpr u32 kTrafficList = 0x5efb48, kTrafficCount = 0x5efd8c;
    constexpr u32 kCarName = 0x1e4, kCarNumber = 0x1f0, kCarHumanNumber = 0x1f4, kCarRacerNumber = 0x1f8;
    const auto setFlag = [&](std::uint8_t flag) {
        arena.setByte(car + kCarListFlags, arena.byte(car + kCarListFlags) | flag);
    };
    const auto addTo = [&](u32 list, u32 count) {
        const u32 n = arena.dword(count);
        arena.setDword(list + 4 * n, car);
        arena.setDword(count, n + 1);
        return n;
    };

    const std::uint32_t kinds = getd(arena, arena.dword(car + kCarOfRoster) + kEntryKind);
    const u32 number = arena.dword(kRaceCarCount);
    arena.setDword(kRaceCars + 4 * number, car);
    arena.setDword(kAllB + 4 * number, car);
    arena.setDword(kAllC + 4 * number, car);
    arena.setDword(car + kCarListFlags, 0);
    arena.setDword(car + kCarHumanNumber, 0xffffffffu);
    arena.setDword(car + kCarNumber, number);
    arena.setDword(car + kCarRacerNumber, 0xffffffffu);
    arena.setDword(kRaceCarCount, number + 1);
    const u32 folder = load::folderOf(app, getd(arena, arena.dword(car + kCarOfRoster) + kEntryCar));
    // port: as much of it as there is room for before the car's numbers.
    constexpr u32 kNameBytes = kCarNumber - kCarName;
    crt::strncpy(app, car + kCarName, folder, kNameBytes - 1);
    arena.setByte(car + kCarName + kNameBytes - 1, 0);

    if (kinds & 1)
    {
        const u32 human = arena.dword(kHumansCount);
        arena.setDword(car + kCarHumanNumber, human);
        arena.setDword(kHumansList + 4 * human, car);
        arena.setDword(kHumansCount, human + 1);
        setFlag(4);
        if (kinds & 8)
        {
            addTo(kCopsListA, kCopsCount);
            addTo(kCopsListB, kCopsCountB);
            setFlag(0x20);
        }
        else
        {
            arena.setDword(car + kCarRacerNumber, addTo(kRacersList, kRacersCount));
            addTo(kPeopleList, kPeopleCount);
            setFlag(1);
        }
    }
    if (kinds & 2)
    {
        addTo(kOthersList, kOthersCount);
        setFlag(2);
        addTo(kAiList, kAiCount);
        setFlag(8);
        arena.setDword(car + kCarRacerNumber, addTo(kRacersList, kRacersCount));
        setFlag(1);
    }
    if (kinds & 4)
    {
        addTo(kOthersList, kOthersCount);
        setFlag(2);
        addTo(kTrafficList, kTrafficCount);
        setFlag(0x10);
    }
    if ((kinds & 8) && !(kinds & 1))
    {
        addTo(kOthersList, kOthersCount);
        setFlag(2);
        addTo(kCopsListA, kCopsCount);
        setFlag(0x20);
    }
    const u32 roster = arena.dword(car + kCarOfRoster);
    if (arena.dword(0x6fdc30) == getd(arena, roster + kEntryCar) && gameSettings(arena).raceType == 2)
        setFlag(0x80);
    return roster;
}

/* 0x428970: a car's state for the start of a race, or after a reset. */
nfs::u32 frontend::raceloading::carReset(App* app, u32 car)
{
    Arena arena(app);
    for (const u32 at : { 0xe4u, 0xe8u, 0xecu, 0x4f8u, 0x4fcu, 0x500u, 0x4e0u, 0x4e4u, 0x4e8u, 0x524u })
        arena.setDword(car + at, 0);
    // The game's code hands it 0x20 in edx too, which it does not read.
    arena.setDword(car + kCarLane,
                   aiplan::roadSlice(app, arena.dword(car + kCarSlice), floatOf(arena.dword(car + 0xbc))));
    ea::clearBytes(arena.app(), car + 0x168, 0x20);
    arena.setWord(car + 0x164, 1);
    arena.setDword(car + 0x168, 0);
    arena.setDword(car + 0x16c, 0);
    arena.setByte(car + 0x8b, 0);
    arena.setDword(car + 0x184, 0);
    for (const u32 at : { 0x99cu, 0x9a0u, 0x8d4u, 0x8d0u, 0x91cu, 0x920u, 0x924u, 0x928u, 0x92cu, 0x8c8u })
        arena.setDword(car + at, 0);
    arena.setDword(car + 0x174, arena.dword(0x5efdc8));
    arena.setByte(car + 0x621, arena.byte(car + 0x621) & 0xbf);
    handling::resetDrive(app, car);
    airace::carStoppedIfCopNear(arena.app(), car);
    raceload::lapsCounted(app, car);
    raceload::setRaceDistance(app, car);
    return 0;
}

/* 0x428ad0: eax a car, edx a slice, the stack three numbers of which the first and third
 * are how far along each of the slice's two vectors: whether the car can be set down there. */
nfs::u32 frontend::raceloading::carPlaceIsClear(App* app, u32 car, u32 slice, u32 across, u32 up, u32 right)
{
    Arena arena(app);
    static_cast<void>(up);   // the second of the three: not read
    u32 place[0x1e];   // the place's record: its slice at +0x10, what it hit at +0x14, +0x18 and +0x1c
    float sum[3], forward[3], centre[3], side[3];

    const u32 lane = aiplan::roadSlice(app, slice, floatOf(across));
    if (aiplan::hasLane(arena.app(), slice, lane) == 0)
        return 0;
    for (s32 i = 0; i < s32(arena.dword(kRaceCarCount)); ++i)
    {
        const u32 other = arena.dword(kRaceCars + 4 * u32(i));
        const u32 otherSlice = arena.dword(other + kCarSlice);
        const u32 otherLane = arena.dword(other + kCarLane);
        if (other == car || arena.byte(other + 0x88) != 0 || arena.byte(other + 0x89) == 0)
            continue;
        if (otherLane != lane && lane != otherLane - 1 && otherLane + 1 != lane)
            continue;
        s32 before = s32(otherSlice) - 1;
        if (before < 0)
            before += s32(arena.dword(kSliceCount));
        s32 after = s32(otherSlice) + 1;
        if (after >= s32(arena.dword(kSliceCount)))
            after -= s32(arena.dword(kSliceCount));
        if (slice == otherSlice || s32(slice) == before || s32(slice) == after)
        {
            return 0;
        }
    }
    // The slice's own numbers, the signed top byte of three dwords each, scaled up.
    const u32 record = arena.dword(kSlices) + slice * kSliceSize;
    const auto byteAt = [&](u32 at) { return Float(s32((u32(s32(arena.dword(record + at)) >> 24)) << 9)); };
    const Float scale = doubleAt(arena, 0x5371a8);
    forward[0] = float(fp::mul(byteAt(0x15), scale));
    forward[1] = float(fp::mul(byteAt(0x16), scale));
    forward[2] = float(fp::mul(byteAt(0x17), scale));
    side[0] = float(fp::mul(byteAt(0x11), scale));
    side[1] = float(fp::mul(byteAt(0x12), scale));
    side[2] = float(fp::mul(scale, byteAt(0x13)));
    centre[0] = float(fp::mul(Float(s32(arena.dword(record))), scale));
    centre[1] = float(fp::mul(Float(s32(arena.dword(record + 4))), scale));
    centre[2] = float(fp::mul(Float(s32(arena.dword(record + 8))), scale));
    vertices::vec::scaleBy(1, forward, floatOf(across), forward);
    vertices::vec::scaleBy(1, side, floatOf(right), side);
    const Float x = fp::add(fp::add(Float(forward[0]), Float(side[0])), Float(centre[0]));
    const Float y = fp::add(fp::add(Float(forward[1]), Float(side[1])), Float(centre[1]));
    const Float z = fp::add(fp::add(Float(forward[2]), Float(side[2])), Float(centre[2]));
    sum[0] = float(x);
    sum[1] = float(y);
    sum[2] = float(z);
    trackdata::host::snapPlace(app, &sum[0], &place[0], 1u, slice);
    if (place[0x14 / 4] == 0 || place[0x18 / 4] == 0)
        return 0;
    const u32 surface = trackdata::host::placeSurface(app, &place[0], 1u);
    if ((surface & 0x40) || (surface & 0x80) || !(surface & 0x3f) || (surface & 0x3f) == 0xe)
        return 0;
    u32 height;
    if (place[0x14 / 4] != 0)
        height = u32(s32(arena.dword(place[0x1c / 4])) >> 0x10) * 2;
    else
    {
        const u32 slices = arena.dword(kSlices);
        height = u32(s32(arena.dword(slices + place[0x10 / 4] * kSliceSize + 0xe)) >> 0x18) << 9;
    }
    return isBelow(fp::compare(Float(s32(height)), doubleAt(arena, 0x5371b0))) ? 0 : 1;
}

/* 0x428d60: eax a car, edx a slice: the car set down where there is room near it: first
 * on the slice as it is, then for ten slices on, in or against the way of the race, each
 * tried lane by lane on both sides. */
nfs::u32 frontend::raceloading::carPlaceOnRoad(App* app, u32 car, u32 wanted)
{
    Arena arena(app);
    const Float toFixed = doubleAt(arena, 0x5371c8);
    // The first try's three numbers: twelve zero bytes (nfs3.exe 0x428460).
    const u32 firstAcross = 0;
    u32 up = 0, along = 0;

    const auto putDown = [&](u32 slice, u32 x, u32 y, u32 z) {
        const u32 where[3] = { x, y, z };
        return frontend::simroad::host::placeOnRoad(app, car, slice, where,
                                                                       gameSettings(arena).backwards);
    };
    const auto fixedOf = [&](u32 bits) { return u32(fp::toInteger<s32>(fp::mul(Float(floatOf(bits)), toFixed))); };
    const auto foundAt = [&](u32 slice, u32 across) {
        const u32 x = fixedOf(across);
        const u32 y = fixedOf(up);
        const u32 z = fixedOf(along);
        return putDown(slice, x, y, z);
    };

    if (carPlaceIsClear(app, car, wanted, firstAcross, up, along) == 0)
    {
        u32 slice = wanted;
        for (s32 tries = 9; tries != -1; --tries)
        {
            const u32 record = arena.dword(kSlices) + slice * kSliceSize;
            const u32 widths = arena.byte(record + 0x13);
            const s32 lanesLeft = s32((widths >> 4) & 0xf);
            const s32 lanesRight = s32(widths & 0xf);
            const Float toMetres = doubleAt(arena, 0x5371b8);
            const float laneLeft = float(fp::mul(Float(s32(u32(arena.byte(record + 0x17)) << 0xf)), toMetres));
            const float laneRight = float(fp::mul(toMetres, Float(s32(u32(arena.byte(record + 0x1b)) << 0xf))));
            const Float half = doubleAt(arena, 0x5371c0);
            const s32 lanes = lanesLeft > lanesRight ? lanesLeft : lanesRight;
            for (s32 i = 0; i < lanes; ++i)
            {
                if (i <= lanesRight)
                {
                    const Float width = Float(laneRight);
                    const u32 across = bitsOf(float(fp::add(fp::mul(Float(i), width), fp::mul(width, half))));
                    if (carPlaceIsClear(app, car, slice, across, up, along) != 0)
                        return foundAt(slice, across);
                }
                if (i <= lanesLeft)
                {
                    const Float width = Float(laneLeft);
                    const u32 across = bitsOf(float(fp::sub(fp::mul(-Float(i), width), fp::mul(width, half))));
                    if (carPlaceIsClear(app, car, slice, across, up, along) != 0)
                        return foundAt(slice, across);
                }
            }
            s32 next;
            if (gameSettings(arena).backwards != 0)
            {
                next = s32(slice) - 1;
                if (next < 0)
                    next += s32(arena.dword(kSliceCount));
            }
            else
            {
                next = s32(slice) + 1;
                if (next >= s32(arena.dword(kSliceCount)))
                    next -= s32(arena.dword(kSliceCount));
            }
            slice = u32(next);
            up = 0;
            along = 0;
        }
    }
    return putDown(wanted, 0, 0, 0);
}

/* ---------------------------------------------------------------------------
 * The car list
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kCarListHead = 0x554f70;       // the kept cars: each record's first word the next
constexpr u32 kCarFlags = 0x380;
constexpr std::uint8_t kCarKept = 8;

}

/* 0x438b70: the car whose next is eax, or 0. */
nfs::u32 frontend::raceloading::carBefore(App* app, u32 next)
{
    Arena arena(app);
    u32 car = load::firstListedCar(app);
    while (car != 0 && next != arena.dword(car))
        car = load::nextListedCar(app);
    return car;
}

/* 0x438f60: eax a car's number, edx which of its four stats, a byte each; 0 past them. */
nfs::u32 frontend::raceloading::carStat(App* app, u32 number, u32 which)
{
    Arena arena(app);
    const u32 record = load::recordAt(app, number);
    if (record == 0 || which > 3)
        return 0;
    return arena.byte(record + 0x38f + which);
}

/* 0x439510: the three words at +0x394 of a car's record. */
nfs::u32 frontend::raceloading::carExtras(App* app, u32 number)
{
    return load::recordAt(app, number) + 0x394;
}

/* 0x439530: eax an id's text: 1 for a car with neither of two marks. */
nfs::u32 frontend::raceloading::carIdIsPlain(App* app, u32 id)
{
    const u32 number = load::placeById(app, arena::memory(app, u32(id)));
    if (load::flag40Of(app, number) != 0)
        return 0;
    if (load::bonusFlagOf(app, number) != 0)
        return 0;
    return 1;
}

/* 0x4395a0: a car's kept mark, 8 or 0. */
nfs::u32 frontend::raceloading::carIsKept(App* app, u32 number)
{
    Arena arena(app);
    return arena.dword(load::recordAt(app, number) + kCarFlags) & 8;
}

/* 0x4395e0: a car's mark 2. */
nfs::u32 frontend::raceloading::carFlag2(App* app, u32 number)
{
    Arena arena(app);
    return arena.dword(load::recordAt(app, number) + kCarFlags) & 2;
}

/* 0x439710: a byte of a car's record, at +0x3a0. */
nfs::u32 frontend::raceloading::carByte3a0(App* app, u32 number)
{
    Arena arena(app);
    return arena.byte(load::recordAt(app, number) + 0x3a0);
}

/* 0x439a10: the first player in the car at eax on the list at 0x554f84. */
nfs::u32 frontend::raceloading::playerToListedCar(App* app, u32 index)
{
    Arena arena(app);
    load::makeId(app, arena::memory(app, u32(SETTINGS_ADDRESS(players[0].carId))), arena.dword(0x554f84 + 4 * index));
    const u32 number = load::placeById(app, arena::memory(app, u32(SETTINGS_ADDRESS(players[0].carId))));
    gameSettings(arena).players[0].car = number;
    const u32 kind = load::classOfCar(app, number);
    gameSettings(arena).players[0].carClass = kind;
    return kind;
}

/* 0x439b70: every kept car freed, its folder removed first when it says so. */
nfs::u32 frontend::raceloading::freeCars(App* app)
{
    Arena arena(app);
    for (u32 car = arena.dword(kCarListHead); car != 0; car = arena.dword(kCarListHead))
    {
        arena.setDword(kCarListHead, arena.dword(car));
        if (arena.byte(car + kCarFlags) & kCarKept)
            carRemoveFolder(app, car);
        carFreeData(app, car);
        ea::purgeBlock(app, car);
    }
    arena.setDword(kCarListHead, 0);
    return 0;
}

/* 0x439bb0: a car's block freed: -1 for no car. */
nfs::u32 frontend::raceloading::carFreeData(App* app, u32 car)
{
    Arena arena(app);
    if (car == 0)
        return 0xffffffffu;
    carFreeBlock(app, car + 4);
    return 0;
}

/* 0x439bf0: the block at eax's +4 freed, if there is one. */
nfs::u32 frontend::raceloading::carFreeBlock(App* app, u32 holder)
{
    Arena arena(app);
    const u32 block = arena.dword(holder + 4);
    if (block != 0)
    {
        ea::purgeBlock(app, block);
    }
    return 0;
}

/* 0x43a4d0: qsort's comparison of two cars by their names (strcmp's answer). */
nfs::u32 frontend::raceloading::carCompareNames(App* app, u32 a, u32 b)
{
    Arena arena(app);
    const u32 second = arena.dword(b) + 0x10;
    return crt::strcmp(arena.app(), arena.dword(a) + 0x10, second);
}

/* 0x43a6b0: the number of the car at eax in the class at edx; 0 for none.  Leaves edx at
 * the class's row. */
nfs::u32 frontend::raceloading::carInClass(App* app, u32 index, u32 wantedClass)
{
    Arena arena(app);
    const u32 row = wantedClass * 200;
    const u32 record = arena.dword(row + kClassCars + index * 4);
    if (record == 0)
        return u32(0);
    return load::placeById(app, arena::memory(app, u32(record + kClassCarIdOffset)));
}

namespace
{

/* 0x43a6e0's lists: which cars each of the two choosers may show, a word each. */
constexpr u32 kOpponentShown = 0x55519a;     // four classes' words, then a car's
constexpr u32 kCarsOfOpponent = 0x5551a2;
constexpr u32 kCarsShown = 0x55500a;
constexpr u32 kCarLockedColourA = 0x55506c;
constexpr u32 kCarLockedColourB = 0x555214;
constexpr std::uint32_t kLockedColour = 0x908080;

}

/* 0x43a6e0: `flags` which cars the car lists offer, `pick` nonzero to move the choices now to one
 * that is offered.  The result is what the last loop or call left. */
nfs::u32 frontend::raceloading::carFilterLists(App* app, u32 flags, u32 pick)
{
    Arena arena(app);
    const s32 count = s32(load::carsListed(app) - arena.dword(0x554f50));
    u32 result = u32(count) * 2 + 8;
    const auto finish = [&]() {
        return result;
    };
    const auto memset1 = [&](u32 at, u32 bytes) {
        result = crt::memset(arena.app(), at, 1, bytes);
        };
    if (flags & 2)
    {
        if (flags & 4)
            memset1(kOpponentShown, u32(count) * 2 + 8);
        if (flags & 8)
            memset1(kCarsShown, u32(count) * 2);
        return finish();
    }
    if (flags & 1)
    {
        if (flags & 4)
            memset1(kOpponentShown, u32(count) * 2 + 8);
        if (flags & 8)
            memset1(kCarsShown, u32(count) * 2);
        for (s32 i = 0; i < count; ++i)
        {
            const u32 record = load::recordAt(app, u32(i));
            result = load::bonusLocked(app, record);   // of the record
            if (result != 0)
            {
                arena.setWord(kCarsShown + 2 * u32(i), 0);
                arena.setDword(kCarLockedColourA + 4 * u32(i), kLockedColour);
                arena.setWord(kCarsOfOpponent + 2 * u32(i), 0);
                arena.setDword(kCarLockedColourB + 4 * u32(i), kLockedColour);
            }
        }
        return finish();
    }
    // The car's police flag.
    const auto isPolice = [&](u32 car) { return load::policeFlag(app, car); };
    /* One pass over the cars for each of the two lists a flag asks for: `off` on a car's
     * number says it goes; on the second list, `alsoIfNotPolice` asks for that as well. */
    const auto filter = [&](std::uint32_t flag, auto off, bool alsoIfNotPolice) {
        if (!(flags & flag))
            return;
        if (flags & 4)
        {
            for (s32 i = 0; i < count; ++i)
                if (off(u32(i)))
                    arena.setWord(kCarsOfOpponent + 2 * u32(i), 0);
        }
        if (flags & 8)
        {
            for (s32 i = 0; i < count; ++i)
            {
                if (!off(u32(i)))
                    continue;
                if (alsoIfNotPolice)
                {
                    result = isPolice(u32(i));
                    if (result != 0)
                        continue;
                }
                arena.setWord(kCarsShown + 2 * u32(i), 0);
                result = 0;
            }
        }
    };
    const auto whenZero = [&](auto ask) {
        return [&, ask](u32 car) {
            result = ask(car);
            return result == 0;
        };
    };
    const auto whenSet = [&](auto ask) {
        return [&, ask](u32 car) {
            result = ask(car);
            return result != 0;
        };
    };
    const auto ofClass = [&](u32 wanted) {
        return [&, wanted](u32 car) {
            result = load::classOfCar(app, car);
            return result == wanted;
        };
    };
    filter(0x10, ofClass(0), true);
    filter(0x20, ofClass(1), true);
    filter(0x40, ofClass(2), true);
    filter(0x40000, [&](u32 car) {
        result = load::flag4Of(app, car);
        if (result != 0)
            return true;
        result = load::numericIdOf(app, car);
        return result == 0;
    }, false);
    const auto artExists = [&](u32 car) { return frontend::menuawards::carArtExists(app, car); };
    const auto hasSlides = [&](u32 car) { return frontend::showcase::hasSlides(app, car); };
    const auto hasHistory = [&](u32 car) { return frontend::showcase::hasHistory(app, car); };
    const auto isBonus = [&](u32 car) { return load::bonusFlagOf(app, car); };
    const auto hasNumeric = [&](u32 car) { return load::numericIdOf(app, car); };
    const auto isMaker = [&](u32 car) { return load::makerFlag(app, car); };
    const auto flag2 = [&](u32 car) { return carFlag2(app, car); };
    filter(0x80000, whenZero(artExists), false);
    filter(0x100000, whenZero(hasSlides), false);
    filter(0x200000, whenZero(hasHistory), false);
    filter(0x1000, whenSet(isBonus), false);
    filter(0x2000, whenSet(isMaker), false);
    filter(0x4000, whenSet(isPolice), false);
    filter(0x8000, whenZero(isPolice), false);
    filter(0x10000, whenZero(hasNumeric), false);
    filter(0x20000, whenZero(flag2), false);

    if (flags & 0x80)
        arena.setWord(kOpponentShown, 0);
    if (flags & 0x100)
        arena.setWord(kOpponentShown + 2, 0);
    if (flags & 0x200)
    {
        result = 0;
        arena.setWord(kOpponentShown + 4, 0);
    }
    if (flags & 0x400)
        arena.setWord(kOpponentShown + 6, 0);
    if (flags & 0x800)
    {
        u32 counted = 0;
        while (s32(counted) < count)
        {
            ++counted;
            arena.setWord(kCarsOfOpponent - 2 + 2 * counted, 0);
        }
    }
    if (pick == 0)
        return finish();

    /* Each choice moved on to the next that is shown, or back round to itself. */
    const auto moveOn = [&](u32& choice, u32 shown, s32 span, bool yields) {
        const u32 start = choice;
        for (;;)
        {
            if (yields)
            {
                // The port's yield at these two loops.
                app->unlockContext();
                SDL_Delay(0);
                app->lockContext();
            }
            result = choice;
            if (arena.word(result * 2 + shown) != 0)
                return;
            const s32 next = s32(result + 1);
            result = u32(next / span);
            const u32 moved = u32(next % span);
            choice = moved;
            if (start == moved)
                return;
        }
    };
    moveOn(gameSettings(arena).opponentClass, kOpponentShown, count + 4, false);
    moveOn(gameSettings(arena).players[0].car, kCarsShown, count, true);
    moveOn(gameSettings(arena).players[1].car, kCarsShown, count, true);
    return finish();
}

namespace
{

/* A host path ended with a backslash as load::slashAdded ends one (port::menus' 0x4529a0): the
 * game's "\" at 0x539600 after it, unless its last character is one. */
void backslashEnded(nfs::App* app, std::string& path)
{
    if (path.empty() || path.back() != '\\')
        path += arena::text(app, 0x539600);
}

}  // namespace

/* 0x43b2a0: a kept car's folder removed: its name under the kept cars' folder, the path made on
 * the host. */
nfs::u32 frontend::raceloading::carRemoveFolder(App* app, u32 car)
{
    std::string path = arena::text(app, 0x7a28b4);
    backslashEnded(app, path);
    path += arena::text(app, car + 0x110);
    load::host::folderRemoved(app, path.c_str());
    return 0;
}

/* 0x43b390: every kept car off the list and freed, and the list read again. */
nfs::u32 frontend::raceloading::removeKeptCars(App* app)
{
    Arena arena(app);
    u32 car = load::firstListedCar(app);
    while (car != 0)
    {
        if (!(arena.byte(car + kCarFlags) & kCarKept))
        {
            car = load::nextListedCar(app);
            continue;
        }
        const u32 before = carBefore(app, car);
        if (before != 0)
            arena.setDword(before, arena.dword(car));
        else
            arena.setDword(kCarListHead, arena.dword(car));
        carFreeData(app, car);
        ea::purgeBlock(app, car);
        car = load::firstListedCar(app);
    }
    frontend::simeffects::removeNumberedFolders(app);
    load::loadCars(app);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Kept files
 * ------------------------------------------------------------------------- */

/* 0x4516a0: whether the current drive has eax bytes free. */
nfs::u32 frontend::raceloading::diskHasRoom(App* app, u32 wantedWord)
{
    const s32 wanted = s32(wantedWord);
    char path[0xfc] = {};
    // What getdiskfree fills: three words multiplied at +4, +8, +0xc.
    u32 free[4] = {};
    crt::host::getcwd(app, path, 0xfau);
    if (crt::host::getdiskfree(app, u32(std::uint8_t(path[0])) - 0x40, free) != 0)
        return 0;
    const s32 room = s32(free[1] * free[3] * free[2]);
    return room < wanted ? 0 : 1;
}

/* 0x452a00: eax to, edx from: a copy of a file in pieces of 512 bytes.  -1 for a file not
 * opened (the other left open, as the game has it), 1 for a piece not written, else 0. */
nfs::u32 frontend::raceloading::copyFile(App* app, u32 to, u32 from)
{
    return host::copyFile(app, arena::text(app, to), arena::text(app, from));
}

/* The same of host strings, the files' names. */
nfs::u32 frontend::raceloading::host::copyFile(App* app, const char* to, const char* from)
{
    Arena arena(app);
    constexpr u32 kRead = 0x539604, kWrite = 0x539608;   // "rb", "wb"
    char buffer[0x200];
    const u32 source = crt::host::fopen(arena.app(), from, arena::text(app, kRead));
    const u32 target = crt::host::fopen(arena.app(), to, arena::text(app, kWrite));
    if (source == 0 || target == 0)
        return 0xffffffffu;
    u32 failed = 0;
    for (;;)
    {
        const u32 got = crt::host::fread(arena.app(),
                                                                       static_cast<void*>(buffer), 1u, 0x200u, source);
        if (got == 0)
            break;
        if (got != crt::host::fwrite(arena.app(),
                                                                    static_cast<const void*>(buffer), 1u, got, target))
        {
            failed = 1;
            break;
        }
    }
    crt::fclose(arena.app(), source);
    crt::fclose(arena.app(), target);
    return failed;
}

namespace
{

/* A saved race: the game's settings from here on, so the same offsets as from 0x6fbb40. */
constexpr u32 kSavedMagic = 0x20f0;

}

/* 0x478090: a kept race's players' cars found by their ids: 0 if one is not there. */
nfs::u32 frontend::raceloading::savedResolvePlayers(App* app, u32 saved)
{
    Arena arena(app);
    if (getd(arena, saved) != kSavedMagic)
        return 0;
    u32 number = load::placeById(app, arena::memory(app, u32(saved + 0x1780)));
    if (s32(number) < 0)
        return 0;
    putd(arena, saved + 0x177c, number);
    number = load::placeById(app, arena::memory(app, u32(saved + 0x17ec)));
    if (s32(number) < 0)
        return 0;
    putd(arena, saved + 0x17e8, number);
    if (s32(getd(arena, saved + 0x1994)) >= 4)
    {
        number = load::placeById(app, arena::memory(app, u32(saved + 0x1998)));
        if (s32(number) < 0)
            return 0;
        putd(arena, saved + 0x1994, number + 4);
    }
    return 1;
}

/* 0x478100: a kept race's entries' cars found by their ids; a car not found is fine for
 * the traffic's and the cops' numbers. */
nfs::u32 frontend::raceloading::savedResolveEntries(App* app, u32 saved)
{
    Arena arena(app);
    if (getd(arena, saved) != kSavedMagic)
        return 0;
    for (s32 i = 0; i < s32(getd(arena, saved + 0x19d0)); ++i)
    {
        const u32 entry = saved + u32(i) * kEntrySize;
        const u32 number = load::placeById(app, arena::memory(app, u32(entry + 0x19ec)));
        if (s32(number) >= 0)
            putd(arena, entry + 0x1a00, number);
        else
        {
            const s32 car = s32(getd(arena, entry + 0x1a00));
            if (!(car >= 0x32 && car <= 0x1f3) && !(car >= 0x1f4 && car <= 0x257))
                return 0;
        }
    }
    return 1;
}

/* 0x4781b0: a race's entries' cars' ids written beside them, for a kept race. */
nfs::u32 frontend::raceloading::savedNameEntries(App* app, u32 saved)
{
    Arena arena(app);
    if (getd(arena, saved) != kSavedMagic)
        return 0;
    for (s32 i = 0; i < s32(getd(arena, saved + 0x19d0)); ++i)
    {
        const u32 entry = saved + u32(i) * kEntrySize;
        const s32 car = s32(getd(arena, entry + 0x1a00));
        if (car < 0 || car > 0x31)
        {
            crt::memset(arena.app(), entry + 0x19ec, 0xff, 0x10);
            continue;
        }
        const u32 id = load::idOf(app, u32(car));
        if (id == 0)
            return 0;
        copyDwords(arena, entry + 0x19ec, id, 4);
    }
    return 1;
}

/* 0x4bcb00: a replay's file read, every setting of the game kept as it was but the
 * replay's own: 1 if read.  One not read leaves all of them as they were (port: the code took
 * the damaged replay's, its players' names, cars and track, and config.dat was saved with them). */
nfs::u32 frontend::raceloading::readReplayKeepingSettings(App* app)
{
    Arena arena(app);
    constexpr u32 kSettingsWords = 0x5db;
    constexpr u32 kReplayState = 0x7a3e50, kStateWords = 0x83c;
    constexpr u32 kReadingB = 0x7cda58;
    const GameSettings kept = gameSettings(arena);
    static_assert(sizeof kept == kStateWords * sizeof(u32));
    gameSettings(arena).replayMode = 2;
    arena.setDword(kReadingB, 2);
    const u32 read = load::replayRead(app) != 0 ? 1 : 0;
    copyDwords(arena, SETTINGS_ADDRESS(fileSize), kReplayState, kStateWords);
    std::memcpy(arena::memory(app, SETTINGS_ADDRESS(language)), &kept.language, kSettingsWords * sizeof(u32));
    arena.setDword(0x55fe40, arena.dword(0x7a5f44));
    arena.setDword(0x7cda54, 0);
    if (read == 0)
    {
        gameSettings(arena) = kept;
        arena.setDword(kReadingB, 0);
        gameSettings(arena).replayMode = 0;
    }
    return read;
}

/* 0x4be2f0: eax a list, edx and ebx a record's keys: that record taken out, and the last
 * slot marked free, whether it was found or not.  Records of 16 bytes from +8, a count at +4. */
nfs::u32 frontend::raceloading::listRemove(App* app, u32 list, u32 keyA, u32 keyB)
{
    Arena arena(app);
    if (list == 0 || arena.dword(list + 4) == 0)
        return list;
    const s32 count = s32(arena.dword(list + 4));
    const u32 records = list + 8;
    for (s32 i = 0; i < count; ++i)
    {
        const u32 record = records + u32(i) * 0x10;
        if (keyA != arena.dword(record + 4) || keyB != arena.dword(record + 8))
            continue;
        s32 at = i;
        for (; at < count - 1; ++at)
            copyDwords(arena, records + u32(at) * 0x10, records + u32(at) * 0x10 + 0x10, 4);
        break;
    }
    const u32 end = u32(count) * 0x10 + list;
    arena.setDword(end + 8, 0x7ffe);
    arena.setDword(list + 4, u32(count) - 1);
    return end;
}

/* 0x4dc550: eax which player's tunings, edx a car's id: its tuning there, or 0. */
nfs::u32 frontend::raceloading::tuningOf(App* app, u32 player, u32 id)
{
    const u32 tunings = player == 0 ? 0x8b9200 : player == 1 ? 0x8b88a0 : 0;
    if (tunings == 0 || id == 0)
        return 0;
    const u32 index = load::specIndexOf(app, player, id);
    if (index == 0xffffffffu)
        return 0;
    return index * 0x30 + tunings + 0x14;
}

/* 0x4dcbc0: both players' tunings copied in: the car's own edited one, or the default. */
nfs::u32 frontend::raceloading::tuningForPlayers(App* app)
{
    Arena arena(app);
    const auto tuningFor = [&](u32 which, u32 to) {
        u32 from = kDefaultTuning;
        const u32& player = gameSettings(arena).players[which].car;
        if (load::recordAt(app, player) != 0)
        {
            const u32 id = load::idOf(app, player);
            if (id != 0)
            {
                const u32 own = tuningOf(app, which, id);
                if (own != 0)
                    from = own;
            }
        }
        copyDwords(arena, to, from, 7);
    };
    tuningFor(0, SETTINGS_ADDRESS(players[0].tuning));
    tuningFor(1, SETTINGS_ADDRESS(players[1].tuning));
    return 0x1c;   // the byte count, which rep movs's setting up left in eax
}

/* ---------------------------------------------------------------------------
 * The horizon and the small ones
 * ------------------------------------------------------------------------- */

/* 0x478280: the Screen Size chosen. */
nfs::u32 frontend::raceloading::screenSizeChosen(App* app)
{
    Arena arena(app);
    return gameSettings(arena).language;
}

/* 0x478290: the number of the Screen Size chosen. */
nfs::u32 frontend::raceloading::screenSizeNumber(App* app)
{
    Arena arena(app);
    return arena.dword(screenSizeChosen(app) * 4 + 0x55d12c);
}

/* 0x4782b0: the number of the Screen Size at eax. */
nfs::u32 frontend::raceloading::screenSizeNumberOf(App* app, u32 size)
{
    Arena arena(app);
    return arena.dword(size * 4 + 0x55d12c);
}

/* 0x4782c0: on to the horizon's setting up. */
nfs::u32 frontend::raceloading::horizonStartCall(App* app)
{
    Arena arena(app);
    return horizonStart(app);
}

/* 0x4782d0: on to the horizon's freeing. */
nfs::u32 frontend::raceloading::horizonFreeCall(App* app)
{
    Arena arena(app);
    return horizonFree(app);
}

/* 0x4782e0: eax a view, esi where its two words go, from 0x47a880. */
void frontend::raceloading::skyViewTo(App* app, u32 view, u32* out)
{
    render::viewSkyMade(app, view, out);
}

/* 0x478320: eax a piece's shape, edx and ebx where its width and height go. */
nfs::u32 frontend::raceloading::shapeSize(App* app, u32 shape, u32* width, u32* height)
{
    Arena arena(app);
    *width = arena.word(shape);
    const u32 tall = arena.word(shape + 2);
    *height = tall;
    return tall;
}

/* 0x478b70: the horizon's eight pieces, of 44 bytes each from eax. */
nfs::u32 frontend::raceloading::horizonSetPieces(App* app, u32 pieces)
{
    Arena arena(app);
    constexpr u32 kPieceSize = 44;
    for (u32 i = 0; i < 8; ++i)
        arena.setDword(0x55d1d0 + 4 * i, pieces + i * kPieceSize);
    return 7 * kPieceSize;
}

/* 0x478bb0: the horizon's sixteen pieces, the second eight the first again, mirrored
 * when [0x55d15c] says so, and how high each is against the highest.  The seventeenth
 * height is the array's word past the sixteen, unset: the game's own slip, kept. */
nfs::u32 frontend::raceloading::horizonMeasure(App* app)
{
    Arena arena(app);
    constexpr u32 kPieces = 0x55d1d0;
    constexpr u32 kUsed = 0x6ff95c;
    constexpr u32 kHeights = 0x7001e8;
    u32 heights[17] = {};  // the seventeenth stays unset
    u32 width = 0;
    stopCheck(app);
    s32 highest = 1;
    for (u32 i = 0; i < 0x10; ++i)
    {
        stopCheck(app);
        const u32 from = arena.dword(0x55d15c) != 0 && i > 7 ? 0xf - i : i;
        arena.setDword(kUsed + 4 * i, arena.dword(kPieces + 4 * (from % 8)));
        shapeSize(app, arena.dword(kUsed + 4 * i), &width, &heights[i]);
        const s32 height = s32(heights[i]);
        if (highest < height)
            highest = height;
    }
    u32 last = 0;
    for (u32 i = 0; i <= 0x10; ++i)
    {
        last = stopCheck(app);
        arena.setFloat(kHeights + 4 * i, float(fp::div(Float(s32(heights[i])), Float(highest))));
    }
    return last;
}

/* 0x478c70: the horizon's setting up. */
nfs::u32 frontend::raceloading::horizonStart(App* app)
{
    Arena arena(app);
    return horizonMeasure(app);
}

/* 0x478c80: the horizon's block freed, and a render state set back. */
nfs::u32 frontend::raceloading::horizonFree(App* app)
{
    Arena arena(app);
    constexpr u32 kBlock = 0x55d278;
    const u32 block = arena.dword(kBlock);
    if (block != 0)
    {
        ea::purgeBlock(app, block);
        arena.setDword(kBlock, 0);
    }
    graphics::sendState(app, 0x15, 0);
    return 1;
}

/* 0x4a33d0: whether to stop loading: asked for, [0x55e88c] is set and the screen says so. */
nfs::u32 frontend::raceloading::stopCheck(App* app)
{
    Arena arena(app);
    constexpr u32 kStopAsked = 0x55e88c;
    if (frontend::eadisplay::keyStateByte(app, 1u) == 0)
        return 0;
    arena.setDword(kStopAsked, 1);
    graphics::loadingAborted(app);
    return 1;
}

/* 0x4b7c20: the cop's light kept. */
nfs::u32 frontend::raceloading::copKeepLight(App* app)
{
    Arena arena(app);
    const u32 light = arena.dword(0x7d3684);
    arena.setDword(0x55fe28, light);
    return light;
}

/* 0x4b7c60: the track's cop's model loaded, by the track: "%scopN". */
nfs::u32 frontend::raceloading::copLoadModel(App* app)
{
    Arena arena(app);
    constexpr u32 kCarsFolder = 0x7a2934;
    static const u32 kFormats[9] = { 0x53ff88, 0x53ff90, 0x53ff98, 0x53ffa0, 0x53ff88,
                                       0x53ff90, 0x53ff98, 0x53ffa0, 0x53ffa8 };
    decompiled::sunLightingReset(app);  // 0x49d640's core (its eax, 0, not read)
    arena.setDword(0x55fe28, arena.dword(0x7d3684));
    const u32 track = gameSettings(arena).track;
    const u32 format = track > 8 ? 0x53ff90 : kFormats[track];
    // The name as sprintf makes it, on the host.
    const std::string name = crt::host::format(app, format, arena::Words{kCarsFolder});
    const u32 loaded = load::host::modelLoaded(app, name.c_str(), 0x20, 0);
    const u32 model = loaded;
    arena.setDword(0x55fe2c, model);
    return model;
}

/* 0x4bc830: the race's things loaded, a stop looked for after each; what the last check
 * returned stays in eax. */
nfs::u32 frontend::raceloading::raceSteps(App* app)
{
    // The code calls the empty hook 0x421360 first (push ebp, mov ebp, esp, pop ebp, ret): nothing.
    stopCheck(app);
    simeffects::skidStripsTake(app);
    stopCheck(app);
    simeffects::wheelMarksResetAtLoad(app);
    stopCheck(app);
    // The code calls it with eax and ebx 0.
    port::hud::hudStartedOf(app);
    stopCheck(app);
    render::buffersCleared(app);
    return stopCheck(app);
}

/* 0x4bc870: the same for the race's resetting; the last two without a check. */
nfs::u32 frontend::raceloading::raceResetSteps(App* app)
{
    collide::raceViewDistanceChosen(app);
    stopCheck(app);
    rendersky::flashesReset(app);
    stopCheck(app);
    racetick::weatherStart(app);
    stopCheck(app);
    simcameras::depthOffsets(app);
    stopCheck(app);
    menustart::resetRaceMouse(app);
    return rendercars::arenaRewind(app);
}

}
