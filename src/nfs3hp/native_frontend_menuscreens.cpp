#include "native_frontend_menuscreens.h"
#include "native_frontend_menus.h"
#include "native_frontend_menuresults.h"
#include "menu_records.h"
#include "port.h"
#include "port_text.h"
#include "native_load_saves.h"
#include "native_carstate.h"
#include "crt.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_controls_input.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_net.h"

#include "native_ea_support.h"
#include "native_frontend.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_glue.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_netsession.h"
#include "native_frontend_pause.h"
#include "native_load_cardb.h"
#include "port_buttons.h"
#include "port_fields.h"
#include "port_loop.h"
#include "port_menus.h"
#include "port_shapes.h"
#include "port_sound_speech.h"
#include "port_text.h"
#include <nfs3hp.h>
#include <array>
#include <iterator>
#include "native_arena.h"

namespace nfs3hp
{
namespace
{

/* The game's float operations on plain values: fild, the single-precision sum, difference and
 * product (fp::), what jb and ja read after fcom, and the truncation of 0x4dfd56 and fistp. */
struct FloatMath
{
    explicit FloatMath(fe::Arena& arena) : m_guest(arena) {}

    static nfs::Float integer(std::int32_t value) { return nfs::Float(nfs::s32(value)); }
    nfs::Float load(nfs::u32 address) const { return nfs::Float(m_guest.floatAt(address)); }
    nfs::Float add(const nfs::Float& a, const nfs::Float& b) { return fp::add(a, b); }
    nfs::Float sub(const nfs::Float& a, const nfs::Float& b) { return fp::sub(a, b); }
    nfs::Float mul(const nfs::Float& a, const nfs::Float& b) { return fp::mul(a, b); }
    bool above(const nfs::Float& a, const nfs::Float& b) { return a > b; }
    bool below(const nfs::Float& a, const nfs::Float& b) { return !(a >= b); }  // or unordered
    std::int32_t truncated(const nfs::Float& value)
    {
        const double chopped = crt::chop(m_guest.app(), double(value));
        return fp::toInteger<nfs::s32>(chopped);
    }

private:
    fe::Arena& m_guest;
};

}  // namespace
}  // namespace nfs3hp

/* The screens that are neither the race's pause, nor the cars', nor the network's,
 * decompiled:
 *
 *   racetype   the kind of race, of six;
 *   level      LEVEL.MNU: the cops' assists, a duel's own items;
 *   camera     CAMERA.MNU: the views the camera cycles through;
 *   setup      SETUP.MNU: the way in, one player or two, the web site's dialogs;
 *   loadsave   LOADSAVE.MNU: the list of kept replays, tournaments, knockouts
 *              and ghosts, with a description of the one selected;
 *   records    RECORDS.MNU: a track's records, and deleting them;
 *   postgame   POSTGAME.MNU: the sheets after a race, what can be saved of it,
 *              the awards it won, and the way back;
 *   credits    the credits' pages, sliding across; credits1 the showcase's.
 *
 * With them the race's results, which only these screens sort and look up: a
 * table of 16 participants for each of two groups (group 0 the race, group 1
 * the fastest laps) and the order they are sorted in at 0x5595d8.
 *
 * Checking a kept file's cars and loading a ghost's stay with loading (0x478090,
 * 0x478100, 0x477b50), the network's way out with the network's code
 * (0x4a6a10), and the dial-up check with Windows' libraries (0x49f790,
 * 0x49f880): called directly.
 *
 * Each function a C++ core in frontend::menuscreens (native_frontend_menuscreens.h), run as a handler by its ID
 * (menu_handlers_screens2.cpp), its locals C++'s.  A core of the menu files is called as C++, the
 * port's and the libraries' as typed calls.  Interim, in the arena (marked): what a library that takes it only by
 * address is handed -- qsort's array, a car's id, the mouse's three words, a kept file's path. */
