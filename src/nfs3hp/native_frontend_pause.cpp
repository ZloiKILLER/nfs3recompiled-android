#include "native_controls_pipeline.h"
#include "native_controls_race.h"
#include "native_frontend_pause.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "port.h"
#include "native_load_saves.h"
#include "native_frontend_menulists.h"
#include "crt.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_controls_devices.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_glue.h"
#include "native_frontend_loop.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menus.h"
#include "native_load_cardb.h"
#include "port_buttons.h"
#include "port_hud.h"
#include "port_menus.h"
#include "port_text.h"
#include <nfs3hp.h>
#include <SDL3/SDL.h>
#include <cstring>
#include <iterator>
#include <string>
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

/* The screens of a race's pause, decompiled:
 *
 *   pause      PAUSE.MNU: save the series' game, restart, quit, the options;
 *   psoption,  the options from there: the backdrop dimmed, the sound's button
 *   psoptn2    greyed out when the game has no sound;
 *   pscntl1    the controls, the old ones kept for Cancel;
 *   psgraph    the graphics, likewise;
 *   pscamera   the cameras: no two keys on one;
 *   pshud,     the display of a race, for one player and for each of two: which
 *   pshud1p,   of the racer's or the cop's instruments show, and how large the
 *   pshud2p    map is;
 *   quitto     where to quit to, asked again each time;
 *   aituner    nothing of its own.
 *
 * The saves pause offers -- a series' game, a tournament's -- are here too, with
 * what looks for a file before it is written over; the ghost's and the replay's
 * own writers are native_load_saves.cpp's.  So are the rectangles of the race's
 * views that pause reads (0x4beb20) and their small helpers.
 *
 * Each function a typed C++ function in frontend::pause (native_frontend_pause.h), its handlers run
 * through their IDs (menu_handlers_screens1.cpp) and handed to items, sliders and dialogs as IDs
 * (menu::id).  It calls the other menu functions as C++, the libraries' typed cores likewise.  Where several of the game's functions share
 * a body, the body stays a helper and each has a function of its own. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using fe::Item;
using App = nfs::App;
using nfs::u32;

/* An item's record, and a screen's. */
menu::Item& itemAt(App* app, u32 item)
{
    return port::record<menu::Item>(app, item);
}

menu::Screen& screenAt(App* app, u32 screen)
{
    return port::record<menu::Screen>(app, screen);
}

