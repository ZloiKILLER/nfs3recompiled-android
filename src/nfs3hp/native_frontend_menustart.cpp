#include "native_frontend_menustart.h"
#include "native_load_saves.h"
#include "crt.h"
#include "native_game.h"
#include "game_settings.h"
#include "screen_shapes.h"
#include "native_frontend.h"
#include "native_ea_formats.h"
#include "native_frontend_menulists.h"
#include "native_controls_input.h"
#include "native_frontend_connect.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_glue.h"
#include "native_frontend_hudelements.h"
#include "native_frontend_hudlayout.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_loop.h"
#include "native_frontend_menuresults.h"
#include "native_frontend_netsession.h"
#include "native_frontend_renderhud.h"
#include "native_frontend_screen.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_appwindow.h"
#include "native_graphics.h"
#include "os_window.h"
#include "port_buttons.h"
#include "port_loop.h"
#include "port_shapes.h"
#include "native_render.h"
#include "menu_records.h"
#include "port.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include "native_arena.h"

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

/* The last of the menus' functions, decompiled:
 *
 *   the HUD editor's element   an element of a race's HUD, dragged about and
 *              resized over the frozen race (the pause screens themselves are
 *              in native_frontend_hudedit.cpp);
 *   the front end's start      0x4730d0, what the game's state machine runs
 *              to enter the menus, the port's first settings in it;
 *   a screen's effects         0x4a4a10, as an effects item's screen opens;
 *   three small ones           at a pause's and a race's end.
 *
 * An element's item is an item of the HUD's widget (HudElementItem below).  It
 * stands in the race's pixels at its x and y and its right and bottom, and in its
 * layout record's 640 by 480 units in its box (boxTop, boxLeft, boxWidth,
 * boxHeight), the four int16 the record keeps.  Drawing an element and judging
 * its place stay with the rest of the editor: 0x45a120, 0x45ab30, 0x459db0
 * and 0x459fe0 are called where they are.
 *
 * Each function a C++ core in frontend::menustart (native_frontend_menustart.h), its
 * locals C++'s.  A core of the menu files is called as C++, the port's and the
 * libraries' as C++ too. */
namespace nfs3hp
{

// The port's own, in nfs3hp_main.cpp.  What 0x45bcb0 measures of what an
// element really draws, and the frame about that (the port's HUD editor change).
void hudEditorDraw(nfs::App* app, nfs::u32 object, bool begin);
void hudEditorFrame(nfs::App* app, nfs::u32 object, bool drawn);
// The phone's settings over a new player's (the port's first settings change):
// whether it laid them.
bool firstSettings(nfs::App* app);

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::Float;
using nfs::u32;

/* ---------------------------------------------------------------------------
 * The HUD editor's element
 * ------------------------------------------------------------------------- */

/* An element: an item of the HUD's widget (menu::kHudItem).  The head's x and y are where it stands
 * in the race's pixels, its box (boxTop, boxLeft, boxWidth, boxHeight) its layout record's rectangle
 * on the 640 by 480 screen; its flags have menu::kHasKeys while the keys hold it. */
#pragma pack(push, 1)
struct HudElementItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int32_t number;          // 0x3c: which element; past kElements, the second player's
    std::uint8_t unknown40[0x20];
    std::int32_t right;           // 0x60: pixels
    std::int32_t bottom;          // 0x64: pixels
    std::uint8_t unknown68[8];
    u32 placeGood;                // 0x70: nonzero: it may stand where it stands; its frame's colour says so
    std::uint8_t unknown74[4];
    u32 grip;                     // 0x78: below
    std::int16_t dragged;         // 0x7c: the mouse holds it
    std::int16_t held;            // 0x7e: the keys hold it
    std::uint8_t tail[0xbc - 0x80];
};
#pragma pack(pop)
static_assert(sizeof(HudElementItem) == menu::kItemSize, "an element is an item");
static_assert(offsetof(HudElementItem, number) == 0x3c && offsetof(HudElementItem, right) == 0x60
                  && offsetof(HudElementItem, bottom) == 0x64 && offsetof(HudElementItem, placeGood) == 0x70
                  && offsetof(HudElementItem, grip) == 0x78 && offsetof(HudElementItem, dragged) == 0x7c
                  && offsetof(HudElementItem, held) == 0x7e,
              "an element's fields");

HudElementItem& elementOf(nfs::App* app, u32 element)
{
    return port::record<HudElementItem>(app, element);
}

constexpr std::int32_t kElements = 23;
constexpr std::int32_t kResizedFirst = 17, kResizedSecond = 22;  // these two elements alone have edges to grip

