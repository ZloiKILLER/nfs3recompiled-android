#include "native_frontend_cars.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "port.h"
#include "native_load_carmodels.h"
#include "crt.h"
#include "game_settings.h"
#include "native_frontend.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_glue.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_loop.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_appfiles.h"
#include "native_load_cardb.h"
#include "port_buttons.h"
#include "port_fields.h"
#include "port_loop.h"
#include "port_sound_music.h"
#include "port_text.h"
#include <SDL3/SDL.h>
#include <cstring>
#include <iterator>
#include <string>
#include "native_arena.h"

/* The screens a race's cars are chosen on, decompiled:
 *
 *   car1, car2   MENUS/CAR1.MNU and CAR2.MNU, each player's car: its colour,
 *                its showcase, the way to its tuning;
 *   opponent     OPPONENT.MNU, the opponents: how many, which car, traffic;
 *   cedbasic     CEDBASIC.MNU, a car's tuning: seven sliders, from the car
 *                screens (a player's own car) or a race's pause screens.
 *
 * Each is a row of the handler table at 0x555c48 -- as the screen opens, as it
 * closes, on every pass of the menu loop -- and their buttons and lists are
 * handed handlers of their own, here too, with the few functions only these
 * screens call.  The cars themselves -- their names, colours, showcases and
 * tuning records -- are the game's, called directly.
 *
 * The car screens and the track screen also hold a developer's recorder: with
 * bit 0x40 of the byte at 0x55eb2f it saves the turning car, or the track,
 * frame by frame to c:\NN\NNNN.tga (0x426870, 0x426b00).
 *
 * Each function a typed C++ function in frontend::cars (native_frontend_cars.h), its handlers run
 * through their IDs (menu_handlers_screens1.cpp) and handed to items as IDs (menu::id).  It calls the
 * other menu functions and the libraries' typed cores as C++. */
