#ifndef NFS3HP_PORT_SOUND_CALLS_H
#define NFS3HP_PORT_SOUND_CALLS_H

#include "native_arena.h"
#include "port.h"

#include <cstdint>

/* The game's sound rewrites (port_sound_*.cpp) that the others call as C++.  Their locals are their own, or in
 * the arena where an address of one must reach the game's memory. */
namespace nfs3hp
{
namespace port
{

namespace world
{

/* The arithmetic the race's sound does its floats in: the x87's precision
 * control as the game's code finds it (24 bits in a race), else double. */
enum class Arithmetic
{
    Double,
    Single
};

inline Arithmetic arithmeticOf(nfs::u8 rounding)
{
    return rounding == nfs::FloatEnv::kRoundNone ? Arithmetic::Double : Arithmetic::Single;
}

// The game's 0x410cb0: the distance of the place at `to` from the one at `from`, in arithmetic `a`.
int32_t distanceAt(App* app, Arithmetic a, u32 from, u32 to);
// The game's 0x410d30: the angle of the place at `place` from the listener at `listener`.
int32_t angleAt(App* app, Arithmetic a, u32 listener, u32 place);
// The game's 0x410dc0: the angle of car `car` (its direction at +0x13c) from the listener at `listener`.
int32_t carAngleAt(App* app, Arithmetic a, u32 listener, u32 car);
// The game's 0x4124d0: how far the place at `place` is ahead along the track (`direction` its direction).
int32_t aheadAt(App* app, Arithmetic a, u32 place, u32 direction);

}  // namespace world

namespace sources
{

// The game's 0x416d90: a car's knock in slot `slot` of kind `kind` on material `material` at force `force`,
// `distance` and `pan` away.
int32_t knockPlayed(App* app, int32_t slot, u32 kind, u32 material, int32_t force,
                   int32_t distance, u32 pan);

}  // namespace sources

// The game's 0x410b50: bank file `file` loaded into slot `slot` (`flags` for the load) and added to SND.
void bankLoaded(App* app, const char* file, int32_t slot, u32 flags);
// The game's 0x418930: player `player`'s beeps started (`count` of them, the first high): the beep's handle.
int32_t beepsStarted(App* app, int32_t count, int32_t player);
// The game's 0x4127c0: car `car`'s radio, heard from the car's place; the radio's answer.
int32_t carRadioCalled(App* app, u32 car);
// The game's 0x412880: the cop radio of `kind` for car `car`'s player.
int32_t playerCopRadioCalled(App* app, u32 car, int32_t kind);
// The game's 0x418c30: effect `effect` of the cops' bank at full volume: the sound's handle.
int32_t copEffectPlayed(App* app, int32_t effect);
// The game's 0x418c60: the music's event back after an interruption.
void musicEventResumed(App* app);
// The game's 0x4c8370: the speech set up for the race: the script, as loaded.
Result speechSetUp(App* app);
// The game's 0x4c8440: the co-driver's script freed.
void speechScriptFreed(App* app);
// The game's 0x4c8d10: player `player`'s co-driver.
void coDriverTicked(App* app, int32_t player);
// The game's 0x4c8810: the radio's sound of `player` ticked, `speaker` at `distance`, `pitch`, `pan`.
int32_t radioSoundTicked(App* app, u32 speaker, u32 pan, int32_t pitch, int32_t distance,
                        int32_t player);
// The game's 0x414f60: the far-off effect's tick.
void farEffectTicked(App* app);
// The game's 0x414e10: the far-off effect aimed at the point (`across`, `along`, 16.16), if none is: the
// result's value.
u32 farEffectAimed(App* app, u32 across, u32 along);
// The game's 0x415010: the car bank's effect 15 at full volume, the player's side in the split screen by `side`:
// the sound's handle.
int32_t carEffectFifteenOf(App* app, u32 side);
// The game's 0x413bc0: the race's banks loaded; esp the frame base.
void raceBanksLoaded(App* app);
// The game's 0x4121b0: cop car `car`'s sounds stopped (its slot 4 on too, unless `keep`), its source reset for car
// `keep`.
void copRemoved(App* app, u32 car, u32 keep);
// The game's 0x411620: the source at `source` reset, for car `car` (0: none): the source.
u32 sourceResetTo(App* app, u32 source, u32 car);
// The game's 0x411c50: cop car `siren`'s siren at distance `distance`, pan `pan`, pitch `pitch`.
int32_t copSirenPlayed(App* app, int32_t siren, int32_t distance, u32 pan, int32_t pitch);
// The game's 0x411ca0: siren `siren` stopped.
int32_t copSirenStopped(App* app, int32_t siren);
// The game's 0x411cb0: cop car `cop`'s engine at distance `distance`, pitch `pitch`, pan `pan`.
int32_t copEnginePlayed(App* app, int32_t cop, int32_t distance, int32_t pitch, u32 pan);
// The game's 0x411da0: cop car `cop`'s engine stopped.
int32_t copEngineStopped(App* app, int32_t cop);
// The game's 0x411db0: cop car `cop`'s distance from the listener, squared, in arithmetic `a`.
int32_t copDistanceSquared(App* app, world::Arithmetic a, int32_t cop);
// The game's 0x411e20: how close cop cars `from` on (`count` of them) are, all told, in arithmetic `a`.
int32_t copsClosenessTold(App* app, world::Arithmetic a, int32_t count, int32_t from);
// The game's 0x415050: car `car`'s sound of the track's zones `zones` in slot `slot`, offset `offset`.
int32_t zoneSoundPlayed(App* app, int32_t slot, u32 car, u32 zones, u32 offset);
// The game's 0x417c00: the player's noise, at `distance`, pitch `pitch`, pan `pan`.
int32_t playerNoisePlayed(App* app, u32 player, int32_t distance, u32 pitch, u32 pan);
// The game's 0x417c70: the player's noise stopped.
int32_t playerNoiseStopped(App* app, u32 player);
// The game's 0x417b80: the noise of slot `slot`, effect `effect`, material `material`, force `force`, as loud as
// `distance` leaves it, pan `pan`.
void noiseByDistancePlayed(App* app, int32_t slot, u32 effect, u32 material, u32 force,
                           int32_t distance, u32 pan);
// The game's 0x4138e0: player `player`'s car bank of the archive named `archiveName`.
void carBankLoaded(App* app, const char* archiveName, int32_t player);
// The game's 0x4188a0: player `player`'s cop beeps ticked.
void copBeepsTicked(App* app, u32 player);
// The game's 0x418990: player `player`'s chase at level `level`, the beeps and the race's music following it.
void chaseLevelSet(App* app, int32_t level, int32_t player);
// The game's 0x412d60: car `car`'s announcer and music tick.
void raceAnnouncerTicked(App* app, u32 car);
// The game's 0x411410: the race's sound tick, in the arithmetic the x87's precision control says ().
void raceSoundTicked(App* app);
// The game's 0x411680: the sources reset as a race starts (the players', each with its car, and the cop cars'); 0.
int32_t sourcesResetOf(App* app);
// The game's 0x411750: the cop car of `car`, not chasing yet, set chasing (`chase`, its `target`, `distance` kept
// minus): the end of the cop cars' table.
u32 copChaseSetOf(App* app, u32 car, u32 target, int32_t chase, int32_t distance);
// The game's 0x414f90: effect `effect` of the crowd's bank (below 0: one of 4 at random, at a random volume), at a
// random pan -- the player's side in the split screen, `side` (0 left).
int32_t crowdEffectOf(App* app, u32 side, int32_t effect);
// The game's 0x415210: car `car`'s scenery sounds, `heading` its heading, in arithmetic `a`.
void scenerySoundsOf(App* app, world::Arithmetic a, u32 car, u32 heading);
// The game's 0x4117a0: player `player`'s car's sounds, in arithmetic `a`.
void playerCarSounded(App* app, world::Arithmetic a, u32 player);
// The game's 0x4179d0: slot `slot`'s noise of `kind` at pitch `pitch` times `pitchFactor`, `distance`, `pan`, `speed`.
void noiseBySpeedPlayed(App* app, int32_t slot, u32 kind, u32 pitch, u32 pitchFactor,
                        int32_t distance, u32 pan, int32_t speed);

}  // namespace port

}  // namespace nfs3hp

#endif
