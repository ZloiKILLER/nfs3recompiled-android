#include "game_settings.h"
#include "native_aidrive.h"
#include "native_collide.h"
#include "native_controls_input.h"
#include "native_controls_queue.h"
#include "native_controls_race.h"
#include "native_ea_files.h"
#include "native_ea_memory.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simroad.h"
#include "native_frontend_simcameras.h"
#include "native_game.h"
#include "native_graphics.h"
#include "native_handling.h"
#include "native_arena.h"
#include "native_raceload.h"
#include "native_racestart.h"
#include "native_track.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "crt.h"
#include "port_lists.h"
#include "port_thrash.h"
#include "native_render.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <cstring>
#include <optional>
#include <type_traits>

#include "race_float.h"

/* The game's collisions -- car with car, car with the track's walls, car with
 * the track's objects -- the COLL file of a track's objects, and the drawing
 * code that follows them in nfs3.exe: render states, the polygon lists'
 * drawers, the race's mouse pointer, and
 * the text lines of the race's messages.  The game's code calls each by the name it has here.
 *
 * A car's record, as the collisions read it: its position at 0x98 (three
 * floats), its axes -- forward, up, right, three floats each -- at 0xc0,
 * 0xcc and 0xd8, its box's half sizes at 0x114, 0x118 and 0x11c, its mass's
 * share at 0xb0, its speed at 0xa4 (three floats), the radius it is tested
 * by at 0x120, the track polygon it is on at 0x0c (the polygon's corners,
 * 16.16 fixed points, at 0x24 to 0x5c of the record), its flags at 0x188 and
 * 0x200, and what the collision tells the sound at 0x168 to 0x180.
 *
 * Two cars are held against each other in each one's frame: the dot
 * products of their axes at 0x5efebc (nine floats, a row for each of the
 * first car's axes), those times the second car's half sizes at 0x5efee0 and
 * the first's at 0x5efe90, the line between them in either frame at
 * 0x5efe60; findContact's tests leave the contact's point at 0x5efe84, the
 * corner's offsets at 0x5eff04, 0x5efeb4 and 0x5efeb8, and contactNormal the
 * normal at 0x5efe78.
 *
 * Each is a typed core -- named parameters, a result, C++ locals -- giving
 * back what the game's code leaves in eax and on the x87's stack (a fcomp's
 * status word in ax where it shows).  The x87's arithmetic goes through
 * fp::add, sub, mul and div in the code's order, with its operands in the
 * order the code has them, each float the code stores rounded there.  Other
 * typed files' functions are called as C++ (their headers);
 * the drawers of the driver's lists without a typed core (native_vertices'
 * triangleList and quadList) directly.  What a callee of another file is
 * handed the address of lies in a frame in the arena
 * (arena::Locals).  The game's code runs with the direction flag clear: its
 * movsd are plain copies here. */
