#include "native_frontend_main.h"
#include "native_frontend_menus.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_frontend.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_glue.h"
#include "native_frontend_text.h"
#include "native_ea_net.h"
#include <iterator>

/* The main menu, the screen a race is set up on -- the track, the car, the
 * opponents, the players' names, the driving aids -- before Race Now, in its
 * three forms:
 *
 *   main      MENUS/MAIN.MNU, one player;
 *   mainsplt  MAINSPLT.MNU, two players on one machine (split screen);
 *   mainmult  MAINMULT.MNU, a race over a network.
 *
 * Each is a row of the handler table at 0x555c48: a handler as the screen
 * opens, one as it closes, one on every pass of the menu loop.  Their buttons
 * add a few more: a player's name opens a dialog whose answer comes back to a
 * function of its own, and mainmult's Back asks before leaving a network game.
 *
 * What the screens do is little: they fit their items to the kind of race.
 * Everything else -- drawing, the keys, the lists that pop up, Race Now -- is
 * the menu engine's, driven by the .MNU.
 *
 * Each function a C++ core in frontend::mainmenu (native_frontend_main.h), run as a handler by its
 * ID (menu_handlers_screens2.cpp).  It calls this file's others and the dialogs' as C++, the game's
 * libraries as C++. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using fe::Item;

/* The screen's item by its codelink, by name (frontend::menus::host::findItem); null when it has none. */
Item itemByCodelink(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    return Item(arena, frontend::menus::host::findItem(arena.app(), menu, codelink.text));
}

/* ---------------------------------------------------------------------------
 * What the three share
 * ------------------------------------------------------------------------- */

/* The kind of race, the index of the racetype screen's item (0x45dab0).
 * Hot Pursuit is 3: a race of it loads the police's speech (0x40a010).  1
 * and 2 are the two series, which run their own tracks, so the track is not
 * chosen here; which is the tournament and which the knockout is inferred --
 * these screens treat them alike but for gamelevel1's help line. */
enum RaceType : std::uint32_t
{
    kSingleRace = 0,
    kTournament = 1,
    kKnockout = 2,
    kHotPursuit = 3,
};

// The game's state the screens read and set.
// A single race's six driving aids, a dword each, and Hot Pursuit's one.
constexpr std::uint32_t kSingleRaceAidCount = 6;
// Nonzero (int16) while the game is set up to race others over a network
// (0x49e220).
constexpr nfs::u32 kNetworkGame = 0x7a22dc;

// The game's functions the screens call.
// Leaves the network game: the session closed, the network let go.
// Zeroes a run of bytes: eax where, edx how many (Watcom's memset at 0).

// Lines of the language's text (0x4d1850), by what they are on these screens.
constexpr std::uint32_t kOpponentsTextSeries = 0x1eb;      // MAIN_OPPONENT_BUTTON, a tournament or knockout
constexpr std::uint32_t kOpponentsListSeries = 0x1ec;      // MAIN_OPPONENT_CASCADE, likewise
constexpr std::uint32_t kOpponentsText = 0x1ed;            // MAIN_OPPONENT_BUTTON, any other race
constexpr std::uint32_t kOpponentsList = 0x1ee;            // MAIN_OPPONENT_CASCADE, likewise
constexpr std::uint32_t kAidsOnText = 0x196;               // ASSISTS, an aid on
constexpr std::uint32_t kAidsOffText = 0x197;              // ASSISTS, none
constexpr std::uint32_t kLevelHelpTournament = 0x180;      // gamelevel1's help line
constexpr std::uint32_t kLevelHelpKnockout = 0x17f;
constexpr std::uint32_t kNetworkGameEndedText = 0x114;     // the message as a network game is left
// The labels the three screens' shiftme is placed after.
constexpr std::uint32_t kMainShiftLabel = 0x4b8;
constexpr std::uint32_t kSplitShiftLabel = 0x4ce;
constexpr std::uint32_t kMultiShiftLabel = 0x5b1;

// The font the label before shiftme is drawn in, and where its column starts.
constexpr std::uint32_t kLabelFont = 0x24;
constexpr std::int32_t kLabelX = 0x76;

RaceType raceType(const Arena& arena)
{
    return RaceType(gameSettings(arena).raceType);
}

