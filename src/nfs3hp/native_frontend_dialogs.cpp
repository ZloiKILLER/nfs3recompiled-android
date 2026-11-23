#include "native_frontend_dialogs.h"
#include "menu_handlers.h"
#include "crt.h"
#include "game_settings.h"
#include "native_frontend.h"
#include "native_frontend_fx.h"
#include "native_frontend_screen.h"
#include "native_frontend_text.h"
#include "port_text.h"
#include <algorithm>
#include <iterator>

/* What the dialogs (port::dialogs, src/nfs3hp/port_dialogs.cpp) leave to the
 * menus' code: native whole, a question, a message and a line to
 * type in as the main menu opens them, their layout -- the box round the
 * lines, the one round the buttons, the buttons placed -- and the pointer put
 * on a button.
 *
 * One dialog is up at a time (kShown), of a kind (kKind), with its lines of
 * text, its buttons and the button highlighted (kFocus).  The layout is worked
 * out as the dialog opens, in floats on the 640x480 screen: a box round the
 * lines, one round the buttons, put together and centred (kRect: top, left,
 * bottom, right), the buttons placed below the lines in a row or one above the
 * other (kButtonBoxes).  The arithmetic is the x87's (fe::Arith): in a race's
 * pause screens it rounds to a float's precision, and the dialog lands where
 * the game puts it.
 *
 * Each function is C++ (native_frontend_dialogs.h): its locals C++ (the boxes the layout is
 * worked out in, host Rects), what it calls called as C++ -- the port's text (the font, a width, a
 * line of the language's), 0x443860, the pointer. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fx::Arith;
using nfs::Float;

// The dialog up.
constexpr nfs::u32 kShown = 0x558b10;            // byte
constexpr nfs::u32 kKind = 0x558b14;
constexpr std::uint32_t kQuestion = 1;              // 0x4446d0
constexpr std::uint32_t kMessage = 2;               // 0x444a80
constexpr std::uint32_t kEdit = 3;                  // 0x444c20
constexpr nfs::u32 kCallback = 0x558b18;          // (answer, &keep up)
constexpr nfs::u32 kLineCount = 0x558b1c;
constexpr nfs::u32 kLines = 0x558b20;             // char*[kLineCount]
constexpr nfs::u32 kButtonCount = 0x558b30;
constexpr nfs::u32 kButtons = 0x558b34;           // char*[kButtonCount]
constexpr nfs::u32 kButtonHelp = 0x558b38;        // char*[kButtonCount], or 0
constexpr nfs::u32 kFocus = 0x558b3c;             // the button highlighted, -1 for none
constexpr nfs::u32 kButtonsX = 0x558b40;          // a row's left, a column's middle
constexpr std::int32_t kMaxButtons = 10;
// A message's.
constexpr nfs::u32 kMessageOpened = 0x558b44;     // the tick it came up at
constexpr nfs::u32 kMessageTime = 0x558b48;       // the ticks it stays up, 0 for as long as it takes
constexpr nfs::u32 kMessageKeys = 0x558b4c;       // byte: the keys answer it
constexpr nfs::u32 kMessageLine = 0x661090;       // 0x444be0's one line
constexpr std::uint32_t kMessageTicks = 0x226;
// The line typed in.
constexpr nfs::u32 kReplaceOnKey = 0x558b2c;      // the first character typed replaces the text given
constexpr nfs::u32 kEditLength = 0x558b50;
constexpr nfs::u32 kEditMax = 0x558b54;           // the most characters
constexpr nfs::u32 kEditText = 0x558b58;
constexpr std::uint32_t kEditSize = 0x100;
constexpr nfs::u32 kEditSource = 0x558c58;        // the text it started from
constexpr nfs::u32 kEditMode = 0x558c5c;          // what may be typed (0x443810), below 4
constexpr nfs::u32 kEditWidth = 0x661070;         // the field's, in pixels
// A list's.
constexpr nfs::u32 kListCount = 0x558c64;         // byte

// Where it is drawn: the box (floats), the buttons' and the entries' boxes
// (8 bytes each, int16), and how far it has faded in.
constexpr nfs::u32 kRect = 0x661050;
constexpr nfs::u32 kTop = 0x0;
constexpr nfs::u32 kLeft = 0x4;
constexpr nfs::u32 kBottom = 0x8;
constexpr nfs::u32 kRight = 0xc;
constexpr nfs::u32 kButtonBoxes = 0x661000;
constexpr nfs::u32 kBoxY = 0;
constexpr nfs::u32 kBoxX = 2;
constexpr nfs::u32 kBoxWidth = 4;
constexpr nfs::u32 kBoxHeight = 6;
constexpr nfs::u32 kBoxSize = 8;
constexpr nfs::u32 kFade = 0x661064;              // 0 to 255

// Its art: the front end's shapes, by name (0x4d5db0), and in a race's
// pause screens parts of their art, a texture.

// The help box over a dialog (0x445ac0), for a button or an entry.
constexpr nfs::u32 kHelpText = 0x558b0c;

// The menus'.
constexpr nfs::u32 kInRace = 0x559234;            // the menus are a race's pause screens
constexpr nfs::u32 kMouseX = 0x55e5e4;
constexpr nfs::u32 kMouseY = 0x55e5e8;
constexpr nfs::u32 kTicks = 0x79c1a4;             // the game's clock
constexpr nfs::u32 kDisplayFlags = 0x7a3a58;      // byte
constexpr std::uint8_t kNoTranslucency = 0x02;      // no fades
// The depth range 2D is drawn in.

// Text.
constexpr std::uint32_t kFont = 0x12;

// Keys, as 0x451960 gives them, and the answers they make.

// Sounds, 0x4181d0(sound, volume).

// The game's.
constexpr nfs::u32 kMinus15 = 0x538ae8;           // float -15
constexpr nfs::u32 kMinus30 = 0x538aec;           // float -30

const fe::ArenaString kWidest{ 0x538b2c, "W" };
const fe::ArenaString kCursor{ 0x538b04, "_" };
const fe::ArenaString kPopu{ 0x538b84, "popu" };
const fe::ArenaString kBpop{ 0x538b8c, "bpop" };
const fe::ArenaString kYpop{ 0x538b94, "ypop" };
const fe::ArenaString kGlit{ 0x538b9c, "glit" };
const fe::ArenaString kRlit{ 0x538ba4, "rlit" };
const fe::ArenaString kYel1{ 0x538bac, "yel1" };

std::int32_t sdword(const Arena& arena, nfs::u32 address)
{
    return std::int32_t(arena.dword(address));
}

bool inRace(const Arena& arena)
{
    return arena.dword(kInRace) != 0;
}

std::int32_t textWidth(Arena& arena, nfs::u32 text)
{
    return fe::textWidth(arena, text, kFont);
}

void setFont(Arena& arena)
{
    port::text::selectFontOf(arena.app(), kFont);
}

/* A text's width in the dialogs' font (the text at `text`, not 0). */
nfs::u32 widthOf(nfs::App* app, nfs::u32 text)
{
    const int32_t width = port::text::host::menuTextWidth(app, &app->getMemory<char>(text), kFont);
    return nfs::u32(width);
}

