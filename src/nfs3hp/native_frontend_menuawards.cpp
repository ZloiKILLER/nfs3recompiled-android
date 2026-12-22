#include "native_frontend_menuawards.h"
#include "native_collide.h"
#include "native_load_saves.h"
#include "crt.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_ea_support.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_glue.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_loop.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_menuresults.h"
#include "native_frontend_menupointer.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_netsession.h"
#include "native_frontend_screen.h"
#include "native_frontend_showcase.h"
#include "native_graphics.h"
#include "native_load_cardb.h"
#include "menu_records.h"
#include "port.h"
#include "port_buttons.h"
#include "port_dialogs.h"
#include "port_draw2d.h"
#include "port_fields.h"
#include "port_loop.h"
#include "port_shapes.h"
#include "port_sound_effects.h"
#include "port_sound_speech.h"
#include "port_text.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include "native_arena.h"

/* What the menus' screens lean on between 0x44bdd0 and 0x457680:
 *
 *   the menu loop's pass over the shown screen;
 *   the race's awards, won as the race's results are built and spoken as the
 *   postgame sheets go by;
 *   the records' tables: sorted, inserted into, and the RECORDS sheet's list
 *   (an item's own widget, 0x18 in the registry), its drawing and keys;
 *   the text that fits a column;
 *   the keys typed on any screen that unlock things (the game's codes);
 *   the showcase's car sheets (statistics, specifications, the list of a class
 *   and the comparison of two);
 *   the race's results as the menus keep them: copied from the race's cars,
 *   scored, and written out for the sheets;
 *   the direction pad widget (0x22 in the registry).
 *
 * Each function a typed core in frontend::menuawards (native_frontend_menuawards.h), its locals C++'s: the
 * menus' handlers among them are run by ID (menu_handlers_screens2.cpp), and the menu files' cores
 * call each other as C++.  The typed cores of the port and the libraries are called as C++.  Where such a core still takes a text or a
 * buffer only at an address of the game's memory, the text is in the arena for the call
 * (arena::LocalText) until it has a host form -- each such place says so. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::u32;
using App = nfs::App;

// The game's state.
constexpr u32 kInRace = 0x559234;
constexpr u32 kShownMenu = 0x559230;
constexpr u32 kPointerX = 0x55e5e4;
constexpr u32 kPointerY = 0x55e5e8;
constexpr u32 kPointerPressed = 0x664658;     // the last input came from the mouse: a press
constexpr u32 kGraphicsFlags = 0x7a3a58;      // byte
constexpr std::uint8_t kHardware3D = 0x02;
constexpr u32 kTicks = 0x79c1a4;

std::int32_t signedWord(const Arena& arena, u32 address)
{
    return std::int16_t(arena.word(address));
}

std::int32_t signedDword(const Arena& arena, u32 address)
{
    return std::int32_t(arena.dword(address));
}

/* What an inline strcpy leaves as its result: the terminator in the low byte, over what was there. */
constexpr u32 afterInlineCopy(u32 before)
{
    return before & 0xffffff00;
}

void copyDwords(Arena& arena, u32 to, u32 from, std::uint32_t count)
{
    arena.copyDwords(to, from, count);
}

/* ---------------------------------------------------------------------------
 * The menu loop's pass
 * ------------------------------------------------------------------------- */

constexpr u32 kSkipPump = 0x559264;           // nonzero: not on this pass
constexpr u32 kPassResult = 0x559254;

/* 0x44bdd0: a pass over the shown screen: its items drawn, and what they
 * answered, or a dialog's over them; the fonts flushed, the pointer on top, the
 * items told.
 *
 * port: before that the menus are told where the pointer stands.  The pause menu takes its keys 32 times a second and
 * not at all in the pause's first half second (a second in a network race, racemain::pauseMenuStep), looks up
 * the item under the pointer where the time before left it, and only then reads the mouse (racePauseMenuInput).
 * The frames drawn between read the mouse too and keep its click for the menu: a finger that tapped between two
 * of its turns pressed the item highlighted before, or answered a dialog with the button highlighted before. */
void menuDrawPassBody(App* app, Arena& arena)
{
    if (arena.dword(kSkipPump) == 0)
    {
        frontend::gamesession::panelDraw(app);
    }
    u32 answer = u32(port::loop::drawItemsOf(app, arena.dword(kShownMenu)));
    if (port::dialogs::dialogShownOf(app) != 0)
        answer = u32(port::dialogs::dialogPassOf(app));
    port::text::fontsDrawn(app);
    collide::pointerDrawn(app);
    port::text::host::pointerFollowed(app);
    port::loop::passItemsOf(app, arena.dword(kShownMenu));
    arena.setDword(kPassResult, answer);
}

/* 0x44be20: out of the menus, and any dialog closed. */
void menuLeaveBody(App* app, Arena& arena)
{
    arena.setDword(kInRace, 0);
    port::dialogs::closeDialogOf(app);
}

/* ---------------------------------------------------------------------------
 * The race's awards: for each award a flag for each player, spoken as the
 * sheets go by.
 * ------------------------------------------------------------------------- */

constexpr u32 kAwards = 0x664440;
constexpr std::uint32_t kAwardsBytes = 0x68;

constexpr u32 kResultCount = 0x677d30;        // the race's group
constexpr u32 kAwardTrack = 0x55d020;         // the track a tournament's awards are for
constexpr u32 kSheet = 0x55936c;              // which of the postgame's sheets
constexpr u32 kAwardedCar = 0x6fdc30;

namespace participant
{
constexpr u32 kDriver = 0x1f0;                // the index in the drivers' table
constexpr u32 kFlags = 0x200;
constexpr std::uint8_t kFinisher = 0x01;
constexpr std::uint8_t kRemoteSide = 0x04;
constexpr std::uint8_t kInKnockoutTable = 0x08;
constexpr std::uint8_t kLapResult = 0x20;
constexpr std::uint8_t kOut = 0x80;
constexpr u32 kCar = 0x220;                   // its car's record
constexpr u32 kTime = 0x238;
constexpr u32 kLapTimes = 0x240;              // an int per lap
constexpr u32 kTopSpeed = 0x2b8;              // float
constexpr u32 kPlace = 0x2bc;
constexpr u32 kState = 0x2c4;
constexpr u32 kDuelsBeaten = 0x2cc;
constexpr std::uint32_t kBytes = 0x9ac;
}
constexpr u32 kCarSlot = 0x10;                // a car's record: the player's slot
constexpr u32 kCarIdent = 0x14;
constexpr std::uint32_t kStateDisqualified = 2;
constexpr std::uint32_t kStateDidNotFinish = 4;

u32 awardFlag(u32 award, u32 player)
{
    return kAwards + award * 8 + player * 4;
}

/* 0x44e7d0: no one has won anything. */
u32 awardsClearBody(Arena& arena)
{
        return ea::clearBytes(arena.app(), kAwards, kAwardsBytes);
}

/* 0x44e7f0: an award flagged for a player. */
void awardsGrantBody(Arena& arena, u32 award, u32 player)
{
    const u32 offset = player * 4;
    arena.setDword(kAwards + offset + award * 8, 1);
}

/* 0x44e820: what a player won in this race, by the kind of race.  Each award
 * is the first place of a sort, but for a duel's and a knockout's. */
void awardsForRaceBody(App* app, Arena& arena, u32 player)
{
    const u32 id = player == 1 ? player : gameSettings(arena).localPlayer;
    u32 found = frontend::menuscreens::resultsParticipantById(app, 0, id);
    if (found == 0)
    {
        found = frontend::menuscreens::resultsParticipantById(app, 1, id);
        if (found == 0)
            return;
    }
    const auto grant = [&](u32 award) {
        return frontend::menuawards::awardsGrant(app, award, player);
    };
    const auto sorted = [&](u32 key, u32 descending) {
        frontend::menuscreens::resultsSort(app, 0, key, descending);
    };
    // What a lookup leaves in eax is its answer, which the code goes on with.
    const auto nth = [&](u32 index) {
        return frontend::menuscreens::resultsNth(app, 0, index, 0, 0);
    };

    const u32 raceType = gameSettings(arena).raceType;
    switch (raceType)
    {
    case 0:
    {
        // A single race of more than one: the winner's.
        if (signedDword(arena, kResultCount) <= 1)
            return;
        sorted(1, 0);
        if (nth(0) == found)
            grant(0xa);
        return;
    }
    case 1:
    {
        // A tournament: on its track, the first three.
        if (arena.dword(kAwardTrack) != gameSettings(arena).track)
            return;
        sorted(4, 1);
        if (nth(0) == found)
            grant(7);
        else if (nth(1) == found)
            grant(8);
        else if (nth(2) == found)
            grant(9);
        return;
    }
    case 2:
    {
        // A knockout, but for the car that was awarded already.
        const u32 car = arena.dword(found + participant::kCar);
        if (arena.dword(kAwardedCar) == placeAt<u32>(arena.app(), car + kCarIdent))
            return;
        const u32 track = gameSettings(arena).track;
        if (track == 8)
        {
            sorted(1, 0);
            grant(nth(0) == found ? 6 : 3);
            return;
        }
        if (arena.dword(found + participant::kState) == kStateDisqualified)
            grant(3);
        else
            grant(u32(std::int32_t(gameSettings(arena).knockout.tracks[5])) == track ? 5 : 4);
        return;
    }
    case 3:
        // A duel.
        if ((arena.byte(found + participant::kFlags) & participant::kLapResult) != 0)
        {
            if (std::int32_t(gameSettings(arena).pursuitWinCount) > signedDword(arena, found + participant::kDuelsBeaten))
                return;
            grant(0xb);
            return;
        }
        if (arena.dword(found + participant::kState) == kStateDidNotFinish)
            return;
        sorted(1, 0);
        if (nth(0) == found)
            grant(0xc);
        return;
    default:
        return;
    }
}

/* An award and the line a car says for it. */
struct AwardLine
{
    u32 award;
    u32 line;
};

constexpr AwardLine kFirstLines[] = { { 2, 1 }, { 1, 0 }, { 0, 2 } };
constexpr AwardLine kRaceLines[] = { { 0xa, 0xa }, { 0xc, 9 } };
constexpr AwardLine kTournamentLines[] = { { 7, 5 }, { 8, 6 }, { 9, 7 } };
constexpr AwardLine kKnockoutLines[] = { { 3, 0xf }, { 6, 0xe }, { 4, 0xc }, { 5, 0xd } };
constexpr AwardLine kDuelLines[] = { { 0xb, 8 } };

/* 0x44ea60: the next line of this kind that a player has won said, one a pass,
 * and its flag spent.  Awards 1 and 2 with award 0 are one line. */
u32 awardsSpeakBody(App* app, Arena& arena, u32 kind)
{
    const u32 players = gameSettings(arena).playMode == 1 ? 2 : 1;
    const u32 status = u32(port::spokenStatusOf(app));
    if (status == 0)
        return status;
    const auto sayLines = [&](u32 player, const AwardLine* lines, std::size_t count, u32& said) {
        for (std::size_t i = 0; i < count; ++i)
        {
            if (arena.dword(awardFlag(lines[i].award, player)) != 0)
            {
                said = u32(port::carLineSpoken(app, lines[i].line, player));
                arena.setDword(awardFlag(lines[i].award, player), 0);
                return true;
            }
        }
        return false;
    };
    for (u32 player = 0; player < players; ++player)
    {
        u32 said = 0;
        switch (kind)
        {
        case 0:
            for (const AwardLine both : { AwardLine{ 1, 3 }, AwardLine{ 2, 4 } })
            {
                if (arena.dword(awardFlag(both.award, player)) != 0 && arena.dword(awardFlag(0, player)) != 0)
                {
                    port::carLineSpoken(app, both.line, player);
                    arena.setDword(awardFlag(both.award, player), 0);
                    arena.setDword(awardFlag(0, player), 0);
                    return 0;
                }
            }
            if (sayLines(player, kFirstLines, std::size(kFirstLines), said))
                return said;
            break;
        case 1:
            if (sayLines(player, kRaceLines, std::size(kRaceLines), said))
                return said;
            break;
        case 2:
            if (sayLines(player, kTournamentLines, std::size(kTournamentLines), said))
                return said;
            break;
        case 3:
            if (sayLines(player, kKnockoutLines, std::size(kKnockoutLines), said))
                return said;
            break;
        case 4:
            if (sayLines(player, kDuelLines, std::size(kDuelLines), said))
                return said;
            break;
        default:
            break;
        }
    }
    return players;
}