// What the pointer or the keys have hold of: in the high byte the edges -- 1
// the top, 2 the bottom, 4 the left, 8 the right -- in the low the cursor.
constexpr u32 kGripWhole = 0;
constexpr u32 kGripLeft = 0x409;
constexpr u32 kGripRight = 0x809;
constexpr u32 kGripTop = 0x108;
constexpr u32 kGripBottom = 0x208;
constexpr u32 kGripTopLeft = 0x50a;
constexpr u32 kGripBottomLeft = 0x60b;
constexpr u32 kGripTopRight = 0x90b;
constexpr u32 kGripBottomRight = 0xa0a;

constexpr u32 kPointerX = 0x55e5e4, kPointerY = 0x55e5e8;     // on the 640 by 480 screen
constexpr u32 kModeWidth = 0x7cdac8, kModeHeight = 0x7cdacc;  // the race's mode, in pixels
constexpr u32 kLastGoodPlace = 0x677e08;  // the 8 bytes at kPlacedTop, when last it could stand there
constexpr u32 kRoomTop = 0x677e10;        // what the keys have to move it in, down the screen, in pixels
constexpr u32 kRoomBottom = 0x677e14;

// The game's doubles.
constexpr u32 kCursorPerWide = 0x539c24;  // 1/640
constexpr u32 kCursorPerHigh = 0x539c34;  // 1/480
constexpr double kGripReach = 8.0;  // [0x539c2c]; 8: how near an edge the pointer grips it, in pixels
constexpr u32 kWideUnits = 0x539c3c;      // 640
constexpr u32 kPerWideUnit = 0x539c44;    // 1/640
constexpr u32 kHighUnits = 0x539c4c;      // 480
constexpr u32 kPerHighUnit = 0x539c54;    // 1/480
constexpr u32 kLeastWide = 0x539c5c;      // 16640: over the mode's width, the least it may be wide
constexpr u32 kLeastHigh = 0x539c6c;      // 12480
constexpr u32 kShrinkMargin = 0x539c64;   // -26: what stays of its size in pixels when a stroke takes the rest
constexpr double kRecordWideUnits = 640.0;  // [0x539c74]; 640 and 480, 0x45c9d0's own
constexpr u32 kRecordHighUnits = 0x539c7c;

// The game's functions.
constexpr std::uint32_t kVkShift = 0x10, kVkControl = 0x11;

constexpr std::uint32_t kFrameGood = 0x7fffffff, kFrameBad = 0xffff0000;

constexpr std::uint16_t kKeyEnter = 0x0d, kKeyUp = 0x4800, kKeyLeft = 0x4b00, kKeyRight = 0x4d00, kKeyDown = 0x5000;

constexpr std::int32_t kStrokesAcross = 80;  // a stroke of the keys is this part of the mode's width
constexpr u32 kKeySpent = 2;               // to the menu loop

/* A double of the game's constants, as fmul qword reads it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

std::int32_t sdword(const Arena& arena, u32 address)
{
    return std::int32_t(arena.dword(address));
}

// fild
Float integer(std::int32_t value)
{
    return FloatMath::integer(value);
}

/* What a jump after fcom goes by: jb, below or unordered, and ja, above and
 * ordered. */
bool belowOrUnordered(const Float& a, const Float& b)
{
    return (fp::compare(a, b) & 0x100) != 0;
}

bool above(const Float& a, const Float& b)
{
    return (fp::compare(a, b) & 0x4100) == 0;
}

/* The pointer's place in the race's pixels, off an edge of the element: how
 * near it is, positive.  fabs as the game writes it: a NaN stays, 0 goes -0. */
Float distanceFromEdge(const Arena& arena, u32 pointer, u32 mode, u32 perUnit, std::int32_t edge)
{
    const std::int32_t scaled = std::int32_t(arena.dword(pointer) * arena.dword(mode));
    const Float value = fp::sub(fp::mul(integer(scaled), doubleAt(arena, perUnit)), integer(edge));
    return belowOrUnordered(0.0, value) ? value : -value;
}

}  // namespace

/* 0x45b940: the grip the pointer has on the element under it -- none unless
 * it is one of the two that resize -- kept in the element, and the resize
 * cursor to show.  While it is held the grip stays what it was. */
nfs::u32 frontend::menustart::pickResizeCursor(App* app, u32 element)
{
    Arena arena(app);
    HudElementItem& e = elementOf(app, element);
    if (e.dragged == 0 && e.held == 0)
    {
        e.grip = kGripWhole;
        const std::int32_t number = e.number;
        const std::int32_t own = number >= kElements ? number - kElements : number;
        if (own == kResizedFirst || own == kResizedSecond)
        {
            const Float reach = Float(kGripReach);
            const auto atSide = [&](std::int32_t edge) {
                return belowOrUnordered(distanceFromEdge(arena, kPointerX, kModeWidth, kCursorPerWide, edge), reach);
            };
            const auto atRow = [&](std::int32_t edge) {
                return belowOrUnordered(distanceFromEdge(arena, kPointerY, kModeHeight, kCursorPerHigh, edge), reach);
            };
            const bool left = atSide(e.x);
            const bool right = !left && atSide(e.right);
            const bool top = atRow(e.y);
            const bool bottom = !top && atRow(e.bottom);
            if (left)
                e.grip = top ? kGripTopLeft : bottom ? kGripBottomLeft : kGripLeft;
            else if (right)
                e.grip = top ? kGripTopRight : bottom ? kGripBottomRight : kGripRight;
            else if (top)
                e.grip = kGripTop;
            else if (bottom)
                e.grip = kGripBottom;
        }
    }
    return e.grip & 0xff;
}

