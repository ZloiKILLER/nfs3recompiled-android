#include "native_controls_queue.h"
#include "native_controls_race.h"
#include "native_frontend_raceloop.h"
#include "native_game.h"
#include "native_load_saves.h"
#include "native_load_track.h"
#include "native_raceload.h"
#include "native_aiplan.h"
#include "crt.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_collide.h"
#include "native_ea_memory.h"
#include "native_controls_input.h"
#include "native_frontend.h"
#include "native_frontend_fx.h"
#include "native_frontend_connect.h"
#include "native_frontend_racemain.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_menulists.h"
#include "native_frontend_menupointer.h"
#include "native_frontend_menustart.h"
#include "native_frontend_moviedisplay.h"
#include "native_frontend_pause.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_screen.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_racetick.h"
#include "native_graphics.h"
#include "port_snd.h"
#include "port_lists.h"
#include "port_thrash.h"
#include "port_text.h"
#include <nfs3hp.h>
#include <game_float.h>
#include <cstdint>
#include <cstring>
#include <string>

#include "race_float.h"

/* The race's loop around the simulation, decompiled:
 *
 *   laps and standings  who is ahead (a qsort of the cars by state, progress and the
 *                       tick of it), the place each car gets, a car's lap, its times
 *                       and top speeds, the performance times 0-60 and the like, and
 *                       made-up times for the laps a car did not finish;
 *   the end of a race   when everyone that counts is home, the short times cleared,
 *                       the states closed; asking to leave and what is taken down;
 *   the replay's record each car's four control bytes for 32 ticks, packed by runs into
 *                       0x7a5f48, unpacked back, and the table of what the television
 *                       camera finds interesting, one row per 120 ticks;
 *   the views           the rectangles of the race's views, set from the screen's mode,
 *                       and the projection a view sets;
 *   the pause's frame   the race drawn again under the pause menu, the pointer shown
 *                       while the mouse moves and hidden after a while.
 *
 * All of the game's state stays in arena memory.  What each function leaves in eax and
 * in the registers it does not save is kept, the x87's status word in ax too on the
 * ways out that follow a `fnstsw ax`.
 *
 * Each function a typed core in frontend::raceloop (native_frontend_raceloop.h), its locals C++'s
 * as well.  A core of this file calls another, and native_frontend_gamesession.cpp's, as C++, and the typed cores of other files too. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

/* the port's widescreen change's two changes to the views, in nfs3hp_main.cpp. */
nfs::u32 widescreenHalfAngle(nfs::App* app, nfs::u32 half, nfs::u32 vertical);
float widescreenHalfAngleExact(nfs::App* app, nfs::u32 half, nfs::u32 vertical);
float widescreenVerticalExact(nfs::App* app, nfs::u32 half, nfs::u32 vertical);
nfs::u32 widescreenVertical(nfs::App* app, nfs::u32 half, nfs::u32 vertical);
nfs::u32 letterboxHeight(nfs::u32 width, nfs::u32 height, nfs::u32 half);
bool raceIsRunning();
bool wideCorrections(nfs::App* app);
void wideFogProjection(nfs::App* app);  // below: the port's wide fog change

namespace
{

using fe::Arena;
using fx::Arith;
using Float = nfs::Extended;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;

Float floatWord(const Arena& arena, u32 address)
{
    return Float(arena.floatAt(address));
}

/* A double of the game's constants, as fmul qword reads it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

/* A float's bits, as fstp dword [esp] hands an argument over. */
u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* What a jump reads after `fcom a, b; fnstsw ax; sahf`.  Unordered sets every flag. */
bool jumpsBelow(u16 status)
{
    return (status & 0x100) != 0;
}

bool jumpsBelowOrEqual(u16 status)
{
    return (status & 0x4100) != 0;
}

/* `test r, r; jge/jg; neg r`: the magnitude, the lowest integer as it is. */
u32 magnitude(u32 value)
{
    return s32(value) < 0 ? 0 - value : value;
}

/* A number divided by 2 to the power `bits`, towards zero: sar edx, 31, then sub or
 * shl and sbb, then sar. */
u32 dividedDown(u32 value, unsigned bits)
{
    const u32 towardsZero = s32(value) < 0 ? value + ((u32(1) << bits) - 1) : value;
    return u32(s32(towardsZero) >> bits);
}

/* rep movsd forwards, then rep movsb for the bytes left: the inlined memcpy. */
void copyBytes(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count >> 2);
    arena.copyBytes(to + (count & ~3u), from + (count & ~3u), count & 3);
}

// This file's own.

// The race's state.
constexpr u32 kTick = 0x7d3684;
constexpr u32 kPaused = 0x7a3d10;
constexpr u32 kPrecisionUnset = 0x7a3a70;    // nonzero: the x87 is left alone
constexpr u32 kRaceEnded = 0x7d369c;         // nonzero: the loop ends
constexpr u32 kRaceControl = 0x79f3ec;
constexpr u32 kMenuControl = 0x79f3f4;
constexpr u32 kNoMenuDraw = 0x5600fc;
constexpr u32 kWideCockpit = 0x559264;
constexpr u32 kFormSize = 0x1a4;
constexpr u32 kLoadingOff = 0x55e88c;
constexpr u32 kSlicesPerLap = 0x5dd940;

// The whole screen's view, the race's, and those of each half.
constexpr u32 kViewScreen = 0x7cdac0;
constexpr u32 kViewRace = 0x7cdb88;
constexpr u32 kViewUpper = 0x7cda80;
constexpr u32 kViewLower = 0x7cdaa0;
constexpr u32 kViewUpperHud = 0x7cdb08;
constexpr u32 kViewLowerHud = 0x7cdb28;
constexpr u32 kViewMirror = 0x7cdb48;
constexpr u32 kViewMenu = 0x7cdb68;

// The lists of cars, and how many each holds.
constexpr u32 kCarsAll = 0x5efa48, kCarsAllCount = 0x5efda4;
constexpr u32 kCarsOrdered = 0x5efac8, kCarsOrderedCount = 0x5efd9c;
constexpr u32 kCarsRacing = 0x5efb08, kCarsRacingCount = 0x5efd98;
constexpr u32 kCarsAi = 0x5efb88, kCarsAiCount = 0x5efd94;
constexpr u32 kCarsChased = 0x5efc08, kCarsChasedCount = 0x553078;
constexpr u32 kCarsPlaced = 0x5efc48, kCarsPlacedCount = 0x5efda0;
constexpr u32 kCarsChasing = 0x5efd08, kCarsChasingCount = 0x553074;

// A car's record.
constexpr u32 kCarSlice = 0x1c;              // where on the road
constexpr u32 kCarWheelLoad = 0x164;         // uint16
constexpr u32 kCarDriver = 0x1f0;            // which entry of kDriversGone
constexpr u32 kCarPlayer = 0x1f4;
constexpr u32 kCarFlags = 0x200;             // byte
constexpr u32 kCarLapDone = 0x204;           // the lap the track's position says
constexpr u32 kCarLapStart = 0x208;
constexpr u32 kCarProgress = 0x224;          // slices driven, for the standings
constexpr u32 kCarProgressTick = 0x228;      // and when
constexpr u32 kCarLastSlice = 0x22c;
constexpr u32 kCarLap = 0x234;
constexpr u32 kCarLapStarted = 0x238;
constexpr u32 kCarBehindLeader = 0x23c;
constexpr u32 kCarLapTimes = 0x240;          // int[], by lap
constexpr u32 kCarRunSlice = 0x260;          // where the performance run began
constexpr u32 kCarRunTick = 0x264;           // and when
constexpr u32 kCarLapSpeeds = 0x298;         // float[], by lap
constexpr u32 kCarTopSpeed = 0x2b8;          // float
constexpr u32 kCarPlace = 0x2bc;
constexpr u32 kCarState = 0x2c4;             // kStateFinished, kStateOut...
constexpr u32 kCarSlot = 0x2cc;
constexpr u32 kCarSpeed = 0x4f4;             // float
constexpr u32 kCarAtStart = 0x50b;           // byte
constexpr u32 kCarStats = 0x528;             // a record: its float kStatsTopSpeed
constexpr u32 kCarLapChanged = 0x8d4;
constexpr u32 kStatsTopSpeed = 0x1cc;

// The performance summary's times, in a car's record: reaching a speed, and two of each
// for a distance.
constexpr u32 kTime60Mph = 0x268, kTime100Kmh = 0x26c, kTime100Mph = 0x270, kTime160Kmh = 0x274;
constexpr u32 kTimeQuarter = 0x278, kTimeQuarterToo = 0x27c, kTimeMile = 0x280, kTimeMileToo = 0x284;
constexpr u32 kTimeLast = 0x288, kTimeEnd = 0x28c;

constexpr std::uint8_t kFlagRacing = 0x01, kFlagHuman = 0x04, kFlagCapped = 0x08;
constexpr std::uint8_t kFlagGone = 0x10, kFlagWinner = 0x20, kFlagOut = 0x80;
constexpr u32 kStateRunning = 1, kStateFinished = 3, kStateOut = 4;

