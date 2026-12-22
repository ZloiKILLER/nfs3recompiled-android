#include "native_frontend_racetick.h"
#include "native_ai_race.h"
#include "native_aidrive.h"
#include "native_aiplan.h"
#include "native_collide.h"
#include "native_controls_race.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simroad.h"
#include "native_physics.h"
#include "native_pursuit.h"
#include "native_raceload.h"
#include "native_racestart.h"
#include <SDL3/SDL.h>
#include "native_trackdata.h"
#include "native_game.h"
#include "native_carstate.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_hudrecords.h"
#include "port_conv.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_load_saves.h"
#include "native_vertices.h"
#include "port_snd_stream_calls.h"
#include "port_sound_calls.h"
#include "port_sound_effects.h"
#include "native_render.h"
#include <nfs3hp.h>
#include <game_float.h>
#include <lib/app.h>
#include <cstdint>
#include <optional>
#include "native_arena.h"

#include "race_float.h"

/* The last of the game's own logic, decompiled:
 *
 *   a frame        0x4c48d0: a tick of the race: the countdown's four steps, the task
 *                  lists, the standings (0x4be3a0 runs a list, 0x4be240 frees a block);
 *   the queues     0x4c7b50: the controls' queues emptied under their lock;
 *   places         0x4c8550 and 0x4c8470: the named place a node of the track is in, or
 *                  the one nearest it, for the dispatcher's speech;
 *   a lane         0x4c9a80: how far across the road a lane is at a node;
 *   an angle       0x4eac60: sine and cosine of a 10-bit angle, by the quarter table;
 *   the weather    0x4dcdf0: the rain's or the snow's set-up; 0x4dece0: its pass over a
 *                  view; under it how much falls at a node (0x4dd3d0) and at this time of
 *                  the race (0x4dd330), how it follows a new camera (0x4dd230)
 *                  and a change of view (0x4dd510), its drops moved and put back around
 *                  the view (0x4dd5e0), how heavy it is seen to be (0x4dd4c0).
 *
 * The weather's take the race's random numbers, so every sum is the x87's in the
 * original's order: each fp:: call is an instruction's, its operands in the order the
 * game's code has them, a value that went through a float in memory goes through a
 * float here.  All the game's state stays in arena memory.  What is handed to the game
 * by address lives in the frame, where the game's function had it, while the callee takes
 * it at an address of the game's memory.
 *
 * Each function a typed core in frontend::racetick (native_frontend_racetick.h).  A core of this file calls
 * another as C++, and the typed cores of other files too; a task's
 * function, which the game's data holds, through a switch over the ones it can be. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

namespace
{

using fe::Arena;
using Float = nfs::Extended;
using nfs::u16;
using nfs::u32;
using nfs::s32;
using App = nfs::App;

// ---------------------------------------------------------------------------
// The x87 as these functions read it
// ---------------------------------------------------------------------------

/* What a jump after fcom; fnstsw ax; sahf sees of fp::compare's word. */
bool jumpsAbove(u16 status) { return (status & 0x4100) == 0; }  // ja, not jbe; false unordered
bool jumpsBelow(u16 status) { return (status & 0x0100) != 0; }  // jb, not jae; true unordered

/* fld dword */
Float floatFrom(const Arena& arena, u32 address) { return Float(arena.floatAt(address)); }

/* Another thread's turn with the game, where the game's code offers it. */
void safepoint(nfs::App* app)
{
    app->safepoint();
}

// ---------------------------------------------------------------------------
// The game's functions called as C++, by their addresses
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// The race's data
// ---------------------------------------------------------------------------

constexpr u32 kClock = 0x7d3684;             // the race's ticks
constexpr u32 kCarNode = 0x1c;
constexpr u32 kViewPlayer = 0x04;            // a view's player
constexpr u32 kViewPosition = 0x08;          // its camera: three floats

// ---------------------------------------------------------------------------
// A frame of the race
// ---------------------------------------------------------------------------

constexpr u32 kRaceUnderWay = 0x7d3680;
constexpr u32 kCountdownStep = 0x552858;     // a byte: 1, 2, 3 and at the go 0
constexpr u32 kSelectedLook = 0x55b088;      // which look the setters work on
constexpr u32 kCountdownBank = 0x57116c;
constexpr u32 kCountdownText = 0x791b44;
constexpr u32 kEarlyTasks = 0x7d3690, kLateTasks = 0x7d368c;  // task lists
constexpr u32 kPaused = 0x7d36a0;            // the pause menu is up

constexpr u32 kTickGo = 0x200;               // the ticks at which each step of the countdown comes
constexpr u32 kTickOne = 0x1c0;
constexpr u32 kTickTwo = 0x180;
constexpr u32 kTickThree = 0x140;
constexpr std::uint32_t kColourGo = 0xff007f40u, kColourOne = 0xffcfcf00u, kColourTwo = 0xffcf7700u, kColourThree = 0xffcf0000u;
constexpr u32 kCountdownVolume = 0x7f, kCountdownPan = 0x40;

/* A step of the countdown come: its sound, its number, the text's colour.  0x4182b0
 * (port_sound_effects.cpp's) is handed 0 in ebx, which it takes for the pan: what the branches
 * before it have left there, all of them; and kCountdownPan pushed, which it takes for the pitch. */
void countdownStep(Arena& arena, u32 effect, std::uint8_t step, u32 colour)
{
    port::bankEffect(arena.app(), std::int32_t(arena.dword(kCountdownBank)),
                                           std::int32_t(effect), std::int32_t(kCountdownVolume), 0u,
                                           std::uint8_t(kCountdownPan));
    arena.setByte(kCountdownStep, step);
    arena.setDword(kSelectedLook, 3);
    frontend::hudrecords::setDirectional(arena.app(), colour, arena.dword(kCountdownText));
}

}  // namespace

/* 0x4c48d0: a tick of the race.  The lists of tasks, the race's end and the sound only
 * every second tick, on the even ones. */