namespace nfs3hp
{
namespace decompiled
{
void depthOffsetsSet(nfs::App* app);  // native_decompiled.cpp's, 0x4c7a60
}

namespace collide
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using Float = nfs::Extended;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;
using App = nfs::App;
using i32 = std::int32_t;

// The two cars' frames, as findContact and its tests share them.
constexpr u32 kAxisDots = 0x5efebc;        // nine floats: the first car's axes . the second's
constexpr u32 kSecondExtents = 0x5efee0;   // nine: those times the second car's half sizes
constexpr u32 kFirstExtents = 0x5efe90;    // nine: times the first car's
constexpr u32 kBetween = 0x5efe60;         // six: the line between them in either frame
constexpr u32 kContactNormal = 0x5efe78;   // three: contactNormal's
constexpr u32 kContactPoint = 0x5efe84;    // three: where the tests found the contact
constexpr u32 kCornerX = 0x5eff04, kCornerY = 0x5efeb4, kCornerZ = 0x5efeb8;
// The cars tested against each other this frame (addCarToList), and their count.
constexpr u32 kCarList = 0x5efe10, kCarCount = 0x5537bc;
// The track's polygons' records: 0x24 bytes each.
constexpr u32 kPolygonRecords = 0x5dd948;
// A car's fields as the collisions read them.
constexpr u32 kCarPosition = 0x98, kCarForward = 0xc0, kCarRight = 0xd8, kCarHalfLength = 0x114;
constexpr u32 kCarHalfWidth = 0x11c, kCarRadius = 0x120, kCarFlags = 0x200;
// A car's fields the walls and the objects read and set: its track position, its speed,
// how near it is tested, the collision's sound (its loudness, kind, position).
constexpr u32 kCarPlace = 0xc, kCarSpeedSize = 0xb8, kCarObjectReach = 0x15c;
constexpr u32 kCarSoundLoudness = 0x168, kCarSoundExtra = 0x16c, kCarSoundKind = 0x170, kCarSoundAt = 0x178;
// The x87's constants.
constexpr double kFifteen = 15.0;  // [0x5373fc]
constexpr double kQuarter = 0.25;  // [0x537404]
constexpr double kFixedScale = 1.52587890625e-05;  // [0x53740c]
constexpr u32 kWallMarginRace = 0x53741c, kWallMarginOther = 0x537424;  // -2, -0.6
constexpr double kWallScale = 1.52587890625e-05;  // [0x537414]
constexpr float kSpeedStep = 0.03125f;  // [0x53742c]
constexpr double kToFixed = 65536.0;  // [0x537434]
constexpr double kPolygonScale = 1.52587890625e-05;  // [0x53743c]
constexpr double kObjectScale = 1.52587890625e-05;  // [0x537444]
constexpr float kObjectQuarter = 0.25f;  // [0x53744c]
constexpr float kObjectTwo = 2.0f;  // [0x537450]
constexpr double kObjectToFixed = 65536.0;  // [0x537454]
constexpr float kObjectHalf = 0.5f;  // [0x53745c]
constexpr double kObjectSpeed = 2.0;  // [0x537464]
constexpr float kPointerSize = 32.0f;  // [0x53748c]
// The wall test's table in nfs3.exe's code: the four edges' bits.
constexpr u32 kEdgeBits[4] = {4, 8, 1, 2};

// The boxes' tests (raceload's): the kind of contact each finds.
enum class Contact : u32
{
    FaceInFirst = 1,
    FaceInSecond,
    EdgeInFirst,
    EdgeInSecond,
};

/* A loop's safepoint, where the game's code has one: the arena's context
 * handed over when another thread waits for it. */
void safepoint(App* app)
{
    app->safepoint();
}

u16 half(App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

Float loadFloat(App* app, u32 address)
{
    return Float(app->getMemory<float>(address));
}

void storeFloat(App* app, u32 address, const Float& value)
{
    app->getMemory<float>(address) = float(value);
}

Float loadDouble(App* app, u32 address)
{
    return Float(app->getMemory<double>(address));
}

/* A float from its bits. */
Float floatAt(u32 bits)
{
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return Float(f);
}

/* fcom's answers as the code's jumps read them: "below" (C0) for less or
 * unordered, "above" for neither C0 nor C3 -- greater, never a NaN. */
bool fBelow(const Float& a, const Float& b)
{
    return (fp::compare(a, b) & 0x100) != 0;
}

bool fAbove(const Float& a, const Float& b)
{
    return fp::compare(a, b) == 0;
}

/* fcom where the code reads the status word after (fnstsw ax): the x87's
 * status word as it leaves it, which the caller puts into ax. */
constexpr u16 kC0 = 0x100, kC3 = 0x4000;

u16 fcom(const Float& a, const Float& b)
{
    return fp::compare(a, b);
}

/* A float's size either way, as the collisions work it out: its bits when 0
 * is below it (a NaN too, fcom's below), else it negated. */
float positive(float value)
{
    return fBelow(0.0, Float(value)) ? value : float(-Float(value));
}

/* The bits of a float. */
u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* The dot product (vertices', 0x4e01f0) of the vectors at a and b, as the
 * x87 holds it. */
Float dot(App* app, u32 a, u32 b)
{
    return Float(vertices::dotProduct(app, a, b));
}

/* The corner test of a kind (raceload's cornerIn, cornerInBack, cornerIn2 or cornerInBack2) of the box a against b, the three signs
 * the registers and the stack's word hand it: 1 inside, else 0. */
u32 cornerTested(App* app, Contact test, u32 a, u32 b, u32 first, u32 second,
                                  u32 third)
{
    switch (test)
    {
    case Contact::FaceInFirst:
        return raceload::cornerIn(app, a, b, std::int32_t(first), std::int32_t(second),
                                                         std::int32_t(third))
                   ? 1u
                   : 0u;
    case Contact::FaceInSecond:
        return raceload::cornerInBack(app, a, b, std::int32_t(first),
                                                             std::int32_t(second), std::int32_t(third))
                   ? 1u
                   : 0u;
    case Contact::EdgeInFirst:
        return raceload::cornerIn2(app, a, b, std::int32_t(first), std::int32_t(second),
                                                          std::int32_t(third))
                   ? 1u
                   : 0u;
    default:
        return raceload::cornerInBack2(app, a, b, std::int32_t(first),
                                                              std::int32_t(second), std::int32_t(third))
                   ? 1u
                   : 0u;
    }
}

}  // namespace

/* Whether, and how, the boxes of cars a and b touch -- the first's six
 * faces' centres and then its eight corners are tried, each point's signs in
 * ebx, ecx and on the stack (the tests are stdcall, ret 4): 1 a face's
 * centre in the first car's box, 2 in the second's, 3 a corner in the
 * first's, 4 in the second's; 0 none. */
u32 contactKind(App* app, u32 a, u32 b)
{
    struct Probe
    {
        Contact test;
        u32 pushed, first, second, kind;
    };
    static const Probe probes[] = {
        {Contact::FaceInFirst, 0, 1, 0, 1}, {Contact::FaceInFirst, 0, 0, 1, 1}, {Contact::FaceInFirst, 1, 0, 0, 1},
        {Contact::FaceInFirst, 0, u32(-1), 0, 1}, {Contact::FaceInFirst, 0, 0, u32(-1), 1}, {Contact::FaceInFirst, u32(-1), 0, 0, 1},
        {Contact::FaceInSecond, 0, 1, 0, 2}, {Contact::FaceInSecond, 0, 0, 1, 2}, {Contact::FaceInSecond, 1, 0, 0, 2},
        {Contact::FaceInSecond, 0, u32(-1), 0, 2}, {Contact::FaceInSecond, 0, 0, u32(-1), 2}, {Contact::FaceInSecond, u32(-1), 0, 0, 2},
        {Contact::EdgeInFirst, 1, 1, 1, 3}, {Contact::EdgeInFirst, u32(-1), 1, 1, 3},
        {Contact::EdgeInFirst, 1, 1, u32(-1), 3}, {Contact::EdgeInFirst, u32(-1), 1, u32(-1), 3},
        {Contact::EdgeInFirst, 1, u32(-1), 1, 3}, {Contact::EdgeInFirst, u32(-1), u32(-1), 1, 3},
        {Contact::EdgeInFirst, 1, u32(-1), u32(-1), 3}, {Contact::EdgeInFirst, u32(-1), u32(-1), u32(-1), 3},
        {Contact::EdgeInSecond, 1, 1, 1, 4}, {Contact::EdgeInSecond, u32(-1), 1, 1, 4},
        {Contact::EdgeInSecond, 1, 1, u32(-1), 4}, {Contact::EdgeInSecond, u32(-1), 1, u32(-1), 4},
        {Contact::EdgeInSecond, 1, u32(-1), 1, 4}, {Contact::EdgeInSecond, u32(-1), u32(-1), 1, 4},
        {Contact::EdgeInSecond, 1, u32(-1), u32(-1), 4}, {Contact::EdgeInSecond, u32(-1), u32(-1), u32(-1), 4},
    };
    for (const Probe& probe : probes)
    {
        const u32 hit = cornerTested(app, probe.test, a, b, probe.first, probe.second, probe.pushed);
        if (hit != 0)
            return probe.kind;
    }
    return 0;
}

namespace
{

/* |a . b|, as contactNormal works it out: the dot product (vertices', 0x4e01f0) once to see its
 * sign, again for the value, turned round if 0 is not below the first, as a float. */
float absoluteDot(const float* a, const float* b)
{
    const Float first = Float(vertices::vec::dot(a, b));
    const bool zeroBelow = fBelow(0.0, first);
    const Float again = Float(vertices::vec::dot(a, b));
    return float(zeroBelow ? again : -again);
}

/* A vector of three floats turned round: each word's sign flipped, its top byte at a time, in the
 * order the code writes them; the vector where the caller holds it (the arena's through
 * vertices::vec::floats). */
void turnRound(float* vector, std::initializer_list<u32> order)
{
    nfs::u8* const bytes = reinterpret_cast<nfs::u8*>(vector);
    for (const u32 word : order)
        bytes[4 * word + 3] ^= 0x80;
}

// A car's speed (three floats), as contactNormal reads it; its axes.
constexpr u32 kCarSpeed = 0xa4, kCarUp = 0xcc;

/* The normal of the contact findContact found between cars a and b, into
 * kContactNormal, in the frame of `car` -- b, or a for `second` 0 -- from
 * the speeds of `mover` (the other): when they move fast apart (the largest
 * of their speeds' differences, each a float, above 15), the axis of `car`
 * along which the mover's speed goes most (each axis turned round first by
 * its corner offset's sign, in locals); else the axis of `car` whose box the contact point is least inside,
 * turned round by its offset's sign.  An axis is turned for `second` where 0
 * is below the offset (a NaN too), else where 0 is above it.  What the code
 * leaves in eax: the normal's third word, or what the sign bytes went
 * through. */
u32 normalOfContact(App* app, u32 a, u32 b, u32 second)
{
    const bool flag = second != 0;
    const u32 mover = flag ? a : b, car = flag ? b : a;
    float differences[3];
    for (u32 i = 0; i < 3; ++i)
        differences[i] = positive(
            float(fp::sub(loadFloat(app, mover + kCarSpeed + 4 * i), loadFloat(app, car + kCarSpeed + 4 * i))));
    float largest = differences[0];
    if (fAbove(differences[1], largest))
        largest = differences[1];
    if (fAbove(differences[2], largest))
        largest = differences[2];
    const auto turn = [&](u32 offset) {
        const Float o = loadFloat(app, offset);
        return flag ? fBelow(0.0, o) : fAbove(0.0, o);
    };
    const auto copy = [&](float* to, u32 from) { std::memcpy(to, vertices::vec::floats(app, from), 12); };
    if (fAbove(largest, Float(kFifteen)))
    {
        float speed[3], forward[3], up[3], right[3];
        copy(speed, mover + kCarSpeed);
        copy(forward, car + kCarForward);
        copy(up, car + kCarUp);
        copy(right, car + kCarRight);
        if (turn(kCornerX))
            turnRound(forward, {1, 0, 2});
        if (turn(kCornerY))
            turnRound(up, {0, 2, 1});
        if (turn(kCornerZ))
            turnRound(right, {1, 0, 2});
        const float alongForward = absoluteDot(forward, speed);
        const float alongUp = absoluteDot(up, speed);
        const float alongRight = absoluteDot(right, speed);
        const float* chosen = right;
        if (fAbove(alongForward, alongUp) && fAbove(alongForward, alongRight))
            chosen = forward;
        else if (fAbove(alongUp, alongRight))
            chosen = up;
        std::memcpy(vertices::vec::floats(app, kContactNormal), chosen, 12);
        return at(app, kContactNormal + 8);
    }
    // How far inside each of car's half sizes the corner is.
    float inside[3];
    static const u32 offsets[] = {kCornerX, kCornerY, kCornerZ};
    for (u32 i = 0; i < 3; ++i)
    {
        const bool above = fAbove(0.0, loadFloat(app, offsets[i]));
        const Float size = loadFloat(app, car + kCarHalfLength + 4 * i);
        inside[i] = float(above ? fp::add(size, loadFloat(app, offsets[i])) : fp::sub(size, loadFloat(app, offsets[i])));
    }
    u32 axis = 2;
    if (fBelow(inside[0], inside[1]) && fBelow(inside[0], inside[2]))
        axis = 0;
    else if (fBelow(inside[1], inside[2]))
        axis = 1;
    float* const normal = vertices::vec::floats(app, kContactNormal);
    copy(normal, car + kCarForward + 0xc * axis);
    if (!turn(offsets[axis]))
        return 0;
    // The sign bytes of axis 1 go through al and ah.
    const auto flipped = [&](u32 word) { return u32(byte(app, kContactNormal + 4 * word + 3) ^ 0x80); };
    if (axis == 1)
    {
        const u32 low = flipped(1), high = flipped(2);
        turnRound(normal, {1, 0, 2});
        return high << 8 | low;
    }
    turnRound(normal, {0, 2, 1});
    return 1;
}

}  // namespace

// A car's share of the masses, as the collisions weigh it.
constexpr u32 kCarMassShare = 0xb0;

/* Cars a and b pushed apart along the direction `direction` (three floats'
 * bits, normalized first, 0x4972f0), each by a quarter of the direction
 * times the other's share of their masses -- the first back, the second on
 * (0x4e0050, 0x4dffb0).  The vectors are the code's locals, as it hands them
 * over (vertices::vec, the same arithmetic). */
void pushApart(App* app, u32 a, u32 b, const u32 (&direction)[3])
{
    float along[3], back[3], on[3];
    std::memcpy(along, direction, sizeof along);
    // Its length the code keeps on the x87's stack until an fstp st(0): never used.
    vertices::vec::normalise(along);
    const Float sum = fp::add(loadFloat(app, a + kCarMassShare), loadFloat(app, b + kCarMassShare));
    const Float second = loadFloat(app, b + kCarMassShare);
    const Float reciprocal = fp::div(1.0, sum);
    const Float secondShare = fp::mul(second, reciprocal);
    const Float firstShare = fp::mul(reciprocal, loadFloat(app, a + kCarMassShare));
    const Float quarter = Float(kQuarter);
    const Float backBy = fp::mul(secondShare, quarter);
    const float onBy = float(fp::mul(quarter, firstShare));
    vertices::vec::scaleBy(1, along, float(-backBy), back);
    vertices::vec::scaleBy(1, along, onBy, on);
    float* const first = vertices::vec::floats(app, a + kCarPosition);
    vertices::vec::offset<true>(1, first, back, first);
    float* const next = vertices::vec::floats(app, b + kCarPosition);
    vertices::vec::offset<true>(1, next, on, next);
}

namespace
{

/* Two cars, a and b, whose boxes may overlap, taken apart: the frames
 * findContact's tests share worked out (kAxisDots, kSecondExtents,
 * kFirstExtents), then up to four times the line between the cars (in the
 * frame) into either car's frame (kBetween),
 * contactKind, and for a contact the normal (for a corner) and the cars
 * pushed apart along the line.  pushApart's last result, or 0 for no
 * contact the first time. */
u32 separateTwo(App* app, u32 a, u32 b)
{
    float line[3];
    // The nine dot products of the first car's axes with the second's.
    for (u32 row = 0; row < 3; ++row)
        for (u32 column = 0; column < 3; ++column)
        {
            const Float d = dot(app, a + kCarForward + 0xc * row, b + kCarForward + 0xc * column);
            storeFloat(app, kAxisDots + 0xc * row + 4 * column, d);
        }
    // Those times the second car's half sizes (p) and the first's (q), in
    // the code's order, stored as the code's fxch and fstp leave them.
    const auto axisDot = [&](u32 i) { return loadFloat(app, kAxisDots + 4 * i); };
    Float p[9], q[9];
    for (u32 i = 0; i < 7; ++i)
        p[i] = fp::mul(axisDot(i), loadFloat(app, b + kCarHalfLength + 4 * (i % 3)));
    storeFloat(app, kSecondExtents + 4, p[1]);
    p[7] = fp::mul(axisDot(7), loadFloat(app, b + 0x118));
    storeFloat(app, kSecondExtents + 8, p[2]);
    p[8] = fp::mul(axisDot(8), loadFloat(app, b + 0x11c));
    storeFloat(app, kSecondExtents + 0xc, p[3]);
    for (u32 i = 0; i < 6; ++i)
    {
        q[i] = fp::mul(axisDot(i), loadFloat(app, a + kCarHalfLength + 4 * (i / 3)));
        storeFloat(app, i < 5 ? kSecondExtents + 0x10 + 4 * i : kFirstExtents, i < 5 ? p[4 + i] : q[0]);
    }
    q[6] = fp::mul(axisDot(6), loadFloat(app, a + 0x11c));
    storeFloat(app, kFirstExtents + 4, q[1]);
    q[7] = fp::mul(axisDot(7), loadFloat(app, a + 0x11c));
    storeFloat(app, kFirstExtents + 8, q[2]);
    q[8] = fp::mul(axisDot(8), loadFloat(app, a + 0x11c));
    for (u32 i = 3; i < 9; ++i)
        storeFloat(app, kFirstExtents + 4 * i, q[i]);
    storeFloat(app, kSecondExtents, p[0]);
    u32 result = 0;
    for (u32 pushes = 0;;)
    {
        // The line from the first car to the second, into either frame.
        vertices::vec::offset<false>(1, vertices::vec::floats(app, b + kCarPosition),
                                     vertices::vec::floats(app, a + kCarPosition), line);
        static const u32 axes[] = {0xc0, 0xcc, 0xd8};
        for (u32 i = 0; i < 6; ++i)
            storeFloat(app, kBetween + 4 * i,
                       Float(vertices::vec::dot(vertices::vec::floats(app, (i < 3 ? a : b) + axes[i % 3]), line)));
        const u32 kind = contactKind(app, a, b);
        if (kind == 0)
            return result;
        safepoint(app);
        if (kind == 3 || kind == 4)
            normalOfContact(app, a, b, kind == 4 ? 1 : 0);
        ++pushes;
        u32 direction[3];
        std::memcpy(direction, line, sizeof direction);
        pushApart(app, a, b, direction);
        result = 1;
        if (s32(pushes) >= 4)
            return result;
    }
}

}  // namespace

/* The fixed point's multiply, as the code makes it -- imul; shl edx, 16;
 * shr eax, 16; adc eax, edx -- of a by b, rounded by the bit shr shifts
 * out. */
u32 fixedTimes(u32 a, u32 b)
{
    const std::int64_t product = std::int64_t(s32(a)) * s32(b);
    const u32 low = u32(product);
    const u32 high = u32(std::uint64_t(product) >> 32) << 16;
    return (low >> 16) + high + ((low >> 15) & 1);
}

// The corners of a track position's polygon, 16.16 (x, y, z each).
constexpr u32 kPlaceCorners = 0x24;

/* The wall along edge `edge` (1, 2, 4 or 8, the code's table at 0x42dd48) of the track position
 * `place` (its words where the caller holds them), as the code works it out in 16.16: the edge's
 * run and rise (from the polygon's corners) and 0 between them, normalized (0x4970c0), its cross
 * product with up (0, 1, 0) -- each term a 16.16 multiply, the first by edx as the normalizing
 * leaves it -- into the three floats at `out` (the third term first). */
void edgeNormal(App* app, u32 edge, const u32* place, float* out)
{
    // The edge's run and rise; another edge than the four the table holds never comes.
    u32 vector[3] = {0, 0, 0};
    const auto corner = [&](u32 offset) { return place[offset / 4]; };
    switch (edge)
    {
    case 1:
        vector[2] = corner(0x44) - corner(0x38);
        vector[0] = corner(0x3c) - corner(0x30);
        break;
    case 2:
        vector[2] = corner(0x2c) - corner(0x50);
        vector[0] = corner(0x24) - corner(0x48);
        break;
    case 4:
        vector[2] = corner(0x38) - corner(0x2c);
        vector[0] = corner(0x30) - corner(0x24);
        break;
    case 8:
        vector[2] = corner(0x50) - corner(0x44);
        vector[0] = corner(0x48) - corner(0x3c);
        break;
    default:
        break;
    }
    // The first multiply is by the edx the call leaves, which is the 0 handed over (the core never
    // touches edx).
    frontend::simcameras::host::fixedNormalise(app, vector);
    const u32 leftEdx = 0;
    constexpr u32 kOne = 0x10000;  // up's y; its x and z 0
    const u32 x = vector[0], y = vector[1], z = vector[2];
    const u32 first = fixedTimes(y, leftEdx) - fixedTimes(z, kOne);
    const u32 second = fixedTimes(z, 0) - fixedTimes(x, 0);
    const u32 third = fixedTimes(x, kOne) - fixedTimes(y, 0);
    const Float scale = Float(kFixedScale);
    const Float thirdScaled = fp::mul(Float(s32(third)), scale);
    const Float firstScaled = fp::mul(Float(s32(first)), scale);
    const Float secondScaled = fp::mul(scale, Float(s32(second)));
    out[2] = float(thirdScaled);
    out[0] = float(firstScaled);
    out[1] = float(secondScaled);
}

// A track position's record, as clearOfWall reads it: its polygon's index
// (+0x10), whether its corners are its own (+0x14, else the polygon's
// record's), its polygon (+0x18, 0 none), something of its own (+0x6c).
constexpr u32 kPlacePolygon = 0x10, kPlaceOwnCorners = 0x14, kPlaceHasPolygon = 0x18, kPlaceThing = 0x6c;
constexpr u32 kPolygonRecordBytes = 0x24;
constexpr u32 kCarY = 0x9c, kCarStage = 0x164;

/* Whether car `car` is clear of the wall of the track position `place`: 1
 * for no polygon there, a polygon with something of its own, of kind 0 or
 * 14; else whether the car is below the corners' lowest (its four corners,
 * or the polygon record's first four times when the corners are not its
 * own) plus the margin -- -0.6, -2 for a car with a stage (+0x164).  The lowest is kept
 * as a float, as the code stores it, each against the next as doubles. */
u32 clear(App* app, u32 car, u32* place)
{
    const u32 kind = trackdata::host::placeSurface(app, place, 1) & 0x3f;
    const auto field = [&](u32 offset) { return place[offset / 4]; };
    const u32 polygon = field(kPlaceHasPolygon);
    if (polygon == 0)
        return 1;
    // (The code also tests its corners' address, the place's +0x54, against 0: never 0.)
    if (field(kPlaceThing) != 0 || kind == 0 || kind == 0xe)
        return 1;
    const u32 carY = at(app, car + kCarY);
    float lowest = 0;
    for (u32 i = 0; i < 4; ++i)
    {
        // The corner: the polygon record's first, or the place's own; its y read after the safepoint.
        const bool own = field(kPlaceOwnCorners) != 0;
        u32 record = 0;
        if (!own)
        {
            safepoint(app);
            record = field(kPlacePolygon) * kPolygonRecordBytes + at(app, kPolygonRecords);
        }
        safepoint(app);
        const u32 y = own ? field(i * 0xc + kPlaceCorners + 4) : at(app, record + 4);
        const Float height = fp::mul(Float(s32(y)), Float(kWallScale));
        if (i == 0 || fAbove(Float(lowest), height))
            lowest = float(height);
    }
    const u32 margin = half(app, car + kCarStage) != 0 ? kWallMarginRace : kWallMarginOther;
    const Float top = fp::add(Float(lowest), loadDouble(app, margin));
    return fBelow(floatAt(carY), top) ? 1u : 0u;
}

// What carAgainstWalls calls: the car's turn applied to its axes (0x4a2cc0,
// the turn's out, the turn's three floats and a word's address; then
// 0x4e0280, the axes times it), the corners into the world (0x4e0430), a
// place on the track followed (0x41f6e0, followed), the edges a place is past
// (0x41fd60), the quad an edge leads to (0x41f870), the wall's surface
// (0x42ee10: the car, its corner, the normal, the surface's corner), the
// scrape's sound (0x406160) and the revs matched (0x4aa4f4).  All as C++, on
// the locals where the code hands its frame's addresses.
constexpr u32 kCarSlice = 0x1c, kCarTurn = 0xe4, kCarHalfHeight = 0x118;
constexpr u32 kPlaceWords = 0x1e;  // a track position's record, copied whole

namespace
{

/* A float's word set to `bits` (mov dword). */
void setBits(float& to, u32 bits)
{
    std::memcpy(&to, &bits, sizeof bits);
}

/* Car `car` against the track's walls: its box's corners -- four at its
 * middle's height without a stage, eight else -- into the world, each moved
 * on by a thirty-second of the car's speed (and its turn), put into 16.16
 * and followed on the track; the first corner past a wall (clear 0) of its
 * polygon or of the neighbours the edges it crossed lead to gives the walls'
 * normals' mean (flat), or the line back to the car, normalized; then the
 * wall's surface, the sound's kind (the polygon's byte 0xe, a half by the
 * side of the wall the car is on), the scrape's sound and the revs matched
 * by the car's flags.  Everything the calls are handed is the code's frame,
 * locals here.  (The code leaves eax as the
 * last call does -- a frame's address with a compare's word where the normal
 * has no length -- which no caller reads.) */
void againstWalls(App* app, u32 car)
{
    using vertices::vec::floats;
    float normal[3], step[3], axes[9], turned[9], turnTotal, corners[0x60 / 4], moved[3], edgeOut[3];
    float surface[3], polygonNormal[3], toCar[3];
    u32 fixed[3], place[kPlaceWords], neighbour[kPlaceWords], edgesOut;
    u32* const carPlace = &app->getMemory<u32>(car + kCarPlace);
    std::memset(normal, 0, sizeof normal);
    std::memset(step, 0, sizeof step);
    edgesOut = 0;
    std::memcpy(axes, floats(app, car + kCarForward), sizeof axes);
    setBits(turnTotal, 0);
    // A thirty-second of the speed, and of the turn.
    u32 turnedAny;
    {
        const Float by = Float(kSpeedStep);
        step[0] = float(fp::mul(loadFloat(app, car + kCarSpeed), by));
        step[1] = float(fp::mul(loadFloat(app, car + kCarSpeed + 4), by));
        step[2] = float(fp::mul(loadFloat(app, car + kCarSpeed + 8), by));
        const float turnZ = float(fp::mul(loadFloat(app, car + kCarTurn + 8), by));
        const float turnY = float(fp::mul(loadFloat(app, car + kCarTurn + 4), by));
        const float turnX = float(fp::mul(by, loadFloat(app, car + kCarTurn)));
        turnedAny = frontend::simroad::host::turnMatrix(app, turned, bitsOf(turnX), bitsOf(turnY), bitsOf(turnZ),
                                                     &turnTotal);
    }
    if (turnedAny != 0)
        vertices::vec::multiply(axes, turned, axes);
    // The box's corners in the car's frame, in the code's order.
    const auto copy = [&](u32 to, u32 from) { std::memcpy(&corners[to / 4], &app->getMemory<u32>(car + from), 4); };
    const auto negated = [&](u32 to, u32 from) { corners[to / 4] = float(-loadFloat(app, car + from)); };
    const auto zero = [&](u32 to) { setBits(corners[to / 4], 0); };
    u32 count;
    if (half(app, car + kCarStage) == 0)
    {
        zero(4);
        negated(0, kCarHalfLength);
        copy(8, kCarHalfWidth);
        copy(0xc, kCarHalfLength);
        zero(0x10);
        copy(0x14, kCarHalfWidth);
        copy(0x18, kCarHalfLength);
        zero(0x1c);
        count = 4;
        negated(0x20, kCarHalfWidth);
        zero(0x28);
        negated(0x24, kCarHalfLength);
        negated(0x2c, kCarHalfWidth);
    }
    else
    {
        negated(0, kCarHalfLength);
        copy(4, kCarHalfHeight);
        copy(8, kCarHalfWidth);
        copy(0xc, kCarHalfLength);
        copy(0x10, kCarHalfHeight);
        copy(0x14, kCarHalfWidth);
        copy(0x18, kCarHalfLength);
        copy(0x1c, kCarHalfHeight);
        negated(0x20, kCarHalfWidth);
        negated(0x24, kCarHalfLength);
        copy(0x28, kCarHalfHeight);
        negated(0x2c, kCarHalfWidth);
        negated(0x30, kCarHalfLength);
        negated(0x34, kCarHalfHeight);
        copy(0x38, kCarHalfWidth);
        copy(0x3c, kCarHalfLength);
        negated(0x40, kCarHalfHeight);
        copy(0x44, kCarHalfWidth);
        copy(0x48, kCarHalfLength);
        count = 8;
        negated(0x4c, kCarHalfHeight);
        negated(0x50, kCarHalfWidth);
        negated(0x54, kCarHalfLength);
        negated(0x58, kCarHalfHeight);
        negated(0x5c, kCarHalfWidth);
    }
    // Into the world, by the car's axes and from its position.
    vertices::vec::transform(i32(count), corners, axes, floats(app, car + kCarPosition), corners);
    for (u32 i = 0;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(count))
            return;
        // The corner moved on by the speed's step, in 16.16, followed from
        // the car's track position (copied).
        const float* const corner = corners + i * 3;
        std::memcpy(place, carPlace, sizeof place);
        std::memcpy(moved, corner, sizeof moved);
        vertices::vec::offset<true>(1, moved, step, moved);
        const Float toFixed = Float(kToFixed);
        fixed[0] = u32(fp::toInteger<s32>(fp::mul(Float(moved[0]), toFixed)));
        const Float y = fp::mul(Float(moved[1]), toFixed);
        u32 crossedWalls = 0;
        fixed[1] = u32(fp::toInteger<s32>(y));
        fixed[2] = u32(fp::toInteger<s32>(fp::mul(Float(moved[2]), toFixed)));
        std::memcpy(place + 1, fixed, sizeof fixed);
        trackdata::host::bringPlace(app, fixed, place, 1);
        if (clear(app, car, place) != 0)
        {
            // Clear of its own polygon's walls: the edges it crossed lead to
            // neighbours, looked up and tested in turn.
            std::memcpy(neighbour, place, sizeof neighbour);
            const u32 crossed = trackdata::host::edgesPast(fixed, carPlace, place, &edgesOut).flags;
            const u32* const edges = kEdgeBits;
            setBits(normal[2], 0);
            setBits(normal[1], 0);
            setBits(normal[0], 0);
            if (crossed != 0)
            {
                float walls = 0;
                for (u32 e = 0;; ++e)
                {
                    if (e != 0)
                    {
                        safepoint(app);
                        if (e >= 4)
                            break;
                    }
                    if ((crossed & edges[e]) == 0)
                        continue;
                    if (trackdata::host::matchQuad(app, edges[e], carPlace, neighbour) != 0
                        && clear(app, car, neighbour) == 0)
                        continue;
                    edgeNormal(app, edges[e], carPlace, edgeOut);
                    // The count and the sum of the normals.
                    const Float x = Float(normal[0]), y2 = Float(normal[1]);
                    const Float z = Float(normal[2]);
                    const Float counted = fp::add(1.0, Float(walls));
                    const Float sumX = fp::add(x, Float(edgeOut[0]));
                    const Float sumY = fp::add(y2, Float(edgeOut[1]));
                    const Float sumZ = fp::add(z, Float(edgeOut[2]));
                    crossedWalls |= edges[e];
                    walls = float(counted);
                    normal[0] = float(sumX);
                    normal[1] = float(sumY);
                    normal[2] = float(sumZ);
                }
                if ((bitsOf(walls) & 0x7fffffff) != 0)
                {
                    // Their mean, flat (y 0).
                    const Float x = Float(normal[0]);
                    const Float reciprocal = fp::div(1.0, Float(walls));
                    const Float meanX = fp::mul(x, reciprocal);
                    const Float meanY = fp::mul(Float(normal[1]), reciprocal);
                    const Float meanZ = fp::mul(reciprocal, Float(normal[2]));
                    normal[0] = float(meanX);
                    normal[1] = float(meanY);
                    normal[2] = float(meanZ);
                    setBits(normal[1], 0);
                }
                else
                {
                    // No wall's normal: back towards the car.
                    normal[0] = float(fp::sub(loadFloat(app, car + kCarPosition), Float(moved[0])));
                    normal[1] = float(fp::sub(loadFloat(app, car + kCarY), Float(moved[1])));
                    normal[2] = float(fp::sub(loadFloat(app, car + kCarPosition + 8), Float(moved[2])));
                    crossedWalls = crossed;
                }
            }
        }
        if (crossedWalls == 0)
            continue;
        const Float length = Float(vertices::vec::normalise(normal));
        const u16 word = fcom(0.0, length);
        if (word & kC3)
            return;
        // The wall's corner by the edges' bits: its polygon's, scaled, for
        // the surface.
        std::memcpy(surface, corner, sizeof surface);
        const u8 bits = u8(crossedWalls);
        const u32 wallCorner = (bits & 4)   ? ((bits & 1) ? 0x3c : 0x30)
                                 : (bits & 8) ? ((bits & 1) ? 0x48 : 0x54)
                                              : ((bits & 1) ? 0x3c : 0x30);
        {
            const Float scale = Float(kPolygonScale);
            surface[0] = float(fp::mul(Float(s32(at(app, car + wallCorner))), scale));
            surface[1] = float(fp::mul(Float(s32(at(app, car + wallCorner + 4))), scale));
            surface[2] = float(fp::mul(scale, Float(s32(at(app, car + wallCorner + 8)))));
        }
        const bool hitIt = raceload::host::hit(app, car, corner, normal, surface);
        if (!hitIt)
            continue;
        // The car's polygon's centre and normal (its record's bytes 0x18 to
        // 0x1a, signed, times 0x200), against the line to the car.
        const u32 records = at(app, kPolygonRecords);
        const auto record = [&] { return records + at(app, car + kCarSlice) * kPolygonRecordBytes; };
        {
            const Float scale = Float(kPolygonScale);
            const Float x = fp::mul(Float(s32(at(app, record()))), scale);
            const Float y3 = fp::mul(Float(s32(at(app, record() + 4))), scale);
            const Float z = fp::mul(Float(s32(at(app, record() + 8))), scale);
            const float centreX = float(x), centreY = float(y3), centreZ = float(z);
            toCar[0] = float(fp::sub(loadFloat(app, car + kCarPosition), Float(centreX)));
            toCar[1] = float(fp::sub(loadFloat(app, car + kCarY), Float(centreY)));
            toCar[2] = float(fp::sub(loadFloat(app, car + kCarPosition + 8), Float(centreZ)));
            for (u32 k = 0; k < 3; ++k)
            {
                const s32 n = s32(u32(s32(at(app, record() + 0x15 + k)) >> 24) << 9);
                polygonNormal[k] = float(k < 2 ? fp::mul(Float(n), scale) : fp::mul(scale, Float(n)));
            }
        }
        const float sideKept = float(Float(vertices::vec::dot(polygonNormal, toCar)));
        const u8 kinds = byte(app, at(app, kPolygonRecords) + at(app, car + kCarSlice) * kPolygonRecordBytes + 0xe);
        const u32 kind = fAbove(0.0, Float(sideKept)) ? (kinds >> 4) & 0xf : kinds & 0xf;
        put(app, car + kCarSoundKind, kind | 0x40000);
        if ((byte(app, car + kCarFlags) & 2))
            aidrive::host::reverseIfTipped(app, car, normal);
        if (!(byte(app, car + kCarFlags) & 4))
            return;
        // (the code's matching of the revs to the speed leaves the car in eax)
        handling::matchToSpeed(app, car);
    }
}

}  // namespace

namespace
{

/* Cars a and b collided: taken apart (separateTwo) up to 33 times while
 * they still touch, and if they touched at all their response worked out
 * at the contact's point (0x42f280). */
void collide(App* app, u32 a, u32 b)
{
    bool touched = false;
    for (int tries = 0; tries < 33; ++tries)
    {
        safepoint(app);
        const u32 r = separateTwo(app, a, b);
        if (r == 0)
            break;
        touched = true;
    }
    if (touched)
        raceload::respond(app, a, b, kContactPoint);
}

}  // namespace

/* Whether the point (x and z; y taken as the car's) is within `reach` of car `car`'s box along its
 * forward and right axes: the point less the car's position into `offset` (y 0), then 1, or 0.  The
 * point and the offset where the caller holds them. */
u32 inReach(App* app, u32 car, const float* point, u32 reachBits, float* offset)
{
    offset[0] = float(fp::sub(Float(point[0]), loadFloat(app, car + kCarPosition)));
    offset[2] = float(fp::sub(Float(point[2]), loadFloat(app, car + kCarPosition + 8)));
    setBits(offset[1], 0);
    for (const auto& axis : {std::pair<u32, u32>{kCarForward, kCarHalfLength}, {kCarRight, kCarHalfWidth}})
    {
        const Float along = Float(vertices::vec::dot(vertices::vec::floats(app, car + axis.first), offset));
        const float size = positive(float(along));
        if (fBelow(fp::add(loadFloat(app, car + axis.second), floatAt(reachBits)), Float(size)))
            return 0;
    }
    return 1;
}

/* Car `car` added to this frame's list, and tested against those before it:
 * by their radii along y, x and z (each difference and the radii's sum
 * floats, as the code stores them), collideCars for those near. */
void addToList(App* app, u32 car)
{
    put(app, at(app, kCarCount) * 4 + kCarList, car);
    for (u32 i = 0;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(at(app, kCarCount)))
            break;
        const u32 other = at(app, i * 4 + kCarList);
        const float radii = float(fp::add(loadFloat(app, car + kCarRadius), loadFloat(app, other + kCarRadius)));
        bool near = true;
        for (const u32 along : {0xa0u, 0x98u, 0x9cu})
        {
            const float d = float(fp::sub(loadFloat(app, car + along), loadFloat(app, other + along)));
            const bool zeroBelow = (fcom(0.0, Float(d)) & kC0) != 0;
            const float size = zeroBelow ? d : float(-Float(d));
            if (!(fcom(Float(size), Float(radii)) & kC0))
            {
                near = false;
                break;
            }
        }
        if (!near)
            continue;
        collide(app, car, other);
    }
    put(app, kCarCount, at(app, kCarCount) + 1);
}

