#include "native_frontend_menuwidgets.h"
#include "game_settings.h"
#include "native_frontend.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_frontend_ealibrary.h"
#include "native_graphics.h"
#include "port_fields.h"
#include "port_shapes.h"

#include "crt.h"
#include <SDL3/SDL.h>
#include <cstring>
#include <string>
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

/* The small things the menus' widgets lean on that the linker put far from
 * them, among the movies' stream and EA's libraries, decompiled:
 *
 *   the sheets' text      a speed and a time as the results and records show them;
 *   the laps' option      2, 4 or 8 laps and their place in the list;
 *   the language's text   its block given back as the game quits;
 *   the menus' pointer    its pictures loaded, its hot spot;
 *   the menus' drawing    an art record's tiles (the widget at 0x4549c0), the
 *                         bouncing pictures' quad and its fade (the menus'
 *                         effects, render::bouncers), the colour picker's
 *                         triangle, the effects' band colour.
 *
 * What they call -- the 2D layer, the render state, sprintf, EA's bitmaps -- the
 * typed cores as C++, the rest directly.
 *
 * Each function a C++ core in frontend::menuwidgets (native_frontend_menuwidgets.h); the sheets' texts also on
 * the host (menuwidgets::host).  A core of this file is called as C++, the port's and the libraries' as typed calls. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::Float;
using nfs::u32;
using nfs::s32;

/* A double of the game's constants, as fmul qword reads it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

/* What a jb after an x87 comparison sees: below, or unordered. */
bool belowOrUnordered(const Float& a, const Float& b)
{
    return (fp::compare(a, b) & 0x100) != 0;
}

/* A record's int16, sign extended, as the game reads it: a dword, then sar 16. */
std::int32_t int16At(const Arena& arena, u32 address)
{
    return std::int16_t(arena.word(address));
}

/* ---------------------------------------------------------------------------
 * The sheets' text
 * ------------------------------------------------------------------------- */

constexpr std::uint32_t kKilometresA = 3, kKilometresB = 4;
constexpr u32 kToKilometres = 0x5404d8;      // float, 3.6
constexpr u32 kToMiles = 0x5404dc;           // float, 2.2369
constexpr u32 kSpeedFormat = 0x5404cc;       // "%5.2f"
constexpr ArenaString kNoSpeed{ 0x5404d4, "---" };

/* What metricText hands sprintf: the format and the double's two words. */
struct SpeedFormat
{
    u32 format;
    arena::Words words;
};

SpeedFormat speedFormat(const Arena& arena, float speed)
{
    if (!belowOrUnordered(Float(1.0), Float(speed)))
        return { kNoSpeed.address, arena::Words({}) };
    const std::uint32_t units = gameSettings(arena).hud[0].speedometerForm;
    const u32 toUnits = units == kKilometresA || units == kKilometresB ? kToKilometres : kToMiles;
    const double shown = fp::mul(Float(speed), Float(arena.floatAt(toUnits)));
    std::uint64_t bits;
    std::memcpy(&bits, &shown, sizeof bits);
    return { kSpeedFormat, arena::Words{u32(bits), u32(bits >> 32)} };
}

/* sprintf's text on the host. */
std::string formatted(nfs::App* app, u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(app, format, words);
    return text;
}

}  // namespace

/* 0x4cedd0: a speed in metres per second into `buffer`, in the player's
 * units; "---" for 1 or less. */
nfs::u32 frontend::menuwidgets::metricText(App* app, float speed, u32 buffer)
{
    Arena arena(app);
    const SpeedFormat f = speedFormat(arena, speed);
    return crt::sprintf(app, buffer, f.format, f.words);
}

std::string frontend::menuwidgets::host::metricText(App* app, float speed)
{
    Arena arena(app);
    const SpeedFormat f = speedFormat(arena, speed);
    return formatted(app, f.format, f.words);
}