constexpr u32 kDriversGone = 0x7a22ca;       // uint16, by driver: left the network's race
constexpr u32 kFinishDelay = 0x1c0;          // ticks a car shows its finish before it counts

bool driverGone(const Arena& arena, u32 car)
{
    return arena.word(kDriversGone + 2 * arena.dword(car + kCarDriver)) != 0;
}

/* Whether the car has come home long enough ago. */
bool finishShown(const Arena& arena, u32 car)
{
    return s32(arena.dword(car + kCarProgressTick) + kFinishDelay) < s32(arena.dword(kTick));
}

/* ---------------------------------------------------------------------------
 * The pause's frame: 0x4bc560, 0x4bc680
 * ------------------------------------------------------------------------- */

constexpr u32 kPointerX = 0x7a3cf8, kPointerY = 0x7a3cfc, kPointerButtons = 0x7a3d00;
constexpr u32 kPointerShownUntil = 0x55fe3c;
constexpr u32 kRealTick = 0x79c1a4;
constexpr u32 kPointerHoldTicks = 0x280;

/* port: the frame drawn last is flipped already.  The game flips a frame as it begins the next: the finished picture
 * waited for the next tick and the next pass's work, a whole frame, before it even set out for the display. */
bool s_flipped = false;

}  // namespace

/* 0x4bc560: the pointer stays up 640 ticks past the last move. */
void frontend::raceloop::pointerIdle(App* app)
{
    Arena arena(app);
    // The mouse's three words, where controls::host::mouseRead hands them out: with no mouse it writes
    // none, and the code reads them as zero.
    u32 x = 0, y = 0, buttons = 0;
    // The game's code hands it x and y in edx and ebx too, which it does not read.
    useClip(app, kViewScreen);
    controls::host::mouseRead(app, &buttons, &x, &y, nullptr);
    const u32 movedX = magnitude(x - arena.dword(kPointerX));
    const u32 movedY = magnitude(y - arena.dword(kPointerY));
    if (s32(movedX) > 1 || s32(movedY) > 1 || buttons != arena.dword(kPointerButtons))
    {
        arena.setDword(kPointerShownUntil, arena.dword(kRealTick) + kPointerHoldTicks);
        arena.setDword(kPointerX, x);
        arena.setDword(kPointerY, y);
        arena.setDword(kPointerButtons, buttons);
    }
    else if (arena.dword(kPointerShownUntil) != 0)
    {
        if (s32(arena.dword(kRealTick)) >= s32(arena.dword(kPointerShownUntil)))
            arena.setDword(kPointerShownUntil, 0);
    }
    if (arena.dword(kPointerShownUntil) != 0)
    {
        arena.setDword(0x563d3c, 0);
        collide::pointerDrawn(app);
    }
}

/* port: the race's last frame flipped, if it is not yet.  Not once the race is left: the frame drawn as the pause menu
 * closed would stand there while the race is taken down, and the game leaves the menu up till then. */
void frontend::raceloop::frameShown(App* app)
{
    Arena arena(app);
    if (s_flipped || arena.dword(kRaceEnded) != 0)
        return;
    graphics::frameFlipped(app);
    s_flipped = true;
}

/* 0x4bc680: the frame of a paused race: the view passes again, the menu over them if `menu`. */
nfs::u32 frontend::raceloop::pauseDraw(App* app, u32 menu)
{
    Arena arena(app);
    collide::secondLayerNothing(app, 3);
    collide::hudStates(app);
    const bool onePlayer = gameSettings(arena).playMode == 1;
    /* Told 1 it flips nothing, and clears for this frame.  port: the race's own frames may go straight to the window,
     * each of them drawn whole and followed by another or by a clear; the paused race's do not, over which a restart's
     * messages are drawn. */
    endFrame(app, s_flipped ? 1 : 0, menu == 0);
    s_flipped = false;
    // ebx and ecx as the game's call loads them (edx as it is): 0x4bc470 below reads them.
    useClip(app, kViewScreen);
    graphics::viewSurround(app);
    frontend::simviews::viewPass(app, 0, 0, 0, 0, 0);
    if (onePlayer)
    {
        frontend::simviews::viewPass(app, 0, 1, 0, 0, 0);
    }
    else if (arena.dword(kPaused) == 0 || arena.dword(kWideCockpit) != 0)
    {
        const u32 target = carstate::targetOfCamera(app, 0);
        const u32 form = (arena.byte(target + kCarFlags) & 0x20) != 0 ? 1 : 0;
        bool cockpit = false;
        if (gameSettings(arena).hudAt(form * kFormSize).rearView != 0)
            cockpit = carstate::insideView(app, 0);
        if (cockpit || arena.dword(kWideCockpit) != 0)
        {
            frontend::simviews::viewPass(app, 1, 0, 0, 0, 0);
        }
    }
    textAndCount(app);
    if (menu != 0)
    {
        if (arena.dword(kPaused) == 0)
        {
            arena.setDword(kPaused, 1);
            frontend::menustart::pauseMenuAgain(app);
            port::text::host::clicksForgotten(app);  // port: a replay's last tap would press an item of the menu
            /* port: the race has the arrow's picture only: the menus' hand, still set at a race's first pause, was a
             * white square for a frame. */
            arena.setDword(0x563d3c, 0);
        }
        graphics::windowSynced(app);
        collide::picturesStated(arena.app());
        if (arena.dword(kNoMenuDraw) == 0)
        {
            frontend::menuawards::menuDrawPass(app);
        }
        graphics::flushFlip(app);
        s_flipped = true;
        collide::hudStates(app);
    }
    else if (arena.dword(kPaused) != 0)
    {
        arena.setDword(kPaused, 0);
        frontend::menupointer::endPause(app);
    }
    if (arena.dword(kPaused) == 0)
        pointerIdle(app);
    collide::firstLayerNothing(app, 3);
    /* port: flipped now, not at the head of the next.  Not while the lists have their own thread and this one no time
     * to wait for it (a slow processor): it draws the last of them while this one runs the next ticks, and the frame
     * goes out when the loop has no tick to run (frameShown), or else at the head of the next after all. */
    if (!port::lists::pressed())
        frameShown(app);
    if (arena.dword(kPrecisionUnset) != 0)
        return 3;  // the value the call leaves: the layer it was handed
    // The word an fninit leaves kept as the menus', and its precision cleared for the race.
    arena.setWord(kRaceControl, 0x7f);  // fninit's control word as fnstcw stores it; fldcw changes nothing here
    const u32 word = arena.dword(kRaceControl);
    arena.setDword(kMenuControl, word);
    arena.setDword(kRaceControl, word & 0xfffff0ffu);
    return word & 0xfffff0ffu;
}

/* ---------------------------------------------------------------------------
 * The replay's record: 0x4bc9b0 to 0x4bda00
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kReplayMode = 0x7cda58;        // 0, 1 recording; 2, 3, 4 playing back
constexpr u32 kReplayWritten = 0x7cda50;     // bytes in kReplayData
constexpr u32 kReplayRead = 0x7cda54;
constexpr u32 kReplayData = 0x7a5f48;
constexpr u32 kReplaySize = 0x1e000;
constexpr u32 kReplayStopTick = 0x55fe40;
constexpr u32 kBlockFilled = 0x7a3e30;       // int, by player: of the current block's 32 ticks
constexpr u32 kPlayerBlocks = 0x7cd548;      // by player: 32 bytes of each of four controls
constexpr u32 kPlayerBlockSize = 0x80;
constexpr u32 kRowBytes = 0x20;
constexpr u32 kControls = 0x79c4a8;          // the four control bytes of this tick
constexpr u32 kPackedRow = 0x7a3d90;
constexpr u32 kUnpackedRow = 0x7a3e10;
constexpr u32 kPendingEvents = 0x7a3dd0;     // int, by car: the worth of what just happened to it
constexpr u32 kEventRows = 0x7c3f48;         // per 120 ticks 64 bytes, an int a car
constexpr u32 kEventRowCount = 0x258;
constexpr u32 kEventRowBytes = 0x40;
constexpr u32 kEventRowsPlayed = 0x12b;
constexpr u32 kEventTicks = 0x78;
constexpr u32 kEventFirstTick = 0x200;
constexpr u32 kTvRecords = 0x7cd968;         // two, 116 bytes each
constexpr u32 kTvRecordSize = 116;
constexpr u32 kTvOn = 0x7d3680;

/* The worth of what is happening to a car, for the television: the first found of a car
 * that has finished, one near a spot, what kPendingEvents holds, a lap changed, a load
 * on its wheels; 0 for none. */
u32 eventWorth(Arena& arena, u32 index, u32 car)
{
    if ((arena.byte(car + kCarFlags) & kFlagRacing) != 0 && arena.dword(car + kCarState) == kStateFinished)
        return 10;
    if (carstate::spotNearestTo(arena.app(), arena.dword(car + kCarPlayer) & 1) != u32(-1))
        return 9;
    const u32 pending = arena.dword(kPendingEvents + 4 * index);
    if (pending != 0)
    {
        arena.setDword(kPendingEvents + 4 * index, 0);
        return pending;
    }
    if (arena.dword(car + kCarLapChanged) != 0)
        return 7;
    if (arena.word(car + kCarWheelLoad) > 0x20)
        return 6;
    return 0;
}

}  // namespace

