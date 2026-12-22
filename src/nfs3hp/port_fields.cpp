#include "game_settings.h"
#include "native_load_carmodels.h"
#include "port_fields.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "port_draw2d.h"
#include "port_text.h"
#include "os_window.h"
#include "native_ea_memory.h"
#include "native_frontend_cars.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_glue.h"
#include "native_frontend_menupointer.h"
#include "native_frontend_screen.h"
#include "native_load_cardb.h"
#include "crt.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_loop.h"
#include "native_frontend_menus.h"
#include "native_frontend_options.h"
#include "native_frontend_pause.h"
#include "native_frontend_showcase.h"
#include "native_frontend_appfiles.h"
#include "native_vertices.h"
#include "native_ea_formats.h"
#include "port_sound_effects.h"
#include "port_loop.h"
#include "port_shapes.h"
#include "native_graphics.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <type_traits>
#include <cstring>
#include <functional>
#include <string>

/* Each sum and product rounds as the x87 code rounds it: none fused. */
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

/* The menus' widgets that hold a value, rewritten (port_fields.h): the five
 * fields typed into, each drawn with its label and its value -- the line being
 * typed with its cursor (0x452220 on) while it is edited --, taking its keys,
 * laid out, its function told of a change, a value out of its range answered
 * by a dialog; the list of lines with its scroll bar and arrows; the sliders,
 * single and two-axis, their parts' places, values, art and the mouse on them;
 * the car's colours, a list of them opened under its swatch, and the car
 * records' colours (0x4397xx) and the colour wheel's from them.
 *
 * Each is a C++ function with its real parameters and its result -- what the
 * game's code leaves in eax where a caller reads it; the menus' handlers by ID
 * (menu_handlers_widgets.cpp) run them, and other files call them by name.
 * They call each other and the other parts' cores -- the port's 2D drawing,
 * text, shapes and menu effect, the menu loop's, the dialogs', the car
 * records', the pointer's, the runtime's, EA's, the render state -- as C++.
 * Their locals are C++'s; the few callees that still take the cells they
 * answer in only at an address of the game's memory are reached through the
 * adapters of "What still takes the game's memory", each naming the host
 * overload it waits for.  The items are menu_records.h's.
 *
 * The x87's arithmetic is the game's to the bit: each product and sum through
 * single precision, a value stored as a float where
 * the code stores one, the compares leaving the status word as the code's. */