// A tournament or a knockout: a series of races on tracks of its own.
bool isSeries(RaceType type)
{
    return type == kTournament || type == kKnockout;
}

// Whether any of a single race's aids is on.
bool singleRaceAidsOn(const Arena& arena)
{
    for (std::uint32_t i = 0; i < kSingleRaceAidCount; ++i)
    {
        if (gameSettings(arena).chosenOptions[i] != 0)
            return true;
    }
    return false;
}

/* ASSISTS: "on" or "off", greyed out when off. */
void showAids(Arena& arena, Item aids, bool on)
{
    aids.setText(fe::text(arena, on ? kAidsOnText : kAidsOffText));
    aids.setDisabled(!on);
}

/* shiftme is moved to stand after its label: half the label's width right of
 * x = 0x76. */
void placeAfterLabel(Arena& arena, Item shifted, std::uint32_t label)
{
    const std::int32_t width = fe::textWidth(arena, fe::text(arena, label), kLabelFont);
    shifted.setX(std::int16_t(width / 2 + kLabelX));
}

/* A player's name dialog: the buffer it edits, its two lines and two
 * buttons (char* each), the text of its first line, and the handler its
 * answer goes to (its ID, which the dialog keeps). */
struct NameDialog
{
    nfs::u32 name;             // 10 characters and a zero
    nfs::u32 lines;
    nfs::u32 buttons;
    std::uint32_t firstLine;
    menu::DialogAnswerId answer;
};
constexpr std::uint32_t kPlayerNameLength = 10;
constexpr std::uint32_t kNameDialogLine2 = 0xf8;
constexpr std::uint32_t kNameDialogOk = 0xf9;
constexpr std::uint32_t kNameDialogCancel = 0xc6;
constexpr NameDialog kPlayer1Name{ SETTINGS_ADDRESS(players[0].name), 0x678908, 0x678910, 0xc9,
                                   menu::id::playerNameAnswered };
constexpr NameDialog kPlayer2Name{ SETTINGS_ADDRESS(players[1].name), 0x678918, 0x678920, 0xca,
                                   menu::id::player2NameAnswered };

/* 0x45cef0, 0x45cf70: a player's name button, a dialog to type it in. */
nfs::u32 onPlayerName(nfs::App* app, Arena& arena, const NameDialog& player)
{
    arena.setDword(player.lines, fe::text(arena, player.firstLine));
    arena.setDword(player.lines + 4, fe::text(arena, kNameDialogLine2));
    arena.setDword(player.buttons, fe::text(arena, kNameDialogOk));
    arena.setDword(player.buttons + 4, fe::text(arena, kNameDialogCancel));
    fe::Dialog dialog;
    dialog.lineCount = 2;
    dialog.lines = player.lines;
    dialog.buttonCount = 2;
    dialog.buttons = player.buttons;
    dialog.focus = 0;
    dialog.edit = player.name;
    dialog.editLength = kPlayerNameLength;
    dialog.editMode = 1;
    dialog.callback = player.answer;
    frontend::dialogs::openEdit(app, dialog.lineCount, dialog.lines, dialog.buttonCount, dialog.buttons, dialog.focus,
                                dialog.edit, dialog.editLength, dialog.editMode, dialog.callback);
    return fe::kDialogHandled;
}

/* 0x45cdd0, 0x45ce60: the name dialog answered.  Enter keeps a name of 1
 * to 10 characters, Escape leaves the old one.  The dialog stays up for a
 * name that will not do.
 *
 * From the mouse, Enter with the second button (Cancel) highlighted closes
 * the dialog as Escape does.  From the keys, Enter keeps the name whichever
 * button is highlighted, Cancel too -- as the original does. */