// The track's objects near a car: their count (eax the car's track
// position), each (eax the position, edx its index, its position in 16.16
// to ebx, its size's word to ecx), how one is hit (eax the car, edx the
// index: 1 pushed back, 2 a small one knocked, below 0 something else), the
// jolt (eax the car, edx how, ecx and ebx the offset's z and x in 16.16).
// (0x41ff10, 0x41ff20, 0x41d350; the bump's sound, eax the car, 0x406120 --
// called as C++.)  The jolt, directly: its core pushes the
// registers its caller holds into its frame -- ecx, the offset's z, no
// argument of its.  The response directly too: the car eax pushed by the
// vector edx at ebx, stdcall, a 0 pushed -- its frame, whose addresses it
// hands on, lies under that word, where a call as C++ would not put it.
constexpr u32 kSoundBumped = 0x6000a, kSoundKnocked = 0x6000b, kSoundLoud = 0x41700000;  // 15.0

/* Car `car` against the track's objects near it: those close by a rough
 * distance (the larger of the x and z differences and a quarter of the
 * smaller, each a float), twice as big as the car's reach and within its
 * box's (inReach) are hit -- the jolt; for 1 the car pushed out along the
 * line from the object, by its size, its response and the sound's halved,
 * the bump's sound for the car's flag 2; for 2 above a speed of 2, and below
 * 0, the sound's.  The vectors the calls are handed are the frame's.  What
 * the code leaves in eax: the objects' count, at least 0. */