namespace
{

constexpr u32 kToHundredths = 0x5404f8;      // double, 100/64: the game's times are in 64ths of a second
constexpr ArenaString kTimeFormat{ 0x5404e0, "%01d%c%02d%c%02d" };
constexpr u32 kMinuteMarks = 0x561b28;       // a language's mark after the minutes (bytes)
constexpr u32 kSecondMarks = 0x561b2e;       // and after the seconds
constexpr std::int32_t kHundredthsAMinute = 6000;
constexpr std::int32_t kHundredthsASecond = 100;

/* 0x4cee40's words for sprintf: minutes, seconds and hundredths with the language's marks.  The
 * parts go through 16 bits, as the game takes them. */
arena::Words timeWords(Arena& arena, u32 time)
{
    FloatMath x87(arena);
    const std::int32_t hundredths = x87.truncated(fp::mul(FloatMath::integer(std::int32_t(time)), doubleAt(arena, kToHundredths)));
    const std::int32_t minutes = std::int16_t(hundredths / kHundredthsAMinute);
    const std::int32_t pastMinute = std::int32_t(u32(hundredths) - u32(minutes) * u32(kHundredthsAMinute));
    const std::int32_t seconds = std::int16_t(pastMinute / kHundredthsASecond);
    const std::int32_t rest = std::int16_t(u32(pastMinute) - u32(seconds) * u32(kHundredthsASecond));
    const u32 language = gameSettings(arena).language;
    const u32 secondMark = arena.byte(language + kSecondMarks);
    const u32 minuteMark = arena.byte(language + kMinuteMarks);
    return arena::Words{u32(minutes), minuteMark, u32(seconds), secondMark, u32(rest)};
}

}  // namespace

/* 0x4cee40: a time into `buffer` as minutes, seconds and hundredths with the
 * language's marks. */
nfs::u32 frontend::menuwidgets::timeText(App* app, u32 time, u32 buffer)
{
    Arena arena(app);
    return crt::sprintf(app, buffer, kTimeFormat.address, timeWords(arena, time));
}

std::string frontend::menuwidgets::host::timeText(App* app, u32 time)
{
    Arena arena(app);
    return formatted(app, kTimeFormat.address, timeWords(arena, time));
}

/* ---------------------------------------------------------------------------
 * The laps' option
 * ------------------------------------------------------------------------- */

/* 0x4cf160: 2 laps the list's first place (al cleared, the rest of eax as it
 * came), 4 the second, others the third. */
nfs::u32 frontend::menuwidgets::lapsToOption(App*, u32 laps)
{
    const std::uint16_t count = std::uint16_t(laps);
    if (count == 2)
        return laps & ~0xffu;
    return count == 4 ? 1 : 2;
}

/* 0x4cf190: the laps of a place in the list. */
nfs::u32 frontend::menuwidgets::optionToLaps(App*, u32 option)
{
    const std::uint16_t place = std::uint16_t(option);
    if (place == 0)
        return 2;
    return place == 1 ? 4 : 8;
}