namespace nfs3hp
{
// nfs3hp_main.cpp: whether a finger is what moves the game's pointer.
bool fingerDrivesPointer();

namespace port
{
namespace fields
{

namespace
{

using Float = nfs::Float;

/* What an fcom leaves in the status word (c3, c2 and c0 of the x87's), as fp::compare gives it. */
struct FpuStatus
{
    nfs::u16 word = 0;
    void set(const Float& a, const Float& b) { word = fp::compare(a, b); }
    bool c0() const { return (word & 0x100) != 0; }
    bool c3() const { return (word & 0x4000) != 0; }
};

/* ---- The game's records ---- */

// The items (menu_records.h): the head every widget has (its state +4: kGreyed, kNoKeys; its flags +5:
// kHasKeys while it is typed into, open or dragged), the car's colours, the fields, the list, the slider.
using menu::CarColoursItem;
using menu::CharFieldItem;
using menu::FloatFieldItem;
using menu::IntFieldItem;
using menu::ListBoxItem;
using menu::SliderItem;
using menu::SliderPart;
using menu::StringFieldItem;
using Item = menu::Item;

#pragma pack(push, 1)
/* colorwheel (native_frontend_menulists.cpp's widget; not in menu_records.h): its triangle's height and width,
 * the colour being chosen and the one to go back to (hue, saturation, value and a fourth), its player. */
struct ColourWheelItem
{
    NFS3HP_MENU_ITEM_HEAD
    int16_t height, width;    // 0x3c
    u32 colour[4];            // 0x40
    u32 saved[4];             // 0x50
    int32_t player;           // 0x60
    uint8_t tail[0xbc - 0x64];
};

/* obj3d (port_obj3d.cpp's widget; not in menu_records.h): only what the car's colours write of it, its
 * texture made stale (to be made again in the colour chosen). */
struct Object3dItem
{
    NFS3HP_MENU_ITEM_HEAD
    uint8_t unused3c[0xb3 - 0x3c];
    uint8_t textureStale;     // 0xb3
    uint8_t tail[0xbc - 0xb4];
};
#pragma pack(pop)
static_assert(sizeof(Object3dItem) == menu::kItemSize && offsetof(Object3dItem, textureStale) == 0xb3,
              "the 3D object");
static_assert(sizeof(ColourWheelItem) == menu::kItemSize && offsetof(ColourWheelItem, colour) == 0x40
                  && offsetof(ColourWheelItem, saved) == 0x50 && offsetof(ColourWheelItem, player) == 0x60,
              "the colour wheel");

/* ---- The game's variables ---- */

// The menus drawn over a race (its pause screens): by the 3D card's font.
constexpr Var<int32_t> kOverRace{0x559234};
// The menus' state bits (the second byte: 0x20 the 3D card's fonts drawn at
// once), the colour set's, the 2D screens sliding in.
constexpr Var<uint8_t> kMenuBits1{0x55eb2d}, kMenuBits3{0x55eb2f};
constexpr Var<int32_t> kScreensSliding{0x559c60};
// A car's record's colours: the chosen (a dword a player), how many less
// one, the colours (4 bytes each), the custom one (a player's).
constexpr u32 kChosenColours = 0x32c, kLastColour = 0x334, kColours = 0x338, kCustomColours = 0x378;
// The pointer.
constexpr Var<int32_t> kPointerX{0x55e5e4}, kPointerY{0x55e5e8};
// The cursor's colour: the 3D card's font's, the 2D screens'.
constexpr Var<u32> kCursorColour3d{0x561b38}, kCursorColour{0x559438};
// The 3D card's font: its colour, whether only measured, which font; its
// characters' metrics by number.
constexpr Var<u32> kTextColour{0x561b34};
constexpr Var<u32> kMeasuring{0x561b3c};
constexpr Var<uint8_t> kFont3d{0x840184};
constexpr u32 kGlyphWidth3d = 0x83fc40, kGlyphHeight3d = 0x83fe00, kTextureY3d = 0x83f700, kTextureX3d = 0x83f8c0;
// The 2D screens' font: which (0x24 the accented one), its colour, its
// texture, the nudge, its characters' squares.
constexpr Var<int32_t> kScreenFont{0x664650};
constexpr Var<u32> kScreenTextColour{0x559434}, kFontTexture{0x8b7624};
constexpr Var<int32_t> kNudge{0x563aa0};
constexpr u32 kGlyphU = 0x8b7858, kGlyphV = 0x8b774a, kGlyphWidth = 0x8b7966, kGlyphHeight = 0x8b763c;
// The 2D screens' quad (0x20 bytes a corner), its depth and w.
constexpr u32 kQuad = 0x563ab0;
constexpr Var<float> kScreenDepth{0x563aa8}, kScreenW{0x563aac};
constexpr u32 kNearDepth = 0x37800080, kNearW = 0x3f7fff00;
// The clip's bounds, compared as the floats' bits: w, left, bottom, top, right.
constexpr Var<int32_t> kClipFar{0x7d34f8}, kClipLeft{0x7d34fc}, kClipBottom{0x7d3500}, kClipTop{0x7d3504};
constexpr Var<int32_t> kClipRight{0x7d350c};
// A list's line's height.
constexpr Var<int32_t> kLineHeight{0x678a40};
// The dialog's text and its lines and buttons.
constexpr u32 kDialogText = 0x559894, kDialogLines = 0x559994, kDialogButtons = 0x55999c;
// Their constants: 1/65536 twice, 65536.
constexpr Var<double> kFixedUnit{0x539b7c}, kFixedUnit2{0x539b84}, kFixedScale{0x539b8c};

// The texts: "%s", "%d %s", "%d", the ranges', "_", "", "%.*f %s", "%.*f",
// "%f", "%.6f", "%s...", "Ag", "<%s>"; the arrows' shapes' names; the
// screens' items.
constexpr u32 kS = 0x539b0c, kDS = 0x539b10, kD = 0x539b18, kIntRange = 0x539b1c, kUnderline = 0x539b38;
constexpr u32 kNoName = 0x539b3c, kFS = 0x539b40, kF = 0x539b48, kFloatRange = 0x539b50, kScanF = 0x539b6c;
constexpr u32 kF6 = 0x539b70, kEllipsis = 0x539ab0, kAg = 0x53aba8;
constexpr u32 kMarked = 0x53abac, kPlain = 0x53abb4;
constexpr u32 kArrowName = 0x539ab8, kBoxName = 0x539ac0;
constexpr u32 kFirstCarItem = 0x539ac8, kSecondCarItem = 0x539adc, kColourEdit = 0x539af0;
constexpr u32 kNoCarText = 0x537690;

constexpr u32 kEnter = 0xd, kEscape = 0x1b, kBackspace = 8, kDelete = 0x5300;
constexpr u32 kUp = 0x4800, kDown = 0x5000, kLeft = 0x4b00, kRight = 0x4d00;

u32 word(App* app, u32 at)
{
    return app->getMemory<u32>(at);
}

void setWord(App* app, u32 at, u32 value)
{
    app->getMemory<u32>(at) = value;
}

int16_t half(App* app, u32 at)
{
    return app->getMemory<int16_t>(at);
}

void setHalf(App* app, u32 at, int32_t value)
{
    app->getMemory<uint16_t>(at) = uint16_t(value);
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

uint32_t bitsOf(float f)
{
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}

float fromBits(uint32_t b)
{
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}

/* fld and fstp of a float; fild and fstp of a dword. */
float viaX87(float f)
{
    return float(Float(f));
}

float ofInt(int32_t i)
{
    return float(Float(i));
}

/* A double's two words, as fstp qword leaves them on the stack. */
struct Words
{
    u32 lo, hi;
};

Words wordsOf(double d)
{
    uint64_t b;
    std::memcpy(&b, &d, 8);
    return {u32(b), u32(b >> 32)};
}

/* sar 0x1f, sub, sar 1: halved toward 0. */
int32_t halved(int32_t v)
{
    return int32_t(uint32_t(v) - uint32_t(v >> 31)) >> 1;
}

/* repne scasb's length of the text at `s`. */
u32 length(App* app, u32 s)
{
    u32 n = 0;
    while (byteAt(app, s + n) != 0)
        ++n;
    return n;
}

/* The menu loop's: whether `item` is on the screen shown. */
void shownNow(App* app, u32 item, u32& shown)
{
    shown = u32(frontend::loop::shownNow(app, item));
}

/* Whether the menus' pointer is in the box the pointer finds item `item` in (0x49c1f0, of its head's box). */
u32 pointerOnItem(App* app, u32 item)
{
    const Item& it = record<Item>(app, item);
    return frontend::glue::pointerInBoxOf(app, it.boxTop, it.boxLeft, it.boxWidth, it.boxHeight);
}

/* The dialog's text (kDialogText, the game's buffer) made by sprintf of `format` and its words. */
void dialogText(App* app, u32 format, std::initializer_list<u32> words)
{
    arena::Words more({});
    for (const u32 w : words)
        more.word[more.count++] = w;
    crt::sprintf(app, kDialogText, format, more);
}

/* A text sprintf makes of `format` and its words, on the host (to the byte what it writes). */
std::string formatted(App* app, u32 format, std::initializer_list<u32> words)
{
    arena::Words more({});
    for (const u32 w : words)
        more.word[more.count++] = w;
    return crt::host::format(app, format, more);
}

/* The dialog's question, its text at kDialogText: an OK. */
void question(App* app, u32& answer)
{
    answer = u32(frontend::dialogs::openQuestion(app, 2u, kDialogLines, 1u, kDialogButtons, 0u, 1u, 0u,
                                                   0u));
}

/* port_text's menuTextWidth (0x452020), menuTextDrawn (0x452190) and textDrawnAt (0x451590) of a text made
 * on the host. */
void textWidth(App* app, u32* result, const std::string& text, u32 font)
{
    const u32 width = u32(text::host::menuTextWidth(app, text.c_str(), font));
    if (result != nullptr)
        *result = width;
}

void textDrawn(App* app, u32* result, const std::string& text, int32_t x, int32_t y, u32 font,
               int32_t align, u32 colour)
{
    const u32 drawn = u32(text::host::menuTextDrawn(app, text.c_str(), x, y, font, align, colour));
    if (result != nullptr)
        *result = drawn;
}

void textAt(App* app, u32* result, const std::string& text, int32_t x, int32_t y)
{
    const u32 drawn = u32(text::host::textDrawnAt(app, text.c_str(), x, y));
    if (result != nullptr)
        *result = drawn;
}

/* The screen's viewport (0x4beb80, port_text's): its left, top, width and height. */
struct Viewport
{
    u32 left, top, width, height;
};

Viewport viewportNow(App* app)
{
    int32_t left, top, width, height;
    text::host::viewport(app, left, top, width, height);
    return {u32(left), u32(top), u32(width), u32(height)};
}

/* The runtime's sscanf (0x4f0548) of the text at `text` by `format` (one conversion of a dword: "%d", "%f")
 * into a word that is 0 before it: how many it read, the word. */
void scanned(App* app, u32 text, u32 format, u32& count, u32& value)
{
    u32 read = 0;
    count = crt::host::sscanf(app, arena::text(app, text), format, {&read});
    value = read;
}

/* The car records' .fec of car `car` (its record `record`) written: its path (0x12c bytes, as the code has
 * it) made by 0x43b680, written to by 0x43b4f0: 0x43b4f0's answer. */
void fecSaved(App* app, u32 car, u32 record, u32& written)
{
    char path[0x12c];
    load::host::fecPathOf(app, car, &path[0]);
    written = u32(load::host::fecWritten(app, static_cast<const char*>(path), record));
}

/* The 3D card's font's text box (0x4d1120, native_graphics' textBox) at x, y, `width` wide. */
void textBoxDrawn(App* app, int32_t x, int32_t y, float width)
{
    graphics::textBox(app, x, y, width);
}

/* The clipper's quad and triangle (native_vertices.h: quadClipped 0x4c12e0, triangleClipped 0x4c11b0), which
 * lay their frame at esp, under the return address's slot. */
template <auto Clip, typename... A>
void clippedAt(App* app, u32* result, A... corners)
{
    const u32 clipped = Clip(app, corners...);
    if (result != nullptr)
        *result = clipped;
}

/* The line's height (0x678a40) measured of "Ag" by the text's measure (0x4f0c90), which puts the text's
 * left, top and width to a word nothing reads. */
void lineHeightMeasured(App* app)
{
    u32 unread = 0;
    frontend::appfiles::host::textMeasure(app, arena::text(app, kAg), &unread, &unread, &unread,
                                      &app->getMemory<u32>(0x678a40u));
}

/* The colour red, green, blue (and 0xff) as hue, saturation and value (0x49c880, the car models'). */
void hsvOf(const uint8_t (&rgb)[4], u32 (&hsv)[3])
{
    const u32 colour[4] = {rgb[0], rgb[1], rgb[2], 0xff};
    u32 converted[4] = {};
    load::host::colourToHsv(colour, converted);
    for (u32 i = 0; i < 3; ++i)
        hsv[i] = converted[i];
}

/* The clip code of the corner at `at`: 0x10 behind the eye or past the far
 * clip, else 8 above the clip, 4 below, 1 left of it, 2 right of it.  Where
 * the code compared w alone, `farOnly`. */
uint8_t clipCode(App* app, u32 at, bool& farOnly)
{
    const int32_t w = int32_t(word(app, at + 0xc));
    farOnly = w < 0 || w >= kClipFar(app);
    if (farOnly)
        return 0x10;
    uint8_t code = 0;
    const int32_t y = int32_t(word(app, at + 4));
    if (y < 0 || y < kClipTop(app))
        code |= 8;
    else if (y > kClipBottom(app))
        code |= 4;
    const int32_t x = int32_t(word(app, at));
    if (x < 0 || x < kClipLeft(app))
        code |= 1;
    else if (x > kClipRight(app))
        code |= 2;
    return code;
}

/* The corners `count` of the quad marked. */
void markCorners(App* app, int count)
{
    for (int corner = 0; corner < count; ++corner)
    {
        bool farOnly;
        const u32 at = kQuad + 0x20 * u32(corner);
        setByte(app, at + 0x14, clipCode(app, at, farOnly));
    }
}

}  // namespace

/* ======== The car records' colours ======== */

namespace
{

int32_t colourBytes(App* app, u32 car, int32_t colour, int32_t player, uint8_t (&out)[4]);
int32_t colourRgb(App* app, u32 car, int32_t colour, int32_t player, u32 out0, u32 out1,
                 u32 out2, u32 out3);
void coloursRefreshed(App* app);

void carRecordOf(App* app, u32 car, u32& rec)
{
    rec = u32(load::recordAt(app, car));
}

/* 0x439760's: how many colours car `car` has, its custom one counted. */
int32_t colourCountOf(App* app, u32 car)
{
    u32 rec;
    carRecordOf(app, car, rec);
    return int32_t(word(app, rec + kLastColour) + 1);
}

/* 0x439780's: the number of its custom colour, its last. */
int32_t customColour(App* app, u32 car)
{
    const int32_t n = colourCountOf(app, car);

    return int32_t(u32(n) - 1);
}

/* 0x439790's: the colour player `player` chose for it, -1 for no player. */
int32_t chosenColourOf(App* app, u32 car, int32_t player)
{
    u32 rec;
    carRecordOf(app, car, rec);
    if (player == 0 || player == 1)
        return int32_t(word(app, rec + u32(player) * 4 + kChosenColours));
    return -1;
}

/* 0x439ab0's: text `n` of car `car`'s, "" past them or without its record. */
int32_t carTextAt(App* app, u32 car, int32_t n)
{
    u32 rec;
    carRecordOf(app, car, rec);
    if (rec == 0)
        return int32_t(kNoCarText);
    const int32_t last = int32_t(half(app, rec + 4)) - 1;
    if (n > last)
        return int32_t(kNoCarText);
    u32 text;
    text = u32(load::fecTextOf(app, rec + 4, u32(n)));
    return int32_t(text);
}

}  // namespace

/* The cores other files call: the ones above. */
int32_t colourCount(App* app, u32 car)
{
    return colourCountOf(app, car);
}

int32_t customColourOf(App* app, u32 car)
{
    return customColour(app, car);
}

int32_t chosenColour(App* app, u32 car, int32_t player)
{
    return chosenColourOf(app, car, player);
}

int32_t carTextOf(App* app, u32 car, int32_t n)
{
    return carTextAt(app, car, n);
}

namespace
{

/* 0x4397c0's: the name of colour `colour` (its text 0x1e on). */
int32_t colourName(App* app, u32 car, int32_t colour)
{
    return carTextAt(app, car, int32_t(u32(colour) + 0x1e));
}

/* 0x43b7f0's: car `car`'s record written to its .fec file (fecSaved): 0, or -1. */
int32_t colourSaved(App* app, u32 car)
{
    u32 rec, written;
    carRecordOf(app, car, rec);
    fecSaved(app, car, rec, written);
    return written == 0 ? 0 : -1;
}

}  // namespace

/* 0x4397d0's: player `player`'s colour of car `car` set to `colour`, the
 * record saved and the custom colours taken afresh: 0, or -1. */
int32_t colourSet(App* app, u32 car, int32_t player, int32_t colour)
{
    u32 rec;
    carRecordOf(app, car, rec);
    if (player != 0 && player != 1)
        return -1;
    setWord(app, rec + u32(player) * 4 + kChosenColours, u32(colour));
    const int32_t saved = colourSaved(app, car);
    coloursRefreshed(app);
    return saved == 0 ? 0 : -1;
}

namespace
{

/* 0x439810's: colour `colour` of car `car` -- its custom one, the player's,
 * for the last -- its four bytes to `out`: 0, or -1 past them (`out` not
 * written then). */
int32_t colourBytes(App* app, u32 car, int32_t colour, int32_t player, uint8_t (&out)[4])
{
    u32 rec;
    carRecordOf(app, car, rec);
    const int32_t count = colourCountOf(app, car);

    if (colour > count)
        return -1;
    u32 from;
    if (colour == int32_t(u32(count) - 1))
    {
        if (player < 0 || player > 1)
            return -1;
        from = rec + u32(player) * 4 + kCustomColours;
    }
    else
        from = rec + u32(colour) * 4 + kColours;
    for (u32 i = 0; i < 4; ++i)
        out[i] = byteAt(app, from + i);
    return 0;
}

/* The same, its four bytes to `out0` to `out3` in the game's memory. */
int32_t colourRgb(App* app, u32 car, int32_t colour, int32_t player, u32 out0, u32 out1,
                 u32 out2, u32 out3)
{
    uint8_t bytes[4];
    const int32_t taken = colourBytes(app, car, colour, player, bytes);
    if (taken == 0)
    {
        placeAt<uint8_t>(app, out0) = bytes[0];
        placeAt<uint8_t>(app, out1) = bytes[1];
        placeAt<uint8_t>(app, out2) = bytes[2];
        placeAt<uint8_t>(app, out3) = bytes[3];
    }
    return taken;
}

}  // namespace

int32_t carColourBytes(App* app, u32 car, int32_t colour, int32_t player, u32 out0, u32 out1,
                      u32 out2, u32 out3)
{
    return colourRgb(app, car, colour, player, out0, out1, out2, out3);
}

int32_t carColourBytes(App* app, u32 car, int32_t colour, int32_t player, uint8_t (&out)[4])
{
    return colourBytes(app, car, colour, player, out);
}

/* 0x4398c0's: player `player`'s custom colour of car `car` set, saved: 0 or
 * -1. */
int32_t customColourSet(App* app, u32 car, int32_t player, uint8_t b0, uint8_t b1, uint8_t b2,
                       uint8_t b3)
{
    u32 rec;
    carRecordOf(app, car, rec);
    if (player < 0 || player > 1)
        return -1;
    const u32 to = rec + u32(player) * 4 + kCustomColours;
    setByte(app, to, b0);
    setByte(app, to + 1, b1);
    setByte(app, to + 2, b2);
    setByte(app, to + 3, b3);
    const int32_t saved = colourSaved(app, car);

    if (saved != 0)
        return -1;
    coloursRefreshed(app);
    return 0;
}

namespace
{

/* 0x472360's: unless they are kept as they are, both players' cars' chosen
 * colours' bytes taken into the settings (0x6fd307 on, 0x6fd373 on) and the
 * settings saved. */
void coloursRefreshed(App* app)
{
    if (gameSettings(app).replayMode != 0)
        return;
    const int32_t c0 = chosenColourOf(app, gameSettings(app).players[0].car, 0);
    colourRgb(app, gameSettings(app).players[0].car, c0, 0, SETTINGS_ADDRESS(players[0].colour), SETTINGS_ADDRESS(players[0].colour[1]), SETTINGS_ADDRESS(players[0].colour[2]), SETTINGS_ADDRESS(players[0].colour[3]));
    const int32_t c1 = chosenColourOf(app, gameSettings(app).players[1].car, 1);
    colourRgb(app, gameSettings(app).players[1].car, c1, 1, SETTINGS_ADDRESS(players[1].colour), SETTINGS_ADDRESS(players[1].colour[1]), SETTINGS_ADDRESS(players[1].colour[2]), SETTINGS_ADDRESS(players[1].colour[3]));
    frontend::raceloading::tuningForPlayers(app);
}

}  // namespace

/* 0x472360's, for the callers (native_frontend_menuresults, native_frontend_netsession) that read no result. */
void customColoursRefreshed(App* app)
{
    coloursRefreshed(app);
}

namespace
{

/* 0x43dbe0's: the colour wheel `item`'s colours (hue, saturation, value and
 * 0xff, twice) from its player's car's custom colour (its player is 0 or 1,
 * wheelGiven's: the bytes are always there), turned by 0x49c880 (hsvOf). */
void wheelFromCar(App* app, u32 item)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return;
    const int32_t player = record<ColourWheelItem>(app, item).player;
    const u32 car = player == 0 ? gameSettings(app).players[0].car : gameSettings(app).players[1].car;
    const int32_t colour = customColour(app, car);
    uint8_t rgb[4] = {};
    colourBytes(app, car, colour, player, rgb);
    u32 hsv[3];
    hsvOf(rgb, hsv);
    ColourWheelItem& w = record<ColourWheelItem>(app, item);
    for (u32 i = 0; i < 3; ++i)
    {
        w.colour[i] = hsv[i];
        w.saved[i] = hsv[i];
    }
    w.colour[3] = 0xff;
    w.saved[3] = 0xff;
}

/* 0x43dd50's: the colour wheel `item` given to player `player`, its colours
 * taken from the car, the item changed and held. */
void wheelGiven(App* app, u32 item, int32_t player)
{
    u32 shown, selected;
    shownNow(app, item, shown);
    if (shown == 0)
        return;
    record<ColourWheelItem>(app, item).player = player;
    wheelFromCar(app, item);
    selected = u32(loop::selectItemOf(app, item));
    ColourWheelItem& w = record<ColourWheelItem>(app, item);
    w.flags = uint8_t(uint8_t(w.flags & 0xeb) | menu::kHasKeys);
}

}  // namespace

/* ======== A field's text and cursor ======== */

namespace
{

/* 0x4513e0's: the cursor's colour, the 3D card's font's over a race. */
void cursorColourSet(App* app, u32 colour)
{
    (kOverRace(app) != 0 ? kCursorColour3d : kCursorColour).set(app, colour);
}

/* 0x4d11f0's cursor: a quad (0x4d1120) at x, y in the 3D card's font, of
 * `shape` (its float the stack's word). */
void cursor3d(App* app, float x, int32_t y, int32_t shape)
{
    const int32_t whole = chopped<int32_t>(Float(x));
    textBoxDrawn(app, whole, y, ofInt(shape));
}

/* 0x4d11f0's: text `text` in the 3D card's font at x, y, the cursor before
 * character `cursor` where `show` -- of `shape` --: how wide. */
int32_t cursorText3d(App* app, const std::string& text, int32_t x, int32_t y, int32_t cursor,
                    int32_t shape, u32 show)
{
    const u32 colour = kTextColour(app) | 0xff000000;
    float place = ofInt(x);
    int32_t i = 0;
    for (const char* s = text.c_str();; ++s, ++i)
    {
        const uint8_t c = uint8_t(*s);
        if (c == 0)
            break;
        const uint8_t index = uint8_t(c - 0x20 + uint8_t(kFont3d(app) * 0xe0));
        const u32 width = byteAt(app, kGlyphWidth3d + index);
        if (i == cursor && show != 0)
            cursor3d(app, place, y, shape);
        const text::Width advance = text::host::characterDrawn(
            app,
            text::Character{index, int32_t(byteAt(app, kTextureX3d + index)), int32_t(byteAt(app, kTextureY3d + index)),
                            place, y, int32_t(width), int32_t(byteAt(app, kGlyphHeight3d + index)) + 1, colour,
                            int32_t(kMeasuring(app))});
        place = float(fp::add(Float(advance.value), Float(place)));
    }
    if (i == cursor && show != 0)
        cursor3d(app, place, y, shape);
    return chopped<int32_t>(fp::sub(Float(place), Float(x)));
}

/* 0x4da560's: the 2D screens' cursor, a quad at x, y as high as the font's
 * characters and `width` wide, `left` its left side's colour and `right` its
 * right's. */
int32_t cursorDrawn(App* app, int32_t x, int32_t y, int32_t width, u32 left, u32 right)
{
    if (kOverRace(app) != 0)
        return x;
    const int32_t font = kScreenFont(app);
    const int32_t size = font == 0x24 ? 0x20 : font == 0x10 ? 0x1c : font == 0xd ? 0x18 : 0x10;
    // The corners: 0 at x, y, 1 right of it, 2 below that, 3 below 0.
    setFloat(app, kQuad + 0x68, viaX87(kScreenDepth(app)));
    setFloat(app, kQuad + 0x6c, viaX87(kScreenW(app)));
    setWord(app, kQuad + 0x70, left);
    setWord(app, kQuad + 0x10, left);
    setFloat(app, kQuad + 0x48, viaX87(floatAt(app, kQuad + 0x68)));
    setFloat(app, kQuad + 0x4c, viaX87(floatAt(app, kQuad + 0x6c)));
    setFloat(app, kQuad + 0x60, ofInt(x));
    setFloat(app, kQuad + 0x24, ofInt(y));
    const float depth = viaX87(floatAt(app, kQuad + 0x48)), w = viaX87(floatAt(app, kQuad + 0x4c));
    const float left0 = viaX87(floatAt(app, kQuad + 0x60)), top = viaX87(floatAt(app, kQuad + 0x24));
    setFloat(app, kQuad + 0x28, depth);
    setFloat(app, kQuad + 0x2c, w);
    setWord(app, kQuad + 0x50, right);
    setWord(app, kQuad + 0x30, right);
    setFloat(app, kQuad + 0, left0);
    setFloat(app, kQuad + 4, top);
    setWord(app, kQuad + 8, word(app, kQuad + 0x28));
    setFloat(app, kQuad + 0xc, viaX87(floatAt(app, kQuad + 0x2c)));
    const float right0 = float(fp::add(Float(nfs::s32(width)), Float(left0)));
    const float bottom = float(fp::add(Float(top), Float(nfs::s32(size))));
    setFloat(app, kQuad + 0x40, right0);
    setFloat(app, kQuad + 0x64, bottom);
    setWord(app, kQuad + 0x20, word(app, kQuad + 0x40));
    setFloat(app, kQuad + 0x44, bottom);
    graphics::sendState(app, u32(1), u32(0));
    markCorners(app, 4);
    clippedAt<vertices::quadClipped>(app, nullptr, kQuad, kQuad + 0x20, kQuad + 0x40, kQuad + 0x60);
    for (const u32 colour : {0x70u, 0x10u, 0x50u, 0x30u})
        setWord(app, kQuad + colour, 0xffffffff);
    return -1;
}

/* 0x4da8c0's: text `text` on a 2D screen at x, y (`measure`: measured only),
 * the cursor before character `cursor` where `show`, `width` wide: how
 * wide; 0 over a race. */
int32_t cursorText(App* app, const std::string& text, int32_t x, int32_t y, u32 measure,
                  int32_t cursor, int32_t width, u32 show)
{
    if (kOverRace(app) != 0)
    {
        kNudge.set(app, 0);
        return 0;
    }
    const u32 colour = kScreenTextColour(app) | 0xff000000;
    const u32 cursorColour = kCursorColour(app) | 0xff000000;
    u32 advance;
    graphics::sendState(app, u32(1), kFontTexture(app));
    int32_t place = x, i = 0;
    for (const char* s = text.c_str();; ++s, ++i)
    {
        const uint8_t c = uint8_t(*s);
        if (c == 0)
            break;
        u32 index;
        if (kScreenFont(app) == 0x24)
        {
            index = u32(draw2d::host::accented(app, u32(c)));
        }
        else
            index = u32(c) - 0x20;
        const u32 w = byteAt(app, kGlyphWidth + index);
        if (i == cursor && show != 0)
            cursorDrawn(app, place, y, width, cursorColour, cursorColour);
        advance = u32(draw2d::host::screenCharacter(app, int32_t(byteAt(app, kGlyphU + index)),
                                                   int32_t(byteAt(app, kGlyphV + index)), place, y, int32_t(w),
                                                   int32_t(byteAt(app, kGlyphHeight + index)), colour, measure));
        place = int32_t(u32(place) + advance);
    }
    if (i == cursor && show != 0)
        cursorDrawn(app, place, y, width, cursorColour, cursorColour);
    kNudge.set(app, 0);
    return int32_t(u32(place) - u32(x));
}

/* 0x4515e0's: a field's text at x, y of the menus' screen with its cursor
 * before character `cursor` (`width` wide, where `show`): by the 3D card's
 * font at its place on the screen's own over a race -- the fonts drawn at
 * once where the menus ask --, by the 2D screens' otherwise. */
int32_t fieldText(App* app, const std::string& text, int32_t x, int32_t y, int32_t cursor,
                 int32_t width, u32 show)
{
    if (kOverRace(app) != 0)
    {
        u32 sx, sy;
        sx = u32(text::screenX(app, u32(x)));
        sy = u32(text::screenY(app, u32(y)));
        const int32_t drawn = cursorText3d(app, text, int32_t(sx), int32_t(sy), cursor, width, show);

        if ((kMenuBits1(app) & 0x20) == 0)
            return drawn;
        u32 f;
        f = u32(text::host::fontsDrawn(app));
        return int32_t(f);
    }
    return cursorText(app, text, x, y, 0, cursor, width, show);
}

/* 0x452220's: a field's line `text` in font `font` at x, y -- its right
 * there with alignment 1 or 4, its middle with 2 or 5; past 2 with a shadow
 * in colour 8 first -- in `colour`, its cursor before character `cursor`,
 * `width` wide and in `cursorColour`, where `show`. */
int32_t fieldLine(App* app, const std::string& text, int32_t x, int32_t y, u32 font, int32_t align,
                 u32 colour, int32_t cursor, int32_t width, u32 cursorColour, u32 show)
{
    text::selectFontOf(app, font);
    if (align == 1 || align == 4 || align == 2 || align == 5)
    {
        u32 lineWidth;
        textWidth(app, &lineWidth, text, font);
        x = int32_t(u32(x) - u32(align == 1 || align == 4 ? int32_t(lineWidth) : halved(int32_t(lineWidth))));
    }
    if (align > 2)
    {
        text::textColourSet(app, 8);
        textAt(app, nullptr, text, int32_t(u32(x) + 1), int32_t(u32(y) + 1));
    }
    cursorColourSet(app, cursorColour);
    text::textColourSet(app, colour);
    return fieldText(app, text, x, y, cursor, width, show);
}

}  // namespace

/* ======== The car's colours (carclrselect) ======== */

namespace
{

CarColoursItem& colourList(App* app, u32 item)
{
    return record<CarColoursItem>(app, item);
}

/* 0x4569a0's: the list's width: its widest colour's name, or "custom...",
 * and the swatch's.  The last width measured. */
int32_t listWidth(App* app, u32 item)
{
    u32 customName, measured;  // measured: the last width measured
    // "custom..." (line 0x2b), edx 0x12 as the code has it there (only a line past the language's reads it).
    customName = u32(text::host::lineText(app, 0x2b, 0x12u));
    const std::string custom = formatted(app, kEllipsis, {customName});
    textWidth(app, &measured, custom, 0x12);
    colourList(app, item).boxWidth = int16_t(measured);
    for (int32_t i = 0; i < colourList(app, item).count; ++i)
    {
        const int32_t name = colourName(app, placeAt<u32>(app, colourList(app, item).car), i);
        measured = u32(text::host::menuTextWidth(app, arena::text(app, u32(name)), 0x12u));
        if (int32_t(measured) > colourList(app, item).boxWidth)
            colourList(app, item).boxWidth = int16_t(measured);
    }
    colourList(app, item).boxWidth = int16_t(colourList(app, item).boxWidth + 0x2d);
    return int32_t(measured);
}

/* A colour's bytes as 0x439810 (colourBytes) leaves them where its caller reads them after it: where it
 * writes none (a colour past the car's: -1) the caller's frame's bytes are read as they are -- in practice
 * what the caller's last call left there, its frame lying where the last one's did (the lists are refreshed
 * one after another, their lines drawn in a row): `last`, kept by the caller, 0 before the first. */
int32_t colourBytesOrLast(App* app, u32 car, int32_t colour, int32_t player, uint8_t (&last)[4])
{
    uint8_t bytes[4];
    const int32_t taken = colourBytes(app, car, colour, player, bytes);
    if (taken == 0)
        for (int i = 0; i < 4; ++i)
            last[i] = bytes[i];
    return taken;
}

}  // namespace

/* 0x456a20's: the list's player's car, its colours, the chosen one's (its
 * alpha 0xff). */
int32_t listRefreshed(App* app, u32 item)
{
    // The chosen colour's bytes: red, green, blue and a fourth (colourBytesOrLast).
    static uint8_t chosenBytes[4] = {};
    if (item == 0)
        return 0;
    const int32_t player = colourList(app, item).player != 0 ? 1 : 0;
    const u32 car = player != 0 ? SETTINGS_ADDRESS(players[1].car) : SETTINGS_ADDRESS(players[0].car);
    u32 rec;
    carRecordOf(app, gameSettings(app).players[player].car, rec);
    if (rec == 0)
        return 0;
    colourList(app, item).car = car;
    colourList(app, item).shownCar = int32_t(gameSettings(app).players[player].car);
    const int32_t chosen = chosenColourOf(app, gameSettings(app).players[player].car, player);

    colourList(app, item).chosen = chosen;
    colourList(app, item).highlighted = chosen;
    colourBytesOrLast(app, gameSettings(app).players[player].car, chosen, player, chosenBytes);
    const int32_t count = colourCountOf(app, placeAt<u32>(app, colourList(app, item).car));

    colourList(app, item).count = count;
    colourList(app, item).colour = 0xffu << 24 | u32(chosenBytes[0]) << 16 | u32(chosenBytes[1]) << 8 | chosenBytes[2];
    return chosenBytes[2];
}

namespace
{

/* 0x4d8aa0's: a frame around the rectangle in `colour`. */
void framed(App* app, u32 x, u32 y, u32 width, u32 height, u32 colour)
{
    draw2d::host::outline(app, int32_t(x), int32_t(y), int32_t(width), int32_t(height),
                                         colour);
}

/* 0x456b50's: colour `colour`'s line of the list at x, y -- its swatch first
 * where `swatch` (framed lit where `lit`) --: its name, "custom..." for the
 * custom one. */
void colourLine(App* app, u32 item, int32_t colour, int32_t x, int32_t y, u32 lit,
                u32 swatch)
{
    // The swatch's bytes (colourBytesOrLast).
    static uint8_t swatchBytes[4] = {};
    u32 textColour;
    if (swatch != 0)
    {
        colourBytesOrLast(app, placeAt<u32>(app, colourList(app, item).car), colour, colourList(app, item).player,
                               swatchBytes);
        const u32 argb = 0xff000000 | u32(swatchBytes[0]) << 16 | u32(swatchBytes[1]) << 8 | swatchBytes[2];
        draw2d::host::filled(app, x, int32_t(u32(y) + 1), 0x10, 0xd, argb);
        framed(app, u32(x), u32(y) + 1, 0x10, 0xc, lit != 0 ? 0xffffe440 : 0xff7b8ab5);
        x += 0x13;
        textColour = lit != 0 ? 0xffe440 : 0xff649dfd;
    }
    else
    {
        u32 keysTaken;
        keysTaken = u32(loop::keysTaken(app));
        textColour = keysTaken != 0 ? 0x4a96 : 0xffe440;
    }
    if ((kMenuBits3(app) & 0x40) != 0)
        return;
    const u32 car = placeAt<u32>(app, colourList(app, item).car);
    const int32_t custom = customColour(app, car);
    u32 name;
    if (custom == colour)
    {
        if (swatch != 0)
        {
            name = u32(text::host::lineText(app, 0x2b, textColour));
            // "custom...", made by sprintf for the text's code.
            const std::string text = formatted(app, kEllipsis, {name});
            textDrawn(app, nullptr, text, x, y, 0x12, 0, textColour);
            return;
        }
        name = u32(text::host::lineText(app, 0x2b, u32(x)));
    }
    else
    {
        const int32_t n = colourName(app, car, colour);
        name = u32(n);
    }
    text::host::menuTextDrawn(app, arena::text(app, name), x, y, 0x12u, 0, textColour);
}

}  // namespace

/* 0x456ce0's: the car's colours: the chosen one's line beside the arrow,
 * shut; open, the colours' box -- the one under the pointer lit where `hot`
 * --, the arrow and its box, the label. */
int32_t listDrawn(App* app, u32 item, u32 hot)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    if (colourList(app, item).car == 0)
        return 0;
    if (colourList(app, item).open != 0)
        colourList(app, item).flags |= menu::kHasKeys;
    else
        colourList(app, item).flags &= uint8_t(~menu::kHasKeys);
    if (colourList(app, item).shownCar != int32_t(placeAt<u32>(app, colourList(app, item).car)))
        listRefreshed(app, item);
    if (hot != 0)
    {
        if (colourList(app, item).open != 0)
        {
            if (pointerOnItem(app, item) != 0)
            {
                u32 pointedLine;
                pointedLine = u32(frontend::menupointer::pointerListLine(app, int32_t(colourList(app, item).boxTop),
                                                              0x10));
                const int32_t line = int32_t(pointedLine);
                if (line >= 0 && line < colourList(app, item).count && line != colourList(app, item).highlighted)
                    colourList(app, item).highlighted = line;
            }
            const CarColoursItem& l = colourList(app, item);
            const uint32_t colours[4] = {0xa0000040, 0xa0000040, 0xd0222222, 0xd0222222};
            draw2d::host::drawFieldBox(app, int32_t(l.boxLeft), int32_t(l.boxTop),
                                                    int32_t(l.boxWidth), int32_t(l.boxHeight),
                                                    static_cast<const uint32_t*>(colours));
            int16_t lineY = int16_t(colourList(app, item).boxTop + 5);
            const int16_t lineX = int16_t(colourList(app, item).boxLeft + 0xf);
            for (int32_t i = 0; i < colourList(app, item).count; ++i)
            {
                colourLine(app, item, i, lineX, lineY,
                                i == colourList(app, item).highlighted ? 1 : 0, 1);
                lineY = int16_t(lineY + 0x10);
            }
            const int32_t x = colourList(app, item).x, y = colourList(app, item).y;
            shapes::host::drawShape(app, int32_t(colourList(app, item).arrow), x, y + 0xd);
            shapes::host::drawShape(app, int32_t(colourList(app, item).box), x + 0xc, y);
            text::host::menuTextDrawn(app, arena::text(app, colourList(app, item).label),
                                                int32_t(colourList(app, item).boxLeft) + 0xf, y - 1, 0x12u, 0, 0xffe440u);
        }
        else
        {
            const int32_t x = colourList(app, item).x, y = colourList(app, item).y;
            shapes::host::drawShape(app, int32_t(colourList(app, item).arrow), x, y + 0xd);
        }
    }
    if (colourList(app, item).open == 0 && kScreensSliding(app) == 0)
        colourLine(app, item, colourList(app, item).chosen,
                       int32_t(colourList(app, item).x) + 0x19, colourList(app, item).y, 0, 0);
    return 0;
}

/* 0x456ea0's: the list shown: shut, its shapes found, its colours taken. */
int32_t colourListShownOf(App* app, u32 item)
{
    u32 shown, arrowShape, boxShape;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    colourList(app, item).open = 0;
    arrowShape = u32(shapes::host::shapeNamed(app, arena::text(app, kArrowName)));
    colourList(app, item).arrow = int16_t(arrowShape);
    boxShape = u32(shapes::host::shapeNamed(app, arena::text(app, kBoxName)));
    CarColoursItem& l = colourList(app, item);
    l.chosen = 0;
    l.count = 0;
    l.car = 0;
    l.colour = 0;
    l.box = int16_t(boxShape);
    l.highlighted = 0;
    listRefreshed(app, item);
    return listWidth(app, item);
}

namespace
{

/* 0x456f10's: the pointer put on the lit line. */
int32_t pointedAtColour(App* app, u32 item)
{
    const CarColoursItem& l = colourList(app, item);
    const u32 y = (u32(l.highlighted) << 4) + u32(int32_t(l.boxTop)) + 0x10;
    const u32 x = u32(halved(l.boxWidth) + l.boxLeft);
    u32 pointerSet;
    pointerSet = u32(frontend::screen::setPointer(app, x, y));
    return int32_t(pointerSet);
}

/* 0x456f50's, 0x456f70's: the list opened (the chosen one lit) or shut. */
int32_t listOpened(App* app, u32 item, int16_t open)
{
    colourList(app, item).open = open;
    colourList(app, item).highlighted = colourList(app, item).chosen;
    return listLaidOut(app, item);
}

/* 0x456f90's: the lit colour chosen: set for the car and saved, the list
 * shut; its player's 3D car on the screen told to change. */
void colourChosen(App* app, u32 item)
{
    CarColoursItem& l = colourList(app, item);
    const bool changed = l.chosen != l.highlighted;
    l.chosen = l.highlighted;
    l.open = 0;
    colourSet(app, placeAt<u32>(app, l.car), l.player, l.highlighted);
    listLaidOut(app, item);
    if (!changed)
        return;
    u32 car, menu;
    if (colourList(app, item).player == 0)
    {
        menu = u32(loop::currentMenuOf(app));
        car = u32(frontend::menus::findItem(app, menu, kFirstCarItem));
        if (car != 0)
            record<Object3dItem>(app, car).textureStale = 1;
    }
    if (colourList(app, item).player == 1)
    {
        menu = u32(loop::currentMenuOf(app));
        car = u32(frontend::menus::findItem(app, menu, kSecondCarItem));
        if (car != 0)
            record<Object3dItem>(app, car).textureStale = 1;
    }
}

}  // namespace

/* 0x457030's: a key on the car's colours: Enter or right opens them; open,
 * up and down light the line before or after, Enter or left chooses the line
 * under the pointer (the custom one opening the colour wheel), Escape -- or
 * Enter off the box -- shuts them.  2 for a key taken. */
int32_t listKey(App* app, u32 item, u32 keyWord)
{
    const uint16_t key = uint16_t(keyWord);
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    if (colourList(app, item).car == 0)
        return 0;
    const auto click = [&] { playMenuEffectOf(app, 1, 0x7f); };
    const auto shut = [&]() -> int32_t {
        click();
        listOpened(app, item, 0);
        return 2;
    };
    if (colourList(app, item).open == 0)
    {
        if (key != kEnter && key != kRight)
            return 0;
        listOpened(app, item, 1);
        click();
        return 2;
    }
    if (key == kUp || key == kDown)
    {
        int32_t line = colourList(app, item).highlighted + (key == kUp ? -1 : 1);
        if (line < 0)
            line = 0;
        else if (line > colourList(app, item).count - 1)
            line = colourList(app, item).count - 1;
        colourList(app, item).highlighted = line;
        pointedAtColour(app, item);
        click();
        return 2;
    }
    if (key == kEscape)
        return shut();
    if (key != kEnter && key != kLeft)
        return 0;
    if (pointerOnItem(app, item) == 0)
        return shut();
    click();
    colourChosen(app, item);
    const int32_t custom = customColour(app, placeAt<u32>(app, colourList(app, item).car));

    if (custom != colourList(app, item).highlighted)
        return 2;
    u32 menu, wheel;
    menu = u32(loop::currentMenuOf(app));
    wheel = u32(frontend::menus::findItem(app, menu, kColourEdit));
    if (wheel != 0)
        wheelGiven(app, wheel, colourList(app, item).player);
    return 2;
}

/* 0x4571e0's: the box the pointer finds the list in: its colours' open, the
 * arrow's shut.  The answer is the box's top (read by nobody). */
int32_t listLaidOut(App* app, u32 item)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    int16_t boxTop;
    if (colourList(app, item).open != 0)
    {
        listWidth(app, item);
        CarColoursItem& l = colourList(app, item);
        l.boxHeight = int16_t((u32(uint16_t(l.count)) << 4) + 5);
        l.boxLeft = int16_t(u32(uint16_t(l.x)) + 0x30);
        boxTop = int16_t(u32(uint16_t(l.y)) + 0x11);
    }
    else
    {
        CarColoursItem& l = colourList(app, item);
        l.boxHeight = 0x1b;
        l.boxWidth = 0x1e;
        l.boxLeft = int16_t(u32(uint16_t(l.x)) - 0xa);
        boxTop = int16_t(u32(uint16_t(l.y)));
    }
    colourList(app, item).boxTop = boxTop;
    return int32_t(boxTop);
}

/* ======== The fields typed into ======== */

namespace
{

/* 0x457ae0's: key `key` typed into the field's line `typed`, `size` bytes,
 * at the cursor (the word at `cursor`): a digit, or a dot (none where
 * `noDots`, one only), kept to the room a sign and its ending leave; a minus
 * first; Backspace or Delete clears it.  2 for a key taken, 0 else. */
int32_t keyTyped(App* app, u32 typed, int32_t size, u32 cursor, u32 keyWord, u32 noDots)
{
    const uint16_t key = uint16_t(keyWord);
    const uint8_t c = uint8_t(keyWord);
    const int32_t at0 = int32_t(word(app, cursor));
    if (at0 < 0 || size <= at0)
        setWord(app, cursor, 0);
    const bool digit = key >= '0' && key <= '9';
    if (key == kBackspace || key == kDelete)
    {
        setWord(app, cursor, 0);
        crt::memset(app, typed, u32(0), u32(size));
        return 2;
    }
    if (key == '-')
    {
        if (word(app, cursor) != 0)
            return 2;
        setByte(app, typed, c);
        setWord(app, cursor, word(app, cursor) + 1);
        if (size - 1 <= int32_t(word(app, cursor)))
            setWord(app, cursor, u32(size - 2));
        return 2;
    }
    if (!digit && key != '.')
        return 0;
    if (key == '.' && noDots != 0)
        return 2;
    bool dot = false;
    for (int32_t i = 0; i < size; ++i)
        if (byteAt(app, typed + u32(i)) == '.')
            dot = true;
    if (key == '.' && dot)
        return 2;
    int32_t room = byteAt(app, typed) == '-' ? 2 : 3;
    if (key == '.' || dot)
        ++room;
    const int32_t limit = size - room;
    if (int32_t(word(app, cursor)) <= limit)
        setByte(app, typed + word(app, cursor), c);
    const int32_t next = int32_t(word(app, cursor) + 1);
    setWord(app, cursor, u32(next));
    if (limit < next)
        setWord(app, cursor, u32(limit));
    return 2;
}

/* What a field's draw shares: its label, the place its value goes. */
struct Labelled
{
    int32_t x, y;
    u32 colour, labelWidth;
};

/* Every field's label (+0x3c), editing word (+0x40), as an edint's. */
static_assert(offsetof(IntFieldItem, label) == offsetof(CharFieldItem, label)
                  && offsetof(IntFieldItem, label) == offsetof(FloatFieldItem, label)
                  && offsetof(IntFieldItem, label) == offsetof(StringFieldItem, label),
              "every field's label at 0x3c");
static_assert(offsetof(IntFieldItem, editing) == offsetof(CharFieldItem, editing)
                  && offsetof(IntFieldItem, editing) == offsetof(FloatFieldItem, editing)
                  && offsetof(IntFieldItem, editing) == offsetof(StringFieldItem, editing),
              "every field's editing word at 0x40");

u32 labelOf(App* app, u32 item)
{
    return record<IntFieldItem>(app, item).label;
}

/* The label's width an edint's, edchar's, edfloat's or edfixed's draw finds without a label: its code
 * reads the frame's word ([ebp-0x10]) it writes the label's width to as it is.  That word lies at the
 * same place for each of these draws (the menu loop draws the screen's items from one call, and they
 * share their frame), so what it holds there is what the last of them wrote -- the label's width of the
 * field drawn before, as fields are drawn in a row: kept here, 0 before the first.  (No field of the
 * game's menus is without a label: each has its "text".) */
u32 lastFieldLabelWidth = 0;

/* The field drawn up to its value: the font, the label (its width, or lastFieldLabelWidth's without
 * one).  `shown` is false when the item is not on the screen. */
void labelled(App* app, u32 item, u32 hot, bool& shown, Labelled& l)
{
    u32 onScreen;
    shownNow(app, item, onScreen);
    shown = onScreen != 0;
    if (!shown)
        return;
    const Item& it = record<Item>(app, item);
    l.colour = hot != 0 ? 0xffe440 : 0xff649dfd;
    l.x = it.x;
    l.y = it.y;
    text::selectFontOf(app, 0x12u);
    const u32 label = labelOf(app, item);
    if (label != 0)
    {
        lastFieldLabelWidth = u32(text::host::menuTextWidth(app, arena::text(app, label), 0x12u));
        text::host::menuTextDrawn(app, arena::text(app, label), l.x, l.y, 0x12u, 0, l.colour);
    }
    l.labelWidth = lastFieldLabelWidth;
}

/* A field's line being typed (the text at `typed`, the item's), its cursor at `cursor`. */
void typedLine(App* app, u32 typed, const Labelled& l, int32_t cursor)
{
    const std::string text = formatted(app, kS, {typed});
    fieldLine(app, text, int32_t(u32(l.x) + l.labelWidth), l.y, 0x12, 0, 0x800000, cursor, 3,
                        0x800000, 1);
}

/* A field's value, made by sprintf, drawn. */
void valueLine(App* app, const std::string& text, const Labelled& l)
{
    textDrawn(app, nullptr, text, int32_t(u32(l.x) + l.labelWidth), l.y, 0x12, 0, l.colour);
}

/* A field's unit's name, its value's format's last word: 0 for none. */
u32 unitOf(uint8_t shown, u32 unit, u32 units)
{
    return shown == 1 && unit != 0 ? unit : shown == 2 && units != 0 ? units : 0;
}

}  // namespace

/* 0x457c40's, 0x458480's: an edint's, an edchar's drawing. */
int32_t intDrawn(App* app, u32 item, u32 hot)
{
    bool shown;
    Labelled l;
    labelled(app, item, hot, shown, l);
    if (!shown)
        return 0;
    const IntFieldItem& f = record<IntFieldItem>(app, item);
    if (f.value == 0)
        return 0;
    if (f.editing == 1)
        {
        typedLine(app, item + offsetof(IntFieldItem, typed), l, f.cursor);
        return 0;
    }
    const u32 value = word(app, f.value);
    const u32 unit = unitOf(f.unitsShown, f.unit, f.units);
    valueLine(app, unit != 0 ? formatted(app, kDS, {value, unit}) : formatted(app, kD, {value}), l);
    return 0;
}

int32_t charDrawn(App* app, u32 item, u32 hot)
{
    bool shown;
    Labelled l;
    labelled(app, item, hot, shown, l);
    if (!shown)
        return 0;
    const CharFieldItem& f = record<CharFieldItem>(app, item);
    if (f.value == 0)
        return 0;
    if (f.editing == 1)
        {
        typedLine(app, item + offsetof(CharFieldItem, typed), l, f.cursor);
        return 0;
    }
    const u32 value = byteAt(app, f.value);
    const u32 unit = unitOf(f.unitsShown, f.unit, f.units);
    valueLine(app, unit != 0 ? formatted(app, kDS, {value, unit}) : formatted(app, kD, {value}), l);
    return 0;
}

/* 0x458940's, 0x458e30's: an edfloat's, an edfixed's: its value with its
 * decimals (1 to 6, else 6) as a double. */
int32_t floatDrawn(App* app, u32 item, u32 hot, bool fixed)
{
    bool shown;
    Labelled l;
    labelled(app, item, hot, shown, l);
    if (!shown)
        return 0;
    const FloatFieldItem& f = record<FloatFieldItem>(app, item);
    if (f.value == 0)
        return 0;
    if (f.editing == 1)
        {
        typedLine(app, item + offsetof(FloatFieldItem, typed), l, f.cursor);
        return 0;
    }
    const u32 decimals = f.decimals > 0 && f.decimals <= 6 ? u32(f.decimals) : 6;
    const u32 unit = unitOf(f.unitsShown, f.unit, f.units);
    const Float value = fixed ? fp::mul(Float(nfs::s32(word(app, f.value))), Float(kFixedUnit(app)))
                              : Float(floatAt(app, f.value));
    const Words d = wordsOf(double(value));
    valueLine(app,
                   unit != 0 ? formatted(app, kFS, {decimals, d.lo, d.hi, unit})
                             : formatted(app, kF, {decimals, d.lo, d.hi}),
                   l);
    return 0;
}

namespace
{

/* The range messages: the dialog's text written, the question put. */
int32_t asked(App* app, u32 format, std::initializer_list<u32> words)
{
    u32 answer;
    dialogText(app, format, words);
    question(app, answer);
    return int32_t(answer);
}

/* What the key handlers share: Enter starts typing (the line at `typed` cleared, the cursor at `cursor` at
 * its start, the field held) where the field has a value. */
int32_t typingStarted(App* app, u32 item, u32 typed, u32 size, u32 cursor)
{
    record<IntFieldItem>(app, item).editing = 1;
    setWord(app, cursor, 0);
    crt::memset(app, typed, u32(0), u32(size));
    record<Item>(app, item).flags |= menu::kHasKeys;
    return 2;
}

/* A field's function told of its change, the item handed: called through its ID (menu_handlers.h).  None
 * is known: a field's function (an edint's +0x6c, an edstring's +0x50, an edchar's +0x60, an edfloat's and
 * an edfixed's +0x74) is its template's, 0 -- no .MNU keyword fills it, and the binds that would (0x458080,
 * 0x458910, 0x458e00, 0x459320) have no caller in nfs3.exe's code or the port's.  (The registers the
 * game's call hands besides no handler takes.) */
void told(App* app, u32 function, u32 item)
{
    if (function == 0)
        return;
    menu::onFieldChanged(app, function, item);
}

}  // namespace

/* 0x457e30's: a key on an edint.  The number typed is read by sscanf ("%d") into a word that is 0
 * first (scanned). */
int32_t intKey(App* app, u32 item, u32 keyWord)
{
    const uint16_t key = uint16_t(keyWord);
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    const u32 typed = item + offsetof(IntFieldItem, typed), cursor = item + offsetof(IntFieldItem, cursor);
    const uint16_t editing = uint16_t(record<IntFieldItem>(app, item).editing);
    if (editing == 0)
    {
        if (key != kEnter || record<IntFieldItem>(app, item).value == 0)
            return 0;
        return typingStarted(app, item, typed, 0xc, cursor);
    }
    if (editing != 1)
        return 0;
    if (key == kEnter)
    {
        record<IntFieldItem>(app, item).editing = 0;
        record<IntFieldItem>(app, item).cursor = 0;
        u32 n, value;
        scanned(app, typed, kD, n, value);
        const IntFieldItem& f = record<IntFieldItem>(app, item);
        if (f.checked == 1)
        {
            const int32_t v = int32_t(value);
            if (v < f.least || v > f.most)
            {
                asked(app, kIntRange, {u32(f.least), u32(f.most)});
                n = 0;
            }
        }
        if (n == 1)
        {
            setWord(app, record<IntFieldItem>(app, item).value, value);
            told(app, record<IntFieldItem>(app, item).changed, item);
        }
        record<IntFieldItem>(app, item).flags &= uint8_t(~menu::kHasKeys);
        return 2;
    }
    if (key == kEscape)
    {
        record<IntFieldItem>(app, item).editing = 0;
        record<IntFieldItem>(app, item).flags &= uint8_t(~menu::kHasKeys);
        record<IntFieldItem>(app, item).cursor = 0;
        return 2;
    }
    keyTyped(app, typed, 0xc, cursor, u32(int32_t(int16_t(key))), 1);
    return 2;
}

/* 0x458690's: a key on an edchar.  The number typed is read by sscanf ("%d", a dword) into a word that
 * is 0 first (scanned), and taken as a byte. */
int32_t charKey(App* app, u32 item, u32 keyWord)
{
    const uint16_t key = uint16_t(keyWord);
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    const u32 typed = item + offsetof(CharFieldItem, typed), cursor = item + offsetof(CharFieldItem, cursor);
    const uint16_t editing = uint16_t(record<CharFieldItem>(app, item).editing);
    if (editing == 0)
    {
        if (key != kEnter || record<CharFieldItem>(app, item).value == 0)
            return 0;
        return typingStarted(app, item, typed, 5, cursor);
    }
    if (editing != 1)
        return 0;
    if (key == kEnter)
    {
        record<CharFieldItem>(app, item).editing = 0;
        record<CharFieldItem>(app, item).cursor = 0;
        u32 n, value;
        scanned(app, typed, kD, n, value);
        const CharFieldItem& f = record<CharFieldItem>(app, item);
        if (f.checked == 1)
        {
            const uint8_t v = uint8_t(value);
            if (v < f.least || v > f.most)
            {
                asked(app, kIntRange, {f.least, f.most});
                n = 0;
            }
        }
        if (n == 1)
        {
            setByte(app, record<CharFieldItem>(app, item).value, uint8_t(value));
            told(app, record<CharFieldItem>(app, item).changed, item);
        }
        record<CharFieldItem>(app, item).flags &= uint8_t(~menu::kHasKeys);
        return 2;
    }
    if (key == kEscape)
    {
        CharFieldItem& f = record<CharFieldItem>(app, item);
        f.editing = 0;
        f.cursor = 0;
        f.flags &= uint8_t(~menu::kHasKeys);
        told(app, f.changed, item);
        return 2;
    }
    keyTyped(app, typed, 5, cursor, u32(int32_t(int16_t(key))), 1);
    return 2;
}

/* 0x458b80's, 0x459090's: a key on an edfloat, an edfixed.  The number typed is read by sscanf ("%f")
 * into a float that is 0 first (scanned). */
int32_t floatKey(App* app, u32 item, u32 keyWord, bool fixed)
{
    FpuStatus st;
    const uint16_t key = uint16_t(keyWord);
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    const u32 typed = item + offsetof(FloatFieldItem, typed), cursor = item + offsetof(FloatFieldItem, cursor);
    const uint16_t editing = uint16_t(record<FloatFieldItem>(app, item).editing);
    if (editing == 0)
    {
        if (key != kEnter || record<FloatFieldItem>(app, item).value == 0)
            return 0;
        return typingStarted(app, item, typed, 0xf, cursor);
    }
    if (editing != 1)
        return 0;
    if (key == kEnter)
    {
        record<FloatFieldItem>(app, item).editing = 0;
        record<FloatFieldItem>(app, item).cursor = 0;
        u32 n, valueBits;
        scanned(app, typed, kScanF, n, valueBits);
        const float value = fromBits(valueBits);
        const FloatFieldItem& f = record<FloatFieldItem>(app, item);
        const auto scaled = [&] {
            return fp::toInteger<int32_t>(fp::mul(Float(value), Float(kFixedScale(app))));
        };
        if (f.checked == 1)
        {
            bool out;
            if (fixed)
                out = scaled() < int32_t(f.least) || scaled() > int32_t(f.most);
            else
            {
                st.set(Float(value), Float(fromBits(f.least)));
                out = st.c0();
                if (!out)
                {
                    st.set(Float(value), Float(fromBits(f.most)));
                    out = !st.c0() && !st.c3();
                }
            }
            if (out)
            {
                if (fixed)
                {
                    const Float unit = Float(kFixedUnit2(app));
                    const Words most = wordsOf(double(fp::mul(Float(nfs::s32(f.most)), unit)));
                    const Words least = wordsOf(double(fp::mul(unit, Float(nfs::s32(f.least)))));
                    asked(app, kFloatRange, {least.lo, least.hi, most.lo, most.hi});
                }
                else
                {
                    const Words least = wordsOf(double(Float(fromBits(f.least))));
                    const Words most = wordsOf(double(Float(fromBits(f.most))));
                    asked(app, kFloatRange, {least.lo, least.hi, most.lo, most.hi});
                }
                n = 0;
            }
        }
        if (n == 1)
        {
            FloatFieldItem& g = record<FloatFieldItem>(app, item);
            setWord(app, g.value, fixed ? u32(scaled()) : valueBits);
            told(app, g.changed, item);
        }
        record<FloatFieldItem>(app, item).flags &= uint8_t(~menu::kHasKeys);
        return 2;
    }
    if (key == kEscape)
    {
        record<FloatFieldItem>(app, item).editing = 0;
        record<FloatFieldItem>(app, item).flags &= uint8_t(~menu::kHasKeys);
        record<FloatFieldItem>(app, item).cursor = 0;
        return 2;
    }
    keyTyped(app, typed, 0xf, cursor, u32(int32_t(int16_t(key))), 0);
    return 2;
}

namespace
{

/* The fields' layout: the box at the field, 0x1d high and as wide as its label and its value
 * (`valueWidth`) and 10 between.  Without a label its code takes esi as the label's width, as its caller
 * leaves it: the menu loop's call of the items' layouts leaves it 0 (as the port's loop has always handed
 * it) -- 0 here.  (No field of the game's menus is without a label.) */
int32_t laidOut(App* app, u32 item, const std::function<void(u32&)>& valueWidth)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    Item& it = record<Item>(app, item);
    it.boxHeight = 0x1d;
    it.boxLeft = it.x;
    it.boxTop = it.y;
    u32 labelWidth = 0;
    const u32 label = labelOf(app, item);
    if (label != 0)
        labelWidth = u32(text::host::menuTextWidth(app, arena::text(app, label), 0x12u));
    u32 w;
    valueWidth(w);
    const u32 boxWidth = labelWidth + w + 0xa;
    record<Item>(app, item).boxWidth = int16_t(boxWidth);
    return int32_t(boxWidth);
}

/* A value's width: its typed line's (at `typed`, the item's) while it is edited, else the text sprintf
 * makes of `format` and its words. */
void valueWidth(App* app, u32 item, u32 typed, u32 format, std::initializer_list<u32> words,
                u32& w)
{
    if (record<IntFieldItem>(app, item).editing != 0)
        w = u32(text::host::menuTextWidth(app, arena::text(app, typed), 0x12u));
    const std::string text = formatted(app, format, words);
    textWidth(app, &w, text, 0x12);
}

}  // namespace

