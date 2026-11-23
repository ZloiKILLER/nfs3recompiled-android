#include "native_frontend_hudrecords.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_frontend.h"
#include "crt.h"
#include "native_frontend_hudelements.h"
#include "native_frontend_hudlayout.h"
#include "port_hud.h"
#include "port_text.h"
#include "native_render.h"
#include <nfs3hp.h>
#include <game_float.h>
#include <cstring>

/* The race HUD's small functions, decompiled: what src/nfs3hp/port_hud.cpp and
 * the race's the game's code call.
 *
 *   the 3D letters' looks   the records the race's big messages are drawn with
 *                           (native_render.cpp reads them), which the HUD sets
 *                           up as a race starts and the countdown changes;
 *   the HUD's records       what its keys toggle, per player and racer or cop
 *                           (native_frontend_hudedit.cpp edits the same ones);
 *   its panes and rects     rebuilt, refreshed, zoomed;
 *   its surface             the 32-byte vertices and the index list at 0x793108;
 *   its text                drawn to a right edge, the fonts' surfaces begun,
 *                           a character's drop.
 *
 * All of the game's state stays in arena memory.  What a function gives back is what the game's function
 * gave, where a caller reads it.
 *
 * Each function is a typed core in frontend::hudrecords (native_frontend_hudrecords.h).  A core of this file
 * calls another, and those of the HUD's other files (native_frontend_hudelements.cpp, _hudz.cpp), as C++
 *, and the typed cores of other files too. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::Float;
using nfs::u32;
using nfs::s32;

/* fild, fld and 0x4dfd56 with fistp (fe::FloatMath's) as plain values: no x87 behind them. */
class FloatMath
{
public:
    explicit FloatMath(Arena& arena) : m_guest(arena) {}
    static Float integer(std::int32_t value) { return Float(s32(value)); }
    Float load(u32 address) const { return Float(m_guest.floatAt(address)); }
    std::int32_t truncated(const Float& value)
    {
        const double chopped = crt::chop(m_guest.app(), double(value));
        return fp::toInteger<s32>(chopped);  // fistp
    }

private:
    Arena& m_guest;
};

/* ---------------------------------------------------------------------------
 * The 3D letters' looks
 * ------------------------------------------------------------------------- */

constexpr u32 kSelectedLook = 0x55b088;          // which one the setters work on; -1 none
constexpr u32 kLooks = 0x55b08c;
constexpr u32 kLookBytes = 0x238;
constexpr u32 kNoLook = 0xffffffff;

constexpr u32 kLookKind = 0x00;                  // kFlat, kDirectional or kLit
constexpr u32 kLookInUse = 0x04;                 // the setters leave a look with 0 here alone
constexpr u32 kLookColours = 0x08;               // kFlat's three
constexpr u32 kLookDirectionalColour = 0x14;
constexpr u32 kLookDirection = 0x20;             // kDirectional's: three words
constexpr u32 kLookTexture = 0x2c;
constexpr u32 kLookLights = 0x30;                // kLightCount of kLightBytes
constexpr u32 kLookLightCount = 0x230;
constexpr u32 kLookLightCountAgain = 0x234;

constexpr std::uint32_t kFlat = 0, kDirectional = 3, kLit = 4;

constexpr u32 kLightCount = 8;
constexpr u32 kLightBytes = 0x40;
constexpr u32 kLightCleared = 0x00;              // set to 0 as a light is added
constexpr u32 kLightSecond = 0x04;
constexpr u32 kLightFirst = 0x08;
constexpr u32 kLightUsed = 0x0c;
constexpr u32 kLightThird = 0x10;
constexpr u32 kLightPosition = 0x28;             // three words

constexpr u32 kNoLookForLight = 0xfffffffe;      // 0x4771c0's answers past a light's number
constexpr u32 kLightsFull = 0xffffffff;

/* The selected look's address, -1's too: the setters work it out before they
 * look at the number. */
