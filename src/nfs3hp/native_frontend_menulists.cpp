#include "native_frontend_menulists.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "port.h"
#include "native_frontend_cars.h"
#include "native_frontend_connect.h"
#include "native_frontend_hudedit.h"
#include "native_frontend_main.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_options.h"
#include "native_frontend_showcase.h"
#include "native_frontend_tracks.h"
#include "native_load_carmodels.h"
#include "native_load_saves.h"
#include "native_raceload.h"
#include "native_collide.h"
#include "crt.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_frontend.h"
#include "native_frontend_menupointer.h"
#include "native_frontend_menuwidgets.h"
#include "native_controls_devices.h"
#include "native_controls_input.h"
#include "native_ea_memory.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_glue.h"
#include "native_frontend_loop.h"
#include "native_frontend_netsession.h"
#include "native_frontend_pause.h"
#include "native_frontend_screen.h"
#include "native_frontend_text.h"
#include "native_frontend_appwindow.h"
#include "native_graphics.h"
#include "port_buttons.h"
#include "port_dialogs.h"
#include "port_draw2d.h"
#include "port_fields.h"
#include "port_loop.h"
#include "port_menus.h"
#include "port_shapes.h"
#include "port_snd_stream_calls.h"
#include "port_sound_effects.h"
#include "port_text.h"
#include <nfs3hp.h>
#include <SDL3/SDL.h>
#include <cstring>
#include <iterator>
#include "native_arena.h"
#include "native_vertices.h"

namespace nfs3hp
{
namespace
{

/* The game's float operations on plain values: fild, the single-precision sum, difference and
 * product (fp::), what jb and ja read after fcom, and the truncation of 0x4dfd56 and fistp. */
struct FloatMath
{
    explicit FloatMath(fe::Arena& arena) : m_guest(arena) {}

    static nfs::Float integer(std::int32_t value) { return nfs::Float(nfs::s32(value)); }
    nfs::Float load(nfs::u32 address) const { return nfs::Float(m_guest.floatAt(address)); }
    nfs::Float add(const nfs::Float& a, const nfs::Float& b) { return fp::add(a, b); }
    nfs::Float sub(const nfs::Float& a, const nfs::Float& b) { return fp::sub(a, b); }
    nfs::Float mul(const nfs::Float& a, const nfs::Float& b) { return fp::mul(a, b); }
    bool above(const nfs::Float& a, const nfs::Float& b) { return a > b; }
    bool below(const nfs::Float& a, const nfs::Float& b) { return !(a >= b); }  // or unordered
    std::int32_t truncated(const nfs::Float& value)
    {
        const double chopped = crt::chop(m_guest.app(), double(value));
        return fp::toInteger<nfs::s32>(chopped);
    }

private:
    fe::Arena& m_guest;
};

}  // namespace
}  // namespace nfs3hp

/* What the menus' screens lean on, native whole:
 *
 *   the controls' list        CONTROLS: a binding's label, the list that draws
 *                             them, its keys, and what a joystick, a key or the
 *                             axes' rest positions give it;
 *   the colour picker         a car's colour: the triangle, the hue bar, their
 *                             markers and buttons, mouse and keys;
 *   the network lobby's panel the chat panel beside a network screen and over
 *                             the race's pause, its messages and its line typed;
 *   what may be typed         the character classes of the dialogs' edit lines;
 *   the screen modes' list    the Graphics menu's Screen Size;
 *   the race's pause menu     its start and its pass of input and transitions.
 *
 * Each function a typed C++ function in frontend::menulists (native_frontend_menulists.h), its handlers
 * run through their IDs (menu_handlers_screens1.cpp).  It calls the other menu functions and the libraries' typed cores as C++.
 * A buffer the game's code has in its frame is a C++ variable. */
namespace nfs3hp
{

// The port's own, in nfs3hp_main.cpp.
nfs::u32 shownDepth(nfs::u32 depth);
void screenShapeLabel(nfs::App* app, nfs::u32 entry);
nfs::u32 screenWidthKept(nfs::u32 mode, nfs::u32 width);

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::u32;
using s32 = std::int32_t;

/* ---------------------------------------------------------------------------
 * The game's, called directly
 * ------------------------------------------------------------------------- */

/* A float of 1, as the turned shapes' scale goes on the stack. */
constexpr u32 kFloatOne = 0x3f800000;

constexpr u32 kInRace = 0x559234;
constexpr u32 kPointerX = 0x55e5e4;
constexpr u32 kPointerY = 0x55e5e8;
constexpr u32 kDisplayFlags = 0x7a3a58;        // byte
constexpr std::uint8_t kNoTranslucency = 0x02;
constexpr u32 kFromMouse = fe::kInputFromMouse;

constexpr u32 kMenuFont = 0x12;
constexpr u32 kColourChosen = 0xffe440;
constexpr u32 kColourPlain = 0xff649dfd;
constexpr std::uint32_t kEffectVolume = 0x7f;

constexpr u32 u(s32 value) { return u32(value); }

s32 s16At(const Arena& arena, u32 address) { return std::int16_t(arena.word(address)); }
s32 s32At(const Arena& arena, u32 address) { return s32(arena.dword(address)); }

/* The sign-extended low byte: the kind of a binding, as the game tests it. */
s32 lowByte(u32 value) { return std::int8_t(value & 0xff); }

/* A value halved towards zero. */
s32 halved(s32 value) { return s32(u32(value) - u32(value >> 31)) >> 1; }

s32 times(s32 a, s32 b) { return s32(u32(a) * u32(b)); }
s32 minus(s32 a, s32 b) { return s32(u32(a) - u32(b)); }

/* The game's functions the screens here call most, as C++. */

/* Whether an item is shown.  The game's code has the widget's kind in edx, which the function does
 * not read and the code after it does: it is left there. */
u32 shownNow(Arena& arena, u32 item, u32)
{
    return frontend::loop::shownNow(arena.app(), item);
}

/* Line `number` of the language's text (edx, which only a name past the lines reads, as it is). */
u32 languageText(Arena& arena, u32 number)
{
    return u(port::text::host::lineText(arena.app(), s32(number), 0));
}

/* A text of the menus' drawn: a host string, or one of the game's by its address (`text`, 0 none). */
u32 drawHostMenuText(Arena& arena, const char* text, u32 x, u32 y, u32 align, u32 colour)
{
    return u(port::text::host::menuTextDrawn(arena.app(), text, s32(x), s32(y), kMenuFont, s32(align),
                                                          colour));
}

u32 drawMenuText(Arena& arena, u32 text, u32 x, u32 y, u32 align, u32 colour)
{
    return drawHostMenuText(arena, arena::text(arena.app(), text), x, y, align, colour);
}

u32 drawText(Arena& arena, u32 text, u32 x, u32 y, u32 colour)
{
    return drawMenuText(arena, text, x, y, 0, colour);
}

u32 drawShape(Arena& arena, s32 shape, u32 x, u32 y)
{
    return u(port::shapes::host::drawShape(arena.app(), shape, s32(x), s32(y)));
}

u32 drawTurnedShape(Arena& arena, s32 shape, u32 x, u32 y, u32 angle)
{
    return u(port::buttons::turnedShape(arena.app(), shape, s32(x), s32(y), 0, s32(angle), kFloatOne));
}

u32 playEffect(Arena& arena, u32 effect)
{
    return u(port::playMenuEffectOf(arena.app(), s32(effect),
                                                           s32(kEffectVolume)));
}

void setPointer(Arena& arena, u32 x, u32 y)
{
    frontend::screen::setPointer(arena.app(), x, y);
}

/* The rectangle from colourA at its top to colourB at its bottom. */
u32 shadedRectangle(Arena& arena, u32 left, u32 top, u32 right, u32 bottom, u32 colourA,
                      u32 colourB)
{
    const std::uint32_t colours[4] = { colourA, colourA, colourB, colourB };
    return u(port::draw2d::host::shadedRectangle(arena.app(), s32(left), s32(top), s32(right),
                                                              s32(bottom), colours));
}

u32 shadedRectangle(Arena& arena, u32 left, u32 top, u32 right, u32 bottom, u32 colour)
{
    return shadedRectangle(arena, left, top, right, bottom, colour, colour);
}

u32 filledRectangle(Arena& arena, u32 x, u32 y, u32 width, u32 height, u32 colour)
{
    return u(port::draw2d::host::filled(arena.app(), s32(x), s32(y), s32(width), s32(height), colour));
}

u32 frameRectangle(Arena& arena, u32 x, u32 y, u32 width, u32 height, u32 colour)
{
    return u(port::draw2d::host::outline(arena.app(), s32(x), s32(y), s32(width), s32(height), colour));
}

/* The menus' shape named by the first four bytes of `name`. */
u32 shapeNamed(Arena& arena, const char* name)
{
    return u(port::shapes::host::shapeNamed(arena.app(), name));
}

void renderState(Arena& arena, u32 state, u32 value)
{
    graphics::sendState(arena.app(), state, value);
}

bool dialogShown(Arena& arena)
{
    return port::dialogs::dialogShownOf(arena.app()) != 0;
}

/* The joystick `device` read into the record `state` (a DIJOYSTATE and the game's after it); whether it was. */
bool readJoystick(Arena& arena, u32 device, u32* state)
{
    return controls::host::readState(arena.app(), device, state);
}

u32 runSystemTasks(Arena& arena)
{
    return u(port::stream::runDueTasks(arena.app(), 0u));
}

u32 controlsFor(Arena& arena)
{
    return controls::controlSets(arena.app(), gameSettings(arena).playMode);
}

/* The same for the last call of a function, whose result it gives back. */
u32 drawTextLast(Arena& arena, u32 text, u32 x, u32 y, u32 colour)
{
    return drawText(arena, text, x, y, colour);
}

/* drawText of a host string. */
u32 drawHostText(Arena& arena, const char* text, u32 x, u32 y, u32 colour)
{
    return drawHostMenuText(arena, text, x, y, 0, colour);
}

/* sprintf's text of the format at `format` with `words`, made on the host. */
std::string formatted(Arena& arena, u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(arena.app(), format, words);
    return text;
}

u32 drawShapeLast(Arena& arena, s32 shape, u32 x, u32 y)
{
    return drawShape(arena, shape, x, y);
}

/* The records of the widgets of this file (the head's fields menu_records.h's): */
#pragma pack(push, 1)
/* controls (menu::kControls), the controls' list: the row whose binding is being changed (-1 none).  Its
 * box (the head's) takes the pointer; boxWidth is also the second column's distance, with one player. */
struct ControlsItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int16_t changing;          // 0x3c
    std::uint8_t tail[0xbc - 0x3e];
};

/* An area of the colour picker: its top, left, width and height. */
struct PickerArea
{
    std::int16_t top, left, width, height;
};

/* colorwheel (menu::kColourWheel), the colour picker: its size, the colour being chosen and the one to go
 * back to (hue, saturation, value, and a fourth), the player, the areas of the triangle, the bar, the
 * swatch and the two buttons, the area under the pointer and the one pressed (picker::Hit), the shapes,
 * its title and the buttons' texts (char*). */
struct ColourWheelItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int16_t width;             // 0x3c: the box's width (pickerFitBox)
    std::int16_t height;            // 0x3e
    u32 hue, saturation, value, fourth;  // 0x40
    u32 saved[4];                   // 0x50
    u32 player;                     // 0x60
    PickerArea triangle;            // 0x64
    PickerArea bar;                 // 0x6c
    PickerArea swatch;              // 0x74
    PickerArea ok;                  // 0x7c
    PickerArea cancel;              // 0x84
    std::uint16_t underPointer;     // 0x8c
    std::uint16_t pressed;          // 0x8e
    std::int16_t backShape;         // 0x90
    std::int16_t frameShape;        // 0x92
    std::int16_t panelShape;        // 0x94
    std::int16_t cancelLitShape;    // 0x96
    std::int16_t okLitShape;        // 0x98
    std::uint8_t unknown9a[2];
    u32 title;                      // 0x9c
    u32 okText;                     // 0xa0
    u32 cancelText;                 // 0xa4
    std::uint8_t tail[0xbc - 0xa8];
};

/* obj3d (menu::kObject3d), the car's 3D model: the byte that tells it its colours changed. */
struct Object3dItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::uint8_t unknown3c[0xb3 - 0x3c];
    std::uint8_t coloursChanged;    // 0xb3
    std::uint8_t tail[0xbc - 0xb4];
};
#pragma pack(pop)
static_assert(sizeof(ControlsItem) == menu::kItemSize && offsetof(ControlsItem, changing) == 0x3c, "the controls' list");
static_assert(sizeof(PickerArea) == 8, "an area of the picker");
static_assert(sizeof(ColourWheelItem) == menu::kItemSize && offsetof(ColourWheelItem, hue) == 0x40
                  && offsetof(ColourWheelItem, saved) == 0x50 && offsetof(ColourWheelItem, player) == 0x60
                  && offsetof(ColourWheelItem, triangle) == 0x64 && offsetof(ColourWheelItem, cancel) == 0x84
                  && offsetof(ColourWheelItem, underPointer) == 0x8c && offsetof(ColourWheelItem, backShape) == 0x90
                  && offsetof(ColourWheelItem, okLitShape) == 0x98 && offsetof(ColourWheelItem, title) == 0x9c
                  && offsetof(ColourWheelItem, cancelText) == 0xa4,
              "the colour picker");
static_assert(sizeof(Object3dItem) == menu::kItemSize && offsetof(Object3dItem, coloursChanged) == 0xb3,
              "a 3D model's item");

ControlsItem& controlsAt(Arena& arena, u32 item)
{
    return port::record<ControlsItem>(arena.app(), item);
}

ColourWheelItem& wheelAt(Arena& arena, u32 item)
{
    return port::record<ColourWheelItem>(arena.app(), item);
}

menu::Screen& screenAt(Arena& arena, u32 screen)
{
    return port::record<menu::Screen>(arena.app(), screen);
}

menu::Item& itemAt(Arena& arena, u32 item)
{
    return port::record<menu::Item>(arena.app(), item);
}

u32 playEffectLast(Arena& arena, u32 effect)
{
    return playEffect(arena, effect);
}

u32 setPointerLast(Arena& arena, u32 x, u32 y)
{
    return frontend::screen::setPointer(arena.app(), x, y);
}

/* ---------------------------------------------------------------------------
 * The controls' list
 * ------------------------------------------------------------------------- */

/* A joystick as 0x4358f0 reads it into a record of the caller's. */
namespace joystick
{
constexpr u32 kButtons = 0x30;   // a byte each, 32
constexpr u32 kAxes = 0x50;      // int32 each, 8
constexpr u32 kAnyHeld = 0x70;
constexpr u32 kHats = 0x74;      // int32 each, 4
}

// The devices: a record of 0x88 for each, its first word nonzero when it is on,
// which of its axes count at +0x40.
constexpr u32 kAxisRest = 0x5f3d50;            // int32[8] for each device