/* A float as its dword's bits. */
u32 floatBits(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

// The game's state.
constexpr nfs::u32 kNetworkHost = 0x7a22da;      // int16
constexpr nfs::u32 kNetworkJoin = 0x7a22e4;
constexpr nfs::u32 kInRace = 0x559234;           // the menus are a race's pause screens
constexpr nfs::u32 kDisplayFlags = 0x7a3a58;     // byte
constexpr std::uint8_t kTrackLightingFlags = 0x06;
constexpr nfs::u32 kDisplayBuffering = 0x7a3a68;
constexpr nfs::u32 kDeveloperFlags = 0x55eb2e;   // byte
constexpr std::uint8_t kDeveloperQuit = 0x20;

// The settings, and their copy that Cancel puts back.
constexpr nfs::u32 kSettingsKept = 0x662ca0;
constexpr nfs::u32 kSettingsSize = 0x176c;
constexpr nfs::u32 kScreenSizeKept = 0x662da0;

// The game's functions.
constexpr std::uint32_t kDimBy = 0x3f19999a;       // 0.6, the shade pushed for 0x451530
constexpr nfs::u32 kCarFlags = 0x200;            // byte of the car
constexpr std::uint8_t kCarIsCop = 0x20;

/* The settings copied as they stand: into the keeping, back out of it. */
void copySettings(Arena& arena, nfs::u32 to, nfs::u32 from)
{
    arena.copyDwords(to, from, (kSettingsSize + 3) / 4);
}

/* The race behind a pause screen, darkened by the shade the game's code pushes (the dimming puts a
 * race's own there). */
void dim(Arena& arena)
{
    nfs::u32 shade = kDimBy;
    port::text::host::dimmed(arena.app(), shade);
}

/* The item of a screen named `codelink` (0x442a40), 0 for none: the look-up's result, which the screens' functions
 * go on with as "what the calls left". */
nfs::u32 foundAt(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    return frontend::menus::findItem(arena.app(), menu, codelink.address);
}

nfs::u32 hideItem(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    const nfs::u32 found = foundAt(arena, menu, codelink);
    if (Item item = Item(arena, found))
        item.setHidden(true);
    return found;
}

nfs::u32 showItem(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    const nfs::u32 found = foundAt(arena, menu, codelink);
    if (Item item = Item(arena, found))
        item.setHidden(false);
    return found;
}

nfs::u32 disableItem(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    const nfs::u32 found = foundAt(arena, menu, codelink);
    if (Item item = Item(arena, found))
        item.setDisabled(true);
    return found;
}

/* The dialog and the question as fe::openDialog and fe::openQuestion open them (0x444c20, 0x4446d0), with what they
 * answer. */
nfs::u32 openDialogAnswer(Arena& arena, const fe::Dialog& dialog)
{
    return frontend::dialogs::openEdit(arena.app(), dialog.lineCount, dialog.lines, dialog.buttonCount,
                                       dialog.buttons, dialog.focus, dialog.edit, dialog.editLength, dialog.editMode,
                                       dialog.callback);
}

nfs::u32 openQuestionAnswer(Arena& arena, const fe::Question& question)
{
    return frontend::dialogs::openQuestion(arena.app(), question.lineCount, question.lines,
                                           question.buttonCount, question.buttons, question.buttonHelp, question.focus,
                                           question.column, question.callback);
}

/* Greyed out and gone, or the opposite. */
void retire(Item& item)
{
    item.setDisabled(true);
    item.setHidden(true);
}

void restore(Item& item)
{
    item.setDisabled(false);
    item.setHidden(false);
}

/* Whether what closed the screen is its button by this codelink: the item
 * selected, a button, that one. */
bool closedBy(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    const menu::Screen& screen = screenAt(arena.app(), menu);
    const menu::Item& item = itemAt(arena.app(), menu::kItems + menu::kItemSize * nfs::u32(screen.firstItem + screen.selected));
    return item.type == menu::kButton && item.codelink != 0
        && port::menus::host::codelinkNames(arena.app(), arena::text(arena.app(), item.codelink), codelink.text);
}

/* The car a player looks from is a cop's: 1, or 0. */
nfs::u32 playerIsCop(Arena& arena, nfs::u32 player)
{
    const nfs::u32 car = carstate::targetOfCamera(arena.app(), player);
    return (arena.byte(car + kCarFlags) & kCarIsCop) ? 1 : 0;
}

/* ---------------------------------------------------------------------------
 * The saves: whether a file stands, and a game written
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kSavesFolder = 0x7a2f34;
constexpr std::uint32_t kSaveImageSize = 0x20f0;
constexpr std::uint32_t kReserveFlags = 0x10;

constexpr ArenaString kSeriesPath{ 0x538bdc, "%s%s.kot" };
constexpr ArenaString kNoName{ 0x538be8, "" };
constexpr ArenaString kTournamentPath{ 0x538c04, "%s%s.trn" };
constexpr ArenaString kKeptPath{ 0x538bf0, "%s%s.%s" };
constexpr ArenaString kGhostExtension{ 0x538bec, "gst" };
constexpr ArenaString kTournamentExtension{ 0x538c10, "trn" };
constexpr ArenaString kReplayExtension{ 0x538c14, "rp3" };

}  // namespace

/* 0x446510: a series' game by this name stands in the saves' folder. */
nfs::u32 frontend::pause::seriesSaveExists(App* app, u32 name)
{
    // The path as sprintf makes it, on the host.
    const std::string path =
        crt::host::format(app, kSeriesPath.address, arena::Words{kSavesFolder, name});
    return ea::host::fileThere(app, path.c_str()) ? 1 : 0;
}

namespace
{

/* The path sprintf makes of the format at `format` with `words`, on the host. */
std::string formatted(App* app, nfs::u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(app, format, words);
    return text;
}

/* 0x446740, 0x446950, 0x446a90: a save of this kind by this name stands.  The path is a host
 * string. */
nfs::u32 keptExists(App* app, nfs::u32 name, const ArenaString& extension)
{
    const std::string path = formatted(app, kKeptPath.address, arena::Words{kSavesFolder, name, extension.address});
    return ea::host::fileThere(app, path.c_str()) ? 1 : 0;
}

/* 0x446550, 0x4468c0: the game written under this name: a copy of it, its
 * cars' names filled in, to the file.  1 when it went out.  The path is a host string. */
nfs::u32 writeSave(App* app, nfs::u32 name, const ArenaString& pathFormat)
{
    const std::string path = formatted(app, pathFormat.address, arena::Words{kSavesFolder, name});
    const nfs::u32 copy =
        ea::reserved(app, kNoName.address, kSaveImageSize, kReserveFlags);
    if (copy == 0)
        return 0;
    ea::moveMemory(app, copy, SETTINGS_ADDRESS(fileSize), kSaveImageSize);
    nfs::u32 written = 0;
    if (frontend::pause::checkSaveable(app, copy) != 0)
    {
        written = load::host::blockSaved(app, path.c_str(), copy, kSaveImageSize) != 0 ? 1 : 0;
    }
    ea::purgeBlock(app, copy);
    return written;
}

// A save's cars, by number, and the room for their names.
constexpr std::uint32_t kCarNameDwords = 4;
constexpr nfs::u32 kSavedFirstCar = 0x177c;
constexpr nfs::u32 kSavedFirstCarName = 0x1780;
constexpr nfs::u32 kSavedSecondCar = 0x17e8;
constexpr nfs::u32 kSavedSecondCarName = 0x17ec;
constexpr nfs::u32 kSavedThirdCar = 0x1994;      // counted from 4; below that none
constexpr nfs::u32 kSavedThirdCarName = 0x1998;

void copyCarName(Arena& arena, nfs::u32 to, nfs::u32 from)
{
    for (std::uint32_t i = 0; i < kCarNameDwords; ++i)
        arena.setDword(to + 4 * i, arena.dword(from + 4 * i));
}

}  // namespace

/* 0x478010: a save about to be written is one, and each of its cars has a
 * name: filled in.  1 when all of it held. */
nfs::u32 frontend::pause::checkSaveable(App* app, u32 save)
{
    Arena arena(app);
    if (arena.dword(save) != kSaveImageSize)
        return 0;
    const nfs::u32 first = load::idOf(app, arena.dword(save + kSavedFirstCar));
    if (first == 0)
        return 0;
    copyCarName(arena, save + kSavedFirstCarName, first);
    const nfs::u32 second = load::idOf(app, arena.dword(save + kSavedSecondCar));
    if (second == 0)
        return 0;
    copyCarName(arena, save + kSavedSecondCarName, second);
    const std::int32_t third = std::int32_t(arena.dword(save + kSavedThirdCar));
    if (third >= 4)
    {
        const nfs::u32 name = load::idOf(app, nfs::u32(third - 4));
        if (name == 0)
            return 0;
        copyCarName(arena, save + kSavedThirdCarName, name);
    }
    return 1;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The saves: the name asked for, and whether to write over what stands
 * ------------------------------------------------------------------------- */

// The kind being saved, what writes it and what looks for it.
constexpr nfs::u32 kSaveKind = 0x5591e8;
constexpr nfs::u32 kWriteSave = 0x5591cc;
constexpr nfs::u32 kSaveExists = 0x5591d0;
constexpr nfs::u32 kSaveName = 0x5591d4;
constexpr std::uint32_t kSaveNameLength = 0xa;
// The name dialog's texts.
constexpr nfs::u32 kNameButtons = 0x6611d4;      // char*[2]
constexpr nfs::u32 kNameQuestion = 0x6611dc;     // char*[1]
// How it went, and the question whether to write over a file.
constexpr nfs::u32 kOverwriteResult = 0x6611b8;  // char*[2]: the name, a line
constexpr nfs::u32 kWrittenResult = 0x6611c0;    // char*[2]: a line, the name
constexpr nfs::u32 kOverwriteQuestion = 0x6611c8;  // char*[1]
constexpr nfs::u32 kOverwriteButtons = 0x6611cc;   // char*[2]

constexpr std::uint32_t kTextSeriesName = 0x3d;
constexpr std::uint32_t kTextTournamentName = 0x3e;
constexpr std::uint32_t kTextGhostName = 0x3f;
constexpr std::uint32_t kTextReplayName = 0x40;
constexpr std::uint32_t kTextOverwrite = 0x3c;
constexpr std::uint32_t kTextSaved = 0x42;
constexpr std::uint32_t kTextNotSaved = 0x43;
constexpr std::uint32_t kTextOk = 0xf9;
constexpr std::uint32_t kTextYes = 0xc4;
constexpr std::uint32_t kTextNo = 0xc5;
constexpr std::uint32_t kTextCancel = 0xc6;
constexpr std::uint32_t kResultTime = 0x100;

struct SaveKind
{
    std::uint32_t text;
    menu::SaveWriteId write;
    menu::SaveExistsId exists;
};
constexpr SaveKind kSaveKinds[] = {
    { kTextSeriesName, menu::id::seriesSaveWrite, menu::id::seriesSaveExists },
    { kTextTournamentName, menu::id::tournamentSaveWrite, menu::id::tournamentSaveExists },
    { kTextReplayName, menu::id::replaySaveWrite, menu::id::replaySaveExists },
    { kTextGhostName, menu::id::ghostSaveWrite, menu::id::ghostSaveExists },
};

/* What writes the save under `name` (kWriteSave) and what looks for a file of that name
 * (kSaveExists): only askSaveName puts them, from kSaveKinds; called through their IDs
 * (menu_handlers.h).  What the function gave. */
nfs::u32 saveWritten(Arena& arena, nfs::u32 name)
{
    return menu::saveWrite(arena.app(), arena.dword(kWriteSave), name);
}

nfs::u32 saveThere(Arena& arena, nfs::u32 name)
{
    return menu::saveExists(arena.app(), arena.dword(kSaveExists), name);
}

}  // namespace

/* 0x447a30: the name to save under asked for, the player's own at first; a
 * kind past the four leaves what the last one chose. */
nfs::u32 frontend::pause::askSaveName(App* app, u32 kind)
{
    Arena arena(app);
    arena.setDword(kSaveKind, kind);
    if (kind < std::size(kSaveKinds))
    {
        arena.setDword(kNameQuestion, fe::text(arena, kSaveKinds[kind].text));
        arena.setDword(kWriteSave, kSaveKinds[kind].write);
        arena.setDword(kSaveExists, kSaveKinds[kind].exists);
    }
    arena.setDword(kNameButtons, fe::text(arena, kTextOk));
    arena.setDword(kNameButtons + 4, fe::text(arena, kTextCancel));
    arena.copyString(kSaveName, SETTINGS_ADDRESS(players[0].name));
    return openDialogAnswer(arena, { 1, kNameQuestion, 2, kNameButtons, 0, kSaveName, kSaveNameLength, 0,
                                     menu::id::saveNameAnswered });
}

/* 0x447800, the question whether to write over the file answered: Yes writes
 * and tells how it went, No and Escape ask for another name. */
nfs::u32 frontend::pause::overwriteAnswered(App* app, u32 answer, u32 keepOpen)
{
    Arena arena(app);
    const std::uint32_t focus = fe::dialogFocus(arena);
    arena.setByte(keepOpen, 0);
    if (answer != fe::kDialogEscape && answer != fe::kDialogEnter)
        return 0;
    if (answer == fe::kDialogEscape || focus == 1)
    {
        frontend::pause::askSaveName(app, arena.dword(kSaveKind));
        arena.setByte(keepOpen, 0);
        return 0;
    }
    if (focus != 0)
        return 0;
    const bool written = saveWritten(arena, kSaveName) != 0;
    arena.setDword(kOverwriteResult, kSaveName);
    arena.setDword(kOverwriteResult + 4, fe::text(arena, written ? kTextSaved : kTextNotSaved));
    frontend::dialogs::openMessage(app, nfs::u32(2), kOverwriteResult, kResultTime, answer, nfs::u32(0));
    arena.setByte(keepOpen, 0);
    return 0;
}

/* 0x4478c0, the name dialog answered: a name that stands asks whether to
 * write over it, a new one is written at once. */
nfs::u32 frontend::pause::saveNameAnswered(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    const std::uint32_t focus = fe::dialogFocus(arena);
    arena.setByte(close, 0);
    const nfs::u32 typed = fe::dialogEditText(arena);
    if (answer == fe::kDialogEscape || (answer == fe::kDialogEnter && focus == 1))
    {
        arena.setByte(close, 1);
        return 0;
    }
    if (answer != fe::kDialogEnter || focus != 0 || typed == 0 || arena.byte(typed) == 0)
        return 0;
    if (saveThere(arena, typed) == 0)
    {
        arena.copyString(kSaveName, typed);
        const bool written = saveWritten(arena, typed) != 0;
        const nfs::u32 line = fe::text(arena, written ? kTextSaved : kTextNotSaved);
        arena.setDword(kWrittenResult, line);
        arena.setDword(kWrittenResult + 4, kSaveName);
        frontend::dialogs::openMessage(app, nfs::u32(2), kWrittenResult, kResultTime, answer, nfs::u32(0));
    }
    else
    {
        arena.setDword(kOverwriteQuestion, fe::text(arena, kTextOverwrite));
        arena.setDword(kOverwriteButtons, fe::text(arena, kTextYes));
        arena.setDword(kOverwriteButtons + 4, fe::text(arena, kTextNo));
        arena.copyString(kSaveName, typed);
        fe::openQuestion(arena, { 1, kOverwriteQuestion, 2, kOverwriteButtons, 0, 0, 0, menu::id::overwriteAnswered });
    }
    arena.setByte(close, 0);
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * pause: what it and the display's screens hide
 * ------------------------------------------------------------------------- */

constexpr ArenaString kHideMe[] = {
    { 0x5390ac, "HideMe" },  { 0x5390b4, "HideMeToo" }, { 0x5390c0, "HideMe3" },
    { 0x5390c8, "HideMe4" }, { 0x5390d0, "HideMe5" },   { 0x5390d8, "HideMe6" },
};
// A racer's instruments, and a cop's: part of them the two have in common by
// name but for "Cop", part only his.
constexpr ArenaString kRacerInstruments[] = {
    { 0x5390e0, "mphkphButton" },       { 0x5390f0, "mphkphText" },
    { 0x5390fc, "tachomButton" },       { 0x53910c, "tachomText" },
    { 0x539118, "mapButton" },          { 0x539124, "mapText" },
    { 0x53912c, "splittimeButton" },    { 0x53913c, "splittimeText" },
    { 0x53914c, "opponentNameButton" }, { 0x539160, "opponentNameText" },
    { 0x539174, "opponentListButton" }, { 0x539188, "opponentListText" },
    { 0x53919c, "mirrorButton" },       { 0x5391ac, "mirrorText" },
};
constexpr ArenaString kCopGreyed[] = {
    { 0x5391b8, "splittimeButtonCop" },    { 0x5391cc, "splittimeTextCop" },
    { 0x5391e0, "opponentNameButtonCop" }, { 0x5391f8, "opponentNameTextCop" },
};
constexpr ArenaString kCopInstrumentsFirst[] = {
    { 0x53920c, "mphkphButtonCop" }, { 0x53921c, "mphkphTextCop" },
    { 0x53922c, "tachomButtonCop" }, { 0x53923c, "tachomTextCop" },
    { 0x53924c, "mapButtonCop" },    { 0x53925c, "mapTextCop" },
};
constexpr ArenaString kCopInstrumentsLast[] = {
    { 0x539268, "opponentListButtonCop" }, { 0x539280, "opponentListTextCop" },
    { 0x539294, "mirrorButtonCop" },       { 0x5392a4, "mirrorTextCop" },
};

}  // namespace

/* 0x44c2d0: the six spare items hidden, as far as the screen has them.  The
 * last one found, or 0. */
nfs::u32 frontend::pause::hideSpare(App* app, u32 menu)
{
    Arena arena(app);
    nfs::u32 last = 0;
    for (const ArenaString& codelink : kHideMe)
    {
        Item item = fe::findItem(arena, menu, codelink);
        last = item.address();
        if (!item)
            break;
        item.setHidden(true);
    }
    return last;
}

/* 0x44c360: a cop's display: a racer's instruments hidden, what a cop cannot
 * have greyed out. */
nfs::u32 frontend::pause::hideForCop(App* app, u32 menu)
{
    Arena arena(app);
    nfs::u32 last = 0;
    for (const ArenaString& codelink : kRacerInstruments)
        last = hideItem(arena, menu, codelink);
    for (const ArenaString& codelink : kCopGreyed)
        last = disableItem(arena, menu, codelink);
    return last;
}

/* 0x44c4e0: a racer's display: a cop's items hidden. */
nfs::u32 frontend::pause::hideForRacer(App* app, u32 menu)
{
    Arena arena(app);
    nfs::u32 last = 0;
    for (const ArenaString& codelink : kCopInstrumentsFirst)
        last = hideItem(arena, menu, codelink);
    for (const ArenaString& codelink : kCopGreyed)
        last = hideItem(arena, menu, codelink);
    for (const ArenaString& codelink : kCopInstrumentsLast)
        last = hideItem(arena, menu, codelink);
    return last;
}

namespace
{

/* ---------------------------------------------------------------------------
 * pause: its questions
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kLeaveTo = 0x559268;          // what the Yes hands the menu loop
constexpr std::uint32_t kAnswerRestart = 6;

/* 0x44c610, 0x44c670, 0x4b67b0, a yes or a no: Yes hands the menu loop
 * what `yes` reads, No and Escape close the box. */
template <typename Yes>
nfs::u32 yesOrNoAnswered(Arena& arena, nfs::u32 answer, nfs::u32 close, Yes yes)
{
    const auto closeBox = [&](std::uint8_t value) {
        if (close != 0)
            arena.setByte(close, value);
    };
    if (answer == fe::kDialogEscape)
    {
        closeBox(1);
        return fe::kDialogHandled;
    }
    if (answer != fe::kDialogEnter)
        return 0;
    const std::uint32_t focus = fe::dialogFocus(arena);
    if (focus == 0)
    {
        closeBox(1);
        return yes();
    }
    closeBox(focus == 1 ? 1 : 0);
    return fe::kDialogHandled;
}

constexpr nfs::u32 kLeaveQuestion = 0x664410;    // char*[1]
constexpr nfs::u32 kLeaveButtons = 0x664414;     // char*[2]

}  // namespace

/* 0x44c6d0: "are you sure?" asked for a choice of the quit box, No first. */
nfs::u32 frontend::pause::askLeave(App* app, u32 question, u32 leaveTo)
{
    Arena arena(app);
    arena.setDword(kLeaveTo, leaveTo);
    arena.setDword(kLeaveQuestion, fe::text(arena, question));
    arena.setDword(kLeaveButtons, fe::text(arena, kTextYes));
    arena.setDword(kLeaveButtons + 4, fe::text(arena, kTextNo));
    return openQuestionAnswer(arena, { 1, kLeaveQuestion, 2, kLeaveButtons, 0, 1, 0, menu::id::pauseLeaveAnswered });
}

namespace
{

// The quit box: each button's Yes and its question.
constexpr nfs::u32 kQuitButtonAnswer = 0x662c88; // int[4]; kQuitJustClose closes
constexpr nfs::u32 kQuitButtonQuestion = 0x662c70;
constexpr std::uint32_t kQuitJustClose = 2;
constexpr nfs::u32 kQuitQuestion = 0x66441c;     // char*[1]
constexpr nfs::u32 kQuitButtons = 0x664420;      // char*[up to 4]
constexpr nfs::u32 kNetworkReplayOff = 0x7d36b4;

constexpr std::uint32_t kTextQuit = 0x1db;
constexpr std::uint32_t kTextQuitToPostGame = 0x1dc;
constexpr std::uint32_t kTextQuitToMain = 0x1dd;
constexpr std::uint32_t kTextQuitSplitScreen = 0x1df;
constexpr std::uint32_t kTextQuitToSystem = 0x1ef;
constexpr std::uint32_t kAskQuitToSystem = 0xfc;
constexpr std::uint32_t kAskQuitNetwork = 0x100;
constexpr std::uint32_t kAskQuitSplitScreen = 0x101;
// Are you sure about the race, of its three kinds?
constexpr std::uint32_t kAskQuitRace = 0xfd;
constexpr std::uint32_t kAskQuitSeries = 0xfe;
constexpr std::uint32_t kAskQuitTournament = 0xff;
// What a Yes hands the menu loop.
constexpr std::uint32_t kLeaveToPostGame = 0xc;
constexpr std::uint32_t kLeaveToMain = 0xb;
constexpr std::uint32_t kLeaveToSystem = 0xa;

/* The question to ask before leaving this race, by its kind. */
std::uint32_t askQuitRace(Arena& arena)
{
    const std::uint32_t type = gameSettings(arena).raceType;
    return type == 1 ? kAskQuitSeries : type == 2 ? kAskQuitTournament : kAskQuitRace;
}

}  // namespace

/* 0x44c730, the quit box answered: its button's question, or Cancel. */
nfs::u32 frontend::pause::quitChoiceAnswered(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    const auto closeBox = [&](std::uint8_t value) {
        if (close != 0)
            arena.setByte(close, value);
    };
    nfs::u32 result = 0;
    if (answer == fe::kDialogEscape)
    {
        closeBox(1);
        result = fe::kDialogHandled;
    }
    else if (answer == fe::kDialogEnter)
    {
        result = fe::kDialogHandled;
        const std::uint32_t focus = fe::dialogFocus(arena);
        if (std::int32_t(focus) < 0)
        {
            closeBox(0);
        }
        else if (arena.dword(kQuitButtonAnswer + 4 * focus) == kQuitJustClose)
        {
            closeBox(1);
        }
        else
        {
            frontend::pause::askLeave(app, arena.dword(kQuitButtonQuestion + 4 * focus),
                                              arena.dword(kQuitButtonAnswer + 4 * focus));
            closeBox(0);
        }
    }
    return result;
}

/* 0x44c7b0, Quit clicked on pause: where to, by what kind of a race it is. */
nfs::u32 frontend::pause::onQuitClicked(App* app)
{
    Arena arena(app);
    const bool splitScreen = std::int32_t(gameSettings(arena).playMode) > 1 && arena.word(kNetworkHost) == 0;
    const bool network = std::int32_t(gameSettings(arena).replayMode) >= 2;
    arena.setDword(kQuitQuestion, fe::text(arena, kTextQuit));
    if (network || splitScreen)
    {
        const std::uint32_t first = !network ? kTextQuitSplitScreen
            : arena.dword(kNetworkReplayOff) == 0 ? kTextQuitToPostGame : kTextQuitToMain;
        arena.setDword(kQuitButtons, fe::text(arena, first));
        arena.setDword(kQuitButtons + 4, fe::text(arena, kTextQuitToSystem));
        arena.setDword(kQuitButtons + 8, fe::text(arena, kTextCancel));
        arena.setDword(kQuitButtonAnswer, network ? kLeaveToPostGame : kLeaveToMain);
        arena.setDword(kQuitButtonAnswer + 4, kLeaveToSystem);
        arena.setDword(kQuitButtonAnswer + 8, kQuitJustClose);
        arena.setDword(kQuitButtonQuestion, network ? kAskQuitNetwork : kAskQuitSplitScreen);
        arena.setDword(kQuitButtonQuestion + 4, kAskQuitToSystem);
        fe::openQuestion(arena, { 1, kQuitQuestion, 3, kQuitButtons, 0, 2, 1, menu::id::quitChoiceAnswered });
    }
    else
    {
        const std::uint32_t ask = askQuitRace(arena);
        arena.setDword(kQuitButtons, fe::text(arena, kTextQuitToMain));
        arena.setDword(kQuitButtons + 4, fe::text(arena, kTextQuitToPostGame));
        arena.setDword(kQuitButtons + 8, fe::text(arena, kTextQuitToSystem));
        arena.setDword(kQuitButtons + 12, fe::text(arena, kTextCancel));
        arena.setDword(kQuitButtonAnswer, kLeaveToMain);
        arena.setDword(kQuitButtonAnswer + 4, kLeaveToPostGame);
        arena.setDword(kQuitButtonAnswer + 8, kLeaveToSystem);
        arena.setDword(kQuitButtonAnswer + 12, kQuitJustClose);
        arena.setDword(kQuitButtonQuestion, ask);
        arena.setDword(kQuitButtonQuestion + 4, ask);
        arena.setDword(kQuitButtonQuestion + 8, kAskQuitToSystem);
        fe::openQuestion(arena, { 1, kQuitQuestion, 4, kQuitButtons, 0, 3, 1, menu::id::quitChoiceAnswered });
    }
    return fe::kDialogHandled;
}

namespace
{

constexpr nfs::u32 kRestartQuestion = 0x664434;  // char*[1]
constexpr nfs::u32 kRestartButtons = 0x664438;   // char*[2]
constexpr std::uint32_t kTextRestart = 0x1ea;

}  // namespace

/* 0x44ca10, Restart clicked. */
nfs::u32 frontend::pause::onRestartClicked(App* app)
{
    Arena arena(app);
    arena.setDword(kRestartQuestion, fe::text(arena, kTextRestart));
    arena.setDword(kRestartButtons, fe::text(arena, kTextYes));
    arena.setDword(kRestartButtons + 4, fe::text(arena, kTextNo));
    fe::openQuestion(arena, { 1, kRestartQuestion, 2, kRestartButtons, 0, 0, 0, menu::id::pauseRestartAnswered });
    return fe::kDialogHandled;
}

/* 0x44ca80, Save clicked: the name asked for, of the kind of save the race's
 * type keeps. */
nfs::u32 frontend::pause::onSaveClicked(App* app)
{
    Arena arena(app);
    const std::uint32_t type = gameSettings(arena).raceType;
    if (type == 1)
        frontend::pause::askSaveName(app, nfs::u32(1));
    else if (type == 2)
        frontend::pause::askSaveName(app, nfs::u32(0));
    return fe::kDialogHandled;
}

namespace
{

/* ---------------------------------------------------------------------------
 * pause: as it opens
 * ------------------------------------------------------------------------- */

constexpr ArenaString kSaveGame{ 0x5392b4, "SAVE_GAME" };
constexpr ArenaString kPauseTitle{ 0x5392c0, "pstitle" };
constexpr ArenaString kTitleDash{ 0x5392c8, " - " };
constexpr ArenaString kQuitButton{ 0x5392cc, "PSE_QUITBUTTON" };
constexpr ArenaString kAdvertMenu{ 0x5392dc, "ad" };
constexpr ArenaString kLaunchCarEdit{ 0x5392e0, "PSE_LAUNCHCAREDIT" };
constexpr ArenaString kAiTuner{ 0x5392f4, "PSE_AITUNER" };
constexpr ArenaString kHud{ 0x539300, "Hud" };
constexpr ArenaString kHudFirst{ 0x539304, "Hud_p1" };
constexpr ArenaString kHudSecond{ 0x53930c, "Hud_p2" };
constexpr ArenaString kControlsButton{ 0x539314, "PS_CONTROLS" };
constexpr ArenaString kRestartButton{ 0x539320, "PSE_RESTART" };

constexpr nfs::u32 kPauseTitleText = 0x55926c;
constexpr nfs::u32 kFirstViewRect = 0x7cdac0;
constexpr std::int32_t kWidthForControls = 0x280;
constexpr std::uint16_t kSaveButtonSplitY = 0x104;
constexpr std::uint32_t kNetworkJoined = 2;

constexpr std::uint32_t kTextSaveSeries = 0x490;
constexpr std::uint32_t kTextSaveTournament = 0x491;
constexpr std::uint32_t kTextPaused = 0x1ba;
constexpr std::uint32_t kTextPausedOtherRace = 0x104;

/* The screen's title: the kind of race and "paused", or a word for all others. */
void fillPauseTitle(Arena& arena)
{
    static constexpr std::uint32_t kKinds[] = { 0xd5, 0xd6, 0xd7, 0xdc };
    const std::uint32_t type = gameSettings(arena).raceType;
    if (type >= std::size(kKinds))
    {
        arena.copyString(kPauseTitleText, fe::text(arena, kTextPausedOtherRace));
        return;
    }
    arena.copyString(kPauseTitleText, fe::text(arena, kKinds[type]));
    arena.copyString(kPauseTitleText + arena.length(kPauseTitleText), kTitleDash.address);
    const nfs::u32 paused = fe::text(arena, kTextPaused);
    arena.copyString(kPauseTitleText + arena.length(kPauseTitleText), paused);
}

}  // namespace

/* 0x44cab0, pause as it opens. */
nfs::u32 frontend::pause::onPauseEnter(App* app, u32 menu)
{
    Arena arena(app);
    // A view's rectangle comes back into these two; its width is what counts.
    nfs::u32 rectOther = 0;
    nfs::u32 rectWidth = 0;
    dim(arena);

    if (Item save = fe::findItem(arena, menu, kSaveGame))
    {
        if (gameSettings(arena).playMode != 1)
            itemAt(app, save.address()).y = std::int16_t(kSaveButtonSplitY);
        const std::uint32_t type = gameSettings(arena).raceType;
        if (std::int32_t(gameSettings(arena).playMode) <= 1 && gameSettings(arena).replayMode == 0 && (type == 1 || type == 2))
        {
            const nfs::u32 line = fe::text(arena, type == 1 ? kTextSaveSeries : kTextSaveTournament);
            save.setOnClick(menu::id::pauseSaveClicked);
            save.setText(line);
        }
        else
        {
            retire(save);
        }
    }

    if (Item title = fe::findItem(arena, menu, kPauseTitle))
    {
        fillPauseTitle(arena);
        title.setText(kPauseTitleText);
    }

    // The developer's Quit goes to the advert's menu with no questions asked.
    // That branch does not look whether the screen has the item.
    const bool developer = (arena.byte(kDeveloperFlags) & kDeveloperQuit) != 0;
    Item quit = fe::findItem(arena, menu, kQuitButton);
    if (developer)
        port::record<menu::ButtonItem>(app, quit.address()).nextMenu = kAdvertMenu.address;
    else if (quit)
        quit.setOnClick(menu::id::pauseQuitClicked);

    hideItem(arena, menu, kLaunchCarEdit);
    hideItem(arena, menu, kAiTuner);

    if (gameSettings(arena).playMode == 1)
    {
        hideItem(arena, menu, kHud);
        showItem(arena, menu, kHudFirst);
        showItem(arena, menu, kHudSecond);
    }
    else
    {
        showItem(arena, menu, kHud);
        hideItem(arena, menu, kHudFirst);
        hideItem(arena, menu, kHudSecond);
    }

    if (Item controls = fe::findItem(arena, menu, kControlsButton))
    {
        readRectTo(app, kFirstViewRect, rectOther, rectOther, rectWidth, rectOther);
        controls.setDisabled(gameSettings(arena).playMode == 1 && std::int32_t(rectWidth) < kWidthForControls);
    }

    if (Item restart = fe::findItem(arena, menu, kRestartButton))
    {
        const std::int32_t players = std::int32_t(gameSettings(arena).playMode);
        restart.setOnClick(menu::id::pauseRestartClicked);
        if (players >= 1 && (arena.word(kNetworkHost) == 0 || arena.dword(kNetworkJoin) == kNetworkJoined))
            retire(restart);
        if (std::int32_t(gameSettings(arena).replayMode) >= 2)
            restore(restart);
    }

    frontend::pause::hideSpare(app, menu);
    return 0;
}

/* ---------------------------------------------------------------------------
 * The sliders of the graphics and the display
 * ------------------------------------------------------------------------- */

/* 0x44cf70, the effects' intensity moved. */
nfs::u32 frontend::pause::intensityMoved(App* app, u32 item)
{
    Arena arena(app);
    // The 0xf the game hands the shown test is not read by it.
    const nfs::u32 shown = frontend::loop::shownNow(app, item);
    if (shown == 0)
        return shown;
    gameSettings(arena).alphaIntensity = float(frontend::glue::sliderValue(app, item, nfs::u32(0)));
    // What the game's code has after the slider's value: the slider.
    return item;
}

namespace
{

/* 0x44cfa0 and the five after it, the map's size moved: the slider from 0
 * to 1, the size from 1 to 4. */
nfs::u32 mapSizeMoved(Arena& arena, nfs::u32 item, nfs::u32 scale, float& size)
{
    // As intensityMoved: the 0xf not read, what the code has after the slider's value is the slider.
    const nfs::u32 shown = frontend::loop::shownNow(arena.app(), item);
    if (shown == 0)
        return shown;
    const nfs::Float value = frontend::glue::sliderValue(arena.app(), item, nfs::u32(0));
    FloatMath x87(arena);
    size = float(x87.add(x87.mul(value, x87.load(scale)), nfs::Float(1.0)));
    return item;
}

/* ---------------------------------------------------------------------------
 * psoption, pscntl1
 * ------------------------------------------------------------------------- */

constexpr ArenaString kAudioButton{ 0x539344, "AudioB" };
constexpr ArenaString kForceFeedback{ 0x53934c, "CTRL1_FORCEFEED" };
constexpr ArenaString kDeadZone{ 0x53935c, "CTRL1_DEADZONE" };
constexpr ArenaString kCancelButton{ 0x53936c, "cancel" };

// The players' controls, as pscntl1 found them.
constexpr nfs::u32 kControlsKept = 0x5f3cd0;
constexpr std::uint32_t kControlsBothSize = 0x68;
constexpr std::uint32_t kControlsOneSize = 0x34;
constexpr nfs::u32 kControlsDone = 0x66440c;     // not Cancel
constexpr std::uint8_t kControllerForce = 0x08;

}  // namespace

/* 0x44d120, psoption and psoptn2 as they open. */
nfs::u32 frontend::pause::onOptionsEnter(App* app, u32 menu)
{
    Arena arena(app);
    dim(arena);
    if (Item audio = fe::findItem(arena, menu, kAudioButton))
    {
        if (gameSettings(arena).installIsRemote != 0)
            audio.setDisabled(true);
    }
    return 0;
}

/* 0x44d170, Cancel's key on pscntl1: Enter on it is what cancels. */
nfs::u32 frontend::pause::cancelKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    if (key == 0xd)
        arena.setDword(kControlsDone, 0);
    return nfs::u32(port::buttons::buttonKeyed(app, item, nfs::u32(std::int32_t(std::int16_t(key)))));
}