/* 0x4bc9b0: 32 bytes packed: a positive count and a byte repeated, or a negative count and
 * that many bytes as they are, the last byte alone as -1 and itself.  The packed length to
 * `length`; the packed row's address back. */
nfs::u32 frontend::raceloop::packRow(App* app, u32 row, u32& length)
{
    Arena arena(app);
    const auto at = [&](u32 i) { return arena.byte(row + i); };
    u32 written = 0;
    const auto put = [&](u8 value) { arena.setByte(kPackedRow + written++, value); };
    u32 start = 0, next = 1;
    do
    {
        if (at(start) == at(next))
        {
            do
                ++next;
            while (next < kRowBytes && at(start) == at(next));
            put(u8(next - start));
            put(at(start));
            start = next;
        }
        else
        {
            do
                ++next;
            while (next < kRowBytes && at(next - 1) != at(next));
            const u32 count = next - start - 1;
            put(u8(0 - count));
            for (u32 i = 0; i < count; ++i)
                put(at(start++));
        }
        next = start + 1;
    } while (next < kRowBytes);
    if (next == kRowBytes)
    {
        put(0xff);
        put(at(start));
    }
    length = written;
    return kPackedRow;
}

/* 0x4bca80: and back: the bytes read to `length`; the row's address back. */
nfs::u32 frontend::raceloop::unpackRow(App* app, u32 packed, u32& length)
{
    Arena arena(app);
    u32 read = 0, written = 0;
    do
    {
        const std::int8_t count = std::int8_t(arena.byte(packed + read++));
        if (count > 0)
        {
            for (std::int32_t i = 0; i < count; ++i)
                arena.setByte(kUnpackedRow + written++, arena.byte(packed + read));
            ++read;
        }
        else
        {
            for (std::int32_t i = 0; i < -std::int32_t(count); ++i)
                arena.setByte(kUnpackedRow + written++, arena.byte(packed + read++));
        }
    } while (written < kRowBytes);
    length = read;
    return kUnpackedRow;
}

/* 0x4bcb90: the race's start: recording cleared, or playback from the top. */
void frontend::raceloop::replayStart(App* app)
{
    Arena arena(app);
    const u32 mode = arena.dword(kReplayMode);
    if (mode == 0 || mode == 1)
    {
        for (u32 i = 0; i < kReplaySize; ++i)
            arena.setByte(kReplayData + i, 0);
        for (u32 i = 0; i < 16; ++i)
            arena.setDword(kPendingEvents + 4 * i, 0);
        arena.setDword(kReplayRead, 0);
        arena.setDword(kReplayWritten, 0);
        for (u32 i = 0; i < 16; ++i)
            arena.setDword(kEventRows + 4 * i, 0xb);
        for (u32 row = 1; row < kEventRowCount; ++row)
            for (u32 i = 0; i < 16; ++i)
                arena.setDword(kEventRows + row * kEventRowBytes + 4 * i, 0);
    }
    else if (s32(mode) >= 2)
    {
        arena.setDword(0x7cd948, 0);
        arena.setDword(0x7cd950, 0);
        arena.setDword(0x7cd958, 0);
        arena.setDword(0x7cd95c, 0);
        arena.setDword(0x7cd960, 0);
        arena.setDword(kReplayRead, 0);
        if (mode == 4)
        {
            arena.setDword(0x7cd960, arena.dword(0x7cd954) != 0 ? 1 : 0);
        }
        else
        {
            arena.setDword(0x7cd964, 0);
            arena.setDword(0x7cd954, 0);
            arena.setDword(0x7cd94c, 2);
        }
    }
    for (u32 tv = 0; tv < 2; ++tv)
    {
        const u32 record = kTvRecords + kTvRecordSize * tv;
        arena.setDword(record + 0x00, 1);
        arena.setDword(record + 0x04, 0);
        arena.setDword(record + 0x08, 0);
        arena.setDword(record + 0x0c, 0);
        for (u32 i = 0; i < 25; ++i)
            arena.setDword(record + 0x10 + 4 * i, 1);
    }
    for (u32 i = 0; i < 8; ++i)
        arena.setDword(kBlockFilled + 4 * i, 0);
    arena.setDword(kReplayMode, mode);
}

/* 0x4bcd60: the race's end: the replay saved while it was recording, a network's race over if
 * not. */
void frontend::raceloop::replayEnd(App* app)
{
    Arena arena(app);
    if (arena.dword(kLoadingOff) == 0)
    {
        if (s32(arena.dword(kReplayMode)) <= 1)
        {
            load::replaySaved(app);
        }
        if (s32(arena.dword(kReplayMode)) > 1 && s32(gameSettings(arena).playMode) >= 2)
            gameSettings(arena).playMode = 0;
    }
}

/* 0x4bcda0: a block's four rows packed onto the record (the game's code hands the block by
 * value).  Full, the mode goes to 1 and the tick is kept. */
void frontend::raceloop::storeBlock(App* app, u32 block)
{
    Arena arena(app);
    if (s32(arena.dword(kReplayWritten) + kPlayerBlockSize) >= s32(kReplaySize))
    {
        const u32 tick = arena.dword(kTick);
        arena.setDword(kReplayStopTick, tick);
        arena.setDword(kReplayMode, 1);
        return;
    }
    u32 length;
    for (u32 row = 0; row < 4; ++row)
    {
        const u32 packed = packRow(app, block + row * kRowBytes, length);
        copyBytes(arena, kReplayData + arena.dword(kReplayWritten), packed, length);
        arena.setDword(kReplayWritten, arena.dword(kReplayWritten) + length);
    }
}

/* 0x4bcee0: a block's four rows (0x80 bytes) taken off the record into `block`.  The rows are
 * made up apart, then copied. */
void frontend::raceloop::takeBlock(App* app, u8* block)
{
    Arena arena(app);
    u8 rows[0x80];
    u32 length;
    for (u32 row = 0; row < 4; ++row)
    {
        const u32 unpacked = unpackRow(app, kReplayData + arena.dword(kReplayRead), length);
        std::memcpy(rows + row * kRowBytes, &app->getMemory<u8>(unpacked), kRowBytes);
        arena.setDword(kReplayRead, arena.dword(kReplayRead) + length);
    }
    std::memcpy(block, rows, sizeof rows);
}

/* 0x4bd000: this tick's controls of a player onto his block; 32 of them packed away.  The port's
 * `portBits` go into the record's buttons' byte beside them, not into the controls the car is
 * given. */
void frontend::raceloop::recordControls(App* app, u32 player, u8 portBits)
{
    Arena arena(app);
    controls::carControlsTaken(app, player);
    const u32 filled = kBlockFilled + 4 * player;
    const u32 block = kPlayerBlocks + player * kPlayerBlockSize;
    const u32 count = arena.dword(filled);
    arena.setByte(block + count + 0 * kRowBytes, arena.byte(kControls + 0));
    arena.setByte(block + count + 1 * kRowBytes, arena.byte(kControls + 1));
    arena.setByte(block + count + 2 * kRowBytes, arena.byte(kControls + 2));
    arena.setDword(filled, count + 1);
    arena.setByte(block + count + 3 * kRowBytes, u8(arena.byte(kControls + 3) | portBits));
    if (count + 1 != kRowBytes)
        return;
    arena.setDword(filled, 0);
    // The block goes by value, more than a call's arguments hold: its copy goes by address, on the stack.
    storeBlock(app, block);
}

/* 0x4bd090: a player's controls for this tick off the record, and the television told. */
void frontend::raceloop::playControls(App* app, u32 player)
{
    Arena arena(app);
    const u32 filled = kBlockFilled + 4 * player;
    const u32 block = kPlayerBlocks + player * kPlayerBlockSize;
    if (arena.dword(filled) == 0)
    {
        if (arena.byte(kReplayData + arena.dword(kReplayRead)) == 0)
        {
            arena.setDword(kReplayMode, 4);
        }
        else
        {
            u8 taken[kPlayerBlockSize];
            takeBlock(app, taken);
            std::memcpy(&app->getMemory<u8>(block), taken, kPlayerBlockSize);
        }
    }
    const u32 mode = arena.dword(kReplayMode);
    if (mode == 2)
    {
        const u32 at = block + arena.dword(filled);
        arena.setByte(kControls + 0, arena.byte(at + 0 * kRowBytes));
        arena.setByte(kControls + 1, arena.byte(at + 1 * kRowBytes));
        const u8 third = arena.byte(at + 2 * kRowBytes);
        const u8 fourth = arena.byte(at + 3 * kRowBytes);
        arena.setByte(kControls + 2, third);
        arena.setByte(kControls + 3, fourth);
    }
    else if (mode == 3)
    {
        arena.setByte(kControls + 1, 0);
        arena.setByte(kControls + 2, 0);
        arena.setByte(kControls + 3, 0);
        arena.setByte(kControls + 0, 0);
    }
    arena.setDword(filled, arena.dword(filled) + 1);
    const s32 players = s32(gameSettings(arena).playMode);
    if ((players >= 2 && player == gameSettings(arena).localPlayer) || players == 0)
    {
        if (arena.dword(kTvRecords) != 0 && arena.dword(kTvOn) != 0)
        {
            frontend::simviews::tvDirect(app, 0);
        }
    }
    else if (players == 1)
    {
        if (arena.dword(kTvRecords + kTvRecordSize * player) != 0 && arena.dword(kTvOn) != 0)
        {
            frontend::simviews::tvDirect(app, player);
        }
    }
    if (arena.dword(filled) == kRowBytes)
        arena.setDword(filled, 0);
}

