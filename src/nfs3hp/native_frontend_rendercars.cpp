#include "native_frontend_rendercars.h"
#include "native_collide.h"
#include "native_game.h"
#include "native_load_carmodels.h"
#include "crt.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_decompiled.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_rendersky.h"
#include "native_frontend_renderobjects.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_appwindow.h"
#include "native_raceload.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "port_frames.h"
#include "port_lists.h"
#include "port_thrash.h"
#include "native_render.h"
#include <nfs3hp.h>
#include <cstdint>
#include <cstring>

/* The race's cars as the renderer sees them, decompiled:
 *
 *   the frame's arena   the block drawing allocates from, rewound each pass, and
 *                       the linked lists of records drawn from it (0x4bbd70 to
 *                       0x4bc0b0);
 *   the cars            the pass over them all (0x4bbba0), the detail each may
 *                       have within the budget (0x4bbad0), one car drawn at its
 *                       detail (0x4bb4c0, 0x4ba960 and its neighbours), its
 *                       wheels' turn (0x4b9140, 0x4b9280), its lean (0x4b93c0),
 *                       its lights (0x4b8740), its shadow on the road (0x4b81a0),
 *                       its colours (0x4ba350, 0x4ba810, 0x4b9550);
 *   the replay's pose   the recorded car drawn as a ghost (0x4b9df0);
 *   the projection      its numbers (0x4bf1b0, 0x4bf260) and the points through
 *                       it (0x4bf370).
 *
 * The cars' state stays in arena memory, where the game reads it.  What a function holds
 * for itself (matrices, places, lists) is plain C++ locals.  A value on
 * the x87 is a double, as the game's code holds it, and each operation rounds
 * through fp:: as it does, in its order and operand order: a float's 24 bits.
 *
 * The registers no caller reads are left as the game's code leaves them, which
 * is what leaveEbx and the others are doing here.
 *
 * Each function is a typed core in frontend::rendercars (native_frontend_rendercars.h).  A
 * core of this round's three files (rendercars, rendereffects, raceloading) calls another as C++, and
 * the typed cores of other files too (native_vertices.h's among them). */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

// Port (the port's vertex hooks change): only watches how much of the arena a pass used.
bool arenaReset(nfs::App* app);
// Port (the port's car detail change): the frame a car's wheels last moved, per car and per use.
nfs::u32 carWheelStamp(nfs::App* app, nfs::u32 car, nfs::u32 which);
// nfs3hp_main.cpp: a view pass's kind as the main view's where the mirror is drawn in full.
nfs::u32 mirrorAsMain(nfs::u32 kind);

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;

// ---------------------------------------------------------------------------
// The x87 as the game's code holds it
// ---------------------------------------------------------------------------

// fp::compare's word, as a jump after sahf reads it: ja, and jb (true unordered).
inline bool isAbove(nfs::u16 fsw) { return fsw == 0; }
inline bool isBelow(nfs::u16 fsw) { return (fsw & 0x100) != 0; }

