#include "native_frontend_view.h"
#include "crt.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_loop.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_showcase.h"
#include "native_load_cardb.h"
#include "native_graphics.h"
#include <nfs3hp.h>
#include <iterator>
#include <string>

/* The pan-and-zoom widget's tiles and its state, decompiled: what is left of it
 * outside src/nfs3hp/port_view.cpp, which draws the tiles and moves the view.
 *
 *   the tiles     five pictures, 0000 to 0004, of one .fsh: their records made
 *                 (0x464700, the first load), or the textures those records
 *                 hold filled again (0x4647a0, the next picture on the same
 *                 textures);
 *   the interior  the picture of the car the showcase has asked for, loaded when
 *                 the car changes (0x464eb0, every frame from frameOfView);
 *   its state     what the widget's table (0x557a28) answers at +0x14 (0x4652f0).
 *
 * All of the game's state stays in arena memory.  What each function leaves in
 * eax and in the registers it does not save is kept: Watcom's callers may go on
 * with them.
 *
 * Plan step 5: each function a typed core in frontend::view (native_frontend_view.h), in a frame
 * of its own where the game's function has one (fe::Locals).  A core of this file calls another as
 * C++, and the typed cores of other files too. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::u32;
using App = nfs::App;


/* ---------------------------------------------------------------------------
 * The tiles
 * ------------------------------------------------------------------------- */

constexpr ArenaString kPathFormat = { 0x53ab0c, "%s%s" };
constexpr ArenaString kTileNameFormat = { 0x53ab14, "%04d" };
constexpr ArenaString kTilesStrings[] = { kPathFormat, kTileNameFormat };

constexpr u32 kTiles = 0x67895c;                 // the widget's records: port_view's grid draws them
constexpr u32 kTileBytes = 44;
constexpr u32 kTileTexture = 4;                  // the texture's handle in a record
constexpr u32 kTileCount = 5;
constexpr u32 kTileSide = 0x100;                 // pixels
constexpr u32 kTileFormat = 3;
// The block's flags.  The game sets edx to them before the sprintf, which keeps it, for the load after.
constexpr u32 kLoadFlags = 0x10;

/* The file of the tiles, its path (kPathFormat's folder and name) a host string. */
u32 loadTileFile(App* app, const char* path)
{
    return ea::host::loadWhole(app, path, kLoadFlags);
}

/* The path of the tiles' file: folder + fileName, as sprintf makes it. */
std::string tilePath(Arena& arena, u32 folder, u32 fileName)
{
    return crt::host::format(arena.app(), kPathFormat.address,
                                                            arena::Words{folder, fileName});
}

/* A tile's name, 0000 to 0004. */
std::string tileName(Arena& arena, u32 tile)
{
    return crt::host::format(arena.app(), kTileNameFormat.address,
                                                            arena::Words{tile});
}

/* 0x4647a0's work on the tiles' file's path, a host string: the records' textures filled from
 * the file, then the file freed. */
u32 fillTilesFrom(App* app, const char* path)
{
    Arena arena(app);
    const u32 file = loadTileFile(app, path);
    for (u32 tile = 0; tile < kTileCount; ++tile)
    {
        const std::string name = tileName(arena, tile);
        const u32 shape = frontend::ealibrary::host::shapeFileFind(app, file, name.c_str());
        const u32 texture = arena.dword(kTiles + kTileBytes * tile + kTileTexture);
        graphics::shapeIntoTextureOf(app, texture, shape, kTileSide, kTileFormat);
    }
    return ea::purgeBlock(app, file);
}

}  // namespace

/* 0x464700: the tiles' records made from folder + fileName (host strings), then the file freed.  With no
 * file a tile's name goes in the arena: the game's code hands the name's address as the shape. */
nfs::u32 frontend::view::makeTiles(App* app, const char* fileName, const char* folder)
{
    Arena arena(app);
    const u32 file = loadTileFile(app, (std::string(folder) + fileName).c_str());
    for (u32 tile = 0; tile < kTileCount; ++tile)
    {
        const std::string name = tileName(arena, tile);
        // The tile's texture made: (file, name, side, record), the format on the stack.  With no file
        // the game's code takes the name's address for the shape: the name in the arena stands for it.
        if (file != 0)
        {
            rendereffects::host::loadShapeTexture(app, file, name.c_str(), kTileSide,
                                                                kTiles + kTileBytes * tile, kTileFormat);
        }
        else
        {
            const arena::LocalText named(app, name.c_str());
            rendereffects::loadShapeTexture(app, file, named.address(), kTileSide,
                                                          kTiles + kTileBytes * tile, kTileFormat);
        }
    }
    return ea::purgeBlock(app, file);
}