nfs::u32 onPlayerNameAnswer(nfs::App* app, Arena& arena, const NameDialog& player,
                              std::uint32_t answer, nfs::u32 close)
{
    arena.setByte(close, 0);
    const nfs::u32 typed = frontend::dialogs::editText(app);
    if (answer == fe::kDialogEnter)
    {
        const std::uint32_t focus = frontend::dialogs::focusedButton(app);
        if (focus != 0 && arena.dword(fe::kInputFromMouse) != 0)
        {
            if (focus == 1)
            {
                arena.setByte(close, 1);
                return fe::kDialogHandled;
            }
            return 0;
        }
        if (frontend::text::nameValid(app, typed) == 0)
            return 0;
        arena.copyString(player.name, typed);
        arena.setByte(close, 1);
        return fe::kDialogHandled;
    }
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(close, 1);
        return fe::kDialogHandled;
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * main and mainsplt
 * ------------------------------------------------------------------------- */

// Their items, by the codelinks MAIN.MNU and MAINSPLT.MNU give them (one copy
// of the strings for both).
constexpr ArenaString kOpponentButton{ 0x53a674, "MAIN_OPPONENT_BUTTON" };
constexpr ArenaString kOpponentCars{ 0x53a68c, "opcars" };
constexpr ArenaString kLocationButton{ 0x53a694, "MAIN_LOCATION_BUTTON" };
constexpr ArenaString kLocationCascade{ 0x53a6ac, "MAIN_LOCATION_CASCADE" };
constexpr ArenaString kOpponentCascade{ 0x53a6c4, "MAIN_OPPONENT_CASCADE" };
constexpr ArenaString kSetPlayerName{ 0x53a6dc, "SET_PLAYERNAME1" };
constexpr ArenaString kShowPlayerName{ 0x53a6ec, "SHOW_PLAYERNAME1" };
constexpr ArenaString kAids{ 0x53a700, "ASSISTS" };
constexpr ArenaString kAidsButton{ 0x53a708, "ASSISTS_BUTTON" };
constexpr ArenaString kShiftMe{ 0x53a718, "shiftme" };
constexpr ArenaString kGameLevel1{ 0x53a720, "gamelevel1" };
constexpr ArenaString kGameLevel2{ 0x53a72c, "gamelevel2" };
constexpr ArenaString kSetPlayerName2{ 0x53a738, "SET_PLAYERNAME2" };
constexpr ArenaString kShowPlayerName2{ 0x53a748, "SHOW_PLAYERNAME2" };

/* A series runs its own tracks: the track cannot be chosen.  The opponents'
 * button and list are labelled for the kind of race. */
void fitTrackAndOpponents(Arena& arena, nfs::u32 menu, RaceType type)
{
    if (isSeries(type))
    {
        if (Item location = itemByCodelink(arena, menu, kLocationButton))
            location.setDisabled(true);
        if (Item location = itemByCodelink(arena, menu, kLocationCascade))
            location.setDisabled(true);
        if (Item opponents = itemByCodelink(arena, menu, kOpponentButton))
            opponents.setText(fe::text(arena, kOpponentsTextSeries));
        if (Item opponents = itemByCodelink(arena, menu, kOpponentCascade))
            opponents.setText(fe::text(arena, kOpponentsListSeries));
    }
    else
    {
        if (Item opponents = itemByCodelink(arena, menu, kOpponentButton))
            opponents.setText(fe::text(arena, kOpponentsText));
        if (Item opponents = itemByCodelink(arena, menu, kOpponentCascade))
            opponents.setText(fe::text(arena, kOpponentsList));
    }
}

/* Player one's name: the button that changes it, the line that shows it. */
void fitPlayerName(Arena& arena, nfs::u32 menu)
{
    if (Item button = itemByCodelink(arena, menu, kSetPlayerName))
        button.setOnClick(menu::id::playerNameClicked);
    if (Item name = itemByCodelink(arena, menu, kShowPlayerName))
        name.setText(kPlayer1Name.name);
}

/* The level of a series, shown only for one. */
void fitGameLevel(Arena& arena, nfs::u32 menu, RaceType type)
{
    if (Item level = itemByCodelink(arena, menu, kGameLevel1))
    {
        level.setHidden(!isSeries(type));
        if (type == kTournament)
            level.setHelp(fe::text(arena, kLevelHelpTournament));
        else if (type == kKnockout)
            level.setHelp(fe::text(arena, kLevelHelpKnockout));
        else
            level.setHelp(0);
    }
    if (Item level = itemByCodelink(arena, menu, kGameLevel2))
        level.setHidden(!isSeries(type));
}

/* The rows a screen's items stand in, by their ypos: x (int16 every four
 * bytes, the arc the buttons follow) and y, shared by every screen.  Read as
 * each item is laid out, after the screen's own handler has run (0x44a960:
 * the button's, the cascade's and the text's methods, 0x461900, 0x4623a0,
 * 0x4600b0). */
constexpr nfs::u32 kRowX = 0x559c6c;
constexpr nfs::u32 kRowY = 0x559c94;
constexpr std::size_t kRows = 8;
constexpr std::int16_t kOriginalRowX[kRows] = { 12, 5, 2, 1, 4, 9, 16, 27 };
constexpr std::int16_t kOriginalRowY[kRows] = { 138, 173, 208, 243, 278, 313, 348, 383 };
/* Port: mainsplt's eight rows stand 23 pixels higher, x following the arc up,
 * as Modern Patch has them (its nfs3.exe, the same two tables).  The original
 * puts them where main's are, and two players' names and a series' level
 * take the screen down to the buttons at its foot. */
constexpr std::int16_t kSplitRowX[kRows] = { 18, 8, 2, 0, 1, 3, 10, 19 };
constexpr std::int16_t kSplitRowY[kRows] = { 115, 150, 185, 220, 255, 290, 325, 360 };

void setRows(Arena& arena, const std::int16_t (&x)[kRows], const std::int16_t (&y)[kRows])
{
    for (std::size_t i = 0; i < kRows; ++i)
    {
        arena.setWord(kRowX + 4 * nfs::u32(i), std::uint16_t(x[i]));
        arena.setWord(kRowY + 4 * nfs::u32(i), std::uint16_t(y[i]));
    }
}

/* 0x45cff0, 0x45d300: main's and mainsplt's every pass of the menu loop. */
nfs::u32 onFrame(nfs::App* app, Arena& arena, nfs::u32 menu)
{
    // Left alone long enough, the screen gives way to the attract-mode movie (the screen the game's
    // code has in eax as it calls, unread).
    if (frontend::glue::attractMode(app) != 0)
        return fe::kMenuMoviePlayed;

    // The opponents' button pops up the list of the series' cars in a series,
    // nothing in any other race.
    const RaceType type = raceType(arena);
    if (Item opponents = itemByCodelink(arena, menu, kOpponentButton))
        opponents.setListName(isSeries(type) ? kOpponentCars.address : 0);
    return 0;
}

/* ---------------------------------------------------------------------------
 * mainmult
 * ------------------------------------------------------------------------- */

/* The network screen chooses the kind of race from a list of its own, six
 * lines, each a race type and, for a series, a variant:
 *
 *   0  single race      2  type 2, variant 0      4  type 1, variant 0
 *   1  Hot Pursuit      3  type 2, variant 1      5  type 1, variant 1
 *
 * The machine that sets the race up chooses; the others follow the race type
 * it sends them. */
constexpr nfs::u32 kRaceListLine = 0x5556d8;         // the line chosen
constexpr nfs::u32 kRaceListLineShown = 0x5556dc;    // the line the screen was last fitted to
// Whether each line of the list can be chosen: seven int16 (1 can), and the
// list's name after them.
constexpr nfs::u32 kRaceListChoices = 0x555730;
constexpr std::uint32_t kRaceListChoiceCount = 7;
// How this machine joined it (0x43f320).  With 2 only the race already
// chosen stays on the list.
constexpr nfs::u32 kNetworkJoin = 0x7a22e4;
constexpr std::uint32_t kNetworkJoinFollow = 2;
// Nonzero (int16) on the machine that sets the race up: only it chooses the
// track and the opponents.
constexpr nfs::u32 kNetworkHost = 0x7a22da;
// Nonzero while connected to the others: leaving the screen asks first.
constexpr nfs::u32 kNetworkConnected = 0x7a22e0;

// The question before leaving: its line and its two buttons, char* each.
constexpr nfs::u32 kLeaveLines = 0x5f40b0;
constexpr nfs::u32 kLeaveButtons = 0x5f40b4;
constexpr std::uint32_t kLeaveQuestion = 0x101;
constexpr std::uint32_t kLeaveYes = 0xc4;
constexpr std::uint32_t kLeaveNo = 0xc5;

// Its items, by the codelinks MAINMULT.MNU gives them (its own copy of the
// strings, and of the list's name).
constexpr ArenaString kMultiLocationButton{ 0x53784c, "MAIN_LOCATION_BUTTON" };
constexpr ArenaString kMultiLocationCascade{ 0x537864, "MAIN_LOCATION_CASCADE" };
constexpr ArenaString kMultiOpponentButton{ 0x53787c, "MAIN_OPPONENT_BUTTON" };
constexpr ArenaString kMultiOpponentCascade{ 0x537894, "MAIN_OPPONENT_CASCADE" };
constexpr ArenaString kMultiAidsButton{ 0x5378ac, "ASSISTS_BUTTON" };
constexpr ArenaString kMultiAids{ 0x5378bc, "ASSISTS" };
constexpr ArenaString kMultiSetPlayerName{ 0x5378c4, "SET_PLAYERNAME1" };
constexpr ArenaString kMultiShowPlayerName{ 0x5378d4, "SHOW_PLAYERNAME1" };
constexpr ArenaString kMultiBack{ 0x5378e8, "escape" };
constexpr ArenaString kMultiShiftMe{ 0x5378f0, "shiftme" };
constexpr ArenaString kMultiOpponentCars{ 0x55573e, "opcars" };

}

