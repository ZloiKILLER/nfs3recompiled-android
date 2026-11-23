#include "game_settings.h"
#include "native_frontend_raceloop.h"
#include "native_carstate.h"
#include "port_snd_3d.h"
#include "port_snd_speech.h"
#include "port_sound_calls.h"

#include <cstdint>

/* The cops' radio by where they are, rewritten (port.h says how): a car's
 * radio heard from its place -- loud as it is near, panned to it (the
 * player's side in the split screen) -- and the line the radio says for an
 * event, picked at random among the event's, now and then another.
 *
 * The place's distance and angle from the listener and how far ahead it is
 * (port_sound_3d.cpp) are called as C++ on the car's place, copied as the
 * code copies it into its frame, in the arithmetic the thunks read off the
 * x87; the camera's view and the radio's last line as C++ as well. */
namespace nfs3hp
{
namespace port
{

namespace
{

constexpr u32 kListener = 0x570a78;

/* A place of a car's: its three coordinates (words), as they are in the car. */
world::Vec3 placeOf(App* app, u32 car) { return load<world::Vec3>(app, car + 0x98); }

/* A distance (16.16) as the radio's: its whole part squared, at most 0x15f9. */
int32_t distanceSquared(int32_t distance)
{
    const int32_t whole = distance / 0x10000;
    const int32_t squared = imul(whole, whole);
    return squared >= 0x15f9 ? 0x15f9 : squared;
}

}  // namespace

/* 0x4127c0's: car `car`'s radio, where its driver (0x4124d0's) speaks: heard
 * from the car's place.  The radio's answer. */
static int32_t carRadioHeard(App* app, world::Arithmetic a, u32 car)
{
    const world::Vec3 place = placeOf(app, car);
    const u32 player = load<u32>(app, load<u32>(app, car + 0x624) + 0x1f0);
    const int32_t kind = world::aheadAlongTrack(app, a, place, car + 0xa4);
    if (kind < 0)
        return kind;
    const int32_t distance = world::distanceBetween(app, a, world::vectorAt(app, kListener), place);
    u32 pan;
    if (gameSettings(app).playMode == 1)
        pan = player != 0 ? kSideRight : kSideLeft;
    else
    {
        const int32_t angle = world::angleToPlace(app, a, kListener, place);
        pan = u32(angle);
    }
    return radioStarted(app, car, distanceSquared(distance), kind, pan, int32_t(player));
}

/* 0x412880's: the cop radio of `kind` for car `car`'s player (its +0x624's),
 * from that car's place.  The cop radio's answer. */
static int32_t playerCopRadioHeard(App* app, world::Arithmetic a, u32 car, int32_t kind)
{
    const u32 driver = load<u32>(app, car + 0x624);
    const world::Vec3 place = placeOf(app, driver);
    const u32 player = load<u32>(app, driver + 0x1f0);
    if (gameSettings(app).playMode == 1)
        carstate::viewCopied(app, player, kListener);
    const int32_t distance = world::distanceBetween(app, a, world::vectorAt(app, kListener), place);
    return copRadioStarted(app, int32_t(player), kind, distanceSquared(distance));
}

/* 0x412be0's: the radio's line for event `event`: by the event (at random
 * among its own), in the split screen the player's; another (0x1c, or the
 * event's first) when 0x4cdee0 says the last line said was the event's.  The
 * line. */
int32_t copLineChosen(App* app, int32_t event)
{
    // Random's remainder of 100: past half or not.
    const auto pastHalf = [&]() { return nextRandom(app) % 100 > 0x32; };
    // The last line said (0x4cdee0, raceloop's racerCount: the last line the radio said).
    const auto last = [&]() -> int32_t {
        const u32 line = frontend::raceloop::racerCount(app);
        return int32_t(line);
    };
    const int32_t split = gameSettings(app).playMode;
    if (split == 1)
    {
        if (event == 1)
            return pastHalf() ? 0x20 : 0x21;
        const int32_t line = event + 0x20;
        const int32_t said = last();
        if (event != said)
            return line;
        return pastHalf() ? 0x29 : line;
    }
    const int32_t first = last();
    if (first == 2)
        return event == 1 ? 0x12 : 0x1c;
    int32_t line;
    if (event == 1)
        line = 0x10 + int32_t(nextRandom(app) % 3);
    else if (event == 2 || event == 3)
        line = int32_t(nextRandom(app) & 1) + (event == 2 ? 0x13 : 0x15);
    else
        line = event + 0x13;
    const int32_t said = last();
    if (event != said)
        return line;
    if (pastHalf() && split < 1)
        return 0x1c;
    return event == 2 ? 0x13 : event == 3 ? 0x15 : event + 0x13;
}

/* The radio's entries. */

/* 0x4127c0's core: car `car`'s radio. */
int32_t carRadioCalled(App* app, u32 car)
{
    return carRadioHeard(app, world::arithmeticOf(nfs::thisThread().fenv.rounding), car);
}

/* 0x412880's core: the cop radio of `kind` for car `car`'s player. */
int32_t playerCopRadioCalled(App* app, u32 car, int32_t kind)
{
    return playerCopRadioHeard(app, world::arithmeticOf(nfs::thisThread().fenv.rounding), car, kind);
}

}  // namespace port
}  // namespace nfs3hp