/* 0x45bcb0: an element, each frame of the editor: its drag when it is asked
 * for, what the race draws for it, measured by the port, and, on those that
 * have one, the frame about that, red where it may not stand. */
nfs::u32 frontend::menustart::drawElement(App* app, u32 element, u32 dragging)
{
    constexpr std::int32_t kAlsoFramed[] = { 20, 13, 15, 6 };
    if (dragging != 0)
    {
        frontend::appfiles::hudEditorDrag(app, element);
    }
    hudEditorDraw(app, element, true);
    frontend::hudelements::drawElement(app, element);
    hudEditorDraw(app, element, false);
    const std::int32_t own = elementOf(app, element).number % kElements;
    bool framed = frontend::renderhud::kindIsText(app, u32(own)) != 0;
    for (const std::int32_t also : kAlsoFramed)
        framed = framed || own == also;
    if (framed)
    {
        const u32 colour = elementOf(app, element).placeGood != 0 ? kFrameGood : kFrameBad;
        hudEditorFrame(app, element, true);
        graphics::editorFrame(app, element, colour);
        hudEditorFrame(app, element, false);
    }
    return 0;
}

namespace
{

/* One way across the element: what the keys do across the screen and what they
 * do down it are the same code with these. */
struct Axis
{
    std::int16_t HudElementItem::*start;        // x or y
    std::int32_t HudElementItem::*end;          // right or bottom
    std::int16_t HudElementItem::*placedStart;  // boxLeft or boxTop
    std::int16_t HudElementItem::*placedSize;   // boxWidth or boxHeight
    u32 mode;         // kModeWidth or kModeHeight
    u32 units;        // 640 or 480: the record's screen
    u32 perUnit;      // its inverse
    u32 least;        // kLeastWide or kLeastHigh
    u32 pointer;      // kPointerX or kPointerY
    bool across;
};

constexpr Axis kAcross{ &HudElementItem::x,       &HudElementItem::right, &HudElementItem::boxLeft,
                        &HudElementItem::boxWidth, kModeWidth,             kWideUnits,
                        kPerWideUnit,              kLeastWide,             kPointerX,
                        true };
constexpr Axis kDown{ &HudElementItem::y,         &HudElementItem::bottom, &HudElementItem::boxTop,
                      &HudElementItem::boxHeight, kModeHeight,             kHighUnits,
                      kPerHighUnit,               kLeastHigh,              kPointerY,
                      false };

/* A stroke of the keys on an element they hold: by m_step pixels, less where
 * the room or its size says so.  What each leaves in edx is as the game's
 * function leaves it: no caller reads it. */
class ElementStroke
{
public:
    ElementStroke(Arena& arena, u32 element, std::int32_t step)
        : m_guest(arena), m_element(element), m_step(step)
    {
    }

    void moveBack(const Axis& axis)
    {
        if (!mayGoBack(axis))
            return;
        if (axis.across)
            {}
        shortenToRoom(axis);
        moveStart(axis, -m_step);
        placeStart(axis);
        moveEnd(axis, -m_step);
        if (!axis.across)
            {}
        judgeAndPointAtMenu();
    }

    void moveForward(const Axis& axis)
    {
        const std::int32_t limit = highest(axis);
        if (!above(integer(limit), fp::add(sizeInPixels(axis), integer(start(axis)))))
            return;
        const std::int32_t room = std::int32_t(u32(limit) - u32(start(axis)));
        const Float space = fp::sub(integer(room), sizeInPixels(axis));
        if (above(integer(m_step), space))
            m_step = FloatMath(m_guest).truncated(space);
        moveStart(axis, m_step);
        placeStart(axis);
        moveEnd(axis, m_step);
        judgeAndPointAtMenu();
    }

    /* The start edge going back: bigger. */
    void growAtStart(const Axis& axis)
    {
        if (!mayGoBack(axis))
            return;
        shortenToRoom(axis);
        moveStart(axis, -m_step);
        const Float stroke = placeStartByInverse(axis);
        setPlacedSize(axis, FloatMath(m_guest).truncated(fp::add(stroke, placedSize(axis))));
        judgePlace();
        pointerTo(axis, element().*axis.placedStart);
    }

