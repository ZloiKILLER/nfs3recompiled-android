#include "native_frontend_tracks.h"
#include "crt.h"
#include "game_settings.h"
#include "menu_records.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_frontend.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_cars.h"
#include "native_frontend_ealibrary.h"
#include "port.h"
#include "port_buttons.h"
#include "port_shapes.h"
#include "port_snd_play.h"
#include "port_sound_speech.h"
#include <cstdio>
#include <iterator>
#include <string>
#include "native_arena.h"

/* The screens a race's track is chosen on, decompiled:
 *
 *   location   MENUS/LOCATION.MNU: the track, its laps, its direction, mirror
 *              image, night and weather -- none of it in a series, which runs
 *              its own tracks;
 *   trkinfo    TRKINFO.MNU: the track's picture and map with its places named,
 *              and its description spoken once, in the game's language.
 *
 * location's every pass is the developer's recorder (0x426b00, in
 * native_frontend_cars.cpp with the cars').
 *
 * Each function a typed C++ function in frontend::tracks (native_frontend_tracks.h), its handlers
 * run through their IDs (menu_handlers_screens1.cpp).  It calls the other menu functions as C++. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using fe::Item;
using App = nfs::App;
using nfs::u32;

constexpr nfs::u32 kNetworkConnected = 0x7a22e0;

/* ---------------------------------------------------------------------------
 * location
 * ------------------------------------------------------------------------- */

constexpr ArenaString kLocationItems[] = {
    { 0x538e68, "LOCATION_TRACKS_LIST" },    { 0x538e80, "LOCATION_LAPS_BUTTON" },
    { 0x538e98, "LOCATION_LAPS_CASCADE" },   { 0x538eb0, "LOCATION_DIR_BUTTON" },
    { 0x538ec4, "LOCATION_DIR_CASCADE" },    { 0x538edc, "LOCATION_MIR_BUTTON" },
    { 0x538ef0, "LOCATION_MIR_CASCADE" },    { 0x538f08, "LOCATION_NIGHT_BUTTON" },
    { 0x538f20, "LOCATION_NIGHT_CASCADE" },  { 0x538f38, "LOCATION_WEATHER_BUTTON" },
    { 0x538f50, "LOCATION_WEATHER_CASCADE" },
};

}  // namespace

/* 0x4487e0, location as it opens: everything greyed out in a series. */
nfs::u32 frontend::tracks::locationEnter(App* app, u32 menu)
{
    Arena arena(app);
    for (const ArenaString& codelink : kLocationItems)
    {
        if (Item item = fe::findItem(arena, menu, codelink))
        {
            const std::uint32_t type = gameSettings(arena).raceType;
            item.setDisabled(type == 1 || type == 2);
        }
    }
    return 0;
}

/* 0x4487d0, location's every pass: the game's developer recorder (0x426b00), the track's turn saved as
 * pictures, which the port has not. */
nfs::u32 frontend::tracks::locationFrame(App* app)
{
    static_cast<void>(app);
    return 0;
}

/* ---------------------------------------------------------------------------
 * trkinfo
 * ------------------------------------------------------------------------- */