namespace nfs3hp
{

/* Port: the phone's keyboard, up while the game takes typing (nfs3hp_main.cpp,
 * the port's text entry change). */
void textEntry(bool taking);

namespace
{

using fe::Arena;
using fe::ArenaString;
using fe::Item;
using App = nfs::App;
using nfs::u32;

/* ---------------------------------------------------------------------------
 * What the screens share
 * ------------------------------------------------------------------------- */

/* An item's record. */
menu::Item& itemAt(App* app, u32 item)
{
    return port::record<menu::Item>(app, item);
}

constexpr nfs::u32 kInRace = 0x559234;          // the menus are a race's pause screens
constexpr std::uint32_t kHotPursuit = 3;

constexpr std::uint16_t kKeyEnter = 0x0d;
constexpr nfs::u32 kGoOn = 5;                   // to the selected button's nextmenu (0x44b230)
// The screen closes without fading out, and opens again (0x44b230).
constexpr nfs::u32 kReopen = 9;

constexpr std::uint32_t kFloat0_6 = 0x3f19999a;   // 0.6f

/* A greyed item, and greyed and hidden, the state and flags bytes as one
 * word. */
void grey(Item item, bool greyed)
{
    item.setDisabled(greyed);
}

void greyAndHide(Arena& arena, Item item, bool greyedAndHidden)
{
    menu::Item& record = itemAt(arena.app(), item.address());
    const std::uint16_t word = record.stateWord();
    record.setStateWord(std::uint16_t(greyedAndHidden ? word | menu::kGreyedAndHiddenWord
                                                      : word & ~menu::kGreyedAndHiddenWord));
}

bool inRace(const Arena& arena)
{
    return arena.dword(kInRace) != 0;
}

/* A key for an item, handed on to the widget's own handler: eax the item, edx the screen, ebx the
 * key.  A button's and a list's (menu::id::buttonKey, menu::id::dropListKey, the only ones handed
 * here), through their dispatch (menu_handlers.h). */
nfs::u32 passKey(Arena& arena, nfs::u32 handler, nfs::u32 item, nfs::u32 menu, std::uint16_t key)
{
    const nfs::u32 widened = nfs::u32(std::int32_t(std::int16_t(key)));
    return menu::onKey(arena.app(), handler, item, menu, widened);
}

/* ---------------------------------------------------------------------------
 * The music, back to the menus'
 * ------------------------------------------------------------------------- */

// Set while a music other than the menus' plays (a car's, 0x4104f0).
constexpr nfs::u32 kOtherMusic = 0x552594;
// The sound setting 6 plays no menu music.
constexpr std::uint32_t kNoMenuMusic = 6;
constexpr std::uint32_t kMenuTune = 0x16;

}  // namespace

/* 0x4104b0: as a car screen opens, the menus' music again if another plays. */
void frontend::cars::menuMusicBack(App* app)
{
    Arena arena(app);
    if (arena.dword(kOtherMusic) != 0)
    {
        arena.setDword(kOtherMusic, 0);
        if (gameSettings(arena).menuMusicAsked != kNoMenuMusic)
        {
            port::musicStopped(app);
            port::musicStarted(app, std::int32_t(kMenuTune),
                                                     std::int32_t(gameSettings(arena).menuMusicVolume), 0);
        }
    }
}

namespace
{

/* ---------------------------------------------------------------------------
 * The developer's recorder
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kDeveloperFlags = 0x55eb2f;  // byte
constexpr std::uint8_t kRecordFrames = 0x40;
// The 3D view ready to be recorded: the screen's model, the display.
constexpr nfs::u32 kModelReady = 0x564850;      // byte
constexpr nfs::u32 kDisplayReady = 0x564831;    // byte
// Where it stands: 0 not started; 1 and 2, the frames of a turn, one shot
// every other pass; 3 to 8 the next turns, with the view's flags.
constexpr nfs::u32 kRecordStep = 0x553038;
constexpr nfs::u32 kRecordTurn = 0x55302c;      // float: the model's turn, 1/32 a frame
constexpr nfs::u32 kRecordFrame = 0x5e10d0;     // 0 to 32 in a turn
constexpr nfs::u32 kRecordShot = 0x55303c;      // the next file's number in its hundred
constexpr nfs::u32 kRecordViewA = 0x553030;     // read by the 3D view
constexpr nfs::u32 kRecordViewB = 0x553034;
constexpr std::int32_t kFramesInTurn = 31;
constexpr double kTurnStep = 0.03125;             // at 0x536f94 and 0x536fac

constexpr ArenaString kCarFrameName{ 0x536f64, "c:\\%02d\\%04d.tga" };
constexpr ArenaString kTrackFrameName{ 0x536f78, "c:\\T%02d\\%04d.tga" };
constexpr ArenaString kCarFolderName{ 0x536f8c, "c:\\%02d" };
constexpr ArenaString kTrackFolderName{ 0x536f9c, "c:\\T%02d" };

/* sprintf's text of the format at `format` with `words`, made on the host (crt::host::format). */
std::string formatted(App* app, nfs::u32 format, const arena::Words& words)
{
    return crt::host::format(app, format, words);
}

/* 0x4267a0, 0x4267f0: the screen saved as the next frame, `first` and
 * on, in the folder of `folder`. */
nfs::u32 saveFrame(App* app, const ArenaString& format, nfs::u32 folder, nfs::u32 first)
{
    Arena arena(app);
    const nfs::u32 number = first + arena.dword(kRecordShot);
    const std::string name = formatted(app, format.address, arena::Words{folder, number});
    const nfs::u32 next = arena.dword(kRecordShot) + 1;
    arena.setDword(kRecordShot, next);
    frontend::appfiles::windowApply(app);
    frontend::eadisplay::host::bitmapSaveTga(app, name.c_str());
    return frontend::eadisplay::bitmapDrawToScreen(app);
}

}  // namespace

nfs::u32 frontend::cars::saveCarFrame(App* app, u32 folder, u32 first)
{
    return saveFrame(app, kCarFrameName, folder, first);
}

nfs::u32 frontend::cars::saveTrackFrame(App* app, u32 folder, u32 first)
{
    return saveFrame(app, kTrackFrameName, folder, first);
}

namespace
{

/* The turn moved on by a frame; true at its end. */
bool nextFrame(Arena& arena)
{
    const nfs::u32 frame = arena.dword(kRecordFrame) + 1;
    arena.setDword(kRecordFrame, frame);
    arena.setFloat(kRecordTurn, float(fp::add(nfs::Float(arena.floatAt(kRecordTurn)), nfs::Float(kTurnStep))));
    return std::int32_t(frame) > kFramesInTurn;
}

/* A turn's frame for player one's car, from the hundred `first`.  The
 * original hands the car's id lookup edx as it has it (100, 200 or 7) and the
 * id's number `first` in edx; neither takes it. */
nfs::u32 recordCarFrame(Arena& arena, nfs::u32 first)
{
    App* const app = arena.app();
    const nfs::u32 data = load::idOf(app, gameSettings(arena).players[0].car);
    const nfs::u32 folder = load::numberOf(app, data);
    return frontend::cars::saveCarFrame(app, folder, first);
}

bool recording(const Arena& arena)
{
    return (arena.byte(kDeveloperFlags) & kRecordFrames) != 0;
}

}  // namespace

/* 0x426870, on every pass of car1 and car2: player one's car turning,
 * three turns -- 100 on, 200 on with the view's first flag, 300 on with its
 * second -- a frame every other pass. */
nfs::u32 frontend::cars::recordCar(App* app)
{
    Arena arena(app);
    if (!recording(arena))
        return 0;
    const nfs::u32 step = arena.dword(kRecordStep);
    switch (step)
    {
    case 0:
    {
        if (arena.byte(kModelReady) == 0 || arena.byte(kDisplayReady) == 0)
            return step;
        arena.setDword(kRecordStep, 1);
        arena.setDword(kRecordTurn, 0);
        arena.setDword(kRecordViewA, 1);
        arena.setDword(kRecordFrame, 0);
        arena.setDword(kRecordShot, 0);
        arena.setDword(kRecordViewB, 0);
        // The original hands the id lookup 1 in edx, which it does not take.
        const nfs::u32 data = load::idOf(app, gameSettings(arena).players[0].car);
        const nfs::u32 folder = load::numberOf(app, data);
        const std::string name = formatted(app, kCarFolderName.address, arena::Words{folder});
        return crt::host::mkdir(arena.app(), name.c_str());
    }
    case 1:
    case 4:
    case 7:
        arena.setDword(kRecordStep, step + 1);
        return step;
    case 2:
    {
        arena.setDword(kRecordStep, 1);
        const nfs::u32 result = recordCarFrame(arena, 100);
        if (nextFrame(arena))
            arena.setDword(kRecordStep, 3);
        return result;
    }
    case 3:
    case 6:
        arena.setDword(kRecordViewA, 0);
        if (step == 6)
            arena.setDword(kRecordViewB, 1);
        arena.setDword(kRecordFrame, 0);
        arena.setDword(kRecordShot, 0);
        arena.setDword(kRecordStep, step + 1);
        arena.setDword(kRecordTurn, 0);
        return 0;
    case 5:
    {
        arena.setDword(kRecordStep, 4);
        const nfs::u32 result = recordCarFrame(arena, 200);
        if (nextFrame(arena))
        {
            arena.setDword(kRecordViewA, 1);
            arena.setDword(kRecordTurn, 0);
            arena.setDword(kRecordStep, 6);
        }
        return result;
    }
    case 8:
    {
        arena.setDword(kRecordStep, 7);
        const nfs::u32 result = recordCarFrame(arena, 300);
        if (nextFrame(arena))
        {
            arena.setDword(kRecordViewA, 1);
            arena.setDword(kRecordTurn, 0);
            arena.setDword(kRecordStep, 0);
        }
        return result;
    }
    default:
        return step;
    }
}

/* 0x426b00, on every pass of location: the track turning, one turn, a frame
 * every other pass, to c:\TNN. */
nfs::u32 frontend::cars::recordTrack(App* app)
{
    Arena arena(app);
    if (!recording(arena))
        return 0;
    const nfs::u32 step = arena.dword(kRecordStep);
    if (step == 0)
    {
        if (arena.byte(kModelReady) == 0 || arena.byte(kDisplayReady) == 0)
            return 0;
        arena.setDword(kRecordStep, 1);
        arena.setDword(kRecordViewA, 1);
        arena.setDword(kRecordTurn, 0);
        arena.setDword(kRecordFrame, 0);
        arena.setDword(kRecordShot, 0);
        arena.setDword(kRecordViewB, 0);
        const std::string name = formatted(app, kTrackFolderName.address, arena::Words{gameSettings(arena).track});
        return crt::host::mkdir(arena.app(), name.c_str());
    }
    if (step == 1)
    {
        arena.setDword(kRecordStep, 2);
        return step;
    }
    if (step != 2)
        return step;
    arena.setDword(kRecordStep, 1);
    nfs::u32 result = frontend::cars::saveTrackFrame(app, gameSettings(arena).track, 100);
    if (nextFrame(arena))
    {
        arena.setDword(kRecordStep, 0);
        result = 0;
    }
    return result;
}

namespace
{

/* ---------------------------------------------------------------------------
 * car1 and car2
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kTuningFor = 0x553048;       // who the tuning screen is for: 1 player one, 2 player two

#pragma pack(push, 1)
/* obj3d (menu::kObject3d), the car's 3D model: the byte that tells it its colours changed. */
struct Object3dItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::uint8_t unknown3c[0xb3 - 0x3c];
    std::uint8_t coloursChanged;  // 0xb3
    std::uint8_t tail[0xbc - 0xb4];
};
#pragma pack(pop)
static_assert(sizeof(Object3dItem) == menu::kItemSize && offsetof(Object3dItem, coloursChanged) == 0xb3,
              "a 3D model's item");

constexpr std::uint32_t kPlayer1CarTitle = 0x1aa;  // two players on this machine
constexpr std::uint32_t kYourCarTitle = 0x102;

/* A player's screen: its car, its codelinks and the handlers it hands out. */
struct CarScreen
{
    std::uint32_t player;
    ArenaString edit;            // CE_EDITPn, to the tuning
    ArenaString model;           // CAR_SELECT_OBJ3DPn
    ArenaString colours;         // CAR_COLOR_SELECT_Pn
    menu::ButtonClickId editClicked;
    menu::ButtonClickId colourClicked;
};

constexpr ArenaString kPlayerCarTitle{ 0x537010, "playerCarTitle" };
constexpr ArenaString kColourButton{ 0x537020, "CAR_COLOR_CHANGE_BUTTON" };
constexpr ArenaString kDownload{ 0x537038, "CAR_DOWNLOAD" };
constexpr ArenaString kHideThis{ 0x537048, "hidethis" };
constexpr ArenaString kShowcase{ 0x537054, "showcase" };
constexpr ArenaString kCompare{ 0x53706c, "compare" };

constexpr CarScreen kCar1{ 0, { 0x537004, "CE_EDITP1" }, { 0x536fb4, "CAR_SELECT_OBJ3DP1" },
                           { 0x536fc8, "CAR_COLOR_SELECT_P1" }, menu::id::car1EditClicked,
                           menu::id::car1ColourClicked };
constexpr CarScreen kCar2{ 1, { 0x537060, "CE_EDITP2" }, { 0x536fdc, "CAR_SELECT_OBJ3DP2" },
                           { 0x536ff0, "CAR_COLOR_SELECT_P2" }, menu::id::car2EditClicked,
                           menu::id::car2ColourClicked };

/* The tuning button: not in a network race, nor in a series. */
void fitEditButton(Arena& arena, nfs::u32 menu, const CarScreen& screen)
{
    if (Item edit = fe::findItem(arena, menu, screen.edit))
    {
        const std::uint32_t type = gameSettings(arena).raceType;
        if (std::int32_t(gameSettings(arena).playMode) > 1 || type == 1 || type == 2)
            grey(edit, true);
        else
            edit.setOnClick(screen.editClicked);
    }
}

/* The showcase's button, for a car that has one. */
void fitShowcase(Arena& arena, nfs::u32 menu, const CarScreen& screen)
{
    if (Item showcase = fe::findItem(arena, menu, kShowcase))
        grey(showcase, frontend::menuawards::carArtExists(arena.app(),
                                                                 gameSettings(arena).players[screen.player].car)
                           == 0);
}

}  // namespace