    /* The start edge coming on: smaller, down to the least it may be. */
    void shrinkAtStart(const Axis& axis)
    {
        if (!mayShrink(axis))
            return;
        shortenToSize(axis);
        moveStart(axis, m_step);
        const Float stroke = placeStartByInverse(axis);
        setPlacedSize(axis, FloatMath(m_guest).truncated(fp::sub(placedSize(axis), stroke)));
        judgePlace();
        pointerTo(axis, element().*axis.placedStart);
    }

    /* The end edge going back: smaller. */
    void shrinkAtEnd(const Axis& axis)
    {
        if (!mayShrink(axis))
            return;
        shortenToSize(axis);
        setPlacedSize(axis, FloatMath(m_guest).truncated(fp::sub(placedSize(axis), inUnits(axis, m_step))));
        moveEnd(axis, -m_step);
        judgePlace();
        pointerToEnd(axis);
    }

    /* The end edge going on: bigger, up to a pixel short of the room's end. */
    void growAtEnd(const Axis& axis)
    {
        const std::int32_t limit = highest(axis);
        const std::int32_t end = element().*axis.end;
        if (limit <= end)
            return;
        const std::int32_t room = std::int32_t(u32(limit) - u32(end));
        if (room <= m_step)
            m_step = room - 1;
        setPlacedSize(axis, FloatMath(m_guest).truncated(fp::add(inUnits(axis, m_step), placedSize(axis))));
        moveEnd(axis, m_step);
        judgePlace();
        pointerToEnd(axis);
    }

private:
    HudElementItem& element() const { return elementOf(m_guest.app(), m_element); }
    std::int32_t start(const Axis& axis) const { return element().*axis.start; }
    Float placedSize(const Axis& axis) const { return integer(element().*axis.placedSize); }
    std::int32_t modeSize(const Axis& axis) const { return sdword(m_guest, axis.mode); }
    std::int32_t highest(const Axis& axis) const { return axis.across ? modeSize(axis) : sdword(m_guest, kRoomBottom); }

    /* Pixels to units by a product and a quotient.  placeStartByInverse has
     * the other way the game goes about it: the two round differently. */
    Float inUnits(const Axis& axis, std::int32_t pixels) const
    {
        return fp::div(fp::mul(integer(pixels), doubleAt(m_guest, axis.units)), integer(modeSize(axis)));
    }

    /* The placed size on the mode's screen, in pixels. */
    Float sizeInPixels(const Axis& axis) const
    {
        const u32 scaled = u32(std::int32_t(element().*axis.placedSize)) * u32(modeSize(axis));
        return fp::mul(integer(std::int32_t(scaled)), doubleAt(m_guest, axis.perUnit));
    }

    void setPlacedSize(const Axis& axis, std::int32_t size)
    {
        element().*axis.placedSize = std::int16_t(size);
    }

    void moveStart(const Axis& axis, std::int32_t by)
    {
        element().*axis.start = std::int16_t(std::uint16_t(std::uint16_t(element().*axis.start) + by));
    }

    void moveEnd(const Axis& axis, std::int32_t by)
    {
        element().*axis.end = std::int32_t(u32(element().*axis.end) + u32(by));
    }

    void placeStart(const Axis& axis)
    {
        const std::int32_t place = FloatMath(m_guest).truncated(inUnits(axis, start(axis)));
        element().*axis.placedStart = std::int16_t(place);
    }

    /* The start placed by the mode's inverse; the stroke in units, for the
     * size. */
    Float placeStartByInverse(const Axis& axis)
    {
        const Float units = doubleAt(m_guest, axis.units);
        const Float product = fp::mul(integer(start(axis)), units);
        const Float inverse = fp::div(1.0, integer(modeSize(axis)));
        const std::int32_t place = FloatMath(m_guest).truncated(fp::mul(product, inverse));
        element().*axis.placedStart = std::int16_t(place);
        return fp::mul(fp::mul(units, integer(m_step)), inverse);
    }

    /* Whether the start has anywhere to go: the screen's left, or the top of
     * the room. */
    bool mayGoBack(const Axis& axis)
    {
        if (axis.across)
            return start(axis) > 0;
        return start(axis) > sdword(m_guest, kRoomTop);
    }

    void shortenToRoom(const Axis& axis)
    {
        const std::int32_t room = axis.across ? start(axis) : std::int32_t(u32(start(axis)) - m_guest.dword(kRoomTop));
        if (room < m_step)
            m_step = room;
    }

    bool mayShrink(const Axis& axis) const
    {
        return above(placedSize(axis), fp::div(doubleAt(m_guest, axis.least), integer(modeSize(axis))));
    }

    void shortenToSize(const Axis& axis)
    {
        const Float most = fp::add(sizeInPixels(axis), doubleAt(m_guest, kShrinkMargin));
        if (above(integer(m_step), most))
            m_step = FloatMath(m_guest).truncated(most);
    }