void frontend::racetick::raceFrame(App* app)
{
    Arena arena(app);
    if (gameSettings(arena).replayMode == 0)
    {
        const u32 clock = arena.dword(kClock);
        if (s32(clock) >= s32(kTickGo))
            gameSettings(arena).lastTickRaced = clock;
    }
    if (arena.dword(kRaceUnderWay) == 0)
    {
        const s32 clock = s32(arena.dword(kClock));
        if (clock >= s32(kTickGo))
        {
            const std::uint8_t step = arena.byte(kCountdownStep);
            arena.setDword(kRaceUnderWay, 1);
            if (step != 0)
                countdownStep(arena, 3, 0, kColourGo);
        }
        else if (clock >= s32(kTickOne))
        {
            if (arena.byte(kCountdownStep) != 1)
                countdownStep(arena, 2, 1, kColourOne);
        }
        else if (clock >= s32(kTickTwo))
        {
            if (arena.byte(kCountdownStep) != 2)
                countdownStep(arena, 1, 2, kColourTwo);
        }
        else if (clock >= s32(kTickThree))
        {
            if (arena.byte(kCountdownStep) != 3)
                countdownStep(arena, 0, 3, kColourThree);
        }
    }
    collide::carListCleared(arena.app());
    if ((arena.byte(kClock) & 1) == 0)
    {
        port::stream::runDueTasks(app, u32(0));
        runTaskList(app, arena.dword(kEarlyTasks));
        if (arena.dword(kPaused) == 0)
        {
            frontend::raceloop::checkRaceEnd(app);
        }
    }
    runTaskList(app, arena.dword(kLateTasks));
    arena.setDword(kClock, arena.dword(kClock) + 1);
    frontend::raceloop::standingsUpdate(app);
    if ((arena.byte(kClock) & 1) == 0)
    {
        port::raceSoundTicked(app);
    }
}

namespace
{

// A list of tasks: its count, and from the start 16 bytes a task.
constexpr u32 kTaskListCount = 0x04;
constexpr u32 kTaskFunction = 0x0c, kTaskArgument = 0x10;
constexpr u32 kTaskShift = 4;

using frontend::simcameras::RaceTask;

/* A task's kind run on its argument.  The two lists runTaskList is run on (0x7d3690, 0x7d368c) get their
 * tasks only from simcameras::taskListAdd, which the port's code alone calls: the cars' loading step, the
 * cameras' and the HUD's steps (simcameras), the forces' frame (controls), and each car's handlers at
 * +0x5f8 to +0x61c (raceload's addTasks), which only raceload's setHandlers puts.  Those with a
 * typed core are called as C++.  pursuit's cores are handed 0 for the caller's edi (CallerEdi), no pursuit
 * thunk being under the race's tick. */
void taskRun(Arena& arena, RaceTask task, u32 argument)
{
    nfs::App* const app = arena.app();
    switch (task)
    {
    case RaceTask::CopDriverDone:
        airace::copDriverDone(app, argument);
        return;
    case RaceTask::CamerasStep:
        frontend::simopponents::camerasStep(app);
        return;
    case RaceTask::UpdateCarOf:
        racestart::updateCarOf(app, argument);
        return;
    case RaceTask::RaceCarsUpdated:
        raceload::raceCarsUpdated(app);
        return;
    case RaceTask::CopStepOf:
        pursuit::copStepOf(app, argument);
        return;
    case RaceTask::CopRestartOf:
        pursuit::copRestartOf(app, argument);
        return;
    case RaceTask::DriveTraffic:
        aiplan::driveTraffic(app, argument);
        return;
    case RaceTask::AiStepCar:
        aidrive::stepCar(app, argument);
        return;
    case RaceTask::FrameCollisions:
        collide::frameCollisions(app, argument);
        return;
    case RaceTask::PlayerControls:
        collide::controls(app, argument);
        return;
    case RaceTask::ForcesFrame:
        controls::forcesFrame(app);
        return;
    case RaceTask::CarTrackEnvironment:
        frontend::simopponents::carTrackEnvironment(app, argument);
        return;
    case RaceTask::SpinThirtySecond:
        frontend::simroad::spinThirtySecond(app, argument);
        return;
    case RaceTask::SpinSixtyFourth:
        frontend::simroad::spinSixtyFourth(app, argument);
        return;
    case RaceTask::PhysicsStepCar:
        physics::stepCar(app, argument);
        return;
    case RaceTask::LapTask:
        frontend::raceloop::carTask(app, argument);
        return;
    case RaceTask::RoadStep:
        port::conv::roadStep(app, argument);
        return;
    case RaceTask::MoveBySpeed:
        port::conv::moveBySpeed(app, argument);
        return;
    case RaceTask::MoveParticles:
        vertices::moveParticlesOf(app);
        return;
    case RaceTask::None:
        return;
    }
}

}  // namespace

/* 0x4be3a0: each task of the list that has a function called, with its argument; the
 * count is read again each time. */
void frontend::racetick::runTaskList(App* app, u32 list)
{
    Arena arena(app);
    for (u32 i = 0;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(arena.dword(list + kTaskListCount)))
            return;
        const u32 task = list + (i << kTaskShift);
        const u32 kind = arena.dword(task + kTaskFunction);
        if (kind != 0)
            taskRun(arena, frontend::simcameras::RaceTask(kind), arena.dword(task + kTaskArgument));
    }
}

namespace
{

// ---------------------------------------------------------------------------
// The controls' queues
// ---------------------------------------------------------------------------

constexpr u32 kQueueLock = 0x560114;

}  // namespace

/* 0x4c7b50: the four tables of the queues zeroed under their lock. */
nfs::u32 frontend::racetick::queuesClear(App* app)
{
    Arena arena(app);
    fe::enterLock(arena, arena.dword(kQueueLock));
    ea::clearBytes(arena.app(), 0x7dd070, 0xa0);
    ea::clearBytes(arena.app(), 0x7dd010, 0x60);
    ea::clearBytes(arena.app(), 0x7dd2a0, 0x8c);
    ea::clearBytes(arena.app(), 0x7dd110, 0x190);
    return fe::leaveLock(arena, arena.dword(kQueueLock));
}