/* 0x426d60, car1 as it opens. */
nfs::u32 frontend::cars::car1Enter(App* app, u32 menu)
{
    Arena arena(app);
    frontend::cars::menuMusicBack(app);
    fitEditButton(arena, menu, kCar1);
    if (Item title = fe::findItem(arena, menu, kPlayerCarTitle))
        title.setText(fe::text(arena, gameSettings(arena).playMode == 1 ? kPlayer1CarTitle : kYourCarTitle));
    if (Item colour = fe::findItem(arena, menu, kColourButton))
        colour.setOnClick(kCar1.colourClicked);
    // Port: Download Car hidden, as hidethis is -- there is nothing left to
    // download (the port's hidden download change); the original gives it its
    // click, menu::id::setupWebSiteClicked.
    if (Item download = fe::findItem(arena, menu, kDownload))
        download.setHidden(true);
    if (Item hidden = fe::findItem(arena, menu, kHideThis))
        hidden.setHidden(true);
    return 0;
}

/* 0x426ef0, car2 as it opens. */
nfs::u32 frontend::cars::car2Enter(App* app, u32 menu)
{
    Arena arena(app);
    frontend::cars::menuMusicBack(app);
    fitEditButton(arena, menu, kCar2);
    if (Item colour = fe::findItem(arena, menu, kColourButton))
        colour.setOnClick(kCar2.colourClicked);
    fitShowcase(arena, menu, kCar2);
    return 0;
}