u32 againstObjects(App* app, u32 car)
{
    // The item's size's word and position (16.16), as floats its point; the offset to it, the way
    // away from it and that scaled.
    nfs::u16 size;
    u32 position[3];
    float point[3], offset[3], away[3], scaled[3];
    const u32 count = trackdata::itemCount(app, car + kCarPlace);
    for (u32 i = 0;; ++i)
    {
        safepoint(app);
        if (s32(i) >= s32(count))
            return i;
        trackdata::host::takeItem(app, &app->getMemory<u32>(car + kCarPlace), i, position, &size);
        // Its size (its word, times 0x100) and position, as floats.
        const s32 sizeFixed = s32(u32(s32(nfs::s16(size))) << 8);
        const Float scale = Float(kObjectScale);
        const Float sizeScaled = fp::mul(Float(sizeFixed), scale);
        const Float x = fp::mul(Float(s32(position[0])), scale);
        const Float y = fp::mul(Float(s32(position[1])), scale);
        const Float z = fp::mul(scale, Float(s32(position[2])));
        point[0] = float(x);
        point[1] = float(y);
        point[2] = float(z);
        const float objectSize = float(sizeScaled);
        const float dx = positive(float(fp::sub(x, loadFloat(app, car + kCarPosition))));
        const float dz = positive(float(fp::sub(Float(point[2]), loadFloat(app, car + kCarPosition + 8))));
        // The rough distance: the larger and a quarter of the smaller.
        const bool xLarger = fAbove(dx, dz);
        const float rough =
            float(fp::add(fp::mul(xLarger ? dz : dx, Float(kObjectQuarter)), xLarger ? dx : dz));
        if (!fAbove(fp::add(objectSize, loadFloat(app, car + kCarRadius)), rough))
            continue;
        if (!fAbove(fp::mul(objectSize, Float(kObjectTwo)), loadFloat(app, car + kCarObjectReach)))
            continue;
        if (inReach(app, car, point, bitsOf(objectSize), offset) == 0)
            continue;
        const u32 how = track::objectMoving(app, car, i);
        // The jolt, by the offset's z and x in 16.16.
        const Float toFixed = Float(kObjectToFixed);
        const u32 joltZ = u32(fp::toInteger<s32>(fp::mul(Float(offset[2]), toFixed)));
        const u32 joltX = u32(fp::toInteger<s32>(fp::mul(Float(offset[0]), toFixed)));
        controls::bump(app, car, joltX, how);
        if (how == 1)
        {
            // Pushed out of it, by its size, along the line from it.
            setBits(away[1], 0);
            away[0] = float(fp::sub(loadFloat(app, car + kCarPosition), Float(point[0])));
            away[2] = float(fp::sub(loadFloat(app, car + kCarPosition + 8), Float(point[2])));
            // Its length the code drops (fstp st(0)).
            vertices::vec::normalise(away);
            vertices::vec::scaleBy(i32(how), away, objectSize, scaled);
            vertices::vec::offset<true>(i32(how), point, scaled, scaled);
            {
                // The word the game's code pushes for it: 0.
                const float reach = 0.0f;
                raceload::host::boxHits(app, car, static_cast<const float*>(away),
                                                                      static_cast<const float*>(scaled), &reach);
            }
            if ((at(app, car + kCarSoundLoudness) & 0x7fffffff) != 0)
            {
                const Float loudness = loadFloat(app, car + kCarSoundLoudness);
                put(app, car + kCarSoundKind, kSoundBumped);
                const Float halved = fp::mul(loudness, Float(kObjectHalf));
                const Float px = loadFloat(app, car + kCarPosition);
                const Float py = loadFloat(app, car + kCarPosition + 4);
                const Float pz = loadFloat(app, car + kCarPosition + 8);
                storeFloat(app, car + kCarSoundAt, px);
                storeFloat(app, car + kCarSoundAt + 4, py);
                storeFloat(app, car + kCarSoundAt + 8, pz);
                storeFloat(app, car + kCarSoundLoudness, halved);
            }
            if (byte(app, car + kCarFlags) & 2)
            {
                aidrive::reverseWhenSlowDone(app, car);
            }
        }
        else if (how == 2)
        {
            if (!fAbove(loadFloat(app, car + kCarSpeedSize), Float(kObjectSpeed)))
                continue;
            put(app, car + kCarSoundKind, kSoundKnocked);
            put(app, car + kCarSoundExtra, 0);
            put(app, car + kCarSoundLoudness, kSoundLoud);
            for (u32 w = 0; w < 12; w += 4)
                put(app, car + kCarSoundAt + w, at(app, car + kCarPosition + w));
        }
        else if (s32(how) < 0)
        {
            put(app, car + kCarSoundLoudness, kSoundLoud);
            put(app, car + kCarSoundKind, kSoundBumped);
            put(app, car + kCarSoundExtra, 0);
            const Float px = loadFloat(app, car + kCarPosition);
            const Float py = loadFloat(app, car + kCarPosition + 4);
            const Float pz = loadFloat(app, car + kCarPosition + 8);
            storeFloat(app, car + kCarSoundAt, px);
            storeFloat(app, car + kCarSoundAt + 4, py);
            storeFloat(app, car + kCarSoundAt + 8, pz);
        }
    }
}

