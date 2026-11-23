#include "game_settings.h"
#include "port_snd.h"
#include "port_sound_calls.h"

#include <cmath>
#include <cstdint>

/* The race's own sounds that play by themselves, rewritten (port.h says how):
 * the engines' sounds started in their slots as the race begins (the second
 * player's too in the split screen); a far-off effect of the crowd's bank
 * aimed by where the car is and played after a while; an effect of that bank
 * at random; the car bank's effect 15.
 *
 * Each plays through bankEffect (port_sound_effects.cpp) as the game's code
 * calls 0x4182b0. */
namespace nfs3hp
{
namespace port
{

namespace
{

struct Slot
{
    int32_t sound;
    int32_t effect;
};

constexpr Var<int32_t> kFarEffect{0x571118}, kFarTicks{0x552934};
constexpr Table<int32_t> kBankHandles{0x571124, 12};
constexpr Table<Slot> kSlots{0x570de8};
constexpr Table<u32> kCars{0x5efa48};
constexpr Var<double> kUnitsToWhole{0x536b90};

// The banks the code names by their place in kBankHandles.
enum BankIndex : int32_t
{
    kMenuBank = 0,
    kCarBank = 2,
    kCrowdBank = 4,
    kSecondPlayerBank = 22,  // 0x57122c
};

// The pan of the left and right of the split screen.
constexpr uint32_t kLeft = 0x3fff, kRight = 0xc000;

/* fistp: `value` to the nearest integer (even at a tie), the x87's "integer
 * indefinite" past the range. */
int32_t nearestInteger(double value)
{
    const double r = std::nearbyint(value);
    return r >= -2147483648.0 && r <= 2147483647.0 ? int32_t(r) : INT32_MIN;
}

/* A float of the game scaled to a whole number as its code does it. */
int32_t scaled(App* app, u32 at)
{
    return nearestInteger(double(app->getMemory<float>(at)) * kUnitsToWhole(app));
}

int32_t bankHandle(App* app, int32_t i) { return kBankHandles(app, i); }

/* An effect of the game's played at `volume`, `pan`, pitch 0x40. */
int32_t startEffect(App* app, int32_t bank, int32_t effect, int32_t volume, uint32_t pan)
{
    return bankEffect(app, bank, effect, volume, pan, 0x40);
}

/* 0x414ef0's: the far-off effect played, when the race has the crowd, panned
 * at random to its side (more than 7: the effect 10 further on is the
 * same one, behind). */
void farEffectPlayed(App* app)
{
    if (gameSettings(app).weather == 0)
        return;
    u32 pan = nextRandom(app) & 0x7fff;
    const int32_t effect = kFarEffect(app);
    if (effect > 7)
    {
        pan += 0x4000;
        kFarEffect.set(app, effect - 0xa);
    }
    else
    {
        pan -= 0x4000;
        if (int32_t(pan) <= 0)
            pan = 0u - pan;
    }
    const int32_t bank = bankHandle(app, kCrowdBank);
    startEffect(app, bank, kFarEffect(app), 0x7f, pan);
}

}  // namespace

/* 0x414830's: the engines' sounds as the race starts, where their slots are
 * empty: effects 0 and 1 of the first bank and 0 of the car's bank in slots
 * 0, 2 and 12 -- and the second player's (bank 22, on the right) in 1, 3 and
 * 13 in the split screen. */
void engineSoundsStarted(App* app)
{
    const bool split = gameSettings(app).playMode == 1;
    if (kSlots(app, 0).sound == -1)
    {
        const u32 pan = split ? kLeft : 0;
        const int32_t menu = bankHandle(app, kMenuBank), car = bankHandle(app, kCarBank);
        int32_t handle = startEffect(app, menu, 0, 0, pan);
        kSlots.set(app, 0, {handle, 0});
        handle = startEffect(app, menu, 1, 0, pan);
        kSlots.set(app, 2, {handle, 1});
        handle = startEffect(app, car, 0, 0, pan);
        kSlots.set(app, 12, {handle, 0});
    }
    if (split && kSlots(app, 1).sound == -1)
    {
        const int32_t second = bankHandle(app, kSecondPlayerBank), car = bankHandle(app, kCarBank);
        int32_t handle = startEffect(app, second, 0, 0, kRight);
        kSlots.set(app, 1, {handle, 0});
        handle = startEffect(app, second, 1, 0, kRight);
        kSlots.set(app, 3, {handle, 1});
        handle = startEffect(app, car, 0, 0, kRight);
        kSlots.set(app, 13, {handle, 0});
    }
}

/* 0x414e10's: the far-off effect aimed, if none is: from the player's car
 * (its place at +0x98 and +0xa0, scaled) to the point (`across`, `along`) --
 * 6 when far, 7 when near, 10 more when the point is behind -- to play in half
 * the distance's ticks.  The car's last coordinate scaled, else `across` as it came. */
u32 farEffectAimed(App* app, u32 across, u32 along)
{
    if (kFarTicks(app) != -1)
        return across;
    const u32 car = kCars(app, std::int32_t(gameSettings(app).localPlayer));
    const int32_t acrossFrom = int32_t(across), alongFrom = int32_t(along);
    const int32_t z = scaled(app, car + 0xa0);
    const int32_t dx = scaled(app, car + 0x98) - acrossFrom, dz = z - alongFrom;
    const auto magnitude = [](int32_t v) { return v > 0 ? v : negated(v); };
    int32_t nearer = magnitude(dx), farther = magnitude(dz);
    if (nearer > farther)
        farther >>= 2;
    else
        nearer >>= 2;
    const int32_t sum = int32_t(uint32_t(farther) + uint32_t(nearer));
    // The code's division of the sum by 2^16 toward 0.
    const int32_t distance = sum < 0 ? int32_t((sum + 0xffff) >> 16) : sum >> 16;
    int32_t effect = distance > 0x2ee ? 6 : 7;
    if (z > alongFrom)
        effect += 0xa;
    kFarEffect.set(app, effect);
    kFarTicks.set(app, distance >> 1);
    return u32(z);
}

/* 0x414f60's: the far-off effect's tick: played when its ticks are up. */
void farEffectTicked(App* app)
{
    int32_t ticks = kFarTicks(app);
    if (ticks > 0)
        --ticks;
    else if (ticks == 0)
    {
        farEffectPlayed(app);
        ticks = -1;
    }
    kFarTicks.set(app, ticks);
}

/* 0x414f90: effect `effect` of the crowd's bank (below 0: one of 4 at random, at a
 * random volume of 0x5a on), at random pan -- the player's side in the split
 * screen, by `sideWanted`. */
int32_t crowdEffectOf(App* app, u32 sideWanted, int32_t effect)
{
    const bool split = gameSettings(app).playMode == 1;
    u32 side = 0;
    if (split)
        side = sideWanted != 0 ? kRight : kLeft;
    int32_t volume = 0x77;
    if (effect < 0)
    {
        const u32 first = nextRandom(app);
        const u32 second = nextRandom(app);
        effect = int32_t(first & 3);
        volume = int32_t(second % 0x1e) + 0x5a;
    }
    const u32 pan = split ? side : nextRandom(app) % 0xffff;
    return startEffect(app, bankHandle(app, kCrowdBank), effect, volume, pan);
}

/* 0x415010's: the car bank's effect 15 at full volume -- the player's side in
 * the split screen, by `side` (0 left).  The sound's handle. */
int32_t carEffectFifteenOf(App* app, u32 side)
{
    const u32 pan = gameSettings(app).playMode == 1 ? (side != 0 ? kRight : kLeft) : 0;
    return startEffect(app, bankHandle(app, kCarBank), 0xf, 0x7f, pan);
}

}  // namespace port
}  // namespace nfs3hp
