#include "port_dialogs.h"
#include "game_settings.h"
#include "port.h"
#include "menu_handlers.h"
#include "native_frontend_cars.h"
#include "native_frontend_connect.h"
#include "native_frontend_main.h"
#include "native_frontend_menulists.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_options.h"
#include "native_frontend_pause.h"
#include "native_frontend_screen.h"
#include "native_frontend_dialogs.h"
#include "crt.h"
#include "native_graphics.h"
#include "port_draw2d.h"
#include "port_loop.h"
#include "port_shapes.h"
#include "port_sound_effects.h"
#include "port_text.h"
#include "port_thrash.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <type_traits>

/* The dialogs over a screen, rewritten (port.h says how): a question and its
 * buttons, a message that goes away by itself, a line to type in, a list to
 * tick entries of.
 *
 * One dialog is up at a time (kShown), of a kind (kKind), with its lines of
 * text, its buttons and the button highlighted (kFocus).  While it is up the
 * menu loop hands it each pass (0x445f50) and each key (0x445e60).  An answer
 * -- Enter, Escape, the message's time run out -- goes to the dialog's
 * callback, with a byte the callback clears to keep the dialog up; what the
 * callback returns goes back to the menu loop.  The box fades in over a dozen
 * passes and the keys wait for it.  The pointer highlights the button it is
 * on, and rests long enough on one with a line of help for the help box to
 * show (0x445ac0).
 *
 * The layout is worked out as the dialog opens (native_frontend_dialogs.cpp,
 * native whole), in floats on the 640x480 screen: a box round the lines, one
 * round the buttons, put together and centred (kRect: top, left, bottom,
 * right), the buttons placed below the lines in a row or one above the other
 * (kButtonBoxes).  What is rewritten here draws it, in the x87's own
 * arithmetic (single precision, as the code orders it): in a race's pause
 * screens it rounds to a float's precision, and the dialog lands where the
 * game puts it.  There the box and the buttons are quads of the pause
 * screens' art; in the menus they are shapes of the front end's own
 * (0x445de0).
 *
 * Each function is C++ with its arguments and its result, what it calls --
 * the layout, the text and the 2D drawing -- called as C++; its locals C++,
 * the boxes the layout fills in as a list opens host Rects.  The byte the
 * dialog's callback clears to keep it up is handed to the callback by its
 * address (menu::Signature<Kind::DialogAnswer>): it lies in the arena while the
 * dialog's key or pass runs (KeepUp). */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

// nfs3hp_main.cpp: the box's emblem kept round on a wide screen (the port's widescreen change).
void dialogEmblem(bool drawing);