// The list's layout, from 0x43d310.
constexpr u32 kRowHeight = 0x555608;
constexpr u32 kPaneGap = 0x5f3da0;             // from one player's column to the other's
constexpr u32 kColumnLeft = 0x5f3d9c;
constexpr u32 kBindingWidth = 0x5f3d98;        // from a binding's label to what it is
constexpr u32 kPointerPlaced = 0x555640;       // the keys have moved the pointer already
constexpr u32 kHeardBinding = 0x5f3d94;        // a binding the joystick gave, not yet taken
constexpr u32 kBindingBefore = 0x5f3d90;       // the binding being changed, for Escape
constexpr u32 kBlink = 0x555644;
constexpr u32 kLabelGaps = 0x55560c;           // int32 for each row: from a row's left to its label
constexpr u32 kRowShape = 0x5f3daa;            // int16, con2
constexpr u32 kRowLitShape = 0x5f3da8;         // int16, con1
constexpr u32 kBindingIcons = 0x5f3d38;        // int16 for each icon
constexpr u32 kHatArrow = 0x5f3d46;            // int16
constexpr u32 kButtonsTexture = 0x749a38;

// The list's widget, as the game's code has it in edx for the test of being shown (not read); an
// item's flag of the keys to itself, while a binding is being changed or a colour chosen.
constexpr u32 kListWidget = 0x14;
constexpr std::uint8_t kCapturingKeys = menu::kHasKeys;

constexpr std::int32_t kRowsEachPlayer = 13;

// Keys.
constexpr std::uint16_t kKeyEnter = 0x0d;
constexpr std::uint16_t kKeyEscape = 0x1b;
constexpr std::uint16_t kKeyTab = 0x09;
constexpr std::uint16_t kKeyBackspace = 0x08;
constexpr std::uint16_t kKeyDelete = 0x5300;
constexpr std::uint16_t kKeyUp = 0x4800;
constexpr std::uint16_t kKeyPageUp = 0x4900;
constexpr std::uint16_t kKeyLeft = 0x4b00;
constexpr std::uint16_t kKeyRight = 0x4d00;
constexpr std::uint16_t kKeyDown = 0x5000;
constexpr std::uint16_t kKeyPageDown = 0x5100;

// A binding: its kind in the low byte, the device in the top four bits.
constexpr s32 kBindAxis = 1;
constexpr s32 kBindButton = 2;
constexpr s32 kBindHat = 3;
constexpr s32 kBindKey = 4;

}  // namespace

/* 0x43be40: what a joystick is doing, as a binding, for the list waiting for
 * one: a button pressed (waited for to come up), a hat pushed, an axis moved
 * far from where it rested; 0 for nothing.  The first device with something. */
nfs::u32 frontend::menulists::pollJoystickBinding(App* app)
{
    Arena arena(app);
    u32 state[controls::host::kJoystickStateWords] = {};
    const nfs::u8* const stateBytes = reinterpret_cast<const nfs::u8*>(state);
    u32 binding = 0;
    for (u32 device = 0; s32(device) < s32(gameSettings(arena).deviceCount) && lowByte(binding) == 0; ++device)
    {
        if (!readJoystick(arena, device, state) || gameSettings(arena).devices[device].kind == 0)
            continue;
        if (state[joystick::kAnyHeld / 4] != 0)
        {
            for (u32 button = 0; button < 32; ++button)
            {
                if (stateBytes[joystick::kButtons + button] != 0)
                {
                    binding = (button << 8) + (device << 28) + kBindButton;
                    break;
                }
            }
            // (The game's code has the state in edx for the tasks too, which they do not read; it is still there
            // for the joystick.)
            do
                runSystemTasks(arena);
            while (readJoystick(arena, device, state) && state[joystick::kAnyHeld / 4] != 0);
        }
        for (u32 hat = 0; hat < 4 && lowByte(binding) == 0; ++hat)
        {
            const u32 direction = state[joystick::kHats / 4 + hat];
            if (direction != 0)
                binding = (hat << 20) + (device << 28) + (direction << 8) + kBindHat;
        }
        for (u32 axis = 0; axis < 8 && lowByte(binding) == 0; ++axis)
        {
            if ((gameSettings(arena).devices[device].axisMask & (u32(1) << axis)) == 0)
                continue;
            s32 position = s32(state[joystick::kAxes / 4 + axis]) >> 8;
            if (position < 0)
                position = 0;
            // (The table has room for two devices; past them it is the list's other numbers.)
            const s32 rest = s32At(arena, kAxisRest + (device << 5) + 4 * axis);
            const s32 moved = minus(position, rest);
            const u32 base = (axis << 24) + (device << 28);
            if (moved > 0x40)
                binding = base + (rest < 0x40 ? 0xff01 : 0x80ff01);
            else if (moved < -0x40)
                binding = base + (rest > 0xc0 ? 0xff0001 : 0x7f0001);
        }
    }
    return binding;
}

namespace
{

/* An icon of the race's buttons' texture, for what an axis is bound to: its
 * size on the screen and where it is, as floats' bits. */
struct AxisIcon
{
    u32 width, height;
    u32 left, top, right, bottom;
};
constexpr AxisIcon kAxisIcons[] = {
    { 0x0c, 0x09, 0x3f2c0000, 0x3f2e0000, 0x3f380000, 0x3f370000 },
    { 0x0c, 0x09, 0x3f390000, 0x3f2e0000, 0x3f450000, 0x3f370000 },
    { 0x12, 0x09, 0x3f590000, 0x3f2e0000, 0x3f6b0000, 0x3f370000 },
    { 0x12, 0x09, 0x3f460000, 0x3f2e0000, 0x3f580000, 0x3f370000 },
    { 0x09, 0x12, 0x3f760000, 0x3f250000, 0x3f7f0000, 0x3f370000 },
    { 0x09, 0x12, 0x3f6c0000, 0x3f250000, 0x3f750000, 0x3f370000 },
    { 0x09, 0x0c, 0x3f6c0000, 0x3f180000, 0x3f750000, 0x3f240000 },
    { 0x09, 0x0c, 0x3f760000, 0x3f180000, 0x3f7f0000, 0x3f240000 },
    { 0x13, 0x16, 0x3f300000, 0x3f170000, 0x3f430000, 0x3f2d0000 },
    { 0x13, 0x16, 0x3f440000, 0x3f170000, 0x3f570000, 0x3f2d0000 },
    { 0x13, 0x16, 0x3f580000, 0x3f170000, 0x3f6b0000, 0x3f2d0000 },
    { 0x13, 0x16, 0x3f6c0000, 0x3f010000, 0x3f7f0000, 0x3f170000 },
};

constexpr ArenaString kFormatDevice{ 0x537748, "%s %d" };
constexpr ArenaString kFormatCharacter{ 0x537750, "%s %c" };
constexpr ArenaString kDegrees{ 0x537758, "deg" };
constexpr ArenaString kFormatHat{ 0x53775c, "%s %c  %d %s" };
constexpr ArenaString kFormatPlayer1{ 0x53776c, "%s 1" };
constexpr ArenaString kFormatPlayer2{ 0x537774, "%s 2" };
constexpr ArenaString kRowShapeName{ 0x53777c, "con2" };
constexpr ArenaString kRowLitShapeName{ 0x537784, "con1" };
constexpr ArenaString kFormatKey{ 0x5377d8, "%c" };

/* The keys 0x43d7f0 names by a line of the language's: the scan code, the line. */
struct NamedKey
{
    u32 scan;
    std::uint32_t text;
};
constexpr NamedKey kNamedKeys[] = {
    { 0x39, 0x58 }, { 0x1c, 0x59 }, { 0x52, 0x5a }, { 0x53, 0x5b }, { 0x47, 0x5c }, { 0x4f, 0x5d }, { 0x49, 0x5e }, { 0x51, 0x5f },
    { 0x48, 0x60 }, { 0x50, 0x61 }, { 0x4b, 0x62 }, { 0x4d, 0x63 }, { 0x0e, 0x64 }, { 0x0f, 0x65 }, { 0x4c, 0x44 },
};

/* 0x43d7f0's name of a key binding, made on the host: the language's line for the keys with one,
 * the character for the rest as sprintf makes it. */
std::string bindingKeyText(Arena& arena, u32 binding)
{
    const u32 scan = (binding << 8) >> 16;
    for (const NamedKey& key : kNamedKeys)
    {
        if (key.scan == scan)
            return &arena.app()->getMemory<char>(languageText(arena, key.text));
    }
    const u32 upper = crt::toupper(arena.app(), binding >> 24);
    return formatted(arena, kFormatKey.address, arena::Words{upper});
}

/* Which of the icons an axis binding shows: by the way it moves (the middle and
 * the ends of the axis), then the axis.  Axes 0 and 6 are side to side. */
std::uint32_t axisIcon(u32 binding, u32 axis)
{
    const bool sideways = axis == 0 || axis == 6;
    const u32 from = binding & 0xff0000;
    std::uint32_t icon;
    if (from == 0x800000 && (binding & 0xff00) == 0xff00)
        icon = sideways ? 0 : 6;
    else if (from == 0x7f0000 && (binding & 0xff00) == 0)
        icon = sideways ? 1 : 7;
    else if (from == 0)
        icon = sideways ? 2 : 4;
    else if (from == 0xff0000)
        icon = sideways ? 3 : 5;
    else
        icon = from == 0x800000 ? 0 : 1;
    if (axis >= 3 && axis <= 5 && icon <= 3)
    {
        // (The last two are never reached: icons 2 and 3 are the sideways axes'.)
        static const std::uint32_t kOtherAxes[] = { 9, 8, 10, 11 };
        icon = kOtherAxes[icon];
    }
    return icon;
}

}  // namespace

/* 0x43c110: a binding's two lines at a place of the list: which device, and
 * what of it.  An axis has its picture: from the race's texture in a race, a
 * shape in the menus; a hat's direction is an arrow in the menus, words in a
 * race.  Its lines made on the host. */
nfs::u32 frontend::menulists::drawBinding(App* app, u32, u32 binding, u32 left, u32 y, u32 chosen)
{
    Arena arena(app);
    const u32 colour = chosen != 0 ? kColourChosen : kColourPlain;
    u32 x = left + arena.dword(kColumnLeft);
    const auto deviceLine = [&] {
        const u32 device = (binding >> 28) + 1;
        const u32 name = languageText(arena, 0x54);
        const std::string line = formatted(arena, kFormatDevice.address, arena::Words{name, device});
        drawHostText(arena, line.c_str(), x, y, colour);
    };
    switch (lowByte(binding))
    {
    case kBindAxis:
    {
        deviceLine();
        x += arena.dword(kBindingWidth);
        const u32 axis = (binding << 4) >> 28;
        const std::uint32_t icon = axisIcon(binding, axis);
        const u32 letter = axis % 3 + 0x58;
        if (arena.dword(kInRace) != 0)
        {
            const AxisIcon& picture = kAxisIcons[icon];
            const u32 right = x + picture.width, bottom = y + picture.height;
                        port::draw2d::ArtQuad quad;
            const u32 quadX[4] = { x, right, right, x }, quadY[4] = { y, y, bottom, bottom };
            const u32 quadU[4] = { picture.left, picture.right, picture.right, picture.left };
            const u32 quadV[4] = { picture.top, picture.top, picture.bottom, picture.bottom };
            for (int corner = 0; corner < 4; ++corner)
            {
                quad.x[corner] = s32(quadX[corner]);
                quad.y[corner] = s32(quadY[corner]);
                quad.u[corner] = quadU[corner];
                quad.v[corner] = quadV[corner];
            }
            quad.texture = arena.dword(kButtonsTexture);
            quad.colour = 0xffffffff;
            // port: the picture in its own shape, at its left.
            quad.shape = { float(s32(x)), float(s32(x)), float(s32(y)) + float(s32(picture.height)) * 0.5f,
                           port::draw2d::pauseArtScale(arena.app()) };
            return u(port::draw2d::host::texturedQuad(arena.app(), quad));
        }
        const u32 name = languageText(arena, 0x57);
        const std::string line = formatted(arena, kFormatCharacter.address, arena::Words{name, letter});
        drawHostText(arena, line.c_str(), x, y, colour);
        return drawShapeLast(arena, s16At(arena, kBindingIcons + 2 * icon), x + arena.dword(kBindingWidth), y);
    }
    case kBindButton:
    {
        deviceLine();
        const u32 button = ((binding << 4) >> 12) + 0x41;
        const u32 width = arena.dword(kBindingWidth);
        const u32 name = languageText(arena, 0x55);
        const std::string line = formatted(arena, kFormatCharacter.address, arena::Words{name, button});
        return drawHostText(arena, line.c_str(), x + width, y, colour);
    }
    case kBindHat:
    {
        deviceLine();
        const u32 eighth = ((binding << 12) >> 20) - 1;
        x += arena.dword(kBindingWidth);
        const u32 degrees = eighth * 45 != 0 ? eighth * 45 : 360;
        const u32 hat = ((binding << 4) >> 24) + 0x31;
        const u32 name = languageText(arena, 0x56);
        if (arena.dword(kInRace) != 0)
        {
            const std::string line =
                formatted(arena, kFormatHat.address, arena::Words{name, hat, degrees, kDegrees.address});
            return drawHostText(arena, line.c_str(), x, y, colour);
        }
        const std::string line = formatted(arena, kFormatCharacter.address, arena::Words{name, hat});
        drawHostText(arena, line.c_str(), x, y, colour);
        x += arena.dword(kBindingWidth);
                return drawTurnedShape(arena, s16At(arena, kHatArrow), x + 0xc, y + 0xc, degrees);
    }
    case kBindKey:
    {
        drawText(arena, languageText(arena, 0x53), x, y, colour);
        const u32 width = arena.dword(kBindingWidth);
        // 0x43d7f0's name of the key, its host form's.
        const std::string line = bindingKeyText(arena, binding);
        return drawHostText(arena, line.c_str(), x + width, y, colour);
    }
    default:
        return drawTextLast(arena, languageText(arena, 0x52), x, y, colour);
    }
}

