#include "native_frontend_moviedisplay.h"
#include "native_frontend.h"
#include "port_sound_effects.h"

#include "os_video.h"

#include <nfs3hp.h>
#include <cstdint>
#include "native_arena.h"

/* What is left of the movies' display that the native player (native_movie.cpp) still
 * calls, and the integer projection that sat beside it in the address map, decompiled:
 *
 *   the movie's display  its place and quality kept (0x4df1f0, called whenever a
 *                        movie opens), the overlay surface let go (0x4df310), the way
 *                        frames reach the screen (0x4df340) and the two records of
 *                        the screen they read (0x4eba80, 0x4eba90);
 *   the projection       the screen rectangle and the focal lengths of the game's older
 *                        integer projection (0x4fd280, 0x4fd2b0, 0x4fd3f0).
 *
 * The player's body behind madPlay, the 16-bit surface path behind showFrame
 * and EA's stream and file libraries stay the game's code.
 *
 * Plan step 5: each function a typed core in frontend::moviedisplay (native_frontend_moviedisplay.h), in a frame
 * of its own where the game's function has one.  A core of this file calls another as C++; the
 * rest of the game's functions are called as C++ too. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;

// What 0x4df1f0 keeps of the display.
constexpr u32 kDisplayDevice = 0x8ca2c0;   // the screen's device the surface was made for
constexpr u32 kDisplayHeight = 0x8ca2c4;
constexpr u32 kDisplaySurface = 0x8ca2c8;  // the overlay surface, 0 for none
constexpr u32 kDisplayQuality = 0x8ca2cc;
constexpr u32 kDisplayWidth = 0x8ca2d0;
constexpr u32 kDisplayMode = 0x8ca2d4;
constexpr u32 kDisplayTicks = 0x8ca2d8;
constexpr u32 kDisplayY = 0x8ca2dc;
constexpr u32 kDisplayX = 0x8ca2e0;

// The ways a frame reaches the screen.
constexpr u32 kModeOverlay = 0;    // the card's overlay
constexpr u32 kModeStretched = 1;  // the card's stretching blit
constexpr u32 kModeSoftware = 2;   // converted to the 16-bit surface

constexpr u32 kScreenDevice = 0x9f3d3c;
constexpr u32 kDirectDraw = 0x9f38d0;

// The card's capabilities the movies ask for, dwCaps' second byte.
constexpr std::uint8_t kCapsOverlay = 0x01, kCapsOverlayCantClip = 0x02;
constexpr std::uint8_t kCapsBlit = 0x20, kCapsBlitStretch = 0x40;

// The integer projection.
constexpr u32 kHalfWidth = 0x564424, kHalfHeight = 0x564428;
constexpr u32 kCentreX = 0x56442c, kCentreY = 0x564430;
constexpr u32 kEdgeX = 0x564434, kEdgeY = 0x564438;
constexpr u32 kFocalX = 0x56443c, kFocalY = 0x564440;
constexpr u32 kAngleX = 0x564448, kAngleY = 0x56444c;
constexpr u32 kAspect = 0x564450;      // 16.16: the y focal length from the x one's
constexpr u32 kSineTable = 0x5672ac;   // a quarter turn, 0x100 steps, both ends

// A whole turn is 0x400 of the projection's angles.
constexpr u32 kQuarterTurn = 0x100;
constexpr s32 kDegreesInTurn = 0x168;
constexpr unsigned kTurnBits = 10;

/* The game's sine: the quarter table reflected by the angle's bit 8, negated by its
 * bit 9.  The angle's higher bits are not looked at. */
u32 tableSine(const Arena& arena, u32 angle)
{
    const bool reflected = (angle & 0x100) != 0;
    const bool negative = (angle & 0x200) != 0;
    const u32 step = reflected ? 0x100 - (angle & 0xff) : angle & 0xff;
    const u32 value = arena.dword(kSineTable + 4 * step);
    return negative ? u32(0) - value : value;
}

/* idiv of a sign-extended dividend, as the game's code does it. */
struct Division
{
    u32 quotient;
    u32 remainder;
};

Division divide(u32 dividend, u32 divisor)
{
    const std::int64_t wide = std::int64_t(s32(dividend));
    const std::int64_t by = std::int64_t(s32(divisor));
    return { u32(wide / by), u32(wide % by) };
}

/* A whole number of degrees as the projection's angle, cut towards zero. */
u32 degreesToAngle(u32 degrees)
{
    return u32(s32(degrees << kTurnBits) / kDegreesInTurn);
}

}

/* 0x4eba80: the screen's device, as DirectDraw's library keeps it. */
nfs::u32 frontend::moviedisplay::screenDevice(App* app)
{
    Arena arena(app);
    return arena.dword(kScreenDevice);
}

/* 0x4eba90: DirectDraw's object. */
nfs::u32 frontend::moviedisplay::directDraw(App* app)
{
    Arena arena(app);
    return arena.dword(kDirectDraw);
}

/* 0x4df340: the way a frame reaches the screen, which the player looks at to know
 * whether it decodes the frames nothing is predicted from. */
nfs::u32 frontend::moviedisplay::displayMode(App* app)
{
    Arena arena(app);
    return arena.dword(kDisplayMode);
}

/* 0x4df310: the overlay surface let go, when the screen's device is still the one it
 * was made for. */
nfs::u32 frontend::moviedisplay::displayClose(App* app)
{
    Arena arena(app);
    const u32 device = screenDevice(app);
    if (device != arena.dword(kDisplayDevice))
        return device;
    const u32 surface = arena.dword(kDisplaySurface);
    if (surface == 0)
        return device;
    // Its references left: none, it is gone.
    os::video::closeSurface(surface);
    arena.setDword(kDisplaySurface, 0);
    return 0;
}

