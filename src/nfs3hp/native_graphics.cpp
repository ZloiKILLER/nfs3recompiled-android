#include "game_settings.h"
#include "screen_shapes.h"
#include "native_carstate.h"
#include "native_collide.h"
#include "native_controls_input.h"
#include "native_controls_race.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_draw.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_hudlayout.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menulists.h"
#include "native_frontend_menuresults.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_menustart.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_pause.h"
#include "native_frontend_renderhud.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simeffects.h"
#include "native_frontend_racetick.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_appwindow.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_graphics.h"
#include "native_load_cardb.h"
#include "native_load_saves.h"
#include "native_raceload.h"
#include "native_track.h"
#include "crt.h"
#include "port_lists.h"
#include "port_menus.h"
#include "port_shapes.h"
#include "port_snd_stream_calls.h"
#include "port_sound_music.h"
#include "port_sound_speech.h"
#include "port_text.h"
#include "diag_hooks.h"
#include "thrash.h"
#include "port_thrash.h"
#include "os_system.h"
#include "native_render.h"
#include "native_vertices.h"
#include "native_frontend_hudrecords.h"
#include "native_frontend_connect.h"

#include <SDL3/SDL.h>
#include <lib/gamepad.h>
#include <lib/timer.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>

/* The game's graphics that were still the game's code: what drives the THRASH
 * driver itself (voodoo2a, the port's own in port_thrash.cpp) -- its states,
 * the frame and the window, the textures, the screen modes -- one function at
 * a time, each where the game's code was.  The addresses of decompiled.json named in "graphics" are
 * bound to the functions of those names here (DECOMPILED_NATIVES), and the game's code calls them
 * by name.
 *
 * Each is a typed function of its own (a core): its inputs are its
 * parameters, its results its return value -- the value the game's code
 * leaves among them where a caller reads it, worked out from what the code's
 * last calls give back.  The
 * cores call one another, and
 * the other typed files' functions their headers declare, as
 * C++ with explicit arguments; the driver's functions as C++ of the port's
 * driver (port_thrash.h).  Locals are C++'s; only those a
 * callee of another file still takes by address in the game's memory stay in
 * the arena as the code's frame has them (arena::Locals), each one said
 * where it is. */