/* A button's box or a list entry's. */
struct Box
{
    std::int32_t y, x, width, height;
};

nfs::u32 boxAt(nfs::u32 boxes, std::int32_t index)
{
    return boxes + nfs::u32(index) * kBoxSize;
}

Box box(const Arena& arena, nfs::u32 boxes, std::int32_t index)
{
    const nfs::u32 at = boxAt(boxes, index);
    return { std::int16_t(arena.word(at + kBoxY)), std::int16_t(arena.word(at + kBoxX)),
             std::int16_t(arena.word(at + kBoxWidth)), std::int16_t(arena.word(at + kBoxHeight)) };
}

/* ---------------------------------------------------------------------------
 * The layout
 * ------------------------------------------------------------------------- */

/* A box of the layout stored to the floats at `at` of the game's memory: top, left, bottom, right. */
void rectStored(nfs::App* app, nfs::u32 at, const frontend::dialogs::Rect& rect)
{
    app->getMemory<float>(at + kTop) = rect.top;
    app->getMemory<float>(at + kLeft) = rect.left;
    app->getMemory<float>(at + kBottom) = rect.bottom;
    app->getMemory<float>(at + kRight) = rect.right;
}

/* The dialog's box, kRect, round its middle. */
void setDialogRect(Arena& arena, Arith& x87, const Float& middleX, const Float& middleY, const Float& halfWidth,
                   const Float& halfHeight)
{
    arena.setFloat(kRect + kTop, float(x87.sub(middleY, halfHeight)));
    arena.setFloat(kRect + kLeft, float(x87.sub(middleX, halfWidth)));
    arena.setFloat(kRect + kRight, float(x87.add(halfWidth, middleX)));
    arena.setFloat(kRect + kBottom, float(x87.add(halfHeight, middleY)));
}

