#include "native_frontend_simeffects.h"
#include "port_snd.h"
#include "port_sound_calls.h"
#include "native_game.h"
#include "native_load_cardb.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_fx.h"
#include "native_frontend_hudrecords.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_menustart.h"
#include "native_frontend_pause.h"
#include "native_frontend_rendersky.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_graphics.h"
#include "native_load_track.h"
#include "native_vertices.h"
#include "os_files.h"
#include "native_render.h"
#include <nfs3hp.h>
#include <game_float.h>
#include <cstdint>
#include <cstring>
#include <string>

#include "race_float.h"

/* What a race's effects are made from, and a few small pieces that sat among them,
 * decompiled:
 *
 *   particles      smoke, dust, spray and sparks, 600 of 128 bytes at 0x7ddfd0, by a
 *                  table of 14 kinds at 0x560b64: the slot a new one takes
 *                  (0x4ca4b0) and the spawn (0x4ca850); those a dying one hands on
 *                  (0x4cab60), the sparks of a hit (0x4cac20), a crash's puff
 *                  (0x4cae00), the sparkle of a car put back (0x4caea0) and a
 *                  wheel's dust (0x4cb010);
 *   drops          what lands on a player's view, 200 of 64 bytes a player at 0x7f0bd0
 *                  (0x4ca500);
 *   strips         the eight flat quads laid across the road at 0x7dd850 (+0x4c the tick
 *                  each comes on), and which of a car's wheels are over one (0x4ca160):
 *                  the wheel hits a car keeps at +0x99c, by all appearances the cops'
 *                  spike strips;
 *   skid marks     the block of strips taken and given back (0x4c70f0, 0x4c7150,
 *                  0x4c7130), a segment written (0x4c6c70), the marks of the wheels
 *                  at 0x8b7ba0 cleared and cut (0x4dbbc0, 0x4dbba0, 0x4db860);
 *   a race's       what is reset as it starts and given back as it ends (0x4bc8b0,
 *   beginning      0x4bc950, with 0x4c7b20, 0x4d5730 and 0x4dbbe0, which do
 *   and end        nothing), the pieces of a track loaded with the loading bar
 *                  (0x4dbbf0);
 *   the fog        its colour and distance where the camera is, from the zones at
 *                  [0x55d278] (0x478e10);
 *   the views      all the race's view rectangles grown or shrunk (0x4be970, 0x4bea40);
 *   a quick        the table of inverse roots at 0x79f364 (0x496310) and a vector
 *   normal         scaled by it, one Newton step (0x497500);
 *   leftovers      the folders named P and three digits under the cars' folder removed
 *                  (0x43bcf0).
 *
 * These take the race's random numbers and are drawn on a replay, so every sum is the
 * x87's in the original's order: each fp:: call is an instruction's, its operands in the
 * order the game's code has them, a value that went through a float in memory goes
 * through a float here.  All the game's state stays in arena memory.  What is handed to
 * the game by address lives in the frame, where the game's function had it. */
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
using fx::Arith;
using Float = nfs::Extended;
using nfs::u16;
using nfs::u32;
using nfs::s32;

// ---------------------------------------------------------------------------
// The x87 as these functions read it
// ---------------------------------------------------------------------------

/* What a jump after fcom; fnstsw ax; sahf sees of fp::compare's word. */
bool jumpsAbove(u16 status) { return (status & 0x4100) == 0; }  // ja, not jbe; false unordered
bool jumpsBelow(u16 status) { return (status & 0x0100) != 0; }  // jb, not jae; true unordered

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

/* A float's sign changed in its top byte, as 0x4ca160 does it. */
float signFlipped(float value) { return floatOf(bitsOf(value) ^ 0x80000000u); }

/* A double of the game's constants, as fld and fmul qword read it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

/* fld dword */
Float floatFrom(const Arena& arena, u32 address) { return Float(arena.floatAt(address)); }

/* Whether a float is either zero, by its bits, as `test x, 0x7fffffff` asks. */
bool isZero(u32 bits) { return (bits & 0x7fffffffu) == 0; }

/* The original's own absolute value, inline at each use: fldz; fcomp x, and the sign
 * changed only below 0, so that -0 stays -0 and a NaN stays as it is. */
float absolute(float value)
{
    return jumpsAbove(fp::compare(0.0, Float(value))) ? float(-Float(value)) : value;
}

// ---------------------------------------------------------------------------
// The game's data
// ---------------------------------------------------------------------------

constexpr u32 kClock = 0x7d3684;             // the race's ticks
constexpr u32 kDriverFlags = 0x7a3a58;       // a byte: 1 << the driver's type
constexpr std::uint8_t kSoftwareDrivers = 0x06;

// A kind of particle: 128 bytes at 0x560b64, 14 of them.
constexpr u32 kKinds = 0x560b64;
constexpr u32 kKindCount = 0x00;             // how many a spawn makes
constexpr u32 kKindLife = 0x04;
constexpr u32 kKindEvery = 0x08;             // spawned on every (this + 1)th tick of two
constexpr u32 kKindFullSpeed = 0x0c;         // float: the speed its scale is 1 at
constexpr u32 kKindSpread = 0x10;            // three floats: its speed each way
constexpr u32 kKindJitter = 0x1c;            // float: how much of the spread is chance
constexpr u32 kKindSwirl = 0x20;
constexpr u32 kKindSwirlRate = 0x24;         // float
constexpr u32 kKindSwirlFade = 0x28;         // float
constexpr u32 kKindSpin = 0x30;              // float
constexpr u32 kKindBackSpeed = 0x34;         // float: how fast along the third vector
constexpr u32 kKindSize = 0x40;              // float
constexpr u32 kKindGrowth = 0x44;            // float
constexpr u32 kKindSizeJitter = 0x48;        // float
constexpr u32 kKindColour = 0x4c;
constexpr u32 kKindColourJitter = 0x54;      // four bytes
constexpr u32 kKindFlags = 0x5c;             // a byte
constexpr u32 kKindDrops = 0x64;             // how many drops a spawn makes, if any
constexpr u32 kKindDropLife = 0x68;
constexpr u32 kKindDropFlags = 0x6c;
constexpr u32 kKindDropSize = 0x70;          // float
constexpr u32 kKindDropJitter = 0x74;        // float
constexpr u32 kKindDropColour = 0x78;
constexpr u32 kKindDropChance = 0x7c;        // float: the share of spawns that land, 0 for all

constexpr u32 kKindNone = 0;
constexpr u32 kKindSparks = 3;
constexpr u32 kKindWithJolt = 4;             // its drops tell 0x415010
constexpr u32 kKindDrip = 0xa;               // none on the software drivers; its drop runs kind 11's off
constexpr u32 kKindRunOff = 0xb;
constexpr u32 kKindNoExtra = 0xc;

u32 kindAt(u32 kind) { return kKinds + (kind << 7); }

// A particle: 128 bytes at 0x7ddfd0, 600 of them.
constexpr u32 kParticles = 0x7ddfd0;
constexpr u32 kParticleCount = 600;
constexpr u32 kParticleLife = 0x00;
constexpr u32 kParticleKind = 0x04;
constexpr u32 kParticleLifeAtStart = 0x08;
constexpr u32 kParticlePosition = 0x0c;
constexpr u32 kParticleVelocity = 0x18;
constexpr u32 kParticleSize = 0x24;
constexpr u32 kParticleSizeAtStart = 0x28;
constexpr u32 kParticleGrowth = 0x2c;
constexpr u32 kParticleAngle = 0x30;
constexpr u32 kParticleSpin = 0x34;
constexpr u32 kParticleCosine = 0x38;
constexpr u32 kParticleSine = 0x3c;
constexpr u32 kParticleChance = 0x40;
constexpr u32 kParticleSwirl = 0x44;
constexpr u32 kParticleSwirlRate = 0x48;
constexpr u32 kParticleSwirlFade = 0x4c;
constexpr u32 kParticleTexture = 0x50;
constexpr u32 kParticleColour = 0x54;
constexpr u32 kParticleFade = 0x78;          // four bytes
constexpr u32 kParticleFlags = 0x7c;         // a byte
constexpr u32 kParticleMinor = 0x7d;         // a byte: dropped when effects are low
constexpr u32 kParticleSpawns = 0x7e;        // a byte: how many it hands on as it dies