// A car's collisions' fields: whether it is out of the race (+0x88) and in
// it (+0x89), its countdown before it collides again (+0x174), what it
// collides with (+0x188: 0x40 the track's objects, 0x80 its walls).
constexpr u32 kCarOut = 0x88, kCarIn = 0x89, kCarCountdown = 0x174, kCarCollides = 0x188;

/* A car's collisions for the frame: its countdown on; for a car in the race
 * the other cars (once the countdown is out), the track's objects (by the
 * flag 0x40, likewise) and walls (0x80), then 0x4a0140 (simopponents's).  The car
 * (the code leaves it in eax for a car out of the race; after 0x4a0140, an
 * address in that one's frame, which no caller reads). */
u32 frameCollisions(App* app, u32 car)
{
    const u32 countdown = at(app, car + kCarCountdown);
    if (s32(countdown) > 0)
        put(app, car + kCarCountdown, countdown - 1);
    if (byte(app, car + kCarOut) != 0 || byte(app, car + kCarIn) == 0)
        return car;
    const bool settled = at(app, car + kCarCountdown) == 0;
    if (settled)
        addToList(app, car);
    if ((byte(app, car + kCarCollides) & 0x40) && settled)
        againstObjects(app, car);
    if (byte(app, car + kCarCollides) & 0x80)
        againstWalls(app, car);
    frontend::simopponents::carOntoRoad(app, car);
    return car;
}

/* The square of the distance between the points (ax, ay, az) and (bx, by,
 * bz), in integers as they wrap. */
u32 squaredDistance(u32 ax, u32 ay, u32 az, u32 bx, u32 by, u32 bz)
{
    const u32 dx = ax - bx, dy = ay - by, dz = az - bz;
    return dz * dz + (dy * dy + dx * dx);
}

// The points nearestPoint searches: x, y, z and the value, 0x10 bytes each.
constexpr u32 kPoints = 0x5537c4, kPointCount = 0x167, kPointBytes = 0x10;

/* The value of the point nearest (x, y, z) among the points; the first of
 * those as near as another (compared signed, as they wrap), the search over
 * at a distance of 0. */
u32 nearest(App* app, u32 x, u32 y, u32 z)
{
    const auto distance = [&](u32 i) {
        const u32 p = kPoints + i * kPointBytes;
        return squaredDistance(x, y, z, at(app, p), at(app, p + 4), at(app, p + 8));
    };
    u32 best = 0;
    s32 bestSquare = s32(distance(0));
    for (u32 i = 1; s32(i) < s32(kPointCount); ++i)
    {
        const u32 square = distance(i);
        if (s32(square) < bestSquare)
        {
            best = i;
            bestSquare = s32(square);
            if (square == 0)
                break;
        }
    }
    return at(app, kPoints + best * kPointBytes + 0xc);
}

// The track's COLL file, its objects: its handle, its 16 bytes' header
// ('COLL', its version 11, its size, its chunks' count).
constexpr u32 kCollHandle = 0x5eff18, kCollHeader = 0x5eff08;
constexpr u32 kCollVersion = 0x5eff0c, kCollSize = 0x5eff10, kCollCount = 0x5eff14;
constexpr u32 kCollMagic = 0x53746c;
constexpr u32 kCollHeaderBytes = 0x10, kCollVersionWanted = 0xb;
// EA's files (native_ea_files.h) are called as C++.

/* The COLL file `handle` closed, its handle 0.  What the close gives back,
 * as the code leaves it in eax. */
u32 closeColl(App* app, u32 handle)
{
    const u32 closed = ea::closeChecked(app, handle);
    put(app, kCollHandle, 0);
    return closed;
}

/* The COLL file named `name` opened (one open before closed first): its
 * header read and checked -- 'COLL', version 11.  The handle, or 0 with the
 * file closed (its handle 0). */
u32 openColl(App* app, u32 name)
{
    if (at(app, kCollHandle) != 0)
        closeColl(app, at(app, kCollHandle));
    u32 start = 0, length = 0;  // the open's two words
    ea::openedToRead(app, name, &app->getMemory<u32>(kCollHandle), &start,
                                                     &length);
    const u32 read = ea::readChecked(app, at(app, kCollHandle), kCollHeader, kCollHeaderBytes);
    bool good = false;
    if (read != 0)
    {
        const u32 differs = crt::strncmp(app, kCollHeader, kCollMagic, 4u);
        good = differs == 0 && at(app, kCollVersion) == kCollVersionWanted;
    }
    if (good)
        return at(app, kCollHandle);
    ea::closeChecked(app, at(app, kCollHandle));
    put(app, kCollHandle, 0);
    return 0;
}

/* The COLL file `handle` past its header read into `to`, its size less the
 * header's. */
void readColl(App* app, u32 handle, u32 to)
{
    ea::seekChecked(app, handle, kCollHeaderBytes);
    ea::readChecked(app, handle, to, at(app, kCollSize) - kCollHeaderBytes);
}

/* The COLL file's size, its header's. */
u32 collSize(App* app)
{
    return at(app, kCollSize);
}

/* The COLL file's chunks' count, its header's. */
u32 collCount(App* app)
{
    return at(app, kCollCount);
}

/* Chunk `chunk` of the COLL file's data at `data`: data plus its offset in
 * the table at data. */
u32 collChunkAt(App* app, u32 data, u32 chunk)
{
    return data + at(app, data + chunk * 4);
}

// The controls' state for the frame: its word at 0x79c4a4 (the steering in
// its top byte), the pedals' bytes (+4, +5), the buttons (+6: 2 the reset or
// the pause, 4 and 8 the clutch's and the like, 0x40 the lights, 0x80 the
// horn).
constexpr u32 kControls = 0x79c4a5;
constexpr u32 kRaceEntryBytes = 0x6c;
// A car's fields the controls set.
constexpr u32 kCarThrottleAsked = 0x504, kCarBrakeAsked = 0x505, kCarGearAsked = 0x506, kCarGear = 0x50b;
constexpr u32 kCarButton4 = 0x50d, kCarButton8 = 0x50e, kCarButton80 = 0x512, kCarSteeringAsked = 0x518;
constexpr u32 kCarPlayer = 0x1f0, kCarHandlingRecord = 0x528, kCarOwnControls = 0x5fc;
constexpr u32 kCarLights = 0x660;  // 0 off, 1 low, 2 high

/* The player's car `car`'s controls for the frame -- 0x405740 first while a
 * replay, a demo or the lane votes say so, the car's own (+0x5fc), then the
 * controls' state into the car: the steering and pedals' bytes, the gear
 * asked for (stepped through 0x48f710 or 0x48f6e0 as the car's gearbox is
 * automatic or not), the buttons as 0 or 1, the lights stepped (off, low, high), and
 * the reset (0x405220, with 1, for the car's flag 0x20) or the pause
 * (0x429100). */
void controls(App* app, u32 car)
{
    if (s32(at(app, 0x5efd98)) > 0 || s32(at(app, 0x5efd88)) > 0 || gameSettings(app).raceOptionLaneVotes != 0)
    {
        aidrive::driveCop(app, car);
    }
    // The car's own (+0x5fc): a flag only the car's handlers' setting sets -- on for a player's car, the only kind
    // these controls run for (+0x600), whose own task is the replay's; off for the computer's.
    if (at(app, car + kCarOwnControls) != 0)
        frontend::raceloop::replayCarTask(app, car);
    putByte(app, car + kCarThrottleAsked, byte(app, kControls + 4));
    putByte(app, car + kCarBrakeAsked, byte(app, kControls + 5));
    put(app, car + kCarSteeringAsked, u32(s32(at(app, kControls)) >> 24));
    const u32 player = at(app, car + kCarPlayer);
    u8 gear;
    if (gameSettings(app).entryAt(player * kRaceEntryBytes).transmission == 1)
        gear = controls::stepChoiceOfThree(app, byte(app, car + kCarGear));
    else
        gear = controls::stepChoice(app, byte(app, car + kCarGear),
                                                             at(app, at(app, car + kCarHandlingRecord) + 8));
    putByte(app, car + kCarGearAsked, gear);
    putByte(app, car + kCarButton4, (byte(app, kControls + 6) & 4) ? 1 : 0);
    putByte(app, car + kCarButton8, (byte(app, kControls + 6) & 8) ? 1 : 0);
    putByte(app, car + kCarButton80, (byte(app, kControls + 6) & 0x80) ? 1 : 0);
    if (byte(app, kControls + 6) & 0x40)
    {
        const u32 lights = at(app, car + kCarLights) + 1;
        put(app, car + kCarLights, lights);
        put(app, car + kCarLights, u32(s32(lights) % 3));
    }
    if (byte(app, kControls + 6) & 2)
    {
        if (byte(app, car + kCarFlags) & 0x20)
            aidrive::jumpBehind(app, car, true);
        else
            racestart::resetCarOf(app, car);
    }
}

// The render states the game keeps (setRenderState's cache), -1 for none.
constexpr u32 kStateTexture = 0x554e54, kStateAlpha = 0x554e58, kStateDepthBias = 0x554e5c;
// The render states' numbers the drawers set themselves.
constexpr u32 kTextureState = 1, kFogColourState = 3, kAlphaTestState = 0x68, kDepthBiasState = 0x15;
// The driver's depth for the HUD (0 off the card), the card's, the race's depth bias.
constexpr u32 kHudDepth = 0x7a3a60, kCardDepth = 0x7a3a68, kRaceDepthBias = 0x7a3a64;

/* The cached render states forgotten (-1), so that each is set again.  They are the drawing's own: in their
 * place among the lists still to be drawn (port_lists.h). */
