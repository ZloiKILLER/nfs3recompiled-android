#include "native_controls_queue.h"
#include "native_frontend_simviews.h"
#include "native_track.h"
#include "native_carstate.h"
#include "crt.h"
#include "game_settings.h"
#include "native_controls_input.h"
#include "native_collide.h"
#include "native_frontend.h"
#include "native_ea_support.h"
#include "native_frontend_loop.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_showcase.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_view.h"
#include "native_frontend_appwindow.h"
#include "native_load_cardb.h"
#include "native_vertices.h"
#include "port_snd_stream.h"
#include "port_text.h"
#include "native_graphics.h"
#include <nfs3hp.h>
#include <game_float.h>
#include <cstring>
#include <initializer_list>
#include <string>

#include "race_float.h"

/* What was left of the simulation above 0x4b7000, decompiled, and the
 * pan-and-zoom widget's last small functions:
 *
 *   quaternions and matrices  a car's pose mixed and slerped, quaternion to matrix
 *                             and back, nine-float matrices added, scaled and made
 *                             orthonormal again, turned about an axis;
 *   the view pass             a view's record filled and the race's frame drawn
 *                             through it, and the view's projection set;
 *   the replay's panel        the pointer on its four buttons and its keys;
 *   the television director   which camera follows the action in a replay;
 *   small helpers             the sirens' records, the fixed-point angle, a pack's
 *                             directory, the square root, a frame beat;
 *   the view widget           its load, its laid-out state, its empty entry.
 *
 * All of the game's state stays in arena memory.  The x87's arithmetic goes through
 * fp:: in the game's order, operand for operand, each value through a float where
 * the game stores it in one and reads it back: replays stay the same to the bit.
 * What each function leaves in eax is kept where a caller may read it; an address in the
 * game's frame it would leave there is not.
 *
 * Each function a typed core in frontend::simviews (native_frontend_simviews.h), its locals C++'s
 * -- a frame in the arena (fe::Locals) only where a callee still takes the game's
 * memory for one, or the code reads what lies there before writing it -- with versions on
 * host pointers for callers that hold their quaternions and matrices themselves, and a
 * thunk under the game's name where the game's data holds the address.  Other files'
 * typed cores are called as C++; the arc cosine of the runtime too. */