namespace
{

// ---------------------------------------------------------------------------
// The track's named places
// ---------------------------------------------------------------------------

constexpr u32 kPlacesOfTrack = 0x560aa0;     // a list by track, or 0
// A place: from one node up to another, its phrase and its kind; the list ends with from -1.
constexpr u32 kPlaceFrom = 0x00, kPlaceTo = 0x04, kPlaceKind = 0x08, kPlacePhrase = 0x0c;
constexpr u32 kPlaceBytes = 0x10;
constexpr u32 kPlacesEnd = u32(-1);
// What is handed back: the phrase, how far off, the kind.
constexpr u32 kFoundPhrase = 0x00, kFoundDistance = 0x04, kFoundKind = 0x08;

u32 placesOfTrack(const Arena& arena)
{
    return arena.dword(kPlacesOfTrack + gameSettings(arena).track * 4);
}

}  // namespace

/* 0x4c8550: the place node `node` is in, to `out` (three words: phrase, distance, kind), and 0; -1 if none. */
nfs::u32 frontend::racetick::placeAtNode(App* app, u32 node, u32* out)
{
    Arena arena(app);
    u32 place = placesOfTrack(arena);
    if (place == 0)
        return u32(-1);
    for (;; place += kPlaceBytes)
    {
        safepoint(app);
        const s32 from = s32(arena.dword(place + kPlaceFrom));
        if (from <= s32(kPlacesEnd))
            return u32(-1);
        if (s32(node) >= from && s32(node) < s32(arena.dword(place + kPlaceTo)))
        {
            out[kFoundPhrase / 4] = arena.dword(place + kPlacePhrase);
            out[kFoundKind / 4] = arena.dword(place + kPlaceKind);
            return 0;
        }
    }
}

namespace
{

/* The place at `place` as the one nearest, the distance from its end. */
u32 foundPastEnd(Arena& arena, u32 place, u32 node, u32* out)
{
    out[kFoundPhrase / 4] = arena.dword(place + kPlacePhrase);
    out[kFoundDistance / 4] = node - arena.dword(place + kPlaceTo);
    out[kFoundKind / 4] = arena.dword(place + kPlaceKind);
    return 1;
}

}  // namespace

/* 0x4c8470: the place nearest node `node`, which is in none, to `out` (three words), and 1: the first
 * if it is before that, the nearer of the two it is between, the last if it is past
 * that; 0 if it is in one after all, or the track has none. */
nfs::u32 frontend::racetick::placeNearNode(App* app, u32 node, u32* out)
{
    Arena arena(app);
    u32 place = placesOfTrack(arena);
    if (place == 0)
        return 0;
    if (s32(node) < s32(arena.dword(place + kPlaceFrom)))
    {
        out[kFoundPhrase / 4] = arena.dword(place + kPlacePhrase);
        out[kFoundDistance / 4] = arena.dword(place + kPlaceFrom) - node;
        out[kFoundKind / 4] = arena.dword(place + kPlaceKind);
        return 1;
    }
    for (;; place += kPlaceBytes)
    {
        safepoint(app);
        if (arena.dword(place + kPlaceFrom) == kPlacesEnd)
            return 0;
        const u32 next = place + kPlaceBytes;
        const s32 nextFrom = s32(arena.dword(next + kPlaceFrom));
        if (nextFrom == s32(kPlacesEnd))
        {
            if (s32(node) > s32(arena.dword(place + kPlaceTo)))
                return foundPastEnd(arena, place, node, out);
            return 0;
        }
        const s32 to = s32(arena.dword(place + kPlaceTo));
        if (s32(node) > to && s32(node) < nextFrom)
        {
            const u32 toNext = arena.dword(next + kPlaceFrom) - node;
            const u32 sinceEnd = node - u32(to);
            if (s32(sinceEnd) < s32(toNext))
                return foundPastEnd(arena, place, node, out);
            out[kFoundPhrase / 4] = arena.dword(next + kPlacePhrase);
            out[kFoundDistance / 4] = arena.dword(next + kPlaceFrom) - node;
            out[kFoundKind / 4] = arena.dword(next + kPlaceKind);
            return 1;
        }
    }
}

namespace
{

// ---------------------------------------------------------------------------
// A lane
// ---------------------------------------------------------------------------

constexpr u32 kTrackNodes = 0x5dd948;        // the nodes: 36 bytes each
constexpr u32 kNodeBytes = 36;
constexpr u32 kNodeLanes = 0x13;             // a byte: the lanes each side, left in its top half
constexpr u32 kNodeLeftWidth = 0x17, kNodeRightWidth = 0x1b;  // bytes: a lane's width each side, in 1/2 of a unit
constexpr u32 kNodeLeftEdge = 0x1c, kNodeRightEdge = 0x20;    // 16.16: the road's edges
constexpr u32 kMiddleLane = 7;
constexpr u32 kEdgeMargin = 0x20000;         // 16.16: what stays between a lane and the edge

}  // namespace

/* 0x4c9a80: how far from the middle of the road, 16.16, lane `lane` is at node `node`:
 * by its number and the width of a lane on that side, its edge's lane a little off the
 * edge, the others on their middles, the whole within the road.  The original then
 * writes the nodes' pointer back as it read it: no change. */
nfs::u32 frontend::racetick::laneOffset(App* app, u32 node, u32 lane)
{
    Arena arena(app);
    const u32 nodes = arena.dword(kTrackNodes);
    const u32 record = nodes + node * kNodeBytes;
    const u32 lanes = arena.byte(record + kNodeLanes);
    const bool atEdge = lane == 6 - ((lanes >> 4) & 0xf) || lane == (lanes & 0xf) + 7;
    const bool left = s32(lane) < s32(kMiddleLane);
    const u32 width = u32(arena.byte(record + (left ? kNodeLeftWidth : kNodeRightWidth))) << 15;
    const u32 lanesOut = left ? 0 - (kMiddleLane - lane - 1) : lane - kMiddleLane;
    u32 offset;
    if (atEdge)
        offset = lanesOut * width + (left ? 0 - kEdgeMargin : kEdgeMargin);
    else
        offset = lanesOut * width + (left ? 0 - (width >> 1) : width >> 1);

    const u32 most = arena.dword(record + kNodeRightEdge) - kEdgeMargin;
    if (s32(offset) > s32(most))
        offset = most;
    const u32 least = 0 - arena.dword(record + kNodeLeftEdge) + kEdgeMargin;
    if (s32(offset) < s32(least))
        offset = least;
    return offset;
}

