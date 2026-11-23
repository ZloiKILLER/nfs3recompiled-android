#ifndef NFS3HP_MENU_HANDLERS_H
#define NFS3HP_MENU_HANDLERS_H

#include <lib/app.h>
#include <game_thread.h>

#include <cstdint>

/* The menus' handlers by ID: what a screen or an item does as it opens, closes, is drawn, keyed,
 * clicked, moved -- C++ functions in a registry, found by an ID the menus' records keep.
 *
 * A record field that held the address of a function of the game's (a screen's onEnter, an item's
 * onKey, a button's onClick, a slider's function, a dialog's callback ...) holds an ID instead, in
 * the same 32-bit word, the records' layout unchanged:
 *
 *   0xF0000000 | kind << 16 | index
 *
 * never 0 and never a code address (0x401000..0x533fff), its kind readable in a dump.  The kind
 * says what the handler is for and so what it is handed (Signature<K> below); the index is its place
 * in that kind's table.  The IDs of the handlers the game has are named in menu::id (the exe's
 * tables', named by their screen or widget; the rest by what they do); a mod adds its own (add) or
 * puts its function in place of one the game has, keeping the one it replaces to call (replace).
 *
 * The exe's tables of handlers -- the screens' by name (0x555c48), the widgets' templates (from
 * 0x556d5c, before the widgets' registry 0x557a84) and the languages' character tests (0x558c7c) --
 * hold IDs from the moment the menus are first loaded (tablesConverted), so every screen and item
 * starts with IDs.  The screens' own code writes IDs (menu::id) only.  Nothing is ever called by
 * address: a word that is no ID, or an ID with no handler, is reported ("[MENU] no handler") and
 * does nothing.
 *
 * A handler runs as the game's function ran: eax its result. */
