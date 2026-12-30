#include "native_controls_queue.h"
#include "native_controls_race.h"
#include "native_frontend_racemain.h"
#include "native_track.h"
#include "native_carstate.h"
#include "game_settings.h"
#include "native_controls_input.h"
#include "native_ea_net.h"
#include "native_ea_threads.h"
#include "native_ea_formats.h"
#include "native_decompiled.h"
#include "port_frames.h"
#include "port_rumble.h"
#include "port_sound_music.h"
#include "native_frontend.h"
#include "native_frontend_connect.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_game.h"
#include "native_frontend_hudelements.h"
#include "native_frontend_hudrecords.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menulists.h"
#include "native_frontend_netsession.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_simeffects.h"
#include "native_frontend_racetick.h"
#include "native_frontend_appwindow.h"
#include "native_raceload.h"
#include "port_snd_sources.h"
#include "port_snd_stream_calls.h"
#include "port_sound_calls.h"
#include "port_sound_effects.h"
#include "native_graphics.h"
#include <game_extended.h>
#include <lib/renderer.h>
#include <SDL3/SDL.h>
#include <nfs3hp.h>
#include <lib/app.h>
#include <lib/timer.h>
#include <optional>

/* The race's main loop and what hangs off it, decompiled:
 *
 *   the loop         0x4c4e40: every pass of the race: the frames' keys against the
 *                    clock, the simulation's frames that are due, what is drawn;
 *   a frame's keys   0x4c4be0 while the pause menu is up, 0x4c4ac0 the developer's
 *                    freeze and step keys under it;
 *   a network race   0x4c55a0: the race held while the machines agree on the frame
 *                    to pick up from;
 *   the set-up       0x4c62a0: what a race loads, a piece at a time, each a place to
 *                    be told to give up; the controls' queues emptied (0x4c63f0) and
 *                    their locks made and freed (0x4c63c0, 0x4c64e0, 0x4c5520,
 *                    0x4c5560, 0x4c7b30, 0x4c7bb0).
 *
 * The state stays in arena memory.  Replays must stay identical to the bit, so the order of
 * the calls is the game's.
 *
 * Each function a typed C++ function in frontend::racemain (native_frontend_racemain.h).  A function of
 * this file or of the menus' calls another as C++; native_frontend_racetick.cpp's and the libraries'
 * typed cores as C++, the race's volumes swapped (0x418840) as
 * native_decompiled.cpp's. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;
using App = nfs::App;

// ---------------------------------------------------------------------------
// The race's state
// ---------------------------------------------------------------------------

constexpr u32 kTicks = 0x5efdf8;            // the system's clock
constexpr u32 kMenuTicks = 0x5efdfc;        // the clock the pause menu is timed by
constexpr u32 kInputFrame = 0x79c4ac;       // the frame the input has reached
constexpr u32 kNextKeysFrame = 0x7d3688;    // the next frame whose keys are read
constexpr u32 kLeaving = 0x7d369c;          // nonzero: the loop ends
constexpr u32 kRestart = 0x7d3698;          // the pause menu asked for the race again
constexpr u32 kPaused = 0x7d36a0;           // the pause menu is up
constexpr u32 kPauseKeysFrom = 0x7d36a4;    // kMenuTicks from when it takes its keys
constexpr u32 kPanelPausedSeen = 0x7d36a8;  // kPanelPaused as last acted on
constexpr u32 kHalfFramesDue = 0x7d36ac;    // how far the simulation may run
constexpr u32 kHalfFrame = 0x7d36b0;        // how far it has
constexpr u32 kEnding = 0x7d36b4;           // how the race was left
constexpr u32 kFramesQueued = 0x560104;     // the frames the race may run
constexpr u32 kQueueStopped = 0x560108;
constexpr u32 kQueueStarting = 0x56010c;
constexpr u32 kSkipDraw = 0x7d3674;         // nonzero: this pass draws nothing
constexpr u32 kNetworkLeaving = 0x7a22dc;   // int16: the game is over for this machine
constexpr u32 kNetworkHost = 0x7a22da;      // int16
constexpr u32 kNetworkPeers = 0x7a22e8;
constexpr u32 kPanelState = 0x7cda58;       // 2 the replay's panel, 4 going into it
constexpr u32 kPanelPaused = 0x7cd948;
constexpr u32 kPanelSpeed = 0x7cd94c;       // 0 to 3
constexpr u32 kPanelCommand = 0x7cd95c;     // 4: what its keys asked is to be acted on
constexpr u32 kCamerasOnly = 0x5600ec;      // 1: this replay frame only moves the cameras
constexpr u32 kMouseClick = 0x55e5ec;       // the buttons, dropped when the mouse moves
constexpr u32 kMouseReleased = 0x55e5ed;    // byte, of them; 2: a click says whom the views follow
constexpr u32 kCommandFlags = 0x55eb2e;     // byte; 0x20: the pause menu over a race that ends
constexpr u32 kMouseX = 0x7d367c, kMouseY = 0x7d3678;
constexpr u32 kLastMouseX = 0x7d36b8, kLastMouseY = 0x7d36bc;
constexpr u32 kSplitLine = 0x7cdb2c;        // from this y down, the second player's half
constexpr u32 kLookBack = 0x79c4a0;         // per player
constexpr u32 kCars = 0x5efac8;             // per player, the car's record
constexpr u32 kCarFlags = 0x200;            // byte; 1: its state counts
constexpr u32 kCarState = 0x2c4;            // 3 and 4: the views do not go to it

// The developer's keys.
constexpr u32 kFrozen = 0x5600fc;
constexpr u32 kSingleStep = 0x55301c, kStepDirection = 0x553020, kStepSaved = 0x7d3670;

// A network race's hold.
constexpr u32 kHoldAsked = 0x7d36c0, kHoldTimeout = 0x7d36c4, kHoldUntil = 0x7d36c8, kHoldLast = 0x7d36cc;
constexpr u32 kHoldBytes = 0x10;            // the four of them
constexpr u32 kHoldEvery = 0x20;            // frames between two
constexpr u32 kHoldPacketBytes = 0xc;
constexpr std::uint8_t kHoldPacketKind = 8;
constexpr u32 kNetworkLock = 0x7d36d8, kNetworkLockMade = 0x560100;

// The controls' queues (native_controls_queue.cpp reads them).
constexpr u32 kQueueLock = 0x560114;
constexpr u32 kQueuePlayers = 8, kPlayerBytes = 0x200, kQueueFrames = 0x80;
constexpr u32 kQueue = 0x7d3714, kQueued = 0x7d4714, kQueueLeads = 0x7d5714, kQueueLag = 0x7d5740;
constexpr u32 kFramesReadyFirst = 4;        // each player's first, ready and empty
constexpr u32 kFramesToRunFirst = 3;

constexpr u32 kCancelled = 0x55e88c;        // the race is given up

// The function keys (kFunctionKey's key; its edge 1: only as it goes down), and scan codes.
constexpr u32 kKeyFreeze = 1;
constexpr u32 kKeyNextCamera = 7, kKeyLastCamera = 8, kKeyViewDistance = 9, kKeyRearView = 0xb;
constexpr u32 kKeyHud0 = 0xc, kKeyHud1 = 0xd, kKeyMapPanes = 0xe, kKeyZoom0 = 0xf, kKeyZoom1 = 0x10;
constexpr u32 kKeySwapVolumes = 0x12, kKeyMute = 0x14, kKeyLookBack = 0x15, kKeySettleCamera = 0x16;
constexpr u32 kKeyLookBack2 = 0x17, kKeySettleCamera2 = 0x18;
constexpr u32 kScanEnter = 0x1c, kScanF1 = 0x3b, kScanF2 = 0x3c, kScanF3 = 0x3d, kScanF4 = 0x3e;
constexpr u32 kFlushAll = 0x1b;             // what the keys' flush (0x451940) is always handed here

/* Another thread's turn with the game, where the game's code offers it. */
void safepoint(nfs::App* app)
{
    app->safepoint();
}

