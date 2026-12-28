#include "native_frontend_renderobjects.h"
#include "native_load_carmodels.h"
#include "native_collide.h"
#include "crt.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_aiplan.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_draw.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_rendersky.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "port_draw2d.h"
#include "port_menus.h"
#include "port_shapes.h"
#include "port_snd.h"
#include "port_thrash.h"
#include "native_graphics.h"
#include <nfs3hp.h>
#include <game_float.h>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>

#include "race_float.h"

/* What the race draws besides the track and the cars' bodies, decompiled:
 *
 *   the cones        two rows of them along the road, one of the six aids at
 *                    [0x6fd498]: set out as a race loads, knocked over by the cars,
 *                    flying under their own physics, each drawn as the model "%scone";
 *   the lightning    a bolt made of a tree of up to 240 segments, jittered every
 *                    tick, and the glow its first segment gives the sky;
 *   a model drawn    a model's parts through their chain of transforms, its light,
 *                    colour and environment map;
 *   the object lists the ones the driver's objects are queued on;
 *   small ones       the blinking table of track lights, a rough 3D distance, the
 *                    sky sprites put back at the screen's edges, a float cut to its
 *                    fraction, a 2D rotation, a flat distance test and the picture
 *                    shown on the way back to the menus.
 *
 * All of the game's state stays in arena memory.  What each function leaves in eax
 * and in the registers it does not save is kept, the x87's status word in ax too on
 * the ways out that follow a `fnstsw ax`.
 *
 * Each function is a typed core in frontend::renderobjects (native_frontend_renderobjects.h), in a frame of its
 * own where it hands a buffer of its frame to a function that takes it by address (fe::Locals).  A
 * core of this file calls another as C++, and the typed cores of other files too
 * (native_vertices.h's directly). */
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
using fe::ArenaString;
using Float = nfs::Extended;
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
        return fp::toInteger<s32>(fp::chop(value));  // fistp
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

Float floatWord(const Arena& arena, u32 address)
{
    return Float(arena.floatAt(address));
}

/* A float's bits, as fstp dword [esp] hands an argument over, and back. */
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

/* rep movsd: forwards, a dword at a time. */
void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

/* What a jump reads after `fcom a, b; fnstsw ax; sahf`: jb (jae's opposite) and jbe.
 * Unordered sets every flag, so it counts as below. */
bool isBelow(nfs::u16 status)
{
    return (status & 0x100) != 0;
}

bool isBelowOrEqual(nfs::u16 status)
{
    return (status & 0x4100) != 0;
}

/* The game's 16.16 product: imul, then the middle 32 bits, rounded half up by the
 * carry the shift leaves for adc. */
u32 fixedMultiply(u32 a, u32 b)
{
    const std::int64_t product = std::int64_t(s32(a)) * std::int64_t(s32(b));
    const u32 low = u32(std::uint64_t(product));
    const u32 high = u32(std::uint64_t(product) >> 32);
    return (high << 16) + (low >> 16) + ((low >> 15) & 1);
}

constexpr u32 kTick = 0x7d3684;              // the race's ticks

/* ---------------------------------------------------------------------------
 * The cones
 * ------------------------------------------------------------------------- */

constexpr u32 kSliceCount = 0x5dd940;        // the road's slices, a pair of cones each
constexpr u32 kSlices = 0x5dd948;            // their records, 36 bytes
constexpr u32 kSliceBytes = 36;
constexpr u32 kConeStepTick = 0x55e49c;      // the tick the cones have been stepped to
constexpr u32 kConeRows = 0x55e4a0;          // two arrays, one a side
constexpr u32 kConeModel = 0x55e4a8;

// A slice's record.
constexpr u32 kSliceLanes = 0x13;            // byte: how many lanes on each side, a nibble each
constexpr u32 kSliceAcross = 0x15;           // the dwords from here hold three signed bytes in their tops
constexpr u32 kSliceLeftWidth = 0x17;        // byte
constexpr u32 kSliceRightWidth = 0x1b;       // byte
constexpr u32 kSliceLeftLimit = 0x1c;
constexpr u32 kSliceRightLimit = 0x20;

// A cone's record: 80 bytes.
constexpr u32 kConeBytes = 80;
constexpr u32 kConeDownTimer = 0x00;         // int16: while it runs the cone is gone; -1 it never stands
constexpr u32 kConeFlightTimer = 0x02;       // int16: while it runs the cone flies
constexpr u32 kConeColour = 0x04;
constexpr u32 kConeMatrix = 0x08;
constexpr u32 kConeHome = 0x2c;
constexpr u32 kConePosition = 0x38;
constexpr u32 kConeVelocity = 0x44;

// A car, for what the cones ask of it.
constexpr u32 kCarSlice = 0x1c;
constexpr u32 kCarPosition = 0x98;
constexpr u32 kCarVelocity = 0xa4;
constexpr u32 kCarSpeed = 0xb8;
constexpr u32 kCarMatrix = 0xc0;
constexpr u32 kCarHalfSize = 0x114;
constexpr u32 kCarSkidTimer = 0x168;         // a float: 0 until a knock starts it
constexpr u32 kCarSkidBlend = 0x16c;
constexpr u32 kCarSkidKind = 0x170;
constexpr u32 kCarSkidPlace = 0x178;
constexpr u32 kCarFlags = 0x200;
constexpr u32 kCarTeam = 0x2c4;
constexpr u32 kCarConesHit = 0x2d8;
constexpr u32 kCarConesGood = 0x2dc;
constexpr u32 kCarConesBad = 0x2e0;
constexpr u32 kCarAcross = 0x7b8;

u32 coneRow(const Arena& arena, u32 side)
{
    return arena.dword(kConeRows + 4 * side);
}

u32 coneAt(const Arena& arena, u32 side, u32 slice)
{
    return coneRow(arena, side) + slice * kConeBytes;
}

s32 sliceCount(const Arena& arena)
{
    return s32(arena.dword(kSliceCount));
}

/* A slice near a car or a view: past the road's start or past its end, each only one
 * way, as the game wraps it. */
u32 sliceAhead(const Arena& arena, u32 from, s32 ahead)
{
    const u32 slice = from + u32(ahead);
    if (ahead < 0)
        return s32(slice) < 0 ? slice + arena.dword(kSliceCount) : slice;
    return s32(slice) >= sliceCount(arena) ? slice - arena.dword(kSliceCount) : slice;
}

}  // namespace

/* 0x493380: how far across its slice a kind of road puts a cone, in 16.16: at the
 * outermost lane two metres past its edge, else in the middle of the lane, and always
 * inside the slice's limits. */
nfs::u32 frontend::renderobjects::coneSideOffset(App* app, u32 slice, u32 kind)
{
    Arena arena(app);
    // The game writes [0x5dd948] back as it leaves, what it read: nothing changes.
    const u32 record = arena.dword(kSlices) + slice * kSliceBytes;
    const std::uint8_t lanes = arena.byte(record + kSliceLanes);
    const bool outermost = kind == 6 - u32((lanes >> 4) & 0xf) || kind == u32(lanes & 0xf) + 7;
    u32 offset;
    if (s32(kind) < 7)
    {
        const u32 width = u32(arena.byte(record + kSliceLeftWidth)) << 15;
        const u32 lanesIn = (7 - kind) - 1;
        offset = (0 - lanesIn) * width - (outermost ? 0x20000 : width >> 1);
    }
    else
    {
        const u32 width = u32(arena.byte(record + kSliceRightWidth)) << 15;
        offset = (kind - 7) * width + (outermost ? 0x20000 : width >> 1);
    }
    const u32 most = arena.dword(record + kSliceRightLimit) - 0x20000;
    if (s32(offset) > s32(most))
        offset = most;
    const u32 least = 0x20000 - arena.dword(record + kSliceLeftLimit);
    if (s32(offset) < s32(least))
        offset = least;
    return offset;
}

/* 0x4934c0: where a cone of a side stands on a slice: the slice's centre moved across
 * by the kind of road's offset and four metres to its side, as floats at `out`. */
