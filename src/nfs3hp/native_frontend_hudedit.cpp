#include "native_frontend_hudedit.h"
#include "crt.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend_ealibrary.h"

#include "native_frontend.h"
#include "native_frontend_hudelements.h"
#include "native_frontend_hudlayout.h"
#include "native_frontend_menustart.h"
#include "native_frontend_menus.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "port.h"
#include "port_buttons.h"
#include "port_hud.h"
#include "port_menus.h"
#include "port_shapes.h"
#include "port_text.h"
#include "native_render.h"
#include <nfs3hp.h>
#include <cstddef>
#include <iterator>
#include <string>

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

/* The screens where the player lays out the race's HUD, decompiled:
 *
 *   hud        MENUS/HUD.MNU: which instruments a race shows and in what form,
 *              for each player -- 0 alone, 1 and 2 in split screen -- and for
 *              each of them driving a racer or a cop;
 *   ps1prace   and ps1pcop, ps2p2r, ps2p2c, ps2p1c2r, ps2p1r2c, a race's pause
 *              screens: the same HUD dragged about, element by element, over
 *              the frozen race.  They share one pair of handlers: done keeps
 *              the places, leaving any other way puts them back, and reset
 *              takes the defaults from disc.
 *
 * Both edit the records at 0x6fbc50 (kRecords): one for each player and, in
 * it, one for a racer and one for a cop.  Each says what form each instrument
 * takes, and at +0x24 has the 23 rectangles the elements stand in.  hud works
 * on lists of its own, one setting for each player and cop, that it fills as it
 * opens and writes back as it closes; on every pass it compares them with what
 * its miniature of the screen shows, and shows or hides items where they differ.
 *
 * What the race draws from the records is the race's HUD: 0x4853c0 and the
 * drawing functions stay where they are, called as C++.
 *
 * Each function a typed C++ function in frontend::hudedit (native_frontend_hudedit.h), its
 * handlers run through their IDs (menu_handlers_screens1.cpp).  The names it looks items up by are
 * host strings where it makes them.  It calls the other menu functions and the libraries' typed cores as C++. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using fe::Item;
using nfs::u32;

/* ---------------------------------------------------------------------------
 * What the screens share
 * ------------------------------------------------------------------------- */

constexpr std::uint32_t kHotPursuit = 3;

// The HUD's records.
constexpr nfs::u32 kRecordsBytes = 0x9d8;
constexpr nfs::u32 kPlayerRecord = 0x348;
constexpr nfs::u32 kCopRecord = 0x1a4;
constexpr nfs::u32 kRectangles = 0x24;           // 23 of 16 bytes: the elements' places
constexpr nfs::u32 kRectangleBytes = 16;
constexpr nfs::u32 kPlayerRectangles = 0x170;
constexpr nfs::u32 kLanguageRectangle = 0x194;   // one more, that depends on the language
constexpr std::int32_t kElements = 23;

// The game's.
constexpr nfs::u32 kTargetFlags = 0x200;
constexpr std::uint8_t kTargetIsCop = 0x20;
constexpr std::uint32_t kCameraWhileEditing = 3;
constexpr std::uint32_t kCameraAfterEditing = 0x17;
constexpr std::uint32_t kFloat0_6 = 0x3f19999a;    // 0.6f
// The race's HUD.

constexpr ArenaString kTwo{ 0x53a814, "2" };
constexpr ArenaString kNameAndChar{ 0x53a818, "%s%c" };
constexpr std::uint32_t kCharTwo = 0x32;
constexpr ArenaString kTwoStrings{ 0x53a934, "%s%s" };
constexpr nfs::u32 kArtFolder = 0x7a2db4;

/* An item's record, and a screen's. */
menu::Item& itemAt(Arena& arena, nfs::u32 item)
{
    return port::record<menu::Item>(arena.app(), item);
}

menu::Screen& screenAt(Arena& arena, nfs::u32 screen)
{
    return port::record<menu::Screen>(arena.app(), screen);
}

/* The item of the screen `menu` by its codelink at `name` (0x442a40, frontend::menus::findItem), 0 for
 * none: the screens go on with it as "what the calls left". */
nfs::u32 findAt(Arena& arena, nfs::u32 menu, nfs::u32 name)
{
    return frontend::menus::findItem(arena.app(), menu, name);
}

Item find(Arena& arena, nfs::u32 menu, nfs::u32 name)
{
    return Item(arena, findAt(arena, menu, name));
}

/* The same of a name that is a host string. */
nfs::u32 findAt(Arena& arena, nfs::u32 menu, const std::string& name)
{
    return frontend::menus::host::findItem(arena.app(), menu, name.c_str());
}

Item find(Arena& arena, nfs::u32 menu, const std::string& name)
{
    return Item(arena, findAt(arena, menu, name));
}

// What each gives back is the item the code looked for last (0 for none): where a screen's function goes on with
// what the calls gave.
nfs::u32 setHidden(Arena& arena, nfs::u32 menu, nfs::u32 name, bool hidden)
{
    const nfs::u32 found = findAt(arena, menu, name);
    if (Item item = Item(arena, found))
        item.setHidden(hidden);
    return found;
}

nfs::u32 hide(Arena& arena, nfs::u32 menu, nfs::u32 name)
{
    return setHidden(arena, menu, name, true);
}

nfs::u32 show(Arena& arena, nfs::u32 menu, nfs::u32 name)
{
    return setHidden(arena, menu, name, false);
}

nfs::u32 setHidden(Arena& arena, nfs::u32 menu, const std::string& name, bool hidden)
{
    const nfs::u32 found = findAt(arena, menu, name);
    if (Item item = Item(arena, found))
        item.setHidden(hidden);
    return found;
}

nfs::u32 hide(Arena& arena, nfs::u32 menu, const std::string& name)
{
    return setHidden(arena, menu, name, true);
}

/* The text sprintf makes of the format at `format` with `words`, as a host string. */
std::string formatted(Arena& arena, nfs::u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(arena.app(), format, words);
    return text;
}

/* The string at `address` as strcpy copies it, a host string. */
std::string stringAt(const Arena& arena, nfs::u32 address)
{
    std::string text;
    for (std::uint8_t c = arena.byte(address); c != 0; c = arena.byte(++address))
        text += char(c);
    return text;
}

/* The HUD's shapes of the .fsh at the host path `path` loaded and kept (0x44ac90). */
nfs::u32 shapesLoadedAt(Arena& arena, const std::string& path)
{
    return nfs::u32(port::buttons::host::shapesLoaded(arena.app(), path.c_str()));
}

void copyBytes(Arena& arena, nfs::u32 to, nfs::u32 from, nfs::u32 count)
{
    arena.copyBytes(to, from, count);
}

/* An image's name, player 2's with a 2 after it: the game makes this two ways, with sprintf's "%s%c"
 * (imageName) and with strcat (nameWithTwo); both are the name and a '2'. */
std::string imageName(Arena& arena, nfs::u32 name, nfs::u32 player)
{
    if (player == 2)
        return formatted(arena, kNameAndChar.address, arena::Words{name, kCharTwo});
    return stringAt(arena, name);
}

