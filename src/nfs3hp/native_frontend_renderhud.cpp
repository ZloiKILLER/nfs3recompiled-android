#include "native_frontend_renderhud.h"
#include "crt.h"
#include "port_hud.h"
#include "native_vertices.h"
#include "game_settings.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_hudrecords.h"
#include "native_frontend_hudlayout.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_rendersky.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simcameras.h"
#include "native_graphics.h"
#include "native_vertices.h"
#include "port_hud.h"
#include "native_render.h"
#include "port_text.h"
#include <nfs3hp.h>
#include <SDL3/SDL.h>
#include <cstring>
#include <string>
#include <initializer_list>
#include <iterator>

/* The race's HUD, the parts of it under what port_hud.cpp and native_render.cpp
 * draw, decompiled.  All of them run on voodoo2a: nothing here is another
 * driver's, and the one test of the driver's flags ([0x7a3a58] & 2, off on
 * voodoo2a) is kept as it is.
 *
 *   setting up   the HUD's vertices as a race starts: the art's rectangles and
 *                the batches taken from the queues (0x47bc40), and its pictures,
 *                hud98.fsh with the speedometer's scale for this car's revs laid
 *                into it (0x47f590, 0x47f340, 0x47f2e0);
 *   each frame   a group's eight quads queued and taken back (0x47fbe0,
 *                0x47fcb0), the frame of element 9 fitted to the screen
 *                (0x47fd80), which kinds of element are text (0x47bc20),
 *                the standings' rows (0x47ee80), the cop's markers
 *                (0x47d480), the mark around the car a cop chases (0x47d580),
 *                a box in screen numbers (0x47d1d0), and the turn of the road
 *                in a matrix of the HUD's (0x47f090).
 *
 * The HUD's state stays in arena memory, where the port's functions read it.
 *
 * Each function is a typed core in frontend::renderhud (native_frontend_renderhud.h), in a frame of its
 * own where it hands a buffer of its frame to a function that takes it by address (fe::Locals).  A
 * core of this file calls another as C++, and the typed cores of other files too. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::Float;
using nfs::u16;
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

/* A double of the game's constants, as fld and fmul qword read it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

Float floatFrom(const Arena& arena, u32 address)
{
    return Float(arena.floatAt(address));
}

u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

float floatOf(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* What a jump after fcom, fnstsw ax and sahf reads of fp::compare's word. */
bool jumpsAbove(u16 status) { return (status & 0x4100) == 0; }
bool jumpsAboveOrEqual(u16 status) { return (status & 0x0100) == 0; }
bool jumpsBelow(u16 status) { return (status & 0x0100) != 0; }
bool jumpsBelowOrEqual(u16 status) { return (status & 0x4100) != 0; }

// The game's functions, by address.

// A corner: 0x20 bytes.  What the clipping functions read of it.
constexpr u32 kCornerBytes = 0x20;
constexpr u32 kQuadBytes = 4 * kCornerBytes;
constexpr u32 kCornerX = 0, kCornerY = 4, kCornerZ = 8, kCornerW = 0xc;
constexpr u32 kCornerColour = 0x10, kCornerClip = 0x14, kCornerU = 0x18, kCornerV = 0x1c;

// The view's limits, compared with a corner's numbers as integers.
constexpr u32 kClipFar = 0x7d34f8, kClipLeft = 0x7d34fc, kClipBottom = 0x7d3500, kClipTop = 0x7d3504, kClipRight = 0x7d350c;

constexpr u32 kDisplayFlags = 0x7a3a58;      // byte
constexpr std::uint8_t kCardWithAlpha = 2;     // not voodoo2a's
constexpr u32 kViewWidth = 0x7cdac8, kViewHeight = 0x7cdacc;
constexpr u32 kCarCount = 0x5efda0;
constexpr u32 kCars = 0x5efc48;              // by the place in the race's list

// The queues.
constexpr u32 kDialQueue = 0x749a38;
constexpr u32 kBackQueue = 0x725748;
constexpr u32 kFrameQueue = 0x700248;

constexpr u32 kWhite = 0xffffffff;
constexpr u32 kBlack = 0xff000000;

/* A corner's clip code (eight words the caller holds) as 0x4c12e0 wants it, as the game writes it out in front
 * of each call: behind the view or past its far limit 0x10; otherwise a bit for
 * each side it is past: 1 left, 2 right, 4 bottom, 8 top. */
void storeClipCode(Arena& arena, u32* corner)
{
    const u32 w = corner[kCornerW / 4];
    std::uint8_t code = 0x10;
    if ((w & 0x80000000) == 0 && s32(w) < s32(arena.dword(kClipFar)))
    {
        code = 0;
        const u32 y = corner[kCornerY / 4];
        if ((y & 0x80000000) != 0 || s32(y) < s32(arena.dword(kClipTop)))
            code |= 8;
        else if (s32(y) > s32(arena.dword(kClipBottom)))
            code |= 4;
        const u32 x = corner[kCornerX / 4];
        if ((x & 0x80000000) != 0 || s32(x) < s32(arena.dword(kClipLeft)))
            code |= 1;
        else if (s32(x) > s32(arena.dword(kClipRight)))
            code |= 2;
    }
    *(reinterpret_cast<std::uint8_t*>(corner) + kCornerClip) = code;
}

/* The colour of `count` corners. */
void paintCorners(Arena& arena, u32 corners, u32 count, u32 colour)
{
    for (u32 i = 0; i < count; ++i)
        arena.setDword(corners + i * kCornerBytes + kCornerColour, colour);
}

/* A rectangle of the art, for a quad's four corners: left and right, top and
 * bottom, as the bits of the floats. */
struct ArtRectangle
{
    u32 left, right, top, bottom;
};

void placeArt(Arena& arena, u32 quad, const ArtRectangle& art)
{
    arena.setDword(quad + kCornerU, art.left);
    arena.setDword(quad + kCornerV, art.top);
    arena.setDword(quad + kCornerBytes + kCornerU, art.right);
    arena.setDword(quad + kCornerBytes + kCornerV, art.top);
    arena.setDword(quad + 2 * kCornerBytes + kCornerU, art.right);
    arena.setDword(quad + 2 * kCornerBytes + kCornerV, art.bottom);
    arena.setDword(quad + 3 * kCornerBytes + kCornerU, art.left);
    arena.setDword(quad + 3 * kCornerBytes + kCornerV, art.bottom);
}

/* ---------------------------------------------------------------------------
 * The kinds of element that are text: 0x47bc20
 * ------------------------------------------------------------------------- */

}  // namespace

/* Eax an element's kind: 1 for the speed and the revs in figures, the laps, the
 * times, the percentage, the place and the like, 0 for the rest and past the 23
 * kinds. */