void frontend::renderobjects::coneEdgePoint(App* app, u32 slice, u32 side, float* out)
{
    Arena arena(app);
    const u32 record = arena.dword(kSlices) + slice * kSliceBytes;
    const u32 centreX = arena.dword(record), centreY = arena.dword(record + 4), centreZ = arena.dword(record + 8);
    // The across vector's three signed bytes, at the top of a dword each, to 16.16.
    const u32 acrossX = u32(s32(arena.dword(record + kSliceAcross)) >> 24) << 9;
    const u32 acrossY = u32(s32(arena.dword(record + kSliceAcross + 1)) >> 24) << 9;
    const u32 acrossZ = u32(s32(arena.dword(record + kSliceAcross + 2)) >> 24) << 9;

    const u32 kind = aiplan::roadKind(app, slice);
    const u32 offset = coneSideOffset(app, slice, kind);
    const u32 outwards = side != 0 ? 0x40000 : 0xfffc0000;

    const u32 x = centreX + fixedMultiply(offset, acrossX) + fixedMultiply(outwards, acrossX);
    const u32 y = centreY + fixedMultiply(offset, acrossY) + fixedMultiply(outwards, acrossY);
    const u32 z = centreZ + fixedMultiply(offset, acrossZ) + fixedMultiply(outwards, acrossZ);

    const Float toMetres = doubleAt(arena, 0x53bd28);
    out[0] = float(fp::mul(Float(s32(x)), toMetres));
    out[1] = float(fp::mul(Float(s32(y)), toMetres));
    out[2] = float(fp::mul(toMetres, Float(s32(z))));
}

/* 0x493640: both rows of cones set out for a race: each cone on its slice, the rows
 * smoothed four times along the road, then each set down on the track, in the track's
 * light, or, off the road, never to stand. */
nfs::u32 frontend::renderobjects::conesPlace(App* app)
{
    Arena arena(app);
    u32 place[0x1e] = {};                    // the place on the track's record
    constexpr u32 kPlaceOffRoad = 0x6c / 4;
    float point[3] = {};
    u32 fixedPoint[3] = {};
    float sum[3] = {};

    for (u32 slice = 0; s32(slice) < sliceCount(arena); ++slice)
        for (u32 side = 0; side < 2; ++side)
        {
            coneEdgePoint(app, slice, side, point);
            std::memcpy(&app->getMemory<float>(coneAt(arena, side, slice) + kConePosition), point, sizeof point);
        }

    for (u32 pass = 0; pass < 4; ++pass)
    {
        // A cone becomes the mean of itself and its neighbours.  The game's "before" for
        // the second side is the first side's own slice, not the one before it.
        u32 before = arena.dword(kSliceCount) - 1;
        for (u32 slice = 0; s32(slice) < sliceCount(arena); ++slice)
            for (u32 side = 0; side < 2; ++side)
            {
                const u32 count = arena.dword(kSliceCount);
                const u32 after = s32(slice + 1) < s32(count) ? slice + 1 : slice + 1 - count;
                const u32 cone = coneAt(arena, side, slice);
                vertices::vec::offset<true>(1, vertices::vec::floats(app, cone + kConePosition),
                                            vertices::vec::floats(app, coneAt(arena, side, before) + kConePosition), sum);
                vertices::vec::offset<true>(1, sum, vertices::vec::floats(app, coneAt(arena, side, after) + kConePosition),
                                            sum);
                const Float third = floatWord(arena, 0x53bd30);
                const Float x = fp::mul(Float(sum[0]), third);
                const Float y = fp::mul(Float(sum[1]), third);
                const Float z = fp::mul(third, Float(sum[2]));
                arena.setFloat(cone + kConePosition, float(x));
                arena.setFloat(cone + kConePosition + 4, float(y));
                arena.setFloat(cone + kConePosition + 8, float(z));
                before = slice;
            }
    }

    u32 slice = 0;
    for (; s32(slice) < sliceCount(arena); ++slice)
        for (u32 side = 0; side < 2; ++side)
        {
            const u32 cone = coneAt(arena, side, slice);
            const Float toFixed = doubleAt(arena, 0x53bd38);
            for (u32 axis = 0; axis < 3; ++axis)
                fixedPoint[axis] = u32(fp::toInteger<s32>(fp::mul(floatWord(arena, cone + kConePosition + 4 * axis), toFixed)));
            trackdata::host::placeAt(app, fixedPoint, 1, slice, place);
            const u32 colour = trackdata::host::placeColour(app, place, 1);

            const Float toMetres = doubleAt(arena, 0x53bd40);
            arena.setFloat(cone + kConePosition, float(fp::mul(Float(s32(fixedPoint[0])), toMetres)));
            arena.setFloat(cone + kConePosition + 4, float(fp::mul(Float(s32(fixedPoint[1])), toMetres)));
            arena.setFloat(cone + kConePosition + 8, float(fp::mul(toMetres, Float(s32(fixedPoint[2])))));

            const u32 surface = trackdata::host::placeSurface(app, place, 1);
            if ((surface & 0x3f) == 0 || place[kPlaceOffRoad] != 0)
            {
                arena.setWord(cone + kConeDownTimer, 0xffff);
                continue;
            }

            // Standing: a little above the road, half way from the track's light to white.
            arena.setFloat(cone + kConePosition + 4, float(fp::add(floatWord(arena, cone + kConePosition + 4), doubleAt(arena, 0x53bd48))));
            const auto lifted = [](u32 channel) { return (((channel & 0xff) + 0xff) >> 1) & 0xff; };
            arena.setDword(cone + kConeColour, 0xff000000u | (lifted(u32(s32(colour) >> 16)) << 16)
                                                   | (lifted(u32(s32(colour) >> 8)) << 8) | lifted(colour));
            copyDwords(arena, cone + kConeHome, cone + kConePosition, 3);
            static const u32 kIdentity[9] = { 0x3f800000, 0, 0, 0, 0x3f800000, 0, 0, 0, 0x3f800000 };
            for (u32 i = 0; i < 9; ++i)
                arena.setDword(cone + kConeMatrix + 4 * i, kIdentity[i]);
        }
    return slice;
}

/* 0x493a30: the car's pass counted, good or bad: early in the race, or when the kind
 * of road is that under its middle or either edge, good. */
nfs::u32 frontend::renderobjects::coneCountPass(App* app, u32 car)
{
    Arena arena(app);
    const u32 slice = arena.dword(car + kCarSlice);
    const u32 kind = aiplan::roadKind(app, slice);
    const u32 acrossBits = arena.dword(car + kCarAcross);
    const Float across = floatWord(arena, car + kCarAcross);
    const u32 halfWidthBits = arena.dword(car + kCarHalfSize);
    const Float halfWidth = floatWord(arena, car + kCarHalfSize);
    const auto countGood = [&] { arena.setDword(car + kCarConesGood, arena.dword(car + kCarConesGood) + 1); };
    if (s32(arena.dword(kTick)) < 0x480)
    {
        countGood();
        return halfWidthBits;
    }
    // What eax is left with: the last of the slices asked for.
    const auto sliceAt = [&](float offset) { return aiplan::roadSlice(app, slice, offset); };
    u32 left = sliceAt(floatOf(acrossBits));
    bool good = kind == left;
    if (!good)
    {
        left = sliceAt(float(fp::sub(across, halfWidth)));
        good = kind == left;
    }
    if (!good)
    {
        left = sliceAt(float(fp::add(across, halfWidth)));
        good = kind == left;
    }
    if (good)
        countGood();
    else
        arena.setDword(car + kCarConesBad, arena.dword(car + kCarConesBad) + 1);
    return left;
}