/* ---------------------------------------------------------------------------
 * The language's text
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kLanguageTexts = 0x563a80;     // its block, once loaded

}  // namespace

/* 0x4d1880: the language's block given back. */
void frontend::menuwidgets::freeLanguageTexts(App* app)
{
    Arena arena(app);
    const u32 texts = arena.dword(kLanguageTexts);
    if (texts != 0)
    {
        ea::purgeBlock(app, texts);
    }
    arena.setDword(kLanguageTexts, 0);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The 2D screens' quad
 * ------------------------------------------------------------------------- */

/* The four corners the 2D layer draws from, 0x20 bytes each. */
constexpr u32 kQuad = 0x563ab0;
constexpr u32 kCornerSize = 0x20;
constexpr u32 kCornerX = 0x00, kCornerY = 0x04, kCornerZ = 0x08, kCornerW = 0x0c;
constexpr u32 kCornerColour = 0x10, kCornerClip = 0x14, kCornerU = 0x18, kCornerV = 0x1c;
constexpr u32 kDepthZ = 0x563aa8, kDepthW = 0x563aac;   // floats: the 2D layer's depth

constexpr u32 corner(u32 index)
{
    return kQuad + kCornerSize * index;
}

constexpr u32 kOneBits = 0x3f800000;  // 1.0f

// The window the corners are clipped to: floats, which the game compares as
// integers, as it may positive ones.
constexpr u32 kClipW = 0x7d34f8, kClipLeft = 0x7d34fc, kClipBottom = 0x7d3500, kClipTop = 0x7d3504, kClipRight = 0x7d350c;
constexpr std::uint8_t kOffLeft = 1, kOffRight = 2, kOffBottom = 4, kOffTop = 8, kBehind = 0x10;

constexpr u32 kRenderStateTexture = 1;

/* A corner's outcode, as the game works it out in line for each corner before
 * the clipper. */
std::uint8_t clipCode(const Arena& arena, u32 at)
{
    const std::int32_t w = s32(arena.dword(at + kCornerW));
    if (w < 0 || w >= s32(arena.dword(kClipW)))
        return kBehind;
    std::uint8_t code = 0;
    const std::int32_t y = s32(arena.dword(at + kCornerY));
    if (y < 0 || y < s32(arena.dword(kClipTop)))
        code |= kOffTop;
    else if (y > s32(arena.dword(kClipBottom)))
        code |= kOffBottom;
    const std::int32_t x = s32(arena.dword(at + kCornerX));
    if (x < 0 || x < s32(arena.dword(kClipLeft)))
        code |= kOffLeft;
    else if (x > s32(arena.dword(kClipRight)))
        code |= kOffRight;
    return code;
}

/* Each corner's outcode, then the quad to the clipper. */
u32 clipAndDrawQuad(Arena& arena)
{
    for (u32 i = 0; i < 4; ++i)
        arena.setByte(corner(i) + kCornerClip, clipCode(arena, corner(i)));
    return vertices::quadClipped(arena.app(), corner(0), corner(1), corner(2), corner(3));
}

/* The quad's corners, clockwise from the top left. */
void placeCorners(Arena& arena, float left, float top, float right, float bottom)
{
    arena.setFloat(corner(0) + kCornerX, left);
    arena.setFloat(corner(0) + kCornerY, top);
    arena.setFloat(corner(1) + kCornerX, right);
    arena.setFloat(corner(1) + kCornerY, top);
    arena.setFloat(corner(2) + kCornerX, right);
    arena.setFloat(corner(2) + kCornerY, bottom);
    arena.setFloat(corner(3) + kCornerX, left);
    arena.setFloat(corner(3) + kCornerY, bottom);
}

/* The depth, the 2D layer's, on all four. */
void placeDepth(Arena& arena)
{
    const float z = float(Float(arena.floatAt(kDepthZ)));
    const float w = float(Float(arena.floatAt(kDepthW)));
    for (u32 i = 0; i < 4; ++i)
    {
        arena.setFloat(corner(i) + kCornerZ, z);
        arena.setFloat(corner(i) + kCornerW, w);
    }
}

/* The corners' texture coordinates, floats' bits, the corners in order. */
void placeTexture(Arena& arena, u32 u0, u32 v0, u32 u1, u32 v1, u32 u2, u32 v2, u32 u3, u32 v3)
{
    arena.setDword(corner(0) + kCornerU, u0);
    arena.setDword(corner(0) + kCornerV, v0);
    arena.setDword(corner(1) + kCornerU, u1);
    arena.setDword(corner(1) + kCornerV, v1);
    arena.setDword(corner(2) + kCornerU, u2);
    arena.setDword(corner(2) + kCornerV, v2);
    arena.setDword(corner(3) + kCornerU, u3);
    arena.setDword(corner(3) + kCornerV, v3);
}

/* What both drawings leave in the corners' coordinates: the whole texture,
 * the corners in order. */
void restoreTexture(Arena& arena)
{
    placeTexture(arena, 0, 0, kOneBits, 0, kOneBits, kOneBits, 0, kOneBits);
}

/* ---------------------------------------------------------------------------
 * An art record's tiles
 * ------------------------------------------------------------------------- */

constexpr u32 kDisplayFlags = 0x7a3a58;      // byte
constexpr std::uint8_t kNoTranslucency = 0x02;
constexpr u32 kInRace = 0x559234;

// An art record, 20 bytes.
constexpr u32 kArtRecords = 0x8b48bc;
constexpr u32 kArtSize = 0x14;
constexpr u32 kArtX = 0x04;                  // int16
constexpr u32 kArtHeight = 0x06;             // int16: the shape's height (kArtX is its width)
constexpr u32 kArtFirstTile = 0x10;          // int16; -1 when not loaded
constexpr u32 kArtEndTile = 0x12;            // int16: past its last
// A record's tile, 12 bytes.
constexpr u32 kTiles = 0x8b5090;
constexpr u32 kTileSize = 0x0c;
constexpr u32 kTileTexture = 0x00;
constexpr u32 kTileSide = 0x04;              // int16: its square's side, in pixels
constexpr u32 kTileColumn = 0x06;            // int16: counted leftwards from the record's x
constexpr u32 kTileRow = 0x08;               // int16

constexpr std::int32_t kTilePitch = 32;
constexpr u32 kNotLoadedFormat = 0x549630;   // "ERROR: shape %d not loaded in texture po..."

}  // namespace