void forgetStates(App* app)
{
    if (port::lists::behind())
    {
        port::lists::post(app, [](App* its, const u32*) { forgetStates(its); }, {});
        return;
    }
    for (const u32 state : {0x554e58u, 0x554e5cu, 0x554e60u, 0x554e64u, 0x554e68u, 0x554e6cu, 0x554e54u})
        put(app, state, 0xffffffff);
}

namespace
{

/* graphics::setRenderState (state, value), as C++: its core leaves eax its
 * answer, as the code does. */
void setRenderState(App* app, u32 state, u32 value)
{
    graphics::sendState(app, state, value);
}

/* The render states set in turn. */
void setStates(App* app, std::initializer_list<std::pair<u32, u32>> states)
{
    for (const auto& s : states)
        setRenderState(app, s.first, s.second);
}

}  // namespace

/* The render states for 2D text: states forgotten, then 0xd, 0x15, 0x68, 2
 * and 4 all 0. */
void textStates(App* app)
{
    forgetStates(app);
    setStates(app, {{0xd, 0}, {0x15, 0}, {0x68, 0}, {2, 0}, {4, 0}});
}

namespace
{

/* The same states, 4 first. */
void pictureStates(App* app)
{
    forgetStates(app);
    setStates(app, {{4, 0}, {0xd, 0}, {0x15, 0}, {0x68, 0}, {2, 0}});
}

}  // namespace

/* The render states for the race's HUD: the driver's depth (the card's while
 * the text is projected, else 0), the depth offsets, states forgotten, then 4
 * that depth, 0xd 1, 0x15 the depth bias, 0x68 and 2 0 -- each value read
 * after the call before it, as the code reads it. */
void hudStates(App* app)
{
    put(app, kHudDepth, gameSettings(app).projectedText != 0 ? at(app, kCardDepth) : 0);
    decompiled::depthOffsetsSet(app);
    forgetStates(app);
    setRenderState(app, 4, at(app, kHudDepth));
    setRenderState(app, 0xd, 1);
    setRenderState(app, 0x15, at(app, kRaceDepthBias));
    setStates(app, {{0x68, 0}, {2, 0}});
}

/* The render states for the 2D screens: states forgotten, then 0xd, 0x15,
 * 0x68 0, 2 1, 4 0, 0x2c2 1. */
void screenStates(App* app)
{
    forgetStates(app);
    setStates(app, {{0xd, 0}, {0x15, 0}, {0x68, 0}, {2, 1}, {4, 0}, {0x2c2, 1}});
}

/* A view pass's layer that draws nothing: what its callers hand it (eax how many quads, edx the
 * layer) goes unread. */
void layerNothing(App*, u32, u32)
{
}

/* The main pass's second and first layers: nothing; the layer its callers hand it (eax) goes
 * unread. */
void secondLayerNothing(App*, u32)
{
}

void firstLayerNothing(App*, u32)
{
}

// A polygon list's record, as the drawers read it: the next (+0), its kind
// (+4, a word: 0 a quad, 1 a triangle), its flags (+6: 1 the alpha test, 2
// its corners' texture coordinates kept, 4 no depth bias, 0x10 drawn by z),
// its corners (+8 on), its texture (+0x18: the handle +4, the coordinates
// from +8).
constexpr u32 kRecordKind = 4, kRecordFlags = 6, kRecordCorners = 8, kRecordTexture = 0x18;
constexpr u32 kTextureHandle = 4;
constexpr u32 kCornerU = 0x18, kCornerV = 0x1c;  // a corner's texture coordinates
constexpr u32 kKindQuad = 0, kKindTriangle = 1;

namespace
{

/* THRASH_setstate (state, value) (port::driver::setState), the
 * value kept at `kept` first. */
void setThrashState(App* app, u32 state, u32 value, u32 kept)
{
    put(app, kept, value);
    port::driver::setState(app, state, value);
}

/* The drawers' alpha test, on for `on`, set only where it changes. */
void alphaState(App* app, bool on)
{
    const u32 value = on ? 1 : 0;
    if (at(app, kStateAlpha) == value)
        return;
    setThrashState(app, kAlphaTestState, value, kStateAlpha);
}

/* The drawers' texture: the record's texture's handle, or none, set only
 * where it changes.  `texture` as the code read it before the coordinates'
 * copy; the handle from the record's texture read again. */
void textureState(App* app, u32 record, u32 texture)
{
    if (texture != 0)
    {
        const u32 handle = at(app, at(app, record + kRecordTexture) + kTextureHandle);
        if (at(app, kStateTexture) != handle)
            setThrashState(app, kTextureState, handle, kStateTexture);
        return;
    }
    if (at(app, kStateTexture) == 0)
        return;
    setThrashState(app, kTextureState, 0, kStateTexture);
}

/* The drawers' depth bias: none for the record's flag 4, else the race's;
 * set only where it changes. */
void depthBiasState(App* app, u8 flags)
{
    const u32 bias = (flags & 4) ? 0 : at(app, kRaceDepthBias);
    if (at(app, kStateDepthBias) == bias)
        return;
    setThrashState(app, kDepthBiasState, bias, kStateDepthBias);
}

/* A drawer's draw call, as C++: the triangle (0x4c11b0), the triangle by z (0x4c1aa0), the quad
 * (0x4c12e0), the flat triangle (0x4c0b20). */
void drawTriangle(App* app, u32 a, u32 b, u32 c)
{
    vertices::clipTriangleCore(app, a, b, c);
}

void drawTriangleByZ(App* app, u32 a, u32 b, u32 c)
{
    vertices::clipTriangleByZCore(app, a, b, c);
}

void drawQuad(App* app, u32 a, u32 b, u32 c, u32 d)
{
    vertices::clipQuadCore(app, a, b, c, d);
}

/* The quad by z (0x4c20e0, render::quadByZ: called directly, it has no typed core). */
void drawQuadByZ(App* app, u32 a, u32 b, u32 c, u32 d)
{
    render::quadByZDrawn(app, a, b, c, d);
}

void drawFlat(App* app, u32 a, u32 b)
{
    render::lineDrawn(app, a, b);
}

/* The next record of a drawer's run: 0 at the list's end, the record itself
 * of another kind; nullopt to go on with it. */
std::optional<u32> runEnds(App* app, u32 next, u32 kind)
{
    if (next == 0 || half(app, next + kRecordKind) != kind)
        return next;
    return std::nullopt;
}

}  // namespace

/* The flat triangle at `record`: no texture, the alpha test by its flags,
 * drawn (its corners +8 and +0xc).  The next record. */
u32 flatTriangle(App* app, u32 record)
{
    const u32 first = at(app, record + kRecordCorners), second = at(app, record + kRecordCorners + 4);
    if (at(app, kStateTexture) != 0)
        setThrashState(app, kTextureState, 0, kStateTexture);
    alphaState(app, (byte(app, record + kRecordFlags) & 1) != 0);
    drawFlat(app, first, second);
    return at(app, record);
}

/* The triangles from `record` on, while they are triangles: the alpha test
 * by the flags, the texture's coordinates into the three corners unless flag
 * 2 (the first's as floats, the others' as words, each from the record's
 * texture read again), the texture, the depth bias by flag 4, the triangle
 * drawn -- by z for flag 0x10; a headlight pool drawn without writing depth
 * (render::RoadLightDepth).  The next record, or. */
u32 trianglesByZ(App* app, u32 record)
{
    render::RoadLightDepth depth(app);  // the port's: headlight pools drawn without writing depth
    for (;;)
    {
        const u32 first = at(app, record + kRecordCorners), second = at(app, record + kRecordCorners + 4);
        const u32 third = at(app, record + kRecordCorners + 8);
        const u8 flags = byte(app, record + kRecordFlags);
        alphaState(app, (flags & 1) != 0);
        const u32 texture = at(app, record + kRecordTexture);
        const auto from = [&](u32 offset) { return at(app, record + kRecordTexture) + offset; };
        if (texture != 0 && !(flags & 2))
        {
            storeFloat(app, first + kCornerU, loadFloat(app, from(8)));
            storeFloat(app, first + kCornerV, loadFloat(app, from(0xc)));
            put(app, second + kCornerU, at(app, from(0x10)));
            put(app, second + kCornerV, at(app, from(0x14)));
            put(app, third + kCornerU, at(app, from(0x18)));
            put(app, third + kCornerV, at(app, from(0x1c)));
        }
        textureState(app, record, texture);
        depthBiasState(app, flags);
        depth.hold(texture);
        if (flags & 0x10)
            drawTriangleByZ(app, first, second, third);
        else
            drawTriangle(app, first, second, third);
        if (const auto next = runEnds(app, at(app, record), kKindTriangle))
            return *next;
        record = at(app, record);
    }
}

/* The quads from `record` on, while they are quads: as trianglesByZ, four
 * corners, the first's and third's coordinates as floats; a road light drawn without
 * writing depth (render::RoadLightDepth). */
u32 quadsByZ(App* app, u32 record)
{
    render::RoadLightDepth depth(app);
    for (;;)
    {
        const u32 first = at(app, record + kRecordCorners), third = at(app, record + kRecordCorners + 8);
        const u32 second = at(app, record + kRecordCorners + 4), fourth = at(app, record + kRecordCorners + 0xc);
        const u8 flags = byte(app, record + kRecordFlags);
        alphaState(app, (flags & 1) != 0);
        const u32 texture = at(app, record + kRecordTexture);
        const auto from = [&](u32 offset) { return at(app, record + kRecordTexture) + offset; };
        if (texture != 0 && !(flags & 2))
        {
            storeFloat(app, first + kCornerU, loadFloat(app, from(8)));
            storeFloat(app, first + kCornerV, loadFloat(app, from(0xc)));
            put(app, second + kCornerU, at(app, from(0x10)));
            put(app, second + kCornerV, at(app, from(0x14)));
            storeFloat(app, third + kCornerU, loadFloat(app, from(0x18)));
            storeFloat(app, third + kCornerV, loadFloat(app, from(0x1c)));
            put(app, fourth + kCornerU, at(app, from(0x20)));
            put(app, fourth + kCornerV, at(app, from(0x24)));
        }
        textureState(app, record, texture);
        depthBiasState(app, flags);
        depth.hold(texture);
        if (flags & 0x10)
            drawQuadByZ(app, first, second, third, fourth);
        else
            drawQuad(app, first, second, third, fourth);
        if (const auto next = runEnds(app, at(app, record), kKindQuad))
            return *next;
        record = at(app, record);
    }
}

/* The triangles with colours of their own from `record` on -- the driver's
 * on the card (0x434380), for `onCard`, or the other (0x433e30), tail-called with the
 * record in eax.  What it leaves in eax, the next record. */
u32 ownColourTriangles(App* app, u32 record, bool onCard)
{
    if (onCard)
    {
        const u32 next = vertices::submitPolygonsCore(app, record);
        return next;
    }
    const u32 next = render::colouredTrianglesOf(app, record);
    return next;
}

/* A render state's record: state +8, value +0xc set.  The next record. */
u32 stateFromRecord(App* app, u32 record)
{
    setRenderState(app, at(app, record + 8), at(app, record + 0xc));
    return at(app, record);
}

// The polygon lists' drawers by a record's kind (0 to 5), for each of the two sets the driver's abilities give.
enum class Drawer
{
    None,
    TrianglesByZ,
    QuadsByZ,
    FlatTriangle,
    OwnColourTriangles,
    StateFromRecord,
    ColouredQuadRecord,
    LineRecord,
    TriangleList,
    QuadList,
};
constexpr unsigned kDrawerKinds = 6;
constexpr Drawer kDrawersByZ[kDrawerKinds] = {
    Drawer::QuadsByZ, Drawer::TrianglesByZ, Drawer::ColouredQuadRecord,
    Drawer::OwnColourTriangles, Drawer::FlatTriangle, Drawer::StateFromRecord,
};
constexpr Drawer kDrawersLists[kDrawerKinds] = {
    Drawer::QuadList, Drawer::TriangleList, Drawer::ColouredQuadRecord,
    Drawer::OwnColourTriangles, Drawer::LineRecord, Drawer::StateFromRecord,
};
// The set chosen (render::choosePolygonDrawers); none until the drivers' abilities are known.
static PolygonDrawers gPolygonDrawers = PolygonDrawers::None;