/* The button highlighted first: the first for a negative one, the last
 * for one past them. */
void setFirstFocus(Arena& arena, std::int32_t focus, std::int32_t buttonCount)
{
    if (focus < 0)
        focus = 0;
    else if (buttonCount - 1 < focus)
        focus = buttonCount - 1;
    arena.setDword(kFocus, nfs::u32(focus));
}

/* ---------------------------------------------------------------------------
 * Drawing
 * ------------------------------------------------------------------------- */

/* ---------------------------------------------------------------------------
 * The pointer
 * ------------------------------------------------------------------------- */

/* 0x444570, 0x445160: the pointer moved onto the bottom right of a
 * button's or an entry's box. */
nfs::u32 pointAt(Arena& arena, nfs::u32 boxes, std::int32_t count, std::int32_t index)
{
    if (index < 0 || index >= count)
        return nfs::u32(index);
    const Box b = box(arena, boxes, index);
    arena.setDword(kMouseX, nfs::u32(b.x + b.width - 2));
    arena.setDword(kMouseY, nfs::u32(b.y + b.height - 2));
    const nfs::u32 r = frontend::screen::setPointer(arena.app(), arena.dword(kMouseX), arena.dword(kMouseY));
    return r;
}

/* ---------------------------------------------------------------------------
 * The dialog up, whatever its kind
 * ------------------------------------------------------------------------- */


}

/* ---------------------------------------------------------------------------
 * The state
 * ------------------------------------------------------------------------- */

/* 0x4446c0: the button highlighted. */
nfs::u32 frontend::dialogs::focusedButton(App* app)
{
    Arena arena(app);
    return arena.dword(kFocus);
}

/* 0x444c10: the line typed in. */
nfs::u32 frontend::dialogs::editText(App*)
{
    return kEditText;
}

/* 0x445f00: the dialog shown at once, faded in. */
nfs::u32 frontend::dialogs::fadedIn(App* app)
{
    Arena arena(app);
    arena.setDword(kFade, 255);
    return 0;
}

/* ---------------------------------------------------------------------------
 * The layout
 * ------------------------------------------------------------------------- */

/* 0x443a90: the box round `count` lines of text, centred on the screen, in
 * floats into `rect`: as wide as the widest line with a margin (190 pixels at
 * least, but in a race), 30 pixels a line and a margin, 45 more for a row of
 * buttons below and 45 for a field to type in.  The dialog starts to fade
 * in. */
