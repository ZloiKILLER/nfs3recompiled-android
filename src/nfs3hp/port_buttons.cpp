#include "game_settings.h"
#include "screen_shapes.h"
#include "native_load_cardb.h"
#include "native_render.h"
#include "native_load_saves.h"
#include "native_raceload.h"
#include "port_buttons.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_simcameras.h"
#include "port_draw2d.h"
#include "port_text.h"
#include "native_frontend_glue.h"
#include "native_frontend_menupointer.h"
#include "native_frontend_menustart.h"
#include "native_frontend_cars.h"
#include "native_frontend_main.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_options.h"
#include "native_frontend_pause.h"
#include "native_frontend_showcase.h"
#include "native_frontend_screen.h"
#include "native_graphics.h"
#include "crt.h"
#include "native_ea_memory.h"
#include "native_frontend_connect.h"
#include "native_frontend_draw.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_loop.h"
#include "native_frontend_menus.h"
#include "native_frontend_appfiles.h"
#include "native_vertices.h"
#include "port_dialogs.h"
#include "port_loop.h"
#include "port_menus.h"
#include "port_shapes.h"
#include "port_sound_effects.h"
#include "port_sound_speech.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

/* The menus' widgets, rewritten (port.h says how).
 *
 * A screen's items (menu_records.h: 0xbc bytes each, the items' table at
 * 0x604ee0) are widgets of a kind, each kind a row of the widgets' table at
 * 0x557a84 whose template names its handlers (IDs, menu_handlers.h): shown,
 * hidden, drawn (the item under the pointer or not), a key, laid out, a pass
 * of the menu loop.  Every item has its state (1: greyed out), its place, its
 * codelink (a name the screens' code looks for), the demo's mark, its box
 * (top, left, width, height: where the pointer finds it) and mostly a text;
 * the rest is its kind's.  Their lists (0x5563e8: a name, the lines -- the
 * language's text numbers, words to a 0 -- which of them may be chosen, their
 * colours, where the line chosen is kept) are looked up by name.
 *
 * Each function is typed C++, its locals C++'s: the handlers
 * (menu_handlers_widgets.cpp gives each its ID) and what the screens' code
 * calls by name.  They call each other, the menus' text, the 2D drawing and
 * the shapes (port_text, port_draw2d, port_shapes: their host versions, a
 * text by its host pointer), the menu loop, the dialogs, the pointer, the
 * graphics, EA's bitmaps, the sound and the runtime as C++ -- but for the one
 * that still takes a record at an address of the game's memory and the one
 * called by its address (under "What still takes the game's memory").  The x87's arithmetic is the game's to the bit: each
 * product and sum as the single-precision arithmetic has them, each value
 * stored where and as the code stores it, the integers chopped as __CHP and
 * fistp make them, the compares leaving the status word as they do. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{
// nfs3hp_main.cpp: whether a finger is what moves the game's pointer.
bool fingerDrivesPointer();

namespace port
{
namespace buttons
{

namespace
{

using nfs::Float;

/* ---- The records (menu_records.h) ---- */

using menu::ButtonItem;
using menu::CascadeItem;
using menu::CheckItem;
using menu::DropItem;
using menu::ImageItem;
using menu::Item;
using menu::ListRow;
using menu::RectItem;
using menu::SelectItem;
using menu::TextBoxItem;
using menu::TextItem;

template <class T>
T& item(App* app, u32 at)
{
    return record<T>(app, at);
}

/* ---- The game's variables ---- */

constexpr Records<ListRow> kLists{menu::kLists};
/* The port's own lists after the game's (Render Scale, screen_shapes.h): numbered from here, their
 * rows in the port's memory. */
constexpr int32_t kPortListFirst = 0x1000;
// The HUD's art, hud.fsh, the language's name of it, kept loaded and by name.
constexpr u32 kHud = 0x539004;
constexpr u32 kLanguageHuds[] = {0x53900c, 0x539018, 0x539024, 0x539030, 0x53903c};
constexpr Var<u32> kHudShapes{0x55922c};
constexpr u32 kHudName = 0x662850;
// The screen shown, the menus over a race (its pause screens), the screens
// sliding in, the renderer's state bits (2 alpha, 0x40 ...).
constexpr Var<u32> kScreen{menu::kCurrentScreen};
constexpr Var<int32_t> kOverRace{0x559234};
constexpr Var<int32_t> kSlidingIn{0x559c60};
constexpr Var<int32_t> kSlideMore{0x559c68};
constexpr Var<uint8_t> kRenderFlags{0x7a3a58};
constexpr Var<int32_t> kClock{0x79c1a4};
// The demo's command line (0x55eb2e: 0x20, 0x10; 0x55eb2f: 0x40), a demo on.
constexpr Var<uint8_t> kDemoMarks{0x55eb2e}, kDemoFlags{0x55eb2f};
constexpr Var<int32_t> kDemoOn{0x553038};
// The 2D screens' text: its nudge, its size.
constexpr Var<int32_t> kNudge{0x563aa0};
constexpr Var<u32> kScreenTextSize{0x559450};
// The network: a race over it, this machine the host, ready.
constexpr Var<int32_t> kNetworkRace{0x7a22e0};
constexpr Var<int16_t> kNetworkHost{0x7a22da};
// The races' places on the screen (x, y words, 4 bytes apart).
constexpr Table<int16_t> kPlaceX{0x559c6c, 4}, kPlaceY{0x559c94, 4};
constexpr Var<int32_t> kScreenMode{0x66296c};
// The buttons' styles (0x40 bytes each): name, x, y, shapes' names, colours.
constexpr u32 kStyles = 0x559fe4;
constexpr u32 kLabelAlpha = 95;   // the port's labels' plates: the key names' files' fadelevel
// The strings the code compares.
constexpr u32 kGlow = 0x53a954, kLicence = 0x53a95c, kMainEffects = 0x53a964, kTextEffects = 0x53a970;
constexpr u32 kNfsLogo = 0x53a97c, kTrackImage = 0x53a984, kThreeButtons = 0x53a990, kTwoButtons = 0x53a998;
constexpr u32 kBackground = 0x53a9a0, kBandEffects = 0x53a9a8, kFedataFile = 0x53a9b4, kTwoStrings = 0x53a934;
constexpr u32 kMapImage = 0x53a4f0, kMapImage2 = 0x53a93c, kScreenImage = 0x53a890;
constexpr u32 kEllipsisGerman = 0x53a9c0, kEllipsis = 0x53a9c8;
constexpr u32 kControlsScreen = 0x53a5fc, kGraphicsScreen = 0x53a65c, kSmallBack = 0x53a604;
constexpr u32 kRaceNow = 0x53a9cc, kExitProgram = 0x53a9e4, kHostOnly = 0x53aa04;
constexpr u32 kPercentS = 0x53aa10, kOpponentCars = 0x53a68c, kClassA = 0x53aa14, kClassB = 0x53aa1c;
constexpr u32 kClassC = 0x53aa24, kSecondCar = 0x53aa2c, kCars = 0x53aa34, kTracks = 0x53aa3c;
constexpr u32 kCountedText = 0x53aa44, kDontHide = 0x53aa50, kRecordTracks = 0x53aa9c;
constexpr u32 kReplays = 0x53aaa4, kReplayFile = 0x53aaac, kJoinGameName = 0x53aab0;
constexpr u32 kGameFolder = 0x7a2db4;
// The menus' text: its fonts (0x12 the menus', 0x24 the big one).
constexpr int32_t kMenuFont = 0x12, kBigFont = 0x24;
constexpr u32 kOne = 0x3f800000;
// The colours the widgets are drawn in.
constexpr u32 kYellow = 0xffe440, kBlue = 0xff649dfd, kGrey = 0x908080, kDark = 0x4a96;

/* ---- Small things ---- */

u32 word(App* app, u32 at)
{
    return app->getMemory<u32>(at);
}

void setWord(App* app, u32 at, u32 value)
{
    app->getMemory<u32>(at) = value;
}

int16_t half(App* app, u32 at)
{
    return app->getMemory<int16_t>(at);
}

uint8_t byteAt(App* app, u32 at)
{
    return app->getMemory<uint8_t>(at);
}

float floatAt(App* app, u32 at)
{
    return app->getMemory<float>(at);
}

double doubleAt(App* app, u32 at)
{
    return app->getMemory<double>(at);
}

u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

float floatOf(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* A word sign-extended, as movsx and sar 0x10 make it. */
int32_t wide(int16_t value)
{
    return int32_t(value);
}

/* A string of the game's memory as the services' host versions take it: null for 0 (none, for the menus'
 * text, which draws nothing of none). */
const char* hostText(App* app, u32 at)
{
    return arena::text(app, at);
}

/* The same for a callee that has no "none" and reads what is at the address, 0 as well (the shapes' name, the
 * turned text, the title): the game's memory there. */
const char* memoryText(App* app, u32 at)
{
    return placeOf(app, at);  // a button's text may be a settings name (a player's name)
}

/* The game's string function, inline: how long a string is. */
u32 length(App* app, u32 s)
{
    u32 n = 0;
    while (placeAt<uint8_t>(app, s + n) != 0)
        ++n;
    return n;
}

/* idiv: the remainder, as the x86's. */
int32_t remainderOf(int32_t dividend, int32_t by)
{
    return int32_t(int64_t(dividend) % int64_t(by));
}

/* sar 1 after subtracting the sign: halved toward 0. */
int32_t halved(int32_t value)
{
    return (value - (value >> 31)) >> 1;
}

/* The demo marks an item greyed: its flag 1 set where the demo's command
 * line (0x20) marks the item (its mark's bit 1), or (0x10) any mark -- or
 * the demo is on with neither of them. */
void demoGreys(App* app, u32 at)
{
    Item& it = item<Item>(app, at);
    const uint8_t marks = kDemoMarks(app);
    if ((marks & 0x20) != 0 && (uint8_t(it.demoMark) & 1) != 0)
        return;
    if ((kDemoMarks(app) & 0x10) != 0 && it.demoMark != 0)
        return;
    const uint8_t now = kDemoMarks(app);
    if ((now & 0x20) != 0 || (now & 0x10) != 0)
        it.state |= menu::kGreyed;
}

/* Whether the demo hides the widgets: its flag and on. */
bool demoHides(App* app)
{
    return (kDemoFlags(app) & 0x40) != 0 && kDemoOn(app) != 0;
}

/* The calls the widgets make, as C++ (with the thread where the callee takes one).  `get` and the overloads
 * taking `result` put what the callee gave back in the caller's own named local; the others drop it. */
struct Caller
{
    App* app;

    template <auto Core, class... P>
    auto callNamed(P... p)
    {
        if constexpr (std::is_invocable_v<decltype(Core), App*, P...>)
            return Core(app, p...);
        else
            return Core(app, p...);
    }
    /* `Core` called, its answer dropped. */
    template <auto Core, class... P>
    void plain(P... p)
    {
        callNamed<Core>(p...);
    }
    /* `Core` called, its answer in `result`. */
    template <auto Core, class... P>
    void get(u32& result, P... p)
    {
        result = u32(callNamed<Core>(p...));
    }
    /* A box of draw2d's, its four colours as the game's code pushes them. */
    template <auto Core>
    void boxed(int32_t x, int32_t y, int32_t width, int32_t height, u32 c0, u32 c1, u32 c2, u32 c3)
    {
        const uint32_t colours[4] = {c0, c1, c2, c3};
        plain<Core>(x, y, width, height, static_cast<const uint32_t*>(colours));
    }
    /* port_text's menuTextDrawn (0x452190) and menuTextWidth (0x452020) of a string of the game's memory or
     * of the host's. */
    void textDrawn(u32 text, int32_t x, int32_t y, u32 font, int32_t align, u32 colour)
    {
        plain<text::host::menuTextDrawn>(hostText(app, text), x, y, font, align, colour);
    }
    void textDrawn(const std::string& text, int32_t x, int32_t y, u32 font, int32_t align, u32 colour)
    {
        plain<text::host::menuTextDrawn>(text.c_str(), x, y, font, align, colour);
    }
    void textDrawn(u32& result, const std::string& text, int32_t x, int32_t y, u32 font, int32_t align, u32 colour)
    {
        get<text::host::menuTextDrawn>(result, text.c_str(), x, y, font, align, colour);
    }
    void textWidth(u32 text, u32 font)
    {
        plain<text::host::menuTextWidth>(hostText(app, text), font);
    }
    void textWidth(u32& width, u32 text, u32 font)
    {
        get<text::host::menuTextWidth>(width, hostText(app, text), font);
    }
    void textWidth(u32& width, const std::string& text, u32 font)
    {
        get<text::host::menuTextWidth>(width, text.c_str(), font);
    }
    /* draw2d's turned text (0x4da120) and title (0x4da1e0) of a string of the game's memory. */
    void turnedText(u32 text, int32_t x, int32_t y, u32 scale, int32_t turn, u32 colour)
    {
        plain<draw2d::host::turnedText>(memoryText(app, text), x, y, scale, turn, colour);
    }
    void titleText(u32& sweeping, u32 text, int32_t x, int32_t y, u32 start)
    {
        get<draw2d::host::titleText>(sweeping, memoryText(app, text), x, y, start);
    }
    /* port_shapes' menu shape named by the four bytes at `name` (0x4d5db0): its number. */
    void shapeNamed(u32& shape, u32 name)
    {
        get<shapes::host::shapeNamed>(shape, memoryText(app, name));
    }
    /* port_menus' 0x4429c0: whether the codelink at `codelink` names the name at `name` (false for none of
     * either). */
    bool codelinkNamed(u32 codelink, u32 name)
    {
        return codelink != 0 && name != 0
               && menus::host::codelinkNames(app, hostText(app, codelink), hostText(app, name));
    }
    /* port_text's line `number` of the language's text (0x4d1850; a name handed on past them): the text. */
    void line(u32& text, int32_t number, u32 name)
    {
        get<text::host::lineText>(text, number, name);
    }
    /* port_sound_effects' menu effect (0x4181d0). */
    void effect(int32_t effect, int32_t volume)
    {
        plain<playMenuEffectOf>(effect, volume);
    }
    /* port_text's 0x451530: the screen behind dimmed by `shade` (a float's bits; a race's pause screens put
     * theirs there instead). */
    void dimmedBy(u32 shade)
    {
        text::host::dimmed(app, shade);
    }
    /* sprintf's text (0x4df690) of `format` and `words`, on the host, to the byte what it writes. */
    std::string formatted(u32 format, std::initializer_list<u32> words)
    {
        arena::Words more({});
        for (const u32 w : words)
            more.word[more.count++] = w;
        return crt::host::format(app, format, more);
    }
};

/* port_shapes' 0x4d66f0: art record `record`'s width and height. */
struct ShapeSize
{
    int16_t width, height;
};

ShapeSize shapeSize(App* app, int32_t record)
{
    ShapeSize size{};
    shapes::host::shapeSize(app, record, size.width, size.height);
    return size;
}

/* The clipper's quad of the corners at a, b, c, d (native_vertices.h: quadClipped, 0x4c12e0). */
void quadClipped(Caller& call, u32 a, u32 b, u32 c, u32 d)
{
    vertices::quadClipped(call.app, a, b, c, d);
}

/* native_render's bouncing pictures of the text effects (0x4a4410, render::bouncersDrawn). */
void bouncersDrawn(Caller& call)
{
    render::bouncersDrawn(call.app);
}

/* ---- The lists ---- */

/* List `i` of listNumber's: the game's, or one of the port's. */
ListRow listRow(App* app, int32_t i)
{
    if (i >= kPortListFirst)
        return record<ListRow>(app, renderScaleListRow() + u32(i - kPortListFirst) * sizeof(ListRow));
    return kLists(app, i);
}

/* The lists' table looked through for name `name` up to an entry whose name
 * it is or the end (a name 0): that entry's number.  The port's: past the
 * game's end, its own rows, numbered from kPortListFirst; none of them, the
 * game's end. */
int32_t listNumber(App* app, u32 name)
{
    Caller call{app};
    int32_t i = 0;
    for (;; ++i)
    {
        const u32 entry = kLists(app, i).name;
        if (entry == 0)
            break;
        u32 compared;
        call.get<crt::strcmp>(compared, name, entry);
        if (compared == 0)
            return i;
    }
    if (renderScaleListRow() != 0)
        for (int32_t j = 0;; ++j)
        {
            const u32 entry = listRow(app, kPortListFirst + j).name;
            if (entry == 0)
                break;
            u32 compared;
            call.get<crt::strcmp>(compared, name, entry);
            if (compared == 0)
                return kPortListFirst + j;
        }
    return i;
}

/* 0x442b90's: the colours of list `name`'s lines, or 0. */
int32_t coloursOf(App* app, u32 name)
{
    if (name == 0)
        return 0;
    const int32_t i = listNumber(app, name);
    const ListRow l = listRow(app, i);
    return l.name != 0 ? int32_t(l.colours) : 0;
}

/* 0x442bf0's: which lines of list `name` may be chosen (a word each), or 0. */
int32_t allowedOf(App* app, u32 name)
{
    if (name == 0)
        return 0;
    const int32_t i = listNumber(app, name);
    const ListRow l = listRow(app, i);
    return l.name != 0 ? int32_t(l.allowed) : 0;
}

/* port: a list the game has not got, named by the menu files of another version of it: logged once for each name. */
void unknownListLogged(App* app, u32 name)
{
    static std::vector<std::string> s_logged;
    const std::string list = hostText(app, name);
    if (std::find(s_logged.begin(), s_logged.end(), list) != s_logged.end())
        return;
    s_logged.push_back(list);
    SDL_Log("[FE] the menu files name the list \"%s\", which the game has not got", list.c_str());
}

/* port: item `at` greyed out and hidden where its list `name` is one the game has not got: nothing of it is
 * drawn, and the keys and the pointer pass it by. */
void hiddenWithoutList(App* app, u32 at, u32 name)
{
    if (name == 0 || byteAt(app, name) == 0 || listRow(app, listNumber(app, name)).name != 0)
        return;
    unknownListLogged(app, name);
    Item& it = item<Item>(app, at);
    it.setStateWord(uint16_t(it.stateWord() | menu::kGreyedAndHiddenWord));
}

/* 0x442c80's: the lines of list `name`, where its line chosen is kept to
 * `chosenAt`; 0 for a list not found (chosenAt not written; port: the
 * original stands still there until a key comes). */
int32_t linesOf(App* app, u32 name, u32& chosenAt)
{
    if (name == 0)
        return 0;
    const int32_t i = listNumber(app, name);
    const ListRow l = listRow(app, i);
    if (l.name != 0)
    {
        chosenAt = l.chosen;
        return int32_t(l.lines);
    }
    unknownListLogged(app, name);
    return 0;
}

/* 0x442c50's: how many lines list `name` has; none where it is not found. */
int32_t lengthOf(App* app, u32 name)
{
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, name, chosenAt);
    if (lines == 0)
        return 0;
    int32_t n = 0;
    while (half(app, u32(lines) + u32(n) * 2) != 0)
        ++n;
    return n;
}

/* ---- The HUD's art ---- */

}  // namespace

namespace
{

/* The language's hud.fsh (the language's number less one, 0 to 4), or null for none. */
u32 languageHud(App* app)
{
    const u32 language = u32(gameSettings(app).language) - 1;
    return language <= 4 ? kLanguageHuds[language] : 0;
}

/* The rest of 0x44ac90's, for the .fsh `name` with hud.fsh's name made the language's: its shapes kept at
 * 0x55922c unless they are, by that name; those before freed. */
int32_t hudShapesKept(App* app, const char* name)
{
    if (kHudShapes(app) != 0)
    {
        // The runtime's strcmp's 0, the names the same.
        if (std::strcmp(name, hostText(app, kHudName)) == 0)
            return int32_t(kHudShapes(app));
        crt::free(app, kHudShapes(app));
    }
    const u32 shapes = frontend::draw::host::loadQfsFlags(app, name, 0x10u);
    kHudShapes.set(app, shapes);
    arena::putText(app, kHudName, name);
    return int32_t(kHudShapes(app));
}

}  // namespace