/* The fields' shown: typing stopped; the function told where the field has one and a value. */
int32_t fieldShown(App* app, u32 item, u32 type)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    if (record<IntFieldItem>(app, item).editing == 1)
        record<IntFieldItem>(app, item).editing = 0;
    u32 function = 0, value = 0;
    if (type == menu::kEditInt)
        function = record<IntFieldItem>(app, item).changed, value = record<IntFieldItem>(app, item).value;
    else if (type == menu::kEditChar)
        function = record<CharFieldItem>(app, item).changed, value = record<CharFieldItem>(app, item).value;
    else if (type == menu::kEditFloat || type == menu::kEditFixed)
        function = record<FloatFieldItem>(app, item).changed, value = record<FloatFieldItem>(app, item).value;
    if (function == 0 || value == 0)
        return int32_t(shown);
    // Through its ID (menu_handlers.h); none is known (told() says why).
    return int32_t(menu::onFieldChanged(app, function, item));
}

/* The fields' hidden: typing stopped. */
int32_t fieldHidden(App* app, u32 item)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    if (record<IntFieldItem>(app, item).editing == 1)
        record<IntFieldItem>(app, item).editing = 0;
    return int32_t(shown);
}

namespace
{

/* The label's width an edstring's draw finds without a label: its code reads the frame's word
 * ([ebp-0x14]) it writes the label's width to as it is -- in practice what the last edstring's draw wrote
 * there, the label's width of the one drawn before (lastFieldLabelWidth says why); 0 before the first. */
u32 lastStringLabelWidth = 0;

}  // namespace

