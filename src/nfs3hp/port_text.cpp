#include "port_text.h"
#include "screen_shapes.h"
#include "port.h"
#include "port_draw2d.h"
#include "port_sound_effects.h"
#include "native_controls_input.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_glue.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_simcameras.h"
#include "native_vertices.h"
#include "native_frontend_text.h"
#include "native_graphics.h"
#include "native_load_cardb.h"
#include "crt.h"
#include "os_window.h"

#include <utility>
#include <vector>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>

/* The menus' text and the 2D drawing under it, rewritten (port.h says how).
 *
 * A text of the 3D card's font is drawn a character at a time, each a quad of
 * the font's texture queued on its font's list (0x7f74c0, 0x81b4d0: the
 * texture's state, the next free vertex, the quads' vertex numbers four by
 * four) and drawn with the others when the fonts are flushed; the 2D
 * screens' font is port_draw2d's.  Their sizes are a
 * 640 by 480 screen's, the menus', scaled to the screen's own.  A long text
 * is wrapped into a box a word at a time.  The menus' key comes from the
 * mouse, the keyboard or (in the PC game) a joystick, held keys repeating.
 *
 * The x87's arithmetic is the game's to the bit: each sum, product and
 * quotient as the x87 rounds it under the control word the game has
 * (single precision), each value stored to a float where the game's code stores it,
 * the integers truncated as __CHP and fistp make them; a width that the
 * game's code leaves on the x87's stack is left there, and the compares the
 * game's code makes leave the status word as they do.  What these call --
 * the 2D screens' text, the render state, the quads' clipping and indices,
 * memmove, the mouse, the keyboard, the files, the menu's click sound -- they
 * call as C++.
 *
 * The game's callers of these read no register but eax after them (by
 * liveness on nfs3.exe), though the game's code leaves edx and ebx changed in
 * several of them. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{
/* nfs3hp_main.cpp's HUD editor measuring each quad queued (at 0x49bd30's
 * start: the port's HUD editor change). */
void hudQueueQuad(nfs::App* app, nfs::u32 list, nfs::u32 a, nfs::u32 b, nfs::u32 c,
                  nfs::u32 d);