namespace nfs3hp
{
namespace graphics
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;

u16 half(nfs::App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

void putHalf(nfs::App* app, u32 address, u16 value)
{
    app->getMemory<u16>(address) = value;
}

using App = nfs::App;

/* 0x401010, the game's Error (ea::error, native_game.h): its text pushed where the game's call
 * pushes it (cdecl), so the frame whose pointers Error's code hands what it calls lies where its code
 * has it.  It reads no register: the ones it hands its hooks (the driver's and the screen's closing,
 * the timer's stop) none of them reads, and what it leaves the callers here do not read. */
void error(App* app, u32 text)
{
    ea::error(app, text, arena::Words({}));
}

// The driver's flags (0x4b6020): 1 << its type, a word.  0x06 the software
// renderers, 0x180 PowerVR's.
constexpr u32 kDriverFlags = 0x7a3a58;
constexpr u16 kDriverSoftware = 0x06, kDriverPowerVr = 0x180;

}  // namespace

/* ---- The render states, each sent to the driver only as it changes ---- */

// The last value sent of each state that is kept (native_render.cpp's
// [0x554e54] and [0x554e58] among them).
constexpr u32 kKeptTexture = 0x554e54;        // thrash::kStateTexture
constexpr u32 kKeptBlend = 0x554e58;          // thrash::kStateBlend
constexpr u32 kKeptFog = 0x554e5c;            // thrash::kStateFog; negative: never sent again
constexpr u32 kKeptTextureAddress = 0x554e60; // thrash::kStateTextureAddress
constexpr u32 kKeptDepth = 0x554e64;          // thrash::kStateDepth
constexpr u32 kKeptFogDensity = 0x554e68;     // thrash::kStateFogDensity
constexpr u32 kKeptFogColour = 0x554e6c;      // thrash::kStateFogColour

/* What 0x431900 comes to: its answer -- the driver's (the first's, of two), or 1 for a state not
 * sent -- and the last answer the driver gave, or the caller's `answerIfUnsent` when none was sent. */
struct StateSet
{
    u32 answer, lastAnswer;
};

/* 0x431900's core: render state `state` set to `value` through THRASH_setstate; `answerIfUnsent` is
 * what comes back as the last answer when no state is sent.
 * The texture, the blending, the fog, the texture's addressing and the depth test are sent only when
 * they change; a new fog density or colour sends the fog's own state again after it, unless that is
 * negative.  Every other state is sent as it comes.
 * port: what is kept is the drawing's own, and changes only once the lists before it are drawn: a car's
 * list still to be drawn would take the blending for off already, and be laid on the picture as light. */
StateSet stateSet(App* app, u32 state, u32 value, u32 answerIfUnsent)
{
    port::lists::finish();
    u32 lastAnswer = answerIfUnsent;
    // THRASH_setstate, its answer the last one.
    auto send = [&](u32 which, u32 to) { lastAnswer = port::driver::setState(app, which, to); };
    // A kept state: sent if it changed.
    auto kept = [&](u32 keptAt) -> StateSet {
        if (value == at(app, keptAt))
            return StateSet{1, lastAnswer};
        put(app, keptAt, value);
        send(state, value);
        return StateSet{lastAnswer, lastAnswer};
    };
    // A fog density or colour, kept, then the fog's own state again when it is not negative.
    auto keptThenFog = [&](u32 keptAt) -> StateSet {
        if (value == at(app, keptAt))
            return StateSet{1, lastAnswer};
        put(app, keptAt, value);
        send(state, value);
        const u32 answer = lastAnswer;
        const u32 fog = at(app, kKeptFog);
        if (s32(fog) < 0)
            return StateSet{answer, lastAnswer};
        send(thrash::kStateFog, fog);
        return StateSet{answer, lastAnswer};
    };
    switch (state)
    {
    case thrash::kStateTexture:
        return kept(kKeptTexture);
    case thrash::kStateDepth:
        return kept(kKeptDepth);
    case thrash::kStateTextureAddress:
        return kept(kKeptTextureAddress);
    case thrash::kStateFogDensity:
        return keptThenFog(kKeptFogDensity);
    case thrash::kStateFogColour:
        return keptThenFog(kKeptFogColour);
    case thrash::kStateFog:
        return kept(kKeptFog);
    case thrash::kStateBlend:
        return kept(kKeptBlend);
    default:
        send(state, value);
        return StateSet{lastAnswer, lastAnswer};
    }
}

/* What the driver answers to `state` set to `value`, sent or not: 1 for one it takes, 0 for a state it does not
 * have; nothing for those not told here, where it depends. */
std::optional<u32> answerKnown(u32 state, u32 value)
{
    const auto taken = [](bool is) { return is ? std::optional<u32>(1) : std::nullopt; };
    switch (state)
    {
    case thrash::kStateTexture:
    case thrash::kStateClearColour:
    case thrash::kStateTextureAddress:
    case thrash::kStateTextureFilter:
        return 1;
    case thrash::kStateDepth:
        return taken(value == thrash::kDepthOff || value == thrash::kDepthZ || value == thrash::kDepthW);
    case thrash::kStateBlend:
        return taken(value == thrash::kBlendSourceAlpha || value == thrash::kBlendSourceAlphaOne
                     || value == thrash::kBlendZeroInverseSourceAlpha
                     || value == thrash::kBlendDestinationColourZero);
    case 0x2bf:  // softtria's, around its text and pictures
        return 0;
    default:
        return std::nullopt;
    }
}

/* stateSet as the game's code calls 0x431900, its answer (the driver's, 1 for one not sent) back: at once for a
 * state that waits its turn among the lists, when the answer is known.
 * (The last answer is not read here: 0 for the unsent one.) */
u32 stateAnswer(App* app, u32 state, u32 value)
{
    if (port::lists::behind())
    {
        if (const std::optional<u32> answer = answerKnown(state, value))
        {
            sendState(app, state, value);
            return *answer;
        }
    }
    return stateSet(app, state, value, 0).answer;
}

/* stateSet for those that take no answer: in its place among the lists still to be drawn, if there are any. */
void sendState(App* app, u32 state, u32 value)
{
    if (port::lists::behind())
        port::lists::post(app, [](App* its, const u32* words) { stateSet(its, words[0], words[1], 0); },
                          {state, value});
    else
        stateSet(app, state, value, 0);
}

/* ---- The frame ---- */

/* 0x434a00's core: a frame ended: the window taken (THRASH_window 2) but on PowerVR, the picture
 * flushed if `flush`, flipped if `flip`, the window again, and but on PowerVR the window cleared. */
void frameEnd(App* app, bool flip, bool flush, bool toWindow)
{
    const bool powerVr = half(app, kDriverFlags) & kDriverPowerVr;
    if (!powerVr)
        port::driver::window(app, 2);
    if (flush)
        port::driver::flushWindow(app);
    if (flip)
        port::driver::pageFlip(app);
    if (!powerVr)
        port::driver::window(app, 2);
    if (!powerVr)
        port::driver::clearWindow(app, toWindow);
}

void frameFlipped(App* app)
{
    if ((half(app, kDriverFlags) & kDriverPowerVr) == 0)
        port::driver::window(app, 2);
    port::driver::flushWindow(app);
    port::driver::pageFlip(app);
}

/* 0x434b20's core: the driver waited for (THRASH_sync 0) and the window taken (THRASH_window 2). */
void windowSynced(App* app)
{
    port::driver::sync(app, 0);
    port::driver::window(app, 2);
}

/* The picture flushed and flipped (THRASH_flushwindow, THRASH_pageflip). */
void flushFlip(App* app)
{
    port::driver::flushWindow(app);
    port::driver::pageFlip(app);
}

/* 0x5244e0's core: THRASH_idle. */
void driverIdled(App* app)
{
    port::driver::idle(app);
}

/* ---- Clearing and flipping ---- */

constexpr u32 kDriverOnCard = 0x7a3a60;      // the z-buffer: 1 (0x4b59c0), 0 when turned off (0x431b40)
constexpr u16 kDriverSofttria = 0x02;        // kDriverFlags' bit for softtria

/* 0x4d5c90's core: the window cleared with the depth test as the driver has it, and the depth test
 * off after.  The last state's answer, and the last answer of the driver: that state's, or
 * THRASH_clearwindow's when it is not sent. */
StateSet depthCleared(App* app)
{
    sendState(app, thrash::kStateDepth, at(app, kDriverOnCard));
    const u32 cleared = port::driver::clearWindow(app);
    return stateSet(app, thrash::kStateDepth, 0, cleared);
}

constexpr u32 kDrawingBegun = 0x563b30;      // set by beginDrawing, once

/* 0x4d5cc0's core: drawing begun, once: the textures reset first (0x4d5c40, every texture let go
 * of) if `reset`; then each buffer (THRASH_window 2, then 1) cleared if `clear`. */
void drawingBegun(App* app, u32 reset, u32 clear)
{
    if (at(app, kDrawingBegun) != 0)
        return;
    put(app, kDrawingBegun, 1);
    if (reset != 0)
        port::shapes::texturesLetGo(app);
    for (const u32 buffer : {2u, 1u})
    {
        port::driver::window(app, buffer);
        if (clear != 0)
            depthCleared(app);
    }
}

/* 0x4d5d30's core: both buffers cleared: the window taken, then twice cleared, flushed and flipped.
 * The driver's last answer of the last clearing (the flips leave it). */
u32 clearedTwice(App* app)
{
    port::driver::window(app, 2);
    u32 lastAnswer = 0;
    for (int i = 0; i < 2; ++i)
    {
        const StateSet cleared = depthCleared(app);
        flushFlip(app);
        lastAnswer = cleared.lastAnswer;
    }
    return lastAnswer;
}

void clearTwice(App* app)
{
    clearedTwice(app);
}

/* 0x4d5d70's core: both buffers cleared, then the textures reset; the clearing's last answer
 * (the reset leaves it). */
u32 clearedTwiceAndReset(App* app)
{
    const u32 lastAnswer = clearedTwice(app);
    port::shapes::texturesLetGo(app);
    return lastAnswer;
}

void clearTwiceAndReset(App* app)
{
    clearedTwiceAndReset(app);
}

/* 0x4d9120's core: the window taken (THRASH_window 2) and cleared. */
void windowTakenAndCleared(App* app)
{
    port::driver::window(app, 2);
    depthCleared(app);
}

constexpr u32 kTicks = 0x79c1a4;             // the game's clock (native_frontend_loop.cpp's)
constexpr u32 kLastFlipTick = 0x56415c;      // the clock at the last flipAndWaitFrames

/* 0x4d9140's core: the picture flushed and flipped, then waited (0x4c9860, port::descriptionServed)
 * until the clock is two ticks past the last flip's, which it is kept as.  port: asleep between two looks at
 * the clock, where the PC's loop went straight round and kept a core busy -- a millisecond, an eighth of a
 * tick, or longer with the app in the background, where the clock stands still. */
void flipAndWait(App* app)
{
    flushFlip(app);
    u32 now = at(app, kTicks);
    u32 until = at(app, kLastFlipTick) + 2;
    while (s32(until) > s32(now))
    {
        now = at(app, kTicks);
        port::descriptionServed(app);
        until = at(app, kLastFlipTick) + 2;
        if (s32(until) > s32(now))
            ea::sleepFor(app, nfs::timeSuspended() ? 50 : 1);
    }
    put(app, kLastFlipTick, now);
}

/* ---- Drawn whole ---- */

/* A rectangle's four corners (0x20 bytes each: x, y as floats, the colour at
 * +0x10), and drawFlatRectangle's. */
constexpr u32 kRectCorners = 0x5599a0;
constexpr u32 kCornerBytes = 0x20, kCornerColour = 0x10;

void putFloat(App* app, u32 address, float value)
{
    app->getMemory<float>(address) = value;
}

float floatAt(App* app, u32 address)
{
    return app->getMemory<float>(address);
}

u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* 0x459350's core: a rectangle drawn flat, untextured, between corners (left, top) and (right,
 * bottom), `colour` at each: its corners clockwise from the first, the texture off, THRASH_drawquad.
 * What THRASH_drawquad gives back (0, for voodoo2a's). */
u32 flatRectangle(App* app, s32 left, s32 top, s32 right, s32 bottom, u32 colour)
{
    const auto corner = [](u32 n) { return kRectCorners + n * kCornerBytes; };
    for (u32 n = 3; n < 4; --n)
        put(app, corner(n) + kCornerColour, colour);
    // Each fild and fstp: the integer as a float, rounded as C++ rounds it.
    putFloat(app, corner(0), float(left));
    putFloat(app, corner(1), float(right));
    putFloat(app, corner(0) + 4, float(top));
    putFloat(app, corner(2) + 4, float(bottom));
    putFloat(app, corner(2), floatAt(app, corner(1)));
    putFloat(app, corner(3), floatAt(app, corner(0)));
    putFloat(app, corner(1) + 4, floatAt(app, corner(0) + 4));
    putFloat(app, corner(3) + 4, floatAt(app, corner(2) + 4));
    stateSet(app, thrash::kStateTexture, 0, 0);
    port::driver::drawQuad(app, corner(0), corner(1), corner(2), corner(3));
    return 0;
}

/* The picture drawn whole on the screen: its four corners and the mesh that
 * makes them one quad. */
constexpr u32 kPictureCorners = 0x55e60c, kPictureMesh = 0x55e68c;

/* 0x49c570's core: a frame of one picture, `texture`, over the whole screen: the window taken and
 * cleared, the picture drawn, flushed, flipped, waited for; then the game's messages seen to
 * (ea::waitKey, 0x4f0120).  THRASH_sync's answer. */
u32 picture(App* app, u32 texture)
{
    port::driver::window(app, 2);
    port::driver::clearWindow(app);
    port::driver::setTexture(app, texture);
    port::driver::drawQuadMesh(app, 1, kPictureCorners, kPictureMesh);
    flushFlip(app);
    const u32 synced = port::driver::sync(app, 0);
    ea::waitKey(app);
    return synced;
}

u32 textureFormat(App* app);

/* 0x49c600's core: a texture allocated (THRASH_talloc) of `width` and `height` in the format
 * textureFormat gives.  Its handle. */
u32 textureHandle(App* app, u32 width, u32 height)
{
    const u32 format = textureFormat(app);
    return port::driver::tAlloc(app, width, height, format, 0, 0);
}

void textureAllocated(App* app, u32 width, u32 height)
{
    textureHandle(app, width, height);
}

/* The screen's size, and the rectangle drawn in (native_frontend_screen's
 * kViewport): left, top, width, height. */
constexpr u32 kScreenWidth = 0x7cda68, kScreenHeight = 0x7cda6c;
constexpr u32 kClipLeft = 0x7cda70, kClipTop = 0x7cda74, kClipWidth = 0x7cda78, kClipHeight = 0x7cda7c;
constexpr u32 kViewNear = 0x3f800000, kViewDepthScale = 0x3b0355ad;  // setViewCorners' two more: 1, about 0.002

/* 0x4bebe0's core: the rectangle drawn in set to x, y, `wide` by `high`, kept on the screen:
 * THRASH_clip given its corners, 0x4bf1b0 them as floats with 1 and 0.002.  What 0x4bf1b0
 * gives back. */
u32 clipSet(App* app, s32 x, s32 y, s32 wide, s32 high)
{
    x = x < 0 ? 0 : x;
    y = y < 0 ? 0 : y;
    const s32 lastX = s32(at(app, kScreenWidth) - 1), lastY = s32(at(app, kScreenHeight) - 1);
    put(app, kClipLeft, u32(x >= lastX ? lastX : x));
    put(app, kClipTop, u32(y >= lastY ? lastY : y));
    const s32 widthLeft = s32(at(app, kScreenWidth) - at(app, kClipLeft));
    put(app, kClipWidth, u32(wide < widthLeft ? wide : widthLeft));
    const s32 heightLeft = s32(at(app, kScreenHeight) - at(app, kClipTop));
    put(app, kClipHeight, u32(high < heightLeft ? high : heightLeft));
    const u32 left = at(app, kClipLeft), top = at(app, kClipTop);
    port::driver::clip(app, left, top, left + at(app, kClipWidth), at(app, kClipHeight) + top);
    const u32 width = at(app, kClipWidth), height = at(app, kClipHeight);
    const u32 right = at(app, kClipLeft) + width, bottom = at(app, kClipTop) + height;
    // Each fild and fstp: the integer as a float, rounded as C++ rounds it.
    return frontend::rendercars::setClipBounds(
        app, bitsOf(float(s32(at(app, kClipLeft)))), bitsOf(float(s32(at(app, kClipTop)))),
        bitsOf(float(s32(right))), bitsOf(float(s32(bottom))), kViewNear, kViewDepthScale);
}

/* The view and what surrounds it. */
constexpr u32 kViewWidth = 0x7cdba0;         // the view's rectangle, from 0x7cdb98: x, y, width, height
constexpr u32 kViewSurroundFrames = 0x7cdba8;  // counted down at each drawViewSurround
constexpr u32 kSurroundCorners = 0x55fed4, kSurroundMesh = 0x560054;

/* 0x4be8e0's core: the quads around the view, untextured, without the depth test -- two of them in
 * split screen, four otherwise -- when the view is narrower than the screen, or with Wide Screen in
 * a race of one screen's player. */
void viewSurround(App* app)
{
    put(app, kViewSurroundFrames, at(app, kViewSurroundFrames) - 1);
    const bool narrower = s32(at(app, kViewWidth)) < s32(at(app, kScreenWidth));
    if (!narrower && (gameSettings(app).wideScreen == 0 || gameSettings(app).playMode == 1))
        return;
    sendState(app, thrash::kStateTexture, 0);
    sendState(app, thrash::kStateDepth, 0);
    port::driver::drawQuadMesh(app, gameSettings(app).playMode == 1 ? 2u : 4u, kSurroundCorners, kSurroundMesh);
    stateAnswer(app, thrash::kStateDepth, at(app, kDriverOnCard));
}

/* ---- The frame buffer's lock ---- */

constexpr u32 kFrameLocked = 0x56aff4;       // the screen record the frame buffer is locked for
constexpr u32 kFrameLock = 0xa18220;         // THRASH_lockwindow's record, or none

/* 0x5178d0's core: the frame buffer's lock, which frameBufferLocked keeps with its screen record,
 * let go of (THRASH_unlockwindow), and the window taken (THRASH_window 0). */
void frameLockReleased(App* app)
{
    if (at(app, kFrameLocked) != 0)
    {
        port::driver::unlockWindow(app, at(app, kFrameLock));
        put(app, kFrameLock, 0);
        put(app, kFrameLocked, 0);
    }
    port::driver::window(app, 0);
}

/* ---- The driver opened ---- */

constexpr u32 kDriverOpen = 0x56aff0;        // a byte: THRASH_init done, until the driver is closed
constexpr u32 kCloseAtExit = 0x56aff1;       // a byte: closeDriverAtExit handed to 0x4f2a78 once
constexpr u32 kWantedWidth = 0x564384, kWantedHeight = 0x564388;  // the screen mode's, 0 for 640 by 480
constexpr u32 kInstance = 0x564480;          // 0x4eb2e0's, the first time
constexpr u32 kGameWindow = 0x9f3d24;        // native_game's kWindow
constexpr u32 kLambdasRecord = 0x56afd0;     // thrash::kStateLambdas' record
constexpr u32 kErrorLock = 0x564418;         // native_game's (an ea::ErrorLock): called before an Error's box

/* 0x4cd6c0, the game's window made: `width` by `height`, `own` whether a window of its
 * own.  Its answer, 0 for none. */
u32 makeWindow(App* app, u32 width, u32 height, bool own)
{
    return frontend::appwindow::openWindow(app, width, height, own ? 1u : 0u);
}

constexpr u32 kDefaultWidth = 640, kDefaultHeight = 480;

/* 0x5246a0's core: the driver opened, unless it is already: the game's window made if it has none
 * (one of its own for `windowMode` 0), the driver given the window's mode, the window and the
 * game's callbacks, and THRASH_init; if that fails, the window destroyed again.  Once open,
 * driverIdle on a timer if the driver has THRASH_idle, the driver closed at the game's end and
 * before an Error's box.  Whether it is open -- kDriverOpen's byte, as the code hands it back. */
u32 driverOpened(App* app, u32 windowMode)
{
    const u32 width = at(app, kWantedWidth) == 0 ? kDefaultWidth : at(app, kWantedWidth);
    const u32 height = at(app, kWantedHeight) == 0 ? kDefaultHeight : at(app, kWantedHeight);
    const auto open = [&]() { return u32(byte(app, kDriverOpen)); };
    if (open() != 0)
        return open();
    if (at(app, kInstance) == 0)
        put(app, kInstance, ea::newLock(app));
    if (at(app, kGameWindow) == 0)
    {
        if (makeWindow(app, width, height, windowMode == 0) == 0)
            return open();
    }
    port::driver::setState(app, thrash::kStateWindowMode, windowMode);
    const u32 window = ea::acquireWindow(app);
    port::driver::setState(app, thrash::kStateWindow, window);
    port::driver::setState(app, thrash::kStateLambdas, kLambdasRecord);
    if (port::driver::init(app) == 0)
    {
        frontend::appwindow::closeWindow(app);
        return open();
    }
    if (at(app, thrash::kLoaded) != 0)
        port::stream::scheduleTask(app, port::stream::SystemTask::DriverIdle, 1, 1);
    if (byte(app, kCloseAtExit) == 0)
    {
        frontend::ealibrary::atexitJump(app, &graphics::closeDriverAtExit);
        putByte(app, kCloseAtExit, 1);
    }
    put(app, kErrorLock, u32(ea::ErrorLock::CloseDriver));
    putByte(app, kDriverOpen, 1);
    return open();
}

/* ---- The screen's mode ---- */

constexpr u32 kVideoReady = 0x5644fc;        // set up for modes; without it an Error first
constexpr u32 kModeSet = 0x564364;           // a mode set, the driver open
constexpr u32 kWindowedFlags = 0x564390;     // bit 0: the driver opened in a window
constexpr u32 kModeBuffers = 0x565058;       // two, and two more at 0x565090: 0x509b10's to free
constexpr u32 kModeBuffersMore = 0x565090;
constexpr u32 kModeHandle = 0x5643e0;        // 0x4eff00's to let go of
constexpr u32 kScreens = 0x564394;           // how many screens: past 1 the second set up too
constexpr u32 kFirstScreen = 0x56502c, kSecondScreen = 0x565064;
constexpr u32 kScreenSetWidth = 0x565030, kScreenSetHeight = 0x565034, kScreenSetBits = 0x565048;
constexpr u32 kScreenBits = 0x56438c;        // the screen's bits a pixel, 15 for a 5:5:5 one

// native_game's kWhere: the file, the function and the line an Error names.
constexpr u32 kWhereFile = 0x552190, kWhereFunction = 0x552194, kWhereLine = 0x552198;
constexpr u32 kNotReadyFile = 0x5505b0, kNotReadyFunction = 0x5505c0, kNotReadyLine = 0x3b;
constexpr u32 kNotReady = 0x5505d0;          // the Error's text: modes asked for before they are set up

/* The driver's mode for a screen `width` (or `height`) wide: THRASH_setvideomode's numbers. */
u32 driverMode(u32 width, u32 height)
{
    switch (width)
    {
    case 0x140: return 4;
    case 0x200: return 6;
    case 0x320: return 2;
    case 0x3c0: return 0xa;
    case 0x358: return 0xb;
    case 0x400: return 0xd;
    default: return height == 0x1f6 ? 0x11 : height == 0x336 ? 0x12 : 1;
    }
}

void screenSetUp(App* app, u32 which, u32 window, u32 record);

/* 0x517610's core: the screen set to `width` by `height`, `bits` deep (0 for 640, 480 and 16 bits;
 * -1 for 1024 by 768; 15 bits as 16): the size kept (0x5247c0); the first time the driver opened
 * -- in a window for bit 0 of [0x564390] -- and what to do at the game's end and before an Error's
 * box set; THRASH_setvideomode given the mode of that width (or of the height, else 1), the
 * buffers of the last mode freed, the screens set up again and what they came to kept, the registry
 * flushed.  1, or 0 when the driver would not open. */
u32 videoModeSet(App* app, u32 width, u32 height, u32 bits)
{
    if (at(app, kVideoReady) == 0)
    {
        put(app, kWhereFile, kNotReadyFile);
        put(app, kWhereFunction, kNotReadyFunction);
        put(app, kWhereLine, kNotReadyLine);
        error(app, kNotReady);
    }
    width = width == 0 ? kDefaultWidth : width == 0xffffffff ? 0x400 : width;
    height = height == 0 ? kDefaultHeight : height == 0xffffffff ? 0x300 : height;
    bits = bits == 0 || bits == 0xffffffff || bits == 0xf ? 0x10 : bits;
    frontend::appwindow::setScreenSize(app, width, height, bits);
    if (at(app, kModeSet) == 0)
    {
        if (driverOpened(app, byte(app, kWindowedFlags) & 1 ? 0 : 1) == 0)
            return 0;
        frontend::ealibrary::atexitJump(app, [](App* app) { frontend::appwindow::graphicsClose(app); });
        put(app, kErrorLock, u32(ea::ErrorLock::AskClose));
    }
    port::driver::setVideoMode(app, driverMode(width, height), 2, 1);
    for (const u32 buffer : {kModeBuffers, kModeBuffers + 4})
        if (at(app, buffer) != 0)
            frontend::eashapes::removeRow(app, at(app, buffer));
    const u32 more = at(app, kModeBuffersMore);
    put(app, kModeBuffers, 0);
    put(app, kModeBuffers + 4, 0);
    if (more != 0)
        frontend::eashapes::removeRow(app, more);
    if (at(app, kModeBuffersMore + 4) != 0)
        frontend::eashapes::removeRow(app, at(app, kModeBuffersMore + 4));
    const u32 handle = at(app, kModeHandle);
    put(app, kModeBuffersMore, 0);
    put(app, kModeBuffersMore + 4, 0);
    if (handle != 0)
    {
        frontend::ealibrary::windowBitmapFree(app, handle);
        put(app, kModeHandle, 0);
    }
    put(app, kModeSet, 1);
    screenSetUp(app, 1, 0, kFirstScreen);
    if (s32(at(app, kScreens)) > 1)
        screenSetUp(app, 2, 0, kSecondScreen);
    put(app, kWantedWidth, at(app, kScreenSetWidth));
    put(app, kWantedHeight, at(app, kScreenSetHeight));
    put(app, kScreenBits, byte(app, kScreenSetBits));
    // The code flushes the registry's classes here: the port's settings are in memory, nothing to
    // flush.
    return 1;
}

/* ---- The game's end ---- */

constexpr u32 kGameThread = 0x7a3aac;

/* 0x4b6250's core: what the game does as it ends: the x87 reset to its own control word, the
 * sounds stopped, the thread at 0x7a3aac ended (ea::endThread, 0x4df870: TerminateThread,
 * CloseHandle; its record, and a stale handle, 0), 0x4cdc50's release, the force feedback off,
 * DirectInput stopped and the screen given back to Windows (THRASH_restore).  THRASH_restore's
 * answer, which is the result.
 *
 * The sounds' two as their typed cores (port_sound_music.h; the `esp` each still takes is not read,
 * 0 for it): the first's result is handed to the second as the code hands it. */
u32 gameEnded(App* app)
{
    // the x87 reset to its own control word: nothing to do (fp::)
    port::musicStreamEndOf(app);
    port::soundExitFrom(app);
    frontend::gamesession::nothingToEnd(app);
    // (The stale handle is read only for the main thread, which the game's own is not.)
    ea::endThread(app, kGameThread, 0);
    frontend::appwindow::hookOff(app);
    // native_controls_race's every device's actuators off (0x471fb0), and native_controls_input's
    // DirectInput stopped (0x434fd0).
    controls::actuatorsOff(app);
    controls::stopInput(app);
    return port::driver::restore(app);
}

/* ---- The loading screen ---- */

constexpr u32 kLoadingTextShown = 0x79f288;  // the loading text is up; cleared once "Aborted" is
constexpr u32 kLoadingTextX = 0x79f280;      // where the loading text ends, a float (native_render)
constexpr u32 kModeRect = 0x7cdac0;          // the mode's rectangle: x, y, width, height
constexpr u32 kTextScale = 0x791b54;
constexpr u32 kTextColour = 0x561b34, kTextMeasuring = 0x561b3c;  // port_text's
constexpr u32 kAbortedLine = 0xeb;           // "Aborted"
constexpr u32 kDotsFormat = 0x53bdc8;        // "... %s"
constexpr float kHeightPer480 = 0.0020833334f;  // [0x53bdd0]; 1/480, a float
constexpr u32 kAbortedRow = 0x53bdd4;        // 451, a float: the row on a 480 line screen

/* Watcom's __CHP (0x4dfd56) on `value`, as C++ (crt::chop): chopped towards 0 and stored as
 * an integer (fistp). */
s32 chop(App* app, nfs::Float value)
{
    const double whole = crt::chop(app, double(value));
    return fp::toInteger<s32>(whole);
}

/* port_text's text scale set (0x4d1390, stdcall: port::text::textScaleSet): the last scale, which
 * the code drops (fstp st(0)). */
void setTextScale(App* app, u32 scale)
{
    port::text::textScaleSet(app, scale);
}

/* port_text's languageText (0x4d1850: port::text::lineText): line `line` of the game's text.  The
 * second word it takes is read only for a line past the language's (0x7a7 on: a name), which the lines
 * asked for here are not: 0 for it. */
u32 languageText(App* app, u32 line)
{
    return u32(port::text::lineText(app, s32(line), 0u));
}

/* port_text's drawText (0x4d1000: port::text::textDrawn): text `text` at x `x`, row `row`; its
 * width, which the code drops (fstp st(0)). */
void drawText(App* app, u32 text, u32 x, u32 row)
{
    port::text::textDrawn(app, text, s32(x), s32(row));
}

/* The same of a host string (port_text's host textDrawn). */
void drawText(App* app, const char* text, u32 x, u32 row)
{
    port::text::host::textDrawn(app, text, s32(x), s32(row));
}

/* sprintf's text of the format at `format` with `words`, made on the host. */
std::string formatted(App* app, u32 format, const arena::Words& words)
{
    return crt::host::format(app, format, words);
}

constexpr u32 kAbortedColour = 0xffe0e000;   // yellow

/* 0x494bd0's core: a loading cut short: when the loading text is up, "... Aborted" drawn after it
 * -- in yellow, at row 451 of 480 scaled to the mode -- and the picture flushed and flipped; the
 * loading text then counts as gone.  The mode's rectangle copied out (0x4beb20: pause's readRect)
 * into C++ variables; the text the host's. */
void loadingAborted(App* app)
{
    if (at(app, kLoadingTextShown) == 0)
        return;
    u32 rectX, rectY, rectWidth, height;
    frontend::pause::readRectTo(app, kModeRect, rectX, rectY, rectWidth, height);
    const float scale = float(fp::mul(nfs::Float(s32(height)), nfs::Float(kHeightPer480)));
    put(app, kLoadingTextShown, 0);
    collide::textStates(app);
    setTextScale(app, at(app, kTextScale));
    put(app, kTextColour, kAbortedColour);
    put(app, kTextMeasuring, 0);
    const u32 aborted = languageText(app, kAbortedLine);
    const std::string text = formatted(app, kDotsFormat, arena::Words{aborted});
    const nfs::Float row = fp::mul(nfs::Float(scale), nfs::Float(floatAt(app, kAbortedRow)));
    const s32 x = chop(app, nfs::Float(floatAt(app, kLoadingTextX)));
    const s32 y = chop(app, row);
    drawText(app, text.c_str(), u32(x), u32(y));
    port::text::fontsDrawn(app);
    flushFlip(app);
}

/* ---- A race taken down ---- */

constexpr u32 kMenuScreenMode = 0x55fec8;    // the screen mode the menus run in
constexpr u32 kInRace = 0x559234;            // native_frontend_screen's: the menus are a race's pause screens
constexpr u32 kMenuView = 0x7cdb68;
constexpr u32 kViewScale = 0x560094, kViewOffset = 0x560098;

}  // namespace graphics

