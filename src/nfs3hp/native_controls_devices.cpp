#include "game_settings.h"
#include "native_controls_devices.h"
#include "native_ea_memory.h"
#include "native_arena.h"
#include "crt.h"

#include <cstdint>
#include <optional>

/* The control sets the game makes for the devices it knows by name.
 *
 * A control set is 13 dwords, one an action -- steering either way, the
 * pedals, the hand brake, the gears, the view and the rest -- each the
 * device's number in its top four bits and what of it works the action
 * below: an axis's half (0x80ff01 and 0x7f0001 the first axis, 0x180ff01 and
 * 0x17f0001 the second, 0x280ff01 and 0x27f0001 the third), a button (2 +
 * 0x100 times its number), a key.  One player's set is at 0x6fd20c; when two
 * play on one screen, the first's is at 0x6fd240 and the second's after it.
 * The keyboard's defaults, the one player's and the two players' together,
 * are data in the code at 0x490430 and 0x490464 (which the disassembly takes
 * for a function, 0x490430: it is never called).
 *
 * Each is a typed function under a name of its own.  The keyboard's sets go
 * into the players' sets by the game's memmove (0x4ea4f0) from the code's
 * bytes, where the game's code first copies them into its frame and then
 * from there.  A known controller's set is the function's own, its words put
 * into the players' set as that copy puts them. */