// fld dword, fld qword.
inline double floatOf(const Arena& arena, u32 address) { return double(arena.floatAt(address)); }
inline double floatOf(nfs::App* app, u32 address) { return double(app->getMemory<float>(address)); }
inline double doubleOf(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

// A float as it goes through an integer register, and back.
inline u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}
inline float floatFrom(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}
// A float the caller holds, as mov dword moves it, and a dword moved into one.
inline u32 dwordOf(const float* at)
{
    u32 bits;
    std::memcpy(&bits, at, sizeof bits);
    return bits;
}
inline void putDword(float* at, u32 bits)
{
    std::memcpy(at, &bits, sizeof bits);
}
// A double built from its two halves, as the code moves constants into a frame.
inline double doubleFrom(u32 low, u32 high)
{
    const std::uint64_t bits = std::uint64_t(low) | (std::uint64_t(high) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

inline s32 fistp(double value) { return fp::toInteger<s32>(value); }

// A value from the x87 as the game keeps a byte: below 0 and past 255 cut, fistp each
// time.  The first from the stack, the others from where it was stored as a float.
inline u32 clampedByte(double first, float stored)
{
    if (fistp(first) < 0)
        return 0;
    if (fistp(double(stored)) > 0xff)
        return 0xff;
    return u32(fistp(double(stored)));
}

/* A colour's four bytes times a fraction of 0x10000, as the game's macro has it; ebx
 * left with what it leaves there. */
inline u32 scaledColour(u32 colour, u32 factor)
{
    if (s32(factor) >= 0x10000)
        factor = 0xffff;
    const u32 by = (factor >> 8) & 0xff;
    const u32 redBlue = (colour & 0x00ff00ff) * by;
    const u32 alphaGreen = ((colour & 0xff00ff00) >> 8) * by;
    const u32 redBlueShifted = (redBlue >> 8) & 0x00ff00ff;
    return (alphaGreen & 0xff00ff00) | redBlueShifted;
}

/* The clip code of a vertex on the screen, from its reciprocal depth and position as
 * integers: 0x10 behind or too near, else 8 and 4 above and below, 1 and 2 left and right.
 * The floats compared as their bits, as the game does; a negative one is out. */
struct ClipBounds
{
    s32 nearest, top, bottom, left, right;
};

inline ClipBounds clipBounds(const Arena& arena)
{
    return { s32(arena.dword(0x7d34f8)), s32(arena.dword(0x7d3504)), s32(arena.dword(0x7d3500)),
             s32(arena.dword(0x7d34fc)), s32(arena.dword(0x7d350c)) };
}

// The same read through the app, for the functions on host pointers.
inline ClipBounds clipBounds(nfs::App* app)
{
    const auto at = [&](u32 address) { return s32(app->getMemory<u32>(address)); };
    return { at(0x7d34f8), at(0x7d3504), at(0x7d3500), at(0x7d34fc), at(0x7d350c) };
}

inline std::uint8_t clipCode(const ClipBounds& bounds, s32 inverseDepth, s32 y, s32 x)
{
    if (inverseDepth < 0 || inverseDepth >= bounds.nearest)
        return 0x10;
    std::uint8_t code = 0;
    if (y < 0 || y < bounds.top)
        code |= 8;
    else if (y > bounds.bottom)
        code |= 4;
    if (x < 0 || x < bounds.left)
        code |= 1;
    else if (x > bounds.right)
        code |= 2;
    return code;
}

// What a zero reciprocal is kept from: the smallest depth the game divides by.
constexpr u32 kSmallestDepth = 0x37800080;

// ---------------------------------------------------------------------------
// The game's functions and data, by address
// ---------------------------------------------------------------------------

// The arena: the block, the next free byte, its size; and the open list on it.
constexpr u32 kArena = 0x55fe34;
constexpr u32 kArenaNext = 0x55fe38;
constexpr u32 kArenaSize = 0x7a3d04;
constexpr u32 kOpenListTail = 0x7a3d08;
constexpr u32 kOpenListHead = 0x7a3d0c;

constexpr u32 kFrameCount = 0x7d3684;
constexpr u32 kWheelStamp = 0x55fe28;
constexpr u32 kDriverOnCard = 0x7a3a60;      // the card's depth with the Z-buffer on, 0 with it off (hudStates)
constexpr u32 kDepthBias = 0x7dcfe0;
constexpr u32 kSun = 0x55d2a8;
constexpr u32 kCarTable = 0x5efac8;          // the cars
constexpr u32 kCarCount = 0x5efd9c;
constexpr u32 kPlayerCars = 0x5efa48;        // the players' cars
constexpr u32 kReplayModel = 0x55fe24;
constexpr u32 kReplayShowing = 0x55d000;     // 1 when the replay's pose is drawn
constexpr u32 kPlayerModel = 0x55fe2c;
constexpr u32 kDetailDistances = 0x55fdf4;   // per setting 16 bytes: three distances and the last
// The detail budget per setting (nfs3.exe 0x4b7a50; a setting past the table reads 0).  Not const: the port
// lifts High's (detailBudgetLifted).
u32 s_detailBudget[4] = { 10, 8, 6, 0x0020448d };
constexpr u32 kAmbientBlue = 0x6ff9f8;       // three bytes
constexpr u32 kRenderState = 0x563a90;       // a record; at +4 the light's flag
constexpr u32 kBackFaceFlip = 0x554e4c;
constexpr u32 kShadowTexture = 0x8b4898;
constexpr u32 kSegmentCount = 0x5dd940;
constexpr u32 kSegmentLights = 0x571370;     // every 8 segments 0x5c0 bytes: at +0x5b8 a count, at +0x5bc the lights

// The projection's numbers.
constexpr u32 kScaleX = 0x56009c;
constexpr u32 kScaleY = 0x5600a0;
constexpr u32 kCentreX = 0x5600a4;
constexpr u32 kCentreY = 0x5600a8;
constexpr u32 kHalfWidth = 0x5600ac;
constexpr u32 kHalfHeight = 0x5600b0;

// A car, as these read it.
constexpr u32 kCarSegment = 0x1c;
constexpr u32 kCarSpeedLow = 0x20;
constexpr u32 kCarPlace = 0x98;
constexpr u32 kCarAxes = 0xc0;               // a matrix of 9 floats
constexpr u32 kCarForward = 0xd8;
constexpr u32 kCarVelocityUnit = 0xa4;
constexpr u32 kCarHalfSize = 0x114;
constexpr u32 kCarFlags = 0x200;
constexpr u32 kCarModel = 0x8a4;
constexpr u32 kCarDetail = 0x8b4;
constexpr u32 kCarDepth = 0x8b8;
constexpr u32 kCarHasCop = 0x734;
constexpr u32 kCarLightsOn = 0x660;
constexpr u32 kCarBraking = 0x509;
constexpr std::uint8_t kFlagCop = 0x20;
constexpr std::uint8_t kFlagHidden = 0x40;

// A model.
constexpr u32 kModelParts = 0xf8;
constexpr u32 kModelLightCount = 0x34;
constexpr u32 kModelLights = 0x38;           // points of 12 bytes
constexpr u32 kModelLightNames = 0xa04;      // names of 0x40 bytes, each letter meaning something

// A track surface no shadow falls on.
constexpr std::uint8_t kSurfaceNoShadow = 0xe;

}

// ---------------------------------------------------------------------------
// Starting and ending
// ---------------------------------------------------------------------------


// The port's car detail change (nfs3hp_main.cpp): High's budget lifted, so no car is drawn coarser to stay
// within it.
void frontend::rendercars::detailBudgetLifted()
{
    s_detailBudget[0] = 0x7fffffff;
}
/* 0x4b5700: the block eax freed, if there is one. */
nfs::u32 frontend::rendercars::freeBlock(App* app, u32 block)
{
    // What the call leaves in eax, or the block, 0.
    u32 left = block;
    if (block != 0)
        left = ea::purgeBlock(app, block);
    return left;
}

/* 0x4b5720: which driver of the eleven (their names at 0x55fd68) the registry names, and
 * over that the switches of the command line (0x55eb2c, two bytes), to *eax. */
void frontend::rendercars::chooseDriver(App* app, u32 chosen)
{
    Arena arena(app);
    constexpr u32 kDriverNames = 0x55fd68;
    constexpr u32 kDriverNameCount = 11;
    constexpr u32 kSwitches = 0x55eb2c;
    char name[0x40] = {};
    frontend::appwindow::thrashDescription(app, 0x7a3a74u);
    // The game's code hands it 0 in edx too, which it does not read.
    frontend::appwindow::thrashDevice(app, name);
    u32 driver = 0;
    for (; driver < kDriverNameCount; ++driver)
    {
        const u32 length = u32(std::strlen(name));
        if (crt::host::strncmp(arena.app(), arena::text(app, arena.dword(kDriverNames + 4 * driver)), name, length) == 0)
            break;
    }
    if (driver == kDriverNameCount)
    {
        frontend::appwindow::fatalMessage(app, 0u);
    }
    arena.setDword(chosen, driver);
    const std::uint8_t low = arena.byte(kSwitches);
    if (low & 0x04)
        arena.setDword(chosen, 3);
    else if (low & 0x08)
        arena.setDword(chosen, 4);
    else if (low & 0x10)
        arena.setDword(chosen, 5);
    else if (low & 0x20)
        arena.setDword(chosen, 6);
    else if (low & 0x40)
        arena.setDword(chosen, 7);
    else if (low & 0x80)
        arena.setDword(chosen, 8);
    else
    {
        const std::uint8_t high = arena.byte(kSwitches + 1);
        if (high & 0x01)
            arena.setDword(chosen, 9);
        else if (high & 0x02)
            arena.setDword(chosen, 10);
        else if (low & 0x01)
            arena.setDword(chosen, 1);
        else if (low & 0x02)
            arena.setDword(chosen, 2);
    }
}

/* 0x4b5940: which of the driver's five features answer (THRASH_setstate's pointer, by a
 * table of its two arguments at 0x55fd94), a bit each to 0x7a3a5c. */
nfs::u32 frontend::rendercars::readDriverFeatures(App* app, u32 first)
{
    Arena arena(app);
    constexpr u32 kFeatures = 0x7a3a5c;
    constexpr u32 kFeatureQueries = 0x55fd94;
    arena.setDword(kFeatures, 0);
    u32 bit = first;
    for (u32 i = 0; i < 5; ++i)
    {
        const u32 answer = port::driver::setState(app, arena.dword(kFeatureQueries + 8 * i),
                                                  arena.dword(kFeatureQueries + 8 * i + 4));
        bit = (answer != 0 ? 1u : 0u) << i;
        arena.setDword(kFeatures, arena.dword(kFeatures) | bit);
    }
    return bit;
}

/* 0x4b7d00: the player's model freed, as a race ends, and the models' batch ended. */
nfs::u32 frontend::rendercars::freePlayerModel(App* app)
{
    Arena arena(app);
    const u32 model = arena.dword(kPlayerModel);
    if (model != 0)
    {
        frontend::renderobjects::modelFree(app, model);
        arena.setDword(kPlayerModel, 0);   // ecx, its 0 kept across the call
    }
    decompiled::sunLightingReset(app);
    return 0;  // the eax it leaves
}

/* 0x4b7eb0: car eax's model freed, and no car left pointing at it; the replay's model too
 * when this is the player's and the replay is showing. */
nfs::u32 frontend::rendercars::freeCarModel(App* app, u32 car)
{
    Arena arena(app);
    u32 left = car;
    const u32 player = arena.dword(kPlayerCars + 4 * gameSettings(arena).localPlayer);
    const u32 model = arena.dword(car + kCarModel);
    if (car == player && arena.dword(kReplayShowing) == 1)
    {
        const u32 replay = arena.dword(kReplayModel);
        if (replay != 0)
        {
            frontend::renderobjects::modelFree(app, replay);
            arena.setDword(kReplayModel, 0);
            left = 0;
        }
    }
    if (model != 0)
    {
        frontend::renderobjects::modelFree(app, model);
        for (left = 0; s32(left) < s32(arena.dword(kCarCount)); ++left)
        {
            const u32 other = arena.dword(kCarTable + 4 * left);
            if (model == arena.dword(other + kCarModel))
                arena.setDword(other + kCarModel, 0);
        }
    }
    return left;
}

// ---------------------------------------------------------------------------
// The shadow
// ---------------------------------------------------------------------------

/* 0x4b7f80: the four corners of car eax's shadow to edx, 12 bytes each, in the world: its
 * half size turned by its axes, each corner's height the road's under it (0x4968a0), or
 * for a car in detail the track's own below it unless that is a surface with no shadow. */
void frontend::rendercars::shadowCorners(App* app, u32 car, float* corners)
{
    Arena arena(app);
    constexpr double kToFixed = 65536.0;     // nfs3.exe 0x53ffb0
    constexpr double kFromFixed = 1.0 / 65536.0;  // nfs3.exe 0x53ffb8
    u32 record[0x1e] = {};                   // what 0x420650 fills
    u32 fixedPoint[3] = {};                  // the corner it is given, as fixed point
    const u32 halfX = arena.dword(car + kCarHalfSize), halfY = arena.dword(car + kCarHalfSize + 4);
    const u32 halfZ = arena.dword(car + kCarHalfSize + 8);
    const u32 minusX = bitsOf(float(-double(floatFrom(halfX))));
    const u32 minusY = bitsOf(float(-double(floatFrom(halfY))));
    const u32 minusZ = bitsOf(float(-double(floatFrom(halfZ))));
    putDword(corners, minusX);
    putDword(corners + 1, minusY);
    putDword(corners + 2, halfZ);
    putDword(corners + 3, halfX);
    putDword(corners + 4, minusY);
    putDword(corners + 5, halfZ);
    putDword(corners + 6, halfX);
    putDword(corners + 7, minusY);
    putDword(corners + 8, minusZ);
    putDword(corners + 9, minusX);
    putDword(corners + 10, minusY);
    putDword(corners + 11, minusZ);
    vertices::vec::transform(4, corners, vertices::vec::floats(app, car + kCarAxes), vertices::vec::floats(app, car + kCarPlace),
                             corners);
    for (u32 i = 0; i < 4; ++i)
    {
        float* corner = corners + 3 * i;
        const float height = vertices::groundHeightAt(
            app, car + 0x124, arena.floatAt(car + 0x148), arena.floatAt(car + 0x14c), arena.floatAt(car + 0x150),
            corner[0], corner[1], corner[2]);
        corner[1] = height;
        if (s32(arena.dword(car + kCarDetail)) >= 2)
            continue;
        u32 x = u32(fistp(fp::mul(double(corner[0]), kToFixed)));
        u32 y = u32(fistp(fp::mul(double(corner[1]), kToFixed)));
        u32 z = u32(fistp(fp::mul(double(corner[2]), kToFixed)));
        fixedPoint[0] = x;
        fixedPoint[1] = y;
        fixedPoint[2] = z;
        trackdata::host::placeAt(app, fixedPoint, 1, arena.dword(car + kCarSegment), record);
        const u32 below = record[0x14 / 4], surface = record[0x18 / 4];
        if (below == 0 || surface == 0)
            continue;
        if ((arena.byte(surface + 1) & 0x3f) == 0)
            continue;
        if ((arena.byte(surface + 1) & 0x3f) == kSurfaceNoShadow)
            continue;
        const u32 trackY = fixedPoint[1];
        if (s32(y + 0x4000) > s32(trackY) && s32(trackY) > s32(y))
        {
            x = fixedPoint[0];
            y = trackY;
            z = fixedPoint[2];
        }
        const double worldX = fp::mul(double(s32(x)), kFromFixed);
        const double worldY = fp::mul(double(s32(y)), kFromFixed);
        const double worldZ = fp::mul(kFromFixed, double(s32(z)));
        corner[0] = float(worldX);
        corner[1] = float(worldY);
        corner[2] = float(worldZ);
    }
}

/* 0x4b81a0: car eax's shadow in view edx, a quad of the arena on the view's list: its
 * corners (0x4b7f80), when the sun shows moved along the car's edges as far as the height
 * asks, raised a little, projected, and dropped when off the screen or facing away.
 * port: moved so in the mirror too (mirrorAsMain), where the game left it under the car. */
void frontend::rendercars::carShadow(App* app, u32 car, u32 view)
{
    Arena arena(app);
    // Each corner's two neighbours (nfs3.exe 0x4b7a30).
    constexpr u32 kCornerPairs[8] = { 3, 1, 0, 2, 1, 3, 2, 0 };
    constexpr u32 kRaise = 0x53ffc0;
    constexpr u32 kShadowLength = 0x118;     // of a car
    constexpr u32 kCarLean = 0xd0;
    float corners[12] = {};                  // as they stand
    float moved[12] = {};                    // as the sun moves them
    float edge[3] = {};                      // also the point in the view
    float offset[3] = {};
    float from[3] = {};
    float to[3] = {};
    u32 list[2] = {};
    u32 vertexSlot = 0;
    u32 quadSlot = 0;
    if (arena.dword(car + 0x184) != 0 || arena.dword(car + kCarSpeedLow) == 0)
        return;
    const bool sunShows = gameSettings(arena).night == 0 && gameSettings(arena).weather == 0
                          && mirrorAsMain(arena.dword(view)) != 1;
    shadowCorners(app, car, corners);
    std::memcpy(moved, corners, sizeof moved);
    if (sunShows)
    {
        float slope = 0;
        for (u32 i = 0; i < 4; ++i)
        {
            std::memcpy(from, corners + 3 * i, sizeof from);
            for (u32 side = 0; side < 2; ++side)
            {
                const u32 neighbour = kCornerPairs[2 * i + side];
                std::memcpy(to, corners + 3 * neighbour, sizeof to);
                vertices::vec::offset<false>(1, from, to, edge);
                // The game's code hands it the sun in ebx and the slope in ecx too, which the next takes.
                vertices::vec::unit(edge, edge);
                vertices::vec::dots(1, edge, vertices::vec::floats(app, kSun), &slope);
                const float along = slope;
                const double length = isAbove(fp::compare(0.0, double(along))) ? floatOf(arena, car + kShadowLength) : 0.0;
                const double by = fp::mul(-double(along), length);
                vertices::vec::scaleBy(1, edge, float(by), offset);
                vertices::vec::offset<true>(1, moved + 3 * i, offset, moved + 3 * i);
            }
        }
    }
    const double raise = floatOf(arena, kRaise);
    for (u32 i = 0; i < 4; ++i)
        moved[3 * i + 1] = float(fp::add(double(moved[3 * i + 1]), raise));
    if (host::arenaTake(app, &vertexSlot, 0x80u) == 0)
        return;
    if (host::arenaTake(app, &quadSlot, 0x84u) == 0)
        return;
    const u32 vertices = vertexSlot;
    const u32 axes = view + 0x44;
    const u32 lean = isAbove(fp::compare(0.0, floatOf(arena, car + kCarLean))) ? 1 : 0;
    for (u32 i = 0; i < 4; ++i)
    {
        const float* corner = moved + 3 * i;
        const double x = double(corner[0]), y = double(corner[1]), z = double(corner[2]);
        double row0 = fp::mul(x, floatOf(arena, axes));
        double row1 = fp::mul(x, floatOf(arena, axes + 4));
        double row2 = fp::mul(x, floatOf(arena, axes + 8));
        const double y0 = fp::mul(y, floatOf(arena, axes + 0xc));
        const double y1 = fp::mul(y, floatOf(arena, axes + 0x10));
        const double y2 = fp::mul(y, floatOf(arena, axes + 0x14));
        row0 = fp::add(row0, y0);
        row1 = fp::add(row1, y1);
        row2 = fp::add(row2, y2);
        const double z0 = fp::mul(z, floatOf(arena, axes + 0x18));
        const double z1 = fp::mul(z, floatOf(arena, axes + 0x1c));
        const double z2 = fp::mul(z, floatOf(arena, axes + 0x20));
        row0 = fp::add(row0, z0);
        row1 = fp::add(row1, z1);
        row2 = fp::add(row2, z2);
        edge[0] = float(row0);
        edge[1] = float(row1);
        edge[2] = float(row2);
        vertices::vec::offset<true>(1, edge, vertices::vec::floats(app, view + 0x38), edge);
        if ((dwordOf(edge + 2) & 0x7fffffff) == 0)
            putDword(edge + 2, kSmallestDepth);
        const float inverse = float(fp::div(1.0, double(edge[2])));
        const double scaleX = fp::mul(floatOf(arena, kScaleX), double(inverse));
        const double scaleY = fp::mul(floatOf(arena, kScaleY), double(inverse));
        const double screenY = fp::mul(scaleY, double(edge[1]));
        const double screenX = fp::mul(scaleX, double(edge[0]));
        const u32 vertex = vertices + (i << 5);
        arena.setDword(vertex + 0xc, bitsOf(inverse));
        arena.setFloat(vertex, float(fp::add(screenX, floatOf(arena, kCentreX))));
        arena.setDword(vertex + 8, dwordOf(edge + 2));
        arena.setFloat(vertex + 4, float(fp::add(screenY, floatOf(arena, kCentreY))));
        const std::uint8_t code = clipCode(clipBounds(arena), s32(bitsOf(inverse)), s32(arena.dword(vertex + 4)), s32(arena.dword(vertex)));
        arena.setByte(vertex + 0x14, code);
    }
    const std::uint8_t codes0 = arena.byte(vertices + 0x14), codes1 = arena.byte(vertices + 0x34), codes2 = arena.byte(vertices + 0x54);
    const std::uint8_t codes3 = arena.byte(vertices + 0x74);
    const u32 someCodes = u32(codes0) | codes1 | codes2;
    if (((someCodes | codes3) & 0x10) == 0)
    {
        const double v0x = floatOf(arena, vertices), v0y = floatOf(arena, vertices + 4);
        const double v1x = floatOf(arena, vertices + 0x20), v1y = floatOf(arena, vertices + 0x24);
        const double v2x = floatOf(arena, vertices + 0x40), v2y = floatOf(arena, vertices + 0x44);
        const double v3x = floatOf(arena, vertices + 0x60), v3y = floatOf(arena, vertices + 0x64);
        const u32 flip = arena.dword(kBackFaceFlip);
        const double a1 = fp::mul(fp::sub(v2x, v1x), fp::sub(v0y, v1y));
        const double b1 = fp::mul(fp::sub(v2y, v1y), fp::sub(v0x, v1x));
        u32 faces = 0;
        if (((isAbove(fp::compare(b1, a1)) ? 1u : 0u) ^ flip) != 0)
        {
            const double a2 = fp::mul(fp::sub(v3x, v2x), fp::sub(v0y, v2y));
            const double b2 = fp::mul(fp::sub(v3y, v2y), fp::sub(v0x, v2x));
            if (((isAbove(fp::compare(b2, a2)) ? 1u : 0u) ^ flip) != 0)
                faces = 1;
        }
        if ((faces ^ lean) != 0)
            return;
    }
    const u32 quad = quadSlot;
    arena.setWord(quad + 4, 0);
    arena.setDword(quad, 0);
    arena.setWord(quad + 6, 0);
    arena.setDword(quad + 8, vertices);
    arena.setDword(quad + 0xc, vertices + 0x20);
    arena.setDword(quad + 0x10, vertices + 0x40);
    arena.setDword(quad + 0x14, vertices + 0x60);
    arena.setDword(quad + 0x18, arena.dword(kShadowTexture));
    arena.setDword(vertices + 0x70, 0x6fffffff);
    arena.setDword(vertices + 0x50, 0x6fffffff);
    arena.setDword(vertices + 0x30, 0x6fffffff);
    arena.setDword(vertices + 0x10, 0x6fffffff);
    arena.setDword(quad + 0x1c, 0);
    host::listOfOne(app, quad, list);
    const double depth = fp::sub(floatOf(arena, car + kCarDepth), floatOf(arena, kDepthBias));
    host::drawListMirrored(app, view, list, bitsOf(float(depth)));
}

// ---------------------------------------------------------------------------
// A car's lights and its parts' turns
// ---------------------------------------------------------------------------

namespace
{

/* A list held in C++ rather than in a frame: its first record and its last. */
struct List
{
    u32 head, tail;
};

/* 0x4bbe90 (listOfOne): the list of the one record, 0 for none. */
inline List listOf(Arena& arena, u32 record)
{
    if (record != 0)
        arena.setDword(record, 0);
    return { record, record };
}

/* 0x4bbec0 (joinLists): the two lists joined, an empty one giving the other. */
inline List joined(Arena& arena, const List& first, const List& second)
{
    if (first.head == 0)
        return second;
    if (second.head == 0)
        return first;
    arena.setDword(first.tail, second.head);
    return { first.head, second.tail };
}

/* 0x4c7380 (rendereffects::host::polygonsSorted): the list sorted by depth, by the buckets, given back. */
List sortedByDepth(nfs::App* app, const List& list)
{
    u32 sorted[2];
    frontend::rendereffects::host::polygonsSorted(app, sorted, list.head);
    return { sorted[0], sorted[1] };
}

/* 0x4bc0b0 (drawListMirrored) of a list held here: drawn in view eax by the card's driver as a
 * list of the depth, or in software.  Nothing reads the list after. */
void drawnMirrored(nfs::App* app, u32 view, const List& list, u32 depth)
{
    u32 pair[2] = { list.head, list.tail };
    frontend::rendercars::host::drawListMirrored(app, view, pair, depth);
}

}

/* 0x4b8740: the flares of car edx's lights in view eax, its body at matrix ebx and place
 * ecx, the stack a size and its colour: each of the model's lights, by the letters of its
 * name, a tail light by its brake, a head light by the night, a cop's by the flash, the
 * flares through 0x492370 and the road's light they throw on a list drawn at the car's depth.
 *
 * The facing, colour, size and flash are kept from one light to the next; the code starts them
 * from slots of its frame it never set, what the calls before left there.  None is read before
 * it is set with the game's lights (tools/stack, every car model's names): a head or tail light
 * stands front or back (F, R), which sets the facing, and draws only facing the viewer, which
 * sets the colour and size; a siren (S, cops only) sets its own from the flash, worked out
 * before the loop for exactly those cars.  0 here.
 *
 * The rest of its frame is plain locals here too: the light's place, the way to the viewer and
 * the lists of the road's light (List), which the game hands its list functions by address.  Its
 * body's matrix and place are where the caller holds them. */
void frontend::rendercars::carLights(App* app, u32 view, u32 car, const float* matrix, const float* place, u32 flareSize, u32 paint)
{
    Arena arena(app);
    constexpr double kPaintWhole = 0.0013071895424836603;  // [0x53ffc8]; 1/765
    constexpr double kPaintPart = 0.3;  // [0x53ffd0]
    constexpr float kDimmest = 0.7f;  // [0x53ffd8]
    constexpr double kRingAfter = 30.0;  // [0x53ffe0]; 30: time past which the lights' ring shows
    constexpr u32 kRingOffset = 0x53ffe8;      // a float, -30
    constexpr float kRingScale = 0.033333335f;  // [0x53ffec]; 1/30
    constexpr double kHalf = 0.5;  // [0x53fff0]
    constexpr float kFullAlpha = 228.0f;  // [0x540000]
    constexpr u32 kSpinScale = 0x53fff8;       // a double, 1/2048
    constexpr float kFlashScale = 2.0f;  // [0x540004]
    constexpr double kTwo = 2.0;  // [0x540008]
    constexpr double kQuarterDouble = 0.25;  // [0x540010]
    constexpr double kFour = 4.0;  // [0x540018]
    constexpr float kQuarter = 0.25f;  // [0x540020]
    constexpr double kSizeScale = 0.8;  // [0x540028]
    constexpr float kByteScale = 255.0f;  // [0x540030]
    constexpr double kOneAndAHalf = 1.5;  // [0x540038]
    constexpr double kByteScaleDouble = 255.0;  // [0x540040]
    constexpr u32 kHaloDim = 0xa666;           // of 0x10000
    float world[3];                            // the light in the world
    float toViewer[3];

    float facing = 0.0f;
    u32 colour = 0;
    u32 size = 0;
    float flash = 0.0f;

    List lights = { 0, 0 };                    // the road's lights
    const float time = float(double(s32(frontend::rendersky::fogAmount(app))));
    const u32 model = arena.dword(car + kCarModel);
    const std::uint8_t flags = arena.byte(car + kCarFlags);
    if (flags & kFlagHidden)
        return;

    // How dark the paint is: the lights show less on a pale car.
    const u32 paintSum = ((paint >> 16) & 0xff) + ((paint >> 8) & 0xff) + (paint & 0xff);
    const double paintWhole = fp::mul(double(s32(paintSum)), kPaintWhole);
    const double paintPart = fp::mul(paintWhole, kPaintPart);
    const double shadeValue = fp::sub(1.0, paintPart);
    const float shade = float(shadeValue);
    double bright;
    if (isBelow(fp::compare(shadeValue, double(kDimmest))))
        bright = doubleFrom(0x66666666, 0x3fe66666);
    else
    {
        const double whole = double(shade);
        bright = isBelow(fp::compare(1.0, whole)) ? 1.0 : whole;
    }
    const double glow = double(float(bright));

    // Long enough into the race, the lights' ring turns with the car's speed.
    u32 ringColour = 0;
    u32 ringAngle = 0;
    if (isAbove(fp::compare(double(time), kRingAfter)))
    {
        u32 frames = arena.dword(kFrameCount) - arena.dword(car + 0x948);
        const double speedDot = vertices::dotProduct(app, car + kCarVelocityUnit, car + kCarForward);
        const double past = fp::add(double(time), floatOf(arena, kRingOffset));
        const double spinWhole = fp::add(speedDot, 1.0);
        const double fadeIn = fp::mul(past, double(kRingScale));
        const s32 spin = fistp(crt::chop(app, spinWhole));
        const float faded = float(fadeIn);
        float ring = 0.0f;
        if (s32(bitsOf(faded)) >= 0x3f800000 || isBelow(fp::compare(0.0, double(faded))))
        {
            const float again = float(fp::mul(fp::add(double(time), floatOf(arena, kRingOffset)), double(kRingScale)));
            ring = s32(bitsOf(again)) >= 0x3f800000 ? floatFrom(0x3f800000) : again;
        }
        float alpha = ring;
        if (arena.dword(car + kCarLightsOn) == 1)
            alpha = float(fp::mul(double(ring), kHalf));
        if (s32(frames) < 0)
            frames = 0;
        frames *= u32(spin);
        const double alphaByte = fp::mul(double(alpha), double(kFullAlpha));
        const u32 turned = arena.dword(car + 0x944) + frames;
        arena.setDword(car + 0x944, turned);
        arena.setDword(car + 0x944, turned & 0x7ff);
        const double angle = fp::mul(double(s32(arena.dword(car + 0x944))), doubleOf(arena, kSpinScale));
        const float alphaStored = float(alphaByte);
        arena.setDword(car + 0x948, arena.dword(kFrameCount));
        ringAngle = bitsOf(float(angle));
        ringColour = ((clampedByte(double(alphaStored), alphaStored) & 0xff) << 24) | 0xffffff;
    }

    // A cop's flash, and which side of it is lit.
    std::uint8_t flashSide = 0;
    if ((arena.byte(car + kCarFlags) & kFlagCop) && arena.dword(car + kCarHasCop) != 0)
    {
        const double through = raceload::fractionOfFrame(app);
        flash = float(through);
        flashSide = isAbove(fp::compare(through, kHalf)) ? 0x45 : 0x4f;
        const double doubled = fp::mul(double(flash), double(kFlashScale));
        flash = float(doubled);
        if (isBelow(fp::compare(1.0, doubled)))
            flash = float(fp::sub(kTwo, doubled));
    }

    for (u32 i = 0;; ++i)
    {
        if (s32(i) >= s32(arena.dword(arena.dword(car + kCarModel) + kModelLightCount)))
            break;
        // 0x4e0430 (vertices::transformPointList): what it leaves in ebx goes on to the end, which does not
        // restore ebx.
        vertices::vec::transform(1, vertices::vec::floats(app, model + kModelLights + 12 * i), matrix, place, world);
        const u32 name = model + (i << 6);
        const u32 x = bitsOf(world[0]), y = bitsOf(world[1]), z = bitsOf(world[2]);

        // How squarely the light faces the viewer (0x4972f0 and 0x4e01f0, vertices::normaliseVector's and
        // dotProduct's arithmetic).
        const auto facingViewer = [&]() {
            toViewer[0] = float(fp::sub(floatOf(arena, view + 8), double(floatFrom(x))));
            toViewer[1] = float(fp::sub(floatOf(arena, view + 0xc), double(floatFrom(y))));
            toViewer[2] = float(fp::sub(floatOf(arena, view + 0x10), double(floatFrom(z))));
            vertices::vec::normalise(toViewer);
            // The game's code hands it the vector in edx too, which the product takes as its second.
            return vertices::vec::dot(vertices::vec::floats(app, car + kCarForward), toViewer);
        };

        const std::uint8_t side = arena.byte(name + kModelLightNames + 1);
        if (side == 'R')
        {
            const double behind = -double(facingViewer());
            facing = float(behind);
            if (isBelow(fp::compare(0.0, behind)))
            {
                double strength;
                if (isAbove(fp::compare(behind, kQuarterDouble)))
                {
                    strength = 1.0;
                }
                else
                    strength = fp::mul(behind, kFour);
                const float strengthStored = float(strength);
                const float least = isAbove(fp::compare(double(kQuarter), double(facing))) ? floatFrom(0x3e800000) : facing;
                size = bitsOf(float(fp::mul(fp::mul(double(least), kSizeScale), glow)));
                const float brake = arena.byte(car + kCarBraking) != 0 ? floatFrom(0x43460000) : floatFrom(0x43000000);
                const double alpha = fp::mul(fp::mul(double(brake), double(strengthStored)), glow);
                colour = ((clampedByte(alpha, float(alpha)) & 0xff) << 24) | 0xff0000;
            }
        }
        else if (side == 'F')
        {
            const double ahead = facingViewer();
            facing = float(ahead);
            if (isBelow(fp::compare(0.0, ahead)))
            {
                double strength;
                if (isAbove(fp::compare(ahead, kQuarterDouble)))
                {
                    strength = 1.0;
                }
                else
                    strength = fp::mul(ahead, kFour);
                const float strengthStored = float(strength);
                double wide = 1.5;
                if (arena.dword(car + kCarLightsOn) != 2)
                {
                    wide = 1.0;
                }
                const double sized = fp::mul(double(facing), kSizeScale);
                const double alphaWhole = fp::mul(double(strengthStored), double(kByteScale));
                const double widened = fp::mul(sized, wide);
                const double alpha = fp::mul(alphaWhole, glow);
                const double sizeValue = fp::mul(widened, glow);
                const float alphaStored = float(alpha);
                size = bitsOf(float(sizeValue));
                colour = ((clampedByte(alpha, alphaStored) & 0xff) << 24) | 0xffffff;
            }
        }

        const std::uint8_t kind = arena.byte(name + kModelLightNames);
        if (kind == 'T')
        {
            if ((arena.dword(car + kCarLightsOn) != 0 || arena.byte(car + kCarBraking) != 0)
                && isBelow(fp::compare(0.0, double(facing))))
            {
                vertices::lightGlowDrawn(app, view, x, y, z, colour, size, flareSize, 0u);
                if (arena.byte(name + kModelLightNames + 4) != 'N')
                {
                    const u32 dimmed = scaledColour(colour, kHaloDim);
                    const u32 record = render::roadLightDrawn(
                        app, view, x, y, z, dimmed, arena.dword(car + kCarSegment), size, car + kCarAxes, 0u);
                    if (record != 0)
                    {
                        const List halo = listOf(arena, record);
                        lights = joined(arena, lights, halo);
                    }
                }
            }
        }
        if (kind == 'H' && (arena.dword(car + kCarLightsOn) != 0 || flashSide == arena.byte(name + kModelLightNames + 3)))
        {
            if (isBelow(fp::compare(0.0, double(facing))))
            {
                vertices::lightGlowDrawn(app, view, x, y, z, colour, size, flareSize, 0u);
                if (arena.byte(name + kModelLightNames + 4) != 'N')
                {
                    const u32 dimmed = scaledColour(colour, kHaloDim);
                    const u32 record = render::roadLightDrawn(
                        app, view, x, y, z, dimmed, arena.dword(car + kCarSegment), size, car + kCarAxes, 1u);
                    if (record != 0)
                    {
                        const List streak = listOf(arena, record);
                        lights = joined(arena, lights, streak);
                    }
                }
            }
            if (isAbove(fp::compare(double(time), kRingAfter)))
            {
                vertices::headlightBeamOf(app, view, x, y, z, car + kCarAxes, ringColour, 0x40c00000, 0x3dcccccd,
                                          0x3f400000, ringAngle, 0xbecccccd);
            }
        }
        if (kind == 'S' && (arena.byte(car + kCarFlags) & kFlagCop) && arena.dword(car + kCarHasCop) != 0)
        {
            u32 alphaByte, rgb;
            if (arena.byte(name + kModelLightNames + 2) == 'L')
            {
                const float least = isAbove(fp::compare(double(kQuarter), double(flash))) ? floatFrom(0x3e800000) : flash;
                const double alphaWhole = fp::mul(double(flash), double(kByteScale));
                const double sized = fp::mul(double(least), kOneAndAHalf);
                const double alpha = fp::mul(alphaWhole, glow);
                const double sizeValue = fp::mul(sized, glow);
                const float alphaStored = float(alpha);
                size = bitsOf(float(sizeValue));
                alphaByte = clampedByte(alpha, alphaStored);
                rgb = arena.dword(car + 0x7a4);
            }
            else
            {
                const double other = fp::sub(1.0, double(flash));
                const double least = isAbove(fp::compare(kQuarterDouble, other)) ? 0.25 : other;
                const double rest = fp::sub(1.0, double(flash));
                const double sized = fp::mul(least, kOneAndAHalf);
                const double alphaWhole = fp::mul(rest, kByteScaleDouble);
                const double sizeValue = fp::mul(sized, glow);
                const double alpha = fp::mul(glow, alphaWhole);
                size = bitsOf(float(sizeValue));
                alphaByte = clampedByte(alpha, float(alpha));
                rgb = arena.dword(car + 0x7a8);
            }
            colour = (alphaByte << 24) | (rgb & 0xffffff);
            vertices::lightGlowDrawn(app, view, x, y, z, colour, size, 0u, 0xbf400000u);
        }
    }

    lights = sortedByDepth(app, lights);
    const double depth = fp::sub(floatOf(arena, car + kCarDepth), floatOf(arena, kDepthBias));
    drawnMirrored(app, view, lights, bitsOf(float(depth)));
}

/* 0x4b90e0: how much of a shake car eax's body has this frame, at random around 0 by its
 * roughness; edx which way, along or across.  Once a frame (nfs3hp::carWheelStamp's). */
nfs::u32 frontend::rendercars::bodyShake(App* app, u32 car, u32 across)
{
    Arena arena(app);
    constexpr u32 kHalfFloat = 0x540048;
    if (carWheelStamp(app, car, across ? 3u : 2u) == arena.dword(kFrameCount))
        return car;
    // eax (the car) as the code leaves it: the random fraction's call keeps it.
    const double fraction = double(ea::randomFractionOf(app));
    const u32 roughness = car + 0x930;
    const double random = fp::mul(fraction, floatOf(arena, roughness));
    const double centre = fp::mul(floatOf(arena, roughness), floatOf(arena, kHalfFloat));
    arena.setFloat(car + (across ? 0x940 : 0x93c), float(fp::sub(random, centre)));
    return car;
}

namespace
{

/* What a wheel turns this frame, -0.5 to 0.5: `steer` cut at both ends. */
inline float cutToHalf(const Arena& arena, double steer, u32 lowest, u32 highest)
{
    const float stored = float(steer);
    if (isBelow(fp::compare(steer, doubleOf(arena, lowest))))
        return floatFrom(0xbf000000);
    if (isAbove(fp::compare(double(stored), floatOf(arena, highest))))
        return floatFrom(0x3f000000);
    return stored;
}

/* A turn kept between its two ends: the end's own number added from above, 1 from below,
 * until it is. */
inline void wrapTurn(Arena& arena, u32 turn, u32 lowest)
{
    for (;;)
    {
        const double value = floatOf(arena, turn);
        if (!isBelow(fp::compare(1.0, value)))
            break;
        arena.setFloat(turn, float(fp::add(value, doubleOf(arena, lowest))));
    }
    for (;;)
    {
        const double value = floatOf(arena, turn);
        if (!isBelow(fp::compare(value, doubleOf(arena, lowest))))
            break;
        arena.setFloat(turn, float(fp::add(1.0, value)));
    }
}

}

/* 0x4b9140: a front wheel's matrix of car eax to edx, turned by the car's speed this frame
 * and steered when ebx asks. */
void frontend::rendercars::frontWheelTurn(App* app, u32 car, float* out, u32 steered)
{
    Arena arena(app);
    constexpr u32 kSpeedScale = 0x54004c;    // a float
    constexpr u32 kSpinScale = 0x540050;     // a double
    constexpr u32 kLowest = 0x540058;        // a double, -0.5
    constexpr u32 kHighest = 0x540060;       // a float, 0.5
    constexpr u32 kPerFrame = 0x540068;      // a double
    constexpr u32 kWrap = 0x540070;          // a double, -1
    constexpr double kSteerScale = 1.52587890625e-05;  // [0x540078]
    float rotation[9] = {};
    float steering[9] = {};
    const u32 turn = car + 0x938;
    const double speed = fp::mul(floatOf(arena, car + 0x4f4), floatOf(arena, kSpeedScale));
    const u32 stamp = carWheelStamp(app, car, 0u);
    const double spin = fp::mul(double(s32(arena.dword(car + 0x598))), doubleOf(arena, kSpinScale));
    const u32 frames = arena.dword(kFrameCount) - stamp;
    const float cut = cutToHalf(arena, fp::add(speed, spin), kLowest, kHighest);
    if ((bitsOf(cut) & 0x7fffffff) != 0 && s32(frames) > 0 && (arena.byte(car + 0x59c) & 1) == 0)
    {
        const double by = fp::mul(fp::mul(double(s32(frames)), doubleOf(arena, kPerFrame)), double(cut));
        arena.setFloat(turn, float(fp::add(by, floatOf(arena, turn))));
    }
    wrapTurn(arena, turn, kWrap);
    ea::host::rotateAboutX(app, rotation, &app->getMemory<float>(turn));
    if (steered == 0)
    {
        std::memcpy(out, rotation, sizeof rotation);
        return;
    }
    const u32 steer = arena.dword(car + 0x51c);
    if (steer == 0)
    {
        std::memcpy(out, rotation, sizeof rotation);
        return;
    }
    const double angle = fp::mul(double(s32(steer * 36)), kSteerScale);
    // 0x4dfde0 (ea::rotateAboutY): the float in the word the code pushes.
    const float steerAngle = float(angle);
    ea::host::rotateAboutY(app, steering, &steerAngle);
    vertices::vec::multiply(rotation, steering, out);
}

/* 0x4b9280: a rear wheel's matrix of car eax to edx: only turned, and less when it is
 * holding on (a car's +0x50d). */
void frontend::rendercars::rearWheelTurn(App* app, u32 car, float* out)
{
    Arena arena(app);
    constexpr u32 kSpeedScale = 0x540080;    // a float
    constexpr u32 kSpinScale = 0x540088;     // a double
    constexpr u32 kLowest = 0x540090;        // a double, -0.5
    constexpr u32 kHighest = 0x540098;       // a float, 0.5
    constexpr double kHoldLowest = -0.05;  // [0x5400a0]
    constexpr float kHoldHighest = 0.05f;  // [0x5400a8]
    constexpr u32 kPerFrame = 0x5400b0;      // a double
    constexpr u32 kWrap = 0x5400b8;          // a double, -1
    const u32 turn = car + 0x934;
    const double speed = fp::mul(floatOf(arena, car + 0x4f4), floatOf(arena, kSpeedScale));
    const u32 stamp = carWheelStamp(app, car, 1u);
    const double spin = fp::mul(double(s32(arena.dword(car + 0x594))), doubleOf(arena, kSpinScale));
    const u32 frames = arena.dword(kFrameCount) - stamp;
    const float cut = cutToHalf(arena, fp::add(speed, spin), kLowest, kHighest);
    float by = cut;
    if (arena.byte(car + 0x50d) != 0)
    {
        if (isBelow(fp::compare(double(cut), kHoldLowest)))
            by = floatFrom(0xbd4ccccd);
        else if (isAbove(fp::compare(double(cut), double(kHoldHighest))))
            by = floatFrom(0x3d4ccccd);
    }
    if ((bitsOf(by) & 0x7fffffff) != 0 && s32(frames) > 0 && (arena.byte(car + 0x59c) & 2) == 0)
    {
        const double step = fp::mul(fp::mul(double(s32(frames)), doubleOf(arena, kPerFrame)), double(by));
        arena.setFloat(turn, float(fp::add(step, floatOf(arena, turn))));
    }
    wrapTurn(arena, turn, kWrap);
    ea::host::rotateAboutX(app, out, &app->getMemory<float>(turn));
}

/* 0x4b93c0: the body of car eax leaning, its matrix to edx: its two leans (+0x920, +0x924)
 * cut to their ends; edx turned by 0x564498 too, and ebx given the turn before, when the car
 * is rolling over (+0x10c). */
void frontend::rendercars::bodyLean(App* app, u32 car, float* out, float* before)
{
    Arena arena(app);
    constexpr double kAirborne = 2.0;  // [0x5400c0]
    constexpr double kPitchHigh = 0.25;  // [0x5400c8]
    constexpr double kPitchLow = -0.25;  // [0x5400d0]
    constexpr double kRollHigh = 0.3;  // [0x5400d8]
    constexpr double kRollLow = -0.3;  // [0x5400e0]
    constexpr double kRollOver = 0.9;  // [0x5400e8]
    constexpr u32 kRollMatrix = 0x564498;
    float yawed[9] = {};
    float pitched[9] = {};
    const u32 pitch = car + 0x920, roll = car + 0x924;
    if ((arena.byte(car + kCarFlags) & 1) && arena.dword(car + 0x2c4) == 3
        && isBelow(fp::compare(floatOf(arena, car + 0xb8), kAirborne)))
        arena.setDword(pitch, 0);
    const double pitchNow = floatOf(arena, pitch);
    double pitchCut;
    if (isBelow(fp::compare(pitchNow, kPitchHigh)) && !isAbove(fp::compare(pitchNow, kPitchLow)))
        pitchCut = -0.25;
    else
    {
        const double again = floatOf(arena, pitch);
        pitchCut = isBelow(fp::compare(again, kPitchHigh)) ? again : 0.25;
    }
    const double rollNow = floatOf(arena, roll);
    arena.setFloat(pitch, float(pitchCut));
    double rollCut;
    if (isBelow(fp::compare(rollNow, kRollHigh)) && !isAbove(fp::compare(rollNow, kRollLow)))
        rollCut = doubleFrom(0x33333333, 0xbfd33333);
    else
    {
        const double again = floatOf(arena, roll);
        rollCut = isBelow(fp::compare(again, kRollHigh)) ? again : doubleFrom(0x33333333, 0x3fd33333);
    }
    arena.setFloat(roll, float(rollCut));
    ea::host::rotateAboutZ(app, yawed, &app->getMemory<float>(roll));
    ea::host::rotateAboutX(app, pitched, &app->getMemory<float>(pitch));
    vertices::vec::multiply(yawed, pitched, out);
    if (!isBelow(fp::compare(floatOf(arena, car + 0x10c), kRollOver)))
        return;
    vertices::vec::multiply(out, before, before);
    std::memcpy(out, &app->getMemory<float>(kRollMatrix), 9 * sizeof(float));
}

/* 0x4b9550: colour edx lit by the track's lights around car eax: what each light within
 * reach of the seven segments around it adds, its average on top of the colour's channels. */
nfs::u32 frontend::rendercars::trackLitColour(App* app, u32 car, u32 colour)
{
    Arena arena(app);
    constexpr u32 kToFixed = 0x5400f0;       // a double
    constexpr s32 kLightReach = 0x100000;
    u32 fixedPlace[3];
    const double toFixed = doubleOf(arena, kToFixed);
    fixedPlace[0] = u32(fistp(fp::mul(floatOf(arena, car + kCarPlace), toFixed)));
    fixedPlace[1] = u32(fistp(fp::mul(floatOf(arena, car + kCarPlace + 4), toFixed)));
    fixedPlace[2] = u32(fistp(fp::mul(floatOf(arena, car + kCarPlace + 8), toFixed)));
    u32 sumRed = 0, sumGreen = 0, sumBlue = 0, seen = 0;
    for (s32 near_ = -3; near_ < 4; ++near_)
    {
        u32 segment = arena.dword(car + kCarSegment) + u32(near_);
        if (near_ < 0)
        {
            if (s32(segment) < 0)
                segment += arena.dword(kSegmentCount);
        }
        else if (s32(segment) >= s32(arena.dword(kSegmentCount)))
            segment -= arena.dword(kSegmentCount);
        const u32 block = kSegmentLights + u32(s32(segment) >> 3) * 0x5c0;
        const u32 count = arena.dword(block + 0x5b8);
        if (count == 0)
            continue;
        u32 light = arena.dword(block + 0x5bc);
        for (u32 left = count; left-- != 0; light += 0x10)
        {
            const u32 lit = frontend::renderobjects::blinkColour(app, u32(arena.word(light + 0xc)));
            if (lit == 0)
                continue;
            const s32 away =
                s32(frontend::renderobjects::approximateDistance(app, fixedPlace, &app->getMemory<u32>(light)));
            if (away >= kLightReach)
                continue;
            const u32 weight = 0x10000 - u32(away >> 4);
            const u32 red = u32(s32(weight * u32((s32(lit) >> 16) & 0xff)) >> 16);
            const u32 green = u32(s32(weight * u32((s32(lit) >> 8) & 0xff)) >> 16);
            const u32 blue = u32(s32((lit & 0xff) * weight) >> 16);
            sumRed += red;
            sumBlue += blue;
            sumGreen += green;
            ++seen;
        }
    }
    if (seen == 0)
        return colour;
    const auto channel = [](u32 from, u32 sum, u32 count) -> u32 {
        const s32 value = s32((from & 0xff) + u32(s32(sum) / s32(count)));
        return value < 0 ? 0u : value > 0xff ? 0xffu : u32(value);
    };
    const u32 red = channel(u32(s32(colour) >> 16), sumRed, seen);
    const u32 green = channel(u32(s32(colour) >> 8), sumGreen, seen);
    const u32 blue = channel(colour, sumBlue, seen);
    return 0xff000000 | ((red & 0xff) << 16) | ((green & 0xff) << 8) | (blue & 0xff);
}

// ---------------------------------------------------------------------------
// The replay's pose
// ---------------------------------------------------------------------------

/* 0x4b9df0: the recorded car (0x55fe24's model, 0x477d90's pose) in view eax beside car
 * edx, the player's, as its ghost, unless it stands in the car; at the detail its distance
 * gives by the setting, with its own batch of models. */
void frontend::rendercars::replayPose(App* app, u32 view, u32 car)
{
    Arena arena(app);
    constexpr u32 kFromFixed = 0x540100;     // a double, 1/65536
    constexpr float kNearCar = 0.25f;  // [0x540108]; nearer the car than this and it stands in it
    constexpr double kNearAxis = 0.1;  // [0x540110]; and over its axes
    u32 fixedAxes[9] = {};                   // 9 fixed point, as recorded
    float axes[9] = {};
    float fromCamera[3] = {};
    u32 fixedPlace[3] = {};                  // 3 fixed point
    float place[3] = {};
    u32 list[2] = {};
    u32 lightOn = arena.dword(arena.dword(kRenderState) + 4);
    const u32 got = frontend::gamesession::playbackPose(app, fixedPlace, fixedAxes, port::frames::ticksBehind());
    if (got == 0)
        return;
    const u32 model = arena.dword(kReplayModel);
    if (model == 0 || s32(arena.dword(model + kModelParts)) <= 0)
        return;
    const double fromFixed = doubleOf(arena, kFromFixed);
    for (u32 i = 0; i < 9; ++i)
        axes[i] = float(fp::mul(double(s32(fixedAxes[i])), fromFixed));
    for (u32 i = 0; i < 3; ++i)
        place[i] = float(fp::mul(double(s32(fixedPlace[i])), fromFixed));

    // Hidden when it stands where the car does, turned as it is.
    const auto distance = [&](const float* from, const float* to) {
        return frontend::simopponents::host::quickDistanceOf(app, from, to);
    };
    const auto inGame = [&](u32 address) { return vertices::vec::floats(app, address); };
    if (isBelow(fp::compare(distance(inGame(car + kCarPlace), place), double(kNearCar)))
        && isBelow(fp::compare(distance(inGame(car + kCarAxes), axes), kNearAxis))
        && isBelow(fp::compare(distance(inGame(car + 0xcc), axes + 3), kNearAxis)))
    {
        const nfs::u16 fsw = fp::compare(distance(inGame(car + kCarForward), axes + 6), kNearAxis);
        if (isBelow(fsw))
            return;
    }
    const float away = float(distance(place, inGame(view + 8)));
    {
        const nfs::u16 fsw = fp::compare(-floatOf(arena, car + 0x11c), double(away));
        if (isAbove(fsw))
            return;
    }
    const u32 distances = gameSettings(arena).detailLevel << 4;
    {
        const nfs::u16 fsw = fp::compare(double(away), floatOf(arena, kDetailDistances + distances + 0xc));
        if (isAbove(fsw))
            return;
    }
    u32 detail = 0;
    if (isAbove(fp::compare(double(away), floatOf(arena, kDetailDistances + distances))))
        detail = 1;
    if (isAbove(fp::compare(double(away), floatOf(arena, kDetailDistances + distances + 4))))
        detail = 2;
    if (isAbove(fp::compare(double(away), floatOf(arena, kDetailDistances + distances + 8))))
        detail = 3;

    const vertices::ListedByParts byParts(app);
    frontend::renderobjects::objectsBegin(app);
    decompiled::sunLightingReset(app);
    frontend::renderobjects::modelSetShading(app, gameSettings(arena).carChromeAndShading() ? 1u : 0u);
    frontend::renderobjects::modelSetLight(app, kSun);
    // edx too, as the game's code hands it: 0x49d800 below reads it.
    frontend::renderobjects::modelSetColour(app, 0xffffffffu);
    render::glareColoursSet(app, 0x7f7f7f7f, 0xffffffff);
    frontend::renderobjects::modelSetAlphas(app, 0x8fu, 0x4fu);
    if (!gameSettings(arena).carChromeAndShading())
        lightOn = 0;
    else if (lightOn != 0)
    {
        vertices::vec::offset<false>(1, inGame(view + 8), place, fromCamera);
        frontend::renderobjects::modelSetEnvironment(app, fromCamera);
    }

    const auto part = [&](u32 which, u32 offset, u32 flag) {
        frontend::renderobjects::modelTransformPart(app, model, which, nullptr, inGame(model + offset), axes, place,
                                            inGame(view + 0x44), inGame(view + 0x38), flag);
    };
    switch (detail)
    {
    case 0:
        part(0, 0xfc, lightOn);
        part(1, 0x108, 0);
        part(2, 0x114, 0);
        part(3, 0x120, 0);
        part(4, 0x12c, 0);
        break;
    case 1:
        part(5, 0x138, lightOn);
        part(6, 0x144, 0);
        part(7, 0x150, 0);
        part(8, 0x15c, 0);
        part(9, 0x168, 0);
        break;
    case 2:
        part(0xa, 0x174, lightOn);
        break;
    default:
        part(0xb, 0x180, 0);
        break;
    }
    frontend::renderobjects::modelSetAlphas(app, 0xffu, 0x7fu);
    frontend::renderobjects::host::objectsEnd(app, list);
    if (arena.dword(kDriverOnCard) == 0)
        rendereffects::host::polygonsSorted(app, list, list[0]);
    vertices::vec::transform(1, place, inGame(view + 0x44), inGame(view + 0x38), place);
    const double depth = fp::sub(double(place[2]), floatOf(arena, kDepthBias));
    frontend::renderobjects::host::objectsDraw(app, view, list, bitsOf(float(depth)));
}

// ---------------------------------------------------------------------------
// One car
// ---------------------------------------------------------------------------

/* 0x4ba320: the state models draw in: the ambient by the setting, the sun, the outline's
 * colours ebx and edx, as the call hands it them (the car). */
nfs::u32 frontend::rendercars::carStates(App* app, u32 view, u32 car, u32 outline)
{
    static_cast<void>(view);   // in eax, not read
    Arena arena(app);
    frontend::renderobjects::modelSetShading(app, gameSettings(arena).carChromeAndShading() ? 1u : 0u);
    frontend::renderobjects::modelSetLight(app, kSun);
    // The game's code hands it the car in edx too, which it does not read: left there for the caller.
    return frontend::renderobjects::modelSetColour(app, outline);
}

/* 0x4ba350: the specular colours of car edx's paint, ebx, in view eax, and the light's flag
 * back: nothing when view is a mirror's (*eax 1) or the lights are off, and less the longer a
 * tunnel it is in. */
nfs::u32 frontend::rendercars::carShade(App* app, u32 view, u32 car, u32 paint)
{
    Arena arena(app);
    const auto over256 = [](u32 value) { return u32((s32(value) + (s32(value) < 0 ? 0xff : 0)) >> 8); };
    const auto over512 = [](u32 value) { return u32((s32(value) + (s32(value) < 0 ? 0x1ff : 0)) >> 9); };
    const auto cutByte = [](u32 value) -> u32 { return s32(value) < 0 ? 0u : s32(value) > 0xff ? 0xffu : value; };
    const auto cutBright = [](u32 value) -> u32 { return s32(value) < 0x7f ? 0x7fu : s32(value) > 0xff ? 0xffu : value; };
    u32 paintRgb[4] = {};                    // red, green, blue, in dwords
    u32 mixedHsv[4] = {};
    u32 paintHsv[4] = {};
    u32 hsvIn[4] = {};
    u32 mixedRgb[4] = {};                    // the ambient's, then with the paint's
    u32 rgbOut[4] = {};
    float fromLight[3] = {};
    const u32 segment = arena.dword(car + kCarSegment);
    const u32 place = car + kCarPlace;
    const u32 flag = arena.dword(arena.dword(kRenderState) + 4);
    if (arena.dword(view) == 1)
        return 0;
    if (!gameSettings(arena).carChromeAndShading())
        return 0;
    u32 specular = 0x100, ambientShare = 0x100;
    const auto inTunnel = [&](u32 at) {
        return trackdata::placeInTunnel(app, place, at) != 0;
    };
    if (inTunnel(segment))
    {
        u32 reach = 1;
        for (;;)
        {
            u32 ahead = segment + reach;
            const u32 count = arena.dword(kSegmentCount);
            if (s32(ahead) >= s32(count))
                ahead -= count;
            u32 behind = segment - reach;
            if (s32(behind) < 0)
                behind += arena.dword(kSegmentCount);
            if (!inTunnel(ahead) || !inTunnel(behind))
                break;
            if (++reach >= 8)
                break;
        }
        specular = 0x100 - (reach << 4);
        ambientShare = 0x100 - (reach << 5);
    }
    vertices::vec::offset<false>(1, vertices::vec::floats(app, view + 8), vertices::vec::floats(app, place), fromLight);
    frontend::renderobjects::modelSetEnvironment(app, fromLight);
    const u32 red = u32(s32(paint) >> 16) & 0xff, green = u32(s32(paint) >> 8) & 0xff, blue = paint & 0xff;
    paintRgb[0] = red;
    paintRgb[1] = green;
    paintRgb[2] = blue;
    load::host::colourToHsv(paintRgb, paintHsv);
    mixedRgb[0] = arena.byte(kAmbientBlue + 2);
    mixedRgb[1] = arena.byte(kAmbientBlue + 1);
    mixedRgb[2] = arena.byte(kAmbientBlue);
    if (inTunnel(segment))
    {
        const u32 paintShare = 0x100 - ambientShare;
        const auto mix = [&](u32 own, u32 ambient) {
            const u32 fromPaint = over256(own * paintShare);
            return over256(ambient * ambientShare) + fromPaint;
        };
        mixedRgb[0] = mix(red, mixedRgb[0]);
        mixedRgb[1] = mix(green, mixedRgb[1]);
        mixedRgb[2] = mix(blue, mixedRgb[2]);
    }
    load::host::colourToHsv(mixedRgb, mixedHsv);
    const u32 hue = mixedHsv[0], saturation = mixedHsv[1], value = mixedHsv[2];
    const u32 paintValue = paintHsv[2];
    const u32 wear = arena.dword(car + 0x8a8 + 8);
    hsvIn[0] = cutByte(hue);
    hsvIn[1] = cutByte(over256(saturation * 96));
    const u32 first = cutBright(over512(value * paintValue) + 0x80 - u32(s32(wear) >> 2));
    hsvIn[2] = first;
    load::host::hsvToColour(arena.app(), hsvIn, rgbOut);
    const u32 colourOne = ((first & 0xff) << 24) | ((rgbOut[0] & 0xff) << 16) | ((rgbOut[1] & 0xff) << 8)
                            | (rgbOut[2] & 0xff);
    hsvIn[0] = cutByte(hue);
    hsvIn[1] = cutByte(u32(s32(saturation) >> 1));
    const u32 second = cutBright(over512(value * paintValue) + 0x80);
    hsvIn[2] = second;
    load::host::hsvToColour(arena.app(), hsvIn, rgbOut);
    const u32 colourTwo = ((second & 0xff) << 24) | ((rgbOut[0] & 0xff) << 16) | ((rgbOut[1] & 0xff) << 8)
                            | (rgbOut[2] & 0xff);
    const u32 factor = specular << 8;
    const u32 scaledOne = scaledColour(colourOne, factor);
    const u32 scaledTwo = scaledColour(colourTwo, factor);
    render::glareColoursSet(app, scaledOne, scaledTwo);
    return flag;
}

/* 0x4ba810: car eax's colour, the average of the road's at its four wheels, the place's
 * own for those not on it. */
nfs::u32 frontend::rendercars::carAverageColour(App* app, u32 car)
{
    Arena arena(app);
    const u32 own = trackdata::placeColour(app, car + 0xc, 1u);
    const auto wheel = [&](u32 place) -> u32 {
        if (arena.dword(car + place + 0x14) == 0 || arena.dword(car + place + 0x18) == 0)
            return own;
        return trackdata::placeColour(app, car + place, 1u);
    };
    const u32 a = wheel(0x300);
    const u32 b = wheel(0x378);
    const u32 c = wheel(0x3f0);
    const u32 d = wheel(0x468);
    const auto average = [&](unsigned shift) {
        const u32 sum = ((a >> shift) & 0xff) + ((b >> shift) & 0xff) + ((c >> shift) & 0xff) + ((d >> shift) & 0xff);
        return u32(s32(sum) >> 2) & 0xff;
    };
    return 0xff000000 | (average(16) << 16) | (average(8) << 8) | average(0);
}

namespace
{

/* A car's axes to `matrix`, its place to `place`, for a part to draw it by: the
 * height raised by the float at `raise`, as each detail's own has. */
inline void carFrame(Arena& arena, u32 car, float* matrix, float* place, u32 raise)
{
    std::memcpy(matrix, &arena.app()->getMemory<float>(car + kCarAxes), 9 * sizeof(float));
    std::memcpy(place, &arena.app()->getMemory<float>(car + kCarPlace), 3 * sizeof(float));
    place[1] = float(fp::add(double(place[1]), floatOf(arena, raise)));
}

/* The game's memory at `address` as the floats of a matrix or a place. */
inline const float* inGame(Arena& arena, u32 address)
{
    return vertices::vec::floats(arena.app(), address);
}

/* The steps after a part's own in 0x49de20: a matrix and place, a second, and the flag. */
struct Steps
{
    const float* matrix;
    const float* place;
    const float* matrix2;
    const float* place2;
    u32 flag;
};

/* 0x49de20 of one part of the car's model, by its five more arguments: its depth back. */
double partDepth(Arena& arena, u32 model, u32 part, const float* turn, const float* partPlace, const Steps& more)
{
    const frontend::renderobjects::Nearest nearest = frontend::renderobjects::modelTransformPart(
        arena.app(), model, part, turn, partPlace, more.matrix, more.place, more.matrix2, more.place2,
        more.flag);
    return nearest.depth;
}

/* The whole car as one part of its model; its depth, what 0x4b8740 sizes by, kept. */
inline u32 drawWhole(Arena& arena, u32 model, u32 view, u32 part, u32 offset, const float* matrix, const float* place, u32 flag)
{
    return bitsOf(float(partDepth(arena, model, part, nullptr, inGame(arena, model + offset),
                                  { matrix, place, inGame(arena, view + 0x44), inGame(arena, view + 0x38), flag })));
}

}

/* 0x4ba960: a car at its least detail: its whole in one, and its lights. */
void frontend::rendercars::carFarthest(App* app, u32 car, u32 view)
{
    Arena arena(app);
    constexpr u32 kRaise = 0x540118;
    const u32 model = arena.dword(car + kCarModel);
    float matrix[9] = {};
    float place[3] = {};
    const u32 colour = trackdata::placeColour(app, car + 0xc, 1u);
    if (model == 0 || s32(arena.dword(model + kModelParts)) <= 0xb)
        return;
    carStates(app, view, car, colour);
    carFrame(arena, car, matrix, place, kRaise);
    const u32 size = drawWhole(arena, model, view, 0xb, 0x180, matrix, place, 0);
    carLights(app, view, car, matrix, place, size, colour);
}

/* 0x4baa50: a car far away: its whole, its lights and its shadow. */
void frontend::rendercars::carFar(App* app, u32 car, u32 view)
{
    Arena arena(app);
    constexpr u32 kRaise = 0x54011c;
    const u32 model = arena.dword(car + kCarModel);
    float matrix[9] = {};
    float place[3] = {};
    u32 colour = trackdata::placeColour(app, car + 0xc, 1u);
    if (model == 0 || s32(arena.dword(model + kModelParts)) <= 0xa)
        return;
    if (gameSettings(arena).night != 0)
        colour = render::nightColourOf(app, car, colour);
    const u32 shade = carShade(app, view, car, colour);
    carStates(app, view, car, colour);
    carFrame(arena, car, matrix, place, kRaise);
    const u32 size = drawWhole(arena, model, view, 0xa, 0x174, matrix, place, shade);
    carLights(app, view, car, matrix, place, size, colour);
    carShadow(app, car, view);
}

/* 0x4bab70: a car near: body, a police bar if it has one, four wheels each of its own
 * turn, then the lights by its lean, and the shadow. */
void frontend::rendercars::carNear(App* app, u32 car, u32 view)
{
    Arena arena(app);
    constexpr u32 kRaise = 0x540120;
    constexpr u32 kWheelsHidden = 0x99c;     // of a car: a bit for each wheel
    float axes[9] = {};
    float lean[9] = {};
    float wheel[9] = {};
    float bodyTurn[9] = {};
    float place[3] = {};
    const u32 model = arena.dword(car + kCarModel);
    u32 colour = carAverageColour(app, car);
    if (model == 0 || s32(arena.dword(model + kModelParts)) <= 5)
        return;
    if (gameSettings(arena).night != 0)
        colour = render::nightColourOf(app, car, colour);
    carStates(app, view, car, colour);
    const u32 shade = carShade(app, view, car, colour);
    carFrame(arena, car, axes, place, kRaise);
    bodyLean(app, car, lean, axes);
    const auto part = [&](u32 which, u32 offset, const float* turn, u32 flag) {
        return partDepth(arena, model, which, turn, inGame(arena, model + offset),
                         { axes, place, inGame(arena, view + 0x44), inGame(arena, view + 0x38), flag });
    };
    const u32 size = bitsOf(float(part(5, 0x138, lean, shade)));
    if (arena.dword(car + kCarLightsOn) != 0)
        part(0xc, 0x18c, lean, shade);
    frontWheelTurn(app, car, wheel, 0u);
    if ((arena.byte(car + kWheelsHidden) & 1) == 0)
        part(6, 0x144, wheel, 0);
    if ((arena.byte(car + kWheelsHidden) & 2) == 0)
        part(7, 0x150, wheel, 0);
    rearWheelTurn(app, car, wheel);
    if ((arena.byte(car + kWheelsHidden) & 8) == 0)
        part(8, 0x15c, wheel, 0);
    if ((arena.byte(car + kWheelsHidden) & 4) == 0)
        part(9, 0x168, wheel, 0);
    vertices::vec::multiply(lean, axes, bodyTurn);
    carLights(app, view, car, bodyTurn, place, size, colour);
    carShadow(app, car, view);
}

/* 0x4bb110: traffic's car at its nearest: one part, its lights and its shadow. */
void frontend::rendercars::carSimpleNear(App* app, u32 car, u32 view)
{
    Arena arena(app);
    constexpr u32 kRaise = 0x540128;
    const u32 model = arena.dword(car + kCarModel);
    float matrix[9] = {};
    float place[3] = {};
    const u32 colour = trackdata::placeColour(app, car + 0xc, 1u);
    if (model == 0 || s32(arena.dword(model + kModelParts)) <= 5)
        return;
    carStates(app, view, car, colour);
    carFrame(arena, car, matrix, place, kRaise);
    const u32 size = drawWhole(arena, model, view, 5, 0x180, matrix, place, 0);
    carLights(app, view, car, matrix, place, size, colour);
    carShadow(app, car, view);
}

/* 0x4bb4c0: car eax in view edx, in its own batch of models, the detail ebx brought down
 * to what its model has: a detail's draw for a full model, or the simple ones'. */
nfs::u32 frontend::rendercars::drawCar(App* app, u32 car, u32 view, u32 detail)
{
    Arena arena(app);
    u32 list[2] = {};
    const u32 model = arena.dword(car + kCarModel);
    const vertices::ListedByParts byParts(app);
    frontend::renderobjects::objectsBegin(app);
    decompiled::sunLightingReset(app);
    const auto hasParts = [&](s32 parts) { return model != 0 && s32(arena.dword(model + kModelParts)) > parts; };
    if (detail == 3 && !hasParts(0xb))
        detail = 2;
    if (detail == 2 && !hasParts(0xa))
        detail = 1;
    if (detail == 1 && !hasParts(5))
        detail = 0;
    if (detail <= 3)
    {
        if (hasParts(0xb))
        {
            // The full model's draw for the detail.
            switch (detail)
            {
            case 0:
                render::detailedCarLightsDrawn(app, car, view);
                break;
            case 1:
                rendercars::carNear(app, car, view);
                break;
            case 2:
                rendercars::carFar(app, car, view);
                break;
            default:
                rendercars::carFarthest(app, car, view);
                break;
            }
        }
        else if (detail == 3)
            carSimpleNear(app, car, view);
        else
        {
            render::mediumCarLightsDrawn(app, car, view);
        }
    }
    frontend::renderobjects::host::objectsEnd(app, list);
    if (arena.dword(kDriverOnCard) == 0)
        rendereffects::host::polygonsSorted(app, list, list[0]);
    const double depth = fp::sub(floatOf(arena, car + kCarDepth), floatOf(arena, kDepthBias));
    frontend::renderobjects::host::objectsDraw(app, view, list, bitsOf(float(depth)));
    return 0;
}

// ---------------------------------------------------------------------------
// All the cars
// ---------------------------------------------------------------------------

/* 0x4bba10: how much of the budget the cars' details use: 4 less the detail of each car drawn. */
nfs::u32 frontend::rendercars::detailInUse(App* app)
{
    Arena arena(app);
    u32 used = 0;
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarCount)); ++i)
    {
        const u32 detail = arena.dword(arena.dword(kCarTable + 4 * i) + kCarDetail);
        if (s32(detail) >= 0)
            used += 4 - detail;
    }
    return used;
}