nfs::u32 frontend::renderhud::kindIsText(App*, u32 kind)
{
    constexpr u32 kLastKind = 22;
    constexpr u32 kTextKinds = 1u << 0 | 1u << 2 | 1u << 4 | 1u << 5 | 1u << 7 | 1u << 10 | 1u << 11 | 1u << 12 | 1u << 14 | 1u << 19;
    return kind <= kLastKind ? (kTextKinds >> kind) & 1 : 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The HUD's vertices as a race starts: 0x47bc40
 * ------------------------------------------------------------------------- */

// Where the art of the fixed quads is: 21 quads at 0x724790, four corners each.
constexpr u32 kFixedQuads = 0x724790;
constexpr ArtRectangle kFixedArt[] = {
    { 0x3f27a7a8, 0x3f28a8a9, 0x3f3ababb, 0x3f63e3e4 },
    { 0x3ec8c8c9, 0x3efefeff, 0x3f3ababb, 0x3f63e3e4 },
    { 0x3f018182, 0x3f26a6a7, 0x3f3ababb, 0x3f63e3e4 },
    { 0x3ea8a8a9, 0x3ec6c6c7, 0x3f57d7d8, 0x3f66e6e7 },
    { 0x3e78f8f9, 0x3e909091, 0x3f57d7d8, 0x3f66e6e7 },
    { 0x3e929293, 0x3ea6a6a7, 0x3f57d7d8, 0x3f66e6e7 },
    { 0x3d50d0d1, 0x3e3cbcbd, 0x3f44c4c5, 0x3f56d6d7 },
    { 0x3e40c0c1, 0x3ea4a4a5, 0x3f44c4c5, 0x3f56d6d7 },
    { 0x00000000, 0x3d40c0c1, 0x3f44c4c5, 0x3f56d6d7 },
    { 0x3ea6a6a7, 0x3ec6c6c7, 0x3f44c4c5, 0x3f56d6d7 },
    { 0x3e38b8b9, 0x3e74f4f5, 0x3f57d7d8, 0x3f66e6e7 },
    { 0x3f29a9aa, 0x3f4ccccd, 0x3f46c6c7, 0x3f63e3e4 },
    { 0x3ea0a0a1, 0x3eb2b2b3, 0x3f3ababb, 0x3f43c3c4 },
    { 0x00000000, 0x3d109091, 0x3f3ababb, 0x3f43c3c4 },
    { 0x3d20a0a1, 0x3d989899, 0x3f3ababb, 0x3f43c3c4 },
    { 0x3da0a0a1, 0x3de8e8e9, 0x3f3ababb, 0x3f43c3c4 },
    { 0x3df0f0f1, 0x3e1c9c9d, 0x3f3ababb, 0x3f43c3c4 },
    { 0x3e20a0a1, 0x3e44c4c5, 0x3f3ababb, 0x3f43c3c4 },
    { 0x3e48c8c9, 0x3e6ceced, 0x3f3ababb, 0x3f43c3c4 },
    { 0x3e70f0f1, 0x3e8a8a8b, 0x3f3ababb, 0x3f43c3c4 },
    { 0x3e8c8c8d, 0x3e9e9e9f, 0x3f3ababb, 0x3f43c3c4 },
};

// A corner's depth and its w, wherever the HUD sets them itself.
constexpr u32 kFlatDepth = 0x37800080, kFlatW = 0x3f7fff00;

/* The fixed quads: white, flat, and each at its place in the art. */
void setFixedQuads(Arena& arena)
{
    paintCorners(arena, kFixedQuads, u32(4 * std::size(kFixedArt)), kWhite);
    for (std::size_t q = 0; q < std::size(kFixedArt); ++q)
    {
        const u32 quad = kFixedQuads + u32(q) * kQuadBytes;
        for (u32 i = 0; i < 4; ++i)
        {
            arena.setDword(quad + i * kCornerBytes + kCornerZ, kFlatDepth);
            arena.setDword(quad + i * kCornerBytes + kCornerW, kFlatW);
        }
        placeArt(arena, quad, kFixedArt[q]);
    }
}

/* A batch of corners from a queue.  Their address, which 0x49bd10 has put in
 * `corners`. */
u32 newBatch(Arena& arena, u32 queue, u32 count, u32 corners, u32 firstNumber)
{
    frontend::hudlayout::queueTakeCorners(arena.app(), queue, count, corners, firstNumber);
    return arena.dword(corners);
}

void newWhiteBatch(Arena& arena, u32 queue, u32 count, u32 corners, u32 firstNumber)
{
    paintCorners(arena, newBatch(arena, queue, count, corners, firstNumber), count, kWhite);
}

/* Sixteen corners, four quads: the first and third white; the second and fourth a
 * point of the art each, white where [0x6fd4c8] is set and black on another point
 * where not. */
void setDialBatch(Arena& arena)
{
    constexpr u32 kSecondU = 0x3ebf0000, kSecondV = 0x3d080000, kSecondPlainU = 0x3e020000, kSecondPlainV = 0x3d080000;
    constexpr u32 kFourthU = 0x3f608000, kFourthV = 0x3c600000, kFourthPlainU = 0x3e460000, kFourthPlainV = 0x3d9c0000;
    const u32 corners = newBatch(arena, kDialQueue, 0x10, 0x791b38, 0x791ad0);
    const auto setQuad = [&](u32 quad, u32 u, u32 v, u32 plainU, u32 plainV) {
        const bool flagged = gameSettings(arena).night != 0;
        paintCorners(arena, quad, 4, flagged ? kWhite : kBlack);
        placeArt(arena, quad, flagged ? ArtRectangle{ u, u, v, v } : ArtRectangle{ plainU, plainU, plainV, plainV });
    };
    paintCorners(arena, corners, 4, kWhite);
    setQuad(corners + kQuadBytes, kSecondU, kSecondV, kSecondPlainU, kSecondPlainV);
    paintCorners(arena, corners + 2 * kQuadBytes, 4, kWhite);
    setQuad(corners + 3 * kQuadBytes, kFourthU, kFourthV, kFourthPlainU, kFourthPlainV);
}

/* Two quads, white, on the same rectangle of the art. */
void setPairBatch(Arena& arena)
{
    constexpr ArtRectangle kArt = { 0x3f358000, 0x3f700000, 0x3f380000, 0x3f430000 };
    const u32 corners = newBatch(arena, kDialQueue, 8, 0x791ae0, 0x791acc);
    paintCorners(arena, corners, 8, kWhite);
    placeArt(arena, corners, kArt);
    placeArt(arena, corners + kQuadBytes, kArt);
}

/* A back panel's eight corners: see through, but on a card with the flag. */
void setPanelBatch(Arena& arena, u32 corners, u32 firstNumber)
{
    constexpr u32 kPanelColour = 0x3f10063f, kPanelColourOpaque = 0xff10063f;
    const u32 at = newBatch(arena, kBackQueue, 8, corners, firstNumber);
    for (u32 i = 0; i < 8; ++i)
        paintCorners(arena, at + i * kCornerBytes, 1, (arena.byte(kDisplayFlags) & kCardWithAlpha) != 0 ? kPanelColourOpaque : kPanelColour);
}

/* The figures' rectangles: nine of the art's quads by the game's tables of left,
 * top, width and height in texels, half a texel in, and again thirteen quads on;
 * four of them turned back to front after those.  The rectangle counts by view,
 * cleared first. */
void setFigureBatch(Arena& arena)
{
    constexpr u32 kRectangleCounts = 0x700240;   // by view
    constexpr u32 kLefts = 0x55d370, kTops = 0x55d394, kWidths = 0x55d3b8, kHeights = 0x55d3dc;
    constexpr u32 kHalf = 0x53b420, kMinusHalf = 0x53b428;
    constexpr float kPerTexel = 0.00390625f;  // [0x53b424]
    constexpr u32 kFigures = 9, kTurnedFrom = 1, kTurnedTo = 5;
    constexpr u32 kAgain = 13 * kQuadBytes;      // the same quads, a second time
    constexpr u32 kTurned = 8 * kQuadBytes;      // the turned ones: number 1 of them is quad 9

    arena.setDword(kRectangleCounts, 0);
    arena.setDword(kRectangleCounts + 4, 0);
    const u32 corners = newBatch(arena, kDialQueue, 0x68, 0x791a58, 0x791a84);
    paintCorners(arena, corners, 0x68, kWhite);

    const Float half = floatFrom(arena, kHalf), perTexel = Float(kPerTexel), minusHalf = floatFrom(arena, kMinusHalf);
    const auto sum = [&](u32 table, u32 extent, u32 i) {
        return fp::add(floatFrom(arena, table + 4 * i), floatFrom(arena, extent + 4 * i));
    };
    for (u32 i = 0; i < kFigures; ++i)
    {
        const float left = float(fp::mul(fp::add(floatFrom(arena, kLefts + 4 * i), half), perTexel));
        const float top = float(fp::mul(fp::add(half, floatFrom(arena, kTops + 4 * i)), perTexel));
        const float right = float(fp::mul(fp::add(sum(kLefts, kWidths, i), minusHalf), perTexel));
        const float bottom = float(fp::mul(perTexel, fp::add(minusHalf, sum(kTops, kHeights, i))));
        const ArtRectangle art = { bitsOf(left), bitsOf(right), bitsOf(top), bitsOf(bottom) };
        placeArt(arena, corners + i * kQuadBytes, art);
        placeArt(arena, corners + kAgain + i * kQuadBytes, art);
    }
    for (u32 i = kTurnedFrom; i < kTurnedTo; ++i)
    {
        const float left = float(fp::mul(fp::add(sum(kLefts, kWidths, i), minusHalf), perTexel));
        const float top = float(fp::mul(fp::add(floatFrom(arena, kTops + 4 * i), half), perTexel));
        const float right = float(fp::mul(fp::add(half, floatFrom(arena, kLefts + 4 * i)), perTexel));
        const float bottom = float(fp::mul(fp::add(minusHalf, sum(kTops, kHeights, i)), perTexel));
        const ArtRectangle art = { bitsOf(left), bitsOf(right), bitsOf(top), bitsOf(bottom) };
        placeArt(arena, corners + kTurned + i * kQuadBytes, art);
        placeArt(arena, corners + kAgain + kTurned + i * kQuadBytes, art);
    }
}

/* Twenty corners kept in two places: five quads, three on the art and two whole
 * textures in colours of their own. */
void setKeptQuads(Arena& arena)
{
    constexpr u32 kFirst = 0x7244d8, kSecond = 0x724258;
    constexpr u32 kOne = 0x3f800000;
    constexpr ArtRectangle kArt[] = {
        { 0x3f268000, 0x3f448000, 0x3f648000, kOne },
        { 0x3f660000, 0x3f660000, 0x3f648000, kOne },
        { 0x3f468000, 0x3f640000, 0x3f648000, kOne },
        { 0, kOne, 0, kOne },
        { 0, kOne, 0, kOne },
    };
    constexpr u32 kColours[] = { 0xafffffff, 0xafffffff, 0xafffffff, 0x9ff73030, 0x9f477dfc };
    for (u32 q = 0; q < 5; ++q)
        for (const u32 place : { kFirst, kSecond })
        {
            const u32 quad = place + q * kQuadBytes;
            for (u32 i = 0; i < 4; ++i)
            {
                const u32 corner = quad + i * kCornerBytes;
                arena.setDword(corner + kCornerZ, kFlatDepth);
                arena.setDword(corner + kCornerW, kFlatW);
                arena.setDword(corner + kCornerColour, kColours[q]);
                arena.setDword(corner + kCornerClip, 0);
            }
            placeArt(arena, quad, kArt[q]);
        }
}

}  // namespace