/* 0x4580b0's: an edstring drawn: its label, its text -- being typed, the
 * cursor "_" blinking after it. */
int32_t stringDrawn(App* app, u32 item, u32 hot)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    const u32 colour = hot != 0 ? 0xffe440 : 0xff649dfd;
    const int32_t y = record<StringFieldItem>(app, item).y;
    int32_t x = record<StringFieldItem>(app, item).x;
    text::selectFontOf(app, 0x12u);
    const u32 label = record<StringFieldItem>(app, item).label;
    if (label != 0)
    {
        lastStringLabelWidth = u32(text::host::menuTextWidth(app, arena::text(app, label), 0x12u));
        text::host::menuTextDrawn(app, arena::text(app, label), x, y, 0x12u, 0, colour);
    }
    x = int16_t(x + int32_t(lastStringLabelWidth) + 0xa);
    const StringFieldItem& f = record<StringFieldItem>(app, item);
    if (f.target == 0)
        return 0;
    if (f.editing == 0)
    {
        text::host::menuTextDrawn(app, arena::text(app, f.target), x, y, 0x12u, 0, colour);
        return 0;
    }
    text::host::menuTextDrawn(app, arena::text(app, f.buffer), x, y, 0x12u, 0, colour);
    StringFieldItem& g = record<StringFieldItem>(app, item);
    g.blink = int16_t((int32_t(g.blink) + 1) % 0x1e);
    if (g.blink >= 0xf)
        return 0;
    u32 bufferWidth;
    bufferWidth = u32(text::host::menuTextWidth(app, arena::text(app, g.buffer), 0x12u));
    text::host::menuTextDrawn(app, arena::text(app, kUnderline),
                                              int32_t(u32(x) + bufferWidth), y, 0x12u, 0, colour);
    return 0;
}

/* 0x4581f0's: a key on an edstring: Enter copies the text in to type and
 * holds the field; typing, a character added (to its length), Backspace or
 * Delete takes the last off, Enter copies it out and tells the function,
 * Escape lets it go.  `keyWord` the key as the loop hands it (its character
 * low, a scan code in the high byte). */
int32_t stringKey(App* app, u32 item, u32 keyWord)
{
    const uint16_t key = uint16_t(keyWord);
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    StringFieldItem& f = record<StringFieldItem>(app, item);
    const uint16_t editing = uint16_t(f.editing);
    if (editing == 0)
    {
        if (key != kEnter || f.buffer == 0)
            return 0;
        f.editing = 1;
        if (f.target != 0)
        {
            crt::strncpy(app, f.buffer, f.target, u32(int32_t(f.maxLength) - 1));
        }
        else
            setByte(app, f.buffer, uint8_t(keyWord >> 8));
        StringFieldItem& g = record<StringFieldItem>(app, item);
        setByte(app, g.buffer + u32(int32_t(g.maxLength)) - 1, 0);
        g.flags |= menu::kHasKeys;
        return 2;
    }
    if (editing != 1)
        return 0;
    if (key == kEnter)
    {
        f.editing = 0;
        if (f.target != 0)
            crt::strncpy(app, f.target, f.buffer, u32(int32_t(f.maxLength)));
        told(app, record<StringFieldItem>(app, item).changed, item);
        record<StringFieldItem>(app, item).flags &= uint8_t(~menu::kHasKeys);
        return 2;
    }
    if (key == kEscape)
    {
        f.editing = 0;
        f.flags &= uint8_t(~menu::kHasKeys);
        return 2;
    }
    const u32 n = length(app, f.buffer);
    if (key == kBackspace || key == kDelete)
    {
        if (n != 0)
            setByte(app, f.buffer + n - 1, 0);
        return 2;
    }
    if (int32_t(n) < int32_t(f.maxLength))
    {
        setByte(app, f.buffer + n, uint8_t(keyWord));
        setByte(app, f.buffer + n + 1, 0);
    }
    return 2;
}

/* 0x457f70's, 0x458340's, 0x4587e0's, 0x458ce0's, 0x459210's: the edint, edstring, edchar, edfloat,
 * edfixed `item` laid out. */
int32_t layoutIntFieldOf(App* app, u32 item)
{
    return laidOut(app, item, [&](u32& w) {
        const IntFieldItem& f = record<IntFieldItem>(app, item);
        w = 0;
        if (f.value != 0)
            valueWidth(app, item, item + offsetof(IntFieldItem, typed), kD, {word(app, f.value)}, w);
    });
}

int32_t layoutStringFieldOf(App* app, u32 item)
{
    return laidOut(app, item, [&](u32& w) {
        const u32 target = record<StringFieldItem>(app, item).target;
        w = 0;
        if (target != 0)
            w = u32(text::host::menuTextWidth(app, arena::text(app, target), 0x12u));
    });
}

/* The edchar's: its box after its label where the value is checked. */
int32_t layoutCharFieldOf(App* app, u32 item)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    u32 off = 0;
    if (record<CharFieldItem>(app, item).checked != 0)
    {
        u32 checkedLabelWidth;
        checkedLabelWidth = u32(text::host::menuTextWidth(app, arena::text(app, record<CharFieldItem>(app, item).label), 0x12u));
        off = checkedLabelWidth + 0xa;
    }
    CharFieldItem& f = record<CharFieldItem>(app, item);
    f.boxLeft = int16_t(f.x + int32_t(off));
    f.boxTop = f.y;
    f.boxHeight = 0x1d;
    u32 labelWidth, w = 0;
    labelWidth = u32(text::host::menuTextWidth(app, arena::text(app, f.label), 0x12u));
    if (record<CharFieldItem>(app, item).value != 0)
        valueWidth(app, item, item + offsetof(CharFieldItem, typed), kD,
                       {byteAt(app, record<CharFieldItem>(app, item).value)}, w);
    const u32 boxWidth = labelWidth + w + 0xa;
    record<CharFieldItem>(app, item).boxWidth = int16_t(boxWidth);
    return int32_t(boxWidth);
}

/* The edfloat's and the edfixed's: the value's text sprintf makes with "%.6f" and one word -- the
 * value chopped to a whole number (the edfloat's, 0 while it is edited) or the 16.16 word as it is (the
 * edfixed's) --, the double's high word being the word above it in the arena: the first of the
 * text's own buffer, which the code has not written.  In practice it holds what the last layout at that
 * depth left there -- the last edfloat's or edfixed's text (digits and a dot: "0.00") or a small number
 * or a pointer: each, as a double's high word, a double under 2^-90 whatever the low word, which "%.6f"
 * writes as "0.000000".  0 here, a high word that makes that text with any low word. */
constexpr u32 kSixDecimalsHigh = 0;

int32_t layoutFloatFieldOf(App* app, u32 item)
{
    return laidOut(app, item, [&](u32& w) {
        const FloatFieldItem& f = record<FloatFieldItem>(app, item);
        w = 0;
        if (f.value == 0)
            return;
        const u32 whole = f.editing != 0 ? 0 : u32(chopped<int32_t>(Float(floatAt(app, f.value))));
        valueWidth(app, item, item + offsetof(FloatFieldItem, typed), kF6, {whole, kSixDecimalsHigh}, w);
    });
}

int32_t layoutFixedFieldOf(App* app, u32 item)
{
    return laidOut(app, item, [&](u32& w) {
        const FloatFieldItem& f = record<FloatFieldItem>(app, item);
        w = 0;
        if (f.value != 0)
            valueWidth(app, item, item + offsetof(FloatFieldItem, typed), kF6,
                       {word(app, f.value), kSixDecimalsHigh}, w);
    });
}

/* 0x4583b0's: an edstring `item` shown: its buffer (`maxLength`, 11 for none,
 * and its ending) allocated.  The answer is the buffer, or the shown test's. */
int32_t stringFieldShownOf(App* app, u32 item)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown != 0)
    {
        StringFieldItem& f = record<StringFieldItem>(app, item);
        if (f.editing == 1)
            f.editing = 0;
        if (f.maxLength == 0)
            f.maxLength = 0xb;
        u32 buffer;
        buffer = u32(ea::reserved(app, kNoName, u32(int32_t(f.maxLength) + 1), u32(0)));
        record<StringFieldItem>(app, item).buffer = buffer;
        return int32_t(buffer);
    }
    return int32_t(shown);
}

/* 0x458410: an edstring `item` hidden: its buffer freed.  What the menu loop's
 * test or the free gave. */
int32_t stringFieldHiddenOf(App* app, u32 item)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown != 0)
    {
        StringFieldItem& f = record<StringFieldItem>(app, item);
        if (f.editing == 1)
            f.editing = 0;
        if (f.buffer != 0)
        {
            u32 purged;
            purged = u32(ea::purgeBlock(app, f.buffer));
            record<StringFieldItem>(app, item).buffer = 0;
            return int32_t(purged);
        }
    }
    return int32_t(shown);
}

/* ======== The list of lines (List) ======== */