/* 0x44ac90's: the shapes of the .fsh named `name` loaded (0x4956f0) and kept
 * at 0x55922c -- hud.fsh's name made the language's in a copy first -- unless
 * they are, by that name; those before freed. */
int32_t host::shapesLoaded(App* app, const char* name)
{
    std::string named = name;
    const std::string::size_type found = named.find(hostText(app, kHud));
    const u32 hud = languageHud(app);
    if (found != std::string::npos && hud != 0)
        named = named.substr(0, found) + hostText(app, hud);
    return hudShapesKept(app, named.c_str());
}

/* ---- The screen redrawn ---- */

/* 0x44b170's: the screen drawn again -- its items, a dialog over them -- and
 * shown. */
void screenRedrawn(App* app)
{
    Caller call{app};
    call.plain<graphics::windowTakenAndCleared>();
    call.plain<loop::drawItemsOf>(kScreen(app));
    if (dialogs::dialogShownOf(app) != 0)
        call.plain<dialogs::dialogPassOf>();
    call.plain<graphics::flipAndWait>();
}

/* 0x440d20's: as a network game is left, if it was asked for (0x555748),
 * the screen drawn and shown until its slide (0x5f3fcc) reaches 0x251. */
void slideFinished(App* app)
{
    constexpr Var<int32_t> kAsked{0x555748}, kSlide{0x5f3fcc};
    if (kAsked(app) == 0)
        return;
    kAsked.set(app, 0);
    Caller call{app};
    while (kSlide(app) < 0x251)
    {
        u32 menu;
        call.plain<graphics::windowTakenAndCleared>();
        call.get<loop::currentMenuOf>(menu);
        call.plain<loop::drawItemsOf>(menu);
        call.plain<graphics::flipAndWait>();
    }
}

/* 0x43fdd0's: the network game chosen in the select list (0x5556c8) of the
 * games found (0x5f3ff0) joined: "joining" said, the screen drawn fifteen
 * times, the game's record (0x14 bytes, in the games found) handed to the join
 * (0x49e800); joined, the dialog closed and the screen drawn: 5, else 0. */
int32_t joined(App* app)
{
    constexpr Var<u32> kGames{0x5f3ff0}, kSelectList{0x5556c8};
    const u32 games = kGames(app);
    if (half(app, games) == 0)
        return 0;
    // The record in the games found: the join hands it on by address to the network's code (netsession::setGame).
    const u32 game = (item<SelectItem>(app, kSelectList(app)).chosen << 6) + word(app, games + 4) + 0x2c;
    Caller call{app};
    call.plain<frontend::dialogs::messageById>(0xcu);
    for (u32 i = 0; i < 0xf; ++i)
        screenRedrawn(app);
    u32 session;
    call.get<frontend::connect::joinSession>(session, game);
    if (session == 0)
        return 0;
    call.plain<dialogs::endMessageOf>();
    screenRedrawn(app);
    return 5;
}

namespace
{

/* ---- The handlers the screens' code gives their widgets ---- */

/* A button's handler (+0x64) called as the button's key calls it, for button `button`: its answer.  The template has none; the screens' code sets them as their screens open. */
u32 buttonHandled(Caller& call, u32 handler, u32 button)
{
    return menu::onClick(call.app, handler, button);
}

/* A rectangle's function over it (+0x54) called for rectangle `rect`.  Only the load and save screen sets
 * one (its description). */
void rectangleOver(Caller& call, u32 over, u32 rect)
{
    menu::onRectOver(call.app, over, rect);
}

/* A select list's function (+0x74) told of the line chosen: the list, the line.  Only the load and save
 * screen sets one (its selection moved). */
void selectionTold(Caller& call, u32 told, u32 list, u32 line)
{
    menu::onSelectTold(call.app, told, list, line);
}

/* ---- A network race's marks ---- */

/* 0x440c40's: the ready mark beside the race's button at (x, y) -- this
 * machine ready or not (0x6fd508) -- its glow pulsing (0x55574c, 0x200 steps
 * up and down). */
void readyMarks(App* app, int32_t x, int32_t y)
{
    constexpr Var<int32_t> kPulse{0x55574c};
    const int32_t step = remainderOf(kPulse(app) + 0xb, 0x200);
    kPulse.set(app, step);
    const u32 colour = (u32(step < 0x100 ? step : 0x1ff - step) << 24) + 0xffffff;
    Caller call{app};
    const int32_t ready = gameSettings(app).networkLobby;
    const u32 glow = ready != 0 ? 0x5f4004 : 0x5f3ff6, mark = ready != 0 ? 0x5f3ff4 : 0x5f3ff8;
    if (half(app, glow) != 0)
    {
        call.plain<shapes::host::drawArt>(u32(wide(half(app, glow))), u32(x - 6), u32(y - 5), colour);
    }
    if (half(app, mark) != 0)
    {
        const int32_t dx = ready != 0 ? -1 : 0, dy = ready != 0 ? 1 : 0;
        call.plain<shapes::host::drawShape>(u32(wide(half(app, mark))), u32(x + dx), u32(y + dy));
    }
}

/* ---- The licence screen ---- */

}  // namespace

/* 0x4d88f0's: the rectangle (left, top) to (right, bottom) with a colour at
 * each corner, through 0x4d81b0. */
int32_t colouredRectangleOf(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                           const u32 colours[4])
{
    Caller call{app};
    u32 drawn;
    call.get<draw2d::host::shadedRectangle>(drawn, left, top, right, bottom, static_cast<const uint32_t*>(colours));
    return int32_t(drawn);
}

namespace
{

/* 0x442450's: the licence screen's pass, once the clock is 5 past the last
 * (0x5f40c4): on a card without alpha and in a 2D mode, the band of the page
 * shown (0x5f40c0: 3 on the left, 2 on the right) shaded, and its picture
 * drawn (0x555c38).  0. */
int32_t licenceDrawn(App* app)
{
    constexpr Var<int32_t> kLast{0x5f40c4}, kPage{0x5f40c0}, kSlideX{0x555c2c}, kMode{0x555c34};
    constexpr Var<u32> kPicture{0x555c38};
    while (*reinterpret_cast<volatile int32_t*>(&app->getMemory<int32_t>(kClock.at)) < kLast(app) + 5)
    {
    }
    kLast.set(app, 0);
    const uint8_t flags = kRenderFlags(app);
    if ((flags & 2) == 0 && (flags & 0x40) == 0)
    {
        const u32 mode = word(app, (u32(kMode(app)) << 4) + 0x555758);
        if (mode == 0 || mode == 1)
        {
            if (kPage(app) == 3)
            {
                int32_t left = kSlideX(app) - 0x112;
                const int32_t right = kSlideX(app) + 0x2e;
                if (left < 0x2e)
                    left = 0x2e;
                const u32 colours[] = {0x106060a0, 0xff6060a0, 0xff6060a0, 0x106060a0};
                colouredRectangleOf(app, left, 0x49, right, 0x165, colours);
            }
            if (kPage(app) == 2)
            {
                int32_t right = kSlideX(app) + 0x392;
                const int32_t left = kSlideX(app) + 0x252;
                if (right > 0x252)
                    right = 0x252;
                const u32 colours[] = {0xff6060a0, 0x106060a0, 0x106060a0, 0xff6060a0};
                colouredRectangleOf(app, left, 0x49, right, 0x165, colours);
            }
        }
    }
    const u32 picture = kPicture(app);
    if (picture != 0)
    {
        Caller call{app};
        call.plain<shapes::host::drawShape>(picture, u32(kSlideX(app) + 0x10), 0x39);
    }
    return 0;
}

/* ---- The text box ---- */

/* The arrows' shapes: up and down, plain and under the pointer. */
constexpr Var<int16_t> kUpArrow{0x677d40}, kDownArrow{0x677d46}, kUpArrowLit{0x677d44}, kDownArrowLit{0x677d42};
constexpr u32 kArrowNames[] = {0x539918, 0x539920, 0x539928, 0x539930};  // bup1, bdn1, yup1, ydn1

/* Whether the screen of item `item` is the one shown (0x44a660). */
int32_t shownNow(App* app, u32 item)
{
    Caller call{app};
    u32 shown;
    call.get<frontend::loop::shownNow>(shown, item);
    return int32_t(shown);
}

}  // namespace

/* 0x455e30's: text box `at` drawn -- its field, its text wrapped into it from
 * its first line (the lines it takes noted), the arrows at its right, lit
 * under the pointer (`lit`). */
int32_t textBoxDrawn(App* app, u32 at, u32 lit)
{
    const int32_t shown = shownNow(app, at);
    if (shown == 0)
        return 0;
    TextBoxItem& t = item<TextBoxItem>(app, at);
    u32 colour = 0xff649dfd;
    int16_t down;
    if ((t.state & 1) != 0)
    {
        colour = kDark;
        down = kDownArrow(app);
    }
    else
    {
        if (lit != 0)
            colour = kYellow;
        down = colour == kYellow ? kDownArrowLit(app) : kDownArrow(app);
    }
    Caller call{app};
    const ShapeSize arrow = shapeSize(app, wide(down));
    const u32 edge = colour == kYellow ? 0xffffe440 : 0xff000040;
    if ((kRenderFlags(app) & 2) != 0)
        call.plain<graphics::sendState>(6, 1);
    {
        const int32_t width = wide(arrow.width) + wide(t.width) + 1;
        call.boxed<draw2d::host::shadedBox>(u32(wide(t.x)), u32(wide(t.y)), u32(width), u32(wide(t.height)), 0xa0000040, 0xa0000040, 0xd0222222, 0xd0222222);
        call.plain<draw2d::host::outline>(u32(wide(t.x)), u32(wide(t.y)), u32(width), u32(wide(t.height)), edge);
        if ((kRenderFlags(app) & 2) != 0)
            call.plain<graphics::sendState>(6, 0);
        call.plain<text::selectFontOf>(kMenuFont);
    }
    kScreenTextSize.set(app, kOne);
    if (t.text != 0)
    {
        // The wrapping's widest line, height and lines (the code's three locals, which it hands by address).
        int32_t widest = 0, height = 0, lines = 0;
        text::host::Box box{hostText(app, t.text), u32(kMenuFont), colour, wide(t.x), wide(t.y), wide(t.width) - 1,
                            &widest, &height, &lines, 0, wide(t.gap), wide(t.first)};
        text::host::wrappedText(app, box);
        item<TextBoxItem>(app, at).lines = int16_t(lines);
    }
    else
        t.lines = 1;
    const u32 up = u32(wide(colour == kYellow ? kUpArrowLit(app) : kUpArrow(app)));
    const int32_t right = wide(t.x) + wide(t.width);
    call.plain<shapes::host::drawShape>(up, u32(right), u32(wide(t.y)));
    const int32_t bottom = wide(t.height) + wide(t.y) - 1 - wide(arrow.height);
    call.plain<shapes::host::drawShape>(u32(wide(down)), u32(right), u32(bottom));
    return 0;
}

/* 0x456020's: key `key` on text box `at`: Enter on its up arrow scrolls it
 * up a line, on its down arrow down one, as far as its lines go: 2; else 0. */
int32_t textBoxKeyed(App* app, u32 at, u32 key)
{
    const int32_t shown = shownNow(app, at);
    if (shown == 0)
        return 0;
    Caller call{app};
    const ShapeSize arrow = shapeSize(app, wide(kDownArrowLit(app)));
    TextBoxItem& t = item<TextBoxItem>(app, at);
    const int16_t width = arrow.width, height = arrow.height;
    // The arrows' boxes (the code's words: top, left, width, height).
    const int16_t left = int16_t(t.x + t.width);
    const int16_t upTop = t.y, downTop = int16_t(t.y + t.height - height);
    if (int16_t(key) != 0xd)
        return 0;
    u32 onUpArrow, onDownArrow;
    call.get<frontend::glue::pointerInBoxOf>(onUpArrow, upTop, left, width, height);
    if (onUpArrow != 0)
    {
        const int16_t first = int16_t(t.first - 1);
        t.first = first;
        if (first < 0)
            t.first = 0;
        return 2;
    }
    call.get<frontend::glue::pointerInBoxOf>(onDownArrow, downTop, left, width, height);
    if (onDownArrow == 0)
        return 0;
    ++t.first;
    if (wide(t.first) > wide(t.owned) - wide(t.gap))
        --t.first;
    return 2;
}

/* 0x456110's: text box `at` laid out: its box its field and its arrows.
 * The arrow's width (the game's code gives the dword it was put in, its upper
 * half what its stack held there -- taken as 0; no caller reads it). */
int32_t textBoxLaidOut(App* app, u32 at)
{
    const int32_t shown = shownNow(app, at);
    if (shown == 0)
        return 0;
    TextBoxItem& t = item<TextBoxItem>(app, at);
    t.boxLeft = t.x;
    t.boxTop = t.y;
    t.boxHeight = t.height;
    t.boxWidth = t.width;
    const u32 width = uint16_t(shapeSize(app, wide(kDownArrowLit(app))).width);
    t.boxWidth = int16_t(t.boxWidth + int16_t(width));
    return int32_t(width);
}

/* 0x456170's: as text box `at` is shown, its arrows' shapes found (bup1,
 * bdn1, yup1, ydn1). */
int32_t textBoxShowing(App* app, u32 at)
{
    const int32_t shown = shownNow(app, at);
    if (shown == 0)
        return 0;
    Caller call{app};
    const Var<int16_t> arrows[] = {kUpArrow, kDownArrow, kUpArrowLit, kDownArrowLit};
    u32 shape = 0;
    for (int i = 0; i < 4; ++i)
    {
        call.shapeNamed(shape, kArrowNames[i]);
        arrows[i].set(app, int16_t(shape));
    }
    return int32_t(shape);
}

/* 0x4561d0's: as text box `at` is hidden, its own text freed. */
int32_t textBoxHiding(App* app, u32 at)
{
    const int32_t shown = shownNow(app, at);
    TextBoxItem& t = item<TextBoxItem>(app, at);
    if (shown == 0 || t.owned == 0)
        return shown;
    Caller call{app};
    u32 freed;
    call.get<crt::free>(freed, t.text);
    item<TextBoxItem>(app, at).owned = 0;
    return int32_t(freed);
}

namespace
{

/* ---- The track's map ---- */

/* The map's slide: its step (0 waiting, 1 coming in, 2 going), how far. */
constexpr Var<int32_t> kMapStep{0x677d7c}, kMapAlong{0x677d78};
constexpr Var<int32_t> kMapLine{0x559818};
constexpr Table<int16_t> kMapWidth{0x677d66}, kMapX{0x677d5e};
constexpr Var<int16_t> kMapTile{0x677d90};

/* 0x456320's: the track's map slid in and out: 15 bands of it drawn, each at
 * its place along the slide (a float, kept in the code's frame) while
 * that is within 0 and 1, the slide stepped on -- `advance` lets it go from
 * coming in to going.  1 while it waits, 0 once it moves. */
int32_t mapSlid(App* app, u32 advance)
{
    // The slide's place: written on every path but a step past 2, which nothing makes
    // (the step is only ever set to 0, 1 and 2, here and by the glow's pass).
    u32 along = 0;
    int32_t result = 1;
    const u32 step = u32(kMapStep(app));
    if (step == 0)
    {
        along = 0;
        kMapAlong.set(app, kMapAlong(app) + 1);
    }
    else if (step == 1)
    {
        const int32_t was = kMapAlong(app);
        if (was < 0x100)
        {
            kMapAlong.set(app, was + 0xc);
            if (was + 0xc > 0x100)
                kMapAlong.set(app, 0x100);
        }
        along = bitsOf(float(fp::add(fp::mul(Float(kMapAlong(app)), Float(floatAt(app, 0x539a48))),
                                   Float(doubleAt(app, 0x539a50)))));
        result = 0;
    }
    else if (step == 2)
    {
        const int32_t was = kMapAlong(app);
        if (was != 0)
        {
            kMapAlong.set(app, was - 0x14);
            if (was - 0x14 > 0)
                result = 0;
            else
                kMapAlong.set(app, 0);
        }
        along = bitsOf(float(fp::add(fp::mul(Float(kMapAlong(app)), Float(floatAt(app, 0x539a48))),
                                   Float(doubleAt(app, 0x539a58)))));
    }
    const bool wideMap = kMapWidth(app, kMapLine(app)) > 0x140;
    const int32_t height = 0xfa, top = wideMap ? 0x80 : 0x200;
    Caller call{app};
    for (int32_t band = 0; band < 0xf; ++band)
    {
        const u32 now = u32(kMapStep(app));
        if (now == 0)
        {
            if (kMapAlong(app) == 0x3c)
            {
                kMapAlong.set(app, 0);
                kMapStep.set(app, 1);
            }
            band = 0xe;
            along = 0;
        }
        else if (now == 1)
        {
            if (kMapAlong(app) == 0x100)
            {
                along = kOne;
                band = 0xe;
            }
            else
                along = bitsOf(float(fp::add(Float(floatOf(along)), Float(doubleAt(app, 0x539a60)))));
            if (advance != 0)
                kMapStep.set(app, kMapStep(app) + 1);
        }
        else if (now == 2)
            along = bitsOf(float(fp::add(Float(floatOf(along)), Float(doubleAt(app, 0x539a68)))));
        const Float v = Float(floatOf(along));
        const Float vd = Float(double(v));
        if (Float(0.0) > vd)
            continue;
        if (!(Float(1.0) >= vd))
            continue;
        const int32_t line = kMapLine(app);
        const Float vk = fp::mul(v, Float(floatAt(app, 0x539a70)));
        const Float rest = fp::sub(Float(1.0), vd);
        const Float wRest = fp::mul(Float(kMapWidth(app, line)), rest);
        const Float xRest = fp::mul(rest, Float(kMapX(app, line)));
        const Float topV = fp::mul(Float(top), v);
        const Float size = fp::add(vk, Float(floatAt(app, 0x539a74)));
        const Float downV = fp::mul(v, Float(height));
        const int32_t side = chopped<int32_t>(size);
        const Float across = fp::add(topV, wRest);
        const Float down = fp::add(downV, xRest);
        const int32_t x = chopped<int32_t>(across);
        const int32_t y = chopped<int32_t>(down);
        const u32 colour = band == 0xe ? 0xffffffff : 0x40ffffff;
        const int32_t half_ = halved(side);
        call.plain<draw2d::host::drawTileRectangle>(u32(wide(kMapTile(app))), u32(x - half_), u32(x + half_), u32(y - half_), u32(y + half_), colour, colour);
    }
    return result;
}

/* 0x456590's: the track's facts under its map: its name and length, the
 * length in km or miles by the language, at its place by the track. */
int32_t trackFacts(App* app)
{
    std::string text;
    const int32_t track = gameSettings(app).track;
    int32_t x, y;
    if (track == 4)
        y = 0x1ae, x = 0xc8;
    else if (track == 0 || track == 7 || track == 8)
        y = 0x19a, x = 0xfa;
    else
        y = 0x186, x = 0x1d1;
    Caller call{app};
    const int32_t language = gameSettings(app).language;
    if (language == 0)
    {
        u32 miles;
        call.line(miles, 6, u32(x));
        text = call.formatted(0x539a78u, {word(app, u32(gameSettings(app).track) * 4 + 0x559644), miles});
    }
    else
    {
        const u32 table = language == 1 || language == 2 || language == 5 ? 0x559668 : 0x55968c;
        const u32 length = word(app, u32(gameSettings(app).track) * 4 + table);
        text = call.formatted(0x539a80u, {length});
    }
    u32 drawn;
    call.textDrawn(drawn, text, u32(x), u32(y), kMenuFont, 0, 0x488cfd);
    return int32_t(drawn);
}

}  // namespace

/* 0x456800's: the track's map's tile `index` (its 16 by 16 picture of the
 * track's, 0x559764, on EA's bitmap) made shape `shape`'s textures: their
 * record. */