/* What 0x484070 starts a race's HUD with. */
nfs::u32 frontend::renderhud::setUpHudVertices(App* app)
{
    Arena arena(app);
    constexpr u32 kGreyColour = 0xaf7f7f7f;
    // What the last of its loops leaves in eax: its last corner's offset.
    constexpr u32 kLeft = 19 * kCornerBytes;

    setFixedQuads(arena);
    newWhiteBatch(arena, kFrameQueue, 0x20, 0x791a90, 0x791a80);
    newWhiteBatch(arena, kDialQueue, 0x40, 0x791ae4, 0x791ac8);
    newWhiteBatch(arena, kDialQueue, 0x40, 0x791b34, 0x791b30);
    newWhiteBatch(arena, kDialQueue, 0xe, 0x791b2c, 0x791b24);
    newWhiteBatch(arena, kDialQueue, 0x40, 0x791a8c, 0x791ac4);
    setDialBatch(arena);
    setPairBatch(arena);
    newWhiteBatch(arena, kDialQueue, 0x40, 0x791b40, 0x791b48);
    setPanelBatch(arena, 0x791b58, 0x791b20);
    newWhiteBatch(arena, kDialQueue, 0x40, 0x791b18, 0x791ad8);
    setPanelBatch(arena, 0x791ad4, 0x791adc);
    paintCorners(arena, newBatch(arena, kDialQueue, 0x38, 0x791ac0, 0x791a88), 0x38, kGreyColour);
    setFigureBatch(arena);
    setKeptQuads(arena);
    return kLeft;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The HUD's pictures: 0x47f590, 0x47f340, 0x47f2e0
 * ------------------------------------------------------------------------- */

constexpr u32 kPictureHeader = 0x10;

}  // namespace

/* A rectangle of 32-bit pixels from one picture into another, a row at a time
 * (0x4ea4f0, memmove, which keeps ecx): eax and edx the pictures' pixels, ebx and
 * ecx the place in the first; the stack the place in the second, the pictures'
 * widths, the rectangle's width and height. */
nfs::u32 frontend::renderhud::copyRectangle(App* app, u32 from, u32 to, u32 fromX, u32 fromY, u32 toX,
                                         u32 toY, u32 fromPitch, u32 toPitch, u32 width, u32 height)
{
    from += (fromY * fromPitch + fromX) << 2;
    const u32 toStart = (toY * toPitch + toX) << 2;
    to += toStart;
    for (u32 rows = height; --rows != u32(-1);)
    {
        // memmove's ecx is kept, never read: the core takes the destination, source and count.
        ea::moveMemory(app, to, from, width << 2);
        from += fromPitch << 2;
        to += toPitch << 2;
    }
    return u32(-1);
}

namespace
{

/* The name of the scale for a car's revs, "400" to "900": by five sixths of its
 * limit. */
u32 scaleName(u32 revLimit)
{
    struct Scale
    {
        std::int32_t above;
        u32 name;
    };
    static constexpr Scale kScales[] = {
        { 0x222e, 0x53b4a8 }, { 0x203a, 0x53b4ac }, { 0x1e46, 0x53b4b0 }, { 0x1c52, 0x53b4b4 }, { 0x1a5e, 0x53b4b8 },
        { 0x186a, 0x53b4bc }, { 0x1676, 0x53b4c0 }, { 0x1482, 0x53b4c4 }, { 0x128e, 0x53b4c8 }, { 0x109a, 0x53b4cc },
    };
    const std::int32_t shown = std::int32_t(revLimit * 5) / 6;
    for (const Scale& scale : kScales)
        if (shown > scale.above)
            return scale.name;
    return 0x53b4d0;
}

}  // namespace