namespace nfs3hp
{

namespace
{

using fe::Arena;

/* The question as fe::openQuestion opens it (0x4446d0), with what it answers. */
nfs::u32 openQuestionAnswer(Arena& arena, const fe::Question& question)
{
    return frontend::dialogs::openQuestion(arena.app(), question.lineCount, question.lines,
                                           question.buttonCount, question.buttons, question.buttonHelp, question.focus,
                                           question.column, question.callback);
}
using fe::ArenaString;
using fe::Item;

/* The screen's item by its codelink, by name (frontend::menus::host::findItem); null when it has none. */
Item itemByCodelink(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    return Item(arena, frontend::menus::host::findItem(arena.app(), menu, codelink.text));
}

constexpr nfs::u32 kNetworkConnected = 0x7a22e0;
constexpr nfs::u32 kNetworkHost = 0x7a22da;      // int16
constexpr nfs::u32 kNetworkLeaving = 0x7a22dc;   // int16: the game is over for this machine
constexpr nfs::u32 kNetworkLost = 0x7a22de;      // int16: to be told as the next screen opens
constexpr nfs::u32 kDeveloperFlags = 0x55eb2e;   // byte
constexpr std::uint8_t kPracticeOnly = 0x20;
constexpr std::uint8_t kNoFinishers = 0x40;

/* An item as its widget's record (menu_records.h, the tables' in native_frontend_menuresults.h). */
template <class T>
T& itemAt(nfs::App* app, nfs::u32 item)
{
    return port::record<T>(app, item);
}

constexpr std::uint32_t kShortMessage = 0x200;     // a message's time, in ticks
constexpr std::uint32_t kLongMessage = 0x400;

/* A message of `lineCount` lines up for `time` ticks: the dialogs' (keys 1, no callback). */
nfs::u32 openMessage(nfs::App* app, nfs::u32 lineCount, nfs::u32 lines,
                       nfs::u32 time)
{
    return frontend::dialogs::openMessage(app, lineCount, lines, time, 1, 0);
}

/* Greyed out and hidden, the state and flags bytes as one word; and both undone. */
void greyAndHide(Arena& arena, nfs::u32 item)
{
    menu::Item& it = itemAt<menu::Item>(arena.app(), item);
    it.setStateWord(std::uint16_t(it.stateWord() | menu::kGreyedAndHiddenWord));
}

void showAgain(Arena& arena, nfs::u32 item)
{
    menu::Item& it = itemAt<menu::Item>(arena.app(), item);
    it.setStateWord(std::uint16_t(it.stateWord() & ~menu::kGreyedAndHiddenWord));
}

std::int32_t signedWord(const Arena& arena, nfs::u32 address)
{
    return std::int16_t(arena.word(address));
}

std::int32_t signedDword(const Arena& arena, nfs::u32 address)
{
    return std::int32_t(arena.dword(address));
}

/* sprintf's text of the format at `format` with `words`, made on the host. */
std::string formatted(nfs::App* app, nfs::u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(app, format, words);
    return text;
}

/* ---------------------------------------------------------------------------
 * level
 * ------------------------------------------------------------------------- */

constexpr ArenaString kCopAssists[] = { { 0x53a75c, "copassist1" }, { 0x53a768, "copassist2" } };
constexpr ArenaString kDuelDisabled[] = {
    { 0x53a774, "disable1" }, { 0x53a780, "disable2" }, { 0x53a78c, "disable3" },  { 0x53a798, "disable4" },
    { 0x53a7a4, "disable5" }, { 0x53a7b0, "disable6" }, { 0x53a7bc, "disable7" },  { 0x53a7c8, "disable8" },
    { 0x53a7d4, "disable9" }, { 0x53a7e0, "disable10" },
};

}  // namespace

/* 0x45d630, level as it opens: in a duel of one player the cops' assists are
 * open and the ten others closed; else the assists are closed. */
nfs::u32 frontend::menuscreens::levelOnEnter(App* app, nfs::u32 menu)
{
    Arena arena(app);
    const bool soloDuel = gameSettings(arena).raceType == 3 && gameSettings(arena).playMode == 0;
    for (const ArenaString& codelink : kCopAssists)
        if (Item item = itemByCodelink(arena, menu, codelink))
            item.setDisabled(!soloDuel);
    if (soloDuel)
        for (const ArenaString& codelink : kDuelDisabled)
            if (Item item = itemByCodelink(arena, menu, codelink))
                item.setDisabled(true);
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * setup
 * ------------------------------------------------------------------------- */

constexpr ArenaString kSetupOnePlayer{ 0x539614, "SETUP_ONEPLAYERBUTTON" };
constexpr ArenaString kSetupConnect{ 0x53962c, "SETUP_CONNECTPLAYERS" };
constexpr ArenaString kSetupTwoPlayers{ 0x539644, "SETUP_TWOPLAYERBUTTON" };
constexpr ArenaString kSetupWebSite{ 0x53965c, "SETUP_NfsWebSite" };
constexpr ArenaString kSetupLoad{ 0x539670, "SETUP_LOADBUTTON" };
constexpr ArenaString kSetupName{ 0x53960c, "Setup" };
constexpr nfs::u32 kConnectionLost = 0x664674;    // char*: its line
constexpr nfs::u32 kWebSiteAnswer = 0x55e894;
constexpr nfs::u32 kRaceDialogCanCancel = 0x559540;

}  // namespace

/* 0x452f80, setup as it opens: the network shut if the race left one; a
 * developer's start, and the buttons' clicks. */
nfs::u32 frontend::menuscreens::setupOnEnter(App* app, nfs::u32 menu)
{
    Arena arena(app);
    gameSettings(arena).playMode = 0;
    if (arena.dword(kNetworkConnected) != 0)
    {
                ea::networkClosed(app);
    }
    if (arena.word(kNetworkLost) != 0)
    {
        arena.setDword(kConnectionLost, fe::text(arena, 0x114));
        openMessage(app, 1, kConnectionLost, kShortMessage);
        arena.setWord(kNetworkLost, 0);
    }
    if (Item onePlayer = itemByCodelink(arena, menu, kSetupOnePlayer))
    {
        const std::uint8_t flags = arena.byte(kDeveloperFlags);
        if (flags & kPracticeOnly)
        {
            gameSettings(arena).raceType = 3;
        }
        else if (flags & 0x10)
        {
            gameSettings(arena).raceType = 3;
            if (arena.byte(kDeveloperFlags + 1) & 4)
                if (Item connect = itemByCodelink(arena, menu, kSetupConnect))
                    connect.setDisabled(true);
        }
        else
        {
            onePlayer.setOnClick(menu::id::setupOnePlayerClicked);
        }
    }
    if (Item twoPlayers = itemByCodelink(arena, menu, kSetupTwoPlayers))
        twoPlayers.setOnClick(menu::id::setupTwoPlayersClicked);
    if (Item webSite = itemByCodelink(arena, menu, kSetupWebSite))
        webSite.setOnClick(menu::id::setupWebSiteClicked);
    if (gameSettings(arena).installIsRemote != 0)
    {
        for (const ArenaString& codelink : { kSetupOnePlayer, kSetupTwoPlayers, kSetupLoad })
            if (Item item = itemByCodelink(arena, menu, codelink))
                item.setDisabled(true);
    }
    frontend::glue::resetAttractTimer(app);
    return 0;
}

/* 0x452f60, setup on every pass: the attract-mode movie, when it is time. */
nfs::u32 frontend::menuscreens::setupOnFrame(App* app)
{
    const nfs::u32 played = frontend::glue::attractMode(app);
    return played != 0 ? fe::kMenuMoviePlayed : played;
}

/* 0x452ac0: the race dialog answered.  The kinds of race its buttons stand
 * for lie one lower in a network game, which has no duel; returns the menu
 * loop's answer, 5 on to the next screen. */
nfs::u32 frontend::menuscreens::setupRaceAnswered(App* app, nfs::u32 answer, nfs::u32 closes)
{
    Arena arena(app);
    constexpr nfs::u32 kOnward = 5, kStay = 2;
    nfs::u32 next = 0;
    bool close = false;
    if (answer == fe::kDialogEnter)
    {
        const bool network = gameSettings(arena).networkGame != 0;
        close = true;
        next = kOnward;
        switch (fe::dialogFocus(arena))
        {
        case 0:
            gameSettings(arena).raceType = 0;
            break;
        case 1:
            gameSettings(arena).raceType = network ? 2 : 3;
            break;
        case 2:
            gameSettings(arena).raceType = network ? 1 : 2;
            break;
        case 3:
            if (network)
                next = kStay;
            else
                gameSettings(arena).raceType = 1;
            break;
        case 4:
            next = kStay;
            break;
        default:
            close = false;
            next = 0;
            break;
        }
    }
    else if (answer == fe::kDialogEscape && arena.dword(kRaceDialogCanCancel) != 0)
    {
        close = true;
        next = kStay;
    }
    if (closes != 0)
        arena.setByte(closes, close ? 1 : 0);
    if (std::int32_t(gameSettings(arena).playMode) > 1)
        next = kStay;
    return next;
}

/* 0x452bd0: the race dialog: its buttons one fewer on the network, each with
 * its line of help; the last, Cancel, only if `canCancel`. */
nfs::u32 frontend::menuscreens::setupAskRace(App* app, nfs::u32 canCancel)
{
    Arena arena(app);
    constexpr nfs::u32 kLine = 0x559544, kButtons = 0x559548, kHelp = 0x55955c;
    const nfs::u32 network = gameSettings(arena).networkGame != 0 ? 1 : 0;
    arena.setDword(kLine, 0);
    arena.setDword(kRaceDialogCanCancel, canCancel);
    crt::memset(arena.app(), kButtons, 0, 0x14);
    crt::memset(arena.app(), kHelp, 0, 0x14);
    arena.setDword(kLine, fe::text(arena, 0x10f));
    arena.setDword(kButtons, fe::text(arena, 0xd5));
    arena.setDword(kButtons + 4, fe::text(arena, 0xdc));
    const nfs::u32 third = 2 - network, fourth = 3 - network, fifth = 4 - network;
    arena.setDword(kButtons + 4 * third, fe::text(arena, 0xd7));
    arena.setDword(kButtons + 4 * fourth, fe::text(arena, 0xd6));
    arena.setDword(kButtons + 4 * fifth, fe::text(arena, 0xc6));
    arena.setDword(kHelp, fe::text(arena, 0x181));
    arena.setDword(kHelp + 4, fe::text(arena, 0x184));
    arena.setDword(kHelp + 4 * third, fe::text(arena, 0x183));
    arena.setDword(kHelp + 4 * fourth, fe::text(arena, 0x182));
    arena.setDword(kHelp + 4 * fifth, 0);
    fe::Question question{};
    question.lineCount = 1;
    question.lines = kLine;
    question.buttonCount = (canCancel != 0 ? 1 : 0) + 4 - network;
    question.buttons = kButtons;
    question.buttonHelp = kHelp;
    // port: the button of the kind chosen last, as setupRaceAnswered has them off the network (with a Cancel it
    // is never the network's): the game took the kind for the button's number, and Hot Pursuit came up as
    // Tournament, Tournament as Hot Pursuit.
    static constexpr nfs::u32 kButtonOf[] = {0, 3, 2, 1};
    const nfs::u32 type = gameSettings(arena).raceType;
    question.focus = canCancel != 0 && type < 4 ? kButtonOf[type] : 0;
    question.column = 1;
    question.callback = menu::id::setupRaceAnswered;
    return openQuestionAnswer(arena, question);
}

namespace
{

/* 0x452d40 and 0x452f20: the buttons, two players side by side or one, each
 * off the network, on to the race dialog. */
nfs::u32 setupPlayersClicked(nfs::App* app, Arena& arena, nfs::u32 players)
{
    gameSettings(arena).playMode = players;
    gameSettings(arena).networkGame = 0;
    arena.setDword(kNetworkConnected, 0);
    arena.setWord(kNetworkHost, 1);
    frontend::menuscreens::setupAskRace(app, 1);
    return 2;
}

}  // namespace

/* 0x452d40: two players side by side. */
nfs::u32 frontend::menuscreens::setupTwoPlayersClicked(App* app)
{
    Arena arena(app);
    return setupPlayersClicked(app, arena, 1);
}

/* 0x452f20: one player. */
nfs::u32 frontend::menuscreens::setupOnePlayerClicked(App* app)
{
    Arena arena(app);
    return setupPlayersClicked(app, arena, 0);
}

/* 0x452d80: the web site's "not possible" answered: the dialog closes. */
nfs::u32 frontend::menuscreens::setupWebSiteRefused(App* app, nfs::u32 answer, nfs::u32 closes)
{
    Arena arena(app);
    if (answer != fe::kDialogEnter && answer != fe::kDialogEscape)
        return 0;
    fe::dialogFocus(arena);
    if (closes != 0)
        arena.setByte(closes, 1);
    return 2;
}

/* 0x452db0: whether the screen up is setup itself. */
nfs::u32 frontend::menuscreens::setupIsCurrent(App* app)
{
    Arena arena(app);
    const nfs::u32 menu = port::loop::currentMenuOf(app);
    return crt::stricmp(arena.app(), port::record<menu::Screen>(app, menu).name,
                                                       kSetupName.address) == 0
               ? 1
               : 0;
}

/* 0x452de0: the web site's question answered: Yes leaves the menus for it,
 * coming back by which screen it was asked on. */
nfs::u32 frontend::menuscreens::setupWebSiteAnswered(App* app, nfs::u32 answer, nfs::u32 closes)
{
    Arena arena(app);
    if (answer == fe::kDialogEnter)
    {
        const nfs::u32 focus = fe::dialogFocus(arena);
        if (focus == 0)
        {
            arena.setDword(kWebSiteAnswer, setupIsCurrent(app) != 0 ? 1 : 2);
            return 0xa;
        }
        if (closes != 0)
            arena.setByte(closes, focus == 1 ? 1 : 0);
        return 2;
    }
    if (answer == fe::kDialogEscape)
    {
        if (closes != 0)
            arena.setByte(closes, 1);
        return 2;
    }
    return 0;
}

/* 0x452e60: the web site's button: asked first, or refused if the machine
 * has no way to dial out. */
nfs::u32 frontend::menuscreens::setupWebSiteClicked(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kLines = 0x664660, kButtons = 0x66466c;
    fe::Question question{};
    question.lines = kLines;
    question.buttons = kButtons;
    // 0x49f880 handed what the first gave back in eax: 0, no names wanted.
    const nfs::u32 running = netsession::rasAvailable(app);
    if (running != 0 || netsession::rasPhoneBook(app, running) != 0)
    {
        arena.setDword(kLines, fe::text(arena, 0x1c0));
        arena.setDword(kLines + 4, fe::text(arena, 0x1c1));
        arena.setDword(kButtons, fe::text(arena, 0xc4));
        arena.setDword(kButtons + 4, fe::text(arena, 0xc5));
        question.lineCount = 2;
        question.buttonCount = 2;
        question.callback = menu::id::setupWebSiteAnswered;
    }
    else
    {
        arena.setDword(kLines, fe::text(arena, 0x1c2));
        arena.setDword(kButtons, fe::text(arena, 0xf9));
        question.lineCount = 1;
        question.buttonCount = 1;
        question.callback = menu::id::setupWebSiteRefused;
    }
    fe::openQuestion(arena, question);
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The race's results
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kParticipants = 0x6647b0;
constexpr nfs::u32 kParticipantSize = 0x9ac;
constexpr nfs::u32 kGroupSize = 0x9ac0;           // 16 of them
constexpr nfs::u32 kGroupCounts = 0x677d30;
constexpr nfs::u32 kPartId = 0x1f0;
constexpr nfs::u32 kPartFlags = 0x200;            // byte
constexpr nfs::u32 kPartCar = 0x220;              // its car's record; +0x10 the car, +0x34 its name
constexpr nfs::u32 kPartRank = 0x238;
constexpr nfs::u32 kPartLapTime = 0x2b8;          // float
constexpr nfs::u32 kPartHuman = 0x2bc;
constexpr nfs::u32 kPartState = 0x2c4;
constexpr nfs::u32 kPartPoints = 0x2c8;
constexpr nfs::u32 kPartLaps = 0x2cc;
constexpr nfs::u32 kPartTime = 0x2d4;
constexpr nfs::u32 kSortOrders = 0x5595d8;        // int16[16] for each group: the participants in order, or -1
constexpr nfs::u32 kSortKey = 0x559618;
constexpr nfs::u32 kSortDescending = 0x55961c;


nfs::u32 participant(nfs::u32 group, std::int32_t index)
{
    return kParticipants + group * kGroupSize + nfs::u32(index) * kParticipantSize;
}

}  // namespace

/* 0x4554e0: a group's participant by its id, or 0. */
nfs::u32 frontend::menuscreens::resultsParticipantById(App* app, nfs::u32 group, nfs::u32 id)
{
    Arena arena(app);
    for (std::int32_t i = 0; i < signedDword(arena, kGroupCounts + 4 * group); ++i)
    {
        const nfs::u32 found = participant(group, i);
        if (arena.dword(found + kPartId) == id)
        {
            return found;
        }
    }
    return 0;
}

/* 0x455530: its car's two ranks, into *a and *b, if there is one. */
nfs::u32 frontend::menuscreens::resultsParticipantRanks(App* app, nfs::u32 found, nfs::u32 a, nfs::u32 b)
{
    Arena arena(app);
    if (found == 0)
        return 0;
    nfs::u32 ranked = 0, total = 0;
    const nfs::u32 result = host::resultsParticipantRanks(app, found, ranked, total);
    arena.setDword(a, ranked);
    arena.setDword(b, total);
    return result;
}

nfs::u32 frontend::menuscreens::host::resultsParticipantRanks(App* app, nfs::u32 found, nfs::u32& a,
                                                         nfs::u32& b)
{
    Arena arena(app);
    if (found == 0)
        return 0;
    a = nfs::u32(std::int32_t(gameSettings(arena).tournament.raceScores[placeAt<nfs::u32>(arena.app(), arena.dword(found + kPartCar) + 0x10)]));
    const nfs::u32 rank = nfs::u32(std::int32_t(gameSettings(arena).tournament.totals[placeAt<nfs::u32>(arena.app(), arena.dword(found + kPartCar) + 0x10)]));
    b = rank;
    return rank;
}

/* 0x4557b0: whether it is what the mask asks: 4 and 8 flags it has, 1 and 2
 * flags it has not, 0x10 and 0x20 its state is or is not `state`. */
nfs::u32 frontend::menuscreens::resultsParticipantMatches(App* app, nfs::u32 found, nfs::u32 mask,
                                                     nfs::u32 state)
{
    Arena arena(app);
    const std::uint8_t flags = arena.byte(found + kPartFlags);
    if ((mask & 4) && !(flags & 2))
        return 0;
    if ((mask & 8) && !(flags & 4))
        return 0;
    if ((mask & 1) && (flags & 2))
        return 0;
    if ((mask & 2) && (flags & 4))
        return 0;
    if ((mask & 0x10) && state != arena.dword(found + kPartState))
        return 0;
    if ((mask & 0x20) && state == arena.dword(found + kPartState))
        return 0;
    return 1;
}

namespace
{

/* Bigger first: -1 when b's field is the bigger. */
std::int32_t biggerFirst(const Arena& arena, nfs::u32 a, nfs::u32 b, nfs::u32 field)
{
    const std::int32_t va = signedDword(arena, a + field), vb = signedDword(arena, b + field);
    return vb > va ? -1 : vb < va ? 1 : 0;
}

/* By a car's rank, and the same rank by who has flag 4 last. */
std::int32_t byCarRank(const Arena& arena, nfs::u32 a, nfs::u32 b, const std::int16_t* ranks)
{
    const std::int32_t ra = ranks[placeAt<nfs::u32>(arena.app(), arena.dword(a + kPartCar) + 0x10)];
    const std::int32_t rb = ranks[placeAt<nfs::u32>(arena.app(), arena.dword(b + kPartCar) + 0x10)];
    if (ra != rb)
        return ra < rb ? -1 : 1;
    const bool fa = (arena.byte(a + kPartFlags) & 4) != 0, fb = (arena.byte(b + kPartFlags) & 4) != 0;
    return fa == fb ? 0 : fa ? 1 : -1;
}

}  // namespace

/* 0x455840, for qsort: two participants in the order the sort asked for by
 * kSortKey (0 none, 1 rank, 2 lap time, 3 and 4 the car's ranks, 5 laps, 6
 * points, 7 time, 8 the car's name), ties by rank. */
nfs::u32 frontend::menuscreens::resultsCompare(App* app, nfs::u32 aAt, nfs::u32 bAt)
{
    Arena arena(app);
    const nfs::u32 a = arena.dword(aAt), b = arena.dword(bAt);
    std::int32_t order = 0;
    switch (arena.dword(kSortKey))
    {
    case 1:
        order = biggerFirst(arena, a, b, kPartRank);
        break;
    case 2:
    {
        // Three comparisons as the game makes them: NaN against anything is 0.
        FloatMath x87(arena);
        const nfs::Float fa = x87.load(a + kPartLapTime), fb = x87.load(b + kPartLapTime);
        if (x87.below(fa, fb))
            order = -1;
        if (x87.above(fa, fb))
            order = 1;
        if (!(fa < fb) && !(fa > fb))  // equal, or unordered: fcom's c3
            order = 0;
        break;
    }
    case 3:
        order = byCarRank(arena, a, b, gameSettings(arena).tournament.raceScores);
        break;
    case 4:
        order = byCarRank(arena, a, b, gameSettings(arena).tournament.totals);
        break;
    case 5:
        order = biggerFirst(arena, a, b, kPartLaps);
        break;
    case 6:
        order = biggerFirst(arena, a, b, kPartPoints);
        break;
    case 7:
    {
        // Smaller first, those without a time last, then more laps first.
        const std::int32_t ta = signedDword(arena, a + kPartTime), tb = signedDword(arena, b + kPartTime);
        if (ta != 0 && tb != 0)
            order = ta < tb ? -1 : tb < ta ? 1 : 0;
        else if (ta != 0)
            order = -1;
        else if (tb != 0)
            order = 1;
        else
            order = -biggerFirst(arena, a, b, kPartLaps);
        break;
    }
    case 8:
        order = std::int32_t(crt::stricmp(arena.app(), arena.dword(a + kPartCar) + 0x34, arena.dword(b + kPartCar) + 0x34));
        break;
    default:
        break;
    }
    if (arena.dword(kSortDescending) == 1)
        order = -order;
    if (order == 0)
        order = biggerFirst(arena, a, b, kPartRank);
    return nfs::u32(order);
}

/* 0x455c10: a group sorted, by a key and a way: the order's table filled,
 * -1 past its participants. */
void frontend::menuscreens::resultsSort(App* app, nfs::u32 group, nfs::u32 key, nfs::u32 descending)
{
    Arena arena(app);
    // Interim: the array in the arena for the game's qsort, which takes it by address (its order of equal ones the
    // runtime's).
    const fe::Locals frame(arena, 16 + 0x40);
    const nfs::u32 sorted = arena.locals();    // nfs::u32[16]
    const nfs::u32 order = kSortOrders + (group << 5);
    for (nfs::u32 i = 0; i < 16; ++i)
    {
        arena.setWord(order + 2 * i, 0xffff);
        arena.setDword(sorted + 4 * i, participant(group, std::int32_t(i)));
    }
    arena.setDword(kSortKey, key);
    arena.setDword(kSortDescending, descending);
    const nfs::u32 count = arena.dword(kGroupCounts + 4 * group);
    crt::qsort(arena.app(), sorted, count, 4, &frontend::menuscreens::resultsCompare);
    const std::int32_t n = signedDword(arena, kGroupCounts + 4 * group);
    if (n <= 0)
        return;
    for (std::int32_t i = 0; i < n; ++i)
        for (std::int32_t j = 0; j < n; ++j)
            if (participant(group, j) == arena.dword(sorted + 4 * nfs::u32(i)))
                arena.setWord(order + 2 * nfs::u32(i), std::uint16_t(j));
}

/* 0x455cd0: the index-th in the order that matches a mask (0: any), or 0.
 * Past the participants, or past the 16 slots, none.  (Ebx, ecx and edx left
 * as its search leaves them, read by no caller.) */
nfs::u32 frontend::menuscreens::resultsNth(App* app, nfs::u32 group, nfs::u32 index, nfs::u32 mask,
                                      nfs::u32 state)
{
    Arena arena(app);
    if (std::int32_t(index) > 0x10)
        return 0;
    const nfs::u32 order = kSortOrders + (group << 5);
    const std::int32_t count = signedDword(arena, kGroupCounts + 4 * group);
    if (mask == 0)
    {
        const std::int32_t at = signedWord(arena, order + 2 * index);
        if (at < 0)
            return 0;
        if (at > count)
            return 0;
        return participant(group, at);
    }
    nfs::u32 found = 0;
    for (nfs::u32 slot = 0; slot < 16; ++slot)
    {
        const std::int32_t at = std::int16_t(arena.word(order + 2 * slot));
        if (at < 0 || at > count)
            continue;
        const nfs::u32 candidate = participant(group, at);
        const nfs::u32 matches = resultsParticipantMatches(app, candidate, mask, state);
        if (matches == 0)
            continue;
        if (found == index)
        {
            return candidate;
        }
        ++found;
    }
    return 0;
}

/* 0x455dd0: the same for an order made for the occasion, the group's kept
 * as it was. */
nfs::u32 frontend::menuscreens::resultsNthSorted(App* app, nfs::u32 group, nfs::u32 index, nfs::u32 key,
                                            nfs::u32 descending, nfs::u32 mask, nfs::u32 state)
{
    Arena arena(app);
    const nfs::u32 order = kSortOrders + (group << 5);
    // The group's order, its 0x20 bytes, kept and put back (memmove's, as the game's code does).
    std::uint8_t kept[0x20];
    for (nfs::u32 i = 0; i < 0x20; ++i)
        kept[i] = arena.byte(order + i);
    resultsSort(app, group, key, descending);
    const nfs::u32 found = resultsNth(app, group, index, mask, state);
    for (nfs::u32 i = 0; i < 0x20; ++i)
        arena.setByte(order + i, kept[i]);
    return found;
}

namespace
{

/* ---------------------------------------------------------------------------
 * records
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kRecordsFile = 0x559408;       // the records, loaded
constexpr nfs::u32 kRecordTimes = 0x55940c;       // the track's chosen, in it
constexpr nfs::u32 kRecordHolder = 0x559410;
constexpr nfs::u32 kRecordsDelete = 0x559424;     // the item
constexpr ArenaString kRecordsDeleteItem{ 0x5395c0, "RECORD_DELETE" };
constexpr ArenaString kRecordsSheet{ 0x5395d0, "RECORDS_SHEET" };

}  // namespace

/* 0x44f670: a track's and a direction's records chosen.  Edx left at the
 * holder's, read by no caller. */
nfs::u32 frontend::menuscreens::recordsSelect(App* app, nfs::u32 track, nfs::u32 kind)
{
    Arena arena(app);
    const nfs::u32 file = arena.dword(kRecordsFile);
    const nfs::u32 times = nfs::u32(std::int32_t(kind) % 3) * 0x15634 + file + 0x16e0 + track * 0x1f1c;
    const nfs::u32 offset = track * 0x214;
    const nfs::u32 holder = file + 4 + offset;
    arena.setDword(kRecordTimes, times);
    arena.setDword(kRecordHolder, holder);
    return offset;
}

/* 0x44fa90: the holder of the chosen record: whether there is one, and its
 * names, into three buffers. */
nfs::u32 frontend::menuscreens::recordsRead(App* app, nfs::u32 first, nfs::u32 second, nfs::u32 third)
{
    Arena arena(app);
    if (arena.dword(arena.dword(kRecordHolder)) != 0)
    {
        arena.copyString(first, arena.dword(kRecordHolder) + 8);
        arena.copyString(second, arena.dword(kRecordHolder) + 0x13);
        arena.copyString(third, arena.dword(kRecordHolder) + 0x113);
    }
    return arena.dword(arena.dword(kRecordHolder));
}

/* 0x44fbc0: the chosen records wiped. */
nfs::u32 frontend::menuscreens::recordsClear(App* app)
{
    Arena arena(app);
    arena.setDword(arena.dword(kRecordTimes), 0);
    const nfs::u32 holder = arena.dword(kRecordHolder);
    arena.setDword(holder, 0);
    return holder;
}

/* 0x450f70, records as it opens. */
nfs::u32 frontend::menuscreens::recordsOnEnter(App* app, nfs::u32 menu)
{
    Arena arena(app);
    Item erase = itemByCodelink(arena, menu, kRecordsDeleteItem);
    arena.setDword(kRecordsDelete, erase.address());
    if (erase)
        erase.setOnClick(menu::id::recordsDeleteClicked);
    const nfs::u32 language = gameSettings(arena).language;
    if (language == 1 || language == 5)
    {
        if (Item sheet = itemByCodelink(arena, menu, kRecordsSheet))
        {
            frontend::menuawards::RecordsSheetItem& records = itemAt<frontend::menuawards::RecordsSheetItem>(app, sheet.address());
            records.columnWidths[4] = 0x59;
            records.columnWidths[5] = 0x2a;
            records.columnWidths[3] = 0x48;
        }
    }
    return 0;
}

/* 0x450f20, records on every pass: delete is open while there is something
 * to delete. */
nfs::u32 frontend::menuscreens::recordsOnFrame(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kChosenTrack = 0x559418, kChosenKind = 0x55941c;
    if (arena.dword(kRecordsDelete) == 0)
        return 0;
    bool any = false;
    if (recordsLoaded(app) != 0)
        any = frontend::menuawards::recordsCount(app, arena.dword(kChosenTrack), arena.dword(kChosenKind)) != 0;
    Item(arena, arena.dword(kRecordsDelete)).setDisabled(!any);
    return 0;
}

/* 0x450eb0: delete's click: asked first. */
nfs::u32 frontend::menuscreens::recordsDeleteClicked(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kButtons = 0x6645e4, kLine = 0x6645ec;
    arena.setDword(kButtons, fe::text(arena, 0xc4));
    arena.setDword(kButtons + 4, fe::text(arena, 0xc5));
    arena.setDword(kLine, fe::text(arena, 0x145));
    fe::Question question{};
    question.lineCount = 1;
    question.lines = kLine;
    question.buttonCount = 2;
    question.buttons = kButtons;
    question.focus = 1;
    question.callback = menu::id::recordsDeleteAnswered;
    fe::openQuestion(arena, question);
    return 2;
}

/* 0x450e50: the answer: Yes wipes them.  Either closes the dialog. */
nfs::u32 frontend::menuscreens::recordsDeleteAnswered(App* app, nfs::u32 answer, nfs::u32 closes)
{
    Arena arena(app);
    if (answer == fe::kDialogEnter || answer == fe::kDialogEscape)
    {
        if (answer == fe::kDialogEnter && fe::dialogFocus(arena) == 0)
            recordsClear(app);
        if (closes != 0)
            arena.setByte(closes, 1);
        return 2;
    }
    if (closes != 0)
        arena.setByte(closes, 0);
    return 0;
}

/* 0x4cef00: whether a track has a record's holder, the records' file loaded
 * for the moment if it is not. */
nfs::u32 frontend::menuscreens::recordsHolder(App* app, nfs::u32 track)
{
    Arena arena(app);
    if (arena.byte(kDeveloperFlags) & kPracticeOnly)
        return 1;
    const nfs::u32 trackIndex = nfs::u32(std::int32_t(std::int16_t(track)));
    const bool loaded = recordsLoaded(app) != 0;
    if (!loaded)
    {
        load::recordsTableLoaded(app);
    }
    recordsSelect(app, trackIndex, 0);
    // recordsRead's answer, the holder's first word; the names it copies into a buffer of the frame,
    // which nothing reads, are not copied.
    const nfs::u32 holder = arena.dword(arena.dword(kRecordHolder));
    if (!loaded)
    {
        // Only looked at: nothing to save, as the code did at every race's load.
        load::recordsTableFreed(app);
    }
    return holder;
}

namespace
{

/* ---------------------------------------------------------------------------
 * postgame
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kSheetSummary = 0x5593f0;
constexpr nfs::u32 kSheetToggle = 0x5593f4;
constexpr nfs::u32 kSheetRecords = 0x5593f8;
constexpr nfs::u32 kSheetTournament = 0x5593fc;
constexpr nfs::u32 kSheetCop = 0x559400;
constexpr nfs::u32 kSheetPerformance = 0x559404;
constexpr nfs::u32 kSheetShown = 0x55936c;
constexpr nfs::u32 kSheetCycle = 0x559370;        // int16[], which sheets are toggled through, ending 0
// Each sheet's slide (its widget's `slide`): 3 hidden, 2 hiding, 1 shown; where it stands next to it.
constexpr std::int16_t kSheetHidden = 3, kSheetHiding = 2, kSheetUp = 1;
constexpr std::int16_t kSheetOut = 0x2a8;          // where a sheet stands slid out

// The sheets' widgets (native_frontend_menuresults.h, native_frontend_menuawards.h).
using frontend::menuawards::RecordsSheetItem;
using frontend::menuresults::ResultsItem;
using frontend::menuresults::SideBySideItem;
using frontend::menuresults::StandingsItem;

/* A sheet slid out, hidden. */
template <class Sheet>
void hideSheet(nfs::App* app, nfs::u32 sheet)
{
    Sheet& s = itemAt<Sheet>(app, sheet);
    s.slide = kSheetHidden;
    s.slideX = kSheetOut;
}

/* A sheet hiding, unless it is hidden already. */
template <class Sheet>
void sheetHiding(nfs::App* app, nfs::u32 sheet)
{
    Sheet& s = itemAt<Sheet>(app, sheet);
    if (s.slide != kSheetHidden)
        s.slide = kSheetHiding;
}

/* A sheet coming up, open. */
template <class Sheet>
void bringSheetUp(Arena& arena, nfs::u32 sheet)
{
    itemAt<Sheet>(arena.app(), sheet).slide = kSheetUp;
    Item(arena, sheet).setDisabled(false);
}
constexpr nfs::u32 kCyclePlain = 0x5593b0;
constexpr nfs::u32 kCycleTournament = 0x559390;
constexpr nfs::u32 kCycleDuel = 0x5593d0;

// A track's name's line, for each track (nfs3.exe 0x44e152).
constexpr std::int16_t kTrackNameIds[10] = { 0x66, 0x67, 0x68, 0x69, 0x6a, 0x6b, 0x6c, 0x6d, 0x6e, 0 };
constexpr nfs::u32 kTrackLine = 0x6644c4;
constexpr nfs::u32 kTrackUnlocked = 0x556382;     // int16 for each track
constexpr nfs::u32 kTrackNames = 0x55636e;

constexpr ArenaString kPgRaceNow{ 0x539494, "racenow" };
constexpr ArenaString kPgSpeech{ 0x53949c, "PG_SPEECH" };
constexpr ArenaString kPgTrackAndLaps{ 0x5394a8, "TRACK_AND_LAPS" };
constexpr ArenaString kPgTrackFormat{ 0x5394b8, "%d %s %s" };
constexpr ArenaString kPgRecords{ 0x5394c4, "RECORDS_SHEET" };
constexpr ArenaString kPgSummary{ 0x5394d4, "RACESUMMARY_SHEET" };
constexpr ArenaString kPgTournament{ 0x5394e8, "TOURNAMENT_SHEET" };
constexpr ArenaString kPgCop{ 0x5394fc, "COP_SHEET" };
constexpr ArenaString kPgToggle{ 0x539508, "TOGGLE_SHEETS" };
constexpr ArenaString kPgPerformance{ 0x539518, "PERFORMANCE_SHEET" };
constexpr ArenaString kPgViewReplay{ 0x53952c, "viewreplay" };
constexpr ArenaString kPgSaveReplay{ 0x539538, "savereplay" };
constexpr ArenaString kPgSaveGhost{ 0x539544, "Save_Ghost" };
constexpr ArenaString kPgSaveTournament{ 0x539550, "Save_Tourny" };
constexpr ArenaString kPgSaveKnockout{ 0x53955c, "Save_KO" };
constexpr ArenaString kPgMainMenu{ 0x539564, "Main_Menu" };
constexpr ArenaString kPgQuit{ 0x539570, "Quit" };

}  // namespace

/* 0x442b60: a bonus track open from now on. */
nfs::u32 frontend::menuscreens::postgameUnlockTrack(App* app, nfs::u32 track)
{
    Arena arena(app);
    arena.setWord(2 * track + kTrackUnlocked, 1);
    arena.setWord(2 * track + kTrackNames, std::uint16_t(track + 0x66));
    return track + 0x66;
}

/* 0x44e170: a line of an award. */
void frontend::menuscreens::postgameAwardMessage(App* app, nfs::u32 id)
{
    Arena arena(app);
    constexpr nfs::u32 kLine = 0x6644a8;
    arena.setDword(kLine, fe::text(arena, id));
    openMessage(app, 1, kLine, kLongMessage);
}

/* 0x44e1a0: what the race just won opens: a bonus track or car, and the line
 * that says so, the last one won. */
void frontend::menuscreens::postgameCheckAwards(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kFirstTournamentTrack = 0x55d020;
    constexpr std::int32_t kLastTrack = 8;
    const std::int32_t lastPlayer = gameSettings(arena).playMode == 1 ? 1 : 0;
    resultsSort(app, 0, 0, 0);
    nfs::u32 message = 0;
    const auto win = [&](std::uint8_t bit) {
        gameSettings(arena).unlockedCarsByte = std::uint8_t(std::uint8_t(gameSettings(arena).unlockedCars) | bit);
    };
    nfs::u32 ours = 0, theirs = 0, second = 0;   // the ranks resultsParticipantRanks gives
    for (std::int32_t player = 0; player <= lastPlayer; ++player)
    {
        const nfs::u32 id = gameSettings(arena).localPlayer + nfs::u32(player);
        const nfs::u32 type = gameSettings(arena).raceType;
        if (type == 2)
        {
            const nfs::u32 found = resultsParticipantById(app, 0, id);
            if (found == 0)
                continue;
            const nfs::u32 track = gameSettings(arena).track;
            if (track != nfs::u32(kLastTrack) || arena.dword(found + kPartState) == 2)
                continue;
            postgameUnlockTrack(app, track);
            if (gameSettings(arena).unlockedAll == 0)
                message = 0x1b7;
            gameSettings(arena).unlockedAll = 1;
            if (gameSettings(arena).seriesVariant != 1)
                continue;
            if (!(std::uint8_t(gameSettings(arena).unlockedCars) & 1))
                message = message == 0x1b7 ? 0x1b5 : 0x1b6;
            win(1);
        }
        else if (type == 1)
        {
            const nfs::u32 found = resultsParticipantById(app, 0, id);
            if (found == 0 || arena.dword(kFirstTournamentTrack) != gameSettings(arena).track)
                continue;
            const nfs::u32 best = resultsNthSorted(app, 0, 0, 4, 1, 0, 0);
            ours = 0;
            theirs = 0;
            second = 0;
            host::resultsParticipantRanks(app, best, theirs, ours);
            host::resultsParticipantRanks(app, found, theirs, second);
            if (std::int32_t(second) < std::int32_t(ours))
                continue;
            if (!(std::uint8_t(gameSettings(arena).unlockedCars) & 4))
            {
                message = 0x1b4;
                win(4);
            }
            if (gameSettings(arena).seriesVariant != 1 || (std::uint8_t(gameSettings(arena).unlockedCars) & 2))
                continue;
            message = message == 0x1b4 ? 0x1b2 : 0x1b3;
            win(2);
        }
        else if (type == 3)
        {
            const std::int32_t track = std::int32_t(gameSettings(arena).track);
            const std::uint32_t trackBit = 1u << (std::uint32_t(track) & 31);
            const nfs::u32 fastest = resultsParticipantById(app, 1, id);
            if (fastest != 0 && (arena.byte(fastest + kPartFlags) & 0x20)
                && std::int32_t(gameSettings(arena).pursuitWinCount) <= signedDword(arena, fastest + kPartLaps))
            {
                if (track <= kLastTrack)
                    gameSettings(arena).duelsWon = std::uint16_t(std::uint16_t(gameSettings(arena).duelsWon) | trackBit);
                if (std::uint16_t(gameSettings(arena).duelsWon) == 0x1ff)
                {
                    if (!(std::uint8_t(gameSettings(arena).unlockedCars) & 8))
                        message = 0x1b8;
                    win(8);
                }
            }
            const nfs::u32 found = resultsParticipantById(app, 0, id);
            if (found == 0 || (arena.byte(found + kPartFlags) & 0x20) || arena.dword(found + kPartHuman) != 1
                || arena.dword(found + kPartState) == 4)
                continue;
            if (track <= kLastTrack)
            {
                gameSettings(arena).duelsLost = std::uint16_t(std::uint16_t(gameSettings(arena).duelsLost) | trackBit);
            }
            if (std::uint16_t(gameSettings(arena).duelsLost) == 0x1ff)
            {
                if (!(std::uint8_t(gameSettings(arena).unlockedCars) & 0x10))
                    message = 0x1b9;
                win(0x10);
            }
        }
    }
    if (message != 0)
        postgameAwardMessage(app, message);
}

/* 0x44e4c0: a network race left, by whichever way this machine has. */
void frontend::menuscreens::postgameLeaveNetwork(App* app)
{
    Arena arena(app);
    if (std::int32_t(gameSettings(arena).playMode) > 1 && arena.dword(kNetworkConnected) != 0 && arena.word(kNetworkLeaving) == 0)
    {
        if (arena.word(kNetworkHost) != 0)
        {
            netsession::barrier(app, 0x28, 0x21);
        }
        else
        {
            ea::networkClosed(app);
        }
    }
}

/* 0x44e510: "leave?" answered. */
nfs::u32 frontend::menuscreens::postgameLeaveAnswered(App* app, nfs::u32 answer, nfs::u32 closes)
{
    Arena arena(app);
    arena.setByte(closes, 0);
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
        return 0;
    }
    if (answer != fe::kDialogEnter)
        return 0;
    // port: only Yes leaves.  With neither button under the finger (the code took that for Yes, and a tap
    // beside the box ended the series) the question stays, as the pause menu's do.
    const nfs::u32 focus = fe::dialogFocus(arena);
    if (focus != 0)
    {
        arena.setByte(closes, focus == 1 ? 1 : 0);
        return 0;
    }
    arena.setByte(closes, 1);
    postgameLeaveNetwork(app);
    return 0xb;
}

/* 0x44e550: "leave?" with Yes and No. */
nfs::u32 frontend::menuscreens::postgameAskLeave(App* app, nfs::u32 lineId)
{
    Arena arena(app);
    constexpr nfs::u32 kLine = 0x6644b4, kButtons = 0x6644ac;
    arena.setDword(kLine, fe::text(arena, lineId));
    arena.setDword(kButtons, fe::text(arena, 0xf9));
    arena.setDword(kButtons + 4, fe::text(arena, 0xc6));
    fe::Question question{};
    question.lineCount = 1;
    question.lines = kLine;
    question.buttonCount = 2;
    question.buttons = kButtons;
    question.focus = 1;
    question.callback = menu::id::postgameLeaveAnswered;
    return openQuestionAnswer(arena, question);
}

/* 0x44e5b0: Main Menu's click: asked first if a series has more to race. */
nfs::u32 frontend::menuscreens::postgameMainMenuClicked(App* app)
{
    Arena arena(app);
    if (postgameRaceAgain(app) != 0)
    {
        const nfs::u32 type = gameSettings(arena).raceType;
        if (type == 1 || type == 2)
        {
            postgameAskLeave(app, type == 1 ? 0xfeu : 0xffu);
            return 2;
        }
    }
    return 0xb;
}

/* 0x44e600: the same in a network race. */
nfs::u32 frontend::menuscreens::postgameNetworkMainMenuClicked(App* app)
{
    Arena arena(app);
    if (arena.word(kNetworkHost) == 0)
    {
        if (arena.dword(kNetworkConnected) != 0 && arena.word(kNetworkLeaving) == 0)
        {
            postgameAskLeave(app, 0x101);
            return 2;
        }
        return 0xb;
    }
    if (postgameRaceAgain(app) == 0)
    {
        postgameLeaveNetwork(app);
        return 0xb;
    }
    const nfs::u32 type = gameSettings(arena).raceType;
    postgameAskLeave(app, type == 1 ? 0xfeu : type == 2 ? 0xffu : 0xfdu);
    return 2;
}

/* 0x44e6c0: why a replay of this race cannot be kept. */
nfs::u32 frontend::menuscreens::postgameCannotSaveReplay(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kLines = 0x6644b8;
    arena.setDword(kLines, fe::text(arena, 0x1cd));
    arena.setDword(kLines + 4, fe::text(arena, 0x1ce));
    openMessage(app, 2, kLines, kLongMessage);
    return 2;
}

/* 0x44e710: View Replay's click: the kept replay, the one just raced, the
 * two tables it loads over kept as they were. */
nfs::u32 frontend::menuscreens::postgameViewReplayClicked(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kCarsBytes = 0x50;
    constexpr nfs::u32 kOpponentsBytes = 0x62;
    std::array<std::uint8_t, kCarsBytes> cars;
    std::array<std::uint8_t, kOpponentsBytes> opponents;
    for (nfs::u32 i = 0; i < kCarsBytes; ++i)
        cars[i] = settingsAt<std::uint8_t>(arena.app(), SETTINGS_ADDRESS(knockout) + i);
    for (nfs::u32 i = 0; i < kOpponentsBytes; ++i)
        opponents[i] = settingsAt<std::uint8_t>(arena.app(), SETTINGS_ADDRESS(tournament) + i);
    nfs::u32 result = 2;
    // The name, the empty string (the code's byte at 0x44e150).
    const bool loaded = load::keptReplayLoaded(app, "") != 0;
    if (loaded)
        result = 7;
    else
        frontend::dialogs::messageById(app, 0x41);
    for (nfs::u32 i = 0; i < kCarsBytes; ++i)
        settingsAt<std::uint8_t>(arena.app(), SETTINGS_ADDRESS(knockout) + i) = cars[i];
    for (nfs::u32 i = 0; i < kOpponentsBytes; ++i)
        settingsAt<std::uint8_t>(arena.app(), SETTINGS_ADDRESS(tournament) + i) = opponents[i];
    return result;
}

/* 0x44e7a0: the toggle's click: the next sheet in the race's cycle. */
nfs::u32 frontend::menuscreens::postgameToggleSheets(App* app)
{
    Arena arena(app);
    const nfs::u32 shown = arena.dword(kSheetShown);
    arena.setDword(kSheetShown, arena.word(2 * shown + kSheetCycle + 2) != 0 ? shown + 1 : 0);
    return 2;
}

/* 0x44efd0, postgame as it opens. */
nfs::u32 frontend::menuscreens::postgameOnEnter(App* app, nfs::u32 menu)
{
    Arena arena(app);
    if (postgameFinishers(app) == 0)
        postgameCheckAwards(app);
    if (Item speech = itemByCodelink(arena, menu, kPgSpeech))
        itemAt<menu::Item>(app, speech.address()).onDraw = menu::id::awardsSpeakDraw;
    if (Item trackAndLaps = itemByCodelink(arena, menu, kPgTrackAndLaps))
    {
        const nfs::u32 trackName = fe::text(arena, nfs::u32(std::int32_t(kTrackNameIds[gameSettings(arena).track])));
        const nfs::u32 lapsWord = fe::text(arena, 5);
        crt::sprintf(arena.app(), kTrackLine, kPgTrackFormat.address, arena::Words{gameSettings(arena).laps, lapsWord, trackName});
        trackAndLaps.setText(kTrackLine);
    }
    const nfs::u32 records = itemByCodelink(arena, menu, kPgRecords).address();
    arena.setDword(kSheetRecords, records);
    const nfs::u32 summary = itemByCodelink(arena, menu, kPgSummary).address();
    arena.setDword(kSheetSummary, summary);
    const nfs::u32 tournament = itemByCodelink(arena, menu, kPgTournament).address();
    arena.setDword(kSheetTournament, tournament);
    const nfs::u32 cop = itemByCodelink(arena, menu, kPgCop).address();
    arena.setDword(kSheetCop, cop);
    const nfs::u32 toggle = itemByCodelink(arena, menu, kPgToggle).address();
    arena.setDword(kSheetToggle, toggle);
    const nfs::u32 performance = itemByCodelink(arena, menu, kPgPerformance).address();
    arena.setDword(kSheetPerformance, performance);
    if (summary == 0 || toggle == 0 || records == 0 || tournament == 0 || cop == 0 || performance == 0)
        return 0;

    itemAt<menu::ButtonItem>(app, toggle).onClick = menu::id::postgameToggleSheets;
    hideSheet<SideBySideItem>(app, performance);
    hideSheet<RecordsSheetItem>(app, records);
    hideSheet<ResultsItem>(app, summary);
    hideSheet<StandingsItem>(app, tournament);
    hideSheet<StandingsItem>(app, cop);

    const nfs::u32 type = gameSettings(arena).raceType;
    if (type == 1)
    {
        ea::moveMemory(app, kSheetCycle, kCycleTournament, 0x20);
        arena.setDword(kSheetShown, 3);
    }
    else if (type == 3 && resultsNth(app, 1, 0, 1, 0) != 0)
    {
        ea::moveMemory(app, kSheetCycle, kCycleDuel, 0x20);
        const nfs::u32 local = gameSettings(arena).localPlayer;
        arena.setDword(kSheetShown, resultsParticipantById(app, 1, local) != 0 ? 3 : 2);
    }
    else
    {
        ea::moveMemory(app, kSheetCycle, kCyclePlain, 0x20);
        arena.setDword(kSheetShown, 2);
    }

    const std::int32_t players = std::int32_t(gameSettings(arena).playMode);
    if (Item viewReplay = itemByCodelink(arena, menu, kPgViewReplay))
    {
        // port: nor an older race's replay as this one's, below too, when this one's could not be saved
        if (players > 1 || gameSettings(arena).lastTickRaced == 0 || load::replayNotSaved())
            viewReplay.setDisabled(true);
        else
            viewReplay.setOnClick(menu::id::postgameViewReplayClicked);
    }
    if (Item saveReplay = itemByCodelink(arena, menu, kPgSaveReplay))
    {
        if (gameSettings(arena).lastTickRaced == 0 || load::replayNotSaved())
            saveReplay.setDisabled(true);
        else if (postgameReplayExcluded(app) != 0)
            saveReplay.setOnClick(menu::id::postgameCannotSaveReplay);
        else if (players > 1 && gameSettings(arena).networkGame != 0)
            saveReplay.setDisabled(true);
        else
            saveReplay.setOnClick(menu::id::postgameSaveReplayClicked);
    }
    if (Item raceNow = itemByCodelink(arena, menu, kPgRaceNow))
    {
        if (postgameRaceAgain(app) == 0)
            raceNow.setDisabled(true);
        raceNow.setText(fe::text(arena, 0xf2));
        if (gameSettings(arena).raceType == 2 || gameSettings(arena).raceType == 1)
            raceNow.setText(fe::text(arena, 0xf1));
    }
    if (Item saveGhost = itemByCodelink(arena, menu, kPgSaveGhost))
    {
        const nfs::u32 fastest = resultsParticipantById(app, 1, gameSettings(arena).localPlayer);
        const nfs::u32 raceType = gameSettings(arena).raceType;
        if (gameSettings(arena).lastTickRaced != 0 && gameSettings(arena).playMode == 0 && raceType != 1 && raceType != 2 && fastest == 0
            && !frontend::gamesession::ghostNotSaved())
        {
            saveGhost.setOnClick(menu::id::postgameSaveGhostClicked);
            saveGhost.setDisabled(false);
        }
        else
        {
            saveGhost.setDisabled(true);
        }
    }
    if (Item saveTournament = itemByCodelink(arena, menu, kPgSaveTournament))
    {
        if (gameSettings(arena).raceType == 1 && players <= 1)
        {
            saveTournament.setOnClick(menu::id::postgameSaveTournamentClicked);
            showAgain(arena, saveTournament.address());
            if (postgameRaceAgain(app) == 0)
                saveTournament.setDisabled(true);
        }
        else
        {
            greyAndHide(arena, saveTournament.address());
        }
    }
    if (Item saveKnockout = itemByCodelink(arena, menu, kPgSaveKnockout))
    {
        if (gameSettings(arena).raceType == 2 && players <= 1)
        {
            saveKnockout.setOnClick(menu::id::postgameSaveKnockoutClicked);
            showAgain(arena, saveKnockout.address());
            if (postgameRaceAgain(app) == 0)
                saveKnockout.setDisabled(true);
        }
        else
        {
            greyAndHide(arena, saveKnockout.address());
        }
    }
    if (Item mainMenu = itemByCodelink(arena, menu, kPgMainMenu))
    {
        mainMenu.setOnClick(players > 1 ? menu::id::postgameNetworkMainMenuClicked : menu::id::postgameMainMenuClicked);
        mainMenu.setText(fe::text(arena, players > 1 && arena.word(kNetworkHost) == 0 ? 0x1a9 : 0x105));
    }
    if (Item quit = itemByCodelink(arena, menu, kPgQuit))
        quit.setOnClick(menu::id::postgameQuitClicked);
    const nfs::u32 current = port::loop::currentMenuOf(app);
    if (Item item = itemByCodelink(arena, current, kPgSummary))
        showAgain(arena, item.address());
    const nfs::u32 language = gameSettings(arena).language;
    if (language == 1 || language == 5)
    {
        RecordsSheetItem& recordsSheet = itemAt<RecordsSheetItem>(app, arena.dword(kSheetRecords));
        recordsSheet.columnWidths[3] = 0x48;
        recordsSheet.columnWidths[4] = 0x59;
        recordsSheet.columnWidths[5] = 0x2a;
        StandingsItem& copSheet = itemAt<StandingsItem>(app, arena.dword(kSheetCop));
        copSheet.widths[0] = 0xa0;
        copSheet.widths[1] = 0x8c;
    }
    return 0;
}

/* 0x44eda0, postgame on every pass: the network's end told; the sheet shown
 * coming up, the others hiding. */
nfs::u32 frontend::menuscreens::postgameOnFrame(App* app, nfs::u32 menu)
{
    Arena arena(app);
    constexpr nfs::u32 kLine = 0x6644c0;
    port::descriptionServed(app);
    if (std::int32_t(gameSettings(arena).playMode) > 1 && arena.word(kNetworkLeaving) != 0 && arena.dword(kNetworkConnected) != 0)
    {
        arena.setDword(kLine, fe::text(arena, 0x114));
        openMessage(app, 1, kLine, kShortMessage);
                arena.setWord(kNetworkLost, 0);
        ea::networkClosed(app);
    }
    if (std::int32_t(gameSettings(arena).playMode) > 1 && arena.dword(kNetworkConnected) == 0)
        if (Item raceNow = itemByCodelink(arena, menu, kPgRaceNow))
            raceNow.setDisabled(true);
    for (const nfs::u32 slot : { kSheetSummary, kSheetToggle, kSheetRecords, kSheetTournament, kSheetCop, kSheetPerformance })
        if (arena.dword(slot) == 0)
            return 0;
    sheetHiding<SideBySideItem>(app, arena.dword(kSheetPerformance));
    sheetHiding<RecordsSheetItem>(app, arena.dword(kSheetRecords));
    sheetHiding<ResultsItem>(app, arena.dword(kSheetSummary));
    sheetHiding<StandingsItem>(app, arena.dword(kSheetTournament));
    sheetHiding<StandingsItem>(app, arena.dword(kSheetCop));
    for (const nfs::u32 slot : { kSheetRecords, kSheetPerformance, kSheetSummary, kSheetTournament, kSheetCop })
        Item(arena, arena.dword(slot)).setDisabled(true);
    switch (arena.dword(kSheetShown))
    {
    case 0:
        bringSheetUp<SideBySideItem>(arena, arena.dword(kSheetPerformance));
        break;
    case 1:
        bringSheetUp<RecordsSheetItem>(arena, arena.dword(kSheetRecords));
        break;
    case 2:
        bringSheetUp<ResultsItem>(arena, arena.dword(kSheetSummary));
        break;
    case 3:
        if (gameSettings(arena).raceType == 1)
            bringSheetUp<StandingsItem>(arena, arena.dword(kSheetTournament));
        else if (gameSettings(arena).raceType == 3)
            bringSheetUp<StandingsItem>(arena, arena.dword(kSheetCop));
        break;
    default:
        break;
    }
    return 0;
}

/* 0x4cef80: whether anybody finished the race, as the developer's flag lets it. */
nfs::u32 frontend::menuscreens::postgameFinishers(App* app)
{
    Arena arena(app);
    const nfs::u32 finisher = resultsNthSorted(app, 0, 0, 0, 0, 0x10, 1);
    if (arena.byte(kDeveloperFlags) & kNoFinishers)
        return 0;
    return finisher != 0 ? 1 : 0;
}

/* 0x4cf000: how many are still in. */
nfs::u32 frontend::menuscreens::postgameFinishersCount(App* app)
{
    Arena arena(app);
    std::int32_t i = 0;
    while (i < signedDword(arena, kGroupCounts)
           && resultsNthSorted(app, 0, nfs::u32(i), 0, 0, 0x28, 2) != 0)
        ++i;
    return nfs::u32(i);
}

/* 0x4cf040: whether a machine in the network race cannot keep a replay. */
nfs::u32 frontend::menuscreens::postgameReplayExcluded(App* app)
{
    Arena arena(app);
    if (std::int32_t(gameSettings(arena).playMode) > 1)
        for (std::int32_t i = 0; i < std::int32_t(gameSettings(arena).entryCount); ++i)
            if (gameSettings(arena).entryAt(nfs::u32(i) * 0x6c).flag68 != 0)
                return 1;
    return 0;
}

/* 0x4cf090: whether a series goes on with another race. */
nfs::u32 frontend::menuscreens::postgameRaceAgain(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kLastTournamentTrack = 0x55d020;
    bool again = true;
    const nfs::u32 type = gameSettings(arena).raceType;
    if (type == 1 || type == 2)
    {
        const bool lastTrack = type == 2 ? std::int32_t(gameSettings(arena).knockout.tracks[6]) == std::int32_t(gameSettings(arena).track)
                                         : arena.dword(kLastTournamentTrack) == gameSettings(arena).track;
        if (lastTrack)
            again = false;
        if (postgameFinishersCount(app) == 0 || postgameFinishers(app) != 0)
            again = false;
    }
    if (std::int32_t(gameSettings(arena).playMode) > 1 && (arena.dword(kNetworkConnected) == 0 || arena.word(kNetworkLeaving) != 0))
        again = false;
    return again ? 1 : 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * loadsave
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kReplayList = 0x5591c0;        // the list's item
constexpr nfs::u32 kDeleteButton = 0x5591c4;
constexpr nfs::u32 kLoadButton = 0x5591c8;
constexpr nfs::u32 kShownKind = 0x5591bc;         // 0 replays, 1 ghosts, 2 tournaments, 3 knockouts
constexpr nfs::u32 kDescription = 0x558d0c;       // ten lines of 0x78
constexpr nfs::u32 kDescriptionBytes = 0x4b0;
constexpr nfs::u32 kDescriptionLine2 = 0x558d84;
constexpr nfs::u32 kDescriptionLine3 = 0x558dfc;
constexpr nfs::u32 kDescriptionLine4 = 0x558e74;
constexpr nfs::u32 kKeptFolder = 0x7a2f34;
constexpr nfs::u32 kDeleteName = 0x6610a0;

constexpr ArenaString kExtReplay{ 0x538c14, "rp3" };
constexpr ArenaString kExtTournament{ 0x538c10, "trn" };
constexpr ArenaString kExtKnockout{ 0x538c18, "kot" };
constexpr ArenaString kExtGhost{ 0x538bec, "gst" };
constexpr ArenaString kKeptNameFormat{ 0x538c1c, "%s%s." };
constexpr ArenaString kBoxTitleFormat{ 0x538c24, "%s..." };
constexpr ArenaString kPlain{ 0x538bc0, "%s" };
constexpr ArenaString kLapsFormat{ 0x538bc4, "%d %s" };
constexpr ArenaString kTwoFormat{ 0x538bcc, "%s, %s" };
constexpr ArenaString kRaceFormat{ 0x538bd4, "%s %d" };
constexpr ArenaString kLsBox{ 0x538c2c, "DESCRIPTION_BOX" };
constexpr ArenaString kLsReplays{ 0x538c3c, "replays" };
constexpr ArenaString kLsDelete{ 0x538c44, "DELETE_FILE" };
constexpr ArenaString kLsLoadNow{ 0x538c50, "loadnow" };
constexpr ArenaString kLsShowTournaments{ 0x538c58, "SHOW_TOURNAMENTS" };
constexpr ArenaString kLsShowKnockouts{ 0x538c6c, "SHOW_KNOCKOUTS" };
constexpr ArenaString kLsShowGhosts{ 0x538c7c, "SHOW_GHOSTS" };
constexpr ArenaString kLsShowReplays{ 0x538c88, "SHOW_REPLAYS" };

/* The list's (a select list, menu::SelectItem): its lines' count, the one chosen; the name it has
 * selected (its lines 8 bytes each, a name first). */
std::int32_t listCount(const Arena& arena, nfs::u32 list)
{
    return std::int32_t(port::record<menu::SelectItem>(arena.app(), list).count);
}

std::int32_t listChosen(const Arena& arena, nfs::u32 list)
{
    return std::int32_t(port::record<menu::SelectItem>(arena.app(), list).chosen);
}

nfs::u32 selectedName(const Arena& arena, nfs::u32 list)
{
    const menu::SelectItem& select = port::record<menu::SelectItem>(arena.app(), list);
    return arena.dword(select.texts + 8 * select.chosen);
}

/* A file's extension after its path. */
void appendExtension(Arena& arena, nfs::u32 path, const ArenaString& extension)
{
    arena.copyString(path + arena.length(path), extension.address);
}

/* The same after a host path. */
void appendExtension(nfs::App* app, std::string& path, const ArenaString& extension)
{
    path += arena::text(app, extension.address);
}

/* The screen's kinds of file. */
const ArenaString& extensionOf(nfs::u32 kind)
{
    static constexpr ArenaString kExtensions[] = { kExtReplay, kExtGhost, kExtTournament, kExtKnockout };
    return kExtensions[kind];
}

/* A kept file's player's car, among its cars. */
nfs::u32 playerCarOf(const Arena& arena, nfs::u32 file)
{
    return arena.dword(file + arena.dword(file + 0x19b4) * 0x6c + 0x1a00);
}

}  // namespace

/* 0x4461d0: a kept knockout's description. */
void frontend::menuscreens::loadSaveKnockoutInfo(App* app, const char* path)
{
    Arena arena(app);
    if (!ea::host::fileThere(app, path))
        return;
    const nfs::u32 file = ea::host::loadQuietly(app, path, 0x10);
    if (file == 0)
        return;
    const std::int32_t round = signedWord(arena, file + 0x187c);
    const std::int32_t track = signedWord(arena, file + 2 * nfs::u32(round) + 0x18be);
    if (track <= 8 && track >= 0 && raceloading::savedResolvePlayers(app, file) != 0
        && raceloading::savedResolveEntries(app, file) != 0)
    {
        const nfs::u32 level = arena.dword(file + 0x1930) == 0 ? 0x190 : 0x191;
        const nfs::u32 car = playerCarOf(arena, file);
        const nfs::u32 kind = fe::text(arena, 0xd7);
        const nfs::u32 levelName = fe::text(arena, level);
        crt::sprintf(arena.app(), kDescription, kTwoFormat.address, arena::Words{levelName, kind});
        const nfs::u32 trackName = fe::text(arena, nfs::u32(track + 0x66));
        crt::sprintf(arena.app(), kDescriptionLine2, kPlain.address, arena::Words{trackName});
        const nfs::u32 carName = load::nameOf(app, car);
        crt::sprintf(arena.app(), kDescriptionLine3, kPlain.address, arena::Words{carName});
    }
    ea::purgeBlock(app, file);
}

/* 0x4462e0: a kept tournament's description. */
void frontend::menuscreens::loadSaveTournamentInfo(App* app, const char* path)
{
    Arena arena(app);
    constexpr nfs::u32 kTournamentTracks = 0x55d004;
    if (!ea::host::fileThere(app, path))
        return;
    const nfs::u32 file = ea::host::loadQuietly(app, path, 0x10);
    if (file == 0)
        return;
    const std::int32_t round = signedWord(arena, file + 0x18cc);
    const std::int32_t track = signedDword(arena, 4 * nfs::u32(round) + kTournamentTracks);
    if (track < 8 && track >= 0 && raceloading::savedResolvePlayers(app, file) != 0
        && raceloading::savedResolveEntries(app, file) != 0)
    {
        const nfs::u32 level = arena.dword(file + 0x1930) == 0 ? 0x190 : 0x191;
        const nfs::u32 car = playerCarOf(arena, file);
        const nfs::u32 kind = fe::text(arena, 0xd6);
        const nfs::u32 levelName = fe::text(arena, level);
        crt::sprintf(arena.app(), kDescription, kTwoFormat.address, arena::Words{levelName, kind});
        const nfs::u32 trackName = fe::text(arena, nfs::u32(track + 0x66));
        crt::sprintf(arena.app(), kDescriptionLine2, kPlain.address, arena::Words{trackName});
        const nfs::u32 carName = load::nameOf(app, car);
        crt::sprintf(arena.app(), kDescriptionLine3, kPlain.address, arena::Words{carName});
        const nfs::u32 points = nfs::u32(signedWord(arena, file + 0x190e));
        const nfs::u32 pointsWord = fe::text(arena, 0xf0);
        crt::sprintf(arena.app(), kDescriptionLine4, kRaceFormat.address, arena::Words{pointsWord, points});
    }
    ea::purgeBlock(app, file);
}

/* 0x446420: a kept ghost's description. */
void frontend::menuscreens::loadSaveGhostInfo(App* app, const char* path)
{
    Arena arena(app);
    if (!ea::host::fileThere(app, path))
        return;
    const nfs::u32 file = ea::host::loadQuietly(app, path, 0x10);
    if (file == 0)
        return;
    const std::int32_t track = signedDword(arena, file + 0x196c);
    if (track <= 8 && track >= 0 && raceloading::savedResolvePlayers(app, file) != 0
        && raceloading::savedResolveEntries(app, file) != 0)
    {
        const nfs::u32 car = playerCarOf(arena, file);
        const nfs::u32 trackName = fe::text(arena, nfs::u32(track + 0x66));
        crt::sprintf(arena.app(), kDescription, kPlain.address, arena::Words{trackName});
        const nfs::u32 lapsWord = fe::text(arena, 5);
        crt::sprintf(arena.app(), kDescriptionLine2, kLapsFormat.address, arena::Words{arena.dword(file + 0x1974), lapsWord});
        const nfs::u32 carName = load::nameOf(app, car);
        crt::sprintf(arena.app(), kDescriptionLine3, kPlain.address, arena::Words{carName});
    }
    ea::purgeBlock(app, file);
}

namespace
{

/* What a file loaded over the race's setup must not touch: the player's
 * preferences and the two players' controller ids. */
struct KeptSettings
{
    std::array<nfs::u32, 0x5db> preferences;
    std::array<nfs::u32, 3> first, second;