/* 0x45d050, main as it opens: each item fitted to the kind of race. */
nfs::u32 frontend::mainmenu::mainEnter(App* app, u32 menu)
{
    Arena arena(app);
    const RaceType type = raceType(arena);
    fitTrackAndOpponents(arena, menu, type);
    fitPlayerName(arena, menu);

    // The driving aids: a single race's, or Hot Pursuit's own.  Their button
    // only in those two kinds of race.
    if (Item aids = itemByCodelink(arena, menu, kAids))
        showAids(arena, aids,
                 type == kSingleRace ? singleRaceAidsOn(arena)
                                     : type == kHotPursuit && gameSettings(arena).pursuitOption != 0);
    if (Item button = itemByCodelink(arena, menu, kAidsButton))
        button.setDisabled(type != kSingleRace && type != kHotPursuit);

    if (Item shifted = itemByCodelink(arena, menu, kShiftMe))
        placeAfterLabel(arena, shifted, kMainShiftLabel);
    fitGameLevel(arena, menu, type);

    // Back here from a network game: it is over.
    if (arena.word(kNetworkGame) != 0)
    {
        dialogs::messageById(app, kNetworkGameEndedText);
        ea::networkClosed(app);
    }
    return 0;
}

/* 0x45d360, mainsplt as it opens: two players on this machine, the second
 * one's name too.  The aids are a single race's only. */