namespace
{

// The rows' labels, top to bottom.
constexpr std::uint32_t kRowLabels[kRowsEachPlayer] = { 0x47, 0x46, 0x48, 0x49, 0x4a, 0x4b, 0x4c,
                                                        0x4d, 0x4f, 0x4e, 0x51, 0x1bc, 0x50 };

/* Where the pointer goes across for the list's second column with one player,
 * or, with two, where the item has it: for the keys that move it there. */
u32 columnX(Arena& arena, u32 item, bool toSecond)
{
    const ControlsItem& list = controlsAt(arena, item);
    if (gameSettings(arena).playMode == 1)
    {
        u32 x = u(list.x) + arena.dword(kColumnLeft) + arena.dword(kBindingWidth);
        if (toSecond)
            x += arena.dword(kPaneGap);
        return x - 0xa;
    }
    return u(list.x + list.boxWidth) - 0xa;
}

/* The pointer put there, `first` down. */
void pointerAtColumn(Arena& arena, u32 item, u32 first, bool toSecond)
{
    setPointer(arena, columnX(arena, item, toSecond), first);
}

/* 0x43c900: the list on every pass.  Its first pass after the arrow keys it
 * puts the pointer on the row they should reach; while a binding is being
 * changed, it asks the joystick and says so at the top; each row with its
 * bindings -- two columns with one player, for players 1 and 2 -- and its label. */
void drawControlsList(Arena& arena, u32 item, u32 pointerWanted)
{
    const ControlsItem& list = controlsAt(arena, item);
    s32 y = list.y;
    if (pointerWanted != 0)
    {
        if (arena.dword(kPointerPlaced) == 0)
        {
            const u32 key = arena.dword(0x66464c);
            if (key == kKeyUp || key == kKeyLeft)
            {
                const s32 height = s32At(arena, kRowHeight);
                pointerAtColumn(arena, item, u(times(height, 12) + list.y + halved(height)), true);
            }
            const u32 again = arena.dword(0x66464c);
            if (again == kKeyDown || again == kKeyRight)
                pointerAtColumn(arena, item, u(list.y + halved(s32At(arena, kRowHeight))), false);
        }
        arena.setDword(kPointerPlaced, 1);
    }
    else
    {
        arena.setDword(kPointerPlaced, 0);
    }

    s32 chosenRow;
    if (list.changing != -1)
    {
        if (lowByte(arena.dword(kHeardBinding)) == 0)
        {
            const u32 heard = frontend::menulists::pollJoystickBinding(arena.app());
            arena.setDword(kHeardBinding, heard);
            if (lowByte(heard) != 0)
            {
                frontend::appwindow::pushKey(arena.app(), 0xd, 0x1c, 0);
            }
        }
        const u32 promptY = arena.dword(kInRace) != 0 ? 0x41 : 0x55;
        const u32 prompt = languageText(arena, 0x45);
        drawMenuText(arena, prompt, 0x140, promptY, 2, kColourChosen);
        chosenRow = list.changing;
    }
    else if (pointerWanted != 0)
    {
        chosenRow = s32(frontend::menupointer::pointerListLine(arena.app(), list.boxTop, s32At(arena, kRowHeight)));
        if (gameSettings(arena).playMode == 1)
        {
            const s32 edge = s32(u(list.x) + arena.dword(kColumnLeft) + arena.dword(kBindingWidth) + 0x28);
            if (edge < s32At(arena, kPointerX))
                chosenRow += kRowsEachPlayer;
        }
    }
    else
    {
        chosenRow = -1;
    }

    const u32 controls = controlsFor(arena);
    // The players' titles, made on the host (the game's code sprintf's them into its frame).
    const u32 title = languageText(arena, 0xc8);
    drawHostText(arena, formatted(arena, kFormatPlayer1.address, arena::Words{title}).c_str(),
                 u(list.x) + arena.dword(kColumnLeft), u(list.y) - 0x1e, kColourPlain);
    if (gameSettings(arena).playMode == 1)
    {
        const u32 second = languageText(arena, 0xc8);
        drawHostText(arena, formatted(arena, kFormatPlayer2.address, arena::Words{second}).c_str(),
                     arena.dword(kColumnLeft) + u(list.x) + arena.dword(kPaneGap), u(list.y) - 0x1e, kColourPlain);
    }

    for (s32 row = 0; row < kRowsEachPlayer; ++row)
    {
        const std::uint32_t label = kRowLabels[row];
        if (arena.dword(kInRace) == 0)
        {
            const u32 shapeX = arena.dword(kLabelGaps + 4 * u(row)) + u(list.x);
            drawShape(arena, s16At(arena, kRowShape), shapeX, u(y));
            if (list.changing == row)
            {
                const s32 blink = s32(arena.dword(kBlink) + 1);
                arena.setDword(kBlink, u(blink));
                if (blink > 0x1e)
                    arena.setDword(kBlink, 0);
                else if (blink > 0xf)
                    drawShape(arena, s16At(arena, kRowLitShape), shapeX, u(y));
            }
        }
        u32 labelX = u(list.x);
        frontend::menulists::drawBinding(arena.app(), label, settingsAt<u32>(arena.app(), controls + 4 * u(row)), labelX, u(y),
                                     row == chosenRow ? 1u : 0u);
        if (gameSettings(arena).playMode == 1)
        {
            frontend::menulists::drawBinding(arena.app(), label, settingsAt<u32>(arena.app(), controls + 4 * u(row) + 0x34),
                                         labelX + arena.dword(kPaneGap), u(y),
                                         row + kRowsEachPlayer == chosenRow ? 1u : 0u);
        }
        if (arena.dword(kInRace) == 0)
            labelX += arena.dword(kLabelGaps + 4 * u(row)) + 0xe;
        const u32 name = languageText(arena, label);
        drawText(arena, name, labelX, u(y), kColourPlain);
        y = s32(u(y) + arena.dword(kRowHeight));
    }
}

}  // namespace

/* 0x43c900: the list, while it is shown, its edx left 0. */
nfs::u32 frontend::menulists::controlsList(App* app, u32 item, u32 pointerWanted)
{
    Arena arena(app);
    if (shownNow(arena, item, kListWidget) != 0)
        drawControlsList(arena, item, pointerWanted);
    return 0;
}

/* 0x43cda0: the key just pressed as a binding, or what the joystick gave; 0
 * for none, and the keys that are the menus' own or the game's are none.  One
 * that is taken has a sound and others bound to it cleared. */
nfs::u32 frontend::menulists::keyAsBinding(App* app, u32 character)
{
    Arena arena(app);
    constexpr u32 kScanCode = 0x66465c;
    constexpr u32 kCharacterFlags = 0x564ef0;
    const s32 scan = s32At(arena, kScanCode);
    u32 binding = 0;
    const bool reserved = scan == 0x4a || scan == 0x4e || scan == 0x37 || scan == 0x35 || (scan >= 2 && scan <= 0xb)
        || (scan >= 0x3b && scan <= 0x44) || scan == -1;
    if (!reserved && s32(character) >= 0x20
        && (arena.byte(kCharacterFlags + ((character + 1) & 0xff)) & 0x20) == 0)
    {
        const u32 upper = crt::toupper(arena.app(), character);
        binding = (upper << 24) + (u(scan) << 8) + kBindKey;
    }
    if (lowByte(arena.dword(kHeardBinding)) != 0)
    {
        binding = arena.dword(kHeardBinding);
        arena.setDword(kHeardBinding, 0);
    }
    if (lowByte(binding) != 0)
    {
        playEffect(arena, 1);
        frontend::menulists::clearConflictingBindings(app, binding);
    }
    return binding;
}

/* 0x43ce80: in a race, one kind of binding (digital or not) for the steering
 * and the two pedals; a binding of the other kind has a message, as the race
 * has read the kind already. */
nfs::u32 frontend::menulists::warnDigitalBinding(App* app, u32 slot, u32 binding)
{
    Arena arena(app);
    constexpr u32 kMessageLines = 0x5f3dac;
    if (arena.dword(kInRace) == 0)
        return binding;
    const s32 row = s32(slot) < kRowsEachPlayer ? s32(slot) : minus(s32(slot), kRowsEachPlayer);
    if (u32(row) > 3)
        return binding;
    // port: but for a race between machines the steering goes by its binding all through the race (steeringTick).
    if (row < 2 && gameSettings(arena).playMode < 2)
        return binding;
    static const std::uint8_t kDigitalFlags[4] = { 0, 0, 1, 2 };
    const u32& flag = gameSettings(arena).players[s32(slot) < kRowsEachPlayer ? 0 : 1].digital[kDigitalFlags[row]];
    const u32 digital = frontend::glue::bindingIsDigital(app, binding);
    if (digital == flag)
        return digital;
    arena.setDword(kMessageLines, fe::text(arena, 0x1f0));
    arena.setDword(kMessageLines + 4, fe::text(arena, 0x1f1));
    arena.setDword(kMessageLines + 8, fe::text(arena, 0x1f2));
    return frontend::dialogs::openMessage(app, 3u, kMessageLines, 0x3e8u, 1u, 0u);
}

namespace
{

u32 s_waitingSlot = 0;  // port: the setting that waits for its new key, 0 for none
u32 s_controlsKept = 0;  // port: controlsKeptAt
u32 s_controlsKeptNote[3][4] = {};

/* A binding being changed: Escape puts it back, any other key is the new one.
 * What the game's code leaves in edx's second byte and in ebx goes with it. */
void listKeyChanging(Arena& arena, u32 item, u32 controls, std::uint16_t key)
{
    ControlsItem& list = controlsAt(arena, item);
    const std::uint8_t flags = std::uint8_t(list.flags | kCapturingKeys);
    const u32 slot = controls + 4 * u(list.changing);
    list.flags = flags;
    if (key == kKeyEscape)
    {
        list.flags = std::uint8_t(flags & ~kCapturingKeys);
        settingsAt<u32>(arena.app(), slot) = arena.dword(kBindingBefore);
    }
    else
    {
        const u32 binding = frontend::menulists::keyAsBinding(arena.app(), u(std::int16_t(key)));
        if (binding == 0)
            return;
        frontend::menulists::warnDigitalBinding(arena.app(), u(list.changing), binding);
        list.flags = std::uint8_t(list.flags & ~kCapturingKeys);
        settingsAt<u32>(arena.app(), slot) = binding;
    }
    list.changing = -1;
    s_waitingSlot = 0;
}

/* The arrows over the rows: the pointer put on the row they reach; whether they
 * moved it.  With one player, two columns of rows.  Its calls: what
 * the last leaves in edx, 0x43cf80 leaves. */
bool listKeyArrows(Arena& arena, u32 item, std::uint16_t key, s32& row)
{
    bool moved = false;
    if (gameSettings(arena).playMode == 1)
    {
        const s32 secondColumn = s32(u(controlsAt(arena, item).x) + arena.dword(kPaneGap) + arena.dword(kColumnLeft));
        const u32 pointerX = arena.dword(kPointerX);
        if (secondColumn < s32(pointerX))
            row += kRowsEachPlayer;
        if (key == kKeyLeft && row >= kRowsEachPlayer)
        {
            playEffectLast(arena, 0);
            row -= kRowsEachPlayer;
            moved = true;
        }
        if (key == kKeyRight && row < kRowsEachPlayer)
        {
            playEffectLast(arena, 0);
            row += kRowsEachPlayer;
            moved = true;
        }
        if (key == kKeyDown)
        {
            ++row;
            playEffectLast(arena, 0);
            if (row < kRowsEachPlayer * 2)
                moved = true;
        }
        if (key == kKeyUp)
        {
            playEffectLast(arena, 0);
            if (row != 0)
            {
                --row;
                moved = true;
            }
        }
        if (moved)
        {
            const s32 height = s32At(arena, kRowHeight);
            const bool second = row >= kRowsEachPlayer;
            const u32 columnRow = u(second ? row - kRowsEachPlayer : row);
            setPointerLast(arena, columnX(arena, item, second),
                           columnRow * u(height) + u(controlsAt(arena, item).y) + u(halved(height)));
        }
        return moved;
    }
    const auto pointAtRow = [&] {
        const s32 height = s32At(arena, kRowHeight);
        setPointerLast(arena, columnX(arena, item, false),
                       u(height) * u(row) + u(controlsAt(arena, item).y) + u(halved(height)));
    };
    if (key == kKeyDown)
    {
        ++row;
        playEffectLast(arena, 0);
        if (row < kRowsEachPlayer)
        {
            moved = true;
            pointAtRow();
        }
    }
    if (key == kKeyUp)
    {
        playEffectLast(arena, 0);
        if (row != 0)
        {
            --row;
            moved = true;
            pointAtRow();
        }
    }
    return moved;
}

}  // namespace

/* port: a controls screen closes, or the pause or the race it is open in ends.  The network can do that while a control
 * waits for its new key, which stands at 0 in the settings then: the old one back. */
void frontend::menulists::waitingBindingPutBack(App* app)
{
    if (s_waitingSlot != 0 && settingsAt<u32>(app, s_waitingSlot) == 0)
        settingsAt<u32>(app, s_waitingSlot) = Arena(app).dword(kBindingBefore);
    s_waitingSlot = 0;
    s_controlsKept = 0;
}

bool frontend::menulists::bindingWaits()
{
    return s_waitingSlot != 0;
}

void frontend::menulists::controlsKeptAt(App* app, u32 address)
{
    s_controlsKept = address;
    std::memcpy(s_controlsKeptNote, gameSettings(app).portDriving, sizeof(s_controlsKeptNote));
}

nfs::u32 (&frontend::menulists::controlsKeptNote())[3][4]
{
    return s_controlsKeptNote;
}

void frontend::menulists::controlsPutBack(App* app)
{
    GameSettings& settings = gameSettings(app);
    const bool splitScreen = settings.playMode == 1;
    for (u32 set = splitScreen ? 1 : 0; set <= (splitScreen ? 2u : 0u); ++set)
        std::memcpy(settings.portDriving[set], s_controlsKeptNote[set], sizeof(settings.portDriving[set]));
}

nfs::u32 frontend::menulists::controlsKept()
{
    return s_controlsKept;
}

/* 0x43cf80: the list's keys.  Nothing being changed: the arrows move the
 * pointer over the rows and Enter starts changing a binding. */
nfs::u32 frontend::menulists::listKey(App* app, u32 item, u32, std::uint16_t key)
{
    Arena arena(app);
    const u32 controls = controlsFor(arena);
    if (shownNow(arena, item, kListWidget) == 0)
        return 0;
    ControlsItem& list = controlsAt(arena, item);
    if (list.changing != -1)
    {
        listKeyChanging(arena, item, controls, key);
        return 2;
    }

    list.flags = std::uint8_t(list.flags & ~kCapturingKeys);
    s32 row = s32(frontend::menupointer::pointerListLine(app, list.boxTop, s32At(arena, kRowHeight)));
    u32 result = listKeyArrows(arena, item, key, row) ? 2 : 0;
    if (key == kKeyEnter)
    {
        result = 2;
        const u32 slot = controls + 4 * u(row);
        if (row < kRowsEachPlayer || (gameSettings(arena).playMode == 1 && row < kRowsEachPlayer * 2))
        {
            frontend::menulists::sampleAxesAtRest(app);
            const u32 before = settingsAt<u32>(app, slot);
            settingsAt<u32>(app, slot) = 0;
            arena.setDword(kBindingBefore, before);
            s_waitingSlot = slot;
            const std::uint8_t flags = std::uint8_t(list.flags | kCapturingKeys);
            list.changing = std::int16_t(row);
            arena.setDword(kHeardBinding, 0);
            list.flags = flags;
        }
    }
    return result;
}

/* 0x43d2b0: the box the list takes the pointer in, for the screen's layout. */
void frontend::menulists::listFitBox(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, kListWidget) == 0)
        return;
    ControlsItem& list = controlsAt(arena, item);
    list.boxLeft = list.x;
    list.boxTop = list.y;
    // The box's words are 16 bits: the rows' height times 0xd, and the columns' and the binding's widths with
    // the margin.
    list.boxHeight = std::int16_t(u32(arena.word(kRowHeight)) * 0xd);
    list.boxWidth = std::int16_t(u32(arena.word(kColumnLeft)) + u32(arena.word(kBindingWidth))
                                 + (gameSettings(arena).playMode == 1 ? 0xfa : 0x28));
}