    void keep(const Arena& arena)
    {
        for (nfs::u32 i = 0; i < preferences.size(); ++i)
            preferences[i] = settingsAt<nfs::u32>(arena.app(), SETTINGS_ADDRESS(language) + 4 * i);
        for (nfs::u32 i = 0; i < 3; ++i)
        {
            first[i] = gameSettings(arena).players[0].digital[i];
            second[i] = gameSettings(arena).players[1].digital[i];
        }
    }

    void putBack(Arena& arena) const
    {
        for (nfs::u32 i = 0; i < preferences.size(); ++i)
            settingsAt<nfs::u32>(arena.app(), SETTINGS_ADDRESS(language) + 4 * i) = preferences[i];
        for (nfs::u32 i = 0; i < 3; ++i)
        {
            gameSettings(arena).players[0].digital[i] = first[i];
            gameSettings(arena).players[1].digital[i] = second[i];
        }
    }
};

/* 0x4465e0 and 0x446800, the same code: a kept tournament or knockout
 * loaded: the whole race's setup taken from it. */
nfs::u32 loadKeptSeriesBody(nfs::App* app, Arena& arena, const char* path)
{
    constexpr nfs::u32 kRaceSetupBytes = 0x20f0;
    KeptSettings kept;
    kept.keep(arena);
    if (!ea::host::fileThere(app, path))
        return 0;
    const nfs::u32 file = ea::host::loadQuietly(app, path, 0x10);
    if (file == 0)
        return 0;
    nfs::u32 loaded = 0;
    if (frontend::raceloading::savedResolvePlayers(app, file) != 0)
    {
        ea::moveMemory(app, SETTINGS_ADDRESS(fileSize), file, kRaceSetupBytes);
        kept.putBack(arena);
        loaded = 1;
    }
    ea::purgeBlock(app, file);
    return loaded;
}

}  // namespace

/* 0x4465e0: a kept knockout loaded. */
nfs::u32 frontend::menuscreens::loadSaveLoadKnockout(App* app, const char* path)
{
    Arena arena(app);
    return loadKeptSeriesBody(app, arena, path);
}

/* 0x446800: a kept tournament loaded. */
nfs::u32 frontend::menuscreens::loadSaveLoadTournament(App* app, const char* path)
{
    Arena arena(app);
    return loadKeptSeriesBody(app, arena, path);
}

/* 0x4466a0: a kept ghost loaded, and the track's record's holder looked up. */
nfs::u32 frontend::menuscreens::loadSaveLoadGhost(App* app, const char* path)
{
    Arena arena(app);
    KeptSettings kept;
    kept.keep(arena);
    load::configSaved(app);
    const nfs::u32 loaded = gamesession::loadGhost(app, path);
    if (loaded == 0)
        return loaded;
    kept.putBack(arena);
    const nfs::u32 holder = recordsHolder(app, nfs::u32(std::int32_t(std::int16_t(gameSettings(arena).track))));
    const nfs::u32 widened = nfs::u32(std::int32_t(std::int16_t(holder)));
    gameSettings(arena).recordsHolder = widened;
    gameSettings(arena).recordsHolderKept = widened;
    return 1;
}

namespace
{

/* 0x446ad0, 0x446b10, 0x446b60 and 0x446ba0: a Show button: the list
 * made of that kind of file. */
nfs::u32 showKind(nfs::App* app, Arena& arena, const ArenaString& extension,
                    nfs::u32 kind)
{
    const nfs::u32 list = arena.dword(kReplayList);
    if (list == 0)
        return 0;
    load::replaysListed(app, list, extension.address);
    const nfs::u32 again = arena.dword(kReplayList);
    arena.setDword(kShownKind, kind);
    frontend::menuscreens::loadSaveSelectionMoved(app, again, nfs::u32(listChosen(arena, again)));
    return 2;
}

}  // namespace

/* 0x446ad0: the kept tournaments shown. */
nfs::u32 frontend::menuscreens::loadSaveShowTournaments(App* app)
{
    Arena arena(app);
    return showKind(app, arena, kExtTournament, 2);
}

/* 0x446b10: the kept knockouts shown. */
nfs::u32 frontend::menuscreens::loadSaveShowKnockouts(App* app)
{
    Arena arena(app);
    return showKind(app, arena, kExtKnockout, 3);
}

/* 0x446b60: the kept replays shown. */
nfs::u32 frontend::menuscreens::loadSaveShowReplays(App* app)
{
    Arena arena(app);
    return showKind(app, arena, kExtReplay, 0);
}

/* 0x446ba0: the kept ghosts shown. */
nfs::u32 frontend::menuscreens::loadSaveShowGhosts(App* app)
{
    Arena arena(app);
    return showKind(app, arena, kExtGhost, 1);
}

/* 0x446bf0: the file cannot be loaded. */
nfs::u32 frontend::menuscreens::loadSaveLoadFailed(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kLines = 0x6611a0;
    arena.setDword(kLines, fe::text(arena, 0x41));
    arena.setDword(kLines + 4, fe::text(arena, 0x1c7));
    return openMessage(app, 2, kLines, kLongMessage);
}

/* 0x446c50: Load Now's click: what the list has selected, loaded.  The race
 * just over (a line 0x143 in the list) has no file: its path empty.  The path
 * made on the host. */
nfs::u32 frontend::menuscreens::loadSaveLoadNow(App* app)
{
    Arena arena(app);
    const nfs::u32 list = arena.dword(kReplayList);
    if (list == 0)
        return 0;
    const std::int32_t selected = listChosen(arena, list);
    if (selected >= listCount(arena, list))
        return 2;
    if (selected < 0)
        return 0;
    std::string path = formatted(app, kKeptNameFormat.address, arena::Words{kKeptFolder, selectedName(arena, list)});
    const nfs::u32 kind = arena.dword(kShownKind);
    if (kind > 3)
        return 2;
    nfs::u32 success = 6;
    if (kind == 0)
    {
        const nfs::u32 keptName = fe::text(arena, 0x143);
        if (crt::strcmp(arena.app(), selectedName(arena, arena.dword(kReplayList)), keptName) == 0)
            path.clear();
        else if (!path.empty())
            appendExtension(app, path, kExtReplay);
        success = 7;
    }
    else
    {
        if (!path.empty())
            appendExtension(app, path, extensionOf(kind));
    }
    // The kind's loader: the kept replay's the game's, the others this file's.
    nfs::u32 loaded;
    if (kind == 0)
        loaded = load::keptReplayLoaded(app, path.c_str());
    else if (kind == 2)
        loaded = loadSaveLoadTournament(app, path.c_str());
    else if (kind == 3)
        loaded = loadSaveLoadKnockout(app, path.c_str());
    else
        loaded = loadSaveLoadGhost(app, path.c_str());
    if (loaded != 0)
        return success;
    loadSaveLoadFailed(app);
    return 2;
}

/* 0x446ea0: the file selected deleted, the list made anew. */
void frontend::menuscreens::loadSaveDeleteSelected(App* app)
{
    Arena arena(app);
    const nfs::u32 list = arena.dword(kReplayList);
    if (listChosen(arena, list) >= listCount(arena, list))
    {
        arena.setByte(kDeleteName, 0);
        return;
    }
    crt::sprintf(arena.app(), kDeleteName, kKeptNameFormat.address, arena::Words{kKeptFolder, selectedName(arena, list)});
    const nfs::u32 kind = arena.dword(kShownKind);
    if (kind <= 3)
    {
        const ArenaString& extension = extensionOf(kind);
        appendExtension(arena, kDeleteName, extension);
        crt::unlink(app, kDeleteName);
        load::replaysListed(app, arena.dword(kReplayList), extension.address);
    }
    const nfs::u32 again = arena.dword(kReplayList);
    loadSaveSelectionMoved(app, again, nfs::u32(listChosen(arena, again)));
}

/* 0x446ff0: "delete?" answered. */
nfs::u32 frontend::menuscreens::loadSaveDeleteAnswered(App* app, nfs::u32 answer, nfs::u32 closes)
{
    Arena arena(app);
    const nfs::u32 focus = fe::dialogFocus(arena);
    arena.setByte(closes, 0);
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
    }
    else if (answer == fe::kDialogEnter && focus <= 1)
    {
        if (focus == 0)
            loadSaveDeleteSelected(app);
        arena.setByte(closes, 1);
    }
    return 0;
}