/* 0x44d190, pscntl1 as it opens: the controls kept for Cancel. */
nfs::u32 frontend::pause::onControlsEnter(App* app, u32 menu)
{
    Arena arena(app);
    dim(arena);
    arena.setDword(kControlsDone, 1);
    const nfs::u32 controls = controls::controlSets(app, gameSettings(arena).playMode);
    ea::moveMemory(app, kControlsKept, controls, kControlsBothSize);
    frontend::menulists::controlsKeptAt(app, kControlsKept);
    Item force = fe::findItem(arena, menu, kForceFeedback);
    if (!(std::uint8_t(gameSettings(arena).devices[0].kind) & kControllerForce) && force)
        force.setDisabled(true);
    Item deadZone = fe::findItem(arena, menu, kDeadZone);
    if (gameSettings(arena).devices[0].kind == 0 && deadZone)
        deadZone.setDisabled(true);
    if (Item cancel = fe::findItem(arena, menu, kCancelButton))
        itemAt(app, cancel.address()).onKey = menu::id::pauseCancelKey;
    return 0;
}

/* 0x44d220, pscntl1 as it closes: the old controls back on Cancel, the new
 * ones taken up otherwise. */
nfs::u32 frontend::pause::onControlsExit(App* app)
{
    Arena arena(app);
    frontend::menulists::waitingBindingPutBack(app);
    const nfs::u32 controls = controls::controlSets(app, gameSettings(arena).playMode);
    if (arena.dword(kControlsDone) == 0)
    {
        const std::uint32_t size = gameSettings(arena).playMode == 1 ? kControlsBothSize : kControlsOneSize;
        ea::moveMemory(app, controls, kControlsKept, size);
        frontend::menulists::controlsPutBack(app);
    }
    else
    {
        controls::forceCarFound(app);
    }
    controls::playersBound(app);
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * psgraph
 * ------------------------------------------------------------------------- */

constexpr ArenaString kPerspective{ 0x539374, "GRAPH_PERSP" };
constexpr ArenaString kTrackLightingText{ 0x539380, "GRAPH_TRACKLIGHTING_TEXT" };
constexpr ArenaString kTrackLighting{ 0x53939c, "GRAPH_TRACKLIGHTING" };
constexpr ArenaString kWidescreenButton{ 0x5393b0, "WIDESCREEN_BUTTON" };
constexpr ArenaString kCarShade{ 0x5393c4, "CARSHADE" };
constexpr ArenaString kIntensitySlider{ 0x5393d0, "SFX_INTENSITY" };
constexpr ArenaString kZBuffer{ 0x5393e0, "Z_BUFFER" };
constexpr ArenaString kProjectedButton{ 0x5393ec, "PROJ_TEX" };
constexpr ArenaString kGraphicsCancel{ 0x5393f8, "PSGRAPH_CANCEL" };

}  // namespace