/* The function keys' and keys' cores as C++. */
u32 functionKey(Arena& arena, u32 key, u32 edge)
{
    return controls::functionKeyHeld(arena.app(), key, edge);
}

u32 keyPressed(Arena& arena, u32 key, u32 edge)
{
    return controls::keyDownNow(arena.app(), key, edge);
}

u32 framesTaken(Arena& arena)
{
    return controls::framesTakenCount(arena.app());
}

u32 frameSynced(Arena& arena)
{
    return controls::framesMet(arena.app());
}

/* The keys waiting thrown away (native_frontend_connect.cpp's). */
void flushKeys(Arena& arena)
{
    frontend::connect::flushKeys(arena.app(), kFlushAll);
}

/* The tasks due run (port_snd_stream.cpp's), with nothing. */
void runSystemTasks(Arena& arena)
{
    port::stream::runDueTasks(arena.app(), u32(0));
}

/* The replay panel's keys, and the pause it has of its own (0x4c4f21 to 0x4c4f9b). */
void panelKeys(Arena& arena)
{
    if (arena.dword(kPanelState) != 2 || arena.dword(kPaused) != 0)
        return;
    frontend::simviews::panelKeys(arena.app());
    if (arena.dword(kPanelCommand) != 4)
        return;
    const u32 leaving = arena.dword(kLeaving);
    arena.setDword(kPanelCommand, 0);
    if (leaving != 0 && arena.dword(kPanelPausedSeen) != 0)
    {
        arena.setDword(kPanelPausedSeen, 0);
        port::silenceForMenusOf(arena.app());
        return;
    }
    const u32 panelPaused = arena.dword(kPanelPaused);
    if (panelPaused == arena.dword(kPanelPausedSeen))
        return;
    arena.setDword(kPanelPausedSeen, panelPaused);
    if (panelPaused != 0)
    {
        frontend::simopponents::camerasStep(arena.app());
        port::masterSilentOf(arena.app());
    }
    else
    {
        port::masterBackOf(arena.app());
    }
}