int32_t mapShape(App* app, u32 shape, int32_t index)
{
    constexpr Var<u32> kMapArt{0x677d80};
    Caller call{app};
    u32 bitmap;
    call.get<frontend::ealibrary::windowBitmapCreateDefault>(bitmap, 0x100u, 0x100u, 0x10u, 0x10u);
    call.plain<frontend::eadisplay::bitmapDrawInto>(bitmap);
    call.plain<frontend::ealibrary::drawClearClip>(byteAt(app, 0x565010) == 8 ? 0xffu : 0u);
    u32 art = 0x100;
    if (kMapArt(app) != 0)
    {
        art = word(app, (u32(gameSettings(app).track) << 4) + u32(index) * 4 + 0x559764);
        u32 found;
        call.get<frontend::ealibrary::shapeFileFind>(found, kMapArt(app), art);
        call.plain<frontend::appfiles::blitShapeAtPosition>(found);
    }
    call.plain<frontend::eadisplay::bitmapDrawToScreen>();
    u32 textures;
    call.get<shapes::host::artTextures>(textures, word(app, bitmap + 0x20), int32_t(shape));
    call.plain<frontend::ealibrary::windowBitmapFree>(bitmap);
    return int32_t(textures);
}

/* 0x4d6730's: menu shape `shape` drawn turned by `angle` and scaled by
 * `scale` (a float's bits) about (x, y), `nudge` to the left: a quad of each
 * of its tiles through the clip (0x4c12e0), as the 2D screens draw (depth and
 * w 0x563aa8, 0x563aac).  Its tiles across, or the angle, or the trace's. */
int32_t turnedShape(App* app, int32_t shape, int32_t x, int32_t y, int32_t nudge, int32_t angle,
                   u32 scaleBits)
{
    const float scale = float(fp::mul(Float(floatOf(scaleBits)), Float(doubleAt(app, 0x54965c))));
    const u32 turn = bitsOf(float(fp::mul(Float(angle), Float(doubleAt(app, 0x549664)))));
    if (kOverRace(app) != 0)
        return angle;
    const u32 rec = u32(shape) * 0x14 + 0x8b48c0;
    int32_t tile = wide(half(app, rec + 0xc));
    Caller call{app};
    if (tile == -1)
    {
        call.plain<raceload::noHook>();
        return int32_t(u32(shape) * 0x14);
    }
    const Float s = Float(scale);
    const Float k = Float(floatAt(app, 0x54966c));
    const Float across = fp::mul(Float(wide(half(app, rec + 4))), s);
    const Float down = fp::mul(s, Float(-wide(half(app, rec + 6))));
    const Float halfAcross = fp::mul(across, k);
    const Float halfDown = fp::mul(k, down);
    app->getMemory<float>(0x563b18) = float(Float(floatAt(app, 0x563aa8)));
    app->getMemory<float>(0x563b1c) = float(Float(floatAt(app, 0x563aac)));
    setWord(app, 0x563af8, word(app, 0x563b18));
    app->getMemory<float>(0x563afc) = float(Float(floatAt(app, 0x563b1c)));
    setWord(app, 0x563ad8, word(app, 0x563af8));
    app->getMemory<float>(0x563adc) = float(Float(floatAt(app, 0x563afc)));
    const Float depth = Float(floatAt(app, 0x563ad8)), w = Float(floatAt(app, 0x563adc));
    const Float left = fp::sub(Float(nudge), halfAcross);
    app->getMemory<float>(0x563ab8) = float(depth);
    const float x0 = float(fp::add(left, Float(wide(half(app, rec + 8)))));
    app->getMemory<float>(0x563abc) = float(w);
    const float y0 = float(fp::add(halfDown, Float(wide(half(app, rec + 0xa)))));
    for (const u32 code : {0x563b20u, 0x563b00u, 0x563ae0u, 0x563ac0u})
        setWord(app, code, 0xffffffff);
    // A trig function of the angle, left on the x87's stack by the game's code.
    // 0x4ea930's and 0x4ea950's sine and cosine of the float.
    const auto sine = [&](Float& value) { value = frontend::simcameras::sineValue(app, turn); };
    const auto cosine = [&](Float& value) { value = frontend::simcameras::cosineValue(app, turn); };
    int32_t columns = 0;
    for (int32_t column = 0;; ++column)
    {
        columns = wide(half(app, rec + 4));
        if (columns <= column)
            break;
        const Float xaFull = fp::add(fp::mul(Float(column), s), Float(x0));
        const float xa = float(xaFull);
        const float xb = float(fp::add(s, xaFull));
        for (int32_t row = 0;; ++row)
        {
            if (wide(half(app, rec + 6)) <= row)
                break;
            const Float yaFull = fp::add(fp::mul(Float(row), s), Float(y0));
            const float ya = float(yaFull);
            const float yb = float(fp::add(s, yaFull));
            const float xf = float(Float(x)), yf = float(Float(y));
            Float c, sn;
            float t;
            const auto vertexX = [&](u32 at_, float xs, float ys) {
                cosine(c);
                t = float(fp::add(fp::mul(c, Float(xs)), Float(xf)));
                sine(sn);
                app->getMemory<float>(at_) = float(fp::sub(Float(t), fp::mul(sn, Float(ys))));
            };
            const auto vertexY = [&](u32 at_, float xs, float ys) {
                sine(sn);
                t = float(fp::add(fp::mul(sn, Float(xs)), Float(yf)));
                cosine(c);
                app->getMemory<float>(at_) = float(fp::add(fp::mul(c, Float(ys)), Float(t)));
            };
            vertexX(0x563ab0, xa, ya);
            vertexX(0x563ad0, xb, ya);
            vertexX(0x563af0, xb, yb);
            vertexX(0x563b10, xa, yb);
            vertexY(0x563ab4, xa, ya);
            vertexY(0x563ad4, xb, ya);
            vertexY(0x563af4, xb, yb);
            vertexY(0x563b14, xa, yb);
            const u32 texture = word(app, u32(tile) * 0xc + 0x8b5090);
            ++tile;
            call.plain<graphics::sendState>(1, texture);
            for (u32 vertex = 0x563ab0; vertex <= 0x563b10; vertex += 0x20)
            {
                const int32_t wBits = int32_t(word(app, vertex + 0xc)), yBits = int32_t(word(app, vertex + 4));
                const int32_t xBits = int32_t(word(app, vertex));
                uint8_t code;
                if (wBits < 0 || wBits >= int32_t(word(app, 0x7d34f8)))
                    code = 0x10;
                else
                {
                    code = 0;
                    if (yBits < 0 || yBits < int32_t(word(app, 0x7d3504)))
                        code |= 8;
                    else if (yBits > int32_t(word(app, 0x7d3500)))
                        code |= 4;
                    if (xBits < 0 || xBits < int32_t(word(app, 0x7d34fc)))
                        code |= 1;
                    else if (xBits > int32_t(word(app, 0x7d350c)))
                        code |= 2;
                }
                app->getMemory<uint8_t>(vertex + 0x14) = code;
            }
            if ((kRenderFlags(app) & 2) == 0)
                quadClipped(call, 0x563ab0u, 0x563ad0u, 0x563af0u, 0x563b10u);
        }
    }
    return columns;
}

namespace
{

/* 0x456670's: the "glow" image's pass: on the track's screen once it has slid
 * in, the facts drawn, the map's shape turned, its line pulsing, the
 * description spoken a line at a time as the last ends (0x559818, 0x559820),
 * the map's tile of that line drawn and slid.  9 while the track is not the
 * map's (0x677d8c); 0. */
int32_t glowDrawn(App* app)
{
    constexpr Var<int32_t> kMapTrack{0x677d8c}, kAngle{0x559824}, kPulse{0x55981c}, kSpoken{0x559820};
    if (kSlidingIn(app) != 0)
        return 0;
    if (gameSettings(app).track != kMapTrack(app))
        return 9;
    trackFacts(app);
    const int32_t angle = kAngle(app) + 4;
    kAngle.set(app, angle);
    const int32_t track = gameSettings(app).track;
    turnedShape(app, wide(half(app, 0x677d92)), wide(half(app, u32(track) * 2 + 0x5596b0)),
                wide(half(app, u32(track) * 2 + 0x5596c2)), 0, angle, kOne);
    const int32_t sum = kPulse(app) + 0x10;
    const int32_t pulse = remainderOf(sum, 0x200);
    kPulse.set(app, pulse);
    const u32 alpha = u32(pulse < 0x100 ? pulse : 0x1ff - pulse);
    Caller call{app};
    u32 speaking;
    call.get<spokenStatusOf>(speaking);
    if (speaking != 0 && kSpoken(app) != 0)
    {
        const int32_t line = kMapLine(app) + 1;
        kMapLine.set(app, line);
        if (line < 5)
        {
            const int32_t tile = mapShape(app, u32(wide(half(app, 0x677d90))), line - 1);
            kMapTile.set(app, int16_t(tile));
        }
        kMapStep.set(app, 0);
        kMapAlong.set(app, 0);
        const int32_t lines = int32_t(word(app, u32(gameSettings(app).track) * 4 + 0x5597f4));
        if (kMapLine(app) <= lines)
            call.plain<descriptionStarted>(u32(kMapLine(app)), 0x33u,
                                                                   u32(gameSettings(app).language));
    }
    const int32_t line = kMapLine(app);
    const u32 colour = (alpha << 24) + 0xffffff;
    if (line > int32_t(word(app, u32(gameSettings(app).track) * 4 + 0x5597f4)) || line <= 0)
    {
        kSpoken.set(app, 1);
        return 0;
    }
    const u32 at2 = u32(line) * 2;
    if (half(app, at2 + 0x677d6e) != 0)
        call.plain<shapes::host::drawArt>(u32(wide(half(app, at2 + 0x677d6e))), u32(wide(half(app, at2 + 0x677d4e))), u32(wide(half(app, at2 + 0x677d56))), colour);
    call.get<spokenStatusOf>(speaking);
    const int32_t slid = mapSlid(app, speaking);
    kSpoken.set(app, slid);
    return 0;
}

/* ---- The rectangle ---- */

/* The field box's four colours, as the code pushes them. */
constexpr u32 kFieldColours[] = {0xa0000060, 0xa0000050, 0xd0000020, 0xd0000010};

}  // namespace

/* 0x45fae0's: rectangle `at` drawn by its kind: 0 shaded in its corners'
 * colours, 1 a frame of four such bars (its thickness at 0x50), 2 a field
 * box (not while the screens slide in or the help is up); then, for the
 * first two kinds and a field box drawn, its function over it (0x54).  0. */
int32_t rectDrawn(App* app, u32 at)
{
    RectItem& r = item<RectItem>(app, at);
    const u32 kind = r.kind;
    Caller call{app};
    const int32_t x = wide(r.x), y = wide(r.y), width = wide(r.width), height = wide(r.height);
    const int32_t thick = wide(r.thick);
    const auto box = [&](int32_t bx, int32_t by, int32_t w, int32_t h) {
        call.boxed<draw2d::host::shadedBox>(u32(bx), u32(by), u32(w), u32(h), r.colours[0], r.colours[1], r.colours[2], r.colours[3]);
    };
    if (kind == 0)
    {
        box(x, y, width, height);
    }
    else if (kind == 1)
    {
        box(x, y, width, thick);
        box(x, y, thick, height);
        box(x, y + height - thick, width, thick);
        box(x + width - thick, y, thick, height);
    }
    else if (kind == 2)
    {
        if (kSlidingIn(app) != 0)
            return 0;
        u32 keyed;
        call.get<loop::keysTaken>(keyed);
        if (keyed != 0)
            return 0;
        call.boxed<draw2d::host::drawFieldBox>(u32(x), u32(y), u32(width), u32(height), kFieldColours[0], kFieldColours[1], kFieldColours[2], kFieldColours[3]);
    }
    else
        return 0;
    if (r.over != 0)
        rectangleOver(call, r.over, at);
    return 0;
}

/* ---- The text ---- */

/* 0x45fcd0's: text `at` drawn: in its colour (greyed, dark under the help),
 * the line of its list where it shows one, by its look -- framed, scaled and
 * shadowed or sweeping in on the 2D screens, plain and dimmed behind on a
 * race's pause screens; its sweep's restart cleared.  0. */
int32_t textDrawn(App* app, u32 at)
{
    if (demoHides(app))
        return 0;
    TextItem& t = item<TextItem>(app, at);
    static const u32 colours[] = {kYellow, 0xff649dfd, 0xffd59428, 0xff5abeff, 0xffffff};
    u32 colour = uint16_t(t.colour) <= 4 ? colours[uint16_t(t.colour)] : kYellow;
    Caller call{app};
    if (t.align == 3)
    {
        u32 keyed;
        call.get<loop::keysTaken>(keyed);
        if (keyed != 0)
            colour = kDark;
        if (kSlidingIn(app) != 0)
            return 0;
    }
    demoGreys(app, at);
    if ((t.state & 1) != 0)
        colour = kGrey;
    kNudge.set(app, wide(t.nudge));
    const int32_t x = wide(t.x), y = wide(t.y);
    const u32 list = t.listName;
    if (list != 0 && byteAt(app, list) != 0)
    {
        u32 chosenAt = 0;
        const int32_t lines = linesOf(app, list, chosenAt);
        if (lines != 0)
        {
            const u32 chosen = placeAt<u32>(app, chosenAt);
            u32 lineText;
            call.line(lineText, u32(wide(half(app, u32(lines) + chosen * 2))), chosen);
            item<TextItem>(app, at).text = lineText;
        }
    }
    const u32 align = t.align == 1 ? 4 : t.align == 2 ? 5 : 0;
    const u32 scale = t.scale;
    if (t.look == 1)
    {
        const u32 bright = colour | 0xff000000;
        if (kOverRace(app) != 0)
        {
            call.plain<text::selectFontOf>(kMenuFont);
            kNudge.set(app, wide(t.nudge));
            call.plain<text::keepTextScaleOf>();
            call.dimmedBy(kOne);
            if ((scale & 0x7fffffff) != 0)
            {
                call.turnedText(t.text, u32(x + 2), u32(y + 2), scale, 0, 0xff000000);
                call.turnedText(t.text, u32(x), u32(y), t.scale, 0, bright);
            }
            else
                call.textDrawn(t.text, u32(x), u32(y), kMenuFont, align, colour);
            call.plain<text::restoreTextScaleOf>();
        }
        else
        {
            call.plain<text::selectFontOf>(kBigFont);
            if ((scale & 0x7fffffff) != 0)
            {
                call.turnedText(t.text, u32(x + 4), u32(y + 4), scale, 0, 0xff000040);
                call.turnedText(t.text, u32(x + 2), u32(y + 2), t.scale, 0, 0xff000008);
                call.turnedText(t.text, u32(x), u32(y), t.scale, 0, bright);
            }
            else
            {
                bool swept = false;
                if (t.colour == 0)
                {
                    u32 sweeping;
                    call.titleText(sweeping, t.text, u32(x), u32(y), u32(wide(t.restart)));
                    swept = sweeping != 0;
                }
                if (!swept)
                {
                    call.textDrawn(t.text, u32(x + 4), u32(y + 4), kBigFont, align, 0x40);
                    call.textDrawn(t.text, u32(x + 2), u32(y + 2), kBigFont, align, 8);
                    call.textDrawn(t.text, u32(x), u32(y), kBigFont, align, colour);
                }
            }
        }
    }
    else
    {
        const u32 text = t.text;
        if (kOverRace(app) != 0)
        {
            if (dialogs::dialogShownOf(app) != 0)
                return 0;
        }
        call.plain<text::selectFontOf>(kMenuFont);
        kNudge.set(app, wide(t.nudge));
        if ((t.scale & 0x7fffffff) != 0)
        {
            call.turnedText(text, u32(x + 2), u32(y + 2), t.scale, 0, 0xff000000);
            call.turnedText(text, u32(x), u32(y), t.scale, 0, colour | 0xff000000);
        }
        else
            call.textDrawn(text, u32(x), u32(y), kMenuFont, align, colour);
    }
    item<TextItem>(app, at).restart = 0;
    kNudge.set(app, 0);
    return 0;
}

/* 0x460070's: text `at` laid out: its box at its place, as wide as its text
 * in the menus' font, 0x1d high.  The width. */
int32_t textLaidOut(App* app, u32 at)
{
    TextItem& t = item<TextItem>(app, at);
    t.boxLeft = t.x;
    t.boxTop = t.y;
    t.boxHeight = 0x1d;
    Caller call{app};
    u32 width;
    call.textWidth(width, t.text, kMenuFont);
    item<TextItem>(app, at).boxWidth = int16_t(width);
    return int32_t(width);
}

/* 0x4600b0's: as text `at` is shown: placed by the race's table where it is
 * aligned so, its sweep started but on the 2D screens' mode 9. */
void textShowing(App* app, u32 at)
{
    TextItem& t = item<TextItem>(app, at);
    if (t.align == 3)
    {
        t.x = int16_t(kPlaceX(app, wide(t.place)) + 0x92);
        t.y = kPlaceY(app, wide(t.place));
    }
    if (kScreenMode(app) != 9)
        t.restart = 1;
}

/* ---- The image ---- */

/* 0x460100's: image `at` drawn -- or what its codelink names: the track's
 * glow and map, the licence screen, the main and text effects, the logo, the
 * track's picture made from its art; slid in with the screen or by itself,
 * in its alpha, the 3 and 2 button bars and the small back's darkened, framed
 * where it is so; the band's effects after it.  The glow's or the licence's
 * answer, else 0. */
int32_t imageDrawn(App* app, u32 at)
{
    constexpr Var<int32_t> kTrackShown{0x678870};
    constexpr Var<u32> kArt{0x559228};
    Caller call{app};
    const auto codelinkIs = [&](u32 name) { return call.codelinkNamed(item<ImageItem>(app, at).codelink, name); };
    if (codelinkIs(kGlow))
        return glowDrawn(app);
    if (codelinkIs(kLicence))
        return licenceDrawn(app);
    if (demoHides(app))
        return 0;
    ImageItem& m = item<ImageItem>(app, at);
    const int32_t x = wide(m.x), y = wide(m.y);
    bool drawPlain = false;
    if (m.shape != 0)
    {
        if (codelinkIs(kMainEffects))
        {
            call.plain<shapes::host::drawShape>(u32(wide(m.shape)), u32(x), u32(y));
            call.plain<frontend::menupointer::drawScreenEffect>();
        }
        else
        {
            if (codelinkIs(kTextEffects))
            {
                call.plain<shapes::host::drawShape>(u32(wide(m.shape)), u32(x), u32(y));
                bouncersDrawn(call);
            }
            else
            {
                if (codelinkIs(kNfsLogo))
                {
                    call.plain<frontend::menupointer::drawLogo>(at, u32(x), u32(y));
                }
                else
                {
                    if (codelinkIs(kTrackImage))
                    {
                        if (gameSettings(app).track != kTrackShown(app))
                        {
                            const u32 shape = u32(wide(m.shape));
                            u32 artFound, textures;
                            call.get<frontend::ealibrary::shapeFileFind>(
                                    artFound, kArt(app), word(app, u32(gameSettings(app).track) * 4 + 0x559fb0));
                            call.get<shapes::host::artTextures>(textures, artFound, int32_t(shape));
                            item<ImageItem>(app, at).shape = int16_t(textures);
                            kTrackShown.set(app, std::int32_t(gameSettings(app).track));
                        }
                        drawPlain = true;
                    }
                    else if (m.alpha != 0)
                    {
                        int32_t drawX = x;
                        const u32 colour = (u32(wide(m.alpha)) << 24) + 0xffffff;
                        if (kSlideMore(app) == 0)
                        {
                            const int32_t sliding = kSlidingIn(app);
                            if (sliding != 0)
                            {
                                const int32_t d = y - int32_t(word(app, 0x559c94)) + sliding - 0x12c;
                                if (d > 0x64)
                                    drawX = 0x280;
                                else if (d > 0)
                                    drawX += d;
                            }
                            else if (m.slide != 0)
                            {
                                if ((kRenderFlags(app) & 2) != 0)
                                    m.slide = 0;
                                const int16_t slide = int16_t(m.slide - 0x14);
                                m.slide = slide;
                                if (slide < 0)
                                {
                                    m.slide = 0;
                                    drawX += wide(m.slide);
                                }
                                else
                                    drawX += slide < 0x64 ? wide(m.slide) : 0x64;
                            }
                        }
                        call.plain<shapes::host::drawArt>(u32(wide(m.shape)), u32(drawX), u32(y), colour);
                    }
                    else
                    {
                        const u32 text = m.image;
                        u32 dark = 0;
                        if (text != 0)
                        {
                            u32 compared;
                            call.get<crt::strcmp>(compared, text, kThreeButtons);
                            bool bar = compared == 0;
                            if (!bar)
                            {
                                call.get<crt::strcmp>(compared, m.image, kTwoButtons);
                                bar = compared == 0;
                            }
                            if (bar)
                                dark = 0x78ffffff;
                            else
                            {
                                call.get<crt::strcmp>(compared, m.image, kBackground);
                                if (compared == 0)
                                    dark = 0xff787878;
                            }
                        }
                        if (dark != 0)
                        {
                            call.plain<shapes::host::drawArt>(u32(wide(m.shape)), u32(x), u32(y), dark);
                        }
                        else
                        {
                            if (m.framed != 0)
                            {
                                const ShapeSize size = shapeSize(app, wide(m.shape));
                                call.boxed<draw2d::host::drawFieldBox>(u32(x), u32(y), u32(wide(size.width)), u32(wide(size.height)), kFieldColours[0], kFieldColours[1], kFieldColours[2], kFieldColours[3]);
                            }
                            drawPlain = true;
                        }
                    }
                }
            }
        }
    }
    if (drawPlain)
        call.plain<shapes::host::drawShape>(u32(wide(item<ImageItem>(app, at).shape)), u32(x), u32(y));
    if (codelinkIs(kBandEffects))
        call.plain<frontend::menupointer::drawBand>();
    return 0;
}