/* 0x447030: Delete's click: asked first, naming the file. */
nfs::u32 frontend::menuscreens::loadSaveDeleteClicked(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kLines = 0x6611a8, kButtons = 0x6611b0;
    const nfs::u32 list = arena.dword(kReplayList);
    if (listChosen(arena, list) >= listCount(arena, list))
    {
        arena.setByte(kDeleteName, 0);
        return 2;
    }
    arena.copyString(kDeleteName, selectedName(arena, list));
    arena.setDword(kLines, fe::text(arena, 0x144));
    arena.setDword(kLines + 4, kDeleteName);
    arena.setDword(kButtons, fe::text(arena, 0xc4));
    arena.setDword(kButtons + 4, fe::text(arena, 0xc5));
    fe::Question question{};
    question.lineCount = 2;
    question.lines = kLines;
    question.buttonCount = 2;
    question.buttons = kButtons;
    question.focus = 1;
    question.callback = menu::id::loadSaveDeleteAnswered;
    fe::openQuestion(arena, question);
    return 2;
}

/* 0x4470e0: the description's box drawn: its title and its lines, those it
 * has.  The title made on the host. */
void frontend::menuscreens::loadSaveDrawDescription(App* app, nfs::u32 item)
{
    Arena arena(app);
    const menu::Item& box = itemAt<menu::Item>(app, item);
    const std::int32_t itemX = box.x;
    const std::int32_t itemY = box.y;
    const nfs::u32 heading = fe::text(arena, 0x1e0);
    const std::string title = formatted(app, kBoxTitleFormat.address, arena::Words{heading});
    // A line of the menus' text (port_text.cpp's).
    const auto draw = [&](const char* text, std::int32_t x, std::int32_t y, nfs::u32 colour) {
        port::text::host::menuTextDrawn(app, text, x, y, 0x12u, 3, colour);
    };
    draw(title.c_str(), itemX + 10, itemY, 0xff5abeff);
    for (nfs::u32 line = 0; line < 10; ++line)
    {
        const nfs::u32 offset = line * 0x78;
        if (arena.byte(kDescription + offset) != 0)
            draw(arena::text(app, kDescription + offset), itemX + 20, itemY + 0x19 + 0x14 * std::int32_t(line), 0xff649dfd);
    }
}

