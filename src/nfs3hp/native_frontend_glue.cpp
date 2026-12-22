#include "native_frontend_glue.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "native_frontend_appwindow.h"
#include "native_frontend_draw.h"
#include "game_settings.h"
#include "native_controls_devices.h"
#include "native_ea_net.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_game.h"
#include "native_arena.h"
#include "os_threads.h"
#include "port_dialogs.h"
#include "port_snd_stream_calls.h"
#include "port_sound_music.h"
#include "native_ea_formats.h"
#include "port_text.h"
#include "native_graphics.h"
#include <lib/app.h>
#include <lib/file.h>
#include <SDL3/SDL.h>

#include <cerrno>
#include <cstdint>
#include <string>

/* What the main menu calls of the game's own: a race started or the game
 * left, the attract mode's movies, the sliders' entries, the mouse and the
 * keyboard as keys.
 *
 * The menus' widgets -- the lists by name, the buttons' and the lists' keys,
 * the HUD's art loaded -- are port_buttons.cpp's.  A slider (an item of a
 * screen, menu_records.h's SliderItem): its kind, the function its moves go to.
 *
 * The attract mode: after 0x1400 ticks of the clock (0x79c1a4) with the
 * mouse still and no dialog up, the music stops and the next of titleav.mad,
 * demoav1-3.mad plays from the movies' folder (0x7a32b4), unless movies are
 * off (0x7a1fdc); the keys flushed around it.  And the keyboard's ring
 * (0x7f6fe0, its read and write indexes and size at 0x7f7474, 0x7f747c,
 * 0x7f7480, under the lock at 0x7f7478) taken a key at a time; the network's
 * locks freed; the controls' bindings that are digital noted.  The menus'
 * text and the mouse put on their 640 by 480 screen are port_text.cpp's.
 *
 * Typed C++ (native_frontend_glue.h): each function's arguments its own, its
 * locals C++'s, what it calls called as C++ -- but the movie player, which
 * native_movie.cpp keeps behind the game's calling convention (moviePlayed
 * below). */