/* 0x4647a0: the same records' textures filled from folder + fileName, then the
 * file freed. */
nfs::u32 frontend::view::fillTiles(App* app, u32 fileName, u32 folder)
{
    Arena arena(app);
    return fillTilesFrom(app, tilePath(arena, folder, fileName).c_str());
}

/* ---------------------------------------------------------------------------
 * The interior
 * ------------------------------------------------------------------------- */

namespace
{

constexpr ArenaString kInteriorFormat = { 0x53ab3c, "IN_%s.fsh" };
constexpr ArenaString kCredits = { 0x53ab48, "credits1" };
constexpr ArenaString kCreditsFormat = { 0x53ab54, "IN_%d.fsh" };
constexpr ArenaString kCarFolderFormat = { 0x53ab60, "%s\\%s\\" };
constexpr ArenaString kInteriorStrings[] = { kInteriorFormat, kCredits, kCreditsFormat, kCarFolderFormat };

constexpr u32 kScreenFade = 0x559c60;            // a screen's fade out: nothing is loaded under it
constexpr u32 kCar = 0x664794;                   // the car to show
constexpr u32 kShownCar = 0x664798;              // the car shown
constexpr u32 kInteriorCar = 0x678940;           // the car whose interior the tiles hold
constexpr u32 kCarRootOwn = 0x7a28b4;            // the folder of the cars' own folders
constexpr u32 kCarRootCommon = 0x7a3234;         // the folder of the others' art

/* The string at `address` as strcpy copies it, a host string. */
std::string stringAt(const Arena& arena, u32 address)
{
    std::string text;
    for (std::uint8_t c = arena.byte(address); c != 0; c = arena.byte(++address))
        text += char(c);
    return text;
}

}  // namespace

/* 0x464eb0: the car's interior on the tiles, when the car is not the one they
 * hold.  Under a fade, or with the same car, it does nothing. */
void frontend::view::loadInterior(App* app)
{
    Arena arena(app);
    if (arena.dword(kScreenFade) != 0)
        return;
    const u32 car = arena.dword(kCar);
    if (car == arena.dword(kInteriorCar))
        return;
    arena.setDword(kShownCar, car);
    arena.setDword(kInteriorCar, car);

    const auto formatted = [&](u32 format, const arena::Words& words) {
        return crt::host::format(arena.app(), format, words);
    };
    const u32 carFolder = load::folderOf(app, car);
    const u32 stem = frontend::showcase::carFileStem(app, arena.dword(kShownCar));
    std::string picture = formatted(kInteriorFormat.address, arena::Words{stem});
    std::string folder;

    const u32 screen = frontend::loop::currentMenuName(app);
    if (crt::strcmp(arena.app(), screen, kCredits.address) == 0)
    {
        // By the car's number there.  The folder copied is the game's own dead store:
        // both ways on write over it.
        picture = formatted(kCreditsFormat.address, arena::Words{arena.dword(kShownCar)});
        folder = stringAt(arena, kCarRootCommon);
    }

    if (load::flag4Of(arena.app(), arena.dword(kShownCar)) != 0)
        folder = formatted(kCarFolderFormat.address, arena::Words{kCarRootOwn, carFolder});
    else
        folder = stringAt(arena, kCarRootCommon);
    // 0x4647a0 with the two, on the path its sprintf makes of them ("%s%s"): the folder, then the
    // picture's name.
    fillTilesFrom(app, (folder + picture).c_str());
}

/* ---------------------------------------------------------------------------
 * The widget's state
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kDragging = 0x67894c;              // port_view's: the mouse drags the map
constexpr u32 kPanActive = 0x678950;             // port_view's: the map is panning
constexpr u32 kStateDragging = 2, kStatePanning = 1;
constexpr u32 kStateIdle = 0xfffffffd;           // -3

}  // namespace

/* 0x4652f0: the table's +0x14. */
nfs::u32 frontend::view::widgetState(App* app)
{
    const Arena arena(app);
    if (arena.dword(kDragging) != 0)
        return kStateDragging;
    return arena.dword(kPanActive) != 0 ? kStatePanning : kStateIdle;
}

}