namespace
{

/* The polygon list from `record`: state 0xd 1, then each record handed to
 * the drawer of its kind, which gives back the next; `onCard` as [0x7a3a60] was
 * when the game asked for it.  On the lists' own thread, as a rule, which runs
 * nothing of the game's: no safepoint here or in the drawers. */
void listDrawn(App* app, u32 record, bool onCard)
{
    setRenderState(app, 0xd, 1);
    while (record != 0)
    {
        const u32 kind = u32(s32(at(app, record + 2)) >> 16);
        if (kind == vertices::kPartKind && gPolygonDrawers != PolygonDrawers::None)
        {
            record = vertices::submitPartsCore(app, record);  // the port's: cars, by parts
            continue;
        }
        // The graphics' two drawers read the next record after the record is drawn.
        Drawer drawer = Drawer::None;
        if (kind < kDrawerKinds && gPolygonDrawers != PolygonDrawers::None)
            drawer = (gPolygonDrawers == PolygonDrawers::ByZ ? kDrawersByZ : kDrawersLists)[kind];
        u32 next;
        switch (drawer)
        {
        case Drawer::TrianglesByZ:
            next = trianglesByZ(app, record);
            break;
        case Drawer::QuadsByZ:
            next = quadsByZ(app, record);
            break;
        case Drawer::FlatTriangle:
            next = flatTriangle(app, record);
            break;
        case Drawer::OwnColourTriangles:
            next = ownColourTriangles(app, record, onCard);
            break;
        case Drawer::StateFromRecord:
            next = stateFromRecord(app, record);
            break;
        case Drawer::ColouredQuadRecord:
            graphics::colouredQuadRecord(app, record);
            next = at(app, record);
            break;
        case Drawer::LineRecord:
            graphics::lineRecord(app, record);
            next = at(app, record);
            break;
        case Drawer::TriangleList:
            // native_vertices' triangle and quad lists (the drivers without the abilities) give back the
            // record they stopped at.
            next = vertices::triangleListOf(app, record);
            break;
        case Drawer::QuadList:
            next = vertices::quadListOf(app, record);
            break;
        case Drawer::None:
            // Not drawn: on to the next record, as a drawer gives it back.
            next = at(app, record);
            break;
        }
        record = next;
    }
}

}  // namespace

/* The polygon list from `record` left to be drawn after what the driver was asked for before it (port_lists.h). */
void drawList(App* app, u32 record)
{
    port::lists::post(app, [](App* its, const u32* words) { listDrawn(its, words[0], words[1] != 0); },
                      {record, at(app, kHudDepth)});
}

void polygonDrawersChosen(PolygonDrawers drawers)
{
    port::lists::finish();
    gPolygonDrawers = drawers;
}

// Whether the view is drawn mirrored.
constexpr u32 kViewMirrored = 0x554e4c;

/* Whether the view at `view` is mirrored (its first word 1) against the
 * mirrored screen, into kViewMirrored; that. */
u32 setViewMirrored(App* app, u32 view)
{
    const u32 mirrored = (at(app, view) == 1 ? 1 : 0) ^ gameSettings(app).mirrored;
    put(app, kViewMirrored, mirrored);
    return mirrored;
}

// The frames drawn.
constexpr u32 kFramesDrawn = 0x5f1fa8;

/* 0x434a80's, as C++ (native_collide.h): 0x41d610 with the settings' view distance. */
void raceViewDistanceChosen(App* app)
{
    track::chooseViewDistance(app, gameSettings(app).viewDistance);
}

// The race's fog colour: blue, green, red bytes.
constexpr u32 kFogColour = 0x6ff9f8;

/* The race's fog colour set: its bytes as blue, green and red, alpha 0xff. */
void fogColour(App* app)
{
    const u32 colour = 0xff000000 | u32(byte(app, kFogColour + 2)) << 16 | u32(byte(app, kFogColour + 1)) << 8
                         | byte(app, kFogColour);
    setRenderState(app, kFogColourState, colour);
}

// The screen's clip edges, as a float's bits: the far depth, left, right,
// top and bottom.
constexpr u32 kClipFar = 0x7d34f8, kClipLeft = 0x7d34fc, kClipRight = 0x7d350c, kClipTop = 0x7d3504;
constexpr u32 kClipBottom = 0x7d3500;
// A drawn corner, 0x20 bytes: x, y, depth, w, its colour, its clip code (a
// byte), its texture's u and v.
constexpr u32 kVertexX = 0, kVertexY = 4, kVertexZ = 8, kVertexW = 0xc, kVertexColour = 0x10;
constexpr u32 kVertexClip = 0x14, kVertexU = 0x18, kVertexV = 0x1c;
constexpr u32 kJustUnderOne = 0x3f7fff00, kWhite = 0xffffffff;
// The mouse's position (its four words to eax, edx, ebx and ecx), the view's
// corner (0x4dab10, menuwidgets's: to eax and edx), a quad drawn (its corners eax,
// edx, ebx, ecx).
// The pointers' records (0x2c bytes: the texture, then the corners' u and
// v), which is shown.
constexpr u32 kPointers = 0x8b41dc, kPointer = 0x563d3c, kPointerRecordBytes = 0x2c;

namespace
{

/* A corner's clip code (as native_graphics.cpp's shapeClipCode has it): 0x10
 * for its w at or past the far edge, else 8 above or 4 below, 1 left of or 2
 * right of the screen's rectangle; each a float's bits compared as integers,
 * a negative one as short. */
u8 clipCodeOf(App* app, const u32* corner)
{
    const u32 w = corner[kVertexW / 4];
    if ((w & 0x80000000) || s32(w) >= s32(at(app, kClipFar)))
        return 0x10;
    u8 code = 0;
    const u32 y = corner[kVertexY / 4];
    if ((y & 0x80000000) || s32(y) < s32(at(app, kClipTop)))
        code |= 8;
    else if (s32(y) > s32(at(app, kClipBottom)))
        code |= 4;
    const u32 x = corner[kVertexX / 4];
    if ((x & 0x80000000) || s32(x) < s32(at(app, kClipLeft)))
        code |= 1;
    else if (s32(x) > s32(at(app, kClipRight)))
        code |= 2;
    return code;
}

}  // namespace

/* The mouse's pointer drawn in the race: where the mouse is, less the view's
 * corner, as a 32 by 32 quad of four corners (eight words each) -- at depth 0, w just under 1, white -- its
 * texture's coordinates and the texture from the pointer's record, each corner's clip
 * code, the texture set (state 1) and the quad drawn. */
void pointerDrawn(App* app)
{
    u32 view[2] = {};  // the view's corner (zero where menuwidgets's pointerHotSpot leaves it)
    u32 corners[4][8] = {};
    u32 mouse[4] = {};  // the buttons, x, y and the wheel
    controls::host::mouseRead(app, &mouse[0], &mouse[1], &mouse[2], &mouse[3]);
    frontend::menuwidgets::pointerHotSpot(app, &view[0], &view[1]);
    const auto word = [&](u32 corner, u32 field) -> u32& { return corners[corner][field / 4]; };
    const auto storeCorner = [&](u32 corner, u32 field, const Float& value) {
        const float single = float(value);
        std::memcpy(&word(corner, field), &single, sizeof single);
    };
    const auto loadCorner = [&](u32 corner, u32 field) {
        float single;
        std::memcpy(&single, &word(corner, field), sizeof single);
        return Float(single);
    };
    // The corners' x and y: the mouse's, and 32 on, each a float as stored.
    const float left = float(Float(s32(mouse[1] - view[0])));
    storeCorner(3, kVertexX, left);
    for (const u32 c : {3, 2, 1, 0})
        word(c, kVertexW) = kJustUnderOne;
    for (const u32 c : {2, 1, 0})
        word(c, kVertexX) = word(3, kVertexX);
    const Float size = Float(kPointerSize);
    storeCorner(1, kVertexX, fp::add(loadCorner(3, kVertexX), size));
    const float top = float(Float(s32(mouse[2] - view[1])));
    storeCorner(3, kVertexY, top);
    for (const u32 c : {2, 1, 0})
        word(c, kVertexY) = word(3, kVertexY);
    storeCorner(2, kVertexY, fp::add(size, loadCorner(3, kVertexY)));
    word(2, kVertexX) = word(1, kVertexX);
    word(3, kVertexY) = word(2, kVertexY);
    // The pointer's record: its texture, then each corner's u and v.
    const u32 record = kPointers + at(app, kPointer) * kPointerRecordBytes;
    word(3, kVertexZ) = 0;
    word(0, kVertexU) = at(app, record + 4);
    word(2, kVertexZ) = 0;
    word(0, kVertexV) = at(app, record + 8);
    word(1, kVertexZ) = 0;
    word(1, kVertexU) = at(app, record + 0xc);
    word(0, kVertexZ) = 0;
    word(1, kVertexV) = at(app, record + 0x10);
    word(3, kVertexColour) = kWhite;
    word(2, kVertexU) = at(app, record + 0x14);
    word(2, kVertexColour) = kWhite;
    word(2, kVertexV) = at(app, record + 0x18);
    word(1, kVertexColour) = kWhite;
    word(3, kVertexU) = at(app, record + 0x1c);
    word(0, kVertexColour) = kWhite;
    word(3, kVertexV) = at(app, record + 0x20);
    for (u32 c = 0; c < 4; ++c)
        word(c, kVertexClip) = clipCodeOf(app, corners[c]);
    setRenderState(app, kTextureState, at(app, kPointers + at(app, kPointer) * kPointerRecordBytes));
    vertices::quadClippedOn(app, corners[0], corners[1], corners[2], corners[3]);
}

// The race's messages (chat): their channels and lines in a block of
// 0x24c8 bytes (0x554f04) -- the line's length (+0), the lines a channel
// keeps (+4), the channels (+8), its kind (+0xc), the copy's start (+0x10),
// scrolling (+0x20), and from +0x28 a channel of 0x494 bytes each (its
// line kept +0, its first +4, its next +8, from +0xc lines of 0x74 bytes:
// where its text is +0, +4, its length +8, its text from +0xc) -- the
// lines copied out into another of 0x3f8 (0x554f08: its count, then lines
// of 0x65 bytes), and whether they are in use (0x554f0c).
constexpr u32 kMessages = 0x554f04, kMessageCopy = 0x554f08, kMessagesOn = 0x554f0c;
constexpr u32 kMessagesBytes = 0x24c8, kCopyBytes = 0x3f8;
constexpr u32 kLineLength = 0, kLinesKept = 4, kChannelCount = 8, kMessagesKind = 0xc, kCopyStart = 0x10;
constexpr u32 kScrolling = 0x20, kChannels = 0x28;
constexpr u32 kChannelBytes = 0x494, kChannelKept = 0, kChannelFirst = 4, kChannelNext = 8, kChannelLines = 0xc;
constexpr u32 kLineBytes = 0x74, kLineStart = 0, kLineFrom = 4, kLineCount = 8, kLineText = 0xc;
constexpr u32 kCopyLineBytes = 0x65;
constexpr u32 kMessagesAdded = 0x5f3fd8;  // the texts added, counted