namespace
{

ListBoxItem& listBox(App* app, u32 item)
{
    return record<ListBoxItem>(app, item);
}

}  // namespace

/* 0x4d8570's: the triangle (x0, y0), (x1, y1), (x2, y2), a colour at each
 * corner, in the 2D screens' quad's first three corners -- over a race near
 * the eye, its corners put on the screen's own (x2 in its stack word, which
 * the code rewrites and reads back: a value here) --, clipped and drawn. */
int32_t triangle(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2,
                int32_t y2, u32 c0, u32 c1, u32 c2)
{
    u32 clipped;
    if (kOverRace(app) != 0)
    {
        for (u32 corner = 0; corner < 4; ++corner)
        {
            setWord(app, kQuad + 0x20 * corner + 8, kNearDepth);
            setWord(app, kQuad + 0x20 * corner + 0xc, kNearW);
        }
        u32 sx0, sx1, sx2, sy0, sy1, sy2;
        sx0 = u32(text::screenX(app, u32(x0)));
        sx1 = u32(text::screenX(app, u32(x1)));
        sx2 = u32(text::screenX(app, u32(x2)));
        x2 = int32_t(sx2);
        sy0 = u32(text::screenY(app, u32(y0)));
        sy1 = u32(text::screenY(app, u32(y1)));
        sy2 = u32(text::screenY(app, u32(y2)));
        x0 = int32_t(sx0);
        x1 = int32_t(sx1);
        y0 = int32_t(sy0);
        y1 = int32_t(sy1);
        y2 = int32_t(sy2);
    }
    else
    {
        const float depth = kScreenDepth(app), w = kScreenW(app);
        setFloat(app, kQuad + 0xc, viaX87(w));
        setFloat(app, kQuad + 0x28, viaX87(depth));
        setFloat(app, kQuad + 0x2c, viaX87(w));
        setFloat(app, kQuad + 0x48, viaX87(depth));
        setFloat(app, kQuad + 0x4c, viaX87(w));
        setFloat(app, kQuad + 8, viaX87(depth));
    }
    setWord(app, kQuad + 0x10, c0);
    setFloat(app, kQuad + 0, ofInt(x0));
    setFloat(app, kQuad + 4, ofInt(y0));
    setWord(app, kQuad + 0x30, c1);
    setFloat(app, kQuad + 0x20, ofInt(x1));
    setWord(app, kQuad + 0x50, c2);
    setFloat(app, kQuad + 0x24, ofInt(y1));
    setFloat(app, kQuad + 0x44, ofInt(y2));
    setFloat(app, kQuad + 0x40, ofInt(x2));
    graphics::sendState(app, u32(1), u32(0));
    markCorners(app, 3);
    clippedAt<vertices::triangleClipped>(app, &clipped, kQuad, kQuad + 0x20, kQuad + 0x40);
    return int32_t(clipped);
}

namespace
{

/* A call of the triangle as the list makes it: one colour at its corners. */
int32_t listTriangle(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2,
                    int32_t y2, u32 colour)
{
    return triangle(app, x0, y0, x1, y1, x2, y2, colour, colour, colour);
}

}  // namespace

/* 0x465500's: the list drawn: its rows' background, a line above and below,
 * its lines from the first shown (the chosen lit, a marked one in <> and
 * white); unless it shows one row, its scroll bar and arrows, bright where
 * there is more to scroll to.  The line's height measured first. */
int32_t listBoxDrawn(App* app, u32 item)
{
    lineHeightMeasured(app);
    const auto bottom = [&] {
        return int32_t(u32(int32_t(listBox(app, item).y))
                       + u32(int32_t(listBox(app, item).rows)) * u32(kLineHeight(app)));
    };
    const auto right = [&] { return int32_t(listBox(app, item).x) + listBox(app, item).width; };
    const auto gradient = [&](int32_t a, int32_t b, int32_t c, int32_t d, u32 from, u32 to) {
        draw2d::host::gradient(app, a, b, c, d, from, to);
    };
    gradient(listBox(app, item).x, listBox(app, item).y, right(), bottom(), 0xff0000aa, 0xff00aa00);
    int16_t lineY = listBox(app, item).y;
    gradient(listBox(app, item).x, lineY, right(), int32_t(lineY) + 1, 0xffaa0000, 0xffaa0000);
    for (int16_t i = 0;; ++i)
    {
        const ListBoxItem& l = listBox(app, item);
        if (i >= l.rows)
            break;
        const int32_t n = int32_t(i) + l.first;
        if (n > int32_t(l.count) - 1)
            break;
        const u32 line = word(app, l.lines + u32(n) * 8);
        const uint8_t mark = byteAt(app, line);
        setByte(app, line, uint8_t(mark & 0x7f));
        const std::string text = formatted(app, (mark & 0x80) != 0 ? kMarked : kPlain, {line});
        const u32 colour = int32_t(i) + listBox(app, item).first == listBox(app, item).chosen ? 0xffe440
                             : (mark & 0x80) != 0                                               ? 0xffffff
                                                                                                : 0x908080;
        textDrawn(app, nullptr, text, listBox(app, item).x, lineY, 0x12, 0, colour);
        setByte(app, line, mark);
        lineY = int16_t(lineY + int16_t(kLineHeight(app)));
    }
    gradient(listBox(app, item).x, bottom(), right(), bottom() + 1, 0xffaa0000, 0xffaa0000);
    if (listBox(app, item).rows == 1)
        return 0;
    const ListBoxItem& l = listBox(app, item);
    const bool more = l.first != 0 || int32_t(l.count) > int32_t(l.rows) + l.first;
    u32 colour = more ? 0xffaa00aa : 0xff505050;
    gradient(right() - 0x1e, listBox(app, item).y + 1, right(), bottom(), colour, colour);
    colour = more ? 0xffaa5000 : 0xff000000;
    gradient(right() - 0x1e, listBox(app, item).y + 1, right(), listBox(app, item).y + 0x19, colour, colour);
    gradient(right() - 0x1e, bottom(), right(), bottom() - 0x19, colour, colour);
    colour = more ? 0xffaaaaaa : 0xff505050;
    const int32_t y = listBox(app, item).y;
    listTriangle(app, right() - 0xf, y + 4, right() - 4, y + 0x15, right() - 6, y + 0x15, colour);
    listTriangle(app, right() - 0xf, y + 4, right() - 0x18, y + 0x15, right() - 0x1a, y + 0x15,
                         colour);
    listTriangle(app, right() - 0xf, bottom() - 4, right() - 4, bottom() - 0x15, right() - 6,
                         bottom() - 0x15, colour);
    listTriangle(app, right() - 0xf, bottom() - 4, right() - 0x18, bottom() - 0x15, right() - 0x1a,
                         bottom() - 0x15, colour);
    return 0;
}

namespace
{

/* 0x465880's: the pointer put at the chosen line's right end (left of the
 * scroll bar where there is one). */
int32_t pointedAtLine(App* app, u32 item)
{
    const ListBoxItem& l = listBox(app, item);
    int32_t x = int32_t(l.boxWidth) + l.boxLeft - 2;
    const int32_t chosenRow = int32_t(l.chosen) - l.first;
    const int32_t y = int32_t(u32(kLineHeight(app)) * u32(chosenRow) + u32(int32_t(l.boxTop)) + 2);
    kPointerY.set(app, y);
    if (l.rows > 1)
        x -= 0x1e;
    kPointerX.set(app, x);
    u32 pointerSet;
    pointerSet = u32(frontend::screen::setPointer(app, u32(x), u32(kPointerY(app))));
    return int32_t(pointerSet);
}

/* 0x4658f0's, 0x465950's: the line after or before chosen, the lines
 * scrolled to it, the pointer put on it unless `quiet`; nothing while the
 * list takes no keys. */
int32_t listMoved(App* app, u32 item, u32 quiet, bool down)
{
    ListBoxItem& l = listBox(app, item);
    if ((l.state & menu::kNoKeys) != 0)
        return int32_t(item);
    if (down)
    {
        l.chosen = int16_t(l.chosen + 1);
        if (l.chosen > int32_t(l.count) - 1)
            l.chosen = int16_t(l.count - 1);
        if (l.chosen > int32_t(l.rows) + l.first - 1)
            l.first = int16_t(l.first + 1);
    }
    else
    {
        l.chosen = int16_t(l.chosen - 1);
        if (l.chosen < 0)
            l.chosen = 0;
        if (l.chosen < l.first)
            l.first = l.chosen;
    }
    if (quiet != 0)
        return int32_t(item);
    return pointedAtLine(app, item);
}

/* 0x4659a0's: the part of the list at x, y: 0 its lines (or a list of one
 * row), the scroll bar's 1 up arrow, 2 middle, 3 down arrow. */
int32_t partAt(App* app, u32 item, int32_t x, int32_t y)
{
    const ListBoxItem& l = listBox(app, item);
    if (l.rows == 1)
        return 0;
    if (x < int32_t(l.boxWidth) + l.boxLeft - 0x1e)
        return 0;
    if (y < int32_t(l.boxTop) + 0x19)
        return 1;
    if (y < int32_t(l.boxTop) + l.boxHeight - 0x19)
        return 2;
    return 3;
}

/* 0x465ca0's: the line at y chosen, the list's function told (the item, the line). */
int32_t chosenAt(App* app, u32 item, int32_t x, int32_t y)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    ListBoxItem& l = listBox(app, item);
    const int32_t line = int32_t(int64_t(int32_t(u32(y) - u32(int32_t(l.boxTop)))) / kLineHeight(app));
    l.chosen = int16_t(line + l.first);
    if (l.choose == 0)
        return 0;
    // Through its ID (menu_handlers.h).  None is known: a List's function (+0x44) is its template's, 0; no
    // .MNU keyword fills it and no code writes it.  (The caller's edx the game's call hands too is not taken.)
    const u32 answer = menu::onListChosen(app, l.choose, item, u32(int32_t(l.chosen)));
    return int32_t(answer);
}

}  // namespace

/* 0x465a30's: a key on the list: up, down; Enter chooses the line under the
 * pointer -- an arrow of the scroll bar steps instead, quietly --, the one
 * row of a list of one.  2 for a key taken. */
int32_t listBoxKeyed(App* app, u32 item, u32 keyWord)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    const uint16_t key = uint16_t(keyWord);
    if (key == kUp || key == kDown)
    {
        listMoved(app, item, 0, key == kDown);
        return 2;
    }
    if (key != kEnter)
        return 0;
    const ListBoxItem& l = listBox(app, item);
    if (l.rows == 1)
    {
        chosenAt(app, item, int32_t(l.x) + l.width - 2, l.y);
        return 2;
    }
    if (partAt(app, item, kPointerX(app), kPointerY(app)) == 0)
    {
        chosenAt(app, item, kPointerX(app), kPointerY(app));
        return 2;
    }
    if (listBox(app, item).rows >= listBox(app, item).count)
        return 2;
    const int32_t part = partAt(app, item, kPointerX(app), kPointerY(app));
    if ((part == 1 || part == 3))
        listMoved(app, item, 1, part == 3);
    return 2;
}

/* 0x465ba0's: the list laid out: the line's height measured, its box at it,
 * its width and rows high.  The answer is the box's height (read by nobody). */
int32_t listBoxLaidOut(App* app, u32 item)
{
    u32 shown;
    lineHeightMeasured(app);
    shownNow(app, item, shown);
    if (shown == 0)
        return 0;
    ListBoxItem& l = listBox(app, item);
    l.boxLeft = l.x;
    l.boxTop = l.y;
    l.boxWidth = l.width;
    const u32 boxHeight = u32(uint16_t(l.rows)) * u32(uint16_t(kLineHeight(app)));
    l.boxHeight = int16_t(boxHeight);
    return int32_t(boxHeight);
}

/* 0x465c10's: the list `item` shown: from its first line, 3 rows and 0x118
 * wide for none.  The answer is the shown test's. */
int32_t listBoxShownOf(App* app, u32 item)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown != 0)
    {
        ListBoxItem& l = listBox(app, item);
        l.first = 0;
        l.chosen = 0;
        if (l.rows == 0)
            l.rows = 3;
        if (l.width == 0)
            l.width = 0x118;
    }
    return int32_t(shown);
}

/* 0x465c60: the list `item` hidden: its lines freed.  What the menu loop's test
 * or the free gave. */
int32_t listBoxHiddenOf(App* app, u32 item)
{
    u32 shown;
    shownNow(app, item, shown);
    if (shown != 0)
    {
        const u32 lines = listBox(app, item).lines;
        u32 purged = 0;
        if (lines != 0)
            purged = u32(ea::purgeBlock(app, lines));
        listBox(app, item).lines = 0;
        if (lines != 0)
            return int32_t(purged);
    }
    return int32_t(shown);
}

/* ======== The sliders ======== */

