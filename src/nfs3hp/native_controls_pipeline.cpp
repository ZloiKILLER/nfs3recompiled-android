#include "game_settings.h"
#include "native_controls_devices.h"
#include "native_controls_input.h"
#include "native_controls_pipeline.h"
#include "native_controls_queue.h"
#include "native_frontend_eadisplay.h"
#include "native_game.h"
#include "native_arena.h"

#include <SDL3/SDL.h>
#include <atomic>
#include <optional>
#include <type_traits>

/* The controls read and turned into the players' actions every frame of a
 * race.  The game's code calls each by the name it has here.
 *
 * A control is a dword as the control sets have it (native_controls_
 * devices.cpp): its device's number in the top four bits, its kind in the low
 * byte -- 0 none, 1 an axis's half, 2 a button, 3 a hat's direction, 4 a key
 * -- and what of the device between.  As a race starts, the players' sets are
 * laid out by action into the race's table at 0x79c340: 12 actions the first
 * player's, 12 the second's (two on one screen), then the 32 function keys';
 * each joystick a control is on goes into the list at 0x5eff20 (device
 * numbers, bytes, up to a negative one).  Every frame each joystick listed is
 * read into its 0x84 bytes from 0x5eff30, and each player's actions made
 * four bytes at 0x79c338 (the second's at 0x79c33c): the steering, -0x7f
 * left to 0x7f right, the throttle, the brake, 0 to 0xff, and a bit each of 8
 * more actions; the function keys' 32 bits go into a ring of 32 at 0x79c2b8.
 * The four bytes are handed on to the race's queue of inputs (0x4c6530, the
 * network's 0x4c60c0), which feeds the cars.
 *
 * Each is a typed function under a name of its own.  The kinds' functions, which the code calls
 * through its table at 0x554e34, are chosen by the kind; the joysticks' reading,
 * the device sets and the queue are their files' typed functions, called as
 * C++ (their headers), and so are the keys' state (0x4eb1c0) and the
 * memory's clearing. */