std::string nameWithTwo(Arena& arena, nfs::u32 name, nfs::u32 player)
{
    std::string text = stringAt(arena, name);
    if (player == 2)
        text += stringAt(arena, kTwo.address);
    return text;
}

/* Whether a player's camera follows a cop: which half of his record counts. */
nfs::u32 copOf(Arena& arena, nfs::u32 player)
{
    const nfs::u32 target = carstate::targetOfCamera(arena.app(), player);
    return (arena.byte(target + kTargetFlags) & kTargetIsCop) ? 1 : 0;
}

/* ---------------------------------------------------------------------------
 * ps1prace and the other pause screens
 * ------------------------------------------------------------------------- */

constexpr nfs::u32 kHudAlwaysDrawn = 0x559264;   // the race's HUD draws all its elements
constexpr nfs::u32 kEditDone = 0x66440c;         // done left the screen: the places stay
// The rectangles as the screen opened: the player's and, in split screen, player 2's.
constexpr nfs::u32 kSavedRectangles = 0x662990;
constexpr nfs::u32 kSavedRectangles2 = 0x662b00;
// The elements' rectangles in pixels, as the race's HUD has them, four ints each.
constexpr nfs::u32 kPlacedLeft = 0x749758;
constexpr nfs::u32 kPlacedTop = 0x74975c;
constexpr nfs::u32 kPlacedRight = 0x749760;
constexpr nfs::u32 kPlacedBottom = 0x749764;

constexpr ArenaString kDone{ 0x539484, "done" };
constexpr ArenaString kReset{ 0x53948c, "reset" };
constexpr std::int16_t kKeyEnter = 0x0d;

#pragma pack(push, 1)
/* HudItem (menu::kHudItem), an element of the race's HUD dragged about: its number (player 2's from 23
 * on), its rectangle as the HUD's record has it (16 bytes), its right and bottom edges in pixels. */
struct HudElementItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int32_t number;          // 0x3c
    std::uint8_t rectangle[16];   // 0x40
    std::uint8_t unknown50[0x10];
    nfs::u32 right;               // 0x60
    nfs::u32 bottom;              // 0x64
    std::uint8_t tail[0xbc - 0x68];
};
#pragma pack(pop)
static_assert(sizeof(HudElementItem) == menu::kItemSize && offsetof(HudElementItem, number) == 0x3c
                  && offsetof(HudElementItem, rectangle) == 0x40 && offsetof(HudElementItem, right) == 0x60
                  && offsetof(HudElementItem, bottom) == 0x64,
              "a HUD element's item");

nfs::u32 signedKey(nfs::u32 key)
{
    return nfs::u32(std::int32_t(std::int16_t(key)));
}

// The letter of each language in the HUD defaults file name (nfs3.exe 0x47bbb8, seven bytes with the ending).
constexpr char kLanguageLetters[] = "egfsiw";
constexpr nfs::u32 kHudFolder = 0x7a29b4;
constexpr ArenaString kDefaultsName{ 0x53b660, "%s%cdef.pos" };
constexpr ArenaString kDefaultsSeparators{ 0x53b66c, ": -(,)" };
constexpr ArenaString kScanFloat{ 0x53b678, "%f" };
constexpr std::uint32_t kLoadFileFlags = 0x10;
constexpr nfs::u32 kLanguageRectangles = 0x55d454;  // 16 bytes by cop, by player, by language
constexpr nfs::u32 kRebuildAfterDefaults = 0x55d440;

/* ---------------------------------------------------------------------------
 * hud
 * ------------------------------------------------------------------------- */

// hud's lists, a setting for each slot.  What a list holds is its entry from 0.
constexpr nfs::u32 kListMapStyle = 0x6787f8;     // 2 none
constexpr nfs::u32 kListTachometer = 0x678810;   // 3 none
constexpr nfs::u32 kListSplitTime = 0x678828;    // 5 none
constexpr nfs::u32 kListSpeedometer = 0x678840;  // 4 none
constexpr nfs::u32 kListMapScale = 0x678858;     // 0 to 3

constexpr nfs::u32 slot(nfs::u32 player, nfs::u32 cop)
{
    return player * 8 + cop * 4;
}

// What the miniature shows, by player: -1 for nothing yet.
constexpr nfs::u32 kShownTachometer = 0x678874;
constexpr nfs::u32 kShownRearView = 0x678880;
constexpr nfs::u32 kShownSpeedometer = 0x678884;
constexpr nfs::u32 kShownMapScale = 0x678890;
constexpr nfs::u32 kShownOpponentName = 0x67889c;
constexpr nfs::u32 kShownMapStyle = 0x6788a8;
constexpr nfs::u32 kShownChoice = 0x6788b4;
constexpr nfs::u32 kShownOpponentList = 0x6788bc;
constexpr nfs::u32 kShownOnOff = 0x6788c8;
constexpr nfs::u32 kShownSplitTime = 0x6788cc;
// The list of whose HUD is laid out: its texts' numbers, and the entry chosen.
constexpr nfs::u32 kChoices = 0x6788b8;
constexpr nfs::u32 kChoice = 0x678900;
constexpr nfs::u32 kOnOff = 0x678904;            // the on and off button's value
constexpr nfs::u32 kChoicesHotPursuit = 0x5562c2;   // racer, cop
constexpr nfs::u32 kChoicesSplitHotPursuit = 0x5562c8;  // each player's racer, cop
constexpr nfs::u32 kChoicesSplit = 0x5562d2;     // player 1, player 2
constexpr std::uint16_t kTextCop = 0x19e;
constexpr std::uint16_t kTextPlayer1Cop = 0x1a1;
constexpr std::uint16_t kTextPlayer2 = 0x1a3;
constexpr std::uint16_t kTextPlayer2Cop = 0x1a4;
// The miniature: half the 640x480 screen, and its corner on it.
constexpr nfs::u32 kMiniatureHeight = 0x6788d8;
constexpr nfs::u32 kMiniatureX = 0x6788dc;
constexpr nfs::u32 kMiniatureY = 0x6788e0;
constexpr nfs::u32 kMiniatureWidth = 0x6788e4;
constexpr nfs::u32 kMapShapePlayer2 = 0x6788e8;
constexpr nfs::u32 kMapShapePlayer1 = 0x6788ec;
// A copy of the records as the screen opened, for Cancel.
constexpr nfs::u32 kSavedRecords = 0x677e20;
// The images, 20 bytes each: a name and their place on the miniature, alone
// and in split screen.
constexpr nfs::u32 kImages = 0x559e5c;
constexpr nfs::u32 kImageBytes = 20;
constexpr nfs::u32 kImageLeft = 4;
constexpr nfs::u32 kImageTop = 8;
constexpr nfs::u32 kImageSplitLeft = 12;
constexpr nfs::u32 kImageSplitTop = 16;
constexpr nfs::u32 kImageCount = 17;
// The names of each player's and cop's eight buttons and their eight cascades.
constexpr nfs::u32 kControls = 0x559cdc;
constexpr nfs::u32 kControlCount = 16;
constexpr nfs::u32 kMirrorButton = 7;
constexpr nfs::u32 kMirrorCascade = 15;
// The map's shape names: four scales for each of two styles.
constexpr nfs::u32 kMapShapes = 0x559cbc;