void raceRunning(bool running);  // nfs3hp_main.cpp: the port's mark of a race (the port's race state change)
void raceEnding(bool ending);  // and of its end, till its replay is saved

namespace graphics
{

/* ---- What the later sections share ---- */

constexpr u32 kModeWidth = 0x7cdac8;

/* raceload::noHook (0x42d500, the game's trace).  The code pushes it the text `text`, which it
 * reads none of. */
void traced(App* app, u32 text)
{
    static_cast<void>(text);   // pushed, not read
    raceload::noHook(app);
}

/* The loading bar's quad: its corners' clip codes into their +0x14, as the menus' quads work them
 * out: 0x10 for a +0xc negative or behind the far edge, else 8 above, 4 below, 1 left of, 2 right of the
 * rectangle -- each a float's bits compared as integers, a negative one counting as short. */
constexpr u32 kClipFar = 0x7d34f8, kClipTopEdge = 0x7d3504, kClipBottomEdge = 0x7d3500;
constexpr u32 kClipLeftEdge = 0x7d34fc, kClipRightEdge = 0x7d350c;  // a float's bits, compared as integers
constexpr u32 kCornerClipCode = 0x14;

/* Whether a float's bits are short of `edge`'s, compared as integers: a negative one always is. */
bool shortOf(u32 bits, u32 edge)
{
    return (bits & 0x80000000) || s32(bits) < s32(edge);
}

void putClipCode(App* app, u32 corner)
{
    const u32 w = at(app, corner + 0xc);
    u8 code = 0;
    if ((w & 0x80000000) || s32(w) >= s32(at(app, kClipFar)))
        code = 0x10;
    else
    {
        const u32 y = at(app, corner + 4);
        if (shortOf(y, at(app, kClipTopEdge)))
            code |= 8;
        else if (s32(y) > s32(at(app, kClipBottomEdge)))
            code |= 4;
        const u32 x = at(app, corner);
        if (shortOf(x, at(app, kClipLeftEdge)))
            code |= 1;
        else if (s32(x) > s32(at(app, kClipRightEdge)))
            code |= 2;
    }
    putByte(app, corner + kCornerClipCode, code);
}

constexpr u32 kMenuViewScale = 0x3f800000;   // 1.0f
constexpr u32 kPointerWidth = 640, kPointerHeight = 480;

/* 0x4a35d0's core: the race taken down, back to the menus: their screen mode, the menus' view at
 * 90 and scale 1, the pointer kept to 640 by 480, both buffers cleared to black, 0x495600 for
 * `extra` nonzero, and the race's own ends (0x4bc950 on).  The port marks the race over first.
 * The view's projection takes the 90 and a mirror flag of 0 (not mirrored); the 1.0f the code has at
 * the clip's call is not the clip's (it stores the scale itself).
 * What the last end (the track let go of) gives back. */
u32 raceTakenDown(App* app, u32 extra)
{
    if (diag::raceDown)
        diag::raceDown(app);
    raceEnding(true);
    raceRunning(false);
    put(app, kInRace, 0);
    render::screenModeSet(app, at(app, kMenuScreenMode));
    // The menus' view at 90 degrees, not mirrored.
    frontend::raceloop::projectionOnly(app, kMenuView, 0x5au, 0u);
    frontend::raceloop::useClip(app, kMenuView);
    port::lists::finish();  // the lists' depth goes by these two
    put(app, kViewScale, kMenuViewScale);
    put(app, kViewOffset, 0);
    controls::boundPointer(app, u32(0), u32(0), kPointerWidth, kPointerHeight);
    sendState(app, thrash::kStateClearColour, 0);
    for (const u32 buffer : {2u, 1u})
    {
        port::driver::window(app, buffer);
        depthCleared(app);
    }
    if (extra != 0)
        frontend::renderobjects::backImage(app);
    frontend::simeffects::effectsFree(app);
    frontend::raceloop::replayEnd(app);
    raceEnding(false);
    raceload::stopTick(app);
    frontend::menustart::raceEndEmpty(app);
    frontend::raceloop::teardown(app);
    frontend::raceloading::horizonFreeCall(app);
    return track::letGoOfTrack(app);
}

/* ---- The polygon lists' drawers for voodoo2a ---- */

// A polygon list's record: +6 its flags (bit 0 blended), +8.. its corners (vertices), +0x18 its
// texture, +0x20.. the corners' texture coordinates (two floats each), +0x40.. their colours.  A
// vertex's +0x10 its colour, +0x18 and +0x1c its texture coordinates.
constexpr u32 kRecordFlags = 6, kRecordCorners = 8, kRecordTexture = 0x18;
constexpr u32 kRecordCoordinates = 0x20, kRecordColours = 0x40;
constexpr u32 kVertexColour = 0x10, kVertexCoordinates = 0x18;

/* A kept state sent as the drawers send it: kept at `keptAt`, then THRASH_setstate. */
void sendKept(App* app, u32 keptAt, u32 state, u32 value)
{
    put(app, keptAt, value);
    port::driver::setState(app, state, value);
}

/* native_render's line (0x4c0b20): its ends `from` and `to`. */
void drawLine(App* app, u32 from, u32 to)
{
    render::lineDrawn(app, from, to);
}

/* 0x4347d0's core: a line of a polygon list (its two ends the record's first two corners) drawn
 * untextured, blended for bit 0 of its flags. */
void lineRecord(App* app, u32 record)
{
    const u32 to = at(app, record + kRecordCorners + 4), from = at(app, record + kRecordCorners);
    if (at(app, kKeptTexture) != 0)
        sendKept(app, kKeptTexture, thrash::kStateTexture, 0);
    const u32 blend = byte(app, record + kRecordFlags) & 1;
    if (at(app, kKeptBlend) != blend)
        sendKept(app, kKeptBlend, thrash::kStateBlend, blend);
    drawLine(app, from, to);
}

/* native_vertices' polygon (0x4c12e0): its four corners. */
void drawQuad(App* app, u32 corner0, u32 corner1, u32 corner2, u32 corner3)
{
    vertices::quadClipped(app, corner0, corner1, corner2, corner3);
}

/* 0x433d40's core: a quad of a polygon list with colours of its own, drawn unblended: each
 * corner's colour, and with a texture its coordinates, copied to its vertex, the texture sent when
 * it changed (or none when there is none), then native_vertices' polygon.  Each field read where the
 * code reads it: a vertex may be the record's own memory. */
void colouredQuadRecord(App* app, u32 record)
{
    if (at(app, kKeptBlend) != 0)
        sendKept(app, kKeptBlend, thrash::kStateBlend, 0);
    const auto vertex = [&](u32 corner) { return at(app, record + kRecordCorners + 4 * corner); };
    for (u32 corner = 0; corner < 4; ++corner)
    {
        const u32 to = vertex(corner);
        put(app, to + kVertexColour, at(app, record + kRecordColours + 4 * corner));
    }
    if (at(app, record + kRecordTexture) != 0)
    {
        for (u32 corner = 0; corner < 4; ++corner)
            for (u32 half = 0; half < 2; ++half)
            {
                const u32 to = vertex(corner);
                put(app, to + kVertexCoordinates + 4 * half,
                    at(app, record + kRecordCoordinates + 8 * corner + 4 * half));
            }
        const u32 kept = at(app, kKeptTexture), texture = at(app, record + kRecordTexture);
        if (kept != texture)
            sendKept(app, kKeptTexture, thrash::kStateTexture, texture);
    }
    else if (at(app, kKeptTexture) != 0)
        sendKept(app, kKeptTexture, thrash::kStateTexture, 0);
    const u32 vertex3 = vertex(3), vertex2 = vertex(2), vertex1 = vertex(1), vertex0 = vertex(0);
    drawQuad(app, vertex0, vertex1, vertex2, vertex3);
}

// A mesh of lines gathered: a count of ends, the ends from +4, the pairs' indices from +0x8004.
constexpr u32 kMeshEnds = 4, kMeshPairs = 0x8004;

/* 0x49bf60's core: the mesh of lines gathered at `mesh` drawn untextured (THRASH_drawlinemesh) and
 * its count set back to 0, when there is one.  What the driver's call gives back (0: it gives
 * nothing), or the mesh's own address when there is nothing to draw. */
u32 lineMeshFlushed(App* app, u32 mesh)
{
    if (at(app, mesh) == 0)
        return mesh;
    sendState(app, thrash::kStateTexture, 0);
    const u32 lines = u32(s32(at(app, mesh)) / 2);  // the code's sar of it less its sign: towards 0
    port::driver::drawLineMesh(app, lines, mesh + kMeshEnds, mesh + kMeshPairs);
    put(app, mesh, 0);
    return 0;
}

/* ---- Textures ---- */

constexpr u32 kNoTextureFormat = 0x53c5f0;   // the Error's text: the driver takes neither format
constexpr u32 kTextureBufferTag = 0x53c60c;  // what the conversion's buffer is allocated as

// THRASH_about's record: +0x30 the texture formats it takes, each with its flags (bit 0: taken).
constexpr u32 kAboutFormats = 0x30, kFormat1555Flags = 0xc, kFormat4444Flags = 0x1c;
constexpr u32 kFormat1555 = 3, kFormat4444 = 7;

/* 0x49c5c0's core: the format the game's 16-bit textures are handed to the driver in: 3 (1555)
 * when THRASH_about's formats take it, else 7 (4444), with an Error first when they take neither. */
u32 textureFormat(App* app)
{
    const u32 about = port::driver::about(app);
    const u32 formats = at(app, about + kAboutFormats);
    if (byte(app, formats + kFormat1555Flags) & 1)
        return kFormat1555;
    if (!(byte(app, formats + kFormat4444Flags) & 1))
    {
        // As deep as the code calls the Error, under its three pushes: it hands vsprintf an
        // address on the stack.
        error(app, kNoTextureFormat);
    }
    return kFormat4444;
}

/* The runtime's allocator (ea::reservememadr, 0x4e1620): `tag`, `bytes`, 0x10 its alignment.  The
 * block. */
u32 allocate(App* app, u32 tag, u32 bytes)
{
    return ea::reserved(app, tag, bytes, u32(0x10));
}

/* The runtime's free (ea::purgememadr, 0x4e1890): `block` let go of. */
void release(App* app, u32 block)
{
    ea::purgeBlock(app, block);
}

/* A 1555 pixel as 4444: 0 for a transparent one (bit 15 clear), else each colour's top four bits
 * and the alpha's.  The code's shifts are of the pixel sign-extended. */
u16 pixel4444(s32 pixel)
{
    if ((pixel >> 15) == 0)
        return 0;
    return u16(u32(pixel >> 3 & 0xff00) | u32(pixel >> 2 & 0xf0f0) | u32(pixel >> 1 & 0xf00f));
}

/* 0x49c620's core: `texture` given the `width` by `height` 1555 pixels at `pixels`: straight
 * (THRASH_tupdate) when the driver takes 1555, else turned into 4444 in a block of their own first.
 * textureFormat gives one of the two only: the code's Error for another format is never reached. */
void textureUpdated(App* app, u32 texture, u32 pixels, u32 width, u32 height)
{
    const u32 format = textureFormat(app);
    if (format == kFormat1555)
    {
        port::driver::tUpdate(app, texture, pixels, 0);
        return;
    }
    const u32 count = width * height;
    const u32 block = allocate(app, kTextureBufferTag, count + count);
    for (u32 done = 0; s32(done) < s32(count); ++done)
        putHalf(app, block + 2 * done, pixel4444(nfs::s16(half(app, pixels + 2 * done))));
    port::driver::tUpdate(app, texture, block, 0);
    release(app, block);
}

// The warnings' texts (nfs3.exe 0x4b55f8) and the names' (0x4b5610), six arena addresses of data each.
constexpr u32 kMemoryWarnings[6] = { 0x53f174, 0x53f200, 0x53f2cc, 0x53f38c, 0x53f444, 0x53f4d8 };
constexpr u32 kMemoryWarningNames[6] = { 0x53f134, 0x53f13c, 0x53f144, 0x53f154, 0x53f160, 0x53f16c };
constexpr u32 kMemoryWarningFormat = 0x53fde0;
constexpr u32 kStandardError = 0x566f72;     // the runtime's stderr
constexpr u32 kDriverDirect3D = 6;
// THRASH_about's record: +0x70 the texture memory, +0x74 Direct3D's more.
constexpr u32 kAboutTextureMemory = 0x70, kAboutMoreMemory = 0x74;
constexpr s32 kEnoughTextureMemory = 0x200000;

/* 0x4b5ea0's core: for driver type `type` (Direct3D counts THRASH_about's more memory too), a line
 * to stderr when the texture memory is under 2 MB, with the words of the tables at 0x4b55f8 and
 * 0x4b5610 for `index` -- kept in one array, read as deep as the code's frame has them
 * (an index past them reads zeros). */
void textureMemoryWarned(App* app, u32 type, u32 index)
{
    const u32 about = port::driver::about(app);
    u32 memory = at(app, about + kAboutTextureMemory);
    if (type == kDriverDirect3D)
        memory += at(app, about + kAboutMoreMemory);
    if (s32(memory) >= kEnoughTextureMemory)
        return;
    // The two tables one after the other, then the five zero words that follow them in the code's frame.
    u32 frame[17] = {};
    for (u32 i = 0; i < 6; ++i)
    {
        frame[i] = kMemoryWarnings[i];
        frame[6 + i] = kMemoryWarningNames[i];
    }
    const u32 warning = index < 17 ? frame[index] : 0, name = index + 6 < 17 ? frame[index + 6] : 0;
    crt::fprintf(app, kStandardError, kMemoryWarningFormat,
                                          arena::Words{name, memory, warning});
}

// THRASH_about's record: +0x3c the last mode, +0x40 the modes (0x28 bytes each: width, height...).
constexpr u32 kAboutLastMode = 0x3c, kAboutModes = 0x40, kModeBytes = 0x28;

/* 0x4be570's core: screen mode `mode`'s width into *widthAt and height into *heightAt from
 * THRASH_about's modes, 640 by 480 past the last; *zeroAt and *alsoZeroAt set to 0 first. */
void modeSized(App* app, u32 mode, u32* zeroAt, u32* alsoZeroAt, u32* widthAt, u32* heightAt)
{
    const u32 about = port::driver::about(app);
    *zeroAt = 0;
    *alsoZeroAt = 0;
    if (s32(mode) > s32(at(app, about + kAboutLastMode)))
    {
        *widthAt = kDefaultWidth;
        *heightAt = kDefaultHeight;
        return;
    }
    *widthAt = at(app, at(app, about + kAboutModes) + mode * kModeBytes);
    *heightAt = at(app, at(app, about + kAboutModes) + mode * kModeBytes + 4);
}

/* ---- Text ---- */

constexpr u32 kTextQuad = 0x561b44;          // four corners of kCornerBytes: x, y, ..., the colour at +0x10
constexpr u32 kTextBoxColour = 0x561b38;
constexpr u32 kFontHeights = 0x83f6a0, kFont = 0x840184, kFontScale = 0x84018c;

/* A float's bits as the float. */
float floatOf(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* 0x4d1120's core: a box drawn untextured behind text: at x, y, `width` wide (times the font's
 * scale) and the font's height (its table at 0x83f6a0 for [0x840184], times the scale) high, in
 * [0x561b38] made opaque.  The x87's operations as the code does them, each float stored where it
 * stores one. */
void textBox(App* app, s32 x, s32 y, float width)
{
    const u32 font = at(app, kFont);
    const nfs::Float scale = nfs::Float(floatAt(app, kFontScale));
    const nfs::Float scaledWidth = fp::mul(nfs::Float(width), scale);
    const nfs::Float height = fp::mul(scale, nfs::Float(s32(at(app, kFontHeights + font * 4))));
    const u32 colour = at(app, kTextBoxColour) | 0xff000000;
    putFloat(app, kTextQuad, float(nfs::Float(x)));
    putFloat(app, kTextQuad + 4, float(nfs::Float(y)));
    const u32 left = at(app, kTextQuad);
    putFloat(app, kTextQuad + 0x24, float(nfs::Float(y)));
    for (u32 corner = 3; corner < 4; --corner)
        put(app, kTextQuad + corner * kCornerBytes + kCornerColour, colour);
    const nfs::Float top = nfs::Float(floatAt(app, kTextQuad + 0x24));
    put(app, kTextQuad + 0x60, left);
    const nfs::Float right = fp::add(scaledWidth, nfs::Float(floatOf(left)));
    const nfs::Float bottom = fp::add(height, top);
    putFloat(app, kTextQuad + 0x20, float(right));
    putFloat(app, kTextQuad + 0x44, float(bottom));
    put(app, kTextQuad + 0x40, at(app, kTextQuad + 0x20));
    putFloat(app, kTextQuad + 0x64, float(bottom));
    const auto corner = [](u32 n) { return kTextQuad + n * kCornerBytes; };
    stateSet(app, thrash::kStateTexture, 0, u32(x));
    port::driver::drawQuad(app, corner(0), corner(1), corner(2), corner(3));
}

/* ---- The menus' art in textures ---- */

constexpr u32 kShapeBufferTag = 0x5495c4;

/* port::shapes' shape into pixels (0x4d37a0): `buffer`, the `shape`, `flag` the alpha flag it sets, `format` the
 * format asked for and given back, and the `size`. */
void shapeToPixels(App* app, u32 buffer, u32 shape, u32* flag, u32* format, u32 size)
{
    port::shapes::shapeToPixelsOf(app, buffer, shape, flag, s32(size), format);
}

/* 0x4d5ed0's core: `texture` filled from `shape` (`size` by `size` pixels at most): the shape turned
 * into pixels (0x4d37a0, `size` there as the code has it) in a block of its own -- the alpha flag
 * and the format (`limit` first) kept in two words -- handed to THRASH_tupdate from its +0x10, and the block
 * freed. */
void shapeIntoTextureOf(App* app, u32 texture, u32 shape, u32 size, u32 limit)
{
    u32 flag = 0, format = limit;
    const u32 block = allocate(app, kShapeBufferTag, ((size * size) << 2) + 0x14);
    shapeToPixels(app, block, shape, &flag, &format, size);
    port::driver::tUpdate(app, texture, block + 0x10, 0);
    release(app, block);
}

/* ---- The screen's functions, the frame buffer, the driver closed ---- */

constexpr u32 kScreenFunctions = 0x567dc4;   // five flags: at exit, set mode, lock, unlock and flip, set up a screen
constexpr u32 kNoAboutFile = 0x54d714, kNoAboutFunction = 0x54d724, kNoAboutLine = 0xe;
constexpr u32 kNoAbout = 0x54d72c;           // the Error's text: the driver has no THRASH_about

/* 0x4f8830's core: the screen's functions kept for the driver (0x567dc4 on), an Error first when it
 * has no THRASH_about -- as deep as the code calls it, under its six pushes: the Error hands
 * vsprintf an address on the stack. */
void screenFunctionsSet(App* app)
{
    if (at(app, thrash::kLoaded) == 0)
    {
        put(app, kWhereFile, kNoAboutFile);
        put(app, kWhereFunction, kNoAboutFunction);
        put(app, kWhereLine, kNoAboutLine);
        error(app, kNoAbout);
    }
    // Each word is 1 once its function is in place: the game's code only asks whether one is.
    for (const u32 offset : {0u, 8u, 0xcu, 0x10u, 4u})
        put(app, kScreenFunctions + offset, 1);
}

// A screen's record: +4 its width, +8 its height, +0x1c its bits per pixel, +0x20 its pixels,
// +0x28 its pitch.  THRASH_lockwindow's record: +0 the pixels, +4 the pitch, +8 the format, +0xc
// the width, +0x10 the height.
constexpr u32 kScreenWidthAt = 4, kScreenHeightAt = 8, kScreenBitsAt = 0x1c, kScreenPixels = 0x20,
                kScreenPitch = 0x28;
constexpr u32 kLockPixels = 0, kLockPitch = 4, kLockFormat = 8, kLockWidth = 0xc, kLockHeight = 0x10;

/* 0x517890's core: window `window` taken and the frame buffer locked (THRASH_lockwindow) for the
 * screen record `screen`: its pixels and pitch from the lock, which is kept, as is the record.
 * 1, or 0 when the frame buffer would not lock. */
u32 frameBufferLocked(App* app, u32 screen, u32 window)
{
    port::driver::window(app, window);
    const u32 lock = port::driver::lockWindow(app);
    put(app, kFrameLock, lock);
    if (lock == 0)
        return 0;
    const u32 pixels = at(app, lock + kLockPixels);
    put(app, screen + kScreenPixels, pixels);
    const u32 pitch = at(app, lock + kLockPitch);
    put(app, kFrameLocked, screen);
    put(app, screen + kScreenPitch, pitch);
    return 1;
}

/* 0x524650's core: the driver closed, when it is open: its idle task taken off the timer
 * (port::removeSystemTask, 0x4e75e0), the screen given back (THRASH_restore), the game's window
 * destroyed too for `destroyWindow`. */
void driverClosed(App* app, bool destroyWindow)
{
    if (byte(app, kDriverOpen) == 0)
        return;
    if (at(app, thrash::kLoaded) != 0)
        port::stream::unscheduleTask(app, port::stream::SystemTask::DriverIdle);
    port::driver::restore(app);
    if (destroyWindow)
        frontend::appwindow::closeWindow(app);
    putByte(app, kDriverOpen, 0);
}

/* 0x524640: driverClosed with the game's window destroyed too, what the game does at its end
 * (driverOpened hands it to 0x4f2a78). */
void closeDriverAtExit(App* app)
{
    driverClosed(app, true);
}

/* ---- The drivers' pointers kept and taken back ---- */

constexpr u32 kDriverSlot = 0x564a68;        // the slot in use
constexpr u32 kDriverSlots = 0x564a70;       // eight of 0x8c bytes: the library, then 34 pointers
constexpr u32 kDriverLibrary = 0x564a6c;
constexpr u32 kSlotBytes = 0x8c, kSlotWords = 0x23, kSlotCount = 8;
/* Where the word of a slot after the library goes: the game's flag for the driver's functions (they were 34 pointers). */
constexpr u32 kSlotPointers[] = {thrash::kLoaded};

/* A slot's index: 0 for one outside 0..7. */
u32 slotIndex(u32 slot)
{
    return s32(slot) >= s32(kSlotCount) || s32(slot) < 0 ? 0 : slot;
}

/* 0x517170's core: the driver of slot `slot` taken back: its library and its pointers, the slot
 * kept as the one in use.  The slot's last word. */
u32 driverSlotUsed(App* app, u32 slot)
{
    const u32 index = slotIndex(slot);
    put(app, kDriverSlot, index);
    const u32 words = kDriverSlots + index * kSlotBytes;
    put(app, kDriverLibrary, at(app, words));
    for (u32 i = 0; i < sizeof kSlotPointers / sizeof *kSlotPointers; ++i)
        put(app, kSlotPointers[i], at(app, words + 4 + 4 * i));
    return at(app, words + kSlotBytes - 4);
}

/* 0x517370's core: the driver in use kept in slot `slot`: its library and its pointers.  The slot's
 * first word's index. */
u32 driverSlotKept(App* app, u32 slot)
{
    const u32 firstWord = slotIndex(slot) * kSlotWords;
    const u32 words = kDriverSlots + firstWord * 4;
    put(app, words, at(app, kDriverLibrary));
    for (u32 i = 0; i < sizeof kSlotPointers / sizeof *kSlotPointers; ++i)
        put(app, words + 4 + 4 * i, at(app, kSlotPointers[i]));
    return firstWord;
}

/* ---- A screen set up ---- */

constexpr u32 kBitmapScreenWhich = 0xff;
constexpr u32 kScreenMagic = 0x57494e44;     // "DNIW"
// A screen's record, more of it: +0xc and +0x10 cleared, +0x14 and +0x18 its size again, +0x1d the
// depth's code, +0x1e which screen, +0x2c and +0x30 its two buffers, +0x34 its window.
constexpr u32 kScreenCleared = 0xc, kScreenSizeAgain = 0x14, kScreenDepthCode = 0x1d, kScreenWhich = 0x1e,
                kScreenRows = 0x2c, kScreenMoreRows = 0x30, kScreenWindow = 0x34;

/* 0x509a30 (eashapes::makeRow), a buffer of `rows` rows: from 0, a pitch or depth apart, shifted by
 * a kind.  The buffer. */
u32 rowBuffer(App* app, u32 pitch, u32 kind, u32 rows)
{
    return frontend::eashapes::makeRow(app, 0u, pitch, kind, rows);
}

/* 0x5179d0's core: screen `which` set up in `record`, `window` its window: nothing for 0; for 0xff
 * a bitmap of the window's size (0x4ed820 into the frame, as deep as the code has it, then
 * 0x508b80, eashapes::initVideoWindow: the record, the first, second and fourth of the frame's
 * numbers, the third, the fifth and the window); otherwise the driver's buffer
 * `which` locked once for its pixels, pitch, size and depth, then the record filled ("DNIW", its size
 * again, which screen, the depth's code, the window) with two buffers of its own. */
void screenSetUp(App* app, u32 which, u32 window, u32 record)
{
    if (which == kBitmapScreenWhich)
    {
        // 0x4ed820's five numbers: the surface's width, height, pitch, depth and memory.
        u32 width = 0, height = 0, pitch = 0, bits = 0, memory = 0;
        frontend::eamisc::ddrawSurfaceSize(app, window, &width, &height, &bits, &pitch, &memory);
        frontend::eashapes::initVideoWindow(app, record, width, height, bits, pitch, memory, window);
        return;
    }
    if (which == 0)
        return;
    port::driver::window(app, which);
    const u32 lock = port::driver::lockWindow(app);
    if (lock != 0)
    {
        put(app, record + kScreenPixels, at(app, lock + kLockPixels));
        put(app, record + kScreenPitch, at(app, lock + kLockPitch));
        put(app, record + kScreenWidthAt, at(app, lock + kLockWidth));
        put(app, record + kScreenHeightAt, at(app, lock + kLockHeight));
        // The lock's format (the code's jump table at 0x5179a0): its bits per pixel.
        u8 bits = 0x10;
        switch (at(app, lock + kLockFormat) - 2)
        {
        case 0: bits = 8; break;
        case 1: case 9: bits = 0xf; break;
        case 2: bits = 0x10; break;
        case 3: bits = 0x18; break;
        case 4: bits = 0x20; break;
        default: break;
        }
        putByte(app, record + kScreenBitsAt, bits);
        port::driver::unlockWindow(app, lock);
    }
    port::driver::window(app, 0);
    const u32 depth = byte(app, record + kScreenBitsAt) == 0xf ? 0x10 : byte(app, record + kScreenBitsAt);
    put(app, record, kScreenMagic);
    put(app, record + kScreenCleared, 0);
    put(app, record + kScreenCleared + 4, 0);
    put(app, record + kScreenSizeAgain, at(app, record + kScreenWidthAt));
    put(app, record + kScreenSizeAgain + 4, at(app, record + kScreenHeightAt));
    putByte(app, record + kScreenWhich, u8(which));
    const u32 code = frontend::eashapes::shapeTypeForDepth(app, u32(byte(app, record + kScreenBitsAt)));
    const u32 height = at(app, record + kScreenHeightAt), pitch = at(app, record + kScreenPitch);
    putByte(app, record + kScreenDepthCode, u8(code));
    put(app, record + kScreenWindow, window);
    put(app, record + kScreenRows, rowBuffer(app, pitch, 0, height));
    put(app, record + kScreenMoreRows, rowBuffer(app, depth, 3, at(app, record + kScreenWidthAt)));
}

}  // namespace graphics