/* 0x4bba50: the farthest car but the one numbered eax at detail edx brought to detail ebx;
 * 0 when there is none. */
nfs::u32 frontend::rendercars::lowerDetail(App* app, u32 keep, u32 detail, u32 lowered)
{
    Arena arena(app);
    u32 farthest = 0;
    s32 found = -1;
    u32 i = 0;
    for (; s32(i) < s32(arena.dword(kCarCount)); ++i)
    {
        const u32 car = arena.dword(kCarTable + 4 * i);
        if (i == keep)
            continue;
        if (!isAbove(fp::compare(floatOf(arena, car + kCarDepth), double(floatFrom(farthest)))))
            continue;
        if (arena.dword(car + kCarDetail) != detail)
            continue;
        farthest = arena.dword(car + kCarDepth);
        found = s32(i);
    }
    if (found < 0)
        return 0;
    arena.setDword(arena.dword(kCarTable + 4 * u32(found)) + kCarDetail, lowered);
    return 1;
}

/* 0x4bbad0: the cars' details cut to what the setting's budget allows, the `camera`'s own
 * car spared; with a car asking for the second view, every such car's by the setting. */
void frontend::rendercars::fitDetailBudget(App* app, u32 camera)
{
    Arena arena(app);
    constexpr u32 kWantsBothViews = 0x9a4;
    const u32 ownCar = carstate::carOfCamera(app, arena.dword(camera + 4));
    u32 own = u32(-1);  // kept when no car is the camera's
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarCount)); ++i)
    {
        const u32 car = arena.dword(kCarTable + 4 * i);
        if (carstate::carOfCamera(app, arena.dword(camera + 4)) == car)
            own = i;
    }
    for (;;)
    {
        const u32 setting = gameSettings(arena).detailLevel;
        const u32 used = detailInUse(app);
        if (s32(used) <= s32((setting < 4 ? s_detailBudget[setting] : 0u)))
            break;
        if (lowerDetail(app, own, 1u, 2u) != 0)
            continue;
        if (lowerDetail(app, own, 0u, 1u) == 0)
            break;
    }
    if (arena.dword(ownCar + kWantsBothViews) == 0)
        return;
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarCount)); ++i)
    {
        const u32 car = arena.dword(kCarTable + 4 * i);
        if (arena.dword(car + kWantsBothViews) != 0)
            arena.setDword(car + kCarDetail, gameSettings(arena).detailLevel != 0 ? 1 : 0);
    }
}