namespace
{

// The screen's state: shown, the description still to be spoken.
constexpr nfs::u32 kSpeakDescription = 0x559828;
constexpr nfs::u32 kInfoTrack = 0x677d8c;
constexpr nfs::u32 kInfo818 = 0x559818;
constexpr nfs::u32 kInfo81c = 0x55981c;
constexpr nfs::u32 kInfoD78 = 0x677d78;
constexpr nfs::u32 kFlagShape = 0x677d92;        // int16
constexpr nfs::u32 kInfoArt = 0x677d80;          // the track's .qfs, loaded
constexpr nfs::u32 kInfoD90 = 0x677d90;          // int16
// The tracks' art files and their map's places: a count for each track, and
// for each place the name of its shape (a format, with nothing to fill in).
constexpr nfs::u32 kTrackArtNames = 0x559620;
constexpr nfs::u32 kTrackPlaceCounts = 0x5597f4;
constexpr nfs::u32 kTrackPlaceNames = 0x5596d4;  // four for each track
constexpr std::int32_t kTracksWithPlaces = 9;
// The places' shapes and where they stand, int16 each.
constexpr nfs::u32 kPlaceShapes = 0x677d70;
constexpr nfs::u32 kPlaceX = 0x677d50;
constexpr nfs::u32 kPlaceY = 0x677d58;
constexpr nfs::u32 kPlaceCentreX = 0x677d68;
constexpr nfs::u32 kPlaceCentreY = 0x677d60;
constexpr nfs::u32 kArtFolder = 0x7a31b4;
constexpr nfs::u32 kDisplayFlags = 0x7a3a58;     // byte
constexpr std::uint8_t kNoTranslucency = 0x02;

// The game's.
// The description, a stream.
constexpr std::uint32_t kDescriptionVolume = 0x33;
constexpr nfs::u32 kSpeaking = 0x7dd838;
constexpr nfs::u32 kStreamHandle = 0x7dd844;
constexpr nfs::u32 kStreamBuffer = 0x7dd84c;
// The languages' folders (the 6th is the first's) and their speakers' names.
constexpr nfs::u32 kLanguageFolders[] = { 0x7a2b34, 0x7a2bb4, 0x7a2c34, 0x7a2cb4, 0x7a2d34, 0x7a2b34 };
constexpr nfs::u32 kLanguageSpeakers = 0x560b34;

constexpr ArenaString kFlag{ 0x539a88, "flag" };
constexpr ArenaString kArtName{ 0x539a90, "%s%s.qfs" };
constexpr ArenaString kInfoMask{ 0x539a9c, "trkinfomask" };
constexpr ArenaString kMask{ 0x539aa8, "mask" };

/* Half an int16, towards zero. */
std::int32_t half(std::int32_t value)
{
    return (value - (value >> 31)) >> 1;
}

/* sprintf's text of the format at `format` with `words`, made on the host (crt::host::format). */
std::string formatted(App* app, nfs::u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(app, format, words);
    return text;
}

/* The game's 0x4c9240 (port::descriptionLoaded), the description bank at the host path `path` loaded.  Its
 * eax. */
nfs::u32 descriptionLoaded(App* app, const std::string& path)
{
    return nfs::u32(port::descriptionLoaded(app, path.c_str()));
}

}  // namespace

/* 0x456200: the track's places on its map -- each one's shape, where it
 * stands and its centre; none for the tracks past the first nine, nor for the
 * first in a network race. */
nfs::u32 frontend::tracks::placeTrackPlaces(App* app)
{
    Arena arena(app);
    const std::int32_t track = std::int32_t(gameSettings(arena).track);
    if (track >= kTracksWithPlaces || (arena.dword(kNetworkConnected) != 0 && track == 0))
    {
        for (const nfs::u32 at : { 0x677d74u, 0x677d72u, 0x677d70u, 0x677d76u })
            arena.setWord(at, 0);
        return 0;
    }
    for (nfs::u32 i = 0;; ++i)
    {
        const nfs::u32 t = gameSettings(arena).track;
        if (std::int32_t(i) >= std::int32_t(arena.dword(kTrackPlaceCounts + 4 * t)))
            return t;
        const std::string name = formatted(app, arena.dword(kTrackPlaceNames + 16 * t + 4 * i), arena::Words({}));
        const nfs::u32 shape = ea::host::shapeLocated(app, arena.dword(kInfoArt), name.c_str());
        const nfs::u32 opaque = (arena.byte(kDisplayFlags) & kNoTranslucency) ? 0xffffffff : 0;
        const auto texture = port::shapes::host::artTextures(app, shape, std::int32_t(opaque));
        arena.setWord(kPlaceShapes + 2 * i, std::uint16_t(texture));
        const nfs::u32 place = arena.dword(shape + 0xc);
        const std::int32_t x = std::int32_t(place << 20) >> 20;
        const std::int32_t y = std::int32_t(place << 4) >> 20;
        arena.setWord(kPlaceX + 2 * i, std::uint16_t(x));
        arena.setWord(kPlaceY + 2 * i, std::uint16_t(y));
        arena.setWord(kPlaceCentreX + 2 * i, std::uint16_t(half(std::int16_t(arena.word(shape + 4))) + x));
        arena.setWord(kPlaceCentreY + 2 * i, std::uint16_t(half(std::int16_t(arena.word(shape + 6))) + y));
    }
}

