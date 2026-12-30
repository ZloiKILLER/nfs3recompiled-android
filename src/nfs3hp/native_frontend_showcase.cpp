#include "port_view.h"
#include "native_frontend_menus.h"
#include "native_frontend_showcase.h"
#include "crt.h"
#include "game_settings.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend.h"
#include "native_frontend_draw.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_glue.h"
#include "native_frontend_appfiles.h"
#include "native_load_cardb.h"
#include "port_buttons.h"
#include "port_fields.h"
#include "port_shapes.h"
#include "port_sound_music.h"
#include "port_sound_speech.h"
#include "native_ea_formats.h"
#include "menu_records.h"
#include "port.h"
#include <cstring>
#include <iterator>
#include <string>

/* The car showcase, decompiled: what a car's "more about it" buttons open.
 *
 *   showcase   MENUS/SHOWCASE.MNU: the car over its backdrop, and which of the
 *              three below it has art for;
 *   slides     SLIDES.MNU: the car's photographs (SL<car>NN.qfs), one at a
 *              time, painted into a 640x480 bitmap, make and model taking turns;
 *   history    the car's history, a page an era (H<car>.qfs), turned every ten
 *              seconds, its description spoken;
 *   interior   the cockpit (IN_<car>.fsh) and its zoom slider;
 *   compare    the two cars side by side, compare2 the same with their figures.
 *
 * A car's art is either in the common folder, named after its folder's name,
 * or in a folder of the car's own, named after its file stem: see formatCarPath.
 * The screens answer 9 where they are to be opened anew, for another car or
 * another photograph, or left for the other compare: the menu loop closes them
 * without fading out and goes on (kAfterScreen, if set, says where to).
 *
 * Each function a C++ core in frontend::showcase (native_frontend_showcase.h), run as a handler
 * by its ID (menu_handlers_screens2.cpp); its paths and names are host strings.  A core of the menu
 * files is called as C++, the port's and the libraries' as C++ too. */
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
using App = nfs::App;
using nfs::u32;

// The screens' state.
constexpr nfs::u32 kCar = 0x664794;              // the car to show
constexpr nfs::u32 kShownCar = 0x664798;         // the car shown
constexpr nfs::u32 kBackdrop = 0x55957c;         // which of the car's backdrops
constexpr nfs::u32 kShownBackdrop = 0x559584;
constexpr nfs::u32 kReloadArt = 0x559580;
constexpr nfs::u32 kCameFrom = 0x559578;         // char*, the screen before this one
constexpr nfs::u32 kResolvedCar = 0x5595a8;      // the last answer of 0x453500
constexpr nfs::u32 kSlide = 0x559588;            // the photograph shown, from 1
constexpr nfs::u32 kBlinkSince = 0x559594;
constexpr nfs::u32 kEra = 0x55958c;              // the history's page, 1 to 6
constexpr nfs::u32 kPageSince = 0x559590;
constexpr nfs::u32 kCompareLeftCar = 0x664788;
constexpr nfs::u32 kCompareRightCar = 0x664784;
constexpr nfs::u32 kCompareLeftShown = 0x66478c;
constexpr nfs::u32 kCompareRightShown = 0x664790;
constexpr nfs::u32 kCompareLeftPicture = 0x5595ac;
constexpr nfs::u32 kCompareRightPicture = 0x5595b0;
constexpr nfs::u32 kCompareFigures = 0x559570;   // nonzero: compare2's page, 0: compare's
constexpr nfs::u32 kCompare5d4 = 0x5595d4;
constexpr nfs::u32 kCompare574 = 0x559574;
constexpr nfs::u32 kCompareBar = 0x5595b8;       // the bar's texture
constexpr nfs::u32 kCompareArrows[] = { 0x66479c, 0x6647a2, 0x6647a0, 0x66479e };  // int16 each

// The game's.
constexpr nfs::u32 kOpponentsFirstCar = 4;
constexpr nfs::u32 kNetworkConnected = 0x7a22e0;
constexpr nfs::u32 kClock = 0x79c1a4;
constexpr nfs::u32 kDisplayFlags = 0x7a3a58;     // byte
constexpr std::uint8_t kNoTranslucency = 0x02;
constexpr nfs::u32 kVideoBits = 0x565010;        // byte, a pixel's
constexpr nfs::u32 kLastAction = 0x66296c;       // what left the last screen
constexpr nfs::u32 kAfterScreen = 0x559224;      // char*, the screen to go on to
constexpr nfs::u32 kCharTraits = 0x564ef0;       // the C library's, by character + 1
constexpr std::uint8_t kCharUpper = 0x40;
constexpr nfs::u32 kCarRootOwn = 0x7a28b4;       // the folder of the cars' own folders
constexpr nfs::u32 kCarRootCommon = 0x7a3234;    // the folder of the others' art
constexpr nfs::u32 kArtFolder = 0x7a2db4;

constexpr nfs::u32 kReopen = 9;                  // to the menu loop: closes without fading out
constexpr nfs::u32 kCarFileStemField = 0x315;    // of a car's record
constexpr nfs::u32 kFirstHistoryText = 0x17;     // the car's texts, a line an era