constexpr u32 kParticleTextures = 0x7ddd68;  // 0x2c bytes a kind
constexpr u32 kDropTextures = 0x7ddb00;      // 0x2c bytes a kind
constexpr u32 kKindTextureBytes = 0x2c;

// The drops on a player's view: 200 of 64 bytes at 0x7f0bd0, 0x3200 bytes a player.
constexpr u32 kDrops = 0x7f0bd0;
constexpr u32 kDropsPerPlayer = 0x3200;
constexpr u32 kDropCount = 200;
constexpr u32 kDropLife = 0x00;
constexpr u32 kDropKind = 0x04;
constexpr u32 kDropCorners = 0x08;           // eight floats
constexpr u32 kDropColour = 0x28;
constexpr u32 kDropFlags = 0x2c;
constexpr u32 kDropTexture = 0x30;
constexpr u32 kDropX = 0x34, kDropY = 0x38;  // floats: its centre
constexpr u32 kDropSize = 0x3c;              // float
constexpr u32 kViewCovered = 0x79c4a0;       // by player: nothing lands on it while set

// A car.
constexpr u32 kCarNode = 0x1c;
constexpr u32 kCarPosition = 0x98;
constexpr u32 kCarVelocity = 0xa4;           // three floats
constexpr u32 kCarSpeed = 0xb8;              // float
constexpr u32 kCarMatrix = 0xc0;
constexpr u32 kCarWheels = 0x304;            // their points, three 16.16 each, kCarWheelBytes apart
constexpr u32 kCarWheelBytes = 0x78;
constexpr u32 kCarBackWheelsExtra = 0x594;   // nonzero: wheels 2 and 3 throw more

// ---------------------------------------------------------------------------
// The folders
// ---------------------------------------------------------------------------

constexpr u32 kCarsFolder = 0x7a28b4;
constexpr u32 kCharacterKinds = 0x564ef0;    // by the character + 1, as the runtime has it
constexpr std::uint8_t kDigit = 0x20;

bool isDigit(const Arena& arena, u32 at)
{
    return (arena.byte(kCharacterKinds + ((arena.byte(at) + 1) & 0xff)) & kDigit) != 0;
}

/* A host path ended with a backslash as load::slashAdded ends one (port::menus' 0x4529a0): the
 * game's "\" at 0x539600 after it, unless its last character is one. */
void backslashEnded(nfs::App* app, std::string& path)
{
    if (path.empty() || path.back() != '\\')
        path += arena::text(app, 0x539600);
}

}  // namespace

namespace
{

/* Whether `name` is a folder 0.88 and before left: a small p and three digits or more, nothing else. */
bool leftByOldPort(const char* name)
{
    return name[0] == 'p' && std::strlen(name) >= 4 && std::strspn(name + 1, "0123456789") == std::strlen(name + 1);
}

}  // namespace

/* 0x43bcf0: every folder under the cars' folder named P and three digits, removed, each path
 * made on the host.  What is left in eax is the last answer, which is 0.  The port's own: until 0.88 the
 * port made these with a small p, without end when a car came over the network; those go too, but only
 * empty ones, as a car of the player's own may be called so ("p911"). */
nfs::u32 frontend::simeffects::removeNumberedFolders(App* app)
{
    Arena arena(app);
    u32 name = load::firstSubfolderIn(app, kCarsFolder);
    while (name != 0)
    {
        if (arena.byte(name) == 'P' && isDigit(arena, name + 1) && isDigit(arena, name + 2) && isDigit(arena, name + 3))
        {
            std::string path = arena::text(app, kCarsFolder);
            backslashEnded(app, path);
            path += arena::text(app, name);
            load::host::folderRemoved(app, path.c_str());
        }
        else if (leftByOldPort(arena::text(app, name)))
        {
            std::string path = arena::text(app, kCarsFolder);
            backslashEnded(app, path);
            path += arena::text(app, name);
            os::files::removeDirectory(path.c_str());
        }
        name = load::nextSubfolderFound(app);
    }
    return name;
}

namespace
{

// ---------------------------------------------------------------------------
// The fog
// ---------------------------------------------------------------------------

constexpr u32 kFogBlue = 0x55d26c, kFogGreen = 0x55d26d, kFogRed = 0x55d26e;  // bytes: with no zone
constexpr u32 kFogDistance = 0x55d270;
constexpr u32 kFogZoneCount = 0x55d274;
constexpr u32 kFogZones = 0x55d278;
constexpr u32 kFogZoneBytes = 0x24;
// A zone: at its first node, its middle and its last, the colour (blue, green, red, a byte
// spare) and the distance, and the three nodes.
constexpr u32 kZoneStartColour = 0x00, kZoneMiddleColour = 0x04, kZoneEndColour = 0x08;
constexpr u32 kZoneStartDistance = 0x0c, kZoneMiddleDistance = 0x10, kZoneEndDistance = 0x14;
constexpr u32 kZoneFirstNode = 0x18, kZoneMiddleNode = 0x1c, kZoneLastNode = 0x20;

constexpr u32 opaque(u32 red, u32 green, u32 blue)
{
    return (red << 16) | 0xff000000u | (green << 8) | blue;
}

/* A zone's colour and distance at a share of the way from its middle towards one end; they
 * go out rounded towards zero, as __CHP leaves them. */
void fogBetween(Arena& arena, u32 zone, u32 otherColour, u32 otherDistance, const Float& share, u32* colourOut,
                u32* distanceOut)
{
    Arith x87(arena);
    const float stored = float(share);
    const Float rest = fp::sub(1.0, share);
    const auto channel = [&](u32 at) { return Float(s32(arena.byte(at))); };
    const Float red = fp::add(fp::mul(channel(zone + kZoneMiddleColour + 2), rest), fp::mul(channel(zone + otherColour + 2), Float(stored)));
    const Float green = fp::add(fp::mul(channel(zone + kZoneMiddleColour + 1), rest), fp::mul(channel(zone + otherColour + 1), Float(stored)));
    const Float blue = fp::add(fp::mul(channel(zone + kZoneMiddleColour), rest), fp::mul(channel(zone + otherColour), Float(stored)));
    const Float distance = fp::add(fp::mul(rest, Float(s32(arena.dword(zone + kZoneMiddleDistance)))),
                                   fp::mul(Float(s32(arena.dword(zone + otherDistance))), Float(stored)));
    const u32 redNow = u32(x87.truncated(double(red)));
    const u32 greenNow = u32(x87.truncated(double(green)));
    const u32 blueNow = u32(x87.truncated(double(blue)));
    const u32 distanceNow = u32(x87.truncated(double(distance)));
    const u32 colour = opaque(redNow, greenNow, blueNow);
    *colourOut = colour;
    *distanceOut = distanceNow;
}

}  // namespace

/* 0x478e10: the fog's colour and distance where the view's camera is, to *colourOut and
 * *distanceOut.  With no zone there the track's own; in one, blended from its middle
 * towards the end the node is on. */
void frontend::simeffects::fogAtCamera(App* app, u32 view, u32* colourOut, u32* distanceOut)
{
    Arena arena(app);
    const u32 zones = arena.dword(kFogZones);
    // Handed the zones and 0 in edx and ebx too, which it does not read: there as the code has them.
    const s32 node = s32(carstate::nodeOfCamera(app, arena.dword(view + 4)));
    *colourOut = opaque(arena.byte(kFogRed), arena.byte(kFogGreen), arena.byte(kFogBlue));
    *distanceOut = arena.dword(kFogDistance);

    u32 zone = zones;
    s32 i = 0;
    for (; i < s32(arena.dword(kFogZoneCount)); ++i, zone += kFogZoneBytes)
    {
        const s32 first = s32(arena.dword(zone + kZoneFirstNode));
        const s32 middle = s32(arena.dword(zone + kZoneMiddleNode));
        const s32 last = s32(arena.dword(zone + kZoneLastNode));
        const s32 before = s32(u32(middle) - u32(first));
        const s32 after = s32(u32(last) - u32(middle));
        if (node < first || node > last)
            continue;
        if (node < middle && before != 0)
        {
            const s32 left = s32(u32(middle) - u32(node));
            fogBetween(arena, zone, kZoneStartColour, kZoneStartDistance, fp::div(Float(left), Float(before)), colourOut, distanceOut);
            return;
        }
        if (node > middle && after != 0)
        {
            const s32 past = s32(u32(node) - u32(middle));
            fogBetween(arena, zone, kZoneEndColour, kZoneEndDistance, fp::div(Float(past), Float(after)), colourOut, distanceOut);
            return;
        }
        const u32 colour = opaque(arena.byte(zone + kZoneMiddleColour + 2), arena.byte(zone + kZoneMiddleColour + 1),
                                    arena.byte(zone + kZoneMiddleColour));
        const u32 distance = arena.dword(zone + kZoneMiddleDistance);
        *colourOut = colour;
        *distanceOut = distance;
        return;
    }
}