/* 0x4d7560: art record `art` at (x, y), a textured square white for each of
 * its tiles, with the whole texture on it; nothing in a race or without
 * translucency. */
void frontend::menuwidgets::drawArtTiles(App* app, u32 art, std::int32_t x, std::int32_t y)
{
    Arena arena(app);
    if ((arena.byte(kDisplayFlags) & kNoTranslucency) != 0 || arena.dword(kInRace) != 0)
        return;
    const u32 record = kArtRecords + kArtSize * art;
    const std::int32_t first = int16At(arena, record + kArtFirstTile);
    if (first == -1)
    {
        // port: said in the log, once for each time it changes; the original waits for a key at every frame.
        static u32 s_said = ~0u;
        if (s_said != art)
            SDL_Log("[FE] art record %u has no tiles", unsigned(art));
        s_said = art;
        return;
    }
    placeDepth(arena);
    for (u32 i = 0; i < 4; ++i)
        arena.setDword(corner(i) + kCornerColour, 0xffffffffu);

    const std::int32_t end = int16At(arena, record + kArtEndTile);
    for (std::int32_t tile = first; tile < end; ++tile)
    {
        const u32 at = kTiles + kTileSize * u32(tile);
        placeTexture(arena, kOneBits, 0, 0, 0, 0, kOneBits, kOneBits, kOneBits);
        if (int16At(arena, at + kTileSide) == 0)
        {
            // The port's art is one texture of the shape's own size (port_shapes.cpp wholeArtOf: size 0, "the whole
            // shape"), where nfs3.exe cut it in 32-pixel squares counted leftwards, each mirrored (the u's run 1 to 0
            // across a square's top): the shape drawn whole, mirrored, on the left bars' row.  Its right edge where
            // the mirror of the compare's left bar ends (left bar at 0xd6, mirrored about the titles' centre 0x17a:
            // 0x21e, x + 0xca for the compare's x 0x154), as the PC game shows it.
            constexpr std::int32_t kMirrorRight = 2 * 0x17a - 0xd6 - 0x154;
            const std::int32_t width = int16At(arena, record + kArtX), height = int16At(arena, record + kArtHeight);
            const std::int32_t right = x + kMirrorRight, left = right - width;
            placeCorners(arena, float(left), float(y), float(right), float(y + height));
            graphics::sendState(app, kRenderStateTexture, arena.dword(at + kTileTexture));
            clipAndDrawQuad(arena);
            continue;
        }
        const Float side = FloatMath::integer(int16At(arena, at + kTileSide));
        const Float column = FloatMath::integer(std::int32_t(u32(int16At(arena, at + kTileColumn)) * kTilePitch + kTilePitch));
        const Float place = FloatMath::integer(std::int32_t(u32(int16At(arena, record + kArtX)) + u32(x)));
        const Float left = fp::sub(place, column);
        const float top = float(FloatMath::integer(std::int32_t(u32(int16At(arena, at + kTileRow)) * kTilePitch + u32(y))));
        const Float right = fp::add(left, side);
        const Float bottom = fp::add(side, Float(top));
        placeCorners(arena, float(left), top, float(right), float(bottom));
        graphics::sendState(app, kRenderStateTexture, arena.dword(at + kTileTexture));
        clipAndDrawQuad(arena);
    }
    restoreTexture(arena);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The bouncing pictures
 * ------------------------------------------------------------------------- */

// A corner's fade: full in the screen's middle, less with its distance on each axis.
constexpr u32 kFadeCentreX = 0x549684, kFadeCentreY = 0x5496a4;   // floats: -395, -225
constexpr float kFadeFull = 255.0f;  // [0x549688]
constexpr u32 kFadePerX = 0x54968c, kFadePerY = 0x5496a8;         // floats: 1/490, 1/450
constexpr double kFadeStrength = 1.5;  // [0x549694]
constexpr double kFadeTop = 255.0;  // [0x54969c]

/* A corner's distance on an axis, through a float in memory as the game takes
 * it: as it is above 0 (and when unordered), else its sign changed. */
float fadeDistance(const Arena& arena, float value, u32 centre)
{
    const float distance = float(fp::add(Float(value), Float(arena.floatAt(centre))));
    return belowOrUnordered(Float(0.0), Float(distance)) ? distance : float(-Float(distance));
}

/* What that distance takes off. */
Float fadeAlong(const Arena& arena, float distance, u32 perUnit)
{
    Float share = fp::mul(Float(distance), Float(kFadeFull));
    share = fp::mul(share, Float(arena.floatAt(perUnit)));
    return fp::mul(share, Float(kFadeStrength));
}

}  // namespace