nfs::u32 frontend::dialogs::host::linesBox(App* app, u32 count, u32 lines, u32 rowBelow,
                                             u32 fieldBelow, Rect& rect)
{
    Arena arena(app);
    setFont(arena);
    std::int32_t width = 0;
    for (std::int32_t i = 0; i < std::int32_t(count); ++i)
        width = std::max(width, textWidth(arena, arena.dword(lines + 4 * nfs::u32(i))));
    Arith x87(arena);
    if (inRace(arena))
        width = x87.truncated(x87.add(Arith::integer(width), Float(63.5)));
    else
        width += 51;
    width += 30;
    std::int32_t height = 30 * std::int32_t(count) + 30;
    if (rowBelow != 0)
        height += 45;
    if (fieldBelow != 0)
        height += 45;
    if (width >= 640)
        width = 639;
    if (height >= 480)
        height = 479;
    if (!inRace(arena) && width < 190)
        width = 190;
    const std::int32_t x = 320 - width / 2, y = 240 - height / 2;
    rect.top = float(Arith::integer(y));
    rect.left = float(Arith::integer(x));
    rect.right = float(Arith::integer(x + width));
    rect.bottom = float(Arith::integer(y + height));
    arena.setDword(kFade, 0);
    if ((arena.byte(kDisplayFlags) & kNoTranslucency) != 0)
        fadedIn(app);
    return (nfs::u32(y + height) & ~0xff00u) | (nfs::u32(arena.byte(kDisplayFlags)) << 8);
}

/* The same into the floats at `rect` of the game's memory. */
nfs::u32 frontend::dialogs::linesBox(App* app, u32 count, u32 lines, u32 rowBelow,
                                       u32 fieldBelow, u32 rect)
{
    Rect box{};
    const nfs::u32 result = host::linesBox(app, count, lines, rowBelow, fieldBelow, box);
    rectStored(app, rect, box);
    return result;
}

/* 0x443c00: the box round a row of buttons, centred on the screen, in
 * floats into `rect`: the buttons' texts 15 pixels apart and 60 high, 190
 * pixels wide at least but in a race.  The dialog starts to fade in. */
nfs::u32 frontend::dialogs::host::buttonRowBox(App* app, u32 count, u32 buttons, Rect& rect)
{
    Arena arena(app);
    setFont(arena);
    std::int32_t width = 15;
    for (std::int32_t i = 0; i < std::int32_t(count); ++i)
    {
        const nfs::u32 text = arena.dword(buttons + 4 * nfs::u32(i));
        if (text != 0)
            width += textWidth(arena, text) + 15;
    }
    const std::int32_t height = 60;
    if (width >= 640)
        width = 639;
    if (!inRace(arena) && width < 190)
        width = 190;
    const std::int32_t x = 320 - width / 2, y = 240 - height / 2;
    rect.left = float(Arith::integer(x));
    rect.right = float(Arith::integer(x + width));
    rect.top = float(Arith::integer(y));
    rect.bottom = float(Arith::integer(y + height));
    arena.setDword(kFade, (arena.byte(kDisplayFlags) & kNoTranslucency) != 0 ? 255 : 0);
    // Its result: the box's bottom with the display's flags in its second byte.
    return (nfs::u32(y + height) & ~0xff00u) | (nfs::u32(arena.byte(kDisplayFlags)) << 8);
}

/* 0x443d20: the buttons' boxes (kButtonBoxes) in the dialog's box at
 * `rect`: in a column, up from its bottom 30 pixels a button, centred on
 * kButtonsX and then lined up on the leftmost; or in a row 45 pixels above
 * its bottom, spread evenly across it from kButtonsX.  Ten buttons or more
 * get no boxes.
 *
 * Written as its code is: the truncations by __CHP (crt::chop), the text width and the
 * font the port's; what its code keeps on the x87's stack and in its frame in
 * locals.  Its result is not read, so there is none. */
