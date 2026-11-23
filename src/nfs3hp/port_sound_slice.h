#ifndef NFS3HP_PORT_SOUND_SLICE_H
#define NFS3HP_PORT_SOUND_SLICE_H

#include "port_snd.h"
#include "port_sound_calls.h"

#include <cstdint>
#include <initializer_list>
#include <string>

/* What the game's music, banks, race set-up, player's car sound and pursuit
 * (port_sound_music.cpp, port_sound_banks.cpp, port_sound_racesetup.cpp,
 * port_sound_player.cpp, port_sound_pursuit.cpp) share, besides port_snd.h's
 * library: the game's strings, and the functions of one that another calls as
 * C++.
 *
 * The rewrites call each other, the library and the other files' typed
 * functions as C++. */
namespace nfs3hp
{

// nfs3hp_main.cpp's: the track's index file as the game opens it, and its own
// stream file in place of the copy's (the port's music stream change).
void musicIndexOpened(const char* path);
void musicStreamFile(std::string& path);

namespace port
{

// port_sound_pursuit.cpp's beepsStarted (0x418930) and musicEventResumed (0x418c60) are port_sound_calls.h's.

/* A loop's safepoint, as the game's the game's code has one at each loop's
 * head: the arena's context handed over when another thread waits for it. */
inline void safepoint(App* app)
{
    app->safepoint();
}

// The game's folders: strings, by their place.
constexpr u32 kAudioDir = 0x7a2a34, kTempDir = 0x7a2734;
constexpr u32 kFormatTwo = 0x536890;  // "%s%s"

/* A string of the game's, its length not counting the end. */
inline u32 textLength(App* app, u32 at)
{
    u32 n = 0;
    while (app->getMemory<uint8_t>(at + n) != 0)
        ++n;
    return n;
}

/* The game's inlined strcpy: `from` to `to`, two bytes a turn, its end too. */
inline void copyText(App* app, u32 to, u32 from)
{
    u32 at = from;
    for (u32 i = 0;; i += 2)
    {
        uint8_t c = app->getMemory<uint8_t>(at);
        app->getMemory<uint8_t>(to + i) = c;
        if (c == 0)
            break;
        c = app->getMemory<uint8_t>(at + 1);
        at += 2;
        app->getMemory<uint8_t>(to + i + 1) = c;
        if (c == 0)
            break;
    }
}

/* The game's inlined strcat: `from` after the end of the string at `to`. */
inline void appendText(App* app, u32 to, u32 from)
{
    copyText(app, to + textLength(app, to), from);
}

/* The game's rock-or-tech setting of its music: rock while its mode (the
 * bytes at 0x55eb2e) says -- 0x10, 0x20, or the next byte's bit 0. */
inline uint8_t gameMode(App* app) { return app->getMemory<uint8_t>(0x55eb2e); }
inline bool rockMode(App* app)
{
    return (gameMode(app) & 0x30) != 0 || (app->getMemory<uint8_t>(0x55eb2f) & 1) != 0;
}

// The music (port_sound_music.cpp), the banks, the race's set-up and the
// pursuit, as C++ for each other.
void musicStopped(App* app);
void musicStarted(App* app, int32_t tune, int32_t volume, int32_t own);
void bankLoaded(App* app, const char* file, int32_t slot, u32 flags);
void banksFreed(App* app);
// port_sound_race.cpp's 0x414830: the engines' sounds started.  (port_sound_calls.h's
// older declaration takes a third word that nothing reads.)
void engineSoundsStarted(App* app);

}  // namespace port
}  // namespace nfs3hp

#endif