nfs::u32 frontend::mainmenu::splitEnter(App* app, u32 menu)
{
    Arena arena(app);
    setRows(arena, kSplitRowX, kSplitRowY);
    gameSettings(arena).playMode = 1;
    if (Item shifted = itemByCodelink(arena, menu, kShiftMe))
        placeAfterLabel(arena, shifted, kSplitShiftLabel);

    const RaceType type = raceType(arena);
    fitTrackAndOpponents(arena, menu, type);
    fitPlayerName(arena, menu);

    // Player two's name: shown, and its button working.
    if (Item button = itemByCodelink(arena, menu, kSetPlayerName2))
    {
        button.setOnClick(menu::id::player2NameClicked);
        button.setDisabled(false);
        button.setHidden(false);
    }
    if (Item name = itemByCodelink(arena, menu, kShowPlayerName2))
    {
        name.setText(kPlayer2Name.name);
        name.setDisabled(false);
        name.setHidden(false);
    }

    fitGameLevel(arena, menu, type);
    if (Item button = itemByCodelink(arena, menu, kAidsButton))
        button.setDisabled(type != kSingleRace);
    if (Item aids = itemByCodelink(arena, menu, kAids))
        showAids(arena, aids, type == kSingleRace && singleRaceAidsOn(arena));
    return 0;
}

/* 0x440390: the list's line for the race type the game has -- what the
 * machines that do not set the race up follow.  Any other type leaves it.
 * The race type is what it leaves in eax. */
nfs::u32 frontend::mainmenu::followRaceType(App* app)
{
    Arena arena(app);
    std::uint32_t line = arena.dword(kRaceListLine);
    const bool firstVariant = gameSettings(arena).seriesVariant == 0;
    const RaceType type = raceType(arena);
    switch (type)
    {
    case kSingleRace:
        line = 0;
        break;
    case kHotPursuit:
        line = 1;
        break;
    case kKnockout:
        line = firstVariant ? 2 : 3;
        break;
    case kTournament:
        line = firstVariant ? 4 : 5;
        break;
    }
    arena.setDword(kRaceListLine, line);
    return type;
}