namespace
{

// ---------------------------------------------------------------------------
// The quick normal
// ---------------------------------------------------------------------------

constexpr u32 kRootTable = 0x79f364;         // by a square's low exponent bit and six of its mantissa's
constexpr u32 kRootTableEntries = 0x80;
constexpr u32 kRootTableOfOne = 0x79f3a4;    // 1 / sqrt(1): its mantissa would wrap to 0

}  // namespace

/* 0x496310: the top bits of the mantissas of 1 / sqrt(x), for x from 0.5 up to 2, rounded.
 * eax is left the last entry. */
nfs::u32 frontend::simeffects::makeRootTable(App* app)
{
    Arena arena(app);
    u32 entry = 0;
    for (u32 i = 0; i < kRootTableEntries; ++i)
    {
        const double root = simviews::squareRootOf(app, (i << 17) | 0x3f000000u);
        const float inverse = float(fp::div(1.0, root));
        entry = ((bitsOf(inverse) + 0x2000u) >> 15) & 0xff;
        arena.setByte(kRootTable + i, std::uint8_t(entry));
    }
    arena.setByte(kRootTableOfOne, 0xff);
    return entry;
}

namespace
{

/* 0x497500: the vector's three floats scaled to length 1, to `out`, by the table and a step of
 * Newton's, each read where the code reads it. */
void quickNormalInto(const Arena& arena, const float* vector, float* out)
{
    constexpr u32 kHalf = 0x53bf44;
    constexpr double kThree = 3.0;  // [0x53bf3c]
    const Float y = Float(vector[1]);
    const Float squareY = fp::mul(y, Float(y));
    const Float x = Float(vector[0]);
    const Float squareX = fp::mul(x, Float(x));
    const Float sumXY = fp::add(squareY, squareX);
    const Float z = Float(vector[2]);
    const Float squareZ = fp::mul(z, Float(z));
    const float square = float(fp::add(sumXY, squareZ));

    const u32 bits = bitsOf(square);
    const u32 mantissa = arena.byte(kRootTable + ((bits >> 17) & 0x7f));
    const u32 exponent = (0x17cu - ((bits >> 23) & 0xff)) >> 1;
    const Float estimate = Float(floatOf((exponent << 23) | (mantissa << 15)));

    const Float estimateSquared = fp::mul(estimate, Float(estimate));
    const Float product = fp::mul(estimateSquared, Float(square));
    const Float three = fp::sub(Float(kThree), product);
    const Float scaled = fp::mul(three, Float(estimate));
    const Float inverse = fp::mul(scaled, doubleAt(arena, kHalf));

    out[0] = float(fp::mul(Float(vector[0]), Float(inverse)));
    out[1] = float(fp::mul(Float(vector[1]), Float(inverse)));
    out[2] = float(fp::mul(inverse, Float(vector[2])));
}

// ---------------------------------------------------------------------------
// A race's beginning and end
// ---------------------------------------------------------------------------

}  // namespace

/* 0x4bc8b0: what a race starts from. */
nfs::u32 frontend::simeffects::effectsReset(App* app)
{
    // (0x434ae0 is an empty function, and so is 0x421480, carstate's idleHook: nothing to call)
    skidStripsReset(app);
    wheelMarksReset(app);
    rendereffects::clearParticles(app);
    rendersky::flashesResetAgain(app);
    simcameras::weatherStep(app);
    return menustart::resetRaceMouse(app);
}

/* 0x4bc950: and what it gives back. */
nfs::u32 frontend::simeffects::effectsFree(App* app)
{
    Arena arena(app);
    // (0x434af0 is an empty function)
    effectsEndNothing(app);
    skidStripsFree(app);
    wheelMarksEndEmpty(app);
    hudrecords::clearRebuildFlag(app);
    const u32 cleared = rendereffects::clearParticleStates(app);
    effectsEndEmpty(app);
    return cleared;
}

/* 0x4dbbf0: a track's textures, horizon, views and what goes with them, the loading bar
 * moved on after each.  Told to stop on the way ([0x55e88c]), 1 at once; else 0. */
nfs::u32 frontend::simeffects::loadTrackPieces(App* app, u32 track)
{
    Arena arena(app);
    constexpr u32 kLoadingStopped = 0x55e88c;
    constexpr u32 kBar40 = 0x42200000, kBar43 = 0x422c0000, kBar58 = 0x42680000, kBar61 = 0x42740000, kBar64 = 0x42800000;
    const auto stopped = [&] {
        raceloading::stopCheck(app);
        return arena.dword(kLoadingStopped) != 0;
    };
    // The bar's per cent, the word the code pushes, handed by its address.
    const auto progress = [&](u32 perCent) {
        u32 word = perCent;
        graphics::loadingProgress(app, &word);
    };
    load::trackTexturesLoaded(app);
    if (stopped())
        return 1;
    progress(kBar40);
    load::horizonRead(app, track);
    if (stopped())
        return 1;
    progress(kBar43);
    render::raceViewsSet(app);
    if (stopped())
        return 1;
    progress(kBar58);
    raceloading::raceResetSteps(app);
    if (stopped())
        return 1;
    progress(kBar61);
    raceloading::horizonStartCall(app);
    if (stopped())
        return 1;
    progress(kBar64);
    return 0;
}

namespace
{

// ---------------------------------------------------------------------------
// The view rectangles
// ---------------------------------------------------------------------------

constexpr u32 kScreenExtent = 0x7cda68;      // what a rectangle's +8 is held between half of and all of
constexpr u32 kFullView = 0x7cdb88, kTopView = 0x7cda80, kBottomView = 0x7cdaa0;
// A rectangle: its near sides, its far sides, then the two again.
constexpr u32 kViewNearA = 0x00, kViewNearB = 0x04, kViewFarA = 0x08, kViewFarB = 0x0c;
constexpr u32 kViewNearA2 = 0x10, kViewNearB2 = 0x14, kViewFarA2 = 0x18, kViewFarB2 = 0x1c;

}  // namespace

/* 0x4bea40: a rectangle grown by edx one way and three quarters of that the other, about
 * its centre, as long as it stays between half the screen and all of it.  eax and edx are
 * left as the original leaves them. */
nfs::u32 frontend::simeffects::viewResize(App* app, u32 view, u32 changeWord)
{
    const s32 change = s32(changeWord);
    Arena arena(app);
    const s32 across = s32(3u * u32(change)) / 4;
    if (change == 0)
    {
        return u32(across);
    }
    const s32 extent = s32(arena.dword(kScreenExtent));
    const s32 half = extent / 2;
    const s32 farThen = s32(arena.dword(view + kViewFarA) + u32(change));
    const s32 farAcross = s32(arena.dword(view + kViewFarB) + u32(across));
    if (farThen < half || farThen > extent || farAcross < 0)
    {
        return u32(half);
    }
    const u32 changeHalf = u32(change / 2);
    arena.setDword(view + kViewNearA, arena.dword(view + kViewNearA) - changeHalf);
    arena.setDword(view + kViewNearA2, arena.dword(view + kViewNearA2) - changeHalf);
    const u32 acrossHalf = u32(across / 2);
    arena.setDword(view + kViewNearB2, arena.dword(view + kViewNearB2) - acrossHalf);
    arena.setDword(view + kViewNearB, arena.dword(view + kViewNearB) - acrossHalf);
    const u32 farNow = arena.dword(view + kViewFarA) + u32(change);
    arena.setDword(view + kViewFarA, farNow);
    arena.setDword(view + kViewFarB2, arena.dword(view + kViewFarB2) + u32(across));
    const u32 farAgainNow = arena.dword(view + kViewFarA2) + u32(change);
    arena.setDword(view + kViewFarA2, farAgainNow);
    arena.setDword(view + kViewFarB, arena.dword(view + kViewFarB) + u32(across));
    return farNow;
}

