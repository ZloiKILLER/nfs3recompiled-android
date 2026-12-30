#include <algorithm>
#include <nfs3hp.h>
#include "native_handling.h"
#include "game_settings.h"
#include "screen_shapes.h"
#include "native_load_cardb.h"
#include "native_load_carmodels.h"
#include "native_load_track.h"
#include "port_lists.h"
#include "port_thrash.h"
#include "port_frames.h"
#include "thrash.h"
#include "port_sound_calls.h"
#include "native_render.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "port_text.h"
#include "native_game.h"
#include "port_shapes.h"
#include "port_obj3d.h"
#include "port_hud.h"
#include "native_track.h"
#include "native_graphics.h"
#include "native_vertices.h"
#include "crt.h"
#include "native_ai_race.h"
#include "native_frontend_hudelements.h"
#include "native_carstate.h"
#include "native_collide.h"
#include "native_decompiled.h"
#include "native_ea_memory.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_hudrecords.h"
#include "native_frontend_hudlayout.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menulists.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_pause.h"
#include "native_frontend_rendersky.h"
#include "native_frontend_renderhud.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simeffects.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_appwindow.h"
#include "native_graphics.h"
#include "native_raceload.h"
#include "native_track.h"
#include "native_trackdata.h"
#include "os_system.h"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <tuple>
#include <type_traits>
#include <tuple>
#include <type_traits>
#include <utility>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

/* a * b + c fused into one fma rounds once where the x87 rounds twice. */
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

/* The rest of the drawing, native whole: the functions native_vertices.cpp
 * left out -- the clipping of a triangle whose corners carry z, the
 * polygon lists, the sky, the lights, the effects' colours, the views, the HUD,
 * the textures and the 2D screens -- in nfs3hp::render: the game's callers call
 * each by name, a call through a pointer by address.  Each does the original's arithmetic in the original's order
 * through fp:: (SingleMath), so it rounds as the game's code does, at single
 * precision, and converts to integers as fistp does.  Where the original copies with
 * movs they copy forwards: the game never leaves the direction flag set (its
 * one std, in memmove at 0x518640, is undone by the cld before it returns).
 * An integer divide by zero (lightning, sparks) gives what an idiv
 * gives on arm64: quotient 0, the dividend's low word the
 * remainder.  The port's changes to these functions (the mirror, View
 * Distance, alpha intensity, the HUD's and the cabin's 4:3 sizes, wide-screen
 * HUD pictures, car detail, the loading screen at 4:3) are made here; the
 * tools/apply_*.py scripts leave these functions out (NATIVE_SITES).
 *
 * Each is a typed core -- its inputs parameters, its result the result.  A call
 * out is a C++ call of another typed core, what the original pushes
 * for it handed as parameters.  Memory comes out as the game's code leaves it.
 * THRASH's exports are the port's driver (port::driver) as C++.  Locals stay in the arena (arena::Locals) only where a
 * callee of another file takes them by address; each says which. */
namespace nfs3hp
{

// nfs3hp_main.cpp: a view pass's kind as the main view's where the mirror is drawn in full.
nfs::u32 mirrorAsMain(nfs::u32 kind);
// nfs3hp_main.cpp: View Distance Full kept whole (0x41d620's tables, split-screen far
// distance) and the mirror at the main view's distances.
nfs::u32 viewDistanceReduced(nfs::App* app, nfs::u32 reduced);
nfs::u32 splitFarDistance(nfs::App* app, nfs::u32 distance);
nfs::u32 fullFarDistance(nfs::App* app, nfs::u32 distance);
void mirrorFollowsMain(nfs::App* app);
// nfs3hp_main.cpp: the HUD's sizes at 4:3 proportions, and its pictures' shape on a wide screen.
nfs::u32 hudReferenceWidth(nfs::App* app);
void widescreenHudRect(nfs::App* app, nfs::u32 slot);
nfs::u32 hudReferenceHeight(nfs::App* app);
void hudTablePanel(nfs::App* app, nfs::u32 player, bool otherLayout);
// nfs3hp_main.cpp: the cabin's rectangle fitted to 4:3 (x, y, width, height).
nfs::u32 cabinRect(nfs::App* app, nfs::u32 field);
// nfs3hp_main.cpp: the loading screen at 4:3 (a port).
void loadingScreenFit(nfs::App* app, bool on);

namespace
{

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

/* The arithmetic as the game's code does it (fp::).  The operands go in the
 * order the game's code has them, which decides a NaN's payload. */
struct SingleMath
{
    typedef double Value;
    static Value add(Value a, Value b) { return fp::add(a, b); }
    static Value sub(Value a, Value b) { return fp::sub(a, b); }
    static Value mul(Value a, Value b) { return fp::mul(a, b); }
    static Value div(Value a, Value b) { return fp::div(a, b); }
    static Value sqrt(Value a) { return fp::sqrt(a); }
};
typedef SingleMath M;

/* cdq; idiv r32 as the game's code does it: edx:eax, eax sign-extended,
 * divided in 64 bits, the quotient's low word to eax (2^31 for the lowest
 * integer over -1) and the remainder to edx.  A divisor of 0, which faults on
 * the x86, gives what that division gives on arm64, where sdiv by zero is 0
 * and the remainder (msub) the dividend less nothing: eax 0, edx the
 * dividend's low word. */
struct Division
{
    nfs::u32 quotient, remainder;
};
inline Division idiv(nfs::u32 low, nfs::u32 divisor)
{
    const nfs::s64 dividend = nfs::s32(low);
    const nfs::s64 by = nfs::s32(divisor);
    if (!by)
        return {0, low};
    return {nfs::u32(dividend / by), nfs::u32(dividend % by)};
}

/* A byte of a register as mov r8 writes it: k 0 the low byte, 1 the next. */
inline void setByte(nfs::u32& r, unsigned k, nfs::u32 value)
{
    r = (r & ~(0xffu << (8 * k))) | ((value & 0xff) << (8 * k));
}

/* Arena memory as the natives read and write it. */
struct Memory
{
    nfs::App* app;
    nfs::u32 word(nfs::u32 address) const { return app->getMemory<nfs::u32>(address); }
    void word(nfs::u32 address, nfs::u32 value) const { app->getMemory<nfs::u32>(address) = value; }
    nfs::u8 byte(nfs::u32 address) const { return app->getMemory<nfs::u8>(address); }
    void byte(nfs::u32 address, nfs::u8 value) const { app->getMemory<nfs::u8>(address) = value; }
    // fld dword: a float as the x87 holds it
    double load(nfs::u32 address) const { return double(app->getMemory<float>(address)); }
    // fstp dword
    void store(nfs::u32 address, double value) const { app->getMemory<float>(address) = float(value); }
    // fld qword
    double loadDouble(nfs::u32 address) const { return app->getMemory<double>(address); }
};

// fild dword
inline double fild32(const Memory& m, nfs::u32 address)
{
    return double(nfs::s32(m.word(address)));
}

/* A point in view space (x, y, z floats at `s`) onto the screen as a vertex
 * at `v` (eight words): z of 0 taken as 2^-16 (written back), 1/z at `inverse` and at +0xc,
 * x, y scaled ([0x56009c], [0x5600a0]) and centred ([0x5600a4], [0x5600a8]),
 * z's bits at +8.  As 0x4946e0 writes it inline. */
void projectPoint(const Memory& m, float* s, float& inverse, nfs::u32* v)
{
    nfs::u32 zBits;
    std::memcpy(&zBits, &s[2], sizeof zBits);
    if (!(zBits & 0x7fffffff))
        s[2] = asFloat(0x37800080);
    inverse = float(M::div(1.0, double(s[2])));
    const double x = M::mul(m.load(0x56009c), double(inverse));
    const double y = M::mul(m.load(0x5600a0), double(inverse));
    v[3] = asBits(inverse);
    const double screenY = M::mul(y, double(s[1]));
    const double screenX = M::mul(x, double(s[0]));
    const nfs::u32 z = asBits(s[2]);
    v[0] = asBits(float(M::add(screenX, m.load(0x5600a4))));
    v[2] = z;
    v[1] = asBits(float(M::add(screenY, m.load(0x5600a8))));
}

/* The HUD's border width in pixels: the screen's width times [k0] and [k1]
 * (4/640), as fistp rounds it.  The width is the 4:3 one hudReferenceWidth
 * gives (a port, the port's HUD scale change, in place of [0x7cdac8]). */
nfs::u32 hudBorder(nfs::App* app, nfs::u32 k0, nfs::u32 k1)
{
    const Memory m{app};
    const double width = double(nfs::s32(hudReferenceWidth(app)));
    return nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(M::mul(M::mul(width, m.load(k0)), m.load(k1)))));
}

/* The typed natives' words: a core with named parameters that keeps its locals in C++ and gives back its result. */
using App = nfs::App;
using nfs::u32;
using nfs::u8;
using i32 = std::int32_t;

u32 at(App* app, u32 address) { return app->getMemory<u32>(address); }
void put(App* app, u32 address, u32 value) { app->getMemory<u32>(address) = value; }
u8 byteAt(App* app, u32 address) { return app->getMemory<u8>(address); }
void putByte(App* app, u32 address, u8 value) { app->getMemory<u8>(address) = value; }
// `count` words of a C++ table to `to` in the arena.
void putWords(App* app, u32 to, const u32* words, u32 count)
{
    for (u32 k = 0; k < count; ++k)
        put(app, to + 4 * k, words[k]);
}

// The driver's abilities (THRASH_about's): bit 0x40 a driver drawing with alpha, 6 others.
constexpr u32 kDriverAbilities = 0x7a3a58;
constexpr u8 kAbilityAlpha = 0x40;

/* A colour's channels times the high byte of `scale` (held to 0xffff) in 256ths, as the game's
 * inline pair of muls (darken): each channel's product fits its 16 bits. */
u32 darkened(u32 colour, u32 scale)
{
    const u32 factor = ((i32(scale) >= 0x10000 ? 0xffffu : scale) >> 8) & 0xff;
    const u32 redBlue = (colour & 0xff00ff) * factor;
    const u32 alphaGreen = ((colour & 0xff00ff00) >> 8) * factor;
    return (alphaGreen & 0xff00ff00) | ((redBlue >> 8) & 0xff00ff);
}

}

namespace render
{

// step 3, first part
namespace
{

/* ---- Calls out to a typed core ----
 * Another file's typed core called as C++ with the words the callee's call hands it: the register arguments and then
 * the words its call pushes, in the order its core takes them.  A word the callee takes as a float is handed as its
 * bits; the core's own result comes back. */
template <typename F>
struct CoreCall;
template <typename R, typename... P>
struct CoreCall<R (*)(App*, P...)>
{
    static constexpr std::size_t count = sizeof...(P);
    template <auto Core, std::size_t... I>
    static decltype(auto) run(App* app, const u32* words, std::index_sequence<I...>);
};

template <typename T>
inline T coreArgument(u32 word)
{
    if constexpr (std::is_same_v<T, float>)
        return asFloat(word);
    else
        return static_cast<T>(word);
}

template <typename R, typename... P>
template <auto Core, std::size_t... I>
decltype(auto) CoreCall<R (*)(App*, P...)>::run(App* app, const u32* words,
                                                              std::index_sequence<I...>)
{
    return Core(app, coreArgument<P>(words[I])...);
}

template <auto Core, typename... V>
decltype(auto) wordCall(App* app, V... values)
{
    using Call = CoreCall<std::decay_t<decltype(Core)>>;
    static_assert(sizeof...(V) == Call::count, "the call hands the callee what its ByAddress lists");
    const u32 words[] = {u32(values)..., 0};
    return Call::template run<Core>(app, words, std::make_index_sequence<sizeof...(V)>{});
}

/* A vertex's clip code from the bits of its 1/z, y and x, as screenCode works it out. */
u8 clipCode(const Memory& m, const u32* v)
{
    const u32 w = v[3];
    if ((w & 0x80000000) || nfs::s32(w) >= nfs::s32(m.word(0x7d34f8)))
        return 0x10;
    u8 code = 0;
    const u32 y = v[1];
    if ((y & 0x80000000) || nfs::s32(y) < nfs::s32(m.word(0x7d3504)))
        code |= 8;
    else if (nfs::s32(y) > nfs::s32(m.word(0x7d3500)))
        code |= 4;
    const u32 x = v[0];
    if ((x & 0x80000000) || nfs::s32(x) < nfs::s32(m.word(0x7d34fc)))
        code |= 1;
    else if (nfs::s32(x) > nfs::s32(m.word(0x7d350c)))
        code |= 2;
    return code;
}
u8 clipCode(const Memory& m, u32 v)
{
    const u32 w = m.word(v + 0xc);
    if ((w & 0x80000000) || nfs::s32(w) >= nfs::s32(m.word(0x7d34f8)))
        return 0x10;
    u8 code = 0;
    const u32 y = m.word(v + 4);
    if ((y & 0x80000000) || nfs::s32(y) < nfs::s32(m.word(0x7d3504)))
        code |= 8;
    else if (nfs::s32(y) > nfs::s32(m.word(0x7d3500)))
        code |= 4;
    const u32 x = m.word(v);
    if ((x & 0x80000000) || nfs::s32(x) < nfs::s32(m.word(0x7d34fc)))
        code |= 1;
    else if (nfs::s32(x) > nfs::s32(m.word(0x7d350c)))
        code |= 2;
    return code;
}

/* __CHP (0x4dfd56) on `value`: crt::chop. */
double chopOf(App* app, double value)
{
    return crt::chop(app, value);
}

// 0x4e01f0 on the vectors `a` and `b`: vertices::dotProduct.
double dotOf(App* app, u32 a, u32 b)
{
    return vertices::dotProduct(app, a, b);
}

// 0x4972f0 on the vector `v`: vertices::normaliseVector, its length.
double normalisedOf(App* app, u32 v)
{
    return double(vertices::normaliseVector(app, v));
}

// 0x4968a0 on the matrix `matrix` and the six floats the call pushes, the last pushed first: vertices::groundHeightAt.
double groundHeightOf(App* app, u32 matrix, const u32 (&pushed)[6])
{
    return double(vertices::groundHeightAt(app, matrix, asFloat(pushed[0]), asFloat(pushed[1]), asFloat(pushed[2]),
                                           asFloat(pushed[3]), asFloat(pushed[4]), asFloat(pushed[5])));
}

// 0x4ea930 and 0x4ea950 on the angle pushed: simcameras's sineValue and cosineValue.
double sineOf(App* app, u32 angle)
{
    return frontend::simcameras::sineValue(app, angle);
}
double cosineOf(App* app, u32 angle)
{
    return frontend::simcameras::cosineValue(app, angle);
}

// 0x4ea920 on the float pushed: simviews's squareRootOf.
double squareRootOf(App* app, u32 value)
{
    return frontend::simviews::squareRootOf(app, value);
}

// 0x4ea9c0 on the two floats pushed, `last` the one pushed last: simcameras's angleOfFloatsValue.
double angleOf(App* app, u32 last, u32 first)
{
    return frontend::simcameras::angleOfFloatsValue(app, last, first);
}

/* 0x49d5c0 (all of `model`'s parts) through renderobjects's typed core: the nearest depth it leaves on st(0). */
double modelDepthAll(App* app, u32 model, const float* matrix1, const float* place1,
                     const float* matrix2, const float* place2, u32 environment)
{
    return frontend::renderobjects::modelTransformAll(app, model, matrix1, place1, matrix2, place2, environment).depth;
}

/* 0x49de20 (part `part` of `model`) through renderobjects's typed core: the nearest depth it leaves on st(0). */
double modelDepthPart(App* app, u32 model, u32 part, const float* matrix0, const float* place0,
                      const float* matrix1, const float* place1, const float* matrix2, const float* place2,
                      u32 environment)
{
    return frontend::renderobjects::modelTransformPart(app, model, part, matrix0, place0, matrix1, place1, matrix2, place2,
                                               environment)
        .depth;
}

}

/* 0x4bf790: 0x4c1aa0's clipper, a triangle whose corners carry z, cut to
 * the view and drawn as a fan of THRASH_drawtri.
 *   eax  its three corners (pointers to the game's 0x20-byte records: x, y at
 *        +0, +4, z at +8, 1/w at +0xc, colour at +0x10, s, t at +0x18, +0x1c);
 *   bl   their clip codes or-ed together; edx  the three codes
 * The corners are copied to 0x7d3510, 0x7d3530, 0x7d3550 and, through the
 * pointers at 0x5600c8..d0, get s and t times 1/w and 1/z in place of z.  Then
 * Sutherland-Hodgman, each pass only when a code has its bit: the near plane
 * (0x10, 1/z against [0x7d34f0]), the top and the bottom (4, 8: y against
 * [0x7d34dc], [0x7d34e0], both on the codes from before the top), the left and
 * the right (1, 2: x against [0x7d34f4], [0x7d34ec]).  Each pass lists its
 * polygon's pointers after the last one's (from 0x7d2db8) and its codes
 * (from 0x7d0db0); the vertices it makes are records at 0x7cf4b0, each field
 * a - (a - b) * t, the colour's channels as integers, t re-derived for the
 * colour at the near plane when it fell outside 0..1.  The polygon left gets
 * s, t divided by 1/w, its depth from 1/z, a 1/w under 0 made 0 (inverseWsHeld), and
 * goes to THRASH_drawtri ([0x9ef974]) as a fan from its first corner, last triangle
 * first, a triangle with an indefinite in a corner's x, y, depth, 1/w, s or t
 * skipped.  Returns the triangles tried, -1 when a pass leaves fewer than
 * three corners. */
namespace
{

/* A field of a new vertex, a - (a - b) * t for each of `fields`, their t*(a - b) kept on the x87; and the last field,
 * t, whose difference goes through a float on the stack. */
[[gnu::noinline]] void cutFields(App* app, u32 a, u32 b, u32 vertex, const u32 (&fields)[4], float t)
{
    const Memory m{app};
    for (const u32 field : { fields[0], fields[1], fields[2], fields[3], 0x1cu })
    {
        const float from = float(m.load(a + field)), to = float(m.load(b + field)), difference = from - to,
                    part = difference * t;
        if (fitsProduct(part, difference, t)) [[likely]]
            m.store(vertex + field, from - part);
        else
            m.store(vertex + field, M::sub(from, M::mul(field == 0x1c ? double(difference) : M::sub(from, to), t)));
    }
}

#if defined(__ARM_NEON)
/* a - (a - b) * t of four floats side by side; `fits` stays all ones where each is the x87's: where the product is far
 * from the ends of a float's range, or nothing as the two are the same. */
inline float32x4_t cutFour(float32x4_t a, float32x4_t b, float t, uint32x4_t& fits)
{
    const auto twice = [](float32x4_t value) { return vshlq_n_u32(vreinterpretq_u32_f32(value), 1); };  // the sign gone
    const float32x4_t part = vmulq_n_f32(vsubq_f32(a, b), t);
    uint32x4_t same = vceqq_u32(vreinterpretq_u32_f32(a), vreinterpretq_u32_f32(b));
#if !defined(__aarch64__)
    // NEON has no denormals there and one NaN only: neither is left as it is.
    same = vandq_u32(same, vorrq_u32(vceqq_u32(twice(a), vdupq_n_u32(0)),
                                     vcltq_u32(vsubq_u32(twice(a), vdupq_n_u32(0x01000000)), vdupq_n_u32(0xfe000000))));
#endif
    const uint32x4_t inRange = vcltq_u32(vsubq_u32(twice(part), vdupq_n_u32(0x43000000)), vdupq_n_u32(0xbb000000));
    fits = vandq_u32(fits, vorrq_u32(same, inRange));
    return vsubq_f32(a, part);
}

/* The vertex `t` along the edge from `a` to `b` to `made`: its x, y, z, 1/w, s and t.  False, nothing written, where
 * those are the x87's to work out. */
inline bool cutByFours(const float* a, const float* b, float t, float* made)
{
#if !defined(__aarch64__)
    // A denormal that NEON takes for 0 is lost in a difference that is not, but not in many times it.
    if (!(std::fabs(t) <= 1.0f)) [[unlikely]]
        return false;
#endif
    uint32x4_t fits = vdupq_n_u32(~0u);
    const float32x2_t aST = vld1_f32(a + 6), bST = vld1_f32(b + 6);
    const float32x4_t place = cutFour(vld1q_f32(a), vld1q_f32(b), t, fits);
    const float32x4_t texture = cutFour(vcombine_f32(aST, aST), vcombine_f32(bST, bST), t, fits);
    const uint32x2_t both = vand_u32(vget_low_u32(fits), vget_high_u32(fits));
    if ((vget_lane_u32(both, 0) & vget_lane_u32(both, 1)) != ~0u) [[unlikely]]
        return false;
    vst1q_f32(made, place);
    vst1_f32(made + 6, vget_low_f32(texture));
    return true;
}

/* Two colours' channels each a - (a - b) * t, `t` from 0 to 1, the part taken off to the nearest whole number and
 * even, as fistp has it. */
inline u32 blendByFour(u32 a, u32 b, float t)
{
    const auto channels = [](u32 colour) {
        return vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vcreate_u8(colour)))));
    };
    const int32x4_t from = channels(a);
    const float32x4_t part = vmulq_n_f32(vcvtq_f32_s32(vsubq_s32(from, channels(b))), t);
    const int32x4_t whole = vreinterpretq_s32_f32(vaddq_f32(part, vdupq_n_f32(12582912.0f)));  // in its low bits
    const uint16x4_t made = vmovn_u32(vreinterpretq_u32_s32(vsubq_s32(from, whole)));
    return vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(made, made))), 0);
}
#endif

u32 clipByZOf(App* app, const u32* corners, u8 clipCodes, const u8* codes)
{
    const Memory m{app};
    // A sum or a difference of two floats, stored, is the x87's as it stands; `times` and `over` see to the rest.
    auto at = [app](nfs::u32 address) -> float& { return *vertices::vec::floats(app, address); };

    // The corners copied (rep movsd), each pointer read as its copy starts.
    for (nfs::u32 i = 0; i < 3; ++i)
        std::memmove(&at(0x7d3510 + 0x20 * i), &at(corners[i]), 0x20);
    for (const nfs::u32 slot : { 0x5600c8u, 0x5600ccu, 0x5600d0u })
    {
        const nfs::u32 p = m.word(slot);
        const float w = at(p + 0xc), s = times(w, at(p + 0x18)), t = times(w, at(p + 0x1c));
        at(p + 0x18) = s;
        at(p + 0x1c) = t;
    }
    {
        const nfs::u32 p0 = m.word(0x5600c8);
        at(p0 + 8) = over(1.0f, at(p0 + 8));
        const nfs::u32 p1 = m.word(0x5600cc);
        at(p1 + 8) = over(1.0f, at(p1 + 8));
        const nfs::u32 p2 = m.word(0x5600d0);
        const float z = over(1.0f, at(p2 + 8));
        m.word(0x7d3524, 0);
        m.word(0x7d3544, 0);
        at(p2 + 8) = z;
        m.word(0x7d3564, 0);
    }

    nfs::u32 list = 0x5600c8;    // [frameBase+0x56]; codes [frameBase+0x52]
    nfs::u32 outList = 0x7d2db8;
    nfs::u32 outCodes = 0x7d0db0;
    nfs::u32 count = 3;
    nfs::u32 made = 0;           // [frameBase+0x4e]

    auto codeX = [m, at](nfs::u32 vertex, nfs::u32 code) {
        const float x = at(vertex);
        const float left = at(0x7d34f4);
        if (!(x >= left))
            m.byte(code, m.byte(code) | 1);
        else
        {
            const float right = at(0x7d34ec);
            if (x > right)
                m.byte(code, m.byte(code) | 2);
        }
    };
    // How far along from `from` to `to` the `edge` is.
    auto along = [](float from, float edge, float to) {
        const float gone = from - edge, whole = from - to, t = gone / whole;
        if (fitsFloat(t) || (t == 0.0f && gone == 0.0f)) [[likely]]
            return t;
        return float(M::div(M::sub(from, edge), M::sub(from, to)));
    };
    /* A new vertex's place and texture, `fields` and the last: the field of the edge it is on, which the caller
     * writes after, may be written too. */
    auto cut = [=](nfs::u32 a, nfs::u32 b, nfs::u32 vertex, const nfs::u32 (&fields)[4], float t) {
#if defined(__ARM_NEON)
        if (cutByFours(&at(a), &at(b), t, &at(vertex))) [[likely]]
            return;
#endif
        cutFields(app, a, b, vertex, fields, t);
    };
    // The colour's channels, each a - fistp((a - b) * t), packed again.
    auto blend = [m](nfs::u32 a, nfs::u32 b, float t) {
        const nfs::u32 ca = m.word(a + 0x10);
        const nfs::u32 cb = m.word(b + 0x10);
#if defined(__ARM_NEON)
        if (t >= 0.0f && t <= 1.0f) [[likely]]
            return blendByFour(ca, cb, t);
#endif
        nfs::u32 channels[4];
        for (int i = 0; i < 4; ++i)
        {
            const unsigned shift = 24 - 8 * i;
            const nfs::u32 from = (ca >> shift) & 0xff;
            const nfs::u32 to = (cb >> shift) & 0xff;
            const float product = float(nfs::s32(from - to)) * t;
            // To nearest and even, as fistp does; one too small for a float is 0 either way.
            if (std::fabs(product) < 4194304.0f)
                channels[i] = from - (asBits(product + 12582912.0f) - 0x4b400000u);
            else
                channels[i] = from - nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(M::mul(double(nfs::s32(from - to)), t))));
        }
        return (channels[0] << 24) | (channels[1] << 16) | (channels[2] << 8) | channels[3];
    };

    /* One pass: the corners outside `bit` dropped, a vertex made where an edge
     * crosses it.  False when fewer than three are left; the lists move on
     * otherwise. */
    auto pass = [&](nfs::u8 bit, auto&& makeVertex) -> bool {
        nfs::u32 kept = 0;
        nfs::u32 previous = count - 1;
        for (nfs::u32 current = 0; current < count; previous = current++)
        {
            const nfs::u8 previousCode = codes[previous];
            if (!(previousCode & bit))
            {
                m.word(outList + 4 * kept, m.word(list + 4 * previous));
                m.byte(outCodes + kept, previousCode);
                ++kept;
            }
            if ((previousCode ^ codes[current]) & bit)
            {
                const nfs::u32 vertex = 0x7cf4b0 + made * 0x20;
                makeVertex(m.word(list + 4 * previous), m.word(list + 4 * current), vertex, outCodes + kept,
                           codes[previous]);
                ++made;
                m.word(outList + 4 * kept, vertex);
                ++kept;
            }
        }
        if (kept < 3)
            return false;
        list = outList;
        codes = &app->getMemory<u8>(outCodes);
        outList += 4 * kept;
        outCodes += kept;
        count = kept;
        return true;
    };
    auto orCodes = [&]() {
        clipCodes = 0;
        for (nfs::u32 i = count; i-- > 0;)
            clipCodes |= codes[i];
    };

    if (clipCodes & 0x10)
    {
        const bool kept = pass(0x10, [&](nfs::u32 a, nfs::u32 b, nfs::u32 vertex, nfs::u32 code,
                                         nfs::u8) {
            float t = along(at(a + 8), at(0x7d34f0), at(b + 8));
            cut(a, b, vertex, { 0u, 4u, 0xcu, 0x18u }, t);
            bool again = nfs::s32(asBits(t)) > 0x3f800000;
            if (!again)
                again = 0.0f > t;
            if (again)
                t = along(at(a + 8), 0.0f, at(b + 8));
            m.word(vertex + 0x10, blend(a, b, t));
            m.word(vertex + 8, m.word(0x7d34f0));
            m.byte(code, 0x10);
            const float y = at(vertex + 4);
            const float bottom = at(0x7d34e0);
            if (!(y >= bottom))
                m.byte(code, m.byte(code) | 8);
            else
            {
                const float top = at(0x7d34dc);
                if (y > top)
                    m.byte(code, m.byte(code) | 4);
            }
            codeX(vertex, code);
        });
        if (!kept)
            return 0xffffffff;
        orCodes();
    }

    if (clipCodes & 0xc)
    {
        const nfs::u8 vertical = clipCodes;
        for (const nfs::u8 bit : { nfs::u8(4), nfs::u8(8) })
        {
            if (!(vertical & bit))
                continue;
            const nfs::u32 edge = bit == 4 ? 0x7d34dc : 0x7d34e0;
            const bool kept = pass(bit, [&](nfs::u32 a, nfs::u32 b, nfs::u32 vertex, nfs::u32 code,
                                            nfs::u8 previousCode) {
                const float t = along(at(a + 4), at(edge), at(b + 4));
                cut(a, b, vertex, { 0u, 8u, 0xcu, 0x18u }, t);
                m.word(vertex + 0x10, blend(a, b, t));
                m.word(vertex + 4, m.word(edge));
                m.byte(code, nfs::u8((previousCode & 0xf0) | bit));
                codeX(vertex, code);
            });
            if (!kept)
                return 0xffffffff;
        }
        orCodes();
    }

    if (clipCodes & 3)
    {
        const nfs::u8 horizontal = clipCodes;
        for (const nfs::u8 bit : { nfs::u8(1), nfs::u8(2) })
        {
            if (!(horizontal & bit))
                continue;
            const nfs::u32 edge = bit == 1 ? 0x7d34f4 : 0x7d34ec;
            const bool kept = pass(bit, [&](nfs::u32 a, nfs::u32 b, nfs::u32 vertex, nfs::u32 code,
                                            nfs::u8 previousCode) {
                const float t = along(at(a), at(edge), at(b));
                cut(a, b, vertex, { 4u, 8u, 0xcu, 0x18u }, t);
                m.word(vertex + 0x10, blend(a, b, t));
                m.word(vertex, m.word(edge));
                m.byte(code, nfs::u8((previousCode & 0xfc) | bit));
            });
            if (!kept)
                return 0xffffffff;
        }
    }

    // The corners left, as THRASH takes them.
    for (nfs::u32 i = 0; i < count; ++i)
    {
        const nfs::u32 v = m.word(list + 4 * i);
        if (const float inverse = 1.0f / at(v + 0xc); fitsFloat(inverse)) [[likely]]
        {
            at(v + 0x18) = times(at(v + 0x18), inverse);
            at(v + 0x1c) = times(inverse, at(v + 0x1c));
        }
        else
        {
            const double wide = M::div(1.0, m.load(v + 0xc));
            m.store(v + 0x18, M::mul(m.load(v + 0x18), wide));
            m.store(v + 0x1c, M::mul(wide, m.load(v + 0x1c)));
        }
        m.word(v + 0x14, 0);
        nfs::u32 depth = 0;
        if (!(m.byte(v + 0xf) & 0x80) && nfs::s32(m.word(v + 8)) <= 0x3f800000)
            depth = asBits(1.0f - at(v + 8));
        at(v + 8) = at(0x560098) + times(at(0x560094), asFloat(depth));
    }
    render::inverseWsHeld(app, &app->getMemory<u32>(list), count);

    // The fan, last triangle first.
    const nfs::u32 first = m.word(list);
    nfs::u32 drawn = 0;
    for (nfs::u32 i = count - 2; i >= 1; --i)
    {
        ++drawn;
        const nfs::u32 b = m.word(list + 4 * i);
        const nfs::u32 c = m.word(list + 4 * (i + 1));
        bool skip = false;
        for (const nfs::u32 vertex : { first, b, c })
            for (const nfs::u32 field : { 0u, 4u, 8u, 0xcu, 0x18u, 0x1cu })
                skip = skip || (m.word(vertex + field) | 0x80000000) == 0xffc00000;
        if (skip)
            continue;
        port::driver::drawTri(app, first, b, c);
    }
    return drawn;
}

}

/* 0x4c20e0: a quad (eax, edx, ebx, ecx: a, b, c, d) whose corners carry z,
 * to the screen -- as 0x4c12e0 is for the clipper of 0x4c2cd0, here for
 * 0x4bf790's.  Nothing when the four share a clip bit (the byte at +0x14);
 * THRASH_drawquad ([0x9ef94c]) when none has one; otherwise triangles a b c
 * and a c d, each skipped when its corners share a bit, clipped by 0x4bf790
 * when one has one, else drawn by THRASH_drawtri ([0x9ef974]).  A corner
 * drawn gets its depth from 1/z (65535 for a z of 0) as 0x4c1aa0's do,
 * +0x14 cleared and 1/w held to 0..1; nothing is drawn of a quad or triangle
 * with an indefinite in a corner's x, y, depth, 1/w, s or t. */
namespace
{

void quadByZOf(App* app, u32 a, u32 b, u32 c, u32 d)
{
    const Memory m{app};

    // A corner as THRASH takes it: its depth, +0x14 cleared, 1/w held to 0..1.
    auto corner = [&](nfs::u32 v) {
        const nfs::u32 z = m.word(v + 8);
        const nfs::u32 inverse = (z & 0x7fffffff) ? asBits(float(M::div(1.0, m.load(v + 8)))) : 0x477fff00;
        m.word(v + 0x14, 0);
        const bool zeroDepth = (inverse & 0x80000000) || nfs::s32(inverse) > 0x3f800000;
        m.word(v + 8, zeroDepth ? 0 : asBits(float(M::sub(1.0, double(asFloat(inverse))))));
        m.store(v + 8, M::mul(m.load(0x560094), m.load(v + 8)));
        m.store(v + 8, M::add(m.load(0x560098), m.load(v + 8)));
        const double w = m.load(v + 0xc);
        const nfs::u32 bits = m.word(v + 0xc);
        m.word(v + 0xc, 0.0 > w ? 0 : nfs::s32(bits) > 0x3f800000 ? 0x3f800000 : bits);
    };
    // The fields THRASH takes of each corner: true when one is an indefinite.
    auto anyIndefinite = [&](std::initializer_list<nfs::u32> vertices) {
        for (const nfs::u32 vertex : vertices)
            for (const nfs::u32 field : { 0u, 4u, 8u, 0xcu, 0x18u, 0x1cu })
                if ((m.word(vertex + field) | 0x80000000) == 0xffc00000)
                    return true;
        return false;
    };

    // The four codes, and the clipper's list of corners, as the code keeps them in its frame.
    const nfs::u8 ca = m.byte(a + 0x14), cb = m.byte(b + 0x14), cc = m.byte(c + 0x14), cd = m.byte(d + 0x14);
    nfs::u8 codes[4] = { ca, cb, cc, cd };
    u32 corners[3];

    const nfs::u8 threeShared = ca & cb & cc;
    if (cd & threeShared)
        return;
    const nfs::u8 threeAny = ca | cb | cc;
    if (!(cd | threeAny))
    {
        for (const nfs::u32 v : { a, b, c, d })
            corner(v);
        if (anyIndefinite({ a, b, c, d }))
            return;
        port::driver::drawQuad(app, a, b, c, d);
        return;
    }

    // Triangle a b c.
    if (!threeShared)
    {
        if (threeAny)
        {
            corners[0] = a;
            corners[1] = b;
            corners[2] = c;
            render::clippedByZ(app, corners, codes, threeAny);
        }
        else
        {
            for (const nfs::u32 v : { a, b, c })
                corner(v);
            if (!anyIndefinite({ a, b, c }))
                port::driver::drawTri(app, a, b, c);
        }
    }

    // Triangle a c d, the codes read back.
    const nfs::u8 ta = codes[0], tc = codes[2], td = codes[3];
    if (ta & tc & td)
        return;
    const nfs::u8 any2 = ta | tc | td;
    if (any2)
    {
        // The clipper's list and codes: a, c, d.
        corners[0] = a;
        corners[2] = d;
        codes[1] = codes[2];
        codes[2] = codes[3];
        corners[1] = c;
        render::clippedByZ(app, corners, codes, any2);
        return;
    }
    for (const nfs::u32 v : { a, c, d })
        corner(v);
    if (anyIndefinite({ a, c, d }))
        return;
    port::driver::drawTri(app, a, c, d);
    return;
}

}

/* 0x433e30: the triangles of a polygon list that carry colours of their
 * own, from the record in eax while the next is a triangle too (type 3).  A
 * record: the next at +0, its flags at +7, its corners at +8, +0xc, +0x10;
 * for the first pass (flag 0x80) their colours at +0x40.., the texture at
 * +0x18 and the corners' s, t at +0x20..+0x34; for the second (flag 0x40)
 * the colours at +0x74.., the texture at +0x50 and s, t at +0x54..+0x68.
 * Each pass writes the colours and s, t to the corners and sets the texture
 * (state 1, kept in [0x554e54]) and the blending (state 0x68, kept in
 * [0x554e58]: off for the first pass, on for the second).  A triangle with
 * no clip code goes to THRASH_drawtri -- in the first pass with each
 * corner's depth worked out from its 1/w as 0x4c11b0 does it -- the rest
 * to 0x4c11b0.  Returns the record it stopped at (0 at the end) in eax. */
u32 colouredTrianglesOf(App* app, u32 record)
{
    const Memory m{app};

    auto setState = [&](nfs::u32 state, nfs::u32 value) { port::driver::setState(app, state, value); };
    auto setBlending = [&](nfs::u32 on) {
        if (m.word(0x554e58) == on)
            return;
        m.word(0x554e58, on);
        setState(0x68, on);
    };
    /* One pass's colours, s, t and texture: colours from `colours`, the
     * texture's record field at `texture`, s, t from `st` on. */
    auto prepare = [&](nfs::u32 colours, nfs::u32 texture, nfs::u32 st) {
        for (nfs::u32 i = 0; i < 3; ++i)
            m.word(m.word(record + 8 + 4 * i) + 0x10, m.word(record + colours + 4 * i));
        const nfs::u32 handle = m.word(record + texture);
        if (handle)
            for (const nfs::u32 corner : { 8u, 0xcu, 0x10u })
            {
                m.word(m.word(record + corner) + 0x18, m.word(record + st));
                m.word(m.word(record + corner) + 0x1c, m.word(record + st + 4));
                st += 8;
            }
        const nfs::u32 kept = handle ? m.word(record + texture) : 0;
        if (m.word(0x554e54) == kept)
            return;
        m.word(0x554e54, kept);
        setState(1, kept);
    };
    // The triangle to THRASH_drawtri, or to 0x4c11b0 when `clipped`.
    auto draw = [&](bool clipped) {
        const nfs::u32 a = m.word(record + 8), b = m.word(record + 0xc), c = m.word(record + 0x10);
        if (clipped)
            wordCall<vertices::triangleClipped>(app, a, b, c);
        else
            port::driver::drawTri(app, a, b, c);
    };

    for (;;)
    {
        if (m.byte(record + 7) & 0x80)
        {
            setBlending(0);
            prepare(0x40, 0x18, 0x20);
            bool clipped = false;
            for (const nfs::u32 corner : { 8u, 0xcu, 0x10u })
                clipped = clipped || m.word(m.word(record + corner) + 0x14) != 0;
            if (!clipped)
            {
                // Each corner's depth: 1 - 1/w (0 when 1/w is negative or past 1), scaled.
                for (nfs::u32 i = 0; i < 3; ++i)
                {
                    const nfs::u32 v = m.word(record + 8 + 4 * i);
                    const nfs::u32 w = m.word(v + 0xc);
                    const bool zero = (w & 0x80000000) || nfs::s32(w) > 0x3f800000;
                    const nfs::u32 depth = zero ? 0 : asBits(float(M::sub(1.0, m.load(v + 0xc))));
                    const nfs::u32 at = m.word(record + 8 + 4 * i);
                    m.word(at + 8, depth);
                    m.store(at + 8, M::mul(m.load(0x560094), m.load(at + 8)));
                    m.store(at + 8, M::add(m.load(0x560098), m.load(at + 8)));
                }
            }
            draw(clipped);
        }

        if (m.byte(record + 7) & 0x40)
        {
            setBlending(1);
            prepare(0x74, 0x50, 0x54);
            bool clipped = false;
            for (const nfs::u32 corner : { 8u, 0xcu, 0x10u })
                clipped = clipped || m.byte(m.word(record + corner) + 0x14) != 0;
            draw(clipped);
        }

        record = m.word(record);
        if (!record || nfs::u16(m.word(record + 4)) != 3)
            break;
    }
    return record;
}

/* 0x47a190: the sky of a view (eax).  Unless [0x55d2a4], 0x479ed0 first;
 * then, unless [0x6fbc2c] is 1 or the view's kind (its first word, the
 * mirror's as the main view's where the port draws it in full) is 1 -- when
 * [0x55d154] gets [0x7d3684] -- the sky by 0x47b850 and, with [0x55d260],
 * 0x4946e0; with [0x55d2a4], 0x479ed0 after, each handed the view. */
namespace
{

// 0x47a190's work for the view `view`.
void skyOf(App* app, u32 view)
{
    const Memory m{app};

    if (m.word(0x55d2a4) == 0)
        wordCall<frontend::rendersky::sun>(app, view);
    // port (apply_mirror_detail): clouds and lightning in the mirror too
    if (gameSettings(app).skyLevel() == 1 || mirrorAsMain(m.word(view)) == 1)
        m.word(0x55d154, m.word(0x7d3684));
    else
    {
        wordCall<render::skyDomeDrawn>(app, view);
        if (m.word(0x55d260) != 0)
            wordCall<render::lightningDrawn>(app, view);
    }
    if (m.word(0x55d2a4) != 0)
        wordCall<frontend::rendersky::sun>(app, view);
}

}

/* 0x47a880: a view's sky, from the pass in eax; the 8 bytes 0x479100
 * leaves at its frame's -0x10 go to esi's address, returned in eax.  The
 * level of detail is (1 - [0x55d268]) * [0x55d1c8] * [0x53b2f8] rounded; then
 * 0x478dc0 (two outputs on the stack), 0x479080, 0x478e10, 0x470b70,
 * and unless 0x47a4c0 says the view has none: for a view of kind 1 (the
 * mirror's as the main view's where the port draws it in full) the dome by
 * 0x47a1f0 or else 0x4790d0, and unless [0x6fbc2c] is 2 (the port's skyLevel) the rest --
 * 0x479680, 0x4790d0 at that level, 0x470b20, the sky's parts
 * (0x47a190), 0x4799d0, 0x479b90 with [0x55d160], 0x4790d0,
 * 0x470ad0.  Everything goes through those calls; esi is left past the 8
 * bytes it copies. */
namespace
{

// 0x47a880's work for the pass `view`, the two words to `to`.
void viewSkyOf(App* app, u32 view, u32* to)
{
    const Memory m{app};
    // The words simeffects's fogAtCamera (the fog's colour and distance) and rendersky's skyListEnd (the list's two ends) write.
    u32 fog[2] = { 0, 0 };
    u32 ends[2] = { 0, 0 };

    const double detail = M::mul(M::mul(M::sub(1.0, m.load(0x55d268)), m.load(0x55d1c8)), m.loadDouble(0x53b2f8));
    const nfs::u32 level = nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(detail)));
    wordCall<frontend::rendersky::viewRectangle>(app);
    wordCall<frontend::rendersky::skyListStart>(app);
    frontend::simeffects::fogAtCamera(app, view, &fog[0], &fog[1]);
    wordCall<frontend::rendersky::fogBoth>(app, fog[0], fog[1]);
    bool done = wordCall<frontend::rendersky::skyFlat>(app, view) != 0;
    // port (apply_mirror_detail): the sky's dome rather than a flat sky in the mirror too
    if (!done && mirrorAsMain(m.word(view)) == 1)
    {
        done = wordCall<render::flatSkyDrawn>(app) != 0;
        if (!done)
            wordCall<frontend::rendersky::skyListKeep>(app, view);
    }
    done = done || gameSettings(app).skyLevel() == 2;
    if (!done)
    {
        wordCall<frontend::rendersky::skyGradientRing>(app, view);
        wordCall<frontend::rendersky::skyListKeep>(app, view);
        wordCall<frontend::rendersky::fogDensityTimes>(app, fog[1], level);
        wordCall<render::skyDrawn>(app, view);
        wordCall<frontend::rendersky::skyHazeRing>(app, view);
        if (m.word(0x55d160) != 0)
            wordCall<frontend::rendersky::skyCloudRing>(app, view);
        wordCall<frontend::rendersky::skyListKeep>(app, view);
        wordCall<frontend::rendersky::fogDensity>(app, fog[1]);
    }
    frontend::rendersky::skyListEnd(app, ends);
    // movsd twice: the result to [esi]
    to[0] = ends[0];
    to[1] = ends[1];
}

}

/* 0x47a1f0: the sky as one quad over the whole screen, for a flat sky.  A
 * polygon record of 0xa0 bytes is allocated (0x4bbf80, [0x6ff9f8] its
 * texture); four vertices on the stack -- the corners of the screen's rect
 * at [0x6fdc40..4c] (integers), 1500 deep, 1/z 0.000667 -- get their clip
 * codes, and go to 0x478cb0 by value with the texture four times.
 * Returns the record allocation's second word ([frameBase+0x7a]: 0 unless the
 * allocator wrote it). */
namespace
{

u32 flatSkyOf(App* app)
{
    const Memory m{app};
    // The record's slot and the word after it, which the code returns: nothing writes that one.
    u32 taken[2] = { 0, 0 };

    const nfs::u32 texture = m.word(0x6ff9f8);
    const u32 took = frontend::rendercars::host::openListTake(app, &taken[0], 0xa0u);
    if (!took)
        return taken[1];
    /* The four corners: (B, C), (A, C), (A, D), (B, D) of the rect A, B, C, D, the vertices in the arena (kept: the
     * record quadRecord makes stores their addresses and the list is drawn after this returns, case a); their colours the texture, four times, and the flag 0. */
    const arena::Locals corners(app, 0x80);
    const float a = float(nfs::s32(m.word(0x6fdc40))), b = float(nfs::s32(m.word(0x6fdc44)));
    const float c = float(nfs::s32(m.word(0x6fdc48))), d = float(nfs::s32(m.word(0x6fdc4c)));
    const nfs::u32 v[4] = { corners.address(), corners.address() + 0x20, corners.address() + 0x40,
                            corners.address() + 0x60 };
    const float xy[4][2] = { { b, c }, { a, c }, { a, d }, { b, d } };
    for (int i = 0; i < 4; ++i)
    {
        app->getMemory<float>(v[i]) = xy[i][0];
        app->getMemory<float>(v[i] + 4) = xy[i][1];
        m.word(v[i] + 8, 0x44bb8000);
        m.word(v[i] + 0xc, 0x3a2ec33e);
    }
    frontend::rendersky::QuadSource quad;
    for (int i = 0; i < 4; ++i)
    {
        m.byte(v[i] + 0x14, clipCode(m, v[i]));
        quad.vertices[i] = v[i];
        quad.colours[i] = texture;
    }
    quad.flag = 0;
    frontend::rendersky::host::quadRecord(app, taken[0], quad);
    return taken[1];
}

}

/* 0x47b850: the sky's dome, from the view in eax, when [0x55d1f4] asks for
 * one: 0x47b5c0 makes the 13 x 13 vertices at 0x6fdc50 (0x1a0 a row),
 * 0x47b4f0 projects them from the view's position scaled and moved
 * ([0x55d208], [0x55d214], [0x55d218]), 0x47b3a0 with [0x55d250], the
 * sun's glare by 0x47b7d0 when the sky is the textured one and [0x6fbc38]
 * is below 1 (the port lets it through on this driver too); then a list of
 * quad records (allocated by 0x4bbe40, 0x20 each) for the cells whose four
 * corners share no clip bit, flags 2 or 3 (4 more without [0x55d204]), the
 * texture record 0x55d21c, closed by 0x4bbde0 and drawn by 0x4bbf40.  (The
 * port leaves out the cells the alpha test would cut whole.) */
namespace
{

// 0x47b850's work for the view `view`.
void skyDomeOf(App* app, u32 view)
{
    const Memory m{app};

    const nfs::u32 dome = m.word(0x55d1f4);
    if (!dome)
        return;
    const nfs::u32 recordFlags = (dome == 1 ? 3 : 2) | (m.word(0x55d204) ? 0 : 4);
    wordCall<frontend::rendersky::skyWeather>(app);
    const double scale = m.load(0x55d208);
    const double across = M::add(M::mul(m.load(view + 8), scale), m.load(0x55d214));
    const double up = M::add(M::mul(m.load(view + 0x10), scale), m.load(0x55d218));
    wordCall<frontend::rendersky::domeVertices>(app, view, 0xa9, 0x6ff9fc, 0x6ff170, 0x6fdc50, asBits(float(across)), asBits(float(up)));
    if (m.word(0x55d250) != 0)
        wordCall<frontend::rendersky::flashOnGrid>(app);
    // port (apply_alpha_intensity): the glare on every driver
    if (m.word(0x55d1f4) == 1 && 1.0 > double(gameSettings(app).alphaIntensity))
        wordCall<render::glareVerticesSet>(app, 0xa9, 0x6fdc50);
    // The records' block: where Render_GetTm's buffer is now (rendercars's arenaHere).
    nfs::u32 first = 0;
    frontend::rendercars::host::arenaHere(app, &first);
    nfs::u32 record = first;
    nfs::u32 cells = 0;
    nfs::u32 shared = 0;
    const nfs::u32 grid = 0x6fdc50;
    for (nfs::u32 column = 0; column < 12; ++column)
        for (nfs::u32 row = 0; row < 12; ++row)
        {
            const nfs::u32 v00 = grid + 0x1a0 * row + (column << 5), v01 = v00 + 0x20;
            const nfs::u32 v10 = v00 + 0x1a0, v11 = v10 + 0x20;
            shared = nfs::u32(m.byte(v00 + 0x14)) & m.byte(v10 + 0x14) & m.byte(v11 + 0x14);
            if (shared & m.byte(v01 + 0x14))
                continue;
            // port: nor is a cell so thin that the alpha test cuts all of it -- under a clear sky, every one.
            const auto unseen = [&](nfs::u32 vertex) { return port::driver::underAlphaTest(m.word(vertex + 0x10)); };
            if (unseen(v00) && unseen(v10) && unseen(v11) && unseen(v01))
                continue;
            m.word(record + 0x18, 0x55d21c);
            m.word(record + 4, m.word(record + 4) & 0xffff0000);
            m.word(record, record + 0x20);
            app->getMemory<nfs::u16>(record + 6) = nfs::u16(recordFlags);
            m.word(record + 8, v00);
            m.word(record + 0xc, v10);
            m.word(record + 0x10, v11);
            m.word(record + 0x14, v01);
            record += 0x20;
            ++cells;
        }
    if (!cells)
        return;
    const nfs::u32 last = record - 0x20;
    frontend::rendercars::host::arenaTake(app, &first, cells << 5);
    const nfs::u32 list = first;
    m.word(last, 0);
    wordCall<frontend::rendercars::openListAppend>(app, list, last);
}

}

/* 0x4946e0: the lightning, from the view in eax.  Of the 240 bolts at
 * 0x79c570 (0x30 each), each one alive (its first word) gets a colour --
 * pale blue at alpha min(255, life * 510 / [0x55e4ac]), black for a bolt
 * with +4 set -- and its start (+0x10) and each of its points (pointers at
 * +0x20 on, count at +0x1c, the point at +0x10 of each) turned by the view's
 * matrix (+0x44) and projected with their clip codes; every segment whose
 * ends share no clip bit becomes a quad record (0x4bbf80, 0xa0 bytes,
 * flags 5) of the start twice and the point twice, the second of each moved
 * a pixel right and down. */
namespace
{

// 0x4946e0's work for the view `view`.
void lightningOf(App* app, u32 view)
{
    const Memory m{app};
    /* The frame's words as C++ locals: the two vertices it projects (eight words, copied whole into the records,
     * the words it never writes as the stack held them: zero) and the two turned points with their 1/z. */
    u32 startVertex[8] = {}, endVertex[8] = {};
    float startTurned[3] = {}, endTurned[3] = {};
    float startInverse = 0, endInverse = 0;
    auto codeOf = [](u32* vertex) -> nfs::u8& { return *(reinterpret_cast<nfs::u8*>(vertex) + 0x14); };

    // A point at `p` (3 floats) turned by the view's matrix into `s`.
    auto turn = [&](nfs::u32 p, float* s) {
        const nfs::u32 matrix = view + 0x44;
        for (nfs::u32 i = 0; i < 3; ++i)
        {
            const double sum = M::add(M::mul(m.load(p), m.load(matrix + 4 * i)),
                                      M::mul(m.load(p + 4), m.load(matrix + 0xc + 4 * i)));
            s[i] = float(M::add(sum, M::mul(m.load(p + 8), m.load(matrix + 0x18 + 4 * i))));
        }
    };

    wordCall<frontend::renderobjects::boltsStep>(app);
    for (nfs::u32 index = 0; nfs::s32(index) < 0xf0; ++index)
    {
        const nfs::u32 bolt = 0x79c570 + index * 0x30;
        const nfs::u32 life = m.word(bolt);
        if (!life)
            continue;
        nfs::u32 alpha = idiv(life * 510, m.word(0x55e4ac)).quotient;
        if (nfs::s32(alpha) >= 0xff)
            alpha = 0xff;
        const nfs::u32 colour = m.word(bolt + 4) != 0 ? 0 : (alpha << 24) | 0xe2e2ff;
        // The start.
        turn(bolt + 0x10, startTurned);
        projectPoint(m, startTurned, startInverse, startVertex);
        codeOf(startVertex) = clipCode(m, startVertex);
        for (nfs::u32 i = 0;; ++i)
        {
            if (nfs::s32(i) >= nfs::s32(m.word(bolt + 0x1c)))
                break;
            const nfs::u32 point = m.word(bolt + 0x20 + 4 * i) + 0x10;
            turn(point, endTurned);
            projectPoint(m, endTurned, endInverse, endVertex);
            codeOf(endVertex) = clipCode(m, endVertex);
            if (codeOf(startVertex) & codeOf(endVertex))
                continue;
            u32 slot = 0;
            const u32 taken = frontend::rendercars::host::openListTake(app, &slot, 0xa0);
            if (!taken)
                continue;
            const nfs::u32 record = slot;
            app->getMemory<nfs::u16>(record + 4) = 0;
            m.word(record, 0);
            app->getMemory<nfs::u16>(record + 6) = 5;
            m.word(record + 0x18, 0);
            m.word(record + 8, record + 0x20);
            m.word(record + 0xc, record + 0x40);
            m.word(record + 0x10, record + 0x60);
            m.word(record + 0x14, record + 0x80);
            auto copy = [&](nfs::u32 to, nfs::u32 from) {
                for (nfs::u32 k = 0; k < 0x20; k += 4)
                    m.word(to + k, m.word(from + k));
            };
            for (nfs::u32 k = 0; k < 8; ++k)
            {
                m.word(record + 0x40 + 4 * k, startVertex[k]);
                m.word(record + 0x80 + 4 * k, endVertex[k]);
            }
            copy(record + 0x20, record + 0x40);
            copy(record + 0x60, record + 0x80);
            m.word(record + 0x30, colour);
            m.word(record + 0x50, colour);
            m.word(record + 0x70, colour);
            m.word(record + 0x90, colour);
            m.store(record + 0x40, M::add(1.0, m.load(record + 0x40)));
            m.store(record + 0x44, M::add(1.0, m.load(record + 0x44)));
            m.store(record + 0x60, M::add(1.0, m.load(record + 0x60)));
            m.store(record + 0x64, M::add(1.0, m.load(record + 0x64)));
            m.byte(record + 0x54, clipCode(m, record + 0x40));
            m.byte(record + 0x74, clipCode(m, record + 0x60));
        }
    }
}

}

/* 0x482620: the start's countdown, while [0x7d3684] is between 0x120 and
 * 0x220 and [0x552858] (the number) at most 3: 0x475b50's lettering
 * (record 3, [0x55b088]) at the screen's middle (0x4beb80), the number
 * printed by 0x4df690 ("%d" at 0x53b5d4) or the word of 0x4d1850(0x150)
 * for 0, centred by 0x476fb0's width, turned by 0x4ea9e0's matrix (a
 * quarter of a turn per 64 ticks, or 0.05) and sized by the ticks
 * ([0x53b5dc], [0x53b5e0] once more on [0x6fd3b0] 1, [0x53b5e4] for the
 * word), its height from the screen's height ([0x53b5d8], 40 or 80). */
namespace
{

// 0x482620's work (the view it is handed, it does not read).
void countdownOf(App* app)
{
    const Memory m{app};
    // The frame's words as C++ locals: the identity matrix (nfs3.exe 0x47bb94) and the turned one, the number's text and
    // the viewport (left, top, width, height).
    const float identity[9] = { 1.0f, 0, 0, 0, 1.0f, 0, 0, 0, 1.0f };
    float turned[9] = {};
    char numberText[0x14] = {};
    std::int32_t viewLeft = 0, viewTop = 0, viewWidth = 0, viewHeight = 0;
    const nfs::u32 ticks = m.word(0x7d3684);
    if (nfs::s32(ticks) >= 0x220 || nfs::s32(ticks) <= 0x120 || m.byte(0x552858) > 3)
        return;
    m.word(0x55b088, 3);
    port::text::host::viewport(app, viewLeft, viewTop, viewWidth, viewHeight);
    // Half a width and a height, rounded toward zero (sar edx, 31; sub; sar 1).
    auto half = [](nfs::u32 value) { return nfs::u32(nfs::s32(value - nfs::u32(nfs::s32(value) >> 31)) >> 1); };
    const nfs::u32 width = nfs::u32(viewWidth);
    const double heightScale = double(float(M::mul(double(nfs::s32(width)), m.load(0x53b5d8))));
    const nfs::u32 centre = nfs::u32(viewLeft) + half(width);
    const nfs::u32 lines = gameSettings(app).playMode == 1 ? 0x28 : 0x50;
    const nfs::u32 middle = half(nfs::u32(viewHeight)) + nfs::u32(viewTop);
    const double height = M::mul(double(nfs::s32(lines)), heightScale);
    const double top = M::sub(double(nfs::s32(middle)), height);
    const nfs::u8 number = m.byte(0x552858);
    const double topWhole = chopOf(app, top);
    // the top's low half, as sar of the word under it by 16 reads it
    const nfs::u32 y = nfs::u32(nfs::s32(nfs::s16(fp::toInteger<nfs::s32>(topWhole))));
    // The lettering: its matrix by 0x4ea9e0, then 0x475b50 at the centre less half `text`'s width.
    auto print = [&](nfs::u32 angle, nfs::u32 textWidth, auto&& makeText) {
        const nfs::u16 left = nfs::u16(centre - nfs::u32(nfs::s32(textWidth) >> 1));
        const nfs::u32 x = nfs::u32(nfs::s32(nfs::s16(left)));
        frontend::simcameras::host::rotateX(app, identity, angle, turned);
        const nfs::u32 size = m.word(0x679014);
        const char* const made = makeText();
        render::solidTextDrawn(app, reinterpret_cast<const nfs::u8*>(made), x, y, 0x41f00000, size, 0, turned);
    };
    if (number)
    {
        const nfs::u32 t = (0x200 - m.word(0x7d3684)) & 0x3f;
        const double turn = M::mul(double(nfs::s32(t)), m.load(0x53b5dc));
        m.store(0x679014, turn);
        const double size = M::mul(turn, heightScale);
        const double angle = M::mul(-m.load(0x679014), m.load(0x53b5e0));
        m.store(0x679014, size);
        if (gameSettings(app).playMode == 1)
            m.store(0x679014, M::mul(m.load(0x679014), m.load(0x53b5e0)));
        crt::host::sprintf(app, numberText, 0x53b5d4, arena::Words({ number }));
        const u32 textWidth = frontend::rendersky::stringWidth(app, numberText);
        auto numberString = [&]() { return static_cast<const char*>(numberText); };
        print(asBits(float(angle)), textWidth, numberString);
        return;
    }
    const nfs::u32 t = (m.word(0x7d3684) - 0x200) & 7;
    const double grown = M::add(M::mul(double(nfs::s32(t)), m.load(0x53b5dc)), m.load(0x53b5e4));
    m.store(0x679014, M::mul(grown, heightScale));
    if (gameSettings(app).playMode == 1)
        m.store(0x679014, M::mul(m.load(0x679014), m.load(0x53b5e0)));
    const u32 word = u32(wordCall<port::text::lineText>(app, 0x150, 0));
    const u32 textWidth = frontend::rendersky::stringWidth(app, &app->getMemory<char>(word));
    // the word asked for again, under the lettering's words
    print(0x3d4ccccd, textWidth, [&]() {
        return static_cast<const char*>(&app->getMemory<char>(u32(wordCall<port::text::lineText>(app, 0x150, 0))));
    });
}

}

/* 0x4b9bc0: a car's lights (car in eax, view in edx; the mirror counts as
 * the main view, a port): its position (+0x910) and matrix (0x4206f0),
 * nothing when the view is 1 or the car is behind or more than 100 ahead
 * (0x4e0430 into frameBase - 0x28, z against 100 and -[view+0x30]); then the
 * lights' state (0x49c410, 0x49d640, the night set by 0x4b97b0 and
 * 0x4b9550 when [0x6fd4c8]), 0x49d750 .. 0x49d780, the glare
 * (0x49d5c0 with the position raised by [view+0x2c]), the shadow
 * (0x4c7380 without the z-buffer, [0x7a3a60] 0), 0x49c420, and with [0x6fd4ac] 8 and
 * [view+0x34] the headlights' beam on the road (0x492370) when the car
 * faces the camera (0x4e01f0 below 0), its strength the dot times
 * [0x5400f8]. */
namespace
{

// 0x4b9bc0's work for the car `car` in the view `view`.
void carLightsOf(App* app, u32 car, u32 view)
{
    const Memory m{app};
    // The frame's words as C++ locals: the place (frameBase - 0x40), the environment direction (- 0x4c), the camera-space
    // point (- 0x28), the objects' list (- 0x1c) and the glare's point (- 0x34) and depth (- 0x10).
    float place[3], direction[3], turned[3], glareAt[3];
    u32 list[2];
    float glareDepth;
    float* const viewMatrix = vertices::vec::floats(app, view + 0x44);
    float* const viewPlace = vertices::vec::floats(app, view + 0x38);

    std::memcpy(place, &app->getMemory<float>(car + 0x910), sizeof place);
    const u32 placed = wordCall<trackdata::placeColour>(app, car + 0xc, 1);
    const nfs::u32 matrix = placed;
    nfs::u32 lightMatrix = matrix;
    // port (apply_mirror_detail): the mirror as the main view
    if (mirrorAsMain(m.word(view)) == 1)
        return;
    vertices::vec::transform(1, place, viewMatrix, viewPlace, turned);
    if (nfs::s32(asBits(turned[2])) > 0x42c80000)
        return;
    if (-m.load(m.word(0x55fe2c) + 0x30) > double(turned[2]))
        return;
    wordCall<frontend::renderobjects::objectsBegin>(app);
    wordCall<decompiled::sunLightingReset>(app);
    // port (apply_mirror_detail): the mirror as the main view
    if (gameSettings(app).night != 0 && mirrorAsMain(m.word(view)) != 1)
    {
        const u32 night = wordCall<render::nightColourOf>(app, car, matrix);
        const u32 lit = wordCall<frontend::rendercars::trackLitColour>(app, car, night);
        lightMatrix = lit;
    }
    wordCall<frontend::renderobjects::modelSetShading>(app, gameSettings(app).carChromeAndShading() ? 1u : 0u);
    wordCall<frontend::renderobjects::modelSetLight>(app, 0x55d2a8u);
    wordCall<frontend::renderobjects::modelSetColour>(app, lightMatrix);
    wordCall<render::glareColoursSet>(app, 0x4f4f4f4fu, 0x7f7f7f7fu);
    vertices::vec::offset<false>(1, vertices::vec::floats(app, view + 8), place, direction);
    frontend::renderobjects::modelSetEnvironment(app, direction);
    const nfs::u32 camera = m.word(0x55fe2c);
    place[1] = float(M::add(double(place[1]), m.load(camera + 0x2c)));
    const double nearest = modelDepthAll(app, camera, vertices::vec::floats(app, car + 0x8ec), place, viewMatrix,
                                         viewPlace, m.word(m.word(0x563a90) + 4));
    glareDepth = float(nearest);
    // the objects' two ends to the list
    frontend::renderobjects::host::objectsEnd(app, list);
    // sorted into the list
    if (m.word(0x7a3a60) == 0)
        frontend::rendereffects::host::polygonsSorted(app, list, list[0]);
    const double nearer = M::sub(double(turned[2]), m.load(0x7dcfe0));
    const nfs::u32 depth = asBits(float(nearer));
    frontend::renderobjects::host::objectsDraw(app, view, list, depth);
    if (gameSettings(app).track != 8)
        return;
    const nfs::u32 camera2 = m.word(0x55fe2c);
    if (m.word(camera2 + 0x34) == 0)
        return;
    vertices::vec::transform(1, vertices::vec::floats(app, camera2 + 0x38), vertices::vec::floats(app, car + 0x8ec), place,
                             glareAt);
    const double facing = dotOf(app, car + 0x904, view + 0x2c);
    const double dot = double(float(facing));
    if (!(0.0 > dot))
        return;
    const double strength = M::mul(-dot, m.loadDouble(0x5400f8));
    // its seven words as the code pushes them, the last pushed (the lowest) first, laid where the pushes put them
    wordCall<vertices::lightGlowDrawn>(app, view, asBits(glareAt[0]), asBits(glareAt[1]), asBits(glareAt[2]),
                                       0xffff0000u, asBits(float(strength)), asBits(glareDepth), 0u);
}

}

/* 0x4bae00: a detailed car's lights (car in eax, view in edx; the mirror
 * counts as the main view, a port): its model ([car+0x8a4]) and matrix
 * (0x4ba810), nothing without lights in the model ([+0xf8]); the night set
 * (0x4b97b0, 0x4b9550 when [0x6fd4c8]), 0x4ba320, 0x4ba350, the
 * model's position ([car+0x98..0xa0], y raised by [0x540124]) and matrix
 * (+0xc0) for 0x4b93c0; then 0x49de20 draws the headlights (+0xfc, its
 * value kept), the extra ones (+0x18c, with [car+0x660]), and -- between
 * 0x4b9140, 0x4b90e0, 0x4b9280 -- the four brake and indicator lights
 * (+0x108, +0x114, +0x120, +0x12c, raised by [car+0x93c] or [car+0x940])
 * not masked in [car+0x99c]; 0x4e0280, 0x4b8740 and 0x4b81a0 last. */
namespace
{

// 0x4bae00's work for the car `car` in the view `view`.
void detailedCarLightsOf(App* app, u32 car, u32 view)
{
    const Memory m{app};
    // The frame's matrices and places as C++ locals, zero as the arena's frame started: the car's matrix, the body's
    // lean, the wheels' turn, their product, a light's place, the model's place and the body's depth.
    float carMatrix[9] = {}, lean[9] = {}, wheels[9] = {}, product[9] = {};
    float lightPlace[3] = {}, modelPlace[3] = {};
    float bodyDepthKept = 0;
    float* const viewMatrix = vertices::vec::floats(app, view + 0x44);
    float* const viewPlace = vertices::vec::floats(app, view + 0x38);
    const nfs::u32 model = m.word(car + 0x8a4);
    // 0x49de20 for light `which` at `at` of the model, raised by the car's `raise`, its depth not wanted
    auto light = [&](nfs::u32 which, nfs::u32 at, nfs::u32 raise) {
        std::memcpy(lightPlace, &app->getMemory<float>(model + at), sizeof lightPlace);
        const double raised = M::add(double(lightPlace[1]), m.load(car + raise));
        lightPlace[1] = float(raised);
        modelDepthPart(app, model, which, wheels, lightPlace, carMatrix, modelPlace, viewMatrix, viewPlace, 0);
    };

    const u32 average = wordCall<frontend::rendercars::carAverageColour>(app, car);
    nfs::u32 matrix = average;
    if (!model || nfs::s32(m.word(model + 0xf8)) <= 0)
        return;
    // port (apply_mirror_detail): the mirror as the main view
    if (gameSettings(app).night != 0 && mirrorAsMain(m.word(view)) != 1)
    {
        const u32 night = wordCall<render::nightColourOf>(app, car, matrix);
        const u32 lit = wordCall<frontend::rendercars::trackLitColour>(app, car, night);
        matrix = lit;
    }
    wordCall<frontend::rendercars::carStates>(app, view, car, matrix);
    const u32 shade = wordCall<frontend::rendercars::carShade>(app, view, car, matrix);
    const nfs::u32 lights = shade;
    std::memcpy(carMatrix, &app->getMemory<float>(car + 0xc0), sizeof carMatrix);
    std::memcpy(modelPlace, &app->getMemory<float>(car + 0x98), sizeof modelPlace);
    const double up = M::add(double(modelPlace[1]), m.load(0x540124));
    modelPlace[1] = float(up);
    frontend::rendercars::bodyLean(app, car, lean, carMatrix);
    const double bodyDepth =
        modelDepthPart(app, model, 0, lean, vertices::vec::floats(app, model + 0xfc), carMatrix, modelPlace,
                       viewMatrix, viewPlace, lights);
    // kept where the code keeps it, next to the position the callees are handed
    bodyDepthKept = float(bodyDepth);
    if (m.word(car + 0x660))
        modelDepthPart(app, model, 0xc, lean, vertices::vec::floats(app, model + 0x18c), carMatrix, modelPlace,
                       viewMatrix, viewPlace, lights);
    frontend::rendercars::frontWheelTurn(app, car, wheels, 1);
    wordCall<frontend::rendercars::bodyShake>(app, car, 0);
    if (!(m.byte(car + 0x99c) & 1))
        light(1, 0x108, 0x93c);
    if (!(m.byte(car + 0x99c) & 2))
        light(2, 0x114, 0x93c);
    frontend::rendercars::rearWheelTurn(app, car, wheels);
    wordCall<frontend::rendercars::bodyShake>(app, car, 1);
    if (!(m.byte(car + 0x99c) & 8))
        light(3, 0x120, 0x940);
    if (!(m.byte(car + 0x99c) & 4))
        light(4, 0x12c, 0x940);
    vertices::vec::multiply(lean, carMatrix, product);
    frontend::rendercars::carLights(app, view, car, product, modelPlace, asBits(bodyDepthKept), matrix);
    frontend::rendercars::carShadow(app, car, view);
}

}

namespace
{

/* 0x475b50's colours of a face by the eight lights of its look (`look`, at +0x30, 0x40 bytes
 * each: +0 kind, +4 on the face, +8 colour, +0xc on, +0x10 until, +0x18 position, +0x20 range,
 * +0x24 fading by its own +0, ..), summed in its frame (`frameBase`) at frameBase - 0x5a (red), - 0x4e
 * (green), - 0x72 (blue) from the colours at 0x474d20.., held to 255, to the three corners at
 * 0x55cfac: the face `faceIndex` of the letter, its corners' bytes at `face`, their normals from
 * `normals`, the faces' from `faceNormals`.  Its floats where the code keeps them in the frame. */
void eightLights(App* app, u32 frameBase, u32 look, u8 faceIndex, u32 face, u32 normals,
                 u32 faceNormals)
{
    const Memory m{app};
    auto byteAt = [&](u32 address) { return u32(m.byte(address)); };
    auto fild = [&](u32 value) { return double(nfs::s32(value)); };
    const u32 sums[] = { frameBase - 0x5a, frameBase - 0x4e, frameBase - 0x72 };  // red, green, blue: one float a corner
    // The three corners' colours start at 0 (the three zero tables at nfs3.exe 0x474d20, 0x474d2c, 0x474d38).
    for (u32 k = 0; k < 0xc; k += 4)
    {
        m.word(frameBase - 0x5a + k, 0);
        m.word(frameBase - 0x4e + k, 0);
        m.word(frameBase - 0x72 + k, 0);
    }
    // The light's colour times `light` added to corner `k`'s sums.
    auto addLight = [&](u32 k, u32 light) {
        const double value = m.load(light);
        const double red = M::mul(value, m.load(frameBase + 2));
        const double green = M::mul(value, m.load(frameBase + 6));
        const double blue = M::mul(value, m.load(frameBase + 0xa));
        m.store(sums[0] + 4 * k, M::add(red, m.load(sums[0] + 4 * k)));
        m.store(sums[1] + 4 * k, M::add(green, m.load(sums[1] + 4 * k)));
        m.store(sums[2] + 4 * k, M::add(blue, m.load(sums[2] + 4 * k)));
    };
    if (m.word(look + 0x234))
    {
        for (u32 l = 0; l < 8; ++l)
        {
            const u32 light = look + (l << 6);
            if (m.word(light + 0x3c) == 0 || m.word(light + 0x30) != 0)
                continue;
            const u32 until = m.word(light + 0x40);
            if (until != 0xffffffff && nfs::s32(until) < nfs::s32(m.word(0x7d3684)))
            {
                // Its time is up: off, and one fewer.
                m.word(light + 0x3c, 0);
                m.word(look + 0x230, m.word(look + 0x230) - 1);
                m.word(look + 0x234, m.word(look + 0x234) - 1);
                continue;
            }
            const u32 colour = m.word(light + 0x38);
            m.store(frameBase + 2, fild((colour & 0xff0000) >> 16));
            m.store(frameBase + 6, fild((colour & 0xff00) >> 8));
            m.store(frameBase + 0xa, fild(colour & 0xff));
            if (m.word(light + 0x34))
            {
                // On each corner.
                for (u32 k = 0; k < 3; ++k)
                {
                    const double dot =
                        dotOf(app, normals + byteAt(face + k) * 12, light + 0x58);
                    m.store(frameBase + 0x2a, dot);
                    if (!(0.0 >= m.load(frameBase + 0x2a)))
                        addLight(k, frameBase + 0x2a);
                }
                continue;
            }
            // On the face: the same to all three corners.
            const double dot =
                dotOf(app, faceNormals + u32(faceIndex) * 12, light + 0x58);
            m.store(frameBase + 0x36, dot);
            if (0.0 >= m.load(frameBase + 0x36))
                continue;
            for (u32 k = 0; k < 3; ++k)
                addLight(k, frameBase + 0x36);
        }
        if (nfs::s32(m.word(look + 0x234)) > 1)
        {
            // Shared by the lights on.
            m.store(frameBase + 0x1a, M::div(1.0, fild(m.word(look + 0x234))));
            for (u32 k = 0; k < 3; ++k)
            {
                const double share = m.load(frameBase + 0x1a);
                const double red = M::mul(m.load(sums[0] + 4 * k), share);
                const double green = M::mul(m.load(sums[1] + 4 * k), share);
                const double blue = M::mul(share, m.load(sums[2] + 4 * k));
                m.store(sums[0] + 4 * k, red);
                m.store(sums[1] + 4 * k, green);
                m.store(sums[2] + 4 * k, blue);
            }
        }
    }

    // `dot` times the spot's colour and `inverse` added to corner `k`'s sums, each held to 255.
    auto addSpot = [&](u32 k, u32 dot, u32 inverse) {
        const u32 colours[] = { frameBase + 0x1e, frameBase + 0x32, frameBase + 0x2e };
        for (int c = 0; c < 3; ++c)
        {
            const double add = M::mul(M::mul(m.load(dot), m.load(colours[c])), m.load(inverse));
            const u32 to = sums[c] + 4 * k;
            m.store(to, M::add(add, m.load(to)));
            if (nfs::s32(m.word(to)) > 0x437f0000)
                m.word(to, 0x437f0000);
        }
    };
    /* The spot's direction to the point at frameBase - 0x66, from 0x4e0090's distance: 1 over it to
     * `inverse`, the direction made a unit by 0x4ea920's square root. */
    auto direction = [&](u32 spot, u32 inverse) {
        nfs::ExtendedResult distance = nfs::Extended(0.0);
        frontend::simcameras::vectorDistance(app, spot + 0x58, frameBase - 0x66, std::ref(distance));
        const double over = M::div(1.0, distance);
        m.store(frameBase - 0x66, M::sub(m.load(spot + 0x58), m.load(frameBase - 0x66)));
        const double dy = M::sub(m.load(frameBase - 0x62), m.load(spot + 0x5c));
        m.store(frameBase - 0x62, dy);
        const double dy2 = M::mul(dy, m.load(frameBase - 0x62));
        const double dx2 = M::mul(m.load(frameBase - 0x66), m.load(frameBase - 0x66));
        const u32 square = asBits(float(M::add(dy2, dx2)));
        m.store(inverse, over);
        const double root = squareRootOf(app, square);
        const double unit = M::div(1.0, root);
        const double deltaX = M::mul(m.load(frameBase - 0x66), unit);
        const double dyUnit = M::mul(unit, m.load(frameBase - 0x62));
        m.store(frameBase - 0x66, deltaX);
        m.store(frameBase - 0x62, dyUnit);
    };
    // The normal at `normal` against the direction at frameBase - 0x66, to `to`.
    auto facing = [&](u32 normal, u32 to) {
        m.store(to, M::add(M::mul(m.load(normal + 4), m.load(frameBase - 0x62)), M::mul(m.load(normal), m.load(frameBase - 0x66))));
        return !(0.0 >= m.load(to));
    };
    if (m.word(look + 0x230) - m.word(look + 0x234))
    {
        // The lights of kinds 1 and 2 that are not off by +0x24.
        for (u32 l = 0; l < 8; ++l)
        {
            const u32 spot = look + (l << 6);
            if (m.word(spot + 0x3c) == 0)
                continue;
            const u32 kind = m.word(spot + 0x30);
            if ((kind != 1 && kind != 2) || m.word(spot + 0x54) != 0)
                continue;
            const u32 fading = m.word(spot + 0x4c);
            if (m.word(spot + 0x30) == 2 && fading)
            {
                // Fading: its colour times what [+0x4c] holds over +0x50.
                m.store(frameBase - 0x16, M::div(1.0, m.load(spot + 0x50)));
                m.word(frameBase + 0x12, m.word(fading));
                if (0.0 > m.load(frameBase + 0x12))
                    continue;
                const bool within = !(m.load(frameBase + 0x12) >= m.load(spot + 0x50));
                const u32 colour = m.word(spot + 0x38);
                if (within)
                {
                    const double red = fild((colour & 0xff0000) >> 16);
                    const double k = M::mul(m.load(frameBase + 0x12), m.load(frameBase - 0x16));
                    const double redK = M::mul(red, k);
                    const double greenK = M::mul(fild((colour & 0xff00) >> 8), k);
                    const double blueK = M::mul(k, fild(colour & 0xff));
                    m.store(frameBase + 0x1e, redK);
                    m.store(frameBase + 0x32, greenK);
                    m.store(frameBase + 0x2e, blueK);
                }
                else
                {
                    m.store(frameBase + 0x1e, fild((colour & 0xff0000) >> 16));
                    m.store(frameBase + 0x32, fild((colour & 0xff00) >> 8));
                    m.store(frameBase + 0x2e, fild(colour & 0xff));
                }
            }
            else
            {
                const u32 colour = m.word(spot + 0x38);
                m.store(frameBase + 0x1e, fild((colour & 0xff0000) >> 16));
                m.store(frameBase + 0x32, fild((colour & 0xff00) >> 8));
                m.store(frameBase + 0x2e, fild(colour & 0xff));
            }
            if (m.word(spot + 0x34) == 0)
            {
                // On the face, from its middle on the screen.
                double x = m.load(0x55cf9c);
                double y = m.load(0x55cfa0);
                x = M::add(x, m.load(0x55cfbc));
                y = M::add(y, m.load(0x55cfc0));
                x = M::add(x, m.load(0x55cfdc));
                y = M::add(y, m.load(0x55cfe0));
                x = M::mul(x, m.load(0x53b084));
                y = M::mul(y, m.load(0x53b088));
                double w = M::add(m.load(0x55cfa4), m.load(0x55cfc4));
                w = M::add(w, m.load(0x55cfe4));
                w = M::mul(w, m.load(0x53b08c));
                m.store(frameBase - 0x66, x);
                m.store(frameBase - 0x62, y);
                m.store(frameBase - 0x5e, w);
                direction(spot, frameBase + 0xe);
                if (!facing(faceNormals + u32(faceIndex) * 12, frameBase + 0x26))
                    continue;
                for (u32 k = 0; k < 3; ++k)
                    addSpot(k, frameBase + 0x26, frameBase + 0xe);
                continue;
            }
            // On each corner, from where it is on the screen.
            for (u32 k = 0; k < 3; ++k)
            {
                const u32 corner = 0x55cf9c + (k << 5);
                const double x = M::mul(m.load(corner), m.load(0x53b090));
                const double y = M::mul(m.load(corner + 4), m.load(0x53b094));
                m.word(frameBase - 0x5e, m.word(corner + 8));
                m.store(frameBase - 0x66, x);
                m.store(frameBase - 0x62, y);
                direction(spot, frameBase + 0x16);
                if (facing(normals + byteAt(face + k) * 12, frameBase + 0x22))
                    addSpot(k, frameBase + 0x22, frameBase + 0x16);
            }
        }
    }
    // The sums to the corners' colours, opaque.
    for (u32 k = 0; k < 3; ++k)
    {
        u32 channel[3];
        for (int c = 0; c < 3; ++c)
        {
            const double whole = chopOf(app, m.load(sums[c] + 4 * k));
            channel[c] = u32(fp::toInteger<nfs::s32>(nfs::Float(whole)));
        }
        m.word(0x55cfac + (k << 5),
               0xff000000 | ((channel[0] << 16) & 0xff0000) | ((channel[1] << 8) & 0xff00) | (channel[2] & 0xff));
    }
}

}

/* 0x475b50: a line of lettering in solid letters -- the countdown's number,
 * the race's messages -- stdcall:
 *   eax  the text (bytes, 0 ending it), dx, bx  where it starts on the screen
 *   +4   the depth's scale (0: flat letters), +8  the size, +0xc  a texture
 *        record or 0, +0x10  a matrix (0: each letter drawn alone, flat)
 * Its look is record [0x55b088] of the 0x238-byte records at 0x55b08c (kind,
 * colours at +8, +0xc, +0x10, +0x14, fog distances +0x18, +0x1c, a texture
 * at +0x2c, eight lights of 0x40 bytes from +0x30 and their counts at +0x230,
 * +0x234); the letters' models are the font at [0x679010] (first letter at
 * +0, count at +1, a 0x20-byte record a letter from +0x10: vertices, faces,
 * normals, advance).  Each letter's vertices are turned by 0x4e03b0 into
 * a buffer in the frame, put on the screen with a depth from 1 - (z / scale
 * + 2) * 0.1 held to [[0x53b078], 1], s and t from 0x4ea9c0's angle of the
 * normal, and its faces that face the screen drawn by THRASH_drawtri from
 * 0x55cf9c, coloured as the kind asks: by the face's place in the letter, by
 * fog with the depth, by the light on each corner or on the face, or by the
 * eight lights (0x4e01f0, 0x4e0090, 0x4ea920; a light whose time
 * [0x7d3684] has passed is dropped).  The pen moves on by the letter's
 * advance (20 for a byte no letter has) times the size.  Without a scale the
 * letters are drawn flat, depth 1. */
namespace
{

/* 0x475b50's work: the text `text` from the pen (`x`, `y`), the depth's scale `scale` and the size `size` (floats'
 * bits), the texture record `texture` and the matrix `matrix` (nine floats, nullptr for none) its stack words. */
void solidTextOf(App* app, const nfs::u8* text, u32 x, u32 y, u32 scale, u32 size, u32 texture,
                 const float* matrix)
{
    const Memory m{app};
    /* The frame as the code has it (four pushes, then 0x58e4 bytes, frameBase 0x72 under them), in the arena: the
     * two words it keeps from letter to letter (frameBase + 0x3a, frameBase + 0x4a) are read before anything writes them. */
    const arena::Locals frame(app, 16 + 0x58e4);
    const nfs::u32 frameBase = frame.address() + 0x58e4 - 0x72;
    // The letter's turned vertices, then its normals and its faces' normals.
    const nfs::u32 rotated = frameBase - 0x5872;
    // The vertices on the screen, 20 bytes each: x, y, depth, s, t.
    const nfs::u32 screen = frameBase - 0x2872;
    const nfs::u32 corners = 0x55cf9c;  // THRASH's three, 0x20 bytes each: x, y, 1/w, depth, colour, s, t
    nfs::u16 penX = nfs::u16(x), penY = nfs::u16(y);
    auto fild32 = [&](nfs::u32 value) { return double(nfs::s32(value)); };
    auto fild16 = [&](nfs::u16 value) { return double(nfs::s16(value)); };
    auto byteAt = [&](nfs::u32 address) { return nfs::u32(m.byte(address)); };
    // 0x4dfd56 on `value`, then fistp
    nfs::u32 truncated = 0;
    auto truncate = [&](double value) {
        const double whole = chopOf(app, value);
        truncated = nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(whole)));
    };
    // The pen moved on by `width`.
    auto advancePen = [&](double width) {
        truncate(M::add(width, fild16(penX)));
        penX = nfs::u16(truncated);
    };
    // The colour of the channels `red`, `green` and `blue` (0..255) times `light`, chopped, under `top`.
    auto lit = [&](nfs::u32 top, nfs::u32 red, nfs::u32 green, nfs::u32 blue,
                   double light) {
        truncate(M::mul(fild32(red), light));
        const nfs::u32 r = (truncated << 16) & 0xff0000;
        const double g = M::mul(fild32(green), light);
        const double b = M::mul(light, fild32(blue));
        truncate(g);
        const nfs::u32 gr = (truncated << 8) & 0xff00;
        truncate(b);
        return (top & 0xff000000) | r | gr | (truncated & 0xff);
    };

    const nfs::u32 lookIndex = m.word(0x55b088);
    const nfs::u32 look = 0x55b08c + lookIndex * 0x238;
    if (text == nullptr || m.word(0x679010) == 0 || m.word(0x55b088) == 0xffffffff)
        return;
    const nfs::u32 lookTexture = m.word(look + 0x2c);
    if (lookTexture)
    {
        // 0x431900 hands its answer back (graphics::stateAnswer)
        wordCall<graphics::stateAnswer>(app, 1, m.word(lookTexture + 4));
        wordCall<graphics::stateAnswer>(app, 0xd, 1);
    }
    else
    {
        m.word(0x55cfb8, 0);
        m.word(0x55cfd8, 0);
        m.word(0x55cfb4, 0);
        m.word(0x55cfd4, 0x3f800000);
        m.word(0x55cff4, 0x3f800000);
        m.word(0x55cff8, 0x3f800000);
        const nfs::u32 handle = texture;
        wordCall<graphics::stateAnswer>(app, 1, handle ? m.word(handle + 4) : 0);
    }
    truncate(M::add(M::mul(double(asFloat(size)), m.load(m.word(0x679010) + 8)), fild16(penY)));
    penY = nfs::u16(truncated);

    if (!(scale & 0x7fffffff))
    {
        // Flat letters: the colour +0x14, depth 1, 1/w 0.
        const nfs::u32 colour = m.word(look + 0x14);
        m.word(0x55cfac, colour);
        m.word(0x55cfcc, colour);
        m.word(0x55cfec, colour);
        m.word(0x55cffc, m.word(0x55cffc) + 1);
        for (;; ++text)
        {
            if (*text == 0)
                return;
            const nfs::u32 font = m.word(0x679010);
            const nfs::u32 c = nfs::u32(*text);
            double width;
            if (c >= byteAt(font) && nfs::s32(c) < nfs::s32(byteAt(font) + byteAt(font + 1)))
            {
                const nfs::u32 part = font + 0x10 + (c << 5);
                for (nfs::u8 faceIndex = 0;
                     faceIndex < m.byte((nfs::u32(*text) << 5) + m.word(0x679010) + 0x10); ++faceIndex)
                {
                    const nfs::u32 face = m.word(part + 0x1c) + nfs::u32(faceIndex) * 3;
                    const nfs::u32 vertices = m.word(part + 0x10);
                    const nfs::u32 v0 = vertices + byteAt(face) * 12;
                    const double letterSize = double(asFloat(size));
                    const double x0 = M::mul(m.load(v0), letterSize);
                    const nfs::u32 v1 = vertices + byteAt(face + 1) * 12;
                    const double y0 = M::mul(m.load(v0 + 4), letterSize);
                    const double x1 = M::mul(m.load(v1), letterSize);
                    const double y1 = M::mul(m.load(v1 + 4), letterSize);
                    const double y = fild16(penY);
                    const double x = double(float(fild16(penX)));
                    m.store(0x55cf9c, M::add(x0, x));
                    m.store(0x55cfa0, M::sub(y, y0));
                    const nfs::u32 v2 = vertices + byteAt(face + 2) * 12;
                    m.store(0x55cfbc, M::add(x1, x));
                    m.store(0x55cfc0, M::sub(y, y1));
                    const double x2 = M::mul(m.load(v2), letterSize);
                    const double y2 = M::mul(letterSize, m.load(v2 + 4));
                    for (const nfs::u32 k : { 0u, 0x20u, 0x40u })
                        m.word(0x55cfa8 + k, 0x3f800000);
                    for (const nfs::u32 k : { 0u, 0x20u, 0x40u })
                        m.word(0x55cfa4 + k, 0);
                    m.store(0x55cfdc, M::add(x2, x));
                    m.store(0x55cfe0, M::sub(y, y2));
                    port::driver::drawTri(app, 0x55cf9c, 0x55cfbc, 0x55cfdc);
                }
                width = M::mul(double(asFloat(size)), m.load(part + 4));
            }
            else
                width = M::mul(double(asFloat(size)), m.load(0x53b098));
            advancePen(width);
        }
    }

    const double inverseScale = double(float(M::div(1.0, double(asFloat(scale)))));
    {
        const double depthScale = double(asFloat(scale));
        const double fontScale = m.load(m.word(0x679010) + 4);
        if (depthScale < fontScale || depthScale > fontScale)
        {
            // A new scale: every letter's vertices get it at +8, the font at +4.
            nfs::u32 c = byteAt(m.word(0x679010));
            nfs::u32 font;
            for (;; ++c)
            {
                font = m.word(0x679010);
                if (nfs::s32(c) >= nfs::s32(byteAt(font + 1) + byteAt(font)))
                    break;
                const nfs::u32 part = (c << 5) + font + 0x10;
                for (nfs::u32 v = byteAt(part + 2); nfs::s32(v) < nfs::s32(byteAt(part + 3)); ++v)
                    m.word(m.word(part + 0x10) + v * 12 + 8, scale);
            }
            m.word(font + 4, scale);
        }
    }

    // What the code keeps in the frame from letter to letter.
    nfs::u32 normals = m.word(frameBase + 0x3a), faceNormals = m.word(frameBase + 0x4a);

    for (;; ++text)
    {
        if (*text == 0)
            break;
        const nfs::u32 font = m.word(0x679010);
        const nfs::u32 c = nfs::u32(*text);
        if (c < byteAt(font) || nfs::s32(c) >= nfs::s32(byteAt(font) + byteAt(font + 1)))
        {
            advancePen(M::mul(double(asFloat(size)), m.load(0x53b098)));
            continue;
        }
        const nfs::u32 part = font + 0x10 + (c << 5);
        const float* const turning = matrix;
        if (!turning)
        {
            // No matrix: the rest drawn flat by a call of its own, this letter first.
            render::solidTextDrawn(app, text, nfs::u32(nfs::s32(nfs::s16(penX))), nfs::u32(nfs::s32(nfs::s16(penY))), 0, size, texture, nullptr);
            continue;
        }

        // The letter's vertices turned (0x4e03b0) into the frame's buffer, its normals after them,
        // its faces' normals after those.
        auto turn = [&](nfs::u32 count, nfs::u32 from, nfs::u32 to) {
            vertices::vec::turn(i32(count), vertices::vec::floats(app, from), turning, vertices::vec::floats(app, to));
        };
        auto turnFaces = [&]() { turn(byteAt(part + 1), m.word(part + 0x14), faceNormals); };
        const nfs::u32 kind = m.word(look);
        if (kind == 2)
        {
            turn(byteAt(part + 3) * 2, m.word(part + 0x10), rotated);
            normals = rotated + byteAt(part + 3) * 12;
        }
        else if (kind == 3 && m.word(look + 0x2c) == 0)
        {
            turn(byteAt(part + 3), m.word(part + 0x10), rotated);
            faceNormals = rotated + byteAt(part + 3) * 12;
            turnFaces();
        }
        else
        {
            const nfs::u32 kind2 = m.word(look);
            const bool both = kind2 == 4 || (kind2 == 3 && m.word(look + 0x2c) != 0);
            if (!both)
            {
                turn(byteAt(part + 3), m.word(part + 0x10), rotated);
            }
            else
            {
                turn(byteAt(part + 3) * 2, m.word(part + 0x10), rotated);
                const nfs::u32 n = byteAt(part + 3);
                normals = rotated + n * 12;
                faceNormals = rotated + n * 24;
                turnFaces();
            }
        }

        // The vertices onto the screen: x, y, depth, and s, t when textured.
        for (nfs::u32 v = 0; nfs::s32(v) < nfs::s32(byteAt(part + 3)); ++v)
        {
            const nfs::u32 from = rotated + v * 12;
            const nfs::u32 to = screen + v * 20;
            const double letterSize = double(asFloat(size));
            const double x = M::mul(m.load(from), letterSize);
            m.store(to, M::add(x, fild16(penX)));
            const double y = M::mul(letterSize, m.load(from + 4));
            m.store(to + 4, M::sub(fild16(penY), y));
            const double scaled =
                M::mul(M::add(M::mul(m.load(from + 8), inverseScale), m.load(0x53b06c)), m.load(0x53b070));
            const double depth = M::sub(1.0, scaled);
            m.store(to + 8, depth);
            if (!(1.0 >= double(float(depth))))
                m.word(to + 8, 0x3f800000);
            if (!(m.load(to + 8) >= m.loadDouble(0x53b078)))
                m.word(to + 8, 0x37800080);
            if (m.word(look + 0x2c) != 0)
            {
                const nfs::u32 normal = normals + v * 12;
                const double angle =
                    angleOf(app, m.word(normal + 8), m.word(normal + 4));
                m.store(to + 0xc, M::add(angle, m.load(0x53b080)));
                m.store(to + 0x10, M::mul(m.load(0x53b080), M::add(1.0, m.load(normal))));
            }
        }

        // The faces, three vertex bytes each from [part + 0x1c].
        for (nfs::u8 faceIndex = 0; faceIndex < m.byte(m.word(0x679010) + (nfs::u32(*text) << 5) + 0x11); ++faceIndex)
        {
            const nfs::u32 face = m.word(part + 0x1c) + nfs::u32(faceIndex) * 3;
            for (nfs::u32 k = 0; k < 3; ++k)
            {
                const nfs::u32 from = screen + byteAt(face + k) * 20;
                const nfs::u32 to = corners + (k << 5);
                m.store(to, m.load(from));
                m.store(to + 4, m.load(from + 4));
                m.store(to + 0xc, m.load(from + 8));
                if (m.word(look + 0x2c) != 0)
                {
                    m.word(to + 0x18, m.word(from + 0xc));
                    m.word(to + 0x1c, m.word(from + 0x10));
                }
            }
            {
                // Facing the screen: (y2 - y1)(x0 - x1) above (x2 - x1)(y0 - y1).
                const double a =
                    M::mul(M::sub(m.load(0x55cfdc), m.load(0x55cfbc)), M::sub(m.load(0x55cfa0), m.load(0x55cfc0)));
                const double b =
                    M::mul(M::sub(m.load(0x55cfe0), m.load(0x55cfc0)), M::sub(m.load(0x55cf9c), m.load(0x55cfbc)));
                if (!(b > a))
                    continue;
            }
            // The face's normal, and each corner's.
            auto faceNormal = [&]() { return faceNormals + nfs::u32(faceIndex) * 12; };
            auto cornerNormal = [&](nfs::u32 k) { return normals + byteAt(face + k) * 12; };
            const nfs::u32 colours = m.word(look + 0x14);
            switch (m.word(look))
            {
            case 0:
            {
                // The letter's first faces in +8, the next as many in +0xc, the rest in +0x10.
                const nfs::u8 first = m.byte((nfs::u32(*text) << 5) + m.word(0x679010) + 0x10);
                const bool second = nfs::s32(nfs::u32(faceIndex)) < nfs::s32(nfs::u32(first) * 2);
                const nfs::u32 field = faceIndex < first ? 8 : second ? 0xc : 0x10;
                const nfs::u32 colour = m.word(look + field);
                m.word(0x55cfac, colour);
                m.word(0x55cfcc, colour);
                m.word(0x55cfec, colour);
                break;
            }
            case 1:
            {
                // Each corner: +8 nearer than +0x18, +0xc beyond +0x1c, +0x14 at 0, between them
                // +0x14 blended with +0xc or +8 by the depth.
                const nfs::u32 near = m.word(look + 8), far = m.word(look + 0xc);
                for (nfs::u32 k = 0; k < 3; ++k)
                {
                    const nfs::u32 vertex = rotated + byteAt(face + k) * 12;
                    const double z = m.load(vertex + 8);
                    nfs::u32 colour;
                    if (!(z > m.load(look + 0x18)))
                        colour = m.word(look + 8);
                    else if (z >= m.load(look + 0x1c))
                        colour = m.word(look + 0xc);
                    else if (!(m.word(vertex + 8) & 0x7fffffff))
                        colour = m.word(look + 0x14);
                    else
                    {
                        const bool beyond = !(0.0 < z);
                        const nfs::u32 blend = beyond ? near : far;
                        const double t = M::div(m.load(vertex + 8), m.load(look + (beyond ? 0x18 : 0x1c)));
                        const double u = M::sub(1.0, t);
                        const double fogRed = M::mul(fild32((colours >> 16) & 0xff), u);
                        truncate(M::add(fogRed, M::mul(fild32((blend >> 16) & 0xff), t)));
                        const nfs::u32 top = (m.word(look + 0x14) & 0xff000000) | ((truncated << 16) & 0xff0000);
                        const double fogGreen = M::mul(fild32((colours >> 8) & 0xff), u);
                        const double green = M::add(fogGreen, M::mul(fild32((blend >> 8) & 0xff), t));
                        const double fogBlue = M::mul(u, fild32(colours & 0xff));
                        truncate(green);
                        const nfs::u32 greenBits = (truncated << 8) & 0xff00;
                        truncate(M::add(M::mul(t, fild32(blend & 0xff)), fogBlue));
                        colour = top | greenBits | (truncated & 0xff);
                    }
                    m.word(0x55cfac + (k << 5), colour);
                }
                break;
            }
            case 2:
                // Each corner lit by its normal against the light at +0x20.
                for (nfs::u32 k = 0; k < 3; ++k)
                {
                    const double dot = dotOf(app, cornerNormal(k), look + 0x20);
                    const double light = 0.0 > double(float(dot)) ? 0.0 : double(float(dot));
                    const nfs::u32 colour =
                        lit(m.word(look + 0x14), (colours >> 16) & 0xff, (colours >> 8) & 0xff, colours & 0xff, light);
                    m.word(0x55cfac + (k << 5), colour);
                }
                break;
            case 3:
            {
                // The face lit by its normal against the light at +0x20.
                const double dot = dotOf(app, faceNormal(), look + 0x20);
                const double light = 0.0 > double(float(dot)) ? 0.0 : double(float(dot));
                const nfs::u32 colour =
                    lit(m.word(look + 0x14), (colours >> 16) & 0xff, (colours >> 8) & 0xff, colours & 0xff, light);
                m.word(0x55cfac, colour);
                m.word(0x55cfcc, colour);
                m.word(0x55cfec, colour);
                break;
            }
            case 4:
            {
                eightLights(app, frameBase, look, faceIndex, face, normals, faceNormals);
                break;
            }
            default:
                break;
            }

            // 1/w = 1 - depth at +8, then the triangle.
            const double w0 = M::sub(1.0, m.load(0x55cfa8));
            const double w1 = M::sub(1.0, m.load(0x55cfc8));
            const double w2 = M::sub(1.0, m.load(0x55cfe8));
            m.store(0x55cfa4, w0);
            m.store(0x55cfc4, w1);
            m.store(0x55cfe4, w2);
            port::driver::drawTri(app, 0x55cf9c, 0x55cfbc, 0x55cfdc);
        }
        advancePen(M::mul(double(asFloat(size)), m.load(part + 4)));
    }

    if (m.word(look + 0x2c) != 0)
        wordCall<graphics::stateAnswer>(app, 0xd, 0);
}

}

/* 0x4bb200: a medium car's lights (car in eax, view in edx; the mirror
 * counts as the main view, a port), as 0x4bae00 does a detailed car's:
 * its model ([car+0x8a4]) and matrix (0x4206f0), nothing without lights in
 * the model ([+0xf8]); the night set (0x4b97b0 when [0x6fd4c8]),
 * 0x4ba320, 0x4ba350, the position (y raised by [0x54012c]) for
 * 0x4b93c0; the headlights by 0x49de20 (their value kept), then between
 * 0x4b9140, 0x4b90e0, 0x4b9280 the four lights at +0x108, +0x114,
 * +0x120, +0x12c raised by [car+0x93c] or [car+0x940]; 0x4e0280,
 * 0x4b8740 and 0x4b81a0 last. */
namespace
{

// 0x4bb200's work for the car `car` in the view `view`.
void mediumCarLightsOf(App* app, u32 car, u32 view)
{
    const Memory m{app};
    // The frame's matrices and places as C++ locals, zero as the arena's frame started (as detailedCarLightsOf's).
    float carMatrix[9] = {}, lean[9] = {}, wheels[9] = {}, product[9] = {};
    float lightPlace[3] = {}, modelPlace[3] = {};
    float bodyDepthKept = 0;
    float* const viewMatrix = vertices::vec::floats(app, view + 0x44);
    float* const viewPlace = vertices::vec::floats(app, view + 0x38);
    const nfs::u32 model = m.word(car + 0x8a4);
    // 0x49de20 for light `which` at `at` of the model, raised by the car's `raise`, its depth not wanted
    auto light = [&](nfs::u32 which, nfs::u32 at, nfs::u32 raise) {
        std::memcpy(lightPlace, &app->getMemory<float>(model + at), sizeof lightPlace);
        const double raised = M::add(double(lightPlace[1]), m.load(car + raise));
        lightPlace[1] = float(raised);
        modelDepthPart(app, model, which, wheels, lightPlace, carMatrix, modelPlace, viewMatrix, viewPlace, 0);
    };

    const u32 colour = wordCall<trackdata::placeColour>(app, car + 0xc, 1);
    nfs::u32 matrix = colour;
    if (!model || nfs::s32(m.word(model + 0xf8)) <= 0)
        return;
    // port (apply_mirror_detail): the mirror as the main view
    if (gameSettings(app).night != 0 && mirrorAsMain(m.word(view)) != 1)
    {
        const u32 night = wordCall<render::nightColourOf>(app, car, matrix);
        matrix = night;
    }
    wordCall<frontend::rendercars::carStates>(app, view, car, matrix);
    const u32 shade = wordCall<frontend::rendercars::carShade>(app, view, car, matrix);
    std::memcpy(carMatrix, &app->getMemory<float>(car + 0xc0), sizeof carMatrix);
    std::memcpy(modelPlace, &app->getMemory<float>(car + 0x98), sizeof modelPlace);
    const double up = M::add(double(modelPlace[1]), m.load(0x54012c));
    modelPlace[1] = float(up);
    frontend::rendercars::bodyLean(app, car, lean, carMatrix);
    const double bodyDepth =
        modelDepthPart(app, model, 0, lean, vertices::vec::floats(app, model + 0xfc), carMatrix, modelPlace,
                       viewMatrix, viewPlace, shade);
    bodyDepthKept = float(bodyDepth);
    frontend::rendercars::frontWheelTurn(app, car, wheels, 1);
    wordCall<frontend::rendercars::bodyShake>(app, car, 0);
    light(1, 0x108, 0x93c);
    light(2, 0x114, 0x93c);
    frontend::rendercars::rearWheelTurn(app, car, wheels);
    wordCall<frontend::rendercars::bodyShake>(app, car, 1);
    light(3, 0x120, 0x940);
    light(4, 0x12c, 0x940);
    vertices::vec::multiply(lean, carMatrix, product);
    frontend::rendercars::carLights(app, view, car, product, modelPlace, asBits(bodyDepthKept), matrix);
    frontend::rendercars::carShadow(app, car, view);
}

}

/* 0x4b97b0: a car's colour at night (car in eax, its colour in edx; the
 * colour back in eax): the other cars' headlights (+0x734, with bit 0x20 of
 * +0x200) and lights (+0x660) that reach it -- turned to it by 0x4e0430,
 * ahead and within their range (+0x64 .. +0x6c), inside their cone -- add
 * their colours (+0x70, +0x74 when behind) weighted by nearness (and by
 * nearness to the beam's axis for the lights); the average is added to the
 * colour's channels, each held to 0..255, alpha opaque. */
namespace
{

u32 nightColourOfCar(App* app, u32 car, u32 colour)
{
    const Memory m{app};
    // fistp
    auto integer = [](double value) { return nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(value))); };
    // |value|: fld, fchs when below 0
    auto magnitude = [](float value) {
        const double loaded = value;
        return 0.0 > loaded ? -loaded : loaded;
    };
    // The point turned into the light's space (`v`, by 0x4e0430); true when it is lit:
    // its z from [light+0x64] to [light+0x6c], x and y within z either way.
    auto inBeam = [&](nfs::u32 light, const float* v) {
        const double z = v[2];
        return z >= m.load(light + 0x64) && !(z > m.load(light + 0x6c)) && !(magnitude(v[0]) > z)
               && !(magnitude(v[1]) > z);
    };
    // The light's colour at `weight` (a float) added to the sums.
    nfs::u32 count = 0, red = 0, green = 0, blue = 0;
    auto add = [&](nfs::u32 light, double weight) {
        red += integer(M::mul(double(nfs::s32((light >> 16) & 0xff)), weight));
        green += integer(M::mul(double(nfs::s32((light >> 8) & 0xff)), weight));
        blue += integer(M::mul(double(nfs::s32(light & 0xff)), weight));
        ++count;
    };

    // The point: the car's position, as 0x4e0430 takes it; its place for a headlight and for a light.
    float point[3];
    std::memcpy(point, &app->getMemory<nfs::u8>(car + 0x98), sizeof point);
    float beam[3], lamp[3];
    for (nfs::u32 i = 0; nfs::s32(i) < nfs::s32(m.word(0x5efd9c)); ++i)
    {
        const nfs::u32 other = m.word(i * 4 + 0x5efac8);
        const nfs::u8 state = m.byte(other + 0x200);
        if ((state & 0x40) || !m.byte(other + 0x89) || m.byte(other + 0x88) || other == car)
            continue;
        if ((state & 0x20) && m.word(other + 0x734) != 0)
        {
            const nfs::u32 light = other + 0x734;
            nfs::u32 lightColour = m.word(light + 0x70);
            vertices::vec::transform(1, point, vertices::vec::floats(app, light + 0x28),
                                     vertices::vec::floats(app, light + 0x58), beam);
            if (0.0 > double(beam[2]))
            {
                // Behind it: z the other way, the rear colour.
                beam[2] = asFloat(asBits(beam[2]) ^ 0x80000000);
                lightColour = m.word(light + 0x74);
            }
            if (!inBeam(light, beam))
                continue;
            const double weight = double(float(M::sub(1.0, M::div(double(beam[2]), m.load(light + 0x6c)))));
            add(lightColour, weight);
        }
        if (m.word(other + 0x660) == 0)
            continue;
        const nfs::u32 light = other + 0x660;
        vertices::vec::transform(1, point, vertices::vec::floats(app, other + 0x688),
                                 vertices::vec::floats(app, other + 0x6b8), lamp);
        if (!inBeam(light, lamp))
            continue;
        const double ahead = double(float(M::sub(1.0, M::div(double(lamp[2]), m.load(light + 0x6c)))));
        const double across = M::div(double(float(magnitude(lamp[0]))), double(lamp[2]));
        const nfs::u32 lightColour = m.word(light + 0x70);
        add(lightColour, double(float(M::mul(M::sub(1.0, across), ahead))));
    }
    nfs::u32 result = colour;
    if (count != 0)
    {
        const nfs::s32 n = nfs::s32(count);
        // A channel of the colour plus the average, held to 0..255.
        auto channel = [&](nfs::u32 value, nfs::u32 sum) {
            const nfs::s32 v = nfs::s32(value + nfs::u32(nfs::s32(sum) / n));
            return nfs::u32(v < 0 ? 0 : v > 0xff ? 0xff : v);
        };
        result = 0xff000000 | (channel((colour >> 16) & 0xff, red) << 16) | (channel((colour >> 8) & 0xff, green) << 8)
                 | channel(colour & 0xff, blue);
    }
    return result;
}

}

/* 0x41b9b0: a view's pass (view in eax): the glare colour at 0x552e1c --
 * grey, darkened by the sun's glare [0x6fbc38] when that is below 1 (on
 * every driver, a port) -- then 0x41aaf0 for the view, the cars' 0x42d160
 * for the main view, 0x41cdc0 with the track's record, the four
 * 0x4c7790s, 0x41b8c0, the two 0x4c7940s, 0x4217e0 and 0x494170. */
namespace
{

// 0x41b9b0's work for the view `view`.
void viewPassOf(App* app, u32 view)
{
    const Memory m{app};
    /* The frame as the code has it (five pushes, then 0x38 bytes), in the arena: track's drawTrackBlocks and
     * bracketOrdered write their lists to it by address. */
    const arena::Locals frame(app, 20 + 0x38);
    const nfs::u32 frameBase = frame.address() + 0x38;

    m.word(0x552e1c, 0x7f7f7f7f);
    // port (apply_alpha_intensity): the glare on every driver
    const double glare = double(gameSettings(app).alphaIntensity);
    if (1.0 > glare)
    {
        const nfs::u32 scale =
            nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(M::mul(glare, m.loadDouble(0x536cac)))));
        m.word(0x552e1c, darkened(m.word(0x552e1c), scale));
    }
    const nfs::u32 kind = m.word(view);
    if (kind == 0)
        wordCall<track::viewOnCameraBlock>(app, view, m.word(view + 4));
    else if (kind == 1)
        wordCall<track::viewOnCameraBlock>(app, view, 1);
    if (m.word(view) == 0 && m.word(view + 4) == 0)
        for (nfs::u32 i = 0; nfs::s32(i) < nfs::s32(m.word(0x5efd9c)); ++i)
        {
            const nfs::u32 car = m.word(i * 4 + 0x5efac8);
            if (!(m.byte(car + 0x200) & 0x40) && !m.byte(car + 0x88))
                wordCall<raceload::placeShadow>(app, car);
        }
    const nfs::u32 track = m.word(m.word(0x5dd830) + 0x10) * 0x5c0 + 0x571370;
    wordCall<track::drawTrackBlocks>(app, view, track + 0xb4, frameBase - 0x38);
    const nfs::u32 slots[] = { 0x7dcfe8, 0x7dcff4, 0x7dcff0, 0x7dcfe4 };
    const nfs::u32 values[] = { 0x38, 0x30, 0x20, 0x28 };
    for (int k = 0; k < 4; ++k)
        wordCall<vertices::bucketsDepthedInto>(app, m.word(frameBase - values[k]), m.word(slots[k]));
    wordCall<track::bracketOrdered>(app, frameBase - 0x10);
    wordCall<frontend::rendereffects::drawListAdd>(app, m.word(frameBase - 0x10), m.word(frameBase - 0xc), m.word(0x7dcff8));
    wordCall<frontend::rendereffects::drawListAdd>(app, m.word(frameBase - 0x18), m.word(frameBase - 0x14), m.word(0x7dcff8));
    const u32 node = wordCall<carstate::nodeOfCamera>(app, m.word(view + 4));
    wordCall<frontend::renderobjects::conesDraw>(app, view, node);
}

}

/* 0x434870's core: the polygon lists' drawers for the driver's abilities
 * ([0x7a3a58]): the drawers that draw by z with the 0x40 ability, else the lists'. */
void choosePolygonDrawers(nfs::App* app)
{
    const Memory m{app};
    const nfs::u8 abilities = m.byte(0x7a3a58);
    collide::polygonDrawersChosen((abilities & 0x40) ? collide::PolygonDrawers::ByZ : collide::PolygonDrawers::Lists);
}

namespace
{

// The glare's darkening of the two colours, a double: its integer from the glare by fistp.
constexpr u32 kGlareToColourScale = 0x53c698;
constexpr u32 kGlareColours = 0x55e6dc;  // two colours

/* 0x49d800's work: the two colours to kGlareColours, darkened by the sun's glare (gameSettings'
 * alpha intensity, on every driver: a port) times [kGlareToColourScale] when the glare is below 1. */
void setGlareColours(App* app, u32 first, u32 second)
{
    const Memory m{app};
    const double glare = double(gameSettings(app).alphaIntensity);
    // fld1; fcomp; sahf; jbe: not below for a NaN, as 1 > NaN is false
    if (1.0 > glare)
    {
        const u32 scale =
            u32(fp::toInteger<nfs::s32>(nfs::Float(M::mul(glare, m.loadDouble(kGlareToColourScale)))));
        first = darkened(first, scale);
        second = darkened(second, scale);
    }
    put(app, kGlareColours + 4, second);
    put(app, kGlareColours, first);
}

}

/* 0x472d10: the detail settings, the game's highest of the five it chose by
 * the machine's speed: the eight words of each of the tables at 0x472168.. to
 * 0x6fbc28 (the view distance, kept full: a port), 0x6fbc2c, 0x6fbc1c,
 * 0x6fbc30, 0x6fbc20, 0x6fbc24, 0x6fbc3c and 0x791b28; the glare at 1 (0.5
 * when 0x4ee310 finds the driver's name at 0x53b01c), the screen width
 * (640) for 0x4bee80, and 0x4483a0, 0x448330's choice of 0x6fbc34. */
namespace
{

// 0x472d10's work; its result, the table it chose for [0x791b28].
u32 detailSettingsOf(App* app)
{
    const Memory m{app};
    /* The frame as the code has it (six pushes, then 0x174 bytes), in the arena: menulists's copyChosenMode
     * copies the chosen mode into it by address. */
    const arena::Locals frame(app, 24 + 0x174);
    const nfs::u32 frameBase = frame.address() + 0x174;
    GameSettings& settings = gameSettings(app);
    // The eight tables of five words (movsd, movsd, movsw), in the frame as the code keeps them.
    const nfs::u32 tables[] = { 0x60, 0x30, 0x54, 0x48, 0x3c, 0xc, 0x24, 0x18 };
    // The eight tables of five 16-bit words (nfs3.exe 0x472168), as bytes.
    constexpr nfs::u32 kDetailTables[20] = { 0x00030003, 0x00010002, 0x00020001, 0x00010001, 0x00000000,
                                             0x00000000, 0x00010001, 0x00020001, 0x00010002, 0x00000000,
                                             0x00010002, 0x00000001, 0x00000000, 0x00010001, 0x00010001,
                                             0x00000000, 0x00010001, 0x00000001, 0x00000000, 0x00010001 };
    for (nfs::u32 k = 0; k < 8; ++k)
    {
        if (k == 7)
            settings.unknown1868 = 2;
        for (nfs::u32 b = 0; b < 10; b += 2)
        {
            nfs::u16 entry;
            std::memcpy(&entry, reinterpret_cast<const char*>(kDetailTables) + 10 * k + b, 2);
            app->getMemory<nfs::u16>(frameBase - tables[k] + b) = entry;
        }
    }
    // The detail for the fastest machine the game knows of: no phone is slower.
    const nfs::u32 level = 4;
    auto entryOf = [&](nfs::u32 table) {
        return nfs::u32(nfs::s32(m.word(frameBase + level * 2 - table - 2)) >> 16);
    };
    settings.viewDistance = 0;  // port (apply_view_distance): View Distance Full at any CPU speed
    settings.skyDetail = entryOf(0x30);
    settings.detailLevel = entryOf(0x48);
    const nfs::u32 flagFc = entryOf(0x18);
    settings.effectsLevel = entryOf(0x3c);
    const nfs::u32 specular = entryOf(0xc);
    settings.detailFlag104 = 1;
    settings.nearPolygons = 1;
    settings.useSpecular = specular;
    const nfs::u32 lights = entryOf(0x24);
    settings.alphaIntensityBits = 0x3f800000;
    settings.detailFlagFc = flagFc;
    settings.useLights = lights;
    const nfs::u32 abilities = m.word(0x7a3a58);
    settings.wideScreen = 0;
    settings.configVersion = abilities;
    if (abilities & 0x40)
    {
        const u32 differs = wordCall<crt::strcmp>(app, 0x7a3a74, 0x53b01c);
        if (!differs)
            settings.alphaIntensityBits = 0x3f000000;
    }
    // port: Auto at 1.00 (screen_shapes.h); the game's 640 wide
    const nfs::u32 width = nfs3hp::kAutoFullMark;
    const u32 mode = wordCall<graphics::screenModeFor>(app, width);
    wordCall<frontend::menulists::chooseModeOfWidth>(app, mode);
    wordCall<frontend::menulists::copyChosenMode>(app, frameBase - 0x174);
    if (m.word(frameBase - 0x164))
        settings.projectedText = 1;
    else
    {
        settings.detailFlagFc = 0;
        settings.projectedText = 0;
    }
    const nfs::u32 table = entryOf(0x54);
    m.word(0x791b28, table);
    return table;
}

}

/* 0x4ddb40: the sparks of a group (eax: the group at +4) -- the
 * [0x8ca278] records of 20 bytes from 0x8c08c0 + group * 400: x, y, a
 * count, a size, an angle -- each with a count drawn as a quad record
 * (0x4bbf80, 0xa0 bytes, flags 1, texture 0x8ca288) turned by the angle
 * (0x4ea950, 0x4ea930), its size scaled by the count over [0x8ca27c]
 * when [0x8ca22c] is 1, its grey [0x8ca284] * count / [0x8ca27c] darkened by
 * the sun's glare times [0x5497dc] when that is below 1 (on every driver, a
 * port), depth 0.1, 1/w 0.9, with the corners' clip codes. */
namespace
{

// 0x4ddb40's work for the view `view`.
void sparksOf(App* app, u32 view)
{
    const Memory m{app};
    const nfs::u32 group = m.word(view + 4);
    u32 record = 0;  // the record's slot, as rendercars's openListTake fills it
    const nfs::u32 glareScale = nfs::u32(fp::toInteger<nfs::s32>(
        nfs::Float(M::mul(double(gameSettings(app).alphaIntensity), m.loadDouble(0x5497dc)))));
    auto asDouble = [](nfs::u32 bits) { return double(asFloat(bits)); };

    for (nfs::u32 i = 0; nfs::s32(i) < nfs::s32(m.word(0x8ca278)); ++i)
    {
        const nfs::u32 spark = i * 20 + group * 400 + 0x8c08c0;
        nfs::u32 sizeBits = m.word(spark + 0xc);
        const nfs::u32 angle = m.word(spark + 0x10);
        const nfs::u32 xBits = m.word(spark), yBits = m.word(spark + 4);
        const nfs::u32 count = m.word(spark + 8);
        if (!count)
            continue;
        const nfs::u32 grey = idiv(m.word(0x8ca284) * count, m.word(0x8ca27c)).quotient;
        if (m.word(0x8ca22c) == 1)
            sizeBits = asBits(float(M::div(M::mul(fild32(m, spark + 8), asDouble(sizeBits)), fild32(m, 0x8ca27c))));
        const double cosine = cosineOf(app, angle);
        const double a = M::mul(cosine, asDouble(sizeBits));
        const double sine = sineOf(app, angle);
        const double b = M::mul(sine, asDouble(sizeBits));
        // The corners on the screen, each a float.
        float xs[4], ys[4];
        {
            const double x = asDouble(xBits), y = asDouble(yBits), aa = double(float(a));
            const double sx = m.load(0x56009c), sy = m.load(0x5600a0), offsetX = m.load(0x5600a4), offsetY = m.load(0x5600a8);
            const double y1 = M::mul(M::add(y, aa), sy);
            const double x1 = M::mul(M::add(x, aa), sx);
            const double y2 = M::mul(M::sub(y, aa), sy);
            const double x2 = M::mul(M::sub(x, aa), sx);
            const double bb = double(float(b));
            const double x3 = M::mul(M::sub(x, bb), sx);
            const double y3 = M::mul(M::add(y, bb), sy);
            ys[1] = float(M::add(y1, offsetY));
            const double x4 = M::mul(M::add(x, bb), sx);
            const double y4 = M::mul(M::sub(y, bb), sy);
            xs[0] = float(M::add(x1, offsetX));
            ys[3] = float(M::add(y2, offsetY));
            xs[2] = float(M::add(x2, offsetX));
            xs[1] = float(M::add(x3, offsetX));
            ys[0] = float(M::add(y3, offsetY));
            xs[3] = float(M::add(x4, offsetX));
            ys[2] = float(M::add(y4, offsetY));
        }
        const u32 taken = frontend::rendercars::host::openListTake(app, &record, 0xa0u);
        if (!taken)
            break;
        nfs::u32 colour = (grey << 8) | (grey << 16) | (grey << 24) | grey;
        // port (apply_alpha_intensity): the glare on every driver
        if (1.0 > double(gameSettings(app).alphaIntensity))
            colour = darkened(colour, glareScale);
        app->getMemory<nfs::u16>(record + 4) = 0;
        app->getMemory<nfs::u16>(record + 6) = 1;
        m.word(record + 0x18, 0x8ca288);
        m.word(record + 8, record + 0x20);
        m.word(record + 0xc, record + 0x40);
        m.word(record + 0x10, record + 0x60);
        m.word(record + 0x14, record + 0x80);
        // The corners: (x, y), their clip codes, the grey.
        for (int k = 0; k < 4; ++k)
        {
            const nfs::u32 v = record + 0x20 + 0x20 * k;
            m.word(v + 8, 0x3dcccccd);
            m.word(v + 0xc, 0x3f666666);
            m.word(v, asBits(xs[k]));
            m.word(v + 4, asBits(ys[k]));
            m.byte(v + 0x14, clipCode(m, v));
            m.word(v + 0x10, colour);
        }
    }
}

}

/* 0x491190: a light's glow, stdcall (view in eax; +4, +8, +0xc the light's
 * position as integers, +0x10 its kind): unless the detail [0x6fbc30] is 2
 * or the kind's blinking (0x55e3e0, 12 bytes a kind: phase, shift) has it
 * off, the position times [0x53bca0] turned by the view's matrix (+0x44)
 * and moved (+0x38), between 1 and 256 deep, projected and clip-coded twice
 * (1/z then 1/z times [0x53bca8]), and on the screen: two quad records
 * (0x4bbde0, 0xa0 bytes, flags 1) of the kind's colour (darkened by the
 * sun's glare when that is below 1, on every driver as a port), the inner
 * one also by the depth, each a square of the kind's size turned by an angle
 * from x / z (0x4ea930, 0x4ea950), textures 0x8b47bc and 0x8b4840; the
 * second linked to the first and handed to 0x4c7610. */
namespace
{

/* 0x491190's work for the view `view`, the light at the integers `x`, `y`, `z`, its kind `kind` (its four stack
 * words); its result, as below. */
u32 glowOf(App* app, u32 view, u32 x, u32 y, u32 z, u32 kind)
{
    const Memory m{app};
    /* The frame's words as C++ locals, zero as the arena's frame started: the light on the screen (x, y, z, 1/z,
     * colour, code; copied whole to the quads' corners, the words it never writes as the stack holds them), the light's
     * place and its place in the view with the depth, 1/z, the kind's colour and size, and the two records' slots. */
    u32 vertex[8] = {};
    float point[3] = {}, turned[3] = {};
    float inverse = 0;
    u32 colour = 0;
    float sizeOf = 0;
    u32 slot1 = 0, slot2 = 0;
    auto codeOf = [](u32* v) -> nfs::u8& { return *(reinterpret_cast<nfs::u8*>(v) + 0x14); };
    // rep movsd of a 0x20-byte vertex: to an arena vertex from the frame's, or from another arena vertex
    auto copyVertex = [&](nfs::u32 to, const u32* from) {
        for (nfs::u32 k = 0; k < 8; ++k)
            m.word(to + 4 * k, from[k]);
    };
    auto copyArena = [&](nfs::u32 to, nfs::u32 from) {
        for (nfs::u32 k = 0; k < 0x20; k += 4)
            m.word(to + k, m.word(from + k));
    };
    // What the glow gives back when the vertex is clipped: 1/z's bits when it is behind, else x's.
    auto clippedValue = [&](const u32* v) {
        const nfs::u32 w = v[3];
        return (w & 0x80000000) || nfs::s32(w) >= nfs::s32(m.word(0x7d34f8)) ? w : v[0];
    };
    // One of the two quads: the vertex copied to its corners (`first` and those at corner1..3), turned by `angle` with
    // half sizes `across`, `down` (kept in the quad, with the angle and the sine's share), clip-coded.
    struct Quad
    {
        nfs::u32 corner1, corner2, corner3;
        float angle, across, down, sine;
    };
    auto quad = [&](Quad& q, nfs::u32 first, double across, double down, double angle) {
        q.angle = float(angle);
        copyVertex(q.corner3, vertex);
        const double turn = M::mul(M::add(1.0, double(q.angle)), m.load(0x53bcb8));
        copyArena(q.corner2, q.corner3);
        q.across = float(across);
        q.down = float(down);
        copyArena(q.corner1, q.corner2);
        q.angle = float(turn);
        const nfs::u32 sineAngle = asBits(q.angle);
        copyArena(first, q.corner1);
        const double sineTaken = sineOf(app, sineAngle);
        const double sine = M::mul(sineTaken, double(q.across));
        const nfs::u32 cosineAngle = asBits(q.angle);
        q.sine = float(sine);
        const double cosineTaken = cosineOf(app, cosineAngle);
        const double cosine = M::mul(cosineTaken, double(q.down));
        const double s = double(q.sine);
        {
            const double x = M::sub(m.load(first), s);
            const double y = M::add(m.load(first + 4), cosine);
            const nfs::u32 v = q.corner1;
            m.store(first, x);
            m.store(first + 4, y);
            const double x1 = M::add(m.load(v), cosine);
            const double y1 = M::add(m.load(v + 4), s);
            m.store(v, x1);
            m.store(v + 4, y1);
        }
        {
            const nfs::u32 v = q.corner2;
            const double x = M::add(m.load(v), s);
            const double y = M::sub(m.load(v + 4), cosine);
            m.store(v, x);
            m.store(v + 4, y);
        }
        {
            const nfs::u32 v = q.corner3;
            const double x = M::sub(m.load(v), cosine);
            const double y = M::sub(m.load(v + 4), s);
            m.store(v, x);
            m.store(v + 4, y);
        }
        m.byte(first + 0x14, clipCode(m, first));
        for (nfs::u32 v : { q.corner1, q.corner2, q.corner3 })
            m.byte(v + 0x14, clipCode(m, v));
    };

    kind &= 0xf;
    if (gameSettings(app).effectsLevel == 2)
        return view;
    const nfs::u32 blink = kind * 12 + 0x55e3e0;
    if (app->getMemory<nfs::u16>(blink) != 0)
    {
        const nfs::u32 phase = m.byte(blink + 3), shift = m.byte(blink + 2);
        const nfs::u32 on = nfs::u32(nfs::s32(m.word(0x7d3684) + phase) >> (shift & 31));
        if (on & 1)
            return on;
    }
    colour = m.word(kind * 12 + 0x55e3dc);
    sizeOf = asFloat(m.word(kind * 12 + 0x55e3e4));
    // port (apply_alpha_intensity): the glare on every driver
    {
        const double glare = double(gameSettings(app).alphaIntensity);
        if (1.0 > glare)
        {
            const nfs::u32 scale =
                nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(M::mul(glare, m.loadDouble(0x53bc98)))));
            colour = darkened(colour, scale);
        }
    }
    {
        // Into the view: times [0x53bca0], turned by +0x44, moved by +0x38.
        const double c = m.loadDouble(0x53bca0);
        const double px = M::mul(double(nfs::s32(x)), c);
        const double py = M::mul(double(nfs::s32(y)), c);
        const double pz = M::mul(c, double(nfs::s32(z)));
        point[0] = float(px);
        point[1] = float(py);
        point[2] = float(pz);
        const nfs::u32 mx = view + 0x44;
        double t[3];
        for (int i = 0; i < 3; ++i)
            t[i] = M::add(M::add(M::mul(double(point[0]), m.load(mx + 4 * i)), M::mul(double(point[1]), m.load(mx + 0xc + 4 * i))),
                          M::mul(double(point[2]), m.load(mx + 0x18 + 4 * i)));
        for (int i = 0; i < 3; ++i)
            turned[i] = float(t[i]);
        for (int i = 0; i < 3; ++i)
            turned[i] = float(M::add(double(turned[i]), m.load(view + 0x38 + 4 * i)));
    }
    const nfs::u32 depthBits = asBits(turned[2]);
    if (nfs::s32(depthBits) > 0x43800000 || nfs::s32(depthBits) < 0x3f800000)
        return depthBits;
    if (!(depthBits & 0x7fffffff))
        turned[2] = asFloat(0x37800080);
    {
        // The vertex: x, y, z, 1/z.
        inverse = float(M::div(1.0, double(turned[2])));
        const double sx = M::mul(m.load(0x56009c), double(inverse));
        const double sy = M::mul(M::mul(m.load(0x5600a0), double(inverse)), double(turned[1]));
        vertex[3] = asBits(inverse);
        const double x = M::mul(sx, double(turned[0]));
        const nfs::u32 zBits = asBits(turned[2]);
        vertex[0] = asBits(float(M::add(x, m.load(0x5600a4))));
        vertex[2] = zBits;
        vertex[1] = asBits(float(M::add(sy, m.load(0x5600a8))));
    }
    codeOf(vertex) = clipCode(m, vertex);
    vertex[3] = asBits(float(M::mul(double(asFloat(vertex[3])), m.loadDouble(0x53bca8))));
    codeOf(vertex) = clipCode(m, vertex);
    if (codeOf(vertex))
        return clippedValue(vertex);
    {
        // The inner glow: the colour darkened by the depth too.
        const nfs::u32 depth = nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(double(turned[2]))));
        vertex[4] = darkened(colour, (0x100 - depth) << 8);
    }
    if (!frontend::rendercars::host::arenaTake(app, &slot1, 0xa0))
        return 0;
    {
        const nfs::u32 record = slot1;
        Quad first = { record + 0x40, record + 0x60, record + 0x80, 0, 0, 0, 0 };
        const double angle = M::div(double(turned[0]), double(turned[2]));
        app->getMemory<nfs::u16>(record + 4) = 0;
        const double e = m.loadDouble(0x53bcb0);
        const double se = M::mul(m.load(0x56009c), e);
        m.word(record, 0);
        const double et = M::mul(e, m.load(0x5600a0));
        app->getMemory<nfs::u16>(record + 6) = 1;
        m.word(record + 0x18, 0x8b47bc);
        const double size = double(sizeOf);
        const double across = M::mul(se, size);
        m.word(record + 8, record + 0x20);
        const double down = M::mul(size, et);
        m.word(record + 0xc, first.corner1);
        m.word(record + 0x10, first.corner2);
        m.word(record + 0x14, first.corner3);
        m.word(record + 0x1c, vertex[2]);
        quad(first, record + 0x20, across, down, angle);
    }
    // The outer glow, linked to the inner one.
    vertex[4] = colour;
    if (!frontend::rendercars::host::arenaTake(app, &slot2, 0xa0))
        return 0;
    {
        const nfs::u32 record = slot2;
        const double sx = M::mul(m.load(0x56009c), double(asFloat(vertex[3])));
        const double sy = M::mul(m.load(0x5600a0), double(asFloat(vertex[3])));
        const double size = double(sizeOf);
        const double sw = M::mul(sx, size);
        Quad second = { record + 0x40, record + 0x60, record + 0x80, 0, 0, 0, 0 };
        const double angle = M::div(double(turned[0]), double(turned[2]));
        app->getMemory<nfs::u16>(record + 4) = 0;
        m.word(record, slot1);
        const double sh = M::mul(size, sy);
        app->getMemory<nfs::u16>(record + 6) = 1;
        const double f = m.loadDouble(0x53bcc0);
        const double across = M::mul(sw, f);
        m.word(record + 0x18, 0x8b4840);
        const double down = M::mul(f, sh);
        m.word(record + 8, record + 0x20);
        m.word(record + 0xc, second.corner1);
        m.word(record + 0x10, second.corner2);
        m.word(record + 0x14, second.corner3);
        m.word(record + 0x1c, vertex[2]);
        quad(second, record + 0x20, across, down, angle);
    }
    return wordCall<vertices::bucketsSortedInto>(app, slot2, m.word(0x7dcffc));
}

}

namespace
{

// The glare's darkening of vertices' colours, a double: its integer from the glare by fistp.
constexpr double kGlareToVertexScale = 65536.0;  // [0x53b418]
constexpr u32 kVertexBytes = 0x20, kVertexColour = 0x10;

/* 0x47b7d0's work: the colours of `count` vertices from `vertices` darkened by the sun's glare
 * (gameSettings' alpha intensity) times [kGlareToVertexScale]. */
void glareVertexColours(App* app, u32 count, u32 vertices)
{
    const Memory m{app};
    const u32 scale = u32(fp::toInteger<nfs::s32>(
        nfs::Float(M::mul(double(gameSettings(app).alphaIntensity), kGlareToVertexScale))));
    for (u32 left = count; left != 0; --left, vertices += kVertexBytes)
        put(app, vertices + kVertexColour, darkened(at(app, vertices + kVertexColour), scale));
}

// The two buffers cleared for a race's drawing, and the words after them.
constexpr u32 kDepthBuckets = 0x7ddfd0, kDepthBucketsBytes = 0x12c00;
constexpr u32 kPolygonBuckets = 0x7f0bd0, kPolygonBucketsBytes = 0x6400;
constexpr u32 kBucketsUsed = 0x7f6fd0;  // two words
// Eight bytes of colours, set for a driver drawing with alpha.
constexpr u32 kAlphaColours = 0x560f30;

/* 0x4cb670's work: the result it leaves (the second clear's). */
u32 clearDrawingBuffers(App* app)
{
    wordCall<ea::clearBytes>(app, kDepthBuckets, kDepthBucketsBytes);
    const u32 secondClear = wordCall<ea::clearBytes>(app, kPolygonBuckets, kPolygonBucketsBytes);
    if (byteAt(app, kDriverAbilities) & kAbilityAlpha)
    {
        for (u32 k : {2u, 1u, 0u, 7u, 4u, 3u})
            putByte(app, kAlphaColours + k, 0x7f);
        putByte(app, kAlphaColours + 6, 0);
        putByte(app, kAlphaColours + 5, 0x3f);
    }
    put(app, kBucketsUsed + 4, 0);
    put(app, kBucketsUsed, 0);
    return secondClear;
}

}

/* 0x4cb670's, as C++ (native_render.h). */
u32 buffersCleared(App* app)
{
    return clearDrawingBuffers(app);
}

/* 0x4a4410: the ten bouncing pictures of a 2D screen (not on the Direct3D
 * drivers the strings at 0x53cf28 and 0x53cf34 name): placed at random (0x4a4060) the first time, each moved by
 * its speed (0x7a1ae8, 0x7a1b10) and put back (0x4a40c0) when it leaves
 * 150..640 x 0..450, drawn by 0x4d7d90 with eleven fading copies trailing
 * behind it (the last picture as a shadow, its y from 225), centred by its
 * scaled width. */
namespace
{

// 0x4a4410's work.
void bouncersOf(App* app)
{
    const Memory m{app};
    // 0x4dfd56 on `value`, then fistp
    nfs::u32 truncated = 0;
    auto truncate = [&](double value) {
        const double whole = chopOf(app, value);
        truncated = nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(whole)));
    };
    auto half = [](nfs::u32 value) { return nfs::u32(nfs::s32(value - nfs::u32(nfs::s32(value) >> 31)) >> 1); };
    auto fild = [](nfs::u32 value) { return double(nfs::s32(value)); };

    if (m.byte(0x7a3a58) & 0x40)
        for (nfs::u32 name : { 0x53cf28u, 0x53cf34u })
        {
            if (wordCall<crt::strstr>(app, 0x7a3a74, name))
                return;
        }
    if (m.word(0x55e95c) == 0xffffffff)
        for (nfs::u32 i = 0; i < 10; ++i)
        {
            wordCall<frontend::renderobjects::skySpritePlace>(app, i);
            if (i < 9)
            {
                const u32 randomX = wordCall<frontend::renderobjects::skyRandomBetween>(app, 0x96, 0x280);
                m.word(i * 4 + 0x55e95c, randomX);
                const u32 randomY = wordCall<frontend::renderobjects::skyRandomBetween>(app, 0, 0x1c2);
                m.word(i * 4 + 0x7a1ac0, randomY);
            }
        }
    for (nfs::u32 i = 0; i < 10; ++i)
    {
        const nfs::u32 at = i * 4;
        {
            const nfs::u32 x = m.word(at + 0x55e95c) + m.word(at + 0x7a1ae8);
            const nfs::u32 y = m.word(at + 0x7a1ac0) + m.word(at + 0x7a1b10);
            m.word(at + 0x55e95c, x);
            m.word(at + 0x7a1ac0, y);
            if (nfs::s32(x) > 0x280 || nfs::s32(x) < 0x96 || nfs::s32(y) > 0x1c2 || nfs::s32(y) < 0)
                wordCall<frontend::renderobjects::skySpritePlace>(app, i);
        }
        nfs::u32 x = m.word(at + 0x55e95c);
        nfs::u32 y = m.word(at + 0x7a1ac0);
        for (nfs::u32 copy = 0; copy < 12; ++copy)
        {
            // Fading with the copy's age; the first copy as it is, the shadow's opaque.
            nfs::u32 alpha = i == 9 ? 0xff : 0x96;
            if (copy)
                alpha = half(nfs::u32(nfs::s32((12 - copy) * 160 - (12 - copy) * 10) / 12));
            else
            {
                // Centred by half its scaled width.
                const nfs::u32 w = m.word((m.word(at + 0x7a1b38) << 4) + 0x55e8e0);
                const double width = M::mul(fild(half(w)), m.load(at + 0x7a1b60));
                truncate(M::sub(fild(x), width));
                x = truncated;
            }
            const nfs::u32 colour = (alpha << 24) + 0xffffff;
            const nfs::u32 picture = m.word(0x7a1b94);
            if (nfs::s32(x) < 0x280 && nfs::s32(x) > 0x96 && nfs::s32(y) < 0x1c2 && nfs::s32(y) > 0)
            {
                const nfs::u32 kind = m.word(at + 0x7a1b38) << 4;
                // The five stack words the code pushes (v, the width, the height, the scale's bits, the colour) are
                // the core's arguments.
                wordCall<frontend::menuwidgets::drawBouncer>(app, picture, x, y, 0, m.word(kind + 0x55e8dc), m.word(kind + 0x55e8e0), m.word(kind + 0x55e8e4), m.word(at + 0x7a1b60), colour);
            }
            if (i == 9)
                y -= half(0xe1 - m.word(at + 0x7a1ac0));
            else
            {
                // The next copy back along the speed, the shadow's y kept.
                const double backX = M::mul(fild(m.word(at + 0x7a1ae8) * 10), m.load(at + 0x7a1b60));
                const double backY = M::mul(fild(m.word(at + 0x7a1b10) * 10), m.load(at + 0x7a1b60));
                const nfs::u32 lift = half(0xe1 - m.word(at + 0x7a1ac0));
                const double nextX = M::sub(fild(x), backX);
                const double nextY = M::sub(fild(y), backY);
                truncate(nextY);
                const nfs::u32 newY = truncated;
                truncate(nextX);
                x = truncated;
                y = newY - lift;
            }
        }
    }
}

}

/* 0x491bc0: a headlight's patch on the road, stdcall (view in eax; +4..+0xc
 * where it falls, +0x10 its colour, +0x14 for 0x420bf0, +0x18 its size,
 * +0x1c the car or 0, +0x20 its direction kept): unless the detail
 * [0x6fbc30] is 2, [0x6fd4cc] is clear, 0x420bf0 refuses it or the view is
 * 1 (the mirror's, counted as the main view's, a port), the point snapped to
 * the track (0x420650, 0x4207e0, 0x4dcdd0; only on surface 10), its distance
 * from the view (0x4972f0) shortened by the car's facing, a square of the
 * size held to [size, 30] across the road's normal (0x4e0160, 0x4e0050), its corners raised to the road by
 * 0x4968a0 when the track has heights there; projected (0x4bf4c0) and,
 * unless all off one side or (in front of the near plane) facing the wrong
 * way for [0x554e4c], a quad record (0x4bbde0, 0xa0 bytes, flags 1,
 * texture 0x8b486c) of the colour, darkened by the sun's glare (on every
 * driver, a port).  Returns the record, or 0. */
namespace
{

/* 0x491bc0's work for the view `view`, its eight stack words `words` (the first one lowest); the record, or 0. */
u32 roadLightOf(App* app, u32 view, const u32 (&words)[8])
{
    const Memory m{app};
    /* The frame as the code has it (six pushes, then 0x204 bytes, frameBase 0x76 under them), its eight words above the
     * return address's slot, in the arena: kept there because vertices' objectVerticesOf (native_vertices.cpp, the
     * vertices' own cluster) takes the corners and the projected vertices by arena address, and trackdata's
     * arena-address functions the point and the track position; the vertices are copied whole into the record, the
     * bytes they never get (+0x15 on) as the stack holds them. */
    const arena::Locals frame(app, 24 + 0x204 + 4 + 0x20);
    const nfs::u32 entry = frame.address() + 24 + 0x204;
    const nfs::u32 frameBase = entry - 24 - 0x76;
    for (nfs::u32 k = 0; k < 8; ++k)
        m.word(entry + 4 + 4 * k, words[k]);
    // The arguments, which the code also writes: the point, the colour, the size.
    const nfs::u32 point = entry + 4, colour = entry + 0x10, size = entry + 0x18;
    const nfs::u32 refusal = m.word(entry + 0x14), car = m.word(entry + 0x1c), kept = entry + 0x20;
    const nfs::u32 track = frameBase - 0x10e;  // the track position 0x420650 and the rest work on
    auto integer = [](double value) { return nfs::u32(fp::toInteger<nfs::s32>(nfs::Float(value))); };
    // movsd three times
    auto copy3 = [&](nfs::u32 to, nfs::u32 from) {
        for (nfs::u32 k = 0; k < 0xc; k += 4)
            m.word(to + k, m.word(from + k));
    };

    // The vector (0, 1.0, 0) from nfs3.exe 0x491110, to frameBase + 6.
    m.word(frameBase + 6, 0);
    m.word(frameBase + 6 + 4, 0x3f800000);
    m.word(frameBase + 6 + 8, 0);
    m.word(frameBase + 0x66, 0);
    if (gameSettings(app).effectsLevel == 2 || gameSettings(app).weather == 0)
        return 0;
    const u32 tunnel = wordCall<trackdata::placeInTunnel>(app, point, refusal);
    // port (apply_mirror_detail): the mirror as the main view
    if (tunnel || mirrorAsMain(m.word(view)) == 1)
        return 0;
    {
        // To the track's fixed point and back (0x420650).
        const double half = M::mul(m.load(size), m.loadDouble(0x53bcc8));
        const double toFixed = m.loadDouble(0x53bcd0);
        const nfs::u32 x = integer(M::mul(m.load(point), toFixed));
        m.store(size, half);
        m.word(frameBase + 0x2a, x);
        m.word(frameBase + 0x2e, integer(M::mul(m.load(point + 4), toFixed)));
        m.word(frameBase + 0x32, integer(M::mul(m.load(point + 8), toFixed)));
    }
    wordCall<trackdata::placeAt>(app, frameBase + 0x2a, 1, refusal, track);
    {
        const double fromFixed = m.loadDouble(0x53bcd8);
        const double x = M::mul(fild32(m, frameBase + 0x2a), fromFixed);
        const double y = M::mul(fild32(m, frameBase + 0x2e), fromFixed);
        const double z = M::mul(fromFixed, fild32(m, frameBase + 0x32));
        m.store(point, x);
        m.store(point + 4, y);
        const nfs::u32 found = m.word(frameBase - 0xf6);
        m.store(point + 8, z);
        if (!found)
            return 0;
    }
    const u32 place = wordCall<trackdata::placeSurface>(app, track, 1);
    const u32 rain = wordCall<frontend::simcameras::rainAmount>(app);
    if (m.word(((rain * 9) << 6) + (place & 0x3f) * 9 * 4 + 0x55308c) != 0xa)
        return 0;
    {
        // From the view (+8..+0x10), level.
        const double deltaX = M::sub(m.load(point), m.load(view + 8));
        const double dy = M::sub(m.load(point + 4), m.load(view + 0xc));
        const double dz = M::sub(m.load(point + 8), m.load(view + 0x10));
        m.store(frameBase + 0x1e, deltaX);
        m.store(frameBase + 0x22, dy);
        m.store(frameBase + 0x26, dz);
        m.word(frameBase + 0x22, 0);
    }
    const double length1 = normalisedOf(app, frameBase + 0x1e);
    m.store(frameBase + 0x6e, length1);
    if (!(m.word(frameBase + 0x6e) & 0x7fffffff))
        return 0;
    if (car != 0)
    {
        // Shortened by the car's facing (+0x18), reversed unless kept.
        copy3(frameBase - 6, car + 0x18);
        if (!m.word(kept))
            for (const nfs::u32 top : { frameBase + 1, frameBase - 3, frameBase + 5 })
                m.byte(top, m.byte(top) ^ 0x80);
        const double dot = dotOf(app, frameBase - 6, frameBase + 0x1e);
        m.store(frameBase + 0x6e, M::mul(-dot, m.load(frameBase + 0x6e)));
    }
    frontend::simcameras::host::cross(vertices::vec::floats(app, frameBase + 0x1e), vertices::vec::floats(app, frameBase + 6),
                                vertices::vec::floats(app, frameBase - 0x12));
    wordCall<vertices::scaleVectorsBy>(app, 1, frameBase - 0x12, m.word(size), frameBase - 0x12);
    {
        // The length held to [size, 30].
        const double length = M::mul(m.load(frameBase + 0x6e), m.loadDouble(0x53bce0));
        const double least = m.load(size);
        const double along = !(length >= least) ? least : length > m.loadDouble(0x53bce8) ? 30.0 : length;
        wordCall<vertices::scaleVectorsBy>(app, 1, frameBase + 0x1e, asBits(float(-along)), frameBase + 0x1e);
    }
    nfs::u32 heights;
    {
        // The four corners: point - across, + across, + across + along, - across + along.
        const nfs::u32 across = frameBase - 0x12, along = frameBase + 0x1e;
        const nfs::u32 corners[] = { frameBase - 0x96, frameBase - 0x8a, frameBase - 0x7e, frameBase - 0x72 };
        for (int c = 0; c < 4; ++c)
        {
            const nfs::u32 p = corners[c];
            copy3(p, point);
            for (nfs::u32 k = 0; k < 0xc; k += 4)
            {
                const double side = c == 0 || c == 3 ? M::sub(m.load(p + k), m.load(across + k))
                                                     : M::add(m.load(p + k), m.load(across + k));
                m.store(p + k, side);
            }
            if (c == 3)
                heights = m.word(frameBase - 0xfa);
            if (c >= 2)
                for (nfs::u32 k = 0; k < 0xc; k += 4)
                    m.store(p + k, M::add(m.load(p + k), m.load(along + k)));
        }
    }
    if (heights && m.word(frameBase - 0xa2) == 0)
    {
        // The road's heights at the corners.
        wordCall<trackdata::takeFrame>(app, track, frameBase - 0x66, frameBase - 0x1e);
        const double fromFixed = m.loadDouble(0x53bcd8);
        const nfs::u32 sources[] = { 0x66, 0x62, 0x5e, 0x5a, 0x56, 0x52, 0x4e, 0x4a, 0x46, 0xea, 0xe6, 0xe2 };
        double v[12];
        for (int i = 0; i < 12; ++i)
            v[i] = M::mul(fild32(m, frameBase - sources[i]), fromFixed);
        for (int i = 0; i < 9; ++i)
            m.store(frameBase - 0x42 + 4 * i, v[i]);
        for (int i = 0; i < 3; ++i)
            m.store(frameBase + 0x12 + 4 * i, v[9 + i]);
        for (nfs::u32 k = 0; k < 4; ++k)
        {
            const nfs::u32 at = 12 * k;
            const u32 pushed[6] = { m.word(frameBase + 0x12), m.word(frameBase + 0x16), m.word(frameBase + 0x1a),
                                    m.word(at + frameBase - 0x96), m.word(at + frameBase - 0x92), m.word(at + frameBase - 0x8e) };
            const double ground = groundHeightOf(app, frameBase - 0x42, pushed);
            m.store(at + frameBase - 0x92, M::add(ground, m.load(0x53bcf0)));
        }
    }
    wordCall<vertices::objectVerticesOf>(app, 4, frameBase - 0x96, view + 0x44, view + 0x38, frameBase - 0x18e);
    {
        const nfs::u32 c0 = m.byte(frameBase - 0x17a), c1 = m.byte(frameBase - 0x15a), c2 = m.byte(frameBase - 0x13a);
        const nfs::u32 c3 = m.byte(frameBase - 0x11a);
        if (c0 & c1 & c2 & c3)
            return 0;
        if (!((c0 | c1 | c2 | c3) & 0x10))
        {
            // Facing: (x2 - x1)(y0 - y1) against (y2 - y1)(x0 - x1), twice.
            const nfs::u32 v0 = frameBase - 0x18e, v1 = frameBase - 0x16e, v2 = frameBase - 0x14e, v3 = frameBase - 0x12e;
            auto facing = [&](nfs::u32 a, nfs::u32 b, nfs::u32 c) {
                const double p = M::mul(M::sub(m.load(c), m.load(b)), M::sub(m.load(a + 4), m.load(b + 4)));
                const double q = M::mul(M::sub(m.load(c + 4), m.load(b + 4)), M::sub(m.load(a), m.load(b)));
                return ((q > p ? 1u : 0u) ^ m.word(0x554e4c)) != 0;
            };
            if (!facing(v0, v1, v2) || !facing(v0, v2, v3))
                return 0;
        }
    }
    // port (apply_alpha_intensity): the glare on every driver
    {
        const double glare = double(gameSettings(app).alphaIntensity);
        if (1.0 > glare)
            m.word(colour, darkened(m.word(colour), integer(M::mul(glare, m.loadDouble(0x53bcd0)))));
    }
    for (const nfs::u32 at : { 0x11eu, 0x13eu, 0x15eu, 0x17eu })
        m.word(frameBase - at, m.word(colour));
    u32 taken = 0;
    const u32 got = frontend::rendercars::host::arenaTake(app, &taken, 0xa0);
    m.word(frameBase + 0x66, taken);
    if (!got)
        return 0;
    const nfs::u32 record = taken;
    app->getMemory<nfs::u16>(record + 4) = 0;
    m.word(record, 0);
    app->getMemory<nfs::u16>(record + 6) = 1;
    m.word(record + 0x18, 0x8b486c);
    m.word(record + 8, record + 0x20);
    m.word(record + 0xc, record + 0x40);
    m.word(record + 0x10, record + 0x60);
    m.word(record + 0x14, record + 0x80);
    m.word(record + 0x1c, m.word(frameBase + 0x6e));
    for (nfs::u32 k = 0; k < 0x80; k += 4)
        m.word(record + 0x20 + k, m.word(frameBase - 0x18e + k));
    return record;
}

}

// step 3, second part: the views, the effects, the HUD and the textures with their work in C++
// locals.
namespace
{

/* fcom a with b as the jump after its sahf reads it: CF a below b, ZF equal, both when unordered.
 * fcomAbove ja's (neither), fcomBelow jb's (CF), fcomBelowOrEqual jbe's (CF or ZF). */
inline bool fcomAbove(double a, double b) { return a > b; }
inline bool fcomBelow(double a, double b) { return !(a >= b); }
inline bool fcomBelowOrEqual(double a, double b) { return !(a > b); }

// A float's bits as fld dword reads them.
inline double loaded(u32 bits) { return double(asFloat(bits)); }

/* A screen vertex's clip code from the bits of its 1/z (+0xc), y (+4) and x (+0) against the
 * view's limits, as screenCode makes it: 0x10 behind, else 8 or 4 above or below, 1 or 2 left or
 * right. */
u8 screenCodeOf(App* app, u32 v)
{
    const i32 inverse = i32(at(app, v + 0xc));
    if (inverse < 0 || inverse >= i32(at(app, 0x7d34f8)))
        return 0x10;
    u8 code = 0;
    const i32 y = i32(at(app, v + 4)), x = i32(at(app, v));
    if (y < 0 || y < i32(at(app, 0x7d3504)))
        code |= 8;
    else if (y > i32(at(app, 0x7d3500)))
        code |= 4;
    if (x < 0 || x < i32(at(app, 0x7d34fc)))
        code |= 1;
    else if (x > i32(at(app, 0x7d350c)))
        code |= 2;
    return code;
}

// 0x4eb230: ea::randomFractionOf, a fraction on st(0) taken off.
double randomFraction(App* app)
{
    const nfs::Float fraction = ea::randomFractionOf(app);
    return double(fraction);
}

/* The effects' particles: their positions (12 bytes each, 9600 bytes a group), their states (+8
 * dead, +9 a streak's last place kept) and the screen points 0x4bf4c0 makes of them (0x20 bytes
 * each). */
constexpr u32 kParticlePositions = 0x8c56e8, kParticleStates = 0x8c0be8, kParticlePoints = 0x8ba4c0;
constexpr u32 kParticleGroupBytes = 9600;

/* A particle at `position` put back at `view`: its height the view's (+0xc) plus [0x8ca264], x
 * and z the view's (+8, +0x10) scattered by 0x4eb230's fraction times [0x8ca25c] and [scale],
 * less [0x8ca25c]. */
void respawnParticle(App* app, u32 view, u32 position, u32 scale)
{
    const Memory m{app};
    m.store(position + 4, M::add(m.load(view + 0xc), m.load(0x8ca264)));
    for (const u32 field : {8u, 0x10u})
    {
        const double fraction = randomFraction(app);
        const double spread = m.load(0x8ca25c);
        const double scattered = M::sub(M::mul(M::mul(fraction, spread), m.load(scale)), spread);
        m.store(position + (field == 8 ? 0 : 8), M::add(scattered, m.load(view + field)));
    }
}

// `count` words from `from` to `to`, forwards, as rep movsd copies them.
void copyWords(App* app, u32 to, u32 from, u32 count)
{
    for (u32 k = 0; k < count; ++k)
        put(app, to + 4 * k, at(app, from + 4 * k));
}

/* kChop on `value`: crt::chop, which leaves all else as it was. */
nfs::Float chopped(App* app, nfs::Float value)
{
    return nfs::Float(crt::chop(app, double(value)));
}

/* 0x4d1390, `scale` pushed: port_text's textScaleSet, which leaves all else (the result too) as it was;
 * the scale before it, which the code drops (fstp st(0)). */
void setTextScale(App* app, u32 scale)
{
    port::text::textScaleSet(app, scale);
}

// fcom a with b as je reads it after sahf: ZF, equal or unordered.
inline bool fcomEqual(double a, double b) { return !(a < b || a > b); }

// fstp dword then fld dword: a value rounded to a float, as a frame's float leaves it.
inline double single(double value) { return double(float(value)); }

// fild of an integer then fstp dword: its bits as a float.
inline u32 floatOf(u32 integer) { return asBits(float(double(i32(integer)))); }

// The effects' grey: [0x8ca238] in each channel.
u32 effectGrey(App* app)
{
    const u32 grey = at(app, 0x8ca238);
    return grey | (grey << 8) | (grey << 16) | (grey << 24);
}

/* `colour` darkened by the sun's glare below 1 (Alpha Intensity, on every driver: a port,
 * apply_alpha_intensity), the glare times the double at `factor` as fistp rounds it. */
u32 glareDarkened(App* app, u32 colour, u32 factor)
{
    const Memory m{app};
    const double glare = double(gameSettings(app).alphaIntensity);
    if (!fcomAbove(1.0, glare))
        return colour;
    return darkened(colour, u32(fp::toInteger<nfs::s32>(nfs::Float(M::mul(glare, m.loadDouble(factor))))));
}

}

/* 0x41df10: the next view record (0x54 bytes from 0x5dd0e0, [0x5dd0dc]
 * of them so far) for view kind eax, its screen edx and its owner ebx: the
 * cull distances and fog by the kind -- the main view, a split screen (its
 * cull at 500 as a single view's, a port), the mirror -- each also times
 * [0x536d6c] as floats; the count moved on (the record's number, left in
 * eax, no caller reads). */
namespace
{

void viewRecordOf(App* app, u32 kind, u32 screen, u32 owner)
{
    const Memory m{app};
    const u32 record = 0x5dd0e0 + m.word(0x5dd0dc) * 0x54;
    m.word(record + 0x14, 0xffffffff);
    m.word(record + 0x18, 0xffffffff);
    m.word(record + 0x48, 0);
    m.word(record + 8, 1);
    m.word(record + 4, 0);
    m.word(record, screen);
    m.word(record + 0x1c, owner);
    auto plain = [&](u32 near, u32 far, u32 fogNear, u32 fogFar, u32 cull, u32 detail) {
        m.word(record + 0x24, near);
        m.word(record + 0x28, far);
        m.word(record + 0x38, fogNear);
        m.word(record + 0x3c, fogFar);
        m.word(record + 0x48, cull);
        m.word(record + 0x4c, detail);
    };
    // port: at Full the views cull past 500 (nfs3hp_main.cpp's kFullFarDistance)
    const u32 cullDistance = fullFarDistance(app, 0x1f40000);
    switch (kind)
    {
    case 0:
        plain(cullDistance, cullDistance, 0x6e0000, 0x960000, 0x7d0, 0x2a);
        break;
    case 1:
    case 2:
        // port (apply_split_screen_cull): culls as a single view does
        plain(cullDistance, 0x1b80000, 0x3c0000, 0x5c0000, 0x2bc, 0x18);
        break;
    case 3:
        plain(0x960000, 0x640000, 0x280000, 0x500000, 0xfa, 6);
        break;
    default:
        break;
    }
    if (kind <= 3)
    {
        m.word(record + 0x20, 0xfffb0000);
        const bool split = kind == 1 || kind == 2;
        m.word(m.word(record + 0x1c) + 0x1c, split ? 0x380 : 0);
        m.word(m.word(record + 0x1c) + 0x20, split ? 1 : 0);
    }
    const double scale = m.loadDouble(0x536d6c);
    auto scaled = [&](u32 field) { return M::mul(fild32(m, record + field), scale); };
    const double a = scaled(0x20), b = scaled(0x24), d = scaled(0x28), e = scaled(0x3c);
    const double f = M::mul(scale, fild32(m, record + 0x38));
    m.store(record + 0x30, b);
    m.store(record + 0x34, d);
    m.store(record + 0x44, e);
    m.store(record + 0x40, f);
    m.store(record + 0x2c, a);
    m.word(0x5dd0dc, m.word(0x5dd0dc) + 1);
}

}

/* 0x41d960: the views for a race: 0x41de40, the track's setup
 * (0x41d8a0, 0x40f280, stopping at [0x55e88c]), 0x41dae0, 0x41deb0,
 * the view records (0x41df10: the main view and the mirror, or the two
 * halves of a split screen with [0x6fd3b0] 1), then 0x41d310 ..
 * 0x41d900. */
namespace
{

// 0x41d960's work.
void raceViewsOf(App* app)
{
    const Memory m{app};
    // push ebx, edx, esi, frameBase; mov frameBase, esp
    m.word(0x5dd834, 0x1234);
    wordCall<track::stillObjects>(app);
    if (m.word(0x55e88c) == 0)
    {
        // 0x41d8a0 pushes the setup's name, for its sprintf
        const u32 setupPath = wordCall<load::trackFile>(app, 0x536d10);
        wordCall<load::loadCameras>(app, setupPath);
        if (m.word(0x55e88c) == 0)
        {
            wordCall<track::startObjectPool>(app);
            wordCall<track::startViewsOver>(app);
            const bool split = gameSettings(app).playMode == 1;
            wordCall<render::viewRecordMade>(app, split ? 1u : 0u, 0x10, 0x5dd090);
            wordCall<render::viewRecordMade>(app, split ? 2u : 3u, split ? 0x20u : 0x10u, 0x5dd0b4);
            wordCall<track::chooseView>(app, 0);
            wordCall<render::viewDistancesSet>(app);
            wordCall<track::startArena>(app);
            const u32 collisionPath = wordCall<load::trackFile>(app, 0x536d14);
            wordCall<track::loadCollisionFile>(app, collisionPath);
            wordCall<track::takeTrackTextures>(app);
            wordCall<track::loadTrackGeometry>(app);
            wordCall<frontend::rendersky::fogReset>(app);
            wordCall<track::unlimitedModels>(app);
        }
    }
}

}

/* 0x4de070: a view's smoke (view in eax, its group at +4; edx particles;
 * the result's two words -- first and last record -- to esi, which is
 * returned): the group's positions (0x8c56e8 + group * 9600, 12 bytes each)
 * projected by 0x4bf4c0 to 0x8ba4c0; each live one (byte 8 of its state at
 * 0x8c0be8.. clear) behind the camera or past [0x8ca24c] is put back at the
 * view (0x4eb230 scattering it), one too near ([0x5497fc]) when
 * 0x4dd930 says so; the rest become quads (0xa0 bytes each, flags 1,
 * texture 0x8ca200) of the grey [0x8ca238] darkened by the sun's glare (on
 * every driver, a port), their size [0x8ca230] less depth times [0x8ca250]
 * times [0x549804], at most 1, closed by 0x4bbde0 (or 0x4bbe70 for
 * none). */
namespace
{

/* 0x4de070's work for the view `view`, `count` particles, the two words to `list`. */
void smokeOf(App* app, u32 view, u32 count, u32* list)
{
    const Memory m{app};
    // The records' slot (rendercars's arenaHere and arenaTake write it) and an empty list (emptyList).
    u32 records = 0;
    u32 none[2] = {};
    const u32 group = m.word(view + 4);
    const u32 colour = glareDarkened(app, effectGrey(app), 0x5497e4);
    u32 first = 0, last = 0;
    const u32 here = frontend::rendercars::host::arenaHere(app, &records);
    u32 quads = 0;
    if (here)
    {
        u32 record = records;
        wordCall<vertices::objectVerticesOf>(app, count, kParticlePositions + group * kParticleGroupBytes, view + 0x44, view + 0x38, kParticlePoints);
        for (u32 i = 0; i32(i) < i32(count); ++i)
        {
            const u32 particle = group * kParticleGroupBytes + i * 12;
            const u32 position = kParticlePositions + particle;
            if (m.byte(kParticleStates + particle + 8))
                continue;
            const u32 v = kParticlePoints + (i << 5);
            if (fcomAbove(m.load(v + 8), m.loadDouble(0x5497ec)) && fcomAbove(0.0, m.load(v + 8)))
            {
                respawnParticle(app, view, position, 0x5497f4);
                continue;
            }
            if (!fcomBelow(0.0, m.load(v + 8)) || fcomBelow(fild32(m, 0x8ca24c), m.load(v + 8)) || m.byte(v + 0x14))
                continue;
            if (fcomBelow(m.load(v + 8), m.loadDouble(0x5497fc)))
            {
                const u32 emitted = wordCall<frontend::rendereffects::smokeEmit>(app, view, m.word(position), m.word(position + 4), m.word(position + 8));
                if (emitted)
                {
                    respawnParticle(app, view, position, 0x5497f4);
                    continue;
                }
            }
            // The quad, its size less the depth times [0x8ca250], as a float
            const double base = m.load(0x8ca230);
            const double size =
                double(float(M::mul(M::sub(base, M::mul(M::mul(m.load(v + 8), base), m.load(0x8ca250))),
                                    m.loadDouble(0x549804))));
            const double w = fcomBelowOrEqual(1.0, size) ? size : 1.0;
            app->getMemory<nfs::u16>(record + 4) = 0;
            m.word(record + 0x18, 0x8ca200);
            app->getMemory<nfs::u16>(record + 6) = 1;
            m.word(record + 8, record + 0x20);
            m.word(record + 0xc, record + 0x40);
            m.word(record + 0x10, record + 0x60);
            m.word(record + 0x14, record + 0x80);
            m.word(record, record + 0xa0);
            for (int c = 0; c < 4; ++c)
            {
                const u32 q = record + 0x20 * (c + 1);
                if (c == 0)
                {
                    m.word(q, m.word(v));
                    m.word(q + 4, m.word(v + 4));
                    m.word(q + 8, m.word(v + 8));
                }
                else
                {
                    m.store(q, c == 3 ? m.load(v) : M::add(m.load(v), w));
                    m.store(q + 4, c == 1 ? m.load(v + 4) : M::add(m.load(v + 4), w));
                    m.store(q + 8, m.load(v + 8));
                }
                m.store(q + 0xc, m.load(v + 0xc));
                m.word(q + 0x10, colour);
                m.byte(q + 0x14, screenCodeOf(app, q));
            }
            record += 0xa0;
            ++quads;
        }
        if (quads)
        {
            last = record - 0xa0;
            frontend::rendercars::host::arenaTake(app, &records, quads * 5 << 5);
            first = records;
            m.word(last, 0);
        }
    }
    if (!quads)
    {
        frontend::rendercars::host::emptyList(none);
        first = none[0];
        last = none[1];
    }
    list[0] = first;
    list[1] = last;
}

}

/* 0x4de700: a view's spray streaks (view in eax, its group at +4; edx
 * particles; ebx where the count of live ones goes; the result's two words
 * to esi, which is returned): as 0x4de070, but each particle drawn as a
 * streak from where it was on the screen last time (its state's +0, +4,
 * kept with byte 9) to where it is now, half way between scaled by
 * [0x54982c]; quads of 0x80 bytes (flags 1 at +4 and +6), a respawned
 * particle also handed to 0x414f90, [0x54981c] the scatter and the
 * streak's width. */
namespace
{

/* 0x4de700's work for the view `view`, `count` particles, the live ones counted to `liveCount`, the two words to
 * `list`. */
void streaksOf(App* app, u32 view, u32 count, u32* liveCount, u32* list)
{
    const Memory m{app};
    // The records' slot (rendercars's arenaHere and arenaTake write it) and an empty list (emptyList).
    u32 records = 0;
    u32 none[2] = {};
    const u32 group = m.word(view + 4);
    u32 colour = effectGrey(app);
    u32 first = 0, last = 0, quads = 0;
    *liveCount = 0;
    /* port: in a frame between ticks (port::frames) the last place kept is not half way to the new one: it keeps
     * 1 / (1 + d) of itself, d the ticks since this view's streaks were last drawn.  A steady motion's streak is then
     * one tick long at any frame rate; a d of 1 is the game's half. */
    const bool between = port::frames::drawing();
    double keeps = 0.5;
    if (between)
    {
        static double s_drawnAt[2] = {};
        double& drawnAt = s_drawnAt[group & 1];
        const double now = port::frames::stepsDrawn();
        keeps = 1.0 / (1.0 + std::max(0.0, now - drawnAt));
        drawnAt = now;
    }
    const u32 here = frontend::rendercars::host::arenaHere(app, &records);
    if (here)
    {
        u32 record = records;
        colour = glareDarkened(app, colour, 0x54980c);
        wordCall<vertices::objectVerticesOf>(app, count, kParticlePositions + group * kParticleGroupBytes, view + 0x44, view + 0x38, kParticlePoints);
        u32 live = 0;
        for (u32 i = 0; i32(i) < i32(count); ++i)
        {
            const u32 particle = group * kParticleGroupBytes + i * 12;
            const u32 position = kParticlePositions + particle, state = kParticleStates + particle;
            if (m.byte(state + 8))
                continue;
            ++live;
            const u32 v = kParticlePoints + (i << 5);
            // put back, or out of sight: no last place
            auto lost = [&]() { m.byte(state + 9, 0); };
            if (fcomAbove(m.load(v + 8), m.loadDouble(0x549814)) && fcomAbove(0.0, m.load(v + 8)))
            {
                respawnParticle(app, view, position, 0x54981c);
                lost();
                continue;
            }
            if (!fcomBelow(0.0, m.load(v + 8)) || fcomBelow(fild32(m, 0x8ca24c), m.load(v + 8)) || m.byte(v + 0x14))
            {
                lost();
                continue;
            }
            if (fcomBelow(m.load(v + 8), m.loadDouble(0x549824)))
            {
                const u32 emitted = wordCall<frontend::rendereffects::smokeEmit>(app, view, m.word(position), m.word(position + 4), m.word(position + 8));
                if (emitted)
                {
                    // (the code has the position's y in a register here, which 0x414f90's core does not take)
                    wordCall<port::crowdEffectOf>(app, group, 0xffffffff);
                    respawnParticle(app, view, position, 0x54981c);
                    lost();
                    continue;
                }
            }
            // The streak from the last place (state +0, +4) to this one, half way scaled by [0x54982c].
            const u32 x = m.word(v), y = m.word(v + 4);
            const double k = m.loadDouble(0x54982c);
            u32 fromX = x, fromY = y;
            if (between && m.byte(state + 9))
            {
                fromX = asBits(float(m.load(state) * keeps + loaded(x) * (1.0 - keeps)));
                fromY = asBits(float(m.load(state + 4) * keeps + loaded(y) * (1.0 - keeps)));
                m.word(state, fromX);
                m.word(state + 4, fromY);
            }
            else
            {
                if (m.byte(state + 9))
                {
                    fromY = asBits(float(M::mul(M::add(loaded(y), m.load(state + 4)), k)));
                    fromX = asBits(float(M::mul(k, M::add(loaded(x), m.load(state)))));
                }
                else
                {
                    m.word(state, x);
                    m.word(state + 4, y);
                }
                const double toX = M::mul(M::add(loaded(x), m.load(state)), k);
                const double toY = M::mul(k, M::add(loaded(y), m.load(state + 4)));
                m.byte(state + 9, 1);
                m.store(state, toX);
                m.store(state + 4, toY);
            }
            app->getMemory<nfs::u16>(record + 4) = 1;
            m.word(record + 0x18, 0x8ca200);
            app->getMemory<nfs::u16>(record + 6) = 1;
            m.word(record + 8, record + 0x20);
            m.word(record + 0xc, record + 0x40);
            m.word(record + 0x10, record + 0x60);
            m.word(record, record + 0x80);
            // The two ends, then the second again shifted along x by [0x54981c].
            const u32 ends[][2] = {{fromX, fromY}, {x, y}};
            for (int c = 0; c < 2; ++c)
            {
                const u32 q = record + 0x20 * (c + 1);
                m.word(q, ends[c][0]);
                m.word(q + 4, ends[c][1]);
                m.word(q + 8, m.word(v + 8));
                m.store(q + 0xc, m.load(v + 0xc));
                m.word(q + 0x10, colour);
                m.byte(q + 0x14, screenCodeOf(app, q));
            }
            for (u32 k8 = 0; k8 < 0x20; k8 += 4)
                m.word(record + 0x60 + k8, m.word(record + 0x40 + k8));
            m.store(record + 0x60, M::add(m.load(record + 0x60), m.load(0x54981c)));
            m.byte(record + 0x74, screenCodeOf(app, record + 0x60));
            ++quads;
            record += 0x80;
        }
        *liveCount = live;
        if (quads)
        {
            last = record - 0x80;
            frontend::rendercars::host::arenaTake(app, &records, quads << 7);
            first = records;
            m.word(last, 0);
        }
    }
    if (!quads)
    {
        frontend::rendercars::host::emptyList(none);
        first = none[0];
        last = none[1];
    }
    list[0] = first;
    list[1] = last;
}

}

/* 0x41d620: the views' distances for View Distance ([0x6fbc28], 0 Full):
 * the far, fog-near and fog-far distances of the main view (or both split
 * halves) times the multiplier for the setting from 0x41a8b0 (reduced,
 * [0x6fd4c8]) or 0x41a8bc, in 16.16; at Full the fog to the far distance.
 * Ports: at Full the far distance stays whole and a split view's reaches
 * 500, and the mirror takes the main view's distances.  Then every view's
 * distances as floats times [0x536ce4]. */
namespace
{

// 0x41d620's work; its result, as below.
u32 viewDistancesOf(App* app)
{
    const Memory m{app};
    /* The code's frame (six pushes, then 0x18 bytes) as twelve words: a setting past the multipliers' three reads
     * on past them, what the frame holds there (zeros; past the frame, none). */
    u32 frame[12] = {};
    const i32 setting = i32(gameSettings(app).viewDistance - 1);
    const u32 row = (setting < 0 ? 0u : u32(setting)) * 4;
    // port (apply_view_distance): Full leaves the far distance whole
    const u32 reduced = viewDistanceReduced(app, gameSettings(app).night);
    // the multipliers copied to the frame, read there by the setting (a large one reads past them)
    const u32 table = reduced ? 0 : 3;
    // The multipliers (nfs3.exe 0x41a8b0 reduced, 0x41a8bc), 16.16.
    constexpr u32 kReducedMultipliers[3] = { 0xc000, 0x68f5, 0x4ccc };
    constexpr u32 kFullMultipliers[3] = { 0x10000, 0x8ccc, 0x6666 };
    for (u32 k = 0; k < 3; ++k)
        frame[table + k] = (reduced ? kReducedMultipliers : kFullMultipliers)[k];
    // 16.16 times 16.16, rounded at bit 15 (imul, shl, shr, adc)
    auto scale = [&](u32 distance) {
        const std::uint64_t product = std::uint64_t(nfs::s64(nfs::s32(distance)) * nfs::s32(table + row / 4 < 12 ? frame[table + row / 4] : 0));
        const u32 low = u32(product), high = u32(product >> 32) << 16;
        return (low >> 16) + high + ((low >> 15) & 1);
    };
    // the result as the code leaves it, which a caller reads: the fog's far distance, at Full the far
    // distance, then the last view's record number times 21
    u32 left;
    if (gameSettings(app).playMode == 1)
    {
        // port (apply_view_distance): Full reaches 500 in split screen too
        const u32 far = scale(reduced ? 0x1b80000 : splitFarDistance(app, 0x1b80000));
        m.word(0x5dd15c, far);
        m.word(0x5dd108, far);
        const u32 fogNear = scale(0x3c0000);
        m.word(0x5dd16c, fogNear);
        m.word(0x5dd118, fogNear);
        left = scale(0x5c0000);
        m.word(0x5dd170, left);
    }
    else
    {
        // port: Full reaches past 500 (nfs3hp_main.cpp's kFullFarDistance)
        m.word(0x5dd108, scale(reduced ? 0x1f40000 : fullFarDistance(app, 0x1f40000)));
        m.word(0x5dd118, scale(0x6e0000));
        left = scale(0x960000);
    }
    m.word(0x5dd11c, left);
    if (gameSettings(app).viewDistance == 0)
    {
        left = m.word(0x5dd108);
        m.word(0x5dd11c, left);
        m.word(0x5dd118, left);
        if (gameSettings(app).playMode == 1)
        {
            left = m.word(0x5dd15c);
            m.word(0x5dd170, left);
            m.word(0x5dd16c, left);
        }
    }
    // port (apply_mirror_detail): the mirror at the main view's distances
    mirrorFollowsMain(app);
    const double factor = m.loadDouble(0x536ce4);
    for (u32 view = 0; i32(view) < i32(m.word(0x5dd0dc)); ++view)
    {
        left = view * 21;
        const u32 record = 0x5dd0e0 + left * 4;
        const double a = M::mul(fild32(m, record + 0x20), factor);
        const double b = M::mul(fild32(m, record + 0x24), factor);
        const double d = M::mul(fild32(m, record + 0x28), factor);
        const double e = M::mul(fild32(m, record + 0x3c), factor);
        const double f = M::mul(factor, fild32(m, record + 0x38));
        m.store(record + 0x2c, a);
        m.store(record + 0x30, b);
        m.store(record + 0x34, d);
        m.store(record + 0x44, e);
        m.store(record + 0x40, f);
    }
    return left;
}

}

namespace
{

// port (apply_transform_buffer): four times the original's transform buffer.
constexpr u32 kTransformBufferBytes = 4u * 799744u;
constexpr u32 kTransformBuffer = 0x53ec28;

/* 0x4b56e0's work: the transform buffer's size to `size` and the buffer allocated (kAllocate).  The allocator's
 * result. */
u32 allocateTransformBuffer(App* app, u32 size)
{
    put(app, size, kTransformBufferBytes);
    return wordCall<ea::reserved>(app, kTransformBuffer, kTransformBufferBytes, 0);
}

}

/* 0x4bef50: a screen mode (eax, at least 1) from the driver's list
 * (THRASH_about's +0x3c count, +0x40 the 40-byte entries): the same as now
 * only refreshes 0x7cdae0 and 0x4bebb0's rectangle; another within the
 * list is set by THRASH_setvideomode (16 bits at most, triple buffered when
 * the entry allows) between clears and flips, then the same refresh, the
 * window and [0x7a3a68] by the buffering. */
namespace
{

// 0x4bef50's work for the mode `mode`.
void screenModeOf(App* app, u32 mode)
{
    const Memory m{app};
    // 0x4bebb0 with the mode's size, its rectangle copied to 0x7cdac0
    auto refresh = [&]() {
        wordCall<frontend::simcameras::setClipRect>(app, 0, 0, m.word(0x7cdae0), m.word(0x7cdae4));
        copyWords(app, 0x7cdac0, 0x7cda60, 8);
    };
    // window 2, the 2D state, clear and flip twice
    auto clearTwice = [&]() {
        port::driver::window(app, 2);
        wordCall<graphics::stateAnswer>(app, 3, 0xff000000);
        port::driver::clearWindow(app);
        port::driver::pageFlip(app);
        port::driver::clearWindow(app);
        port::driver::pageFlip(app);
    };

    /* port (Screen Size, Render Scale): a shape's size worked out again for
     * the screen and the scale as a race opens the mode, so a foldable opened
     * or shut since, or a scale chosen since, gets its size; a size that changed
     * opens the mode afresh rather than only refreshing it. */
    if (screenShapeRefresh(app, mode) && m.word(0x55fec0) == mode)
        m.word(0x55fec0, 0);
    const u32 about = port::driver::about(app);
    const u32 wanted = i32(mode) < 1 ? 1 : mode;
    if (wanted == m.word(0x55fec0))
    {
        copyWords(app, 0x7cdae0, wanted * 40 + m.word(about + 0x40), 10);
        refresh();
        return;
    }
    if (i32(wanted) > i32(m.word(about + 0x3c)))
        return;
    // 16 bits at most; triple buffered when the entry allows that depth
    const u32 allowed = m.word(m.word(about + 0x40) + wanted * 40 + 0x14);
    const u32 depth = i32(allowed) <= 2 ? allowed : 2;
    const u32 triple = i32(depth) > i32(m.word(m.word(about + 0x40) + wanted * 40 + 0x18)) ? 0 : 1;
    port::driver::flushWindow(app);
    port::driver::pageFlip(app);
    clearTwice();
    const u32 videoModeSet = port::driver::setVideoMode(app, wanted, depth, triple);
    if (videoModeSet)
    {
        const u32 from = m.word(about + 0x40) + wanted * 40;
        m.word(0x55fec0, wanted);
        copyWords(app, 0x7cdae0, from, 10);
        m.word(0x7a3a68, triple);
        wordCall<graphics::stateAnswer>(app, 4, triple);
        refresh();
    }
    clearTwice();
}

}

/* The listing memory the shapes need (Screen Size): 64 MB lists modes up to
 * 16 million pixels, more than any phone's or tablet's screen. */
constexpr nfs::u32 kListingMemory = 0x4000000;

/* 0x4b59c0: the driver eax (0..10) started (edx the window's message
 * when it cannot be): its library (0x55fd68) loaded by 0x4f87e0,
 * 0x4f8830, 0x4f8930 (0x4f2a7d without [0x564364]), the renderer's
 * states set as each driver wants, [0x55fed0], [0x7a3a60], [0x7a3a64],
 * [0x7a3a68], [0x7a3a6c], [0x7a3a70]; the 2D one only on a screen of 8 bits
 * or more, those not built in with a message and 0x4f2a7d. */
namespace
{

/* 0x4b59c0's work for the driver `driver`, `message` the window's message. */
void startDriverOf(App* app, u32 driver, u32 message)
{
    const Memory m{app};
    /* The code's frame (five pushes, then 0x1c bytes) as twelve words: the messages' table and the driver after
     * it, which the message indexes (one past the table reads the driver, further zeros). */
    u32 frame[12] = {};
    auto setState = [&](u32 a, u32 b) { port::driver::setState(app, a, b); };
    // 0x4f2a7d, the game's exit, reads no register (its code runs on into data).
    auto quit = [&]() { wordCall<frontend::ealibrary::exitGameNow>(app); };
    // The driver's library: load, link, start, and quit if that failed.
    auto load = [&](u32 library) {
        wordCall<frontend::appfiles::thrashOpenByName>(app, library);
        wordCall<graphics::screenFunctionsSet>(app);
        wordCall<frontend::appfiles::graphicsStart>(app);
        if (m.word(0x564364) == 0)
            quit();
    };

    frame[6] = driver;  // the frame's word after the messages' table
    m.word(0x7a3a6c, 0);
    m.word(0x7a3a70, 0);
    if (driver > 0xa)
    {
        wordCall<frontend::appwindow::fatalMessage>(app, message);
        quit();
        return;
    }
    const u32 library = m.word(driver * 4 + 0x55fd68);
    switch (driver)
    {
    case 0:
        load(library);
        m.word(0x7a3a70, 1);
        break;
    case 3:
    case 4:
    {
        wordCall<crt::setenv>(app, 0x53fd38, 0x53fd34, 1);
        load(m.word(driver * 4 + 0x55fd68));
        for (const u32 name : {0x53fd48u, 0x53fd54u, 0x53fd60u, 0x53fd6cu, 0x53fd78u, 0x53fd88u, 0x53fd98u, 0x53fda8u})
            wordCall<crt::setenv>(app, name, 0x53ec28, 1);
        setState(0xa, 2);
        port::driver::clearWindow(app);
        port::driver::setState(app, 4, 1);
        m.word(0x7a3a68, 1);
        m.word(0x7a3a60, 1);
        port::driver::setState(app, 2, 0);
        m.word(0x55fed0, 0x800000);
        m.word(0x7a3a70, 1);
        m.word(0x7a3a64, 4);
        break;
    }
    case 5:
        m.word(0x7a3a6c, 1);
        load(library);
        setState(0xa, 2);
        port::driver::clearWindow(app);
        setState(4, 1);
        m.word(0x7a3a68, 1);
        m.word(0x7a3a60, 1);
        port::driver::setState(app, 6, 1);
        port::driver::setState(app, 2, 0);
        m.word(0x7a3a64, 0);
        m.word(0x55fed0, 0x200000);
        break;
    case 6:
    {
        /* The desktop's bits a pixel, asked of its window's device: the port has no desktop to ask,
         * and what it has always answered (-1) is under 8. */
        constexpr i32 kDesktopBits = -1;
        if (kDesktopBits < 8)
        {
            // the messages' table copied to the frame, read there by the message
            // nfs3.exe 0x4b55b0: the messages' texts (arena addresses of data).
            constexpr u32 kMessages[6] = { 0x53ef7c, 0x53efbc, 0x53f008, 0x53ef7c, 0x53ef7c, 0x53ef7c };
            std::copy(kMessages, kMessages + 6, frame);
            os::messageBox(arena::text(app, message < 12 ? frame[message] : 0), arena::text(app, 0x53ec28),
                           os::Box::plain);
            quit();
        }
        load(m.word(frame[6] * 4 + 0x55fd68));
        port::driver::selectDisplay(app, m.word(0x55fdbc));
        const u32 videoModeSet = port::driver::setVideoMode(app, 1, 2, 1);
        wordCall<frontend::rendercars::readDriverFeatures>(app, videoModeSet);
        setState(0xa, 2);
        setState(0x68, 0);
        port::driver::clearWindow(app);
        setState(4, 1);
        m.word(0x7a3a68, 1);
        m.word(0x7a3a60, 1);
        port::driver::setState(app, 6, 1);
        port::driver::setState(app, 2, 0);
        m.word(0x7a3a64, 0);
        m.word(0x55fed0, 0x200000);
        break;
    }
    case 7:
    case 8:
        load(library);
        setState(0xa, 2);
        port::driver::clearWindow(app);
        setState(4, 2);
        m.word(0x7a3a68, 2);
        m.word(0x7a3a60, 2);
        port::driver::setState(app, 2, 0);
        setState(0xce, 1);
        setState(6, 1);
        port::driver::setState(app, 0xc9, 2);
        m.word(0x7a3a64, 0);
        m.word(0x55fed0, 0x200000);
        m.word(0x7a3a70, 1);
        break;
    default:
        os::messageBox(arena::text(app, 0x53fdb4), arena::text(app, 0x53ec28), os::Box::plain);
        quit();
        m.word(0x7a3a70, 1);
        break;
    }
    /* port (Screen Size): the memory 0x4bed90 lists a mode by -- twice
     * its frame, 16-bit, within half of this -- big enough for a race at the
     * screen's own size; nothing else reads it. */
    if (m.word(0x55fed0) < kListingMemory)
        m.word(0x55fed0, kListingMemory);
}

}

/* 0x47f650: the frame around a HUD element, eight textured quads at eax
 * (0x80 bytes each, four 0x20-byte corners: x, y at +0, +4, s, t at +0x18,
 * +0x1c) -- the corners and the edges of a 9-slice, the middle left out --
 * from the element's inside, x ebx to [esp+4], y edx to ecx, and a border
 * of hudBorder outside it.  ret 4. */
namespace
{

// 0x47f650's work: the eight quads to `quads` around the box; its result, the last corner's y.
u32 hudFrameOf(App* app, u32 quads, u32 left, u32 top, u32 right, u32 bottom)
{
    const Memory m{app};
    const nfs::u32 border = hudBorder(app, 0x53b4f8, 0x53b4fc);
    const nfs::u32 x[4] = { left - border, left, right, right + border };
    const nfs::u32 y[4] = { top - border, top, bottom, bottom + border };
    struct Quad
    {
        unsigned x0, x1, y0, y1;  // indices into x and y
        nfs::u32 s0, s1, t0, t1;
    };
    static const Quad frame[8] = {
        { 0, 1, 0, 1, 0x3f298000, 0x3f2c8000, 0x3f3a8000, 0x3f3d8000 },  // top left
        { 1, 2, 0, 1, 0x3f318000, 0x3f328000, 0x3f3e8000, 0x3f418000 },  // top
        { 2, 3, 0, 1, 0x3f2d8000, 0x3f308000, 0x3f3a8000, 0x3f3d8000 },  // top right
        { 2, 3, 1, 2, 0x3f318000, 0x3f348000, 0x3f3a8000, 0x3f3b8000 },  // right
        { 2, 3, 2, 3, 0x3f2d8000, 0x3f308000, 0x3f3e8000, 0x3f418000 },  // bottom right
        { 1, 2, 2, 3, 0x3f318000, 0x3f328000, 0x3f3e8000, 0x3f418000 },  // bottom
        { 0, 1, 2, 3, 0x3f298000, 0x3f2c8000, 0x3f3e8000, 0x3f418000 },  // bottom left
        { 0, 1, 1, 2, 0x3f318000, 0x3f348000, 0x3f3a8000, 0x3f3b8000 },  // left
    };
    for (unsigned k = 0; k < 8; ++k)
    {
        const Quad& q = frame[k];
        const nfs::u32 at = quads + k * 0x80;
        // its corners clockwise from the top left
        const unsigned xs[4] = { q.x0, q.x1, q.x1, q.x0 }, ys[4] = { q.y0, q.y0, q.y1, q.y1 };
        const nfs::u32 ss[4] = { q.s0, q.s1, q.s1, q.s0 }, tcs[4] = { q.t0, q.t0, q.t1, q.t1 };
        for (unsigned c = 0; c < 4; ++c)
        {
            const nfs::u32 corner = at + c * 0x20;
            m.store(corner, double(nfs::s32(x[xs[c]])));
            m.store(corner + 4, double(nfs::s32(y[ys[c]])));
            m.word(corner + 0x18, ss[c]);
            m.word(corner + 0x1c, tcs[c]);
        }
    }
    return m.word(quads + 0x3e4);  // the last corner's y, as the code leaves it: a caller reads the result
}

}

namespace
{

// The HUD's rectangles in pixels: 23 of 16 bytes (left, top, right, bottom) a player.
constexpr u32 kHudRects = 0x749758, kHudRectsBytes = 0x170;
// A car's flags: bit 0x20 a cop's (Hot Pursuit), whose HUD has the other layout.
constexpr u32 kCarFlags = 0x200;
constexpr u8 kCarCop = 0x20;

/* An element's inside in pixels: its rectangle moved in by a border. */
struct Edges
{
    u32 left, top, right, bottom;
};

Edges insetBy(App* app, u32 rect, u32 border)
{
    return {at(app, rect) + border, at(app, rect + 4) + border, at(app, rect + 8) - border,
            at(app, rect + 0xc) - border};
}

// kPlayerCar for `player`: the car (the result it leaves).
u32 playerCar(App* app, u32 player)
{
    return wordCall<carstate::targetOfCamera>(app, player);
}

// kHudFrame: the frame's eight quads to `quads` around `inside`, its right edge pushed (ret 4).
void drawHudFrame(App* app, u32 quads, const Edges& inside)
{
    wordCall<render::hudFrameBuilt>(app, quads, inside.top, inside.left, inside.bottom, inside.right);
}

// The HUD layout's records (gameSettings' hudAt): a row by split screen and player, two layouts.
constexpr u32 kHudRowBytes = 0x348, kHudLayoutBytes = 0x1a4;

/* 0x480910's work: HUD element `element`'s rectangle for `player` in pixels to kHudRects: its
 * layout's fractions (by split screen, the player's car's cop bit) times the width and the
 * height, each made whole toward 0 by __CHP and stored by fistp; then widescreenHudRect (a port,
 * the port's widescreen change).  The result it leaves, the car kPlayerCar gave. */
u32 placeHudRect(App* app, u32 player, u32 element, u32 width, u32 height)
{
    const u32 row = player + (gameSettings(app).playMode == 1 ? 1u : 0u);
    const u32 car = playerCar(app, player);
    const u32 offset = element << 4;
    const u32 record = row * kHudRowBytes + ((byteAt(app, car + kCarFlags) & kCarCop) ? kHudLayoutBytes : 0)
                         + offset;
    const HudRect& fractions = gameSettings(app).hudAt(record).rects[0];
    const double across = double(i32(width)), down = double(i32(height));
    const double left = M::mul(across, double(fractions.left));
    const double right = M::mul(across, double(fractions.right));
    const double top = M::mul(down, double(fractions.top));
    const double bottom = M::mul(down, double(fractions.bottom));
    // the four chopped in this order
    nfs::Float whole[4];
    const double values[4] = {left, right, top, bottom};
    for (int k = 0; k < 4; ++k)
        whole[k] = chopped(app, nfs::Float(values[k]));
    const u32 slot = offset + player * kHudRectsBytes;
    const u32 placed[4] = {u32(fp::toInteger<i32>(whole[0])), u32(fp::toInteger<i32>(whole[1])),
                             u32(fp::toInteger<i32>(whole[2])), u32(fp::toInteger<i32>(whole[3]))};
    put(app, kHudRects + slot, placed[0]);
    put(app, kHudRects + slot + 8, placed[1]);
    put(app, kHudRects + slot + 4, placed[2]);
    put(app, kHudRects + slot + 0xc, placed[3]);
    // port (apply_widescreen): pictures in the HUD keep their shape on a wide screen
    widescreenHudRect(app, slot);
    return car;
}

}

namespace
{

/* A HUD quad's corners as floats at `quad`: x at +0, +0x60 (left) and +0x20, +0x40 (right), y at
 * +4, +0x24 (top) and +0x44, +0x64 (bottom), each pair in the order the game writes them. */
void hudQuadLeft(App* app, u32 quad, i32 x)
{
    const Memory m{app};
    m.store(quad + 0x60, double(x));
    m.store(quad, double(x));
}

void hudQuadRight(App* app, u32 quad, i32 x)
{
    const Memory m{app};
    m.store(quad + 0x40, double(x));
    m.store(quad + 0x20, double(x));
}

void hudQuadTop(App* app, u32 quad, i32 y)
{
    const Memory m{app};
    m.store(quad + 0x24, double(y));
    m.store(quad + 4, double(y));
}

/* (a + b) / 2 rounded toward 0, as the code's sar, sub, sar does it, wrapping as it does. */
u32 middle(u32 a, u32 b)
{
    const u32 sum = a + b;
    return u32(i32(sum - u32(i32(sum) >> 31)) >> 1);
}

// Element 1, the picture: its frame's quads (0x400 bytes a player) and its quad (0x100).
constexpr u32 kPictureRect = 0x10, kPictureFrames = 0x791a8c, kPictureQuads = 0x791b38;
constexpr u32 kPictureBorder = 0x53b518;  // two floats, the border's scale
constexpr u32 kQuadCentre = 0xc0;          // the centre's x, y after the four corners

/* 0x480fc0's work: HUD element 1 for `player`: its frame a border inside its rectangle, and the
 * picture in it the same inset, with its centre.  Returns the centre's y. */
u32 placeHudPicture(App* app, u32 player)
{
    const Memory m{app};
    const u32 rect = kHudRects + player * kHudRectsBytes + kPictureRect;
    // the border by fistp each time it is used: the same each time
    const Edges inside = insetBy(app, rect, hudBorder(app, kPictureBorder, kPictureBorder + 4));
    drawHudFrame(app, (player << 10) + at(app, kPictureFrames), inside);
    // each edge read as it is written: the quad may lie over the rectangle
    const u32 border = hudBorder(app, kPictureBorder, kPictureBorder + 4);
    const u32 quad = at(app, kPictureQuads) + (player << 8);
    hudQuadLeft(app, quad, i32(border + at(app, rect)));
    hudQuadRight(app, quad, i32(at(app, rect + 8) - border));
    hudQuadTop(app, quad, i32(border + at(app, rect + 4)));
    const i32 bottom = i32(at(app, rect + 0xc) - border);
    m.store(quad + 0x64, double(bottom));
    m.store(quad + 0x44, double(bottom));
    m.store(quad + kQuadCentre, double(i32(middle(at(app, rect), at(app, rect + 8)))));
    const u32 centreY = middle(at(app, rect + 4), at(app, rect + 0xc));
    m.store(quad + kQuadCentre + 4, double(i32(centreY)));
    return centreY;
}

// Element 3, the dial: its frame's quads (0x400 bytes a player) and its quad (0xe0).
constexpr u32 kDialRect = 0x30, kDialFrames = 0x791b34, kDialQuads = 0x791b2c;
constexpr u32 kDialBorder = 0x53b520;  // two floats, the border's scale
constexpr float kDialWidthScale = 0.015625f;  // [0x53b528]
constexpr float kDialCentreScale = 0.5f;  // [0x53b52c]
constexpr u32 kDialWidths = 0x724760, kDialCentres = 0x724768;
constexpr u32 kDialForm = 3;  // tachometerForm's dial with a centre

/* What placeHudDial chose: the layout's offset (0 or kHudLayoutBytes) and the tachometer's form. */
struct DialLayout
{
    u32 layout, form;
};

/* 0x4812e0's work: HUD element 3 for `player`: its frame a border inside its rectangle, the dial's
 * quad laid over the frame's inside corners, its width times [kDialWidthScale] to kDialWidths
 * and, for the layout's dial with a centre, its centre times [kDialCentreScale] to kDialCentres. */
DialLayout placeHudDial(App* app, u32 player)
{
    const Memory m{app};
    const u32 row = player + (gameSettings(app).playMode == 1 ? 1u : 0u);
    const u32 car = playerCar(app, player);
    const u32 layout = (byteAt(app, car + kCarFlags) & kCarCop) ? kHudLayoutBytes : 0;
    const u32 rect = kHudRects + player * kHudRectsBytes + kDialRect;
    const Edges inside = insetBy(app, rect, hudBorder(app, kDialBorder, kDialBorder + 4));
    drawHudFrame(app, at(app, kDialFrames) + (player << 10), inside);
    const double border = double(i32(hudBorder(app, kDialBorder, kDialBorder + 4)));
    const u32 quad = at(app, kDialQuads) + player * 0xe0;
    // the frame drawn, its inside corners: [kDialFrames] read again each time
    auto frameAt = [&](u32 offset) { return m.load(at(app, kDialFrames) + (player << 10) + offset); };
    auto place = [&](double value, u32 first, u32 second) {
        m.store(quad + first, value);
        m.store(quad + second, value);
    };
    place(M::add(border, frameAt(0)), 0x60, 0);
    place(M::add(border, frameAt(4)), 0x24, 4);
    place(M::sub(frameAt(0x240), border), 0x40, 0x20);
    const double width = M::mul(M::sub(m.load(quad + 0x20), m.load(quad)), double(kDialWidthScale));
    place(M::sub(frameAt(0x244), border), 0x64, 0x44);
    const u32 form = gameSettings(app).hudAt(row * kHudRowBytes + layout).tachometerForm;
    m.store(player * 4 + kDialWidths, width);
    if (form == kDialForm)
    {
        const double scale = double(kDialCentreScale);
        m.store(player * 8 + kDialCentres, M::mul(M::add(m.load(quad), m.load(quad + 0x40)), scale));
        m.store(player * 8 + kDialCentres + 4, M::mul(scale, M::add(m.load(quad + 4), m.load(quad + 0x44))));
    }
    return DialLayout{layout, form};
}

// Element 17 (22 for a cop): the panel's frame quads (0x400 bytes a player) and its quad (0x80).
constexpr u32 kPanelRect = 0x110, kCopPanelRect = 0x160, kPanelFrames = 0x791b40, kPanelQuads = 0x791b58;
constexpr u32 kPanelBorder = 0x53b58c;  // two floats, the border's scale
constexpr u32 kPanelText = 0x700230;    // four words cleared

/* 0x481aa0's work: HUD element 17 for `player` (22 for a cop's car): its frame a border inside its
 * rectangle, its quad the same inset, and kPanelText's four words cleared. */
void placeHudPanel(App* app, u32 player)
{
    const Memory m{app};
    const u32 car = playerCar(app, player);
    const u32 rect = kHudRects + player * kHudRectsBytes
                       + ((byteAt(app, car + kCarFlags) & kCarCop) ? kCopPanelRect : kPanelRect);
    const Edges inside = insetBy(app, rect, hudBorder(app, kPanelBorder, kPanelBorder + 4));
    drawHudFrame(app, at(app, kPanelFrames) + (player << 10), inside);
    // each edge read as it is written: the quad may lie over the rectangle
    const u32 border = hudBorder(app, kPanelBorder, kPanelBorder + 4);
    const u32 quad = (player << 7) + at(app, kPanelQuads);
    hudQuadLeft(app, quad, i32(border + at(app, rect)));
    hudQuadRight(app, quad, i32(at(app, rect + 8) - border));
    hudQuadTop(app, quad, i32(border + at(app, rect + 4)));
    const i32 bottom = i32(at(app, rect + 0xc) - border);
    put(app, kPanelText + 4, 0);
    put(app, kPanelText + 0xc, 0);
    put(app, kPanelText + 8, 0);
    m.store(quad + 0x64, double(bottom));
    put(app, kPanelText, 0);
    m.store(quad + 0x44, double(bottom));
}

}

/* 0x481c50: the table of player eax -- the racers' standings, or with bit
 * 0x20 of its view (0x422bd0) the cop's speeders -- as a panel as tall as
 * its rows (text size [0x791b4c], 0x4d1390): the cop's a row (0x4d14f0,
 * 0x4d1540 at size 0x30, times 12.414/13 -- a port, the Modern Patch's
 * compact rows) for each of the [0x5efda0] entries at 0x725238 in use, the
 * racers' [0x7254f8] rows of the height (4:3, a port) times [0x53b5b0] and
 * [0x53b5b8] plus 0x4d1540's at 0x49; up from the box's bottom or down from
 * its top by bit 0x10 of the player's flags, to 0x724780 and 0x724788.  Then
 * its frame (0x47f650 into 0x791b18) as wide as [0x7925c8] ([0x7925cc] for
 * the cop's), the quad at 0x791ad4 inside it, and hudTablePanel (a port). */
namespace
{

// 0x481c50's work for the player `player`; its result, the quad's top edge.
u32 hudTableOf(App* app, u32 player)
{
    const Memory m{app};
    // push ebx, ecx, edx, esi, edi, frameBase; mov frameBase, esp; sub esp, 0xc
    auto border = [&]() { return hudBorder(app, 0x53b5a8, 0x53b5ac); };
    // a value through __CHP and fistp
    auto truncate = [&](double value) {
        const nfs::Float whole = chopped(app, nfs::Float(value));
        return u32(fp::toInteger<nfs::s32>(double(whole)));
    };
    const u32 car = playerCar(app, player);
    const bool cops = m.word(car + kCarFlags) & kCarCop;
    setTextScale(app, m.word(0x791b4c));
    const u32 slot = player * 0x170;
    u32 top, bottom;
    if (cops)
    {
        // the cop's: a row for each speeder in the table
        u32 speeders = 0;
        for (u32 k = 0; i32(k) < i32(m.word(0x5efda0)); ++k)
            if (m.word(k * 4 + 0x725238))
                ++speeders;
        const u32 above = wordCall<frontend::hudrecords::characterDrop>(app, 0x30);
        const u32 letter = wordCall<port::text::characterHeight>(app, 0x30);
        // port (apply_hud_scale): the cop's rows as close as the Modern Patch has them, was [0x53b598] = 20
        const u32 height =
            truncate(M::mul(M::mul(double(i32(letter + above)), 12.414), m.loadDouble(0x53b5a0)));
        const u32 rows = height * speeders;
        if (m.byte(player * 92 + 0x7256e0) & 0x10)
        {
            const u32 i = border();
            top = m.word(slot + 0x7498a4) - rows - (i + i + 4);
            bottom = m.word(slot + 0x7498a4);
            m.word(player * 4 + 0x724780, top);
        }
        else
        {
            const u32 i = border();
            top = m.word(slot + 0x74989c);
            m.word(player * 4 + 0x724780, top);
            bottom = i + i + 4 + (rows + top);
        }
    }
    else
    {
        // the racers': [0x7254f8] rows
        // port (apply_hud_scale): 4:3 proportions, was [0x7cdacc]
        const double size = M::mul(M::mul(double(nfs::s32(hudReferenceHeight(app))), m.loadDouble(0x53b5b0)),
                                   m.loadDouble(0x53b5b8));
        const u32 rowHeight = truncate(size);
        const u32 letter = wordCall<port::text::characterHeight>(app, 0x49);
        const u32 rows = (rowHeight + letter) * m.word(0x7254f8);
        if (m.byte(player * 92 + 0x7256c4) & 0x10)
        {
            const u32 i = border();
            top = m.word(slot + 0x749834) - rows - (i + i + 4);
            bottom = m.word(slot + 0x749834);
            m.word(player * 4 + 0x724780, top);
        }
        else
        {
            const u32 i = border();
            top = m.word(slot + 0x74982c);
            m.word(player * 4 + 0x724780, top);
            bottom = i + i + 4 + (rows + top);
        }
    }
    m.word(player * 4 + 0x724788, bottom);
    // the frame
    const u32 rect = kHudRects + slot + (cops ? 0x140 : 0xd0);
    const u32 width = cops ? 0x7925cc : 0x7925c8;
    const u32 i = border();
    const Edges inside = {m.word(rect) + i, m.word(player * 4 + 0x724780) + i, m.word(width) + m.word(rect),
                          m.word(player * 4 + 0x724788)};
    drawHudFrame(app, (player << 10) + m.word(0x791b18), inside);
    const u32 j = border();
    const u32 quad = m.word(0x791ad4) + (player << 7);
    auto corner = [&](u32 value, u32 a, u32 b) {
        m.store(quad + a, double(i32(value)));
        m.store(quad + b, double(i32(value)));
    };
    corner(j + m.word(rect), 0x60, 0);
    corner(m.word(width) + m.word(rect), 0x40, 0x20);
    const u32 topEdge = j + m.word(player * 4 + 0x724780);
    corner(topEdge, 0x24, 4);
    const double bottomEdge = fild32(m, player * 4 + 0x724788);
    m.store(quad + 0x64, bottomEdge);
    m.store(quad + 0x44, bottomEdge);
    // port (apply_hud_editor): the table's rectangle is its panel
    hudTablePanel(app, player, cops);
    return topEdge;  // as the code leaves it: a caller reads the result
}

}

/* 0x487210: the rectangle of floats at edx (x0, y0 at +0, +4, x1, y1 at +8,
 * +0xc) kept for player eax at 0x791b60 and, where 0x481f90 has a frame
 * round it, moved in by a border (4:3, a port) at each side; then a right or
 * bottom edge on the screen's last column or row ([0x7cdac8], [0x7cdacc], not
 * ported: these are the screen's) is moved in by one. */
namespace
{

// 0x487210's work for the player `player`, the rectangle `rect`; its result, 0x481f90's.
u32 hudInsetOf(App* app, u32 player, u32 rect)
{
    const Memory m{app};
    const u32 kept = player * 4 + 0x791b60;
    // push ebx, ecx, frameBase; mov frameBase, esp; sub esp, 4
    m.word(kept, rect);
    const u32 framed = wordCall<frontend::hudlayout::mapPaneIsSmall>(app, player);
    if (framed)
    {
        const double border = double(i32(hudBorder(app, 0x53b690, 0x53b694)));
        // the rectangle's pointer read again for each edge: an edge may lie over it
        m.store(m.word(kept), M::add(border, m.load(m.word(kept))));
        m.store(m.word(kept) + 4, M::add(border, m.load(m.word(kept) + 4)));
        m.store(m.word(kept) + 0xc, M::sub(m.load(m.word(kept) + 0xc), border));
        m.store(m.word(kept) + 8, M::sub(m.load(m.word(kept) + 8), border));
    }
    // fcomp; fnstsw ax; sahf; je: the screen's size against the edge
    u32 edges = m.word(kept);
    if (fcomEqual(fild32(m, 0x7cdac8), m.load(edges + 0xc)))
        m.store(edges + 0xc, double(i32(m.word(0x7cdac8) - 1)));
    edges = m.word(kept);
    if (fcomEqual(fild32(m, 0x7cdacc), m.load(edges + 8)))
        m.store(edges + 8, double(i32(m.word(0x7cdacc) - 1)));
    return framed;
}

}

/* 0x48c7c0: the three-light start (and finish) panel: the quads at
 * 0x724790, 0x724810, 0x724890 drawn by THRASH_drawquad ([0x9ef94c]) with the
 * texture state (0x431900) [0x749a38]; then the lamp at 0x724d10 lit (0xffdcdb58, unlit
 * 0xff797c93) when [esp+4] is 0, the quads eax and edx (0x80 bytes each from
 * 0x724790) when it is 0 and 2, the lamp at 0x724c90, ebx and ecx when it is
 * 1, 1 and 3.  ret 4. */
namespace
{

/* 0x48c7c0's work: the lamps' quads `first`..`fourth`, `lit` its stack word.  Its result, 0x431900's answer (THRASH_drawquad
 * leaves none). */
u32 startLightsOf(App* app, u32 first, u32 second, u32 third, u32 fourth, u32 lit)
{
    const Memory m{app};
    const u32 lights[4] = {first, second, third, fourth};
    // push esi, edi, frameBase; mov frameBase, esp; sub esp, 8
    // THRASH_drawquad of a quad's four corners
    auto quad = [&](u32 corners) {
        port::driver::drawQuad(app, corners, corners + 0x20, corners + 0x40, corners + 0x60);
    };
    // the four corners' colours
    auto colour = [&](u32 corners, u32 value) {
        for (const u32 k : {0x30u, 0x50u, 0x70u, 0x10u})
            m.word(corners + k, value);
    };
    auto choose = [](bool on) { return on ? 0xffdcdb58u : 0xff797c93u; };
    // the quad of light `index`
    auto light = [&](u32 index, bool on) {
        colour((index << 7) + 0x724790, choose(on));
        quad((index << 7) + 0x724790);
    };
    const u32 answer = wordCall<graphics::stateAnswer>(app, 1, m.word(0x749a38));
    for (const u32 corners : {0x724790u, 0x724810u, 0x724890u})
        quad(corners);
    for (const u32 at : {0x724d40u, 0x724d60u, 0x724d80u, 0x724d20u})
        m.word(at, choose(lit == 0));
    quad(0x724d10);
    light(lights[0], lit == 0);
    light(lights[1], lit == 2);
    for (const u32 at : {0x724cc0u, 0x724ce0u, 0x724d00u, 0x724ca0u})
        m.word(at, choose(lit == 1));
    quad(0x724c90);
    light(lights[2], lit == 1);
    light(lights[3], lit == 3);
    return answer;
}

}

/* 0x4880b0: the cockpit's needles for the car at eax: the speedometer's
 * (when [0x7922d0]) at the angle [0x7922e0] times |the car's +0x4f4| plus
 * [0x7922f4], the tachometer's (when [0x7922e8]) at the car's +0x590 times
 * [0x7922ec] and [0x53b6ac] plus [0x7922f0]; each a quad (the template at
 * 0x488030, its colour 0x4206f0's, its texture [0x7922d8], [0x7922d4])
 * from the dial's centre ([0x792040], [0x792044] or [0x792068], [0x79206c],
 * scaled to the cabin, a port: cabinRect) along the angle (0x4ea970), drawn
 * by THRASH_drawquad under the texture state [0x7922e4] (0x431900). */
namespace
{

// 0x4880b0's work for the car `car`.
void needlesOf(App* app, u32 car)
{
    const Memory m{app};
    /* The frame as the code has it (six pushes, then 0xdc bytes, frameBase 0x82 under them), in the arena: the
     * driver's drawQuad (port_thrash, the vertices' cluster) takes its corners by address. */
    const arena::Locals frame(app, 24 + 0xdc);
    const u32 frameBase = frame.address() + 0xdc - 0x82;
    // the needle's quad, its four corners from the template at 0x488030 (rep movsd), on the frame
    // for THRASH_drawquad; the angle, its sine and cosine (C++ floats) for 0x4ea970
    const u32 corners = frameBase - 0x5a;
    float angle = 0, sine = 0, cosine = 0;
    // port (apply_cabin): the cabin fitted to 4:3, was [0x7cdba0]
    const double k = single(M::mul(double(i32(cabinRect(app, 2))), m.load(0x53b69c)));
    // The four corners' template (nfs3.exe 0x488030): eight words each, a 1.0 and the colour white.
    constexpr u32 kCornerTemplate[32] = {
        0, 0, 0, 0x3f800000, 0xffffffff, 0, 0, 0, 0, 0, 0, 0x3f800000, 0xffffffff, 0, 0, 0,
        0, 0, 0, 0x3f800000, 0xffffffff, 0, 0, 0, 0, 0, 0, 0x3f800000, 0xffffffff, 0, 0, 0 };
    putWords(app, corners, kCornerTemplate, 0x20);
    const u32 colour = wordCall<trackdata::placeColour>(app, car + 0xc, 1);
    for (const u32 at : {0x16u, 0xfffffff6u, 0xffffffd6u, 0xffffffb6u})
        m.word(frameBase + at, colour);
    /* A needle at the angle: 0x4ea970's sine and cosine; the dial's centre and the needle's ends
     * from the ints at `dial` (+0, +4 the centre, +8 its length) and 0x792038 (its width), [tail]
     * the tail's length; its sides half as wide at the tail. */
    auto needle = [&](u32 dial, u32 tail) {
        frontend::simcameras::host::sineCosine(app, &angle, &sine, &cosine);
        const double D = m.loadDouble(0x53b6a4);
        const double x = M::mul(fild32(m, dial), k);
        const double y = M::mul(fild32(m, dial + 4), k);
        const double length = M::mul(fild32(m, dial + 8), k);
        const double width = M::mul(M::mul(fild32(m, 0x792038), k), D);
        const double back = M::mul(k, m.load(tail));
        // port (apply_cabin): the cabin fitted to 4:3, was [0x7cdb98], [0x7cdb9c]
        const double centreX = single(M::add(x, double(i32(cabinRect(app, 0)))));
        const double headX = M::mul(length, double(cosine));
        const double headY = M::mul(length, double(sine));
        const double centreY = single(M::add(y, double(i32(cabinRect(app, 1)))));
        const double tailX = M::mul(back, double(cosine));
        const double tailY = M::mul(back, double(sine));
        const double sideX = M::mul(-double(sine), width);
        const double sideY = M::mul(width, double(cosine));
        for (const u32 at : {0x1eu, 0xfffffffeu, 0xffffffdeu, 0xffffffbeu})
            m.word(frameBase + at, m.word(0x7922d8));
        for (const u32 at : {0x22u, 0x2u, 0xffffffe2u, 0xffffffc2u})
            m.word(frameBase + at, m.word(0x7922d4));
        const double headEndX = single(M::add(headX, centreX)), headEndY = single(M::add(headY, centreY));
        const double tailEndX = single(M::add(tailX, centreX)), tailEndY = single(M::add(tailY, centreY));
        m.store(corners, M::add(headEndX, single(sideX)));
        m.store(corners + 4, M::add(headEndY, single(sideY)));
        m.store(corners + 0x20, M::sub(headEndX, single(sideX)));
        m.store(corners + 0x24, M::sub(headEndY, single(sideY)));
        const double halfX = single(M::mul(sideX, D)), halfY = single(M::mul(sideY, D));
        m.store(corners + 0x40, M::sub(tailEndX, halfX));
        m.store(corners + 0x44, M::sub(tailEndY, halfY));
        m.store(corners + 0x60, M::add(tailEndX, halfX));
        m.store(corners + 0x64, M::add(tailEndY, halfY));
        wordCall<graphics::stateAnswer>(app, 1, m.word(0x7922e4));
        port::driver::drawQuad(app, corners, corners + 0x20, corners + 0x40, corners + 0x60);
    };
    if (m.word(0x7922d0))
    {
        // fldz; fcomp [car+0x4f4]; fnstsw ax; sahf; jae: the speed's size
        const double speed = fcomBelow(0.0, m.load(car + 0x4f4)) ? m.load(car + 0x4f4) : single(-m.load(car + 0x4f4));
        angle = float(M::add(M::mul(m.load(0x7922e0), speed), m.load(0x7922f4)));
        needle(0x792040, 0x7922dc);
    }
    if (m.word(0x7922e8))
    {
        angle = float(M::add(M::mul(M::mul(fild32(m, car + 0x590), m.load(0x7922ec)), m.load(0x53b6ac)),
                             m.load(0x7922f0)));
        needle(0x792068, 0x7922f8);
    }
}

}

/* 0x488470: the cockpit's bar gauges for the car at ecx (eax): how full
 * (|speed| times [0x53b6b8], [0x53b6bc] off [0x53b6c4], times the car's
 * +0x51c and [0x53b6cc]; wrapped into 0..1, reversed when [0x6fd4c4]), then
 * each of the [0x792310] bars at 0x792090 (36 bytes: its texture state's
 * record, the texture's height, s, t, x, y, width, height, upright) as a quad
 * of four vertices (colour 0x4206f0's) bent by 0x496bf0, scaled to the
 * cabin and placed in it (a port: cabinRect), clip-coded and drawn by
 * 0x4c12e0 between 0x4bed70's clip rectangles 0x7cdb88 and 0x7cdac0. */
namespace
{

// 0x488470's work for the car `car`.
void barGaugesOf(App* app, u32 car)
{
    const Memory m{app};
    /* The frame as the code has it (six pushes, then 0xc8 bytes, frameBase 0x82 under them), in the arena: kept
     * because the clipper (vertices::quadClipped, the vertices' cluster) takes its vertices by arena address. */
    const arena::Locals frame(app, 24 + 0xc8);
    const u32 frameBase = frame.address() + 0xc8 - 0x82;
    // the quad's four vertices (0x20 bytes each) on the frame, for 0x496bf0 and 0x4c12e0
    const u32 vertices = frameBase - 0x46;
    auto vertex = [&](u32 c) { return vertices + (c << 5); };
    // port (apply_cabin): the cabin fitted to 4:3, was [0x7cdba0], [0x7cdba4], [0x7cdb98], [0x7cdb9c]
    const u32 cabinX = cabinRect(app, 0);
    const double scaleX = single(M::mul(double(i32(cabinRect(app, 2))), m.load(0x53b6b0)));
    const double scaleY = single(M::mul(double(i32(cabinRect(app, 3))), m.load(0x53b6b4)));
    const u32 cabinY = cabinRect(app, 1);
    // the four vertices: z 2^-16, 1/w 1, the colour, clip code 0
    for (u32 c = 0; c < 4; ++c)
    {
        const u32 colour = wordCall<trackdata::placeColour>(app, car + 0xc, 1);
        m.word(vertex(c) + 0x10, colour);
        m.word(vertex(c) + 0xc, 0x3f7fff00);
        m.word(vertex(c) + 0x14, 0);
        m.word(vertex(c) + 8, 0x37800080);
    }
    // how full: the speed's size
    const double speed = fcomBelow(0.0, m.load(car + 0x4f4)) ? m.load(car + 0x4f4) : single(-m.load(car + 0x4f4));
    const double off = M::sub(m.loadDouble(0x53b6c4), M::mul(M::mul(speed, m.load(0x53b6b8)), m.load(0x53b6bc)));
    double full = single(M::mul(M::mul(fild32(m, car + 0x51c), off), m.load(0x53b6cc)));
    if (fcomAbove(0.0, full))
        full = single(M::add(1.0, full));
    if (gameSettings(app).mirrored)
        full = single(M::sub(1.0, full));
    for (u32 index = 0; i32(index) < i32(m.word(0x792310)); ++index)
    {
        const u32 bar = 0x792090 + index * 36;
        const u32 left = m.word(bar + 0x10) - m.word(0x792300);
        const u32 top = m.word(bar + 0x14) - m.word(0x79230c);
        /* The bar's rectangle, its width and height the other way round when it lies on its side;
         * the corners' x and y as floats. */
        const bool upright = m.word(bar + 0x20) != 0;
        const u32 right = floatOf(m.word(bar + (upright ? 0x1c : 0x18)) + left);
        const u32 near = floatOf(top);
        const u32 far = floatOf(m.word(bar + (upright ? 0x18 : 0x1c)) + top);
        const u32 xs[4] = {floatOf(left), right, right, floatOf(left)};
        const u32 ys[4] = {upright ? far : near, upright ? far : near, upright ? near : far, upright ? near : far};
        // each corner bent by how full (0x496bf0), then scaled and placed in the cabin
        for (u32 c = 0; c < 4; ++c)
        {
            const u32 corner = vertex(c);
            frontend::renderobjects::host::rotatePlane(app, asFloat(xs[c]), asFloat(ys[c]), float(full),
                                               vertices::vec::floats(app, corner), vertices::vec::floats(app, corner + 4));
            const double x = M::mul(M::add(fild32(m, 0x792304), m.load(corner)), scaleX);
            const double y = M::mul(M::add(fild32(m, 0x792308), m.load(corner + 4)), scaleY);
            m.store(corner, M::add(x, double(i32(cabinX))));
            m.store(corner + 4, M::add(y, double(i32(cabinY))));
        }
        // the texture's s and t at the corners (+0x18, +0x1c), over its height
        const double inverse = M::div(1.0, fild32(m, bar + 4));
        const double k0 = m.load(0x53b6d0);
        if (upright)
        {
            const double s1 = M::mul(M::add(double(i32(m.word(bar + 8) + m.word(bar + 0x18))), k0), inverse);
            const double s0 = M::mul(M::add(fild32(m, bar + 8), m.load(0x53b6d4)), inverse);
            const double t0 = M::mul(M::add(fild32(m, bar + 0xc), m.load(0x53b6d8)), inverse);
            m.store(vertex(1) + 0x18, s1);
            m.word(vertex(0) + 0x18, m.word(vertex(1) + 0x18));
            m.store(vertex(3) + 0x18, s0);
            m.word(vertex(2) + 0x18, m.word(vertex(3) + 0x18));
            m.store(vertex(3) + 0x1c, t0);
            m.word(vertex(0) + 0x1c, m.word(vertex(3) + 0x1c));
            m.store(vertex(2) + 0x1c,
                    M::mul(M::add(k0, double(i32(m.word(bar + 0xc) + m.word(bar + 0x1c)))), inverse));
            m.word(vertex(1) + 0x1c, m.word(vertex(2) + 0x1c));
        }
        else
        {
            m.store(vertex(3) + 0x18, M::mul(M::add(fild32(m, bar + 8), m.load(0x53b6d8)), inverse));
            m.word(vertex(0) + 0x18, m.word(vertex(3) + 0x18));
            const double t = fild32(m, bar + 0xc);
            const double s1 = M::mul(M::add(double(i32(m.word(bar + 8) + m.word(bar + 0x18))), k0), inverse);
            const double t0 = M::mul(M::add(t, m.load(0x53b6d4)), inverse);
            m.store(vertex(2) + 0x18, s1);
            m.store(vertex(1) + 0x1c, t0);
            m.word(vertex(1) + 0x18, m.word(vertex(2) + 0x18));
            m.word(vertex(0) + 0x1c, m.word(vertex(1) + 0x1c));
            m.store(vertex(3) + 0x1c,
                    M::mul(inverse, M::add(k0, double(i32(m.word(bar + 0xc) + m.word(bar + 0x1c))))));
            m.word(vertex(2) + 0x1c, m.word(vertex(3) + 0x1c));
        }
        // drawn under the bar's texture state between the cabin's clip rectangle and the screen's
        wordCall<graphics::sendState>(app, 1, m.word(m.word(bar) + 4));
        wordCall<frontend::raceloop::useClip>(app, 0x7cdb88);
        for (u32 c = 0; c < 4; ++c)
            m.byte(vertex(c) + 0x14, screenCodeOf(app, vertex(c)));
        wordCall<vertices::quadClipped>(app, vertex(0), vertex(1), vertex(2), vertex(3));
        wordCall<frontend::raceloop::useClip>(app, 0x7cdac0);
    }
}

}

/* 0x489240: the cockpit ([0x7922fc], not [0x7a3d10], 0x423b00(0) 1, not
 * [0x79c4a0], [0x6fbc4c]): the cabin (a port: cabinRect) tiled by the
 * textures at 0x791d74 (44 bytes each: the texture state's, then s and t at
 * the four corners) in steps of its size times [0x53b76c] and [0x53b774] /
 * [0x53b77c], each tile a quad cut at the cabin's right and bottom edges, in
 * the colour 0x4206f0 gives the player's view (0x422bd0; at night
 * 0x4b97b0's through 0x4b9550); then the needles (0x4880b0), the gear (when [0x55d6a4]: the
 * view's +0x50b picks 0x791c10's 44-byte entry, a size and the texture) at
 * [0x55d69c], [0x55d6a0] of the cabin, and the bar gauges (0x488470). */
namespace
{

// 0x489240's work.
void cockpitOf(App* app)
{
    const Memory m{app};
    /* The frame as the code has it (six pushes, then 0xc4 bytes, frameBase 0x82 under them), in the arena: its
     * vertices go to the driver and the clipper by address. */
    const arena::Locals frame(app, 24 + 0xc4);
    const u32 frameBase = frame.address() + 0xc4 - 0x82;
    // The quad on the frame for THRASH_drawquad: its corners from the top right, clockwise.
    const u32 corner[4] = {frameBase - 0x42, frameBase - 0x22, frameBase - 2, frameBase + 0x1e};
    auto drawQuad = [&](u32 state) {
        wordCall<graphics::sendState>(app, 1, state);
        port::driver::drawQuad(app, corner[1], corner[0], corner[2], corner[3]);
    };
    // its s and t at the corners (+0x18, +0x1c), from eight ints at `from`
    auto texture = [&](u32 from) {
        static const unsigned order[4] = {1, 0, 2, 3};
        for (u32 k = 0; k < 8; ++k)
            m.word(corner[order[k >> 1]] + 0x18 + 4 * (k & 1), m.word(from + 4 * k));
    };
    // x of the two left corners, x of the two right, y of the two top, y of the two bottom
    auto edges = [&](u32 left, u32 right, u32 top, u32 bottom) {
        m.word(corner[3], left);
        m.word(corner[1], left);
        m.word(corner[2], right);
        m.word(corner[0], right);
        m.word(corner[0] + 4, top);
        m.word(corner[1] + 4, top);
        m.word(corner[3] + 4, bottom);
        m.word(corner[2] + 4, bottom);
    };
    if (!m.word(0x7922fc) || m.word(0x7a3d10))
        return;
    const u32 cameraMode = wordCall<carstate::modeOfCamera>(app, 0);
    if (cameraMode != 1 || m.word(0x79c4a0) || gameSettings(app).wideScreen)
        return;
    // port (apply_cabin): the cabin fitted to 4:3, was [0x7cdb98], [0x7cdb9c], [0x7cdba0], [0x7cdba4]
    const double tiles = m.loadDouble(0x53b76c);
    const double width = single(M::mul(M::mul(double(i32(cabinRect(app, 2))), tiles), m.loadDouble(0x53b774)));
    const double height = single(M::mul(M::mul(tiles, double(i32(cabinRect(app, 3)))), m.loadDouble(0x53b77c)));
    const u32 left = cabinRect(app, 0), right = cabinRect(app, 2) + left;
    const u32 top = cabinRect(app, 1), bottom = cabinRect(app, 3) + top;
    const u32 cameraView = wordCall<carstate::targetOfCamera>(app, 0);
    const u32 view = cameraView;
    const u32 placedColour = wordCall<trackdata::placeColour>(app, view + 0xc, 1);
    u32 colour = placedColour;
    if (gameSettings(app).night)
    {
        const u32 night = wordCall<render::nightColourOf>(app, view, colour);
        const u32 lit = wordCall<frontend::rendercars::trackLitColour>(app, view, night);
        colour = lit;
    }
    // the quad's corners: colour, z 2^-16, 1/w 1, +0x14 0
    for (const u32 c : {2, 0, 1, 3})
        m.word(corner[c] + 0x10, colour);
    for (const u32 c : {3, 2, 0, 1})
        m.word(corner[c] + 0xc, 0x3f7fff00);
    for (const u32 c : {3, 2, 0, 1})
        m.word(corner[c] + 8, 0x37800080);
    for (const u32 c : {3, 2, 0, 1})
        m.word(corner[c] + 0x14, 0);
    // the tiles, a column at a time, each cut at the cabin's right and bottom edges
    u32 tile = 0;
    double x = single(double(i32(left)));
    while (!fcomBelowOrEqual(double(i32(right)), x))
    {
        double y = single(double(i32(top)));
        double nextX;
        for (;;)
        {
            nextX = single(M::add(x, width));
            if (fcomBelowOrEqual(double(i32(bottom)), y))
                break;
            const double rightEdge = single(double(i32(right)));
            const double toX = fcomBelow(nextX, rightEdge) ? nextX : rightEdge;
            const double nextY = single(M::add(y, height));
            const double bottomEdge = single(double(i32(bottom)));
            const double toY = fcomBelow(nextY, bottomEdge) ? nextY : bottomEdge;
            edges(asBits(float(x)), asBits(float(toX)), asBits(float(y)), asBits(float(toY)));
            texture(tile * 44 + 0x791d78);
            // port: by its parts that show, the opaque ones for the GPU to draw before what they hide
            const u32 state = m.word(tile * 44 + 0x791d74);
            wordCall<graphics::sendState>(app, 1, state);
            port::driver::drawTile(app, state, corner[1], corner[0], corner[2], corner[3]);
            y = single(M::add(y, height));
            ++tile;
        }
        x = nextX;
    }
    wordCall<render::needlesDrawn>(app, view);
    if (m.word(0x55d6a4))
    {
        // the gear: the view's +0x50b picks the entry (44 bytes: its size, its texture state, s and t)
        const double across = M::mul(double(i32(cabinRect(app, 2))), m.load(0x53b784));
        const double down = M::mul(double(i32(cabinRect(app, 3))), m.load(0x53b788));
        const double gearX = M::mul(m.load(0x55d69c), across);
        const double gearY = M::mul(m.load(0x55d6a0), down);
        const double fromX = single(M::add(gearX, double(i32(left))));
        const u32 gear = m.byte(view + 0x50b) * 44 + 0x791c10;
        const double toX = single(M::add(M::mul(across, double(app->getMemory<nfs::u16>(gear))), fromX));
        const double fromY = single(M::add(gearY, double(i32(top))));
        const double toY = single(M::add(M::mul(down, double(app->getMemory<nfs::u16>(gear + 2))), fromY));
        edges(asBits(float(fromX)), asBits(float(toX)), asBits(float(fromY)), asBits(float(toY)));
        texture(gear + 8);
        drawQuad(m.word(gear + 4));
    }
    wordCall<render::barGaugesDrawn>(app, view);
}

}

/* 0x4c0b20: a line between the vertices at eax and edx (0x20 bytes: x, y,
 * z, 1/w, ..., clip code at +0x14) by THRASH_drawline ([0x9ef928]): none when
 * both are out past the same edge; as they are when neither is out, their
 * depth 1 - 1/w (0 past 1 or below 0) times [0x560094] plus [0x560098], and
 * not at all when any coordinate is the indefinite NaN; otherwise copies of
 * them, each cut where it leaves the view by every plane its code has (near
 * [0x7d34f0] on 1/w, then x [0x7d34f4], [0x7d34ec], then y [0x7d34e0],
 * [0x7d34dc]) against the other's original, codes cleared, depths as above. */
namespace
{

// 0x4c0b20's work for the vertices `a` and `b` (eight words each, the caller's).
void lineOf(App* app, u32* a, u32* b)
{
    const Memory m{app};
    // 1 - 1/w as a float, or 0 when 1/w is negative or past 1 (as an int compare does it)
    auto nearness = [&](const u32* v) {
        if ((v[3] & 0x80000000) || i32(v[3]) > 0x3f800000)
            return 0u;
        return asBits(float(M::sub(1.0, double(asFloat(v[3])))));
    };
    const u8 codeA = u8(a[5]), codeB = u8(b[5]);
    if (codeA & codeB)
        return;
    if (!(codeA | codeB))
    {
        // each depth through its 1/w
        for (u32* const v : {a, b})
        {
            v[2] = nearness(v);
            v[2] = asBits(float(M::mul(m.load(0x560094), double(asFloat(v[2])))));
            v[2] = asBits(float(M::add(m.load(0x560098), double(asFloat(v[2])))));
        }
        // none drawn with the indefinite in a coordinate
        for (const u32* const v : {a, b})
            for (const u32 field : {0u, 1u, 2u, 3u, 6u, 7u})
                if ((v[field] | 0x80000000) == 0xffc00000)
                    return;
        port::driver::drawLine(app, a, b);
        return;
    }
    port::lists::finish();  // the edges it is cut by are theirs
    // the copies the code makes on its frame, as C++ vertices of eight words: the originals, the clipped
    u32 original[16] = {}, clipped[16] = {};
    for (u32 k = 0; k < 8; ++k)
    {
        original[k] = a[k];
        original[8 + k] = b[k];
    }
    auto load = [](const u32* v, u32 field) { return double(asFloat(v[field >> 2])); };
    auto store = [](u32* v, u32 field, double value) { v[field >> 2] = asBits(float(value)); };
    for (u32 k = 0; k < 2; ++k)
    {
        u32* const v = original + (k << 3);
        const u32* const other = original + (((k + 1) % 2) << 3);
        u32* const to = clipped + (k << 3);
        for (u32 j = 0; j < 8; ++j)
            to[j] = v[j];
        /* Where the line leaves through the plane `along` (0 x, 4 y, 0xc 1/w)
         * = `edge`: that, and the other two (x, y, 1/w) moved as far along. */
        auto cut = [&](u32 along, u32 first, u32 second, u32 edge) {
            const double t = M::div(M::sub(load(v, along), m.load(edge)), M::sub(load(v, along), load(other, along)));
            const double moveFirst = M::mul(M::sub(load(v, first), load(other, first)), t);
            const double moveSecond = M::mul(t, M::sub(load(v, second), load(other, second)));
            store(to, along, m.load(edge));
            store(to, first, M::sub(load(v, first), moveFirst));
            store(to, second, M::sub(load(v, second), moveSecond));
        };
        const u8 code = u8(v[5]);
        if (code & 0x10)
            cut(0xc, 0, 4, 0x7d34f0);
        if (code & 1)
            cut(0, 4, 0xc, 0x7d34f4);
        if (code & 2)
            cut(0, 4, 0xc, 0x7d34ec);
        if (code & 8)
            cut(4, 0, 0xc, 0x7d34e0);
        if (code & 4)
            cut(4, 0, 0xc, 0x7d34dc);
    }
    // codes cleared (the first vertex's +0x14 and the second's, +0x34), depths through 1/w
    clipped[0xd] = 0;
    clipped[5] = 0;
    auto nearOf = nearness;
    const u32 near0 = nearOf(clipped);
    clipped[2] = near0;
    store(clipped, 8, M::add(M::mul(loaded(near0), m.load(0x560094)), m.load(0x560098)));
    const u32 near1 = nearOf(clipped + 8);
    clipped[10] = near1;
    store(clipped, 0x28, M::mul(loaded(near1), m.load(0x560094)));
    store(clipped, 0x28, M::add(load(clipped, 0x28), m.load(0x560098)));
    port::driver::drawLine(app, clipped, clipped + 8);
}

}

/* 0x48c0e0: a meter of segments at x edx, y ebx, ecx wide and [esp+4]
 * high, as quad meshes over the 84 vertices at 0x55d6e4 (0x20 bytes each:
 * x, y, ..., colour at +0x10): a frame of nine (the index lists at 0x55e164,
 * 0x55e1f4, drawn by THRASH_drawquadmesh under texture state [0x76da48]),
 * three for its back (0x55e284), and four segments spaced by [0x53b98c],
 * [0x53b994], [0x53b998].., the first [esp+8] of them lit (0xffff0000,
 * 0xccff5050); [esp+0xc] the colour of two corners.
 * The x87 work follows the game's code's order (sym/ssa2native.py).
 * ret 0xc. */
namespace
{

/* 0x48c0e0's work: the meter at (`x`, `y`) `width` by `height`, `lit` and `corner` its stack words.  Its result, the
 * last 0x431900's answer (THRASH_drawquadmesh leaves none). */
u32 segmentMeterOf(App* app, u32 x, u32 y, u32 width, u32 height, u32 lit, u32 corner)
{
    const Memory m{app};
    // push esi, edi, frameBase; mov frameBase, esp; sub esp, 0x1c
    // THRASH_drawquadmesh(count, vertices, indices)
    auto mesh = [&](u32 count, u32 indices) {
        return port::driver::drawQuadMesh(app, count, 0x55d6e4u, indices);
    };
    u32 stateAnswer = 0;  // 0x431900's answer, which it hands back (graphics::stateAnswer): set by the first call
    auto state = [&](u32 a, u32 d) { stateAnswer = wordCall<graphics::stateAnswer>(app, a, d); };
    // the frame's floats (each fstp dword there, read back by fld dword) and a float's bits copied
    double wide, high, x0, y0, gap, piece, step;
    u32 word;
    // the frame's corners and edges
    const double f1 = double(i32(width));
    wide = single(f1);
    const double f2 = m.load(0x53b98c);
    const double f3 = M::mul(f1, f2);
    const double f4 = double(i32(height));
    high = single(f4);
    const double f5 = M::mul(f2, f4);
    const double f6 = high;
    const double f7 = M::mul(f6, m.load(0x53b990));
    m.word(0x55e014, corner);
    m.word(0x55dff4, corner);
    const double f8 = double(i32(y));
    const double f9 = double(i32(x));
    x0 = single(f9);
    y0 = single(f8);
    const double f10 = y0;
    const double f11 = x0;
    const double f12 = M::add(f11, wide);
    word = asBits(float(x0));
    m.store(0x55e024, f12);
    const double f13 = f12;
    m.word(0x55e044, word);
    m.word(0x55dfe4, word);
    m.store(0x55e004, f12);
    const double f14 = M::add(f10, high);
    const double f15 = M::add(f3, x0);
    m.store(0x55e124, f13);
    word = asBits(float(y0));
    const double f16 = m.load(0x55e124);
    m.store(0x55e048, f14);
    m.store(0x55e0a4, f15);
    const double f17 = m.load(0x55e048);
    const double f18 = m.load(0x55e0a4);
    const double f19 = f18;
    m.store(0x55e104, f16);
    m.word(0x55e008, word);
    m.word(0x55dfe8, word);
    m.store(0x55e028, f17);
    m.store(0x55e084, f18);
    m.store(0x55e144, f19);
    const double f20 = M::add(f5, y0);
    word = asBits(float(x0));
    m.store(0x55e0e4, f19);
    const double f21 = f20;
    m.word(0x55e0c4, word);
    m.word(0x55e064, word);
    const double f22 = M::sub(f21, f7);
    const double f23 = M::add(f7, f20);
    m.store(0x55e088, f22);
    m.store(0x55e0c8, f23);
    const double f24 = m.load(0x55e088);
    const double f25 = m.load(0x55e0c8);
    const double f26 = m.load(0x55e088);
    const double f27 = m.load(0x55e0c8);
    m.store(0x55e068, f24);
    m.store(0x55e0a8, f25);
    m.store(0x55e108, f26);
    m.store(0x55e148, f27);
    m.word(0x55e0e8, m.word(0x55e108));
    m.store(0x55e128, f27);
    // the segments' left and right edges
    for (u32 k = 0; k < 0x24; k += 4)
    {
        const u32 at = k << 5;
        const double f28 = high;
        const double f29 = M::mul(f28, m.load(0x53b98c));
        const double f30 = wide;
        const double f31 = M::mul(f30, m.load(0x53b994));
        gap = single(f31);
        const double f32 = M::add(f29, y0);
        const double f33 = f32;
        const double f34 = M::sub(f33, gap);
        const double f35 = M::add(f32, gap);
        m.store(at + 0x55d708, f34);
        m.store(at + 0x55d748, f35);
        m.word(at + 0x55d6e8, m.word(at + 0x55d708));
        m.store(at + 0x55d728, f35);
    }
    // their tops and bottoms
    const double f36 = wide;
    const double f37 = M::mul(f36, m.load(0x53b98c));
    const double f38 = wide;
    const double f39 = M::mul(f38, m.load(0x53b99c));
    const double f40 = wide;
    const double f41 = M::mul(f40, m.load(0x53b9a0));
    const double f42 = x0;
    const double f43 = M::add(f42, gap);
    const double f44 = wide;
    const double f45 = M::mul(f44, m.load(0x53b9a4));
    m.store(0x55d744, f43);
    const double f46 = wide;
    const double f47 = M::mul(f46, m.load(0x53b998));
    m.word(0x55d6e4, m.word(0x55d744));
    const double f48 = x0;
    const double f49 = M::add(f48, wide);
    const double f50 = M::sub(f49, gap);
    const double f51 = M::add(f37, x0);
    piece = single(f50);
    step = single(f47);
    const double f52 = M::add(f43, step);
    const double f53 = piece;
    word = asBits(float(piece));
    const double f54 = f51;
    m.word(0x55d7a4, word);
    m.word(0x55d784, word);
    const double f55 = M::sub(f54, gap);
    const double f56 = M::add(f51, gap);
    m.store(0x55d844, f55);
    m.store(0x55d824, f56);
    m.store(0x55d724, f52);
    const double f57 = m.load(0x55d844);
    const double f58 = M::sub(f53, step);
    const double f59 = m.load(0x55d824);
    m.store(0x55d7c4, f58);
    m.store(0x55d7e4, f57);
    m.store(0x55d804, f59);
    const double f60 = m.load(0x55d724);
    const double f61 = m.load(0x55d7c4);
    const double f62 = m.load(0x55d7e4);
    m.store(0x55d704, f60);
    const double f63 = m.load(0x55d804);
    m.store(0x55d764, f61);
    const double f64 = m.load(0x55d7e4);
    const double f65 = m.load(0x55d804);
    piece = single(f39);
    const double f66 = M::sub(f62, piece);
    const double f67 = M::sub(f63, piece);
    const double f68 = M::add(f64, piece);
    const double f69 = M::add(f65, piece);
    m.store(0x55d8c4, f66);
    m.store(0x55d8a4, f67);
    m.store(0x55d944, f68);
    m.store(0x55d924, f69);
    const double f70 = m.load(0x55d8c4);
    const double f71 = m.load(0x55d8a4);
    const double f72 = m.load(0x55d944);
    const double f73 = m.load(0x55d924);
    m.store(0x55d864, f70);
    m.store(0x55d884, f71);
    m.store(0x55d8e4, f72);
    m.store(0x55d904, f73);
    const double f74 = m.load(0x55d864);
    const double f75 = m.load(0x55d884);
    const double f76 = m.load(0x55d8e4);
    const double f77 = m.load(0x55d904);
    const double f78 = M::sub(f74, f41);
    const double f79 = M::sub(f75, f41);
    const double f80 = M::add(f76, f41);
    const double f81 = M::add(f41, f77);
    m.store(0x55d9c4, f78);
    m.store(0x55d9a4, f79);
    m.store(0x55da44, f80);
    m.store(0x55da24, f81);
    const double f82 = m.load(0x55d9c4);
    const double f83 = m.load(0x55d9a4);
    const double f84 = m.load(0x55da44);
    const double f85 = m.load(0x55da24);
    m.store(0x55d964, f82);
    m.store(0x55d984, f83);
    m.store(0x55d9e4, f84);
    m.store(0x55da04, f85);
    const double f86 = m.load(0x55d964);
    const double f87 = m.load(0x55d984);
    const double f88 = m.load(0x55d9e4);
    const double f89 = m.load(0x55da04);
    const double f90 = M::sub(f86, f45);
    const double f91 = M::sub(f87, f45);
    const double f92 = M::add(f88, f45);
    const double f93 = M::add(f45, f89);
    m.store(0x55dac4, f90);
    m.store(0x55daa4, f91);
    m.store(0x55db44, f92);
    m.store(0x55db24, f93);
    const double f94 = m.load(0x55dac4);
    const double f95 = m.load(0x55daa4);
    const double f96 = m.load(0x55db44);
    const double f97 = m.load(0x55db24);
    m.store(0x55da64, f94);
    m.store(0x55da84, f95);
    m.store(0x55dae4, f96);
    m.store(0x55db04, f97);
    for (u32 k = 0; k < 0x24; k += 4)
    {
        const u32 at = k << 5;
        const double f98 = wide;
        const double f99 = M::mul(f98, m.load(0x53b9a8));
        const double f100 = m.load(at + 0x55d6e4);
        const double f101 = m.load(at + 0x55d724);
        const double f102 = m.load(at + 0x55d6e8);
        const double f103 = m.load(at + 0x55d728);
        const double f104 = M::sub(f100, f99);
        const double f105 = M::add(f101, f99);
        const double f106 = M::sub(f102, f99);
        const double f107 = M::add(f99, f103);
        m.store(at + 0x55dbc4, f104);
        m.store(at + 0x55dba4, f105);
        m.store(at + 0x55db88, f106);
        m.store(at + 0x55dbc8, f107);
        const double f108 = m.load(at + 0x55dbc4);
        const double f109 = m.load(at + 0x55dba4);
        const double f110 = m.load(at + 0x55db88);
        const double f111 = m.load(at + 0x55dbc8);
        m.store(at + 0x55db64, f108);
        m.store(at + 0x55db84, f109);
        m.store(at + 0x55db68, f110);
        m.store(at + 0x55dba8, f111);
    }
    // the colours: the back and the frame's
    for (u32 k = 0; k < 0x24; ++k)
    {
        m.word((k << 5) + 0x55d6f4, 0xbf00ff00);
        m.word((k << 5) + 0x55db74, 0x9f307f30);
    }
    // the lit segments: the frame's edges beside each red, its own corners pink
    if (i32(lit) > 0)
    {
        struct Lit
        {
            u32 frame[8];
            u32 own[8];
        };
        static const Lit segments[4] = {
            { { 0x55d834, 0x55d814, 0x55d7f4, 0x55d854 }, { 0x55dcd4, 0x55dcb4, 0x55dc94, 0x55dc74 } },
            { { 0x55d8b4, 0x55d894, 0x55d874, 0x55d954, 0x55d934, 0x55d914, 0x55d8f4, 0x55d8d4 },
              { 0x55dd54, 0x55dd34, 0x55dd14, 0x55dcf4, 0x55ddd4, 0x55ddb4, 0x55dd94, 0x55dd74 } },
            { { 0x55d9b4, 0x55d994, 0x55d974, 0x55da54, 0x55da34, 0x55da14, 0x55d9f4, 0x55d9d4 },
              { 0x55de54, 0x55de34, 0x55de14, 0x55ddf4, 0x55ded4, 0x55deb4, 0x55de94, 0x55de74 } },
            { { 0x55dab4, 0x55da94, 0x55da74, 0x55db54, 0x55db34, 0x55db14, 0x55daf4, 0x55dad4 },
              { 0x55df54, 0x55df34, 0x55df14, 0x55def4, 0x55dfd4, 0x55dfb4, 0x55df94, 0x55df74 } },
        };
        for (u32 k = 0; k < 4; ++k)
        {
            if (k && i32(lit) <= i32(k))
                break;
            for (const u32 at : segments[k].frame)
                if (at)
                    m.word(at, 0xffff0000);
            for (const u32 at : segments[k].own)
                if (at)
                    m.word(at, 0xccff5050);
        }
    }
    state(1, 0);
    mesh(3, 0x55e284);
    state(1, m.word(0x76da48));
    mesh(9, 0x55e164);
    if (i32(lit) > -1)
    {
        state(0x68, 1);
        state(1, m.word(0x8b4844));
        mesh(9, 0x55e1f4);
        state(0x68, 0);
    }
    return stateAnswer;
}

}

/* 0x4800a0: the dark band behind player eax's HUD in split screen (with
 * bit 4 of the player's view, 0x422bd0; otherwise 0x4808b0 takes it
 * away): from the top of its half down past every element on the screen
 * (0x47bc20; 0..9 and the racer's or the cop's 10..22) that reaches into it
 * within a gap (4:3, a port) of twice the border plus [0x7cdb64]; cut into
 * rectangles around element 3, element 1 (when their layouts are kinds 2, 3
 * and 4, 2, or [0x559264]) and the rear-view mirror (0x422aa0, its pixel
 * rectangle at [0x791a90], truncated by 0x4dfd56), none at all when two of
 * them overlap.  A new count of rectangles at 0x700240 rebuilds them
 * (0x4808b0, 0x49bd30 from [0x791a88]); each is a quad at [0x791ac0]
 * (0x380 bytes a player) shaded down the band by [0x53b508], [0x53b50c]. */
namespace
{

/* 0x4800a0's work for the player `player`; its result, which a caller reads: 0x4808b0's when there is no band, else
 * the last quad's address. */
u32 hudBandOf(App* app, u32 player)
{
    const Memory m{app};
    /* The frame as the code has it (six pushes, then 0xf0 bytes, frameBase 0x82 under them), in the arena: its
     * vertices go to the driver and the clipper by address. */
    const arena::Locals frame(app, 24 + 0xf0);
    const u32 frameBase = frame.address() + 0xf0 - 0x82;
    // no band: 0x4808b0 for the player
    auto none = [&]() { return wordCall<frontend::hudlayout::unqueueViewQuads>(app, player); };
    auto lt = [](u32 a, u32 b) { return i32(a) < i32(b); };
    auto le = [](u32 a, u32 b) { return i32(a) <= i32(b); };
    /* The cuts: x0, x1, y0, y1 of rectangle k, the code's four arrays of seven on the frame, one
     * after the other (a count past seven runs on into the next, as the code's does). */
    auto X0 = [&](u32 k) { return frameBase - 0x6e + 4 * k; };
    auto X1 = [&](u32 k) { return frameBase - 0x36 + 4 * k; };
    auto Y0 = [&](u32 k) { return frameBase - 0x52 + 4 * k; };
    auto Y1 = [&](u32 k) { return frameBase - 0x1a + 4 * k; };
    const u32 quads = m.word(0x791ac0) + player * 0x380;
    const u32 row = player + (gameSettings(app).playMode == 1 ? 1u : 0u);
    const u32 cameraView = wordCall<carstate::targetOfCamera>(app, player);
    const u32 view = cameraView;
    const u32 cop = (m.byte(view + 0x200) & 0x20) ? 1 : 0;
    const u32 rects = player * 0x170 + kHudRects;
    const u32 three = rects + 0x30, one = rects + 0x10;  // elements 3 and 1
    if (!(m.byte(view + 0x200) & 4))
        return none();
    // the band's top: the screen's or its lower half's
    u32 top = 0;
    if (row == 2)
    {
        const u32 height = m.word(0x7cdacc);
        top = u32(i32(height - u32(i32(height) >> 31)) >> 1);
    }
    // its bottom: past every element reaching into it
    u32 bottom = top;
    for (u32 element = 0; lt(element, 0x17); ++element)
    {
        const u32 isText = wordCall<frontend::renderhud::kindIsText>(app, element);
        if (!isText)
            continue;
        // 0..9, and the racer's 10..17 or the cop's 18..22
        if (!(lt(element, 10) || (!cop && lt(element, 0x12)) || (cop && !lt(element, 0x12))))
            continue;
        const u32 reach = (element << 4) + player * 0x170 + 0x749764;
        if (le(m.word(reach), bottom))
            continue;
        const u32 i = hudBorder(app, 0x53b500, 0x53b504);
        if (le(m.word(reach), top + m.word(0x7cdb64) + (i + i)))
            bottom = m.word(reach);
    }
    if (bottom == top)
        return none();
    // element 3 in the band (its layout kind 2 or 3, or [0x559264])
    const u32 layout = row * kHudRowBytes + cop * kHudLayoutBytes;
    const u32 form3 = gameSettings(app).hudAt(layout).tachometerForm;
    const bool threeIn = (form3 == 2 || form3 == 3 || m.word(0x559264)) && lt(top, m.word(three + 0xc))
                         && !le(bottom, m.word(three + 4));
    // element 1 in the band (kind 4 or 2, or [0x559264])
    const u32 form1 = gameSettings(app).hudAt(layout).speedometerForm;
    const bool oneIn = (form1 == 4 || form1 == 2 || m.word(0x559264)) && !le(m.word(one + 0xc), top)
                       && lt(m.word(one + 4), bottom);
    // the mirror in the band (the top view, its layout's rear view or [0x559264], 0x422aa0)
    bool mirrorIn = false;
    if (row == 0 && (gameSettings(app).hudAt(cop * kHudLayoutBytes).rearView || m.word(0x559264)))
    {
        const bool inside = carstate::insideView(app, 0);
        if (inside)
        {
            const u32 mirror = m.word(0x791a90);
            if (fcomBelow(double(i32(top)), m.load(mirror + 0x244)))
                mirrorIn = fcomAbove(double(i32(bottom)), m.load(mirror + 4));
        }
    }
    // which of them overlap across: 3 and 1, 3 and the mirror, 1 and the mirror
    auto across = [&](u32 a0, u32 a1, u32 b0, u32 b1) {
        if (!le(a0, b0) && lt(a0, b1))
            return true;
        return !le(a1, b0) && lt(a1, b1);
    };
    // against the mirror's floats: the left edge inside (as a float), then the right
    auto acrossMirror = [&](u32 element) {
        const double left = single(double(i32(m.word(element))));
        u32 mirror = m.word(0x791a90);
        if (fcomAbove(left, m.load(mirror)) && fcomBelow(left, m.load(mirror + 0x140)))
            return true;
        const double edge = double(i32(m.word(element + 8)));
        mirror = m.word(0x791a90);
        return fcomAbove(edge, m.load(mirror)) && fcomBelow(single(edge), m.load(mirror + 0x140));
    };
    const bool threeOne = across(m.word(three), m.word(three + 8), m.word(one), m.word(one + 8));
    const bool threeMirror = acrossMirror(three);
    const bool oneMirror = acrossMirror(one);
    if ((threeIn && oneIn && threeOne) || (threeIn && mirrorIn && threeMirror) || (oneIn && mirrorIn && oneMirror))
        return none();
    // the band whole, then cut around element 3
    u32 count = 1;
    m.word(X0(0), 0);
    m.word(X1(0), m.word(0x7cdac8));
    m.word(Y0(0), top);
    m.word(Y1(0), bottom);
    if (threeIn)
    {
        const u32 right = m.word(X1(0));
        if (!le(m.word(three), 0) && !le(right, m.word(three + 8)))
        {
            // across the band's middle: left and right of it
            m.word(X1(1), right);
            m.word(X1(0), m.word(three));
            m.word(X0(1), m.word(three + 8));
            m.word(Y0(1), top);
            m.word(Y1(1), bottom);
            count = 2;
        }
        else if (m.word(0x7cdac8) == m.word(three + 8))
            m.word(X1(0), m.word(three));
        else if (!m.word(three))
            m.word(X0(0), m.word(three + 8));
        // below or above it, the rest of the band beside it
        if (!le(bottom, m.word(three + 4)))
        {
            const u32 k = count;
            if (!le(m.word(three + 4), top))
            {
                m.word(X0(k), m.word(three));
                m.word(X1(k), m.word(three + 8));
                m.word(Y0(k), top);
                ++count;
                m.word(Y1(k), m.word(three + 4));
            }
            else if (lt(m.word(three + 0xc), bottom))
            {
                m.word(X0(k), m.word(three));
                m.word(X1(k), m.word(three + 8));
                m.word(Y0(k), m.word(three + 0xc));
                ++count;
                m.word(Y1(k), bottom);
            }
        }
    }
    /* Cut every rectangle so far around [x0, x1] (element 1's or the mirror's), then the band
     * below or above it: a rectangle it lies inside split in two, one it covers an end of cut
     * short there. */
    auto cutAround = [&](u32 x0, u32 x1) {
        for (u32 j = 0; lt(j, count); ++j)
        {
            if (!le(x0, m.word(X0(j))) && lt(x1, m.word(X1(j))))
            {
                const u32 k = count;
                m.word(X1(k), m.word(X1(j)));
                m.word(X0(k), x1);
                m.word(Y0(k), top);
                m.word(Y1(k), bottom);
                ++count;
                m.word(X1(j), x0);
                continue;
            }
            if (!le(x0, m.word(X0(j))) && lt(x0, m.word(X1(j))) && le(m.word(X1(j)), x1))
            {
                m.word(X1(j), x0);
                continue;
            }
            if (!le(x1, m.word(X0(j))) && !(!lt(x1, m.word(X1(j))) || !le(x0, m.word(X0(j)))))
                m.word(X0(j), x1);
        }
    };
    if (oneIn)
    {
        // element 1's edges read afresh at each use: a cut may lie over them
        for (u32 j = 0; lt(j, count); ++j)
        {
            if (!le(m.word(one), m.word(X0(j))) && lt(m.word(one + 8), m.word(X1(j))))
            {
                const u32 k = count;
                m.word(X1(k), m.word(X1(j)));
                m.word(X0(k), m.word(one + 8));
                m.word(Y0(k), top);
                m.word(Y1(k), bottom);
                ++count;
                m.word(X1(j), m.word(one));
                continue;
            }
            const u32 x0 = m.word(one);
            if (!le(x0, m.word(X0(j))) && lt(x0, m.word(X1(j))) && le(m.word(X1(j)), m.word(one + 8)))
            {
                m.word(X1(j), m.word(one));
                continue;
            }
            const u32 x1 = m.word(one + 8);
            if (!le(x1, m.word(X0(j))) && lt(x1, m.word(X1(j))) && le(m.word(one), m.word(X0(j))))
                m.word(X0(j), m.word(one + 8));
        }
        const u32 k = count;
        if (lt(m.word(one + 4), bottom))
        {
            if (!le(m.word(one + 4), top))
            {
                m.word(X0(k), m.word(one));
                m.word(X1(k), m.word(one + 8));
                m.word(Y0(k), top);
                const u32 y1 = m.word(one + 4);
                ++count;
                m.word(Y1(k), y1);
            }
            else if (!le(bottom, m.word(one + 0xc)))
            {
                m.word(X0(k), m.word(one));
                m.word(X1(k), m.word(one + 8));
                const u32 y0 = m.word(one + 0xc);
                ++count;
                m.word(Y0(k), y0);
                m.word(Y1(k), bottom);
            }
        }
    }
    if (mirrorIn)
    {
        // the mirror's pixel rectangle: x0, x1, y0, y1 through __CHP and fistp
        // (all four loaded first, the code's fxch's choosing which is chopped and stored next)
        const u32 mirror = m.word(0x791a90);
        const double corners[4] = {m.load(mirror), m.load(mirror + 0x140), m.load(mirror + 4), m.load(mirror + 0x244)};
        u32 whole[4];
        for (int i = 0; i < 4; ++i)
        {
            const nfs::Float chop = chopped(app, nfs::Float(corners[i]));
            whole[i] = u32(fp::toInteger<nfs::s32>(double(chop)));
        }
        cutAround(whole[0], whole[1]);
        const u32 k = count;
        if (lt(whole[2], bottom))
        {
            if (!le(whole[2], top))
            {
                m.word(X0(k), whole[0]);
                ++count;
                m.word(X1(k), whole[1]);
                m.word(Y0(k), top);
                m.word(Y1(k), whole[2]);
            }
            else if (!le(bottom, whole[3]))
            {
                m.word(X0(k), whole[0]);
                ++count;
                m.word(X1(k), whole[1]);
                m.word(Y1(k), bottom);
                m.word(Y0(k), whole[3]);
            }
        }
    }
    // a new count: the quads rebuilt
    if (count != m.word(player * 4 + 0x700240))
    {
        wordCall<frontend::hudlayout::unqueueViewQuads>(app, player);
        m.word(player * 4 + 0x700240, count);
        u32 at = m.word(0x791a88) + player * 28;
        for (u32 n = count; n--;)
        {
            wordCall<port::text::quadQueued>(app, 0x749a38, at, at + 1, at + 2, at + 3);
            at += 4;
        }
    }
    // the quads: corners from the cuts, shaded down the band
    u32 lastQuad = 0;
    for (u32 k = 0; lt(k, m.word(player * 4 + 0x700240)); ++k)
    {
        const u32 q = (k << 7) + quads;
        const double y0 = fild32(m, Y0(k));
        m.store(q + 0x24, y0);
        m.store(q + 4, y0);
        const double y1 = fild32(m, Y1(k));
        m.store(q + 0x64, y1);
        m.store(q + 0x44, y1);
        const double x0 = fild32(m, X0(k));
        m.store(q + 0x60, x0);
        m.store(q, x0);
        const double x1 = fild32(m, X1(k));
        m.word(q + 0x78, 0x3f7b0000);
        m.word(q + 0x58, 0x3f7b8000);
        m.store(q + 0x40, x1);
        const double s0 = m.load(q + 0x78);
        const double s1 = m.load(q + 0x58);
        m.store(q + 0x20, x1);
        m.store(q + 0x18, s0);
        m.store(q + 0x38, s1);
        if (top == m.word(Y0(k)) && m.word(Y1(k)) == bottom)
        {
            m.word(q + 0x3c, 0x3f440000);
            m.word(q + 0x7c, 0x3f630000);
            const double t1 = m.load(q + 0x7c);
            m.word(q + 0x1c, m.word(q + 0x3c));
            m.store(q + 0x5c, t1);
        }
        else
        {
            const double bandBottom = double(i32(bottom));
            const double span = M::sub(bandBottom, double(i32(top)));
            const double from = fild32(m, Y0(k));
            const double step = M::div(m.load(0x53b508), span);
            const double down = M::mul(from, step);
            const double past = M::mul(bandBottom, step);
            const double base = M::sub(m.load(0x53b50c), past);
            const double t0 = M::add(down, base);
            m.store(q + 0x3c, t0);
            m.store(q + 0x1c, t0);
            const double t1 = M::add(base, M::mul(step, fild32(m, Y1(k))));
            m.store(q + 0x7c, t1);
            m.store(q + 0x5c, t1);
        }
        lastQuad = q;
    }
    // (the loop runs at least once: the count is one or more)
    return lastQuad;
}

}

/* 0x482b00: the HUD of the player in the record at eax (+4 the player): the
 * frame's whole sequence -- 0x4beb80's clip rectangle, the cockpit, the
 * wrong-way warning, the standings or the speeders' table, the map, the band
 * behind the HUD in split screen, the lap and race clocks, the position, the
 * laps, the gauges by the layout's kinds, the
 * speedometer and gear, the name of the car ahead, the rear-view mirror's
 * band, the replay bar -- each callee handed the registers and the words its
 * code reads; only the pit's message while the player's car is in the pit
 * (+0x9a4), nothing before frame 0x140 or for a driver of kind 0x10. */
namespace
{

// 0x482b00's work for the record `record` (+4 the player).
void hudOf(App* app, u32 record)
{
    const Memory m{app};
    /* The frame as the code has it (six pushes, then 0x5c bytes), in the arena: the
     * HUD's callees (hudelements's draw functions) are handed its words, and it keeps the code's scalars. */
    const arena::Locals frame(app, 24 + 0x5c);
    const u32 frameBase = frame.address() + 0x5c;
    auto lt = [](u32 a, u32 b) { return i32(a) < i32(b); };
    auto le = [](u32 a, u32 b) { return i32(a) <= i32(b); };
    // the player at [esi+4], read where the code reads it
    auto player = [&]() { return m.word(record + 4); };
    // player * 23, as lea, sub, shl 3, sub leave it
    auto times23 = [](u32 v) { return ((v * 4 - v) << 3) - v; };
    /* The player's word at `base` of a table of a word an element (23 a player), and the address `base` in one of a
     * rectangle an element (16 bytes, 0x170 a player) and the word there. */
    auto element = [&](u32 base) { return m.word(times23(player()) * 4 + base); };
    auto rectAt = [&](u32 base) { return (times23(player()) << 4) + base; };
    auto rect = [&](u32 base) { return m.word(rectAt(base)); };
    // the layout of the player's row ([frameBase-0xc]) in its form ([frameBase-4], the cop's)
    auto layout = [&]() -> auto& { return gameSettings(app).hudAt(m.word(frameBase - 0xc) * 0x348 + m.word(frameBase - 4) * 0x1a4); };
    // a value through 0x4dfd56, and fistp [frameBase-0x40]
    auto truncate = [&](double value) {
        const double whole = chopOf(app, value);
        m.word(frameBase - 0x40, u32(fp::toInteger<nfs::s32>(whole)));
    };
    const u32 playerCar = wordCall<carstate::targetOfCamera>(app, player());
    const u32 car = playerCar;
    const u32 secondCar = wordCall<carstate::targetOfCamera>(app, 1u);
    m.word(frameBase - 0x34, secondCar);
    m.word(frameBase - 4, (m.byte(car + 0x200) & 0x20) ? 1u : 0u);  // the cop's
    m.word(frameBase - 0x3c, (m.byte(m.word(frameBase - 0x34) + 0x200) & 0x20) ? 1u : 0u);
    // the layout's row: the player's, one on in split screen
    const u32 row = player() + (gameSettings(app).playMode == 1 ? 1u : 0u);
    // the driver's kind: at the player's word at 0x5e10b8, else at its word at 0x5e10b0, else none
    const u32 kindAt = m.word((player() << 2) + 0x5e10b8);
    m.word(frameBase - 0xc, row);
    u32 kind = 0;
    if (kindAt)
        kind = m.word(kindAt);
    else
    {
        const u32 other = m.word((player() << 2) + 0x5e10b0);
        kind = other ? m.word(other) : 0;
    }
    if (kind == 0x10 || lt(m.word(0x7d3684), 0x140))
        return;
    if (!m.word(0x7a3d10) && m.word(0x559264))
    {
        // the grid's highlight off in both views, then view 0's pane set again
        m.word(0x559264, 0);
        wordCall<frontend::hudlayout::setGridHighlight>(app, 0xffffffffu, 0u, 0u);
        wordCall<frontend::hudlayout::setGridHighlight>(app, 0xffffffffu, 1u, 0u);
        port::hud::hudPaneSetOf(app, 0u);
    }
    if (m.word(car + 0x9a4))
    {
        // in the pit: its message only, for the racer with [0x7a3d10] clear
        if (m.word(frameBase - 4) || m.word(0x7a3d10))
            return;
        const u32 tickets = m.word(car + 0x2c8);
        const u32 line = le(u32(gameSettings(app).pursuitOutCount - 1), tickets) ? 0x1a7u : 0x1a6u;
        /* 0x4d1850 (edx the tickets, as the code has it), then 0x482940 for the player, the line (its result,
         * which the code returns). */
        const u32 message = u32(wordCall<port::text::lineText>(app, line, tickets));
        wordCall<graphics::messageBoxDrawn>(app, player(), message);
        return;
    }
    // the screen's rectangle (0x4beb80): left, top, width and height
    std::int32_t viewLeft = 0, viewTop = 0, viewWidth = 0, viewHeight = 0;
    port::text::host::viewport(app, viewLeft, viewTop, viewWidth, viewHeight);
    // the cop's arrests in a pursuit (kind 7) for game mode 3: the mark of the record's (0x47d580) on the row's car
    if (gameSettings(app).raceType == 3 && m.word(frameBase - 4))
    {
        for (u32 i = 0; lt(i, m.word(0x5efda0)); ++i)
        {
            if (!m.word(i * 4 + 0x725238))
                continue;
            const u32 seat = player();
            const u32 seatOffset = (seat * 4 + seat) << 6;
            const u32 rowTimes5 = i * 4 + i;
            if (m.word(seatOffset + rowTimes5 * 8 + 0x725278) == 7)
            {
                const u32 screenWidth = u32(viewWidth);
                wordCall<frontend::renderhud::drawPursuitMark>(app, record, i, screenWidth);
                break;
            }
        }
    }
    wordCall<cockpitOf>(app);
    /* The frame's end: the replay bar's lit quads (0x482880) in a replay with the pointer on, then the fonts drawn
     * (0x4d1340), but in the top half of split screen.  The replay's camera and speed are always inside the bar's
     * ranges (0..8, 0..3: every writer keeps them there), so the quads it falls back to past them are not used. */
    auto finish = [&]() {
        if (!m.word(0x7a3d10) && m.word(frameBase - 0xc) != 1 && gameSettings(app).replayMode == 2 && m.word(0x55fe3c))
            wordCall<frontend::hudlayout::drawReplayBar>(app);
        if (m.word(frameBase - 0xc) != 1)
            wordCall<port::text::fontsDrawn>(app);
    };
    // the speeders' table (the cop's): 0x481c50, then its rows (0x48a660)
    auto copTable = [&]() {
        wordCall<hudTableOf>(app, player());
        wordCall<port::hud::labelRowsOf>(app, player(), m.word(0x791b4c), rect(0x749898), rect(0x7498a0),
                                         m.word(player() * 4 + 0x724780));
    };
    // the racers' standings: their gaps from the car (0x47ee80), 0x481c50, then the rows (0x48ae70)
    auto standings = [&]() {
        wordCall<frontend::renderhud::prepareStandings>(app, car);
        wordCall<hudTableOf>(app, player());
        wordCall<port::hud::standingsOf>(app, m.word(0x791b4c), rect(0x749828), m.word(player() * 4 + 0x724780),
                                         player());
    };
    // the map and the band behind the HUD (layout +0x6fbc70)
    auto map = [&]() {
        wordCall<port::hud::mapPointsOf>(app, player(), car);
        const u32 paneIsSmall = wordCall<frontend::hudlayout::mapPaneIsSmall>(app, player());
        if (!paneIsSmall || gameSettings(app).playMode == 1)
            return;
        wordCall<frontend::renderhud::queueEightQuads>(app, (player() << 5) + m.word(0x791b48));
        wordCall<frontend::hudlayout::unqueueViewQuads>(app, player());
        wordCall<port::text::quadsFlushed>(app, 0x749a38u);
        wordCall<hudBandOf>(app, player());
        wordCall<frontend::renderhud::unqueueEightQuads>(app, (player() << 5) + m.word(0x791b48));
    };
    // the 2D layers drawn: 0x725748, the lines, 0x76da48, 0x749a38 (each test of bit 2 of [0x7a3a58] finds it clear),
    // then the fonts
    auto layers = [&]() {
        wordCall<port::text::quadsFlushed>(app, 0x725748u);
        wordCall<frontend::hudelements::flushLines>(app);
        wordCall<port::text::quadsFlushed>(app, 0x76da48u);
        wordCall<port::text::quadsFlushed>(app, 0x749a38u);
        wordCall<port::text::fontsDrawn>(app);
    };
    // the wrong-way warning: +0x998 in 0x40..0xbf, blinking past 0x94
    if (!m.word(0x7a3d10) && !m.word(frameBase - 4))
    {
        const u32 wrong = m.word(car + 0x998);
        if (!lt(wrong, 0x40) && lt(wrong, 0xc0))
        {
            const bool red = lt(wrong, 0x94) && lt(wrong & 0x1f, 0x10);
            const u32 left = rect(0x749848);
            // line 0x151 (edx the left edge, as the code has it), drawn aligned
            const u32 warning = u32(wordCall<port::text::lineText>(app, 0x151u, left));
            wordCall<port::hud::textAlignedOf>(app, warning, m.word(0x791b3c), red ? 0x9fff0000u : 0x9ffafa00u, left,
                                               rect(0x749850), rect(0x74984c), 4u);
        }
    }
    // without the full HUD: the layout shown, but neither bit 2 of the car's +0x200 nor bit 0 of [0x55eb30], and with
    // [0x791b1c] clear not in a replay
    bool compact = false;
    if (!m.word(0x7a3d10))
    {
        if (layout().shown && !(m.byte(car + 0x200) & 4) && !(m.byte(0x55eb30) & 1))
            compact = m.word(0x791b1c) || gameSettings(app).replayMode != 2;
    }
    if (compact)
    {
        // the quad at [0x791acc] off the queue (0x49bdc0), the eight at [0x791ac8] out of it; the tables, the map,
        // the layers
        const u32 quad = m.word(0x791acc) + (player() << 2);
        wordCall<port::text::quadUnqueued>(app, 0x749a38u, quad, quad + 1, quad + 2, quad + 3);
        const u32 rowAt = m.word(frameBase - 0xc) * 0x348;
        const u32 first = (player() << 5) + m.word(0x791ac8);
        const u32 cop = m.word(frameBase - 4);
        wordCall<frontend::renderhud::unqueueEightQuads>(app, first);
        const u32 opponents = gameSettings(app).hudAt(rowAt + cop * 0x1a4).opponentList;
        if (opponents)
        {
            if (cop)
                copTable();
            else if (!le(m.word(0x5efda0), 1))
                standings();
        }
        if (layout().mapStyle)
            map();
        layers();
        finish();
        return;
    }
    // the full HUD
    if (m.word(0x7a3d10))
    {
        finish();
        return;
    }
    if (!layout().shown || (!m.word(0x791b1c) && gameSettings(app).replayMode == 2)
        || (!(m.byte(car + 0x200) & 4) && !(m.byte(0x55eb30) & 1)))
    {
        finish();
        return;
    }
    m.word(frameBase - 0x14, 0x7fffffff);  // the best lap
    m.word(frameBase - 0x18, m.word(0x791acc) + (player() << 2));  // the HUD's quads
    const u32 placeOfCar = wordCall<frontend::raceloop::placeOf>(app, car);
    m.word(0x725234, placeOfCar);
    // the car the HUD follows: none for the cop, else the leader or the one ahead
    if (m.word(frameBase - 4))
        m.word(0x725210, 0);
    else
    {
        bool call = true;
        u32 followedPlace = placeOfCar;
        if (m.word(player() * 4 + 0x79c4a0))
        {
            if (!lt(followedPlace, gameSettings(app).entryCount))
            {
                followedPlace = 0;
                call = false;
            }
            else
                followedPlace += 2;
        }
        u32 followedCar = 0;
        if (call)
        {
            const u32 inPlace = wordCall<frontend::raceloop::carInPlace>(app, followedPlace);
            followedCar = inPlace;
        }
        m.word(0x725210, call ? followedCar : followedPlace);
        if (car == m.word(0x725210))
            m.word(0x725210, 0);
    }
    // the best lap among the car's laps, for lap layouts 2 and 3
    const u32 splitForm = layout().splitTimeForm;
    if (splitForm == 2 || splitForm == 3)
    {
        for (u32 lap = 0; lt(lap, m.word(car + 0x234)); ++lap)
        {
            const u32 time = m.word(lap * 4 + car + 0x240);
            if (lt(time, m.word(frameBase - 0x14)))
                m.word(frameBase - 0x14, time);
        }
    }
    // the lap clock: [0x72522c], and [0x725218] its blinking
    if (lt(m.word(0x7d3684), 0x200))
    {
        m.word(0x725218, 0);
        m.word(0x72522c, 0);
    }
    else
    {
        bool lastLap = false;
        if (m.word(car + 0x234))
        {
            if (lt(m.word(0x7d3684) - m.word(car + 0x238), 0xc0))
                lastLap = true;
            else if (m.byte(car + 0x200) & 1)
                lastLap = m.word(car + 0x2c4) == 3;
        }
        if (lastLap)
        {
            m.word(0x72522c, m.word(car + m.word(car + 0x234) * 4 + 0x23c));
            bool blink = false;
            if (layout().splitTimeForm == 3)
                blink = !lt(gameSettings(app).recordsHolder, m.word(0x72522c));
            if (!blink && layout().splitTimeForm == 2)
                blink = !lt(m.word(frameBase - 0x14), m.word(0x72522c));
            m.word(0x725218, blink ? 1u : 0u);
        }
        else
        {
            m.word(0x725218, 0);
            m.word(0x72522c, m.word(0x7d3684) - m.word(car + 0x238));
        }
    }
    // the lap the car is on, at most the race's laps; the last lap's flash: [0x72521c]
    u32 lap = m.word(car + 0x234) + 1;
    if (!le(lap, gameSettings(app).laps))
        lap = gameSettings(app).laps;
    const bool flash = lt(m.word(0x7d3684) - m.word(car + 0x238), 0x140) && lap == gameSettings(app).laps;
    m.word(0x72521c, flash ? 1u : 0u);
    // the text colour [frameBase-8]: grey, or blinking red and white for the wrong way
    if (m.word(frameBase - 4) || lt(m.word(car + 0x998), 0x94))
        m.word(frameBase - 8, 0xffa0a0a0);
    else
        m.word(frameBase - 8, lt(m.word(car + 0x998) & 0x1f, 0x10) ? 0x9fff0000u : 0x9ffafa00u);
    wordCall<frontend::renderhud::turnMatrixToRoad>(app, car);
    setTextScale(app, m.word(0x791b3c));
    if (m.word(frameBase - 4))
    {
        // the cop's arrests (element 8): the car's of those to win
        m.word(frameBase - 0x40, player());
        wordCall<frontend::hudelements::drawRatio>(app, m.word(car + 0x2cc), gameSettings(app).pursuitWinCount, m.word(0x791b3c), m.word(frameBase - 8), rect(0x749888), rect(0x749890), rect(0x74988c), element(0x7256dc));
    }
    // the lap clock (element 5)
    wordCall<frontend::hudelements::drawTime>(app, m.word(0x72522c), m.word(0x791b3c), m.word(frameBase - 8), rect(0x7497a8), rect(0x7497b0), rect(0x7497ac), element(0x7256a4));
    // the percentage done (element 7) after frame 0x200, and the count beside it
    if (gameSettings(app).raceOptionCones && !le(m.word(0x7d3684), 0x200))
    {
        u32 percent = 100;
        const u32 parts = m.word(car + 0x2dc) + m.word(car + 0x2e0);
        if (parts)
        {
            const u32 done = m.word(car + 0x2dc);
            percent = idiv((done + ((done * 4 - done) << 3)) << 2, parts).quotient;
        }
        m.word(frameBase - 0x40, player());
        wordCall<frontend::hudelements::drawPercentAndCount>(app, percent, m.word(car + 0x2d8), m.word(0x791b3c), m.word(frameBase - 8), rect(0x7497c8), rect(0x7497d0), rect(0x7497cc), element(0x7256ac));
    }
    // the laps (element 4): the lap the car is on, the cop's the lowest any car not out (+0x2c4 4) is on
    u32 shownLap = lap;
    if (m.word(frameBase - 4))
    {
        shownLap = gameSettings(app).laps;
        for (u32 i = 0; lt(i, m.word(0x5efda0)); ++i)
        {
            const u32 other = m.word(i * 4 + 0x5efc48);
            m.word(frameBase - 0x30, m.word(other + 0x234) + 1);
            if (!le(shownLap, m.word(frameBase - 0x30)) && m.word(other + 0x2c4) != 4)
                shownLap = m.word(frameBase - 0x30);
        }
    }
    m.store(frameBase - 0x38, fild32(m, rectAt(0x74979c)));
    // (the last lap's flash hides them by bit 4 of the clock)
    if (!m.word(0x72521c) || !(m.byte(0x7d3684) & 0x10))
    {
        const u32 alignment = element(0x7256a0);
        truncate(m.load(frameBase - 0x38));
        wordCall<frontend::hudelements::drawLaps>(app, shownLap, gameSettings(app).laps, m.word(0x791b3c), m.word(frameBase - 8), rect(0x749798), rect(0x7497a0), m.word(frameBase - 0x40), alignment);
    }
    // the position (element 14), for the racer with [0x725234]: among 0x4cdee0's count, the language's letters
    // (0x48a3a0, at [0x791b54] for them) in English
    if (!m.word(frameBase - 4) && m.word(0x725234))
    {
        const bool small = gameSettings(app).language != 0;
        const u32 racers = wordCall<frontend::raceloop::racerCount>(app);
        const u32 among = racers;
        if (small)
        {
            wordCall<frontend::hudelements::drawPlaceAmong>(app, m.word(0x725234), among, m.word(0x791b3c), m.word(frameBase - 8), rect(0x7497f8), rect(0x749800), rect(0x7497fc), element(0x7256b8));
        }
        else
            wordCall<port::hud::rankTextOf>(app, m.word(0x725234), among, m.word(0x791b54), m.word(0x791b3c),
                                            m.word(frameBase - 8), rect(0x7497f8), rect(0x749800), rect(0x7497fc),
                                            element(0x7256b8));
    }
    // the race-mode meter (game mode 3, the racer): 0x48c0e0 lit by the nearest cop's gap (0x4013b0), the chase
    // raised to its level (0x418990)
    if (gameSettings(app).raceType == 3 && !m.word(frameBase - 4))
    {
        const u32 copGap = u32(wordCall<airace::nearestCopGapOf>(app, car));
        u32 lit = 4 - idiv(copGap - 0xf, 10).quotient;
        if (i32(lit) < 0)
            lit = 0;
        else if (!le(lit, 4))
            lit = 4;
        bool off = lt(m.word(0x7d3684), 0x200);
        if (!off)
        {
            off = (m.byte(car + 0x200) & 1) && m.word(car + 0x2c4) == 3;
            if (!off)
                off = (m.byte(car + 0x200) & 1) && m.word(car + 0x2c4) == 4;
        }
        if (off)
            lit = 0xffffffff;
        else if (lit != 0xffffffff)
            wordCall<render::chaseLevelRaised>(app, lit, player());
        // x, y and the width in edx, ebx and ecx; the height, the lit count and the corners' colour pushed
        const u32 at = rectAt(0);
        wordCall<segmentMeterOf>(app, m.word(at + 0x749858), m.word(at + 0x74985c), m.word(at + 0x749860) - m.word(at + 0x749858), m.word(at + 0x749864) - m.word(at + 0x74985c), lit, 0xff151f1f);
    }
    // the opponents' count (element 2 of the racer's, game mode 3): the car's tickets of those that take it out
    if (gameSettings(app).raceType == 3 && !m.word(frameBase - 4))
    {
        wordCall<frontend::hudelements::drawRatio>(app, m.word(car + 0x2c8), gameSettings(app).pursuitOutCount, m.word(0x791b3c), m.word(frameBase - 8), rect(0x749838), rect(0x749840), rect(0x74983c), element(0x7256c8));
    }
    // the tables (layout +0x6fbc58): the cop's speeders, else the racers' standings past one car
    if (layout().opponentList)
    {
        if (m.word(frameBase - 4))
            copTable();
        else if (!le(m.word(0x5efda0), 1))
            standings();
    }
    if (m.word(frameBase - 4))
        wordCall<frontend::renderhud::updateCopMarkers>(app, player(), car);
    if (layout().mapStyle)
        map();
    // the rev counter by its kind (layout +0x6fbc6c): 1 the digital one, else the dial
    const u32 tachometer = layout().tachometerForm;
    if (tachometer == 1)
    {
        // the revs (+0x590) as a time, red past five sixths of the limit, at the rectangle's x and y chopped
        const u32 at = rectAt(0);
        const double x = fild32(m, at + 0x749780);
        const double y = fild32(m, at + 0x74977c);
        const u32 limit = m.word(m.word(car + 0x528) + 0x1c4);
        const u32 high = idiv(limit + limit * 4, 6).quotient;
        m.store(frameBase - 0x20, y);
        const u32 revs = m.word(car + 0x590);
        m.store(frameBase - 0x24, x);
        const bool redline = lt(high, revs);
        // both through 0x4dfd56: y first, then x (both loaded first)
        const double yValue = m.load(frameBase - 0x20), xValue = m.load(frameBase - 0x24);
        truncate(yValue);
        const u32 top = m.word(frameBase - 0x40);
        truncate(xValue);
        const u32 time = redline ? revs : m.word(car + 0x590);
        wordCall<port::hud::timeTextOf>(app, time, m.word(0x791b50), m.word(0x791b54), redline ? 0xffa01010u : m.word(frameBase - 8), m.word(frameBase - 0x40), top);
    }
    else if (tachometer)
    {
        // the dial: the player's, the revs of the limit, the needle's colour -1
        wordCall<port::hud::indicatorQuadOf>(app, player(), m.word(car + 0x590), m.word(m.word(car + 0x528) + 0x1c4), 0xffffffffu);
    }
    /* |speed| to `at`: fldz; fcomp; fnstsw ax; sahf; jb: the float as it is above 0, else fchs (the status word the
     * code leaves in ax nothing reads). */
    auto speed = [&](u32 at) {
        if (fp::compare(0.0, m.load(car + 0x4f4)) & 0x100)
            m.word(at, m.word(car + 0x4f4));
        else
            m.store(at, -m.load(car + 0x4f4));
    };
    // the speedometer by its kind (layout +0x6fbc68): 4 and 2 digital, 3 and 1 the dial
    const u32 speedometer = layout().speedometerForm;
    if (speedometer == 4 || speedometer == 2)
    {
        // the player's indicator at the speed's angle, its colour -1
        speed(frameBase - 0x2c);
        wordCall<port::hud::indicatorGeometryOf>(app, player(), m.word(frameBase - 0x2c), 0xffffffff);
    }
    else if (speedometer == 3 || speedometer == 1)
    {
        /* The speed as a percentage, the first unit's line where the player's layout (its row by playMode and the
         * player, as the code works it out) is of kind 1 or 2. */
        const u32 top = rect(0x74975c), x = rect(0x749760), ink = m.word(frameBase - 8), scale = m.word(0x791b50);
        auto seatAt = [&]() { return ((gameSettings(app).playMode == 1 ? 1u : 0u) + player()) * 0x348; };
        bool firstUnit = gameSettings(app).hudAt(seatAt() + m.word(frameBase - 4) * 0x1a4).speedometerForm == 1;
        if (!firstUnit)
            firstUnit = gameSettings(app).hudAt(seatAt() + m.word(frameBase - 4) * 0x1a4).speedometerForm == 2;
        speed(frameBase - 0x28);
        wordCall<port::hud::percentTextOf>(app, m.word(frameBase - 0x28), firstUnit ? 1u : 0u, scale, ink, x, top);
    }
    /* The gear (element 3's kinds) listed by 0x489b30: for a manual gearbox 0x4a8bb9's choice, blinking by bit 4
     * of the clock (the code's ebx and edx), else none; in the digital speedometer's corner, or in the dial's: its
     * right edge less [0x53b5f0] of its width. */
    const u32 model = m.word(car + 0x1f0);
    const u32 twelve = (model * 4 - model) << 2;
    u32 colour = 0, choice = 0;
    if (!gameSettings(app).entryAt(twelve + twelve * 8).transmission)
    {
        const u32 gear = wordCall<handling::gearChoice>(app, car);
        choice = gear;
        colour = (m.byte(0x7d3684) & 0x10) ? 0x9fff0000u : 0x9ffafa00u;
    }
    const u32 gearForm = layout().speedometerForm;
    bool drawGear = true;
    u32 gearTop = 0, gearBottom = 0, gearX = 0;  // where the list goes
    if (gearForm == 4 || gearForm == 2)
    {
        m.word(frameBase - 0x40, player());
        gearX = rect(0x749774);
        gearBottom = rect(0x749770);
        gearTop = rect(0x749768);
    }
    else if (gearForm == 3 || gearForm == 1)
    {
        m.word(frameBase - 0x40, player());
        const u32 at = rectAt(0);
        const double x0 = fild32(m, at + 0x749758);
        const double x1 = fild32(m, at + 0x749760);
        const double inset = M::mul(M::sub(x1, x0), m.loadDouble(0x53b5f0));
        gearX = m.word(at + 0x749764);
        gearBottom = m.word(at + 0x749760);
        truncate(M::sub(x1, inset));
        gearTop = m.word(frameBase - 0x40);
    }
    else
        drawGear = false;
    if (drawGear)
    {
        wordCall<port::hud::listRowsOf>(app, m.word(m.word(car + 0x528) + 8) - 2, u32(m.byte(car + 0x50b)), choice, m.word(0x791b54), 0xff707070u, 0xffa0a0a0u, colour, gearTop, gearBottom, gearX);
    }
    // the clocks for the racer, by the lap clock's kind (layout +0x6fbc64): 0 the gap, 1 the best lap, 2 the race clock, 3 the last lap, 4 the race's time
    if (!m.word(frameBase - 4))
    {
        const u32 at = rectAt(0);
        const u32 kind = layout().splitTimeForm - 1;
        m.store(frameBase - 0x10, fild32(m, at + 0x74980c));
        /* A time by 0x4898b0: element 17's alignment, x the chopped [frameBase-0x10], the rectangle's +0x749810 and
         * +0x749808, `ink`, the size [0x791b3c]. */
        auto drawClock = [&](u32 ink, u32 time) {
            const u32 alignment = element(0x7256bc);
            truncate(m.load(frameBase - 0x10));
            wordCall<frontend::hudelements::drawTime>(app, time, m.word(0x791b3c), ink, m.word(at + 0x749808),
                                               m.word(at + 0x749810), m.word(frameBase - 0x40), alignment);
        };
        if (kind <= 4)
        {
            // the lap clock's blinking off (bit 4 of the clock)
            const bool blinkedOff = m.word(0x725218) && (m.byte(0x7d3684) & 0x10);
            switch (kind)
            {
            case 2:
            {
                // the race clock: the records' time, at most the best lap once a lap is done; else the best lap
                if (!blinkedOff)
                {
                    if (gameSettings(app).recordsHolder)
                    {
                        u32 time = gameSettings(app).recordsHolder;
                        if (m.word(car + 0x234) && !lt(time, m.word(frameBase - 0x14)))
                            time = m.word(frameBase - 0x14);
                        drawClock(m.word(frameBase - 8), time);
                    }
                    else if (m.word(car + 0x234))
                        drawClock(m.word(frameBase - 8), m.word(frameBase - 0x14));
                }
                break;
            }
            case 0:
            {
                // the gap to the cop or to the racer ahead (0x485a60), red when ahead
                if (!le(m.word(0x5efda0), 1))
                {
                    if (m.word(car + 0x2bc) == 1)
                    {
                        for (u32 i = 0; lt(i, m.word(0x5efda0)); ++i)
                        {
                            const u32 other = m.word(i * 4 + 0x5efc48);
                            if (m.word(other + 0x2bc) == 2)
                            {
                                const u32 gap = wordCall<port::hud::standingsGapOf>(app, car, other);
                                m.word(frameBase - 0x1c, gap);
                                m.word(frameBase - 0x1c, 0 - gap);
                                break;
                            }
                        }
                    }
                    else
                    {
                        for (u32 i = 0; lt(i, m.word(0x5efda0)); ++i)
                        {
                            const u32 other = m.word(i * 4 + 0x5efc48);
                            if (m.word(other + 0x2bc) == 1)
                            {
                                const u32 gap = wordCall<port::hud::standingsGapOf>(app, other, car);
                                m.word(frameBase - 0x1c, gap);
                                break;
                            }
                        }
                    }
                    // ([frameBase-0x1c] as the frame has it where no car was found)
                    drawClock(le(m.word(frameBase - 0x1c), 0) ? 0xff008c00u : 0xffff0000u, m.word(frameBase - 0x1c));
                }
                break;
            }
            case 1:
                // the best lap
                if (m.word(car + 0x234) && !blinkedOff)
                    drawClock(m.word(frameBase - 8), m.word(frameBase - 0x14));
                break;
            case 3:
                // the last lap's time
                if (m.word(car + 0x234))
                    drawClock(m.word(frameBase - 8), m.word(car + m.word(car + 0x234) * 4 + 0x23c));
                break;
            case 4:
                // the race's time from frame 0x200, red before it
                drawClock(le(m.word(0x7d3684), 0x200) ? 0xffff0000u : m.word(frameBase - 8), m.word(0x7d3684) - 0x200);
                break;
            }
        }
    }
    // the name of the car ahead (layout +0x6fbc54): the followed car's +0x220's text at +0x34
    if (m.word(0x725210) && layout().opponentName)
    {
        const u32 driver = m.word(m.word(0x725210) + 0x220);
        if (driver && driver + 0x34)
        {
            wordCall<port::hud::textAlignedOf>(app, driver + 0x34, m.word(0x791b54), m.word(frameBase - 8), rect(0x749818), rect(0x749820), rect(0x74981c), element(0x7256c0));
        }
    }
    // the HUD's quads at [frameBase-0x18]: queued (0x49bd30) for the cop on a node without +0x7dd850, else taken off (0x49bdc0)
    bool queue = false;
    if (m.word(frameBase - 4))
    {
        const u32 node = m.word(car + 0x714);
        m.word(frameBase - 0x40, node);
        queue = !m.word((((node << 2) + m.word(frameBase - 0x40)) << 4) + 0x7dd850);
    }
    const u32 quads = m.word(frameBase - 0x18);
    if (queue)
        wordCall<port::text::quadQueued>(app, 0x749a38u, quads, quads + 1, quads + 2, quads + 3);
    else
        wordCall<port::text::quadUnqueued>(app, 0x749a38u, quads, quads + 1, quads + 2, quads + 3);
    // the mirror's view (0x422aa0, player 0's): the band rebuilt (0x4800a0) when it comes or goes, in row 0
    const bool inside = carstate::insideView(app, 0u);
    const u32 insideFlag = inside ? 1 : 0;
    if (!m.word(frameBase - 0xc) && insideFlag != m.word(0x55d444))
    {
        m.word(0x55d444, insideFlag);
        wordCall<hudBandOf>(app, player());
    }
    /* The layers, but in the top half of split screen while the bottom half's HUD is on (its car not in the pit, its
     * layout shown): it draws them. */
    const u32 seatRow = m.word(frameBase - 0xc);
    bool theirs = false;
    if (seatRow == 1)
    {
        const u32 theirCar = m.word(frameBase - 0x34);
        if (!m.word(theirCar + 0x9a4))
        {
            const u32 theirRow = m.word(frameBase - 0x3c) * 0x1a4;
            theirs = gameSettings(app).hudAt(4 * 0x1a4 + theirRow).shown != 0;
        }
    }
    if (!theirs)
        layers();
    finish();
}

}

/* 0x4b7d30: the textures of the car at eax (edx the 3D shape's): the name
 * 0x439300 gives its model (0x6fd540, 108 bytes a model) copied to the
 * stack; another car of the same model's (+0x220's +0x14) textures shared
 * through 0x4b7ba0, else loaded by 0x4b7a60 -- a pursuit car (model
 * 0..0x31, not the cop) with the model's own palette at 0x6fd54c -- at 256
 * for the player's car and 128 for the rest (256 for all: the port's car
 * detail change); the player's shared to [0x55fe24] as well
 * when [0x55d000] is 1. */
namespace
{

// 0x4b7d30's work for the car `car`, its 3D shape `shape`.
void carTexturesOf(App* app, u32 car, u32 shape)
{
    const Memory m{app};
    // The model's name for load's vivModelLoaded and vivModelCopied.
    char name[0x108] = {};
    auto isPlayer = [&]() { return car == m.word(gameSettings(app).localPlayer * 4 + 0x5efa48); };
    // port (the car detail change): every car at the player's texture size, not 128
    const u32 size = 256u;
    const u32 prefix = wordCall<load::prefixOf>(app, gameSettings(app).entryAt(m.word(car + 0x1f0) * 108).car);
    // the model's name, as the inline strcpy copies it
    for (u32 k = 0; k < sizeof name - 1; ++k)
    {
        const u8 c = m.byte(prefix + k);
        name[k] = char(c);
        if (!c)
            break;
    }
    u32 textures;
    // a pursuit car with its own palette
    const i32 model = i32(placeAt<nfs::u32>(app, m.word(car + 0x220) + 0x14));
    if (model >= 0 && model <= 0x31 && !(m.byte(car + 0x200) & 0x20))
    {
        textures = load::vivModelLoaded(app, car, name, size, SETTINGS_ADDRESS(entries) + m.word(car + 0x1f0) * 108 + 0x20, shape);
    }
    else
    {
        // another car of the same model: its textures shared
        for (u32 k = 0; i32(k) < i32(m.word(0x5efd9c)); ++k)
        {
            const u32 other = m.word(k * 4 + 0x5efac8);
            if (m.word(other + 0x8a4)
                && placeAt<nfs::u32>(app, m.word(other + 0x220) + 0x14) == placeAt<nfs::u32>(app, m.word(car + 0x220) + 0x14))
            {
                const u32 shared = load::vivModelCopied(app, other, name, shape);
                m.word(car + 0x8a4, shared);
                return;
            }
        }
        textures = load::vivModelLoaded(app, car, name, size, 0, shape);
    }
    m.word(car + 0x8a4, textures);
    if (!isPlayer() || m.word(0x55d000) != 1)
        return;
    const u32 shared = load::vivModelCopied(app, car, name, shape);
    m.word(0x55fe24, shared);
}

}

/* 0x494cb0: the loading screen: the picture at eax scaled to the window
 * (0x4beb20's size of 0x7cdac0 times [0x53bddc], [0x53bde0]) -- the port's
 * one texture of it by one quad (0x4d79b0), not the code's 32x32 tiles;
 * then the "loading" text (string 0x18c) at its place and [0x79f280],
 * [0x79f284] set from its width (0x4d1000) for the progress bar.  The
 * whole picture is fitted to 4:3 first (a port: loadingScreenFit). */
namespace
{

// 0x494cb0's work for the picture `picture`.
void loadingScreenOf(App* app, u32 picture)
{
    // port (apply_loading_screen): the loading screen at 4:3
    loadingScreenFit(app, true);
    const Memory m{app};
    // 0x4f2d78 (ceil) of the double the code pushes for it: what it leaves on st(0)
    auto ceilOf = [&](double value) {
        const nfs::Float whole = crt::ceiled(app, nfs::Float(value));
        return double(whole);
    };
    // a value through __CHP and fistp
    auto truncate = [&](double value) {
        const nfs::Float whole = chopped(app, nfs::Float(value));
        return u32(fp::toInteger<nfs::s32>(double(whole)));
    };
    // the window's rectangle (0x4beb20 of 0x7cdac0)
    u32 rect[4];
    m.word(0x79f288, 1);
    frontend::pause::readRectTo(app, 0x7cdac0u, rect[0], rect[1], rect[2], rect[3]);
    // the picture's scale to the window
    const double across = single(M::mul(double(i32(rect[2])), m.load(0x53bddc)));
    const double down = single(M::mul(double(i32(rect[3])), m.load(0x53bde0)));
    wordCall<collide::screenStates>(app);
    /* port: the picture one texture of its own, drawn whole by one quad over the window -- not
     * drawn into a 16-bit screen of 640 by 480 and cut into 300 tiles of 32, each a texture and a
     * quad of its own (port_thrash.cpp, pictureTexture, which takes every kind of shape). */
    const u32 whole = port::driver::pictureTexture(app, picture);
    if (whole != 0)
    {
        const double wide = ceilOf(M::mul(across, 640.0));
        const double high = ceilOf(M::mul(down, 480.0));
        const u32 width = truncate(wide);
        const u32 height = truncate(high);
        wordCall<port::obj3d::drawLogoOf>(app, whole, 0u, 0u, width, height, 0xffffffff);
    }
    else
        SDL_Log("[ART] not a picture: the loading screen's, kind %02x", unsigned(m.byte(picture)));
    // the text: its size, "loading" at its place
    setTextScale(app, m.word(0x791b54));
    m.word(0x561b34, 0xffffffff);
    m.word(0x561b3c, 0);
    const u32 loading = u32(wordCall<port::text::lineText>(app, 0x18c, 0));
    char text[0x144];
    crt::host::sprintf(app, text, 0x53bdd8, arena::Words({ loading }));
    const double textY = M::mul(down, m.load(0x53bdf0));
    const double textX = M::mul(across, m.load(0x53bdf4));
    const u32 y = truncate(textY);
    const u32 x = truncate(textX);
    // what the text's drawing leaves on the x87's top
    const port::text::Width drawn = port::text::host::textDrawn(app, text, i32(x), i32(y));
    const double drawnWidth = double(drawn.value);
    // the progress bar: from the text's right edge, over [0x53bdfc] of the width
    const double scale = M::div(m.load(0x53bdfc), fild32(m, 0x7cdac8));
    m.store(0x79f284, drawnWidth);
    m.store(0x79f280, M::add(M::add(single(textX), m.load(0x79f284)), m.load(0x53bdf8)));
    m.store(0x79f280, M::mul(scale, m.load(0x79f280)));
    wordCall<port::text::fontsDrawn>(app);
}

}

/* 0x4d0a10: the 2D picture at [0x56727c] (+4, +6 its width and height) made
 * texture [0x840184] (44 bytes each from 0x83f6a8: its size twice, the THRASH
 * handle): one over 0x8000 pixels by 0x4d4080 at 256; else decoded
 * (0x4d37a0, its format to [frameBase-0x34]) and copied into a square of 64, 128
 * or 256 by its depth (0x4d18b0: 8, 16 or 32 bits), cut or padded to it,
 * then THRASH_talloc and THRASH_tupdate. */
namespace
{

// 0x4d0a10's work.
void pictureTextureOf(App* app)
{
    const Memory m{app};
    // the picture's width and height (+4, +6), read afresh each time: a copy may lie over them
    auto width = [&]() { return u32(i32(m.word(m.word(0x56727c) + 2)) >> 16); };
    auto height = [&]() { return u32(i32(m.word(m.word(0x56727c) + 4)) >> 16); };
    auto half = [&](u32 at) { return nfs::s16(app->getMemory<nfs::u16>(at)); };
    const u32 picture = m.word(0x56727c);
    if (i32((i32(m.word(picture + 4)) >> 16) * (i32(m.word(picture + 2)) >> 16)) > 0x8000)
    {
        // a big one: 0x4d4080 at 256
        wordCall<frontend::rendereffects::loadShapeTexture>(app, 0, picture, 0x100, 0x83f6a8 + m.word(0x840184) * 44, 3);
        const u32 texture = m.word(0x840184) * 44;
        app->getMemory<nfs::u16>(texture + 0x83f6aa) = 0x100;
        app->getMemory<nfs::u16>(texture + 0x83f6a8) = 0x100;
        return;
    }
    // the format and its flag, 3 and 1 till port_shapes' shapeToPixelsOf sets them
    u32 format = 3, formatFlag = 1;
    // its size: 64 or 128 when it fits, else 256
    u32 size = 0x100;
    if (half(picture + 4) < 0x40 && half(picture + 6) < 0x40)
        size = 0x40;
    else if (half(m.word(0x56727c) + 4) < 0x80 && half(m.word(0x56727c) + 6) < 0x80)
        size = 0x80;
    const u32 bytes = ((size * size) << 2) + 0x14;
    const u32 decodedBlock = wordCall<ea::reserved>(app, 0x540b90, bytes, 0);
    const u32 decoded = decodedBlock;
    const u32 squareBlock = wordCall<ea::reserved>(app, 0x540b90, bytes, 0);
    const u32 square = squareBlock;
    port::shapes::shapeToPixelsOf(app, decoded, m.word(0x56727c), &formatFlag, 0, &format);
    const u32 depthBits = wordCall<frontend::rendereffects::formatBits>(app, format);
    /* The rows copied, `bytes` a pixel, from the decoded picture to the square, each min(size,
     * width) pixels, the square or the picture stepped past the rest. */
    auto copy = [&](u32 pixel) {
        u32 from = decoded + 0x10, to = square + 0x10;
        for (u32 row = 0;; ++row)
        {
            const u32 rows = i32(size) < i32(height()) ? size : height();
            if (i32(rows) <= i32(row))
                break;
            for (u32 column = 0;; ++column)
            {
                const u32 columns = i32(size) < i32(width()) ? size : width();
                if (i32(columns) <= i32(column))
                    break;
                if (pixel == 4)
                    m.word(to, m.word(from));
                else if (pixel == 1)
                    m.byte(to, m.byte(from));
                else
                    app->getMemory<nfs::u16>(to) = app->getMemory<nfs::u16>(from);
                from += pixel;
                to += pixel;
            }
            const u32 across = width();
            if (i32(size) > i32(across))
                to += (size - across) * pixel;
            else if (i32(size) < i32(across))
                from += (across - size) * pixel;
        }
    };
    const u32 depth = depthBits;
    if (depth == 0x10)
        copy(2);
    else if (depth == 8)
        copy(1);
    else if (depth == 0x20)
        copy(4);
    // the texture: its size, THRASH_talloc, THRASH_tupdate
    const u32 texture = m.word(0x840184) * 44;
    app->getMemory<nfs::u16>(texture + 0x83f6aa) = nfs::u16(size);
    app->getMemory<nfs::u16>(texture + 0x83f6a8) = nfs::u16(size);
    const u32 allocated = port::driver::tAlloc(app, size, size, format, 0, 0);
    const u32 handle = allocated;
    m.word(m.word(0x840184) * 44 + 0x83f6ac, handle);
    port::driver::tUpdate(app, handle, square + 0x10, 0);
    wordCall<ea::purgeBlock>(app, decoded);
    wordCall<ea::purgeBlock>(app, square);
}

}

/* 0x4d3f50: a texture of ecx x ecx from the picture at eax (0x4d37a0
 * decodes it, edx its palette, its format to [esp+4]): THRASH_talloc of its
 * width and height (the format 2 with flag 4 and the palette [0x563a84]),
 * THRASH_tupdate; the handle to eax, and at ebx the texture's corners inset
 * by half a texel ([0x549438] times its size): s, t at +8..+0x24, +0x28 0.
 * ret 4.
 * port: 32-bit art asked for in 4444 (the lights, the sky's, the HUD's sheet) stays 8888. */
namespace
{

/* port: the `count` pixels at `pixels`, 32-bit art kept in 8888 where the game makes it 4444, given what that change
 * (port_shapes' argb4444) does to them beside dropping low bits: the key colours clear, and an alpha of 16 made 17, for
 * the alpha test cuts 16.  Whether they have alpha, as it has it: any pixel's under 0xf0. */
bool keptAs8888(const Memory& m, u32 pixels, u32 count)
{
    bool alpha = false;
    for (u32 at = pixels; count != 0; --count, at += 4)
    {
        u32 pixel = m.word(at);
        if (pixel == 0xff00f800 || pixel == 0xff00fb00)
            pixel = 0;
        else if ((pixel >> 24) == 0x10)
            pixel += 0x01000000;
        m.word(at, pixel);
        alpha = alpha || pixel < 0xf0000000;
    }
    return alpha;
}

/* 0x4d3f50's work: the picture `picture`, `palette` the word its conversion sets, the corners to `corners`, `asked` the side asked
 * for, `formatWord` the format's stack word; the handle. */
u32 squareTextureOf(App* app, u32 picture, u32* palette, u32 corners, u32 asked,
                                   u32 formatWord)
{
    const Memory m{app};
    const bool whole = formatWord == 7 && m.byte(picture) == 0x7d;
    // The format's word, which port_shapes' shapeToPixelsOf writes.
    u32 format = whole ? 6 : formatWord;
    // port: a picture of 512 a side or more at 512 (port_thrash.h)
    const u32 side = u32(port::driver::texture512Side(i32(asked), nfs::s16(app->getMemory<nfs::u16>(picture + 4))));
    port::driver::about(app);
    const u32 block = wordCall<ea::reserved>(app, 0x549434, ((side * side) << 2) + 0x14, 0);
    const u32 buffer = block;
    port::shapes::shapeToPixelsOf(app, buffer, picture, palette, i32(side), &format);
    const u32 width = u32(i32(m.word(buffer + 2)) >> 16), height = u32(i32(m.word(buffer + 4)) >> 16);
    if (whole && format == 6)
        *palette = keptAs8888(m, buffer + 0x10, width * height) ? 1 : 0;
    const bool paletted = format == 2;
    const u32 allocated = port::driver::tAlloc(app, width, height, format, paletted ? 4u : 0u, 0u);
    const u32 handle = allocated;
    port::driver::tUpdate(app, handle, buffer + 0x10, paletted ? m.word(0x563a84) : 0);
    // the corners half a texel in, each a float
    const double half = m.load(0x549438);
    const u32 s0 = asBits(float(M::div(1.0, M::mul(double(nfs::s16(app->getMemory<nfs::u16>(buffer + 4))), half))));
    const u32 t0 = asBits(float(M::div(1.0, M::mul(half, double(nfs::s16(app->getMemory<nfs::u16>(buffer + 6)))))));
    const u32 s1 = asBits(float(M::sub(1.0, loaded(s0))));
    m.word(corners + 8, s0);
    m.word(corners + 0xc, t0);
    m.word(corners + 0x10, s1);
    const u32 t1 = asBits(float(M::sub(1.0, loaded(t0))));
    m.word(corners + 0x14, t0);
    m.word(corners + 0x18, s1);
    m.word(corners + 0x1c, t1);
    m.word(corners + 0x20, s0);
    m.word(corners + 0x24, t1);
    m.byte(corners + 0x28, 0);
    wordCall<ea::purgeBlock>(app, buffer);
    return handle;  // a caller reads the result
}

}

/* 0x4d41a0: the paletted picture at eax as a texture into the record at
 * edx (+0, +2 its size, +4 the THRASH handle, +8..+0x24 its corners' s, t,
 * +0x28 flags): resized to a power of two (0x4d4120, 0x4d1ce0), its
 * 1555 palette (0x4fd1c0) to ARGB at palette [0x563a98] of 0x8401a0 (400
 * of 1 KB, round robin); then with 0x4f24e0's name in 0x4e0820's list
 * ("0x54943c") expanded to 16 bits (0x4d3380, format 7), else paletted
 * (format 2 with flag 4). */
namespace
{

// 0x4d41a0's work for the picture `picture`, the record `record`.
void paletteTextureOf(App* app, u32 picture, u32 record)
{
    const Memory m{app};
    // The alpha flag port_shapes' pixelsConverted8 writes.
    u32 flag = 0;
    auto half = [&](u32 at) { return nfs::u16(app->getMemory<nfs::u16>(at)); };
    auto putHalf = [&](u32 at, nfs::u16 value) { app->getMemory<nfs::u16>(at) = value; };
    // the record: the picture's size, its corners 0..1
    putHalf(record, half(picture + 4));
    const nfs::u16 tall = half(picture + 6);
    m.byte(record + 0x28, 0);
    static const u32 corners[8] = {0, 0, 0x3f800000, 0, 0x3f800000, 0x3f800000, 0, 0x3f800000};
    for (u32 k = 0; k < 8; ++k)
        m.word(record + 8 + 4 * k, corners[k]);
    m.byte(record + 0x29, 0);
    putHalf(record + 2, tall);
    const u32 fitted = wordCall<frontend::rendereffects::fitPowerOfTwo>(app, u32(i32(m.word(picture + 4)) >> 16), u32(i32(m.word(picture + 2)) >> 16));
    // resized to that
    const u32 size = fitted;
    port::shapes::pixelsConverted8(app, picture + 0x10, picture + 0x10, i32(m.word(picture + 2)) >> 16, i32(m.word(picture + 4)) >> 16, i32(size), i32(size), &flag);
    putHalf(record, nfs::u16(size));
    putHalf(record + 2, nfs::u16(size));
    const u32 clut = wordCall<frontend::eashapes::shapeClut>(app, picture);
    // the palette: 1555 to ARGB, alpha 0 or 0xff, into the round robin's slot
    const u32 from = clut + 0x10;
    for (u32 k = 0; k < 0x100; ++k)
    {
        const u32 alpha = (m.byte(from + k * 2 + 1) & 0x80) ? 0xff : 0;
        const u32 red = u32(half(from + k * 2) & 0x7c00) >> 7;
        const u32 green = u32(half(from + k * 2) & 0x3e0) >> 2;
        const u32 blue = half(from + k * 2) & 0x1f;
        m.word((m.word(0x563a98) << 10) + k * 4 + 0x8401a0, (green << 8) | (alpha << 24) | (red << 16) | (blue << 3));
    }
    const u32 name = wordCall<frontend::ealibrary::shapeFindHotspot>(app, picture);
    bool expand = name != 0;
    if (expand)
    {
        const u32 listed = wordCall<crt::strstr>(app, name, 0x54943c);
        expand = listed != 0;
    }
    if (expand)
    {
        // expanded to 16 bits through the palette
        const u32 pixels = u32(half(record)) * u32(half(record + 2));
        m.byte(record + 0x28, m.byte(record + 0x28) | 6);
        const u32 block = wordCall<ea::reserved>(app, 0x549434, pixels * 2, 0x10);
        const u32 buffer = block;
        wordCall<frontend::rendereffects::expandPalettedShape>(app, picture, buffer, 0x8401a0 + (m.word(0x563a98) << 10));
        const u32 handle = port::driver::tAlloc(app, half(record), half(record + 2), 7, 0, 0);
        m.word(record + 4, handle);
        port::driver::tUpdate(app, handle, buffer, 0);
        wordCall<ea::purgeBlock>(app, buffer);
        return;
    }
    // paletted
    const u32 height = half(record + 2);
    const u8 flags = m.byte(record + 0x28) | 0x10;
    const u32 width = half(record);
    m.byte(record + 0x28, flags);
    const u32 handle = port::driver::tAlloc(app, width, height, 2, 4, 0);
    m.word(record + 4, handle);
    port::driver::tUpdate(app, m.word(record + 4), picture + 0x10, (m.word(0x563a98) << 10) + 0x8401a0);
    m.word(0x563a98, m.word(0x563a98) + 1);
    if (i32(m.word(0x563a98)) >= 0x190)
        m.word(0x563a98, 0);
}

}

/* 0x4d4580: a piece of the picture at eax -- from x ecx, y [esp+4], at
 * most 256 pixels each way, ebx its format (0x4d18b0 its bits) -- as a
 * texture of 256 x 256 for the record at edx: the rows copied into a new
 * buffer 256 pixels wide; a piece narrower or shorter than 256 is also laid
 * out as bars at 0x792090 ([0x792310] of them, 36 bytes each, 0x4d4440 with
 * [esp+8]) where the cabin's strip has room ([0x8b441c] up to [0x8b4418]);
 * then THRASH_talloc (format 2 with the palette [0x563a84]), THRASH_tupdate
 * and the record's corners (+8..+0x24 by [0x549450], [0x549454], +0x28 4).
 * The result 1 when no texture could be had, else 0.  ret 8. */
namespace
{

/* 0x4d4580's work: the picture `picture`, the record `record`, the format `format`, x `x`, y `y` and the bars'
 * argument `barArgument` (its two stack words).  The result 1 when no texture could be had, else 0: a caller reads it. */
u32 pieceTextureOf(App* app, u32 picture, u32 record, u32 format, u32 x, u32 y,
                                  u32 barArgument)
{
    const Memory m{app};
    // n / 8 toward 0 (sar, shl, sbb, sar)
    auto eighth = [](u32 n) { return u32(i32(n + (u32(i32(n) >> 31) & 7)) >> 3); };
    // a value through __CHP and fistp
    auto truncate = [&](double value) {
        const nfs::Float whole = chopped(app, nfs::Float(value));
        return u32(fp::toInteger<nfs::s32>(double(whole)));
    };
    const u32 formatBits = wordCall<frontend::rendereffects::formatBits>(app, format);
    const u32 bits = formatBits;
    // where the piece starts, its size to 256 (each a float)
    const u32 wide = u32(i32(m.word(picture + 2)) >> 16);
    u32 from = picture + 0x10 + eighth(y * wide * bits);
    from += eighth(x * bits);
    const u32 pieceWidth = i32(wide - x) > 0x100 ? 0x100 : wide - x;
    const double across = single(double(i32(pieceWidth)));
    const u32 high = u32(i32(m.word(picture + 4)) >> 16);
    const u32 pieceHeight = i32(high - y) > 0x100 ? 0x100 : high - y;
    const double rowBytes = M::mul(M::mul(double(i32(bits)), across), m.load(0x549448));
    const double down = single(double(i32(pieceHeight)));
    const u32 rowSize = truncate(rowBytes);
    const u32 block = wordCall<ea::reserved>(app, 0x549434, 0x40000, 0);
    const u32 buffer = block;
    // the rows: rep movsd, rep movsb, the destination 256 pixels on
    u32 to = buffer;
    for (u32 row = 0; fcomBelow(double(i32(row)), down); ++row)
    {
        u32 source = from, target = to;
        for (u32 n = rowSize >> 2; n; --n, target += 4, source += 4)
            m.word(target, m.word(source));
        for (u32 n = rowSize & 3; n; --n, ++target, ++source)
            m.byte(target, m.byte(source));
        to += eighth(bits << 8);
        from += eighth((u32(i32(m.word(picture + 2)) >> 16)) * bits);
    }
    /* port: its last column and row once more past it.  Its corners go half a texel past it (below), and there the
     * filter found what the block had held before, where no bar lies: a line of dots along the last tile's bottom. */
    const u32 pixel = bits >> 3, rowStride = 0x100 * pixel;
    nfs::u8* const laid = &app->getMemory<nfs::u8>(buffer);
    if (pieceWidth < 0x100)
        for (u32 row = 0; row < pieceHeight; ++row)
            std::memcpy(laid + row * rowStride + rowSize, laid + row * rowStride + rowSize - pixel, pixel);
    if (pieceHeight < 0x100)
        std::memcpy(laid + pieceHeight * rowStride, laid + (pieceHeight - 1) * rowStride, rowStride);
    // a piece short of 256 either way: bars in the cabin's strip (the bar record [0x792310]: its
    // texture, s, t, its size)
    const double K = m.load(0x54944c);
    if ((fcomBelow(across, K) || fcomBelow(down, K)) && i32(m.word(0x8b4418)) > i32(m.word(0x8b441c)))
    {
        // the strip's new start (the code's st(0), above the strip)
        double stripStart;
        auto bar = [&](u32 count) { return count * 36; };
        if (fcomBelow(across, K) && fcomBelow(down, K))
        {
            // narrow and short: beside the strip, as wide as fits
            const u32 strip = m.word(0x8b441c);
            const u32 at = bar(m.word(0x792310));
            const u32 width = truncate(across);
            m.word(at + 0x792090, record);
            const double rest = single(M::sub(K, across));
            m.word(at + 0x792098, width);
            m.word(at + 0x7920a0, m.word(0x8b441c));
            const u32 room = m.word(0x8b4418) - strip;
            m.word(at + 0x79209c, 0);
            m.word(at + 0x7920a4, 0);
            const double roomFloat = single(double(i32(room)));
            const u32 height = truncate(fcomBelow(rest, roomFloat) ? rest : roomFloat);
            const u32 next = bar(m.word(0x792310));
            m.word(next + 0x7920a8, height);
            m.word(next + 0x7920ac, 0x100);
            m.word(next + 0x792094, 0x100);
            m.word(next + 0x7920b0, 0);
            wordCall<frontend::rendereffects::copyCabinBar>(app, m.word(0x792310), barArgument, buffer);
            const double left = M::sub(K, across);
            const u32 count = m.word(0x792310) + 1;
            const double stripStart0 = fild32(m, 0x8b441c);
            m.word(0x792310, count);
            stripStart = M::add(left, stripStart0);
        }
        else
        {
            const u32 at = bar(m.word(0x792310));
            const u32 strip = m.word(0x8b441c);
            const u32 room = m.word(0x8b4418) - strip;
            if (fcomBelow(across, K))
            {
                // narrow, tall: its whole height
                const u32 width = truncate(across);
                m.word(at + 0x7920a0, strip);
                const double roomFloat = single(double(i32(room)));
                m.word(at + 0x792090, record);
                m.word(at + 0x79209c, 0);
                m.word(at + 0x792098, width);
                const double rest = single(M::sub(K, across));
                m.word(at + 0x7920a4, 0);
                const u32 height = truncate(fcomBelow(rest, roomFloat) ? rest : roomFloat);
                const u32 next = bar(m.word(0x792310));
                m.word(next + 0x7920a8, height);
                m.word(next + 0x7920ac, 0x100);
                m.word(next + 0x7920b0, 0);
                m.word(next + 0x792094, 0x100);
                wordCall<frontend::rendereffects::copyCabinBar>(app, m.word(0x792310), barArgument, buffer);
                const double left = M::sub(K, across);
                const u32 count = m.word(0x792310) + 1;
                const double stripStart0 = fild32(m, 0x8b441c);
                m.word(0x792310, count);
                stripStart = M::add(left, stripStart0);
            }
            else
            {
                // wide, short: lying on its side
                m.word(at + 0x7920a0, strip);
                m.word(at + 0x792090, record);
                const u32 height = truncate(down);
                m.word(at + 0x7920a4, 0);
                m.word(at + 0x792098, 0);
                m.word(at + 0x79209c, height);
                const u32 widthLimit = i32(room) > 0x100 ? 0x100 : room;
                const u32 next = bar(m.word(0x792310));
                const double rest = single(M::sub(K, down));
                const u32 width = truncate(rest);
                m.word(next + 0x7920a8, widthLimit);
                m.word(next + 0x7920b0, 1);
                m.word(next + 0x792094, 0x100);
                m.word(next + 0x7920ac, width);
                wordCall<frontend::rendereffects::copyCabinBar>(app, m.word(0x792310), barArgument, buffer);
                const double stripStart0 = fild32(m, 0x8b441c);
                m.word(0x792310, m.word(0x792310) + 1);
                stripStart = M::add(stripStart0, rest);
            }
        }
        // fstp st(1), the strip dropped: the strip's new start, through __CHP
        const u32 start = truncate(stripStart);
        m.word(0x8b441c, start);
    }
    // the texture
    const bool paletted = format == 2;
    const u32 allocated = port::driver::tAlloc(app, 0x100, 0x100, format, paletted ? 4 : 0, 0);
    const u32 handle = allocated;
    m.word(record + 4, handle);
    if (!handle)
    {
        wordCall<ea::purgeBlock>(app, buffer);
        return 1;
    }
    port::driver::tUpdate(app, handle, buffer, paletted ? m.word(0x563a84) : 0);
    port::driver::noteTile(app, handle);  // port
    // its corners: half a texel in, out to the piece's size over 256
    const double scale = m.load(0x549450);
    const double s1 = M::mul(across, scale);
    m.word(record + 8, 0x3b000000);
    m.word(record + 0xc, 0x3b000000);
    const double t1 = M::mul(scale, down);
    m.word(record + 0x14, 0x3b000000);
    const double inset = m.load(0x549454);
    m.word(record + 0x20, 0x3b000000);
    const u32 s = asBits(float(M::add(s1, inset)));
    m.word(record + 0x10, s);
    const u32 t = asBits(float(M::add(t1, inset)));
    m.word(record + 0x18, s);
    m.word(record + 0x1c, t);
    m.word(record + 0x24, t);
    m.byte(record + 0x28, 4);
    wordCall<ea::purgeBlock>(app, buffer);
    return 0;
}

}

/* 0x4d4ae0: a picture as cabin textures -- eax a compressed picture (or 0
 * for edx, uncompressed, with ebx), ecx the records (44 bytes each) and
 * [esp+4] its format, [esp+8] where its piece of 256 x 256 goes.  The picture
 * at edx/ebx (0x4ef1e0 unpacks both) gives the cabin's size ([0x792300..
 * 0x79230c]); pieces of 256 x 256 become textures through 0x4d4580, and the
 * rest of the cabin's strip ([0x8b441c] up to [0x8b4418], [0x8b4414] high) is
 * packed, as bars at 0x792090 (0x4d4440), into one square texture of the
 * least power of two that holds it: THRASH_talloc, THRASH_tupdate.  eax the
 * number of records used, 0 when a texture could not be had.  ret 8.
 * port: two 32-bit pictures asked for in 4444 stay 8888. */
namespace
{

/* 0x4d4ae0's work: the compressed picture `compressed` (or 0), the plain ones `plain`, `plainSecond`, the records
 * `records`, `formatWord` the format's stack word and `first` the piece's address (its two stack words).  The result 0 when
 * a texture could not be had, else the records used: a caller reads it. */
u32 cabinTexturesOf(App* app, u32 compressed, u32 plain, u32 plainSecond, u32 records,
                                   u32 formatWord, u32* first)
{
    const Memory m{app};
    // The format's word and the alpha flag, which port_shapes' shapeToPixelsOf writes.
    u32 format = formatWord, flag = 0;
    auto half = [](u32 v) { return u32(i32(v) >> 16); };
    auto less = [](u32 a, u32 b) { return i32(a) < i32(b); };
    auto least = [&](u32 a, u32 b) { return less(a, b) ? a : b; };
    u32 used = 0;  // the records used
    u32 fullWidth = 0, fullHeight = 0;  // the square's parts used up across, down
    // the bar [0x792310]'s record: its texture's record, s, t, x, y; its offset
    auto bar = [&](u32 x, u32 y) {
        const u32 at = m.word(0x792310) * 36;
        m.word(at + 0x792090, records + used * 44);
        m.word(at + 0x792098, fullWidth);
        m.word(at + 0x79209c, fullHeight);
        m.word(at + 0x7920a0, x);
        m.word(at + 0x7920a4, y);
        return at;
    };
    u32 second;
    if (compressed)
    {
        const u32 found = wordCall<frontend::ealibrary::shapeFileFind>(app, compressed, plain);
        *first = found;
        const u32 foundSecond = wordCall<frontend::ealibrary::shapeFileFind>(app, compressed, plainSecond);
        second = foundSecond;
    }
    else
    {
        second = plainSecond;
        *first = plain;
    }
    const bool whole = formatWord == 7 && m.byte(*first) == 0x7d && m.byte(second) == 0x7d;
    if (whole)
        format = 6;
    // the cabin
    m.word(0x792300, half(m.word(second + 6)));
    m.word(0x79230c, half(m.word(second + 8)));
    m.word(0x792304, u32(i32(m.word(second + 0xc) << 20) >> 20));
    m.word(0x792308, u32(i32(m.word(second + 0xc) << 4) >> 20));
    // buffers for both pictures, unpacked
    const u32 shape = *first;
    /* port: the bars can run past the strip's last row and past the square's: the game's blocks, of 4 bytes a pixel,
     * hold its 16-bit pixels twice over, and 32-bit ones are given as much. */
    const u32 room = whole ? 3 : 2;
    const u32 piecesBlock =
        wordCall<ea::reserved>(app, 0x549434, ((half(m.word(shape + 2)) * half(m.word(shape + 4))) << 2) + 0x14, 0);
    const u32 pieces = piecesBlock;
    const u32 stripBlock = wordCall<ea::reserved>(
        app, 0x549434, ((half(m.word(second + 2)) * half(m.word(second + 4))) << room) + 0x14, 0);
    const u32 strip = stripBlock;
    port::shapes::shapeToPixelsOf(app, pieces, *first, &flag, 0, &format);
    port::shapes::shapeToPixelsOf(app, strip, second, &flag, 0, &format);
    for (const u32 made : { pieces, strip })
    {
        if (whole && format == 6)
            keptAs8888(m, made + 0x10, half(m.word(made + 2)) * half(m.word(made + 4)));
        // Its kind, by which copyCabinBar copies its pixels: the change to pixels leaves it unwritten.
        m.byte(made, format == 6 ? 0x7d : 0x7e);
    }
    m.word(0x792310, 0);
    m.word(0x8b441c, 0);
    m.word(0x8b4418, half(m.word(second + 2)));
    m.word(0x8b4414, half(m.word(second + 4)));
    // the pieces of 256 x 256, column by column
    for (u32 x = 0; less(x, half(m.word(pieces + 2))); x += 0x100)
        for (u32 y = 0; less(y, half(m.word(pieces + 4))); y += 0x100)
        {
            const u32 record = used * 44 + records;
            ++used;
            const u32 refused =
                wordCall<render::pieceTextureMade>(app, pieces, record, format, x, y, strip);
            if (refused)
            {
                wordCall<ea::purgeBlock>(app, strip);
                wordCall<ea::purgeBlock>(app, pieces);
                return 0;
            }
        }
    wordCall<ea::purgeBlock>(app, pieces);
    // the strip's area, and the least square of 16 << n holding it
    u32 area = (m.word(0x8b4414) - 0x100) * m.word(0x8b4418);
    if (less(m.word(0x8b441c), m.word(0x8b4418)))
        area += (m.word(0x8b4418) - m.word(0x8b441c)) << 8;
    u32 side = 0x10;
    while (less(side * side, area))
        side += side;
    const u32 squareBlock = wordCall<ea::reserved>(app, 0x549434, (side * side) << room, 0);
    const u32 square = squareBlock;
    // the part 256 high above: bars down each column of the square
    const u32 step = least(side, m.word(0x8b4418));
    u32 right;  // [0x8b4418] as the loop's test last read it
    for (u32 x = 0; right = m.word(0x8b4418), less(x, right); x += step)
    {
        const u32 tall = least(side, m.word(0x8b4414) - 0x100);
        for (u32 y = 0x100; less(y, m.word(0x8b4414)); y += tall)
        {
            const u32 at = bar(x, y);
            m.word(at + 0x7920a8, least(step, m.word(0x8b4418) - x));
            const u32 count = m.word(0x792310);  // read before the record's last words: they may lie over it
            m.word(at + 0x7920ac, least(tall, m.word(0x8b4414) - y));
            m.word(at + 0x7920b0, 0);
            m.word(at + 0x792094, side);
            wordCall<frontend::rendereffects::copyCabinBar>(app, count, strip, square);
            m.word(0x792310, m.word(0x792310) + 1);
            if (less(tall, step))
                fullHeight += tall;
            else
                fullWidth += step;
        }
    }
    // the strip itself, 256 high, in what is left of the square
    if (less(m.word(0x8b441c), right))
    {
        const u32 wide = least(side - fullWidth, right - m.word(0x8b441c));
        const u32 high = less(side - fullHeight, 0x100) ? side - fullHeight : 0x100;
        for (u32 x = m.word(0x8b441c); less(x, m.word(0x8b4418)); x += wide)
        {
            u32 y = 0;
            do
            {
                const u32 at = bar(x, y);
                m.word(at + 0x7920a8, least(wide, m.word(0x8b4418) - x));
                const u32 height = least(high, m.word(0x8b4414) - y);
                const u32 count = m.word(0x792310);
                m.word(at + 0x7920ac, height);
                m.word(at + 0x792094, side);
                m.word(at + 0x7920b0, 0);
                wordCall<frontend::rendereffects::copyCabinBar>(app, count, strip, square);
                m.word(0x792310, m.word(0x792310) + 1);
                if (less(high, wide))
                    fullHeight += high;
                else
                    fullWidth += wide;
                y += high;
            } while (less(y, 0x100));
        }
    }
    // the square's texture, in the next record
    const u32 record = records + used * 44;
    const u32 kind = format;
    const bool paletted = kind == 2;
    const u32 allocated = port::driver::tAlloc(app, side, side, kind, paletted ? 4 : 0, 0);
    const u32 handle = allocated;
    m.word(record + 4, handle);
    auto drop = [&]() {
        wordCall<ea::purgeBlock>(app, square);
        wordCall<ea::purgeBlock>(app, strip);
    };
    if (!handle)
    {
        drop();
        return 0;
    }
    port::driver::tUpdate(app, handle, square, paletted ? m.word(0x563a84) : 0);
    drop();
    return used;
}

}

}

}

namespace nfs3hp
{
namespace render
{

/* The functions of native_render.h: each runs its typed core. */
u32 viewDistancesSet(nfs::App* app)
{
    return viewDistancesOf(app);
}

u32 detailSettingsSet(nfs::App* app)
{
    return detailSettingsOf(app);
}

void screenModeSet(nfs::App* app, u32 mode)
{
    screenModeOf(app, mode);
}

void pictureTextured(nfs::App* app)
{
    pictureTextureOf(app);
}

void paletteTextured(nfs::App* app, u32 picture, u32 record)
{
    paletteTextureOf(app, picture, record);
}

void smokeDrawn(nfs::App* app, u32 view, u32 count, u32* list)
{
    smokeOf(app, view, count, list);
}

void streaksDrawn(nfs::App* app, u32 view, u32 count, u32* liveCount, u32* list)
{
    streaksOf(app, view, count, liveCount, list);
}

void polygonDrawersSet(nfs::App* app)
{
    choosePolygonDrawers(app);
}

void driverStarted(nfs::App* app, u32 driver, u32 message)
{
    startDriverOf(app, driver, message);
}

void carTexturesMade(nfs::App* app, u32 car, u32 shape)
{
    carTexturesOf(app, car, shape);
}

void viewSkyMade(nfs::App* app, u32 view, u32* to)
{
    viewSkyOf(app, view, to);
}

void raceViewsSet(nfs::App* app)
{
    raceViewsOf(app);
}

void loadingPictureShown(nfs::App* app, u32 picture)
{
    loadingScreenOf(app, picture);
}

void viewPassDrawn(nfs::App* app, u32 view)
{
    viewPassOf(app, view);
}

void hudDrawn(nfs::App* app, u32 view)
{
    hudOf(app, view);
}

void countdownDrawn(nfs::App* app)
{
    countdownOf(app);
}

void quadByZDrawn(nfs::App* app, u32 a, u32 b, u32 c, u32 d)
{
    quadByZOf(app, a, b, c, d);
}

void chaseLevelRaised(nfs::App* app, u32 level, u32 player)
{
    // port_sound_pursuit.cpp's core
    port::chaseLevelSet(app, i32(level), i32(player));
}

u32 viewRecordMade(nfs::App* app, u32 kind, u32 size, u32 record)
{
    viewRecordOf(app, kind, size, record);
    return kind;
}

void solidTextDrawn(nfs::App* app, const nfs::u8* text, u32 x, u32 y, u32 scale, u32 size, u32 texture,
                    const float* matrix)
{
    solidTextOf(app, text, x, y, scale, size, texture, matrix);
}

u32 roadLightDrawn(nfs::App* app, u32 view, u32 x, u32 y, u32 z, u32 colour,
                                  u32 segment, u32 size, u32 axes, u32 streak)
{
    return roadLightOf(app, view, {x, y, z, colour, segment, size, axes, streak});
}

u32 glowDrawn(nfs::App* app, u32 view, u32 x, u32 y, u32 z, u32 kind)
{
    return glowOf(app, view, x, y, z, kind);
}

u32 cabinTexturesMade(nfs::App* app, u32 compressed, u32 plain, u32 plainSecond,
                                     u32 records, u32 format, u32* piece)
{
    return cabinTexturesOf(app, compressed, plain, plainSecond, records, format, piece);
}

void skyDrawn(nfs::App* app, u32 view)
{
    skyOf(app, view);
}

u32 flatSkyDrawn(nfs::App* app)
{
    return flatSkyOf(app);
}

u32 glareVerticesSet(nfs::App* app, u32 count, u32 vertices)
{
    glareVertexColours(app, count, vertices);
    return count;
}

void skyDomeDrawn(nfs::App* app, u32 view)
{
    skyDomeOf(app, view);
}

void lightningDrawn(nfs::App* app, u32 view)
{
    lightningOf(app, view);
}

void needlesDrawn(nfs::App* app, u32 view)
{
    needlesOf(app, view);
}

void barGaugesDrawn(nfs::App* app, u32 view)
{
    barGaugesOf(app, view);
}

/* 1/w of a polygon's corners as the driver takes it: under 0 it is 0, and no number 1.  The game held it to 1 as well.
 * Only the headlights' pool goes over that (projectedTriangleOf): its 1/w is the light's depth over the camera's, and
 * from the bumper the light is behind the camera.  Held, all its corners came out 1, the pool lay flat on every
 * triangle, and it jumped for a frame when the clipper's fan began at another corner.  The port's driver draws a 1/w
 * over 1 as it is, and fogs it as it does 1. */
void inverseWsHeld(nfs::App* app, const u32* corners, u32 count)
{
    for (u32 i = 0; i < count; ++i)
    {
        const u32 at = corners[i] + 0xc;
        const float w = app->getMemory<float>(at);
        if (0.0f > w)
            app->getMemory<float>(at) = 0.0f;
        else if (i32(asBits(w)) >= 0x7f800000)
            app->getMemory<float>(at) = 1.0f;
    }
}

void clippedByZ(nfs::App* app, const u32* corners, const u8* codes, u32 any)
{
    port::lists::finish();  // its room in the arena and the edges it cuts by are theirs
    clipByZOf(app, corners, u8(any), codes);
}

u32 pieceTextureMade(nfs::App* app, u32 pieces, u32 record, u32 format, u32 x, u32 y,
                     u32 barArgument)
{
    return pieceTextureOf(app, pieces, record, format, x, y, barArgument);
}

void bouncersDrawn(nfs::App* app)
{
    bouncersOf(app);
}

u32 hudBandBuilt(nfs::App* app, u32 player)
{
    return hudBandOf(app, player);
}

u32 hudInsetSet(nfs::App* app, u32 player, u32 rect)
{
    return hudInsetOf(app, player, rect);
}

void hudRectPlaced(nfs::App* app, u32 view, u32 element, u32 width, u32 height)
{
    placeHudRect(app, view, element, width, height);
}

u32 hudPicturePlaced(nfs::App* app, u32 view)
{
    return placeHudPicture(app, view);
}

u32 hudDialPlaced(nfs::App* app, u32 view)
{
    const DialLayout dial = placeHudDial(app, view);
    return dial.layout;
}

u32 hudPanelPlaced(nfs::App* app, u32 view)
{
    placeHudPanel(app, view);
    return 0;
}

u32 hudTablePlaced(nfs::App* app, u32 view)
{
    return hudTableOf(app, view);
}

// (`view` is an argument the code does not read)
u32 meterDrawn(nfs::App* app, u32, u32 x, u32 y, u32 width,
                                u32 height, u32 lit, u32 corner)
{
    return segmentMeterOf(app, x, y, width, height, lit, corner);
}

u32 startLightsDrawn(nfs::App* app, u32 first, u32 second, u32 third,
                                      u32 fourth, u32 lit)
{
    return startLightsOf(app, first, second, third, fourth, lit);
}

void glareColoursSet(nfs::App* app, u32 first, u32 second)
{
    setGlareColours(app, first, second);
}

u32 transformBufferAllocated(nfs::App* app, u32 size)
{
    return allocateTransformBuffer(app, size);
}

u32 nightColourOf(nfs::App* app, u32 car, u32 colour)
{
    return nightColourOfCar(app, car, colour);
}

void carLightsDrawn(nfs::App* app, u32 car, u32 view)
{
    carLightsOf(app, car, view);
}

void mediumCarLightsDrawn(nfs::App* app, u32 car, u32 view)
{
    mediumCarLightsOf(app, car, view);
}

void detailedCarLightsDrawn(nfs::App* app, u32 car, u32 view)
{
    detailedCarLightsOf(app, car, view);
}

// `first`, as it came: THRASH_drawline leaves none
u32 lineDrawn(nfs::App* app, u32 first, u32 second)
{
    lineOf(app, &app->getMemory<u32>(first), &app->getMemory<u32>(second));
    return first;
}

void lineDrawnOn(nfs::App* app, u32* first, u32* second)
{
    lineOf(app, first, second);
}

void sparksDrawn(nfs::App* app, u32 view)
{
    sparksOf(app, view);
}

u32 squareTextureMade(nfs::App* app, u32 picture, u32* palette,
                                       u32 corners, u32 side, u32 format)
{
    return squareTextureOf(app, picture, palette, corners, side, format);
}

u32 hudFrameBuilt(nfs::App* app, u32 quads, u32 top, u32 left,
                                   u32 bottom, u32 right)
{
    return hudFrameOf(app, quads, left, top, right, bottom);
}

}  // namespace render
}  // namespace nfs3hp

namespace nfs3hp
{
namespace render
{

RoadLightDepth::RoadLightDepth(nfs::App* app) : m_app(app), m_before(port::driver::depthWriting()) {}

RoadLightDepth::~RoadLightDepth()
{
    hold(0);
}

void RoadLightDepth::turn(bool roadLight)
{
    port::driver::setState(m_app, thrash::kStateDepthWrite, roadLight ? 0 : 1);
    m_held = roadLight;
}

}  // namespace render
}  // namespace nfs3hp