    /* 0x459db0's answer kept, and while it says yes the place remembered. */
    void judgePlace()
    {
        const u32 good = frontend::hudlayout::elementMoved(m_guest.app(), m_element);
        HudElementItem& e = element();
        e.placeGood = good;
        if (good != 0)
        {
            // The box's four int16, as they lie.
            m_guest.setWord(kLastGoodPlace, std::uint16_t(e.boxTop));
            m_guest.setWord(kLastGoodPlace + 2, std::uint16_t(e.boxLeft));
            m_guest.setWord(kLastGoodPlace + 4, std::uint16_t(e.boxWidth));
            m_guest.setWord(kLastGoodPlace + 6, std::uint16_t(e.boxHeight));
        }
    }

    void judgeAndPointAtMenu()
    {
        judgePlace();
        const u32 menu = port::loop::currentMenuOf(m_guest.app());
        port::loop::pointAtSelectedOf(m_guest.app(), menu);
    }

    /* The pointer goes with the edge. */
    void pointerTo(const Axis& axis, std::int32_t place)
    {
        m_guest.setDword(axis.pointer, u32(place));
        frontend::screen::setPointer(m_guest.app(), m_guest.dword(kPointerX),
                                                           m_guest.dword(kPointerY));
    }

    void pointerToEnd(const Axis& axis)
    {
        pointerTo(axis, FloatMath(m_guest).truncated(inUnits(axis, element().*axis.end)));
    }

    Arena& m_guest;
    u32 m_element;
    std::int32_t m_step;
};

/* Shift and an arrow take hold of the whole element, to move it; Ctrl and an
 * arrow, on those that resize, of its edge on that side, the pointer going
 * there. */
void takeHold(Arena& arena, u32 element, std::int32_t own, std::uint16_t key)
{
    const auto down = [&](std::uint32_t virtualKey) {
        return os::window::keyDown(virtualKey);
    };
    HudElementItem& e = elementOf(arena.app(), element);
    const auto hold = [&](u32 grip) {
        e.held = 1;
        e.grip = grip;
        e.flags = std::uint8_t(e.flags | menu::kHasKeys);
    };
    const auto pointerTo = [&](u32 pointer, std::int32_t place) {
        arena.setDword(pointer, u32(place));
        frontend::screen::setPointer(arena.app(), arena.dword(kPointerX),
                                                           arena.dword(kPointerY));
    };
    if (down(kVkShift) && (key == kKeyLeft || key == kKeyRight || key == kKeyUp || key == kKeyDown))
    {
        hold(kGripWhole);
        return;
    }
    if (!down(kVkControl) || (own != kResizedFirst && own != kResizedSecond))
        return;
    const std::int32_t left = e.boxLeft, top = e.boxTop;
    switch (key)
    {
    case kKeyLeft:
        hold(kGripLeft);
        pointerTo(kPointerX, left);
        break;
    case kKeyRight:
        hold(kGripRight);
        pointerTo(kPointerX, left + e.boxWidth);
        break;
    case kKeyUp:
        hold(kGripTop);
        pointerTo(kPointerY, top);
        break;
    case kKeyDown:
        hold(kGripBottom);
        pointerTo(kPointerY, top + e.boxHeight);
        break;
    default:
        break;
    }
}

/* The room the keys have, taken hold of: in split screen a player's half of
 * the screen.  The game's test is > 23, though element 23 is the second
 * player's too. */
void setRoom(Arena& arena, u32 element)
{
    const std::int32_t height = sdword(arena, kModeHeight);
    if (gameSettings(arena).playMode == 1 && elementOf(arena.app(), element).number <= kElements)
    {
        arena.setDword(kRoomTop, 0);
        arena.setDword(kRoomBottom, u32(height / 2));
    }
    else
    {
        arena.setDword(kRoomTop, gameSettings(arena).playMode == 1 ? u32(height / 2 + 1) : 0);
        arena.setDword(kRoomBottom, u32(height));
    }
}

}  // namespace

/* 0x45bd20: an element's keys: taken hold of, then the arrows a stroke at a
 * time, by what the keys have hold of; Enter lets go, puts it back where it
 * last could stand and gives the pointer back. */