constexpr nfs::u32 control(nfs::u32 player, nfs::u32 cop, nfs::u32 index)
{
    return kControls + player * 0x80 + cop * 0x40 + index * 4;
}

constexpr nfs::u32 kFloatMinusOne = 0x53a914;

// The instrument image names, host strings only (nfs3.exe 0x45cb60..0x45cbc0, 16 bytes apart).
constexpr ArenaString kAkph{ 0, "akphImage" };
constexpr ArenaString kDkph{ 0, "dkphImage" };
constexpr ArenaString kAmph{ 0, "amphImage" };
constexpr ArenaString kDmph{ 0, "dmphImage" };
constexpr ArenaString kArpm{ 0, "arpmImage" };
constexpr ArenaString kMrpm{ 0, "mrpmImage" };
constexpr ArenaString kDrpm{ 0, "drpmImage" };
constexpr ArenaString kRearImage{ 0x53a43c, "rearImage" };
constexpr ArenaString kOppnImage{ 0x53a448, "oppnImage" };
constexpr ArenaString kPosImage{ 0x53a454, "posImage" };
constexpr ArenaString kLapsImage{ 0x53a4b4, "lapsImage" };
constexpr ArenaString kTimeImage{ 0x53a4c0, "timeImage" };
constexpr ArenaString kSplitImage{ 0x53a4cc, "splitImage" };
constexpr ArenaString kOpplImage{ 0x53a4d8, "opplImage" };
constexpr ArenaString kOppcImage{ 0x53a4e4, "oppcImage" };
constexpr ArenaString kMapImage{ 0x53a4f0, "mapImage" };
constexpr ArenaString kCopRadarImage{ 0x53a4fc, "copRadarImage" };
constexpr ArenaString kPosImage2{ 0x53a820, "posImage2" };
constexpr ArenaString kTimeImage2{ 0x53a82c, "timeImage2" };
constexpr ArenaString kLapsImage2{ 0x53a838, "lapsImage2" };
constexpr ArenaString kCredits{ 0x53a844, "credits" };
constexpr ArenaString kSingleDefaults{ 0x53a84c, "singlePlayerDefaults" };
constexpr ArenaString kSplitDefaults{ 0x53a864, "splitScreenDefaults" };
constexpr ArenaString kHotSplitDefaults{ 0x53a878, "hotSplitScreenDefaults" };
constexpr ArenaString kScreen{ 0x53a890, "screen" };
constexpr ArenaString kPlayer1Selected{ 0x53a898, "player1selected" };
constexpr ArenaString kPlayer2Selected{ 0x53a8a8, "player2selected" };
constexpr ArenaString kArtBoth{ 0x53a8b8, "splb" };
constexpr ArenaString kArtPlayer1{ 0x53a8c0, "spl1" };
constexpr ArenaString kArtPlayer2{ 0x53a8c8, "spl2" };
constexpr ArenaString kArtNeither{ 0x53a8d0, "splt" };
constexpr ArenaString kArtOn{ 0x53a8d8, "scrb" };
constexpr ArenaString kOppnImage2{ 0x53a8e0, "oppnImage2" };
constexpr ArenaString kOpplImage2{ 0x53a8ec, "opplImage2" };
constexpr ArenaString kCopRadarImage2{ 0x53a8f8, "copRadarImage2" };
constexpr ArenaString kOppcImage2{ 0x53a908, "oppcImage2" };
constexpr ArenaString kCancel{ 0x53a918, "CANCEL_HUD_OPTIONS" };
constexpr ArenaString kArtOff{ 0x53a92c, "scrn" };
constexpr ArenaString kMapImage2{ 0x53a93c, "mapImage2" };
constexpr ArenaString kSplitImage2{ 0x53a948, "splitImage2" };

constexpr ArenaString kSpeedometerForms[] = { kAkph, kDkph, kAmph, kDmph };
constexpr ArenaString kTachometerForms[] = { kArpm, kMrpm, kDrpm };

/* 0x45dae0 and 0x45deb0, each with its own names (the game copies them into its frame, 16 bytes
 * each, and puts a "2" after them there; host strings here): an instrument on the miniature, one of
 * its forms by the setting or none, and for the player alone the same images of player 2's hidden.  A
 * setting past the forms touches nothing. */
template <std::size_t Count>
nfs::u32 showInstrument(Arena& arena, nfs::u32 menu, nfs::u32 player, nfs::u32 cop,
                          const ArenaString (&forms)[Count], nfs::u32 list)
{
    std::string names[Count];
    for (std::size_t i = 0; i < Count; ++i)
        names[i] = forms[i].text;
    const std::uint32_t setting = arena.dword(list + slot(player, cop));
    if (player == 2)
    {
        for (std::size_t i = 0; i < Count; ++i)
            names[i] += stringAt(arena, kTwo.address);
    }
    nfs::u32 found = 0;   // the item the last look-up found
    nfs::u32 result = player * kPlayerRecord;
    if (gameSettings(arena).hudOf(player, cop).shown != 0)
    {
        result = setting;
        if (setting <= Count)
        {
            // The forms are named last to first; setting == Count shows none.
            const std::size_t shown = Count - 1 - setting;
            for (std::size_t i = 0; i < Count; ++i)
                found = setHidden(arena, menu, names[i], i != shown);
            result = found;
        }
    }
    if (player == 0)
    {
        for (std::size_t i = 0; i < Count; ++i)
            names[i] += stringAt(arena, kTwo.address);
        for (std::size_t i = 0; i < Count; ++i)
            found = hide(arena, menu, names[i]);
        result = found;
    }
    return result;
}

/* 0x45e160: the rear view's buttons and lists greyed out in split screen. */
constexpr ArenaString kMirrorItems[] = {
    { 0x539f90, "mirrorButtonP1" },     { 0x53a028, "mirrorCascadeP1" },
    { 0x53a228, "mirrorButtonP2" },     { 0x53a2c0, "mirrorCascadeP2" },
    { 0x53a0d8, "mirrorButtonCOP_P1" }, { 0x53a190, "mirrorCascadeCOP_P1" },
    { 0x53a370, "mirrorButtonCOP_P2" }, { 0x53a428, "mirrorCascadeCOP_P2" },
};

/* 0x45e210: a cop's opponents' names and split times, greyed out: a cop has
 * neither. */
constexpr ArenaString kCopItems[] = {
    { 0x539e28, "opponentNameButtonCOP" },    { 0x539ec8, "opponentNameCascadeCOP" },
    { 0x53a0a0, "opponentNameButtonCOP_P1" }, { 0x53a158, "opponentNameCascadeCOP_P1" },
    { 0x53a338, "opponentNameButtonCOP_P2" }, { 0x53a3f0, "opponentNameCascadeCOP_P2" },
    { 0x539e14, "splittimeButtonCOP" },       { 0x53a088, "splittimeButtonCOP_P1" },
    { 0x53a320, "splittimeButtonCOP_P2" },    { 0x539eb4, "splittimeCascadeCOP" },
    { 0x53a140, "splittimeCascadeCOP_P1" },   { 0x53a3d8, "splittimeCascadeCOP_P2" },
};