// A bitmap to paint a screen's picture into: made, drawn to, its shape at
// +0x20 made a texture, freed.
constexpr nfs::u32 kBitmapShape = 0x20;
// A car's description, spoken.
constexpr std::uint32_t kShowcaseVolume = 0x32;
constexpr std::uint32_t kHistoryVolume = 0x34;

// The strings.
constexpr ArenaString kShowcaseOwn{ 0x539684, "%s%s\\SH%s.qfs" };
constexpr ArenaString kShowcaseCommon{ 0x539694, "%sSH%s.qfs" };
constexpr ArenaString kInteriorOwn{ 0x5396a0, "%s%s\\IN_%s.fsh" };
constexpr ArenaString kInteriorCommon{ 0x5396b0, "%sIN_%s.fsh" };
constexpr ArenaString kSlidesOwn{ 0x5396bc, "%s%s\\SL%s01.qfs" };
constexpr ArenaString kSlidesCommon{ 0x5396cc, "%sSL%s01.qfs" };
constexpr ArenaString kHistoryOwn{ 0x5396dc, "%s%s\\H%s.qfs" };
constexpr ArenaString kHistoryCommon{ 0x5396ec, "%sH%s.qfs" };
constexpr ArenaString kShowcaseMask{ 0x5396f8, "showcasemask" };
constexpr ArenaString kMaskNumbered{ 0x539708, "msk%d" };
constexpr ArenaString kShowcaseBack{ 0x539710, "showcaseback" };
constexpr ArenaString kBackNumbered{ 0x539720, "bgn%d" };
constexpr ArenaString kCompareName{ 0x539728, "compare" };
constexpr ArenaString kCompare2Name{ 0x539730, "compare2" };
constexpr ArenaString kCar1Name{ 0x53973c, "car1" };
constexpr ArenaString kCar2Name{ 0x539744, "car2" };
constexpr ArenaString kOpponentName{ 0x53974c, "opponent" };
constexpr ArenaString kShowcaseName{ 0x539758, "showcase" };
constexpr ArenaString kInteriorName{ 0x539764, "interior" };
constexpr ArenaString kSlidesName{ 0x539770, "slides" };
constexpr ArenaString kHistoryName{ 0x539778, "history" };
constexpr ArenaString kSlideNumber{ 0x539780, "%2d" };
constexpr ArenaString kNextSlideName{ 0x5397a4, "nextslide" };
constexpr ArenaString kPrevSlideName{ 0x5397b0, "prevslide" };
constexpr ArenaString kBack{ 0x5397bc, "back" };
constexpr ArenaString kBandsFile{ 0x5397c4, "%sBands.qfs" };
constexpr ArenaString kBand{ 0x5397d0, "band" };
constexpr ArenaString kMake{ 0x5397d8, "make" };
constexpr ArenaString kModel{ 0x5397e0, "model" };
constexpr ArenaString kModelShape{ 0x5397e8, "modl" };
constexpr ArenaString kAspid{ 0x5397f0, "Aspid" };
constexpr ArenaString kLstm{ 0x5397f8, "Lstm" };
constexpr ArenaString kBack8b{ 0x539800, "bk8b" };
constexpr ArenaString kMask8b{ 0x539808, "mk8b" };
constexpr ArenaString kBack89{ 0x539810, "bk89" };
constexpr ArenaString kMask89{ 0x539818, "mk89" };
constexpr ArenaString kBackOfYear{ 0x539820, "bk%s" };
constexpr ArenaString kMaskOfYear{ 0x539828, "mk%s" };
constexpr ArenaString kMask{ 0x539830, "mask" };
constexpr ArenaString kHistoryMask{ 0x539838, "historymask" };
constexpr ArenaString kHistoryBack{ 0x539844, "historyback" };
constexpr ArenaString kCompareFile{ 0x539850, "compare.fsh" };
constexpr ArenaString kTwoStrings{ 0x53985c, "%s%s" };
constexpr ArenaString kCompareArt{ 0x539864, "%scompare.fsh" };
constexpr ArenaString kBarOpaque{ 0x539874, "sofb" };
constexpr ArenaString kBarBlended{ 0x53987c, "accb" };
constexpr ArenaString kArrowNames[] = {
    { 0x539884, "bup1" }, { 0x53988c, "bdn1" }, { 0x539894, "yup1" }, { 0x53989c, "ydn1" },
};
constexpr ArenaString kZoomSlider{ 0x5398d4, "ZoomSlider" };

/* ---------------------------------------------------------------------------
 * Small things they share
 * ------------------------------------------------------------------------- */

/* What an item (an image, menu::ImageItem) holds of its picture, and its picture set. */
nfs::u32 itemTexture(Arena& arena, const Item& item)
{
    return nfs::u32(std::int32_t(port::record<menu::ImageItem>(arena.app(), item.address()).shape));
}