/* 0x460410's: image `at` laid out: a box of 0x32 by 0x32 at its place. */
void imageLaidOut(App* app, u32 at)
{
    ImageItem& m = item<ImageItem>(app, at);
    m.boxHeight = 0x32;
    m.boxWidth = 0x32;
    m.boxLeft = m.x;
    m.boxTop = m.y;
}

/* 0x460440's: as image `at` is shown, its shape found -- for what its
 * codelink names, the effects started, the track's picture, the map's
 * pictures of the players' cars (mapImage, mapImage2) and a screen's picture
 * from its art file; else by its name, from its art file (fedata's, the
 * game's folder's) where it has one -- and its slide set going. */
int32_t imageShowing(App* app, u32 at)
{
    constexpr Var<int32_t> kTrackShown{0x678870};
    constexpr Var<u32> kArt{0x559228};
    constexpr Var<int32_t> kMapCar{0x6788ec}, kMapCar2{0x6788e8};
    Caller call{app};
    ImageItem& m = item<ImageItem>(app, at);
    const auto codelinkIs = [&](u32 name) { return call.codelinkNamed(item<ImageItem>(app, at).codelink, name); };
    const auto loadArt = [&](u32 file) {
        const std::string path = call.formatted(kTwoStrings, {kGameFolder, file});
        const int32_t shapes = host::shapesLoaded(app, path.c_str());
        kArt.set(app, u32(shapes));
    };
    if (m.codelink != 0)
    {
        u32 shape;
        if (codelinkIs(kMainEffects))
        {
            u32 started;
            call.get<frontend::menustart::startScreenEffects>(started, at, 0);
            return int32_t(started);
        }
        if (codelinkIs(kTextEffects))
            call.plain<frontend::menupointer::startLogoTexture>();
        if (codelinkIs(kTrackImage))
        {
            call.shapeNamed(shape, word(app, u32(gameSettings(app).track) * 4 + 0x559fb0));
            item<ImageItem>(app, at).shape = int16_t(shape);
            kTrackShown.set(app, std::int32_t(gameSettings(app).track));
            return std::int32_t(gameSettings(app).track);
        }
        if (codelinkIs(kMapImage))
        {
            if (gameSettings(app).playMode == 1)
            {
                kMapCar.set(app, int32_t((word(app, 0x678800) << 2) + word(app, 0x678860)));
            }
            else
            {
                kMapCar.set(app, int32_t((word(app, 0x6787f8) << 2) + word(app, 0x678858)));
            }
            const u32 saved = kArt(app);
            loadArt(item<ImageItem>(app, at).file);
            call.shapeNamed(shape, word(app, u32(kMapCar(app)) * 4 + 0x559cbc));
            kArt.set(app, saved);
            item<ImageItem>(app, at).shape = int16_t(shape);
            return int32_t(shape);
        }
        if (codelinkIs(kMapImage2))
        {
            const u32 car = (word(app, 0x678808) << 2) + word(app, 0x678868);
            kMapCar2.set(app, int32_t(car));
            const u32 saved = kArt(app);
            loadArt(item<ImageItem>(app, at).file);
            if (word(app, 0x678808) == word(app, 0x678800) && word(app, 0x678868) == word(app, 0x678860))
            {
                const u32 other = kMapCar2(app) == 0 ? 1 : u32(kMapCar2(app)) - 1;
                call.shapeNamed(shape, word(app, other * 4 + 0x559cbc));
                item<ImageItem>(app, at).shape = int16_t(shape);
                const u32 otherShape = u32(wide(item<ImageItem>(app, at).shape));
                u32 artFound;
                call.get<frontend::ealibrary::shapeFileFind>(
                        artFound, kArt(app), word(app, u32(kMapCar2(app)) * 4 + 0x559cbc));
                call.get<shapes::host::artTextures>(shape, artFound, int32_t(otherShape));
            }
            else
                call.shapeNamed(shape, word(app, u32(kMapCar2(app)) * 4 + 0x559cbc));
            item<ImageItem>(app, at).shape = int16_t(shape);
            kArt.set(app, saved);
            return int32_t(shape);
        }
        if (codelinkIs(kScreenImage))
        {
            const u32 saved = kArt(app);
            loadArt(item<ImageItem>(app, at).file);
            call.shapeNamed(shape, item<ImageItem>(app, at).image);
            kArt.set(app, saved);
            item<ImageItem>(app, at).shape = int16_t(shape);
            return int32_t(shape);
        }
    }
    ImageItem& n = item<ImageItem>(app, at);
    if (n.alpha != 0 && kScreenMode(app) != 9 && n.slide == 0)
        n.slide = int16_t(n.y - 0x46);
    const u32 name = n.image;
    n.unused46 = 0;
    if (name == 0)
        return 0;
    u32 shape = name;
    if (n.file != 0)
    {
        const u32 file = n.file;
        const u32 saved = kArt(app);
        const std::string path = byteAt(app, file) == 1 ? call.formatted(kFedataFile, {file + 1})
                                                        : call.formatted(kTwoStrings, {kGameFolder, file});
        const int32_t shapes = host::shapesLoaded(app, path.c_str());
        kArt.set(app, u32(shapes));
        call.shapeNamed(shape, item<ImageItem>(app, at).image);
        kArt.set(app, saved);
    }
    else
    {
        call.shapeNamed(shape, shape);
    }
    item<ImageItem>(app, at).shape = int16_t(shape);
    return int32_t(shape);
}

namespace
{

/* ---- The pulse ---- */

constexpr Var<int32_t> kPulseStep{0x559fdc}, kPulseNext{0x559fe0};

/* 0x460700's: the pulse stepped on (8 of 0x200) when the clock is past its
 * next, the next 5 on in steps of 5 from it. */
int32_t pulsed(App* app)
{
    const int32_t clock = kClock(app);
    if (clock < kPulseNext(app))
        return clock;
    kPulseStep.set(app, remainderOf(kPulseStep(app) + 8, 0x200));
    const int32_t from = clock - kPulseNext(app);
    kPulseNext.set(app, clock + 5 - remainderOf(from, 5));
    return int32_t(int64_t(from) / 5);
}

/* 0x460770's: `alpha` (of 0xff) pulsing: its share of the pulse's height,
 * white. */
u32 pulseOf(App* app, int32_t alpha)
{
    const int32_t step = kPulseStep(app);
    const int32_t height = step < 0x100 ? step : 0x1ff - step;
    return (u32(int32_t(int64_t(int32_t(u32(alpha) * u32(height))) / 0xff)) << 24) + 0xffffff;
}

/* ---- The button ---- */

constexpr Var<int32_t> kHighlit{0x559c64};
constexpr Var<u32> kQuadTexture{0x749a38};

/* A button's style's word, dword. */
int16_t styleHalf(App* app, u32 style, u32 offset)
{
    return half(app, style + offset);
}

int32_t styleWord(App* app, u32 style, u32 offset)
{
    return int32_t(word(app, style + offset));
}

/* The button's text (the code's buffer, from its zeros): its text, " ..."
 * after it where it opens a menu without a list, or names the controls' or
 * the graphics' screen (and, drawn, its text is not the language's "back"). */
int32_t buttonText(App* app, u32 item_, std::string& text, bool drawn)
{
    ButtonItem& b = item<ButtonItem>(app, item_);
    text.clear();
    if (b.text == 0)
        return 0;
    text = hostText(app, b.text);
    const u32 ellipsis = gameSettings(app).language == 1 ? kEllipsisGerman : kEllipsis;
    if (b.nextMenu != 0 && b.listName == 0)
    {
        text += hostText(app, ellipsis);
        return 0;
    }
    if (b.styleName == 0)
        return 0;
    Caller call{app};
    u32 compared;
    call.get<crt::strcmp>(compared, b.styleName, kControlsScreen);
    if (compared != 0)
    {
        call.get<crt::strcmp>(compared, item<ButtonItem>(app, item_).styleName, kGraphicsScreen);
        if (compared != 0)
            return 0;
    }
    if (drawn)
    {
        u32 backText;
        call.line(backText, 0xc6, item_);
        call.get<crt::strcmp>(compared, item<ButtonItem>(app, item_).text, backText);
        if (compared == 0)
            return 0;
    }
    text += hostText(app, gameSettings(app).language == 1 ? kEllipsisGerman : kEllipsis);
    return 0;
}

}  // namespace

/* 0x4607c0's: button `at` drawn, lit under the pointer: its text placed by
 * its style (0x559fe4, 0x40 bytes each) and alignment, slid in with the
 * screen or by itself; by its style a panel behind it, a title's bar (the
 * race's pause screens' quads, or two shaded lines), its glow and pulse when
 * lit or its shape; a network race's ready button and its marks; the line
 * of its list beside it.  0. */
int32_t buttonDrawn(App* app, u32 at, u32 lit)
{
    std::string text;
    if (demoHides(app))
        return 0;
    demoGreys(app, at);
    ButtonItem& b = item<ButtonItem>(app, at);
    const u32 colour = (b.state & 1) != 0 ? kGrey : lit != 0 ? kYellow : 0xff649dfd;
    const u32 style = u32(wide(b.style)) << 6;
    int16_t x = int16_t(b.x + styleHalf(app, style, 0x559fe8));
    const int16_t y = int16_t(b.y + styleHalf(app, style, 0x559fec));
    Caller call{app};
    call.plain<text::selectFontOf>(kMenuFont);
    buttonText(app, at, text, true);
    int32_t width;
    u32 measured;
    if (b.style == 3 && kOverRace(app) != 0)
    {
        call.plain<text::keepTextScaleOf>();
        call.dimmedBy(0x3f19999a);
        call.textWidth(measured, text, kMenuFont);
        width = int32_t(measured);
        call.plain<text::restoreTextScaleOf>();
    }
    else
    {
        call.textWidth(measured, text, kMenuFont);
        width = int32_t(measured);
    }
    if (b.style != 0xf)
    {
        if (b.align == 1)
            x = int16_t(x - int16_t(width));
        else if (b.align == 2)
            x = int16_t(wide(x) - halved(width));
    }
    if (lit != 0)
    {
        kHighlit.set(app, 0);
        if (dialogs::dialogShownOf(app) == 0 && (b.style == 1 || (b.style == 2 && b.nextMenu != 0)))
            kHighlit.set(app, 1);
    }
    const uint16_t kind = uint16_t(b.style);
    if (kind == 0 || kind == 0xf)
    {
        if (kOverRace(app) == 0)
            call.plain<draw2d::host::panel>(u32(wide(x) - 1), u32(wide(y)), u32(width + 2), kMenuFont);
    }
    else if (kind == 1 || kind == 2)
    {
        const int32_t sliding = kSlidingIn(app);
        if (sliding != 0)
        {
            const int32_t d = wide(b.y) - int32_t(word(app, 0x559c94)) + sliding - 0x12c;
            if (d > 0x64)
                x = 0x280;
            else if (d > 0)
                x = int16_t(x + int16_t(d));
        }
        else if (b.slide > 0)
        {
            const int16_t slide = b.slide;
            int32_t by;
            if ((kRenderFlags(app) & 2) != 0 || slide <= 0x14)
            {
                b.slide = 0;
                by = wide(b.slide);
            }
            else
            {
                const int16_t less = int16_t(slide - 0x14);
                b.slide = less;
                by = less < 0x64 ? wide(b.slide) : 0x64;
            }
            x = int16_t(wide(x) + by);
        }
    }
    else if (kind == 3)
    {
        if (kOverRace(app) != 0)
        {
            if (dialogs::dialogShownOf(app) == 0)
            {
                // The title's bar on the race's pause screens: three quads of
                // the menus' art, its ends and its middle.
                const int32_t left = wide(x) - 5, top = wide(y) - 1;
                const int32_t a = chopped<int32_t>(fp::add(Float(y), Float(floatAt(app, 0x53a9d8))));
                // The port's: what stands out past the text keeps its shape; the text and the box pressed stay.
                const draw2d::ArtShape shape{float(wide(x)), float(wide(x) + width), float(top + a) * 0.5f,
                                             draw2d::pauseArtScale(app)};
                const int32_t c0 = chopped<int32_t>(fp::add(Float(left), Float(floatAt(app, 0x53a9d4))));
                call.plain<draw2d::host::texturedQuad>(
                        draw2d::ArtQuad{{c0, left, left, c0},
                                        {top, top, a, a},
                                        {0x3f6a0000, 0x3f740000, 0x3f740000, 0x3f6a0000},
                                        {0x3f6a0000, 0x3f6a0000, 0x3f7f8000, 0x3f7f8000},
                                        kQuadTexture(app),
                                        0xffffffff,
                                        shape});
                const int32_t right = width + 0xa + left;
                const float topF = float(Float(top));
                const float edge = float(fp::add(Float(topF), Float(floatAt(app, 0x53a9dc))));
                const int32_t c = chopped<int32_t>(Float(edge));
                call.plain<draw2d::host::texturedQuad>(
                        draw2d::ArtQuad{{left, right, right, left},
                                        {top, top, c, c},
                                        {0x3f7f0000, 0x3f7f0000, 0x3f7f0000, 0x3f7f0000},
                                        {0x3f6a0000, 0x3f6a0000, 0x3f800000, 0x3f800000},
                                        kQuadTexture(app),
                                        0xffffffff,
                                        shape});
                const int32_t d = chopped<int32_t>(fp::add(Float(right), Float(floatAt(app, 0x53a9e0))));
                call.plain<draw2d::host::texturedQuad>(
                        draw2d::ArtQuad{{right, d, d, right},
                                        {top, top, c, c},
                                        {0x3f740000, 0x3f7e0000, 0x3f7e0000, 0x3f740000},
                                        {0x3f6a0000, 0x3f6a0000, 0x3f800000, 0x3f800000},
                                        kQuadTexture(app),
                                        0xffffffff,
                                        shape});
            }
        }
        else
        {
            const u32 shade = lit != 0 ? 0xffd84b : 0x727eb3, dark = shade - 0x1000000;
            const int32_t left = wide(x) + 0xe;
            call.boxed<draw2d::host::shadedBox>(u32(left), u32(wide(y)), u32(wide(b.boxWidth) - 5), 1, dark, shade, shade, dark);
            call.boxed<draw2d::host::shadedBox>(u32(left), u32(wide(y) + 0xf), u32(wide(item<ButtonItem>(app, at).boxWidth)), 1, dark, shade, shade, dark);
        }
    }
    ButtonItem& c = item<ButtonItem>(app, at);
    const u32 s = u32(wide(c.style)) << 6;
    if (lit != 0)
    {
        if (kOverRace(app) == 0)
        {
            const u32 glow = word(app, s + 0x559ff8);
            if (c.glow != 0)
            {
                if (glow == 0xff)
                {
                    call.plain<shapes::host::drawShape>(u32(wide(c.glow)), u32(wide(x)), u32(wide(y)));
                }
                else
                    call.plain<shapes::host::drawArt>(u32(wide(c.glow)), u32(wide(x)), u32(wide(y)), (glow << 16) - 0x1000000 + (glow << 8) + glow);
            }
            if (item<ButtonItem>(app, at).pulse != 0 && kSlidingIn(app) == 0)
            {
                if (dialogs::dialogShownOf(app) == 0 && (kRenderFlags(app) & 2) == 0)
                {
                    const u32 pulse = pulseOf(app, int32_t(glow));
                    pulsed(app);
                    const u32 s2 = u32(wide(item<ButtonItem>(app, at).style)) << 6;
                    call.plain<shapes::host::drawArt>(u32(wide(item<ButtonItem>(app, at).pulse)), u32(wide(x) + styleWord(app, s2, 0x55a000)), u32(wide(y) + styleWord(app, s2, 0x55a004)), pulse);
                }
            }
        }
    }
    else
    {
        int32_t left = wide(x);
        const u32 name = word(app, s + 0x559ff0);
        if (name != 0)
        {
            u32 compared;
            call.get<crt::strcmp>(compared, name, kSmallBack);
            if (compared == 0)
                left -= 5;
        }
        // The port's labels (menu_data.cpp's key names) see-through, as the plates they stand for were
        // (their files' fadelevel=95): not a button that can be pressed.
        if (kOverRace(app) == 0 && item<ButtonItem>(app, at).shape != 0)
        {
            if ((item<ButtonItem>(app, at).flags & menu::kNotChosen) != 0)
                call.plain<shapes::host::drawArt>(u32(wide(item<ButtonItem>(app, at).shape)), u32(left), u32(wide(y)),
                                                  (kLabelAlpha << 24) + 0xffffff);
            else
                call.plain<shapes::host::drawShape>(u32(wide(item<ButtonItem>(app, at).shape)), u32(left), u32(wide(y)));
        }
    }
    // A network race's start: the host's when every machine is ready, the
    // others' ready or not with their marks.
    if (call.codelinkNamed(item<ButtonItem>(app, at).codelink, kRaceNow) && kNetworkRace(app) != 0)
    {
        if (kOverRace(app) != 0)
            return 0;
        const u32 s3 = u32(wide(item<ButtonItem>(app, at).style)) << 6;
        const int32_t tx = wide(x) + styleWord(app, s3, 0x55a008), ty = wide(y) + styleWord(app, s3, 0x55a00c);
        const u32 align = word(app, s3 + 0x55a010);
        if (kNetworkHost(app) != 0)
        {
            bool ready = false;
            bool ask = true;
            if (word(app, 0x662968) != 0)
            {
                u32 again;
                call.get<frontend::menuscreens::postgameRaceAgain>(again);
                ask = again != 0;
            }
            if (ask)
            {
                u32 allReady;
                call.get<frontend::glue::allPlayersReady>(allReady);
                ready = allReady != 0;
            }
            if (ready)
                item<ButtonItem>(app, at).state &= 0xfe;
            else
                item<ButtonItem>(app, at).state |= 1;
            u32 lineText;
            call.line(lineText, 0x1bb, u32(tx));
            call.textDrawn(lineText, u32(tx), u32(ty), kMenuFont, align, colour);
            return 0;
        }
        u32 lineText;
        call.line(lineText, 0x26, u32(tx));
        call.textDrawn(lineText, u32(tx), u32(ty), kMenuFont, align, colour);
        readyMarks(app, wide(x) + 8, wide(y) + 8);
        return 0;
    }
    ButtonItem& d = item<ButtonItem>(app, at);
    if (d.text != 0)
    {
        if (kOverRace(app) != 0 && d.style == 3)
        {
            if (dialogs::dialogShownOf(app) == 0)
            {
                call.plain<text::keepTextScaleOf>();
                call.dimmedBy(0x3f19999a);
                // The port's: in the middle of its bar (drawn above, y - 1 to y + [0x53a9d8]) on a narrow screen.
                const int32_t barBottom = chopped<int32_t>(fp::add(Float(wide(y)), Float(floatAt(app, 0x53a9d8))));
                text::host::textCentredIn(wide(y) - 1, barBottom - (wide(y) - 1));
                call.textDrawn(text, u32(wide(x)), u32(wide(y)), kMenuFont, 0, colour);
                text::host::textCentredIn(0, 0);
                call.plain<text::restoreTextScaleOf>();
            }
        }
        else
        {
            const bool hidden = kOverRace(app) != 0 && dialogs::dialogShownOf(app) != 0;
            if (!hidden)
            {
                const u32 s4 = u32(wide(item<ButtonItem>(app, at).style)) << 6;
                // The port's: over a race, in the middle of the button on a narrow screen.
                if (kOverRace(app) != 0)
                    text::host::textCentredIn(wide(item<ButtonItem>(app, at).boxTop),
                                              wide(item<ButtonItem>(app, at).boxHeight));
                call.textDrawn(text, u32(wide(x) + styleWord(app, s4, 0x55a008)), u32(wide(y) + styleWord(app, s4, 0x55a00c)), kMenuFont, word(app, s4 + 0x55a010), colour);
                text::host::textCentredIn(0, 0);
            }
        }
    }
    // A list's button: its line beside it.
    if (item<ButtonItem>(app, at).style != 0xf)
        return 0;
    if (kOverRace(app) != 0 && dialogs::dialogShownOf(app) != 0)
        return 0;
    ButtonItem& e = item<ButtonItem>(app, at);
    const u32 list = e.listName;
    if (list == 0 || byteAt(app, list) == 0)
        return 0;
    const int32_t gap = e.listGap > 0 ? wide(e.listGap) : 0x32;
    int32_t lx, ly;
    const uint8_t where = uint8_t(e.listAlign);
    if (where == 1)
        lx = wide(x) + gap, ly = wide(y);
    else if (where == 2)
        lx = wide(e.listX), ly = wide(e.listY);
    else
        lx = wide(x) - gap, ly = wide(y);
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, list, chosenAt);
    if (lines == 0)
        return 0;
    const u32 chosen = placeAt<u32>(app, chosenAt);
    u32 line;
    call.line(line, u32(wide(half(app, u32(lines) + chosen * 2))), chosen);
    if (line == 0)
        return 0;
    bool copied = false;
    if (kOverRace(app) != 0)
    {
        // The screen's rectangle read (0x4beb20), its right (the third of four) the one looked at.
        u32 left = 0, top = 0, right = 0, bottom = 0;
        frontend::pause::readRectTo(app, 0x7cdac0, left, top, right, bottom);
        if (int32_t(right) < 0x280)
        {
            const u32 n = length(app, line);
            if (n >= 0x19)
            {
                // strncpy of 0x19 into the buffer, unended: what the buffer held past them (the button's text,
                // then its zeros) runs on after them; then " ...".
                const std::string held = text.size() > 0x19 ? text.substr(0x19) : std::string();
                text = std::string(hostText(app, line), 0x19) + held + hostText(app, kEllipsis);
                copied = true;
            }
        }
    }
    if (!copied)
        text = hostText(app, line);
    call.textDrawn(text, u32(lx), u32(ly), kMenuFont, 0, colour);
    return 0;
}