void frontend::dialogs::placeButtons(App* app, u32 count, u32 texts, u32 column, u32 rect)
{
    using nfs::s32;
    auto at = [](nfs::App* app, u32 address) { return app->getMemory<u32>(address); };
    auto chop = [&](Float value) {
        // __CHP keeps every register: nothing to keep here.
        return crt::chop(app, double(value));
    };
    auto setWord = [&](u32 address, u32 value) { app->getMemory<nfs::u16>(address) = nfs::u16(value); };
    auto high = [&](u32 address) { return u32(s32(at(app, address)) >> 16); };  // mov, sar 0x10
    auto loadFloat = [&](u32 address) { return Float(app->getMemory<float>(address)); };
    auto fistp = [&](u32& cell, double value) { cell = u32(fp::toInteger<s32>(value)); };
    auto half = [](u32 value) { return u32((s32(value) - (s32(value) >> 31)) >> 1); };  // cdq, sub, sar 1

    // The code's locals: the next box's top, a row's spacing, kButtonsX, a box's left (each written before it is read).
    u32 top = 0, spacing = 0, left = 0;
    port::text::selectFontOf(app, kFont);
    const u32 buttonsX = at(app, kButtonsX);
    if (column != 0)
    {
        // A column, up from the box's bottom.
        Float bottom = loadFloat(rect + kBottom);
        s32 leftmost = 0x280;
        bottom = fp::add(bottom, loadFloat(kMinus15));
        fistp(top, chop(bottom));
        for (u32 index = count - 1; s32(index) >= 0; --index)
        {
            if (s32(count) >= kMaxButtons)
                continue;
            const u32 text = at(app, index * 4 + texts);
            if (text == 0)
                continue;
            top -= 0x1e;
            const u32 width = widthOf(app, text) + 5;
            setWord(index * 8 + kButtonBoxes + kBoxX, buttonsX - half(width) + 8);
            const u32 boxLeft = high(index * 8 + kButtonBoxes);
            if (s32(boxLeft) < leftmost)
                leftmost = s32(boxLeft);
            setWord(index * 8 + kButtonBoxes + kBoxWidth, width);
            setWord(index * 8 + kButtonBoxes + kBoxHeight, at(app, kInRace) != 0 ? 0x1e : 0x11);
            setWord(index * 8 + kButtonBoxes + kBoxY, top);
        }
        // Lined up on the leftmost.
        for (u32 index = count - 1; s32(index) >= 0; --index)
        {
            if (s32(count) >= kMaxButtons)
                continue;
            if (at(app, index * 4 + texts) != 0)
                setWord(index * 8 + kButtonBoxes + kBoxX, u32(leftmost));
        }
    }
    else
    {
        // A row, spread evenly across the box.
        fistp(left, chop(fp::sub(loadFloat(rect + kRight), loadFloat(rect + kLeft))));
        Float bottom = loadFloat(rect + kBottom);
        spacing = u32(s32(left) / s32(count + 1));  // idiv
        bottom = fp::add(bottom, loadFloat(kMinus15));
        bottom = fp::add(bottom, loadFloat(kMinus30));
        fistp(top, chop(bottom));
        for (u32 index = 0; s32(index) < s32(count); ++index)
        {
            if (s32(count) >= kMaxButtons)
                continue;
            const u32 text = at(app, index * 4 + texts);
            if (text == 0)
                continue;
            setWord(index * 8 + kButtonBoxes + kBoxWidth, widthOf(app, text));
            fistp(left, chop(loadFloat(rect + kLeft)));
            left = left + spacing;
            left = left + spacing * index;  // imul: its low 32 bits
            const u32 boxHalf = half(high(index * 8 + kButtonBoxes + kBoxX));
            setWord(index * 8 + kButtonBoxes + kBoxHeight, 0x1e);
            setWord(index * 8 + kButtonBoxes + kBoxX, left - boxHalf + 8);
            setWord(index * 8 + kButtonBoxes + kBoxY, top);
        }
        if (gameSettings(app).language == 3 && count == 2)
        {
            // Two buttons five pixels further apart each.
            setWord(kButtonBoxes + kBoxSize + kBoxX, app->getMemory<nfs::u16>(kButtonBoxes + kBoxSize + kBoxX) + 5u);
            setWord(kButtonBoxes + kBoxX, app->getMemory<nfs::u16>(kButtonBoxes + kBoxX) - 5u);
        }
    }
}

/* ---------------------------------------------------------------------------
 * The pointer
 * ------------------------------------------------------------------------- */