namespace
{

/* Whether a point's coordinate is inside the box's half size: its size, as the game
 * takes it (turned round unless 0 is below it, a NaN as it is), below the half. */
bool insideHalf(float value, float half)
{
    const float size = isBelow(fp::compare(0.0, Float(value))) ? value : float(-Float(value));
    return isBelow(fp::compare(Float(size), Float(half)));
}

/* A cone knocked: it takes the car's speed and some of its nose, and spins at random
 * for a while (kConeFlightTimer); the car skids if it was not. */
void coneKnocked(Arena& arena, u32 car, u32 cone, float localX)
{
    const Float noseX = floatWord(arena, car + kCarMatrix), noseY = floatWord(arena, car + kCarMatrix + 4);
    const Float noseZ = floatWord(arena, car + kCarMatrix + 8);
    const Float push = doubleAt(arena, 0x53bd58);
    u32 pushX = bitsOf(float(fp::mul(noseX, push)));
    u32 pushY = bitsOf(float(fp::mul(noseY, push)));
    u32 pushZ = bitsOf(float(fp::mul(push, noseZ)));

    if ((arena.dword(car + kCarSkidTimer) & 0x7fffffff) == 0)
    {
        arena.setDword(car + kCarSkidTimer, 0x41700000);
        arena.setDword(car + kCarSkidKind, 0x60009);
        arena.setDword(car + kCarSkidBlend, 0);
        const Float x = floatWord(arena, car + kCarPosition), y = floatWord(arena, car + kCarPosition + 4);
        const Float z = floatWord(arena, car + kCarPosition + 8);
        arena.setFloat(car + kCarSkidPlace, float(x));
        arena.setFloat(car + kCarSkidPlace + 4, float(y));
        arena.setFloat(car + kCarSkidPlace + 8, float(z));
    }

    // Hit from behind: the other way.
    if (!isBelowOrEqual(fp::compare(0.0, Float(localX))))
    {
        pushX ^= 0x80000000u;
        pushY ^= 0x80000000u;
        pushZ ^= 0x80000000u;
    }
    const u32 impulseBits[3] = { pushX, pushY, pushZ };
    float impulse[3];
    std::memcpy(impulse, impulseBits, sizeof impulse);
    vertices::vec::offset<true>(1, impulse, vertices::vec::floats(arena.app(), car + kCarVelocity),
                                vertices::vec::floats(arena.app(), cone + kConeVelocity));

    // Up, by the car's speed, as far as ten metres a second.
    const Float pace = fp::mul(floatWord(arena, car + kCarSpeed), doubleAt(arena, 0x53bd60));
    const Float capped = isBelowOrEqual(fp::compare(1.0, pace)) ? 1.0 : pace;
    const Float up = fp::mul(capped, doubleAt(arena, 0x53bd68));
    arena.setFloat(cone + kConeVelocity + 4, float(fp::add(up, floatWord(arena, cone + kConeVelocity + 4))));
    arena.setWord(cone + kConeFlightTimer, 0x80);

    // Its matrix turned at random about each of its rows in turn.
    const u32 matrix = cone + kConeMatrix;
    const auto randomAngle = [&] { return bitsOf(float(ea::randomFractionOf(arena.app()))); };
    const u32 pitch = randomAngle();
    frontend::simcameras::rotateX(arena.app(), matrix, pitch, matrix);
    const u32 yaw = randomAngle();
    frontend::simcameras::rotateY(arena.app(), matrix, yaw, matrix);
    const u32 roll = randomAngle();
    frontend::simcameras::rotateZ(arena.app(), matrix, roll, matrix);
    if (!((arena.byte(car + kCarFlags) & 1) != 0 && arena.dword(car + kCarTeam) == 3))
        arena.setDword(car + kCarConesHit, arena.dword(car + kCarConesHit) + 1);
}

}  // namespace

/* 0x493ad0: the cones within three slices of a car doing 5 m/s and up, each tested
 * against the car's box in the car's axes; those inside it knocked. */
void frontend::renderobjects::conesHit(App* app, u32 car)
{
    Arena arena(app);
    if (gameSettings(arena).raceOptionCones == 0)
        return;
    if (isBelow(fp::compare(floatWord(arena, car + kCarSpeed), doubleAt(arena, 0x53bd50))))
        return;

    float fromCar[3];
    float halfSize[3];      // the car's, copied
    std::memcpy(halfSize, vertices::vec::floats(app, car + kCarHalfSize), sizeof halfSize);

    for (s32 ahead = -3; ahead < 3; ++ahead)
        for (u32 side = 0; side < 2; ++side)
        {
            const u32 slice = sliceAhead(arena, arena.dword(car + kCarSlice), ahead);
            const u32 cone = coneAt(arena, side, slice);
            if (arena.word(cone + kConeDownTimer) != 0 || arena.word(cone + kConeFlightTimer) != 0)
                continue;

            vertices::vec::offset<false>(1, vertices::vec::floats(app, car + kCarPosition),
                                         vertices::vec::floats(app, cone + kConePosition), fromCar);
            const Float v0 = Float(fromCar[0]), v1 = Float(fromCar[1]), v2 = Float(fromCar[2]);
            const auto m = [&](u32 i) { return floatWord(arena, car + kCarMatrix + 4 * i); };
            const float localX = float(fp::add(fp::add(fp::mul(v0, m(0)), fp::mul(v1, m(3))), fp::mul(v2, m(6))));
            const float localY = float(fp::add(fp::add(fp::mul(v0, m(1)), fp::mul(v1, m(4))), fp::mul(v2, m(7))));
            const float localZ = float(fp::add(fp::add(fp::mul(v0, m(2)), fp::mul(v1, m(5))), fp::mul(v2, m(8))));
            if (!insideHalf(localX, halfSize[0]) || !insideHalf(localY, halfSize[1]) || !insideHalf(localZ, halfSize[2]))
                continue;
            coneKnocked(arena, car, cone, localX);
        }

    if ((arena.byte(car + kCarFlags) & 1) != 0 && arena.dword(car + kCarTeam) == 3)
        return;
    coneCountPass(app, car);
}

/* 0x493e50: every cone back up at its home, for a restart. */
nfs::u32 frontend::renderobjects::conesReset(App* app)
{
    Arena arena(app);
    if (gameSettings(arena).raceOptionCones == 0)
        return 0;
    u32 left = arena.dword(kTick);
    arena.setDword(kConeStepTick, left);
    for (u32 slice = 0; s32(slice) < sliceCount(arena); ++slice)
        for (u32 side = 0; side < 2; ++side)
        {
            const u32 cone = coneAt(arena, side, slice);
            arena.setWord(cone + kConeFlightTimer, 0);
            if (std::int16_t(arena.word(cone + kConeDownTimer)) > 0)
                arena.setWord(cone + kConeDownTimer, 0);
            copyDwords(arena, cone + kConePosition, cone + kConeHome, 3);
            left = coneRow(arena, side);
        }
    return left;
}

namespace
{

const ArenaString kConeStrings[] = { { 0x53bd74, "%scone" } };

}  // namespace

/* 0x493ef0: the rows and the model, as the race loads, if not yet there. */
nfs::u32 frontend::renderobjects::conesLoad(App* app)
{
    Arena arena(app);
    if (gameSettings(arena).raceOptionCones == 0)
        return 0;
    if (arena.dword(kConeRows) == 0)
    {
        for (u32 side = 0; side < 2; ++side)
        {
            arena.setDword(kConeRows + 4 * side,
                           ea::reserved(app, 0x53bd70, arena.dword(kSliceCount) * kConeBytes, 0));
            ea::clearBytes(arena.app(), coneRow(arena, side), arena.dword(kSliceCount) * kConeBytes);
        }
        conesPlace(app);
    }
    if (arena.dword(kConeModel) == 0)
    {
        const std::string name =
            crt::host::format(arena.app(), kConeStrings[0].address, arena::Words{0x7a2934});
        arena.setDword(kConeModel, load::host::modelLoaded(arena.app(), name.c_str(), 8u, 0u));
    }
    const u32 now = arena.dword(kTick);
    arena.setDword(kConeStepTick, now);
    return now;
}

/* 0x493fb0: the rows and the model given back as the race ends. */
nfs::u32 frontend::renderobjects::conesFree(App* app)
{
    Arena arena(app);
    if (gameSettings(arena).raceOptionCones == 0)
        return 0;
    // What the last free gave back, if one was made.
    u32 left = 0;
    if (arena.dword(kConeRows) != 0)
    {
        ea::purgeBlock(app, arena.dword(kConeRows));
        const u32 second = arena.dword(kConeRows + 4);
        arena.setDword(kConeRows, 0);
        left = ea::purgeBlock(app, second);
        arena.setDword(kConeRows + 4, 0);
    }
    if (arena.dword(kConeModel) != 0)
    {
        modelFree(app, arena.dword(kConeModel));
        arena.setDword(kConeModel, 0);
        return 0;
    }
    return left;
}

/* 0x494010: every cone stepped as many ticks as have passed: a flying one under gravity
 * (bouncing at its home height, with friction), then gone for 512 ticks, then back at
 * its home. */