/* 0x44ed30: the lines of the sheet shown. */
u32 awardsSpeakForSheetBody(App* app, Arena& arena)
{
    const u32 raceType = gameSettings(arena).raceType;
    switch (arena.dword(kSheet))
    {
    case 1:
        frontend::menuawards::awardsSpeak(app, 0);
        break;
    case 2:
        frontend::menuawards::awardsSpeak(app, u32(raceType == 2 ? 3 : 1));
        break;
    case 3:
        if (raceType == 1)
            frontend::menuawards::awardsSpeak(app, 2);
        else if (raceType == 3)
            frontend::menuawards::awardsSpeak(app, 4);
        break;
    default:
        break;
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * The records' tables.  0x44f670 chooses a track's and a number of laps': its
 * ten records, in the order they came, and the holder of its best lap; a table
 * of shorts ranks them by the key asked for.
 * ------------------------------------------------------------------------- */

constexpr u32 kRecordsFile = 0x559408;
constexpr u32 kRecordsList = 0x55940c;        // the chosen list: its count, then its records
constexpr u32 kRecordHolder = 0x559410;
constexpr u32 kRecordsSortKey = 0x559414;
constexpr u32 kRecordsRanks = 0x6645d0;       // int16[10]: which record is at each rank

constexpr std::uint32_t kRecordBytes = 0x31c;
constexpr std::uint32_t kMostRecords = 10;
constexpr std::uint32_t kRecordsByLapsClass = 0x15634;
constexpr std::uint32_t kRecordsByTrack = 0x1f1c;
constexpr std::uint32_t kRecordsLists = 0x16e0; // the lists in the records' file

namespace record
{
constexpr u32 kRank = 0x00;
constexpr u32 kDriver = 0x04;                 // char[11]
constexpr u32 kCarName = 0x0f;
constexpr u32 kCarLine0 = 0x10f;
constexpr u32 kCarLine1 = 0x20f;
constexpr u32 kTime = 0x310;                  // int
constexpr u32 kSpeed = 0x314;                 // float
constexpr u32 kAids = 0x318;                  // int16: whether any aid was on
constexpr u32 kNew = 0x31a;                   // int16; bit 0, this race's
}

// The holder of a list's best lap: the time, whether it is this race's, the names.
constexpr u32 kHolderIsNew = 0x04;
constexpr u32 kHolderDriver = 0x08;
constexpr u32 kHolderCarLine0 = 0x13;
constexpr u32 kHolderCarLine1 = 0x113;

constexpr std::uint32_t kSortByTime = 4;

/* What fp::compare's status word says, as sahf hands it to a jump. */
constexpr std::uint16_t kStatusBelow = 0x0100;  // c0: below, or unordered
constexpr std::uint16_t kStatusEqual = 0x4000;  // c3: equal, or unordered

/* 0x44f6e0, qsort's: two records' places (eax and edx their slots) by the key
 * at 0x559414, and by the time when that key finds them the same. */
u32 compareRecords(Arena& arena, u32 a, u32 b)
{
    const auto byTime = [&]() -> std::int32_t {
        const std::int32_t timeA = signedDword(arena, a + record::kTime);
        const std::int32_t timeB = signedDword(arena, b + record::kTime);
        return timeB > timeA ? -1 : timeB < timeA ? 1 : 0;
    };
    std::int32_t order = 0;
    switch (arena.dword(kRecordsSortKey))
    {
    case 1:
    case 4:
        order = byTime();
        break;
    case 2:
        order = std::int32_t(crt::stricmp(arena.app(), a + record::kDriver, b + record::kDriver));
        break;
    case 3:
        order = std::int32_t(crt::stricmp(arena.app(), a + record::kCarName, b + record::kCarName));
        break;
    case 5:
    {
        // The fastest first; unordered, the same.
        const std::uint16_t status = fp::compare(nfs::Float(arena.floatAt(a + record::kSpeed)),
                                                 nfs::Float(arena.floatAt(b + record::kSpeed)));
        if (status & kStatusBelow)
            order = 1;
        if (!(status & (kStatusBelow | kStatusEqual)))
            order = -1;
        if (status & kStatusEqual)
            order = 0;
        break;
    }
    case 6:
    {
        const std::int32_t aidsA = signedWord(arena, a + record::kAids);
        const std::int32_t aidsB = signedWord(arena, b + record::kAids);
        order = aidsA < aidsB ? 1 : aidsA > aidsB ? -1 : 0;
        break;
    }
    default:
        break;
    }
    if (order == 0)
        order = byTime();
    return u32(order);
}

/* 0x44f6e0 as qsort calls it: the records at its two slots. */
u32 recordsCompareBody(Arena& arena, u32 slotA, u32 slotB)
{
    return compareRecords(arena, arena.dword(slotA), arena.dword(slotB));
}

/* qsort (the runtime's, 0x4ee4f8) of the list's places by 0x44f6e0.  A list holds ten records at
 * most (recordsInsert), and the runtime's qsort sorts fewer than 16 by its shell sort -- steps of
 * three and one, each comparison of the earlier with the later, a swap when the earlier is above --
 * so that is all of it here, on the host array (crt_*.cpp, qsortOf, has the whole). */
void sortPlaces(Arena& arena, u32 (&places)[kMostRecords], u32 count)
{
    if (count <= 1)
        return;
    for (std::int32_t shell = 3; shell > 0; shell -= 2)
        for (u32 step = u32(shell), p1 = step; p1 < count; p1 += step)
            for (u32 p2 = p1; p2 > 0; p2 -= step)
            {
                if (std::int32_t(compareRecords(arena, places[p2 - step], places[p2])) <= 0)
                    break;
                std::swap(places[p2], places[p2 - step]);
            }
}

/* 0x44f830: the ranks by a key.  The list's records in an array, sorted by qsort, and each one's
 * number found again. */
u32 recordsSortByBody(Arena& arena, u32 key)
{
    u32 places[kMostRecords];
    const u32 list = arena.dword(kRecordsList);
    for (u32 i = 0; i < kMostRecords; ++i)
    {
        arena.setWord(kRecordsRanks + 2 * i, 0xffff);
        places[i] = list + 4 + i * kRecordBytes;
    }
    arena.setDword(kRecordsSortKey, key);
    // Its count as the list has it; never past the ten the array has (recordsInsert keeps it so).
    sortPlaces(arena, places, std::min(arena.dword(list), kMostRecords));
    std::int32_t rank = 0;
    for (; rank < signedDword(arena, arena.dword(kRecordsList)); ++rank)
    {
        const u32 place = rank < std::int32_t(kMostRecords) ? places[rank] : 0;
        const u32 first = arena.dword(kRecordsList);
        for (std::int32_t number = 0; number < signedDword(arena, first); ++number)
        {
            if (first + 4 + u32(number) * kRecordBytes == place)
                arena.setWord(kRecordsRanks + 2 * rank, std::uint16_t(number));
        }
    }
    return u32(rank);
}

/* 0x44f8d0: how many records a track's list has, for a class of laps of three. */
u32 recordsCountBody(Arena& arena, u32 track, u32 lapsClass)
{
    const u32 ofClass = u32(std::int32_t(lapsClass) % 3) * kRecordsByLapsClass + arena.dword(kRecordsFile);
    return arena.dword(ofClass + track * kRecordsByTrack + kRecordsLists);
}

/* 0x44f910: the record at a rank, if there is one. */
u32 recordByRankBody(Arena& arena, u32 rank)
{
    if (arena.dword(kRecordsFile) == 0 || std::int32_t(rank) > std::int32_t(kMostRecords))
        return 0;
    const std::int32_t number = signedWord(arena, kRecordsRanks + rank * 2);
    if (number < 0)
        return 0;
    const u32 list = arena.dword(kRecordsList);
    if (number > signedDword(arena, list))
        return 0;
    return list + 4 + u32(number) * kRecordBytes;
}

/* 0x44f960: whether a time gets into the list: there is room, or it beats the
 * last. */
u32 recordsTimeQualifiesBody(App* app, Arena& arena, u32 time)
{
    if (signedDword(arena, arena.dword(kRecordsList)) < std::int32_t(kMostRecords))
        return 1;
    frontend::menuawards::recordsSortBy(app, kSortByTime);
    const u32 last =
        frontend::menuawards::recordByRank(app, arena.dword(arena.dword(kRecordsList)) - 1);
    if (last == 0 || std::int32_t(time) < signedDword(arena, last + record::kTime))
        return 1;
    return 0;
}

/* 0x44f9b0: no record of any track or laps is this race's any more. */
u32 recordsClearMarksBody(App* app, Arena& arena)
{
    u32 found = 0;
    for (u32 lapsClass = 0; lapsClass < 3; ++lapsClass)
    {
        for (u32 track = 0; track < 11; ++track)
        {
            frontend::menuscreens::recordsSelect(app, track, lapsClass);
            arena.setDword(arena.dword(kRecordHolder) + kHolderIsNew, 0);
            frontend::menuawards::recordsSortBy(app, kSortByTime);
            for (u32 rank = 0; rank < kMostRecords; ++rank)
            {
                found = frontend::menuawards::recordByRank(app, rank);
                if (found != 0)
                    arena.setWord(found + record::kNew, 0);
            }
        }
    }
    return found;
}

/* A record as the list keeps it (record::), built on the host before it goes in. */
using RecordBytes = std::array<std::uint8_t, kRecordBytes>;

void putBytes(Arena& arena, u32 to, const std::uint8_t* from, std::uint32_t count)
{
    for (std::uint32_t i = 0; i < count; ++i)
        arena.setByte(to + i, from[i]);
}

/* 0x44fa10: a record, by value on the stack, into the list: at its end, or
 * over the slowest when it is full; then each one's rank written into it. */
u32 recordsInsertBody(App* app, Arena& arena, const RecordBytes& newRecord)
{
    frontend::menuawards::recordsSortBy(app, kSortByTime);
    const u32 list = arena.dword(kRecordsList);
    const u32 count = arena.dword(list);
    if (count == kMostRecords)
    {
        const u32 slowest = frontend::menuawards::recordByRank(app, kMostRecords - 1);
        putBytes(arena, slowest, newRecord.data(), kRecordBytes);
    }
    else
    {
        putBytes(arena, list + 4 + count * kRecordBytes, newRecord.data(), kRecordBytes);
        arena.setDword(list, arena.dword(list) + 1);
    }
    frontend::menuawards::recordsSortBy(app, kSortByTime);
    u32 found = 0;
    for (u32 rank = 0; rank < kMostRecords; ++rank)
    {
        found = frontend::menuawards::recordByRank(app, rank);
        if (found == 0)
            break;
        arena.setDword(found + record::kRank, rank);
    }
    return found;
}

/* 0x44fb20: whether the holder of the best lap is this race's. */
u32 recordsHolderMarkBody(Arena& arena)
{
    return arena.dword(arena.dword(kRecordHolder) + kHolderIsNew);
}

/* 0x44fb30: a new holder of the best lap, its names copied in.  Ecx left with the mark. */
u32 recordsSetHolderBody(Arena& arena, const char* driver, const char* line0, const char* line1, u32 time,
                           u32 mark)
{
    const u32 holder = arena.dword(kRecordHolder);
    arena.setDword(holder, time);
    arena.setDword(holder + kHolderIsNew, mark);
    arena::putText(arena.app(), holder + kHolderDriver, driver);
    arena::putText(arena.app(), arena.dword(kRecordHolder) + kHolderCarLine0, line0);
    arena::putText(arena.app(), arena.dword(kRecordHolder) + kHolderCarLine1, line1);
    return afterInlineCopy(arena.dword(kRecordHolder));
}

/* ---------------------------------------------------------------------------
 * The RECORDS sheet: an item (widget 0x18, menu::kRecords), its columns and rows from the .MNU.
 * ------------------------------------------------------------------------- */

constexpr u32 kSheetTrack = 0x559418;
constexpr u32 kSheetLapsClass = 0x55941c;
constexpr u32 kRecordsAnimated = 0x662968;    // after a race: this race's records stand out

// The widget's record: native_frontend_menuawards.h.
using frontend::menuawards::SheetBox;
using frontend::menuawards::kSheetColumns;
using frontend::menuawards::RecordsSheetItem;

constexpr std::int32_t kSheetOutAt = 0x2a8;
constexpr std::int32_t kSheetSlideStep = 0x14;

RecordsSheetItem& sheetAt(App* app, u32 item)
{
    return port::record<RecordsSheetItem>(app, item);
}

/* 0x49c1f0: whether the menus' pointer is inside a box of the sheet's. */
bool pointerIn(App* app, const SheetBox& box)
{
    return frontend::glue::pointerInBoxOf(app, box.top, box.left, box.width, box.height) != 0;
}

/* A box's two dwords as the code loads them: the top and left, the width and height. */
u32 placeWord(const SheetBox& box)
{
    return u32(std::uint16_t(box.top)) | u32(std::uint16_t(box.left)) << 16;
}
u32 sizeWord(const SheetBox& box)
{
    return u32(std::uint16_t(box.width)) | u32(std::uint16_t(box.height)) << 16;
}

constexpr std::uint32_t kGreyedOut = 0x4a96;    // a colour: while keys are being read
constexpr std::uint32_t kWhite = 0xffffff;
constexpr std::uint32_t kYellow = 0xffe440;
constexpr std::uint32_t kLineLight = 0xffd59428;
constexpr std::uint32_t kLineDark = 0xff0000aa;
constexpr std::uint32_t kHeaderFrame = 0xffffe440;
constexpr std::uint32_t kRowColour = 0xff649dfd;
constexpr std::uint32_t kMenuFont = 0x12;

/* 0x44fc00: the mark on the column the list is sorted by. */
u32 recordsSheetSortMarkBody(App* app, u32 item)
{
    const RecordsSheetItem& sheet = sheetAt(app, item);
    const std::uint16_t chosen = std::uint16_t(std::uint16_t(sheet.sortKey) - 1);
    const u32 column = chosen <= 5 ? chosen : 0;
    const SheetBox& box = sheet.columnBoxes[column];
    return frontend::menuresults::drawColumnSortMark(app, placeWord(box), sizeWord(box),
                                               u32(std::int32_t(sheet.sortMarkShape)));
}

/* 0x44fc70: the sheet, on every pass: sliding in or out, its lines, its
 * headers with the pointer's lit, a row for each record shown (place, driver,
 * car, time, speed, aids), the holder of the best lap under them, the scrolling
 * arrows.  Edx left as the code leaves it. */
u32 recordsSheetDrawBody(App* app, Arena& arena, u32 item, u32 hovering)
{
    // By address: the widget's type it hands in edx, which the core does not take, is the edx the
    // function leaves when the sheet is not shown.
    if (frontend::loop::shownNow(arena.app(), item) == 0)
        return 0;
    RecordsSheetItem& sheet = sheetAt(app, item);

    // Going out, coming in.
    if (sheet.slide == 2)
    {
        const std::uint16_t x = std::uint16_t(std::uint16_t(sheet.slideX) + kSheetSlideStep);
        sheet.slideX = std::int16_t(x);
        if (std::int16_t(x) >= kSheetOutAt)
        {
            sheet.slideX = std::int16_t(kSheetOutAt);
            sheet.slide = 3;
        }
    }
    if (sheet.slide == 1)
    {
        sheet.slideX = std::int16_t(std::uint16_t(std::uint16_t(sheet.slideX) - kSheetSlideStep));
        if (sheet.slideX <= sheet.x)
        {
            sheet.slide = 0;
            sheet.slideX = sheet.x;
        }
    }
    if (sheet.slide == 3)
        return 0;

    const u32 grey = u32(port::loop::keysTaken(app));
    const auto ifNotGrey = [&](std::uint32_t colour) { return grey != 0 ? kGreyedOut : colour; };

    // Another track or number of laps: from the top.
    if (u32(std::int32_t(sheet.shownTrack)) != arena.dword(kSheetTrack)
        || u32(std::int32_t(sheet.shownLapsClass)) != arena.dword(kSheetLapsClass))
    {
        sheet.firstRow = 0;
    }
    sheet.shownTrack = std::int16_t(arena.word(kSheetTrack));
    sheet.shownLapsClass = std::int16_t(arena.word(kSheetLapsClass));

    frontend::menuawards::recordsSheetLayout(app, item);
    frontend::menuscreens::recordsSelect(app, arena.dword(kSheetTrack), arena.dword(kSheetLapsClass));
    frontend::menuawards::recordsSortBy(app, u32(std::int32_t(sheet.sortKey)));

    std::int32_t width = 0;
    for (u32 column = 0; column < kSheetColumns; ++column)
        width += sheet.columnWidths[column];
    const std::int32_t height = sheet.rowHeight * (sheet.rows + 1);
    const std::int32_t records =
        std::int32_t(frontend::menuawards::recordsCount(app, arena.dword(kSheetTrack), arena.dword(kSheetLapsClass)));
    const bool scrolls = records > 1;

    const auto slideX = [&]() { return std::int32_t(sheet.slideX); };
    const auto topY = [&]() { return std::int32_t(sheet.y); };
    const auto rowHeight = [&]() { return std::int32_t(sheet.rowHeight); };
    const auto rows = [&]() { return std::int32_t(sheet.rows); };
    const auto box = [&](std::int32_t x, std::int32_t y, std::int32_t w, std::int32_t h, std::uint32_t c0,
                         std::uint32_t c1, std::uint32_t c2, std::uint32_t c3) {
        const std::uint32_t colours[] = { c0, c1, c2, c3 };
        port::draw2d::shadedBox(app, x, y, w, h, colours);
    };

    // The frame.
    box(slideX() - 2, topY() - 2, width + 4, 2, kLineDark, kLineLight, kLineLight, kLineDark);
    box(slideX() - 2, topY() + height + 2, width + 4, 2, kLineLight, kLineLight, kLineLight, kLineLight);
    box(slideX() - 2, topY() - 2, 2, height + 4, kLineDark, kLineDark, kLineLight, kLineLight);
    box(slideX() + width, topY() - 2, 2, height + 4, kLineLight, kLineLight, kLineLight, kLineLight);
    box(slideX(), topY() + rowHeight() - 1, width, 2, kLineDark, kLineLight, kLineLight, kLineDark);
    if (rows() < records)
    {
        port::draw2d::outline(app, u32(sheet.upBox.left - 3),
                                                    u32(sheet.upBox.top - 1), 0x12, u32(height + 4), kLineLight);
    }
    // Between the rows and the columns.
    std::int32_t lineY = topY() + rowHeight();
    for (std::int32_t row = 0; row < rows(); ++row)
    {
        box(slideX(), lineY, width, 1, kLineDark, kLineLight, kLineLight, kLineDark);
        lineY += rowHeight();
    }
    std::int32_t lineX = slideX() + sheet.columnWidths[0];
    for (u32 column = 1; column < kSheetColumns; ++column)
    {
        box(lineX, topY(), 1, height + 2, kLineDark, kLineDark, kLineLight, kLineLight);
        lineX += sheet.columnWidths[column];
    }
    if (sheet.slide == 0 && scrolls)
        frontend::menuawards::recordsSheetSortMark(app, item);

    // The columns: their alignments, and each one's text from its left.
    constexpr std::int32_t kAlign[kSheetColumns] = { 5, 3, 3, 5, 5, 5 };
    const std::int32_t textX[kSheetColumns] = {
        sheet.columnWidths[0] / 2, 3, 3, sheet.columnWidths[3] / 2, sheet.columnWidths[4] / 2,
        sheet.columnWidths[5] / 2,
    };

    // The headers.
    for (u32 column = 0; column < kSheetColumns; ++column)
    {
        const SheetBox& header = sheet.columnBoxes[column];
        const std::int32_t x = textX[column] + header.left;
        const std::int32_t y = header.height / 2 + header.top - 5;
        const u32 title = sheet.titles[column];
        const bool lit = scrolls && hovering != 0 && pointerIn(app, header);
        if (lit)
        {
            port::draw2d::outline(app, u32(header.left + 1), u32(header.top),
                                                        u32(header.width - 1), u32(header.height - 1), kHeaderFrame);
        }
        port::text::menuTextDrawn(app, title, u32(x), u32(y), kMenuFont,
                                                        u32(kAlign[column]), ifNotGrey(lit ? kYellow : kLineLight));
    }

    // The rows.
    const auto columnsTo = [&](u32 columns) {
        std::int32_t x = slideX();
        for (u32 column = 0; column < columns; ++column)
            x += sheet.columnWidths[column];
        return x;
    };
    std::int32_t rowY = topY() + rowHeight() + rowHeight() / 2 - 5;
    std::int32_t rank = sheet.firstRow;
    for (std::int32_t shown = 0; rows() > shown && rank < std::int32_t(kMostRecords); ++shown)
    {
        const u32 found = frontend::menuawards::recordByRank(app, u32(rank));
        if (found == 0)
            break;
        // The place.
        const u32 place = u32(port::text::lineText(app,
                                                                              arena.dword(found + record::kRank) + 0x30, 0));
        port::text::menuTextDrawn(app, place, u32(slideX() + textX[0]),
                                                        u32(rowY), kMenuFont, u32(kAlign[0]),
                                                        ifNotGrey(kRowColour));
        // The driver, this race's lit.
        const std::int32_t driverX = columnsTo(1) + textX[1];
        const bool isNew = arena.dword(kRecordsAnimated) != 0 && arena.word(found + record::kNew) != 0;
        const u32 driverWidth = u32(sheet.columnWidths[1] - 3);
        frontend::menuawards::textDrawFitted(app, found + record::kDriver, u32(driverX), u32(rowY), kMenuFont,
                                        u32(kAlign[1]), ifNotGrey(isNew ? kYellow : kRowColour), driverWidth);
        // The car, on two lines: each copied first (the code's buffer), and textDrawFitted fits a
        // copy of its own, so each line is drawn from the record.
        const std::int32_t carX = columnsTo(2) + textX[2];
        const u32 carWidth = u32(sheet.columnWidths[2] - 3);
        frontend::menuawards::textDrawFitted(app, found + record::kCarLine0, u32(carX), u32(rowY - 10), kMenuFont,
                                        u32(kAlign[2]), ifNotGrey(kRowColour), carWidth);
        frontend::menuawards::textDrawFitted(app, found + record::kCarLine1, u32(carX), u32(rowY + 5), kMenuFont,
                                        u32(kAlign[2]), ifNotGrey(kRowColour), carWidth);
        // The time.
        const std::string time = frontend::menuwidgets::host::timeText(app, arena.dword(found + record::kTime));
        port::text::host::menuTextDrawn(app, time.c_str(), columnsTo(3) + textX[3], rowY,
                                                              kMenuFont, kAlign[3], ifNotGrey(kRowColour));
        // The speed.
        const std::string speed = frontend::menuwidgets::host::metricText(app, arena.floatAt(found + record::kSpeed));
        port::text::host::menuTextDrawn(app, speed.c_str(), columnsTo(4) + textX[4], rowY,
                                                              kMenuFont, kAlign[4], ifNotGrey(kRowColour));
        // The aids.
        const u32 aids = u32(port::text::lineText(
            app, u32(arena.word(found + record::kAids) != 0 ? 0xc4 : 0xc5), 0));
        port::text::menuTextDrawn(app, aids,
                                                        u32(columnsTo(5) + textX[5] + kAlign[5]), u32(rowY),
                                                        kMenuFont, u32(kAlign[5]), ifNotGrey(kRowColour));
        rowY += rowHeight();
        ++rank;
    }

    // The holder of the best lap: its time, what 0x44fa90 (menuscreens::recordsRead) answers, and its
    // names, which that copies out for the line -- read where the holder keeps them.
    const u32 holder = arena.dword(kRecordHolder);
    const u32 lap = arena.dword(holder);
    if (lap != 0)
    {
        const std::string time = frontend::menuwidgets::host::timeText(app, lap);
        const u32 title = u32(port::text::lineText(app, 0xea, 0));
        // The game's "%s:  %s   %s   %s" (0x53958c) of the title, the driver, the car's second line and the
        // time, as sprintf makes it.
        const std::string line = std::string(arena::text(app, title)) + ":  " + arena::text(app, holder + kHolderDriver)
                                 + "   " + arena::text(app, holder + kHolderCarLine1) + "   " + time;
        const std::int32_t x = width + slideX();
        const std::int32_t y = topY() + height + 0x18;
        const bool blink = arena.dword(kRecordsAnimated) != 0
            && (frontend::menuawards::recordsHolderMark(app) & 1) != 0
            && signedDword(arena, kTicks) % 0x80 < 0x40;
        port::text::host::menuTextDrawn(app, line.c_str(), x, y, kMenuFont, 4,
                                                                   ifNotGrey(blink ? kYellow : kLineLight));
    }

    // The arrows.
    if (rows() >= records)
        return 0;
    if (sheet.firstRow != 0)
    {
        const u32 x = u32(std::int32_t(sheet.upBox.left));
        const u32 y = u32(sheet.upBox.top + 1);
        const bool lit = pointerIn(app, sheet.upBox);
        const u32 shape = u32(std::int32_t(lit ? sheet.upLitShape : sheet.upShape));
        port::shapes::drawShapeOf(app, shape, x, y);
    }
    const std::int32_t firstRow = sheet.firstRow;
    if (rows() + firstRow >= records)
    {
        return 0;
    }
    const u32 x = u32(std::int32_t(sheet.downBox.left));
    const u32 y = u32(std::int32_t(sheet.downBox.top));
    const bool lit = pointerIn(app, sheet.downBox);
    const u32 shape = u32(std::int32_t(lit ? sheet.downLitShape : sheet.downShape));
    port::shapes::drawShapeOf(app, shape, x, y);
    return 0;
}

/* 0x450770: the sheet as its screen opens: the records loaded, the track and
 * laps raced chosen, its titles and arrows, its slide; and after a race,
 * scrolled to this race's first record. */
constexpr ArenaString kArrowUp{ 0x5395a0, "bup1" };
constexpr ArenaString kArrowDown{ 0x5395a8, "bdn1" };
constexpr ArenaString kArrowUpLit{ 0x5395b0, "yup1" };
constexpr ArenaString kArrowDownLit{ 0x5395b8, "ydn1" };

void recordsSheetLoadBody(App* app, Arena& arena, u32 item)
{
    if (frontend::loop::shownNow(app, item) == 0)
        return;
    RecordsSheetItem& sheet = sheetAt(app, item);
    load::recordsTableLoaded(app);
    arena.setDword(kSheetTrack, gameSettings(arena).track);
    const u32 lapsClass = u32(std::int16_t(
        frontend::menuwidgets::lapsToOption(app, u32(std::int32_t(std::int16_t(gameSettings(arena).laps))))));
    arena.setDword(kSheetLapsClass, lapsClass);
    frontend::menuscreens::recordsSelect(app, arena.dword(kSheetTrack), lapsClass);
    sheet.shownTrack = std::int16_t(arena.word(kSheetTrack));
    sheet.shownLapsClass = std::int16_t(arena.word(kSheetLapsClass));
    if (sheet.rows >= 10)
        sheet.rows = 10;
    static constexpr std::uint32_t kTitleTexts[kSheetColumns] = { 0xe3, 0xc3, 2, 0x28, 0x29, 0x192 };
    for (u32 column = 0; column < kSheetColumns; ++column)
    {
        const auto title =
            port::text::lineText(app, kTitleTexts[column], 0);
        sheet.titles[column] = u32(title);
    }
    // The shapes' names are the game's own strings.
    const auto shape = [&](const ArenaString& name) {
        return u32(port::shapes::shapeNamed(app, name.address));
    };
    sheet.upShape = std::int16_t(shape(kArrowUp));
    sheet.downShape = std::int16_t(shape(kArrowDown));
    sheet.upLitShape = std::int16_t(shape(kArrowUpLit));
    sheet.downLitShape = std::int16_t(shape(kArrowDownLit));
    sheet.sortMarkShape = std::int16_t(shape(kArrowDown));
    sheet.sortUpShape = std::int16_t(shape(kArrowUp));
    sheet.firstRow = 0;
    sheet.sortKey = 1;
    if (sheet.slideX == 0)
    {
        sheet.slide = 0;
        sheet.slideX = std::int16_t(std::uint16_t(sheet.x));
    }
    if (arena.dword(kRecordsAnimated) == 0)
        return;

    const std::int32_t records =
        std::int32_t(frontend::menuawards::recordsCount(app, arena.dword(kSheetTrack), arena.dword(kSheetLapsClass)));
    frontend::menuawards::recordsSortBy(app, u32(std::int32_t(sheet.sortKey)));
    for (std::int32_t rank = 0; rank < records; ++rank)
    {
        const u32 found = frontend::menuawards::recordByRank(app, u32(rank));
        if (found == 0)
            return;
        if ((arena.byte(found + record::kNew) & 1) != 0 && rank >= std::int32_t(sheet.rows))
        {
            const std::uint16_t first = std::uint16_t(rank - std::uint16_t(sheet.rows));
            sheet.firstRow = std::int16_t(first + 1);
            return;
        }
    }
}

/* 0x450950: its records saved as the screen closes. */
u32 recordsSheetSaveBody(App* app, u32 item)
{
    const u32 shown = frontend::loop::shownNow(app, item);
    if (shown != 0)
        return load::recordsTableSaved(app);
    return shown;
}

/* 0x450970: the columns' boxes, and the arrows', from the column widths and
 * where the sheet has slid to. */
void recordsSheetLayoutBody(App* app, u32 item)
{
    if (frontend::loop::shownNow(app, item) == 0)
        return;
    RecordsSheetItem& sheet = sheetAt(app, item);
    std::int32_t x = sheet.slideX;
    u32 total = 0;
    for (u32 column = 0; column < kSheetColumns; ++column)
    {
        SheetBox& box = sheet.columnBoxes[column];
        box.left = std::int16_t(x);
        box.top = sheet.y;
        box.width = sheet.columnWidths[column];
        const std::int32_t width = box.width;
        box.height = sheet.rowHeight;
        x += width;
        total += u32(width);
    }
    const u32 height = u32((sheet.rows + 1) * sheet.rowHeight);

    sheet.boxLeft = sheet.slideX;
    sheet.boxTop = sheet.y;
    sheet.boxWidth = std::int16_t(total + 0x16);

    // The boxes' words are 16 bits wide.
    const u32 upX = std::uint16_t(sheet.slideX) + total + 0xa;
    sheet.upBox.width = 0xc;
    sheet.upBox.left = std::int16_t(upX);
    sheet.upBox.top = sheet.y;
    sheet.upBox.height = 0xc;
    const u32 downX = total + std::uint16_t(sheet.slideX) + 0xa;
    sheet.downBox.width = 0xc;
    sheet.downBox.left = std::int16_t(downX);
    sheet.downBox.height = 0xc;
    sheet.boxHeight = std::int16_t(height);
    sheet.downBox.top = std::int16_t(std::uint16_t(sheet.y) + height - 0xc);
}

/* The pointer moved into a box: three quarters across, half way down. */
void pointerIntoBox(App* app, Arena& arena, const SheetBox& box)
{
    const std::int32_t x = box.left + box.width * 3 / 4;
    const std::int32_t y = box.top + box.height / 2;
    arena.setDword(kPointerX, u32(x));
    arena.setDword(kPointerY, u32(y));
    frontend::screen::setPointer(app, u32(x), u32(y));
}

/* 0x450a90: the sheet's keys: Enter on a column sorts by it, the arrows go
 * across the columns, Page Up and Page Down and clicks on the arrows scroll.
 * What it answers stays in edx, ebx what the code leaves there. */
u32 recordsSheetKeyBody(App* app, Arena& arena, u32 item, std::uint16_t key)
{
    constexpr std::uint16_t kEnter = 0xd, kRight = 0x4d00, kLeft = 0x4b00, kPageUp = 0x4900, kPageDown = 0x5100;
    constexpr std::uint32_t kClick = 1, kVolume = 0x7f;

    std::int32_t column = -1;
    if (frontend::loop::shownNow(app, item) == 0)
    {
        return 0;
    }
    RecordsSheetItem& sheet = sheetAt(app, item);
    const std::int32_t records =
        std::int32_t(frontend::menuawards::recordsCount(app, arena.dword(kSheetTrack), arena.dword(kSheetLapsClass)));
    if (records < 2)
    {
        return 0;
    }
    for (u32 i = 0; i < kSheetColumns; ++i)
    {
        if (pointerIn(app, sheet.columnBoxes[i]))
        {
            column = std::int32_t(i);
            break;
        }
    }
    const auto clamped = [](std::int32_t value) { return value < 0 ? 0 : value > 5 ? 5 : value; };
    const auto canScrollDown = [&]() { return sheet.rows + sheet.firstRow < records; };

    u32 answer = 0;
    if (key == kEnter)
    {
        if (column >= 0)
            sheet.sortKey = std::int16_t(column + 1);
        answer = 2;
    }
    if (key == kRight || key == kLeft)
    {
        column = clamped(column + (key == kRight ? 1 : -1));
        pointerIntoBox(app, arena, sheet.columnBoxes[column]);
        answer = 2;
    }
    if (sheet.rows < records)
    {
        if (key == kPageUp && sheet.firstRow != 0)
        {
            port::playMenuEffectOf(app, kClick, kVolume);
            sheet.firstRow = std::int16_t(std::uint16_t(sheet.firstRow) - 1);
            pointerIntoBox(app, arena, sheet.upBox);
            answer = 2;
        }
        if (key == kPageDown)
        {
            if (canScrollDown())
            {
                port::playMenuEffectOf(app, kClick, kVolume);
                sheet.firstRow = std::int16_t(std::uint16_t(sheet.firstRow) + 1);
                pointerIntoBox(app, arena, sheet.downBox);
                answer = 2;
            }
        }
        if (key == kEnter)
        {
            if (pointerIn(app, sheet.upBox) && sheet.firstRow != 0)
            {
                port::playMenuEffectOf(app, kClick, kVolume);
                sheet.firstRow = std::int16_t(std::uint16_t(sheet.firstRow) - 1);
                answer = 2;
            }
            if (pointerIn(app, sheet.downBox) && canScrollDown())
            {
                port::playMenuEffectOf(app, kClick, kVolume);
                sheet.firstRow = std::int16_t(std::uint16_t(sheet.firstRow) + 1);
                answer = 2;
            }
        }
    }
    return answer;
}

/* 0x450e30: a widget's slot with nothing to do. */
u32 recordsSheetIdleBody(App* app, u32 item)
{
    frontend::loop::shownNow(app, item);
    return 0;
}

constexpr std::uint32_t kDriverBytes = 0x6c;
constexpr u32 kDriverCar = 0x14;
constexpr u32 kDriverName = 0x34;

/* The aids a race had on, which a record keeps together. */
constexpr u32 GameSettings::* kAidsOn[] = { &GameSettings::raceOptionComputerDrives, &GameSettings::raceOptionLaneVotes,
                                              &GameSettings::raceOptionCones, &GameSettings::raceOptionCopRadio,
                                              &GameSettings::raceOptionHazard, &GameSettings::raceOptionSimulation };

constexpr std::uint32_t kEnteredBestLap = 1;
constexpr std::uint32_t kEnteredBestTime = 2;
constexpr std::uint32_t kEnteredTime = 4;

/* A record's text and numbers put in its host bytes: a text as strcpy puts it (its ending too). */
void putString(RecordBytes& bytes, u32 at, const char* text)
{
    for (u32 i = at; i < bytes.size(); ++i, ++text)
    {
        bytes[i] = std::uint8_t(*text);
        if (*text == 0)
            return;
    }
}

void putNumber(RecordBytes& bytes, u32 at, u32 value, std::uint32_t size)
{
    for (std::uint32_t i = 0; i < size; ++i)
        bytes[at + i] = std::uint8_t(value >> (8 * i));
}

/* 0x450fe0: a participant's race into the chosen list and its best lap, for
 * the awards: which it got.  The record built (in the code's frame; here on the host), and handed by
 * value.  What the code leaves unwritten of it -- the rank, which recordsInsert writes, the bytes
 * past each text's end -- is 0 here, the stack's leftovers there. */
u32 recordsEnterResultBody(App* app, Arena& arena, u32 found)
{
    const u32 entry = arena.dword(found + participant::kDriver);
    const u32 driver = SETTINGS_ADDRESS(entries) + entry * kDriverBytes;
    const u32 car = gameSettings(arena).entries[entry].car;
    RecordBytes newRecord{};
    std::uint32_t entered = 0;

    // 0x44fa90 (menuscreens::recordsRead): the holder's best lap, what it answers; the names it copies
    // out go to a buffer the code never reads.
    const u32 holderLap = arena.dword(arena.dword(kRecordHolder));
    const u32 ownCar = placeAt<u32>(arena.app(), arena.dword(found + participant::kCar) + kCarIdent);
    if (ownCar == arena.dword(kAwardedCar))
        return 0;
    if ((arena.byte(found + participant::kFlags) & participant::kFinisher) == 0)
        return 0;

    const auto carLine = [&](std::int32_t n) {
        return std::string(arena::text(app, u32(port::fields::carTextOf(app,
                                                                                                car, n))));
    };
    const u32 raceTime = arena.dword(found + participant::kTime);
    if (frontend::menuawards::recordsTimeQualifies(app, raceTime) != 0)
    {
        putString(newRecord, record::kDriver, arena::text(app, driver + kDriverName));
        putString(newRecord, record::kCarName, arena::text(app, load::nameOf(app, car)));
        putString(newRecord, record::kCarLine0, carLine(0).c_str());
        putString(newRecord, record::kCarLine1, carLine(1).c_str());
        putNumber(newRecord, record::kTime, arena.dword(found + participant::kTime), 4);
        putNumber(newRecord, record::kSpeed, arena.dword(found + participant::kTopSpeed), 4);
        std::uint16_t aids = 0;
        for (u32 GameSettings::*aid : kAidsOn)
            aids = std::uint16_t(aids | std::uint16_t(gameSettings(arena).*aid));
        putNumber(newRecord, record::kAids, aids, 2);
        putNumber(newRecord, record::kNew, 1, 2);

        frontend::menuawards::recordsSortBy(app, kSortByTime);
        const u32 best = frontend::menuawards::recordByRank(app, 0);
        if (best != 0
            && signedDword(arena, best + record::kTime) > signedDword(arena, found + participant::kTime))
            entered = kEnteredBestTime;
        else
            entered |= kEnteredTime;

        recordsInsertBody(app, arena, newRecord);
    }

    // Its best lap.
    std::int32_t bestLap = 0;
    for (std::int32_t lap = 0; lap < std::int32_t(gameSettings(arena).laps); ++lap)
    {
        const std::int32_t time = signedDword(arena, found + participant::kLapTimes + 4 * lap);
        if (time != 0 && (time < bestLap || bestLap == 0))
            bestLap = time;
    }
    if (bestLap != 0 && (std::int32_t(holderLap) > bestLap || holderLap == 0))
    {
        // The names copied, each as it comes (the code's frame; strings here).
        const std::string holderDriver = arena::text(app, driver + kDriverName);
        const std::string holderLine0 = carLine(0);
        const std::string holderLine1 = carLine(1);
        recordsSetHolderBody(arena, holderDriver.c_str(), holderLine0.c_str(), holderLine1.c_str(), u32(bestLap), 1);
        entered |= kEnteredBestLap;
    }
    return entered;
}

/* 0x4512f0: the player's race, and a second player's beside it, entered; and
 * what they got turned into awards. */
void recordsEnterPlayersBody(App* app, Arena& arena)
{
    const u32 lapsClass = u32(std::int16_t(frontend::menuwidgets::lapsToOption(
        app, u32(std::int32_t(std::int16_t(gameSettings(arena).laps))))));
    frontend::menuscreens::recordsSelect(app, gameSettings(arena).track, lapsClass);
    const auto enter = [&](u32 id, u32 player) {
        const u32 found = frontend::menuscreens::resultsParticipantById(app, 0, id);
        if (found == 0 || arena.dword(found + participant::kState) == kStateDidNotFinish)
            return;
        const u32 entered = frontend::menuawards::recordsEnterResult(app, found);
        if (entered & kEnteredBestLap)
            frontend::menuawards::awardsGrant(app, 0, player);
        if (entered & kEnteredTime)
            frontend::menuawards::awardsGrant(app, 2, player);
        if (entered & kEnteredBestTime)
            frontend::menuawards::awardsGrant(app, 1, player);
    };
    enter(gameSettings(arena).localPlayer, 0);
    if (gameSettings(arena).playMode == 1)
        enter(1, 1);
}

/* ---------------------------------------------------------------------------
 * Text in a column
 * ------------------------------------------------------------------------- */

/* 0x452090: a text cut to a width in a font, its end made "..." when it was
 * cut.  The text is changed where it is. */
void textFitBody(App* app, Arena& arena, u32 text, std::int32_t most, u32 font)
{
    std::uint32_t length = arena.length(text);
    port::text::selectFontOf(app, font);
    if (std::int32_t(port::text::menuTextWidth(app, text, font)) <= most)
        return;
    while (length != 0)
    {
        if (std::int32_t(port::text::menuTextWidth(app, text, font)) <= most)
            break;
        --length;
        arena.setByte(text + length, 0);
    }
    if (std::int32_t(length) > 3)
    {
        arena.setByte(text + length - 1, '.');
        arena.setByte(text + length - 2, '.');
        arena.setByte(text + length - 3, '.');
    }
}

/* 0x452090 on a host text: cut to a width in a font, its end made "..." when it was cut. */
void textFitHost(App* app, std::string& text, std::int32_t most, u32 font)
{
    std::uint32_t length = std::uint32_t(text.size());
    port::text::selectFontOf(app, font);
    std::int32_t width = port::text::host::menuTextWidth(app, text.c_str(), font);
    if (width <= most)
        return;
    while (length != 0)
    {
        width = port::text::host::menuTextWidth(app, text.c_str(), font);
        if (width <= most)
            break;
        --length;
        text.resize(length);
    }
    if (std::int32_t(length) > 3)
    {
        text[length - 1] = '.';
        text[length - 2] = '.';
        text[length - 3] = '.';
    }
}

/* 0x452120: a copy of a text, fitted to a width, drawn. */
void textDrawFittedBody(App* app, const char* text, u32 x, u32 y, u32 font, u32 align, u32 colour,
                        u32 most)
{
    std::string copy = text;
    textFitHost(app, copy, std::int32_t(most), font);
    port::text::host::menuTextDrawn(
        app, copy.c_str(), std::int32_t(x), std::int32_t(y), font, std::int32_t(align), colour);
}

/* ---------------------------------------------------------------------------
 * The codes typed on any screen
 * ------------------------------------------------------------------------- */

constexpr u32 kCodes = 0x5594e4;              // char*[21], each letter 9 past its own
constexpr u32 kCodeProgress = 0x6645f0;       // int[21]
constexpr std::uint32_t kCodeCount = 21;
constexpr std::int32_t kCodeLetterShift = 9;
constexpr u32 kJumpState = 0x559538;          // "GO" and two digits: a track at once
constexpr u32 kJumpTrack = 0x55953c;
constexpr std::int32_t kLastTrackJump = 0x15;
constexpr std::uint32_t kCodeEffect = 5, kCodeVolume = 0x7f;

/* 0x452420: a key against a code: its place in the code moved on, or back to
 * its start.  1 when the code is done.  Ebx left at the next letter. */
u32 cheatAdvanceBody(Arena& arena, u32 key, u32 progress, u32 code)
{
    const std::int32_t letter = std::int32_t(crt::toupper(arena.app(), key)) + kCodeLetterShift;
    if (letter != std::int32_t(arena.byte(code + arena.dword(progress))))
    {
        arena.setDword(progress, 0);
        return 0;
    }
    const u32 next = arena.dword(progress) + 1;
    arena.setDword(progress, next);
    return arena.byte(code + next) == 0 ? 1 : 0;
}

/* 0x4524e0: a key typed on any screen, in a game of one or two at a single
 * race or a duel: "GO" and a number, a track; and the codes, each its own
 * unlock.  Those of a car have it chosen, in the kinds of race it is for. */
u32 cheatKeyBody(App* app, Arena& arena, u32 key)
{
    if (key == 0)
        return key;
    const u32 players = gameSettings(arena).playMode;
    if (players != 0 && players != 1)
        return key;
    const u32 raceType = gameSettings(arena).raceType;
    if (raceType != 3 && raceType != 0)
        return key;

    // What the calls leave in eax, the last one's: the core called as C++ hands its back.
    u32 left = crt::toupper(arena.app(), key);
    const std::int32_t letter = std::int32_t(left);
    const auto effect = [&]() {
        left = u32(port::playMenuEffectOf(app, kCodeEffect, kCodeVolume));
    };
    const auto isDigit = [&]() { return letter >= '0' && letter <= '9'; };
    const u32 state = arena.dword(kJumpState);
    switch (state)
    {
    case 0:
        if (letter == 'G')
            arena.setDword(kJumpState, state + 1);
        break;
    case 1:
        arena.setDword(kJumpState, letter == 'O' ? state + 1 : 0);
        break;
    case 2:
        if (isDigit())
        {
            arena.setDword(kJumpState, state + 1);
            arena.setDword(kJumpTrack, u32((letter - '0') * 10));
        }
        else
        {
            arena.setDword(kJumpState, 0);
        }
        break;
    case 3:
        if (isDigit())
        {
            const std::int32_t track = signedDword(arena, kJumpTrack) + letter - '0';
            arena.setDword(kJumpTrack, u32(track));
            if (track >= 0 && track <= kLastTrackJump)
            {
                effect();
                gameSettings(arena).raceFlagsByte = std::uint8_t(gameSettings(arena).raceFlags) | 2;
                gameSettings(arena).cheatTrack = arena.dword(kJumpTrack);
            }
        }
        arena.setDword(kJumpState, 0);
        break;
    default:
        break;
    }

    u32 carGroup = 0;
    const auto unlockCar = [&](std::uint8_t bit, u32 group) {
        if ((std::uint8_t(gameSettings(arena).unlockedCars) & bit) != 0)
            return;
        effect();
        gameSettings(arena).unlockedCarsByte = std::uint8_t(gameSettings(arena).unlockedCars) | bit;
        carGroup = group;
    };
    const auto choose = [&](std::uint8_t bit) {
        effect();
        gameSettings(arena).raceFlagsByte = std::uint8_t(gameSettings(arena).raceFlags) | bit;
    };
    for (u32 i = 0; i < kCodeCount; ++i)
    {
        left = frontend::menuawards::cheatAdvance(app, u32(letter), kCodeProgress + 4 * i,
                                                                      arena.dword(kCodes + 4 * i));
        if (left == 0)
            continue;
        switch (i)
        {
        case 0: unlockCar(0x01, 1); break;
        case 1: unlockCar(0x02, 2); break;
        case 2: unlockCar(0x04, 3); break;
        case 3: unlockCar(0x08, 4); break;
        case 4: unlockCar(0x10, 5); break;
        case 5:
            effect();
            gameSettings(arena).unlockedCarsByte = std::uint8_t(gameSettings(arena).unlockedCars) | 0x1f;
            carGroup = 1;
            break;
        case 6:
            effect();
            gameSettings(arena).unlockedAll = 1;
            gameSettings(arena).track = 8;
            left = frontend::menuscreens::postgameUnlockTrack(app, 8);
            break;
        case 7: choose(0x01); break;
        case 9: choose(0x02); break;
        case 10: choose(0x04); break;
        case 13: choose(0x08); break;
        case 19: choose(0x10); break;
        case 20: choose(0x20); break;
        default:
            break;
        }
    }
    if (carGroup == 0)
        return left;

    load::loadCars(app);
    const bool duel = gameSettings(arena).raceType == 3;
    u32 carNumber = 0;
    bool taken = false;
    switch (carGroup)
    {
    case 1: taken = true; carNumber = 0x27; break;
    case 2: taken = !duel; carNumber = 0x12; break;
    case 3: taken = true; carNumber = 0x11; break;
    case 4: taken = duel; carNumber = 0x24; break;
    case 5: taken = duel; carNumber = 0x31; break;
    default: break;
    }
    char id[16] = {};  // the car's id
    load::makeId(app, id, carNumber);
    const u32 car = load::placeById(app, id);
    if (taken)
        gameSettings(arena).players[0].car = car;
    return car;
}

/* ---------------------------------------------------------------------------
 * The showcase's car sheets
 * ------------------------------------------------------------------------- */

constexpr u32 kArtFolder = 0x7a2db4;
constexpr u32 kShowcaseCar = 0x664798;
constexpr u32 kStatsPage = 0x55957c;
constexpr u32 kSpecsSelected = 0x55958c;
constexpr u32 kCarViewMode = 0x559578;
constexpr std::int32_t kStatTitleX = 0xb4;
constexpr std::int32_t kStatValueX = 0x1d6;
constexpr std::int32_t kRowStep = 0xf;

/* 0x4530c0: whether a car has its art: its file exists, in the showcase's
 * folder or the cars'. */
u32 carArtExistsBody(App* app, Arena& arena, u32 car)
{
    constexpr u32 kOwnFolderFormat = 0x539684;    // "%s%s\\SH%s.qfs"
    constexpr u32 kCarsFormat = 0x539694;         // "%sSH%s.qfs"
    constexpr u32 kShowcaseFolder = 0x7a28b4;
    constexpr u32 kCarsFolder = 0x7a3234;
    const u32 folder = load::folderOf(app, car);
    if (gameSettings(arena).installIsRemote != 0 || folder == 0)
        return 0;
    // The path as sprintf makes it, on the host.
    std::string path;
    if (load::flag4Of(app, car) != 0)
    {
        const u32 stem = frontend::showcase::carFileStem(app, car);
        path = crt::host::format(app, kOwnFolderFormat, arena::Words{kShowcaseFolder, folder, stem});
    }
    else
    {
        path = crt::host::format(app, kCarsFormat, arena::Words{kCarsFolder, folder});
    }
    return ea::host::fileThere(app, path.c_str()) != 0 ? 1 : 0;
}

/* 0x4534d0: the screen left remembered for the car screen's way back, but for
 * the comparison's two. */
constexpr ArenaString kCompareNames[] = { { 0x539728, "compare" }, { 0x539730, "compare2" } };

u32 carViewRememberBody(Arena& arena, u32 name)
{
    const u32 first = crt::strcmp(arena.app(), name, kCompareNames[0].address);
    if (first == 0)
        return 0;
    const u32 second = crt::strcmp(arena.app(), name, kCompareNames[1].address);
    if (second == 0)
        return 0;
    arena.setDword(kCarViewMode, name);
    return second;
}

/* A statistic's row: its title from the language's, its value from the car's text.  What the
 * last call leaves in eax. */
u32 statRow(App* app, Arena& arena, bool grey, std::int32_t y, u32 title, u32 line)
{
    const std::uint32_t colour = grey ? kGreyedOut : kWhite;
    const u32 titleText = u32(port::text::lineText(app, title, 0));
    port::text::menuTextDrawn(app, titleText, u32(kStatTitleX), u32(y),
                                                    kMenuFont, 0, colour);
    const u32 value = u32(port::fields::carTextOf(app,
                                                                             arena.dword(kShowcaseCar), line));
    return u32(port::text::menuTextDrawn(app, value, u32(kStatValueX),
                                                                  u32(y), kMenuFont, 1, colour));
}

/* 0x453940: a page of the car's statistics. */
u32 carStatsDrawBody(App* app, Arena& arena)
{
    const bool grey = u32(port::loop::keysTaken(app)) != 0;
    if ((arena.byte(kGraphicsFlags) & kHardware3D) != 0)
    {
        graphics::sendState(app, 6, 1);
    }
    std::int32_t y = 0x9a;
    // What the calls leave in eax, the last one's: the cores hand theirs back.
    u32 left = 0;
    const auto rows = [&](u32 count, u32 firstTitle, u32 firstLine) {
        for (u32 i = 0; i < count; ++i)
        {
            left = statRow(app, arena, grey, y, firstTitle + i, firstLine + i);
            y += kRowStep;
        }
    };
    const u32 page = arena.dword(kStatsPage);
    switch (page)
    {
    case 0:
        rows(7, 0x160, 3);
        break;
    case 1:
    {
        rows(3, 0x168, 0x11);
        const u32 header = u32(port::text::lineText(app, 0x16b, 0));
        port::text::menuTextDrawn(app, header, 0xa2, u32(y), kMenuFont, 0,
                                                        grey ? kGreyedOut : kYellow);
        y += kRowStep;
        rows(2, 0x16c, 0x14);
        break;
    }
    case 2:
        rows(7, 0x16f, 0xa);
        return 7;
    default:
        return page;
    }
    return left;
}

/* 0x453f60: the car's specifications, the one selected lit. */
u32 carSpecsDrawBody(App* app, Arena& arena)
{
    const bool grey = u32(port::loop::keysTaken(app)) != 0;
    if ((arena.byte(kGraphicsFlags) & kHardware3D) != 0)
    {
        graphics::sendState(app, 6, 1);
    }
    std::int32_t y = 0x87;
    // What the calls leave in eax, the last one's: the core hands its back.
    u32 left = 0;
    for (u32 i = 0; i < 7; ++i)
    {
        const std::uint32_t colour = grey ? kGreyedOut : i == arena.dword(kSpecsSelected) ? kYellow : kWhite;
        const u32 value = u32(port::fields::carTextOf(app,
                                                                                 arena.dword(kShowcaseCar), 0x17 + i));
        left = u32(port::text::menuTextDrawn(app, value, u32(kStatValueX),
                                                                      u32(y), kMenuFont, 1, colour));
        y += kRowStep;
    }
    return left;
}

constexpr u32 kCarFilter = 0x559570;          // 0, 1 all; 2, 3, 4 a class
constexpr u32 kCarListScroll = 0x5595d4;
constexpr u32 kExtraCars = 0x554f50;
constexpr u32 kCarListStat = 0x559574;
constexpr u32 kCarStatIds = 0x559598;         // int[4]
constexpr u32 kBarLong = 0x5595b4;
constexpr u32 kBarMiddle = 0x5595b8;
constexpr u32 kBarShort = 0x5595bc;
constexpr u32 kBarLeast = 0x5595c0;
constexpr u32 kCompareTitles = 0x5595c4;      // int[4]: the language's
constexpr u32 kCompareLeftEmblem = 0x5595ac;
constexpr u32 kCompareRightEmblem = 0x5595b0;
constexpr u32 kCompareLeftCar = 0x664788;
constexpr u32 kCompareRightCar = 0x664784;
constexpr std::int32_t kStatMost = 0x14;
constexpr std::int32_t kListRows = 0x12;
constexpr std::int32_t kClipBottom = 0x1e0;
constexpr std::int32_t kClipRight = 0x280;
constexpr u32 kArrowLeftOff = 0x66479c;       // int16s: the list's arrows
constexpr u32 kArrowLeftOn = 0x6647a0;
constexpr u32 kArrowRightOff = 0x6647a2;
constexpr u32 kArrowRightOn = 0x66479e;

/* 0x454730: whether a car is in the class shown (0x439730's, of the car in eax as it came). */
u32 carPassesFilterBody(Arena& arena, u32 car)
{
    switch (arena.dword(kCarFilter))
    {
    case 0:
    case 1:
        return 1;
    case 2:
        return load::classOfCar(arena.app(), car) == 0 ? 1 : 0;
    case 3:
        return load::classOfCar(arena.app(), car) == 1 ? 1 : 0;
    case 4:
        return load::classOfCar(arena.app(), car) == 2 ? 1 : 0;
    default:
        return 0;
    }
}

/* 0x454780: the list of the class's cars, each with a bar of the statistic
 * chosen, scrolled by two arrows pressed with the pointer. */
u32 carListDrawBody(App* app, Arena& arena)
{
    const bool grey = u32(port::loop::keysTaken(app)) != 0;
    const std::uint32_t colour = grey ? kGreyedOut : kYellow;
    const std::int32_t cars = std::int32_t(load::carsListed(app) - arena.dword(kExtraCars));
    std::int32_t inClass = 0;
    for (std::int32_t car = 0; car < cars; ++car)
    {
        if (frontend::menuawards::carPassesFilter(app, u32(car)) != 0)
            ++inClass;
    }
    // An arrow, and what its last call leaves in eax.
    const auto arrow = [&](u32 off, u32 on, u32 y, std::int32_t step) {
        port::shapes::drawShapeOf(app, u32(signedWord(arena, off)), 0xb9, y);
        const u32 over = frontend::menupointer::pointerOverRect(app, 0xb7, y - 2, 0xf, 0xf);
        if (over == 0)
            return over;
        const auto drawn = port::shapes::drawShapeOf(app,
                                                                           u32(signedWord(arena, on)), 0xb9, y);
        if (arena.dword(kPointerPressed) != 0)
            arena.setDword(kCarListScroll, arena.dword(kCarListScroll) + u32(step));
        return u32(drawn);
    };
    if (signedDword(arena, kCarListScroll) + inClass < kListRows)
        arena.setDword(kCarListScroll, 0);
    else if (signedDword(arena, kCarListScroll) > 0)
        arrow(kArrowLeftOff, kArrowLeftOn, 0x9d, -1);
    u32 left = arena.dword(kCarListScroll) + kListRows;
    if (std::int32_t(left) < inClass)
        left = arrow(kArrowRightOff, kArrowRightOn, 0x19c, 1);

    std::int32_t shown = 0;
    std::int32_t y = 0x9b;
    for (std::int32_t car = signedDword(arena, kCarListScroll); car < cars; ++car)
    {
        left = frontend::menuawards::carPassesFilter(app, u32(car));
        if (left == 0 || shown >= kListRows)
            continue;
        ++shown;
        const u32 name = u32(port::fields::carTextOf(app, u32(car), 2));
        port::text::menuTextDrawn(app, name, 0xc8, u32(y), kMenuFont, 0,
                                                        colour);
        const u32 statistic = arena.dword(kCarStatIds + arena.dword(kCarListStat) * 4);
        std::int32_t stat = std::int32_t(frontend::raceloading::carStat(app, u32(car), statistic));
        if (stat > kStatMost)
            stat = kStatMost;
        std::int32_t right, x;
        if ((arena.byte(kGraphicsFlags) & kHardware3D) != 0)
        {
            right = std::int32_t(u32(stat) * 0x9a) / kStatMost + 0x18c;
            x = 0x159;
        }
        else
        {
            right = std::int32_t(u32(stat) * 0xbd) / kStatMost + 0x184;
            x = 0x145;
        }
        graphics::clipSet(app, 0, 0, u32(right), u32(kClipBottom));
        port::shapes::drawShapeOf(app, arena.dword(kBarMiddle), u32(x),
                                                        u32(y));
        left = graphics::clipSet(app, 0, 0, u32(kClipRight), u32(kClipBottom));
        y += kRowStep;
    }
    return left;
}

/* 0x4549c0: two cars' statistics compared: four rows of two bars, growing
 * from the middle, the better one's bright. */
u32 carCompareDrawBody(App* app, Arena& arena, u32 item)
{
    // By address: the widget's type it hands in edx, which the core does not take, is the edx the
    // function leaves when the comparison is not shown.
    if (frontend::loop::shownNow(arena.app(), item) == 0)
        return 0;
    std::int32_t left[4], right[4];
    for (u32 i = 0; i < 4; ++i)
    {
        const auto stat = [&](u32 car) {
            const std::int32_t value = std::int32_t(frontend::raceloading::carStat(
                app, arena.dword(car), arena.dword(kCarStatIds + 4 * i)));
            return value > kStatMost ? kStatMost : value;
        };
        left[i] = stat(kCompareLeftCar);
        right[i] = stat(kCompareRightCar);
    }
    const auto barLength = [](std::int32_t stat) { return std::int32_t(u32(stat) * 100) / kStatMost; };
    for (u32 i = 0; i < 4; ++i)
    {
        const bool hardware = (arena.byte(kGraphicsFlags) & kHardware3D) != 0;
        const std::int32_t rowY = std::int32_t(0x127 + i * 30);
        const u32 title = u32(port::text::lineText(app,
                                                                              arena.dword(kCompareTitles + 4 * i), 0));
        port::text::menuTextDrawn(app, title, 0x17a,
                                                        u32(rowY - (hardware ? 3 : 0)), kMenuFont, 2, kYellow);
        u32 leftBar = arena.dword(kBarMiddle);
        u32 rightBar = arena.dword(kBarLeast);
        if (right[i] > left[i])
            leftBar = arena.dword(kBarLong);
        else if (right[i] < left[i])
            rightBar = arena.dword(kBarShort);

        const std::int32_t leftEdge = 0x147 - barLength(left[i]);
        graphics::clipSet(app, u32(leftEdge), 0, u32(kClipRight - leftEdge), u32(kClipBottom));
        const u32 barY = u32((arena.byte(kGraphicsFlags) & kHardware3D) != 0 ? rowY + 0xe : rowY);
        port::shapes::drawShapeOf(app, leftBar, 0xd6, barY);
        graphics::clipSet(app, 0, 0, u32(barLength(right[i]) + 0x1af), u32(kClipBottom));
        if ((arena.byte(kGraphicsFlags) & kHardware3D) != 0)
        {
            port::shapes::drawShapeOf(app, rightBar, 0x181, u32(rowY + 0xe));
        }
        else
            frontend::menuwidgets::drawArtTiles(app, rightBar, 0x154, u32(rowY));
        graphics::clipSet(app, 0, 0, u32(kClipRight), u32(kClipBottom));
    }
        const u32 leftEmblem = arena.dword(kCompareLeftEmblem);
    if (leftEmblem != 0)
    {
        port::shapes::drawShapeOf(arena.app(), leftEmblem, 0x7a,
                                                          0x4e);
    }
    const u32 rightEmblem = arena.dword(kCompareRightEmblem);
    if (rightEmblem != 0)
    {
        port::shapes::drawShapeOf(arena.app(), rightEmblem,
                                                          0x163, 0x4e);
    }
    return 0;
}

/* 0x454bf0: the bars' art loaded as the comparison opens: four shapes on 3D
 * hardware, two without. */
constexpr ArenaString kBarNames[] = {
    { 0x5398a4, "lfrd" }, { 0x5398ac, "lfgr" }, { 0x5398b4, "gtrd" },
    { 0x5398bc, "gtgr" }, { 0x5398c4, "redb" }, { 0x5398cc, "grnb" },
};

void carCompareLoadArtBody(App* app, Arena& arena, u32 item)
{
    if (frontend::loop::shownNow(app, item) == 0)
        return;
    constexpr u32 kArtFormat = 0x539864;          // "%scompare.fsh"
    const std::string path = crt::host::format(app, kArtFormat, arena::Words{kArtFolder});
    const u32 art = u32(port::buttons::host::shapesLoaded(app, path.c_str()));
    const auto bar = [&](const ArenaString& name) {
        const u32 shape = frontend::ealibrary::shapeFileFind(app, art, name.address);
        return u32(port::shapes::artTexturesOf(app, shape, 0));
    };
    if ((arena.byte(kGraphicsFlags) & kHardware3D) != 0)
    {
        arena.setDword(kBarLong, bar(kBarNames[0]));
        arena.setDword(kBarMiddle, bar(kBarNames[1]));
        arena.setDword(kBarShort, bar(kBarNames[2]));
        arena.setDword(kBarLeast, bar(kBarNames[3]));
        return;
    }
    arena.setDword(kBarLong, bar(kBarNames[4]));
    const u32 green = bar(kBarNames[5]);
    arena.setDword(kBarMiddle, green);
    arena.setDword(kBarLeast, green);
    arena.setDword(kBarShort, arena.dword(kBarLong));
}

/* ---------------------------------------------------------------------------
 * The race's results as the menus keep them
 * ------------------------------------------------------------------------- */

constexpr u32 kRaceCars = 0x5efac8;           // the race's cars' records
constexpr u32 kRaceCarCount = 0x5efd9c;
constexpr u32 kNetworkDropped = 0x7a22ca;     // int16 for each driver
constexpr u32 kResultsOfRace = 0x6647b0;
constexpr u32 kResultsOfLaps = 0x66e270;
constexpr u32 kLapResultCount = 0x677d34;
// The points for each place, first to eighth (nfs3.exe 0x454f10).
constexpr std::uint16_t kTournamentPointsTable[8] = { 30, 25, 20, 16, 12, 8, 4, 0 };
constexpr std::uint32_t kPlayerWords = 0x20;

/* 0x455020: a network player's car that has dropped out: left out of the results. */
u32 resultsHiddenRemoteBody(Arena& arena, u32 car)
{
    if (car != 0 && (arena.byte(car + participant::kFlags) & participant::kRemoteSide) != 0
        && std::int32_t(gameSettings(arena).playMode) > 1
        && arena.word(kNetworkDropped + 2 * arena.dword(car + participant::kDriver)) != 0)
        return 1;
    return 0;
}

/* 0x455070: a tournament's race scored: a place's points for each player and
 * the total, then the order of the totals.  Not once the finishers have gone. */
void tournamentScoreBody(App* app, Arena& arena)
{
    if (frontend::menuscreens::postgameFinishers(app) != 0)
        return;
    frontend::menuscreens::resultsSort(app, 0, 1, 0);
    const auto slotOf = [&](u32 found) {
        return placeAt<u32>(arena.app(), arena.dword(found + participant::kCar) + kCarSlot);
    };
    for (std::int32_t place = 0; place < signedDword(arena, kResultCount); ++place)
    {
        const u32 found = frontend::menuscreens::resultsNth(app, 0, u32(place), 0, 0);
        if (found == 0)
            continue;
        const std::uint16_t points = kTournamentPointsTable[place];
        gameSettings(arena).tournament.raceScores[slotOf(found)] = points;
        std::int16_t& total = gameSettings(arena).tournament.totals[slotOf(found)];
        total = std::int16_t(std::uint16_t(std::uint16_t(total) + points));
    }
    ea::clearBytes(arena.app(), SETTINGS_ADDRESS(tournament.places), kPlayerWords);
    frontend::menuscreens::resultsSort(app, 0, 1, 1);
    std::uint16_t place = 0;
    for (u32 i = 0; i <= 8; ++i)
    {
        const u32 found = frontend::menuscreens::resultsNth(app, 0, i, 0, 0);
        if (found != 0)
            gameSettings(arena).tournament.places[slotOf(found)] = place++;
    }
    gameSettings(arena).tournament.stage = std::uint16_t(std::uint16_t(gameSettings(arena).tournament.stage) + 1);
}

/* 0x455140: a knockout's round: the last of those still in is out, and the
 * order of those left written down. */
void knockoutEliminateBody(App* app, Arena& arena)
{
    frontend::menuscreens::resultsSort(app, 0, 1, 1);
    const u32 last = frontend::menuscreens::resultsNth(app, 0, 0, 0x20, 2);
    const auto slotOf = [&](u32 found) {
        return placeAt<u32>(arena.app(), arena.dword(found + participant::kCar) + kCarSlot);
    };
    if (last != 0 && signedDword(arena, kResultCount) > 1)
    {
        gameSettings(arena).knockout.stillIn[slotOf(last)] = 0;
        arena.setDword(last + participant::kState, kStateDisqualified);
    }
    ea::clearBytes(arena.app(), SETTINGS_ADDRESS(knockout.places), kPlayerWords);
    frontend::menuscreens::resultsSort(app, 0, 1, 1);
    std::uint16_t place = 0;
    for (u32 i = 0; i <= 8; ++i)
    {
        const u32 found = frontend::menuscreens::resultsNth(app, 0, i, 0, 0);
        if (found == 0)
            continue;
        const bool inTable = (arena.byte(found + participant::kFlags) & participant::kInKnockoutTable) != 0;
        const u32 slot = slotOf(found);
        if (inTable && gameSettings(arena).knockout.stillIn[slot] == 0)
            continue;
        gameSettings(arena).knockout.places[slot] = place++;
    }
    gameSettings(arena).knockout.stage = std::uint16_t(std::uint16_t(gameSettings(arena).knockout.stage) + 1);
}

/* 0x455210, 0x455280: the race's cars with a flag copied whole into a table
 * of the results, but for those that have dropped out. */
void resultsCollectBody(App* app, Arena& arena, u32 table, u32 count, std::uint8_t flag)
{
    arena.setDword(count, 0);
    for (std::int32_t i = 0; i < signedDword(arena, kRaceCarCount); ++i)
    {
        const u32 car = arena.dword(kRaceCars + 4 * i);
        if ((arena.byte(car + participant::kFlags) & flag) == 0)
            continue;
        if (frontend::menuawards::resultsHiddenRemote(app, car) != 0)
            continue;
        copyDwords(arena, table + arena.dword(count) * participant::kBytes, arena.dword(kRaceCars + 4 * i),
                   participant::kBytes / 4);
        arena.setDword(count, arena.dword(count) + 1);
    }
}

/* 0x4552f0: the results settled: in a knockout those out are marked out; those
 * lapped get their times after the last's; then everyone's place. */
void resultsAssignBody(App* app, Arena& arena)
{
    constexpr std::uint32_t kPlaceFlagLapped = 0x10;
    if (gameSettings(arena).raceType == 2)
    {
        frontend::menuscreens::resultsSort(app, 0, 1, 1);
        for (std::int32_t i = 0; i < signedDword(arena, kResultCount); ++i)
        {
            const u32 found = frontend::menuscreens::resultsNth(app, 0, u32(i), 0, 0);
            if (found != 0 && (arena.byte(found + participant::kFlags) & participant::kOut) != 0)
                arena.setDword(found + participant::kState, kStateDisqualified);
        }
    }
    frontend::menuscreens::resultsSort(app, 0, 1, 1);
    const u32 lastIn = frontend::menuscreens::resultsNth(app, 0, 0, 0x20, 2);
    if (lastIn != 0)
    {
        u32 time = arena.dword(lastIn + participant::kTime) + 0x3c;
        for (const u32 state : { 2u, 4u })
        {
            for (std::int32_t i = 0; i < signedDword(arena, kResultCount); ++i)
            {
                const u32 found = frontend::menuscreens::resultsNth(
                    app, 0, u32(i), kPlaceFlagLapped, state);
                if (found != 0)
                {
                    ++time;
                    arena.setDword(found + participant::kTime, time);
                }
            }
        }
    }
    frontend::menuscreens::resultsSort(app, 0, 1, 0);
    for (std::int32_t i = 0; i < signedDword(arena, kResultCount); ++i)
    {
        const u32 found = frontend::menuscreens::resultsNth(app, 0, u32(i), 0, 0);
        if (found != 0)
            arena.setDword(found + participant::kPlace, u32(i + 1));
    }
}

/* 0x455410: the race's results made, as the race ends: the awards cleared,
 * the results copied and sorted, a tournament's and a knockout's scored, the
 * records entered and saved. */
void resultsBuildBody(App* app, Arena& arena)
{
    if (gameSettings(arena).replayMode != 0)
        return;
    frontend::netsession::sendRaceResults(app);
    frontend::menuawards::awardsClear(app);
    load::recordsTableLoaded(app);
    frontend::menuawards::resultsCollectFinishers(app, kResultsOfRace, kResultCount);
    frontend::menuawards::resultsCollectLaps(app, kResultsOfLaps, kLapResultCount);
    frontend::menuscreens::resultsSort(app, 0, 0, 0);
    frontend::menuscreens::resultsSort(app, 1, 0, 0);
    frontend::menuawards::resultsAssign(app);
    if (gameSettings(arena).raceType == 1)
        frontend::menuawards::tournamentScore(app);
    if (gameSettings(arena).raceType == 2)
        frontend::menuawards::knockoutEliminate(app);
    frontend::menuawards::recordsClearMarks(app);
    if (frontend::menuscreens::postgameFinishers(app) == 0)
    {
        frontend::menuawards::recordsEnterPlayers(app);
        frontend::menuawards::awardsForRace(app, 0);
        if (gameSettings(arena).playMode == 1)
            frontend::menuawards::awardsForRace(app, 1);
    }
    load::recordsTableSaved(app);
    if (std::int32_t(gameSettings(arena).playMode) > 1)
    {
        if (frontend::menuscreens::postgameFinishers(app) == 0)
            frontend::menuawards::resultsNetworkNothing(app);
    }
}

/* The participant's driver, with what the code leaves in edx on the way. */
u32 driverRecord(Arena& arena, u32 found)
{
    const u32 driver = arena.dword(found + participant::kDriver);
    return SETTINGS_ADDRESS(entries) + driver * kDriverBytes;
}

/* 0x455570: a participant's name into a buffer; empty for none. */
u32 resultsNameBody(Arena& arena, u32 found, u32 buffer)
{
    arena.setByte(buffer, 0);
    if (found == 0)
        return 0;
    const u32 driver = driverRecord(arena, found);
    arena.copyString(buffer, driver + kDriverName);
    return afterInlineCopy(driver);
}

/* 0x4555c0: a participant's place, in words. */
u32 resultsPlaceTextBody(App* app, Arena& arena, u32 found, u32 buffer)
{
    const u32 text = u32(port::text::lineText(
        app, arena.dword(found + participant::kPlace) + 0x2f, 0));
    arena.copyString(buffer, text);
    return afterInlineCopy(text);
}

/* 0x455600: a participant's car, by name. */
u32 resultsCarNameBody(App* app, Arena& arena, u32 found, u32 buffer)
{
    arena.setByte(buffer, 0);
    if (found == 0)
        return 0;
    const u32 driver = driverRecord(arena, found);
    const u32 name = load::nameOf(app, placeAt<u32>(arena.app(), driver + kDriverCar));
    arena.copyString(buffer, name);
    return afterInlineCopy(name);
}

/* 0x455660, 0x4556c0: a line of a participant's car's text, from the car's texts. */
u32 carLineOf(Arena& arena, u32 found, u32 line)
{
    const u32 driver = driverRecord(arena, found);
    return u32(port::fields::carTextOf(arena.app(),
                                                               placeAt<u32>(arena.app(), driver + kDriverCar), line));
}

u32 resultsCarLineBody(Arena& arena, u32 found, u32 buffer, u32 line)
{
    arena.setByte(buffer, 0);
    if (found == 0)
        return 0;
    const u32 text = carLineOf(arena, found, line);
    arena.copyString(buffer, text);
    return afterInlineCopy(text);
}

/* 0x455720: a participant's top speed written out, in the units chosen; "---"
 * when it has none: the format and the words it hands sprintf. */
struct Formatted
{
    u32 format;
    arena::Words words;
};

Formatted topSpeedFormatted(App* app, Arena& arena, u32 found)
{
    constexpr u32 kToKmh = 0x539910, kToMph = 0x539914;       // floats
    constexpr u32 kSpeedFormat = 0x539900;                    // "%5.2f %s"
    constexpr u32 kNoSpeed = 0x53990c;                        // "---"
    const float speed = arena.floatAt(found + participant::kTopSpeed);
    const std::uint16_t status = fp::compare(nfs::Float(1.0), nfs::Float(speed));
    if (!(status & kStatusBelow))
        return Formatted{ kNoSpeed, arena::Words({}) };
    const u32 units = gameSettings(arena).hud[0].speedometerForm;
    const bool metric = units == 3 || units == 4;
    const u32 unitName = u32(port::text::lineText(app,
                                                                             u32(metric ? 0x157 : 0x156), 0));
    const double value = double(fp::mul(nfs::Float(speed), nfs::Float(arena.floatAt(metric ? kToKmh : kToMph))));
    u32 words[2];
    std::memcpy(words, &value, sizeof words);
    return Formatted{ kSpeedFormat, arena::Words{words[0], words[1], unitName} };
}

u32 resultsTopSpeedTextBody(App* app, Arena& arena, u32 found, u32 buffer)
{
    const Formatted text = topSpeedFormatted(app, arena, found);
    return crt::sprintf(arena.app(), buffer, text.format, text.words);
}

/* ---------------------------------------------------------------------------
 * The direction pad: an item (widget 0x22, menu::kCompass), eight arrows round a centre: its head's
 * place and box only, nothing of its own past them (menu::Item).
 * ------------------------------------------------------------------------- */

constexpr u32 kDirPadActive = 0x677da0;
constexpr u32 kDirPadX = 0x559874;            // int16[8], where the arrows are
constexpr u32 kDirPadY = 0x559884;            // int16[8]
constexpr u32 kDirPadShapes = 0x677da4;       // int[9]: the base of each, the centre last
constexpr u32 kDirPadLitShapes = 0x677dc8;    // int[9]
constexpr u32 kBaseX = 0x55982c;              // int16[9]
constexpr u32 kBaseY = 0x55983e;              // int16[9]
constexpr u32 kLitX = 0x559850;               // int16[9]
constexpr u32 kLitY = 0x559862;               // int16[9]
constexpr std::int32_t kPadCentreX = 0x22f;
constexpr std::int32_t kPadCentreY = 0x11b;
constexpr std::int32_t kNear = 0x10;
constexpr std::int32_t kPadOriginX = 0x226;
constexpr std::int32_t kPadOriginY = 0x112;

std::int32_t distanceBetween(std::int32_t from, std::int32_t to)
{
    const std::int32_t by = std::int32_t(u32(from) - u32(to));
    return by > 0 ? by : std::int32_t(0 - u32(by));
}

/* 0x457270: the arrow the pointer is on, or -1. */
u32 dirPadUnderPointerBody(Arena& arena)
{
    for (u32 i = 0; i < 8; ++i)
    {
        const std::int32_t across = distanceBetween(signedDword(arena, kPointerX), signedWord(arena, kDirPadX + 2 * i));
        const std::int32_t down = distanceBetween(signedDword(arena, kPointerY), signedWord(arena, kDirPadY + 2 * i));
        if (std::int32_t(u32(across) + u32(down)) < kNear)
            return i;
    }
    return u32(-1);
}

/* 0x4572d0: whether the pointer is on the centre. */
u32 dirPadCentreUnderPointerBody(Arena& arena)
{
    const std::int32_t across = distanceBetween(signedDword(arena, kPointerX), kPadCentreX);
    const std::int32_t down = distanceBetween(signedDword(arena, kPointerY), kPadCentreY);
    return std::int32_t(u32(across) + u32(down)) < kNear ? 1 : 0;
}

/* 0x457340: an arrow chosen: the direction it stands for handed on; -1 none.
 * Past them the code hands on its two locals as they stand, never written -- whatever its stack
 * held; here 0 and 0, no direction, as for none.  (Its one caller, dirPadKey, hands an arrow of
 * the eight.) */
u32 dirPadChooseBody(App* app, u32 arrow)
{
    constexpr u32 kOne = 0x3f800000, kMinusOne = 0xbf800000;
    struct Direction
    {
        u32 x, y;
    };
    static constexpr Direction kDirections[9] = {
        { 0, 0 },               { 0, kOne },        { kMinusOne, kOne },
        { kMinusOne, 0 },       { kMinusOne, kMinusOne }, { 0, kMinusOne },
        { kOne, kMinusOne },    { kOne, 0 },        { kOne, kOne },
    };
    const u32 index = arrow + 1;
    constexpr Direction kLeftOnTheStack{ 0, 0 };
    const Direction direction = index <= 8 ? kDirections[index] : kLeftOnTheStack;
    return frontend::menuresults::setSliderComponents(app, direction.x, direction.y);
}

/* One of the pad's shapes, where the item is.  By address: the pad's last call, whose edx the
 * function leaves. */
void drawDirPadShape(Arena& arena, u32 item, u32 shape, u32 xTable, u32 yTable, u32 index)
{
    const menu::Item& pad = port::record<menu::Item>(arena.app(), item);
    const std::int32_t y = pad.y - (kPadOriginY - signedWord(arena, yTable + 2 * index));
    const std::int32_t x = pad.x - (kPadOriginX - signedWord(arena, xTable + 2 * index));
    port::shapes::drawShapeOf(arena.app(),
                                                      arena.dword(shape + 4 * index), u32(x), u32(y));
}

/* 0x457460: the pad drawn: only what the pointer is on, base and lit. */
u32 dirPadDrawBody(App* app, Arena& arena, u32 item, u32 active)
{
    arena.setDword(kDirPadActive, active);
    // By address: the widget's type it hands in edx, which the core does not take, is the edx the
    // function leaves when the pad is not shown.
    if (frontend::loop::shownNow(arena.app(), item) == 0)
        return 0;
    constexpr u32 kCentre = 8;
    const u32 arrow = frontend::menuawards::dirPadUnderPointer(app);
    if (arrow != u32(-1))
    {
        drawDirPadShape(arena, item, kDirPadShapes, kBaseX, kBaseY, arrow);
        drawDirPadShape(arena, item, kDirPadLitShapes, kLitX, kLitY, arrow);
    }
    else if (frontend::menuawards::dirPadCentreUnderPointer(app) != 0)
    {
        drawDirPadShape(arena, item, kDirPadShapes, kBaseX, kBaseY, kCentre);
        drawDirPadShape(arena, item, kDirPadLitShapes, kLitX, kLitY, kCentre);
    }
    return 0;
}

/* 0x4575a0: its keys: Enter on an arrow chooses it, on the centre stops. */
u32 dirPadKeyBody(App* app, Arena& arena, u32 item, std::uint16_t key)
{
    constexpr std::uint16_t kEnter = 0xd, kLeft = 0x4b00, kRight = 0x4d00, kSpace = 0x20;
    // By address: the widget's type it hands in edx, which the core does not take, is the edx the
    // function leaves when the pad is not shown or not active.
    if (frontend::loop::shownNow(arena.app(), item) == 0)
        return 0;
    if (arena.dword(kDirPadActive) == 0)
        return 0;
    const u32 answer = key == kLeft || key == kRight || key == kSpace ? 2 : 0;
    if (key == kEnter)
    {
        const u32 arrow = frontend::menuawards::dirPadUnderPointer(app);
        if (arrow != u32(-1))
            frontend::menuawards::dirPadChoose(app, arrow);
        else if (frontend::menuawards::dirPadCentreUnderPointer(app) != 0)
            frontend::menuresults::setSliderComponents(app, 0, 0);
    }
    return answer;
}

/* 0x457630: its box round the item. */
u32 dirPadLayoutBody(App* app, u32 item)
{
    if (frontend::loop::shownNow(app, item) != 0)
    {
        constexpr std::int16_t kSide = 0x3d;
        menu::Item& pad = port::record<menu::Item>(app, item);
        pad.boxWidth = kSide;
        pad.boxLeft = std::int16_t(std::uint16_t(pad.x) - 0x15);
        pad.boxHeight = kSide;
        pad.boxTop = std::int16_t(std::uint16_t(pad.y) - 0x16);
    }
    return 0;
}

/* 0x457680: its shapes by name: "int1" to "int9" and "inta" to "inti". */
void dirPadLoadShapesBody(App* app, Arena& arena)
{
    const auto shapeNamed = [&](const char* name) {
        return u32(port::shapes::host::shapeNamed(app, name));
    };
    char name[] = "int?";
    for (u32 i = 0; i < 9; ++i)
    {
        name[3] = char('1' + i);
        arena.setDword(kDirPadShapes + 4 * i, shapeNamed(name));
        name[3] = char('a' + i);
        arena.setDword(kDirPadLitShapes + 4 * i, shapeNamed(name));
    }
}

}

void frontend::menuawards::menuDrawPass(App* app)
{
    Arena arena(app);
    menuDrawPassBody(app, arena);
}

void frontend::menuawards::menuLeave(App* app)
{
    Arena arena(app);
    menuLeaveBody(app, arena);
}

nfs::u32 frontend::menuawards::awardsClear(App* app)
{
    Arena arena(app);
    return awardsClearBody(arena);
}

void frontend::menuawards::awardsGrant(App* app, u32 award, u32 player)
{
    Arena arena(app);
    awardsGrantBody(arena, award, player);
}

void frontend::menuawards::awardsForRace(App* app, u32 player)
{
    Arena arena(app);
    awardsForRaceBody(app, arena, player);
}

nfs::u32 frontend::menuawards::awardsSpeak(App* app, u32 kind)
{
    Arena arena(app);
    return awardsSpeakBody(app, arena, kind);
}

nfs::u32 frontend::menuawards::awardsSpeakForSheet(App* app)
{
    Arena arena(app);
    return awardsSpeakForSheetBody(app, arena);
}

nfs::u32 frontend::menuawards::recordsCompare(App* app, u32 slotA, u32 slotB)
{
    Arena arena(app);
    return recordsCompareBody(arena, slotA, slotB);
}

nfs::u32 frontend::menuawards::recordsSortBy(App* app, u32 key)
{
    Arena arena(app);
    return recordsSortByBody(arena, key);
}

nfs::u32 frontend::menuawards::recordsCount(App* app, u32 track, u32 lapsClass)
{
    Arena arena(app);
    return recordsCountBody(arena, track, lapsClass);
}

nfs::u32 frontend::menuawards::recordByRank(App* app, u32 rank)
{
    Arena arena(app);
    return recordByRankBody(arena, rank);
}

nfs::u32 frontend::menuawards::recordsTimeQualifies(App* app, u32 time)
{
    Arena arena(app);
    return recordsTimeQualifiesBody(app, arena, time);
}

nfs::u32 frontend::menuawards::recordsClearMarks(App* app)
{
    Arena arena(app);
    return recordsClearMarksBody(app, arena);
}

nfs::u32 frontend::menuawards::recordsInsert(App* app, u32 newRecord)
{
    Arena arena(app);
    RecordBytes bytes;
    for (u32 i = 0; i < kRecordBytes; ++i)
        bytes[i] = arena.byte(newRecord + i);
    return recordsInsertBody(app, arena, bytes);
}

nfs::u32 frontend::menuawards::recordsHolderMark(App* app)
{
    Arena arena(app);
    return recordsHolderMarkBody(arena);
}

nfs::u32 frontend::menuawards::recordsSetHolder(App* app, u32 driver, u32 line0, u32 line1, u32 time,
                                             u32 mark)
{
    Arena arena(app);
    return recordsSetHolderBody(arena, arena::text(app, driver), arena::text(app, line0), arena::text(app, line1),
                                time, mark);
}

nfs::u32 frontend::menuawards::recordsSheetSortMark(App* app, u32 item)
{
    return recordsSheetSortMarkBody(app, item);
}

nfs::u32 frontend::menuawards::recordsSheetDraw(App* app, u32 item, u32 hovering)
{
    Arena arena(app);
    return recordsSheetDrawBody(app, arena, item, hovering);
}

void frontend::menuawards::recordsSheetLoad(App* app, u32 item)
{
    Arena arena(app);
    recordsSheetLoadBody(app, arena, item);
}

nfs::u32 frontend::menuawards::recordsSheetSave(App* app, u32 item)
{
    return recordsSheetSaveBody(app, item);
}

void frontend::menuawards::recordsSheetLayout(App* app, u32 item)
{
    recordsSheetLayoutBody(app, item);
}

nfs::u32 frontend::menuawards::recordsSheetKey(App* app, u32 item, u32, u32 key)
{
    Arena arena(app);
    return recordsSheetKeyBody(app, arena, item, std::uint16_t(key));
}

nfs::u32 frontend::menuawards::recordsSheetIdle(App* app, u32 item)
{
    return recordsSheetIdleBody(app, item);
}

nfs::u32 frontend::menuawards::recordsEnterResult(App* app, u32 found)
{
    Arena arena(app);
    return recordsEnterResultBody(app, arena, found);
}

void frontend::menuawards::recordsEnterPlayers(App* app)
{
    Arena arena(app);
    recordsEnterPlayersBody(app, arena);
}

void frontend::menuawards::textFit(App* app, u32 text, u32 most, u32 font)
{
    Arena arena(app);
    textFitBody(app, arena, text, std::int32_t(most), font);
}

void frontend::menuawards::textDrawFitted(App* app, u32 text, u32 x, u32 y, u32 font, u32 align,
                                     u32 colour, u32 most)
{
    textDrawFittedBody(app, arena::text(app, text), x, y, font, align, colour, most);
}

void frontend::menuawards::host::textDrawFitted(App* app, const char* text, u32 x, u32 y, u32 font,
                                           u32 align, u32 colour, u32 most)
{
    textDrawFittedBody(app, text, x, y, font, align, colour, most);
}

nfs::u32 frontend::menuawards::cheatAdvance(App* app, u32 key, u32 progress, u32 code)
{
    Arena arena(app);
    return cheatAdvanceBody(arena, key, progress, code);
}

nfs::u32 frontend::menuawards::cheatKey(App* app, u32 key)
{
    Arena arena(app);
    return cheatKeyBody(app, arena, key);
}

nfs::u32 frontend::menuawards::carArtExists(App* app, u32 car)
{
    Arena arena(app);
    return carArtExistsBody(app, arena, car);
}

nfs::u32 frontend::menuawards::carViewRemember(App* app, u32 name)
{
    Arena arena(app);
    return carViewRememberBody(arena, name);
}

nfs::u32 frontend::menuawards::carStatsDraw(App* app)
{
    Arena arena(app);
    return carStatsDrawBody(app, arena);
}

nfs::u32 frontend::menuawards::carSpecsDraw(App* app)
{
    Arena arena(app);
    return carSpecsDrawBody(app, arena);
}

nfs::u32 frontend::menuawards::carPassesFilter(App* app, u32 car)
{
    Arena arena(app);
    return carPassesFilterBody(arena, car);
}

nfs::u32 frontend::menuawards::carListDraw(App* app)
{
    Arena arena(app);
    return carListDrawBody(app, arena);
}

nfs::u32 frontend::menuawards::carCompareDraw(App* app, u32 item)
{
    Arena arena(app);
    return carCompareDrawBody(app, arena, item);
}

void frontend::menuawards::carCompareLoadArt(App* app, u32 item)
{
    Arena arena(app);
    carCompareLoadArtBody(app, arena, item);
}

nfs::u32 frontend::menuawards::resultsHiddenRemote(App* app, u32 car)
{
    Arena arena(app);
    return resultsHiddenRemoteBody(arena, car);
}

void frontend::menuawards::resultsNetworkNothing(nfs::App* )
{
}

void frontend::menuawards::tournamentScore(App* app)
{
    Arena arena(app);
    tournamentScoreBody(app, arena);
}

void frontend::menuawards::knockoutEliminate(App* app)
{
    Arena arena(app);
    knockoutEliminateBody(app, arena);
}

void frontend::menuawards::resultsCollectFinishers(App* app, u32 table, u32 count)
{
    Arena arena(app);
    resultsCollectBody(app, arena, table, count, participant::kFinisher);
}

void frontend::menuawards::resultsCollectLaps(App* app, u32 table, u32 count)
{
    Arena arena(app);
    resultsCollectBody(app, arena, table, count, participant::kLapResult);
}

void frontend::menuawards::resultsAssign(App* app)
{
    Arena arena(app);
    resultsAssignBody(app, arena);
}

void frontend::menuawards::resultsBuild(App* app)
{
    Arena arena(app);
    resultsBuildBody(app, arena);
}

nfs::u32 frontend::menuawards::resultsName(App* app, u32 found, u32 buffer)
{
    Arena arena(app);
    return resultsNameBody(arena, found, buffer);
}

nfs::u32 frontend::menuawards::resultsPlaceText(App* app, u32 found, u32 buffer)
{
    Arena arena(app);
    return resultsPlaceTextBody(app, arena, found, buffer);
}

nfs::u32 frontend::menuawards::resultsCarName(App* app, u32 found, u32 buffer)
{
    Arena arena(app);
    return resultsCarNameBody(app, arena, found, buffer);
}

nfs::u32 frontend::menuawards::resultsCarLine0(App* app, u32 found, u32 buffer)
{
    Arena arena(app);
    return resultsCarLineBody(arena, found, buffer, 0);
}

nfs::u32 frontend::menuawards::resultsCarLine1(App* app, u32 found, u32 buffer)
{
    Arena arena(app);
    return resultsCarLineBody(arena, found, buffer, 1);
}

nfs::u32 frontend::menuawards::resultsTopSpeedText(App* app, u32 found, u32 buffer)
{
    Arena arena(app);
    return resultsTopSpeedTextBody(app, arena, found, buffer);
}

nfs::u32 frontend::menuawards::dirPadUnderPointer(App* app)
{
    Arena arena(app);
    return dirPadUnderPointerBody(arena);
}

nfs::u32 frontend::menuawards::dirPadCentreUnderPointer(App* app)
{
    Arena arena(app);
    return dirPadCentreUnderPointerBody(arena);
}

nfs::u32 frontend::menuawards::dirPadChoose(App* app, u32 arrow)
{
    return dirPadChooseBody(app, arrow);
}

nfs::u32 frontend::menuawards::dirPadDraw(App* app, u32 item, u32 active)
{
    Arena arena(app);
    return dirPadDrawBody(app, arena, item, active);
}

nfs::u32 frontend::menuawards::dirPadKey(App* app, u32 item, u32, u32 key)
{
    Arena arena(app);
    return dirPadKeyBody(app, arena, item, std::uint16_t(key));
}

nfs::u32 frontend::menuawards::dirPadAnswer(App*)
{
    return u32(-3);
}

nfs::u32 frontend::menuawards::dirPadLayout(App* app, u32 item)
{
    return dirPadLayoutBody(app, item);
}

void frontend::menuawards::dirPadNothing(nfs::App* )
{
}

void frontend::menuawards::dirPadLoadShapes(App* app)
{
    Arena arena(app);
    dirPadLoadShapesBody(app, arena);
}

std::string frontend::menuawards::resultsName(App* app, u32 found)
{
    Arena arena(app);
    if (found == 0)
        return {};
    return arena::text(app, driverRecord(arena, found) + kDriverName);
}

std::string frontend::menuawards::resultsPlaceText(App* app, u32 found)
{
    Arena arena(app);
    return arena::text(app, u32(port::text::lineText(
                                    app, arena.dword(found + participant::kPlace) + 0x2f, 0)));
}

std::string frontend::menuawards::resultsCarName(App* app, u32 found)
{
    Arena arena(app);
    if (found == 0)
        return {};
    const u32 driver = driverRecord(arena, found);
    return arena::text(app, load::nameOf(app, placeAt<u32>(arena.app(), driver + kDriverCar)));
}

std::string frontend::menuawards::resultsCarLine0(App* app, u32 found)
{
    Arena arena(app);
    return found == 0 ? std::string() : std::string(arena::text(app, carLineOf(arena, found, 0)));
}

std::string frontend::menuawards::resultsCarLine1(App* app, u32 found)
{
    Arena arena(app);
    return found == 0 ? std::string() : std::string(arena::text(app, carLineOf(arena, found, 1)));
}

std::string frontend::menuawards::resultsTopSpeedText(App* app, u32 found)
{
    Arena arena(app);
    const Formatted text = topSpeedFormatted(app, arena, found);
    std::string written = crt::host::format(app, text.format, text.words);
    return written;
}

}
