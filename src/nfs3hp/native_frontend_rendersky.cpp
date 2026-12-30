#include "native_frontend_rendersky.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_frontend.h"
#include "crt.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_graphics.h"
#include "native_vertices.h"
#include "port_snd.h"
#include "port_sound_calls.h"
#include "port_text.h"
#include <nfs3hp.h>
#include <cmath>
#include <cstring>

/* The race's sky and what stands with it, decompiled:
 *
 *   the fog's states  0xe and 0xf, the density and the colour, only on a driver
 *                     with a depth bias (voodoo2a's is 4): 0x470a60 to 0x470b90;
 *   the sky's rings   0x479680, 0x4799d0 and 0x479b90, each a band of eight
 *                     quads round the camera, nine points by nine, in the gradient
 *                     tables' colours or a cloud texture from 0x6ff95c, the last
 *                     moved by the wind's table at 0x7001e8;
 *   the sun           0x479ed0, its quad on the screen;
 *   the sky's colour  0x47a4c0, the flat quad of a split screen in the tunnel,
 *                     and the fog's colour in state 3;
 *   the dome's grid   0x47ae10, thirteen points by thirteen, made as the track
 *                     loads and smoothed in twenty passes;
 *   the weather       0x47b5c0, each tick's flash, its cell on the grid and the
 *                     clouds' drift, and 0x47b3a0, the flash on the grid;
 *   the rest          the sky's polygon list's two ends, the quad's record, the
 *                     sparks on the screen, a string's width in the race's font.
 *
 * All of it stays in arena memory, and the x87's arithmetic goes through fp:: in the
 * original's order.
 *
 * Each function is a typed core in frontend::rendersky (native_frontend_rendersky.h), its points and
 * vectors C++ arrays, in a frame of its own only where the game's vertices go out of it with what
 * the code never wrote in them, or a callee takes them by address (fe::Locals).  A core of this
 * file calls another as C++, and the typed cores of other files too. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

bool wideCorrections(nfs::App* app);  // nfs3hp_main.cpp: whether the view needs the sky and the fog fitted to its width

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

// The render states.
constexpr u32 kStateRaceFogColour = 3;
constexpr u32 kStateFogDensity = 0xe;
constexpr u32 kStateFogColour = 0xf;

// Their settings.
constexpr u32 kDepthBias = 0x7a3a64;         // the driver's; voodoo2a's is 4
constexpr u32 kFogAmountKept = 0x678b40;
constexpr u32 kFogColourKept = 0x678b44;
constexpr u32 kDriverOnCard = 0x7a3a60;
constexpr u32 kDriverFlags = 0x7a3a58;       // word; voodoo2a's is 0x10
constexpr std::uint16_t kDriversAlphaFromNoise = 0x1e0;

// The race's clock and view.
constexpr u32 kTicks = 0x7d3684;
constexpr u32 kViewMatrix = 0x7a3d58;
constexpr u32 kViewShift = 0x7a3d4c;
constexpr u32 kScreenScaleX = 0x56009c, kScreenScaleY = 0x5600a0;
constexpr u32 kScreenCentreX = 0x5600a4, kScreenCentreY = 0x5600a8;

// The screen's bounds, as a float's bits are compared.
constexpr u32 kClipDepth = 0x7d34f8, kClipLeft = 0x7d34fc, kClipBottom = 0x7d3500, kClipTop = 0x7d3504,
                kClipRight = 0x7d350c;

// A view: its height over the track, and its matrices.
constexpr u32 kViewHeight = 0xc;
constexpr u32 kViewSkyMatrix = 0x14;
constexpr u32 kViewCameraMatrix = 0x44;

// A polygon's record (0x4bbf80), with its four vertices after it.
constexpr u32 kPolygonBytes = 0xa0;
constexpr u32 kPolygonA = 4, kPolygonFlags = 6;
constexpr u32 kPolygonVertices = 8;          // four pointers
constexpr u32 kPolygonTexture = 0x18;
constexpr u32 kPolygonVertex0 = 0x20;
constexpr u32 kVertexBytes = 0x20;
constexpr u32 kVertexDwords = kVertexBytes / 4;
constexpr u32 kVertexW = 0xc, kVertexColour = 0x10, kVertexClip = 0x14, kVertexU = 0x18, kVertexV = 0x1c;
constexpr u32 kPolygonNoDepth = 4;           // the quad's flag not set
constexpr u32 kOpaque = 0xff000000;

constexpr u32 kFloatOne = 0x3f800000;
constexpr u32 kFloatTiny = 0x37800080;       // what stands in for a depth of zero
constexpr u32 kNoSign = 0x7fffffff;
constexpr u32 kSign = 0x80000000;

constexpr std::uint16_t kCompareBelow = 0x100;  // fcom's c0, what sahf makes cf

Float fld(const Arena& arena, u32 address)
{
    return Float(arena.floatAt(address));
}

/* A double of the game's constants, as fld and fmul qword read it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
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

/* What the jumps after fcom, fnstsw and sahf read. */
bool jumpAbove(std::uint16_t status) { return status == 0; }
bool jumpBelowOrEqual(std::uint16_t status) { return status != 0; }
bool jumpAboveOrEqual(std::uint16_t status) { return (status & kCompareBelow) == 0; }

void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

struct Vector
{
    float x, y, z;
};

/* The vector at `vector` by the matrix at `matrix`, as all these functions inline it:
 * each row's three products added in the matrix's order, a float's precision each. */
Vector rotated(const Arena& arena, const float* vector, u32 matrix)
{
    const Float x = Float(vector[0]), y = Float(vector[1]), z = Float(vector[2]);
    const Float a0 = fp::mul(x, fld(arena, matrix));
    const Float a1 = fp::mul(x, fld(arena, matrix + 4));
    const Float a2 = fp::mul(x, fld(arena, matrix + 8));
    const Float b0 = fp::mul(y, fld(arena, matrix + 0xc));
    const Float b1 = fp::mul(y, fld(arena, matrix + 0x10));
    const Float b2 = fp::mul(y, fld(arena, matrix + 0x14));
    const Float sum0 = fp::add(a0, b0);
    const Float sum1 = fp::add(a1, b1);
    const Float sum2 = fp::add(a2, b2);
    const Float c0 = fp::mul(z, fld(arena, matrix + 0x18));
    const Float c1 = fp::mul(z, fld(arena, matrix + 0x1c));
    const Float c2 = fp::mul(z, fld(arena, matrix + 0x20));
    return { float(fp::add(sum0, c0)), float(fp::add(sum1, c1)), float(fp::add(sum2, c2)) };
}

Vector rotated(const Arena& arena, u32 vector, u32 matrix)
{
    return rotated(arena, &arena.app()->getMemory<float>(vector), matrix);
}

/* A vertex's clip code, as the game inlines it (0x4bf426): past the far plane 0x10,
 * else 8 above or 4 below, 1 left or 2 right, its float's bits compared as integers.
 * `bound` is the last bound read, what ecx keeps. */
struct Clip
{
    u32 code;
    u32 bound;
};

Clip clipOf(const Arena& arena, u32 vertex)
{
    const u32 w = arena.dword(vertex + kVertexW);
    const u32 depth = arena.dword(kClipDepth);
    if ((w & kSign) != 0 || s32(w) >= s32(depth))
        return { 0x10, depth };
    u32 code = 0;
    const u32 y = arena.dword(vertex + 4);
    if ((y & kSign) != 0 || s32(y) < s32(arena.dword(kClipTop)))
        code |= 8;
    else if (s32(y) > s32(arena.dword(kClipBottom)))
        code |= 4;
    const u32 x = arena.dword(vertex);
    const u32 left = arena.dword(kClipLeft);
    if ((x & kSign) != 0 || s32(x) < s32(left))
        code |= 1;
    else if (s32(x) > s32(arena.dword(kClipRight)))
        code |= 2;
    return { code, left };
}

/* A quad for 0x478cb0: its four vertices, its four colours and its flag. */
using Quad = frontend::rendersky::QuadSource;

u32 makeQuad(Arena& arena, u32 polygon, const Quad& quad)
{
    return frontend::rendersky::host::quadRecord(arena.app(), polygon, quad);
}

/* What is left of a hundred, kept to 1..100; the density's state takes five times it. */
u32 fogShare(u32 amount)
{
    const s32 share = s32(u32(100) - amount);
    if (share < 1)
        return 1;
    return share > 100 ? 100 : u32(share);
}

/* One vector added to another, taken from it, or scaled (the game's 0x4dffb0, 0x4e0000 and 0x4e0050,
 * vertices' typed cores). */
void addOne(Arena& arena, u32 a, u32 b, u32 out)
{
    vertices::offsetVectorList<true>(arena.app(), 1, a, b, out);
}

void subtractOne(Arena& arena, u32 a, u32 b, u32 out)
{
    vertices::offsetVectorList<false>(arena.app(), 1, a, b, out);
}