/* 0x461270's: key `key` on button `at`.  With a list (+0x58), Enter steps
 * its line to the next that may be chosen, round to the first (none other:
 * it stays), a list's button laid out again and its handler told: 2 or its
 * answer.  Without, Enter calls its handler -- its answer -- or on racenow
 * starts the race (6), over a network this machine ready or not (the host
 * once every machine is), 0; on exitprogram 10; with a menu to open 5; else
 * 3.  Other keys 0. */
int32_t buttonKeyed(App* app, u32 at, u32 key)
{
    Caller call{app};
    ButtonItem& b = item<ButtonItem>(app, at);
    const u32 list = b.listName;
    if (list == 0)
    {
        if (uint16_t(key) != 0xd)
            return 0;
        if (b.onClick != 0)
        {
            return int32_t(buttonHandled(call, b.onClick, at));
        }
        if (call.codelinkNamed(b.codelink, kRaceNow))
        {
            if (kNetworkRace(app) == 0)
                return 6;
            if (kNetworkHost(app) != 0)
            {
                u32 allReady;
                call.get<frontend::glue::allPlayersReady>(allReady);
                if (allReady != 0)
                    gameSettings(app).networkLobby = 1;
                return 0;
            }
            gameSettings(app).networkLobby = gameSettings(app).networkLobby == 0 ? 1 : 0;
            return 0;
        }
        if (call.codelinkNamed(item<ButtonItem>(app, at).codelink, kExitProgram))
            return 0xa;
        return item<ButtonItem>(app, at).nextMenu != 0 ? 5 : 3;
    }
    // Where the list keeps its line chosen; a list the screens' table has
    // not got (0 lines) leaves it unwritten, and has none to step.
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, list, chosenAt);
    const int32_t allowed = allowedOf(app, item<ButtonItem>(app, at).listName);
    if (uint16_t(key) != 0xd || lines == 0)
        return 0;
    const u32 chosen = chosenAt;
    const u32 start = placeAt<u32>(app, chosen);
    for (;;)
    {
        placeAt<u32>(app, chosen) = placeAt<u32>(app, chosen) + 1;
        if (half(app, u32(lines) + placeAt<u32>(app, chosen) * 2) == 0)
            placeAt<u32>(app, chosen) = 0;
        if (allowed == 0 || half(app, u32(allowed) + placeAt<u32>(app, chosen) * 2) != 0 || start == placeAt<u32>(app, chosen))
            break;
    }
    if (item<ButtonItem>(app, at).style != 0xf)
        return 2;
    menuItemLaidOut(app, at);
    const u32 handler = item<ButtonItem>(app, at).onClick;
    if (handler == 0)
        return 2;
    return int32_t(buttonHandled(call, handler, at));
}

/* 0x4613e0's: menu item `at` laid out -- a button's box: its place and size
 * from its style's and its own, and from its text (with " ..." where it opens
 * a menu without a list, or names the controls' or the graphics' screen)
 * measured in the menus' font, a line of the fonts high on the race's pause
 * screens; a title (3) there in their scale 0.6 with a margin, a list's
 * button (0xf) as wide as its list's line.  Then placed by its alignment.  No
 * caller reads its result: its result is not the game's. */
int32_t menuItemLaidOut(App* app, u32 at)
{
    // Its text, measured.
    std::string text;
    u32 chosenAt = 0, lineWidth = 0;
    ButtonItem& b = item<ButtonItem>(app, at);
    const u32 s = u32(wide(b.style)) << 6;
    b.boxLeft = int16_t(styleHalf(app, s, 0x559fe8) + styleHalf(app, s, 0x55a014) + b.x);
    b.boxTop = int16_t(styleHalf(app, s, 0x559fec) + styleHalf(app, s, 0x55a018) + b.y);
    b.boxWidth = styleHalf(app, s, 0x55a01c);
    b.boxHeight = styleHalf(app, s, 0x55a020);
    buttonText(app, at, text, false);
    Caller call{app};
    // A line of the fonts' text's height on the 3D card: an 'A''s height and
    // its drop each times [0x53a9f4] over the screen's height, whole pixels.
    const auto lineHeight = [&]() {
        u32 glyphHeight, glyphDrop;
        call.get<text::characterHeight>(glyphHeight, 0x41u);
        const Float scale = Float(doubleAt(app, 0x53a9f4));
        const Float screen = Float(int32_t(word(app, 0x7cdacc)));
        const double height = double(fp::div(fp::mul(Float(int32_t(glyphHeight)), scale), screen));
        call.get<text::characterDrop>(glyphDrop, 0x41u);
        const Float drop = fp::div(fp::mul(Float(int32_t(glyphDrop)), scale), screen);
        item<ButtonItem>(app, at).boxHeight = int16_t(chopped<int32_t>(fp::add(drop, Float(height))));
    };
    const uint16_t kind = uint16_t(b.style);
    if (kind == 3)
    {
        if (kOverRace(app) != 0)
        {
            call.plain<text::keepTextScaleOf>();
            call.dimmedBy(0x3f19999a);
            ButtonItem& t = item<ButtonItem>(app, at);
            t.boxTop = int16_t(t.boxTop - 1);
            u32 measured;
            call.textWidth(measured, text, kMenuFont);
            item<ButtonItem>(app, at).boxHeight = 0x16;
            item<ButtonItem>(app, at).boxWidth =
                int16_t(chopped<int32_t>(fp::add(Float(int32_t(measured) + 0xa), Float(floatAt(app, 0x53a9f0)))));
            call.plain<text::restoreTextScaleOf>();
        }
    }
    else if (kind <= 2 || kind == 0xf)
    {
        if (kind == 0)
        {
            u32 measured;
            call.textWidth(measured, text, kMenuFont);
            item<ButtonItem>(app, at).boxWidth = int16_t(measured);
        }
        if (kOverRace(app) != 0)
            lineHeight();
    }
    ButtonItem& p = item<ButtonItem>(app, at);
    if (p.style == 0xf)
    {
        const int32_t left = wide(p.boxWidth);
        const u32 list = p.listName;
        if (list == 0 || byteAt(app, list) == 0)
            return 0;
        const int32_t lines = linesOf(app, list, chosenAt);
        if (lines != 0)
        {
            const u32 chosen = placeAt<u32>(app, chosenAt);
            u32 lineText;
            call.line(lineText, u32(wide(half(app, u32(lines) + chosen * 2))), chosen);
            if (lineText != 0)
            {
                call.textWidth(lineWidth, lineText, kMenuFont);
            }
        }
        ButtonItem& q = item<ButtonItem>(app, at);
        const int32_t gap = q.listGap > 0 ? wide(q.listGap) : 0x32;
        const uint8_t where = uint8_t(q.listAlign);
        if (where == 1)
            q.boxWidth = int16_t(int32_t(lineWidth) + gap);
        else if (where != 2)
        {
            q.boxLeft = int16_t(q.x - int16_t(gap));
            q.boxWidth = int16_t(gap + left);
        }
        return 0;
    }
    if (p.align == 1)
    {
        if (p.style != 3 || kOverRace(app) == 0)
        {
            p.boxLeft = int16_t(p.boxLeft - p.boxWidth);
            return 0;
        }
        p.boxLeft = int16_t(chopped<int32_t>(fp::add(Float(wide(p.boxLeft) - wide(p.boxWidth) + 5), Float(floatAt(app, 0x53a9fc)))));
        return 0;
    }
    if (p.align == 2)
    {
        p.boxLeft = int16_t(wide(p.boxLeft) - halved(wide(p.boxWidth)));
        return 0;
    }
    if (p.style != 3 || kOverRace(app) == 0)
        return 0;
    p.boxLeft = int16_t(chopped<int32_t>(fp::add(Float(wide(p.boxLeft) - 5), Float(floatAt(app, 0x53aa00)))));
    return 0;
}

/* 0x461900's: as button `at` is shown: its style found by name (0 if none),
 * its style's shapes (the art's; none over a race, the pulse none on a card
 * with alpha), placed by the race's table in the styles 1 and 2 and slid in
 * from below, greyed where only the host may press it. */
int32_t buttonShowing(App* app, u32 at)
{
    Caller call{app};
    ButtonItem& b = item<ButtonItem>(app, at);
    hiddenWithoutList(app, at, b.listName); /* port */
    if (b.styleName == 0)
        b.style = 0;
    else
    {
        int32_t i = 0;
        for (;; ++i)
        {
            const u32 name = word(app, (u32(i) << 6) + kStyles);
            if (name == 0)
                break;
            u32 compared;
            call.get<crt::strcmp>(compared, name, item<ButtonItem>(app, at).styleName);
            if (compared == 0)
            {
                item<ButtonItem>(app, at).style = int16_t(i);
                break;
            }
        }
        if (word(app, (u32(i) << 6) + kStyles) == 0)
            item<ButtonItem>(app, at).style = 0;
    }
    // The style's shapes by name: its shape, its glow, its pulse (none on a
    // card with alpha), none over a race.
    const u32 shapeNames[] = {0x559ff0, 0x559ff4, 0x559ffc};
    for (int i = 0; i < 3; ++i)
    {
        const u32 name = word(app, (u32(wide(item<ButtonItem>(app, at).style)) << 6) + shapeNames[i]);
        int16_t shape = 0;
        if (name != 0 && kOverRace(app) == 0 && (i < 2 || (kRenderFlags(app) & 2) == 0))
        {
            u32 named;
            call.shapeNamed(named, name);
            shape = int16_t(named);
        }
        ButtonItem& s = item<ButtonItem>(app, at);
        (i == 0 ? s.shape : i == 1 ? s.glow : s.pulse) = shape;
    }
    ButtonItem& c = item<ButtonItem>(app, at);
    if (c.style == 1 || c.style == 2)
    {
        c.x = kPlaceX(app, wide(c.place));
        const int16_t y = kPlaceY(app, wide(c.place));
        c.y = y;
        if (kScreenMode(app) != 9 && c.slide == 0)
            c.slide = int16_t(y - 0x46);
    }
    // The port's: a button named "label" (menu_data.cpp's key names) is drawn and slides in as the others,
    // but the pointer and the keys pass it by, as they pass the images and texts.
    if (c.codelink != 0 && menus::host::codelinkNames(app, hostText(app, c.codelink), "label"))
        c.flags = uint8_t(c.flags | menu::kNotChosen);
    const u32 codelink = item<ButtonItem>(app, at).codelink;
    if (codelink == 0 || kNetworkRace(app) == 0 || kNetworkHost(app) != 0)
        return int32_t(codelink);
    const bool hostOnly = call.codelinkNamed(codelink, kHostOnly);
    if (hostOnly)
        item<ButtonItem>(app, at).state |= 1;
    return hostOnly ? 1 : 0;
}

namespace
{

/* ---- The cascade ---- */

/* 0x461a70's: a closed cascade's box: 0x1e by 0x1b, a little left of it. */
void cascadeClosedBox(App* app, u32 at)
{
    Item& c = item<Item>(app, at);
    c.boxHeight = 0x1b;
    c.boxWidth = 0x1e;
    c.boxLeft = int16_t(c.x - 0xa);
    c.boxTop = c.y;
}

/* 0x461aa0's: the line of cascade `at` chosen ([chosenAt]) of its `lines`
 * into `out`: its text -- and an opponents' or a car's class, (A) to (C);
 * the tracks' its laps ("%s (%d %s)"). */
void cascadeLine(App* app, u32 at, std::string& out, u32 lines, u32 chosenAt)
{
    Caller call{app};
    const auto lineText = [&](u32& text, u32 name) {
        call.line(text, u32(wide(half(app, placeAt<u32>(app, chosenAt) * 2 + lines))), name);
    };
    u32 text;
    lineText(text, lines);
    out = call.formatted(kPercentS, {text});
    u32 compared;
    const auto stricmp = [&](u32 name) {
        call.get<crt::stricmp>(compared, item<CascadeItem>(app, at).listName, name);
    };
    if (std::int32_t(gameSettings(app).playMode) <= 1)
    {
        u32 kindOf = 0;
        bool known = false;
        stricmp(kOpponentCars);
        if (compared == 0)
        {
            const int32_t car = int32_t(placeAt<u32>(app, chosenAt));
            if (car >= 4)
            {
                call.get<load::classOfCar>(kindOf, u32(car - 4));
                known = true;
            }
        }
        else
        {
            stricmp(kSecondCar);
            u32 player = 0;
            bool asked = false;
            if (compared == 0)
                player = gameSettings(app).players[1].car, asked = true;
            else
            {
                stricmp(kCars);
                if (compared == 0)
                    player = gameSettings(app).players[0].car, asked = true;
            }
            if (asked)
            {
                u32 police;
                call.get<load::policeFlag>(police, player);
                if (police == 0)
                {
                    call.get<load::classOfCar>(kindOf, player);
                    known = true;
                }
            }
        }
        if (known && kindOf <= 2)
            out += hostText(app, kindOf == 0 ? kClassA : kindOf == 1 ? kClassB : kClassC);
    }
    stricmp(kTracks);
    if (compared != 0)
        return;
    const u32 laps = gameSettings(app).laps;
    u32 lapsText, trackText;
    call.line(lapsText, 5, kTracks);
    if (gameSettings(app).raceType == 2 && gameSettings(app).seriesVariant == 1)
    {
        call.line(trackText, 0xac, kTracks);
    }
    else
        lineText(trackText, kTracks);
    out = call.formatted(kCountedText, {trackText, laps, lapsText});
}

/* An open list's box as wide as its widest line in the menus' font, 0x28 at
 * least. */
int32_t widestLine(App* app, u32 item_, u32 lines)
{
    Caller call{app};
    item<Item>(app, item_).boxWidth = 0x28;
    for (u32 i = 0;; ++i)
    {
        const int16_t line = half(app, lines + i * 2);
        if (line == 0)
            break;
        u32 text, width;
        call.line(text, u32(wide(line)), kMenuFont);
        call.textWidth(width, text, kMenuFont);
        if (int32_t(width) > wide(item<Item>(app, item_).boxWidth))
            item<Item>(app, item_).boxWidth = int16_t(width);
    }
    return 0;
}

/* The tracks' marks beside a line of the tracks' lists (a race of three
 * players' choices, 0x6fd2b0 and 0x6fd2b2 a bit a line): their shapes
 * `first`, `second` (the list's marks). */
int32_t trackMarks(App* app, int32_t line, int32_t left, int32_t top, int16_t first, int16_t second)
{
    Caller call{app};
    const int32_t bit = 1 << (line & 31);
    if ((wide(gameSettings(app).duelsLost) & bit) != 0)
        call.plain<shapes::host::drawShape>(u32(wide(first)), u32(left - 0x21), u32(top + 2));
    if ((wide(gameSettings(app).duelsWon) & bit) != 0)
        call.plain<shapes::host::drawShape>(u32(wide(second)), u32(left - 0x11), u32(top + 2));
    return 0;
}

/* ---- A finger's scroll of a list (the port's) ---- */

/* The list a finger scrolls (an open cascade's or drop list's, or a select list's item), the lines it is to move by as it is
 * next drawn (later lines shown for more than 0), and whether the scroll has ended: the list went as far as it
 * goes, or is no longer up. */
u32 s_scrolled = 0;
int32_t s_scrollLines = 0;
bool s_scrollEnded = false;

/* The lines the list `at` moves by now, taken. */
int32_t scrollTaken(u32 at)
{
    if (at != s_scrolled || s_scrollLines == 0)
        return 0;
    const int32_t lines = s_scrollLines;
    s_scrollLines = 0;
    return lines;
}

/* The list `at` is shown anew or is no longer up: a scroll waiting for it is dropped, and has ended. */
void scrollForgotten(u32 at)
{
    if (at != s_scrolled)
        return;
    s_scrollLines = 0;
    s_scrollEnded = true;
}

/* A closed drop list a finger's swipe steps (carouselList's), and by how many lines: on for more than 0. */
u32 s_stepped = 0;
int32_t s_steps = 0;

/* The steps the drop list `at` takes now, taken. */
int32_t stepsTaken(u32 at)
{
    if (at != s_stepped || s_steps == 0)
        return 0;
    const int32_t steps = s_steps;
    s_steps = 0;
    return steps;
}

/* The first line shown of a list showing `shown` of its `count`, `first` moved by `by`: kept from 0 to the
 * first that still fills the list; where it is kept short, the scroll has ended. */
int32_t scrolledFirst(int32_t first, int32_t by, int32_t shown, int32_t count)
{
    const int32_t most = count > shown ? count - shown : 0;
    int32_t to = first + by;
    if (to < 0 || to > most)
    {
        s_scrollEnded = true;
        to = to < 0 ? 0 : most;
    }
    return to;
}

/* The lines of an open list's box (a cascade's or a drop list's: its
 * chosen, first, last and shown) followed by the pointer: off its top or
 * bottom (or the box), the lines scrolled a line every 16 ticks (`scrolled`:
 * 0x55a424, 0x55a434; not for a finger), the menus' click when they move; over a line, that
 * line chosen when the pointer is in the box.  Then the chosen kept among
 * those shown. */
template <class T>
int32_t followPointer(App* app, u32 item_, int32_t count, u32 scrolled)
{
    Caller call{app};
    T& w = item<T>(app, item_);
    u32 pointed;
    call.get<frontend::menupointer::pointerListLine>(pointed, int32_t(u32(wide(w.boxTop))), 0x10);
    const int32_t line = int32_t(pointed);
    if (line < 0 || line >= wide(w.shown))
    {
        // The port's: a finger has no resting place off the lines -- it is there only on its way to a tap that
        // closes the list, and it slides the lines itself -- so only the mouse scrolls them from there.
        const int32_t clock = kClock(app);
        if (!fingerDrivesPointer() && int32_t(word(app, scrolled)) + 0x10 < clock)
        {
            setWord(app, scrolled, u32(clock));
            const int32_t was = wide(w.first);
            const int32_t most = count - 1;
            if (line < 0)
            {
                int32_t first = was - 1;
                first = first < 0 ? 0 : first > most ? most : first;
                w.first = int16_t(first);
                w.last = int16_t(first + int16_t(w.shown - 1));
            }
            else if (wide(w.shown) <= line)
            {
                int32_t last = wide(w.last) + 1;
                last = last < 0 ? 0 : last > most ? most : last;
                w.last = int16_t(last);
                w.first = int16_t(last - int16_t(w.shown - 1));
            }
            if (wide(w.first) != was)
                call.effect(0, 0x7f);
        }
    }
    else
    {
        u32 inBox;
        call.get<frontend::glue::pointerInBoxOf>(inBox, w.boxTop, w.boxLeft, w.boxWidth, w.boxHeight);
        if (inBox != 0 && line + wide(w.first) != wide(w.chosen))
        {
            const int16_t chosen = int16_t(line + w.first);
            w.chosen = chosen;
            int32_t to = 0;
            if (chosen >= 0)
            {
                to = count - 1;
                if (wide(w.chosen) <= to)
                    to = wide(w.chosen);
            }
            w.chosen = int16_t(to);
        }
    }
    if (wide(w.first) > wide(w.chosen))
        w.chosen = w.first;
    if (wide(w.last) < wide(w.chosen))
        w.chosen = w.last;
    return 0;
}

}  // namespace