/* 0x4be970: the views a step bigger (eax not negative) or smaller: by 32 on a driver with
 * bit 2 of its flags, else a fortieth of the screen.  The split screen's two keep +0x14 and
 * +0x1c.  A view that shrank asks for its surround to be drawn twice more ([0x7cdba8]).  With
 * [0x6fbc4c] set, only with two players on the machine's count of 1. */
void frontend::simeffects::viewsResize(App* app, u32 direction)
{
    Arena arena(app);
    constexpr u32 kSurroundDirty = 0x7cdba8;
    constexpr std::uint8_t kFixedStepDrivers = 0x02;
    s32 step = 0x20;
    if ((arena.byte(kDriverFlags) & kFixedStepDrivers) == 0)
        step = s32(arena.dword(kScreenExtent)) / 0x28;
    if (s32(direction) < 0)
        step = s32(0u - u32(step));
    if (gameSettings(arena).wideScreen != 0 && gameSettings(arena).playMode != 1)
        return;

    const u32 oldFar = arena.dword(kFullView + kViewFarA2);
    viewResize(app, kFullView, u32(step));
    const u32 topNear = arena.dword(kTopView + kViewNearB2), topFar = arena.dword(kTopView + kViewFarB2);
    viewResize(app, kTopView, u32(step));
    arena.setDword(kTopView + kViewNearB2, topNear);
    arena.setDword(kTopView + kViewFarB2, topFar);
    const u32 bottomNear = arena.dword(kBottomView + kViewNearB2), bottomFar = arena.dword(kBottomView + kViewFarB2);
    viewResize(app, kBottomView, u32(step));
    arena.setDword(kBottomView + kViewNearB2, bottomNear);
    arena.setDword(kBottomView + kViewFarB2, bottomFar);
    pause::fillViewQuads(app);
    if (s32(oldFar) > s32(arena.dword(kFullView + kViewFarA2)))
        arena.setDword(kSurroundDirty, 2);
}

namespace
{

// ---------------------------------------------------------------------------
// The skid marks
// ---------------------------------------------------------------------------

constexpr u32 kSkidStrips = 0x560110;        // the block
constexpr u32 kSkidStripsName = 0x540220;
constexpr u32 kSkidStripsBytes = 0xd000;
constexpr u32 kSkidFirstStripCount = 0x0c;   // the first strip's segments
constexpr u32 kSkidStripNow = 0x7d5754, kSkidStripsUsed = 0x7d5758, kSkidDrawnAt = 0x7d5750;
constexpr u32 kWheelMarks = 0x8b7ba0;
constexpr u32 kWheelMarksBytes = 0xd00;
constexpr u32 kWheelMarksPerCar = 0xd0;
constexpr u32 kWheelMarkDwords = 13;
constexpr u32 kMarkSliding = 0x2c, kMarkFresh = 0x30;

}  // namespace

/* 0x4c6c70: a segment of a strip, its corners and its two alphas: the first side, then the
 * second's the other way round; the alphas the stack's low bytes. */
void frontend::simeffects::host::skidSegmentPut(float* corners, std::uint8_t* alphas, const float* from, const float* to,
                                          u32 alphaFrom, u32 alphaTo)
{
    std::memcpy(corners, from, 3 * sizeof(float));
    std::memcpy(corners + 3, from + 3, 3 * sizeof(float));
    std::memcpy(corners + 6, to + 3, 3 * sizeof(float));
    std::memcpy(corners + 9, to, 3 * sizeof(float));
    alphas[0] = std::uint8_t(alphaFrom);
    alphas[1] = std::uint8_t(alphaTo);
}

/* 0x4c70f0: the strips' block taken, and none laid yet. */
nfs::u32 frontend::simeffects::skidStripsTake(App* app)
{
    Arena arena(app);
    const u32 block = ea::reserved(app, kSkidStripsName, kSkidStripsBytes, 0);
    arena.setDword(kSkidStrips, block);
    arena.setDword(kSkidStripsUsed, 0);
    arena.setDword(block + kSkidFirstStripCount, 0);
    const u32 now = arena.dword(kClock);
    arena.setDword(kSkidStripNow, 0);
    arena.setDword(kSkidDrawnAt, now);
    return now;
}

/* 0x4c7150: and given back, if there is one. */
nfs::u32 frontend::simeffects::skidStripsFree(App* app)
{
    Arena arena(app);
    const u32 block = arena.dword(kSkidStrips);
    if (block == 0)
        return 0;
    const u32 result = ea::purgeBlock(app, block);
    arena.setDword(kSkidStrips, 0);
    return result;
}

/* 0x4c7130: both. */
nfs::u32 frontend::simeffects::skidStripsReset(App* app)
{
    Arena arena(app);
    skidStripsFree(app);
    skidStripsTake(app);
    const u32 now = arena.dword(kClock);
    arena.setDword(kSkidDrawnAt, now);
    return now;
}

/* 0x4db860: a wheel's mark on a car (eax's low four bits, edx) cut: the next starts afresh.
 * eax is left the wheel's place in dwords. */
nfs::u32 frontend::simeffects::wheelMarkCut(App* app, u32 car, u32 wheel)
{
    Arena arena(app);
    const u32 row = wheel * kWheelMarkDwords;
    const u32 mark = kWheelMarks + (car & 0xf) * kWheelMarksPerCar + row * 4;
    arena.setDword(mark + kMarkSliding, 0);
    arena.setDword(mark + kMarkFresh, 0);
    return row;
}

namespace
{

// ---------------------------------------------------------------------------
// The strips across the road
// ---------------------------------------------------------------------------

constexpr u32 kStrips = 0x7dd850;
constexpr u32 kStripBytes = 0x50;
constexpr u32 kStripCount = 8;
constexpr u32 kStripCorners = 0x04;          // four points of three floats
constexpr u32 kStripNode = 0x34;
constexpr u32 kStripOnFrom = 0x4c;           // the tick it comes on
constexpr u32 kNodeCount = 0x5dd940;

/* A point times 0x4ca160's matrix, the sums as the original's inlined product takes them. */
void rotated(const float matrix[9], float x, float y, float z, float out[3])
{
    const auto m = [&](u32 i) { return Float(matrix[i]); };
    const Float x0 = fp::mul(Float(x), m(0)), x1 = fp::mul(Float(x), m(1)), x2 = fp::mul(Float(x), m(2));
    const Float y0 = fp::mul(Float(y), m(3)), y1 = fp::mul(Float(y), m(4)), y2 = fp::mul(Float(y), m(5));
    const Float a0 = fp::add(x0, y0), a1 = fp::add(x1, y1), a2 = fp::add(x2, y2);
    const Float z0 = fp::mul(Float(z), m(6)), z1 = fp::mul(Float(z), m(7)), z2 = fp::mul(Float(z), m(8));
    out[0] = float(fp::add(a0, z0));
    out[1] = float(fp::add(a1, z1));
    out[2] = float(fp::add(a2, z2));
}

}  // namespace

/* 0x4ca160: the first strip that is on and within a node of car eax with any of the car's
 * four wheels over it: its number to edx's address, and a bit a wheel in eax.  None, 0.  A
 * wheel is over it unless all its corners, seen from the wheel in the car's axes, are beyond
 * half a unit on the same side.  edx is left as the original leaves it. */
nfs::u32 frontend::simeffects::stripUnderWheels(App* app, u32 car, u32 out)
{
    return host::stripUnderWheels(app, car, &app->getMemory<u32>(out));
}