nfs::u32 frontend::renderobjects::conesStep(App* app)
{
    Arena arena(app);
    // The cones' gravity (nfs3.exe 0x493370): (0, -0.3125, 0).
    const float gravity[3] = { 0.0f, -0.3125f, 0.0f };  // -0.3125 is exactly 0xbea00000
    for (;;)
    {
        const u32 tick = arena.dword(kConeStepTick);
        if (s32(tick) >= s32(arena.dword(kTick)))
            return tick;
        arena.setDword(kConeStepTick, tick + 1);
        for (u32 slice = 0; s32(slice) < sliceCount(arena); ++slice)
            for (u32 side = 0; side < 2; ++side)
            {
                const u32 cone = coneAt(arena, side, slice);
                const std::uint16_t flight = arena.word(cone + kConeFlightTimer);
                if (flight == 0)
                {
                    const std::uint16_t down = arena.word(cone + kConeDownTimer);
                    if (std::int16_t(down) > 0)
                    {
                        const std::uint16_t left = std::uint16_t(down - 1);
                        arena.setWord(cone + kConeDownTimer, left);
                        if (left == 0)
                            copyDwords(arena, cone + kConePosition, cone + kConeHome, 3);
                    }
                    continue;
                }
                const std::uint16_t left = std::uint16_t(flight - 1);
                arena.setWord(cone + kConeFlightTimer, left);
                if (left == 0)
                {
                    arena.setWord(cone + kConeDownTimer, 0x200);
                    continue;
                }

                const Float dt = floatWord(arena, 0x53bd7c);
                const Float stepX = fp::mul(floatWord(arena, cone + kConeVelocity), dt);
                const Float stepY = fp::mul(floatWord(arena, cone + kConeVelocity + 4), dt);
                const Float stepZ = fp::mul(dt, floatWord(arena, cone + kConeVelocity + 8));
                const Float x = fp::add(stepX, floatWord(arena, cone + kConePosition));
                const Float y = fp::add(stepY, floatWord(arena, cone + kConePosition + 4));
                const Float z = fp::add(stepZ, floatWord(arena, cone + kConePosition + 8));
                arena.setFloat(cone + kConePosition, float(x));
                arena.setFloat(cone + kConePosition + 4, float(y));
                arena.setFloat(cone + kConePosition + 8, float(z));
                vertices::vec::offset<true>(1, vertices::vec::floats(app, cone + kConeVelocity), gravity,
                                            vertices::vec::floats(app, cone + kConeVelocity));
                if (isBelow(fp::compare(floatWord(arena, cone + kConePosition + 4), floatWord(arena, cone + kConeHome + 4))))
                    arena.setFloat(cone + kConeVelocity + 4,
                                   float(-fp::mul(floatWord(arena, cone + kConeVelocity + 4), doubleAt(arena, 0x53bd80))));
                const Float friction = floatWord(arena, 0x53bd88);
                const Float slowX = fp::mul(floatWord(arena, cone + kConeVelocity), friction);
                const Float slowZ = fp::mul(friction, floatWord(arena, cone + kConeVelocity + 8));
                arena.setFloat(cone + kConeVelocity, float(slowX));
                arena.setFloat(cone + kConeVelocity + 8, float(slowZ));
                const u32 matrix = cone + kConeMatrix;
                frontend::simcameras::rotateX(app, matrix, 0x3ccccccd, matrix);
                frontend::simcameras::rotateY(app, matrix, 0xbccccccd, matrix);
                frontend::simcameras::rotateZ(app, matrix, 0x3c75c28f, matrix);
            }
    }
}

/* 0x494170: the cones 20 slices either way of the view's: stepped, then each standing
 * or flying one within 100 of the view queued as the model's part for its distance, in
 * the driver's objects at its depth.  With bit 2 of [0x7a3a58] it is drawn unlit. */
nfs::u32 frontend::renderobjects::conesDraw(App* app, u32 view, u32 centre)
{
    Arena arena(app);
    if (gameSettings(arena).raceOptionCones == 0)
        return view;  // eax as it came
    float position[3] = {};
    float inView[3] = {};
    u32 objects[2] = {};

    objectsBegin(app);
    conesStep(app);
    for (s32 ahead = -20; ahead < 20; ++ahead)
        for (u32 side = 0; side < 2; ++side)
        {
            const u32 cone = coneAt(arena, side, sliceAhead(arena, centre, ahead));
            std::memcpy(position, &app->getMemory<float>(cone + kConePosition), sizeof position);
            if (arena.word(cone + kConeDownTimer) != 0)
                continue;
            vertices::vec::transform(1, position, vertices::vec::floats(app, view + 0x44),
                                     vertices::vec::floats(app, view + 0x38), inView);

            // The far test is on the float's bits, as the game has it: a negative one passes.
            u32 depthBits;
            std::memcpy(&depthBits, inView + 2, sizeof depthBits);
            const Float depth = Float(inView[2]);
            if (isBelow(fp::compare(depth, doubleAt(arena, 0x53bd90))) || s32(depthBits) > s32(0x42c80000))
                continue;

            modelSetShading(app, 1);
            modelSetColour(app, arena.dword(cone + kConeColour));
            if ((arena.byte(0x7a3a58) & 2) != 0)
            {
                modelSetShading(app, 0);
                modelSetColour(app, 0xffffffff);
            }

            u32 detail = 2;
            if (isBelow(fp::compare(depth, doubleAt(arena, 0x53bd98))))
                detail = 0;
            else if (s32(depthBits) < s32(0x42480000))
                detail = 1;

            const u32 model = arena.dword(kConeModel);
            const float* spin = arena.word(cone + kConeFlightTimer) != 0
                                    ? vertices::vec::floats(app, cone + kConeMatrix) : nullptr;
            position[1] = float(fp::add(Float(position[1]), floatWord(arena, model + 0x2c)));
            modelTransformPart(app, model, detail, nullptr, vertices::vec::floats(app, model + 0xfc + detail * 12), spin,
                               position, vertices::vec::floats(app, view + 0x44), vertices::vec::floats(app, view + 0x38), 0);

            host::objectsCopy(app, objects);
            const float sortDepth = float(fp::sub(depth, floatWord(arena, 0x7dd000)));
            host::objectsDraw(app, view, objects, bitsOf(sortDepth));
            objectsBegin(app);
        }
    return modelSetShading(app, 1);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The lightning: 240 records of 48 bytes, a bolt a tree of them
 * ------------------------------------------------------------------------- */

constexpr u32 kBoltNodes = 0x79c570;
constexpr u32 kBoltNodeBytes = 48;
constexpr u32 kBoltNodeCount = 240;
constexpr u32 kBoltAlive = 0x79f270;         // the root of the bolt alive, or 0
constexpr u32 kBoltStepTick = 0x55e4c0;
constexpr u32 kBoltLife = 0x55e4ac;          // how long a bolt lasts
constexpr u32 kBoltStepLength = 0x55e4b0;
constexpr u32 kBoltLength = 0x55e4b4;        // segments, root to tip
constexpr u32 kBoltWidth = 0x55e4b8;
constexpr u32 kBoltBend = 0x55e4bc;

// A node.
constexpr u32 kNodeLife = 0x00;              // 0 a free one
constexpr u32 kNodeIsRoot = 0x04;
constexpr u32 kNodeWidth = 0x08;
constexpr u32 kNodeAngle = 0x0c;
constexpr u32 kNodePoint = 0x10;
constexpr u32 kNodeBelow = 0x1c;             // how many nodes under it
constexpr u32 kNodeNext = 0x20;              // the node it goes on to
constexpr u32 kNodeFork = 0x24;              // the one it forks to

}  // namespace

/* 0x494390: the bolt alive's point (three floats) to `out` and its brightness 0..255 to
 * `brightness`, by how much of its life is left; 1.  With none, 0. */
nfs::u32 frontend::renderobjects::boltGlow(App* app, float* out, u32* brightness)
{
    Arena arena(app);
    const u32 root = arena.dword(kBoltAlive);
    if (root == 0)
    {
        return 0;
    }
    std::memcpy(out, vertices::vec::floats(app, root + kNodePoint), 3 * sizeof *out);
    const std::int64_t scaled = s32(arena.dword(root + kNodeLife) * 510);
    const s32 life = s32(arena.dword(kBoltLife));
    const s32 level = s32(scaled / life);
    *brightness = level < 0xff ? u32(level) : 0xff;
    return 1;
}