namespace
{

/* The port's: how the car's steering byte is taken -- its player's record's flag
 * ([[car+0x220]+0x24], 1 digital: turned towards at the car's rate, 0 analog: as it is) --
 * goes with the controls into the record, as bit 0 of the buttons' byte, which no action
 * is bound to (the race's slot 4 stays empty) and the car never reads.  The port changes
 * that flag in the middle of a race as the touch buttons or a pad's stick steer
 * (nfs3hp_main.cpp's steeringTick), while the game kept it from the start; a replay
 * played back with the flag the race ended on drove the rest of the race differently.  Only
 * a record marked as keeping the bit (load::replayKeepsSteering) has it read: any other --
 * the PC game's, 0 there, or one of the port's 0.83 to 0.89, 1 at every tick -- is played
 * with the flag its race ended on, as the game plays it. */
constexpr u32 kCarSteeringRecord = 0x220, kRecordDigital = 0x24;
constexpr u8 kDigitalBit = 0x01;

/* The record's flag of `car`'s steering, 0 if its record is not one of the race's entries. */
u32 steeringFlagAt(Arena& arena, u32 car)
{
    const u32 record = arena.dword(car + kCarSteeringRecord);
    const u32 first = u32(SETTINGS_ADDRESS(entries));
    const u32 size = u32(sizeof(RaceEntry));
    if (record < first || record >= first + 16 * size || (record - first) % size != 0)
        return 0;
    return record + kRecordDigital;
}

}  // namespace

/* 0x4bd380: a car's task each tick: the ghost of the player's own, then the record or its
 * playback -- with the port's steering flag beside the controls (steeringFlagAt). */
void frontend::raceloop::replayCarTask(App* app, u32 car)
{
    Arena arena(app);
    const u32 ours = arena.dword(kCarsAll + 4 * gameSettings(arena).localPlayer);
    if (car == ours && gameSettings(arena).replayMode == 0)
        gamesession::recordCar(app, ours);
    const u32 flag = steeringFlagAt(arena, car);
    const u32 mode = arena.dword(kReplayMode);
    if (mode == 0 || mode == 1)
    {
        const u8 digital = flag != 0 && settingsAt<u32>(app, flag) != 0 ? kDigitalBit : 0;
        recordControls(app, arena.dword(car + kCarPlayer), digital);
        recordEvents(app);
        return;
    }
    playControls(app, arena.dword(car + kCarPlayer));
    // Only where this tick's controls came off the record (the record's end makes the mode 4).
    if (arena.dword(kReplayMode) == 2)
    {
        const u8 buttons = arena.byte(kControls + 3);
        if (flag != 0 && load::replayKeepsSteering())
            settingsAt<u32>(app, flag) = (buttons & kDigitalBit) != 0 ? 1 : 0;
        arena.setByte(kControls + 3, u8(buttons & ~kDigitalBit));
    }
}

/* 0x4bda00: each car's worth into this moment's row, the most of them kept. */
void frontend::raceloop::recordEvents(App* app)
{
    Arena arena(app);
    const u32 tick = arena.dword(kTick);
    if (arena.dword(kReplayMode) != 0)
        return;
    const s32 sinceFirst = s32(tick - kEventFirstTick);
    const s32 row = (sinceFirst < 0 ? 0 : sinceFirst) / s32(kEventTicks);
    if (row >= s32(kEventRowsPlayed))
        return;
    for (u32 index = 0; s32(index) < s32(arena.dword(kCarsOrderedCount)); ++index)
    {
        const u32 car = arena.dword(kCarsOrdered + 4 * index);
        const u32 worth = eventWorth(arena, index, car);
        const u32 at = 4 * index + (u32(row) << 6);
        if (s32(worth) > s32(arena.dword(at + kEventRows)))
            arena.setDword(at + kEventRows, worth);
    }
}

/* 0x4bd9d0: the worth a game's event gives a car, the most kept. */
nfs::u32 frontend::raceloop::noteEvent(App* app, u32 worth, u32 index)
{
    Arena arena(app);
    const u32 at = (index & 0xff) << 2;
    if (s32(worth) > s32(arena.dword(at + kPendingEvents)))
        arena.setDword(at + kPendingEvents, worth);
    return worth;
}

/* ---------------------------------------------------------------------------
 * The pointer on a strip of four, and a number in a text: 0x4bd3f0, 0x4be020
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kStripLeft = 0x7497d8, kStripTop = 0x7497dc, kStripRight = 0x7497e0, kStripBottom = 0x7497e4;

}  // namespace

/* 0x4bd3f0: the strip cut 32%, 63%, 72% along; the pointer in the middle of the choice's part. */
nfs::u32 frontend::raceloop::pointerAtChoice(App* app, u32 choice)
{
    Arena arena(app);
    const Float half = floatWord(arena, 0x540178);
    const Float rawY = fp::mul(Float(s32(arena.dword(kStripTop) + arena.dword(kStripBottom))), half);
    const Float right = Float(s32(arena.dword(kStripRight)));
    const float leftEdge = float(Float(s32(arena.dword(kStripLeft))));
    const float rightEdge = float(right);
    const Float width = fp::sub(right, Float(leftEdge));
    const Float at32 = fp::mul(width, doubleAt(arena, 0x540180));
    const Float at63 = fp::mul(width, doubleAt(arena, 0x540188));
    const Float at72 = fp::mul(width, doubleAt(arena, 0x540190));
    const float y = float(rawY);
    const Float left = Float(s32(arena.dword(kStripLeft)));
    const float first = float(fp::add(at32, left));
    const float second = float(fp::add(at63, left));
    const float third = float(fp::add(left, at72));
    // None chosen (past 3) the code keeps x from a slot it never set; simviews keeps the choice 0 to 3.
    float x = 0.0f;
    if (choice <= 3)
    {
        Float sum = 0.0;
        switch (choice)
        {
        case 0:
            sum = fp::add(Float(first), Float(leftEdge));
            break;
        case 1:
            sum = fp::add(Float(second), Float(first));
            break;
        case 2:
            sum = fp::add(Float(third), Float(second));
            break;
        default:
            sum = fp::add(Float(rightEdge), Float(third));
            break;
        }
        x = float(fp::mul(sum, half));
    }
    Arith x87(arena);
    const std::int32_t pointerY = x87.truncated(double(y));
    const std::int32_t pointerX = x87.truncated(double(x));
    return frontend::screen::setPointer(app, u32(pointerX), u32(pointerY));
}

/* 0x4be020: the next number of a text at *cursor, past what is not one and past /comments/:
 * the cursor moved on, and its value back. */
nfs::u32 frontend::raceloop::readNumber(App* app, u32* cursor)
{
    Arena arena(app);
    frontend::raceloading::stopCheck(app);
    u32 at = *cursor;
    std::string digits;
    const auto isNumber = [&](u32 where) {
        return frontend::simviews::isNumberCharacter(app, arena.byte(where));
    };
    while ((isNumber(at) & 0xff) == 0)
    {
        if (arena.byte(at++) == '/')
            while (arena.byte(at++) != '/')
            {
            }
    }
    u32 answer = isNumber(at);
    while ((answer & 0xff) != 0)
    {
        digits += char(arena.byte(at));
        ++at;
        answer = isNumber(at);
    }
    // Ended by the answer's low byte, 0.
    const u32 value = crt::host::atoi(arena.app(), digits.c_str());
    *cursor = at;
    return value;
}

/* ---------------------------------------------------------------------------
 * The views: 0x4be5e0, 0x4bed20 to 0x4bed70, 0x4dbce0
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kMode = 0x55fec4;
constexpr u32 kViewPasses = 0x7cdba8;

/* A view's two rectangles.  The first is what it projects through, the second what it
 * draws into. */
void rectFirst(nfs::App* app, u32 view, u32 x, u32 y, u32 width, u32 height)
{
    frontend::pause::setRectFirst(app, view, x, y, width, height);
}

void rectSecond(nfs::App* app, u32 view, u32 x, u32 y, u32 width, u32 height)
{
    frontend::pause::setRectSecond(app, view, x, y, width, height);
}

}  // namespace