namespace
{

/* Whether a car's colour can be changed: it has more than one. */
bool oneColour(Arena& arena, std::uint32_t player)
{
    App* const app = arena.app();
    const nfs::u32 car = gameSettings(arena).players[player].car;
    return load::policeFlag(app, car) != 0
           || port::fields::colourCount(app, car) == 1;
}

/* 0x426e20, 0x426f80: car1's and car2's every pass. */
nfs::u32 onCarFrame(App* app, nfs::u32 menu, const CarScreen& screen)
{
    Arena arena(app);
    frontend::cars::recordCar(app);
    fitShowcase(arena, menu, screen);
    if (Item colours = fe::findItem(arena, menu, screen.colours))
        greyAndHide(arena, colours, oneColour(arena, screen.player));
    if (Item button = fe::findItem(arena, menu, kColourButton))
        grey(button, oneColour(arena, screen.player));
    return 0;
}

/* 0x426c20, 0x426c40: CE_EDITPn clicked, the tuning for its player. */
nfs::u32 onEditClicked(App* app, nfs::u32 player)
{
    Arena arena(app);
    arena.setDword(kTuningFor, player);
    return kGoOn;
}

/* 0x426c60, 0x426ce0: the colour button clicked, the car's next colour,
 * the model and the list told. */
nfs::u32 onColourClicked(App* app, const CarScreen& screen)
{
    Arena arena(app);
    const std::int32_t player = std::int32_t(screen.player);
    const auto car = [&] { return gameSettings(arena).players[screen.player].car; };
    const std::int32_t colour = port::fields::chosenColour(app, car(), player);
    const std::int32_t count = port::fields::colourCount(app, car());
    if (colour >= 0 && count > 0)
    {
        const std::int32_t next = (colour + 1) % count;
        port::fields::colourSet(app, car(), player, next);
        const auto currentMenu = [&] { return port::loop::currentMenuOf(app); };
        if (Item model = fe::findItem(arena, currentMenu(), screen.model))
            port::record<Object3dItem>(app, model.address()).coloursChanged = 1;
        if (Item colours = fe::findItem(arena, currentMenu(), screen.colours))
            port::fields::listRefreshed(app, colours.address());
    }
    return fe::kDialogHandled;
}

}  // namespace

nfs::u32 frontend::cars::car1Frame(App* app, u32 menu)
{
    return onCarFrame(app, menu, kCar1);
}

nfs::u32 frontend::cars::car2Frame(App* app, u32 menu)
{
    return onCarFrame(app, menu, kCar2);
}

nfs::u32 frontend::cars::car1EditClicked(App* app)
{
    return onEditClicked(app, 1);
}

nfs::u32 frontend::cars::car2EditClicked(App* app)
{
    return onEditClicked(app, 2);
}

nfs::u32 frontend::cars::car1ColourClicked(App* app)
{
    return onColourClicked(app, kCar1);
}

nfs::u32 frontend::cars::car2ColourClicked(App* app)
{
    return onColourClicked(app, kCar2);
}

namespace
{

/* ---------------------------------------------------------------------------
 * opponent
 * ------------------------------------------------------------------------- */

/* The opponents: 1 to 3 the number of them, 0 none; past 3 every one is the
 * same car, the setting less 4. */
constexpr std::int32_t kOpponentCarBase = 4;
// The number of opponents the screen's art was laid out for.
constexpr nfs::u32 kOpponentsShown = 0x553040;

// The art: the opponents' picture, opp1.qfs to opp4.qfs -- the number written
// into the game's own string -- or the car's.
constexpr nfs::u32 kOpponentPicture = 0x537090;  // "oppN.qfs", N at +3
constexpr ArenaString kCarPicture{ 0x537084, "carbg.qfs" };

constexpr ArenaString kBack{ 0x537074, "back" };
constexpr ArenaString kMask{ 0x53707c, "mask" };
constexpr ArenaString kTrafficButton{ 0x53709c, "TRAFFIC_BUTTON" };
constexpr ArenaString kTrafficList{ 0x5370ac, "TRAFFIC_CASCADE" };
constexpr ArenaString kOpponentCount{ 0x5370bc, "OPPNUM" };
constexpr ArenaString kOpponentCountList{ 0x5370c4, "OPPNUM_CASCADE" };

/* The number of opponents, 0 for one car. */
std::int32_t opponentCount(const Arena& arena)
{
    const std::int32_t opponents = std::int32_t(gameSettings(arena).opponentClass);
    return opponents > 3 || opponents == 0 ? 0 : opponents;
}

}  // namespace

/* 0x427050: the showcase and the comparison, for one car. */
nfs::u32 frontend::cars::opponentFitCar(App* app, u32 menu)
{
    Arena arena(app);
    if (Item showcase = fe::findItem(arena, menu, kShowcase))
    {
        const std::int32_t opponents = std::int32_t(gameSettings(arena).opponentClass);
        if (opponents > 3)
            grey(showcase, frontend::menuawards::carArtExists(app, nfs::u32(opponents - kOpponentCarBase))
                               == 0);
        else
            grey(showcase, true);
    }
    Item compare = fe::findItem(arena, menu, kCompare);
    if (compare)
        grey(compare, std::int32_t(gameSettings(arena).opponentClass) <= 3);
    return compare.address();
}

/* 0x4270c0: the background and its mask, the opponents' picture or the
 * car's. */
void frontend::cars::opponentFitArt(App* app, u32 menu)
{
    Arena arena(app);
    const nfs::u32 back = fe::findItem(arena, menu, kBack).address();
    const nfs::u32 mask = fe::findItem(arena, menu, kMask).address();
    // Both are images, looked at whether found or not (an item 0 is the game's memory at 0, as its code has it).
    menu::ImageItem& backImage = port::record<menu::ImageItem>(app, back);
    menu::ImageItem& maskImage = port::record<menu::ImageItem>(app, mask);
    const std::int32_t opponents = std::int32_t(gameSettings(arena).opponentClass);
    if (opponents > 3 || opponents == 0)
    {
        backImage.y = 0;
        backImage.priority = 0xc;
        backImage.file = kCarPicture.address;
        backImage.x = 0;
        maskImage.x = 0x89;
        maskImage.y = 0x4a;
        maskImage.priority = 9;
        maskImage.file = kCarPicture.address;
        return;
    }
    const std::uint8_t digit = std::uint8_t(std::uint8_t(gameSettings(arena).opponentClass) + '0');
    arena.setByte(kOpponentPicture + 3, digit);
    // With the bonus car three opponents look like four.
    if (opponents == 3 && frontend::menuscreens::creditsHaveBonusCar(app) != 0)
        arena.setByte(kOpponentPicture + 3, '4');
    backImage.y = 0;
    backImage.priority = 9;
    backImage.x = 0x89;
    backImage.file = kOpponentPicture;
    maskImage.x = 0;
    maskImage.y = 0;
    maskImage.priority = 0xc;
    maskImage.file = kOpponentPicture;
}

/* 0x4272a0, opponent as it opens. */
nfs::u32 frontend::cars::opponentEnter(App* app, u32 menu)
{
    Arena arena(app);
    frontend::cars::opponentFitArt(app, menu);
    arena.setDword(kOpponentsShown, nfs::u32(opponentCount(arena)));
    frontend::cars::opponentFitCar(app, menu);
    return 0;
}