namespace
{

// ---------------------------------------------------------------------------
// An angle
// ---------------------------------------------------------------------------

constexpr u32 kQuarterSine = 0x5672ac;       // 257 of them, 0 to a quarter turn

}  // namespace

/* 0x4eac60: the sine of a 10-bit angle to edx's address and its cosine to ebx's, by the
 * quarter it is in.  The original writes a value and then its negative over it; eax and
 * edx are left as it leaves them, the table's values before they are turned. */
nfs::u32 frontend::racetick::host::angleParts(App* app, u32 angle, u32* sineOut, u32* cosineOut)
{
    const auto quarterSine = [&](u32 at) { return app->getMemory<u32>(kQuarterSine + at * 4); };
    const u32 quarter = (u32(s32(angle) >> 8)) & 3;
    const u32 at = angle & 0xff;
    const u32 rest = 0x100 - at;
    u32 cosine;
    switch (quarter)
    {
    case 0:
        *sineOut = quarterSine(at);
        cosine = quarterSine(rest);
        *cosineOut = cosine;
        break;
    case 1:
        *sineOut = quarterSine(rest);
        cosine = quarterSine(at);
        *cosineOut = 0 - cosine;
        break;
    case 2:
        *sineOut = 0 - quarterSine(at);
        cosine = quarterSine(rest);
        *cosineOut = 0 - cosine;
        break;
    default:
        *sineOut = 0 - quarterSine(rest);
        cosine = quarterSine(at);
        *cosineOut = cosine;
        break;
    }
    return cosine;
}

namespace
{

// ---------------------------------------------------------------------------
// The weather
// ---------------------------------------------------------------------------

constexpr u32 kWeatherChoice = 0x8ca1e8;     // a byte, the track's: by 3, the kind
constexpr u32 kWeatherFirstNodeIn = 0x8ca1ea, kWeatherLastNodeIn = 0x8ca1ec, kWeatherFadeNodesIn = 0x8ca1ee;  // int16
constexpr u32 kFadeInFrom = 0x8ca1f0, kFadeInTo = 0x8ca1f4, kFadeOutFrom = 0x8ca1f8, kFadeOutTo = 0x8ca1fc;   // ticks

constexpr u32 kWeather = 0x8ca22c;           // what is set up, 0x5c bytes
constexpr u32 kWeatherBytes = 0x5c;
constexpr u32 kWeatherKind = 0x8ca22c;       // 0 none, 1 rain, 2 snow
constexpr u32 kWeatherSize = 0x8ca230;       // float: a flake's size
constexpr u32 kWeatherCount = 0x8ca234;      // the drops there are, a player
constexpr u32 kWeatherGrey = 0x8ca238;
constexpr u32 kWeatherFirstNode = 0x8ca23c, kWeatherLastNode = 0x8ca23e, kWeatherFadeNodes = 0x8ca240;  // int16
constexpr u32 kWeatherNodeShift = 0x8ca244;
constexpr u32 kWeatherFadeStart = 0x8ca248;  // the tick its time began
constexpr u32 kWeatherReach = 0x8ca24c;      // how far from the view drops are drawn
constexpr u32 kWeatherOneOverReach = 0x8ca250;  // float
constexpr u32 kWeatherHeightInt = 0x8ca254, kWeatherDepthInt = 0x8ca258;  // above and below the view
constexpr u32 kWeatherHalfWidth = 0x8ca25c;  // float, the reach: how far either way a drop stays
constexpr u32 kWeatherLow = 0x8ca260, kWeatherHigh = 0x8ca264;  // floats: the box's bottom and top
constexpr u32 kWeatherSpan = 0x8ca268;       // float: its height
constexpr u32 kWeatherDrift = 0x8ca26c;      // three floats: what a drop moves by each step
constexpr u32 kWeatherDriftY = 0x8ca270, kWeatherDriftZ = 0x8ca274;
constexpr u32 kWeatherSplashes = 0x8ca278;   // how many a player
constexpr u32 kSplashFullLife = 0x8ca27c, kSplashScale = 0x8ca280, kSplashGrey = 0x8ca284;
constexpr u32 kWeatherLastView = 0x8ca2b4;   // by player: what 0x4dd510 last found

// A kind, 52 bytes in the table at 0x564290.
constexpr u32 kKinds = 0x564290;
constexpr u32 kKindBytes = 52;
constexpr u32 kKindFall = 0x00;              // 16.16, ten times: how fast down
constexpr u32 kKindSize = 0x04;
constexpr u32 kKindDensity = 0x08;           // per cent of all the drops
constexpr u32 kKindReach = 0x0c;
constexpr u32 kKindHeight = 0x10, kKindDepth = 0x14;
constexpr u32 kKindAngle = 0x18;             // degrees: the wind's way
constexpr u32 kKindSpeed = 0x1c;             // tenths: the wind's speed
constexpr u32 kKindGrey = 0x20, kKindSplashLife = 0x24, kKindSplashScale = 0x28, kKindSplashGrey = 0x2c;
constexpr u32 kKindSplashes = 0x30;          // per cent of them all

constexpr u32 kAllDrops = 800, kAllSplashes = 20;
constexpr u32 kAPlayersDrops = 0x2580;       // 800 of 12 bytes
constexpr u32 kDropBytes = 12;

// A drop's state, a player's after the other's.
constexpr u32 kDrops = 0x8c0be8;
constexpr u32 kDropsBytes = 0x4b00;
constexpr u32 kDropOld = 0x00;               // two floats: where it was seen
constexpr u32 kDropOldY = 0x04;
constexpr u32 kDropFacing = 0x08;            // a byte: the car's way when it was put back
constexpr u32 kDropSeen = 0x09;              // a byte: it has a place it was seen at
constexpr u32 kNoPlace = 0xbf800000u;        // -1.0
// Its place.
constexpr u32 kDropPlaces = 0x8c56e8;

// The splashes: 20 bytes each, 400 a player, how long each has left at +8.
constexpr u32 kSplashes = 0x8c08c0;
constexpr u32 kSplashesBytes = 0x320;
constexpr u32 kSplashLives = 0x8c08c8;
constexpr u32 kSplashBytes = 20;
constexpr u32 kAPlayersSplashes = 400;

constexpr u32 kSharesSeen = 0x564288;        // by player: how many of the drops were seen, per cent
constexpr u32 kLastStep = 0x8c0be0;          // by player: the tick its drops last moved
constexpr u32 kCameraChanged = 0x552ff4;     // by player: its camera has just changed
constexpr u32 kPlayerOut = 0x79c4a0;         // by player
constexpr u32 kCameraOverride = 0x5e10b8, kCamera = 0x5e10b0;  // by player: a camera's record, its mode first

constexpr double kFixedToFloat = 1.52587890625e-05;  // [0x5497b4]; 1 / 65536
constexpr double kFixedToFloatB = 1.52587890625e-05;  // [0x5497c4]; the same
constexpr u32 kTwoAtStart = 0x5497bc, kTwoAtReturn = 0x5497cc;  // 2 each
constexpr float kTwoAtCut = 2.0f;  // [0x5497c0]
constexpr u32 kNodeCount = 0x5dd940;

/* What 0x4eb230 leaves on the x87. */
Float randomFraction(Arena& arena)
{
    return ea::randomFractionOf(arena.app());
}

/* From minus the half width to plus it, a random fraction of it: `two` the 2 of the
 * game's own at that place. */
float randomAcross(Arena& arena, u32 two)
{
    const Float scaled = fp::mul(randomFraction(arena), floatFrom(arena, kWeatherHalfWidth));
    return float(fp::sub(fp::mul(scaled, floatFrom(arena, two)), floatFrom(arena, kWeatherHalfWidth)));
}

/* From the box's bottom to its top. */
float randomHeight(Arena& arena)
{
    return float(fp::add(fp::mul(randomFraction(arena), floatFrom(arena, kWeatherSpan)), floatFrom(arena, kWeatherLow)));
}

/* A fixed-point value turned by `times` and back, cut towards zero as the original's
 * shift and sbb cut it. */
u32 byShareOf65536(u32 value, u32 times)
{
    return u32(s32(value * times) / 65536);
}

}  // namespace