nfs::u32 frontend::menustart::elementKey(App* app, u32 element, u32, std::uint16_t key)
{
    Arena arena(app);
    HudElementItem& e = elementOf(app, element);
    const std::int32_t own = e.number % kElements;
    if (e.held == 0)
    {
        takeHold(arena, element, own, key);
        if (e.held == 0)
            return 0;
        setRoom(arena, element);
    }

    const std::int32_t width = sdword(arena, kModeWidth);
    if (key == kKeyEnter)
    {
        e.flags = std::uint8_t(e.flags & ~menu::kHasKeys);
        e.held = 0;
        frontend::appfiles::hudEditorDrop(app, element, kLastGoodPlace);
        connect::setPointer(app, 0);  // the mouse has the pointer again
        const u32 menu = port::loop::currentMenuOf(app);
        port::loop::pointAtSelectedOf(app, menu);
        return kKeySpent;
    }

    ElementStroke stroke(arena, element, width / kStrokesAcross);
    switch (e.grip)
    {
    case kGripWhole:
        if (key == kKeyLeft)
            stroke.moveBack(kAcross);
        else if (key == kKeyRight)
            stroke.moveForward(kAcross);
        else if (key == kKeyUp)
            stroke.moveBack(kDown);
        else if (key == kKeyDown)
            stroke.moveForward(kDown);
        else
            return 0;
        return kKeySpent;
    case kGripLeft:
        if (key == kKeyLeft)
            stroke.growAtStart(kAcross);
        else if (key == kKeyRight)
            stroke.shrinkAtStart(kAcross);
        else
            return 0;
        return kKeySpent;
    case kGripRight:
        if (key == kKeyLeft)
            stroke.shrinkAtEnd(kAcross);
        else if (key == kKeyRight)
        {
            stroke.growAtEnd(kAcross);
        }
        else
            return 0;
        return kKeySpent;
    case kGripTop:
        if (key == kKeyUp)
            stroke.growAtStart(kDown);
        else if (key == kKeyDown)
            stroke.shrinkAtStart(kDown);
        else
            return 0;
        return kKeySpent;
    case kGripBottom:
        if (key == kKeyUp)
            stroke.shrinkAtEnd(kDown);
        else if (key == kKeyDown)
            stroke.growAtEnd(kDown);
        else
            return 0;
        return kKeySpent;
    default:
        return 0;
    }
}

/* 0x45c9d0: where an element stands in pixels, to its layout record's 640
 * by 480 rectangle.  eax stays the element. */
nfs::u32 frontend::menustart::elementToRecord(App* app, u32 element)
{
    Arena arena(app);
    FloatMath x87(arena);
    const Float wide = Float(kRecordWideUnits), high = doubleAt(arena, kRecordHighUnits);
    const Float perWide = fp::div(1.0, integer(sdword(arena, kModeWidth)));
    const Float perHigh = fp::div(1.0, integer(sdword(arena, kModeHeight)));
    HudElementItem& e = elementOf(app, element);
    const std::int32_t left = e.x, top = e.y;
    e.boxLeft = std::int16_t(x87.truncated(fp::mul(fp::mul(integer(left), wide), perWide)));
    e.boxTop = std::int16_t(x87.truncated(fp::mul(fp::mul(integer(top), high), perHigh)));
    const std::int32_t width = std::int32_t(u32(e.right) - u32(left) + 1);
    e.boxWidth = std::int16_t(x87.truncated(fp::mul(perWide, fp::mul(integer(width), wide))));
    const std::int32_t height = std::int32_t(u32(e.bottom) - u32(top) + 1);
    e.boxHeight = std::int16_t(x87.truncated(fp::mul(perHigh, fp::mul(high, integer(height)))));
    return element;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The front end's start
 * ------------------------------------------------------------------------- */

constexpr u32 kFirstTime = 0x55b03c;         // the game has just started: the title, the settings
constexpr u32 kLoadingOff = 0x55e88c;
constexpr u32 kMenuBits1 = 0x55eb2d;         // byte
constexpr std::uint8_t kNoTitleMovie = 0x08;
constexpr u32 kAttractMovie = 0x55e54c;      // the attract movies played
constexpr u32 kConfigMadeAfresh = 0x67900c;  // no settings file: a new player
constexpr u32 kButtonHandler = 0x56446c;
constexpr u32 kOnlyWrittenA = 0x559428, kOnlyWrittenB = 0x55942c;  // nothing reads these by address
constexpr u32 kCarsBytes = 0x50;
constexpr u32 kOpponentsBytes = 0x62;
constexpr u32 kNetworkAsked = 0x7a1fa0;      // a string: not empty, a network game to start at once
constexpr u32 kNetworkWays = 0x7a1ffc;
constexpr u32 kNetworkConnected = 0x7a22e0;
constexpr u32 kConnectionLost = 0x7a22dc;    // int16

// The screens the menu loop goes through first (setup's next): three names ended by a null for
// each of one player, split screen and network (nfs3.exe 0x4721c0).
constexpr u32 kNextScreens[3][3] = {
    { 0x53afb0, 0x53afb8, 0 },
    { 0x53afc0, 0x53afb8, 0 },
    { 0x53afcc, 0x53afb8, 0 },
};
constexpr u32 kNextOfMain = 0, kNextOfSplit = 1, kNextOfNetwork = 2;

constexpr ArenaString kTitleMovie{ 0x53b048, "titleav.mad" };
constexpr ArenaString kSetup{ 0x53afb8, "setup" };

constexpr u32 kNetworkFailed = 10;           // to the state machine

}  // namespace