namespace
{

/* slider (menu_records.h's SliderItem): a value of 0 to 1 dragged along a track (kind 0, its parts the
 * thumb, the track, the arrows) or a two-axis one (kind 2: four thumbs across and up an area, a bar's
 * thumb, the area); kind 1 none.  Its values and steps floats' bits. */
SliderItem& slider(App* app, u32 item)
{
    return record<SliderItem>(app, item);
}

// The sliders' kinds: how many parts (a word each), their parts' art
// (shapes A and B, 0x18 bytes a kind, 4 a part) and the art's names, the
// rectangles' sizes and colours without art (0x30 a kind, 8 a part), the 3D
// card's quads' texture places (0xc0 a kind, 0x20 a part; lit ones apart).
constexpr u32 kSliderParts = 0x55a4e0, kPartShapes = 0x678ab0;
constexpr u32 kPartNamesA = 0x55af9c, kPartNamesB = 0x55af0c;
constexpr u32 kPartSizes = 0x55adf0, kPartColours = 0x55adec;
constexpr u32 kPartQuads = 0x55a4ec, kHotPartQuads = 0x55a96c;
constexpr Var<u32> kArtTexture{0x749a38};
// The menus' rows a slider may be placed by; the screens sliding in; the
// screen's size; the menus' state bits; the clock; the renderer's flags.
constexpr u32 kRowsX = 0x559c6c, kRowsY = 0x559c94;
constexpr Var<int32_t> kScreenWidth{0x7cdac8}, kScreenHeight{0x7cdacc};
constexpr Var<uint8_t> kMenuBits2{0x55eb2e};
constexpr Var<int32_t> kClock{0x79c1a4};
constexpr Var<uint8_t> kRenderFlags{0x7a3a58};
constexpr Var<int32_t> kMenuScreen{0x66296c};
// Their constants: a half, 1/640 and 1/480 (a slider's, a two-axis one's),
// the percentages' scales and roundings, their formats.
constexpr Var<float> kHalf{0x53ae50};
constexpr Var<double> kPerWidth{0x53ae68}, kPerHeight{0x53ae60}, kPerWidth2{0x53aea0}, kPerHeight2{0x53ae98};
constexpr Var<float> kPercentFrom{0x53ae70}, kPercentScale{0x53ae74}, kPercentScale2{0x53ae78};
constexpr Var<float> kRoundDown{0x53ae7c}, kRoundUp{0x53ae80};
constexpr Var<float> kTwoAxisScale{0x53aea8}, kTwoAxisDown{0x53aeac}, kTwoAxisUp{0x53aeb0};
constexpr u32 kPercent = 0x53ae54, kTwoPercents = 0x53ae84;
constexpr u32 kOne = 0x3f800000, kHundredth = 0x3c23d70a;
// The menus' art's shapes (0x14 bytes each, a name of 4 at 0x10), how many; the menus' art's file.
constexpr u32 kArtShapes = 0x8b48c0;
constexpr Var<int32_t> kArtShapeCount{0x8b7628};
constexpr Var<u32> kArtFile{0x559228};

int32_t partsOf(App* app, int32_t kind)
{
    return half(app, kSliderParts + 2 * u32(kind));
}

/* Art shape A or B of part `part` of kind `kind` (-1 none). */
u32 shapeAt(int32_t kind, int32_t part, int b)
{
    return kPartShapes + 0x18 * u32(kind) + 4 * u32(part) + 2 * u32(b);
}

Float floatOf(uint32_t bits)
{
    return Float(fromBits(bits));
}

/* The 640 by 480 measure's place `v` on the screen's own, as the code works
 * it out: the product (the screen's size times v) by 1/640 or 1/480,
 * truncated. */
u32 onScreen(u32 product, double per)
{
    return u32(chopped<int32_t>(fp::mul(Float(nfs::s32(product)), Float(per))));
}

/* ---- Their parts and values ---- */

/* 0x4692c0's: the part of the slider under the pointer, or -1. */
int32_t partUnder(App* app, u32 item)
{
    for (int32_t i = 0; i < partsOf(app, slider(app, item).kind); ++i)
    {
        const SliderPart& p = slider(app, item).parts[i];
        if (p.x < kPointerX(app) && p.x + p.width > kPointerX(app) && p.y < kPointerY(app)
            && p.y + p.height > kPointerY(app))
            return i;
    }
    return -1;
}

/* Where a thumb may go along its track, as the code keeps it in words: the
 * track's start, its end, the length between, the thumb's place along it. */
struct Track
{
    int16_t start = 0, end = 0, length = 0, place = 0;
};

/* 0x469340's: where the slider's thumb may go: its track's start (the
 * track's left and half the thumb), its end, the length between, its place,
 * the length times its value (and back). */
int32_t thumbPlaced(App* app, u32 item, Track& t)
{
    const SliderItem& s = slider(app, item);
    const int32_t halfThumb = halved(s.parts[0].width);
    t.start = int16_t(halfThumb + s.parts[1].x);
    const int32_t end = s.parts[1].x + (s.parts[1].width - halfThumb);
    t.end = int16_t(end);
    t.length = int16_t(end - t.start);
    const int32_t place =
        chopped<int32_t>(fp::mul(Float(int16_t(t.length)), floatOf(slider(app, item).values[0])));
    t.place = int16_t(place);
    return place;
}

/* 0x4693c0's: the value `value` (a float's bits) snapped to the step `step`
 * -- to the step below it, or the one above where it is past a half of the
 * way -- and kept within 0 and 1: a step past 1 is 1, one below 0 none.  On
 * the x87's stack as the code leaves it; each of its words kept as a float as
 * the code stores it. */
Float snapped(App* app, u32 step, u32 value)
{
    FpuStatus st;
    bool snap = true;
    if (int32_t(step) > int32_t(kOne))
        step = kOne;
    else
    {
        st.set(Float(0.0), Float(fromBits(value)));
        if (!st.c0() && !st.c3())
            step = 0;
        snap = (step & 0x7fffffff) != 0;
    }
    u32 result;
    if (snap)
    {
        const Float steps = fp::div(Float(fromBits(value)), Float(fromBits(step)));
        const float stepsKept = float(steps);
        // 0x4f1c30's floor of the double: exact, as the host's.
        const float whole = float(std::floor(double(steps)));
        const Float rest = fp::sub(Float(stepsKept), Float(whole));
        const float restKept = float(fp::abs(rest));
        if ((bitsOf(restKept) & 0x7fffffff) != 0)
        {
            st.set(Float(restKept), Float(kHalf(app)));
            const Float rounded = !st.c0() ? fp::add(Float(1.0), Float(whole)) : Float(whole);
            result = bitsOf(float(fp::mul(rounded, Float(fromBits(step)))));
        }
        else
            result = value;
    }
    else
        result = value;
    if (int32_t(result) > int32_t(kOne))
        result = kOne;
    else
    {
        st.set(Float(0.0), Float(fromBits(result)));
        if (!st.c0() && !st.c3())
            result = 0;
    }
    return Float(fromBits(result));
}

/* A slider's function (SliderItem::changed) told of a change, the slider handed, through its ID
 * (menu_handlers.h): its answer.  The template has none; the
 * screens' code binds them (0x46cac0) as their screens open: cedbasic's tuning, the sound's volumes, the dead
 * zones' axes, the force feedback's, the effects' intensity in and out of a race, the race maps', the
 * interior's zoom.  (The game's call hands the caller's edx and the function in ebx too, which no handler
 * takes.) */
u32 movedTold(App* app, u32 function, u32 item)
{
    return menu::onSliderMoved(app, function, item);
}

/* The slider's function told of a change; where it has none, the result is `thumbHalf`, half the width of the
 * thumb moved last. */
int32_t changeTold(App* app, u32 item, u32 thumbHalf)
{
    const u32 function = slider(app, item).changed;
    if (function == 0)
        return int32_t(thumbHalf);
    return int32_t(movedTold(app, function, item));
}

/* The thumb, part `part`, moved to its track's start and its place less half its width: that half. */
u32 thumbMoved(App* app, u32 item, int32_t part, int16_t start, int16_t place)
{
    SliderPart& p = slider(app, item).parts[part];
    const int32_t h = halved(p.width);
    p.x = int16_t(int32_t(place) + start - h);
    return u32(h);
}

/* 0x469480's: the slider set to the value `value` (its stack word, a float's
 * bits) -- within 0 and 1 and snapped to its step --, its thumb moved there,
 * its function told. */
int32_t valueSet(App* app, u32 item, u32 value)
{
    FpuStatus st;
    const double asDouble = double(Float(fromBits(value)));
    st.set(Float(1.0), Float(asDouble));
    if (st.c0())
        value = kOne;
    else
    {
        st.set(Float(0.0), Float(asDouble));
        if (!st.c0() && !st.c3())
            value = 0;
    }
    const Float r = snapped(app, slider(app, item).step, value);
    value = bitsOf(float(r));
    slider(app, item).values[0] = value;
    Track t;
    thumbPlaced(app, item, t);
    const u32 thumbHalf = thumbMoved(app, item, 0, t.start, t.place);
    return changeTold(app, item, thumbHalf);
}

/* 0x469530's, 0x46afe0's: the arrows' step of axis `axis`: the stack's,
 * 1 past 1, a hundredth for none or less. */
void arrowStepSet(App* app, u32 item, u32 step, int32_t axis)
{
    FpuStatus st;
    uint32_t& to = slider(app, item).arrowSteps[axis];
    const Float value = Float(double(floatOf(step)));
    st.set(Float(1.0), value);
    if (st.c0())
    {
        to = kOne;
        return;
    }
    st.set(Float(0.0), value);
    to = st.c0() ? step : kHundredth;
}

/* 0x469590's: the slider dragged to `place` along its track: its value that
 * far of the track's length, snapped to its step, its thumb moved there, its
 * function told. */
int32_t draggedTo(App* app, u32 item, int16_t place)
{
    Track t;
    thumbPlaced(app, item, t);
    if (place < 0)
        t.place = 0;
    else if (int32_t(place) > t.length)
        t.place = t.length;
    else
        t.place = place;
    const float along = float(fp::div(Float(int16_t(t.place)), Float(int16_t(t.length))));
    const Float r = snapped(app, slider(app, item).step, bitsOf(along));
    slider(app, item).values[0] = bitsOf(float(r));
    thumbPlaced(app, item, t);
    const u32 thumbHalf = thumbMoved(app, item, 0, t.start, t.place);
    return changeTold(app, item, thumbHalf);
}

/* 0x46ac40's: where thumb `part` of the two-axis slider may go along axis
 * `axis` -- axes 0 and 1 parts 0 and 1 from its area's left, 2 and 3 from its
 * middle; another axis part 4 along its bar --: its start, its end, the
 * length between, its place (the length times the axis's value), in `t`.
 * eax: the place, or the slider for a part the axis has not (`t` as it was). */
int32_t twoAxisPlaced(App* app, u32 item, int32_t axis, u32 part, Track& t)
{
    const SliderItem& s = slider(app, item);
    const SliderPart& area = s.parts[5];
    if (axis == 0 || axis == 1)
    {
        if (part > 3)
            return int32_t(item);
        const int32_t h = halved(s.parts[part].width);
        int32_t end;
        if (part < 2)
        {
            t.start = int16_t(area.x + h);
            end = area.x + (halved(area.width) - h);
        }
        else
        {
            t.start = int16_t(area.x + halved(area.width) + h);
            end = area.x + (area.width - h);
        }
        t.end = int16_t(end);
        t.length = int16_t(end - t.start);
    }
    else
    {
        if (part != 4)
            return int32_t(item);
        t.start = int16_t(uint16_t(area.x) + uint16_t(s.parts[0].width));
        const int32_t end = uint16_t(area.x) + uint16_t(area.width) - uint16_t(s.parts[2].width);
        t.end = int16_t(end);
        t.length = int16_t(end - uint16_t(t.start));
    }
    const int32_t place = chopped<int32_t>(fp::mul(Float(int16_t(t.length)), floatOf(slider(app, item).values[axis])));
    t.place = int16_t(place);
    return place;
}

/* The place from the track's far end: the length less it (as words). */
void fromFarEnd(Track& t)
{
    t.place = int16_t(uint16_t(t.length) - uint16_t(t.place));
}

/* 0x46add0's: axis `axis` (its second stack word) of the two-axis slider set
 * to the value `value` (its first, a float's bits) -- within 0 and 1 and
 * snapped to its step --, its thumbs moved there: across parts 0 and 2 (the
 * second from the far end), up 1 (from the far end) and 3, for axis 2 part 4;
 * its function told. */
int32_t twoAxisValueSet(App* app, u32 item, u32 value, int32_t axis)
{
    // Half the width of the thumb moved last; the item before one is (an axis past 2 moves none; its callers
    // read nothing of the answer).
    u32 thumbHalf = item;
    FpuStatus st;
    if (int32_t(value) > int32_t(kOne))
        value = kOne;
    else
    {
        st.set(Float(0.0), Float(fromBits(value)));
        if (!st.c0() && !st.c3())
            value = 0;
    }
    const Float r = snapped(app, slider(app, item).step, value);
    value = bitsOf(float(r));
    slider(app, item).values[axis] = value;
    Track t;
    const auto placed = [&](u32 part) { twoAxisPlaced(app, item, axis, part, t); };
    if (axis == 0)
    {
        placed(0);
        thumbMoved(app, item, 0, t.start, t.place);
        placed(2);
        fromFarEnd(t);
        thumbHalf = thumbMoved(app, item, 2, t.start, t.place);
    }
    else if (axis == 1)
    {
        placed(1);
        fromFarEnd(t);
        thumbMoved(app, item, 1, t.start, t.place);
        placed(3);
        thumbHalf = thumbMoved(app, item, 3, t.start, t.place);
    }
    else if (axis == 2)
    {
        placed(4);
        fromFarEnd(t);
        const int32_t h = int32_t(slider(app, item).parts[4].width) / axis;
        slider(app, item).parts[4].x = int16_t(t.place + t.start - h);
        thumbHalf = u32(h);
    }
    return changeTold(app, item, thumbHalf);
}

/* 0x46b040's: axis `axis` (0 across, 1 up) of the two-axis slider dragged to
 * `to` along its track: each of its thumbs on the axis placed, the value that
 * far of the track's length snapped to its step, the thumb moved there (the
 * second from the far end), its function told. */
int32_t twoAxisDragged(App* app, u32 item, int16_t to, int32_t axis)
{
    Track t;
    const auto placed = [&](u32 part) { twoAxisPlaced(app, item, axis, part, t); };
    // The place dragged to, within 0 and the track's length.
    const auto clamp = [&] {
        if (to < 0)
            t.place = 0;
        else if (to > t.length)
            t.place = t.length;
        else
            t.place = to;
    };
    const auto value = [&](int32_t of) {
        const float along = float(fp::div(Float(int16_t(t.place)), Float(int16_t(t.length))));
        const Float r = snapped(app, slider(app, item).step, bitsOf(along));
        slider(app, item).values[of] = bitsOf(float(r));
    };
    u32 thumbHalf = item;  // half the width of the thumb moved last; the item before one is
    if (axis == 0)
    {
        placed(0);
        clamp();
        value(0);
        placed(0);
        thumbMoved(app, item, 0, t.start, t.place);
        placed(2);
        clamp();
        value(0);
        placed(2);
        fromFarEnd(t);
        thumbHalf = thumbMoved(app, item, 2, t.start, t.place);
    }
    else if (axis == 1)
    {
        placed(1);
        clamp();
        value(1);
        placed(1);
        fromFarEnd(t);
        thumbMoved(app, item, 1, t.start, t.place);
        placed(3);
        clamp();
        value(1);
        placed(3);
        thumbHalf = thumbMoved(app, item, 3, t.start, t.place);
    }
    return changeTold(app, item, thumbHalf);
}

/* ---- The mouse and the keys ---- */

/* 0x46a5f0's: the slider as the mouse works it, while it holds the control:
 * the part under the pointer hot -- the thumb taken up, an arrow starting
 * its repeat -- the thumb taken up dragged to the pointer, an arrow held
 * stepping the value every 0x20 ticks by its step (or the arrows' where that
 * is not within 0 and 1).  Let go, the thumb put down, the repeat stopped.
 *
 * The port's, for a finger, as a phone's sliders go: the track takes the
 * thumb up too, at the finger (the thumb is small under it), and the thumb
 * taken up is the finger's until it lifts, wherever it slides -- the mouse's
 * thumb is put down off the slider -- with no arrow starting under it. */
void sliderTracked(App* app, u32 item)
{
    FpuStatus st;
    u32 mouse;
    mouse = u32(frontend::glue::mouseKey(app));
    SliderItem& s = slider(app, item);
    if (mouse == 0)
    {
        s.held = 0;
        s.repeat = 0xff;
        s.flags &= uint8_t(~menu::kHasKeys);
        return;
    }
    const int32_t part = partUnder(app, item);
    const bool finger = fingerDrivesPointer();
    if (part == 0 || (finger && part == 1))
    {
        s.held = 1;
        s.flags |= menu::kHasKeys;
    }
    else if (part == 2 && s.repeat != 2 && !(finger && s.held != 0))
    {
        s.repeat = 2;
        s.repeatClock = int32_t(u32(kClock(app)));
        s.flags |= menu::kHasKeys;
    }
    else if (part == 3 && s.repeat != 3 && !(finger && s.held != 0))
    {
        s.repeat = 3;
        s.repeatClock = int32_t(u32(kClock(app)));
        s.flags |= menu::kHasKeys;
    }
    if (slider(app, item).held != 0)
    {
        if ((part >= 0 && part < partsOf(app, slider(app, item).kind)) || finger)
        {
            Track t;
            thumbPlaced(app, item, t);
            const int32_t x = kPointerX(app);
            // The place the pointer is at along the track, within it.
            uint16_t pointerPlace;
            if (t.end < x)
                pointerPlace = uint16_t(t.length);
            else if (t.start > x)
                pointerPlace = 0;
            else
                pointerPlace = uint16_t(uint16_t(x) - uint16_t(t.start));
            if (uint16_t(pointerPlace) != uint16_t(t.place))
            {
                draggedTo(app, item, int16_t(pointerPlace));
            }
        }
        else
            slider(app, item).held = 0;
    }
    // The step: its own, or the arrows' where it is not within 0 and 1.
    st.set(Float(0.0), floatOf(slider(app, item).step));
    u32 step;
    if (st.c0() && int32_t(slider(app, item).step) <= int32_t(kOne))
        step = slider(app, item).step;
    else
        step = slider(app, item).arrowSteps[0];
    const uint8_t repeat = slider(app, item).repeat;
    if ((repeat == 2 && part == 2) || (repeat == 3 && part == 3))
    {
        const u32 ticksHeld = u32(kClock(app)) - u32(slider(app, item).repeatClock);
        if (ticksHeld < 0x20)
            return;
        Float v = floatOf(slider(app, item).values[0]);
        if (repeat == 2)
        {
            v = fp::sub(v, floatOf(step));
            slider(app, item).values[0] = bitsOf(float(v));
            st.set(Float(0.0), v);
            if (!st.c0() && !st.c3())
                slider(app, item).values[0] = 0;
        }
        else
        {
            v = fp::add(v, floatOf(step));
            slider(app, item).values[0] = bitsOf(float(v));
            st.set(Float(1.0), v);
            if (st.c0())
                slider(app, item).values[0] = kOne;
        }
        valueSet(app, item, slider(app, item).values[0]);
        slider(app, item).repeatClock = kClock(app);
        return;
    }
    slider(app, item).repeat = 0xff;
}

/* 0x46c320's: the two-axis slider as the mouse works it, while it holds the
 * control: the part under the pointer taken up and hot, then dragged to the
 * pointer along its axis (parts 0 and 2 across, 1 and 3 up; 1 and 2 from the
 * far end).  Let go, it is put down. */
void twoAxisTracked(App* app, u32 item)
{
    u32 mouse;
    mouse = u32(frontend::glue::mouseKey(app));
    SliderItem& s = slider(app, item);
    if (mouse == 0)
    {
        if (uint16_t(s.held) == 0xffff)
            return;
        s.held = -1;
        s.flags &= uint8_t(~menu::kHasKeys);
        return;
    }
    if (uint16_t(s.held) == 0xffff)
    {
        const u32 touched = u32(partUnder(app, item));
        if (touched <= 3)
        {
            slider(app, item).held = int16_t(touched);
            slider(app, item).flags |= menu::kHasKeys;
        }
    }
    if (slider(app, item).held < 0)
        return;
    if (slider(app, item).held >= partsOf(app, slider(app, item).kind))
        return;
    const uint16_t part = uint16_t(slider(app, item).held);
    if (part > 3)
        return;
    const int32_t axis = part & 1;
    Track t;
    twoAxisPlaced(app, item, axis, u32(int32_t(slider(app, item).held)), t);
    const int32_t x = kPointerX(app);
    // The place the pointer is at along the track, within it.
    uint16_t pointerPlace;
    if (t.end < x)
        pointerPlace = uint16_t(t.length);
    else if (t.start > x)
        pointerPlace = 0;
    else
        pointerPlace = uint16_t(uint16_t(x) - uint16_t(t.start));
    if (uint16_t(pointerPlace) == uint16_t(t.place))
        return;
    const uint16_t heldPart = uint16_t(slider(app, item).held);
    const int16_t to = heldPart == 2 || heldPart == 1 ? int16_t(uint16_t(t.length) - pointerPlace) : int16_t(pointerPlace);
    twoAxisDragged(app, item, to, axis);
}

/* 0x46a860's: a key on a slider (none while its thumb is held): left steps
 * its value down, right up, Enter on an arrow as that arrow -- by its step,
 * or the arrows' where that is not within 0 and 1.  2 for a key taken. */
int32_t sliderKeyed(App* app, u32 item, u32 keyWord)
{
    FpuStatus st;
    const uint16_t key = uint16_t(keyWord);
    st.set(Float(0.0), floatOf(slider(app, item).step));
    const u32 step = st.c0() && int32_t(slider(app, item).step) <= int32_t(kOne)
                           ? slider(app, item).step
                           : slider(app, item).arrowSteps[0];
    if (slider(app, item).held != 0)
        return 0;
    int direction = 0;
    if (key == kLeft)
        direction = -1;
    else if (key == kRight)
        direction = 1;
    else if (key == kEnter)
    {
        const int32_t part = partUnder(app, item);
        direction = part == 2 ? -1 : part == 3 ? 1 : 0;
    }
    if (direction == 0)
        return 0;
    Float v = floatOf(slider(app, item).values[0]);
    if (direction < 0)
    {
        v = fp::sub(v, floatOf(step));
        slider(app, item).values[0] = bitsOf(float(v));
        st.set(Float(0.0), v);
        if (!st.c0() && !st.c3())
            slider(app, item).values[0] = 0;
    }
    else
    {
        v = fp::add(v, floatOf(step));
        slider(app, item).values[0] = bitsOf(float(v));
        st.set(Float(1.0), v);
        if (st.c0())
            slider(app, item).values[0] = kOne;
    }
    valueSet(app, item, slider(app, item).values[0]);
    return 2;
}

/* 0x46c4a0's: a key on a two-axis slider (none while a thumb is held): left
 * steps it down, right up -- across with Shift held (GetKeyState), up else
 * -- by its step, or the axis's arrows' where that is not within 0 and 1.
 * 2 for a key taken. */
int32_t twoAxisKeyed(App* app, u32 item, u32 keyWord)
{
    FpuStatus st;
    const uint16_t key = uint16_t(keyWord);
    if (uint16_t(slider(app, item).held) != 0xffff)
        return 0;
    if (key != kLeft && key != kRight)
        return 0;
    // Whether Shift is down.
    const int32_t axis = os::window::keyDown(0x10) ? 0 : 1;
    st.set(Float(0.0), floatOf(slider(app, item).step));
    const u32 step = st.c0() && int32_t(slider(app, item).step) <= int32_t(kOne)
                           ? slider(app, item).step
                           : slider(app, item).arrowSteps[axis];
    uint32_t& value = slider(app, item).values[axis];
    Float v = floatOf(value);
    if (key == kLeft)
    {
        v = fp::sub(v, floatOf(step));
        value = bitsOf(float(v));
        st.set(Float(0.0), v);
        if (!st.c0() && !st.c3())
            value = 0;
    }
    else
    {
        v = fp::add(v, floatOf(step));
        value = bitsOf(float(v));
        st.set(Float(1.0), v);
        if (st.c0())
            value = kOne;
    }
    twoAxisValueSet(app, item, value, axis);
    return 2;
}

/* ---- Their layout ---- */

/* 0x469080's: each part's art -- found by name or made (sliderShape), none
 * over a race -- and its size: the art's, or the kind's own where there is no
 * art or it is empty.  eax the kind. */
int32_t partSizes(App* app, u32 item);

/* 0x4d5e40's: the menus' shape named `name` (4 characters): among those
 * known, or made from the menus' art (EA's shape of that name, made textures,
 * named); -1 where the art has none. */
int32_t shapeOf(App* app, u32 name)
{
    u32 differs;
    for (int32_t i = 0; i < kArtShapeCount(app); ++i)
    {
        differs = u32(crt::strncmp(app, kArtShapes + u32(i) * 0x14 + 0x10, name, u32(4)));
        if (differs == 0)
            return i;
    }
    u32 shape, made;
    shape = u32(ea::shapeLocated(app, kArtFile(app), name));
    if (shape == 0)
        return -1;
    made = u32(shapes::host::artTextures(app, shape, 0));
    if (made != 0)
        crt::strncpy(app, kArtShapes + made * 0x14 + 0x10, name, u32(4));
    return int32_t(made);
}

/* port: a part's width of the kinds' table as a race's pause screens take it: the art's own shape kept on a wide
 * screen (pauseArtScale).  The parts' places, the thumbs' ways and what the pointer finds all go by it.  A track is
 * drawn in two halves: an even width stays even. */
int32_t pauseWidth(App* app, int32_t width)
{
    const float across = draw2d::pauseArtScale(app).across;
    if (across == 1.0f || width <= 0)
        return width;
    const float narrowed = float(width) * across;
    return width % 2 == 0 ? std::max(2 * int32_t(narrowed * 0.5f + 0.5f), 2) : std::max(int32_t(narrowed + 0.5f), 1);
}

int32_t partSizes(App* app, u32 item)
{
    for (int32_t i = 0;; ++i)
    {
        const int32_t kind = slider(app, item).kind;
        if (i >= partsOf(app, kind))
            return kind;
        const u32 a = shapeAt(kind, i, 0), b = shapeAt(kind, i, 1);
        const u32 sizes = kPartSizes + 0x30 * u32(kind) + 8 * u32(i);
        SliderPart& p = slider(app, item).parts[i];
        if (kOverRace(app) != 0)
        {
            setHalf(app, a, -1);
            setHalf(app, b, -1);
            p.width = int16_t(pauseWidth(app, half(app, sizes)));
            p.height = half(app, sizes + 2);
        }
        else
        {
            const u32 nameB = word(app, kPartNamesB + 0x18 * u32(kind) + 4 * u32(i));
            if (nameB != 0)
            {
                const int32_t shape = shapeOf(app, nameB);

                setHalf(app, b, shape);
            }
            else
                setHalf(app, b, -1);
            const u32 nameA = word(app, kPartNamesA + 0x18 * u32(kind) + 4 * u32(i));
            if (nameA != 0)
            {
                const int32_t shape = shapeOf(app, nameA);

                setHalf(app, a, shape);
            }
            else
                setHalf(app, a, -1);
        }
        if (half(app, b) != -1)
        {
            int16_t width, height;
            shapes::host::shapeSize(app, int32_t(half(app, b)), width, height);
            slider(app, item).parts[i].width = width;
            slider(app, item).parts[i].height = height;
        }
        SliderPart& q = slider(app, item).parts[i];
        if (q.height <= 0 || q.width <= 0)
        {
            setHalf(app, b, -1);
            setHalf(app, a, -1);
            q.width = half(app, sizes);
            q.height = half(app, sizes + 2);
        }
    }
}

/* 0x46a980's: a slider's parts placed: the arrows, the track and the thumb
 * in a row about its middle -- the down arrow left of the track, the up arrow
 * right of it, the thumb on the track's start --, each as high as the
 * highest's middle.  eax: half the up arrow's height. */
u32 sliderPlaced(App* app, u32 item)
{
    SliderItem& s = slider(app, item);
    const int16_t width = int16_t(s.parts[1].width + s.parts[2].width + s.parts[3].width);
    int16_t tallest = s.parts[0].height;
    for (int p = 1; p < 4; ++p)
        if (tallest < s.parts[p].height)
            tallest = s.parts[p].height;
    const int32_t middleX = int16_t(halved(width) + s.x), middleY = int16_t(halved(tallest) + s.y);
    s.parts[0].x = int16_t(middleX - halved(s.parts[0].width));
    s.parts[0].y = int16_t(middleY - halved(s.parts[0].height));
    s.parts[1].x = int16_t(middleX - halved(s.parts[1].width));
    s.parts[1].y = int16_t(middleY - halved(s.parts[1].height));
    s.parts[2].x = int16_t(middleX - halved(s.parts[1].width) - s.parts[2].width);
    s.parts[2].y = int16_t(middleY - halved(s.parts[2].height));
    s.parts[3].x = int16_t(halved(s.parts[1].width) + middleX);
    const int32_t h3 = halved(s.parts[3].height);
    s.parts[3].y = int16_t(middleY - h3);
    return u32(h3);
}

/* 0x46c640's: a two-axis slider's parts placed about its area's middle: the
 * thumbs across on the area's middle, those up and the bar's on its top. */
u32 twoAxisPlacedParts(App* app, u32 item)
{
    SliderItem& s = slider(app, item);
    int16_t tallest = s.parts[0].height;
    for (int p = 1; p < 6; ++p)
        if (tallest < s.parts[p].height)
            tallest = s.parts[p].height;
    const int16_t middleX = int16_t(halved(s.parts[5].width) + s.x);
    const int32_t middleY = halved(tallest) + s.y;
    s.parts[5].x = int16_t(middleX - halved(s.parts[5].width));
    s.parts[5].y = int16_t(middleY - halved(s.parts[5].height));
    s.parts[0].x = int16_t(middleX - halved(s.parts[0].width));
    s.parts[0].y = int16_t(middleY - s.parts[0].height);
    s.parts[1].x = int16_t(middleX - halved(s.parts[1].width));
    s.parts[2].x = int16_t(middleX - halved(s.parts[2].width));
    s.parts[2].y = int16_t(middleY - s.parts[2].height);
    s.parts[3].x = int16_t(middleX - halved(s.parts[3].width));
    s.parts[4].x = int16_t(middleX - halved(s.parts[4].width));
    const int32_t h4 = halved(s.parts[4].height);
    s.parts[1].y = int16_t(middleY);
    s.parts[3].y = int16_t(middleY);
    s.parts[4].y = int16_t(middleY - h4);
    return u32(h4);
}

/* Placed by its row of the menus' table where it asks for it. */
void placedByRow(App* app, u32 item)
{
    SliderItem& s = slider(app, item);
    if (s.ownPlace != 0)
    {
        s.x = int16_t(half(app, kRowsX + 4 * u32(int32_t(s.row))) + 0x94);
        s.y = half(app, kRowsY + 4 * u32(int32_t(s.row)));
    }
}

/* 0x46ab10's: a slider set up: placed, its arrows' step and its value set,
 * its screen kept (and moved on two, to slide in, on the 2D screens). */
void sliderSetUp(App* app, u32 item)
{
    placedByRow(app, item);
    sliderPlaced(app, item);
    arrowStepSet(app, item, slider(app, item).arrowSteps[0], 0);
    valueSet(app, item, slider(app, item).values[0]);
    SliderItem& s = slider(app, item);
    s.shownPriority = s.priority;
    if (kOverRace(app) == 0)
    {
        s.priority = int16_t(uint16_t(s.priority) + 2);
        if (kMenuScreen(app) != 9 && s.slide == 0)
            s.slide = int16_t(uint16_t(s.y) - 0x46);
    }
}

/* 0x46c820's: a two-axis slider set up: placed, each axis's arrows' step and
 * value set. */
void twoAxisSetUp(App* app, u32 item)
{
    placedByRow(app, item);
    twoAxisPlacedParts(app, item);
    for (int32_t axis = 0; axis < 3; ++axis)
        arrowStepSet(app, item, slider(app, item).arrowSteps[axis], axis);
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        twoAxisValueSet(app, item, slider(app, item).values[axis], axis);
    }
}