/* 0x4be5e0: all the race's views from the mode's size, the form's mirror among them. */
nfs::u32 frontend::raceloop::viewsLayout(App* app, u32 form)
{
    Arena arena(app);
    u32 x, y, width, height;
    graphics::modeSized(app, arena.dword(kMode), &x, &y, &width, &height);
    if (gameSettings(arena).wideScreen != 0 && gameSettings(arena).playMode != 1)
    {
        // Bars above and below (the port's: any screen's, see letterboxHeight).
        const u32 barred = letterboxHeight(width, height, dividedDown(width << 3, 4));
        const u32 barTop = dividedDown(height - barred, 1);
        rectSecond(app, kViewRace, x, barTop, width, barred);
        rectFirst(app, kViewRace, x, dividedDown(0 - barTop, 1), width, height);
    }
    else
    {
        rectFirst(app, kViewRace, x, y, width, height);
        rectSecond(app, kViewRace, x, y, width, height);
    }
    arena.setDword(kViewPasses, 2);
    const u32 quarter = dividedDown(height, 2), half = dividedDown(height, 1);
    rectFirst(app, kViewUpper, x, y - quarter, width, height);
    rectSecond(app, kViewUpper, x, y, width, half);
    rectFirst(app, kViewLower, x, quarter + y, width, height);
    rectSecond(app, kViewLower, x, half + y, width, half);
    rectFirst(app, kViewUpperHud, x, y - quarter, width, height);
    rectSecond(app, kViewUpperHud, x, y, width, half);
    rectFirst(app, kViewLowerHud, x, quarter + y, width, height);
    rectSecond(app, kViewLowerHud, x, half + y, width, half);

    const u32 at = form * kFormSize;
    const Float h = Float(s32(height));
    const Float top = fp::mul(h, Float(gameSettings(arena).hudAt(at).rects[9].top));
    const Float w = Float(s32(width));
    const Float right = fp::mul(w, Float(gameSettings(arena).hudAt(at).rects[9].right));
    const Float bottom = fp::mul(h, Float(gameSettings(arena).hudAt(at).rects[9].bottom));
    const Float left = fp::mul(w, Float(gameSettings(arena).hudAt(at).rects[9].left));
    Arith x87(arena);
    const u32 leftEdge = u32(x87.truncated(double(left)));
    const u32 rightEdge = u32(x87.truncated(double(right)));
    const u32 mirrorWidth = rightEdge - leftEdge + 1;
    const u32 raise = u32(s32(height * 5) / 60);
    const u32 topEdge = u32(x87.truncated(double(top)));
    const u32 bottomEdge = u32(x87.truncated(double(bottom)));
    rectFirst(app, kViewMirror, leftEdge, topEdge - raise, mirrorWidth, quarter);
    rectSecond(app, kViewMirror, leftEdge, topEdge, mirrorWidth, bottomEdge - topEdge + 1);
    rectFirst(app, kViewMenu, 0, 0, 0x280, 0x1e0);
    rectSecond(app, kViewMenu, 0, 0, 0x280, 0x1e0);
    return frontend::pause::fillViewQuads(app);
}

/* Port (the wide fog change): a race's fog by the distance from the eye, at View Distance Full and,
 * on a view wider than 4:3, at any View Distance (nfs3hp_main.cpp's wideCorrections).  The
 * track ends where a block's centre passes the view's reach, the same distance all round, while the
 * fog goes by depth alone: straight ahead the end lies deep in the fog, but towards the sides of a
 * wide view, where depth is the distance times the cosine of the angle (0.53 at a 20:9 view's edge),
 * the blocks ended in plain sight.  The renderer is handed the projection as it stands ([0x56009c..
 * 0x5600a8]), so the fog it looks up is the distance's; outside a race, or below Full on a view no
 * wider than 4:3, the game's. */
void wideFogProjection(nfs::App* app)
{
    if (raceIsRunning() && wideCorrections(app))
        port::driver::fogProjection(app->getMemory<float>(u32(0x5600a4)), app->getMemory<float>(u32(0x5600a8)),
                                    app->getMemory<float>(u32(0x56009c)), app->getMemory<float>(u32(0x5600a0)));
    else
        port::driver::fogProjection(0.0f, 0.0f, 0.0f, 0.0f);
}

/* 0x4dbce0: the projection a view asks for.  The horizontal half-angle goes through the
 * port's widescreenHalfAngle; the vertical one is 13/16 of what was asked, and through the
 * port's widescreenVertical (Vert+ on a view narrower than 4:3). */
void frontend::raceloop::setProjection(App* app, u32 x, u32 y, u32 width, u32 height, u32 angle,
                                      u32 mirrored)
{
    const u32 asked = dividedDown(angle, 1);
    const u32 vertical = dividedDown(asked + 12 * asked, 4);
    const u32 across = widescreenHalfAngle(app, asked, vertical);
    frontend::moviedisplay::projectionCentre(app, x, y);
    frontend::moviedisplay::projectionViewDegrees(app, across, widescreenVertical(app, asked, vertical), width, height);
    const auto asFloat = [](u32 value) { return bitsOf(float(Float(s32(value)))); };
    // port: the float projection takes the horizontal angle unrounded (widescreenHalfAngleExact)
    frontend::rendercars::setProjection(app, asFloat(x), asFloat(y), asFloat(width), asFloat(height),
                                        bitsOf(widescreenHalfAngleExact(app, asked, vertical)),
                                        bitsOf(widescreenVerticalExact(app, asked, vertical)), mirrored);
    wideFogProjection(app);
}

/* 0x4bed20: a view's projection and clip. */
nfs::u32 frontend::raceloop::useWithProjection(App* app, u32 view, u32 angle, u32 mirrored)
{
    Arena arena(app);
    setProjection(app, arena.dword(view), arena.dword(view + 4), arena.dword(view + 8),
                                           arena.dword(view + 0xc), angle, mirrored);
    return graphics::clipSet(app, arena.dword(view + 0x10), arena.dword(view + 0x14), arena.dword(view + 0x18), arena.dword(view + 0x1c));
}

/* 0x4bed50: only its projection. */
void frontend::raceloop::projectionOnly(App* app, u32 view, u32 angle, u32 mirrored)
{
    Arena arena(app);
    setProjection(app, arena.dword(view), arena.dword(view + 4), arena.dword(view + 8),
                                           arena.dword(view + 0xc), angle, mirrored);
}

/* 0x4bed70: only its clip. */
nfs::u32 frontend::raceloop::useClip(App* app, u32 view)
{
    Arena arena(app);
    return graphics::clipSet(app, arena.dword(view + 0x10), arena.dword(view + 0x14), arena.dword(view + 0x18), arena.dword(view + 0x1c));
}

/* 0x4bc100: the view a player's race HUD is drawn in. */
nfs::u32 frontend::raceloop::viewForHud(App* app, u32 form)
{
    Arena arena(app);
    const u32 view = gameSettings(arena).playMode == 1 ? kViewUpperHud + (arena.dword(form + 4) << 5) : kViewScreen;
    return useClip(app, view);
}

/* 0x4bc130: the view a player's scene is drawn in. */
nfs::u32 frontend::raceloop::viewForScene(App* app, u32 form)
{
    Arena arena(app);
    const u32 view = gameSettings(arena).playMode == 1 ? kViewUpper + (arena.dword(form + 4) << 5) : kViewRace;
    return useClip(app, view);
}

/* 0x4bc620: the frame ended, told whether it is the first under a pause. */
void frontend::raceloop::endFrame(App* app, u32 paused, bool toWindow)
{
    const bool first = paused == 0;
    graphics::frameEnd(app, first, first, toWindow);
}

/* 0x4bc650. */
void frontend::raceloop::textAndCount(App* app)
{
    Arena arena(app);
    collide::raceTextOfFrame(arena.app());
    collide::frameCounted(arena.app());
}

/* 0x4bc820: nothing. */
void frontend::raceloop::nothing(App*)
{
}

/* 0x4bc980. */
void frontend::raceloop::drawStart(App* app)
{
    Arena arena(app);
    s_flipped = false;
    collide::raceStartPrepared(arena.app());
    frontend::rendercars::arenaCreate(app);
}

/* 0x4bc990. */
void frontend::raceloop::drawEnd(App* app)
{
    frontend::rendercars::arenaFree(app);
}

/* 0x4bc9a0. */
void frontend::raceloop::replayModeOff(App* app)
{
    Arena arena(app);
    arena.setDword(kReplayMode, 0);
}

/* ---------------------------------------------------------------------------
 * The end of a race: 0x4c4820, 0x4c4830, 0x4c4d80, 0x4c4de0, 0x4c9d90
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kFormsChanged = 0x7d3694;
constexpr u32 kEndList = 0x7d368c, kEndListB = 0x7d3690;
constexpr u32 kAskedToLeave = 0x7d3698;
constexpr u32 kStopTick = 0x7d36a4, kStopping = 0x7d36a0;

}  // namespace

/* 0x4c4820. */
void frontend::raceloop::saveConfig(App* app)
{
    load::configSaved(app);
}

/* 0x4c4830: everything the race holds, let go. */
nfs::u32 frontend::raceloop::teardown(App* app)
{
    Arena arena(app);
    if (arena.dword(kFormsChanged) != 0)
    {
        ea::moveMemory(app, SETTINGS_ADDRESS(hud), SETTINGS_ADDRESS(hud[6]), 0x1a4);
        arena.setDword(kFormsChanged, 0);
    }
    load::ghostSaved(app);
    controls::forcesStoppedOrActuatorsOff(app);
    frontend::racemain::inputLocksFree(app);
    const u32 list = arena.dword(kEndList);
    if (list != 0)
    {
        frontend::raceloading::listRemove(app, list, u32(frontend::simcameras::RaceTask::CamerasStep), 0);
    }
    raceload::carTasksRemoved(app);
    frontend::rendercars::freePlayerModel(app);
    aiplan::freeSpeeds(arena.app());
    frontend::renderobjects::conesFree(app);
    clearRecords(app);
    // (0x4371c0 is an empty function)
    gamesession::freeLoadedBlock(app);
    frontend::racetick::blockFree(app, arena.dword(kEndListB));
    frontend::racetick::blockFree(app, arena.dword(kEndList));
    replayModeOff(app);
    menulists::waitingBindingPutBack(app);  // port: the race can end with the pause's controls' screen open
    saveConfig(app);
    collide::screenStates(app);
    return 1;
}

