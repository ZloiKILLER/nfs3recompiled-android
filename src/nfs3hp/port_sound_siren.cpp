#include "game_settings.h"
#include "port_snd_sources.h"
#include "port_sound_calls.h"
#include "port_sound_effects.h"

#include <algorithm>
#include <cstdint>

/* The race's sirens and noises by distance, rewritten (port.h says how): a
 * siren of 5 (the cops' four, the fourth the player's own) that warbles -- its
 * two tones taking turns for so many ticks, picked at random -- its volume,
 * pitch and place set as it goes; the noises of a car near by as loud as it is
 * close.
 *
 * A siren's state is a word in each of five tables: on, which tone, the first
 * tone's ticks, the second's (-1: for ever) and the ticks gone.  Its sound is
 * the player's own for siren 4, else the cops' by siren; it plays in a slot of
 * the race's (the player's 0x10, the cops' 0x1b on). */
namespace nfs3hp
{
namespace port
{

namespace
{

using sources::quotient;
using sources::shiftedToZero;

constexpr Var<int32_t> kEffectsOn{0x55290c}, kStereo{0x55292c}, kSurround{0x5525a4};
constexpr Table<int32_t> kSirenOn{0x552d90}, kSirenTone{0x552da4}, kSirenFirst{0x552db8}, kSirenSecond{0x552dcc};
constexpr Table<int32_t> kSirenTicks{0x552de0};
constexpr Var<u32> kPlayerSiren{0x570e68};
constexpr Table<u32> kSirens{0x570ec0, 8};
constexpr Var<int32_t> kCopBank{0x571160};
constexpr Table<u32> kSlotSounds{0x570de8, 8};  // the sound each of the race's slots plays (-1 none)
constexpr Var<int32_t> kSpeedClamp{0x57126c}, kNoiseScale{0x55260c};

// What the sirens call of the effects' (port_sound_effects.cpp): the play of a slot, its stop, and an effect of a
// bank.

// The slot of the player's siren, and the cops' from this on.
constexpr int32_t kPlayerSirenIndex = 4, kPlayerSirenSlot = 0x10, kCopSirenSlots = 0x1b;
constexpr int32_t kSirenCount = 5;

// A noise's loudness is nothing from this distance on (a car's from 0x15f).
constexpr int32_t kFar = 0x15f9, kCarFar = 0x15f;

/* How loud `distance` leaves a sound: its 127ths of `far` short, nothing past it. */
int32_t nearness(int32_t distance, int32_t far)
{
    return distance < far ? quotient(imul(int32_t(uint32_t(far) - uint32_t(distance)), 127), far) : 0;
}

/* A pan (0..0xffff around) as stereo's (0..127), as the game's code makes it. */
u32 stereoPan(uint32_t pan)
{
    const uint32_t a = int32_t(pan) > 0x3fff && int32_t(pan) < 0xc000 ? 0xbfff - pan : (pan + 0x4000) & 0xffff;
    return u32(int32_t(a) >> 8);
}

/* Siren i's sound. */
u32 sirenSound(App* app, int32_t siren)
{
    return siren == kPlayerSirenIndex ? kPlayerSiren(app) : kSirens(app, siren);
}

/* The slot siren i's sound plays in. */
int32_t sirenSlot(int32_t siren) { return siren == kPlayerSirenIndex ? kPlayerSirenSlot : siren + kCopSirenSlots; }

/* 0x417cb0's, 0x417db0's, 0x417e00's: siren `siren`'s tone `tone` started
 * with effect `effect` of the cops' bank, its sound kept.  The handle. */
int32_t toneStarted(App* app, int32_t siren, int32_t tone, int32_t effect)
{
    kSirenTone.set(app, siren, tone);
    const int32_t handle =
        bankEffect(app, kCopBank(app), effect, 0, 0u, uint8_t(0x40));
    if (siren == kPlayerSirenIndex)
        kPlayerSiren.set(app, u32(handle));
    else
        kSirens.set(app, siren, u32(handle));
    return handle;
}

/* 0x417d00's, 0x417e60's: siren `siren`'s tone faded out in 5 ticks, the tone
 * `next`'s turn, the ticks gone none. */
int32_t toneFaded(App* app, int32_t siren, int32_t next)
{
    kSirenTone.set(app, siren, next);
    kSirenTicks.set(app, siren, 0);
    return fadeSound(app, sirenSound(app, siren), 5, -1);
}

/* Siren `siren` off, its tone the first, its ticks as the game has them to begin with. */
void sirenStateReset(App* app, int32_t siren)
{
    kSirenOn.set(app, siren, 0);
    kSirenTone.set(app, siren, 0);
    kSirenFirst.set(app, siren, 0xf0);
    kSirenSecond.set(app, siren, 0x78);
    kSirenTicks.set(app, siren, 0);
}

/* The warble's turn: a random number of ticks, `base` and up to `range` more. */
int32_t randomTicks(App* app, uint32_t range, int32_t base) { return int32_t(nextRandom(app) % range) + base; }

}  // namespace

namespace sources
{

int32_t sirenActive(App* app, int32_t siren) { return kSirenOn(app, siren); }

/* 0x417eb0's. */
int32_t sirenSwitchedOn(App* app, int32_t siren, bool steady)
{
    if (kSirenOn(app, siren) != 0)
        return siren;
    kSirenOn.set(app, siren, 1);
    if (steady)
    {
        kSirenTone.set(app, siren, 1);
        kSirenSecond.set(app, siren, -1);
        return toneStarted(app, siren, 1, 9);
    }
    // Half the time the second tone first (for 2 to 3 seconds), else the first (for 2.4 to 4.4).
    if (nextRandom(app) % 100 > 0x32)
    {
        kSirenTone.set(app, siren, 1);
        kSirenSecond.set(app, siren, randomTicks(app, 0x3c, 0x78));
        return toneStarted(app, siren, 1, 1);
    }
    const int32_t ticks = randomTicks(app, 0x78, 0xf0);
    kSirenTone.set(app, siren, 0);
    kSirenFirst.set(app, siren, ticks);
    return toneStarted(app, siren, 0, 0);
}

/* 0x417f60's. */
int32_t sirenSwitchedOff(App* app, int32_t siren)
{
    sirenStateReset(app, siren);
    return fadeSound(app, sirenSound(app, siren), 5, -1);
}

void sirensReset(App* app)
{
    for (int32_t siren = 0; siren < kSirenCount; ++siren)
        sirenStateReset(app, siren);
}

/* 0x417fd0's. */
int32_t sirenTicked(App* app, int32_t siren, int32_t volume, int32_t pitch, u32 pan)
{
    if (kSirenOn(app, siren) == 0)
        return siren;
    if (kSirenTone(app, siren) == 0)
    {
        // The first tone: up when its ticks are, then the second's turn.
        const int32_t ticks = int32_t(uint32_t(kSirenTicks(app, siren)) + 1);
        kSirenTicks.set(app, siren, ticks);
        if (ticks == kSirenFirst(app, siren))
        {
            toneFaded(app, siren, 1);
            kSirenSecond.set(app, siren, randomTicks(app, 0x3c, 0x78));
            toneStarted(app, siren, 1, 1);
        }
    }
    else
    {
        const int32_t ticks = int32_t(uint32_t(kSirenTicks(app, siren)) + 1);
        kSirenTicks.set(app, siren, ticks);
        if (ticks == kSirenSecond(app, siren))
        {
            toneFaded(app, siren, 0);
            kSirenFirst.set(app, siren, randomTicks(app, 0x78, 0xf0));
            toneStarted(app, siren, 0, 0);
        }
    }
    // The pitch (16.10) as a bend of 0..127.
    const int32_t bend = std::clamp(shiftedToZero(int32_t(uint32_t(pitch) << 6), 16), 0, 0x7f);
    const int32_t slot = sirenSlot(siren);
    // SND's bend's error text names the slot, the siren and the pan.
    setBendFrom(app, kSlotSounds(app, slot), bend, u32(slot), u32(siren), pan);
    // The effects' volume times 63 (steady) or 85 (warbling), the siren's volume of it.
    const int32_t effects = gameSettings(app).effectsVolume;
    const int32_t scale = kSirenSecond(app, siren) == -1 ? imul(effects, 63) : imul(effects, 85);
    setVolume(app, kSlotSounds(app, slot), imul(volume, scale) >> 14);
    const int32_t mode = gameSettings(app).soundSetup;
    // 3D (or surround): placed by the angle, the middle without stereo; else panned by the stereo's side.
    if (mode == 2)
        return placeSound(app, kSlotSounds(app, slot), pan, 0);
    if (kSurround(app) != 0)
        return placeSound(app, kSlotSounds(app, slot), kStereo(app) != 0 ? pan : 0, 0);
    return panSound(app, kSlotSounds(app, slot),
                    kStereo(app) != 0 ? int32_t(stereoPan(pan)) : 0x40);
}

}  // namespace sources

/* 0x417b80's: the noise `force` of slot `slot`, effect `effect`, as loud as
 * the car is near -- `distance` (0x15f9 and on: silent), `pan` -- or the slot
 * stopped.  The noise is a car's knock (port_sound_crash.cpp) at a 16th of
 * the force. */
void noiseByDistancePlayed(App* app, int32_t slot, u32 effect, u32 material, u32 force,
                           int32_t distance, u32 pan)
{
    if (kEffectsOn(app) == 0)
        return;
    const bool audible = distance < kFar && nearness(distance, kFar) != 0;
    if (!audible && slot != -1)
    {
        if (kSlotSounds(app, slot) != 0xffffffffu)
        {
            slotStopped(app, slot);
            return;
        }
        return;
    }
    sources::knockPlayed(app, slot, effect, material, int32_t(force) >> 4, distance, pan);
}

/* 0x417c00's: the player's noise (slot 0x10, the second player's 0x11 by
 * `player` in the split screen), effect 3, at pitch `pitch`, as loud as
 * `distance` is short of 0x15f9, pan `pan`.  `player` with the effects off. */
int32_t playerNoisePlayed(App* app, u32 player, int32_t distance, u32 pitch, u32 pan)
{
    if (kEffectsOn(app) == 0)
        return int32_t(player);
    const int32_t slot = player != 0 && gameSettings(app).playMode == 1 ? 0x11 : kPlayerSirenSlot;
    const int32_t volume = nearness(distance, kFar);
    return slotPlayed(app, slot, 3, volume, int32_t(pitch), pan);
}

/* 0x417c70's: the player's noise stopped (the second player's by `player` in
 * the split screen).  `player` with the effects off. */
int32_t playerNoiseStopped(App* app, u32 player)
{
    if (kEffectsOn(app) == 0)
        return int32_t(player);
    const int32_t slot = player != 0 && gameSettings(app).playMode == 1 ? 0x11 : kPlayerSirenSlot;
    return slotStopped(app, slot);
}

/* 0x4179d0's: slot `slot`'s noise `kind` -- 1 a car's, 0 the road's, else
 * another's -- at pitch `pitchBase` times `pitchFactor` (16.16), as loud as `distance` is
 * short of 0x15f (a car's) or 0x15f9, and as `speed` says; pan `pan`.  Silent:
 * the slot stopped. */
void noiseBySpeedPlayed(App* app, int32_t slot, u32 kind, u32 pitchBase, u32 pitchFactor,
                        int32_t distance, u32 pan, int32_t speed)
{
    if (kEffectsOn(app) == 0)
        return;
    int32_t loud;
    if (kind == 1)
    {
        // A car's: as loud as it is near, within 0x15f.
        loud = distance < kCarFar ? nearness(distance, kCarFar) : 0;
    }
    else
    {
        // Else the effects' 40ths of it again, at most 127.
        loud = shiftedToZero(imul(int32_t(pitchFactor + 0x28), nearness(distance, kFar)), 7);
        loud = std::min(loud, 0x7f);
        loud = std::max(loud, 0);
    }
    // How fast it goes, in whole units, 40 at most.
    const int32_t speedWhole = shiftedToZero(speed > 0 ? speed : int32_t(0u - uint32_t(speed)), 16);
    kSpeedClamp.set(app, std::min(speedWhole, 0x28));
    int32_t volume = loud;
    if (kind == 1)
        volume = quotient(imul(quotient(imul(kSpeedClamp(app), loud), 0x28), 120), 100);
    if (kind == 0)
    {
        // The road's: its distance's share of the scale the game keeps, 115 of it at most.
        const int32_t scale = kNoiseScale(app);
        const int32_t share =
            scale != 0 ? quotient(imul(int32_t(uint32_t(kFar) - uint32_t(distance)), loud), scale) : 0;
        volume = quotient(imul(int32_t(uint32_t(share) << 3), 15), 100);
        if (volume > 0x73)
            volume = 0x73;
    }
    volume = std::min(volume, 0x7f);
    if (volume == 0 && slot != -1)
    {
        if (kSlotSounds(app, slot) != 0xffffffffu)
        {
            slotStopped(app, slot);
            return;
        }
        return;
    }
    const int32_t pitch = shiftedToZero(imul(int32_t(pitchBase), int32_t(pitchFactor)), 16);
    slotPlayed(app, slot, int32_t(kind), volume, pitch, pan);
}

}  // namespace port
}  // namespace nfs3hp