namespace port
{
namespace text
{

namespace
{

using Float = nfs::Float;

// The menus: in a race's pause screens the 3D card's font draws them.
constexpr Var<int32_t> kInRace{0x559234};
// The 2D screens' text: its font, its colour, its size (1) and line (14).
constexpr Var<u32> kScreenFont{0x664650}, kScreenTextColour{0x559434};
constexpr Var<float> kScreenTextSize{0x559450}, kScreenLineHeight{0x5395ec};
constexpr Var<u32> kScreenTextShade{0x563aa4};
// The 3D card's font: its colour, whether a text is only measured, which of
// the two fonts, whether the fonts are scaled to the screen, how big a
// character is drawn, the text scale (a float's bits) and the one kept.
constexpr Var<u32> kTextColour{0x561b34};
constexpr Var<int32_t> kMeasuring{0x561b3c};
constexpr Var<int32_t> kFont{0x840184};
constexpr Var<int32_t> kScaledToScreen{0x840188};
constexpr Var<float> kCharacterSize{0x84018c};
constexpr Var<u32> kCharacterSizeBits{0x84018c};
constexpr Var<u32> kTextScale{0x840190}, kKeptTextScale{0x561b40};
constexpr Var<float> kMenuWidth{0x5395f0};     // 640
constexpr Var<float> kScreenScale{0x540bc8};   // 1/320: a character's size by the screen's width
constexpr Var<double> kMinusOne{0x540bc0};
// The screen: its width, its viewport (left, top, width, height).
constexpr Var<int32_t> kScreenWidth{0x7cdac8};
constexpr Var<int32_t> kViewportLeft{0x7cda70}, kViewportTop{0x7cda74};
constexpr Var<int32_t> kViewportWidth{0x7cda78}, kViewportHeight{0x7cda7c};
constexpr int32_t kMenuWidthPixels = 0x280, kMenuHeightPixels = 0x1e0;
// A character's metrics, by its number (0xe0 a font, from the space).
constexpr int32_t kCharacters = 0xe0;
constexpr Table<int8_t> kAdvance{0x83f4e0};     // how far the next one goes
constexpr Table<uint8_t> kTextureY{0x83f700}, kTextureX{0x83f8c0};
constexpr Table<uint8_t> kGlyphWidth{0x83fc40};
constexpr Table<uint8_t> kGlyphHeight{0x83fe00};  // less one
constexpr Table<int8_t> kOffsetX{0x83ffc0}, kOffsetY{0x83fa80};
// A font's texture, 44 bytes a font: its width and height first.
struct FontTexture
{
    uint16_t width, height;
};
constexpr Table<FontTexture> kFontTextures{0x83f6a8, 44};
// The fonts' lists of quads, 0x24010 bytes a font: the texture's state, the
// next free vertex (counting down), how many vertex numbers are queued, the
// vertices (0x20 bytes each: x, y, colour at 0x10, u and v at 0x18), the
// numbers.
constexpr u32 kFontQuads = 0x7f74c0, kFontQuadsBytes = 0x24010;
constexpr u32 kListState = 0, kListNextVertex = 4, kListQueued = 0xc, kListVertices = 0x10;
constexpr u32 kListNumbers = 0x20010;
constexpr u32 kVertexX = 0, kVertexY = 4, kVertexColour = 0x10, kVertexU = 0x18, kVertexV = 0x1c;
// The language's text: offsets from its block's start, then the lines; the
// lines past its own are names.
constexpr Var<u32> kLanguageTexts{0x563a80};
constexpr Table<u32> kLanguageFiles{0x563a68};  // text.eng, text.ger ...
constexpr int32_t kLanguageLines = 0x7a7;
constexpr u32 kNoText = 0x549430;               // ""
constexpr u32 kTwoStrings = 0x549428, kGameFolder = 0x7a2eb4;  // "%s%s", the game's folder
constexpr u32 kPoliceCarText = 0x1e3, kCarText = 0x1e4;
// The renderer: its state bits (2 alpha), the 2D screens' detail shades.
constexpr Var<uint8_t> kRenderFlags{0x7a3a58};
constexpr Var<u32> kShadeFull{0x791b50}, kShadeMost{0x791b54}, kShadeLess{0x791b4c};
constexpr Var<double> kSixTenths{0x5395e0};
constexpr Var<u32> kTabText{0x5395e8};          // "   ": a tab, as the box shows it
// The menus' key: the clock; the mouse's button word, its click, its wheel,
// whether it is there; the key now, its scan code, the last one, whether it
// came from the mouse; the key held, when it repeats first and next; when the
// joystick is looked at next.
constexpr Var<int32_t> kClock{0x79c1a4};
constexpr u32 kMouseButtons = 0x55e5f4, kMouseX = 0x55e5e4, kMouseY = 0x55e5e8, kMouseWheel = 0x55e5f8;
constexpr u32 kMouse = 0x554ee8;  // its handle, or none
constexpr u32 kMousePlaceX = 0x5f38f0, kMousePlaceY = 0x5f38f4;  // where it is, in the bounds the game gave it
constexpr Var<uint8_t> kMouseHeld{0x5f38f8};  // its buttons held
constexpr Var<u32> kMouseClick{0x55e5ec};
constexpr Var<uint8_t> kMouseClickButtons{0x55e5ed};
constexpr Var<int32_t> kMouseWheelTurn{0x55e5f8};
constexpr Var<int32_t> kMouseOn{0x55e600};
constexpr Var<u32> kKey{0x664654}, kKeyScanCode{0x66465c}, kLastKey{0x66464c}, kKeyFromMouse{0x664658};
constexpr Var<u32> kHeldKey{0x664648};
constexpr Var<int32_t> kRepeatFirst{0x664644}, kRepeatNext{0x559440}, kJoystickNext{0x55943c};
constexpr Var<u32> kRepeatNone{0x664650};
constexpr u32 kEnter = 0xd, kEscape = 0x1b;
// The game's functions called.
// The menus' help line (port_loop.cpp's), cleared as a key comes (0x449a60).
constexpr Var<u32> kHelpNeedsMove{0x559238}, kHelpLastX{0x55923c}, kHelpLastY{0x559240};
constexpr Var<u32> kHelpItem{0x559244}, kHelpText{0x55924c};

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

u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

float fromBits(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* The game's strings: how long, one appended, one copied (its own code's
 * strcat and strcpy, a byte after another to the 0). */
u32 length(App* app, u32 s)
{
    u32 n = 0;
    while (byteAt(app, s + n) != 0)
        ++n;
    return n;
}

void copyString(App* app, u32 to, u32 from)
{
    for (;; ++to, ++from)
    {
        const uint8_t c = byteAt(app, from);
        setByte(app, to, c);
        if (c == 0)
            break;
    }
}

void appendString(App* app, u32 to, u32 from)
{
    copyString(app, to + length(app, to), from);
}

/* ---- The screen ---- */

struct Rectangle
{
    int32_t left, top, width, height;
};

/* 0x4beb80's: the screen's viewport. */
Rectangle screenViewport(App* app)
{
    return {kViewportLeft(app), kViewportTop(app), kViewportWidth(app), kViewportHeight(app)};
}

/* idiv: a 32-bit dividend, sign-extended, by `by`; the quotient's low half. */
int32_t quotient(int32_t dividend, int32_t by)
{
    return int32_t(int64_t(dividend) / int64_t(by));
}

/* 0x451400's, 0x451440's: x on the 640 wide screen of the menus, y on the 480
 * high one, on the screen's own (the product's low 32 bits). */
int32_t onScreenX(App* app, int32_t x)
{
    return quotient(int32_t(u32(x) * u32(screenViewport(app).width)), kMenuWidthPixels);
}

int32_t onScreenY(App* app, int32_t y)
{
    return quotient(int32_t(u32(y) * u32(screenViewport(app).height)), kMenuHeightPixels);
}

/* 0x451480's, 0x4514c0's: and the other way. */
int32_t onMenuX(App* app, int32_t x)
{
    return quotient(int32_t(u32(x) * 0x280), screenViewport(app).width);
}

int32_t onMenuY(App* app, int32_t y)
{
    return quotient(int32_t(u32(y) * 0x1e0), screenViewport(app).height);
}

/* ---- The language's text ---- */

/* 0x4d17b0's: the text of a number past the language's lines: a display
 * mode's name (0x7a8 to 0x7bc), a car's (0x7bd to 0x7ee: its name, or "police
 * car" or "car" for one the game knows only so), a controller's (0x855 to
 * 0x865), a Render Scale line's (the port's, from 0x880), else "". */
int32_t nameText(App* app, int32_t number, u32 handed)
{
    u32 r;
    if (number >= 0x7a8 && number <= 0x7bc)
    {
        r = frontend::text::displayModeName(app, u32(number));
        return int32_t(r);
    }
    if (number >= 0x7bd && number <= 0x7ee)
    {
        const u32 car = u32(number - 0x7bd);
        r = frontend::simcameras::bonusCarLocked(app, car);
        if (r != 0)
        {
            const u32 police = load::policeFlag(app, car);
            return host::lineText(app, police != 0 ? kPoliceCarText : kCarText, car);
        }
        const u32 name = load::nameOf(app, car);
        return int32_t(name);
    }
    if (!(number >= 0x7ef && number <= 0x821) && number >= 0x855 && number <= 0x865)
    {
        r = frontend::text::controllerName(app, u32(number - 0x855));
        return int32_t(r);
    }
    // The port's: Render Scale's lines (screen_shapes.h).
    if (const u32 scale = renderScaleLine(app, u32(number)))
        return int32_t(scale);
    return int32_t(kNoText);
}

}  // namespace

/* 0x451400's and 0x451440's cores for the menus' C++ (native_frontend_screen.cpp): no memory written. */
int32_t screenX(App* app, int32_t x)
{
    return onScreenX(app, x);
}

int32_t screenY(App* app, int32_t y)
{
    return onScreenY(app, y);
}

/* 0x4d1850's: line `number` of the language's text, or a name past them
 * (handed as the caller had it, which those that are names hand on). */
int32_t lineText(App* app, int32_t number, u32 handed)
{
    return host::lineText(app, number, handed);
}

int32_t host::lineText(App* app, int32_t number, u32 handed)
{
    if (number >= kLanguageLines)
        return nameText(app, number, handed);
    const u32 texts = kLanguageTexts(app);
    return int32_t(texts + word(app, u32(number) * 4 + texts));
}

const char* host::lineString(App* app, int32_t number)
{
    // A controller's name is a settings field's.
    return placeOf(app, u32(lineText(app, number, 0)));
}

/* 0x4d1750's: the language's text loaded from its file (text.eng ...), the
 * one before freed -- for a language of 0 to 6; the block, or the language
 * past them. */
int32_t loadedLanguageText(App* app, int32_t language)
{
    return host::loadedLanguageText(app, language);
}

/* The language's text with Audio's 3D setup renamed: the file calls it "D3D/EAX"
 * in every language, and the port's is the head model in headphones
 * (port_snd_binaural.h).  The text is a table of offsets from the block's
 * start, the strings after it; the longer name goes on the end of a block one
 * name longer, its line pointed there, the loaded one given back.  The block
 * stays as it came where the file has no such line or no memory is left. */
static u32 renamed3dSetup(App* app, u32 texts, const char* name)
{
    static const char kOld[] = "D3D/EAX";
    static const char kNew[] = "EAX 3D Surround";
    if (texts == 0)
        return texts;
    const u32 size = ea::askedSize(app, texts);
    const u32 table = word(app, texts);
    if (table < 4 || table > size || (table & 3) != 0)
        return texts;
    const char* base = &app->getMemory<char>(texts);
    for (u32 entry = 0; entry < table; entry += 4)
    {
        const u32 offset = word(app, texts + entry);
        if (offset < table || offset + sizeof kOld > size || std::memcmp(base + offset, kOld, sizeof kOld) != 0)
            continue;
        const u32 grown = ea::host::reserved(app, name, size + u32(sizeof kNew), 0);
        if (grown == 0)
            return texts;
        std::memcpy(&app->getMemory<char>(grown), base, size);
        std::memcpy(&app->getMemory<char>(grown + size), kNew, sizeof kNew);
        setWord(app, grown + entry, size);
        ea::purgeBlock(app, texts);
        return grown;
    }
    return texts;
}

int32_t host::loadedLanguageText(App* app, int32_t language)
{
    if (language > 6)
        return language;
    const u32 old = kLanguageTexts(app);
    if (old != 0)
    {
        ea::purgeBlock(app, old);
    }
    // The file's name ("%s%s": the game's folder, text.eng ...), made as sprintf makes it.
    const u32 file = kLanguageFiles(app, language);
    const std::string name = crt::host::format(app, kTwoStrings, arena::Words{kGameFolder, file});
    const u32 loaded = renamed3dSetup(app, ea::host::loadWhole(app, name.c_str(), u32(0)), name.c_str());
    const u32 r = loaded;
    kLanguageTexts.set(app, r);
    return int32_t(r);
}

namespace
{

/* ---- The fonts' quads ---- */

u32 fontList(App* app)
{
    return kFontQuads + u32(kFont(app)) * kFontQuadsBytes;
}

/* 0x49bcd0's: the next free vertex of list `list`, from its end: its number
 * and its address; the list one shorter. */
struct Taken
{
    u32 number;
    u32 vertex;
};

Taken nextQuad(App* app, u32 list)
{
    const u32 n = word(app, list + kListNextVertex);
    setWord(app, list + kListNextVertex, n - 1);
    return {n, list + kListVertices + (n << 5)};
}

/* 0x49bdc0's: the quad of vertices a, b, c, d taken off list `list`'s queue,
 * the first one queued so -- those after it moved down; the memmove's eax, or
 * where the search ended. */
int32_t unqueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d)
{
    int32_t i = 0;
    for (; i < int32_t(word(app, list + kListQueued)); i += 4)
    {
        const u32 at = list + u32(i) * 4 + kListNumbers;
        if (word(app, at) == a && word(app, at + 4) == b && word(app, at + 8) == c && word(app, at + 0xc) == d)
        {
            const u32 bytes = (word(app, list + kListQueued) - u32(i)) * 4 - 0x10;
            // (0x4ea4f0 leaves eax where it was: the `from`.)
            ea::moveMemory(app, at, at + 0x10, bytes);
            setWord(app, list + kListQueued, word(app, list + kListQueued) - 4);
            return int32_t(at + 0x10);
        }
    }
    return i;
}

/* 0x49bd30's: the quad of vertices a, b, c, d queued on list `list` -- taken
 * off first where it may be there already (a vertex below the list's next
 * free one).  d. */
int32_t queued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d)
{
    hudQueueQuad(app, list, a, b, c, d);
    if (int32_t(a) < int32_t(word(app, list + kListNextVertex)))
        unqueued(app, list, a, b, c, d);
    for (const u32 n : {a, b, c, d})
    {
        const u32 queued = word(app, list + kListQueued);
        setWord(app, list + kListQueued, queued + 1);
        setWord(app, list + queued * 4 + kListNumbers, n);
    }
    return int32_t(d);
}

/* 0x49be40's: list `list`'s quads drawn -- its texture's state set, their
 * outcodes, their indices -- and then those queued for a later frame than the
 * list's kept, the others taken out; the list's frame 0xfff.  The last call's
 * eax (the list, when nothing is queued). */
int32_t quadsDrawn(App* app, u32 list)
{
    if (word(app, list + kListQueued) == 0)
        return int32_t(list);
    const u32 vertices = list + kListVertices, numbers = list + kListNumbers;
    u32 r;
    graphics::sendState(app, u32(1), word(app, list + kListState));
    draw2d::clipCodes(app, int32_t(word(app, list + kListQueued)) >> 2, vertices,
                                               numbers);
    r = nfs3hp::vertices::quadMeshDrawn(app,
                                                                  int32_t(word(app, list + kListQueued)) >> 2,
                                                                  vertices, numbers);
    // What the code leaves behind: the mesh's result, then the last quad's offset or where the quads moved up to.
    u32 leftBehind = r;
    for (int32_t i = 0;;)
    {
        const u32 queued = word(app, list + kListQueued);
        if (i >= int32_t(queued))
            break;
        const u32 offset = u32(i) * 4;
        leftBehind = offset;
        if (int32_t(word(app, list + kListNextVertex)) >= int32_t(word(app, list + offset + kListNumbers)))
        {
            i += 4;
            continue;
        }
        const u32 from = numbers + offset;
        ea::moveMemory(app, from, from + 0x10, (queued - u32(i)) * 4 - 0x10);
        leftBehind = from + 0x10;
        setWord(app, list + kListQueued, word(app, list + kListQueued) - 4);
    }
    setWord(app, list + kListNextVertex, 0xfff);
    return int32_t(leftBehind);
}

}  // namespace

