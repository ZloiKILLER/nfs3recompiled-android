#include "game_settings.h"
#include "native_aiplan.h"
#include "native_carstate.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_arena.h"
#include "native_trackdata.h"
#include "native_vertices.h"

#include <array>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <type_traits>
#include <utility>

#include "race_float.h"

/* The race's cameras, native whole.  The game's code calls each function here by name.
 *
 * Each player (0, or 1 in a split screen: the code takes an index as
 * `index & 1` only where the race's mode [0x6fd3b0] is 1, else 0) has a camera of
 * each of 25 modes, records of 0x134 bytes the table at 0x552ec8 points at
 * (mode * 8 + player * 4), the one in use at 0x5e10b0 + player * 4 and one
 * that overrides it, if any, at 0x5e10b8.  A camera's record: its mode (+0),
 * the car it rides with (+4), the car it looks at (+8), its player (+0xc),
 * its place (+0x14), its orientation (+0x2c, 9 floats), its height (+0x50),
 * its zoom (+0x54), 25 flags of the modes it may hand over to (+0x58), its
 * place on the track (+0x74, 30 dwords), the track's node it keeps to (+0xec)
 * and the mode's own settings from +0xf0 on -- which constraints it keeps to
 * (+0xf4 the track's walls, +0xf8 the other cars, +0x104 the head's turn,
 * +0x108 looking at its target) and the mode's numbers (+0x110 to +0x130).
 * A car's record: its place (+0x98), its orientation (+0xc0), its node on the
 * track (+0x84), its speed (+0x7c0 in the car's physics, at +4).  The track's
 * nodes are 0x24 bytes at [0x5dd948], [0x5dd940] of them.  0x552ff4 is each
 * player's mark that its camera changed; 0x5dd950 each player's view, 0x60
 * bytes.
 *
 * Each is a typed function under a name of its own, the typed cores other files call declared in
 * native_carstate.h.  They call each other as C++, and other typed files' functions as C++ too
 * (their headers).  Their locals are C++'s.  The x87's arithmetic is fp's, in the code's
 * order of operands, a float kept where the code stores one; a status word the code leaves in eax
 * is fp::compare's.  The two switches go by the targets nfs3.exe's tables hold (0x422a7c,
 * 0x422c88). */