/* 0x43d310: the list as its screen opens: its layout, in a race or in the
 * menus, and the joysticks waited for to let go. */
void frontend::menulists::listPrepare(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, kListWidget) == 0)
        return;
    ControlsItem& list = controlsAt(arena, item);
    if (arena.dword(kInRace) != 0)
    {
        arena.setDword(kPaneGap, 0xc8);
        if (gameSettings(arena).playMode == 1)
        {
            list.x = 0x3c;
            arena.setDword(kColumnLeft, 0x6e);
        }
        else
        {
            list.x = 0x96;
            arena.setDword(kColumnLeft, 0x96);
        }
        arena.setDword(kRowHeight, 0x16);
        arena.setDword(kBindingWidth, 0x7d);
    }
    else
    {
        arena.setDword(kPaneGap, 0xa5);
        arena.setDword(kColumnLeft, 0x6e);
        arena.setDword(kBindingWidth, 0x46);
        arena.setDword(kRowHeight, 0x19);
        arena.setWord(kRowShape, std::uint16_t(shapeNamed(arena, kRowShapeName.text)));
        arena.setWord(kRowLitShape, std::uint16_t(shapeNamed(arena, kRowLitShapeName.text)));
    }
    list.changing = -1;
    frontend::menulists::waitJoystickRelease(app);
}

/* 0x43d650: waiting until the joysticks are let go.  (The game's code asks of
 * them with its "any held" flag for the device number: of the first two only.) */
void frontend::menulists::waitJoystickRelease(App* app)
{
    Arena arena(app);
    u32 state[controls::host::kJoystickStateWords] = {};
    bool held;
    do
    {
        held = false;
        for (s32 i = 0; i < s32(gameSettings(arena).deviceCount); ++i)
        {
            if (readJoystick(arena, held ? 1u : 0u, state) && state[joystick::kAnyHeld / 4] != 0)
                held = true;
        }
        runSystemTasks(arena);
    } while (held);
}

/* 0x43d6a0: a binding taken away from the rows that had it: a key by its code,
 * an axis also where the two would share an end of its travel. */
nfs::u32 frontend::menulists::clearConflictingBindings(App* app, u32 binding)
{
    Arena arena(app);
    if (binding == 0)
        return 0;
    const s32 count = gameSettings(arena).playMode == 1 ? kRowsEachPlayer * 2 : kRowsEachPlayer;
    const u32 controls = controlsFor(arena);
    if (lowByte(binding) == kBindKey)
    {
        for (s32 row = 0; row < count; ++row)
        {
            const u32 at = controls + 4 * u(row);
            if (((settingsAt<u32>(app, at) << 8) >> 16) == ((binding << 8) >> 16))
                settingsAt<u32>(app, at) = 0;
        }
        return u(count);
    }
    u32 at = 0;
    for (s32 row = 0; row < count; ++row)
    {
        at = controls + 4 * u(row);
        const u32 other = settingsAt<u32>(app, at);
        bool clear = binding == other;
        if (!clear && lowByte(binding) == kBindAxis && lowByte(other) == kBindAxis && (other >> 28) == (binding >> 28)
            && ((other << 4) >> 28) == ((binding << 4) >> 28))
        {
            const u32 otherLow = (other << 16) >> 24, bindingHigh = (binding << 8) >> 24;
            const u32 otherHigh = (other << 8) >> 24, bindingLow = (binding << 16) >> 24;
            clear = otherLow == bindingHigh || bindingLow == otherHigh || otherHigh == bindingHigh || bindingLow == otherLow;
        }
        if (clear)
            settingsAt<u32>(app, at) = 0;
    }
    return at;
}

/* 0x43d7f0: a key binding's name: a line of the language's for the keys with
 * one, the character for the rest. */
nfs::u32 frontend::menulists::bindingKeyName(App* app, u32 binding, u32 buffer)
{
    Arena arena(app);
    const u32 scan = (binding << 8) >> 16;
    for (const NamedKey& key : kNamedKeys)
    {
        if (key.scan == scan)
        {
            const u32 name = languageText(arena, key.text);
            arena.copyString(buffer, name);
            return name;
        }
    }
    const u32 upper = crt::toupper(arena.app(), binding >> 24);
    return crt::sprintf(arena.app(), buffer, kFormatKey.address, arena::Words{upper});
}

/* 0x43d920: where each axis of the devices that are on rests now, for
 * 0x43be40 to tell them moved. */
void frontend::menulists::sampleAxesAtRest(App* app)
{
    Arena arena(app);
    u32 state[controls::host::kJoystickStateWords] = {};
    for (u32 device = 0; s32(device) < s32(gameSettings(arena).deviceCount); ++device)
    {
        if (gameSettings(arena).devices[device].kind == 0)
            continue;
        if (!readJoystick(arena, device, state))
            continue;
        for (u32 axis = 0; axis < 8; ++axis)
        {
            if (gameSettings(arena).devices[device].axisMask & (u32(1) << axis))
                arena.setDword(kAxisRest + (device << 5) + 4 * axis, u(s32(state[joystick::kAxes / 4 + axis]) >> 8));
        }
    }
}

namespace
{

/* ---------------------------------------------------------------------------
 * The colour picker
 * ------------------------------------------------------------------------- */

/* Its item is a ColourWheelItem (above): the areas of Hit below, the one under the pointer and the
 * one pressed. */
namespace picker
{
constexpr u32 kWidget = 0x13;

enum Hit : s32
{
    kHitNothing = 0,
    kHitOk = 1,
    kHitCancel = 2,
    kHitTriangle = 3,
    kHitBar = 4,
    kHitOutside = 5,
};
}

constexpr u32 kHueRampTexture = 0x5f3dd0;
constexpr ArenaString kNoName{ 0x5377dc, "" };
constexpr ArenaString kCarSelect1{ 0x5377e0, "CAR_SELECT_OBJ3DP1" };
constexpr ArenaString kCarSelect2{ 0x5377f4, "CAR_SELECT_OBJ3DP2" };
constexpr ArenaString kPickerShapes[] = { { 0x537808, "yar1" }, { 0x537810, "bdd2" }, { 0x537818, "ccdd" },
                                          { 0x537820, "ccht" }, { 0x537828, "ccbt" } };

/* 0x43de20's colour: hue, saturation and value (and a fourth) as opaque ARGB. */
u32 argbOf(Arena& arena, const u32 hsv[4])
{
    u32 rgb[4] = {};  // a hue whose sixth is outside 0..5 would leave red, green and blue unwritten
    load::host::hsvToColour(arena.app(), hsv, rgb);
    const u32 blue = rgb[2] & 0xff;
    return 0xff000000 | ((rgb[0] & 0xff) << 16) | ((rgb[1] & 0xff) << 8) | blue;
}

}  // namespace

/* 0x43db20: the bar's texture, the hues from top to bottom.  The colour and its ARGB, which the game's
 * code keeps in its frame, are C++ variables. */
void frontend::menulists::makeHueRamp(App* app)
{
    Arena arena(app);
    constexpr u32 kSide = 0x100;
    const u32 shape = ea::reserved(app, kNoName.address, 0x40014u, 0x10u);
    arena.setByte(shape, 0);
    arena.setWord(shape + 4, kSide);
    arena.setWord(shape + 6, kSide);
    arena.setByte(shape, 0x7d);
    u32 pixel = shape + 0x10;
    for (u32 hue = 0; hue < kSide; ++hue)
    {
        const u32 hsv[4] = { hue, 0xff, 0xff, 0xff };
        const u32 colour = argbOf(arena, hsv) | 0xff000000;
        for (u32 x = 0; x < kSide; ++x, pixel += 4)
            arena.setDword(pixel, colour);
    }
    port::shapes::host::texture(app, kHueRampTexture, shape, 0x40, 0u);
    ea::purgeBlock(app, shape);
}

/* 0x43dc90: the colour on the player's car, and the car's picture marked to be
 * drawn again. */
void frontend::menulists::applyColourToCar(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, picker::kWidget) == 0)
        return;
    const ColourWheelItem& wheel = wheelAt(arena, item);
    const u32 car = gameSettings(arena).players[wheel.player == 0 ? 0 : 1].car;
    const u32 hsv[4] = { wheel.hue, wheel.saturation, wheel.value, wheel.fourth };
    u32 rgb[4] = {};  // a hue whose sixth is outside 0..5 would leave red, green and blue unwritten
    load::host::hsvToColour(arena.app(), hsv, rgb);
    port::fields::customColourSet(app, car, s32(wheel.player), std::uint8_t(rgb[0]),
                                              std::uint8_t(rgb[1]), std::uint8_t(rgb[2]), std::uint8_t(0x80));
    if (wheel.player == 0)
    {
        const u32 menu = port::loop::currentMenuOf(app);
        fe::Item found = fe::findItem(arena, menu, kCarSelect1);
        if (found)
            port::record<Object3dItem>(app, found.address()).coloursChanged = 1;
    }
    if (wheel.player == 1)
    {
        const u32 menu = port::loop::currentMenuOf(app);
        fe::Item found = fe::findItem(arena, menu, kCarSelect2);
        if (found)
            port::record<Object3dItem>(app, found.address()).coloursChanged = 1;
    }
}

/* 0x43dd90: the colour taken, the picker gone. */
void frontend::menulists::acceptColour(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, picker::kWidget) == 0)
        return;
    ColourWheelItem& wheel = wheelAt(arena, item);
    const std::uint8_t flags = std::uint8_t(wheel.flags | menu::kHidden);
    wheel.flags = flags;
    wheel.flags = std::uint8_t(flags & ~kCapturingKeys);
    frontend::menulists::applyColourToCar(app, item);
}

/* 0x43ddd0: the colour as it was, the picker gone. */
void frontend::menulists::revertColour(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, picker::kWidget) == 0)
        return;
    ColourWheelItem& wheel = wheelAt(arena, item);
    wheel.flags = std::uint8_t(wheel.flags | menu::kHidden);
    wheel.hue = wheel.saved[0];
    wheel.saturation = wheel.saved[1];
    wheel.value = wheel.saved[2];
    wheel.fourth = wheel.saved[3];
    wheel.flags = std::uint8_t(wheel.flags & ~kCapturingKeys);
    frontend::menulists::applyColourToCar(app, item);
}

/* 0x43de60: where a colour puts its marker in the triangle of that width and
 * height: the row by one of its numbers, from the tip, the place in the row by
 * the other, inside the row's ends. */
nfs::u32 frontend::menulists::triangleFromColour(App* app, s32 width, s32 height, s32 across, s32 down,
                                             u32& outX, u32& outY)
{
    (void)app;
    const s32 half = halved(width);
    outY = u(times(minus(0xff, down), height) / 0xff);
    const s32 reach = times(down, half) / 0xff;
    const s32 low = half - reach, high = half + reach;
    const s32 product = times(high - low, minus(0xff, across));
    const s32 x = product / 0xff + low;
    const s32 clamped = low > x ? low : high < x ? high : x;
    outX = u(clamped);
    return u(x);
}

/* 0x43def0: back from a place in the triangle to the two numbers (the middle's,
 * at the tip where the row has no width). */
nfs::u32 frontend::menulists::colourAtPlace(App* app, s32 width, s32 height, u32& outAcross, u32& outDown,
                                        s32 x, s32 y)
{
    (void)app;
    const s32 half = halved(width);
    const s32 row = y < 0 ? 0 : height < y ? height : y;
    const s32 down = 0xff - times(row, 0xff) / height;
    outDown = u(down);
    const s32 reach = times(down, half) / 0xff;
    const s32 low = half - reach, high = half + reach;
    const s32 span = high - low;
    const s32 clamped = low > x ? low : high < x ? high : x;
    if (span == 0)
    {
        outAcross = 0x80;
        return u(low);
    }
    const s32 fraction = times(clamped - low, 0xff) / span;
    outAcross = u(0xff - fraction);
    return u(fraction);
}

/* 0x43dfb0: the picker's back, frame and title. */
nfs::u32 frontend::menulists::drawPickerFrame(App* app, u32 item)
{
    Arena arena(app);
    const ColourWheelItem& wheel = wheelAt(arena, item);
    drawShape(arena, wheel.panelShape, u(wheel.x), u(wheel.y));
    const s32 y = wheel.y;
    const s32 x = wheel.x;
    drawShape(arena, wheel.backShape, u(x - 0x23), u(y + 0xc));
    drawShape(arena, wheel.frameShape, u(x - 0x17), u(y - 1));
    return drawText(arena, wheel.title, u(wheel.x + 0xc), u(y - 1), kColourChosen);
}

/* 0x43e040: the swatch of the colour, with its shadow.  Its ARGB, which the game's code keeps in its
 * frame, a C++ variable. */
nfs::u32 frontend::menulists::drawColourSwatch(App* app, u32 item)
{
    Arena arena(app);
    const ColourWheelItem& wheel = wheelAt(arena, item);
    const u32 hsv[4] = { wheel.hue, wheel.saturation, wheel.value, wheel.fourth };
    const u32 argb = argbOf(arena, hsv);
    const s32 left = wheel.x + wheel.swatch.left;
    const s32 top = wheel.y + wheel.swatch.top;
    const u32 width = u(wheel.swatch.width);
    const u32 height = u(wheel.swatch.height);
    filledRectangle(arena, u(left + 3), u(top + 3), width, height, 0xff000000);
    return filledRectangle(arena, u(left), u(top), width, height, argb);
}

/* 0x43e0d0: the two buttons, the one under the pointer lit. */
nfs::u32 frontend::menulists::drawPickerButtons(App* app, u32 item)
{
    Arena arena(app);
    const ColourWheelItem& wheel = wheelAt(arena, item);
    const auto button = [&](std::uint16_t which, std::int16_t litShape, const PickerArea& area, u32 text) {
        const s32 x = wheel.x + area.left;
        const s32 y = wheel.y + area.top;
        if (wheel.underPointer == which)
            drawShape(arena, litShape, u(x), u(y));
        const u32 colour = wheel.underPointer == which ? kColourChosen : kColourPlain;
        return drawText(arena, text, u(x + 0xf), u(y), colour);
    };
    button(picker::kHitCancel, wheel.cancelLitShape, wheel.cancel, wheel.cancelText);
    return button(picker::kHitOk, wheel.okLitShape, wheel.ok, wheel.okText);
}

/* 0x43e1f0: the markers of the hue on the bar and of the colour in the
 * triangle, each with its shadow.  The marker's place, which the game's code has in its frame, C++
 * variables. */