/* 0x44d270, the screen's shape clicked: the views laid out again, for the
 * first player's kind of car. */
nfs::u32 frontend::pause::onWidescreenClicked(App* app)
{
    Arena arena(app);
    frontend::raceloop::viewsLayout(app, playerIsCop(arena, 0));
    return fe::kDialogHandled;
}

/* 0x44d2a0, psgraph as it opens: the settings kept for Cancel, what the card
 * cannot do greyed out.  Port: the original greys the intensity out on a card
 * without alpha (a probe of 0x7a3a58); here every card has it. */
nfs::u32 frontend::pause::onGraphicsEnter(App* app, u32 menu)
{
    Arena arena(app);
    copySettings(arena, kSettingsKept, SETTINGS_ADDRESS(language));
    dim(arena);
    if (!(arena.byte(kDisplayFlags) & kTrackLightingFlags))
    {
        disableItem(arena, menu, kPerspective);
        if (Item text = fe::findItem(arena, menu, kTrackLightingText))
            retire(text);
        disableItem(arena, menu, kTrackLighting);
    }
    if (Item wide = fe::findItem(arena, menu, kWidescreenButton))
    {
        if (gameSettings(arena).playMode == 1)
            wide.setDisabled(true);
        else
            wide.setOnClick(menu::id::widescreenClicked);
    }
    if (Item shade = fe::findItem(arena, menu, kCarShade))
    {
        if (arena.byte(kDisplayFlags) & kTrackLightingFlags)
            shade.setDisabled(true);
    }
    if (Item intensity = fe::findItem(arena, menu, kIntensitySlider))
    {
        port::record<menu::SliderItem>(app, intensity.address()).values[0] =
            floatBits(float(nfs::Float(gameSettings(arena).alphaIntensity)));
        frontend::glue::sliderSetOnMove(app, intensity.address(), menu::id::pauseIntensityMoved);
    }
    if (Item zBuffer = fe::findItem(arena, menu, kZBuffer))
        zBuffer.setDisabled(arena.dword(kDisplayBuffering) == 0);
    if (Item projected = fe::findItem(arena, menu, kProjectedButton))
        projected.setDisabled(arena.dword(kDisplayBuffering) == 0);
    return 0;
}