void setItemTexture(Arena& arena, const Item& item, nfs::u32 texture)
{
    port::record<menu::ImageItem>(arena.app(), item.address()).shape = std::int16_t(texture);
}

/* A shape made textures, `replaced` the record to fill again (0 a new one).  (The code hands on ecx
 * as it has it: not read.) */
nfs::u32 shapeTexture(Arena& arena, nfs::u32 shape, nfs::u32 replaced)
{
    return nfs::u32(port::shapes::host::artTextures(arena.app(), shape,
                                                                             std::int32_t(replaced)));
}

/* A shape of a loaded file, by its name, as an item's picture. */
void setItemShape(Arena& arena, const Item& item, nfs::u32 file, const char* name, nfs::u32 replaced)
{
    const nfs::u32 shape = frontend::ealibrary::host::shapeFileFind(arena.app(), file, name);
    setItemTexture(arena, item, shapeTexture(arena, shape, replaced));
}

/* What a car's folder's name is at, 0 for none. */
nfs::u32 carFolder(Arena& arena, nfs::u32 car)
{
    return load::folderOf(arena.app(), car);
}

/* Whether the file at the host path is there. */
bool fileThere(Arena& arena, const std::string& path)
{
    return ea::host::fileThere(arena.app(), path.c_str());
}

/* The text sprintf makes of the format at `format` with `words`, as a host string. */
std::string formatted(Arena& arena, nfs::u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(arena.app(), format, words);
    return text;
}

/* The HUD's shapes of the .fsh at the host path `path` loaded and kept (0x44ac90). */
nfs::u32 shapesLoadedAt(Arena& arena, const std::string& path)
{
    return nfs::u32(port::buttons::host::shapesLoaded(arena.app(), path.c_str()));
}

/* The block at `body` given back: purgememadr's answer. */
nfs::u32 freeBlock(Arena& arena, nfs::u32 body)
{
    return ea::purgeBlock(arena.app(), body);
}

}  // namespace

/* 0x439290: a car's file stem, in its record: 0 when it has no record. */
nfs::u32 frontend::showcase::carFileStem(App* app, u32 car)
{
    const nfs::u32 record = load::recordAt(app, car);
    return record != 0 ? record + kCarFileStemField : 0;
}

namespace
{

/* A car's art file's path: in its own folder or in the common one.  Whether the car has a folder of
 * its own to `hasOwn`. */
std::string carPath(Arena& arena, nfs::u32 car, nfs::u32 folder, const ArenaString& own,
                    const ArenaString& common, bool& hasOwn)
{
    hasOwn = load::flag4Of(arena.app(), car) != 0;
    if (hasOwn)
    {
        const nfs::u32 stem = frontend::showcase::carFileStem(arena.app(), car);
        return formatted(arena, own.address, arena::Words{kCarRootOwn, folder, stem});
    }
    return formatted(arena, common.address, arena::Words{kCarRootCommon, folder});
}

/* Whether a car has the art file: 1 or 0. */
nfs::u32 carFileExists(Arena& arena, nfs::u32 car, nfs::u32 folder, const ArenaString& own,
                         const ArenaString& common)
{
    bool hasOwn = false;
    return fileThere(arena, carPath(arena, car, folder, own, common, hasOwn)) ? 1 : 0;
}

/* The colour a cleared bitmap takes: the palette's last in 8 bits, else black. */
nfs::u32 clearColour(const Arena& arena)
{
    return arena.byte(kVideoBits) == 8 ? 0xff : 0;
}

/* ---------------------------------------------------------------------------
 * showcase
 * ------------------------------------------------------------------------- */

}  // namespace

/* 0x453160: whether the car has an interior to show: none without sound. */
nfs::u32 frontend::showcase::hasInterior(App* app, u32 car)
{
    Arena arena(app);
    const nfs::u32 folder = carFolder(arena, car);
    if (gameSettings(arena).installIsRemote != 0 || folder == 0)
        return 0;
    return carFileExists(arena, car, folder, kInteriorOwn, kInteriorCommon);
}

namespace
{

/* 0x453200, 0x453290: whether the car has photographs, a history. */
nfs::u32 hasArt(Arena& arena, nfs::u32 car, const ArenaString& own, const ArenaString& common)
{
    const nfs::u32 folder = carFolder(arena, car);
    if (folder == 0)
        return 0;
    return carFileExists(arena, car, folder, own, common);
}

/* The backdrop's mask and picture, by the number kBackdrop gives them, set on
 * the screen's items, from the file SH<car>.  `keepTexture`: each item's
 * picture is replaced where it is; otherwise a new one is taken.  The file's
 * freeing's answer, the eax it leaves. */
nfs::u32 loadBackdrop(Arena& arena, nfs::u32 menu, nfs::u32 folder, bool keepTexture)
{
    bool hasOwn = false;
    const std::string path = carPath(arena, arena.dword(kCar), folder, kShowcaseOwn, kShowcaseCommon, hasOwn);
    const nfs::u32 art = frontend::draw::host::loadQfsFlags(arena.app(), path.c_str(), 0x10u);
    if (Item mask = itemByCodelink(arena, menu, kShowcaseMask))
    {
        const std::string name = formatted(arena, kMaskNumbered.address, arena::Words{arena.dword(kBackdrop) + 1});
        setItemShape(arena, mask, art, name.c_str(), keepTexture ? itemTexture(arena, mask) : 0);
    }
    if (Item back = itemByCodelink(arena, menu, kShowcaseBack))
    {
        const std::string name = formatted(arena, kBackNumbered.address, arena::Words{arena.dword(kBackdrop) + 1});
        setItemShape(arena, back, art, name.c_str(), keepTexture ? itemTexture(arena, back) : 0);
    }
    return freeBlock(arena, art);
}

}  // namespace