/* 0x4d1340's: both fonts' quads drawn, render state 0x2bf on around them on
 * a card with alpha. */
int32_t fontsDrawn(App* app)
{
    return host::fontsDrawn(app);
}

int32_t host::fontsDrawn(App* app)
{
    const bool alpha = (kRenderFlags(app) & 2) != 0;
    if (alpha)
    {
        graphics::sendState(app, u32(0x2bf), u32(1));
    }
    quadsDrawn(app, kFontQuads);
    const int32_t drawn = quadsDrawn(app, kFontQuads + kFontQuadsBytes);
    if ((kRenderFlags(app) & 2) != 0)
    {
        const u32 answer = graphics::stateAnswer(app, u32(0x2bf), u32(0));
        return int32_t(answer);
    }
    return drawn;
}

namespace
{

/* ---- The 3D card's font ---- */

/* 0x4d1390's: the text scale set to `scale` (a float's bits), the one before
 * back.  Where the fonts are scaled to the screen, a character's size is the
 * screen's width over 320 -- the small font below a scale of 1 --, else the
 * scale itself. */
u32 scaleSet(App* app, u32 scale)
{
    const u32 before = kTextScale(app);
    kTextScale.set(app, scale);
    if (kScaledToScreen(app) != 0)
    {
        kFont.set(app, int32_t(scale) < 0x3f800000 ? 1 : 0);
        kCharacterSize.set(app, float(fp::mul(Float(nfs::s32(kScreenWidth(app))), Float(kScreenScale(app)))));
    }
    else
        kCharacterSizeBits.set(app, scale);
    return before;
}

/* 0x4d1540's, 0x4d1590's: character `c`'s height (less one) and its offset
 * down in the font, times a character's size, whole pixels toward 0. */
int32_t characterHeightOf(App* app, uint8_t c)
{
    const u32 i = u32(c) + (u32(kFont(app)) << 5) * 7;
    const Float height = Float(nfs::s16(byteAt(app, 0x83fde0 + i)));
    return chopped<int32_t>(fp::mul(height, Float(kCharacterSize(app))));
}

int32_t characterDropOf(App* app, uint8_t c)
{
    const u32 i = u32(c) + (u32(kFont(app)) << 5) * 7;
    const Float drop = Float(nfs::s16(int8_t(byteAt(app, 0x83fa60 + i))));
    return chopped<int32_t>(fp::mul(drop, Float(kCharacterSize(app))));
}

/* 0x4d06f0's: a character of the fonts: its quad, unless it is a space, or
 * it is only measured, or it would be no pixel wide or high -- its corners
 * and their texture's, in its colour, queued on its font's list.  x, the
 * code's argument on the stack, moves to the quad's left edge (kept here as
 * the float it stores there).  How far the next character goes. */
Width drawnCharacter(App* app, const Character& ch)
{
    const int64_t number = nfs::s32(ch.number);
    if (number % kCharacters != 0 && ch.measured == 0)
    {
        const FontTexture texture = kFontTextures(app, kFont(app));
        const Float perWidth = fp::div(Float(1.0), Float(nfs::s32(texture.width)));
        const Float width = Float(nfs::s32(ch.width));
        const float widthF = float(width);
        const Float size = Float(kCharacterSize(app));
        const Float wide = fp::mul(width, size);
        const Float height = Float(nfs::s32(ch.height));
        const float heightF = float(height);
        const Float high = fp::mul(height, size);
        const Float offsetX = fp::mul(Float(nfs::s16(kOffsetX(app, int32_t(ch.number)))), size);
        const Float perHeight = fp::div(Float(1.0), Float(nfs::s32(texture.height)));
        const float y = float(Float(nfs::s32(ch.y)));
        const Float offsetY = fp::mul(size, Float(nfs::s16(kOffsetY(app, int32_t(ch.number)))));
        const float textureX = float(Float(nfs::s32(ch.textureX)));
        const float textureY = float(Float(nfs::s32(ch.textureY)));
        const float wideF = float(wide);
        const Float left = fp::add(offsetX, Float(ch.x));
        const float highF = float(high);
        const float leftF = float(left);
        const int32_t leftPixel = chopped<int32_t>(left);
        const float top = float(fp::add(offsetY, Float(y)));
        const Float right = fp::add(left, Float(wideF));
        const float perWidthF = float(perWidth);
        const float rightF = float(right);
        const int32_t rightPixel = chopped<int32_t>(right);
        const float perHeightF = float(perHeight);
        if (leftPixel != rightPixel)
        {
            const int32_t topPixel = chopped<int32_t>(Float(top));
            const Float bottom = fp::add(Float(top), Float(highF));
            const float bottomF = float(bottom);
            if (topPixel != chopped<int32_t>(bottom))
            {
                // Four vertices from the font's list: 0 the top left, 1 the
                // top right, 2 the bottom right, 3 the bottom left.
                const u32 list = fontList(app);
                Taken q[4];
                for (Taken& t : q)
                    t = nextQuad(app, list);
                const u32 p0 = q[0].vertex, p1 = q[1].vertex, p2 = q[2].vertex, p3 = q[3].vertex;
                setWord(app, p3 + kVertexColour, ch.colour);
                setWord(app, p2 + kVertexColour, word(app, p3 + kVertexColour));
                setWord(app, p1 + kVertexColour, word(app, p2 + kVertexColour));
                setWord(app, p0 + kVertexColour, word(app, p1 + kVertexColour));
                setWord(app, p3 + kVertexX, bitsOf(leftF));
                setFloat(app, p0 + kVertexX, float(Float(floatAt(app, p3 + kVertexX))));
                setWord(app, p2 + kVertexX, bitsOf(rightF));
                setFloat(app, p1 + kVertexX, float(Float(floatAt(app, p2 + kVertexX))));
                setWord(app, p1 + kVertexY, bitsOf(top));
                setFloat(app, p0 + kVertexY, float(Float(floatAt(app, p1 + kVertexY))));
                setWord(app, p3 + kVertexY, bitsOf(bottomF));
                const float bottomAgain = floatAt(app, p3 + kVertexY);
                const Float u0 = fp::mul(Float(textureX), Float(perWidthF));
                setFloat(app, p2 + kVertexY, float(Float(bottomAgain)));
                setFloat(app, p3 + kVertexU, float(u0));
                const Float textureRight = fp::add(Float(textureX), Float(widthF));
                const float u0Again = floatAt(app, p3 + kVertexU);
                const Float u1 = fp::mul(Float(perWidthF), textureRight);
                setFloat(app, p0 + kVertexU, float(Float(u0Again)));
                setFloat(app, p2 + kVertexU, float(u1));
                const float u1Again = floatAt(app, p2 + kVertexU);
                const Float v0 = fp::mul(Float(textureY), Float(perHeightF));
                setFloat(app, p1 + kVertexU, float(Float(u1Again)));
                setFloat(app, p1 + kVertexV, float(v0));
                setFloat(app, p0 + kVertexV, float(Float(floatAt(app, p1 + kVertexV))));
                const Float v1 = fp::mul(fp::add(Float(textureY), Float(heightF)), Float(perHeightF));
                setFloat(app, p3 + kVertexV, float(v1));
                setFloat(app, p2 + kVertexV, float(Float(floatAt(app, p3 + kVertexV))));
                queued(app, fontList(app), q[0].number, q[1].number, q[2].number, q[3].number);
            }
        }
    }
    const nfs::s16 advance = kAdvance(app, int32_t(ch.number));
    return Width{fp::mul(Float(advance), Float(kCharacterSize(app)))};
}

/* A text's bytes, wherever they are: a string of the game's memory by its host pointer, or the host's own. */
using Bytes = const uint8_t*;

Bytes bytesOf(App* app, u32 text)
{
    return reinterpret_cast<Bytes>(placeOf(app, text));
}

/* The byte before a text's, which the code reads as an empty text's last character: the game's byte there
 * for a text in its memory, 0 for one of the host's. */
uint8_t byteBefore(App* app, Bytes text)
{
    const uintptr_t base = uintptr_t(&app->getMemory<uint8_t>(0)), at = uintptr_t(text);
    // A text of the settings block (a name, an address typed): the block's byte before it.
    const uintptr_t block = uintptr_t(&gameSettings(app));
    if (at >= block && at - block < sizeof(GameSettings))
        return at > block ? text[-1] : 0;
    return at > base && at - base <= 0xffffffffu ? text[-1] : 0;
}

Width measured(App* app, Bytes text);

/* 0x4d1480's: text `text` measured, and its last character's own width past
 * where the next would go. */
Width measuredWithOverhang(App* app, Bytes text)
{
    const Width m = measured(app, text);
    const float width = float(m.value);
    const std::size_t n = std::strlen(reinterpret_cast<const char*>(text));
    const uint8_t last = n != 0 ? text[n - 1] : byteBefore(app, text);
    const uint8_t i = uint8_t(uint8_t(uint32_t(uint8_t(kFont(app))) * kCharacters) + uint8_t(last - 0x20));
    const int32_t advance = kAdvance(app, i);
    const int32_t overhang = int32_t(kGlyphWidth(app, i)) + kOffsetX(app, i) - advance;
    return Width{fp::add(fp::mul(Float(nfs::s32(overhang)), Float(kCharacterSize(app))), Float(width))};
}

/* 0x4d1000's: text `text` at x, y in the font's colour, opaque -- its last
 * character no further right than the screen's edge -- or only measured.
 * How wide. */
Width drawnText(App* app, Bytes text, int32_t x, int32_t y)
{
    const u32 colour = kTextColour(app) | 0xff000000;
    float place = float(Float(nfs::s32(x)));
    float start = place;
    if (kMeasuring(app) == 0)
    {
        const Width w = measuredWithOverhang(app, text);
        const float width = float(w.value);
        const Float end = fp::add(Float(place), Float(width));
        const float screen = float(Float(nfs::s32(kScreenWidth(app))));
        if ((fp::compare(end, Float(screen)) & 0x100) == 0)
        {
            // Past the edge: moved back to end a pixel short of it.
            place = float(fp::add(fp::sub(Float(screen), Float(width)), Float(kMinusOne(app))));
            start = place;
        }
    }
    const u32 font = (u32(kFont(app)) << 5) * 7;
    for (Bytes p = text; *p != 0; ++p)
    {
        const u32 n = u32(*p) - 0x20 + font;
        const int32_t measuring = kMeasuring(app);
        const Character ch{n, kTextureX(app, int32_t(n)), kTextureY(app, int32_t(n)), place, y,
                           kGlyphWidth(app, int32_t(n)), kGlyphHeight(app, int32_t(n)) + 1, colour, measuring};
        const Width advance = drawnCharacter(app, ch);
        place = float(fp::add(advance.value, Float(place)));
    }
    return Width{fp::sub(Float(place), Float(start))};
}

/* 0x4d1430's: how wide text `text` is, in whole pixels. */
Width measured(App* app, Bytes text)
{
    const int32_t was = kMeasuring(app);
    kMeasuring.set(app, 1);
    const Width w = drawnText(app, text, 0, 0);
    const int32_t whole = chopped<int32_t>(w.value);
    kMeasuring.set(app, was);
    return Width{Float(nfs::s32(whole))};
}

/* ---- The menus' text ---- */

}  // namespace

