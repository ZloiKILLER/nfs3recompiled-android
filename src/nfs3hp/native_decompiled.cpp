#include "native_decompiled.h"
#include "game_settings.h"
#include "native_arena.h"

#include <cstdint>

/* nfs3.exe's functions decompiled one at a time from their x86 code: the
 * game's code calls them by name.
 *
 * These are the functions that use nothing but registers and globals at
 * fixed addresses (decompiled.json lists the globals): each writes the
 * globals in the order its code does and gives back what it leaves in eax. */
namespace nfs3hp
{
namespace decompiled
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;

u16 half(nfs::App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

void putHalf(nfs::App* app, u32 address, u16 value)
{
    app->getMemory<u16>(address) = value;
}

}  // namespace

/* The settings' effects and engine volumes, and a race's own, which its pause
 * screen moves (native_frontend_options.cpp's names). */
constexpr u32 kRaceEffectsVolume = 0x552920, kRaceEngineVolume = 0x552924;
constexpr u32 kRaceVolumesToSettings = 0x552909;  // byte: the race's volumes go back to the settings next

/* 0x418840: the effects and engine volumes handed between the settings and
 * the race: with kRaceVolumesToSettings set, the settings' are kept as the
 * race's and silenced (0); with it clear, the race's go back into the
 * settings.  The byte is left the other way round.  Gives the engine volume
 * it moved last. */
u32 swapRaceVolumes(nfs::App* app)
{
    u32 volume;
    std::uint8_t toSettings = byte(app, kRaceVolumesToSettings);
    if (toSettings != 0)
    {
        volume = gameSettings(app).effectsVolume;
        put(app, kRaceEffectsVolume, volume);
        volume = gameSettings(app).engineVolume;
        gameSettings(app).effectsVolume = 0;
        put(app, kRaceEngineVolume, volume);
        gameSettings(app).engineVolume = 0;
        toSettings = 0;
    }
    else
    {
        volume = at(app, kRaceEffectsVolume);
        gameSettings(app).effectsVolume = volume;
        volume = at(app, kRaceEngineVolume);
        toSettings = 1;
        gameSettings(app).engineVolume = volume;
    }
    putByte(app, kRaceVolumesToSettings, toSettings);
    return volume;
}

/* Whether the driver draws on a 3D card: 0 for the software renderers, 1 for
 * the others, as the driver starts (0x4b59c0, startDriverNative); 0 too while
 * the Z-buffer is off (hudStates).  With it clear the polygons are sorted by
 * 0x4c7480, not into depth buckets. */
constexpr u32 kDriverOnCard = 0x7a3a60;

/* The depth offsets, 10 floats from 0x7dcfdc, each handed to the code that
 * draws one kind of thing, or added to or taken from a depth by it:
 *   +0x00  the mean depth a polygon is bucketed by (depthBucketsNative, 0x4c7400, 0x4c7480)
 *   +0x04  taken from the lights' and the shadow's depths (0x4b81a0, 0x4b8740, 0x4b9bc0)
 *   +0x08, +0x0c, +0x14, +0x18  each to 0x4c7790 in a view's pass (viewPassNative, 0x41c1a0)
 *   +0x10  0x4c6f00
 *   +0x1c  to 0x4c7940, twice, in a view's pass
 *   +0x20  the lights' glows and the headlights' beams (0x491190, 0x492370, 0x492980)
 *   +0x24  0x494170, 0x4cc5c0 */
constexpr u32 kDepthOffsets = 0x7dcfdc;
constexpr u32 kFloat4 = 0x40800000, kFloat5Half = 0x40b00000, kFloat6 = 0x40c00000;
constexpr u32 kFloat9Half = 0x41180000, kFloat10 = 0x41200000;

/* 0x4c7a60: the depth offsets for the driver (kDriverOnCard): on a card most
 * are 0, the far ones 10 and 6; in software, 9.5 nearly throughout. */
void depthOffsetsSet(nfs::App* app)
{
    if (at(app, kDriverOnCard) == 0)
    {
        put(app, kDepthOffsets + 0x08, 0);
        put(app, kDepthOffsets + 0x0c, 0);
        put(app, kDepthOffsets + 0x10, kFloat5Half);
        put(app, kDepthOffsets + 0x04, kFloat9Half);
        put(app, kDepthOffsets + 0x24, kFloat9Half);
        put(app, kDepthOffsets + 0x20, kFloat9Half);
        put(app, kDepthOffsets + 0x18, kFloat9Half);
        put(app, kDepthOffsets + 0x14, kFloat5Half);
        put(app, kDepthOffsets + 0x00, kFloat9Half);
        put(app, kDepthOffsets + 0x1c, kFloat4);
    }
    else
    {
        put(app, kDepthOffsets + 0x10, kFloat6);
        put(app, kDepthOffsets + 0x04, 0);
        put(app, kDepthOffsets + 0x24, 0);
        put(app, kDepthOffsets + 0x20, 0);
        put(app, kDepthOffsets + 0x0c, 0);
        put(app, kDepthOffsets + 0x08, 0);
        put(app, kDepthOffsets + 0x18, kFloat6);
        put(app, kDepthOffsets + 0x1c, kFloat4);
        put(app, kDepthOffsets + 0x14, kFloat10);
        put(app, kDepthOffsets + 0x00, kFloat10);
    }
}

/* How the sun lights a car's vertices (0x49da30, native_vertices.cpp's
 * shadeNormalsNative): the normals dotted with the sun's direction, and each of
 * red, green and blue the base colour plus the dot times the slope, capped.
 * The sun's colour as it was given (0x49d8f0) makes the cap (twice it, 255
 * at most) and the slope (the cap less the base). */
constexpr u32 kSunShadingMode = 0x55e69c;     // 0x49d750's; 0x49de20 does otherwise when it is 1
constexpr u32 kSunDirection = 0x55e6a0;       // three floats, x y z (0x49d760)
constexpr u32 kSunRed = 0x55e6ac, kSunGreen = 0x55e6b0, kSunBlue = 0x55e6b4;  // the colour given
constexpr u32 kSunBaseRed = 0x55e6b8, kSunBaseGreen = 0x55e6bc, kSunBaseBlue = 0x55e6c0;
constexpr u32 kSunCapRed = 0x55e6c4, kSunCapGreen = 0x55e6c8, kSunCapBlue = 0x55e6cc;
constexpr u32 kSunSlopeRed = 0x55e6d0, kSunSlopeGreen = 0x55e6d4, kSunSlopeBlue = 0x55e6d8;
// The two colours 0x49d800 sets (darkened by the glare): a polygon's
// without its flag 8, and with it (0x49de20, into the vertex's +0x74).
constexpr u32 kSunPlainColour = 0x55e6dc, kSunFlaggedColour = 0x55e6e0;
constexpr u32 kSunAlpha = 0x55e6e4;           // alpha in the top byte (0x49d720's alpha)
constexpr u32 kSunAlphaMask = 0x55e6e8;       // 0x49d720's mask in the top byte, over 0xffffff
constexpr u32 kSunMatrix = 0x55e6ec;          // three rows of three floats
constexpr u32 kFloatOne = 0x3f800000, kFloatMinusOne = 0xbf800000;

/* 0x49d640's work: the sun's lighting back to the game's defaults: straight down,
 * a mid grey sun (127) on no base colour, so caps and slopes of 255; the
 * plain colour grey, the flagged one white, alpha opaque; its matrix the
 * identity.  The writes in the order the code makes them. */
void sunLightingReset(nfs::App* app)
{
    put(app, kSunGreen, 0x7f);
    put(app, kSunBlue, 0x7f);
    put(app, kSunRed, 0x7f);
    put(app, kSunBaseRed, 0);
    put(app, kSunBaseGreen, 0);
    put(app, kSunBaseBlue, 0);
    put(app, kSunFlaggedColour, 0xffffffff);
    put(app, kSunAlpha, 0xff000000);
    // The matrix: the identity, row by row.
    put(app, kSunMatrix, kFloatOne);
    put(app, kSunMatrix + 0x04, 0);
    put(app, kSunMatrix + 0x08, 0);
    put(app, kSunMatrix + 0x0c, 0);
    put(app, kSunMatrix + 0x10, kFloatOne);
    put(app, kSunMatrix + 0x14, 0);
    put(app, kSunMatrix + 0x18, 0);
    put(app, kSunMatrix + 0x1c, 0);
    put(app, kSunMatrix + 0x20, kFloatOne);
    put(app, kSunShadingMode, 0);
    put(app, kSunDirection, 0);
    put(app, kSunDirection + 8, 0);
    put(app, kSunCapRed, 0xff);
    put(app, kSunCapGreen, 0xff);
    put(app, kSunCapBlue, 0xff);
    put(app, kSunSlopeRed, 0xff);
    put(app, kSunSlopeGreen, 0xff);
    put(app, kSunSlopeBlue, 0xff);
    put(app, kSunAlphaMask, 0x7fffffff);
    put(app, kSunPlainColour, 0x7f7f7f7f);
    put(app, kSunDirection + 4, kFloatMinusOne);
}

/* The race's handling tunings, 0x5efda8 to 0x5efde8: dwords, floats but two,
 * each read by the car's physics where named; what each stands for is known
 * only for the last two.
 *   +0x00 1.0      0x42b7b0, with the car's +0x4f8
 *   +0x04 -0.04    0x42b7b0
 *   +0x08 0.15     0x42b7b0, with the car's +0x4f8
 *   +0x0c -0.0035  0x42b7b0, with the car's +0x4e8
 *   +0x10 1.2      0x42bcb0
 *   +0x14 3.0      0x42bcb0
 *   +0x18 700      0x429260, into the car's +0x8a0 (an integer)
 *   +0x1c 175      0x429260, into the car's +0x8a0 (an integer)
 *   +0x20 0        0x428970, as it clears the car's +0x924 (its cornering load)
 *   +0x24 5        0x428f90, 0x429100: a multiplier (imul)
 *   +0x28 1.5      0x40bd80, 0x428f90, 0x429100
 *   +0x2c 0.98     read by no address of its own
 *   +0x30 0.87     0x4a1610, 0x4a2830: compared with
 *   +0x34 0.5      0x4a1610, 0x4a1ce0: compared with
 *   +0x38 1/240    kSteerScale (native_controls_race.cpp): the steering's
 *   +0x3c 1/160    kSpringScale: the body roll spring's, against the cornering load
 *   +0x40 10.0     read by no address of its own */
constexpr u32 kHandlingTunings = 0x5efda8;

/* 0x42c590: the race's handling tunings set to the game's own (above), in the
 * order its code writes them.  What the code leaves in eax: +0x2c's bits. */
u32 resetHandlingTunings(nfs::App* app)
{
    put(app, kHandlingTunings + 0x10, 0x3f99999a);
    put(app, kHandlingTunings + 0x14, 0x40400000);
    put(app, kHandlingTunings + 0x00, 0x3f800000);
    put(app, kHandlingTunings + 0x04, 0xbd23d70a);
    put(app, kHandlingTunings + 0x08, 0x3e19999a);
    put(app, kHandlingTunings + 0x0c, 0xbb67ff58);
    put(app, kHandlingTunings + 0x18, 0x2bc);
    put(app, kHandlingTunings + 0x1c, 0xaf);
    put(app, kHandlingTunings + 0x20, 0);
    put(app, kHandlingTunings + 0x24, 5);
    put(app, kHandlingTunings + 0x28, 0x3fc00000);
    put(app, kHandlingTunings + 0x2c, 0x3f7ae148);
    put(app, kHandlingTunings + 0x30, 0x3f5eb852);
    put(app, kHandlingTunings + 0x34, 0x3f000000);
    put(app, kHandlingTunings + 0x40, 0x41200000);
    put(app, kHandlingTunings + 0x38, 0x3b888889);
    put(app, kHandlingTunings + 0x3c, 0x3bcccccd);
    return 0x3f7ae148;
}
}  // namespace decompiled
}  // namespace nfs3hp