nfs::u32 frontend::menulists::drawColourMarkers(App* app, u32 item)
{
    Arena arena(app);
    constexpr u32 kShadow = 0x7f000000;
    constexpr u32 kMarker = 0xff7f7fff;
    const ColourWheelItem& wheel = wheelAt(arena, item);
    u32 markerX = 0, markerY = 0;
    const u32 across = wheel.saturation;
    const u32 down = wheel.value;
    const s32 hueRow = times(s32(wheel.hue), wheel.bar.height) / 0xff;
    const u32 y = u(hueRow + wheel.bar.top + wheel.y - 3);
    const u32 x = u(wheel.bar.left + wheel.x - 3);
    const u32 barWidth = u(wheel.bar.width + 6);
    frameRectangle(arena, x + 1, y + 1, barWidth, 6, kShadow);
    frameRectangle(arena, x, y, u(wheel.bar.width + 6), 6, kMarker);
    frontend::menulists::triangleFromColour(app, wheel.triangle.width, wheel.triangle.height, s32(across), s32(down),
                                        markerX, markerY);
    const u32 colourX = markerX + u(wheel.x + wheel.triangle.left - 3);
    const u32 colourY = markerY + u(wheel.y + wheel.triangle.top - 3);
    frameRectangle(arena, colourX + 1, colourY + 1, 6, 6, kShadow);
    return frameRectangle(arena, colourX, colourY, 6, 6, kMarker);
}

/* 0x43e310: the triangle of the colour's hue, over its shadow and a translucent
 * edge. */
nfs::u32 frontend::menulists::drawColourTriangle(App* app, u32 item)
{
    Arena arena(app);
    const ColourWheelItem& wheel = wheelAt(arena, item);
    const u32 hsv[4] = { wheel.hue, 0xff, 0xff, 0xff };
    u32 rgb[4] = {};  // a hue whose sixth is outside 0..5 would leave red, green and blue unwritten
    load::host::hsvToColour(arena.app(), hsv, rgb);
    const u32 colour = ((rgb[0] & 0xff) << 16) | ((rgb[1] & 0xff) << 8) | (rgb[2] & 0xff);
    const s32 top = wheel.y + wheel.triangle.top;
    const s32 left = wheel.x + wheel.triangle.left;
    const s32 width = wheel.triangle.width;
    const s32 bottom = top + wheel.triangle.height;
    const s32 tip = left + halved(width);
    frontend::menuwidgets::shadedTriangle(app, u(left + 3), u(top + 3), u(left + width + 3), u(top + 3), u(tip + 3),
                                    u(bottom + 3), 0xff000000u, 0xff000000u, 0xff000000u);
    frontend::menuwidgets::shadedTriangle(app, u(left - 1), u(top - 1), u(left + width + 1), u(top - 1), u(tip),
                                    u(bottom + 1), colour | 0xaf000000, 0xafffffffu, 0xaf000000u);
    return frontend::menuwidgets::shadedTriangle(app, u(left), u(top), u(left + width), u(top), u(tip), u(bottom),
                                           colour | 0xff000000, 0xffffffffu, 0xff000000u);
}

namespace
{

/* A vertex of the bar's quad, as 0x4c12e0 clips it: x and y as floats, depth
 * and w, its colour, where it falls as flags, its place in the texture.  (The
 * clipping takes the four by address: they lie in a frame in the arena.) */
namespace vertex
{
constexpr u32 kX = 0x00;
constexpr u32 kY = 0x04;
constexpr u32 kZ = 0x08;
constexpr u32 kW = 0x0c;
constexpr u32 kColour = 0x10;
constexpr u32 kOutcode = 0x14;
constexpr u32 kU = 0x18;
constexpr u32 kV = 0x1c;
constexpr u32 kSize = 0x20;
}

// What the renderer clips to, compared as the game compares them: the floats'
// bits as integers.
constexpr u32 kClipW = 0x7d34f8;
constexpr u32 kClipLeft = 0x7d34fc;
constexpr u32 kClipRight = 0x7d350c;
constexpr u32 kClipTop = 0x7d3504;
constexpr u32 kClipBottom = 0x7d3500;

std::uint8_t vertexOutcode(const Arena& arena, const u32* corner)
{
    const s32 w = s32(corner[vertex::kW / 4]);
    if (w < 0 || w >= s32At(arena, kClipW))
        return 0x10;
    std::uint8_t code = 0;
    const s32 y = s32(corner[vertex::kY / 4]);
    if (y < 0 || y < s32At(arena, kClipTop))
        code |= 8;
    else if (y > s32At(arena, kClipBottom))
        code |= 4;
    const s32 x = s32(corner[vertex::kX / 4]);
    if (x < 0 || x < s32At(arena, kClipLeft))
        code |= 1;
    else if (x > s32At(arena, kClipRight))
        code |= 2;
    return code;
}

}  // namespace

/* 0x43e490: the bar: its shadow, and a quad with the hues' texture. */
void frontend::menulists::drawValueBar(App* app, u32 item)
{
    Arena arena(app);
    const ColourWheelItem& wheel = wheelAt(arena, item);
    const s32 x = wheel.x;
    const s32 y = wheel.y;
    const s32 left = wheel.bar.left + x;
    const s32 width = wheel.bar.width;
    const s32 right = wheel.bar.left + width + x;
    const s32 height = wheel.bar.height;
    const s32 top = wheel.bar.top + y;
    const s32 bottom = wheel.bar.top + height + y;
    filledRectangle(arena, u(left + 3), u(top + 3), u(width), u(height), 0xff000000);

    // The four corners, clockwise from the top left, each at a depth of the
    // game's and in white.
    u32 corners[4][vertex::kSize / 4] = {};
    const u32 depth = arena.dword(0x563aa8), w = arena.dword(0x563aac);
    const float leftAt = float(FloatMath::integer(left)), rightAt = float(FloatMath::integer(right));
    const float topAt = float(FloatMath::integer(top)), bottomAt = float(FloatMath::integer(bottom));
    const struct
    {
        float x, y;
        float across, down;
    } kCorners[4] = { { leftAt, topAt, 0.0f, 0.0f },
                      { rightAt, topAt, 1.0f, 0.0f },
                      { rightAt, bottomAt, 1.0f, 1.0f },
                      { leftAt, bottomAt, 0.0f, 1.0f } };
    for (u32 i = 0; i < 4; ++i)
    {
        u32* const corner = corners[i];
        const auto setFloat = [corner](u32 field, float value) { std::memcpy(corner + field / 4, &value, sizeof value); };
        setFloat(vertex::kX, kCorners[i].x);
        setFloat(vertex::kY, kCorners[i].y);
        corner[vertex::kZ / 4] = depth;
        corner[vertex::kW / 4] = w;
        corner[vertex::kColour / 4] = 0xffffffff;
        setFloat(vertex::kU, kCorners[i].across);
        setFloat(vertex::kV, kCorners[i].down);
    }
    renderState(arena, 1, arena.dword(kHueRampTexture));
    for (u32 i = 0; i < 4; ++i)
        corners[i][vertex::kOutcode / 4] = vertexOutcode(arena, corners[i]);
    vertices::quadClippedOn(arena.app(), corners[0], corners[1], corners[2], corners[3]);
}

namespace
{

s32 clampByte(s32 value)
{
    return value < 0 ? 0 : value > 0xff ? 0xff : value;
}

}  // namespace

/* 0x43e7a0: the area pressed followed by the pointer: the triangle's place,
 * the bar's hue.  The two numbers, which the game's code has in its frame, C++ variables. */
void frontend::menulists::pickerDragMoved(App* app, u32 item)
{
    Arena arena(app);
    ColourWheelItem& wheel = wheelAt(arena, item);
    s32 hue = s32(wheel.hue);
    u32 across = wheel.saturation;
    u32 down = wheel.value;
    const std::uint16_t pressed = wheel.pressed;
    if (pressed == picker::kHitTriangle)
    {
        const u32 x = arena.dword(kPointerX) - u(wheel.x) - u(wheel.triangle.left);
        const u32 y = arena.dword(kPointerY) - u(wheel.y) - u(wheel.triangle.top);
        frontend::menulists::colourAtPlace(app, wheel.triangle.width, wheel.triangle.height, across, down, s32(x), s32(y));
    }
    else if (pressed == picker::kHitBar)
    {
        const s32 y = s32(arena.dword(kPointerY) - u(wheel.y) - u(wheel.bar.top));
        hue = times(y, 0xff) / wheel.bar.height;
    }
    else
    {
        return;
    }
    wheel.hue = u(clampByte(hue));
    wheel.saturation = u(clampByte(s32(across)));
    wheel.value = u(clampByte(s32(down)));
}

/* 0x43e8e0: which of the picker's areas the pointer is on; the triangle only
 * between its sides. */
nfs::u32 frontend::menulists::pickerHitRegion(App* app, u32 item)
{
    Arena arena(app);
    const ColourWheelItem& wheel = wheelAt(arena, item);
    const s32 x = s32(arena.dword(kPointerX) - u(wheel.x));
    const s32 y = s32(arena.dword(kPointerY) - u(wheel.y));
    if (frontend::glue::pointerInBox(app, item + u32(offsetof(ColourWheelItem, boxTop))) == 0)
        return picker::kHitOutside;
    const auto inArea = [&](const PickerArea& area) {
        return x > area.left && x < area.left + area.width && y > area.top && y < area.top + area.height;
    };
    if (inArea(wheel.ok))
        return picker::kHitOk;
    if (inArea(wheel.cancel))
        return picker::kHitCancel;
    if (inArea(wheel.triangle))
    {
        const s32 left = wheel.triangle.left;
        const s32 half = halved(wheel.triangle.width);
        const s32 height = wheel.triangle.height;
        const s32 row = y - wheel.triangle.top;
        const s32 reach = (0xff - times(row > height ? height : row, 0xff) / height) * half / 0xff;
        if (x >= half - reach + left && x <= half + reach + left)
            return picker::kHitTriangle;
    }
    if (inArea(wheel.bar))
        return picker::kHitBar;
    return picker::kHitNothing;
}

/* 0x43ead0: the mouse on the picker: an area pressed, followed, and let go of
 * on the same area. */
void frontend::menulists::pickerMouse(App* app, u32 item)
{
    Arena arena(app);
    ColourWheelItem& wheel = wheelAt(arena, item);
    if (wheel.pressed == 0)
        wheel.underPointer = std::uint16_t(frontend::menulists::pickerHitRegion(app, item));
    if (wheel.underPointer != 0)
    {
        if (frontend::glue::mouseKey(app) == kKeyEnter)
            wheel.pressed = wheel.underPointer;
    }
    if (wheel.pressed == 0)
        return;
    if (frontend::glue::mouseKey(app) == kKeyEnter)
    {
        frontend::menulists::pickerDragMoved(app, item);
        return;
    }
    const u32 at = frontend::menulists::pickerHitRegion(app, item);
    if (at == u(std::int16_t(wheel.pressed)))
    {
        const std::uint16_t pressed = wheel.pressed;
        if (pressed == picker::kHitOk || pressed == picker::kHitCancel || pressed == picker::kHitOutside)
        {
            playEffect(arena, 0);
            if (pressed == picker::kHitOk)
                frontend::menulists::acceptColour(app, item);
            else if (pressed == picker::kHitCancel)
                frontend::menulists::applyColourToCar(app, item);
            else
                frontend::menulists::revertColour(app, item);
        }
    }
    wheel.pressed = 0;
}

/* 0x43ebc0: the picker on every pass, while it is up. */
nfs::u32 frontend::menulists::drawColourPicker(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, picker::kWidget) == 0)
        return 0;
    frontend::menulists::pickerMouse(app, item);
    frontend::menulists::drawPickerFrame(app, item);
    frontend::menulists::drawColourSwatch(app, item);
    if (arena.byte(kDisplayFlags) & kNoTranslucency)
        renderState(arena, 6, 1);
    frontend::menulists::drawColourTriangle(app, item);
    if (arena.byte(kDisplayFlags) & kNoTranslucency)
    {
        graphics::stateAnswer(app, 6, 0);
    }
    frontend::menulists::drawValueBar(app, item);
    frontend::menulists::drawColourMarkers(app, item);
    frontend::menulists::drawPickerButtons(app, item);
    return 0;
}

namespace
{

/* A step of a colour's number by the keys. */
void stepColour(u32& number, s32 step)
{
    number = u(clampByte(s32(number + u(step))));
}

}  // namespace

/* 0x43ec40: the picker's keys: the arrows move the colour, Tab goes from
 * button to button, Enter is the button's, Escape takes back. */
nfs::u32 frontend::menulists::pickerKey(App* app, u32 item, u32, std::uint16_t key)
{
    Arena arena(app);
    if (shownNow(arena, item, picker::kWidget) == 0)
        return 0;
    ColourWheelItem& wheel = wheelAt(arena, item);
    switch (key)
    {
    case kKeyEscape:
        // As at Enter and the pointer's move at Tab: what they leave in edx, the function leaves.
        playEffectLast(arena, 0);
        frontend::menulists::revertColour(app, item);
        return 2;
    case kKeyUp:
        stepColour(wheel.value, 10);
        return 2;
    case kKeyDown:
        stepColour(wheel.value, -10);
        return 2;
    case kKeyLeft:
        stepColour(wheel.saturation, 10);
        return 2;
    case kKeyRight:
        stepColour(wheel.saturation, -10);
        return 2;
    case kKeyPageUp:
        stepColour(wheel.hue, -10);
        return 2;
    case kKeyPageDown:
        stepColour(wheel.hue, 10);
        return 2;
    case kKeyTab:
    {
        const std::uint16_t under = wheel.underPointer;
        wheel.underPointer = under == picker::kHitOk ? picker::kHitCancel : picker::kHitOk;
        const bool ok = wheel.underPointer == picker::kHitOk;
        const PickerArea& area = ok ? wheel.ok : wheel.cancel;
        arena.setDword(kPointerX, u(wheel.x + area.left + halved(area.width)));
        arena.setDword(kPointerY, u(wheel.y + area.top + halved(area.height)));
        playEffect(arena, 1);
        setPointerLast(arena, arena.dword(kPointerX), arena.dword(kPointerY));
        return 2;
    }
    case kKeyEnter:
    {
        const std::uint16_t under = wheel.underPointer;
        if (under != picker::kHitOk && under != picker::kHitCancel)
            return 0;
        playEffectLast(arena, 0);
        if (under == picker::kHitOk)
            frontend::menulists::acceptColour(app, item);
        else
            frontend::menulists::applyColourToCar(app, item);
        return 2;
    }
    default:
        return 0;
    }
}

/* 0x43ef80: what the picker has the pointer show over it: 2 while the bar is
 * being dragged, 5 the triangle, 1 and 5 over them, 0 otherwise. */
nfs::u32 frontend::menulists::pickerPointerKind(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, picker::kWidget) == 0)
        return 0;
    const ColourWheelItem& wheel = wheelAt(arena, item);
    const std::uint16_t pressed = wheel.pressed;
    if (pressed == picker::kHitBar)
        return 2;
    if (pressed == picker::kHitTriangle)
        return 5;
    const std::uint16_t under = wheel.underPointer;
    if (under == picker::kHitBar)
        return 1;
    if (under == picker::kHitTriangle)
        return 5;
    return 0;
}

/* 0x43eff0: the box the picker takes the pointer in. */
void frontend::menulists::pickerFitBox(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, picker::kWidget) == 0)
        return;
    ColourWheelItem& wheel = wheelAt(arena, item);
    wheel.boxLeft = wheel.x;
    wheel.boxTop = wheel.y;
    wheel.boxHeight = wheel.height;
    wheel.boxWidth = wheel.width;
}