/* 0x4d7cc0 (stdcall): the top byte of the colour of a corner at (x, y), of a
 * picture of `alpha`. */
nfs::u32 frontend::menuwidgets::cornerFade(App* app, float x, float y, u32 alpha)
{
    Arena arena(app);
    FloatMath x87(arena);
    const float awayX = fadeDistance(arena, x, kFadeCentreX);
    const Float afterX = fp::sub(Float(kFadeTop), fadeAlong(arena, awayX, kFadePerX));
    const float awayY = fadeDistance(arena, y, kFadeCentreY);
    std::int32_t level = x87.truncated(fp::sub(afterX, fadeAlong(arena, awayY, kFadePerY)));
    if (level < 0)
        level = 0;
    const std::int32_t scaled = std::int32_t(alpha * u32(level)) / 255;
    return u32(scaled) << 24;
}

namespace
{

constexpr float kTexelSize = 0.00390625f;  // [0x5496ac]; 1/256

struct Bouncer
{
    u32 texture;
    std::int32_t x, y, u, v, width, height;
    float scale;
    u32 colour;
};

}  // namespace

/* 0x4d7d90 (stdcall 0x14): a stretch of a texture drawn scaled at (x, y), the
 * colour its tint and its top byte the alpha, each corner fading by its place
 * on the screen. */