/* 0x440160: the race type and variant of the list's line, and the items
 * fitted to them.  Only the machine that sets the race up chooses the track
 * and the opponents, and not for a series.  The aids are a single race's. */
nfs::u32 frontend::mainmenu::applyRaceList(App* app, u32 menu)
{
    Arena arena(app);
    switch (arena.dword(kRaceListLine))
    {
    case 0:
        gameSettings(arena).raceType = kSingleRace;
        break;
    case 1:
        gameSettings(arena).raceType = kHotPursuit;
        break;
    case 2:
    case 3:
        gameSettings(arena).seriesVariant = arena.dword(kRaceListLine) - 2;
        gameSettings(arena).raceType = kKnockout;
        break;
    case 4:
    case 5:
        gameSettings(arena).seriesVariant = arena.dword(kRaceListLine) - 4;
        gameSettings(arena).raceType = kTournament;
        break;
    }

    const ArenaString* choices[] = { &kMultiLocationButton, &kMultiLocationCascade, &kMultiOpponentButton,
                                     &kMultiOpponentCascade };
    for (const ArenaString* codelink : choices)
    {
        if (Item item = itemByCodelink(arena, menu, *codelink))
            item.setDisabled(arena.word(kNetworkHost) == 0 || isSeries(raceType(arena)));
    }
    if (Item button = itemByCodelink(arena, menu, kMultiAidsButton))
        button.setDisabled(raceType(arena) != kSingleRace);
    if (Item aids = itemByCodelink(arena, menu, kMultiAids))
        showAids(arena, aids, raceType(arena) == kSingleRace && singleRaceAidsOn(arena));
    return 0;
}

/* 0x440470, mainmult as it opens: which lines of the race list can be
 * chosen, the list's line for the race the game has, and the screen fitted
 * to it. */
nfs::u32 frontend::mainmenu::multiEnter(App* app, u32 menu)
{
    Arena arena(app);
    for (std::uint32_t i = 0; i < kRaceListChoiceCount; ++i)
        arena.setWord(kRaceListChoices + 2 * i, 1);
    if (gameSettings(arena).networkGame != 0)
    {
        // No Hot Pursuit over a network.
        arena.setWord(kRaceListChoices + 2 * 1, 0);
        if (raceType(arena) == kHotPursuit)
        {
            arena.setDword(kRaceListLine, 0);
            gameSettings(arena).raceType = kSingleRace;
        }
        // Following another machine's race: only that race on the list.  The
        // line is worked out as the game does, which is not the list's own
        // numbering for type 1 (followRaceType).
        if (arena.dword(kNetworkJoin) == kNetworkJoinFollow)
        {
            const RaceType type = raceType(arena);
            ea::clearBytes(arena.app(), kRaceListChoices, 2 * kRaceListChoiceCount);
            nfs::u32 line = type;
            if (type == kTournament)
                line += 1;
            if (std::int32_t(type) >= 2)
                line += gameSettings(arena).seriesVariant;
            arena.setWord(kRaceListChoices + 2 * line, 1);
        }
    }
    followRaceType(app);
    arena.setDword(kRaceListLineShown, arena.dword(kRaceListLine));
    applyRaceList(app, menu);

    if (Item button = itemByCodelink(arena, menu, kMultiSetPlayerName))
        button.setOnClick(menu::id::playerNameClicked);
    if (Item name = itemByCodelink(arena, menu, kMultiShowPlayerName))
        name.setText(kPlayer1Name.name);
    if (Item back = itemByCodelink(arena, menu, kMultiBack))
        back.setOnClick(menu::id::multiBackClicked);
    if (Item shifted = itemByCodelink(arena, menu, kMultiShiftMe))
        placeAfterLabel(arena, shifted, kMultiShiftLabel);
    return 0;
}

/* 0x4403f0, mainmult's every pass: a machine that does not set the race up
 * follows the race type sent to it; a line changed on the list is applied. */
