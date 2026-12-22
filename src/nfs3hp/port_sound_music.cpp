#include "game_settings.h"
#include "native_ea_files.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend_raceloading.h"
#include "crt.h"
#include "port_snd_calls.h"
#include "port_snd_play.h"
#include "port_snd_stream_calls.h"
#include "port_sound_slice.h"
#include "port_sound_music.h"

#include <SDL3/SDL.h>
#include <cstdint>
#include <string>

/* The game's music, rewritten (port.h says how): the CD stream it plays
 * through, the tune for the menus ("show") and for a race (the track's rock or
 * tech version) started on Pathfinder with its map, faded in and out, and the
 * effects' banks loaded and freed.  The port's change to the race music
 * (the port's music stream change's, before these were native) is here: the
 * track is played from its own file, not from a copy made at every race.
 *
 * The game's state: 0x6fbb54 set when there is no sound (no music either),
 * 0x552910 the music on, 0x552598 the music's CD stream, 0x570a50 the
 * Pathfinder map, 0x5525a0 the music playing, 0x55258c the menu tune
 * playing, 0x5525fc the menu tune picked, 0x552590 the race's own tune,
 * 0x552914 whether the menus' music plays (the race's calls of Pathfinder
 * need it; cleared when a tune has no files), 0x552854 tech (1) or rock,
 * 0x5525f8 the race's tune, 0x5525a8 the tunes' names, 0x7a2a34 the audio
 * directory, 0x7a2734 the temp directory, 0x6fbbe4 the track, 0x6fbbe8 the
 * music's volume, 0x6fbbec the menu music asked for.
 *
 * The functions call the game's streams, Pathfinder and its C library as C++. */