/* 0x4471a0, the list's selection moved: the description of the one selected,
 * a kept file's own read from it.  The path made on the host. */
void frontend::menuscreens::loadSaveSelectionMoved(App* app, u32 /*list*/, u32 /*selected*/)
{
    Arena arena(app);
    ea::clearBytes(app, kDescription, kDescriptionBytes);
    const nfs::u32 list = arena.dword(kReplayList);
    if (list == 0)
        return;
    const std::int32_t selected = listChosen(arena, list);
    if (selected >= listCount(arena, list) || selected < 0)
        return;
    std::string path = formatted(app, kKeptNameFormat.address, arena::Words{kKeptFolder, selectedName(arena, list)});
    const nfs::u32 kind = arena.dword(kShownKind);
    if (kind > 3)
        return;
    if (kind == 0)
    {
        const nfs::u32 keptName = fe::text(arena, 0x143);
        if (crt::strcmp(arena.app(), selectedName(arena, arena.dword(kReplayList)), keptName) == 0)
            path.clear();
        else if (!path.empty())
            appendExtension(app, path, kExtReplay);
        load::replayInfoShown(app, path.c_str());
        return;
    }
    if (!path.empty())
        appendExtension(app, path, extensionOf(kind));
    if (kind == 2)
        loadSaveTournamentInfo(app, path.c_str());
    else if (kind == 3)
        loadSaveKnockoutInfo(app, path.c_str());
    else
        loadSaveGhostInfo(app, path.c_str());
}