/* The typed cores of those that leave a value on the x87's stack (port_text.h): the value back. */

double textScaleSet(App* app, u32 scale)
{
    const u32 before = scaleSet(app, scale);
    float was;
    std::memcpy(&was, &before, sizeof was);
    return Float(was);  // fld dword
}

Width textMeasured(App* app, u32 text)
{
    return measured(app, bytesOf(app, text));
}

Width textMeasuredWithOverhang(App* app, u32 text)
{
    return measuredWithOverhang(app, bytesOf(app, text));
}

Width textDrawn(App* app, u32 text, int32_t x, int32_t y)
{
    return drawnText(app, bytesOf(app, text), x, y);
}

namespace
{

/* 0x452020's: how wide text `text` is in font `font`: on the 640 wide screen
 * of the menus when the 3D card draws them, else as the 2D screens draw it;
 * 5 for none. */
int32_t textWidthOf(App* app, Bytes text, u32 font)
{
    if (text == nullptr)
        return 5;
    kScreenFont.set(app, font);
    if (kInRace(app) != 0)
    {
        const Width m = measured(app, text);
        const Float wide = fp::mul(m.value, Float(kMenuWidth(app)));
        return chopped<int32_t>(fp::div(wide, Float(nfs::s32(kScreenWidth(app)))));
    }
    return draw2d::host::screenText(app, reinterpret_cast<const char*>(text), 0, 0, 1);
}

/* The port's: how far a pause screen's text goes down on a screen narrower
 * than 4:3.  Its size follows the width there (the HUD's 4:3 that fits, the
 * port's HUD scale change) while the screen's 480 rows stretch over the whole
 * height, so a line comes out lower than its row and would sit at the top of
 * its button: it goes down by half of what it lacks, a capital's height times
 * the stretch over the 4:3 one, less one.  0 on any other screen. */
int32_t narrowTextDrop(App* app)
{
    const Rectangle view = screenViewport(app);
    if (view.width <= 0 || view.width * 3 >= view.height * 4)
        return 0;
    const float stretch = float(view.height) * 4.0f / (float(view.width) * 3.0f);
    return int32_t(float(characterHeightOf(app, 'A')) * (stretch - 1.0f) * 0.5f + 0.5f);
}

/* textCentredIn's box (menus' rows), the height 0 for none; the row of the first text drawn in it (a
 * shadow a row lower keeps its row's difference). */
int32_t s_centredTop = 0, s_centredHeight = 0, s_centredRow = 0;
bool s_centredRowSeen = false;

/* Where a pause screen's text at menu row `y` stands on the screen: at the row, lowered on a
 * narrow screen -- or, a box given (textCentredIn), a capital's middle at the box's. */
int32_t pauseTextTop(App* app, int32_t y)
{
    const int32_t drop = narrowTextDrop(app);
    if (drop == 0 || s_centredHeight <= 0)
        return onScreenY(app, y) + drop;
    if (!s_centredRowSeen)
    {
        s_centredRow = y;
        s_centredRowSeen = true;
    }
    const int32_t middle = (onScreenY(app, s_centredTop) + onScreenY(app, s_centredTop + s_centredHeight)) / 2;
    return middle - characterDropOf(app, 'A') - characterHeightOf(app, 'A') / 2 + onScreenY(app, y)
         - onScreenY(app, s_centredRow);
}

/* 0x451590's: text `text` at x, y of the menus' screen: by the 3D card's
 * font at its place on the screen's own in a race's pause screens, the fonts
 * drawn at once -- by the 2D screens' otherwise. */
int32_t textAtOf(App* app, Bytes text, int32_t x, int32_t y)
{
    if (kInRace(app) != 0)
    {
        drawnText(app, text, onScreenX(app, x), pauseTextTop(app, y));
        return host::fontsDrawn(app);
    }
    return draw2d::host::screenText(app, reinterpret_cast<const char*>(text), x, y, 0);
}

/* 0x452190's: text `text` (none: nothing) in font `font` at x, y -- its right
 * there with alignment 1 or 4, its middle with 2 or 5; past 2 with a shadow
 * in colour 8 a pixel down and right first -- in `colour`. */
int32_t textDrawnOf(App* app, Bytes text, int32_t x, int32_t y, u32 font, int32_t align, u32 colour)
{
    if (text == nullptr)
        return 0;
    kScreenFont.set(app, font);
    if (align == 1 || align == 4 || align == 2 || align == 5)
    {
        const int32_t w = textWidthOf(app, text, font);
        const int32_t by = align == 1 || align == 4 ? w : (w - (w >> 31)) >> 1;
        x = int32_t(u32(x) - u32(by));
    }
    if (align > 2)
    {
        textColourSet(app, 8);
        textAtOf(app, text, int32_t(u32(x) + 1), int32_t(u32(y) + 1));
    }
    textColourSet(app, colour);
    return textAtOf(app, text, x, y);
}

}  // namespace

