#include "game_settings.h"
#include "native_ea_support.h"
#include "port_snd_stream_calls.h"
#include "port_snd_voices.h"
#include "port_sound_effects.h"
#include "port_sound_slice.h"

#include <cstdint>
#include <optional>

/* The pursuit's sound, rewritten (port.h says how): the music's intensity
 * following the chase's (Pathfinder's events and its control, each change
 * traced), the cops' warning beeps counted down, an effect of the cops' bank.
 *
 * The game's state: 0x552844 each player's chase level, 0x55283c the beeps
 * left, 0x571110 the beep's sound, 0x552838 the music's level (-1: none
 * asked for, else 0 or 100), 0x552834 the event the music plays outside a
 * chase, 0x55284c the chase music on. */
namespace nfs3hp
{
namespace port
{

namespace
{

constexpr Table<int32_t> kChaseLevels{0x552844}, kBeeps{0x55283c}, kBeepSounds{0x571110};
constexpr Var<int32_t> kMusicLevel{0x552838}, kChaseMusic{0x55284c}, kCopBank{0x571160};
constexpr Var<int32_t> kMusicOn{0x552910}, kMenuMusic{0x552914};
constexpr Var<uint8_t> kCalmEvent{0x552834}, kOwnTune{0x552590};

// The pan of the player's side in the split screen, else the middle.
u32 sideOf(App* app, u32 player)
{
    if (gameSettings(app).playMode != 1)
        return 0;
    return player != 0 ? 0xc000 : 0x3fff;
}

}  // namespace

/* 0x4188a0's: player `player`'s beeps: when the last is done and there are
 * more, the next -- the high one (0x31) while below the chase's level. */
void copBeepsTicked(App* app, u32 player)
{
    const int32_t p = int32_t(player);
    const u32 side = sideOf(app, player);
    if (kBeeps(app, p) != 0)
    {
        const int32_t status = soundStatus(app, u32(kBeepSounds(app, p)));
        if (status != 0)
        {
            const u32 effect = kChaseLevels(app, p) < kBeeps(app, p) ? 0x31 : 0x30;
            const int32_t beep = bankEffect(app, kCopBank(app), int32_t(effect), 0x7f, side, uint8_t(0x40));
            kBeepSounds.set(app, p, beep);
            kBeeps.set(app, p, int32_t(u32(kBeeps(app, p)) - 1));
        }
    }
}

/* 0x418930: player `player`'s beeps started: `count` of them, the first
 * high.  The beep's handle. */
int32_t beepsStarted(App* app, int32_t count, int32_t player)
{
    kBeeps.set(app, player, count);
    const int32_t sound = bankEffect(app, kCopBank(app), 0x31, 0x7f,
                                                                 sideOf(app, u32(player)), uint8_t(0x40));
    kBeepSounds.set(app, player, sound);
    return sound;
}

/* 0x418c30's core: copEffect for `effect`. */
int32_t copEffectPlayed(App* app, int32_t effect)
{
    const int32_t bank = kCopBank(app);
    return bankEffect(app, bank, effect, 0x7f, 0u, uint8_t(0x40));
}

/* 0x418c60: the music's event back after an interruption (the race's own
 * music on, playing, not muted): the chase's, or the calm one. */
void musicEventResumed(App* app)
{
    if (kMenuMusic(app) != 0 && kMusicOn(app) != 0 && gameSettings(app).installIsRemote == 0 && gameSettings(app).raceMusicVolume != 0
        && kOwnTune(app) == 0)
    {
        stream::pathEventInterrupt(app, 0);
        // The chase's event while the music has a level of its own, else the calm one.
        const u32 event = kMusicLevel(app) != -1 ? 1 : u32(kCalmEvent(app));
        stream::pathEvent(app, int32_t(event), 0);
        return;
    }
}

/* 0x418990's: player `player`'s chase at level `level`: the beeps when it
 * rises; the race's music (player one's, its own music on) following -- the
 * chase's event when the chase starts, its level up at 4 and on, down at 2,
 * the calm event back when it ends. */
void chaseLevelSet(App* app, int32_t level, int32_t player)
{
    // The game's trace, compiled out (its words, 0x64, 1 and the text, the caller's to push): nothing.
    const auto trace = [&](u32) { ea::traceOff(app); };
    // Pathfinder's event and control, as C++.
    const auto event = [&](u32 first, u32 second) {
        stream::pathEvent(app, int32_t(first), int32_t(second));
    };
    const auto control = [&](u32 first) { stream::pathControl(app, int32_t(first)); };
    /* The beeps for a rise: false when the level is as it was (nothing more
     * to do). */
    const auto rise = [&]() {
        const int32_t was = kChaseLevels(app, player);
        if (level == was)
            return false;
        if (level > was)
            beepsStarted(app, level, player);
        return true;
    };
    const auto keep = [&] { kChaseLevels.set(app, player, level); };
    const bool music = kMusicOn(app) != 0 && gameSettings(app).installIsRemote == 0 && gameSettings(app).raceMusicVolume != 0 && kOwnTune(app) == 0
                       && player != 1;
    if (!music)
    {
        if (rise())
            keep();
        return;
    }
    if (kMenuMusic(app) != 0)
    {
        if (level != 0 && kMusicLevel(app) != -1 && kChaseMusic(app) == 0)
        {
            // The chase is on again without the music having heard: the calm event, its level none.
            trace(0x536bc0);
            kMusicLevel.set(app, -1);
            event(kCalmEvent(app), u32(player));
            if (level == kChaseLevels(app, player))
                return;
        }
        if (level != 0 && kMusicLevel(app) == -1 && kChaseMusic(app) != 0)
        {
            // The chase's music started: its level 100 from the level 4, else 0.
            if (level >= 4)
            {
                trace(0x536bd0);
                kMusicLevel.set(app, 0x64);
            }
            else
            {
                trace(0x536be4);
                kMusicLevel.set(app, 0);
            }
            event(1, 0);
            control(u32(kMusicLevel(app)));
            if (level == kChaseLevels(app, player))
                return;
        }
    }
    if (!rise())
        return;
    if (kMenuMusic(app) != 0)
    {
        if (level > 1 && kMusicLevel(app) == -1 && kChaseMusic(app) != 0)
        {
            trace(0x536bfc);
            kMusicLevel.set(app, 0);
            event(1, 0);
            control(0);
        }
        else if (level == 2 && kMusicLevel(app) != 0 && kChaseMusic(app) != 0)
        {
            trace(0x536c10);
            kMusicLevel.set(app, 0);
            control(0);
        }
        else if (level == 4 && kMusicLevel(app) != 0x64 && kChaseMusic(app) != 0)
        {
            trace(0x536c20);
            kMusicLevel.set(app, 0x64);
            control(0x64);
        }
        else if (level == 0 && kMusicLevel(app) != -1 && kChaseMusic(app) != 0)
        {
            trace(0x536bc0);
            kMusicLevel.set(app, -1);
            event(kCalmEvent(app), 0);
        }
    }
    keep();
}

}  // namespace port
}  // namespace nfs3hp