/* 0x427190, opponent on every pass: traffic only in a single race that has
 * it, the number of opponents not in Hot Pursuit; a change of the number
 * opens the screen again, for its art. */
nfs::u32 frontend::cars::opponentFrame(App* app, u32 menu)
{
    Arena arena(app);
    frontend::cars::menuMusicBack(app);
    auto trafficOff = [&]() {
        return gameSettings(arena).raceType != 0 || gameSettings(arena).trafficLevel == 2;
    };
    if (Item button = fe::findItem(arena, menu, kTrafficButton))
    {
        if (gameSettings(arena).raceType != kHotPursuit)
            grey(button, trafficOff());
    }
    if (Item list = fe::findItem(arena, menu, kTrafficList))
    {
        if (gameSettings(arena).raceType != kHotPursuit)
            greyAndHide(arena, list, trafficOff());
    }
    if (Item count = fe::findItem(arena, menu, kOpponentCount))
        grey(count, gameSettings(arena).raceType == kHotPursuit);
    if (Item list = fe::findItem(arena, menu, kOpponentCountList))
        greyAndHide(arena, list, gameSettings(arena).raceType == kHotPursuit);
    frontend::cars::opponentFitCar(app, menu);
    return nfs::u32(opponentCount(arena)) != arena.dword(kOpponentsShown) ? kReopen : 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * cedbasic: a car's tuning
 * ------------------------------------------------------------------------- */

/* Seven settings, each a float between its least and its most, edited as the
 * screen's sliders (0 to 1) show them.  The player's own are the game's
 * (0x4dc550, a record for each player); a car with none has the defaults. */
constexpr std::uint32_t kSettings = 7;
constexpr nfs::u32 kTuning = 0x5e10e0;           // the settings edited
constexpr nfs::u32 kTuningDefaults = 0x55d024;
constexpr nfs::u32 kTuningMost = 0x55d040;
constexpr nfs::u32 kTuningLeast = 0x55d05c;
constexpr nfs::u32 kTuningShown = 0x5e10fc;      // the sliders as the screen opened
constexpr std::uint32_t kTuningBytes = 0x1c;

/* The advanced tuning, cedadv's: 50 records of 0x30 bytes, the one edited and
 * each player's own. */
constexpr nfs::u32 kAdvancedEdited = 0x8b9b60;
constexpr nfs::u32 kAdvancedPlayer1 = 0x8b9200;
constexpr nfs::u32 kAdvancedPlayer2 = 0x8b88a0;
constexpr std::uint32_t kAdvancedRecords = 50;
constexpr nfs::u32 kAdvancedRecordSize = 0x30;

// The player whose car is tuned: kPlayer1Car or kPlayer2Car.
constexpr nfs::u32 kTunedPlayer = 0x55304c;
constexpr nfs::u32 kTuningForLast = 0x553044;    // kTuningFor as the screen last opened
constexpr nfs::u32 kTuningMenu = 0x553050;
// The question before the defaults: its line and two buttons.
constexpr nfs::u32 kDefaultsLines = 0x553054;
constexpr nfs::u32 kDefaultsButtons = 0x553058;
constexpr std::uint32_t kDefaultsQuestion = 0x1e9;
constexpr std::uint32_t kYes = 0xc4;
constexpr std::uint32_t kNo = 0xc5;
// The lists of cars CE_SLCT_CAR shows, by their names.
constexpr nfs::u32 kCarsList = 0x553060;         // "cars"
constexpr nfs::u32 kCars2List = 0x553065;        // "car2"

constexpr ArenaString kSettingCodelinks[kSettings] = {
    { 0x5370d4, "CE_ENGINETUNE" }, { 0x5370e4, "CE_BRAKEBAL" }, { 0x5370f0, "CE_STEERINGSPD" },
    { 0x537100, "CE_BGRRATS" },    { 0x53710c, "CE_SUSPENSION" }, { 0x53711c, "CE_AERODYN" },
    { 0x537128, "CE_TIRES" },
};
constexpr ArenaString kDone{ 0x537134, "CEB_DONE" };
constexpr ArenaString kCancel{ 0x537140, "CEB_CANCEL" };
constexpr ArenaString kRaceNow{ 0x53714c, "racenow" };
constexpr ArenaString kExitProgram{ 0x537154, "exitprogram" };
constexpr ArenaString kOptionsNow{ 0x537160, "optionsnow" };
constexpr ArenaString kCarList{ 0x53716c, "CE_SLCT_CAR" };
constexpr ArenaString kDefaults{ 0x537178, "CEB_DEFAULT" };
constexpr ArenaString kAdvanced{ 0x537184, "CEB_GOTOADVANCED" };

constexpr menu::SliderMovedId kSettingMoved[kSettings] = {
    menu::id::tuningEngineMoved,     menu::id::tuningBrakesMoved, menu::id::tuningSteeringMoved,
    menu::id::tuningGearsMoved,      menu::id::tuningSuspensionMoved, menu::id::tuningAeroMoved,
    menu::id::tuningTiresMoved,
};

/* The tuned player's record of the advanced tuning, 0 for neither. */
nfs::u32 advancedOf(const Arena& arena)
{
    const nfs::u32 player = arena.dword(kTunedPlayer);
    return player == SETTINGS_ADDRESS(players[0].car) ? kAdvancedPlayer1 : player == SETTINGS_ADDRESS(players[1].car) ? kAdvancedPlayer2 : 0;
}

/* The car tuned. */
nfs::u32 tunedCar(const Arena& arena)
{
    return placeAt<nfs::u32>(arena.app(), arena.dword(kTunedPlayer));
}

/* The player's tuning record for a car, 0 for none. */
nfs::u32 playerTuning(Arena& arena, nfs::u32 car)
{
    nfs::u32 data = 0;
    if (load::recordAt(arena.app(), car) != 0)
        data = load::idOf(arena.app(), car);
    if (data == 0)
        return 0;
    const nfs::u32 player = arena.dword(kTunedPlayer);
    if (player == SETTINGS_ADDRESS(players[0].car))
        return frontend::raceloading::tuningOf(arena.app(), 0u, data);
    if (player == SETTINGS_ADDRESS(players[1].car))
        return frontend::raceloading::tuningOf(arena.app(), 1u, data);
    return 0;
}

/* `count` bytes, a dword at a time, as rep movsd copies them. */
void copyDwords(Arena& arena, nfs::u32 to, nfs::u32 from, std::uint32_t count)
{
    arena.copyDwords(to, from, (count + 3) / 4);
}

}  // namespace