/* 0x444570: the pointer on a button. */
nfs::u32 frontend::dialogs::pointAtButton(App* app, u32 index)
{
    Arena arena(app);
    return pointAt(arena, kButtonBoxes, sdword(arena, kButtonCount), std::int32_t(index));
}

/* ---------------------------------------------------------------------------
 * A question
 * ------------------------------------------------------------------------- */

/* 0x4446d0: a question opened: its lines over its buttons, the buttons in
 * a row or, with `column`, one above the other; the box round both, the
 * pointer on the button highlighted.  Nothing without lines or buttons, or
 * with ten buttons or more. */
nfs::u32 frontend::dialogs::openQuestion(App* app, u32 lineCount, u32 lines, u32 buttonCount,
                                           u32 buttons, u32 buttonHelp, u32 focus, u32 column,
                                           u32 callback)
{
    Arena arena(app);
    arena.setDword(kHelpText, 0);
    arena.setDword(kButtonHelp, 0);
    if (lineCount == 0 || lines == 0 || buttonCount == 0 || buttons == 0 || std::int32_t(buttonCount) >= kMaxButtons)
        return lineCount;  // a refused open gives the count back
    arena.setDword(kLineCount, lineCount);
    arena.setDword(kLines, lines);
    arena.setDword(kKind, kQuestion);
    arena.setDword(kButtonCount, buttonCount);
    arena.setByte(kShown, 1);
    arena.setDword(kButtons, buttons);
    arena.setDword(kButtonHelp, buttonHelp);
    setFirstFocus(arena, std::int32_t(focus), std::int32_t(buttonCount));

    // The two boxes ([ebp - 0x38], [ebp - 0x48] in the code).
    Rect linesRect{}, buttonsRect{};
    if (column != 0)
    {
        host::linesBox(app, arena.dword(kLineCount), arena.dword(kLines), 0, 0, linesRect);
        host::linesBox(app, arena.dword(kButtonCount), arena.dword(kButtons), 0, 0, buttonsRect);
    }
    else
    {
        host::linesBox(app, arena.dword(kLineCount), arena.dword(kLines), 1, 0, linesRect);
        host::buttonRowBox(app, arena.dword(kButtonCount), arena.dword(kButtons), buttonsRect);
    }

    // The two boxes put together round the lines' middle, as wide as the wider.
    Arith x87(arena);
    const Float linesWidth = x87.sub(Float(linesRect.right), Float(linesRect.left));
    const Float linesHeight = x87.sub(Float(linesRect.bottom), Float(linesRect.top));
    const float linesWidthF = float(linesWidth), linesHeightF = float(linesHeight);
    const Float halfLinesWidth = x87.mul(linesWidth, Float(0.5));
    const Float halfLinesHeight = x87.mul(Float(0.5), linesHeight);
    const float buttonsWidthF = float(x87.sub(Float(buttonsRect.right), Float(buttonsRect.left)));
    const float buttonsHeightF = float(x87.sub(Float(buttonsRect.bottom), Float(buttonsRect.top)));
    const float middleXF = float(x87.add(Float(linesRect.left), halfLinesWidth));
    const float middleYF = float(x87.add(Float(linesRect.top), halfLinesHeight));
    float width, height;
    if (column != 0)
    {
        height = float(x87.add(x87.add(Float(linesHeightF), Float(buttonsHeightF)), Float(-15.0)));
        width = x87.above(Float(buttonsWidthF), Float(linesWidthF)) ? buttonsWidthF : linesWidthF;
        arena.setDword(kButtonsX, nfs::u32(x87.truncated(Float(middleXF))));
    }
    else
    {
        const Float halfRow = x87.mul(x87.add(Float(buttonsWidthF), Float(-30.0)), Float(0.5));
        arena.setDword(kButtonsX, nfs::u32(x87.truncated(x87.sub(Float(middleXF), halfRow))));
        width = x87.above(Float(buttonsWidthF), Float(linesWidthF)) ? buttonsWidthF : linesWidthF;
        height = linesHeightF;
    }
    setDialogRect(arena, x87, Float(middleXF), Float(middleYF), x87.mul(Float(0.5), Float(width)),
                  x87.mul(Float(height), Float(0.5)));

    placeButtons(app, arena.dword(kButtonCount), arena.dword(kButtons), column, kRect);
    pointAtButton(app, arena.dword(kFocus));
    arena.setDword(kCallback, callback);  // an ID (menu_handlers.h)
    return 0;
}