/* The mouse (0x4c5158 to 0x4c5243): a move drops its click, and a click left standing
 * turns the views: over a split screen to the half it is in, otherwise to the player shown. */
void mouseStep(Arena& arena)
{
    // native_controls_input.cpp's: the buttons and the wheel nowhere, the pointer to its two words.
    controls::mouseRead(arena.app(), u32(0), kMouseX, kMouseY, u32(0));
    const u32 mouseX = arena.dword(kMouseX);
    if (mouseX != arena.dword(kLastMouseX) || arena.dword(kLastMouseY) != arena.dword(kMouseY))
    {
        arena.setDword(kLastMouseX, mouseX);
        const u32 mouseY = arena.dword(kMouseY);
        arena.setDword(kMouseClick, 0);
        arena.setDword(kLastMouseY, mouseY);
    }
    u32 half = 0;
    u32 player;
    if (gameSettings(arena).playMode == 1)
    {
        if (s32(arena.dword(kSplitLine)) > s32(arena.dword(kMouseY)))
            player = 0;
        else
        {
            half = 1;
            player = 1;
        }
    }
    else
        player = gameSettings(arena).localPlayer;
    if (player == gameSettings(arena).viewedPlayer || (arena.byte(kMouseReleased) & 2) == 0)
        return;
    const auto carIn = [&](u32 state) {
        const u32 car = arena.dword(kCars + player * 4);
        return (arena.byte(car + kCarFlags) & 1) != 0 && arena.dword(car + kCarState) == state;
    };
    if (carIn(3) || carIn(4))
        return;
    gameSettings(arena).viewedPlayer = player;
    arena.setDword(kMouseClick, 0);
    carstate::camerasAttached(arena.app(), half, player);
    frontend::hudrecords::rebuildView(arena.app(), half);
}

/* One input frame's keys (0x4c4f13 to 0x4c5276); the game's Alt+P, a picture of the screen, is not
 * the port's. */
