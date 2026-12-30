#include <nfs3hp.h>
#include "game_settings.h"
#include "native_carstate.h"
#include "native_frontend.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simeffects.h"
#include "native_render.h"
#include "native_thrash.h"
#include "native_track.h"
#include "native_vertices.h"
#include "port_frames.h"
#include "port_lists.h"
#include "port_thrash.h"
#include "port_vertex.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#ifdef __ANDROID__
#include <SDL3/SDL_system.h>
#endif

/* a * b + c fused into one fma rounds once where the x87 rounds twice. */
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

/* The game's hottest vertex and polygon loops, native whole since phase 2
 * (2026-10-27): typed functions in nfs3hp::vertices (native_vertices.h) that
 * the game's code calls by name, their locals C++ variables.
 * They do the original's arithmetic in the original's order, rounded as the
 * game's code rounds it, at single precision.  They carry the
 * port's changes to their code: the mirror's cars at the main view's detail
 * (carDetailOf) and its headlight light on the road (mirrorAsMain), the alpha intensity's
 * scaling on this driver.
 * (The hooks left at the end -- arenaReset, the [COMM] traces --
 * only watch, and always hand the call on to the game's code.)
 *
 * The arithmetic is the emulated FPU's own (SingleMath: FPU::add, sub, mul, div
 * and sqrt, which round as the control word asks -- a float's 24 bits at
 * single precision, the double as it is at 53 or 64), on values kept as wide
 * as the x87 stack keeps them; a float is made only where the original stores
 * one (fstp dword), an integer only through FPU::toInteger (fistp, in the
 * control word's rounding).
 *
 * At single precision to nearest the hot loops (FloatMath) run as the host's
 * floats instead: with float inputs, float arithmetic gives the x87's bits -- a
 * double holds every product and sum of two floats well enough that rounding it
 * again to a float is the correct rounding -- as long as nothing leaves a
 * float's normal range, where the x87's wider exponent keeps what a float turns
 * into an infinity or a denormal.  One track vertex does: a product past the
 * largest float (2026-09-25).  So the values a float loop starts from are
 * looked at first (inBand, chainBand): within the band, nothing it works out
 * can leave the range, and the floats are the x87's bit for bit; a value
 * outside it sends that vertex, or that call, the emulated FPU's way.  No
 * exception flags are read: the host's arithmetic runs unhindered.
 *
 * Memory comes out as the game's code leaves it, all but its stack, whose
 * locals are C++ variables here; of the registers, the result where the game's
 * callers read it.  The flags and the FPU status word, which no caller reads
 * after a call, are left as they come but where the result takes the status
 * (fnstsw). */
namespace nfs3hp
{

// nfs3hp_main.cpp: a view pass's kind as the main view's where the mirror is drawn in full.
nfs::u32 mirrorAsMain(nfs::u32 kind);

namespace vertices
{

namespace
{

/* The typed natives: a core with named parameters that keeps its locals in C++ and gives back the
 * result the game's callers read, the x87 as the game's code leaves it. */
using App = nfs::App;
using nfs::u32;
using i32 = std::int32_t;

// Cores further down that the ones before them call straight, where the game's code calls them.
u32 clipTriangleOf(App* app, u32 a, u32 b, u32 c);
u32 projectedTriangleOf(App* app, u32& cursor, u32 a, u32 b, u32 c, bool fromInside);
u32 clipQuadOf(App* app, u32 a, u32 b, u32 c, u32 d);
void clipTriangleByZOf(App* app, u32 a, u32 b, u32 c);
u32 sortedBucketsOf(App* app, u32 list, u32 start);

inline float asFloat(nfs::u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

inline nfs::u32 asBits(float value)
{
    nfs::u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* The cache line at an arena address asked for from memory ahead of its use: a hint and nothing more, for any
 * address.  The small in-order cores of the slowest phones stand still for a line that is not there. */
inline void ahead(App* app, u32 address)
{
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(app->memoryBase() + address);
#else
    (void)app;
    (void)address;
#endif
}

/* On the way down a list of polygons, each one's next at +0 and its `corners` vertices from +8, at `polygon`:
 * the vertices of the next, and the record of the one after it, asked for ahead. */
inline void listAhead(App* app, u32 polygon, u32 corners)
{
    const u32 next = app->getMemory<u32>(polygon);
    if (next == 0)
        return;
    ahead(app, app->getMemory<u32>(next));
    for (u32 i = 0; i < corners; ++i)
        ahead(app, app->getMemory<u32>(next + 8 + 4 * i));
}

/* The arithmetic as floats: exact at the game's single precision to nearest (24 bits, fp::) while
 * nothing over- or underflows. */
struct FloatMath
{
    typedef float Value;
    static Value add(Value a, Value b) { return a + b; }
    static Value sub(Value a, Value b) { return a - b; }
    static Value mul(Value a, Value b) { return a * b; }
    static Value div(Value a, Value b) { return a / b; }
    static Value sqrt(Value a) { return std::sqrt(a); }
};

/* The arithmetic as the game's code does it, through the emulated FPU:
 * each result rounded as the control word asks at the time (FPU::add and the
 * rest), whatever the operands -- a float from memory or a double -- and with
 * the x87's range.  Exact in every mode; what the natives call M. */
struct SingleMath
{
    typedef double Value;
    SingleMath() {}
    Value add(Value a, Value b) const { return double(fp::add(nfs::Float(a), nfs::Float(b))); }
    Value sub(Value a, Value b) const { return double(fp::sub(nfs::Float(a), nfs::Float(b))); }
    Value mul(Value a, Value b) const { return double(fp::mul(nfs::Float(a), nfs::Float(b))); }
    Value div(Value a, Value b) const { return double(fp::div(nfs::Float(a), nfs::Float(b))); }
    Value sqrt(Value a) const { return double(fp::sqrt(nfs::Float(a))); }
    // A value handed in by the race's files.
    Value of(const nfs::Extended& a) const { return a.value; }
};

/* The arithmetic of a race at the Modern Patch's 64 bits (game_extended.h), nothing rounded until it is
 * stored. */
struct RaceMath
{
    typedef nfs::Extended Value;
    Value add(const Value& a, const Value& b) const { return xfp::add(a, b); }
    Value sub(const Value& a, const Value& b) const { return xfp::sub(a, b); }
    Value mul(const Value& a, const Value& b) const { return xfp::mul(a, b); }
    Value div(const Value& a, const Value& b) const { return xfp::div(a, b); }
    Value sqrt(const Value& a) const { return xfp::sqrt(a); }
    Value of(const nfs::Extended& a) const { return a; }
};

/* fistp of either's value. */
i32 toWhole(double value)
{
    return fp::toInteger<i32>(value);
}

i32 toWhole(const nfs::Extended& value)
{
    return xfp::toInteger<i32>(value);
}

/* `work` by the arithmetic at the race's precision: what the simulation calls below. */
template <typename Work>
inline auto atRacePrecision(const Work& work)
{
    typedef decltype(work(RaceMath())) Result;
    if (nfs::ExtendedMode::s_on)
        return Result(work(RaceMath()));
    return Result(work(SingleMath()));
}

/* The bands that keep float arithmetic the x87's.  A float's bits are in one when it is a zero or
 * a normal float within it, never an infinity, a NaN or a denormal.
 *
 * inBand, 2^-60 <= |x| < 2^61: a product of two such is 2^-120 or more and under 2^122, a normal
 * float rounded as the x87 rounds it; a sum of those, or of floats, is the x87's too -- where it
 * cancels it is exact, a multiple of 2^-143 that a float holds even below 2^-126.  So sums of
 * products of two (a matrix's turn, a dot product) come out the x87's bit for bit.
 *
 * chainBand, 2^-40 <= |x| < 2^41: room for three factors, a quotient or a projection's chain; what
 * each loop needs of it is said where it is used. */
inline bool inBand(u32 bits)
{
    const u32 magnitude = bits & 0x7fffffff;
    return magnitude == 0 || magnitude - 0x21800000u < 0x5e000000u - 0x21800000u;
}

inline bool inBand(float value)
{
    return inBand(asBits(value));
}

inline bool chainBand(u32 bits)
{
    const u32 magnitude = bits & 0x7fffffff;
    return magnitude == 0 || magnitude - 0x2b800000u < 0x54000000u - 0x2b800000u;
}

inline bool chainBand(float value)
{
    return chainBand(asBits(value));
}

/* Whether `count` floats are all inBand, without a branch for each.  The magnitude less one takes a zero to the
 * top, which is let through apart. */
inline bool allInBand(const float* values, int count)
{
    u32 outside = 0;
    for (int i = 0; i < count; ++i)
    {
        const u32 magnitude = asBits(values[i]) << 1;  // the sign gone
        outside |= u32(magnitude - 0x43000000u >= 0xbc000000u - 0x43000000u) & u32(magnitude != 0);
    }
    return outside == 0;
}

/* chainBand, and not a zero: what a sum may be added to and swallow anything under a float's range. */
inline bool chainBandNonzero(float value)
{
    return (asBits(value) & 0x7fffffff) != 0 && chainBand(value);
}

/* Whether `count` floats are all in chainBand, without a branch for each. */
inline bool allChainBand(const float* values, int count)
{
    u32 outside = 0;
    for (int i = 0; i < count; ++i)
    {
        const u32 magnitude = asBits(values[i]) << 1;  // the sign gone
        outside |= u32(magnitude - 0x57000000u >= 0xa8000000u - 0x57000000u) & u32(magnitude != 0);
    }
    return outside == 0;
}

inline bool allChainBand(std::initializer_list<float> values)
{
    return allChainBand(values.begin(), int(values.size()));
}

/* Two products of differences as the x87 works them out,
 *   one = (p - q) * (r - s),  two = (t - u) * (v - w),  all eight floats,
 * for a comparison of the two -- a polygon's facing -- on the x87 stack, never
 * stored.  At single precision to nearest: a difference of floats comes out
 * of float arithmetic as the x87 has it, unless it overflows; a product of two
 * floats is exact in a double; and rounding each to 24 bits cannot swap two
 * that lie further apart than 2^-20 of the larger.  So the exact products are
 * returned, which compare as the rounded ones would, and fp::'s rounding is
 * done only for a near tie or an infinity. */
#if defined(__arm__)
/* On 32-bit ARM fmax is a call and doubles are dear: the two as floats, which are compared and nothing else. */
struct CrossProducts
{
    float two;
    float one;
};
#else
struct CrossProducts
{
    double two;
    double one;
};
#endif

/* crossProducts' rare case, the products near each other or a difference not finite: through fp::. */
[[gnu::noinline]] CrossProducts crossProductsRounded(float p, float q, float r, float s, float t, float u, float v,
                                                     float w)
{
    const SingleMath M;
    const double two = M.mul(M.sub(t, u), M.sub(v, w)), one = M.mul(M.sub(p, q), M.sub(r, s));
#if defined(__arm__)
    // Which is the larger, or not a number: a float might not hold the two themselves.
    return {two != two || one != one ? float(two + one) : two > one ? 1.0f : two < one ? -1.0f : 0.0f, 0.0f};
#else
    return {two, one};
#endif
}

[[gnu::always_inline]] inline CrossProducts crossProducts(float p, float q, float r, float s, float t, float u,
                                                          float v, float w)
{
    const float a = p - q;
    const float b = r - s;
    const float c = t - u;
    const float d = v - w;
#if defined(__arm__)
    /* The products rounded to floats keep the order of the exact ones where they differ at all, and the x87's
     * too where they lie further apart than 2^-20 of the larger and than 2^-100, far above what a denormal rounds
     * by.  An infinity or a NaN, of a difference, a product or the sum, fails the comparison: an infinite
     * difference is not above an infinite sum. */
    const float first = a * b;
    const float second = c * d;
    if (std::fabs(second - first) > 0x1p-20f * (std::fabs(first) + std::fabs(second)) + 0x1p-100f)
        [[likely]] return {second, first};
    return crossProductsRounded(p, q, r, s, t, u, v, w);
#else
    // An infinity or a NaN among the differences is one of the products too, and fails the comparison here as well.
    const double one = double(a) * double(b);
    const double two = double(c) * double(d);
    if (std::fabs(two - one) > 0x1p-20 * std::fmax(std::fabs(one), std::fabs(two)))
        [[likely]] return {two, one};
    return crossProductsRounded(p, q, r, s, t, u, v, w);
#endif
}

/* 0x4bbde0, Render_GetTm's buffer taken on by `bytes`, what it was to `slot`: 1, or 0 when the
 * buffer has run out. */
u32 commitArena(App* app, u32& slot, u32 bytes)
{
    return frontend::rendercars::host::arenaTake(app, &slot, bytes);
}

/* 0x4bbe40 (rendercars's arenaHere): where Render_GetTm's buffer is now, to `here`; 1, or 0 when it
 * has run out. */
u32 arenaHereTo(App* app, u32& here)
{
    return frontend::rendercars::host::arenaHere(app, &here);
}

/* The x87's status word as an fcomp of `a` with `b` leaves it (fnstsw), over the low half of `value`
 * -- where a caller reads that value as the result. */
u32 statusAfterCompare(u32 value, double a, double b)
{
    return (value & 0xffff0000) | fp::compare(a, b);
}

/* 0x41a3e0: the colour of a track vertex, darkened by how far off the view's
 * axis it lies and by the fog past [0x552e04].  Written to `out`. */
template <typename Math>
void shadeVertex(nfs::App* app, const Math& math, float x, float y, float z, nfs::u32 colour,
                 nfs::u32 out)
{
    const float inverse = float(math.div(1.0f, z));
    const float absX = 0.0f > x ? -x : x;
    const float absY = 0.0f > y ? -y : y;
    const float offX = float(math.mul(absX, inverse));
    const float offY = float(math.mul(inverse, absY));
    float fog = 1.0f;
    const float fogStart = app->getMemory<float>(nfs::u32(0x552e04));
    if (z > fogStart)
        fog = float(math.sub(1.0f, math.mul(math.sub(z, fogStart), app->getMemory<float>(nfs::u32(0x552e10)))));
    // Each clamped to [0, 1] -- the upper bound by the bits, as a signed integer.
    const float clampX = 0.0f > offX ? 0.0f : (nfs::s32(asBits(offX)) > 0x3f800000 ? 1.0f : offX);
    const float clampY = 0.0f > offY ? 0.0f : (nfs::s32(asBits(offY)) > 0x3f800000 ? 1.0f : offY);
    // On the x87 stack all the way to the fistp ([0x536c74] 0.5f, [0x536c7c] 65536.0).
    const double light = double(math.mul(math.mul(math.sub(1.0f, math.mul(math.add(clampX, clampY), 0.5f)), fog),
                                         65536.0f));
    // fistp as the game's code has it: the control word's rounding, the
    // indefinite past an integer's range.
    nfs::u32 level = nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(light)));
    if (nfs::s32(level) >= 0x10000)
        level = 0xffff;
    level = (level >> 8) & 0xff;
    const nfs::u32 redBlue = (colour & 0xff00ff) * level;
    const nfs::u32 alphaGreen = ((colour & 0xff00ff00) >> 8) * level;
    app->getMemory<nfs::u32>(out) = (alphaGreen & 0xff00ff00) | ((redBlue >> 8) & 0xff00ff);
}

/* The clip code of a point in view space, as 0x41a550 builds it: 0x10 nearer
 * than [0x552e0c], 0x20 past [0x552e08], 8/4 above/below, 2/1 right/left. */
nfs::u8 clipCode(float x, float y, float z, float nearest, float farthest)
{
    nfs::u8 code = 0;
    if (!(z >= nearest))
        code |= 0x10;
    if (z > farthest)
        code |= 0x20;
    if (y > z)
        code |= 8;
    else if (-z > y)
        code |= 4;
    if (x > z)
        code |= 2;
    else if (-z > x)
        code |= 1;
    return code;
}

/* 0x41a550's work: `count` track vertices at `in` (3 floats each) by the view
 * `view` -- 3x3 matrix at +0x28, position at +0x58, colours at +0x70/+0x74 --
 * into view space and onto the screen at `out` (0x1c bytes each), with the
 * 0x20-byte records from `record` on.  A vertex behind the view is mirrored
 * into the second view when +0x74 is set. */
template <typename Math>
void trackVertex(App* app, const Math& math, const float* m, const float* t, u32 frontColour, u32 backColour,
                 float nearest, float farthest, const float* v, u32 out, u32 record)
{
    // Rotated, stored, then moved: each a float in memory in between.
    const float rx = float(math.add(math.add(math.mul(v[0], m[0]), math.mul(v[1], m[3])), math.mul(v[2], m[6])));
    const float ry = float(math.add(math.add(math.mul(v[0], m[1]), math.mul(v[1], m[4])), math.mul(v[2], m[7])));
    const float rz = float(math.add(math.add(math.mul(v[0], m[2]), math.mul(v[1], m[5])), math.mul(v[2], m[8])));
    const float x = float(math.add(rx, t[0]));
    const float y = float(math.add(ry, t[1]));
    nfs::u32 zBits = asBits(float(math.add(rz, t[2])));
    if ((zBits & 0x7fffffff) == 0)
        zBits = 0x37800080;
    const float z = asFloat(zBits);
    const float inverse = nfs::s32(zBits) < 0x3f800000 ? 1.0f : float(math.div(1.0f, z));
    app->getMemory<float>(out + 0xc) = float(math.mul(math.add(math.mul(x, inverse), 1.0f), 0.5f));
    app->getMemory<float>(out + 0x10) = float(math.mul(math.add(math.mul(y, inverse), 1.0f), 0.5f));
    app->getMemory<float>(out) = float(math.div(app->getMemory<float>(record + 0xc), inverse));

    if (!(0.0f >= z))
    {
        app->getMemory<nfs::u16>(out + 4) = clipCode(x, y, z, nearest, farthest);
        if (!(z >= farthest))
            shadeVertex(app, math, x, y, z, frontColour, out + 0x14);
    }
    else if (backColour != 0)
    {
        const float bx = asFloat(asBits(x) ^ 0x80000000);
        const float by = asFloat(asBits(y) ^ 0x80000000);
        const float bz = asFloat(zBits ^ 0x80000000);
        app->getMemory<nfs::u16>(out + 6) = clipCode(bx, by, bz, nearest, farthest);
        if (!(bz >= farthest))
            shadeVertex(app, math, bx, by, bz, backColour, out + 0x18);
    }
}

/* What trackVertexList reads of its view, once for all its vertices. */
struct TrackView
{
    const float* m;
    const float* t;
    u32 frontColour, backColour;
    float nearest, farthest;
    bool inBand;  // the matrix, the position, the far plane and the fog's start and slope in chainBand

    TrackView(App* app, u32 view)
        : m(&app->getMemory<float>(view + 0x28)), t(&app->getMemory<float>(view + 0x58)),
          frontColour(app->getMemory<nfs::u32>(view + 0x70)), backColour(app->getMemory<nfs::u32>(view + 0x74)),
          nearest(app->getMemory<float>(nfs::u32(0x552e0c))), farthest(app->getMemory<float>(nfs::u32(0x552e08)))
    {
        inBand = chainBand(farthest) && chainBand(app->getMemory<float>(nfs::u32(0x552e04)))
                 && chainBand(app->getMemory<float>(nfs::u32(0x552e10)));
        for (int i = 0; i < 9; ++i)
            inBand = inBand && chainBand(m[i]);
        for (int i = 0; i < 3; ++i)
            inBand = inBand && chainBand(t[i]);
    }
};

/* One vertex of trackVertexList: as floats when it and the view are in chainBand -- the vertex's three, the
 * record's +0xc, the matrix, the position, the far plane and the fog's start and slope -- and the emulated
 * FPU's way otherwise.  In the band floats are the x87's: the turn and the move are sums of products
 * of two (inBand's case); z is 1 or more where it is divided by, so 1/z is a normal float; x / z and
 * y / z, under a float's range, are swallowed by the 1 added to them; the record's value over 1/z
 * stays under 2^126; and the shade's 1/z, of a z within (0, the far plane), its products, and the
 * fog are stored as floats, or swallowed by the 1 they are taken from, before anything else meets
 * them, so a product under a float's range makes no difference there either. */
void trackVertexOne(App* app, const TrackView& view, u32 in, u32 out, u32 record)
{
    app->getMemory<nfs::u16>(out + 6) = 0x10;
    app->getMemory<nfs::u32>(out + 0x18) = 0;
    app->getMemory<nfs::u32>(out + 8) = record;
    app->getMemory<nfs::u16>(out + 4) = 0x10;
    app->getMemory<nfs::u32>(out + 0x14) = 0;

    const float* v = &app->getMemory<float>(in);
    if (view.inBand && chainBand(v[0]) && chainBand(v[1]) && chainBand(v[2])
        && chainBand(app->getMemory<float>(record + 0xc)))
    {
        trackVertex(app, FloatMath(), view.m, view.t, view.frontColour, view.backColour, view.nearest, view.farthest,
                    v, out, record);
    }
    else
    {
        trackVertex(app, SingleMath(), view.m, view.t, view.frontColour, view.backColour, view.nearest, view.farthest,
                    v, out, record);
    }
}

#if defined(__ARM_NEON)
u32 trackVerticesByFours(App* app, const TrackView& view, u32 count, u32 in, u32 out, u32 record);
#endif

void trackVertexList(App* app, u32 address, u32 count, u32 in, u32 out, u32 record)
{
    const TrackView view(app, address);
    u32 done = 0;
#if defined(__ARM_NEON)
    done = trackVerticesByFours(app, view, count, in, out, record);
#endif
    for (; done < count; ++done)
        trackVertexOne(app, view, in + done * 0xc, out + done * 0x1c, record + done * 0x20);
}

/* 0x41a550's work: trackVertexList, at the game's single precision to nearest. */
void trackVerticesOf(App* app, u32 view, u32 count, u32 in, u32 out, u32 record)
{
    trackVertexList(app, view, count, in, out, record);
}

/* 0x4bf4c0's clip code of one projected vertex, from the bits of its floats
 * compared as signed integers: 0x10 when 1/z is negative or past [0x7d34f8],
 * else 8/4 for y before [0x7d3504]/past [0x7d3500] and 1/2 for x before
 * [0x7d34fc]/past [0x7d350c]. */
nfs::u8 objectClip(nfs::App* app, nfs::u32 out)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    const nfs::u32 inverse = word(out + 0xc);
    if ((inverse & 0x80000000) || nfs::s32(inverse) >= nfs::s32(word(0x7d34f8)))
        return 0x10;
    nfs::u8 code = 0;
    // One axis: below `low` (or negative) sets `under`, past `high` sets `over`.
    auto axis = [&](nfs::u32 value, nfs::u32 low, nfs::u32 high, nfs::u8 under, nfs::u8 over) {
        if ((value & 0x80000000) || nfs::s32(value) < nfs::s32(low))
            code |= under;
        else if (nfs::s32(value) > nfs::s32(high))
            code |= over;
    };
    axis(word(out + 4), word(0x7d3504), word(0x7d3500), 8, 4);
    axis(word(out), word(0x7d34fc), word(0x7d350c), 1, 2);
    return code;
}

/* 0x4bf4c0's work: `count` (at least 1) object vertices from `in`, 3 floats
 * each, turned by the 3x3 `matrix` and moved by `position` into view space and
 * onto the screen at `out`, 0x20 bytes each: x, y, z, 1/z, and the clip code at
 * +0x14.  Pipelined as the original is: a vertex is moved while the one before
 * it is projected. */
struct ObjectFrame
{
    const float* m;
    const float* t;
    float scaleX, scaleY, centreX, centreY;
    /* The matrix, the position and the scales in chainBand, the centres too and not zero:
     * the vertices' own values decide the rest (objectMoveFits, objectProjectionFits). */
    bool inBand;

    ObjectFrame(App* app, const float* matrix, const float* position)
        : m(matrix), t(position),
          scaleX(app->getMemory<float>(nfs::u32(0x56009c))), scaleY(app->getMemory<float>(nfs::u32(0x5600a0))),
          centreX(app->getMemory<float>(nfs::u32(0x5600a4))), centreY(app->getMemory<float>(nfs::u32(0x5600a8)))
    {
        inBand = chainBand(scaleX) && chainBand(scaleY) && chainBandNonzero(centreX) && chainBandNonzero(centreY);
        for (int i = 0; i < 9; ++i)
            inBand = inBand && chainBand(m[i]);
        for (int i = 0; i < 3; ++i)
            inBand = inBand && chainBand(t[i]);
    }
};

/* port: a corner's z, kept a millimetre off the plane the camera stands in.  In that plane a corner has no 1/z and so no
 * place on the screen, and the triangles that had it were missing from the frame: now and then a piece of the road
 * between the camera and the car, for a single frame.  The game's code here asks for a z of 1 where all its other
 * code asks for one of 0.  Its 1/65536 for that 0 is too little: the clipper takes numbers so large from each other that
 * the edges two triangles share come apart. */
constexpr float kLeastZ = 0x1p-10f;

inline float offCameraPlane(float z)
{
    return std::fabs(z) < kLeastZ ? std::copysign(kLeastZ, z) : z;
}

/* Rotated and moved on the x87 stack, stored once; z off 0 (offCameraPlane).  1/z back. */
template <typename Math>
float objectMove(App* app, const Math& math, const ObjectFrame& f, u32 from, u32 to)
{
    const float* m = f.m;
    const float* t = f.t;
    const float* v = &app->getMemory<float>(from);
    const auto x = math.add(math.add(math.mul(v[0], m[0]), math.mul(v[1], m[3])), math.mul(v[2], m[6]));
    const auto y = math.add(math.add(math.mul(v[0], m[1]), math.mul(v[1], m[4])), math.mul(v[2], m[7]));
    const auto z = math.add(math.add(math.mul(v[0], m[2]), math.mul(v[1], m[5])), math.mul(v[2], m[8]));
    app->getMemory<float>(to) = float(math.add(x, t[0]));
    app->getMemory<float>(to + 4) = float(math.add(y, t[1]));
    const float depth = offCameraPlane(float(math.add(z, t[2])));
    app->getMemory<float>(to + 8) = depth;
    return float(math.div(1.0f, depth));
}

/* The move as floats is the x87's when the vertex is in chainBand with the frame: sums of products
 * of two, under 2^85 -- and 1/z of that, 2^-85 or more, a normal float. */
inline bool objectMoveFits(const ObjectFrame& f, const float* v)
{
    return f.inBand && chainBand(v[0]) && chainBand(v[1]) && chainBand(v[2]);
}

template <typename Math>
void objectProject(App* app, const Math& math, const ObjectFrame& f, u32 at, float inverse)
{
    const auto overX = math.mul(f.scaleX, inverse);
    const auto overY = math.mul(f.scaleY, inverse);
    const auto y = math.mul(overY, app->getMemory<float>(at + 4));
    const auto x = math.mul(overX, app->getMemory<float>(at));
    app->getMemory<float>(at + 0xc) = inverse;
    app->getMemory<float>(at) = float(math.add(x, f.centreX));
    app->getMemory<float>(at + 4) = float(math.add(y, f.centreY));
}

/* The projection as floats is the x87's when the moved x and y are in chainBand and z is too and
 * not zero: 1/z, the scales times it and those times x and y all stay within 2^-121 .. 2^122. */
inline bool objectProjectionFits(App* app, const ObjectFrame& f, u32 at)
{
    return f.inBand && chainBand(app->getMemory<float>(at)) && chainBand(app->getMemory<float>(at + 4))
           && chainBandNonzero(app->getMemory<float>(at + 8));
}

/* A vertex's move, as floats where it fits. */
float objectMoveChosen(App* app, const ObjectFrame& f, u32 from, u32 to)
{
    if (objectMoveFits(f, &app->getMemory<float>(from)))
    {
        return objectMove(app, FloatMath(), f, from, to);
    }
    return objectMove(app, SingleMath(), f, from, to);
}

/* A vertex's projection, as floats where it fits. */
void objectProjectChosen(App* app, const ObjectFrame& f, u32 at, float inverse)
{
    if (objectProjectionFits(app, f, at))
    {
        objectProject(app, FloatMath(), f, at, inverse);
        return;
    }
    objectProject(app, SingleMath(), f, at, inverse);
}

/* objectVertexList: each vertex's move and projection as floats where they fit, the emulated FPU's
 * way where they do not. */
void objectVertexList(App* app, i32 count, u32 in, const float* matrix, const float* position, u32 out)
{
    const ObjectFrame f(app, matrix, position);
    auto move = [&](nfs::u32 from, nfs::u32 to) { return objectMoveChosen(app, f, from, to); };
    auto project = [&](nfs::u32 at, float inverse) { objectProjectChosen(app, f, at, inverse); };

    float inverse = move(in, out);
    for (nfs::s32 left = count - 1; left > 0; --left)
    {
        in += 0xc;
        const float next = move(in, out + 0x20);
        project(out, inverse);
        inverse = next;
        app->getMemory<nfs::u8>(out + 0x14) = objectClip(app, out);
        out += 0x20;
    }
    project(out, inverse);
    app->getMemory<nfs::u8>(out + 0x14) = objectClip(app, out);
}

/* A point `v` turned by the 3x3 matrix `m`, stored as floats, then moved by `t`, stored again: `p`. */
template <typename Math>
inline void turnAndMove(const Math& math, const float* v, const float* m, const float* t, float* p)
{
    for (int j = 0; j < 3; ++j)
        p[j] = float(math.add(math.add(math.mul(v[0], m[j]), math.mul(v[1], m[3 + j])), math.mul(v[2], m[6 + j])));
    for (int j = 0; j < 3; ++j)
        p[j] = float(math.add(p[j], t[j]));
}

/* The projection's scales and centre on the screen, [0x56009c] to [0x5600a8], and whether they are in
 * chainBand (projectToScreenOf). */
struct ScreenScales
{
    float k1, k2, c1, c2;
    bool fits;

    explicit ScreenScales(App* app)
        : k1(app->getMemory<float>(nfs::u32(0x56009c))), k2(app->getMemory<float>(nfs::u32(0x5600a0))),
          c1(app->getMemory<float>(nfs::u32(0x5600a4))), c2(app->getMemory<float>(nfs::u32(0x5600a8))),
          fits(chainBand(k1) && chainBand(k2) && chainBand(c1) && chainBand(c2))
    {
    }
};

/* The projection inline in the game's drawing: x, y, z in view space to the
 * screen record's first four words -- x, y on the screen, z, 1/z -- as
 * 0x41bf30 and the rest write it, z of zero first made 0x37800080. */
inline void projectToScreenOf(const SingleMath& M, const ScreenScales& s, nfs::u32* record, float x, float y, float& z)
{
    if (!(asBits(z) & 0x7fffffff))
        z = asFloat(0x37800080);
    float inverse;
    /* As floats where all of it is in chainBand: 1/z, a scale times it and that times x or y stay within
     * 2^-121 .. 2^122 or are zero (objectProjectionFits). */
    if (s.fits && chainBand(x) && chainBand(y) && chainBand(z)) [[likely]]
    {
        inverse = 1.0f / z;
        record[0] = asBits(s.k1 * inverse * x + s.c1);
        record[1] = asBits(s.k2 * inverse * y + s.c2);
    }
    else
    {
        inverse = float(M.div(1.0, z));
        record[0] = asBits(float(M.add(M.mul(M.mul(s.k1, inverse), x), s.c1)));
        record[1] = asBits(float(M.add(M.mul(M.mul(s.k2, inverse), y), s.c2)));
    }
    record[2] = asBits(z);
    record[3] = asBits(inverse);
}

/* projectToScreenOf to the record at `record` in the game's memory. */
inline void projectToScreen(nfs::App* app, const SingleMath& M, const ScreenScales& s, nfs::u32 record, float x, float y,
                            float& z)
{
    nfs::u32 words[4];
    projectToScreenOf(M, s, words, x, y, z);
    for (nfs::u32 k = 0; k < 4; ++k)
        app->getMemory<nfs::u32>(record + 4 * k) = words[k];
}

/* 0x4e03b0: vectors turned by a 3x3 matrix, the row vector on the left.
 *   count; the vectors in; the matrix; the vectors out
 * All three of a vector are read before it is written, so it turns in place as
 * well; the matrix is read again for each, as the code reads it.  Called from a
 * dozen places; a twentieth of a split-screen race. */
template <typename Math>
inline void rotateVector(const Math& math, float v0, float v1, float v2, const float* m, float* out)
{
    const float x = float(math.add(math.add(math.mul(v0, m[0]), math.mul(v1, m[3])), math.mul(v2, m[6])));
    const float y = float(math.add(math.add(math.mul(v0, m[1]), math.mul(v1, m[4])), math.mul(v2, m[7])));
    const float z = float(math.add(math.add(math.mul(v0, m[2]), math.mul(v1, m[5])), math.mul(v2, m[8])));
    out[0] = x;
    out[1] = y;
    out[2] = z;
}

/* Whether the `bytes` at `a` and the `otherBytes` at `b` share any. */
inline bool overlapping(const void* a, std::uintptr_t bytes, const void* b, std::uintptr_t otherBytes)
{
    const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(a), other = reinterpret_cast<std::uintptr_t>(b);
    return bytes != 0 && otherBytes != 0 && from < other + otherBytes && other < from + bytes;
}

#if defined(__ARM_NEON)
/* NFS_EXACT_CHECK (the Advanced screen's check_exact): what the NEON lists work out four at a time worked
 * out one by one too, a difference logged -- [EXACT] lines; for a check run only. */
bool exactCheck()
{
    static const bool s_on = [] {
        const char* value = SDL_getenv("NFS_EXACT_CHECK");
        return value && *value && *value != '0';
    }();
    return s_on;
}

void exactCount(const char* what, bool same)
{
    static std::atomic<unsigned> s_checked{0}, s_differ{0};
    const unsigned checked = s_checked.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!same)
    {
        const unsigned differ = s_differ.fetch_add(1, std::memory_order_relaxed) + 1;
        if ((differ & (differ - 1)) == 0)
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[EXACT] %s differs (%u so far)", what, differ);
    }
    if (checked % 200000 == 0)
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[EXACT] vertices: %u checked, %u differ", checked,
                    s_differ.load(std::memory_order_relaxed));
}

/* What 32-bit ARM's NEON has not by itself.  Nor has it a division or a root, only estimates of them: those
 * are the FPU's there, one lane at a time, exact as arm64's.  And it takes a denormal for a zero, in and out,
 * which none of the lists below comes to: each says why. */

// Whether every lane is all ones.
inline bool allLanes(uint32x4_t lanes)
{
#if defined(__aarch64__)
    return vminvq_u32(lanes) == 0xffffffffu;
#else
    const uint32x2_t both = vand_u32(vget_low_u32(lanes), vget_high_u32(lanes));
    return (vget_lane_u32(both, 0) & vget_lane_u32(both, 1)) == 0xffffffffu;
#endif
}

inline uint32x4_t zeroLanes(uint32x4_t values)
{
    return vceqq_u32(values, vdupq_n_u32(0));
}

// 1 / each lane.
inline float32x4_t reciprocals(float32x4_t values)
{
#if defined(__aarch64__)
    return vdivq_f32(vdupq_n_f32(1.0f), values);
#else
    float32x4_t r = vdupq_n_f32(1.0f / vgetq_lane_f32(values, 0));
    r = vsetq_lane_f32(1.0f / vgetq_lane_f32(values, 1), r, 1);
    r = vsetq_lane_f32(1.0f / vgetq_lane_f32(values, 2), r, 2);
    return vsetq_lane_f32(1.0f / vgetq_lane_f32(values, 3), r, 3);
#endif
}

// Each lane of `a` over that of `b`.
inline float32x4_t quotients(float32x4_t a, float32x4_t b)
{
#if defined(__aarch64__)
    return vdivq_f32(a, b);
#else
    float32x4_t r = vdupq_n_f32(vgetq_lane_f32(a, 0) / vgetq_lane_f32(b, 0));
    r = vsetq_lane_f32(vgetq_lane_f32(a, 1) / vgetq_lane_f32(b, 1), r, 1);
    r = vsetq_lane_f32(vgetq_lane_f32(a, 2) / vgetq_lane_f32(b, 2), r, 2);
    return vsetq_lane_f32(vgetq_lane_f32(a, 3) / vgetq_lane_f32(b, 3), r, 3);
#endif
}

/* chainBand of four floats: all ones in each lane that is in it; `zero` whether a zero is. */
inline uint32x4_t chainBandLanes(float32x4_t values, bool zero)
{
    const uint32x4_t magnitude = vandq_u32(vreinterpretq_u32_f32(values), vdupq_n_u32(0x7fffffff));
    const uint32x4_t within =
        vcltq_u32(vsubq_u32(magnitude, vdupq_n_u32(0x2b800000)), vdupq_n_u32(0x54000000 - 0x2b800000));
    return zero ? vorrq_u32(within, zeroLanes(magnitude)) : within;
}

/* trackVertexList of the first vertices, four at a time, and how many those were: trackVertexOne's floats, the same
 * operations in the same order.  A vertex behind the view is mirrored, all three of its numbers with their signs
 * turned, and is then as the others are; its code and colour go to the second view's places.  One division serves
 * where the code has two of the same: 1/z is 1 for a z under 1, and else what the shade multiplies by.  Four one of
 * which is out of the band, or whose light a float's sum with 1.5 * 2^23 does not round, go one by one. */
u32 trackVerticesByFours(App* app, const TrackView& view, u32 count, u32 in, u32 out, u32 record)
{
    if (!view.inBand || !chainBand(view.nearest)
        || overlapping(&app->getMemory<float>(in), std::uintptr_t(count) * 0xc, &app->getMemory<float>(out),
                       std::uintptr_t(count) * 0x1c)
        || overlapping(&app->getMemory<float>(record), std::uintptr_t(count) * 0x20, &app->getMemory<float>(out),
                       std::uintptr_t(count) * 0x1c))
        return 0;
    const float* const m = view.m;
    const float* const t = view.t;
    const float32x4_t one = vdupq_n_f32(1.0f), half = vdupq_n_f32(0.5f);
    const float32x4_t nearest = vdupq_n_f32(view.nearest), farthest = vdupq_n_f32(view.farthest);
    const float32x4_t fogStart = vdupq_n_f32(app->getMemory<float>(nfs::u32(0x552e04)));
    const float32x4_t fogSlope = vdupq_n_f32(app->getMemory<float>(nfs::u32(0x552e10)));
    const uint32x4_t mirrored = vdupq_n_u32(view.backColour != 0 ? ~0u : 0);
    const bool check = exactCheck();
    u32 done = 0;
    for (; done + 4 <= count; done += 4, in += 4 * 0xc, out += 4 * 0x1c, record += 4 * 0x20)
    {
        const float32x4x3_t v = vld3q_f32(&app->getMemory<float>(in));
        float32x4_t wide = vld1q_dup_f32(&app->getMemory<float>(record + 0xc));
        wide = vld1q_lane_f32(&app->getMemory<float>(record + 0x2c), wide, 1);
        wide = vld1q_lane_f32(&app->getMemory<float>(record + 0x4c), wide, 2);
        wide = vld1q_lane_f32(&app->getMemory<float>(record + 0x6c), wide, 3);
        uint32x4_t fits = vandq_u32(vandq_u32(chainBandLanes(v.val[0], true), chainBandLanes(v.val[1], true)),
                                    vandq_u32(chainBandLanes(v.val[2], true), chainBandLanes(wide, true)));

        const auto turned = [&](int axis) {
            const float32x4_t sum = vaddq_f32(vmulq_n_f32(v.val[0], m[axis]), vmulq_n_f32(v.val[1], m[3 + axis]));
            return vaddq_f32(vaddq_f32(sum, vmulq_n_f32(v.val[2], m[6 + axis])), vdupq_n_f32(t[axis]));
        };
        float32x4_t x = turned(0), y = turned(1);
        uint32x4_t zBits = vreinterpretq_u32_f32(turned(2));
        zBits = vbslq_u32(zeroLanes(vshlq_n_u32(zBits, 1)), vdupq_n_u32(0x37800080), zBits);
        const uint32x4_t front = vcgtq_s32(vreinterpretq_s32_u32(zBits), vdupq_n_s32(0));
        const float32x4_t z = vabsq_f32(vreinterpretq_f32_u32(zBits));
        const float32x4_t shadeInverse = reciprocals(z);
        const float32x4_t inverse =
            vbslq_f32(vcgeq_s32(vreinterpretq_s32_u32(zBits), vdupq_n_s32(0x3f800000)), shadeInverse, one);
        const float32x4_t acrossOver = vmulq_f32(vaddq_f32(vmulq_f32(x, inverse), one), half);
        const float32x4_t downOver = vmulq_f32(vaddq_f32(vmulq_f32(y, inverse), one), half);
        const float32x4_t over = quotients(wide, inverse);

        // clipCode, of the vertex or its mirror's; z is above 0 now.
        const uint32x4_t sign = vbicq_u32(vdupq_n_u32(0x80000000), front);
        x = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(x), sign));
        y = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(y), sign));
        const auto bit = [](uint32x4_t lanes, u32 value) { return vandq_u32(lanes, vdupq_n_u32(value)); };
        const float32x4_t minusZ = vnegq_f32(z);
        const uint32x4_t code = vorrq_u32(
            vorrq_u32(vbicq_u32(vdupq_n_u32(0x10), vcgeq_f32(z, nearest)), bit(vcgtq_f32(z, farthest), 0x20)),
            vorrq_u32(vorrq_u32(bit(vcgtq_f32(y, z), 8), bit(vcgtq_f32(minusZ, y), 4)),
                      vorrq_u32(bit(vcgtq_f32(x, z), 2), bit(vcgtq_f32(minusZ, x), 1))));

        // shadeVertex, of those nearer than the far plane.
        const uint32x4_t shaded = vmvnq_u32(vcgeq_f32(z, farthest));
        const float32x4_t offX = vminq_f32(vmulq_f32(vabsq_f32(x), shadeInverse), one);
        const float32x4_t offY = vminq_f32(vmulq_f32(shadeInverse, vabsq_f32(y)), one);
        const float32x4_t fog = vbslq_f32(vcgtq_f32(z, fogStart),
                                          vsubq_f32(one, vmulq_f32(vsubq_f32(z, fogStart), fogSlope)), one);
        const float32x4_t light = vmulq_n_f32(
            vmulq_f32(vsubq_f32(one, vmulq_f32(vaddq_f32(offX, offY), half)), fog), 65536.0f);
        fits = vandq_u32(fits, vornq_u32(vcltq_f32(vabsq_f32(light), vdupq_n_f32(0x1p22f)), shaded));
        if (!allLanes(fits))
        {
            for (u32 k = 0; k < 4; ++k)
                trackVertexOne(app, view, in + k * 0xc, out + k * 0x1c, record + k * 0x20);
            continue;
        }
        // To nearest and even, as fistp does.
        const int32x4_t rounded = vsubq_s32(vreinterpretq_s32_f32(vaddq_f32(light, vdupq_n_f32(12582912.0f))),
                                            vdupq_n_s32(0x4b400000));
        const uint32x4_t level = bit(vshrq_n_u32(vreinterpretq_u32_s32(vminq_s32(rounded, vdupq_n_s32(0xffff))), 8), 0xff);
        const uint32x4_t colour = vbslq_u32(front, vdupq_n_u32(view.frontColour), vdupq_n_u32(view.backColour));
        const uint32x4_t redBlue = vmulq_u32(bit(colour, 0xff00ff), level);
        const uint32x4_t alphaGreen = vmulq_u32(bit(vshrq_n_u32(colour, 8), 0xff00ff), level);
        const uint32x4_t lit = vandq_u32(vorrq_u32(bit(alphaGreen, 0xff00ff00), bit(vshrq_n_u32(redBlue, 8), 0xff00ff)),
                                         shaded);

        // The records out: +0, the two codes, the vertex's record, +0xc; +0x10 and the two colours.
        const uint32x4_t codes = vbslq_u32(
            front, vorrq_u32(code, vdupq_n_u32(0x100000)),
            vbslq_u32(mirrored, vorrq_u32(vshlq_n_u32(code, 16), vdupq_n_u32(0x10)), vdupq_n_u32(0x100010)));
        const uint32x4_t frontLit = vandq_u32(lit, front), backLit = vandq_u32(vbicq_u32(lit, front), mirrored);
        const u32 steps[4] = { 0, 0x20, 0x40, 0x60 };
        const uint32x4x2_t head = vzipq_u32(vreinterpretq_u32_f32(over), codes);
        const uint32x4x2_t middle = vzipq_u32(vaddq_u32(vdupq_n_u32(record), vld1q_u32(steps)),
                                              vreinterpretq_u32_f32(acrossOver));
        const uint32x4x2_t tail = vzipq_u32(vreinterpretq_u32_f32(downOver), frontLit);
        const auto put = [&](u32 k, uint32x2_t first, uint32x2_t second, uint32x2_t third) {
            u32* const to = &app->getMemory<u32>(out + k * 0x1c);
            vst1q_u32(to, vcombine_u32(first, second));
            vst1_u32(to + 4, third);
        };
        put(0, vget_low_u32(head.val[0]), vget_low_u32(middle.val[0]), vget_low_u32(tail.val[0]));
        put(1, vget_high_u32(head.val[0]), vget_high_u32(middle.val[0]), vget_high_u32(tail.val[0]));
        put(2, vget_low_u32(head.val[1]), vget_low_u32(middle.val[1]), vget_low_u32(tail.val[1]));
        put(3, vget_high_u32(head.val[1]), vget_high_u32(middle.val[1]), vget_high_u32(tail.val[1]));
        vst1q_lane_u32(&app->getMemory<u32>(out + 0x18), backLit, 0);
        vst1q_lane_u32(&app->getMemory<u32>(out + 0x34), backLit, 1);
        vst1q_lane_u32(&app->getMemory<u32>(out + 0x50), backLit, 2);
        vst1q_lane_u32(&app->getMemory<u32>(out + 0x6c), backLit, 3);
        for (u32 k = 0; k < 4 && check; ++k)
        {
            u32 quick[7];
            std::memcpy(quick, &app->getMemory<u32>(out + k * 0x1c), sizeof quick);
            trackVertexOne(app, view, in + k * 0xc, out + k * 0x1c, record + k * 0x20);
            exactCount("track", std::memcmp(quick, &app->getMemory<u32>(out + k * 0x1c), sizeof quick) == 0);
        }
    }
    return done;
}

/* The numbers rotateVectorList turns four at a time: inBand on arm64.  Of those the sum of two products may
 * come out a denormal; of chainBand's, 2^-40 and up, products are 2^-80 and up and whole multiples of 2^-103,
 * and so are their sums: zero or a normal float.  All ones in each lane that is in the band. */
inline uint32x4_t turnBandLanes(float32x4_t values)
{
#if defined(__aarch64__)
    const uint32x4_t magnitude = vandq_u32(vreinterpretq_u32_f32(values), vdupq_n_u32(0x7fffffff));
    const uint32x4_t within =
        vcltq_u32(vsubq_u32(magnitude, vdupq_n_u32(0x21800000)), vdupq_n_u32(0x5e000000 - 0x21800000));
    return vorrq_u32(within, zeroLanes(magnitude));
#else
    return chainBandLanes(values, true);
#endif
}

// Three floats, the third twice.
inline float32x4_t loadThree(const float* values)
{
    return vcombine_f32(vld1_f32(values), vld1_dup_f32(values + 2));
}

inline void storeThree(float* to, float32x4_t values)
{
    const float third = vgetq_lane_f32(values, 2);
    vst1_f32(to, vget_low_f32(values));
    to[2] = third;
}

/* A 3x3 matrix whose rows turn one vector at a time: rotateVector's FloatMath, the same products and sums in the
 * same order, good where `bands`, its nine numbers' turnBandLanes, and the vector's are all ones -- asked for after
 * the work, which the small cores do side by side. */
struct Rows
{
    float32x4_t first, second, third;
    uint32x4_t bands;

    explicit Rows(const float* m)
        : first(vld1q_f32(m)), second(vld1q_f32(m + 3)), third(loadThree(m + 6)),
          bands(vandq_u32(vandq_u32(turnBandLanes(first), turnBandLanes(second)), turnBandLanes(third)))
    {
    }

    float32x4_t turned(float32x4_t v) const
    {
        const float32x2_t xy = vget_low_f32(v);
        return vaddq_f32(vaddq_f32(vmulq_lane_f32(first, xy, 0), vmulq_lane_f32(second, xy, 1)),
                         vmulq_lane_f32(third, vget_high_f32(v), 0));
    }
};
#endif

/* turnAndMove for the drawing's points one by one: as floats where the matrix, the move and the point are in
 * chainBand -- products of two, 2^-80 or more, whose sums are multiples of 2^-103: the x87's bits, as in
 * objectMoveFits -- the emulated FPU's way otherwise. */
struct PointTurn
{
    const float* m;
    const float* t;
#if defined(__ARM_NEON)
    Rows rows;
    float32x4_t move;

    PointTurn(const float* matrix, const float* move) : m(matrix), t(move), rows(matrix), move(loadThree(move))
    {
        rows.bands = vandq_u32(rows.bands, turnBandLanes(this->move));
    }

    // The point at `v` to `p` where it all fits; false, nothing written, where it does not.
    bool quick(const float* v, float* p) const
    {
        const float32x4_t point = loadThree(v);
        const uint32x4_t bands = vandq_u32(rows.bands, turnBandLanes(point));
        const float32x4_t moved = vaddq_f32(rows.turned(point), move);
        if (!allLanes(bands)) [[unlikely]]
            return false;
        storeThree(p, moved);
        return true;
    }

    void operator()(const float* v, float* p) const
    {
        if (!quick(v, p)) [[unlikely]]
            turnAndMove(SingleMath(), v, m, t, p);
    }
#else
    bool fits;

    PointTurn(const float* matrix, const float* move)
        : m(matrix), t(move), fits(allChainBand(matrix, 9) && allChainBand(move, 3))
    {
    }

    void operator()(const float* v, float* p) const
    {
        if (fits && allChainBand(v, 3)) [[likely]]
            turnAndMove(FloatMath(), v, m, t, p);
        else
            turnAndMove(SingleMath(), v, m, t, p);
    }
#endif
};

/* Each vector as floats when it and the matrix are inBand (sums of products of two: the x87's bits),
 * the emulated FPU's way otherwise; decided before it is written, so vectors turn in place as floats
 * too.  The matrix is in band or not once for all -- unless the vectors written run over it, when every
 * vector goes the FPU's way and reads it again. */
void rotateVectorList(i32 count, const float* in, const float* m, float* out)
{
    const bool apart = !overlapping(out, count > 0 ? std::uintptr_t(count) * 0xc : 0, m, 36);
#if defined(__ARM_NEON)
    const Rows rows(m);
    /* Four vectors at a time where the four and the matrix are in band (turnBandLanes): rotateVector's FloatMath, the
     * same products and sums in the same order, each a float's to nearest (vmulq, vaddq; no fused
     * multiply-add).  Only where the vectors are turned in place or into a list apart from theirs, so
     * that reading four before writing four is what one by one does. */
    if (count >= 4 && apart && allLanes(rows.bands)
        && (in == out || !overlapping(in, std::uintptr_t(count) * 0xc, out, std::uintptr_t(count) * 0xc)))
    {
        const float32x4_t m0 = vdupq_n_f32(m[0]), m1 = vdupq_n_f32(m[1]), m2 = vdupq_n_f32(m[2]),
                          m3 = vdupq_n_f32(m[3]), m4 = vdupq_n_f32(m[4]), m5 = vdupq_n_f32(m[5]),
                          m6 = vdupq_n_f32(m[6]), m7 = vdupq_n_f32(m[7]), m8 = vdupq_n_f32(m[8]);
        const bool check = exactCheck();
        for (; count >= 4; count -= 4, in += 12, out += 12)
        {
            const float32x4x3_t v = vld3q_f32(in);
            const uint32x4_t bands = vandq_u32(vandq_u32(turnBandLanes(v.val[0]), turnBandLanes(v.val[1])),
                                               turnBandLanes(v.val[2]));
            float32x4x3_t r;
            r.val[0] = vaddq_f32(vaddq_f32(vmulq_f32(v.val[0], m0), vmulq_f32(v.val[1], m3)), vmulq_f32(v.val[2], m6));
            r.val[1] = vaddq_f32(vaddq_f32(vmulq_f32(v.val[0], m1), vmulq_f32(v.val[1], m4)), vmulq_f32(v.val[2], m7));
            r.val[2] = vaddq_f32(vaddq_f32(vmulq_f32(v.val[0], m2), vmulq_f32(v.val[1], m5)), vmulq_f32(v.val[2], m8));
            if (!allLanes(bands)) [[unlikely]]
            {
                for (int k = 0; k < 4; ++k)  // one by one, as below
                {
                    const float v0 = in[3 * k], v1 = in[3 * k + 1], v2 = in[3 * k + 2];
                    if (inBand(v0) && inBand(v1) && inBand(v2))
                        rotateVector(FloatMath(), v0, v1, v2, m, out + 3 * k);
                    else
                        rotateVector(SingleMath(), v0, v1, v2, m, out + 3 * k);
                }
                continue;
            }
            if (check)
                for (int k = 0; k < 4; ++k)
                {
                    float plain[3];
                    rotateVector(FloatMath(), v.val[0][k], v.val[1][k], v.val[2][k], m, plain);
                    exactCount("turn", plain[0] == r.val[0][k] && plain[1] == r.val[1][k] && plain[2] == r.val[2][k]
                                           && std::signbit(plain[0]) == std::signbit(r.val[0][k])
                                           && std::signbit(plain[1]) == std::signbit(r.val[1][k])
                                           && std::signbit(plain[2]) == std::signbit(r.val[2][k]));
                }
            vst3q_f32(out, r);
        }
    }
    for (; apart && count > 0; --count, in += 3, out += 3)
    {
        const float32x4_t v = loadThree(in);
        const uint32x4_t bands = vandq_u32(rows.bands, turnBandLanes(v));
        const float32x4_t r = rows.turned(v);
        if (!allLanes(bands)) [[unlikely]]
            break;
        storeThree(out, r);
    }
    if (count <= 0) [[likely]]
        return;
#endif
    const bool matrixInBand = apart && allInBand(m, 9);
    for (i32 k = 0; k < count; ++k, in += 3, out += 3)
    {
        const float v0 = in[0], v1 = in[1], v2 = in[2];
        if (matrixInBand && inBand(v0) && inBand(v1) && inBand(v2))
        {
            rotateVector(FloatMath(), v0, v1, v2, m, out);
        }
        else
        {
            rotateVector(SingleMath(), v0, v1, v2, m, out);
        }
    }
}

/* 0x49db70: sphere-map texture coordinates of a car's vertices.
 *   count; the normals; where they go, turned; the
 *   vertices, 0x20 bytes each; [esp+4]  the matrix
 * The normals are turned first (0x4e03b0); then for each, with |z| and
 *   s = 1 / sqrt((1 + |z|) * [0x53c6a8]) * [0x53c6b0], a double,
 *   u = x * s + [0x53c6b8] at +0x18 and v = s * y + [0x53c6b8] at +0x1c. */
template <typename Math>
void envMapVertex(nfs::App* app, const Math& math, float scaleValue, double wide, float centreValue, nfs::u32 in,
                  nfs::u32 out)
{
    typedef typename Math::Value V;
    const V scale = scaleValue;
    const V centre = centreValue;
    const float z = app->getMemory<float>(in + 8);
    // |z| through a frame slot, a float
    V absZ = z;
    if (0.0f > z)
        absZ = -z;
    const V root = math.sqrt(math.mul(math.add(V(1), absZ), scale));
    // fmul qword: the one operand that is no float, rounded by the FPU
    const V s = V(SingleMath().mul(double(math.div(V(1), root)), wide));
    const V x = app->getMemory<float>(in);
    app->getMemory<float>(out + 0x18) = float(math.add(math.mul(x, s), centre));
    const V y = app->getMemory<float>(in + 4);
    app->getMemory<float>(out + 0x1c) = float(math.add(math.mul(s, y), centre));
}

/* Each vertex as floats when its normal's x, y and z and the constants are in chainBand (the double
 * [0x53c6b0] in it or zero): 1 + |z| times the scale is 2^-40 .. 2^82, its root's reciprocal times
 * the double is a float's 2^-81 .. 2^61 (s, held as a float), x and y times s and plus the centre stay
 * within 2^-121 .. 2^103 -- the x87's bits.  The emulated FPU's way otherwise. */
void envMapLoop(nfs::App* app, nfs::u32 count, nfs::u32 in, nfs::u32 out)
{
    const float scale = app->getMemory<float>(nfs::u32(0x53c6a8));
    const double wide = app->getMemory<double>(nfs::u32(0x53c6b0));
    const float centre = app->getMemory<float>(nfs::u32(0x53c6b8));
    const bool constantsInBand = chainBand(scale) && chainBand(centre)
                                 && (wide == 0.0 || (std::fabs(wide) >= 0x1p-40 && std::fabs(wide) < 0x1p41));
#if defined(__ARM_NEON)
    /* Four at a time where the four and the constants are in band: envMapVertex's FloatMath, the same
     * operations in the same order.  The one product with a double, [0x53c6b0], is on arm64 worked out in
     * doubles and rounded to a float, as fp::mul does it but where the double lies exactly half way between two
     * floats (fp:: then asks which side the exact product is on): four with one of those go one by one.  On 32
     * bits, whose NEON has no doubles, it and the root under it are done as envMapVertex does them. */
    if (constantsInBand)
    {
        const float32x4_t one = vdupq_n_f32(1.0f), scales = vdupq_n_f32(scale), centres = vdupq_n_f32(centre);
#if defined(__aarch64__)
        const float64x2_t wides = vdupq_n_f64(wide);
        const uint64x2_t dropped = vdupq_n_u64(nfs::FloatEnv::kSingleDropped);
        const uint64x2_t half = vdupq_n_u64(nfs::FloatEnv::kSingleHalf);
#endif
        const bool check = exactCheck();
        for (; count >= 4; count -= 4, in += 4 * 0xc, out += 4 * 0x20)
        {
            const float32x4x3_t v = vld3q_f32(&app->getMemory<float>(in));
            const uint32x4_t fits = vandq_u32(vandq_u32(chainBandLanes(v.val[0], true), chainBandLanes(v.val[1], true)),
                                              chainBandLanes(v.val[2], true));
            const float32x4_t squared = vmulq_f32(vaddq_f32(one, vabsq_f32(v.val[2])), scales);
#if defined(__aarch64__)
            const float32x4_t inverse = reciprocals(vsqrtq_f32(squared));
            const float64x2_t low = vmulq_f64(vcvt_f64_f32(vget_low_f32(inverse)), wides);
            const float64x2_t high = vmulq_f64(vcvt_high_f64_f32(inverse), wides);
            const uint64x2_t halfWay =
                vorrq_u64(vceqq_u64(vandq_u64(vreinterpretq_u64_f64(low), dropped), half),
                          vceqq_u64(vandq_u64(vreinterpretq_u64_f64(high), dropped), half));
            const bool whole = allLanes(fits) && (vgetq_lane_u64(halfWay, 0) | vgetq_lane_u64(halfWay, 1)) == 0;
#else
            const bool whole = allLanes(fits);
#endif
            if (whole)
            {
#if defined(__aarch64__)
                const float32x4_t s = vcvt_high_f32_f64(vcvt_f32_f64(low), high);
#else
                float products[4];
                vst1q_f32(products, squared);
                for (float& product : products)
                    product = float(SingleMath().mul(double(1.0f / std::sqrt(product)), wide));
                const float32x4_t s = vld1q_f32(products);
#endif
                const float32x4_t us = vaddq_f32(vmulq_f32(v.val[0], s), centres);
                const float32x4_t vs = vaddq_f32(vmulq_f32(s, v.val[1]), centres);
                const float32x4x2_t uv = vzipq_f32(us, vs);
                vst1_f32(&app->getMemory<float>(out + 0x18), vget_low_f32(uv.val[0]));
                vst1_f32(&app->getMemory<float>(out + 0x38), vget_high_f32(uv.val[0]));
                vst1_f32(&app->getMemory<float>(out + 0x58), vget_low_f32(uv.val[1]));
                vst1_f32(&app->getMemory<float>(out + 0x78), vget_high_f32(uv.val[1]));
                if (!check)
                    continue;
            }
            for (nfs::u32 k = 0; k < 4; ++k)
            {
                nfs::u32* const uv = &app->getMemory<nfs::u32>(out + k * 0x20 + 0x18);
                const nfs::u32 quick[2] = { uv[0], uv[1] };
                const float* normal = &app->getMemory<float>(in + k * 0xc);
                if (chainBand(normal[0]) && chainBand(normal[1]) && chainBand(normal[2]))
                    envMapVertex(app, FloatMath(), scale, wide, centre, in + k * 0xc, out + k * 0x20);
                else
                    envMapVertex(app, SingleMath(), scale, wide, centre, in + k * 0xc, out + k * 0x20);
                if (whole)
                    exactCount("chrome", quick[0] == uv[0] && quick[1] == uv[1]);
            }
        }
    }
#endif
    for (nfs::u32 left = count; left != 0; --left, in += 0xc, out += 0x20)
    {
        const float* normal = &app->getMemory<float>(in);
        if (constantsInBand && chainBand(normal[0]) && chainBand(normal[1]) && chainBand(normal[2]))
        {
            envMapVertex(app, FloatMath(), scale, wide, centre, in, out);
        }
        else
        {
            envMapVertex(app, SingleMath(), scale, wide, centre, in, out);
        }
    }
}

/* A model part's dots and colours: what shadeNormalsOf does of `count` vertices in a row, the sun's
 * direction, colours and slopes read once -- nothing written here lies over them. */
struct SunLight
{
    nfs::u32 base[3], slope[3], cap[3];  // red, green, blue
    nfs::u32 alpha;
    double factor;                       // [0x53c6a0], 65536

    explicit SunLight(App* app)
    {
        for (nfs::u32 c = 0; c < 3; ++c)
        {
            base[c] = app->getMemory<nfs::u32>(0x55e6b8 + 4 * c);
            cap[c] = app->getMemory<nfs::u32>(0x55e6c4 + 4 * c);
            slope[c] = app->getMemory<nfs::u32>(0x55e6d0 + 4 * c);
        }
        alpha = app->getMemory<nfs::u32>(0x55e6e4);
        factor = app->getMemory<double>(nfs::u32(0x53c6a0));
    }

    /* The colour of a vertex whose normal's dot with the light is `d`: facing it, or not a number,
     *   n = round(d * factor);  each of r, g and b  base + (n * slope >> 16), capped;
     * the base colour alone facing away. */
    nfs::u32 colourOf(double d) const
    {
        if (!(0.0 < d || d != d))
            return (base[1] << 8) | alpha | (base[0] << 16) | base[2];
        nfs::u32 n;
        if (factor == 65536.0 && d < 32.0)
        {
            /* A float times 65536 is exact, and under 2^21 here; 1.5 * 2^23 added to it leaves no place for
             * a fraction, so the sum's own rounding is fistp's, to nearest and even. */
            n = asBits(float(d) * 65536.0f + 12582912.0f) - 0x4b400000;
        }
        else
        {
            // fmul qword, fistp: the FPU's rounding, then the control word's
            n = nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(SingleMath().mul(d, factor))));
        }
        nfs::u32 lit[3];
        for (int c = 0; c < 3; ++c)
            lit[c] = std::min(base[c] + ((n * slope[c]) >> 16), cap[c]);
        return (lit[0] << 16) | alpha | (lit[1] << 8) | lit[2];
    }
};

void shadeVertexList(App* app, const SunLight& sun, nfs::u32 count, nfs::u32 dots, nfs::u32 out)
{
#if defined(__ARM_NEON)
    /* Four at a time where each of the four dots is under 2^13 (so not a NaN): colourOf's integers side by
     * side; the product by 65536 is exact and under 2^29, vcvtnq rounds to nearest and even as fistp does, and
     * one not above 0 takes the base colour.  On 32 bits, which has no vcvtnq, under 32 and rounded as
     * colourOf does it.  Above 0 is asked of the bits: a denormal is, and its n is 0. */
    if (sun.factor == 65536.0)
    {
#if defined(__aarch64__)
        const float32x4_t limit = vdupq_n_f32(8192.0f);
#else
        const float32x4_t limit = vdupq_n_f32(32.0f);
#endif
        const uint32x4_t alpha = vdupq_n_u32(sun.alpha);
        const bool check = exactCheck();
        for (; count >= 4; count -= 4, dots += 4 * 4, out += 4 * 0x20)
        {
            const float32x4_t d = vld1q_f32(&app->getMemory<float>(dots));
            if (!allLanes(vcltq_f32(d, limit)))
            {
                for (nfs::u32 k = 0; k < 4; ++k)
                    app->getMemory<nfs::u32>(out + k * 0x20 + 0x10) = sun.colourOf(app->getMemory<float>(dots + k * 4));
                continue;
            }
            const uint32x4_t facing = vcgtq_s32(vreinterpretq_s32_f32(d), vdupq_n_s32(0));
            const float32x4_t raised = vmulq_n_f32(d, 65536.0f);
#if defined(__aarch64__)
            const uint32x4_t n = vcvtnq_u32_f32(raised);
#else
            const uint32x4_t n = vsubq_u32(vreinterpretq_u32_f32(vaddq_f32(raised, vdupq_n_f32(12582912.0f))),
                                           vdupq_n_u32(0x4b400000));
#endif
            auto channel = [&](int c) {
                const uint32x4_t base = vdupq_n_u32(sun.base[c]);
                const uint32x4_t lit = vminq_u32(vaddq_u32(base, vshrq_n_u32(vmulq_n_u32(n, sun.slope[c]), 16)),
                                                 vdupq_n_u32(sun.cap[c]));
                return vbslq_u32(facing, lit, base);
            };
            const uint32x4_t colour = vorrq_u32(vorrq_u32(vshlq_n_u32(channel(0), 16), alpha),
                                                vorrq_u32(vshlq_n_u32(channel(1), 8), channel(2)));
            nfs::u32 colours[4];
            vst1q_u32(colours, colour);
            for (nfs::u32 k = 0; k < 4; ++k)
            {
                if (check)
                    exactCount("shade", sun.colourOf(app->getMemory<float>(dots + k * 4)) == colours[k]);
                app->getMemory<nfs::u32>(out + k * 0x20 + 0x10) = colours[k];
            }
        }
    }
#endif
    for (; count != 0; --count, dots += 4, out += 0x20)
        app->getMemory<nfs::u32>(out + 0x10) = sun.colourOf(app->getMemory<float>(dots));
}

#if defined(__ARM_NEON)
// The lists shadeNormalsOf goes over: the normals, them turned, their dots with the light and the vertices.
struct ShadeLists
{
    const float* normals;
    float *turned, *dots;
    nfs::u8* vertices;

    ShadeLists from(u32 first) const
    {
        return { normals + 3 * first, turned + 3 * first, dots + first, vertices + 0x20 * std::size_t(first) };
    }
};

// The least a float may be, but for a zero, in normalsShadedByFours: inBand's on arm64, else chainBand's
// (turnBandLanes).
#if defined(__aarch64__)
constexpr u32 kShadeLeast = 0x21800000;
#else
constexpr u32 kShadeLeast = 0x2b800000;
#endif

/* Whether normalsShadedByFours can do these: nothing written over what is read or written elsewhere, the matrix and the
 * light in its band, no colour of a channel past a byte or past its cap from the start. */
bool shadesByFours(const SunLight& sun, const ShadeLists& lists, u32 count, const float* matrix, const float* light)
{
    if (nfs::ExtendedMode::s_on || sun.factor != 65536.0)
        return false;
    const std::uintptr_t n = count;
    const struct { const void* at; std::uintptr_t bytes; } ranges[] = {
        { lists.turned, n * 12 }, { lists.dots, n * 4 }, { lists.vertices, n * 0x20 },
        { lists.normals, n * 12 }, { matrix, 36 }, { light, 12 } };
    for (u32 written = 0; written < 3; ++written)
        for (u32 other = written + 1; other < 6; ++other)
            if (overlapping(ranges[written].at, ranges[written].bytes, ranges[other].at, ranges[other].bytes))
                return false;
    const auto fits = [](float value) {
        const u32 magnitude = asBits(value) & 0x7fffffff;
        return magnitude == 0 || (magnitude >= kShadeLeast && magnitude <= 0x44800000);  // 2^10
    };
    for (int c = 0; c < 3; ++c)
        if (!fits(light[c]) || sun.base[c] > sun.cap[c] || sun.cap[c] > 0xff)
            return false;
    return std::all_of(matrix, matrix + 9, fits);
}

/* shadeNormalsOf's three steps in one for the first fours of `count` vertices, up to one that does not fit: how many
 * vertices.  The normals turned as rotateVectorList does it, dotted with the light as dotProductList does and coloured
 * as shadeVertexList does, the same operations in the same order, and all that is written as they write it.  The bits
 * are theirs where a normal's three and its three turned are 0 or in the band, the normal's under 2^28: what is turned
 * is then under 2^40, and the dot in range if it is under shadeVertexList's limit, which is asked too.  A dot not
 * above 0 comes to an n of 0 here, and the base colour. */
[[gnu::noinline]] u32 normalsShadedByFours(const SunLight& sun, const ShadeLists& lists, u32 count, const float* matrix,
                                           const float* light)
{
    const float32x2_t m01 = vld1_f32(matrix), m23 = vld1_f32(matrix + 2), m45 = vld1_f32(matrix + 4),
                      m67 = vld1_f32(matrix + 6), m8 = vdup_n_f32(matrix[8]);
    const float32x2_t l01 = vld1_f32(light), l2 = vdup_n_f32(light[2]);
    const uint32x4_t red = vdupq_n_u32(sun.base[0]), green = vdupq_n_u32(sun.base[1]), blue = vdupq_n_u32(sun.base[2]);
    const uint32x4_t redCap = vdupq_n_u32(sun.cap[0]), greenCap = vdupq_n_u32(sun.cap[1]), blueCap = vdupq_n_u32(sun.cap[2]);
    const uint32x4_t alpha = vdupq_n_u32(sun.alpha);
    const uint32x2_t slopes = vld1_u32(sun.slope), slopeBlue = vdup_n_u32(sun.slope[2]);
    const float* normals = lists.normals;
    float *turned = lists.turned, *dots = lists.dots;
    nfs::u8* to = lists.vertices;
    u32 done = 0;
    for (; done + 4 <= count; done += 4, normals += 12, turned += 12, dots += 4, to += 0x80)
    {
        const auto magnitude = [](float32x4_t values) { return vreinterpretq_u32_f32(vabsq_f32(values)); };
        const auto lessOne = [&](float32x4_t values) { return vsubq_u32(magnitude(values), vdupq_n_u32(1)); };
        const float32x4x3_t v = vld3q_f32(normals);
        float32x4x3_t r;
        r.val[0] = vaddq_f32(vmulq_lane_f32(v.val[0], m01, 0), vmulq_lane_f32(v.val[1], m23, 1));
        r.val[1] = vaddq_f32(vmulq_lane_f32(v.val[0], m01, 1), vmulq_lane_f32(v.val[1], m45, 0));
        r.val[2] = vaddq_f32(vmulq_lane_f32(v.val[0], m23, 0), vmulq_lane_f32(v.val[1], m45, 1));
        const uint32x4_t most = vmaxq_u32(vmaxq_u32(magnitude(v.val[0]), magnitude(v.val[1])), magnitude(v.val[2]));
        uint32x4_t least = vminq_u32(vminq_u32(lessOne(v.val[0]), lessOne(v.val[1])), lessOne(v.val[2]));
        r.val[0] = vaddq_f32(r.val[0], vmulq_lane_f32(v.val[2], m67, 0));
        r.val[1] = vaddq_f32(r.val[1], vmulq_lane_f32(v.val[2], m67, 1));
        r.val[2] = vaddq_f32(r.val[2], vmulq_lane_f32(v.val[2], m8, 0));
        const float32x4_t d = vaddq_f32(vaddq_f32(vmulq_lane_f32(r.val[0], l01, 0), vmulq_lane_f32(r.val[1], l01, 1)),
                                        vmulq_lane_f32(r.val[2], l2, 0));
        least = vminq_u32(least, vminq_u32(vminq_u32(lessOne(r.val[0]), lessOne(r.val[1])), lessOne(r.val[2])));
        const float32x4_t raised = vmulq_n_f32(d, 65536.0f);
#if defined(__aarch64__)
        const float32x4_t limit = vdupq_n_f32(8192.0f);
        const uint32x4_t n = vcvtnq_u32_f32(raised);
#else
        const float32x4_t limit = vdupq_n_f32(32.0f);
        const uint32x4_t n = vandq_u32(vsubq_u32(vreinterpretq_u32_f32(vaddq_f32(raised, vdupq_n_f32(12582912.0f))),
                                                 vdupq_n_u32(0x4b400000)),
                                       vcgtq_f32(d, vdupq_n_f32(0.0f)));
#endif
        const uint32x4_t fits = vandq_u32(vandq_u32(vcltq_u32(most, vdupq_n_u32(0x4d800000)), vcltq_f32(d, limit)),
                                          vcgeq_u32(least, vdupq_n_u32(kShadeLeast - 1)));
        const uint32x4_t litRed = vminq_u32(vsraq_n_u32(red, vmulq_lane_u32(n, slopes, 0), 16), redCap);
        const uint32x4_t litGreen = vminq_u32(vsraq_n_u32(green, vmulq_lane_u32(n, slopes, 1), 16), greenCap);
        const uint32x4_t litBlue = vminq_u32(vsraq_n_u32(blue, vmulq_lane_u32(n, slopeBlue, 0), 16), blueCap);
        const uint64x2_t colours = vreinterpretq_u64_u32(
            vorrq_u32(vsliq_n_u32(vsliq_n_u32(litBlue, litGreen, 8), litRed, 16), alpha));
        if (!allLanes(fits))
            break;
        vst3q_f32(turned, r);
        vst1q_f32(dots, d);
        const nfs::u64 two = vgetq_lane_u64(colours, 0), others = vgetq_lane_u64(colours, 1);
        const u32 each[4] = { u32(two), u32(two >> 32), u32(others), u32(others >> 32) };
        for (u32 k = 0; k < 4; ++k)
            std::memcpy(to + 0x20 * k + 0x10, &each[k], sizeof each[k]);
    }
    return done;
}

// What the quick way made of a run against what shadeNormalsOf's three steps one by one make of it.
template <typename Shade>
void shadeChecked(App* app, u32 vertices, u32 first, u32 run, const Shade& shade)
{
    for (u32 k = first; k < first + run; ++k)
    {
        const u32 quick = app->getMemory<u32>(vertices + 0x20 * k + 0x10);
        shade(k, 1);
        exactCount("shaded", app->getMemory<u32>(vertices + 0x20 * k + 0x10) == quick);
    }
}
#endif

}  // namespace

/* 0x49db70's work: `count` normals at `normals` turned by `matrix` into `turned`, then the
 * coordinates of the vertices at `vertices` from them (envMapLoop), at the game's single precision to
 * nearest; of the vertices `faces` has, no others. */
void envMapCoordsOf(App* app, const PartFaces& faces, u32 count, u32 normals, u32 turned, u32 vertices,
                    const float* matrix)
{
    faces.eachRun(count, [&](u32 first, u32 run) {
        turnVectorsBy(app, i32(run), normals + first * 0xc, matrix, turned + first * 0xc);
        envMapLoop(app, run, turned + first * 0xc, vertices + first * 0x20);
    });
}

/* 0x49da30: a car's vertices lit by the sun.
 *   the car: records of 0x84 bytes at its start, this part's at +4
 *   count; the normals; where they go, turned
 *   [esp+4]  the vertices, 0x20 bytes each; [esp+8]  the matrix
 * The normals are turned (0x4e03b0) and dotted with the light at 0x55e6a0
 * into the part's record (0x4e0210).  A vertex facing the light gets
 *   n = round(d * [0x53c6a0]), a double;  each of r, g and b
 *   base + (n * slope >> 16), capped
 * at +0x10, the others the base colour alone. */
void shadeNormalsOf(App* app, const PartFaces& faces, u32 car, u32 count, u32 normals, u32 turned, u32 vertices,
                    const float* matrix)
{
    const nfs::u32 dots = app->getMemory<nfs::u32>(car) + app->getMemory<nfs::u32>(car + 4) * 0x84;
    const SunLight sun(app);
    const auto shade = [&](u32 first, u32 run) {
        turnVectorsBy(app, i32(run), normals + first * 0xc, matrix, turned + first * 0xc);
        dotProductsOf(app, i32(run), turned + first * 0xc, 0x55e6a0, dots + first * 4);
        shadeVertexList(app, sun, run, dots + first * 4, vertices + first * 0x20);
    };
#if defined(__ARM_NEON)
    const float* const light = vec::floats(app, 0x55e6a0);
    const ShadeLists lists = { vec::floats(app, normals), vec::floats(app, turned), vec::floats(app, dots),
                               &app->getMemory<nfs::u8>(vertices) };
    if (shadesByFours(sun, lists, count, matrix, light))
    {
        faces.eachRun(count, [&](u32 first, u32 run) {
            for (u32 done = 0; done < run;)
            {
                done += normalsShadedByFours(sun, lists.from(first + done), run - done, matrix, light);
                const u32 left = std::min<u32>(run - done, 4);  // four that do not fit, or the last few
                if (left != 0)
                    shade(first + done, left);
                done += left;
            }
            if (exactCheck())
                shadeChecked(app, vertices, first, run, shade);
        });
        return;
    }
#endif
    faces.eachRun(count, shade);
}

namespace
{

/* Whether a part's polygon, the record at `polygon`, is drawn: it faces the view -- the cross product of its
 * corners on the screen says so, flipped by [0x554e4c], or bit 0 of +7 makes it two-sided -- and its corners
 * are not all off one side of the screen. */
inline bool polygonShows(App* app, nfs::u32 polygon)
{
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    const nfs::u32 a = app->getMemory<nfs::u32>(polygon + 8);
    const nfs::u32 b = app->getMemory<nfs::u32>(polygon + 0xc);
    const nfs::u32 c = app->getMemory<nfs::u32>(polygon + 0x10);
    if (!(app->getMemory<nfs::u8>(polygon + 7) & 1))
    {
        const CrossProducts cross = crossProducts(floatAt(c + 4), floatAt(b + 4), floatAt(a), floatAt(b),
                                                  floatAt(a + 4), floatAt(b + 4), floatAt(c), floatAt(b));
        if ((app->getMemory<nfs::u32>(0x554e4c) ^ (cross.two > cross.one ? 1 : 0)) != 0)
            return false;
    }
    return (app->getMemory<nfs::u8>(a + 0x14) & app->getMemory<nfs::u8>(b + 0x14) & app->getMemory<nfs::u8>(c + 0x14)) == 0;
}

}  // namespace

/* The port's: which of a part's polygons are drawn, worked out before its vertices are lit rather than after,
 * so that shadeNormalsOf and envMapCoordsOf leave out those no drawn polygon stands on (about half a car
 * faces away).  Only the vertices' places on the screen and clip codes are read, which the lighting does not
 * write, so it is the answer cullPolygonsOf would have found.  What a vertex left out keeps -- its colour at
 * +0x10, its coordinates at +0x18 -- shows nowhere: cullPolygonsOf takes them from the drawn polygons'
 * vertices only, and the drawing writes a vertex's colour, and its coordinates for a texture, before it uses
 * them; without a texture the coordinates are not looked at.  A part too large for the marks is lit whole, as
 * the game does it. */
void PartFaces::find(App* app, u32 object, u32 part, u32 vertices, u32 count)
{
    const nfs::u32 polygons = app->getMemory<nfs::u32>(object + part * 4 + 0x6fc);
    known = polygons <= kPolygons && count <= kVertices;
    if (!known)
        return;
    clear(count);
    nfs::u32 polygon = app->getMemory<nfs::u32>(object + part * 4 + 0x5fc) * 0x84 + app->getMemory<nfs::u32>(object);
    for (nfs::u32 i = 0; i < polygons; ++i, polygon += 0x84)
    {
        shown[i] = polygonShows(app, polygon);
        if (!shown[i])
            continue;
        for (nfs::u32 corner = 8; corner <= 0x10; corner += 4)
        {
            const nfs::u32 index = (app->getMemory<nfs::u32>(polygon + corner) - vertices) >> 5;
            if (index < count)
                used[index] = 1;
        }
    }
}

/* 0x49dbf0: those of a part's polygons that face the view and are not off
 * the screen, into the draw list.
 *   the car or object: polygons of 0x84 bytes at its start, the part's first
 *   at +part*4+0x5fc, how many at +part*4+0x6fc;  the part
 *   nonzero to take the vertices' texture coordinates into the polygon
 * `faces` has which those are, or leaves polygonShows to say.  The draw list runs
 * from [0x7a3d0c] through each polygon's first dword to [0x7a3d08]. */
void cullPolygonsOf(App* app, const PartFaces& faces, u32 object, u32 part, u32 flag)
{
    auto reg32At = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto reg8At = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    const nfs::u32 slot = object + part * 4;
    const nfs::u32 count = reg32At(slot + 0x6fc);
    nfs::u32 polygon = reg32At(slot + 0x5fc) * 0x84 + reg32At(object);
    for (nfs::s32 i = 0; i < nfs::s32(count); ++i, polygon += 0x84)
    {
        const nfs::u32 record = polygon;
        if (faces.known ? faces.shown[i] : polygonShows(app, record))
        {
            if (reg32At(0x7a3d0c) == 0)
                reg32At(0x7a3d0c) = record;
            else
                reg32At(reg32At(0x7a3d08)) = record;
            reg8At(record + 7) |= 0x80;
            const nfs::u32 texture = reg8At(record + 6) & 0x3f;
            reg32At(0x7a3d08) = record;
            reg32At(record + 0x18) = reg32At(object + texture * 4 + 0x1e04);
            nfs::u32 colour;
            if (!(reg8At(record + 7) & 2))
            {
                reg32At(record + 0x40) = reg32At(reg32At(record + 8) + 0x10);
                reg32At(record + 0x44) = reg32At(reg32At(record + 0xc) + 0x10);
                colour = reg32At(reg32At(record + 0x10) + 0x10);
            }
            else
            {
                colour = reg32At(0x55e6e8);
                reg32At(record + 0x40) = colour;
                reg32At(record + 0x44) = colour;
            }
            reg32At(record + 0x48) = colour;
            if (flag == 0)
            {
                reg8At(record + 7) &= 0xbf;
            }
            else if (!(reg8At(record + 7) & 4))
            {
                reg8At(record + 7) |= 0x40;
                // fld / fstp dword: a float through the FPU and back
                auto copy = [&](nfs::u32 to, nfs::u32 vertex, nfs::u32 at) {
                    app->getMemory<float>(to) = float(double(app->getMemory<float>(reg32At(record + vertex) + at)));
                };
                copy(record + 0x54, 8, 0x18);
                copy(record + 0x58, 8, 0x1c);
                copy(record + 0x5c, 0xc, 0x18);
                copy(record + 0x60, 0xc, 0x1c);
                copy(record + 0x64, 0x10, 0x18);
                copy(record + 0x68, 0x10, 0x1c);
                reg32At(record + 0x50) = flag;
                const nfs::u32 shade = reg32At((reg8At(record + 7) & 8) ? 0x55e6e0 : 0x55e6dc);
                reg32At(record + 0x74) = shade;
                reg32At(record + 0x78) = shade;
                reg32At(record + 0x7c) = shade;
            }
        }
    }
}

namespace
{

/* The depth for Glide of a 1/w whose bits are `w` (taken as 0 when negative or
 * past 1), as the drawing works it out: 1 - w, times [0x560094] (`scale`),
 * plus [0x560098] (`offset`), each step through a float in memory.  `t` is
 * the first step's float, `depth` the last. */
struct DepthSteps
{
    float t;
    float depth;
};

template <typename Math>
inline DepthSteps depthSteps(const Math& M, nfs::u32 w, float scale, float offset)
{
    float t = 0.0f;
    if (!(w & 0x80000000) && nfs::s32(w) <= 0x3f800000)
        t = float(M.sub(1.0f, asFloat(w)));
    const float scaled = float(M.mul(scale, t));
    return { t, float(M.add(offset, scaled)) };
}

/* [0x560094] and [0x560098], the depth's scale and offset as the drawing reads them, and whether
 * depthSteps as floats is the x87's with them: when each is a zero or 2^-100 <= |x| < 2^126.  1 - w of
 * a w within 0..1 is a float's correct rounding either way; t is then 0 or 2^-24..1, so the scale
 * times it is a normal float under 2^126, and the offset added to that stays within a float. */
struct DepthScale
{
    float scale, offset;
    bool asFloats;

    static bool fits(float value)
    {
        const u32 magnitude = asBits(value) & 0x7fffffff;
        return magnitude == 0 || magnitude - 0x0d800000u < 0x7e800000u - 0x0d800000u;
    }

    explicit DepthScale(App* app)
        : scale(app->getMemory<float>(nfs::u32(0x560094))), offset(app->getMemory<float>(nfs::u32(0x560098))),
          asFloats(fits(scale) && fits(offset))
    {
    }
};

/* The depth for Glide of the 1/w whose bits are `w`: depthSteps' last float. */
[[gnu::always_inline]] inline float depthOf(nfs::u32 w, const DepthScale& d)
{
    return d.asFloats ? depthSteps(FloatMath(), w, d.scale, d.offset).depth
                      : depthSteps(SingleMath(), w, d.scale, d.offset).depth;
}

/* A vertex's depth for Glide from its 1/z, as 0x434380 (and the clipper)
 * write it over z (depthSteps). */
[[gnu::always_inline]] inline void polygonDepth(nfs::App* app, nfs::u32 vertex, const DepthScale& d)
{
    app->getMemory<float>(vertex + 8) = depthOf(app->getMemory<nfs::u32>(vertex + 0xc), d);
}

/* The depth of each vertex record (eight words) the caller holds, as polygonDepth's, with [0x560094] and
 * [0x560098] as the drawing reads them. */
void cornerDepths(App* app, std::initializer_list<nfs::u32*> vertices)
{
    const DepthScale d(app);
    for (nfs::u32* const vertex : vertices)
        vertex[2] = asBits(depthOf(vertex[3], d));
}

/* 0x434380: the frame's polygons to the renderer, in the order of their list
 *   the first; each polygon's first dword is the next, the word at +4 its
 *   kind, and the list goes on while that is 3; its vertices at +8, +0xc, +0x10
 * Two passes: every polygon marked 0x80 in byte 7, with the colours at +0x40
 * and, when it has a texture at +0x18, the coordinates at +0x20; then every one
 * marked 0x40 -- a second, blended layer; the mark is cleared -- with +0x74,
 * +0x50 and +0x54.  Blending ([0x554e58], state 0x68) and the texture
 * ([0x554e54], state 1) go through THRASH_setstate ([0x9ef96c]) when they
 * change.  A polygon with a vertex off the screen goes to the clipper
 * (0x4c11b0); the rest get their depth (polygonDepth) and go to
 * THRASH_drawtri ([0x9ef974]).  Returns the polygon the list ended on. */
u32 submitPolygonsOf(App* app, u32 first)
{
    auto reg32At = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto reg8At = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };

    const DepthScale depth(app);  // the frame's: nothing drawn here changes it
    nfs::u32 polygon = first;
    for (int pass = 0; pass < 2; ++pass)
    {
        const nfs::u8 mark = pass == 0 ? 0x80 : 0x40;
        const nfs::u32 blend = pass == 0 ? 0 : 1;
        const nfs::u32 colours = pass == 0 ? 0x40 : 0x74;
        const nfs::u32 texturing = pass == 0 ? 0x18 : 0x50;
        const nfs::u32 coordinates = pass == 0 ? 0x20 : 0x54;
        polygon = first;
        while (true)
        {
            const nfs::u8 marks = reg8At(polygon + 7);
            if (marks & mark)
            {
                if (pass == 1)
                    reg8At(polygon + 7) = nfs::u8(marks & 0xbf);
                if (reg32At(0x554e58) != blend)
                {
                    reg32At(0x554e58) = blend;
                    port::driver::setState(app, 0x68, blend);
                }
                const nfs::u32 corners[3] = { reg32At(polygon + 8), reg32At(polygon + 0xc), reg32At(polygon + 0x10) };
                for (int i = 0; i < 3; ++i)
                    reg32At(corners[i] + 0x10) = reg32At(polygon + colours + 4 * i);
                const nfs::u32 texture = reg32At(polygon + texturing);
                if (texture != 0)
                {
                    for (int i = 0; i < 3; ++i)
                    {
                        reg32At(corners[i] + 0x18) = reg32At(polygon + coordinates + 8 * i);
                        reg32At(corners[i] + 0x1c) = reg32At(polygon + coordinates + 8 * i + 4);
                    }
                }
                if (reg32At(0x554e54) != texture)
                {
                    reg32At(0x554e54) = texture;
                    port::driver::setState(app, 1, texture);
                }
                if (reg32At(corners[0] + 0x14) != 0 || reg32At(corners[1] + 0x14) != 0
                    || reg32At(corners[2] + 0x14) != 0)
                {
                    clipTriangleOf(app, corners[0], corners[1], corners[2]);
                }
                else
                {
                    for (const nfs::u32 corner : corners)
                        polygonDepth(app, corner, depth);
                    port::driver::drawTri(app, corners[0], corners[1], corners[2]);
                }
            }
            polygon = reg32At(polygon);
            if (polygon == 0 || app->getMemory<nfs::u16>(polygon + 4) != 3)
                break;
        }
    }
    return polygon;
}

/* ---- The cars' models by parts ----
 *
 * The game puts each polygon of a car it draws into its list as a record of 0x84 bytes, its three colours, its
 * texture and its coordinates copied there, and the drawing writes them back into the corners' vertices and hands
 * these to the driver, polygon after polygon: some four thousand times a frame.  But a model's polygons, their
 * corners, textures and coordinates are the same from the day it is loaded; a picture only tells which polygons
 * show, and where and in what colours the vertices are.  So a part goes into the list as one record
 * (PartRecord) with the numbers of its polygons that show, and is drawn from tables made once (ModelPart), each
 * corner put down once for all the polygons that have it: the same triangles, in the same order. */

/* A part of a model, from its records (loader's modelReadyOf). */
struct ModelPart
{
    // A record's flags, its byte 7: drawn from behind too; see-through, of the one colour [0x55e6e8]; without the
    // second layer, the environment; and that layer in the bright one of its two shades.
    static constexpr nfs::u8 kTwoSided = 1, kGlass = 2, kPlain = 4, kBright = 8;
    // Its coordinates may have to be brought back by the triangle (ThrashRenderer::toBringBack), or are too near 0
    // for 32 bits' NEON.
    static constexpr nfs::u8 kFar = 0x10;
    /* A polygon by its corners' vertices, among the part's, and by its places in `corners`: each a word one load has,
     * three numbers of 16 bits and above them its kind, the flags and, times 256, which of the model's textures. */
    struct Facet
    {
        nfs::u64 vertices, corners;
        static nfs::u32 numberOf(nfs::u64 names, nfs::u32 i) { return nfs::u32(names >> 16 * i) & 0xffff; }
        static nfs::u32 kindOf(nfs::u64 names) { return nfs::u32(names >> 48); }
        // Where in the part's vertices, 0x20 bytes each, the corner `i` is.
        static std::size_t placeOf(nfs::u64 names, nfs::u32 i)
        {
            return std::size_t(i == 0 ? names << 5 : names >> (16 * i - 5)) & 0x1fffe0;
        }
    };
    /* A vertex with a polygon's coordinates, texture and see-throughness: what the first layer puts down. */
    struct Corner
    {
        nfs::u32 u, v;
        nfs::u16 vertex;
        nfs::u8 texture;
        bool glass;
    };
    static constexpr nfs::u32 kAtOnce = 8;  // the polygons polygonsShown looks at together
    nfs::u32 vertices = 0, count = 0, polygons = 0;
    std::vector<Facet> facets;       // `polygons`, and the last of them up to a multiple of kAtOnce
    std::vector<nfs::u8> twoSided;  // each polygon's kTwoSided: polygonsShown takes eight at once
    std::vector<Corner> corners;

    /* Made of `polygons` records from `record` on; false when they do not fit. */
    bool make(App* app, nfs::u32 record, nfs::u32 polygons)
    {
        constexpr nfs::u32 kNone = 0xffffffff;
        if (polygons > kMostFacets || count > 0x8000)
            return false;
        this->polygons = polygons;
        facets.resize(polygons);
        twoSided.resize(polygons);
        std::vector<nfs::u32> last(count, kNone), before;  // each vertex's corners, one leading to another
        for (Facet& facet : facets)
        {
            nfs::u8 flags = app->getMemory<nfs::u8>(record + 7) & 0xf;
            const nfs::u8 texture = app->getMemory<nfs::u8>(record + 6) & 0x3f;
            facet = {};
            for (nfs::u32 i = 0; i < 3; ++i)
            {
                const nfs::u32 offset = app->getMemory<nfs::u32>(record + 8 + 4 * i) - vertices;
                const nfs::u32 vertex = offset >> 5;
                if ((offset & 0x1f) != 0 || vertex >= count)
                    return false;
                const Corner corner = { app->getMemory<nfs::u32>(record + 0x20 + 8 * i),
                                        app->getMemory<nfs::u32>(record + 0x24 + 8 * i), nfs::u16(vertex),
                                        texture, (flags & kGlass) != 0 };
                const auto plain = [](nfs::u32 bits) {
                    const float size = std::fabs(asFloat(bits));
                    return size == 0.0f || (size >= 0x1p-60f && size < 4.0f);
                };
                if (!plain(corner.u) || !plain(corner.v))
                    flags |= kFar;
                nfs::u32 known = last[vertex];
                while (known != kNone && std::memcmp(&corners[known], &corner, sizeof corner) != 0)
                    known = before[known];
                if (known == kNone)
                {
                    known = nfs::u32(corners.size());
                    if (known > 0xffff)
                        return false;
                    corners.push_back(corner);
                    before.push_back(last[vertex]);
                    last[vertex] = known;
                }
                facet.vertices |= nfs::u64(vertex) << 16 * i;
                facet.corners |= nfs::u64(known) << 16 * i;
            }
            const nfs::u64 kind = nfs::u64(flags | texture << 8) << 48;
            facet.vertices |= kind;
            facet.corners |= kind;
            twoSided[std::size_t(&facet - facets.data())] = flags & kTwoSided;
            record += 0x84;
        }
        // The last again, up to a multiple of kAtOnce.
        while (polygons != 0 && facets.size() % kAtOnce != 0)
        {
            facets.push_back(Facet(facets.back()));
            twoSided.push_back(nfs::u8(twoSided.back()));
        }
        return true;
    }

    // A polygon's number and, on top, whether one of its corners is off the screen (kCut).
    static constexpr nfs::u32 kMostFacets = 0x7fff;
    static constexpr nfs::u16 kCut = 0x8000;
};
static_assert(sizeof(ModelPart::Corner) == 12, "compared whole");

struct Model
{
    nfs::u32 records = 0;
    bool whole = false;  // every part of it was made
    std::vector<ModelPart> parts;
};

/* The models made, by their place in the game's memory; the game thread's. */
std::unordered_map<nfs::u32, std::unique_ptr<Model>> s_models;

// Whether the parts drawn now go into the list whole (ListedByParts).
bool s_byParts = false;

/* A part in the draw list. */
struct PartRecord
{
    nfs::u32 next;
    nfs::u16 kind, unused;        // kPartKind
    nfs::u32 part[2];             // the ModelPart's address, the port's own
    nfs::u32 vertices, textures;  // the part's vertices, the model's textures
    nfs::u32 environment;         // the second layer's texture, or 0
    nfs::u32 glass, dark, bright; // the colours of ModelPart's flags
    nfs::u32 shown;               // how many polygons, whose numbers follow
};

u32 clipTriangleWords(App* app, u32* a, u32* b, u32* c, u32 place);

/* A part's polygon drawn by itself, not in a run: its corners as the game's code has them, handed to the
 * clipper or to the driver. */
void partPolygonAlone(App* app, const ModelPart& part, const ModelPart::Facet& facet, const nfs::u8* vertices,
                      bool second, bool own, u32 colour)
{
    u32 words[3][8];
    for (u32 i = 0; i < 3; ++i)
    {
        std::memcpy(words[i], vertices + ModelPart::Facet::numberOf(facet.vertices, i) * 0x20u, sizeof words[i]);
        if (!own)
            words[i][4] = colour;
        if (!second)
        {
            const ModelPart::Corner& corner = part.corners[ModelPart::Facet::numberOf(facet.corners, i)];
            words[i][6] = corner.u;
            words[i][7] = corner.v;
        }
    }
    clipTriangleWords(app, words[0], words[1], words[2], 0);
}

/* What the corners of a run are made of: the part's tables and vertices, the colour of those that do not keep their
 * own, their layer's word, and the depth's scale. */
struct PartCorners
{
    const ModelPart::Corner* corners;
    const nfs::u8* vertices;
    bool own;
    u32 colour, layerFog;
    DepthScale depth;
};

/* The corner `number` put down: of the first layer a place in ModelPart::corners, of the second twice its vertex,
 * and one for the bright shade. */
template <bool kSecond>
void putPartCorner(const PartCorners& from, u32 number, nfs::ThrashVertex& out)
{
    u32 words[8];
    std::memcpy(words, from.vertices + (kSecond ? number >> 1 : from.corners[number].vertex) * 0x20u, sizeof words);
    words[2] = asBits(depthOf(words[3], from.depth));
    if (!from.own)
        words[4] = from.colour;
    if (!kSecond)
    {
        words[6] = from.corners[number].u;
        words[7] = from.corners[number].v;
    }
    port::driver::readVertex(words, out);
    std::memcpy(out.layerFog, &from.layerFog, sizeof out.layerFog);
}

#if defined(__ARM_NEON)
// Whether the depth's scale and offset are large enough for putPartCornersByFours, or none.
inline bool cornersGoByFours(const DepthScale& depth)
{
    const auto plain = [](float value) { return value == 0.0f || std::fabs(value) >= 0x1p-60f; };
    return plain(depth.scale) && plain(depth.offset);
}

/* putPartCorner of `count` corners four at a time, the numbers and the room at `out` going on for up to three more:
 * the same floats, the same operations in the same order.  1 - w of a w within 0..1 is 0 or 2^-24 and more, and what
 * else could come to a denormal, which 32 bits' NEON takes for a zero, does not with a w of 2^-60 or more, nor with
 * coordinates of that or none (ModelPart::kFar; the second layer's are looked at here).  False where one of them has
 * a w or coordinates past that, or past what readVertex does as floats: they are to be put down one by one.
 * `mayBeFar` where a coordinate is over 4, the most that toBringBack never asks for with a w above 0. */
template <bool kSecond>
bool putPartCornersByFours(const PartCorners& from, const nfs::u16* numbers, u32 count, nfs::ThrashVertex* out,
                           bool& mayBeFar)
{
    const float32x4_t one = vdupq_n_f32(1.0f), scale = vdupq_n_f32(from.depth.scale),
                      offset = vdupq_n_f32(from.depth.offset);
    const uint32x4_t layerFog = vdupq_n_u32(from.layerFog), given = port::driver::colouredFour(vdupq_n_u32(from.colour));
    uint32x4_t most = vdupq_n_u32(0), least = vdupq_n_u32(~0u);
    uint32x4_t mostPlace = vdupq_n_u32(0), leastPlace = vdupq_n_u32(~0u);
    for (u32 k = 0; k < count; k += 4, out += 4)
    {
        const nfs::u8* vertex[4];
        float32x4_t place[4];
        float32x2_t uv[4];
        for (u32 j = 0; j < 4; ++j)
        {
            const u32 number = numbers[k + j];
            vertex[j] = from.vertices + (kSecond ? number >> 1 : from.corners[number].vertex) * 0x20u;
            place[j] = vreinterpretq_f32_u8(vld1q_u8(vertex[j]));
            uv[j] = vreinterpret_f32_u32(kSecond ? vreinterpret_u32_u8(vld1_u8(vertex[j] + 0x18))
                                                 : vld1_u32(&from.corners[number].u));
        }
        const float32x4_t w = vuzpq_f32(vuzpq_f32(place[0], place[1]).val[1], vuzpq_f32(place[2], place[3]).val[1]).val[1];
        const uint32x4_t bits = vreinterpretq_u32_f32(w);
        most = vmaxq_u32(most, bits);
        least = vminq_u32(least, bits);
        if (kSecond)
            for (u32 j = 0; j < 4; j += 2)
            {
                const uint32x4_t two = vreinterpretq_u32_f32(vabsq_f32(vcombine_f32(uv[j], uv[j + 1])));
                mostPlace = vmaxq_u32(mostPlace, two);
                leastPlace = vminq_u32(leastPlace, vsubq_u32(two, vdupq_n_u32(1)));
            }
        // depthSteps, and readVertex's scales.
        const uint32x4_t within = vcleq_u32(bits, vdupq_n_u32(0x3f800000));
        const float32x4_t t = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(vsubq_f32(one, w)), within));
        const float32x4_t z = vmulq_n_f32(vaddq_f32(offset, vmulq_f32(scale, t)), port::driver::kDepthScale);
        const float32x4_t wk = vmulq_n_f32(w, port::driver::kTexelScale);
        uint32x4_t colour = given;
        if (from.own)
        {
            const auto word = [&vertex](u32 j) { return reinterpret_cast<const u32*>(vertex[j] + 0x10); };
            colour = vld1q_dup_u32(word(0));
            colour = vld1q_lane_u32(word(1), colour, 1);
            colour = vld1q_lane_u32(word(2), colour, 2);
            colour = vld1q_lane_u32(word(3), colour, 3);
            colour = port::driver::colouredFour(colour);
        }
        const float32x4x2_t zc = vzipq_f32(z, vreinterpretq_f32_u32(colour));
        const float32x4x2_t wl = vzipq_f32(w, vreinterpretq_f32_u32(layerFog));
        const auto put = [&](u32 j, float32x2_t second, float32x2_t third, float32x2_t fourth) {
            float* const to = &out[j].x;
            vst1q_f32(to, vcombine_f32(vget_low_f32(place[j]), second));
            vst1q_f32(to + 4, vcombine_f32(third, fourth));
        };
        put(0, vget_low_f32(zc.val[0]), vmul_lane_f32(uv[0], vget_low_f32(wk), 0), vget_low_f32(wl.val[0]));
        put(1, vget_high_f32(zc.val[0]), vmul_lane_f32(uv[1], vget_low_f32(wk), 1), vget_high_f32(wl.val[0]));
        put(2, vget_low_f32(zc.val[1]), vmul_lane_f32(uv[2], vget_high_f32(wk), 0), vget_low_f32(wl.val[1]));
        put(3, vget_high_f32(zc.val[1]), vmul_lane_f32(uv[3], vget_high_f32(wk), 1), vget_high_f32(wl.val[1]));
    }
    // By its bits a w below 0 is past them all.
    const uint32x4_t plain = vandq_u32(vcltq_u32(most, vdupq_n_u32(0x7b800000)), vcgeq_u32(least, vdupq_n_u32(0x21800000)));
    if (!kSecond)
        return allLanes(plain);
    mayBeFar = !allLanes(vcleq_u32(mostPlace, vdupq_n_u32(0x40800000)));
    // Nor one that is not a number, of which 32 bits' NEON makes its own.
    return allLanes(vandq_u32(vandq_u32(plain, vcltq_u32(mostPlace, vdupq_n_u32(0x7f800000))),
                              vcgeq_u32(leastPlace, vdupq_n_u32(0x217fffff))));
}
#endif

/* A part's polygons in `shown`, as many as follow one another drawn as the first is -- of `kind` in what `matters` of
 * it, none cut by the screen's edge --, named to the open run by their corners, and the numbers of those not in it
 * yet put to `fresh` in the order of their places there.  How many polygons that were. */
template <bool kSecond>
u32 partTriangles(const ModelPart::Facet* facets, const nfs::u16* shown, u32 count, u32 kind, u32 matters, u32 way,
                  nfs::ThrashRenderer::OpenRun& run, nfs::u16* fresh)
{
    using Known = nfs::ThrashRenderer::Known;
    Known* const known = run.known;
    const u32 stamp = run.stamp, first = run.vertex;
    u32 vertex = first;
    u32* index = run.index;
    u32 done = 0;
    for (; done < count; ++done, index += 3)
    {
        const u32 number = shown[done];
        if ((number & ModelPart::kCut) != 0)
            break;
        const nfs::u64 names = kSecond ? facets[number].vertices : facets[number].corners;
        if (((ModelPart::Facet::kindOf(names) ^ kind) & matters) != 0)
            break;
        u32 numbers[3];
        Known corners[3];
        for (u32 i = 0; i < 3; ++i)
        {
            numbers[i] = ModelPart::Facet::numberOf(names, i) * (kSecond ? 2 : 1) + (kSecond ? way : 0);
            corners[i] = known[numbers[i]];
        }
        // A corner that is new takes the next place; without a branch, for no one could tell which are.
        for (u32 i = 0; i < 3; ++i)
        {
            const bool here = corners[i].stamp == stamp;
            const u32 place = here ? corners[i].vertex : vertex;
            fresh[vertex - first] = nfs::u16(numbers[i]);
            vertex += here ? 0 : 1;
            known[numbers[i]] = { stamp, place };
            index[i] = place;
        }
    }
    run.vertex = vertex;
    run.index = index;
    return done;
}

/* The first layer of the part at `at` in the list, or the second: submitPolygonsOf's work for its polygons.
 * `batch` where a triangle goes into the renderer's batch as it is (port::driver::plainBatch), or none. */
template <bool kSecond>
void partLayer(App* app, u32 at, const DepthScale& depth, nfs::ThrashRenderer* batch, const port::driver::Fit& fitted)
{
    PartRecord record;
    std::memcpy(&record, app->memoryBase() + at, sizeof record);
    if (kSecond && record.environment == 0)
        return;
    const ModelPart* made;
    std::memcpy(&made, record.part, sizeof made);
    const ModelPart& part = *made;
    const ModelPart::Facet* const facets = part.facets.data();
    const nfs::u8* const vertices = app->memoryBase() + record.vertices;
    const nfs::u16* const shown = &app->getMemory<const nfs::u16>(at + sizeof(PartRecord));
    // By a polygon's two flags' place: what its corners are coloured, but for the first layer's own colours.
    const u32 colours[2] = { kSecond ? record.dark : 0, kSecond ? record.bright : record.glass };
    const auto opaque = [](u32 colour) { return colour >> 24 == 0xff; };
    u32 own;  // the vertices' own alpha is one for all that are drawn (SunLight, colourObjectNearest)
    std::memcpy(&own, vertices + ModelPart::Facet::numberOf(facets[shown[0] & ModelPart::kMostFacets].vertices, 0) * 0x20u
                          + 0x10, sizeof own);
    const bool full[2] = { opaque(kSecond ? record.dark : own), opaque(colours[1]) };
    // Polygons of a colour the alpha test cuts whole are passed over.
    const bool cut[2] = { port::driver::underAlphaTest(kSecond ? record.dark : own),
                          port::driver::underAlphaTest(colours[1]) };
    const u32 flag = kSecond ? ModelPart::kBright : ModelPart::kGlass;
    // What has a polygon drawn in another way than the one before it: of its flags, and the first layer's texture.
    const u32 matters = kSecond ? ModelPart::kBright | ModelPart::kPlain : ModelPart::kGlass | ModelPart::kFar | 0xff00;

    auto blendNow = app->getMemory<u32>(0x554e58);
    auto textureNow = app->getMemory<u32>(0x554e54);
    const u32 blend = kSecond ? 1 : 0;
    u32 texture = textureNow;
    bool begun = false, open = false, openFull = false;
    nfs::ThrashRenderer::OpenRun run = {};
    const auto close = [&]() {
        if (open)
            batch->closeRun(run);
        open = false;
    };
    // The polygons' corners named, so many polygons at a time, and then put down; room for three more, by fours.
    constexpr u32 kAtOnce = 64;
    nfs::u16 fresh[kAtOnce * 3 + 3];
#if defined(__ARM_NEON)
    const bool byFours = cornersGoByFours(depth);
#endif
    if (batch)
        batch->forgetCorners(kSecond ? part.count * 2 : u32(part.corners.size()));
    for (u32 i = 0; i < record.shown;)
    {
        const ModelPart::Facet& facet = facets[shown[i] & ModelPart::kMostFacets];
        const u32 kind = ModelPart::Facet::kindOf(facet.vertices);
        const u32 way = (kind & flag) != 0 ? 1 : 0;
        if (cut[way] || (kSecond && (kind & ModelPart::kPlain) != 0))
        {
            ++i;
            continue;
        }
        if (!begun)
        {
            begun = true;
            if (blendNow != blend)
            {
                blendNow = blend;
                port::driver::setState(app, 0x68, blend);
            }
        }
        const u32 wanted = kSecond ? record.environment : app->getMemory<u32>(record.textures + (kind >> 8) * 4u);
        if (wanted != texture)
        {
            close();
            texture = wanted;
            textureNow = wanted;
            port::driver::setState(app, 1, wanted);
        }
        const bool ownColour = !kSecond && way == 0;
        const auto alone = [&](u32 polygon) {
            partPolygonAlone(app, part, facets[shown[polygon] & ModelPart::kMostFacets], vertices, kSecond, ownColour,
                             colours[way]);
        };
        if (!batch || (shown[i] & ModelPart::kCut) != 0 || (!kSecond && (kind & ModelPart::kFar) != 0))
        {
            close();
            alone(i++);
            continue;
        }
        if (!open || openFull != full[way])
        {
            close();
            openFull = full[way];
            run = batch->openRun(openFull, record.shown - i + 1);  // one more, for the corners go down by fours
            open = true;
        }
        const u32 vertexBefore = run.vertex;
        u32* const indexBefore = run.index;
        const u32 polygons = partTriangles<kSecond>(facets, shown + i, std::min(record.shown - i, kAtOnce), kind, matters,
                                                    way, run, fresh);
        const u32 corners = run.vertex - vertexBefore;
        nfs::ThrashVertex* const out = run.vertices + vertexBefore;
        PartCorners from = { part.corners.data(), vertices, ownColour, colours[way], 0, depth };
        std::memcpy(&from.layerFog, run.layerFog, sizeof from.layerFog);
        bool mayBeFar = kSecond, put = false;
#if defined(__ARM_NEON)
        if (corners != 0 && byFours)
        {
            fresh[corners] = fresh[corners + 1] = fresh[corners + 2] = fresh[corners - 1];
            put = putPartCornersByFours<kSecond>(from, fresh, corners, out, mayBeFar);
            if (put && exactCheck())
                for (u32 k = 0; k < corners; ++k)
                {
                    nfs::ThrashVertex plain;
                    putPartCorner<kSecond>(from, fresh[k], plain);
                    exactCount("part corner", std::memcmp(&plain, &out[k], sizeof plain) == 0);
                }
        }
#endif
        for (u32 k = 0; k < corners && !put; ++k)
            putPartCorner<kSecond>(from, fresh[k], out[k]);
        if (!fitted.nothing())
            for (u32 k = 0; k < corners; ++k)
                fitted(out[k]);
        const auto far = [batch](const nfs::ThrashVertex& corner) { return batch->toBringBack(corner); };
        if (mayBeFar && std::any_of(out, out + corners, far))
        {
            // Drawn one by one instead, and none of these corners is to be found by another.
            run.vertex = vertexBefore;
            run.index = indexBefore;
            close();
            batch->forgetCorners(0);
            for (u32 k = 0; k < polygons; ++k)
                alone(i + k);
        }
        i += polygons;
    }
    close();
}

/* The parts from `first` on, while the list goes on with parts: the first layer of all of them, then the second,
 * as submitPolygonsOf draws the polygons in a row.  The record the list goes on with, or 0. */
u32 submitPartsOf(App* app, u32 first)
{
    const DepthScale depth(app);  // the frame's: nothing drawn here changes it
    port::driver::Fit fitted;
    nfs::ThrashRenderer* const batch = depth.asFloats ? port::driver::plainBatch(app, fitted) : nullptr;
    u32 at = first;
    for (const auto layer : { &partLayer<false>, &partLayer<true> })
    {
        at = first;
        do
        {
            layer(app, at, depth, batch, fitted);
            at = app->getMemory<u32>(at);
        } while (at != 0 && app->getMemory<nfs::u16>(at + 4) == kPartKind);
    }
    return at;
}

/* port: whether a polygon of the track whose corners share the clip bits `shared` is nearer than the near plane all
 * over, but not all behind the view: from inside the car it is not left out (nearPieceDrawn). */
bool nearAndSeen(App* app, u32 shared, const u32 (&corners)[4])
{
    return (shared & 0x10) && std::any_of(corners, corners + 4, [app](u32 corner) {
               return app->getMemory<float>(corner + 8) > 0.0f;
           });
}

/* 0x41ae90: one piece of track's polygons -- four corners each -- drawn.
 *   the view, its mode at +0; handed to the drawing; the row and the column of the
 *   piece: its polygon count at 0x571370 + row*0x5c0 + column*4, the polygons,
 *   14 bytes each, 0x2c further on
 *   [esp+4]  the vertex records, 0x1c bytes each; [esp+8], [esp+0xc]  the
 *   drawn list's tail and head
 * A polygon is dropped when its first corner is past the far plane
 * ([[0x5dd830]+0x30]), when all four corners share a clip bit, or when both of
 * its triangles face away (unless it is two-sided or a corner is behind the
 * view).  The rest are drawn as two triangles (0x41a360, into a buffer taken
 * from the frame's arena by 0x4bbe40) when the view draws track and the
 * texture is not a special one; otherwise each corner only raises its
 * vertex's colour to the record's.  Returns how many triangles went out. */
u32 trackPolygonsOf(App* app, u32 view, u32 pieceRow, u32 pieceColumn, u32 records, u32 tail,
                    u32 head, bool fromInside)
{
    auto reg32At = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto reg16At = [app](nfs::u32 address) { return app->getMemory<nfs::u16>(address); };
    auto reg8At = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    const nfs::u32 piece = pieceRow * 0x5c0 + 0x571370;
    const nfs::u32 count = reg32At(piece + pieceColumn * 4);
    nfs::u32 polygon = reg32At(piece + pieceColumn * 4 + 0x2c);

    // The buffer's start, the polygon being written, and the second look's slot, which is not read.
    u32 arena = 0, cursor = 0, again = 0;
    arenaHereTo(app, arena);
    cursor = arena;
    const u32 room = arenaHereTo(app, again);
    // no room in the arena, nothing drawn
    const nfs::s32 polygons = room != 0 ? nfs::s32(count) : 0;

    nfs::u32 total = 0;
    // A corner whose record is on the screen raises its vertex's colour.
    auto raise = [&](nfs::u32 record) {
        if (reg16At(record + 4) != 0)
            return;
        const nfs::u32 vertex = reg32At(record + 8);
        for (const nfs::u32 at : { 0x16u, 0x15u, 0x14u })
        {
            const nfs::u8 own = reg8At(record + at);
            const nfs::u8 vertexByte = reg8At(vertex + at - 4);
            reg8At(vertex + at - 4) = own > vertexByte ? own : vertexByte;
        }
    };

    for (nfs::s32 i = 0; i < polygons; ++i, polygon += 0xe)
    {
        const nfs::u32 rec0 = records + nfs::u32(nfs::s32(nfs::s16(reg16At(polygon)))) * 0x1c;
        const nfs::u32 rec1 = records + nfs::u32(nfs::s32(reg32At(polygon)) >> 16) * 0x1c;
        const nfs::u32 rec2 = records + nfs::u32(nfs::s32(reg32At(polygon + 2)) >> 16) * 0x1c;
        const nfs::u32 rec3 = records + nfs::u32(nfs::s32(reg32At(polygon + 4)) >> 16) * 0x1c;
        const nfs::u8 flags = reg8At(polygon + 0xc);
        const nfs::u32 t0 = reg32At(rec0 + 8);
        const double farthest = floatAt(reg32At(0x5dd830) + 0x30);
        const double z0 = floatAt(t0 + 8);
        if (z0 > farthest)
            continue;

        const nfs::u32 c0 = reg8At(t0 + 0x14);
        const nfs::u32 t1 = reg32At(rec1 + 8);
        const nfs::u32 c1 = reg8At(t1 + 0x14);
        const nfs::u32 t2 = reg32At(rec2 + 8);
        const nfs::u32 c2 = reg8At(t2 + 0x14);
        const nfs::u32 c3 = reg8At(reg32At(rec3 + 8) + 0x14);
        const nfs::u32 shared = c3 & c0 & c1 & c2;
        if (shared && !(fromInside && nearAndSeen(app, shared, { t0, t1, t2, reg32At(rec3 + 8) })))
            continue;
        if (!(flags & 0x10) && !((c0 | c1 | c2 | c3) & 0x10))
        {
            const CrossProducts p = crossProducts(floatAt(t2 + 4), floatAt(t1 + 4), floatAt(t0), floatAt(t1),
                                                  floatAt(t0 + 4), floatAt(t1 + 4), floatAt(t2), floatAt(t1));
            const nfs::u32 back = (p.two < p.one || p.two != p.two || p.one != p.one) ? 1 : 0;
            if (back ^ reg32At(0x554e4c))
            {
                const nfs::u32 t3 = reg32At(rec3 + 8);
                const nfs::u32 t2again = reg32At(rec2 + 8);
                const nfs::u32 t0again = reg32At(rec0 + 8);
                const CrossProducts q = crossProducts(floatAt(t3 + 4), floatAt(t2again + 4), floatAt(t0again),
                                                      floatAt(t2again), floatAt(t0again + 4), floatAt(t2again + 4),
                                                      floatAt(t3), floatAt(t2again));
                const nfs::u32 backToo = (q.two < q.one || q.two != q.two || q.one != q.one) ? 1 : 0;
                if (backToo ^ reg32At(0x554e4c))
                    continue;
            }
        }

        bool draw = false;
        if (mirrorAsMain(reg32At(view)) != 1)
        {
            const nfs::u32 texture = nfs::u32(nfs::s32(reg32At(polygon + 6)) >> 16);
            draw = !(reg8At(reg32At(0x552df4) + texture * 47 + 0x28) & 4) && gameSettings(app).detailFlagFc == 1
                   && reg32At(0x7a3a60) != 0;
        }
        if (draw)
        {
            total += projectedTriangleOf(app, cursor, rec0, rec1, rec2, fromInside);
            total += projectedTriangleOf(app, cursor, rec0, rec2, rec3, fromInside);
            continue;
        }
        if (shared)
            continue;
        for (const nfs::u32 record : { rec0, rec1, rec2, rec3 })
            raise(record);
    }

    // The arena gets what went out, and the list its new end.
    cursor = reg32At(tail);
    if (total != 0)
    {
        commitArena(app, arena, total * 0xa0);
        const nfs::u32 previous = cursor;
        app->getMemory<u32>(previous != 0 ? previous : head) = arena;
        arenaHereTo(app, cursor);
        cursor -= 0xa0;
    }
    app->getMemory<u32>(tail) = cursor;
    return total;
}

/* An x87 "indefinite" of either sign: a corner the clipper will not draw. */
inline bool indefinite(nfs::u32 bits)
{
    return (bits | 0x80000000) == 0xffc00000;
}

/* port: whether the GPU has a triangle's colours run over its surface, not in straight lines over the screen
 * (ThrashRenderer::surfaceColors): its corners opaque, and its texture so or a cut-out, for what goes by an alpha has
 * them as ever. */
inline bool overSurface(const nfs::u32* a, const nfs::u32* b, const nfs::u32* c)
{
    return (a[4] & b[4] & c[4]) >= 0xff000000u && port::driver::surfaceColors();
}

/* 0x4c2cd0: a triangle clipped to the view and drawn as a fan.
 *   its three vertices (pointers to the game's records: x, y at +0, +4,
 *        w at +0xc, colour at +0x10, s, t at +0x18, +0x1c); bl  their clip
 *        codes or-ed together; the three codes
 * The corners go to work records at 0x7d3570, nine floats each -- x, y, w,
 * s*w, t*w, then a, r, g, b -- and are clipped Sutherland-Hodgman fashion
 * against the near plane (code 0x10, w against [0x7d34f0]), the top and the
 * bottom (4, 8: y against [0x7d34dc], [0x7d34e0]) and the left and the right
 * (1, 2: x against [0x7d34f4], [0x7d34ec]), each only when a code has its bit.
 * Every pass lists its polygon's pointers and codes after the last one's
 * (0x7d0e78, 0x7d0db0); the vertices it makes are records at 0x7d1198.  Each
 * made vertex is a - (a - b) * t of its edge's two in every field; t as the
 * original has it, a float in memory for the near plane, kept on the x87 for
 * the rest.  The polygon left becomes Glide vertices at 0x7cdbb0 -- x, y,
 * depth, w, colour packed again, s/w-ish, t/w-ish as THRASH wants them -- and
 * goes to THRASH_drawtrifan ([0x9ef960]).  Returns -1 when a pass leaves
 * fewer than three corners, 0 otherwise (also when the first corner is an
 * indefinite and nothing is drawn).  `corners` the three vertices, `cornerCodes`
 * their three clip codes.
 *
 * The arithmetic is floats where they are the x87's (FloatMath, clipPolygonWith), the emulated
 * FPU's (SingleMath) where they are not, every float stored where the original stores one.
 *
 * port: where the colours run over the surface (overSurface) a new corner's are the surface's: they go through times w
 * and are divided by it again, as s and t do, and held to a byte's range, which a last bit must not take them over. */
template <typename Math>
std::optional<u32> clipPolygonWith(App* app, const Math& M, const u32* const* corners,
                                   const nfs::u8* cornerCodes, nfs::u8 clipCodes)
{
    typedef typename Math::Value V;
    /* As floats, every float read and every float written must be in chainBand (or the run gives up
     * before it draws: none, so that the FPU's way can draw it).  Then they are the x87's: an edge's
     * t, of corners on either side of it, is 0..1 and 2^-104 or more; a made field, a - (a - b) * t,
     * is that or swallows a product under a float's range into a nonzero a, and is written, so a
     * value outside the band is seen there; the near plane's 1/(aW - bW) and the fan's 1/w and
     * products are normal floats of two in the band; an infinity of a zero difference is the same
     * either way and leaves the band where it is written. */
    constexpr bool kChecked = std::is_same_v<Math, FloatMath>;
    bool fits = true;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    auto loadValue = [&](float value) -> V {
        if constexpr (kChecked)
            fits = fits && chainBand(value);
        return V(value);
    };
    auto load = [&](nfs::u32 address) -> V { return loadValue(app->getMemory<float>(address)); };
    auto store = [&](nfs::u32 address, V value) {
        const float stored = float(value);
        if constexpr (kChecked)
            fits = fits && chainBand(stored);
        app->getMemory<float>(address) = stored;
    };
    auto answer = [&](u32 value) -> std::optional<u32> {
        if (!fits)
            return std::nullopt;
        return value;
    };
    const bool surface = overSurface(corners[0], corners[1], corners[2]);

    {
        // Every field read before any is written.
        float fields[3][9];
        for (int i = 0; i < 3; ++i)
        {
            const u32* const from = corners[i];
            const auto floatOf = [from](int k) { return asFloat(from[k]); };
            const V w = loadValue(floatOf(3));
            const nfs::u32 colour = from[4];
            fields[i][0] = floatOf(0);
            fields[i][1] = floatOf(1);
            fields[i][2] = float(w);
            fields[i][3] = float(M.mul(loadValue(floatOf(6)), w));
            fields[i][4] = float(M.mul(loadValue(floatOf(7)), w));
            fields[i][5] = float(colour >> 24);
            fields[i][6] = float(colour >> 16 & 0xff);
            fields[i][7] = float(colour >> 8 & 0xff);
            fields[i][8] = float(colour & 0xff);
            for (int k = 5; k < 9 && surface; ++k)
                fields[i][k] = float(M.mul(V(fields[i][k]), w));
            if constexpr (kChecked)
                fits = fits && chainBand(fields[i][3]) && chainBand(fields[i][4]);
        }
        std::memcpy(&app->getMemory<nfs::u8>(0x7d3570), fields, sizeof fields);
    }

    nfs::u32 list = 0x5600d4;               // the corners' pointers, the work records'
    const nfs::u8* codes = cornerCodes;     // their clip codes
    nfs::u32 outList = 0x7d0e78;
    nfs::u32 outCodes = 0x7d0db0;
    nfs::u32 count = 3;
    nfs::u32 made = 0;

    const V nearW = load(0x7d34f0);
    const V top = load(0x7d34dc);
    const V bottom = load(0x7d34e0);
    const V left = load(0x7d34f4);
    const V right = load(0x7d34ec);
    auto codeX = [&](nfs::u32 vertex, nfs::u32 code) {
        const V x = load(vertex);
        if (!(x >= left))
            byte(code) |= 1;
        else if (x > right)
            byte(code) |= 2;
    };
    auto between = [&](nfs::u32 a, nfs::u32 b, nfs::u32 made, nfs::u32 field, V t) {
        const V from = load(a + field);
        store(made + field, M.sub(from, M.mul(M.sub(from, load(b + field)), t)));
    };

    /* One pass: the corners outside `bit` dropped, a vertex made where an edge
     * crosses it.  False when fewer than three are left; the lists move on. */
    auto pass = [&](nfs::u8 bit, auto&& makeVertex) -> bool {
        nfs::u32 kept = 0;
        nfs::u32 previous = count - 1;
        for (nfs::u32 current = 0; current < count; previous = current++)
        {
            const nfs::u8 previousCode = codes[previous];
            if (!(previousCode & bit))
            {
                word(outList + 4 * kept) = word(list + 4 * previous);
                byte(outCodes + kept) = previousCode;
                ++kept;
            }
            if ((previousCode ^ codes[current]) & bit)
            {
                const nfs::u32 vertex = 0x7d1198 + made * 0x24;
                makeVertex(word(list + 4 * previous), word(list + 4 * current), vertex, outCodes + kept, previousCode);
                word(outList + 4 * kept) = vertex;
                ++made;
                ++kept;
            }
        }
        if (kept < 3)
            return false;
        codes = &app->getMemory<nfs::u8>(outCodes);
        outCodes += kept;
        list = outList;
        outList += 4 * kept;
        count = kept;
        return true;
    };
    auto orCodes = [&]() {
        clipCodes = 0;
        for (nfs::u32 i = 0; i < count; ++i)
            clipCodes |= codes[i];
    };

    if (clipCodes & 0x10)
    {
        const bool kept = pass(0x10, [&](nfs::u32 a, nfs::u32 b, nfs::u32 vertex, nfs::u32 code, nfs::u8) {
            const V aW = load(a + 8);
            const V inverse = V(float(M.div(V(1), M.sub(aW, load(b + 8)))));
            V t = V(float(M.mul(M.sub(aW, nearW), inverse)));
            for (nfs::u32 field : { 0u, 4u, 0xcu, 0x10u })
                between(a, b, vertex, field, t);
            if (!surface && (nfs::s32(asBits(float(t))) > 0x3f800000 || V(0) > t))
                t = V(float(M.mul(aW, inverse)));
            for (nfs::u32 field : { 0x14u, 0x18u, 0x1cu, 0x20u })
                between(a, b, vertex, field, t);
            word(vertex + 8) = word(0x7d34f0);
            byte(code) = 0x10;
            const V y = load(vertex + 4);
            if (!(y >= bottom))
                byte(code) |= 8;
            else if (y > top)
                byte(code) |= 4;
            codeX(vertex, code);
        });
        if (!kept)
            return answer(0xffffffff);
        orCodes();
    }

    if (clipCodes & 0xc)
    {
        for (const nfs::u8 bit : { nfs::u8(4), nfs::u8(8) })
        {
            if (!(clipCodes & bit))
                continue;
            const V edge = bit == 4 ? top : bottom;
            const nfs::u32 edgeBits = word(bit == 4 ? 0x7d34dc : 0x7d34e0);
            const bool kept = pass(bit, [&](nfs::u32 a, nfs::u32 b, nfs::u32 vertex, nfs::u32 code,
                                            nfs::u8 previousCode) {
                const V aY = load(a + 4);
                const V t = M.div(M.sub(aY, edge), M.sub(aY, load(b + 4)));
                for (nfs::u32 field : { 0u, 8u, 0xcu, 0x10u, 0x14u, 0x18u, 0x1cu, 0x20u })
                    between(a, b, vertex, field, t);
                word(vertex + 4) = edgeBits;
                byte(code) = nfs::u8((previousCode & 0xf0) | bit);
                codeX(vertex, code);
            });
            if (!kept)
                return answer(0xffffffff);
        }
        orCodes();
    }

    if (clipCodes & 3)
    {
        for (const nfs::u8 bit : { nfs::u8(1), nfs::u8(2) })
        {
            if (!(clipCodes & bit))
                continue;
            const V edge = bit == 1 ? left : right;
            const nfs::u32 edgeBits = word(bit == 1 ? 0x7d34f4 : 0x7d34ec);
            const bool kept = pass(bit, [&](nfs::u32 a, nfs::u32 b, nfs::u32 vertex, nfs::u32 code,
                                            nfs::u8 previousCode) {
                const V aX = load(a);
                const V t = M.div(M.sub(aX, edge), M.sub(aX, load(b)));
                for (nfs::u32 field : { 4u, 8u, 0xcu, 0x10u, 0x14u, 0x18u, 0x1cu, 0x20u })
                    between(a, b, vertex, field, t);
                word(vertex) = edgeBits;
                byte(code) = nfs::u8((previousCode & 0xfc) | bit);
            });
            if (!kept)
                return answer(0xffffffff);
        }
    }

    // A first corner with an indefinite x, y or w: nothing drawn.
    for (nfs::u32 field : { 0u, 4u, 8u })
        if (indefinite(word(word(list) + field)))
            return answer(0);

    const V scale = load(0x560094);
    const V offset = load(0x560098);
    nfs::u32 fan = 0x7cdbb0;
    nfs::u32 drawn = 0;
    for (nfs::u32 i = 0; i < count; ++i)
    {
        const nfs::u32 vertex = word(list + 4 * i);
        const V w = load(vertex + 8);
        const V inverse = V(float(M.div(V(1), w)));
        const nfs::u32 wBits = word(vertex + 8);
        float depth = 0.0f;
        if (!(wBits & 0x80000000) && nfs::s32(wBits) <= 0x3f800000)
            depth = float(M.sub(V(1), w));
        word(fan) = word(vertex);
        word(fan + 4) = word(vertex + 4);
        const float scaled = float(M.mul(scale, depth));
        store(fan + 8, M.add(offset, scaled));
        store(fan + 0xc, w);
        auto channel = [&](nfs::u32 field) {
            const V value = surface ? V(std::clamp(float(M.mul(load(vertex + field), inverse)), 0.0f, 255.0f))
                                    : load(vertex + field);
            return nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(value))) & 0xff;
        };
        word(fan + 0x10) = channel(0x14) << 24 | channel(0x18) << 16 | channel(0x1c) << 8 | channel(0x20);
        word(fan + 0x14) = 0;
        store(fan + 0x18, M.mul(load(vertex + 0xc), inverse));
        store(fan + 0x1c, M.mul(load(vertex + 0x10), inverse));
        if (!indefinite(word(fan)) && !indefinite(word(fan + 4)) && !indefinite(word(fan + 8))
            && !indefinite(word(fan + 0xc)))
        {
            fan += 0x20;
            ++drawn;
        }
    }
    if (!fits)
        return std::nullopt;

    port::driver::drawTriFan(app, drawn - 2, 0x7cdbb0u);
    return 0;
}

#if defined(__ARM_NEON)
/* A corner on its way through clipPolygonNeon: the nine floats of clipPolygonWith's record, and its clip code. */
struct ClipCorner
{
    float place[4];   // x, y, s*w, t*w
    float colour[4];  // b, g, r, a
    float w;
    u32 code;
    u32 unused[2];
};

/* clipPolygonWith as floats, on corners of its own rather than the arena's work records (which nothing reads but
 * the clipper), four fields at a time: the same operations in the same order, each a float's to nearest (vsubq and
 * vmulq, no fused multiply-add).  Every number read or made must be in chainBand, or nothing is drawn and the
 * emulated FPU has its turn, as there.  So must an edge's t here: then (a - b) * t is zero or 2^-103 and up, for
 * a - b is a whole multiple of 2^-63, and 32-bit ARM's NEON, which takes a denormal for a zero, meets none.
 * A colour under 2^22 is rounded by 1.5 * 2^23 added to it, to nearest and even as fistp does.
 * kMost: five passes make 32 corners at the very most, whatever the clip codes say. */
std::optional<u32> clipPolygonNeon(App* app, const u32* const* corners, const nfs::u8* cornerCodes, u32 clipCodes)
{
    constexpr u32 kMost = 48;
    ClipCorner work[kMost];
    const ClipCorner* lists[2][kMost];
    const ClipCorner** list = lists[0];
    const ClipCorner** out = lists[1];
    const auto constant = [app](u32 address) -> float { return app->getMemory<float>(address); };
    const float nearW = constant(0x7d34f0), top = constant(0x7d34dc), bottom = constant(0x7d34e0),
                left = constant(0x7d34f4), right = constant(0x7d34ec);
    const float scale = constant(0x560094), offset = constant(0x560098);
    const bool surface = overSurface(corners[0], corners[1], corners[2]);
    bool fits = chainBand(nearW) && chainBand(top) && chainBand(bottom) && chainBand(left) && chainBand(right)
                && chainBand(scale) && chainBand(offset);
    uint32x4_t good = vdupq_n_u32(0xffffffffu);  // each lane while all of its numbers were in the band
    const auto check = [&good](float32x4_t values) { good = vandq_u32(good, chainBandLanes(values, true)); };

    for (int i = 0; i < 3; ++i)
    {
        const u32* const from = corners[i];
        ClipCorner& c = work[i];
        const float w = asFloat(from[3]);
        const float32x2_t st = vreinterpret_f32_u32(vld1_u32(from + 6));
        check(vcombine_f32(st, vdup_n_f32(w)));
        const float32x4_t place = vcombine_f32(vreinterpret_f32_u32(vld1_u32(from)), vmul_n_f32(st, w));
        check(place);
        vst1q_f32(c.place, place);
        const uint16x4_t colour = vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(from[4]))));
        const float32x4_t shade = vcvtq_f32_u32(vmovl_u16(colour));
        vst1q_f32(c.colour, surface ? vmulq_n_f32(shade, w) : shade);
        c.w = w;
        c.code = cornerCodes[i];
        list[i] = &c;
    }
    if (!fits || !allLanes(good))
        return std::nullopt;

    u32 count = 3, made = 3;
    const auto between = [](const float* a, const float* b, float t) {
        const float32x4_t from = vld1q_f32(a);
        return vsubq_f32(from, vmulq_n_f32(vsubq_f32(from, vld1q_f32(b)), t));
    };
    const auto codeX = [&](float x) -> u32 { return !(x >= left) ? 1 : x > right ? 2 : 0; };
    /* One pass, as clipPolygonWith's: false when fewer than three are left. */
    const auto pass = [&](u32 bit, const auto& make) {
        u32 kept = 0;
        const ClipCorner* before = list[count - 1];
        for (u32 i = 0; i < count; ++i)
        {
            const ClipCorner* const now = list[i];
            if (!(before->code & bit))
                out[kept++] = before;
            if ((before->code ^ now->code) & bit)
            {
                ClipCorner& vertex = work[made++];
                make(*before, *now, vertex);
                out[kept++] = &vertex;
            }
            before = now;
        }
        std::swap(list, out);
        count = kept;
        return kept >= 3;
    };
    const auto codesLeft = [&] {
        u32 codes = 0;
        for (u32 i = 0; i < count; ++i)
            codes |= list[i]->code;
        return codes;
    };
    const auto nothingLeft = [&]() -> std::optional<u32> {
        if (!fits || !allLanes(good))
            return std::nullopt;
        return 0xffffffffu;
    };

    if (clipCodes & 0x10)
    {
        if (!pass(0x10, [&](const ClipCorner& a, const ClipCorner& b, ClipCorner& v) {
                const float inverse = 1.0f / (a.w - b.w);
                float t = (a.w - nearW) * inverse;
                fits = fits && chainBand(t);
                const float32x4_t place = between(a.place, b.place, t);
                if (!surface && (nfs::s32(asBits(t)) > 0x3f800000 || 0.0f > t))
                {
                    t = a.w * inverse;
                    fits = fits && chainBand(t);
                }
                const float32x4_t colour = between(a.colour, b.colour, t);
                check(place);
                check(colour);
                vst1q_f32(v.place, place);
                vst1q_f32(v.colour, colour);
                v.w = nearW;
                const float y = vgetq_lane_f32(place, 1);
                v.code = 0x10u | (!(y >= bottom) ? 8u : y > top ? 4u : 0u) | codeX(vgetq_lane_f32(place, 0));
            }))
            return nothingLeft();
        clipCodes = codesLeft();
    }
    // The edges of the picture: y's, 4 and 8, then x's, 1 and 2.
    const auto cut = [&](const ClipCorner& a, const ClipCorner& b, ClipCorner& v, float edge, int axis) {
        const float t = (a.place[axis] - edge) / (a.place[axis] - b.place[axis]);
        const float w = a.w - (a.w - b.w) * t;
        fits = fits && chainBand(t) && chainBand(w);
        float32x4_t place = between(a.place, b.place, t);
        place = axis == 0 ? vsetq_lane_f32(edge, place, 0) : vsetq_lane_f32(edge, place, 1);
        const float32x4_t colour = between(a.colour, b.colour, t);
        check(place);
        check(colour);
        vst1q_f32(v.place, place);
        vst1q_f32(v.colour, colour);
        v.w = w;
        return vgetq_lane_f32(place, 0);
    };
    if (clipCodes & 0xc)
    {
        for (const u32 bit : { 4u, 8u })
            if ((clipCodes & bit) && !pass(bit, [&](const ClipCorner& a, const ClipCorner& b, ClipCorner& v) {
                    const float x = cut(a, b, v, bit == 4 ? top : bottom, 1);
                    v.code = (a.code & 0xf0) | bit | codeX(x);
                }))
                return nothingLeft();
        clipCodes = codesLeft();
    }
    for (const u32 bit : { 1u, 2u })
        if ((clipCodes & bit) && !pass(bit, [&](const ClipCorner& a, const ClipCorner& b, ClipCorner& v) {
                cut(a, b, v, bit == 1 ? left : right, 0);
                v.code = (a.code & 0xfc) | bit;
            }))
            return nothingLeft();

    // In the band no number is an indefinite: all of the corners are drawn.
    u32* fan = &app->getMemory<u32>(0x7cdbb0);
    const float32x4_t rounder = vdupq_n_f32(12582912.0f);
    for (u32 i = 0; i < count; ++i, fan += 8)
    {
        const ClipCorner& v = *list[i];
        const float inverse = 1.0f / v.w;
        const float depth = nfs::s32(asBits(v.w)) >= 0 && nfs::s32(asBits(v.w)) <= 0x3f800000 ? 1.0f - v.w : 0.0f;
        const float z = offset + scale * depth;
        const float32x4_t place = vld1q_f32(v.place);
        float32x4_t colour = vld1q_f32(v.colour);
        if (surface)
            colour = vminq_f32(vmaxq_f32(vmulq_n_f32(colour, inverse), vdupq_n_f32(0.0f)), vdupq_n_f32(255.0f));
        const float32x2_t st = vmul_n_f32(vget_high_f32(place), inverse);
        good = vandq_u32(good, vcltq_f32(vabsq_f32(colour), vdupq_n_f32(0x1p22f)));
        check(vcombine_f32(st, vset_lane_f32(z, vdup_n_f32(z), 1)));
        vst1_u32(fan, vreinterpret_u32_f32(vget_low_f32(place)));
        fan[2] = asBits(z);
        fan[3] = asBits(v.w);
        const uint16x4_t whole = vmovn_u32(vreinterpretq_u32_f32(vaddq_f32(colour, rounder)));
        fan[4] = vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(whole, whole))), 0);
        fan[5] = 0;
        vst1_u32(fan + 6, vreinterpret_u32_f32(st));
    }
    if (!fits || !allLanes(good))
        return std::nullopt;
    port::driver::drawTriFan(app, count - 2, 0x7cdbb0u);
    return 0;
}
#endif

/* clipPolygonWith as floats, or the emulated FPU's way when the floats would not be the x87's (all it
 * writes is worked out from the corners, which it does not write, so the second run starts afresh).  Its room
 * in the arena and the edges it cuts by belong to the lists still to be drawn, if there are any. */
u32 clipPolygonOf(App* app, const u32* const* corners, const nfs::u8* cornerCodes, nfs::u8 clipCodes)
{
    port::lists::finish();
#if defined(__ARM_NEON)
    if (const std::optional<u32> result = clipPolygonNeon(app, corners, cornerCodes, clipCodes))
        return *result;
#else
    if (const std::optional<u32> result = clipPolygonWith(app, FloatMath(), corners, cornerCodes, clipCodes))
        return *result;
#endif
    return *clipPolygonWith(app, SingleMath(), corners, cornerCodes, clipCodes);
}

/* The first indefinite (either sign) among x, y, depth, w, u, v of the
 * vertices, as or'ed with 0x80000000 it is left; 0 if none. */
nfs::u32 firstIndefinite(std::initializer_list<const nfs::u32*> vertices)
{
    for (const nfs::u32* vertex : vertices)
        for (nfs::u32 field : { 0u, 1u, 2u, 3u, 6u, 7u })
        {
            const nfs::u32 value = vertex[field] | 0x80000000;
            if (value == 0xffc00000)
                return value;
        }
    return 0;
}

/* The vertex records of the game's memory at these addresses. */
inline nfs::u32* vertexWords(nfs::App* app, nfs::u32 address)
{
    return &app->getMemory<nfs::u32>(address);
}

nfs::u32 firstIndefinite(nfs::App* app, std::initializer_list<nfs::u32> vertices)
{
    nfs::u32 found = 0;
    for (nfs::u32 vertex : vertices)
        if (!found)
            found = firstIndefinite({vertexWords(app, vertex)});
    return found;
}

/* 0x4c11b0: a triangle (a, b, c) to the screen.  Nothing when its
 * corners share a clip bit (the byte at +0x14); through the clipper
 * (0x4c2cd0) when one of them has one; otherwise each gets its depth
 * (polygonDepth) and the three go to THRASH_drawtri ([0x9ef974]).  Returns
 * what the code hands back: the shared bits over a's low byte, else the
 * callee's.  The shared-bits answer keeps a's upper bytes: other files return it on as their answer, so it is
 * kept whole. */
/* On vertex records the caller holds (eight words each); `place` is a's address in the game's memory
 * where it has one (it is in the answers), else 0. */
u32 clipTriangleWords(App* app, u32* a, u32* b, u32* c, u32 place)
{
    const nfs::u8 codes[3] = { nfs::u8(a[5]), nfs::u8(b[5]), nfs::u8(c[5]) };

    const nfs::u8 shared = codes[0] & codes[1] & codes[2];
    if (shared)
        return (place & 0xffffff00) | shared;
    const nfs::u8 any = codes[0] | codes[1] | codes[2];
    if (any)
    {
        const u32* const corners[3] = { a, b, c };
        return clipPolygonOf(app, corners, codes, any);
    }
    cornerDepths(app, { a, b, c });
    port::driver::drawTri(app, a, b, c);
    return place;
}

u32 clipTriangleOf(App* app, u32 a, u32 b, u32 c)
{
    return clipTriangleWords(app, vertexWords(app, a), vertexWords(app, b), vertexWords(app, c), a);
}

/* 0x4c12e0: a quad (a, b, c, d) to the screen.  Nothing
 * when the four share a clip bit; THRASH_drawquad ([0x9ef94c]) with their
 * depths when none has one; otherwise triangles a b c and a c d, each skipped
 * when its corners share a bit, clipped when one has one, else drawn with
 * THRASH_drawtri unless a field of a corner is an indefinite.  Returns what
 * the code hands back: the codes it and-ed and or-ed in its low bytes, the
 * indefinite it found, or the last callee's.  The merged answers (the codes over a's upper bytes) are kept whole:
 * other files return them on as their answer.  */
u32 clipQuadWords(App* app, u32* a, u32* b, u32* c, u32* d, u32 place)
{
    const nfs::u8 ca = nfs::u8(a[5]), cb = nfs::u8(b[5]), cc = nfs::u8(c[5]), cd = nfs::u8(d[5]);

    const nfs::u8 three = ca & cb & cc;
    const nfs::u8 all = three & cd;
    if (all)
        return (place & 0xffff0000) | nfs::u32(three) << 8 | all;
    const nfs::u8 anyOfFirst = ca | cb | cc;
    const nfs::u8 any = anyOfFirst | cd;
    if (!any)
    {
        cornerDepths(app, { a, b, c, d });
        port::driver::drawQuad(app, a, b, c, d);
        return place;
    }

    // The first triangle, a b c.
    nfs::u32 firstResult = (place & 0xffff0000) | nfs::u32(three) << 8 | anyOfFirst;
    if (!three)
    {
        if (anyOfFirst)
        {
            const u32* const corners[3] = { a, b, c };
            const nfs::u8 codes[3] = { ca, cb, cc };
            firstResult = clipPolygonOf(app, corners, codes, anyOfFirst);
        }
        else
        {
            cornerDepths(app, { a, b, c });
            firstResult = firstIndefinite({ a, b, c });
            if (!firstResult)
            {
                port::driver::drawTri(app, a, b, c);
                firstResult = place;
            }
        }
    }

    // The second, a c d.
    const nfs::u8 shared = ca & cc & cd;
    if (shared)
        return (firstResult & 0xffff0000) | nfs::u32(cc) << 8 | shared;
    const nfs::u8 anyOfSecond = ca | cc | cd;
    if (anyOfSecond)
    {
        const u32* const corners[3] = { a, c, d };
        const nfs::u8 codes[3] = { ca, cc, cd };
        return clipPolygonOf(app, corners, codes, anyOfSecond);
    }
    cornerDepths(app, { a, c, d });
    if (const nfs::u32 found = firstIndefinite({ a, c, d }))
        return found;
    port::driver::drawTri(app, a, c, d);
    return place;
}

u32 clipQuadOf(App* app, u32 a, u32 b, u32 c, u32 d)
{
    return clipQuadWords(app, vertexWords(app, a), vertexWords(app, b), vertexWords(app, c), vertexWords(app, d),
                         a);
}

/* A corner of 0x4c1aa0's triangle, which carries z at +8 rather than a
 * depth: the depth of 1/z written there as polygonDepth works it out (1/z
 * taken as 65535 for a z of 0) and the clip code's dword at +0x14 cleared. */
void zCornerDepth(nfs::App* app, nfs::u32 vertex, const DepthScale& d)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    const nfs::u32 z = word(vertex + 8);
    // 1/z through a frame slot, a float: a float's quotient is the x87's stored but where it would be
    // under a float's range, of a finite z of 2^126 or more.
    float inverse = asFloat(0x477fff00);
    if ((z & 0x7fffffff) - 0x7e800000u < 0x7f800000u - 0x7e800000u)
        inverse = float(SingleMath().div(1.0, asFloat(z)));
    else if (z & 0x7fffffff)
    {
        inverse = 1.0f / asFloat(z);
    }
    word(vertex + 0x14) = 0;
    app->getMemory<float>(vertex + 8) = depthOf(asBits(inverse), d);
}

/* 0x4c1aa0: a triangle (a, b, c) whose corners carry z, to the
 * screen -- as 0x4c11b0, but each corner drawn gets its depth from 1/z
 * (zCornerDepth), and the clipping goes to 0x4bf790.  Nothing when an
 * x, y, depth, 1/w, u or v of a corner is an indefinite. */
void clipTriangleByZOf(App* app, u32 a, u32 b, u32 c)
{
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    const nfs::u8 codes[3] = { byte(a + 0x14), byte(b + 0x14), byte(c + 0x14) };

    if (codes[0] & codes[1] & codes[2])
        return;
    const nfs::u8 any = codes[0] | codes[1] | codes[2];
    if (any)
    {
        const u32 corners[3] = { a, b, c };
        render::clippedByZ(app, corners, codes, any);
        return;
    }
    const DepthScale d(app);
    const u32 corners[3] = { a, b, c };
    for (const u32 corner : corners)
        zCornerDepth(app, corner, d);
    render::inverseWsHeld(app, corners, 3);
    if (firstIndefinite(app, { a, b, c }))
        return;
    port::driver::drawTri(app, a, b, c);
}

/* 0x4c1e20: a mesh of `count` quads (a car's) to the screen: `vertices`, 0x20 bytes each, and
 * the quads at `quads`, four vertex numbers each.  Nothing when every corner of every quad shares a
 * clip bit; when none has one, every corner gets its depth (polygonDepth, inline) and the mesh goes
 * whole to THRASH_drawquadmesh ([0x9ef930]); otherwise each quad to 0x4c12e0.  Returns what the
 * code hands back: past the quads looked at, the quads drawn, or THRASH's. */
u32 quadMeshOf(App* app, nfs::s32 count, u32 vertices, u32 quads)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    auto corner = [&](nfs::u32 quad, nfs::u32 i) { return vertices + (word(quad + i * 4) << 5); };
    // The codes of the first quad, then of the rest: or and and over all.
    nfs::u8 any = 0;
    nfs::u8 all = 0xff;
    nfs::s32 n = 0;
    do
    {
        const nfs::u32 quad = quads + nfs::u32(n) * 0x10;
        for (nfs::u32 i = 0; i < 4; ++i)
        {
            const nfs::u8 code = byte(corner(quad, i) + 0x14);
            any |= code;
            all &= code;
        }
        ++n;
    } while (n < count);
    if (all)
        return quads + nfs::u32(n) * 0x10;
    if (any)
    {
        nfs::s32 i = 0;
        for (; i < count; ++i)
        {
            const nfs::u32 quad = quads + nfs::u32(i) * 0x10;
            clipQuadOf(app, corner(quad, 0), corner(quad, 1), corner(quad, 2), corner(quad, 3));
        }
        return nfs::u32(i);
    }
    const DepthScale d(app);
    for (nfs::s32 i = 0; i < count; ++i)
    {
        const nfs::u32 quad = quads + nfs::u32(i) * 0x10;
        for (nfs::u32 k = 0; k < 4; ++k)
            polygonDepth(app, corner(quad, k), d);
    }
    port::driver::drawQuadMesh(app, nfs::u32(count), vertices, quads);
    return nfs::u32(count);
}

/* The colours (+0x10) an object's vertices are given on their way to the screen, one after another from `colours` or,
 * with a step of 0, eight times the same there. */
struct ObjectPaint
{
    const u32* colours;
    u32 step;
    bool painted = false;       // they have them
    bool nearestKnown = false;  // and `nearest` is the least z of the vertices, 65535 at the most
    float nearest = 65535.0f;
};

#if defined(__ARM_NEON)
/* One vertex of objectVertexList by itself: moved, projected and given its clip code. */
void objectVertexOne(App* app, const ObjectFrame& f, u32 from, u32 to)
{
    objectProjectChosen(app, f, to, objectMoveChosen(app, f, from, to));
    app->getMemory<nfs::u8>(to + 0x14) = objectClip(app, to);
}

// A vertex's floats objectVerticesByFours takes: a zero, or from 2^-60 up to 2^28.
constexpr u32 kObjectLeast = 0x21800000, kObjectMost = 0x4d800000;
inline bool objectFloatFits(float value)
{
    const u32 magnitude = asBits(value) & 0x7fffffff;
    return magnitude == 0 || (magnitude >= kObjectLeast && magnitude < kObjectMost);
}

/* objectClip's bounds for vectors, those below at 0 or more: what is under one of them is then what is negative or below
 * it. */
struct ClipBounds
{
    int32x4_t yLow, yHigh, xLow, xHigh;
    uint32x4_t far;
};

// The vertices objectVerticesByFours has under way at a time: their places on the screen, four x, four y, z and 1/z.
constexpr u32 kObjectsAtOnce = 64;
struct ObjectPlaces
{
    alignas(16) float at[kObjectsAtOnce * 4];
};

/* objectMove and objectProject of vertices in `steps` of kFours fours, which go side by side, for one alone waits for its
 * own sums; the second step begins `first` vertices after the first, over the rest of it.  Whether they all fit, and the
 * least z of theirs and `nearest`.  By itself, and objectFoursOut too, so that what each goes by stays in registers. */
template <u32 kFours>
[[gnu::noinline]] bool objectFoursMoved(const ObjectFrame& f, const float* from, u32 steps, u32 first, ObjectPlaces& places,
                                        float& nearest)
{
    const float32x2_t m01 = vld1_f32(f.m), m23 = vld1_f32(f.m + 2), m45 = vld1_f32(f.m + 4), m67 = vld1_f32(f.m + 6),
                      m8 = vdup_n_f32(f.m[8]);
    const float32x4_t t0 = vdupq_n_f32(f.t[0]), t1 = vdupq_n_f32(f.t[1]), t2 = vdupq_n_f32(f.t[2]);
    const float32x2_t scale = vset_lane_f32(f.scaleY, vdup_n_f32(f.scaleX), 1);
    const float32x4_t centreX = vdupq_n_f32(f.centreX), centreY = vdupq_n_f32(f.centreY);
    const float32x4_t leastZ = vdupq_n_f32(kLeastZ);
    uint32x4_t most = vdupq_n_u32(0), least = vdupq_n_u32(~0u);
    float32x4_t near = vdupq_n_f32(nearest);
    float* to = places.at;
    for (; steps != 0; --steps, from += 3 * std::size_t(first), first = 4 * kFours, to += 16 * kFours)
    {
        float32x4x3_t v[kFours];
        float32x4_t x[kFours], y[kFours], z[kFours], inverse[kFours];
        for (u32 h = 0; h < kFours; ++h)
            v[h] = vld3q_f32(from + 12 * h);
        for (u32 h = 0; h < kFours; ++h)
        {
            z[h] = vaddq_f32(vmulq_lane_f32(v[h].val[0], m23, 0), vmulq_lane_f32(v[h].val[1], m45, 1));
            x[h] = vaddq_f32(vmulq_lane_f32(v[h].val[0], m01, 0), vmulq_lane_f32(v[h].val[1], m23, 1));
            y[h] = vaddq_f32(vmulq_lane_f32(v[h].val[0], m01, 1), vmulq_lane_f32(v[h].val[1], m45, 0));
        }
        for (u32 h = 0; h < kFours; ++h)
        {
            z[h] = vaddq_f32(vaddq_f32(z[h], vmulq_lane_f32(v[h].val[2], m8, 0)), t2);
            x[h] = vaddq_f32(vaddq_f32(x[h], vmulq_lane_f32(v[h].val[2], m67, 0)), t0);
            y[h] = vaddq_f32(vaddq_f32(y[h], vmulq_lane_f32(v[h].val[2], m67, 1)), t1);
        }
        /* Whether they fit, by the largest and the least of all their floats, the least less one: a zero is then the
         * largest there is and passes. */
        for (u32 h = 0; h < kFours; ++h)
            for (const float32x4_t& values : v[h].val)
            {
                const uint32x4_t magnitude = vreinterpretq_u32_f32(vabsq_f32(values));
                most = vmaxq_u32(most, magnitude);
                least = vminq_u32(least, vsubq_u32(magnitude, vdupq_n_u32(1)));
            }
        for (u32 h = 0; h < kFours; ++h)
        {
            // offCameraPlane
            const float32x4_t off = vbslq_f32(vdupq_n_u32(0x80000000), z[h], leastZ);
            z[h] = vbslq_f32(vcaltq_f32(z[h], leastZ), off, z[h]);
            inverse[h] = reciprocals(z[h]);
            near = vminq_f32(near, z[h]);
        }
        for (u32 h = 0; h < kFours; ++h)
        {
            x[h] = vaddq_f32(vmulq_f32(vmulq_lane_f32(inverse[h], scale, 0), x[h]), centreX);
            y[h] = vaddq_f32(vmulq_f32(vmulq_lane_f32(inverse[h], scale, 1), y[h]), centreY);
        }
        for (u32 h = 0; h < kFours; ++h)
        {
            vst1q_f32(to + 16 * h, x[h]);
            vst1q_f32(to + 16 * h + 4, y[h]);
            vst1q_f32(to + 16 * h + 8, z[h]);
            vst1q_f32(to + 16 * h + 12, inverse[h]);
        }
    }
    const float32x2_t two = vpmin_f32(vget_low_f32(near), vget_high_f32(near));
    nearest = vget_lane_f32(vpmin_f32(two, two), 0);
    return allLanes(vandq_u32(vcltq_u32(most, vdupq_n_u32(kObjectMost)), vcgeq_u32(least, vdupq_n_u32(kObjectLeast - 1))));
}

/* objectClip of objectFoursMoved's places, four fours of floats for four vertices, and each to its own 0x20 bytes from
 * `to` on, with its colour from `colours` where there are any. */
template <u32 kFours, bool kPaint>
[[gnu::noinline]] void objectFoursOut(const ClipBounds& bounds, const ObjectPlaces& places, u32 steps, u32 first,
                                      const u32* colours, u32 colourStep, nfs::u8* to)
{
    const ClipBounds b = bounds;
    const float* from = places.at;
    for (; steps != 0; --steps, first = 4 * kFours, from += 16 * kFours)
    {
        uint16x4_t codes[kFours], behind[kFours];
        for (u32 h = 0; h < kFours; ++h)
        {
            const float32x4_t x = vld1q_f32(from + 16 * h), y = vld1q_f32(from + 16 * h + 4),
                              z = vld1q_f32(from + 16 * h + 8), inverse = vld1q_f32(from + 16 * h + 12);
            const int32x4_t across = vreinterpretq_s32_f32(x), down = vreinterpretq_s32_f32(y);
            // Bit 0 off the left, bit 1 the right, bit 2 below, bit 3 above, and what is over them is let go.
            const uint32x4_t sideways = vsliq_n_u32(vcltq_s32(across, b.xLow), vcgtq_s32(across, b.xHigh), 1);
            const uint32x4_t upright = vsliq_n_u32(vcgtq_s32(down, b.yHigh), vcltq_s32(down, b.yLow), 1);
            codes[h] = vmovn_u32(vsliq_n_u32(sideways, upright, 2));
            behind[h] = vmovn_u32(vcgeq_u32(vreinterpretq_u32_f32(inverse), b.far));  // or its sign is set

            const float32x4x2_t xy = vzipq_f32(x, y), zw = vzipq_f32(z, inverse);
            const auto put = [to, h](u32 k, float32x2_t place, float32x2_t depth) {
                vst1q_f32(reinterpret_cast<float*>(to + 0x20 * (4 * h + k)), vcombine_f32(place, depth));
            };
            put(0, vget_low_f32(xy.val[0]), vget_low_f32(zw.val[0]));
            put(1, vget_high_f32(xy.val[0]), vget_high_f32(zw.val[0]));
            put(2, vget_low_f32(xy.val[1]), vget_low_f32(zw.val[1]));
            put(3, vget_high_f32(xy.val[1]), vget_high_f32(zw.val[1]));
        }
        const auto bytes = [](const uint16x4_t (&of)[kFours]) { return vmovn_u16(vcombine_u16(of[0], of[kFours - 1])); };
        const uint8x8_t all = vbsl_u8(bytes(behind), vdup_n_u8(0x10), vand_u8(bytes(codes), vdup_n_u8(0xf)));
        const nfs::u64 clip = vget_lane_u64(vreinterpret_u64_u8(all), 0);
        for (u32 k = 0; k < 4 * kFours; ++k)
        {
            if (kPaint)
                std::memcpy(to + 0x20 * k + 0x10, colours + k, sizeof *colours);
            to[0x20 * k + 0x14] = nfs::u8(clip >> 8 * k);
        }
        to += 0x20 * std::size_t(first);
        if (kPaint)
            colours += std::size_t(first) * colourStep;
    }
}

/* objectVertexList in NEON, `paint`'s colours with it where there is one: the same operations in the same order, each a
 * float's to nearest (no fused multiply-add: vmulq then vaddq, as -ffp-contract=off keeps the scalar one), so the same
 * bits where a vertex's three are 0 or 2^-60 and more and under 2^28, and the matrix's nine not over 2^10, in the band
 * with the rest of the frame.  A moved coordinate is then under 2^41 and a whole multiple of 2^-123, never a denormal;
 * z is 2^-10 or more from 0 (offCameraPlane); a projected one, if it comes to a denormal or to nothing, is lost in the
 * centre's sum, a centre of 2^-40 or more, on the x87 too.  A vertex that does not fit is done again by itself: `one`
 * does that of a number.  Some are done twice, for whole fours.  False, and nothing done, where there are under four,
 * where the vertices written could be among those read, or over the matrix or the position (none the game has, but the
 * scalar one's order is then what counts), or for another frame. */
template <typename One>
bool objectVerticesByFours(App* app, const ObjectFrame& f, i32 count, u32 in, u32 out, ObjectPaint* paint, const One& one)
{
    const nfs::u64 outEnd = nfs::u64(out) + 0x20ull * nfs::u64(count);
    auto overlaps = [&](u32 from, nfs::u64 size) { return nfs::u64(from) < outEnd && nfs::u64(out) < from + size; };
    auto overlapsOut = [&](const float* from, std::uintptr_t size) {
        return overlapping(&app->getMemory<nfs::u8>(out), std::uintptr_t(0x20) * std::uintptr_t(count), from, size);
    };
    // The clip bounds (0x7d34f8..0x7d350f) are read once for all here, where objectClip reads them after each
    // vertex: so the vertices written must not reach them either.
    if (count < 4 || !f.inBand || overlaps(in, 0xcull * nfs::u64(count)) || overlapsOut(f.m, 36) || overlapsOut(f.t, 12)
        || overlaps(0x7d34f8, 0x18))
        return false;
    bool fits = true;
    for (int k = 0; k < 9; ++k)
        fits = fits && std::fabs(f.m[k]) <= 0x1p10f;
    for (int k = 0; k < 3; ++k)
        fits = fits && std::fabs(f.t[k]) <= 0x1p40f;
    auto bound = [app](u32 address) { return nfs::s32(app->getMemory<u32>(address)); };
    const nfs::s32 far = bound(0x7d34f8), yLow = std::max(bound(0x7d3504), 0), yHigh = bound(0x7d3500),
                   xLow = std::max(bound(0x7d34fc), 0), xHigh = bound(0x7d350c);
    if (!fits || far < 0 || yLow > yHigh || xLow > xHigh)
        return false;
    const ClipBounds bounds = { vdupq_n_s32(yLow), vdupq_n_s32(yHigh), vdupq_n_s32(xLow), vdupq_n_s32(xHigh),
                                vdupq_n_u32(u32(far)) };
    const float* const from = &app->getMemory<float>(in);
    nfs::u8* const to = &app->getMemory<nfs::u8>(out);
#if defined(__aarch64__)
    const bool two = count >= 8;
#else
    // 32-bit ARM has half the registers: two fours side by side would go to and fro over the stack.
    constexpr bool two = false;
#endif
    const u32 step = two ? 8 : 4;
    ObjectPlaces places;
    float nearest = 65535.0f;
    for (u32 at = 0, end = 0; end < u32(count); at = end)
    {
        /* Whole steps to the end, the first lying over the second as far as they are more than what is left; a single
         * one, over what is done. */
        const u32 left = u32(count) - at, steps = std::min((left + step - 1) / step, kObjectsAtOnce / step);
        const u32 first = steps == 1 ? step : std::min(left - (steps - 1) * step, step);
        if (left < step)
            at = u32(count) - step;
        end = at + (steps - 1) * step + first;
        const bool good = two ? objectFoursMoved<2>(f, from + 3 * at, steps, first, places, nearest)
                              : objectFoursMoved<1>(f, from + 3 * at, steps, first, places, nearest);
        const u32* const colours = paint ? paint->colours + std::size_t(paint->step) * at : nullptr;
        const auto put = two ? (paint ? &objectFoursOut<2, true> : &objectFoursOut<2, false>)
                             : (paint ? &objectFoursOut<1, true> : &objectFoursOut<1, false>);
        put(bounds, places, steps, first, colours, paint ? paint->step : 0, to + 0x20 * std::size_t(at));
        for (u32 k = at; k < end && !good; ++k)
            if (!std::all_of(from + 3 * k, from + 3 * k + 3, objectFloatFits))
                one(k);
        fits = fits && good;
    }
    if (paint)
    {
        paint->painted = true;
        paint->nearestKnown = fits;
        paint->nearest = nearest;
    }
    for (u32 k = 0; k < u32(count) && exactCheck(); ++k)
    {
        nfs::u8 quick[0x15];
        std::memcpy(quick, to + 0x20 * k, sizeof quick);
        one(k);
        exactCount("object", std::memcmp(quick, to + 0x20 * k, sizeof quick) == 0);
    }
    return true;
}
#endif

/* objectVertexList, in NEON, each vertex as floats where they are the x87's; `paint`'s colours with it, if it says so
 * then. */
void objectVerticesExactly(App* app, i32 count, u32 in, const float* matrix, const float* position, u32 out,
                           [[maybe_unused]] ObjectPaint* paint = nullptr)
{
#if defined(__ARM_NEON)
    const ObjectFrame f(app, matrix, position);
    const auto one = [&](u32 k) { objectVertexOne(app, f, in + 0xc * k, out + 0x20 * k); };
    if (objectVerticesByFours(app, f, count, in, out, paint, one))
        return;
#endif
    objectVertexList(app, count, in, matrix, position, out);
}

/* objectVerticesExactly, and each vertex given its colour from the list at `colours`. */
void objectVerticesPainted(App* app, i32 count, u32 in, const float* matrix, const float* position, u32 colours, u32 out)
{
    ObjectPaint paint = { &app->getMemory<const u32>(colours), 1 };
    const bool apart = !overlapping(paint.colours, std::uintptr_t(4) * std::uintptr_t(count),
                                    &app->getMemory<nfs::u8>(out), std::uintptr_t(0x20) * std::uintptr_t(count));
    objectVerticesExactly(app, count, in, matrix, position, out, apart ? &paint : nullptr);
    if (!paint.painted)
        for (u32 k = 0; k < u32(count); ++k)
            app->getMemory<u32>(out + 0x20 * k + 0x10) = app->getMemory<u32>(colours + 4 * k);
}

}  // namespace

/* The core of 0x4c1e20 as C++ for the menus' code (native_vertices.h): the mesh clipped and drawn. */
u32 quadMeshDrawn(App* app, nfs::s32 count, u32 vertices, u32 quads)
{
    return quadMeshOf(app, count, vertices, quads);
}

/* 0x4bf4c0's work: objectVerticesExactly of `count` vertices at `in` by
 * `matrix` and `position` into `out`, as floats at single precision to nearest; nothing for a
 * count under 1. */
void objectVerticesBy(App* app, i32 count, u32 in, const float* matrix, const float* position, u32 out)
{
    if (count > 0)
        objectVerticesExactly(app, count, in, matrix, position, out);
}

void objectVerticesOf(App* app, i32 count, u32 in, u32 matrix, u32 position, u32 out)
{
    objectVerticesBy(app, count, in, vec::floats(app, matrix), vec::floats(app, position), out);
}

/* 0x4e03b0's work: rotateVectorList of `count` vectors at `in` by `matrix` into `out`, at the
 * game's single precision to nearest: each vector as floats where they are the
 * x87's, in place as well. */
void vec::turn(i32 count, const float* in, const float* matrix, float* out)
{
    rotateVectorList(count, in, matrix, out);
}

void turnVectorsBy(App* app, i32 count, u32 in, const float* matrix, u32 out)
{
    vec::turn(count, vec::floats(app, in), matrix, vec::floats(app, out));
}

void turnVectors(App* app, i32 count, u32 in, u32 matrix, u32 out)
{
    turnVectorsBy(app, count, in, vec::floats(app, matrix), out);
}

namespace
{

/* 0x4e0210: dot products, out[i] = v[i] . d.
 *   count; the vectors, 12 bytes each; d; out, a float each
 * Called with long lists: a twenty-fifth of a race's game thread (2026-10-03). */
/* Each vector as floats when it and d are inBand (a sum of products of two: the x87's bits), the
 * emulated FPU's way otherwise.  d is read again for each, as the code reads it; when the floats
 * written run over it, every vector goes the FPU's way. */
template <typename Math>
inline float dotProduct(const Math& math, float v0, float v1, float v2, const float* w)
{
    return float(math.add(math.add(math.mul(v0, w[0]), math.mul(v1, w[1])), math.mul(v2, w[2])));
}

void dotProductList(i32 count, const float* in, const float* w, float* out)
{
    bool dInBand = !overlapping(out, count > 0 ? std::uintptr_t(count) * 4 : 0, w, 12)
                   && inBand(w[0]) && inBand(w[1]) && inBand(w[2]);
    for (i32 k = 0; k < count; ++k, in += 3, ++out)
    {
        const float v0 = in[0], v1 = in[1], v2 = in[2];
        *out = dInBand && inBand(v0) && inBand(v1) && inBand(v2)
                   ? dotProduct(FloatMath(), v0, v1, v2, w)
                   : dotProduct(SingleMath(), v0, v1, v2, w);
    }
}

}  // namespace

/* 0x4e0210's work: dotProductList of `count` vectors at `in` with `d` into `out`, at the game's
 * single precision to nearest. */
void vec::dots(i32 count, const float* in, const float* d, float* out)
{
    if (nfs::ExtendedMode::s_on)
    {
        for (i32 k = 0; k < count; ++k)
            out[k] = dotProduct(RaceMath(), in[3 * k], in[3 * k + 1], in[3 * k + 2], d);
        return;
    }
    dotProductList(count, in, d, out);
}

void dotProductsOf(App* app, i32 count, u32 in, u32 d, u32 out)
{
    vec::dots(count, vec::floats(app, in), vec::floats(app, d), vec::floats(app, out));
}

/* 0x4e0280: c = a b, 3x3 matrices of floats, row by row.
 *   a; b; c
 * c may be a or b: the original copies whichever it is to its frame first, and
 * leaves a or b pointing at the copy.  Here everything is read before
 * anything is written; the arithmetic is the emulated FPU's (SingleMath), so
 * nothing runs twice. */
void vec::multiply(const float* a, const float* b, float* c)
{
    // As floats where all eighteen are inBand: the x87's bits.
#if defined(__ARM_NEON)
    const Rows by(b);
    const Rows of(a);
    const float32x4_t first = by.turned(of.first), second = by.turned(of.second), third = by.turned(of.third);
    if (!nfs::ExtendedMode::s_on && allLanes(vandq_u32(by.bands, of.bands))) [[likely]]
    {
        vst1q_f32(c, first);  // the fourth lane written over by the next
        vst1q_f32(c + 3, second);
        storeThree(c + 6, third);
        return;
    }
#endif
    if (!nfs::ExtendedMode::s_on && allInBand(a, 9) && allInBand(b, 9))
    {
        float product[9];
        for (int i = 0; i < 9; i += 3)
            for (int j = 0; j < 3; ++j)
                product[i + j] = a[i] * b[j] + a[i + 1] * b[3 + j] + a[i + 2] * b[6 + j];
        std::memcpy(c, product, sizeof product);
        return;
    }
    atRacePrecision([&](const auto& M) {
        float left[9], right[9];
        std::memcpy(left, a, sizeof left);
        std::memcpy(right, b, sizeof right);
        float product[9];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                product[i * 3 + j] = float(M.add(M.add(M.mul(left[i * 3], right[j]), M.mul(left[i * 3 + 1], right[3 + j])),
                                                  M.mul(left[i * 3 + 2], right[6 + j])));
        std::memcpy(c, product, sizeof product);
    });
}

void multiplyMatrix(App* app, u32 a, u32 b, u32 c)
{
    vec::multiply(&app->getMemory<float>(a), &app->getMemory<float>(b), &app->getMemory<float>(c));
}

/* 0x4e0110: the order of its moves is what lets `to` be `from`. */
void vec::transpose(const float* from, float* to)
{
    to[0] = from[0];
    to[4] = from[4];
    to[8] = from[8];
    const float a = from[3], aBack = from[1];
    to[1] = a;
    to[3] = aBack;
    const float b = from[6], bBack = from[2];
    to[2] = b;
    to[6] = bBack;
    const float c = from[7], cBack = from[5];
    to[5] = c;
    to[7] = cBack;
}

/* 0x4e0430: points turned by a 3x3 matrix and moved.
 *   count; the points in; the matrix; the move;
 *   [esp+4]  the points out, 12 bytes each (it returns with ret 4)
 * A point's three are read before it is written, so it works in place; the
 * move is added to what was stored, as floats.  SingleMath, as for a
 * multiplied matrix: out may be in. */
void vec::transform(i32 count, const float* in, const float* matrix, const float* move, float* out)
{
    /* As floats while the matrix, the move and the point are inBand (the x87's bits: a turned coordinate is a float
     * already, the move a float's sum with it); from the first point that is not, as below. */
    const std::uintptr_t size = count > 0 ? std::uintptr_t(count) * 0xc : 0;
#if defined(__ARM_NEON)
    if (!nfs::ExtendedMode::s_on && !overlapping(out, size, matrix, 36) && !overlapping(out, size, move, 12))
    {
        const PointTurn turn(matrix, move);
        while (count > 0 && turn.quick(in, out))
            --count, in += 3, out += 3;
        if (count <= 0)
            return;
    }
#endif
    if (!nfs::ExtendedMode::s_on && allInBand(matrix, 9) && allInBand(move, 3) && !overlapping(out, size, matrix, 36)
        && !overlapping(out, size, move, 12))
    {
        const float m0 = matrix[0], m1 = matrix[1], m2 = matrix[2], m3 = matrix[3], m4 = matrix[4], m5 = matrix[5],
                    m6 = matrix[6], m7 = matrix[7], m8 = matrix[8];
        const float t0 = move[0], t1 = move[1], t2 = move[2];
        for (; count > 0 && allInBand(in, 3); --count, in += 3, out += 3)
        {
            const float v0 = in[0], v1 = in[1], v2 = in[2];
            out[0] = v0 * m0 + v1 * m3 + v2 * m6 + t0;
            out[1] = v0 * m1 + v1 * m4 + v2 * m7 + t1;
            out[2] = v0 * m2 + v1 * m5 + v2 * m8 + t2;
        }
        if (count <= 0)
            return;
    }
    atRacePrecision([&](const auto& M) {
        for (i32 k = 0; k < count; ++k)
        {
            const float* v = in;
            const float v0 = v[0], v1 = v[1], v2 = v[2];
            const float* m = matrix;
            const float x = float(M.add(M.add(M.mul(v0, m[0]), M.mul(v1, m[3])), M.mul(v2, m[6])));
            const float y = float(M.add(M.add(M.mul(v0, m[1]), M.mul(v1, m[4])), M.mul(v2, m[7])));
            const float z = float(M.add(M.add(M.mul(v0, m[2]), M.mul(v1, m[5])), M.mul(v2, m[8])));
            float* o = out;
            o[0] = x;
            o[1] = y;
            o[2] = z;
            const float* t = move;
            const float t0 = t[0], t1 = t[1], t2 = t[2];
            const float x2 = float(M.add(o[0], t0));
            const float y2 = float(M.add(o[1], t1));
            const float z2 = float(M.add(o[2], t2));
            o[0] = x2;
            o[1] = y2;
            o[2] = z2;
            in += 3;
            out += 3;
        }
    });
}

void transformPointList(App* app, i32 count, u32 in, u32 matrix, u32 move, u32 out)
{
    vec::transform(count, &app->getMemory<float>(in), &app->getMemory<float>(matrix), &app->getMemory<float>(move),
                   &app->getMemory<float>(out));
}

/* 0x4c79a0: the frame's polygons as one list, from the depth buckets, its head and tail to
 * `list`; `deep` whether the 2000 far buckets count too.
 * Each bucket is a head and a tail (0x7d575c, 8 bytes each): the 256 near ones
 * from the second on, then, asked, the 2000 below 0x7d9dd4 from the top down,
 * each non-empty one hung on the tail so far (its first dword the next).
 * With [0x7a3a60] clear the list is the empty one 0x4bbe70 makes. */
void gatherBuckets(App* app, u32 deep, u32* list)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    nfs::u32 head = 0, tail = 0;
    if (word(0x7a3a60) != 0)
    {
        head = word(0x7d575c);
        tail = word(0x7d5760);
        auto take = [&](nfs::u32 bucket) {
            if (head == 0)
            {
                head = word(bucket);
                tail = word(bucket + 4);
            }
            else if (const nfs::u32 first = word(bucket))
            {
                app->getMemory<u32>(tail) = first;
                tail = word(bucket + 4);
            }
        };
        // `count` buckets, the next one `step` bytes on: most have nothing, which is asked of eight at once.
        const auto takeAll = [&](nfs::u32 bucket, nfs::s32 step, nfs::u32 count) __attribute__((always_inline)) {
            for (; count % 8 != 0; --count, bucket += nfs::u32(step))
                take(bucket);
            for (; count != 0; count -= 8)
            {
                const nfs::u8* const heads = &app->getMemory<nfs::u8>(bucket);
                const auto headOf = [heads, step](int i) {
                    nfs::u32 value;
                    std::memcpy(&value, heads + i * step, sizeof value);
                    return value;
                };
                if ((headOf(0) | headOf(1) | headOf(2) | headOf(3) | headOf(4) | headOf(5) | headOf(6) | headOf(7)) == 0)
                {
                    if (head == 0)
                        tail = word(bucket + nfs::u32(step) * 7 + 4);  // as `take` has it from the last of them
                    bucket += nfs::u32(step) * 8;
                }
                else
                    for (int i = 0; i < 8; ++i, bucket += nfs::u32(step))
                        take(bucket);
            }
        };
        takeAll(0x7d5764, 8, 0xff);
        if (deep)
            takeAll(0x7d9dd4, -8, 0x7d0);
    }
    list[0] = head;
    list[1] = tail;
}

namespace
{

constexpr u32 kFarthestZ = 0x477fff00;  // 65535.0f, where the nearest z starts

/* 0x49d9d0's work: `count` vertices of an object from `in` into view space
 * and onto the screen at `out` (objectVertexList by `matrix` and `position`),
 * each given `colour` (+0x10), and the bits of the nearest z of them, from
 * 65535 down (a NaN z taken too, as fcomp's "not above or equal" takes it). */
u32 colourObjectNearest(App* app, i32 count, u32 in, u32 matrix, u32 position, u32 out, u32 colour)
{
    const u32 same[8] = { colour, colour, colour, colour, colour, colour, colour, colour };
    ObjectPaint paint = { same, 0 };
    if (count > 0)
        objectVerticesExactly(app, count, in, vec::floats(app, matrix), vec::floats(app, position), out, &paint);
    if (paint.nearestKnown)
        return asBits(paint.nearest);
    u32 nearest = kFarthestZ;
    for (i32 k = 0; k < count; ++k)
    {
        const u32 vertex = out + u32(k) * 0x20;
        app->getMemory<u32>(vertex + 0x10) = colour;
        const double z = app->getMemory<float>(vertex + 8);
        if (!(z >= double(asFloat(nearest))))
            nearest = app->getMemory<u32>(vertex + 8);
    }
    return nearest;
}

/* idiv as the game's code does it: the 64-bit dividend over a signed dword, on arm64,
 * where a zero divisor gives a quotient of 0 and leaves the dividend over. */
void signedDivide(nfs::s64 dividend, nfs::s32 divisor, nfs::u32& quotient, nfs::u32& remainder)
{
    if (divisor == 0)
    {
        quotient = 0;
        remainder = nfs::u32(dividend);
        return;
    }
    quotient = nfs::u32(nfs::u64(dividend / divisor));
    remainder = nfs::u32(dividend % divisor);
}

#if defined(__ARM_NEON)
/* Four of a piece's polygons as trackRecordsOf looks at them, side by side. */
struct FourPolygons
{
    uint64x2_t places[4][2];  // the corners a, b, c, d on the screen: x, y of two polygons each
    uint32x4_t codes[4];      // the words that begin with their clip codes
    uint32x4_t flags;         // the words that begin with the polygons' flags
    uint32x4_t depths;        // corner a's
};

// The polygon at `polygon` as the `k`th of them, with its corners' records from `records` on.
template <int k>
[[gnu::always_inline]] inline void lookAt(FourPolygons& four, const nfs::u8* records, const nfs::u8* polygon)
{
    const auto word = [](const nfs::u8* at) { return reinterpret_cast<const nfs::u32*>(at); };
    for (int i = 0; i < 4; ++i)
    {
        nfs::s16 number;
        std::memcpy(&number, polygon + 2 * i, sizeof number);
        const nfs::u8* const corner = records + std::ptrdiff_t(number) * 0x20;
        const auto place = reinterpret_cast<const nfs::u64*>(corner);
        uint64x2_t& two = four.places[i][k / 2];
        two = k % 2 == 0 ? vcombine_u64(vld1_u64(place), vcreate_u64(0)) : vld1q_lane_u64(place, two, 1);
        four.codes[i] = vld1q_lane_u32(word(corner + 0x14), four.codes[i], k);
        if (i == 0)
            four.depths = vld1q_lane_u32(word(corner + 8), four.depths, k);
    }
    four.flags = vld1q_lane_u32(word(polygon + 0xc), four.flags, k);
}

/* Which of four polygons in a row trackRecordsOf drops, a byte of the low word for each, and of the high word which are
 * to be asked for one by one.  An in-order core waits for every answer it is to go by, and most of the polygons are
 * dropped: one answer is waited for in place of some sixteen.
 * Which way a triangle faces is the x87's answer, which rounds a product to a float's digits too: only its range is
 * wider, and those that may need that are the ones to be asked for; and, `fromInside`, those nearer than the near plane
 * all over (nearAndSeen). */
[[gnu::always_inline]] inline nfs::u64 droppedOfFour(const nfs::u8* records, const nfs::u8* polygon,
                                                     nfs::u32 farthest, nfs::u32 flipped, bool fromInside)
{
    FourPolygons four;
    four.codes[0] = four.codes[1] = four.codes[2] = four.codes[3] = four.flags = four.depths = vdupq_n_u32(0);
    lookAt<0>(four, records, polygon);
    lookAt<1>(four, records, polygon + 0xe);
    lookAt<2>(four, records, polygon + 0x1c);
    lookAt<3>(four, records, polygon + 0x2a);

    float32x4x2_t at[4];
    for (int i = 0; i < 4; ++i)
        at[i] = vuzpq_f32(vreinterpretq_f32_u64(four.places[i][0]), vreinterpretq_f32_u64(four.places[i][1]));
    // crossProducts of the four polygons' triangles a, b, c: `one` and `two`.
    const auto products = [&at](int a, int b, int c) {
        return float32x4x2_t{ { vmulq_f32(vsubq_f32(at[c].val[1], at[b].val[1]),
                                          vsubq_f32(at[a].val[0], at[b].val[0])),
                                vmulq_f32(vsubq_f32(at[a].val[1], at[b].val[1]),
                                          vsubq_f32(at[c].val[0], at[b].val[0])) } };
    };
    const float32x4x2_t first = products(0, 1, 2), second = products(0, 2, 3);
    const uint32x4_t flip = vdupq_n_u32(0u - flipped);
    const uint32x4_t away = vandq_u32(veorq_u32(vcgtq_f32(first.val[0], first.val[1]), flip),
                                      veorq_u32(vcgtq_f32(second.val[0], second.val[1]), flip));
    /* Not so where one of the products is an infinity or no number: their sum is one too.  Nor is every one in a
     * float's range but with places of 2^-40 or more, whose differences are 0 or no less than 2^-63. */
    const float32x4_t sum = vaddq_f32(vaddq_f32(first.val[0], first.val[1]), vaddq_f32(second.val[0], second.val[1]));
    uint32x4_t numbers = vcaltq_f32(sum, vdupq_n_f32(0x1p100f));
    for (const float32x4x2_t& corner : at)
        for (const float32x4_t& places : corner.val)
            numbers = vandq_u32(numbers, vcageq_f32(places, vdupq_n_f32(0x1p-40f)));

    const uint32x4_t (&codes)[4] = four.codes;
    const uint32x4_t shared = vandq_u32(vandq_u32(codes[0], codes[1]), vandq_u32(codes[2], codes[3]));
    const uint32x4_t any =
        vorrq_u32(vorrq_u32(vorrq_u32(codes[0], codes[1]), vorrq_u32(codes[2], codes[3])), four.flags);
    const uint32x4_t unasked = vtstq_u32(any, vdupq_n_u32(0x10));
    // Past the far plane, as integers: z is above 0 there, and no more than an infinity.
    const int32x4_t depths = vreinterpretq_s32_u32(four.depths);
    const uint32x4_t past = vandq_u32(vcgtq_s32(depths, vdupq_n_s32(nfs::s32(farthest))),
                                      vcleq_s32(depths, vdupq_n_s32(0x7f800000)));
    const uint32x4_t nearer = vtstq_u32(shared, vdupq_n_u32(fromInside ? 0x10 : 0));
    const uint32x4_t out = vorrq_u32(vbicq_u32(vtstq_u32(shared, vdupq_n_u32(0xff)), nearer), past);
    const uint32x4_t dropped = vorrq_u32(out, vandq_u32(vbicq_u32(away, unasked), numbers));
    const uint32x4_t known = vbicq_u32(vorrq_u32(vorrq_u32(out, unasked), numbers), nearer);
    const uint8x8_t both = vmovn_u16(vcombine_u16(vmovn_u32(dropped), vmovn_u32(vmvnq_u32(known))));
    return vget_lane_u64(vreinterpret_u64_u8(both), 0);
}
#endif

/* 0x41b300: one piece of track's polygons -- four corners each -- as records
 * for the frame's polygon list, rather than drawn at once (0x41ae90).
 *   the vertex records, 0x20 bytes each; the row and the column of the piece: its
 *   polygon count at 0x571370 + row*0x5c0 + column*4, the polygons, 14 bytes
 *   each, 0x2c further on; [esp+4]  the list's tail; [esp+8]  its head
 * The records go one after another from Render_GetTm's buffer (0x4bbe40,
 * committed by 0x4bbde0), 0x20 bytes: the next record, kind words at +4 and
 * +6 (bits 4 from the polygon's flag 1, 8 for a near one when [0x7a3a58] & 6
 * and [0x6fbc48] are set, 1 for a texture with bit 2 at +0x28), the four
 * corners at +8 to +0x14, the texture record at +0x18 (animated ones step by
 * the race clock), and with bit 1 the mean depth at +0x1c.  A polygon is
 * dropped when its first corner is past the far plane, when its corners share
 * a clip bit, or when both its triangles face away (not when it is two-sided or
 * a corner is behind the view).  Returns how many records were written.
 * port: `fromInside`, for a view from inside the car: nearPieceDrawn's mark. */
u32 trackRecordsOf(App* app, u32 records, u32 pieceRow, u32 pieceColumn, u32 tailArgument,
                   u32 headArgument, bool fromInside)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    const nfs::u32 piece = pieceRow * 0x5c0 + 0x571370;
    const nfs::u32 count = word(piece + pieceColumn * 4);

    // The buffer's start, and the list's tail.
    u32 first = 0, tailSlot = 0;
    arenaHereTo(app, first);
    nfs::u32 cursor = first;
    nfs::u32 written = 0;
    const nfs::u32 textures = word(0x552df4);
    // What most of the polygons are dropped by, asked once for all of them: nothing here writes it.
    const nfs::u32 farthest = word(word(0x5dd830) + 0x30), flipped = word(0x554e4c);
    const bool depthsAsBits = nfs::s32(farthest) > 0 && farthest <= 0x7f800000;
    const bool nearMarked = (byte(0x7a3a58) & 6) && gameSettings(app).nearPolygons != 0;
    nfs::u8* const memory = app->memoryBase();
    struct Seen  // a corner as it is on the screen
    {
        float x, y;
        nfs::u32 z;
    };

    // The record of a polygon's `i`th corner.
    const auto cornerOf = [&](nfs::u32 polygon, nfs::u32 i) {
        return records + (nfs::u32(nfs::s32(app->getMemory<nfs::s16>(polygon + 2 * i))) << 5);
    };
    const auto dropped = [&](nfs::u32 polygon) {
        const nfs::u32 v0 = cornerOf(polygon, 0), v1 = cornerOf(polygon, 1), v2 = cornerOf(polygon, 2),
                       v3 = cornerOf(polygon, 3);
        const nfs::u8 flags = memory[polygon + 0xc];
        const nfs::u32 c0 = memory[v0 + 0x14], c1 = memory[v1 + 0x14], c2 = memory[v2 + 0x14], c3 = memory[v3 + 0x14];
        const nfs::u32 shared = c3 & c0 & c1 & c2;
        if (shared && !(fromInside && nearAndSeen(app, shared, { v0, v1, v2, v3 })))
            return true;
        const auto seen = [memory](nfs::u32 vertex) {
            Seen corner;
            std::memcpy(&corner, memory + vertex, sizeof corner);
            return corner;
        };
        const Seen a = seen(v0);
        // Whether z is past the far plane; as integers where that is above 0, which an in-order core need not wait for.
        if (depthsAsBits ? nfs::s32(a.z) > nfs::s32(farthest) && a.z <= 0x7f800000 : asFloat(a.z) > asFloat(farthest))
            return true;
        if ((flags & 0x10) || ((c0 | c1 | c2 | c3) & 0x10))
            return false;
        // Whether a triangle faces away: `two` under `one`, or either no number.
        const auto back = [flipped](const Seen& first, const Seen& second, const Seen& third) {
            const CrossProducts p = crossProducts(third.y, second.y, first.x, second.x, first.y, second.y, third.x,
                                                  second.x);
            return ((p.two >= p.one ? 0u : 1u) ^ flipped) != 0;
        };
        const Seen c = seen(v2);
        return back(a, seen(v1), c) && back(a, c, seen(v3));
    };

    const auto recordOf = [&](nfs::u32 polygon) __attribute__((always_inline)) {
        const nfs::u32 v0 = cornerOf(polygon, 0), v1 = cornerOf(polygon, 1), v2 = cornerOf(polygon, 2),
                       v3 = cornerOf(polygon, 3);
        const nfs::u8 flags = memory[polygon + 0xc];
        nfs::u8 bits = nfs::u8((flags & 1) << 2);
        const auto depthSum = [&]() {
            return M.mul(M.add(M.add(M.add(floatAt(v0 + 8), floatAt(v1 + 8)), floatAt(v2 + 8)), floatAt(v3 + 8)),
                         app->getMemory<double>(nfs::u32(0x536c8c)));
        };
        if (nearMarked && !(depthSum() >= app->getMemory<double>(nfs::u32(0x536c94))))
            bits |= 8;
        nfs::u32 texture = nfs::u32(nfs::s32(app->getMemory<nfs::s16>(polygon + 8)));
        if (flags & 4)
        {
            const nfs::u8 animation = byte(polygon + 0xd);
            nfs::u32 frames, step, unused, phase;
            const nfs::s32 clock = nfs::s32(word(0x7d3684));
            signedDivide(clock, nfs::s32(animation >> 3), frames, unused);
            signedDivide(nfs::s32(frames), nfs::s32(animation & 7), step, phase);
            NFS2_USE(step);
            texture = phase + nfs::u32(nfs::s32(word(polygon + 8)) >> 16);
        }
        texture = textures + texture * 47;
        if (memory[texture + 0x28] & 2)
        {
            const nfs::u32 colour = word(0x552e1c);
            word(v0 + 0x10) = colour;
            word(v1 + 0x10) = colour;
            word(v2 + 0x10) = colour;
            word(v3 + 0x10) = colour;
            bits |= 1;
            app->getMemory<float>(cursor + 0x1c) = float(depthSum());
        }
        // port: nearPieceDrawn's mark, in a byte that is 0 in every record of the game's.
        const nfs::u32 marked =
            fromInside && ((memory[v0 + 0x14] | memory[v1 + 0x14] | memory[v2 + 0x14] | memory[v3 + 0x14]) & 0x10);
        const nfs::u32 record[7] = { cursor + 0x20, marked << 24 | nfs::u32(bits) << 16, v0, v1, v2, v3, texture };
        std::memcpy(memory + cursor, record, sizeof record);
        cursor += 0x20;
        ++written;
    };

    nfs::u32 polygon = word(piece + pieceColumn * 4 + 0x2c);
    for (nfs::s32 left = nfs::s32(count), here; left > 0; left -= here, polygon += nfs::u32(here) * 0xe)
    {
        // Four of them, or one: which are kept, and which have to be asked for by themselves (droppedOfFour).
        here = 1;
        nfs::u32 kept = 1, asked = 1;
#if defined(__ARM_NEON)
        if (left >= 4 && depthsAsBits && flipped <= 1)
        {
            const nfs::u64 answer = droppedOfFour(memory + records, memory + polygon, farthest, flipped, fromInside);
            here = 4;
            kept = ~nfs::u32(answer) & 0x01010101;
            asked = nfs::u32(answer >> 32);
        }
#endif
        for (; kept != 0; kept &= kept - 1)
        {
            const int k = __builtin_ctz(kept);
            const nfs::u32 at = polygon + nfs::u32(k) / 8 * 0xe;
            if (!(asked >> k & 1) || !dropped(at))
                recordOf(at);
        }
    }

    tailSlot = word(tailArgument);
    if (written != 0)
    {
        commitArena(app, first, written << 5);
        const nfs::u32 tail = tailSlot;
        word(tail != 0 ? tail : headArgument) = first;
        arenaHereTo(app, tailSlot);
        tailSlot -= 0x20;
    }
    word(tailArgument) = tailSlot;
    return written;
}

/* One of the drawing's states kept at `slot`: `value` through THRASH_setstate (state `state`)
 * when it is not what is set already. */
void setState(App* app, u32 slot, u32 state, u32 value)
{
    if (app->getMemory<u32>(slot) == value)
        return;
    app->getMemory<u32>(slot) = value;
    port::driver::setState(app, state, value);
}

/* The state 0x433bb0 and 0x433a50 set for a polygon by its flags `bits` (+6) and its texture
 * record `record` (+0x18): blending (bit 1, state 0x68 through [0x554e58]), then the texture (state 1
 * through [0x554e54]) and state 0x15 from [0x7a3a64] unless bit 4 (through [0x554e5c]). */
[[gnu::always_inline]] inline void polygonState(App* app, nfs::u8 bits, u32 record)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    setState(app, 0x554e58, 0x68, bits & 1);
    const u32 texture = record != 0 ? u32(word(record + 4)) : 0;
    if (app->getMemory<u32>(0x554e54) != texture)
    {
        app->getMemory<u32>(0x554e54) = texture;
        port::driver::listTexture(app, texture);
    }
    setState(app, 0x554e5c, 0x15, (bits & 4) ? nfs::u32(0) : nfs::u32(word(0x7a3a64)));
}

// The same, and the record's light coordinates copied to the polygon's `corners` at +0x18 unless bit 2.
[[gnu::always_inline]] inline void polygonState(App* app, nfs::u8 bits, u32 record,
                                                std::initializer_list<u32> corners)
{
    if (record != 0 && !(bits & 2))
    {
        // Both of a corner's at once: no corner lies half over the record.
        const nfs::u8* from = &app->getMemory<nfs::u8>(record + 8);
        for (const u32 corner : corners)
        {
            std::memcpy(&app->getMemory<nfs::u8>(corner + 0x18), from, 8);
            from += 8;
        }
    }
    polygonState(app, bits, record);
}

/* port: the ground nearer than the near plane, for a view from inside the car.  The plane is a metre off, and where a
 * bump or a slope across brings such a view under some 0.7 m from the ground, the bottom of the picture is nearer: the
 * clipper cut it away, and the sky's colour stood there.  This draws what it cut from the triangle a, b, c of a quad
 * that comes so near (trackRecordsOf's mark).
 *
 * Only of what lies under the view: 1/z grows down the picture, and by less than half of that across it.  A wall or a
 * hillside the view runs into is left as it was, for whole it would fill the picture for the one frame before the view
 * is through it.  Ground seen from below, which grows nearer upwards, is not drawn; nor ground that comes nearer than
 * a 32nd of a metre in the picture, for there the view is all but in it, and dips under it from frame to frame.
 *
 * Its corners on the plane are the clipper's, by the same steps (clipPolygonWith, and clipByZOf for the pool), so that
 * the two halves meet.  Its depth is between the main view's nearest and what is drawn before that view (DrawPlan's
 * kCoverDepth and kAddedPassBias), so that the pieces hide each other and the rest of the world as they lie.  That is
 * little room for one scale of 1/z: each doubling of it has a fifth of the room, and the piece is cut where they meet.
 * `pool`: a triangle of the headlights' light on that ground (projectedTriangleOf): z at +8, and its own 1/w. */
[[gnu::noinline]] void nearPieceDrawn(App* app, u32 a, u32 b, u32 c, bool pool)
{
    constexpr float kNearest = 32.0f;                 // times the plane's 1/z: five doublings
    constexpr float kRoom = 2.2f / 65536.0f / 5.0f;   // of the depth for each, all of them 2.2 of the Voodoo's steps
    constexpr std::size_t kMost = 14;                 // three corners, and one more by each edge cut at
    using Corner = std::array<float, 10>;             // x, y, 1/z, w, s*w, t*w, a, r, g, b; w is 1/z but for the pool
    const auto bound = [app](u32 at) { return app->getMemory<float>(at); };
    const float plane = bound(0x7d34f0), nearest = plane * kNearest, left = bound(0x7d34f4), right = bound(0x7d34ec),
                high = bound(0x7d34e0), low = bound(0x7d34dc);
    // The colours times w then, as in clipPolygonWith.
    const bool surface = !pool && overSurface(vertexWords(app, a), vertexWords(app, b), vertexWords(app, c));
    std::array<Corner, kMost> held[2];
    std::size_t count = 0;
    for (const u32 corner : { a, b, c })
    {
        const u32* const in = vertexWords(app, corner);
        const float w = asFloat(in[3]);
        held[0][count++] = { asFloat(in[0]), asFloat(in[1]), pool ? 1.0f / asFloat(in[2]) : w, w, asFloat(in[6]) * w,
                             asFloat(in[7]) * w, float(in[4] >> 24), float(in[4] >> 16 & 0xff),
                             float(in[4] >> 8 & 0xff), float(in[4] & 0xff) };
        for (std::size_t k = 6; k < 10 && surface; ++k)
            held[0][count - 1][k] *= w;
    }

    // 1/z is a plane over the picture, for a corner behind the view too: its slopes, and the most of it in the picture.
    const Corner &p = held[0][0], &q = held[0][1], &r = held[0][2];
    const double qx = double(q[0]) - p[0], qy = double(q[1]) - p[1], qw = double(q[2]) - p[2];
    const double rx = double(r[0]) - p[0], ry = double(r[1]) - p[1], rw = double(r[2]) - p[2];
    const double twice = qx * ry - rx * qy, across = (qw * ry - rw * qy) / twice, down = (qx * rw - rx * qw) / twice;
    const double most = p[2] + (low - p[1]) * down + ((across > 0.0 ? right : left) - p[0]) * across;
    if (!(down > 2.0 * std::fabs(across)) || !(most > plane && most <= nearest))
        return;

    // `in`'s corners that `inside` keeps, and one made at `edge` of `field` where a side crosses it; how many.
    const auto cut = [pool, surface](const std::array<Corner, kMost>& in, std::size_t count,
                                     std::array<Corner, kMost>& out, std::size_t field, float edge, const auto& inside) {
        std::size_t kept = 0;
        for (std::size_t i = 0, before = count - 1; i < count; before = i++)
        {
            const Corner &p = in[before], &q = in[i];
            const bool within = inside(p[field]);
            if (within)
                out[kept++] = p;
            if (within == inside(q[field]))
                continue;
            const float inverse = 1.0f / (p[field] - q[field]);
            float t = field == 2 && !pool ? (p[2] - edge) * inverse : (p[field] - edge) / (p[field] - q[field]);
            Corner& made = out[kept++];
            for (std::size_t k = 0; k < 6; ++k)
                made[k] = p[k] - (p[k] - q[k]) * t;
            if (!surface && !(t >= 0.0f && t <= 1.0f))
                t = p[2] * inverse;
            for (std::size_t k = 6; k < 10; ++k)
                made[k] = p[k] - (p[k] - q[k]) * t;
            made[field] = edge;
            if (field == 2 && !pool)
                made[3] = edge;
        }
        return kept;
    };
    const auto below = [](float most) { return [most](float v) { return v <= most; }; };
    const auto above = [](float least) { return [least](float v) { return v >= least; }; };
    // A corner behind the view has a 1/z below 0.
    count = cut(held[0], count, held[1], 2, plane, [plane](float w) { return !(w >= 0.0f && w < plane); });
    count = cut(held[1], count, held[0], 2, nearest, [nearest](float w) { return w >= 0.0f && w <= nearest; });
    count = cut(held[0], count, held[1], 1, low, below(low));
    count = cut(held[1], count, held[0], 1, high, above(high));
    count = cut(held[0], count, held[1], 0, left, above(left));
    count = cut(held[1], count, held[0], 0, right, below(right));

    float depth = bound(0x560098);
    for (float least = plane; least < nearest && count >= 3; least *= 2.0f, depth -= kRoom)
    {
        const std::size_t corners = cut(held[0], count, held[1], 2, least * 2.0f, below(least * 2.0f));
        std::array<std::array<u32, 8>, kMost> out;
        for (std::size_t i = 0; i < corners; ++i)
        {
            const Corner& v = held[1][i];
            if (!(v[3] > 0.0f))
                return;  // behind the lamps
            const float inverse = 1.0f / v[3];
            const auto channel = [&v, by = surface ? inverse : 1.0f](std::size_t k) {
                return u32(std::lrintf(std::clamp(v[k] * by, 0.0f, 255.0f)));
            };
            out[i] = { asBits(v[0]), asBits(v[1]), asBits(depth - (v[2] - least) / least * kRoom), asBits(v[3]),
                       channel(6) << 24 | channel(7) << 16 | channel(8) << 8 | channel(9), 0, asBits(v[4] * inverse),
                       asBits(v[5] * inverse) };
        }
        for (std::size_t i = 2; i < corners; ++i)
            port::driver::drawTri(app, out[0].data(), out[i - 1].data(), out[i].data());
        count = cut(held[0], count, held[1], 2, least * 2.0f, above(least * 2.0f));
        held[0] = held[1];
    }
}

}  // namespace

namespace
{

/* What the quads of a list are drawn with, once for all of them: nothing a quad's record sets changes it. */
struct QuadsDrawing
{
    DepthScale depth;
    port::driver::Fit fitted;
    nfs::ThrashRenderer* batch;  // a quad goes into it as it is (port::driver::plainBatch), or none
    bool fits;

    explicit QuadsDrawing(App* app)
        : depth(app), batch(depth.asFloats ? port::driver::plainBatch(app, fitted) : nullptr), fits(!fitted.nothing())
    {
    }
};

/* A quad none of whose corners is off the screen into the renderer's batch: what clipQuadWords and the driver
 * (port::driver::drawQuad) do for it, in one -- most of the track is such quads.  With 1/w within 0..1 the depth
 * of each corner is depthSteps' and readVertex has nothing out of a float's range.  False, and nothing done, for
 * any other. */
[[gnu::always_inline]] inline bool wholeQuad(App* app, const QuadsDrawing& how, const u32 (&places)[4])
{
    u32* corners[4];
    for (int i = 0; i < 4; ++i)
        corners[i] = vertexWords(app, places[i]);
#if defined(__ARM_NEON)
    // Side by side, and handed over as the quad before was where nothing more is to be found out (finishQuadAlike).
    nfs::ThrashVertex* const out = how.batch ? how.batch->roomForQuad() : nullptr;
    if (!out)
        return false;
    uint32x4_t place[4], look[4];  // x, y, the depth, 1/w; the colour, the clip code, u, v
    for (int i = 0; i < 4; ++i)
    {
        place[i] = vld1q_u32(corners[i]);
        look[i] = vld1q_u32(corners[i] + 4);
    }
    // Whether a lane of the four has a bit.
    const auto some = [](uint32x4_t lanes) {
        return vget_lane_u64(vreinterpret_u64_u32(vorr_u32(vget_low_u32(lanes), vget_high_u32(lanes))), 0) != 0;
    };
    const uint32x4_t wBits =
        vuzpq_u32(vuzpq_u32(place[0], place[1]).val[1], vuzpq_u32(place[2], place[3]).val[1]).val[1];
    const uint32x4_t uv[2] = { vcombine_u32(vget_high_u32(look[0]), vget_high_u32(look[1])),
                               vcombine_u32(vget_high_u32(look[2]), vget_high_u32(look[3])) };
    const uint32x4_t codes = vorrq_u32(vorrq_u32(look[0], look[1]), vorrq_u32(look[2], look[3]));
    static const u32 kCode[4] = { 0, 0xff, 0, 0 }, kAlpha[4] = { 0xff000000, 0, 0, 0 };
    uint32x4_t outside =
        vorrq_u32(vcgtq_u32(wBits, vdupq_n_u32(0x3f800000)), vandq_u32(codes, vld1q_u32(kCode)));
#if !defined(__aarch64__)
    // A denormal is a zero to 32-bit ARM's NEON, and every NaN the same one: only what is inBand is taken.
    const auto unfit = [](uint32x4_t bits) {
        const uint32x4_t magnitude = vandq_u32(bits, vdupq_n_u32(0x7fffffff));
        return vbicq_u32(vcgeq_u32(vsubq_u32(magnitude, vdupq_n_u32(0x21800000)), vdupq_n_u32(0x5e000000 - 0x21800000)),
                         zeroLanes(magnitude));
    };
    outside = vorrq_u32(outside, vorrq_u32(unfit(wBits), vorrq_u32(unfit(uv[0]), unfit(uv[1]))));
#endif
    if (some(outside))
        return false;

    const float32x4_t w = vreinterpretq_f32_u32(wBits);
    const float32x4_t depth =
        vaddq_f32(vdupq_n_f32(how.depth.offset), vmulq_n_f32(vsubq_f32(vdupq_n_f32(1.0f), w), how.depth.scale));
    const uint32x4x2_t depthColour = vzipq_u32(
        vreinterpretq_u32_f32(vmulq_n_f32(depth, port::driver::kDepthScale)),
        port::driver::colouredFour(vcombine_u32(vzip_u32(vget_low_u32(look[0]), vget_low_u32(look[1])).val[0],
                                                vzip_u32(vget_low_u32(look[2]), vget_low_u32(look[3])).val[0])));
    const uint32x4x2_t wLayer = vzipq_u32(wBits, vdupq_n_u32(how.batch->quadLayerFog()));
    const float32x4_t wide = vmulq_n_f32(w, port::driver::kTexelScale);
    const float32x4x2_t wides = vzipq_f32(wide, wide);
    const uint32x4_t texels[2] = { vreinterpretq_u32_f32(vmulq_f32(vreinterpretq_f32_u32(uv[0]), wides.val[0])),
                                   vreinterpretq_u32_f32(vmulq_f32(vreinterpretq_f32_u32(uv[1]), wides.val[1])) };
    // A coordinate of four times the texture at most is not isFar, which holds it to 1/w times that.
    const float32x4_t four = vdupq_n_f32(4.0f);
    const uint32x4_t far = vorrq_u32(vcagtq_f32(vreinterpretq_f32_u32(uv[0]), four),
                                     vcagtq_f32(vreinterpretq_f32_u32(uv[1]), four));
    const uint32x4_t colours = vandq_u32(vandq_u32(look[0], look[1]), vandq_u32(look[2], look[3]));
    const bool plain = !some(vorrq_u32(far, vbicq_u32(vld1q_u32(kAlpha), colours)));

    vst1q_lane_f32(reinterpret_cast<float*>(corners[0] + 2), depth, 0);
    vst1q_lane_f32(reinterpret_cast<float*>(corners[1] + 2), depth, 1);
    vst1q_lane_f32(reinterpret_cast<float*>(corners[2] + 2), depth, 2);
    vst1q_lane_f32(reinterpret_cast<float*>(corners[3] + 2), depth, 3);
    u32* const to = reinterpret_cast<u32*>(out);
    vst1q_u32(to, vcombine_u32(vget_low_u32(place[0]), vget_low_u32(depthColour.val[0])));
    vst1q_u32(to + 4, vcombine_u32(vget_low_u32(texels[0]), vget_low_u32(wLayer.val[0])));
    vst1q_u32(to + 8, vcombine_u32(vget_low_u32(place[1]), vget_high_u32(depthColour.val[0])));
    vst1q_u32(to + 12, vcombine_u32(vget_high_u32(texels[0]), vget_high_u32(wLayer.val[0])));
    vst1q_u32(to + 16, vcombine_u32(vget_low_u32(place[2]), vget_low_u32(depthColour.val[1])));
    vst1q_u32(to + 20, vcombine_u32(vget_low_u32(texels[1]), vget_low_u32(wLayer.val[1])));
    vst1q_u32(to + 24, vcombine_u32(vget_low_u32(place[3]), vget_high_u32(depthColour.val[1])));
    vst1q_u32(to + 28, vcombine_u32(vget_high_u32(texels[1]), vget_high_u32(wLayer.val[1])));
    if (how.fits)
        for (int i = 0; i < 4; ++i)
            how.fitted(out[i]);
    if (!plain || !how.batch->finishQuadAlike())
        how.batch->finishQuad(out);
    return true;
#else
    u32 bits[4], codes = 0;
    bool within = true;
    for (int i = 0; i < 4; ++i)
    {
        bits[i] = corners[i][3];
        codes |= corners[i][5];
        within = within && bits[i] <= 0x3f800000;
    }
    if (!how.batch || (codes & 0xff) != 0 || !within)
        return false;
    float w[4], depth[4];
    for (int i = 0; i < 4; ++i)
        w[i] = asFloat(bits[i]);
    for (int i = 0; i < 4; ++i)
        depth[i] = 1.0f - w[i];
    for (int i = 0; i < 4; ++i)
        depth[i] = how.depth.scale * depth[i];
    for (int i = 0; i < 4; ++i)
        depth[i] = how.depth.offset + depth[i];
    nfs::ThrashVertex* const out = how.batch->reserveQuad();
    for (int i = 0; i < 4; ++i)
    {
        u32* const in = corners[i];
        const float x = asFloat(in[0]), y = asFloat(in[1]), u = asFloat(in[6]), v = asFloat(in[7]);
        const float wide = w[i] * port::driver::kTexelScale;
        in[2] = asBits(depth[i]);
        out[i].x = x;
        out[i].y = y;
        out[i].z = depth[i] * port::driver::kDepthScale;
        out[i].color = port::driver::coloured(in[4]);
        out[i].u = u * wide;
        out[i].v = wide * v;
        out[i].oow = w[i];
    }
    if (how.fits)
        for (int i = 0; i < 4; ++i)
            how.fitted(out[i]);
    how.batch->finishQuad(out);
    return true;
#endif
}

#if defined(__ARM_NEON)
/* What the quads of one texture have in common, one after another in a list. */
struct QuadsAlike
{
    float32x2_t uv[4];          // the record's coordinates of the four corners, times kTexelScale
    float32x4_t scale, offset;  // DepthScale's, times kDepthScale
    uint32x4_t layerFog;
    /* What a corner's 1/w (its bits, less kLeastInverse) stays under: just over 1, so that the depth is depthSteps'
     * and nothing is out of a float's range; or 0, which none does, for coordinates that isFar may have to look at. */
    uint32x4_t inverses;
};

/* The least 1/w that quadPutDown takes: 32-bit ARM's NEON has a denormal for a zero, and 2^-60 times a coordinate
 * of 2^-60 is none. */
#if defined(__aarch64__)
constexpr u32 kLeastInverse = 0;
#else
constexpr u32 kLeastInverse = 0x21800000;
#endif

/* A quad of such a texture into the renderer's room at `out`, as wholeQuad puts it there, its corners at the four
 * places of `corners`; not 0 where that will not do: a corner is off the screen or its 1/w not under `inverses`, an
 * alpha is not 255 -- or, looked at with `twice`, two corners are one, which has the coordinates of the last of them.
 * All of it is asked at once and last, with the rest on its way: an in-order core waits for such an answer. */
template <bool twice>
[[gnu::always_inline]] inline nfs::u64 quadPutDown(const nfs::u8* memory, const u32* corners, const QuadsAlike& how,
                                                   nfs::ThrashVertex* out)
{
    uint32x4_t place[4], look[4];  // x, y, z, 1/w; the colour, the clip code, u, v
    for (int i = 0; i < 4; ++i)
    {
        const u32* const corner = reinterpret_cast<const u32*>(memory + corners[i]);
        place[i] = vld1q_u32(corner);
        look[i] = vld1q_u32(corner + 4);
    }
    const uint32x4_t wBits =
        vuzpq_u32(vuzpq_u32(place[0], place[1]).val[1], vuzpq_u32(place[2], place[3]).val[1]).val[1];
    const float32x4_t w = vreinterpretq_f32_u32(wBits);
    const uint32x4_t depth =
        vreinterpretq_u32_f32(vaddq_f32(how.offset, vmulq_f32(vsubq_f32(vdupq_n_f32(1.0f), w), how.scale)));
    // The colours of two corners, r, g, b, a, twice over: next to the depths' first half, and their second.
#if defined(__aarch64__)
    static const nfs::u8 kColours[16] = { 2, 1, 0, 3, 18, 17, 16, 19, 2, 1, 0, 3, 18, 17, 16, 19 };
    const auto coloursOf = [&look](int i) {
        const uint8x16x2_t both = { { vreinterpretq_u8_u32(look[i]), vreinterpretq_u8_u32(look[i + 1]) } };
        return vreinterpretq_u32_u8(vqtbl2q_u8(both, vld1q_u8(kColours)));
    };
#else
    const auto coloursOf = [&look](int i) {
        const uint32x2_t both = vzip_u32(vget_low_u32(look[i]), vget_low_u32(look[i + 1])).val[0];
        return port::driver::colouredFour(vcombine_u32(both, both));
    };
#endif
    const uint32x4_t colours[2] = { coloursOf(0), coloursOf(2) };
    const uint32x4_t depthColour[2] = { vzipq_u32(depth, colours[0]).val[0], vzipq_u32(depth, colours[1]).val[1] };
    const uint32x4x2_t wLayer = vzipq_u32(wBits, how.layerFog);
    const uint32x2_t texels[4] = { vreinterpret_u32_f32(vmul_lane_f32(how.uv[0], vget_low_f32(w), 0)),
                                   vreinterpret_u32_f32(vmul_lane_f32(how.uv[1], vget_low_f32(w), 1)),
                                   vreinterpret_u32_f32(vmul_lane_f32(how.uv[2], vget_high_f32(w), 0)),
                                   vreinterpret_u32_f32(vmul_lane_f32(how.uv[3], vget_high_f32(w), 1)) };
    uint32x4_t wrong = vcgeq_u32(vsubq_u32(wBits, vdupq_n_u32(kLeastInverse)), how.inverses);
    if constexpr (twice)
    {
        const uint32x4_t places = vld1q_u32(corners);
        wrong = vorrq_u32(wrong, vorrq_u32(vceqq_u32(places, vextq_u32(places, places, 1)),
                                           vceqq_u32(places, vextq_u32(places, places, 2))));
    }
    const uint32x2_t codes = vorr_u32(vorr_u32(vget_low_u32(look[0]), vget_low_u32(look[1])),
                                      vorr_u32(vget_low_u32(look[2]), vget_low_u32(look[3])));
    const uint32x2_t odd =
        vorr_u32(vand_u32(codes, vcreate_u32(0xffull << 32)),
                 vbic_u32(vdup_n_u32(0xff000000), vand_u32(vget_low_u32(colours[0]), vget_low_u32(colours[1]))));

    u32* const to = reinterpret_cast<u32*>(out);
    const auto put = [to](int at, uint32x2_t low, uint32x2_t high) { vst1q_u32(to + at, vcombine_u32(low, high)); };
    put(0, vget_low_u32(place[0]), vget_low_u32(depthColour[0]));
    put(4, texels[0], vget_low_u32(wLayer.val[0]));
    put(8, vget_low_u32(place[1]), vget_high_u32(depthColour[0]));
    put(12, texels[1], vget_high_u32(wLayer.val[0]));
    put(16, vget_low_u32(place[2]), vget_low_u32(depthColour[1]));
    put(20, texels[2], vget_low_u32(wLayer.val[1]));
    put(24, vget_low_u32(place[3]), vget_high_u32(depthColour[1]));
    put(28, texels[3], vget_high_u32(wLayer.val[1]));
    return vget_lane_u64(vreinterpret_u64_u32(vorr_u32(odd, vorr_u32(vget_low_u32(wrong), vget_high_u32(wrong)))), 0);
}

// quadPutDown of one that it did not take: with a corner twice, by the coordinates the last of the two has.
[[gnu::noinline]] nfs::u64 quadPutDownTwice(const nfs::u8* memory, const u32* corners, QuadsAlike how,
                                            nfs::ThrashVertex* out)
{
    bool any = false;
    for (int i = 2; i >= 0; --i)
        for (int last = 3; last > i; --last)
            if (corners[last] == corners[i])
            {
                how.uv[i] = how.uv[last];
                any = true;
                break;
            }
    return any ? quadPutDown<false>(memory, corners, how, out) : 1;
}

// Which of four coordinates or sizes are 4 at most, four times the texture: not isFar.  32-bit ARM's NEON is given a 0
// or 2^-60 at least.
inline uint32x4_t nearLanes(float32x4_t values)
{
    const uint32x4_t within = vcaleq_f32(values, vdupq_n_f32(4.0f));
#if defined(__aarch64__)
    return within;
#else
    const uint32x4_t magnitude = vandq_u32(vreinterpretq_u32_f32(values), vdupq_n_u32(0x7fffffff));
    return vandq_u32(within, vorrq_u32(zeroLanes(magnitude), vcgeq_u32(magnitude, vdupq_n_u32(kLeastInverse))));
#endif
}

// `how` for a quad whose corners have these coordinates, two in each.
[[gnu::always_inline]] inline void coordinatesOf(QuadsAlike& how, float32x4_t first, float32x4_t last)
{
    const float32x4_t scaled[2] = { vmulq_n_f32(first, port::driver::kTexelScale),
                                    vmulq_n_f32(last, port::driver::kTexelScale) };
    for (int i = 0; i < 4; ++i)
        how.uv[i] = i % 2 ? vget_high_f32(scaled[i / 2]) : vget_low_f32(scaled[i / 2]);
    how.inverses = vdupq_n_u32(
        allLanes(vandq_u32(nearLanes(first), nearLanes(last))) ? 0x3f800001 - kLeastInverse : 0);
}

// quadPutDown of a quad with its corners' own coordinates.
[[gnu::noinline]] nfs::u64 quadPutDownOwn(const nfs::u8* memory, const u32* corners, QuadsAlike how,
                                          nfs::ThrashVertex* out)
{
    float32x2_t own[4];
    for (int i = 0; i < 4; ++i)
        own[i] = vld1_f32(reinterpret_cast<const float*>(memory + corners[i]) + 6);
    coordinatesOf(how, vcombine_f32(own[0], own[1]), vcombine_f32(own[2], own[3]));
    return quadPutDown<false>(memory, corners, how, out);
}

// Whether a record's word of kind and flags and its texture let quadsAlike draw it: a quad, not by z, with a texture.
inline bool isAlike(u32 kind, u32 texture)
{
    return (kind & 0x0010ffff) == 0 && texture != 0;
}

/* The quads of a list from `quad` on, an isAlike one, as long as they are that and on the screen: most of the track,
 * whose quads come by their textures.  Each as quadListOf's others, but that what it has in common with the one before
 * it is asked once; nor are the depth and the coordinates written back to its corners.  Other quads have these corners
 * too, and coordinates of their own; and no other asks for a corner's z any more, for such are given to the lists
 * before any is drawn.  The record it stopped at, 0 at the end. */
[[gnu::noinline]] u32 quadsAlike(App* app, const QuadsDrawing& how, render::RoadLightDepth& depth, u32 quad)
{
    nfs::ThrashRenderer& batch = *how.batch;
    const nfs::u8* const memory = app->memoryBase();
    const auto wordsAt = [memory](u32 at) { return reinterpret_cast<const u32*>(memory + at); };
    QuadsAlike alike;
    alike.scale = vdupq_n_f32(how.depth.scale * port::driver::kDepthScale);
    alike.offset = vdupq_n_f32(how.depth.offset * port::driver::kDepthScale);
    const u32* record = wordsAt(quad);  // the next, the kind and the flags, the corners, the texture
    while (true)
    {
        // A texture's quads.
        const u32 kind = record[1], texture = record[6];
        if (!isAlike(kind, texture))
            return quad;
        polygonState(app, nfs::u8(kind >> 16), texture);
        depth.hold(texture);
        const bool own = (kind & 0x20000) != 0;
        if (!own)
            coordinatesOf(alike, vld1q_f32(&app->getMemory<float>(texture + 8)),
                          vld1q_f32(&app->getMemory<float>(texture + 0x18)));
        alike.layerFog = vdupq_n_u32(batch.quadLayerFog());
        nfs::u32 put = 0;
        const nfs::u32 room = batch.quadsRoom();
        nfs::ThrashVertex* out = batch.roomForQuads();
        while (put < room)
        {
            const u32 following = record[0];
            // The next one's corners and the record after it asked for ahead (listAhead), or this one's again.
            const u32* const next = following != 0 ? wordsAt(following) : record;
            {
                const u32 later = next[0], a = next[2], b = next[3], c = next[4], d = next[5];
                __builtin_prefetch(memory + later);
                __builtin_prefetch(memory + a);
                __builtin_prefetch(memory + b);
                __builtin_prefetch(memory + c);
                __builtin_prefetch(memory + d);
            }
            nfs::u64 wrong = own ? quadPutDownOwn(memory, record + 2, alike, out)
                                 : quadPutDown<true>(memory, record + 2, alike, out);
            if (wrong != 0 && !own)
                wrong = quadPutDownTwice(memory, record + 2, alike, out);
            if (wrong != 0)
                [[unlikely]]
                break;
            ++put;
            out += 4;
            quad = following;
            record = next;
            if (quad == 0 || record[1] != kind || record[6] != texture)
                break;
        }
        if (put == 0)
            return quad;
        batch.finishQuadsAlike(put);
        if (quad == 0)
            return 0;
    }
}
#endif

}  // namespace

/* 0x433bb0: a list of quads to the drawing, from `quad` while each next
 * one's kind word at +4 is 0.  For each, its state (polygonState) and its
 * four corners (+8 to +0x14) to 0x4c20e0 with bit 0x10 of its flags, else
 * to the quad's clipper 0x4c12e0.  Returns the quad the list stopped at. */
u32 quadListOf(App* app, u32 quad)
{
    // A quad's record as the list has it.
    struct Record
    {
        u32 next;
        nfs::u16 kind;
        nfs::u8 bits, near;
        u32 corners[4], texture;
    };
    static_assert(sizeof(Record) == 0x1c, "the game's");
    render::RoadLightDepth depth(app);  // the port's: road lights drawn without writing depth
    const QuadsDrawing how(app);
#if defined(__ARM_NEON)
    const bool alike = how.batch && !how.fits && DepthScale::fits(how.depth.scale * port::driver::kDepthScale)
                       && DepthScale::fits(how.depth.offset * port::driver::kDepthScale);
#endif
    while (true)
    {
#if defined(__ARM_NEON)
        if (alike && isAlike(app->getMemory<u32>(quad + 4), app->getMemory<u32>(quad + 0x18)))
        {
            quad = quadsAlike(app, how, depth, quad);
            if (quad == 0 || app->getMemory<nfs::u16>(quad + 4) != 0)
                return quad;
        }
#endif
        listAhead(app, quad, 4);
        Record now;
        std::memcpy(&now, &app->getMemory<nfs::u8>(quad), sizeof now);
        const u32 (&at)[4] = now.corners;
        polygonState(app, now.bits, now.texture, { at[0], at[1], at[2], at[3] });
        depth.hold(now.texture);
        if (now.bits & 0x10)
            render::quadByZDrawn(app, at[0], at[1], at[2], at[3]);
        else if (!wholeQuad(app, how, at))
        {
            clipQuadOf(app, at[0], at[1], at[2], at[3]);
            if (now.near != 0)
            {
                nearPieceDrawn(app, at[0], at[1], at[2], false);
                nearPieceDrawn(app, at[0], at[2], at[3], false);
            }
        }
        quad = now.next;
        if (quad == 0 || app->getMemory<nfs::u16>(quad + 4) != 0)
            return quad;
    }
}

/* 0x433a50: a list of triangles to the drawing, from `triangle` while each
 * next one's kind word at +4 is 1 -- 0x433bb0 for triangles: its state
 * (polygonState), then the corners (+8 to +0x10) to 0x4c1aa0 with bit 0x10
 * of its flags, else to 0x4c11b0.  Returns the triangle the list stopped
 * at. */
u32 triangleListOf(App* app, u32 triangle)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    render::RoadLightDepth depth(app);  // the port's: headlight pools drawn without writing depth
    while (true)
    {
        const nfs::u32 a = word(triangle + 8), b = word(triangle + 0xc), c = word(triangle + 0x10);
        const nfs::u8 bits = app->getMemory<nfs::u8>(triangle + 6);
        listAhead(app, triangle, 3);
        polygonState(app, bits, word(triangle + 0x18), { a, b, c });
        depth.hold(word(triangle + 0x18));
        if (bits & 0x10)
        {
            if (word(triangle + 0x18) == render::kHeadlightPoolTexture && app->getMemory<nfs::u8>(triangle + 7) != 0)
                nearPieceDrawn(app, a, b, c, true);
            clipTriangleByZOf(app, a, b, c);
        }
        else
            clipTriangleOf(app, a, b, c);
        triangle = word(triangle);
        if (triangle == 0 || app->getMemory<nfs::u16>(triangle + 4) != 1)
            return triangle;
    }
}

namespace
{

/* A bucket's head and tail (two dwords): the polygon hung on its end. */
inline void appendToBucket(nfs::App* app, nfs::u32 bucket, nfs::u32 polygon)
{
    if (app->getMemory<nfs::u32>(bucket) != 0)
        app->getMemory<nfs::u32>(app->getMemory<nfs::u32>(bucket + 4)) = polygon;
    else
        app->getMemory<nfs::u32>(bucket) = polygon;
    app->getMemory<nfs::u32>(bucket + 4) = polygon;
}

/* 0x4c7610: the polygons of the list `list` whose texture has bit 2 at
 * +0x28, each put into one of 800 buckets at 0x7db6dc by its depth at +0x1c
 * times [0x54024c], kept in order of that depth, deepest first; `start`
 * (its stack word) passed on to 0x4c7480 when [0x7a3a60] is clear, which
 * does it instead.  Returns what the code hands back: the callee's, or
 * the last bucket's offset or node looked at, the status of its fcomp over
 * the node's low word (fnstsw). */
u32 sortedBucketsOf(App* app, u32 list, u32 start)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    if (word(0x7a3a60) == 0)
        return frontend::rendereffects::depthBucketsAdd(app, list, start);
    nfs::u32 polygon = list;
    nfs::u32 looked = list;  // what the sort looked at last: the result
    const double scale = app->getMemory<float>(nfs::u32(0x54024c));
    while (polygon != 0)
    {
        const nfs::u32 next = word(polygon);
        nfs::s32 index =
            fp::toInteger<nfs::s32>(nfs::Float(SingleMath().mul(app->getMemory<float>(polygon + 0x1c), scale)));
        if (index < 0)
            index = 0;
        else if (index > 0x31f)
            index = 0x31f;
        const nfs::u32 bucket = 0x7db6dc + nfs::u32(index) * 8;
        looked = nfs::u32(index) * 8;
        if (word(bucket) == 0)
        {
            app->getMemory<u32>(polygon) = 0;
            app->getMemory<u32>(bucket) = polygon;
            app->getMemory<u32>(bucket + 4) = polygon;
            polygon = next;
            continue;
        }
        const double depth = app->getMemory<float>(polygon + 0x1c);
        nfs::u32 link = bucket;
        while (true)
        {
            const nfs::u32 node = word(link);
            looked = node;
            if (node == 0)
                break;
            const double nodeDepth = app->getMemory<float>(node + 0x1c);
            looked = statusAfterCompare(node, nodeDepth, depth);
            if (!(nodeDepth >= depth))
            {
                app->getMemory<u32>(polygon) = node;
                app->getMemory<u32>(link) = polygon;
                break;
            }
            if (word(node) == 0)
            {
                app->getMemory<u32>(polygon) = 0;
                app->getMemory<u32>(word(bucket + 4)) = polygon;
                app->getMemory<u32>(bucket + 4) = polygon;
                break;
            }
            link = node;
        }
        polygon = next;
    }
    return looked;
}

/* 0x4c7790: the frame's polygons into the depth buckets.
 *   the list (each polygon's first dword the next; its corners at +8 to
 *   +0x14, +4 its kind -- 0 four corners, 1 three -- +0x18 its texture);
 *   [esp+4]  the depth the buckets start from (ret 4)
 * A texture with bit 2 at +0x28 goes to 0x4c7610 alone; an opaque polygon
 * (every corner's alpha 0xff) whose texture has no bit 4 into the near bucket
 * its texture names at +0x29 (0x7d575c); the rest into one of the 2000 far
 * buckets (0x7d5f5c) by its mean depth, ((sum * [0x540254] or [0x540264]) -
 * start + [0x7dcfdc]) * [0x54025c], held to 0..1999.  With [0x7a3a60] clear,
 * 0x4c7480 does it instead.
 * port: a bucket is a quarter of a unit deep, so they end some 490 away and Full reaches 700: at Full those from
 * 1799 (440 away) on are 2 units deep each, and reach 840. */
void depthBucketsOf(App* app, u32 list, u32 start)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto depthOfCorner = [app](nfs::u32 vertex) -> float { return app->getMemory<float>(vertex + 8); };
    if (word(0x7a3a60) == 0)
    {
        frontend::rendereffects::depthBucketsAdd(app, list, start);
        return;
    }
    const bool full = gameSettings(app).viewDistance == 0;
    const float from = asFloat(start), nearer = app->getMemory<float>(nfs::u32(0x7dcfdc));
    const float perUnit = app->getMemory<float>(nfs::u32(0x54025c));
    const bool quarters = app->getMemory<double>(nfs::u32(0x540254)) == 0.25;
    nfs::u32 polygon = list;
    while (polygon != 0)
    {
        const nfs::u32 next = word(polygon);
        const nfs::u32 v0 = word(polygon + 8), v1 = word(polygon + 0xc), v2 = word(polygon + 0x10),
                         v3 = word(polygon + 0x14);
        const nfs::u32 texture = word(polygon + 0x18);
        if (texture && (app->getMemory<nfs::u8>(texture + 0x28) & 2))
        {
            // alone, with a start of 0
            app->getMemory<u32>(polygon) = 0;
            sortedBucketsOf(app, polygon, 0);
            polygon = next;
            continue;
        }
        const nfs::u16 kind = app->getMemory<nfs::u16>(polygon + 4);
        app->getMemory<u32>(polygon) = 0;
        nfs::u32 alpha = word(v0 + 0x10) & word(v1 + 0x10) & word(v2 + 0x10);
        if (kind == 0)
            alpha &= word(v3 + 0x10);
        if ((alpha >> 24) == 0xff && !(texture && (app->getMemory<nfs::u8>(texture + 0x28) & 4)))
        {
            appendToBucket(app, 0x7d575c + (nfs::u32(app->getMemory<nfs::u8>(texture + 0x29)) << 3), polygon);
            polygon = next;
            continue;
        }
        if (kind > 1)
        {
            polygon = next;
            continue;
        }
        nfs::s32 index;
        /* A quad's as floats: only a product under a float's range or a sum past it could differ from the x87's, and
         * the one is nothing beside a bucket's depth, the other no number under 2^22.  Rounded as fistp does. */
        float quick = 0x1p23f;
        if (kind == 0 && quarters)
        {
            const float sum = depthOfCorner(v0) + depthOfCorner(v1) + depthOfCorner(v2) + depthOfCorner(v3);
            quick = (sum * 0.25f - from + nearer) * perUnit;
        }
        if (std::fabs(quick) < 0x1p22f)
        {
            index = nfs::s32(asBits(quick + 12582912.0f) - 0x4b400000);
        }
        else
        {
            double sum = M.add(M.add(depthOfCorner(v0), depthOfCorner(v1)), depthOfCorner(v2));
            if (kind == 0)
                sum = M.add(sum, depthOfCorner(v3));
            const double mean = M.mul(sum, app->getMemory<double>(nfs::u32(kind == 0 ? 0x540254 : 0x540264)));
            const double shifted = M.add(M.sub(mean, from), nearer);
            index = fp::toInteger<nfs::s32>(nfs::Float(M.mul(shifted, perUnit)));
        }
        if (full && index > 1799)
            index = 1799 + ((index - 1799) >> 3);
        if (index < 0)
            index = 0;
        else if (index > 0x7cf)
            index = 0x7cf;
        appendToBucket(app, 0x7d5f5c + (nfs::u32(index) << 3), polygon);
        polygon = next;
    }
}

}  // namespace

/* 0x49d9d0's core: colourObjectNearest's nearest z, which the code leaves on the x87 stack. */
float colouredNearestZ(App* app, i32 count, u32 in, u32 out, u32 matrix, u32 position, u32 colour)
{
    return asFloat(colourObjectNearest(app, count, in, matrix, position, out, colour));
}

// vec::dot's rare case: a number out of band, or a race at 64 bits.
[[gnu::noinline]] static nfs::ExtendedResult dotWide(const float* u, const float* v)
{
    return atRacePrecision([&](const auto& M) {
        return M.add(M.add(M.mul(u[0], v[0]), M.mul(u[1], v[1])), M.mul(u[2], v[2]));
    });
}

/* 0x4e01f0's work: (a0 b0 + a1 b1) + a2 b2 of the vectors at a and b, as wide as the x87 holds
 * it. */
nfs::ExtendedResult vec::dot(const float* u, const float* v)
{
#if defined(__ARM_NEON)
    const float32x4_t a = loadThree(u), b = loadThree(v), products = vmulq_f32(a, b);
    const float sum = vgetq_lane_f32(products, 0) + vgetq_lane_f32(products, 1) + vgetq_lane_f32(products, 2);
    if (allLanes(vandq_u32(turnBandLanes(a), turnBandLanes(b))) && !nfs::ExtendedMode::s_on) [[likely]]
        return nfs::ExtendedResult(double(sum));
#else
    if (!nfs::ExtendedMode::s_on && allInBand(u, 3) && allInBand(v, 3))
        return nfs::ExtendedResult(double(u[0] * v[0] + u[1] * v[1] + u[2] * v[2]));
#endif
    return dotWide(u, v);
}

nfs::ExtendedResult dotProduct(App* app, u32 a, u32 b)
{
    return vec::dot(&app->getMemory<float>(a), &app->getMemory<float>(b));
}

/* 0x4972f0's work: the vector at `vector` made of length 1 in place; returns its length as a
 * float, 0 for a zero one (of either sign), which stays as it is. */
float vec::normalise(float* v)
{
    if (!nfs::ExtendedMode::s_on && allInBand(v, 3)) [[likely]]  // as vec::unit
    {
        const float x = v[0], y = v[1], z = v[2];
        const float length = std::sqrt(y * y + x * x + z * z);
        if (length == 0.0f)
            return 0.0f;
        const float inverse = 1.0f / length;
        v[0] = x * inverse;
        v[1] = y * inverse;
        v[2] = z * inverse;
        return length;
    }
    return atRacePrecision([&](const auto& M) {
        const float x = v[0], y = v[1], z = v[2];
        const float length = float(M.sqrt(M.add(M.add(M.mul(y, y), M.mul(x, x)), M.mul(z, z))));
        if (!(asBits(length) & 0x7fffffff))
            return 0.0f;
        const auto inverse = M.div(1.0, length);
        v[0] = float(M.mul(x, inverse));
        v[1] = float(M.mul(y, inverse));
        v[2] = float(M.mul(z, inverse));
        return length;
    });
}

float normaliseVector(App* app, u32 vector)
{
    return vec::normalise(&app->getMemory<float>(vector));
}

namespace
{

/* A point of 16.16 integers on the ground: x and z (y is not measured). */
struct GroundPoint
{
    i32 x, z;
};

GroundPoint groundPointAt(App* app, u32 point)
{
    return {i32(app->getMemory<u32>(point)), i32(app->getMemory<u32>(point + 8))};
}

/* 0x41aab0's work: how far apart two points are on the ground, as the game measures it:
 * (dx >> 12)^2 >> 6 plus (dz >> 12)^2 >> 6, wrapping as its integers do. */
u32 groundDistance(GroundPoint a, GroundPoint b)
{
    const i32 dz = i32(u32(b.z) - u32(a.z)) >> 12;
    const i32 dx = i32(u32(b.x) - u32(a.x)) >> 12;
    const i32 z2 = i32(u32(dz) * u32(dz));
    const i32 x2 = i32(u32(dx) * u32(dx));
    return u32(x2 >> 6) + u32(z2 >> 6);
}

}  // namespace

/* 0x41aab0's work for the points at `a` and `b`: groundDistance. */
u32 groundDistanceAt(App* app, u32 a, u32 b)
{
    return vec::groundDistance(&app->getMemory<u32>(a), &app->getMemory<u32>(b));
}

/* groundDistanceAt on the points' words where the caller holds them: x the first, z the third. */
u32 vec::groundDistance(const u32* a, const u32* b)
{
    return vertices::groundDistance(GroundPoint{i32(a[0]), i32(a[2])}, GroundPoint{i32(b[0]), i32(b[2])});
}

namespace
{

// The track's blocks: their count, and where their records (36 bytes, a 16.16 point first) are.
constexpr u32 kBlockCount = 0x5dd940, kBlocks = 0x5dd948, kBlockBytes = 36;
constexpr u32 kToFixed = 0x536d74;  // a double: a float to 16.16

}  // namespace

/* 0x41e0f0's work: the track block nearest the point at `point` (floats, turned to 16.16 by
 * [kToFixed] as fistp rounds), the first of the nearest. */
NearestBlock nearestBlock(App* app, u32 point)
{
    return atRacePrecision([&](const auto& M) {
        const double scale = app->getMemory<double>(kToFixed);
        const float* p = &app->getMemory<float>(point);
        i32 fixed[3];
        for (int k = 0; k < 3; ++k)
            fixed[k] = toWhole(M.mul(p[k], scale));
        const GroundPoint here{fixed[0], fixed[2]};
        const i32 count = i32(app->getMemory<u32>(kBlockCount));
        const u32 blocks = app->getMemory<u32>(kBlocks);
        i32 best = 0x7fffffff;
        u32 nearest = 0xffffffff;
        i32 block = 0;
        for (; block < count; ++block)
        {
            const i32 distance = i32(groundDistance(groundPointAt(app, blocks + u32(block) * kBlockBytes), here));
            if (distance < best)
            {
                best = distance;
                nearest = u32(block);
            }
        }
        return NearestBlock{nearest, block, count};
    });
}

namespace
{

// The 800 buckets below the ones 0x4c7610 sorts into: a head and a tail each, the top one first.
constexpr u32 kSortedBucketsTop = 0x7db6d4, kSortedBucketCount = 0x320;

}  // namespace

/* 0x4c7320's work: kSortedBucketCount buckets as one list, from the top one down, its head and
 * tail to `list`. */
void gatherSortedList(App* app, u32* list)
{
    auto word = [app](u32 address) { return app->getMemory<u32>(address); };
    u32 head = 0, tail = 0;
    for (u32 k = 0; k < kSortedBucketCount; ++k)
    {
        const u32 bucket = kSortedBucketsTop - k * 8;
        const u32 first = word(bucket);
        if (first == 0)
            continue;
        if (head == 0)
            head = first;
        else
            word(tail) = first;
        tail = word(bucket + 4);
    }
    list[0] = head;
    list[1] = tail;
}

namespace
{

// A view's position and matrix for an object's vertices (objectVertexList).
constexpr u32 kViewObjectPosition = 0x38, kViewObjectMatrix = 0x44;

/* 0x41a970's work: `count` vertices of an object from `in` into view space
 * and onto the screen at `out` (objectVertexList with the view's position and
 * matrix), each then given the colour (+0x10) from the list at `colours`. */
void colouredObjectVertices(App* app, u32 view, u32 count, u32 in, u32 colours, u32 out)
{
    if (i32(count) > 0)
        objectVerticesPainted(app, i32(count), in, vec::floats(app, view + kViewObjectMatrix),
                              vec::floats(app, view + kViewObjectPosition), colours, out);
}

}  // namespace

/* 0x41a970's work: colouredObjectVertices for the view `view`, `count`
 * vertices at `in`, the colours at `colours`, into `out`, as floats at single precision to
 * nearest. */
void colouredVerticesOf(App* app, u32 view, u32 count, u32 in, u32 colours, u32 out)
{
    colouredObjectVertices(app, view, count, in, colours, out);
}

/* 0x4968a0's work: a point brought onto the ground plane of a frame -- p - o
 * turned into the frame by the transpose of `matrix` (0x4e0110), its height
 * dropped, turned back and o added -- and the height of the result returned.
 * Nothing is written. */
float groundHeight(const float* m, const float (&o)[3], const float (&p)[3])
{
    // As floats where the differences, the matrix and the turned x and z are inBand (sums of products of two: the
    // x87's bits); of the point turned back only the height is wanted.
    const float x = p[0] - o[0], y = p[1] - o[1], z = p[2] - o[2];
    if (!nfs::ExtendedMode::s_on && inBand(x) && inBand(y) && inBand(z) && allInBand(m, 9)) [[likely]]
    {
        const float side = x * m[0] + y * m[1] + z * m[2], along = x * m[6] + y * m[7] + z * m[8];
        if (inBand(side) && inBand(along)) [[likely]]
            return side * m[1] + 0.0f * m[4] + along * m[7] + o[1];
    }
    return atRacePrecision([&](const auto& M) {
        const float d[3] = { float(M.sub(p[0], o[0])), float(M.sub(p[1], o[1])), float(M.sub(p[2], o[2])) };
        float r[3];
        for (int j = 0; j < 3; ++j)
            r[j] = float(M.add(M.add(M.mul(d[0], m[3 * j]), M.mul(d[1], m[3 * j + 1])), M.mul(d[2], m[3 * j + 2])));
        r[1] = 0.0f;
        float q[3];
        for (int j = 0; j < 3; ++j)
            q[j] = float(M.add(M.add(M.mul(r[0], m[j]), M.mul(r[1], m[3 + j])), M.mul(r[2], m[6 + j])));
        for (int j = 0; j < 3; ++j)
            q[j] = float(M.add(q[j], o[j]));
        return q[1];
    });
}

float groundHeight(App* app, u32 matrix, const float (&o)[3], const float (&p)[3])
{
    return groundHeight(&app->getMemory<float>(matrix), o, p);
}

namespace
{

/* A screen vertex's clip code from its x, y and 1/z (its words 0, 1, 3), compared
 * as integers with the bounds at 0x7d34f8..0x7d350c -- the code 0x41bf30,
 * 0x4cbc90 and others write inline. */
inline nfs::u8 screenCodeOf(nfs::App* app, const nfs::u32* vertex)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    const nfs::u32 inverse = vertex[3];
    if ((inverse & 0x80000000) || nfs::s32(inverse) >= nfs::s32(word(0x7d34f8)))
        return 0x10;
    nfs::u8 code = 0;
    const nfs::u32 y = vertex[1];
    if ((y & 0x80000000) || nfs::s32(y) < nfs::s32(word(0x7d3504)))
        code |= 8;
    else if (nfs::s32(y) > nfs::s32(word(0x7d3500)))
        code |= 4;
    const nfs::u32 x = vertex[0];
    if ((x & 0x80000000) || nfs::s32(x) < nfs::s32(word(0x7d34fc)))
        code |= 1;
    else if (nfs::s32(x) > nfs::s32(word(0x7d350c)))
        code |= 2;
    return code;
}

/* screenCodeOf of the vertex at `vertex` in the game's memory. */
inline nfs::u8 screenCode(nfs::App* app, nfs::u32 vertex)
{
    return screenCodeOf(app, &app->getMemory<nfs::u32>(vertex));
}

}  // namespace

namespace
{

/* The alpha test's limit for a product of the corners' alpha and the texture's, both of 255: 16 * 255,
 * less a margin for the floats' rounding (ThrashRenderer's u_alphaRef, 0x10). */
constexpr nfs::u32 kInvisibleProduct = 4064;

/* A turned square's texture inside an outline (trimmedParticle): the texel at the square's first corner and the ways
 * from there along its two sides, and the outline.  What comes of them: the corners of the polygon in (s, t), 0 to 1
 * along the sides, or none where the square is drawn as it is. */
struct OutlineCut
{
    struct Of
    {
        float first[2], along[2], across[2];
        port::driver::SpriteOutline outline;
    } of;
    int corners;
    struct Point { float s, t; } polygon[8];
};

void cutByOutline(const OutlineCut::Of& of, OutlineCut& cut)
{
    cut.of = of;
    cut.corners = 0;
    // The square in (s, t), 0 to 1 along its sides, cut by the outline's sides, each a k.(x, y) from
    // a least to a most in texels: x, y, x + y, x - y.
    typedef OutlineCut::Point Point;
    Point polygon[16] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    int corners = 4;
    static const float kAxes[4][2] = { { 1, 0 }, { 0, 1 }, { 1, 1 }, { 1, -1 } };
    for (int k = 0; k < 4 && corners >= 3; ++k)
    {
        // k.(x, y) at (s, t): a linear function, base + s * along + t * across.
        const float base = kAxes[k][0] * of.first[0] + kAxes[k][1] * of.first[1];
        const float along = kAxes[k][0] * of.along[0] + kAxes[k][1] * of.along[1];
        const float across = kAxes[k][0] * of.across[0] + kAxes[k][1] * of.across[1];
        for (int bound = 0; bound < 2 && corners >= 3; ++bound)
        {
            // Inside where sign * (value - limit) >= 0.
            const float sign = bound == 0 ? 1.0f : -1.0f;
            const float limit = bound == 0 ? of.outline.least[k] : of.outline.most[k];
            const auto inside = [&](const Point& q) { return sign * (base + q.s * along + q.t * across - limit); };
            Point kept[16];
            int count = 0;
            const float d0 = inside(polygon[0]);
            float db = d0;
            for (int i = 0; i < corners; ++i)
            {
                const bool last = i + 1 == corners;
                const Point& a = polygon[i];
                const Point& b = polygon[last ? 0 : i + 1];
                const float da = db;
                db = last ? d0 : inside(b);
                if (da >= 0)
                    kept[count++] = a;
                if ((da >= 0) != (db >= 0))
                {
                    const float w = da / (da - db);
                    kept[count++] = { a.s + (b.s - a.s) * w, a.t + (b.t - a.t) * w };
                }
                if (count > 14)
                    return;
            }
            corners = count;
            std::copy(kept, kept + count, polygon);
        }
    }
    if (corners < 3 || corners > 8)
        return;
    // Its share of the square: past kMostKept the corners cost more than the pixels it saves.
    constexpr float kMostKept = 0.9f;
    float kept = 0;
    for (int i = 0; i < corners; ++i)
    {
        const Point& a = polygon[i];
        const Point& b = polygon[(i + 1) % corners];
        kept += a.s * b.t - b.s * a.t;
    }
    if (!(std::fabs(kept) * 0.5f <= kMostKept))
        return;
    std::copy(polygon, polygon + corners, cut.polygon);
    cut.corners = corners;
}

/* The cut kept: a cloud of smoke is a few textures at a few alphas, and nothing else goes into it.  `place` says where
 * one is looked for.  The game's thread only, as spriteOutline is. */
const OutlineCut& outlineCut(const OutlineCut::Of& of, u32 place)
{
    static OutlineCut s_kept[128];
    OutlineCut& cut = s_kept[place % 128];
    if (std::memcmp(&cut.of, &of, sizeof of) != 0) [[unlikely]]
        cutByOutline(of, cut);
    return cut;
}

/* The port's: a particle's turned square, its record at `quad` with its four corners after it, drawn
 * as the part of it inside its texture's outline (port::driver::spriteOutline) -- the square cut
 * by the outline's eight sides, a convex polygon of up to 8 corners, as a fan of three quads of 0xa0
 * bytes from `quad` on their shared edges -- when the square is kTrimArea pixels or more, its texture
 * worked out, the polygon at most kMostKept of it, and Render_GetTm's buffer has room for the three
 * and every particle after them.  The outline is that of the highest alpha which, a step more for
 * the filter's rounding, times the corners' `alpha` the alpha test cuts: outside it the filter gives
 * that alpha or less, so no pixel there shows and the picture is the square's.  Every
 * corner keeps the square's depth, 1/z and colour; its place on the screen and in the texture are the
 * square's own, in the same proportion along its sides.  The records written: 3, or 1 for the square
 * as it was. */
u32 trimmedParticle(App* app, u32 quad, u32 alpha)
{
    constexpr float kTrimArea = 1024.0f;  // 32 by 32 pixels: below it the corners cost more than the pixels
    constexpr u32 kQuad = 0xa0, kCorner = 0x20, kParticles = 0x258;
    constexpr u32 kArenaStart = 0x55fe34, kArenaSize = 0x7a3d04;  // rendercars's kArena, kArenaSize
    auto word = [app](nfs::u32 address) -> nfs::u32 { return app->getMemory<nfs::u32>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    const u32 texture = word(quad + 0x18);
    if (texture == 0)
        return 1;
    const port::driver::SpriteFootprint* f = port::driver::spriteFootprint(word(texture + 4));
    if (f == nullptr)
        return 1;
    if (nfs::s32(quad + (3 + kParticles) * kQuad - word(kArenaStart)) > nfs::s32(word(kArenaSize)))
        return 1;

    // The square's corners 0, 1 and 3 on the screen: its sides from corner 0.
    const u32 c0 = quad + kCorner, c1 = quad + 2 * kCorner, c3 = quad + 4 * kCorner;
    const float p0[2] = { floatAt(c0), floatAt(c0 + 4) };
    const float ps[2] = { floatAt(c1) - p0[0], floatAt(c1 + 4) - p0[1] };
    const float pt[2] = { floatAt(c3) - p0[0], floatAt(c3 + 4) - p0[1] };
    const float area = std::fabs(ps[0] * pt[1] - ps[1] * pt[0]);
    if (!(area >= kTrimArea))
        return 1;
    // The same in the texture (in texels; the record's u and v go from 0 to 1 over it), a parallelogram.
    const float side = float(f->side);
    const auto uv = [&](u32 c, int k) { return floatAt(texture + 8 + 8 * c + 4 * u32(k)) * side; };
    const float t0[2] = { uv(0, 0), uv(0, 1) };
    const float ts[2] = { uv(1, 0) - t0[0], uv(1, 1) - t0[1] };
    const float tt[2] = { uv(3, 0) - t0[0], uv(3, 1) - t0[1] };
    if (std::fabs(t0[0] + ts[0] + tt[0] - uv(2, 0)) > 1e-3f || std::fabs(t0[1] + ts[1] + tt[1] - uv(2, 1)) > 1e-3f)
        return 1;
    const float det = ts[0] * tt[1] - ts[1] * tt[0];
    if (!(std::fabs(det) > 1e-6f))
        return 1;

    // The highest of the texture's alphas that the alpha test cuts (the corners' alpha times the
    // texture's, the filter's rounding a step up, at or below 16 * 255 less the floats' margin).
    if (alpha == 0 || alpha > kInvisibleProduct)
        return 1;
    const port::driver::SpriteOutline* outline =
        port::driver::spriteOutline(word(texture + 4), kInvisibleProduct / alpha - 1);
    if (outline == nullptr)
        return 1;

    const OutlineCut& cut = outlineCut({ { t0[0], t0[1] }, { ts[0], ts[1] }, { tt[0], tt[1] }, *outline },
                                       word(texture + 4) * 37 + alpha);
    if (cut.corners == 0)
        return 1;

    // The square's header and one corner as a pattern, read before the first of the three quads is written over them;
    // then the polygon's corners, each once.
    u32 header[8], pattern[8], made[8][8];
    std::memcpy(header, &app->getMemory<u32>(quad), sizeof header);
    std::memcpy(pattern, &app->getMemory<u32>(c0), sizeof pattern);
    const float u0 = floatAt(texture + 8), v0 = floatAt(texture + 0xc);
    const float uS = floatAt(texture + 0x10) - u0, vS = floatAt(texture + 0x14) - v0;
    const float uT = floatAt(texture + 0x20) - u0, vT = floatAt(texture + 0x24) - v0;
    for (int c = 0; c < cut.corners; ++c)
    {
        const OutlineCut::Point q = cut.polygon[c];
        pattern[0] = asBits(p0[0] + q.s * ps[0] + q.t * pt[0]);
        pattern[1] = asBits(p0[1] + q.s * ps[1] + q.t * pt[1]);
        pattern[5] = (pattern[5] & ~0xffu) | screenCodeOf(app, pattern);
        pattern[6] = asBits(u0 + q.s * uS + q.t * uT);
        pattern[7] = asBits(v0 + q.s * vS + q.t * vT);
        std::memcpy(made[c], pattern, sizeof pattern);
    }
    // Fanned from the first corner, the last one said again to fill a polygon of fewer than 8.
    static const int kPieces[3][4] = { { 0, 1, 2, 3 }, { 0, 3, 4, 5 }, { 0, 5, 6, 7 } };
    header[1] |= 2 << 16;  // the corners' own places in the texture, not the record's (polygonState, quadsByZ)
    for (u32 piece = 0; piece < 3; ++piece)
    {
        const u32 record = quad + piece * kQuad;
        header[0] = record + kQuad;
        for (u32 c = 0; c < 4; ++c)
        {
            header[2 + c] = record + kCorner * (c + 1);
            std::memcpy(&app->getMemory<u32>(record + kCorner * (c + 1)),
                        made[std::min(kPieces[piece][c], cut.corners - 1)], sizeof pattern);
        }
        std::memcpy(&app->getMemory<u32>(record), header, sizeof header);
    }
    return 3;
}

}  // namespace

/* 0x4cbc90: the 600 particles (smoke, spray, sparks: 0x7ddfd0, 128 bytes
 * each) of one view pass as quads in Render_GetTm's buffer.
 *   the view (+0 its pass, 1 the mirror; +4 its player; +0x38 the
 *   camera); its matrix; where the list's head and tail go
 * A particle is skipped when it is not live (+0), when Effects is low
 * ([0x6fbc30] 1) and it is one of the minor ones (+0x7d bit 1), when it is
 * behind the view or past its kind's reach ([0x560bc4] of its kind, 128 bytes
 * at 0x560bbc each, times View Distance's factor at 0x4ca480); one within 3 of
 * the main view's camera may splash on it (0x4ca500) and die.  The rest:
 * screen position as 0x41bf30 works it out, the colour at +0x54 scaled by
 * the alpha intensity slider when the kind's +0 bit 1 asks for it, the size at
 * +0x24 in pixels (rounded once past 1 away), and a quad -- a turned square
 * (+0x38, +0x3c its cos and sin) or, for a streak (+0x7c), a band from where
 * it was last drawn in this pass (+0x58, per player and pass; the flag byte at
 * +0x78 per player and pass says it was) -- with the kind's flags, the
 * texture at +0x50 and every corner's clip code.  The flag byte is cleared
 * for every particle not drawn this way.  The list's head and tail to `list`
 * (0x4bbe70's empty one for none).
 * port: in a frame drawn between two ticks (port::frames) each particle stands as far behind its newest place as
 * the cars do, and a streak keeps its length whatever the display's rate. */
void particlesOf(App* app, u32 view, u32 matrix, u32* list)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    // A sum or a difference of two floats, stored, is the x87's as it stands (render::times).
    auto putFloat = [app](nfs::u32 address, float value) { app->getMemory<float>(address) = value; };
    nfs::u32 head = 0, tail = 0;           // 0x4bbe70's empty list
    auto finish = [&]() {
        list[0] = head;
        list[1] = tail;
    };

    const nfs::u32 alphaScale = nfs::u32(fp::toInteger<nfs::s32>(
        nfs::Float(M.mul(gameSettings(app).alphaIntensity, app->getMemory<double>(nfs::u32(0x540448))))));
    const nfs::u32 player = word(view + 4);

    /* port: how much of a streak's last place is kept.  The game's half is for a frame a tick; `d` ticks after the
     * last frame, 1 / (1 + d) leaves the streak as long as that. */
    const bool betweenTicks = port::frames::drawing();
    double kept = 0.5;
    if (betweenTicks)
    {
        static double s_drawnAt[2][2];  // by player and pass
        double& drawnAt = s_drawnAt[player & 1][word(view) == 1 ? 1 : 0];
        const double now = port::frames::stepsDrawn();
        kept = 1.0 / (1.0 + std::max(0.0, now - drawnAt));
        drawnAt = now;
    }

    u32 slot = 0;  // Render_GetTm's
    const u32 room = arenaHereTo(app, slot);
    if (room == 0)
        return finish();
    const nfs::u32 first = slot;
    nfs::u32 cursor = first;
    nfs::u32 count = 0;
    const ScreenScales screen(app);
    const PointTurn toView(&app->getMemory<float>(matrix), &app->getMemory<float>(view + 0x38));
    const nfs::u32 viewLevel = gameSettings(app).viewDistance;
    // View Distance's factors by setting (nfs3.exe 0x4ca480): 1, 1, 0.85, 0.7; a setting past them reads 0.
    constexpr nfs::u32 kViewFactors[4] = { 0x3f800000, 0x3f800000, 0x3f59999a, 0x3f333333 };
    const float viewFactor = viewLevel < 4 ? asFloat(kViewFactors[viewLevel]) : 0.0f;
    // port: how long before the newest tick this frame stands, in seconds (0 in a frame of a tick's own): a tick moves
    // a particle by its velocity (moveParticlesOf), so that far back along it.
    const float back = port::frames::ticksBehind() * float(app->getMemory<double>(nfs::u32(0x540420)));
    const nfs::u32 pass = word(view);
    const bool few = gameSettings(app).effectsLevel == 1;
    for (nfs::u32 i = 0; i < 0x258; ++i)
    {
        const nfs::u32 particle = 0x7ddfd0 + i * 0x80;
        const nfs::u32 flag = particle + 0x78 + player * 2 + (pass == 1 ? 1 : 0);
        if (word(particle) == 0 || (few && (byte(particle + 0x7d) & 1)))
        {
            app->getMemory<nfs::u8>(flag) = 0;
            continue;
        }
        const nfs::u32 kind = word(particle + 4);
        const float* centreAt = &app->getMemory<float>(particle + 0xc);
        float between[3];
        if (back != 0.0f)
        {
            for (nfs::u32 axis = 0; axis < 3; ++axis)
                between[axis] = centreAt[axis] - floatAt(particle + 0x18 + axis * 4) * back;
            centreAt = between;
        }
        float place[3];
        toView(centreAt, place);
        const float x = place[0], y = place[1];
        float z = place[2];
        if (0.0f >= z || !(render::times(floatAt(0x560bc4 + (kind << 7)), viewFactor) >= z))
        {
            app->getMemory<nfs::u8>(flag) = 0;
            continue;
        }
        // The centre on the screen: x, y, z, 1/z (its clip code, which the code works out too, is not read).
        nfs::u32 projected[4];
        projectToScreenOf(M, screen, projected, x, y, z);
        const float inverse = asFloat(projected[3]);
        const float centre[2] = { asFloat(projected[0]), asFloat(projected[1]) };
        if (nfs::s32(asBits(z)) < 0x40400000 && pass == 0)
        {
            // a particle on the camera: 0x4ca500 may splash it over the view (ret 0x10), its four words
            const u32 on[4] = { asBits(x), asBits(y), asBits(z), kind };
            const u32 splashed = frontend::simeffects::dropsOnView(app, player, on);
            if (splashed != 0)
            {
                app->getMemory<nfs::u8>(flag) = 0;
                app->getMemory<u32>(particle) = 0;  // cleared
                continue;
            }
        }

        const nfs::u32 corners[4] = { cursor + 0x20, cursor + 0x40, cursor + 0x60, cursor + 0x80 };
        nfs::u32 colour = word(particle + 0x54);
        // [0x7a3a58] & 0x40 forced on (the port's alpha intensity change)
        if (1.0 > gameSettings(app).alphaIntensity && (byte(0x560bbc + (kind << 7)) & 1))
        {
            auto channel = [&](nfs::u32 at) {
                return (nfs::u32(nfs::s32(nfs::u32(byte(particle + at)) * alphaScale) >> 16)) & 0xff;
            };
            colour = channel(0x57) << 24 | channel(0x56) << 16 | channel(0x55) << 8 | channel(0x54);
        }
        /* The port's: a turned square that cannot show is not drawn.  The alpha test (0x10 of 0xff,
         * ThrashRenderer's u_alphaRef) cuts a pixel whose alpha, the corners' times the texture's, is at or
         * below it: the whole square when the corners' alpha times the most the texture has
         * (port::driver::spriteFootprint), a step more for the filter's rounding, is within
         * kInvisibleProduct -- or, with the texture not worked out, when the corners' alone is 15 or less.
         * Fading as it grows, it is the particle at its largest: about a quarter of smoke's and spray's
         * pixels.  A streak is drawn still: its last place is kept for the next pass. */
        if (byte(particle + 0x7c) == 0)
        {
            constexpr nfs::u32 kInvisibleAlpha = 15;
            const nfs::u32 alpha = colour >> 24;
            const nfs::u32 texture = word(particle + 0x50);
            const port::driver::SpriteFootprint* footprint =
                texture != 0 ? port::driver::spriteFootprint(word(texture + 4)) : nullptr;
            if (footprint != nullptr ? alpha * (footprint->mostAlpha + 1) <= kInvisibleProduct : alpha <= kInvisibleAlpha)
                continue;
        }
        float sizeX = render::times(floatAt(particle + 0x24), screen.k1);
        float sizeY = render::times(floatAt(particle + 0x24), screen.k2);
        if (!(1.0f > z))
        {
            // To nearest and even, as fistp does.
            const auto whole = [](float value) {
                return std::fabs(value) < 4194304.0f ? (value + 12582912.0f) - 12582912.0f
                                                     : float(fp::toInteger<nfs::s32>(nfs::Float(value)));
            };
            sizeX = whole(render::times(sizeX, inverse));
            sizeY = whole(render::times(sizeY, inverse));
        }
        const nfs::u32 header[8] = { cursor + 0xa0, nfs::u32(app->getMemory<nfs::u16>(0x560bbc + (kind << 7))) << 16,
                                     corners[0], corners[1], corners[2], corners[3], word(particle + 0x50), asBits(z) };
        std::memcpy(&app->getMemory<u32>(cursor), header, sizeof header);
        for (int c = 0; c < 4; ++c)
        {
            app->getMemory<u32>(corners[c] + 8) = asBits(z);
            app->getMemory<u32>(corners[c] + 0xc) = asBits(inverse);
            app->getMemory<u32>(corners[c] + 0x10) = colour;
        }
        const float cx = centre[0], cy = centre[1];
        if (byte(particle + 0x7c) != 0)
        {
            const nfs::u32 previous = particle + 0x58 + (player << 4) + ((pass == 1 ? 1u : 0u) << 3);
            const double limit = app->getMemory<double>(nfs::u32(0x540450));
            auto clamp = [&](double size) {
                if (!(size >= limit))
                    return 0.5;
                return 1.0 >= size ? size : 1.0;  // never wider than a pixel
            };
            const float width = float(clamp(sizeX));
            const float height = float(clamp(sizeY));
            if (byte(flag) != 0)
            {
                float tailX = floatAt(previous), tailY = floatAt(previous + 4);
                if (betweenTicks)
                {
                    // The place kept lies one tick's way behind, the tail as far again.
                    const double keptX = tailX * kept + cx * (1.0 - kept);
                    const double keptY = tailY * kept + cy * (1.0 - kept);
                    tailX = float(2.0 * keptX - cx);
                    tailY = float(2.0 * keptY - cy);
                    putFloat(previous, float(keptX));
                    putFloat(previous + 4, float(keptY));
                }
                else
                {
                    const float half = floatAt(0x540458);
                    putFloat(previous, render::times(cx + tailX, half));
                    putFloat(previous + 4, render::times(cy + tailY, half));
                }
                app->getMemory<u32>(corners[0]) = asBits(tailX);
                app->getMemory<u32>(corners[1]) = asBits(tailX);
                app->getMemory<u32>(corners[0] + 4) = asBits(tailY);
                app->getMemory<u32>(corners[1] + 4) = asBits(tailY);
                putFloat(corners[2], cx + width);
                putFloat(corners[2] + 4, cy + height);
                putFloat(corners[3], cx - width);
                putFloat(corners[3] + 4, cy - height);
            }
            else
            {
                app->getMemory<u32>(corners[0]) = asBits(centre[0]);
                app->getMemory<u32>(corners[0] + 4) = asBits(centre[1]);
                putFloat(corners[1], cx + width);
                putFloat(corners[1] + 4, cy - height);
                putFloat(corners[2], cx + width);
                putFloat(corners[2] + 4, cy + height);
                app->getMemory<u32>(corners[3]) = asBits(centre[0]);
                putFloat(corners[3] + 4, cy + height);
                app->getMemory<u32>(previous) = asBits(centre[0]);
                app->getMemory<u32>(previous + 4) = asBits(centre[1]);
            }
            app->getMemory<nfs::u8>(flag) = 1;
        }
        else
        {
            const float a = render::times(floatAt(particle + 0x3c), sizeY);
            const float b = render::times(floatAt(particle + 0x38), sizeX);
            putFloat(corners[0], cx - a);
            putFloat(corners[0] + 4, cy + b);
            putFloat(corners[1], cx + b);
            putFloat(corners[1] + 4, cy + a);
            putFloat(corners[2], cx + a);
            putFloat(corners[2] + 4, cy - b);
            putFloat(corners[3], cx - b);
            putFloat(corners[3] + 4, cy - a);
        }
        for (int c = 0; c < 4; ++c)
            app->getMemory<nfs::u8>(corners[c] + 0x14) = screenCode(app, corners[c]);
        // The port's: a large square drawn as its texture's outline, three quads (trimmedParticle).
        const nfs::u32 records = byte(particle + 0x7c) == 0 ? trimmedParticle(app, cursor, colour >> 24) : 1;
        cursor += records * 0xa0;
        ++count;
    }

    if (count == 0)
        return finish();
    const nfs::u32 tailRecord = cursor - 0xa0;
    commitArena(app, slot, cursor - first);
    tail = tailRecord;
    head = slot;
    app->getMemory<u32>(tailRecord) = 0;
    finish();
}

namespace
{

}  // namespace

/* 0x4cb750: the drops on the view of one player (0x7f0bd0, 0x3200 bytes a
 * player, 200 drops of 64 bytes), drawn as screen-space quads hung on the
 * overlay list (0x4bbf80): each corner at +8.. +0x24 scaled to the screen,
 * depth 0 and 1/z 0x3f7fff00, the colour at +0x28 (scaled by the alpha
 * intensity slider when the drop's flags at +0x2c ask; the [0x7a3a58] & 0x40
 * test is forced on, the port's alpha intensity change), the flags and the
 * texture at +0x30.  Nothing under camera modes 8, 0xe and 0x12.
 *   the view (+4 its player) */
void dropsOf(App* app, u32 view)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    const nfs::u32 player = word(view + 4);
    const nfs::u32 alphaScale = nfs::u32(fp::toInteger<nfs::s32>(
        nfs::Float(M.mul(gameSettings(app).alphaIntensity, app->getMemory<double>(nfs::u32(0x540440))))));
    // The camera's mode, three times as the original reads it.
    auto cameraMode = [&]() -> nfs::u32 {
        const nfs::u32 first = word(0x5e10b8 + player * 4);
        if (first)
            return word(first);
        const nfs::u32 second = word(0x5e10b0 + player * 4);
        return second ? nfs::u32(word(second)) : 0u;
    };
    for (const nfs::u32 skipped : { 8u, 0xeu, 0x12u })
        if (cameraMode() == skipped)
            return;
    const double k1 = floatAt(0x56009c), k2 = floatAt(0x5600a0), c1 = floatAt(0x5600a4), c2 = floatAt(0x5600a8);
    const nfs::u32 drops = 0x7f0bd0 + player * 0x3200;
    for (nfs::u32 i = 0; i < 0xc8; ++i)
    {
        const nfs::u32 drop = drops + (i << 6);
        if (word(drop) == 0)
            continue;
        // 0x4bbf80 hands the size on to 0x4bbde0
        u32 polygon = 0;
        const u32 room = frontend::rendercars::host::openListTake(app, &polygon, 0xa0u);
        if (room == 0)
            return;
        nfs::u32 colour = word(drop + 0x28);
        if (1.0 > gameSettings(app).alphaIntensity && (byte(drop + 0x2c) & 1))
        {
            auto channel = [&](nfs::u32 at) {
                return (nfs::u32(nfs::s32(nfs::u32(byte(drop + at)) * alphaScale) >> 16)) & 0xff;
            };
            colour = channel(0x2b) << 24 | channel(0x2a) << 16 | channel(0x29) << 8 | channel(0x28);
        }
        app->getMemory<nfs::u16>(polygon + 4) = 0;
        app->getMemory<nfs::u16>(polygon + 6) = app->getMemory<nfs::u16>(drop + 0x2c);
        for (nfs::u32 c = 0; c < 4; ++c)
            app->getMemory<u32>(polygon + 8 + c * 4) = polygon + 0x20 + c * 0x20;
        app->getMemory<u32>(polygon + 0x18) = word(drop + 0x30);
        for (nfs::u32 c = 0; c < 4; ++c)
        {
            const nfs::u32 corner = polygon + 0x20 + c * 0x20;
            app->getMemory<float>(corner) = float(M.add(M.mul(floatAt(drop + 8 + c * 8), k1), c1));
            app->getMemory<u32>(corner + 8) = 0;
            app->getMemory<u32>(corner + 0xc) = 0x3f7fff00;
            app->getMemory<float>(corner + 4) = float(M.add(M.mul(floatAt(drop + 0xc + c * 8), k2), c2));
            app->getMemory<nfs::u8>(corner + 0x14) = screenCode(app, corner);
            app->getMemory<u32>(corner + 0x10) = colour;
        }
    }
}

/* 0x4cb2c0: the 600 particles moved on a frame.  Every live one moves by its
 * velocity times [0x540420]; on odd frames (and after 0x4cb220 for each
 * player first) it also ages: its spin turns it, bounced back off the
 * limits [0x540410]/[0x540418] where its kind (0x560b64, 128 bytes) says so
 * and damped; a swirling one (+0x44) swings its velocity round; its size
 * grows with age; every fourth frame its colour fades by its kind's; its
 * velocity is damped and falls by its kind's gravity; it loses a frame of
 * life, dies with its alpha, and one that spawns (+0x7e) hands a copy of
 * itself to 0x4cab60 as it dies.  Returns what the code hands back: the
 * last live particle's position, else what 0x4cb220 or the frame's parity
 * left. */
u32 moveParticlesOf(App* app)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    // As floats where that is the x87's (render::times).
    auto floatAt = [app](nfs::u32 address) -> float& { return *vec::floats(app, address); };
    auto putFloat = [app](nfs::u32 address, double value) { app->getMemory<float>(address) = float(value); };
    const nfs::u32 odd = word(0x7d3684) & 1;
    nfs::u32 moved = odd;  // the result: the last position moved, else what the fading or the parity left
    if (odd)
    {
        for (u32 player = 0; player < (gameSettings(app).playMode == 1 ? 2u : 1u); ++player)
        {
            moved = frontend::rendereffects::fadeParticles(app, player);
        }
    }
    const double step = app->getMemory<double>(nfs::u32(0x540420));
    const float quickStep = float(step);
    const bool stepFits = double(quickStep) == step;
    auto trig = [&](bool sine, nfs::u32 at) {
        const nfs::Float angle = fp::mul(nfs::Float(floatAt(at)),
                                             nfs::Float(app->getMemory<double>(nfs::u32(sine ? 0x54b6b0 : 0x54b6b8))));
        return double(sine ? fp::sin(angle) : fp::cos(angle));
    };
    for (nfs::u32 i = 0; i < 0x258; ++i)
    {
        const nfs::u32 p = 0x7ddfd0 + i * 0x80;
        const nfs::u32 life = word(p);
        if (life == 0)
            continue;
        const nfs::u32 velocity = p + 0x18;
        const nfs::u32 position = p + 0xc;
        if (odd)
        {
            const nfs::u32 kind = 0x560b64 + (word(p + 4) << 7);
            const float damping = floatAt(kind + 0x38);
            const nfs::u32 most = word(p + 8), lived = most - life;
            // Whole numbers that a float holds: rounded once, as on the x87.
            const float age = lived < 0x1000000 && most - 1 < 0x1000000
                                  ? float(nfs::s32(lived)) / float(nfs::s32(most))
                                  : float(M.div(double(nfs::s32(lived)), double(nfs::s32(most))));
            if (word(p + 0x44) & 0x7fffffff)
            {
                const double s = trig(true, p + 0x40);
                putFloat(p + 0x18, M.add(M.mul(s, floatAt(p + 0x48)), floatAt(p + 0x18)));
                const double c = M.mul(trig(false, p + 0x40), floatAt(p + 0x48));
                const float swirl = render::times(floatAt(p + 0x4c), damping);
                const float turn = render::times(damping, floatAt(p + 0x44));
                floatAt(p + 0x4c) = swirl;
                floatAt(p + 0x44) = turn;
                putFloat(p + 0x20, M.add(c, floatAt(p + 0x20)));
                floatAt(p + 0x48) += swirl;
                floatAt(p + 0x40) += turn;
            }
            const nfs::u32 spinBits = word(p + 0x34);
            if (spinBits & 0x7fffffff)
            {
                if (word(kind + 0x3c) != 0)
                {
                    const double spin = floatAt(p + 0x34);
                    const nfs::u32 size = (0.0 <= spin || spin != spin) ? spinBits : asBits(float(-spin));
                    const double angle = floatAt(p + 0x30);
                    nfs::u32 bounced;
                    if (angle > app->getMemory<double>(nfs::u32(0x540410)))
                        bounced = asBits(-asFloat(size));
                    else
                    {
                        bounced = angle >= app->getMemory<double>(nfs::u32(0x540418)) ? spinBits : size;
                    }
                    word(p + 0x34) = bounced;
                }
                floatAt(p + 0x30) += floatAt(p + 0x34);
                const double c = trig(false, p + 0x30);
                floatAt(p + 0x38) = float(c);
                const double s = trig(true, p + 0x30);
                floatAt(p + 0x3c) = float(s);
                floatAt(p + 0x34) = render::times(floatAt(p + 0x34), damping);
            }
            const float growth = floatAt(p + 0x2c), size = floatAt(p + 0x28), grown = growth * age;
            if (render::fitsProduct(grown, growth, age)) [[likely]]
                floatAt(p + 0x24) = grown + size;
            else
                putFloat(p + 0x24, M.add(M.mul(growth, age), size));
            if ((byte(0x7d3684) & 2) && word(kind + 0x50) != 0)
            {
                nfs::u8 from[4], fades[4], colour[4];
                std::memcpy(from, &byte(kind + 0x4c), 4);
                std::memcpy(fades, &byte(kind + 0x50), 4);
                // To nearest and even, as fistp does.
                if (0.0f <= age && age <= 1.0f) [[likely]]
                    for (int c = 0; c < 4; ++c)
                        colour[c] = nfs::u8(from[c] - asBits(float(nfs::s32(fades[c])) * age + 12582912.0f));
                else
                    for (int c = 0; c < 4; ++c)
                        colour[c] = nfs::u8(
                            from[c] - nfs::u8(fp::toInteger<nfs::s32>(nfs::Float(M.mul(double(fades[c]), age)))));
                std::memcpy(&byte(p + 0x54), colour, 4);
            }
            const float gravity = floatAt(kind + 0x2c);
            float* const v = &app->getMemory<float>(velocity);
            v[0] = render::times(v[0], damping);
            v[1] = render::times(damping, gravity + v[1]);
            v[2] = render::times(v[2], damping);
            word(p) = word(p) - 1;
            if (byte(p + 0x57) == 0)
                word(p) = 0;
            if (byte(p + 0x7e) != 0 && word(p) == 0)
            {
                // a copy of the particle for 0x4cab60 (ret 0x80)
                u32 copy[0x20];
                std::memcpy(copy, &app->getMemory<nfs::u8>(p), sizeof copy);
                frontend::simeffects::particleChildren(app, copy);
            }
        }
        float* const place = &app->getMemory<float>(position);  // and the velocity after it
        for (int k = 0; k < 3; ++k)
        {
            const float by = place[3 + k] * quickStep;
            if (stepFits && render::fitsProduct(by, place[3 + k], quickStep)) [[likely]]
                place[k] += by;
            else
                place[k] = float(M.add(M.mul(place[3 + k], step), place[k]));
        }
        moved = position;
    }
    return moved;
}

namespace
{

nfs::u32 scaleColour(nfs::u32 colour, nfs::u32 scale);

/* A screen record of the game's (0x20 bytes) held here: its words, and its clip code's byte at +0x14. */
struct ScreenRecord
{
    nfs::u32 words[8] = {};
    void setCode(nfs::u8 code) { std::memcpy(reinterpret_cast<nfs::u8*>(words) + 0x14, &code, 1); }
};

/* 0x492370: a light's glow -- a headlight's, a brake light's, a flasher's --
 * as a turned square in the sorted transparent buckets (0x4c7610).
 *   the view (matrix at +0x44, camera at +0x38); its seven stack words
 *   `words`: the light (0..2); its colour (3); its size (4); its depth (5, the
 *   light's own z when 0); added to that (6) (ret 0x1c)
 * Nothing for a size of 0 or less, beyond 300 or behind the view, or when the
 * point at the pushed depth is off the screen.  The colour is scaled by the
 * alpha intensity slider below 1 (the [0x7a3a58] & 0x40 test forced on,
 * the port's alpha intensity change); the square, of the size scaled by the
 * light's own 1/z, is turned by (1 + x/z) * [0x53bd00], its texture 0x8b4840.
 * The words are written as the original writes them.  The corners are copies
 * of the light's screen record, whose bytes past its clip code the code never
 * writes: 0 here (what its stack held, in the game), and nothing reads them --
 * the drawers write the texture's coordinates over +0x18 and +0x1c first.
 * Returns what the code hands back: fnstsw's over the view for a light left
 * out, the 1/z or x the inline clip code last read for one off the screen,
 * else 0x4c7610's; for one that is left out, beyond 300 or behind the view,
 * the code leaves a status word or an address there, which no caller reads: 0. */
u32 lightGlowOf(App* app, u32 view, u32 (&words)[7])
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    const double size = asFloat(words[4]);
    if (0.0 >= size)
        return 0;
    const float* m = &app->getMemory<float>(view + 0x44);
    const float p0 = asFloat(words[0]), p1 = asFloat(words[1]), p2 = asFloat(words[2]);
    float x = float(M.add(M.add(M.mul(p0, m[0]), M.mul(p1, m[3])), M.mul(p2, m[6])));
    float y = float(M.add(M.add(M.mul(p0, m[1]), M.mul(p1, m[4])), M.mul(p2, m[7])));
    float z = float(M.add(M.add(M.mul(p0, m[2]), M.mul(p1, m[5])), M.mul(p2, m[8])));
    x = float(M.add(x, floatAt(view + 0x38)));
    y = float(M.add(y, floatAt(view + 0x3c)));
    z = float(M.add(z, floatAt(view + 0x40)));
    if (nfs::s32(asBits(z)) > 0x43960000)  // past 300.0
        return 0;
    if (0.0 >= z)
        return 0;
    ScreenRecord record;
    projectToScreenOf(M, ScreenScales(app), record.words, x, y, z);
    const float projectedZ = z;
    record.setCode(screenCodeOf(app, record.words));
    const nfs::u32 lightInverse = record.words[3];
    if (!(words[5] & 0x7fffffff))
        words[5] = record.words[2];
    const double depth = M.add(asFloat(words[5]), asFloat(words[6]));
    words[5] = asBits(float(depth));
    record.words[3] = asBits(float(M.div(1.0, depth)));
    record.words[2] = words[5];
    const nfs::u8 code = screenCodeOf(app, record.words);
    record.setCode(code);
    if (code != 0)
    {
        // The result as the inline code left it: 1/z behind the near plane, else x
        const nfs::u32 inverse = record.words[3];
        const bool behind = (inverse & 0x80000000) || nfs::s32(inverse) >= nfs::s32(word(0x7d34f8));
        return behind ? inverse : record.words[0];
    }
    // [0x7a3a58] & 0x40 forced on (the port's alpha intensity change)
    const double alpha = gameSettings(app).alphaIntensity;
    if (1.0 > alpha)
    {
        const nfs::u32 scale = nfs::u32(fp::toInteger<nfs::s32>(
            nfs::Float(M.mul(alpha, app->getMemory<double>(nfs::u32(0x53bcf8))))));
        words[3] = scaleColour(words[3], scale);
    }
    record.words[4] = words[3];

    u32 polygon = 0;
    const u32 room = commitArena(app, polygon, 0xa0);
    if (room != 0)
    {
        const nfs::u32 corners[4] = { polygon + 0x20, polygon + 0x40, polygon + 0x60, polygon + 0x80 };
        const double slope = M.div(x, projectedZ);
        const double k1i = M.mul(floatAt(0x56009c), asFloat(lightInverse));
        const double k2i = M.mul(asFloat(lightInverse), floatAt(0x5600a0));
        const float width = float(M.mul(k1i, size));
        const float height = float(M.mul(size, k2i));
        app->getMemory<nfs::u16>(polygon + 4) = 0;
        app->getMemory<u32>(polygon) = 0;
        app->getMemory<nfs::u16>(polygon + 6) = 1;
        app->getMemory<u32>(polygon + 0x18) = 0x8b4840;
        for (nfs::u32 c = 0; c < 4; ++c)
            app->getMemory<u32>(polygon + 8 + c * 4) = corners[c];
        app->getMemory<u32>(polygon + 0x1c) = record.words[2];
        const float slopeFloat = float(slope);
        for (int c = 3; c >= 0; --c)
            std::memcpy(&app->getMemory<nfs::u8>(corners[c]), record.words, sizeof record.words);
        const float angle = float(M.mul(M.add(1.0, slopeFloat), app->getMemory<float>(nfs::u32(0x53bd00))));
        const nfs::Float turned = fp::mul(nfs::Float(angle), nfs::Float(app->getMemory<double>(nfs::u32(0x54b6b0))));
        const float sw = float(M.mul(double(fp::sin(turned)), width));
        const nfs::Float turnedToo = fp::mul(nfs::Float(angle), nfs::Float(app->getMemory<double>(nfs::u32(0x54b6b8))));
        const double ch = M.mul(double(fp::cos(turnedToo)), height);
        auto move = [&](nfs::u32 corner, double dx, double dy) {
            const double cx = floatAt(corner), cy = floatAt(corner + 4);
            app->getMemory<float>(corner) = float(M.add(cx, dx));
            app->getMemory<float>(corner + 4) = float(M.add(cy, dy));
        };
        // v0: x - sw, y + ch; v1: x + ch, y + sw; v2: x + sw, y - ch; v3: x - ch, y - sw
        {
            const double cx = floatAt(corners[0]), cy = floatAt(corners[0] + 4);
            app->getMemory<float>(corners[0]) = float(M.sub(cx, sw));
            app->getMemory<float>(corners[0] + 4) = float(M.add(cy, ch));
        }
        move(corners[1], ch, sw);
        {
            const double cx = floatAt(corners[2]), cy = floatAt(corners[2] + 4);
            app->getMemory<float>(corners[2]) = float(M.add(cx, sw));
            app->getMemory<float>(corners[2] + 4) = float(M.sub(cy, ch));
        }
        {
            const double cx = floatAt(corners[3]), cy = floatAt(corners[3] + 4);
            app->getMemory<float>(corners[3]) = float(M.sub(cx, ch));
            app->getMemory<float>(corners[3] + 4) = float(M.sub(cy, sw));
        }
        for (int c = 0; c < 4; ++c)
            app->getMemory<nfs::u8>(corners[c] + 0x14) = screenCode(app, corners[c]);
    }
    // with the bucket's start
    return sortedBucketsOf(app, polygon, word(0x7dcffc));
}

/* st(0) toward zero, then to an integer as fistp stores it (0x4dfd56). */
inline nfs::s32 truncated(double value)
{
    return fp::toInteger<nfs::s32>(std::trunc(value));
}

}  // namespace

/* 0x492980: a headlight's beam, a cone of quads between a ring at the lamp
 * and one out along the beam, in the sorted transparent buckets.
 *   the view (its camera at +8.. and +0x38.., matrix at +0x44);
 *   the stack's words: the lamp (x, y, z); the car's matrix; the colour; the
 *   length; the far ring's radius; the near one's; the texture's v; added to
 *   each quad's depth (ret 0x28), the floats as their bits
 * Nothing when Effects is low ([0x6fbc30] 2), for a beam of no length, or
 * from further than [0x53bd04].  The rings have 3 to 12 segments by how far
 * off the beam the camera looks, the colour fades as the camera looks into
 * it and by the alpha intensity slider (the [0x7a3a58] & 0x40 test forced on,
 * the port's alpha intensity change); a quad all off one side of the screen is
 * left out, the rest hung on a list, last first, each keyed by its deepest
 * corner.  The rings' records leave the bytes past their clip codes unwritten
 * (0 here, what the stack held in the game), which nothing reads. */
void headlightBeamOf(App* app, u32 view, u32 lampX, u32 lampY, u32 lampZ, u32 carMatrix, u32 colour,
                     u32 lengthBits, u32 farRadiusBits, u32 nearRadiusBits, u32 textureVBits, u32 depthBiasBits)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    const float lamp[3] = { asFloat(lampX), asFloat(lampY), asFloat(lampZ) };
    const float farRadius = asFloat(farRadiusBits);
    const float nearRadius = asFloat(nearRadiusBits);
    const float textureV = asFloat(textureVBits);
    const float depthBias = asFloat(depthBiasBits);
    u32 slot = 0;  // Render_GetTm's
    if (gameSettings(app).effectsLevel == 2 || !(lengthBits & 0x7fffffff))
        return;
    float d[3] = { float(M.sub(floatAt(view + 8), lamp[0])), float(M.sub(floatAt(view + 0xc), lamp[1])),
                   float(M.sub(floatAt(view + 0x10), lamp[2])) };
    const float distance = float(M.sqrt(M.add(M.add(M.mul(d[1], d[1]), M.mul(d[0], d[0])), M.mul(d[2], d[2]))));
    if (!(asBits(distance) & 0x7fffffff) || distance > double(floatAt(0x53bd04)))
        return;
    {
        const double inverse = M.div(1.0, distance);
        d[0] = float(M.mul(d[0], inverse));
        d[1] = float(M.mul(d[1], inverse));
        d[2] = float(M.mul(inverse, d[2]));
    }
    auto dot = [&](nfs::u32 w) {
        const float* v = &app->getMemory<float>(w);
        return float(M.add(M.add(M.mul(d[0], v[0]), M.mul(d[1], v[1])), M.mul(d[2], v[2])));
    };
    const float c1 = dot(carMatrix + 0x18);
    const float c2 = dot(carMatrix);
    const float c3 = dot(carMatrix + 0xc);
    const double k8 = floatAt(0x53bd08);
    const double segments = M.mul(M.sub(1.0, M.mul(distance, floatAt(0x53bd10))), floatAt(0x53bd14));
    const float start = float(M.mul(k8, M.sub(M.sub(floatAt(0x53bd0c), M.mul(c2, k8)), M.mul(c3, k8))));
    const nfs::s32 raw = truncated(segments);
    const nfs::s32 n = raw > 12 ? 12 : (raw >= 3 ? raw : 3);
    const nfs::s32 count = n + 1;

    // 0x4ea9c0: the half angle of the cone
    double angle;
    {
        angle = M.mul(double(fp::atan(nfs::Float(asFloat(lengthBits)), nfs::Float(nearRadius))),
                       app->getMemory<double>(nfs::u32(0x54b6c0)));
    }
    const float spread = float(M.mul(angle, floatAt(0x53bd18)));
    float width;
    if (!(1.0 < spread || spread != spread) && floatAt(0x53bd1c) > spread)
        width = asFloat(0x3d4ccccd);
    else
        width = 1.0 >= spread ? spread : 1.0f;
    if (!(M.sub(1.0, width) >= c1))
    {
        const double into = M.sub(c1, M.sub(1.0, width));
        const double fade = M.sub(1.0, M.mul(M.div(1.0, width), into));
        const nfs::u32 a = nfs::u32(truncated(M.mul(double((colour >> 24) & 0xff), fade))) & 0xff;
        const nfs::u32 r = nfs::u32(truncated(M.mul(double((colour >> 16) & 0xff), fade))) & 0xff;
        const nfs::u32 b = nfs::u32(truncated(M.mul(double(colour & 0xff), fade))) & 0xff;
        const nfs::u32 g = nfs::u32(truncated(M.mul(fade, double((colour >> 8) & 0xff)))) & 0xff;
        colour = a << 24 | r << 16 | g << 8 | b;
    }
    // [0x7a3a58] & 0x40 forced on (the port's alpha intensity change)
    const double alpha = gameSettings(app).alphaIntensity;
    if (1.0 > alpha)
        colour = scaleColour(colour, nfs::u32(fp::toInteger<nfs::s32>(
                                         nfs::Float(M.mul(alpha, app->getMemory<double>(nfs::u32(0x53bd20)))))));
    const float step = float(M.div(1.0, double(n)));

    // The two rings: points round the beam, to the car, the world, the view, the screen; at the same angles.
    double cosines[13], sines[13];
    {
        const nfs::Float cosineTurn(app->getMemory<double>(nfs::u32(0x54b6b8)));
        const nfs::Float sineTurn(app->getMemory<double>(nfs::u32(0x54b6b0)));
        float a = start;
        for (nfs::s32 i = 0; i < count; ++i)
        {
            cosines[i] = double(fp::cos(fp::mul(nfs::Float(a), cosineTurn)));
            sines[i] = double(fp::sin(fp::mul(nfs::Float(a), sineTurn)));
            a = float(M.add(a, step));
        }
    }
    const PointTurn toWorld(&app->getMemory<float>(carMatrix), lamp);
    const PointTurn toView(&app->getMemory<float>(view + 0x44), &app->getMemory<float>(view + 0x38));
    const ScreenScales screen(app);
    auto ring = [&](ScreenRecord* records, float radius, bool lit) {
        for (nfs::s32 i = 0; i < count; ++i)
        {
            const float p[3] = { float(M.mul(cosines[i], radius)), float(M.mul(sines[i], radius)),
                                 lit ? 0.0f : asFloat(lengthBits) };
            float q[3], w[3];
            toWorld(p, q);
            toView(q, w);
            ScreenRecord& record = records[i];
            projectToScreenOf(M, screen, record.words, w[0], w[1], w[2]);
            record.setCode(screenCodeOf(app, record.words));
            record.words[4] = lit ? colour : 0;
            record.words[6] = asBits(float(M.div(double(i), double(n))));
            record.words[7] = asBits(lit ? float(M.sub(1.0, textureV)) : -textureV);
        }
    };
    ScreenRecord nearRing[13], farRing[13];
    ring(nearRing, nearRadius, false);
    ring(farRing, farRadius, true);

    // A ring record's clip code.
    auto codeOf = [](const ScreenRecord& record) { return nfs::u8(record.words[5]); };
    nfs::u32 head = 0;
    for (nfs::s32 j = 0; j < n; ++j)
    {
        const u32 room = commitArena(app, slot, 0xa0);
        if (room == 0)
            return;
        const nfs::u32 polygon = slot;
        const ScreenRecord* sources[4] = { &nearRing[j + 1], &nearRing[j], &farRing[j], &farRing[j + 1] };
        const nfs::u8 shared = codeOf(*sources[0]) & codeOf(*sources[1]) & codeOf(*sources[2]) & codeOf(*sources[3]);
        if (shared)
        {
            slot = head;
            continue;
        }
        app->getMemory<nfs::u16>(polygon + 4) = 0;
        word(polygon) = head;
        app->getMemory<nfs::u16>(polygon + 6) = 3;
        word(polygon + 0x18) = 0x8b47e8;
        for (nfs::u32 c = 0; c < 4; ++c)
        {
            word(polygon + 8 + c * 4) = polygon + 0x20 + c * 0x20;
            std::memcpy(&app->getMemory<nfs::u8>(polygon + 0x20 + c * 0x20), sources[c]->words, 0x20);
        }
        const double z0 = floatAt(polygon + 0x28), z1 = floatAt(polygon + 0x48);
        const double z2 = floatAt(polygon + 0x68), z3 = floatAt(polygon + 0x88);
        const double z23 = z2 > z3 ? z2 : z3;
        const double z123 = z1 > z23 ? z1 : z23;
        const double deepest = z0 > z123 ? z0 : z123;
        app->getMemory<float>(polygon + 0x1c) = float(M.add(deepest, depthBias));
        head = polygon;
    }
    // with the bucket's start
    sortedBucketsOf(app, slot, word(0x7dcffc));
}

namespace
{

float viewZoom(nfs::App* app, nfs::u32 view);

}  // namespace

/* 0x4bb5d0: which model a car is drawn with in a view pass.
 *   the view; the car; where its mean depth goes
 * -1 (not drawn) for a car not to be drawn (+0x89 clear, +0x88 set), for the
 * view's own car under the in-car and bumper cameras or in the mirror, for one
 * whose block is out of view (0x41e070), and for one whose box -- its eight
 * corners from the half sizes at +0x114, turned by its matrix (+0xc0) and the
 * view's, projected into 0x7a3bf0 -- is wholly off one side of the screen;
 * otherwise 0 to 3 by the mean depth of the corners against the Car Detail
 * row of 0x55fdf4 (times 0.75 in split screen or at night, times the camera's
 * zoom), or -1 past the last.  The port's mirror detail change: the mirror's
 * cars at the main view's distances, without the game's 0.6 for it
 * ([0x540138]). */
u32 carDetailOf(App* app, u32 view, u32 car, u32 out)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    const float zoom = viewZoom(app, view);
    if (!byte(car + 0x89) || byte(car + 0x88) != 0)
        return 0xffffffff;
    if (carstate::carOfCamera(app, word(view + 4)) == car)
    {
        const u32 mode = carstate::modeOfCamera(app, word(view + 4));
        if (mode == 1 || word(view) == 1 || mode == 2)
            return 0xffffffff;
    }
    if (!track::blockDrawn(app, view, nfs::u32(nfs::s32(word(car + 0x1c)) >> 3)))
        return 0xffffffff;
    app->getMemory<u32>(out) = 0;
    const nfs::u32 row = 0x55fdf4 + (gameSettings(app).detailLevel << 4);
    float t[4] = { floatAt(row), floatAt(row + 4), floatAt(row + 8), floatAt(row + 0xc) };
    if (gameSettings(app).playMode == 1 || gameSettings(app).night != 0)
    {
        const double k = app->getMemory<double>(nfs::u32(0x540130));
        t[1] = float(M.mul(t[1], k));
        t[2] = float(M.mul(k, t[2]));
        t[0] = float(M.mul(t[0], k));
    }
    if (asBits(zoom) != 0x3f800000)
    {
        for (int i = 0; i < 3; ++i)
            t[i] = float(M.mul(t[i], zoom));
        t[3] = float(M.mul(zoom, t[3]));
    }
    const float e0 = floatAt(car + 0x114), e1 = floatAt(car + 0x118), e2 = floatAt(car + 0x11c);
    const float corners[8][3] = { { -e0, e1, e2 },  { e0, e1, e2 },  { e0, e1, -e2 },  { -e0, e1, -e2 },
                                  { -e0, -e1, e2 }, { e0, -e1, e2 }, { e0, -e1, -e2 }, { -e0, -e1, -e2 } };
    // the car's place in the view (0x4e0430) and its matrix turned by the view's (0x4e0280)
    const float* v = &app->getMemory<float>(view + 0x44);
    float place[3];
    PointTurn(v, &app->getMemory<float>(view + 0x38))(&app->getMemory<float>(car + 0x98), place);
    const float* turn = &app->getMemory<float>(car + 0xc0);
    float r[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r[i * 3 + j] = float(M.add(M.add(M.mul(turn[i * 3], v[j]), M.mul(turn[i * 3 + 1], v[3 + j])),
                                        M.mul(turn[i * 3 + 2], v[6 + j])));
    const PointTurn toView(r, place);
    const ScreenScales screen(app);
    float sum = 0.0f;
    for (int i = 0; i < 8; ++i)
    {
        float p[3];
        toView(corners[i], p);
        const nfs::u32 record = 0x7a3bf0 + nfs::u32(i) * 0x20;
        projectToScreen(app, M, screen, record, p[0], p[1], p[2]);
        app->getMemory<nfs::u8>(record + 0x14) = screenCode(app, record);
        sum = float(M.add(sum, p[2]));
    }
    const nfs::u32 near = byte(0x7a3c04) & byte(0x7a3c24) & byte(0x7a3c44);
    if ((near & byte(0x7a3c64)) && (byte(0x7a3c84) & byte(0x7a3ca4) & byte(0x7a3cc4) & byte(0x7a3ce4)))
        return 0xffffffff;
    const float mean = float(M.mul(sum, app->getMemory<double>(nfs::u32(0x540140))));
    app->getMemory<u32>(out) = asBits(mean);
    if ((asBits(t[0]) & 0x7fffffff) && !(mean >= t[0]))
        return 0;
    for (int i = 1; i < 4; ++i)
        if (!(mean >= t[i]))
            return nfs::u32(i);
    return 0xffffffff;
}

namespace
{

/* 0x4dbef0: an object's vertices to the screen with their colours.
 *   the matrix; the move; the count; the vertices in,
 *   12 bytes each; [esp+4]  the colours; [esp+8]  the screen records out,
 *   0x20 bytes each (ret 8)
 * More than 20 go to 0x4bf4c0 (objectVertices) at once, fewer
 * one by one, turned, moved and projected inline; each record then takes its
 * colour at +0x10.  The matrix and the move are where the caller holds them. */
void objectVerticesListOf(App* app, const float* m, const float* t, u32 count, u32 vertices,
                          u32 colours, u32 out)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    if (nfs::s32(count) > 0x14)
    {
        objectVerticesPainted(app, i32(count), vertices, m, t, colours, out);
        return;
    }
    if (count == 0)
        return;
    const PointTurn toView(m, t);
    const ScreenScales screen(app);
    const auto one = [&](u32 k) {
        const u32 to = out + k * 0x20;
        float p[3];
        toView(&app->getMemory<float>(vertices + k * 0xc), p);
        p[2] = offCameraPlane(p[2]);
        projectToScreen(app, M, screen, to, p[0], p[1], p[2]);
        app->getMemory<nfs::u8>(to + 0x14) = screenCode(app, to);
    };
    bool done = false;
#if defined(__ARM_NEON)
    if (count >= 4)
        done = objectVerticesByFours(app, ObjectFrame(app, m, t), i32(count), vertices, out, nullptr, one);
#endif
    for (u32 k = 0; k < count && !done; ++k)
        one(k);
    for (u32 k = 0; k < count; ++k)
        app->getMemory<u32>(out + k * 0x20 + 0x10) = word(colours + k * 4);
}

/* 0x41b640: the polygons of a piece of an object, four corners each, as
 * records for the frame's polygon list -- as 0x41b300 does for the track,
 * written one after another at `record`, with the corners taken the other way
 * round: `count` polygons at `polygon`, 14 bytes each, their corners among
 * the vertex records at `base`, 0x20 bytes each.  Returns how many records
 * were written. */
u32 objectRecordsOf(App* app, nfs::s32 count, u32 polygon, u32 record, u32 base)
{
    const SingleMath M;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto half = [app](nfs::u32 address) { return app->getMemory<nfs::u16>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    auto floatAt = [app](nfs::u32 address) -> float { return app->getMemory<float>(address); };
    nfs::u32 written = 0;
    const double farthest = floatAt(word(0x5dd830) + 0x30);
    const nfs::u32 textures = word(0x552df4);
    for (nfs::s32 i = 0; i < count; ++i, polygon += 0xe)
    {
        const nfs::u32 v0 = base + (nfs::u32(nfs::s32(word(polygon)) >> 16) << 5);
        const nfs::u32 v1 = base + (nfs::u32(nfs::s32(nfs::s16(half(polygon)))) << 5);
        const nfs::u32 v2 = base + (nfs::u32(nfs::s32(word(polygon + 4)) >> 16) << 5);
        const nfs::u32 v3 = base + (nfs::u32(nfs::s32(word(polygon + 2)) >> 16) << 5);
        const nfs::u8 flags8 = byte(polygon + 0xc);
        const nfs::u32 c0 = byte(v0 + 0x14), c1 = byte(v1 + 0x14), c2 = byte(v2 + 0x14), c3 = byte(v3 + 0x14);
        if (c0 & c1 & c2 & c3)
            continue;
        const double z0 = floatAt(v0 + 8);
        if (z0 > farthest)
            continue;
        if (!(flags8 & 0x10) && !((c0 | c1 | c2 | c3) & 0x10))
        {
            const CrossProducts p = crossProducts(floatAt(v2 + 4), floatAt(v1 + 4), floatAt(v0), floatAt(v1),
                                                  floatAt(v0 + 4), floatAt(v1 + 4), floatAt(v2), floatAt(v1));
            const nfs::u32 back = (p.two < p.one || p.two != p.two || p.one != p.one) ? 1 : 0;
            if (back ^ word(0x554e4c))
            {
                const CrossProducts q = crossProducts(floatAt(v3 + 4), floatAt(v2 + 4), floatAt(v0), floatAt(v2),
                                                      floatAt(v0 + 4), floatAt(v2 + 4), floatAt(v3), floatAt(v2));
                const nfs::u32 backToo = (q.two < q.one || q.two != q.two || q.one != q.one) ? 1 : 0;
                if (backToo ^ word(0x554e4c))
                    continue;
            }
        }
        word(record + 0x10) = v2;
        word(record + 8) = v0;
        word(record + 0xc) = v1;
        word(record + 0x14) = v3;
        word(record) = record + 0x20;
        app->getMemory<nfs::u16>(record + 6) = 0;
        word(record + 0x18) = textures + nfs::u32(nfs::s32(word(polygon + 6)) >> 16) * 47;
        app->getMemory<nfs::u16>(record + 4) = 0;
        if (flags8 & 1)
            byte(record + 6) = nfs::u8(byte(record + 6) | 4);
        auto depthSum = [&]() {
            return M.mul(M.add(M.add(M.add(floatAt(v0 + 8), floatAt(v1 + 8)), floatAt(v2 + 8)), floatAt(v3 + 8)),
                         app->getMemory<double>(nfs::u32(0x536c9c)));
        };
        if ((byte(0x7a3a58) & 6) && gameSettings(app).nearPolygons != 0)
        {
            if (!(depthSum() >= app->getMemory<double>(nfs::u32(0x536ca4))))
                byte(record + 6) = nfs::u8(byte(record + 6) | 8);
        }
        if (flags8 & 4)
        {
            const nfs::u8 animation = byte(polygon + 0xd);
            nfs::u32 frames, step, unused, phase;
            signedDivide(nfs::s32(word(0x7d3684)), nfs::s32(animation >> 3), frames, unused);
            signedDivide(nfs::s32(frames), nfs::s32(animation & 7), step, phase);
            NFS2_USE(step);
            word(record + 0x18) = textures + (phase + nfs::u32(nfs::s32(word(polygon + 8)) >> 16)) * 47;
        }
        if (byte(word(record + 0x18) + 0x28) & 2)
        {
            const nfs::u32 colour = word(0x552e1c);
            word(v0 + 0x10) = colour;
            word(v1 + 0x10) = colour;
            word(v2 + 0x10) = colour;
            word(v3 + 0x10) = colour;
            byte(record + 6) = nfs::u8(byte(record + 6) | 1);
            app->getMemory<float>(record + 0x1c) = float(depthSum());
        }
        record += 0x20;
        ++written;
    }
    return written;
}

/* The game's small vector helpers (Watcom-style register calls, used from
 * dozens of places, the physics and the opponents' driving among them): each
 * element as the emulated x87 has it in the precision it is in. */

}  // namespace

/* 0x4e0050's work: `count` vectors from `in` times `scale` into `out`, each read whole before it
 * is written. */
void vec::scale(i32 count, const float* in, const nfs::Extended& scale, float* out)
{
    // As floats while the scale is one and it and the vector are inBand: the x87's bits.
    const float quick = float(scale.value);
    if (!nfs::ExtendedMode::s_on && double(quick) == scale.value && inBand(quick))
        for (; count > 0 && allInBand(in, 3); --count, in += 3, out += 3)
        {
            const float x = in[0], y = in[1], z = in[2];
            out[0] = x * quick;
            out[1] = y * quick;
            out[2] = z * quick;
        }
    if (count <= 0)
        return;
    atRacePrecision([&](const auto& M) {
        const auto by = M.of(scale);
        for (i32 k = 0; k < count; ++k, in += 3, out += 3)
        {
            const float x = in[0], y = in[1], z = in[2];
            out[0] = float(M.mul(x, by));
            out[1] = float(M.mul(y, by));
            out[2] = float(M.mul(z, by));
        }
    });
}

void scaleVectorList(App* app, i32 count, u32 in, const nfs::Extended& scale, u32 out)
{
    vec::scale(count, &app->getMemory<float>(in), scale, &app->getMemory<float>(out));
}

/* 0x4dffb0 (Add) and 0x4e0000's work: `count` vectors from `in`, each with the one at `by`,
 * into `out`, each read whole before it is written.  The sum of two floats stored as a float is the x87's at
 * either precision and of any two: it is exact where it is small, and an infinity where theirs is past a float. */
template <bool Add>
void vec::offset(i32 count, const float* in, const float* by, float* out)
{
    for (i32 k = 0; k < count; ++k, in += 3, out += 3)
    {
        const float a0 = in[0], a1 = in[1], a2 = in[2];
        const float b0 = by[0], b1 = by[1], b2 = by[2];
        out[0] = Add ? a0 + b0 : a0 - b0;
        out[1] = Add ? a1 + b1 : a1 - b1;
        out[2] = Add ? a2 + b2 : a2 - b2;
    }
}

template <bool Add>
void offsetVectorList(App* app, i32 count, u32 in, u32 by, u32 out)
{
    vec::offset<Add>(count, &app->getMemory<float>(in), &app->getMemory<float>(by), &app->getMemory<float>(out));
}

// Both made here, for the other files' calls (native_vertices.h).
template void vec::offset<true>(i32 count, const float* in, const float* by, float* out);
template void vec::offset<false>(i32 count, const float* in, const float* by, float* out);
template void offsetVectorList<true>(App* app, i32 count, u32 in, u32 by, u32 out);
template void offsetVectorList<false>(App* app, i32 count, u32 in, u32 by, u32 out);

/* 0x4e06a0's work: the length of the vector at `vector`, as wide as the x87 holds it. */
nfs::ExtendedResult vec::length(const float* v)
{
    if (!nfs::ExtendedMode::s_on && allInBand(v, 3)) [[likely]]
        return nfs::ExtendedResult(double(std::sqrt(v[1] * v[1] + v[0] * v[0] + v[2] * v[2])));
    return atRacePrecision([&](const auto& M) {
        return M.sqrt(M.add(M.add(M.mul(v[1], v[1]), M.mul(v[0], v[0])), M.mul(v[2], v[2])));
    });
}

nfs::ExtendedResult vectorLength(App* app, u32 vector)
{
    return vec::length(&app->getMemory<float>(vector));
}

/* 0x4e01c0's work: the vector at `from` divided by its length into `to` (a zero one as the x87
 * divides it), read whole before it is written. */
void vec::unit(const float* from, float* to)
{
    /* As floats where the three are inBand and not all zero: the length is 2^-60 .. 2^62, so a product with its inverse
     * is a normal float: the x87's bits. */
    if (!nfs::ExtendedMode::s_on && allInBand(from, 3)) [[likely]]
    {
        const float x = from[0], y = from[1], z = from[2];
        const float length = std::sqrt(y * y + x * x + z * z);
        if (length != 0.0f) [[likely]]
        {
            const float inverse = 1.0f / length;
            to[0] = x * inverse;
            to[1] = y * inverse;
            to[2] = inverse * z;
            return;
        }
    }
    atRacePrecision([&](const auto& M) {
        const auto inverse = M.div(1.0, vec::length(from));
        const float x = from[0], y = from[1], z = from[2];
        to[0] = float(M.mul(x, inverse));
        to[1] = float(M.mul(y, inverse));
        to[2] = float(M.mul(inverse, z));
    });
}

void makeUnitVector(App* app, u32 from, u32 to)
{
    vec::unit(&app->getMemory<float>(from), &app->getMemory<float>(to));
}

namespace
{

/* The view's zoom (0x4227e0): the camera record's +0x54 for the main view
 * when it is set, else 1. */
float viewZoom(nfs::App* app, nfs::u32 view)
{
    if (app->getMemory<nfs::u32>(view) != 0)
        return 1.0f;
    const nfs::u32 index = app->getMemory<nfs::u32>(view + 4) * 4;
    nfs::u32 camera = app->getMemory<nfs::u32>(0x5e10b8 + index);
    if (!camera)
        camera = app->getMemory<nfs::u32>(0x5e10b0 + index);
    const nfs::u32 zoom = app->getMemory<nfs::u32>(camera + 0x54);
    return (zoom & 0x7fffffff) ? asFloat(zoom) : 1.0f;
}

/* What boxOutsideOf reads for a box: its view's zoom, held to 1, the screen's projection -- [0x56009c] to
 * [0x5600a8] -- and bounds, the matrix and the move. */
struct BoxView
{
    float scale;
    float k1, k2, c1, c2;
    nfs::s32 nearest, top, bottom, left, right;
    const float* m;
    const float* t;

    BoxView(App* app, u32 view, u32 matrix, u32 move)
        : k1(app->getMemory<float>(nfs::u32(0x56009c))), k2(app->getMemory<float>(nfs::u32(0x5600a0))),
          c1(app->getMemory<float>(nfs::u32(0x5600a4))), c2(app->getMemory<float>(nfs::u32(0x5600a8))),
          nearest(bound(app, 0x7d34f8)), top(bound(app, 0x7d3504)), bottom(bound(app, 0x7d3500)),
          left(bound(app, 0x7d34fc)), right(bound(app, 0x7d350c)), m(&app->getMemory<float>(matrix)),
          t(&app->getMemory<float>(move))
    {
        const float zoom = viewZoom(app, view);
        scale = 1.0f >= zoom ? zoom : 1.0f;
    }

    static nfs::s32 bound(App* app, u32 at) { return nfs::s32(nfs::u32(app->getMemory<nfs::u32>(at))); }

    /* Whether floats give the box of `corners` the x87's answer: every number of it in chainBand, the screen's middle
     * no zero, and 1/z looked at further only under 2^41.  A turned and moved corner is a float's then, zero or 2^-103
     * and more, and its 1/z a normal float; what 1/z and it are multiplied to is a float's too, or is swallowed by the
     * middle added to it, or is past all floats both ways; and |x| times the zoom, where that is under a float's
     * range, is compared with a z that is far from it. */
    bool asFloats(const float* corners) const
    {
        return nearest < 0x54000000 && chainBandNonzero(c1) && chainBandNonzero(c2)
               && allChainBand({ scale, k1, k2 }) && allChainBand(m, 9) && allChainBand(t, 3) && allChainBand(corners, 12);
    }
};

/* 0x41bf30: whether a box -- four corners -- lies wholly outside the view.
 *   the view; the four corners, 12 bytes each; a 3x3 matrix;
 *   a move
 * Each corner is turned and moved (as 0x4e0430 does it), its 1/z and screen
 * position worked out from [0x56009c..a8], and its clip code from the screen
 * bounds at [0x7d34f8..0x7d350c], compared as integers; then x becomes |x|
 * times the zoom, held to 1.  Returns 1 when every corner has |x| beyond its z
 * and the four share a clip bit, else 0.  Only its stack is written. */
template <typename Math>
u32 boxOutsideWith(const Math& M, const BoxView& view, const float* corners)
{
    const float scale = view.scale, k1 = view.k1, k2 = view.k2, c1 = view.c1, c2 = view.c2;
    const float* const m = view.m;
    const float* const t = view.t;
    // Corner `i`'s place along the view's axis `j`: turned, then moved.
    auto along = [&](int i, int j) {
        const float* v = corners + i * 3;
        return float(M.add(t[j], float(M.add(M.add(M.mul(v[0], m[j]), M.mul(v[1], m[3 + j])), M.mul(v[2], m[6 + j])))));
    };
    /* A box is outside only when all four corners pass both tests, and nothing but the answer is kept: so the
     * first corner that fails ends it, the cheap test of all four first. */
    float xs[4], zs[4];
    for (int i = 0; i < 4; ++i)
    {
        const float x = along(i, 0);
        float z = along(i, 2);
        if (!(asBits(z) & 0x7fffffff))
            z = asFloat(0x37800080);
        const float size = (0.0f <= x || x != x) ? x : -x;
        if (!(float(M.mul(size, scale)) > z))
            return 0;
        xs[i] = x;
        zs[i] = z;
    }
    nfs::u8 shared = 0xff;
    for (int i = 0; i < 4; ++i)
    {
        const float x = xs[i], z = zs[i];
        const float inverse = float(M.div(1.0f, z));
        const nfs::u32 inverseBits = asBits(inverse);
        nfs::u8 code = 0x10;
        if (!(inverseBits & 0x80000000) && nfs::s32(inverseBits) < view.nearest)
        {
            const float y = along(i, 1);
            const float sx = float(M.add(M.mul(M.mul(k1, inverse), x), c1));
            const float sy = float(M.add(M.mul(M.mul(k2, inverse), y), c2));
            code = 0;
            const nfs::u32 yb = asBits(sy);
            if ((yb & 0x80000000) || nfs::s32(yb) < view.top)
                code |= 8;
            else if (nfs::s32(yb) > view.bottom)
                code |= 4;
            const nfs::u32 xb = asBits(sx);
            if ((xb & 0x80000000) || nfs::s32(xb) < view.left)
                code |= 1;
            else if (nfs::s32(xb) > view.right)
                code |= 2;
        }
        shared &= code;
        if (!shared)
            return 0;
    }
    return 1;
}

u32 boxOutsideOf(App* app, u32 view, u32 corners, u32 matrix, u32 move)
{
    const BoxView seen(app, view, matrix, move);
    const float* const box = &app->getMemory<float>(corners);
    return seen.asFloats(box) ? boxOutsideWith(FloatMath(), seen, box) : boxOutsideWith(SingleMath(), seen, box);
}

/* The brightness the projected light is scaled by (0x41a120), applied to a
 * colour as 0x41a3e0 darkens one. */
nfs::u32 scaleColour(nfs::u32 colour, nfs::u32 scale)
{
    const nfs::u32 clamped = nfs::s32(scale) >= 0x10000 ? 0xffff : scale;
    const nfs::u32 level = (clamped >> 8) & 0xff;
    const nfs::u32 redBlue = (colour & 0xff00ff) * level;
    const nfs::u32 alphaGreen = ((colour & 0xff00ff00) >> 8) * level;
    return (alphaGreen & 0xff00ff00) | ((redBlue >> 8) & 0xff00ff);
}

/* 0x41a360 and the 0x41a120 it calls: one triangle of a piece of track for
 * the projected headlight pass.
 *   where in Render_GetTm's buffer the polygon goes (`cursor`); the
 *   first corner's record (0x1c bytes: +0 and +0xc, +0x10 the texture
 *   coordinates of the light, +4 a clip byte, +8 the vertex, +0x14 colour);
 *   [esp+4], [esp+8]  the other two (ret 8)
 * Nothing when the records share a clip bit or one has bit 0x20, or when the
 * vertices share one; otherwise a polygon of 0xa0 bytes -- kind 1/0x13, the
 * light's texture 0x8b4814, the three vertices copied after it with the
 * records' coordinates and colours, the colours scaled by [0x6fbc38] when
 * that is below 1 (the alpha intensity slider; the game's [0x7a3a58] & 0x40
 * test is forced on by the port's alpha intensity change) -- and the slot moves on past it
 * unless the three colours' alpha is all below 8.  Returns 1 when it moved. */
u32 projectedTriangleOf(App* app, u32& cursor, u32 a, u32 b, u32 c, bool fromInside)
{
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto byte = [app](nfs::u32 address) { return app->getMemory<nfs::u8>(address); };
    const nfs::u32 records[3] = { a, b, c };
    const nfs::u8 ca = byte(records[0] + 4), cb = byte(records[1] + 4), cc = byte(records[2] + 4);
    if ((ca & cb & cc) || ((ca | cb | cc) & 0x20))
        return 0;

    // 0x41a120, with the records as copied to its stack
    nfs::u32 vertexOf[3], recordWords[3][7];
    for (int i = 0; i < 3; ++i)
    {
        for (int w = 0; w < 7; ++w)
            recordWords[i][w] = word(records[i] + nfs::u32(w) * 4);
        vertexOf[i] = recordWords[i][2];
    }
    const nfs::u32 polygon = cursor;
    const nfs::u8 codes[3] = { byte(vertexOf[0] + 0x14), byte(vertexOf[1] + 0x14), byte(vertexOf[2] + 0x14) };
    const nfs::u8 shared = codes[0] & codes[1] & codes[2];
    if (shared && !(fromInside && (shared & 0x10)))
        return 0;
    const nfs::u32 copies[3] = { polygon + 0x20, polygon + 0x40, polygon + 0x60 };
    app->getMemory<nfs::u16>(polygon + 4) = 1;
    word(polygon + 0x18) = 0x8b4814;
    // port: with the mark of one that comes nearer than the near plane (nearPieceDrawn).
    app->getMemory<nfs::u16>(polygon + 6) = fromInside && ((codes[0] | codes[1] | codes[2]) & 0x10) ? 0x113 : 0x13;
    word(polygon) = polygon + 0xa0;
    word(polygon + 8) = copies[0];
    word(polygon + 0xc) = copies[1];
    word(polygon + 0x10) = copies[2];
    for (int i = 0; i < 3; ++i)
        std::memmove(&app->getMemory<nfs::u8>(copies[i]), &app->getMemory<nfs::u8>(vertexOf[i]), 0x20);
    // The [0x7a3a58] & 0x40 test is forced on (the port's alpha intensity change).
    const double brightness = gameSettings(app).alphaIntensity;
    if (1.0 > brightness)
    {
        const nfs::u32 scale = nfs::u32(fp::toInteger<nfs::s32>(
            nfs::Float(SingleMath().mul(brightness, app->getMemory<double>(nfs::u32(0x536c6c))))));
        for (int i = 0; i < 3; ++i)
            recordWords[i][5] = scaleColour(recordWords[i][5], scale);
    }
    for (int i = 0; i < 3; ++i)
    {
        word(copies[i] + 0xc) = recordWords[i][0];
        word(copies[i] + 0x18) = recordWords[i][3];
        word(copies[i] + 0x1c) = recordWords[i][4];
        word(copies[i] + 0x10) = recordWords[i][5];
    }
    const nfs::u32 alpha = (word(copies[0] + 0x10) | word(copies[1] + 0x10) | word(copies[2] + 0x10)) >> 24;
    if (alpha < 8)
        return 0;
    cursor = polygon + 0xa0;
    return 1;
}

/* polygonShows of a part's polygons, from its table and its vertices at `from`: the numbers of those that show put to
 * `numbers`, kCut on those that `kOff` some corner is off the screen by its clip code; without kOff no vertex of the
 * part is.  How many show. */
template <bool kOff>
nfs::u32 polygonsShown(App* app, const ModelPart& part, const nfs::u8* from, nfs::u16* numbers)
{
    using Facet = ModelPart::Facet;
    const Facet* const facets = part.facets.data();
    const nfs::u32 polygons = part.polygons;
    const nfs::u32 flipped = app->getMemory<nfs::u32>(0x554e4c);
    nfs::u32 shown = 0, i = 0;
    /* The polygon's number down, and kept if it faces the view, one of its sides is turned to it, and its corners'
     * clip codes are not all off one side. */
    const auto codeAt = [from](nfs::u64 names, nfs::u32 k) {
        nfs::u32 code;
        std::memcpy(&code, from + Facet::placeOf(names, k) + 0x14, sizeof code);
        return code;
    };
    const auto list = [numbers, codeAt](nfs::u32 so, nfs::u32 number, nfs::u32 facing, nfs::u64 names) {
        if (!kOff)
        {
            numbers[so] = nfs::u16(number);
            return so + facing;
        }
        const nfs::u32 a = codeAt(names, 0), b = codeAt(names, 1), c = codeAt(names, 2);
        numbers[so] = nfs::u16(number | ((a | b | c) != 0 ? ModelPart::kCut : 0));
        return so + (facing & nfs::u32((a & b & c & 0xff) == 0));
    };
    const auto oneByOne = [&](nfs::u32 end) {
        for (; i < end; ++i)
        {
            const nfs::u64 names = facets[i].vertices;
            float place[3][2];
            for (nfs::u32 k = 0; k < 3; ++k)
                std::memcpy(place[k], from + Facet::placeOf(names, k), sizeof place[k]);
            const float (&a)[2] = place[0], (&b)[2] = place[1], (&c)[2] = place[2];
            const CrossProducts cross = crossProducts(c[1], b[1], a[0], b[0], a[1], b[1], c[0], b[0]);
            shown = list(shown, i, nfs::u32((flipped ^ (cross.two > cross.one ? 1u : 0u)) == 0) | part.twoSided[i], names);
        }
    };
    static_assert(ModelPart::kTwoSided == 1, "a bit of `facing`");
#if defined(__ARM_NEON)
    /* Eight at a time where the eight are decided by floats, as crossProducts decides them: which of the products is
     * the larger where they lie further apart than 2^-20 of the two together and than 2^-100.  Of differences under
     * 2^24, as those between places on the screen are, for 32 bits' NEON takes a denormal for a zero: that moves a
     * product by less than 2^-102.  The last few go with the last of them again (ModelPart::kAtOnce). */
    constexpr nfs::u32 kWidest = 0x4b800000;  // 2^24, against the screen's right and lower edge
    const uint16x8_t turned = vdupq_n_u16(flipped != 0 ? 0 : 0xffff);
    const bool quick = flipped <= 1 && (kOff || (app->getMemory<nfs::u32>(0x7d350c) < kWidest
                                                 && app->getMemory<nfs::u32>(0x7d3500) < kWidest));
    while (quick && i < polygons)
    {
        const Facet* const eight = facets + i;
        uint32x4_t above[2], decided[2];
        // The four from `first` on: in `above` whether the second product is, in `decided` whether that is so.
        const auto four = [&](nfs::u32 half) {
            const nfs::u64 n0 = eight[half * 4].vertices, n1 = eight[half * 4 + 1].vertices,
                           n2 = eight[half * 4 + 2].vertices, n3 = eight[half * 4 + 3].vertices;
            const auto corner = [from](nfs::u64 names, nfs::u32 k) {
                return vreinterpret_f32_u8(vld1_u8(from + Facet::placeOf(names, k)));
            };
            const float32x2_t b0 = corner(n0, 1), b1 = corner(n1, 1), b2 = corner(n2, 1), b3 = corner(n3, 1);
            const float32x4_t ab0 = vcombine_f32(vsub_f32(corner(n0, 0), b0), vsub_f32(corner(n1, 0), b1));
            const float32x4_t ab1 = vcombine_f32(vsub_f32(corner(n2, 0), b2), vsub_f32(corner(n3, 0), b3));
            const float32x4_t cb0 = vcombine_f32(vsub_f32(corner(n0, 2), b0), vsub_f32(corner(n1, 2), b1));
            const float32x4_t cb1 = vcombine_f32(vsub_f32(corner(n2, 2), b2), vsub_f32(corner(n3, 2), b3));
            const float32x4x2_t products =
                vuzpq_f32(vmulq_f32(ab0, vrev64q_f32(cb0)), vmulq_f32(ab1, vrev64q_f32(cb1)));
            const float32x4_t one = products.val[0], two = products.val[1];
            const float32x4_t near = vaddq_f32(
                vmulq_f32(vaddq_f32(vabsq_f32(one), vabsq_f32(two)), vdupq_n_f32(0x1p-20f)), vdupq_n_f32(0x1p-100f));
            above[half] = vcgtq_f32(two, one);
            decided[half] = vcagtq_f32(vsubq_f32(two, one), near);
            if (kOff)
            {
                const float32x4_t widest = vmaxq_f32(vmaxq_f32(vabsq_f32(ab0), vabsq_f32(ab1)),
                                                     vmaxq_f32(vabsq_f32(cb0), vabsq_f32(cb1)));
                decided[half] = vandq_u32(decided[half],
                                          vcltq_f32(widest, vreinterpretq_f32_u32(vdupq_n_u32(kWidest))));
            }
        };
        four(0);
        four(1);
        // By a polygon's eight bits: the lowest whether one of its sides is turned to the view, the others whether
        // that is so.
        const uint8x8_t facing =
            vmovn_u16(veorq_u16(vcombine_u16(vmovn_u32(above[0]), vmovn_u32(above[1])), turned));
        const uint8x8_t known = vmovn_u16(vcombine_u16(vmovn_u32(decided[0]), vmovn_u32(decided[1])));
        const uint8x8_t sides = vorr_u8(vbsl_u8(vdup_n_u8(1), facing, known), vld1_u8(part.twoSided.data() + i));
        const nfs::u64 answers = vget_lane_u64(vreinterpret_u64_u8(sides), 0);
        const nfs::u32 end = std::min(i + ModelPart::kAtOnce, polygons);
        if ((~answers & 0x8080808080808080ull) != 0)
            oneByOne(end);
        else if (end - i == ModelPart::kAtOnce)
            for (nfs::u32 k = 0; k < ModelPart::kAtOnce; ++k, ++i)
                shown = list(shown, i, nfs::u32(answers >> 8 * k) & 1, eight[k].vertices);
        else
            for (nfs::u32 k = 0; i < end; ++k, ++i)
                shown = list(shown, i, nfs::u32(answers >> 8 * k) & 1, eight[k].vertices);
    }
#endif
    oneByOne(polygons);
    return shown;
}

}  // namespace

/* The cores of 0x4c11b0 and 0x4c12e0 for the other files' code: the triangle and the quad clipped
 * and drawn. */
nfs::u32 triangleClipped(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c)
{
    return clipTriangleOf(app, a, b, c);
}

nfs::u32 quadClipped(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c, nfs::u32 d)
{
    return clipQuadOf(app, a, b, c, d);
}

void triangleClippedOn(nfs::App* app, nfs::u32* a, nfs::u32* b, nfs::u32* c)
{
    clipTriangleWords(app, a, b, c, 0);
}

void quadClippedOn(nfs::App* app, nfs::u32* a, nfs::u32* b, nfs::u32* c, nfs::u32* d)
{
    clipQuadWords(app, a, b, c, d, 0);
}

nfs::u32 bucketsSortedInto(nfs::App* app, nfs::u32 list, nfs::u32 start)
{
    return sortedBucketsOf(app, list, start);
}

void bucketsDepthedInto(nfs::App* app, nfs::u32 list, nfs::u32 start)
{
    depthBucketsOf(app, list, start);
}

// The seven stack words, which the core writes as the code writes them, as its own.
nfs::u32 lightGlowDrawn(nfs::App* app, nfs::u32 view, nfs::u32 w0, nfs::u32 w1,
                          nfs::u32 w2, nfs::u32 w3, nfs::u32 w4, nfs::u32 w5, nfs::u32 w6)
{
    nfs::u32 words[7] = {w0, w1, w2, w3, w4, w5, w6};
    return lightGlowOf(app, view, words);
}

/* Typed cores for the track's code: the registers and the stack words of the
 * game's calls are parameters.  What each hands back is the result. */
void trackVerticesCore(nfs::App* app, nfs::u32 view, nfs::u32 count, nfs::u32 in,
                       nfs::u32 out, nfs::u32 record)
{
    trackVerticesOf(app, view, count, in, out, record);
}

void objectVerticesListCore(nfs::App* app, const float* matrix, const float* move,
                            nfs::u32 count, nfs::u32 vertices, nfs::u32 colours, nfs::u32 out)
{
    objectVerticesListOf(app, matrix, move, count, vertices, colours, out);
}

nfs::u32 objectRecordsCore(nfs::App* app, nfs::s32 count, nfs::u32 polygon,
                             nfs::u32 record, nfs::u32 base)
{
    return objectRecordsOf(app, count, polygon, record, base);
}

nfs::u32 trackRecordsCore(nfs::App* app, nfs::u32 records, nfs::u32 pieceRow,
                            nfs::u32 pieceColumn, nfs::u32 tail, nfs::u32 head, bool fromInside)
{
    return trackRecordsOf(app, records, pieceRow, pieceColumn, tail, head, fromInside);
}

nfs::u32 trackPolygonsCore(nfs::App* app, nfs::u32 view, nfs::u32 pieceRow,
                             nfs::u32 pieceColumn, nfs::u32 records, nfs::u32 tail, nfs::u32 head,
                             bool fromInside)
{
    return trackPolygonsOf(app, view, pieceRow, pieceColumn, records, tail, head, fromInside);
}

nfs::u32 boxOutsideCore(nfs::App* app, nfs::u32 view, nfs::u32 corners, nfs::u32 matrix,
                          nfs::u32 move)
{
    return boxOutsideOf(app, view, corners, matrix, move);
}

void depthBucketsCore(nfs::App* app, nfs::u32 list, nfs::u32 start)
{
    depthBucketsOf(app, list, start);
}

void gatherBucketsCore(nfs::App* app, nfs::u32 deep, nfs::u32 out)
{
    gatherBuckets(app, deep, &app->getMemory<u32>(out));
}

void gatherBucketsTo(nfs::App* app, nfs::u32 deep, nfs::u32* out)
{
    gatherBuckets(app, deep, out);
}

nfs::u32 clipTriangleCore(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c)
{
    return clipTriangleOf(app, a, b, c);
}

void clipTriangleByZCore(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c)
{
    clipTriangleByZOf(app, a, b, c);
}

nfs::u32 clipQuadCore(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c,
                        nfs::u32 d)
{
    return clipQuadOf(app, a, b, c, d);
}

nfs::u32 submitPolygonsCore(nfs::App* app, nfs::u32 first)
{
    return submitPolygonsOf(app, first);
}

nfs::u32 submitPartsCore(nfs::App* app, nfs::u32 first)
{
    return submitPartsOf(app, first);
}

void modelMade(nfs::App* app, nfs::u32 object)
{
    modelForgotten(object);
    std::unique_ptr<Model> model = std::make_unique<Model>();
    const auto word = [&](nfs::u32 offset) { return app->getMemory<nfs::u32>(object + offset); };
    model->records = word(0);
    // Its parts: their first vertices and how many, their first polygons and how many; the vertices' offset.
    const nfs::u32 parts = std::min<nfs::u32>(word(0xf8), 64);
    model->parts.resize(parts);
    model->whole = true;
    for (nfs::u32 i = 0; i < parts && model->whole; ++i)
    {
        ModelPart& part = model->parts[i];
        part.vertices = object + 0x1f04 + word(0x1c) + word(0x3fc + i * 4) * 0x20;
        part.count = word(0x4fc + i * 4);
        model->whole = part.make(app, model->records + word(0x5fc + i * 4) * 0x84, word(0x6fc + i * 4));
    }
    if (!model->whole)
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[MODEL] one of %u parts is drawn polygon by polygon",
                    unsigned(parts));
    s_models[object] = std::move(model);
}

void modelForgotten(nfs::u32 object)
{
    const auto found = s_models.find(object);
    if (found == s_models.end())
        return;
    port::lists::finish();  // they may still draw it
    s_models.erase(found);
}

ListedByParts::ListedByParts(nfs::App* app) : m_before(s_byParts)
{
    s_byParts = app->getMemory<nfs::u32>(0x7a3a60) != 0;
}

ListedByParts::~ListedByParts()
{
    s_byParts = m_before;
}

bool partListed(nfs::App* app, PartFaces& faces, nfs::u32 object, nfs::u32 part, nfs::u32 vertices, nfs::u32 count,
                nfs::u32 environment, bool lit)
{
    if (!s_byParts)
        return false;
    auto word = [app](nfs::u32 address) { return app->getMemory<nfs::u32>(address); };
    auto found = s_models.find(object);
    if (found == s_models.end() || found->second->records != word(object))
    {
        modelMade(app, object);
        found = s_models.find(object);
    }
    const Model& model = *found->second;
    if (!model.whole || part >= model.parts.size())
        return false;
    const ModelPart& made = model.parts[part];
    const nfs::u32 polygons = made.polygons;
    if (made.vertices != vertices || made.count != count || polygons != word(object + part * 4 + 0x6fc))
        return false;
    u32 at = 0;
    if (arenaHereTo(app, at) == 0
        || at + sizeof(PartRecord) + polygons * 2 - word(0x55fe34) > word(0x7a3d04))
        return false;

    nfs::u16* const numbers = &app->getMemory<nfs::u16>(at + nfs::u32(sizeof(PartRecord)));
    const nfs::u8* const from = app->memoryBase() + vertices;
    // The clip codes of all its vertices together: of a part wholly on the screen no polygon's are asked, and one
    // all off one side of it shows none.
    nfs::u32 anyOff = 0, allOff = 0xff;
    for (nfs::u32 k = 0; k < count; ++k)
    {
        nfs::u32 code;
        std::memcpy(&code, from + k * 0x20u + 0x14, sizeof code);
        anyOff |= code;
        allOff &= code;
    }
    const nfs::u32 shown = allOff != 0 ? 0 : anyOff != 0 ? polygonsShown<true>(app, made, from, numbers)
                                                         : polygonsShown<false>(app, made, from, numbers);

    faces.known = lit && count <= PartFaces::kVertices;
    if (faces.known)
    {
        faces.clear(count);
        const ModelPart::Facet* const facets = made.facets.data();
        const auto namesOf = [&](nfs::u32 k) { return facets[numbers[k] & ModelPart::kMostFacets].vertices; };
        // Two at a time: the second's are on their way while the first's are marked.
        for (nfs::u32 k = 0; k < shown; k += 2)
        {
            const nfs::u64 names = namesOf(k), others = namesOf(k + 1 < shown ? k + 1 : k);
            for (nfs::u32 i = 0; i < 3; ++i)
            {
                faces.used[ModelPart::Facet::numberOf(names, i)] = 1;
                faces.used[ModelPart::Facet::numberOf(others, i)] = 1;
            }
        }
    }
    if (shown == 0)
        return true;
    commitArena(app, at, u32(sizeof(PartRecord)) + shown * 2);
    PartRecord record = { 0, kPartKind, 0, {}, vertices, object + 0x1e04, environment, word(0x55e6e8), word(0x55e6dc),
                          word(0x55e6e0), shown };
    const ModelPart* const address = &made;
    std::memcpy(record.part, &address, sizeof address);
    std::memcpy(app->memoryBase() + at, &record, sizeof record);
    // The open list's end, as cullPolygonsOf adds to it.
    if (word(0x7a3d0c) == 0)
        word(0x7a3d0c) = at;
    else
        word(word(0x7a3d08)) = at;
    word(0x7a3d08) = at;
    return true;
}

}  // namespace vertices

/* 0x4bbd70, where each view pass starts Render_GetTm's buffer over: how much
 * the pass before used, the most since [VIEW] last asked (viewTick in
 * nfs3hp_main.cpp) -- what drawing further would run out of first.  Never
 * takes the call over. */
static nfs::u32 s_arenaPeak = 0;

bool arenaReset(nfs::App* app)
{
    const nfs::u32 used = app->getMemory<nfs::u32>(0x55fe38) - app->getMemory<nfs::u32>(0x55fe34);
    if (used > s_arenaPeak && used <= app->getMemory<nfs::u32>(0x7a3d04) + 0x1000)
        s_arenaPeak = used;
    return false;
}

/* NFS_NET_TRACE (extra net_trace) writes what EA's comm
 * library does with a network race into the log ([COMM]), to see where two
 * phones stop on the way into an IPX race.  0x4f5c10 (the IPX transport
 * opening) turns the library's own event log up ([0x566dec], 0 in the game);
 * 0x512180 is that log: a four-letter tag ("sent", "rsnd", "busy",
 * "hold", "qdat", "recv", "deny"...) with three words (its two stack
 * words are its caller's C++ values, not traced); 0x51d810 is
 * packet_sendpacket (the connection, the data, its length); Error
 * (0x401010, native_game.cpp, which calls commMessageTrace first) is the
 * library's message printer, its format the first of its words. */
bool netTraceOn()
{
    static const bool on = []() {
        const char* value = SDL_getenv("NFS_NET_TRACE");
        return value && *value && *value != '0';
    }();
    return on;
}

std::string arenaText(nfs::App* app, nfs::u32 address, size_t limit = 80)
{
    std::string text;
    if (address < 0x400000 || address >= 0xa00000 + 0x100000)
        return text;
    for (size_t i = 0; i < limit; ++i)
    {
        const char c = char(app->getMemory<nfs::u8>(address + nfs::u32(i)));
        if (!c)
            break;
        text += (c == '\n' || c == '\r') ? ' ' : c;
    }
    return text;
}

bool commOpenTrace(nfs::App* app)
{
    if (netTraceOn())
    {
        app->getMemory<nfs::u32>(0x566dec) = 3;
        nfs::App::traceApiOn();
        SDL_Log("[COMM] IPX transport opening, the library's event log turned up, API calls traced");
    }
    return false;
}

bool commEventTrace(nfs::App* app, nfs::u32 text, nfs::u32 whatAddress, nfs::u32 dataAddress,
                    nfs::u32 bytes)
{
    if (!netTraceOn())
        return false;
    SDL_Log("[COMM] %s what %08x data %08x bytes %08x", arenaText(app, text, 8).c_str(), unsigned(whatAddress),
            unsigned(dataAddress), unsigned(bytes));
    return false;
}

bool commSendTrace(nfs::App* app, nfs::u32 connection, nfs::u32 packet, nfs::u32 length)
{
    if (!netTraceOn())
        return false;
    char bytes[3 * 24 + 1] = "";
    const int shown = length < 24 ? int(length) : 24;
    for (int i = 0; i < shown; ++i)
        SDL_snprintf(bytes + 3 * i, 4, "%02x ", unsigned(app->getMemory<nfs::u8>(packet + nfs::u32(i))));
    SDL_Log("[COMM] sendpacket conn %08x, %u bytes: %s", unsigned(connection), unsigned(length), bytes);
    return false;
}

/* Error's message: its format and the first two words after it. */
void commMessageTrace(nfs::App* app, nfs::u32 format, nfs::u32 argument0, nfs::u32 argument1)
{
    if (!netTraceOn())
        return;
    SDL_Log("[COMM] message \"%s\" (%s %s line %u) %08x %08x", arenaText(app, format, 120).c_str(),
            arenaText(app, app->getMemory<nfs::u32>(0x552190)).c_str(),
            arenaText(app, app->getMemory<nfs::u32>(0x552194)).c_str(), unsigned(app->getMemory<nfs::u32>(0x552198)),
            unsigned(argument0), unsigned(argument1));
}

/* The same where the caller does not hand the message: where it comes from only. */
void commMessageTrace(nfs::App* app)
{
    if (!netTraceOn())
        return;
    SDL_Log("[COMM] message (%s %s line %u)", arenaText(app, app->getMemory<nfs::u32>(0x552190)).c_str(),
            arenaText(app, app->getMemory<nfs::u32>(0x552194)).c_str(), unsigned(app->getMemory<nfs::u32>(0x552198)));
}

nfs::u32 takeArenaPeak()
{
    const nfs::u32 peak = s_arenaPeak;
    s_arenaPeak = 0;
    return peak;
}

}