namespace nfs3hp
{
namespace frontend
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s16;
using nfs::s32;

// The menus.
constexpr u32 kNetworkRace = 0x7a22e0;
constexpr u32 kNetworkPlayers = 0x7a2274;   // the word at 0x7a2276 how many
constexpr u32 kNetworkPlayerReady = 0x79f5f8, kNetworkPlayerBytes = 0x60;
constexpr u32 kMouseX = 0x55e5e4, kMouseY = 0x55e5e8, kMouseClick = 0x55e5ec;
constexpr u32 kMouseButtons = 0x55e5f4, kMouseWheel = 0x55e5f8;
// The attract mode and the movies.
constexpr u32 kMoviesOff = 0x7a1fdc, kMovieFolder = 0x7a32b4;
constexpr u32 kClock = 0x79c1a4, kAttractSince = 0x55e548, kAttractMovie = 0x55e54c;
constexpr u32 kMouseBeforeX = 0x55e550, kMouseBeforeY = 0x55e554;
constexpr u32 kAttractTicks = 0x1400;
constexpr u32 kMovies[] = {0x53beac, 0x53beb8, 0x53bec4, 0x53bed0};   // titleav, demoav1-3.mad
// The network's locks.
constexpr u32 kNetworkLock = 0x55e5b8, kNetworkLock2 = 0x55ecb4, kNetworkLock3 = 0x55ecb8;
constexpr u32 kNetworkRecord = 0x79f918;
// The keyboard's ring.
constexpr u32 kKeyRing = 0x7f6fe0, kKeyRead = 0x7f7474, kKeyLock = 0x7f7478;
constexpr u32 kKeyWrite = 0x7f747c, kKeyRingSize = 0x7f7480;

u16 half(nfs::App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

/* mov r, [address]; sar r, 0x10: the word at address + 2, signed. */
u32 high(nfs::App* app, u32 address)
{
    return u32(s32(at(app, address)) >> 16);
}

menu::SliderItem& sliderAt(nfs::App* app, u32 slider)
{
    return port::record<menu::SliderItem>(app, slider);
}

/* The movie named `name` played (0x495bc0, native_movie's showmad) at its best quality, every frame: 3 its
 * quality, 1 its "software" word, a flag of its own for the tap it marks. */
void moviePlayed(nfs::App* app, const std::string& name)
{
    std::int32_t skip = 0;
    nfs3hp::movie::played(app, name.c_str(), skip, 3, 1);
}

}  // namespace

/* 0x43c000: whether binding eax is digital: 1 unless it is a controller's
 * (its low byte 1), then whether that controller (its top four bits) is a
 * game pad (4 in its record's first byte). */
nfs::u32 glue::bindingIsDigital(App* app, u32 binding)
{
    if (u32(s32(binding << 24) >> 24) != 1)
        return 1;
    const u32 controller = binding >> 28;
    return (std::uint8_t(gameSettings(app).deviceAt((controller * 17) * 8).kind) & 4) != 0 ? 1 : 0;
}

/* 0x43c040: the game mode's control set (0x4904d0) looked at: whether its
 * steering, throttle and brake are digital (0x6fd2dc on), and the second
 * player's (0x6fd348 on) with two on one screen.  It gives back the last one's. */
nfs::u32 glue::noteDigitalControls(App* app)
{
    const u32 set = controls::controlSets(app, gameSettings(app).playMode);
    u32 lastDigital = set;
    if (gameSettings(app).playMode == 1)
        for (u32 i = 0; i < 3; ++i)
        {
            lastDigital = bindingIsDigital(app, settingsAt<u32>(app, set + 0x38 + 4 * i));
            gameSettings(app).players[1].digital[i] = lastDigital;
        }
    for (u32 i = 0; i < 3; ++i)
    {
        lastDigital = bindingIsDigital(app, settingsAt<u32>(app, set + 4 + 4 * i));
        gameSettings(app).players[0].digital[i] = lastDigital;
    }
    return lastDigital;
}

/* 0x46c9b0: slider `slider`'s value -- a range's (kind 2) end `end` (0x46afd0),
 * 0 for kind 1, a single one's (0x469520) else -- as a float, which its code
 * leaves on the x87's stack. */
double glue::sliderValue(App* app, u32 slider, u32 end)
{
    // The code's float local, 0 to begin with.
    float value = 0.0f;
    const u16 kind = u16(sliderAt(app, slider).kind);
    // The table at 0x46c990: 0x46c9e0, 0x46c9ea, 0x46c9d6, 0x46c9e0, 0x46c9e0, 0x46c9e0.
    if (kind == 2)
    {
        const double two = draw::twoAxisValue(app, slider, end);
        value = float(two);
    }
    else if (kind != 1)
    {
        const double single = draw::sliderStoredValue(app, slider);
        value = float(single);
    }
    return nfs::Float(value);
}

/* 0x46cac0: the function slider `slider`'s moves go to (SliderItem::changed): an ID (menu_handlers.h). */
void glue::sliderSetOnMove(App* app, u32 slider, u32 function)
{
    sliderAt(app, slider).changed = function;
}

/* 0x46cca0: slider `slider`'s bar's colours, bl and dl (SliderItem's alphaOn and alpha, +0x3e and +0x3f). */
void glue::sliderSetColour(App* app, u32 slider, u32 second, u32 first)
{
    menu::SliderItem& s = sliderAt(app, slider);
    s.alphaOn = u8(first);
    s.alpha = u8(second);
}

/* Whether the file at `path` holds a picture of a movie: a MAD chunk (MADk,
 * MADm or MADe) among its first chunks, each a tag and its length, the header
 * counted in it, as the stream reads them.  The port's: copies of the game
 * with the movies cut out keep each movie's name as an empty or dummy file,
 * which showmad (0x495bc0) opens and then ends the game over, "no MAD chunks
 * found".  Their install.win pointed the movies' folder at the disc, where
 * the game found none and played none; the port's paths (installPathsSet)
 * find the dummies. */
bool holdsMovie(const std::string& path)
{
    nfs::File file(path.c_str(), nfs::File::Mode::read, nfs::File::Disposition::openExisting);
    if (!file)
    {
        SDL_Log("[MAD] %s: not opened (errno %d), not played", path.c_str(), errno);
        return false;
    }
    const u32 size = file.size();
    u32 where = 0;
    for (int chunk = 0; chunk < 64 && size >= 8 && where <= size - 8; ++chunk)
    {
        u8 header[8];
        u32 got = 0;
        if (file.seek(0, nfs::s32(where)) != where || !file.read(header, 8, &got) || got != 8)
        {
            SDL_Log("[MAD] %s: %u of 8 bytes read at %u of %u, not played", path.c_str(), got, where, size);
            return false;
        }
        if (header[0] == 'M' && header[1] == 'A' && header[2] == 'D'
            && (header[3] == 'k' || header[3] == 'm' || header[3] == 'e'))
            return true;
        const u32 length = u32(header[4]) | u32(header[5]) << 8 | u32(header[6]) << 16 | u32(header[7]) << 24;
        if (length < 8 || length > size - where)
        {
            SDL_Log("[MAD] %s: chunk %d at %u of %u bytes in a file of %u, not a movie, not played", path.c_str(),
                    chunk, where, length, size);
            return false;
        }
        where += length;
    }
    SDL_Log("[MAD] %s: %u bytes, no picture among its first chunks (a dummy), not played", path.c_str(), size);
    return false;
}

/* 0x4960e0: movie `movie` played from the movies' folder (0x7a32b4), when
 * movies are on and the file is there (0x4e0e60) -- and, the port's, holds a
 * movie (holdsMovie): the keys flushed
 * (0x4f0240), the buffers cleared, the music's stream ended; the movie
 * (0x495bc0) at the movies' best quality; the buffers cleared again, the keys
 * flushed, the music's stream made again.  1. */
nfs::u32 glue::playMovie(App* app, u32 movie)
{
    if (at(app, kMoviesOff) == 0)
    {
        // The folder's name and the movie's, one after the other (the code's buffer in its frame).
        const std::string folder = arena::text(app, kMovieFolder);
        const std::string name = folder + arena::text(app, movie);
        const bool there = ea::host::fileThere(app, name.c_str());
        if (!there)
            SDL_Log("[MAD] %s: not there, not played", name.c_str());
        if (there && holdsMovie(name))
        {
            ea::menuKeysFlushed(app);
            graphics::clearedTwice(app);
            port::musicStreamEndOf(app);
            moviePlayed(app, name);
            graphics::clearedTwiceAndReset(app);
            ea::menuKeysFlushed(app);
            port::musicStreamMade(app);
        }
    }
    return 1;
}

/* 0x4961e0: the attract mode's wait started again, from the clock now. */
void glue::resetAttractTimer(App* app)
{
    put(app, kAttractSince, at(app, kClock));
}

/* 0x496200: the main menu's attract mode, every pass: with movies on and it
 * not off (0x6fbb54), its wait started again while a dialog is up or as the
 * mouse moves (0); 0x1400 ticks on, the music stopped, the next of its four
 * movies played (0x55e54c, 0 to 3), the menus' tune started again, 1. */
nfs::u32 glue::attractMode(App* app)
{
    if (at(app, kMoviesOff) != 0 || gameSettings(app).installIsRemote != 0)
        return 0;
    // Whether a dialog is up (port_dialogs.cpp's).
    if (port::dialogs::dialogShownOf(app) != 0)
        resetAttractTimer(app);
    const bool moved = at(app, kMouseX) != at(app, kMouseBeforeX) || at(app, kMouseY) != at(app, kMouseBeforeY);
    if (moved)
    {
        put(app, kMouseBeforeX, at(app, kMouseX));
        put(app, kMouseBeforeY, at(app, kMouseY));
        resetAttractTimer(app);
        return 0;
    }
    const u32 waited = at(app, kClock) - at(app, kAttractSince);
    if (s32(waited) < s32(kAttractTicks))
        return 0;
    port::musicStopped(app);
    const u32 movie = at(app, kAttractMovie);
    // The table at 0x4961f0: 0x4962a3, 0x4962aa, 0x4962b1, 0x4962b8.
    if (movie <= 3)
    {
        playMovie(app, kMovies[movie]);
    }
    port::musicStarted(app, std::int32_t(0x16), std::int32_t(gameSettings(app).menuMusicVolume),
                            std::int32_t(0));
    put(app, kAttractMovie, u32(s32(at(app, kAttractMovie) + 1) % 4));
    resetAttractTimer(app);
    return 1;
}

/* 0x49a4d0: the network's three locks freed (0x4eb360) and forgotten, the
 * record at 0x79f918 cleared. */
void glue::freeNetworkLocks(App* app)
{
    // Lock `lock` freed (native_ea_threads.cpp's).
    const auto freeLock = [&](u32 lock) { ea::lockFreed(app, lock); };
    freeLock(at(app, kNetworkLock));
    put(app, kNetworkLock, 0);
    freeLock(at(app, kNetworkLock2));
    put(app, kNetworkLock2, 0);
    freeLock(at(app, kNetworkLock3));
    put(app, kNetworkLock3, 0);
    ea::clearBytes(app, kNetworkRecord, kNetworkPlayerBytes);
}

/* 0x49ab60: 1 when in a network race of two machines or more every other
 * machine's player (0x4a6690) is ready (0x79f5f8, 0x60 a player); else 0. */
nfs::u32 glue::allPlayersReady(App* app)
{
    if (at(app, kNetworkRace) == 0 || s16(half(app, kNetworkPlayers + 2)) < 2)
        return 0;
    for (u32 player = 1; s32(player) < s32(high(app, kNetworkPlayers)); ++player)
    {
        const u32 slot = u32(s32(s16(u16(ea::machineOfPlayerNumber(app, u32(s32(s16(u16(player)))))))));
        if (slot == 0xffffffff)
            return 0;
        if (byte(app, slot * 0x60 + kNetworkPlayerReady) == 0)
            return 0;
    }
    return 1;
}

/* 0x49c080: the mouse read into the menus' (0x55e5f4 its buttons, 0x55e5e4
 * and 0x55e5e8 the pointer, 0x55e5f8 the wheel) as a key: a button pressed,
 * the click forgotten (0x55e5ec) and Enter (0xd) for the left, Escape (0x1b)
 * for another; none, 0. */
nfs::u32 glue::mouseKey(App* app)
{
    // The port's mouse read (port_text.cpp).
    port::text::host::mouseRead(app, kMouseButtons, kMouseX, kMouseY, kMouseWheel);
    const u8 buttons = byte(app, kMouseButtons);
    if ((buttons & 0xf) == 0)
        return 0;
    put(app, kMouseClick, 0);
    return (buttons & 1) != 0 ? 0xd : 0x1b;
}

/* 0x49c1f0: whether the menus' pointer is inside box eax (y, x, width,
 * height, words), edges out. */
nfs::u32 glue::pointerInBox(App* app, u32 box)
{
    return pointerInBoxOf(app, s16(half(app, box)), s16(half(app, box + 2)), s16(half(app, box + 4)),
                          s16(half(app, box + 6)));
}

nfs::u32 glue::pointerInBoxOf(App* app, std::int32_t top, std::int32_t left, std::int32_t width, std::int32_t height)
{
    if (!(left < s32(at(app, kMouseX))))
        return 0;
    if (!(s32(u32(left) + u32(width)) > s32(at(app, kMouseX))))
        return 0;
    if (!(top < s32(at(app, kMouseY))))
        return 0;
    return s32(u32(height) + u32(top)) > s32(at(app, kMouseY)) ? 1 : 0;
}

/* 0x4cc970: the next key off the keyboard's ring, under its lock: its scan
 * code in the high word, its character -- the ring's, or the scan code's
 * with the shifts of its low byte (0x4f0010) -- in the low; keys without one
 * passed over; none, 0. */
nfs::u32 glue::nextKey(App* app)
{
    u32 scan = 0, character = 0;
    os::locks::enter(app, at(app, kKeyLock));
    for (;;)
    {
        const u32 write = at(app, kKeyWrite), read = at(app, kKeyRead);
        if (read == write || character != 0)
            break;
        const u32 entry = at(app, read * 4 + kKeyRing);
        // The entry's second byte (the code's local's, [ebp - 3]): its scan code.
        scan = (entry >> 8) & 0xff;
        character = u32(s32(entry) >> 16);
        if (character == 0)
        {
            // scan in eax and `write` in ecx are what the character function reads.
            const u32 typed = ea::scanCodeCharacter(app, scan, write);
            character = typed;
        }
        put(app, kKeyRead, u32(std::int64_t(s32(read + 1)) % s32(at(app, kKeyRingSize))));
        frontend::appwindow::waitingKeysQueued(app);  // the port's own
    }
    os::locks::leave(app, at(app, kKeyLock));
    return (scan << 16) | character;
}

}  // namespace frontend
}  // namespace nfs3hp