namespace graphics
{

/* ---- The Screen Size list ---- */

constexpr u32 kModeMemory = 0x55fed0;        // the driver's memory for a mode (8 MB on a Voodoo)
// A mode of THRASH_about's (kModeBytes from its +0x40): +0 its width, +4 its height, +8 its bits,
// +0x10 its flags (bit 0 available, bit 1 barred), +0x14 its colour buffers, +0x18 its buffers.
constexpr u32 kModeWidthAt = 0, kModeHeightAt = 4, kModeBitsAt = 8, kModeFlags = 0x10, kModeColourBuffers = 0x14,
                kModeBuffersAt = 0x18;

/* THRASH_about's mode `index`. */
u32 modeRecord(App* app, u32 about, u32 index)
{
    return index * kModeBytes + at(app, about + kAboutModes);
}

/* Whether a mode's width and height are 4:3, or the mode one of the port's shapes (screen_shapes.h). */
bool raceShape(u32 mode, u32 width, u32 height)
{
    return width * 3 == height << 2 || screenShapeMode(mode);
}

/* Whether a mode's flags say it is available and not barred. */
bool modeOpen(u8 flags)
{
    return (flags & 1) && !(flags & 2);
}

/* 0x4bed90's core: each of THRASH_about's modes the game can race in added to the Screen Size list
 * (the mode, its width, height and bits, and whether it has three buffers): at least two colour
 * buffers, one of the port's shapes (in the game: 4:3), 15 or 16 bits, available and not barred, and
 * two buffers of it within half the driver's memory.  In the shapes' order (the port's: the game's
 * went by the table's). */
void screenModesListed(App* app)
{
    const u32 about = port::driver::about(app);
    for (u32 place = 0;; ++place)
    {
        const u32 mode = screenShapeListed(place);
        if (mode == 0)
            return;
        if (s32(mode) > s32(at(app, about + kAboutLastMode)))
            continue;
        const u32 record = modeRecord(app, about, mode);
        const u32 buffers = at(app, record + kModeColourBuffers), width = at(app, record + kModeWidthAt),
                    height = at(app, record + kModeHeightAt), bits = at(app, record + kModeBitsAt);
        const u8 flags = u8(at(app, record + kModeFlags));
        if (s32(buffers) < 2 || !screenShapeMode(mode) || (bits != 0xf && bits != 0x10) || !modeOpen(flags))
            continue;
        if (s32(at(app, kModeMemory)) / 2 < s32(width * height * 2))
            continue;
        const u32 triple = s32(at(app, modeRecord(app, about, mode) + kModeBuffersAt)) >= 2 ? 1 : 0;
        frontend::menulists::addScreenMode(app, mode, width, height, bits, triple);
    }
}

/* 0x4bee80's core: the mode of the driver's for `width`: of those 4:3 or the port's shapes, 15 or
 * 16 bits, with two colour buffers, available and not barred, the nearest in width, the first of
 * equals; nfs3hp::savedScreenMode for a shape's mark (a port).  The mode, 1 for none. */
u32 screenModeFor(App* app, u32 width)
{
    const u32 about = port::driver::about(app);
    u32 found = 0, nearest = 0;
    for (u32 mode = 1; s32(mode) <= s32(at(app, about + kAboutLastMode)); ++mode)
    {
        const u32 record = modeRecord(app, about, mode);
        const u32 modeWidth = at(app, record + kModeWidthAt), modeHeight = at(app, record + kModeHeightAt);
        if (s32(at(app, record + kModeColourBuffers)) < 2 || !raceShape(mode, modeWidth, modeHeight))
            continue;
        const u32 bits = at(app, record + kModeBitsAt);
        if ((bits != 0xf && bits != 0x10) || !modeOpen(byte(app, modeRecord(app, about, mode) + kModeFlags)))
            continue;
        u32 distance = modeWidth - width;
        if (s32(distance) <= 0)
            distance = 0 - distance;
        if (found != 0 && s32(distance) >= s32(nearest))
            continue;
        found = mode;
        nearest = distance;
    }
    found = savedScreenMode(found, width);
    return found != 0 ? found : 1;
}

/* ---- The menus' art in textures ---- */

constexpr u32 kBadArtFormat = 0x5495c8;
constexpr u32 kArtSide = 0x20;               // the art's pixels a side
constexpr u32 kArtShapeBytes = 0x1014;       // what the pixels are made into

/* 0x4d5f40's core: a texture `size` by `size` of the driver's format [formatAt] (3: 1555, 4: 565,
 * 6: 8888; another an Error) allocated (THRASH_talloc), after its 32 by 32 pixels -- clear, or opaque
 * white for `clear` 0 -- were made into a shape and run through 0x4d37a0 with the record at
 * `formatAt`.  The shape's kind and the clear flag are two words of their own: 0x4d37a0 is handed the
 * flag's.  Another format is an Error, and the code would go on
 * with a kind its frame never got; its one caller (0x465d80) hands format 4, and the kind is 0
 * here.
 * THRASH_talloc's handle. */
u32 artTexture(App* app, u32 size, u32 formatAt, u32 clear)
{
    u32 clearWord = clear, kindWord = 0;
    u32 bits = 0;
    switch (at(app, formatAt))
    {
    case 4: kindWord = 0x78; bits = 0x10; break;
    case 3: kindWord = 0x7e; bits = 0x10; break;
    case 6: kindWord = 0x7d; bits = 0x20; break;
    default:
        error(app, kBadArtFormat);
        break;
    }
    const u32 pixelBytes = u32(s32(bits) / 8) << 0xa;
    const u32 shapeBytes = pixelBytes + 0x14;
    const u32 shape = allocate(app, kShapeBufferTag, shapeBytes);
    const u32 pixels = allocate(app, kShapeBufferTag, kArtShapeBytes);
    ea::clearBytes(app, shape, shapeBytes);
    if (clearWord == 0)
        ea::fillBytes(app, shape + 0x10, pixelBytes, 0xff);
    const u32 kind = kindWord & 0xff;
    putByte(app, shape, 0);
    putHalf(app, shape + 4, kArtSide);
    put(app, shape, at(app, shape) | kind);
    putHalf(app, shape + 6, kArtSide);
    // The side as the code has it at 0x4d37a0, which takes all four.
    shapeToPixels(app, pixels, shape, &clearWord, &app->getMemory<u32>(formatAt), kArtSide);
    release(app, shape);
    release(app, pixels);
    return port::driver::tAlloc(app, size, size, at(app, formatAt), 0, 0);
}


/* ---- A message across the screen ---- */

constexpr u32 kMessageLine = 0x115;
constexpr u32 kMessageEnding = 0x540208;
constexpr u32 kMessageScaleAgain = 0x540210;
constexpr float kMessageScale = 0.8f;  // [0x54020c]
constexpr u32 kFont87 = 0x57;
constexpr u32 kBoxColour = 0x7f000000, kBorderColour = 0xff488cfd;

/* port_text's textWidthWithOverhang (0x4d1480): text `text`; the width it leaves on the x87's
 * stack, taken off. */
nfs::Float textWidth(App* app, u32 text)
{
    return nfs::Float(port::text::textMeasuredWithOverhang(app, text).value);
}

/* The same of a host string (port_text's host textMeasuredWithOverhang). */
nfs::Float textWidth(App* app, const char* text)
{
    return nfs::Float(port::text::host::textMeasuredWithOverhang(app, text).value);
}

/* 0x47d1d0 (renderhud::drawBox), a box with its border: its four corners (x, y as floats' bits),
 * whether filled, its colour -- its stdcall words, the only ones it reads. */
void drawBox(App* app, u32 left, u32 top, u32 right, u32 bottom, u32 filled, u32 colour)
{
    frontend::renderhud::drawBox(app, left, top, right, top, right, bottom, left, bottom, filled, colour);
}

/* 0x4c5c00's core: line 0x115 of the game's text (with its ending) in a box in the middle of the
 * view, but while paused: drawn into both buffers, a flip after each; then the race's frame ended.
 * The view's rectangle (0x4beb80: port_text's viewport) and the text the host's; the x87's
 * operations as the code does them. */
void waitMessage(App* app)
{
    s32 viewLeft, viewTop, viewWidth, viewHeight;
    static_cast<void>(port::text::host::viewport(app, viewLeft, viewTop, viewWidth, viewHeight));
    if (s32(gameSettings(app).replayMode) > 1)
        return;
    port::driver::sync(app, 0);
    port::driver::window(app, 2);
    const u32 line = languageText(app, kMessageLine);
    // The line and its ending after it, as the code's inlined strcpy and strcat copy them.
    std::string text = &app->getMemory<char>(line);
    text += &app->getMemory<char>(kMessageEnding);
    // The text at the view's height over 480.
    const nfs::Float scale =
        fp::mul(fp::mul(nfs::Float(viewWidth), nfs::Float(kMessageScale)),
                nfs::Float(floatAt(app, kMessageScaleAgain)));
    setTextScale(app, bitsOf(float(scale)));
    const nfs::Float width = textWidth(app, text.c_str());
    const s32 textWide = chop(app, width);
    const u32 fontHeight = u32(port::text::characterHeight(app, kFont87));
    const u32 lineHeight = u32(frontend::hudrecords::characterDrop(app, kFont87));
    // Integers as the code works them out: wrapping, halved and quartered towards 0.
    const auto halved = [](u32 value) { return u32(s32(value) / 2); };
    const auto asFloat = [](u32 value) { return bitsOf(float(nfs::Float(s32(value)))); };
    const u32 high = fontHeight + lineHeight;
    // The text's place: the view's middle less half the text.
    const u32 middle = halved(u32(viewWidth)), middleY = halved(u32(viewHeight));
    const u32 textLeft = middle - halved(u32(textWide)), textTop = middleY - halved(high);
    // The box: three quarters of the text's width either side, a line up and down.
    const u32 reach = u32(s32(u32(textWide) * 3) / 4);
    const u32 left = asFloat(middle - reach), right = asFloat(reach + middle);
    const u32 top = asFloat(middleY - high), bottom = asFloat(middleY + high);
    port::driver::window(app, 2);
    for (int pass = 0; pass < 2; ++pass)
    {
        drawBox(app, left, top, right, bottom, 1, kBoxColour);
        drawBox(app, left, top, right, bottom, 0, kBorderColour);
        drawText(app, text.c_str(), textLeft, textTop);
        port::text::fontsDrawn(app);
        flushFlip(app);
    }
    collide::fogColour(app);
}

/* ---- The HUD editor's frame ---- */

constexpr u32 kFrameMesh = 0x559a20;         // twelve corners of kCornerBytes: x, y, ..., the colour at +0x10
constexpr u32 kFrameScaleX = 0x539b94, kFrameScaleY = 0x539b9c, kFrameThickness = 0x539b98;
constexpr u32 kFrameMarginX = 0x539ba0, kFrameMarginY = 0x539ba4;
constexpr u32 kFrameAll = 0x559ba0, kFrameClippedBoth = 0x559c40;  // the lines' index lists
constexpr u32 kFrameClippedLeft = 0x559be0, kFrameClippedRight = 0x559c10;

/* fcom and fnstsw's C0, as the code tests it: a below b, or either NaN. */
bool belowOrUnordered(nfs::Float a, nfs::Float b)
{
    return !(a >= b);
}

// A HUD element: +6 its left and +8 its top (words), +0x60 its right and +0x64 its bottom.
constexpr u32 kElementLeft = 6, kElementTop = 8, kElementRight = 0x60, kElementBottom = 0x64;

/* 0x459440's core: the HUD editor's frame about `element` (made room about by the mode's width),
 * drawn as a mesh of lines in `colour` -- the side that is off the screen left out.  The x87's
 * operations as the code does them, each float stored where it stores one; its compares (fcom,
 * fnstsw) as float compares that give what C0 and C3 give, NaN too. */
void editorFrame(App* app, u32 element, u32 colour)
{
    const auto loadFloat = [&](u32 address) { return nfs::Float(floatAt(app, address)); };
    const auto word16 = [&](u32 address) { return nfs::Float(nfs::s16(half(app, address))); };
    const auto integer = [&](u32 address) { return nfs::Float(s32(at(app, address))); };
    const auto corner = [](u32 n) { return kFrameMesh + n * kCornerBytes; };
    const nfs::Float width = integer(kModeWidth);
    const nfs::Float scaledX = fp::mul(width, loadFloat(kFrameScaleX));
    const nfs::Float scaledY = fp::mul(width, loadFloat(kFrameScaleY));
    const nfs::Float thickness = loadFloat(kFrameThickness);
    const float roomX = float(fp::mul(scaledX, thickness));
    const float roomY = float(fp::mul(thickness, scaledY));
    const nfs::Float right = integer(element + kElementRight);
    const nfs::Float left = word16(element + kElementLeft);
    const float leftEdge = float(fp::add(left, loadFloat(kFrameMarginX)));
    const float rightEdge = float(fp::add(right, loadFloat(kFrameMarginY)));
    for (u32 n = 0; n < 0xc; ++n)
        put(app, corner(n) + kCornerColour, colour);
    // The left edge kept on the screen.
    const u32 leftX = belowOrUnordered(0.0, nfs::Float(leftEdge)) ? bitsOf(leftEdge) : 0;
    const nfs::Float frameLeft = word16(element + kElementLeft);
    const nfs::Float frameRight = integer(element + kElementRight);
    for (const u32 n : {11u, 10u, 1u, 0u})
        put(app, corner(n), leftX);
    putFloat(app, corner(9), float(fp::add(frameLeft, nfs::Float(roomX))));
    putFloat(app, corner(8), float(fp::sub(frameRight, nfs::Float(roomX))));
    const nfs::Float innerLeft = loadFloat(corner(9)), innerRight = loadFloat(corner(8));
    putFloat(app, corner(2), float(innerLeft));
    putFloat(app, corner(3), float(innerRight));
    // The right edge kept on the screen.
    const float lastX = float(nfs::Float(s32(at(app, kModeWidth) - 1)));
    const u32 rightX =
        belowOrUnordered(nfs::Float(rightEdge), nfs::Float(lastX)) ? bitsOf(rightEdge) : bitsOf(lastX);
    const float top = float(word16(element + kElementTop));
    const float bottom = float(integer(element + kElementBottom));
    for (const u32 n : {7u, 6u, 5u, 4u})
        put(app, corner(n), rightX);
    putFloat(app, corner(5) + 4, float(fp::add(nfs::Float(top), nfs::Float(roomY))));
    putFloat(app, corner(11) + 4, float(fp::sub(nfs::Float(bottom), nfs::Float(roomY))));
    const nfs::Float innerTop = loadFloat(corner(5) + 4), innerBottom = loadFloat(corner(11) + 4);
    for (const u32 n : {4u, 3u, 2u, 1u})
        put(app, corner(n) + 4, bitsOf(top));
    putFloat(app, corner(0) + 4, float(innerTop));
    for (const u32 n : {10u, 9u, 8u, 7u})
        put(app, corner(n) + 4, bitsOf(bottom));
    putFloat(app, corner(6) + 4, float(innerBottom));
    sendState(app, thrash::kStateTexture, 0);
    // Which sides are off the screen: the lines of all, or of those on it.
    const bool leftOff = nfs::Float(0.0) > nfs::Float(leftEdge);  // C0 and C3 clear: above, not NaN
    const bool rightOff =
        belowOrUnordered(nfs::Float(s32(at(app, kModeWidth) - 1)), nfs::Float(rightEdge));
    u32 lines = kFrameAll, count = 8;
    if (leftOff && rightOff)
        lines = kFrameClippedBoth, count = 4;
    else if (leftOff || rightOff)
        lines = leftOff ? kFrameClippedLeft : kFrameClippedRight, count = 6;
    port::driver::drawLineMesh(app, count, kFrameMesh, lines);
}

}  // namespace graphics