nfs::u32 frontend::mainmenu::multiFrame(App* app, u32 menu)
{
    Arena arena(app);
    if (arena.word(kNetworkHost) == 0)
        followRaceType(app);
    const std::uint32_t line = arena.dword(kRaceListLine);
    if (line != arena.dword(kRaceListLineShown))
    {
        arena.setDword(kRaceListLineShown, line);
        applyRaceList(app, menu);
    }

    // The opponents' button pops up the list of the series' cars in a series.
    const RaceType type = raceType(arena);
    if (Item opponents = itemByCodelink(arena, menu, kMultiOpponentButton))
        opponents.setListName(isSeries(type) ? kMultiOpponentCars.address : 0);
    return 0;
}

/* 0x4400d0, mainmult's Back (the ipx screen's too): connected to others, a
 * question first; otherwise straight back to the first screen. */
nfs::u32 frontend::mainmenu::multiBack(App* app)
{
    Arena arena(app);
    if (arena.dword(kNetworkConnected) == 0)
        return fe::kMenuBackToFirst;
    arena.setDword(kLeaveLines, fe::text(arena, kLeaveQuestion));
    arena.setDword(kLeaveButtons, fe::text(arena, kLeaveYes));
    arena.setDword(kLeaveButtons + 4, fe::text(arena, kLeaveNo));
    fe::Question question;
    question.lineCount = 1;
    question.lines = kLeaveLines;
    question.buttonCount = 2;
    question.buttons = kLeaveButtons;
    question.buttonHelp = 0;
    question.focus = 0;
    question.column = 0;
    question.callback = menu::id::multiLeaveAnswered;
    dialogs::openQuestion(app, question.lineCount, question.lines, question.buttonCount, question.buttons,
                          question.buttonHelp, question.focus, question.column, question.callback);
    return 0;
}

/* 0x43fcb0, the question answered: Enter on Yes leaves the network game's
 * screens for the first one; Enter on No, or Escape, closes the question.
 * `close`, when there is one, keeps the question up when cleared. */
nfs::u32 frontend::mainmenu::multiLeaveAnswer(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    auto setClose = [&](std::uint8_t value) {
        if (close != 0)
            arena.setByte(close, value);
    };
    if (answer == fe::kDialogEnter)
    {
        const std::uint32_t focus = dialogs::focusedButton(app);
        if (focus == 0)
        {
            setClose(1);
            return fe::kMenuBackToFirst;
        }
        setClose(focus == 1 ? 1 : 0);
        return fe::kDialogHandled;
    }
    if (answer == fe::kDialogEscape)
    {
        setClose(1);
        return fe::kDialogHandled;
    }
    return 0;
}

/* 0x45d2f0, main as it closes: nothing to undo. */
nfs::u32 frontend::mainmenu::mainExit(App*)
{
    return 0;
}

/* 0x45cff0: main's every pass of the menu loop. */
nfs::u32 frontend::mainmenu::mainFrame(App* app, u32 menu)
{
    Arena arena(app);
    return onFrame(app, arena, menu);
}

/* 0x45cef0: player one's name button. */
nfs::u32 frontend::mainmenu::playerName(App* app)
{
    Arena arena(app);
    return onPlayerName(app, arena, kPlayer1Name);
}

/* 0x45cdd0: player one's name dialog answered. */
nfs::u32 frontend::mainmenu::playerNameAnswer(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    return onPlayerNameAnswer(app, arena, kPlayer1Name, answer, close);
}

/* 0x45d620, mainsplt as it closes: nothing to undo but the port's rows,
 * back for the other screens. */
nfs::u32 frontend::mainmenu::splitExit(App* app)
{
    Arena arena(app);
    setRows(arena, kOriginalRowX, kOriginalRowY);
    return 0;
}

/* 0x45d300: mainsplt's every pass, main's instruction for instruction. */
nfs::u32 frontend::mainmenu::splitFrame(App* app, u32 menu)
{
    Arena arena(app);
    return onFrame(app, arena, menu);
}

/* 0x45cf70: player two's name button. */
nfs::u32 frontend::mainmenu::player2Name(App* app)
{
    Arena arena(app);
    return onPlayerName(app, arena, kPlayer2Name);
}

/* 0x45ce60: player two's name dialog answered. */
nfs::u32 frontend::mainmenu::player2NameAnswer(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    return onPlayerNameAnswer(app, arena, kPlayer2Name, answer, close);
}

/* 0x4405b0, mainmult as it closes: nothing to undo. */
nfs::u32 frontend::mainmenu::multiExit(App*)
{
    return 0;
}

}
