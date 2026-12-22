#include "game_settings.h"
#include "port_loop.h"
#include "menu_handlers.h"
#include "diag_hooks.h"
#include "port_text.h"
#include "native_ea_memory.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_draw.h"
#include "native_frontend_menulists.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_menupointer.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_screen.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_connect.h"
#include "native_frontend_loop.h"
#include "native_frontend_menuresults.h"
#include "native_frontend_cars.h"
#include "native_frontend_hudedit.h"
#include "native_frontend_main.h"
#include "native_frontend_menustart.h"
#include "native_frontend_options.h"
#include "native_frontend_pause.h"
#include "native_frontend_showcase.h"
#include "native_frontend_simviews.h"
#include "native_frontend_tracks.h"
#include "native_frontend_view.h"
#include "native_frontend_text.h"
#include "native_frontend_appfiles.h"
#include "native_graphics.h"
#include "native_render.h"
#include "port_sound_speech.h"

#include "native_load_cardb.h"
#include "native_load_saves.h"
#include "crt.h"
#include "port_buttons.h"
#include "port_dialogs.h"
#include "port_draw2d.h"
#include "port_fields.h"
#include "port_menus.h"
#include "port_obj3d.h"
#include "port_sound_effects.h"
#include "port_sound_music.h"
#include "port_thrash.h"

#include "menu_records.h"
#include "native_arena.h"
#include "os_threads.h"

#include <SDL3/SDL.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