/* 0x4bbba0: every car in view eax: each one's detail by its distance (0x4bb5d0), fitted
 * to the budget, what goes with each, each drawn when it shows, a car of half the frames every
 * other frame; the replay's pose, the particles; and the frame noted as the one wheels moved on. */
nfs::u32 frontend::rendercars::cars(App* app, u32 view)
{
    Arena arena(app);
    constexpr u32 kEveryOtherFrame = 0x7d36a0;
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarCount)); ++i)
    {
        const u32 car = arena.dword(kCarTable + 4 * i);
        arena.setDword(car + kCarDepth, 0);
        arena.setDword(car + kCarDetail, vertices::carDetailOf(app, view, car, car + kCarDepth));
    }
    fitDetailBudget(app, view);
    for (u32 i = 0; s32(i) < s32(arena.dword(kCarCount)); ++i)
    {
        const u32 car = arena.dword(kCarTable + 4 * i);
        const u32 detail = arena.dword(car + kCarDetail);
        if (s32(detail) <= -1)
            continue;
        if (arena.dword(car + 0x8e4) != 0 && arena.dword(car + 0x8e8) != 0)
        {
            render::carLightsDrawn(app, car, view);
        }
        if (arena.byte(car + 0x89) == 0 || arena.byte(car + 0x88) != 0)
            continue;
        if (arena.dword(car + 0x174) != 0)
        {
            if (arena.dword(kFrameCount) != arena.dword(car + 0x8c0))
                arena.setDword(car + 0x8bc, arena.dword(car + 0x8bc) + 1);
            arena.setDword(car + 0x8c0, arena.dword(kFrameCount));
            if ((arena.byte(car + 0x8bc) & 1) != 0 && arena.dword(kEveryOtherFrame) == 0)
                continue;
        }
        drawCar(app, car, view, detail);
    }
    if (arena.dword(kReplayShowing) == 1)
        replayPose(app, view, arena.dword(kPlayerCars + 4 * gameSettings(arena).localPlayer));
    rendereffects::blinkingQuads(app, view);
    const u32 now = arena.dword(kFrameCount);
    arena.setDword(kWheelStamp, now);
    return now;
}