/* 0x44d3e0: the projected textures' button by what is on now. */
nfs::u32 frontend::pause::fitProjected(App* app, u32 menu)
{
    Arena arena(app);
    if (Item projected = fe::findItem(arena, menu, kProjectedButton))
        projected.setDisabled(arena.dword(kDisplayBuffering) == 0 || gameSettings(arena).projectedText == 0);
    return 0;
}

/* 0x44d420, psgraph as it closes: Cancel puts the settings back, and the
 * views laid out again if that changes the screen's shape. */
nfs::u32 frontend::pause::onGraphicsExit(App* app, u32 menu)
{
    Arena arena(app);
    if (!closedBy(arena, menu, kGraphicsCancel))
        return 0;
    const bool shapeChanged = arena.dword(kScreenSizeKept) != gameSettings(arena).wideScreen;
    copySettings(arena, SETTINGS_ADDRESS(language), kSettingsKept);
    if (shapeChanged)
    {
        frontend::raceloop::viewsLayout(app, playerIsCop(arena, 0));
    }
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * pshud, pshud1p, pshud2p
 * ------------------------------------------------------------------------- */

constexpr ArenaString kMapScale{ 0x539408, "MAP_SCALE" };
constexpr ArenaString kPosition{ 0x539414, "POSITION" };
constexpr ArenaString kHudCancel{ 0x53943c, "PSHUD_CANCEL" };
// Where POSITION leads: one player's next screen, a cop or a racer, then two's,
// by the first's kind and the second's.
constexpr ArenaString kNextAloneCop{ 0x539420, "ps1pcop" };
constexpr ArenaString kNextAloneRacer{ 0x539428, "ps1prace" };
constexpr ArenaString kNextCopCop{ 0x53944c, "ps2p2c" };
constexpr ArenaString kNextCopRacer{ 0x539454, "ps2p1c2r" };
constexpr ArenaString kNextRacerCop{ 0x539460, "ps2p1r2c" };
constexpr ArenaString kNextRacerRacer{ 0x53946c, "ps2p2r" };

constexpr nfs::u32 kHudShown = 0x791b1c;
constexpr nfs::u32 kFirstIsRacer = 0x677df0;
constexpr nfs::u32 kSecondIsRacer = 0x677df4;

/* Each of the three screens keeps, for each kind of car, four choices in the
 * settings -- 0 the last on its list, otherwise one past its place -- and, while
 * it is up, each one's place on its list.  Those of the first screen's racer are
 * here; the others' stand further on by a stride. */
constexpr nfs::u32 kHudPlacesStride = 8;
constexpr nfs::u32 kHudList1Places = 0x678828;
constexpr std::uint32_t kHudList1Last = 5;
constexpr nfs::u32 kHudList2Places = 0x678840;
constexpr std::uint32_t kHudList2Last = 4;
constexpr nfs::u32 kHudList3Places = 0x678810;
constexpr std::uint32_t kHudList3Last = 3;
constexpr nfs::u32 kHudList4Places = 0x6787f8;
constexpr std::uint32_t kHudList4Last = 2;

/* A screen's map slider: what it moves for each kind of car, what is told of
 * its moves, and the constants its value comes from. */
struct HudScreen
{
    menu::SliderMovedId mapMoved[2];
    nfs::u32 mapBias;        // float, -1
    nfs::u32 mapScale;       // float, a third
};
constexpr HudScreen kHudScreens[] = {
    { { menu::id::mapRacerMoved, menu::id::mapCopMoved }, 0x539434, 0x539438 },
    { { menu::id::mapFirstRacerMoved, menu::id::mapFirstCopMoved }, 0x539474, 0x539478 },
    { { menu::id::mapSecondRacerMoved, menu::id::mapSecondCopMoved }, 0x53947c, 0x539480 },
};

nfs::u32 hudPlaces(nfs::u32 screen, nfs::u32 kind)
{
    return kHudPlacesStride * screen + 4 * kind;
}

/* A choice's place on its list, and a place's choice. */
std::uint32_t placeOf(std::uint32_t choice, std::uint32_t last)
{
    return choice != 0 ? choice - 1 : last;
}

std::uint32_t choiceOf(std::uint32_t place, std::uint32_t last)
{
    return place != last ? place + 1 : 0;
}

/* The three's opening past the kinds: the backdrop, the map's slider, the next
 * screen, and what does not apply to this kind of car hidden. */
void openHud(App* app, Arena& arena, nfs::u32 menu, nfs::u32 screen, nfs::u32 kind,
             nfs::u32 next)
{
    const HudScreen& hud = kHudScreens[screen];
    dim(arena);
    if (Item map = fe::findItem(arena, menu, kMapScale))
    {
        FloatMath x87(arena);
        const nfs::Float biased = x87.add(nfs::Float(gameSettings(arena).hudOf(screen, kind).mapScale), x87.load(hud.mapBias));
        port::record<menu::SliderItem>(app, map.address()).values[0] =
            floatBits(float(x87.mul(biased, x87.load(hud.mapScale))));
        frontend::glue::sliderSetOnMove(app, map.address(), hud.mapMoved[kind]);
    }
    if (Item position = fe::findItem(arena, menu, kPosition))
        port::record<menu::ButtonItem>(app, position.address()).nextMenu = next;
    frontend::pause::hideSpare(app, menu);
    if (kind != 0)
        frontend::pause::hideForCop(app, menu);
    else
        frontend::pause::hideForRacer(app, menu);
}

/* The three's lists set from the choices: all but the first list, which the
 * screens have their own ways with; the fourth choice was read as they opened. */
void placeHudLists(Arena& arena, nfs::u32 screen, nfs::u32 kind, std::uint32_t fourth)
{
    const HudRecord& choices = gameSettings(arena).hudOf(screen, kind);
    const nfs::u32 places = hudPlaces(screen, kind);
    arena.setDword(kHudList2Places + places, placeOf(choices.speedometerForm, kHudList2Last));
    arena.setDword(kHudList3Places + places, placeOf(choices.tachometerForm, kHudList3Last));
    arena.setDword(kHudList4Places + places, placeOf(fourth, kHudList4Last));
}

}  // namespace