u32 lookAt(u32 number)
{
    return kLooks + number * kLookBytes;
}

bool lookUsable(const Arena& arena, u32 number, u32 look)
{
    return number != kNoLook && arena.dword(look + kLookInUse) != 0;
}

/* Three words copied one at a time, as the game copies them: `from` may be
 * anywhere, the look itself too. */
void copyTriple(Arena& arena, u32 to, u32 from)
{
    for (u32 i = 0; i < 3; ++i)
        arena.setDword(to + 4 * i, arena.dword(from + 4 * i));
}

}  // namespace

/* 0x474d50: the selected look's lights off, if it has any.  It does not look
 * at the number: its callers have.  It gives back the look's offset when there
 * was nothing to do, and the lights' count when there was. */
nfs::u32 frontend::hudrecords::clearLights(App* app)
{
    Arena arena(app);
    const u32 number = arena.dword(kSelectedLook);
    const u32 look = lookAt(number);
    if (arena.dword(look + kLookLightCount) == 0)
        return number * kLookBytes;
    arena.setDword(look + kLookLightCountAgain, 0);
    arena.setDword(look + kLookLightCount, 0);
    for (u32 i = 0; i < kLightCount; ++i)
        arena.setDword(look + kLookLights + i * kLightBytes + kLightUsed, 0);
    return kLightCount;
}

/* 0x477070: the selected look flat, in three colours; its lights go. */
nfs::u32 frontend::hudrecords::setFlat(App* app, u32 first, u32 second, u32 third)
{
    Arena arena(app);
    const u32 number = arena.dword(kSelectedLook);
    const u32 look = lookAt(number);
    if (!lookUsable(arena, number, look))
        return look;
    arena.setDword(look + kLookKind, kFlat);
    arena.setDword(look + kLookColours, first);
    arena.setDword(look + kLookColours + 4, second);
    arena.setDword(look + kLookColours + 8, third);
    // The game's code hands it the look, which it does not read.
    return clearLights(app);
}

/* 0x477170: the selected look lit from one direction, as the countdown has
 * it; its lights go. */
nfs::u32 frontend::hudrecords::setDirectional(App* app, u32 colour, u32 direction)
{
    Arena arena(app);
    const u32 number = arena.dword(kSelectedLook);
    const u32 look = lookAt(number);
    if (!lookUsable(arena, number, look))
        return look;
    arena.setDword(look + kLookKind, kDirectional);
    arena.setDword(look + kLookDirectionalColour, colour);
    copyTriple(arena, look + kLookDirection, direction);
    // The game's code hands it the look, which it does not read.
    return clearLights(app);
}

/* 0x4771c0: a light added to the selected look, into the first free of its
 * eight: its number, or kNoLookForLight, or kLightsFull. */
nfs::u32 frontend::hudrecords::addLight(App* app, u32 first, u32 position, u32 third, u32 second)
{
    Arena arena(app);
    const u32 number = arena.dword(kSelectedLook);
    const u32 look = lookAt(number);
    if (!lookUsable(arena, number, look))
    {
        return kNoLookForLight;
    }
    arena.setDword(look + kLookKind, kLit);
    u32 index = 0;
    while (index < kLightCount && arena.dword(look + kLookLights + index * kLightBytes + kLightUsed) != 0)
        ++index;
    if (index == kLightCount)
    {
        return kLightsFull;
    }
    const u32 light = look + kLookLights + index * kLightBytes;
    arena.setDword(light + kLightCleared, 0);
    arena.setDword(light + kLightUsed, 1);
    arena.setDword(light + kLightSecond, second);
    arena.setDword(light + kLightThird, third);
    arena.setDword(light + kLightFirst, first);
    copyTriple(arena, light + kLightPosition, position);
    const u32 count = arena.dword(look + kLookLightCount) + 1;
    const u32 countAgain = arena.dword(look + kLookLightCountAgain) + 1;
    arena.setDword(look + kLookLightCount, count);
    arena.setDword(look + kLookLightCountAgain, countAgain);
    return index;
}