template <std::size_t Count>
nfs::u32 greyOut(Arena& arena, nfs::u32 menu, const ArenaString (&names)[Count])
{
    nfs::u32 found = 0;
    for (const ArenaString& name : names)
    {
        found = findAt(arena, menu, name.address);
        if (Item item = Item(arena, found))
            item.setDisabled(true);
    }
    return found;
}

/* The miniature's corner added to an item's place. */
void moveToMiniature(Arena& arena, Item item)
{
    menu::Item& moved = itemAt(arena, item.address());
    moved.x = std::int16_t(std::uint16_t(moved.x) + arena.word(kMiniatureX));
    moved.y = std::int16_t(std::uint16_t(moved.y) + arena.word(kMiniatureY));
}

/* The map on the miniature, in its style and scale; part of hud's every pass.  The image's name is
 * looked up as it is (the code looks up its copy in hud's frame), the art's path is a host string. */
void showMap(Arena& arena, nfs::u32 menu, nfs::u32 player, nfs::u32 cop)
{
    const nfs::u32 at = slot(player, cop);
    arena.setDword(kShownMapScale + 4 * player, arena.dword(kListMapScale + at));
    arena.setDword(kShownMapStyle + 4 * player, arena.dword(kListMapStyle + at));
    Item map = find(arena, menu, player == 2 ? kMapImage2.address : kMapImage.address);
    if (!map)
        return;
    const std::int32_t style = std::int32_t(arena.dword(kListMapStyle + at));
    if (style >= 2)
    {
        map.setHidden(true);
        return;
    }
    menu::ImageItem& image = port::record<menu::ImageItem>(arena.app(), map.address());
    const nfs::u32 shapeNumber = arena.dword(kListMapScale + at) + nfs::u32(style) * 4;
    arena.setDword(player == 2 ? kMapShapePlayer2 : kMapShapePlayer1, shapeNumber);
    const std::string path = formatted(arena, kTwoStrings.address, arena::Words{kArtFolder, image.file});
    const nfs::u32 file = shapesLoadedAt(arena, path);
    const nfs::u32 old = signedKey(std::uint16_t(image.shape));
    const nfs::u32 shape = frontend::ealibrary::shapeFileFind(
        arena.app(), file, arena.dword(kMapShapes + 4 * shapeNumber));
    const std::int32_t texture = port::shapes::host::artTextures(arena.app(), shape, std::int32_t(old));
    image.shape = std::int16_t(texture);
    map.setHidden(false);
}

}

/* 0x44de00: done's key handler, Enter keeping the places as they are. */
nfs::u32 frontend::hudedit::doneKey(App* app, u32 item, u32 menu, u32 key)
{
    Arena arena(app);
    if (std::int16_t(key) == kKeyEnter)
        arena.setDword(kEditDone, 1);
    return nfs::u32(port::buttons::buttonKeyed(app, item, signedKey(key)));
}

/* 0x44de80, as a pause screen of the HUD opens: the race dimmed, its cameras
 * set, the rectangles kept for going back, the two buttons given their keys. */
nfs::u32 frontend::hudedit::layoutEnter(App* app, u32 menu)
{
    Arena arena(app);
    const nfs::u32 cop1 = copOf(arena, 0);
    const nfs::u32 cop2 = copOf(arena, 1);
    // The shade the game's code pushes (the dimming puts a race's own there); the 1 its code
    // sets afterwards is for kHudAlwaysDrawn, not the callee's.
    nfs::u32 shade = kFloat0_6;
    port::text::host::dimmed(app, shade);
    arena.setDword(kHudAlwaysDrawn, 1);
    arena.setDword(kEditDone, 0);
    carstate::overrideModePut(arena.app(), 0, kCameraWhileEditing);
    if (gameSettings(arena).playMode == 1)
    {
        carstate::overrideModePut(arena.app(), 1, kCameraWhileEditing);
    }
    if (gameSettings(arena).playMode == 1)
    {
        copyBytes(arena, kSavedRectangles, hudRecordAddress(1, cop1) + kRectangles, kPlayerRectangles);
        copyBytes(arena, kSavedRectangles2, hudRecordAddress(2, cop2) + kRectangles, kPlayerRectangles);
    }
    else
    {
        copyBytes(arena, kSavedRectangles, hudRecordAddress(0, cop1) + kRectangles, kPlayerRectangles);
    }
    if (Item done = fe::findItem(arena, menu, kDone))
        itemAt(arena, done.address()).onKey = menu::id::hudLayoutDoneKey;
    if (Item reset = fe::findItem(arena, menu, kReset))
        itemAt(arena, reset.address()).onKey = menu::id::hudLayoutResetKey;
    render::hudBandBuilt(app, 0);
    if (gameSettings(arena).playMode == 1)
    {
        render::hudBandBuilt(app, 1);
    }
    return 0;
}

/* 0x44dfd0, as it closes: unless done left it, the rectangles back and the
 * HUD rebuilt from them; then the race as it was. */
nfs::u32 frontend::hudedit::layoutExit(App* app)
{
    Arena arena(app);
    const nfs::u32 cop1 = copOf(arena, 0);
    const nfs::u32 cop2 = copOf(arena, 1);
    if (arena.dword(kEditDone) == 0)
    {
        if (gameSettings(arena).playMode == 1)
        {
            copyBytes(arena, hudRecordAddress(1, cop1) + kRectangles, kSavedRectangles, kPlayerRectangles);
            copyBytes(arena, hudRecordAddress(2, cop2) + kRectangles, kSavedRectangles2, kPlayerRectangles);
        }
        else
        {
            copyBytes(arena, hudRecordAddress(0, cop1) + kRectangles, kSavedRectangles, kPlayerRectangles);
        }
        for (nfs::u32 player = 0; player < (gameSettings(arena).playMode == 1 ? 2u : 1u); ++player)
        {
            for (std::int32_t element = 0; element < kElements; ++element)
            {
                frontend::hudelements::rebuildElement(app, player, nfs::u32(element));
            }
            render::hudBandBuilt(app, player);
        }
    }
    // No element highlighted (-1) in either view, in the part's own colour (0).
    frontend::hudlayout::setGridHighlight(app, 0xffffffff, nfs::u32(0), nfs::u32(0));
    frontend::hudlayout::setGridHighlight(app, 0xffffffff, nfs::u32(1), nfs::u32(0));
    arena.setDword(kHudAlwaysDrawn, 0);
    carstate::overrideModePut(arena.app(), 0, kCameraAfterEditing);
    if (gameSettings(arena).playMode == 1)
    {
        carstate::overrideModePut(arena.app(), 1, kCameraAfterEditing);
    }
    if (gameSettings(arena).playMode == 1)
    {
        port::hud::hudPaneSetOf(app, 0u);
        port::hud::hudPaneSetOf(app, 1u);
    }
    return 0;
}