// ---------------------------------------------------------------------------
// The frame's arena and its lists
// ---------------------------------------------------------------------------

/* 0x4bbd70: the arena back to its start, as a pass begins -- the lists that lie in it drawn first. */
nfs::u32 frontend::rendercars::arenaRewind(App* app)
{
    port::lists::finish();
    arenaReset(app);
    Arena arena(app);
    const u32 start = arena.dword(kArena);
    arena.setDword(kArenaNext, start);
    return start;
}

/* 0x4bbd80: the arena made, its next byte aligned to 32, 100 bytes of its size kept back. */
void frontend::rendercars::arenaCreate(App* app)
{
    Arena arena(app);
    const u32 block = render::transformBufferAllocated(app, kArenaSize);
    arena.setDword(kArena, block);
    const u32 next = block + 0x1f;
    arena.setDword(kArenaNext, next);
    const std::uint8_t aligned = arena.byte(kArenaNext) & 0xe0;
    arena.setDword(kArenaSize, arena.dword(kArenaSize) - 0x64);
    arena.setByte(kArenaNext, aligned);
}

/* 0x4bbdc0: the arena freed. */
nfs::u32 frontend::rendercars::arenaFree(App* app)
{
    Arena arena(app);
    const u32 freed = freeBlock(app, arena.dword(kArena));
    arena.setDword(kArena, 0);  // the edx the freeing is handed and leaves
    return freed;
}