/* 0x477470: the selected look's texture. */
nfs::u32 frontend::hudrecords::setTexture(App* app, u32 texture)
{
    Arena arena(app);
    const u32 number = arena.dword(kSelectedLook);
    const u32 look = lookAt(number);
    if (lookUsable(arena, number, look))
        arena.setDword(look + kLookTexture, texture);
    return look;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The HUD's records and panes
 * ------------------------------------------------------------------------- */

constexpr u32 kPaneUp = 0x791b1c;
constexpr u32 kRebuildAfterDefaults = 0x55d440;  // native_frontend_hudedit.cpp reads it

constexpr u32 kMapScaleOne = 0x3f800000;         // 1.0f, its bits: compared as a word

constexpr u32 kCarFlags = 0x200;                 // byte
constexpr std::uint8_t kCarIsCop = 0x20;
constexpr u32 kElements = 23;

constexpr u32 kPaneResults = 0x7925d0;           // by view: what 0x481f90 gave
constexpr u32 kPaneColours = 0x792880;           // by view: which of the box's colours

/* In split screen view 0 has player 1's record and view 1 player 2's. */
u32 playerOfView(const Arena& arena, u32 view)
{
    return view + (gameSettings(arena).playMode == 1 ? 1 : 0);
}

/* Whether the car a view follows is a cop's: which of the player's records. */
u32 copOfView(Arena& arena, u32 view)
{
    const u32 car = carstate::targetOfCamera(arena.app(), view);
    return (arena.byte(car + kCarFlags) & kCarIsCop) != 0 ? 1 : 0;
}

void toggle(u32& field)
{
    field = field == 0 ? 1 : 0;
}

}  // namespace

/* 0x484260: a view's HUD on or off, its pane set afresh.  Only view 0 has one
 * outside split screen.  With no pane up yet and kNetPlayers at 2 it is on, not
 * toggled, and in split screen the other view's pane is set too. */
void frontend::hudrecords::toggleShown(App* app, u32 view)
{
    Arena arena(app);
    const u32 player = playerOfView(arena, view);
    const u32 cop = copOfView(arena, view);
    if (view != 0 && gameSettings(arena).playMode != 1)
        return;
    u32& shown = gameSettings(arena).hudOf(player, cop).shown;
    if (arena.dword(kPaneUp) == 0 && gameSettings(arena).replayMode == 2)
    {
        shown = 1;
        const bool split = gameSettings(arena).playMode == 1;
        arena.setDword(kPaneUp, 1);
        if (split)
        {
            port::hud::hudPaneSetOf(app, 1 - view);
        }
    }
    else
    {
        toggle(shown);
    }
    port::hud::hudPaneSetOf(app, view);
}

/* 0x484450: the rear-view mirror on or off, in a race of one view only. */
void frontend::hudrecords::toggleRearView(App* app)
{
    Arena arena(app);
    if (gameSettings(arena).playMode == 1 || gameSettings(arena).replayMode != 0)
        return;
    const u32 cop = copOfView(arena, 0);
    toggle(gameSettings(arena).hudOf(0, cop).rearView);
    port::hud::hudPaneSetOf(app, 0u);
}

/* 0x485640: a view's pane, its elements and its band made afresh. */
nfs::u32 frontend::hudrecords::rebuildView(App* app, u32 view)
{
    Arena arena(app);
    port::hud::hudPaneSetOf(app, view);
    for (u32 element = 0; element < kElements; ++element)
        hudelements::rebuildElement(app, view, element);
    return render::hudBandBuilt(app, view);
}

/* 0x48ccf0: where a view's map pane is now, and from that which colour its
 * box takes: 0 at scale 1, 1 at any other, 2 with no place at all. */