/* 0x44de20, the reset button's key handler: Enter takes the defaults from
 * disc and puts every element of the screen in its new place. */
nfs::u32 frontend::hudedit::resetKey(App* app, u32 item, u32 menu, u32 key)
{
    Arena arena(app);
    if (std::int16_t(key) != kKeyEnter)
        return nfs::u32(port::buttons::buttonKeyed(app, item, signedKey(key)));
    loadDefaults(app);
    std::uint16_t index = std::uint16_t(screenAt(arena, menu).firstItem);  // only its low word is read (signedKey)
    for (;; ++index)
    {
        const nfs::u32 number = signedKey(index);
        const nfs::u32 at = menu::kItems + menu::kItemSize * number;
        if (itemAt(arena, at).type == menu::kEnd)
        {
            return 2;
        }
        if (itemAt(arena, at).type == menu::kHudItem)
        {
            placeElement(app, at);
            frontend::menustart::elementToRecord(app, at);
        }
    }
}

/* 0x45ca90: an element's item put where its rectangle and the race's HUD
 * have it; it gives back what it copied last. */
nfs::u32 frontend::hudedit::placeElement(App* app, u32 item)
{
    Arena arena(app);
    HudElementItem& element = port::record<HudElementItem>(app, item);
    const std::int32_t number = element.number;
    const nfs::u32 player = number < kElements ? 0 : 1;
    const nfs::u32 index = nfs::u32(number) - (player != 0 ? nfs::u32(kElements) : 0);
    const nfs::u32 owner = (gameSettings(arena).playMode == 1 ? 1 : 0) + player;
    const nfs::u32 cop = copOf(arena, player);
    const nfs::u32 offset = index * kRectangleBytes;
    copyBytes(arena, item + nfs::u32(offsetof(HudElementItem, rectangle)),
              hudRecordAddress(owner, cop) + kRectangles + offset, kRectangleBytes);
    const nfs::u32 placed = offset + player * kPlayerRectangles;
    element.x = std::int16_t(arena.word(kPlacedLeft + placed));
    element.y = std::int16_t(arena.word(kPlacedTop + placed));
    element.right = arena.dword(kPlacedRight + placed);
    const nfs::u32 bottom = arena.dword(kPlacedBottom + placed);
    element.bottom = bottom;
    return bottom;
}

namespace
{

/* sscanf's "%s" of the text at `token`, made on the host: the first word, past any white space. */
std::string firstWord(nfs::App* app, nfs::u32 token)
{
    std::string word;
    const char* c = arena::text(app, token);
    while (*c == ' ' || (*c >= '\t' && *c <= '\r'))
        ++c;
    while (*c != 0 && *c != ' ' && !(*c >= '\t' && *c <= '\r'))
        word += *c++;
    return word;
}

}  // namespace

/* 0x485680: the rectangles' defaults for this language, from a text file of
 * fields -- a name and four numbers for each of the 23 elements, for each
 * player and each of racer and cop.  Besides the reset button, the game's
 * start calls it (0x485880). */
nfs::u32 frontend::hudedit::loadDefaults(App* app)
{
    Arena arena(app);
    // The language's letter, one of kLanguageLetters' six and the ending after them.  The path is a host string.
    const std::uint32_t letter = std::uint8_t(kLanguageLetters[gameSettings(arena).language]);
    const std::string path = formatted(arena, kDefaultsName.address, arena::Words{kHudFolder, letter});
    const nfs::u32 file = ea::host::loadWhole(app, path.c_str(), kLoadFileFlags);
    if (file == 0)
        return 0;
    const nfs::u32 separators = kDefaultsSeparators.address;
    nfs::u32 token = crt::strtok(arena.app(), file, separators);
    const auto scan = [&](nfs::u32 format, nfs::u32 to) {
        crt::sscanf(arena.app(), token, format, arena::Words{to});
        token = crt::strtok(arena.app(), 0, separators);
    };
    // An element's name, read into the game's frame by sscanf's "%s" and never looked at: read as a
    // host string here.
    const auto scanName = [&] {
        if (token != 0)
            firstWord(app, token);
        token = crt::strtok(arena.app(), 0, separators);
    };
    for (nfs::u32 player = 0; player < 3; ++player)
    {
        for (nfs::u32 cop = 0; cop < 2; ++cop)
        {
            for (std::int32_t element = 0; element < kElements; ++element)
            {
                const nfs::u32 rectangle = hudRecordAddress(player, cop) + kRectangles + element * kRectangleBytes;
                scanName();
                scan(kScanFloat.address, rectangle + 4);
                scan(kScanFloat.address, rectangle);
                scan(kScanFloat.address, rectangle + 0xc);
                scan(kScanFloat.address, rectangle + 8);
            }
        }
    }
    ea::purgeBlock(app, file);
    for (nfs::u32 player = 0; player < 3; ++player)
    {
        for (nfs::u32 cop = 0; cop < 2; ++cop)
        {
            const nfs::u32 from = kLanguageRectangles + gameSettings(arena).language * 0x60 + player * 0x20 + cop * 0x10;
            copyBytes(arena, hudRecordAddress(player, cop) + kLanguageRectangle, from, kRectangleBytes);
        }
    }
    if (arena.dword(kRebuildAfterDefaults) == 0)
        return kCopRecord;   // what the last sum above gave
    for (nfs::u32 player = 0; player < 2; ++player)
    {
        for (std::int32_t element = 0; element < kElements; ++element)
        {
            frontend::hudelements::rebuildElement(app, player, nfs::u32(element));
        }
    }
    nfs::u32 rebuilt = render::hudBandBuilt(app, 0);
    if (gameSettings(arena).playMode == 1)
        rebuilt = render::hudBandBuilt(app, 1);
    return rebuilt;
}

/* 0x45e310: the images in their places on the miniature. */
nfs::u32 frontend::hudedit::placeImages(App* app, u32 menu)
{
    Arena arena(app);
    const bool split = gameSettings(arena).playMode == 1;
    const nfs::u32 left = split ? kImageSplitLeft : kImageLeft;
    const nfs::u32 top = split ? kImageSplitTop : kImageTop;
    nfs::u32 found = 0;
    for (nfs::u32 i = 0; i < kImageCount; ++i)
    {
        const nfs::u32 image = kImages + kImageBytes * i;
        found = findAt(arena, menu, arena.dword(image));
        if (Item item = Item(arena, found))
        {
            menu::Item& placed = itemAt(arena, item.address());
            placed.x = std::int16_t(arena.word(kMiniatureX) + arena.word(image + left));
            placed.y = std::int16_t(arena.word(kMiniatureY) + arena.word(image + top));
        }
    }
    return found;
}

/* 0x45e3d0: only this player's and cop's controls shown, and on the miniature
 * what they say.  With the HUD off, the controls are greyed and no image shows
 * but the rear view. */