nfs::u32 frontend::simeffects::host::stripUnderWheels(App* app, u32 car, u32* out)
{
    Arena arena(app);
    constexpr u32 kFromFixed = 0x540380, kHalf = 0x540388, kMinusHalf = 0x540390;  // doubles
    float matrix[9];  // the car's turned over
    for (u32 i = 0; i < kStripCount; ++i)
    {
        const u32 strip = kStrips + i * kStripBytes;
        if (arena.dword(strip) == 0)
            continue;
        if (s32(arena.dword(kClock)) < s32(arena.dword(strip + kStripOnFrom)))
            continue;
        const s32 count = s32(arena.dword(kNodeCount));
        const s32 node = s32(arena.dword(car + kCarNode));
        s32 before = s32(u32(node) - 1);
        if (before < 0)
            before = s32(u32(before) + u32(count));
        s32 next = s32(u32(node) + 1);
        if (next >= count)
            next = s32(u32(next) - u32(count));
        const s32 stripNode = s32(arena.dword(strip + kStripNode));
        if (stripNode != before && stripNode != node && next != stripNode)
            continue;

        // 0x4e0110's work, which simcameras::transpose does on the arena.
        vertices::vec::transpose(vertices::vec::floats(app, car + kCarMatrix), matrix);
        u32 wheels = 0;
        for (u32 wheel = 0; wheel < 4; ++wheel)
        {
            const u32 point = car + kCarWheels + wheel * kCarWheelBytes;
            const Float fromFixed = doubleAt(arena, kFromFixed);
            const float x = float(fp::mul(Float(s32(arena.dword(point))), fromFixed));
            const float y = float(fp::mul(Float(s32(arena.dword(point + 4))), fromFixed));
            const float z = float(fp::mul(fromFixed, Float(s32(arena.dword(point + 8)))));
            float wheelInCar[3];
            rotated(matrix, signFlipped(x), signFlipped(y), signFlipped(z), wheelInCar);

            u32 sides[4];
            for (u32 corner = 0; corner < 4; ++corner)
            {
                const u32 at = strip + kStripCorners + corner * 12;
                float seen[3];
                rotated(matrix, arena.floatAt(at), arena.floatAt(at + 4), arena.floatAt(at + 8), seen);
                float from[3];
                for (u32 axis = 0; axis < 3; ++axis)
                    from[axis] = float(fp::add(Float(seen[axis]), Float(wheelInCar[axis])));
                u32 side = 0;
                for (u32 axis = 0; axis < 3; ++axis)
                    if (jumpsAbove(fp::compare(Float(from[axis]), doubleAt(arena, kHalf))))
                        side |= u32(2) << (axis * 2);
                for (u32 axis = 0; axis < 3; ++axis)
                    if (jumpsBelow(fp::compare(Float(from[axis]), doubleAt(arena, kMinusHalf))))
                        side |= u32(1) << (axis * 2);
                sides[corner] = side;
            }
            if ((sides[0] & sides[1] & sides[2] & sides[3]) == 0)
                wheels |= u32(1) << wheel;
        }
        if (wheels != 0)
        {
            *out = i;
            return wheels;
        }
    }
    return 0;
}

namespace
{

// ---------------------------------------------------------------------------
// Particles
// ---------------------------------------------------------------------------

/* What 0x4eb230 leaves on the x87. */
Float randomFraction(Arena& arena)
{
    return ea::randomFractionOf(arena.app());
}

}  // namespace

/* 0x4ca4b0: a slot for a new particle: the first free, else the one with the least life
 * left, of equals the last.  (With 600 to look at, its fallback for finding none is dead.) */
nfs::u32 frontend::simeffects::particleSlot(App* app)
{
    Arena arena(app);
    u32 slot = 0;
    for (u32 i = 0; i < kParticleCount; ++i)
    {
        const u32 particle = kParticles + (i << 7);
        const s32 life = s32(arena.dword(particle + kParticleLife));
        if (life == 0)
            return particle;
        if (slot == 0 || life <= s32(arena.dword(slot + kParticleLife)))
            slot = particle;
    }
    return slot;
}

namespace
{

/* A spawn's stack, as 0x4ca850 reads it. */
struct Spawn
{
    u32 position[3];
    u32 scale;
    u32 along[3];
    u32 up[3];
    u32 back[3];
};

/* 0x4ca850 called as C++, the spawn's words in the order the game's code pushes them. */
u32 spawnParticleOf(Arena& arena, u32 kind, const Spawn& s)
{
    const u32 words[] = { s.position[0], s.position[1], s.position[2], s.scale, s.along[0], s.along[1], s.along[2],
                          s.up[0], s.up[1], s.up[2], s.back[0], s.back[1], s.back[2] };
    return frontend::simeffects::spawnParticle(arena.app(), kind, words);
}

}  // namespace

/* 0x4ca850: a particle of a kind (eax) where the stack says, going the kind's second speed
 * along the first vector, its third along the second, its fourth along the third, and its
 * first straight up, each but the fourth with its chance, and the first two vectors' by the
 * scale.  Effects off, or low and this one minor, or not its tick: 0.  Otherwise the
 * particle, whose life is 0 if it does not move. */
nfs::u32 frontend::simeffects::spawnParticle(App* app, u32 kind, const u32* on)
{
    Arena arena(app);
    constexpr u32 kPosition = 0, kScale = 0xc, kAlong = 0x10, kUp = 0x1c, kBack = 0x28;
    const auto wordAt = [&](u32 at) { return on[at / 4]; };
    constexpr u32 kMinusHalf = 0x5403a8;  // a double
    const u32 shape = kindAt(kind);
    const float spreadX = arena.floatAt(shape + kKindSpread);
    const float spreadY = arena.floatAt(shape + kKindSpread + 4);
    const float spreadZ = arena.floatAt(shape + kKindSpread + 8);
    const float backSpeed = arena.floatAt(shape + kKindBackSpeed);

    const s32 halfTicks = s32(arena.dword(kClock)) >> 1;
    const s32 every = s32(arena.dword(shape + kKindEvery));
    const u32 minor = (halfTicks % s32(u32(every) * 2 + 2)) == 0 ? 1 : 0;
    const s32 level = s32(gameSettings(arena).effectsLevel);
    if (level == 2 || (level == 1 && minor != 0))
        return 0;
    if (halfTicks % s32(u32(every) + 1) != 0)
        return 0;

    /* The slot looked for once the spawn is sure: the code looks first, through all 600 when they are
     * all taken, for most of its calls to give back 0.  The look writes nothing. */
    const u32 particle = particleSlot(app);
    arena.setDword(particle + kParticleKind, kind);
    const u32 life = arena.dword(shape + kKindLife);
    arena.setDword(particle + kParticleLife, life);
    arena.setDword(particle + kParticleLifeAtStart, life);
    arena.setByte(particle + kParticleMinor, std::uint8_t(minor));
    for (u32 i = 0; i < 3; ++i)
        arena.setDword(particle + kParticlePosition + 4 * i, wordAt(kPosition + 4 * i));

    const Float minusHalf = doubleAt(arena, kMinusHalf);
    const float scale = floatOf(wordAt(kScale));
    const auto chance = [&] {
        const Float centred = fp::add(randomFraction(arena), minusHalf);
        return fp::add(fp::mul(centred, floatFrom(arena, shape + kKindJitter)), 1.0);
    };
    const float chanceX = float(fp::mul(chance(), Float(spreadX)));
    const float chanceY = float(fp::mul(chance(), Float(spreadY)));
    const Float chanceZ = chance();

    const auto vectorOf = [&](u32 at) { return Float(floatOf(wordAt(at))); };
    const Float y = fp::mul(Float(chanceY), Float(scale));
    const Float z = fp::mul(fp::mul(chanceZ, Float(spreadZ)), Float(scale));
    const Float back = Float(backSpeed);
    const Float x = fp::mul(Float(chanceX), Float(scale));

    const Float vx = fp::add(fp::add(fp::mul(y, vectorOf(kAlong)), fp::mul(z, vectorOf(kUp))), fp::mul(vectorOf(kBack), back));
    const Float vy = fp::add(fp::add(fp::add(fp::mul(y, vectorOf(kAlong + 4)), fp::mul(z, vectorOf(kUp + 4))),
                                     fp::mul(vectorOf(kBack + 4), back)),
                             x);
    const Float vz = fp::add(fp::add(fp::mul(y, vectorOf(kAlong + 8)), fp::mul(z, vectorOf(kUp + 8))), fp::mul(back, vectorOf(kBack + 8)));
    arena.setFloat(particle + kParticleVelocity, float(vx));
    arena.setFloat(particle + kParticleVelocity + 8, float(vz));
    arena.setFloat(particle + kParticleVelocity + 4, float(vy));

    const float sizeChance = float(fp::mul(floatFrom(arena, shape + kKindSize), floatFrom(arena, shape + kKindSizeJitter)));
    const float sizeAdded = float(fp::mul(randomFraction(arena), Float(sizeChance)));
    const Float size = fp::add(floatFrom(arena, shape + kKindSize), Float(sizeAdded));
    arena.setFloat(particle + kParticleSize, float(size));
    arena.setFloat(particle + kParticleSizeAtStart, float(size));
    arena.setFloat(particle + kParticleGrowth, float(fp::mul(floatFrom(arena, shape + kKindGrowth), Float(scale))));
    arena.setFloat(particle + kParticleAngle, float(randomFraction(arena)));
    arena.setFloat(particle + kParticleSpin, float(fp::mul(floatFrom(arena, shape + kKindSpin), Float(scale))));
    arena.setFloat(particle + kParticleCosine,
                   float(simcameras::cosineValue(app, arena.dword(particle + kParticleAngle))));
    arena.setFloat(particle + kParticleSine,
                   float(simcameras::sineValue(app, arena.dword(particle + kParticleAngle))));
    arena.setFloat(particle + kParticleChance, float(randomFraction(arena)));
    arena.setDword(particle + kParticleSwirl, arena.dword(shape + kKindSwirl));
    arena.setFloat(particle + kParticleSwirlRate, float(floatFrom(arena, shape + kKindSwirlRate)));
    arena.setByte(particle + kParticleSpawns, 0);
    arena.setDword(particle + kParticleTexture, kParticleTextures + kind * kKindTextureBytes);
    arena.setFloat(particle + kParticleSwirlFade, float(floatFrom(arena, shape + kKindSwirlFade)));
    arena.setDword(particle + kParticleColour, arena.dword(shape + kKindColour));

    const u32 anyJitter = arena.byte(shape + kKindColourJitter + 3) | arena.byte(shape + kKindColourJitter + 2)
        | arena.byte(shape + kKindColourJitter + 1) | arena.byte(shape + kKindColourJitter);
    if (anyJitter != 0)
    {
        for (const u32 channel : { 3u, 2u, 1u, 0u })
        {
            const float most = float(Float(s32(arena.byte(shape + kKindColourJitter + channel))));
            const s32 less = fp::toInteger<s32>(fp::mul(randomFraction(arena), Float(most)));
            const u32 at = particle + kParticleColour + channel;
            arena.setByte(at, std::uint8_t(arena.byte(at) - std::uint8_t(u32(less))));
        }
    }

    for (u32 i = 0; i < 4; ++i)
        arena.setByte(particle + kParticleFade + i, 0);
    arena.setByte(particle + kParticleFlags, arena.byte(shape + kKindFlags));
    if (isZero(arena.dword(particle + kParticleVelocity)) && isZero(arena.dword(particle + kParticleVelocity + 4))
        && isZero(arena.dword(particle + kParticleVelocity + 8)))
        arena.setDword(particle + kParticleLife, 0);
    return particle;
}