/* Into the picture "4444" of the file (eax): each view's car's scale ("900L", or
 * "900H" on a screen over 320 wide), side by side; and on a narrow screen "LSPD"
 * twice over at its left. */
nfs::u32 frontend::renderhud::layScalesIntoHud(App* app, u32 file)
{
    Arena arena(app);
    constexpr u32 kPictureName = 0x53b4a0;   // "4444"
    constexpr u32 kLowSuffix = 0x53b4d4, kHighSuffix = 0x53b4d8;  // "L", "H"
    constexpr u32 kNarrowName = 0x53b4dc;    // "LSPD"
    constexpr u32 kPlayerCars = 0x5efac8;
    constexpr u32 kCarData = 0x528, kDataRevLimit = 0x1c4;
    constexpr std::int32_t kNarrowWidth = 0x140;
    constexpr u32 kPitch = 0x100, kScalePitch = 0x80, kScaleSide = 0x40, kScalesX = 0x80;

    const u32 target = frontend::ealibrary::shapeFileFind(app, file, kPictureName);
    u32 views = 0;
    for (u32 seat = 0;; ++seat)
    {
        views = gameSettings(arena).playMode == 1 ? 2 : 1;
        if (std::int32_t(views) <= std::int32_t(seat))
            break;
        const u32 player = gameSettings(arena).playMode == 1 ? seat : gameSettings(arena).localPlayer;
        const u32 car = arena.dword(kPlayerCars + 4 * player);
        // The scale's name and its suffix, as the code's strcpy and strcat make them in its 8 bytes.
        std::string name = arena::text(app, scaleName(arena.dword(arena.dword(car + kCarData) + kDataRevLimit)));
        const bool narrow = std::int32_t(arena.dword(kViewWidth)) <= kNarrowWidth;
        name += arena::text(app, narrow ? kLowSuffix : kHighSuffix);
        const u32 picture = frontend::ealibrary::host::shapeFileFind(app, file, name.c_str());
        if (picture != 0)
        {
            const u32 fromX = gameSettings(arena).night != 0 ? kScaleSide : 0;
            copyRectangle(app, picture + kPictureHeader, target + kPictureHeader, fromX, 0,
                                                   (seat << 6) + kScalesX, 0, kScalePitch, kPitch, kScaleSide, kScaleSide);
        }
    }
    if (std::int32_t(arena.dword(kViewWidth)) > kNarrowWidth)
        return views;
    const u32 narrowPicture = frontend::ealibrary::shapeFileFind(app, file, kNarrowName);
    if (narrowPicture == 0)
        return 0;
    const u32 from = narrowPicture + kPictureHeader, to = target + kPictureHeader;
    copyRectangle(app, from, to, 0, 0, 0, 0, kScalePitch, kPitch, kScalePitch, kScaleSide);
    return copyRectangle(app, from, to, 0, 0, 0, kScaleSide, kScalePitch, kPitch, kScalePitch,
                                                  kScaleSide);
}

/* hud98.fsh read: its "1555" and its "4444", with the scales laid in first, made
 * textures for 0x791a94 and 0x791ae8, the file let go, and the cabin's instruments
 * loaded.  The screen kept alive between each (0x4a33d0). */
nfs::u32 frontend::renderhud::loadHudPictures(App* app)
{
    Arena arena(app);
    constexpr u32 kFileFormat = 0x53b4e4;    // "%shud98.fsh"
    constexpr u32 kArtFolder = 0x7a29b4;
    constexpr u32 kPlainName = 0x53b4f0;     // "1555"
    constexpr u32 kAlphaName = 0x53b4a0;     // "4444"
    constexpr u32 kPlainTexture = 0x791a94, kAlphaTexture = 0x791ae8;

    const std::string path = crt::host::format(app, kFileFormat, arena::Words{kArtFolder});
    const u32 file = ea::host::loadWhole(app, path.c_str(), 0x10);
    if (file == 0)
        return 0;
    frontend::raceloading::stopCheck(app);
    frontend::rendereffects::loadShapeTexture(app, file, kPlainName, 0x20, kPlainTexture, 3);
    frontend::raceloading::stopCheck(app);
    layScalesIntoHud(app, file);
    frontend::raceloading::stopCheck(app);
    const u32 alphaMode = (arena.byte(kDisplayFlags) & kCardWithAlpha) != 0 ? 3 : 7;
    frontend::rendereffects::loadShapeTexture(app, file, kAlphaName, 0x100, kAlphaTexture, alphaMode);
    frontend::raceloading::stopCheck(app);
    ea::purgeBlock(app, file);
    frontend::raceloading::stopCheck(app);
    return graphics::cabinLoaded(app);
}

namespace
{

/* ---------------------------------------------------------------------------
 * Eight quads queued and taken back: 0x47fbe0, 0x47fcb0
 * ------------------------------------------------------------------------- */

/* The quad of the four corners from `first` queued on `queue` (0x49bd30, `queue` true) or taken off it
 * (0x49bdc0), the fourth corner the word the code pushes.  What it leaves in eax. */
u32 quadCall(Arena& arena, bool queued, u32 queue, u32 first)
{
    if (queued)
        return u32(port::text::quadQueued(arena.app(), queue, first, first + 1, first + 2, first + 3));
    return u32(port::text::quadUnqueued(arena.app(), queue, first, first + 1, first + 2, first + 3));
}

/* A group's eight quads, the corners numbered on from eax, on the dials' queue. */
u32 eightQuads(Arena& arena, bool queued, u32 first)
{
    u32 result = 0;
    for (u32 q = 0; q < 8; ++q)
        result = quadCall(arena, queued, kDialQueue, first + 4 * q);
    return result;
}

}  // namespace

/* 0x47fbe0: a group's eight quads queued. */
nfs::u32 frontend::renderhud::queueEightQuads(App* app, u32 first)
{
    Arena arena(app);
    return eightQuads(arena, true, first);
}

/* 0x47fcb0: a group's eight quads taken out of the queue. */
nfs::u32 frontend::renderhud::unqueueEightQuads(App* app, u32 first)
{
    Arena arena(app);
    return eightQuads(arena, false, first);
}

/* ---------------------------------------------------------------------------
 * The frame of element 9: 0x47fd80
 * ------------------------------------------------------------------------- */

/* Set around its rectangle (0x47f650) and queued, eight quads; then each of its
 * four sides that comes off the screen pulled back to the screen's edge, and the
 * three quads of that side taken out of the queue. */