nfs::u32 frontend::hudedit::showScreenItems(App* app, u32 menu, u32 player, u32 cop)
{
    Arena arena(app);
    for (nfs::u32 p = 0; p < 3; ++p)
    {
        for (nfs::u32 c = 0; c < 2; ++c)
        {
            for (nfs::u32 i = 0; i < kControlCount; ++i)
                hide(arena, menu, arena.dword(control(p, c, i)));
        }
    }
    const HudRecord& fields = gameSettings(arena).hudOf(player, cop);
    if (fields.shown == 0)
    {
        for (nfs::u32 i = 0; i < kControlCount; ++i)
        {
            if (Item item = find(arena, menu, arena.dword(control(player, cop, i))))
            {
                item.setHidden(false);
                item.setDisabled(true);
            }
        }
        nfs::u32 last = 0;   // the item the last look-up found
        for (nfs::u32 i = 0; i < kImageCount; ++i)
            last = hide(arena, menu, imageName(arena, arena.dword(kImages + kImageBytes * i), player));
        if (player != 0)
            return last;
        if (Item item = find(arena, menu, arena.dword(control(0, cop, kMirrorButton))))
            item.setDisabled(false);
        if (Item item = find(arena, menu, arena.dword(control(0, cop, kMirrorCascade))))
            item.setDisabled(false);
        if (gameSettings(arena).hudOf(0, cop).rearView == 0)
            return cop * kCopRecord;
        return show(arena, menu, arena.dword(kImages));
    }

    for (nfs::u32 i = 0; i < kControlCount; ++i)
    {
        if (Item item = find(arena, menu, arena.dword(control(player, cop, i))))
        {
            item.setHidden(false);
            item.setDisabled(false);
        }
    }
    greyMirrors(app, menu);
    greyOpponentNames(app, menu);
    if (gameSettings(arena).hudOf(0, cop).rearView != 0 && player == 0)
        show(arena, menu, kRearImage.address);
    showSpeedometer(app, player, cop, menu);
    showTachometer(app, player, cop, menu);
    if (arena.dword(kListMapStyle + slot(player, cop)) != 2)
        setHidden(arena, menu, imageName(arena, kMapImage.address, player), false);
    if (fields.opponentName != 0)
        setHidden(arena, menu, imageName(arena, kOppnImage.address, player), cop != 0);
    if (Item item = find(arena, menu, nameWithTwo(arena, cop != 0 ? kOppcImage.address : kOpplImage.address, player)))
        item.setHidden(fields.opponentList == 0);
    if (arena.dword(kListSplitTime + slot(player, cop)) != 5)
        setHidden(arena, menu, imageName(arena, kSplitImage.address, player), cop != 0);
    setHidden(arena, menu, imageName(arena, kCopRadarImage.address, player), cop == 0);
    if (player < 2)
    {
        setHidden(arena, menu, kPosImage.address, cop != 0);
        show(arena, menu, kTimeImage.address);
        show(arena, menu, kLapsImage.address);
    }
    if (player != 2)
        return cop * kCopRecord;
    setHidden(arena, menu, kPosImage2.address, cop != 0);
    show(arena, menu, kTimeImage2.address);
    return show(arena, menu, kLapsImage2.address);
}

/* 0x45e960, hud as it opens: the records kept for Cancel, the screen's
 * buttons for who plays, the miniature, and the lists from the records. */