/* 0x4272f0: a car's tuning to edit, the player's or the defaults. */
nfs::u32 frontend::cars::loadTuning(App* app, u32 car)
{
    Arena arena(app);
    nfs::u32 from = playerTuning(arena, car);
    if (from == 0)
        from = kTuningDefaults;
    copyDwords(arena, kTuning, from, kTuningBytes);
    return kTuningBytes;
}

/* 0x427370: the tuning edited, to the player's record for a car. */
nfs::u32 frontend::cars::saveTuning(App* app, u32 car)
{
    Arena arena(app);
    nfs::u32 data = 0;
    if (load::recordAt(app, car) != 0)
        data = load::idOf(app, car);
    if (data == 0)
        return 0;
    const nfs::u32 player = arena.dword(kTunedPlayer);
    nfs::u32 to = 0;
    if (player == SETTINGS_ADDRESS(players[0].car))
        to = frontend::raceloading::tuningOf(app, 0u, data);
    else if (player == SETTINGS_ADDRESS(players[1].car))
        to = frontend::raceloading::tuningOf(app, 1u, data);
    else
        return data;
    if (to == 0)
        return 0;
    copyDwords(arena, to, kTuning, kTuningBytes);
    return kTuningBytes;
}

namespace
{

/* What jbe reads after fcom a, b: a not above b, or unordered. */
bool notAbove(Arena& arena, const nfs::Float& a, const nfs::Float& b)
{
    return !(a > b);
}

/* fcom a, b and fnstsw: the status word's condition bits (c0 below or unordered, c2 unordered, c3
 * equal or unordered); the rest of the word is as the x87 starts with it. */
std::uint16_t compareStatusWord(const nfs::Float& a, const nfs::Float& b)
{
    if (a == b)
        return 0x4000;
    if (a > b)
        return 0;
    if (a < b)
        return 0x0100;
    return 0x4500;
}

/* 0x4273e0 and the six after it: a setting's slider moved, the setting
 * from its least to its most. */
nfs::u32 onSettingMoved(App* app, nfs::u32 item, std::uint32_t setting)
{
    Arena arena(app);
    const float least = arena.floatAt(kTuningLeast + 4 * setting);
    const float most = arena.floatAt(kTuningMost + 4 * setting);
    const float range = float(fp::sub(nfs::Float(most), nfs::Float(least)));
    const nfs::Float slider = frontend::glue::sliderValue(app, item, 0);
    const float value = float(fp::add(fp::mul(slider, nfs::Float(range)), nfs::Float(least)));
    const float atLeast = notAbove(arena, nfs::Float(least), nfs::Float(value)) ? value : least;
    float result;
    if (!notAbove(arena, nfs::Float(atLeast), nfs::Float(most)))
        result = most;
    else
        result = notAbove(arena, nfs::Float(least), nfs::Float(value)) ? value : least;
    arena.setFloat(kTuning + 4 * setting, result);
    nfs::u32 bits;
    std::memcpy(&bits, &result, 4);
    return bits;
}

}  // namespace

nfs::u32 frontend::cars::engineMoved(App* app, u32 item)
{
    return onSettingMoved(app, item, 0);
}

nfs::u32 frontend::cars::brakesMoved(App* app, u32 item)
{
    return onSettingMoved(app, item, 1);
}

nfs::u32 frontend::cars::steeringMoved(App* app, u32 item)
{
    return onSettingMoved(app, item, 2);
}

nfs::u32 frontend::cars::gearsMoved(App* app, u32 item)
{
    return onSettingMoved(app, item, 3);
}

nfs::u32 frontend::cars::suspensionMoved(App* app, u32 item)
{
    return onSettingMoved(app, item, 4);
}

nfs::u32 frontend::cars::aeroMoved(App* app, u32 item)
{
    return onSettingMoved(app, item, 5);
}

nfs::u32 frontend::cars::tiresMoved(App* app, u32 item)
{
    return onSettingMoved(app, item, 6);
}

/* 0x4277d0: the sliders set to the settings. */
void frontend::cars::setSliders(App* app, u32 menu)
{
    Arena arena(app);
    if (menu == 0)
        return;
    for (std::uint32_t i = 0; i < kSettings; ++i)
    {
        Item slider = fe::findItem(arena, menu, kSettingCodelinks[i]);
        if (!slider)
            continue;
        const nfs::Float least = nfs::Float(arena.floatAt(kTuningLeast + 4 * i));
        const nfs::Float above = fp::sub(nfs::Float(arena.floatAt(kTuning + 4 * i)), least);
        const nfs::Float range = fp::sub(nfs::Float(arena.floatAt(kTuningMost + 4 * i)), least);
        const float value = float(fp::div(above, range));
        nfs::u32 bits;
        std::memcpy(&bits, &value, 4);
        port::fields::sliderSetValueOf(app, slider.address(), bits, 0);
    }
}

/* 0x4279b0: the sliders as they stand, kept to tell a change by. */
void frontend::cars::rememberSliders(App* app, u32 menu)
{
    Arena arena(app);
    if (menu == 0)
        return;
    for (std::uint32_t i = 0; i < kSettings; ++i)
        arena.setDword(kTuningShown + 4 * i, 0);
    for (std::uint32_t i = 0; i < kSettings; ++i)
    {
        Item slider = fe::findItem(arena, menu, kSettingCodelinks[i]);
        if (!slider)
            continue;
        const double value = frontend::glue::sliderValue(app, slider.address(), 0);
        arena.setFloat(kTuningShown + 4 * i, float(value));
    }
}

/* 0x427ac0: whether a slider moved since kTuningShown, 1 or 0.  The first
 * slider missing counts as moved; the others are looked at while none has. */
nfs::u32 frontend::cars::slidersMoved(App* app, u32 menu)
{
    Arena arena(app);
    if (menu == 0)
        return 1;
    std::uint8_t moved = 1;
    for (std::uint32_t i = 0; i < kSettings; ++i)
    {
        if (i > 0 && moved != 0)
            break;
        Item slider = fe::findItem(arena, menu, kSettingCodelinks[i]);
        if (!slider)
            continue;
        const nfs::Float value = frontend::glue::sliderValue(app, slider.address(), 0);
        const std::uint16_t status = compareStatusWord(value, nfs::Float(arena.floatAt(kTuningShown + 4 * i)));
        moved = (status & 0x4000) != 0 ? 0 : 1;
    }
    return moved;
}