void frameKeys(Arena& arena)
{
    if (s32(gameSettings(arena).playMode) < 2)
    {
        frontend::raceloop::nothing(arena.app());
    }
    panelKeys(arena);

    if (arena.dword(kLeaving) == 0)
    {
        if (arena.dword(kPaused) != 0)
            frontend::racemain::pauseMenuStep(arena.app());
        else
        {
            frontend::raceloop::asked(arena.app(), 1u);
        }
    }

    if (functionKey(arena, kKeyNextCamera, 0) != 0)
    {
        frontend::simeffects::viewsResize(arena.app(), 1);
    }
    if (functionKey(arena, kKeyLastCamera, 0) != 0)
    {
        frontend::simeffects::viewsResize(arena.app(), u32(-1));
    }

    if (arena.dword(kPaused) != 0)
    {
        if (s32(gameSettings(arena).playMode) <= 1)
            frontend::racemain::raceDebugKeys(arena.app());
    }
    else
    {
        if (functionKey(arena, kKeyViewDistance, 1) != 0)
        {
            track::viewDistanceOnward(arena.app());
        }
        if (functionKey(arena, kKeyHud0, 1) != 0)
        {
            frontend::hudrecords::toggleShown(arena.app(), 0);
        }
        if (functionKey(arena, kKeyHud1, 1) != 0)
        {
            frontend::hudrecords::toggleShown(arena.app(), 1);
        }
        if (functionKey(arena, kKeyMapPanes, 1) != 0)
        {
            frontend::hudelements::stepMapPanes(arena.app());
        }
        if (functionKey(arena, kKeyZoom0, 0) != 0)
        {
            frontend::hudrecords::stepZoom(arena.app(), 0);
        }
        if (functionKey(arena, kKeyZoom1, 0) != 0)
        {
            frontend::hudrecords::stepZoom(arena.app(), 1);
        }
        if (functionKey(arena, kKeyRearView, 1) != 0)
        {
            frontend::hudrecords::toggleRearView(arena.app());
        }
        if (functionKey(arena, kKeyMute, 1) != 0)
        {
            port::musicMuteToggled(arena.app(), 0u);
        }
        if (functionKey(arena, kKeySwapVolumes, 1) != 0)
            decompiled::swapRaceVolumes(arena.app());
        if (functionKey(arena, kKeySettleCamera, 1) != 0 && s32(arena.dword(kPanelState)) < 2)
        {
            carstate::cameraSettled(arena.app(), 0);
        }
        if (gameSettings(arena).playMode == 1 && functionKey(arena, kKeySettleCamera2, 1) != 0
            && s32(arena.dword(kPanelState)) < 2)
            carstate::cameraSettled(arena.app(), 1);
        arena.setDword(kLookBack, functionKey(arena, kKeyLookBack, 0));
        if (gameSettings(arena).playMode == 1)
            arena.setDword(kLookBack + 4, functionKey(arena, kKeyLookBack2, 0));
        mouseStep(arena);
    }
}

/* A tick of the race (native_frontend_racetick.cpp's), the cars and cameras it leaves kept for the frames
 * between ticks (port::frames). */
void runFrame(Arena& arena)
{
    frontend::racetick::raceFrame(arena.app());
    port::frames::ticked(arena.app());
}

/* A frame as the replay's speed has it (0x4c530c to 0x4c5381): at the slowest every
 * fourth half frame runs, at half every second, at full each, at double two at a time;
 * between them only the cameras move. */
void replayFrame(Arena& arena)
{
    const u32 speed = arena.dword(kPanelSpeed);
    const s32 halfFrame = s32(arena.dword(kHalfFrame));
    if ((speed == 0 && halfFrame % 4 == 0) || (speed == 1 && halfFrame % 2 == 0) || speed == 2)
        runFrame(arena);
    else if (speed == 3)
    {
        runFrame(arena);
        runFrame(arena);
    }
    else
    {
        arena.setDword(kCamerasOnly, 1);
        frontend::simopponents::camerasStep(arena.app());
        port::frames::ticked(arena.app(), 0);
    }
}

/* The half frames that are due, run (0x4c52a8 on, to the jump to 0x4c546e). */
void runFrames(nfs::App* app, Arena& arena)
{
    // No tick due: no frame either, unless the frames between ticks are drawn (port::frames).
    if (s32(arena.dword(kHalfFramesDue)) < s32(arena.dword(kHalfFrame)) && !port::frames::drawsBetweenTicks(app))
        arena.setDword(kSkipDraw, 1);

    for (;;)
    {
        safepoint(app);
        if (s32(arena.dword(kHalfFramesDue)) < s32(arena.dword(kHalfFrame)))
            return;
        if (frontend::raceloop::asked(arena.app(), 0u) != 0)
            return;
        if ((arena.byte(kHalfFrame) & 1) == 0)
        {
            controls::queuedFrameTaken(arena.app(), u32(s32(arena.dword(kHalfFrame)) >> 1));
        }

        const u32 panel = arena.dword(kPanelState);
        arena.setDword(kCamerasOnly, 0);
        if (panel == 2)
            replayFrame(arena);
        else if (panel == 4)
        {
            // Into the replay: its frames count from nothing, and this pass draws none.
            port::slotsStoppedOf(arena.app());
            port::sources::sirensReset(arena.app());  // port: their sounds are gone; they begin anew at once
            frontend::gamesession::raceRestart(app);
            port::frames::forget();
            arena.setDword(kFramesQueued, 0);
            arena.setDword(kPanelState, 2);
            arena.setDword(kSkipDraw, 1);
            return;
        }
        else
        {
            frontend::netsession::takeInputsOnTick(app, arena.dword(kHalfFrame));
            runFrame(arena);
            port::rumble::ticked(app);
            if ((arena.byte(kCommandFlags) & 0x20) != 0)
            {
                if (arena.dword(kPaused) == 0 && arena.dword(kLeaving) != 0 && arena.dword(kEnding) == 0)
                {
                    // The race over and the flag on the command line: the pause menu over it.
                    graphics::drawingBegun(arena.app(), 0u, 0u);
                    arena.setDword(kPauseKeysFrom, arena.dword(kMenuTicks) + 0x10);
                    port::masterSilentOf(arena.app());
                    arena.setDword(kQueueStopped, 1);
                    arena.setDword(kPaused, 1);
                    arena.setDword(kLeaving, 0);
                    controls::forcesStopped(arena.app());
                    flushKeys(arena);
                }
            }
            if ((arena.byte(kHalfFrame) & 0x1f) == 0)
            {
                frontend::simcameras::netSendPlace(app, arena.dword(kHalfFrame));
            }
        }
        arena.setDword(kHalfFrame, arena.dword(kHalfFrame) + 1);
    }
}

}