/* 0x44d4c0, pshud as it opens. */
nfs::u32 frontend::pause::onHudEnter(App* app, u32 menu)
{
    Arena arena(app);
    copySettings(arena, kSettingsKept, SETTINGS_ADDRESS(language));
    arena.setDword(kHudShown, 1);
    const nfs::u32 kind = playerIsCop(arena, 0);
    const HudRecord& choices = gameSettings(arena).hudOf(0, kind);
    const std::uint32_t fourth = choices.mapStyle;
    arena.setDword(kFirstIsRacer, kind == 0 ? 1 : 0);
    openHud(app, arena, menu, 0, kind, kind != 0 ? kNextAloneCop.address : kNextAloneRacer.address);
    placeHudLists(arena, 0, kind, fourth);
    arena.setDword(kHudList1Places + hudPlaces(0, kind), placeOf(choices.splitTimeForm, kHudList1Last));
    return 0;
}

namespace
{

/* Where POSITION leads from the two players' screens. */
nfs::u32 nextOfTwo(nfs::u32 firstIsCop, nfs::u32 secondIsCop)
{
    if (firstIsCop != 0)
        return secondIsCop != 0 ? kNextCopCop.address : kNextCopRacer.address;
    return secondIsCop != 0 ? kNextRacerCop.address : kNextRacerRacer.address;
}

}  // namespace

/* 0x44d7a0, pshud1p as it opens: the first player's display. */
nfs::u32 frontend::pause::onHud1Enter(App* app, u32 menu)
{
    Arena arena(app);
    copySettings(arena, kSettingsKept, SETTINGS_ADDRESS(language));
    arena.setDword(kHudShown, 1);
    const nfs::u32 first = playerIsCop(arena, 0);
    const nfs::u32 second = playerIsCop(arena, 1);
    const HudRecord& choices = gameSettings(arena).hudOf(1, first);
    const std::uint32_t fourth = choices.mapStyle;
    arena.setDword(kFirstIsRacer, first == 0 ? 1 : 0);
    arena.setDword(kSecondIsRacer, second == 0 ? 1 : 0);
    openHud(app, arena, menu, 1, first, nextOfTwo(first, second));
    placeHudLists(arena, 1, first, fourth);
    arena.setDword(kHudList1Places + hudPlaces(1, first), placeOf(choices.splitTimeForm, kHudList1Last));
    return 0;
}

/* 0x44dad0, pshud2p as it opens: the second player's.  port: its first list's
 * place is its own choice's; the original counts it from pshud1p's, and stores
 * that as the second player's as the screen closes. */
nfs::u32 frontend::pause::onHud2Enter(App* app, u32 menu)
{
    Arena arena(app);
    copySettings(arena, kSettingsKept, SETTINGS_ADDRESS(language));
    arena.setDword(kHudShown, 1);
    const nfs::u32 first = playerIsCop(arena, 0);
    const nfs::u32 second = playerIsCop(arena, 1);
    const HudRecord& choices = gameSettings(arena).hudOf(2, second);
    const std::uint32_t fourth = choices.mapStyle;
    arena.setDword(kFirstIsRacer, first == 0 ? 1 : 0);
    arena.setDword(kSecondIsRacer, second == 0 ? 1 : 0);
    openHud(app, arena, menu, 2, second, nextOfTwo(first, second));
    placeHudLists(arena, 2, second, fourth);
    arena.setDword(kHudList1Places + hudPlaces(2, second), placeOf(choices.splitTimeForm, kHudList1Last)); /* port */
    return 0;
}