/* 0x4df1f0: a movie's display opened: x in eax, y in edx, the frame's width in ebx and
 * height in ecx, its quality and "software" on the stack.  Software, as the game's only
 * caller always asks (0x4960e0 pushes 1), keeps to the 16-bit surface; otherwise the
 * card's capabilities choose.  Eax, ebx, ecx and edx stay as the original leaves them. */
nfs::u32 frontend::moviedisplay::displayOpen(App* app, u32 x, u32 y, u32 width, u32 height,
                                       u32 quality, u32 software)
{
    Arena arena(app);
    displayClose(app);
    arena.setDword(kDisplayX, x);
    arena.setDword(kDisplayY, y);
    arena.setDword(kDisplayWidth, width);
    arena.setDword(kDisplayHeight, height);
    arena.setDword(kDisplayTicks, 0);
    arena.setDword(kDisplayDevice, 0);
    arena.setDword(kDisplayQuality, quality);
    arena.setDword(kDisplayMode, kModeSoftware);
    if (software != 0)
        return quality;

    moviedisplay::directDraw(app);
    // The card's capabilities (always had, 0): the port's display has no blits or overlays.
    const std::uint8_t caps = 0;
    // The byte read into ah, over the 0 GetCaps answered.
    const u32 capsInAh = u32(caps) << 8;
    if ((caps & kCapsBlit) != 0 && (caps & kCapsBlitStretch) != 0)
    {
        arena.setDword(kDisplayMode, kModeStretched);
        return capsInAh;
    }
    // And into dh, over what GetCaps left there.
    if ((caps & kCapsOverlay) != 0 && (caps & kCapsOverlayCantClip) != 0)
    {
        arena.setDword(kDisplayMode, kModeOverlay);
        return 0;
    }
    return capsInAh;
}

/* 0x4fd280: the projection's centre on the screen at eax, edx, and its far edges
 * from the half sizes it has.  Eax and edx stay as the original leaves them. */
nfs::u32 frontend::moviedisplay::projectionCentre(App* app, u32 x, u32 y)
{
    Arena arena(app);
    arena.setDword(kCentreX, x);
    arena.setDword(kEdgeX, x + arena.dword(kHalfWidth));
    const u32 halfHeight = arena.dword(kHalfHeight);
    arena.setDword(kCentreY, y);
    const u32 edgeY = y + halfHeight;
    arena.setDword(kEdgeY, edgeY);
    return halfHeight;
}

/* 0x4fd2b0: the projection's view: the horizontal half angle in eax, the vertical in
 * edx, the width in ebx and the height in ecx.  Each focal length is half the view over
 * the tangent of its angle, by the game's sine table, the vertical one negative.  With
 * no vertical angle it comes from the horizontal focal length and the aspect, and the
 * vertical angle from it.  Eax, ebx, ecx and edx stay as the original leaves them. */
nfs::u32 frontend::moviedisplay::projectionView(App* app, u32 angleX, u32 angleY, u32 width, u32 height)
{
    Arena arena(app);
    arena.setDword(kAngleY, angleY);
    const u32 halfWidth = u32(s32(width) >> 1);
    arena.setDword(kAngleX, angleX);
    arena.setDword(kEdgeX, arena.dword(kCentreX) + halfWidth);
    const u32 halfHeight = u32(s32(height) >> 1);
    arena.setDword(kHalfWidth, halfWidth);
    arena.setDword(kHalfHeight, halfHeight);
    arena.setDword(kEdgeY, arena.dword(kCentreY) + halfHeight);

    const u32 scaledX = halfWidth * tableSine(arena, angleX + kQuarterTurn);
    const u32 sineX = tableSine(arena, angleX);
    const Division focalX = divide(scaledX, sineX);
    arena.setDword(kFocalX, focalX.quotient);

    if (angleY != 0)
    {
        const u32 scaledY = u32(0) - tableSine(arena, angleY + kQuarterTurn) * halfHeight;
        const u32 sineY = tableSine(arena, angleY);
        const Division focalY = divide(scaledY, sineY);
        arena.setDword(kFocalY, focalY.quotient);
        return focalY.quotient;
    }

    // 16.16 times, rounded by the bit shifted out.
    const std::int64_t product = std::int64_t(s32(focalX.quotient)) * std::int64_t(s32(arena.dword(kAspect)));
    const u32 low = u32(product), high = u32(std::uint64_t(product) >> 32);
    const u32 focalY = (high << 16) + (low >> 16) + ((low >> 15) & 1);
    const u32 negative = u32(0) - focalY;
    arena.setDword(kFocalY, negative);
        const u32 angle = port::vectorAngle(app, std::int32_t(negative), std::int32_t(halfHeight));
    arena.setDword(kAngleY, angle);
    return angle;
}

/* 0x4fd3f0: the projection's view with its half angles in degrees, eax and edx, the
 * width in ebx and the height in ecx; eax what 0x4fd2b0 gives.  What that leaves in ebx,
 * ecx and edx its callers do not read: 0x4f8930 restores them, 0x4dbce0 loads what it
 * uses again (Watcom's callers read eax alone). */
nfs::u32 frontend::moviedisplay::projectionViewDegrees(App* app, u32 degreesX, u32 degreesY, u32 width,
                                                 u32 height)
{
    const u32 angleY = degreesToAngle(degreesY);
    const u32 angleX = degreesToAngle(degreesX);
    return projectionView(app, angleX, angleY, width, height);
}

}