/* 0x4943e0: a free node, the last in the table; 0 when all are taken. */
nfs::u32 frontend::renderobjects::boltFreeNode(App* app)
{
    const Arena arena(app);
    u32 found = 0;
    for (u32 i = 0; i < kBoltNodeCount; ++i)
    {
        const u32 node = kBoltNodes + i * kBoltNodeBytes;
        if (arena.dword(node + kNodeLife) == 0)
            found = node;
    }
    return found;
}

/* 0x494420: a node from `parent`, one segment on, put in `slot`: bent from its direction
 * by up to two parts of `bend`, narrower towards the tip, and the bolt going on from it
 * for `depth` more; at `forkAt`, unless the dice say no, a fork too, of half the depth.
 * 1 if it made one.  (`slot` is read each time as the game reads it: with a free node's
 * life 0 the tree can land on itself.) */
nfs::u32 frontend::renderobjects::boltBranch(App* app, u32 parent, u32 slot, u32 depth, u32 forkAt, u32 bendBits)
{
    Arena arena(app);
    const float bend = floatOf(bendBits);
    if (depth == 0)
        return 0;
    const u32 made = boltFreeNode(app);
    arena.setDword(slot, made);
    if (made == 0)
        return 0;
    arena.setDword(arena.dword(slot) + kNodeLife, arena.dword(parent + kNodeLife));
    arena.setDword(arena.dword(slot) + kNodeIsRoot, 0);

    const u32 turn = port::nextRandom(app) % 5;
    const Float part = fp::mul(Float(bend), doubleAt(arena, 0x53bda0));
    const Float turned = fp::mul(part, Float(s32(turn - 2)));
    arena.setFloat(arena.dword(slot) + kNodeAngle, float(fp::add(turned, floatWord(arena, parent + kNodeAngle))));

    const Float cosine = frontend::simcameras::cosineValue(app, arena.dword(arena.dword(slot) + kNodeAngle));
    const Float alongX = fp::mul(cosine, floatWord(arena, kBoltStepLength));
    arena.setFloat(arena.dword(slot) + kNodePoint, float(fp::add(alongX, floatWord(arena, parent + kNodePoint))));
    const Float sine = frontend::simcameras::sineValue(app, arena.dword(arena.dword(slot) + kNodeAngle));
    const Float alongZ = fp::mul(sine, floatWord(arena, kBoltStepLength));
    arena.setFloat(arena.dword(slot) + kNodePoint + 8, float(fp::add(alongZ, floatWord(arena, parent + kNodePoint + 8))));
    frontend::rendersky::pointHeight(app, arena.dword(slot) + kNodePoint);

    const Float gone = fp::div(Float(s32(depth)), Float(s32(arena.dword(kBoltLength))));
    const Float width = fp::mul(fp::sub(1.0, gone), floatWord(arena, kBoltWidth));
    arena.setFloat(arena.dword(slot) + kNodeWidth, float(width));
    arena.setDword(arena.dword(slot) + kNodeBelow, 0);

    const bool forks = depth == forkAt && port::nextRandom(app) % forkAt != 0;
    // What the last of the branches below gave back, which the game's code adds from eax.
    u32 node, last;
    if (forks)
    {
        FloatMath math(arena);
        const u32 first = arena.dword(slot);
        const Float at = Float(s32(forkAt));
        const u32 nextFork = u32(math.truncated(fp::mul(at, doubleAt(arena, 0x53bda8))));
        const u32 below =
            boltBranch(app, first, first + kNodeNext, forkAt - 1, nextFork, arena.dword(kBoltBend));
        const Float wider = fp::mul(floatWord(arena, kBoltBend), floatWord(arena, 0x53bdb0));
        const Float forkAtFork = fp::mul(at, doubleAt(arena, 0x53bdb8));
        arena.setDword(first + kNodeBelow, arena.dword(first + kNodeBelow) + below);
        const u32 forkFork = u32(math.truncated(forkAtFork));
        node = arena.dword(slot);
        last = boltBranch(app, node, node + kNodeFork, u32(s32(depth) >> 1), forkFork,
                                                    bitsOf(float(wider)));
    }
    else
    {
        node = arena.dword(slot);
        last = boltBranch(app, node, node + kNodeNext, depth - 1, forkAt, arena.dword(kBoltBend));
    }
    arena.setDword(node + kNodeBelow, arena.dword(node + kNodeBelow) + last);
    return 1;
}

/* 0x4945a0: a bolt struck at a point (three floats, then its angle, on the stack): its
 * root and its tree; it is now the bolt alive.  What is left in eax is what the tree said. */
nfs::u32 frontend::renderobjects::boltStrike(App* app, u32 x, u32 y, u32 z, u32 angle)
{
    Arena arena(app);
    const u32 root = boltFreeNode(app);
    if (root == 0)
        return 0;
    FloatMath math(arena);
    const Float forkAt = fp::mul(Float(s32(arena.dword(kBoltLength))), doubleAt(arena, 0x53bdc0));
    arena.setDword(root + kNodeLife, arena.dword(kBoltLife));
    arena.setDword(root + kNodeIsRoot, 1);
    arena.setDword(root + kNodePoint, x);
    arena.setDword(root + kNodePoint + 4, y);
    arena.setDword(root + kNodePoint + 8, z);
    arena.setDword(root + kNodeAngle, angle);
    const u32 fork = u32(math.truncated(forkAt));
    arena.setDword(root + kNodeWidth, 0);
    arena.setDword(root + kNodeBelow, 0);
    const u32 made =
        boltBranch(app, root, root + kNodeNext, arena.dword(kBoltLength), fork, arena.dword(kBoltBend));
    arena.setDword(kBoltAlive, root);
    arena.setDword(root + kNodeBelow, arena.dword(root + kNodeBelow) + made);
    return made;
}

/* 0x494630: every live node stepped as many ticks as have passed: nearer its end, and
 * moved a step of its width one way or the other in x and z.  The bolt alive is gone when
 * its root's life is. */
nfs::u32 frontend::renderobjects::boltsStep(App* app)
{
    Arena arena(app);
    for (;;)
    {
        const u32 tick = arena.dword(kBoltStepTick);
        if (s32(tick) >= s32(arena.dword(kTick)))
            return tick;
        arena.setDword(kBoltStepTick, tick + 1);
        for (u32 i = 0; i < kBoltNodeCount; ++i)
        {
            const u32 node = kBoltNodes + i * kBoltNodeBytes;
            if (arena.dword(node + kNodeLife) == 0)
                continue;
            const s32 wayX = s32(port::nextRandom(app) % 3) - 1;
            const s32 wayZ = s32(port::nextRandom(app) % 3) - 1;
            const Float stepX = fp::mul(Float(wayX), floatWord(arena, node + kNodeWidth));
            const u32 life = arena.dword(node + kNodeLife) - 1;
            arena.setDword(node + kNodeLife, life);
            const Float x = fp::add(stepX, floatWord(arena, node + kNodePoint));
            const Float stepZ = fp::mul(Float(wayZ), floatWord(arena, node + kNodeWidth));
            arena.setFloat(node + kNodePoint, float(x));
            arena.setFloat(node + kNodePoint + 8, float(fp::add(stepZ, floatWord(arena, node + kNodePoint + 8))));
            if (node == arena.dword(kBoltAlive) && life == 0)
                arena.setDword(kBoltAlive, 0);
        }
    }
}

namespace
{

/* ---------------------------------------------------------------------------
 * The picture on the way back to the menus: 0x495600
 * ------------------------------------------------------------------------- */

const ArenaString kBackImageStrings[] = { { 0x53be48, "%s.qfs" }, { 0x53be20, "back" } };

}  // namespace

void frontend::renderobjects::backImage(App* app)
{
    Arena arena(app);
    port::draw2d::resetScreens(app);
    std::string path;
    for (u32 at = 0x7a3134; arena.byte(at) != 0; ++at)
        path += char(arena.byte(at));
    // 0x4529a0 (port::menus::pathBackslashed) on the host string: a backslash after it unless it
    // ends with one.
    if (path.empty() || path.back() != '\\')
        path += '\\';
    const u32 number = frontend::raceloading::screenSizeNumber(app);
    path += crt::host::format(arena.app(), kBackImageStrings[0].address, arena::Words{number});
    const u32 file = draw::host::loadQfsFlags(app, path.c_str(), 0x10u);
    if (file == 0)
        return;
    const u32 shape = frontend::ealibrary::shapeFileFind(app, file, kBackImageStrings[1].address);
    arena.setDword(0x8b7638, u32(port::shapes::artTexturesOf(app, shape, 0)));
    graphics::windowTakenAndCleared(app);
    port::shapes::drawShapeOf(app, std::int32_t(arena.dword(0x8b7638)), 0, 0);
    graphics::flipAndWait(app);
    graphics::windowTakenAndCleared(app);
    port::shapes::drawShapeOf(app, std::int32_t(arena.dword(0x8b7638)), 0, 0);
    ea::purgeBlock(app, file);
    port::draw2d::resetScreens(app);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The small ones
 * ------------------------------------------------------------------------- */

}  // namespace