/* 0x46abb0's, 0x46c8b0's: the box the pointer finds it in: at it, as wide as
 * its track and arrows (a two-axis one's area), as high as its highest part.
 * eax as the code leaves it. */
u32 sliderBoxed(App* app, u32 item)
{
    SliderItem& s = slider(app, item);
    s.boxLeft = s.x;
    s.boxTop = s.y;
    s.boxWidth = int16_t(s.parts[1].width + s.parts[2].width + s.parts[3].width);
    int32_t tallest = s.parts[0].height;
    for (int p = 1; p < 4; ++p)
        if (tallest < s.parts[p].height)
            tallest = s.parts[p].height;
    s.boxHeight = int16_t(tallest);
    return u32(int32_t(s.parts[3].height));
}

u32 twoAxisBoxed(App* app, u32 item)
{
    SliderItem& s = slider(app, item);
    s.boxLeft = s.x;
    s.boxTop = s.y;
    s.boxWidth = s.parts[5].width;
    int32_t tallest = s.parts[0].height;
    for (int p = 1; p < 6; ++p)
        if (tallest < s.parts[p].height)
            tallest = s.parts[p].height;
    s.boxHeight = int16_t(tallest);
    return u32(tallest);
}

/* ---- Their drawing ---- */

/* The menus' greying: a slider not kept from it (its demo's marks) greyed where the menus grey their
 * controls. */
void greyed(App* app, u32 item)
{
    const uint8_t menus = kMenuBits2(app);
    if ((menus & 0x20) != 0 && (uint8_t(slider(app, item).demoMark) & 1) != 0)
        return;
    if ((menus & 0x10) != 0 && slider(app, item).demoMark != 0)
        return;
    if ((kMenuBits2(app) & 0x30) != 0)
        slider(app, item).state |= menu::kGreyed;
}

/* port: the shape a slider's art keeps on a narrow screen: lower, about the row its parts stand on (`track`: its
 * track or its area).  Across nothing moves: its parts are as wide as they are to be already (pauseWidth). */
draw2d::ArtShape partsShape(App* app, const SliderPart& track)
{
    draw2d::ArtShape shape;
    shape.middle = float(track.y) + float(track.height) * 0.5f;
    shape.scale.down = draw2d::pauseArtScale(app).down;
    return shape;
}

/* A quad of the art's texture, its corners from (x0, y0) round, its texture's
 * places the 8 words at `places`, in `colour`. */
void artQuad(App* app, const draw2d::ArtShape& shape, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2,
             int32_t y2, int32_t x3, int32_t y3, u32 places, u32 colour)
{
    const auto t = [&](u32 i) { return word(app, places + 4 * i); };
    draw2d::host::texturedQuad(app, draw2d::ArtQuad{{x0, x1, x2, x3}, {y0, y1, y2, y3}, {t(0), t(2), t(4), t(6)}, {t(1), t(3), t(5), t(7)},
                        kArtTexture(app), colour, shape});
}

/* A quad of four colours, its corners from (x0, y0) round. */
void colourQuad(App* app, const draw2d::ArtShape& shape, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2,
                int32_t y2, int32_t x3, int32_t y3, u32 c0, u32 c1, u32 c2, u32 c3)
{
    draw2d::host::shadedQuad(app, draw2d::ShadedQuad{{x0, x1, x2, x3}, {y0, y1, y2, y3}, {c0, c1, c2, c3}, shape});
}

/* The clip set to a rectangle of the screen's own. */
void clipped(App* app, u32 left, u32 top, u32 right, u32 bottom)
{
    graphics::clipSet(app, nfs::s32(left), nfs::s32(top), nfs::s32(right),
                                     nfs::s32(bottom));
}

/* The screen's viewport kept in `kept`, to be put back. */
void viewportKept(App* app, Viewport& kept)
{
    kept = viewportNow(app);
}

/* 0x469680's: a slider drawn: its parts, its labels, its title, its value as a percentage (made by
 * sprintf). */
int32_t sliderDrawn(App* app, u32 item, u32 hot)
{
    FpuStatus st;
    // The viewport kept: its left, top, width and height.
    Viewport kept{};
    const auto restore = [&] { clipped(app, kept.left, kept.top, kept.width, kept.height); };
    const int32_t textHeight = 0xe;
    bool labelsShown = false;
    int32_t under = -1;
    const bool sliding = kScreensSliding(app) != 0 && kOverRace(app) == 0;
    greyed(app, item);
    u32 colour;
    if ((slider(app, item).state & menu::kGreyed) != 0)
        colour = 0x908080;
    else if (hot != 0)
    {
        under = partUnder(app, item);
        colour = 0xffe440;
    }
    else
        colour = 0xff649dfd;
    const draw2d::ArtShape own = partsShape(app, slider(app, item).parts[1]);
    const auto drawPart = [&](int32_t part) {
        const int32_t kind = slider(app, item).kind;
        const SliderPart p = slider(app, item).parts[part];
        if (half(app, shapeAt(kind, part, 1)) == -1 && kOverRace(app) == 0)
        {
            // No art: a rectangle in its kind's colour, the hot arrow or thumb framed.
            const u32 fill = word(app, kPartColours + 0x30 * u32(kind) + 8 * u32(part)) | 0xff000000;
            draw2d::host::filled(app, u32(int32_t(p.x)), u32(int32_t(p.y)), u32(int32_t(p.width)), u32(int32_t(p.height)), fill);
            if (hot == 0 || part != under || (part != 0 && part != 2 && part != 3))
                return;
            draw2d::host::outline(app, u32(int32_t(p.x)), u32(int32_t(p.y)), u32(int32_t(p.width)), u32(int32_t(p.height)), 0xffffe440);
            return;
        }
        const int32_t x = p.x, y = p.y, w = p.width, h = p.height;
        const u32 alpha = slider(app, item).alphaOn != 0 && (kRenderFlags(app) & 2) == 0
                                ? u32(slider(app, item).alpha) << 24 | 0xffffff
                                : 0xffffffff;
        if (part > 3)
            return;
        const u32 places = kPartQuads + 0xc0 * u32(kind) + 0x20 * u32(part);
        if (part == 1)
        {
            // The track.
            const SliderPart& track = slider(app, item).parts[1];
            const SliderPart& thumb = slider(app, item).parts[0];
            const int32_t slant = pauseWidth(app, 0x10);  // its ends' (the port's: the art's shape kept)
            const int32_t left = track.x + slant, top = track.y + 2, right = track.x + track.width - 1;
            const int32_t inner = track.x + track.width - slant, bottom = track.height + track.y - 2;
            if (kOverRace(app) != 0)
            {
                const int32_t hw = halved(w), middle = x + hw, foot = y + h;
                artQuad(app, own, x, y, middle, y, middle, foot, x, foot, places, alpha);
                artQuad(app, own, middle + hw, y, middle, y, middle, foot, middle + hw, foot, places, alpha);
                u32 light, dark;
                if (slider(app, item).alphaOn != 0 && (kRenderFlags(app) & 2) == 0)
                {
                    const u32 a = u32(slider(app, item).alpha) << 24;
                    dark = a | 0x15052d;
                    light = a | 0xff40;
                }
                else
                {
                    light = 0xff00ff40;
                    dark = 0xff15052d;
                }
                viewportKept(app, kept);
                const SliderPart& t0 = slider(app, item).parts[0];
                const SliderPart& t1 = slider(app, item).parts[1];
                const u32 W = u32(kScreenWidth(app)), H = u32(kScreenHeight(app));
                const u32 clipRight = onScreen((u32(t0.x + halved(t0.width)) - u32(x)) * W, kPerWidth(app));
                const u32 clipBottom = onScreen(u32(t1.height + 4) * H, kPerHeight(app));
                const u32 clipTop = onScreen(u32(y - 2) * H, kPerHeight(app));
                const u32 clipLeft = onScreen(W * u32(x), kPerWidth(app));
                clipped(app, clipLeft, clipTop, clipRight, clipBottom);
                colourQuad(app, own, left, top, inner, top, right, bottom, track.x + 1, bottom, dark,
                                   light, light, dark);
                (void)thumb;
                return restore();
            }
            if ((kRenderFlags(app) & 2) != 0)
            {
                if (half(app, shapeAt(kind, 1, 1)) == -1)
                    return;
                shapes::host::drawArt(app, u32(int32_t(half(app, shapeAt(kind, 1, 1)))), u32(x), u32(y), alpha);
                viewportKept(app, kept);
                const SliderPart& t0 = slider(app, item).parts[0];
                const u32 W = u32(kScreenWidth(app)), H = u32(kScreenHeight(app));
                const u32 clipRight = onScreen((u32(t0.x + halved(t0.width)) - u32(x)) * W, kPerWidth(app));
                const u32 clipBottom =
                    onScreen(u32(slider(app, item).parts[1].height + 4) * H, kPerHeight(app));
                const u32 clipTop = onScreen(u32(y - 2) * H, kPerHeight(app));
                const u32 clipLeft = onScreen(W * u32(x), kPerWidth(app));
                clipped(app, clipLeft, clipTop, clipRight, clipBottom);
                colourQuad(app, own, left, top, inner, top, right, bottom, track.x + 1, bottom,
                                     0xff15052d, 0xff00ff40, 0xff00ff40, 0xff15052d);
                restore();
                return;
            }
            if (half(app, shapeAt(kind, 1, 0)) != -1)
            {
                viewportKept(app, kept);
                const SliderPart& t0 = slider(app, item).parts[0];
                const u32 W = u32(kScreenWidth(app)), H = u32(kScreenHeight(app));
                const u32 clipBottom =
                    onScreen(u32(slider(app, item).parts[part].height + 4) * H, kPerHeight(app));
                const u32 clipRight = onScreen((u32(t0.x + halved(t0.width)) - u32(x)) * W, kPerWidth(app));
                const u32 clipTop = onScreen(u32(y - 2) * H, kPerHeight(app));
                const u32 clipLeft = onScreen(W * u32(x), kPerWidth(app));
                clipped(app, clipLeft, clipTop, clipRight, clipBottom);
                shapes::host::drawArt(app, u32(int32_t(half(app, shapeAt(kind, 1, 0)))), u32(x), u32(y), alpha);
                restore();
            }
            if (half(app, shapeAt(kind, part, 1)) == -1)
                return;
            viewportKept(app, kept);
            const SliderPart& t0 = slider(app, item).parts[0];
            const SliderPart& t1 = slider(app, item).parts[1];
            const int32_t thumbMiddle = t0.x + halved(t0.width);
            const u32 W = u32(kScreenWidth(app)), H = u32(kScreenHeight(app));
            const u32 clipBottom =
                onScreen(u32(slider(app, item).parts[part].height + 4) * H, kPerHeight(app));
            const u32 clipRight = onScreen(W * u32(t1.x + t1.width - thumbMiddle - 1), kPerWidth(app));
            const u32 clipTop = onScreen(u32(y - 2) * H, kPerHeight(app));
            const u32 clipLeft = onScreen(u32(thumbMiddle) * W, kPerWidth(app));
            clipped(app, clipLeft, clipTop, clipRight, clipBottom);
            shapes::host::drawArt(app, u32(int32_t(half(app, shapeAt(kind, part, 1)))), u32(x), u32(y), alpha);
            return restore();
        }
        // An arrow or the thumb: the down arrow (3) mirrored.
        int32_t x0 = x, x1 = x + w, x2 = x + w, x3 = x;
        if (part == 3)
        {
            x0 = x + w;
            x1 = x;
            x2 = x;
            x3 = x + w;
        }
        if (part == under && hot != 0)
        {
            if (kOverRace(app) != 0)
                return artQuad(app, own, x0, y, x1, y, x2, y + h, x3, y + h,
                               kHotPartQuads + 0xc0 * u32(kind) + 0x20 * u32(part), alpha);
            if (half(app, shapeAt(kind, part, 0)) != -1)
                shapes::host::drawArt(app, u32(int32_t(half(app, shapeAt(kind, part, 0)))), u32(x), u32(y), alpha);
            return;
        }
        if (kOverRace(app) != 0)
            return artQuad(app, own, x0, y, x1, y, x2, y + h, x3, y + h, places, alpha);
        if (half(app, shapeAt(kind, part, 1)) != -1)
            shapes::host::drawArt(app, u32(int32_t(half(app, shapeAt(kind, part, 1)))), u32(x), u32(y), alpha);
    };
    if (!sliding && slider(app, item).shownPriority == slider(app, item).priority)
        for (int32_t part = partsOf(app, slider(app, item).kind) - 1; part >= 0; --part)
            drawPart(part);
    // Its texts: its labels by it, its title by its alignment, its value as a
    // percentage.
    const SliderItem& s = slider(app, item);
    const int32_t boxLeft = s.boxLeft, boxTop = s.boxTop, boxWidth = s.boxWidth, boxHeight = s.boxHeight;
    const int32_t middleX = boxLeft + halved(boxWidth), middleY = boxTop + halved(boxHeight);
    if (!sliding && (s.labels[0] != 0 || s.labels[1] != 0 || s.labels[2] != 0))
    {
        text::selectFontOf(app, 0x12);
        labelsShown = true;
        const int32_t y = slider(app, item).labelsBelow == 1 ? boxTop + boxHeight : boxTop - textHeight;
        const SliderItem& t = slider(app, item);
        if (t.labels[0] != 0)
            text::host::menuTextDrawn(app, arena::text(app, t.labels[0]), u32(int32_t(t.parts[2].x)), u32(y), 0x12, 0, colour);
        if (slider(app, item).labels[1] != 0)
            text::host::menuTextDrawn(app, arena::text(app, slider(app, item).labels[1]), u32(middleX), u32(y), 0x12, 2, colour);
        const SliderItem& u = slider(app, item);
        if (u.labels[2] != 0)
            text::host::menuTextDrawn(app, arena::text(app, u.labels[2]), u32(int32_t(u.parts[3].x) + u.parts[3].width), u32(y), 0x12, 1, colour);
    }
    if (slider(app, item).title != 0)
    {
        text::selectFontOf(app, 0x12);
        const uint8_t alignment = slider(app, item).alignment <= 4 ? slider(app, item).alignment : 0;
        int32_t x, y, align;
        if (alignment == 3)
        {
            y = boxTop + boxHeight;
            if (labelsShown && slider(app, item).labelsBelow == 1)
                y += textHeight;
            align = 2;
            x = middleX;
        }
        else if (alignment == 2)
        {
            y = boxTop - textHeight;
            if (labelsShown && slider(app, item).labelsBelow == 0)
                y -= textHeight;
            align = 2;
            x = middleX;
        }
        else if (alignment == 1)
        {
            y = middleY - halved(textHeight);
            x = boxLeft + boxWidth + 0xa;
            align = 0;
        }
        else if (alignment == 4)
        {
            x = slider(app, item).titleX;
            y = slider(app, item).titleY;
            align = 0;
        }
        else if (kOverRace(app) == 0 && slider(app, item).ownPlace != 0)
        {
            const int32_t row = slider(app, item).row;
            y = int32_t(word(app, kRowsY + 4 * u32(row)));
            x = int32_t(word(app, kRowsX + 4 * u32(row)) + 0xb);
            align = 0;
        }
        else
        {
            y = middleY - halved(textHeight);
            x = boxLeft - 0xa;
            align = 1;
        }
        SliderItem& t = slider(app, item);
        t.priority = t.shownPriority;
        if (!sliding || t.alignment == 0)
        {
            int32_t at_ = x;
            if (kOverRace(app) == 0 && t.alignment == 0)
            {
                if (kScreensSliding(app) != 0)
                {
                    // Slid in from the right as its screen comes in.
                    const int32_t by = int32_t(u32(int32_t(t.y)) - word(app, kRowsY) + u32(kScreensSliding(app)) - 0x12c);
                    if (by > 0x64)
                        at_ = 0x280;
                    else if (by > 0)
                        at_ = x + by;
                    t.priority = int16_t(t.shownPriority + 2);
                }
                else if (t.slide != 0)
                {
                    // Slid in by its own count, 0x14 a frame.
                    t.priority = int16_t(t.shownPriority + 2);
                    if ((kRenderFlags(app) & 2) != 0)
                        t.slide = 0;
                    t.slide = int16_t(t.slide - 0x14);
                    if (t.slide <= 0)
                    {
                        if (t.slide < 0)
                            t.slide = 0;
                        t.priority = t.shownPriority;
                    }
                    at_ += t.slide < 0x64 ? int32_t(t.slide) : 0x64;
                }
            }
            text::host::menuTextDrawn(app, arena::text(app, slider(app, item).title), u32(at_), u32(y), 0x12, u32(align), colour);
        }
    }
    if (!sliding && slider(app, item).percent == 1)
    {
        const int32_t y = middleY - halved(textHeight);
        const Float v = snapped(app, kHundredth, slider(app, item).values[0]);

        Float p = fp::sub(Float(kPercentFrom(app)), v);
        p = -p;
        p = fp::mul(p, Float(kPercentScale(app)));
        p = fp::mul(p, Float(kPercentScale2(app)));
        const float scaled = float(p);
        st.set(Float(0.0), Float(scaled));
        const float rounded =
            float(fp::add(Float(scaled), Float(st.c0() || st.c3() ? kRoundUp(app) : kRoundDown(app))));
        const int32_t n = chopped<int32_t>(Float(rounded));
        const std::string text = formatted(app, kPercent, {u32(n), 0x25});
        textDrawn(app, nullptr, text, boxLeft + boxWidth + 0xa, y, 0x12, 0, colour);
    }
    return 0;
}