int32_t menuTextWidth(App* app, u32 text, u32 font)
{
    return textWidthOf(app, text != 0 ? bytesOf(app, text) : nullptr, font);
}

/* 0x4513c0's: the menus' text's colour: the 3D card's font's in a race's
 * pause screens, the 2D screens' otherwise. */
void textColourSet(App* app, u32 colour)
{
    (kInRace(app) != 0 ? kTextColour : kScreenTextColour).set(app, colour);
}

int32_t menuTextDrawn(App* app, u32 text, int32_t x, int32_t y, u32 font, int32_t align,
                     u32 colour)
{
    return textDrawnOf(app, text != 0 ? bytesOf(app, text) : nullptr, x, y, font, align, colour);
}

namespace
{

/* 0x451500's: the mouse read -- its buttons to [buttons], x to [x], y to
 * [y], the wheel to [wheel] -- x and y put on the menus' 640 by 480 screen in
 * a race's pause screens. */
int32_t menuMouseRead(App* app, u32 buttons, u32 x, u32 y, u32 wheel)
{
    const u32 read = controls::mouseRead(app, buttons, x, y, wheel);
    u32 r = read;
    if (kInRace(app) != 0)
    {
        setWord(app, x, u32(onMenuX(app, int32_t(word(app, x)))));
        r = u32(onMenuY(app, int32_t(word(app, y))));
        setWord(app, y, r);
    }
    return int32_t(r);
}

/* ---- A text in a box ---- */

/* 0x451b50's: the next word of the text at `from` into `to`: a line's end
 * (\r and what follows it), a run of spaces and tabs, or the characters up
 * to a space, a tab, a line's end or the text's -- its tabs then shown as
 * three spaces.  How much of the text it took.  `to` holds a C string (what
 * follows its 0 is not part of it). */
int32_t wordTaken(App* app, Bytes from, std::string& to)
{
    int32_t n = 0;
    to.clear();
    const uint8_t first = from[0];
    if (first == 0xd)
    {
        to += char(0xd);
        if (from[1] != 0)
            to += char(from[1]);
        n = 2;
    }
    else if (first == 0x20 || first == 9)
    {
        for (uint8_t c; (c = from[n]) == 0x20 || c == 9; ++n)
            to += char(c);
    }
    else if (first != 0)
    {
        for (uint8_t c; (c = from[n]) != 0 && c != 0x20 && c != 9 && c != 0xd && c != 0xa; ++n)
            to += char(c);
    }
    // Each tab of the word turned into the box's three spaces.
    const char* const tab = &app->getMemory<char>(kTabText.at);
    for (std::size_t at; (at = to.find('\t')) != std::string::npos;)
        to.replace(at, 1, tab);
    return n;
}

/* What 0x451cd0 is handed: the text's bytes (null for none); where the widest line, the height and the
 * lines go (null for nowhere). */
struct Wrap
{
    Bytes text;
    u32 font, colour;
    int32_t x, y;
    int32_t width;
    int32_t* widest;
    int32_t* height;
    int32_t* lines;
    int32_t measureOnly;
    int32_t count, first;
};

/* 0x451cd0's: a text wrapped into a box a word at a time, each line drawn by
 * the 2D screens' font at its size [0x559450], 14 of it a line -- in a race's
 * pause screens only measured, as one line.  The line so far and the word
 * taken are the host's.  What it gives: y as it moved down a line for each line drawn. */
int32_t wrappedOf(App* app, Wrap b)
{
    if (b.widest != nullptr)
        *b.widest = 5;
    if (b.height != nullptr)
        *b.height = chopped<int32_t>(fp::mul(Float(kScreenTextSize(app)), Float(kScreenLineHeight(app))));
    kScreenFont.set(app, b.font);
    if (b.text == nullptr)
        return b.y;
    if (kInRace(app) != 0)
    {
        if (b.widest == nullptr)
            return b.y;
        const Width w = measuredWithOverhang(app, b.text);
        *b.widest = chopped<int32_t>(w.value);
        return b.y;
    }
    std::string line, word;
    const auto drawLine = [&](u32 shown) {
        draw2d::host::turnedText(app, line.c_str(), b.x, b.y, bitsOf(kScreenTextSize(app)), int32_t(shown),
                                 b.colour + kScreenTextShade(app));
    };
    int32_t widest = 0, lines = 0;
    bool drawn = b.first <= 0 && int32_t(u32(b.first) + u32(b.count)) > 0;
    bool measuredLine = false;
    int32_t lastWidth = 0;
    Bytes cursor = b.text;
    for (;;)
    {
        if (*cursor == 0)
            break;
        const int32_t taken = wordTaken(app, cursor, word);
        bool newLine = false;
        if (!word.empty() && uint8_t(word[0]) == 0xd)
        {
            newLine = true;
            word.clear();  // its first character 0: nothing of it
        }
        const std::size_t end = line.size();
        line += word;
        int32_t w = draw2d::host::screenText(app, line.c_str(), 0, 0, 1);
        lastWidth = chopped<int32_t>(fp::mul(Float(nfs::s32(w)), Float(kScreenTextSize(app))));
        measuredLine = true;
        if (b.width < lastWidth || newLine)
        {
            const bool tooWide = lastWidth > b.width;
            if (tooWide)
            {
                // The word goes to the next line: this one without it.
                line.resize(end);
                w = draw2d::host::screenText(app, line.c_str(), 0, 0, 1);
                if (w > widest)
                    widest = w;
            }
            if (b.measureOnly == 0 && drawn)
                drawLine(0);
            ++lines;
            if (drawn)
            {
                const Float down = fp::mul(Float(kScreenTextSize(app)), Float(kScreenLineHeight(app)));
                b.y = chopped<int32_t>(fp::add(down, Float(nfs::s32(b.y))));
            }
            drawn = lines >= b.first && int32_t(u32(b.first) + u32(b.count)) > lines;
            line.clear();
            if (tooWide)
            {
                const uint8_t c = word.empty() ? 0 : uint8_t(word[0]);
                if (c != 0x20 && c != 9)
                    line = word;
            }
        }
        cursor += taken;
    }
    if (b.height != nullptr)
    {
        const u32 linesHeight = u32(lines + 1) * 14;
        *b.height = chopped<int32_t>(fp::mul(Float(nfs::s32(linesHeight)), Float(kScreenTextSize(app))));
    }
    if (b.widest != nullptr)
        *b.widest = widest;
    if (b.measureOnly == 0 && drawn)
        drawLine(u32(b.measureOnly));
    if (lines == 0 && b.widest != nullptr)
    {
        // Its local of the width, which an empty text leaves unset: 0.
        *b.widest = measuredLine ? lastWidth : 0;
    }
    if (b.lines != nullptr)
        *b.lines = lines + 1;
    return b.y;
}

/* ---- The menus' key ---- */

/* 0x451840's: the scan code of a menu key -- the arrows, Enter, Escape --,
 * 0 for another; 0x4518c0's the other way. */
u32 scanCodeOf(u32 key)
{
    switch (key)
    {
    case 0x4800: return 0x48;
    case 0x5000: return 0x50;
    case 0x4b00: return 0x4b;
    case 0x4d00: return 0x4d;
    case kEnter: return 0x1c;
    case kEscape: return 1;
    default: return 0;
    }
}

u32 keyOf(u32 scanCode)
{
    switch (scanCode)
    {
    case 0x48: return 0x4800;
    case 0x50: return 0x5000;
    case 0x4b: return 0x4b00;
    case 0x4d: return 0x4d00;
    case 0x1c: return kEnter;
    case 1: return kEscape;
    default: return 0;
    }
}

// port: a button was held as the pause opened: the click it ends in is none (host::clicksForgotten).
bool s_heldFromBefore = false;

/* 0x49c000's: the mouse as a menu key: a button clicked Enter (the left) or
 * nothing (another), the click taken; the wheel up and down. */
int32_t mouseKey(App* app)
{
    menuMouseRead(app, kMouseButtons, kMouseX, kMouseY, kMouseWheel);
    if (kMouseOn(app) == 0)
        return 0;
    const uint8_t buttons = kMouseClickButtons(app);
    if ((buttons & 0xf) != 0)
    {
        kMouseClick.set(app, 0);
        if (s_heldFromBefore)
        {
            s_heldFromBefore = false;
            return 0;
        }
        return (buttons & 1) != 0 ? int32_t(kEnter) : 0;
    }
    if ((kMouseHeld(app) & 0xf) == 0)
        s_heldFromBefore = false;
    const int32_t wheel = kMouseWheelTurn(app);
    return wheel == 0 ? 0 : wheel > 0 ? 0x4800 : 0x5000;
}

/* Whether key `key` is held down (os::window::keyDown). */
bool keyHeld(App* app, u32 key)
{
    NFS2_USE(app);
    return os::window::keyDown(key);
}

/* Whether `key` is one the phone's keyboard types into a line, a character or a backspace.  Each is a press of
 * its own however soon it comes: the same one twice running is a doubled letter or two taken back, not a key
 * held, and the menus' wait before a held key repeats is not for it. */
bool typedOnPhone(u32 key)
{
    return (key == 8 || (key >= 0x20 && key <= 0xff)) && os::window::phoneKeyboardUp();
}

/* The keys queued thrown away. */
void keysFlushed(App* app)
{
    for (u32 r = 1; r != 0;)
    {
        r = frontend::glue::nextKey(app);
    }
}

}  // namespace