/* ---------------------------------------------------------------------------
 * A message
 * ------------------------------------------------------------------------- */

/* 0x444a80: a message opened: lines and no buttons, up for `time` ticks (a
 * negative time as long; 0 until a key answers it, whatever `keys` says). */
nfs::u32 frontend::dialogs::openMessage(App* app, u32 lineCount, u32 lines, u32 time, u32 keys,
                                          u32 callback)
{
    Arena arena(app);
    arena.setDword(kHelpText, 0);
    arena.setDword(kButtonHelp, 0);
    if (lineCount == 0 || lines == 0)
        return lineCount;  // a refused open gives the count back
    arena.setDword(kLineCount, lineCount);
    arena.setDword(kKind, kMessage);
    arena.setDword(kLines, lines);
    arena.setByte(kShown, 1);
    arena.setDword(kMessageOpened, arena.dword(kTicks));
    if (std::int32_t(time) <= 0)
        time = 0 - time;
    arena.setDword(kMessageTime, time);
    arena.setByte(kMessageKeys, std::int32_t(time) > 0 ? std::uint8_t(keys) : 1);
    const nfs::u32 result = linesBox(app, arena.dword(kLineCount), arena.dword(kLines), 0, 0, kRect);
    arena.setDword(kCallback, callback);  // an ID (menu_handlers.h)
    return result;
}

/* 0x444be0: a message of one line of the language's text, up for 550
 * ticks or until a key answers it. */
nfs::u32 frontend::dialogs::messageById(App* app, u32 id)
{
    Arena arena(app);
    const int32_t line = port::text::host::lineText(app, std::int32_t(id), 0);
    arena.setDword(kMessageLine, u32(line));
    return openMessage(app, 1, kMessageLine, kMessageTicks, 1, 0);
}

/* ---------------------------------------------------------------------------
 * A line to type in
 * ------------------------------------------------------------------------- */

/* 0x444c20: a dialog opened to type a line in: its lines over the field,
 * a row of buttons below.  The text starts as `source` when it is one the
 * mode allows (0x443860), and the first character typed replaces it.
 * The field is wide enough for `maxLength` of the widest character, 240
 * pixels at most; the box widens for it.  Nothing without lines or buttons,
 * with ten buttons or more, or when the mode the last such dialog was opened
 * with is past 3 (the mode is checked before the new one is kept). */