/* 0x453320: the backdrop again, its number changed. */
nfs::u32 frontend::showcase::loadArt(App* app, u32 menu)
{
    Arena arena(app);
    const nfs::u32 folder = carFolder(arena, arena.dword(kCar));
    if (folder == 0)
        return folder;
    return loadBackdrop(arena, menu, folder, true);
}

/* 0x453500: the car the screen before this one was about; -1 when it is a
 * screen of the showcase's own, which keeps the one it has; the last answer
 * after any other. */
nfs::u32 frontend::showcase::resolveCar(App* app)
{
    Arena arena(app);
    const auto cameFrom = [&](const ArenaString& name) {
        return crt::strcmp(arena.app(), arena.dword(kCameFrom), name.address) == 0;
    };
    nfs::u32 car;
    if (cameFrom(kCar1Name))
    {
        car = gameSettings(arena).players[0].car;
    }
    else if (cameFrom(kCar2Name))
    {
        car = gameSettings(arena).players[1].car;
    }
    else if (cameFrom(kOpponentName))
    {
        const std::int32_t opponent = std::int32_t(gameSettings(arena).opponentClass);
        car = opponent > 3 ? nfs::u32(opponent) - kOpponentsFirstCar : gameSettings(arena).players[0].car;
    }
    else if (cameFrom(kShowcaseName) || cameFrom(kInteriorName))
    {
        car = 0xffffffff;
    }
    else
    {
        car = arena.dword(kResolvedCar);
    }
    arena.setDword(kResolvedCar, car);
    return car;
}

/* 0x4535e0, showcase as it opens: the car, its three buttons greyed out
 * where it has no art for them (the interior in a network game too), its
 * backdrop, its description spoken. */
nfs::u32 frontend::showcase::showcaseEnter(App* app, u32 menu)
{
    Arena arena(app);
    port::musicMenuSixOf(app);
    if (resolveCar(app) != 0xffffffff)
        arena.setDword(kCar, resolveCar(app));

    const nfs::u32 folder = carFolder(arena, arena.dword(kCar));
    arena.setDword(kSlide, 1);
    arena.setDword(kShownCar, arena.dword(kCar));
    arena.setDword(kShownBackdrop, arena.dword(kBackdrop));

    if (Item interior = itemByCodelink(arena, menu, kInteriorName))
    {
        const bool has = hasInterior(app, arena.dword(kShownCar)) != 0;
        interior.setDisabled(!(has && arena.dword(kNetworkConnected) == 0));
    }
    if (Item slides = itemByCodelink(arena, menu, kSlidesName))
        slides.setDisabled(hasSlides(app, arena.dword(kShownCar)) == 0);
    if (Item history = itemByCodelink(arena, menu, kHistoryName))
        history.setDisabled(hasHistory(app, arena.dword(kShownCar)) == 0);

    if (folder != 0)
        loadBackdrop(arena, menu, folder, false);
    port::descriptionStarted(app, arena.dword(kShownCar), kShowcaseVolume,
                                                   frontend::appfiles::speechLanguage());
    return 0;
}

/* 0x4537d0, showcase on every pass: opened anew for another car; the
 * backdrop loaded again when its number changed. */
nfs::u32 frontend::showcase::showcaseFrame(App* app, u32 menu)
{
    Arena arena(app);
    if (arena.dword(kBackdrop) != arena.dword(kShownBackdrop))
    {
        arena.setDword(kShownBackdrop, arena.dword(kBackdrop));
        arena.setDword(kReloadArt, 1);
    }
    if (arena.dword(kCar) != arena.dword(kShownCar))
        return kReopen;
    if (arena.dword(kReloadArt) != 0)
    {
        arena.setDword(kReloadArt, 0);
        loadArt(app, menu);
    }
    return 0;
}