namespace
{

/* 0x44d670, 0x44d9a0, 0x44dcd0, a display's screen as it closes: its
 * lists' places back into choices for `player`'s kind of car, and Cancel puts
 * the settings back over them. */
nfs::u32 onHudExit(Arena& arena, nfs::u32 menu, nfs::u32 screen, nfs::u32 player)
{
    const nfs::u32 kind = playerIsCop(arena, player);
    HudRecord& choices = gameSettings(arena).hudOf(screen, kind);
    const nfs::u32 places = hudPlaces(screen, kind);
    choices.speedometerForm = choiceOf(arena.dword(kHudList2Places + places), kHudList2Last);
    choices.tachometerForm = choiceOf(arena.dword(kHudList3Places + places), kHudList3Last);
    choices.mapStyle = choiceOf(arena.dword(kHudList4Places + places), kHudList4Last);
    choices.splitTimeForm = choiceOf(arena.dword(kHudList1Places + places), kHudList1Last);
    // port: Cancel's settings back before the panes are made from them; the code made them from the ones cancelled.
    if (closedBy(arena, menu, kHudCancel))
        copySettings(arena, SETTINGS_ADDRESS(language), kSettingsKept);
    port::hud::hudPaneSetOf(arena.app(), player);
    return 0;
}

/* ---------------------------------------------------------------------------
 * pscamera
 * ------------------------------------------------------------------------- */

constexpr ArenaString kCameraEscape{ 0x53a7ec, "escape" };
constexpr ArenaString kCameraAssists{ 0x53a7f4, "assists" };
constexpr ArenaString kCameraCancel{ 0x53a7fc, "CANCEL_CAMERA_OPTIONS" };

// The cameras the four keys hold, and those pscamera found.
constexpr nfs::u32 kCamera1Kept = 0x6788fc, kCamera2Kept = 0x6788f4, kCamera3Kept = 0x6788f8, kCamera4Kept = 0x6788f0;
constexpr nfs::u32 kCameraQuestion = 0x678930;   // char*[1]
constexpr nfs::u32 kCameraButtons = 0x678928;    // char*[2]
constexpr nfs::u32 kCameraMode = 0x5e1054;

constexpr std::uint32_t kTextSameCamera = 0x1da;
constexpr std::uint32_t kTextAssists = 0x196;
constexpr std::uint32_t kMenuBack = 3;

}  // namespace

/* 0x45d770, the question about two keys on one camera answered: Ok takes each
 * camera off all keys but its first, and leaves. */
nfs::u32 frontend::pause::cameraAnswered(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    arena.setByte(close, 0);
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(close, 1);
        return 0;
    }
    if (answer != fe::kDialogEnter)
        return 0;
    arena.setByte(close, 1);
    if (fe::dialogFocus(arena) != 0)
        return 0;
    nfs::u32* const views = gameSettings(arena).cameraViewsChosen;
    const auto clearSame = [](nfs::u32& later, const nfs::u32& earlier) {
        if (later == earlier)
            later = 0;
    };
    clearSame(views[1], views[0]);
    clearSame(views[2], views[0]);
    clearSame(views[3], views[0]);
    clearSame(views[2], views[1]);
    clearSame(views[3], views[1]);
    clearSame(views[3], views[2]);
    return kMenuBack;
}

/* 0x45d840, pscamera's way out: it asks if two keys hold one camera. */
nfs::u32 frontend::pause::cameraKey(App* app)
{
    Arena arena(app);
    const nfs::u32* const views = gameSettings(arena).cameraViewsChosen;
    const auto same = [](nfs::u32 a, nfs::u32 b) {
        return a != 0 && a == b;
    };
    if (!same(views[0], views[1]) && !same(views[0], views[2]) && !same(views[0], views[3])
        && !same(views[1], views[2]) && !same(views[1], views[3]) && !same(views[2], views[3]))
        return kMenuBack;
    arena.setDword(kCameraQuestion, fe::text(arena, kTextSameCamera));
    arena.setDword(kCameraButtons, fe::text(arena, kTextOk));
    arena.setDword(kCameraButtons + 4, fe::text(arena, kTextCancel));
    fe::openQuestion(arena, { 1, kCameraQuestion, 2, kCameraButtons, 0, 1, 0, menu::id::cameraAnswered });
    return fe::kDialogHandled;
}

/* 0x45d920, pscamera as it opens: the cameras kept for Cancel. */
nfs::u32 frontend::pause::onCameraEnter(App* app, u32 menu)
{
    Arena arena(app);
    dim(arena);
    arena.setDword(kCamera1Kept, gameSettings(arena).cameraViewsChosen[0]);
    arena.setDword(kCamera2Kept, gameSettings(arena).cameraViewsChosen[1]);
    arena.setDword(kCamera3Kept, gameSettings(arena).cameraViewsChosen[2]);
    arena.setDword(kCamera4Kept, gameSettings(arena).cameraViewsChosen[3]);
    if (Item escape = fe::findItem(arena, menu, kCameraEscape))
        escape.setOnClick(menu::id::cameraClicked);
    if (Item assists = fe::findItem(arena, menu, kCameraAssists))
        assists.setText(fe::text(arena, kTextAssists));
    return 0;
}

/* 0x45d9a0: at least one camera to look from. */
nfs::u32 frontend::pause::ensureSomeCamera(App* app)
{
    Arena arena(app);
    if (gameSettings(arena).cameraViewsChosen[0] == 0 && gameSettings(arena).cameraViewsChosen[1] == 0 && gameSettings(arena).cameraViewsChosen[2] == 0
        && gameSettings(arena).cameraViewsChosen[3] == 0)
        gameSettings(arena).cameraViewsChosen[0] = 1;
    return 0;
}

/* 0x45d9e0, pscamera as it closes: Cancel puts them back; otherwise the race
 * takes them up at once. */
nfs::u32 frontend::pause::onCameraExit(App* app, u32 menu)
{
    Arena arena(app);
    if (closedBy(arena, menu, kCameraCancel))
    {
        gameSettings(arena).cameraViewsChosen[0] = arena.dword(kCamera1Kept);
        gameSettings(arena).cameraViewsChosen[1] = arena.dword(kCamera2Kept);
        gameSettings(arena).cameraViewsChosen[2] = arena.dword(kCamera3Kept);
        gameSettings(arena).cameraViewsChosen[3] = arena.dword(kCamera4Kept);
        return 0;
    }
    load::cameraViewsSet(app);
    carstate::cycleBuilt(arena.app());
    carstate::modeRemembered(arena.app(), 0, arena.dword(kCameraMode));
    carstate::modeRemembered(arena.app(), 1, arena.dword(kCameraMode));
    if (arena.dword(kInRace) != 0)
    {
        carstate::cameraModePut(arena.app(), 0, arena.dword(kCameraMode));
        if (gameSettings(arena).playMode == 1)
        {
            carstate::cameraModePut(arena.app(), 1, arena.dword(kCameraMode));
        }
    }
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * quitto
 * ------------------------------------------------------------------------- */

constexpr ArenaString kQuitReplay{ 0x53ff1c, "PSE_QUITREPLAY" };
constexpr ArenaString kQuitToPost{ 0x53ff2c, "PSE_QUITTOPOST" };
constexpr ArenaString kQuitToMain{ 0x53ff3c, "PSE_QUITTOMAIN" };
constexpr ArenaString kQuitToSystem{ 0x53ff4c, "PSE_QUITTOSYSTEM" };

constexpr nfs::u32 kQuitToLeaveTo = 0x55fdc8;
constexpr nfs::u32 kQuitToQuestion = 0x7a3be0;   // char*[1]
constexpr nfs::u32 kQuitToButtons = 0x7a3be4;    // char*[2]

}  // namespace

/* 0x4b6810: "are you sure?" for a button of quitto. */
nfs::u32 frontend::pause::quitToAsk(App* app, u32 question, u32 leaveTo)
{
    Arena arena(app);
    arena.setDword(kQuitToLeaveTo, leaveTo);
    arena.setDword(kQuitToQuestion, fe::text(arena, question));
    arena.setDword(kQuitToButtons, fe::text(arena, kTextYes));
    arena.setDword(kQuitToButtons + 4, fe::text(arena, kTextNo));
    return openQuestionAnswer(arena, { 1, kQuitToQuestion, 2, kQuitToButtons, 0, 0, 0, menu::id::quitToAnswered });
}

/* 0x4b6930, quitto as it opens: a network race has the one way back, any
 * other the two. */
nfs::u32 frontend::pause::onQuitToEnter(App* app, u32 menu)
{
    Arena arena(app);
    const auto offer = [&](const ArenaString& codelink, menu::ButtonClickId onClick) {
        if (Item item = fe::findItem(arena, menu, codelink))
        {
            item.setOnClick(onClick);
            restore(item);
        }
    };
    const auto withhold = [&](const ArenaString& codelink) {
        if (Item item = fe::findItem(arena, menu, codelink))
            retire(item);
    };
    if (gameSettings(arena).replayMode != 0)
    {
        offer(kQuitReplay, menu::id::quitToReplayClicked);
        withhold(kQuitToPost);
        withhold(kQuitToMain);
    }
    else
    {
        withhold(kQuitReplay);
        offer(kQuitToPost, menu::id::quitToPostClicked);
        offer(kQuitToMain, menu::id::quitToMainClicked);
    }
    if (Item system = fe::findItem(arena, menu, kQuitToSystem))
        system.setOnClick(menu::id::quitToSystemClicked);
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The race's views: their rectangles and the corners of what is drawn over them
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kFullRect = 0x7cda60;         // four ints
constexpr nfs::u32 kOnePlayerRect = 0x7cda90;
constexpr nfs::u32 kTwoPlayersRect = 0x7cdb98;

}  // namespace

