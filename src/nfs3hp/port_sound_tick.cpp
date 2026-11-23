#include "game_settings.h"
#include "native_carstate.h"
#include "port_snd_3d.h"
#include "port_sound_calls.h"

#include <algorithm>
#include <array>
#include <cstdint>

/* The race's sound tick, rewritten (port.h says how): the listener put where
 * the player's camera is (0x4229c0) and its move worked out, then each kind of
 * the race's sounds updated in turn -- the cars about, the player's own car,
 * the cop cars' closeness, their sirens and engines -- for each player in the
 * split screen, or from the replay's camera (0x55fe30) where one is used.
 *
 * The game's state: 0x570a78 the listener (its place, then its axes), 0x570ae4
 * and 0x570b34 each player's last place, 0x570af0 and 0x570b40 each player's
 * car, 0x570dcc the listener's direction, 0x55260c the cop cars' closeness,
 * 0x570b78 the cop sources (0x38 bytes each).  The arithmetic is the x87's as
 * the game's code has it (port_snd_3d.h). */
namespace nfs3hp
{
namespace port
{
namespace world
{

namespace
{

#pragma pack(push, 1)
// A cop source (0x570b78 on): the car it follows and what its sounds keep.
struct CopSource
{
    u32 car;             // 0 none, -1 let go
    u32 other4[2];
    int32_t speed;         // the noise of its speed
    u32 other10;
    int32_t nearDistance;  // its distance, kept to 0x15f9
    int32_t volume;
    u32 other1c;
    int32_t ticks;         // a horn: > 0 sounding, < 0 waiting; 0 none
    int32_t soundLength;
    int32_t waitLength;
    int32_t times;
    u32 other30[2];
};
static_assert(sizeof(CopSource) == 0x38, "a cop source");
#pragma pack(pop)

constexpr Records<CopSource> kSources{0x570b78};
constexpr Table<u32> kRoadCars{0x5efac8};
constexpr Var<int32_t> kRoadCarCount{0x5efd9c};
constexpr Var<int32_t> kReplayCamera{0x55fe30}, kCopsCloseness{0x55260c};
constexpr Table<u32> kPlayerCars{0x570af0, 0x50};
constexpr Var<double> kRoadScale{0x536958}, kSpeedScale{0x536950};
constexpr u32 kMoved = 0x570dc0, kReplayListener = 0x7a3d1c, kLastPlaces = 0x570ae4;

int32_t absolute(int32_t v) { return v > 0 ? v : negated(v); }
int32_t sum(int32_t a, int32_t b) { return int32_t(uint32_t(a) + uint32_t(b)); }

/* `count` words copied from `from` to `to`, both moved on. */
void moveWords(App* app, u32& from, u32& to, u32 count)
{
    for (; count > 0; --count, from += 4, to += 4)
        arena::put(app, to, arena::at(app, from));
}

/* 0x412220: the `count` cop cars nearest the listener (of the cars on the
 * road, 0x5efac8's, the cops' only -- in the split screen those of player
 * `player` -- within 0x4b0000) kept in cop sources `first` on: those no longer
 * near let go, the new ones taken where a source is free. */
template <class Real>
void copSourcesIn(App* app, int32_t player, int32_t first, int32_t count)
{
    // The nearest pairs, which the code keeps in its frame.
    struct Near
    {
        u32 car;
        int32_t distance;
    };
    std::array<Near, 4> nearest;
    const int32_t n = std::min(count, 4);
    for (int32_t i = 0; i < n; ++i)
        nearest[i] = {0, 0x4b0000};
    const int32_t cars = kRoadCarCount(app);
    for (int32_t i = 0; i < cars; ++i)
    {
        if (n <= 0)
            break;
        const u32 car = kRoadCars(app, i);
        if ((app->getMemory<uint8_t>(car + 0x200) & 4) != 0)
        {
            if (std::int32_t(gameSettings(app).playMode) <= 1)
                continue;
            if (gameSettings(app).localPlayer == arena::at(app, car + 0x1f0))
                continue;
        }
        if ((app->getMemory<uint8_t>(car + 0x200) & 0x40) != 0 || app->getMemory<uint8_t>(car + 0x89) == 0)
            continue;
        const double scale = kRoadScale(app);
        const Vec3 place = vectorAt(app, car + 0x98), listener = vectorAt(app, kListener);
        const int32_t dx = scaledInteger<Real>(Real(place.x) - Real(listener.x), scale);
        const int32_t dy = scaledInteger<Real>(Real(place.y) - Real(listener.y), scale);
        const int32_t dz = scaledInteger<Real>(Real(place.z) - Real(listener.z), scale);
        int32_t x = dx <= 0 ? negated(dx) : dx;
        int32_t y = absolute(dy);
        int32_t z = dz <= 0 ? negated(dz) : dz;
        if (z < x)
            z >>= 2;
        else
            x >>= 2;
        int32_t distance = sum(z, x);
        if (distance >= 0x4b0000)
            continue;
        if (y > distance)
            distance >>= 2;
        else
            y >>= 2;
        distance = sum(distance, y);
        if (distance >= 0x4b0000)
            continue;
        for (int32_t k = 0; k < n; ++k)
        {
            if (distance >= nearest[k].distance)
                continue;
            // Moved down one to make room.
            for (int32_t at = n - 1; at > k; --at)
                nearest[at] = nearest[at - 1];
            nearest[k] = {car, distance};
            break;
        }
    }
    if (n <= 0)
        return;
    // Sources whose car is not among the nearest: let go (-1); the nearest a
    // source has already: off the list.
    for (int32_t s = 0; s < n; ++s)
    {
        CopSource& source = kSources(app, first + s);
        if (source.car == 0)
            continue;
        int32_t k = 0;
        for (; k < n; ++k)
            if (nearest[k].car == source.car)
            {
                nearest[k].car = 0;
                break;
            }
        if (k == n)
            source.car = 0xffffffff;
    }
    // The new ones into the free sources.
    for (int32_t k = 0; k < n; ++k)
    {
        if (nearest[k].car == 0)
            continue;
        for (int32_t s = 0; s < n; ++s)
        {
            const u32 held = kSources(app, first + s).car;
            if (held != 0 && held != 0xffffffff)
                continue;
            copRemoved(app, u32(first + s), nearest[k].car);
            break;
        }
    }
    // The ones let go and not taken: reset.
    for (int32_t s = 0; s < n; ++s)
    {
        if (kSources(app, first + s).car != 0xffffffff)
            continue;
        copRemoved(app, u32(first + s), 0u);
    }
}

/* 0x411e60: cop source `index`'s sounds for player `player`: from its car's
 * place, angle and distance -- the noise of its speed (by the gap in their
 * +0x7c0 with the player's car, or its own +0x7c4), its knocks and scrapes,
 * and then its siren and radio (a cop), its engine (a racer), or a car's horn
 * now and then. */
template <class Real>
void copSoundIn(App* app, int32_t player, int32_t index)
{
    CopSource& source = kSources(app, index);
    const u32 car = source.car;
    if (car == 0)
        return;
    const Vec3 place = vectorAt(app, car + 0x98);
    const int32_t ahead = aheadAlongTrack(app, arithmeticFor<Real>(), place, car + 0xa4);
    if (ahead < 0)
        return;
    int32_t angle;
    if (gameSettings(app).playMode == 1)
        angle = player != 0 ? 0xc000 : 0x3fff;
    else
    {
        const int32_t r = angleToPlace(app, arithmeticFor<Real>(), kListener, place);
        angle = r;
    }
    const int32_t distanceNow =
        copDistanceSquared(app, arithmeticFor<Real>(), index);
    const int32_t distance = distanceNow;
    const int32_t nearDistance = distance < 0x15f9 ? distance : 0x15f9;
    // The noise of its speed: by the gap between the two cars' +0x7c0 when the
    // listener has a direction, else its own +0x7c4.
    float noise;
    if (kListenerDirection(app) != 0)
    {
        const u32 playerCar = kPlayerCars(app, player);
        const float gap = float(Real(floatAt(app, car + 0x7c0)) - Real(floatAt(app, playerCar + 0x7c0)));
        // fldz; fcomp: the gap as it is where 0 is below it (or unordered).
        noise = gap <= 0.0f ? -gap : gap;
    }
    else
        noise = floatAt(app, car + 0x7c4);
    source.speed = scaledInteger<Real>(Real(noise), kSpeedScale(app));
    int32_t topSpeed = int32_t(arena::at(app, car + 0x590));
    if (topSpeed > 0x1770)
        topSpeed = 0x1770;
    const uint8_t flags = app->getMemory<uint8_t>(car + 0x200);
    int32_t volume;
    if ((flags & 0x10) != 0)
        volume = 0x54;
    else
    {
        const int32_t limit = sum(int32_t(arena::at(app, arena::at(app, car + 0x528) + 0x1c4)), 0x7d0);
        volume = limit == 0 ? 0 : idiv(imul(topSpeed, 127), limit);
    }
    volume = volume - 0xa;
    if (volume < 0)
        volume = 0;
    source.nearDistance = nearDistance;
    source.volume = volume;
    noiseBySpeedPlayed(app, index + 4,
                                                         (flags & 0x10) != 0 ? 1u : 0u, u32(ahead), u32(volume),
                                                         distance, u32(angle), source.speed);
    // The car's knocks and scrapes, from the last.
    for (int32_t k = int32_t(arena::at(app, car + 0x7dc)) - 1; k >= 0; --k)
    {
        const u32 knock = car + u32(k) * 24;
        const u32 who = int32_t(arena::at(app, knock + 0x7e4)) > -1 ? u32(index) + 0x16 : 0xffffffff;
        noiseByDistancePlayed(
                app, int32_t(who), arena::at(app, knock + 0x7e8), arena::at(app, knock + 0x7ec),
                arena::at(app, knock + 0x7f0), distance, u32(angle));
    }
    const u32 current = source.car;
    const uint8_t kind = app->getMemory<uint8_t>(current + 0x200);
    // The engine's (a cop's) sound and its stop, as C++.
    const auto engine = [&]() {
        return copEnginePlayed(app, index, distance, ahead, u32(angle));
    };
    const auto engineStop = [&]() { return copEngineStopped(app, index); };
    if ((kind & 0x20) != 0)
    {
        if ((app->getMemory<uint8_t>(current + 0x710) & 0x10) != 0)
        {
            copSirenPlayed(app, index, distance, u32(angle), ahead);
            source.ticks = 1;
        }
        else if (source.ticks != 0)
        {
            copSirenStopped(app, index);
            source.ticks = 0;
        }
        radioSoundTicked(app, car, u32(angle), ahead, distance,
                                                                player);
        return;
    }
    if ((kind & 4) != 0)
    {
        if (app->getMemory<uint8_t>(car + 0x50e) != 0)
        {
            engine();
            source.ticks = 1;
        }
        else if (source.ticks != 0)
        {
            engineStop();
            source.ticks = 0;
        }
        return;
    }
    // A car's horn: sounding while it counts down, then waiting.
    const int32_t ticks = source.ticks;
    if (ticks > 0)
    {
        if (source.soundLength > 0)
            source.ticks = ticks - 1;
        if (source.ticks == 0)
        {
            app->getMemory<uint8_t>(car + 0x50e) = 0;
            engineStop();
            const int32_t left = source.times - 1;
            source.times = left;
            if (left != 0)
                source.ticks = source.waitLength;
            return;
        }
        app->getMemory<uint8_t>(car + 0x50e) = 1;
        engine();
        return;
    }
    if (ticks < 0)
    {
        source.ticks = ticks + 1;
        if (source.ticks == 0)
            source.ticks = source.soundLength;
    }
}

}  // namespace

void copSourcesNearest(App* app, Arithmetic a, int32_t player, int32_t first, int32_t count)
{
    withArithmetic(a, [&](auto real) { return copSourcesIn<decltype(real)>(app, player, first, count); });
}

void copSourceSound(App* app, Arithmetic a, int32_t player, int32_t index)
{
    withArithmetic(a, [&](auto real) { return copSoundIn<decltype(real)>(app, player, index); });
}

namespace
{

/* The listener at player `player`'s camera, and its move since; its direction
 * that of the car at `carSlot`'s (+0xa4), or the moved one's with the camera
 * off it (0x6fd3a0 2 and on). */
void listenerAt(App* app, Arithmetic a, int32_t player, u32 carSlot)
{
    carstate::viewCopied(app, u32(player), kListener);
    const u32 car = arena::at(app, carSlot);
    moveListener(app, a, player, kListener);
    arena::put(app, u32(kListenerDirection.at), std::int32_t(gameSettings(app).replayMode) >= 2 ? kMoved : car + 0xa4);
}

}  // namespace

}  // namespace world

using namespace world;

/* 0x411410's: the race's sound tick.  `copyFrom` and `copyTo` are the
 * moves' source and destination of the listener's place: set before each move. */
void raceSoundTicked(App* app)
{
    u32 copyFrom = 0, copyTo = 0;
    const Arithmetic a = arithmeticOf(nfs::thisThread().fenv.rounding);
    const auto cops = [&](int32_t player, int32_t first, int32_t count) {
        return copSourcesNearest(app, a, player, first, count);
    };
    const auto track = [&](int32_t player) { return trackSoundsFor(app, a, player); };
    const auto listenerOf = [&](int32_t player, u32 carSlot) { return listenerAt(app, a, player, carSlot); };
    const auto closeness = [&](int32_t count, int32_t from) {
        const int32_t r = copsClosenessTold(app, a, count, from);
        kCopsCloseness.set(app, r);
    };
    const auto playerCar = [&](u32 player) { playerCarSounded(app, a, player); };
    if (gameSettings(app).playMode == 1)
    {
        listenerOf(0, 0x570af0);
        cops(0, 0, 1);
        copyTo = kLastPlaces;
        track(0);
        playerCar(0);
        copyFrom = kListener;
        closeness(1, 0);
        copSourceSound(app, a, 0, 0);
        // The listener kept as player 0's last place.
        moveWords(app, copyFrom, copyTo, 3);
        listenerOf(1, 0x570b40);
        playerCar(1);
        track(1);
        cops(1, 1, 1);
        copyTo = 0x570b34;
        closeness(1, 1);
        copyFrom = kListener;
        copSourceSound(app, a, 1, 1);
        moveWords(app, copyFrom, copyTo, 3);
        return;
    }
    if (kReplayCamera(app) == 0)
    {
        listenerOf(0, 0x570af0);
    }
    else
    {
        copyFrom = kReplayListener;
        copyTo = kListener;
        moveWords(app, copyFrom, copyTo, 0x18);
        kListenerDirection.set(app, 0);
    }
    cops(0, 0, 4);
    track(0);
    closeness(4, 0);
    playerCar(0);
    for (int32_t cop = 0; cop < 4; ++cop)
    {
        if (cop == 2)
            copyTo = kLastPlaces;
        if (cop == 3)
            copyFrom = kListener;
        copSourceSound(app, a, 0, cop);
    }
    moveWords(app, copyFrom, copyTo, 3);
}

}  // namespace port
}  // namespace nfs3hp