nfs::u32 frontend::menuwidgets::drawBouncer(App* app, u32 texture, std::int32_t x, std::int32_t y,
                                        std::int32_t fromU, std::int32_t fromV, std::int32_t width, std::int32_t height,
                                        float scale, u32 colour)
{
    Arena arena(app);
    const Bouncer b{ texture, x, y, fromU, fromV, width, height, scale, colour };
    const Float widthValue = FloatMath::integer(b.width);
    const Float heightValue = FloatMath::integer(b.height);
    const Float scaledWidth = fp::mul(widthValue, Float(b.scale));
    const Float scaledHeight = fp::mul(Float(b.scale), heightValue);

    placeDepth(arena);
    const float left = float(FloatMath::integer(b.x));
    const float top = float(FloatMath::integer(b.y));
    const Float right = fp::add(scaledWidth, Float(left));
    const Float bottom = fp::add(scaledHeight, Float(top));
    placeCorners(arena, left, top, float(right), float(bottom));

    const u32 alpha = b.colour >> 24;
    const u32 tint = b.colour & 0xffffff;
    for (u32 i = 0; i < 4; ++i)
    {
        const u32 fade = menuwidgets::cornerFade(app, arena.floatAt(corner(i) + kCornerX),
                                           arena.floatAt(corner(i) + kCornerY), alpha);
        arena.setDword(corner(i) + kCornerColour, tint + fade);
    }

    const Float texel = Float(kTexelSize);
    const Float u = FloatMath::integer(b.u);
    const Float v = FloatMath::integer(b.v);
    const Float uFrom = fp::mul(u, texel);
    const Float uTo = fp::mul(fp::add(u, Float(float(widthValue))), texel);
    const Float vFrom = fp::mul(v, texel);
    const Float vTo = fp::mul(texel, fp::add(v, Float(float(heightValue))));
    const auto bitsOf = [](Float value) {
        const float single = float(value);
        u32 bits;
        std::memcpy(&bits, &single, sizeof bits);
        return bits;
    };
    placeTexture(arena, bitsOf(uFrom), bitsOf(vFrom), bitsOf(uTo), bitsOf(vFrom), bitsOf(uTo), bitsOf(vTo), bitsOf(uFrom), bitsOf(vTo));

    graphics::sendState(app, kRenderStateTexture, b.texture);
    const u32 drawn = clipAndDrawQuad(arena);
    restoreTexture(arena);
    return drawn;
}

/* ---------------------------------------------------------------------------
 * The effects' band
 * ------------------------------------------------------------------------- */

/* 0x4d9180: a colour's red, green and blue scaled by `scale`/256, its alpha as
 * it is; a quarter by masks, the whole not at all.  edx is left the sum before
 * the blue. */
nfs::u32 frontend::menuwidgets::scaleColour(App* app, u32 colour, std::int32_t scale)
{
    Arena arena(app);
    constexpr std::int32_t kWhole = 0x100, kQuarter = 0x40;
    if (scale == kWhole)
        return colour;
    const u32 alpha = colour & 0xff000000;
    u32 alphaRedGreen, blue;
    if (scale == kQuarter)
    {
        alphaRedGreen = ((colour & 0xfc0000) >> 2) + alpha + ((colour & 0xfc00) >> 2);
        blue = (colour & 0xfc) >> 2;
    }
    else
    {
        const auto scaled = [scale](u32 component) {
            return u32(std::int32_t((component & 0xff) * u32(scale)) / 256);
        };
        alphaRedGreen = alpha + (scaled(colour >> 16) << 16) + (scaled(colour >> 8) << 8);
        blue = scaled(colour);
    }
    return blue + alphaRedGreen;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The menus' pointer
 * ------------------------------------------------------------------------- */

constexpr u32 kPointerKind = 0x563d3c;       // -2 none (port_draw2d.cpp)
constexpr u32 kPointerTextures = 0x563b34;   // 13 kinds of 10 frames
constexpr u32 kPointerTexturesPerKind = 0x28;
constexpr u32 kHotSpots = 0x563d4c;          // x, y for each frame of each kind
constexpr u32 kHotSpotsPerKind = 0x50;
constexpr u32 kHotSpotSize = 8;
constexpr std::int32_t kPointerKinds = 13, kPointerFrames = 10;
constexpr u32 kShapeCentreX = 0x08, kShapeCentreY = 0x0a;   // int16 of a shape
constexpr ArenaString kPointerName{ 0x5496dc, "c%02d%d" };

constexpr u32 kPointerSide = 0x20;

}  // namespace