/* 0x4c4d80: the race told to stop. */
nfs::u32 frontend::raceloop::stop(App* app)
{
    Arena arena(app);
    graphics::drawingBegun(app, 0, 0);
    const u32 extra = s32(gameSettings(arena).playMode) >= 2 ? 0x20 : 0x10;
    arena.setDword(kStopTick, arena.dword(0x5efdfc) + extra);
    // 0x418610: SNDmastervol's core (0x4e73d0) at 0.  A voice with no pan set takes the angle 0 here, as from
    // every other C++ caller (the original hands on the address of 0x418610's frame; the voices are silent).
    port::setMasterVolume(app, 0);
    arena.setDword(0x560108, 1);
    arena.setDword(kStopping, 1);
    controls::forcesStopped(app);
    return frontend::connect::flushKeys(app, 0x1b);
}

/* 0x4c4de0: whether a player's asked and the race may stop now: past its first ticks, and
 * past 320 of them unless a network holds it. */
nfs::u32 frontend::raceloop::asked(App* app, u32 key)
{
    Arena arena(app);
    if (arena.dword(kAskedToLeave) != 0)
        return 0;
    const s32 tick = s32(arena.dword(kTick));
    if (tick < 0x20)
        return 0;
    if (tick < 0x140 && s32(gameSettings(arena).replayMode) <= 1)
        return 0;
    // Whether it may ask in eax, as the code before leaves it: the key's, or the pressed answer.
    u32 mayAsk = key;
    if (key != 0)
        mayAsk = controls::functionKeyHeld(app, 1, 1);
    if (frontend::racemain::networkHold(app, mayAsk) == 0)
        return 0;
    stop(app);
    return 1;
}

/* 0x4c9d90: the records at 0x7dd850 cleared. */
nfs::u32 frontend::raceloop::clearRecords(App* app)
{
    Arena arena(app);
    return ea::clearBytes(arena.app(), 0x7dd850, 0x280);
}

/* ---------------------------------------------------------------------------
 * Laps and standings: 0x4cdd00 to 0x4ceb50
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kStandings = 0x5612b0;         // the cars by place, first to last
constexpr u32 kRacers = 0x5612f0;

/* The performance summary's times of a car: the speeds reached, how far it took a
 * quarter and a mile. */
constexpr u32 kTimesShown = 0x7f74a0;        // their lines shown: 100 mph, 160 km/h, 60 mph, 100 km/h

/* How far along the road a car is from where its run began, over the line if it must. */
u32 runDistance(const Arena& arena, u32 car, u32 slice, u32 slices, u32 distance)
{
    const u32 start = arena.dword(car + kCarRunSlice);
    if (s32(distance) > s32(start) && s32(slice) > s32(slices - distance) && s32(slice) < s32(slices))
        return magnitude(slice - (start + slices));
    return magnitude(slice - start);
}

/* What the fastest of a lap may be when the car's speed is capped: its stats' top speed,
 * less a tenth a driver's number. */
constexpr u32 kHandicap = 0x5404a4;

/* A random bit under the stats' top speed: rand() / 65536 * 3. */
Float underTopSpeed(const Arena& arena, u32 car, u32 random)
{
    const Float taken = fp::mul(fp::mul(Float(s32(random)), doubleAt(arena, 0x5404a8)), doubleAt(arena, 0x5404b0));
    return fp::sub(floatWord(arena, arena.dword(car + kCarStats) + kStatsTopSpeed), taken);
}

/* A car the race ended before it was home: an order at the line from its pace, and made
 * up times, a bit random, for the laps it did not finish.  The game's own 16-bit random
 * numbers, at 0x554f10. */
constexpr u32 kPaceSeed = 0x554f10, kPaceProduct = 0x554f14, kPaceFactor = 0x554f18;

}  // namespace

/* 0x4cdd30: the qsort's comparison: the cars at *a and *b.  Who is home comes first, the
 * earlier lap among them; then the further on, then who got there first. */
nfs::u32 frontend::raceloop::compareCars(App* app, u32 a, u32 b)
{
    Arena arena(app);
    const u32 first = arena.dword(a), second = arena.dword(b);
    const bool firstHome = (arena.byte(first + kCarFlags) & kFlagRacing) != 0 && arena.dword(first + kCarState) == kStateFinished;
    const bool secondHome = (arena.byte(second + kCarFlags) & kFlagRacing) != 0 && arena.dword(second + kCarState) == kStateFinished;
    if (firstHome && secondHome)
        return s32(arena.dword(second + kCarLapStarted)) > s32(arena.dword(first + kCarLapStarted)) ? u32(-1) : 1;
    if (firstHome)
        return u32(-1);
    if (secondHome)
        return 1;
    const s32 firstOn = s32(arena.dword(first + kCarProgress)), secondOn = s32(arena.dword(second + kCarProgress));
    if (firstOn > secondOn)
        return u32(-1);
    if (firstOn != secondOn)
        return 1;
    return s32(arena.dword(second + kCarProgressTick)) > s32(arena.dword(first + kCarProgressTick)) ? u32(-1) : 1;
}

/* 0x4cde00: the places: those still in it, sorted; 0 for the others. */
void frontend::raceloop::standingsUpdate(App* app)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsPlacedCount)); ++i)
        arena.setDword(arena.dword(kCarsPlaced + 4 * i) + kCarPlace, 0);
    u32 count = 0;
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsPlacedCount)); ++i)
    {
        const u32 car = arena.dword(kCarsPlaced + 4 * i);
        const u8 flags = arena.byte(car + kCarFlags);
        if ((flags & kFlagOut) != 0)
            continue;
        if ((flags & kFlagRacing) != 0 && arena.dword(car + kCarState) == kStateOut)
            continue;
        if ((arena.byte(car + kCarFlags) & kFlagHuman) != 0 && s32(gameSettings(arena).playMode) > 1 && driverGone(arena, car))
            continue;
        arena.setDword(kStandings + 4 * count, car);
        ++count;
    }
    if (count != 0)
    {
        arena.setDword(kRacers, count);
        crt::qsort(arena.app(), kStandings, count, 4, &frontend::raceloop::compareCars);
        count = arena.dword(kRacers);
        for (u32 i = 0; s32(i) < s32(count); ++i)
            arena.setDword(arena.dword(kStandings + 4 * i) + kCarPlace, i + 1);
    }
    arena.setDword(kRacers, count);
}

/* 0x4cdd00: the race's start: the standings emptied, then made. */
void frontend::raceloop::standingsStart(App* app)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsPlacedCount)); ++i)
        arena.setDword(kStandings + 4 * i, 0);
    arena.setDword(kRacers, 0);
    standingsUpdate(app);
}

/* 0x4cded0: a car's place. */
nfs::u32 frontend::raceloop::placeOf(App* app, u32 car)
{
    Arena arena(app);
    return arena.dword(car + kCarPlace);
}

/* 0x4cdee0: how many a place is among. */
nfs::u32 frontend::raceloop::racerCount(App* app)
{
    Arena arena(app);
    return arena.dword(kRacers);
}

/* 0x4cdef0: the car one place ahead of `place` from 2 on, for the first nobody. */
nfs::u32 frontend::raceloop::carInPlace(App* app, u32 place)
{
    Arena arena(app);
    return s32(place) > 1 ? arena.dword(kStandings - 8 + 4 * place) : u32(0);
}