nfs::u32 frontend::renderhud::fitFrameToScreen(App* app)
{
    Arena arena(app);
    constexpr u32 kFrameCorners = 0x791a90, kFrameFirst = 0x791a80;
    constexpr u32 kBox = 0x7497e8;           // left, top, right, bottom

    const u32 width = arena.dword(kViewWidth);
    const u32 corners = arena.dword(kFrameCorners);
    const u32 first = arena.dword(kFrameFirst);
    const u32 height = arena.dword(kViewHeight);
    render::hudFrameBuilt(app, corners, arena.dword(kBox + 4), arena.dword(kBox), arena.dword(kBox + 0xc), arena.dword(kBox + 8));
    for (u32 q = 0; q < 8; ++q)
        quadCall(arena, true, kFrameQueue, first + 4 * q);
    const auto takeOut = [&](u32 quad) { return quadCall(arena, false, kFrameQueue, first + 4 * quad); };
    const auto setFour = [&](u32 a, u32 b, u32 c, u32 d, float value) {
        for (const u32 at : { a, b, c, d })
            arena.setFloat(corners + at, value);
    };

    // Past the right.
    if (!jumpsAbove(fp::compare(FloatMath::integer(std::int32_t(width)), floatFrom(arena, corners + 0x120))))
    {
        setFour(0x2c0, 0x2a0, 0xc0, 0xa0, float(FloatMath::integer(std::int32_t(width - 1))));
        takeOut(2);
        takeOut(3);
        takeOut(4);
    }
    // Past the left.
    if (!jumpsBelowOrEqual(fp::compare(Float(0.0), floatFrom(arena, corners))))
    {
        setFour(0x2e0, 0x280, 0xe0, 0x80, 0.0f);
        takeOut(0);
        takeOut(6);
        takeOut(7);
    }
    // Past the top.
    if (!jumpsBelowOrEqual(fp::compare(Float(0.0), floatFrom(arena, corners + 4))))
    {
        setFour(0x3a4, 0x384, 0x1a4, 0x184, 0.0f);
        takeOut(0);
        takeOut(1);
        takeOut(2);
    }
    // Past the bottom.  With nothing to do, the answer is the comparison's word.
    const u16 status = fp::compare(FloatMath::integer(std::int32_t(height)), floatFrom(arena, corners + 0x244));
    if (jumpsAbove(status))
        return status;  // no caller reads the answer
    setFour(0x3e4, 0x3c4, 0x1e4, 0x1c4, float(FloatMath::integer(std::int32_t(height - 1))));
    takeOut(4);
    takeOut(5);
    return takeOut(6);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The standings' rows: 0x47ee80
 * ------------------------------------------------------------------------- */

}  // namespace

/* `from` the car looked from.  A row for each place of the race in order: the car's
 * number, name and picture, the gap to the car looked from, none for one that is out
 * (states 3 and 4), and a colour for ahead of it, it and behind; after them the
 * cars without a place that are wrecked.  Their count at 0x7254f8. */
void frontend::renderhud::prepareStandings(App* app, u32 from)
{
    Arena arena(app);
    constexpr u32 kRowCount = 0x7254f8;
    constexpr u32 kRowBytes = 24;
    constexpr u32 kRowName = 0x7254fc, kRowPicture = 0x725500, kRowGap = 0x725504, kRowColour = 0x725508;
    constexpr u32 kRowUnplaced = 0x72550c, kRowNumber = 0x725510;
    constexpr u32 kCarPlace = 0x2bc, kCarNumber = 0x1f0, kCarRecord = 0x220, kCarFlags = 0x200, kCarState = 0x2c4;
    constexpr u32 kNameInRecord = 0x34;
    constexpr std::uint8_t kCarOut = 1;
    constexpr u32 kStateArrested = 3, kStateWrecked = 4;
    constexpr u32 kPictures = 0x793098;
    constexpr u32 kColourAhead = 0xffa01010, kColourBehind = 0xff008c00, kColourHere = 0xfff0f0f0;

    const auto outIn = [&](u32 car, u32 state) {
        return (arena.byte(car + kCarFlags) & kCarOut) != 0 && arena.dword(car + kCarState) == state;
    };
    const std::int32_t ownPlace = std::int32_t(arena.dword(from + kCarPlace));
    u32 rows = 0;
    for (std::int32_t place = 1; place <= std::int32_t(arena.dword(kCarCount)); ++place)
    {
        for (std::int32_t i = 0; i < std::int32_t(arena.dword(kCarCount)); ++i)
        {
            const u32 car = arena.dword(kCars + 4 * u32(i));
            if (u32(place) != arena.dword(car + kCarPlace))
                continue;
            const u32 row = rows * kRowBytes;
            arena.setDword(row + kRowNumber, arena.dword(car + kCarNumber));
            arena.setDword(row + kRowName, arena.dword(car + kCarRecord) + kNameInRecord);
            arena.setDword(row + kRowUnplaced, 0);
            arena.setDword(row + kRowPicture, arena.dword(kPictures + 4 * arena.dword(car + kCarNumber)));
            if (outIn(car, kStateArrested) || outIn(car, kStateWrecked))
                arena.setDword(row + kRowGap, 0);
            else
            {
                const u32 gap = place > ownPlace ? 0 - port::hud::standingsGapOf(arena.app(), from, car)
                                                   : port::hud::standingsGapOf(arena.app(), car, from);
                arena.setDword(row + kRowGap, gap);
            }
            arena.setDword(row + kRowColour, place < ownPlace ? kColourAhead : place > ownPlace ? kColourBehind : kColourHere);
            ++rows;
            break;
        }
    }
    for (std::int32_t i = 0; i < std::int32_t(arena.dword(kCarCount)); ++i)
    {
        const u32 car = arena.dword(kCars + 4 * u32(i));
        if (arena.dword(car + kCarPlace) != 0 || !outIn(car, kStateWrecked))
            continue;
        const u32 row = rows * kRowBytes;
        arena.setDword(row + kRowNumber, arena.dword(car + kCarNumber));
        arena.setDword(row + kRowColour, kColourHere);
        arena.setDword(row + kRowName, arena.dword(car + kCarRecord) + kNameInRecord);
        arena.setDword(row + kRowGap, 0);
        arena.setDword(row + kRowUnplaced, 1);
        ++rows;
        arena.setDword(row + kRowPicture, arena.dword(kPictures + 4 * arena.dword(car + kCarNumber)));
    }
    arena.setDword(kRowCount, rows);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The cop's markers: 0x47d480
 * ------------------------------------------------------------------------- */

}  // namespace

/* A view and its car.  A cop with someone to chase and one of the view's rows
 * in pursuit (kind 7) has the markers set for that one; any other has their corners
 * taken out of the queue.  When they come or go, the view's list of what is shown
 * has their box added, or its last taken away. */
void frontend::renderhud::updateCopMarkers(App* app, u32 view, u32 car)
{
    Arena arena(app);
    constexpr u32 kMarkersColour = 0x8f004f00;
    constexpr u32 kCarChased = 0x624, kCarFlags = 0x200;
    constexpr std::uint8_t kCarIsCop = 0x20;
    constexpr u32 kRows = 0x725278, kRowsPerView = 0x140, kRowBytes = 0x28, kRowInPursuit = 7;
    constexpr u32 kMarkersShown = 0x700230, kMarkersWereShown = 0x700238;
    constexpr u32 kMarkerCorners = 0x791ac8;
    constexpr u32 kBoxes = 0x749878, kBoxesPerView = 0x170;

    const u32 chased = arena.dword(car + kCarChased);
    bool anyInPursuit = false;
    for (std::int32_t i = 0; i < std::int32_t(arena.dword(kCarCount)); ++i)
        if (arena.dword(view * kRowsPerView + u32(i) * kRowBytes + kRows) == kRowInPursuit)
            anyInPursuit = true;
    if ((arena.byte(car + kCarFlags) & kCarIsCop) != 0 && anyInPursuit && chased != 0)
        arena.setDword(kMarkersShown + 4 * view,
                       u32(port::hud::markersOf(app, view, car, chased, kMarkersColour)));
    else
    {
        unqueueEightQuads(app, (view << 5) + arena.dword(kMarkerCorners));
        arena.setDword(kMarkersShown + 4 * view, 0);
    }
    const u32 shown = arena.dword(kMarkersShown + 4 * view);
    if (shown == arena.dword(kMarkersWereShown + 4 * view))
        return;
    arena.setDword(kMarkersWereShown + 4 * view, shown);
    if (shown == 0)
    {
        frontend::hudrecords::groupDropLast(app, view);
        return;
    }
    const u32 box = kBoxes + view * kBoxesPerView;
    port::hud::fourIntegersAppendedOf(app, view, arena.dword(box + 4), arena.dword(box),
                                                              arena.dword(box + 0xc), arena.dword(box + 8));
}