/* The menu loop and what it moves through, rewritten (port.h says how): the
 * screen shown, its items drawn layer by layer, the item selected with the
 * keys or found under the mouse, a key handed to the item that has it, and the
 * screens gone to and come back from.
 *
 * The screen shown is a pointer into the table of screens (0x559230); the
 * screens left for it are a stack of 20 (0x662800), the one Back returns to
 * first.  A screen's selected item is an index from its first item, 100 for
 * none.  An item has handlers of its own, set by its widget: as the screen
 * opens (+0x24) and closes (+0x28), to draw it (+0x2c, told whether it is the
 * one selected), for a key (+0x30), once it is up (+0x34) and on every pass
 * (+0x38).  An item can be greyed (its state's bit 0), hidden (kHidden), or,
 * in a network race's lobby, closed to all but the "racenow" button (and the
 * port's: to Back, on the screens opened from the lobby, readyMayGoBack).
 *
 * The same screens serve a race as its pause screens (0x559234 set, their
 * own loop at 0x44bac0): no fades then, no art of their own, and only the
 * items marked for it.
 *
 * Each function is C++ on the records (menu_records.h): its locals C++, what
 * it calls called as C++, the texts and the art's path the host's; the item
 * and screen handlers the records hold through their IDs (menu_handlers.h).
 * A function gives back only what its callers read, by what it is (the item
 * found, the answer that left a screen ...). */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{
namespace port
{
namespace loop
{

namespace
{

/* ---- The records (menu_records.h) ---- */

using menu::Item;
using menu::Screen;

/* The state word's bits (and the flags byte's, above it). */
constexpr uint16_t kUnusable = menu::kGreyedWord;      // greyed out
constexpr uint16_t kHasKeys = menu::kHasKeysWord;       // the item has the keys to itself: an open list
constexpr uint16_t kInRaceToo = menu::kInRaceTooWord;   // shown in the pause screens too
constexpr uint16_t kGreyAndHide = menu::kGreyedAndHiddenWord;
constexpr uint16_t kNotSelectable = 0x1301;
constexpr uint16_t kNotUnderMouse = 0x1101;
constexpr uint16_t kHiddenFlag = menu::kHiddenWord;     // the flags byte's kHidden, in the word
constexpr uint16_t kDisabledState = menu::kGreyedWord;

constexpr int16_t kNoItem = menu::kNoItem;   // selected: none
constexpr u32 kButton = menu::kButton;

/* ---- The game's variables ---- */

// The screens (the first is the one the loop goes back to), their count, the
// items, the widgets' registry.
constexpr Records<Screen> kScreens{menu::kScreens};
constexpr Var<int32_t> kScreenCount{menu::kScreenCount};
constexpr Records<Item> kItems{menu::kItems};
constexpr u32 kWidgetsAt = menu::kWidgets;

// The loop's state.
constexpr Var<u32> kCurrentMenu{menu::kCurrentScreen};
constexpr Table<u32> kHistory{0x662800};
constexpr u32 kHistorySize = 20;
constexpr Var<u32> kInRace{0x559234};       // the menus are a race's pause screens
constexpr Var<u32> kAfterRace{0x662968};    // the menus opened on "postgame"
constexpr Var<int16_t> kNetworkGame{0x7a22dc};        // set up to race others over a network
constexpr Var<u32> kNetworkConnected{0x7a22e0};
constexpr Var<int16_t> kNetworkHost{0x7a22da};        // this machine sets the network race up
constexpr Var<u32> kMouseX{0x55e5e4};
constexpr Var<u32> kMouseY{0x55e5e8};
constexpr Var<u32> kMouseBlocked{0x5556d0};  // the network screens have the mouse
constexpr Var<uint8_t> kMouseHeld{0x559250};   // the item under the mouse stays the selected one
// The depth range 2D is drawn in: one for the five lowest layers, one above.
constexpr Var<u32> kDepthNear{0x563aa8};
constexpr Var<u32> kDepthFar{0x563aac};
constexpr u32 kFloatAlmostOne = 0x3f7fff00;
constexpr u32 kFloatTiny = 0x37800080;

// The help box (0x449aa0).
constexpr Var<u32> kHelpMenu{0x559248};      // the screen it was for
constexpr Var<u32> kHelpNeedsMove{0x559238}; // not before the pointer moves on a new screen
constexpr Var<u32> kHelpLastX{0x55923c};     // where the pointer was
constexpr Var<u32> kHelpLastY{0x559240};
constexpr Var<u32> kHelpDue{0x662950};       // the tick it shows at
constexpr Var<u32> kHelpItem{0x559244};      // the item it is shown for, -1 for none
constexpr Var<u32> kHelpText{0x55924c};
constexpr Var<u32> kHelpFade{0x662964};      // 0 or 255
constexpr Var<u32> kHelpX{0x662958};
constexpr Var<u32> kHelpY{0x66295c};
constexpr Var<u32> kHelpWidth{0x662960};
constexpr Var<u32> kHelpHeight{0x662954};
constexpr Var<u32> kHelpAlpha{0x559450};     // float, 0.9 with translucency
constexpr u32 kHelpFont = 0x12;
constexpr u32 kHelpWrap = 380;
constexpr u32 kHelpBoxColour = 0xff4b6cad;
constexpr u32 kHelpTextColour = 0x488cfd;
constexpr u32 kFloatOne = 0x3f800000;
constexpr u32 kFloatPoint9 = 0x3f666666;
constexpr Var<u32> kTicks{0x79c1a4};         // the game's clock
constexpr Var<uint8_t> kDisplayFlags{0x7a3a58};
constexpr uint8_t kNoTranslucency = 0x02;      // no fades, an opaque help box
constexpr Var<u32> kDrawColour{0x563aa4};    // what 2D is drawn with, alpha on top

// The race settings 0x44be60 keeps consistent (see there), and what it last
// saw of them.
constexpr u32 kTournament = 1;
constexpr u32 kKnockout = 2;
constexpr u32 kHotPursuit = 3;
constexpr Var<u32> kSeen4d0{0x559258};       // -1 before the first pass
constexpr Var<u32> kSeen4d4{0x55925c};
constexpr Var<u32> kSeenRaceType{0x559260};
constexpr Var<u32> kSetting292c{0x55292c};
constexpr Var<uint16_t> kSetting639c{0x55639c};
constexpr Var<u32> kValue5d004{0x55d004};
constexpr Var<int16_t> kNetworkSetting2276{0x7a2276};
constexpr Var<u32> kNetworkSettingE5d0{0x55e5d0};

// The loop's (0x44b230).
constexpr Var<u32> kLastAction{0x66296c};    // what left the last screen
constexpr Var<u32> kScreenUp{0x8b7630};      // a screen is being shown
constexpr Var<u32> kFlagEb10{0x55eb10};
constexpr Var<u32> kFrontendArt{0x559228};   // mmnu.qfs (or .fsh), loaded once
constexpr Var<u32> kScreenShapes{0x55922c};  // a screen's own, let go as it closes
constexpr Var<u32> kAfterMovieScreen{0x559224};  // the screen a movie goes on to, by name
constexpr Var<uint8_t> kNoHelpFlags{0x55eb2e}; // 0x10 or 0x20, no help box
constexpr Var<uint8_t> kQuitting{0x559251};    // Yes was the answer
constexpr Var<u32> kNoQuitQuestion{0x55e894};
constexpr Var<u32> kSuspended{0x559444};     // the game's window gone to the background
constexpr Var<u32> kResumed{0x55fec0};
constexpr Var<u32> kFade{0x559c60};          // a screen's fade out, to 500
constexpr Var<u32> kFadeIn{0x559c68};
constexpr u32 kArtFolder = 0x7a2db4;
// The dialogs the loop opens, their lines and buttons.
constexpr u32 kDialogLines = 0x662970;
constexpr u32 kDialogButtons = 0x66297c;
constexpr u32 kQuitQuestion = 0xf4;
constexpr u32 kQuitYes = 0xc4;
constexpr u32 kQuitNo = 0xc5;
constexpr u32 kPlayer1NameTitle = 0xc9;
constexpr u32 kPlayer2NameTitle = 0xca;
constexpr u32 kPlayer1Default = 0xfa;        // "Player 1"
constexpr u32 kPlayer2Default = 0xfb;
constexpr u32 kNameDialogLine2 = 0xf8;
constexpr u32 kNameDialogOk = 0xf9;
constexpr u32 kNameDialogCancel = 0xc6;
constexpr u32 kPlayerNameLength = 10;
// What leaves a screen (its handlers' results, the loop's actions).
constexpr u32 kBackToFirst = 4;              // back screen by screen to the first one
constexpr u32 kGoOn = 5;                     // to the selected button's nextmenu
constexpr u32 kRace = 6;                     // the menus left for the race
constexpr u32 kRace7 = 7;
constexpr u32 kMoviePlayed = 9;              // the attract-mode movie has played over the screen
constexpr u32 kQuit = 10;
constexpr u32 kOut = 11;                     // Back from the first screen
// The dialogs' answers, and what a dialog's callback is told.
constexpr u32 kDialogEnter = 1;              // Enter, or a click
constexpr u32 kDialogEscape = 3;
constexpr Var<u32> kInputFromMouse{0x664658};

// Keys, as 0x451960 gives them: ASCII, or a scan code in the high byte.
constexpr uint16_t kKeyEnter = 0x0d;
constexpr uint16_t kKeyEscape = 0x1b;
constexpr uint16_t kKeyUp = 0x4800;
constexpr uint16_t kKeyLeft = 0x4b00;
constexpr uint16_t kKeyRight = 0x4d00;
constexpr uint16_t kKeyDown = 0x5000;

// What a key handler or a screen's handler returns.
constexpr u32 kHandled = 2;                  // taken, and nothing more: 0 to the loop
constexpr u32 kKeyEscapeButton = 0x0d;       // what the Escape button is handed

// Sounds, 0x4181d0(sound, volume).
constexpr u32 kSoundMove = 0;
constexpr u32 kSoundBack = 3;
constexpr u32 kSoundEnter = 4;
constexpr u32 kSoundLeave = 5;
constexpr u32 kSoundStart = 7;
constexpr u32 kVolumeFull = 0x7f;
constexpr u32 kVolumeTick = 0x2d;

// The game's strings.
constexpr u32 kRaceNow = 0x538fb4, kEscape = 0x538fbc, kIpx = 0x538fc4, kPostGame = 0x539048;
constexpr u32 kMainMult = 0x537944;  // the lobby's screen, "mainmult"
constexpr u32 kMmnu = 0x538fc8, kQfsFormat = 0x538fd0, kFshFormat = 0x538fdc;
constexpr u32 kOpponent = 0x538fe8, kCar1 = 0x538ff4, kCar2 = 0x538ffc;
constexpr u32 kShowcaseScreen = 0x539084, kInteriorScreen = 0x539090, kHistoryScreen = 0x53909c;
constexpr u32 kCompareScreen = 0x5390a4;

/* ---- Small things ---- */

u32 word(App* app, u32 at)
{
    return app->getMemory<u32>(at);
}

void setWord(App* app, u32 at, u32 value)
{
    app->getMemory<u32>(at) = value;
}

uint8_t byteAt(App* app, u32 at)
{
    return app->getMemory<uint8_t>(at);
}

void setByte(App* app, u32 at, uint8_t value)
{
    app->getMemory<uint8_t>(at) = value;
}

void copyString(App* app, u32 to, u32 from)
{
    for (;; ++to, ++from)
    {
        // Either end may be a settings field (a player's name).
        const uint8_t c = placeAt<uint8_t>(app, from);
        placeAt<uint8_t>(app, to) = c;
        if (c == 0)
            break;
    }
}

/* The loop's action set (a C++ variable; the code's [ebp - 0x10]). */
void set(u32& action, u32 value)
{
    action = value;
}

/* A string of the game's memory by its host pointer, null for none. */
const char* textOf(App* app, u32 at)
{
    return at != 0 ? &app->getMemory<char>(at) : nullptr;
}

/* The item `index` of the table, its address. */
u32 itemAt(int32_t index)
{
    return kItems.address(index);
}

Screen& screen(App* app, u32 at)
{
    return record<Screen>(app, at);
}

Item& item(App* app, u32 at)
{
    return record<Item>(app, at);
}

/* A screen's first item, and the item `offset` from it. */
int32_t firstItem(App* app, u32 menu)
{
    return screen(app, menu).firstItem;
}

u32 menuItem(App* app, u32 menu, int32_t offset)
{
    return itemAt(firstItem(app, menu) + offset);
}

bool isEnd(App* app, u32 at)
{
    return item(app, at).type == 0;
}

/* The game being run: its memory and its thread. */
struct Game
{
    App* app;
};

/* ---- The handlers the screens and items hold ----
 *
 * A screen's handlers (+0x08 as it opens, +0x0c as it closes, +0x10 every pass) and an item's (+0x24 to
 * +0x38) are IDs (menu_handlers.h): the screens' by their name, from the exe's table at 0x555c48, the items'
 * from their widget's template (port::menus copies both, the tables turned into IDs as the menus load),
 * where the screens' own code puts others as a screen opens (cedbasic's, audfeed's, control1's, the dead
 * zones', the force feedback's, pscntl1's, the HUD layouts' keys; the volume, axis and slider drawings;
 * postgame's awards), and port::connect and port::display theirs (menu::add, menu::replace).  Each is
 * called through menu::, handed the item or the screen it is for; its answer is what the loop reads. */

/* An item's kOnShown handler (+0x34), the screen up. */
u32 itemShownBy(Game& g, u32 handler, u32 item)
{
    return menu::onShown(g.app, handler, item);
}

/* An item's kOnPass handler (+0x38), every pass. */
u32 itemPassBy(Game& g, u32 handler, u32 item)
{
    return menu::onPass(g.app, handler, item);
}

/* An item's kOnHide handler (+0x28), the screen closing. */
u32 itemHideBy(Game& g, u32 handler, u32 item)
{
    return menu::onHide(g.app, handler, item);
}

/* An item's kOnKey handler (+0x30). */
u32 itemKeyBy(Game& g, u32 handler, u32 item, u32 screen, u32 key)
{
    return menu::onKey(g.app, handler, item, screen, key);
}

/* An item's kOnDraw handler (+0x2c): `selected` whether it is the one selected. */
u32 itemDrawBy(Game& g, u32 handler, u32 item, u32 selected)
{
    return menu::onDraw(g.app, handler, item, selected);
}

/* A screen's onEnter handler (+0x08), the screen opening. */
u32 screenEnterBy(Game& g, u32 handler, u32 screen)
{
    return menu::onEnter(g.app, handler, screen);
}

/* A screen's onExit handler (+0x0c), the screen closing: `how` it was left. */
u32 screenExitBy(Game& g, u32 handler, u32 screen, u32 how)
{
    return menu::onExit(g.app, handler, screen, how);
}

/* A screen's onFrame handler (+0x10), every pass; nonzero leaves it. */
u32 screenFrameBy(Game& g, u32 handler, u32 screen)
{
    return menu::onFrame(g.app, handler, screen);
}


/* ---- The selection ---- */

/* The port's: whether a machine that said it is ready may go back from the screen shown.  The game closes every
 * screen to all but RACE then, so from the car screen there was no way back to the lobby's players, and nothing
 * told why.  Not the host, whose race is starting; not the lobby itself nor the screen after a race, whose Back
 * leaves the others.  The screen gone back to opens not ready, as every screen does (screen::loadScreenArt), and
 * the others are told (netsession::lobbyChanged).  A race the host starts meanwhile waits for that screen
 * (menulists::panelFrame). */
bool readyMayGoBack(Game& g, u32 menu)
{
    App* app = g.app;
    return menu != 0 && kNetworkHost(app) == 0 && kAfterRace(app) == 0
        && crt::strcmp(g.app, screen(app, menu).name, kMainMult) != 0;
}

/* 0x4499b0's: whether an item can be used: in a network race's locked lobby,
 * only the one whose codelink names "racenow" -- and the port's, Back where
 * readyMayGoBack lets it. */
int32_t itemUsableCore(Game& g, u32 at)
{
    App* app = g.app;
    if (kNetworkConnected(app) == 0 || gameSettings(app).networkLobby == 0 || kInRace(app) != 0)
        return 1;
    const u32 matched = menus::codelinkMatched(g.app, item(app, at).codelink, kRaceNow);
    if (matched != 0)
        return 1;
    return readyMayGoBack(g, kCurrentMenu(app))
            && menus::codelinkMatched(g.app, item(app, at).codelink, kEscape) != 0 ? 1 : 0;
}

/* An item's state word as selection reads it: greyed out too when it is not
 * usable now (0x4499b0). */
int32_t selectionState(Game& g, u32 at)
{
    uint16_t state = item(g.app, at).stateWord();
    const int32_t usable = itemUsableCore(g, at);
    if (usable == 0)
        state |= kUnusable;
    return state;
}

/* 0x4499f0's: whether a key may act on a screen: always, but in a locked
 * lobby while the network is idle only on a usable item, and never Escape
 * (the port's: but where readyMayGoBack lets it). */
int32_t keyAllowedCore(Game& g, u32 menu, uint16_t key)
{
    App* app = g.app;
    if (kNetworkConnected(app) == 0 || gameSettings(app).networkLobby == 0 || kInRace(app) != 0)
        return 1;
    const u32 busy = frontend::menulists::panelBusy(g.app);
    if (busy != 0)
        return 1;
    if (key == kKeyEscape)
        return readyMayGoBack(g, menu) ? 1 : 0;
    const Screen& s = screen(app, menu);
    if (s.selected == kNoItem)
        return 0;
    const int32_t usable = itemUsableCore(g, menuItem(app, menu, s.selected));
    return usable != 0 ? 1 : 0;
}

/* 0x449e50's: whether the item `offset` of a screen can be selected. */
int32_t selectableCore(Game& g, int32_t offset, u32 menu)
{
    if (offset < 0 || offset == kNoItem)
        return 0;
    const int32_t state = selectionState(g, menuItem(g.app, menu, offset));
    return (state & kNotSelectable) == 0 ? 1 : 0;
}

/* 0x449ea0's: the mouse pointer moved onto the selected item, three quarters
 * along it and halfway down. */
void pointAtSelectedCore(Game& g, u32 menu)
{
    App* app = g.app;
    const Screen& s = screen(app, menu);
    if (s.selected == kNoItem)
        return;
    const Item& it = item(app, menuItem(app, menu, s.selected));
    const int32_t x = it.boxLeft + 3 * it.boxWidth / 4;
    kMouseX.set(app, u32(x));
    const int32_t y = it.boxTop + it.boxHeight / 2;
    kMouseY.set(app, u32(y));
    frontend::screen::setPointer(g.app, u32(x), u32(y));
    return;
}

/* What selecting another item ends with: the one left kept as the previous
 * when it could be selected, a tick when the selection moved -- in that order
 * going forward, the other way round going back -- and the pointer on the
 * new one. */
void afterSelecting(Game& g, u32 menu, int16_t was, bool forward)
{
    App* app = g.app;
    auto keepPrevious = [&] {
        const int32_t ok = selectableCore(g, int32_t(was), menu);
        if (ok != 0)
            screen(app, menu).previous = was;
    };
    if (forward)
        keepPrevious();
    if (screen(app, menu).selected != was)
        playMenuEffectOf(g.app, int32_t(kSoundMove), int32_t(kVolumeFull));
    if (!forward)
        keepPrevious();
    pointAtSelectedCore(g, menu);
}

/* The previous selection back when the one selected cannot be: whether it was. */
int32_t backToPrevious(Game& g, u32 menu, int16_t was)
{
    App* app = g.app;
    if (was != kNoItem)
    {
        const int32_t ok = selectableCore(g, int32_t(was), menu);
        if (ok != 0)
            return 0;
    }
    const int16_t previous = screen(app, menu).previous;
    const int32_t ok = selectableCore(g, int32_t(previous), menu);
    if (ok == 0)
        return 0;
    screen(app, menu).selected = screen(app, menu).previous;
    return 1;
}

/* 0x449f30's: the item before the selected one that can be selected, round
 * from the first to the last; with none selected, the last of them.  Not
 * while the selected item has the keys. */
void selectPreviousCore(Game& g, u32 menu)
{
    App* app = g.app;
    const int16_t was = screen(app, menu).selected;
    if (was != kNoItem && (item(app, menuItem(app, menu, was)).stateWord() & kHasKeys) != 0)
        return;
    const int32_t back = backToPrevious(g, menu, was);
    if (!back)
    {
        if (screen(app, menu).selected == kNoItem)
        {
            for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
            {
                const int32_t state = selectionState(g, itemAt(index));
                if ((state & kNotSelectable) == 0)
                    screen(app, menu).selected = int16_t(index - firstItem(app, menu));
            }
        }
        else
        {
            for (;;)
            {
                Screen& s = screen(app, menu);
                if (s.selected != 0)
                    s.selected = int16_t(s.selected - 1);
                else
                    while (!isEnd(app, menuItem(app, menu, s.selected + 1)))
                        s.selected = int16_t(s.selected + 1);
                const int32_t state = selectionState(g, menuItem(app, menu, s.selected));
                if ((state & kNotSelectable) == 0)
                    break;
            }
        }
    }
    afterSelecting(g, menu, was, false);
}

/* 0x44a0c0's: the item after the selected one that can be selected, round
 * from the last to the first; with none selected, the first of them. */
void selectNextCore(Game& g, u32 menu)
{
    App* app = g.app;
    const int16_t was = screen(app, menu).selected;
    if (was != kNoItem && (item(app, menuItem(app, menu, was)).stateWord() & kHasKeys) != 0)
        return;
    const int32_t back = backToPrevious(g, menu, was);
    if (!back)
    {
        if (screen(app, menu).selected == kNoItem)
        {
            for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
            {
                const int32_t state = selectionState(g, itemAt(index));
                if ((state & kNotSelectable) == 0)
                {
                    screen(app, menu).selected = int16_t(index - firstItem(app, menu));
                    break;
                }
            }
        }
        else
        {
            for (;;)
            {
                Screen& s = screen(app, menu);
                s.selected = int16_t(s.selected + 1);
                if (isEnd(app, menuItem(app, menu, s.selected)))
                    s.selected = 0;
                const int32_t state = selectionState(g, menuItem(app, menu, s.selected));
                if ((state & kNotSelectable) == 0)
                    break;
            }
        }
    }
    afterSelecting(g, menu, was, true);
}

/* 0x44a240's: a screen's Escape button: the button whose codelink names
 * "escape", the first of them, if it is not greyed out; 0 for none.  Its
 * index from the first item in `offset` (0 for none). */
int32_t escapeButtonCore(Game& g, u32 menu, u32& offset)
{
    App* app = g.app;
    u32 found = 0;
    offset = 0;
    if (menu == 0)
        return 0;
    for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
    {
        const u32 it = itemAt(index);
        const u32 codelink = item(app, it).codelink;
        if (item(app, it).type != kButton || codelink == 0 || found != 0)
            continue;
        const u32 matched = menus::codelinkMatched(g.app, codelink, kEscape);
        if (matched != 0 && (item(app, it).stateWord() & kDisabledState) == 0)
        {
            found = it;
            offset = u32(index - firstItem(app, menu));
        }
    }
    return int32_t(found);
}

/* 0x44a440's: the selected item of the screen shown, by its index in the item
 * table; -1 for none. */
int32_t selectedIndexCore(Game& g)
{
    App* app = g.app;
    const u32 menu = kCurrentMenu(app);
    if (screen(app, menu).selected == kNoItem)
        return -1;
    return firstItem(app, menu) + screen(app, menu).selected;
}

/* 0x44a470's: `it` selected on the screen shown, if it is one of its items:
 * whether it is.  The selection left is kept as the previous when it could be
 * selected. */
int32_t selectItemCore(Game& g, u32 it)
{
    App* app = g.app;
    const u32 menu = kCurrentMenu(app);
    for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
    {
        if (itemAt(index) != it)
            continue;
        const u32 current = kCurrentMenu(app);
        const int32_t ok = selectableCore(g, int32_t(screen(app, current).selected), current);
        if (ok != 0)
            screen(app, current).previous = screen(app, current).selected;
        const u32 shown = kCurrentMenu(app);
        screen(app, shown).selected = int16_t(index - firstItem(app, shown));
        return 1;
    }
    return 0;
}

/* 0x44a660's: whether an item is shown: in the pause screens, only one marked
 * for them. */
bool shownNow(App* app, u32 it)
{
    return !(kInRace(app) != 0 && (item(app, it).stateWord() & kInRaceToo) == 0);
}

/* 0x44a6b0's: the item under the mouse, by its index from the screen's first,
 * -1 for none: the lowest layer first, the first item of it the pointer is
 * inside of.  While a dialog is up, the mouse holds an item, or the selected
 * item has the keys, the selected one; none while the network screens have
 * the mouse.  Moving onto another item ticks. */
int32_t itemUnderMouseCore(Game& g, u32 menu)
{
    App* app = g.app;
    constexpr int32_t kLastLayer = 9999;
    if (kMouseBlocked(app) != 0)
        return -1;
    const u32 dialogUp = dialogs::dialogShownOf(g.app);
    if ((dialogUp & 0xff) != 0 || kMouseHeld(app) != 0
        || (screen(app, menu).selected != kNoItem
            && (item(app, menuItem(app, menu, screen(app, menu).selected)).stateWord() & kHasKeys) != 0))
        return screen(app, menu).selected;
    for (int32_t layer = 0; layer < kLastLayer;)
    {
        int32_t next = kLastLayer;
        for (int16_t index = int16_t(firstItem(app, menu)); !isEnd(app, itemAt(index)); ++index)
        {
            const u32 it = itemAt(index);
            const int32_t state = selectionState(g, it);
            if ((state & kNotUnderMouse) != 0)
                continue;
            const int32_t priority = item(app, it).priority;
            if (priority != layer)
            {
                if (priority < next && priority > layer)
                    next = priority;
                continue;
            }
            const int32_t x = int32_t(kMouseX(app)), y = int32_t(kMouseY(app));
            const int32_t top = item(app, it).boxTop, left = item(app, it).boxLeft;
            if (y <= top || y >= top + item(app, it).boxHeight || x <= left || left + item(app, it).boxWidth <= x)
                continue;
            const int32_t offset = index - firstItem(app, menu);
            if (screen(app, menu).selected != offset && (state & kGreyAndHide) == 0)
                playMenuEffectOf(g.app, int32_t(kSoundMove), int32_t(kVolumeTick));
            return offset;
        }
        layer = next;
    }
    return -1;
}

/* ---- The items ---- */

/* 0x44a860's: every item's kOnShown handler, the screen being up; then the
 * mouse lets go of the item it held (0x44a690's). */
void itemsShownCore(Game& g, u32 menu)
{
    App* app = g.app;
    for (int16_t index = int16_t(firstItem(app, menu)); !isEnd(app, itemAt(index)); ++index)
    {
        const u32 it = itemAt(index);
        if (item(app, it).onShown != 0)
            itemShownBy(g, item(app, it).onShown, it);
    }
    kMouseHeld.set(app, 0);
    return;
}

/* 0x44a8b0's: a pass of the items: each one's kOnPass handler -- 3 or 4
 * from one ends it -- then the selected one's again; the pointer's shape
 * (0x49c0e0) is set from that answer, 12 when a key would not be taken now. */
void passItemsCore(Game& g, u32 menu)
{
    App* app = g.app;
    u32 pointerShape = 0;
    for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
    {
        const u32 it = itemAt(index);
        if (item(app, it).onPass == 0)
            continue;
        const u32 answer = itemPassBy(g, item(app, it).onPass, it);
        if (answer == kBackToFirst || answer == 3)
        {
            frontend::connect::setPointer(g.app, answer);
            return;
        }
    }
    if (screen(app, menu).selected != kNoItem)
    {
        const u32 it = menuItem(app, menu, screen(app, menu).selected);
        if (item(app, it).onPass != 0)
        {
            const u32 answer = itemPassBy(g, item(app, it).onPass, it);
            pointerShape = answer;
        }
    }
    const int32_t allowed = keyAllowedCore(g, menu, 0);
    if (allowed == 0)
        pointerShape = 12;
    frontend::connect::setPointer(g.app, pointerShape);
    return;
}

/* 0x44a960's: every item's kOnShow handler, the screen opening; an item for
 * after a race only, or for before one only, greyed out and hidden when it
 * is not the time for it.  The network screens get theirs.  (Native whole in
 * native_frontend_loop.cpp.) */

/* 0x44a9e0's: every item's kOnHide handler, the screen closing. */
void hideItemsCore(Game& g, u32 menu)
{
    App* app = g.app;
    for (int16_t index = int16_t(firstItem(app, menu)); !isEnd(app, itemAt(index)); ++index)
    {
        const u32 it = itemAt(index);
        if (item(app, it).onHide != 0)
            itemHideBy(g, item(app, it).onHide, it);
    }
    return;
}

/* 0x44aad0's: every item's state and flags back to its widget's template's,
 * the screen opening. */
void resetItemsCore(Game& g, u32 menu)
{
    App* app = g.app;
    for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
    {
        const u32 it = itemAt(index);
        for (u32 widget = kWidgetsAt; word(app, widget) != 0; widget += sizeof(menu::WidgetRow))
        {
            if (word(app, widget) != item(app, it).type)
                continue;
            const u32 from = record<menu::WidgetRow>(app, widget).templ;
            if (from != 0)
                item(app, it).setStateWord(item(app, from).stateWord());
            break;
        }
    }
}

/* ---- The screens ---- */

/* 0x44ae60's: a screen by its name, 0 for none loaded. */
int32_t menuByNameCore(Game& g, u32 name)
{
    App* app = g.app;
    for (u32 index = 0; index < u32(kScreenCount(app)); ++index)
    {
        const u32 differs = crt::strcmp(g.app, name, screen(app, kScreens.address(int32_t(index))).name);
        if (differs == 0)
            return int32_t(kScreens.address(int32_t(index)));
    }
    return 0;
}

/* 0x44aec0's: back to the screen gone from last: off the history (its last
 * place kept as it was), the first screen when there is none. */
void popMenuCore(Game& g)
{
    App* app = g.app;
    const u32 back = kHistory(app, 0);
    for (u32 i = 0; i + 1 < kHistorySize; ++i)
        kHistory.set(app, int32_t(i), kHistory(app, int32_t(i + 1)));
    kCurrentMenu.set(app, back != 0 ? back : kScreens.at);
}

/* 0x44af10's: the screen shown onto the history, before going to another. */
void pushMenuCore(Game& g)
{
    App* app = g.app;
    for (u32 i = kHistorySize - 1; i > 0; --i)
        kHistory.set(app, int32_t(i), kHistory(app, int32_t(i - 1)));
    const u32 menu = kCurrentMenu(app);
    kHistory.set(app, 0, menu);
}

/* 0x44af50's: the history set from a list of screen names, ended by a null
 * (the screens to come back through after a race), then the first of them
 * shown. */
void setHistoryCore(Game& g, const u32* names)
{
    App* app = g.app;
    for (u32 i = 0; names[i] != 0; ++i)
    {
        const int32_t menu = menuByNameCore(g, names[i]);
        if (menu != 0)
            kHistory.set(app, int32_t(i), u32(menu));
    }
    popMenuCore(g);
    return;
}

/* 0x449df0's: whether the keys go to something other than the screen: an
 * open list (an item of the list widgets that has the keys) or a dialog. */
int32_t keysTakenCore(Game& g)
{
    App* app = g.app;
    const int32_t index = selectedIndexCore(g);
    if (index != -1)
    {
        const Item& it = item(app, itemAt(index));
        if ((it.stateWord() & kHasKeys) != 0)
        {
            const u32 type = it.type;
            if (type == 0x11 || type == 0x1d || type == 0x12 || type == 0x13)
                return 1;
        }
    }
    const u32 dialogUp = dialogs::dialogShownOf(g.app);
    return (dialogUp & 0xff) != 0 ? 1 : 0;
}

/* 0x44a2d0's: a key on a screen.  In a network race the network screens see
 * it first; then the keys that work anywhere; then the selected item's key
 * handler.  Whatever none of them took: Escape presses the Escape button
 * (1, the screen left, when there is none), the arrows move the selection.
 * The result is the loop's (kHandled reads as 0). */
int32_t handleKeyCore(Game& g, u32 menu, u32 key)
{
    App* app = g.app;
    const uint16_t code = uint16_t(key);
    const u32 signedCode = u32(int32_t(int16_t(code)));
    u32 result = 0;
    if (kNetworkConnected(app) != 0)
    {
        const u32 taken = frontend::menulists::panelKey(g.app, std::uint16_t(signedCode));
        result = taken;
        if (result != 0)
            return int32_t(result == kHandled ? 0 : result);
        const int32_t allowed = keyAllowedCore(g, menu, code);
        if (allowed == 0)
            return 0;
    }
    if (kAfterRace(app) == 0)
        frontend::menuawards::cheatKey(g.app, signedCode);
    if (screen(app, menu).selected == kNoItem)
    {
        if (code == kKeyEnter)
            return 0;
    }
    else
    {
        const u32 it = menuItem(app, menu, screen(app, menu).selected);
        if (item(app, it).onKey != 0)
        {
            const u32 answer = itemKeyBy(g, item(app, it).onKey, it, menu, signedCode);
            result = answer;
        }
    }
    if (result == 0)
    {
        switch (code)
        {
        case kKeyEscape:
        {
            playMenuEffectOf(g.app, int32_t(kSoundBack), int32_t(kVolumeFull));
            u32 escapeIndex = 0;  // [ebp - 4]
            const int32_t button = escapeButtonCore(g, menu, escapeIndex);
            if (button != 0)
            {
                screen(app, menu).selected = int16_t(escapeIndex);
                screen(app, menu).previous = int16_t(escapeIndex);
                const u32 answer = itemKeyBy(g, item(app, u32(button)).onKey, u32(button), menu, kKeyEscapeButton);
                result = answer;
            }
            else
                result = 1;
            break;
        }
        case kKeyUp:
        case kKeyLeft:
        {
            playMenuEffectOf(g.app, int32_t(kSoundMove), int32_t(kVolumeTick));
            selectPreviousCore(g, menu);
            break;
        }
        case kKeyRight:
        case kKeyDown:
        {
            playMenuEffectOf(g.app, int32_t(kSoundMove), int32_t(kVolumeTick));
            selectNextCore(g, menu);
            break;
        }
        default:
            break;
        }
    }
    return int32_t(result == kHandled ? 0 : result);
}

/* 0x44a4f0's: the screen's items drawn, layer by layer from the highest
 * priority down to 0, each told whether it is the selected one; hidden ones
 * not.  Layers 0 to 4 go in front.  Over a network race, the network screens
 * get each layer's pass (the lobby only its eighth); what they or an item's
 * drawing return, the last nonzero, is the result. */
int32_t drawItemsCore(Game& g, u32 menu)
{
    App* app = g.app;
    int32_t layer = 0;
    for (int16_t index = int16_t(firstItem(app, menu)); !isEnd(app, itemAt(index)); ++index)
    {
        const int32_t priority = item(app, itemAt(index)).priority;
        if (priority > layer)
            layer = priority;
    }
    u32 result = 0;
    for (; layer >= 0; --layer)
    {
        if (layer <= 4)
        {
            kDepthFar.set(app, kFloatAlmostOne);
            kDepthNear.set(app, 0);
        }
        else
        {
            kDepthFar.set(app, kFloatTiny);
            kDepthNear.set(app, kFloatAlmostOne);
        }
        for (int16_t index = int16_t(firstItem(app, menu)); !isEnd(app, itemAt(index)); ++index)
        {
            const u32 it = itemAt(index);
            if (item(app, it).priority != layer)
                continue;
            const u32 isSelected = index == firstItem(app, menu) + screen(app, menu).selected ? 1 : 0;
            if (item(app, it).onDraw != 0 && (item(app, it).stateWord() & kHiddenFlag) == 0)
            {
                const u32 answer = itemDrawBy(g, item(app, it).onDraw, it, isSelected);
                if (answer != 0)
                    result = answer;
            }
        }
        if (kInRace(app) != 0)
        {
            if (kNetworkConnected(app) != 0)
            {
                const u32 framed = frontend::menulists::panelFrame(g.app);
                if (framed != 0)
                    result = framed;
            }
        }
        else if (layer == 8 && kNetworkConnected(app) != 0)
        {
            const u32 differs = crt::strcmp(g.app, screen(app, menu).name, kIpx);
            if (differs != 0)
            {
                const u32 framed = frontend::menulists::panelFrame(g.app);
                if (framed != 0)
                    result = framed;
            }
        }
    }
    kDepthFar.set(app, kFloatTiny);
    kDepthNear.set(app, kFloatAlmostOne);
    return int32_t(result);
}

/* 0x44aa30's: a screen left: its onExit handler (told how, `action`), then,
 * unless a movie played (9) or the pause screens are up, the leaving sound
 * and the items faded out -- drawn again as the fade (0x559c60) runs to 500,
 * twice as fast without fades -- then its items' kOnHide. */
void leaveScreenCore(Game& g, u32 menu, u32 action)
{
    App* app = g.app;
    const u32 step = (kDisplayFlags(app) & kNoTranslucency) != 0 ? 50 : 25;
    if (screen(app, menu).onExit != 0)
        screenExitBy(g, screen(app, menu).onExit, menu, action);
    if (kInRace(app) == 0)
    {
        if (action != kMoviePlayed)
        {
            playMenuEffectOf(g.app, int32_t(kSoundLeave), int32_t(kVolumeFull));
            if ((kDisplayFlags(app) & kNoTranslucency) == 0)
            {
                for (kFade.set(app, step); int32_t(kFade(app)) < 500; kFade.set(app, kFade(app) + step))
                {
                    graphics::windowTakenAndCleared(g.app);
                    drawItemsCore(g, menu);
                    graphics::flipAndWait(g.app);
                }
            }
            kFade.set(app, 0);
        }
        kFadeIn.set(app, 0);
    }
    hideItemsCore(g, menu);
}

/* 0x44ab40's: a screen opened.  Outside a race: the pointer reset, the
 * frontend's art loaded once (mmnu.qfs, else mmnu.fsh, from the art folder),
 * the car screens' backgrounds.  Then no item selected, the items' states
 * from their widgets', the onEnter handler -- its result is this one's --
 * and the items' kOnShow and kOnShown. */
int32_t enterScreenCore(Game& g, u32 menu)
{
    App* app = g.app;
    if (kInRace(app) == 0)
    {
        frontend::connect::setPointer(g.app, 0u);
        draw2d::host::resetScreens(g.app);
        frontend::menupointer::loadPointerArt(g.app);
        if (kFrontendArt(app) == 0)
        {
            // The art's path, made as sprintf makes it ("%s%s.qfs", then ".fsh": the art folder, "mmnu").
            std::string path = crt::host::format(app, kQfsFormat, arena::Words{kArtFolder, kMmnu});
            const u32 qfsArt = frontend::draw::host::loadQfsFlags(g.app, path.c_str(), 0u);
            kFrontendArt.set(app, qfsArt);
            if (kFrontendArt(app) == 0)
            {
                path = crt::host::format(app, kFshFormat, arena::Words{kArtFolder, kMmnu});
                const u32 fshArt = frontend::draw::host::loadQfsFlags(g.app, path.c_str(), 0u);
                kFrontendArt.set(app, fshArt);
            }
        }
        dialogs::loadDialogArtOf(g.app);
        frontend::menuresults::clearMenuArtSlots(g.app);
        const u32 opponentDiffers = crt::strcmp(g.app, screen(app, menu).name, kOpponent);
        bool carScreen = opponentDiffers == 0;
        if (!carScreen)
        {
            const u32 car1Differs = crt::strcmp(g.app, screen(app, menu).name, kCar1);
            carScreen = car1Differs == 0;
        }
        if (!carScreen)
        {
            const u32 car2Differs = crt::strcmp(g.app, screen(app, menu).name, kCar2);
            carScreen = car2Differs == 0;
        }
        if (carScreen)
            frontend::menuresults::loadMenuArtSlots(g.app, kFrontendArt(app));
        frontend::menupointer::loadLogoPictures(g.app);
    }
    screen(app, menu).selected = kNoItem;
    screen(app, menu).previous = screen(app, menu).selected;
    kScreenShapes.set(app, 0);
    resetItemsCore(g, menu);
    u32 result = 0;
    if (screen(app, menu).onEnter != 0)
    {
        const u32 answer = screenEnterBy(g, screen(app, menu).onEnter, menu);
        result = answer;
    }
    frontend::loop::showItems(g.app, menu);
    itemsShownCore(g, menu);
    frontend::appfiles::timerSinceLast(g.app);
    return int32_t(result);
}

/* 0x44b1a0's: the game suspended (0x559444, its window gone to the
 * background): waited out, then the screen closed as on leaving it, `action`
 * 13 (back to the first screen).  Whether it was. */
int32_t waitWhileSuspendedCore(Game& g, u32 menu, u32& action)
{
    App* app = g.app;
    if (kSuspended(app) == 0)
        return 0;
    action = 13;
    do
    {
        // sleep(0) (0x4f0710, the C runtime's): 0 seconds; 0, what the code is told.
        os::threads::sleep(app, 0);
        descriptionServed(g.app);
    } while (kSuspended(app) != 0);
    // THRASH_treset, through the game's pointer to it.
    driver::tReset(app);
    kResumed.set(app, 0);
    render::screenModeSet(g.app, 1u);
    // (The game's code hands the action's address in edx; the handlers take the action, 13 here, and none
    // reads it.)
    if (screen(app, menu).onExit != 0)
        screenExitBy(g, screen(app, menu).onExit, menu, action);
    hideItemsCore(g, menu);
    return 1;
}

/* 0x44af90's, 0x44b040's: the answers of the name dialogs the loop opens
 * when a race is started with no name for player 1 (or, split screen, player
 * 2): Enter (or OK) keeps what was typed -- "Player 1"/"Player 2" if nothing
 * -- and starts the race (5); Cancel or Escape clears it (2). */
int32_t nameAnswerCore(Game& g, u32 answer, u32 close, u32 name, u32 defaultText)
{
    App* app = g.app;
    setByte(app, close, 0);
    u32 result = 0;
    if (answer == kDialogEnter)
    {
        const u32 focus = frontend::dialogs::focusedButton(g.app);
        if (focus == 0 || kInputFromMouse(app) == 0)
        {
            const u32 edited = frontend::dialogs::editText(g.app);
            u32 typed = edited;
            const u32 valid = frontend::text::nameValid(g.app, typed);
            if (valid == 0)
            {
                const u32 defaultName = text::host::lineText(g.app, int32_t(defaultText), u32(0));
                typed = defaultName;
            }
            copyString(app, name, typed);
            result = kGoOn;
            setByte(app, close, 1);
        }
        else if (focus == 1)
        {
            placeAt<uint8_t>(app, name) = 0;
            result = kHandled;
            setByte(app, close, 1);
        }
    }
    else if (answer == kDialogEscape)
    {
        placeAt<uint8_t>(app, name) = 0;
        result = kHandled;
        setByte(app, close, 1);
    }
    return int32_t(result);
}

/* 0x44b0f0's: the answer to "Quit the game?": Yes ends the menus (10). */
int32_t quitAnswerCore(Game& g, u32 answer, u32 close)
{
    App* app = g.app;
    if (answer < kDialogEnter)
        return 0;
    if (answer == kDialogEnter)
    {
        const u32 focus = frontend::dialogs::focusedButton(g.app);
        if (focus == 0)
        {
            if (close != 0)
                setByte(app, close, 1);
            kQuitting.set(app, 1);
            return 10;
        }
        if (focus == 1)
        {
            if (close != 0)
                setByte(app, close, 1);
            kQuitting.set(app, 0);
            return kHandled;
        }
        if (close != 0)
            setByte(app, close, 0);
        return kHandled;
    }
    if (answer == kDialogEscape)
    {
        if (close != 0)
            setByte(app, close, 1);
        return kHandled;
    }
    return 0;
}

/* 0x449aa0's: the help box: an item's help text, shown once the pointer has
 * rested on the selected item for 100 ticks, beside the pointer (kept on the
 * 640x480 screen), wrapped at 380 pixels, and gone when the selection moves,
 * the screen changes or a dialog comes up.  Not while the keys are taken. */
void drawHelpCore(Game& g)
{
    App* app = g.app;
    kHelpAlpha.set(app, (kDisplayFlags(app) & kNoTranslucency) != 0 ? kFloatOne : kFloatPoint9);
    bool restart = kCurrentMenu(app) != kHelpMenu(app);
    if (!restart)
    {
        const u32 dialogUp = dialogs::dialogShownOf(g.app);
        restart = (dialogUp & 0xff) != 0;
    }
    if (restart)
    {
        kHelpNeedsMove.set(app, 1);
        kHelpMenu.set(app, kCurrentMenu(app));
        kHelpText.set(app, 0);
        kHelpLastX.set(app, kMouseX(app));
        kHelpItem.set(app, u32(-1));
        kHelpLastY.set(app, kMouseY(app));
    }
    const int32_t taken = keysTakenCore(g);
    if (taken != 0)
        return;

    const int32_t selected = selectedIndexCore(g);
    const u32 index = u32(selected);
    bool timing = true;
    const u32 dialogOver = dialogs::dialogShownOf(g.app);
    if ((dialogOver & 0xff) != 0 || index == u32(-1) || index != kHelpItem(app))
        kHelpItem.set(app, u32(-1));
    else if (kHelpItem(app) != u32(-1))
        timing = false;
    if (timing)
    {
        if (kHelpLastX(app) != kMouseX(app) || kHelpLastY(app) != kMouseY(app))
        {
            kHelpLastX.set(app, kMouseX(app));
            kHelpNeedsMove.set(app, 0);
            kHelpLastY.set(app, kMouseY(app));
            kHelpDue.set(app, kTicks(app) + 100);
        }
        else if (int32_t(kTicks(app)) > int32_t(kHelpDue(app)) && index != u32(-1) && kHelpNeedsMove(app) == 0)
        {
            // The box: the text's size, wrapped, and a margin.
            kHelpItem.set(app, index);
            kHelpFade.set(app, 0);
            kHelpText.set(app, item(app, itemAt(int32_t(index))).help);
            // The text's size ([ebp - 8], [ebp - 4] in the code).  An empty text's width, which the
            // code reads unset, is 0 (port_text.h, host::boxMeasured).
            int32_t width = 0, height = 0;
            text::host::boxMeasured(g.app, textOf(app, kHelpText(app)), kHelpFont, int32_t(kHelpWrap), &width, &height, static_cast<int32_t*>(nullptr));
            const int32_t w = width + 7;
            const int32_t h = height + 3;
            kHelpX.set(app, kMouseX(app));
            kHelpWidth.set(app, u32(w));
            kHelpHeight.set(app, u32(h));
            if (int32_t(kMouseX(app)) + w > 630)
                kHelpX.set(app, u32(630 - w));
            kHelpY.set(app, kMouseY(app) + 20);
            if (int32_t(kMouseY(app)) + 20 + h > 460)
                kHelpY.set(app, u32(int32_t(kMouseY(app)) - h - 8));
        }
    }

    const u32 helpText = kHelpText(app);
    if (helpText != 0 && byteAt(app, helpText) == 0)
        kHelpText.set(app, 0);
    if (kHelpText(app) != 0)
    {
        if (kHelpItem(app) == u32(-1))
        {
            if (int32_t(kHelpFade(app)) > 0)
                kHelpFade.set(app, 0);
            kHelpText.set(app, 0);
        }
        else if (kHelpFade(app) != 255)
            kHelpFade.set(app, 255);
    }
    if (kHelpText(app) == 0)
    {
        kHelpAlpha.set(app, kFloatOne);
        return;
    }

    const u32 x = kHelpX(app), y = kHelpY(app);
    const u32 w = kHelpWidth(app), h = kHelpHeight(app);
    const u32 alpha = kHelpFade(app) << 24;
    kDrawColour.set(app, alpha);
    draw2d::host::gradient(g.app, int32_t(x), int32_t(y), int32_t(x + w), int32_t(y + h), u32(-100), kHelpBoxColour);
    draw2d::host::outline(g.app, int32_t(x), int32_t(y), int32_t(w), int32_t(h), alpha);
    if (kInRace(app) != 0)
        text::host::menuTextDrawn(g.app, textOf(app, kHelpText(app)), int32_t(x), int32_t(y), kHelpFont, 0, kHelpTextColour);
    else
        text::host::wrappedBoxDrawn(g.app, textOf(app, kHelpText(app)), kHelpFont, u32(8), int32_t(x + 7), int32_t(y), int32_t(kHelpWrap), static_cast<int32_t*>(nullptr), static_cast<int32_t*>(nullptr), static_cast<int32_t*>(nullptr), 0);
    kDrawColour.set(app, 0xff000000);
    kHelpAlpha.set(app, kFloatOne);
    return;
}

/* 0x44be60's: the race settings kept consistent on every pass, and the options
 * the screens offer fitted to them (0x43a6e0: an option allowed, by its
 * bits).  Which setting each of these is is not pinned down yet; they are
 * named by their place in the settings (0x6fd2a0 on).  Two of them follow
 * each other -- 0 goes with 0, 1 with 4, 2 with 1 to 3 -- whichever changed
 * since the last pass setting the other.  Nothing after a race. */
#define ALLOW(option, on) frontend::raceloading::carFilterLists(g.app, u32(option), u32(on))

void fitRaceSettingsCore(Game& g)
{
    App* app = g.app;
    if (kAfterRace(app) != 0)
        return;
    if (kSeen4d0(app) == u32(-1))
    {
        kSeen4d0.set(app, gameSettings(app).trafficLevel);
        kSeen4d4.set(app, gameSettings(app).opponentClass);
    }
    if (kSeenRaceType(app) == u32(-1))
        kSeenRaceType.set(app, gameSettings(app).raceType);
    gameSettings(app).soundFlag98 = gameSettings(app).musicMode == 0 ? 1 : 0;
    if (gameSettings(app).soundSetup == 1)
        kSetting292c.set(app, 0);
    else if (gameSettings(app).soundSetup == 0)
        kSetting292c.set(app, 1);
    if (gameSettings(app).raceType == kHotPursuit)
        gameSettings(app).trafficLevel = 2;

    const u32 first = gameSettings(app).trafficLevel;
    if (first != kSeen4d0(app))
    {
        kSeen4d0.set(app, first);
        auto setSecond = [&](u32 value) {
            kSeen4d4.set(app, value);
            gameSettings(app).opponentClass = value;
        };
        if (first == 0 && gameSettings(app).opponentClass != 0)
            setSecond(0);
        else if (first == 1 && gameSettings(app).opponentClass == 0)
            setSecond(4);
        else if (first == 2 && gameSettings(app).opponentClass == 0)
            setSecond(1);
    }
    else if (gameSettings(app).opponentClass != kSeen4d4(app))
    {
        const u32 second = gameSettings(app).opponentClass;
        kSeen4d4.set(app, second);
        auto setFirst = [&](u32 value) {
            kSeen4d0.set(app, value);
            gameSettings(app).trafficLevel = value;
        };
        if (second == 0)
            setFirst(0);
        else if (second <= 3)
        {
            if (gameSettings(app).trafficLevel == 0)
                setFirst(2);
        }
        else if (gameSettings(app).trafficLevel == 0)
            setFirst(1);
    }
    if (gameSettings(app).raceType != kSeenRaceType(app))
        kSeenRaceType.set(app, gameSettings(app).raceType);

    ALLOW(0xd, 0);
    ALLOW(0x4004, 1);
    if (int32_t(gameSettings(app).playMode) >= 2)
    {
        if (gameSettings(app).raceType == kTournament || gameSettings(app).raceType == kKnockout)
        {
            if (gameSettings(app).setting504 == 3)
                gameSettings(app).setting504 = 0;
            kSetting639c.set(app, 0);
        }
        else
            kSetting639c.set(app, 1);
        ALLOW(0x40004, 1);
        switch (gameSettings(app).setting504)
        {
        case 0:
            ALLOW(0x66c, 1);
            break;
        case 1:
            ALLOW(0x55c, 1);
            break;
        case 2:
            ALLOW(0x33c, 1);
            break;
        default:
            break;
        }
    }
    if (gameSettings(app).raceType == kTournament || gameSettings(app).raceType == kKnockout)
    {
        gameSettings(app).noTraffic = 1;
        gameSettings(app).trafficLevel = 2;
        ALLOW(0x884, 1);
        switch (gameSettings(app).opponentClass)
        {
        case 1:
            ALLOW(0x68, 1);
            break;
        case 2:
            ALLOW(0x58, 1);
            break;
        case 3:
            ALLOW(0x38, 1);
            break;
        default:
            break;
        }
    }
    // Hot Pursuit: the code's 0x2000 (no Ferrari or Mercedes, their licence's cut) left out of both
    // lists, the player's (0x2008) and the opponents' (0x2084); the port lets them race there.
    if (gameSettings(app).raceType != kHotPursuit)
        ALLOW(0x4008, 1);
    else
    {
        ALLOW(0x8, 1);
        const int32_t players = int32_t(gameSettings(app).playMode);
        bool cops;
        if (players >= 2)
            cops = kNetworkSetting2276(app) == int32_t(kNetworkSettingE5d0(app));
        else if (players == 1)
        {
            const u32 police1 = load::policeFlag(g.app, gameSettings(app).players[0].car);
            cops = police1 != 0;
            if (cops)
            {
                const u32 police2 = load::policeFlag(g.app, gameSettings(app).players[1].car);
                cops = police2 != 0;
            }
        }
        else
            cops = true;
        ALLOW(u32(cops ? 0x84 : 0xf04), 1);
    }

    // The car screens: the name of the one shown, against each.
    auto shown = [&](u32 name) -> bool {
        const u32 current = frontend::loop::currentMenuName(g.app);
        return crt::strcmp(g.app, current, name) == 0;
    };
    bool is = shown(kShowcaseScreen);
    if (!is)
        is = shown(kInteriorScreen);
    if (is)
    {
        ALLOW(9, 1);
        ALLOW(0x80008, 1);
    }
    is = shown(kHistoryScreen);
    if (is)
    {
        ALLOW(9, 1);
        ALLOW(0x280008, 1);
    }
    is = shown(kCompareScreen);
    if (is)
        ALLOW(9, 1);

    auto widen = [](u32 value) { return u32(int32_t(int16_t(value))); };
    if (gameSettings(app).raceType == kTournament)
    {
        const u32 kind = int32_t(gameSettings(app).playMode) > 1 ? 2 : 4;
        const u32 option = frontend::menuwidgets::lapsToOption(g.app, kind);
        gameSettings(app).lapsClass = widen(option);
        gameSettings(app).track = kValue5d004(app);
    }
    else if (gameSettings(app).raceType == kKnockout)
    {
        const u32 option = frontend::menuwidgets::lapsToOption(g.app, 2);
        gameSettings(app).lapsClass = widen(option);
        gameSettings(app).track = 0;
    }
    const u32 laps = frontend::menuwidgets::optionToLaps(g.app, u32(int32_t(int16_t(gameSettings(app).lapsClass))));
    gameSettings(app).laps = widen(laps);
    kSeen4d0.set(app, gameSettings(app).trafficLevel);
    kSeen4d4.set(app, gameSettings(app).opponentClass);
    if (gameSettings(app).unlockedAll != 0)
        frontend::menuscreens::postgameUnlockTrack(g.app, 8);
    return;
}

#undef ALLOW

/* A dialog over the screen asking for a player's name, when a race is
 * started without one: the default name ("Player 1") already in. */
void askName(Game& g, u32 name, u32 title, u32 defaultText, menu::DialogAnswerId answer)
{
    App* app = g.app;
    setWord(app, kDialogLines, text::host::lineText(g.app, int32_t(title), u32(0)));
    setWord(app, kDialogLines + 4, text::host::lineText(g.app, int32_t(kNameDialogLine2), u32(0)));
    setWord(app, kDialogButtons, text::host::lineText(g.app, int32_t(kNameDialogOk), u32(0)));
    setWord(app, kDialogButtons + 4, text::host::lineText(g.app, int32_t(kNameDialogCancel), u32(0)));
    copyString(app, name, text::host::lineText(g.app, int32_t(defaultText), u32(0)));
    frontend::dialogs::openEdit(g.app, 2u, kDialogLines, 2u, kDialogButtons, 0u, name, kPlayerNameLength, 1u,
                                        u32(answer));
}

/* 0x44b230's: the menus, from the screen `name` (its .MNU and every one it
 * leads to loaded first) until the player leaves them: the action that
 * ended them, 10 to quit or 11 out of the first screen.  `history`, when
 * not null, names the screens to come back through (a list ending in a
 * null), the first of them shown first.  The action ([ebp - 0x10]) lies on
 * the game's stack in the code: 0x44b1a0 sets it by its address, which goes
 * on to a screen's onExit handler -- a C++ variable here, handed on as it is.
 *
 * Each screen: opened (its onEnter, which may already leave it), then a pass
 * after pass until something leaves it -- its onFrame handler, the items
 * drawn and passed (or a dialog's), the help box, the pointer's item
 * selected, a key handed on.  What left it says where to go:
 *   1, 3   back: to the screen gone from last (out of the menus from the first)
 *   4      back to the first screen
 *   5      on: to the selected button's nextmenu (asking the players' names
 *          first, when they have none)
 *   6, 7   into the race
 *   9      a movie played: to the screen it named, if any
 *   10     quit (asked first), 11 out */
int32_t menuLoopCore(Game& g, u32 name, const u32* history)
{
    App* app = g.app;
    u32 action = 0;  // [ebp - 0x10]: 0x44b1a0 sets it
    bool running = true, firstScreen = true;

    const u32 postGameDiffers = crt::strcmp(g.app, name, kPostGame);
    kAfterRace.set(app, postGameDiffers == 0 ? 1 : 0);
    kInRace.set(app, 0);
    kFlagEb10.set(app, 0);
    kFrontendArt.set(app, 0);
    text::host::loadedLanguageText(g.app, int32_t(gameSettings(app).language));
    // 0x451b20: no menu key held.
    text::host::resetMenuKey(app);
    const u32 afterRace = kAfterRace(app);
    const u32 tune = afterRace != 0 ? gameSettings(app).track : u32(0x16);
    musicStarted(g.app, int32_t(tune), int32_t(gameSettings(app).menuMusicVolume), int32_t(afterRace));
    menus::menusLoaded(g.app, name, u32(1));
    kLastAction.set(app, 5);
    for (u32 i = 0; i < kHistorySize; ++i)
        kHistory.set(app, int32_t(i), 0);
    if (history != nullptr)
    {
        setHistoryCore(g, history);
    }
    else
        kCurrentMenu.set(app, kScreens.at);

    while (running)
    {
        const int32_t opened = enterScreenCore(g, kCurrentMenu(app));
        set(action, u32(opened));
        if (firstScreen)
        {
            selectNextCore(g, kCurrentMenu(app));
            firstScreen = false;
        }
        if (action != 0)
            set(action, 3);
        kScreenUp.set(app, 1);
        playMenuEffectOf(g.app, int32_t(kSoundEnter), int32_t(kVolumeFull));

        while (action == 0)
        {
            descriptionServed(g.app);
            const u32 menu = kCurrentMenu(app);
            if (screen(app, menu).onFrame != 0)
            {
                const u32 frameAnswer = screenFrameBy(g, screen(app, menu).onFrame, menu);
                set(action, frameAnswer);
            }
            if (diag::takeAutoReplay && action == 0 && diag::takeAutoReplay())
            {
                const u32 replayAnswer = frontend::menuscreens::postgameViewReplayClicked(g.app);
                set(action, replayAnswer);
            }
            fitRaceSettingsCore(g);
            if (action == 0)
            {
                graphics::windowTakenAndCleared(g.app);
                const int32_t drawn = drawItemsCore(g, kCurrentMenu(app));
                set(action, u32(drawn));
                const u32 dialogUp = dialogs::dialogShownOf(g.app);
                if ((dialogUp & 0xff) != 0)
                {
                    const u32 dialogAnswer = dialogs::dialogPassOf(g.app);
                    set(action, dialogAnswer);
                }
                passItemsCore(g, kCurrentMenu(app));
                draw2d::host::pointerDrawn(g.app);
                const uint8_t noHelp = kNoHelpFlags(app);
                if ((noHelp & 0x10) == 0 && (noHelp & 0x20) == 0)
                {
                    drawHelpCore(g);
                }
                graphics::flipAndWait(g.app);
                // port: what the player changed saved soon after: an app swiped away never leaves the menus.  Not
                // while a dialog is up or an item has the keys: a control that waits for its new key stands at 0 in
                // the settings, and a name asked for at its default.  Nor while connected to a network game.
                const int16_t chosen = screen(app, kCurrentMenu(app)).selected;
                const bool halfDone =
                    (dialogs::dialogShownOf(g.app) & 0xff) != 0
                    || (chosen != kNoItem
                        && (item(app, menuItem(app, kCurrentMenu(app), chosen)).stateWord() & kHasKeys) != 0);
                if (!halfDone && kInRace(app) == 0 && kNetworkConnected(app) == 0)
                    load::configSavedIfChanged(g.app);
            }
            if (action == 0)
            {
                // The network screens hold the mouse only while connected with no network race set up.
                if (kNetworkGame(app) != 0 || kNetworkConnected(app) == 0)
                    kMouseBlocked.set(app, 0);
                const int32_t under = itemUnderMouseCore(g, kCurrentMenu(app));
                const u32 underMouse = u32(under);
                const u32 current = kCurrentMenu(app);
                const int16_t was = screen(app, current).selected;
                bool ok = false;
                if (u32(int32_t(was)) != underMouse)
                {
                    const int32_t selectedOk = selectableCore(g, int32_t(was), current);
                    ok = selectedOk != 0;
                }
                if (ok)
                {
                    frontend::menuresults::resetButtonPulse(g.app);
                    const u32 shown = kCurrentMenu(app);
                    screen(app, shown).previous = screen(app, shown).selected;
                }
                screen(app, kCurrentMenu(app)).selected = underMouse == u32(-1) ? kNoItem : int16_t(underMouse);
                const u32 menuKeyTaken = text::host::menuKey(g.app, 1u);
                const uint16_t key = uint16_t(menuKeyTaken);
                if (key != 0)
                {
                    const u32 code = u32(int32_t(int16_t(key)));
                    const u32 dialogOver = dialogs::dialogShownOf(g.app);
                    if ((dialogOver & 0xff) != 0)
                    {
                        const u32 dialogAnswer = dialogs::dialogKeyOf(g.app, code);
                        set(action, dialogAnswer);
                    }
                    else
                    {
                        const int32_t handled = handleKeyCore(g, kCurrentMenu(app), code);
                        set(action, u32(handled));
                    }
                    const int32_t waited = waitWhileSuspendedCore(g, kCurrentMenu(app), action);
                    if (waited != 0)
                        continue;
                }
            }

            if (action == kQuit && kQuitting(app) == 0 && kNoQuitQuestion(app) == 0)
            {
                const u32 question = text::host::lineText(g.app, int32_t(kQuitQuestion), u32(0));
                setWord(app, kDialogLines, question);
                const u32 yesText = text::host::lineText(g.app, int32_t(kQuitYes), u32(0));
                setWord(app, kDialogButtons, yesText);
                const u32 noText = text::host::lineText(g.app, int32_t(kQuitNo), u32(0));
                setWord(app, kDialogButtons + 4, noText);
                frontend::dialogs::openQuestion(g.app, 1u, kDialogLines, 2u, kDialogButtons, 0u, 0u, 0u, u32(menu::id::quitAnswered));
                set(action, 0);
                continue;
            }
            if (action == kGoOn)
            {
                if (std::uint8_t(gameSettings(app).players[0].name[0]) == 0)
                {
                    askName(g, SETTINGS_ADDRESS(players[0].name), kPlayer1NameTitle, kPlayer1Default,
                            menu::id::raceName1Answered);
                    set(action, 0);
                }
                else if (gameSettings(app).playMode == 1 && std::uint8_t(gameSettings(app).players[1].name[0]) == 0)
                {
                    askName(g, SETTINGS_ADDRESS(players[1].name), kPlayer2NameTitle, kPlayer2Default,
                            menu::id::raceName2Answered);
                    set(action, 0);
                }
            }
            if (action == kBackToFirst && kCurrentMenu(app) == kScreens.at)
                set(action, 0);
        }

        // The screen left.
        if (kScreenShapes(app) != 0)
        {
            ea::purgeBlock(g.app, kScreenShapes(app));
            kScreenShapes.set(app, 0);
        }
        kScreenUp.set(app, 0);
        if (kNetworkConnected(app) != 0)
            buttons::slideFinished(g.app);
        kLastAction.set(app, action);
        frontend::menuawards::carViewRemember(g.app, screen(app, kCurrentMenu(app)).name);

        bool back = false;
        switch (action)
        {
        case kBackToFirst:
        {
            leaveScreenCore(g, kCurrentMenu(app), action);
            while (kCurrentMenu(app) != kScreens.at)
                popMenuCore(g);
            break;
        }
        case kGoOn:
        {
            const u32 menu = kCurrentMenu(app);
            const u32 it = menuItem(app, menu, screen(app, menu).selected);
            u32 escapeIndex = 0;  // [ebp - 0xc]: not read
            const int32_t escape = escapeButtonCore(g, menu, escapeIndex);
            if (u32(escape) == it)
            {
                set(action, 3);
                back = true;
                break;
            }
            const u32 next = item(app, it).type == kButton ? record<menu::ButtonItem>(app, it).nextMenu : 0;
            if (next != 0)
            {
                u32 target = 0;
                for (; int32_t(target) < kScreenCount(app); ++target)
                {
                    const u32 differs = crt::strcmp(g.app, next, screen(app, kScreens.address(int32_t(target))).name);
                    if (differs == 0)
                        break;
                }
                if (int32_t(target) < kScreenCount(app))
                {
                    pushMenuCore(g);
                    leaveScreenCore(g, kCurrentMenu(app), action);
                    kCurrentMenu.set(app, kScreens.address(int32_t(target)));
                }
                else
                    set(action, 3);
            }
            else
                set(action, 3);
            running = true;
            break;
        }
        case kRace:
        case kRace7:
        {
            playMenuEffectOf(g.app, int32_t(kSoundStart), int32_t(kVolumeFull));
            graphics::windowTakenAndCleared(g.app);
            drawItemsCore(g, kCurrentMenu(app));
            running = false;
            kScreenUp.set(app, 1);
            frontend::connect::setPointer(g.app, 3u);
            draw2d::host::pointerDrawn(g.app);
            graphics::flipAndWait(g.app);
            kScreenUp.set(app, 0);
            kFlagEb10.set(app, 0);
            leaveScreenCore(g, kCurrentMenu(app), action);
            break;
        }
        case kMoviePlayed:
        {
            leaveScreenCore(g, kCurrentMenu(app), action);
            if (kAfterMovieScreen(app) != 0)
            {
                const int32_t found = menuByNameCore(g, kAfterMovieScreen(app));
                if (found != 0)
                {
                    const int32_t again = menuByNameCore(g, kAfterMovieScreen(app));
                    kCurrentMenu.set(app, u32(again));
                    kAfterMovieScreen.set(app, 0);
                }
            }
            running = true;
            break;
        }
        case kQuit:
        {
            kFlagEb10.set(app, 0);
            leaveScreenCore(g, kCurrentMenu(app), action);
            running = false;
            break;
        }
        case kOut:
        {
            kFlagEb10.set(app, 0);
            running = false;
            leaveScreenCore(g, kCurrentMenu(app), action);
            break;
        }
        default:
            break;
        }
        if (back || action == 3 || action == 1)
        {
            const u32 menu = kCurrentMenu(app);
            if (menu == kScreens.at)
            {
                set(action, kOut);
                running = false;
            }
            else
            {
                leaveScreenCore(g, menu, action);
                popMenuCore(g);
            }
        }
    }

    if (kFrontendArt(app) != 0)
    {
        ea::purgeBlock(g.app, kFrontendArt(app));
        kFrontendArt.set(app, 0);
    }
    // 0x452110: the menus' end, nothing to do.
    text::host::menusEnd(app);
    dialogs::closeDialogOf(g.app);
    musicStopped(g.app);
    return int32_t(action);
}

}  // namespace

/* ---- What the menus call (port_loop.h): a function above with the Game it runs in ---- */

int32_t keysTaken(App* app)
{
    Game g{app};
    return keysTakenCore(g);
}

int32_t selectItemOf(App* app, u32 it)
{
    Game g{app};
    return selectItemCore(g, it);
}

int32_t selectableOf(App* app, int32_t offset, u32 menu)
{
    Game g{app};
    return selectableCore(g, offset, menu);
}

void pointAtSelectedOf(App* app, u32 menu)
{
    Game g{app};
    pointAtSelectedCore(g, menu);
}

Result escapeButtonOf(App* app, u32 menu, u32 offset)
{
    Game g{app};
    u32 index = 0;
    const Result found = escapeButtonCore(g, menu, index);
    setWord(app, offset, index);
    return found;
}

int32_t host::escapeButton(App* app, u32 menu, u32& offset)
{
    Game g{app};
    return escapeButtonCore(g, menu, offset);
}

int32_t handleKeyOf(App* app, u32 menu, u32 key)
{
    Game g{app};
    return handleKeyCore(g, menu, key);
}

int32_t drawItemsOf(App* app, u32 menu)
{
    Game g{app};
    return drawItemsCore(g, menu);
}

int32_t itemUnderMouseOf(App* app, u32 menu)
{
    Game g{app};
    return itemUnderMouseCore(g, menu);
}

int32_t widgetUnderPoint(App* app, int32_t x, int32_t y)
{
    constexpr int32_t kLastLayer = 9999;
    const u32 menu = kCurrentMenu(app);
    if (menu == 0 || kMouseBlocked(app) != 0 || (dialogs::dialogShownOf(app) & 0xff) != 0)
        return -1;
    // The layers from the lowest, as itemUnderMouseCore takes them; an item greyed out or hidden is not there.
    for (int32_t layer = 0; layer < kLastLayer;)
    {
        int32_t next = kLastLayer;
        for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
        {
            const Item& it = item(app, itemAt(index));
            if ((it.stateWord() & kGreyAndHide) != 0)
                continue;
            if (it.priority != layer)
            {
                if (it.priority < next && it.priority > layer)
                    next = it.priority;
                continue;
            }
            if (y <= it.boxTop || y >= it.boxTop + it.boxHeight || x <= it.boxLeft || it.boxLeft + it.boxWidth <= x)
                continue;
            return int32_t(it.type);
        }
        layer = next;
    }
    return -1;
}

u32 listUnderPoint(App* app, int32_t x, int32_t y)
{
    const u32 menu = kCurrentMenu(app);
    if (menu == 0 || kMouseBlocked(app) != 0 || (dialogs::dialogShownOf(app) & 0xff) != 0)
        return 0;
    for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
    {
        const u32 at = itemAt(index);
        const Item& it = item(app, at);
        if ((it.stateWord() & kGreyAndHide) != 0)
            continue;
        const bool list = it.type == menu::kSelectList
            || (it.type == menu::kDropList && record<menu::DropItem>(app, at).open != 0)
            || (it.type == menu::kCascade && record<menu::CascadeItem>(app, at).open != 0);
        if (!list || y <= it.boxTop || y >= it.boxTop + it.boxHeight || x <= it.boxLeft
            || it.boxLeft + it.boxWidth <= x)
            continue;
        return at;
    }
    return 0;
}

bool worksUnderFinger(int32_t type)
{
    switch (type)
    {
    case menu::kButton:
    case menu::kCheckBox:
    case menu::kListBox:
    case menu::kEditString:
    case menu::kEditInt:
    case menu::kEditChar:
    case menu::kEditFloat:
    case menu::kEditFixed:
    case menu::kSlider:
    case menu::kCascade:
    case menu::kCarColours:
    case menu::kColourWheel:
    case menu::kControls:
    case menu::kSelectList:
    case menu::kDropList:
    case menu::kHudItem:
        return true;
    default:
        return false;
    }
}

namespace
{

/* The screen up, when a finger may be taken somewhere on it: not while a dialog is up, the network screens hold
 * the mouse, or an item has the keys (an open list, a field typed into, a slider held); else 0. */
u32 screenFreeForFinger(App* app)
{
    const u32 menu = kCurrentMenu(app);
    if (menu == 0 || kMouseBlocked(app) != 0 || (dialogs::dialogShownOf(app) & 0xff) != 0)
        return 0;
    const int16_t selected = screen(app, menu).selected;
    if (selected != kNoItem && (item(app, menuItem(app, menu, selected)).stateWord() & kHasKeys) != 0)
        return 0;
    return menu;
}

}  // namespace

// How far right of a closed cascade's arrow its value is drawn, as a finger finds it (640x480 units).
constexpr int32_t kCascadeValueWidth = 0x60;

bool nearestWorkingItem(App* app, int32_t x, int32_t y, int32_t reach, int32_t& toX, int32_t& toY)
{
    const u32 menu = screenFreeForFinger(app);
    if (menu == 0)
        return false;
    int64_t best = int64_t(reach) * reach;
    bool found = false;
    for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
    {
        const Item& it = item(app, itemAt(index));
        if ((it.stateWord() & kGreyAndHide) != 0 || !worksUnderFinger(int32_t(it.type)))
            continue;
        // Its inside as the pointer finds it: past its edges.
        const int32_t left = it.boxLeft + 1, right = it.boxLeft + it.boxWidth - 1;
        const int32_t top = it.boxTop + 1, bottom = it.boxTop + it.boxHeight - 1;
        if (right < left || bottom < top)
            continue;
        /* A closed cascade's box is only its arrow (0x461a70); a finger on the value drawn right of it is
         * on it too, and the pointer goes to the arrow.  Without this a finger on a value is often nearer
         * the row above's arrow, the rows' arrows standing on a curve (Graphics' Render Scale). */
        const bool closedCascade =
            it.type == menu::kCascade && record<menu::CascadeItem>(app, itemAt(index)).open == 0;
        const int32_t reachRight = closedCascade ? right + kCascadeValueWidth : right;
        const int32_t px = x < left ? left : x > reachRight ? reachRight : x;
        const int32_t py = y < top ? top : y > bottom ? bottom : y;
        const int64_t apart = int64_t(px - x) * (px - x) + int64_t(py - y) * (py - y);
        if (apart <= best)
        {
            best = apart;
            toX = px > right ? right : px;
            toY = py;
            found = true;
        }
    }
    return found;
}

u32 carouselList(App* app)
{
    Game g{app};
    const u32 menu = screenFreeForFinger(app);
    if (menu == 0)
        return 0;
    u32 list = 0;
    bool model = false;
    for (int32_t index = firstItem(app, menu); !isEnd(app, itemAt(index)); ++index)
    {
        const u32 at = itemAt(index);
        const Item& it = item(app, at);
        if ((it.stateWord() & kGreyAndHide) != 0)
            continue;
        if (it.type == menu::kObject3d)
            model = true;
        else if (it.type == menu::kDropList && list == 0 && record<menu::DropItem>(app, at).open == 0
                 && itemUsableCore(g, at) != 0)
            list = at;
    }
    return model ? list : 0;
}

void passItemsOf(App* app, u32 menu)
{
    Game g{app};
    passItemsCore(g, menu);
}

void leaveScreenOf(App* app, u32 menu, u32 action)
{
    Game g{app};
    leaveScreenCore(g, menu, action);
}

int32_t enterScreenOf(App* app, u32 menu)
{
    Game g{app};
    return enterScreenCore(g, menu);
}

void popMenuOf(App* app)
{
    Game g{app};
    popMenuCore(g);
}

void pushMenuOf(App* app)
{
    Game g{app};
    pushMenuCore(g);
}

int32_t menuLoopOf(App* app, u32 name, const u32* history)
{
    Game g{app};
    return menuLoopCore(g, name, history);
}

int32_t player1NameAnswerOf(App* app, u32 answer, u32 close)
{
    Game g{app};
    return nameAnswerCore(g, answer, close, SETTINGS_ADDRESS(players[0].name), kPlayer1Default);
}

int32_t player2NameAnswerOf(App* app, u32 answer, u32 close)
{
    Game g{app};
    return nameAnswerCore(g, answer, close, SETTINGS_ADDRESS(players[1].name), kPlayer2Default);
}

int32_t quitAnswerOf(App* app, u32 answer, u32 close)
{
    Game g{app};
    return quitAnswerCore(g, answer, close);
}

/* 0x44aeb0's: the screen shown. */
u32 currentMenuOf(App* app)
{
    return kCurrentMenu(app);
}

}  // namespace loop
}  // namespace port
}  // namespace nfs3hp
