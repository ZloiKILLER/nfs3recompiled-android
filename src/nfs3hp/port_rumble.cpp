#include "port_rumble.h"

#include "game_settings.h"

#include <lib/gamepad.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace nfs3hp
{
namespace port
{
namespace rumble
{
namespace
{

using nfs::u16;
using nfs::u32;

/* Player one's car, the one the game's force feedback follows (0x4710f0), and the device that
 * force feedback plays on (0x470d30), an index into the settings' devices. */
constexpr u32 kFeedbackCar = 0x678b54, kFeedbackDevice = 0x678b50;
// u32[]: the cars, the players first -- in split screen player one, then player two.
constexpr u32 kPlayerCars = 0x5efa48;
// The cars' records, 0x9ac bytes each.
constexpr u32 kCarRecords = 0x5e1120, kCarBytes = 0x9ac, kCarsAtMost = 64;
/* A car's place (x, y, z) and its speed in the world (x, y, z, m/s), floats; its nose (+0xd8), the
 * last row of its axes at +0xc0; the race's stage (0 racing) and, negative, the game's own stop for its
 * effects -- both as phoneTick (nfs3hp_main.cpp) reads them. */
constexpr u32 kPlace = 0x98, kSpeed = 0xa4, kNose = 0xd8, kStage = 0x164, kFeedbackHold = 0x15c;

constexpr float kTicksPerSecond = 64.0f;
// A car moved farther than this in one tick was put somewhere: its speed's change is no impact.
constexpr float kMoved = 10.0f;
/* The PS3/Vita port's tuning: an impact from 30 m/s^2, full at 150; a jolt from 40 m/s^2 up or down,
 * at most 0.6, full at 88; a slide from 10 degrees off the nose, full at 31, from 8 m/s, full from 20. */
constexpr float kImpactFrom = 30.0f, kImpactRange = 120.0f;
constexpr float kJoltFrom = 40.0f, kJoltRange = 80.0f, kJoltMost = 0.6f;
constexpr float kSlipFrom = 0.17f, kSlipRange = 0.35f, kSlipSpeed = 8.0f, kSlipFullSpeed = 20.0f;
// How fast a hit dies away: an impact over a quarter of a second, a jolt over 80 ms.
constexpr float kImpactFade = 0.25f, kJoltFade = 0.08f;
// The pads hear of a fading hit at most this often; a new hit or a slide starting goes at once.
constexpr Uint64 kSendMs = 25;

struct Car
{
    u32 record = 0;
    bool have = false;
    float place[3] = {};
    float speed[3] = {};
    u32 ticks = 0;  // since its speed last changed
    // What its ticks found since the last frame, and the slide as of its last tick.
    float impact = 0, jolt = 0, slip = 0;
};

/* What the log reports of a slot every few seconds of a race (Debug mode): whether the ticks reach
 * the car at all, and the peaks of what they find and of what goes to the pad. */
struct Peaks
{
    u32 record = 0, ticks = 0, steps = 0;
    float speed = 0, change = 0, vertical = 0, sine = 0, impact = 0, slip = 0;
};

struct Slot
{
    Car car;
    float impact = 0, jolt = 0;  // fading
    float sentImpact = -1, sentSlip = -1;
    Uint64 sentAt = 0;
    Peaks peaks;
};

Slot s_slots[nfs::Gamepad::kSlotCount];
Uint64 s_lastFrame = 0, s_lastLog = 0;

float floatAt(nfs::App* app, u32 address)
{
    return app->getMemory<float>(address);
}

bool isCar(u32 record)
{
    return record >= kCarRecords && record < kCarRecords + kCarBytes * kCarsAtMost
        && (record - kCarRecords) % kCarBytes == 0;
}

// The car a slot's pad belongs to: player one's, and player two's in split screen; 0 for none.
u32 carOf(nfs::App* app, u32 slot)
{
    const auto& settings = gameSettings(app);
    u32 record = 0;
    if (slot == 0)
    {
        record = app->getMemory<u32>(kFeedbackCar);
        if (!isCar(record) && settings.localPlayer < 16)
            record = app->getMemory<u32>(kPlayerCars + settings.localPlayer * 4);
    }
    else if (slot == 1 && settings.playMode == 1)
        record = app->getMemory<u32>(kPlayerCars + 4);
    if (!isCar(record) || app->getMemory<u16>(record + kStage) != 0 || !(floatAt(app, record + kFeedbackHold) >= 0))
        return 0;
    return record;
}

void sample(nfs::App* app, Car& car, Peaks& peaks, u32 record)
{
    if (record != car.record)
    {
        car = Car();
        car.record = record;
    }
    if (!record)
        return;
    float place[3], speed[3], nose[3];
    for (u32 i = 0; i < 3; ++i)
    {
        place[i] = floatAt(app, record + kPlace + i * 4);
        speed[i] = floatAt(app, record + kSpeed + i * 4);
        nose[i] = floatAt(app, record + kNose + i * 4);
        if (!(std::fabs(place[i]) < 1e7f) || !(std::fabs(speed[i]) < 200.0f) || !(std::fabs(nose[i]) <= 2.0f))
        {
            car.have = false;
            car.slip = 0;
            return;
        }
    }
    ++car.ticks;
    peaks.record = record;
    ++peaks.ticks;
    if (car.have)
    {
        if (speed[0] == car.speed[0] && speed[1] == car.speed[1] && speed[2] == car.speed[2])
            return;  // its physics did not step on this tick
        ++peaks.steps;
        const float moved = std::hypot(place[0] - car.place[0], place[1] - car.place[1], place[2] - car.place[2]);
        if (moved < kMoved)
        {
            /* The time the change took: the ticks since the last one, at most two -- the cars' physics
             * steps every second tick, and a car that stood still a while before a hit was hit in one. */
            const float seconds = float(std::min<u32>(car.ticks, 2)) / kTicksPerSecond;
            const float dx = speed[0] - car.speed[0], dy = speed[1] - car.speed[1], dz = speed[2] - car.speed[2];
            const float change = std::sqrt(dx * dx + dy * dy + dz * dz) / seconds;
            peaks.change = std::max(peaks.change, change);
            if (change > kImpactFrom)
                car.impact = std::max(car.impact, std::min(1.0f, (change - kImpactFrom) / kImpactRange));
            const float vertical = std::fabs(dy) / seconds;
            peaks.vertical = std::max(peaks.vertical, vertical);
            if (vertical > kJoltFrom)
                car.jolt = std::max(car.jolt, std::min(kJoltMost, (vertical - kJoltFrom) / kJoltRange));
        }
    }
    std::copy(place, place + 3, car.place);
    std::copy(speed, speed + 3, car.speed);
    car.ticks = 0;
    car.have = true;
    // The slide: the sine of the angle between where the car goes and where its nose points, level.
    car.slip = 0;
    const float along = std::hypot(speed[0], speed[2]), facing = std::hypot(nose[0], nose[2]);
    peaks.speed = std::max(peaks.speed, along);
    if (along > kSlipSpeed && facing > 0.5f)
    {
        const float sine = std::fabs(speed[0] * nose[2] - speed[2] * nose[0]) / (along * facing);
        peaks.sine = std::max(peaks.sine, sine);
        if (sine > kSlipFrom)
            car.slip = std::min(1.0f, (sine - kSlipFrom) / kSlipRange)
                * std::min(1.0f, (along - kSlipSpeed) / (kSlipFullSpeed - kSlipSpeed));
    }
}

/* How strong the game's Force Feedback menu has a kind of effect, 0 to 1: its slider for the kind, by
 * the strength of the device force feedback plays on. */
float strength(nfs::App* app, u32 slider)
{
    const auto& settings = gameSettings(app);
    const u32 device = app->getMemory<u32>(kFeedbackDevice);
    const u32 gain = device < 16 ? settings.devices[device].gain : 75;
    return float(std::min<u32>(slider, 100)) / 100.0f * float(std::min<u32>(gain, 100)) / 100.0f;
}

float quantized(float value)
{
    const float q = std::round(std::clamp(value, 0.0f, 1.0f) * 255.0f) / 255.0f;
    return q < 0.02f ? 0.0f : q;
}

}  // namespace

void ticked(nfs::App* app)
{
    for (u32 slot = 0; slot < nfs::Gamepad::kSlotCount; ++slot)
        sample(app, s_slots[slot].car, s_slots[slot].peaks, carOf(app, slot));
}

void frame(nfs::App* app, bool driving)
{
    const Uint64 now = SDL_GetTicks();
    if (!driving)
        s_lastLog = 0;
    else if (!s_lastLog)
        s_lastLog = now;
    else if (now - s_lastLog >= 3000)
    {
        s_lastLog = now;
        for (u32 slot = 0; slot < nfs::Gamepad::kSlotCount; ++slot)
        {
            Peaks& p = s_slots[slot].peaks;
            if (slot == 0 || p.record)
                SDL_Log("[RUMBLE] slot %u car 0x%x: %u ticks, %u steps; top speed %.1f m/s, change %.0f m/s2, "
                        "vertical %.0f, slide sine %.2f; to the pad impact %.2f slip %.2f (jolts x%.2f, road x%.2f)",
                        unsigned(slot), unsigned(p.record), unsigned(p.ticks), unsigned(p.steps), double(p.speed),
                        double(p.change), double(p.vertical), double(p.sine), double(p.impact), double(p.slip),
                        double(strength(app, gameSettings(app).forceCollision)),
                        double(strength(app, gameSettings(app).forceRoad)));
            p = Peaks();
        }
    }
    const float seconds = s_lastFrame ? float(std::min<Uint64>(now - s_lastFrame, 1000)) / 1000.0f : 0.0f;
    s_lastFrame = now;
    const float impactFade = std::exp(-seconds / kImpactFade), joltFade = std::exp(-seconds / kJoltFade);
    const float jolts = driving ? strength(app, gameSettings(app).forceCollision) : 0.0f;
    const float road = driving ? strength(app, gameSettings(app).forceRoad) : 0.0f;
    for (u32 slot = 0; slot < nfs::Gamepad::kSlotCount; ++slot)
    {
        Slot& s = s_slots[slot];
        if (!driving)
            s.car = Car();
        s.impact = std::max(s.impact * impactFade, s.car.impact);
        s.jolt = std::max(s.jolt * joltFade, s.car.jolt);
        s.car.impact = s.car.jolt = 0;
        if (!driving)
            s.impact = s.jolt = 0;
        const float impact = quantized(std::max(s.impact, s.jolt) * jolts);
        const float slip = quantized(s.car.slip * road);
        s.peaks.impact = std::max(s.peaks.impact, impact);
        s.peaks.slip = std::max(s.peaks.slip, slip);
        if (impact == s.sentImpact && slip == s.sentSlip)
            continue;
        const bool news = impact > s.sentImpact || (slip > 0) != (s.sentSlip > 0) || (impact == 0 && slip == 0);
        if (!news && now - s.sentAt < kSendMs)
            continue;
        nfs::Gamepad::raceRumble(slot, impact, slip);
        s.sentImpact = impact;
        s.sentSlip = slip;
        s.sentAt = now;
    }
}

}  // namespace rumble
}  // namespace port
}  // namespace nfs3hp