/* 0x4c4ac0: the developer's keys while paused, on one screen or a split one: the
 * freeze key or F1 freezes and frees the race, F3 single steps, F2 and F4 choose the way. */
void frontend::racemain::raceDebugKeys(App* app)
{
    Arena arena(app);
    bool toggle = false;
    if (arena.dword(kFrozen) != 0
        && (functionKey(arena, kKeyFreeze, 1) != 0 || keyPressed(arena, kScanF1, 1) != 0))
    {
        flushKeys(arena);
        toggle = true;
    }
    else if (arena.dword(kFrozen) == 0 && keyPressed(arena, kScanF1, 1) != 0)
        toggle = true;
    if (toggle)
        arena.setDword(kFrozen, arena.dword(kFrozen) == 0 ? 1 : 0);

    if (keyPressed(arena, kScanF3, 1) != 0)
    {
        const u32 stepping = arena.dword(kSingleStep) == 0 ? 1 : 0;
        arena.setDword(kSingleStep, stepping);
        if (stepping != 0)
            arena.setDword(kStepSaved, arena.dword(kStepDirection));
        else
            arena.setDword(kStepDirection, arena.dword(kStepSaved));
    }

    if (keyPressed(arena, kScanF2, 0) != 0)
    {
        arena.setDword(kStepSaved, u32(-1));
        arena.setDword(kStepDirection, u32(-1));
        return;
    }
    if (keyPressed(arena, kScanF4, 0) != 0)
    {
        arena.setDword(kStepSaved, 1);
        arena.setDword(kStepDirection, 1);
    }
    else if (arena.dword(kSingleStep) != 0)
        arena.setDword(kStepDirection, 0);
}

/* 0x4c4be0: the pause menu's turn in a frame, once its time has come and the race is
 * not frozen: its answer 1 goes back to the race, 2 restarts it, 3, 4 and 5 leave it. */
void frontend::racemain::pauseMenuStep(App* app)
{
    Arena arena(app);
    if (s32(arena.dword(kMenuTicks)) < s32(arena.dword(kPauseKeysFrom)) || arena.dword(kFrozen) != 0)
        return;
    // A pass of the pause menu (native_frontend_menulists.cpp's); its result goes in to the vote.
    const u32 shown = frontend::menulists::racePauseMenuFrame(app);
    const u32 answer = frontend::netsession::raceQuitVote(app, shown);
    const auto leave = [&]() {
        frontend::raceloop::clearDrawnFlag(app);
        port::silenceForMenusOf(arena.app());
        arena.setDword(kPaused, 0);
        arena.setDword(kRestart, 0);
        arena.setDword(kLeaving, 1);
        controls::forcesStopped(arena.app());
        frontend::raceloop::closeRace(app, 1);
    };
    switch (answer)
    {
    case 1:
        frontend::raceloop::clearDrawnFlag(app);
        if (arena.dword(kPanelPausedSeen) == 0)
        {
            port::masterBackOf(arena.app());
        }
        arena.setDword(kQueueStopped, 0);
        arena.setDword(kPaused, 0);
        controls::forcesStopped(arena.app());
        controls::functionKeyHeldDown(arena.app(), kKeyFreeze);
        keyPressed(arena, kScanEnter, 1);
        flushKeys(arena);
        break;
    case 2:
        frontend::raceloop::clearDrawnFlag(app);
        port::silenceForRaceOf(arena.app());
        arena.setDword(kPaused, 0);
        arena.setDword(kLeaving, 1);
        arena.setDword(kRestart, 1);
        controls::forcesStopped(arena.app());
        keyPressed(arena, kScanEnter, 1);
        break;
    case 3:
        leave();
        if (gameSettings(arena).replayMode == 0)
            arena.setDword(kEnding, 0);
        break;
    case 4:
        leave();
        if (gameSettings(arena).replayMode == 0)
            arena.setDword(kEnding, 2);
        break;
    case 5:
        leave();
        arena.setDword(kEnding, 1);
        break;
    default:
        break;
    }
}