/* 0x4dcdf0: the weather set up as a race loads: the kind by the track's byte, what that
 * kind says, the drops scattered in their box, for each player a place and a place it
 * was last seen.  its result is what the last loop left, or the byte by 3 if none falls. */
nfs::u32 frontend::racetick::weatherStart(App* app)
{
    Arena arena(app);
    ea::clearBytes(arena.app(), kWeather, kWeatherBytes);
    ea::clearBytes(arena.app(), kDrops, kDropsBytes);
    ea::clearBytes(arena.app(), kSplashes, kSplashesBytes);
    arena.setDword(kSharesSeen, 0);
    arena.setDword(kSharesSeen + 4, 0);

    const u32 choice = arena.byte(kWeatherChoice);
    const u32 kind = choice % 3;
    arena.setDword(kWeatherKind, kind);
    if (kind == 0)
        return choice / 3;

    arena.setWord(kWeatherFirstNode, arena.word(kWeatherFirstNodeIn));
    arena.setWord(kWeatherLastNode, arena.word(kWeatherLastNodeIn));
    arena.setWord(kWeatherFadeNodes, arena.word(kWeatherFadeNodesIn));
    const u32 row = kKinds + kind * kKindBytes;
    arena.setDword(kWeatherFadeStart, arena.dword(kClock));
    const s32 density = s32(arena.dword(row + kKindDensity) << 16) / 100;
    arena.setDword(kWeatherSize, arena.dword(row + kKindSize));
    arena.setDword(kWeatherCount, byShareOf65536(u32(density), kAllDrops));
    const s32 reachAsGiven = s32(arena.dword(row + kKindReach));
    const s32 reach = reachAsGiven > 1 ? reachAsGiven : 1;
    arena.setDword(kWeatherReach, u32(reach));
    arena.setDword(kWeatherHeightInt, arena.dword(row + kKindHeight));
    arena.setDword(kWeatherDepthInt, arena.dword(row + kKindDepth));

    const s32 angleFixed = s32(arena.dword(row + kKindAngle) << 16) / 360;
    const Float share = fp::div(1.0, Float(reach));
    const s32 speedFixed = s32(arena.dword(row + kKindSpeed) << 16) / 10;
    const Float angle = fp::mul(Float(angleFixed), Float(kFixedToFloat));
    const Float speed = fp::mul(Float(speedFixed), Float(kFixedToFloat));
    arena.setFloat(kWeatherOneOverReach, float(share));

    // The angle as the float the original keeps in its frame, and the wind its sine and cosine times the speed.
    const float angleValue = float(angle);
    frontend::simcameras::host::sineCosine(app, &angleValue, &app->getMemory<float>(kWeatherDrift),
                                     &app->getMemory<float>(kWeatherDriftZ));
    arena.setDword(kWeatherDriftY, 0);
    vertices::scaleVectorsBy(app, std::int32_t(1), kWeatherDrift, float(speed), kWeatherDrift);

    const s32 fall = s32(arena.dword(row + kKindFall)) / 10;
    arena.setDword(kWeatherGrey, arena.dword(row + kKindGrey));
    arena.setDword(kLastStep, arena.dword(kClock));
    arena.setDword(kLastStep + 4, arena.dword(kClock));
    const s32 streams = s32(arena.dword(row + kKindSplashes) << 16) / 100;
    const Float fallPerStep = fp::mul(Float(fall), Float(kFixedToFloat));
    arena.setDword(kWeatherNodeShift, 0);
    arena.setFloat(kWeatherHalfWidth, float(Float(s32(arena.dword(kWeatherReach)))));
    arena.setFloat(kWeatherHigh, float(Float(s32(arena.dword(kWeatherHeightInt)))));
    arena.setDword(kWeatherSplashes, byShareOf65536(u32(streams), kAllSplashes));
    arena.setDword(kSplashFullLife, arena.dword(row + kKindSplashLife));
    const Float high = floatFrom(arena, kWeatherHigh);
    arena.setDword(kSplashGrey, arena.dword(row + kKindSplashGrey));
    arena.setFloat(kSplashScale, float(floatFrom(arena, row + kKindSplashScale)));
    arena.setFloat(kWeatherDriftY, float(-fallPerStep));
    arena.setFloat(kWeatherLow, float(Float(s32(0 - arena.dword(kWeatherDepthInt)))));
    arena.setFloat(kWeatherSpan, float(fp::sub(high, floatFrom(arena, kWeatherLow))));

    // The original tests the kind again here; nothing since has changed it.
    frontend::raceloading::stopCheck(app);
    for (u32 i = 0; i < kAllDrops; ++i)
    {
        safepoint(app);
        const u32 at = i * kDropBytes;
        arena.setFloat(kDropPlaces + at, randomAcross(arena, kTwoAtStart));
        arena.setFloat(kDropPlaces + at + 4, randomHeight(arena));
        arena.setFloat(kDropPlaces + at + 8, randomAcross(arena, kTwoAtStart));
        arena.setFloat(kDropPlaces + kAPlayersDrops + at, randomAcross(arena, kTwoAtStart));
        arena.setFloat(kDropPlaces + kAPlayersDrops + at + 4, randomHeight(arena));
        // Between the call and what it answers, the original writes the rest of the drop.
        const Float fraction = randomFraction(arena);
        arena.setDword(kDrops + at + kDropOld, kNoPlace);
        arena.setDword(kDrops + at + kDropOldY, kNoPlace);
        arena.setDword(kDrops + kAPlayersDrops + at + kDropOld, kNoPlace);
        arena.setDword(kDrops + kAPlayersDrops + at + kDropOldY, kNoPlace);
        arena.setByte(kDrops + at + kDropSeen, 0);
        arena.setByte(kDrops + kAPlayersDrops + at + kDropSeen, 0);
        arena.setByte(kDrops + at + kDropFacing, 0);
        arena.setByte(kDrops + kAPlayersDrops + at + kDropFacing, 0);
        const Float scaled = fp::mul(fraction, floatFrom(arena, kWeatherHalfWidth));
        arena.setFloat(kDropPlaces + kAPlayersDrops + at + 8,
                       float(fp::sub(fp::mul(scaled, floatFrom(arena, kTwoAtStart)), floatFrom(arena, kWeatherHalfWidth))));
    }
    frontend::raceloading::stopCheck(app);
    for (u32 j = 0; j < kAllSplashes; ++j)
    {
        safepoint(app);
        arena.setDword(kSplashLives + j * kSplashBytes, 0);
        arena.setDword(kSplashLives + kAPlayersSplashes + j * kSplashBytes, 0);
    }
    return (kAllSplashes - 1) * 5;
}