namespace
{

/* 0x453830, 0x4543e0, showcase and history as they close: the description stopped. */
nfs::u32 stopDescription(Arena& arena)
{
    // port_sound_speech.cpp's core, eax 0 as the call hands it.
    port::descriptionStopped(arena.app());
    return 0;
}

/* A rectangle filled (kFillRect, native_frontend_appfiles.cpp's core).  (The game's code pushes the colour,
 * its one stack word; the core takes it as its argument.) */
void fillRect(Arena& arena, nfs::u32 x, nfs::u32 y, nfs::u32 width, nfs::u32 height, nfs::u32 colour)
{
    frontend::appfiles::surfaceFillAndDraw(arena.app(), x, y, width, height, colour);
}

/* ---------------------------------------------------------------------------
 * slides
 * ------------------------------------------------------------------------- */

/* A photograph's number as its file's name has it: two figures, a leading 0. */
std::string slideNumber(Arena& arena, nfs::u32 slide)
{
    std::string number = formatted(arena, kSlideNumber.address, arena::Words{slide});
    if (number[0] == ' ')
        number[0] = '0';
    return number;
}

/* A photograph's file's path, with its number: kSlideOwn's "%s%s\SL%s%s.qfs" (the cars' root, the
 * car's folder, its stem, the number) or kSlideCommon's "%sSL%s%s.qfs" (the common root, the folder,
 * the number), their strings put together as sprintf's %s puts them. */
std::string slidePath(Arena& arena, nfs::u32 folder, const std::string& number)
{
    nfs::App* app = arena.app();
    if (load::flag4Of(app, arena.dword(kShownCar)) != 0)
    {
        const nfs::u32 stem = frontend::showcase::carFileStem(app, arena.dword(kShownCar));
        return std::string(arena::text(app, kCarRootOwn)) + arena::text(app, folder) + "\\SL" + arena::text(app, stem)
               + number + ".qfs";
    }
    return std::string(arena::text(app, kCarRootCommon)) + "SL" + arena::text(app, folder) + number + ".qfs";
}

}  // namespace

/* 0x453860, the button: the photograph before; from the first, the last that
 * exists of 19 and down. */
nfs::u32 frontend::showcase::previousSlide(App* app)
{
    Arena arena(app);
    const nfs::u32 folder = carFolder(arena, arena.dword(kShownCar));
    const std::int32_t slide = std::int32_t(arena.dword(kSlide));
    if (slide > 1)
    {
        arena.setDword(kSlide, nfs::u32(slide - 1));
        return kReopen;
    }
    arena.setDword(kSlide, 20);
    do
    {
        const nfs::u32 tried = arena.dword(kSlide) - 1;
        arena.setDword(kSlide, tried);
    } while (!fileThere(arena, slidePath(arena, folder, slideNumber(arena, arena.dword(kSlide)))));
    return kReopen;
}

/* 0x453c00, slides as it opens: its buttons; the photograph (the first, if
 * this one is not there) on its bitmap; on all but the first a line and the
 * band over it and no make or model, on the first those two from the file, the
 * model hidden, for them to take turns. */
nfs::u32 frontend::showcase::slidesEnter(App* app, u32 menu)
{
    constexpr nfs::u32 kLineColour = 0xff2141ad;
    Arena arena(app);
    const nfs::u32 folder = carFolder(arena, arena.dword(kShownCar));
    if (Item next = itemByCodelink(arena, menu, kNextSlideName))
        next.setOnClick(menu::id::nextSlideClicked);
    if (Item previous = itemByCodelink(arena, menu, kPrevSlideName))
        previous.setOnClick(menu::id::previousSlideClicked);
    if (folder != 0)
    {
        std::string number = slideNumber(arena, arena.dword(kSlide));
        std::string path = slidePath(arena, folder, number);
        if (!fileThere(arena, path))
        {
            arena.setDword(kSlide, 1);
            number = slideNumber(arena, 1);
            path = slidePath(arena, folder, number);
        }
        const nfs::u32 art = frontend::draw::host::loadQfsFlags(app, path.c_str(), 0x10u);
        const nfs::u32 back = frontend::ealibrary::shapeFileFind(app, art, kBack.address);
        const nfs::u32 bitmap = frontend::ealibrary::windowBitmapCreateDefault(app, 640u, 480u,
                                                                                                 0x10u, 0x10u);
        frontend::eadisplay::bitmapDrawInto(app, bitmap);
        frontend::ealibrary::drawClearClip(app, clearColour(arena));
        frontend::appfiles::blitShapeAtPosition(app, back);
        if (std::int32_t(arena.dword(kSlide)) > 1)
        {
            fillRect(arena, 0, 0x39, 640, 3, kLineColour);
            freeBlock(arena, art);
            path = formatted(arena, kBandsFile.address, arena::Words{kCarRootCommon});
            const nfs::u32 bands = frontend::draw::host::loadQfsFlags(app, path.c_str(), 0x10u);
            const nfs::u32 band = frontend::ealibrary::shapeFileFind(app, bands, kBand.address);
            frontend::appfiles::blitDispatchAt(app, band, 0u, 0x182u);
            freeBlock(arena, bands);
            if (Item make = itemByCodelink(arena, menu, kMake))
                setItemTexture(arena, make, 0);
            if (Item model = itemByCodelink(arena, menu, kModel))
                setItemTexture(arena, model, 0);
        }
        else
        {
            if (Item make = itemByCodelink(arena, menu, kMake))
            {
                setItemShape(arena, make, art, kMake.text, 0);
                make.setHidden(false);
            }
            if (Item model = itemByCodelink(arena, menu, kModel))
            {
                setItemShape(arena, model, art, kModelShape.text, 0);
                model.setHidden(true);
            }
            freeBlock(arena, art);
        }
        if (Item slides = itemByCodelink(arena, menu, kSlidesName))
            setItemTexture(arena, slides, shapeTexture(arena, arena.dword(bitmap + kBitmapShape), 0));
        frontend::eadisplay::bitmapDrawToScreen(app);
        frontend::ealibrary::windowBitmapFree(app, bitmap);
    }
    arena.setDword(kBlinkSince, arena.dword(kClock));
    return 0;
}