/* 0x451960's: the menus' key now -- the mouse's, else the keyboard's, else
 * (every 40 ticks) the joystick's -- as a key and its scan code, each made
 * from the other where only one came; Enter's click played.  With `repeating`
 * a key held repeats after 45 ticks every 15, and Enter or Escape still held
 * from the last time gives none, the keys queued thrown away.  What the phone's keyboard
 * types does not wait (the port's own, typedOnPhone). */
int32_t menuKeyOf(App* app, u32 repeating)
{
    return host::menuKey(app, repeating);
}

int32_t host::menuKey(App* app, u32 repeating)
{
    // The game's Alt+P first (0x451810), a picture of the screen: not the port's.
    const int32_t mouse = mouseKey(app);
    u32 keyWord = u32(mouse);  // the key and its scan code in the high half
    kKeyFromMouse.set(app, 1);
    if (keyWord == 0)
    {
        kKeyFromMouse.set(app, 0);
        keyWord = frontend::glue::nextKey(app);
    }
    if (keyWord == 0 && kClock(app) > kJoystickNext(app))
        kJoystickNext.set(app, int32_t(u32(kClock(app)) + 0x28));  // 0x451700 then: no joystick in this build
    u32 scanCode = u32(int32_t(keyWord) >> 16), key = keyWord & 0xffff;
    if ((scanCode == 0x1a && key == 0x1b) || (scanCode == 0xe && key == 0x7f))
        scanCode = key = 0;
    if (key != 0 && scanCode == 0)
        scanCode = scanCodeOf(key);
    if (scanCode != 0 && key == 0)
        key = keyOf(scanCode);
    if (key != 0)
    {
        // 0x449a60 (native_decompiled.cpp's resetMenuHelp): the help line cleared for the key -- no item,
        // no text, none until the pointer moves from where it is now.
        kHelpItem.set(app, 0xffffffff);
        kHelpText.set(app, 0);
        kHelpLastX.set(app, word(app, kMouseX));
        kHelpNeedsMove.set(app, 1);
        kHelpLastY.set(app, word(app, kMouseY));
    }
    kKey.set(app, key);
    kKeyScanCode.set(app, scanCode);
    if (key != 0)
        kLastKey.set(app, key);
    // The menu click as C++.
    if (key == kEnter)
    {
        playMenuEffectOf(app, 1, 0x7f);
    }
    if (repeating != 0 && kHeldKey(app) != 0)
    {
        for (const u32 held : {kEnter, kEscape})
        {
            if (kHeldKey(app) != held)
                continue;
            bool flush = key == held;
            if (!flush)
            {
                const bool down = keyHeld(app, held);
                flush = down;
            }
            if (flush)
            {
                keysFlushed(app);
                return 0;
            }
        }
        if (key == kHeldKey(app) && !typedOnPhone(key))
        {
            if (kClock(app) < kRepeatFirst(app) || kClock(app) <= kRepeatNext(app))
                return 0;
            kRepeatNext.set(app, int32_t(u32(kClock(app)) + 0xf));
            return int32_t(key);
        }
    }
    kHeldKey.set(app, key);
    const u32 first = u32(kClock(app)) + 0x2d;
    kRepeatFirst.set(app, int32_t(first));
    kRepeatNext.set(app, int32_t(first + 0xf));
    if (key != 0)
    {
        frontend::glue::resetAttractTimer(app);
    }
    return int32_t(key);
}