/* 0x4730d0: the front end's start: the title movie and picture the first
 * time, a new player's settings chosen, the phone's laid over them and saved,
 * the race's choices forgotten, and the menu loop.  What the state machine does
 * next is what it hands back. */
nfs::u32 frontend::menustart::frontEndStart(App* app)
{
    Arena arena(app);

    frontend::raceloading::removeKeptCars(app);
    arena.setDword(kButtonHandler, 1);  // the game's handler of the buttons let go is installed
    gameSettings(arena).raceFlags = 0;
    gameSettings(arena).cheatTrack = 0;
    arena.setDword(kOnlyWrittenA, 0);
    arena.setDword(kOnlyWrittenB, 0);
    menuresults::skipIntroCompare(app);
    if (gameSettings(arena).installIsRemote == 0 && arena.dword(kLoadingOff) == 0 && (arena.byte(kMenuBits1) & kNoTitleMovie) == 0
        && arena.dword(kFirstTime) != 0)
    {
        glue::playMovie(app, kTitleMovie.address);
        glue::resetAttractTimer(app);
        arena.setDword(kAttractMovie, 1);
    }
    menuresults::menusEnter(app);
    if (arena.dword(kFirstTime) != 0 && arena.dword(kLoadingOff) == 0)
    {
        menuresults::titleWait(app);
        if (arena.dword(kConfigMadeAfresh) != 0)
        {
            arena.setDword(kConfigMadeAfresh, 0);
            render::detailSettingsSet(app);
            // Port: the phone's settings over the new player's.  The game takes
            // up the new bindings and saves them, as it does leaving the front end.
            if (firstSettings(app))
            {
                glue::noteDigitalControls(app);
                load::configSaved(app);
            }
        }
    }
    ea::menuKeysFlushed(app);
    gameSettings(arena).replayMode = 0;
    gameSettings(arena).lastTickRaced = 0;
    ea::clearBytes(arena.app(), SETTINGS_ADDRESS(knockout), kCarsBytes);
    ea::clearBytes(arena.app(), SETTINGS_ADDRESS(tournament), kOpponentsBytes);
    menuresults::clearLoadFlag(app);

    const u32* next = nullptr;
    if (arena.dword(kFirstTime) == 0)
    {
        const u32 players = gameSettings(arena).playMode;
        if (players == 0)
            next = kNextScreens[kNextOfMain];
        else if (players == 1)
            next = kNextScreens[kNextOfSplit];
        else
        {
            if (arena.dword(kNetworkConnected) != 0 && arena.word(kConnectionLost) == 0)
                next = kNextScreens[kNextOfNetwork];
            frontend::netsession::lobbyOpen(app);
        }
    }
    else if (arena.length(kNetworkAsked) != 0)
    {
        next = kNextScreens[kNextOfNetwork];
        const u32 started = std::int32_t(arena.dword(kNetworkWays)) > 1
                                  ? frontend::netsession::joinRaceNet(app)
                                  : frontend::netsession::hostRaceNet(app);
        if (started == 0)
        {
            menuresults::menusLeave(app);
            return kNetworkFailed;
        }
    }

    arena.setDword(kFirstTime, 0);
    // port: a load stopped with Escape left it set until the next race, and no settings were saved meanwhile
    arena.setDword(kLoadingOff, 0);
    gameSettings(arena).raceSeed = frontend::appwindow::tickCount(app);
    // port: a size saved before Screen Size had shapes taken as the nearest shape (screen_shapes.h)
    const u32 found = savedScreenModeAtStart(graphics::screenModeFor(app, gameSettings(arena).screenWidth),
                                             gameSettings(arena).screenWidth);
    menulists::chooseModeOfWidth(app, found);
    const u32 answer = u32(port::loop::menuLoopOf(app, kSetup.address, next));
    menuresults::menusLeave(app);
    return answer;
}

namespace
{

/* ---------------------------------------------------------------------------
 * A screen's effects
 * ------------------------------------------------------------------------- */

constexpr u32 kBandColour = 0x7a1b8c;
constexpr u32 kDefaultBandColour = 0xff4060a0;
constexpr u32 kTrackColours = 0x55eae0;      // by track
constexpr u32 kTrackArtNames = 0x559620;     // char*, by track
constexpr u32 kTrackArtFolder = 0x7a31b4;
constexpr u32 kMenuArtFolder = 0x7a2db4;
constexpr u32 kMenuShapeFile = 0x559228;
constexpr u32 kBandClosing = 0x55eb10, kBandBottom = 0x55eb0c;
constexpr u32 kBandTallest = 0x1df;

constexpr ArenaString kLocation{ 0x53cf98, "location" };
constexpr ArenaString kTrackInfo{ 0x53cfa4, "trkinfo" };
constexpr ArenaString kRecords{ 0x53cfac, "records" };
constexpr ArenaString kCar1{ 0x53cfb4, "car1" };
constexpr ArenaString kCar2{ 0x53cfbc, "car2" };
constexpr ArenaString kNoName{ 0x53cfc4, "" };
constexpr ArenaString kTrackArtFormat{ 0x53cfc8, "%s%s.qfs" };
constexpr ArenaString kBackShape{ 0x53cfd4, "back" };
constexpr ArenaString kArtFormat{ 0x53cf18, "%s%s" };

}  // namespace