void scaleOne(Arena& arena, u32 in, u32 factorBits, u32 out)
{
    vertices::scaleVectorsBy(arena.app(), 1, in, floatOf(factorBits), out);
}

/* The record the sky's list starts or ends with: 16 bytes, kind 5, none next, 4, and
 * what it hands the driver. */
constexpr u32 kListMarkBytes = 0x10;

void fillListMark(Arena& arena, u32 record, u32 last)
{
    constexpr u32 kMarkKind = 4, kMarkFour = 8, kMarkLast = 0xc;
    arena.setWord(record + kMarkKind, 5);
    arena.setDword(record, 0);
    arena.setDword(record + kMarkFour, 4);
    arena.setDword(record + kMarkLast, last);
}

constexpr u32 kPointBytes = 0xc;
constexpr u32 kRingPointCount = 9;
constexpr u32 kRingSegments = 8;

/* Port (the wide sky change): the sky's bands on a ring round the view, at View Distance
 * Full and, on a view wider than 4:3, at any View Distance (wideCorrections).
 * The gradient, the haze and the clouds are not rings in the game but a flat band
 * across the view: eight of the sixteen segments, each 2 pi r / 16 long at the sky's
 * radius r, four either side of straight ahead, slid by the fraction of a segment the
 * view's turn stands at.  A flat band is all at one depth, so it is narrower than the
 * world it stands for (four segments meant for 90 degrees cover 57.5), one edge is sure to
 * be covered only out to atan(3 pi / 8), about 50 degrees, and it moves across the screen
 * at one speed as the view turns while the world at the sides moves faster (by sec^2 of
 * the angle: 3.6 times at a 20:9 view's edge).  On a 4:3 screen that passed; on a wider one
 * the sky and the haze ended at the sides a segment at a time, and the horizon -- Empire
 * City's skyline above all -- slid against the track behind it.  On the ring each of the
 * nine points stands at its own angle, a sixteenth of a turn apart, and the bands lie and
 * move as the world does; a quad that reaches within a degree of the view's sides is left
 * out (its corner behind the eye), so the ring covers 66 degrees either side at least.
 * Below Full on a view no wider than 4:3 the game's flat band. */
bool skyRing(nfs::App* app)
{
    return wideCorrections(app);
}

/* Whether the ring's quad `i` (of kRingSegments, the turn at `turn` in the game's memory) is
 * in front of the eye: both its edges within kRingReach segments of straight ahead. */
constexpr float kRingReach = 89.0f / 22.5f;

bool ringQuadInFront(nfs::App* app, nfs::u32 turn, nfs::u32 i)
{
    const float sixteenths = app->getMemory<float>(turn) * 16.0f;
    const float part = sixteenths - std::trunc(sixteenths);
    const float first = float(i) - 4.0f - part;
    return first >= -kRingReach && first + 1.0f <= kRingReach;
}

constexpr u32 kSkyWind = 0x55d2cc, kSkyCentre = 0x55d2b4, kSkyUp = 0x55d2c0, kSkyRadius = 0x55d1c8, kSkyTurn = 0x55d1cc;
constexpr u32 kSkyBottom = 0x55d164, kSkyMiddle = 0x55d168, kSkySpread = 0x55d16c, kSkyTop = 0x55d170, kSkyTopSpread = 0x55d174;
constexpr u32 kSkyGradient = 0x55d178, kSkyColoursLow = 0x55d17c, kSkyColoursHigh = 0x55d180;
constexpr u32 kSkyTwoSided = 0x55d15c;

/* The segment of a ring, the turn's sixteenths on by `i`. */
u32 ringSegment(u32 start, u32 i)
{
    const u32 segment = start + i;
    return s32(segment) >= 0x10 ? segment - 0x10 : segment;
}

constexpr u32 kGrid = 13;
constexpr u32 kGridRowBytes = 0x9c;
constexpr u32 kCloudPoints = 0x6ff9fc;       // 13 by 13 of x, y, z
constexpr u32 kCloudCorners = 0x6ff170;      // 13 by 13 of u, v, colour
constexpr u32 kCloudBrightest = 0x55d1f8, kCloudDepth = 0x55d1fc, kCloudNoise = 0x55d200;
constexpr u32 kSkyCurveScale = 0x55d24c, kSkyCurveShift = 0x55d248;

constexpr u32 kFlashTick = 0x55d154, kFlashOn = 0x55d250, kDriftX = 0x55d214, kDriftZ = 0x55d218;
constexpr u32 kFlashBrightness = 0x55d25c, kFlashCellX = 0x55d254, kFlashCellZ = 0x55d258;

}