/* 0x4dd3d0: how many drops fall at node `node`: none outside the weather's stretch of the
 * track, all inside it, fewer over its first and last nodes.  A stretch that wraps past
 * the track's end has the wrap taken out of it first. */
nfs::u32 frontend::racetick::weatherFallAtNode(App* app, u32 node)
{
    Arena arena(app);
    const u32 shift = arena.dword(kWeatherNodeShift);
    const u32 first = u32(s32(std::int16_t(arena.word(kWeatherFirstNode)))) + shift;
    u32 last = u32(s32(std::int16_t(arena.word(kWeatherLastNode)))) + arena.dword(kWeatherNodeShift);
    const s32 fade = s32(std::int16_t(arena.word(kWeatherFadeNodes)));
    const u32 fadedIn = first + u32(fade);
    u32 fadingOut = last - u32(fade);

    if (first == last && fade == 0)
        return arena.dword(kWeatherCount);
    if (s32(first) > s32(last))
    {
        if (s32(node) < s32(last))
            node += arena.dword(kNodeCount);
        const u32 nodes = arena.dword(kNodeCount);
        fadingOut += nodes;
        last += nodes;
    }
    if (s32(node) < s32(first) || s32(node) > s32(last))
        return 0;
    if (fade == 0)
        return arena.dword(kWeatherCount);
    if (s32(node) > s32(fadedIn) && s32(node) < s32(fadingOut))
        return arena.dword(kWeatherCount);
    const u32 count = arena.dword(kWeatherCount);
    if (s32(node) < s32(fadedIn))
        return count - u32(s32(count * (fadedIn - node)) / fade);
    if (s32(node) > s32(fadingOut))
        return count - u32(s32(count * (node - fadingOut)) / fade);
    return count;
}

/* 0x4dd330: `amount`, by the time of the race: as it is with no times or before they
 * begin, less and less to nothing, nothing, more and more back to all of it; past them
 * the times start again. */
nfs::u32 frontend::racetick::weatherFadeInTime(App* app, u32 amount)
{
    Arena arena(app);
    const s32 inFrom = s32(arena.dword(kFadeInFrom)), inTo = s32(arena.dword(kFadeInTo));
    const s32 outFrom = s32(arena.dword(kFadeOutFrom)), outTo = s32(arena.dword(kFadeOutTo));
    const s32 time = s32(arena.dword(kClock) - arena.dword(kWeatherFadeStart));
    if (inFrom == 0 || inTo == 0 || outFrom == 0 || outTo == 0 || time < inFrom)
        return amount;
    if (time < inTo)
        return u32(s32((u32(inTo) - u32(time)) * amount) / s32(u32(inTo) - u32(inFrom)));
    if (time < outFrom)
        return 0;
    if (time < outTo)
        return amount - u32(s32((u32(outTo) - u32(time)) * amount) / s32(u32(outTo) - u32(outFrom)));
    arena.setDword(kWeatherFadeStart, arena.dword(kClock));
    return amount;
}