namespace nfs3hp
{

float zoomHalfWidth(nfs::App* app);   // the port's widescreen change, nfs3hp_main.cpp
float zoomHalfHeight(nfs::App* app);  // the same, on a view narrower than 4:3
void wideFogProjection(nfs::App* app);  // the port's wide fog change, native_frontend_raceloop.cpp

namespace
{

using fe::Arena;
using Float = nfs::Extended;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;
using nfs::s64;

/* fld dword, fstp dword. */
Float fldAt(const Arena& arena, u32 address)
{
    return Float(arena.floatAt(address));
}

void fstpAt(Arena& arena, u32 address, Float value)
{
    arena.setFloat(address, float(value));
}

/* fld qword: one of the game's constants. */
Float loadDouble(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

/* A float's bits, as mov dword moves it and push hands it on. */
u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

u32 highWordOf(double value)
{
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    return u32(bits >> 32);
}

/* What a jump reads of fcom's status word after sahf: jb (true unordered), ja. */
bool below(u16 status)
{
    return (status & 0x0100) != 0;
}

bool above(u16 status)
{
    return (status & 0x4100) == 0;
}

void copyWords(Arena& arena, u32 to, u32 from, u32 count)
{
    for (u32 i = 0; i < count; ++i)
        arena.setDword(to + 4 * i, arena.dword(from + 4 * i));
}

/* idiv of a sign-extended dividend: both results, as the game's code has them. */
struct Division
{
    u32 quotient;
    u32 remainder;
};

Division divide(u32 dividend, u32 divisor)
{
    const s64 wide = s64(s32(dividend));
    const s32 by = s32(divisor);
    return { u32(wide / by), u32(wide % by) };
}

/* The game's functions these call. */

/* The car a player's view is on: the replay's if there is one, or the race's. */
constexpr u32 kReplayCars = 0x5e10b8, kRaceCars = 0x5e10b0;

u32 carOf(const Arena& arena, u32 player)
{
    const u32 replay = arena.dword(kReplayCars + 4 * player);
    return replay != 0 ? replay : arena.dword(kRaceCars + 4 * player);
}

/* The camera a player's car has, 0 without a car. */
u32 cameraOfCar(const Arena& arena, u32 player)
{
    const u32 car = carOf(arena, player);
    return car != 0 ? arena.dword(car) : 0;
}

/* The television director's record per player, and the replay panel's state. */
constexpr u32 kDirectorBytes = 0x74;
constexpr u32 kDirectorOn = 0x7cd968;         // the director has the camera
constexpr u32 kDirectorShotStart = 0x7cd96c;
constexpr u32 kDirectorNext = 0x7cd970;       // where it is in kTvCameras
constexpr u32 kDirectorShotLength = 0x7cd974;
constexpr u32 kDirectorAllowed = 0x7cd978;    // kTvCameraKinds words: this camera may be picked
constexpr u32 kTvCameraKinds = 25;
constexpr u32 kTvCameras = 0x55fe68;          // the order they come in
constexpr u32 kTvCameraCount = 21;
constexpr u32 kPanelCameras = 0x55fe44;       // what the panel's camera button goes through
constexpr u32 kPanelCameraCount = 9;
constexpr u32 kCameraTelevision = 15;
constexpr u32 kCameraChase = 9;
constexpr u32 kCameraShortShot = 18;

constexpr u32 kPanelPaused = 0x7cd948;        // a byte
constexpr u32 kPanelSpeed = 0x7cd94c;         // 0 to 3
constexpr u32 kPanelCamera = 0x7cd954;
constexpr u32 kPanelButton = 0x7cd958;        // 0 to 3, the one highlighted
constexpr u32 kPanelRepeat = 0x7cd95c;        // frames before the next key counts
constexpr u32 kPanelCameraChanged = 0x7cd960;
constexpr u32 kPanelCameraWanted = 0x7cd964;
constexpr u32 kRaceClock = 0x7d3684;
constexpr u32 kClockStart = 0x200;            // the clock of a replay's first frame

/* The panel's scan codes. */
constexpr u32 kKeyLeft = 0x4b, kKeyRight = 0x4d, kKeyDown = 0x50, kKeyEnter = 0x1c, kKeyUp = 0x48;

/* The director takes the camera over (the panel's camera kCameraTelevision), for
 * each player: every camera allowed, a shot of the first of the list. */
void startTelevision(nfs::App* app, Arena& arena, u32 players)
{
    for (u32 player = 0; player < players; ++player)
    {
        const u32 record = player * kDirectorBytes;
        arena.setDword(kDirectorOn + record, 1);
        arena.setDword(kDirectorNext + record, 0);
        frontend::simviews::tvStartShot(app, player, arena.dword(kTvCameras));
        for (u32 kind = 0; kind < kTvCameraKinds; ++kind)
            arena.setDword(kDirectorAllowed + record + 4 * kind, 1);
        const u32 camera = arena.dword(kTvCameras + 4 * arena.dword(kDirectorNext + record));
        carstate::cameraSwitched(arena.app(), camera, player);
    }
}

/* A float of those bits, as fld dword reads the stack's word. */
Float fromBits(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

/* The nine words a turn about a row (0x4ea680, 0x4ea820) reads, by their byte offset: the
 * matrix's own, or, when it turns the matrix in place, a copy of them it takes first. */
class TurnSource
{
public:
    TurnSource(const float* matrix, const float* out) : m_matrix(matrix), m_copied(matrix == out)
    {
        if (m_copied)
            std::memcpy(m_copy, out, sizeof m_copy);
    }
    u32 word(u32 at) const
    {
        u32 bits;
        std::memcpy(&bits, m_copied ? &m_copy[at / 4] : &m_matrix[at / 4], sizeof bits);
        return bits;
    }
    Float element(u32 at) const { return fromBits(word(at)); }  // fld dword

private:
    const float* const m_matrix;
    const bool m_copied;
    float m_copy[9];
};

/* A word's bits to the float at `to`, as mov dword moves them. */
void putBits(float* to, u32 bits)
{
    std::memcpy(to, &bits, sizeof bits);
}

}

namespace frontend
{

/* ---------------------------------------------------------------------------
 * Quaternions and matrices
 * ------------------------------------------------------------------------- */

namespace
{

/* 0x4b70f0's work on pointers: a pose mixed between two, each value read after the write before it. */
void blendPose(const float* quatA, const float* quatB, const float* placeA, const float* placeB, u32 tBits,
               float* quatOut, float* placeOut)
{
    const Float t = fromBits(tBits);
    const Float s = fp::sub(1.0, t);
    for (u32 i = 0; i < 4; ++i)
    {
        const Float a = fp::mul(Float(quatA[i]), s);
        quatOut[i] = float(fp::add(a, fp::mul(Float(quatB[i]), t)));
    }
    for (u32 i = 0; i < 2; ++i)
    {
        const Float a = fp::mul(Float(placeA[i]), s);
        placeOut[i] = float(fp::add(a, fp::mul(Float(placeB[i]), t)));
    }
    const Float a = fp::mul(s, Float(placeA[2]));
    placeOut[2] = float(fp::add(a, fp::mul(t, Float(placeB[2]))));
}

/* 0x4b71e0's work on pointers: `from` and `to` slerped by the float of `tBits` into `out`, each read
 * where the code reads it (`to` after the writes before it). */
void slerpQuaternions(nfs::App* app, const float* from, const float* to, u32 tBits, float* out)
{
    constexpr double kNear = 0.0001;  // [0x53ff60]
    const Arena arena(app);
    Float dot = fp::mul(Float(from[1]), Float(to[1]));
    dot = fp::add(dot, fp::mul(Float(from[0]), Float(to[0])));
    dot = fp::add(dot, fp::mul(Float(from[2]), Float(to[2])));
    dot = fp::add(dot, fp::mul(Float(from[3]), Float(to[3])));
    Float cosine = dot;
    const bool negated = above(fp::compare(0.0, cosine));
    float flipped[4] = {};
    if (negated)
    {
        for (u32 i = 0; i < 4; ++i)
            flipped[i] = float(-Float(to[i]));
        cosine = -cosine;
    }
    const auto target = [&](u32 i) { return negated ? Float(flipped[i]) : Float(to[i]); };

    Float fromWeight, toWeight;
    if (above(fp::compare(fp::sub(1.0, cosine), Float(kNear))))
    {
        const Float angle = fp::arcCosine(double(cosine));
        const Float sine = fp::sin(angle);
        const Float t = fromBits(tBits);
        const Float sineFrom = fp::sin(fp::mul(fp::sub(1.0, t), angle));
        const Float sineTo = fp::sin(fp::mul(angle, t));
        const Float reciprocal = fp::div(1.0, sine);
        fromWeight = fp::mul(sineFrom, reciprocal);
        toWeight = fp::mul(reciprocal, sineTo);
    }
    else
    {
        const Float t = fromBits(tBits);
        fromWeight = fp::sub(1.0, t);
        toWeight = t;
    }
    for (u32 i = 0; i < 3; ++i)
    {
        const Float a = fp::mul(Float(from[i]), fromWeight);
        out[i] = float(fp::add(a, fp::mul(target(i), toWeight)));
    }
    const Float a = fp::mul(fromWeight, Float(from[3]));
    out[3] = float(fp::add(a, fp::mul(toWeight, target(3))));
}

/* 0x4b7300's work on pointers: the quaternion `b` negated (its four sign bits flipped byte by byte)
 * where its negative is nearer `a`. */
void nearerQuaternion(const float* a, float* b)
{
    /* A value by itself, the second factor through its float, as the game keeps it. */
    const auto squared = [](Float value) { return fp::mul(value, Float(float(value))); };
    const auto sumOf = [&](u32 i) { return squared(fp::add(Float(a[i]), Float(b[i]))); };
    const auto differenceOf = [&](u32 i) { return squared(fp::sub(Float(a[i]), Float(b[i]))); };
    Float differences = fp::add(differenceOf(1), differenceOf(0));
    Float sums = fp::add(sumOf(1), sumOf(0));
    sums = fp::add(sums, sumOf(2));
    differences = fp::add(differences, differenceOf(2));
    sums = fp::add(sums, sumOf(3));
    differences = fp::add(differences, differenceOf(3));
    if (!below(fp::compare(sums, differences)))
        return;
    u8* const bytes = reinterpret_cast<u8*>(b);
    const u8 highest = u8(bytes[3] ^ 0x80);
    bytes[7] = u8(bytes[7] ^ 0x80);
    bytes[15] = u8(bytes[15] ^ 0x80);
    bytes[3] = highest;
    bytes[11] = u8(bytes[11] ^ 0x80);
}

}  // namespace

/* 0x4b70f0: a pose mixed between two: the quaternions at eax and edx and the
 * places at ebx and ecx, by the float on the stack, into the two out pointers after
 * it.  Plain linear mixes, each read after the write before it. */
void simviews::poseBlend(App* app, u32 quatA, u32 quatB, u32 placeA, u32 placeB, u32 tBits,
                           u32 quatOut, u32 placeOut)
{
    using vertices::vec::floats;
    blendPose(floats(app, quatA), floats(app, quatB), floats(app, placeA), floats(app, placeB), tBits,
              floats(app, quatOut), floats(app, placeOut));
}

void simviews::host::poseBlend(const float* quatA, const float* quatB, const float* placeA, const float* placeB, u32 t,
                           float* quatOut, float* placeOut)
{
    blendPose(quatA, quatB, placeA, placeB, t, quatOut, placeOut);
}

/* 0x4b71e0: quaternion slerp: eax and edx mixed by the float on the stack, into
 * the pointer after it.  The second is negated first when they are more than a
 * quarter turn apart, and two closer than kNear in cosine are mixed linearly. */
void simviews::quatSlerp(App* app, u32 from, u32 to, u32 tBits, u32 out)
{
    using vertices::vec::floats;
    slerpQuaternions(app, floats(app, from), floats(app, to), tBits, floats(app, out));
}

void simviews::host::quatSlerp(App* app, const float* from, const float* to, u32 t, float* out)
{
    slerpQuaternions(app, from, to, t, out);
}

/* 0x4b7300: the quaternion at edx negated if its negative is nearer the one at eax:
 * the squared length of the sum against that of the difference.  The signs go byte
 * by byte, not through the x87. */
void simviews::quatNearer(App* app, u32 a, u32 b)
{
    nearerQuaternion(vertices::vec::floats(app, a), vertices::vec::floats(app, b));
}

void simviews::host::quatNearer(const float* a, float* b)
{
    nearerQuaternion(a, b);
}

namespace simviews
{
namespace host
{

/* 0x4b73c0's work on host pointers: the nine floats at `matrix` made the quaternion's four at `out`,
 * each read where the code reads it -- after the writes before it. */
void quatFromMatrix(App* app, const float* matrix, float* out)
{
    constexpr u32 kHalf = 0x53ff68;
    static const u32 kNextAxis[3] = { 1, 2, 0 };  // the table at 0x4b6a1c
    const auto element = [&](u32 row, u32 column) { return Float(matrix[3 * row + column]); };
    const auto halfAt = [&] { return Float(app->getMemory<float>(kHalf)); };
    const auto rootOf = [&](Float value) {
        return Float(squareRootOf(app, bitsOf(float(value))));
    };
    const auto putBits = [&](u32 k, u32 bits) { std::memcpy(out + k, &bits, sizeof bits); };

    const Float sum = fp::add(fp::add(element(0, 0), element(1, 1)), element(2, 2));
    const float trace = float(sum);
    const u16 status = fp::compare(0.0, Float(trace));
    if (below(status))
    {
        const float root = float(rootOf(fp::add(1.0, Float(trace))));
        const Float half = halfAt();
        const Float halfOverRoot = fp::div(half, Float(root));
        out[3] = float(fp::mul(half, Float(root)));
        const float scale = float(halfOverRoot);
        out[0] = float(fp::mul(fp::sub(element(1, 2), element(2, 1)), Float(scale)));
        out[1] = float(fp::mul(fp::sub(element(2, 0), element(0, 2)), Float(scale)));
        out[2] = float(fp::mul(fp::sub(element(0, 1), element(1, 0)), Float(scale)));
        return;
    }

    u32 i = 0;
    if (above(fp::compare(element(1, 1), element(0, 0))))
        i = 1;
    if (above(fp::compare(element(2, 2), element(i, i))))
        i = 2;
    const u32 j = kNextAxis[i], k = kNextAxis[j];
    const Float others = fp::add(element(j, j), element(k, k));
    const Float root = rootOf(fp::add(fp::sub(element(i, i), others), 1.0));
    float scale = float(root);
    float quat[3];
    quat[i] = float(fp::mul(root, halfAt()));
    if ((bitsOf(scale) & 0x7fffffffu) != 0)
        scale = float(fp::div(halfAt(), Float(scale)));
    const Float s = Float(scale);
    const float w = float(fp::mul(fp::sub(element(j, k), element(k, j)), s));
    quat[j] = float(fp::mul(fp::add(element(i, j), element(j, i)), s));
    quat[k] = float(fp::mul(s, fp::add(element(i, k), element(k, i))));
    putBits(0, bitsOf(quat[0]));
    putBits(1, bitsOf(quat[1]));
    putBits(2, bitsOf(quat[2]));
    putBits(3, bitsOf(w));
}

/* 0x4b7590's work on host pointers (this file's): the quaternion's four floats at `quat`, all
 * read first, made the matrix's nine at `out`. */
void matrixFromQuat(App* app, const float* quat, float* out)
{
    constexpr u32 kTwo = 0x53ff6c;
    const Float two = Float(app->getMemory<float>(kTwo));
    const Float x = Float(quat[0]), y = Float(quat[1]), z = Float(quat[2]), w = Float(quat[3]);
    const Float twoX = fp::mul(x, two);
    const float twoY = float(fp::mul(y, two));
    const float twoZ = float(fp::mul(two, z));
    const float wx = float(fp::mul(w, twoX));
    const float wy = float(fp::mul(w, Float(twoY)));
    const float wz = float(fp::mul(w, Float(twoZ)));
    const float xx = float(fp::mul(twoX, x));
    const Float xy = fp::mul(x, Float(twoY));
    const float xz = float(fp::mul(x, Float(twoZ)));
    const float yy = float(fp::mul(y, Float(twoY)));
    const Float yz = fp::mul(y, Float(twoZ));
    const Float zz = fp::mul(z, Float(twoZ));

    const Float oneLessYy = fp::sub(1.0, Float(yy));
    const Float oneLessXx = fp::sub(1.0, Float(xx));
    out[1] = float(fp::add(xy, Float(wz)));
    out[2] = float(fp::sub(Float(xz), Float(wy)));
    out[3] = float(fp::sub(Float(float(xy)), Float(wz)));
    out[5] = float(fp::add(yz, Float(wx)));
    out[6] = float(fp::add(Float(xz), Float(wy)));
    out[7] = float(fp::sub(Float(float(yz)), Float(wx)));
    out[0] = float(fp::sub(oneLessYy, zz));
    out[4] = float(fp::sub(oneLessXx, zz));
    out[8] = float(fp::sub(oneLessXx, Float(yy)));
}

}  // namespace host
}  // namespace simviews

/* 0x4b73c0: the 3x3 matrix at eax made the quaternion at edx: by its trace when
 * that is above zero, otherwise from its largest diagonal element. */
void simviews::quatFromMatrix(App* app, u32 matrix, u32 out)
{
    simviews::host::quatFromMatrix(app, vertices::vec::floats(app, matrix), vertices::vec::floats(app, out));
}

/* 0x4b7590: the quaternion at eax made the 3x3 matrix at edx. */
void simviews::matrixFromQuat(App* app, u32 quat, u32 out)
{
    simviews::host::matrixFromQuat(app, vertices::vec::floats(app, quat), vertices::vec::floats(app, out));
}

/* 0x4b7680: two 3x3 matrices slerped through quaternions by the float of `t`, the two and the one
 * made where the caller holds them. */
void simviews::host::matrixSlerp(App* app, const float* from, const float* to, u32 t, float* out)
{
    float mixed[4], toQuat[4], fromQuat[4];
    quatFromMatrix(app, from, fromQuat);
    quatFromMatrix(app, to, toQuat);
    quatSlerp(app, fromQuat, toQuat, t, mixed);
    matrixFromQuat(app, mixed, out);
}

namespace
{

/* 0x4b7720's, 0x4b7780's and 0x4b77e0's work on pointers: element by element, each read where
 * the code reads it. */
void subtractMatrices(const float* a, const float* b, float* out)
{
    for (u32 i = 0; i < 9; ++i)
        out[i] = float(fp::sub(Float(a[i]), Float(b[i])));
}

void addMatrices(const float* a, const float* b, float* out)
{
    for (u32 i = 0; i < 9; ++i)
        out[i] = float(fp::add(Float(a[i]), Float(b[i])));
}

void scaleMatrix(const float* matrix, u32 factorBits, float* out)
{
    const Float factor = fromBits(factorBits);
    for (u32 i = 0; i < 8; ++i)
        out[i] = float(fp::mul(Float(matrix[i]), factor));
    out[8] = float(fp::mul(factor, Float(matrix[8])));
}

}  // namespace

/* 0x4b7720: the 3x3 matrix at ebx is eax minus edx. */
void simviews::matrixSubtract(App* app, u32 a, u32 b, u32 out)
{
    using vertices::vec::floats;
    subtractMatrices(floats(app, a), floats(app, b), floats(app, out));
}

/* 0x4b7780: the 3x3 matrix at ebx is eax plus edx. */
void simviews::matrixAdd(App* app, u32 a, u32 b, u32 out)
{
    using vertices::vec::floats;
    addMatrices(floats(app, a), floats(app, b), floats(app, out));
}

/* 0x4b77e0: the 3x3 matrix at eax times the float on the stack, into the pointer
 * after it. */
void simviews::matrixScale(App* app, u32 matrix, u32 factorBits, u32 out)
{
    using vertices::vec::floats;
    scaleMatrix(floats(app, matrix), factorBits, floats(app, out));
}

/* 0x4b7840: the 3x3 matrix at eax made orthonormal again: M = M (M'M)^-1/2, the
 * root by edx terms -- 10 at the least -- of its binomial series, with coefficients
 * at 0x55fdcc. */
void simviews::matrixOrthonormalise(App* app, u32 matrix, u32 termsAsked)
{
    constexpr u32 kIdentity = 0x564498;
    constexpr u32 kCoefficients = 0x55fdcc;
    using vertices::vec::floats;
    const u32 terms = s32(termsAsked) > 10 ? termsAsked : 10;
    float identity[9], term[9], excess[9], power[9], sum[9];
    const float limit = float(Float(s32(terms)));

    float* const m = floats(app, matrix);
    vertices::vec::transpose(m, term);
    vertices::vec::multiply(term, m, term);
    std::memcpy(identity, floats(app, kIdentity), sizeof identity);
    subtractMatrices(term, identity, excess);
    std::memcpy(power, floats(app, kIdentity), sizeof power);
    std::memcpy(sum, power, sizeof sum);
    for (u32 i = 1; below(fp::compare(Float(s32(i)), Float(limit))); ++i)
    {
        vertices::vec::multiply(power, excess, power);
        scaleMatrix(power, app->getMemory<u32>(kCoefficients + 4 * i), term);
        addMatrices(sum, term, sum);
    }
    vertices::vec::multiply(m, sum, m);
}

/* 0x4b79c0: the 3x3 matrix at eax turned a quarter: the second row is the third,
 * the third the second's negative. */
void simviews::matrixQuarterTurn(App* app, u32 matrix)
{
    host::matrixQuarterTurn(vertices::vec::floats(app, matrix));
}

void simviews::host::matrixQuarterTurn(float* matrix)
{
    for (u32 i = 0; i < 3; ++i)
    {
        const Float second = Float(matrix[3 + i]);
        const Float third = Float(matrix[6 + i]);
        matrix[3 + i] = float(third);
        matrix[6 + i] = float(-second);
    }
}

namespace
{

/* 0x4ea680's work on pointers: the nine floats of `matrix` turned about their first row by the float
 * at `angle` into `out`, which may be `matrix`. */
void turnFirstRow(nfs::App* app, const float* matrix, const float* angle, float* out)
{
    const TurnSource source(matrix, out);
    float sineOfAngle, cosineOfAngle;
    simcameras::host::sineCosine(app, angle, &sineOfAngle, &cosineOfAngle);
    const Float sine = Float(sineOfAngle), cosine = Float(cosineOfAngle);
    putBits(out, source.word(0));
    putBits(out + 1, source.word(4));
    putBits(out + 2, source.word(8));
    for (u32 at = 0; at < 12; at += 4)
    {
        const Float a = fp::mul(source.element(12 + at), cosine);
        out[3 + at / 4] = float(fp::sub(a, fp::mul(source.element(24 + at), sine)));
    }
    for (u32 at = 0; at < 12; at += 4)
    {
        const Float a = fp::mul(source.element(24 + at), cosine);
        out[6 + at / 4] = float(fp::add(a, fp::mul(source.element(12 + at), sine)));
    }
}

/* 0x4ea820's work on pointers, as turnFirstRow's: about the last row. */
void turnLastRow(nfs::App* app, const float* matrix, const float* angle, float* out)
{
    const TurnSource source(matrix, out);
    float sineOfAngle, cosineOfAngle;
    simcameras::host::sineCosine(app, angle, &sineOfAngle, &cosineOfAngle);
    const Float sine = Float(sineOfAngle), cosine = Float(cosineOfAngle);
    for (u32 at = 0; at < 12; at += 4)
    {
        const Float a = fp::mul(source.element(at), cosine);
        out[at / 4] = float(fp::sub(a, fp::mul(source.element(12 + at), sine)));
    }
    for (u32 at = 0; at < 12; at += 4)
    {
        const Float a = fp::mul(source.element(12 + at), cosine);
        out[3 + at / 4] = float(fp::add(a, fp::mul(source.element(at), sine)));
    }
    putBits(out + 6, source.word(24));
    putBits(out + 7, source.word(28));
    putBits(out + 8, source.word(32));
}

}  // namespace

/* 0x4ea680: the 3x3 matrix at eax turned about its first row, by the angle on the
 * stack (handed on by its address), into the pointer after it, which may be the matrix
 * itself. */
void simviews::turnAboutFirstRow(App* app, u32 matrix, u32 angleAt, u32 out)
{
    using vertices::vec::floats;
    turnFirstRow(app, floats(app, matrix), floats(app, angleAt), floats(app, out));
}

void simviews::host::turnAboutFirstRow(App* app, const float* matrix, const float* angle, float* out)
{
    turnFirstRow(app, matrix, angle, out);
}

/* 0x4ea820: the 3x3 matrix at eax turned about its last row, as 0x4ea680. */
void simviews::turnAboutLastRow(App* app, u32 matrix, u32 angleAt, u32 out)
{
    using vertices::vec::floats;
    turnLastRow(app, floats(app, matrix), floats(app, angleAt), floats(app, out));
}

void simviews::host::turnAboutLastRow(App* app, const float* matrix, const float* angle, float* out)
{
    turnLastRow(app, matrix, angle, out);
}

/* 0x4ea920: the square root of the float on the stack, onto the x87's. */
nfs::ExtendedResult simviews::squareRootOf(App*, u32 value)
{
    return fp::sqrt(fromBits(value));
}

/* ---------------------------------------------------------------------------
 * A view's pass
 * ------------------------------------------------------------------------- */

/* 0x4bc470: a view's pass: eax the pass (0 or 1 draw), edx, ebx, ecx and the word
 * on the stack what the view's record keeps, the frame drawn through it. */
nfs::u32 simviews::viewPass(App* app, u32 pass, u32 record4, u32 record68, u32 record6c,
                          u32 record70)
{
    constexpr u32 kView = 0x7a3d14;
    constexpr u32 kFirstShare = 0x560094, kSecondShare = 0x560098;
    constexpr float kFourFifths = 0.8f, kOneFifth = 0.2f;
    Arena arena(app);
    rendercars::arenaRewind(app);
    arena.setDword(kView, pass);
    arena.setDword(kView + 4, record4);
    arena.setDword(kView + 0x68, record68);
    arena.setDword(kView + 0x70, record70);
    arena.setDword(kView + 0x6c, record6c);
    carstate::cameraViewChosen(arena.app(), kView, 0);
    collide::setViewMirrored(arena.app(), kView);
    if (pass == 0)
    {
        arena.setDword(kFirstShare, bitsOf(kFourFifths));
        arena.setDword(kSecondShare, bitsOf(kOneFifth));
    }
    else if (pass == 1)
    {
        arena.setDword(kFirstShare, bitsOf(kOneFifth));
        arena.setDword(kSecondShare, 0);
    }
    else
    {
        return 0;
    }
    track::ambientAround(arena.app(), kView);
    graphics::raceFrameDrawn(app, pass);
    carstate::cameraViewChosen(arena.app(), kView, 2);
    const u32 first = arena.dword(0x7a3cf0), second = arena.dword(0x7a3cf4);
    (void)second;
    collide::listDrawnMirrored(app, kView, first);
    return kView;
}

/* 0x4dbde0: the projection of the view at eax: the first's own, or each player's,
 * and a racing zoom camera's scales (the port's zoomHalfWidth keeps pixels square on
 * a wide view, zoomHalfHeight on a narrow one). */
nfs::u32 simviews::setView(App* app, u32 view)
{
    constexpr u32 kCarZoom = 0x54;
    constexpr u32 kScaleX = 0x56009c, kScaleY = 0x5600a0, kAspect = 0x54972c;
    Arena arena(app);
    if (arena.dword(view) == 1)
    {
        const u32 notMirrored = gameSettings(arena).mirrored == 0 ? 1 : 0;
        const u32 fov = rendereffects::defaultFieldOfView(app);
        return raceloop::useWithProjection(app, 0x7cdb48, fov, notMirrored);
    }
    const bool split = gameSettings(arena).playMode == 1;
    const u32 mirrored = gameSettings(arena).mirrored;
    const u32 fov = rendereffects::defaultFieldOfView(app);
    const u32 viewport = split ? 0x7cda80 + (arena.dword(view + 4) << 5) : 0x7cdb88;
    raceloop::useWithProjection(app, viewport, fov, mirrored);

    u32 car = carOf(arena, arena.dword(view + 4));
    if ((arena.dword(car + kCarZoom) & 0x7fffffffu) == 0)
        return car;
    car = carOf(arena, arena.dword(view + 4));
    const Float scaleX = fp::mul(Float(zoomHalfWidth(app)), fldAt(arena, car + kCarZoom));
    car = carOf(arena, arena.dword(view + 4));
    fstpAt(arena, kScaleX, scaleX);
    const Float scaleY = fp::mul(fp::mul(-Float(zoomHalfHeight(app)), fldAt(arena, car + kCarZoom)),
                                 loadDouble(arena, kAspect));
    const u32 flip = gameSettings(arena).mirrored;
    fstpAt(arena, kScaleY, scaleY);
    if (flip != 0)
        arena.setByte(kScaleX + 3, u8(arena.byte(kScaleX + 3) ^ 0x80));
    wideFogProjection(app);  // the zoom's scales, not the angle's
    return car;
}

/* 0x4d5720: nothing of its own: the race frame's end, 0x434a90, every register as it
 * came; called directly, for what it leaves in eax is this function's. */
nfs::u32 simviews::raceFrameEnd(App* app)
{
    collide::fogColour(app);
    return 1;
}

/* ---------------------------------------------------------------------------
 * The replay's panel
 * ------------------------------------------------------------------------- */

/* 0x4bd4d0: the pointer on the replay's panel: inside it the button under it is
 * highlighted; a press inside, no sooner than 0x20 ticks after the last, is the
 * buttons' word; anything else 0. */
nfs::u32 simviews::panelPointer(App* app)
{
    constexpr u32 kPanelLeft = 0x7497d8, kPanelTop = 0x7497dc, kPanelRight = 0x7497e0, kPanelBottom = 0x7497e4;
    constexpr u32 kFirstEnd = 0x540198, kSecondEnd = 0x5401a0;
    constexpr double kThirdEnd = 0.72;  // [0x5401a8]
    constexpr u32 kTicks = 0x79c1a4, kNextPress = 0x55febc;
    constexpr u32 kPressGap = 0x20;
    Arena arena(app);
    const auto floatOfInteger = [](u32 value) { return float(Float(s32(value))); };
    const float left = floatOfInteger(arena.dword(kPanelLeft));
    const float right = floatOfInteger(arena.dword(kPanelRight));
    const float top = floatOfInteger(arena.dword(kPanelTop));
    const float bottom = floatOfInteger(arena.dword(kPanelBottom));
    u32 buttons = 0, mouseX = 0, mouseY = 0;
    controls::host::mouseRead(app, &buttons, &mouseX, &mouseY, nullptr);
    // The pointer's hot spot: zero where menuwidgets::pointerHotSpot leaves it.
    u32 hotX = 0, hotY = 0;
    menuwidgets::pointerHotSpot(app, &hotX, &hotY);
    const float x = floatOfInteger(mouseX - hotX + 7);
    const float y = floatOfInteger(mouseY - hotY + 1);
    const bool inside = !below(fp::compare(Float(x), Float(left))) && !above(fp::compare(Float(x), Float(right)))
                        && !below(fp::compare(Float(y), Float(top))) && !above(fp::compare(Float(y), Float(bottom)));
    if (inside)
    {
        const Float width = fp::sub(Float(right), Float(left));
        const Float first = fp::add(fp::mul(width, loadDouble(arena, kFirstEnd)), Float(left));
        const float second = float(fp::add(fp::mul(width, loadDouble(arena, kSecondEnd)), Float(left)));
        const float third = float(fp::add(Float(left), fp::mul(width, Float(kThirdEnd))));
        u32 button = 3;
        if (below(fp::compare(Float(x), first)))
            button = 0;
        else if (below(fp::compare(Float(x), Float(second))))
            button = 1;
        else if (below(fp::compare(Float(x), Float(third))))
            button = 2;
        arena.setDword(kPanelButton, button);
    }
    if (buttons != 0 && inside)
    {
        const u32 ticks = arena.dword(kTicks);
        if (s32(ticks) > s32(arena.dword(kNextPress)))
        {
            arena.setDword(kNextPress, ticks + kPressGap);
            return buttons;
        }
    }
    return u32(0);
}

/* 0x4bd640: the replay's panel each frame: a camera asked for last frame made
 * current for each player, then one key: left and right move the highlight, down
 * takes the button a step back -- the camera before, the speed below -- and Enter,
 * up or a click a step on, or leaves the replay; both toggle the pause. */
void simviews::panelKeys(App* app)
{
    constexpr u32 kDirectorWanted = 0x7d36a8;
    Arena arena(app);
    const auto pressed = [&](u32 key) { return controls::keyDownNow(app, key, 1); };
    const u32 players = gameSettings(arena).playMode == 1 ? 2 : 1;

    const u32 wanted = arena.dword(kPanelCameraWanted);
    if (s32(wanted) > 0 && arena.dword(kPanelCameraChanged) != 0)
    {
        arena.setDword(kPanelCamera, wanted);
        for (u32 player = 0; player < players; ++player)
        {
            arena.setDword(kDirectorOn + player * kDirectorBytes, 0);
            carstate::cameraSwitched(arena.app(), arena.dword(kPanelCameras + 4 * arena.dword(kPanelCamera)), player);
            if (arena.dword(kPanelCameras + 4 * arena.dword(kPanelCamera)) == kCameraChase)
            {
                carstate::chaseNodePicked(arena.app(), player);
            }
        }
    }

    const u32 repeat = arena.dword(kPanelRepeat);
    arena.setDword(kPanelCameraChanged, 0);
    if (s32(repeat) > 0)
    {
        arena.setDword(kPanelRepeat, repeat - 1);
    }
    else if (pressed(kKeyLeft) != 0)
    {
        const u32 button = arena.dword(kPanelButton);
        if (s32(button) > 0)
            arena.setDword(kPanelButton, button - 1);
        raceloop::pointerAtChoice(app, arena.dword(kPanelButton));
    }
    else if (pressed(kKeyRight) != 0)
    {
        const u32 button = arena.dword(kPanelButton);
        if (s32(button) < 3)
            arena.setDword(kPanelButton, button + 1);
        raceloop::pointerAtChoice(app, arena.dword(kPanelButton));
    }
    else if (pressed(kKeyDown) != 0)
    {
        const u32 button = arena.dword(kPanelButton);
        arena.setDword(kPanelRepeat, 8);
        if (button == 0)
        {
            const u32 previous = arena.dword(kPanelCamera) - 1;
            arena.setDword(kPanelCameraChanged, 1);
            arena.setDword(kPanelCamera, previous);
            if (s32(previous) < 0)
                arena.setDword(kPanelCamera, kPanelCameraCount - 1);
            const u32 camera = arena.dword(kPanelCamera);
            arena.setDword(kPanelCameraWanted, camera);
            if (arena.dword(kPanelCameras + 4 * camera) == kCameraTelevision)
                startTelevision(app, arena, players);
        }
        else if (button == 1)
        {
            const u32 speed = arena.dword(kPanelSpeed) - 1;
            arena.setDword(kPanelSpeed, speed);
            if (s32(speed) < 0)
                arena.setDword(kPanelSpeed, 3);
        }
        else if (button == 2)
        {
            arena.setByte(kPanelPaused, u8(arena.byte(kPanelPaused) ^ 1));
        }
    }
    else if (pressed(kKeyEnter) != 0 || pressed(kKeyUp) != 0 || panelPointer(app) != 0)
    {
        const u32 button = arena.dword(kPanelButton);
        arena.setDword(kPanelRepeat, 8);
        if (button == 0)
        {
            const Division next = divide(arena.dword(kPanelCamera) + 1, kPanelCameraCount);
            arena.setDword(kPanelCameraChanged, 1);
            arena.setDword(kPanelCamera, next.remainder);
            const u32 camera = arena.dword(kPanelCameras + 4 * next.remainder);
            arena.setDword(kPanelCameraWanted, next.remainder);
            if (camera == kCameraTelevision)
                startTelevision(app, arena, players);
        }
        else if (button == 1)
        {
            const Division next = divide(arena.dword(kPanelSpeed) + 1, 4);
            arena.setDword(kPanelSpeed, next.remainder);
        }
        else if (button == 2)
        {
            arena.setByte(kPanelPaused, u8(arena.byte(kPanelPaused) ^ 1));
        }
        else if (button == 3)
        {
            arena.setDword(kPanelRepeat, 0x18);
            port::text::menuKeyOf(app, 1u);
            raceloop::stop(app);
        }
    }

    if (arena.dword(kDirectorWanted) != 0)
        simopponents::camerasStep(app);
}

/* ---------------------------------------------------------------------------
 * The television director
 * ------------------------------------------------------------------------- */

/* 0x4bdb60: player eax's camera made edx, and a new shot begun whatever it was. */
void simviews::tvSetCamera(App* app, u32 player, u32 camera)
{
    Arena arena(app);
    tvStartShot(app, player, camera);
    const u32 current = cameraOfCar(arena, player);
    if (current == camera)
        return;
    carstate::cameraSwitched(arena.app(), camera, player);
    if (camera == kCameraChase)
    {
        carstate::chaseNodePicked(arena.app(), player);
    }
}

/* 0x4bdbd0: player eax's next shot: with the director on, the next camera of the
 * list that is allowed; otherwise a new shot of the camera the player's car has. */
void simviews::tvNextCamera(App* app, u32 player)
{
    Arena arena(app);
    const u32 record = player * kDirectorBytes;
    if (arena.dword(kDirectorOn + record) == 0)
    {
        tvStartShot(app, player, cameraOfCar(arena, player));
        return;
    }
    u32 camera;
    do
    {
        app->safepoint();
        const u32 next = divide(arena.dword(kDirectorNext + record) + 1, kTvCameraCount).remainder;
        arena.setDword(kDirectorNext + record, next);
        camera = arena.dword(kTvCameras + 4 * next);
    } while (arena.dword(kDirectorAllowed + record + 4 * camera) == 0);
    tvSetCamera(app, player, camera);
}

/* 0x4bdc70: 1 when player eax's shot has run its length. */
nfs::u32 simviews::tvShotOver(App* app, u32 player)
{
    Arena arena(app);
    const u32 record = player * kDirectorBytes;
    const u32 elapsed = arena.dword(kRaceClock) - kClockStart - arena.dword(kDirectorShotStart + record);
    return u32(s32(elapsed) > s32(arena.dword(kDirectorShotLength + record)) ? 1 : 0);
}

/* 0x4bdcc0: player's shot begins now, as long as camera's are. */
void simviews::tvStartShot(App* app, u32 player, u32 camera)
{
    Arena arena(app);
    const u32 record = player * kDirectorBytes;
    arena.setDword(kDirectorShotStart + record, arena.dword(kRaceClock) - kClockStart);
    arena.setDword(kDirectorShotLength + record, camera == kCameraShortShot ? 0xa0 : 0x140);
}

/* 0x4bdd10: the largest of ebx rows of column eax of the replay's table of what
 * happens when, from row edx on: the two counters left where they stop. */
nfs::u32 simviews::tvBusiest(App* app, u32 column, u32 row, u32 count)
{
    constexpr u32 kEvents = 0x7c3f48;
    constexpr u32 kRows = 600;
    Arena arena(app);
    u32 largest = 0;
    for (; s32(row) < s32(kRows) && s32(count) > 0; --count, ++row)
    {
        const u32 value = arena.dword(kEvents + (row << 6) + column * 4);
        if (s32(value) > s32(largest))
            largest = value;
    }
    return largest;
}

/* 0x4bdd70: the director's choice for player eax each frame: by the busiest thing
 * coming in the replay's table, some cameras ruled out, a new shot if the one running
 * has run out or its camera may no longer be used. */
void simviews::tvDirect(App* app, u32 player)
{
    constexpr u32 kTicksPerRow = 0x78;
    constexpr u32 kRows = 600;
    constexpr u32 kNoSpot = 0xffffffff;
    constexpr u32 kCarRecord = 4, kCarNoChase = 0x998;
    Arena arena(app);
    const u32 record = player * kDirectorBytes;
    const u32 clock = arena.dword(kRaceClock) - kClockStart;
    const u32 row = divide(s32(clock) < 0 ? 0 : clock, kTicksPerRow).quotient;
    const u32 over = tvShotOver(app, player);
    const u32 column = gameSettings(arena).viewedPlayer;
    if (s32(row) >= s32(kRows))
        return;
    for (u32 kind = 0; kind < kTvCameraKinds; ++kind)
        arena.setDword(kDirectorAllowed + record + 4 * kind, 1);
    const u32 rows = divide(arena.dword(kDirectorShotLength + record), kTicksPerRow).quotient;
    // Its edx and ebx (where it stopped) are read by nothing here.
    const u32 busiest = tvBusiest(app, column, row, rows);

    const auto rule = [&](std::initializer_list<u32> kinds) {
        for (const u32 kind : kinds)
            arena.setDword(kDirectorAllowed + record + 4 * kind, 0);
    };
    const u32 event = busiest - 3;
    switch (event)
    {
    case 0:
        rule({ 1 });
        break;
    case 1:
        rule({ 10, 12, 13, 11 });
        break;
    case 2:
        rule({ 10, 12, 13, 7 });
        break;
    case 3:
        rule({ 8, 18, 11, 7, 10 });
        break;
    case 4:
        rule({ 11, 10, 12, 13, 9 });
        break;
    case 6:
    {
        const u32 spot = carstate::spotNearestTo(arena.app(), player);
        if (spot == kNoSpot && over == 0)
            return;
        tvSetCamera(app, player, kCameraShortShot);
        return;
    }
    default:
    {
        if (over == 0)
            return;
        const u32 car = carOf(arena, player);
        if (arena.dword(arena.dword(car + kCarRecord) + kCarNoChase) != 0)
            arena.setDword(kDirectorAllowed + record + 4 * kCameraChase, 0);
        tvNextCamera(app, player);
        return;
    }
    }
    const u32 camera = arena.dword(kTvCameras + 4 * arena.dword(kDirectorNext + record));
    if (arena.dword(kDirectorAllowed + record + 4 * camera) != 0 && over == 0)
        return;
    tvNextCamera(app, player);
}

/* ---------------------------------------------------------------------------
 * Small helpers
 * ------------------------------------------------------------------------- */

/* 0x4be000: 1 for a digit or a sign, 0 for anything else (its caller reads the low byte of the answer). */
nfs::u32 simviews::isNumberCharacter(App*, u32 value)
{
    const u8 character = u8(value);
    const bool number = (character >= '0' && character <= '9') || character == '-' || character == '+';
    return number ? 1u : 0u;
}

/* 0x4be1a0: 0 on one half-tick of every 32 / eax (the clock's, edx further on),
 * 1 on the others. */
nfs::u32 simviews::offBeat(App* app, u32 rate, u32 offset)
{
    Arena arena(app);
    const s32 clock = s32(arena.dword(kRaceClock));
    const u32 tick = u32((clock - (clock >> 31)) >> 1) + offset;
    const u32 period = divide(0x20, rate).quotient;
    const u32 remainder = divide(tick, period).remainder;
    return u32(remainder != 0 ? 1 : 0);
}

/* The sirens: a record of 80 bytes per car that has one on. */
constexpr u32 kSirens = 0x7dd850;
constexpr u32 kSirenBytes = 80;

/* 0x4c9dd0: siren eax on, at track node edx, on side ebx (past the sixth the far
 * row of the node's heights), from clock ecx: its two ends and its normal. */
nfs::u32 simviews::sirenOn(App* app, u32 index, u32 node, u32 side, u32 clock)
{
    constexpr u32 kUpBits[3] = {0, 0x3f800000, 0};  // nfs3.exe 0x4c9a70: 0, 1, 0
    constexpr u32 kNodes = 0x5dd948;
    constexpr u32 kNodeBytes = 36;
    constexpr u32 kHalf = 0x540360;
    constexpr double kHeightTimes = 4.0;  // [0x540368]
    constexpr double kHeightUnit = 1.52587890625e-05;  // [0x540370]
    using vertices::vec::floats;
    Arena arena(app);
    float up[3], line[3], farEnd[3], nearEnd[3];
    std::memcpy(up, kUpBits, sizeof up);
    const u32 nodeAt = arena.dword(kNodes) + node * kNodeBytes;
    const u32 raised = u32(arena.byte(nodeAt + (s32(side) < 7 ? 0x17 : 0x1b))) << 15;

    // One end of the node's side, into esi's floats.
    simcameras::host::placeInLane(app, node, side, 0, nearEnd);
    const u32 siren = kSirens + index * kSirenBytes;
    std::memcpy(floats(app, siren + 0x28), nearEnd, sizeof nearEnd);
    simcameras::host::placeInLane(app, node, side, 1, farEnd);
    std::memcpy(floats(app, siren + 0x1c), farEnd, sizeof farEnd);

    const Float height = fp::mul(fp::mul(Float(s32(raised)), Float(kHeightTimes)), Float(kHeightUnit));
    copyWords(arena, siren + 4, siren + 0x28, 3);
    const Float half = loadDouble(arena, kHalf);
    fstpAt(arena, siren + 8, fp::add(fldAt(arena, siren + 8), half));
    copyWords(arena, siren + 0x10, siren + 0x1c, 3);
    arena.setDword(siren, 1);
    const Float farY = fldAt(arena, siren + 0x14), farX = fldAt(arena, siren + 0x10), farZ = fldAt(arena, siren + 0x18);
    fstpAt(arena, siren + 0x48, height);
    arena.setDword(siren + 0x34, node);
    const Float lineX = fp::sub(farX, fldAt(arena, siren + 4));
    const Float lineZ = fp::sub(farZ, fldAt(arena, siren + 0xc));
    line[0] = float(lineX);
    line[2] = float(lineZ);
    arena.setDword(siren + 0x38, side);
    const Float raisedY = fp::add(half, farY);
    arena.setDword(siren + 0x4c, clock);
    fstpAt(arena, siren + 0x14, raisedY);
    line[1] = float(fp::sub(raisedY, fldAt(arena, siren + 8)));

    vertices::vec::normalise(line);
    simcameras::host::cross(line, up, floats(app, siren + 0x3c));
    // The code leaves in eax the address past `line` in its frame (the cross product's), which no caller
    // reads: 0 here.
    return 0;
}

/* 0x4c9f50: siren eax off. */
nfs::u32 simviews::sirenOff(App* app, u32 index)
{
    Arena arena(app);
    const u32 offset = index * kSirenBytes;
    arena.setDword(kSirens + offset, 0);
    return offset;
}

/* 0x4ea570: the angle of (edx, eax) in 16-bit fixed point, 0x10000 to the turn:
 * an octant's from the table at 0x5679bc, by the 32-bit ratio of the smaller to the
 * larger, interpolated. */
nfs::u32 simviews::angle(App* app, u32 y, u32 x)
{
    constexpr u32 kArcTangents = 0x5679bc;
    Arena arena(app);
    u32 octant = 0;
    if (s32(x) < 0)
    {
        octant = 2;
        x = 0 - x;
    }
    if (s32(y) < 0)
    {
        y = 0 - y;
        octant |= 4;
    }
    u32 angle;
    if (y == x)
    {
        angle = 0x2000;
    }
    else
    {
        if (s32(x) < s32(y))
        {
            const u32 larger = y;
            octant |= 1;
            y = x;
            x = larger;
        }
        // y shifted left by 0x20 into 64 bits (low word 0, high word y), over x: it touches
        // neither memory nor registers, a plain call.
        const u32 ratio = port::stream::divide64(0, y, x);
        const u32 entry = (ratio >> 24) * 4;
        const u32 fraction = (ratio >> 8) & 0xffff;
        const u32 from = arena.dword(kArcTangents + entry);
        const u32 step = ((arena.dword(kArcTangents + entry + 4) - from) * fraction) >> 16;
        angle = from + step;
    }
    switch (octant)
    {
    case 1:
        return u32(0x4000 - angle);
    case 2:
        return u32(0x8000 - angle);
    case 3:
        return u32(angle + 0x4000);
    case 4:
        return u32(0 - angle);
    case 5:
        return u32(angle - 0x4000);
    case 6:
        return u32(angle - 0x8000);
    case 7:
        return u32(0 - angle - 0x4000);
    default:
        return angle;
    }
}

/* 0x4ea654: how many entries the pack at eax has. */
nfs::u32 simviews::packCount(App* app, u32 pack)
{
    Arena arena(app);
    return arena.dword(pack + 8);
}

/* 0x4ea658: entry edx of the pack at eax, or 0 past its end. */
nfs::u32 simviews::packEntry(App* app, u32 pack, u32 entry)
{
    Arena arena(app);
    if (entry >= arena.dword(pack + 8))
        return u32(0);
    return u32(pack + arena.dword(pack + entry * 8 + 0x14));
}

/* ---------------------------------------------------------------------------
 * The view widget
 * ------------------------------------------------------------------------- */

/* 0x43bcc0: where on the car's interior picture its map starts, by car eax: the
 * car's record says, 0x80 without one. */
nfs::u32 simviews::interiorMapX(App* app, u32 car)
{
    constexpr u32 kNoCar = 0x80;
    Arena arena(app);
    const u32 record = load::recordAt(app, car);
    return record == 0 ? kNoCar : u32(arena.word(record + 0x38c));
}

/* 0x465320: the widget's table's +0x10: the item at eax, shown now, placed: its
 * view of 320 by 192 from where the item stands. */
nfs::u32 simviews::viewLaidOut(App* app, u32 item)
{
    Arena arena(app);
    // The game's code hands it 0x21 in edx too, which it does not read: there as the code has it.
    if (loop::shownNow(app, item) != 0)
    {
        arena.setWord(item + 0x1e, 0x140);
        arena.setWord(item + 0x20, 0xc0);
        arena.setWord(item + 0x1c, arena.word(item + 6));
        arena.setWord(item + 0x1a, arena.word(item + 8));
    }
    return u32(0);
}

/* 0x465360: the widget's table's +4: nothing. */
nfs::u32 simviews::viewNoEntry(App*, u32 item)
{
    return item;
}

/* 0x465370: the widget's table's +0: the showcase's car's interior picture loaded
 * and the view set back; on the credits' screen the picture by its number. */
nfs::u32 simviews::viewLoadCar(App* app)
{
    constexpr u32 kCar = 0x664798, kCarShown = 0x678940;
    constexpr u32 kFileFormat = 0x53ab3c, kCredits = 0x53ab48, kNumberedFormat = 0x53ab54, kFolderFormat = 0x53ab60;
    constexpr u32 kInteriorRoot = 0x7a3234, kCarsRoot = 0x7a28b4;
    constexpr u32 kPanBase = 0x55a438, kMapOffsetX = 0x55a43c, kMapOffsetY = 0x55a440;
    constexpr u32 kPanX = 0x678954, kPanY = 0x678958;
    constexpr float kFullScale = 1.0f;
    Arena arena(app);
    // The picture's file's name and its folder are host strings.
    const auto formatted = [&](u32 format, const arena::Words& words) {
        std::string text = crt::host::format(app, format, words);
        return text;
    };
    const auto stringAt = [&](u32 address) {
        std::string text;
        for (std::uint8_t c = arena.byte(address); c != 0; c = arena.byte(++address))
            text += char(c);
        return text;
    };
    const u32 carFolder = load::folderOf(app, arena.dword(kCar));
    arena.setDword(kCarShown, arena.dword(kCar));
    const u32 stem = showcase::carFileStem(app, arena.dword(kCar));
    std::string file = formatted(kFileFormat, arena::Words{stem});
    std::string folder;
    const u32 menu = loop::currentMenuName(app);
    if (crt::strcmp(arena.app(), menu, kCredits) == 0)
    {
        file = formatted(kNumberedFormat, arena::Words{arena.dword(kCar)});
        folder = stringAt(kInteriorRoot);
    }
    if (load::flag4Of(arena.app(), arena.dword(kCar)) != 0)
        folder = formatted(kFolderFormat, arena::Words{kCarsRoot, carFolder});
    else
        folder = stringAt(kInteriorRoot);
    // The game's code hands it the ebx it has and 1.0 in ecx too, which it does not read.
    view::makeTiles(app, file.c_str(), folder.c_str());
    arena.setDword(kPanBase, bitsOf(kFullScale));
    arena.setDword(kMapOffsetY, 0);
    const u32 mapX = interiorMapX(app, arena.dword(kCar));
    arena.setDword(kMapOffsetX, mapX);
    // The trace (compiled out), which reads none of the words the code pushes for it; it leaves eax as it
    // came, the map's x, which is this function's.
    ea::traceOff(app);
    arena.setDword(kPanY, 0);
    arena.setDword(kPanX, bitsOf(kFullScale));
    return mapX;
}

}

}