/* 0x491120: a light's colour from the table at 0x55e3dc (12 bytes: colour; a word, 0 for
 * no blink; the bit of the tick it blinks by; the tick's phase); 0 while it is out, and
 * always in the third setting of [0x6fbc30]. */
nfs::u32 frontend::renderobjects::blinkColour(App* app, u32 light)
{
    const Arena arena(app);
    if (gameSettings(arena).effectsLevel == 2)
        return 0;
    const u32 record = 0x55e3dc + light * 12;
    if (arena.word(record + 4) != 0)
    {
        const u32 tick = arena.dword(kTick) + arena.byte(record + 7);
        if (((s32(tick) >> (arena.byte(record + 6) & 31)) & 1) != 0)
            return 0;
    }
    return arena.dword(record);
}

/* 0x4964d0: the float at `value` cut to its fraction, above 1 and below 0; the NaN of
 * those bits (either sign) becomes 0.  Between them it stays. */
void frontend::renderobjects::wrapFraction(App* app, float* value)
{
    u32 bits;
    std::memcpy(&bits, value, sizeof bits);
    if ((bits | 0x80000000u) == 0xffc00000u)
    {
        *value = 0.0f;
        return;
    }
    // floor and ceil (the C library's) of the double the code pushes, laid where it pushes it.
    if (s32(bits) > 0x3f800000)
    {
        const double down = crt::floored(app, *value);
        *value = float(fp::sub(Float(*value), down));
        return;
    }
    if (isBelowOrEqual(fp::compare(0.0, Float(floatOf(bits)))))
        return;
    const float size = float(-Float(floatOf(bits)));
    const double up = crt::ceiled(app, size);
    *value = float(fp::add(up, Float(*value)));
}

/* 0x496550: a rough distance between two points of 16.16 numbers. */
nfs::u32 frontend::renderobjects::approximateDistance(App*, const u32* a, const u32* b)
{
    const auto size = [](u32 value) { return s32(value) > 0 ? value : 0 - value; };
    const u32 x = size(a[0] - b[0]);
    const u32 y = size(a[1] - b[1]);
    u32 z = size(a[2] - b[2]);
    u32 flat = s32(x) > s32(y) ? u32(s32(y) >> 2) + x : u32(s32(x) >> 2) + y;
    if (s32(flat) > s32(z))
        z = u32(s32(z) >> 2);
    else
        flat = u32(s32(flat) >> 2);
    return flat + z;
}

/* 0x496bf0: x and y turned by a fraction of a whole turn, to two floats. */
nfs::u32 frontend::renderobjects::rotatePlane(App* app, u32 xBits, u32 yBits, u32 turn, u32 outX, u32 outY)
{
    host::rotatePlane(app, floatOf(xBits), floatOf(yBits), floatOf(turn), &app->getMemory<float>(outX),
                      &app->getMemory<float>(outY));
    return outY;
}

/* rotatePlane on host floats: the turned x and y to *outX and *outY. */
void frontend::renderobjects::host::rotatePlane(App* app, float xValue, float yValue, float turn, float* outX,
                                        float* outY)
{
    Arena arena(app);
    const Float x = Float(xValue), y = Float(yValue);
    const Float angle = fp::mul(Float(turn), doubleAt(arena, 0x53bf1c));
    const Float sine = fp::sin(angle);
    const Float cosine = fp::cos(angle);
    const Float turnedX = fp::sub(fp::mul(x, cosine), fp::mul(y, sine));
    const Float turnedY = fp::add(fp::mul(sine, x), fp::mul(cosine, y));
    *outX = float(turnedX);
    *outY = float(turnedY);
}

/* 0x496f20: whether two points are nearer on the ground (x and z) than a limit, by the
 * longer side and a quarter of the shorter. */
nfs::u32 frontend::renderobjects::host::withinFlatDistance(App* app, const float* a, const float* b, u32 limitBits)
{
    const Float limit = Float(floatOf(limitBits));
    const auto size = [](float value) {
        return isBelowOrEqual(fp::compare(0.0, Float(value))) ? value : float(-Float(value));
    };
    const float dx = size(float(fp::sub(Float(a[0]), Float(b[0]))));
    const float dz = size(float(fp::sub(Float(a[2]), Float(b[2]))));
    const Float quarter = Float(app->getMemory<float>(0x53bf24));
    const Float rough = isBelowOrEqual(fp::compare(Float(dx), Float(dz)))
        ? fp::add(fp::mul(Float(dx), quarter), Float(dz))
        : fp::add(fp::mul(Float(dz), quarter), Float(dx));
    return isBelow(fp::compare(Float(float(rough)), limit)) ? 1 : 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The driver's objects
 * ------------------------------------------------------------------------- */

constexpr u32 kObjectsFirst = 0x7a3d08;
constexpr u32 kObjectsChain = 0x7a3d0c;
constexpr u32 kObjectNodeWords = 0x21;
constexpr u32 kObjectNodeBytes = 0x84;
constexpr u32 kObjectVertexWords = 8;
constexpr u32 kObjectVertexBytes = 0x20;

}  // namespace

/* 0x49c420: the objects at `pair` (two dwords where the caller holds them) drawn at a depth, the
 * mirror's way when [0x7a3a60] says; then the new pair of ends back into `pair`. */
void frontend::renderobjects::host::objectsDraw(App* app, u32 view, u32* pair, u32 depth)
{
    Arena arena(app);
    if (arena.dword(0x7a3a60) == 0)
    {
        frontend::rendereffects::depthBucketAppend(app, view, pair[0], pair[1], depth);
    }
    else
    {
        collide::listDrawnMirrored(arena.app(), view, pair[0]);
    }
    frontend::rendercars::host::emptyList(pair);
}

/* 0x49c4a0: the driver's chain of objects copied to fresh memory, with their vertices;
 * the copy's two ends to `out`. */
void frontend::renderobjects::host::objectsCopy(App* app, u32* out)
{
    Arena arena(app);
    u32 first = 0, last = 0;
    const u32 start = arena.dword(kObjectsFirst);
    if (start != 0)
        arena.setDword(start, 0);
    for (u32 from = arena.dword(kObjectsChain); from != 0; from = arena.dword(from))
    {
        u32 copy;
        frontend::rendercars::host::arenaTake(app, &copy, 0x104);
        copyDwords(arena, copy, from, kObjectNodeWords);
        if (first != 0)
            arena.setDword(last, copy);
        else
            first = copy;
        last = copy;
        const u32 vertices = copy + kObjectNodeBytes;
        arena.setDword(copy + 8, vertices);
        arena.setDword(copy + 0xc, vertices + kObjectVertexBytes);
        arena.setDword(copy + 0x10, vertices + 2 * kObjectVertexBytes);
        copyDwords(arena, vertices, arena.dword(from + 8), kObjectVertexWords);
        copyDwords(arena, vertices + kObjectVertexBytes, arena.dword(from + 0xc), kObjectVertexWords);
        copyDwords(arena, vertices + 2 * kObjectVertexBytes, arena.dword(from + 0x10), kObjectVertexWords);
    }
    out[0] = first;
    out[1] = last;
}

