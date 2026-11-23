#ifndef NFS3HP_PORT_SOUND_EFFECTS_H
#define NFS3HP_PORT_SOUND_EFFECTS_H

#include "native_arena.h"
#include "port.h"
#include "port_sound_calls.h"

/* port_sound_effects.cpp's typed cores that the menus call as C++; bankEffect is declared in port_snd.h as well. */
namespace nfs3hp
{
namespace port
{

// The game's 0x4181d0: menu effect `effect` of the first bank at `volume`: SNDplay's handle (`effect` with the
// sounds off).
int32_t playMenuEffectOf(App* app, int32_t effect, int32_t volume);
// The game's 0x4182b0: effect `effect` of bank `bank` at `volume`, pan `pan`, pitch `pitch`: the sound's handle, -1
// with the effects off.
int32_t bankEffect(App* app, int32_t bank, int32_t effect, int32_t volume, uint32_t pan,
                  uint8_t pitch);
// The game's 0x4184f0: the same at `volume` scaled by the speech's.
int32_t speechEffect(App* app, int32_t bank, int32_t effect, int32_t volume, uint32_t pan,
                    uint8_t pitch);
// The game's 0x418280: effect 5 of the car's bank at full volume, in the middle.
int32_t carEffectFive(App* app);
// The game's 0x418770 and 0x418790: the effect bus's level up (127) and down (0).
int32_t busLevelUp(App* app);
int32_t busLevelDown(App* app);
// The game's 0x416f60: slot `slot`'s sound faded out and the slot empty: the effects playing (else `slot`).
int32_t slotStopped(App* app, int32_t slot);
// The game's 0x417080: slot `slot` plays `effect` at `volume`, `pitch`, `pan`: the last call's answer.
int32_t slotPlayed(App* app, int32_t slot, int32_t effect, int32_t volume, int32_t pitch,
                  u32 pan);
// The game's 0x416fc0: slot `slot` plays `effect`, pitch `pitchBase` times `pitchFactor` (16.16), `volume`, `pan`, for `player`.
int32_t slotEffectPlayed(App* app, int32_t slot, int32_t effect, u32 pitchBase, u32 pitchFactor,
                        u32 volume, u32 pan, u32 player);
// The game's 0x412620 (port_sound_3d.cpp): the place at `place` (ints) from the listener at `listener`: its distance;
// across each axis over that (16.16, -1..1) written to `across`[0] and `across`[1].
int32_t placeAcrossOf(App* app, u32 listener, u32 place, u32* across);
// The game's 0x4185e0: side angle `angle` (0..127; `side` above 0 for the right) as a pan (0..0xffff).
u32 panFromSideOf(App* app, int32_t angle, int32_t side);
// The game's 0x418740: the effect bus set to type 0x14, its level 0.
int32_t busInitOf(App* app);
// The game's 0x4e8f28 (SNDangle): the angle of the vector (`along`, `across`), 0x400 a turn.
u32 vectorAngle(App* app, int32_t along, int32_t across);
// The game's 0x418610: the master volume to nothing.
int32_t masterSilentOf(App* app);
// The game's 0x418620: the master volume back (0x78), the music's too when it is not muted.
int32_t masterBackOf(App* app);
// The game's 0x4186a0 and 0x4186f0: silence, then the master volume back up, for the menus and (the race's sounds
// reset after) for a race.
int32_t silenceForMenusOf(App* app);
Result silenceForRaceOf(App* app);
// The game's 0x4187a0: the race's slots stopped (4..11, 14..36): the last one's answer.
int32_t slotsStoppedOf(App* app);
// The game's 0x4187e0: the music muted, or back at its volume; `mutedMark` the caller's (its low byte is what muting
// writes).
int32_t musicMuteToggled(App* app, u32 mutedMark);
// The game's 0x4129c0 (port_sound_racesetup.cpp): the race's sound set up.  (port_sound_calls.h's older declaration
// takes a third word that nothing reads.)
Result raceSoundsSetUp(App* app);

}  // namespace port

}  // namespace nfs3hp

#endif
