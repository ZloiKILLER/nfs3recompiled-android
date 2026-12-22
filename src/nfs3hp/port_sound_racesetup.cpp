#include "game_settings.h"
#include "native_frontend_raceloading.h"
#include "port_snd_calls.h"
#include "port_snd_play.h"
#include "port_snd_sources.h"
#include "port_snd_voices.h"
#include "port_sound_effects.h"
#include "port_sound_slice.h"
#include "port_sound_racesetup.h"

#include <cstdint>
#include <string>

/* The race's sound set up and ended, rewritten (port.h says how): the slots
 * emptied, the engines started, the race's banks and its music's state reset
 * as a race starts; the master volume faded out over the game's own delay
 * loop as it ends, everything stopped and the menus' volumes back; a cop
 * car's sounds stopped as it leaves. */
namespace nfs3hp
{
namespace port
{

namespace
{

constexpr Var<int32_t> kEffectsOn{0x55290c};
constexpr Var<int32_t> kCopsPlaying{0x552608}, kEffectsKept{0x552920}, kEngineKept{0x552924};
constexpr Var<int32_t> kMusicOn{0x552910}, kMusicOnKept{0x552918};
constexpr Var<uint8_t> kBusUsed{0x552930};

// One of the race's sound slots (0x570de8): the sound playing (-1 none) and its effect.
struct Slot
{
    int32_t sound;
    int32_t effect;
};
constexpr Table<Slot> kSlots{0x570de8};
constexpr int32_t kSlotCount = 0x27;

// The game's functions the race's sound calls: its fellow rewrites (as C++), what has no typed function yet (by
// address).

/* The slots emptied: 1..0x27, the sound -1 and its effect -1. */
void slotsEmptied(App* app)
{
    for (int32_t slot = 0; slot < kSlotCount; ++slot)
        kSlots.set(app, slot, {-1, -1});
}

}  // namespace

/* 0x4121b0's: cop car `car`'s sounds stopped (its slot 4 on too, unless
 * `keep`), its source reset for car `keep`. */
void copRemoved(App* app, u32 car, u32 keep)
{
    const u32 source = car * 56 + 0x570b78;  // the car's source, 56 bytes a car
    const auto slotStop = [&](u32 slot) {
        slotStopped(app, int32_t(slot));
    };
    if (app->getMemory<u32>(car * 56 + 0x570b78) != 0)
    {
        if (keep == 0)
            slotStop(car + 4);
        copSirenStopped(app, int32_t(car));
        slotStop(car + 0x16);
        slotStop(car + 0x1b);
        const int32_t cops = int32_t(u32(kCopsPlaying(app)) - 1);  // wrapping, as the code's dec
        kCopsPlaying.set(app, cops);
        if (cops < 0)
            kCopsPlaying.set(app, 0);
    }
    sourceResetTo(app, source, keep);
}

/* 0x4136e0's: the race's first bank (<audio dir> and 0x536a20's name) loaded
 * into slot 0, with 0x10 for the load.  Nothing reads what the code gave back (the bank's
 * handle, or the name's address with the effects off). */
void raceBankLoadOf(App* app)
{
    const std::string name = std::string(arena::text(app, 0x7a2ab4)) + arena::text(app, 0x536a20);
    bankLoaded(app, name.c_str(), 0, 0x10);
}

/* 0x4129c0's: the race's sound set up: the slots emptied, the sirens off, the engines started,
 * the cops' radio's banks picked (by the car, the second set for 0x6fd4c0),
 * the speech reset; for each of 8 cars (0x4a33d0 between) its sounds'
 * state cleared; the music's state, a random pick of 0x6fd4b4, the volumes
 * kept for the end, the master volume at 0x78. */
Result raceSoundsSetUp(App* app)
{
    if (kEffectsOn(app) != 0)
    {
        app->getMemory<uint8_t>(0x552858) = 4;
        slotsEmptied(app);
        // port: a siren still on from the race before kept quiet until its next tone.
        sources::sirensReset(app);
        engineSoundsStarted(app);
        const int32_t car = gameSettings(app).track;
        if (car < 0xa)
        {
            // The cops' radio's banks of this car, in the first set or the second.
            const u32 set = gameSettings(app).backwards == 0 ? 0x552864 : 0x5528b4;
            app->getMemory<u32>(0x571240) = app->getMemory<u32>(set + u32(car) * 8);
            app->getMemory<u32>(0x571238) = app->getMemory<u32>(set + u32(car) * 8 + 4);
        }
        else
        {
            app->getMemory<u32>(0x571238) = 0xffffffff;
            app->getMemory<u32>(0x571240) = 0xffffffff;
        }
        app->getMemory<u32>(0x552860) = 0;
        app->getMemory<u32>(0x55285c) = 0;
    }
    if (!speechSetUp(app))
        return {};
    // The 8 cars' sounds cleared (1..8 in the tables, the code's).
    for (u32 car = 1; car <= 8; ++car)
    {
        frontend::raceloading::stopCheck(app);
        for (const u32 table : {0x570f47u, 0x570ddfu, 0x570f3fu, 0x571097u, 0x57106fu, 0x5710c7u})
            app->getMemory<uint8_t>(car + table) = 0;
        app->getMemory<u32>(car * 4 + 0x5710ec) = 0;
        app->getMemory<u32>(car * 4 + 0x571074) = 0;
        app->getMemory<u32>(car * 4 + 0x5710cc) = 0x200;
    }
    // The slots' pans (the code writes the one byte each time).
    app->getMemory<uint8_t>(0x57126b) = 0x40;
    app->getMemory<uint8_t>(0x552930) = 0;
    app->getMemory<uint8_t>(0x552859) = 0;
    app->getMemory<uint8_t>(0x55285a) = 0;
    app->getMemory<u32>(0x552904) = u32(gameSettings(app).recordsHolder);
    app->getMemory<uint8_t>(0x552834) = 4;
    app->getMemory<u32>(0x552838) = 0xffffffff;
    app->getMemory<uint8_t>(0x552850) = 0;
    app->getMemory<u32>(0x55283c) = 0;
    app->getMemory<u32>(0x552840) = 0;
    app->getMemory<uint8_t>(0x552908) = 1;
    app->getMemory<uint8_t>(0x552909) = 1;
    // A pick among the cars at random.
    const u32 random = nextRandom(app);
    app->getMemory<u32>(0x552c34) = random % u32(gameSettings(app).laps);
    app->getMemory<u32>(0x552920) = u32(gameSettings(app).effectsVolume);
    app->getMemory<u32>(0x552924) = u32(gameSettings(app).engineVolume);
    app->getMemory<u32>(0x552c38) = 0;
    return setMasterVolume(app, 0x78);
}

/* 0x4129c0's core: the race's sound set up. */
Result raceSoundInitOf(App* app)
{
    return raceSoundsSetUp(app);
}

/* 0x412b50: the race's sound ended: the master volume faded out a step at a
 * time over the game's own delay (0x2fffd turns of a loop a step, which the
 * code burns as it did), the sounds stopped, the banks removed and their
 * copies freed, the bus down, the music stopped, the master volume back,
 * the speech ended, the menus' volumes and music setting back. */
int32_t raceSoundEndOf(App* app)
{
    for (int32_t level = 0x7f;;)
    {
        // The delay: the game's code's loop, a safepoint a turn.
        volatile u32 turns = 1;
        while (turns < 0x2fffd)
        {
            safepoint(app);
            turns = turns + 1;
        }
        setMasterVolume(app, level);
        if (--level < 0)
            break;
    }
    if (kEffectsOn(app) != 0)
    {
        stopAllSounds(app);
        removeEveryBank(app, -1);
        banksFreed(app);
    }
    if (kBusUsed(app) != 0)
    {
        busLevelDown(app);
    }
    musicStopped(app);
    setMasterVolume(app, 0x7f);
    speechScriptFreed(app);
    gameSettings(app).effectsVolume = kEffectsKept(app);
    gameSettings(app).engineVolume = kEngineKept(app);
    kMusicOn.set(app, kMusicOnKept(app));
    return kMusicOnKept(app);
}

/* port: a load stopped on the way (Escape) never comes to raceSoundEndOf, and the next race's banks and
 * script were loaded over the pointers to these, their memory lost.  The banks go from SND first (which
 * stops their sounds), as SND reads their headers in the copies.  The volumes and the music are left. */
void raceSoundLoadStopped(App* app)
{
    if (kEffectsOn(app) != 0)
    {
        removeEveryBank(app, -1);
        banksFreed(app);
    }
    speechScriptFreed(app);
}

}  // namespace port
}  // namespace nfs3hp