namespace frontend
{

/* ---------------------------------------------------------------------------
 * The fog's states
 * ------------------------------------------------------------------------- */

/* 0x470a60: the fog's amount, as 0x470ad0 was last given it. */
nfs::u32 rendersky::fogAmount(App* app)
{
    Arena arena(app);
    return arena.dword(kFogAmountKept);
}

/* 0x470aa0: state 0xf, eax, kept, on a driver with a depth bias. */
void rendersky::fogColour(App* app, u32 colour)
{
    Arena arena(app);
    if (arena.dword(kDepthBias) == 0)
        return;
    arena.setDword(kFogColourKept, colour);
    graphics::sendState(app, kStateFogColour, colour);
}

/* 0x470ad0: the fog's amount, eax, kept, on a driver with a depth bias: state 0xe,
 * five times what is left of a hundred, none for none. */
void rendersky::fogDensity(App* app, u32 amount)
{
    Arena arena(app);
    if (arena.dword(kDepthBias) == 0)
        return;
    arena.setDword(kFogAmountKept, amount);
    const u32 share = amount != 0 ? fogShare(amount) : 0;
    graphics::sendState(app, kStateFogDensity, share * 5);
}

/* 0x470b20: state 0xe likewise, times edx, the amount not kept. */
void rendersky::fogDensityTimes(App* app, u32 amount, u32 times)
{
    Arena arena(app);
    if (arena.dword(kDepthBias) == 0)
        return;
    graphics::sendState(app, kStateFogDensity, fogShare(amount) * 5 * times);
}

/* 0x470b70: both: eax the colour, edx the amount. */
void rendersky::fogBoth(App* app, u32 colour, u32 amount)
{
    fogDensity(app, amount);
    fogColour(app, colour);
}

/* 0x470b90: as a race starts: the amount unknown, the colour none, state 0xe 0. */
void rendersky::fogReset(App* app)
{
    Arena arena(app);
    arena.setDword(kFogAmountKept, 0xffffffff);
    arena.setDword(kFogColourKept, 0);
    graphics::sendState(app, kStateFogDensity, 0);
}

/* ---------------------------------------------------------------------------
 * The race's font
 * ------------------------------------------------------------------------- */

/* 0x476fb0: how wide the string `text` is drawn in the font at 0x679010, at the scale at
 * 0x679014: each character its width from the font's table, or 20 past its range, the
 * sum cut to an integer as it goes. */
nfs::u32 rendersky::stringWidth(App* app, const char* text)
{
    constexpr u32 kFont = 0x679010, kScale = 0x679014, kWidthOfNone = 0x53b0a0;
    constexpr u32 kFontFirst = 0, kFontCount = 1, kFontWidths = 0x14;
    Arena arena(app);
    FloatMath math(arena);
    std::int32_t width = 0;
    for (const char* at = text; *at != 0; ++at)
    {
        const u32 font = arena.dword(kFont);
        const u32 character = static_cast<unsigned char>(*at);
        const u32 first = arena.byte(font + kFontFirst);
        const bool has = character >= first && s32(character) < s32(first + arena.byte(font + kFontCount));
        const u32 widthAt = has ? (character << 5) + font + kFontWidths : kWidthOfNone;
        const Float scaled = fp::mul(fld(arena, kScale), fld(arena, widthAt));
        width = math.truncated(fp::add(scaled, FloatMath::integer(width)));
    }
    return u32(width);
}

/* ---------------------------------------------------------------------------
 * The sparks, on the screen
 * ------------------------------------------------------------------------- */

/* 0x4774b0: the current spark set's eight sparks ([0x55b088], if it is of kind 4): each
 * of kind 2 and alive that has run out goes, the others' places turned by the view
 * and put on the screen. */
nfs::u32 rendersky::sparksOnScreen(App* app)
{
    constexpr u32 kCurrentSet = 0x55b088, kSets = 0x55b08c, kSetBytes = 0x238;
    constexpr u32 kSetActive = 4, kSetAlive = 0x230;
    constexpr u32 kSparkKind = 0x30, kSparkAlive = 0x3c, kSparkEnds = 0x40, kSparkWatched = 0x48;
    constexpr u32 kSparkHidden = 0x54, kSparkX = 0x58, kSparkY = 0x5c, kSparkZ = 0x60, kSparkPlace = 0x64;
    constexpr float kToScreenX = 0.0015625f;  // [0x53b0ac]
    constexpr float kToScreenY = 0.0020833334f;  // [0x53b0b0]
    constexpr float kToScreenZ = 0.01f;  // [0x53b0b4]
    constexpr u32 kFarthest = 0x42c80000;  // a hundred, as bits
    Arena arena(app);
    const u32 current = arena.dword(kCurrentSet);
    const u32 offset = current * kSetBytes;
    u32 left = offset;  // what the game's eax holds at each way out
    const u32 set = kSets + offset;
    if (current == 0xffffffff || arena.dword(set + kSetActive) == 0 || arena.dword(set) != 4)
        return left;
    for (u32 i = 0; i < 8; ++i)
    {
        const u32 bytes = i << 6;
        const u32 spark = set + bytes;
        left = spark;
        if (arena.dword(spark + kSparkKind) != 2 || arena.dword(spark + kSparkAlive) == 0)
            continue;
        bool over = false;
        const u32 watched = arena.dword(spark + kSparkWatched);
        if (watched != 0)
            over = arena.dword(watched) == 0;
        else
            over = s32(arena.dword(kTicks)) > s32(arena.dword(spark + kSparkEnds));
        left = bytes;
        if (over)
        {
            arena.setDword(spark + kSparkAlive, 0);
            arena.setDword(set + kSetAlive, arena.dword(set + kSetAlive) - 1);
            continue;
        }
        const Vector turned = rotated(arena, spark + kSparkPlace, kViewMatrix);
        const float x = float(fp::add(Float(turned.x), fld(arena, kViewShift)));
        const float y = float(fp::add(Float(turned.y), fld(arena, kViewShift + 4)));
        float z = float(fp::add(Float(turned.z), fld(arena, kViewShift + 8)));
        arena.setDword(spark + kSparkHidden, 0);
        const u32 zBits = bitsOf(z);
        if (jumpAbove(fp::compare(Float(0.0), Float(z))) || s32(zBits) > s32(kFarthest))
        {
            arena.setDword(spark + kSparkHidden, 1);
            continue;
        }
        if ((zBits & kNoSign) == 0)
            z = floatOf(kFloatTiny);
        const Float inverse = fp::div(Float(1.0), Float(z));
        const Float sx = fp::add(fp::mul(fp::mul(Float(x), inverse), fld(arena, kScreenScaleX)), fld(arena, kScreenCentreX));
        arena.setFloat(spark + kSparkX, float(fp::mul(sx, Float(kToScreenX))));
        const Float sy = fp::add(fp::mul(fp::mul(inverse, Float(y)), fld(arena, kScreenScaleY)), fld(arena, kScreenCentreY));
        arena.setFloat(spark + kSparkY, float(fp::mul(sy, Float(kToScreenY))));
        arena.setFloat(spark + kSparkZ, float(fp::mul(Float(z), Float(kToScreenZ))));
    }
    return left;
}

/* ---------------------------------------------------------------------------
 * A quad, the view's rectangle and the sky's list
 * ------------------------------------------------------------------------- */

/* 0x478cb0: the polygon's record eax as a quad: four vertices by value and their colours,
 * opaque, the texture's corners in order, no texture, and a flag: 0 no depth. */
nfs::u32 rendersky::host::quadRecord(App* app, u32 polygon, const QuadSource& quad)
{
    Arena arena(app);
    arena.setWord(polygon + kPolygonA, 0);
    arena.setWord(polygon + kPolygonFlags, 0);
    arena.setDword(polygon + kPolygonTexture, 0);
    const u32 first = polygon + kPolygonVertex0;
    for (u32 i = 0; i < 4; ++i)
        arena.setDword(polygon + kPolygonVertices + 4 * i, first + i * kVertexBytes);
    if (quad.flag == 0)
        arena.setByte(polygon + kPolygonFlags, std::uint8_t(arena.byte(polygon + kPolygonFlags) | kPolygonNoDepth));
    for (u32 i = 0; i < 4; ++i)
        copyDwords(arena, first + i * kVertexBytes, quad.vertices[i], kVertexDwords);
    for (u32 i = 0; i < 4; ++i)
        arena.setDword(first + i * kVertexBytes + kVertexColour, quad.colours[i] | kOpaque);
    static const u32 kU[4] = { 0, kFloatOne, kFloatOne, 0 };
    static const u32 kV[4] = { 0, 0, kFloatOne, kFloatOne };
    for (u32 i = 0; i < 4; ++i)
    {
        arena.setDword(first + i * kVertexBytes + kVertexU, kU[i]);
        arena.setDword(first + i * kVertexBytes + kVertexV, kV[i]);
    }
    return first;
}

/* 0x478dc0: the view's rectangle at 0x6fdc40, its right and bottom for its sizes. */
nfs::u32 rendersky::viewRectangle(App* app)
{
    constexpr u32 kRight = 0x6fdc40, kLeft = 0x6fdc44, kTop = 0x6fdc48, kBottom = 0x6fdc4c;
    Arena arena(app);
    port::text::viewportOf(arena.app(), kLeft, kTop, kRight, kBottom);
    const u32 left = arena.dword(kLeft);
    const u32 right = arena.dword(kRight) + left;
    const u32 bottom = arena.dword(kBottom) + arena.dword(kTop);
    arena.setDword(kRight, right);
    arena.setDword(kBottom, bottom);
    return left;
}

/* 0x479080: the polygons' list started, with a mark first. */
nfs::u32 rendersky::skyListStart(App* app)
{
    Arena arena(app);
    frontend::rendercars::openListStart(app);
    u32 record;
    const u32 added = frontend::rendercars::host::openListTake(app, &record, kListMarkBytes);
    if (added == 0)
        return added;
    fillListMark(arena, record, 0);
    return record;
}

/* 0x4790d0: the list ended and kept for the pass eax, a new one started. */
void rendersky::skyListKeep(App* app, u32 pass)
{
    u32 ends[2];
    frontend::rendercars::host::openListClose(app, ends);
    frontend::rendercars::host::drawListPlain(app, pass, ends);
    frontend::rendercars::openListStart(app);
}

/* 0x479100: the list ended with a mark that hands back the driver's [0x7a3a60], its
 * two ends to `out`. */
void rendersky::skyListEnd(App* app, u32* out)
{
    Arena arena(app);
    u32 slot;
    if (frontend::rendercars::host::openListTake(app, &slot, kListMarkBytes) != 0)
        fillListMark(arena, slot, arena.dword(kDriverOnCard));
    u32 ends[2];
    frontend::rendercars::host::openListClose(app, ends);
    out[0] = ends[0];
    out[1] = ends[1];
}

/* ---------------------------------------------------------------------------
 * The sky's rings
 * ------------------------------------------------------------------------- */

/* 0x479160: a band's three points, to the third stack argument +0, +0xc and +0x18, from
 * the view eax: the wind's direction by the view's matrix, flat and made a unit, its angle
 * a turn to the fourth; the band's side, across it and up; each at its length and raised.
 * The stack: the rise, the upper's length, the points, the turn. */
nfs::u32 rendersky::bandPoints(App* app, u32 view, u32 riseBits, u32 upperLength, float* points, u32 turn)
{
    constexpr float kPhase = 0.5f;  // [0x53b2c8]
    constexpr float kTwoPi = 6.28318f;  // [0x53b2cc]
    constexpr float kSixteenth = 0.0625f;  // [0x53b2d0]
    using vertices::vec::floats;
    using vertices::vec::offset;
    using vertices::vec::scaleBy;
    Arena arena(app);
    float towardsCentre[3], towardsUp[3];
    float* const upper = points + 3;
    float* const side = points + 6;
    const Vector wind = rotated(arena, kSkyWind, view + kViewSkyMatrix);
    points[0] = wind.x;
    points[1] = 0.0f;
    points[2] = wind.z;
    vertices::vec::unit(points, points);
    const Float heading = frontend::simcameras::angleOfFloatsValue(app, bitsOf(points[0]),
                                                                                  bitsOf(points[2]));
    const Float angle = fp::add(fp::add(heading, Float(kPhase)), fld(arena, kSkyTurn));
    arena.setFloat(turn, float(angle));
    frontend::renderobjects::wrapFraction(app, &app->getMemory<float>(turn));
    offset<false>(1, floats(app, kSkyCentre), points, towardsCentre);
    offset<false>(1, floats(app, kSkyUp), points, towardsUp);
    // 0x4e01a0: the two's cross product made a unit.
    float product[3];
    frontend::simcameras::host::cross(towardsCentre, towardsUp, product);
    vertices::vec::unit(product, side);
    const float sideLength = float(fp::mul(fp::mul(fld(arena, kSkyRadius), Float(kTwoPi)), Float(kSixteenth)));
    scaleBy(1, points, floatOf(arena.dword(kSkyRadius)), points);
    scaleBy(1, floats(app, kSkyUp), floatOf(upperLength), upper);
    scaleBy(1, side, sideLength, side);
    offset<true>(1, upper, points, upper);
    offset<true>(1, side, points, side);
    const Float a = Float(points[1]), b = Float(points[4]), c = Float(points[7]);
    const Float rise = Float(floatOf(riseBits));
    points[1] = float(fp::add(a, rise));
    points[4] = float(fp::add(b, rise));
    points[7] = float(fp::add(rise, c));
    return u32(1);
}

/* 0x4792e0: eax points to ebx, on from the two at edx and as far apart. */
void rendersky::curvePoints(u32 howMany, const float* in, float* out)
{
    const s32 count = s32(howMany);
    float step[3];
    vertices::vec::offset<false>(1, in + 3, in, step);
    std::memcpy(out, in, 2 * kPointBytes);
    for (s32 i = 2; i < count; ++i)
        vertices::vec::offset<true>(1, out + (i - 1) * 3, step, out + i * 3);
}

/* The point at `point` turned by the matrix at `matrix` and on the screen as the vertex at `vertex`, its clip code
 * too. */
static void bandVertex(Arena& arena, u32 point, u32 matrix, u32 vertex)
{
    const Vector turned = rotated(arena, point, matrix);
    u32 zBits = bitsOf(turned.z);
    if ((zBits & kNoSign) == 0)
        zBits = kFloatTiny;
    const float inverse = float(fp::div(Float(1.0), Float(floatOf(zBits))));
    const Float scaleX = fp::mul(fld(arena, kScreenScaleX), Float(inverse));
    const Float scaleY = fp::mul(fld(arena, kScreenScaleY), Float(inverse));
    const Float y = fp::mul(scaleY, Float(turned.y));
    arena.setFloat(vertex + kVertexW, inverse);
    const Float x = fp::mul(scaleX, Float(turned.x));
    arena.setFloat(vertex, float(fp::add(x, fld(arena, kScreenCentreX))));
    arena.setDword(vertex + 8, zBits);
    arena.setFloat(vertex + 4, float(fp::add(y, fld(arena, kScreenCentreY))));
    const Clip clip = clipOf(arena, vertex);
    arena.setByte(vertex + kVertexClip, std::uint8_t(clip.code));
}

/* 0x479370: eax points at ebx as vertices at ecx, by the view edx's camera matrix,
 * their clip codes to the first of the stack's arguments, the colour the second. */
nfs::u32 rendersky::bandVertices(App* app, u32 count, u32 view, u32 points, u32 vertices, u32 codes, u32 colour)
{
    Arena arena(app);
    const u32 matrix = view + kViewCameraMatrix;
    /* By fours with the objects' vertices, the same sums in the same order: -0 added leaves every number as it is.
     * Only a point about the camera's plane goes by itself, for an object's is moved off it. */
    static constexpr float kStill[3] = { -0.0f, -0.0f, -0.0f };
    vertices::objectVerticesBy(app, s32(count), points, vertices::vec::floats(app, matrix), kStill, vertices);
    u32 vertex = vertices, result = count;
    while (--count != 0xffffffff)
    {
        if (std::fabs(floatOf(arena.dword(vertex + 8))) < 0x1p-8f) [[unlikely]]
            bandVertex(arena, points, matrix, vertex);
        arena.setDword(codes, arena.byte(vertex + kVertexClip));
        arena.setDword(vertex + kVertexColour, colour);
        vertex += kVertexBytes;
        result = vertex;
        points += kPointBytes;
        codes += 4;
    }
    return result;
}

/* 0x479500: a ring's two curves of nine points, from the view eax: the band's points
 * (0x479160) taken back four of its steps and on by the fraction of a sixteenth the turn
 * stands at, the lower curve to the last argument, the upper to the one before.
 * The stack: its height, its upper's length, the turn, then the curves.  With `ring` (the
 * port's wide sky change, skyRing) the nine stand on the circle instead, at the same
 * steps of a sixteenth of a turn. */
nfs::u32 rendersky::ringPoints(App* app, u32 view, u32 height, u32 upperLength, u32 turn, u32 upperCurve, u32 lowerCurve,
                               bool ring)
{
    constexpr u32 kSixteen = 0x53b2d4;
    constexpr u32 kFourBits = 0x40800000;
    using vertices::vec::offset;
    using vertices::vec::scaleBy;
    Arena arena(app);
    FloatMath math(arena);
    float band[9];  // the band's point, then its upper one and its side one (bandPoints)
    float* const upper = band + 3;
    float* const side = band + 6;
    float curve[6], across[3], moved[3];
    const float rise = float(fp::sub(Float(floatOf(height)), fld(arena, view + kViewHeight)));
    const u32 made = bandPoints(app, view, bitsOf(rise), upperLength, band, turn);
    if (made == 0)
        return made;
    offset<false>(1, side, band, across);
    if (ring)
    {
        /* The band's point is straight ahead at the radius, raised; its side point a
         * segment's length across.  Point k at the angle (k - 4 - part) sixteenths of a
         * turn: the rise, then the radius ahead by its cosine and across by its sine; the
         * upper curve the band's height above it. */
        const Float sixteenths = fp::mul(fld(arena, turn), fld(arena, kSixteen));
        const float part = float(fp::sub(Float(float(sixteenths)), FloatMath::integer(math.truncated(sixteenths))));
        const float ahead[3] = { band[0], band[1] - rise, band[2] };
        constexpr float kPerSegment = 6.28318531f / 16.0f;
        // The side point is a segment's arc along; across, the radius long.
        const float sideways[3] = { (side[0] - band[0]) / kPerSegment, (side[1] - band[1]) / kPerSegment,
                                    (side[2] - band[2]) / kPerSegment };
        const float up[3] = { upper[0] - band[0], upper[1] - band[1], upper[2] - band[2] };
        float* const lowerOut = vertices::vec::floats(app, lowerCurve);
        float* const upperOut = vertices::vec::floats(app, upperCurve);
        for (u32 k = 0; k < kRingPointCount; ++k)
        {
            const float angle = (float(k) - 4.0f - part) * kPerSegment;
            const float c = std::cos(angle), s = std::sin(angle);
            for (int a = 0; a < 3; ++a)
            {
                lowerOut[k * 3 + a] = c * ahead[a] + s * sideways[a] + (a == 1 ? rise : 0.0f);
                upperOut[k * 3 + a] = lowerOut[k * 3 + a] + up[a];
            }
        }
        return u32(1);
    }
    scaleBy(1, across, floatOf(kFourBits), moved);
    offset<false>(1, band, moved, band);
    offset<false>(1, upper, moved, upper);
    offset<false>(1, side, moved, side);
    const Float sixteenths = fp::mul(fld(arena, turn), fld(arena, kSixteen));
    const float exact = float(sixteenths);
    const std::int32_t step = math.truncated(sixteenths);
    const float part = float(fp::sub(Float(exact), FloatMath::integer(step)));
    scaleBy(1, across, part, moved);
    offset<false>(1, band, moved, band);
    offset<false>(1, upper, moved, upper);
    offset<false>(1, side, moved, side);
    std::memcpy(curve, band, kPointBytes);
    std::memcpy(curve + 3, side, kPointBytes);
    curvePoints(kRingPointCount, curve, vertices::vec::floats(app, lowerCurve));
    offset<false>(1, side, band, across);
    offset<true>(1, upper, across, curve + 3);
    std::memcpy(curve, upper, kPointBytes);
    curvePoints(kRingPointCount, curve, vertices::vec::floats(app, upperCurve));
    return u32(1);
}

/* 0x479680: the ring of the sky's gradient from the view eax, the gradient at the horizon
 * running to the two tables' colours, turned over for the far half of a two-sided sky. */
nfs::u32 rendersky::skyGradientRing(App* app, u32 view)
{
    constexpr u32 kSixteen = 0x53b2d8;
    constexpr u32 P = kRingPointCount;
    Arena arena(app);
    // The game's frame, its parts in an order of the port's.
    const fe::Locals frame(arena, 2 * P * kVertexBytes + 2 * P * kPointBytes + 2 * P * 4 + 8);
    FloatMath math(arena);
    const bool ring = skyRing(app);
    const u32 upper = arena.locals(), lower = upper + P * kVertexBytes;
    const u32 upperCurve = lower + P * kVertexBytes, lowerCurve = upperCurve + P * kPointBytes;
    const u32 upperCodes = lowerCurve + P * kPointBytes, lowerCodes = upperCodes + P * 4;
    const u32 turn = lowerCodes + P * 4, slot = turn + 4;
    const float length = float(fp::sub(fld(arena, kSkyMiddle), fld(arena, kSkySpread)));
    const float height = float(fp::add(fld(arena, kSkyBottom), fld(arena, kSkySpread)));
    if (ringPoints(app, view, bitsOf(height), bitsOf(length), turn, upperCurve, lowerCurve, ring) == 0)
        return u32(0);
    const std::int32_t start = math.truncated(fp::mul(fld(arena, turn), fld(arena, kSixteen)));
    bandVertices(app, kRingPointCount, view, lowerCurve, lower, lowerCodes, 0xffffffff);
    bandVertices(app, kRingPointCount, view, upperCurve, upper, upperCodes, 0xffffffff);
    u32 left = 0;  // what eax is left with: the last record made, or the list's 0
    for (u32 i = 0; i < kRingSegments; ++i)
    {
        if (ring && !ringQuadInFront(app, turn, i))
            continue;
        left = frontend::rendercars::openListTake(app, slot, kPolygonBytes);
        if (left == 0)
            continue;
        const u32 segment = ringSegment(u32(start), i);
        const u32 at = i * kVertexBytes;
        const u32 low = arena.dword(segment * 4 + kSkyColoursLow), high = arena.dword(segment * 4 + kSkyColoursHigh);
        const u32 gradient = arena.dword(kSkyGradient);
        Quad quad;
        if (arena.dword(kSkyTwoSided) != 0 && s32(segment) > 7)
            quad = { { upper + at, upper + at + kVertexBytes, lower + at + kVertexBytes, lower + at },
                     { gradient, gradient, high, low }, 0 };
        else
            quad = { { lower + at, upper + at, upper + at + kVertexBytes, lower + at + kVertexBytes },
                     { low, gradient, gradient, high }, 0 };
        left = makeQuad(arena, arena.dword(slot), quad);
    }
    return left;
}

/* 0x479860: the colour eax with the fog's share at 0x55d268 of the colour at 0x55d26c, on
 * a driver without a depth bias, which fogs none of its own; as it came on the others. */
nfs::u32 rendersky::foggedColour(App* app, u32 colour)
{
    constexpr u32 kShare = 0x55d268, kFogColourAt = 0x55d26c, kHalf = 0x53b2e0;
    Arena arena(app);
    if (arena.dword(kDepthBias) != 0)
        return colour;
    const u32 fog = arena.dword(kFogColourAt);
    const Float share = fld(arena, kShare);
    const float rest = float(fp::sub(Float(1.0), share));
    // A channel: its share of both, kept to a byte.
    const auto blend = [&](unsigned shift) {
        const Float own = fp::mul(Float(s32((colour >> shift) & 0xff)), Float(rest));
        const float fogged = float(fp::mul(Float(s32((fog >> shift) & 0xff)), share));
        const Float value = fp::mul(fp::add(own, Float(fogged)), doubleAt(arena, kHalf));
        const s32 whole = fp::toInteger<s32>(value);
        return u32(whole < 0 ? 0 : whole > 0xff ? 0xff : whole);
    };
    const u32 red = blend(16), green = blend(8), blue = blend(0);
    return kOpaque | (red << 16) | (green << 8) | blue;
}

/* 0x4799d0: the ring of the fog's haze from the view eax, in the two fogged colours at
 * 0x55d1c4 and 0x55d1c0. */
nfs::u32 rendersky::skyHazeRing(App* app, u32 view)
{
    constexpr u32 kSixteen = 0x53b2e8, kHazeLow = 0x55d1c4, kHazeHigh = 0x55d1c0;
    constexpr u32 P = kRingPointCount;
    Arena arena(app);
    // The game's frame, its parts in an order of the port's.
    const fe::Locals frame(arena, 2 * P * kVertexBytes + 2 * P * kPointBytes + 2 * P * 4 + 8);
    FloatMath math(arena);
    const bool ring = skyRing(app);
    const u32 upper = arena.locals(), lower = upper + P * kVertexBytes;
    const u32 upperCurve = lower + P * kVertexBytes, lowerCurve = upperCurve + P * kPointBytes;
    const u32 upperCodes = lowerCurve + P * kPointBytes, lowerCodes = upperCodes + P * 4;
    const u32 turn = lowerCodes + P * 4, slot = turn + 4;
    if (ringPoints(app, view, arena.dword(kSkyBottom), arena.dword(kSkySpread), turn,
                                            upperCurve, lowerCurve, ring) == 0)
        return u32(0);
    const std::int32_t start = math.truncated(fp::mul(fld(arena, turn), fld(arena, kSixteen)));
    const u32 low = foggedColour(app, arena.dword(kHazeLow));
    const u32 high = foggedColour(app, arena.dword(kHazeHigh));
    bandVertices(app, kRingPointCount, view, lowerCurve, lower, lowerCodes, 0xffffffff);
    bandVertices(app, kRingPointCount, view, upperCurve, upper, upperCodes, 0xffffffff);
    u32 left = 0;  // what eax is left with: the last record made, or the list's 0
    for (u32 i = 0; i < kRingSegments; ++i)
    {
        if (ring && !ringQuadInFront(app, turn, i))
            continue;
        left = frontend::rendercars::openListTake(app, slot, kPolygonBytes);
        if (left == 0)
            continue;
        const u32 segment = ringSegment(u32(start), i);
        const u32 at = i * kVertexBytes;
        Quad quad;
        if (arena.dword(kSkyTwoSided) != 0 && s32(segment) > 7)
            quad = { { upper + at + kVertexBytes, upper + at, lower + at, lower + at + kVertexBytes },
                     { high, high, low, low }, 1 };
        else
            quad = { { upper + at, upper + at + kVertexBytes, lower + at + kVertexBytes, lower + at },
                     { high, high, low, low }, 1 };
        left = makeQuad(arena, arena.dword(slot), quad);
    }
    return left;
}

/* 0x479b90: the ring of the clouds from the view eax: three rows of nine points, the
 * upper two moved by the wind's table at 0x7001e8, each cell a textured polygon unless all
 * four of its corners are off one side of the screen. */
nfs::u32 rendersky::skyCloudRing(App* app, u32 view)
{
    constexpr u32 kWhite = 0xffffffff;  // the cloud ring's colour (nfs3.exe 0x478310)
    constexpr u32 kSixteen = 0x53b2ec;
    constexpr u32 kWind = 0x7001e8, kCloudTextures = 0x6ff95c;
    constexpr u32 kHundredth = 0x3c23d70a;
    Arena arena(app);
    constexpr u32 P = kRingPointCount;
    // The game's frame, its parts in an order of the port's.
    const fe::Locals frame(arena, 3 * P * kVertexBytes + 4 * P * kPointBytes + 2 * kPointBytes + 3 * P * 4 + 8);
    FloatMath math(arena);
    const bool ring = skyRing(app);
    const u32 colour = kWhite;
    const u32 aboveVertices = arena.locals(), middleVertices = aboveVertices + P * kVertexBytes;
    const u32 topVertices = middleVertices + P * kVertexBytes;
    const u32 top = topVertices + P * kVertexBytes, above = top + P * kPointBytes;
    const u32 bottom = above + P * kPointBytes, middle = bottom + P * kPointBytes;
    const u32 difference = middle + P * kPointBytes, scaled = difference + kPointBytes;
    const u32 topCodes = scaled + kPointBytes, middleCodes = topCodes + P * 4, aboveCodes = middleCodes + P * 4;
    const u32 turn = aboveCodes + P * 4, slot = turn + 4;
    const float length = float(fp::sub(fld(arena, kSkyTop), fld(arena, kSkyTopSpread)));
    const float height = float(fp::add(fld(arena, kSkyTopSpread), fld(arena, kSkyBottom)));
    if (ringPoints(app, view, bitsOf(height), bitsOf(length), turn, bottom, top, ring) == 0)
        return u32(0);
    const u32 start = u32(math.truncated(fp::mul(fld(arena, turn), fld(arena, kSixteen))));
    for (u32 i = 0; i < kRingSegments; ++i)
    {
        const u32 segment = ringSegment(start, i);
        const u32 at = i * kPointBytes;
        subtractOne(arena, bottom + at, top + at, difference);
        scaleOne(arena, difference, arena.dword(segment * 4 + kWind), scaled);
        addOne(arena, top + at, scaled, middle + at);
        addOne(arena, top + at + kPointBytes, scaled, above + at);
        subtractOne(arena, middle + at, above + at, difference);
        scaleOne(arena, difference, kHundredth, scaled);
        addOne(arena, middle + at, scaled, middle + at);
    }
    const u32 fogged = foggedColour(app, colour);
    bandVertices(app, kRingPointCount, view, top, topVertices, topCodes, fogged);
    bandVertices(app, kRingPointCount, view, middle, middleVertices, middleCodes, fogged);
    bandVertices(app, kRingPointCount, view, above, aboveVertices, aboveCodes, fogged);
    u32 left = 0;
    for (u32 i = 0; i < kRingSegments; ++i)
    {
        if (ring && !ringQuadInFront(app, turn, i))
            continue;
        const u32 firstCode = arena.dword(topCodes + 4 * i);
        left = firstCode;
        if ((arena.dword(topCodes + 4 * (i + 1)) & firstCode & arena.dword(middleCodes + 4 * i) & arena.dword(aboveCodes + 4 * i)) != 0)
            continue;
        left = frontend::rendercars::openListTake(app, slot, kPolygonBytes);
        if (left == 0)
            continue;
        const u32 polygon = arena.dword(slot);
        const u32 segment = ringSegment(start, i);
        left = polygon + 0x40;
        arena.setWord(polygon + kPolygonA, 0);
        arena.setWord(polygon + kPolygonFlags, 0);
        arena.setDword(polygon + kPolygonTexture, arena.dword(segment * 4 + kCloudTextures));
        const u32 first = polygon + kPolygonVertex0;
        for (u32 v = 0; v < 4; ++v)
            arena.setDword(polygon + kPolygonVertices + 4 * v, first + v * kVertexBytes);
        const u32 at = i * kVertexBytes;
        u32 from[4];
        if (arena.dword(kSkyTwoSided) != 0 && s32(segment) > 7)
        {
            from[0] = aboveVertices + at, from[1] = middleVertices + at;
            from[2] = topVertices + at, from[3] = topVertices + at + kVertexBytes;
        }
        else
        {
            from[0] = middleVertices + at, from[1] = aboveVertices + at;
            from[2] = topVertices + at + kVertexBytes, from[3] = topVertices + at;
        }
        for (u32 v = 0; v < 4; ++v)
            copyDwords(arena, first + v * kVertexBytes, from[v], kVertexDwords);
    }
    return left;
}

/* ---------------------------------------------------------------------------
 * The sun
 * ------------------------------------------------------------------------- */

/* 0x479ed0: the sun's quad for the view eax, when the track has one ([0x55d27c]): the sun's
 * place on the screen, its corners round it by its angle -- towards its second point, or
 * from where it stands.  Its texture coordinates the code never sets: the quad's vertices are
 * copied whole from its frame, where projectPoints writes all but u and v, so the original
 * draws the sun with what the code before left on the stack (other code's floats, changing
 * every frame; measured on the S20, 2026-11-24).  The port maps the whole texture corner to
 * corner, as the sky's other quads (rendersky's kU, kV).  The points and the vertices are its own
 * here; what projectPoints leaves of a vertex (the colour, the three bytes past the clip
 * code, u and v) starts at 0 -- the colour, u and v are set after the copy, and voodoo2a
 * does not read the bytes past the clip code (the vertex's specular). */
nfs::u32 rendersky::sun(App* app, u32 view)
{
    constexpr u32 kHasSun = 0x55d27c, kSunAt = 0x55d280, kSunTowards = 0x55d28c, kSunSize = 0x55d298, kSunAtCentre = 0x55d29c;
    constexpr u32 kSunFlags = 0x55d2a0, kSunTexture = 0x6ff9cc;
    constexpr double kEighth = -0.125;  // [0x53b2f0]
    Arena arena(app);
    if (arena.dword(kHasSun) == 0)
        return view;
    const u32 matrix = view + kViewCameraMatrix;
    const Vector at = rotated(arena, kSunAt, matrix);
    Float angle;
    if (arena.dword(kSunAtCentre) == 0)
    {
        const Vector towards = rotated(arena, kSunTowards, matrix);
        const float x = float(fp::sub(Float(towards.x), Float(at.x)));
        const float y = float(fp::sub(Float(towards.y), Float(at.y)));
        const Float heading = frontend::simcameras::angleOfFloatsValue(app, bitsOf(y), bitsOf(x));
        angle = fp::add(heading, Float(kEighth));
    }
    else
    {
        const std::uint16_t status = fp::compare(Float(0.0), Float(at.z));
        if (jumpAboveOrEqual(status))
            return status;  // no caller reads the answer
        angle = fp::div(Float(at.x), Float(at.z));
    }
    const u32 angleBits = bitsOf(float(angle));
    const Float sineOfAngle = frontend::simcameras::sineValue(app, angleBits);
    const float sine = float(fp::mul(sineOfAngle, fld(arena, kSunSize)));
    const Float cosineOfAngle = frontend::simcameras::cosineValue(app, angleBits);
    const Float cosine = fp::mul(cosineOfAngle, fld(arena, kSunSize));
    const Float x = Float(at.x), y = Float(at.y), s = Float(sine);
    const u32 z = bitsOf(at.z);
    // Four points of three floats, a depth each the bits of the sun's.
    float points[4 * 3];
    const auto putDepth = [&](u32 index) { std::memcpy(&points[index], &z, sizeof z); };
    points[0] = float(fp::sub(x, s));
    putDepth(2);
    points[4] = float(fp::add(y, s));
    putDepth(5);
    putDepth(8);
    putDepth(11);
    points[6] = float(fp::add(x, s));
    points[10] = float(fp::sub(y, s));
    points[1] = float(fp::add(y, cosine));
    points[3] = float(fp::add(x, cosine));
    points[7] = float(fp::sub(y, cosine));
    points[9] = float(fp::sub(x, cosine));
    u32 vertices[4 * kVertexDwords] = {};
    frontend::rendercars::host::projectPoints(app, 4, points, vertices);
    const auto clipOfVertex = [&](u32 v) {
        return u32(reinterpret_cast<const std::uint8_t*>(vertices)[v * kVertexBytes + kVertexClip]);
    };
    const u32 lastCode = clipOfVertex(3);
    u32 codes = clipOfVertex(0);
    codes &= clipOfVertex(1);
    codes &= clipOfVertex(2);
    if ((codes & lastCode) != 0)
        return lastCode;
    u32 polygon;
    const u32 added = frontend::rendercars::host::openListTake(app, &polygon, kPolygonBytes);
    if (added == 0)
        return added;
    const u32 first = polygon + kPolygonVertex0;
    for (u32 v = 0; v < 4; ++v)
        arena.setDword(polygon + kPolygonVertices + 4 * v, first + v * kVertexBytes);
    arena.setWord(polygon + kPolygonA, 0);
    arena.setWord(polygon + kPolygonFlags, std::uint16_t(arena.word(kSunFlags) | kPolygonNoDepth));
    arena.setDword(polygon + kPolygonTexture, kSunTexture);
    static const u32 kSunU[4] = { 0, kFloatOne, kFloatOne, 0 };
    static const u32 kSunV[4] = { 0, 0, kFloatOne, kFloatOne };
    for (u32 v = 0; v < 4; ++v)
    {
        for (u32 d = 0; d < kVertexDwords; ++d)
            arena.setDword(first + v * kVertexBytes + 4 * d, vertices[v * kVertexDwords + d]);
        arena.setDword(first + v * kVertexBytes + kVertexColour, 0xffffffff);
        arena.setDword(first + v * kVertexBytes + kVertexU, kSunU[v]);
        arena.setDword(first + v * kVertexBytes + kVertexV, kSunV[v]);
    }
    return first + 3 * kVertexBytes;
}

/* ---------------------------------------------------------------------------
 * The sky's colour
 * ------------------------------------------------------------------------- */

/* 0x47a4c0: whether the sky goes flat for the car eax's view: the switch [0x55d158], or
 * the camera in the tunnel of track 5.  In a split screen a black quad over the view's
 * rectangle, 0x3f7fff00 deep; alone, the fog goes black.  Otherwise the fog takes the sky's
 * gradient.  State 3 as it now stands either way. */
nfs::u32 rendersky::skyFlat(App* app, u32 car)
{
    constexpr u32 kFrameBase = 0x1e;
    constexpr u32 kFlatSky = 0x55d158;
    constexpr u32 kTunnelTrack = 5;
    constexpr s32 kTunnelFirst = 0x38a, kTunnelLast = 0x428;
    constexpr u32 kFogColourBytes = 0x6ff9f8;
    constexpr u32 kFarDepth = 0x3f7fff00;
    constexpr u32 kBlack = 0xff000000;
    Arena arena(app);
    const fe::Locals frame(arena, 0xb8);
    const u32 frameBase = arena.locals() + kFrameBase;
    const u32 node = carstate::nodeOfCamera(app, arena.dword(car + 4));
    u32 flat = arena.dword(kFlatSky) != 0 ? 1 : 0;
    if (gameSettings(arena).track == kTunnelTrack && s32(node) >= kTunnelFirst && s32(node) <= kTunnelLast)
        flat = 1;
    if (gameSettings(arena).playMode == 1 && flat != 0)
    {
        const u32 slot = frameBase + 0x62;
        if (frontend::rendercars::openListTake(app, slot, kPolygonBytes) != 0)
        {
            const u32 leftAt = frameBase + 0x66, topAt = frameBase + 0x6a, widthAt = frameBase + 0x6e, heightAt = frameBase + 0x72;
            const u32 corner0 = frameBase + 2, corner1 = frameBase + 0x42, corner2 = frameBase + 0x22, corner3 = frameBase - 0x1e;
            port::text::viewportOf(arena.app(), leftAt, topAt, widthAt, heightAt);
            const u32 corners[4] = { corner0, corner1, corner2, corner3 };
            for (const u32 corner : corners)
            {
                arena.setDword(corner + 8, kFarDepth);
                arena.setDword(corner + kVertexW, kFarDepth);
            }
            const u32 left = arena.dword(leftAt), top = arena.dword(topAt);
            const u32 right = left + arena.dword(widthAt), bottom = top + arena.dword(heightAt);
            const u32 xs[4] = { left, right, right, left };
            const u32 ys[4] = { top, top, bottom, bottom };
            for (u32 i = 0; i < 4; ++i)
            {
                arena.setFloat(corners[i], float(Float(s32(xs[i]))));
                arena.setFloat(corners[i] + 4, float(Float(s32(ys[i]))));
                arena.setByte(corners[i] + kVertexClip, std::uint8_t(clipOf(arena, corners[i]).code));
            }
            makeQuad(arena, arena.dword(slot),
                     { { corner0, corner1, corner2, corner3 }, { kBlack, kBlack, kBlack, kBlack }, 0 });
        }
    }
    else if (flat != 0)
    {
        arena.setDword(kFogColourBytes, 0);
    }
    else
    {
        arena.setByte(kFogColourBytes + 3, 0xff);
        arena.setByte(kFogColourBytes + 2, arena.byte(kSkyGradient + 2));
        arena.setByte(kFogColourBytes + 1, arena.byte(kSkyGradient + 1));
        arena.setByte(kFogColourBytes, arena.byte(kSkyGradient));
    }
    graphics::sendState(app, kStateRaceFogColour, arena.dword(kFogColourBytes));
    return flat;
}

/* ---------------------------------------------------------------------------
 * The dome's grid
 * ------------------------------------------------------------------------- */

/* 0x47adc0: the point's height from its distance: a cosine's curve down the sky. */
void rendersky::host::pointHeight(App* app, float* point)
{
    constexpr double kQuarter = 0.25;  // [0x53b3b8]
    constexpr double kPerDegree = 0.0003333333333333333;  // [0x53b3c0]
    Arena arena(app);
    float flat[3];
    std::memcpy(&flat[0], &point[0], sizeof flat[0]);
    flat[1] = 0.0f;
    std::memcpy(&flat[2], &point[2], sizeof flat[2]);
    const Float length = Float(vertices::vec::length(flat));
    const Float angle = fp::mul(fp::mul(length, Float(kQuarter)), Float(kPerDegree));
    const Float cosine = frontend::simcameras::cosineValue(app, bitsOf(float(angle)));
    const Float curve = fp::mul(cosine, fld(arena, kSkyCurveScale));
    point[1] = float(fp::add(curve, fld(arena, kSkyCurveShift)));
}

/* The same of the point at `point` in the game's memory. */
void rendersky::pointHeight(App* app, u32 point)
{
    host::pointHeight(app, vertices::vec::floats(app, point));
}

/* 0x47ae10: the dome's grid made as the track loads: each point's place and height, its
 * brightness a bit of noise below the brightest, those made into hills (a root's curve),
 * smoothed twenty times, kept between nothing and the brightest, and the result lowering
 * each point and giving its colour. */
nfs::u32 rendersky::cloudGrid(App* app)
{
    constexpr u32 kHalf = 0x53b3d8;
    constexpr double kToSky = 1.52587890625e-05;  // [0x53b3c8]
    constexpr float kMinus128 = -128.0f;  // [0x53b3d0]
    constexpr float kPerByte = 0.0078125f;  // [0x53b3d4]
    constexpr float kFull = 255.0f;  // [0x53b3dc]
    constexpr double kPerStep = 0.0078125;  // [0x53b3e0]
    constexpr float kOfByte = 0.003921569f;  // [0x53b3e8]
    constexpr double kHalfDouble = 0.5;  // [0x53b3f0]
    constexpr u32 kPasses = 20;
    constexpr s32 kReach = 2;
    Arena arena(app);
    FloatMath math(arena);
    // The brightness of each cell, a float's bits.
    u32 grid[kGrid * kGrid];
    const auto cell = [&](u32 row, u32 column) -> u32& { return grid[row * kGrid + column]; };
    const auto cellFloat = [&](u32 row, u32 column) { return Float(floatOf(cell(row, column))); };
    const auto setCell = [&](u32 row, u32 column, float value) { cell(row, column) = bitsOf(value); };
    const auto gridAxis = [](u32 i) { return Float(s32(((i * 225) << 17) - 0xbb80000)); };

    for (u32 column = 0; column < kGrid; ++column)
    {
        for (u32 row = 0; row < kGrid; ++row)
        {
            const u32 point = kCloudPoints + row * kGridRowBytes + column * kPointBytes;
            const u32 corner = kCloudCorners + row * kGridRowBytes + column * kPointBytes;
            const Float toSky = Float(kToSky);
            const Float x = fp::mul(gridAxis(row), toSky);
            const Float z = fp::mul(toSky, gridAxis(column));
            arena.setFloat(point, float(x));
            arena.setFloat(point + 8, float(z));
            arena.setFloat(corner, float(Float(s32(row))));
            arena.setFloat(corner + 4, float(Float(s32(column))));
            u32 brightness;
            if (arena.dword(kCloudNoise) != 0)
            {
                const u32 random = port::nextRandom(app);
                brightness = arena.dword(kCloudBrightest) - random % arena.dword(kCloudNoise);
            }
            else
            {
                brightness = arena.dword(kCloudBrightest);
            }
            setCell(row, column, float(Float(s32(brightness))));
            pointHeight(app, point);
        }
    }

    for (u32 column = 0; column < kGrid; ++column)
    {
        for (u32 row = 0; row < kGrid; ++row)
        {
            const float centred = float(fp::mul(fp::add(cellFloat(row, column), Float(kMinus128)), Float(kPerByte)));
            const Float sign = Float(jumpBelowOrEqual(fp::compare(Float(0.0), Float(centred))) ? 1.0f : -1.0f);
            const Float magnitude = frontend::simviews::squareRootOf(
                app, bitsOf(float(fp::mul(Float(centred), sign))));
            const float root = float(fp::mul(magnitude, sign));
            const Float scaled = fp::mul(fp::mul(fp::add(Float(1.0), Float(root)), fld(arena, kHalf)), Float(kFull));
            setCell(row, column, float(scaled));
        }
    }

    for (u32 pass = 0; pass < kPasses; ++pass)
    {
        for (u32 column = 0; column < kGrid; ++column)
        {
            for (u32 row = 0; row < kGrid; ++row)
            {
                const u32 own = cell(row, column);
                float sum = 0.0f, weight = 0.0f;
                for (s32 dc = -kReach; dc <= kReach; ++dc)
                {
                    for (s32 dr = -kReach; dr <= kReach; ++dr)
                    {
                        if (dc == 0 && dr == 0)
                            continue;
                        const s32 r = s32(row) + dr, c = s32(column) + dc;
                        if (r < 0 || c < 0 || r >= s32(kGrid) || c >= s32(kGrid))
                            continue;
                        const Float neighbour = cellFloat(u32(r), u32(c));
                        // How far it is from the middle, squared: how much it pulls.
                        const float offset = float(fp::add(neighbour, Float(kMinus128)));
                        const float size = jumpAboveOrEqual(fp::compare(Float(0.0), Float(offset))) ? float(-Float(offset)) : offset;
                        const Float share = fp::mul(Float(size), Float(kPerStep));
                        // The game's factor here is always one: its 0.5 at 0x47b08a is not reached.
                        const Float towards = fp::mul(fp::sub(neighbour, Float(floatOf(own))), Float(1.0f));
                        const Float pull = fp::mul(fp::mul(share, share), towards);
                        weight = float(fp::add(Float(1.0), Float(weight)));
                        sum = float(fp::add(pull, Float(sum)));
                    }
                }
                const float mean = float(fp::div(Float(sum), Float(weight)));
                if ((bitsOf(mean) & kNoSign) == 0)
                    continue;
                const float brightest = float(Float(s32(arena.dword(kCloudBrightest))));
                const float moved = float(fp::add(fp::mul(Float(mean), fld(arena, kHalf)), cellFloat(row, column)));
                const float high = jumpAboveOrEqual(fp::compare(Float(brightest), Float(moved))) ? moved : brightest;
                u32 kept = 0;
                if (jumpBelowOrEqual(fp::compare(Float(0.0), Float(high))))
                {
                    const Float again = Float(s32(arena.dword(kCloudBrightest)));
                    kept = jumpAboveOrEqual(fp::compare(again, Float(moved))) ? bitsOf(moved) : bitsOf(float(again));
                }
                cell(row, column) = kept;
            }
        }
    }

    u32 left = 0;
    for (u32 column = 0; column < kGrid; ++column)
    {
        for (u32 row = 0; row < kGrid; ++row)
        {
            const u32 point = kCloudPoints + row * kGridRowBytes + column * kPointBytes;
            const u32 corner = kCloudCorners + row * kGridRowBytes + column * kPointBytes;
            const Float value = cellFloat(row, column);
            const Float share = fp::mul(value, Float(kOfByte));
            const Float depth = fp::mul(fp::mul(fld(arena, kSkyCurveScale), Float(kHalfDouble)),
                                        Float(s32(arena.dword(kCloudDepth))));
            const Float drop = fp::mul(share, depth);
            const std::int32_t whole = math.truncated(value);
            const u32 level = u32(whole) & 0xff;
            const std::uint16_t flags = arena.word(kDriverFlags);
            arena.setFloat(point + 4, float(fp::sub(fld(arena, point + 4), drop)));
            u32 alpha = level;
            if ((flags & kDriversAlphaFromNoise) != 0)
                alpha = arena.dword(kCloudBrightest) - u32(s32(arena.dword(kCloudNoise)) >> 1);
            arena.setDword(corner + 8, (alpha << 24) | (level << 16) | (level << 8) | level);
            left = level;
        }
    }
    return left;
}

/* ---------------------------------------------------------------------------
 * The sky's flashes
 * ------------------------------------------------------------------------- */

/* 0x47b350: as a race starts: the flashes' clock at the race's, none lit, no drift. */
nfs::u32 rendersky::flashesReset(App* app)
{
    Arena arena(app);
    arena.setDword(kFlashTick, arena.dword(kTicks));
    const u32 result = frontend::renderobjects::boltsClear(app);
    arena.setDword(kFlashOn, 0);
    arena.setDword(kDriftX, 0);
    arena.setDword(kDriftZ, 0);
    return result;
}

/* 0x47b390: the same, for another caller. */
nfs::u32 rendersky::flashesResetAgain(App* app)
{
    Arena arena(app);
    return flashesReset(app);
}

/* 0x47b3a0: the flash on the grid at 0x6fdc50: the three by three about its cell, each
 * as bright as its row's distance leaves it, if that is brighter than it is. */
nfs::u32 rendersky::flashOnGrid(App* app)
{
    constexpr u32 kVertices = 0x6fdc50, kRowBytes = 0x1a0;
    constexpr double kFalloff = 0.5;  // [0x53b3f8]
    constexpr u32 kDomeKind = 0x55d1f4;
    Arena arena(app);
    FloatMath math(arena);
    s32 distance = -1;
    s32 row = s32(arena.dword(kFlashCellX) - 1);
    for (;;)
    {
        const u32 rowEnd = arena.dword(kFlashCellX) + 2;
        if (row >= s32(rowEnd))
            return rowEnd;
        for (s32 column = s32(arena.dword(kFlashCellZ) - 1); column < s32(arena.dword(kFlashCellZ) + 2); ++column)
        {
            if (row < 0 || row >= s32(kGrid) || column < 0 || column >= s32(kGrid))
                continue;
            const u32 vertex = kVertices + u32(row) * kRowBytes + u32(column) * kVertexBytes;
            const std::uint8_t now = arena.byte(vertex + kVertexColour);
            const u32 away = distance > 0 ? u32(distance) : u32(0) - u32(distance);
            const Float falloff = fp::mul(Float(s32(away)), Float(kFalloff));
            const Float kept = fp::sub(Float(1.0), falloff);
            const Float brightness = Float(s32(arena.byte(kFlashBrightness)));
            const std::uint8_t lit = std::uint8_t(math.truncated(fp::mul(kept, brightness)));
            if (lit <= now)
                continue;
            const u32 level = lit;
            const u32 topByte = arena.dword(kDomeKind) == 2 ? arena.dword(vertex + kVertexColour) & kOpaque : level << 24;
            arena.setDword(vertex + kVertexColour, topByte | (level << 16) | (level << 8) | level);
        }
        ++distance;
        ++row;
    }
}

/* 0x47b4f0: edx points at ebx as vertices at the first of the stack's arguments, by the
 * view eax's camera matrix and its height, their colours and textures' corners from ecx,
 * moved by the stack's other two. */
nfs::u32 rendersky::domeVertices(App* app, u32 view, u32 count, u32 points, u32 corners, u32 vertex,
                               u32 moveUBits, u32 moveVBits)
{
    Arena arena(app);
    const u32 matrix = view + kViewCameraMatrix;
    float shift[3] = { 0.0f, float(-fld(arena, view + kViewHeight)), 0.0f };
    const Vector turned = rotated(arena, shift, matrix);
    shift[0] = turned.x;
    shift[1] = turned.y;
    shift[2] = turned.z;
    const float moveU = floatOf(moveUBits), moveV = floatOf(moveVBits);  // a float's sum is the x87's
    vertices::objectVerticesBy(app, std::int32_t(count), points, vertices::vec::floats(app, matrix), shift, vertex);
    // The eax 0x4bf4c0 leaves is this function's answer for no points: the count it was handed.  For any, the
    // loop's answer below replaces it.
    u32 result = count;
    while (--count != 0xffffffff)
    {
        arena.setDword(vertex + kVertexColour, arena.dword(corners + 8));
        arena.setFloat(vertex + kVertexU, arena.floatAt(corners) + moveU);
        arena.setFloat(vertex + kVertexV, arena.floatAt(corners + 4) + moveV);
        corners += kPointBytes;
        points += kPointBytes;
        vertex += kVertexBytes;
        result = vertex;
    }
    return result;
}

/* 0x47b5c0: the sky's weather up to the race's tick: every so many ticks a chance of a
 * flash somewhere round the camera (and its thunder); the newest flash's brightness and cell
 * on the grid; the clouds' drift, wrapped at one. */
nfs::u32 rendersky::skyWeather(App* app)
{
    constexpr u32 kFlashChance = 0x55d260, kFlashEvery = 0x55d264;
    constexpr u32 kDriftXStep = 0x55d20c, kDriftZStep = 0x55d210;
    constexpr double kHalfWay = 3000.0;  // [0x53b400]
    constexpr double kPerCell = 0.0022222222222222222;  // [0x53b408]
    constexpr double kRoundUp = 0.5;  // [0x53b410]
    constexpr u32 kSpread = 1500, kHalfSpread = 0x2ee;
    constexpr s32 kLastCell = 12;
    Arena arena(app);
    FloatMath math(arena);
    float place[3], unit[3], flash[3];
    u32 brightness;
    for (;;)
    {
        const u32 tick = arena.dword(kFlashTick);
        if (s32(tick) >= s32(arena.dword(kTicks)))
            return tick;
        const u32 every = arena.dword(kFlashEvery);
        if (arena.dword(kFlashChance) != 0 && every != 0)
        {
            if (s32(tick) % s32(every) == 0 && port::nextRandom(app) % 100 < arena.dword(kFlashChance))
            {
                const u32 x = port::nextRandom(app) % kSpread - kHalfSpread;
                const u32 z = port::nextRandom(app) % kSpread - kHalfSpread;
                place[0] = float(Float(s32(x)));
                place[1] = 0.0f;
                place[2] = float(Float(s32(z)));
                vertices::vec::unit(place, unit);
                const float angle = float(frontend::simcameras::angleOfFloatsValue(
                    app, bitsOf(unit[2]), bitsOf(unit[0])));
                host::pointHeight(app, place);
                frontend::renderobjects::boltStrike(app, bitsOf(place[0]), bitsOf(place[1]),
                                                                     bitsOf(place[2]), bitsOf(angle));
                port::farEffectAimed(app, x << 16, z << 16);  // the thunder, from where the bolt struck
            }
            const u32 lit = frontend::renderobjects::boltGlow(app, flash, &brightness);
            arena.setDword(kFlashOn, lit);
            if (lit != 0)
            {
                const Float halfWay = Float(kHalfWay), perCell = Float(kPerCell);
                const Float cellX = fp::mul(fp::add(Float(flash[0]), halfWay), perCell);
                const Float cellZ = fp::mul(perCell, fp::add(halfWay, Float(flash[2])));
                arena.setByte(kFlashBrightness, std::uint8_t(brightness));
                const Float roundUp = Float(kRoundUp);
                const float atX = float(fp::add(cellX, roundUp));
                const float atZ = float(fp::add(roundUp, cellZ));
                const auto inGrid = [&](float at) {
                    const s32 cell = math.truncated(Float(at));
                    if (cell >= kLastCell)
                        return u32(kLastCell);
                    return u32(cell > 0 ? cell : 0);
                };
                arena.setDword(kFlashCellX, inGrid(atX));
                arena.setDword(kFlashCellZ, inGrid(atZ));
            }
        }
        const float driftX = float(fp::add(fld(arena, kDriftXStep), fld(arena, kDriftX)));
        const float driftZ = float(fp::add(fld(arena, kDriftZStep), fld(arena, kDriftZ)));
        arena.setFloat(kDriftX, driftX);
        arena.setFloat(kDriftZ, driftZ);
        if (s32(arena.dword(kDriftX)) > s32(kFloatOne))
            arena.setDword(kDriftX, 0);
        if (s32(arena.dword(kDriftZ)) > s32(kFloatOne))
            arena.setDword(kDriftZ, 0);
        arena.setDword(kFlashTick, tick + 1);
    }
}

}

}