namespace
{

/* ---------------------------------------------------------------------------
 * A model drawn
 * ------------------------------------------------------------------------- */

constexpr u32 kModelShading = 0x55e69c;      // 1: its vertices lit by their normals
constexpr u32 kModelLight = 0x55e6a0;
constexpr u32 kModelRed = 0x55e6ac;
constexpr u32 kModelGreen = 0x55e6b0;
constexpr u32 kModelBlue = 0x55e6b4;
constexpr u32 kModelDarkRed = 0x55e6b8;
constexpr u32 kModelDarkGreen = 0x55e6bc;
constexpr u32 kModelDarkBlue = 0x55e6c0;
constexpr u32 kModelBrightRed = 0x55e6c4;
constexpr u32 kModelBrightGreen = 0x55e6c8;
constexpr u32 kModelBrightBlue = 0x55e6cc;
constexpr u32 kModelRangeRed = 0x55e6d0;
constexpr u32 kModelRangeGreen = 0x55e6d4;
constexpr u32 kModelRangeBlue = 0x55e6d8;
constexpr u32 kModelGlare = 0x55e6dc;        // what the environment is laid on in: two colours (glareColoursSet)
constexpr u32 kModelAlphaHigh = 0x55e6e4;
constexpr u32 kModelAlphaLow = 0x55e6e8;
constexpr u32 kEnvironmentMatrix = 0x55e6ec;

// A model's record.
constexpr u32 kModelPositions = 0x10;        // offsets from kModelData
constexpr u32 kModelNormals = 0x14;
constexpr u32 kModelVertices = 0x1c;
constexpr u32 kModelCoords = 0x24;
constexpr u32 kModelParts = 0xf8;
constexpr u32 kModelPartPlaces = 0xfc;       // 12 bytes a part
constexpr u32 kModelPartFirst = 0x3fc;       // a part's first vertex
constexpr u32 kModelPartCount = 0x4fc;       // and how many
constexpr u32 kModelData = 0x1f04;

}  // namespace

/* 0x49de20: a part's vertices transformed and projected, and its polygons culled: the
 * nearest depth, which its thunk leaves on the x87 (0 for none).  The three steps' matrices and
 * places are where the caller holds them, nullptr for a step that is absent. */
frontend::renderobjects::Nearest frontend::renderobjects::modelTransformPart(App* app, u32 model, u32 part,
                                                             const float* givenMatrix0, const float* givenPlace0,
                                                             const float* givenMatrix1, const float* givenPlace1,
                                                             const float* givenMatrix2, const float* givenPlace2,
                                                             u32 environment)
{
    Arena arena(app);
    // The product of the three matrices and the place the third step puts the first two at: the vertices'
    // library takes them at an address in the arena.
    const arena::Locals product(app, 0x24 + 0xc);
    const u32 allThree = product.address();
    const u32 placed = allThree + 0x24;
    float firstTwo[9] = {};
    float forEnvironment[9] = {};
    float once[3] = {};
    float identity[9];
    float zero[3];

    const u32 redGreen = (arena.dword(kModelGreen) << 8) | (arena.dword(kModelRed) << 16) | 0xff000000u;
    const u32 colour = arena.dword(kModelBlue) | redGreen;
    std::memcpy(identity, &app->getMemory<float>(0x564498), sizeof identity);
    std::memcpy(zero, &app->getMemory<float>(0x56448c), sizeof zero);

    // Left as the game leaves them on the ways out without a part.
    if (model == 0)
    {
        return { 0.0 };
    }
    if (s32(part) >= s32(arena.dword(model + kModelParts)))
    {
        return { 0.0 };
    }

    const u32 count = arena.dword(model + part * 4 + kModelPartCount);
    const u32 first = arena.dword(model + part * 4 + kModelPartFirst);
    const u32 data = model + kModelData;
    const u32 positions = arena.dword(model + kModelPositions) + data + first * 12;
    const u32 normals = arena.dword(model + kModelNormals) + data + first * 12;
    const u32 vertices = arena.dword(model + kModelVertices) + data + first * 32;
    const u32 coords = arena.dword(model + kModelCoords) + data + first * 12;

    const auto matrixOr = [&](const float* matrix) { return matrix != nullptr ? matrix : identity; };
    const auto placeOr = [&](const float* place) { return place != nullptr ? place : zero; };
    const float* matrix0 = matrixOr(givenMatrix0);
    const float* matrix1 = matrixOr(givenMatrix1);
    const float* matrix2 = matrixOr(givenMatrix2);
    const float* place0 = placeOr(givenPlace0);
    const float* place1 = placeOr(givenPlace1);
    const float* place2 = placeOr(givenPlace2);

    vertices::vec::transform(1, place0, matrix1, place1, once);
    vertices::vec::transform(1, once, matrix2, place2, vertices::vec::floats(app, placed));
    vertices::vec::multiply(matrix0, matrix1, firstTwo);
    vertices::vec::multiply(firstTwo, matrix2, vertices::vec::floats(app, allThree));

    const float nearest = vertices::colouredNearestZ(app, s32(count), positions, vertices,
                                                                            allThree, placed, colour);

    // port: a glare the alpha test would cut whole, a dull car's, is not worked out.
    if (port::driver::underAlphaTest(arena.dword(kModelGlare))
        && port::driver::underAlphaTest(arena.dword(kModelGlare + 4)))
        environment = 0;
    const u32 shading = arena.dword(kModelShading);
    vertices::PartFaces faces;
    const bool lit = shading == 1 || environment != 0;
    const bool listed = vertices::partListed(app, faces, model, part, vertices, count, environment, lit);
    if (lit && !listed)
        faces.find(app, model, part, vertices, count);
    if (shading == 1)
        vertices::shadeNormalsOf(app, faces, model, count, normals, coords, vertices, firstTwo);
    if (environment != 0)
    {
        vertices::vec::multiply(firstTwo, vertices::vec::floats(app, kEnvironmentMatrix), forEnvironment);
        vertices::envMapCoordsOf(app, faces, count, normals, coords, vertices, forEnvironment);
    }
    if (!listed)
        vertices::cullPolygonsOf(app, faces, model, part, environment);
    return { double(nearest) };
}

/* 0x49d5c0: all a model's parts, each at its place in the model: the nearest depth among
 * them, which its thunk leaves on the x87.  Its registers and stack go straight on to 0x49de20's
 * stack. */
frontend::renderobjects::Nearest frontend::renderobjects::modelTransformAll(App* app, u32 model, const float* matrix1,
                                                            const float* place1, const float* matrix2, const float* place2,
                                                            u32 environment)
{
    Arena arena(app);
    u32 nearest = 0x477fff00;
    for (u32 part = 0; s32(part) < s32(arena.dword(model + kModelParts)); ++part)
    {
        const float* partPlace = vertices::vec::floats(app, model + kModelPartPlaces + part * 12);
        const Float depth = modelTransformPart(app, model, part, nullptr, partPlace, matrix1,
                                                                        place1, matrix2, place2, environment)
                                .depth;
        if (isBelow(fp::compare(depth, Float(floatOf(nearest)))))
            nearest = bitsOf(float(depth));
    }
    return { double(floatOf(nearest)) };
}

/* 0x49d780: the matrix an environment map turns by, from where the camera looks.  0 (the code
 * leaves the place of the yaw's matrix in its frame, which nothing reads). */
nfs::u32 frontend::renderobjects::modelSetEnvironment(App* app, const float* direction)
{
    Arena arena(app);
    u32 directionBits[3];
    std::memcpy(directionBits, direction, sizeof directionBits);

    const Float heading = frontend::simcameras::angleOfFloatsValue(app, directionBits[0], directionBits[2]);
    const Float z = Float(direction[2]);
    const Float x = Float(direction[0]);
    const Float squares = fp::add(fp::mul(z, z), fp::mul(x, x));
    const float yaw = float(fp::add(heading, floatWord(arena, 0x53c68c)));
    const float flat = float(frontend::simviews::squareRootOf(app, bitsOf(float(squares))));
    const Float tilt = frontend::simcameras::angleOfFloatsValue(app, bitsOf(flat), directionBits[1]);
    const float pitch = float(fp::add(tilt, doubleAt(arena, 0x53c690)));
    float yawMatrix[9], pitchMatrix[9];
    ea::host::rotateAboutY(app, yawMatrix, &yaw);
    ea::host::rotateAboutX(app, pitchMatrix, &pitch);
    vertices::vec::multiply(yawMatrix, pitchMatrix, vertices::vec::floats(app, kEnvironmentMatrix));
    return 0;
}

/* 0x49d8f0: the colour a model is lit from (0xrrggbb): from a third of it (half, for
 * blue) to twice it. */