/* 0x461d00's: cascade `at` drawn, lit under the pointer (`lit`).  Open: its
 * box, its lines from the first shown -- may be chosen or greyed, in their
 * colours, the chosen yellow, the tracks' marks -- the arrows to scroll, its
 * picture and its title.  Closed and lit: its picture, its line chosen
 * beside it; not lit: closed for good, laid out, its line (not while the
 * screens slide in, unless "donthide").  0. */
int32_t cascadeDrawn(App* app, u32 at, u32 lit)
{
    if (demoHides(app))
        return 0;
    Caller call{app};
    u32 compared;
    call.get<crt::stricmp>(compared, item<CascadeItem>(app, at).listName, kTracks);
    const int32_t gap = compared == 0 && gameSettings(app).raceType == 3 ? 0x23 : 0xf;
    const int32_t allowed = allowedOf(app, item<CascadeItem>(app, at).listName);
    const int32_t colours = coloursOf(app, item<CascadeItem>(app, at).listName);
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, item<CascadeItem>(app, at).listName, chosenAt);
    if (lines == 0)
        return 0;
    CascadeItem& c = item<CascadeItem>(app, at);
    if (c.open != 0)
        c.flags |= 4;
    else
        c.flags &= 0xfb;
    const int32_t count = lengthOf(app, item<CascadeItem>(app, at).listName);
    {
        CascadeItem& d = item<CascadeItem>(app, at);
        d.shown = int16_t(count < wide(d.most) ? count : wide(d.most));
    }
    demoGreys(app, at);
    if (lit == 0)
    {
        CascadeItem& d = item<CascadeItem>(app, at);
        if (d.noTitle != 0)
            return 0;
        scrollForgotten(at);
        d.open = 0;
        d.flags &= 0xfb;
        cascadeClosedBox(app, at);
        demoGreys(app, at);
        u32 colour = (item<CascadeItem>(app, at).state & 1) != 0 ? kGrey : kYellow;
        u32 keyed;
        call.get<loop::keysTaken>(keyed);
        if (keyed != 0)
            colour = kDark;
        if (kSlidingIn(app) != 0 && !call.codelinkNamed(item<CascadeItem>(app, at).codelink, kDontHide))
            return 0;
        std::string out;
        cascadeLine(app, at, out, u32(lines), chosenAt);
        CascadeItem& e = item<CascadeItem>(app, at);
        call.textDrawn(out, u32(wide(e.x) + 0x19), u32(wide(e.y)), kMenuFont, 0, colour);
        return 0;
    }
    CascadeItem& d = item<CascadeItem>(app, at);
    if (d.open == 0)
    {
        scrollForgotten(at);
        const int16_t x = d.x, y = d.y;
        if ((d.state & 1) == 0)
            call.plain<shapes::host::drawShape>(u32(wide(d.shapes[0])), u32(wide(x)), u32(wide(y) + 0xc));
        CascadeItem& e = item<CascadeItem>(app, at);
        if (e.noTitle != 0)
            return 0;
        const u32 colour = (e.state & 1) != 0 ? kDark : kYellow;
        if (kSlidingIn(app) != 0)
            return 0;
        std::string out;
        cascadeLine(app, at, out, u32(lines), chosenAt);
        call.textDrawn(out, u32(wide(x) + 0x19), u32(wide(y)), kMenuFont, 0, colour);
        return 0;
    }
    // The port's: a finger's scroll moves its lines shown, as its arrows do.
    if (const int32_t by = scrollTaken(at); by != 0)
    {
        CascadeItem& s = item<CascadeItem>(app, at);
        const int32_t first = scrolledFirst(wide(s.first), by, wide(s.shown), count);
        s.first = int16_t(first);
        s.last = int16_t(first + wide(s.shown) - 1);
    }
    followPointer<CascadeItem>(app, at, count, 0x55a424);
    {
        CascadeItem& e = item<CascadeItem>(app, at);
        call.boxed<draw2d::host::drawFieldBox>(u32(wide(e.boxLeft)), u32(wide(e.boxTop)), u32(wide(e.boxWidth)), u32(wide(e.boxHeight)), kFieldColours[0], kFieldColours[1], kFieldColours[2], kFieldColours[3]);
    }
    int16_t top = item<CascadeItem>(app, at).boxTop;
    for (int32_t i = wide(item<CascadeItem>(app, at).first);; ++i, top = int16_t(top + 0x10))
    {
        const u32 lineAt = u32(lines) + u32(i) * 2;
        if (half(app, lineAt) == 0 || wide(item<CascadeItem>(app, at).last) < i)
            break;
        u32 text;
        call.line(text, u32(wide(half(app, lineAt))), u32(i) * 2);
        u32 colour = kBlue;
        int32_t may = 1;
        if (allowed != 0)
            may = wide(half(app, u32(allowed) + u32(i) * 2));
        if (colours != 0)
            colour = word(app, u32(i) * 4 + u32(colours));
        call.get<crt::stricmp>(compared, item<CascadeItem>(app, at).listName, kTracks);
        const int32_t left = wide(item<CascadeItem>(app, at).boxLeft) + gap;
        if (compared == 0 && gameSettings(app).raceType == 3)
            trackMarks(app, i, left, wide(top), item<CascadeItem>(app, at).marks[0],
                           item<CascadeItem>(app, at).marks[1]);
        const u32 shade = wide(item<CascadeItem>(app, at).chosen) == i && may != 0 ? kYellow : may != 0 ? colour : kGrey;
        call.textDrawn(text, u32(wide(item<CascadeItem>(app, at).boxLeft) + gap), u32(wide(top)), kMenuFont, 0, shade);
    }
    CascadeItem& e = item<CascadeItem>(app, at);
    u32 pointed;
    call.get<frontend::menupointer::pointerListLine>(pointed, int32_t(u32(wide(e.boxTop))), 0x10);
    const int32_t line = int32_t(pointed);
    CascadeItem& g = item<CascadeItem>(app, at);
    if (g.first != 0)
        call.plain<shapes::host::drawShape>(u32(wide(line < 0 ? g.shapes[4] : g.shapes[2])), u32(wide(g.boxLeft) + 1), u32(wide(g.boxTop) + 2));
    CascadeItem& h = item<CascadeItem>(app, at);
    if (wide(h.last) < count - 1)
        call.plain<shapes::host::drawShape>(u32(wide(wide(h.shown) > line ? h.shapes[3] : h.shapes[5])), u32(wide(h.boxLeft) + 1), u32(wide(h.boxHeight) + wide(h.boxTop) - 0x10));
    CascadeItem& k = item<CascadeItem>(app, at);
    const int32_t x = wide(k.x), y = wide(k.y);
    call.plain<shapes::host::drawShape>(u32(wide(k.shapes[0])), u32(x), u32(y + 0xc));
    call.plain<shapes::host::drawShape>(u32(wide(item<CascadeItem>(app, at).shapes[1])), u32(x + 0xc), u32(y - 1));
    call.textDrawn(item<CascadeItem>(app, at).text, u32(wide(item<CascadeItem>(app, at).boxLeft) + gap), u32(y), kMenuFont, 0, kYellow);
    return 0;
}

namespace
{

/* 0x462320's (and the drop list's 0x463de0): an open cascade's pass: 5 to
 * scroll up (the pointer above its lines, some above them), 6 to scroll down
 * (below, some below), else 0. */
template <class T>
int32_t cascadePassed(App* app, u32 at)
{
    T& c = item<T>(app, at);
    if (c.open == 0)
        return 0;
    Caller call{app};
    u32 pointed;
    call.get<frontend::menupointer::pointerListLine>(pointed, int32_t(u32(wide(c.boxTop))), 0x10);
    const int32_t line = int32_t(pointed);
    const int32_t count = lengthOf(app, c.listName);
    const int32_t m = wide(c.most);
    c.shown = int16_t(count < m ? count : m);
    if (line < 0 && c.first != 0)
        return 5;
    if (line < wide(c.shown))
        return 0;
    if (wide(c.last) < count - 1)
        return 6;
    return 0;
}

}  // namespace

/* 0x4623a0's: as cascade `at` is shown: placed by the race's table, its
 * lines at most 2000, closed, its first lines shown, its shapes found (yar1,
 * bdd2, the arrows, weel, badg), greyed where only the host may open it. */
int32_t cascadeShowing(App* app, u32 at)
{
    scrollForgotten(at);
    CascadeItem& c = item<CascadeItem>(app, at);
    hiddenWithoutList(app, at, c.listName); /* port */
    c.x = int16_t(kPlaceX(app, wide(c.place)) + 0x7e);
    c.y = int16_t(kPlaceY(app, wide(c.place)) + 1);
    if (c.most == 0)
        c.most = 0x7d0;
    c.open = 0;
    c.chosen = 0;
    c.last = int16_t(c.most - 1);
    c.first = 0;
    Caller call{app};
    // Its six shapes, then its two marks.
    static const u32 names[] = {0x53aa5c, 0x53aa64, 0x53aa6c, 0x53aa74, 0x53aa7c, 0x53aa84, 0x53aa8c, 0x53aa94};
    u32 shape = 0;
    for (int i = 0; i < 8; ++i)
    {
        call.shapeNamed(shape, names[i]);
        CascadeItem& s = item<CascadeItem>(app, at);
        (i < 6 ? s.shapes[i] : s.marks[i - 6]) = int16_t(shape);
    }
    const u32 codelink = item<CascadeItem>(app, at).codelink;
    if (codelink == 0 || kNetworkRace(app) == 0 || kNetworkHost(app) != 0)
        return int32_t(shape);
    const bool hostOnly = call.codelinkNamed(codelink, kHostOnly);
    if (hostOnly)
        item<CascadeItem>(app, at).state |= 1;
    return hostOnly ? 1 : 0;
}

namespace
{

/* The pointer put on an open list's line chosen: across the middle of its
 * box, down that line's. */
int32_t pointAtChosen(App* app, u32 item_, int32_t chosen, int32_t first)
{
    Item& it = item<Item>(app, item_);
    Caller call{app};
    u32 placed;
    call.get<frontend::screen::setPointer>(
            placed, u32(halved(wide(it.boxWidth)) + wide(it.boxLeft)), u32((chosen - first) * 16 + wide(it.boxTop) + 8));
    return int32_t(placed);
}

}  // namespace

/* 0x4624a0's: key `key` on cascade `at`.  Closed: Enter or right opens it,
 * its line chosen shown, the pointer on it, with the menus' click: 2.  Open:
 * up and down move the line chosen by one, page up and down by the lines
 * shown, the lines shown following, the pointer on it (0); Enter or left on
 * the box on a line that may be chosen chooses it and closes it, Escape or
 * Enter off it closes it, with the click: 2.  Else 0. */
int32_t cascadeKeyed(App* app, u32 at, u32 key)
{
    Caller call{app};
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, item<CascadeItem>(app, at).listName, chosenAt);
    const int32_t allowed = allowedOf(app, item<CascadeItem>(app, at).listName);
    if (lines == 0)
        return 0;
    const int32_t counted = lengthOf(app, item<CascadeItem>(app, at).listName);
    const int16_t count = int16_t(counted);
    CascadeItem& c = item<CascadeItem>(app, at);
    c.shown = count < c.most ? int16_t(counted) : c.most;
    const uint16_t k = uint16_t(key);
    const auto click = [&]() { call.effect(1, 0x7f); };
    const auto point = [&]() {
        CascadeItem& p = item<CascadeItem>(app, at);
        return pointAtChosen(app, at, wide(p.chosen), wide(p.first));
    };
    const auto clampChosen = [&](int16_t chosen) {
        CascadeItem& p = item<CascadeItem>(app, at);
        p.chosen = chosen;
        int32_t to = 0;
        if (chosen >= 0)
        {
            to = wide(count) - 1;
            if (wide(p.chosen) <= to)
                to = wide(p.chosen);
        }
        p.chosen = int16_t(to);
    };
    if (c.open == 0)
    {
        if (k != 0xd && k != 0x4d00)
            return 0;
        click();
        CascadeItem& p = item<CascadeItem>(app, at);
        p.open = 1;
        p.chosen = placeAt<int16_t>(app, chosenAt);
        if (p.chosen >= p.shown)
        {
            p.last = p.chosen;
            p.first = int16_t(p.chosen - (p.shown - 1));
        }
        else
        {
            p.first = 0;
            p.last = int16_t(p.first + p.shown - 1);
        }
        cascadeLaidOut(app, at);
        point();
        return 2;
    }
    const auto choose = [&]() -> int32_t {
        click();
        item<CascadeItem>(app, at).open = 0;
        placeAt<u32>(app, chosenAt) = u32(wide(item<CascadeItem>(app, at).chosen));
        cascadeLaidOut(app, at);
        return 2;
    };
    const auto close = [&]() -> int32_t {
        click();
        item<CascadeItem>(app, at).open = 0;
        cascadeLaidOut(app, at);
        return 2;
    };
    CascadeItem& p = item<CascadeItem>(app, at);
    switch (k)
    {
    case 0xd:
    case 0x4b00:
    {
        if (frontend::glue::pointerInBoxOf(app, p.boxTop, p.boxLeft, p.boxWidth, p.boxHeight) == 0)
            return close();
        if (allowed != 0 && half(app, u32(wide(p.chosen)) * 2 + u32(allowed)) == 0)
            return close();
        return choose();
    }
    case 0x1b:
        return close();
    case 0x4900:
        clampChosen(int16_t(p.chosen - p.shown));
        if (p.chosen < p.first)
        {
            const int16_t first = int16_t(p.first - p.shown);
            p.first = first;
            int32_t to;
            if (first < 0)
                to = 0;
            else
            {
                to = wide(count) - 1;
                if (wide(p.first) <= to)
                    to = wide(p.first);
            }
            p.first = int16_t(to);
            p.last = int16_t(to + int16_t(p.shown - 1));
        }
        break;
    case 0x5100:
        clampChosen(int16_t(p.chosen + p.shown));
        if (p.chosen > p.last)
        {
            const int16_t last = int16_t(p.last + p.shown);
            p.last = last;
            int32_t to = 0;
            if (last >= 0)
            {
                to = wide(count) - 1;
                if (wide(p.last) <= to)
                    to = wide(p.last);
            }
            p.last = int16_t(to);
            const int16_t first = int16_t(to - int16_t(p.shown - 1));
            p.first = first;
            int32_t from = 0;
            if (first >= 0)
            {
                from = wide(count) - 1;
                if (wide(p.first) <= from)
                    from = wide(p.first);
            }
            p.first = int16_t(from);
        }
        break;
    case 0x4800:
        clampChosen(int16_t(p.chosen - 1));
        if (p.chosen < p.first)
        {
            --p.first;
            --p.last;
        }
        break;
    case 0x5000:
        clampChosen(int16_t(p.chosen + 1));
        if (p.chosen > p.last)
        {
            ++p.first;
            ++p.last;
        }
        break;
    default:
        return 0;
    }
    point();
    return 0;
}

/* 0x4628d0's: cascade `at` laid out: open, its box as wide as its widest
 * line (0x28 at least) and its marks' room, its lines shown high, beside its
 * picture; closed, as a closed one.  No caller reads its result. */
int32_t cascadeLaidOut(App* app, u32 at)
{
    Caller call{app};
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, item<CascadeItem>(app, at).listName, chosenAt);
    u32 compared;
    call.get<crt::stricmp>(compared, item<CascadeItem>(app, at).listName, kTracks);
    bool tracks = compared == 0;
    if (!tracks)
    {
        call.get<crt::stricmp>(compared, item<CascadeItem>(app, at).listName, kRecordTracks);
        tracks = compared == 0;
    }
    const int32_t gap = tracks ? 0x23 : 0xf;
    if (item<CascadeItem>(app, at).open == 0 || lines == 0)
    {
        cascadeClosedBox(app, at);
        return int32_t(at);
    }
    widestLine(app, at, u32(lines));
    CascadeItem& c = item<CascadeItem>(app, at);
    const int16_t width = int16_t(c.boxWidth + gap + 5);
    c.boxHeight = int16_t((c.shown << 4) + 5);
    c.boxLeft = int16_t(c.x + 0x1c);
    c.boxWidth = width;
    c.boxTop = int16_t(c.y + 0x10);
    return 0;
}

/* ---- The check box ---- */

/* 0x4629c0's: check box `at` drawn, lit under the pointer: its text (left
 * of the box where it has one), the box, a tick in it.  0. */
int32_t checkDrawn(App* app, u32 at, u32 lit)
{
    const u32 tick = lit != 0 ? 0xffffffff : 0xffffff50;
    const u32 colour = lit != 0 ? 0xffffff : kYellow;
    CheckItem& c = item<CheckItem>(app, at);
    const int32_t x = wide(c.x), y = wide(c.y);
    int32_t across = 0;
    Caller call{app};
    if (c.labelled != 0)
    {
        u32 labelWidth;
        call.textDrawn(c.text, u32(x), u32(y), kMenuFont, 0, colour);
        call.textWidth(labelWidth, item<CheckItem>(app, at).text, kMenuFont);
        across = int32_t(labelWidth) + 0xa;
        call.plain<draw2d::host::panel>(u32(x + across), u32(y), 0x13, kMenuFont);
    }
    else
    {
        call.textDrawn(c.text, u32(x + 0x16), u32(y), kMenuFont, 0, colour);
        call.plain<draw2d::host::panel>(u32(x + 2), u32(y), 0x13, kMenuFont);
    }
    if (item<CheckItem>(app, at).ticked != 0)
    {
        const u32 colours[] = {tick, tick, tick, tick};
        colouredRectangleOf(app, x + 7 + across, y + 7, x + 0xe + across, y + 0xe, colours);
    }
    return 0;
}