/* 0x4a4a10: an effects item (an image, menu::ImageItem: its shape's name in
 * `image`, its own file of art in `file`, its texture in `shape`) as its screen
 * opens.  The band behind the lists
 * takes its colour -- by the track on the track's screens, by the car on the
 * car screens -- and, unless told not to, the item its shape's texture: on
 * trkinfo the track's own picture, otherwise its shape, from its own art or the
 * screen's.  The band starts tall, once.  The answer is the last call's. */
nfs::u32 frontend::menustart::startScreenEffects(App* app, u32 item, u32 keepArt)
{
    Arena arena(app);
    const u32 name = loop::currentMenuName(app);
    u32 answer = name;
    const u32 shown = name != 0 ? name : kNoName.address;
    arena.setDword(kBandColour, kDefaultBandColour);
    const auto is = [&](const ArenaString& screen) {
        answer = crt::strcmp(arena.app(), shown, screen.address);
        return answer == 0;
    };
    const auto bandByCar = [&](u32 player) {
        answer = frontend::appfiles::carBadgeColour(app);
        arena.setDword(kBandColour, answer);
    };
    if (name != 0)
    {
        if (is(kLocation) || is(kTrackInfo) || is(kRecords))
            arena.setDword(kBandColour, arena.dword(kTrackColours + 4 * gameSettings(arena).track));
        if (is(kCar1))
            bandByCar(1);
        if (is(kCar2))
            bandByCar(2);
    }
    if (keepArt == 0)
    {
        // The art's path, a host string, its shapes loaded (0x44ac90).
        const auto artLoaded = [&](u32 format, const arena::Words& words) {
            const std::string path = crt::host::format(app, format, words);
            return u32(port::buttons::host::shapesLoaded(app, path.c_str()));
        };
        menu::ImageItem& effects = port::record<menu::ImageItem>(app, item);
        const u32 file = effects.file;
        const u32 shapeName = effects.image;
        u32 shape = 0;
        if (is(kTrackInfo))
        {
            const u32 trackArt = arena.dword(kTrackArtNames + 4 * gameSettings(arena).track);
            const u32 art = artLoaded(kTrackArtFormat.address, arena::Words{kTrackArtFolder, trackArt});
            shape = answer = frontend::ealibrary::shapeFileFind(app, art, kBackShape.address);
        }
        else if (file != 0)
        {
            answer = artLoaded(kArtFormat.address, arena::Words{kMenuArtFolder, file});
            if (shapeName != 0)
                shape = answer = frontend::ealibrary::shapeFileFind(app, answer, shapeName);
        }
        else if (shapeName != 0)
            shape = answer = ea::shapeLocated(app, arena.dword(kMenuShapeFile), shapeName);
        else
            answer = 0;
        if (shape != 0)
        {
            answer = u32(port::shapes::host::artTextures(app, shape, 0));
            effects.shape = std::int16_t(answer);
        }
    }
    if (arena.dword(kBandClosing) == 0)
    {
        arena.setDword(kBandBottom, kBandTallest);
        arena.setDword(kBandClosing, 1);
        answer = 1;
    }
    return answer;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The small ones
 * ------------------------------------------------------------------------- */

constexpr u32 kLabelsOn = 0x55fe3c;
constexpr u32 kRaceMouseButtons = 0x7a3d00, kRaceMouseX = 0x7a3cf8, kRaceMouseY = 0x7a3cfc;

}  // namespace

/* 0x478000: one of the things a race's end calls (native_graphics.cpp's
 * kRaceEnds), empty. */
void frontend::menustart::raceEndEmpty(App*)
{
}

/* 0x4bc530: the race's mouse read afresh as a pause ends, what it did in the
 * menus forgotten. */
nfs::u32 frontend::menustart::resetRaceMouse(App* app)
{
    Arena arena(app);
    arena.setDword(kLabelsOn, 0);
    return controls::mouseRead(app, kRaceMouseButtons, kRaceMouseX, kRaceMouseY, 0);
}

/* 0x4bc660: a race's view pass, pausing again: the pause menu (0x44ba30). */
nfs::u32 frontend::menustart::pauseMenuAgain(App* app)
{
    return menulists::racePauseMenuAgain(app);
}

}