namespace
{

/* ---------------------------------------------------------------------------
 * A box: 0x47d1d0
 * ------------------------------------------------------------------------- */

}  // namespace

/* Four corners in screen numbers and a colour, on the stack: filled (the ninth
 * argument nonzero) or as four lines, without a texture. */
void frontend::renderhud::drawBox(App* app, u32 x0, u32 y0, u32 x1, u32 y1, u32 x2, u32 y2,
                                   u32 x3, u32 y3, u32 filled, u32 colour)
{
    Arena arena(app);
    // The four corners (eight words each), the code's frame words as a C++ array.
    u32 corners[4 * kCornerBytes / 4];
    const u32 place[8] = { x0, y0, x1, y1, x2, y2, x3, y3 };
    // Four corners of a blank quad (nfs3.exe 0x47ba70): eight words each, 0.99998 and white.
    constexpr u32 kBlankQuad[32] = { 0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0, 0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0,
                                     0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0, 0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0 };
    constexpr u32 kStateTexture = 1;
    u32* const first = corners;
    u32* const second = first + kCornerBytes / 4;
    u32* const third = first + 2 * kCornerBytes / 4;
    u32* const fourth = first + 3 * kCornerBytes / 4;
    std::memcpy(corners, kBlankQuad, sizeof corners);
    for (u32 i = 0; i < 4; ++i)
    {
        u32* const corner = first + i * kCornerBytes / 4;
        corner[kCornerX / 4] = place[2 * i];
        corner[kCornerY / 4] = place[2 * i + 1];
        corner[kCornerColour / 4] = colour;
    }
    for (u32 i = 0; i < 4; ++i)
        storeClipCode(arena, first + i * kCornerBytes / 4);
    graphics::sendState(app, kStateTexture, 0);
    if (filled != 0)
    {
        vertices::quadClippedOn(app, first, second, third, fourth);
        return;
    }
    render::lineDrawnOn(app, first, second);
    render::lineDrawnOn(app, second, third);
    render::lineDrawnOn(app, third, fourth);
    render::lineDrawnOn(app, fourth, first);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The mark around the car a cop chases: 0x47d580
 * ------------------------------------------------------------------------- */

/* A quad's four corners, x and y. */
struct MarkCorners
{
    float x0, y0, x1, y1, x2, y2, x3, y3;
};

/* Where the mark is: its middle on the screen, the corners' depth and w, and the
 * sizes of its parts for the screen's width. */
struct Mark
{
    u32* quad;       // the corners (eight words each), the code's frame words
    float x, y;        // the middle
    u32 z, w;
    Float outer;       // the green frame's outside, from the middle
    Float inner;       // and its inside
    Float gapFrom;     // half the outside: where the gap in its top and bottom starts
    Float square;      // the inside of the square that closes on the car
    Float squareEdge;  // and its outside
};

void setMarkDepth(Arena&, const Mark& mark)
{
    for (u32 i = 0; i < 4; ++i)
    {
        mark.quad[i * kCornerBytes / 4 + kCornerZ / 4] = mark.z;
        mark.quad[i * kCornerBytes / 4 + kCornerW / 4] = mark.w;
    }
}

/* A quad of the mark: its corners, their clip codes, drawn. */
void drawMarkQuad(Arena& arena, const Mark& mark, const MarkCorners& c)
{
    u32* const quad = mark.quad;
    const float xy[8] = { c.x0, c.y0, c.x1, c.y1, c.x2, c.y2, c.x3, c.y3 };
    for (u32 i = 0; i < 4; ++i)
    {
        quad[i * kCornerBytes / 4 + kCornerX / 4] = bitsOf(xy[2 * i]);
        quad[i * kCornerBytes / 4 + kCornerY / 4] = bitsOf(xy[2 * i + 1]);
    }
    for (u32 i = 0; i < 4; ++i)
        storeClipCode(arena, quad + i * kCornerBytes / 4);
    vertices::quadClippedOn(arena.app(), quad, quad + kCornerBytes / 4, quad + 2 * kCornerBytes / 4,
                            quad + 3 * kCornerBytes / 4);
}

/* The green frame around the car, in the blank quad's colour: its top in two parts,
 * its right side, its bottom in two parts, its left side.  Each sum and difference
 * in the original's order: the float it stores is what the next corner copies. */
void drawMarkFrame(Arena& arena, const Mark& mark)
{
    const Float x(mark.x), y(mark.y);
    const Float inner = mark.inner, outer = mark.outer, gapFrom = mark.gapFrom;
    {
        const float top = float(fp::sub(y, inner));
        const float left = float(fp::sub(x, outer));
        const float gap = float(fp::sub(x, gapFrom));
        const float bottom = float(fp::sub(y, outer));
        setMarkDepth(arena, mark);
        drawMarkQuad(arena, mark, { left, top, gap, top, gap, bottom, left, bottom });
    }
    {
        const float top = float(fp::sub(y, inner));
        const float right = float(fp::add(x, outer));
        const float gap = float(fp::add(x, gapFrom));
        const float bottom = float(fp::sub(y, outer));
        setMarkDepth(arena, mark);
        drawMarkQuad(arena, mark, { gap, top, right, top, right, bottom, gap, bottom });
    }
    {
        const float top = float(fp::sub(y, inner));
        const float right = float(fp::add(x, outer));
        const float side = float(fp::add(x, inner));
        const float bottom = float(fp::add(y, inner));
        drawMarkQuad(arena, mark, { side, top, right, top, right, bottom, side, bottom });
    }
    {
        const float gap = float(fp::sub(x, gapFrom));
        const float low = float(fp::add(y, outer));
        const float left = float(fp::sub(x, outer));
        const float high = float(fp::add(y, inner));
        drawMarkQuad(arena, mark, { gap, high, gap, low, left, low, left, high });
    }
    {
        const float right = float(fp::add(x, outer));
        const float low = float(fp::add(outer, y));
        const float gap = float(fp::add(x, gapFrom));
        const float high = float(fp::add(y, inner));
        drawMarkQuad(arena, mark, { right, high, right, low, gap, low, gap, high });
    }
    {
        const float top = float(fp::add(y, inner));
        const float left = float(fp::sub(x, outer));
        const float side = float(fp::sub(x, inner));
        const float bottom = float(fp::sub(y, inner));
        drawMarkQuad(arena, mark, { side, top, left, top, left, bottom, side, bottom });
    }
}

/* The square's four sides, in a colour. */
void drawMarkSquare(Arena& arena, const Mark& mark, u32 colour)
{
    const Float x(mark.x), y(mark.y);
    const Float square = mark.square, edge = mark.squareEdge;
    setMarkDepth(arena, mark);
    for (u32 i = 0; i < 4; ++i)
        mark.quad[i * kCornerBytes / 4 + kCornerColour / 4] = colour;
    {
        const float inside = float(fp::sub(y, square));
        const float right = float(fp::add(x, square));
        const float left = float(fp::sub(x, square));
        const float outside = float(fp::sub(y, edge));
        drawMarkQuad(arena, mark, { left, inside, right, inside, right, outside, left, outside });
    }
    {
        const float top = float(fp::sub(y, square));
        const float outside = float(fp::add(x, edge));
        const float inside = float(fp::add(x, square));
        const float bottom = float(fp::add(y, square));
        drawMarkQuad(arena, mark, { inside, top, outside, top, outside, bottom, inside, bottom });
    }
    {
        const float right = float(fp::add(x, square));
        const float outside = float(fp::add(y, edge));
        const float left = float(fp::sub(x, square));
        const float inside = float(fp::add(y, square));
        drawMarkQuad(arena, mark, { right, inside, right, outside, left, outside, left, inside });
    }
    {
        const float bottom = float(fp::add(y, square));
        const float outside = float(fp::sub(x, edge));
        const float inside = float(fp::sub(x, square));
        const float top = float(fp::sub(y, square));
        drawMarkQuad(arena, mark, { inside, bottom, outside, bottom, outside, top, inside, top });
    }
}

/* The car's place to the screen as the view's camera has it.  What the mark takes
 * of it: the middle, the depth and its w. */
void projectMark(Arena& arena, Mark& mark, u32 view, const float* place)
{
    constexpr u32 kViewPosition = 0x38, kViewAxes = 0x44;
    constexpr u32 kCentreX = 0x5600a4, kCentreY = 0x5600a8, kScaleX = 0x56009c, kScaleY = 0x5600a0;
    constexpr u32 kNearDepth = 0x37800080;

    const Float px = Float(place[0]), py = Float(place[1]), pz = Float(place[2]);
    const u32 axes = view + kViewAxes;
    const auto axis = [&](u32 column) {
        return fp::add(fp::add(fp::mul(px, floatFrom(arena, axes + column)), fp::mul(py, floatFrom(arena, axes + 0xc + column))),
                       fp::mul(pz, floatFrom(arena, axes + 0x18 + column)));
    };
    const float turnedX = float(axis(0)), turnedY = float(axis(4)), turnedZ = float(axis(8));
    const float eyeX = float(fp::add(floatFrom(arena, view + kViewPosition), Float(turnedX)));
    const float eyeY = float(fp::add(floatFrom(arena, view + kViewPosition + 4), Float(turnedY)));
    float eyeZ = float(fp::add(floatFrom(arena, view + kViewPosition + 8), Float(turnedZ)));
    if ((bitsOf(eyeZ) & 0x7fffffff) == 0)
        eyeZ = floatOf(kNearDepth);
    const float w = float(fp::div(Float(1.0), Float(eyeZ)));
    mark.x = float(fp::add(fp::mul(fp::mul(floatFrom(arena, kScaleX), Float(w)), Float(eyeX)), floatFrom(arena, kCentreX)));
    mark.y = float(fp::add(fp::mul(fp::mul(floatFrom(arena, kScaleY), Float(w)), Float(eyeY)), floatFrom(arena, kCentreY)));
    mark.z = bitsOf(eyeZ);
    mark.w = bitsOf(w);
}

}  // namespace