/* 0x43f030: the picker as the screen comes up, its colour a default, its
 * shapes found, its buttons as wide as their text, hidden until a colour is
 * asked for. */
void frontend::menulists::pickerPrepare(App* app, u32 item)
{
    Arena arena(app);
    if (shownNow(arena, item, picker::kWidget) == 0)
        return;
    ColourWheelItem& wheel = wheelAt(arena, item);
    if (wheel.height == 0)
        wheel.height = 0x50;
    if (wheel.width == 0)
        wheel.width = 0x50;
    wheel.hue = 0x7f;
    wheel.saturation = 0xdf;
    wheel.value = 0x4f;
    wheel.fourth = 0x7f;
    wheel.player = 0;
    wheel.backShape = std::int16_t(shapeNamed(arena, kPickerShapes[0].text));
    wheel.frameShape = std::int16_t(shapeNamed(arena, kPickerShapes[1].text));
    wheel.panelShape = std::int16_t(shapeNamed(arena, kPickerShapes[2].text));
    wheel.cancelLitShape = std::int16_t(shapeNamed(arena, kPickerShapes[3].text));
    const u32 lit = shapeNamed(arena, kPickerShapes[4].text);
    wheel.underPointer = 0;
    wheel.okLitShape = std::int16_t(lit);
    wheel.pressed = 0;
    wheel.ok.width = std::int16_t(fe::textWidth(arena, wheel.okText, kMenuFont) + 0xf);
    wheel.ok.height = 0x12;
    wheel.cancel.width = std::int16_t(fe::textWidth(arena, wheel.cancelText, kMenuFont) + 0xf);
    const std::uint8_t flags = std::uint8_t(wheel.flags | menu::kHidden);
    wheel.cancel.height = 0x12;
    wheel.flags = flags;
    wheel.flags = std::uint8_t(flags & ~kCapturingKeys);
    frontend::menulists::makeHueRamp(app);
}

/* 0x43f160: whether the picker is shown now. */
nfs::u32 frontend::menulists::pickerShown(App* app, u32 item)
{
    Arena arena(app);
    return shownNow(arena, item, picker::kWidget);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The network lobby's panel
 * ------------------------------------------------------------------------- */

// Whether the panel is open, whether the pointer is on it, where it is sliding.
constexpr u32 kPanelOpen = 0x555748;
constexpr u32 kPanelActive = 0x5556d0;
constexpr u32 kPanelTop = 0x5f3fc8;
constexpr u32 kPanelLeft = 0x5f3fcc;
constexpr u32 kPanelShapeId = 0x5556cc;        // int16: none, no panel
constexpr u32 kPanelSliding = 0x5f3fd8;
constexpr u32 kPanelSpin = 0x555750;
// The rectangle of its messages.
constexpr u32 kBoxLeft = 0x5f3fbc;
constexpr u32 kBoxRight = 0x5f3fb8;
constexpr u32 kBoxTop = 0x5f3fc4;
constexpr u32 kBoxBottom = 0x5f3fc0;
// The line being typed and the other buffer of messages.
constexpr u32 kTyping = 0x5f3fdc;
constexpr u32 kMessageBuffer = 0x5f3fd0;
constexpr u32 kCursorBlink = 0x5f40bc;
constexpr u32 kKeyPressed = 0x664654;
constexpr u32 kScreenUp = 0x8b7630;            // a screen up and taking keys; 0 as it is left

// The network's state.
constexpr u32 kNetState = 0x7a229c;            // word
constexpr u32 kNetClosing = 0x7a22da;          // word
constexpr u32 kNetLeft = 0x7a22dc;             // word
constexpr u32 kNetConnected = 0x7a22e0;

// Its shapes, int16 each.
constexpr u32 kIconPlain = 0x5f3ffa;
constexpr u32 kIconLit = 0x5f3ff8;
constexpr u32 kIconChosen = 0x5f3ff4;
constexpr u32 kGlowPlain = 0x5f3ff6;
constexpr u32 kGlowChosen = 0x5f4004;
constexpr u32 kButtonOpenPlain = 0x5f3ffe;
constexpr u32 kButtonOpenBack = 0x5f4000;
constexpr u32 kButtonClosedPlain = 0x5f3ffc;
constexpr u32 kButtonClosedBack = 0x5f4002;

constexpr ArenaString kCursor{ 0x5379ac, "_" };
constexpr ArenaString kNameSeparator{ 0x537834, ": " };

bool networkGone(const Arena& arena)
{
    return arena.word(kNetLeft) != 0 || arena.dword(kNetConnected) == 0;
}

void closePanel(Arena& arena)
{
    arena.setDword(kPanelOpen, 0);
    arena.setDword(kPanelActive, 0);
}

}  // namespace

/* 0x440b30: the icon of a player taking part. */
nfs::u32 frontend::menulists::drawPlayerIcon(App* app, u32 x, u32 y)
{
    Arena arena(app);
    return drawShapeLast(arena, s16At(arena, kIconPlain), x, y);
}

/* 0x440b50: the icon of a player of the list, chosen or not, in a glow that
 * pulses and goes along the list with the time. */
nfs::u32 frontend::menulists::drawPulsingIcon(App* app, u32 chosen, u32 index, u32 x, u32 y)
{
    Arena arena(app);
    constexpr s32 kPulse = 0x200;
    const s32 phase = s32(arena.dword(0x79c1a4) * 2) % kPulse;
    const s32 at = s32(u(phase) + ((7 - index) << 7)) % kPulse;
    const s32 glow = at >= 0x100 ? 0x1ff - at : at;
    const u32 colour = (u(glow) << 24) + 0xffffff;
    u32 result = colour;
    const u32 glowShape = chosen != 0 ? kGlowChosen : kGlowPlain;
    // Each call may be the last: what it leaves in ebx, ecx and edx, the function leaves.
    if (arena.word(glowShape) != 0)
        result = u(port::shapes::host::drawArt(arena.app(), s16At(arena, glowShape), s32(x - 6),
                                                            s32(y - 5), colour));
    if (chosen != 0)
    {
        if (arena.word(kIconChosen) != 0)
            result = drawShapeLast(arena, s16At(arena, kIconChosen), x - 1, y + 1);
    }
    else if (arena.word(kIconLit) != 0)
    {
        result = drawShapeLast(arena, s16At(arena, kIconLit), x, y);
    }
    return result;
}

/* 0x440d60: the pointer put on the panel's messages. */
nfs::u32 frontend::menulists::pointAtPanel(App* app)
{
    Arena arena(app);
    // By address: what the function leaves in eax is this one's.
    return setPointerLast(arena, arena.dword(kBoxLeft) + 0xa, arena.dword(kBoxTop) + 0xa);
}

namespace
{

/* The lines round the box of messages, of a colour for the pointer on it. */
void drawRacePanelLines(Arena& arena, u32 left, u32 top, u32 right, u32 bottom, u32 colour)
{
    shadedRectangle(arena, left - 1, top + 2, right - 2, top + 4, colour);
    shadedRectangle(arena, left - 2, top + 2, left, bottom, colour);
    shadedRectangle(arena, right - 4, top + 2, right - 2, bottom, colour);
    shadedRectangle(arena, left - 1, bottom - 0x12, right - 2, bottom - 0x10, colour);
    shadedRectangle(arena, left - 2, bottom, right - 2, bottom + 2, colour);
}

}  // namespace

/* 0x440d80: the panel over a network race's pause: at the view's side, if it
 * is open; 4 when the network has gone. */
nfs::u32 frontend::menulists::drawRacePanel(App* app)
{
    Arena arena(app);
    constexpr u32 kBack = 0x80222240;
    // The view's rectangle, which the game's code reads into its frame: only its width counts.
    u32 rectTop = 0, rectRight = 0;
    frontend::pause::readRectTo(app, 0x7cdac0u, rectTop, rectTop, rectRight, rectTop);
    const bool wideView = s32(rectRight) >= 0x280;
    arena.setDword(kBoxTop, 0x118);
    arena.setDword(kBoxRight, wideView ? 0x201 : 0x240);
    arena.setDword(kBoxBottom, 0x1a6);
    arena.setDword(kBoxLeft, wideView ? 0x80 : 0x40);
    const u32 left = arena.dword(kBoxLeft), top = arena.dword(kBoxTop);
    const u32 right = arena.dword(kBoxRight), bottom = arena.dword(kBoxBottom);
    if (arena.dword(kPanelOpen) != 0)
    {
        shadedRectangle(arena, left - 1, top + 2, right - 2, bottom + 2, kBack);
        const u32 over = frontend::menupointer::pointerOverRect(app, left, top, right - left - 4, bottom - top - 3);
        if (over != 0 && !dialogShown(arena))
        {
            if (networkGone(arena))
                closePanel(arena);
            else
                arena.setDword(kPanelActive, 1);
            drawRacePanelLines(arena, left, top, right, bottom, 0xff807020);
        }
        else
        {
            arena.setDword(kPanelActive, 0);
            drawRacePanelLines(arena, left, top, right, bottom, 0xff000040);
        }
        port::text::keepTextScaleOf(app);
        // The shade the game's code pushes, for the function to rewrite on a race's pause screens.
        u32 shade = 0x3f19999a;
        port::text::host::dimmed(app, shade);
        frontend::menulists::drawPanelMessages(app, left + 1, top + 3);
        port::text::restoreTextScaleOf(app);
    }
    else
    {
        arena.setDword(kPanelActive, 0);
    }
    if (networkGone(arena))
    {
        closePanel(arena);
        return 4;
    }
    return 0;
}

/* 0x441040: the panel beside a network screen on every pass: sliding in and
 * out, its parts, the button that opens it (turning, without translucency a
 * plain shape), its messages.  It returns what ends the screen: the lobby's
 * race started (0xb), the screen's network done with (6), the network gone (4). */
nfs::u32 frontend::menulists::panelFrame(App* app)
{
    Arena arena(app);
    constexpr u32 kEdge = 0xff1c1a73, kInner = 0xff0f0f4a;
    constexpr u32 kPaneDark = 0xff05053a, kPaneLight = 0xff141358;
    constexpr s32 kOpenLeft = 0x110, kClosedLeft = 0x251, kSlide = 0x28;
    constexpr u32 kPanelMost = 0x1b0;
    if (networkGone(arena))
        closePanel(arena);
    if (arena.dword(kInRace) != 0)
        return frontend::menulists::drawRacePanel(app);
    if (arena.word(kPanelShapeId) == 0)
        return 0;

    u32 buttonTurn;
    if (arena.dword(kPanelOpen) != 0)
    {
        buttonTurn = 0;
        const s32 at = s32At(arena, kPanelLeft);
        if (at > kOpenLeft)
        {
            arena.setDword(kPanelSliding, 0);
            arena.setDword(kPanelLeft, u(at - kSlide));
        }
        if (s32At(arena, kPanelLeft) < kOpenLeft)
            arena.setDword(kPanelLeft, kOpenLeft);
    }
    else
    {
        buttonTurn = 0xb4;
        const s32 at = s32At(arena, kPanelLeft);
        if (at < kClosedLeft)
            arena.setDword(kPanelLeft, u(at + kSlide));
        if (s32At(arena, kPanelLeft) > kClosedLeft)
            arena.setDword(kPanelLeft, kClosedLeft);
    }

    drawShape(arena, s16At(arena, kPanelShapeId), arena.dword(kPanelLeft), arena.dword(kPanelTop));
    const u32 panelLeft = arena.dword(kPanelLeft);
    const u32 left = panelLeft + 0x2f;
    const u32 right = panelLeft + 0x170;
    const u32 inner = right - 4;
    shadedRectangle(arena, left, 0x87, panelLeft + 0x31, kPanelMost, kInner);
    shadedRectangle(arena, inner, 0x87, right, kPanelMost, kEdge);
    shadedRectangle(arena, left, 0x87, right, 0x8b, kEdge);
    shadedRectangle(arena, left, 0x11d, right, 0x121, kEdge);
    shadedRectangle(arena, left, 0x199, right, 0x19d, kEdge);
    shadedRectangle(arena, left, 0x1ac, right, kPanelMost, kEdge);
    shadedRectangle(arena, left, 0x8b, inner, 0x8d, kInner);
    shadedRectangle(arena, left, 0x121, inner, 0x123, kInner);
    shadedRectangle(arena, left, 0x19d, inner, 0x19f, kInner);
    shadedRectangle(arena, left + 2, 0x8d, inner, 0x11d, kPaneLight, kPaneDark);
    shadedRectangle(arena, left + 2, 0x123, inner, 0x199, kPaneDark, kPaneLight);
    shadedRectangle(arena, left + 2, 0x19f, inner, 0x1ac, kPaneLight, kPaneDark);

    const u32 buttonX = arena.dword(kPanelLeft) + 0xd;
    const bool overButton = frontend::menupointer::pointerOverRect(app, buttonX, 0x18bu, 0x20u, 0x20u) != 0;
    const u32 turnedX = buttonX + 0x10;
    const bool plainShapes = (arena.byte(kDisplayFlags) & kNoTranslucency) != 0;
    if (overButton)
    {
        if (plainShapes)
        {
            drawShape(arena, s16At(arena, kButtonOpenPlain), buttonX, 0x18b);
        }
        else
        {
            drawTurnedShape(arena, s16At(arena, kButtonOpenBack), turnedX, 0x19b, buttonTurn);
            const u32 spin = arena.dword(kPanelSpin) + 0xa;
            arena.setDword(kPanelSpin, spin);
            drawTurnedShape(arena, s16At(arena, kButtonOpenPlain), turnedX, 0x19b, spin);
        }
    }
    else if (plainShapes)
    {
        drawShape(arena, s16At(arena, kButtonClosedBack), buttonX, 0x18b);
    }
    else
    {
        drawTurnedShape(arena, s16At(arena, kButtonClosedPlain), turnedX, 0x19b, buttonTurn);
        const u32 spin = arena.dword(kPanelSpin) + 5;
        arena.setDword(kPanelSpin, spin);
        drawTurnedShape(arena, s16At(arena, kButtonClosedBack), turnedX, 0x19b, spin);
    }

    frontend::menupointer::drawLobbyPlayers(app, arena.dword(kPanelLeft) + 0x2f, arena.dword(kPanelTop));
    const u32 width = right - left - 4;
    arena.setDword(kBoxLeft, left);
    arena.setDword(kBoxTop, 0x120);
    arena.setDword(kBoxRight, left + width);
    arena.setDword(kBoxBottom, 0x1ac);
    if (frontend::menupointer::pointerOverRect(app, left, 0x120u, width, 0x8cu) != 0
        && !dialogShown(arena))
    {
        if (networkGone(arena))
            closePanel(arena);
        else
            arena.setDword(kPanelActive, 1);
        constexpr u32 kLit = 0xff807020;
        shadedRectangle(arena, left - 1, 0x11f, right - 2, 0x121, kLit);
        shadedRectangle(arena, left - 2, 0x11f, left, 0x1ac, kLit);
        shadedRectangle(arena, right - 4, 0x11f, right - 2, 0x1ac, kLit);
        shadedRectangle(arena, left - 1, 0x19a, right - 2, 0x19c, kLit);
        shadedRectangle(arena, left - 2, 0x1ac, right - 2, 0x1ae, kLit);
    }
    else
    {
        arena.setDword(kPanelActive, 0);
    }
    frontend::menulists::drawPanelMessages(app, arena.dword(kPanelLeft) + 0x30, 0x11fu);

    // The port's: a screen drawn on as it is left drops what this returns (buttons::slideFinished, and port_loop.cpp's
    // leaveScreenCore), and a ready machine may leave one (readyMayGoBack there): the race's start waits for the next
    // screen's pass, which finds the host still at its barrier.
    const bool leaving = arena.dword(kScreenUp) == 0;
    if (!leaving && arena.word(kNetClosing) == 0 && arena.word(kNetLeft) == 0 && arena.word(kNetState) == 0x21)
    {
        frontend::netsession::barrier(app, 0x28, 0x21);
        port::dialogs::closeDialogOf(app);
        return 0xb;
    }
    if (arena.dword(kTyping) != 0 && frontend::netsession::lobbyChanged(app) == 0 && !leaving
        && frontend::netsession::allReady(app) != 0)
    {
        if (const u32 typing = arena.dword(kTyping))
        {
            ea::purgeBlock(app, typing);
            arena.setDword(kTyping, 0);
        }
        if (const u32 messages = arena.dword(kMessageBuffer))
        {
            ea::purgeBlock(app, messages);
            arena.setDword(kMessageBuffer, 0);
        }
        frontend::netsession::playersToRace(app);
        return 6;
    }
    if (arena.word(kNetLeft) != 0)
    {
        arena.setDword(kPanelOpen, 0);
        arena.setDword(kPanelLeft, kClosedLeft);
        return 4;
    }
    return 0;
}