/* 0x447470, loadsave as it opens: the replays listed first. */
nfs::u32 frontend::menuscreens::loadSaveOnEnter(App* app, nfs::u32 menu)
{
    Arena arena(app);
    arena.setDword(kReplayList, 0);
    ea::clearBytes(arena.app(), kDescription, kDescriptionBytes);
    if (Item box = itemByCodelink(arena, menu, kLsBox))
        itemAt<menu::RectItem>(app, box.address()).over = menu::id::loadSaveDescriptionOver;
    if (Item list = itemByCodelink(arena, menu, kLsReplays))
    {
        arena.setDword(kReplayList, list.address());
        itemAt<menu::SelectItem>(app, list.address()).told = menu::id::loadSaveSelectionTold;
    }
    Item erase = itemByCodelink(arena, menu, kLsDelete);
    arena.setDword(kDeleteButton, erase.address());
    if (erase)
        erase.setOnClick(menu::id::loadSaveDeleteClicked);
    Item load = itemByCodelink(arena, menu, kLsLoadNow);
    arena.setDword(kLoadButton, load.address());
    if (load)
        load.setOnClick(menu::id::loadSaveLoadNow);
    if (Item show = itemByCodelink(arena, menu, kLsShowTournaments))
        show.setOnClick(menu::id::loadSaveShowTournaments);
    if (Item show = itemByCodelink(arena, menu, kLsShowKnockouts))
        show.setOnClick(menu::id::loadSaveShowKnockouts);
    if (Item show = itemByCodelink(arena, menu, kLsShowGhosts))
        show.setOnClick(menu::id::loadSaveShowGhosts);
    if (Item show = itemByCodelink(arena, menu, kLsShowReplays))
        show.setOnClick(menu::id::loadSaveShowReplays);
    if (const nfs::u32 list = arena.dword(kReplayList))
    {
        load::replaysListed(app, list, kExtReplay.address);
    }
    const nfs::u32 list = arena.dword(kReplayList);
    arena.setDword(kShownKind, 0);
    loadSaveSelectionMoved(app, list, nfs::u32(listChosen(arena, list)));
    return 0;
}

/* 0x447370, loadsave on every pass: the box and the buttons as the list has
 * it, and the list's title. */