/* 0x46b3a0's: a two-axis slider drawn: its parts from the last -- its thumbs
 * across and up and its bar's thumb as quads of the art on the 3D card or
 * shapes on a 2D screen, the part under the pointer lit where `hot` asks for
 * it; its area a frame of shaded quads, its art clipped at each corner on a
 * 2D screen --, its title by its alignment, its values as percentages (made by
 * sprintf). */
int32_t twoAxisDrawn(App* app, u32 item, u32 hot)
{
    FpuStatus st;
    // The words the code keeps a part's place and size in, which its
    // percentages are placed by when it has no title (as the last part left
    // them: a two-axis slider has 6, the table at 0x55a4e0 says); the viewport
    // kept.
    u32 placeX = 0, placeY = 0, placeWidth = 0;
    Viewport kept{};
    const int32_t textHeight = 0xe;
    greyed(app, item);
    int32_t under = -1;
    u32 colour = 0xff649dfd;
    if (hot != 0)
    {
        under = partUnder(app, item);
        colour = 0xffe440;
    }
    const auto quadsOf = [&](int32_t part, bool lit) {
        return (lit ? kHotPartQuads : kPartQuads) + 0xc0 * u32(int32_t(slider(app, item).kind)) + 0x20 * u32(part);
    };
    const auto shapeDrawn = [&](int32_t shape) {
        shapes::host::drawShape(app, u32(shape), placeX, placeY);
    };
    const u32 W = u32(kScreenWidth(app)), H = u32(kScreenHeight(app));
    const draw2d::ArtShape own = partsShape(app, slider(app, item).parts[5]);
    const auto drawPart = [&](int32_t part) {
        const SliderPart p = slider(app, item).parts[part];
        placeX = u32(int32_t(p.x));
        placeY = u32(int32_t(p.y));
        placeWidth = u32(int32_t(p.width));
        const int32_t x = p.x, y = p.y, w = p.width, h = p.height;
        const int32_t kind = slider(app, item).kind;
        if (u32(part) > 5)
            return;
        if (part < 4)
        {
            // A thumb across (0, 1) or up (2, 3; mirrored).
            const bool lit = part == under;
            if (kOverRace(app) != 0)
            {
                if (part < 2)
                    return artQuad(app, own, x, y, x + w, y, x + w, y + h, x, y + h, quadsOf(part, lit), 0xffffffff);
                return artQuad(app, own, x + w, y, x, y, x, y + h, x + w, y + h, quadsOf(part, lit), 0xffffffff);
            }
            const int16_t shape = half(app, shapeAt(kind, part, lit ? 0 : 1));
            if (shape == -1)
                return;
            return shapeDrawn(shape);
        }
        if (part == 4)
        {
            // The bar's thumb.
            if (kOverRace(app) != 0)
                return artQuad(app, own, x, y, x + w, y, x + w, y + h, x, y + h, quadsOf(4, false), 0xffffffff);
            const int16_t shape = half(app, shapeAt(kind, 4, 1));
            if (shape == -1)
                return;
            return shapeDrawn(shape);
        }
        // The area: its art, a frame of shaded quads round it.
        const SliderItem& s = slider(app, item);
        const SliderPart& area = s.parts[5];
        if (kOverRace(app) != 0)
        {
            const int32_t hw = halved(w), middle = x + hw;
            artQuad(app, own, x, y, middle, y, middle, y + h, x, y + h, quadsOf(5, false), 0xffffffff);
            artQuad(app, own, middle + hw, y, middle, y, middle, y + h, middle + hw, y + h,
                            quadsOf(5, false), 0xffffffff);
            const u32 a = 0x98900010, b = 0x98186a02;
            const int32_t top = slider(app, item).parts[5].y + 4;
            const int32_t foot = slider(app, item).parts[5].y + slider(app, item).parts[5].height - 4;
            const SliderItem& t = slider(app, item);
            // Under the thumbs' edges and within the area's ends (the port's: the art's shape kept).
            const int32_t in = pauseWidth(app, 3), end = pauseWidth(app, 0x10);
            const int32_t e0 = t.parts[0].x + t.parts[0].width - in, e1 = t.parts[1].x + t.parts[1].width - in;
            const int32_t e3 = t.parts[3].x + in, e2 = t.parts[2].x + in;
            const int32_t areaLeft = t.parts[5].x + end, areaRight = t.parts[5].x + t.parts[5].width - end;
            colourQuad(app, own, areaLeft, top, e0, top, e0, foot, areaLeft, foot, a, a, a, a);
            colourQuad(app, own, e0, top, e1, top, e1, foot, e0, foot, b, b, b, b);
            colourQuad(app, own, e1, top, e3, top, e3, foot, e1, foot, a, a, a, a);
            colourQuad(app, own, e3, top, e2, top, e2, foot, e3, foot, b, b, b, b);
            colourQuad(app, own, e2, top, areaRight, top, areaRight, foot, e2, foot, a, a, a, a);
            return;
        }
        if ((kRenderFlags(app) & 2) != 0)
        {
            const int16_t shape = half(app, shapeAt(kind, 5, 1));
            if (shape != -1)
                shapeDrawn(shape);
            const u32 a = 0xff900010, b = 0xff186a02;
            const SliderItem& t = slider(app, item);
            const int32_t top = t.parts[5].y + 3, foot = t.parts[5].y + t.parts[5].height - 4;
            const int32_t e0 = t.parts[0].x + t.parts[0].width - 3, e1 = t.parts[1].x + t.parts[1].width - 3;
            const int32_t e3 = t.parts[3].x + 3, e2 = t.parts[2].x + 3;
            const int32_t areaLeft = t.parts[5].x + 0x10, areaRight = t.parts[5].x + t.parts[5].width - 0x11;
            colourQuad(app, own, areaLeft, top, e0, top, e0, foot, areaLeft, foot, a, a, a, a);
            colourQuad(app, own, e0, top, e1, top, e1, foot, e0, foot, b, b, b, b);
            colourQuad(app, own, e1, top, e3, top, e3, foot, e1, foot, a, a, a, a);
            colourQuad(app, own, e3, top, e2, top, e2, foot, e3, foot, b, b, b, b);
            colourQuad(app, own, e2, top, areaRight, top, areaRight, foot, e2, foot, a, a, a, a);
            return;
        }
        const int16_t shapeB = half(app, shapeAt(kind, 5, 1)), shapeA = half(app, shapeAt(kind, 5, 0));
        if (shapeB == -1 || shapeA == -1)
            return;
        viewportKept(app, kept);
        // The art clipped to each stretch of the area's top between the thumbs.
        const int32_t tall = h + 4, top = y - 2;
        (void)area;
        const auto stretch = [&](int32_t from, int32_t width, int16_t shape) {
            clipped(app, onScreen(u32(from) * W, kPerWidth2(app)),
                           onScreen(H * u32(top), kPerHeight2(app)),
                           onScreen(u32(width) * W, kPerWidth2(app)),
                           onScreen(u32(tall) * H, kPerHeight2(app)));
            shapeDrawn(shape);
            return;
        };
        const SliderItem& t = slider(app, item);
        const int32_t e0 = t.parts[0].x + t.parts[0].width - 3, e1 = t.parts[1].x + t.parts[1].width + 3;
        const int32_t e1l = t.parts[1].x + t.parts[1].width - 3, e3 = t.parts[3].x + 3, e2 = t.parts[2].x + 3;
        stretch(x, e0 - x, shapeA);
        stretch(e0, e1 - e0, shapeB);
        stretch(e1l, e3 - e1l, shapeA);
        stretch(e3, e2 - e3, shapeB);
        stretch(e2, x + w - e2, shapeA);
        clipped(app, kept.left, kept.top, kept.width, kept.height);
        return;
    };
    for (int32_t part = partsOf(app, slider(app, item).kind) - 1; part >= 0; --part)
        drawPart(part);
    // Its title.
    if (slider(app, item).title != 0)
    {
        const SliderItem& s = slider(app, item);
        placeX = u32(int32_t(s.boxLeft));
        placeY = u32(int32_t(s.boxTop));
        placeWidth = u32(int32_t(s.boxWidth));
        const int32_t boxLeft = s.boxLeft, boxTop = s.boxTop, boxWidth = s.boxWidth, boxHeight = s.boxHeight;
        const int32_t middleX = boxLeft + halved(boxWidth), middleY = boxTop + halved(boxHeight);
        text::selectFontOf(app, 0x12);
        const uint8_t alignment = slider(app, item).alignment <= 4 ? slider(app, item).alignment : 0;
        int32_t x, y, align;
        if (alignment == 3)
        {
            y = boxTop + boxHeight;
            x = middleX;
            align = 2;
        }
        else if (alignment == 2)
        {
            y = boxTop - textHeight;
            x = middleX;
            align = 2;
        }
        else if (alignment == 4)
        {
            x = slider(app, item).titleX;
            y = slider(app, item).titleY;
            align = 0;
        }
        else
        {
            y = middleY - halved(textHeight);
            x = boxLeft - 0xa;
            align = 1;
        }
        text::host::menuTextDrawn(app, arena::text(app, slider(app, item).title), u32(x), u32(y), 0x12, u32(align), colour);
    }
    // Its values, as percentages.
    float percents[2];
    for (int axis = 0; axis < 2; ++axis)
    {
        const Float v = snapped(app, kHundredth, slider(app, item).values[axis]);

        const float scaled = float(fp::mul(v, Float(kTwoAxisScale(app))));
        st.set(Float(0.0), Float(scaled));
        percents[axis] = float(fp::add(
            Float(scaled), Float(st.c0() || st.c3() ? kTwoAxisUp(app) : kTwoAxisDown(app))));
    }
    const int32_t across = chopped<int32_t>(Float(percents[0]));
    const int32_t up = chopped<int32_t>(Float(percents[1]));
    const std::string text = formatted(app, kTwoPercents, {u32(up), 0x25, u32(across), 0x25});
    textDrawn(app, nullptr, text, int32_t(placeX + placeWidth + 0xa), int32_t(placeY), 0x12, 0, colour);
    return 0;
}

}  // namespace

/* 0x46c950's: the slider `item` set to `value` -- a two-axis one's axis
 * `axis`; none of kind 1. */
int32_t sliderSetValueOf(App* app, u32 item, u32 value, u32 axis)
{
    const uint16_t kind = uint16_t(slider(app, item).kind);
    if (kind == 1)
        return int32_t(item);
    if (kind == 2)
        return twoAxisValueSet(app, item, value, int32_t(axis));
    return valueSet(app, item, value);
}

/* 0x46cae0's: the slider `item` drawn, worked by the mouse first where `hot`:
 * kind 2 a two-axis one, kind 1 none.  Greyed as the menus grey their
 * controls. */
int32_t sliderDrawOf(App* app, u32 item, u32 hot)
{
    greyed(app, item);
    const uint16_t kind = uint16_t(slider(app, item).kind);
    if (kind == 2)
    {
        if (hot != 0)
            twoAxisTracked(app, item);
        return twoAxisDrawn(app, item, hot);
    }
    if (kind != 1)
    {
        if (hot != 0)
            sliderTracked(app, item);
        return sliderDrawn(app, item, hot);
    }
    return 0;
}

/* 0x46cb80's: key `keyWord` (its low word: the game's code reads cx, set from the key the menu loop hands in ebx)
 * on the slider `item`: a two-axis one's or a slider's answer, 0 for none. */
int32_t sliderWidgetKeyOf(App* app, u32 item, u32 keyWord)
{
    const uint16_t kind = uint16_t(slider(app, item).kind);
    const u32 key = u32(int32_t(int16_t(keyWord)));
    if (kind == 2)
        return twoAxisKeyed(app, item, key);
    if (kind != 1)
        return sliderKeyed(app, item, key);
    return 0;
}

/* 0x46cbe0: the slider `item` laid out: what its box leaves in eax (the item
 * for kind 1). */
u32 sliderWidgetLaidOut(App* app, u32 item)
{
    const uint16_t kind = uint16_t(slider(app, item).kind);
    return kind == 2 ? twoAxisBoxed(app, item) : kind == 1 ? item : sliderBoxed(app, item);
}

/* 0x46cc10: the slider `item` hidden: its screen put back.  The answer is the item (the menu loop reads
 * none of a hide handler's answer). */
u32 sliderWidgetHiddenOf(App* app, u32 item)
{
    SliderItem& s = slider(app, item);
    const uint16_t kind = uint16_t(s.kind);
    if (kind != 1 && kind != 2)
        s.priority = s.shownPriority;
    return item;
}

/* 0x46cc50's: the slider `item` shown: its parts' art and sizes, set up (a
 * kind past 5 made a slider's), its value set (a two-axis one's axis 0). */
int32_t sliderWidgetShownOf(App* app, u32 item)
{
    const uint16_t kind = uint16_t(slider(app, item).kind);
    if (kind > 5)
        slider(app, item).kind = 0;
    if (kind == 2)
    {
        partSizes(app, item);
        twoAxisSetUp(app, item);
    }
    else if (kind != 1)
    {
        partSizes(app, item);
        sliderSetUp(app, item);
    }
    const u32 value = slider(app, item).values[0];
    const uint16_t now = uint16_t(slider(app, item).kind);
    if (now == 1)
        return int32_t(item);
    if (now == 2)
        return twoAxisValueSet(app, item, value, 0);
    return valueSet(app, item, value);
}

}  // namespace fields
}  // namespace port
}  // namespace nfs3hp
