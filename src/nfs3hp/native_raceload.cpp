#include "game_settings.h"
#include "native_game.h"
#include "native_aiplan.h"
#include "native_collide.h"
#include "native_controls_pipeline.h"
#include "native_controls_race.h"
#include "native_ea_memory.h"
#include "native_ea_net.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_menulists.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_simroad.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_appfiles.h"
#include "native_graphics.h"
#include "native_arena.h"
#include "native_handling.h"
#include "native_load_cardb.h"
#include "native_load_saves.h"
#include "native_raceload.h"
#include "native_racestart.h"
#include "native_vertices.h"
#include "os_threads.h"
#include "crt.h"
#include "native_render.h"
#include "port_timer.h"
#include <lib/app.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "race_float.h"

/* The race's cars brought in and kept up, and what goes with them (the
 * game's code from 0x42c2a0 to 0x42f550).
 *
 * The loading: [0x6fd510] cars, each a record of 0x9ac bytes at 0x5e1120 on
 * and one of 0x4ac at 0x5eabe0 on (its performance, [car + 0x528]), its
 * choice -- 0x6c bytes at 0x6fd52c on, +0x14 the car's index -- at
 * [car + 0x220].  Each car's .viv (a car's own, the knock-out's, the
 * traffic's or a pursuit's, as the race and the index say) is loaded whole
 * to [0x553070] while the car is made from it -- its carp.txt read into the
 * performance record -- and freed after.  [0x5efac8] on hold the cars' list
 * (from 0x5efac4 + 4 for the code that counts from 1), [0x5efcc8] on the
 * cars by place and [0x5efc88] on by distance, [0x5efd9c] cars in all.  Each
 * car's handlers -- what moves it, steers it, draws it -- are the task kinds
 * (simcameras::RaceTask) at +0x5f8 to +0x61c, added to the race's task lists (0x4be250)
 * by their priority and taken off again (0x4be2f0).
 *
 * The race's frame: each car's speeds, distance along the track and laps,
 * the places sorted; its headlights' and its shadow's frames.  The race's
 * messages typed and received: a list of lines of 0x70 bytes (+0 who, +4 the
 * text, +0x68 the next, +0x6c the one before) under a lock of its own, its
 * head at [0x5537a0].  The race's controls are read on a thread of their
 * own, woken by the game's timer every fourth tick.  And the collisions
 * between cars and with the track's walls: the boxes' tests, the impulses,
 * the spins.
 *
 * Each is a typed core -- its arguments named, its result returned, its
 * locals C++'s -- giving back what its callers read and, for the x87, what the
 * code leaves on its stack;
 * raceControlsThread is the typed entry the thread starts, countTick what
 * the game's timer calls.  The
 * x87's arithmetic is fp:: in the code's order, each store to a float a
 * float.  The other typed files' functions are called as C++
 * (their headers); a frame whose address a callee of another file is handed is in
 * the arena (arena::Locals). */