/* 0x462ad0's: Enter on check box `at` ticks it or not, with the click: 2. */
int32_t checkKeyed(App* app, u32 at, u32 key)
{
    if (uint16_t(key) != 0xd)
        return 0;
    Caller call{app};
    call.effect(1, 0x7f);
    CheckItem& c = item<CheckItem>(app, at);
    c.ticked = c.ticked == 0 ? 1 : 0;
    return 2;
}

/* 0x462b30's: check box `at` laid out: its box at the box's place, its text
 * and the box wide, 0x1d high.  The width. */
int32_t checkLaidOut(App* app, u32 at)
{
    Caller call{app};
    int32_t across = 0;
    if (item<CheckItem>(app, at).labelled != 0)
    {
        u32 labelWidth;
        call.textWidth(labelWidth, item<CheckItem>(app, at).text, kMenuFont);
        across = int32_t(labelWidth) + 0xa;
    }
    CheckItem& c = item<CheckItem>(app, at);
    c.boxLeft = int16_t(c.x + int16_t(across));
    c.boxTop = c.y;
    c.boxHeight = 0x1d;
    u32 textWidth;
    call.textWidth(textWidth, c.text, kMenuFont);
    const u32 width = textWidth + 0x13;
    item<CheckItem>(app, at).boxWidth = int16_t(width);
    return int32_t(width);
}

/* ---- The box overlay ---- */

/* 0x462b90's: box overlay `at` drawn: a field 200 square at its place, its
 * text centred over its top.  0.  (A box overlay is a text's head and text:
 * TextItem's.) */
int32_t overlayDrawn(App* app, u32 at, u32 lit)
{
    const u32 colour = lit != 0 ? kYellow : 0xff649dfd;
    TextItem& o = item<TextItem>(app, at);
    const int32_t x = wide(o.x), y = wide(o.y);
    Caller call{app};
    call.plain<text::selectFontOf>(kMenuFont);
    call.textWidth(item<TextItem>(app, at).text, kMenuFont);
    call.boxed<draw2d::host::drawFieldBox>(u32(x), u32(y), 0xc8, 0xc8, kFieldColours[0], kFieldColours[1], kFieldColours[2], kFieldColours[3]);
    call.textDrawn(item<TextItem>(app, at).text, u32(x + 0x64), u32(y + 2), kMenuFont, 5, colour);
    return 0;
}

namespace
{

/* ---- The select list ---- */

constexpr Var<int32_t> kSelectHeld{0x55a428}, kSelectHeldLine{0x55a42c}, kJoining{0x55a430};
// The select list of the screen shown (the joins' and the load and save screen's).
constexpr Var<u32> kSelectList{0x5556c8};

/* The select list's dword at +0x44 (menu_records.h's unused44: 0 as it is shown and hidden, the line
 * chosen with the pointer as Enter takes it; nothing reads it). */
void setSelectWord44(SelectItem& s, u32 value)
{
    std::memcpy(s.unused44, &value, sizeof value);
}

/* Whether the menus' pointer is in an arrow's box (`box` its top, left, width, height). */
u32 pointerInArrow(App* app, const int16_t (&box)[4])
{
    return frontend::glue::pointerInBoxOf(app, box[0], box[1], box[2], box[3]);
}

}  // namespace

void scrollListBy(u32 at, int32_t lines)
{
    if (at != s_scrolled)
    {
        s_scrolled = at;
        s_scrollLines = 0;
    }
    s_scrollLines += lines;
    s_scrollEnded = false;
}

bool listScrollEnded()
{
    return s_scrollEnded;
}

void stepDropList(u32 at, int32_t steps)
{
    if (at != s_stepped)
    {
        s_stepped = at;
        s_steps = 0;
    }
    s_steps += steps;
}

/* 0x4633d0's: select list `at` laid out: its lines shown (as many as it has,
 * at most its own), the line chosen kept among them, its box 200 wide, its
 * arrows' boxes (none where there is nothing to scroll to). */
void selectLaidOut(App* app, u32 at)
{
    SelectItem& s = item<SelectItem>(app, at);
    int32_t shown = wide(s.lines);
    if (shown > int32_t(s.count))
        shown = int32_t(s.count);
    // port: a list made shorter while scrolled down (another kind of file, one deleted) shows its last lines.
    s.first = int16_t(std::clamp(int32_t(s.first), 0, std::max(0, int32_t(s.count) - shown)));
    s.last = int16_t(s.first + int16_t(shown) - 1);
    s.boxLeft = s.x;
    s.boxTop = s.y;
    s.boxHeight = int16_t((s.lines << 4) + 0x39);
    s.shown = int16_t(shown);
    s.boxWidth = 0xc8;
    if (wide(s.first) > int32_t(s.chosen))
        s.chosen = u32(wide(s.first));
    if (wide(s.last) < int32_t(s.chosen))
        s.chosen = u32(wide(s.last));
    s.upBox[1] = int16_t(s.boxLeft + s.boxWidth - 0x10);
    s.upBox[0] = int16_t(s.boxTop + 2);
    const int16_t up = s.first != 0 ? 0x10 : 0;
    s.upBox[2] = up;
    s.upBox[3] = up;
    s.downBox[1] = int16_t(s.boxLeft + s.boxWidth - 0x10);
    s.downBox[0] = int16_t(s.boxTop + s.boxHeight - 0x12);
    const int16_t down = wide(s.last) < int32_t(s.count) - 1 ? 0x10 : 0;
    s.downBox[2] = down;
    s.downBox[3] = down;
}

/* 0x462c30's: as select list `at` is shown: no lines, none chosen, 10 shown
 * where it says none, its arrows' shapes, the replays listed where it is the
 * replays' (rp3); the select list of the screen (0x5556c8). */
int32_t selectShowing(App* app, u32 at)
{
    scrollForgotten(at);
    SelectItem& s = item<SelectItem>(app, at);
    setSelectWord44(s, 0);
    s.chosen = 0;
    if (s.lines == 0)
        s.lines = 0xa;
    s.first = 0;
    s.last = int16_t(s.lines - 1);
    s.count = 0;
    Caller call{app};
    u32 answer = 0;
    for (int i = 0; i < 4; ++i)
    {
        call.shapeNamed(answer, kArrowNames[i]);
        item<SelectItem>(app, at).shapes[i] = int16_t(answer);
    }
    item<SelectItem>(app, at).texts = 0;
    const u32 codelink = item<SelectItem>(app, at).codelink;
    if (codelink != 0)
    {
        const bool replays = call.codelinkNamed(codelink, kReplays);
        answer = replays ? 1 : 0;
        if (replays)
            call.get<load::replaysListed>(answer, at, kReplayFile);
    }
    kSelectList.set(app, at);
    return int32_t(answer);
}

/* 0x462ce0's: as select list `at` is hidden, its lines' texts freed. */
int32_t selectHiding(App* app, u32 at)
{
    scrollForgotten(at);
    u32 answer = at;
    SelectItem& s = item<SelectItem>(app, at);
    if (s.texts != 0)
    {
        Caller call{app};
        call.get<crt::free>(answer, s.texts);
        item<SelectItem>(app, at).texts = 0;
    }
    item<SelectItem>(app, at).count = 0;
    setSelectWord44(item<SelectItem>(app, at), 0);
    return int32_t(answer);
}

/* 0x462d20's: select list `at` drawn (not under a dialog or while the
 * screens slide in): laid out, its field, its title's art and title, its
 * lines shown -- the chosen yellow -- or its empty line's text down its
 * rest, its arrows lit under the pointer.  0. */
int32_t selectDrawn(App* app, u32 at, u32 lit)
{
    if (demoHides(app))
        return 0;
    Caller call{app};
    if (dialogs::dialogShownOf(app) != 0 || kSlidingIn(app) != 0)
        return 0;
    const u32 colour = lit != 0 ? kYellow : 0xff649dfd;
    // The port's: a finger's scroll moves its first line shown, as its arrows do.
    if (const int32_t by = scrollTaken(at); by != 0)
    {
        SelectItem& s = item<SelectItem>(app, at);
        const int32_t count = int32_t(s.count);
        const int32_t shown = wide(s.lines) < count ? wide(s.lines) : count;
        s.first = int16_t(scrolledFirst(wide(s.first), by, shown, count));
    }
    selectLaidOut(app, at);
    SelectItem& s = item<SelectItem>(app, at);
    int32_t height = wide(s.lines) << 4;
    if (height <= wide(s.boxHeight))
        height = wide(s.boxHeight);
    const int32_t left = wide(s.boxLeft), top = wide(s.boxTop);
    call.boxed<draw2d::host::drawFieldBox>(u32(left), u32(top), u32(wide(s.boxWidth)), u32(height), kFieldColours[0], kFieldColours[1], kFieldColours[2], kFieldColours[3]);
    call.plain<shapes::host::drawArt>(word(app, 0x66108c), u32(left - 0xe), u32(top - 9), 0xffffffff);
    SelectItem& t = item<SelectItem>(app, at);
    if (t.text != 0)
        call.textDrawn(t.text, u32(wide(t.x) + 0x1a + halved(wide(t.boxWidth))), u32(wide(t.y) + 0x13), kMenuFont, 2, colour);
    int32_t y = top + 0x39;
    if (item<SelectItem>(app, at).count != 0)
    {
        for (int32_t i = wide(item<SelectItem>(app, at).first);; ++i, y += 0x10)
        {
            SelectItem& u = item<SelectItem>(app, at);
            if (i >= int32_t(u.count) || wide(u.last) < i)
                break;
            const u32 shade = u32(i) == u.chosen ? kYellow : 0xff649dfd;
            call.textDrawn(word(app, u.texts + u32(i) * 8), u32(wide(item<SelectItem>(app, at).boxLeft) + 0xa), u32(y), kMenuFont, 0, shade);
        }
        if (item<SelectItem>(app, at).empty != 0)
            while (y < wide(item<SelectItem>(app, at).boxTop) + height)
            {
                call.textDrawn(item<SelectItem>(app, at).empty, u32(wide(item<SelectItem>(app, at).boxLeft) + 0xa), u32(y), kMenuFont, 0, kDark);
                y += 0x10;
            }
    }
    else if (item<SelectItem>(app, at).empty != 0)
    {
        for (int32_t i = 0; wide(item<SelectItem>(app, at).lines) > i; ++i, y += 0x10)
            call.textDrawn(item<SelectItem>(app, at).empty, u32(wide(item<SelectItem>(app, at).boxLeft) + 0xa), u32(y), kMenuFont, 0, kDark);
    }
    SelectItem& v = item<SelectItem>(app, at);
    if (v.first != 0)
    {
        const int32_t bx = wide(v.upBox[1]), by = wide(v.upBox[0]);
        const u32 overUp = pointerInArrow(app, v.upBox);
        SelectItem& w = item<SelectItem>(app, at);
        call.plain<shapes::host::drawShape>(u32(wide(overUp != 0 ? w.shapes[2] : w.shapes[0])), u32(bx), u32(by));
    }
    SelectItem& w = item<SelectItem>(app, at);
    if (wide(w.last) < int32_t(w.count) - 1)
    {
        const int32_t bx = wide(w.downBox[1]), by = wide(w.downBox[0]);
        const u32 overDown = pointerInArrow(app, w.downBox);
        SelectItem& z = item<SelectItem>(app, at);
        call.plain<shapes::host::drawShape>(u32(wide(overDown != 0 ? z.shapes[3] : z.shapes[1])), u32(bx), u32(by));
    }
    return 0;
}

/* 0x462fa0's: key `key` on select list `at` (with lines): Enter on its
 * arrows scrolls it a line (2); Enter on a line chooses it, and the mouse's
 * second click on the same line within 0x7d ticks joins the network game
 * chosen ("joingame" on the screen, 0x43fdd0) -- 2, or the join's answer
 * with the screen's item put on "joingame"; up, down, page up and down move
 * the line chosen, the pointer on it (2).  The list's function told of the
 * line chosen but after a join.  Else 0. */
int32_t selectKeyed(App* app, u32 at, u32 key)
{
    SelectItem& s = item<SelectItem>(app, at);
    const int32_t count = int32_t(s.count);
    if (s.texts == 0 || count == 0)
        return 0;
    selectLaidOut(app, at);
    Caller call{app};
    int32_t result = 2;
    bool joinTried = false;
    const uint16_t k = uint16_t(key);
    const auto clampChosen = [&](int32_t chosen) {
        SelectItem& t = item<SelectItem>(app, at);
        int32_t to = 0;
        if (chosen >= 0)
        {
            to = int32_t(t.count) - 1;
            if (!(to < chosen))
                to = chosen;
        }
        t.chosen = u32(to);
    };
    const auto point = [&]() {
        SelectItem& t = item<SelectItem>(app, at);
        return pointAtChosen(app, at, int32_t(t.chosen), wide(t.first));
    };
    if (k == 0xd)
    {
        if (pointerInArrow(app, item<SelectItem>(app, at).upBox) != 0)
        {
            kSelectHeld.set(app, 0);
            --item<SelectItem>(app, at).first;
            selectLaidOut(app, at);
            return 2;
        }
        if (pointerInArrow(app, item<SelectItem>(app, at).downBox) != 0)
        {
            kSelectHeld.set(app, 0);
            ++item<SelectItem>(app, at).first;
            selectLaidOut(app, at);
            return 2;
        }
    }
    switch (k)
    {
    case 0xd:
    {
        SelectItem& t = item<SelectItem>(app, at);
        u32 pointed;
        call.get<frontend::menupointer::pointerListLine>(pointed, int32_t(u32(wide(t.boxTop) + 0x39)), 0x10);
        const int32_t line = int32_t(pointed);
        SelectItem& u = item<SelectItem>(app, at);
        if (line >= 0 && line < wide(u.shown) && line < int32_t(u.count)
            && wide(u.first) + line != int32_t(u.chosen))
        {
            const int32_t chosen = line + wide(u.first);
            u.chosen = u32(chosen);
            int32_t to = 0;
            if (chosen >= 0)
            {
                to = chosen;
                if (int32_t(u.count) - 1 < chosen)
                    to = int32_t(u.count) - 1;
            }
            setSelectWord44(u, u32(to));
            u.chosen = u32(to);
        }
        if (word(app, 0x664658) != 0)
        {
            const int32_t clock = kClock(app);
            if (kSelectHeldLine(app) != int32_t(item<SelectItem>(app, at).chosen))
                kSelectHeld.set(app, 0);
            kSelectHeldLine.set(app, int32_t(item<SelectItem>(app, at).chosen));
            const int32_t held = kSelectHeld(app);
            if (held == 0 || held + 0x7d < clock)
                kSelectHeld.set(app, clock);
            else
            {
                kSelectHeld.set(app, 0);
                joinTried = true;
                u32 screen, found;
                call.get<loop::currentMenuOf>(screen);
                call.get<frontend::menus::host::findItem>(found, screen, hostText(app, kJoinGameName));
                if (found != 0)
                {
                    kJoining.set(app, kJoining(app) + 1);
                    if (kJoining(app) < 2)
                    {
                        const int32_t joinedIt = joined(app);
                        result = joinedIt;
                    }
                    kJoining.set(app, kJoining(app) - 1);
                    if (result != 0)
                    {
                        // The screen's item selected: "joingame", found among its items.
                        menu::Screen& shown = record<menu::Screen>(app, screen);
                        for (int32_t n = wide(shown.firstItem);; ++n)
                        {
                            const u32 entry = menu::kItems + u32(n) * menu::kItemSize;
                            if (item<Item>(app, entry).type == menu::kEnd)
                            {
                                result = 0;
                                break;
                            }
                            if (entry == found)
                            {
                                shown.selected = int16_t(n - shown.firstItem);
                                return result;
                            }
                        }
                    }
                }
            }
        }
        break;
    }
    case 0x4900:
    {
        SelectItem& t = item<SelectItem>(app, at);
        clampChosen(int32_t(t.chosen) - wide(t.shown));
        SelectItem& u = item<SelectItem>(app, at);
        if (wide(u.first) > int32_t(u.chosen))
        {
            const int16_t first = int16_t(u.first - u.shown);
            u.first = first;
            int32_t to = 0;
            if (first >= 0)
            {
                to = count - 1;
                if (wide(u.first) <= to)
                    to = wide(u.first);
            }
            u.first = int16_t(to);
            u.last = int16_t(to + int16_t(u.shown - 1));
        }
        point();
        break;
    }
    case 0x5100:
    {
        SelectItem& t = item<SelectItem>(app, at);
        clampChosen(int32_t(t.chosen) + wide(t.shown));
        SelectItem& u = item<SelectItem>(app, at);
        if (wide(u.last) < int32_t(u.chosen))
        {
            const int16_t last = int16_t(u.last + u.shown);
            u.last = last;
            int32_t to = 0;
            if (last >= 0)
            {
                to = count - 1;
                if (wide(u.last) <= to)
                    to = wide(u.last);
            }
            u.last = int16_t(to);
            const int16_t first = int16_t(to - int16_t(u.shown - 1));
            u.first = first;
            int32_t from = 0;
            if (first >= 0)
            {
                from = wide(u.first);
                if (from > count - 1)
                    from = count - 1;
            }
            u.first = int16_t(from);
        }
        point();
        break;
    }
    case 0x4800:
    {
        clampChosen(int32_t(item<SelectItem>(app, at).chosen) - 1);
        SelectItem& u = item<SelectItem>(app, at);
        if (wide(u.first) > int32_t(u.chosen))
        {
            --u.first;
            --u.last;
        }
        point();
        break;
    }
    case 0x5000:
    {
        clampChosen(int32_t(item<SelectItem>(app, at).chosen) + 1);
        SelectItem& u = item<SelectItem>(app, at);
        if (wide(u.last) < int32_t(u.chosen))
        {
            ++u.first;
            ++u.last;
        }
        point();
        break;
    }
    default:
        return 0;
    }
    if (joinTried)
        return result;
    const u32 told = item<SelectItem>(app, at).told;
    if (told != 0)
        selectionTold(call, told, at, item<SelectItem>(app, at).chosen);
    return result;
}

/* ---- The drop list ---- */

/* 0x4634d0's: drop list `at` drawn, lit under the pointer (`lit`).  Open:
 * its lines followed by the pointer, its box, its lines from the first
 * shown (may be chosen or greyed, in their colours, the chosen yellow, the
 * tracks' marks), its arrows.  Closed: its line chosen its text.  Then its
 * art (wide and right or left, the track's map's, plain) pulsing when lit,
 * a car's class or a track's kind beside it, a long line clipped, its text
 * where its art says.  0. */