nfs::u32 frontend::menuscreens::loadSaveOnFrame(App* app, nfs::u32 menu)
{
    Arena arena(app);
    if (Item box = itemByCodelink(arena, menu, kLsBox))
        box.setHidden(arena.byte(kDescription) == 0);
    const auto nothingSelected = [&](nfs::u32 list) {
        const std::int32_t count = listCount(arena, list);
        return count == 0 || count <= listChosen(arena, list);
    };
    if (const nfs::u32 erase = arena.dword(kDeleteButton))
    {
        Item(arena, erase).setDisabled(false);
        bool close = nothingSelected(arena.dword(kReplayList));
        if (!close && arena.dword(kShownKind) == 0)
        {
            // The race just over has a line in the list, and no file.
            const nfs::u32 keptName = fe::text(arena, 0x143);
            const nfs::u32 name = selectedName(arena, arena.dword(kReplayList));
            close = crt::strcmp(arena.app(), name, keptName) == 0;
        }
        if (close)
            Item(arena, arena.dword(kDeleteButton)).setDisabled(true);
    }
    if (const nfs::u32 load = arena.dword(kLoadButton))
        Item(arena, load).setDisabled(nothingSelected(arena.dword(kReplayList)));
    static constexpr std::uint32_t kTitles[] = { 0x13f, 0x140, 0x141, 0x142 };
    const nfs::u32 kind = arena.dword(kShownKind);
    if (kind <= 3)
    {
        const nfs::u32 title = fe::text(arena, kTitles[kind]);
        itemAt<menu::SelectItem>(app, arena.dword(kReplayList)).text = title;
    }
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * credits
 * ------------------------------------------------------------------------- */

// The pages: 16 bytes each, a kind (0 and 1 a person's page with the picture
// and its signature, 2 and 3 lines of text, 4 a picture), its first line,
// its last line and the picture's name.
constexpr nfs::u32 kPages = 0x555758;
constexpr nfs::u32 kPageFirstLine = 0x55575c;
constexpr nfs::u32 kPageLastLine = 0x555760;
constexpr nfs::u32 kPagePicture = 0x555764;
constexpr nfs::u32 kCreditsArt = 0x555754;        // the pictures' file
constexpr nfs::u32 kCreditsPage = 0x555c28;       // the page asked for
constexpr nfs::u32 kCreditsX = 0x555c2c;
constexpr nfs::u32 kCreditsSpeed = 0x555c30;
constexpr nfs::u32 kCreditsShown = 0x555c34;      // the page drawn
constexpr nfs::u32 kCreditsCanvas = 0x555c38;
constexpr nfs::u32 kCreditsFont = 0x555c3c;
constexpr nfs::u32 kCreditsItalics = 0x555c40;
constexpr nfs::u32 kCreditsHeld = 0x555c44;       // passes the button has been down
constexpr nfs::u32 kCreditsState = 0x5f40c0;
// The states: sliding in, from the right or the left; sliding out, to the left
// or the right; still.
constexpr std::uint32_t kInFromRight = 0, kInFromLeft = 1, kOutToLeft = 2, kOutToRight = 3, kStill = 4;
constexpr std::int32_t kSlideStart = 0x280;
constexpr std::int32_t kSlideFar = 0x3c0;
constexpr std::int32_t kSpeedStart = 0x3f;
constexpr std::int32_t kSpeedMost = 0x3c;
constexpr nfs::u32 kBonusCarLine = 0x46a;         // a page only for those with the bonus car

// The drawing library (native_frontend_eadisplay/ealibrary's cores): a canvas opened, what is drawn goes to it.
constexpr std::int32_t kCanvasWidth = 0x260, kCanvasHeight = 0x140;
constexpr nfs::u32 kColourWhite = 0xffffff, kColourHeading = 0xffe440, kColourName = 0xffdf40;
constexpr nfs::u32 kDisplayDepth = 0x565010;      // byte

constexpr ArenaString kCrSttl{ 0x537b90, "sttl" };
constexpr ArenaString kCrVanc{ 0x537b98, "vanc" };
constexpr ArenaString kCrDummy{ 0x537ba0, "dumm" };
constexpr ArenaString kCrSignature{ 0x537ba8, "sig%d" };
constexpr ArenaString kCrArtFormat{ 0x537bb0, "%scred.qfs" };
constexpr ArenaString kCrNext{ 0x537bbc, "next" };
constexpr ArenaString kCrPrevious{ 0x537bc4, "previous" };
constexpr ArenaString kCrMore{ 0x537bd0, "More" };
constexpr ArenaString kCrMoreFormat{ 0x537bd8, "%sIN_%d.fsh" };
constexpr ArenaString kCrRb{ 0x537be4, "rb" };
constexpr ArenaString kCrFont{ 0x537be8, "%scred.ffn" };
constexpr ArenaString kCrItalics{ 0x537bf4, "%scredi.ffn" };
constexpr ArenaString kCrItalics10{ 0x537c00, "%scred10i.ffn" };

}  // namespace

/* 0x439ce0: whether the bonus car is installed. */
nfs::u32 frontend::menuscreens::creditsHaveBonusCar(App* app)
{
    Arena arena(app);
    constexpr nfs::u32 kBonusCar = 0x25;
    char id[16] = {};  // the car's id
    load::makeId(app, id, kBonusCar);
    return load::placeById(app, id) == nfs::u32(-1) ? 0 : 1;
}

namespace
{

void setColours(Arena& arena, nfs::u32 background, nfs::u32 colour)
{
    const nfs::u32 packedBackground = frontend::ealibrary::colourPack(arena.app(), background);
    const nfs::u32 packed = frontend::ealibrary::colourPack(arena.app(), colour);
    frontend::ealibrary::fontSetColours(arena.app(), packed, packedBackground);
}

void drawText(Arena& arena, nfs::u32 text, std::int32_t x, std::int32_t y)
{
    frontend::ealibrary::textDrawAt(arena.app(), text, nfs::u32(x), nfs::u32(y));
}

/* A line with its shadow, a pixel off. */
void drawShadowed(Arena& arena, nfs::u32 text, std::int32_t x, std::int32_t y, nfs::u32 colour)
{
    setColours(arena, 0, 0);
    drawText(arena, text, x + 1, y + 1);
    setColours(arena, 0, colour);
    drawText(arena, text, x, y);
}

/* A shape in the canvas's middle. */
void drawCentred(Arena& arena, nfs::u32 shape)
{
    const std::int32_t y = (kCanvasHeight - signedWord(arena, shape + 6)) / 2;
    const std::int32_t x = (kCanvasWidth - signedWord(arena, shape + 4)) / 2;
    frontend::ealibrary::shapeDrawKeyed(arena.app(), shape, nfs::u32(x), nfs::u32(y));
}

}  // namespace

/* 0x441cb0: the page asked for, drawn into a canvas made into a texture,
 * `previous`'s reused: the texture.  A person's page, by the language: the
 * five titles down the side, and beside them the person's name and lines. */
nfs::u32 frontend::menuscreens::creditsRenderPage(App* app, nfs::u32 previous)
{
    Arena arena(app);
    constexpr std::uint32_t kPersonTitles = 0x1c8;
    const nfs::u32 canvas = ealibrary::windowBitmapCreateDefault(app, kCanvasWidth, kCanvasHeight, 0x10, 0);
    eadisplay::bitmapDrawInto(app, canvas);
    ealibrary::drawClearClip(app, arena.byte(kDisplayDepth) == 8 ? 0xffu : 0u);
    const nfs::u32 page = arena.dword(kCreditsPage) << 4;
    const nfs::u32 kind = arena.dword(kPages + page);
    if (kind == 0 || kind == 1)
    {
        if (const nfs::u32 art = arena.dword(kCreditsArt))
        {
            drawCentred(arena, ealibrary::shapeFileFind(app, art, kind == 1 ? kCrSttl.address : kCrVanc.address));
            nfs::u32 picture = ea::shapeLocated(app, arena.dword(kCreditsArt), arena.dword(page + kPagePicture));
            if (picture == 0)
                picture = ea::shapeLocated(app, arena.dword(kCreditsArt), kCrDummy.address);
            ealibrary::shapeDrawKeyed(app, picture, 0x19c, 0x4c);
            // The signature's name, "sig1" to "sig5", made on the host: its four bytes the shape's.
            const nfs::u32 number = nfs::u32(signedDword(arena, kCreditsPage) % 5 + 1);
            const std::string name = formatted(app, kCrSignature.address, arena::Words{number});
            const nfs::u32 signature =
                ea::host::shapeLocated(app, arena.dword(kCreditsArt), name.c_str());
            if (signature != 0)
            {
                ealibrary::shapeDrawKeyed(app, signature, 0x19c, 0xfa);
            }
        }
        const nfs::u32 first = arena.dword(page + kPageFirstLine);
        if (gameSettings(arena).language != 0)
        {
            ealibrary::fontUse(app, arena.dword(kCreditsItalics));
            for (std::int32_t i = 0; i < 5; ++i)
            {
                const nfs::u32 title = fe::text(arena, kPersonTitles + i);
                drawShadowed(arena, title, 0x32, i * 30 + 0x7d, kColourHeading);
            }
            ealibrary::fontUse(app, arena.dword(kCreditsFont));
            setColours(arena, 0, 0);
            drawText(arena, fe::text(arena, first), 0x33, 0x65);
            setColours(arena, 0, kColourName);
            drawText(arena, fe::text(arena, first), 0x32, 0x64);
            for (std::int32_t i = 0; i < 5; ++i)
            {
                const nfs::u32 line = first + 1 + nfs::u32(i);
                setColours(arena, 0, 0);
                drawText(arena, fe::text(arena, line), 0x51, i * 30 + 0x8b);
                setColours(arena, 0, kColourWhite);
                drawText(arena, fe::text(arena, line), 0x50, i * 30 + 0x8a);
            }
        }
        else
        {
            std::array<nfs::u32, 5> widths;
            ealibrary::fontUse(app, arena.dword(kCreditsItalics));
            for (std::int32_t i = 0; i < 5; ++i)
            {
                const nfs::u32 title = fe::text(arena, kPersonTitles + i);
                drawShadowed(arena, title, 0x32, i * 25 + 0x8c, kColourWhite);
                widths[i] = ealibrary::textMeasureAll(app, title);
            }
            ealibrary::fontUse(app, arena.dword(kCreditsFont));
            setColours(arena, 0, 0);
            drawText(arena, fe::text(arena, first), 0x33, 0x74);
            setColours(arena, 0, kColourName);
            drawText(arena, fe::text(arena, first), 0x32, 0x73);
            for (std::int32_t i = 0; i < 5; ++i)
            {
                const std::int32_t x = std::int32_t(widths[i]) + 0x3c;
                const nfs::u32 line = first + 1 + nfs::u32(i);
                setColours(arena, 0, 0);
                drawText(arena, fe::text(arena, line), x + 1, i * 25 + 0x8d);
                setColours(arena, 0, kColourWhite);
                drawText(arena, fe::text(arena, line), x, i * 25 + 0x8c);
            }
        }
    }
    else if (kind == 2)
    {
        // Lines down a column, marked in their first characters: '$' starts the
        // second column, '#' and '@' a heading, '#' with a line left after it.
        std::int32_t x = 0, y = 0x14;
        for (std::int32_t line = signedDword(arena, page + kPageFirstLine);
             line <= signedDword(arena, (arena.dword(kCreditsPage) << 4) + kPageLastLine); ++line)
        {
            nfs::u32 text = fe::text(arena, nfs::u32(line));
            ealibrary::fontUse(app, arena.dword(kCreditsFont));
            nfs::u32 colour = kColourWhite;
            std::int32_t indent = 0x1e;
            bool blankAfter = false;
            for (;; ++text)
            {
                const std::uint8_t mark = arena.byte(text);
                if (mark == '$')
                {
                    x = 0x130;
                    y = 0x14;
                }
                else if (mark == '#')
                {
                    blankAfter = true;
                    colour = kColourHeading;
                    indent = 0;
                }
                else if (mark == '@')
                {
                    colour = kColourHeading;
                    indent = 0;
                }
                else
                {
                    break;
                }
            }
            const std::int32_t at = x + indent;
            setColours(arena, 0, 0);
            drawText(arena, text, at, y);
            setColours(arena, 0, colour);
            drawText(arena, text, at + 1, y + 1);
            y += blankAfter ? 0x28 : 0x14;
        }
    }
    else if (kind == 3)
    {
        // Lines in the middle.
        std::int32_t y = 0x14;
        for (std::int32_t line = signedDword(arena, page + kPageFirstLine);
             line <= signedDword(arena, (arena.dword(kCreditsPage) << 4) + kPageLastLine); ++line)
        {
            const nfs::u32 text = fe::text(arena, nfs::u32(line));
            ealibrary::fontUse(app, arena.dword(kCreditsFont));
            const std::int32_t x = 0x130 - std::int32_t(ealibrary::textMeasureAll(app, text)) / 2;
            setColours(arena, 0, 0);
            drawText(arena, text, x, y);
            setColours(arena, 0, kColourWhite);
            drawText(arena, text, x + 1, y + 1);
            y += 0x14;
        }
    }
    else if (kind == 4)
    {
        if (const nfs::u32 art = arena.dword(kCreditsArt))
        {
            drawCentred(arena, ealibrary::shapeFileFind(app, art, kCrSttl.address));
            const nfs::u32 picture = arena.dword((arena.dword(kCreditsPage) << 4) + kPagePicture);
            drawCentred(arena, ealibrary::shapeFileFind(app, arena.dword(kCreditsArt), picture));
        }
    }
    eadisplay::bitmapDrawToScreen(app);
    const nfs::u32 texture = nfs::u32(port::shapes::host::artTextures(
        app, arena.dword(canvas + 0x20), std::int32_t(previous)));
    ealibrary::windowBitmapFree(app, canvas);
    return texture;
}

/* 0x442370, next's click: on to the next page, once it is still; round to
 * the first after the last; past the bonus car's without the car. */
nfs::u32 frontend::menuscreens::creditsNextPage(App* app, u32 /*item*/)
{
    Arena arena(app);
    if (arena.dword(kCreditsState) != kStill)
        return 0;
    const nfs::u32 page = arena.dword(kCreditsPage) + 1;
    const nfs::u32 line = arena.dword((page << 4) + kPageFirstLine);
    arena.setDword(kCreditsPage, page);
    if (line == 0)
        arena.setDword(kCreditsPage, 0);
    if (creditsHaveBonusCar(app) == 0
        && arena.dword((arena.dword(kCreditsPage) << 4) + kPageFirstLine) == kBonusCarLine)
        arena.setDword(kCreditsPage, arena.dword(kCreditsPage) + 1);
    arena.setDword(kCreditsState, kOutToLeft);
    return 0;
}