/* 0x4568d0, trkinfo as it opens: the track's art, its mask, its places.  The art's name is made on
 * the host. */
nfs::u32 frontend::tracks::infoEnter(App* app, u32 menu)
{
    Arena arena(app);
    arena.setDword(kSpeakDescription, 1);
    arena.setDword(kInfoTrack, gameSettings(arena).track);
    arena.setDword(kInfo818, 0);
    arena.setDword(kInfo81c, 0);
    arena.setDword(kInfoD78, 0);
    arena.setWord(kFlagShape, std::uint16_t(port::shapes::host::shapeNamed(app, kFlag.text)));
    const std::string name = formatted(app, kArtName.address,
                                       arena::Words{kArtFolder, arena.dword(kTrackArtNames + 4 * gameSettings(arena).track)});
    // The game's code hands the loader "trkinfomask" in edx too, which it does not read.
    arena.setDword(kInfoArt, u32(port::buttons::host::shapesLoaded(app, name.c_str())));
    if (Item mask = fe::findItem(arena, menu, kInfoMask))
    {
        const nfs::u32 shape =
            frontend::ealibrary::shapeFileFind(app, arena.dword(kInfoArt), kMask.address);
        const auto texture = port::shapes::host::artTextures(app, shape, 0);
        port::record<menu::ImageItem>(app, mask.address()).shape = std::int16_t(texture);
    }
    const auto mapShape = port::buttons::mapShape(app, 0, 0);
    arena.setWord(kInfoD90, std::uint16_t(mapShape));
    placeTrackPlaces(app);
    return 0;
}

/* 0x4c94e0: the track's description spoken, from the language's folder. */
nfs::u32 frontend::tracks::speak(App* app, u32 language, u32 track)
{
    Arena arena(app);
    // The language's folder, for the six there are; for any other the code leaves its buffer as it
    // was: empty here.
    std::string folder;
    const nfs::u32 shown = frontend::appfiles::speechLanguage();
    if (shown < std::size(kLanguageFolders))
        folder = arena::text(app, kLanguageFolders[shown]);
    const nfs::u32 speaker = arena.dword(kLanguageSpeakers + 4 * language);
    // The path as sprintf's "%s%s%02x" makes it (kDescriptionName), on the host: the folder, the speaker's
    // name, the track in two hex digits.
    char number[16];
    std::snprintf(number, sizeof number, "%02x", unsigned(track));
    // (Every language's speaker is named in the exe's table: never a null name.)
    const char* const speakerName = arena::text(app, speaker);
    const std::string path = folder + (speakerName != nullptr ? speakerName : "") + number;
    const nfs::u32 started = descriptionLoaded(app, path);
    if (started != 0)
        arena.setDword(kSpeaking, 1);
    return started;
}

/* 0x456890, trkinfo on every pass: the description, once. */
nfs::u32 frontend::tracks::infoFrame(App* app)
{
    Arena arena(app);
    if (arena.dword(kSpeakDescription) != 0)
    {
        arena.setDword(kSpeakDescription, 0);
        speak(app, frontend::appfiles::speechLanguage(), gameSettings(arena).track);
        port::descriptionStarted(app, 0, kDescriptionVolume,
                                                       frontend::appfiles::speechLanguage());
    }
    return 0;
}

/* 0x4c9590: the description stopped, if it is spoken. */
nfs::u32 frontend::tracks::stopSpeaking(App* app)
{
    Arena arena(app);
    if (arena.dword(kSpeaking) == 0)
        return 0;
    port::descriptionStopped(app);
    // What the last call gave back.
    nfs::u32 left =
        u32(port::removeEveryBank(app, std::int32_t(arena.dword(kStreamHandle))));
    if (const nfs::u32 buffer = arena.dword(kStreamBuffer))
    {
        // The game's code hands it the edx the call before left, 0 in ebx and the buffer in ecx too,
        // which it does not read.
        left = ea::purgeBlock(app, buffer);
        arena.setDword(kStreamBuffer, 0);
    }
    arena.setDword(kSpeaking, 0);
    return left;
}

/* 0x456990, trkinfo as it closes: the description stopped. */
nfs::u32 frontend::tracks::infoExit(App* app)
{
    stopSpeaking(app);
    return 0;
}

}