/* 0x4c4e40: the race, every pass of it, until it is over. */
void frontend::racemain::runRaceLoop(App* app)
{
    Arena arena(app);
    port::frames::forget();
    /* port: the clock's first tick waited for, up to a second of it running.  Before the first the code left the
     * game for good, and with the app in the background as the race loads the clock stands still; back again, it
     * takes up to a tick more. */
    for (int waited = 0; s32(arena.dword(kTicks)) <= 0 && waited < 1000;)
    {
        const bool suspended = nfs::timeSuspended();
        app->unlockContext();
        SDL_Delay(suspended ? 50 : 1);
        app->lockContext();
        safepoint(app);
        if (!suspended)
            ++waited;
    }
    u32 lastTicks = arena.dword(kTicks) + 10000;
    runSystemTasks(arena);
    u32 lastDue = 0;
    // It does not come back.
    if (s32(arena.dword(kTicks)) <= 0)
    {
        frontend::ealibrary::exitGameNow(arena.app());
    }
    const u32 firstFrame = arena.dword(kInputFrame);
    arena.setDword(kNextKeysFrame, firstFrame);
    frontend::eadisplay::bitmapDrawToScreen(app);

    /* port: a pass that ran no half frame and drew nothing sleeps a millisecond before the next,
     * where the PC's loop went straight round.  Going round asked the clock some 9000 times a
     * second between ticks and kept the phone's biggest core from its rest; a millisecond is a
     * sixteenth of a tick, less than a slow PC's pass took.  With the app in the background the clock
     * stands still, and there is nothing to look for more often than every 50 ms. */
    bool idle = false;
    for (;;)
    {
        app->unlockContext();
        const Uint64 slept = idle ? SDL_GetTicksNS() : 0;
        SDL_Delay(nfs::timeSuspended() ? 50 : idle ? 1 : 0);
        if (idle)
            nfs::Renderer::idled(SDL_GetTicksNS() - slept);
        app->lockContext();
        safepoint(app);
        port::frames::passBegins();
        nfs::Tape::s_race.rewind();  // port: nothing worked out in the last pass is still held
        if (arena.dword(kLeaving) != 0)
            break;

        // How far the simulation may run: the frames queued, and half a frame more
        // each pass the clock moved further than they did.
        runSystemTasks(arena);
        arena.setDword(kHalfFramesDue, arena.dword(kFramesQueued) * 2);
        const u32 ticks = arena.dword(kTicks);
        if (s32(ticks - lastTicks) > s32(arena.dword(kHalfFramesDue) - lastDue))
            arena.setDword(kHalfFramesDue, arena.dword(kHalfFramesDue) + 1);
        lastTicks = ticks;
        lastDue = arena.dword(kHalfFramesDue);

        // Each input frame's keys, those of at most 16 behind.
        arena.setDword(kSkipDraw, 0);
        if (s32(arena.dword(kInputFrame) - arena.dword(kNextKeysFrame)) > 0x10)
            arena.setDword(kNextKeysFrame, arena.dword(kInputFrame));
        for (;;)
        {
            safepoint(app);
            if (s32(arena.dword(kInputFrame)) < s32(arena.dword(kNextKeysFrame)) || arena.dword(kLeaving) != 0)
                break;
            frameKeys(arena);
            arena.setDword(kNextKeysFrame, arena.dword(kNextKeysFrame) + 1);
        }

        const u32 halfFrameBefore = arena.dword(kHalfFrame);
        if (arena.dword(kPaused) != 0 || arena.dword(kPanelPausedSeen) != 0 || arena.dword(kLeaving) != 0)
        {
            port::frames::forget();
            frontend::simopponents::camerasStep(app);
        }
        else
            runFrames(app, arena);

        idle = arena.dword(kSkipDraw) != 0 && arena.dword(kHalfFrame) == halfFrameBefore;
        if (arena.dword(kSkipDraw) == 0)
        {
            const port::frames::Between between(app, arena.dword(kPaused) != 0);
            frontend::raceloop::pauseDraw(app, arena.dword(kPaused));
        }
        else if (idle)
            frontend::raceloop::frameShown(app);  // port: nothing else to do before the next tick
        if (gameSettings(arena).playMode == 4 && s32(gameSettings(arena).replayMode) <= 1 && gameSettings(arena).localPlayer == 0)
        {
            frontend::netsession::dropGone(app);
        }

        if (arena.word(kNetworkLeaving) != 0)
        {
            if (s32(gameSettings(arena).replayMode) <= 1)
            {
                arena.setDword(kQueueStarting, 1);
                arena.setDword(kQueueStopped, 1);
            }
            frontend::raceloop::closeRace(app, 1);
            arena.setDword(kLeaving, 1);
        }
    }

    if (s32(gameSettings(arena).replayMode) > 1)
        return;
    arena.setDword(kQueueStarting, 1);
    arena.setDword(kQueueStopped, 1);
}