/* 0x4bbde0: edx bytes of the arena to *eax, the next aligned to 32; 1, or 0 and the log's
 * line when it has run out. */
nfs::u32 frontend::rendercars::arenaTake(App* app, u32 slot, u32 bytes)
{
    return host::arenaTake(app, &app->getMemory<u32>(slot), bytes);
}

/* arenaTake with the slot where the caller holds it. */
nfs::u32 frontend::rendercars::host::arenaTake(App* app, u32* slot, u32 bytes)
{
    Arena arena(app);
    constexpr u32 kOutOfArena = 0x540148;    // "Render_GetTm() raM out of raN\n"
    const u32 taken = arena.dword(kArenaNext);
    *slot = taken;
    const u32 past = taken + bytes;
    arena.setDword(kArenaNext, past + 0x1f);
    arena.setByte(kArenaNext, arena.byte(kArenaNext) & 0xe0);
    const u32 used = arena.dword(kArenaNext) - arena.dword(kArena);
    if (s32(used) <= s32(arena.dword(kArenaSize)))
        return 1;
    ea::error(arena.app(), kOutOfArena, arena::Words({}));
    return 0;
}

/* 0x4bbe40: where the arena is now, to *eax; 1, or 0 when it has run out. */
nfs::u32 frontend::rendercars::arenaHere(App* app, u32 slot)
{
    return host::arenaHere(app, &app->getMemory<u32>(slot));
}