namespace nfs3hp
{
namespace controls
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u32;
using nfs::u8;
using nfs::s32;
using App = nfs::App;

// The joysticks read: their list (bytes, up to a negative one), each one's
// 0x84 bytes -- a DIJOYSTATE, x at 0, y at 4, the buttons' bytes at 0x30;
// its axes at 0x50, its buttons as bits at 0x70, its hats at 0x74.
constexpr u32 kPolled = 0x5eff20;
constexpr u32 kJoysticks = 0x5eff30;
constexpr u32 kJoystickBytes = 0x84;
constexpr u32 kAllJoysticksBytes = 0x840;
constexpr u32 kJoystickButtons = 0x5eff60, kJoystickAxes = 0x5eff80, kJoystickHats = 0x5effa4;
constexpr u32 kJoystickX = 0, kJoystickY = 4, kJoystickHeld = 0x70;
// A joystick's x or y off its middle, as the menus' arrows take it.
constexpr s32 kJoystickLow = 0x7f, kJoystickHigh = 0x17d;
// A joystick's arrows: the keys a joystick works when the race's menus are
// up -- 4 left, 8 right, 1 up, 2 down, 0x10 a button (Enter).
constexpr u32 kJoystickArrows = 0x5f0770;
constexpr u8 kArrowUp = 1, kArrowDown = 2, kArrowLeft = 4, kArrowRight = 8, kArrowEnter = 0x10;
constexpr u32 kLeftKey = 0x4b, kRightKey = 0x4d, kUpKey = 0x48, kDownKey = 0x50, kEnterKey = 0x1c;
constexpr u32 kTabKey = 0xf;
// The keys' state, a byte each by scan code; the one keyHeld clears.
constexpr u32 kKeys = 0x564818;
constexpr u32 kClearedKey = 0x56484f;
// A control's kind (saved in config.dat).
constexpr u32 kNone = 0, kAxis = 1, kButton = 2, kHat = 3, kKey = 4, kControlDown = 5;
// What the kinds' functions answer: held, or how far, 0 to 0xff.
constexpr u32 kHeld = 0xff, kHalfway = 0x80;
// The race's actions: each slot a control, from 0x79c340 -- the first
// player's 12, the second's 12, the 32 function keys' from 0x79c3a0 -- and
// the players' four bytes each from 0x79c338.
constexpr u32 kSlots = 0x79c340, kSlotsBytes = 0x160;
constexpr u32 kPlayerSlots = 12, kBitActions = 8;
constexpr u32 kActions = 0x79c338, kSecondActions = 0x79c33c;
constexpr u32 kFunctionKeys = 0x79c3a0, kFunctionKeyCount = 0x20;
constexpr u32 kFunctionKeyRing = 0x79c2b8, kFunctionKeyFrame = 0x79c4ac, kRingMask = 0x1f;
constexpr u32 kHeldBefore = 0x79c1b0, kHeldBeforeBytes = 8;
constexpr u32 kFunctionKeyRingBytes = 0x80, kOtherRing = 0x79c238;
// Three function keys' slots that are number keys chosen in the options.
constexpr u32 kNumberSlots[] = {0x79c3a8, 0x79c3ac, 0x79c3b0};
// A player's set: the steering's halves, then the rest by offset.
constexpr u32 kSetSteerLeft = 4, kSetSteerRight = 0, kSecondSet = 0x34;
// The race.
constexpr u32 kOneMode = 0, kSplitMode = 1;
constexpr u32 kRaceMenu = 0x7d36a0;        // nonzero: the race's menus up
constexpr u32 kRaceMenuToo = 0x7d36a8;
constexpr u32 kReplayFrames = 0x560104;
constexpr u32 kQueueStopped = 0x560108;
constexpr s32 kReplayShown = 2;

std::atomic<bool> s_playerAway{false};  // port: playerAway

/* `bytes` at `from` cleared (0x4e070c); where the clearing stopped, as it
 * leaves eax. */
u32 zeroFill(App* app, u32 from, u32 bytes)
{
    const u32 end = ea::clearBytes(app, from, bytes);
    return end;
}

/* Key `key`'s state (eadisplay's, 0x4eb1c0), nonzero held. */
u32 keyState(App* app, u32 key)
{
    return frontend::eadisplay::keyStateByte(app, key);
}

/* movsx of a control's low byte: its kind. */
u32 kindOf(u32 control)
{
    return u32(s32(control << 24) >> 24);
}

u32 buttonDown(App* app, u32 control);
u32 hatDirection(App* app, u32 control);
u32 axisInto(App* app, u32 control);
u32 keyDown(App* app, u32 control);
u32 controlDown(App* app, u32 control);

/* Control `control` asked of kind `kind`'s function (the kind numbers are saved in config.dat): what it
 * answers, held 0xff or how far 0 to 0xff.  The six kinds are none, an axis, a button, a hat, a key and a
 * key or one of the others; any other kind answers 0. */
u32 askKind(App* app, u32 kind, u32 control)
{
    switch (kind)
    {
    case kNone:
        return 0u;
    case kAxis:
        return axisInto(app, control);
    case kButton:
        return buttonDown(app, control);
    case kHat:
        return hatDirection(app, control);
    case kKey:
        return keyDown(app, control);
    case kControlDown:
        return controlDown(app, control);
    default:
        return 0u;
    }
}

/* The same, of the control's own kind. */
u32 askKind(App* app, u32 control)
{
    return askKind(app, kindOf(control), control);
}

/* A control's device: its top four bits. */
u32 deviceOf(u32 control)
{
    return control >> 28;
}

/* 0x431580: no joystick read: their states cleared, their list empty.  Where
 * the clearing stopped, as the code leaves eax. */
u32 forgetJoysticks(App* app)
{
    const auto stopped = zeroFill(app, kJoysticks, kAllJoysticksBytes);
    putByte(app, kPolled, 0xff);
    return stopped;
}

/* 0x4315a0: each joystick listed read into its state (0x4358f0), cleared if
 * it gives none; and, when the race's menus are up or a replay plays and Tab
 * is not held, the first joystick read made the menus' arrows and Enter
 * (0x5f0770): its x or y off its middle, a button held.  A joystick read
 * after the arrows were set adds none. */
void readPolledJoysticks(App* app)
{
    put(app, kJoystickArrows, 0);
    for (u32 entry = kPolled;; ++entry)
    {
        const u32 number = kindOf(byte(app, entry));  // movsx: a negative byte ends the list
        if (s32(number) <= -1)
            break;
        const auto read = controls::readState(app, number, kJoysticks + number * kJoystickBytes);
        if (read == 0)
        {
            // None read: its state cleared, by the number the list has now.
            const u32 again = kindOf(byte(app, entry));
            zeroFill(app, again * kJoystickBytes + kJoysticks, kJoystickBytes);
            continue;
        }
        if (at(app, kRaceMenu) == 0 && s32(gameSettings(app).replayMode) < kReplayShown)
            continue;
        if (at(app, kJoystickArrows) != 0)
            continue;
        const auto tab = keyState(app, kTabKey);
        if (tab != 0)
            continue;
        const u32 state = read;
        const s32 x = s32(at(app, state + kJoystickX));
        if (x < kJoystickLow)
            putByte(app, kJoystickArrows, byte(app, kJoystickArrows) | kArrowLeft);
        else if (x > kJoystickHigh)
            putByte(app, kJoystickArrows, byte(app, kJoystickArrows) | kArrowRight);
        const s32 y = s32(at(app, state + kJoystickY));
        if (y < kJoystickLow)
            putByte(app, kJoystickArrows, byte(app, kJoystickArrows) | kArrowUp);
        else if (y > kJoystickLow)
            putByte(app, kJoystickArrows, byte(app, kJoystickArrows) | kArrowDown);
        if (at(app, state + kJoystickHeld) != 0)
            putByte(app, kJoystickArrows, byte(app, kJoystickArrows) | kArrowEnter);
    }
}

/* 0x431690: joystick `number` put on the list of those read, if it is not on
 * it already.  Returns its entry in the list, or the list's end where it went,
 * as the code leaves eax. */
u32 listJoystick(App* app, u32 number)
{
    u32 entry = kPolled;
    for (;; ++entry)
    {
        const u32 listed = kindOf(byte(app, entry));
        if (s32(listed) <= -1 || listed == number)
            break;
    }
    if (s32(kindOf(byte(app, entry))) < 0)
    {
        putByte(app, entry + 1, 0xff);
        putByte(app, entry, u8(number));
    }
    return entry;
}

/* 0x4316c0: 0xff if control's button is held on its joystick, else 0. */
u32 buttonDown(App* app, u32 control)
{
    const u32 button = control << 4 >> 12;
    return byte(app, button + deviceOf(control) * kJoystickBytes + kJoystickButtons) != 0 ? kHeld : 0;
}

/* 0x4316f0: 0xff if control's hat points its direction, else 0. */
u32 hatDirection(App* app, u32 control)
{
    const u32 hat = control << 4 >> 24;
    const u32 direction = control << 12 >> 20;
    return direction == at(app, deviceOf(control) * kJoystickBytes + hat * 4 + kJoystickHats) ? kHeld : 0;
}

/* 0x431740: how far control's axis is into its half, 0 to 0xff: the axis's
 * value over 0x100 from the half's start (bits 16-23) towards its end (bits
 * 8-15) doubled, 0xff past the end, 0 short of the start.  A half starting at
 * 0 gives the value undoubled, as does one ending at 0 from 0xff -- the whole
 * axis, a pedal's. */
u32 axisInto(App* app, u32 control)
{
    const u32 axis = control << 4 >> 28;
    const s32 value = s32(at(app, deviceOf(control) * kJoystickBytes + axis * 4 + kJoystickAxes)) >> 8;
    const s32 start = s32(control << 8 >> 24), end = s32(control << 16 >> 24);
    if (start < end)
    {
        // The half rising from its start to its end.
        if (value < start)
            return 0;
        if (value > end)
            return kHeld;
        if (start == 0)
            return u32(value);
        return (u32(value) - u32(start)) * 2;
    }
    if (start == end)
        return 0;
    // The half falling from its start to its end.
    if (value < end)
        return kHeld;
    if (value > start)
        return 0;
    const u32 into = u32(start) - u32(value);
    if (start == 0xff)
        return into;
    return into + into;
}

/* 0x4317d0: 0xff if control's key is held, else 0.  Held, it clears the
 * state of key 0x37 (the keypad's *, Print Screen's) as it answers --
 * whichever key it is. */
u32 keyDown(App* app, u32 control)
{
    const u32 key = control << 8 >> 16 & 0xff;
    if (byte(app, key + kKeys) == 0)
        return 0;
    putByte(app, kClearedKey, 0);
    return kHeld;
}

/* 0x43188d: whether control, of a kind not a key, is held: an axis more than
 * half into its half, the others what their kind's function says. */
u32 heldByKind(App* app, u32 control, u32 kind)
{
    if (kind == kAxis)
        return s32(axisInto(app, control)) <= s32(kHalfway) ? 0 : kHeld;
    return askKind(app, kind, control);
}

/* 0x431800: 0xff if control is held, else 0: a key held, or one of the
 * menus' arrows or Enter a joystick works (0x5f0770); the others by kind. */
u32 controlDown(App* app, u32 control)
{
    const u32 kind = kindOf(control);
    if (kind != kKey)
        return heldByKind(app, control, kind);
    const u32 key = control << 8 >> 16;  // the code does not mask it to a byte here
    if (byte(app, key + kKeys) != 0)
        return kHeld;
    if (at(app, kJoystickArrows) == 0)
        return 0;
    const u8 arrows = byte(app, kJoystickArrows);
    if ((key == kLeftKey && (arrows & kArrowLeft)) || (key == kRightKey && (arrows & kArrowRight))
        || (key == kUpKey && (arrows & kArrowUp)) || (key == kDownKey && (arrows & kArrowDown))
        || (key == kEnterKey && (arrows & kArrowEnter)))
        return kHeld;
    return 0;
}

/* 0x48f940: control made action `action`'s in the race's table, and its
 * joystick, if it is on one, read every frame.  Returns eax as the code
 * leaves it: the joystick's entry in the list, else the control's kind. */
u32 bindAction(App* app, u32 action, u32 control)
{
    put(app, action * 4 + kSlots, control);
    const u32 kind = kindOf(control);
    if (kind != kNone && kind != kKey)
        return listJoystick(app, deviceOf(control));
    return kind;
}

/* The rest of a player's set at `set` bound from slot `first`: the
 * throttle, the brake and the rest, two of them into the function keys'
 * slots -- in the code's order, the last two either way round. */
void bindPlayerRest(App* app, u32 first, u32 set, bool lastSwapped)
{
    const u32 slots[] = {2, 3, 0x2d, 0x2e, 6, 7, 8, 9, 5};
    const u32 from[] = {8, 0xc, 0x24, 0x1c, 0x10, 0x20, 0x14, 0x18, 0x28};
    for (int i = 0; i < 9; ++i)
    {
        const u32 slot = slots[i] < 0x2d ? first + slots[i] : slots[i] + (first ? 2 : 0);
        bindAction(app, slot, settingsAt<u32>(app, set + from[i]));
    }
    if (lastSwapped)
    {
        bindAction(app, first + 0xa, settingsAt<u32>(app, set + 0x30));
        bindAction(app, first + 0xb, settingsAt<u32>(app, set + 0x2c));
    }
    else
    {
        bindAction(app, first + 0xb, settingsAt<u32>(app, set + 0x2c));
        bindAction(app, first + 0xa, settingsAt<u32>(app, set + 0x30));
    }
}

/* A player's steering at `set` bound from slot `first`: its halves the other
 * way round when the steering is mirrored, in the code's order. */
void bindSteering(App* app, u32 first, u32 set, bool mirrored)
{
    if (mirrored)
    {
        bindAction(app, first + 1, settingsAt<u32>(app, set + kSetSteerLeft));
        bindAction(app, first, settingsAt<u32>(app, set + kSetSteerRight));
    }
    else
    {
        bindAction(app, first, settingsAt<u32>(app, set + kSetSteerLeft));
        bindAction(app, first + 1, settingsAt<u32>(app, set + kSetSteerRight));
    }
}

/* 0x48f1f0: the race's table of actions (0x79c340) made from the players'
 * control sets (0x4904d0, by the mode): each player's 12 -- the steering's
 * halves the other way round if 0x6fd4c4 says so -- and their 4 function
 * keys; three function keys the number keys the options chose.  Returns the
 * last number key's control, as the code leaves eax. */
u32 bindPlayers(App* app)
{
    const u32 set = controls::playersSets(gameSettings(app).playMode);
    if (gameSettings(app).playMode == kSplitMode)
    {
        bindSteering(app, 0, set, gameSettings(app).mirrored != 0);
        bindPlayerRest(app, 0, set, false);
        // The second player's, 13 slots on.
        bindSteering(app, kPlayerSlots, set + kSecondSet, gameSettings(app).mirrored != 0);
        bindPlayerRest(app, kPlayerSlots, set + kSecondSet, false);
    }
    else
    {
        bindSteering(app, 0, set, gameSettings(app).mirrored != 0);
        bindPlayerRest(app, 0, set, true);
    }
    // The number keys: the options' number less one, 9 for none, the key 2 on (1 to 0).
    u32 control = 0;
    for (int i = 0; i < 3; ++i)
    {
        const u32 number = gameSettings(app).feedKeys[i];
        control = ((number != 0 ? number - 1 : 9) << 8) + 0x204;
        put(app, kNumberSlots[i], control);
    }
    return control;
}

/* 0x48f970: the function keys' own keys (0x79c3a0 on, the first none): Esc,
 * Tab, F3, F5 to F9, F11, F12, the keypad's + and -.  Returns the last key's
 * control written but one, as the code leaves eax. */
u32 bindOwnKeys(App* app)
{
    const u32 keys[][2] = {{0x04, 0x104},  {0x1c, 0x5804}, {0x20, 0x5704}, {0x3c, 0x4e04}, {0x40, 0x4a04},
                             {0x38, 0xf04},  {0x24, 0x3d04}, {0x30, 0x3f04}, {0x34, 0x4004}, {0x2c, 0x4104},
                             {0x50, 0x4204}, {0x48, 0x4304}, {0x00, 0}};
    for (const auto& key : keys)
        put(app, kFunctionKeys + key[0], key[1]);
    return 0x4304;
}

/* 0x48f4f0: the race's controls as it starts: no joystick read, the
 * actions' table, the players' buttons held before, the function keys' ring
 * and another cleared; then the players' controls and the function keys
 * bound.  Returns eax as the code leaves it. */
u32 startControls(App* app)
{
    forgetJoysticks(app);
    const u32 cleared[][2] = {{kSlots, kSlotsBytes},
                                {kHeldBefore, kHeldBeforeBytes},
                                {kFunctionKeyRing, kFunctionKeyRingBytes},
                                {kOtherRing, kFunctionKeyRingBytes}};
    for (const auto& c : cleared)
        zeroFill(app, c[0], c[1]);
    bindPlayers(app);
    return bindOwnKeys(app);
}

/* 0x48fa10: the players' four bytes handed on to the race's queue of
 * inputs, which the cars take theirs from a frame at a time: both players'
 * on one screen (the second's only if the first's was taken), this
 * machine's player's alone, or -- in a race over the network -- sent too
 * (0x4c60c0).  Not while the queue is stopped; in a replay only the frames
 * counted, while the race's menus are not up. */
void handOnActions(App* app)
{
    if (s32(gameSettings(app).replayMode) > 1)
    {
        if (at(app, kRaceMenu) == 0 && at(app, kRaceMenuToo) == 0)
            put(app, kReplayFrames, at(app, kReplayFrames) + 1);
        return;
    }
    if (at(app, kQueueStopped) != 0)
        return;
    const u32 mode = gameSettings(app).playMode;
    if (mode == kSplitMode)
    {
        // The second's only if the first's was queued.
        if (controls::queuePlayerInput(app, 0, kActions) != 0)
            controls::queuePlayerInput(app, 1, kSecondActions);
        return;
    }
    if (mode == kOneMode)
    {
        controls::queuePlayerInput(app, gameSettings(app).localPlayer, kActions);
        return;
    }
    // port: whatever was held when the player left the app would go on being held: nothing let it go.
    if (s_playerAway)
        put(app, kActions, 0);
    controls::sendInput(app, kActions);
}

}  // namespace