/* 0x4c5520: the network's lock made. */
void frontend::racemain::networkLockMake(App* app)
{
    Arena arena(app);
    const u32 lock = ea::newLock(app);
    arena.setDword(kNetworkLock, lock);
    arena.setDword(kNetworkLockMade, 1);
}

/* 0x4c5540: a network race's hold forgotten. */
void frontend::racemain::holdClear(App* app)
{
    Arena arena(app);
    ea::clearBytes(app, kHoldAsked, kHoldBytes);
    arena.setDword(kHoldLast, kHoldEvery);
}

/* 0x4c5560: the network's lock freed at the race's end, and the connection put back
 * when the game is over for this machine or the race was left that way. */
void frontend::racemain::networkLockFree(App* app)
{
    Arena arena(app);
    frontend::netsession::barrier(app, 0x78, 7);
    const u32 lock = arena.dword(kNetworkLock);
    arena.setDword(kNetworkLockMade, 0);
    ea::lockFreed(app, lock);
    if (arena.word(kNetworkLeaving) != 0 || arena.dword(kEnding) == 1)
    {
        ea::connectionsRestored(app);
    }
}

/* 0x4c55a0: a network race's hold, for the machines to agree on a frame to pick up
 * from.  With `mayAsk` nonzero, kHoldEvery frames after the last, it is asked for: the host
 * says the frame, the others ask it.  1 once that frame's input has been taken, and
 * the race goes on; 0 meanwhile; `mayAsk` back when not a network race. */
nfs::u32 frontend::racemain::networkHold(App* app, u32 mayAsk)
{
    Arena arena(app);
    const u32 mode = gameSettings(arena).playMode;
    if (mode == 0 || mode == 1 || s32(gameSettings(arena).replayMode) > 1)
        return mayAsk;

    if (mayAsk != 0 && arena.dword(kHoldUntil) == 0 && arena.dword(kHoldAsked) == 0)
    {
        const u32 next = arena.dword(kHoldLast) + kHoldEvery;
        if (s32(next) < s32(framesTaken(arena)))
        {
            // The packet: its kind, a word of nothing, the frame.
            constexpr u32 kPacketFrame = 8;
            std::uint8_t packet[0x24] = {};
            packet[0] = kHoldPacketKind;
            if (arena.word(kNetworkHost) == 0)
            {
                arena.setDword(kHoldAsked, 1);
                ea::host::packetSent(app, kNetworkPeers, packet, kHoldPacketBytes);
            }
            else
            {
                fe::enterLock(arena, arena.dword(kNetworkLock));
                const u32 frameNow = frameSynced(arena);
                arena.setDword(kHoldUntil, frameNow);
                std::memcpy(packet + kPacketFrame, &frameNow, sizeof frameNow);
                arena.setDword(kHoldAsked, 1);
                ea::host::packetSent(app, u32(0), packet, kHoldPacketBytes);
                fe::leaveLock(arena, arena.dword(kNetworkLock));
            }
        }
    }

    if (arena.dword(kHoldAsked) == 0 || arena.dword(kHoldUntil) == 0)
        return u32(0);
    const u32 taken = framesTaken(arena);
    const u32 until = arena.dword(kHoldUntil);
    if (s32(taken) < s32(until))
        return u32(0);

    arena.setDword(kHoldLast, until);
    arena.setDword(kQueueStopped, 1);
    arena.setDword(kHoldTimeout, 0);
    frontend::netsession::barrier(app, 0x1e, 8);
    raceload::messagesCleared(arena.app());
    arena.setDword(kHoldUntil, 0);
    arena.setDword(kHoldAsked, 0);
    for (;;)
    {
        safepoint(app);
        if (ea::hookedKey(arena.app()) == 0)
            break;
        runSystemTasks(arena);
    }
    return u32(1);
}