nfs::u32 frontend::hudrecords::refreshPane(App* app, u32 view)
{
    Arena arena(app);
    const u32 player = playerOfView(arena, view);
    const u32 cop = copOfView(arena, view);
    const u32 scale = gameSettings(arena).hudOf(player, cop).mapScaleBits;
    const u32 place = hudlayout::mapPaneIsSmall(app, view);
    arena.setDword(kPaneResults + 4 * view, place);
    const u32 colour = place == 0 ? 2 : scale == kMapScaleOne ? 0 : 1;
    arena.setDword(kPaneColours + 4 * view, colour);
    return place;
}

/* 0x48eb60: the zoom stepped in view 0 and, in split screen, in view 1. */
void frontend::hudrecords::stepZoom(App* app, u32 step)
{
    Arena arena(app);
    // 0x48ea20's core, its frame where the game's call puts it.
    port::hud::zoomStepOf(app, 0u, step);
    if (gameSettings(arena).playMode == 1)
    {
        port::hud::zoomStepOf(app, 1u, step);
    }
}

namespace
{

/* ---------------------------------------------------------------------------
 * The HUD's rectangle groups
 * ------------------------------------------------------------------------- */

constexpr u32 kGroupCounts = 0x55d694;           // by group: how many rectangles (0x487350 adds them)

/* ---------------------------------------------------------------------------
 * The HUD's surface
 * ------------------------------------------------------------------------- */

constexpr u32 kSurfaceVertexCount = 0x00;
constexpr u32 kSurfaceVertices = 0x04;           // kSurfaceSize of kVertexBytes
constexpr u32 kSurfaceIndices = 0x8004;          // kSurfaceSize words
constexpr u32 kSurfaceSize = 0x400;
constexpr u32 kVertexBytes = 0x20;
constexpr u32 kVertexU = 0x08;
constexpr u32 kVertexV = 0x0c;
constexpr u32 kVertexFlags = 0x14;
constexpr u32 kInsideTexelLow = 0x37800080;      // a float just above 1/65536
constexpr u32 kInsideTexelHigh = 0x3f7fff00;     // a float just below 1

}  // namespace

/* 0x49bef0: a surface empty, its indices in order, its vertices at the same
 * texture coordinates.  It gives back the size. */
nfs::u32 frontend::hudrecords::resetSurface(App* app, u32 surface)
{
    Arena arena(app);
    arena.setDword(surface + kSurfaceVertexCount, 0);
    for (u32 i = 0; i < kSurfaceSize; ++i)
    {
        const u32 vertex = surface + kSurfaceVertices + i * kVertexBytes;
        arena.setDword(surface + kSurfaceIndices + i * 4, i);
        arena.setDword(vertex + kVertexU, kInsideTexelLow);
        arena.setDword(vertex + kVertexV, kInsideTexelHigh);
        arena.setDword(vertex + kVertexFlags, 0);
    }
    return kSurfaceSize;
}

/* 0x49bf40: `pairs` pairs of vertices taken from a surface, the first one's
 * address put at `first`. */
nfs::u32 frontend::hudrecords::takeVertices(App* app, u32 surface, u32 pairs, u32* first)
{
    Arena arena(app);
    *first = (surface + kSurfaceVertices + arena.dword(surface + kSurfaceVertexCount) * kVertexBytes);
    arena.setDword(surface + kSurfaceVertexCount, arena.dword(surface + kSurfaceVertexCount) + pairs * 2);
    return surface;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The HUD's text
 * ------------------------------------------------------------------------- */

constexpr u32 kFontSurface = 0x7f74c0, kFontTexture = 0x83f6ac;
constexpr u32 kFont2Surface = 0x81b4d0, kFont2Texture = 0x83f6d8;
constexpr u32 kFont = 0x840184;
constexpr u32 kCharacterSize = 0x84018c;         // a float
constexpr u32 kCharacterDrops = 0x83fa60;        // int8, by font and character
constexpr u32 kFontCharacters = 0xe0;

}  // namespace

