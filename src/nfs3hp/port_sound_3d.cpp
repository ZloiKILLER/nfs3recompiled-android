#include "game_settings.h"
#include "native_frontend_simcameras.h"
#include "port_snd_3d.h"
#include "port_sound_effects.h"

/* The race's sound in space, rewritten (port.h says how): where a sound's
 * source is from the listener -- its distance (the code's cheap one, the
 * largest of three plus a quarter of the others) and its angle -- how far the
 * listener moved since the last frame, and how far along the track a place is.
 * The arithmetic is the x87's as the game's code has it (port_snd_3d.h): the
 * float type of the race's precision, or double.
 *
 * The game's state: 0x570a60 each listener's last place (3 floats, 12 bytes
 * apart), 0x570dc0 its move since, scaled; 0x6fd4c4 the mirror (the angle's
 * side turned). */
namespace nfs3hp
{
namespace port
{
namespace world
{

namespace
{

constexpr Var<float> kMoveScale{0x536910};
constexpr Var<double> kDistanceScale{0x536918}, kAngleScale{0x536920}, kCarAngleScale{0x536928};
constexpr Var<double> kAheadScale{0x536960}, kCellUnit{0x536968};
constexpr Var<double> kAcrossScale{0x536970}, kAcrossUnit{0x536978};
constexpr u32 kLastPlaces = 0x570a60, kMoved = 0x570dc0;

int32_t sum(int32_t a, int32_t b) { return int32_t(uint32_t(a) + uint32_t(b)); }

template <class Real>
void moveListenerIn(App* app, int32_t listener, u32 place)
{
    // The code's index: listener * 3, scaled by the floats' size.
    const u32 last = kLastPlaces + u32(listener) * 12;
    const Real scale = Real(kMoveScale(app));
    const Real dx = (Real(floatAt(app, place)) - Real(floatAt(app, last))) * scale;
    const Real dy = (Real(floatAt(app, place + 4)) - Real(floatAt(app, last + 4))) * scale;
    const Real dz = scale * (Real(floatAt(app, place + 8)) - Real(floatAt(app, last + 8)));
    // The place kept (as words, the code's moves) around the move's stores.
    arena::put(app, last, arena::at(app, place));
    arena::put(app, last + 4, arena::at(app, place + 4));
    app->getMemory<float>(kMoved) = float(dx);
    app->getMemory<float>(kMoved + 4) = float(dy);
    app->getMemory<float>(kMoved + 8) = float(dz);
    arena::put(app, last + 8, arena::at(app, place + 8));
}

template <class Real>
int32_t distanceIn(App* app, const Vec3& from, const Vec3& to)
{
    const double scale = kDistanceScale(app);
    int32_t x = scaledInteger<Real>(Real(to.x) - Real(from.x), scale);
    int32_t y = scaledInteger<Real>(Real(to.y) - Real(from.y), scale);
    int32_t z = scaledInteger<Real>(Real(to.z) - Real(from.z), scale);
    if (x <= 0)
        x = negated(x);
    y = y > 0 ? y : negated(y);
    if (z <= 0)
        z = negated(z);
    // The largest of the three plus a quarter of each of the others, twice
    // over: the larger of x and z, then of that sum and y.
    if (x > z)
        z >>= 2;
    else
        x >>= 2;
    z = sum(z, x);
    if (y > z)
        z >>= 2;
    else
        y >>= 2;
    return sum(y, z);
}

/* The game's dot product of the three floats at `a` and `b` (0x4e01f0,
 * vertices'): the x87's value as the dot leaves it (a float's in the race). */
double dotOf(const float* a, const float* b) { return vertices::vec::dot(a, b); }

/* The dot product's result, on the x87's stack as the game's code has it,
 * scaled to a whole number: fmul; fistp. */
template <class Real>
int32_t scaledTop(double top, double scale)
{
    return nearestInteger(double(times<Real>(top, scale)));
}

/* An angle from the listener's axes: the vector `vector` projected on the
 * axes at +0xc and +0x24 (scaled by `scale`), the first turned in the mirror,
 * each shifted down by 8 and SNDangle'd, as a 16-bit turn. */
template <class Real>
int32_t angleFromAxes(App* app, u32 listener, const float* vector, double scale)
{
    int32_t first = scaledTop<Real>(dotOf(vector, vertices::vec::floats(app, listener + 0xc)), scale);
    const int32_t second = scaledTop<Real>(dotOf(vector, vertices::vec::floats(app, listener + 0x24)), scale);
    if (gameSettings(app).mirrored != 0)
        first = negated(first);
    const u32 angle = vectorAngle(app, first >> 8, second >> 8);
    return int32_t((angle << 6) & 0xffff);
}

template <class Real>
int32_t angleToPlaceIn(App* app, u32 listener, const Vec3& place)
{
    const Vec3 from = vectorAt(app, listener);
    // The difference, kept as floats.
    const float difference[3] = {float(Real(place.x) - Real(from.x)), float(Real(place.y) - Real(from.y)),
                                 float(Real(place.z) - Real(from.z))};
    return angleFromAxes<Real>(app, listener, difference, kAngleScale(app));
}

template <class Real>
int32_t aheadIn(App* app, const Vec3& place, u32 record)
{
    const Vec3 listener = vectorAt(app, kListener);
    const double scale = kAheadScale(app);
    const int32_t cell[3] = {scaledInteger<Real>(Real(place.x) - Real(listener.x), scale) >> 8,
                             scaledInteger<Real>(Real(place.y) - Real(listener.y), scale) >> 8,
                             scaledInteger<Real>(Real(place.z) - Real(listener.z), scale) >> 8};
    // The listener's direction as the code read it, before the cell's lookup.
    const u32 direction = kListenerDirection(app);
    {
        // The cell normalised where it lies (0x4970c0, simcameras's fixedNormalise, which takes the vector by
        // its address and reads only that): in the arena while it runs.
        const arena::Locals locals(app, 0xc);
        const u32 cellAt = locals.address();
        for (int k = 0; k < 3; ++k)
            store<int32_t>(app, cellAt + 4 * k, cell[k]);
        frontend::simcameras::fixedNormalise(app, cellAt);
    }
    // The cell as a place again, in the track's units, kept as floats.
    const double unit = kCellUnit(app);
    float cellPlace[3];
    const auto storeCellPlace = [&] {
        for (int k = 0; k < 3; ++k)
            cellPlace[k] = float(times<Real>(double(cell[k]), unit));
    };
    int32_t ahead = 0;
    if (record != 0)
    {
        storeCellPlace();
        // The track's direction copied (three words), then dotted.
        float along[3];
        std::memcpy(along, &app->getMemory<uint8_t>(record), sizeof along);
        ahead = scaledTop<Real>(dotOf(cellPlace, along), scale);
    }
    if (direction != 0)
    {
        storeCellPlace();
        ahead = sum(ahead, negated(scaledTop<Real>(dotOf(cellPlace, vertices::vec::floats(app, direction)), scale)));
    }
    return fixedQuotient(0xdc0000, sum(ahead, 0xdc0000));
}

/* The clamp the code gives an across: a 16.16 -1..1. */
int32_t clampedAcross(int32_t v) { return v > 0x10000 ? 0x10000 : v < -0x10000 ? -0x10000 : v; }

template <class Real>
int32_t acrossIn(App* app, u32 listener, u32 place, u32* across)
{
    const double scale = kAcrossScale(app);
    const Vec3 at = vectorAt(app, listener);
    const int32_t whole[3] = {int32_t(arena::at(app, place)), int32_t(arena::at(app, place + 4)),
                              int32_t(arena::at(app, place + 8))};
    // The place from the listener in whole units, and the cheap distance.
    int32_t x = sum(whole[0], negated(scaledInteger<Real>(Real(at.x), scale)));
    int32_t y = sum(whole[1], negated(scaledInteger<Real>(Real(at.y), scale)));
    int32_t z = sum(whole[2], negated(scaledInteger<Real>(Real(at.z), scale)));
    x = x > 0 ? x : negated(x);
    int32_t ay = y > 0 ? y : negated(y);
    if (z <= 0)
        z = negated(z);
    if (z < x)
        z >>= 2;
    else
        x >>= 2;
    z = sum(z, x);
    if (ay > z)
        z >>= 2;
    else
        ay >>= 2;
    const int32_t distance = sum(z, ay);
    // The place less the listener's, in floats, on the axes.
    const double unit = kAcrossUnit(app);
    const float from[3] = {float(times<Real>(double(whole[0]), unit) - Real(at.x)),
                           float(times<Real>(double(whole[1]), unit) - Real(at.y)),
                           float(times<Real>(double(whole[2]), unit) - Real(at.z))};
    const int32_t first = scaledTop<Real>(dotOf(from, vertices::vec::floats(app, listener + 0xc)), scale);
    const int32_t second = scaledTop<Real>(dotOf(from, vertices::vec::floats(app, listener + 0x24)), scale);
    if (distance == 0)
    {
        across[1] = 0;
        across[0] = 0;
    }
    else
    {
        across[0] = u32(clampedAcross(fixedQuotient(first, distance)));
        across[1] = u32(clampedAcross(fixedQuotient(second, distance)));
    }
    return distance;
}

}  // namespace

void moveListener(App* app, Arithmetic a, int32_t listener, u32 place)
{
    withArithmetic(a, [&](auto real) { moveListenerIn<decltype(real)>(app, listener, place); });
}

int32_t distanceBetween(App* app, Arithmetic a, const Vec3& from, const Vec3& to)
{
    return withArithmetic(a, [&](auto real) { return distanceIn<decltype(real)>(app, from, to); });
}

int32_t angleToPlace(App* app, Arithmetic a, u32 listener, const Vec3& place)
{
    return withArithmetic(a, [&](auto real) { return angleToPlaceIn<decltype(real)>(app, listener, place); });
}

int32_t aheadAlongTrack(App* app, Arithmetic a, const Vec3& place, u32 direction)
{
    return withArithmetic(a, [&](auto real) { return aheadIn<decltype(real)>(app, place, direction); });
}

int32_t distanceAt(App* app, Arithmetic a, u32 from, u32 to)
{
    return distanceBetween(app, a, vectorAt(app, from), vectorAt(app, to));
}

int32_t angleAt(App* app, Arithmetic a, u32 listener, u32 place)
{
    return withArithmetic(a, [&](auto real) {
        return angleToPlaceIn<decltype(real)>(app, listener, vectorAt(app, place));
    });
}

int32_t carAngleAt(App* app, Arithmetic a, u32 listener, u32 car)
{
    return withArithmetic(a, [&](auto real) {
        return angleFromAxes<decltype(real)>(app, listener, vertices::vec::floats(app, car + 0x13c),
                                             kCarAngleScale(app));
    });
}

int32_t aheadAt(App* app, Arithmetic a, u32 place, u32 direction)
{
    return withArithmetic(a, [&](auto real) { return aheadIn<decltype(real)>(app, vectorAt(app, place), direction); });
}

}  // namespace world

using namespace world;

/* 0x412620's core: placeAcross for the listener, the place and the pair `across` is written to. */
int32_t placeAcrossOf(App* app, u32 listener, u32 place, u32* across)
{
    return withArithmetic(arithmeticOf(nfs::thisThread().fenv.rounding),
                          [&](auto real) { return acrossIn<decltype(real)>(app, listener, place, across); });
}

}  // namespace port
}  // namespace nfs3hp