namespace nfs3hp
{
namespace menu
{

using nfs::App;
using nfs::u32;

/* What a handler is for: which record field holds it, and what it is handed. */
enum class Kind : u32
{
    ScreenLoad = 1,   // Screen::onLoad (+0x00): once after the menus are loaded; none in the game
    ScreenEnter,      // Screen::onEnter (+0x08): the screen opening; the result is the loop's
    ScreenExit,       // Screen::onExit (+0x0c): the screen closing
    ScreenFrame,      // Screen::onFrame (+0x10): each pass of the loop; nonzero leaves the screen
    ItemShow,         // Item::onShow (+0x24): its screen opening
    ItemHide,         // Item::onHide (+0x28): its screen closing
    ItemDraw,         // Item::onDraw (+0x2c): drawn; the last nonzero is the loop's
    ItemKey,          // Item::onKey (+0x30): a key for the selected item; 0 not taken, 2 taken
    ItemShown,        // Item::onShown (+0x34): laid out, its screen up
    ItemPass,         // Item::onPass (+0x38): each pass; 3 or 4 ends the pass
    ButtonClick,      // ButtonItem::onClick (+0x64): the button pressed; its answer the key's
    RectOver,         // RectItem::over (+0x54): drawn over the rectangle
    SelectTold,       // SelectItem::told (+0x74): a select list's line chosen
    SliderMoved,      // SliderItem::changed (+0x78): the slider's value moved
    ListChosen,       // ListBoxItem::choose (+0x44): a list's line chosen with the pointer; none in the game
    FieldChanged,     // the ed* fields' changed (+0x6c, +0x50, +0x60, +0x74): none in the game
    DialogAnswer,     // the dialog's callback (0x558b18): a key answered it
    SaveWrite,        // the pause screens' save written (0x5591cc), by its name
    SaveExists,       // whether a save of that name is there (0x5591d0)
    CharTest,         // a language's test of a character or a line (0x558c7c)
};
constexpr u32 kKindCount = u32(Kind::CharTest) + 1;

constexpr u32 kIdTag = 0xf0000000;
constexpr u32 makeId(Kind kind, u32 index)
{
    return kIdTag | u32(kind) << 16 | (index & 0xffff);
}
constexpr bool isId(u32 value)
{
    return (value & 0xf0000000) == kIdTag;
}
constexpr Kind kindOf(u32 id)
{
    return Kind((id >> 16) & 0xfff);
}
constexpr u32 indexOf(u32 id)
{
    return id & 0xffff;
}

/* An ID of a handler of kind K: the word a record keeps (it converts to u32). */
template <Kind K>
struct Id
{
    u32 value;
    constexpr operator u32() const { return value; }
};

/* What a handler of each kind is handed (besides the App and the thread), and gives back: eax, as
 * the game's function left it (what the caller does with it is said at Kind). */
template <Kind K>
struct Signature;
// The screen record's address.
template <> struct Signature<Kind::ScreenLoad> { using Fn = u32 (*)(App* app, u32 menu); };
template <> struct Signature<Kind::ScreenEnter> { using Fn = u32 (*)(App* app, u32 menu); };
// `action`: how it was left (the loop's action: 5 to the button's nextmenu, 4 back to the first, 13
// the game suspended, ...).  No handler of the game's reads it.
template <> struct Signature<Kind::ScreenExit> { using Fn = u32 (*)(App* app, u32 menu, u32 action); };
template <> struct Signature<Kind::ScreenFrame> { using Fn = u32 (*)(App* app, u32 menu); };
// The item record's address.
template <> struct Signature<Kind::ItemShow> { using Fn = u32 (*)(App* app, u32 item); };
template <> struct Signature<Kind::ItemHide> { using Fn = u32 (*)(App* app, u32 item); };
// `selected`: 1 when it is the screen's selected item.
template <> struct Signature<Kind::ItemDraw> { using Fn = u32 (*)(App* app, u32 item, u32 selected); };
// `menu` the screen; `key` as the loop reads it (ASCII, or a scan code in the high byte), widened
// from 16 bits with its sign; 0x0d also for the Escape button.
template <> struct Signature<Kind::ItemKey> { using Fn = u32 (*)(App* app, u32 item, u32 menu, u32 key); };
template <> struct Signature<Kind::ItemShown> { using Fn = u32 (*)(App* app, u32 item); };
template <> struct Signature<Kind::ItemPass> { using Fn = u32 (*)(App* app, u32 item); };
template <> struct Signature<Kind::ButtonClick> { using Fn = u32 (*)(App* app, u32 button); };
template <> struct Signature<Kind::RectOver> { using Fn = u32 (*)(App* app, u32 rect); };
template <> struct Signature<Kind::SelectTold> { using Fn = u32 (*)(App* app, u32 list, u32 line); };
template <> struct Signature<Kind::SliderMoved> { using Fn = u32 (*)(App* app, u32 slider); };
template <> struct Signature<Kind::ListChosen> { using Fn = u32 (*)(App* app, u32 list, u32 line); };
template <> struct Signature<Kind::FieldChanged> { using Fn = u32 (*)(App* app, u32 field); };
// `answer` 1 (Enter or a click) or 3 (Escape); `keepUp` the address of a byte, 1, that the
// callback clears to keep the dialog up.  The result goes on to the loop, 2 as 0 (the key spent).
template <> struct Signature<Kind::DialogAnswer> { using Fn = u32 (*)(App* app, u32 answer, u32 keepUp); };
// `name` the save's name (the game's string).
template <> struct Signature<Kind::SaveWrite> { using Fn = u32 (*)(App* app, u32 name); };
template <> struct Signature<Kind::SaveExists> { using Fn = u32 (*)(App* app, u32 name); };
// `value` a character (its low byte) or a line's address, as the table's column has it: nonzero
// in al when it passes.
template <> struct Signature<Kind::CharTest> { using Fn = u32 (*)(App* app, u32 value); };

template <Kind K>
using Fn = typename Signature<K>::Fn;

using ScreenLoadId = Id<Kind::ScreenLoad>;
using ScreenEnterId = Id<Kind::ScreenEnter>;
using ScreenExitId = Id<Kind::ScreenExit>;
using ScreenFrameId = Id<Kind::ScreenFrame>;
using ItemShowId = Id<Kind::ItemShow>;
using ItemHideId = Id<Kind::ItemHide>;
using ItemDrawId = Id<Kind::ItemDraw>;
using ItemKeyId = Id<Kind::ItemKey>;
using ItemShownId = Id<Kind::ItemShown>;
using ItemPassId = Id<Kind::ItemPass>;
using ButtonClickId = Id<Kind::ButtonClick>;
using RectOverId = Id<Kind::RectOver>;
using SelectToldId = Id<Kind::SelectTold>;
using SliderMovedId = Id<Kind::SliderMoved>;
using ListChosenId = Id<Kind::ListChosen>;
using FieldChangedId = Id<Kind::FieldChanged>;
using DialogAnswerId = Id<Kind::DialogAnswer>;
using SaveWriteId = Id<Kind::SaveWrite>;
using SaveExistsId = Id<Kind::SaveExists>;
using CharTestId = Id<Kind::CharTest>;

/* ---- Calling them ----
 *
 * `handler` is the word the record holds: an ID of that kind.  Each runs the handler and gives
 * its eax back.  A handler not found (0, an ID of another kind or none, any other word) is reported
 * once and gives 0, nothing called. */
u32 onLoad(App* app, u32 handler, u32 menu);
u32 onEnter(App* app, u32 handler, u32 menu);
u32 onExit(App* app, u32 handler, u32 menu, u32 action);
u32 onFrame(App* app, u32 handler, u32 menu);
u32 onShow(App* app, u32 handler, u32 item);
u32 onHide(App* app, u32 handler, u32 item);
u32 onDraw(App* app, u32 handler, u32 item, u32 selected);
u32 onKey(App* app, u32 handler, u32 item, u32 menu, u32 key);
u32 onShown(App* app, u32 handler, u32 item);
u32 onPass(App* app, u32 handler, u32 item);
u32 onClick(App* app, u32 handler, u32 button);
u32 onRectOver(App* app, u32 handler, u32 rect);
u32 onSelectTold(App* app, u32 handler, u32 list, u32 line);
u32 onSliderMoved(App* app, u32 handler, u32 slider);
u32 onListChosen(App* app, u32 handler, u32 list, u32 line);
u32 onFieldChanged(App* app, u32 handler, u32 field);
u32 onDialogAnswer(App* app, u32 handler, u32 answer, u32 keepUp);
u32 saveWrite(App* app, u32 handler, u32 name);
u32 saveExists(App* app, u32 handler, u32 name);
u32 charTest(App* app, u32 handler, u32 value);

/* ---- The registry ---- */

namespace detail
{
using Erased = void (*)();
u32 added(Kind kind, const char* name, Erased fn);
Erased replaced(u32 id, Erased fn);
Erased found(Kind kind, u32 handler);
}  // namespace detail

/* A handler of the port's or a mod's own: its new ID (to write into a record).  Call it as the
 * application is built (nfs3hp_main.cpp's install functions), before the game runs. */
template <Kind K>
Id<K> add(const char* name, Fn<K> fn)
{
    return Id<K>{detail::added(K, name, reinterpret_cast<detail::Erased>(fn))};
}

/* `fn` in the place of the handler `id` (the game's, say): every record holding `id` runs `fn` from now on.  The function it replaces, for `fn` to call before or after its
 * own (null when `id` has none). */
template <Kind K>
Fn<K> replace(Id<K> id, Fn<K> fn)
{
    return reinterpret_cast<Fn<K>>(detail::replaced(id.value, reinterpret_cast<detail::Erased>(fn)));
}

/* The function a record's word `handler` (an ID of kind K) runs; null for none. */
template <Kind K>
Fn<K> handlerOf(u32 handler)
{
    return reinterpret_cast<Fn<K>>(detail::found(K, handler));
}

/* A handler's name, from its ID ("?" for none) -- for logs. */
const char* nameOf(u32 handler);

/* The exe's tables of handlers -- the screens' by name, the widgets' templates, the languages'
 * character tests -- turned from the game's addresses into IDs, in place (port::menus calls it as
 * the menus are loaded; again changes nothing).  The only place an address of the game's is mapped
 * to an ID (each put<Kind>'s address argument is read here and nowhere else). */
void tablesConverted(App* app);

/* ---- The game's handlers, by name ----
 *
 * The exe's tables' handlers are named by their screen (the first in the table but a pause
 * screen's, the others in the comment) or by their widget and what they are for; the ones the
 * screens' code writes, by what they do.  Each comment has the game's address and the core it
 * runs. */
namespace id
{
// A screen opening (+0x08; the screens' table 0x555c48, by name).
constexpr ScreenEnterId car1Enter{makeId(Kind::ScreenEnter, 0)};  // 0x426d60 car1: frontend::cars::car1Enter
constexpr ScreenEnterId car2Enter{makeId(Kind::ScreenEnter, 1)};  // 0x426ef0 car2: frontend::cars::car2Enter
constexpr ScreenEnterId opponentEnter{makeId(Kind::ScreenEnter, 2)};  // 0x4272a0 opponent: frontend::cars::opponentEnter
constexpr ScreenEnterId cedbasicEnter{makeId(Kind::ScreenEnter, 3)};  // 0x428360 cedbasic: frontend::cars::tuningEnter
constexpr ScreenEnterId audfeedEnter{makeId(Kind::ScreenEnter, 4)};  // 0x4374b0 audfeed: frontend::options::onFeedEnter
constexpr ScreenEnterId funkeysEnter{makeId(Kind::ScreenEnter, 5)};  // 0x437600 funkeys: frontend::options::funkeysEnter
constexpr ScreenEnterId hardkeysEnter{makeId(Kind::ScreenEnter, 6)};  // 0x4377d0 hardkeys: frontend::options::hardkeysEnter
constexpr ScreenEnterId audioEnter{makeId(Kind::ScreenEnter, 7)};  // 0x437e00 psaudio, audio: frontend::options::onAudioEnter
constexpr ScreenEnterId control1Enter{makeId(Kind::ScreenEnter, 8)};  // 0x43d4d0 control1: frontend::options::onControlsEnter
constexpr ScreenEnterId mainmultEnter{makeId(Kind::ScreenEnter, 9)};  // 0x440470 mainmult: frontend::mainmenu::multiEnter
constexpr ScreenEnterId connectEnter{makeId(Kind::ScreenEnter, 10)};  // 0x4405c0 connect: frontend::connect::connectEnter
constexpr ScreenEnterId ipxEnter{makeId(Kind::ScreenEnter, 11)};  // 0x440890 ipx: frontend::connect::ipxEnter
constexpr ScreenEnterId creditsEnter{makeId(Kind::ScreenEnter, 12)};  // 0x442850 credits: frontend::menuscreens::creditsOnEnter
constexpr ScreenEnterId optionsEnter{makeId(Kind::ScreenEnter, 13)};  // 0x442aa0 options: frontend::options::onOptionsEnter
constexpr ScreenEnterId deadzoneEnter{makeId(Kind::ScreenEnter, 14)};  // 0x4432c0 deadzone, psdeadz: frontend::options::onDeadZoneEnter
constexpr ScreenEnterId loadsaveEnter{makeId(Kind::ScreenEnter, 15)};  // 0x447470 loadsave: frontend::menuscreens::loadSaveOnEnter
constexpr ScreenEnterId forceEnter{makeId(Kind::ScreenEnter, 16)};  // 0x447dd0 force, psforce: frontend::options::onForceEnter
constexpr ScreenEnterId graphicsEnter{makeId(Kind::ScreenEnter, 17)};  // 0x448440 graphics: frontend::options::onGraphicsEnter
constexpr ScreenEnterId advgrphEnter{makeId(Kind::ScreenEnter, 18)};  // 0x448610 advgrph: frontend::options::onAdvancedEnter
constexpr ScreenEnterId locationEnter{makeId(Kind::ScreenEnter, 19)};  // 0x4487e0 location: frontend::tracks::locationEnter
constexpr ScreenEnterId pauseEnter{makeId(Kind::ScreenEnter, 20)};  // 0x44cab0 pause: frontend::pause::onPauseEnter
constexpr ScreenEnterId psoptionEnter{makeId(Kind::ScreenEnter, 21)};  // 0x44d120 psoption, psoptn2: frontend::pause::onOptionsEnter
constexpr ScreenEnterId pscntl1Enter{makeId(Kind::ScreenEnter, 22)};  // 0x44d190 pscntl1: frontend::pause::onControlsEnter
constexpr ScreenEnterId psgraphEnter{makeId(Kind::ScreenEnter, 23)};  // 0x44d2a0 psgraph: frontend::pause::onGraphicsEnter
constexpr ScreenEnterId pshudEnter{makeId(Kind::ScreenEnter, 24)};  // 0x44d4c0 pshud: frontend::pause::onHudEnter
constexpr ScreenEnterId pshud1pEnter{makeId(Kind::ScreenEnter, 25)};  // 0x44d7a0 pshud1p: frontend::pause::onHud1Enter
constexpr ScreenEnterId pshud2pEnter{makeId(Kind::ScreenEnter, 26)};  // 0x44dad0 pshud2p: frontend::pause::onHud2Enter
constexpr ScreenEnterId hudLayoutEnter{makeId(Kind::ScreenEnter, 27)};  // 0x44de80 ps1prace, ps1pcop, ps2p2r, ps2p2c, ps2p1c2r, ps2p1r2c: frontend::hudedit::layoutEnter
constexpr ScreenEnterId aitunerEnter{makeId(Kind::ScreenEnter, 28)};  // 0x44e130 aituner
constexpr ScreenEnterId postgameEnter{makeId(Kind::ScreenEnter, 29)};  // 0x44efd0 postgame: frontend::menuscreens::postgameOnEnter
constexpr ScreenEnterId recordsEnter{makeId(Kind::ScreenEnter, 30)};  // 0x450f70 records: frontend::menuscreens::recordsOnEnter
constexpr ScreenEnterId setupEnter{makeId(Kind::ScreenEnter, 31)};  // 0x452f80 setup: frontend::menuscreens::setupOnEnter
constexpr ScreenEnterId showcaseEnter{makeId(Kind::ScreenEnter, 32)};  // 0x4535e0 showcase: frontend::showcase::showcaseEnter
constexpr ScreenEnterId slidesEnter{makeId(Kind::ScreenEnter, 33)};  // 0x453c00 slides: frontend::showcase::slidesEnter
constexpr ScreenEnterId historyEnter{makeId(Kind::ScreenEnter, 34)};  // 0x454260 history: frontend::showcase::historyEnter
constexpr ScreenEnterId compareEnter{makeId(Kind::ScreenEnter, 35)};  // 0x454500 compare: frontend::showcase::compareEnter
constexpr ScreenEnterId compare2Enter{makeId(Kind::ScreenEnter, 36)};  // 0x454580 compare2: frontend::showcase::compare2Enter
constexpr ScreenEnterId interiorEnter{makeId(Kind::ScreenEnter, 37)};  // 0x454d10 interior: frontend::showcase::interiorEnter
constexpr ScreenEnterId credits1Enter{makeId(Kind::ScreenEnter, 38)};  // 0x454ea0 credits1: frontend::menuscreens::credits1OnEnter
constexpr ScreenEnterId trkinfoEnter{makeId(Kind::ScreenEnter, 39)};  // 0x4568d0 trkinfo: frontend::tracks::infoEnter
constexpr ScreenEnterId mainEnter{makeId(Kind::ScreenEnter, 40)};  // 0x45d050 main: frontend::mainmenu::mainEnter
constexpr ScreenEnterId mainspltEnter{makeId(Kind::ScreenEnter, 41)};  // 0x45d360 mainsplt: frontend::mainmenu::splitEnter
constexpr ScreenEnterId levelEnter{makeId(Kind::ScreenEnter, 42)};  // 0x45d630 level: frontend::menuscreens::levelOnEnter
constexpr ScreenEnterId cameraEnter{makeId(Kind::ScreenEnter, 43)};  // 0x45d920 pscamera, camera: frontend::pause::onCameraEnter
constexpr ScreenEnterId hudEnter{makeId(Kind::ScreenEnter, 44)};  // 0x45e960 hud: frontend::hudedit::hudEnter
constexpr ScreenEnterId quittoEnter{makeId(Kind::ScreenEnter, 45)};  // 0x4b6930 quitto: frontend::pause::onQuitToEnter

// A screen closing (+0x0c; the screens' table).
constexpr ScreenExitId car1Exit{makeId(Kind::ScreenExit, 0)};  // 0x426ee0 car1
constexpr ScreenExitId car2Exit{makeId(Kind::ScreenExit, 1)};  // 0x427040 car2
constexpr ScreenExitId opponentExit{makeId(Kind::ScreenExit, 2)};  // 0x4272e0 opponent
constexpr ScreenExitId cedbasicExit{makeId(Kind::ScreenExit, 3)};  // 0x4283b0 cedbasic: frontend::cars::tuningExit
constexpr ScreenExitId audfeedExit{makeId(Kind::ScreenExit, 4)};  // 0x437590 audfeed: frontend::options::onFeedExit
constexpr ScreenExitId funkeysExit{makeId(Kind::ScreenExit, 5)};  // 0x4377c0 funkeys
constexpr ScreenExitId audioExit{makeId(Kind::ScreenExit, 6)};  // 0x438070 psaudio, audio: frontend::options::onAudioExit
constexpr ScreenExitId control1Exit{makeId(Kind::ScreenExit, 7)};  // 0x43d5f0 control1: frontend::options::onControlsExit
constexpr ScreenExitId mainmultExit{makeId(Kind::ScreenExit, 8)};  // 0x4405b0 mainmult: frontend::mainmenu::multiExit
constexpr ScreenExitId connectExit{makeId(Kind::ScreenExit, 9)};  // 0x440730 connect: frontend::connect::connectExit
constexpr ScreenExitId ipxExit{makeId(Kind::ScreenExit, 10)};  // 0x440960 ipx
constexpr ScreenExitId creditsExit{makeId(Kind::ScreenExit, 11)};  // 0x442980 credits: frontend::menuscreens::creditsOnExit
constexpr ScreenExitId deadzoneExit{makeId(Kind::ScreenExit, 12)};  // 0x443430 deadzone, psdeadz: frontend::options::onDeadZoneExit
constexpr ScreenExitId loadsaveExit{makeId(Kind::ScreenExit, 13)};  // 0x447590 loadsave
constexpr ScreenExitId forceExit{makeId(Kind::ScreenExit, 14)};  // 0x4481c0 force, psforce: frontend::options::onForceExit
constexpr ScreenExitId graphicsExit{makeId(Kind::ScreenExit, 15)};  // 0x4484e0 graphics: frontend::options::onGraphicsExit
constexpr ScreenExitId advgrphExit{makeId(Kind::ScreenExit, 16)};  // 0x448770 advgrph: frontend::options::onAdvancedExit
constexpr ScreenExitId locationExit{makeId(Kind::ScreenExit, 17)};  // 0x4489e0 location
constexpr ScreenExitId pauseExit{makeId(Kind::ScreenExit, 18)};  // 0x44cf60 pause
constexpr ScreenExitId psoptionExit{makeId(Kind::ScreenExit, 19)};  // 0x44d160 psoption, psoptn2
constexpr ScreenExitId pscntl1Exit{makeId(Kind::ScreenExit, 20)};  // 0x44d220 pscntl1: frontend::pause::onControlsExit
constexpr ScreenExitId psgraphExit{makeId(Kind::ScreenExit, 21)};  // 0x44d420 psgraph: frontend::pause::onGraphicsExit
constexpr ScreenExitId pshudExit{makeId(Kind::ScreenExit, 22)};  // 0x44d670 pshud: frontend::pause::hudExit
constexpr ScreenExitId pshud1pExit{makeId(Kind::ScreenExit, 23)};  // 0x44d9a0 pshud1p: frontend::pause::hud1Exit
constexpr ScreenExitId pshud2pExit{makeId(Kind::ScreenExit, 24)};  // 0x44dcd0 pshud2p: frontend::pause::hud2Exit
constexpr ScreenExitId hudLayoutExit{makeId(Kind::ScreenExit, 25)};  // 0x44dfd0 ps1prace, ps1pcop, ps2p2r, ps2p2c, ps2p1c2r, ps2p1r2c: frontend::hudedit::layoutExit
constexpr ScreenExitId aitunerExit{makeId(Kind::ScreenExit, 26)};  // 0x44e140 aituner
constexpr ScreenExitId postgameExit{makeId(Kind::ScreenExit, 27)};  // 0x44f500 postgame: frontend::menuscreens::postgameOnExit
constexpr ScreenExitId recordsExit{makeId(Kind::ScreenExit, 28)};  // 0x450fd0 records
constexpr ScreenExitId showcaseExit{makeId(Kind::ScreenExit, 29)};  // 0x453830 showcase: frontend::showcase::showcaseExit
constexpr ScreenExitId slidesExit{makeId(Kind::ScreenExit, 30)};  // 0x453f50 slides
constexpr ScreenExitId historyExit{makeId(Kind::ScreenExit, 31)};  // 0x4543e0 history: frontend::showcase::historyExit
constexpr ScreenExitId compare2Exit{makeId(Kind::ScreenExit, 32)};  // 0x454710 compare2
constexpr ScreenExitId interiorExit{makeId(Kind::ScreenExit, 33)};  // 0x454d50 interior
constexpr ScreenExitId credits1Exit{makeId(Kind::ScreenExit, 34)};  // 0x454e80 credits1: frontend::menuscreens::credits1OnExit
constexpr ScreenExitId trkinfoExit{makeId(Kind::ScreenExit, 35)};  // 0x456990 trkinfo: frontend::tracks::infoExit
constexpr ScreenExitId mainExit{makeId(Kind::ScreenExit, 36)};  // 0x45d2f0 main: frontend::mainmenu::mainExit
constexpr ScreenExitId mainspltExit{makeId(Kind::ScreenExit, 37)};  // 0x45d620 mainsplt: frontend::mainmenu::splitExit
constexpr ScreenExitId cameraExit{makeId(Kind::ScreenExit, 38)};  // 0x45d9e0 pscamera, camera: frontend::pause::onCameraExit
constexpr ScreenExitId racetypeExit{makeId(Kind::ScreenExit, 39)};  // 0x45dab0 racetype: frontend::menuscreens::raceTypeOnExit
constexpr ScreenExitId hudExit{makeId(Kind::ScreenExit, 40)};  // 0x45f160 hud: frontend::hudedit::hudExit

// A screen's every pass (+0x10; the screens' table, nonzero leaves it).
constexpr ScreenFrameId car1Frame{makeId(Kind::ScreenFrame, 0)};  // 0x426e20 car1: frontend::cars::car1Frame
constexpr ScreenFrameId car2Frame{makeId(Kind::ScreenFrame, 1)};  // 0x426f80 car2: frontend::cars::car2Frame
constexpr ScreenFrameId opponentFrame{makeId(Kind::ScreenFrame, 2)};  // 0x427190 opponent: frontend::cars::opponentFrame
constexpr ScreenFrameId audioFrame{makeId(Kind::ScreenFrame, 3)};  // 0x438260 audio: frontend::options::onAudioFrame
constexpr ScreenFrameId mainmultFrame{makeId(Kind::ScreenFrame, 4)};  // 0x4403f0 mainmult: frontend::mainmenu::multiFrame
constexpr ScreenFrameId ipxFrame{makeId(Kind::ScreenFrame, 5)};  // 0x440810 ipx: frontend::connect::ipxFrame
constexpr ScreenFrameId creditsFrame{makeId(Kind::ScreenFrame, 6)};  // 0x442580 credits: frontend::menuscreens::creditsOnFrame
constexpr ScreenFrameId loadsaveFrame{makeId(Kind::ScreenFrame, 7)};  // 0x447370 loadsave: frontend::menuscreens::loadSaveOnFrame
constexpr ScreenFrameId graphicsFrame{makeId(Kind::ScreenFrame, 8)};  // 0x448430 graphics
constexpr ScreenFrameId advgrphFrame{makeId(Kind::ScreenFrame, 9)};  // 0x4485a0 advgrph: frontend::options::onAdvancedFrame
constexpr ScreenFrameId locationFrame{makeId(Kind::ScreenFrame, 10)};  // 0x4487d0 location: frontend::tracks::locationFrame
constexpr ScreenFrameId psgraphFrame{makeId(Kind::ScreenFrame, 11)};  // 0x44d3e0 psgraph: frontend::pause::fitProjected
constexpr ScreenFrameId postgameFrame{makeId(Kind::ScreenFrame, 12)};  // 0x44eda0 postgame: frontend::menuscreens::postgameOnFrame
constexpr ScreenFrameId recordsFrame{makeId(Kind::ScreenFrame, 13)};  // 0x450f20 records: frontend::menuscreens::recordsOnFrame
constexpr ScreenFrameId setupFrame{makeId(Kind::ScreenFrame, 14)};  // 0x452f60 setup: frontend::menuscreens::setupOnFrame
constexpr ScreenFrameId showcaseFrame{makeId(Kind::ScreenFrame, 15)};  // 0x4537d0 showcase: frontend::showcase::showcaseFrame
constexpr ScreenFrameId slidesFrame{makeId(Kind::ScreenFrame, 16)};  // 0x453ef0 slides: frontend::showcase::slidesFrame
constexpr ScreenFrameId historyFrame{makeId(Kind::ScreenFrame, 17)};  // 0x454310 history: frontend::showcase::historyFrame
constexpr ScreenFrameId compare2Frame{makeId(Kind::ScreenFrame, 18)};  // 0x454660 compare2: frontend::showcase::compare2Frame
constexpr ScreenFrameId compareFrame{makeId(Kind::ScreenFrame, 19)};  // 0x454690 compare: frontend::showcase::compareFrame
constexpr ScreenFrameId interiorFrame{makeId(Kind::ScreenFrame, 20)};  // 0x454d40 interior
constexpr ScreenFrameId trkinfoFrame{makeId(Kind::ScreenFrame, 21)};  // 0x456890 trkinfo: frontend::tracks::infoFrame
constexpr ScreenFrameId mainFrame{makeId(Kind::ScreenFrame, 22)};  // 0x45cff0 main: frontend::mainmenu::mainFrame
constexpr ScreenFrameId mainspltFrame{makeId(Kind::ScreenFrame, 23)};  // 0x45d300 mainsplt: frontend::mainmenu::splitFrame
constexpr ScreenFrameId cameraFrame{makeId(Kind::ScreenFrame, 24)};  // 0x45d9a0 pscamera, camera: frontend::pause::ensureSomeCamera
constexpr ScreenFrameId hudFrame{makeId(Kind::ScreenFrame, 25)};  // 0x45f4c0 hud: frontend::hudedit::hudFrame

// An item as its screen opens (+0x24; the widgets' templates).
constexpr ItemShowId controlsShow{makeId(Kind::ItemShow, 0)};  // 0x43d310 the controls widget's (type 20): frontend::menulists::listPrepare
constexpr ItemShowId colourWheelShow{makeId(Kind::ItemShow, 1)};  // 0x43f030 the colorwheel widget's (type 19): frontend::menulists::pickerPrepare
constexpr ItemShowId recordsShow{makeId(Kind::ItemShow, 2)};  // 0x450770 the records widget's (type 24): frontend::menuawards::recordsSheetLoad
constexpr ItemShowId compareShow{makeId(Kind::ItemShow, 3)};  // 0x454bf0 the compare widget's (type 28): frontend::menuawards::carCompareLoadArt
constexpr ItemShowId textBoxShow{makeId(Kind::ItemShow, 4)};  // 0x456170 the TextBx widget's (type 30): port::buttons::textBoxShowing
constexpr ItemShowId carColoursShow{makeId(Kind::ItemShow, 5)};  // 0x456ea0 the carclrselect widget's (type 18): port::fields::colourListShownOf
constexpr ItemShowId compassShow{makeId(Kind::ItemShow, 6)};  // 0x457680 the Compass widget's (type 34): frontend::menuawards::dirPadLoadShapes
constexpr ItemShowId editIntShow{makeId(Kind::ItemShow, 7)};  // 0x458010 the edint widget's (type 10): port::fields::fieldShown
constexpr ItemShowId editStringShow{makeId(Kind::ItemShow, 8)};  // 0x4583b0 the edstring widget's (type 9): port::fields::stringFieldShownOf
constexpr ItemShowId editCharShow{makeId(Kind::ItemShow, 9)};  // 0x4588a0 the edchar widget's (type 11): port::fields::fieldShown
constexpr ItemShowId editFloatShow{makeId(Kind::ItemShow, 10)};  // 0x458d90 the edfloat widget's (type 12): port::fields::fieldShown
constexpr ItemShowId editFixedShow{makeId(Kind::ItemShow, 11)};  // 0x4592b0 the edfixed widget's (type 13): port::fields::fieldShown
constexpr ItemShowId hudItemShow{makeId(Kind::ItemShow, 12)};  // 0x45ca90 the HudItem widget's (type 31): frontend::hudedit::placeElement
constexpr ItemShowId speechShow{makeId(Kind::ItemShow, 13)};  // 0x45fca0 the speech widget's (type 22)
constexpr ItemShowId textShow{makeId(Kind::ItemShow, 14)};  // 0x4600b0 the text widget's (type 3): port::buttons::textShowing
constexpr ItemShowId imageShow{makeId(Kind::ItemShow, 15)};  // 0x460440 the image widget's (type 4): port::buttons::imageShowing
constexpr ItemShowId buttonShow{makeId(Kind::ItemShow, 16)};  // 0x461900 the button widget's (type 5): port::buttons::buttonShowing
constexpr ItemShowId cascadeShow{makeId(Kind::ItemShow, 17)};  // 0x4623a0 the cascade widget's (type 17): port::buttons::cascadeShowing
constexpr ItemShowId checkBoxShow{makeId(Kind::ItemShow, 18)};  // 0x462b20 the checkbox widget's (type 6)
constexpr ItemShowId selectListShow{makeId(Kind::ItemShow, 19)};  // 0x462c30 the selectlist widget's (type 21): port::buttons::selectShowing
constexpr ItemShowId dropListShow{makeId(Kind::ItemShow, 20)};  // 0x463e60 the droplist widget's (type 29): port::buttons::dropShowing
constexpr ItemShowId interiorBoxShow{makeId(Kind::ItemShow, 21)};  // 0x465370 the InteriorBx widget's (type 33): frontend::simviews::viewLoadCar
constexpr ItemShowId listShow{makeId(Kind::ItemShow, 22)};  // 0x465c10 the List widget's (type 7): port::fields::listBoxShownOf
constexpr ItemShowId object3dShow{makeId(Kind::ItemShow, 23)};  // 0x467700 the obj3d widget's (type 8): port::obj3d::objectShown
constexpr ItemShowId sliderShow{makeId(Kind::ItemShow, 24)};  // 0x46cc50 the slider widget's (type 15): port::fields::sliderWidgetShownOf
constexpr ItemShowId summaryShow{makeId(Kind::ItemShow, 25)};  // 0x46df90 the summary widget's (type 23): frontend::menuresults::resultsTableShown
constexpr ItemShowId tournamentShow{makeId(Kind::ItemShow, 26)};  // 0x46ef90 the tourny widget's (type 25): frontend::menuresults::standingsTableShown
constexpr ItemShowId copShow{makeId(Kind::ItemShow, 27)};  // 0x46fe30 the cop widget's (type 26): frontend::menuresults::roundsTableShown
constexpr ItemShowId performanceShow{makeId(Kind::ItemShow, 28)};  // 0x470360 the performance widget's (type 27): frontend::menuresults::headToHeadShown

// An item as its screen closes (+0x28; the widgets' templates).
constexpr ItemHideId colourWheelHide{makeId(Kind::ItemHide, 0)};  // 0x43f160 the colorwheel widget's (type 19): frontend::menulists::pickerShown
constexpr ItemHideId recordsHide{makeId(Kind::ItemHide, 1)};  // 0x450950 the records widget's (type 24): frontend::menuawards::recordsSheetSave
constexpr ItemHideId textBoxHide{makeId(Kind::ItemHide, 2)};  // 0x4561d0 the TextBx widget's (type 30): port::buttons::textBoxHiding
constexpr ItemHideId carColoursHide{makeId(Kind::ItemHide, 3)};  // 0x457250 the carclrselect widget's (type 18)
constexpr ItemHideId compassHide{makeId(Kind::ItemHide, 4)};  // 0x457670 the Compass widget's (type 34): frontend::menuawards::dirPadNothing
constexpr ItemHideId editIntHide{makeId(Kind::ItemHide, 5)};  // 0x458050 the edint widget's (type 10): port::fields::fieldShown
constexpr ItemHideId editStringHide{makeId(Kind::ItemHide, 6)};  // 0x458410 the edstring widget's (type 9): port::fields::stringFieldHiddenOf
constexpr ItemHideId editCharHide{makeId(Kind::ItemHide, 7)};  // 0x4588e0 the edchar widget's (type 11): port::fields::fieldShown
constexpr ItemHideId editFloatHide{makeId(Kind::ItemHide, 8)};  // 0x458dd0 the edfloat widget's (type 12): port::fields::fieldShown
constexpr ItemHideId editFixedHide{makeId(Kind::ItemHide, 9)};  // 0x4592f0 the edfixed widget's (type 13): port::fields::fieldShown
constexpr ItemHideId hudItemHide{makeId(Kind::ItemHide, 10)};  // 0x45cb50 the HudItem widget's (type 31): frontend::menuresults::hudElementHidden
constexpr ItemHideId speechHide{makeId(Kind::ItemHide, 11)};  // 0x45fcb0 the speech widget's (type 22)
constexpr ItemHideId selectListHide{makeId(Kind::ItemHide, 12)};  // 0x462ce0 the selectlist widget's (type 21): port::buttons::selectHiding
constexpr ItemHideId interiorBoxHide{makeId(Kind::ItemHide, 13)};  // 0x465360 the InteriorBx widget's (type 33): frontend::simviews::viewNoEntry
constexpr ItemHideId listHide{makeId(Kind::ItemHide, 14)};  // 0x465c60 the List widget's (type 7): port::fields::listBoxHiddenOf
constexpr ItemHideId object3dHide{makeId(Kind::ItemHide, 15)};  // 0x467930 the obj3d widget's (type 8): port::obj3d::objectHidden
constexpr ItemHideId sliderHide{makeId(Kind::ItemHide, 16)};  // 0x46cc10 the slider widget's (type 15)
constexpr ItemHideId summaryHide{makeId(Kind::ItemHide, 17)};  // 0x46e0b0 the summary widget's (type 23): frontend::menuresults::resultsTablePass
constexpr ItemHideId tournamentHide{makeId(Kind::ItemHide, 18)};  // 0x46f0a0 the tourny widget's (type 25): frontend::menuresults::standingsTablePass
constexpr ItemHideId copHide{makeId(Kind::ItemHide, 19)};  // 0x46fee0 the cop widget's (type 26): frontend::menuresults::roundsTablePass
constexpr ItemHideId performanceHide{makeId(Kind::ItemHide, 20)};  // 0x470390 the performance widget's (type 27): frontend::menuresults::headToHeadPass

// An item drawn (+0x2c; the widgets' templates, then the screens' code).
constexpr ItemDrawId volumeSliderDraw{makeId(Kind::ItemDraw, 0)};  // 0x437a90 frontend::options::onVolumeSliderDraw
constexpr ItemDrawId controlsDraw{makeId(Kind::ItemDraw, 1)};  // 0x43c900 the controls widget's (type 20): frontend::menulists::controlsList
constexpr ItemDrawId colourWheelDraw{makeId(Kind::ItemDraw, 2)};  // 0x43ebc0 the colorwheel widget's (type 19): frontend::menulists::drawColourPicker
constexpr ItemDrawId axisDraw{makeId(Kind::ItemDraw, 3)};  // 0x442ff0 frontend::options::onAxisDraw
constexpr ItemDrawId awardsSpeakDraw{makeId(Kind::ItemDraw, 4)};  // 0x44ed30 frontend::menuawards::awardsSpeakForSheet
constexpr ItemDrawId recordsDraw{makeId(Kind::ItemDraw, 5)};  // 0x44fc70 the records widget's (type 24): frontend::menuawards::recordsSheetDraw
constexpr ItemDrawId compareDraw{makeId(Kind::ItemDraw, 6)};  // 0x4549c0 the compare widget's (type 28): frontend::menuawards::carCompareDraw
constexpr ItemDrawId textBoxDraw{makeId(Kind::ItemDraw, 7)};  // 0x455e30 the TextBx widget's (type 30): port::buttons::textBoxDrawn
constexpr ItemDrawId carColoursDraw{makeId(Kind::ItemDraw, 8)};  // 0x456ce0 the carclrselect widget's (type 18): port::fields::listDrawn
constexpr ItemDrawId compassDraw{makeId(Kind::ItemDraw, 9)};  // 0x457460 the Compass widget's (type 34): frontend::menuawards::dirPadDraw
constexpr ItemDrawId editIntDraw{makeId(Kind::ItemDraw, 10)};  // 0x457c40 the edint widget's (type 10): port::fields::intDrawn
constexpr ItemDrawId editStringDraw{makeId(Kind::ItemDraw, 11)};  // 0x4580b0 the edstring widget's (type 9): port::fields::stringDrawn
constexpr ItemDrawId editCharDraw{makeId(Kind::ItemDraw, 12)};  // 0x458480 the edchar widget's (type 11): port::fields::charDrawn
constexpr ItemDrawId editFloatDraw{makeId(Kind::ItemDraw, 13)};  // 0x458940 the edfloat widget's (type 12): port::fields::floatDrawn
constexpr ItemDrawId editFixedDraw{makeId(Kind::ItemDraw, 14)};  // 0x458e30 the edfixed widget's (type 13): port::fields::floatDrawn
constexpr ItemDrawId hudItemDraw{makeId(Kind::ItemDraw, 15)};  // 0x45bcb0 the HudItem widget's (type 31): frontend::menustart::drawElement
constexpr ItemDrawId rectDraw{makeId(Kind::ItemDraw, 16)};  // 0x45fae0 the Rect widget's (type 32): port::buttons::rectDrawn
constexpr ItemDrawId speechDraw{makeId(Kind::ItemDraw, 17)};  // 0x45fc90 the speech widget's (type 22)
constexpr ItemDrawId textDraw{makeId(Kind::ItemDraw, 18)};  // 0x45fcd0 the text widget's (type 3): port::buttons::textDrawn
constexpr ItemDrawId imageDraw{makeId(Kind::ItemDraw, 19)};  // 0x460100 the image widget's (type 4): port::buttons::imageDrawn
constexpr ItemDrawId buttonDraw{makeId(Kind::ItemDraw, 20)};  // 0x4607c0 the button widget's (type 5): port::buttons::buttonDrawn
constexpr ItemDrawId cascadeDraw{makeId(Kind::ItemDraw, 21)};  // 0x461d00 the cascade widget's (type 17): port::buttons::cascadeDrawn
constexpr ItemDrawId checkBoxDraw{makeId(Kind::ItemDraw, 22)};  // 0x4629c0 the checkbox widget's (type 6): port::buttons::checkDrawn
constexpr ItemDrawId boxOverlayDraw{makeId(Kind::ItemDraw, 23)};  // 0x462b90 the boxoverlay widget's (type 14): port::buttons::overlayDrawn
constexpr ItemDrawId selectListDraw{makeId(Kind::ItemDraw, 24)};  // 0x462d20 the selectlist widget's (type 21): port::buttons::selectDrawn
constexpr ItemDrawId dropListDraw{makeId(Kind::ItemDraw, 25)};  // 0x4634d0 the droplist widget's (type 29): port::buttons::dropDrawn
constexpr ItemDrawId interiorBoxDraw{makeId(Kind::ItemDraw, 26)};  // 0x464fd0 the InteriorBx widget's (type 33): port::view::viewFrame
constexpr ItemDrawId listDraw{makeId(Kind::ItemDraw, 27)};  // 0x465500 the List widget's (type 7): port::fields::listBoxDrawn
constexpr ItemDrawId object3dDraw{makeId(Kind::ItemDraw, 28)};  // 0x466cf0 the obj3d widget's (type 8): port::obj3d::drawObject
constexpr ItemDrawId sliderDraw{makeId(Kind::ItemDraw, 29)};  // 0x46cae0 the slider widget's (type 15): port::fields::sliderDrawOf
constexpr ItemDrawId summaryDraw{makeId(Kind::ItemDraw, 30)};  // 0x46d3c0 the summary widget's (type 23): frontend::menuresults::resultsTableDraw
constexpr ItemDrawId tournamentDraw{makeId(Kind::ItemDraw, 31)};  // 0x46e690 the tourny widget's (type 25): frontend::menuresults::standingsTableDraw
constexpr ItemDrawId copDraw{makeId(Kind::ItemDraw, 32)};  // 0x46f510 the cop widget's (type 26): frontend::menuresults::roundsTableDraw
constexpr ItemDrawId performanceDraw{makeId(Kind::ItemDraw, 33)};  // 0x4703a0 the performance widget's (type 27): frontend::menuresults::headToHeadDraw

// A key for an item (+0x30; the widgets' templates, then the screens' code).
constexpr ItemKeyId tuningDoneKey{makeId(Kind::ItemKey, 0)};  // 0x427e10 frontend::cars::doneKey
constexpr ItemKeyId tuningCancelKey{makeId(Kind::ItemKey, 1)};  // 0x427ea0 frontend::cars::cancelKey
constexpr ItemKeyId carListKey{makeId(Kind::ItemKey, 2)};  // 0x427f40 frontend::cars::carListKey
constexpr ItemKeyId tuningDefaultsKey{makeId(Kind::ItemKey, 3)};  // 0x427fb0 frontend::cars::defaultsKey
constexpr ItemKeyId feedTimeButtonKey{makeId(Kind::ItemKey, 4)};  // 0x437300 frontend::options::feedTimeButtonKey
constexpr ItemKeyId feedTimeListKey{makeId(Kind::ItemKey, 5)};  // 0x437350 frontend::options::feedTimeListKey
constexpr ItemKeyId feedPositionButtonKey{makeId(Kind::ItemKey, 6)};  // 0x437390 frontend::options::feedPositionButtonKey
constexpr ItemKeyId feedPositionListKey{makeId(Kind::ItemKey, 7)};  // 0x4373e0 frontend::options::feedPositionListKey
constexpr ItemKeyId feedSpeedButtonKey{makeId(Kind::ItemKey, 8)};  // 0x437420 frontend::options::feedSpeedButtonKey
constexpr ItemKeyId feedSpeedListKey{makeId(Kind::ItemKey, 9)};  // 0x437470 frontend::options::feedSpeedListKey
constexpr ItemKeyId controlsKey{makeId(Kind::ItemKey, 10)};  // 0x43cf80 the controls widget's (type 20): frontend::menulists::listKey
constexpr ItemKeyId controlsCancelKey{makeId(Kind::ItemKey, 11)};  // 0x43d3f0 frontend::options::controlsCancelKey
constexpr ItemKeyId colourWheelKey{makeId(Kind::ItemKey, 12)};  // 0x43ec40 the colorwheel widget's (type 19): frontend::menulists::pickerKey
constexpr ItemKeyId deadZoneCancelKey{makeId(Kind::ItemKey, 13)};  // 0x442db0 frontend::options::deadZoneCancelKey
constexpr ItemKeyId deadZoneChooseKey{makeId(Kind::ItemKey, 14)};  // 0x443260 frontend::options::deadZoneChooseKey
constexpr ItemKeyId deadZoneChooseKeyInRace{makeId(Kind::ItemKey, 15)};  // 0x443290 frontend::options::deadZoneChooseKeyInRace
constexpr ItemKeyId forceCancelKey{makeId(Kind::ItemKey, 16)};  // 0x447b40 frontend::options::forceCancelKey
constexpr ItemKeyId pauseCancelKey{makeId(Kind::ItemKey, 17)};  // 0x44d170 frontend::pause::cancelKey
constexpr ItemKeyId hudLayoutDoneKey{makeId(Kind::ItemKey, 18)};  // 0x44de00 frontend::hudedit::doneKey
constexpr ItemKeyId hudLayoutResetKey{makeId(Kind::ItemKey, 19)};  // 0x44de20 frontend::hudedit::resetKey
constexpr ItemKeyId recordsKey{makeId(Kind::ItemKey, 20)};  // 0x450a90 the records widget's (type 24): frontend::menuawards::recordsSheetKey
constexpr ItemKeyId textBoxKey{makeId(Kind::ItemKey, 21)};  // 0x456020 the TextBx widget's (type 30): port::buttons::textBoxKeyed
constexpr ItemKeyId carColoursKey{makeId(Kind::ItemKey, 22)};  // 0x457030 the carclrselect widget's (type 18): port::fields::listKey
constexpr ItemKeyId compassKey{makeId(Kind::ItemKey, 23)};  // 0x4575a0 the Compass widget's (type 34): frontend::menuawards::dirPadKey
constexpr ItemKeyId editIntKey{makeId(Kind::ItemKey, 24)};  // 0x457e30 the edint widget's (type 10): port::fields::intKey
constexpr ItemKeyId editStringKey{makeId(Kind::ItemKey, 25)};  // 0x4581f0 the edstring widget's (type 9): port::fields::stringKey
constexpr ItemKeyId editCharKey{makeId(Kind::ItemKey, 26)};  // 0x458690 the edchar widget's (type 11): port::fields::charKey
constexpr ItemKeyId editFloatKey{makeId(Kind::ItemKey, 27)};  // 0x458b80 the edfloat widget's (type 12): port::fields::floatKey
constexpr ItemKeyId editFixedKey{makeId(Kind::ItemKey, 28)};  // 0x459090 the edfixed widget's (type 13): port::fields::floatKey
constexpr ItemKeyId hudItemKey{makeId(Kind::ItemKey, 29)};  // 0x45bd20 the HudItem widget's (type 31): frontend::menustart::elementKey
constexpr ItemKeyId buttonKey{makeId(Kind::ItemKey, 30)};  // 0x461270 the button widget's (type 5): port::buttons::buttonKeyed
constexpr ItemKeyId cascadeKey{makeId(Kind::ItemKey, 31)};  // 0x4624a0 the cascade widget's (type 17): port::buttons::cascadeKeyed
constexpr ItemKeyId checkBoxKey{makeId(Kind::ItemKey, 32)};  // 0x462ad0 the checkbox widget's (type 6): port::buttons::checkKeyed
constexpr ItemKeyId selectListKey{makeId(Kind::ItemKey, 33)};  // 0x462fa0 the selectlist widget's (type 21): port::buttons::selectKeyed
constexpr ItemKeyId dropListKey{makeId(Kind::ItemKey, 34)};  // 0x463ff0 the droplist widget's (type 29): port::buttons::listKeyed
constexpr ItemKeyId interiorBoxKey{makeId(Kind::ItemKey, 35)};  // 0x4651e0 the InteriorBx widget's (type 33): port::view::panKey
constexpr ItemKeyId listKey{makeId(Kind::ItemKey, 36)};  // 0x465a30 the List widget's (type 7): port::fields::listBoxKeyed
constexpr ItemKeyId object3dKey{makeId(Kind::ItemKey, 37)};  // 0x4675b0 the obj3d widget's (type 8): port::obj3d::objectKey
constexpr ItemKeyId sliderKey{makeId(Kind::ItemKey, 38)};  // 0x46cb80 the slider widget's (type 15): port::fields::sliderWidgetKeyOf
constexpr ItemKeyId summaryKey{makeId(Kind::ItemKey, 39)};  // 0x46e270 the summary widget's (type 23): frontend::menuresults::resultsTableKey
constexpr ItemKeyId tournamentKey{makeId(Kind::ItemKey, 40)};  // 0x46f200 the tourny widget's (type 25): frontend::menuresults::standingsTableKey
constexpr ItemKeyId copKey{makeId(Kind::ItemKey, 41)};  // 0x470040 the cop widget's (type 26): frontend::menuresults::roundsTableKey

// An item laid out, its screen up (+0x34; the widgets' templates).
constexpr ItemShownId controlsShown{makeId(Kind::ItemShown, 0)};  // 0x43d2b0 the controls widget's (type 20): frontend::menulists::listFitBox
constexpr ItemShownId colourWheelShown{makeId(Kind::ItemShown, 1)};  // 0x43eff0 the colorwheel widget's (type 19): frontend::menulists::pickerFitBox
constexpr ItemShownId recordsShown{makeId(Kind::ItemShown, 2)};  // 0x450970 the records widget's (type 24): frontend::menuawards::recordsSheetLayout
constexpr ItemShownId textBoxShown{makeId(Kind::ItemShown, 3)};  // 0x456110 the TextBx widget's (type 30): port::buttons::textBoxLaidOut
constexpr ItemShownId carColoursShown{makeId(Kind::ItemShown, 4)};  // 0x4571e0 the carclrselect widget's (type 18): port::fields::listLaidOut
constexpr ItemShownId compassShown{makeId(Kind::ItemShown, 5)};  // 0x457630 the Compass widget's (type 34): frontend::menuawards::dirPadLayout
constexpr ItemShownId editIntShown{makeId(Kind::ItemShown, 6)};  // 0x457f70 the edint widget's (type 10): port::fields::layoutIntFieldOf
constexpr ItemShownId editStringShown{makeId(Kind::ItemShown, 7)};  // 0x458340 the edstring widget's (type 9): port::fields::layoutStringFieldOf
constexpr ItemShownId editCharShown{makeId(Kind::ItemShown, 8)};  // 0x4587e0 the edchar widget's (type 11): port::fields::layoutCharFieldOf
constexpr ItemShownId editFloatShown{makeId(Kind::ItemShown, 9)};  // 0x458ce0 the edfloat widget's (type 12): port::fields::layoutFloatFieldOf
constexpr ItemShownId editFixedShown{makeId(Kind::ItemShown, 10)};  // 0x459210 the edfixed widget's (type 13): port::fields::layoutFixedFieldOf
constexpr ItemShownId hudItemShown{makeId(Kind::ItemShown, 11)};  // 0x45c9d0 the HudItem widget's (type 31): frontend::menustart::elementToRecord
constexpr ItemShownId textShown{makeId(Kind::ItemShown, 12)};  // 0x460070 the text widget's (type 3): port::buttons::textLaidOut
constexpr ItemShownId imageShown{makeId(Kind::ItemShown, 13)};  // 0x460410 the image widget's (type 4)
constexpr ItemShownId buttonShown{makeId(Kind::ItemShown, 14)};  // 0x4613e0 the button widget's (type 5): port::buttons::menuItemLaidOut
constexpr ItemShownId cascadeShown{makeId(Kind::ItemShown, 15)};  // 0x4628d0 the cascade widget's (type 17): port::buttons::cascadeLaidOut
constexpr ItemShownId checkBoxShown{makeId(Kind::ItemShown, 16)};  // 0x462b30 the checkbox widget's (type 6): port::buttons::checkLaidOut
constexpr ItemShownId selectListShown{makeId(Kind::ItemShown, 17)};  // 0x4633d0 the selectlist widget's (type 21)
constexpr ItemShownId dropListShown{makeId(Kind::ItemShown, 18)};  // 0x464560 the droplist widget's (type 29): port::buttons::dropLaidOut
constexpr ItemShownId interiorBoxShown{makeId(Kind::ItemShown, 19)};  // 0x465320 the InteriorBx widget's (type 33): frontend::simviews::viewLaidOut
constexpr ItemShownId listShown{makeId(Kind::ItemShown, 20)};  // 0x465ba0 the List widget's (type 7): port::fields::listBoxLaidOut
constexpr ItemShownId object3dShown{makeId(Kind::ItemShown, 21)};  // 0x467650 the obj3d widget's (type 8): port::obj3d::objectUp
constexpr ItemShownId sliderShown{makeId(Kind::ItemShown, 22)};  // 0x46cbe0 the slider widget's (type 15)
constexpr ItemShownId summaryShown{makeId(Kind::ItemShown, 23)};  // 0x46e0d0 the summary widget's (type 23): frontend::menuresults::resultsTableLayout
constexpr ItemShownId tournamentShown{makeId(Kind::ItemShown, 24)};  // 0x46f0c0 the tourny widget's (type 25): frontend::menuresults::standingsTableLayout
constexpr ItemShownId copShown{makeId(Kind::ItemShown, 25)};  // 0x46ff00 the cop widget's (type 26): frontend::menuresults::roundsTableLayout

// An item's every pass (+0x38; the widgets' templates; 3 or 4 ends the pass).
constexpr ItemPassId colourWheelPass{makeId(Kind::ItemPass, 0)};  // 0x43ef80 the colorwheel widget's (type 19): frontend::menulists::pickerPointerKind
constexpr ItemPassId recordsPass{makeId(Kind::ItemPass, 1)};  // 0x450e30 the records widget's (type 24): frontend::menuawards::recordsSheetIdle
constexpr ItemPassId compassPass{makeId(Kind::ItemPass, 2)};  // 0x457620 the Compass widget's (type 34): frontend::menuawards::dirPadAnswer
constexpr ItemPassId hudItemPass{makeId(Kind::ItemPass, 3)};  // 0x45b940 the HudItem widget's (type 31): frontend::menustart::pickResizeCursor
constexpr ItemPassId cascadePass{makeId(Kind::ItemPass, 4)};  // 0x462320 the cascade widget's (type 17): port::buttons::cascadePassOf
constexpr ItemPassId selectListPass{makeId(Kind::ItemPass, 5)};  // 0x462f90 the selectlist widget's (type 21)
constexpr ItemPassId dropListPass{makeId(Kind::ItemPass, 6)};  // 0x463de0 the droplist widget's (type 29): port::buttons::dropListPassOf
constexpr ItemPassId interiorBoxPass{makeId(Kind::ItemPass, 7)};  // 0x4652f0 the InteriorBx widget's (type 33): frontend::view::widgetState
constexpr ItemPassId object3dPass{makeId(Kind::ItemPass, 8)};  // 0x4675d0 the obj3d widget's (type 8): port::obj3d::objectPass
constexpr ItemPassId summaryPass{makeId(Kind::ItemPass, 9)};  // 0x46e640 the summary widget's (type 23): frontend::menuresults::resultsTableHidden
constexpr ItemPassId tournamentPass{makeId(Kind::ItemPass, 10)};  // 0x46f4c0 the tourny widget's (type 25): frontend::menuresults::standingsTableHidden
constexpr ItemPassId copPass{makeId(Kind::ItemPass, 11)};  // 0x470340 the cop widget's (type 26): frontend::menuresults::roundsTableHidden

// A button pressed (ButtonItem::onClick +0x64; the screens' code).
constexpr ButtonClickId car1EditClicked{makeId(Kind::ButtonClick, 0)};  // 0x426c20 frontend::cars::car1EditClicked
constexpr ButtonClickId car2EditClicked{makeId(Kind::ButtonClick, 1)};  // 0x426c40 frontend::cars::car2EditClicked
constexpr ButtonClickId car1ColourClicked{makeId(Kind::ButtonClick, 2)};  // 0x426c60 frontend::cars::car1ColourClicked
constexpr ButtonClickId car2ColourClicked{makeId(Kind::ButtonClick, 3)};  // 0x426ce0 frontend::cars::car2ColourClicked
constexpr ButtonClickId controlsResetClicked{makeId(Kind::ButtonClick, 4)};  // 0x43d460 frontend::options::onResetClicked
constexpr ButtonClickId joinListedGame{makeId(Kind::ButtonClick, 5)};  // 0x43fdd0 port::buttons::joined
constexpr ButtonClickId tcpClicked{makeId(Kind::ButtonClick, 6)};  // 0x43fe50 frontend::connect::tcpClicked
constexpr ButtonClickId createGameClicked{makeId(Kind::ButtonClick, 7)};  // 0x440040 frontend::connect::createGameClicked
constexpr ButtonClickId refreshClicked{makeId(Kind::ButtonClick, 8)};  // 0x4400b0 frontend::connect::refreshClicked
constexpr ButtonClickId multiBackClicked{makeId(Kind::ButtonClick, 9)};  // 0x4400d0 frontend::mainmenu::multiBack
constexpr ButtonClickId creditsNextPage{makeId(Kind::ButtonClick, 10)};  // 0x442370 frontend::menuscreens::creditsNextPage
constexpr ButtonClickId creditsPreviousPage{makeId(Kind::ButtonClick, 11)};  // 0x4423e0 frontend::menuscreens::creditsPreviousPage
constexpr ButtonClickId loadSaveShowTournaments{makeId(Kind::ButtonClick, 12)};  // 0x446ad0 frontend::menuscreens::loadSaveShowTournaments
constexpr ButtonClickId loadSaveShowKnockouts{makeId(Kind::ButtonClick, 13)};  // 0x446b10 frontend::menuscreens::loadSaveShowKnockouts
constexpr ButtonClickId loadSaveShowReplays{makeId(Kind::ButtonClick, 14)};  // 0x446b60 frontend::menuscreens::loadSaveShowReplays
constexpr ButtonClickId loadSaveShowGhosts{makeId(Kind::ButtonClick, 15)};  // 0x446ba0 frontend::menuscreens::loadSaveShowGhosts
constexpr ButtonClickId loadSaveLoadNow{makeId(Kind::ButtonClick, 16)};  // 0x446c50 frontend::menuscreens::loadSaveLoadNow
constexpr ButtonClickId loadSaveDeleteClicked{makeId(Kind::ButtonClick, 17)};  // 0x447030 frontend::menuscreens::loadSaveDeleteClicked
constexpr ButtonClickId pauseQuitClicked{makeId(Kind::ButtonClick, 18)};  // 0x44c7b0 frontend::pause::onQuitClicked
constexpr ButtonClickId pauseRestartClicked{makeId(Kind::ButtonClick, 19)};  // 0x44ca10 frontend::pause::onRestartClicked
constexpr ButtonClickId pauseSaveClicked{makeId(Kind::ButtonClick, 20)};  // 0x44ca80 frontend::pause::onSaveClicked
constexpr ButtonClickId widescreenClicked{makeId(Kind::ButtonClick, 21)};  // 0x44d270 frontend::pause::onWidescreenClicked
constexpr ButtonClickId postgameSaveKnockoutClicked{makeId(Kind::ButtonClick, 22)};  // 0x44e460 frontend::menuscreens::postgameSaveKnockoutClicked
constexpr ButtonClickId postgameSaveTournamentClicked{makeId(Kind::ButtonClick, 23)};  // 0x44e480 frontend::menuscreens::postgameSaveTournamentClicked
constexpr ButtonClickId postgameSaveGhostClicked{makeId(Kind::ButtonClick, 24)};  // 0x44e4a0 frontend::menuscreens::postgameSaveGhostClicked
constexpr ButtonClickId postgameMainMenuClicked{makeId(Kind::ButtonClick, 25)};  // 0x44e5b0 frontend::menuscreens::postgameMainMenuClicked
constexpr ButtonClickId postgameNetworkMainMenuClicked{makeId(Kind::ButtonClick, 26)};  // 0x44e600 frontend::menuscreens::postgameNetworkMainMenuClicked
constexpr ButtonClickId postgameQuitClicked{makeId(Kind::ButtonClick, 27)};  // 0x44e690 frontend::menuscreens::postgameQuitClicked
constexpr ButtonClickId postgameSaveReplayClicked{makeId(Kind::ButtonClick, 28)};  // 0x44e6a0 frontend::menuscreens::postgameSaveReplayClicked
constexpr ButtonClickId postgameCannotSaveReplay{makeId(Kind::ButtonClick, 29)};  // 0x44e6c0 frontend::menuscreens::postgameCannotSaveReplay
constexpr ButtonClickId postgameViewReplayClicked{makeId(Kind::ButtonClick, 30)};  // 0x44e710 frontend::menuscreens::postgameViewReplayClicked
constexpr ButtonClickId postgameToggleSheets{makeId(Kind::ButtonClick, 31)};  // 0x44e7a0 frontend::menuscreens::postgameToggleSheets
constexpr ButtonClickId recordsDeleteClicked{makeId(Kind::ButtonClick, 32)};  // 0x450eb0 frontend::menuscreens::recordsDeleteClicked
constexpr ButtonClickId setupTwoPlayersClicked{makeId(Kind::ButtonClick, 33)};  // 0x452d40 frontend::menuscreens::setupTwoPlayersClicked
constexpr ButtonClickId setupWebSiteClicked{makeId(Kind::ButtonClick, 34)};  // 0x452e60 frontend::menuscreens::setupWebSiteClicked
constexpr ButtonClickId setupOnePlayerClicked{makeId(Kind::ButtonClick, 35)};  // 0x452f20 frontend::menuscreens::setupOnePlayerClicked
constexpr ButtonClickId nextSlideClicked{makeId(Kind::ButtonClick, 36)};  // 0x453840 frontend::showcase::nextSlide
constexpr ButtonClickId previousSlideClicked{makeId(Kind::ButtonClick, 37)};  // 0x453860 frontend::showcase::previousSlide
constexpr ButtonClickId credits1NextClicked{makeId(Kind::ButtonClick, 38)};  // 0x454e40 frontend::menuscreens::credits1NextClicked
constexpr ButtonClickId playerNameClicked{makeId(Kind::ButtonClick, 39)};  // 0x45cef0 frontend::mainmenu::playerName
constexpr ButtonClickId player2NameClicked{makeId(Kind::ButtonClick, 40)};  // 0x45cf70 frontend::mainmenu::player2Name
constexpr ButtonClickId cameraClicked{makeId(Kind::ButtonClick, 41)};  // 0x45d840 frontend::pause::cameraKey
constexpr ButtonClickId quitToReplayClicked{makeId(Kind::ButtonClick, 42)};  // 0x4b6870 frontend::pause::quitToReplay
constexpr ButtonClickId quitToPostClicked{makeId(Kind::ButtonClick, 43)};  // 0x4b6890 frontend::pause::quitToPost
constexpr ButtonClickId quitToMainClicked{makeId(Kind::ButtonClick, 44)};  // 0x4b68d0 frontend::pause::quitToMain
constexpr ButtonClickId quitToSystemClicked{makeId(Kind::ButtonClick, 45)};  // 0x4b6910 frontend::pause::quitToSystem

// Drawn over a rectangle (RectItem::over +0x54; the screens' code).
constexpr RectOverId loadSaveDescriptionOver{makeId(Kind::RectOver, 0)};  // 0x4470e0 frontend::menuscreens::loadSaveDrawDescription

// A select list's line chosen (SelectItem::told +0x74; the screens' code).
constexpr SelectToldId loadSaveSelectionTold{makeId(Kind::SelectTold, 0)};  // 0x4471a0 frontend::menuscreens::loadSaveSelectionMoved

// A slider moved (SliderItem::changed +0x78; the screens' code, frontend::glue::sliderSetOnMove).
constexpr SliderMovedId tuningEngineMoved{makeId(Kind::SliderMoved, 0)};  // 0x4273e0 frontend::cars::engineMoved
constexpr SliderMovedId tuningBrakesMoved{makeId(Kind::SliderMoved, 1)};  // 0x427470 frontend::cars::brakesMoved
constexpr SliderMovedId tuningSteeringMoved{makeId(Kind::SliderMoved, 2)};  // 0x427500 frontend::cars::steeringMoved
constexpr SliderMovedId tuningGearsMoved{makeId(Kind::SliderMoved, 3)};  // 0x427590 frontend::cars::gearsMoved
constexpr SliderMovedId tuningSuspensionMoved{makeId(Kind::SliderMoved, 4)};  // 0x427620 frontend::cars::suspensionMoved
constexpr SliderMovedId tuningAeroMoved{makeId(Kind::SliderMoved, 5)};  // 0x4276b0 frontend::cars::aeroMoved
constexpr SliderMovedId tuningTiresMoved{makeId(Kind::SliderMoved, 6)};  // 0x427740 frontend::cars::tiresMoved
constexpr SliderMovedId menuMusicMoved{makeId(Kind::SliderMoved, 7)};  // 0x437990 frontend::options::audioMenuMusicMoved
constexpr SliderMovedId raceMusicMoved{makeId(Kind::SliderMoved, 8)};  // 0x4379b0 frontend::options::audioRaceMusicMoved
constexpr SliderMovedId effectsVolumeMoved{makeId(Kind::SliderMoved, 9)};  // 0x4379d0 frontend::options::audioEffectsMoved
constexpr SliderMovedId engineVolumeMoved{makeId(Kind::SliderMoved, 10)};  // 0x437a20 frontend::options::audioEngineMoved
constexpr SliderMovedId speechVolumeMoved{makeId(Kind::SliderMoved, 11)};  // 0x437a70 frontend::options::audioSpeechMoved
constexpr SliderMovedId axisMoved{makeId(Kind::SliderMoved, 12)};  // 0x442ef0 frontend::options::onAxisMoved
constexpr SliderMovedId forceStrengthMoved{makeId(Kind::SliderMoved, 13)};  // 0x447b60 frontend::options::onStrengthMoved
constexpr SliderMovedId forceRoadEffectsMoved{makeId(Kind::SliderMoved, 14)};  // 0x447c40 frontend::options::forceRoadEffectsMoved
constexpr SliderMovedId forceCollisionMoved{makeId(Kind::SliderMoved, 15)};  // 0x447c70 frontend::options::forceCollisionMoved
constexpr SliderMovedId forceEngineMoved{makeId(Kind::SliderMoved, 16)};  // 0x447ca0 frontend::options::forceEngineMoved
constexpr SliderMovedId forceBodyRollMoved{makeId(Kind::SliderMoved, 17)};  // 0x447cd0 frontend::options::forceBodyRollMoved
constexpr SliderMovedId forceRoadGripMoved{makeId(Kind::SliderMoved, 18)};  // 0x447d50 frontend::options::forceRoadGripMoved
constexpr SliderMovedId effectsIntensityMoved{makeId(Kind::SliderMoved, 19)};  // 0x448570 frontend::options::onEffectsIntensityMoved
constexpr SliderMovedId pauseIntensityMoved{makeId(Kind::SliderMoved, 20)};  // 0x44cf70 frontend::pause::intensityMoved
constexpr SliderMovedId mapCopMoved{makeId(Kind::SliderMoved, 21)};  // 0x44cfa0 frontend::pause::mapCopMoved
constexpr SliderMovedId mapRacerMoved{makeId(Kind::SliderMoved, 22)};  // 0x44cfe0 frontend::pause::mapRacerMoved
constexpr SliderMovedId mapFirstCopMoved{makeId(Kind::SliderMoved, 23)};  // 0x44d020 frontend::pause::mapFirstCopMoved
constexpr SliderMovedId mapFirstRacerMoved{makeId(Kind::SliderMoved, 24)};  // 0x44d060 frontend::pause::mapFirstRacerMoved
constexpr SliderMovedId mapSecondCopMoved{makeId(Kind::SliderMoved, 25)};  // 0x44d0a0 frontend::pause::mapSecondCopMoved
constexpr SliderMovedId mapSecondRacerMoved{makeId(Kind::SliderMoved, 26)};  // 0x44d0e0 frontend::pause::mapSecondRacerMoved
constexpr SliderMovedId interiorZoomMoved{makeId(Kind::SliderMoved, 27)};  // 0x454cf0 frontend::showcase::zoomMoved

// A dialog answered (0x558b18; handed to the dialog openers by the screens' code).
constexpr DialogAnswerId tuningDefaultsAnswered{makeId(Kind::DialogAnswer, 0)};  // 0x427d80 frontend::cars::defaultsAnswered
constexpr DialogAnswerId controlsResetAnswered{makeId(Kind::DialogAnswer, 1)};  // 0x43d410 frontend::options::onResetAnswered
constexpr DialogAnswerId gameNameAnswered{makeId(Kind::DialogAnswer, 2)};  // 0x43f640 frontend::connect::gameNameAnswer
constexpr DialogAnswerId addressAnswered{makeId(Kind::DialogAnswer, 3)};  // 0x43f680 frontend::connect::addressAnswer
constexpr DialogAnswerId tcpAnswered{makeId(Kind::DialogAnswer, 4)};  // 0x43f760 frontend::connect::tcpAnswer
constexpr DialogAnswerId protocolListAnswered{makeId(Kind::DialogAnswer, 5)};  // 0x43f7e0 frontend::connect::protocolListAnswer
constexpr DialogAnswerId serialAnswered{makeId(Kind::DialogAnswer, 6)};  // 0x43f960 frontend::connect::serialAnswer
constexpr DialogAnswerId phoneAnswered{makeId(Kind::DialogAnswer, 7)};  // 0x43fa00 frontend::connect::phoneAnswer
constexpr DialogAnswerId modemAnswered{makeId(Kind::DialogAnswer, 8)};  // 0x43faf0 frontend::connect::modemAnswer
constexpr DialogAnswerId raceNetMissingAnswered{makeId(Kind::DialogAnswer, 9)};  // 0x43fc20 frontend::connect::raceNetMissingAnswer
constexpr DialogAnswerId raceNetAnswered{makeId(Kind::DialogAnswer, 10)};  // 0x43fc50 frontend::connect::raceNetAnswer
constexpr DialogAnswerId multiLeaveAnswered{makeId(Kind::DialogAnswer, 11)};  // 0x43fcb0 frontend::mainmenu::multiLeaveAnswer
constexpr DialogAnswerId loadSaveDeleteAnswered{makeId(Kind::DialogAnswer, 12)};  // 0x446ff0 frontend::menuscreens::loadSaveDeleteAnswered
constexpr DialogAnswerId overwriteAnswered{makeId(Kind::DialogAnswer, 13)};  // 0x447800 frontend::pause::overwriteAnswered
constexpr DialogAnswerId saveNameAnswered{makeId(Kind::DialogAnswer, 14)};  // 0x4478c0 frontend::pause::saveNameAnswered
constexpr DialogAnswerId raceName1Answered{makeId(Kind::DialogAnswer, 15)};  // 0x44af90 port::loop::player1NameAnswerOf
constexpr DialogAnswerId raceName2Answered{makeId(Kind::DialogAnswer, 16)};  // 0x44b040 port::loop::player2NameAnswerOf
constexpr DialogAnswerId quitAnswered{makeId(Kind::DialogAnswer, 17)};  // 0x44b0f0 port::loop::quitAnswerOf
constexpr DialogAnswerId pauseLeaveAnswered{makeId(Kind::DialogAnswer, 18)};  // 0x44c610 frontend::pause::leaveAnswered
constexpr DialogAnswerId pauseRestartAnswered{makeId(Kind::DialogAnswer, 19)};  // 0x44c670 frontend::pause::restartAnswered
constexpr DialogAnswerId quitChoiceAnswered{makeId(Kind::DialogAnswer, 20)};  // 0x44c730 frontend::pause::quitChoiceAnswered
constexpr DialogAnswerId postgameLeaveAnswered{makeId(Kind::DialogAnswer, 21)};  // 0x44e510 frontend::menuscreens::postgameLeaveAnswered
constexpr DialogAnswerId recordsDeleteAnswered{makeId(Kind::DialogAnswer, 22)};  // 0x450e50 frontend::menuscreens::recordsDeleteAnswered
constexpr DialogAnswerId setupRaceAnswered{makeId(Kind::DialogAnswer, 23)};  // 0x452ac0 frontend::menuscreens::setupRaceAnswered
constexpr DialogAnswerId setupWebSiteRefused{makeId(Kind::DialogAnswer, 24)};  // 0x452d80 frontend::menuscreens::setupWebSiteRefused
constexpr DialogAnswerId setupWebSiteAnswered{makeId(Kind::DialogAnswer, 25)};  // 0x452de0 frontend::menuscreens::setupWebSiteAnswered
constexpr DialogAnswerId playerNameAnswered{makeId(Kind::DialogAnswer, 26)};  // 0x45cdd0 frontend::mainmenu::playerNameAnswer
constexpr DialogAnswerId player2NameAnswered{makeId(Kind::DialogAnswer, 27)};  // 0x45ce60 frontend::mainmenu::player2NameAnswer
constexpr DialogAnswerId cameraAnswered{makeId(Kind::DialogAnswer, 28)};  // 0x45d770 frontend::pause::cameraAnswered
constexpr DialogAnswerId quitToAnswered{makeId(Kind::DialogAnswer, 29)};  // 0x4b67b0 frontend::pause::quitToAnswered

// The pause screens' save written (0x5591cc; askSaveName).
constexpr SaveWriteId seriesSaveWrite{makeId(Kind::SaveWrite, 0)};  // 0x446550 frontend::pause::writeSeriesSave
constexpr SaveWriteId ghostSaveWrite{makeId(Kind::SaveWrite, 1)};  // 0x446780 load::ghostKeptAs
constexpr SaveWriteId tournamentSaveWrite{makeId(Kind::SaveWrite, 2)};  // 0x4468c0 frontend::pause::writeTournamentSave
constexpr SaveWriteId replaySaveWrite{makeId(Kind::SaveWrite, 3)};  // 0x446a10 load::replayKeptAs

// Whether a save of that name is there (0x5591d0; askSaveName).
constexpr SaveExistsId seriesSaveExists{makeId(Kind::SaveExists, 0)};  // 0x446510 frontend::pause::seriesSaveExists
constexpr SaveExistsId ghostSaveExists{makeId(Kind::SaveExists, 1)};  // 0x446740 frontend::pause::ghostExists
constexpr SaveExistsId tournamentSaveExists{makeId(Kind::SaveExists, 2)};  // 0x446950 frontend::pause::tournamentSaveExists
constexpr SaveExistsId replaySaveExists{makeId(Kind::SaveExists, 3)};  // 0x446a90 frontend::pause::replayExists

// A language's test of a character or a line (the table 0x558c7c, seven languages of five).
constexpr CharTestId charInRange{makeId(Kind::CharTest, 0)};  // 0x443510 frontend::menulists::byteInRange
constexpr CharTestId textInRange{makeId(Kind::CharTest, 1)};  // 0x443520 frontend::menulists::textInRange
constexpr CharTestId charOfAddress{makeId(Kind::CharTest, 2)};  // 0x4435c0 frontend::menulists::characterOfAddress
constexpr CharTestId textOfAddress{makeId(Kind::CharTest, 3)};  // 0x4435e0 frontend::menulists::textOfAddress
constexpr CharTestId charInRangeAgain{makeId(Kind::CharTest, 4)};  // 0x443620 frontend::menulists::byteInRangeAgain
}  // namespace id

/* ---- How the registry is filled ----
 *
 * Each group of files has a file of its own that puts its handlers (menu_handlers_*.cpp): each ID
 * of menu::id given its game's address (the bridge's) and its function.  Only for those files. */
namespace detail
{
class Registrar
{
public:
    explicit Registrar(void* registry) : m_registry(registry) {}
    template <Kind K>
    void put(Id<K> id, u32 address, const char* name, Fn<K> fn)
    {
        putErased(K, id.value, address, name, reinterpret_cast<Erased>(fn));
    }

private:
    void putErased(Kind kind, u32 id, u32 address, const char* name, Erased fn);
    void* m_registry;
};

// menu_handlers.cpp (the lead's: the handlers in files outside the menus'), menu_handlers_engine.cpp
// (group A), menu_handlers_widgets.cpp (B), menu_handlers_screens1.cpp (C), menu_handlers_screens2.cpp (D).
void putOutside(Registrar& r);
void putEngine(Registrar& r);
void putWidgets(Registrar& r);
void putScreens1(Registrar& r);
void putScreens2(Registrar& r);
}  // namespace detail

}  // namespace menu
}  // namespace nfs3hp

#endif