namespace
{

/* The game's allocate (0x4e1620, ea::reservememadr): `bytes`, of no name, aligned to 0x10. */
u32 allocate(App* app, u32 bytes)
{
    constexpr u32 kNoName = 0x537490, kAlignment = 0x10;
    return ea::reserved(app, kNoName, bytes, kAlignment);
}

/* The game's fill with zeros (0x4e070c): `bytes` at `block`. */
void fillZero(App* app, u32 block, u32 bytes)
{
    ea::clearBytes(app, block, bytes);
}

/* The game's memmove (0x4ea4f0, ea::memmove): `bytes` from `from` to `to`. */
void moveMemory(App* app, u32 from, u32 to, u32 bytes)
{
    ea::moveMemory(app, to, from, bytes);
}

/* The game's free (0x4e1890, ea::purgememadr): what it gives back. */
u32 freeBlock(App* app, u32 block)
{
    return ea::purgeBlock(app, block);
}

/* idiv: `value` (its sign extended) divided by `by`, the remainder. */
u32 remainder(u32 value, u32 by)
{
    return u32(std::int64_t(s32(value)) % s32(by));
}

}  // namespace

/* The messages' blocks allocated and cleared, their settings from the eight
 * words at `settings` (the line's length and the lines kept made larger by
 * its +0xc, the second if the lines kept are more than 1), the copy's count
 * the lines kept as given; in use.  The copy's block, as the code leaves it
 * in eax. */
u32 openChannels(App* app, const u32* settings)
{
    u32 length = settings[2], lines = settings[1];
    const u32 more = settings[3];
    if (more != 0)
    {
        if (s32(lines) > 1)
            lines += more;
        else
            length += more;
    }
    const u32 messages = allocate(app, kMessagesBytes);
    put(app, kMessages, messages);
    fillZero(app, messages, kMessagesBytes);
    // memmove (0x4ea4f0) of the eight words, which nothing overlaps.
    std::memcpy(&app->getMemory<u32>(at(app, kMessages) + kChannelCount), settings, 0x20);
    const u32 block = at(app, kMessages);
    put(app, block + kLinesKept, lines);
    put(app, block + kLineLength, length);
    const u32 copy = allocate(app, kCopyBytes);
    put(app, kMessageCopy, copy);
    fillZero(app, copy, kCopyBytes);
    const u32 copyAt = at(app, kMessageCopy);
    put(app, copyAt, settings[1]);
    put(app, kMessagesOn, 1);
    return copyAt;
}

/* The messages out of use, their blocks freed. */
void closeChannels(App* app)
{
    const u32 messages = at(app, kMessages);
    put(app, kMessagesOn, 0);
    if (messages != 0)
        freeBlock(app, messages);
    const u32 copy = at(app, kMessageCopy);
    if (copy != 0)
        freeBlock(app, copy);
    put(app, kMessages, 0);
    put(app, kMessageCopy, 0);
}

namespace
{

/* Where line `line` of channel `channel` is. */
u32 lineAt(App* app, u32 channel, u32 line)
{
    return at(app, kMessages) + kChannels + channel * kChannelBytes + kChannelLines + line * kLineBytes;
}

/* Line `line` of channel `channel` cleared: its words and its text's first
 * byte 0. */
void clearLine(App* app, u32 channel, u32 line)
{
    const u32 to = lineAt(app, channel, line);
    put(app, to + kLineStart, 0);
    put(app, to + kLineFrom, 0);
    put(app, to + kLineCount, 0);
    putByte(app, to + kLineText, 0);
}

/* Channel `channel` cleared while the messages are in use: its lines, its
 * kept, first and next line 0 -- out of use the while.  What the code leaves
 * in eax: the messages' block, or the channel out of use. */
u32 clearChannel(App* app, u32 channel)
{
    const u32 on = at(app, kMessagesOn);
    if (on == 0)
        return channel;
    put(app, kMessagesOn, 0);
    for (u32 line = 0; s32(line) < s32(at(app, at(app, kMessages) + kLinesKept)); ++line)
        clearLine(app, channel, line);
    const u32 messages = at(app, kMessages);
    const u32 to = messages + channel * kChannelBytes + kChannels;
    put(app, to + kChannelKept, 0);
    put(app, to + kChannelFirst, 0);
    put(app, kMessagesOn, on);
    put(app, to + kChannelNext, 0);
    return messages;
}

}  // namespace

/* Every channel cleared.  The messages' block, as the code leaves it in eax. */
u32 clearAllChannels(App* app)
{
    for (u32 channel = 0; s32(channel) < s32(at(app, at(app, kMessages) + kChannelCount)); ++channel)
        clearChannel(app, channel);
    return at(app, kMessages);
}

namespace
{

/* What a channel's scrolling does: nothing but read the messages' block. */
u32 channelScrolled(App* app)
{
    return at(app, kMessages);
}

/* The character `character` added to channel `channel`'s next line,
 * while the messages are in use: at the line's length, for messages of kind
 * 1, the line starts again and its +4 moves on (of the line's length plus
 * one); for another kind the next line taken (cleared) and the first moved
 * on as they meet, scrolled, and the kept the first.  Its text ended after
 * it.  1, or 0 out of use. */
u32 addCharacter(App* app, u32 channel, u8 character)
{
    if (at(app, kMessagesOn) == 0)
        return 0;
    const u32 messages = at(app, kMessages);
    const u32 offset = channel * kChannelBytes;
    const u32 channelAt = offset + messages + kChannels;
    const u32 line = messages + kChannels + offset + kChannelLines + at(app, channelAt + kChannelNext) * kLineBytes;
    const u32 count = at(app, line + kLineCount);
    put(app, line + kLineCount, count + 1);
    putByte(app, line + kLineText + count, character);
    if (at(app, messages + kMessagesKind) == 1)
    {
        if (s32(at(app, messages + kLineLength)) < s32(at(app, line + kLineCount)))
            put(app, line + kLineCount, 0);
        const u32 from = at(app, line + kLineFrom);
        if (from == at(app, line + kLineCount))
        {
            put(app, line + kLineFrom, from + 1);
            put(app, line + kLineFrom, remainder(from + 1, at(app, at(app, kMessages) + kLineLength) + 1));
        }
        put(app, line + kLineStart, at(app, line + kLineFrom));
    }
    else
    {
        if (at(app, messages + kLineLength) == at(app, line + kLineCount))
        {
            const u32 next = at(app, channelAt + kChannelNext) + 1;
            put(app, channelAt + kChannelNext, next);
            const u32 taken = remainder(next, at(app, messages + kLinesKept));
            put(app, channelAt + kChannelNext, taken);
            clearLine(app, channel, taken);
            const u32 block = at(app, kMessages);
            const u32 now = offset + block + kChannels;
            const u32 first = at(app, now + kChannelFirst);
            if (at(app, now + kChannelNext) == first)
            {
                put(app, now + kChannelFirst, first + 1);
                put(app, now + kChannelFirst, remainder(first + 1, at(app, block + kLinesKept)));
            }
        }
        if (at(app, at(app, kMessages) + kScrolling) != 0)
            channelScrolled(app);
        const u32 now = at(app, kMessages) + channel * kChannelBytes + kChannels;
        put(app, now + kChannelKept, at(app, now + kChannelFirst));
    }
    putByte(app, line + kLineText + at(app, line + kLineCount), 0);
    return 1;
}

}  // namespace

/* The text at `text` added to channel `channel` a character at a time, up
 * to the line's length, the rest of the line filled with 0s; the additions
 * counted.  1, or 0 out of use or when a character could not be added. */
u32 addText(App* app, u32 channel, u32 text)
{
    return host::addText(app, channel, arena::text(app, text));
}

/* addText of the text where the caller holds it (the arena's through arena::text). */
u32 host::addText(App* app, u32 channel, const char* text)
{
    if (at(app, kMessagesOn) == 0)
        return 0;
    put(app, kMessagesAdded, at(app, kMessagesAdded) + 1);
    u32 added = 0;
    for (; *text != 0 && s32(added) < s32(at(app, at(app, kMessages) + kLineLength)); ++added, ++text)
        if (addCharacter(app, channel, nfs::u8(*text)) == 0)
            return 0;
    for (; s32(added) < s32(at(app, at(app, kMessages) + kLineLength)); ++added)
        if (addCharacter(app, channel, 0) == 0)
            return 0;
    return 1;
}

namespace
{

/* Channel `channel`'s lines copied out: for a copy of one line, as many of
 * the channel's text bytes from the copy's start as fit, in one or two
 * pieces; else each of its lines from the kept one on (of the lines kept,
 * round), 0x65 bytes apart, by the code's inlined strcpy.  The copy's block. */
u32 copyChannel(App* app, u32 channel)
{
    const u32 offset = channel * kChannelBytes;
    const u32 count = at(app, at(app, kMessageCopy));
    if (count == 1)
    {
        const u32 messages = at(app, kMessages);
        const u32 wanted = at(app, messages + kCopyStart) + count;
        const u32 start = at(app, offset + messages + kChannels + kChannelLines + kLineStart);
        u32 piece = wanted;
        if (s32(wanted) < s32(start + wanted))
            piece = at(app, messages + kLineLength) - start + 1;
        const u32 text = at(app, kMessages) + kChannels + offset + kChannelLines + kLineText;
        moveMemory(app, text + start, at(app, kMessageCopy) + 4, piece);
        if (s32(piece) < s32(wanted))
            moveMemory(app, at(app, kMessages) + kChannels + offset + kChannelLines + kLineText,
                           at(app, kMessageCopy) + 4 + piece, wanted - piece);
    }
    else
    {
        const u32 kept = at(app, offset + at(app, kMessages) + kChannels + kChannelKept);
        for (u32 i = 0; s32(i) < s32(at(app, at(app, kMessageCopy))); ++i)
        {
            const u32 messages = at(app, kMessages);
            const u32 line = remainder(kept + i, at(app, messages + kLinesKept));
            u32 from = channel * kChannelBytes + messages + kChannels + kChannelLines + line * kLineBytes + kLineText;
            u32 to = at(app, kMessageCopy) + 4 + i * kCopyLineBytes;
            for (;;)
            {
                const u8 c = byte(app, from++);
                putByte(app, to++, c);
                if (c == 0)
                    break;
            }
        }
    }
    return at(app, kMessageCopy);
}

}  // namespace

// The hash's seed: the whole product, its low 16 bits, the odd seed.
constexpr u32 kHashProduct = 0x554f14, kHashSeed16 = 0x554f10, kHashOdd = 0x554f18;

/* A hash's seed from `seed`: it made odd and three times it made odd,
 * multiplied eight times by the first, kept to 16 bits but the last.  The
 * odd three times, as the code leaves it in eax. */
u32 seedTheHash(App* app, u32 seed)
{
    const u32 odd = (seed & 1) ? seed : seed + 1;
    u32 triple = seed * 3;
    if (!(triple & 1))
        ++triple;
    u32 product = (odd * triple) & 0xffff;
    for (int i = 0; i < 7; ++i)
    {
        product *= odd;
        if (i < 6)
            product &= 0xffff;
    }
    put(app, kHashProduct, product);
    put(app, kHashSeed16, product & 0xffff);
    put(app, kHashOdd, odd);
    return triple;
}

/* The typed cores the game's other code calls (native_collide.h), under the game's addresses. */
void picturesStated(App* app)
{
    pictureStates(app);
}

u32 messageLinesCopied(App* app, u32 channel)
{
    return copyChannel(app, channel);
}

u32 raceTextOfFrame(App* app)
{
    return frontend::raceloop::useClip(app, 0x7cdac0u);
}

void frameCounted(App* app)
{
    put(app, kFramesDrawn, at(app, kFramesDrawn) + 1);
}

void raceStartPrepared(App* app)
{
    render::polygonDrawersSet(app);
}

void carListCleared(App* app)
{
    put(app, kCarCount, 0);
}

void listDrawnMirrored(App* app, u32 view, u32 list)
{
    setViewMirrored(app, view);
    drawList(app, list);
}

}  // namespace collide
}  // namespace nfs3hp