/* 0x4cab60: a dying particle, whole on the stack, handing on its children (+0x7e of them),
 * if it moves: of its kind, each where it is, at a scale by chance, along its velocity and
 * with half a life, none of their own.  The copy of the particle is where the caller holds it. */
void frontend::simeffects::particleChildren(App* app, const u32* parent)
{
    Arena arena(app);
    constexpr u32 kShare = 0x5403b0;
    constexpr double kLeast = 0.25;  // [0x5403b8]
    const u32* const velocity = parent + kParticleVelocity / 4;
    const u32 none[3] = {0, 0, 0};  // nfs3.exe 0x4ca490: the zero vector
    if (isZero(velocity[0]) && isZero(velocity[1]) && isZero(velocity[2]))
        return;
    float unitFloats[3];
    quickNormalInto(arena, reinterpret_cast<const float*>(velocity), unitFloats);
    const u32 unit[3] = { bitsOf(unitFloats[0]), bitsOf(unitFloats[1]), bitsOf(unitFloats[2]) };
    for (u32 i = 0;; ++i)
    {
        const u32 count = std::uint8_t(parent[kParticleSpawns / 4] >> (8 * (kParticleSpawns % 4)));
        if (s32(i) >= s32(count))
            return;
        const float scale = float(fp::add(fp::mul(randomFraction(arena), doubleAt(arena, kShare)), Float(kLeast)));
        const u32* const position = parent + kParticlePosition / 4;
        const Spawn spawn = { { position[0], position[1], position[2] },
                              bitsOf(scale),
                              { unit[0], unit[1], unit[2] },
                              { none[0], none[1], none[2] },
                              { velocity[0], velocity[1], velocity[2] } };
        const u32 child = spawnParticleOf(arena, parent[kParticleKind / 4], spawn);
        if (child != 0)
        {
            arena.setByte(child + kParticleSpawns, 0);
            arena.setDword(child + kParticleLife, u32(s32(arena.dword(child + kParticleLife)) >> 1));
        }
    }
}

/* 0x4cac20: sparks off car eax where the stack says: fewer the slower the hit under 20, away
 * from the car, each with a life cut by chance and up to two children.  What is left in eax
 * is the original's. */
nfs::u32 frontend::simeffects::sparks(App* app, u32 car, u32 on)
{
    return host::sparks(app, car, &app->getMemory<u32>(on));
}

nfs::u32 frontend::simeffects::host::sparks(App* app, u32 car, const u32* on)
{
    Arena arena(app);
    constexpr u32 kPosition = 0, kSpeed = 0xc;
    constexpr float kFullAt = 2e+01f;  // [0x5403c0]
    constexpr u32 kSpread = 0x5403c8, kCentre = 0x5403d0;       // doubles, 6 and -3
    constexpr double kScaleShare = 0.25;  // [0x5403d8]
    constexpr double kScaleLeast = 0.75;  // [0x5403e0]; 0.25 and 0.75
    float where[3], away[3];

    s32 count = s32(arena.dword(kindAt(kKindSparks) + kKindCount));
    const float speed = floatOf(on[kSpeed / 4]);
    if (jumpsBelow(fp::compare(Float(speed), Float(kFullAt))))
    {
        const float scaled = float(fp::mul(Float(count), Float(speed)));
        const s32 full = fp::toInteger<s32>(Float(kFullAt));
        count = fp::toInteger<s32>(fp::div(Float(scaled), Float(full)));
    }
    const float moving[3] = { arena.floatAt(car + kCarVelocity), arena.floatAt(car + kCarVelocity + 4), arena.floatAt(car + kCarVelocity + 8) };
    std::memcpy(where, on + kPosition / 4, sizeof where);
    std::memcpy(away, vertices::vec::floats(app, car + kCarVelocity), sizeof away);
    // 0x4972f0's and 0x4e0000's work, which vertices::normaliseVector and offsetVectorList do on the arena.
    vertices::vec::normalise(away);
    const u32 unit[3] = { bitsOf(away[0]), bitsOf(away[1]), bitsOf(away[2]) };
    vertices::vec::offset<false>(1, where, vertices::vec::floats(app, car + kCarPosition), away);
    if (!isZero(bitsOf(away[0])) || !isZero(bitsOf(away[1])) || !isZero(bitsOf(away[2])))
        vertices::vec::normalise(away);
    const u32 awayNow[3] = { bitsOf(away[0]), bitsOf(away[1]), bitsOf(away[2]) };
    u32 result = awayNow[2];
    for (s32 i = 0; i < count; ++i)
    {
        u32 back[3];
        for (u32 axis = 0; axis < 3; ++axis)
        {
            const Float spread = fp::mul(randomFraction(arena), doubleAt(arena, kSpread));
            back[axis] = bitsOf(float(fp::add(fp::add(spread, Float(moving[axis])), doubleAt(arena, kCentre))));
        }
        const float scale = float(fp::add(fp::mul(randomFraction(arena), Float(kScaleShare)), Float(kScaleLeast)));
        const Spawn spawn = { { bitsOf(where[0]), bitsOf(where[1]), bitsOf(where[2]) },
                              bitsOf(scale),
                              { unit[0], unit[1], unit[2] },
                              { awayNow[0], awayNow[1], awayNow[2] },
                              { back[0], back[1], back[2] } };
        const u32 spark = spawnParticleOf(arena, kKindSparks, spawn);
        result = spark;
        if (spark == 0)
            continue;
        const u32 cut = u32(s32(arena.dword(spark + kParticleLife)) >> 1);
        const u32 byChance = port::nextRandom(arena.app()) % cut;
        arena.setDword(spark + kParticleLife, arena.dword(spark + kParticleLife) - byChance);
        const u32 children = port::nextRandom(arena.app());
        arena.setByte(spark + kParticleSpawns, std::uint8_t(children % 3));
        result = children / 3;
    }
    return result;
}