/* 0x4be3d0: the full rectangle and the view's -- for one player the first's
 * across, for two its own -- into the corners of the quads drawn over the
 * screen, as floats. */
nfs::u32 frontend::pause::fillViewQuads(App* app)
{
    Arena arena(app);
    const std::int32_t left = std::int32_t(arena.dword(kFullRect));
    const std::int32_t top = std::int32_t(arena.dword(kFullRect + 4));
    const std::int32_t right = std::int32_t(arena.dword(kFullRect + 8));
    const std::int32_t bottom = std::int32_t(arena.dword(kFullRect + 0xc));
    std::int32_t viewLeft, viewRight, viewTop, viewBottom;
    if (gameSettings(arena).playMode == 1)
    {
        viewLeft = std::int32_t(arena.dword(kOnePlayerRect));
        viewRight = std::int32_t(arena.dword(kOnePlayerRect + 8) + nfs::u32(viewLeft));
        viewTop = top;
        viewBottom = bottom;
    }
    else
    {
        viewLeft = std::int32_t(arena.dword(kTwoPlayersRect));
        viewRight = std::int32_t(arena.dword(kTwoPlayersRect + 8) + nfs::u32(viewLeft));
        viewTop = std::int32_t(arena.dword(kTwoPlayersRect + 4));
        viewBottom = std::int32_t(arena.dword(kTwoPlayersRect + 0xc) + nfs::u32(viewTop));
    }
    const auto setCorners = [&](std::int32_t value, std::initializer_list<nfs::u32> corners) {
        for (const nfs::u32 at : corners)
            arena.setFloat(at, float(FloatMath::integer(value)));
    };
    setCorners(left, { 0x55fed4, 0x55ffd4 });
    setCorners(top, { 0x55fed8, 0x55fef8 });
    setCorners(right, { 0x55ff34, 0x560034 });
    setCorners(bottom, { 0x55ffd8, 0x55fff8, 0x560018, 0x560038 });
    setCorners(viewLeft, { 0x55fef4, 0x55ff54, 0x55ff94, 0x55fff4 });
    setCorners(viewRight, { 0x55ff14, 0x55ff74, 0x55ffb4, 0x560014 });
    setCorners(viewTop, { 0x55ff58, 0x55ff78 });
    setCorners(viewBottom, { 0x55ff98, 0x55ffb8 });
    const nfs::u32 corner = arena.dword(0x55fef8);
    arena.setDword(0x55ff18, corner);
    arena.setDword(0x55ff38, corner);
    return corner;
}

namespace
{

/* 0x4beb00, 0x4beb40: a rectangle's first or second half set. */
void setRectHalf(Arena& arena, nfs::u32 half, nfs::u32 a, nfs::u32 b, nfs::u32 c, nfs::u32 d)
{
    arena.setDword(half, a);
    arena.setDword(half + 4, b);
    arena.setDword(half + 8, c);
    arena.setDword(half + 0xc, d);
}

}  // namespace

/* 0x4beb20: a rectangle read, each of its four through a pointer. */
nfs::u32 frontend::pause::readRect(App* app, u32 rect, u32 a, u32 b, u32 c, u32 d)
{
    Arena arena(app);
    arena.setDword(a, arena.dword(rect));
    arena.setDword(b, arena.dword(rect + 4));
    arena.setDword(c, arena.dword(rect + 8));
    const nfs::u32 last = arena.dword(rect + 0xc);
    arena.setDword(d, last);
    return last;
}

/* The same into C++ variables. */
nfs::u32 frontend::pause::readRectTo(App* app, u32 rect, u32& a, u32& b, u32& c, u32& d)
{
    a = arena::at(app, rect);
    b = arena::at(app, rect + 4);
    c = arena::at(app, rect + 8);
    const nfs::u32 last = arena::at(app, rect + 0xc);
    d = last;
    return last;
}

/* The functions whose body another shares: each its core, the body with what is its own. */

/* The saves: whether one of a kind stands (keptExists), one written (writeSave). */
nfs::u32 frontend::pause::writeSeriesSave(App* app, u32 name)
{
    return writeSave(app, name, kSeriesPath);
}

nfs::u32 frontend::pause::ghostExists(App* app, u32 name)
{
    return keptExists(app, name, kGhostExtension);
}

nfs::u32 frontend::pause::writeTournamentSave(App* app, u32 name)
{
    return writeSave(app, name, kTournamentPath);
}

nfs::u32 frontend::pause::tournamentSaveExists(App* app, u32 name)
{
    return keptExists(app, name, kTournamentExtension);
}

nfs::u32 frontend::pause::replayExists(App* app, u32 name)
{
    return keptExists(app, name, kReplayExtension);
}

/* A yes or a no answered (yesOrNoAnswered), with what the Yes hands the menu loop. */
nfs::u32 frontend::pause::leaveAnswered(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    return yesOrNoAnswered(arena, answer, close, [&] { return arena.dword(kLeaveTo); });
}

nfs::u32 frontend::pause::restartAnswered(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    return yesOrNoAnswered(arena, answer, close, [] { return kAnswerRestart; });
}

nfs::u32 frontend::pause::quitToAnswered(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    return yesOrNoAnswered(arena, answer, close, [&] { return arena.dword(kQuitToLeaveTo); });
}

/* The map's size moved (mapSizeMoved): the constant its value is scaled by, the size it sets. */
nfs::u32 frontend::pause::mapCopMoved(App* app, u32 item)
{
    Arena arena(app);
    return mapSizeMoved(arena, item, 0x53932c, gameSettings(arena).hud[1].mapScale);
}

nfs::u32 frontend::pause::mapRacerMoved(App* app, u32 item)
{
    Arena arena(app);
    return mapSizeMoved(arena, item, 0x539330, gameSettings(arena).hud[0].mapScale);
}

nfs::u32 frontend::pause::mapFirstCopMoved(App* app, u32 item)
{
    Arena arena(app);
    return mapSizeMoved(arena, item, 0x539334, gameSettings(arena).hud[3].mapScale);
}

nfs::u32 frontend::pause::mapFirstRacerMoved(App* app, u32 item)
{
    Arena arena(app);
    return mapSizeMoved(arena, item, 0x539338, gameSettings(arena).hud[2].mapScale);
}

nfs::u32 frontend::pause::mapSecondCopMoved(App* app, u32 item)
{
    Arena arena(app);
    return mapSizeMoved(arena, item, 0x53933c, gameSettings(arena).hud[5].mapScale);
}

nfs::u32 frontend::pause::mapSecondRacerMoved(App* app, u32 item)
{
    Arena arena(app);
    return mapSizeMoved(arena, item, 0x539340, gameSettings(arena).hud[4].mapScale);
}

/* A display's screen as it closes (onHudExit): which screen, whose kind of car. */
nfs::u32 frontend::pause::hudExit(App* app, u32 menu)
{
    Arena arena(app);
    return onHudExit(arena, menu, 0, 0);
}

nfs::u32 frontend::pause::hud1Exit(App* app, u32 menu)
{
    Arena arena(app);
    return onHudExit(arena, menu, 1, 0);
}

nfs::u32 frontend::pause::hud2Exit(App* app, u32 menu)
{
    Arena arena(app);
    return onHudExit(arena, menu, 2, 1);
}

/* quitto's buttons: "are you sure?" about where each goes. */
nfs::u32 frontend::pause::quitToReplay(App* app)
{
    Arena arena(app);
    frontend::pause::quitToAsk(app, kAskQuitNetwork, kLeaveToPostGame);
    return fe::kDialogHandled;
}

nfs::u32 frontend::pause::quitToPost(App* app)
{
    Arena arena(app);
    frontend::pause::quitToAsk(app, askQuitRace(arena), kLeaveToPostGame);
    return fe::kDialogHandled;
}

nfs::u32 frontend::pause::quitToMain(App* app)
{
    Arena arena(app);
    frontend::pause::quitToAsk(app, askQuitRace(arena), kLeaveToMain);
    return fe::kDialogHandled;
}

nfs::u32 frontend::pause::quitToSystem(App* app)
{
    Arena arena(app);
    frontend::pause::quitToAsk(app, kAskQuitToSystem, kLeaveToSystem);
    return fe::kDialogHandled;
}

/* A rectangle's first or second half set (setRectHalf). */
nfs::u32 frontend::pause::setRectFirst(App* app, u32 rect, u32 a, u32 b, u32 c, u32 d)
{
    Arena arena(app);
    setRectHalf(arena, rect, a, b, c, d);
    return rect;
}

nfs::u32 frontend::pause::setRectSecond(App* app, u32 rect, u32 a, u32 b, u32 c, u32 d)
{
    Arena arena(app);
    setRectHalf(arena, rect + 0x10, a, b, c, d);
    return rect;
}

}