/* 0x4dd230: the camera changed: the player's drops, if the car is going the track's way, all
 * put around the view again; its splashes over. */
void frontend::racetick::weatherScatter(App* app, u32 view)
{
    Arena arena(app);
    const u32 player = arena.dword(view + kViewPlayer);
    if (arena.dword(kWeatherKind) == 0)
        return;
    if (trackdata::carAgainstTrack(arena.app(), view) == 0)
    {
        for (u32 i = 0;; ++i)
        {
            safepoint(app);
            if (s32(i) >= s32(arena.dword(kWeatherCount)))
                break;
            const u32 at = player * kAPlayersDrops + i * kDropBytes;
            arena.setByte(kDrops + at + kDropSeen, 0);
            const Float x = fp::mul(randomFraction(arena), floatFrom(arena, kWeatherHalfWidth));
            const Float x2 = fp::sub(fp::mul(x, Float(kTwoAtCut)), floatFrom(arena, kWeatherHalfWidth));
            arena.setFloat(kDropPlaces + at, float(fp::add(x2, floatFrom(arena, view + kViewPosition))));
            const Float y = fp::add(fp::mul(randomFraction(arena), floatFrom(arena, kWeatherSpan)), floatFrom(arena, kWeatherLow));
            arena.setFloat(kDropPlaces + at + 4, float(fp::add(y, floatFrom(arena, view + kViewPosition + 4))));
            const Float z = fp::mul(randomFraction(arena), floatFrom(arena, kWeatherHalfWidth));
            const Float z2 = fp::sub(fp::mul(z, Float(kTwoAtCut)), floatFrom(arena, kWeatherHalfWidth));
            arena.setFloat(kDropPlaces + at + 8, float(fp::add(z2, floatFrom(arena, view + kViewPosition + 8))));
        }
    }
    for (u32 j = 0;; ++j)
    {
        safepoint(app);
        if (s32(j) >= s32(arena.dword(kWeatherSplashes)))
            break;
        arena.setDword(kSplashLives + player * kAPlayersSplashes + j * kSplashBytes, 0);
    }
}

namespace
{

/* The player's camera's mode: the one overriding it if there is one, or 0 for neither. */
s32 cameraMode(const Arena& arena, u32 player)
{
    const u32 over = arena.dword(kCameraOverride + player * 4);
    if (over != 0)
        return s32(arena.dword(over));
    const u32 under = arena.dword(kCamera + player * 4);
    return under != 0 ? s32(arena.dword(under)) : 0;
}

}  // namespace

/* 0x4dd510: whether this player's camera is of modes 2 to 4 with kPlayerOut set.  When
 * that changes, or the camera does, its drops have no place they were seen. */
void frontend::racetick::weatherViewChange(App* app, u32 player)
{
    Arena arena(app);
    constexpr s32 kLeastMode = 2, kMostMode = 4;
    u32 covered = 0;
    const s32 mode = cameraMode(arena, player);
    if (mode <= kMostMode && mode >= kLeastMode && arena.dword(kPlayerOut + player * 4) != 0)
        covered = 1;
    if (covered != arena.dword(kWeatherLastView + player * 4) || arena.dword(kCameraChanged + player * 4) != 0)
    {
        for (u32 i = 0;; ++i)
        {
            safepoint(app);
            if (s32(i) >= s32(arena.dword(kWeatherCount)))
                break;
            arena.setByte(kDrops + player * kAPlayersDrops + i * kDropBytes + kDropSeen, 0);
        }
    }
    arena.setDword(kWeatherLastView + player * 4, covered);
}

/* 0x4dd4c0: how many of the drops were seen, as a share of all of them, per cent, for
 * the player: 0 of none. */
void frontend::racetick::weatherShare(App* app, u32 seen, u32 player)
{
    Arena arena(app);
    const u32 count = arena.dword(kWeatherCount);
    if (count == 0 || seen == 0)
    {
        arena.setDword(kSharesSeen + player * 4, 0);
        return;
    }
    const s32 hundredTimes = s32(seen * 100);
    const u32 share = u32(hundredTimes / s32(count));
    arena.setDword(kSharesSeen + player * 4, share);
}

/* 0x4dd5e0: a player's drops moved, if two ticks or more have gone by, with what falls; and
 * of the first `wanted` of them what has left the box round the view put back at the
 * side it left by, what snow is not yet on the ground swaying first. */