/* Eax a view, edx a row of the view's list in pursuit, ebx the screen's width.  Around
 * the row's car, while it is under 300 away: a green frame, sized for the screen, and
 * inside it a square that closes on the car and goes from cyan to red as it comes
 * nearer, flashing (bit 4 of the race's clock) once close. */
void frontend::renderhud::drawPursuitMark(App* app, u32 view, u32 row, u32 screenWidth)
{
    Arena arena(app);
    // The mark's four corners (eight words each), the code's frame words as a C++ array.
    u32 corners[4 * kCornerBytes / 4];
    // Four corners of a green quad (nfs3.exe 0x47baf0): eight words each, the colour 0x8f00ff00.
    constexpr u32 kBlankQuad[32] = { 0, 0, 0, 0, 0x8f00ff00, 0, 0, 0, 0, 0, 0, 0, 0x8f00ff00, 0, 0, 0,
                                     0, 0, 0, 0, 0x8f00ff00, 0, 0, 0, 0, 0, 0, 0, 0x8f00ff00, 0, 0, 0 };
    constexpr u32 kViewNumber = 4, kViewEye = 8;
    constexpr u32 kRowCar = 0x72529c, kRowsPerView = 0x140, kRowBytes = 0x28;
    constexpr u32 kCarPlace = 0x98;
    constexpr float kOuterSize = 22.0f;  // [0x53b42c]
    constexpr float kInnerSize = 2e+01f;  // [0x53b434]
    constexpr float kPerWidth = 0.0015625f;  // [0x53b430]; 22, 20 and 1/640
    constexpr float kEdgeSize = 2.0f;  // [0x53b450]
    constexpr u32 kFarthest = 0x53b438;      // a double, 300.0
    constexpr double kBrightest = 255.0;  // [0x53b440]
    constexpr double kPerFarthest = 0.003333333333333333;  // [0x53b448]; 1/300
    constexpr u32 kHalf = 0x53b458;          // a double
    constexpr u32 kClock = 0x7d3684;
    constexpr std::uint8_t kFlashBit = 0x10;
    constexpr std::int32_t kFlashFrom = 0xc8;
    constexpr u32 kStateTexture = 1;
    constexpr u32 kFlatView = 0x7cdb88, kRaceView = 0x7cdac0;

    float place[3];
    const Float width = FloatMath::integer(std::int32_t(screenWidth));
    const float widthStored = float(width);
    const Float perWidth = Float(kPerWidth);
    const float outer = float(fp::mul(fp::mul(width, Float(kOuterSize)), perWidth));
    const float inner = float(fp::mul(fp::mul(Float(widthStored), Float(kInnerSize)), perWidth));

    const u32 car = arena.dword(arena.dword(view + kViewNumber) * kRowsPerView + row * kRowBytes + kRowCar);
    std::memcpy(place, &app->getMemory<float>(car + kCarPlace), sizeof place);
    std::memcpy(corners, kBlankQuad, sizeof corners);
    const Float distance = frontend::simopponents::host::quickDistanceOf(app, place, vertices::vec::floats(app, view + kViewEye));

    const Float edgeSize = fp::mul(fp::mul(Float(widthStored), Float(kEdgeSize)), perWidth);
    const Float farthest = doubleAt(arena, kFarthest);
    const Float nearness = fp::sub(farthest, distance);
    const Float brightness = fp::mul(nearness, Float(kBrightest));
    const Float perFarthest = Float(kPerFarthest);
    const float square = float(fp::mul(fp::mul(nearness, perFarthest), Float(inner)));
    const double redChopped = crt::chop(app, fp::mul(perFarthest, brightness));
    const std::int32_t red = fp::toInteger<s32>(redChopped);
    const float squareEdge = float(fp::add(edgeSize, Float(square)));
    const u16 status = fp::compare(distance, farthest);
    if (jumpsAbove(status))
        return;

    Mark mark;
    mark.quad = corners;
    projectMark(arena, mark, view, place);
    mark.outer = Float(outer);
    mark.inner = Float(inner);
    mark.gapFrom = fp::mul(Float(outer), doubleAt(arena, kHalf));
    mark.square = Float(square);
    mark.squareEdge = Float(squareEdge);

    graphics::sendState(app, kStateTexture, 0);
    frontend::raceloop::useClip(app, kFlatView);
    drawMarkFrame(arena, mark);
    if (red < kFlashFrom || (arena.byte(kClock) & kFlashBit) == 0)
    {
        const u32 fade = 0xff - u32(red);
        drawMarkSquare(arena, mark, 0xff000000 | (u32(red) << 16) | (fade << 8) | fade);
    }
    frontend::raceloop::useClip(app, kRaceView);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The road's turn in a matrix of the HUD's: 0x47f090
 * ------------------------------------------------------------------------- */

/* A number of a slice of the track: the top byte of the dword at `at`, signed,
 * from -1 to 1, as the game's fixed point has it. */
Float sliceNumber(const Arena& arena, u32 at)
{
    constexpr double kPerFixed = 1.52587890625e-05;  // [0x53b460]; 1/65536
    const u32 fixed = u32(s32(arena.dword(at)) >> 24) << 9;
    return fp::mul(FloatMath::integer(std::int32_t(fixed)), Float(kPerFixed));
}

/* The turn, as a share of a whole one: folded so that facing back along the road
 * counts as facing along it, and kept between 0.02 and 0.12 either way. */
float foldedTurn(const Arena& arena, Float turn)
{
    constexpr u32 kMinusHalf = 0x53b474;
    constexpr float kFoldAbove = 0.25f;  // [0x53b470]
    constexpr double kFoldBelow = -0.25;  // [0x53b478]
    constexpr u32 kPlusHalf = 0x53b480;      // a float
    constexpr float kLeastAbove = 0.02f;  // [0x53b484]
    constexpr double kLeastBelow = -0.02;  // [0x53b488]
    constexpr float kMostAbove = 0.12f;  // [0x53b490]
    constexpr double kMostBelow = -0.12;  // [0x53b498]
    constexpr u32 kLeast = 0x3ca3d70a, kMinusLeast = 0xbca3d70a, kMost = 0x3df5c28f, kMinusMost = 0xbdf5c28f;

    float folded = float(turn);
    if (!jumpsBelowOrEqual(fp::compare(turn, Float(kFoldAbove))))
        folded = float(-fp::add(Float(folded), floatFrom(arena, kMinusHalf)));
    if (!jumpsAboveOrEqual(fp::compare(Float(folded), Float(kFoldBelow))))
        folded = float(-fp::add(Float(folded), floatFrom(arena, kPlusHalf)));

    bool checkMost = true;
    if (!jumpsAboveOrEqual(fp::compare(Float(0.0), Float(folded)))
        && !jumpsAboveOrEqual(fp::compare(Float(folded), Float(kLeastAbove))))
        folded = floatOf(kLeast);
    else if (!jumpsBelow(fp::compare(Float(0.0), Float(folded)))
             && !jumpsBelowOrEqual(fp::compare(Float(folded), Float(kLeastBelow))))
    {
        folded = floatOf(kMinusLeast);
        checkMost = false;
    }
    if (checkMost && !jumpsBelowOrEqual(fp::compare(Float(folded), Float(kMostAbove))))
        folded = floatOf(kMost);
    if (!jumpsAboveOrEqual(fp::compare(Float(folded), Float(kMostBelow))))
        folded = floatOf(kMinusMost);
    return folded;
}

}  // namespace