/* 0x427c20: each slider told where its moves go, set to its setting and
 * remembered. */
nfs::u32 frontend::cars::bindSliders(App* app, u32 menu)
{
    Arena arena(app);
    for (std::uint32_t i = 0; i < kSettings; ++i)
    {
        if (Item slider = fe::findItem(arena, menu, kSettingCodelinks[i]))
        {
            frontend::glue::sliderSetOnMove(app, slider.address(), kSettingMoved[i]);
        }
    }
    frontend::cars::setSliders(app, menu);
    frontend::cars::rememberSliders(app, menu);
    return 0;
}

/* 0x427d00: the advanced tuning edited back to the player's own, when the
 * player has one; 0xe when not. */
nfs::u32 frontend::cars::loadAdvanced(App* app)
{
    Arena arena(app);
    textEntry(false);   // Port: as the port's text entry change has the original
    const nfs::u32 player = arena.dword(kTunedPlayer);
    nfs::u32 has = 0;
    if (player == SETTINGS_ADDRESS(players[0].car))
        has = load::specsSavedOf(app, 0);
    else if (player == SETTINGS_ADDRESS(players[1].car))
        has = load::specsSavedOf(app, 1);
    if (has == 0)
        return 0xe;
    if (const nfs::u32 own = advancedOf(arena))
        frontend::cars::copyAdvanced(app, kAdvancedEdited, own);
    return 0;
}

/* 0x427d80, the defaults question answered: Yes puts the defaults back. */
nfs::u32 frontend::cars::defaultsAnswered(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    if (answer != fe::kDialogEnter)
        return 0;
    if (fe::dialogFocus(arena) == 0)
    {
        for (std::uint32_t i = 0; i < kSettings; ++i)
            arena.setFloat(kTuning + 4 * i, float(nfs::Float(arena.floatAt(kTuningDefaults + 4 * i))));
        frontend::cars::setSliders(app, arena.dword(kTuningMenu));
    }
    if (close != 0)
        arena.setByte(close, 1);
    return fe::kDialogHandled;
}

namespace
{

/* 0x427e10 (CEB_DONE, and racenow, exitprogram, optionsnow) and 0x427ea0
 * (CEB_CANCEL): Enter keeps the sliders' tuning when they moved.  Done takes
 * the player's own advanced tuning back into the one edited, when they
 * differ; Cancel keeps the one edited as the player's. */
nfs::u32 onLeaveTuningKey(App* app, nfs::u32 item, nfs::u32 menu, std::uint16_t key, bool done)
{
    namespace cars = frontend::cars;
    Arena arena(app);
    if (!done)
        textEntry(false);   // Port: as the port's text entry change has the original
    if (key == kKeyEnter)
    {
        if ((frontend::cars::slidersMoved(app, menu) & 0xff) != 0)
            frontend::cars::saveTuning(app, tunedCar(arena));
        if (const nfs::u32 own = advancedOf(arena))
        {
            if ((frontend::cars::advancedDiffers(app, own, kAdvancedEdited) & 0xff) != 0)
            {
                if (done)
                    frontend::cars::loadAdvanced(app);
                else
                    frontend::cars::copyAdvanced(app, own, kAdvancedEdited);
            }
        }
    }
    // Through its ID: what it leaves in ebx and edx this leaves too.
    return passKey(arena, menu::id::buttonKey, item, menu, key);
}

}  // namespace

nfs::u32 frontend::cars::doneKey(App* app, u32 item, u32 menu, u32 key)
{
    return onLeaveTuningKey(app, item, menu, std::uint16_t(key), true);
}

nfs::u32 frontend::cars::cancelKey(App* app, u32 item, u32 menu, u32 key)
{
    return onLeaveTuningKey(app, item, menu, std::uint16_t(key), false);
}

/* 0x427f40, CE_SLCT_CAR's key: another car chosen, the old one's tuning
 * kept if the sliders moved, the new one's loaded. */
nfs::u32 frontend::cars::carListKey(App* app, u32 item, u32 menu, u32 keyCode)
{
    const std::uint16_t key = std::uint16_t(keyCode);
    Arena arena(app);
    // The original hands it 0x1d in edx too, which it does not take but leaves: edx as this goes back
    // without a key passed on.
    if (frontend::loop::shownNow(app, item) == 0)
        return 0;
    const nfs::u32 was = tunedCar(arena);
    const nfs::u32 result = passKey(arena, menu::id::dropListKey, item, menu, key);
    if (was != tunedCar(arena))
    {
        if ((frontend::cars::slidersMoved(app, menu) & 0xff) != 0)
            frontend::cars::saveTuning(app, was);
        frontend::cars::loadTuning(app, tunedCar(arena));
        frontend::cars::bindSliders(app, menu);
    }
    return result;
}

/* 0x427fb0, CEB_DEFAULT's key: Enter asks first, No highlighted. */
nfs::u32 frontend::cars::defaultsKey(App* app, u32 item, u32 menu, u32 keyCode)
{
    const std::uint16_t key = std::uint16_t(keyCode);
    Arena arena(app);
    if (key != kKeyEnter || item == 0 || menu == 0)
        return 0;
    arena.setDword(kDefaultsLines, fe::text(arena, kDefaultsQuestion));
    arena.setDword(kDefaultsButtons, fe::text(arena, kYes));
    arena.setDword(kDefaultsButtons + 4, fe::text(arena, kNo));
    fe::Question question;
    question.lineCount = 1;
    question.lines = kDefaultsLines;
    question.buttonCount = 2;
    question.buttons = kDefaultsButtons;
    question.buttonHelp = 0;
    question.focus = 1;
    question.column = 0;
    question.callback = menu::id::tuningDefaultsAnswered;
    fe::openQuestion(arena, question);
    return fe::kDialogHandled;
}

/* 0x428020: CEB_DONE and CEB_CANCEL their keys, both or neither. */
nfs::u32 frontend::cars::bindDoneCancel(App* app, u32 menu)
{
    Arena arena(app);
    textEntry(true);   // Port: as the port's text entry change has the original
    if (menu == 0)
        return 0;
    Item done = fe::findItem(arena, menu, kDone);
    Item cancel = fe::findItem(arena, menu, kCancel);
    if (done && cancel)
    {
        itemAt(app, done.address()).onKey = menu::id::tuningDoneKey;
        itemAt(app, cancel.address()).onKey = menu::id::tuningCancelKey;
    }
    return cancel.address();
}