/* 0x4daa10: the pointer's shapes, c<kind><frame>, out of their file: for each
 * there is its hot spot, and a texture.  A bitmap of 32 by 32 is made for the
 * time of it. */
nfs::u32 frontend::menuwidgets::loadPointer(App* app, u32 file)
{
    Arena arena(app);
    const u32 canvas =
        ealibrary::windowBitmapCreateDefault(app, kPointerSide, kPointerSide, kPointerSide, 0);
    for (std::int32_t kind = 0; kind < kPointerKinds; ++kind)
    {
        for (std::int32_t frame = 0; frame < kPointerFrames; ++frame)
        {
            // eax, loaded with the name for it by the game's code, is the result's again after it.
            const std::string name = crt::host::format(app, kPointerName.address,
                                                                arena::Words{u32(kind), u32(frame)});
            const u32 shape = ea::host::shapeLocated(app, file, name.c_str());
            if (shape == 0)
                continue;
            const u32 hotSpot = kHotSpots + kHotSpotsPerKind * u32(kind) + kHotSpotSize * u32(frame);
            arena.setDword(hotSpot, u32(int16At(arena, shape + kShapeCentreX)));
            arena.setDword(hotSpot + 4, u32(int16At(arena, shape + kShapeCentreY)));
            port::shapes::host::texture(
                app, kPointerTextures + kPointerTexturesPerKind * u32(kind) + 4 * u32(frame), shape,
                std::int32_t(kPointerSide), 0u);
        }
    }
    return ealibrary::windowBitmapFree(app, canvas);
}

/* 0x4dab10: the shown pointer's hot spot into *x and *y.  In a race the
 * two the code holds, for kind 0 and for kinds 8 to 11, the others left as they
 * are; in the menus its first frame's, 0 for a kind out of the table. */
void frontend::menuwidgets::pointerHotSpot(App* app, u32* x, u32* y)
{
    Arena arena(app);
    constexpr u32 kRaceFirstKind = 0, kRaceOthersFirst = 8, kRaceOthersLast = 11;
    const u32 kind = arena.dword(kPointerKind);
    if (arena.dword(kInRace) != 0)
    {
        if (kind == kRaceFirstKind)
        {
            *x = 7;
            *y = 1;
        }
        else if (kind >= kRaceOthersFirst && kind <= kRaceOthersLast)
        {
            *x = 0x10;
            *y = 0x10;
        }
    }
    else if (s32(kind) < 0 || s32(kind) >= kPointerKinds)
    {
        *x = 0;
        *y = 0;
    }
    else
    {
        const u32 spot = kHotSpots + kHotSpotsPerKind * kind;
        *x = arena.dword(spot);
        *y = arena.dword(spot + 4);
    }
    arena.setDword(kPointerKind, kind);
}

/* 0x4d88c0 (stdcall 0x14): the colour picker's triangle (0x43e310) handed on
 * to the 2D layer's as it came, its registers and the five on the stack. */
nfs::u32 frontend::menuwidgets::shadedTriangle(App* app, u32 x0, u32 y0, u32 x1, u32 y1, u32 x2,
                                           u32 y2, u32 colour0, u32 colour1, u32 colour2)
{
    return u32(port::fields::triangle(
        app, std::int32_t(x0), std::int32_t(y0), std::int32_t(x1), std::int32_t(y1), std::int32_t(x2),
        std::int32_t(y2), colour0, colour1, colour2));
}

}