/* A car.  First the look the table by [0x55d2d8] asks for (look 4, applied, or
 * none).  Then where the other table by it says so: the road's turn at the car's slice
 * against the car's axes (two dot products and their angle), and the identity turned
 * by that and scaled, into 0x791a5c. */
void frontend::renderhud::turnMatrixToRoad(App* app, u32 car)
{
    Arena arena(app);
    constexpr u32 kMode = 0x55d2d8;
    constexpr u32 kModeHasLook = 0x55d304, kModeHasTurn = 0x55d2dc;
    constexpr u32 kSelectedLook = 0x55b088, kTurnLook = 4, kFirstLook = 0;
    constexpr u32 kCarSlice = 0x1c, kCarAxes = 0xd8;
    constexpr u32 kSlices = 0x5dd948, kSliceBytes = 36;
    constexpr u32 kSliceFirstVector = 0x11, kSliceSecondVector = 0x15;
    constexpr double kMinusOne = -1.0;  // [0x53b468]
    // The identity matrix (nfs3.exe 0x47bb70).
    constexpr u32 kIdentity[9] = { 0x3f800000, 0, 0, 0, 0x3f800000, 0, 0, 0, 0x3f800000 };
    // eax, edx two matrices, ebx where to.  By address: the eax it leaves is this function's answer, and
    // its core hands back none.
    constexpr u32 kResult = 0x791a5c;
    constexpr u32 kResultScale = 0x3d4ccccd; // a float, 0.05
    float rotated[9] = {};
    float scaled[9] = {};
    float start[9] = {};
    float vector[3] = {};

    if (arena.dword(kModeHasLook + 4 * arena.dword(kMode)) == 0)
        arena.setDword(kSelectedLook, kFirstLook);
    else
    {
        arena.setDword(kSelectedLook, kTurnLook);
        frontend::rendersky::sparksOnScreen(app);
    }
    const u32 mode = arena.dword(kMode);
    if (arena.dword(kModeHasTurn + 4 * mode) == 0)
        return;

    const auto setVector = [&](u32 at) {
        const u32 slice = arena.dword(kSlices) + arena.dword(car + kCarSlice) * kSliceBytes + at;
        vector[0] = float(sliceNumber(arena, slice));
        vector[1] = float(sliceNumber(arena, slice + 1));
        vector[2] = float(sliceNumber(arena, slice + 2));
    };
    std::memcpy(start, kIdentity, sizeof start);
    setVector(kSliceFirstVector);
    const Float firstDot = Float(vertices::vec::dot(vertices::vec::floats(app, car + kCarAxes), vector));
    setVector(kSliceSecondVector);
    float against = float(firstDot);
    float along = float(Float(vertices::vec::dot(vertices::vec::floats(app, car + kCarAxes), vector)));
    if (gameSettings(arena).backwards != 0)
    {
        const Float minusOne = Float(kMinusOne);
        against = float(fp::mul(Float(against), minusOne));
        along = float(fp::mul(minusOne, Float(along)));
    }
    const float turn = foldedTurn(arena, frontend::simcameras::angleOfFloatsValue(app, bitsOf(along),
                                                                                                 bitsOf(against)));
    frontend::simcameras::host::rotateY(app, start, bitsOf(turn), rotated);
    frontend::simcameras::host::rotateX(app, start, kResultScale, scaled);
    vertices::vec::multiply(rotated, scaled, vertices::vec::floats(app, kResult));
}

}