namespace nfs3hp
{
namespace carstate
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
using App = nfs::App;
using Float = nfs::Extended;

// The race's mode (1 a split screen); the cameras in use and those overriding them; the
// cameras of each mode; each player's mark of a change.
constexpr u32 kCamera = 0x5e10b0, kOverride = 0x5e10b8;
constexpr u32 kCameras = 0x552ec8;
constexpr u32 kChanged = 0x552ff4;
// The cars, their count; the track's nodes and their count; each player's view.
constexpr u32 kCars = 0x5efac8, kCarCount = 0x5efd9c;
constexpr u32 kNodeCount = 0x5dd940, kNodes = 0x5dd948;
constexpr u32 kViews = 0x5dd950;
// Each player's car (by the second player's index, 0x6fd4f4), its record.
constexpr u32 kPlayerCars = 0x5efa48;
// The x87's loads, as the code has them.
Float f32(App* app, u32 a) { return Float(app->getMemory<float>(a)); }
Float f64(App* app, u32 a) { return Float(app->getMemory<double>(a)); }

// A blend between two cameras' mode, whose record keeps the mode it goes to (+0x11c).
constexpr u32 kBlend = 0x13;
// Each player's mode-0x13 record, the blend's state.
constexpr u32 kBlendRecord = 0x552f60;
// The cycle of modes: each mode's next (25 dwords), and the next of the player's four choices.
constexpr u32 kCycle = 0x5e103c, kCycleChoice = 0x5e10c0;
// Each player's mark around a mode's sound.
constexpr u32 kSoundMark = 0x5e1010;
// A camera's fields: its mode, car, target, player, place, orientation, roll, zoom, its place
// on the track, its node; the blend's target mode.
constexpr u32 kCamMode = 0, kCamCar = 4, kCamTarget = 8, kCamPlayer = 0xc, kCamPlace = 0x14,
                kCamOrientation = 0x2c, kCamRoll = 0x50, kCamZoom = 0x54, kCamTrackPlace = 0x74, kCamNode = 0xec,
                kCamBlendTarget = 0x11c;
// A car's place and orientation.
constexpr u32 kCarPlace = 0x98, kCarOrientation = 0xc0;

/* A player's index as the cameras take it: its own in a split screen (the race's mode 1), else 0. */
u32 playerIndex(App* app, u32 player)
{
    return gameSettings(app).playMode == 1 ? player & 1 : 0;
}

u32 cameraInUse(App* app, u32 player) { return at(app, kCamera + player * 4); }
u32 overridingCamera(App* app, u32 player) { return at(app, kOverride + player * 4); }

/* The camera that counts for the player: the one overriding, else the one in use. */
u32 activeCamera(App* app, u32 player)
{
    const u32 camera = overridingCamera(app, player);
    return camera != 0 ? camera : cameraInUse(app, player);
}

/* A camera's mode, 0 for none. */
u32 modeOf(App* app, u32 camera) { return camera != 0 ? at(app, camera + kCamMode) : 0; }

/* The active camera's mode: the overriding one's, the one in use's, or 0. */
u32 activeMode(App* app, u32 player)
{
    const u32 camera = overridingCamera(app, player);
    return camera != 0 ? at(app, camera + kCamMode) : modeOf(app, cameraInUse(app, player));
}

/* Player's camera of a mode. */
u32 cameraOfMode(App* app, u32 player, u32 mode) { return at(app, kCameras + mode * 8 + player * 4); }

/* A float through the x87, as fld and fstp move it: a signalling NaN comes out quiet. */
void copyFloat(App* app, u32 to, u32 from) { app->getMemory<float>(to) = float(f32(app, from)); }
void putFloat(App* app, u32 a, float f) { app->getMemory<float>(a) = f; }

u32 bitsOf(float f)
{
    u32 bits;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

float floatOf(u32 bits)
{
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

Float floatFromBits(u32 bits) { return Float(floatOf(bits)); }

/* The word at `a` as a float, its bits as they are (mov, not fld: a signalling NaN stays one). */
float wordAsFloat(App* app, u32 a) { return floatOf(at(app, a)); }

/* A float the caller holds as its word, and a word put into one, as mov moves them. */
u32 wordOf(const float& f)
{
    u32 bits;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

void putWord(float& f, u32 bits) { std::memcpy(&f, &bits, sizeof bits); }

/* 0x4dbde0 (simviews's): the view set; what it leaves in eax. */
u32 setView(App* app, u32 view)
{
    return frontend::simviews::setView(app, view);
}

/* 0x426450 (simopponents's): mode's sound for the player. */
void modeSound(App* app, u32 mode, u32 player)
{
    frontend::simopponents::cameraStep(app, mode, player);
}

/* An int's size as the code has it: the lowest int stays itself. */
u32 magnitude(u32 value)
{
    return s32(value) < 0 ? 0u - value : value;
}

// This file's own, defined below, as C++.
u32 putCameraMode(App* app, u32 player, u32 mode);
u32 putOverrideMode(App* app, u32 player, u32 mode);
void buildCycle(App* app);

void updateView(App* app, u32 player, u32 view, u32 flag);

/* 0x421380's: the view of the camera: updated (its flag at +0, its player +4, the view +8 --
 * updateView), then set (0x4dbde0); eax as that leaves it. */
u32 viewOfCamera(App* app, u32 view)
{
    updateView(app, at(app, view + 4), view + 8, at(app, view));
    return setView(app, view);
}

}  // namespace

namespace
{

// A screen camera's (mode 8) frustum and corners, and the view's they are copied to.
constexpr u32 kScreenCamera = 8;

/* 0x4213b0's: the view set (0x4dbde0); where its player's camera is of mode 8, the view's frustum
 * (0x56009c..) and its corners (0x564434..) from the camera's own (0x5e1020..); the player's mark
 * of a change cleared; eax the view's player, as the code leaves it. */
u32 screenView(App* app, u32 view)
{
    setView(app, view);
    const u32 camera = cameraInUse(app, at(app, view + 4));
    if (camera != 0 && at(app, camera + kCamMode) == kScreenCamera)
    {
        copyFloat(app, 0x56009c, 0x5e1020);
        put(app, 0x56443c, at(app, 0x5e10a0));
        copyFloat(app, 0x5600a0, 0x5e1038);
        put(app, 0x564440, at(app, 0x5e1034));
        copyFloat(app, 0x5600a4, 0x5e102c);
        put(app, 0x564434, at(app, 0x5e1024));
        copyFloat(app, 0x5600a8, 0x5e1030);
        put(app, 0x564438, at(app, 0x5e1028));
    }
    const u32 player = at(app, view + 4);
    put(app, kChanged + player * 4, 0);
    return player;
}

}  // namespace

namespace
{

/* 0x421450's: the view kept (0x552ec4) and set the way `how` says: 0 by its camera, 2 as a
 * screen's, any other not at all; eax as the one taken leaves it, else the view. */
u32 chooseHow(App* app, u32 view, u32 how)
{
    put(app, 0x552ec4, view);
    if (how == 0)
        return viewOfCamera(app, view);
    if (how == 2)
        return screenView(app, view);
    return view;
}

}  // namespace

namespace
{

// The speed bands (nfs3.exe 0x4212b0) and the chase's state: each player's band, node
// ahead and a mark.
constexpr u32 kSpeedBands[8] = {0x00040000, 0x000a0000, 0x00140000, 0x00280000, 0x003c0000, 0x00500000, 0x00700000, 0x008c0000};
constexpr u32 kChaseBand = 0x553014, kChaseNode = 0x55300c, kChaseMark = 0x553004;
// A camera's car's physics: its slice of the track, its speed.
constexpr u32 kPhysSlice = 0x1c, kPhysSpeed = 0x7c0;

/* 0x421490's: player's chase camera's node ahead: the car's speed (scaled by 0x536e04) placed
 * among the bands (their index kept), and the node 3, 5 or 7 on from the car's (or 3 back, below
 * the first band) kept, wrapped round the track; the mark cleared.  Returns the node.  The code
 * looks up the bands in its frame's copy with no end: past the last band it would read its saved
 * registers, which only a speed past 0x8c0000 reaches, more than any car has; here it stops at
 * the last. */
u32 chaseNode(App* app, u32 player)
{
    const u32 physics = at(app, cameraInUse(app, player) + kCamCar);
    const s32 speed = fp::toInteger<s32>(fp::mul(f32(app, physics + kPhysSpeed), f64(app, 0x536e04)));
    const u32 index = playerIndex(app, player);
    const auto band = [&](u32 i) { return kSpeedBands[i]; };
    u32 level = 0;
    while (level < 7 && speed > s32(band(level + 1)))
        ++level;
    put(app, kChaseBand + index * 4, level);
    const s32 past = s32(u32(speed) - band(level));
    const u32 slice = at(app, physics + kPhysSlice);
    const u32 count = at(app, kNodeCount);
    u32 node;
    if (past < 0)
    {
        node = slice - 3;
        if (s32(node) < 0)
            node += count;
    }
    else
    {
        node = slice + (past < 0x30000 ? 3 : past < 0x140000 ? 5 : 7);
        if (s32(node) >= s32(count))
            node -= count;
    }
    put(app, kChaseNode + index * 4, node);
    put(app, kChaseMark + index * 4, 0);
    return node;
}

}  // namespace

namespace
{

/* 0x421570's: the orientation turned about its up axis into `to`: its first and last rows
 * negated (through the x87), the middle one copied as its bits are; each read just before its
 * write. */
void turnedAround(const float* from, float* to)
{
    for (const u32 k : {0u, 1u, 2u})
        to[k] = float(-Float(from[k]));
    for (const u32 k : {3u, 4u, 5u})
        std::memcpy(&to[k], &from[k], sizeof to[k]);
    for (const u32 k : {6u, 7u, 8u})
        to[k] = float(-Float(from[k]));
}

void turnedAround(App* app, u32 from, u32 to)
{
    turnedAround(vertices::vec::floats(app, from), vertices::vec::floats(app, to));
}

}  // namespace

namespace
{

// The race's cars and the cops' count; each player's pursuit's record.
constexpr u32 kRaceCarCount = 0x5efd98, kCopCount = 0x5efda4, kPursuits = 0x552f50;
constexpr u32 kPursuitMode = 0x11;

/* 0x4215c0's: player's cameras put on the car (if it is one of the race's): a pursuit's radio
 * stopped, the mode's sound (0x426310), the change marked where the car is another, and each camera
 * of modes 1 to 24 given the car, its place and its orientation; then mode 3.  eax as the code
 * leaves it: the cars' count where the car is none of them, else as putCameraMode leaves it. */
u32 attach(App* app, u32 player, u32 car)
{
    const u32 index = playerIndex(app, player);
    const u32 cars = at(app, kCopCount) + at(app, kRaceCarCount);
    if (s32(car) >= s32(cars))
        return cars;
    if (activeMode(app, index) == kPursuitMode)
    {
        const u32 pursuit = at(app, kPursuits + index * 4);
        const u32 animation = at(app, pursuit + 0x118);
        if (animation != 0xffffffff)
        {
            aiplan::endAnimation(app, animation);
            put(app, pursuit + 0x118, 0xffffffff);
        }
    }
    frontend::simopponents::cameraBackFromWait(app, index);
    for (const u32 field : {kCamTarget, kCamCar})
        if (at(app, activeCamera(app, index) + field) != at(app, kCars + car * 4))
            put(app, kChanged + index * 4, 1);
    for (u32 mode = 1; mode < 0x19; ++mode)
    {
        const u32 camera = cameraOfMode(app, index, mode);
        const u32 record = at(app, kCars + car * 4);
        put(app, camera + kCamCar, record);
        put(app, camera + kCamTarget, record);
        copyFloat(app, camera + kCamPlace, record + kCarPlace);
        copyFloat(app, camera + kCamPlace + 4, at(app, camera + kCamCar) + kCarPlace + 4);
        copyFloat(app, camera + kCamPlace + 8, at(app, camera + kCamCar) + kCarPlace + 8);
        const u32 from = at(app, camera + kCamCar) + kCarOrientation;
        for (u32 k = 0; k < 0x24; k += 4)
            put(app, camera + kCamOrientation + k, at(app, from + k));
    }
    return putCameraMode(app, index, 3);
}

}  // namespace

namespace
{

// A camera's mode's constraints: the head's turn (1 by the steering, else by the other axis), the
// track's walls, the other cars, looking at its target.
constexpr u32 kCamHead = 0x104, kCamWalls = 0xf4, kCamCars = 0xf8, kCamLooks = 0x108;
// The identity orientation.
constexpr u32 kIdentity = 0x564498;

/* 0x421730's: the cockpit camera's head turned with the car's steering: the steering (its physics'
 * +0x920 and +0x924, by the head's mode) scaled (0x536e0c, 0x536e10; more past 60 at +0x5a4,
 * compared as bits as the code does), the turn's matrices about two axes (of the identity),
 * multiplied into the camera's orientation (0x4e0280).  (The eax the code leaves, an address in its
 * frame, no caller reads.) */
void turnHead(App* app, u32 camera)
{
    const u32 physics = at(app, camera + kCamCar);
    u32 a, b, other;
    if (at(app, camera + kCamHead) == 1)
    {
        other = b = at(app, physics + 0x924);
        a = bitsOf(float(fp::mul(f32(app, physics + 0x920), f32(app, 0x536e0c))));
    }
    else
    {
        other = a = at(app, physics + 0x920);
        b = bitsOf(float(fp::mul(f32(app, physics + 0x924), f32(app, 0x536e10))));
    }
    if (s32(at(app, physics + 0x5a4)) > 0x42700000)
        b = bitsOf(float(fp::mul(floatFromBits(b), f32(app, 0x536e10))));
    // The turns' angles as the code pushes them: simviews's take their addresses.
    const float* const identity = vertices::vec::floats(app, kIdentity);
    const float aboutLast = floatOf(b);
    float lastRowTurn[9];
    frontend::simviews::host::turnAboutLastRow(app, identity, &aboutLast, lastRowTurn);
    const float aboutFirst = float(fp::add(floatFromBits(a), f32(app, camera + kCamRoll)));
    float firstRowTurn[9];
    frontend::simviews::host::turnAboutFirstRow(app, identity, &aboutFirst, firstRowTurn);
    // The two turns' matrices multiplied, and into the orientation.
    float both[9];
    vertices::vec::multiply(lastRowTurn, firstRowTurn, both);
    float* const orientation = vertices::vec::floats(app, camera + kCamOrientation);
    vertices::vec::multiply(both, orientation, orientation);
}

}  // namespace

/* 0x4217e0's: the track's node player's camera keeps to: of the active camera -- for a blend
 * the camera of the mode it goes to -- its own node, or where that is negative its +0x84. */
u32 nodeOfCamera(App* app, u32 player)
{
    const u32 camera = activeMode(app, player) == kBlend
                             ? cameraOfMode(app, player, at(app, activeCamera(app, player) + kCamBlendTarget))
                             : activeCamera(app, player);
    const u32 node = at(app, camera + kCamNode);
    return s32(node) >= 0 ? node : at(app, camera + 0x84);
}

namespace
{

/* 0x421880's: camera's place on the track for its place (three floats): the place in the track's
 * fixed point (scaled by 0x536e14, a local), the car's place on the track (its physics' +0xc, 30
 * dwords) as the start, then found (0x41e420) and its node (0x41f6e0); eax as the last call leaves
 * it. */
u32 findTrackPlace(App* app, u32 camera, const float* place)
{
    u32 fixed[3];
    for (const u32 k : {0u, 1u, 2u})
        fixed[k] = u32(fp::toInteger<s32>(fp::mul(Float(place[k]), f64(app, 0x536e14))));
    const u32 from = at(app, camera + kCamCar) + 0xc, trackPlace = camera + kCamTrackPlace;
    for (u32 k = 0; k < 0x78; k += 4)
        put(app, trackPlace + k, at(app, from + k));
    u32* const onTrack = &app->getMemory<u32>(trackPlace);
    trackdata::host::followToNearest(app, fixed, onTrack);
    // Its eax is what findTrackPlace leaves.
    return trackdata::host::bringPlace(app, fixed, onTrack, 1);
}

}  // namespace

namespace
{

// A car's: shown (+0x89), wrecked (+0x88), its axes (+0xc0, +0xcc, +0xd8), its half sizes
// (+0x114..), its size (+0x120).
constexpr u32 kCarShown = 0x89, kCarWrecked = 0x88, kCarHalfSizes = 0x114, kCarSize = 0x120;

/* 0x4e01f0 (vertices'): the dot product of the vectors. */
Float dot(const float* a, const float* b)
{
    return Float(vertices::vec::dot(a, b));
}

/* An x87 fabs in the code's two steps: only a value under 0 is negated, the rest kept to the bit. */
float sizeOf(float value)
{
    return 0.0 > Float(value) ? float(-Float(value)) : value;
}

/* 0x421900's: the place kept out of the cars: of each of the race's cars shown and not wrecked
 * near enough (the distance to it against its size and a margin), the place in the car's axes;
 * inside the box of its half sizes (plus 0x536e24) and inside the ellipse of its sides, it is
 * pushed out sideways onto it (a square root) and back into the world by the car's axes
 * transposed.  (The eax the code leaves no caller reads.). */
void pushOutOfCars(App* app, float* place)
{
    for (u32 i = 0; s32(i) < s32(at(app, kCarCount)); ++i)
    {
        const u32 car = at(app, kCars + i * 4);
        const u8 shown = byte(app, car + kCarShown);
        if (shown == 0 || byte(app, car + kCarWrecked) != 0)
            continue;
        const Float reach = Float(double(fp::add(f32(app, car + kCarSize), f64(app, 0x536e1c))));  // kept as a double
        const Float distance =
            frontend::simopponents::host::quickDistanceOf(app, vertices::vec::floats(app, car + kCarPlace), place);
        if (distance > reach)
            continue;
        float way[3];
        for (u32 k = 0; k < 3; ++k)
            way[k] = float(fp::sub(Float(place[k]), f32(app, car + kCarPlace + k * 4)));
        const float* const orientation = vertices::vec::floats(app, car + kCarOrientation);
        const float a = float(dot(way, orientation));
        const float b = float(dot(way, orientation + 3));
        const float c = float(dot(way, orientation + 6));
        const Float margin = f32(app, 0x536e24);
        const float sx = float(fp::add(f32(app, car + kCarHalfSizes), margin));
        const float sy = float(fp::add(f32(app, car + kCarHalfSizes + 4), margin));
        const float sz = float(fp::add(margin, f32(app, car + kCarHalfSizes + 8)));
        const float sizeA = sizeOf(a), sizeB = sizeOf(b), sizeC = sizeOf(c);
        // Inside the box: each size under the box's (a NaN counts as under).
        if (Float(sizeA) >= Float(sx))
            continue;
        if (Float(sizeB) >= Float(sy))
            continue;
        if (Float(sizeC) >= Float(sz))
            continue;
        // The side it is pushed out to.
        const bool positive = !(0.0 >= Float(b));
        const float side = positive ? 1.0f : -1.0f;
        const Float across = fp::div(fp::mul(Float(c), Float(c)), fp::mul(Float(sz), Float(sz)));
        const Float ahead = fp::div(fp::mul(Float(a), Float(a)), fp::mul(Float(sx), Float(sx)));
        const float rest = float(fp::sub(1.0, fp::add(across, ahead)));
        if (0.0 > Float(rest))
            continue;
        const float root = float(
            frontend::simviews::squareRootOf(app, bitsOf(float(fp::mul(fp::mul(Float(sy), Float(sy)), Float(rest))))));
        if (Float(sizeB) >= Float(root))
            continue;
        // a and c as their bits are (mov), the pushed-out side through the x87.
        const float pushed[3] = {a, float(fp::mul(Float(root), Float(side))), c};
        float axes[9];
        vertices::vec::transpose(orientation, axes);
        const float x = float(dot(pushed, axes));
        const float y = float(dot(pushed, axes + 3));
        const float z = float(dot(pushed, axes + 6));
        place[0] = float(fp::add(f32(app, car + kCarPlace), Float(x)));
        place[1] = float(fp::add(f32(app, car + kCarPlace + 4), Float(y)));
        place[2] = float(fp::add(f32(app, car + kCarPlace + 8), Float(z)));
    }
}

}  // namespace

namespace
{
// A plane's height (0x4968a0): the code takes it off the x87's stack as wide as it is there,
// where vertices' core gives back a float.
// A camera's: following a car (+0x88) on a surface it knows (+0x8c), the car's side of the road
// (+0xe0), the car's four points (+0xc8..+0xd4, a vector each).
constexpr u32 kCamFollows = 0x88, kCamKnown = 0x8c, kCamSide = 0xe0, kCamPoints = 0xc8;
// A track node's height (+4, an int), the node's size; each node's surface's own height.
constexpr u32 kNodeSize = 0x24, kSurfaceHeights = 0x552e54;
// The surfaces with no ground of their own.
constexpr u32 kNoSurface = 0, kWaterSurface = 0xe;

/* 0x4968a0: the height of the plane (12 floats) at the place, from the plane's point (ret 0x18):
 * the point's words and the place's on the stack, the point's first lowest. */
Float planeHeight(const float* plane, const float* place, const float* point)
{
    const float height = vertices::groundHeightAt(
        plane, point[0], point[1], point[2], place[0], place[1], place[2]);
    return Float(height);
}

/* The camera's car's plane, from its first three points (their bits copied), into `plane` (0x496a50). */
void carPlane(App* app, u32 camera, float* plane)
{
    float points[12];
    for (u32 i = 0; i < 4; ++i)
        std::memcpy(points + i * 3, &app->getMemory<u32>(at(app, camera + kCamPoints + i * 4)), 3 * sizeof(float));
    frontend::simcameras::host::frameOfTriangle(app, points, plane);
}

/* 0x421b90's: the camera's place kept above the road: the road's height there -- the car's plane's
 * where the camera follows a car on a surface it knows (and not off its side), else the node's
 * (scaled by 0x536e34) -- plus the surface's own (by inTunnel's say, else 25.0) and a margin
 * (0x536e2c); the height that where it is not under it (the code's compare, kept as it is).
 * eax as the code leaves it, the height. */
u32 keepRoadHeight(App* app, u32 camera, float* place)
{
    float plane[12] = {};  // the car's plane
    const u32 trackPlace = camera + kCamTrackPlace;
    const u32 node = at(app, trackPlace + 0x10);
    const u32 kind = trackdata::placeSurface(app, trackPlace, 1) & 0x3f;
    // inTunnel of the place's words and the node (the place's y was the register it was pushed through: not read).
    const u32 tunnel = trackdata::host::placeInTunnel(app, place, node);
    const float own = tunnel != 0 ? floatOf(at(app, at(app, kSurfaceHeights) + node * 4)) : 25.0f;
    Float height;
    if (at(app, camera + kCamFollows) != 0 && at(app, camera + kCamKnown) != 0 && at(app, camera + kCamSide) == 0
        && kind != kNoSurface && kind != kWaterSurface)
    {
        carPlane(app, camera, plane);
        const Float h = planeHeight(plane, place, &app->getMemory<float>(at(app, camera + kCamPoints)));
        height = h;
    }
    else
        height = fp::mul(Float(s32(at(app, at(app, kNodes) + node * kNodeSize + 4))), f64(app, 0x536e34));
    const float limit = float(fp::add(fp::add(height, Float(own)), f64(app, 0x536e2c)));
    const u32 result = Float(place[1]) >= Float(limit) ? bitsOf(limit) : wordOf(place[1]);
    putWord(place[1], result);
    return result;
}

}  // namespace

namespace
{

// A car's physics' sides of the road (+0x2c, its halves at +4 and +6).
constexpr u32 kPhysSides = 0x2c;

using Vector = std::array<u32, 3>;

/* 0x421cc0's: the camera's place kept on the track, seen from the point `from`: unless the camera
 * may leave it (its car's side of the road, or a car on a surface it knows), the way from the
 * point (the near end) to the place (the far end) halved 10 times (0x536e3c), each middle tried on
 * the track (0x41e990, its place in the track's fixed point by 0x536e44, the camera's track place
 * copied into the frame) and on a known surface (0x4207e0); the place the near end, and its track
 * place found.  eax as the code leaves it. */
u32 keepPlaceOnTrack(App* app, u32 camera, float* place, const Vector& from)
{
    u32 fixed[3], track[0x78 / 4];
    const u32 trackPlace = camera + kCamTrackPlace;
    Vector nearEnd = from;
    u32 kind = trackdata::placeSurface(app, trackPlace, 1) & 0x3f;
    Vector farEnd;
    std::memcpy(farEnd.data(), place, sizeof farEnd);
    Vector middle = farEnd, last;
    for (u32 k = 0; k < 0x78; k += 4)
        track[k / 4] = at(app, trackPlace + k);
    const u32 side = at(app, camera + kCamSide);
    if (side != 0)
    {
        const u32 physics = at(app, camera + kCamCar);
        const u32 sides = at(app, physics + kPhysSides);
        if (sides != 0)
        {
            if (side == 1 && nfs::s16(app->getMemory<u16>(sides + 4)) >= 0)
                return physics;
            if (at(app, camera + kCamSide) == 2)
            {
                const u32 again = at(app, at(app, camera + kCamCar) + kPhysSides);
                if (nfs::s16(app->getMemory<u16>(again + 6)) >= 0)
                    return again;
            }
        }
    }
    else if (at(app, camera + kCamFollows) != 0 && at(app, camera + kCamKnown) != 0 && kind != kNoSurface
             && kind != kWaterSurface)
        return kind;
    const Float half = f64(app, 0x536e3c), toFixed = f64(app, 0x536e44);
    for (int step = 0; step < 10; ++step)
    {
        const Float x = fp::mul(fp::add(floatFromBits(farEnd[0]), floatFromBits(nearEnd[0])), half);
        const Float y = fp::mul(fp::add(floatFromBits(farEnd[1]), floatFromBits(nearEnd[1])), half);
        const Float z = fp::mul(half, fp::add(floatFromBits(farEnd[2]), floatFromBits(nearEnd[2])));
        last = middle;
        middle = {bitsOf(float(x)), bitsOf(float(y)), bitsOf(float(z))};
        fixed[0] = u32(fp::toInteger<s32>(fp::mul(x, toFixed)));
        fixed[1] = u32(fp::toInteger<s32>(fp::mul(floatFromBits(middle[1]), toFixed)));
        fixed[2] = u32(fp::toInteger<s32>(fp::mul(floatFromBits(middle[2]), toFixed)));
        const u32 onTrack = trackdata::host::searchQuad(app, fixed, track).found;
        if (onTrack != 0)
            kind = trackdata::host::placeSurface(app, track, 1) & 0x3f;
        if (onTrack == 0 || kind == kNoSurface || kind == kWaterSurface || track[0x14 / 4] == 0
            || track[0x18 / 4] == 0)
            farEnd = middle;
        else
        {
            nearEnd = middle;
            farEnd = last;
            middle = last;
        }
    }
    std::memcpy(place, nearEnd.data(), sizeof nearEnd);
    return findTrackPlace(app, camera, place);
}

}  // namespace

namespace
{

/* sar r, 0x18; shl r, 9: a node's signed byte at its top, as the code
 * scales it. */
u32 nodeByte(u32 r)
{
    return u32(s32(r) >> 0x18) << 9;
}

/* 0x421e80's and 0x421f90's body: the camera's place moved by the node's sideways vector (its
 * bytes at +0x15.., scaled by `scale` and `across`) -- toward the wall on one side, away on the
 * other -- its track place found from there, kept on the track from the moved-toward point, and
 * moved back; eax as the code leaves it.  The node's bytes are
 * ints times constants, never NaN. */
u32 keepFromWall(App* app, u32 camera, float* place, u32 scale, u32 across,
                                  bool right)
{
    // fsub on the right's side where the left's has fadd, and the other way.
    const auto toward = [&](const Float& v, const Float& m) { return right ? fp::sub(v, m) : fp::add(v, m); };
    const auto away = [&](const Float& v, const Float& m) { return right ? fp::add(v, m) : fp::sub(v, m); };
    const u32 record = at(app, kNodes) + at(app, camera + 0x84) * kNodeSize;
    const Float a = f64(app, scale), b = f64(app, across);
    const auto byteAt = [&](u32 k) { return Float(s32(nodeByte(at(app, record + k)))); };
    const float dx = float(fp::mul(fp::mul(byteAt(0x15), a), b));
    const float dy = float(fp::mul(fp::mul(byteAt(0x16), a), b));
    const float dz = float(fp::mul(b, fp::mul(a, byteAt(0x17))));
    const Float px = Float(place[0]), py = Float(place[1]), pz = Float(place[2]);
    const Vector towardPoint = {bitsOf(float(toward(px, dx))), bitsOf(float(toward(py, dy))),
                                bitsOf(float(toward(pz, dz)))};
    float moved[3] = {float(away(px, dx)), float(away(py, dy)), float(away(pz, dz))};
    findTrackPlace(app, camera, moved);
    keepPlaceOnTrack(app, camera, moved, towardPoint);
    place[0] = float(toward(Float(moved[0]), dx));
    place[1] = float(toward(Float(moved[1]), dy));
    place[2] = float(toward(Float(moved[2]), dz));
    return findTrackPlace(app, camera, place);
}

}  // namespace

namespace
{

// A node's bytes the ground's plane is made of, scaled by 0x536e74.
constexpr double kGroundScale = 1.52587890625e-05;  // [0x536e74]

/* 0x4220a0's: the camera's place kept above the ground under it: the car's plane's height there
 * where it follows a car on a known surface, else the node's plane's -- its place and two of its
 * vectors from its bytes (scaled by 0x536e74), into a plane -- plus 0x536e6c: no lower than that.
 * eax as the code leaves it, the height.  The node's numbers are
 * ints times a constant, so never NaN: the products' order does not matter, but is kept. */
u32 keepGroundHeight(App* app, u32 camera, float* place)
{
    float plane[12] = {};  // the ground's plane
    const u32 trackPlace = camera + kCamTrackPlace;
    const u32 node = at(app, trackPlace + 0x10);
    const u32 kind = trackdata::placeSurface(app, trackPlace, 1) & 0x3f;
    Float height;
    if (at(app, camera + kCamFollows) != 0 && at(app, camera + kCamKnown) != 0 && kind != kNoSurface
        && kind != kWaterSurface)
    {
        carPlane(app, camera, plane);
        height = planeHeight(plane, place, &app->getMemory<float>(at(app, camera + kCamPoints)));
    }
    else
    {
        const u32 record = at(app, kNodes) + node * kNodeSize;
        const Float scale = Float(kGroundScale);
        const auto byteAt = [&](u32 k) { return Float(s32(nodeByte(at(app, record + k)))); };
        const auto intAt = [&](u32 k) { return Float(s32(at(app, record + k))); };
        plane[0] = float(fp::mul(byteAt(0x15), scale));
        plane[1] = float(fp::mul(byteAt(0x16), scale));
        plane[2] = float(fp::mul(byteAt(0x17), scale));
        const Float x = fp::mul(intAt(0), scale);
        plane[3] = float(fp::mul(byteAt(0xd), scale));
        const Float y = fp::mul(intAt(4), scale);
        plane[4] = float(fp::mul(byteAt(0xe), scale));
        const Float z = fp::mul(intAt(8), scale);
        const Float f = fp::mul(scale, byteAt(0xf));
        plane[9] = float(x);
        plane[10] = float(y);
        plane[11] = float(z);
        plane[5] = float(f);
        plane[6] = float(fp::mul(byteAt(0x11), scale));
        plane[7] = float(fp::mul(byteAt(0x12), scale));
        plane[8] = float(fp::mul(scale, byteAt(0x13)));
        height = planeHeight(plane, place, plane + 9);
    }
    const float limit = float(fp::add(height, f64(app, 0x536e6c)));
    const u32 result = !(Float(place[1]) > Float(limit)) ? bitsOf(limit) : wordOf(place[1]);
    putWord(place[1], result);
    return result;
}

}  // namespace

namespace
{

// The up way, 0, 1, 0 (nfs3.exe 0x4212d0).
constexpr u32 kUpVector[3] = {0x00000000, 0x3f800000, 0x00000000};
// Each player's camera that looks at another's turn (mode 10).
constexpr u32 kTurnCameras = 0x552f18;

/* 0x422290's: the camera made to look at its target from the place: the ways from the target's
 * place to the place and to the camera's look-at point (+0x44) (0x4e0000), the second normalized
 * as the camera's forward (0x4e01c0), its dot product with the up (0x4e0210), the
 * up (0x4212d0, or the camera's own +0x38 where the forward is too steep, 0x536e7c) crossed with
 * it into the side and the up
 * (0x4e01a0, 0x4e0160); then the camera's roll (+0x50, 0x4ea680) and for mode 10 its car's turn
 * (0x4eaab0).  eax as the code leaves it. */
u32 lookAt(App* app, u32 camera, const float* place)
{
    const u32 forward = camera + 0x44, side = camera + kCamOrientation, up = camera + 0x38;
    float upWay[3];  // the up's way
    float length = 0.0f;  // the dot product
    std::memcpy(upWay, kUpVector, sizeof upWay);
    // The target's place copied as its bits are.
    float target[3], fromTarget[3];
    std::memcpy(target, vertices::vec::floats(app, at(app, camera + kCamTarget) + kCarPlace), sizeof target);
    vertices::vec::offset<false>(1, target, place, fromTarget);
    vertices::vec::offset<false>(1, target, place, vertices::vec::floats(app, forward));
    vertices::vec::unit(vertices::vec::floats(app, forward), vertices::vec::floats(app, forward));
    vertices::vec::dots(1, upWay, vertices::vec::floats(app, forward), &length);
    if (Float(sizeOf(length)) > f64(app, 0x536e7c))
        std::memcpy(upWay, vertices::vec::floats(app, up), sizeof upWay);
    frontend::simcameras::host::unitCross(upWay, vertices::vec::floats(app, forward), vertices::vec::floats(app, side));
    frontend::simcameras::host::cross(vertices::vec::floats(app, forward), vertices::vec::floats(app, side),
                                vertices::vec::floats(app, up));
    // The roll as the code pushes it: simviews's takes its address.
    const float roll = wordAsFloat(app, camera + kCamRoll);
    float* const sideRows = vertices::vec::floats(app, side);
    frontend::simviews::host::turnAboutFirstRow(app, sideRows, &roll, sideRows);
    if (at(app, camera + kCamMode) != 0xa)
        return camera;
    // The orientation in edx, as the roll's call loaded it: the side's, the camera's.
    return frontend::simcameras::rotateY(
        app, side, at(app, at(app, kTurnCameras + at(app, camera + kCamPlayer) * 4) + kCamBlendTarget), side);
}

}  // namespace

namespace
{

// A blend's record: its time, the mode it leaves (0 none), the mode it goes to, the start's
// orientation as a quaternion, its place's offset.
constexpr u32 kBlendTime = 0x110, kBlendFrom = 0x118, kBlendStart = 0x120, kBlendOffset = 0x130;

/* 0x4223c0's: player's view (the orientation and the place) blended from the camera it leaves into
 * the one it takes: a logistic weight of its time (by 0x536e84 and 0x536e88, through fprem, f2xm1
 * and fscale), the orientations as quaternions -- the old one turned round first where `turned` is
 * 1 -- slerped back into the orientation, the places mixed (0x4dffb0, 0x4e0050) into the place.
 * (The eax the code leaves no caller reads.). */
void blend(App* app, u32 orientation, u32 place, u32 player, u32 turned)
{
    using vertices::vec::floats;
    const u32 record = at(app, kBlendRecord + player * 4);
    if (at(app, record + kBlendFrom) == 0 || at(app, record + kCamBlendTarget) == 0)
        return;
    const Float time = fp::mul(fp::add(f32(app, record + kBlendTime), f32(app, 0x536e84)), f32(app, 0x536e88));
    const Float power = fp::mul(Float(1.4426950408889634), time);
    const Float raised = fp::scale(fp::add(1.0, fp::f2xm1(fp::fraction(power))), power);
    const float weight = float(fp::div(1.0, fp::add(raised, 1.0)));
    const float rest = float(fp::sub(1.0, Float(weight)));
    // The start's quaternion, copied as its bits are.
    float quat[4], carQuat[4], mixed[4];
    std::memcpy(quat, floats(app, record + kBlendStart), sizeof quat);
    if (turned == 1)
    {
        float matrix[9], around[9];
        frontend::simviews::host::matrixFromQuat(app, quat, matrix);
        turnedAround(matrix, around);
        frontend::simviews::host::quatFromMatrix(app, around, quat);
    }
    frontend::simviews::host::quatFromMatrix(app, floats(app, orientation), carQuat);
    frontend::simviews::host::quatNearer(quat, carQuat);
    frontend::simviews::host::quatSlerp(app, quat, carQuat, bitsOf(weight), mixed);
    frontend::simviews::host::matrixFromQuat(app, mixed, floats(app, orientation));
    const u32 target = cameraOfMode(app, player, at(app, record + kCamBlendTarget));
    float offset[3], scaledOffset[3], scaledPlace[3];
    vertices::vec::offset<true>(1, floats(app, record + kBlendOffset), floats(app, at(app, target + kCamCar) + kCarPlace),
                                offset);
    vertices::vec::scaleBy(1, offset, rest, scaledOffset);
    vertices::vec::scaleBy(1, floats(app, place), weight, scaledPlace);
    vertices::vec::offset<true>(1, scaledOffset, scaledPlace, floats(app, place));
}

}  // namespace

namespace
{

/* 0x422520's: the camera placed for the frame: its head turned if it turns, its place to `into`
 * and onto the track, then kept from the walls, on the track (from its car's place), above the
 * road and the ground, out of the cars, looking at its target, as its mode says; its orientation
 * to `matrix` -- its car's turned round where `turned` is 1, else its own -- and its track place
 * found again.  eax as that leaves it. */
u32 place(App* app, u32 camera, float* matrix, float* into, u32 turned)
{
    if (at(app, camera + kCamHead) != 0)
        turnHead(app, camera);
    std::memcpy(into, vertices::vec::floats(app, camera + kCamPlace), 3 * sizeof(float));
    findTrackPlace(app, camera, into);
    if (at(app, camera + kCamWalls) != 0)
    {
        keepFromWall(app, camera, into, 0x536e4c, 0x536e54, true);
        keepFromWall(app, camera, into, 0x536e5c, 0x536e64, false);
        const u32 car = at(app, camera + kCamCar);
        const Vector from = {at(app, car + kCarPlace), at(app, car + kCarPlace + 4), at(app, car + kCarPlace + 8)};
        keepPlaceOnTrack(app, camera, into, from);
        keepRoadHeight(app, camera, into);
        keepGroundHeight(app, camera, into);
    }
    if (at(app, camera + kCamCars) != 0)
        pushOutOfCars(app, into);
    if (at(app, camera + kCamLooks) != 0)
        lookAt(app, camera, into);
    if (turned == 1)
        turnedAround(vertices::vec::floats(app, at(app, camera + kCamCar) + kCarOrientation), matrix);
    else
        std::memcpy(matrix, vertices::vec::floats(app, camera + kCamOrientation), 9 * sizeof(float));
    return findTrackPlace(app, camera, into);
}

}  // namespace

namespace
{

/* 0x422610's: player's camera switched to the mode, blending: where the mode may follow the camera
 * in use (its +0x58 flags), with the same cars and the player's own car, the switch kept on the
 * blend's record (the mode it goes to, the start's orientation as a quaternion, its place's offset,
 * the time cleared, the mode left), the modes' sounds and the blend taken; else straight to the
 * mode (putCameraMode).  eax as the code leaves it: putCameraMode's, or the mode left. */
u32 switchTo(App* app, u32 mode, u32 player)
{
    using vertices::vec::floats;
    const u32 record = at(app, kBlendRecord + player * 4);
    const u32 inUse = cameraInUse(app, player);
    const u32 current = modeOf(app, inUse);
    const u32 owner = gameSettings(app).playMode == 1 ? player : gameSettings(app).localPlayer;
    const auto straight = [&] {
        return putCameraMode(app, player, mode);
    };
    if (byte(app, cameraOfMode(app, player, current) + mode + 0x58) == 0)
        return straight();
    const u32 next = cameraOfMode(app, player, mode);
    if (at(app, inUse + kCamCar) != at(app, next + kCamCar) || at(app, inUse + kCamTarget) != at(app, next + kCamTarget)
        || at(app, inUse + kCamTarget) != at(app, kCars + owner * 4) || current == kBlend)
        return straight();
    put(app, record + kCamBlendTarget, mode);
    if (current != 0x10 && current != 0x18)
        modeSound(app, current, player);
    float orientation[9], fromPlace[3], toPlace[3], quat[4];
    place(app, cameraOfMode(app, player, current), orientation, fromPlace, 0);
    float* const start = floats(app, record + kBlendStart);
    frontend::simviews::host::quatFromMatrix(app, orientation, start);
    modeSound(app, mode, player);
    place(app, cameraOfMode(app, player, mode), orientation, toPlace, 0);
    const u32 car = at(app, cameraOfMode(app, player, current) + kCamCar);
    vertices::vec::offset<false>(1, fromPlace, floats(app, car + kCarPlace), floats(app, record + kBlendOffset));
    frontend::simviews::host::quatFromMatrix(app, orientation, quat);
    frontend::simviews::host::quatNearer(quat, start);
    putCameraMode(app, player, kBlend);
    put(app, record + kBlendTime, 0);
    put(app, record + kBlendFrom, current);
    return current;
}

}  // namespace

/* 0x4227e0's: for a view of mode 0 its player's active camera's zoom, where that is not 0. */
std::optional<u32> ownZoom(App* app, u32 view)
{
    if (at(app, view) != 0)
        return std::nullopt;
    const u32 zoom = at(app, activeCamera(app, at(app, view + 4)) + kCamZoom);
    if ((zoom & 0x7fffffff) == 0)
        return std::nullopt;
    return zoom;
}

namespace
{

/* The code's inlined product of the vector with the matrix (its columns) into `into`: three rows of
 * products summed. */
void turnByMatrix(App* app, const float (&v)[3], u32 m, float* into)
{
    const auto c = [&](u32 k) { return f32(app, m + k); };
    const Float x0 = fp::mul(Float(v[0]), c(0)), y0 = fp::mul(Float(v[0]), c(4)), z0 = fp::mul(Float(v[0]), c(8));
    const Float x1 = fp::add(x0, fp::mul(Float(v[1]), c(0xc))), y1 = fp::add(y0, fp::mul(Float(v[1]), c(0x10))),
                z1 = fp::add(z0, fp::mul(Float(v[1]), c(0x14)));
    const Float x = fp::add(x1, fp::mul(Float(v[2]), c(0x18))), y = fp::add(y1, fp::mul(Float(v[2]), c(0x1c))),
                z = fp::add(z1, fp::mul(Float(v[2]), c(0x20)));
    into[0] = float(x);
    into[1] = float(y);
    into[2] = float(z);
}

/* 0x422850's: the view's matrix: its orientation (+0xc) transposed to +0x3c (0x4e0110), its place
 * negated and turned by it into +0x30.  (The eax the code leaves, an address in its frame, no
 * caller reads.) */
void makeViewMatrix(App* app, u32 view)
{
    vertices::vec::transpose(vertices::vec::floats(app, view + 0xc), vertices::vec::floats(app, view + 0x3c));
    const float v[3] = {float(-f32(app, view)), float(-f32(app, view + 4)), float(-f32(app, view + 8))};
    turnByMatrix(app, v, view + 0x3c, vertices::vec::floats(app, view + 0x30));
}

}  // namespace

namespace
{

/* 0x4228e0's: player's view updated: where its camera is blending, the camera of the mode it goes
 * to stands in while it is placed; the active camera placed (`flag` its turn-round flag) into the
 * view's place and orientation, the blend applied; the view's matrix, and the view kept as the
 * player's where `flag` is 0.  (The eax the code leaves no caller reads.). */
void updateView(App* app, u32 player, u32 view, u32 flag)
{
    const u32 index = playerIndex(app, player);
    const u32 inUse = cameraInUse(app, index);
    const bool blending = inUse != 0 && at(app, inUse + kCamMode) == kBlend;
    if (blending)
        put(app, kCamera + index * 4,
            cameraOfMode(app, index, at(app, at(app, kBlendRecord + index * 4) + kCamBlendTarget)));
    place(app, activeCamera(app, index), vertices::vec::floats(app, view + 0xc), vertices::vec::floats(app, view),
               flag);
    if (blending)
    {
        blend(app, view + 0xc, view, index, flag);
        put(app, kCamera + index * 4, inUse);
    }
    makeViewMatrix(app, view);
    if (flag != 0)
        return;
    for (u32 k = 0; k < 0x60; k += 4)
        put(app, kViews + index * 0x60 + k, at(app, view + k));
}

}  // namespace

namespace
{

/* Where a view's place comes from: the camera, and its mode (or, for a blend, the mode it goes to). */
struct ViewSource
{
    u32 camera, mode;
};

/* 0x4229c0's: player's view (0x5dd950, 0x60 bytes) copied to `to`, and its camera's place -- the
 * active camera's, or the camera of the mode a blend goes to -- over its first 12. */
ViewSource copyView(App* app, u32 player, u32 to)
{
    const u32 index = playerIndex(app, player);
    for (u32 k = 0; k < 0x60; k += 4)
        put(app, to + k, at(app, kViews + index * 0x60 + k));
    ViewSource source = {0, activeMode(app, index)};
    if (source.mode == kBlend)
    {
        source.mode = at(app, at(app, kBlendRecord + index * 4) + kCamBlendTarget);
        source.camera = cameraOfMode(app, index, source.mode);
    }
    else
        source.camera = activeCamera(app, index);
    for (u32 k = 0; k < 0xc; k += 4)
        put(app, to + k, at(app, source.camera + kCamPlace + k));
    return source;
}

}  // namespace

namespace
{

// The race's frames since the start; the replay's flags; the cockpit always shown; each player
// out of the race; the outside forced.
constexpr u32 kRaceFrames = 0x7d3684, kReplayFlags = 0x7a3a58, kAlwaysCockpit = 0x559264, kPlayerOut = 0x79c4a0,
                kOutsideForced = 0x55fe30;

}  // namespace

/* 0x422aa0's: whether the player sees from inside its car: 320 frames into the race, the car
 * there and not one without a cockpit (+0x200 bit 2), no replay, and -- unless kAlwaysCockpit
 * says always -- not watching a replay (replayMode 2), the player not out, nothing forcing the
 * outside; then by the camera's mode (that of a blend's target), 1 to 6 (the table at 0x422a7c
 * sends each of them to the same place). */
bool insideView(App* app, u32 player)
{
    const u32 index = playerIndex(app, player);
    const u32 car = at(app, cameraInUse(app, index) + kCamCar);
    if (!(s32(at(app, kRaceFrames)) >= 0x140 && car != 0 && (byte(app, car + 0x200) & 2) == 0
          && (app->getMemory<u16>(kReplayFlags) & 0x180) == 0))
        return false;
    if (at(app, kAlwaysCockpit) != 0)
        return true;
    if (gameSettings(app).replayMode == 2 || at(app, kPlayerOut + index * 4) != 0 || at(app, kOutsideForced) != 0)
        return false;
    u32 mode = activeMode(app, playerIndex(app, index));
    const u32 camera = cameraInUse(app, index);
    if (camera != 0 && at(app, camera + kCamMode) == kBlend)
        mode = at(app, at(app, kBlendRecord + index * 4) + kCamBlendTarget);
    return mode - 1 <= 5;
}

/* 0x422ba0's: the car player's camera rides with. */
u32 carOfCamera(App* app, u32 player)
{
    return at(app, cameraInUse(app, playerIndex(app, player)) + kCamCar);
}

/* 0x422bd0's: the car player's camera looks at. */
u32 targetOfCamera(App* app, u32 player)
{
    return at(app, cameraInUse(app, playerIndex(app, player)) + kCamTarget);
}

namespace
{

/* A store of initCameras' switch: a dword, or a byte, at a camera's offset. */
struct Store
{
    u32 offset, value;
    bool byte;
};

constexpr Store kEnd = {0, 0, false};

/* Each mode's settings, as the switch's cases at 0x422c88 store them, in
 * their order: modes 1 to 24 (15 and 20 have none; 16 is written out in
 * initCameras, it reads the race's settings). */
const Store kMode1[] = {{0x110, 0}, {0x114, 0x3f19999a}, {0x118, 0xbf800000}, {0x50, 0}, {0x104, 1}, {0x108, 0},
                        {0xf4, 0}, {0xf0, 0}, {0x69, 1, true}, kEnd};
const Store kMode2[] = {{0x110, 0}, {0x114, 0x3f19999a}, {0x118, 0x3f800000}, {0x50, 0x3cf5c28f}, {0x104, 2},
                        {0x108, 0}, {0xf4, 0}, {0xf0, 0}, {0x69, 1, true}, kEnd};
const Store kMode3[] = {{0x110, 0}, {0x114, 0x3fd33333}, {0x118, 0xc0b00000}, {0x11c, 0x3e800000},
                        {0x120, 0x3e4ccccd}, {0x50, 0x3d23d70a}, {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf0, 1},
                        {0xf8, 1}, {0x63, 1, true}, {0x5d, 1, true}, {0x5e, 1, true}, {0x5c, 1, true},
                        {0x69, 1, true}, {0x6d, 1, true}, {0x70, 1, true}, {0x64, 1, true}, {0x65, 1, true},
                        {0x5f, 1, true}, kEnd};
const Store kMode4[] = {{0x110, 0}, {0x114, 0x3f800000}, {0x118, 0xc0800000}, {0x11c, 0x3e800000},
                        {0x120, 0x3e4ccccd}, {0x50, 0x3cf5c28f}, {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf0, 1},
                        {0xf8, 1}, {0x5b, 1, true}, {0x5d, 1, true}, {0x5e, 1, true}, {0x69, 1, true},
                        {0x6d, 1, true}, {0x70, 1, true}, kEnd};
const Store kMode5[] = {{0x110, 0}, {0x114, 0x3fd33333}, {0x118, 0xc0980000}, {0x11c, 0x40000000}, {0x120, 0},
                        {0x50, 0x3d23d70a}, {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf0, 1}, {0xf8, 1},
                        {0x5c, 1, true}, {0x5b, 1, true}, {0x5e, 1, true}, {0x69, 1, true}, {0x6d, 1, true},
                        {0x70, 1, true}, kEnd};
const Store kMode6[] = {{0x110, 0}, {0x114, 0x3f800000}, {0x118, 0xc0500000}, {0x11c, 0x40000000}, {0x120, 0},
                        {0x50, 0x3cf5c28f}, {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf0, 1}, {0xf8, 1},
                        {0x5b, 1, true}, {0x5d, 1, true}, {0x5c, 1, true}, {0x69, 1, true}, {0x6d, 1, true},
                        {0x70, 1, true}, kEnd};
const Store kMode7[] = {{0x110, 0x40c00000}, {0x114, 0x40000000}, {0x118, 0x40c00000}, {0x11c, 0x3a83126f},
                        {0x120, 0xffffffff}, {0x124, 0}, {0x128, 0}, {0x50, 0}, {0x104, 0}, {0x108, 1}, {0xf4, 1},
                        {0xf0, 1}, {0xf8, 1}, {0x64, 1, true}, {0x65, 1, true}, {0x63, 1, true}, {0x69, 1, true},
                        kEnd};
const Store kMode8[] = {{0x110, 0x40c00000}, {0x12c, 1}, {0x124, 0}, {0x128, 0x3e4ccccd}, {0x130, 1}, {0x50, 0},
                        {0x104, 0}, {0x108, 0}, {0xf4, 0}, {0xf0, 0}, {0xf8, 1}, kEnd};
const Store kMode9[] = {{0x104, 0}, {0x108, 1}, {0xf4, 0}, {0xf0, 1}, {0xf8, 1}, {0x50, 0}, kEnd};
const Store kMode10[] = {{0x110, 0x40000000}, {0x114, 0x3ed58106}, {0x118, 0xc019999a}, {0x11c, 0x3e0b4396},
                         {0x50, 0x3c23d70a}, {0x104, 1}, {0x108, 1}, {0xf4, 0}, {0xf0, 1}, kEnd};
const Store kMode11[] = {{0x110, 0}, {0x114, 0x40000000}, {0x118, 0x3f19999a}, {0x11c, 0}, {0x50, 0x3e2e147b},
                         {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf0, 1}, {0x64, 1, true}, {0x65, 1, true},
                         {0x5b, 1, true}, {0x5f, 1, true}, {0x69, 1, true}, kEnd};
const Store kMode12[] = {{0x110, 0xc0200000}, {0x114, 0x3fa978d5}, {0x118, 0xc0200000}, {0x11c, 0},
                         {0x50, 0x3c54fdf4}, {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf0, 1}, {0x63, 1, true},
                         {0x65, 1, true}, {0x5f, 1, true}, {0x69, 1, true}, kEnd};
const Store kMode13[] = {{0x110, 0xc0200000}, {0x114, 0x3fa978d5}, {0x118, 0x40200000}, {0x11c, 0},
                         {0x50, 0x3c54fdf4}, {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf0, 1}, {0x63, 1, true},
                         {0x64, 1, true}, {0x5f, 1, true}, {0x69, 1, true}, kEnd};
const Store kMode14[] = {{0x110, 0x3fc00000}, {0x114, 0x3ba3d70a}, {0x118, 1}, {0x11c, 1}, {0x50, 0}, {0x104, 0},
                         {0x108, 1}, {0xf4, 0}, {0xf0, 0}, {0xf8, 1}, kEnd};
const Store kMode17[] = {{0x110, 0}, {0x114, 0}, {0x118, 0xffffffff}, {0x11c, 0}, {0x50, 0}, {0x104, 0}, {0x108, 0},
                         {0xf4, 1}, {0xf8, 1}, {0xf0, 1}, kEnd};
const Store kMode18[] = {{0x110, 1}, {0x50, 0}, {0x104, 0}, {0x108, 0}, {0xf4, 0}, {0xf0, 0}, {0xf8, 1}, kEnd};
const Store kMode19[] = {{0x110, 0}, {0x114, 0x3c23d70a}, {0x118, 0}, {0x11c, 0}, {0x50, 0}, {0x104, 0}, {0x108, 0},
                         {0xf4, 0}, {0xf0, 0}, {0xf8, 1}, kEnd};
const Store kMode21[] = {{0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf8, 1}, {0xf0, 1}, {0x50, 0x3a280000}, kEnd};
const Store kMode22[] = {{0x110, 0}, {0x114, 0x40400000}, {0x118, 0xc1200000}, {0x50, 0x3a280000}, {0x104, 0},
                         {0x108, 1}, {0xf4, 1}, {0xf8, 1}, {0xf0, 1}, kEnd};
const Store kMode23[] = {{0x110, 0x40900000}, {0x114, 0x3fc00000}, {0x118, 0x40900000}, {0x11c, 0}, {0x120, 0},
                         {0x124, 0}, {0x50, 0}, {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf8, 1}, {0xf0, 1}, kEnd};
const Store kMode24[] = {{0x110, 0x40c00000}, {0x114, 0x40000000}, {0x118, 0x40c00000}, {0x11c, 0}, {0x120, 0},
                         {0x50, 0x3cf5c28f}, {0x104, 0}, {0x108, 1}, {0xf4, 1}, {0xf8, 1}, {0xf0, 1},
                         {0x5b, 1, true}, {0x5c, 1, true}, {0x5d, 1, true}, {0x5e, 1, true}, kEnd};
// Mode 16's stores after its zoom's choice.
const Store kMode16[] = {{0x11c, 0}, {0x118, 0xffffffff}, {0x50, 0}, {0x104, 0}, {0x108, 0}, {0xf4, 0}, {0xf0, 0},
                         {0x5d, 1, true}, {0x5e, 1, true}, {0x5b, 1, true}, {0x5c, 1, true}, kEnd};

// The table's 24 cases (mode - 1), as 0x422c88 leads them.
const Store* const kModes[24] = {kMode1,  kMode2,  kMode3,  kMode4,  kMode5,  kMode6,  kMode7,  kMode8,
                                 kMode9,  kMode10, kMode11, kMode12, kMode13, kMode14, nullptr, kMode16,
                                 kMode17, kMode18, kMode19, nullptr, kMode21, kMode22, kMode23, kMode24};

void store(App* app, u32 camera, const Store* s)
{
    for (; s->offset != 0; ++s)
    {
        if (s->byte)
            putByte(app, camera + s->offset, u8(s->value));
        else
            put(app, camera + s->offset, s->value);
    }
}

}  // namespace

namespace
{

// The identity's place;
// each player's view's orientation and place; each player's camera of mode 16 for a car without
// its own; the race's settings' byte with the zoom's flag; the HUD's reset.
constexpr u32 kOrigin = 0x56448c, kWideView = 0x552ee0, kZoomFlags = 0x55eb2e;

/* 0x422cf0's: the race's cameras set up: each player's view the identity at the origin, the cycle
 * of modes built; for each player (two in a split screen) mode 0x10 taken, no override, and each
 * camera of modes 1 to 24 reset onto the player's car (the camera of mode 0x10 in use for a car of
 * +0x200 bit 0x20) with its mode's settings; the HUD's (0x41ffa0) and the chase's state cleared;
 * eax 0, as the code leaves it. */
u32 setUpCameras(App* app)
{
    const u32 split = gameSettings(app).playMode == 1 ? 1 : 0;
    const u32 zeros[0x1e] = {};  // what a camera's track place starts from (30 dwords: nfs3.exe 0x4212dc)
    for (const u32 view : {kViews, kViews + 0x60})
    {
        for (u32 k = 0; k < 0x24; k += 4)
            put(app, view + 0xc + k, at(app, kIdentity + k));
        for (u32 k = 0; k < 0xc; k += 4)
            put(app, view + k, at(app, kOrigin + k));
    }
    buildCycle(app);
    for (u32 player = 0; s32(player) <= s32(split); ++player)
    {
        put(app, kSoundMark + player * 8, 0);
        put(app, kChanged + player * 4, 1);
        put(app, kSoundMark + 4 + player * 8, 0);
        putCameraMode(app, player, 0x10);
        putOverrideMode(app, player, 0);
        for (u32 mode = 1; mode < 0x19; ++mode)
        {
            const u32 camera = cameraOfMode(app, player, mode);
            const u32 car = at(app, kPlayerCars + (split == 0 ? gameSettings(app).localPlayer : player) * 4);
            put(app, camera + kCamCar, car);
            put(app, camera + kCamTarget, car);
            if ((byte(app, car + 0x200) & 0x20) != 0)
                put(app, kCamera + player * 4, at(app, kWideView + player * 4));
            put(app, camera + 0x10, 0);
            put(app, camera + kCamMode, mode);
            put(app, camera + kCamPlayer, player);
            for (u32 k = 0; k < 0x1e; ++k)
                put(app, camera + kCamTrackPlace + k * 4, zeros[k]);
            put(app, camera + kCamNode, 0xffffffff);
            const u32 from = at(app, camera + kCamCar) + kCarOrientation;
            for (u32 k = 0; k < 0x24; k += 4)
                put(app, camera + kCamOrientation + k, at(app, from + k));
            put(app, camera + kCamRoll, 0);
            copyFloat(app, camera + kCamPlace, at(app, camera + kCamCar) + kCarPlace);
            copyFloat(app, camera + kCamPlace + 4, at(app, camera + kCamCar) + kCarPlace + 4);
            const float z = float(f32(app, at(app, camera + kCamCar) + kCarPlace + 8));
            put(app, camera + 0x20, 0);
            put(app, camera + 0x24, 0);
            put(app, camera + 0x28, 0xc0400000);
            putFloat(app, camera + kCamPlace + 8, z);
            put(app, camera + kCamZoom, 0);
            // The flags of the modes it may hand over to, 25 bytes, cleared.
            for (u32 k = 0; k < 0x19; ++k)
                putByte(app, camera + 0x58 + k, 0);
            for (const u32 k : {0xf4u, 0xf8u, 0xfcu, 0x104u, 0x108u, 0x10cu, 0xf0u})
                put(app, camera + k, 0);
            const u32 index = mode - 1;
            if (index == 15)
            {
                // Mode 16: its zoom by the race's settings.
                put(app, camera + 0x110, 0);
                if ((byte(app, kZoomFlags) & 0x20) != 0)
                    put(app, camera + 0x114, 4);
                else if (gameSettings(app).raceType == 0 && gameSettings(app).playMode != 4
                         && gameSettings(app).backwards == 0)
                    put(app, camera + 0x114, 0);
                else
                    put(app, camera + 0x114, gameSettings(app).backwards != 0 ? 5 : 4);
            }
            if (kModes[index] != nullptr)
                store(app, camera, kModes[index]);
        }
    }
    trackdata::setLanes(app, 0x1e, 3);
    for (u32 a = kChaseMark; a <= kChaseBand + 4; a += 4)
        put(app, a, 0);
    return 0;
}

}  // namespace

namespace
{

/* 0x4238b0's: player's camera put to the mode: the change marked (unless either end is a blend,
 * or the mode the same); for modes 3 to 6 the mode's sound (with the player's mark around it
 * unless leaving a blend); the mode's camera in use; eax as the code leaves it, the player's
 * place among the cameras (its edx the mode's camera). */
u32 putCameraMode(App* app, u32 player, u32 mode)
{
    const u32 current = activeMode(app, player);
    if (mode != kBlend && current != kBlend && current != mode)
        put(app, kChanged + player * 4, 1);
    if (mode == 4 || mode == 3 || mode == 6 || mode == 5)
    {
        if (current == kBlend)
        {
            modeSound(app, mode, player);
        }
        else
        {
            put(app, kSoundMark + player * 8, 1);
            modeSound(app, mode, player);
            put(app, kSoundMark + player * 8, 0);
        }
    }
    put(app, kCamera + player * 4, cameraOfMode(app, player, mode));
    return player * 4;
}

}  // namespace

namespace
{

/* 0x423960's: player's overriding camera put to the mode (0 none): the change marked as
 * putCameraMode does, the sound of modes 3 to 6 with the player's mark around it, the mode's camera
 * overriding; eax as putCameraMode's. */
u32 putOverrideMode(App* app, u32 player, u32 mode)
{
    const u32 current = activeMode(app, player);
    const u32 overriding = modeOf(app, overridingCamera(app, player));
    if ((mode != 0 || overriding != 0) && mode != kBlend && current != kBlend && current != mode)
        put(app, kChanged + player * 4, 1);
    if (mode == 4 || mode == 3 || mode == 6 || mode == 5)
    {
        put(app, kSoundMark + player * 8, 1);
        modeSound(app, mode, player);
        put(app, kSoundMark + player * 8, 0);
    }
    put(app, kOverride + player * 4, cameraOfMode(app, player, mode));
    return player * 4;
}

}  // namespace

namespace
{

/* 0x423a20's: the next of the four camera choices the player made, from the one after the last
 * (kCycleChoice, kept) or from the start: its mode, or 0 when none is left. */
u32 nextChoice(App* app, bool fromStart)
{
    u32 next = fromStart ? 0 : at(app, kCycleChoice);
    u32 mode = 0;
    while (s32(next) < 4 && gameSettings(app).cameraViews[next] == 0)
        ++next;
    if (s32(next) < 4)
    {
        ++next;
        mode = gameSettings(app).cameraViews[next - 1];
    }
    put(app, kCycleChoice, next);
    return mode;
}

}  // namespace

namespace
{

/* 0x423a60's: the cycle of camera modes (kCycle, each mode's next): every mode to the first
 * choice (mode 2 without any), then each choice to the next. */
void buildCycle(App* app)
{
    const u32 first = nextChoice(app, true);
    u32 mode = first != 0 ? first : 2;
    for (u32 each = 0; each < 0x19; ++each)
        put(app, kCycle + each * 4, mode);
    for (u32 next; (next = nextChoice(app, false)) != 0; mode = next)
        put(app, kCycle + mode * 4, next);
}

}  // namespace

namespace
{

/* 0x423ab0's: whether the mode is the next of any mode in the cycle. */
bool inCycle(App* app, u32 mode)
{
    bool found = false;
    for (u32 each = 0; each < 0x19; ++each)
        if (mode == at(app, kCycle + each * 4))
            found = true;
    return found;
}

}  // namespace

namespace
{

/* 0x423ae0's: the mode kept as the player's last if it is in the cycle; whether it is. */
bool remember(App* app, u32 player, u32 mode)
{
    const bool found = inCycle(app, mode);
    if (found)
        gameSettings(app).cameraMode[player] = mode;
    return found;
}

}  // namespace

/* 0x423b00's: player's camera's mode (activeMode). */
u32 modeOfCamera(App* app, u32 player)
{
    return activeMode(app, playerIndex(app, player));
}

namespace
{

/* 0x423b50's: player's camera put to the mode (putCameraMode), 0x5600ec cleared first; eax as
 * that leaves it. */
u32 takeModeAnew(App* app, u32 player, u32 mode)
{
    put(app, 0x5600ec, 0);
    return putCameraMode(app, playerIndex(app, player), mode);
}

}  // namespace

namespace
{

// The mode a network pursuit's camera goes to; each mode's for a cop's car.
constexpr u32 kPursuitView = 0x5e1054, kCopViews = 0x552f90;
constexpr u32 kChaseMode = 9;

/* 0x423b80's: player's camera brought back to what the player chose, where it looks at the
 * player's own car: a network pursuit's camera or a cop's (+0x2c4 3) to the mode for it, else on
 * to the next mode of the cycle (switchTo); a blend's target taken, a mode past 6 replaced, mode 9's
 * chase node picked, and the mode remembered.  eax as the code leaves it. */
u32 settle(App* app, u32 player)
{
    const u32 index = playerIndex(app, player);
    const u32 owner = gameSettings(app).playMode == 1 ? player : gameSettings(app).localPlayer;
    const u32 inUse = cameraInUse(app, index);
    if (inUse != 0 && at(app, inUse + kCamMode) == 0x10)
        return 0x10;
    if (at(app, kCars + owner * 4) != at(app, cameraInUse(app, index) + kCamTarget))
        return cameraInUse(app, index);
    bool settled = false, blendTaken = false;
    u32 remembered = 0;
    if (s32(gameSettings(app).playMode) > 1 && at(app, cameraInUse(app, index) + kCamMode) == kPursuitMode)
    {
        takeModeAnew(app, index, at(app, kPursuitView));
        settled = true;
    }
    if (!settled && gameSettings(app).playMode == 1)
    {
        const u32 car = at(app, kPlayerCars + index * 4);
        if ((byte(app, car + 0x200) & 1) != 0 && at(app, car + 0x2c4) == 3)
        {
            takeModeAnew(app, index, at(app, kCopViews + modeOf(app, cameraInUse(app, index)) * 4));
            settled = true;
        }
    }
    if (!settled && modeOf(app, cameraInUse(app, index)) != kBlend)
    {
        const u32 next = at(app, kCycle + modeOf(app, cameraInUse(app, index)) * 4);
        switchTo(app, next, index);
        if (modeOf(app, cameraInUse(app, index)) == kBlend)
        {
            remembered = next;
            blendTaken = true;
        }
    }
    if (!blendTaken)
    {
        const u32 blending = cameraInUse(app, index);
        if (blending != 0 && at(app, blending + kCamMode) == kBlend)
            takeModeAnew(app, index, at(app, blending + kCamBlendTarget));
        const u32 camera = cameraInUse(app, index);
        if (camera != 0 && s32(at(app, camera + kCamMode)) > 6)
            putCameraMode(app, index, at(app, kPursuitView));
        if (modeOf(app, cameraInUse(app, index)) == kChaseMode)
            chaseNode(app, index);
        remembered = modeOf(app, cameraInUse(app, index));
    }
    return remember(app, index, remembered) ? 1 : 0;
}

}  // namespace

namespace
{

// The spots (0x1c bytes each: a place, a quaternion's halves at +0xa.., its node at +0x18) and their
// count; each player's camera that looks from them.
constexpr u32 kSpots = 0x552e50, kSpotCount = 0x552e4c, kSpotCameras = 0x552f58;
constexpr u32 kSpotSize = 0x1c;
constexpr double kSpotScale = 1.52587890625e-05;  // [0x536e8c]

/* 0x423d90's: the spot nearest player's car along the track (by node, round the track), within 30
 * nodes; or -1 -- also where the car, seen from the spot's place and orientation (0x4e0000,
 * 0x4e01c0, 0x4b7590, 0x4b79c0, 0x4e0210), is out of its view (its cosine
 * past 0.4, compared as bits as the code does). */
u32 nearest(App* app, u32 player)
{
    // The spot's orientation as a matrix, its quaternion's four floats, the way to the car and its
    // unit vector, the dot product.
    float matrix[9] = {}, quat[4] = {}, way[3] = {}, unit[3] = {}, dot = 0.0f;
    const u32 index = playerIndex(app, player);
    const u32 node = at(app, at(app, at(app, kSpotCameras + index * 4) + kCamCar) + kPhysSlice);
    u32 best = 0x1e, spot = 0xffffffff;
    for (u32 i = 0; s32(i) < s32(at(app, kSpotCount)); ++i)
    {
        const u32 apart = magnitude(node - at(app, at(app, kSpots) + i * kSpotSize + 0x18));
        const u32 count = at(app, kNodeCount);
        const u32 halfway = u32(s32(count - u32(s32(count) >> 31)) >> 1);
        const u32 distance = s32(halfway) < s32(apart) ? at(app, kNodeCount) - apart : apart;
        if (s32(distance) < s32(best))
        {
            spot = i;
            best = distance;
        }
    }
    if (spot != 0xffffffff)
    {
        const Float scale = Float(kSpotScale);
        const u32 spotAt = spot * kSpotSize;
        u32 record = spotAt + at(app, kSpots);
        for (u32 j = 0; j < 3; ++j)
            way[j] = float(fp::mul(Float(s32(at(app, record + j * 4))), scale));
        const u32 car = at(app, at(app, kSpotCameras + index * 4) + kCamCar);
        vertices::vec::offset<false>(1, way, vertices::vec::floats(app, car + kCarPlace), unit);
        vertices::vec::unit(unit, unit);
        record = spotAt + at(app, kSpots);
        const auto half = [&](u32 k) { return Float(s32(u32(s32(at(app, record + k)) >> 0x10) << 2)); };
        for (u32 j = 0; j < 3; ++j)
            quat[j] = float(fp::mul(half(0xa + j * 2), scale));
        quat[3] = float(fp::mul(half(0x10), scale));
        frontend::simviews::host::matrixFromQuat(app, quat, matrix);
        frontend::simviews::host::matrixQuarterTurn(matrix);
        vertices::vec::dots(1, matrix + 6, unit, &dot);
        if (s32(bitsOf(dot)) > 0x3ecccccd)
            spot = 0xffffffff;
    }
    return spot;
}

}  // namespace

/* 0x423fb0's: the value scaled by 0x536e94 where the record's +4 is set, through a float. */
float scaledWhereSet(App* app, u32 record, u32 value)
{
    if (at(app, record + 4) != 0)
        return float(fp::mul(Float(floatOf(value)), f32(app, 0x536e94)));
    return floatOf(value);
}

namespace
{

/* 0x423fe0's: whether the low 16 bits of the value are not one run of set bits: each lowest bit
 * taken off in turn must be the one above the last. */
bool bitsNotOneRun(u32 value)
{
    u32 rest = (value - 1) & value;
    u32 bit = value - rest;
    for (u32 left = value; u16(left) != 0; left = rest, bit += bit, rest &= rest - 1)
        if (u32(u16(left)) - u32(u16(rest)) != u32(u16(bit)))
            return true;
    return false;
}

}  // namespace

namespace
{

/* 0x424030's: the vector (three floats where the caller holds them) damped by the weight, where
 * that is not 0: by the car's slip (+0x4e8, at most 3.0 by its bits, else -3.0 past 0x536e9c),
 * through 0x536ea4 and 0x536ea8 -- its first and last components by one factor, the middle by its
 * square. */
void damp(App* app, u32 car, u32 weight, float* vector)
{
    if ((weight & 0x7fffffff) == 0)
        return;
    u32 slipBits = at(app, car + 0x4e8);
    if (s32(slipBits) > 0x40400000)
        slipBits = 0x40400000;
    const float slip = floatOf(slipBits);
    const bool over = Float(slip) > f64(app, 0x536e9c);
    const float s = over ? slip : -3.0f;
    const Float held = fp::mul(fp::sub(1.0, fp::mul(fp::add(Float(s), f32(app, 0x536ea4)), f32(app, 0x536ea8))),
                               Float(floatOf(weight)));
    const Float factor = fp::sub(1.0, held);
    const Float x = fp::mul(Float(vector[0]), factor);
    const Float z = fp::mul(factor, Float(vector[2]));
    const Float y = fp::mul(fp::mul(factor, factor), Float(vector[1]));
    vector[0] = float(x);
    vector[2] = float(z);
    vector[1] = float(y);
}

}  // namespace

namespace
{

/* 0x4240c0's and 0x424260's end: the camera's offset turned by its car's orientation, added to
 * the car's place (`carPlace`, the copy the code takes) into the camera's (0x4dffb0); its
 * orientation the car's, turned round for a player looking back; eax as the code leaves it: the
 * car's orientation, or the car. */
u32 offsetFromCar(App* app, u32 camera, const float (&offset)[3], const float (&carPlace)[3])
{
    float turned[3];
    turnByMatrix(app, offset, at(app, camera + kCamCar) + kCarOrientation, turned);
    vertices::vec::offset<true>(1, carPlace, turned, vertices::vec::floats(app, camera + kCamPlace));
    const u32 car = at(app, camera + kCamCar);
    if (at(app, kPlayerOut + at(app, camera + kCamPlayer) * 4) != 0)
    {
        turnedAround(app, car + kCarOrientation, camera + kCamOrientation);
        return car + kCarOrientation;
    }
    for (u32 k = 0; k < 0x24; k += 4)
        put(app, camera + kCamOrientation + k, at(app, car + kCarOrientation + k));
    return car;
}

}  // namespace

namespace
{

// The race's replay (0 none).
constexpr u32 kReplaying = 0x7922fc;

/* 0x4240c0's: chase camera placed behind its car: its offset (+0x110) -- in a race without a replay
 * its height from the car's (+0x11c, by 0x536eac) and none sideways, in a replay sideways by the
 * car's side of view (+0x9a8) -- its height scaled (its target's +0x10c), mirrored for a player
 * looking back, then offsetFromCar.  Its roll set.  eax as that leaves it. */
u32 chase(App* app, u32 camera)
{
    u32 offset[3] = {at(app, camera + 0x110), at(app, camera + 0x114), at(app, camera + 0x118)};
    const float carPlace[3] = {wordAsFloat(app, at(app, camera + kCamCar) + kCarPlace),
                               wordAsFloat(app, at(app, camera + kCamCar) + kCarPlace + 4),
                               wordAsFloat(app, at(app, camera + kCamCar) + kCarPlace + 8)};
    if (at(app, kReplaying) == 0)
    {
        put(app, camera + kCamRoll, 0x3ca3d70a);
        offset[0] = 0;
        offset[2] = bitsOf(float(fp::mul(f32(app, at(app, camera + kCamCar) + 0x11c), f64(app, 0x536eac))));
    }
    else
    {
        put(app, camera + kCamRoll, 0);
        const u32 side = at(app, at(app, camera + kCamCar) + 0x9a8);
        if (side == 0)
            offset[0] = 0xbecccccd;
        else if (side == 1)
            offset[0] = 0x3ecccccd;
        else if (side == 2)
            offset[0] = 0;
    }
    offset[1] = bitsOf(float(fp::mul(floatFromBits(offset[1]), f32(app, at(app, camera + kCamTarget) + 0x10c))));
    if (at(app, kPlayerOut + at(app, camera + kCamPlayer) * 4) != 0)
        offset[2] ^= 0x80000000;
    const float v[3] = {floatOf(offset[0]), floatOf(offset[1]), floatOf(offset[2])};
    return offsetFromCar(app, camera, v, carPlace);
}

/* 0x424260's: chase camera placed behind its car at its own offset (+0x110): its height scaled
 * (its target's +0x10c), its distance from the car's (+0x11c, by 0x536eb4), mirrored for a player
 * looking back, then offsetFromCar.  eax as that leaves it. */
u32 chaseLevel(App* app, u32 camera)
{
    u32 offset[3] = {at(app, camera + 0x110), at(app, camera + 0x114), at(app, camera + 0x118)};
    const float carPlace[3] = {wordAsFloat(app, at(app, camera + kCamCar) + kCarPlace),
                               wordAsFloat(app, at(app, camera + kCamCar) + kCarPlace + 4),
                               wordAsFloat(app, at(app, camera + kCamCar) + kCarPlace + 8)};
    offset[1] = bitsOf(float(fp::mul(floatFromBits(offset[1]), f32(app, at(app, camera + kCamTarget) + 0x10c))));
    offset[2] = bitsOf(float(fp::mul(f32(app, at(app, camera + kCamCar) + 0x11c), f64(app, 0x536eb4))));
    if (at(app, kPlayerOut + at(app, camera + kCamPlayer) * 4) != 0)
        offset[2] ^= 0x80000000;
    const float v[3] = {floatOf(offset[0]), floatOf(offset[1]), floatOf(offset[2])};
    return offsetFromCar(app, camera, v, carPlace);
}

}  // namespace

/* The typed cores the game's other code calls (native_carstate.h): each the function above it
 * under the game's address, its arguments and its eax as C++ values. */
u32 chaseCamera(App* app, u32 camera)
{
    return chase(app, camera);
}

u32 chaseLevelCamera(App* app, u32 camera)
{
    return chaseLevel(app, camera);
}

u32 cameraViewChosen(App* app, u32 view, u32 how)
{
    return chooseHow(app, view, how);
}

u32 chaseNodePicked(App* app, u32 player)
{
    return chaseNode(app, player);
}

u32 camerasAttached(App* app, u32 player, u32 car)
{
    return attach(app, player, car);
}

u32 cameraLookedAt(App* app, u32 camera, u32 place)
{
    return lookAt(app, camera, vertices::vec::floats(app, place));
}

u32 cameraSwitched(App* app, u32 mode, u32 player)
{
    return switchTo(app, mode, player);
}

ViewCopy viewCopied(App* app, u32 player, u32 to)
{
    const ViewSource source = copyView(app, player, to);
    return ViewCopy{source.camera, source.mode};
}

u32 camerasSetUp(App* app)
{
    return setUpCameras(app);
}

u32 cameraModePut(App* app, u32 player, u32 mode)
{
    return putCameraMode(app, player, mode);
}

u32 overrideModePut(App* app, u32 player, u32 mode)
{
    return putOverrideMode(app, player, mode);
}

void cycleBuilt(App* app)
{
    buildCycle(app);
}

bool modeInTheCycle(App* app, u32 mode)
{
    return inCycle(app, mode);
}

bool modeRemembered(App* app, u32 player, u32 mode)
{
    return remember(app, player, mode);
}

u32 cameraSettled(App* app, u32 player)
{
    return settle(app, player);
}

u32 spotNearestTo(App* app, u32 player)
{
    return nearest(app, player);
}

bool roadBitsGone(u32 flags)
{
    return bitsNotOneRun(flags);
}

void host::vectorDamped(App* app, u32 car, u32 weight, float* vector)
{
    damp(app, car, weight, vector);
}

}  // namespace carstate
}  // namespace nfs3hp