/* arenaHere with the slot where the caller holds it. */
nfs::u32 frontend::rendercars::host::arenaHere(App* app, u32* slot)
{
    Arena arena(app);
    const u32 here = arena.dword(kArenaNext);
    *slot = here;
    const u32 start = arena.dword(kArena);
    return s32(here - start) <= s32(arena.dword(kArenaSize)) ? 1 : 0;
}

/* A list is two dwords in the caller's frame: its first record and its last.  These leave esi
 * past their own frame's copy, as their movsd does. */

/* 0x4bbe70: *esi an empty list; esi its own address in eax. */
nfs::u32 frontend::rendercars::emptyList(App* app, u32 list)
{
    host::emptyList(&app->getMemory<u32>(list));
    return list;
}

/* emptyList with the list's two dwords where the caller holds them. */
void frontend::rendercars::host::emptyList(u32* list)
{
    list[0] = 0;
    list[1] = 0;
}

/* 0x4bbe90: *esi the list of the one record eax, 0 for none. */
nfs::u32 frontend::rendercars::listOfOne(App* app, u32 record, u32 list)
{
    host::listOfOne(app, record, &app->getMemory<u32>(list));
    return list;
}

/* listOfOne with the list's two dwords where the caller holds them. */
void frontend::rendercars::host::listOfOne(App* app, u32 record, u32* list)
{
    if (record != 0)
        app->getMemory<u32>(record) = 0;
    list[0] = record;
    list[1] = record;
}

/* 0x4bbec0: *esi the two lists on the stack joined, an empty one giving the other. */
nfs::u32 frontend::rendercars::joinLists(App* app, u32 list, u32 firstHead, u32 firstTail, u32 secondHead, u32 secondTail)
{
    host::joinLists(app, &app->getMemory<u32>(list), firstHead, firstTail, secondHead, secondTail);
    return list;
}

/* joinLists with the joined list's two dwords where the caller holds them; the records stay the
 * arena's, the first list's last pointed at the second's first. */
void frontend::rendercars::host::joinLists(App* app, u32* list, u32 firstHead, u32 firstTail, u32 secondHead,
                                      u32 secondTail)
{
    u32 head = secondHead, tail = secondTail;
    if (firstHead != 0)
    {
        head = firstHead;
        tail = firstTail;
        if (secondHead != 0)
        {
            app->getMemory<u32>(firstTail) = secondHead;
            tail = secondTail;
        }
    }
    list[0] = head;
    list[1] = tail;
}