namespace port
{
namespace dialogs
{

namespace
{

using nfs::Float;

/* ---- The game's variables ---- */

// The dialog up.
constexpr Var<uint8_t> kShown{0x558b10};
constexpr Var<u32> kKind{0x558b14};
constexpr u32 kQuestion = 1, kMessage = 2, kEdit = 3, kList = 4;
constexpr Var<u32> kCallback{0x558b18};          // (answer, &keep up)
constexpr Var<u32> kLineCount{0x558b1c};
constexpr Var<u32> kLines{0x558b20};             // char*[kLineCount]
constexpr Var<u32> kButtonCount{0x558b30};
constexpr Var<u32> kButtons{0x558b34};           // char*[kButtonCount]
constexpr Var<u32> kButtonHelp{0x558b38};        // char*[kButtonCount], or 0
constexpr Var<u32> kFocus{0x558b3c};             // the button highlighted, -1 for none
constexpr Var<u32> kButtonsX{0x558b40};
// A message's.
constexpr Var<u32> kMessageOpened{0x558b44};     // the tick it came up at
constexpr Var<u32> kMessageTime{0x558b48};       // the ticks it stays up, 0 for as long as it takes
constexpr Var<uint8_t> kMessageKeys{0x558b4c};     // the keys answer it
// The line typed in.
constexpr Var<u32> kReplaceOnKey{0x558b2c};
constexpr Var<u32> kEditLength{0x558b50};
constexpr Var<u32> kEditMax{0x558b54};
constexpr u32 kEditText = 0x558b58;
constexpr u32 kEditSize = 0x100;
constexpr Var<u32> kEditMode{0x558c5c};
constexpr Var<u32> kEditWidth{0x661070};
constexpr Var<u32> kCursorBlink{0x558d08};       // 0 to 24: the cursor shows past 12
// A list's.
constexpr Var<u32> kListFocus{0x558c60};         // the entry highlighted, -1 for none
constexpr Var<uint8_t> kListCount{0x558c64};
constexpr Var<u32> kListNames{0x558c68};         // char*[kListCount]
constexpr Var<u32> kListTicks{0x558c6c};         // int*[kListCount]: an entry's tick, Enter sets it
constexpr Var<u32> kListHelp{0x558c70};          // char*[kListCount], or 0
constexpr Var<u32> kListX{0x558c74};
constexpr Var<u32> kListY{0x558c78};
constexpr int32_t kMaxButtons = 10;
constexpr int32_t kMaxEntries = 6;

// Where it is drawn: the box (floats), the buttons' and the entries' boxes
// (8 bytes each, int16), and how far it has faded in.
constexpr u32 kRect = 0x661050;
constexpr u32 kTop = 0x0, kLeft = 0x4, kBottom = 0x8, kRight = 0xc;
constexpr u32 kButtonBoxes = 0x661000;
constexpr u32 kEntryBoxes = 0x660fd0;
constexpr Var<u32> kFade{0x661064};              // 0 to 255

// Its art: the front end's shapes, and in a race's pause screens parts of
// their art, a texture.
constexpr Var<u32> kBoxShape{0x66108c};
constexpr Var<u32> kButtonShape{0x661068};
constexpr Var<u32> kFocusShape{0x661060};
constexpr Var<u32> kTickedShape{0x558b24};       // a green light
constexpr Var<u32> kUntickedShape{0x558b28};     // a red one
constexpr Var<u32> kYel1Shape{0x66106c};
constexpr Var<u32> kPauseArt{0x749a38};

// The help box over a dialog, for a button or an entry.
constexpr Var<u32> kHelpOver{0x558afc};          // 0 a button, 1 an entry, -1 neither
constexpr Var<u32> kHelpLastX{0x558b00};
constexpr Var<u32> kHelpLastY{0x558b04};
constexpr Var<u32> kHelpFor{0x558b08};           // the button or entry, -1 for none
constexpr Var<u32> kHelpText{0x558b0c};
constexpr Var<u32> kHelpHeight{0x661074};
constexpr Var<u32> kHelpY{0x661078};
constexpr Var<u32> kHelpX{0x66107c};
constexpr Var<u32> kHelpWidth{0x661080};
constexpr Var<u32> kHelpDue{0x661084};
constexpr Var<u32> kHelpFade{0x661088};          // 0 to 255
constexpr u32 kHelpWrap = 0x14a;
constexpr u32 kHelpBoxColour = 0x4b6cad;
constexpr u32 kHelpTextColour = 0x488cfd;
constexpr u32 kHelpDepth = 0xffff9c;             // -100, with the alpha in the top byte
constexpr Var<u32> kHelpAlpha{0x559450};         // float, 0.9 while a dialog's help may show
constexpr u32 kFloatOne = 0x3f800000;
constexpr u32 kFloatPoint9 = 0x3f666666;

// The menus'.
constexpr Var<u32> kInRace{0x559234};
constexpr Var<u32> kMouseX{0x55e5e4};
constexpr Var<u32> kMouseY{0x55e5e8};
constexpr Var<u32> kTicks{0x79c1a4};
constexpr Var<uint8_t> kDisplayFlags{0x7a3a58};
constexpr uint8_t kNoTranslucency = 0x02;
constexpr Var<u32> kDrawColour{0x563aa4};
constexpr u32 kOpaque = 0xff000000;
constexpr Var<u32> kDepthNear{0x563aa8};
constexpr Var<u32> kDepthFar{0x563aac};
constexpr u32 kFloatAlmostOne = 0x3f7fff00;
constexpr u32 kFloatTiny = 0x37800080;

// Text.
constexpr u32 kFont = 0x12;
constexpr u32 kAlignLeft = 0, kAlignCentre = 2;
constexpr u32 kTextColour = 0x649dfd;
constexpr u32 kFocusColour = 0xffe440;
constexpr u32 kEdgeColour = 0x727eb3;
constexpr u32 kFocusEdgeColour = 0xffd84b;
constexpr u32 kWhite = 0xffffff;

// Keys, as 0x451960 gives them, and the answers they make.
constexpr uint16_t kKeyBackspace = 0x08, kKeyEnter = 0x0d, kKeyEscape = 0x1b, kKeySpace = 0x20;
constexpr uint16_t kKeyUp = 0x4800, kKeyLeft = 0x4b00, kKeyRight = 0x4d00, kKeyDown = 0x5000, kKeyDelete = 0x5300;
constexpr u32 kAnswerEnter = 1, kAnswerSpace = 2, kAnswerEscape = 3, kAnswerTimedOut = 4;
constexpr u32 kHandled = 2;                      // the callback's: taken, and 0 to the loop

// Sounds, 0x4181d0(sound, volume).
constexpr u32 kSoundMove = 0, kVolumeTick = 0x2d;

// The strings.
constexpr u32 kCursor = 0x538b04;                // "_"
constexpr u32 kPopu = 0x538b84, kBpop = 0x538b8c, kYpop = 0x538b94, kGlit = 0x538b9c, kRlit = 0x538ba4;
constexpr u32 kYel1 = 0x538bac;

/* ---- Small things ---- */

u32 word(App* app, u32 at)
{
    return app->getMemory<u32>(at);
}

void setWord(App* app, u32 at, u32 value)
{
    app->getMemory<u32>(at) = value;
}

uint8_t byteAt(App* app, u32 at)
{
    return app->getMemory<uint8_t>(at);
}

void setByte(App* app, u32 at, uint8_t value)
{
    app->getMemory<uint8_t>(at) = value;
}

float floatAt(App* app, u32 at)
{
    return app->getMemory<float>(at);
}

void setFloat(App* app, u32 at, float value)
{
    app->getMemory<float>(at) = value;
}

int32_t sdword(App* app, u32 at)
{
    return int32_t(word(app, at));
}

/* The game's code being run: what it calls, called as C++. */
struct Game
{
    App* app;
};

/* A string of the game's memory by its host pointer, null for none. */
const char* textOf(App* app, u32 at)
{
    return at != 0 ? &app->getMemory<char>(at) : nullptr;
}

/* The byte the dialog's callback clears to keep the dialog up: 1 from the start (the bytes round it 1
 * as well), in the arena while it lives, for the callback is handed its address
 * (menu::Signature<Kind::DialogAnswer>, whose `keepUp` is a place in the game's memory; the callbacks
 * are the menu_handlers' files'). */
class KeepUp
{
public:
    KeepUp(App* app) : word_(app, {0x00010101u}) {}
    u32 at() const { return word_.address(); }

private:
    arena::LocalWords word_;
};

bool inRace(App* app)
{
    return kInRace(app) != 0;
}

/* The x87 as the code uses it: a sum or a product rounded as the control word
 * asks, a comparison as fcom leaves the status word. */
bool above(const Float& a, const Float& b)
{
    return (fp::compare(a, b) & 0x4100) == 0;
}

bool below(const Float& a, const Float& b)
{
    return (fp::compare(a, b) & 0x100) != 0;
}

Float integer(int32_t value)
{
    return Float(nfs::s32(value));
}

Float load(App* app, u32 at)
{
    return Float(floatAt(app, at));
}

int32_t chop(const Float& value)
{
    return chopped<int32_t>(value);
}

void setFont(App* app)
{
    text::selectFontOf(app, kFont);
}

u32 fadeAlpha(App* app)
{
    return kFade(app) << 24;
}

/* A button's box or a list entry's. */
struct Box
{
    int32_t y, x, width, height;
};

u32 boxAt(u32 boxes, int32_t index)
{
    return boxes + u32(index) * 8;
}

Box box(App* app, u32 boxes, int32_t index)
{
    const u32 at = boxAt(boxes, index);
    return {app->getMemory<int16_t>(at), app->getMemory<int16_t>(at + 2), app->getMemory<int16_t>(at + 4),
            app->getMemory<int16_t>(at + 6)};
}

void setBoxField(App* app, u32 boxes, int32_t index, u32 field, int32_t value)
{
    app->getMemory<uint16_t>(boxAt(boxes, index) + field) = uint16_t(value);
}

/* A part of the pause screens' art, by its corners' texture coordinates (float bits). */
struct ArtPart
{
    u32 left, top, right, bottom;
};
constexpr ArtPart kBoxArt{0x3f000000, 0x3e800000, 0x3f7f0000, 0x3efe0000};
constexpr ArtPart kButtonArt{0x3ef80000, 0x3f140000, 0x3f0c0000, 0x3f270000};
constexpr ArtPart kFocusArt{0x3f0d0000, 0x3f140000, 0x3f1d0000, 0x3f270000};

/* 0x4db000: a part of the pause screens' art, (left, top) to (right, bottom) on the screen. */
void drawPauseArt(Game& g, int32_t left, int32_t top, int32_t right, int32_t bottom, const ArtPart& part,
                  u32 colour)
{
    const draw2d::ArtQuad quad{{left, right, right, left}, {top, top, bottom, bottom},
                               {part.left, part.right, part.right, part.left},
                               {part.top, part.top, part.bottom, part.bottom}, kPauseArt(g.app), colour};
    draw2d::host::texturedQuad(g.app, quad);
}

/* 0x4d8860: a box shaded between its corners' colours; a line, one pixel high. */
void drawShaded(Game& g, int32_t x, int32_t y, int32_t width, int32_t height, u32 c0, u32 c1, u32 c2, u32 c3)
{
    const uint32_t colours[4] = {c0, c1, c2, c3};
    draw2d::host::shadedBox(g.app, x, y, width, height, static_cast<const uint32_t*>(colours));
}

/* ---- The state ---- */

/* 0x445f10's: the dialog closed. */
void closeDialog(App* app)
{
    kCallback.set(app, 0);
    kShown.set(app, 0);
    kKind.set(app, 0);
    kHelpText.set(app, 0);
}

/* ---- Drawing ---- */

/* 0x4438d0's: the dialog's box at `rect`: a frame shaded from corner to
 * corner, fading in with the dialog, and the box's art 14 pixels out to the
 * left and 7 up -- a quad of the pause screens' art in a race. */
void drawBoxCore(Game& g, u32 rect)
{
    App* app = g.app;
    const int32_t x = chop(load(app, rect + kLeft));
    const int32_t y = chop(load(app, rect + kTop));
    const int32_t width = chop(fp::sub(load(app, rect + kRight), load(app, rect + kLeft)));
    const int32_t height = chop(fp::sub(load(app, rect + kBottom), load(app, rect + kTop)));
    // The corners' alphas, faded in -- one of them never reaches the end of
    // its fade, which jumps from 16 to 160 as the fade completes.
    const int32_t fade = sdword(app, 0x661064);
    u32 corners[4] = {0xa0000060, 0xa0000050, 0xd0000020, 0xd0000010};
    if (fade < 255)
    {
        const u32 f = u32(fade);
        corners[0] = (u32(int32_t(f * 160) / 255) << 24) + 0x60;
        corners[1] = (u32(int32_t(f * 16) / 255) << 24) + 0x50;
        const u32 alpha = u32(int32_t(f * 208) / 255) << 24;
        corners[2] = alpha + 0x20;
        corners[3] = alpha + 0x10;
    }
    drawShaded(g, x, y, width, height, corners[0], corners[1], corners[2], corners[3]);
    const u32 colour = fadeAlpha(app) + kWhite;
    if (inRace(app))
    {
        const int32_t bottom = chop(fp::add(integer(y - 7), Float(63.0)));
        const int32_t right = chop(fp::add(integer(x - 14), Float(127.0)));
        // The emblem on the art narrowed for a wide screen, for this one draw.
        dialogEmblem(true);
        drawPauseArt(g, x - 14, y - 7, right, bottom, kBoxArt, colour);
        dialogEmblem(false);
        return;
    }
    shapes::host::drawArt(g.app, int32_t(kBoxShape(app)), x - 14, y - 7, colour);
}

/* 0x443f40's: the dialog's lines, centred, from 19 pixels below the top of its
 * box at `rect`, 30 pixels apart. */
void drawLinesCore(Game& g, int32_t count, u32 lines, u32 rect)
{
    App* app = g.app;
    const Float halfWidth = fp::mul(fp::sub(load(app, rect + kRight), load(app, rect + kLeft)), Float(0.5));
    const int32_t top = chop(load(app, rect + kTop)) + 19;
    const int32_t middle = chop(fp::add(halfWidth, load(app, rect + kLeft)));
    setFont(app);
    for (int32_t i = 0; i < count; ++i)
    {
        const u32 line = word(app, lines + 4 * u32(i));
        if (line == 0)
            continue;
        int32_t x = middle + 25;
        u32 colour = kTextColour;
        if (inRace(app))
        {
            // A quarter of the emblem's 127 to the right, past it; on a wide screen the emblem keeps its 4:3
            // width (drawBoxCore's squeeze), and so does the step past it.
            x = chop(fp::add(integer(middle), Float(31.75 * double(driver::fourThreeFactor()))));
            colour = kOpaque | kTextColour;
        }
        text::host::menuTextDrawn(g.app, textOf(app, line), x, top + 30 * i, kFont, int32_t(kAlignCentre), colour);
    }
}

/* 0x444000's: the dialog's buttons in their boxes, the one highlighted in
 * yellow: the button's art 17 pixels to the left of its text, and a line
 * along its top and its bottom. */
void drawButtonsCore(Game& g, int32_t focus)
{
    App* app = g.app;
    setFont(app);
    for (int32_t i = 0; i < sdword(app, 0x558b30); ++i)
    {
        const u32 text = word(app, kButtons(app) + 4 * u32(i));
        if (text == 0)
            continue;
        const Box b = box(app, kButtonBoxes, i);
        const bool focused = i == focus;
        const u32 alpha = fadeAlpha(app);
        const u32 white = alpha + kWhite;
        const u32 solid = focused ? kFocusEdgeColour : kEdgeColour;
        const u32 edge = alpha + solid;
        const int32_t artX = b.x - 17, artY = b.y + 1;
        if (inRace(app))
        {
            const int32_t artBottom = chop(fp::add(integer(artY), Float(19.0)));
            const int32_t artRight = chop(fp::add(integer(artX), Float(16.0)));
            drawPauseArt(g, artX, artY, artRight, artBottom, focused ? kFocusArt : kButtonArt, white);
            drawShaded(g, b.x - 3, b.y + 1, b.width + 8, 1, edge, solid, solid, edge);
            const int32_t bottom = chop(fp::add(integer(b.y), Float(19.0)));
            drawShaded(g, b.x - 7, bottom, b.width + 8, 1, edge, solid, solid, edge);
        }
        else
        {
            const u32 art = focused ? kFocusShape(app) : kButtonShape(app);
            shapes::host::drawArt(g.app, int32_t(art), int32_t(artX), int32_t(artY), white);
            drawShaded(g, b.x - 3, b.y + 1, b.width + 8, 1, edge, solid, solid, edge);
            drawShaded(g, b.x - 3, b.y + 16, b.width + 5, 1, edge, solid, solid, edge);
        }
        const u32 textColour = focused ? kFocusColour : kTextColour;
        text::host::menuTextDrawn(g.app, textOf(app, text),
                    int32_t(b.x), int32_t(b.y), kFont, int32_t(kAlignLeft), textColour);
    }
}

/* 0x444350's: the line typed in, centred 90 pixels above the bottom of the
 * dialog's box at `rect`, with a blinking cursor after it: in the menus on a
 * field of its own (once the dialog is faded in), its end shown when it is
 * too long for the field. */
void drawEditFieldCore(Game& g, u32 rect)
{
    App* app = g.app;
    const int32_t typedWidth = text::host::menuTextWidth(g.app, textOf(app, kEditText), kFont);
    const int32_t width = int32_t(typedWidth);
    const int32_t middle = chop(fp::add(load(app, rect + kLeft), load(app, rect + kRight))) / 2;
    const int32_t y = chop(fp::add(fp::add(load(app, rect + kBottom), Float(-30.0)), Float(-60.0)));
    int32_t x = middle - width / 2 - 3;
    if (!inRace(app))
    {
        const int32_t span = chop(fp::sub(load(app, rect + kRight), load(app, rect + kLeft)));
        const int32_t fieldWidth = sdword(app, 0x661070);
        const int32_t fieldX = chop(load(app, rect + kLeft)) + (span - fieldWidth) / 2;
        const int32_t fade = sdword(app, 0x661064);
        const u32 colour = (u32(int32_t(u32(fade) * 60) / 255) << 24) + 0x20;
        if (fade >= 255)
        {
            const uint32_t colours[4] = {colour, colour, colour, colour};
            draw2d::host::drawFieldBox(g.app, fieldX, y - 1, fieldWidth, 20, static_cast<const uint32_t*>(colours));
        }
    }
    setFont(app);
    const int32_t shownTextWidth = text::host::menuTextWidth(g.app, textOf(app, kEditText), kFont);
    const int32_t shownWidth = int32_t(shownTextWidth);
    const int32_t fieldWidth = sdword(app, 0x661070);
    if (shownWidth > fieldWidth)
    {
        // Its end in the field, what goes past the field's left edge clipped.
        const int32_t fieldMiddle = chop(fp::add(load(app, rect + kLeft), load(app, rect + kRight))) / 2;
        const int32_t clip = fieldMiddle - fieldWidth / 2;
        x = fieldWidth / 2 + fieldMiddle - shownWidth - 7;
        if (!inRace(app))
            graphics::clipSet(g.app, nfs::s32(clip), 0, nfs::s32(640 - clip), 480);
    }
    text::host::menuTextDrawn(g.app, textOf(app, kEditText),
                x, y, kFont, int32_t(kAlignLeft), kFocusColour);
    const int32_t blink = int32_t(kCursorBlink(app) + 1) % 25;
    kCursorBlink.set(app, u32(blink));
    if (blink > 12)
    {
        const int32_t cursorX = width + x;
        if (inRace(app))
        {
            text::host::menuTextDrawn(g.app, textOf(app, kCursor), cursorX, y, kFont, int32_t(kAlignLeft), kFocusColour);
        }
        else
        {
            const u32 colour = fadeAlpha(app) + kFocusColour;
            drawShaded(g, cursorX, y + 13, 7, 1, colour, colour, colour, colour);
        }
    }
    if (!inRace(app))
        graphics::clipSet(g.app, 0, 0, 640, 480);
}

/* 0x445380's: the list's entries, each with its light: green ticked, red not
 * -- in a race a square of colour -- and the name after it, yellow the one
 * highlighted. */
void drawListCore(Game& g)
{
    App* app = g.app;
    // The light's size ([ebp - 4], [ebp - 8]), as the art last said: 10 by 10 until it does.
    int16_t lightWidth = 10, lightHeight = 10;
    setFont(app);
    for (int32_t i = 0; i < int32_t(kListCount(app)); ++i)
    {
        const u32 name = word(app, kListNames(app) + 4 * u32(i));
        if (name == 0)
            continue;
        u32 colour = kFocusColour;
        if (i != sdword(app, 0x558c60))
            colour = inRace(app) ? kOpaque | kTextColour : kTextColour;
        const Box b = box(app, kEntryBoxes, i);
        const u32 tick = word(app, kListTicks(app) + 4 * u32(i));
        if (inRace(app))
        {
            const int32_t lightW = lightWidth, lightH = lightHeight;
            draw2d::host::filled(g.app, int32_t(b.x), int32_t(b.y), lightW, lightH,
                        tick != 0 && placeAt<u32>(app, tick) != 0 ? 0x8000u : 0x800000u);
        }
        else
        {
            const u32 white = fadeAlpha(app) + kWhite;
            if (tick != 0 && placeAt<u32>(app, tick) != 0)
                shapes::host::drawArt(g.app, int32_t(kTickedShape(app)), int32_t(b.x - 1), int32_t(b.y + 3), white);
            else
                shapes::host::drawArt(g.app, int32_t(kUntickedShape(app)), int32_t(b.x), int32_t(tick != 0 ? b.y + 2 : b.y), white);
            // The light's size, as the art says.
            shapes::host::shapeSize(app, int32_t(kTickedShape(app)), lightWidth, lightHeight);
        }
        const int32_t nameX = int32_t(b.x + lightWidth);
        text::host::menuTextDrawn(g.app, textOf(app, name),
                    nameX, int32_t(b.y), kFont, int32_t(kAlignLeft), colour);
    }
}

/* ---- The pointer ---- */

/* 0x4445d0's, 0x4451d0's: the button or entry under the pointer, -1 for none.
 * In the menus a box reaches 15 pixels further left and 10 right. */
int32_t underMouseCore(Game& g, u32 boxes, int32_t count)
{
    App* app = g.app;
    const int32_t x = sdword(app, 0x55e5e4), y = sdword(app, 0x55e5e8);
    for (int32_t i = 0; i < count; ++i)
    {
        const Box b = box(app, boxes, i);
        const bool hit = inRace(app) ? y > b.y && y < b.y + b.height && x > b.x && x < b.x + b.width
                                     : y > b.y - 1 && y < b.y + b.height && x > b.x - 15 && x < b.x + b.width + 10;
        if (hit)
            return i;
    }
    return -1;
}

int32_t buttonUnderMouseCore(Game& g)
{
    return underMouseCore(g, kButtonBoxes, sdword(g.app, 0x558b30));
}

int32_t entryUnderMouseCore(Game& g)
{
    return underMouseCore(g, kEntryBoxes, int32_t(kListCount(g.app)));
}

/* 0x445160's: the pointer moved onto the bottom right of an entry's box. */
void pointAtEntryCore(Game& g, int32_t index)
{
    App* app = g.app;
    if (index < 0 || index >= int32_t(kListCount(app)))
        return;
    const Box b = box(app, kEntryBoxes, index);
    kMouseX.set(app, u32(b.x + b.width - 2));
    kMouseY.set(app, u32(b.y + b.height - 2));
    frontend::screen::setPointer(g.app, kMouseX(app), kMouseY(app));
}

/* The button under the pointer highlighted, with a tick when it changes; none
 * when the pointer is on no button. */
void followPointer(Game& g)
{
    App* app = g.app;
    const int32_t under = buttonUnderMouseCore(g);
    if (under < 0 || under >= sdword(app, 0x558b30))
    {
        kFocus.set(app, u32(-1));
        return;
    }
    if (under != sdword(app, 0x558b3c))
        playMenuEffectOf(g.app, int32_t(kSoundMove), int32_t(kVolumeTick));
    kFocus.set(app, u32(under));
}

/* 0x445ac0's: the help box over a dialog, for the button or list entry the
 * pointer has rested on for 100 ticks: its line of help, beside the pointer
 * (kept on the 640x480 screen), wrapped at 330 pixels, fading in and out. */
void drawDialogHelpCore(Game& g)
{
    App* app = g.app;
    if (kButtonHelp(app) == 0 && kListHelp(app) == 0)
        return;
    int32_t under = buttonUnderMouseCore(g);
    int32_t over = 0;
    if (under == -1)
    {
        under = entryUnderMouseCore(g);
        over = under != -1 ? 1 : -1;
    }
    kHelpOver.set(app, u32(over));
    if (under == -1 || under != sdword(app, 0x558b08) || over == -1)
        kHelpFor.set(app, u32(-1));
    kHelpAlpha.set(app, kFloatPoint9);
    if (sdword(app, 0x558b08) == -1)
    {
        if (kHelpLastX(app) != kMouseX(app) || kHelpLastY(app) != kMouseY(app))
        {
            kHelpLastX.set(app, kMouseX(app));
            kHelpLastY.set(app, kMouseY(app));
            kHelpDue.set(app, kTicks(app) + 100);
        }
        else if (int32_t(kTicks(app)) > int32_t(kHelpDue(app)) && under != -1)
        {
            kHelpFor.set(app, u32(under));
            kHelpFade.set(app, 0);
            const u32 help = over == 0 ? kButtonHelp(app) : kListHelp(app);
            kHelpText.set(app, 0);
            if (help != 0)
                kHelpText.set(app, word(app, help + 4 * u32(under)));
            // The box: the text's size, wrapped (the original's frame locals; an empty text's width,
            // which the code reads unset, 0: port_text.h, host::boxMeasured), and a margin.
            int32_t width = 0, height = 0;
            text::host::boxMeasured(g.app, textOf(app, kHelpText(app)), kFont, int32_t(kHelpWrap), &width, &height,
                 static_cast<int32_t*>(nullptr));
            const int32_t w = width + 7;
            const int32_t h = height + 3;
            kHelpX.set(app, kMouseX(app));
            kHelpWidth.set(app, u32(w));
            kHelpHeight.set(app, u32(h));
            if (int32_t(kMouseX(app)) + w > 630)
                kHelpX.set(app, u32(630 - w));
            kHelpY.set(app, kMouseY(app) + 22);
            if (int32_t(kMouseY(app)) + 22 + h > 460)
                kHelpY.set(app, u32(int32_t(kMouseY(app)) - h - 8));
        }
    }

    if (kHelpText(app) != 0)
    {
        if (sdword(app, 0x558b08) == -1)
        {
            if (int32_t(kHelpFade(app)) > 0)
                kHelpFade.set(app, kHelpFade(app) - 15);
            if (int32_t(kHelpFade(app)) <= 0)
                kHelpText.set(app, 0);
        }
        else
        {
            if (int32_t(kHelpFade(app)) < 255)
                kHelpFade.set(app, kHelpFade(app) + 10);
            if (int32_t(kHelpFade(app)) > 255)
                kHelpFade.set(app, 255);
        }
    }
    if (kHelpText(app) != 0)
    {
        const u32 alpha = kHelpFade(app) << 24;
        kDrawColour.set(app, alpha);
        const u32 x = kHelpX(app), y = kHelpY(app);
        const u32 w = kHelpWidth(app), h = kHelpHeight(app);
        draw2d::host::gradient(g.app, int32_t(x), int32_t(y),
                    int32_t(x + w), int32_t(y + h), alpha + kHelpDepth, alpha + kHelpBoxColour);
        draw2d::host::outline(g.app, int32_t(x), int32_t(y), int32_t(w),
                    int32_t(h), alpha);
        if (inRace(app))
        {
            text::host::menuTextDrawn(g.app, textOf(app, kHelpText(app)), int32_t(x), int32_t(y), kFont, int32_t(kAlignLeft), kHelpTextColour);
        }
        else
            text::host::wrappedBoxDrawn(g.app, textOf(app, kHelpText(app)), kFont, u32(8), int32_t(x + 7), int32_t(y),
                 int32_t(kHelpWrap), static_cast<int32_t*>(nullptr), static_cast<int32_t*>(nullptr),
                 static_cast<int32_t*>(nullptr), 0);
        kDrawColour.set(app, kOpaque);
    }
    kHelpAlpha.set(app, kFloatOne);
}

/* ---- A question ---- */

/* 0x444910's: a key for a question: Enter or Escape answers it, the arrows
 * move the highlight round its buttons. */
int32_t questionKeyCore(Game& g, uint16_t key)
{
    App* app = g.app;
    const int32_t lastButton = sdword(app, 0x558b30) - 1;
    int32_t focus = sdword(app, 0x558b3c);
    switch (key)
    {
    case kKeyEnter:
        return kAnswerEnter;
    case kKeyEscape:
        return kAnswerEscape;
    case kKeyUp:
    case kKeyLeft:
        focus = int32_t(u32(focus) - 1);
        if (focus < 0)
            focus = lastButton;
        break;
    case kKeyDown:
    case kKeyRight:
        focus = int32_t(u32(focus) + 1);
        if (focus > lastButton)
            focus = 0;
        break;
    default:
        return 0;
    }
    kFocus.set(app, u32(focus));
    frontend::dialogs::pointAtButton(g.app, u32(focus));
    return 0;
}

/* 0x4449d0's: a question's pass: the button under the pointer highlighted,
 * the box, the lines and the buttons drawn. */
int32_t questionPassCore(Game& g)
{
    App* app = g.app;
    kListFocus.set(app, u32(-1));
    followPointer(g);
    drawBoxCore(g, kRect);
    drawLinesCore(g, sdword(app, 0x558b1c), kLines(app), kRect);
    drawButtonsCore(g, sdword(app, 0x558b3c));
    return 0;
}

/* ---- A message ---- */

/* 0x444a60's: the message to go on the next pass. */
void endMessage(App* app)
{
    kMessageTime.set(app, 1);
    kMessageOpened.set(app, 0);
}

/* 0x444b20's: a key for a message, when keys answer it: Enter, Escape, or the
 * space bar. */
int32_t messageKeyCore(Game& g, uint16_t key)
{
    if (kMessageKeys(g.app) == 0)
        return 0;
    switch (key)
    {
    case kKeyEnter:
        return kAnswerEnter;
    case kKeyEscape:
        return kAnswerEscape;
    case kKeySpace:
        return kAnswerSpace;
    default:
        return 0;
    }
}

/* 0x444b60's: a message's pass: the box and the lines drawn, and the answer
 * kAnswerTimedOut once its time has gone by. */
int32_t messagePassCore(Game& g)
{
    App* app = g.app;
    kListFocus.set(app, u32(-1));
    drawBoxCore(g, kRect);
    drawLinesCore(g, sdword(app, 0x558b1c), kLines(app), kRect);
    const int32_t time = sdword(app, 0x558b48);
    if (time <= 0)
        return 0;
    u32 elapsed = kTicks(app) - kMessageOpened(app);
    if (int32_t(elapsed) <= 0)
        elapsed = 0 - elapsed;
    return int32_t(elapsed) >= time ? kAnswerTimedOut : 0;
}

/* ---- A line to type in ---- */

/* 0x444f50's: a key for the line typed in: Enter or Escape answers, Left and
 * Right move the highlight round the buttons, Backspace takes the last
 * character off and Delete the lot; any other character the mode allows goes
 * on the end while there is room (0x443810). */
int32_t editKeyCore(Game& g, u32 key)
{
    App* app = g.app;
    const int32_t lastButton = sdword(app, 0x558b30) - 1;
    int32_t focus = sdword(app, 0x558b3c);
    switch (uint16_t(key))
    {
    case kKeyEscape:
        return kAnswerEscape;
    case kKeyEnter:
        return kAnswerEnter;
    case kKeyBackspace:
        if (sdword(app, 0x558b50) > 0)
        {
            const u32 length = kEditLength(app) - 1;
            kEditLength.set(app, length);
            setByte(app, kEditText + length, 0);
        }
        return 0;
    case kKeyLeft:
        focus = int32_t(u32(focus) - 1);
        if (focus < 0)
            focus = lastButton;
        kFocus.set(app, u32(focus));
        frontend::dialogs::pointAtButton(g.app, u32(focus));
        return 0;
    case kKeyRight:
        focus = int32_t(u32(focus) + 1);
        if (lastButton < focus)
            focus = 0;
        kFocus.set(app, u32(focus));
        frontend::dialogs::pointAtButton(g.app, u32(focus));
        return 0;
    case kKeyDelete:
        crt::memset(g.app, kEditText, u32(0), u32(kEditSize));
        kEditLength.set(app, 0);
        return 0;
    default:
        break;
    }
    if (sdword(app, 0x558b54) <= sdword(app, 0x558b50) && kReplaceOnKey(app) == 0)
        return 0;
    const u32 allowed = frontend::menulists::characterAllowed(g.app, key & 0xff, kEditMode(app));
    if ((allowed & 0xff) == 0)
        return 0;
    if (kReplaceOnKey(app) != 0)
    {
        kReplaceOnKey.set(app, 0);
        crt::memset(g.app, kEditText, u32(0), u32(kEditSize));
        kEditLength.set(app, 0);
    }
    const u32 length = kEditLength(app) + 1;
    setByte(app, kEditText + length - 1, uint8_t(key));
    kEditLength.set(app, length);
    return 0;
}

/* 0x4450c0's: the pass of a dialog to type in: as a question's, and the field. */
int32_t editPassCore(Game& g)
{
    App* app = g.app;
    kListFocus.set(app, u32(-1));
    followPointer(g);
    drawBoxCore(g, kRect);
    drawLinesCore(g, sdword(app, 0x558b1c), kLines(app), kRect);
    drawEditFieldCore(g, kRect);
    drawButtonsCore(g, sdword(app, 0x558b3c));
    return 0;
}

/* ---- A list ---- */

/* 0x4452d0's: the list's entries' boxes, from (kListX, kListY) down, 18 pixels
 * each (30 in a race).  Six entries or more get none. */
void placeEntriesCore(Game& g, int32_t count, u32 names)
{
    App* app = g.app;
    setFont(app);
    const int32_t x = sdword(app, 0x558c74);
    int32_t y = sdword(app, 0x558c78);
    for (int32_t i = 0; i < count && count < kMaxEntries; ++i)
    {
        const u32 name = word(app, names + 4 * u32(i));
        int32_t width = 0;
        if (name != 0)
        {
            const int32_t nameWidth = text::host::menuTextWidth(g.app, textOf(app, name), kFont);
            width = int32_t(nameWidth);
        }
        setBoxField(app, kEntryBoxes, i, 4, width);
        setBoxField(app, kEntryBoxes, i, 2, x);
        setBoxField(app, kEntryBoxes, i, 0, y);
        setBoxField(app, kEntryBoxes, i, 6, inRace(app) ? 30 : 18);
        y += box(app, kEntryBoxes, i).height;
    }
}

/* 0x445750's: a list opened: lines, the entries to tick below them, and
 * buttons below those, in a row or, with `column`, one above the other.
 * Nothing without lines, entries, ticks or buttons, with ten buttons or more,
 * or six entries or more.  The three boxes the layout puts the lines, the
 * buttons and the entries in ([ebp - 0x68], [ebp - 0x58], [ebp - 0x48] in the
 * code) are host Rects. */
int32_t openListCore(Game& g, u32 lineCount, u32 lines, int32_t entryCount, u32 names, u32 ticks,
                    u32 entryHelp, int32_t buttonCount, u32 buttons, u32 buttonHelp, int32_t focus,
                    u32 column, u32 callback)
{
    App* app = g.app;
    kListHelp.set(app, 0);
    kHelpText.set(app, 0);
    kButtonHelp.set(app, 0);
    if (lineCount == 0 || lines == 0 || entryCount == 0 || names == 0 || ticks == 0 || buttonCount == 0 || buttons == 0
        || buttonCount >= kMaxButtons || entryCount >= kMaxEntries)
        return int32_t(lineCount);  // a refused open gives the count back
    kLineCount.set(app, lineCount);
    kKind.set(app, kList);
    kShown.set(app, 1);
    setByte(app, 0x558c64, uint8_t(entryCount));
    kLines.set(app, lines);
    kListTicks.set(app, ticks);
    kListNames.set(app, names);
    kListHelp.set(app, entryHelp);
    kButtonCount.set(app, u32(buttonCount));
    kButtonHelp.set(app, buttonHelp);
    kButtons.set(app, buttons);
    kListFocus.set(app, u32(-1));
    // The button highlighted first: the first for a negative one, the last for one past them.
    if (focus < 0)
        focus = 0;
    else if (buttonCount - 1 < focus)
        focus = buttonCount - 1;
    kFocus.set(app, u32(focus));

    frontend::dialogs::Rect linesRect{}, buttonsRect{}, listRect{};
    using frontend::dialogs::host::buttonRowBox;
    using frontend::dialogs::host::linesBox;
    if (column != 0)
    {
        linesBox(g.app, kLineCount(app), kLines(app), 0u, 0u, linesRect);
        linesBox(g.app, kButtonCount(app), kButtons(app), 0u, 0u, buttonsRect);
    }
    else
    {
        linesBox(g.app, kLineCount(app), kLines(app), 1u, 0u, linesRect);
        buttonRowBox(g.app, kButtonCount(app), kButtons(app), buttonsRect);
    }
    linesBox(g.app, u32(entryCount), names, 0u, 0u, listRect);

    // The three boxes put together round the lines' middle, as wide as the
    // widest; the entries 18 pixels each and a margin.
    const Float linesWidth = fp::sub(Float(linesRect.right), Float(linesRect.left));
    const Float linesHeight = fp::sub(Float(linesRect.bottom), Float(linesRect.top));
    const float linesWidthF = float(linesWidth);
    const Float halfLinesWidth = fp::mul(linesWidth, Float(0.5));
    const float linesHeightF = float(linesHeight);
    const Float halfLinesHeight = fp::mul(Float(0.5), linesHeight);
    const float listWidthF = float(fp::sub(Float(listRect.right), Float(listRect.left)));
    const float buttonsWidthF = float(fp::sub(Float(buttonsRect.right), Float(buttonsRect.left)));
    const float buttonsHeightF = float(fp::sub(Float(buttonsRect.bottom), Float(buttonsRect.top)));
    const float middleXF = float(fp::add(Float(linesRect.left), halfLinesWidth));
    const float listHeightF = float(integer(18 * entryCount + 20));
    const float middleYF = float(fp::add(Float(linesRect.top), halfLinesHeight));
    float width, height;
    if (column != 0)
    {
        height = float(fp::add(fp::add(fp::add(Float(linesHeightF), Float(buttonsHeightF)), Float(listHeightF)), Float(-15.0)));
        width = above(Float(buttonsWidthF), Float(linesWidthF)) ? buttonsWidthF : linesWidthF;
        if (below(Float(width), Float(listWidthF)))
            width = listWidthF;
        kButtonsX.set(app, u32(chop(Float(middleXF))));
    }
    else
    {
        const Float halfRow = fp::mul(fp::add(Float(buttonsWidthF), Float(-30.0)), Float(0.5));
        kButtonsX.set(app, u32(chop(fp::sub(Float(middleXF), halfRow))));
        width = above(Float(buttonsWidthF), Float(linesWidthF)) ? buttonsWidthF : linesWidthF;
        if (below(Float(width), Float(listWidthF)))
            width = listWidthF;
        height = float(fp::add(Float(linesHeightF), Float(listHeightF)));
    }
    const Float halfListWidth = fp::mul(Float(listWidthF), Float(0.5));
    const Float middleX = Float(middleXF), middleY = Float(middleYF);
    const Float halfWidth = fp::mul(Float(0.5), Float(width)), halfHeight = fp::mul(Float(height), Float(0.5));
    setFloat(app, kRect + kTop, float(fp::sub(middleY, halfHeight)));
    setFloat(app, kRect + kLeft, float(fp::sub(middleX, halfWidth)));
    setFloat(app, kRect + kRight, float(fp::add(halfWidth, middleX)));
    setFloat(app, kRect + kBottom, float(fp::add(halfHeight, middleY)));
    // The entries: 15 pixels in from the list's own box, 35 below the lines'
    // top and 30 a line.
    const Float listLeft = fp::sub(middleX, halfListWidth);
    kListX.set(app, u32(chop(fp::add(listLeft, Float(15.0)))));
    const Float top = Float(floatAt(app, kRect + kTop));
    kListY.set(app, u32(chop(fp::add(integer(30 * int32_t(kLineCount(app))), fp::add(top, Float(35.0))))));

    placeEntriesCore(g, int32_t(byteAt(app, 0x558c64)), kListNames(app));
    frontend::dialogs::placeButtons(app, kButtonCount(app), kButtons(app), column, kRect);
    const u32 pointerSet = frontend::dialogs::pointAtButton(g.app, kFocus(app));
    kCallback.set(app, callback);  // an ID (menu_handlers.h)
    return int32_t(pointerSet);
}

/* 0x445520's: a key for a list: Up and Down move the highlight round its
 * entries, Left and Right round its buttons; Enter ticks the entry
 * highlighted and answers, as Escape does. */
int32_t listKeyCore(Game& g, uint16_t key)
{
    App* app = g.app;
    const int32_t entries = byteAt(app, 0x558c64);
    const int32_t buttons = sdword(app, 0x558b30);
    int32_t entry = sdword(app, 0x558c60), focus = sdword(app, 0x558b3c);
    switch (key)
    {
    case kKeyEnter:
        if (entry >= 0 && entry < entries)
        {
            const u32 tick = word(app, kListTicks(app) + 4 * u32(entry));
            if (tick != 0)
                placeAt<u32>(app, tick) = 1;
        }
        return kAnswerEnter;
    case kKeyEscape:
        return kAnswerEscape;
    case kKeyUp:
        entry = int32_t(u32(entry) - 1);
        if (entry < 0)
            entry = entries - 1;
        kListFocus.set(app, u32(entry));
        pointAtEntryCore(g, entry);
        return 0;
    case kKeyDown:
        entry = int32_t(u32(entry) + 1);
        if (entries - 1 < entry)
            entry = 0;
        kListFocus.set(app, u32(entry));
        pointAtEntryCore(g, entry);
        return 0;
    case kKeyLeft:
        focus = int32_t(u32(focus) - 1);
        if (focus < 0)
            focus = buttons - 1;
        kFocus.set(app, u32(focus));
        frontend::dialogs::pointAtButton(g.app, u32(focus));
        return 0;
    case kKeyRight:
        focus = int32_t(u32(focus) + 1);
        if (buttons - 1 < focus)
            focus = 0;
        kFocus.set(app, u32(focus));
        frontend::dialogs::pointAtButton(g.app, u32(focus));
        return 0;
    default:
        return 0;
    }
}

/* 0x445680's: a list's pass: the button or the entry under the pointer
 * highlighted (the other not), the box, the lines, the entries and the
 * buttons drawn. */
int32_t listPassCore(Game& g)
{
    App* app = g.app;
    const int32_t button = buttonUnderMouseCore(g), entry = entryUnderMouseCore(g);
    if (button >= 0 && button < sdword(app, 0x558b30))
    {
        if (button != sdword(app, 0x558b3c))
            playMenuEffectOf(g.app, int32_t(kSoundMove), int32_t(kVolumeTick));
        kFocus.set(app, u32(button));
        kListFocus.set(app, u32(-1));
    }
    else if (entry >= 0 && entry < int32_t(byteAt(app, 0x558c64)))
    {
        if (entry != sdword(app, 0x558c60))
            playMenuEffectOf(g.app, int32_t(kSoundMove), int32_t(kVolumeTick));
        kListFocus.set(app, u32(entry));
        kFocus.set(app, u32(-1));
    }
    else
    {
        kFocus.set(app, u32(-1));
        kListFocus.set(app, u32(-1));
    }
    drawBoxCore(g, kRect);
    drawLinesCore(g, sdword(app, 0x558b1c), kLines(app), kRect);
    drawListCore(g);
    drawButtonsCore(g, sdword(app, 0x558b3c));
    return 0;
}

/* ---- The dialog up, whatever its kind ---- */

/* 0x445de0's: the dialogs' shapes found among the front end's. */
int32_t loadDialogArtCore(Game& g)
{
    App* app = g.app;
    const int32_t boxFound = shapes::host::shapeNamed(g.app, textOf(app, kPopu));
    kBoxShape.set(app, boxFound);
    const int32_t buttonFound = shapes::host::shapeNamed(g.app, textOf(app, kBpop));
    kButtonShape.set(app, buttonFound);
    const int32_t focusFound = shapes::host::shapeNamed(g.app, textOf(app, kYpop));
    kFocusShape.set(app, focusFound);
    const int32_t tickedFound = shapes::host::shapeNamed(g.app, textOf(app, kGlit));
    kTickedShape.set(app, tickedFound);
    const int32_t untickedFound = shapes::host::shapeNamed(g.app, textOf(app, kRlit));
    kUntickedShape.set(app, untickedFound);
    u32 lastShape = untickedFound;
    if ((kDisplayFlags(app) & kNoTranslucency) == 0)
    {
        const int32_t yel1Found = shapes::host::shapeNamed(g.app, textOf(app, kYel1));
        kYel1Shape.set(app, yel1Found);
        lastShape = yel1Found;
    }
    return int32_t(lastShape);
}

/* An answer handed to the dialog's callback (kCallback), through its ID (menu_handlers.h): what its
 * opener handed the dialog -- a question's (0x4446d0), a message's (0x444a80, none in the port's), a
 * line's to type in (0x444c20), a list's (0x445750) -- with the byte at `keepUp`, 1, that the callback
 * clears to keep the dialog up; what the callback returns is for the menu loop. */
int32_t handOn(Game& g, u32 answer, u32 keepUp)
{
    App* app = g.app;
    u32 reply = 0;
    if (answer == 0)
        return 0;
    if (kCallback(app) != 0)
    {
        reply = menu::onDialogAnswer(app, kCallback(app), answer, keepUp);
    }
    if (byteAt(app, keepUp) != 0)
        closeDialog(app);
    return int32_t(reply);
}

/* 0x445e60's: a key for the dialog up, once it has faded in (at once in a race).  The callback is
 * handed the address of the byte it clears to keep the dialog up (KeepUp). */
int32_t dialogKeyCore(Game& g, u32 key)
{
    App* app = g.app;
    const KeepUp byte(app);
    const u32 keepUp = byte.at();
    setByte(app, keepUp, 1);
    if (!inRace(app) && int32_t(kFade(app)) < 255)
        return 0;
    const u32 code = u32(int32_t(int16_t(key)));
    u32 answer = 0;
    switch (kKind(app))
    {
    case kQuestion:
    {
        const int32_t r = questionKeyCore(g, uint16_t(code));
        answer = u32(r);
        break;
    }
    case kMessage:
    {
        const int32_t r = messageKeyCore(g, uint16_t(code));
        answer = u32(r);
        break;
    }
    case kEdit:
    {
        const int32_t r = editKeyCore(g, code);
        answer = u32(r);
        break;
    }
    case kList:
    {
        const int32_t r = listKeyCore(g, uint16_t(code));
        answer = u32(r);
        break;
    }
    default:
        break;
    }
    const int32_t reply = handOn(g, answer, keepUp);
    return reply == int32_t(kHandled) ? 0 : reply;
}

/* 0x445f50's: the dialog up, a pass of it: faded in a step, drawn, its answer
 * if the pass made one, and its help box.  The callback is handed the address
 * of the byte it clears to keep the dialog up (KeepUp). */
int32_t dialogPassCore(Game& g)
{
    App* app = g.app;
    const KeepUp byte(app);
    const u32 keepUp = byte.at();
    setByte(app, keepUp, 1);
    kDepthNear.set(app, 0);
    kDepthFar.set(app, kFloatAlmostOne);
    if (int32_t(kFade(app)) < 255)
    {
        kFade.set(app, u32(std::min(int32_t(kFade(app)) + 20, 255)));
        kDrawColour.set(app, fadeAlpha(app));
    }
    u32 answer = 0;
    switch (kKind(app))
    {
    case kQuestion:
    {
        const int32_t r = questionPassCore(g);
        answer = u32(r);
        break;
    }
    case kMessage:
    {
        const int32_t r = messagePassCore(g);
        answer = u32(r);
        break;
    }
    case kEdit:
    {
        const int32_t r = editPassCore(g);
        answer = u32(r);
        break;
    }
    case kList:
    {
        const int32_t r = listPassCore(g);
        answer = u32(r);
        break;
    }
    default:
        break;
    }
    const int32_t handed = handOn(g, answer, keepUp);
    u32 reply = u32(handed);
    if (!inRace(app))
        kDrawColour.set(app, kOpaque);
    if (reply == kHandled)
        reply = 0;
    kDepthNear.set(app, 0);
    kDepthFar.set(app, kFloatAlmostOne);
    drawDialogHelpCore(g);
    kDepthNear.set(app, kFloatAlmostOne);
    kDepthFar.set(app, kFloatTiny);
    return int32_t(reply);
}

}  // namespace

/* ---- What the menus call (port_dialogs.h): a function above with the Game it runs in ---- */

/* 0x4438b0's: whether a dialog is up. */
uint8_t dialogShownOf(App* app)
{
    return kShown(app);
}

/* 0x444a60's. */
void endMessageOf(App* app)
{
    endMessage(app);
}

/* 0x445150's: the list entry highlighted. */
u32 listFocusOf(App* app)
{
    return kListFocus(app);
}

/* 0x445750's. */
int32_t openListOf(App* app, u32 lineCount, u32 lines, int32_t entryCount, u32 names, u32 ticks,
                  u32 entryHelp, int32_t buttonCount, u32 buttons, u32 buttonHelp, int32_t focus, u32 column,
                  u32 callback)
{
    Game g{app};
    return openListCore(g, lineCount, lines, entryCount, names, ticks, entryHelp, buttonCount, buttons,
                        buttonHelp, focus, column, callback);
}

/* 0x445e60's. */
int32_t dialogKeyOf(App* app, u32 key)
{
    Game g{app};
    return dialogKeyCore(g, key);
}

/* 0x445f10's. */
void closeDialogOf(App* app)
{
    closeDialog(app);
}

/* 0x445de0's. */
int32_t loadDialogArtOf(App* app)
{
    Game g{app};
    return loadDialogArtCore(g);
}

/* 0x445f50's. */
int32_t dialogPassOf(App* app)
{
    Game g{app};
    return dialogPassCore(g);
}

}  // namespace dialogs
}  // namespace port
}  // namespace nfs3hp