/* 0x4cdf10: the performance summary's times of a car. */
nfs::u32 frontend::raceloop::performanceTimes(App* app, u32 car)
{
    Arena arena(app);
    const u32 slices = arena.dword(kSlicesPerLap);
    bool stopped = false;
    if (arena.byte(car + kCarAtStart) == 1)
    {
        // The speed's size: fchs for what fcom finds negative, the bits themselves otherwise.
        const u32 speedAt = car + kCarSpeed;
        const bool negative = !jumpsBelowOrEqual(fp::compare(0.0, floatWord(arena, speedAt)));
        const float size = negative ? float(-floatWord(arena, speedAt)) : arena.floatAt(speedAt);
        stopped = jumpsBelow(fp::compare(Float(size), floatWord(arena, 0x5404a0)));
    }
    if (stopped)
    {
        for (const u32 time : { kTime60Mph, kTime100Mph, kTimeQuarter, kTimeMile, kTimeLast, kTime100Kmh, kTime160Kmh, kTimeQuarterToo, kTimeMileToo, kTimeEnd })
            arena.setDword(car + time, 0);
        arena.setDword(kTimesShown + 0xc, u32(-1));
        arena.setDword(kTimesShown + 8, u32(-1));
        arena.setDword(kTimesShown + 4, u32(-1));
        arena.setDword(car + kCarRunSlice, arena.dword(car + kCarSlice));
        const u32 tick = arena.dword(kTick);
        arena.setDword(kTimesShown + 0, u32(-1));
        arena.setDword(car + kCarRunTick, tick);
        return tick;
    }
    const auto sinceRun = [&] { return arena.dword(kTick) - arena.dword(car + kCarRunTick); };
    // The speeds' bits, as the game compares them.
    const auto passed = [&](u32 time, s32 speedBits, u32 shownAt) {
        if (s32(arena.dword(car + kCarSpeed)) >= speedBits && arena.dword(car + time) == 0)
        {
            const u32 taken = sinceRun();
            arena.setDword(kTimesShown + shownAt, 0);
            arena.setDword(car + time, taken);
        }
    };
    passed(kTime60Mph, 0x41d651ec, 8);
    passed(kTime100Kmh, 0x41dde76d, 0xc);
    passed(kTime100Mph, 0x42328f5c, 0);
    passed(kTime160Kmh, 0x4231851f, 4);

    const u32 mode = gameSettings(arena).hud[0].speedometerForm;
    const u32 quarter = mode == 1 || mode == 2 ? 0x42 : 0x43;
    const u32 quarterGone = runDistance(arena, car, arena.dword(car + kCarSlice), slices, quarter);
    if (s32(quarterGone) >= s32(quarter) && arena.dword(car + kTimeQuarter) == 0)
        arena.setDword(car + kTimeQuarter, sinceRun());
    if (s32(quarterGone) >= s32(quarter) && arena.dword(car + kTimeQuarterToo) == 0)
        arena.setDword(car + kTimeQuarterToo, sinceRun());

    const u32 modeNow = gameSettings(arena).hud[0].speedometerForm;
    const u32 mile = modeNow == 1 || modeNow == 2 ? 0x10c : 0xa7;
    const u32 mileGone = runDistance(arena, car, arena.dword(car + kCarSlice), slices, mile);
    if (s32(mileGone) >= s32(mile) && arena.dword(car + kTimeMile) == 0)
    {
        const u32 taken = sinceRun();
        arena.setDword(car + kTimeMile, taken);
        if (s32(taken) < 0x580)
            arena.setDword(car + kTimeMile, 0);
    }
    if (s32(mileGone) >= s32(mile) && arena.dword(car + kTimeMileToo) == 0)
    {
        const u32 taken = sinceRun();
        arena.setDword(car + kTimeMileToo, taken);
        if (s32(taken) < 0x400)
            arena.setDword(car + kTimeMileToo, 0);
        return taken;
    }
    return mileGone;
}

/* 0x4ce280: a car's task each tick: its lap's top speed, the lap's end and time, and how far on. */
void frontend::raceloop::carTask(App* app, u32 car)
{
    Arena arena(app);
    const u32 speedAt = car + kCarSpeed;
    const s32 lap = s32(arena.dword(car + kCarLap));
    if (lap < 8)
    {
        const u32 record = car + u32(lap) * 4 + kCarLapSpeeds;
        const u16 beaten = fp::compare(floatWord(arena, speedAt), floatWord(arena, record));
        if (!jumpsBelowOrEqual(beaten))
        {
            if ((arena.byte(car + kCarFlags) & kFlagCapped) == 0)
            {
                arena.setDword(record, arena.dword(speedAt));
            }
            else if (s32(gameSettings(arena).playMode) >= 2)
            {
                // On a network: the same for everyone, by the driver's number.
                const float driver = float(Float(s32(arena.dword(car + kCarDriver))));
                const float less = float(fp::mul(Float(driver), floatWord(arena, kHandicap)));
                const Float top = floatWord(arena, arena.dword(car + kCarStats) + kStatsTopSpeed);
                const float cap = float(fp::sub(top, Float(less)));
                const u16 over = fp::compare(floatWord(arena, speedAt), Float(cap));
                const u32 kept = !jumpsBelowOrEqual(over) ? bitsOf(cap) : arena.dword(speedAt);
                arena.setDword(car + arena.dword(car + kCarLap) * 4 + kCarLapSpeeds, kept);
            }
            else
            {
                const Float cap = underTopSpeed(arena, car, crt::rand(arena.app()));
                const Float speed = floatWord(arena, speedAt);
                const u16 under = fp::compare(cap, speed);
                const Float kept = jumpsBelow(under) ? underTopSpeed(arena, car, crt::rand(arena.app())) : speed;
                arena.setFloat(car + arena.dword(car + kCarLap) * 4 + kCarLapSpeeds, float(kept));
            }
            const u32 now = car + (arena.dword(car + kCarLap) << 2) + kCarLapSpeeds;
            const u16 best = fp::compare(floatWord(arena, now), floatWord(arena, car + kCarTopSpeed));
            if (!jumpsBelowOrEqual(best))
                arena.setDword(car + kCarTopSpeed, arena.dword(now));
        }
    }
    if ((arena.byte(car + kCarFlags) & kFlagRacing) != 0 && arena.dword(car + kCarLapDone) != arena.dword(car + kCarLap)
        && arena.dword(car + kCarState) != kStateFinished)
    {
        // A lap's ended: its time, and how far behind the leader's the same lap.
        arena.setDword(car + arena.dword(car + kCarLap) * 4 + kCarLapTimes, arena.dword(kTick) - arena.dword(car + kCarLapStarted));
        arena.setDword(car + kCarLapStarted, arena.dword(kTick));
        const u32 cars = gameSettings(arena).opponentCount + gameSettings(arena).humanCount;
        u32 leaders = 0;
        for (u32 i = 0; s32(i) < s32(cars); ++i)
        {
            const u32 other = arena.dword(kCarsOrdered + 4 * i);
            if (arena.dword(other + kCarPlace) == 1)
                leaders = arena.dword(other + arena.dword(car + kCarLap) * 4 + kCarLapTimes);
        }
        arena.setDword(car + kCarBehindLeader, arena.dword(car + arena.dword(car + kCarLap) * 4 + kCarLapTimes) - leaders);
        const u32 lapDone = arena.dword(car + kCarLapDone);
        const u32 laps = gameSettings(arena).laps;
        arena.setDword(car + kCarLap, lapDone);
        if (lapDone == laps && (arena.byte(car + kCarFlags) & kFlagOut) == 0 && arena.dword(car + kCarState) != kStateOut)
        {
            // Home.  The lap's start, less the finish's show, is the order at the line.
            arena.setDword(car + kCarProgressTick, arena.dword(kTick));
            const u32 progress = laps * arena.dword(kSlicesPerLap);
            arena.setDword(car + kCarState, kStateFinished);
            arena.setDword(car + kCarLapStarted, arena.dword(car + kCarLapStarted) - 0x200);
            arena.setDword(car + kCarProgress, progress);
        }
    }
    const u8 flags = arena.byte(car + kCarFlags);
    if ((flags & kFlagWinner) != 0 && (flags & kFlagHuman) != 0 && gameSettings(arena).pursuitWinCount == arena.dword(car + kCarSlot)
        && arena.dword(car + kCarState) != kStateFinished)
    {
        arena.setDword(car + kCarProgress, 0);
        const u32 tick = arena.dword(kTick);
        arena.setDword(car + kCarState, kStateFinished);
        arena.setDword(car + kCarProgressTick, tick);
        arena.setDword(car + kCarLapStarted, tick);
    }
    const u32 slice = arena.dword(car + kCarSlice);
    if (slice != arena.dword(car + kCarLastSlice))
    {
        const u32 state = arena.dword(car + kCarState);
        arena.setDword(car + kCarLastSlice, slice);
        if (state != kStateFinished && state != kStateOut)
        {
            arena.setDword(car + kCarProgressTick, arena.dword(kTick));
            const u32 along = gameSettings(arena).backwards != 0 ? arena.dword(kSlicesPerLap) - arena.dword(car + kCarLastSlice)
                                                             : arena.dword(car + kCarLastSlice);
            const u32 progress = (arena.dword(car + kCarLap) - arena.dword(car + kCarLapStart)) * arena.dword(kSlicesPerLap) + along;
            arena.setDword(car + kCarProgress, progress);
        }
    }
}