/* 0x452100's: the 2D screens' font, `font`. */
void selectFontOf(App* app, u32 font)
{
    kScreenFont.set(app, font);
}

/* 0x4d1400's: the text scale kept; the scale. */
u32 keepTextScaleOf(App* app)
{
    kKeptTextScale.set(app, kTextScale(app));
    return kKeptTextScale(app);
}

/* 0x4d1410's: the text scale kept put back. */
void restoreTextScaleOf(App* app)
{
    scaleSet(app, kKeptTextScale(app));
}

/* 0x49bcd0's: the next free vertex of list `list`: its number to `numberAt`, its address to `vertexAt`,
 * as the game's code orders the writes (the number, the list, the address); the address. */
u32 quadTaken(App* app, u32 list, u32* vertexAt, u32* numberAt)
{
    const u32 n = word(app, list + kListNextVertex);
    *numberAt = n;
    setWord(app, list + kListNextVertex, n - 1);
    const u32 vertex = list + kListVertices + (n << 5);
    *vertexAt = vertex;
    return vertex;
}

int32_t quadQueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d)
{
    return queued(app, list, a, b, c, d);
}

int32_t quadUnqueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d)
{
    return unqueued(app, list, a, b, c, d);
}

int32_t quadsFlushed(App* app, u32 list)
{
    return quadsDrawn(app, list);
}