namespace nfs3hp
{
namespace controls
{

namespace
{

using arena::at;
using nfs::u32;
using nfs::u8;
using App = nfs::App;

/* A word of the settings block by its name (every set here is in it). */
void put(App* app, u32 name, u32 value)
{
    settingsAt<u32>(app, name) = value;
}

constexpr u32 kSetBytes = 0x34;             // 13 actions
constexpr u32 kSplitMode = 1;               // the mode two play on one screen in
// Controllers: 0x88 bytes each from 0x6fc970: its kind (a DirectInput
// joystick's subtype: 2 a joystick, 4 a game pad), its name, its buttons (a
// bit each), whether it has a second axis.
constexpr u32 kDeviceBytes = 0x88;
constexpr u32 kJoystick = 2, kGamePad = 4;
// The keyboard's defaults: one player's set (nfs3.exe 0x490430) and the two players' two sets (0x490464).
constexpr u32 kKeyboardSingle[13] = {0x00004d04, 0x00004b04, 0x00004804, 0x00005004, 0x20003904, 0x41001e04,
                                     0x5a002c04, 0x43002e04, 0x48002304, 0x42003004, 0x52001304, 0x53001f04,
                                     0x4c002604};
constexpr u32 kKeyboardSplit[26] = {0x00004d04, 0x00004b04, 0x00004804, 0x00005004, 0x00005204, 0x00004904,
                                    0x00005104, 0x4b002504, 0x4d003204, 0x00004704, 0x00004f04, 0x50001904,
                                    0x4c002604, 0x47002204, 0x44002004, 0x52001304, 0x46002104, 0x20003904,
                                    0x41001e04, 0x5a002c04, 0x51001004, 0x57001104, 0x45001204, 0x58002d04,
                                    0x53001f04, 0x59001504};
// What of a controller works an action: below its number's four bits.
constexpr u32 kFirstHigh = 0x80ff01, kFirstLow = 0x7f0001;    // the first axis's halves
constexpr u32 kSecondLow = 0x17f0001, kSecondHigh = 0x180ff01;  // the second's
constexpr u32 kButton0 = 2, kButton1 = 0x102;               // + 0x100 a button
constexpr u32 kButton2 = 0x202, kButton3 = 0x302;
constexpr u32 kKey = 0x45001204;                            // a key: 'E' (0x12), whatever the device
// The actions' places in a set: steering, the pedals, the hand brake, the
// gears, the view.
constexpr u32 kSteerRight = 0, kSteerLeft = 4, kThrottle = 8, kBrake = 0xc, kHandBrake = 0x10;
constexpr u32 kGearUp = 0x14, kGearDown = 0x18, kView = 0x1c;
// The texts the known controllers' names are looked for by.
constexpr u32 kSideWinderGamePadName = 0x53bbe0, kGravisGripName = 0x53bc00, kWingManForceName = 0x53bc0c;
constexpr u32 kCombatStickName = 0x53bc24, kSideWinderProName = 0x53bc3c, kSideWinderWheelName = 0x53bc58;
constexpr u32 kSteeringWheelName = 0x53bc84;

const DeviceRecord& device(App* app, u32 controller)
{
    return gameSettings(app).deviceAt(controller * kDeviceBytes);
}

/* What of controller works an action: its number in the top four bits. */
u32 ofController(u32 controller, u32 code)
{
    return (controller << 28) + code;
}

/* The game's memmove (0x4ea4f0, ea::moveMemory): `bytes` from `from` to `to`. */
void copy(App* app, u32 from, u32 to, u32 bytes)
{
    ea::moveMemory(app, to, from, bytes);
}

}  // namespace

/* 0x4904d0: the players' control sets in `mode`: the two players' on one
 * screen in mode 1, else the one player's. */
u32 playersSets(u32 mode)
{
    return mode == kSplitMode ? SETTINGS_ADDRESS(controls[1]) : SETTINGS_ADDRESS(controls[0]);
}

u32 keyboardDefault(u32 i)
{
    return i < 13 ? kKeyboardSingle[i] : i < 39 ? kKeyboardSplit[i - 13] : 0;
}

namespace
{

/* 0x4905b0: the control set at `set` made the players' in `mode`: in mode 1
 * the first's (`which` 0), the second's (1) or -- two sets at `set` -- both
 * (another); else the one player's. */
void makePlayers(App* app, u32 mode, u32 set, u32 which)
{
    if (mode != kSplitMode)
        copy(app, set, SETTINGS_ADDRESS(controls[0]), kSetBytes);
    else if (which == 0)
        copy(app, set, SETTINGS_ADDRESS(controls[1]), kSetBytes);
    else if (which == 1)
        copy(app, set, SETTINGS_ADDRESS(controls[2]), kSetBytes);
    else
        copy(app, set, SETTINGS_ADDRESS(controls[1]), 2 * kSetBytes);
}

/* makePlayers of one set the caller holds: its 13 words into the players'
 * set in `mode`, in order, as the game's memmove copies them -- in mode 1 the
 * first's (`which` 0) or the second's (1); else the one player's. */
void makePlayers(App* app, u32 mode, const u32 (&set)[13], u32 which)
{
    const u32 to = mode != kSplitMode ? SETTINGS_ADDRESS(controls[0])
                   : which == 0      ? SETTINGS_ADDRESS(controls[1])
                                     : SETTINGS_ADDRESS(controls[2]);
    for (u32 i = 0; i < 13; ++i)
        put(app, to + 4 * i, set[i]);
}

/* 0x490610: whether `controller`'s name has the text at `text` in it (the
 * game's strstr, native crt::strstr; edx as it leaves it). */
bool nameHas(App* app, u32 controller, u32 text)
{
    const u32 found = crt::strstr(
        app, controller * kDeviceBytes + SETTINGS_ADDRESS(devices[0].name), text);
    return found != 0;
}

/* 0x490c40: the keyboard's controls in `mode`: in mode 1 the two players'
 * defaults for both when `which` is 2, else the one player's for the second
 * player; else the one player's for the one player. */
void keyboardSets(App* app, u32 mode, u32 which)
{
    if (mode != kSplitMode)
        makePlayers(app, mode, kKeyboardSingle, 0);
    else if (which == 2)
    {
        for (u32 i = 0; i < 26; ++i)
            put(app, SETTINGS_ADDRESS(controls[1]) + 4 * i, kKeyboardSplit[i]);
    }
    else
        makePlayers(app, mode, kKeyboardSingle, mode);
}

/* A known controller's set: the 13 actions' codes (below the device's four
 * bits; kKey as it is), `controller`'s name to have `name` in it, made the
 * players' in `mode` -- the second's in mode 1 for any controller but the
 * first.  The set is made before the name is looked at, as the code does.
 * Whether it was that controller. */
bool namedSet(App* app, u32 mode, u32 controller, const u32 (&codes)[13], u32 name)
{
    u32 set[13];
    for (u32 i = 0; i < 13; ++i)
        set[i] = codes[i] == kKey ? kKey : ofController(controller, codes[i]);
    const bool named = nameHas(app, controller, name);
    if (!named)
        return false;
    makePlayers(app, mode, set, controller != 0 ? 1 : 0);
    return true;
}

const u32 kSideWinderGamePad[13] = {kFirstHigh, kFirstLow, 0x2, 0x102, 0x202, 0x702, 0x602,
                                      0x302, 0x402, kKey, 0x902, 0x802, 0x502};
const u32 kGravisGrip[13] = {kFirstHigh, kFirstLow, 0x2, 0x102, 0x202, 0x502, 0x402,
                               0x302, 0x702, kKey, 0x902, 0x802, 0x602};
// The pedals on its third axis's halves.
const u32 kWingManForce[13] = {kFirstHigh, kFirstLow, 0x27f0001, 0x280ff01, 0x2, 0x102, 0x302,
                                 0x202, 0x802, 0x402, 0x702, 0x602, 0x502};
// The throttle on its second axis.
const u32 kCombatStick[13] = {kFirstHigh, kFirstLow, kSecondLow, 0x2, kSecondHigh, 0x602, 0x702,
                                0x402, 0x102, 0x302, 0x202, 0x802, 0x502};
const u32 kSideWinderPro[13] = {kFirstHigh, kFirstLow, 0x702, 0x602, 0x2, 0x202, 0x502,
                                  0x102, 0x802, kKey, 0x902, 0x402, 0x302};
// The pedals on its second axis.
const u32 kSideWinderWheel[13] = {kFirstHigh, kFirstLow, kSecondLow, kSecondHigh, 0x2, 0x702, 0x602,
                                    0x302, 0x102, kKey, 0x202, 0x402, 0x502};

/* 0x490b30: a "CH Steering Wheel"'s: the keyboard's set, and over it
 * steering and the pedals on its axes -- buttons 2 and 3 for the pedals
 * without a second -- the hand brake and the view on its first two buttons,
 * as it has them, the set then made the players' again.  Its set is found
 * from the players' by the controller's number, the second player's past the
 * one player's when one plays (as the other kinds' are).  Whether it was one. */
bool steeringWheelSet(App* app, u32 mode, u32 controller)
{
    const u32 sets = playersSets(mode);
    const bool named = nameHas(app, controller, kSteeringWheelName);
    if (!named)
        return false;
    const u32 set = sets + controller * kSetBytes;
    const u32 which = controller != 0 ? 1 : 0;
    keyboardSets(app, mode, which);
    if (device(app, controller).axisMask != 0)
    {
        put(app, set + kSteerRight, ofController(controller, kFirstHigh));
        put(app, set + kSteerLeft, ofController(controller, kFirstLow));
    }
    const bool second = device(app, controller).axisMask != 0;
    put(app, set + kThrottle, ofController(controller, second ? kSecondLow : kButton2));
    put(app, set + kBrake, ofController(controller, second ? kSecondHigh : kButton3));
    if (u8(device(app, controller).buttonMask) & 1)
        put(app, set + kHandBrake, ofController(controller, kButton0));
    if (u8(device(app, controller).buttonMask) & 2)
        put(app, set + kView, ofController(controller, kButton1));
    makePlayers(app, mode, set, which);
    return true;
}

/* 0x490640: `controller`'s controls in `mode` if the game knows it by its
 * name, the known ones tried in the code's order: whether it did. */
bool knownSet(App* app, u32 mode, u32 controller)
{
    static const struct
    {
        const u32 (*codes)[13];
        u32 name;
    } known[] = {{&kSideWinderGamePad, kSideWinderGamePadName}, {&kGravisGrip, kGravisGripName},
                 {&kWingManForce, kWingManForceName},           {&kSideWinderPro, kSideWinderProName},
                 {&kSideWinderWheel, kSideWinderWheelName},     {nullptr, kSteeringWheelName},
                 {&kCombatStick, kCombatStickName}};
    for (const auto& k : known)
    {
        const bool done = k.codes ? namedSet(app, mode, controller, *k.codes, k.name)
                                  : steeringWheelSet(app, mode, controller);
        if (done)
            return true;
    }
    return false;
}

/* A controller of a kind: the keyboard's set, and over it, in the players'
 * set itself (found by the controller's number from the players'), steering
 * on its first axis if it has a second, the pedals on its second where the
 * kind has them, its buttons -- those it has -- and a pair for the gears if
 * it has both. */
struct Button
{
    u32 part;  // which byte of its buttons
    u8 mask;
    u32 code;
    u32 slot;  // the action's place in the set
};
struct Kind
{
    bool pedalsOnAxes;
    Button buttons[8];
    int count;
    int pairAfter;  // the gears' pair after this many buttons
    u8 pairFirst, pairSecond;
    u32 pairCode;   // the first's, the second's 0x100 past it
    bool pairInHigh;  // the buttons' byte read into dh (else dl)
};

/* 0x490cb0: a game pad's (kind 4): steering on its first axis, the pedals
 * and the hand brake on buttons 0 to 2, the gears on 3 and 4, the others on
 * 5 to 9. */
const Kind kGamePadKind = {false,
                           {{0, 1, 0x2, 8},
                            {0, 2, 0x102, 0xc},
                            {0, 4, 0x202, 0x10},
                            {0, 0x20, 0x502, 0x1c},
                            {0, 0x40, 0x602, 0x20},
                            {0, 0x80, 0x702, 0x28},
                            {1, 1, 0x802, 0x2c},
                            {1, 2, 0x902, 0x30}},
                           8,
                           3,
                           8,
                           0x10,
                           0x302,
                           true};
/* 0x490e30: a joystick's (kind 2): steering and the pedals on its axes, the
 * hand brake and the view on buttons 0 and 1, the gears on 2 and 3, the
 * others on 4, 7, 8 and 9. */
const Kind kJoystickKind = {true,
                            {{0, 1, 0x2, 0x10},
                             {0, 2, 0x102, 0x1c},
                             {0, 0x10, 0x402, 0x20},
                             {0, 0x80, 0x702, 0x28},
                             {1, 1, 0x802, 0x2c},
                             {1, 2, 0x902, 0x30}},
                            6,
                            2,
                            4,
                            8,
                            0x202,
                            false};
/* 0x490fa0: any other controller's: as a joystick's, the others on buttons 4
 * to 7. */
const Kind kOtherKind = {true,
                         {{0, 1, 0x2, 0x10},
                          {0, 2, 0x102, 0x1c},
                          {0, 0x10, 0x402, 0x20},
                          {0, 0x20, 0x502, 0x28},
                          {0, 0x40, 0x602, 0x2c},
                          {0, 0x80, 0x702, 0x30}},
                         6,
                         2,
                         4,
                         8,
                         0x202,
                         false};

/* The kind's controls of `controller` in `mode`. */
void kindSet(App* app, u32 mode, u32 controller, const Kind& kind)
{
    const u32 set = playersSets(mode) + controller * kSetBytes;
    keyboardSets(app, mode, controller != 0 ? 1 : 0);
    if (device(app, controller).axisMask != 0)
    {
        put(app, set + kSteerRight, ofController(controller, kFirstHigh));
        put(app, set + kSteerLeft, ofController(controller, kFirstLow));
    }
    if (kind.pedalsOnAxes && device(app, controller).axisMask != 0)
    {
        put(app, set + kThrottle, ofController(controller, kSecondLow));
        put(app, set + kBrake, ofController(controller, kSecondHigh));
    }
    for (int i = 0; i < kind.count; ++i)
    {
        if (i == kind.pairAfter)
        {
            const u8 held = u8(device(app, controller).buttonMask);
            if ((held & kind.pairFirst) && (held & kind.pairSecond))
            {
                put(app, set + kGearUp, ofController(controller, kind.pairCode));
                put(app, set + kGearDown, ofController(controller, kind.pairCode + 0x100));
            }
        }
        const Button& b = kind.buttons[i];
        if (u8(device(app, controller).buttonMask >> (8 * b.part)) & b.mask)
            put(app, set + b.slot, ofController(controller, b.code));
    }
}

}  // namespace

/* 0x4904f0: every player's controls in `mode` as they start: each player's
 * controller's -- its own player's: the first's, and in mode 1 the second's
 * -- by its name if the game knows it, else by its kind; the keyboard's for
 * a player with none, both players' in mode 1 when the first has none (and
 * then no more).  Whether it stopped at the keyboard's in mode 1 (eax then as
 * the copy left it). */
bool startingSets(App* app, u32 mode)
{
    const u32 players = mode == kSplitMode ? 2 : 1;
    for (u32 player = 0; player < players; ++player)
    {
        if (device(app, player).kind != 0)
        {
            const bool known = knownSet(app, mode, player);
            if (!known)
            {
                const u32 kind = device(app, player).kind;
                kindSet(app, mode, player,
                        kind == kGamePad ? kGamePadKind : kind == kJoystick ? kJoystickKind : kOtherKind);
            }
        }
        else
        {
            keyboardSets(app, mode, player == 0 ? 2 : 0);
            if (mode == kSplitMode)
                return true;
        }
    }
    return false;
}

namespace
{

}  // namespace

}  // namespace controls
}  // namespace nfs3hp