/* 0x453ef0, slides on every pass: make and model take turns, every 200 ticks. */
nfs::u32 frontend::showcase::slidesFrame(App* app, u32 menu)
{
    constexpr nfs::u32 kBlinkTicks = 200;
    Arena arena(app);
    if (std::int32_t(arena.dword(kClock)) > std::int32_t(arena.dword(kBlinkSince) + kBlinkTicks))
    {
        const auto toggle = [&](const ArenaString& name) {
            if (Item item = itemByCodelink(arena, menu, name))
            {
                nfs3hp::menu::Item& shown = port::record<nfs3hp::menu::Item>(app, item.address());
                shown.flags = std::uint8_t(shown.flags ^ nfs3hp::menu::kHidden);
            }
        };
        toggle(kMake);
        toggle(kModel);
        arena.setDword(kBlinkSince, arena.dword(kClock));
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * history
 * ------------------------------------------------------------------------- */

/* 0x454000: the page of the car's history for this era, its picture and
 * mask (shapes in the file it hands back, to free) to `backOut` and `maskOut`: 0
 * when the era has no text, the car is the Aspid, which has no history, or
 * there is no file.  They are named after the last two figures of the era's
 * text, a year, but for two of the Lstm's, and are "back" and "mask" when not
 * there. */
nfs::u32 frontend::showcase::historyPage(App* app, u32& backOut, u32& maskOut)
{
    Arena arena(app);
    const nfs::u32 folder = carFolder(arena, arena.dword(kShownCar));
    const nfs::u32 text = nfs::u32(port::fields::carTextOf(
        app, arena.dword(kShownCar), std::int32_t(arena.dword(kEra) + kFirstHistoryText)));
    if (text == 0 || folder == 0)
        return 0;
    if (crt::strncmp(arena.app(), text, kAspid.address, 5) == 0)
        return 0;
    const std::uint32_t length = arena.length(text);
    if (length < 4)
        return 0;
    const nfs::u32 year = text + length - 2;

    bool own = false;
    const std::string path = carPath(arena, arena.dword(kShownCar), folder, kHistoryOwn, kHistoryCommon, own);
    // The folder went through edx on its way to sprintf, and this function does not restore edx.
    if (!fileThere(arena, path))
        return 0;

    const nfs::u32 art = frontend::draw::host::loadQfsFlags(app, path.c_str(), 0u);
    const auto isLstm = [&] { return crt::strcmp(arena.app(), folder, kLstm.address) == 0; };
    // A shape of the file by its name (0x4ef270).
    const auto locate = [&](const char* name) { return ea::host::shapeLocated(app, art, name); };
    if (isLstm() && arena.dword(kEra) == 3)
    {
        backOut = locate(kBack8b.text);
        maskOut = locate(kMask8b.text);
    }
    else if (isLstm() && arena.dword(kEra) == 4)
    {
        backOut = locate(kBack89.text);
        maskOut = locate(kMask89.text);
    }
    else
    {
        backOut = locate(formatted(arena, kBackOfYear.address, arena::Words{year}).c_str());
        const std::string maskName = formatted(arena, kMaskOfYear.address, arena::Words{year});
        maskOut = locate(maskName.c_str());
    }
    if (backOut == 0 || maskOut == 0)
    {
        backOut = locate(kBack.text);
        maskOut = locate(kMask.text);
    }
    if (backOut == 0 || maskOut == 0)
    {
        freeBlock(arena, art);
        return 0;
    }
    return art;
}

/* 0x454210: the page of this era or of the first after it that has one,
 * round the six; 0 when none has. */
nfs::u32 frontend::showcase::historyPageFrom(App* app, u32& backOut, u32& maskOut)
{
    constexpr std::int32_t kEras = 6;
    Arena arena(app);
    const nfs::u32 first = arena.dword(kEra);
    for (;;)
    {
        const nfs::u32 art = historyPage(app, backOut, maskOut);
        if (art != 0)
            return art;
        const nfs::u32 next = arena.dword(kEra) + 1;
        arena.setDword(kEra, next);
        if (std::int32_t(next) > kEras)
            arena.setDword(kEra, 1);
        if (first == arena.dword(kEra))
        {
            return 0;
        }
    }
}

namespace
{

/* A page's shapes on the screen's two items, `keepTexture` as loadBackdrop's. */
void showHistoryPage(Arena& arena, nfs::u32 menu, nfs::u32 art, nfs::u32 back, nfs::u32 mask,
                     bool keepTexture)
{
    if (Item item = itemByCodelink(arena, menu, kHistoryMask))
    {
        const nfs::u32 replaced = keepTexture ? itemTexture(arena, item) : 0;
        setItemTexture(arena, item, shapeTexture(arena, mask, replaced));
    }
    if (Item item = itemByCodelink(arena, menu, kHistoryBack))
    {
        const nfs::u32 replaced = keepTexture ? itemTexture(arena, item) : 0;
        setItemTexture(arena, item, shapeTexture(arena, back, replaced));
    }
    freeBlock(arena, art);
}

}  // namespace

/* 0x454260, history as it opens: from the first era, its description spoken. */
nfs::u32 frontend::showcase::historyEnter(App* app, u32 menu)
{
    Arena arena(app);
    nfs::u32 back = 0, mask = 0;
    arena.setDword(kShownCar, arena.dword(kCar));
    arena.setDword(kEra, 1);
    if (const nfs::u32 art = historyPageFrom(app, back, mask))
        showHistoryPage(arena, menu, art, back, mask, false);
    arena.setDword(kPageSince, arena.dword(kClock));
    port::descriptionStarted(app, arena.dword(kShownCar), kHistoryVolume,
                                                   frontend::appfiles::speechLanguage());
    return 0;
}

/* 0x454310, history on every pass: opened anew for another car; the next
 * era's page every 600 ticks. */
nfs::u32 frontend::showcase::historyFrame(App* app, u32 menu)
{
    constexpr nfs::u32 kPageTicks = 600;
    Arena arena(app);
    nfs::u32 back = 0, mask = 0;
    if (arena.dword(kShownCar) != arena.dword(kCar))
        return kReopen;
    if (std::int32_t(arena.dword(kClock)) > std::int32_t(arena.dword(kPageSince) + kPageTicks))
    {
        arena.setDword(kEra, arena.dword(kEra) + 1);
        if (const nfs::u32 art = historyPageFrom(app, back, mask))
            showHistoryPage(arena, menu, art, back, mask, true);
        arena.setDword(kPageSince, arena.dword(kClock));
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * compare and compare2
 * ------------------------------------------------------------------------- */

/* 0x4543f0: a car's picture for compare, centred on the bottom of a bitmap
 * of 288x224, as the texture it replaces or a new one.  The picture goes by
 * the car's stem in lower case, which the record is left with. */
nfs::u32 frontend::showcase::comparePicture(App* app, u32 car, u32 replaced)
{
    constexpr std::int32_t kWide = 0x120, kHigh = 0xe0;
    Arena arena(app);
    const nfs::u32 art =
        shapesLoadedAt(arena, formatted(arena, kTwoStrings.address, arena::Words{kArtFolder, kCompareFile.address}));
    const nfs::u32 stem = carFileStem(app, car);
    for (nfs::u32 at = stem; arena.byte(at) != 0; ++at)
    {
        const std::uint8_t c = arena.byte(at);
        if (arena.byte(kCharTraits + std::uint8_t(c + 1)) & kCharUpper)
            arena.setByte(at, std::uint8_t(crt::tolower(arena.app(), c)));
    }
    const nfs::u32 bitmap = frontend::ealibrary::windowBitmapCreateDefault(
        app, nfs::u32(kWide), nfs::u32(kHigh), 0x20u, 0x10u);
    frontend::eadisplay::bitmapDrawInto(app, bitmap);
    frontend::ealibrary::drawClearClip(app, clearColour(arena));
    if (stem != 0)
    {
        if (const nfs::u32 shape = ea::shapeLocated(app, art, stem))
        {
            const std::int32_t left = kWide - std::int16_t(arena.word(shape + 4));
            const std::int32_t top = kHigh - std::int16_t(arena.word(shape + 6));
            frontend::ealibrary::shapeDrawKeyedAtHotspot(app, shape, nfs::u32(left / 2),
                                                                         nfs::u32(top));
            frontend::eadisplay::bitmapDrawToScreen(app);
        }
    }
    const nfs::u32 texture = shapeTexture(arena, arena.dword(bitmap + kBitmapShape), replaced);
    frontend::ealibrary::windowBitmapFree(app, bitmap);
    return texture;
}

namespace
{

/* The two cars to compare, unless the screen comes back from the other page:
 * the one the screen before was about, and the opponent's on the right if it
 * is a car of the game's, or the same again.  0x453500's -1 is taken for a
 * car; only a car 0 keeps the old one, as the game has it. */
void chooseCompareCars(Arena& arena)
{
    if (arena.dword(kLastAction) == kReopen)
        return;
    if (frontend::showcase::resolveCar(arena.app()) != 0)
        arena.setDword(kCompareLeftCar, frontend::showcase::resolveCar(arena.app()));
    const std::int32_t opponent = std::int32_t(gameSettings(arena).opponentClass);
    arena.setDword(kCompareRightCar, opponent > 3 ? nfs::u32(opponent) - kOpponentsFirstCar : arena.dword(kCompareLeftCar));
}

}  // namespace

/* 0x454500, compare as it opens: the cars and their pictures. */
nfs::u32 frontend::showcase::compareEnter(App* app)
{
    Arena arena(app);
    chooseCompareCars(arena);
    arena.setDword(kCompareLeftShown, arena.dword(kCompareLeftCar));
    arena.setDword(kCompareRightShown, arena.dword(kCompareRightCar));
    arena.setDword(kCompareLeftPicture, comparePicture(app, arena.dword(kCompareLeftCar), 0));
    arena.setDword(kCompareRightPicture, comparePicture(app, arena.dword(kCompareRightCar), 0));
    return 0;
}

/* 0x454690, compare on every pass: on to compare2 when asked, and a picture
 * again for a car changed. */
nfs::u32 frontend::showcase::compareFrame(App* app)
{
    Arena arena(app);
    nfs::u32 result = 0;
    if (arena.dword(kCompareFigures) != 0)
    {
        arena.setDword(kAfterScreen, kCompare2Name.address);
        result = kReopen;
    }
    const auto follow = [&](nfs::u32 car, nfs::u32 shown, nfs::u32 picture) {
        const nfs::u32 now = arena.dword(car);
        if (now != arena.dword(shown))
        {
            arena.setDword(shown, now);
            arena.setDword(picture, comparePicture(app, now, arena.dword(picture)));
        }
    };
    follow(kCompareLeftCar, kCompareLeftShown, kCompareLeftPicture);
    follow(kCompareRightCar, kCompareRightShown, kCompareRightPicture);
    return result;
}

/* 0x454580, compare2 as it opens: the cars, the bar and the four arrows. */
nfs::u32 frontend::showcase::compare2Enter(App* app)
{
    Arena arena(app);
    chooseCompareCars(arena);
    arena.setDword(kCompare5d4, 0);
    arena.setDword(kCompare574, 0);
    const nfs::u32 art = shapesLoadedAt(arena, formatted(arena, kCompareArt.address, arena::Words{kArtFolder}));
    const ArenaString& bar = (arena.byte(kDisplayFlags) & kNoTranslucency) ? kBarOpaque : kBarBlended;
    const nfs::u32 shape = frontend::ealibrary::shapeFileFind(app, art, bar.address);
    arena.setDword(kCompareBar, shapeTexture(arena, shape, 0));
    for (std::size_t i = 0; i < std::size(kCompareArrows); ++i)
        arena.setWord(kCompareArrows[i], std::uint16_t(port::shapes::host::shapeNamed(
                                             app, kArrowNames[i].text)));
    return 0;
}

/* 0x454660, compare2 on every pass: back to compare when asked. */
nfs::u32 frontend::showcase::compare2Frame(App* app)
{
    Arena arena(app);
    if (arena.dword(kCompareFigures) != 0)
        return 0;
    arena.setDword(kAfterScreen, kCompareName.address);
    return kReopen;
}

/* ---------------------------------------------------------------------------
 * interior
 * ------------------------------------------------------------------------- */

/* 0x454cf0, the zoom slider moved: its value to the view, off the x87 and
 * as a float on the stack. */
nfs::u32 frontend::showcase::zoomMoved(App* app, u32 slider)
{
    const float value = float(frontend::glue::sliderValue(app, slider, 0));
    nfs::u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    // 0x4646e0 (port_view's storedIncremented) leaves eax as it came, which since sliderValue is called as C++
    // is no value of the game's: 0.
    port::view::storedIncremented(app, value);
    (void)bits;
    return 0;
}

/* 0x454d10, interior as it opens: the slider's handler, the slider at 0. */
nfs::u32 frontend::showcase::interiorEnter(App* app, u32 menu)
{
    Arena arena(app);
    const nfs::u32 slider = itemByCodelink(arena, menu, kZoomSlider).address();
    frontend::glue::sliderSetOnMove(app, slider, u32(menu::id::interiorZoomMoved));
    port::fields::sliderSetValueOf(app, slider, 0, 0);
    return 0;
}

/* 0x453200, 0x453290: whether the car has photographs, a history. */
nfs::u32 frontend::showcase::hasSlides(App* app, u32 car)
{
    Arena arena(app);
    return hasArt(arena, car, kSlidesOwn, kSlidesCommon);
}

nfs::u32 frontend::showcase::hasHistory(App* app, u32 car)
{
    Arena arena(app);
    return hasArt(arena, car, kHistoryOwn, kHistoryCommon);
}

/* 0x453830, 0x4543e0, showcase and history as they close. */
nfs::u32 frontend::showcase::showcaseExit(App* app)
{
    Arena arena(app);
    return stopDescription(arena);
}

nfs::u32 frontend::showcase::historyExit(App* app)
{
    Arena arena(app);
    return stopDescription(arena);
}

/* 0x453840, the button: the next photograph; slides, opened again, goes
 * back to the first if there is no such one. */
nfs::u32 frontend::showcase::nextSlide(App* app)
{
    Arena arena(app);
    arena.setDword(kSlide, arena.dword(kSlide) + 1);
    return kReopen;
}

}