namespace
{

u32 overPanelButton(Arena& arena)
{
    return frontend::menupointer::pointerOverRect(arena.app(), arena.dword(kPanelLeft) + 0xd, 0x18bu, 0x20u, 0x20u);
}

}  // namespace

/* 0x441680: whether the panel is to have the keys and the pointer: over its
 * button, or active. */
nfs::u32 frontend::menulists::panelBusy(App* app)
{
    Arena arena(app);
    if (networkGone(arena))
    {
        closePanel(arena);
        return 0;
    }
    if (arena.dword(kInRace) != 0)
        return 0;
    if (overPanelButton(arena) != 0)
        return 1;
    return arena.dword(kPanelActive) != 0 ? 1 : 0;
}

/* 0x441700: a key for the panel: Enter over its button opens and closes it;
 * while it is active or open the rest are the typed line's, an arrow or so
 * leaving it open.  2 when the key is spent. */
nfs::u32 frontend::menulists::panelKey(App* app, std::uint16_t key)
{
    Arena arena(app);
    u32 result = 0;
    if (networkGone(arena))
        closePanel(arena);
    if (arena.word(kPanelShapeId) == 0)
        return 0;
    if (key == kKeyEnter && arena.dword(kFromMouse) != 0 && arena.dword(kInRace) == 0 && overPanelButton(arena) != 0)
    {
        result = 2;
        arena.setDword(kPanelOpen, arena.dword(kPanelOpen) == 0 ? 1 : 0);
    }
    if (arena.dword(kPanelActive) == 0)
    {
        if (arena.dword(kPanelOpen) == 0)
            return result;
        const u32 pressed = arena.dword(kKeyPressed);
        if (pressed == kKeyUp || pressed == kKeyRight || pressed == kKeyDown || pressed == kKeyLeft
            || pressed == kKeyEnter || pressed == kKeyEscape)
            return result;
        frontend::menulists::pointAtPanel(app);
    }
    frontend::menulists::typeInPanel(app, arena.dword(kKeyPressed));
    return 2;
}

/* 0x4418e0: how wide a message may be, in the box's width. */
nfs::u32 frontend::menulists::panelLineWidth(App* app)
{
    Arena arena(app);
    const s32 across = s32(arena.dword(kBoxRight) - arena.dword(kBoxLeft));
    const u32 width = across > 0 ? u(across) : u32(0) - u(across);
    return width - 0x14;
}

/* 0x441900: whether a message fits a line, in the panel's font. */
nfs::u32 frontend::menulists::panelLineFits(App* app, u32 text)
{
    Arena arena(app);
    if (text == 0 || arena.byte(text) == 0)
        return 1;
    port::text::selectFontOf(app, kMenuFont);
    const s32 width = s32(frontend::menulists::panelLineWidth(app));
    return fe::textWidth(arena, text, kMenuFont) <= width ? 1 : 0;
}

/* The same of a host string. */
nfs::u32 frontend::menulists::host::panelLineFits(App* app, const char* text)
{
    if (text == nullptr || text[0] == 0)
        return 1;
    port::text::selectFontOf(app, kMenuFont);
    const s32 width = s32(frontend::menulists::panelLineWidth(app));
    return s32(port::text::host::menuTextWidth(app, text, kMenuFont)) <= width ? 1 : 0;
}

/* 0x441950: the panel's messages, each cut until it fits its line, and under
 * them the line being typed, as much of its end as fits, and the cursor.  The
 * line on the host.  The code's starts as the 0x64 bytes at 0x43f180, which the
 * strncpy writes over before anything reads them; here it keeps a 0 after its
 * 0x64 bytes, where the code's frame has more of its own. */
void frontend::menulists::drawPanelMessages(App* app, u32 x, u32 y)
{
    Arena arena(app);
    constexpr u32 kPrompt = 0x23;
    constexpr u32 kLineLength = 0x64;
    constexpr u32 kMessageSize = 0x65;
    char line[kLineLength + 1] = {};
    if (arena.dword(kTyping) == 0 || arena.dword(kMessageBuffer) == 0)
        return;
    raceload::messageLinesShown(app);
    const u32 messages = collide::messageLinesCopied(arena.app(), 0);
    u32 lineY = y;
    for (s32 i = 0;; ++i)
    {
        if (i >= s32At(arena, messages))
            break;
        std::strncpy(line, &app->getMemory<char>(messages + 4 + u(i) * kMessageSize), kLineLength);
        while (frontend::menulists::host::panelLineFits(app, line) == 0 && line[0] != 0)
            line[std::strlen(line) - 1] = 0;
        drawHostText(arena, line, x, lineY, kColourChosen);
        lineY += 0xd;
    }
    port::text::selectFontOf(app, kMenuFont);
    if (arena.dword(kTyping) == 0)
        return;
    const u32 typedY = y + 0x7c;
    const s32 room = s32(frontend::menulists::panelLineWidth(app));
    const s32 promptWidth = fe::textWidth(arena, fe::text(arena, kPrompt), kMenuFont);
    s32 fit = minus(room, promptWidth);
    if (fit <= 0)
        fit = minus(0, fit);
    u32 skipped = 0;
    while (fe::textWidth(arena, arena.dword(kTyping) + skipped, kMenuFont) > fit)
        ++skipped;
    drawText(arena, fe::text(arena, kPrompt), x, typedY, kColourPlain);
    const u32 typedX = x + u(promptWidth);
    drawText(arena, arena.dword(kTyping) + skipped, typedX, typedY, kColourChosen);
    const s32 blink = s32(arena.dword(kCursorBlink) + 1);
    const s32 phase = blink % 0x1e;
    arena.setDword(kCursorBlink, u(phase));
    if (phase >= 0xf)
        return;
    const u32 typedWidth = u(fe::textWidth(arena, arena.dword(kTyping) + skipped, kMenuFont));
    drawTextLast(arena, kCursor.address, typedX + typedWidth, typedY, kColourChosen);
}

/* 0x441b20: a key for the line being typed: Enter sends it with the player's
 * name before it, Backspace and Delete take the last character off, Escape
 * nothing, what may be typed goes on its end, up to 0x56 of them.  2 when the key
 * is spent. */
nfs::u32 frontend::menulists::typeInPanel(App* app, u32 pressed)
{
    Arena arena(app);
    const std::uint16_t key = std::uint16_t(pressed);
    constexpr u32 kTypedMost = 0x56;
    const u32 typing = arena.dword(kTyping);
    if (typing == 0 || arena.dword(kPanelOpen) == 0 || arena.dword(kFromMouse) != 0)
        return 0;
    if (key == kKeyEnter)
    {
        // The message on the host: the player's name, ": ", and what strncat takes of the line
        // typed, 0x57 at most.
        std::string message = gameSettings(app).players[0].name;
        message += &app->getMemory<char>(kNameSeparator.address);
        const char* typed = &app->getMemory<char>(arena.dword(kTyping));
        std::size_t taken = 0;
        while (taken < 0x57 && typed[taken] != 0)
            ++taken;
        message.append(typed, taken);
        raceload::typedMessageSent(arena.app(), message.c_str());
        crt::memset(arena.app(), arena.dword(kTyping), 0, 0x64);
    }
    else if (key == kKeyBackspace || key == kKeyDelete)
    {
        const std::uint32_t length = arena.length(arena.dword(kTyping));
        if (length != 0)
            arena.setByte(arena.dword(kTyping) + length - 1, 0);
    }
    else if (key != kKeyEscape)
    {
        if ((frontend::menulists::characterAllowed(app, key & 0xffu, 3u) & 0xff) != 0)
        {
            const u32 text = arena.dword(kTyping);
            const std::uint32_t length = arena.length(text);
            if (length < kTypedMost)
            {
                arena.setByte(text + length + 1, 0);
                arena.setByte(text + length, std::uint8_t(key));
            }
        }
    }
    return 2;
}

namespace
{

/* ---------------------------------------------------------------------------
 * What may be typed
 * ------------------------------------------------------------------------- */

}  // namespace

/* 0x4434f0: whether a character may be typed at all: 1 or 0 (the callers read the answer's low byte). */
nfs::u32 frontend::menulists::characterInRange(App*, u32 character)
{
    const bool typable = s32(character) >= 0x20 && s32(character) <= 0xff;
    return typable ? 1 : 0;
}

/* 0x443510 and 0x443620: the same for a byte. */
nfs::u32 frontend::menulists::byteInRange(App* app, u32 character)
{
    Arena arena(app);
    return frontend::menulists::characterInRange(app, character & 0xff);
}

/* 0x443620: the same. */
nfs::u32 frontend::menulists::byteInRangeAgain(App* app, u32 character)
{
    Arena arena(app);
    return frontend::menulists::characterInRange(app, character & 0xff);
}