/* 0x428060: the screen fitted to whom it is for -- player one's car (1),
 * player two's (2), or 3: the way out of the menus and the list of cars shown
 * only in the first two; nothing of it in a race. */
nfs::u32 frontend::cars::fitTuningButtons(App* app, u32 menu, u32 tuningFor)
{
    Arena arena(app);
    if (menu == 0)
        return 0;
    frontend::cars::bindDoneCancel(app, menu);
    Item race = fe::findItem(arena, menu, kRaceNow);
    Item exit = fe::findItem(arena, menu, kExitProgram);
    Item options = fe::findItem(arena, menu, kOptionsNow);
    Item list = fe::findItem(arena, menu, kCarList);
    if (race && exit && options)
    {
        for (Item item : { race, exit, options })
            itemAt(app, item.address()).onKey = menu::id::tuningDoneKey;
        const bool shown = tuningFor == 1 || tuningFor == 2;
        for (Item item : { race, exit, options })
            item.setHidden(!shown);
        if (inRace(arena))
        {
            for (Item item : { race, exit, options })
                item.setHidden(true);
        }
    }
    if (list)
    {
        menu::DropItem& cars = port::record<menu::DropItem>(app, list.address());
        if (tuningFor >= 1 && tuningFor <= 3)
        {
            cars.onKey = menu::id::carListKey;
            cars.listName = tuningFor == 2 ? kCars2List : kCarsList;
            cars.flags = std::uint8_t(tuningFor == 3 ? cars.flags | menu::kHidden : cars.flags & ~menu::kHidden);
        }
        if (inRace(arena))
            list.setHidden(true);
    }
    return list.address();
}

/* 0x4281e0: the tuning screen made ready: whose car, the advanced tuning
 * to edit from the player's own, the settings loaded.  1 when it has no one
 * to tune for. */
nfs::u32 frontend::cars::prepareTuning(App* app, u32 menu)
{
    Arena arena(app);
    arena.setDword(kTuningMenu, menu);
    auto forPlayer = [&](nfs::u32 player, nfs::u32 own) {
        arena.setDword(kTunedPlayer, player);
        frontend::cars::copyAdvanced(app, kAdvancedEdited, own);
    };
    switch (arena.dword(kTuningFor))
    {
    case 1:
        forPlayer(SETTINGS_ADDRESS(players[0].car), kAdvancedPlayer1);
        arena.setDword(kTuningForLast, 1);
        break;
    case 2:
        forPlayer(SETTINGS_ADDRESS(players[1].car), kAdvancedPlayer2);
        arena.setDword(kTuningForLast, 2);
        break;
    case 3:
        forPlayer(SETTINGS_ADDRESS(players[0].car), kAdvancedPlayer1);
        arena.setDword(kTuningForLast, 3);
        break;
    case 4:
        break;
    default:
    {
        // Back from cedadv: whom it was for last.
        const nfs::u32 last = arena.dword(kTuningForLast);
        if (last == 1 || last == 3)
            forPlayer(SETTINGS_ADDRESS(players[0].car), kAdvancedPlayer1);
        else if (last == 2)
            forPlayer(SETTINGS_ADDRESS(players[1].car), kAdvancedPlayer2);
        else
            return 1;
        arena.setDword(kTuningFor, arena.dword(kTuningForLast));
        break;
    }
    }
    frontend::cars::loadTuning(app, tunedCar(arena));
    if (inRace(arena))
    {
        // The shade the original pushes (the dimming puts a race's own there).
        nfs::u32 shade = kFloat0_6;
        port::text::host::dimmed(app, shade);
    }
    const nfs::u32 tuningFor = arena.dword(kTuningFor);
    if (tuningFor >= 1 && tuningFor <= 3)
    {
        frontend::cars::fitTuningButtons(app, menu, tuningFor);
        return 0;
    }
    return tuningFor == 4 ? 0 : 1;
}

/* 0x428360, cedbasic as it opens. */
nfs::u32 frontend::cars::tuningEnter(App* app, u32 menu)
{
    Arena arena(app);
    nfs::u32 result = frontend::cars::prepareTuning(app, menu);
    if (result != 0)
        return result;
    if (Item defaults = fe::findItem(arena, menu, kDefaults))
        itemAt(app, defaults.address()).onKey = menu::id::tuningDefaultsKey;
    result = frontend::cars::bindSliders(app, menu);
    if (Item advanced = fe::findItem(arena, menu, kAdvanced))
        advanced.setHidden(true);
    return result;
}

/* 0x4283b0: no one to tune for any more. */
nfs::u32 frontend::cars::tuningExit(App* app)
{
    Arena arena(app);
    arena.setDword(kTuningFor, 0);
    return 0;
}

/* 0x4dcaf0: whether two advanced tunings differ, in al: memcmp's answer
 * for the first record that does, its sign in eax. */
nfs::u32 frontend::cars::advancedDiffers(App* app, u32 a, u32 b)
{
    Arena arena(app);
    if (a == 0 || b == 0)
    {
        return a & 0xffff0000;
    }
    for (std::uint32_t i = 0; i < kAdvancedRecords; ++i)
    {
        const nfs::u32 offset = kAdvancedRecordSize * i;
        for (nfs::u32 j = 0; j < kAdvancedRecordSize; ++j)
        {
            const std::uint8_t x = arena.byte(a + offset + j);
            const std::uint8_t y = arena.byte(b + offset + j);
            if (x != y)
            {
                return x < y ? 0xffffff01 : 0x00000001;
            }
        }
    }
    return 0;
}

/* 0x4dcb60: one advanced tuning copied over another. */
nfs::u32 frontend::cars::copyAdvanced(App* app, u32 to, u32 from)
{
    Arena arena(app);
    if (to == 0 || from == 0)
        return to;
    for (std::uint32_t i = 0; i < kAdvancedRecords; ++i)
        copyDwords(arena, to + kAdvancedRecordSize * i, from + kAdvancedRecordSize * i, kAdvancedRecordSize);
    return kAdvancedRecordSize;
}

}