nfs::u32 frontend::renderobjects::modelSetColour(App* app, u32 colour)
{
    Arena arena(app);
    const u32 red = u32(s32(colour) >> 16) & 0xff;
    const u32 green = u32(s32(colour) >> 8) & 0xff;
    const u32 blue = colour & 0xff;
    const auto twice = [](u32 channel) { return channel + channel > 0xff ? u32(0xff) : channel + channel; };
    arena.setDword(kModelDarkRed, red / 3);
    arena.setDword(kModelDarkGreen, green / 3);
    arena.setDword(kModelDarkBlue, blue >> 1);
    arena.setDword(kModelBrightRed, twice(red));
    arena.setDword(kModelBrightGreen, twice(green));
    arena.setDword(kModelBrightBlue, twice(blue));
    arena.setDword(kModelRangeRed, twice(red) - red / 3);
    arena.setDword(kModelRangeGreen, twice(green) - green / 3);
    const u32 rangeBlue = twice(blue) - (blue >> 1);
    arena.setDword(kModelRangeBlue, rangeBlue);
    arena.setDword(kModelBlue, blue);
    arena.setDword(kModelGreen, green);
    arena.setDword(kModelRed, red);
    return rangeBlue;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The sky's sprites
 * ------------------------------------------------------------------------- */

constexpr u32 kRandomIndex = 0x57126b;       // a byte
constexpr u32 kRandomTable = 0x552938;       // 256 bytes
constexpr u32 kSpriteCycle = 0x55e984;
constexpr u32 kSpriteKinds = 0x7a1b90;
constexpr u32 kSpriteX = 0x55e95c;
constexpr u32 kSpriteY = 0x7a1ac0;
constexpr u32 kSpriteSpeedX = 0x7a1ae8;
constexpr u32 kSpriteSpeedY = 0x7a1b10;
constexpr u32 kSpriteKind = 0x7a1b38;
constexpr u32 kSpriteScale = 0x7a1b60;
constexpr u32 kBigSprite = 9;

/* The next of the game's table of random bytes. */
std::uint8_t nextRandomByte(Arena& arena)
{
    const std::uint8_t index = arena.byte(kRandomIndex);
    const std::uint8_t value = arena.byte(kRandomTable + index);
    arena.setByte(kRandomIndex, std::uint8_t(index + 1));
    return value;
}

}  // namespace

/* 0x4a4060: a whole number from one to the other, either way round. */
nfs::u32 frontend::renderobjects::skyRandomBetween(App* app, u32 a, u32 b)
{
    Arena arena(app);
    const u32 low = s32(b) < s32(a) ? b : a;
    const u32 high = s32(b) < s32(a) ? a : b;
    const s32 range = s32(high - low + 1);
    const s32 value = nextRandomByte(arena);
    const u32 remainder = u32(value % range);
    return low + remainder;
}

/* 0x4a40c0: a sky sprite put back in at an edge of the screen: from one of the four
 * sides at random, moving across; the big one, the ninth, always in one place, its kinds
 * taken in turn.  Each comes back a fifth smaller, as if further away. */
nfs::u32 frontend::renderobjects::skySpritePlace(App* app, u32 sprite)
{
    Arena arena(app);
    const u32 at = sprite * 4;
    const auto oneWayOrOther = [&] { return (nextRandomByte(arena) & 1) != 0 ? u32(1) : u32(0xffffffff); };
    const auto between = [&](u32 a, u32 b) { return skyRandomBetween(app, a, b); };
    arena.setDword(kSpriteKinds, 6);
    u32 left = 0;
    if (sprite == kBigSprite)
    {
        const u32 cycle = arena.dword(kSpriteCycle);
        arena.setDword(kSpriteKind + at, cycle);
        arena.setDword(kSpriteScale + at, 0x3fcccccd);
        arena.setDword(kSpriteY + at, 0x3c);
        arena.setDword(kSpriteCycle, u32(s32(cycle + 1) % 6));
        arena.setDword(kSpriteX + at, 0x19a);
        arena.setDword(kSpriteSpeedX + at, 0);
        arena.setDword(kSpriteSpeedY + at, 3);
    }
    else
    {
        // The table of targets at 0x4a40a4 holds these four, in this order.
        switch (nextRandomByte(arena) % 4)
        {
        case 0:
            arena.setDword(kSpriteX + at, 0x96);
            arena.setDword(kSpriteY + at, between(0, 0x1c2));
            arena.setDword(kSpriteSpeedX + at, between(1, 4));
            arena.setDword(kSpriteSpeedY + at, oneWayOrOther());
            arena.setDword(kSpriteScale + at, 0x3f4ccccd);
            break;
        case 1:
            arena.setDword(kSpriteX + at, 0x280);
            arena.setDword(kSpriteY + at, between(0, 0x1c2));
            arena.setDword(kSpriteSpeedX + at, 0 - between(1, 4));
            arena.setDword(kSpriteSpeedY + at, oneWayOrOther());
            arena.setDword(kSpriteScale + at, 0x3f800000);
            break;
        case 2:
            arena.setDword(kSpriteX + at, between(0x96, 0x280));
            arena.setDword(kSpriteY + at, 0x1c2);
            arena.setDword(kSpriteSpeedX + at, oneWayOrOther());
            arena.setDword(kSpriteSpeedY + at, 0 - between(1, 4));
            arena.setDword(kSpriteScale + at, 0x3f4ccccd);
            break;
        default:
            arena.setDword(kSpriteX + at, between(0x96, 0));
            arena.setDword(kSpriteY + at, 0);
            arena.setDword(kSpriteSpeedX + at, oneWayOrOther());
            arena.setDword(kSpriteSpeedY + at, between(1, 4));
            arena.setDword(kSpriteScale + at, 0x3f800000);
            break;
        }
        const s32 value = nextRandomByte(arena);
        const s32 kinds = s32(arena.dword(kSpriteKinds));
        arena.setDword(kSpriteKind + at, u32(value % kinds));
        left = u32(value / kinds);
    }
    arena.setFloat(kSpriteScale + at, float(fp::mul(floatWord(arena, kSpriteScale + at), doubleAt(arena, 0x53cf04))));
    return left;
}

/* 0x494360: the bolts' table cleared, none alive, their clock at 0. */
nfs::u32 frontend::renderobjects::boltsClear(App* app)
{
    Arena arena(app);
    const u32 result = ea::clearBytes(arena.app(), kBoltNodes, kBoltNodeCount * kBoltNodeBytes);
    arena.setDword(kBoltStepTick, 0);
    arena.setDword(kBoltAlive, 0);
    return result;
}

/* 0x49c410: the driver's objects started afresh. */
nfs::u32 frontend::renderobjects::objectsBegin(App* app)
{
    return frontend::rendercars::openListStart(app);
}

/* 0x49c470: the driver's objects' two ends taken, to `out`. */
void frontend::renderobjects::host::objectsEnd(App* app, u32* out)
{
    frontend::rendercars::host::openListClose(app, out);
}

/* 0x49d5a0: a model's data and the model given back. */
nfs::u32 frontend::renderobjects::modelFree(App* app, u32 model)
{
    Arena arena(app);
    vertices::modelForgotten(model);
    const u32 data = arena.dword(model);
    if (data != 0)
    {
        ea::purgeBlock(app, data);
    }
    return ea::purgeBlock(app, model);
}

/* 0x49d720: the alphas a model's vertices are drawn with, the high one and the low. */
nfs::u32 frontend::renderobjects::modelSetAlphas(App* app, u32 high, u32 low)
{
    Arena arena(app);
    arena.setDword(kModelAlphaHigh, (high & 0xff) << 24);
    const u32 alpha = ((low & 0xff) << 24) | 0xffffff;
    arena.setDword(kModelAlphaLow, alpha);
    return alpha;
}

/* 0x49d750: whether a model's vertices are lit by their normals. */
nfs::u32 frontend::renderobjects::modelSetShading(App* app, u32 shading)
{
    Arena arena(app);
    arena.setDword(kModelShading, shading);
    return shading;
}

/* 0x49d760: the direction a model is lit from, three floats at `light`. */
nfs::u32 frontend::renderobjects::modelSetLight(App* app, u32 light)
{
    Arena arena(app);
    copyDwords(arena, kModelLight, light, 3);
    return light;
}

/* 0x49d760 on a direction (three floats) the caller holds. */
void frontend::renderobjects::host::modelSetLight(App* app, const float* light)
{
    std::memcpy(&app->getMemory<float>(kModelLight), light, 3 * sizeof(float));
}

}