void frontend::racetick::weatherDropsStep(App* app, u32 view, u32 wanted)
{
    Arena arena(app);
    constexpr u32 kSnow = 2;
    const u32 player = arena.dword(view + kViewPlayer);
    const u32 sinceLast = arena.dword(kClock) - arena.dword(kLastStep + player * 4);
    if (s32(sinceLast) <= 1)
        return;
    const u32 facing = trackdata::carAgainstTrack(arena.app(), view);
    arena.setDword(kLastStep + player * 4, arena.dword(kClock));
    for (u32 j = 0;; ++j)
    {
        safepoint(app);
        if (s32(j) >= s32(arena.dword(kWeatherSplashes)))
            break;
        const u32 timer = kSplashLives + player * kAPlayersSplashes + j * kSplashBytes;
        const u32 left = arena.dword(timer);
        if (left != 0)
            arena.setDword(timer, left - 1);
    }
    const u32 places = kDropPlaces + player * kAPlayersDrops;
    vertices::offsetVectorList<true>(app, std::int32_t(arena.dword(kWeatherCount)), places,
                                                               kWeatherDrift, places);

    const auto width = [&] { return floatFrom(arena, kWeatherHalfWidth); };
    const auto compared = [&](const Float& a, const Float& b) { return fp::compare(a, b); };
    // Off to a side by the size of `value`, as the original takes it: fldz; fcomp, its sign
    // changed only below 0, so that -0 stays -0 and a NaN as it is.
    const auto farOff = [&](float value) {
        float size;
        if (jumpsAbove(compared(0.0, Float(value))))
        {
            size = float(-Float(value));
        }
        else
        {
            size = value;
        }
        return jumpsAbove(compared(Float(size), width()));
    };

    for (u32 i = 0;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(wanted))
            break;
        const u32 at = player * kAPlayersDrops + i * kDropBytes;
        const u32 drop = kDrops + at;
        const u32 place = kDropPlaces + at;
        if (arena.dword(kWeatherKind) == kSnow && arena.byte(drop + kDropFacing) == 0)
        {
            const u32 angle = (i << 8) + (arena.dword(kClock) << 8);
            const s32 sideways = s32(load::sineOf(app, angle)) >> 4;
            const Float x = fp::mul(Float(sideways), Float(kFixedToFloatB));
            arena.setFloat(place, float(fp::add(x, floatFrom(arena, place))));
            const s32 onwards = s32(load::cosineOf(app, angle)) >> 4;
            const Float z = fp::mul(Float(onwards), Float(kFixedToFloatB));
            arena.setFloat(place + 8, float(fp::add(z, floatFrom(arena, place + 8))));
        }

        float offX = float(fp::sub(floatFrom(arena, place), floatFrom(arena, view + kViewPosition)));
        float offY = float(fp::sub(floatFrom(arena, place + 4), floatFrom(arena, view + kViewPosition + 4)));
        float offZ = float(fp::sub(floatFrom(arena, place + 8), floatFrom(arena, view + kViewPosition + 8)));

        bool outside = jumpsBelow(compared(Float(offY), floatFrom(arena, kWeatherLow)));
        outside = outside || jumpsAbove(compared(Float(offY), floatFrom(arena, kWeatherHigh)));
        outside = outside || farOff(offX);
        outside = outside || farOff(offZ);
        if (!outside)
            continue;

        const u32 facingByte = facing & 0xff;
        arena.setByte(drop + kDropFacing, std::uint8_t(facingByte));

        // Past the side either way: at the other side, anywhere along it.
        bool wrapped = false;
        if (jumpsAbove(compared(Float(offX), width())))
        {
            arena.setByte(drop + kDropSeen, 0);
            offX = float(-width());
            wrapped = true;
        }
        else if (jumpsAbove(compared(-width(), Float(offX))))
        {
            arena.setByte(drop + kDropSeen, 0);
            offX = arena.floatAt(kWeatherHalfWidth);
            wrapped = true;
        }
        if (wrapped)
        {
            offY = randomHeight(arena);
            offZ = randomAcross(arena, kTwoAtReturn);
        }
        wrapped = false;
        if (jumpsAbove(compared(Float(offZ), width())))
        {
            arena.setByte(drop + kDropSeen, 0);
            wrapped = true;
        }
        else if (jumpsAbove(compared(-width(), Float(offZ))))
        {
            arena.setByte(drop + kDropSeen, 0);
            wrapped = true;
        }
        if (wrapped)
        {
            offY = randomHeight(arena);
            offZ = randomAcross(arena, kTwoAtReturn);
        }
        wrapped = false;
        if (jumpsAbove(compared(Float(offY), floatFrom(arena, kWeatherHigh))))
        {
            arena.setByte(drop + kDropSeen, 0);
            offY = arena.floatAt(kWeatherLow);
            wrapped = true;
        }
        else if (jumpsBelow(compared(Float(offY), floatFrom(arena, kWeatherLow))))
        {
            arena.setByte(drop + kDropSeen, 0);
            offY = arena.floatAt(kWeatherHigh);
            wrapped = true;
        }
        if (wrapped)
        {
            offX = randomAcross(arena, kTwoAtReturn);
            offZ = randomAcross(arena, kTwoAtReturn);
        }
        arena.setFloat(place, float(fp::add(floatFrom(arena, view + kViewPosition), Float(offX))));
        arena.setFloat(place + 4, float(fp::add(floatFrom(arena, view + kViewPosition + 4), Float(offY))));
        arena.setFloat(place + 8, float(fp::add(floatFrom(arena, view + kViewPosition + 8), Float(offZ))));
    }
}

/* 0x4dece0: the weather's pass over a view: esi a list for the caller, eax the view.  How
 * much falls here and now, less on the lower effects; the drops moved; rain drawn in
 * streaks and how many were seen noted, snow in flakes.  The list goes back through the
 * caller's pointer.  The list and the count seen are the pass's own: the streaks' and the smoke's
 * drawing (native_render.cpp) write them. */
void frontend::racetick::weatherOnView(App* app, u32 view, u32* out)
{
    Arena arena(app);
    u32 list[2];
    u32 seen = 0;
    frontend::rendercars::host::emptyList(list);
    if (arena.dword(view) == 0 && arena.dword(kWeatherKind) != 0)
    {
        if (arena.dword(kCameraChanged + arena.dword(view + kViewPlayer) * 4) != 0)
            weatherScatter(app, view);
        const u32 car = carstate::carOfCamera(app, arena.dword(view + kViewPlayer));
        const u32 falling = weatherFallAtNode(app, arena.dword(car + kCarNode));
        s32 count = s32(weatherFadeInTime(app, falling));
        const u32 level = gameSettings(arena).effectsLevel;  // 0 all, 1 half the weather, 2 a quarter of it
        if (level == 1)
            count /= 2;
        if (level == 2)
            count /= 4;
        weatherDropsStep(app, view, u32(count));
        frontend::simcameras::viewProjection(app, view);
        const u32 kind = arena.dword(kWeatherKind);
        if (kind == 1)
        {
            weatherViewChange(app, arena.dword(view + kViewPlayer));
            if (count != 0)
            {
                render::streaksDrawn(app, view, u32(count), &seen, list);
            }
            weatherShare(app, seen, arena.dword(view + kViewPlayer));
        }
        else if (kind == 2 && count != 0)
        {
            render::smokeDrawn(app, view, u32(count), list);
        }
        frontend::simviews::setView(app, view);
    }
    out[0] = list[0];
    out[1] = list[1];
}

// ---------------------------------------------------------------------------
// The functions the game calls
// ---------------------------------------------------------------------------

/* 0x4be240: a block let go, if there is one. */
nfs::u32 frontend::racetick::blockFree(App* app, u32 block)
{
    return block != 0 ? ea::purgeBlock(app, block) : block;
}

}