/* 0x4c62a0: what a race needs before its first frame, a piece at a time with the
 * system's messages looked at between them.  1 when the race is given up, as it is at
 * once when a network game is over for this machine. */
nfs::u32 frontend::racemain::raceSetUp(App* app)
{
    Arena arena(app);
    const u32 mode = gameSettings(arena).playMode;
    if (mode != 0 && mode != 1 && arena.word(kNetworkLeaving) != 0)
    {
        arena.setDword(kCancelled, 1);
        return u32(1);
    }
    const auto cancelled = [&]() {
        frontend::raceloading::stopCheck(app);
        return arena.dword(kCancelled) != 0;
    };
    port::musicStreamEndOf(app);
    frontend::raceloading::stopCheck(app);
    port::musicStreamOf(app, 100u);
    if (cancelled())
        return u32(1);
    raceload::controlsTickStarted(app);
    if (cancelled())
        return u32(1);
    port::raceBanksLoaded(app);
    if (cancelled())
        return u32(1);
    frontend::simcameras::raceOpen(app);
    if (cancelled())
        return u32(1);
    frontend::simcameras::raceLeaveTasks(app);
    if (cancelled())
        return u32(1);
    frontend::appwindow::freeKeptBlock(app);
    if (cancelled())
        return u32(1);
    if (s32(gameSettings(arena).playMode) > 1)
    {
        graphics::waitMessage(app);
    }
    inputLocksMake(app);
    if (cancelled())
        return u32(1);
    return u32(0);
}

/* 0x4c63c0: the input's locks made, the queue held stopped; not for a replay. */
void frontend::racemain::inputLocksMake(App* app)
{
    Arena arena(app);
    if (s32(gameSettings(arena).replayMode) > 1)
        return;
    arena.setDword(kQueueStopped, 1);
    arena.setDword(kQueueStarting, 1);
    queueLockMake(app);
    networkLockMake(app);
    controls::queueDelaysSet(arena.app());
}

/* 0x4c63f0: the controls' queues back to their start: each player's first frames
 * ready and empty, the rest not, and the first frames allowed to run. */
void frontend::racemain::inputReset(App* app)
{
    Arena arena(app);
    if (s32(gameSettings(arena).replayMode) > 1)
    {
        arena.setDword(kFramesQueued, 0);
        return;
    }
    arena.setDword(kQueueStopped, 1);
    arena.setDword(kQueueStarting, 1);
    frontend::netsession::barrier(app, 0x5a, 5);
    frontend::racetick::queuesClear(app);
    for (u32 player = 0; player < kQueuePlayers; ++player)
    {
        for (u32 queued = 0; queued < kQueueFrames; ++queued)
        {
            safepoint(app);
            arena.setDword(kQueued + player * kPlayerBytes + queued * 4, queued < kFramesReadyFirst ? 1 : 0);
            arena.setDword(kQueue + player * kPlayerBytes + queued * 4, 0);
        }
        arena.setDword(kQueueLeads + (player + 1) * 4, kFramesReadyFirst);
    }
    arena.setDword(kQueueLeads, 0);
    arena.setDword(kFramesQueued, kFramesToRunFirst);
    holdClear(app);
    arena.setByte(kQueueLag, 0);
    arena.setDword(kQueueStarting, 0);
    frontend::netsession::barrier(app, 0x3c, 6);
    arena.setDword(kQueueStopped, 0);
}

/* 0x4c64e0: the input's locks freed, unless the race was given up or is a replay. */
void frontend::racemain::inputLocksFree(App* app)
{
    Arena arena(app);
    if (arena.dword(kCancelled) != 0 || s32(gameSettings(arena).replayMode) > 1)
        return;
    arena.setDword(kQueueStopped, 1);
    arena.setDword(kQueueStarting, 1);
    queueLockFree(app);
    networkLockFree(app);
}

/* 0x4c7b30: the queue's lock made, once. */
void frontend::racemain::queueLockMake(App* app)
{
    Arena arena(app);
    if (arena.dword(kQueueLock) != 0)
        return;
    const u32 lock = ea::newLock(app);
    arena.setDword(kQueueLock, lock);
}

/* 0x4c7bb0: the queue's lock freed. */
void frontend::racemain::queueLockFree(App* app)
{
    Arena arena(app);
    ea::lockFreed(app, arena.dword(kQueueLock));
    arena.setDword(kQueueLock, 0);
}

}