/* 0x48f550: a frame of the race's controls: the joysticks read; each
 * player's four bytes (0x79c338, the second's on) made from the table of
 * actions -- the steering the right half's amount less the left's, halved;
 * the throttle's, the brake's amounts; a bit each of the next 8 held -- then
 * the function keys' 32 bits into their ring; and handed on. */
void readControls(App* app)
{
    readPolledJoysticks(app);
    u32 slot = kSlots;
    u32 actions = kActions;
    for (u32 player = 0;;)
    {
        // The steering, the throttle, the brake: each kind's function asked, none's too.
        const auto left = askKind(app, at(app, slot));
        const auto right = askKind(app, at(app, slot + 4));
        putByte(app, actions, u8(s32(right - left) >> 1));
        const auto throttle = askKind(app, at(app, slot + 8));
        putByte(app, actions + 1, u8(throttle));
        const auto brake = askKind(app, at(app, slot + 0xc));
        putByte(app, actions + 2, u8(brake));
        // The next 8 as bits, a control of none skipped.
        slot += 0x10;
        u8 bits = 0;
        for (u32 bit = 0; bit < kBitActions; ++bit, slot += 4)
        {
            const u32 control = at(app, slot);
            if (kindOf(control) == kNone)
                continue;
            const auto held = askKind(app, control);
            if (held != 0)
                bits |= u8(1u << bit);
        }
        actions += 4;
        putByte(app, actions - 1, bits);
        const u32 mode = gameSettings(app).playMode;
        if (mode != kSplitMode)
        {
            slot += kPlayerSlots * 4;
            break;
        }
        player += mode;
        if (s32(player) >= 2)
            break;
    }
    // The function keys, a bit each, the first the lowest.
    u32 bits = 0;
    for (u32 key = 0; key < kFunctionKeyCount; ++key, slot += 4)
    {
        const u32 control = at(app, slot);
        bits >>= 1;
        if (kindOf(control) == kNone)
            continue;
        const auto held = controlDown(app, control);
        if (held != 0)
            bits |= 0x80000000;
    }
    const u32 frame = at(app, kFunctionKeyFrame) + 1;
    put(app, kFunctionKeyFrame, frame);
    put(app, (frame & kRingMask) * 4 + kFunctionKeyRing, bits);
    handOnActions(app);
}

/* The typed cores for callers that call them as C++ (native_controls_pipeline.h). */
u32 playersBound(App* app)
{
    return bindPlayers(app);
}

u32 raceControlsStarted(App* app)
{
    return startControls(app);
}

void playerAway(bool away)
{
    s_playerAway = away;
}

}  // namespace controls
}  // namespace nfs3hp