nfs::u32 frontend::hudedit::hudEnter(App* app, u32 menu)
{
    Arena arena(app);
    copyBytes(arena, kSavedRecords, SETTINGS_ADDRESS(hud), kRecordsBytes);
    if (Item credits = fe::findItem(arena, menu, kCredits))
    {
        if (std::int32_t(gameSettings(arena).playMode) > 1)
            credits.setDisabled(true);
    }
    const bool hotPursuit = gameSettings(arena).raceType == kHotPursuit;
    if (gameSettings(arena).playMode == 1)
    {
        hide(arena, menu, kSingleDefaults.address);
        hide(arena, menu, hotPursuit ? kSplitDefaults.address : kHotSplitDefaults.address);
        arena.setDword(kChoices, hotPursuit ? kChoicesSplitHotPursuit : kChoicesSplit);
    }
    else
    {
        hide(arena, menu, kSplitDefaults.address);
        hide(arena, menu, kHotSplitDefaults.address);
        if (hotPursuit)
            arena.setDword(kChoices, kChoicesHotPursuit);
        else
            hide(arena, menu, kSingleDefaults.address);
    }
    for (nfs::u32 i = 0; i < 3; ++i)
    {
        arena.setDword(kShownMapScale + 4 * i, 0xffffffff);
        arena.setDword(kShownSpeedometer + 4 * i, 0xffffffff);
        arena.setDword(kShownTachometer + 4 * i, 0xffffffff);
        arena.setDword(kShownMapStyle + 4 * i, 0xffffffff);
        arena.setDword(kShownSplitTime + 4 * i, 0xffffffff);
        arena.setDword(kShownOpponentName + 4 * i, 0xffffffff);
        arena.setDword(kShownOpponentList + 4 * i, 0xffffffff);
    }
    arena.setDword(kShownChoice, 0xffffffff);
    arena.setDword(kShownOnOff, 0xffffffff);
    arena.setDword(kShownRearView, 0xffffffff);
    if (gameSettings(arena).playMode == 1)
        showScreenItems(app, menu, 2, 0);
    arena.setDword(kChoice, 0);
    if (Item screen = fe::findItem(arena, menu, kScreen))
    {
        arena.setDword(kMiniatureWidth, 0x140);
        arena.setDword(kMiniatureHeight, 0xf0);
        arena.setDword(kMiniatureX, nfs::u32(std::int32_t(itemAt(arena, screen.address()).x)));
        arena.setDword(kMiniatureY, nfs::u32(std::int32_t(itemAt(arena, screen.address()).y)));
    }
    // The items stay where they were put from one opening to the next: moved
    // to the miniature only if the first of them is not there yet.
    if (Item image = fe::findItem(arena, menu, kTimeImage2))
    {
        if (itemAt(arena, image.address()).x < std::int32_t(arena.dword(kMiniatureX)))
        {
            if (Item item = fe::findItem(arena, menu, kPlayer1Selected))
                moveToMiniature(arena, item);
            if (Item item = fe::findItem(arena, menu, kPlayer2Selected))
                moveToMiniature(arena, item);
            for (nfs::u32 i = 0; i < kImageCount; ++i)
            {
                const std::string name = formatted(arena, kNameAndChar.address, arena::Words{arena.dword(kImages + kImageBytes * i), kCharTwo});
                if (Item item = find(arena, menu, name))
                    moveToMiniature(arena, item);
            }
        }
    }
    if (gameSettings(arena).playMode == 1)
    {
        if (Item screen = fe::findItem(arena, menu, kScreen))
        {
            nfs::u32& art = port::record<menu::ImageItem>(arena.app(), screen.address()).image;
            const bool player2On = gameSettings(arena).hudOf(2, 0).shown != 0;
            if (gameSettings(arena).hudOf(1, 0).shown != 0)
            {
                arena.setDword(kOnOff, 1);
                art = player2On ? kArtBoth.address : kArtPlayer1.address;
            }
            else
            {
                arena.setDword(kOnOff, 0);
                art = player2On ? kArtPlayer2.address : kArtNeither.address;
            }
        }
        hide(arena, menu, kRearImage.address);
        for (nfs::u32 c = 0; c < 2; ++c)
        {
            for (nfs::u32 i = 0; i < kControlCount; ++i)
                hide(arena, menu, arena.dword(control(0, c, i)));
        }
        for (nfs::u32 c = 0; c < 2; ++c)
        {
            for (nfs::u32 i = 0; i < kControlCount; ++i)
                hide(arena, menu, arena.dword(control(2, c, i)));
        }
        for (nfs::u32 i = 0; i < kControlCount; ++i)
            hide(arena, menu, arena.dword(control(1, 1, i)));
    }
    else
    {
        arena.setDword(kOnOff, gameSettings(arena).hud[0].shown);
        if (Item screen = fe::findItem(arena, menu, kScreen))
            port::record<menu::ImageItem>(arena.app(), screen.address()).image = kArtOn.address;
        for (nfs::u32 p = 1; p < 3; ++p)
        {
            for (nfs::u32 c = 0; c < 2; ++c)
            {
                for (nfs::u32 i = 0; i < kControlCount; ++i)
                    hide(arena, menu, arena.dword(control(p, c, i)));
            }
        }
        for (nfs::u32 i = 0; i < kControlCount; ++i)
            hide(arena, menu, arena.dword(control(0, 1, i)));
    }
    placeImages(app, menu);

    // A list's entries are the settings from 1; its last, the setting 0, none.
    const auto toList = [](nfs::u32 setting, nfs::u32 none) { return setting != 0 ? setting - 1 : none; };
    FloatMath x87(arena);
    for (nfs::u32 p = 0; p < 3; ++p)
    {
        for (nfs::u32 c = 0; c < 2; ++c)
        {
            HudRecord& fields = gameSettings(arena).hudOf(p, c);
            const nfs::u32 at = slot(p, c);
            std::int32_t scale = x87.truncated(fp::add(nfs::Float(fields.mapScale), x87.load(kFloatMinusOne)));
            if (scale < 0)
                scale = 0;
            if (scale > 3)
                scale = 3;
            arena.setDword(kListMapScale + at, nfs::u32(scale));
            arena.setDword(kListSpeedometer + at, toList(fields.speedometerForm, 4));
            arena.setDword(kListTachometer + at, toList(fields.tachometerForm, 3));
            arena.setDword(kListMapStyle + at, toList(fields.mapStyle, 2));
            arena.setDword(kListSplitTime + at, toList(fields.splitTimeForm, 5));
        }
    }

    if (gameSettings(arena).playMode == 1)
    {
        showSpeedometer(app, 1, 0, menu);
        showTachometer(app, 1, 0, menu);
        showSpeedometer(app, 2, 0, menu);
        showTachometer(app, 2, 0, menu);
        const auto hideIfOff = [&](const ArenaString& image, nfs::u32 setting) {
            if (Item item = fe::findItem(arena, menu, image))
            {
                if (setting == 0)
                    item.setHidden(true);
            }
        };
        hideIfOff(kOppnImage, gameSettings(arena).hudOf(1, 0).opponentName);
        hideIfOff(kOpplImage, gameSettings(arena).hudOf(1, 0).opponentList);
        hideIfOff(kOppnImage2, gameSettings(arena).hudOf(2, 0).opponentName);
        hideIfOff(kOpplImage2, gameSettings(arena).hudOf(2, 0).opponentList);
        hide(arena, menu, kCopRadarImage2.address);
        hide(arena, menu, kOppcImage2.address);
    }
    else
    {
        showSpeedometer(app, 0, 0, menu);
        showTachometer(app, 0, 0, menu);
        if (gameSettings(arena).hud[0].opponentName == 0)
            hide(arena, menu, kOppnImage.address);
        if (gameSettings(arena).hud[0].opponentList == 0)
            hide(arena, menu, kOpplImage.address);
        if (gameSettings(arena).hud[0].rearView == 0)
            hide(arena, menu, kRearImage.address);
        if (gameSettings(arena).hud[0].splitTimeForm == 0)
            hide(arena, menu, kSplitImage.address);
        for (nfs::u32 i = 0; i < kImageCount; ++i)
        {
            const std::string name = formatted(arena, kNameAndChar.address, arena::Words{arena.dword(kImages + kImageBytes * i), kCharTwo});
            hide(arena, menu, name);
        }
    }
    hide(arena, menu, kCopRadarImage.address);
    hide(arena, menu, kOppcImage.address);
    greyMirrors(app, menu);
    greyOpponentNames(app, menu);
    return 0;
}

/* 0x45f160, hud as it closes: Cancel puts the records back; any other way
 * out, the lists go into the records. */
nfs::u32 frontend::hudedit::hudExit(App* app, u32 menu)
{
    Arena arena(app);
    const menu::Screen& screen = screenAt(arena, menu);
    const nfs::u32 item = menu::kItems + menu::kItemSize * nfs::u32(screen.firstItem + screen.selected);
    const nfs::u32 codelink = itemAt(arena, item).codelink;
    if (itemAt(arena, item).type == menu::kButton && codelink != 0
        && port::menus::host::codelinkNames(app, arena::text(app, codelink), kCancel.text))
    {
        copyBytes(arena, SETTINGS_ADDRESS(hud), kSavedRecords, kRecordsBytes);
        return 0;
    }
    const auto toSetting = [](nfs::u32 entry, nfs::u32 none) { return entry != none ? entry + 1 : 0; };
    for (nfs::u32 p = 0; p < 3; ++p)
    {
        for (nfs::u32 c = 0; c < 2; ++c)
        {
            HudRecord& fields = gameSettings(arena).hudOf(p, c);
            const nfs::u32 at = slot(p, c);
            const nfs::Float scale = fp::add(1.0, FloatMath::integer(std::int32_t(arena.dword(kListMapScale + at))));
            fields.mapScale = float(scale);
            fields.speedometerForm = toSetting(arena.dword(kListSpeedometer + at), 4);
            fields.tachometerForm = toSetting(arena.dword(kListTachometer + at), 3);
            fields.mapStyle = toSetting(arena.dword(kListMapStyle + at), 2);
            fields.splitTimeForm = toSetting(arena.dword(kListSplitTime + at), 5);
        }
    }
    return 0;
}

/* 0x45f300: the miniature's art, by whose HUD is on (the other player's, in
 * split screen, by the art it has now), and whose frame is lit.  Loaded anew
 * only when it is another. */