/* 0x4423e0, previous's click: back a page, round to the last from the first. */
nfs::u32 frontend::menuscreens::creditsPreviousPage(App* app)
{
    Arena arena(app);
    nfs::u32 page = arena.dword(kCreditsPage);
    if (arena.dword(kCreditsState) == kStill)
    {
        if (page != 0)
        {
            --page;
            arena.setDword(kCreditsPage, page);
            const nfs::u32 have = creditsHaveBonusCar(app);
            page = arena.dword(kCreditsPage);
            if (have == 0 && arena.dword((page << 4) + kPageFirstLine) == kBonusCarLine)
                --page;
        }
        else
        {
            while (arena.dword((page << 4) + kPageFirstLine) != 0)
                ++page;
            --page;
        }
        arena.setDword(kCreditsState, kOutToRight);
    }
    arena.setDword(kCreditsPage, page);
    return 0;
}

/* 0x442850, credits as it opens: the slide's start, the fonts.  The files'
 * names made on the host. */
nfs::u32 frontend::menuscreens::creditsOnEnter(App* app, nfs::u32 menu)
{
    Arena arena(app);
    constexpr nfs::u32 kMoviesFolder = 0x7a3234, kFontsFolder = 0x7a2e34;
    arena.setDword(kCreditsShown, 0);
    arena.setDword(kCreditsPage, 0);
    arena.setDword(kCreditsState, kInFromRight);
    arena.setDword(kCreditsSpeed, kSpeedStart);
    arena.setDword(kCreditsArt, 0);
    arena.setDword(kCreditsX, kSlideStart);
    // A font loaded whole: loadWhole's block.
    const auto fontLoaded = [&](const std::string& name) {
        const nfs::u32 block = ea::host::loadWhole(app, name.c_str(), 0x10);
        return block;
    };
    if (Item more = itemByCodelink(arena, menu, kCrMore))
    {
        const std::string name = formatted(app, kCrMoreFormat.address, arena::Words{kMoviesFolder, 0});
        const nfs::u32 file = crt::host::fopen(app, name.c_str(), arena::text(app, kCrRb.address));
        if (file != 0)
        {
            crt::fclose(arena.app(), file);
        }
        else
            more.setDisabled(true);
    }
    if (Item next = itemByCodelink(arena, menu, kCrNext))
        next.setOnClick(menu::id::creditsNextPage);
    if (Item previous = itemByCodelink(arena, menu, kCrPrevious))
        previous.setOnClick(menu::id::creditsPreviousPage);
    arena.setDword(kCreditsFont, fontLoaded(formatted(app, kCrFont.address, arena::Words{kFontsFolder})));
    const nfs::u32 italics = gameSettings(arena).language == 0 ? kCrItalics.address : kCrItalics10.address;
    arena.setDword(kCreditsItalics, fontLoaded(formatted(app, italics, arena::Words{kFontsFolder})));
    return 0;
}

/* 0x442980, credits as it closes. */
nfs::u32 frontend::menuscreens::creditsOnExit(App* app)
{
    Arena arena(app);
    if (const nfs::u32 art = arena.dword(kCreditsArt))
    {
        ea::purgeBlock(app, art);
        arena.setDword(kCreditsArt, 0);
    }
    ea::purgeBlock(app, arena.dword(kCreditsItalics));
    ea::purgeBlock(app, arena.dword(kCreditsFont));
    return 0;
}

/* 0x442580, credits on every pass: the page's slide.  A button held down turns
 * pages by itself and doubles the slide.  The art's name made on the host; the
 * mouse's three words where the code's frame has them, above its name. */
nfs::u32 frontend::menuscreens::creditsOnFrame(App* app, nfs::u32 menu)
{
    Arena arena(app);
    // The mouse's three words in the frame, where controls::mouseRead hands them out: with no mouse it
    // writes none, and the code reads what the frame held there.
    const fe::Locals stack(arena, 24 + 0x14);  // its address: `frame`, below
    constexpr nfs::u32 kArtFolder = 0x7a2db4;
    constexpr std::int32_t kAccelerate = 3;
    const nfs::u32 frame = arena.locals();
    const nfs::u32 mouseDown = frame, mouseX = frame + 4, mouseY = frame + 8;
    // Whether the item's codelink names `link` (0x4429c0).
    const auto names = [&](nfs::u32 at, const ArenaString& link) {
        return port::menus::host::codelinkNames(app, arena::text(app, itemAt<menu::Item>(app, at).codelink), link.text);
    };
    if (arena.dword(kCreditsArt) == 0)
    {
        const std::string name = formatted(app, kCrArtFormat.address, arena::Words{kArtFolder});
        // The art's shapes loaded, port_buttons.cpp's.
        const int32_t art = port::buttons::host::shapesLoaded(app, name.c_str());
        arena.setDword(kCreditsArt, nfs::u32(art));
        arena.setDword(kCreditsCanvas, creditsRenderPage(app, 0));
    }
    controls::mouseRead(app, mouseDown, mouseX, mouseY, 0);
    bool held = false;
    nfs::u32 item = 0;
    const menu::Screen& screen = port::record<menu::Screen>(app, menu);
    if (screen.selected != menu::kNoItem)
    {
        const std::int32_t selected = screen.selected;
        const std::int32_t first = screen.firstItem;
        item = menu::kItems + menu::kItemSize * nfs::u32(selected + first);
        if (itemAt<menu::Item>(app, item).type == menu::kButton && (names(item, kCrNext) || names(item, kCrPrevious))
            && arena.dword(mouseDown) != 0)
            held = true;
    }
    if (held)
    {
        const nfs::u32 passes = arena.dword(kCreditsHeld) + 1;
        arena.setDword(kCreditsHeld, passes);
        if (std::int32_t(passes) > 10)
        {
            if (names(item, kCrNext))
                creditsNextPage(app, 0);
            else
                creditsPreviousPage(app);
        }
    }
    else
    {
        arena.setDword(kCreditsHeld, 0);
    }
    std::int32_t x = signedDword(arena, kCreditsX);
    std::int32_t speed = signedDword(arena, kCreditsSpeed);
    const auto turnPage = [&] {
        const nfs::u32 page = arena.dword(kCreditsPage);
        if (page != arena.dword(kCreditsShown))
        {
            const nfs::u32 canvas = arena.dword(kCreditsCanvas);
            arena.setDword(kCreditsShown, page);
            arena.setDword(kCreditsCanvas, creditsRenderPage(app, canvas));
        }
    };
    const auto doubled = [&] { return arena.dword(kCreditsHeld) != 0; };
    switch (arena.dword(kCreditsState))
    {
    case kOutToLeft:
        if (x <= -kSlideFar)
        {
            turnPage();
            x = kSlideStart;
            speed = kSpeedStart;
            arena.setDword(kCreditsState, kInFromRight);
        }
        else
        {
            if (speed == 0 && signedDword(arena, kCreditsHeld) > 10)
                speed = 10 + kAccelerate;
            else if (speed < kSpeedMost)
                speed += kAccelerate;
            x -= doubled() ? 2 * speed : speed;
        }
        break;
    case kOutToRight:
        if (x >= kSlideFar)
        {
            turnPage();
            x = -kSlideStart;
            speed = kSpeedStart;
            arena.setDword(kCreditsState, kInFromLeft);
        }
        else
        {
            if (speed == 0 && arena.dword(kCreditsHeld) != 0)
                speed = 10 + kAccelerate;
            else if (speed < kSpeedMost)
                speed += kAccelerate;
            x += doubled() ? 2 * speed : speed;
        }
        break;
    case kInFromRight:
        if (speed > kAccelerate)
            speed -= kAccelerate;
        x -= doubled() ? 2 * speed : speed;
        if (x <= 0)
        {
            arena.setDword(kCreditsState, kStill);
            x = 0;
            speed = 0;
        }
        break;
    case kInFromLeft:
        if (speed > kAccelerate)
            speed -= kAccelerate;
        x += doubled() ? 2 * speed : speed;
        if (x >= 0)
        {
            arena.setDword(kCreditsState, kStill);
            x = 0;
            speed = 0;
        }
        break;
    default:
        break;
    }
    arena.setDword(kCreditsX, nfs::u32(x));
    arena.setDword(kCreditsSpeed, nfs::u32(speed));
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * credits1, the showcase's
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kGlamPage = 0x664794;
constexpr nfs::u32 kGlamPageShown = 0x664798;
constexpr nfs::u32 kGlamPageKept = 0x664780;
constexpr nfs::u32 kGlamTexts = 0x5563dc;         // int16: a page's title's line
constexpr nfs::u32 kGlamTitle = 0x664700;
constexpr nfs::u32 kGlamNextTitle = 0x664680;
constexpr ArenaString kGlamSlider{ 0x5398d4, "ZoomSlider" };
constexpr ArenaString kGlamNext{ 0x5398f4, "GlamNext" };
constexpr ArenaString kGlamSub{ 0x5398e0, "GlamSub" };
constexpr ArenaString kGlamPlain{ 0x5398e8, "%s" };
constexpr ArenaString kGlamNextFormat{ 0x5398ec, "%s..." };

std::uint32_t glamText(const Arena& arena, nfs::u32 page)
{
    return nfs::u32(signedWord(arena, kGlamTexts + 2 * page));
}

}  // namespace

/* 0x454d60: the page's title, and on the button the next's, with "..." but in
 * the second language. */
void frontend::menuscreens::credits1ShowPage(App* app, nfs::u32 nextButton)
{
    Arena arena(app);
    Item sub = itemByCodelink(arena, port::loop::currentMenuOf(app), kGlamSub);
    const nfs::u32 title = fe::text(arena, glamText(arena, arena.dword(kGlamPage)));
    crt::sprintf(arena.app(), kGlamTitle, kGlamPlain.address, arena::Words{title});
    sub.setText(kGlamTitle);
    const nfs::u32 language = gameSettings(arena).language;
    const nfs::u32 next = nfs::u32((signedDword(arena, kGlamPage) + 1) % 4);
    const nfs::u32 nextTitle = fe::text(arena, glamText(arena, next));
    if (language == 1)
        arena.copyString(kGlamNextTitle, nextTitle);
    else
    {
        crt::sprintf(app, kGlamNextTitle, kGlamNextFormat.address, arena::Words{nextTitle});
    }
    Item(arena, nextButton).setText(kGlamNextTitle);
}

/* 0x454e40: next's click. */
nfs::u32 frontend::menuscreens::credits1NextClicked(App* app, nfs::u32 item)
{
    Arena arena(app);
    arena.setDword(kGlamPage, nfs::u32((signedDword(arena, kGlamPage) + 1) % 4));
    credits1ShowPage(app, item);
    return 0;
}

/* 0x454ea0, credits1 as it opens: from the first page, the one it was on kept. */
nfs::u32 frontend::menuscreens::credits1OnEnter(App* app, nfs::u32 menu)
{
    Arena arena(app);
    arena.setDword(kGlamPageKept, arena.dword(kGlamPage));
    arena.setDword(kGlamPage, 0);
    arena.setDword(kGlamPageShown, 0);
    const nfs::u32 slider = itemByCodelink(arena, menu, kGlamSlider).address();
    frontend::glue::sliderSetOnMove(app, slider, u32(menu::id::interiorZoomMoved));
    port::fields::sliderSetValueOf(app, slider, 0, 0);
    const nfs::u32 next = itemByCodelink(arena, menu, kGlamNext).address();
    itemAt<menu::ButtonItem>(app, next).onClick = menu::id::credits1NextClicked;
    credits1ShowPage(app, next);
    return 0;
}

/* 0x454e80, credits1 as it closes: the page it was on. */
nfs::u32 frontend::menuscreens::credits1OnExit(App* app)
{
    Arena arena(app);
    const nfs::u32 kept = arena.dword(kGlamPageKept);
    arena.setDword(kGlamPage, kept);
    arena.setDword(kGlamPageShown, kept);
    return 0;
}

namespace
{

/* 0x44e460, 0x44e480, 0x44e4a0 and 0x44e6a0: a Save button's click: the
 * dialog that asks for the name. */
nfs::u32 saveClicked(nfs::App* app, nfs::u32 what)
{
    frontend::pause::askSaveName(app, what);
    return 2;
}

}

/* 0x45dab0, racetype as it closes: the item selected is the race's type, of six. */
nfs::u32 frontend::menuscreens::raceTypeOnExit(App* app, u32 menu)
{
    Arena arena(app);
    const menu::Screen& screen = port::record<menu::Screen>(app, menu);
    if (screen.selected < 6)
        gameSettings(arena).raceType = nfs::u32(std::int32_t(screen.selected));
    return nfs::u32(0);
}

/* 0x44f5d0: whether the records' file is in memory. */
nfs::u32 frontend::menuscreens::recordsLoaded(App* app)
{
    Arena arena(app);
    return nfs::u32(arena.dword(kRecordsFile) != 0 ? 1 : 0);
}

/* 0x44e460: Save's click, the dialog that asks for a knockout's name. */
nfs::u32 frontend::menuscreens::postgameSaveKnockoutClicked(App* app)
{
    return saveClicked(app, 0);
}

/* 0x44e480: Save's click, the dialog that asks for a tournament's name. */
nfs::u32 frontend::menuscreens::postgameSaveTournamentClicked(App* app)
{
    return saveClicked(app, 1);
}

/* 0x44e4a0: Save's click, the dialog that asks for a ghost's name. */
nfs::u32 frontend::menuscreens::postgameSaveGhostClicked(App* app)
{
    return saveClicked(app, 3);
}

/* 0x44e6a0: Save's click, the dialog that asks for the replay's name. */
nfs::u32 frontend::menuscreens::postgameSaveReplayClicked(App* app)
{
    return saveClicked(app, 2);
}

/* 0x44e690: the menu loop told to quit. */
nfs::u32 frontend::menuscreens::postgameQuitClicked(App*)
{
    return nfs::u32(0xa);
}

/* 0x44f500, postgame as it closes: the words spoken over the sheets stopped. */
nfs::u32 frontend::menuscreens::postgameOnExit(App* app)
{
    port::spokenStopOf(app);
    return nfs::u32(0);
}

}