/* 0x4435c0: the characters of a number or a network address: 1 or 0 (the callers read the answer's low byte). */
nfs::u32 frontend::menulists::characterOfAddress(App*, u32 character)
{
    static const std::uint8_t kAllowed[26] = { 1, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
    const std::uint8_t index = std::uint8_t((character & 0xff) - 0x20);
    const std::uint8_t allowed = index < std::size(kAllowed) ? kAllowed[index] : 0;
    return allowed;
}

namespace
{

/* 0x443520 and 0x4435e0: whether a whole text passes a character's test; none does that is empty.
 * 1 or 0 (the callers read the answer's low byte). */
template <typename Test>
u32 wholeTextPasses(Arena& arena, u32 text, Test test)
{
    // The text may be a settings field's name (an address, a player's name).
    nfs::App* const app = arena.app();
    if (text == 0 || placeAt<std::uint8_t>(app, text) == 0)
        return 0;
    for (u32 at = text;; ++at)
    {
        const std::uint8_t c = placeAt<std::uint8_t>(app, at);
        if (c == 0)
            return 1;
        if ((test(c) & 0xff) == 0)
            return 0;
    }
}

}  // namespace

/* 0x443520: whether every byte of a text may be typed (0x443510). */
nfs::u32 frontend::menulists::textInRange(App* app, u32 text)
{
    Arena arena(app);
    return wholeTextPasses(arena, text, [&](std::uint8_t c) { return frontend::menulists::byteInRange(app, c); });
}

/* 0x4435e0: whether a whole text is a number or a network address (0x4435c0). */
nfs::u32 frontend::menulists::textOfAddress(App* app, u32 text)
{
    Arena arena(app);
    return wholeTextPasses(arena, text,
                           [&](std::uint8_t c) { return frontend::menulists::characterOfAddress(app, c); });
}

namespace
{

/* 0x4436c0, 0x443740, 0x4437c0: a character by the test of the language's,
 * of a table of three; any without one.  Every language's row (seven from 0x558c7c, in the
 * game's data; nothing writes them) has the same tests: 0x443510 in the first table, 0x4435c0
 * in the second, 0x443620 in the third -- IDs once the menus are loaded, called through them
 * (menu_handlers.h). */
u32 languageCharacterTest(Arena& arena, u32 character, u32 table)
{
    const u32 row = gameSettings(arena).language * 20;
    const u32 test = arena.dword(table + row);
    if (test == 0)
        return 1;
    return menu::charTest(arena.app(), test, character & 0xff);
}

}  // namespace

/* 0x4436c0, 0x443740, 0x4437c0: by the first, second and third tests of the table. */
nfs::u32 frontend::menulists::languageTestFirst(App* app, u32 character)
{
    Arena arena(app);
    return languageCharacterTest(arena, character, 0x558c7c);
}

nfs::u32 frontend::menulists::languageTestSecond(App* app, u32 character)
{
    Arena arena(app);
    return languageCharacterTest(arena, character, 0x558c84);
}

nfs::u32 frontend::menulists::languageTestThird(App* app, u32 character)
{
    Arena arena(app);
    return languageCharacterTest(arena, character, 0x558c8c);
}

/* 0x443810: whether a character may be typed in a line of a kind (a name,
 * then the language's three). */
nfs::u32 frontend::menulists::characterAllowed(App* app, u32 character, u32 kind)
{
    Arena arena(app);
    switch (kind)
    {
    case 0:
        return text::shortNameCharacter(app, character & 0xff);
    case 1:
        return frontend::menulists::languageTestFirst(app, character & 0xff);
    case 2:
        return frontend::menulists::languageTestSecond(app, character & 0xff);
    case 3:
        return frontend::menulists::languageTestThird(app, character & 0xff);
    default:
        break;
    }
    return 0;  // no test for another kind: the callers read the low byte
}

namespace
{

/* ---------------------------------------------------------------------------
 * The screen modes' list
 * ------------------------------------------------------------------------- */

constexpr u32 kModeCount = 0x559218;
constexpr u32 kModeLines = 0x5591ec;           // int16 for each: its line of the list
constexpr u32 kModes = 0x661220;
constexpr u32 kModeSize = 0x114;
constexpr u32 kModeHeight = 4;

}  // namespace

/* 0x4482c0: the list made afresh from the driver, by way of 0x448210. */
void frontend::menulists::listModes(App* app)
{
    Arena arena(app);
    arena.setDword(kModeCount, 0);
    ea::clearBytes(arena.app(), kModeLines, 0x2a);
    graphics::screenModesListed(arena.app());
}

/* 0x4482f0: the list made, the mode chosen still in it, its width. */
nfs::u32 frontend::menulists::chosenModeWidth(App* app)
{
    Arena arena(app);
    frontend::menulists::listModes(app);
    if (s32(gameSettings(arena).screenMode) >= s32At(arena, kModeCount))
        gameSettings(arena).screenMode = 0;
    return arena.dword(kModes + kModeSize * gameSettings(arena).screenMode);
}

/* 0x448330: the mode chosen, copied by way of a copy of it, as the game's code
 * has it on the stack. */
nfs::u32 frontend::menulists::copyChosenMode(App* app, u32 out)
{
    Arena arena(app);
    u32 copy[kModeSize / 4];
    if (s32At(arena, kModeCount) <= s32(gameSettings(arena).screenMode))
        gameSettings(arena).screenMode = 0;
    const u32 mode = kModes + kModeSize * gameSettings(arena).screenMode;
    for (u32 i = 0; i < kModeSize / 4; ++i)
        copy[i] = arena.dword(mode + i * 4);
    for (u32 i = 0; i < kModeSize / 4; ++i)
        arena.setDword(out + i * 4, copy[i]);
    return out;
}

nfs::u32 frontend::menulists::copyChosenModeTo(App* app, ModeCopy& out)
{
    Arena arena(app);
    if (s32At(arena, kModeCount) <= s32(gameSettings(arena).screenMode))
        gameSettings(arena).screenMode = 0;
    const u32 mode = kModes + kModeSize * gameSettings(arena).screenMode;
    for (u32 i = 0; i < kModeSize / 4; ++i)
        out[i] = arena.dword(mode + i * 4);
    return 0;  // the copy's address in the game's code, which no caller here reads
}

/* 0x4483a0: the list made, the mode of a width chosen; the first if none is. */
nfs::u32 frontend::menulists::chooseModeOfWidth(App* app, u32 width)
{
    Arena arena(app);
    frontend::menulists::listModes(app);
    for (s32 i = 0; i < s32At(arena, kModeCount); ++i)
    {
        const u32 mode = kModes + kModeSize * u(i);
        if (width == arena.dword(mode))
        {
            const u32 height = arena.dword(mode + kModeHeight);
            gameSettings(arena).screenMode = u(i);
            // port: a shape's mark kept in place of its width (screen_shapes.h)
            gameSettings(arena).screenWidth = screenWidthKept(width, height);
            return height;
        }
    }
    const u32 height = arena.dword(kModes + kModeHeight);
    gameSettings(arena).screenWidth = screenWidthKept(arena.dword(kModes), height);
    gameSettings(arena).screenMode = 0;
    return height;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The race's pause menu
 * ------------------------------------------------------------------------- */

constexpr u32 kPauseNextAnswer = 0x559254;     // the answer to take next, set from outside
constexpr u32 kPauseDone = 0x559228;
constexpr u32 kCurrentMenu = 0x559230;
constexpr u32 kFirstMenu = 0x6040d0;
constexpr u32 kLastAnswer = 0x66296c;
constexpr u32 kPauseActive = 0x8b7630;
constexpr u32 kScreenStack = 0x6627fc;         // [1] to [20]
constexpr u32 kMenuCount = 0x660bb0;

constexpr ArenaString kPauseFile{ 0x53905c, "pause" };
constexpr ArenaString kPauseMultiFile{ 0x539054, "mspause" };
constexpr ArenaString kPauseAdditionsFile{ 0x539064, "ad" };
constexpr ArenaString kContinueItem{ 0x539068, "PSE_CONTINUE" };
constexpr ArenaString kRestartItem{ 0x539078, "PSE_RESTART" };

void clearScreenStack(Arena& arena)
{
    for (u32 i = 1; i <= 0x14; ++i)
        arena.setDword(kScreenStack + 4 * i, 0);
}

u32 enterScreen(Arena& arena, u32 menu)
{
    return u(port::loop::enterScreenOf(arena.app(), menu));
}

void leaveScreen(Arena& arena, u32 menu, u32 action)
{
    port::loop::leaveScreenOf(arena.app(), menu, action);
}

}  // namespace

/* 0x44b950: the pause menu as a race pauses for the first time: its text and
 * its screens loaded, its first screen open. */
nfs::u32 frontend::menulists::racePauseMenuBegin(App* app)
{
    Arena arena(app);
    constexpr u32 kCommandLine = 0x55eb2e;     // byte
    constexpr std::uint8_t kAdditions = 0x20;
    constexpr u32 kPlayerState = 0x5efac8;
    arena.setDword(kInRace, 1);
    arena.setDword(kPauseNextAnswer, 0);
    arena.setDword(kPauseDone, 0);
    port::text::host::loadedLanguageText(app, s32(gameSettings(arena).language));
    clearScreenStack(arena);
    arena.setDword(kLastAnswer, 5);
    bool multi = false;
    if (arena.byte(kCommandLine) & kAdditions)
    {
        const u32 player = arena.dword(kPlayerState);
        multi = (arena.byte(player + 0x200) & 1) != 0 && (arena.dword(player + 0x2c4) == 3 || arena.dword(player + 0x2c4) == 4);
    }
    // ebx and ecx as they are handed on.
    const auto load = [&](u32 name, u32 reset) {
        port::menus::menusLoaded(app, name, reset);
    };
    if (multi)
    {
        load(kPauseMultiFile.address, 1);
    }
    else
    {
        load(kPauseFile.address, 1);
        if (arena.byte(kCommandLine) & kAdditions)
            load(kPauseAdditionsFile.address, 0);
    }
    arena.setDword(kCurrentMenu, kFirstMenu);
    const u32 entered = enterScreen(arena, kFirstMenu);
    arena.setDword(kPauseActive, 1);
    return entered;
}

/* 0x44ba30: the pause menu as a race pauses again, its screens loaded. */
nfs::u32 frontend::menulists::racePauseMenuAgain(App* app)
{
    Arena arena(app);
    arena.setDword(kPauseNextAnswer, 0);
    arena.setDword(kInRace, 1);
    clearScreenStack(arena);
    arena.setDword(kLastAnswer, 5);
    arena.setDword(kCurrentMenu, kFirstMenu);
    const u32 entered = enterScreen(arena, kFirstMenu);
    arena.setDword(kPauseActive, 1);
    return entered;
}

namespace
{

u32 selectedItemOf(Arena& arena, u32 menu)
{
    const menu::Screen& screen = screenAt(arena, menu);
    const s32 index = screen.firstItem + screen.selected;
    return menu::kItems + u(index) * menu::kItemSize;
}

/* A screen's handler for every pass (menu::Screen::onFrame), eax and edx the screen, through its ID
 * (menu_handlers.h): its row's of the handlers' table (0x555c48, in the game's data, port::menus copies
 * them), or what port::connect and port::display put in their place.  What the handler leaves in eax is not read. */
void screenFrame(Arena& arena, u32 handler, u32 menu)
{
    menu::onFrame(arena.app(), handler, menu);
}

/* What the pointer is on and the key, for 0x44bac0: the answer of the dialog
 * or of the screen, 0 for none. */
u32 racePauseMenuInput(Arena& arena)
{
    nfs::App* const app = arena.app();
    const u32 under = u(port::loop::itemUnderMouseOf(app, arena.dword(kCurrentMenu)));
    const u32 menu = arena.dword(kCurrentMenu);
    const s32 selected = screenAt(arena, menu).selected;
    if (u(selected) != under && port::loop::selectableOf(app, selected, menu) != 0)
    {
        menu::Screen& current = screenAt(arena, arena.dword(kCurrentMenu));
        current.previous = current.selected;
    }
    screenAt(arena, arena.dword(kCurrentMenu)).selected =
        under == 0xffffffff ? menu::kNoItem : std::int16_t(std::uint16_t(under));
    const u32 key = u(port::text::host::menuKey(app, 1u));
    if ((key & 0xffff) == 0)
        return 0;
    const u32 asWord = u(std::int16_t(key));
    if (dialogShown(arena))
        return u(port::dialogs::dialogKeyOf(app, asWord));
    return u(port::loop::handleKeyOf(app, arena.dword(kCurrentMenu), asWord));
}

/* The selected button followed to its next screen, for the answer 5 of 0x44bac0:
 * 5 when it is opened, 3 to go back when there is none, or the button is the
 * screen's Escape. */
u32 racePauseFollowButton(Arena& arena)
{
    const u32 menu = arena.dword(kCurrentMenu);
    const u32 selected = selectedItemOf(arena, menu);
    // The Escape button's index, which the game's code has the look-up write into its frame (unread).
    u32 escapeIndex = 0;
    if (u(port::loop::host::escapeButton(arena.app(), menu, escapeIndex)) == selected)
        return 3;
    const u32 next = itemAt(arena, selected).type == menu::kButton
                         ? port::record<menu::ButtonItem>(arena.app(), selected).nextMenu
                         : 0;
    if (next == 0)
        return 3;
    u32 index = 0;
    while (s32(index) < s32At(arena, kMenuCount)
           && crt::strcmp(arena.app(), next,
                                                        screenAt(arena, kFirstMenu + index * sizeof(menu::Screen)).name)
                  != 0)
        ++index;
    if (s32(index) >= s32At(arena, kMenuCount))
        return 3;
    port::loop::pushMenuOf(arena.app());
    leaveScreen(arena, arena.dword(kCurrentMenu), 5);
    const u32 to = kFirstMenu + index * u32(sizeof(menu::Screen));
    arena.setDword(kCurrentMenu, to);
    enterScreen(arena, to);
    return 5;
}

}  // namespace

namespace
{

/* port: what the player changed in the pause menu saved soon after, as port_loop.cpp's menus do it: an app swiped
 * away out of a paused race never comes to the race's end, where it was saved.  Not while a dialog is up, an item has
 * the keys or a control waits for its new key (half done), nor in a network race, nor while F9 has the effects and
 * the engine silenced (decompiled::swapRaceVolumes: the settings hold 0 then, the race's end puts them back).  On the
 * first screen at once: Done or Cancel is behind the player there, and Continue may come before the moment is over. */
void savePausedSettings(Arena& arena)
{
    constexpr u32 kRaceVolumesToSettings = 0x552909;  // byte: 0 while F9 has them silenced
    nfs::App* const app = arena.app();
    if (s32(gameSettings(arena).playMode) > 1 || dialogShown(arena) || frontend::menulists::bindingWaits()
        || arena.byte(kRaceVolumesToSettings) == 0)
        return;
    const u32 menu = arena.dword(kCurrentMenu);
    if (screenAt(arena, menu).selected != menu::kNoItem
        && (itemAt(arena, selectedItemOf(arena, menu)).flags & menu::kHasKeys) != 0)
        return;
    load::configSavedIfChanged(app, menu == kFirstMenu);
}

}  // namespace

/* 0x44bac0: a pass of the pause menu: what the pointer is on, the key, the
 * answer it gives (6, 10, 11, 12 close the screen, 9 reopens it, 5 follows the
 * selected button to its next screen, 3 and 1 go back, the first screen
 * closing).  The screen open then has its pass; otherwise the answer says what
 * the race is to do: 3, 4, 5 by the answer, 1 and 2 by the selected item. */
nfs::u32 frontend::menulists::racePauseMenuFrame(App* app)
{
    Arena arena(app);
    bool screenStaysOpen = true;
    u32 answer = arena.dword(kPauseNextAnswer);
    if (answer != 0)
        arena.setDword(kPauseNextAnswer, 0);
    else
        answer = racePauseMenuInput(arena);
    if (answer != 0)
    {
        arena.setDword(kLastAnswer, answer);
        switch (answer)
        {
        case 5:
            answer = racePauseFollowButton(arena);
            break;
        case 6:
        case 10:
        case 11:
        case 12:
            leaveScreen(arena, arena.dword(kCurrentMenu), answer);
            screenStaysOpen = false;
            break;
        case 9:
            leaveScreen(arena, arena.dword(kCurrentMenu), answer);
            enterScreen(arena, arena.dword(kCurrentMenu));
            break;
        default:
            break;
        }
        if (answer == 3 || answer == 1)
        {
            const u32 menu = arena.dword(kCurrentMenu);
            if (menu == kFirstMenu)
            {
                screenStaysOpen = false;
            }
            else
            {
                leaveScreen(arena, menu, answer);
                port::loop::popMenuOf(app);
                enterScreen(arena, arena.dword(kCurrentMenu));
            }
        }
    }
    if (screenStaysOpen)
    {
        const u32 menu = arena.dword(kCurrentMenu);
        const u32 handler = screenAt(arena, menu).onFrame;
        if (handler != 0)
            screenFrame(arena, handler, menu);
        savePausedSettings(arena);
        return 0;
    }
    if (answer == 12)
        return 3;
    if (answer == 11)
        return 4;
    if (answer == 10)
        return 5;
    const u32 selected = selectedItemOf(arena, arena.dword(kCurrentMenu));
    if (selected == 0 || itemAt(arena, selected).codelink == 0)
        return 0;
    const auto names = [&](const ArenaString& name) {
        return port::menus::host::codelinkNames(app, arena::text(app, itemAt(arena, selected).codelink), name.text);
    };
    if (names(kContinueItem))
        return 1;
    if (names(kRestartItem))
        return 2;
    return 0;
}

/* 0x448210, the driver's list of modes handed to it one by one: a mode for the Screen
 * Size list, up to 20, with its line, "640 x 480 x 16", " (z)" when it has a depth
 * buffer.  The depth shown is the one a race is drawn in (the port's full colour change's
 * reason), and a shape's line its name (Screen Size, the port's; screen_shapes.h). */
static constexpr ArenaString kModeFormat{ 0x538d48, "%d x %d x %d" };
static constexpr ArenaString kModeHasDepthBuffer{ 0x538d58, " (z)" };

nfs::u32 frontend::menulists::addScreenMode(App* app, u32 width, u32 height, u32 bits, u32 depth,
                                          u32 depthBuffer)
{
    Arena arena(app);
    constexpr u32 kModeCount = 0x559218, kModes = 0x661220, kModeSize = 0x114;
    constexpr u32 kModeLineIds = 0x5591ec, kFirstLineId = 0x7a8;
    constexpr std::int32_t kMostModes = 20;
    const u32 count = arena.dword(kModeCount);
    const u32 entry = kModes + count * kModeSize;
    if (std::int32_t(count) >= kMostModes)
    {
        return count * kModeSize;
    }
    const u32 shown = shownDepth(depth);
    arena.setDword(entry, width);
    arena.setDword(entry + 4, height);
    arena.setDword(entry + 8, bits);
    arena.setDword(entry + 0xc, depth);
    arena.setDword(entry + 0x10, depthBuffer);
    const u32 line = entry + 0x14;
    crt::sprintf(app, line, kModeFormat.address, arena::Words{height, bits, shown});
    if (arena.dword(entry + 0x10) != 0)
    {
        const u32 length = arena.length(line);
        arena.copyString(line + length, kModeHasDepthBuffer.address);
    }
    screenShapeLabel(app, entry);
    const u32 index = arena.dword(kModeCount);
    const u32 id = arena.word(kModeCount) + kFirstLineId;
    arena.setDword(kModeCount, index + 1);
    arena.setWord(kModeLineIds + index * 2, std::uint16_t(id));
    return id;
}

}