/* 0x4bbf20: the open list empty. */
nfs::u32 frontend::rendercars::openListStart(App* app)
{
    Arena arena(app);
    arena.setDword(kOpenListTail, 0);
    arena.setDword(kOpenListHead, 0);
    return 0;  // nothing: the thunk leaves eax as it came
}

/* 0x4bbf40: the list on the stack put on the end of the open one. */
nfs::u32 frontend::rendercars::openListAppend(App* app, u32 head, u32 tail)
{
    Arena arena(app);
    if (head == 0 || tail == 0)
        return 0;
    if (arena.dword(kOpenListHead) == 0)
        arena.setDword(kOpenListHead, head);
    else
        arena.setDword(arena.dword(kOpenListTail), head);
    arena.setDword(kOpenListTail, tail);
    return tail;
}

/* 0x4bbf80: edx bytes of the arena to *eax, on the end of the open list; 1, or 0 when the
 * arena has run out. */
nfs::u32 frontend::rendercars::openListTake(App* app, u32 slot, u32 bytes)
{
    return host::openListTake(app, &app->getMemory<u32>(slot), bytes);
}

/* openListTake with the slot where the caller holds it. */
nfs::u32 frontend::rendercars::host::openListTake(App* app, u32* slot, u32 bytes)
{
    Arena arena(app);
    if (host::arenaTake(app, slot, bytes) == 0)
        return 0;
    if (arena.dword(kOpenListHead) == 0)
        arena.setDword(kOpenListHead, *slot);
    else
    {
        const u32 tail = arena.dword(kOpenListTail);
        arena.setDword(tail, *slot);
    }
    arena.setDword(kOpenListTail, *slot);
    return 1;
}

/* 0x4bbfc0: the open list closed, to *esi. */
nfs::u32 frontend::rendercars::openListClose(App* app, u32 list)
{
    host::openListClose(app, &app->getMemory<u32>(list));
    return list;
}

/* openListClose with the list's two dwords where the caller holds them. */
void frontend::rendercars::host::openListClose(App* app, u32* list)
{
    const u32 head = app->getMemory<u32>(kOpenListHead), tail = app->getMemory<u32>(kOpenListTail);
    if (tail != 0)
        app->getMemory<u32>(tail) = 0;
    list[0] = head;
    list[1] = tail;
}

/* 0x4bc000: the vertices of mesh eax flushed and listed, the list to *esi. */
void frontend::rendercars::flushAndList(App* app, u32 mesh, u32 out)
{
    host::flushAndList(app, mesh, &app->getMemory<u32>(out));
}

/* flushAndList with the list's two dwords where the caller holds them. */
void frontend::rendercars::host::flushAndList(App* app, u32 mesh, u32* out)
{
    u32 list[2] = {};
    // The flush reads the mesh it came with (eax at the call) as deep: non-zero, the far buckets too, where the
    // trees and fences are.
    vertices::gatherBuckets(app, mesh, list);
    frontend::rendereffects::clearBuckets(app, mesh);
    out[0] = list[0];
    out[1] = list[1];
}

/* 0x4bc030: the list edx drawn by 0x4349d0 in view eax, and left empty. */
void frontend::rendercars::drawListPlain(App* app, u32 view, u32 list)
{
    host::drawListPlain(app, view, &app->getMemory<u32>(list));
}

/* drawListPlain with the list's two dwords where the caller holds them. */
void frontend::rendercars::host::drawListPlain(App* app, u32 view, u32* list)
{
    collide::listDrawnMirrored(app, view, list[0]);
    emptyList(list);
}

/* 0x4bc060: the list edx drawn in view eax, by the card's driver at the depth on the stack,
 * and left empty. */
void frontend::rendercars::drawListAt(App* app, u32 view, u32 list, u32 depth)
{
    host::drawListAt(app, view, &app->getMemory<u32>(list), depth);
}

/* drawListAt with the list's two dwords where the caller holds them. */
void frontend::rendercars::host::drawListAt(App* app, u32 view, u32* list, u32 depth)
{
    if (app->getMemory<u32>(kDriverOnCard) == 0)
        vertices::bucketsDepthedInto(app, list[0], depth);
    else
        collide::listDrawnMirrored(app, view, list[0]);
    emptyList(list);
}

/* 0x4bc0b0: the list edx drawn in view eax, by the card's driver as a list of the depth on
 * the stack, and left empty. */
void frontend::rendercars::host::drawListMirrored(App* app, u32 view, u32* list, u32 depth)
{
    if (app->getMemory<u32>(kDriverOnCard) == 0)
        rendereffects::depthBucketAppend(app, view, list[0], list[1], depth);
    else
        collide::listDrawnMirrored(app, view, list[0]);
    emptyList(list);
}

// ---------------------------------------------------------------------------
// The projection
// ---------------------------------------------------------------------------

namespace
{

constexpr u32 kVertexCacheCount = 0xc8;

/* The clip's edges as the clippers read them, and their vertices marked unused: `edges` the left, top, right,
 * bottom, near and far. */
void clipEdgesSet(nfs::App* app, const u32* edges)
{
    Arena arena(app);
    constexpr u32 kVertexCacheUsed = 0x7cf4c4;
    arena.setDword(0x7d34f4, edges[0]);
    arena.setDword(0x7d34ec, edges[2]);
    arena.setDword(0x7d34e0, edges[1]);
    arena.setDword(0x7d34dc, edges[3]);
    arena.setDword(0x7d34e8, edges[5]);
    arena.setDword(0x7d34f0, edges[4]);
    arena.setDword(0x7d34e4, 0x3f800000);
    arena.setDword(0x7d34d8, edges[5]);
    for (u32 i = 0; i < kVertexCacheCount; ++i)
        arena.setDword(kVertexCacheUsed + (i << 5), 0);
}

}  // namespace

/* 0x4bf1b0: the numbers of the clip: the view's left, top, right and bottom, then its two
 * on the stack, near and far; and every vertex of the cache marked unused.  Twice, as the code keeps them: for
 * what gives a corner its clip code, now, and for the clippers, which draw, in its place among the lists still
 * to be drawn (port_lists.h). */
nfs::u32 frontend::rendercars::setClipBounds(App* app, u32 left, u32 top, u32 right, u32 bottom, u32 nearest, u32 farthest)
{
    Arena arena(app);
    const u32 edges[6] = { left, top, right, bottom, nearest, farthest };
    if (port::lists::behind())
        port::lists::post(app, clipEdgesSet, {left, top, right, bottom, nearest, farthest});
    else
        clipEdgesSet(app, edges);
    arena.setDword(0x7d34fc, left);
    arena.setDword(0x7d350c, right);
    arena.setDword(0x7d3504, top);
    arena.setDword(0x7d3500, bottom);
    arena.setDword(0x7d34f8, nearest);
    return kVertexCacheCount;
}

/* 0x4bf260: the projection's scale and centre: the window's corner and size on the stack, the
 * fields of view next (0 for none, then the size itself), mirrored when the last is set. */
void frontend::rendercars::setProjection(App* app, u32 cornerXBits, u32 cornerYBits, u32 widthBits,
                                          u32 heightBits, u32 fovX, u32 fovY, u32 mirrored)
{
    Arena arena(app);
    constexpr u32 kHalfFloat = 0x5401c0;
    constexpr float kDegrees = 0.01745328f;  // [0x5401c4]; to radians, by half: a float
    const double half = floatOf(arena, kHalfFloat);
    const double width = double(floatFrom(widthBits)), height = double(floatFrom(heightBits));
    const double halfWidth = fp::mul(width, half);
    const double halfHeight = fp::mul(half, height);
    arena.setDword(kScaleX, widthBits);
    arena.setFloat(kHalfWidth, float(halfWidth));
    arena.setFloat(kHalfHeight, float(halfHeight));
    arena.setFloat(kCentreX, float(fp::add(floatOf(arena, kHalfWidth), double(floatFrom(cornerXBits)))));
    arena.setFloat(kCentreY, float(fp::add(halfHeight, double(floatFrom(cornerYBits)))));
    double scaleY;
    if ((fovX & 0x7fffffff) == 0)
        scaleY = fp::mul(height, fp::div(width, height));
    else
    {
        const double degrees = double(kDegrees);
        const float halfAngle = float(fp::mul(double(floatFrom(fovX)), degrees));
        double scaleX;
        if ((fovY & 0x7fffffff) == 0)
        {
            const double inverse = fp::div(1.0, fp::tan(double(halfAngle)));
            const double aspect = fp::mul(height, fp::div(width, height));
            scaleX = fp::mul(width, inverse);
            scaleY = fp::mul(inverse, aspect);
        }
        else
        {
            const double tangentX = fp::tan(double(halfAngle));
            const double tangentY = fp::tan(fp::mul(double(floatFrom(fovY)), degrees));
            scaleX = fp::div(width, tangentX);
            scaleY = fp::div(height, tangentY);
        }
        arena.setFloat(kScaleX, float(scaleX));
    }
    arena.setFloat(kScaleY, float(scaleY));
    const std::uint8_t flipped = arena.byte(kScaleY + 3) ^ 0x80;
    const double finalX = fp::mul(floatOf(arena, kScaleX), half);
    arena.setByte(kScaleY + 3, flipped);
    const double finalY = fp::mul(half, floatOf(arena, kScaleY));
    arena.setFloat(kScaleX, float(finalX));
    arena.setFloat(kScaleY, float(finalY));
    if (mirrored != 0)
        arena.setByte(kScaleX + 3, arena.byte(kScaleX + 3) ^ 0x80);
}

/* 0x4bf370: eax points at edx, 12 bytes each, projected to the vertices at ebx, 32 bytes each:
 * x and y on the screen, z, its reciprocal, the clip code.  A depth of 0 is kept from dividing.
 * The last point takes the reciprocal of the one before it: the look ahead stops one short. */
nfs::u32 frontend::rendercars::projectPoints(App* app, u32 count, u32 points, u32 vertices)
{
    if (s32(count) <= 0)
        return count;
    host::projectPoints(app, count, &app->getMemory<float>(points), &app->getMemory<u32>(vertices));
    return points + count * 0xc;  // past the last point, where the code leaves eax
}

/* projectPoints with the points (three floats each, a depth of 0 written back as the smallest) and
 * the vertices (eight dwords each) where the caller holds them; the projection's numbers the game's. */
void frontend::rendercars::host::projectPoints(App* app, u32 count, float* points, u32* vertices)
{
    if (s32(count) <= 0)
        return;
    float* point = points;
    u32* vertex = vertices;
    if ((dwordOf(point + 2) & 0x7fffffff) == 0)
        putDword(point + 2, kSmallestDepth);
    const double scaleX = floatOf(app, kScaleX), scaleY = floatOf(app, kScaleY);
    const double centreX = floatOf(app, kCentreX), centreY = floatOf(app, kCentreY);
    const ClipBounds bounds = clipBounds(app);
    u32 inverse = bitsOf(float(fp::div(1.0, double(point[2]))));
    for (u32 left = count; left != 0; --left)
    {
        const u32 own = inverse;
        const double inverseValue = double(floatFrom(own));
        const double perX = fp::mul(scaleX, inverseValue);
        const double perY = fp::mul(scaleY, inverseValue);
        const double y = fp::mul(perY, double(point[1]));
        const double x = fp::mul(perX, double(point[0]));
        const u32 screenX = bitsOf(float(fp::add(x, centreX)));
        const u32 screenY = bitsOf(float(fp::add(y, centreY)));
        vertex[3] = own;
        vertex[0] = screenX;
        vertex[2] = dwordOf(point + 2);
        vertex[1] = screenY;
        if (s32(left - 2) > 0)
        {
            if ((dwordOf(point + 5) & 0x7fffffff) == 0)
                putDword(point + 5, kSmallestDepth);
            inverse = bitsOf(float(fp::div(1.0, double(point[5]))));
        }
        reinterpret_cast<std::uint8_t*>(vertex)[0x14] = clipCode(bounds, s32(own), s32(screenY), s32(screenX));
        point += 3;
        vertex += 8;
    }
}

}