/* 0x451b20's: no key held. */
void host::resetMenuKey(App* app)
{
    kRepeatFirst.set(app, 0);
    kRepeatNone.set(app, 0xffffffff);
    kHeldKey.set(app, 0);
}

/* 0x452110's: the menus' end: nothing to do. */
void host::menusEnd(App*)
{
}

/* The cores of 0x4d1540, 0x4d1590 and 0x4beb80 for the menus' code (port_text.h). */
int32_t characterHeight(App* app, u32 character)
{
    return characterHeightOf(app, uint8_t(character));
}

int32_t characterDrop(App* app, u32 character)
{
    return characterDropOf(app, uint8_t(character));
}

u32 viewportOf(App* app, u32 leftAt, u32 topAt, u32 widthAt, u32 heightAt)
{
    const Rectangle r = screenViewport(app);
    setWord(app, leftAt, u32(r.left));
    setWord(app, topAt, u32(r.top));
    setWord(app, widthAt, u32(r.width));
    setWord(app, heightAt, u32(r.height));
    return u32(r.height);
}

/* ---- The same as C++ for the menus' code (port_text.h, host) ---- */

namespace host
{

int32_t menuTextWidth(App* app, const char* text, u32 font)
{
    return textWidthOf(app, reinterpret_cast<Bytes>(text), font);
}

int32_t menuTextDrawn(App* app, const char* text, int32_t x, int32_t y, u32 font, int32_t align,
                     u32 colour)
{
    return textDrawnOf(app, reinterpret_cast<Bytes>(text), x, y, font, align, colour);
}

int32_t textDrawnAt(App* app, const char* text, int32_t x, int32_t y)
{
    return textAtOf(app, reinterpret_cast<Bytes>(text), x, y);
}

Width textMeasured(App* app, const char* text)
{
    return measured(app, reinterpret_cast<Bytes>(text));
}

Width textMeasuredWithOverhang(App* app, const char* text)
{
    return measuredWithOverhang(app, reinterpret_cast<Bytes>(text));
}

Width textDrawn(App* app, const char* text, int32_t x, int32_t y)
{
    return drawnText(app, reinterpret_cast<Bytes>(text), x, y);
}

Width characterDrawn(App* app, Character ch)
{
    return drawnCharacter(app, ch);
}

void textCentredIn(int32_t top, int32_t height)
{
    s_centredTop = top;
    s_centredHeight = height;
    s_centredRowSeen = false;
}

void dimmed(App* app, u32& shade)
{
    if (kInRace(app) != 0)
    {
        const double value = double(Float(fromBits(shade)));
        if ((fp::compare(Float(1.0), Float(value)) & 0x4100) == 0)
            shade = (fp::compare(Float(value), Float(kSixTenths(app))) & 0x100) != 0 ? kShadeLess(app) : kShadeMost(app);
        else
            shade = kShadeFull(app);
    }
    scaleSet(app, shade);
}

void mouseRead(App* app, u32 buttons, u32 x, u32 y, u32 wheel)
{
    menuMouseRead(app, buttons, x, y, wheel);
}

void clicksForgotten(App* app)
{
    kMouseClick.set(app, 0);
    s_heldFromBefore = (kMouseHeld(app) & 0xf) != 0;
}

void pointerFollowed(App* app)
{
    // The button held as the pause opened, let go before the menu's first turn: its click goes now, or a tap made
    // since would go with it.
    if (s_heldFromBefore && (kMouseHeld(app) & 0xf) == 0)
        clicksForgotten(app);
    if (word(app, kMouse) == 0 || (kMouseClickButtons(app) & 0xf) != 0)
        return;
    const u32 x = word(app, kMousePlaceX), y = word(app, kMousePlaceY);
    setWord(app, kMouseX, kInRace(app) != 0 ? u32(onMenuX(app, int32_t(x))) : x);
    setWord(app, kMouseY, kInRace(app) != 0 ? u32(onMenuY(app, int32_t(y))) : y);
}

int32_t quadQueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d)
{
    return queued(app, list, a, b, c, d);
}

int32_t quadUnqueued(App* app, u32 list, u32 a, u32 b, u32 c, u32 d)
{
    return unqueued(app, list, a, b, c, d);
}

void wrappedText(App* app, Box& b)
{
    const Wrap w{reinterpret_cast<Bytes>(b.text), b.font, b.colour, b.x, b.y, b.width, b.widest, b.height,
                 b.lines, b.measureOnly, b.count, b.first};
    const int32_t y = wrappedOf(app, w);
    b.y = y;
}

void wrappedBoxDrawn(App* app, const char* text, u32 font, u32 colour, int32_t x, int32_t y,
                       int32_t width, int32_t* widest, int32_t* height, int32_t* lines, int32_t measureOnly)
{
    Box b{text, font, colour, x, y, width, widest, height, lines, measureOnly, 0x400, 0};
    wrappedText(app, b);
}

void boxMeasured(App* app, const char* text, u32 font, int32_t width, int32_t* widest,
                 int32_t* height, int32_t* lines)
{
    Box b{text, font, 0, 0, 0, width, widest, height, lines, 1, 0x400, 0};
    wrappedText(app, b);
}

u32 viewport(App* app, int32_t& left, int32_t& top, int32_t& width, int32_t& height)
{
    const Rectangle r = screenViewport(app);
    left = r.left;
    top = r.top;
    width = r.width;
    height = r.height;
    return u32(r.height);
}

}  // namespace host

}  // namespace text
}  // namespace port
}  // namespace nfs3hp