nfs::u32 frontend::hudedit::setScreenArt(App* app, u32 menu, u32 player, u32 cop)
{
    Arena arena(app);
    const Item screen = fe::findItem(arena, menu, kScreen);
    if (!screen)
    {
        return 0;
    }
    menu::ImageItem& image = port::record<menu::ImageItem>(app, screen.address());
    const bool on = gameSettings(arena).hudOf(player, cop).shown != 0;
    nfs::u32 art;
    if (player == 1)
    {
        const std::uint8_t last = arena.byte(image.image + 3);
        const bool otherOn = last == '2' || last == 'b';
        art = on ? (otherOn ? kArtBoth.address : kArtPlayer1.address)
                 : (otherOn ? kArtPlayer2.address : kArtNeither.address);
        show(arena, menu, kPlayer1Selected.address);
        hide(arena, menu, kPlayer2Selected.address);
    }
    else if (player == 2)
    {
        const std::uint8_t last = arena.byte(image.image + 3);
        const bool otherOn = last == '1' || last == 'b';
        art = on ? (otherOn ? kArtBoth.address : kArtPlayer2.address)
                 : (otherOn ? kArtPlayer1.address : kArtNeither.address);
        hide(arena, menu, kPlayer1Selected.address);
        show(arena, menu, kPlayer2Selected.address);
    }
    else
    {
        art = on ? kArtOn.address : kArtOff.address;
        hide(arena, menu, kPlayer1Selected.address);
        hide(arena, menu, kPlayer2Selected.address);
    }
    if (crt::strcmp(arena.app(), art, image.image) == 0)
        return 0;
    const std::string path = formatted(arena, kTwoStrings.address, arena::Words{kArtFolder, image.file});
    const nfs::u32 file = shapesLoadedAt(arena, path);
    const nfs::u32 old = signedKey(std::uint16_t(image.shape));
    const nfs::u32 shape = frontend::ealibrary::shapeFileFind(app, file, art);
    const nfs::u32 texture = nfs::u32(port::shapes::host::artTextures(app, shape, std::int32_t(old)));
    image.shape = std::int16_t(texture);
    image.image = art;
    return texture;
}

/* 0x45f4c0, hud on every pass: whose HUD is laid out, by the list's choice,
 * and then the items for what has changed. */
nfs::u32 frontend::hudedit::hudFrame(App* app, u32 menu)
{
    Arena arena(app);
    const auto chosenText = [&] { return arena.word(arena.dword(kChoices) + 2 * arena.dword(kChoice)); };
    nfs::u32 player = 0;
    if (gameSettings(arena).playMode == 1)
    {
        const std::uint16_t text = chosenText();
        player = text == kTextPlayer2 || text == kTextPlayer2Cop ? 2 : 1;
    }
    nfs::u32 cop = 0;
    if (gameSettings(arena).raceType == kHotPursuit)
    {
        const std::uint16_t text = chosenText();
        cop = text == kTextCop || text == kTextPlayer1Cop || text == kTextPlayer2Cop ? 1 : 0;
    }
    HudRecord& fields = gameSettings(arena).hudOf(player, cop);
    const nfs::u32 at = slot(player, cop);
    const nfs::u32 own = 4 * player;

    if (arena.dword(kShownChoice) != arena.dword(kChoice))
    {
        arena.setDword(kShownChoice, arena.dword(kChoice));
        arena.setDword(kOnOff, fields.shown);
        arena.setDword(kShownOnOff, 0xffffffff);
        setScreenArt(app, menu, player, cop);
        // Every image looked up, by both players' names, and nothing done with
        // them: the test of its flags that follows in the game goes nowhere.  The first name is
        // looked up as it is (the code copies it into its frame first).
        for (nfs::u32 i = 0; i < kImageCount; ++i)
        {
            const nfs::u32 image = arena.dword(kImages + kImageBytes * i);
            find(arena, menu, image);
            find(arena, menu, formatted(arena, kNameAndChar.address, arena::Words{image, kCharTwo}));
        }
    }

    if (arena.dword(kShownOnOff) != arena.dword(kOnOff))
    {
        const std::uint32_t onOff = arena.dword(kOnOff);
        arena.setDword(kShownOnOff, onOff);
        fields.shown = onOff;
        showScreenItems(app, menu, player, cop);
        setScreenArt(app, menu, player, cop);
    }

    if (gameSettings(arena).playMode != 1)
    {
        const std::uint32_t rearView = gameSettings(arena).hudOf(0, cop).rearView;
        if (arena.dword(kShownRearView) != rearView)
        {
            arena.setDword(kShownRearView, rearView);
            setHidden(arena, menu, kRearImage.address, rearView == 0);
        }
    }

    if (fields.shown == 0)
        return 0;

    if (arena.dword(kListMapScale + at) != arena.dword(kShownMapScale + own)
        || arena.dword(kListMapStyle + at) != arena.dword(kShownMapStyle + own))
    {
        showMap(arena, menu, player, cop);
    }
    if (arena.dword(kListSpeedometer + at) != arena.dword(kShownSpeedometer + own))
    {
        arena.setDword(kShownSpeedometer + own, arena.dword(kListSpeedometer + at));
        showSpeedometer(app, player, cop, menu);
    }
    if (arena.dword(kListTachometer + at) != arena.dword(kShownTachometer + own))
    {
        arena.setDword(kShownTachometer + own, arena.dword(kListTachometer + at));
        showTachometer(app, player, cop, menu);
    }
    if (arena.dword(kListSplitTime + at) != arena.dword(kShownSplitTime + own))
    {
        arena.setDword(kShownSplitTime + own, arena.dword(kListSplitTime + at));
        setHidden(arena, menu, player == 2 ? kSplitImage2.address : kSplitImage.address,
                  arena.dword(kShownSplitTime + own) == 5);
    }
    if (fields.opponentName != arena.dword(kShownOpponentName + own))
    {
        arena.setDword(kShownOpponentName + own, fields.opponentName);
        setHidden(arena, menu, player == 2 ? kOppnImage2.address : kOppnImage.address,
                  arena.dword(kShownOpponentName + own) == 0);
    }
    if (fields.opponentList != arena.dword(kShownOpponentList + own))
    {
        arena.setDword(kShownOpponentList + own, fields.opponentList);
        setHidden(arena, menu, nameWithTwo(arena, cop != 0 ? kOppcImage.address : kOpplImage.address, player),
                  arena.dword(kShownOpponentList + own) == 0);
    }
    // The opponents' other list, always hidden.
    hide(arena, menu, nameWithTwo(arena, cop != 0 ? kOpplImage.address : kOppcImage.address, player));
    return 0;
}

/* 0x45dae0: the speedometer on the miniature. */
nfs::u32 frontend::hudedit::showSpeedometer(App* app, u32 player, u32 cop, u32 menu)
{
    Arena arena(app);
    return showInstrument(arena, menu, player, cop, kSpeedometerForms, kListSpeedometer);
}

/* 0x45deb0: the tachometer on the miniature. */
nfs::u32 frontend::hudedit::showTachometer(App* app, u32 player, u32 cop, u32 menu)
{
    Arena arena(app);
    return showInstrument(arena, menu, player, cop, kTachometerForms, kListTachometer);
}

/* 0x45e160: the rear view's buttons and lists greyed out. */
nfs::u32 frontend::hudedit::greyMirrors(App* app, u32 menu)
{
    Arena arena(app);
    return greyOut(arena, menu, kMirrorItems);
}

/* 0x45e210: a cop's opponents' names and split times greyed out. */
nfs::u32 frontend::hudedit::greyOpponentNames(App* app, u32 menu)
{
    Arena arena(app);
    return greyOut(arena, menu, kCopItems);
}

}