namespace
{

auto measuredWidth(nfs::App* app, u32 text) { return port::text::textMeasuredWithOverhang(app, text); }
auto measuredWidth(nfs::App* app, const char* text) { return port::text::host::textMeasuredWithOverhang(app, text); }
void drawnText(nfs::App* app, u32 text, std::int32_t x, std::int32_t y) { port::text::textDrawn(app, text, x, y); }
void drawnText(nfs::App* app, const char* text, std::int32_t x, std::int32_t y) { port::text::host::textDrawn(app, text, x, y); }

/* drawTextToRightEdge of a text in the game's memory (u32) or on the host (const char*). */
template <class Text>
void textToRightEdge(nfs::App* app, Text text, u32 right, u32 y)
{
    Arena arena(app);
    const auto measured = measuredWidth(app, text);
    const Float width = measured.value;
    FloatMath math(arena);
    const std::int32_t left = math.truncated(fp::sub(Float(s32(right)), width));
    drawnText(app, text, left, std::int32_t(y));
}

}  // namespace

/* 0x4d10e0: a text ending at x `right`, at `y`.  The width of the text comes into
 * the sum; the drawing's own width is dropped. */
void frontend::hudrecords::drawTextToRightEdge(App* app, u32 text, u32 right, u32 y)
{
    textToRightEdge(app, text, right, y);
}

void frontend::hudrecords::drawTextToRightEdge(App* app, const char* text, u32 right, u32 y)
{
    textToRightEdge(app, text, right, y);
}

/* 0x4d1310: the two fonts' surfaces begun, each with its own texture. */
nfs::u32 frontend::hudrecords::beginFontSurfaces(App* app)
{
    Arena arena(app);
    hudlayout::queueStart(app, kFontSurface, arena.dword(kFontTexture));
    return hudlayout::queueStart(app, kFont2Surface, arena.dword(kFont2Texture));
}

/* 0x4d14f0: how far a character of the font drops, at the character size. */
nfs::u32 frontend::hudrecords::characterDrop(App* app, u32 code)
{
    Arena arena(app);
    const std::uint8_t character = std::uint8_t(code);
    const u32 at = kCharacterDrops + character + arena.dword(kFont) * kFontCharacters;
    const Float drop = Float(s32(std::int8_t(arena.byte(at))));
    FloatMath math(arena);
    return u32(math.truncated(fp::mul(drop, Float(arena.floatAt(kCharacterSize)))));
}

/* 0x484220: as a race ends, the flag that has the HUD's defaults rebuild it taken down. */
void frontend::hudrecords::clearRebuildFlag(App* app)
{
    Arena arena(app);
    arena.setDword(kRebuildAfterDefaults, 0);
}

/* 0x487340: a group of the HUD's rectangles empty. */
nfs::u32 frontend::hudrecords::groupClearCount(App* app, u32 group)
{
    Arena arena(app);
    arena.setDword(kGroupCounts + group * 4, 0);
    return group;
}

/* 0x4873c0: a group's last rectangle gone, if it has one. */
void frontend::hudrecords::groupDropLast(App* app, u32 group)
{
    Arena arena(app);
    const u32 offset = group * 4;
    const u32 count = arena.dword(kGroupCounts + offset);
    if (count != 0)
        arena.setDword(kGroupCounts + offset, count - 1);
}

/* 0x497590 (stdcall 8): the length of the vector x, y on the stack (its thunk leaves it on the
 * x87's stack). */
double frontend::hudrecords::vectorLength(App* app, u32 xBits, u32 yBits)
{
    NFS2_USE(app);
    float xValue, yValue;
    std::memcpy(&xValue, &xBits, sizeof xValue);
    std::memcpy(&yValue, &yBits, sizeof yValue);
    const Float x(xValue);
    const Float y(yValue);
    const Float xSquared = fp::mul(x, x);
    const Float ySquared = fp::mul(y, y);
    return fp::sqrt(fp::add(xSquared, ySquared));
}

}