nfs::u32 frontend::dialogs::openEdit(App* app, u32 lineCount, u32 lines, u32 buttonCount,
                                       u32 buttons, u32 focus, u32 source, u32 maxLength, u32 mode,
                                       u32 callback)
{
    Arena arena(app);
    arena.setDword(kHelpText, 0);
    arena.setDword(kButtonHelp, 0);
    if (lineCount == 0 || lines == 0 || sdword(arena, kEditMode) >= 4 || buttonCount == 0 || buttons == 0
        || std::int32_t(buttonCount) >= kMaxButtons)
        return lineCount;  // a refused open gives the count back
    arena.setDword(kLineCount, lineCount);
    arena.setDword(kLines, lines);
    arena.setDword(kButtonCount, buttonCount);
    arena.setDword(kButtons, buttons);
    arena.setDword(kKind, kEdit);
    arena.setByte(kShown, 1);
    arena.setDword(kReplaceOnKey, 1);
    setFirstFocus(arena, std::int32_t(focus), std::int32_t(buttonCount));

    // The two boxes ([ebp - 0x4c], [ebp - 0x5c] in the code).
    Rect linesRect{}, buttonsRect{};
    host::linesBox(app, arena.dword(kLineCount), arena.dword(kLines), 1, 1, linesRect);
    host::buttonRowBox(app, arena.dword(kButtonCount), arena.dword(kButtons), buttonsRect);

    Arith x87(arena);
    const Float linesWidth = x87.sub(Float(linesRect.right), Float(linesRect.left));
    const float linesWidthF = float(linesWidth);
    const Float halfLinesWidth = x87.mul(linesWidth, Float(0.5));
    const Float linesHeight = x87.sub(Float(linesRect.bottom), Float(linesRect.top));
    const Float buttonsWidth = x87.sub(Float(buttonsRect.right), Float(buttonsRect.left));
    const float linesHeightF = float(linesHeight);
    const Float halfLinesHeight = x87.mul(linesHeight, Float(0.5));
    const float buttonsWidthF = float(buttonsWidth);
    const Float halfRow = x87.mul(Float(0.5), x87.add(buttonsWidth, Float(-30.0)));
    const float middleXF = float(x87.add(Float(linesRect.left), halfLinesWidth));
    const float middleYF = float(x87.add(Float(linesRect.top), halfLinesHeight));
    arena.setDword(kButtonsX, nfs::u32(x87.truncated(x87.sub(Float(middleXF), halfRow))));
    const float width = x87.above(Float(buttonsWidthF), Float(linesWidthF)) ? buttonsWidthF : linesWidthF;
    setDialogRect(arena, x87, Float(middleXF), Float(middleYF), x87.mul(Float(0.5), Float(width)),
                  x87.mul(Float(linesHeightF), Float(0.5)));

    crt::memset(app, kEditText, 0, kEditSize);
    arena.setDword(kEditSource, source);
    arena.setDword(kEditMode, mode);
    arena.setDword(kEditMax, maxLength != 0 && maxLength < kEditSize ? maxLength : kEditSize - 1);
    const nfs::u32 allowed = frontend::text::lineAllowed(app, arena.dword(kEditSource), arena.dword(kEditMode));
    if ((allowed & 0xff) != 0)
    {
        crt::strncpy(app, kEditText, arena.dword(kEditSource), arena.dword(kEditMax));
        arena.setDword(kEditLength, arena.length(kEditText));
    }
    else
        arena.setDword(kEditLength, 0);

    // The field: the most characters, the widest of them, and the cursor.
    setFont(arena);
    const float textWidthF = float(x87.mul(Arith::integer(textWidth(arena, kWidest.address)),
                                           Arith::integer(sdword(arena, kEditMax))));
    const Float room = x87.add(x87.add(Arith::integer(textWidth(arena, kCursor.address)), Float(textWidthF)), Float(5.0));
    const Float field = x87.above(room, Float(240.0)) ? Float(240.0) : Float(float(room));
    arena.setDword(kEditWidth, nfs::u32(x87.truncated(field)));
    const Float withMargin = x87.add(field, Float(30.0));
    if (x87.above(withMargin, Float(width)))
    {
        // Wider than the lines and the buttons: the box widened round it,
        // short of the screen's width -- and of its height.
        float boxWidth = float(withMargin);
        if (!x87.below(Float(boxWidth), Float(640.0)))
            boxWidth = 639.0f;
        if (!x87.below(Float(boxWidth), Arith::integer(480)))
            boxWidth = float(x87.add(Arith::integer(480), Float(-1.0)));
        const Float halfWidth = x87.mul(Float(boxWidth), Float(0.5));
        arena.setFloat(kRect + kLeft, float(x87.sub(Float(middleXF), halfWidth)));
        arena.setFloat(kRect + kRight, float(x87.add(halfWidth, Float(middleXF))));
    }

    arena.setDword(kCallback, callback);  // an ID (menu_handlers.h)
    placeButtons(app, arena.dword(kButtonCount), arena.dword(kButtons), 0, kRect);
    return pointAtButton(app, arena.dword(kFocus));
}

}