/* 0x4cae00: a puff of a kind (eax) where the stack says, standing still, spinning one way or
 * the other by chance.  None for kind 0, nor for the drip on the software drivers: what is
 * left in eax is 1 or -1 then, else the particle. */
nfs::u32 frontend::simeffects::crashPuff(App* app, u32 kind, u32 on)
{
    return host::crashPuff(app, kind, &app->getMemory<u32>(on));
}

nfs::u32 frontend::simeffects::host::crashPuff(App* app, u32 kind, const u32* on)
{
    Arena arena(app);
    const s32 way = (port::nextRandom(arena.app()) & 1) != 0 ? 1 : -1;
    if (kind == kKindNone || (kind == kKindDrip && (arena.byte(kDriverFlags) & kSoftwareDrivers) != 0))
        return u32(way);
    const Spawn spawn = { { on[0], on[1], on[2] }, 0x3f800000, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
    const u32 particle = spawnParticleOf(arena, kind, spawn);
    if (particle != 0)
        arena.setFloat(particle + kParticleSpin, float(fp::mul(Float(way), floatFrom(arena, particle + kParticleSpin))));
    return particle;
}

/* 0x4caea0: the sparkle round car eax as it is put back, where the stack says: kinds 9 and 7
 * every time, in eight ticks of 48 half the time the sparks, and seven times in eight kind 8,
 * at a scale by where in the 48 it is, going half the car's way.  What is left in eax is the
 * last call's. */
nfs::u32 frontend::simeffects::respawnSparkle(App* app, u32 car, u32 on)
{
    return host::respawnSparkle(app, car, &app->getMemory<u32>(on));
}

nfs::u32 frontend::simeffects::host::respawnSparkle(App* app, u32 car, const u32* on)
{
    Arena arena(app);
    constexpr u32 kKindGlow = 9, kKindRing = 7, kKindFlash = 8;
    constexpr s32 kPeriod = 0x30, kSparksFor = 8;
    constexpr u32 kSparksSpeed = 0x41a00000;     // 20
    constexpr u32 kShare = 0x5403f0;             // float, 0.5
    constexpr double kPerTick = 0.02083333333333333;  // [0x5403e8]; 1/48
    const u32 x = on[0], y = on[1], z = on[2];
    const float moving[3] = { arena.floatAt(car + kCarVelocity), arena.floatAt(car + kCarVelocity + 4), arena.floatAt(car + kCarVelocity + 8) };
    const Spawn still = { { x, y, z }, 0x3f800000, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
    spawnParticleOf(arena, kKindGlow, still);
    spawnParticleOf(arena, kKindRing, still);
    if (s32(arena.dword(kClock)) % kPeriod < kSparksFor && (port::nextRandom(arena.app()) & 1) != 0)
    {
        const u32 pushed[] = { x, y, z, kSparksSpeed };
        host::sparks(app, car, pushed);
    }
    const u32 chance = port::nextRandom(arena.app());
    if ((chance & 7) == 0)
        return chance;

    const s32 tick = s32(arena.dword(kClock)) % kPeriod;
    const Float share = floatFrom(arena, kShare);
    const u32 v0 = bitsOf(float(fp::mul(Float(moving[0]), share)));
    const u32 v1 = bitsOf(float(fp::mul(Float(moving[1]), share)));
    const u32 v2 = bitsOf(float(fp::mul(share, Float(moving[2]))));
    const u32 scale = bitsOf(float(fp::mul(Float(tick), Float(kPerTick))));
    const Spawn flash = { { x, y, z }, scale, { 0, 0, 0 }, { 0, 0, 0 }, { v0, v1, v2 } };
    const u32 particle = spawnParticleOf(arena, kKindFlash, flash);
    if (particle != 0)
        arena.setDword(particle + kParticleChance, 0);
    return particle;
}

/* 0x4cb010: a wheel's dust of a kind off car eax, wheel edx, at the stack's point in 16.16:
 * the kind's count of them, scaled by the car's speed against the kind's where it has one,
 * going half the car's way, and for wheels 0 and 3 across the other way, turning the other
 * way.  What is left in eax is the count with no kind, or the original's; in edx the kind. */
nfs::u32 frontend::simeffects::wheelParticles(App* app, u32 car, u32 wheel, u32 on)
{
    return host::wheelParticles(app, car, wheel, &app->getMemory<u32>(on));
}

nfs::u32 frontend::simeffects::host::wheelParticles(App* app, u32 car, u32 wheel, const u32* on)
{
    Arena arena(app);
    constexpr u32 kPoint = 0, kKind = 0xc;
    constexpr double kBackWheelsExtra = 0.5;  // [0x5403f8]
    constexpr u32 kFromFixed = 0x540400;         // a double
    constexpr u32 kShare = 0x540408;             // float, 0.5
    constexpr u32 kOne = 0x3f800000, kMinusOne = 0xbf800000;
    const u32 kind = on[kKind / 4];
    const u32 shape = kindAt(kind);
    const u32 count = arena.dword(shape + kKindCount);
    if (kind == kKindNone || (kind == kKindDrip && (arena.byte(kDriverFlags) & kSoftwareDrivers) != 0))
        return count;

    u32 scale = kOne;
    if (!isZero(arena.dword(shape + kKindFullSpeed)))
    {
        const float speed = arena.floatAt(car + kCarSpeed);
        const float unsignedSpeed = jumpsBelow(fp::compare(0.0, Float(speed))) ? speed : float(-Float(speed));
        float share = float(fp::div(Float(unsignedSpeed), floatFrom(arena, shape + kKindFullSpeed)));
        if (kind != kKindNoExtra && arena.dword(car + kCarBackWheelsExtra) != 0 && s32(wheel) > 1)
            share = float(fp::add(Float(share), Float(kBackWheelsExtra)));
        const Float wide = Float(share);
        scale = bitsOf(float(jumpsAbove(fp::compare(1.0, wide)) ? wide : 1.0));
    }

    const Float fromFixed = doubleAt(arena, kFromFixed);
    const float x = float(fp::mul(Float(s32(on[kPoint / 4])), fromFixed));
    const float y = float(fp::mul(Float(s32(on[kPoint / 4 + 1])), fromFixed));
    const float z = float(fp::mul(fromFixed, Float(s32(on[kPoint / 4 + 2]))));
    const Float half = floatFrom(arena, kShare);
    const float backX = float(fp::mul(floatFrom(arena, car + kCarVelocity), half));
    const float backY = float(fp::mul(floatFrom(arena, car + kCarVelocity + 4), half));
    const float backZ = float(fp::mul(half, floatFrom(arena, car + kCarVelocity + 8)));
    float forward[3];
    std::memcpy(forward, vertices::vec::floats(app, car + kCarVelocity), sizeof forward);
    vertices::vec::normalise(forward);
    const u32 unit[3] = { bitsOf(forward[0]), bitsOf(forward[1]), bitsOf(forward[2]) };

    u32 across[3];
    u32 turn;
    u32 result;
    if (wheel == 0 || wheel == 3)
    {
        for (u32 axis = 0; axis < 3; ++axis)
            across[axis] = bitsOf(float(-floatFrom(arena, car + kCarMatrix + 4 * axis)));
        turn = kMinusOne;
        result = kMinusOne;
    }
    else
    {
        for (u32 axis = 0; axis < 3; ++axis)
            across[axis] = arena.dword(car + kCarMatrix + 4 * axis);
        turn = kOne;
        result = across[2];
    }

    const Spawn spawn = { { bitsOf(x), bitsOf(y), bitsOf(z) },
                          scale,
                          { unit[0], unit[1], unit[2] },
                          { across[0], across[1], across[2] },
                          { bitsOf(backX), bitsOf(backY), bitsOf(backZ) } };
    for (s32 i = 0; i < s32(count); ++i)
    {
        result = spawnParticleOf(arena, kind, spawn);
        if (result != 0)
            arena.setFloat(result + kParticleSpin, float(fp::mul(floatFrom(arena, result + kParticleSpin), Float(floatOf(turn)))));
    }
    return result;
}

namespace
{

// ---------------------------------------------------------------------------
// Drops on the view
// ---------------------------------------------------------------------------

}  // namespace

/* 0x4ca500: what lands on player eax's view, of a kind (the stack's last), at the stack's
 * first two over its third: the kind's count of drops, each somewhere by chance within the
 * kind's jitter, unless it overlaps one already there (the drip, kind 10, instead runs kind
 * 11's off).  Only with effects full.  0 if nothing can land or there is no room, else 1. */
nfs::u32 frontend::simeffects::dropsOnView(App* app, u32 player, const u32* on)
{
    Arena arena(app);
    constexpr u32 kX = 0, kY = 4, kDistance = 8, kKind = 0xc;
    constexpr std::uint64_t kNearNothing = 0x3ef000100010000full;  // for a distance of 0
    constexpr u32 kHalf = 0x5403a0;
    constexpr double kTwo = 2.0;  // [0x540398]
    const u32 kind = on[kKind / 4];
    const u32 shape = kindAt(kind);
    const s32 count = s32(arena.dword(shape + kKindDrops));
    if (s32(gameSettings(arena).effectsLevel) >= 1)
        return 0;
    if (count == 0 || arena.dword(shape + kKindDropLife) == 0 || arena.dword(kViewCovered + player * 4) != 0)
        return 0;
    if (!isZero(arena.dword(shape + kKindDropChance))
        && jumpsAbove(fp::compare(randomFraction(arena), floatFrom(arena, shape + kKindDropChance))))
        return 1;

    const u32 drops = kDrops + player * kDropsPerPlayer;
    for (s32 n = 0; n < count; ++n)
    {
        u32 slot = 0;
        for (u32 i = 0; i < kDropCount; ++i)
        {
            if (arena.dword(drops + (i << 6) + kDropLife) == 0)
            {
                slot = drops + (i << 6);
                break;
            }
        }
        if (slot == 0)
            return 0;

        Float distance;
        if (!isZero(on[kDistance / 4]))
            distance = Float(floatOf(on[kDistance / 4]));
        else
            std::memcpy(&distance, &kNearNothing, sizeof distance);
        const Float perDistance = fp::div(1.0, distance);
        float x = float(fp::mul(Float(floatOf(on[kX / 4])), Float(perDistance)));
        float y = float(fp::mul(perDistance, Float(floatOf(on[kY / 4]))));
        if (!isZero(arena.dword(shape + kKindDropJitter)))
        {
            const float jitter = arena.floatAt(shape + kKindDropJitter);
            const Float wide = Float(jitter);
            const Float aside = fp::mul(fp::mul(randomFraction(arena), Float(jitter)), Float(kTwo));
            x = float(fp::add(fp::sub(aside, wide), Float(x)));
            const Float along = fp::mul(fp::mul(randomFraction(arena), Float(jitter)), Float(kTwo));
            y = float(fp::add(fp::sub(along, wide), Float(y)));
        }

        bool overlapped = false;
        for (u32 i = 0; i < kDropCount; ++i)
        {
            const u32 drop = drops + (i << 6);
            if (arena.dword(drop + kDropLife) == 0)
                continue;
            const float reach = float(fp::mul(floatFrom(arena, drop + kDropSize), doubleAt(arena, kHalf)));
            const float apartX = float(fp::sub(Float(x), floatFrom(arena, drop + kDropX)));
            if (!jumpsBelow(fp::compare(Float(absolute(apartX)), Float(reach))))
                continue;
            const float apartY = float(fp::sub(Float(y), floatFrom(arena, drop + kDropY)));
            if (!jumpsBelow(fp::compare(Float(absolute(apartY)), Float(reach))))
                continue;
            if (kind != kKindDrip || arena.dword(drop + kDropKind) != kKindRunOff)
            {
                overlapped = true;
                break;
            }
            arena.setDword(drop + kDropLife, u32(s32(arena.dword(drop + kDropLife)) >> 1));
        }
        if (overlapped)
            continue;

        const u32 cut = u32(s32(arena.dword(shape + kKindDropLife)) >> 1);
        const u32 byChance = port::nextRandom(arena.app()) % cut;
        arena.setDword(slot + kDropKind, kind);
        arena.setDword(slot + kDropLife, arena.dword(shape + kKindDropLife) - byChance);

        const Float size = floatFrom(arena, shape + kKindDropSize);
        const Float shrink = fp::mul(randomFraction(arena), fp::mul(Float(size), doubleAt(arena, kHalf)));
        const float sizeNow = float(fp::sub(size, shrink));
        const float angle = float(randomFraction(arena));
        const float sine =
            float(fp::mul(simcameras::sineValue(app, bitsOf(angle)), Float(sizeNow)));
        const Float cosine =
            fp::mul(simcameras::cosineValue(app, bitsOf(angle)), Float(sizeNow));

        arena.setFloat(slot + kDropX, x);
        arena.setFloat(slot + kDropY, y);
        arena.setFloat(slot + kDropSize, sizeNow);
        arena.setFloat(slot + kDropCorners, float(fp::sub(Float(x), Float(sine))));
        arena.setFloat(slot + kDropCorners + 0x04, float(fp::add(Float(y), cosine)));
        arena.setFloat(slot + kDropCorners + 0x08, float(fp::add(Float(x), cosine)));
        arena.setFloat(slot + kDropCorners + 0x0c, float(fp::add(Float(y), Float(sine))));
        arena.setFloat(slot + kDropCorners + 0x10, float(fp::add(Float(x), Float(sine))));
        arena.setFloat(slot + kDropCorners + 0x14, float(fp::sub(Float(y), cosine)));
        arena.setFloat(slot + kDropCorners + 0x18, float(fp::sub(Float(x), cosine)));
        arena.setFloat(slot + kDropCorners + 0x1c, float(fp::sub(Float(y), Float(sine))));
        arena.setDword(slot + kDropColour, arena.dword(shape + kKindDropColour));
        arena.setDword(slot + kDropFlags, arena.dword(shape + kKindDropFlags));
        arena.setDword(slot + kDropTexture, kDropTextures + kind * kKindTextureBytes);
        if (kind == kKindWithJolt)
        {
            port::carEffectFifteenOf(app, player);
        }
    }
    return 1;
}

/* 0x497500: eax's vector scaled to length 1, to edx; eax the vector. */
nfs::u32 frontend::simeffects::quickNormal(App* app, u32 vector, u32 out)
{
    const Arena arena(app);
    quickNormalInto(arena, vertices::vec::floats(app, vector), vertices::vec::floats(app, out));
    return vector;
}

/* 0x4c7b20: a race's end has nothing for it to do. */
void frontend::simeffects::effectsEndEmpty(App*)
{
}

/* 0x4d5730: a race's end (0x4d56b0), every register handed on as it came. */
nfs::u32 frontend::simeffects::effectsEndNothing(App* app)
{
    return rendereffects::nothing(app);
}

/* 0x4dbba0: the wheels' marks cleared as the race loads, the loading kept going. */
nfs::u32 frontend::simeffects::wheelMarksResetAtLoad(App* app)
{
    Arena arena(app);
    ea::clearBytes(arena.app(), kWheelMarks, kWheelMarksBytes);
    return raceloading::stopCheck(app);
}

/* 0x4dbbc0: the wheels' marks cleared. */
nfs::u32 frontend::simeffects::wheelMarksReset(App* app)
{
    Arena arena(app);
    return ea::clearBytes(arena.app(), kWheelMarks, kWheelMarksBytes);
}

/* 0x4dbbe0: a race's end has nothing for the marks either. */
void frontend::simeffects::wheelMarksEndEmpty(App*)
{
}

}