namespace graphics
{

/* ---- Loading a race ---- */

constexpr u32 kMenuControl = 0x79f3f4, kRaceControl = 0x79f3ec;  // the x87's words, the menus' and a race's
constexpr u32 kLoadingOff = 0x55e88c;

namespace
{

/* fninit and fldcw [0x79f3f4]: the menus' precision.  The arithmetic is the game's single precision at all times
 * (fp::), so there is nothing to set. */
void menuPrecision(nfs::App* app)
{
    static_cast<void>(app);
}

/* fninit, fnstcw [0x79f3ec], the word kept as the menus' and its precision
 * cleared, fldcw: the race's. */
void racePrecision(nfs::App* app)
{
    constexpr u16 kInitialControl = 0x7f;  // the word fninit leaves (nfs::FloatEnv::init): single precision
    putHalf(app, kRaceControl, kInitialControl);
    u32 controlWord = at(app, kRaceControl);
    put(app, kMenuControl, controlWord);
    controlWord &= 0xfffff0ff;
    put(app, kRaceControl, controlWord);
}

}  // namespace

constexpr u32 kLoadingPictures = 0x57126b, kPictureChoices = 0x552938;
constexpr u32 kLoadingPath = 0x7a3134;

constexpr u32 kBackslash = 0x539600;         // "\", what port::menus' 0x4529a0 ends a path with
constexpr u32 kTrackPictureName = 0x53be00, kCarPictureName = 0x53be10, kLoadingShapeName = 0x53be20;
// The race's entries: a player's 0x6c bytes (its car among them).
constexpr u32 kEntryBytes = 0x6c;

/* A host path ended with a backslash as port::menus' 0x4529a0 ends one: the game's "\" after it,
 * unless its last character is one. */
void appendBackslash(App* app, std::string& path)
{
    if (path.empty() || path.back() != '\\')
        path += &app->getMemory<char>(kBackslash);
}

/* sprintf onto the end of a host path, as the code finds it (its inlined strlen). */
void appendFormatted(App* app, std::string& text, u32 format, u32 firstWord, u32 secondWord)
{
    text += formatted(app, format, arena::Words{firstWord, secondWord});
}

/* Port: the loading bar paced as the Modern Patch paces it.
 *
 * Drawn at most every kBarPeriod.  The game moves it after every texture of the track -- 157 to 278
 * of them -- and every move drew it into both buffers, two flips, each held to its frame by the
 * frame cap: up to 18 s of a load spent waiting on the bar.  A move sooner than the period after
 * the last one drawn is not drawn (the system's tasks still run); a move to 100 per cent always is.
 *
 * And it takes kBarSplash from the loading picture to its end, whatever the loading takes: the bar
 * shows no more than the share of that time gone, and once the time is up it goes on by at most
 * kBarStepMost a move drawn.  The race's load, all of it done, waits at 100 per cent until the bar
 * is there (loadingBarReached, frontend::gamesession::raceLoad).  Any key but Escape (and Android's
 * Back, its Escape) or a click cuts the time short -- a mouse's button, or a tap, which on the
 * loading screen is the pointer's as in the menus (pointerTick) -- and the bar then runs to its
 * end at kBarStepMost a move.  Escape stops the load as ever (0x4a33d0).
 *
 * The loading screen's start (loadingScreenShown) starts it all over, its first move drawn. */
namespace
{
using BarClock = std::chrono::steady_clock;
constexpr BarClock::duration kBarPeriod = std::chrono::milliseconds(50);
constexpr BarClock::duration kBarSplash = std::chrono::seconds(5);
constexpr float kBarStepMost = 5.0f;   // per cent a move drawn, once the time is up
BarClock::time_point s_barDrawn, s_barStart;
bool s_barDrawnYet = false;
bool s_barTimed = false;               // the time still holds the bar back
float s_barShown = 0.0f;               // the per cent last drawn
bool s_barReached = true;              // the last move asked for was drawn as it was asked
std::atomic<bool> s_barHurried{false};
bool s_barWatching = false;
u32 s_barClicks = 0;                   // nfs::Mouse::presses() as the loading screen came up

/* SDL's event watch, on whatever thread an event comes in: a key that hurries the bar. */
bool SDLCALL barHurryWatch(void* /*userdata*/, SDL_Event* event)
{
    switch (event->type)
    {
    case SDL_EVENT_KEY_DOWN:
        if (!event->key.repeat && event->key.scancode != SDL_SCANCODE_ESCAPE
            && event->key.scancode != SDL_SCANCODE_AC_BACK)
            s_barHurried.store(true, std::memory_order_relaxed);
        break;
    default:
        break;
    }
    return true;
}

/* The bar started over for a new loading screen. */
void barStarted()
{
    if (!s_barWatching)
    {
        SDL_AddEventWatch(barHurryWatch, nullptr);
        s_barWatching = true;
    }
    s_barHurried.store(false, std::memory_order_relaxed);
    s_barClicks = nfs::Mouse::presses();
    s_barStart = BarClock::now();
    s_barDrawnYet = false;
    s_barTimed = true;
    s_barShown = 0.0f;
    s_barReached = true;
}

/* The per cent to draw for a move to `asked`, or nullopt when this move is not drawn. */
std::optional<float> barPaced(float asked)
{
    const BarClock::time_point now = BarClock::now();
    if (s_barHurried.load(std::memory_order_relaxed) || nfs::Mouse::presses() != s_barClicks)
        s_barTimed = false;
    if (asked < 100.0f && s_barDrawnYet && now - s_barDrawn < kBarPeriod)
        return std::nullopt;
    float shown = asked;
    const BarClock::duration gone = now - s_barStart;
    bool stepped = true;
    if (s_barTimed && gone < kBarSplash)
    {
        const float allowed = 100.0f * std::chrono::duration<float>(gone).count()
                              / std::chrono::duration<float>(kBarSplash).count();
        if (allowed <= asked)
        {
            shown = allowed;
            stepped = false;
        }
    }
    else
        s_barTimed = false;
    if (stepped && shown > s_barShown + kBarStepMost)
        shown = s_barShown + kBarStepMost;
    s_barDrawn = now;
    s_barDrawnYet = true;
    s_barShown = shown;
    return shown;
}
}  // namespace

/* Port: whether the last move of the loading bar was drawn where it was asked to go (kBarSplash). */
bool loadingBarReached()
{
    return s_barReached;
}

/* 0x494fa0's core: the loading screen put up as a race loads (but with it turned off): the race's
 * track's picture -- one of its several in turn, or the car's when there is none or [0x6fd4fc] asks
 * for it -- loaded and shown in both buffers; the textures let go of, and the race's x87 precision
 * set.  The picture's path made on the host.  The code copies the track's 16-byte id into its
 * frame for load::numberOf, which reads those bytes only: it is handed them where they are.  The
 * Nothing when the loading screen is off. */
void loadingScreenShown(App* app)
{
    if (at(app, kLoadingOff) != 0)
        return;
    barStarted();  // port: the bar paced over again (kBarSplash)
    menuPrecision(app);
    const u32 car = gameSettings(app).entryAt(gameSettings(app).localPlayer * kEntryBytes).car;
    const u32 trackName = load::idOf(app, car);
    const u32 id = load::numberOf(app, trackName);
    // 0x43bcb0 (gamesession's loadingScreenFlag): always 1, what the loading screen asks; it reads no register.
    const u32 pictures = frontend::gamesession::loadingScreenFlag(app);
    std::string name = &app->getMemory<char>(kLoadingPath);
    appendBackslash(app, name);
    // Which of the track's pictures: the next in turn, by their count.
    const u8 turn = byte(app, kLoadingPictures);
    const s32 choice = byte(app, kPictureChoices + turn);
    const u32 which = u32(s32(choice % s32(pictures)));
    putByte(app, kLoadingPictures, u8(turn + 1));
    appendFormatted(app, name, kTrackPictureName, id, which);
    const bool exists = ea::host::fileThere(app, name.c_str());
    if (!exists || (std::uint8_t(gameSettings(app).raceFlags) & 2))
    {
        // The car's picture instead.
        name = &app->getMemory<char>(kLoadingPath);
        appendBackslash(app, name);
        appendFormatted(app, name, kCarPictureName, gameSettings(app).track, 0);
    }
    const u32 qfs = frontend::draw::host::loadQfsFlags(app, name.c_str(), 0x10u);
    const u32 shape = frontend::ealibrary::shapeFileFind(app, qfs, kLoadingShapeName);
    for (int buffer = 0; buffer < 2; ++buffer)
    {
        windowTakenAndCleared(app);
        render::loadingPictureShown(app, shape);
        flipAndWait(app);
    }
    if (qfs != 0)
        release(app, qfs);
    port::driver::tReset(app);
    racePrecision(app);
}

constexpr u32 kLoadingBar = 0x55e4c4;        // four corners of kCornerBytes
constexpr u32 kLoadingAll = 0x53be30;        // 100, a double: the most of [esp+4]
constexpr u32 kLoadingPerCent = 0x53be38;    // a double
constexpr u32 kLoadingBarHeight = 0x53be44;
constexpr float kLoadingBarEnd = 6.3e+02f;  // [0x53be40]

constexpr u32 kBarTop = 0x43e08000, kBarBottom = 0x43ea8000;  // 449.0f and 469.0f, on a 480 line screen
constexpr u32 kBarFull = 0x42ca0000;          // 101.0f

/* native_vertices' polygon (0x4c12e0) for the loading bar: its four corners. */
void drawBar(App* app)
{
    drawQuad(app, kLoadingBar, kLoadingBar + kCornerBytes, kLoadingBar + 2 * kCornerBytes,
             kLoadingBar + 3 * kCornerBytes);
}

/* 0x495230's core: the loading bar at *perCent per cent (a float's bits: 101 past 100, written back
 * there, then the bar's share) drawn after the loading text, in both buffers, while the loading text
 * is up; the system's tasks run first.  The menus' x87 precision while it draws, the race's after.
 * The x87's operations as the code does them, each float stored where it stores one; its compare
 * (fcom, fnstsw) a float compare that gives what C0 gives, NaN too.
 * Port: paced, not every move drawn, and below 100 per cent into one buffer only (kBarSplash). */
void loadingProgress(App* app, u32* perCent)
{
    const auto perCentValue = [&]() { return floatOf(*perCent); };
    const auto setPerCent = [&](float value) { *perCent = bitsOf(value); };
    port::stream::runDueTasks(app, 0u);
    if (at(app, kLoadingTextShown) == 0)
    {
        s_barReached = true;  // port: no bar to wait for (kBarSplash)
        return;
    }
    // port: the bar paced (kBarSplash): drawn where barPaced says, or not at all.
    const float asked = perCentValue();
    const std::optional<float> paced = barPaced(asked);
    if (!paced)
    {
        s_barReached = false;
        return;
    }
    s_barReached = *paced == asked;
    setPerCent(*paced);
    const bool full =
        !belowOrUnordered(nfs::Float(perCentValue()), nfs::Float(app->getMemory<double>(kLoadingAll)));
    port::driver::sync(app, 0);
    port::driver::window(app, 2);
    menuPrecision(app);
    if (!belowOrUnordered(nfs::Float(perCentValue()), nfs::Float(app->getMemory<double>(kLoadingAll))))
        *perCent = kBarFull;
    const nfs::Float scaled =
        fp::mul(nfs::Float(perCentValue()), nfs::Float(app->getMemory<double>(kLoadingPerCent)));
    const nfs::Float left = nfs::Float(floatAt(app, kLoadingTextX));
    const nfs::Float room = fp::sub(nfs::Float(kLoadingBarEnd), left);
    setPerCent(float(scaled));
    const nfs::Float width = fp::mul(room, nfs::Float(perCentValue()));
    const nfs::Float height =
        fp::mul(nfs::Float(perCentValue()), nfs::Float(floatAt(app, kLoadingBarHeight)));
    const auto corner = [](u32 n) { return kLoadingBar + n * kCornerBytes; };
    putFloat(app, corner(0), float(left));
    putFloat(app, corner(3), float(left));
    put(app, corner(0) + 4, kBarTop);
    put(app, corner(1) + 4, kBarTop);
    put(app, corner(2) + 4, kBarBottom);
    put(app, corner(3) + 4, kBarBottom);
    const s32 shade = chop(app, height);
    putFloat(app, corner(1), float(fp::add(left, width)));
    const u32 colour = (u32(shade) << 0x10) - 0x1000000;
    const nfs::Float right = nfs::Float(floatAt(app, corner(1)));
    put(app, corner(1) + kCornerColour, colour);
    put(app, corner(2) + kCornerColour, colour);
    putFloat(app, corner(2), float(right));
    // 0x495190 with the bar's four corners.
    frontend::gamesession::barScale(app, corner(0), corner(1), corner(2), corner(3));
    for (u32 n = 0; n < 4; ++n)
        putClipCode(app, corner(n));
    sendState(app, thrash::kStateTexture, 0);
    // port: both buffers only at 100 per cent; below it the other catches up at the next move drawn.
    const int buffers = full ? 2 : 1;
    for (int buffer = 0; buffer < buffers; ++buffer)
    {
        if (buffer == 1)
            port::driver::sync(app, 0);
        drawBar(app);
        flushFlip(app);
    }
    racePrecision(app);
}

/* ---- The game's main ---- */

constexpr u32 kStartFlags = 0x55eb2e;        // bit 0x20 and 0x10: two ways of starting straight into a race
constexpr u32 kDebugOutput = 0x5643fc, kErrorWhere = 0x564408;  // native_game's

namespace
{

/* The menus' settings for a start straight into a race (kStartFlags' 0x20, `second` its 0x10), as
 * the code writes them: the quick race's 0x12 bytes at 0x556382 cleared first (memset),
 * and the two ways' words alike but for 0x5562b6's and 0x55621e's. */
void quickRaceSet(App* app, bool second)
{
    crt::memset(app, 0x556382, 0, 0x12);
    const u8 letters[] = {0x32, 0x33, 0x34, 0x38, 0x3b, 0x3f, 0x40, 0x38};
    for (u32 i = 0; i < 8; ++i)
        putByte(app, 0x55b041 + i, letters[i]);
    for (const u32 at16 : {0x5562b8u, 0x556220u, 0x556222u, 0x556264u, 0x55637cu, 0x55620au, 0x556286u, 0x556288u})
        putHalf(app, at16, 0);
    for (const u32 at16 : {0x556388u, 0x5562b4u, 0x55628au, 0x556224u, 0x556208u, 0x556262u})
        putHalf(app, at16, 1);
    putHalf(app, 0x5562b6, second ? 0 : 1);
    putHalf(app, 0x55621e, second ? 1 : 0);
    put(app, 0x554f50, 0);
}

}  // namespace

/* 0x4a39f0's core: the game's main, `argc` and `argv` the command line's: the checks before it
 * starts (a box if another copy runs), the settings' start-up ways (bits of [0x55eb2e], [0x55eb2f]:
 * the x87's exceptions unmasked), the menus and races in turn until the game quits -- each menu at
 * the menus' x87 precision, each race at its own --, the screen cleared and the sounds stopped, and
 * a key waited for if one is pending.  True when it returns.  The
 * game's code runs its body in a __try (Watcom's __TryInit, the level of its scopes set as it goes);
 * nothing raises an exception on the port, so the handlers, at 0x4a3afd and 0x4a3f7d, are never
 * reached: here it is plain code.
 *
 * Its locals are C++'s: sscanf's number, and the box's text, whose copy the code makes only to hand
 * over its first word. */
void gameRun(App* app, u32 argc, u32 argv)
{
    u32 next = 0xb, race = 0;
    crt::atexit(app, [](App* app) { frontend::simcameras::openWebPage(app); });
    if (frontend::appwindow::alreadyRunning(app) != 0)
    {
        // Another copy running: a box, and out.  The text is the address the code holds at nfs3.exe 0x4a3050,
        // a text in the data.
        constexpr u32 kAlreadyRunningText = 0x53c8fc;
        os::messageBox(arena::text(app, kAlreadyRunningText), arena::text(app, 0x53ce54), os::Box::plain);
        return;
    }
    // The game's version, its text where the network compares it, and its numbers read from it.
    frontend::appwindow::versionText(app, 0x55e898u, 0x1fu);
    u32 number = 0;
    crt::host::sscanf(app, arena::text(app, 0x55e898), 0x53ce68,
                      {&number, arena::memory(app, 0x55e8b8), arena::memory(app, 0x55e8ba)});
    if (frontend::appfiles::commandLineRead(app, argc, argv) == 0)
        return;
    // The system's error mode set (no box for a fault), twice around the probe: the port has none to
    // set.  The probe's read of [0x190] is skipped (SKIP_INSTRUCTIONS); the byte it went to is the
    // C++'s.
    put(app, kDebugOutput, 1);
    // The two ways of starting straight into a race: the menus' settings.
    if (byte(app, kStartFlags) & 0x20)
        quickRaceSet(app, false);
    if (byte(app, kStartFlags) & 0x10)
        quickRaceSet(app, true);
    // A debugging start (kStartFlags + 1, bit 2) unmasked the x87's exceptions with _control87: the port's
    // arithmetic raises none, so there is nothing to unmask.
    // The install's paths, and no disc looked for (0x4b6320): the port's install is the data's root
    // and there is no game disc.
    frontend::appfiles::installPathsSet(app);
    put(app, kErrorWhere, 0);
    frontend::gamesession::gameStart(app);
    if (byte(app, kStartFlags) & 0x20)
    {
        for (const u32 at16 : {0x554facu, 0x55500eu, 0x55513cu, 0x55519cu, 0x55519eu, 0x5551a0u})
            putHalf(app, at16, 0);
        for (const u32 at16 : {0x55519au, 0x5551a2u, 0x5551a4u})
            putHalf(app, at16, 1);
        port::text::loadedLanguageText(app, s32(gameSettings(app).language));
        put(app, 0x56446c, 1);  // the game's handler of the buttons let go is installed
        render::detailSettingsSet(app);
    }
    if (byte(app, kStartFlags) & 0x10)
    {
        for (const u32 at16 : {0x554faeu, 0x555010u, 0x55513cu, 0x55519cu, 0x5551a0u, 0x5551a2u, 0x55519eu})
            putHalf(app, at16, 0);
        putHalf(app, 0x55519a, 1);
        // 0x4a3690, gamesession's raceSession: the race's state machine, taking the mode and the replay.
        frontend::gamesession::raceSession(app, 0u, 0u);
    }
    else
        // The menus and races in turn, by what each says comes next, until 10.
        while (next != 0xa)
        {
            frontend::connect::flushKeys(app, 0xd);
            switch (next)
            {
            case 6:
            case 7:
                next = frontend::gamesession::raceSession(app, race, next == 7 ? 1u : 0u);
                race = 2;
                break;
            case 0xb:
                menuPrecision(app);
                next = frontend::menustart::frontEndStart(app);
                racePrecision(app);
                race = 0;
                break;
            case 0xc:
                menuPrecision(app);
                next = frontend::menuresults::postgameRun(app);
                racePrecision(app);
                race = 1;
                break;
            default:
                break;
            }
        }
    // The game quits: the screen cleared black and flipped, the sounds stopped.
    frontend::simeffects::removeNumberedFolders(app);
    frontend::menuwidgets::freeLanguageTexts(app);
    port::driver::window(app, 2);
    port::driver::setState(app, thrash::kStateClearColour, 0);
    port::driver::clearWindow(app);
    port::driver::pageFlip(app);
    frontend::appfiles::asyncShutdown(app);
    port::musicCopyDeleted(app);
    frontend::raceloading::freeCars(app);
    frontend::gamesession::gameEnd(app);
    // A key pending: each read, until none -- an extended one's second byte too.
    for (u32 pending = crt::kbhit(app); pending != 0; pending = crt::kbhit(app))
        if (crt::getch(app) == 0)
            crt::getch(app);
    crt::fflush(app, kStandardError);
    frontend::ealibrary::exitGameNow(app);
}

/* ---- The cabin's instruments ---- */

constexpr u32 kCabinTextures = 0x7922fc;     // 0x4d4ae0's: the cabin's textures, 0 for none
constexpr u32 kCabinFlags = 0x55eb2e;        // a byte
constexpr u8 kNoCabin = 0x20;                // kCabinFlags': no cabin view
constexpr u32 kDriverDirect3d = 0x40;        // kDriverFlags' bit for Direct3D

// THRASH_about's record as the cabin reads it: +0x70 the texture memory's bytes; +0x74 a word read
// both as flags (bit 0: 2 MB will do, bit 15: any will do) and, on Direct3D, as more bytes to add;
// the texture widths it takes from +0x10 to +0x14, the heights from +0x1c to +0x20.
constexpr u32 kAboutTextureBytes = 0x70, kAboutMoreBytes = 0x74, kAboutAnyWillDo = 0x75;
constexpr u32 kAboutWidestLeast = 0x10, kAboutWidestMost = 0x14;
constexpr u32 kAboutHighestLeast = 0x1c, kAboutHighestMost = 0x20;
constexpr s32 kCabinArtSide = 0x100;        // the dash's art: 256 by 256
constexpr s32 kCabinBytes = 0x400000, kCabinBytesWithFlag = 0x200000;

// The car's dash: "%s%s\car.viv" of the cars' folder and the car's name, its chunk "dash.qfs".
constexpr u32 kCarModel = 0x220, kCarModelNumber = 0x14;
constexpr u32 kCabinArchiveName = 0x53b6dc, kCarsFolder = 0x7a28b4;
constexpr u32 kLoadAlignment = 0x10;
constexpr u32 kDashChunk = 0x53b6ec;
constexpr u32 kDashTag = 0x53b6f8;           // what the dash's block is allocated as ("")

// The dash's shapes: its textures (0x4d4ae0, from "0000" to "0001", records of 0x2c from
// 0x791d70, +4 the texture), and the gear's eight pictures (0x4d4080: "geaR", "geaN", "gea1" to
// "gea6", eight bytes apart, records of 0x2c from 0x791c10).
constexpr u32 kDashFirstShape = 0x53b704, kDashLastShape = 0x53b6fc;
constexpr u32 kDashTextures = 0x791d70;
constexpr u32 kShapeRecordBytes = 0x2c, kShapeRecordTexture = 4;
constexpr u32 kGearShapeNames = 0x53b70c, kGearShapeNameBytes = 8;
constexpr u32 kGearTextures = 0x791c10;
constexpr u32 kGearPictures = 8, kGearTextureSide = 0x20, kGearTextureKind = 3;
constexpr u32 kShapePlace = 0xc;             // a shape's place: two 12-bit signed numbers
constexpr u32 kCabinGear = 0x55d6a4;         // whether the gear's pictures are loaded
constexpr u32 kCabinGearX = 0x55d69c, kCabinGearY = 0x55d6a0;

// The gauges' twelve words of eight bytes, from the dash: the first the gauges' art's place (x and y
// as 8.8 in the dash's textures), then the two needles.
constexpr u32 kCabinGauges = 0x792030, kCabinGaugesBytes = 0x60;
constexpr u32 kGaugesTexture = 0x7922e4;     // the dash's texture they are in
constexpr u32 kGaugesU = 0x7922d8, kGaugesV = 0x7922d4;
constexpr u32 kTexel = 0x53b75c;             // 1/256, a float
constexpr u32 kHalfTexel = 0x53b764;         // 1/512, a double

// A needle's words: its pivot, its scale's two values (+0xc: the speedometer's in km/h, else mph)
// and the dial's points they are at, x and y each.
constexpr u32 kNeedlePivotX = 0, kNeedlePivotY = 4, kNeedleKmh = 0xc;
constexpr u32 kNeedleLow = 0x10, kNeedleHigh = 0x14;
constexpr u32 kNeedleLowX = 0x18, kNeedleLowY = 0x1c, kNeedleHighX = 0x20, kNeedleHighY = 0x24;
constexpr u32 kCabinNeedle = 0x792040;       // the speedometer's
constexpr u32 kCabinOtherNeedle = 0x792068;  // the other's, its scale as it is
constexpr float kKmhToMetres = 0.2777778f;  // [0x53b74c]
constexpr float kMphToMetres = 0.44704726f;  // [0x53b750]; 1/3.6 and 0.44704, floats
constexpr u32 kNeedleShown = 0x7922d0, kOtherNeedleShown = 0x7922e8;
constexpr float kOneDown = -1.0f;  // [0x53b754]; -1.0f
constexpr float kHalfOfIt = 0.5f;  // [0x53b758]; 0.5f

namespace
{

// Where a needle's results go: turns a unit, its turn at 0 and its length.
struct NeedleSet
{
    u32 slope, start, length;
};
constexpr NeedleSet kNeedleSet = {0x7922e0, 0x7922f4, 0x7922dc};
constexpr NeedleSet kOtherNeedleSet = {0x7922ec, 0x7922f0, 0x7922f8};

/* carstate::targetOfCamera (0x422bd0) of player 0: the player's car record. */
u32 playerCar(App* app)
{
    return carstate::targetOfCamera(app, u32(0));
}

/* ea::loadQuietly (0x4e0fe0): the file named by the host string `name` loaded into a block of its
 * own, 0 for none (the alignment 0x10). */
u32 loadedQuietly(App* app, const char* name)
{
    return ea::host::loadQuietly(app, name, kLoadAlignment);
}

/* load::findEntry (0x4ea040): chunk `chunk` (its name) found in the archive at `archive`, its offset
 * written to `*offset` and another word to `*other`; nonzero when found. */
u32 chunkFound(App* app, u32 archive, u32 chunk, u32* offset, u32* other)
{
    return load::host::findEntry(app, archive, chunk, u32(0), offset, other).name;
}

/* 0x4d4ae0 (render::cabinTexturesMade): the dash's textures from its `shapes`, in `format` (a port:
 * 32-bit art asked for in 4444 stays 8888), into kDashTextures' records; a record written at `recordAt`.
 * It reads the shapes, two names, the records and its two words.  The textures, 0 for none. */
u32 dashTextures(App* app, u32 shapes, u32 format, u32* recordAt)
{
    return render::cabinTexturesMade(app, shapes, kDashFirstShape, kDashLastShape,
                                                                    kDashTextures, format, recordAt);
}

/* 0x4d4080 (rendereffects::loadShapeTexture): the shape named at `name` of `shapes` made a texture 0x20
 * wide into `record`, of its kind. */
void shapeTexture(App* app, u32 shapes, u32 name, u32 record)
{
    frontend::rendereffects::loadShapeTexture(app, shapes, name, kGearTextureSide, record, kGearTextureKind);
}

/* 0x4ea9c0 (stdcall: simcameras's angleOfFloatsValue, which leaves every register as it was): the angle
 * of (x, y) in turns, as the float the code stores it as. */
float angleOf(App* app, float y, float x)
{
    return float(frontend::simcameras::angleOfFloatsValue(app, bitsOf(y), bitsOf(x)));
}

/* 0x4ea920 (stdcall: simviews's squareRootOf, which leaves every register as it was): the square root
 * of `value` as it is. */
nfs::Float rootOf(App* app, float value)
{
    return nfs::Float(frontend::simviews::squareRootOf(app, bitsOf(value)));
}

/* An integer as the float fild and fstp make of it. */
float floatOfInteger(s32 value)
{
    return float(nfs::Float(value));
}

/* Whether the driver's texture memory and sizes take the dash's art: more than 4 MB (2 MB, or any,
 * by +0x74's flags; Direct3D's two words together first), and 256 within the widths and the heights
 * it takes. */
bool cabinArtTaken(App* app, u32 about, u8 driver)
{
    bool enough = (driver & kDriverSoftware) || (byte(app, about + kAboutAnyWillDo) & 0x80);
    if (!enough && (driver & kDriverDirect3d))
    {
        const u32 bytes = at(app, about + kAboutTextureBytes);
        const u32 together = at(app, about + kAboutMoreBytes) + bytes;
        enough = s32(together) > kCabinBytes;
    }
    if (!enough)
        enough = ((byte(app, about + kAboutMoreBytes) & 1) && s32(at(app, about + kAboutTextureBytes)) > kCabinBytesWithFlag)
                 || s32(at(app, about + kAboutTextureBytes)) > kCabinBytes;
    return enough && s32(at(app, about + kAboutWidestLeast)) <= kCabinArtSide
           && s32(at(app, about + kAboutWidestMost)) >= kCabinArtSide
           && s32(at(app, about + kAboutHighestLeast)) <= kCabinArtSide
           && s32(at(app, about + kAboutHighestMost)) >= kCabinArtSide;
}

/* The gear's pictures, for a dash of more than two shapes: the eight textures (kCabinGear set
 * before the first), and the place of the first (its shape's 12-bit x and y) as floats; else
 * kCabinGear 0. */
void gearLoaded(App* app, u32 shapes)
{
    // 0x4ea654: how many shapes `shapes` has.
    const u32 count = frontend::simviews::packCount(app, shapes);
    if (s32(count) <= 2)
    {
        put(app, kCabinGear, 0);
        return;
    }
    for (u32 gear = 0; gear < kGearPictures; ++gear)
    {
        if (gear == 0)
            put(app, kCabinGear, 1);
        shapeTexture(app, shapes, kGearShapeNames + kGearShapeNameBytes * gear,
                     kGearTextures + kShapeRecordBytes * gear);
    }
    // 0x4ef1e0: the shape named at kGearShapeNames of `shapes`.
    const u32 shape = frontend::ealibrary::shapeFileFind(app, shapes, kGearShapeNames);
    const u32 place = at(app, shape + kShapePlace);
    putFloat(app, kCabinGearX, floatOfInteger(s32(place << 20) >> 20));
    putFloat(app, kCabinGearY, floatOfInteger(s32(place << 4) >> 20));
}

/* Whether a needle moves: its two points differ.  1 or 0. */
u32 needleShown(App* app, u32 needle)
{
    return at(app, needle + kNeedleLowX) != at(app, needle + kNeedleHighX)
                   || at(app, needle + kNeedleLowY) != at(app, needle + kNeedleHighY)
               ? 1
               : 0;
}

/* One added to an angle in turns while it is below 0: fldz and fcom's "above", which a C++ compare
 * gives on every value, NaN (never) and -0 (equal) too. */
float upFromBelow(float turn)
{
    while (0.0f > turn)
        turn = float(fp::add(1.0, turn));
    return turn;
}

/* [kOneDown] added while its bits are above 1.0's as integers -- the code's compare, kept: it loops
 * on a NaN or an infinity of the plus sign as the code does. */
float downFromAbove(App* app, float turn)
{
    while (s32(bitsOf(turn)) > 0x3f800000)
        turn = float(fp::add(turn, nfs::Float(kOneDown)));
    return turn;
}

/* The pivot to one of a needle's points, x or y: the integers' difference. */
s32 fromPivot(App* app, u32 needle, u32 point, u32 pivot)
{
    return s32(at(app, needle + point) - at(app, needle + pivot));
}

struct NeedleTurns
{
    float low, high;
};

/* A needle's angles at its two points (atan2 of each against the pivot, the low's first), each
 * brought into [0, 1]. */
NeedleTurns needleTurns(App* app, u32 needle)
{
    const float lowX = floatOfInteger(fromPivot(app, needle, kNeedleLowX, kNeedlePivotX));
    const float lowY = floatOfInteger(fromPivot(app, needle, kNeedleLowY, kNeedlePivotY));
    const float low = angleOf(app, lowY, lowX);
    const float highX = floatOfInteger(fromPivot(app, needle, kNeedleHighX, kNeedlePivotX));
    const float highY = floatOfInteger(fromPivot(app, needle, kNeedleHighY, kNeedlePivotY));
    const float high = angleOf(app, highY, highX);
    NeedleTurns turns = {upFromBelow(low), upFromBelow(high)};
    turns.low = downFromAbove(app, turns.low);
    turns.high = downFromAbove(app, turns.high);
    return turns;
}

/* A needle set from its scale's values `low` and `high` and its turns there: the high's turn put
 * past the low's the way the scale runs (fcom's CF: below, or either NaN), then the turns a unit,
 * the turn at 0 and its length, the mean of the pivot's distances to its two points.  The x87's
 * operations as the code does them, each float stored where it stores one. */
void needleSet(App* app, u32 needle, NeedleTurns turns, float low, float high, const NeedleSet& set)
{
    if (belowOrUnordered(low, high))
    {
        if (belowOrUnordered(turns.high, turns.low))
            turns.high = float(fp::add(1.0, turns.high));
    }
    else if (belowOrUnordered(turns.low, turns.high))
        turns.low = float(fp::add(1.0, turns.low));
    const nfs::Float turn = fp::sub(turns.high, turns.low);
    const nfs::Float span = fp::sub(high, low);
    const nfs::Float perUnit = fp::div(turn, span);
    const nfs::Float lowX = nfs::Float(fromPivot(app, needle, kNeedleLowX, kNeedlePivotX));
    const nfs::Float lowXSquared = fp::mul(lowX, lowX);
    const nfs::Float lowY = nfs::Float(fromPivot(app, needle, kNeedleLowY, kNeedlePivotY));
    const nfs::Float lowYSquared = fp::mul(lowY, lowY);
    const float slope = float(perUnit);
    putFloat(app, set.slope, slope);
    const nfs::Float atHigh = fp::mul(high, slope);
    const float highX = floatOfInteger(fromPivot(app, needle, kNeedleHighX, kNeedlePivotX));
    const float lowSquared = float(fp::add(lowXSquared, lowYSquared));
    const float highY = floatOfInteger(fromPivot(app, needle, kNeedleHighY, kNeedlePivotY));
    putFloat(app, set.start, float(fp::sub(turns.high, atHigh)));
    const nfs::Float lowLength = rootOf(app, lowSquared);
    const float highSquared = float(fp::add(fp::mul(highX, highX), fp::mul(highY, highY)));
    const float lowLengthStored = float(lowLength);
    const nfs::Float highLength = rootOf(app, highSquared);
    putFloat(app, set.length,
             float(fp::mul(fp::add(highLength, lowLengthStored), nfs::Float(kHalfOfIt))));
}

/* The two needles, each when it moves: the speedometer's, its scale in km/h or mph made metres a
 * second (before its turns), and the other's, its scale as it is (after). */
void needlesSet(App* app)
{
    const u32 shown = needleShown(app, kCabinNeedle);
    put(app, kNeedleShown, shown);
    if (shown != 0)
    {
        const nfs::Float toMetres =
            at(app, kCabinNeedle + kNeedleKmh) != 0 ? kKmhToMetres : kMphToMetres;
        const float high = float(fp::mul(nfs::Float(s32(at(app, kCabinNeedle + kNeedleHigh))), toMetres));
        const float low = float(fp::mul(toMetres, nfs::Float(s32(at(app, kCabinNeedle + kNeedleLow)))));
        const NeedleTurns turns = needleTurns(app, kCabinNeedle);
        needleSet(app, kCabinNeedle, turns, low, high, kNeedleSet);
    }
    const u32 otherShown = needleShown(app, kCabinOtherNeedle);
    put(app, kOtherNeedleShown, otherShown);
    if (otherShown != 0)
    {
        const NeedleTurns turns = needleTurns(app, kCabinOtherNeedle);
        const float high = floatOfInteger(s32(at(app, kCabinOtherNeedle + kNeedleHigh)));
        const float low = floatOfInteger(s32(at(app, kCabinOtherNeedle + kNeedleLow)));
        needleSet(app, kCabinOtherNeedle, turns, low, high, kOtherNeedleSet);
    }
}

/* The gauges' art: its texture and its place in it (the first two words, 8.8: the whole and the
 * fraction as the compiler's division by 256 makes them, as idiv's, toward zero), half a texel in.
 * The y's whole. */
u32 gaugesPlaced(App* app)
{
    const s32 x = s32(at(app, kCabinGauges)), y = s32(at(app, kCabinGauges + 4));
    const u32 texture = u32(x / 0x100) * 2 + u32(y / 0x100);
    put(app, kGaugesTexture, at(app, kDashTextures + kShapeRecordTexture + kShapeRecordBytes * texture));
    const nfs::Float texel = floatAt(app, kTexel);
    const nfs::Float u = fp::mul(nfs::Float(x % 0x100), texel);
    const nfs::Float v = fp::mul(texel, nfs::Float(y % 0x100));
    const nfs::Float halfTexel = nfs::Float(app->getMemory<double>(kHalfTexel));
    putFloat(app, kGaugesU, float(fp::add(u, halfTexel)));
    putFloat(app, kGaugesV, float(fp::add(halfTexel, v)));
    return u32(y / 0x100);
}

}  // namespace

/* 0x488a80's core: the cabin's instruments loaded for the car -- but with no cabin, in a network
 * race, or where the driver's texture memory and sizes do not take its art: the dash's chunk
 * unpacked from the car's archive, its textures (asked for in 1555 on softtria, else in 4444), the gauges'
 * twelve words, the gear's pictures if it has them; each needle that moves set; and the gauges'
 * art placed when either does.  The archive's name the host's (the code's buffer for it was the frame's bottom
 * 0x104 bytes).  The result: THRASH_about's record, sprintf's answer when the archive or its dash
 * is not there (the frees leave it), 0 with neither needle, else the gauges' y's whole. */
u32 cabinLoaded(App* app)
{
    u32 other = 0, offset = 0;  // the two words findEntry writes
    u32 recordAt = 0;  // the record the dash's textures leave
    const u32 about = port::driver::about(app);
    put(app, kCabinTextures, 0);
    const u8 cabin = byte(app, kCabinFlags);
    if ((cabin & kNoCabin) || gameSettings(app).playMode == 1)
        return about;
    const u8 driver = byte(app, kDriverFlags);
    if (!cabinArtTaken(app, about, driver))
        return about;
    const u32 car = playerCar(app);
    // load::folderOf (0x4392b0): the name of the car's folder.
    const u32 carName = load::folderOf(app, placeAt<u32>(app, at(app, car + kCarModel) + kCarModelNumber));
    const std::string archiveName = formatted(app, kCabinArchiveName, arena::Words{kCarsFolder, carName});
    const u32 printed = u32(archiveName.size());  // sprintf's answer: the characters it wrote
    if (!ea::host::fileThere(app, archiveName.c_str()))
        return printed;
    const u32 archive = loadedQuietly(app, archiveName.c_str());
    if (archive == 0)
        return printed;
    if (chunkFound(app, archive, kDashChunk, &offset, &other) == 0)
    {
        release(app, archive);
        return printed;
    }
    const u32 chunk = offset + archive;
    // ea::packedSizeChecked (0x4f2710): the packed chunk's bytes unpacked.
    const u32 bytes = ea::packedSizeChecked(app, chunk);
    const u32 shapes = allocate(app, kDashTag, bytes);
    if (shapes == 0)
    {
        release(app, archive);
        return printed;
    }
    // ea::unpackChecked (0x4f2620): the packed chunk unpacked into the block.
    ea::unpackChecked(app, chunk, shapes);
    release(app, archive);
    // Its textures, and the gauges' words.
    const u32 format = (byte(app, kDriverFlags) & kDriverSofttria) ? kFormat1555 : kFormat4444;
    const u32 textures = dashTextures(app, shapes, format, &recordAt);
    put(app, kCabinTextures, textures);
    // 0x4f2460 (appwindow::shapeHotspots): what the record at `recordAt` holds.
    const u32 gauges = frontend::appwindow::shapeHotspots(app, recordAt);
    // The code's movsd's, two a gauge, the direction flag clear as Watcom's code has it.
    for (u32 offset = 0; offset < kCabinGaugesBytes; offset += 4)
        put(app, kCabinGauges + offset, at(app, gauges + offset));
    gearLoaded(app, shapes);
    release(app, shapes);
    needlesSet(app);
    if (at(app, kNeedleShown) == 0 && at(app, kOtherNeedleShown) == 0)
        return 0;  // the other needle's flag
    return gaugesPlaced(app);
}

void cabinInstrumentsLoaded(App* app)
{
    cabinLoaded(app);
}

/* ---- A message in the HUD ---- */

constexpr u32 kHudBoxes = 0x724258;          // a player's: 0x280 bytes of quads, 0x20 a corner
constexpr u32 kHudBoxTexture = 0x749a38, kHudFlashTexture = 0x8b4844;
constexpr u32 kHudTextScale = 0x791b50;
constexpr u32 kHalfAgain = 0x53b5ec;  // 0.5f
constexpr float kHalf = 0.5f;  // [0x53b5e8]

// A player's HUD box: three quads, then the flashing bar's two (kCornerBytes a corner, four a quad).
constexpr u32 kHudBoxBytes = 0x280, kHudQuadBytes = 0x80, kHudBarFirst = 0x180, kHudBarSecond = 0x200;
constexpr u32 kHudTextFont = 0x44;
constexpr u32 kWhite = 0xffffffff;

/* 0x482940's core: player `player`'s message box in the HUD, `text` in it: its three quads (textured
 * with [0x749a38]), the text centred in it in white at the HUD's scale, then the flashing bar over
 * it (one of two quads by the clock's half second, blended, [0x8b4844]).  The x87's operations as
 * the code does them, each float stored where it stores one.  The result: the last state's last
 * answer, or the bar's first corner when that state is not sent. */
u32 messageBoxDrawn(App* app, u32 player, u32 text)
{
    const u32 box = kHudBoxes + player * kHudBoxBytes;
    const auto quad = [&](u32 corner0) {
        port::driver::drawQuad(app, corner0, corner0 + kCornerBytes, corner0 + 2 * kCornerBytes,
                               corner0 + 3 * kCornerBytes);
    };
    sendState(app, thrash::kStateTexture, at(app, kHudBoxTexture));
    quad(box);
    quad(box + kHudQuadBytes);
    quad(box + 2 * kHudQuadBytes);
    setTextScale(app, at(app, kHudTextScale));
    const float modeWidth = float(nfs::Float(s32(at(app, kModeWidth))));
    put(app, kTextColour, kWhite);
    const nfs::Float width = textWidth(app, text);
    // The text's left: the box's middle less half its width (chopped).
    const nfs::Float left = fp::mul(fp::sub(nfs::Float(modeWidth), width), nfs::Float(kHalf));
    const float boxHeight =
        float(fp::sub(nfs::Float(floatAt(app, box + 0x44)), nfs::Float(floatAt(app, box + 4))));
    const s32 x = chop(app, left);
    const u32 textHeight = u32(port::text::characterHeight(app, kHudTextFont));
    // Its top: the box's top and half of what its height leaves.
    const nfs::Float spare = fp::sub(nfs::Float(boxHeight), nfs::Float(s32(textHeight)));
    const nfs::Float top =
        fp::add(fp::mul(spare, nfs::Float(floatAt(app, kHalfAgain))), nfs::Float(floatAt(app, box + 4)));
    const s32 y = chop(app, top);
    drawText(app, text, u32(x), u32(y));
    port::text::fontsDrawn(app);
    sendState(app, thrash::kStateBlend, 1);
    sendState(app, thrash::kStateTexture, at(app, kHudFlashTexture));
    const u32 bar = box + (s32(at(app, kTicks) & 0x3f) < 0x20 ? kHudBarFirst : kHudBarSecond);
    quad(bar);
    return stateSet(app, thrash::kStateBlend, 0, bar).lastAnswer;
}

void messageBox(App* app, u32 player, u32 text)
{
    messageBoxDrawn(app, player, text);
}

/* ---- A race's frame ---- */

constexpr u32 kRaceView = 0x7a3d14;          // the view drawn
constexpr u32 kTimes = 0x7a3cf0;             // what each stage took, the last one's into here
constexpr u32 kRaceHudOff = 0x7d36a0, kRaceViewPaused = 0x7a3d10;

/* 0x4bc160's core: a frame of the race's view for `pass` (0 the main one, 1 the mirror, others
 * neither): the frame's lists set up, the sky (0x4782e0), the view (0x41b9b0), the effects, the
 * cars, the smoke and the rest -- each stage timed (0x4bc030 with what 0x4bc000 or the stage gave
 * back), or without the z-buffer ([0x7a3a60] 0) gathered from the depth buckets (0x4c7580) as one
 * stage; then the HUD for the main pass
 * (0x482b00) or the mirror's frame (0x484030), and the countdown.  A stage gives its time back
 * as Watcom returns a record: into the frame, as deep as the code has it, for the stages
 * (rendercars's, raceloading's, rendereffects's, racetick's) write their lists in the game's memory.  The stages' own results
 * are read by nothing here: each is handed the view (or the countdown) and the record explicitly. */
void raceFrameDrawn(App* app, u32 pass)
{
    // The stages' records, two words each, as the code's frame holds them: the sky's, the stages' timed ones, the last
    // stage's and the three effects'.
    u32 sky[2] = {}, stageA[2] = {}, stageB[2] = {}, stageC[2] = {}, lastStage[2] = {}, effects[3][2] = {};
    // The time a stage gave back copied to kTimes (two movsd) and kept: 0x4bc030 draws the list
    // of the view from kTimes.
    const auto keep = [&](const u32* record) {
        put(app, kTimes, record[0]);
        put(app, kTimes + 4, record[1]);
        frontend::rendercars::host::drawListPlain(app, kRaceView, &app->getMemory<u32>(kTimes));
    };
    // A stage timed by 0x4bc000 after it (1, and the stage's record), into the stage's record.
    const auto timed = [&](u32* record) {
        frontend::rendercars::host::flushAndList(app, 1, record);
        keep(record);
    };
    // The main pass's layers (native_collide's, which do nothing), each handed its `layer`.
    const auto layers = [&](u32 first, u32 second) {
        if (pass == 0)
        {
            collide::firstLayerNothing(app, first);
            collide::secondLayerNothing(app, second);
        }
    };
    if (pass == 0)
        collide::secondLayerNothing(app, 0);
    collide::forgetStates(app);
    frontend::rendereffects::clearBuckets(app, 1);
    frontend::rendereffects::clearFarBuckets(app);
    frontend::rendereffects::clearDepthBuckets(app);
    // The sky's record: 0x4782e0 takes the race view and where its two words go.
    frontend::raceloading::skyViewTo(app, kRaceView, sky);
    keep(sky);
    layers(0, 1);
    // The record of the last stage before the rest, which 0x4c7580 and 0x4c76e0 gather into.
    if (at(app, kDriverOnCard) == 0)
    {
        render::viewPassDrawn(app, kRaceView);
        layers(1, 2);
        frontend::rendereffects::skidMarksDraw(app, kRaceView);
        frontend::rendercars::cars(app, kRaceView);
        frontend::rendereffects::particlesPass(app, kRaceView);
        frontend::rendereffects::depthBucketsGather(app, lastStage);
    }
    else
    {
        render::viewPassDrawn(app, kRaceView);
        timed(stageA);
        layers(1, 2);
        frontend::rendereffects::skidMarksDraw(app, kRaceView);
        timed(stageB);
        frontend::rendercars::cars(app, kRaceView);
        timed(stageC);
        frontend::rendereffects::particlesPass(app, kRaceView);
        frontend::rendereffects::farBucketsGather(app, lastStage);
    }
    keep(lastStage);
    for (u32 step = 0; step < 3; ++step)
    {
        u32* const record = effects[step];
        if (step == 0)
            frontend::racetick::weatherOnView(app, kRaceView, record);
        else if (step == 1)
            frontend::rendereffects::sparksPass(app, kRaceView, record);
        else
            frontend::rendereffects::dropsPass(app, kRaceView, record);
        keep(record);
    }
    bool hud = true;
    if (pass == 0)
    {
        frontend::raceloop::useClip(app, kModeRect);
        collide::textStates(app);
        render::hudDrawn(app, kRaceView);
    }
    else if (pass == 1)
    {
        frontend::raceloop::viewForHud(app, kRaceView);
        collide::textStates(app);
        frontend::hudlayout::flushFrameQueue(app);
    }
    else
        hud = false;
    if (hud)
    {
        collide::hudStates(app);
        frontend::raceloop::viewForScene(app, kRaceView);
    }
    if (pass == 0)
    {
        if (at(app, kRaceHudOff) == 0 && at(app, kRaceViewPaused) == 0)
            render::countdownDrawn(app);
        collide::firstLayerNothing(app, 2);
    }
}

}  // namespace graphics
}  // namespace nfs3hp