namespace nfs3hp
{
namespace port
{

namespace
{

// The game's state.
constexpr Var<int32_t> kEffectsOn{0x55290c}, kMusicOn{0x552910}, kMusicStream{0x552598};
constexpr Var<int32_t> kMusicMap{0x570a50}, kMusicPlaying{0x5525a0}, kMenuTune{0x55258c}, kMenuMusic{0x552914};
constexpr Var<int32_t> kTech{0x552854}, kRaceTune{0x5525f8};
constexpr Var<int32_t> kRaceStarted{0x55e88c};
constexpr Var<int32_t> kMenuSixAsked{0x552594};
constexpr Var<uint8_t> kMenuPick{0x5525fc}, kOwnTune{0x552590}, kMenuBack{0x552591};
constexpr Table<u32> kTuneNames{0x5525a8};
constexpr Table<int32_t> kCarMusicShare{0x5525d0};

// A bank of the game's: its SND handle, then at +8 the memory its header's
// copy is in (0x571124 and 0x57112c).
#pragma pack(push, 1)
struct GameBank
{
    int32_t handle;
    int32_t other;
    u32 copy;
};
#pragma pack(pop)
constexpr Records<GameBank> kGameBanks{0x571124};
constexpr int32_t kBankCopyCount = 0x17;

// The menus' tunes the code names.
constexpr int32_t kMenuTunePicked = 0x16, kMenuTuneSecond = 0x17, kMenuTuneSix = 0x18, kNoTune = 0x63;
constexpr u32 kBankNotKept = 7;  // what SND answers when it wants the header copied out

// The ends of a tune's file name: rock and tech, the track's index, its stream.
constexpr u32 kRockEnd = 0x5368d8, kTechEnd = 0x5368e0, kIndexOwn = 0x5368e8, kIndexMenu = 0x5368f0;
constexpr u32 kStreamEnd = 0x5368f8;

/* The race's tune for the track the game is on: by its number (3 to 12),
 * at random of 5 for the others. */
int32_t raceTune(App* app)
{
    static const int32_t tunes[] = {0, 0, 1, 1, 2, 2, 3, 3, 8, 8};
    const uint32_t t = uint32_t(gameSettings(app).musicMode) - 3;
    return t <= 9 ? tunes[t] : int32_t(nextRandom(app) % 5);
}

/* Whether the race's music is the tech version: not while the game's mode
 * says rock; the track 1's always, else when the tech is to be (track 0
 * never). */
bool techMusic(App* app)
{
    const int32_t t = gameSettings(app).musicMode;
    return !rockMode(app) && (t == 1 || (t != 0 && kTech(app) == 1));
}

/* Whether file `name` is there and not empty. */
bool fileFilled(App* app, const std::string& name)
{
    u32 handle = 0, start = 0, size = 0;
    if (ea::host::errorsAsOpened(app, name.c_str(), &handle, &start, &size, 0) == 0)
        return false;
    ea::closeChecked(app, handle);
    return size != 0;
}

/* The map of the tune whose files are named `name` before their endings,
 * loaded from the one ending in `index`.  0 with that file or the tune's
 * stream missing or empty: the tune is not started then, and 0x552914 is
 * cleared, as the race's calls of Pathfinder with no map are Errors. */
u32 tuneMapLoaded(App* app, const std::string& name, u32 index)
{
    const std::string file = name + arena::text(app, index);
    u32 map = 0;
    if (fileFilled(app, file) && fileFilled(app, name + arena::text(app, kStreamEnd)))
        map = ea::host::loadWhole(app, file.c_str(), 0x10);
    if (map == 0)
    {
        SDL_Log("[MUSIC] %s or the .mus beside it is missing or empty: no music", file.c_str());
        kMenuMusic.set(app, 0);
        kMusicPlaying.set(app, 0);
    }
    return map;
}

/* The music stopped, if it plays: faded out and waited for, the stream
 * purged, Pathfinder ended and its map freed.  The fade, 1 second, goes by the
 * sound's own clock, which stands still while the phone's output does: after 3
 * seconds the music is cut. */
void stopMusic(App* app)
{
    if (gameSettings(app).installIsRemote == 0 && kMusicPlaying(app) != 0 && kMusicOn(app) != 0)
    {
        stream::fadeStream(app, 0x64, 0);
        const Uint64 from = SDL_GetTicks();
        for (;;)
        {
            safepoint(app);
            const int32_t volume = stream::streamVolume(app);
            if (volume <= 0)
                break;
            stream::runDueTasks(app, 0u);
            if (SDL_GetTicks() - from > 3000)
            {
                SDL_Log("[MUSIC] the sound stands still: the music stopped without its fade");
                break;
            }
            ea::sleepFor(app, 1u);
        }
        stream::purgeStreamer(app);
        kMusicPlaying.set(app, 0);
        stream::pathRestore(app);
        const u32 map = u32(kMusicMap(app));
        if (map != 0)
        {
            ea::purgeBlock(app, map);
            kMusicMap.set(app, 0);
        }
    }
}

}  // namespace

/* 0x4109d0's: the music stopped, if it plays (stopMusic). */
void musicStopped(App* app)
{
    stopMusic(app);
}

/* 0x4104f0's: tune `tune` started at `volume` -- a menu's (0x16 the one
 * picked, 0x17 and 0x18 the sixth) or a race's (below 10: rock or tech, from
 * its .lin index when `own` says so, else its .map) -- on Pathfinder, faded
 * in. */
void musicStarted(App* app, int32_t tune, int32_t volume, int32_t own)
{
    // The tune's name and its path.
    std::string name, path;
    if (tune == kNoTune)
    {
        tune = 0;
    }
    kOwnTune.set(app, 0);
    const int32_t quiet = gameSettings(app).installIsRemote;
    kMenuTune.set(app, kNoTune);
    if (quiet != 0 || kMusicOn(app) == 0 || tune > kMenuTuneSix)
        return;
    if (own != 0 && tune < 0xa)
        kOwnTune.set(app, 1);
    if (own == 0)
        kMenuMusic.set(app, 1);
    if (gameSettings(app).menuMusicAsked == 0)
    {
        // A tune of the menus' 6 at random (the sixth is the second): the
        // code divides EA's random number by 7 and takes the rest.
        const u32 random = nextRandom(app);
        uint8_t pick = uint8_t(random % 7 + 1);
        if (pick == 6)
            pick = 2;
        kMenuPick.set(app, pick);
    }
    else
    {
        kMenuPick.set(app, uint8_t(std::int32_t(gameSettings(app).menuMusicAsked)));
    }
    if (rockMode(app))
        kMenuPick.set(app, 1);
    if (tune == kMenuTuneSix)
    {
        name = crt::host::format(app, 0x5368c4, arena::Words{kAudioDir});
        kMenuTune.set(app, 6);
    }
    else if (tune == kMenuTunePicked)
    {
        name = crt::host::format(app, 0x5368cc, arena::Words{kAudioDir, kMenuPick(app)});
        kMenuTune.set(app, int32_t(kMenuPick(app)));
    }
    else if (tune == kMenuTuneSecond)
    {
        name = crt::host::format(app, 0x5368c4, arena::Words{kAudioDir});
    }
    else
    {
        if (tune >= 0xa)
            return;
        const int32_t pick = std::int32_t(gameSettings(app).musicMode) >= 3 ? kRaceTune(app) : tune;
        name = crt::host::format(app, kFormatTwo, arena::Words{kAudioDir, kTuneNames(app, pick)});
        name += arena::text(app, !rockMode(app) && kTech(app) == 1 ? kTechEnd : kRockEnd);
    }
    // The tune's name as it is spelt, its index file's and its stream's: the name before the endings.
    const u32 map = tuneMapLoaded(app, name, own != 0 && tune < 0xa ? kIndexOwn : kIndexMenu);
    if (map == 0)
        return;
    kMusicMap.set(app, int32_t(map));
    stream::pathInit(app, map);
    constexpr u32 kRing = 0x5dc;  // the stream's ring, in blocks
    path = name + arena::text(app, kStreamEnd);
    // 0x4e73d0 (SNDmastervol): the master volume muted while the stream starts.
    setMasterVolume(app, 0);
    stream::startPathStream(app, u32(kMusicStream(app)), path.c_str(), kRing);
    stream::fadeStream(app, 1, 0);
    setMasterVolume(app, 0x7f);
    stream::fadeStream(app, 0x64, volume);
    kMusicPlaying.set(app, 1);
}

/* The music, as the game's code calls the functions of it. */

/* 0x40feb0's: SND ended at the game's exit, with the sound or the music on. */
void soundExitFrom(App* app)
{
    if (kEffectsOn(app) != 0 || kMusicOn(app) != 0)
    {
        endLibrary(app);
    }
}

/* 0x40fed0: the music's old copy (<temp>temp.mus) made writable and deleted;
 * the result is the delete's, 0 with no copy there. */
int32_t musicCopyDeleted(App* app)
{
    // The copy's name (the code's 0x80 bytes).
    char name[0x80];
    crt::host::sprintf(app, name, 0x536880, arena::Words{kTempDir});
    const auto there = ea::host::fileThere(app, name);
    if (there == 0)
        return 0;
    // The file's attributes set to archive (0x20) first: the port keeps none, so there is
    // nothing to set; then it is deleted.
    const u32 deleted = crt::host::unlink(app, name);
    return std::int32_t(deleted);
}

/* 0x410030's: the race's music picked for track `track` -- its tune, rock or
 * tech -- before the race.  The game then copied the track to <temp>temp.mus,
 * turning the loading bar; the port plays the track where it lies, so that
 * part is not done (nor the buffer it copied through taken, nor the file's
 * name made up from the tune's, which only that copy used). */
void raceMusicPrepared(App* app, u32 track)
{
    // The tune's name; nothing reads it after the print.
    char name[0xac] = {};
    const int32_t quiet = gameSettings(app).installIsRemote;
    if (quiet != 0 || int32_t(track) >= 0xa)
        return;
    frontend::raceloading::stopCheck(app);
    if (kRaceStarted(app) != 0)
        return;
    if (std::int32_t(gameSettings(app).musicMode) < 3)
    {
        crt::host::sprintf(app, name, kFormatTwo, arena::Words{kAudioDir, kTuneNames(app, int32_t(track))});
    }
    else
    {
        const int32_t tune = raceTune(app);
        kRaceTune.set(app, tune);
        crt::host::sprintf(app, name, kFormatTwo, arena::Words{kAudioDir, kTuneNames(app, tune)});
        const int32_t t = gameSettings(app).musicMode;
        if (t == 0xb)
        {
            // Tech or rock at random, the track 11's.
            const bool tech = nextRandom(app) % 100 <= 0x32;
            kTech.set(app, tech ? 1 : 0);
        }
        else
        {
            kTech.set(app, (t & 1) != 0 ? 0 : 1);
        }
    }
}

/* 0x410330's: the music's CD stream made (300 KB of ring, 16 KB blocks), when
 * the music is on. */
void musicStreamMade(App* app)
{
    if (gameSettings(app).installIsRemote == 0 && kMusicOn(app) != 0)
    {
        const int32_t made = stream::makeFirstStream(app, 0x4b000u, 0x4000u, 0u);
        kMusicStream.set(app, made);
    }
}

/* 0x410370: the same, `kilobytes` KB of ring. */
void musicStreamOf(App* app, u32 kilobytes)
{
    if (gameSettings(app).installIsRemote == 0 && kMusicOn(app) != 0)
    {
        const int32_t made = stream::makeFirstStream(app, kilobytes << 10, 0x4000u, 0u);
        kMusicStream.set(app, made);
    }
}

/* 0x4103a0's: the music after a change of setting `setting` (`menuBack`:
 * the menus' tune back): the menu's tune, or the race's for a track (3..12,
 * rock or tech by the setting's evenness) -- restarted. */
void musicAfterSettingOf(App* app, u32 setting, u32 menuBack)
{
    // The menu's tune started again.
    const auto menu = [&]() {
        stopMusic(app);
        musicStarted(app, kMenuTunePicked, std::int32_t(gameSettings(app).menuMusicVolume), 0);
        kMenuBack.set(app, 1);
    };
    if (menuBack != 0)
        return menu();
    const int32_t track = gameSettings(app).musicMode;
    if (track < 3 || track > 0xc)
    {
        if (kMenuBack(app) != 0)
        {
            kMenuBack.set(app, 1);
            return;
        }
        return menu();
    }
    kTech.set(app, int32_t(setting) % 2 != 0 ? 0 : 1);
    const int32_t tune = raceTune(app);
    kRaceTune.set(app, tune);
    stopMusic(app);
    musicStarted(app, 0, std::int32_t(gameSettings(app).raceMusicVolume), 1);
    kMenuBack.set(app, 0);
}

/* 0x410460's: the menus' tune 0x18 while there is no other asked for (6).  The tasks the music's stop runs
 * read the code's frame pointer, which was never set there: they find 0. */
void musicMenuSixOf(App* app)
{
    kMenuSixAsked.set(app, 1);
    if (gameSettings(app).menuMusicAsked != 6 && kMenuTune(app) != 6)
    {
        stopMusic(app);
        musicStarted(app, kMenuTuneSix, std::int32_t(gameSettings(app).menuMusicVolume), 0);
    }
}

/* 0x4107c0's: a race's music started -- tune `tune` (the race's when `own`
 * says so), rock or tech, at volume `volume` less the car's own share for the
 * tech -- from the track's own file, by the port's change. */
void raceMusicStarted(App* app, u32 tuneAsked, u32 volume, u32 own)
{
    int32_t tune = int32_t(tuneAsked);
    constexpr u32 kRing = 0x5dc;
    if (tune == kNoTune)
        tune = 0;
    kOwnTune.set(app, 0);
    const int32_t quiet = gameSettings(app).installIsRemote;
    if (quiet != 0 || kMusicOn(app) == 0 || tune >= 0xa)
        return;
    u32 pick;
    if (own != 0)
    {
        kMenuMusic.set(app, quiet);
        kOwnTune.set(app, 1);
        pick = u32(kRaceTune(app));
    }
    else
    {
        kMenuMusic.set(app, 1);
        pick = u32(tune);
    }
    // The tune's name: the audio directory, the tune, rock or tech, and the index file's ending.
    std::string name = crt::host::format(app, kFormatTwo, arena::Words{kAudioDir, kTuneNames(app, int32_t(pick))});
    name += arena::text(app, techMusic(app) ? kTechEnd : kRockEnd);
    const u32 index = own != 0 ? kIndexOwn : kIndexMenu;
    const u32 map = tuneMapLoaded(app, name, index);
    if (map == 0)
        return;
    name += arena::text(app, index);
    musicIndexOpened(name.c_str());
    kMusicMap.set(app, int32_t(map));
    stream::pathInit(app, map);
    name = crt::host::format(app, 0x536900, arena::Words{kTempDir});
    name += arena::text(app, kStreamEnd);
    musicStreamFile(name);
    stream::startPathStream(app, u32(kMusicStream(app)), name.c_str(), kRing);
    stream::fadeStream(app, 1, 0);
    u32 level = volume;
    if (gameSettings(app).musicMode == 1 || kTech(app) == 1)
    {
        // The tech's music less the car's own share of it.
        level = volume - u32(kCarMusicShare(app, std::int32_t(gameSettings(app).track)));
        if (int32_t(level) < 0)
            level = 0;
    }
    stream::fadeStream(app, 0x64, int32_t(level));
    kMusicPlaying.set(app, 1);
}

/* 0x410aa0's: the music's stream ended: the streamer's restore, the stream
 * deleted. */
void musicStreamEndOf(App* app)
{
    if (gameSettings(app).installIsRemote == 0 && kMusicOn(app) != 0)
    {
        stream::restoreStreamer(app);
        stream::deleteCdStream(app, u32(kMusicStream(app)));
        kMusicStream.set(app, 0);
    }
}

/* 0x410ad0's: the 23 banks' header copies freed. */
void banksFreed(App* app)
{
    for (int32_t i = 0; i < kBankCopyCount; ++i)
    {
        GameBank& bank = kGameBanks(app, i);
        const u32 copy = bank.copy;
        if (copy == 0)
            continue;
        ea::purgeBlock(app, copy);
        bank.copy = 0;
    }
}

/* 0x410b20's: every bank removed from SND, the first's copy freed. */
void banksRemoveOf(App* app)
{
    removeEveryBank(app, -1);
    GameBank& first = kGameBanks(app, 0);
    if (first.copy != 0)
    {
        ea::purgeBlock(app, first.copy);
        first.copy = 0;
    }
}

/* 0x410b50's: bank file `file` (".bnk" added) loaded into slot `slot` and
 * added to SND (`flags` for the load): kept whole, or (SND asks for it, 7)
 * its header copied out and the file freed; an empty file is no bank, its
 * handle -1.  The word SNDbankadd puts the handle in starts as the code's frame
 * had it, 0 (SND leaves it as it lay before SNDinit, and the code reads it all
 * the same).  Nothing reads what the code gave back (the handle, or the file's
 * address with the effects off). */
void bankLoaded(App* app, const char* file, int32_t slot, u32 flags)
{
    u32 handle = 0;
    if (kEffectsOn(app) == 0)
        return;
    const std::string buffer = std::string(file) + arena::text(app, 0x536908);
    const auto loaded = ea::host::loadWhole(app, buffer.c_str(), flags);
    const u32 data = u32(loaded);
    GameBank& bank = kGameBanks(app, slot);
    if (data == 0)
    {
        SDL_Log("[SND] %s is empty: its sounds are not played", buffer.c_str());
        bank.copy = 0;
        bank.handle = -1;
        return;
    }
    const int32_t added = bankAdded(app, handle, data);
    u32 kept = data;
    if (u32(added) == kBankNotKept)
    {
        const int32_t headerSize = bankHeaderSize(app, int32_t(handle));
        const u32 size = u32(headerSize);
        const auto reserved = ea::reserved(app, 0x53688c, size, flags);
        const u32 copy = u32(reserved);
        copyBankHeader(app, copy, int32_t(handle));
        ea::purgeBlock(app, data);
        kept = copy;
    }
    bank.copy = kept;
    bank.handle = int32_t(handle);
}

}  // namespace port
}  // namespace nfs3hp