int32_t dropDrawn(App* app, u32 at, u32 lit)
{
    const int32_t gap = gameSettings(app).raceType == 3 ? 0x23 : 0xf;
    if (demoHides(app))
        return 0;
    const int32_t allowed = allowedOf(app, item<DropItem>(app, at).listName);
    const int32_t colours = coloursOf(app, item<DropItem>(app, at).listName);
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, item<DropItem>(app, at).listName, chosenAt);
    if (lines == 0)
        return 0;
    DropItem& d = item<DropItem>(app, at);
    if (d.open != 0)
        d.flags |= 4;
    else
        d.flags &= 0xfb;
    // Where its text goes by its art: across from x, down from y.
    int32_t textX, textY, artY;
    bool map = false;
    int16_t artX;
    if (d.wide != 0)
    {
        artY = 0xc;
        textY = 0xe;
        if (d.right != 0)
            textX = 0x62, artX = 0xbd;
        else
            artX = 0x10, textX = 0x75;
    }
    else if (d.x == 0x65 && d.y == 0x45)
        artX = 0x11, artY = 0x13, map = true, textX = 0x6d, textY = 0;
    else
        artY = 6, textX = 0x73, artX = 8, textY = 0;
    const int32_t counted = lengthOf(app, item<DropItem>(app, at).listName);
    const int32_t count = counted;
    Caller call{app};
    {
        DropItem& e = item<DropItem>(app, at);
        e.shown = int16_t(count < wide(e.most) ? count : wide(e.most));
    }
    if (item<DropItem>(app, at).open != 0)
    {
        // The port's: a finger's scroll moves its lines shown, as its arrows do.
        if (const int32_t by = scrollTaken(at); by != 0)
        {
            DropItem& s = item<DropItem>(app, at);
            const int32_t first = scrolledFirst(wide(s.first), by, wide(s.shown), count);
            s.first = int16_t(first);
            s.last = int16_t(first + wide(s.shown) - 1);
        }
        followPointer<DropItem>(app, at, count, 0x55a434);
        DropItem& e = item<DropItem>(app, at);
        call.boxed<draw2d::host::drawFieldBox>(u32(wide(e.boxLeft)), u32(wide(e.boxTop)), u32(wide(e.boxWidth)), u32(wide(e.boxHeight)), kFieldColours[0], kFieldColours[1], kFieldColours[2], kFieldColours[3]);
        int16_t top = item<DropItem>(app, at).boxTop;
        for (int32_t i = wide(item<DropItem>(app, at).first);; ++i, top = int16_t(top + 0x10))
        {
            const u32 lineAt = u32(lines) + u32(i) * 2;
            if (half(app, lineAt) == 0 || wide(item<DropItem>(app, at).last) < i)
                break;
            u32 text;
            call.line(text, u32(wide(half(app, lineAt))), u32(i) * 2);
            u32 colour = kBlue;
            int32_t may = 1;
            if (allowed != 0)
                may = wide(half(app, u32(allowed) + u32(i) * 2));
            if (colours != 0)
                colour = word(app, u32(i) * 4 + u32(colours));
            u32 compared;
            call.get<crt::stricmp>(compared, item<DropItem>(app, at).listName, kTracks);
            bool tracks = compared == 0;
            if (!tracks)
            {
                call.get<crt::stricmp>(compared, item<DropItem>(app, at).listName, kRecordTracks);
                tracks = compared == 0;
            }
            const int32_t left = wide(item<DropItem>(app, at).boxLeft) + gap;
            if (tracks && gameSettings(app).raceType == 3)
                trackMarks(app, i, left, wide(top), item<DropItem>(app, at).marks[0],
                               item<DropItem>(app, at).marks[1]);
            const u32 shade = wide(item<DropItem>(app, at).chosen) == i && may != 0 ? kYellow : may != 0 ? colour : kGrey;
            call.textDrawn(text, u32(wide(item<DropItem>(app, at).boxLeft) + gap), u32(wide(top)), kMenuFont, 0, shade);
        }
        DropItem& f = item<DropItem>(app, at);
        u32 pointed;
        call.get<frontend::menupointer::pointerListLine>(pointed, int32_t(u32(wide(f.boxTop))), 0x10);
        const int32_t line = int32_t(pointed);
        DropItem& g = item<DropItem>(app, at);
        if (g.first != 0)
            call.plain<shapes::host::drawShape>(u32(wide(line < 0 ? g.shapes[6] : g.shapes[4])), u32(wide(g.boxLeft)), u32(wide(g.boxTop) + 2));
        DropItem& h = item<DropItem>(app, at);
        if (wide(h.last) < count - 1)
            call.plain<shapes::host::drawShape>(u32(wide(wide(h.shown) > line ? h.shapes[5] : h.shapes[7])), u32(wide(h.boxLeft)), u32(wide(h.boxHeight) + wide(h.boxTop) - 0x10));
    }
    else
    {
        scrollForgotten(at);
        // The port's: a finger's swipe steps its line chosen, as left and right do; not while it is greyed (only
        // the host may choose).
        const int32_t steps = stepsTaken(at);
        if ((item<DropItem>(app, at).state & 1) == 0)
            for (int32_t i = 0; i < (steps < 0 ? -steps : steps); ++i)
                listKeyed(app, at, steps > 0 ? 0x4d00 : 0x4b00);
        const u32 chosen = placeAt<u32>(app, chosenAt);
        u32 chosenText;
        call.line(chosenText, u32(wide(half(app, chosen * 2 + u32(lines)))), 0);
        item<DropItem>(app, at).text = chosenText;
        item<DropItem>(app, at).chosen = placeAt<int16_t>(app, chosenAt);
    }
    const int16_t x = item<DropItem>(app, at).x;
    const int16_t y = item<DropItem>(app, at).y;
    if (lit != 0)
    {
        const u32 pulse = pulseOf(app, 0xff);
        pulsed(app);
        DropItem& e = item<DropItem>(app, at);
        const auto drawPulse = [&](int32_t px, int32_t py) {
            DropItem& p = item<DropItem>(app, at);
            if (p.shapes[2] == 0)
                return;
            if (dialogs::dialogShownOf(app) != 0 || (kRenderFlags(app) & 2) != 0)
                return;
            call.plain<shapes::host::drawArt>(u32(wide(item<DropItem>(app, at).shapes[2])), u32(px), u32(py), pulse);
        };
        if (e.wide != 0)
        {
            call.plain<shapes::host::drawShape>(u32(wide(e.shapes[0])), u32(wide(x)), u32(wide(y)));
            if (item<DropItem>(app, at).right != 0)
            {
                call.plain<shapes::host::drawShape>(u32(wide(item<DropItem>(app, at).shapes[1])), u32(wide(x) + 5), u32(wide(y) + 0xe));
                drawPulse(wide(x) - 0xa, wide(y));
            }
            else
            {
                call.plain<shapes::host::drawShape>(u32(wide(item<DropItem>(app, at).shapes[1])), u32(wide(x) + 0xf), u32(wide(y) + 0xe));
                drawPulse(wide(x) + 0x80, wide(y));
            }
        }
        else
        {
            call.plain<shapes::host::drawShape>(u32(wide(e.shapes[1])), u32(wide(x)), u32(wide(y)));
            if (map)
                drawPulse(wide(x) + 0xad, wide(y) - 0xf);
            else
                drawPulse(wide(x) + 0x64, wide(y));
        }
        call.plain<shapes::host::drawShape>(u32(wide(item<DropItem>(app, at).shapes[3])), u32(wide(x) + wide(artX)), u32(wide(y) + artY));
    }
    else
        call.plain<shapes::host::drawShape>(u32(wide(item<DropItem>(app, at).shapes[0])), u32(wide(x)), u32(wide(y)));
    call.plain<text::selectFontOf>(kMenuFont);
    u32 compared;
    const auto stricmp = [&](u32 name) {
        call.get<crt::stricmp>(compared, item<DropItem>(app, at).listName, name);
    };
    int32_t across = textX;
    if (lines != 0 && map)
    {
        const u32 chosen = chosenAt;
        stricmp(kCars);
        bool cars = compared == 0;
        bool opponents = false;
        if (!cars)
        {
            stricmp(kOpponentCars);
            opponents = compared == 0 && int32_t(placeAt<u32>(app, chosen)) > 3;
        }
        if (cars || opponents)
        {
            u32 car = placeAt<u32>(app, chosen);
            stricmp(kCars);
            if (compared != 0)
                car -= 4;
            u32 carClass, classText;
            call.get<load::classOfCar>(carClass, car);
            call.line(classText, carClass + 0xbe, 0);
            kNudge.set(app, 4);
            call.textDrawn(classText, u32(wide(x) + textX + 0x83), u32(textY + wide(y) - 1), kMenuFont, 1, kBlue);
            kNudge.set(app, 0);
        }
        else
        {
            stricmp(kTracks);
            bool tracks = compared == 0;
            if (!tracks)
            {
                stricmp(kRecordTracks);
                tracks = compared == 0;
            }
            if (tracks)
            {
                const int32_t n = int32_t(placeAt<u32>(app, chosen));
                const u32 kind = n > 7 ? 9 : n > 3 ? 8 : 7;
                kNudge.set(app, 4);
                const int32_t tx = wide(x) + textX + 0x83, ty = textY + wide(y) - 1;
                u32 kindText;
                call.line(kindText, kind, u32(tx));
                call.textDrawn(kindText, u32(tx), u32(ty), kMenuFont, 1, kBlue);
                kNudge.set(app, 0);
                if (gameSettings(app).raceType == 3)
                {
                    const int32_t bit = 1 << (placeAt<u32>(app, chosen) & 31);
                    if ((wide(gameSettings(app).duelsLost) & bit) != 0)
                        call.plain<shapes::host::drawShape>(u32(wide(item<DropItem>(app, at).marks[0])), u32(wide(x) + 0x22), u32(wide(y) + textY + 1));
                    if ((wide(gameSettings(app).duelsWon) & bit) != 0)
                        call.plain<shapes::host::drawShape>(u32(wide(item<DropItem>(app, at).marks[1])), u32(wide(x) + 0x32), u32(wide(y) + textY + 1));
                }
            }
            else
            {
                across = textX + 0x19;
                u32 textWidth;
                call.textWidth(textWidth, item<DropItem>(app, at).text, kMenuFont);
                if (int32_t(textWidth) > 0xc8)
                {
                    const int32_t left = across + wide(x);
                    call.plain<graphics::clipSet>(0, 0, left + 0x64, 0x1e0);
                    call.textDrawn(item<DropItem>(app, at).text, u32(left - 0x64), u32(textY + wide(y) - 1), kMenuFont, 0, kYellow);
                    call.plain<graphics::clipSet>(0, 0, 0x280, 0x1e0);
                    return 0;
                }
            }
        }
    }
    const u32 colour = (item<DropItem>(app, at).state & 1) != 0 ? kGrey : kYellow;
    call.textDrawn(item<DropItem>(app, at).text, u32(wide(x) + across), u32(textY + wide(y) - 1), kMenuFont, 5, colour);
    return 0;
}

/* 0x463e60's: as drop list `at` is shown: its lines at most 2000, closed,
 * none chosen, its first lines shown, its art's shapes by its kind (wide
 * and right or left, the track's map's, plain), its arrows', the pulse's
 * (not over a race nor with alpha), greyed where only the host may open
 * it. */
int32_t dropShowing(App* app, u32 at)
{
    scrollForgotten(at);
    stepsTaken(at);
    DropItem& d = item<DropItem>(app, at);
    hiddenWithoutList(app, at, d.listName); /* port */
    if (d.most == 0)
        d.most = 0x7d0;
    d.chosen = 0;
    d.first = 0;
    d.shapes[2] = 0;
    d.open = 0;
    d.last = int16_t(d.most - 1);
    Caller call{app};
    // The shape named `name` to the drop list's shape `i` (0 to 7), or its mark `i` - 8.
    u32 found = 0;
    const auto shape = [&](u32 name, int i) {
        call.shapeNamed(found, name);
        DropItem& s = item<DropItem>(app, at);
        (i < 8 ? s.shapes[i] : s.marks[i - 8]) = int16_t(found);
    };
    if (kOverRace(app) == 0 && (kRenderFlags(app) & 2) == 0)
        shape(item<DropItem>(app, at).right != 0 ? 0x53a578 : 0x53a614, 2);
    DropItem& e = item<DropItem>(app, at);
    u32 last;
    if (e.wide != 0)
    {
        const bool right = e.right != 0;
        shape(right ? 0x53aabc : 0x53aacc, 0);
        shape(right ? 0x53aac4 : 0x53aad4, 1);
        last = 0x53aadc;
    }
    else if (e.x == 0x65 && e.y == 0x45)
    {
        shape(0x53aae4, 0);
        item<DropItem>(app, at).shapes[1] = int16_t(found);
        last = 0x53aaec;
    }
    else
    {
        shape(0x53aaf4, 0);
        shape(0x53aafc, 1);
        last = 0x53ab04;
    }
    shape(last, 3);
    shape(0x53aa6c, 4);
    shape(0x53aa74, 5);
    shape(0x53aa7c, 6);
    shape(0x53aa84, 7);
    shape(0x53aa8c, 8);
    shape(0x53aa94, 9);
    const u32 codelink = item<DropItem>(app, at).codelink;
    if (codelink == 0 || kNetworkRace(app) == 0 || kNetworkHost(app) != 0)
        return int32_t(found);
    const bool hostOnly = call.codelinkNamed(codelink, kHostOnly);
    if (hostOnly)
        item<DropItem>(app, at).state |= 1;
    return hostOnly ? 1 : 0;
}

/* 0x463ff0's: key `key` on drop list `at` (its list found; else 0).  Closed:
 * left and right step its line chosen back and on, round, to one that may be
 * chosen (as many tries as it has lines); Enter opens it -- the line chosen
 * shown, the box laid out, the pointer on it -- with the menus' click: 2.
 * Open: up and down move the line by one, page up and down by the lines
 * shown, the lines shown following, the pointer on it; Enter on the box on a
 * line that may be chosen chooses it and closes it, Escape or Enter off it
 * closes it, with the click: 2.  Else 0. */
int32_t listKeyed(App* app, u32 at, u32 key)
{
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, item<DropItem>(app, at).listName, chosenAt);
    const int32_t allowed = allowedOf(app, item<DropItem>(app, at).listName);
    if (lines == 0)
        return 0;
    const int32_t counted = lengthOf(app, item<DropItem>(app, at).listName);
    const int32_t count = counted;
    const int16_t count16 = int16_t(count);
    Caller call{app};
    {
        DropItem& d = item<DropItem>(app, at);
        d.shown = count16 < d.most ? count16 : d.most;
    }
    const uint16_t k = uint16_t(key);
    const auto click = [&]() { call.effect(1, 0x7f); };
    const auto point = [&]() {
        DropItem& p = item<DropItem>(app, at);
        return pointAtChosen(app, at, wide(p.chosen), wide(p.first));
    };
    const auto clampChosen = [&](int16_t chosen) {
        DropItem& p = item<DropItem>(app, at);
        p.chosen = chosen;
        int32_t to = 0;
        if (chosen >= 0)
        {
            to = wide(count16) - 1;
            if (wide(p.chosen) <= to)
                to = wide(p.chosen);
        }
        p.chosen = int16_t(to);
    };
    const u32 chosen = chosenAt;
    if (item<DropItem>(app, at).open == 0)
    {
        DropItem& p = item<DropItem>(app, at);
        if (k == 0x4b00 || k == 0x4d00)
        {
            const bool back = k == 0x4b00;
            p.chosen = placeAt<int16_t>(app, chosen);
            p.chosen = int16_t(p.chosen + (back ? -1 : 1));
            if (back ? p.chosen < 0 : wide(p.chosen) >= wide(count16))
                p.chosen = back ? int16_t(count - 1) : 0;
            if (allowed != 0)
                for (int16_t tries = int16_t(count);;)
                {
                    if (half(app, u32(wide(p.chosen)) * 2 + u32(allowed)) != 0)
                        break;
                    if (--tries == -1)
                        break;
                    p.chosen = int16_t(p.chosen + (back ? -1 : 1));
                    if (back ? p.chosen < 0 : wide(p.chosen) >= wide(count16))
                        p.chosen = back ? int16_t(count - 1) : 0;
                }
            placeAt<u32>(app, chosen) = u32(wide(item<DropItem>(app, at).chosen));
            return 2;
        }
        if (k != 0xd)
            return 0;
        click();
        DropItem& q = item<DropItem>(app, at);
        q.open = 1;
        q.chosen = placeAt<int16_t>(app, chosen);
        if (q.chosen >= q.shown)
        {
            q.last = q.chosen;
            q.first = int16_t(q.chosen - (q.shown - 1));
        }
        else
        {
            q.first = 0;
            q.last = int16_t(q.first + q.shown - 1);
        }
        dropLaidOut(app, at);
        point();
        return 2;
    }
    const auto close = [&](bool choose) -> int32_t {
        click();
        item<DropItem>(app, at).open = 0;
        if (choose)
            placeAt<u32>(app, chosen) = u32(wide(item<DropItem>(app, at).chosen));
        dropLaidOut(app, at);
        return 2;
    };
    DropItem& p = item<DropItem>(app, at);
    switch (k)
    {
    case 0xd:
    {
        if (frontend::glue::pointerInBoxOf(app, p.boxTop, p.boxLeft, p.boxWidth, p.boxHeight) == 0)
            return close(false);
        if (allowed != 0 && half(app, u32(wide(p.chosen)) * 2 + u32(allowed)) == 0)
            return close(false);
        return close(true);
    }
    case 0x1b:
        return close(false);
    case 0x4900:
        clampChosen(int16_t(p.chosen - p.shown));
        if (p.chosen < p.first)
        {
            const int16_t first = int16_t(p.first - p.shown);
            p.first = first;
            int32_t to = 0;
            if (first >= 0)
            {
                to = wide(count16) - 1;
                if (wide(p.first) <= to)
                    to = wide(p.first);
            }
            p.first = int16_t(to);
            p.last = int16_t(to + int16_t(p.shown - 1));
        }
        break;
    case 0x5100:
        clampChosen(int16_t(p.chosen + p.shown));
        if (p.chosen > p.last)
        {
            const int16_t last = int16_t(p.last + p.shown);
            p.last = last;
            int32_t to = 0;
            if (last >= 0)
            {
                to = wide(count16) - 1;
                if (wide(p.last) <= to)
                    to = wide(p.last);
            }
            p.last = int16_t(to);
            const int16_t first = int16_t(to - int16_t(p.shown - 1));
            p.first = first;
            int32_t from = 0;
            if (first >= 0)
            {
                from = wide(count16) - 1;
                if (wide(p.first) <= from)
                    from = wide(p.first);
            }
            p.first = int16_t(from);
        }
        break;
    case 0x4800:
        clampChosen(int16_t(p.chosen - 1));
        if (p.chosen < p.first)
        {
            --p.first;
            --p.last;
        }
        break;
    case 0x5000:
        clampChosen(int16_t(p.chosen + 1));
        if (p.chosen > p.last)
        {
            ++p.first;
            ++p.last;
        }
        break;
    default:
        return 0;
    }
    point();
    return 2;
}

/* 0x464560's: drop list `at` laid out: open, its box as wide as its widest
 * line and its marks' room, its lines shown high -- above its art when wide,
 * at its right or left, else below and right of it; closed, the art's own
 * size.  No caller reads its result. */
int32_t dropLaidOut(App* app, u32 at)
{
    const int32_t gap = gameSettings(app).raceType == 3 ? 0x23 : 0xf;
    u32 chosenAt = 0;
    const int32_t lines = linesOf(app, item<DropItem>(app, at).listName, chosenAt);
    if (item<DropItem>(app, at).open != 0 && lines != 0)
    {
        widestLine(app, at, u32(lines));
        DropItem& d = item<DropItem>(app, at);
        const int16_t width = int16_t(d.boxWidth + gap + 5);
        d.boxHeight = int16_t((d.shown << 4) + 5);
        d.boxWidth = width;
        if (d.wide != 0)
        {
            d.boxTop = int16_t(d.y - d.boxHeight + 0xe);
            d.boxLeft = int16_t(d.x + (d.right != 0 ? 0xaa : 0xc8) - d.boxWidth);
        }
        else
        {
            d.boxTop = int16_t(d.y + 0x10);
            d.boxLeft = int16_t(d.x + 0x40);
        }
        return 0;
    }
    DropItem& d = item<DropItem>(app, at);
    if (d.wide != 0)
    {
        d.boxLeft = d.right != 0 ? d.x : int16_t(d.x + 0xa);
        d.boxWidth = 0xcf;
        d.boxHeight = 0x13;
        d.boxTop = int16_t(d.y + 0xc);
    }
    else
    {
        d.boxWidth = 0x101;
        d.boxHeight = 0x1f;
        d.boxLeft = d.x;
        d.boxTop = d.y;
    }
    return 0;
}

/* 0x462320's and 0x463de0's: a cascade's and a drop list's pass, their fields'
 * offsets handed on. */
int32_t cascadePassOf(App* app, u32 at)
{
    return cascadePassed<CascadeItem>(app, at);
}

int32_t dropListPassOf(App* app, u32 at)
{
    return cascadePassed<DropItem>(app, at);
}

}  // namespace buttons
}  // namespace port
}  // namespace nfs3hp