/* 0x4ce5a0: a car the race ended before it was home: its order at the line and made-up times. */
void frontend::raceloop::estimateRest(App* app, u32 car)
{
    Arena arena(app);
    u32 rest = 0x2a3000;
    const u32 tickOfIt = arena.dword(car + kCarProgressTick);
    if (s32(arena.dword(car + kCarProgress)) > 0 && s32(tickOfIt) > 0x200)
    {
        const u32 slicesInAll = arena.dword(kSlicesPerLap) * gameSettings(arena).laps;
        rest = u32(s32((tickOfIt - 0x200) * slicesInAll) / s32(arena.dword(car + kCarProgress)));
    }
    u32 missing = 0;
    arena.setDword(car + kCarLapStarted, rest);
    for (u32 lap = 0; s32(lap) < s32(gameSettings(arena).laps); ++lap)
    {
        const u32 time = arena.dword(car + lap * 4 + kCarLapTimes);
        rest -= time;
        if (time == 0)
            ++missing;
    }
    if (missing != 0 && s32(rest) > 0)
    {
        for (u32 lap = 0; s32(lap) < s32(gameSettings(arena).laps); ++lap)
        {
            const u32 slot = car + lap * 4;
            if (arena.dword(slot + kCarLapTimes) != 0)
                continue;
            const u32 product = arena.dword(kPaceSeed) * arena.dword(kPaceFactor);
            arena.setDword(kPaceProduct, product);
            arena.setDword(kPaceSeed, product & 0xffff);
            const u32 pick = (arena.dword(kPaceProduct) & 0xffff00) >> 8;
            const u32 share = (u32(s32(rest) / s32(missing * 20)) * pick) >> 16;
            arena.setDword(car + kCarLapStarted, arena.dword(car + kCarLapStarted) + share);
            arena.setDword(slot + kCarLapTimes, u32(s32(rest) / s32(missing)) + share);
        }
    }
    const float reach = float(fp::mul(Float(s32(arena.dword(kSlicesPerLap))), doubleAt(arena, 0x5404b8)));
    arena.setFloat(car + kCarTopSpeed, float(floatWord(arena, car + kCarLapSpeeds)));
    for (u32 lap = 0; s32(lap) < s32(gameSettings(arena).laps); ++lap)
    {
        const u32 slot = car + lap * 4;
        if ((arena.dword(slot + kCarLapSpeeds) & 0x7fffffffu) == 0 && arena.dword(slot + kCarLapTimes) != 0)
        {
            // A lap of no speed known: its average, in the game's units.
            const Float time = Float(s32(arena.dword(slot + kCarLapTimes)));
            arena.setFloat(slot + kCarLapSpeeds, float(fp::div(fp::mul(Float(reach), doubleAt(arena, 0x5404c0)), time)));
        }
        const u16 status = fp::compare(floatWord(arena, car + kCarTopSpeed), floatWord(arena, slot + kCarLapSpeeds));
        if (jumpsBelow(status))
            arena.setDword(car + kCarTopSpeed, arena.dword(slot + kCarLapSpeeds));
    }
}

/* 0x4ce750: the race over: those out told so, those in it 1 or the state asked; then those
 * still racing get their order made up, and 3 when nobody is left running. */
void frontend::raceloop::closeRace(App* app, u32 state)
{
    Arena arena(app);
    bool nobodyRunning = true;
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsAllCount)); ++i)
    {
        const u32 car = arena.dword(kCarsAll + 4 * i);
        if ((arena.byte(car + kCarFlags) & kFlagOut) != 0)
        {
            arena.setDword(car + kCarState, state);
        }
        else if (arena.dword(car + kCarState) != kStateFinished && arena.dword(car + kCarState) != kStateOut)
        {
            arena.setDword(car + kCarState, kStateRunning);
            nobodyRunning = false;
        }
    }
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsRacingCount)); ++i)
    {
        const u32 car = arena.dword(kCarsRacing + 4 * i);
        const u8 flags = arena.byte(car + kCarFlags);
        if ((flags & kFlagGone) != 0)
            continue;
        if (arena.dword(car + kCarState) != kStateFinished)
            estimateRest(app, car);
        const u32 now = arena.dword(car + kCarState);
        if (now == kStateFinished || now == kStateOut)
            continue;
        arena.setDword(car + kCarState, nobodyRunning ? kStateFinished : state);
    }
}

/* 0x4ce800: a list's cars, but those home or out, to a state. */
void frontend::raceloop::setStates(App* app, u32 list, u32 count, u32 state)
{
    Arena arena(app);
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        const u32 car = arena.dword(list + 4 * i);
        const u32 now = arena.dword(car + kCarState);
        if (now != kStateFinished && now != kStateOut)
            arena.setDword(car + kCarState, state);
    }
}

/* 0x4ce840: whether everyone not out is home long enough, or gone from a four-player race. */
nfs::u32 frontend::raceloop::allFinishedKnockout(App* app)
{
    Arena arena(app);
    u32 done = 0, out = 0;
    s32 count = 0;
    for (u32 i = 0; s32(i) < (count = s32(arena.dword(kCarsAllCount))); ++i)
    {
        const u32 car = arena.dword(kCarsAll + 4 * i);
        if ((arena.byte(car + kCarFlags) & kFlagOut) != 0)
        {
            ++out;
            continue;
        }
        if ((arena.byte(car + kCarFlags) & kFlagRacing) != 0 && arena.dword(car + kCarState) == kStateFinished && finishShown(arena, car))
            ++done;
        else if (gameSettings(arena).playMode == 4 && driverGone(arena, car))
            ++done;
    }
    const u32 racing = u32(count) - out;
    return done == racing && s32(racing) > 0 ? 1 : 0;
}

/* 0x4ce8e0: the same, out or not; and the short times cleared when so. */
nfs::u32 frontend::raceloop::allFinishedTimed(App* app)
{
    Arena arena(app);
    u32 done = 0;
    s32 count = 0;
    for (u32 i = 0; s32(i) < (count = s32(arena.dword(kCarsAllCount))); ++i)
    {
        const u32 car = arena.dword(kCarsAll + 4 * i);
        if ((arena.byte(car + kCarFlags) & kFlagRacing) != 0 && arena.dword(car + kCarState) == kStateFinished && finishShown(arena, car))
            ++done;
        else if (gameSettings(arena).playMode == 4 && driverGone(arena, car))
            ++done;
    }
    if (done != u32(count) || count <= 0)
        return 0;
    clearShortTimes(app);
    return 1;
}

/* 0x4ce960: knockout's sides: the chasers all home or gone and the chased too, or the
 * chasers and the computer's home with some chased left, who are then told they are home too. */
nfs::u32 frontend::raceloop::allFinishedSides(App* app)
{
    Arena arena(app);
    const auto homeOrOut = [&](u32 car) {
        const bool racing = (arena.byte(car + kCarFlags) & kFlagRacing) != 0;
        const u32 state = arena.dword(car + kCarState);
        return racing && (state == kStateFinished || state == kStateOut);
    };
    u32 chasing = arena.dword(kCarsChasingCount);
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsChasingCount)); ++i)
    {
        const u32 car = arena.dword(kCarsChasing + 4 * i);
        if (homeOrOut(car) && finishShown(arena, car))
            --chasing;
        else if (gameSettings(arena).playMode == 4 && driverGone(arena, car))
            --chasing;
    }
    u32 computer = arena.dword(kCarsAiCount);
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsAiCount)); ++i)
    {
        const u32 car = arena.dword(kCarsAi + 4 * i);
        if (homeOrOut(car) && finishShown(arena, car))
            --computer;
    }
    u32 chased = arena.dword(kCarsChasedCount);
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsChasedCount)); ++i)
    {
        const u32 car = arena.dword(kCarsChased + 4 * i);
        if (arena.dword(car + kCarState) == kStateFinished && s32(arena.dword(kTick)) > s32(arena.dword(car + kCarProgressTick) + kFinishDelay))
            --chased;
        else if (gameSettings(arena).playMode == 4 && driverGone(arena, car))
            --chased;
    }
    if (chasing == 0 && chased == 0)
        return 1;
    if (chasing == 0 && computer == 0 && chased != 0)
    {
        setStates(app, kCarsChased, arena.dword(kCarsChasedCount), kStateFinished);
        return 1;
    }
    return 0;
}

/* 0x4ceae0: each tick: by the kind of race, whether it has ended; then it is closed. */
void frontend::raceloop::checkRaceEnd(App* app)
{
    Arena arena(app);
    if (arena.dword(kRaceEnded) != 0)
        return;
    u32 ended = 0;
    switch (gameSettings(arena).raceType)
    {
    case 0:
    case 1:
        ended = allFinishedTimed(app);
        break;
    case 2:
        ended = allFinishedKnockout(app);
        break;
    case 3:
        ended = allFinishedSides(app);
        break;
    default:
        break;
    }
    if (ended == 0)
        return;
    arena.setDword(kRaceEnded, 1);
    closeRace(app, kStateFinished);
    if (gameSettings(arena).replayMode == 0)
        arena.setDword(0x7d36b4, 0);
}

/* 0x4ceb50: times too short to be true: gone. */
void frontend::raceloop::clearShortTimes(App* app)
{
    Arena arena(app);
    const auto clearIfShort = [&](u32 car, u32 time, s32 least) {
        const u32 value = arena.dword(car + time);
        if (value != 0 && s32(value) < least)
            arena.setDword(car + time, 0);
    };
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarsAllCount)); ++i)
    {
        const u32 car = arena.dword(kCarsAll + 4 * i);
        clearIfShort(car, kTimeQuarter, 0x2c0);
        clearIfShort(car, kTimeMile, 0x640);
        clearIfShort(car, kTimeQuarterToo, 0x2c0);
        clearIfShort(car, kTimeMileToo, 0x480);
    }
}

/* 0x4d5d10. */
nfs::u32 frontend::raceloop::clearDrawnFlag(App* app)
{
    Arena arena(app);
    if (arena.dword(0x563b30) != 0)
        arena.setDword(0x563b30, 0);
    return 0;
}

}