namespace nfs3hp
{
namespace raceload
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using frontend::simcameras::RaceTask;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;

// The loading's: the car's .viv loaded whole, the cars in the race, the
// cars' records, their performance records and their choices.
constexpr u32 kCarViv = 0x553070, kCars = 0x5e1120, kCarBytes = 0x9ac;
constexpr u32 kPerformances = 0x5eabe0, kPerformanceBytes = 0x4ac;
constexpr u32 kCarsBytes = 0x9ac0, kPerformancesBytes = 0x4ac0;
// The cars' lists: in order, by place, by distance; how many; each car's
// slot of 0x258 bytes; each car's flag the unloading clears.
constexpr u32 kCarList = 0x5efac8, kByPlace = 0x5efcc8, kByDistance = 0x5efc88, kCarCount = 0x5efd9c;
constexpr u32 kCarSlots = 0x5ef6a0, kCarSlotsBytes = 0x258, kCarFlags = 0x5efd48;
// The race's counts the loading clears.
constexpr u32 kRaceCounts[] = {0x5efd9c, 0x5efda0, 0x5efd98, 0x5efd90, 0x5efda4, 0x5efd94, 0x5efd8c, 0x5efd88,
                                 0x553074, 0x553078};
// The race: its kind's flags, the track, the pursuit's, the knock-out's,
// the player's car, the cars there are.
constexpr u32 kDataPath = 0x7a28b4;
// The time step's: the options' bytes, the step.
constexpr u32 kOption1 = 0x56484e, kOption2 = 0x56483a, kOption3 = 0x564850, kTimeStep = 0x55307c;
// The task lists the handlers go to, by kind.
constexpr u32 kTasks = 0x7d3690, kDrawTasks = 0x7d368c;
// The game's strings: an empty name, "%sp", "%s.txt", the .vivs' paths.
constexpr u32 kNoName = 0x53732c;
constexpr u32 kTrafficViv = 0x537348, kPursuitViv = 0x53735c, kKnockoutViv = 0x537378, kCarVivPath = 0x537388;
// The loading bar's: where the cars start it (75 per cent), 15 per cent for them all.
constexpr u32 kBarStart = 0x42960000;
constexpr double kBarCars = 15.0;  // [0x537340]
// The race's frame: the track's nodes and their records (0x24 bytes each),
// the race's frame counter, the camera's car and the race's light.
constexpr u32 kTrackNodes = 0x5dd940, kTrackRecords = 0x5dd948, kFrameCounter = 0x7d3684;
constexpr u32 kLight = 0x7a3a60;
// Its doubles: 1024 (a turn's heading), 2^-16 (a node's direction), 1/32 (the
// frame's fraction), a quarter.
constexpr double kHeadingScale = 1024.0;  // [0x537398]
constexpr double kNodeScale = 1.52587890625e-05;  // [0x5373a0]
constexpr double kThirtySecond = 0.03125;  // [0x5373a8]
constexpr double kQuarter = 0.25;  // [0x5373b0]
// The message lines: their head (the lock, the first line, the last), the
// lines' numbers, a line's size and its block's name; the race's network:
// whether it is up, its mode, its machines (<< 16) and players' list; the
// mark of a message sent.
constexpr u32 kLines = 0x5537a0, kLineSerial = 0x55379c, kLineBytes = 0x70, kLineName = 0x5373b8;
constexpr u32 kNetworkUp = 0x7a22da, kNetworkMode = 0x7a22e4, kMachines = 0x7a2274, kPlayers = 0x7a21f0;
constexpr u32 kMessageSent = 0x7a22a8;
// The race controls' thread: its event and what it is set with, the ticks
// counted (each, every second, every fourth), whether the timer has it,
// the function it is given, the timer's count the start clears.
constexpr u32 kControlsEvent = 0x5efdf0, kTicks = 0x5efdf4, kHalfTicks = 0x5efdf8;
constexpr u32 kWakes = 0x5efdfc, kAllTicks = 0x5efe00, kTicking = 0x5537a4;
constexpr u32 kTimerCount = 0x79c4ac;
// The collisions': the two cars' frames one in the other (the axes, 9
// floats, and the place of each), the corner taken in, the contact's points.
constexpr u32 kAxesBA = 0x5efee0, kAxesAB = 0x5efe90, kPlaceBA = 0x5efe60, kPlaceAB = 0x5efe6c;
constexpr u32 kCorner0 = 0x5eff04, kCorner1 = 0x5efeb4, kCorner2 = 0x5efeb8;
constexpr u32 kContact = 0x5efe78, kContactOther = 0x5efe84;
// Their numbers: 5 (a float), 0.75 the impulse's scale, 1/(2 pi), the spin's
// most (1.8), 0.9, the speed a wall damps (22), its damping (0.958), 0.975;
// a corner's fractions (0.75, 0.5, 0.8); a hit counted past 5.
constexpr u32 kImpulseScale = 0x5537ac, kMostSpin = 0x5537b0;
constexpr float kFiveTimes = 5.0f;  // [0x5373bc]
constexpr double kOneTurn = 0.159154958;  // [0x5373c4]
constexpr u32 kFastAlong = 0x5537b8, kWallDamping = 0x5537b4;
constexpr double kNinetenths = 0.9;  // [0x5373cc]
constexpr double kSlowZ = 0.975;  // [0x5373d4]
constexpr u32 kFourFifths = 0x5373ec;
constexpr double kThreeQuarters = 0.75;  // [0x5373dc]
constexpr double kHalf = 0.5;  // [0x5373e4]
constexpr double kFive = 5.0;  // [0x5373f4]
u16 half(nfs::App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

void putHalf(nfs::App* app, u32 address, u16 value)
{
    app->getMemory<u16>(address) = value;
}

nfs::Extended f32(nfs::App* app, u32 address)
{
    return nfs::Extended(app->getMemory<float>(address));
}

nfs::Extended f64(nfs::App* app, u32 address)
{
    return nfs::Extended(app->getMemory<double>(address));
}

/* fcomp, fcompp or fucompp's comparison and fnstsw ax: the x87's status
 * word, which the code leaves in ax, and the flags sahf takes from it -- CF
 * (C0) `below`, ZF (C3) `equal`, both set when unordered. */
struct Status
{
    u16 word;
    bool below, equal;
};

Status compare(const nfs::Extended& a, const nfs::Extended& b)
{
    const u16 word = fp::compare(a, b);
    return {word, (word & 0x100) != 0, (word & 0x4000) != 0};
}

using App = nfs::App;
using Float = nfs::Extended;
using i32 = std::int32_t;

// A car's record's (the race's, 0x9ac bytes): the node it was at, its
// distance into the race, its node, its place, the laps it has done and
// those it owes, its choice and its performance record.
constexpr u32 kCarLastNode = 4, kCarDistance = 8, kCarNode = 0x1c, kCarLaps = 0x204, kCarLapsOwed = 0x208;
constexpr u32 kCarChoice = 0x220, kCarPerformance = 0x528;
// A message line's: who sent it, its text, the next, the one before; the
// lines' head's: the lock, the first line, the last.
constexpr u32 kLineFrom = 0, kLineText = 4, kLineNext = 0x68, kLineBefore = 0x6c;
constexpr u32 kHeadLock = 0, kHeadFirst = 4, kHeadLast = 8;

u32 floatBits(float f)
{
    u32 bits;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

float floatOf(u32 bits)
{
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

void putFloat(App* app, u32 address, float f) { app->getMemory<float>(address) = f; }

// The flags of the blocks the cars' loading and the message lines allocate.
constexpr u32 kBlockFlags = 0x10;

/* The message lines' lock ([[0x5537a0]]) taken or let go of (`enter`); the lines' head. */
u32 lockLines(App* app, bool enter)
{
    const u32 head = at(app, kLines);
    const u32 lock = at(app, head + kHeadLock);
    if (enter)
        os::locks::enter(app, lock);
    else
        os::locks::leave(app, lock);
    return head;
}

/* The dot product of the vectors at `a` and `b` (0x4e01f0), off the x87's stack. */
Float dot(App* app, u32 a, u32 b)
{
    return Float(vertices::dotProduct(app, a, b));
}

/* The same on vectors the caller holds (the game's through vertices::vec::floats). */
Float dot(const float* a, const float* b)
{
    return Float(vertices::vec::dot(a, b));
}

/* 0x4a2bc0: a speed of the car's, off the x87's stack. */
Float carSpeed(App* app, u32 car)
{
    return Float(frontend::simroad::offsetAcrossValue(app, car));
}

/* aiplan::roadSliceIndex (stdcall): the road's slice of the node `node` at
 * the speed of those bits. */
u32 roadSliceIndex(App* app, u32 node, u32 speedBits)
{
    return aiplan::roadSlice(app, node, floatOf(speedBits));
}

/* atan2 (0x4ea9c0, simcameras's; stdcall) of the floats of those bits. */
Float arcTangent(App* app, u32 xBits, u32 zBits)
{
    return Float(frontend::simcameras::angleOfFloatsValue(app, xBits, zBits));
}

/* __CHP: the value to an integer, towards 0, as a whole value. */
Float chop(App*, Float value)
{
    return fp::chop(value);
}

/* 0x4dffb0: the vector at `a` and the one at `b` added into `out` (1, the
 * vectors' count). */
void addVectors(App* app, u32 a, u32 b, u32 out)
{
    vertices::offsetVectorList<true>(app, 1, a, b, out);
}

/* addVectors and scaleVectors on vectors the caller holds (the game's through
 * vertices::vec::floats). */
void addVectors(const float* a, const float* b, float* out)
{
    vertices::vec::offset<true>(1, a, b, out);
}

void scaleVectors(const float* from, u32 factorBits, float* to)
{
    vertices::vec::scaleBy(1, from, floatOf(factorBits), to);
}

/* 0x4e06a0: the vector at `vector`'s length (vertices::vectorLength). */
Float normalize(App* app, u32 vector)
{
    return Float(vertices::vectorLength(app, vector));
}

/* 0x4972f0: the vector at `vector` normalized; its length
 * (vertices::normaliseVector). */
Float vectorLength(App* app, u32 vector)
{
    return Float(vertices::normaliseVector(app, vector));
}

/* normalize, vectorLength and cross on vectors the caller holds (the game's through
 * vertices::vec::floats). */
Float normalize(const float* vector)
{
    return Float(vertices::vec::length(vector));
}

Float vectorLength(float* vector)
{
    return Float(vertices::vec::normalise(vector));
}

void cross(const float* a, const float* b, float* out)
{
    frontend::simcameras::host::cross(a, b, out);
}

}  // namespace

// The cores other cores call before they are defined.
void closeLines(App* app);
void clearLines(App* app);
void openLines(App* app);
u32 appendLine(App* app, u32 text);
void openViv(App* app, u32 choice);
void freeCarViv(App* app);
void sortPlaces(App* app);

/* 0x42c2a0: the car's performance text, the file `name` in the car's
 * .viv ([0x553070]; 0x4ea290 finds its place and size), copied out into a
 * block of its own and read (0x4b1380) into the car's performance record
 * ([car + 0x528]); the block freed.  [car + 0x9a8] what 0x439710 gives for
 * the car's index (0 to 49), else 0. */
constexpr u32 kChoiceIndex = 0x14, kCarModelSlot = 0x9a8;
constexpr i32 kCarIndexes = 0x32;  // the 50 cars' own

void readCarPerformance(App* app, u32 car, const char* name)
{
    u32 size = 0, place = 0;
    load::host::locateEntryNamed(app, at(app, kCarViv), name, 0, &place, &size);
    const u32 from = place + at(app, kCarViv);
    const u32 block = ea::reserved(app, kNoName, size, kBlockFlags);
    ea::moveMemory(app, block, from, size);
    frontend::appfiles::carDataRead(app, at(app, car + kCarPerformance), block, size, 0u);
    if (block != 0)
        ea::purgeBlock(app, block);
    const i32 index = i32(placeAt<u32>(app, at(app, car + kCarChoice) + kChoiceIndex));
    u32 model = 0;
    if (index >= 0 && index < kCarIndexes)
    {
        model = frontend::raceloading::carByte3a0(app, u32(index));
    }
    put(app, car + kCarModelSlot, model);
}

/* 0x42c350: the race's car `slot` (if there are that many), its record `car`,
 * made from its .viv: prepared (0x4285f0), its performance record `performance`, its
 * performance text ("<folder>p.txt") read, its
 * drawing (0x4a78d6, unless +0x200 has 0x40) and shapes (0x4b7d30) made,
 * placed on the grid (0x42bcb0) and reset (0x40cb70) -- the loading bar's
 * tick (0x4a33d0) between. */
void loadCar(App* app, u32 car, u32 slot, u32 performance)
{
    if (i32(slot) >= i32(gameSettings(app).entryCount))
        return;
    frontend::raceloading::carClearDriving(app, car);
    const u32 index = placeAt<u32>(app, at(app, car + kCarChoice) + kChoiceIndex);
    put(app, car + kCarPerformance, performance);
    const u32 prefix = load::prefixOf(app, index);
    // The names: "<prefix>p" and "<prefix>p.txt".
    const std::string shortName = std::string(arena::text(app, prefix)) + "p";
    const std::string textName = shortName + ".txt";
    readCarPerformance(app, car, textName.c_str());
    frontend::raceloading::stopCheck(app);
    if ((byte(app, car + 0x200) & 0x40) == 0)
        handling::tuneHandling(app, car);
    frontend::raceloading::stopCheck(app);
    render::carTexturesMade(app, car, at(app, kCarViv));
    frontend::raceloading::stopCheck(app);
    racestart::placeOnGridOf(app, car, slot);
    frontend::raceloading::stopCheck(app);
    aiplan::resetTraffic(app, car);
}

/* 0x42c400: the car's handlers -- what moves it, steers it, draws it --
 * as its kind is: a player's, else (+0x200 bit 1) the computer's -- a
 * pursuer's (0x10), traffic (0x20) -- and in a split screen race with more
 * than one player, every car but the player's that is not driven by one of
 * the people (+0x1f0) the network's, +0x201 bit 1 set. */
void setHandlers(App* app, u32 car)
{
    put(app, car + 0x5fc, 1);
    put(app, car + 0x600, u32(RaceTask::PlayerControls));
    put(app, car + 0x604, u32(RaceTask::LapTask));
    put(app, car + 0x608, u32(RaceTask::PhysicsStepCar));
    put(app, car + 0x60c, u32(RaceTask::RoadStep));
    put(app, car + 0x610, u32(RaceTask::MoveBySpeed));
    put(app, car + 0x614, u32(RaceTask::SpinSixtyFourth));
    put(app, car + 0x618, u32(RaceTask::FrameCollisions));
    put(app, car + 0x61c, u32(RaceTask::UpdateCarOf));
    const u8 kind = byte(app, car + 0x200);
    put(app, car + 0x5f8, u32(RaceTask::CarTrackEnvironment));
    if ((kind & 2) != 0)
    {
        put(app, car + 0x600, u32(RaceTask::CopStepOf));
        put(app, car + 0x5fc, 0);
        if ((kind & 0x10) != 0)
            put(app, car + 0x600, u32(RaceTask::DriveTraffic));
        if ((kind & 0x20) != 0)
            put(app, car + 0x600, u32(RaceTask::CopDriverDone));
        put(app, car + 0x614, u32(RaceTask::SpinThirtySecond));
        put(app, car + 0x608, u32(RaceTask::AiStepCar));
    }
    const auto& settings = gameSettings(app);
    if (settings.networkGame != 0 && s32(settings.playMode) > 1)
    {
        const u32 driver = at(app, car + 0x1f0);
        if (driver != u32(settings.localPlayer) && s32(driver) < s32(settings.racerCount))
        {
            put(app, car + 0x600, u32(RaceTask::CopRestartOf));
            put(app, car + 0x608, u32(RaceTask::AiStepCar));
            const u8 network = byte(app, car + 0x201);
            put(app, car + 0x614, u32(RaceTask::SpinThirtySecond));
            putByte(app, car + 0x201, u8(network | 2));
        }
    }
}

/* 0x42c530: the race's cars back on the grid: the lists by place and by
 * distance the cars' list again, and each car placed (0x42bcb0), reset
 * (0x40cb70) and prepared (0x4285f0) afresh. */
void restartCars(App* app)
{
    for (i32 i = 0; i < i32(at(app, kCarCount)); ++i)
    {
        const u32 car = at(app, kCarList + u32(i) * 4);
        put(app, kByPlace + u32(i) * 4, car);
        put(app, kByDistance + u32(i) * 4, car);
    }
    for (i32 i = 0; i < i32(at(app, kCarCount)); ++i)
    {
        const u32 car = at(app, kCarList + u32(i) * 4);
        racestart::placeOnGridOf(app, car, u32(i));
        aiplan::resetTraffic(app, car);
        frontend::raceloading::carClearDriving(app, car);
    }
}

/* 0x42c660: the cars' slots (0x258 bytes at 0x5ef6a0) cleared (memset). */
void clearSlots(App* app)
{
    crt::memset(app, kCarSlots, 0, kCarSlotsBytes);
}

/* 0x42c680: the loading bar's tick, and the race's counts -- the cars in
 * all among them -- 0. */
void clearCounts(App* app)
{
    frontend::raceloading::stopCheck(app);
    for (const u32 count : kRaceCounts)
        put(app, count, 0);
}

/* 0x42c6d0: the cars' list's 16 pointers 0. */
void clearList(App* app)
{
    for (u32 slot = 0; slot < 0x10; ++slot)
        put(app, kCarList + slot * 4, 0);
}

/* 0x42c700: the race's cars loaded: the last race's freed (0x42bb80), the
 * counts and the list cleared, the cars' and their performance records
 * zeroed (ea::clearBytes); then each car's .viv loaded, the car made (0x428700)
 * from its choice and loaded (loadRaceCar), the .viv freed -- the loading
 * bar from 75 per cent on, 15 per cent for them all -- and every car's
 * handlers set. */
void loadCars(App* app)
{
    racestart::loadStartGridOf(app);
    clearCounts(app);
    clearList(app);
    float bar = 75.0f;  // per cent, where the cars start the loading bar
    ea::clearBytes(app, kCars, kCarsBytes);
    ea::clearBytes(app, kPerformances, kPerformancesBytes);
    for (i32 i = 0; i < i32(gameSettings(app).entryCount); ++i)
    {
        bar = float(fp::add(fp::div(nfs::Extended(kBarCars), Float(i32(gameSettings(app).entryCount))), Float(bar)));
        {
            // The per cent in the word the code pushes, the bar handed its address.
            u32 perCent = floatBits(bar);
            graphics::loadingProgress(app, &perCent);
        }
        frontend::raceloading::stopCheck(app);
        const u32 choice = SETTINGS_ADDRESS(entries) + u32(i) * 0x6c;
        openViv(app, choice);
        const u32 car = kCars + u32(i) * kCarBytes;
        put(app, car + kCarChoice, choice);
        frontend::raceloading::carJoinLists(app, car);
        loadCar(app, at(app, kCarList + u32(i) * 4), u32(i), kPerformances + u32(i) * kPerformanceBytes);
        freeCarViv(app);
    }
    for (i32 i = 0; i < i32(gameSettings(app).entryCount); ++i)
    {
        frontend::raceloading::stopCheck(app);
        setHandlers(app, at(app, kCarList + u32(i) * 4));
    }
}

/* 0x42c7f0: the race's time step ([0x55307c]): 0.001 when the three
 * options' bytes (0x56484e and 0x56483a, then 0x564850) have a bit in
 * common, else 0.1. */
constexpr u32 kFineStep = 0x3a83126f, kCoarseStep = 0x3dcccccd;  // 0.001f and 0.1f, as bits

void pickTimeStep(App* app)
{
    const bool fine = (byte(app, kOption1) & byte(app, kOption2) & byte(app, kOption3)) != 0;
    put(app, kTimeStep, fine ? kFineStep : kCoarseStep);
}

/* 0x42c830: every car's handlers added to the race's task lists
 * (0x4be250: the list, the handler, the car, its priority):
 * +0x5f8 at 6, +0x600 at 0x15, +0x604 at 0x19 to the drawing's list (if
 * +0x200 has 8 or 4), +0x60c and +0x608 at 0x1e, +0x618 at 0x28, +0x61c at
 * 0x32, +0x610 at 0x1e to the drawing's, +0x614 at 0x1e to the drawing's
 * (+0x200 has 4) or the other. */
void addTasks(App* app)
{
    for (i32 i = 0; i < i32(gameSettings(app).entryCount); ++i)
    {
        const u32 car = at(app, kCarList + u32(i) * 4);
        const auto add = [&](u32 list, u32 handler, u32 priority) {
            frontend::simcameras::taskListAdd(app, at(app, list), RaceTask(at(app, car + handler)), car, priority);
        };
        add(kTasks, 0x5f8, 6);
        add(kTasks, 0x600, 0x15);
        if ((byte(app, car + 0x200) & 0xc) != 0)
            add(kDrawTasks, 0x604, 0x19);
        add(kTasks, 0x60c, 0x1e);
        add(kTasks, 0x608, 0x1e);
        add(kTasks, 0x618, 0x28);
        add(kTasks, 0x61c, 0x32);
        add(kDrawTasks, 0x610, 0x1e);
        add((byte(app, car + 0x200) & 4) != 0 ? kDrawTasks : kTasks, 0x614, 0x1e);
    }
}

/* 0x42c950: the .viv of the car whose choice is at `choice` loaded whole to
 * [0x553070] (loadFile, flags 0x10), its path sprintf'd from the game's
 * data path: in a knock-out race ([0x6fd4fc] bit 1) the track's
 * traffic -- a pursuit's for tracks 0x11 to 0x14 -- or the knock-out's
 * car.viv after that; else the car's own (index 0 to 49), a pursuit's
 * traffic (500 to 599) or the traffic's. */
void openViv(App* app, u32 choice)
{
    std::string path;
    // sprintf's text of `format` with `words` to the path.
    const auto print = [&](u32 format, const arena::Words& words) {
        path = crt::host::format(app, format, words);
    };
    // The path of the car of index `index`, from its folder and its name.
    const auto carPath = [&](u32 format, u32 index) {
        const u32 folder = load::prefixOf(app, index);
        const u32 name = load::folderOf(app, index);
        print(format, arena::Words{kDataPath, name, folder});
    };
    const auto& settings = gameSettings(app);
    if ((std::uint8_t(settings.raceFlags) & 2) != 0)
    {
        const i32 track = i32(settings.cheatTrack);
        if (track <= 0x10)
            carPath(kTrafficViv, u32(track + 0x32));
        else if (track <= 0x14)
            carPath(kPursuitViv, u32(track + 0x1e3));
        else
            print(kKnockoutViv, arena::Words{kDataPath});
    }
    else
    {
        const i32 index = i32(placeAt<u32>(app, choice + kChoiceIndex));
        const u32 format = index >= 0 && index < kCarIndexes ? kCarVivPath
                             : index >= 0x1f4 && index <= 0x257 ? kPursuitViv
                                                                : kTrafficViv;
        carPath(format, u32(index));
    }
    const u32 viv = ea::host::loadWhole(app, path.c_str(), kBlockFlags);
    put(app, kCarViv, viv);
}

/* 0x42ca80: the car's .viv ([0x553070]) freed, if there is one, and 0. */
void freeCarViv(App* app)
{
    const u32 viv = at(app, kCarViv);
    if (viv == 0)
        return;
    ea::purgeBlock(app, viv);
    put(app, kCarViv, 0);
}

/* 0x42cab0: every car's handlers taken off the race's task lists (0x4be2f0:
 * the list, the handler) -- +0x604 only if +0x200 has 1, the force
 * feedback's (0x471e10) if the car is the one it is played from -- its
 * shapes freed, its flag (0x5efd48) and its slot's first word (0x5ef6a0)
 * 0. */
void removeTasks(App* app)
{
    for (i32 i = 0; i < i32(at(app, kCarCount)); ++i)
    {
        const u32 slot = u32(i) * 4;
        const u32 car = at(app, kCarList + slot);
        const auto remove = [&](u32 list, u32 handler) {
            frontend::raceloading::listRemove(app, at(app, list), at(app, car + handler), car);
        };
        remove(kTasks, 0x5f8);
        remove(kTasks, 0x600);
        if ((byte(app, car + 0x200) & 1) != 0)
            remove(kDrawTasks, 0x604);
        remove(kTasks, 0x608);
        remove(kTasks, 0x60c);
        remove(kDrawTasks, 0x610);
        remove(kTasks, 0x618);
        remove(kTasks, 0x61c);
        const bool forced = controls::forceCar(app, car);
        if (forced)
            frontend::raceloading::listRemove(app, at(app, kTasks), u32(RaceTask::ForcesFrame), car);
        remove((byte(app, car + 0x200) & 4) != 0 ? kDrawTasks : kTasks, 0x614);
        frontend::rendercars::freeCarModel(app, car);
        if (at(app, kCarFlags + slot) != 0)
            put(app, kCarFlags + slot, 0);
        if (at(app, kCarSlots + slot) != 0)
            put(app, kCarSlots + slot, 0);
    }
}

/* 0x42cc20: the car's laps counted as its node on the track (+0x1c)
 * passes the line, against the last (+4): forwards, from past node 500 to
 * 0 a lap on (+0x208 up), from 0 to 50 back past 500 a lap undone (+0x208
 * down, or +0x204 up, a lap lost, when there is none); backwards
 * ([0x6fd4c0]) the other way.  The node kept as the last. */
void countLap(App* app, u32 car)
{
    const i32 node = i32(at(app, car + kCarNode)), last = i32(at(app, car + kCarLastNode));
    if (node == last)
        return;
    const auto nearStart = [](i32 at) { return at >= 0 && at <= 0x32; };
    const auto owe = [&] { put(app, car + kCarLapsOwed, at(app, car + kCarLapsOwed) + 1); };
    const auto done = [&] {
        const i32 owed = i32(at(app, car + kCarLapsOwed));
        if (owed > 0)
            put(app, car + kCarLapsOwed, u32(owed - 1));
        else
            put(app, car + kCarLaps, at(app, car + kCarLaps) + 1);
    };
    if (gameSettings(app).backwards == 0)
    {
        if (node > 0x1f4 && last == 0)
            owe();
        else if (nearStart(node) && last > 0x1f4)
            done();
    }
    else if (nearStart(node) && last > 0x1f4)
        owe();
    else if (last <= 0x32 && node > 0x1f4)
        done();
    put(app, car + kCarLastNode, u32(node));
}

/* 0x42cd00: the car's speed along its own axes, onto the x87's stack:
 * its velocity (+0x124) along each of its axes (+0xc0, +0xcc, +0xd8; a dot
 * product, 0x4e01f0) made positive and weighed by +0x114, +0x118, +0x11c,
 * summed. */
constexpr u32 kAxesVelocity = 0x124, kCarAxes = 0xc0, kAxisWeights = 0x114;

Float axesSpeed(App* app, u32 car)
{
    float sum = 0.0f;
    Float speed = 0.0;
    for (u32 axis = 0; axis < 3; ++axis)
    {
        const Float part = dot(app, car + kAxesVelocity, car + kCarAxes + axis * 0xc);
        const float along = float(part);
        // fcomp of 0 with it, its size as the code makes it: negated when not
        // over 0 -- a NaN kept as it is, as the x87's unordered answer has it.
        const float size = Float(along) <= 0.0 ? float(-Float(along)) : along;
        const Float weighed = fp::mul(Float(size), f32(app, car + kAxisWeights + axis * 4));
        speed = axis == 0 ? weighed : fp::add(weighed, Float(sum));
        sum = float(speed);
    }
    return speed;
}

/* 0x42cdd0: the car's velocity (+0xa4) along its forward axis (+0x13c),
 * onto the x87's stack. */
constexpr u32 kForwardVelocity = 0xa4, kForwardAxis = 0x13c;

Float forwardSpeed(App* app, u32 car)
{
    const Float x = fp::mul(f32(app, car + kForwardVelocity), f32(app, car + kForwardAxis));
    const Float y = fp::mul(f32(app, car + kForwardVelocity + 4), f32(app, car + kForwardAxis + 4));
    const Float xy = fp::add(y, x);
    const Float z = fp::mul(f32(app, car + kForwardVelocity + 8), f32(app, car + kForwardAxis + 8));
    return fp::add(xy, z);
}

/* 0x42ce10: the car's distance into the race (+8): its laps (+0x204)
 * times the track's nodes ([0x5dd940]) and its node -- backwards, the nodes
 * less its node; 0 while it owes laps (+0x208). */
void setRaceDistance(App* app, u32 car)
{
    const u32 nodes = at(app, kTrackNodes);
    if (i32(at(app, car + kCarLapsOwed)) > 0)
        put(app, car + kCarDistance, 0);
    else
    {
        const u32 node = gameSettings(app).backwards != 0 ? nodes - at(app, car + kCarNode) : at(app, car + kCarNode);
        put(app, car + kCarDistance, at(app, car + kCarLaps) * nodes + node);
    }
    put(app, kTrackNodes, nodes);  // the count written back as it was, as the code does
}

/* 0x42ce70: each car's race state for the frame, for those that are in it
 * (+0x89): its speed along its axes (+0x21c) and another of its speeds
 * (0x4a2bc0, +0x7b8) and what that is in its gearing (0x40e2b0, +0x638);
 * its heading (atan2 of +0x1a8, +0x1b0, times 1024, +0x210); its forward
 * speed (+0x7c0) and its size (+0x7c4); whether it is going the wrong way
 * (+0x5f4: the track node's forward direction against its forward axis,
 * the race's direction aside); and, if it is on the track (+0x74), its laps
 * and distance.  Then the places sorted. */
constexpr u32 kCarInRace = 0x89, kCarOnTrack = 0x74, kCarWrongWay = 0x5f4, kCarHeading = 0x210;
constexpr u32 kCarAxesSpeed = 0x21c, kCarSpeedSlot = 0x7b8, kCarSlice = 0x638, kCarForwardSpeed = 0x7c0;
constexpr u32 kCarForwardSize = 0x7c4, kCarDirection = 0x1a8, kCarForwardAxis = 0xd8;

void updateCars(App* app)
{
    for (i32 i = 0; i < i32(at(app, kCarCount)); ++i)
    {
        const u32 car = at(app, kCarList + u32(i) * 4);
        if (byte(app, car + kCarInRace) == 0)
            continue;
        const Float axes = axesSpeed(app, car);
        putFloat(app, car + kCarAxesSpeed, float(axes));
        const Float speed = carSpeed(app, car);
        putFloat(app, car + kCarSpeedSlot, float(speed));
        const u32 gear = roadSliceIndex(app, at(app, car + kCarNode), at(app, car + kCarSpeedSlot));
        const u32 x = at(app, car + kCarDirection), z = at(app, car + kCarDirection + 8);
        put(app, car + kCarSlice, gear);
        const Float angle = arcTangent(app, x, z);
        const Float heading = chop(app, fp::mul(angle, nfs::Extended(kHeadingScale)));
        put(app, car + kCarHeading, u32(fp::toInteger<s32>(heading)));
        const float forward = float(forwardSpeed(app, car));
        putFloat(app, car + kCarForwardSpeed, forward);
        // fcomp of 0 with it, its size as the code makes it: negated when not
        // over 0 -- a NaN kept as it is, as the x87's unordered answer has it.
        putFloat(app, car + kCarForwardSize, Float(forward) <= 0.0 ? float(-Float(forward)) : forward);
        // The node's direction: three signed bytes of its record (0x24 bytes
        // each), each << 9 times 2^-16.
        const u32 records = at(app, kTrackRecords);
        const auto part = [&](u32 offset) {
            const u32 bits = at(app, records + at(app, car + kCarNode) * 0x24 + offset);
            return Float(s32(u32(s32(bits) >> 0x18) << 9));
        };
        const Float scale = nfs::Extended(kNodeScale);
        float direction[3];  // the node's forward direction, for the dot product
        direction[0] = float(fp::mul(part(0x11), scale));
        direction[1] = float(fp::mul(part(0x12), scale));
        direction[2] = float(fp::mul(scale, part(0x13)));
        const Float along = dot(vertices::vec::floats(app, car + kCarForwardAxis), direction);
        // fcompp of 0 with it: the wrong way when it is not over 0, a NaN not.
        const u32 wrong = along <= 0.0 ? 1 : 0;
        put(app, car + kCarWrongWay, u32(gameSettings(app).backwards) ^ wrong);
        if (half(app, car + kCarOnTrack) != 0)
        {
            countLap(app, car);
            setRaceDistance(app, car);
        }
    }
    sortPlaces(app);
}

/* 0x42cff0: the frame counter ([0x7d3684]) modulo 32, in 32nds, onto the
 * x87's stack. */
nfs::ExtendedResult fractionOfFrame(App* app)
{
    return fp::mul(Float(i32(at(app, kFrameCounter)) % 0x20), nfs::Extended(kThirtySecond));
}

/* 0x42d020: the car's headlights' beam (if it has them, +0x734): its
 * point (+0x780) the car's place (+0x98) and its forward axis (+0xcc) scaled
 * by the frame's fraction (0x4dffb0); a matrix of the car's (+0x738, its
 * axes copied, sizes 3.5, 15 and 30, its colours) turned by the fraction
 * (0x4eaab0) and transposed into +0x75c; the point less the car's in it
 * (+0x78c). */
/* The matrix at `matrix` times `vector`, into `out` (written after all is read): the code's
 * inlined product, each row's three products summed in its order. */
void transformPoint(const float* matrix, const float (&vector)[3], float* out)
{
    Float first[3], second[3], sum[3], third[3];
    for (u32 k = 0; k < 3; ++k)
        first[k] = fp::mul(Float(vector[0]), Float(matrix[k]));
    for (u32 k = 0; k < 3; ++k)
        second[k] = fp::mul(Float(vector[1]), Float(matrix[3 + k]));
    for (u32 k = 0; k < 3; ++k)
        sum[k] = fp::add(first[k], second[k]);
    for (u32 k = 0; k < 3; ++k)
        third[k] = fp::mul(Float(vector[2]), Float(matrix[6 + k]));
    for (u32 k = 0; k < 3; ++k)
        sum[k] = fp::add(sum[k], third[k]);
    for (u32 k = 0; k < 3; ++k)
        out[k] = float(sum[k]);
}

/* The same with the matrix and `out` the arena's. */
void transformPoint(App* app, u32 matrix, const float (&vector)[3], u32 out)
{
    transformPoint(vertices::vec::floats(app, matrix), vector, vertices::vec::floats(app, out));
}

/* The point less the car's place, negated, as the code makes it. */
void backFrom(App* app, u32 point, float (&back)[3])
{
    for (u32 k = 0; k < 3; ++k)
        back[k] = float(-f32(app, point + k * 4));
}

void placeLights(App* app, u32 car)
{
    if (at(app, car + 0x734) == 0)
        return;
    const float fraction = float(fractionOfFrame(app));
    addVectors(app, car + 0x98, car + 0xcc, car + 0x780);
    for (u32 k = 0; k < 9; ++k)
        put(app, car + 0x738 + k * 4, at(app, car + kCarAxes + k * 4));
    put(app, car + 0x798, 0x40600000);  // 3.5
    put(app, car + 0x79c, 0x41700000);  // 15
    put(app, car + 0x7a0, 0x41f00000);  // 30
    put(app, car + 0x7a4, 0xff8080ff);
    put(app, car + 0x7a8, 0xffff8080);
    frontend::simcameras::rotateY(app, car + 0x738, floatBits(fraction), car + 0x738);
    frontend::simcameras::transpose(app, car + 0x738, car + 0x75c);
    float back[3];
    backFrom(app, car + 0x780, back);
    transformPoint(app, car + 0x75c, back, car + 0x78c);
}

/* 0x42d160: the car's shadow and lights' frame (if +0x660; its
 * headlights' first, if +0x200 has 0x20 and it has them): a point ahead of
 * the car's place along its forward axis (+0x10c) and its up axis (+0x67c,
 * a quarter of +0x11c), to +0x6ac; a matrix of the car's axes (+0x664),
 * sized and coloured as the camera's car and the race's light have it, turned
 * (0x4ea9e0) and transposed into +0x688; the point less the car's in it
 * (+0x6b8). */
bool placeShadow(App* app, u32 car)
{
    if ((byte(app, car + 0x200) & 0x20) != 0 && at(app, car + 0x734) != 0)
        placeLights(app, car);
    if (at(app, car + 0x660) == 0)
        return false;
    float point[3], step[3];
    std::memcpy(point, vertices::vec::floats(app, car + 0x98), sizeof point);
    scaleVectors(vertices::vec::floats(app, car + 0xcc), at(app, car + 0x10c), step);
    addVectors(point, step, point);
    const float up = float(fp::mul(f32(app, car + 0x11c), nfs::Extended(kQuarter)));
    scaleVectors(vertices::vec::floats(app, car + 0x67c), floatBits(up), step);
    addVectors(point, step, point);
    std::memcpy(vertices::vec::floats(app, car + 0x6ac), point, sizeof point);
    for (u32 k = 0; k < 9; ++k)
        put(app, car + 0x664 + k * 4, at(app, car + kCarAxes + k * 4));
    // The camera's car in a race with the race's light on, or not.
    const bool lit = gameSettings(app).detailFlagFc == 1 && at(app, kLight) != 0;
    u32 width, length, colour, angle;
    if (at(app, car + 0x660) == 1)
    {
        width = lit ? 0x41200000 : 0x41a00000;  // 10, 20
        length = 0x42200000;                    // 40
        colour = lit ? 0xb0b0b0b0 : 0xffffffff;
        angle = 0x3d800000;  // 1/16
    }
    else
    {
        width = lit ? 0x41a00000 : 0x42200000;  // 20, 40
        length = 0x42700000;                    // 60
        colour = lit ? 0xe0e0e0e0 : 0xffffffff;
        angle = 0x3d000000;  // 1/32
    }
    put(app, car + 0x6c8, width);
    put(app, car + 0x6cc, length);
    put(app, car + 0x6d0, colour);
    put(app, car + 0x6c4, 0x3f800000);  // 1
    frontend::simcameras::rotateX(app, car + 0x664, angle, car + 0x664);
    put(app, car + 0x6d4, 0);
    frontend::simcameras::transpose(app, car + 0x664, car + 0x688);
    float back[3];
    backFrom(app, car + 0x6ac, back);
    transformPoint(app, car + 0x688, back, car + 0x6b8);
    return true;
}

/* 0x42d3e0: the race's places: the cars by place sorted (insertion) by
 * their node (+0x1c) -- reversed when backwards, through the frame -- each
 * car's place (+0x1fc) set; the cars by distance sorted by +8. */
/* An insertion sort of the cars' list at `list` by the field `field`. */
void sortCars(App* app, u32 list, u32 field, i32 count)
{
    for (i32 i = 1; i < count; ++i)
    {
        const u32 car = at(app, list + u32(i) * 4);
        const i32 key = i32(at(app, car + field));
        i32 j = i - 1;
        for (; j >= 0; --j)
        {
            const u32 moved = at(app, list + u32(j) * 4);
            if (key >= i32(at(app, moved + field)))
                break;
            put(app, list + u32(j + 1) * 4, moved);
        }
        put(app, list + u32(j + 1) * 4, car);
    }
}

void sortPlaces(App* app)
{
    const i32 count = i32(at(app, kCarCount));
    sortCars(app, kByPlace, kCarNode, count);
    if (gameSettings(app).backwards != 0 && count > 0)
    {
        std::vector<u32> reversed(static_cast<size_t>(count));
        for (i32 i = 0; i < count; ++i)
            reversed[size_t(i)] = at(app, kByPlace + u32(count - 1 - i) * 4);
        for (i32 i = 0; i < count; ++i)
            put(app, kByPlace + u32(i) * 4, reversed[size_t(i)]);
    }
    for (i32 i = 0; i < count; ++i)
        put(app, at(app, kByPlace + u32(i) * 4) + 0x1fc, u32(i));
    sortCars(app, kByDistance, kCarDistance, count);
    put(app, kCarCount, u32(count));
}

/* 0x42d500: a hook of the game's that does nothing -- push ebp, mov ebp,
 * esp, pop ebp (a dozen callers). */
void noHook(App* app)
{
    (void)app;
}

/* 0x42d520: another that does nothing, the same. */
void noHook2(App* app)
{
    (void)app;
}

/* 0x42d620: the message text `text` shown as the race's message lines
 * (0x436e10): whole if it fits (0x441900), else a line at a time -- 100 bytes
 * of it copied (strncpy) and broken where the line no longer fits.  The copy
 * and the line are the host's.  The code's frame has them side by side, the
 * copy first, both starting as zeros (nfs3.exe's at 0x42d550 and 0x42d5b4)
 * that the memset and the strncpy write over before anything reads them: a
 * copy of 100 characters, with no ending of its own, counts 100 there (the
 * line after it cleared); the line here keeps a 0 after its 100 bytes. */
void showText(App* app, const char* text)
{
    constexpr u32 kMost = 0x64;  // a line's bytes, and the text's copied
    const u32 fits = frontend::menulists::host::panelLineFits(app, text);
    if (fits != 0)
    {
        collide::host::addText(app, 0, text);
        return;
    }
    char line[kMost + 1] = {};  // the memset's zeros
    char copy[kMost];
    std::strncpy(copy, text, kMost);
    u32 length = 0;
    while (length < kMost && copy[length] != 0)
        ++length;
    u32 count = 0;  // the line's characters
    for (u32 next = 0; i32(next) < i32(length);)
    {
        ++count;
        line[count - 1] = copy[next];
        ++next;
        const u32 fit = frontend::menulists::host::panelLineFits(app, line);
        if (fit == 0)
        {
            // The line full: ended, shown, cleared, the character again.
            line[count] = 0;
            collide::host::addText(app, 0, line);
            --next;
            std::memset(line, 0, kMost);
            count = 0;
        }
        if (i32(next) >= i32(kMost))
            break;
    }
    if (line[0] != 0)
        collide::host::addText(app, 0, line);
}

/* 0x42d710: the message text `text` (`bytes` long, after its first byte) sent to
 * every other machine of a network race (the players' list at 0x7a21f0 from
 * 1, but the machine `from`) while the network is up ([0x7a22da], [0x7a22e4] 1),
 * and its text added to the message lines; [0x7a22a8] 1.  No caller but a
 * pointer.  The message lines' head the adding leaves. */
u32 sendToOthers(App* app, u32 from, u32 text, u32 bytes)
{
    if (half(app, kNetworkUp) != 0 && at(app, kNetworkMode) == 1)
        for (i32 machine = 1; machine < i32(at(app, kMachines)) >> 16; ++machine)
        {
            const u32 player = at(app, kPlayers + u32(machine) * 4);
            if (player != from)
                ea::packetSent(app, player, text, bytes);
        }
    const u32 added = appendLine(app, text + 1);
    putHalf(app, kMessageSent, 1);
    return added;
}

/* 0x42d790: the message box opened (0x436c40, its description a local:
 * 1, 10, 100, 0, 0, 0, 7, 1) and the message lines made afresh. */
void openAllMessages(App* app)
{
    const u32 box[] = {1, 0xa, 0x64, 0, 0, 0, 7, 1};
    collide::openChannels(app, &box[0]);
    openLines(app);
}

/* 0x42d7f0: the message box closed (0x436cf0) and the message lines with
 * it. */
void closeAllMessages(App* app)
{
    collide::closeChannels(app);
    closeLines(app);
}

/* 0x42d800: the message box cleared (0x436d40) and the message lines after
 * the first. */
void clearAllMessages(App* app)
{
    collide::clearAllChannels(app);
    clearLines(app);
}

/* 0x42d810: the message text `text` sent to the other machines (0x4a60e0, a
 * packet of a newline byte and the text, its ending too) and shown. */
void sendTyped(App* app, const char* text)
{
    const u32 bytes = u32(std::strlen(text)) + 1;  // its ending too
    std::vector<nfs::u8> packet(bytes + 1);
    packet[0] = 0xa;
    std::memcpy(packet.data() + 1, text, bytes);
    ea::host::packetSent(app, 0u, static_cast<const void*>(packet.data()),
                                                       bytes + 1);
    showText(app, text);
}

/* 0x42d860: a message line allocated (0x70 bytes) and cleared; or 0. */
u32 newLine(App* app)
{
    const u32 line = ea::reserved(app, kLineName, kLineBytes, kBlockFlags);
    if (line != 0)
        crt::memset(app, line, 0, kLineBytes);
    return line;
}

/* 0x42d8a0: the message line `line` freed, if there is one. */
void freeLine(App* app, u32 line)
{
    if (line != 0)
        ea::purgeBlock(app, line);
}

/* 0x42d8b0: a message line of the text `text` (100 bytes of it, strncpy), numbered `from`, put
 * after the line `after`; the line, or 0 (no text, no memory). */
u32 insertLine(App* app, u32 from, u32 text, u32 after)
{
    if (text == 0)
        return 0;
    const u32 line = newLine(app);
    if (line == 0)
        return line;
    put(app, line + kLineFrom, from);
    crt::strncpy(app, line + kLineText, text, 0x64);
    const u32 next = at(app, after + kLineNext);
    if (next != 0)
        put(app, next + kLineBefore, line);
    put(app, line + kLineNext, at(app, after + kLineNext));
    put(app, line + kLineBefore, after);
    put(app, after + kLineNext, line);
    return line;
}

/* 0x42d910: the message line `line` and every one after it freed. */
void freeLines(App* app, u32 line)
{
    while (line != 0)
    {
        const u32 next = at(app, line + kLineNext);
        freeLine(app, line);
        line = next;
    }
}

/* The lines after the first, from `rest`, freed and the first the last
 * again. */
void dropRest(App* app, u32 rest)
{
    freeLines(app, rest);
    const u32 head = at(app, kLines);
    put(app, at(app, head + kHeadFirst) + kLineNext, 0);
    put(app, head + kHeadLast, at(app, head + kHeadFirst));
}

/* The lines' lock let go of and freed (0x4eb360), their head freed and 0. */
void dropHead(App* app)
{
    lockLines(app, false);
    ea::lockFreed(app, at(app, at(app, kLines) + kHeadLock));
    ea::purgeBlock(app, at(app, kLines));
    put(app, kLines, 0);
}

/* 0x42d940: the message lines after the first freed, under their lock. */
void clearLines(App* app)
{
    lockLines(app, true);
    const u32 head = at(app, kLines);
    if (head != 0)
    {
        const u32 first = at(app, head + kHeadFirst);
        if (first != 0)
        {
            const u32 rest = at(app, first + kLineNext);
            if (rest != 0)
                dropRest(app, rest);
        }
    }
    lockLines(app, false);
}

/* 0x42d9b0: each message line after the first shown (showMessage), and
 * then freed, under their lock. */
void showLines(App* app)
{
    lockLines(app, true);
    const u32 head = at(app, kLines);
    if (head != 0 && at(app, head + kHeadFirst) != 0)
    {
        for (u32 line = at(app, at(app, head + kHeadFirst) + kLineNext); line != 0; line = at(app, line + kLineNext))
            showText(app, &app->getMemory<char>(line + kLineText));
        const u32 rest = at(app, at(app, at(app, kLines) + kHeadFirst) + kLineNext);
        if (rest != 0)
            dropRest(app, rest);
    }
    lockLines(app, false);
}

/* 0x42da30: the text `text` added as the last message line, numbered by
 * [0x55379c], under their lock -- if there is a text and the lines are;
 * the lines' head the letting it go of leaves. */
u32 appendLine(App* app, u32 text)
{
    lockLines(app, true);
    const u32 head = at(app, kLines);
    if (text != 0 && head != 0 && at(app, head + kHeadFirst) != 0)
    {
        const u32 last = at(app, head + kHeadLast);
        if (last != 0)
        {
            const u32 serial = at(app, kLineSerial) + 1;
            put(app, kLineSerial, serial);
            const u32 line = insertLine(app, serial, text, last);
            if (line != 0)
                put(app, at(app, kLines) + kHeadLast, line);
        }
    }
    return lockLines(app, false);
}

/* 0x42daf0: the message lines freed, under their lock, the lock freed
 * (0x4eb360) and the lines' head freed and 0. */
void closeLines(App* app)
{
    const u32 head = at(app, kLines);
    if (head == 0)
        return;
    os::locks::enter(app, at(app, head + kHeadLock));
    const u32 first = at(app, at(app, kLines) + kHeadFirst);
    if (first != 0)
    {
        freeLines(app, first);
        put(app, at(app, kLines) + kHeadFirst, 0);
        put(app, at(app, kLines) + kHeadLast, 0);
    }
    dropHead(app);
}

/* 0x42db70: the message lines made afresh: the old freed (closeLines), their
 * head (12 bytes: the lock, the first line, the last) allocated, its lock
 * made (0x4eb2e0) and, under it, an empty first line -- none, and all of it
 * freed again. */
void openLines(App* app)
{
    closeLines(app);
    const u32 head = ea::reserved(app, kLineName, 0xc, kBlockFlags);
    put(app, kLines, head);
    if (head == 0)
        return;
    const u32 lock = ea::newLock(app);
    put(app, at(app, kLines) + kHeadLock, lock);
    os::locks::enter(app, lock);
    put(app, at(app, kLines) + kHeadFirst, 0);
    put(app, at(app, kLines) + kHeadLast, 0);
    const u32 line = newLine(app);
    if (line == 0)
    {
        dropHead(app);
        return;
    }
    put(app, at(app, kLines) + kHeadFirst, line);
    put(app, at(app, kLines) + kHeadLast, line);
    lockLines(app, false);
}

// port: the race controls' wakes their thread has not answered yet: two before it gets the context are one event.
static u32 s_controlsOwed = 0;

/* 0x42dc20: the race controls' thread: an event made ([0x5efdf0]), then
 * for ever the event waited for and the race's controls read (0x48f550).
 * A safepoint at its loop's head. */
void raceControlsRun(App* app)
{
    const u32 event = ea::newAutoEvent(app);
    put(app, kControlsEvent, event);
    s_controlsOwed = 0;
    for (;;)
    {
        app->safepoint();
        ea::eventWaited(app, at(app, kControlsEvent));
        // A frame of the controls for each wake not answered yet, four at most: no more are queued ahead of the race.
        u32 owed = s_controlsOwed > 4 ? 4 : s_controlsOwed;
        s_controlsOwed = 0;
        for (; owed > 0; --owed)
            controls::readControls(app);
    }
}

/* 0x42dc20: raceControlsRun as a thread's function. */
void raceControlsThread(App* app)
{
    raceControlsRun(app);
}

/* 0x42dc40: the race controls' event set (0x4dfb20). */
void wakeControls(App* app)
{
    ++s_controlsOwed;
    ea::eventPosted(app, at(app, kControlsEvent));
}

/* 0x42dc60: the game's timer's call: the ticks counted ([0x5efdf4],
 * [0x5efe00]), every second of them counted again ([0x5efdf8]) and every
 * second of those -- a fourth tick -- the race controls woken ([0x5efdfc]
 * counts them). */
void countTick(App* app)
{
    put(app, kTicks, at(app, kTicks) + 1);
    put(app, kAllTicks, at(app, kAllTicks) + 1);
    if ((byte(app, kTicks) & 1) != 0)
        return;
    put(app, kHalfTicks, at(app, kHalfTicks) + 1);
    if ((byte(app, kHalfTicks) & 1) != 0)
        return;
    put(app, kWakes, at(app, kWakes) + 1);
    wakeControls(app);
}

/* 0x42dcb0: the race controls' ticks from 0, and, the first time
 * ([0x5537a4]), countTick (0x42dc60) given to the game's timer (0x48ee30) and
 * the counts -- 0x79c4ac's too -- 0. */
void startTick(App* app)
{
    put(app, kAllTicks, 0);
    if (at(app, kTicking) != 0)
        return;
    put(app, kTicking, 1);
    port::timerCallbackAdded(app, port::TimerCallback::RaceControlsTick);
    for (const u32 count : {kTicks, kHalfTicks, kWakes, kTimerCount})
        put(app, count, 0);
}

/* 0x42dd00: countTick taken from the game's timer (0x48ee90), if it
 * was given. */
void stopTick(App* app)
{
    if (at(app, kTicking) == 0)
        return;
    put(app, kTicking, 0);
    port::timerCallbackRemoved(app, port::TimerCallback::RaceControlsTick);
}

/* 0x42dd60: whether the corner (the three signs, each -1, 0 or 1, as
 * the box's axes go) of the car `other`'s box -- its half sizes +0x114, +0x118,
 * +0x11c -- is inside the car `box`'s: the corner taken into box's frame
 * by the axes at 0x5efee0 and the place at 0x5efe60 (the cars' frames one in
 * the other, made before) to 0x5eff04, 0x5efeb4, 0x5efeb8 and held against
 * box's sizes.  Inside: 1, and the corner from other's axes and sizes in the
 * world (0x5efe78, from other's place +0x98) and from other's middle (0x5efe84);
 * else 0.  stdcall's 4 bytes. */
bool cornerIn(App* app, u32 box, u32 other, i32 firstSign, i32 secondSign, i32 thirdSign)
{
    float first, second, third;
    const Float t1 = Float(i32(secondSign));
    second = float(t1);
    const Float t2 = fp::mul(t1, f32(app, kAxesBA + 4));
    const Float t3 = Float(i32(firstSign));
    first = float(t3);
    const Float t4 = fp::mul(t3, f32(app, kAxesBA));
    const Float t5 = Float(first);
    const Float t6 = fp::mul(t5, f32(app, kAxesBA + 12));
    const Float t7 = Float(first);
    const Float t8 = fp::mul(t7, f32(app, kAxesBA + 24));
    const Float t9 = Float(second);
    const Float t10 = fp::mul(t9, f32(app, kAxesBA + 16));
    const Float t11 = Float(second);
    const Float t12 = fp::add(t2, t4);
    const Float t13 = fp::mul(t11, f32(app, kAxesBA + 28));
    const Float t14 = Float(i32(thirdSign));
    third = float(t14);
    const Float t15 = fp::mul(t14, f32(app, kAxesBA + 8));
    const Float t16 = fp::add(t6, t10);
    const Float t17 = fp::add(t8, t13);
    const Float t18 = Float(third);
    const Float t19 = fp::mul(t18, f32(app, kAxesBA + 20));
    const Float t20 = Float(third);
    const Float t21 = fp::add(t12, t15);
    const Float t22 = fp::mul(t20, f32(app, kAxesBA + 32));
    const Float t23 = f32(app, kPlaceBA);
    const Float t24 = fp::add(t16, t19);
    const Float t25 = fp::add(t17, t22);
    const Float t26 = f32(app, kPlaceBA + 4);
    const Float t27 = fp::add(t21, t23);
    const Float t28 = f32(app, kPlaceBA + 8);
    putFloat(app, kCorner0, float(t27));
    const Float t29 = fp::add(t24, t26);
    const Float t30 = fp::add(t25, t28);
    putFloat(app, kCorner1, float(t29));
    putFloat(app, kCorner2, float(t30));
    if (t30 > f32(app, box + 0x11c))
        return false;
    const Float t31 = f32(app, box + 0x11c);
    const Float t32 = -t31;
    if (t32 > f32(app, kCorner2))
        return false;
    const Float t33 = f32(app, kCorner0);
    if (t33 > f32(app, box + 0x114))
        return false;
    const Float t34 = f32(app, box + 0x114);
    const Float t35 = -t34;
    if (t35 > f32(app, kCorner0))
        return false;
    const Float t36 = f32(app, kCorner1);
    if (t36 > f32(app, box + 0x118))
        return false;
    const Float t37 = f32(app, box + 0x118);
    const Float t38 = -t37;
    if (t38 > f32(app, kCorner1))
        return false;
    const Float t39 = Float(first);
    const Float t40 = fp::mul(t39, f32(app, other + 0xc0));
    const Float t41 = Float(first);
    const Float t42 = fp::mul(t41, f32(app, other + 0xc4));
    const Float t43 = Float(first);
    const Float t44 = fp::mul(t43, f32(app, other + 0xc8));
    const Float t45 = f32(app, other + 0xc0);
    const Float t46 = fp::mul(t45, f32(app, other + 0x114));
    const Float t47 = Float(second);
    const Float t48 = fp::mul(t47, f32(app, other + 0xcc));
    const Float t49 = f32(app, other + 0xc4);
    const Float t50 = fp::add(t40, t48);
    const Float t51 = fp::mul(t49, f32(app, other + 0x114));
    const Float t52 = Float(third);
    const Float t53 = fp::mul(t52, f32(app, other + 0xd8));
    const Float t54 = f32(app, other + 0xc8);
    const Float t55 = fp::mul(t54, f32(app, other + 0x114));
    const Float t56 = fp::add(t50, t53);
    const Float t57 = fp::mul(t46, Float(first));
    putFloat(app, kContact, float(t56));
    const Float t58 = Float(second);
    const Float t59 = fp::mul(t58, f32(app, other + 0xd0));
    const Float t60 = fp::mul(t51, Float(first));
    const Float t61 = fp::add(t42, t59);
    const Float t62 = fp::mul(t55, Float(first));
    const Float t63 = Float(third);
    const Float t64 = fp::mul(t63, f32(app, other + 0xdc));
    const Float t65 = Float(second);
    const Float t66 = fp::mul(t65, f32(app, other + 0xd4));
    const Float t67 = fp::add(t61, t64);
    const Float t68 = fp::add(t57, f32(app, other + 0x98));
    putFloat(app, kContact + 4, float(t67));
    const Float t69 = f32(app, other + 0xcc);
    const Float t70 = fp::mul(t69, f32(app, other + 0x118));
    const Float t71 = fp::add(t44, t66);
    const Float t72 = fp::add(t60, f32(app, other + 0x9c));
    const Float t73 = Float(third);
    const Float t74 = fp::mul(t73, f32(app, other + 0xe0));
    const Float t75 = f32(app, other + 0xd0);
    const Float t76 = fp::mul(t75, f32(app, other + 0x118));
    const Float t77 = fp::add(t71, t74);
    const Float t78 = fp::add(t62, f32(app, other + 0xa0));
    putFloat(app, kContact + 8, float(t77));
    const Float t79 = f32(app, other + 0xd4);
    const Float t80 = fp::mul(t79, f32(app, other + 0x118));
    const Float t81 = fp::mul(t70, Float(second));
    const Float t82 = fp::mul(t76, Float(second));
    const Float t83 = fp::add(t68, t81);
    const Float t84 = fp::mul(t80, Float(second));
    const Float t85 = f32(app, other + 0xd8);
    const Float t86 = fp::mul(t85, f32(app, other + 0x11c));
    const Float t87 = fp::add(t72, t82);
    const Float t88 = fp::add(t78, t84);
    const Float t89 = f32(app, other + 0xdc);
    const Float t90 = fp::mul(t89, f32(app, other + 0x11c));
    const Float t91 = f32(app, other + 0xe0);
    const Float t92 = fp::mul(t91, f32(app, other + 0x11c));
    const Float t93 = fp::mul(t86, Float(third));
    const Float t94 = fp::mul(t90, Float(third));
    const Float t95 = fp::mul(t92, Float(third));
    const Float t96 = fp::add(t83, t93);
    const Float t97 = fp::add(t87, t94);
    const Float t98 = fp::add(t88, t95);
    putFloat(app, kContactOther, float(t96));
    putFloat(app, kContactOther + 4, float(t97));
    putFloat(app, kContactOther + 8, float(t98));
    return true;
}

/* 0x42e010: cornerInBox the other way round: the corner of the car `box`'s
 * box taken into the car `other`'s frame (the axes at 0x5efe90, less the place
 * at 0x5efe6c), held against other's sizes; the corner from box's axes and
 * sizes made negative (0x5efe78) and from box's middle (0x5efe84). */
bool cornerInBack(App* app, u32 box, u32 other, i32 firstSign, i32 secondSign, i32 thirdSign)
{
    float first, second, third;
    const Float t1 = Float(i32(secondSign));
    second = float(t1);
    const Float t2 = fp::mul(t1, f32(app, kAxesAB + 12));
    const Float t3 = Float(i32(firstSign));
    first = float(t3);
    const Float t4 = fp::mul(t3, f32(app, kAxesAB));
    const Float t5 = Float(first);
    const Float t6 = fp::mul(t5, f32(app, kAxesAB + 4));
    const Float t7 = Float(first);
    const Float t8 = fp::mul(t7, f32(app, kAxesAB + 8));
    const Float t9 = Float(second);
    const Float t10 = fp::mul(t9, f32(app, kAxesAB + 16));
    const Float t11 = Float(second);
    const Float t12 = fp::add(t2, t4);
    const Float t13 = fp::mul(t11, f32(app, kAxesAB + 20));
    const Float t14 = Float(i32(thirdSign));
    third = float(t14);
    const Float t15 = fp::mul(t14, f32(app, kAxesAB + 24));
    const Float t16 = fp::add(t6, t10);
    const Float t17 = fp::add(t8, t13);
    const Float t18 = Float(third);
    const Float t19 = fp::mul(t18, f32(app, kAxesAB + 28));
    const Float t20 = Float(third);
    const Float t21 = fp::add(t12, t15);
    const Float t22 = fp::mul(t20, f32(app, kAxesAB + 32));
    const Float t23 = f32(app, kPlaceAB);
    const Float t24 = fp::add(t16, t19);
    const Float t25 = fp::add(t17, t22);
    const Float t26 = f32(app, kPlaceAB + 4);
    const Float t27 = fp::sub(t21, t23);
    const Float t28 = f32(app, kPlaceAB + 8);
    putFloat(app, kCorner0, float(t27));
    const Float t29 = fp::sub(t24, t26);
    const Float t30 = fp::sub(t25, t28);
    putFloat(app, kCorner1, float(t29));
    putFloat(app, kCorner2, float(t30));
    if (t30 > f32(app, other + 0x11c))
        return false;
    const Float t31 = f32(app, other + 0x11c);
    const Float t32 = -t31;
    if (t32 > f32(app, kCorner2))
        return false;
    const Float t33 = f32(app, kCorner0);
    if (t33 > f32(app, other + 0x114))
        return false;
    const Float t34 = f32(app, other + 0x114);
    const Float t35 = -t34;
    if (t35 > f32(app, kCorner0))
        return false;
    const Float t36 = f32(app, kCorner1);
    if (t36 > f32(app, other + 0x118))
        return false;
    const Float t37 = f32(app, other + 0x118);
    const Float t38 = -t37;
    if (t38 > f32(app, kCorner1))
        return false;
    const Float t39 = Float(first);
    const Float t40 = fp::mul(t39, f32(app, box + 0xc0));
    const Float t41 = Float(first);
    const Float t42 = fp::mul(t41, f32(app, box + 0xc4));
    const Float t43 = Float(first);
    const Float t44 = fp::mul(t43, f32(app, box + 0xc8));
    const Float t45 = f32(app, box + 0xc0);
    const Float t46 = fp::mul(t45, f32(app, box + 0x114));
    const Float t47 = Float(second);
    const Float t48 = fp::mul(t47, f32(app, box + 0xcc));
    const Float t49 = f32(app, box + 0xc4);
    const Float t50 = fp::add(t40, t48);
    const Float t51 = fp::mul(t49, f32(app, box + 0x114));
    const Float t52 = Float(third);
    const Float t53 = fp::mul(t52, f32(app, box + 0xd8));
    const Float t54 = f32(app, box + 0xc8);
    const Float t55 = fp::mul(t54, f32(app, box + 0x114));
    const Float t56 = fp::add(t50, t53);
    const Float t57 = fp::mul(t46, Float(first));
    const Float t58 = -t56;
    putFloat(app, kContact, float(t58));
    const Float t59 = Float(second);
    const Float t60 = fp::mul(t59, f32(app, box + 0xd0));
    const Float t61 = fp::mul(t51, Float(first));
    const Float t62 = fp::add(t42, t60);
    const Float t63 = fp::mul(t55, Float(first));
    const Float t64 = Float(third);
    const Float t65 = fp::mul(t64, f32(app, box + 0xdc));
    const Float t66 = Float(second);
    const Float t67 = fp::mul(t66, f32(app, box + 0xd4));
    const Float t68 = fp::add(t62, t65);
    const Float t69 = fp::add(t57, f32(app, box + 0x98));
    const Float t70 = -t68;
    putFloat(app, kContact + 4, float(t70));
    const Float t71 = f32(app, box + 0xcc);
    const Float t72 = fp::mul(t71, f32(app, box + 0x118));
    const Float t73 = fp::add(t44, t67);
    const Float t74 = fp::add(t61, f32(app, box + 0x9c));
    const Float t75 = Float(third);
    const Float t76 = fp::mul(t75, f32(app, box + 0xe0));
    const Float t77 = f32(app, box + 0xd0);
    const Float t78 = fp::mul(t77, f32(app, box + 0x118));
    const Float t79 = fp::add(t73, t76);
    const Float t80 = fp::add(t63, f32(app, box + 0xa0));
    const Float t81 = -t79;
    putFloat(app, kContact + 8, float(t81));
    const Float t82 = f32(app, box + 0xd4);
    const Float t83 = fp::mul(t82, f32(app, box + 0x118));
    const Float t84 = fp::mul(t72, Float(second));
    const Float t85 = fp::mul(t78, Float(second));
    const Float t86 = fp::add(t69, t84);
    const Float t87 = fp::mul(t83, Float(second));
    const Float t88 = f32(app, box + 0xd8);
    const Float t89 = fp::mul(t88, f32(app, box + 0x11c));
    const Float t90 = fp::add(t74, t85);
    const Float t91 = fp::add(t80, t87);
    const Float t92 = f32(app, box + 0xdc);
    const Float t93 = fp::mul(t92, f32(app, box + 0x11c));
    const Float t94 = f32(app, box + 0xe0);
    const Float t95 = fp::mul(t94, f32(app, box + 0x11c));
    const Float t96 = fp::mul(t89, Float(third));
    const Float t97 = fp::mul(t93, Float(third));
    const Float t98 = fp::mul(t95, Float(third));
    const Float t99 = fp::add(t86, t96);
    const Float t100 = fp::add(t90, t97);
    const Float t101 = fp::add(t91, t98);
    putFloat(app, kContactOther, float(t99));
    putFloat(app, kContactOther + 4, float(t100));
    putFloat(app, kContactOther + 8, float(t101));
    return true;
}

/* 0x42e2c0: cornerInBox with the corner from other's axes worked out the
 * other way about -- each axis times its size first, then by the corner's
 * sign -- and stored in another order. */
bool cornerIn2(App* app, u32 box, u32 other, i32 firstSign, i32 secondSign, i32 thirdSign)
{
    float first, second, third;
    const Float t1 = Float(i32(secondSign));
    second = float(t1);
    const Float t2 = fp::mul(t1, f32(app, kAxesBA + 4));
    const Float t3 = Float(i32(firstSign));
    first = float(t3);
    const Float t4 = fp::mul(t3, f32(app, kAxesBA));
    const Float t5 = Float(first);
    const Float t6 = fp::mul(t5, f32(app, kAxesBA + 12));
    const Float t7 = Float(first);
    const Float t8 = fp::mul(t7, f32(app, kAxesBA + 24));
    const Float t9 = Float(second);
    const Float t10 = fp::mul(t9, f32(app, kAxesBA + 16));
    const Float t11 = Float(second);
    const Float t12 = fp::add(t2, t4);
    const Float t13 = fp::mul(t11, f32(app, kAxesBA + 28));
    const Float t14 = Float(i32(thirdSign));
    third = float(t14);
    const Float t15 = fp::mul(t14, f32(app, kAxesBA + 8));
    const Float t16 = fp::add(t6, t10);
    const Float t17 = fp::add(t8, t13);
    const Float t18 = Float(third);
    const Float t19 = fp::mul(t18, f32(app, kAxesBA + 20));
    const Float t20 = Float(third);
    const Float t21 = fp::add(t12, t15);
    const Float t22 = fp::mul(t20, f32(app, kAxesBA + 32));
    const Float t23 = f32(app, kPlaceBA);
    const Float t24 = fp::add(t16, t19);
    const Float t25 = fp::add(t17, t22);
    const Float t26 = f32(app, kPlaceBA + 4);
    const Float t27 = fp::add(t21, t23);
    const Float t28 = f32(app, kPlaceBA + 8);
    putFloat(app, kCorner0, float(t27));
    const Float t29 = fp::add(t24, t26);
    const Float t30 = fp::add(t25, t28);
    putFloat(app, kCorner1, float(t29));
    putFloat(app, kCorner2, float(t30));
    if (t30 > f32(app, box + 0x11c))
        return false;
    const Float t31 = f32(app, box + 0x11c);
    const Float t32 = -t31;
    if (t32 > f32(app, kCorner2))
        return false;
    const Float t33 = f32(app, kCorner0);
    if (t33 > f32(app, box + 0x114))
        return false;
    const Float t34 = f32(app, box + 0x114);
    const Float t35 = -t34;
    if (t35 > f32(app, kCorner0))
        return false;
    const Float t36 = f32(app, kCorner1);
    if (t36 > f32(app, box + 0x118))
        return false;
    const Float t37 = f32(app, box + 0x118);
    const Float t38 = -t37;
    if (t38 > f32(app, kCorner1))
        return false;
    const Float t39 = f32(app, other + 0xc0);
    const Float t40 = fp::mul(t39, f32(app, other + 0x114));
    const Float t41 = f32(app, other + 0xc4);
    const Float t42 = fp::mul(t41, f32(app, other + 0x114));
    const Float t43 = f32(app, other + 0xc8);
    const Float t44 = fp::mul(t43, f32(app, other + 0x114));
    const Float t45 = Float(first);
    const Float t46 = fp::mul(t40, t45);
    const Float t47 = fp::mul(t42, t45);
    const Float t48 = fp::add(t46, f32(app, other + 0x98));
    const Float t49 = fp::mul(t45, t44);
    const Float t50 = f32(app, other + 0xcc);
    const Float t51 = fp::mul(t50, f32(app, other + 0x118));
    const Float t52 = fp::add(t47, f32(app, other + 0x9c));
    const Float t53 = fp::add(t49, f32(app, other + 0xa0));
    const Float t54 = f32(app, other + 0xd0);
    const Float t55 = fp::mul(t54, f32(app, other + 0x118));
    const Float t56 = f32(app, other + 0xd4);
    const Float t57 = fp::mul(t56, f32(app, other + 0x118));
    const Float t58 = Float(second);
    const Float t59 = fp::mul(t51, t58);
    const Float t60 = fp::mul(t55, t58);
    const Float t61 = fp::add(t48, t59);
    const Float t62 = fp::mul(t57, t58);
    const Float t63 = f32(app, other + 0xd8);
    const Float t64 = fp::mul(t63, f32(app, other + 0x11c));
    const Float t65 = fp::add(t52, t60);
    const Float t66 = fp::add(t53, t62);
    const Float t67 = f32(app, other + 0xdc);
    const Float t68 = fp::mul(t67, f32(app, other + 0x11c));
    const Float t69 = f32(app, other + 0xe0);
    const Float t70 = fp::mul(t69, f32(app, other + 0x11c));
    const Float t71 = Float(third);
    const Float t72 = fp::mul(t64, t71);
    const Float t73 = fp::mul(t68, t71);
    const Float t74 = fp::mul(t71, t70);
    const Float t75 = fp::add(t61, t72);
    const Float t76 = fp::add(t65, t73);
    const Float t77 = fp::add(t74, t66);
    putFloat(app, kContactOther + 4, float(t76));
    putFloat(app, kContactOther + 8, float(t77));
    putFloat(app, kContactOther, float(t75));
    return true;
}

/* 0x42e4f0: cornerInBoxBack worked out as cornerInBox2 is. */
bool cornerInBack2(App* app, u32 box, u32 other, i32 firstSign, i32 secondSign, i32 thirdSign)
{
    float first, second, third;
    const Float t1 = Float(i32(secondSign));
    second = float(t1);
    const Float t2 = fp::mul(t1, f32(app, kAxesAB + 12));
    const Float t3 = Float(i32(firstSign));
    first = float(t3);
    const Float t4 = fp::mul(t3, f32(app, kAxesAB));
    const Float t5 = Float(first);
    const Float t6 = fp::mul(t5, f32(app, kAxesAB + 4));
    const Float t7 = Float(first);
    const Float t8 = fp::mul(t7, f32(app, kAxesAB + 8));
    const Float t9 = Float(second);
    const Float t10 = fp::mul(t9, f32(app, kAxesAB + 16));
    const Float t11 = Float(second);
    const Float t12 = fp::add(t2, t4);
    const Float t13 = fp::mul(t11, f32(app, kAxesAB + 20));
    const Float t14 = Float(i32(thirdSign));
    third = float(t14);
    const Float t15 = fp::mul(t14, f32(app, kAxesAB + 24));
    const Float t16 = fp::add(t6, t10);
    const Float t17 = fp::add(t8, t13);
    const Float t18 = Float(third);
    const Float t19 = fp::mul(t18, f32(app, kAxesAB + 28));
    const Float t20 = Float(third);
    const Float t21 = fp::add(t12, t15);
    const Float t22 = fp::mul(t20, f32(app, kAxesAB + 32));
    const Float t23 = f32(app, kPlaceAB);
    const Float t24 = fp::add(t16, t19);
    const Float t25 = fp::add(t17, t22);
    const Float t26 = f32(app, kPlaceAB + 4);
    const Float t27 = fp::sub(t21, t23);
    const Float t28 = f32(app, kPlaceAB + 8);
    putFloat(app, kCorner0, float(t27));
    const Float t29 = fp::sub(t24, t26);
    const Float t30 = fp::sub(t25, t28);
    putFloat(app, kCorner1, float(t29));
    putFloat(app, kCorner2, float(t30));
    if (t30 > f32(app, other + 0x11c))
        return false;
    const Float t31 = f32(app, other + 0x11c);
    const Float t32 = -t31;
    if (t32 > f32(app, kCorner2))
        return false;
    const Float t33 = f32(app, kCorner0);
    if (t33 > f32(app, other + 0x114))
        return false;
    const Float t34 = f32(app, other + 0x114);
    const Float t35 = -t34;
    if (t35 > f32(app, kCorner0))
        return false;
    const Float t36 = f32(app, kCorner1);
    if (t36 > f32(app, other + 0x118))
        return false;
    const Float t37 = f32(app, other + 0x118);
    const Float t38 = -t37;
    if (t38 > f32(app, kCorner1))
        return false;
    const Float t39 = f32(app, box + 0xc0);
    const Float t40 = fp::mul(t39, f32(app, box + 0x114));
    const Float t41 = f32(app, box + 0xc4);
    const Float t42 = fp::mul(t41, f32(app, box + 0x114));
    const Float t43 = f32(app, box + 0xc8);
    const Float t44 = fp::mul(t43, f32(app, box + 0x114));
    const Float t45 = Float(first);
    const Float t46 = fp::mul(t40, t45);
    const Float t47 = fp::mul(t42, t45);
    const Float t48 = fp::add(t46, f32(app, box + 0x98));
    const Float t49 = fp::mul(t45, t44);
    const Float t50 = f32(app, box + 0xcc);
    const Float t51 = fp::mul(t50, f32(app, box + 0x118));
    const Float t52 = fp::add(t47, f32(app, box + 0x9c));
    const Float t53 = fp::add(t49, f32(app, box + 0xa0));
    const Float t54 = f32(app, box + 0xd0);
    const Float t55 = fp::mul(t54, f32(app, box + 0x118));
    const Float t56 = f32(app, box + 0xd4);
    const Float t57 = fp::mul(t56, f32(app, box + 0x118));
    const Float t58 = Float(second);
    const Float t59 = fp::mul(t51, t58);
    const Float t60 = fp::mul(t55, t58);
    const Float t61 = fp::add(t48, t59);
    const Float t62 = fp::mul(t57, t58);
    const Float t63 = f32(app, box + 0xd8);
    const Float t64 = fp::mul(t63, f32(app, box + 0x11c));
    const Float t65 = fp::add(t52, t60);
    const Float t66 = fp::add(t53, t62);
    const Float t67 = f32(app, box + 0xdc);
    const Float t68 = fp::mul(t67, f32(app, box + 0x11c));
    const Float t69 = f32(app, box + 0xe0);
    const Float t70 = fp::mul(t69, f32(app, box + 0x11c));
    const Float t71 = Float(third);
    const Float t72 = fp::mul(t64, t71);
    const Float t73 = fp::mul(t68, t71);
    const Float t74 = fp::mul(t71, t70);
    const Float t75 = fp::add(t61, t72);
    const Float t76 = fp::add(t65, t73);
    const Float t77 = fp::add(t74, t66);
    putFloat(app, kContactOther + 4, float(t76));
    putFloat(app, kContactOther + 8, float(t77));
    putFloat(app, kContactOther, float(t75));
    return true;
}

/* 0x42e720: the car's spin (+0xe4, +0xe8, +0xec) held within plus and
 * minus 1.8 ([0x5537b0]) about each axis, the next component's loads
 * interleaved with the last's store as the code has them. */
constexpr u32 kCarSpin = 0xe4;

/* The spin's component at `field` held to minus and plus the most: the
 * least (minus the most, stored as a float) when under it or a NaN, the
 * most when over it, else itself -- the x87's compares' answers, a NaN most
 * keeping the component. */
u32 heldComponent(App* app, u32 field)
{
    const float least = float(-f32(app, kMostSpin));
    const Float value = f32(app, field);
    if (!(value >= Float(least)))
        return floatBits(least);
    return value > f32(app, kMostSpin) ? at(app, kMostSpin) : at(app, field);
}

/* Each component held; the last's bits. */
u32 holdSpin(App* app, u32 car)
{
    u32 held = 0;
    for (u32 k = 0; k < 3; ++k)
    {
        held = heldComponent(app, car + kCarSpin + k * 4);
        put(app, car + kCarSpin + k * 4, held);
    }
    return held;
}

/* 0x42e820: an impulse on the car at a point, as the 7 words on the
 * stack have it (ret 0x1c): the direction at [esp+4] (normalized, 0x4e06a0;
 * scaled by 0.75 when longer than five times the car's +0xb0), the point at
 * [esp+0x10] from the car's middle, the impulse's strength at [esp+0x1c].
 * Its push along the direction (against the point's speed (0x4972f0), the
 * car's +0xb4) added to the car's velocity (+0xa4) when it pushes; its turn
 * about the direction across the point (0x4e0160) added to the spin (+0xe4)
 * -- by the car's +0x120 -- when the point is off the middle; the spin held
 * (clampSpin).  What it pushed and turned by, summed, onto the x87's
 * stack. */
constexpr u32 kCarVelocity = 0xa4, kCarSize = 0xb0, kCarPush = 0xb4, kCarTurning = 0x120;

/* What the impulse pushed and turned by, summed, and the spin's last
 * component as held. */
struct Impulse
{
    Float sum;
    u32 lastSpin;
};

/* The impulse of the 7 words (floats' bits) at `words`, where the caller holds them, on the car:
 * the direction (normalized, perhaps scaled, in place), the point, the strength; its lever, the
 * push's direction and the turn's axis in locals. */
Impulse impulse(App* app, u32 car, float* words)
{
    float* const direction = words;
    const float* const point = words + 3;
    const float* const strength = words + 6;
    float lever[3], along[3], axis[3];
    const Float length = normalize(direction);
    // fcompp: five times the size under the length (or unordered): scaled.
    if (!(fp::mul(f32(app, car + kCarSize), nfs::Extended(kFiveTimes)) >= length))
        scaleVectors(direction, at(app, kImpulseScale), direction);
    std::memcpy(lever, point, sizeof lever);
    const float leverLength = float(vectorLength(lever));
    const Float across = dot(direction, lever);
    float pushed = float(fp::mul(fp::mul(-across, Float(*strength)), f32(app, car + kCarPush)));
    // fcomp of 0 with it: over 0 (or a NaN), the push added to the velocity.
    if (!(0.0 >= Float(pushed)))
    {
        std::memcpy(along, direction, sizeof along);
        vectorLength(along);
        const float first = float(fp::mul(Float(along[0]), Float(pushed)));
        const float second = float(fp::mul(Float(along[1]), Float(pushed)));
        const float third = float(fp::mul(Float(pushed), Float(along[2])));
        const Float x = fp::add(f32(app, car + kCarVelocity), Float(first));
        const Float y = fp::add(f32(app, car + kCarVelocity + 4), Float(second));
        const Float z = fp::add(f32(app, car + kCarVelocity + 8), Float(third));
        putFloat(app, car + kCarVelocity, float(x));
        putFloat(app, car + kCarVelocity + 4, float(y));
        putFloat(app, car + kCarVelocity + 8, float(z));
    }
    else
        pushed = 0.0f;
    float turned = 0.0f;
    // The lever's length as bits: anything but a zero (a NaN too) turns.
    if ((floatBits(leverLength) & 0x7fffffff) != 0)
    {
        cross(lever, direction, axis);
        const Float size = normalize(axis);
        const Float inverse = fp::div(Float(1.0), f32(app, car + kCarTurning));
        const Float sized = fp::mul(size, f32(app, car + kCarPush));
        const Float strong = fp::mul(inverse, Float(*strength));
        turned = float(fp::mul(sized, Float(*strength)));
        const float factor = float(fp::mul(fp::mul(strong, nfs::Extended(kOneTurn)), f32(app, car + kCarPush)));
        scaleVectors(axis, floatBits(factor), axis);
        for (u32 k = 0; k < 0xc; k += 4)
            putFloat(app, car + kCarSpin + k, float(fp::add(f32(app, car + kCarSpin + k), Float(axis[k / 4]))));
    }
    const u32 held = holdSpin(app, car);
    return Impulse{fp::add(Float(pushed), Float(turned)), held};
}

/* 0x42e9c0: the car bounced off a wall of the normal with the strength
 * [esp+4] (ret 4): its velocity (+0xa4), spin (+0xe4) and the normal taken
 * into the car's frame (its axes +0xc0 transposed); the velocity's part along
 * the normal taken off, the rest damped -- each component of 22 or more by
 * 0.958, the last by 0.975 when the car's up axis (+0xcc) is more than 0.9
 * along the normal -- and the part along the normal put back; both back into
 * the world. */
constexpr u32 kCarUp = 0xcc;

/* The vector at `vector` read as the code's product reads it, then the product (transformPoint) of
 * the matrix into `out`; each where the caller holds it (the arena's through vertices::vec::floats). */
void transformFrom(const float* matrix, const float* vector, float* out)
{
    const float read[3] = {vector[0], vector[1], vector[2]};
    transformPoint(matrix, read, out);
}

/* dot (0x4e01f0, vertices::dotProduct's work) with the second vector where the caller holds it. */
Float dotWith(App* app, u32 a, const float* b)
{
    return Float(vertices::vec::dot(vertices::vec::floats(app, a), b));
}

/* The part of `vector` along the unit vector `along` (`dot` times it) stored to `part` and taken
 * off the vector, in the code's order. */
void takePart(const float* along, Float dot, float* vector, float* part)
{
    const Float scaled[3] = {fp::mul(Float(along[0]), dot), fp::mul(Float(along[1]), dot),
                             fp::mul(dot, Float(along[2]))};
    const Float kept[3] = {Float(vector[0]), Float(vector[1]), Float(vector[2])};
    for (u32 k = 0; k < 3; ++k)
        part[k] = float(scaled[k]);
    Float rest[3];
    for (u32 k = 0; k < 3; ++k)
        rest[k] = fp::sub(kept[k], Float(part[k]));
    for (u32 k = 0; k < 3; ++k)
        vector[k] = float(rest[k]);
}

/* `part` added back to `vector`. */
void addPart(float* vector, const float* part)
{
    const Float kept[3] = {Float(vector[0]), Float(vector[1]), Float(vector[2])};
    Float sum[3];
    for (u32 k = 0; k < 3; ++k)
        sum[k] = fp::add(kept[k], Float(part[k]));
    for (u32 k = 0; k < 3; ++k)
        vector[k] = float(sum[k]);
}

/* The component damped by `damping` when its size (negated when under 0, a NaN kept, as the code's
 * compare has it) is over the speed a wall damps. */
void damp(App* app, float& component, const Float& damping)
{
    const float value = component;
    const float size = 0.0 > Float(value) ? float(-Float(value)) : value;
    if (Float(size) > f32(app, kFastAlong))
        component = float(fp::mul(Float(component), damping));
}

namespace host
{
// bounce on host pointers, for hit's (this file's).
void bounce(App* app, u32 car, const float* normal);
}  // namespace host

void bounce(App* app, u32 car, u32 normal)
{
    host::bounce(app, car, vertices::vec::floats(app, normal));
}

/* bounce with the wall's normal where the caller holds it; the vectors it works in its locals. */
void host::bounce(App* app, u32 car, const float* normal)
{
    float axes[9], across[3], velocity[3], spin[3], part[3];
    float* const carAxes = vertices::vec::floats(app, car + kCarAxes);
    vertices::vec::transpose(carAxes, axes);
    transformFrom(axes, vertices::vec::floats(app, car + kCarVelocity), velocity);
    transformFrom(axes, vertices::vec::floats(app, car + kCarSpin), spin);
    transformFrom(axes, normal, across);
    const Float into = dot(velocity, across);
    takePart(across, into, velocity, part);
    const Float up = dotWith(app, car + kCarUp, normal);
    // fcomp: the up axis over 0.9 along the normal (a NaN not).
    const bool upright = up > nfs::Extended(kNinetenths);
    damp(app, velocity[0], f32(app, kWallDamping));
    damp(app, velocity[1], f32(app, kWallDamping));
    damp(app, velocity[2], upright ? nfs::Extended(kSlowZ) : f32(app, kWallDamping));
    addPart(velocity, part);
    const Float turning = dot(spin, across);
    takePart(across, turning, spin, part);
    scaleVectors(part, at(app, kWallDamping), part);
    addPart(spin, part);
    transformFrom(carAxes, velocity, vertices::vec::floats(app, car + kCarVelocity));
    transformFrom(carAxes, spin, vertices::vec::floats(app, car + kCarSpin));
}

/* 0x42ee10: the car hitting a wall at `point`, its normal `normal`,
 * the wall's point `wall`: the car pushed out along the normal if the point is
 * behind the wall; the point's speed (the car's velocity +0xa4 and its spin
 * +0xe4, a turn's 2 pi, across the point from the car's place) along the
 * normal; if it goes into the wall, an impulse against it (applyImpulse)
 * -- kept at +0x168 -- and, if there was one, the hit noted (+0x16c 0,
 * +0x170 +0x18c's with 0x30000, the point at +0x178) and the car bounced
 * (bounceOffWall).  1, or 0 when it was moving away. */
constexpr u32 kCarPlace = 0x98, kCarImpact = 0x168, kCarHitBy = 0x16c, kCarHitKind = 0x170, kCarHitAt = 0x178;
constexpr u32 kCarHitFlags = 0x18c, kTurnBits = 0x40c90fd9, kOneBits = 0x3f800000;  // 2 pi, 1

/* The vector at `b` taken from `a` (0x4e0000, vertices::offsetVectorList's work), into `out`; `a` and
 * `out` the caller's. */
void subtractFrom(App* app, const float* a, u32 b, float* out)
{
    vertices::vec::offset<false>(1, a, vertices::vec::floats(app, b), out);
}

/* The point's speed in the car: its velocity, and its spin (a turn's 2 pi) across the point from
 * its place (`lever`, the point less the place); the lever, the spin and the speed the caller's. */
void spinSpeedOf(App* app, u32 car, const float* lever, float* spin, float* speed)
{
    scaleVectors(vertices::vec::floats(app, car + kCarSpin), kTurnBits, spin);
    cross(spin, lever, speed);
    addVectors(speed, vertices::vec::floats(app, car + kCarVelocity), speed);
}

/* The point's lever and speed in the car (spinSpeedOf); the point, the lever, the spin and the
 * speed the caller's. */
void pointSpeedOf(App* app, u32 car, const float* point, float* lever, float* spin, float* speed)
{
    subtractFrom(app, point, car + kCarPlace, lever);
    spinSpeedOf(app, car, lever, spin, speed);
}

/* A float the caller holds, as mov dword moves it. */
u32 wordOf(const float* at)
{
    u32 bits;
    std::memcpy(&bits, at, sizeof bits);
    return bits;
}

bool hit(App* app, u32 car, u32 point, u32 normal, u32 wall)
{
    return host::hit(app, car, vertices::vec::floats(app, point), vertices::vec::floats(app, normal),
                     vertices::vec::floats(app, wall));
}

/* hit with the point, the normal and the wall's point where the caller holds them; its locals and
 * the impulse's words C++'s (the bounce keeps its frame in the arena). */
bool host::hit(App* app, u32 car, const float* point, const float* normal,
                              const float* wall)
{
    float into[3], lever[3], spin[3], speed[3], push[3];
    for (u32 k = 0; k < 3; ++k)
        into[k] = float(fp::sub(Float(point[k]), Float(wall[k])));
    const float depth = float(dot(into, normal));
    // fcomp of 0 with it: behind the wall (under 0, a NaN not), pushed out.
    if (0.0 > Float(depth))
    {
        scaleVectors(normal, floatBits(float(-Float(depth))), into);
        for (u32 k = 0; k < 0xc; k += 4)
            putFloat(app, car + kCarPlace + k, float(fp::add(f32(app, car + kCarPlace + k), Float(into[k / 4]))));
    }
    pointSpeedOf(app, car, point, lever, spin, speed);
    for (u32 k = 0; k < 3; ++k)
        push[k] = float(fp::mul(Float(speed[k]), f32(app, car + kCarSize)));
    const float along = float(dot(push, normal));
    // fcomp of 0 with it: moving away (not under 0, or a NaN), no impulse.
    if (!(0.0 > Float(along)))
        return false;
    scaleVectors(normal, floatBits(float(-Float(along))), push);
    // The impulse's 7 words as the code pushes them (here a local): the push, the lever, 1.
    float words[7];
    std::memcpy(words, push, sizeof push);
    std::memcpy(words + 3, lever, sizeof lever);
    const u32 one = kOneBits;
    std::memcpy(words + 6, &one, sizeof one);
    const Impulse done = impulse(app, car, words);
    putFloat(app, car + kCarImpact, float(done.sum));
    // fcompp of 0 with it: a hit unless it is 0 (or a NaN).
    if (done.sum < 0.0 || done.sum > 0.0)
    {
        put(app, car + kCarHitBy, 0);
        const u32 kind = at(app, car + kCarHitFlags) | 0x30000;
        put(app, car + kCarHitKind, kind);
        for (u32 k = 0; k < 0xc; k += 4)
            put(app, car + kCarHitAt + k, wordOf(point + k / 4));
        // The code pushes the impact for the bounce, which does not read it.
        bounce(app, car, normal);
    }
    return true;
}

/* 0x42efe0: the car's box against a wall of the normal through the
 * point, within the distance [esp+4] (ret 4): its 8 corners -- 4 of its
 * bottom when it is on the ground (+0x164 0) -- taken into the world
 * (0x4e0430, by its axes +0xc0 and place +0x98), the one furthest into the
 * wall found; if it is nearer than the distance, the car hits the wall there
 * (hitWall).  The spin held (clampSpin).  What hitWall gave, or 0. */
// +0x164: the car's hard hits (carsCollide counts them); while it has any, its box is tried
// at 8 corners, else at its bottom's 4.
constexpr u32 kCarHardHits = 0x164, kCarHalfSizes = 0x114;

/* The box's corners the code tries, into `corners` (3 floats each, set as words): 8 -- the box's
 * four and four more within it -- off the ground, the bottom's four on it; their count. */
u32 boxCorners(App* app, u32 car, float* corners)
{
    const auto size = [&](u32 k) { return f32(app, car + kCarHalfSizes + k * 4); };
    const auto bits = [&](u32 k) { return at(app, car + kCarHalfSizes + k * 4); };
    const auto neg = [&](u32 k) { return floatBits(float(-size(k))); };
    const auto set = [&](u32 corner, u32 x, u32 y, u32 z) {
        const u32 words[3] = {x, y, z};
        std::memcpy(corners + corner * 3, words, sizeof words);
    };
    if (half(app, car + kCarHardHits) == 0)
    {
        set(0, neg(0), 0, bits(2));
        set(1, bits(0), 0, bits(2));
        set(2, bits(0), 0, neg(2));
        set(3, neg(0), 0, neg(2));
        return 4;
    }
    set(0, neg(0), neg(1), bits(2));
    set(1, bits(0), neg(1), bits(2));
    set(2, bits(0), neg(1), neg(2));
    set(3, neg(0), neg(1), neg(2));
    const Float threeQuarters = nfs::Extended(kThreeQuarters), oneHalf = nfs::Extended(kHalf), fourFifths = f64(app, kFourFifths);
    const u32 x4 = floatBits(float(fp::mul(-size(0), threeQuarters)));
    const u32 y4 = floatBits(float(fp::mul(size(1), oneHalf)));
    const u32 z4 = floatBits(float(fp::mul(size(2), fourFifths)));
    set(4, x4, y4, z4);
    const u32 x5 = floatBits(float(fp::mul(threeQuarters, size(0))));
    const u32 y5 = floatBits(float(fp::mul(oneHalf, size(1))));
    const u32 z5 = floatBits(float(fp::mul(size(2), fourFifths)));
    set(5, x5, y5, z5);
    set(6, bits(0), bits(1), floatBits(float(fp::mul(-size(2), fourFifths))));
    set(7, neg(0), bits(1), floatBits(float(fp::mul(fourFifths, -size(2)))));
    return 8;
}

u32 boxHits(App* app, u32 car, u32 normal, u32 point, u32 reach)
{
    return host::boxHits(app, car, vertices::vec::floats(app, normal), vertices::vec::floats(app, point),
                         vertices::vec::floats(app, reach));
}

/* boxHits with the wall's normal and point, and the reach's float, where the caller holds them; the
 * corners and the nearest of them its locals. */
u32 host::boxHits(App* app, u32 car, const float* normal, const float* point,
                                 const float* reach)
{
    float corners[8 * 3], nearest[3] = {}, apart[3];
    const u32 count = boxCorners(app, car, corners);
    vertices::vec::transform(i32(count), corners, vertices::vec::floats(app, car + kCarAxes),
                             vertices::vec::floats(app, car + kCarPlace), corners);
    float best = *reach;
    for (u32 i = 0; i < count; ++i)
    {
        const float* const corner = corners + i * 3;
        for (u32 k = 0; k < 3; ++k)
            apart[k] = float(fp::sub(Float(corner[k]), Float(point[k])));
        const Float distance = dot(apart, normal);
        // fcomp with the best: under it (or a NaN), the nearest so far.
        if (!(distance >= Float(best)))
        {
            best = float(distance);
            std::memcpy(nearest, corner, sizeof nearest);
        }
    }
    u32 result = 0;
    // fcomp with the reach: under it (or a NaN), the car hits the wall there.
    if (!(Float(best) >= Float(*reach)))
    {
        const bool hitIt = hit(app, car, nearest, normal, point);
        result = hitIt ? 1 : 0;
    }
    holdSpin(app, car);
    return result;
}

/* 0x42f280: the cars `a` and `b` in collision at the point: each one's
 * point's speed (its velocity, and its spin -- a turn's 2 pi -- across the
 * point from its place); the two cars' masses (+0xb0) and the speeds against
 * each other; where they close, an impulse on each against the other
 * (applyImpulse, kept at +0x168) and, if there was one, the hit noted
 * (+0x170 0x50005, +0x16c the other car, the point at +0x178) and, if it
 * was more than 5, +0x164 counted up. */
constexpr u32 kHitByCar = 0x50005;

/* The impulse of the 7 words `words` (the caller's) on `car` -- kept at +0x168 -- and, if there was
 * one, its hit by `other` at `point` noted and, past 5, the car's hard hits (+0x164) counted. */
void impulseFrom(App* app, u32 car, u32 other, u32 point, float* words)
{
    const Impulse done = impulse(app, car, words);
    putFloat(app, car + kCarImpact, float(done.sum));
    // fcompp of 0 with it: none (or a NaN), no hit.
    if (compare(0.0, done.sum).equal)
        return;
    put(app, car + kCarHitKind, kHitByCar);
    put(app, car + kCarHitBy, other);
    for (u32 k = 0; k < 0xc; k += 4)
        put(app, car + kCarHitAt + k, at(app, point + k));
    // fcomp with 5: over it (a NaN not), a hard hit.
    const Status s = compare(f32(app, car + kCarImpact), nfs::Extended(kFive));
    if (s.below || s.equal)
        return;
    putHalf(app, car + kCarHardHits, u16(half(app, car + kCarHardHits) + 1));
}

/* The impulse's 7 words as the code pushes them, to `words`: the direction, the lever, the
 * strength's bits. */
void pushImpulse(float* words, const float* direction, const float* lever, u32 strengthBits)
{
    std::memcpy(words + 6, &strengthBits, sizeof strengthBits);
    std::memcpy(words + 3, lever, 3 * sizeof(float));
    std::memcpy(words, direction, 3 * sizeof(float));
}

void respond(App* app, u32 a, u32 b, u32 point)
{
    // Its vectors: each car's lever and spin, the point's speed in it, the pushes on it, the line
    // between the cars; the masses' share.
    float leverA[3], leverB[3], spinA[3], spinB[3], speedA[3], speedB[3], pushA[3], pushB[3], apart[3];
    const float* const contact = vertices::vec::floats(app, point);
    subtractFrom(app, contact, a + kCarPlace, leverA);
    subtractFrom(app, contact, b + kCarPlace, leverB);
    spinSpeedOf(app, a, leverA, spinA, speedA);
    spinSpeedOf(app, b, leverB, spinB, speedB);
    // The speeds against each other weighed by the masses, the masses'
    // share, the line between the cars: in the code's order.
    const Float t1 = Float(speedA[0]);
    const Float t2 = f32(app, a + kCarSize);
    const Float t3 = fp::sub(t1, Float(speedB[0]));
    const Float t4 = fp::add(t2, f32(app, b + kCarSize));
    const Float t5 = fp::mul(t3, f32(app, a + kCarSize));
    const Float t6 = Float(speedA[1]);
    const Float t7 = fp::sub(t6, Float(speedB[1]));
    pushB[0] = float(t5);
    const Float t9 = fp::mul(t7, f32(app, a + kCarSize));
    const Float t10 = fp::div(Float(1.0), t4);
    const Float t11 = Float(speedA[2]);
    const Float t12 = fp::sub(t11, Float(speedB[2]));
    pushB[1] = float(t9);
    const Float t13 = fp::mul(t12, f32(app, a + kCarSize));
    const Float t14 = Float(speedB[0]);
    const Float t15 = fp::sub(t14, Float(speedA[0]));
    pushB[2] = float(t13);
    const Float t16 = fp::mul(t15, f32(app, b + kCarSize));
    const Float t17 = Float(speedB[1]);
    const Float t18 = fp::sub(t17, Float(speedA[1]));
    pushA[0] = float(t16);
    const Float t19 = fp::mul(t18, f32(app, b + kCarSize));
    const Float t20 = Float(speedB[2]);
    const Float t21 = fp::sub(t20, Float(speedA[2]));
    pushA[1] = float(t19);
    const Float t22 = fp::mul(t21, f32(app, b + kCarSize));
    pushA[2] = float(t22);
    const Float t23 = f32(app, b + kCarPlace);
    const Float t24 = fp::sub(t23, f32(app, a + kCarPlace));
    apart[0] = float(t24);
    const Float t25 = f32(app, b + kCarPlace + 4);
    const Float t26 = fp::sub(t25, f32(app, a + kCarPlace + 4));
    apart[1] = float(t26);
    const Float t27 = f32(app, b + kCarPlace + 8);
    const float share = float(t10);
    const Float t28 = fp::sub(t27, f32(app, a + kCarPlace + 8));
    apart[2] = float(t28);
    const Float closing = dot(apart, pushA);
    float words[7];
    // fcompp of 0 with it: under 0 (a NaN not), an impulse on the first car.
    const Status s = compare(0.0, closing);
    if (!s.below && !s.equal)
    {
        pushImpulse(words, pushA, leverA, floatBits(float(fp::mul(Float(share), f32(app, a + kCarSize)))));
        impulseFrom(app, a, b, point, words);
    }
    const Float opening = dot(apart, pushB);
    // fcompp of 0 with it: over 0 (or a NaN), one on the second.
    if (!compare(0.0, opening).below)
        return;
    pushImpulse(words, pushB, leverB, floatBits(float(fp::mul(Float(share), f32(app, b + kCarSize)))));
    impulseFrom(app, b, a, point, words);
}

/* The typed cores of the thunks above, for callers that call them as C++ (native_raceload.h). */
void raceSlotsCleared(App* app)
{
    clearSlots(app);
}

void raceCarsLoaded(App* app)
{
    loadCars(app);
}

void timeStepPicked(App* app)
{
    pickTimeStep(app);
}

void carTasksAdded(App* app)
{
    addTasks(app);
}

void carTasksRemoved(App* app)
{
    removeTasks(app);
}

void lapsCounted(App* app, u32 car)
{
    countLap(app, car);
}

void raceCarsUpdated(App* app)
{
    updateCars(app);
}

void messagesOpened(App* app)
{
    openAllMessages(app);
}

void messagesCleared(App* app)
{
    clearAllMessages(app);
}

void typedMessageSent(App* app, const char* text)
{
    sendTyped(app, text);
}

void messageLinesShown(App* app)
{
    showLines(app);
}

void raceControlsWoken(App* app)
{
    wakeControls(app);
}

void controlsTickStarted(App* app)
{
    startTick(app);
}

}  // namespace raceload
}  // namespace nfs3hp
