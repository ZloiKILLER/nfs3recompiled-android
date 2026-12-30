#include "game_settings.h"
#include "native_aiplan.h"
#include "native_carstate.h"
#include "native_collide.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simviews.h"
#include "native_graphics.h"
#include "native_arena.h"
#include "native_load_track.h"
#include "native_loading.h"
#include "native_track.h"
#include "native_trackdata.h"
#include "native_vertices.h"
#include "port_frames.h"
#include "port_snd.h"
#include "port_sound_effects.h"
#include "port_thrash.h"
#include "os_system.h"
#include "native_render.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "race_float.h"

/* The track: its geometry read from the .frd file into an arena of its own,
 * its colours tinted, its blocks and objects drawn in each view with the
 * headlights' light on them, its ambient sounds, the files that go with it
 * (the .col file, the textures' .qfs) and the views' bookkeeping.
 *
 * The track's blocks: 0x5c0 bytes each from 0x571370, [0x5dd83c] the last
 * one's number -- +0x58 and +0x74 its vertices' count and colours, +0x5c its
 * polygon groups, +0x70 its vertices, +0x78 its centre, +0x84 its box of four
 * corners, +0xb4 the 300 neighbours drawn with it (a word each, -1 none),
 * +0x564/+0x56c/+0x574/+0x57c its four lists of objects (a count, then 0x34
 * bytes each), +0x5b0 its sound sources, +0x5b8 its lights.  An object of a
 * list: its kind at +0 (4 animated, 3 a car's, else fixed), its vertices'
 * count at +0x20, its vertices +0x24, colours +0x28, polygons' count +0x2c
 * and polygons +0x30 (14 bytes each).  The list of the whole track's objects
 * is at 0x5dd070.
 *
 * A view: 0x54 bytes each from 0x5dd0e0, four of them, [0x5dd830] the one
 * being drawn -- +0 -1 as they start over, +4 the block it is in, +0x30 the
 * distance the world ends at,
 * +0x34 the distance blocks are drawn to, +0x40/+0x44 the two distances the
 * track's model gets coarser at; the camera (eax of the drawing) its kind at
 * +0 (1 the rear-view mirror's pass), its place at +8, its matrix at +0x44,
 * its view box at +0x38.
 *
 * The .frd is read by moving its bytes from where the file was loaded
 * ([0x5dd078], moved on as it goes) into blocks taken from the arena: 0x310000
 * bytes at [0x552dfc], [0x552e00] of them used.
 *
 * Each is a typed function under a name of its own (a core hands back what
 * the code leaves where a caller can see it).  The other typed files'
 * functions are called as C++ (their headers).  What the
 * code keeps in its frame is C++ locals, but where a callee with no host
 * version is handed a place in it: that place stays in the arena
 * (arena::Locals).  The x87's operations are fp's, in the
 * game's order, a float kept where the game stores one; the safepoint at each
 * loop's head as in the game's code.
 *
 * The port's change these functions carry: the rear-view mirror drawn as the
 * main view (the port's mirror detail change, modelByDistance,
 * headlightsOnPoints, headlightsOnRoad, drawTrackBlocks), through
 * nfs3hp::mirrorAsMain. */
namespace nfs3hp
{

nfs::u32 mirrorAsMain(nfs::u32 kind);  // nfs3hp_main.cpp (the port's mirror detail change)

namespace track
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
using i32 = std::int32_t;

// The track's blocks, the views, the objects' list, the view being drawn.
constexpr u32 kBlocks = 0x571370, kBlockSize = 0x5c0, kLastBlock = 0x5dd83c;
constexpr u32 kViews = 0x5dd0e0, kView = 0x5dd830, kTrackObjects = 0x5dd070;
constexpr u32 kViewSerial = 0x5dd0d8, kViewSerialHigh = 0x5dd0dc;
// A view's size and its block (+4); the pass being drawn, 1 the rear-view mirror's.
constexpr u32 kViewSize = 0x54, kViewBlock = 4, kPassKind = 0x7a3d14, kMirrorPass = 1;
// A view's +0: -1 as the views start over; an object's state still (its first byte).
constexpr u32 kViewStart = 0;
constexpr u8 kStateStill = 0xff;
// The .frd's reading: where the file is read from, the arena and its use.
constexpr u32 kFrdAt = 0x5dd078, kArena = 0x552dfc, kArenaUsed = 0x552e00, kArenaSize = 0x310000;
// The lights and sound sources of the .frd, their count; the kinds' records.
constexpr u32 kLights = 0x552df4, kLightCount = 0x552df8, kLightKinds = 0x8b41a0, kTrackKinds = 0x5dd858;
// The colours' tint (percent of red, green, blue) and the driver's bits
// (1 << the driver's type: 2 a grey track, 0x40 Direct3D).
constexpr u32 kTint = 0x55d148, kDriverBits = 0x7a3a58;
// The shading's distances: near, far, the light's reach, 1 / (far - near).
constexpr u32 kShadeNear = 0x552e04, kShadeFar = 0x552e08, kShadeReach = 0x552e0c, kShadeScale = 0x552e10;
// The race: split screen, the network's, the track's number; the loading stopped.
constexpr u32 kLoadStopped = 0x55e88c;
// The cars (the headlights): their count and pointers.
constexpr u32 kCarCount = 0x5efd9c, kCars = 0x5efac8;
// The objects' animation states, 3 bytes each.
constexpr u32 kObjectStates = 0x5dd230, kObjectStateSize = 3;
// The models by distance: 3 records of 12 bytes.
constexpr u32 kModels = 0x552e20;
// The .col file, its records, the track's textures and their handle.
constexpr u32 kColFile = 0x552e18, kColVertices = 0x552e14, kColObjects = 0x5dd844, kColLights = 0x5dd840;
constexpr u32 kTexturesFile = 0x5dd850, kTexturesCount = 0x5dd854, kTexturesLeft = 0x5dd85c, kTexturesAll = 0x5dd860;
constexpr u32 kObjectPool = 0x5dd848;
// The ambient sound played last, and the pass's half-second counter.
constexpr u32 kAmbientLast = 0x552e44, kFrameCounter = 0x5f1fa8;
// The views' buckets of polygons.
constexpr u32 kBucketOpaque = 0x7dcfe8, kBucketA = 0x7dcff4, kBucketB = 0x7dcff0, kBucketC = 0x7dcfe4;
constexpr u32 kBucketOrdered = 0x7dcff8, kWorldsDrawn = 0x7a3a60;
// Strings and constants of the game's.
constexpr u32 kNoName = 0x536c60, kNoName2 = 0x536d10;
// The headlights' own matrix (the identity) and point (the origin), what a call without them is handed
// (nfs3.exe 0x41a880 and 0x41a8a4).
constexpr u32 kHeadlightsBox[9] = {0x3f800000, 0, 0, 0, 0x3f800000, 0, 0, 0, 0x3f800000};
constexpr u32 kHeadlightsPoint[3] = {0, 0, 0};

/* A loop's safepoint, as the game's code has one at each loop's head: the
 * arena's context handed over when another thread (the sound's timer, its
 * mixer) has waited for it.  The only thing a core without callees takes the
 * CPU for. */
void safepoint(App* app)
{
    app->safepoint();
}

u16 half(App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

void putHalf(App* app, u32 address, u16 value)
{
    app->getMemory<u16>(address) = value;
}

Float f32(App* app, u32 address)
{
    return Float(app->getMemory<float>(address));
}

Float f64(App* app, u32 address)
{
    return Float(app->getMemory<double>(address));
}

void putF32(App* app, u32 address, const Float& value)
{
    app->getMemory<float>(address) = float(value);
}

/* The block of number `index`: kBlocks + index * 0x5c0, as the code works it
 * out (lea, sub, shl 3, sub, shl 6). */
u32 blockOffset(u32 index)
{
    return index * kBlockSize;
}

/* The vector `vector` turned by the 3 by 3 matrix at `matrix` into `to`:
 * each row's products summed in the code's order (the turn every view takes
 * of a place, inline in the code). */
void turnVector(App* app, const float* vector, u32 matrix, float* to)
{
    const u32 m = matrix;
    const Float a = fp::mul(Float(vector[0]), f32(app, m));
    const Float b = fp::mul(Float(vector[0]), f32(app, m + 4));
    const Float c = fp::mul(Float(vector[0]), f32(app, m + 8));
    const Float d = fp::mul(Float(vector[1]), f32(app, m + 0xc));
    const Float e = fp::mul(Float(vector[1]), f32(app, m + 0x10));
    const Float f = fp::mul(Float(vector[1]), f32(app, m + 0x14));
    const Float x = fp::add(a, d), y = fp::add(b, e), z = fp::add(c, f);
    const Float g = fp::mul(Float(vector[2]), f32(app, m + 0x18));
    const Float h = fp::mul(Float(vector[2]), f32(app, m + 0x1c));
    const Float i = fp::mul(Float(vector[2]), f32(app, m + 0x20));
    const Float rx = fp::add(x, g), ry = fp::add(y, h), rz = fp::add(z, i);
    to[0] = float(rx);
    to[1] = float(ry);
    to[2] = float(rz);
}

/* A float's bits, and the float of bits, as the code moves them through a
 * register. */
u32 bitsOf(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

Float floatOf(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

/* cmp al, ah; ja; mov al, ah: the larger of two bytes. */
u8 larger(u8 a, u8 b)
{
    return a > b ? a : b;
}

/* The same to the caller's `slot`. */
u32 arenaRoom(App* app, u32* slot, u32 bytes)
{
    const u32 room = frontend::rendercars::host::arenaTake(app, slot, bytes);
    return room;
}

/* Render_GetTm's next (0x4bbe40): where the arena is now, to the caller's `slot`; 1, 0 when it has run out. */
u32 arenaNext(App* app, u32* slot)
{
    const u32 room = frontend::rendercars::host::arenaHere(app, slot);
    return room;
}

/* The sound's stream topped up (0x4a33d0), as the track's long loops do it. */
void topUp(App* app)
{
    frontend::raceloading::stopCheck(app);
}

/* `bytes` bytes of the game's heap (0x4e1620), `name` the string it is
 * known by, no flags; their address (in eax too). */
u32 allocate(App* app, u32 name, u32 bytes)
{
    return ea::reserved(app, name, bytes, 0);
}

/* The heap's block at `block` given back (0x4e1890); what that gives back,
 * in eax too. */
u32 freeBlock(App* app, u32 block)
{
    return ea::purgeBlock(app, block);
}

/* The game's memmove (0x4ea4f0): `bytes` from `from` to `to`.  By address:
 * the .frd's readers leave what it leaves in eax (ea::moveMemory gives back
 * only whether the game went on).  That eax. */
u32 memmove(App* app, u32 to, u32 from, u32 bytes)
{
    ea::moveMemory(app, to, from, bytes);
    // The eax the game's memmove leaves: `from` where the copy runs backwards, else past the bytes copied to.
    return to > from && to < from + bytes ? from : to + bytes;
}

}  // namespace

// The typed cores a core calls before they are defined.
u32 readFrd(App* app, u32 to, u32 bytes);
std::optional<u32> takeFromArena(App* app, u32 bytes);
void freeTheArena(App* app);
void startViewsOver(App* app);
void freeCollisionFile(App* app);
u32 chooseView(App* app, u32 index);
u32 scaledColour(u32 colour, u32 factor);
void turnOfAngles(App* app, u32 first, u32 second, u32 third, u32 into);
void turnOfPitchYaw(App* app, u32 pitch, u32 yaw, u32 into);
bool blockDrawn(App* app, u32 camera, u32 index);

/* 0x418cc0's: the file or address at `file` opened, shown normally, by the
 * system's shell.  The port opens nothing outside the game (it says so in
 * the log). */
void openWithShell(App* app, u32 file)
{
    NFS2_USE(app);
    NFS2_USE(file);
    os::debugBreak();
}

// A colour's alpha (ARGB); the tint's percents of red, green and blue (kTint, +4, +8).
constexpr u32 kAlpha = 0xff000000, kTintRed = 0, kTintGreen = 4, kTintBlue = 8;

/* A colour's channel `shift` bits up taken to `percent` per cent, as the code
 * works it out: the byte times the percent, divided by 100 signed. */
u32 tintedChannel(u32 colour, unsigned shift, u32 percent)
{
    return u32(i32(((colour >> shift) & 0xff) * percent) / 100);
}

/* The colours a run of `count` does, as the code leaves the count in eax. */
u32 coloursDone(u32 count)
{
    return s32(count) > 0 ? count : 0;
}

/* 0x419660's: the `count` colours at `colours` (ARGB) tinted -- red, green
 * and blue each to its percent of the tint, alpha kept. */
void tintColourRun(App* app, u32 count, u32 colours)
{
    for (u32 done = 0;; ++done)
    {
        safepoint(app);
        if (s32(done) >= s32(count))
            break;
        const u32 place = colours + done * 4, colour = at(app, place);
        const u32 red = tintedChannel(colour, 16, at(app, kTint + kTintRed));
        const u32 green = tintedChannel(colour, 8, at(app, kTint + kTintGreen)) << 8;
        const u32 blue = tintedChannel(colour, 0, at(app, kTint + kTintBlue));
        put(app, place, (red << 16) | (colour & kAlpha) | green | blue);
    }
}

// An object list: its count, then its objects, 0x34 bytes each: +0x18 its extra data's size, +0x1c the
// data, +0x20 its vertices' count, +0x24 its vertices (12 bytes each), +0x28 their colours, +0x2c its
// polygons' count, +0x30 its polygons (14 bytes each).
constexpr u32 kListCount = 0, kListObjects = 4, kObjectSize = 0x34, kObjectExtraSize = 0x18, kObjectExtra = 0x1c,
                kObjectVertexCount = 0x20, kObjectVertices = 0x24, kObjectColours = 0x28, kObjectPolygonCount = 0x2c,
                kObjectPolygons = 0x30, kVertexSize = 12, kColourSize = 4, kPolygonSize = 14;
// A block's own vertices' count (+0x58) and colours (+0x74); the lists of objects tinted with it.
constexpr u32 kBlockVertexCount = 0x58, kBlockColours = 0x74;
constexpr u32 kBlockLists[] = {0x564, 0x56c, 0x574};

/* 0x419720's: the colours of each object of the list at `list` tinted.  What
 * the code leaves in eax: the last object's colours done, or the list where
 * it has none. */
u32 tintObjects(App* app, u32 list)
{
    u32 left = list, object = at(app, list + kListObjects);
    for (u32 remaining = at(app, list + kListCount);; object += kObjectSize)
    {
        safepoint(app);
        if (remaining-- == 0)
            break;
        const u32 count = at(app, object + kObjectVertexCount);
        tintColourRun(app, count, at(app, object + kObjectColours));
        left = coloursDone(count);
    }
    return left;
}

/* 0x419750's: the whole track's colours tinted: the track's objects, then
 * each block's three lists of objects and its own vertices.  What the code
 * leaves in eax: the last block's colours done (the track objects' where
 * there is no block). */
u32 tintTrackColours(App* app)
{
    u32 left = tintObjects(app, kTrackObjects);
    for (u32 index = 0;; ++index)
    {
        safepoint(app);
        if (s32(index) > s32(at(app, kLastBlock)))
            break;
        const u32 block = kBlocks + blockOffset(index);
        for (const u32 list : kBlockLists)
            tintObjects(app, block + list);
        const u32 count = at(app, block + kBlockVertexCount);
        tintColourRun(app, count, at(app, block + kBlockColours));
        left = coloursDone(count);
    }
    return left;
}

/* 0x4197c0's: the `count` colours at `colours` made grey -- the mean of
 * red, green and blue in each, alpha opaque.  The last one, as the code
 * leaves it in eax; nullopt where there is none. */
std::optional<u32> greyColourRun(App* app, u32 count, u32 colours)
{
    std::optional<u32> last;
    for (u32 done = 0;; ++done)
    {
        safepoint(app);
        if (s32(done) >= s32(count))
            break;
        const u32 place = colours + done * 4, colour = at(app, place);
        const u32 mean = u32(i32(((colour >> 16) & 0xff) + ((colour >> 8) & 0xff) + (colour & 0xff)) / 3);
        last = mean | (mean << 8) | (mean << 16) | kAlpha;
        put(app, place, *last);
    }
    return last;
}

/* What greyColours leaves in eax: the last colour, or the count where none. */
u32 greyLeft(u32 count, const std::optional<u32>& last)
{
    return last ? *last : count;
}

/* 0x419840's: the colours of each object of the list at `list` made grey.
 * What the code leaves in eax: the last object's greyLeft, or the list where
 * it has none. */
u32 greyObjects(App* app, u32 list)
{
    u32 left = list, object = at(app, list + kListObjects);
    for (u32 remaining = at(app, list + kListCount);; object += kObjectSize)
    {
        safepoint(app);
        if (remaining-- == 0)
            break;
        const u32 count = at(app, object + kObjectVertexCount);
        left = greyLeft(count, greyColourRun(app, count, at(app, object + kObjectColours)));
    }
    return left;
}

/* 0x419870's: the whole track's colours made grey, as tintTrackColours goes.
 * What the code leaves in eax, as there. */
u32 greyTrackColours(App* app)
{
    u32 left = greyObjects(app, kTrackObjects);
    for (u32 index = 0;; ++index)
    {
        safepoint(app);
        if (s32(index) > s32(at(app, kLastBlock)))
            break;
        const u32 block = kBlocks + blockOffset(index);
        for (const u32 list : kBlockLists)
            greyObjects(app, block + list);
        const u32 count = at(app, block + kBlockVertexCount);
        left = greyLeft(count, greyColourRun(app, count, at(app, block + kBlockColours)));
    }
    return left;
}

/* 0x4198e0's: a list of objects read from the .frd into `list` -- its count,
 * then 0x34 bytes each, from the arena, with what each points at: its extra
 * data, its vertices, their colours and its polygons.  Each field's place
 * worked out afresh from the list, as the code does.  What the code leaves
 * in eax: the last read's (the memmove's), or what the arena gave where
 * there is no object. */
u32 readObjects(App* app, u32 list)
{
    readFrd(app, list + kListCount, 4);
    u32 left = takeFromArena(app, at(app, list + kListCount) * kObjectSize).value_or(0);
    put(app, list + kListObjects, left);
    struct Field
    {
        u32 offset, bytes;
    };
    // Its first five fields: 4, 4, 4, 12 and 4 bytes.
    static const Field kFirstFields[] = {{0, 4}, {4, 4}, {8, 4}, {0xc, 0xc}, {kObjectExtraSize, 4}};
    for (u32 index = 0;; ++index)
    {
        safepoint(app);
        if (s32(index) >= s32(at(app, list + kListCount)))
            break;
        const auto place = [&](u32 offset) { return at(app, list + kListObjects) + index * kObjectSize + offset; };
        // `bytes` of the arena taken, to the field at `offset`.
        const auto takeInto = [&](u32 offset, u32 bytes) {
            const u32 taken = takeFromArena(app, bytes).value_or(0);
            put(app, place(offset), taken);
        };
        for (const Field& field : kFirstFields)
            readFrd(app, place(field.offset), field.bytes);
        const u32 object = place(0), extraSize = at(app, object + kObjectExtraSize);
        if (extraSize == 0)
            put(app, object + kObjectExtra, 0);
        else
        {
            takeInto(kObjectExtra, extraSize);
            readFrd(app, at(app, place(kObjectExtra)), at(app, place(kObjectExtraSize)));
        }
        readFrd(app, place(kObjectVertexCount), 4);
        takeInto(kObjectVertices, at(app, place(kObjectVertexCount)) * kVertexSize);
        const u32 vertices = place(0);
        readFrd(app, at(app, vertices + kObjectVertices), at(app, vertices + kObjectVertexCount) * kVertexSize);
        takeInto(kObjectColours, at(app, place(kObjectVertexCount)) * kColourSize);
        readFrd(app, at(app, place(kObjectColours)), at(app, place(kObjectVertexCount)) * kColourSize);
        readFrd(app, place(kObjectPolygonCount), 4);
        takeInto(kObjectPolygons, at(app, place(kObjectPolygonCount)) * kPolygonSize);
        const u32 last = place(0);
        const u32 read =
            readFrd(app, at(app, last + kObjectPolygons), at(app, last + kObjectPolygonCount) * kPolygonSize);
        left = read;
    }
    return left;
}

// A light or sound source of the .frd: 0x2f bytes, +4 its kind's record, +0x2b's high word its kind,
// +0x2c set where the kind is the game's (kLightKinds: a record's address each), else the track's
// (kTrackKinds: 0x2c bytes each); a kind's record +4 what the light is given.
constexpr u32 kLightSize = 0x2f, kLightKindRecord = 4, kLightKindWord = 0x2b, kLightGameKind = 0x2c,
                kTrackKindSize = 0x2c, kKindRecord = 4;

/* 0x419ab0's: the track's lights and sound sources read from the .frd
 * (their count, then each into the arena), each given the record of its
 * kind.  What the code leaves in eax: the last one's record, or what the
 * arena gave where there is none. */
u32 readTrackLights(App* app)
{
    readFrd(app, kLightCount, 4);
    u32 left = takeFromArena(app, at(app, kLightCount) * kLightSize).value_or(0);
    put(app, kLights, left);
    for (u32 index = 0;; ++index)
    {
        safepoint(app);
        if (s32(index) >= s32(at(app, kLightCount)))
            break;
        readFrd(app, at(app, kLights) + index * kLightSize, kLightSize);
        const u32 light = at(app, kLights) + index * kLightSize;
        const u32 kind = u32(s32(at(app, light + kLightKindWord)) >> 16);
        if (byte(app, light + kLightGameKind) != 0)
            left = at(app, at(app, kLightKinds + kind * 4) + kKindRecord);
        else
            left = at(app, kind * kTrackKindSize + at(app, kTrackKinds) + kKindRecord);
        put(app, light + kLightKindRecord, left);
    }
    return left;
}

/* 0x419b60's: the arena allocated (0x310000 bytes, unnamed) and none of it
 * used.  Its address, as the code leaves it in eax. */
u32 startArena(App* app)
{
    put(app, kArenaUsed, 0);
    const u32 arena = allocate(app, kNoName, kArenaSize);
    put(app, kArena, arena);
    return arena;
}

/* 0x419b90's: the arena freed, if there is one, and forgotten. */
void freeTheArena(App* app)
{
    const u32 arena = at(app, kArena);
    if (arena == 0)
        return;
    freeBlock(app, arena);
    put(app, kArena, 0);
    put(app, kArenaUsed, 0);
}

/* 0x419bc0's: `bytes` of the arena, the use moved past them; nullopt where
 * they would take it past its size (the use stored as it was). */
std::optional<u32> takeFromArena(App* app, u32 bytes)
{
    const u32 used = at(app, kArenaUsed), after = bytes + used;
    if (s32(after) > s32(kArenaSize))
    {
        put(app, kArenaUsed, used);
        return std::nullopt;
    }
    const u32 taken = at(app, kArena) + used;
    put(app, kArenaUsed, after);
    return taken;
}

/* 0x419bf0's: `bytes` of the .frd moved to `to` (the game's memmove), the
 * reading moved on past them.  What the memmove leaves in eax. */
u32 readFrd(App* app, u32 to, u32 bytes)
{
    const u32 moved = memmove(app, to, at(app, kFrdAt), bytes);
    put(app, kFrdAt, at(app, kFrdAt) + bytes);
    return moved;
}

// The driver's bit (kDriverBits) of a grey track.
constexpr u8 kDriverGrey = 2;

/* The port's: the box around a block's vertices, found when the block is first drawn (blockOffScreen). */
struct BlockBox
{
    bool found = false;
    float low[3], high[3];
};
std::vector<BlockBox> s_blockBoxes;  // by the blocks' numbers

/* 0x41a100's: the track's geometry loaded (the .frd read), its colours
 * tinted and, on a driver that wants it, made grey.  What the code leaves in
 * eax (tintTrackColours' or greyTrackColours'). */
u32 loadTrackGeometry(App* app)
{
    loader::frdLoaded(app);
    s_blockBoxes.clear();
    u32 left = tintTrackColours(app);
    if ((byte(app, kDriverBits) & kDriverGrey) != 0)
        left = greyTrackColours(app);
    return left;
}

// A screen's vertex record: +0x14 its outcode.
constexpr u32 kVertexOutcode = 0x14;

/* A float's size as the code takes it, by its bits: only a value under 0
 * negated, anything else (a NaN too) kept to the bit. */
u32 sizeBits(u32 bits)
{
    return Float(0.0) > floatOf(bits) ? bitsOf(float(-floatOf(bits))) : bits;
}

/* A size at most 1, as the code clamps it: 0 under 0 (an x87 compare), else
 * its bits against 1's as an int (a NaN with its sign set kept). */
u32 clampedBits(u32 bits)
{
    constexpr u32 kOne = 0x3f800000;
    if (Float(0.0) > floatOf(bits))
        return 0;
    return s32(bits) > s32(kOne) ? kOne : bits;
}

/* The colour scaled by the 16.16 factor (0x10000 and up taken as 0xffff):
 * the factor's high byte times each channel, two at a time, as the code's
 * two muls do. */
u32 scaledColour(u32 colour, u32 factor)
{
    if (s32(factor) >= 0x10000)
        factor = 0xffff;
    const u32 by = (factor >> 8) & 0xff;
    const u32 even = (colour & 0xff00ff) * by, odd = ((colour & 0xff00ff00) >> 8) * by;
    return (odd & 0xff00ff00) | ((even >> 8) & 0xff00ff);
}

constexpr float kOffMiddleScale = 0.5f;  // [0x536c74]; how much off the view's middle darkens
constexpr u32 kShadeToFactor = 0x536c7c;   // a double: the shade to a 16.16 factor

/* 0x41a3e0's: the colour of a track vertex darkened, to [to] -- by how far
 * off the view's middle it is (|x| and |y|, `xBits` and `yBits` as the code
 * has them, over its depth, each clamped to 1, their sum times 0x536c74 off
 * 1) and, beyond the near distance, by its depth over the shading's range
 * (shadeDistances).  The colour, as the code leaves it in eax. */
u32 shadeTrackVertex(App* app, u32 xBits, u32 yBits, float depth, u32 colour, u32 to)
{
    const float inverse = float(fp::div(Float(1.0), Float(depth)));
    float shade = 1.0f;
    const u32 absX = sizeBits(xBits), absY = sizeBits(yBits);
    const float across = float(fp::mul(floatOf(absX), Float(inverse)));
    const float up = float(fp::mul(Float(inverse), floatOf(absY)));
    // An x87 compare: beyond the near distance only where ordered and over.
    if (Float(depth) > f32(app, kShadeNear))
    {
        const Float beyond = fp::mul(fp::sub(Float(depth), f32(app, kShadeNear)), f32(app, kShadeScale));
        shade = float(fp::sub(Float(1.0), beyond));
    }
    const Float sum = fp::add(floatOf(clampedBits(bitsOf(across))), floatOf(clampedBits(bitsOf(up))));
    const Float off = fp::mul(sum, Float(kOffMiddleScale));
    const Float darkened = fp::mul(fp::sub(Float(1.0), off), Float(shade));
    const Float factor = fp::mul(darkened, f64(app, kShadeToFactor));
    const u32 shaded = scaledColour(colour, u32(fp::toInteger<s32>(factor)));
    put(app, to, shaded);
    return shaded;
}

// A camera: its kind (+0, 1 the mirror's pass), its place (+8), its view box (+0x38), its matrix (+0x44);
// the shading's: the light's reach (+0x64), the near and far distances (+0x68, +0x6c).
constexpr u32 kCameraKind = 0, kCameraNode = 4, kCameraPlace = 8, kCameraBox = 0x38, kCameraMatrix = 0x44,
                kCameraReach = 0x64, kCameraNear = 0x68, kCameraFar = 0x6c;

/* 0x41a800's: the shading's distances for the camera at `camera` scaled by
 * `scale`: its near and far ones, the far at least 1 past the near; the
 * light's reach; 1 / (far - near).  The far one as stored (its bits, as the
 * code leaves them in eax). */
u32 shadeDistances(App* app, u32 camera, float scale)
{
    const Float s = Float(scale);
    const Float nearDistance = fp::mul(f32(app, camera + kCameraNear), s);
    const Float farDistance = fp::mul(s, f32(app, camera + kCameraFar));
    put(app, kShadeReach, at(app, camera + kCameraReach));
    putF32(app, kShadeNear, nearDistance);
    putF32(app, kShadeFar, farDistance);
    const float nearPlusOne = float(fp::add(Float(1.0), f32(app, kShadeNear)));
    // An x87 compare: the far one kept only where it is over (a NaN either side takes the near's).
    const u32 farthest = f32(app, kShadeFar) > Float(nearPlusOne) ? at(app, kShadeFar) : bitsOf(nearPlusOne);
    const Float inverse = fp::div(Float(1.0), fp::sub(floatOf(farthest), f32(app, kShadeNear)));
    put(app, kShadeFar, farthest);
    putF32(app, kShadeScale, inverse);
    return farthest;
}

/* An object's vertices to the screen (vertices::objectVerticesList): turned
 * by the matrix `matrix`, moved by the vector `move`, `count` of them
 * at `vertices`, their colours at `colours`, the screen's records out to
 * `records`. */
void objectVerticesList(App* app, const float* matrix, const float* move, u32 count,
                        u32 vertices, u32 colours, u32 records)
{
    vertices::objectVerticesListCore(app, matrix, move, count, vertices, colours, records);
}

/* The place at `point` less the camera's, turned by its matrix: the view's
 * move into `into`. */
void pointIntoView(App* app, u32 camera, u32 point, float* into)
{
    const float apart[3] = {float(fp::sub(f32(app, point), f32(app, camera + kCameraPlace))),
                            float(fp::sub(f32(app, point + 4), f32(app, camera + kCameraPlace + 4))),
                            float(fp::sub(f32(app, point + 8), f32(app, camera + kCameraPlace + 8)))};
    turnVector(app, apart, camera + kCameraMatrix, into);
}

/* 0x41a8d0's: the point at `point` taken into the camera's view and the
 * object's vertices into view from it (objectVerticesList). */
void viewVertices(App* app, u32 camera, u32 point, u32 count, u32 vertices, u32 colours,
                  u32 records)
{
    float move[3] = {};
    pointIntoView(app, camera, point, move);
    objectVerticesList(app, &app->getMemory<float>(camera + kCameraMatrix), move, count, vertices, colours,
                       records);
}

/* 0x41a9b0's: viewVertices for an object turned by its own matrix at
 * `turn`: the point into the camera's view, the object's matrix times the
 * camera's, then its vertices into view. */
void viewTurnedVertices(App* app, u32 camera, u32 turn, u32 point, u32 count, u32 vertices,
                        u32 colours, u32 records)
{
    float matrix[9] = {}, move[3] = {};
    pointIntoView(app, camera, point, move);
    vertices::vec::multiply(&app->getMemory<float>(turn), &app->getMemory<float>(camera + kCameraMatrix), matrix);
    objectVerticesList(app, matrix, move, count, vertices, colours, records);
}

// The view's distances the track's model gets coarser at: the middle one's (+0x40) and the coarsest's (+0x44).
constexpr u32 kViewMiddleFrom = 0x40, kViewCoarsestFrom = 0x44;

/* Whether the square of a distance is within `reach`'s own, an x87 compare: false for a NaN.  At a race's 64 bits
 * the square of a float is whole, as it is in a double. */
bool within(float squared, float reach)
{
    return (nfs::ExtendedMode::s_on ? double(reach) * double(reach) : double(render::times(reach, reach)))
           >= double(squared);
}

/* 0x41aa60's: which of the track's models (0 the coarsest, 2 the detailed
 * one) to draw at the square `squared` of a distance for the camera at
 * `camera`: past the view's coarsest distance, 0; past its middle one, 1;
 * else 2 -- x87 compares, a NaN counting as past.  The mirror's pass always
 * 0 -- the port's change (the port's mirror detail change): asked through
 * nfs3hp::mirrorAsMain, which answers as the main view would with the mirror
 * drawn in full. */
u32 modelAt(App* app, u32 camera, float squared)
{
    if (mirrorAsMain(at(app, camera + kCameraKind)) == kMirrorPass)
        return 0;
    const u32 view = at(app, kView);
    if (!within(squared, app->getMemory<float>(view + kViewCoarsestFrom)))
        return 0;
    return within(squared, app->getMemory<float>(view + kViewMiddleFrom)) ? 2 : 1;
}

// A view's groups of 8 blocks: +0xc the one its block is in, +0x10 the same of +4 once moved there; +0x14
// cleared to -1 where the group changed, what it held kept at +0x18.
constexpr u32 kViewGroup = 0xc, kViewGroupNow = 0x10, kViewGroupMark = 0x14, kViewGroupMarkBefore = 0x18;

/* The block of the camera's node (carstate::cameraNode). */
u32 cameraNode(App* app, u32 node)
{
    const u32 block = carstate::nodeOfCamera(app, node);
    return block;
}

/* 0x41aaf0's: the view's distances worked out, view `index` the one drawn,
 * and the block the camera is in its block, 8 to a group.  The group, as the
 * code leaves it in edx. */
u32 viewOnCameraBlock(App* app, u32 camera, u32 index)
{
    render::viewDistancesSet(app);
    chooseView(app, index);
    const u32 block = cameraNode(app, at(app, camera + kCameraNode));
    const u32 view = at(app, kView), group = u32(s32(block) >> 3), before = at(app, view + kViewGroup);
    put(app, view + kViewBlock, block);
    if (group != before)
    {
        put(app, view + kViewGroup, group);
        const u32 mark = at(app, view + kViewGroupMark);
        put(app, view + kViewGroupMark, 0xffffffff);
        put(app, view + kViewGroupMarkBefore, mark);
    }
    const u32 drawn = at(app, kView), now = u32(s32(at(app, drawn + kViewBlock)) >> 3);
    put(app, drawn + kViewGroupNow, now);
    return now;
}

// A block's polygon groups by list: the count at +4 * list, the polygons at +0x2c + 4 * list; a polygon
// its four corners' numbers (words at +0, +2, +4, +6).  A lit corner (0x1c bytes, as 0x41a550 leaves it):
// +4 and +6 words 0 where the first and second light reach it, +8 its vertex, +0x14.. and +0x18.. the two
// lights' colour bytes; a vertex: +8 its depth, +0x10.. its colour bytes, +0x14 its screen's outcode.
constexpr u32 kGroupPolygons = 0x2c, kLitCornerSize = 0x1c, kViewWorldEnd = 0x30;

/* The three colour bytes of a lit corner's vertex, blue, green and red, each raised to the corner's at `from`
 * where that is larger. */
void raiseColour(App* app, u32 corner, u32 from)
{
    const u32 to = at(app, corner + 8) + 0x10;
    for (u32 k = 0; k < 3; ++k)
        putByte(app, to + k, larger(byte(app, corner + from + k), byte(app, to + k)));
}

/* 0x41ab40's: the headlights' light on the polygons of group `list` of
 * block `block`: the lit corners at `corners` of each polygon's four that
 * the first and then the second light reach raise their vertex's colour
 * bytes to theirs -- not a polygon past the world's end (an x87 compare, a
 * NaN not past) or off the screen on one side.  The polygons gone
 * through. */
u32 lightPolygons(App* app, u32 block, u32 list, u32 corners)
{
    const u32 group = kBlocks + blockOffset(block) + list * 4, count = at(app, group);
    u32 polygon = at(app, group + kGroupPolygons);
    u32 done = 0;
    for (;; ++done, polygon += kPolygonSize)
    {
        safepoint(app);
        if (s32(done) >= s32(count))
            break;
        const auto corner = [&](u32 word) {
            return corners + u32(s32(std::int16_t(half(app, polygon + word)))) * kLitCornerSize;
        };
        const u32 first = corner(0), second = corner(2), third = corner(4), fourth = corner(6);
        const u32 vertex = at(app, first + 8);
        if (f32(app, vertex + 8) > f32(app, at(app, kView) + kViewWorldEnd))
            continue;
        const auto outcode = [&](u32 c) { return u32(byte(app, at(app, c + 8) + kVertexOutcode)); };
        if ((outcode(fourth) & (u32(byte(app, vertex + kVertexOutcode)) & outcode(second) & outcode(third))) != 0)
            continue;
        for (const u32 c : {first, second, third, fourth})
            if (half(app, c + 4) == 0)
                raiseColour(app, c, 0x14);
        for (const u32 c : {first, second, third, fourth})
            if (half(app, c + 6) == 0)
                raiseColour(app, c, 0x18);
    }
    return done;
}

/* The drawing's state reset (0x4bbf20). */
void stateReset(App* app)
{
    frontend::rendercars::openListStart(app);
}

// A state record of the drawing's: 0x10 bytes, +0 0, +4 its kind (a word, 5), +8 0xd, +0xc the last's 1.
constexpr u32 kStateRecordSize = 0x10;

/* A state record of the drawing's at *record, where Render_GetTm gave room
 * for one: kind 5, 0xd, `last`. */
void stateRecord(App* app, u32* record, u32 last)
{
    const u32 room = arenaRoom(app, record, kStateRecordSize);
    if (room != 0)
    {
        putHalf(app, *record + 4, 5);
        put(app, *record, 0);
        put(app, *record + 8, 0xd);
        put(app, *record + 0xc, last);
    }
}

/* The state record `record` made a list of its own into `pair`, and the
 * lists `first` then `second` (pairs of first and last) joined into the
 * list's pair at `list`. */
void joinRecord(App* app, u32 record, u32* pair, u32 list, bool recordFirst, u32* joined)
{
    const u32 listFirst = at(app, list), listLast = at(app, list + 4);
    frontend::rendercars::host::listOfOne(app, record, pair);
    const u32 pairFirst = pair[0], pairLast = pair[1];
    if (recordFirst)
        frontend::rendercars::host::joinLists(app, joined, pairFirst, pairLast, listFirst, listLast);
    else
        frontend::rendercars::host::joinLists(app, joined, listFirst, listLast, pairFirst, pairLast);
    put(app, list, joined[0]);
    put(app, list + 4, joined[1]);
}

/* 0x41b8c0's: the list at `list` (its first and last record), if not
 * empty, put between two state records of the drawing's (0x10 bytes from
 * Render_GetTm, kind 5, 0xd, the first +0xc 0 and the last 1): the drawing's
 * state reset, each record made a list of its own and the lists joined. */
void bracketOrdered(App* app, u32 list)
{
    if (at(app, list) == 0)
        return;
    // The frame's words as C++ locals: the state record's place, the two records' lists and the two joined lists.
    u32 record = 0, firstPair[2] = {}, secondPair[2] = {}, firstJoined[2] = {}, secondJoined[2] = {};
    stateReset(app);
    stateRecord(app, &record, 0);
    joinRecord(app, record, firstPair, list, true, firstJoined);
    stateRecord(app, &record, 1);
    joinRecord(app, record, secondPair, list, false, secondJoined);
}

// A block's neighbours drawn with it (+0xb4: 300, a word read every 4 bytes, -1 none) and its sound
// sources (+0x5b0 their count, +0x5b4 them).
constexpr u32 kBlockNeighbours = 0xb4, kNeighbourCount = 300, kBlockSourceCount = 0x5b0, kBlockSources = 0x5b4;
constexpr u32 kAmbientSlot = 0x12, kAmbientSlotSecond = 0x20;
// The second player's camera (+4 not 0).
constexpr u32 kCameraPlayer = 4;

u32 heardSources(App* app, u32 camera, u32 sources, u32 heard);

/* 0x41bb50's: the ambient sounds around the camera (none in the mirror's
 * pass): the view on its block, the sound sources of each of the block's
 * neighbours heard; none heard, the ambient slot stopped (0x12, or 0x20 for
 * the second player).  What the code leaves in eax: the slot's stopping's,
 * else what the last neighbour left (its sources' heard, its block's offset,
 * or its place where there is none); the camera in the mirror's pass. */
u32 ambientAround(App* app, u32 camera)
{
    if (at(app, camera + kCameraKind) != 0)
        return camera;
    viewOnCameraBlock(app, camera, at(app, camera + kCameraNode));
    const u32 neighbours = kBlocks + blockOffset(at(app, at(app, kView) + kViewGroupNow)) + kBlockNeighbours;
    u32 heard = 0, left = 0;
    for (u32 index = 0; index < kNeighbourCount; ++index)
    {
        safepoint(app);
        left = neighbours + index * 4;
        const u16 neighbour = half(app, left);
        if (neighbour == 0xffff)
            continue;
        safepoint(app);
        left = blockOffset(u32(s32(std::int16_t(neighbour))));
        if (at(app, kBlocks + left + kBlockSourceCount) == 0)
            continue;
        left = heardSources(app, camera, at(app, kBlocks + left + kBlockSources), heard);
        heard |= left;
    }
    if (heard != 0)
        return left;
    const int32_t stopped = port::slotStopped(
        app, i32(at(app, camera + kCameraPlayer) == 0 ? kAmbientSlot : kAmbientSlotSecond));
    return u32(stopped);
}

/* 0x41bc20's: whether the track's ambient sounds play: not in a split-screen
 * or network race but on track 0 (the settings' fields so named). */
bool ambientPlays(App* app)
{
    const auto& settings = gameSettings(app);
    return !((settings.weather != 0 || settings.night != 0) && settings.track == 0);
}

// A light of the track's: its place (+0x4c) and its reach (+0x6c).
constexpr u32 kLightPlace = 0x4c, kLightReach = 0x6c;

/* 0x41bc50's: whether the light at `light` shines away from the camera:
 * its place taken into the camera's view (0x4e0430, into the code's local)
 * and its depth there against the light's own -(+0x6c) -- an x87 compare, so
 * a NaN either side is not behind. */
bool lightBehind(App* app, u32 light, u32 camera)
{
    float inView[3];
    vertices::vec::transform(1, vertices::vec::floats(app, light + kLightPlace),
                             vertices::vec::floats(app, camera + kCameraMatrix),
                             vertices::vec::floats(app, camera + kCameraBox), inView);
    return Float(-f32(app, light + kLightReach)) > Float(inView[2]);
}

// carstate::zoomOfView (0x4227e0): the light's spread, as the x87's stack has it.
// The screen's projection (scales x, y; centres x, y) and its bounds: the depth's (1 / z), y's top and
// bottom, x's left and right.
constexpr u32 kScreenScaleX = 0x56009c, kScreenScaleY = 0x5600a0, kScreenMiddleX = 0x5600a4,
                kScreenMiddleY = 0x5600a8;
constexpr u32 kScreenDepth = 0x7d34f8, kScreenTop = 0x7d3504, kScreenBottom = 0x7d3500, kScreenLeft = 0x7d34fc,
                kScreenRight = 0x7d350c;
constexpr u32 kOutBehind = 0x10, kOutAbove = 8, kOutBelow = 4, kOutLeft = 1, kOutRight = 2;
constexpr u32 kDepthOffZero = 0x37800080;  // the depth a corner at 0 is given, as bits

/* An int of a float's bits against a bound, as the code compares them: its
 * sign set, or signed under. */
bool underBits(u32 bits, u32 bound)
{
    return (bits & 0x80000000) != 0 || s32(bits) < s32(bound);
}

/* 0x41bc90's: whether the box of four corners at `box` is out of the light
 * `light`'s cone: each corner turned by the matrix at `matrix` and moved by
 * the vector at `origin`, its depth kept off 0, projected onto the screen
 * with the screen's outcode, and |x| times the light's spread (at most 1)
 * against |depth|.  Out where every corner is beside the cone (x87
 * compares, a NaN not beside) and all are off the screen on one side. */
bool boxOutOfCone(App* app, u32 light, u32 box, u32 matrix, u32 origin)
{
    const Float value = carstate::zoomOfView(app, light);
    // An x87 compare: over 1, or a NaN, is 1.
    const float spread = Float(1.0) < value || value != value ? 1.0f : float(value);
    u32 sideX[4], sideZ[4];
    u8 outcodes[4];
    for (u32 index = 0; index < 4; ++index)
    {
        // The corner in view: x, y, z as the code stores them (into its frame).
        const Float a = fp::mul(f32(app, box + index * 12), f32(app, matrix));
        const Float b = fp::mul(f32(app, box + index * 12), f32(app, matrix + 4));
        const Float c = fp::mul(f32(app, box + index * 12), f32(app, matrix + 8));
        const Float d = fp::mul(f32(app, box + index * 12 + 4), f32(app, matrix + 0xc));
        const Float e = fp::mul(f32(app, box + index * 12 + 4), f32(app, matrix + 0x10));
        const Float f = fp::mul(f32(app, box + index * 12 + 4), f32(app, matrix + 0x14));
        const Float x0 = fp::add(a, d), y0 = fp::add(b, e), z0 = fp::add(c, f);
        const Float g = fp::mul(f32(app, box + index * 12 + 8), f32(app, matrix + 0x18));
        const Float h = fp::mul(f32(app, box + index * 12 + 8), f32(app, matrix + 0x1c));
        const Float i = fp::mul(f32(app, box + index * 12 + 8), f32(app, matrix + 0x20));
        const float turnedX = float(fp::add(x0, g)), turnedY = float(fp::add(y0, h)), turnedZ = float(fp::add(z0, i));
        const float x = float(fp::add(f32(app, origin), Float(turnedX)));
        const float y = float(fp::add(f32(app, origin + 4), Float(turnedY)));
        u32 zBits = bitsOf(float(fp::add(f32(app, origin + 8), Float(turnedZ))));
        if ((zBits & 0x7fffffff) == 0)
            zBits = kDepthOffZero;
        const float inverse = float(fp::div(Float(1.0), floatOf(zBits)));
        const Float p = fp::mul(f32(app, kScreenScaleX), Float(inverse));
        const Float q = fp::mul(f32(app, kScreenScaleY), Float(inverse));
        const Float qy = fp::mul(q, Float(y));
        const Float px = fp::mul(p, Float(x));
        const u32 screenX = bitsOf(float(fp::add(px, f32(app, kScreenMiddleX))));
        const u32 screenY = bitsOf(float(fp::add(qy, f32(app, kScreenMiddleY))));
        // The outcode: behind the near plane; else above, below, left, right of the screen.
        u32 outcode = 0;
        if ((bitsOf(inverse) & 0x80000000) != 0 || s32(bitsOf(inverse)) >= s32(at(app, kScreenDepth)))
            outcode = kOutBehind;
        else
        {
            if (underBits(screenY, at(app, kScreenTop)))
                outcode |= kOutAbove;
            else if (s32(screenY) > s32(at(app, kScreenBottom)))
                outcode |= kOutBelow;
            if (underBits(screenX, at(app, kScreenLeft)))
                outcode |= kOutLeft;
            else if (s32(screenX) > s32(at(app, kScreenRight)))
                outcode |= kOutRight;
        }
        outcodes[index] = u8(outcode);
        // |z|, and |x| times the spread.
        sideZ[index] = Float(0.0) > floatOf(zBits) ? bitsOf(float(-floatOf(zBits))) : zBits;
        const u32 xBits = bitsOf(x);
        const u32 absX = Float(0.0) > Float(x) ? bitsOf(float(-Float(x))) : xBits;
        sideX[index] = bitsOf(float(fp::mul(floatOf(absX), Float(spread))));
    }
    for (u32 index = 0; index < 4; ++index)
        if (!(floatOf(sideX[index]) > floatOf(sideZ[index])))
            return false;
    return (outcodes[0] & outcodes[1] & outcodes[2] & outcodes[3]) != 0;
}

constexpr u32 kTrackLists = 6;
// The buckets (8 bytes each, a list's pair): the four opaque ones sorted into the frame's, the ordered
// one at +0x28 bracketed, it and +0x20 added to the ordered bucket.
constexpr u32 kBucketsOrdered = 0x28, kBucketsSecond = 0x20;

/* An empty list's pair made (0x4bbe70, the code's local) and copied to `to`. */
void emptyPairTo(App* app, u32 to)
{
    u32 pair[2];
    frontend::rendercars::host::emptyList(pair);
    put(app, to, pair[0]);
    put(app, to + 4, pair[1]);
}

/* 0x41c1a0's: a view's buckets of polygons handed to the drawing: the six
 * lists of the track's (`heads`, `tails`) into the buckets at `buckets` (an
 * empty one where a list is), the four opaque buckets sorted into the
 * depth buckets, the ordered ones bracketed (bracketOrdered) and added, all
 * gathered, the buckets emptied and the view drawn. */
void drawBuckets(App* app, u32 view, u32 tails, u32 heads, u32 buckets)
{
    u32 gathered[2];
    frontend::rendercars::host::emptyList(gathered);
    for (u32 list = 0; list < kTrackLists; ++list)
    {
        const u32 head = at(app, heads + list * 4), to = buckets + list * 8;
        if (head == 0)
        {
            safepoint(app);
            emptyPairTo(app, to);
        }
        else
        {
            put(app, to, head);
            const u32 tail = at(app, tails + list * 4);
            put(app, tail, 0);
            put(app, to + 4, at(app, tails + list * 4));
        }
        safepoint(app);
        put(app, heads + list * 4, 0);
        put(app, tails + list * 4, 0);
    }
    static const u32 kOpaque[][2] = {{0, kBucketOpaque}, {8, kBucketA}, {0x18, kBucketB}, {0x10, kBucketC}};
    for (const auto& bucket : kOpaque)
    {
        vertices::depthBucketsCore(app, at(app, buckets + bucket[0]), at(app, bucket[1]));
    }
    bracketOrdered(app, buckets + kBucketsOrdered);
    frontend::rendereffects::drawListAdd(app, at(app, buckets + kBucketsOrdered),
                                                         at(app, buckets + kBucketsOrdered + 4), at(app, kBucketOrdered));
    frontend::rendereffects::drawListAdd(app, at(app, buckets + kBucketsSecond),
                                                         at(app, buckets + kBucketsSecond + 4), at(app, kBucketOrdered));
    vertices::gatherBucketsTo(app, 0, gathered);
    frontend::rendereffects::clearBuckets(app, 0);
    // The buckets emptied: an empty list copied in, in the code's order.
    for (const u32 bucket : {0u, 8u, 0x18u, 0x10u, 0x20u, kBucketsOrdered})
        emptyPairTo(app, buckets + bucket);
    // The view drawn, the gathered list's pair in edx.
    frontend::rendercars::host::drawListAt(app, view, gathered, 0);
}

// A car's flags (+0x200: 0x40 hidden, 0x20 its first light on), wrecked (+0x88), its lights on (+0x89),
// its place (+0x98); its two lights (+0x734, +0x660), each with its turn at +0x28 and its place at +0x58.
constexpr u32 kCarFlags = 0x200, kCarWrecked = 0x88, kCarLightsOn = 0x89, kCarPlace = 0x98;
constexpr u8 kCarHidden = 0x40, kCarFirstLightOn = 0x20;
constexpr u32 kFirstLight = 0x734, kSecondLight = 0x660, kLightTurn = 0x28, kLightAt = 0x58;
// The squares of the distances the headlights reach objects and blocks within (doubles), and the second
// light's dimming for each car's lit before (a float).
constexpr double kObjectsLitWithin = 22500.0;  // [0x536cb4]
constexpr double kBlocksLitWithin = 22500.0;  // [0x536cbc]
constexpr float kDimmedPerCar = 0.75f;  // [0x536cc4]
// A block's vertices (+0x70), its centre (+0x78) and its box of four corners (+0x84); the view's reach of
// a block (+0x34).
constexpr u32 kBlockVertices = 0x70, kBlockCentre = 0x78, kBlockBox = 0x84, kViewReach = 0x34;
// A block's animated objects (+0x5a4): 20 bytes each, +0xe its state's number (a word), +0x13 how it
// moves (2 when hit, 3 it falls); a state's bytes: its path (0xff still, 0xfe turning), its angle, 0.
constexpr u32 kBlockAnimated = 0x5a4, kAnimatedSize = 20, kAnimatedState = 0xe, kAnimatedMoves = 0x13;
constexpr u8 kMovesWhenHit = 2, kFalls = 3, kStateTurning = 0xfe;
// The lists of a view's polygons, six of them (a word each, heads and tails apart): the sixth the ordered
// one, the headlights' polygons'.
constexpr u32 kOrderedList = 5 * 4;

/* lightBehind (pointBehindView's) from a core: its return address's slot, as
 * the code's frame is handed on. */
bool lightAway(App* app, u32 light, u32 camera)
{
    return lightBehind(app, light, camera);
}

/* boxOutOfCone (litBoxOutside's) of the camera, the box and the light's turn
 * and place: the box out of the light's cone. */
bool boxUnlit(App* app, u32 camera, u32 box, u32 light)
{
    return boxOutOfCone(app, camera, box, light + kLightTurn, light + kLightAt);
}

/* vertices::boxOutside (0x41bf30) of the camera, the box and the light's turn
 * and place. */
bool boxOutsideLight(App* app, u32 camera, u32 box, u32 light)
{
    const u32 outside = vertices::boxOutsideCore(app, camera, box, light + kLightTurn,
                                                                           light + kLightAt);
    return outside != 0;
}

/* vertices::trackVertices (0x41a550): `count` vertices at `vertices` lit by
 * the light into the records at `records` (0x1c bytes each), their screen's
 * records at `screen`. */
void lightVertices(App* app, u32 light, u32 count, u32 vertices, u32 records, u32 screen)
{
    vertices::trackVerticesCore(app, light, count, vertices, records, screen);
}

/* port: the shading's distances for a police car's beacon, its reach 1 for what stands by the road and the road, 3.5
 * in the game.  A wall's corner little further from the beacon than that is within the turning beam's sides for a
 * quarter of a turn, but past its near end for a tick only: the whole piece flashed where the car stopped by a wall.
 * With 1 the light swells and fades there as it does farther off.  The beacon's own number stays the game's: the cars
 * next to it are coloured by it, all at once and by a jump (render::nightColourOf), so with 1 each car a police car
 * stood beside, and the cabin, went bright and dark again four times a second. */
void beaconDistances(App* app, u32 light)
{
    shadeDistances(app, light, 1.0f);
    putF32(app, kShadeReach, Float(1.0));
}

/* An object's points headlightsOnObjects lights: `count` of them at `points`
 * (12 bytes each), taken into view by the matrix at `matrix` and the point at
 * `point`, their screen's records at `vertices` (0x20 bytes each). */
struct LitPoints
{
    u32 count, matrix, point, points, vertices;
};

/* 0x41c310's for one light: each point taken into view (transformPoints),
 * lit (trackVertices) into a record, and its screen record's colour bytes
 * raised to the record's where the light reaches it (its +4, +6 words 0):
 * the first light's both colours, the second's first.  port: the code took the
 * points one by one; sixteen together are what trackVertices is quick with. */
void lightPoints(App* app, const LitPoints& points, u32 light, bool first)
{
    constexpr u32 kTogether = 16;
    const arena::Locals frame(app, kTogether * (kVertexSize + kLitCornerSize));
    const u32 inView = frame.address(), lit = inView + kTogether * kVertexSize;
    for (u32 done = 0;; done += kTogether)
    {
        safepoint(app);
        if (s32(done) >= s32(points.count))
            return;
        const u32 count = std::min(points.count - done, kTogether);
        vertices::transformPointList(app, s32(count), points.points + done * kVertexSize, points.matrix, points.point,
                                     inView);
        lightVertices(app, light, count, inView, lit, points.vertices + (done << 5));
        for (u32 n = 0; n < count; ++n)
        {
            const u32 record = lit + n * kLitCornerSize;
            if (half(app, record + 4) == 0)
                raiseColour(app, record, 0x14);
            if (first && half(app, record + 6) == 0)
                raiseColour(app, record, 0x18);
        }
    }
}

/* Whether a car's place `car` is further along the ground than the square root of `within` from `point`: the code's
 * squares of x and z, an x87 compare, a NaN near.  Floats say it where they are well off `within`, their sum of
 * squares within a millionth of the x87's; the code's own way for the rest. */
bool furtherThan(App* app, u32 car, u32 point, double within)
{
    const float acrossX = app->getMemory<float>(car) - app->getMemory<float>(point);
    const float acrossZ = app->getMemory<float>(car + 8) - app->getMemory<float>(point + 8);
    const float about = acrossZ * acrossZ + acrossX * acrossX;
    if (about > float(within) * 1.001f)
        return true;
    if (about < float(within) * 0.999f)
        return false;
    const Float dz = fp::sub(f32(app, car + 8), f32(app, point + 8));
    const Float dx = fp::sub(f32(app, car), f32(app, point));
    return fp::add(fp::mul(dz, dz), fp::mul(dx, dx)) > Float(within);
}

/* 0x41c310's: the headlights' light on an object's points in the camera's
 * view, the object of block `block`: for each car near enough (its place
 * within the square root of 0x536cb4 of the point; not a car that is hidden,
 * wrecked or without lights), each of its two lights (+0x734, where +0x200
 * has bit 0x20; +0x660) that faces the points and whose cone reaches the
 * block's box, the shading's distances its own and its points lit
 * (lightPoints).  A matrix or a point of 0 is the game's own (kHeadlightsBox
 * and kHeadlightsPoint, copied into the frame).  None in the mirror's
 * pass, nor outside a split-screen race -- the port's change
 * (the port's mirror detail change): the mirror's asked through
 * nfs3hp::mirrorAsMain, as the main view would have it.  The cars gone through, or the
 * camera where no headlights shine, as the code leaves it in eax. */
u32 headlightsOnPoints(App* app, LitPoints points, u32 camera, u32 block)
{
    if (mirrorAsMain(at(app, camera + kCameraKind)) == kMirrorPass || gameSettings(app).night == 0)
        return camera;
    const arena::Locals frame(app, 0x30);
    const u32 ownMatrix = frame - 0x30, ownPoint = frame - 0xc;
    for (u32 word = 0; word < 9; ++word)
        put(app, ownMatrix + 4 * word, kHeadlightsBox[word]);
    for (u32 word = 0; word < 3; ++word)
        put(app, ownPoint + 4 * word, kHeadlightsPoint[word]);
    if (points.matrix == 0)
        points.matrix = ownMatrix;
    if (points.point == 0)
        points.point = ownPoint;
    u32 car = 0;
    for (;; ++car)
    {
        safepoint(app);
        if (s32(car) >= s32(at(app, kCarCount)))
            break;
        const u32 carAt = at(app, kCars + car * 4);
        if ((byte(app, carAt + kCarFlags) & kCarHidden) != 0 || byte(app, carAt + kCarWrecked) != 0
            || byte(app, carAt + kCarLightsOn) == 0)
            continue;
        if (furtherThan(app, carAt + kCarPlace, points.point, kObjectsLitWithin))
            continue;
        const u32 firstLight = carAt + kFirstLight;
        if ((byte(app, carAt + kCarFlags) & kCarFirstLightOn) != 0 && at(app, firstLight) != 0)
        {
            const bool behind = lightAway(app, firstLight, camera);
            if (!behind)
            {
                const bool unlit = boxUnlit(app, camera, block + kBlockBox, firstLight);
                if (!unlit)
                {
                    beaconDistances(app, firstLight);
                    lightPoints(app, points, firstLight, true);
                }
            }
        }
        const u32 secondLight = carAt + kSecondLight;
        if (at(app, secondLight) == 0)
            continue;
        const bool behind = lightAway(app, secondLight, camera);
        if (behind)
            continue;
        const bool outside = boxOutsideLight(app, camera, block + kBlockBox, secondLight);
        if (outside)
            continue;
        shadeDistances(app, secondLight, 1.0f);
        lightPoints(app, points, secondLight, false);
    }
    return car;
}

/* A block's polygon group drawn lit (0x41ae90): group `group` of block
 * `index` for the camera by the light, its corners the lit records at `lit`,
 * into the ordered list (of `tails` and `heads`); the polygons drawn. */
u32 drawLitGroup(App* app, u32 camera, u32 light, u32 index, u32 group, u32 lit,
                                  u32 tails, u32 heads, bool fromInside)
{
    const u32 drawn = vertices::trackPolygonsCore(app, camera, index, group, lit,
                                                                            tails + kOrderedList, heads + kOrderedList,
                                                                            fromInside);
    return drawn;
}

/* 0x41c670's: the headlights' light on block `index`'s road (`block` its
 * record) for the camera: room for `count` lit records taken from
 * Render_GetTm; for each car near the block's centre (within the square root
 * of 0x536cbc; not hidden, wrecked or without lights) and each of its lights
 * facing the camera whose cone reaches the block: the block's vertices lit
 * for it (setShadeDistances, trackVertices; their screen's records at
 * `screen`) -- the second light dimmer for each car's lit before -- and its
 * polygon groups `model`, +1, 7, 8, 9 (and 6 for model 4): the first light's
 * raising the corners' colours (lightPolygons), the second's drawn
 * (drawLitGroup) into the ordered list of `tails` and `heads`.  None by day,
 * nor in the mirror's pass -- the port's change: asked through
 * nfs3hp::mirrorAsMain, as the main view would have it.  The polygons drawn. */
u32 headlightsOnRoad(App* app, u32 camera, u32 count, u32 index, u32 screen,
                                      u32 tails, u32 heads, u32 block, u32 model, bool fromInside)
{
    u32 drawn = 0;
    if (mirrorAsMain(at(app, camera + kCameraKind)) == kMirrorPass || gameSettings(app).night == 0)
        return drawn;
    u32 lit;
    arenaRoom(app, &lit, count * kLitCornerSize);
    if (lit == 0)
        return drawn;
    const u32 centre = kBlocks + blockOffset(index) + kBlockCentre;
    u32 lightsLit = 0;
    for (u32 car = 0;; ++car)
    {
        safepoint(app);
        if (s32(car) >= s32(at(app, kCarCount)))
            break;
        const u32 carAt = at(app, kCars + car * 4);
        const u8 flags = byte(app, carAt + kCarFlags);
        if ((flags & kCarHidden) != 0 || byte(app, carAt + kCarWrecked) != 0 || byte(app, carAt + kCarLightsOn) == 0)
            continue;
        if (furtherThan(app, carAt + kCarPlace, centre, kBlocksLitWithin))
            continue;
        const u32 firstLight = carAt + kFirstLight;
        if ((byte(app, carAt + kCarFlags) & kCarFirstLightOn) != 0 && at(app, firstLight) != 0)
        {
            const bool behind = lightAway(app, firstLight, camera);
            bool unlit = true;
            if (!behind)
                unlit = boxUnlit(app, camera, block + kBlockBox, firstLight);
            if (!unlit)
            {
                beaconDistances(app, firstLight);
                lightVertices(app, firstLight, count, at(app, block + kBlockVertices), lit, screen);
                for (const u32 group : {model, model + 1, 7u, 8u, 9u})
                    lightPolygons(app, index, group, lit);
            }
        }
        const u32 secondLight = carAt + kSecondLight;
        if (at(app, secondLight) == 0)
            continue;
        const bool behind = lightAway(app, secondLight, camera);
        if (behind)
            continue;
        const bool outside = boxOutsideLight(app, camera, block + kBlockBox, secondLight);
        if (outside)
            continue;
        const Float share = fp::div(Float(s32(lightsLit)), Float(s32(at(app, kCarCount))));
        const Float scaled = fp::mul(share, Float(kDimmedPerCar));
        shadeDistances(app, secondLight, float(fp::sub(Float(1.0), scaled)));
        lightVertices(app, secondLight, count, at(app, block + kBlockVertices), lit, screen);
        for (const u32 group : {model, model + 1, 7u, 8u, 9u})
        {
            const u32 groupDrawn = drawLitGroup(app, camera, secondLight, index, group, lit, tails, heads,
                                                fromInside);
            drawn += groupDrawn;
        }
        if (model == 4)
        {
            const u32 groupDrawn = drawLitGroup(app, camera, secondLight, index, 6, lit, tails, heads, fromInside);
            drawn += groupDrawn;
        }
        ++lightsLit;
    }
    return drawn;
}

// A block's lights: their count (+0x5b8) and records (+0x5bc), 0x10 bytes each -- three words and a half-word.
constexpr u32 kBlockLightCount = 0x5b8, kBlockLights = 0x5bc, kBlockLightSize = 0x10;

/* 0x41c9f0's: block `index`'s lights glowing for the camera.  What the code
 * leaves in eax: the last glow's (the block's offset where there is no
 * light). */
u32 glowBlockLights(App* app, u32 camera, u32 index)
{
    const u32 block = kBlocks + blockOffset(index);
    u32 left = blockOffset(index);
    u32 light = at(app, block + kBlockLights);
    for (u32 remaining = at(app, block + kBlockLightCount);; light += kBlockLightSize)
    {
        safepoint(app);
        if (remaining-- == 0)
            break;
        const u32 glowed = render::glowDrawn(
            app, camera, at(app, light), at(app, light + 4), at(app, light + 8), half(app, light + 0xc));
        left = glowed;
    }
    return left;
}

// An object's kind (+0: 4 animated, 3 a car's, else fixed), its number among its block's animated ones
// (+4), the angle its turn takes (+8), its place (+0xc) and its car's (+0x1c).
constexpr u32 kObjectKind = 0, kObjectNumber = 4, kObjectAngle = 8, kObjectPlace = 0xc, kObjectCarAt = 0x1c;
constexpr u32 kAnimatedKind = 4, kCarKind = 3;
// A screen's record, of a vertex or a polygon: 0x20 bytes.
constexpr u32 kRecordSize = 0x20;
constexpr float kBlockListsEnd = -1.0f;  // [0x536cc8]; the world's end handed with a block's lists (-1)
constexpr u32 kPoseTime = 0x7d3684;       // what an animated car's pose is taken at

/* A byte sign-extended, as movsx does. */
u32 signedByte(u8 value)
{
    return u32(s32(std::int8_t(value)));
}

/* The code's cdq; idiv: `n` divided by `by`, toward 0 (-1's overflow as x86
 * leaves it). */
u32 quotient(u32 n, u32 by)
{
    return by == 0xffffffff ? 0u - n : u32(i32(n) / i32(by));
}

/* 0x41ca40's: the objects of the list at `list` (block `index`'s, or the
 * track's) drawn for the camera into the list whose last record's slot is at
 * `tail` (its first's at `head` while it is empty) -- an animated one (kind
 * 4) at its state's place and turn (the states at 0x5dd230: 0xff still, 0xfe
 * turning, else a path's step: one past the path's end stops it, turning
 * from now on, and the same object is gone through again), a car's (kind 3,
 * where `cars`) posed as the car is and drawn only where its block is in view
 * (but for a list with the world's end of a block's, -1), any other where it
 * stands: its vertices into view and lit (headlightsOnPoints), its polygons
 * as records (objectRecords) appended to the list.  The polygons drawn.
 * port: in a frame between two ticks (port::frames) a path's object stands as far behind the newest as the cars do. */
u32 drawObjects(App* app, u32 camera, u32 tail, u32 head, u32 index,
                                 u32 worldEnd, u32 list, u32 cars)
{
    // The turn (nine floats) and the place (three) lie in the game's memory: vertices' and aiplan's arena
    // versions are handed them.
    const arena::Locals frame(app, 0x24 + 0xc);
    const u32 turn = frame.address(), place = turn + 0x24;
    u32 lastAt = 0, records = 0, vertices = 0, steps = 0, length = 0;
    const u32 block = kBlocks + blockOffset(index);
    lastAt = at(app, tail);
    u32 drawn = 0;
    u32 object = at(app, list + kListObjects);
    const auto field = [&](u32 offset) { return at(app, object + offset); };
    // Render_GetTm's room or next (`where`): `bytes` to the host word.
    const auto room = [&](u32* where, u32 bytes) { return arenaRoom(app, where, bytes); };
    const auto roomNext = [&](u32* where) { return arenaNext(app, where); };
    // The object's vertices into view, turned by the matrix `matrix` and moved to the point `point`.
    const auto turnedIntoView = [&](u32 matrix, u32 point) {
        return viewTurnedVertices(app, camera, matrix, point, field(kObjectVertexCount), field(kObjectVertices),
                                  field(kObjectColours), vertices);
    };
    // The headlights on the object's vertices, by the matrix `matrix` and the point `point`.
    const auto lit = [&](u32 matrix, u32 point) {
        const LitPoints points = {field(kObjectVertexCount), matrix, point, field(kObjectVertices), vertices};
        headlightsOnPoints(app, points, camera, block);
    };
    for (u32 remaining = at(app, list + kListCount);;)
    {
        safepoint(app);
        if (remaining-- == 0)
            break;
        const u32 kind = field(kObjectKind);
        if (kind == kAnimatedKind)
        {
            room(&vertices, field(kObjectVertexCount) << 5);
            const u32 animated = at(app, block + kBlockAnimated) + field(kObjectNumber) * kAnimatedSize;
            const u32 state = kObjectStates + half(app, animated + kAnimatedState) * kObjectStateSize;
            const u32 objectPlace = object + kObjectPlace;
            const u8 now = byte(app, state);
            if (now == kStateStill)
            {
                viewVertices(app, camera, objectPlace, field(kObjectVertexCount), field(kObjectVertices),
                                  field(kObjectColours), vertices);
                lit(0, objectPlace);
            }
            else if (now == kStateTurning)
            {
                putByte(app, state + 2, byte(app, object + kObjectAngle));
                turnOfPitchYaw(app, signedByte(byte(app, state + 2)) << 8, signedByte(byte(app, state + 1)) << 8,
                                    turn);
                turnedIntoView(turn, objectPlace);
                lit(turn, objectPlace);
            }
            else
            {
                const u32 stepped =
                    aiplan::stepAnimation(app, signedByte(now), place, turn, port::frames::ticksBehind());
                if (stepped != 1)
                {
                    aiplan::endAnimation(app, signedByte(byte(app, state)));
                    putByte(app, state, kStateTurning);
                    ++remaining;  // port: not counted twice, or the list's last object was missing from this frame
                    continue;     // the same object again: the code does not move on
                }
                putByte(app, state + 2, byte(app, object + kObjectAngle));
                vertices::offsetVectorList<true>(app, 1, place, objectPlace, place);
                aiplan::host::animationSpans(app, signedByte(byte(app, state)), &steps, &length);
                const u32 height = signedByte(byte(app, state + 2)) << 8;
                const u32 along = quotient(steps << 16, length);
                turnOfAngles(app, along, signedByte(byte(app, state + 1)) << 8, height, turn);
                turnedIntoView(turn, place);
                lit(turn, place);
            }
        }
        else if (kind == kCarKind)
        {
            if (cars == 0)
            {
                object += kObjectSize;
                continue;
            }
            aiplan::poseAt(app, field(kObjectCarAt), 1, i32(at(app, kPoseTime)), place,
                                                         turn, port::frames::ticksBehind());
            room(&vertices, field(kObjectVertexCount) << 5);
            turnedIntoView(turn, place);
            lit(turn, place);
            // An x87 compare: ZF for equal or unordered -- the car's block looked up only for a list drawn to
            // an end other than a block's.
            const Float end = floatOf(worldEnd), blocksEnd = Float(kBlockListsEnd);
            if (end < blocksEnd || end > blocksEnd)
            {
                const u32 nearest = vertices::nearestBlockTo(app, place);
                const bool inView = blockDrawn(app, camera, u32(s32(nearest) >> 3));
                if (!inView)
                {
                    object += kObjectSize;
                    continue;
                }
            }
        }
        else
        {
            room(&vertices, field(kObjectVertexCount) << 5);
            vertices::colouredVerticesOf(app, camera, field(kObjectVertexCount),
                                                                  field(kObjectVertices), field(kObjectColours),
                                                                  vertices);
            lit(0, 0);
        }
        // Its polygons as records, appended to the list.
        const u32 roomFor = roomNext(&records);
        if (roomFor == 0)
        {
            object += kObjectSize;
            continue;
        }
        const u32 made = vertices::objectRecordsCore(app, s32(field(kObjectPolygonCount)),
                                                                             field(kObjectPolygons), records,
                                                                             vertices);
        if (made != 0)
        {
            room(&records, made << 5);
            const u32 last = lastAt;
            put(app, last == 0 ? head : last, records);
            roomNext(&lastAt);
            lastAt -= kRecordSize;
        }
        drawn += field(kObjectPolygonCount);
        object += kObjectSize;
    }
    put(app, tail, lastAt);
    return drawn;
}

// A block's models' vertex counts (+0x5c, a word each), its lists of objects (+0x564, 8 bytes each); a
// model's record (12 bytes): the block's word of it, the model, the most polygons before a flush.
constexpr u32 kBlockModelVertices = 0x5c, kBlockObjectLists = 0x564, kModelSize = 12, kModelOf = 4,
                kModelMostPolygons = 8;
constexpr u32 kNoBlock = 0xffffffff, kNoModel = 0xffffffff;
constexpr u32 kMinusOne = 0xbf800000;  // -1 as a float: the world's end a block's lists are drawn to
constexpr float kBlockUnder = 100.0f;   // the port's: no block under the view has its centre further off, in metres

/* The port's: whether all the road of block `index` (its record at `block`) is off the screen on one side for the
 * camera, so that none of its polygons would be drawn (trackRecords leaves out one whose corners are): its box's
 * eight corners go the way its vertices would (`room` kBoxRoom bytes for them) and share a clip code.  The box is a
 * tenth of a metre wider than the vertices, for each of those is rounded its own way.  The game's own look at the
 * block (boxOutside) goes by four corners, and lets by many a block with no road in view.
 * `fromInside`, for a view from inside the car: nearer than the near plane is off the screen only behind the view. */
constexpr u32 kBoxCorners = 8, kBoxRoom = kBoxCorners * (12 + 0x20);
bool blockOffScreen(App* app, u32 camera, u32 index, u32 block, u32 room, bool fromInside)
{
    if (index >= s_blockBoxes.size())
        s_blockBoxes.resize(index + 1);
    BlockBox& box = s_blockBoxes[index];
    if (!box.found)
    {
        box.found = true;
        for (u32 k = 0; k < 3; ++k)
        {
            box.low[k] = std::numeric_limits<float>::max();
            box.high[k] = std::numeric_limits<float>::lowest();
        }
        const u32 count = at(app, block + kBlockVertexCount), vertices = at(app, block + kBlockVertices);
        for (u32 vertex = 0; vertex < count; ++vertex)
            for (u32 k = 0; k < 3; ++k)
            {
                const float value = app->getMemory<float>(vertices + vertex * 12 + k * 4);
                box.low[k] = std::min(box.low[k], value - 0.1f);
                box.high[k] = std::max(box.high[k], value + 0.1f);
            }
    }
    const u32 corners = room + kBoxCorners * 0x20;
    for (u32 corner = 0; corner < kBoxCorners; ++corner)
        for (u32 k = 0; k < 3; ++k)
            app->getMemory<float>(corners + corner * 12 + k * 4) = (corner >> k & 1) != 0 ? box.high[k] : box.low[k];
    vertices::objectVerticesOf(app, kBoxCorners, corners, camera + kCameraMatrix, camera + kCameraBox, room);
    u32 shared = 0xff;
    for (u32 corner = 0; corner < kBoxCorners; ++corner)
        shared &= byte(app, room + corner * 0x20 + kVertexOutcode);
    if (fromInside && (shared & 0x10))
        for (u32 corner = 0; corner < kBoxCorners; ++corner)
            if (app->getMemory<float>(room + corner * 0x20 + 8) > 0.0f)
                return false;
    return shared != 0;
}

/* The square of how far the camera is from the block at `block`, over the ground, stored as a float: by floats where
 * those are the x87's. */
float squaredAway(App* app, u32 camera, u32 block)
{
    if (!nfs::ExtendedMode::s_on) [[likely]]
    {
        const float* const from = vertices::vec::floats(app, camera + kCameraPlace);
        const float* const centre = vertices::vec::floats(app, block + kBlockCentre);
        const float z = from[2] - centre[2], x = from[0] - centre[0];
        return render::times(z, z) + render::times(x, x);
    }
    const Float dz = fp::sub(f32(app, camera + kCameraPlace + 8), f32(app, block + kBlockCentre + 8));
    const Float dx = fp::sub(f32(app, camera + kCameraPlace), f32(app, block + kBlockCentre));
    return float(fp::add(fp::mul(dz, dz), fp::mul(dx, dx)));
}

/* 0x41cdc0's: the track drawn for the camera, its polygons into the buckets
 * at `buckets`: each block of the list at `list` (the view's, up to the last
 * block: a word of the block, -1 none, and a word of its model, -1 by its
 * distance) within the view's reach (an x87 compare, a NaN out of it) and in
 * view -- its model (the mirror's always the coarsest, the port's change
 * through nfs3hp::mirrorAsMain; the game asked for the next block's too and
 * did not take it), its vertices into view (colouredVerticesOf), its polygon groups
 * (trackRecords, models as the model's record at 0x552e20 says, a tenth
 * outside split screen and network races), the headlights on it
 * (headlightsOnRoad), its lights (glowBlockLights) and its object lists
 * (drawObjects) into the six lists -- the buckets flushed (drawBuckets)
 * whenever the polygons pass the model's most.  Then the track's own objects,
 * where it has lights ([0x5dd840]); the six lists into the buckets; the
 * collisions' two layers handed 0 (0x431c20, the frame's two words the code
 * never sets past their 0).  eax as the last of those calls leaves it. */
void drawTrackBlocks(App* app, u32 camera, u32 list, u32 buckets)
{
    // The six lists' first and last records (words) lie in the game's memory: vertices' trackRecordsCore has
    // no host version.
    const arena::Locals frame(app, 0x18 + 0x18 + kBoxRoom);
    const u32 heads = frame.address(), tails = heads + 0x18, boxRoom = tails + 0x18;
    // The port's: from the cabin or the bumper, the cameras that come so low, the ground nearer than the near plane is
    // drawn too (vertices::nearPieceDrawn).
    const u32 mode = carstate::modeOfCamera(app, at(app, camera + kCameraPlayer));
    const bool fromInside = at(app, camera + kCameraKind) != kMirrorPass && (mode == 1 || mode == 2);
    // A block's group of polygons into the lists `k` bytes in.
    const auto groupInto = [&](u32 index, u32 group, u32 screen, u32 k) {
        const u32 made = vertices::trackRecordsCore(app, screen, index, group, tails + k,
                                                                              heads + k, fromInside);
        return made;
    };
    // A list of objects into the lists `k` bytes in; the polygons drawn.
    const auto objectsInto = [&](u32 index, u32 worldEnd, u32 objects, u32 cars, u32 k) {
        return drawObjects(app, camera, tails + k, heads + k, index, worldEnd, objects, cars);
    };
    for (u32 k = 0; k < kTrackLists * 4; k += 4)
    {
        safepoint(app);
        put(app, heads + k, 0);
        put(app, tails + k, 0);
    }
    u32 drawn = 0;
    for (u32 entry = 0;; ++entry)
    {
        safepoint(app);
        if (s32(entry) > s32(at(app, kLastBlock)))
            break;
        const u32 slotAt = list + entry * 4;
        const u32 index = u32(s32(std::int16_t(half(app, slotAt))));
        if (index == kNoBlock)
            continue;
        // Within the view's reach (the square stored as a float).
        const u32 block = kBlocks + blockOffset(index);
        const float distance = squaredAway(app, camera, block);
        if (!within(distance, app->getMemory<float>(at(app, kView) + kViewReach)))
            continue;
        // In view.
        const u32 outside = vertices::boxOutsideCore(
            app, camera, block + kBlockBox, camera + kCameraMatrix, camera + kCameraBox);
        // The port's: one that ends right under the view, its last piece nearer than the near plane, is outside to the
        // game.
        const bool under = outside != 0 && fromInside && distance < kBlockUnder * kBlockUnder
                           && !blockOffScreen(app, camera, index, block, boxRoom, true);
        if (outside != 0 && !under)
            continue;
        // Its model: by its own distance where the list has none.
        u32 level = u32(s32(at(app, slotAt)) >> 16);
        if (level == kNoModel)
            level = modelAt(app, camera, distance);
        if (mirrorAsMain(at(app, camera + kCameraKind)) == kMirrorPass)
            level = 0;
        const u32 record = kModels + level * kModelSize, model = at(app, record + kModelOf);
        const u32 count = at(app, block + kBlockModelVertices + at(app, record) * 4);
        // The port's: a road all off the screen gives no polygon (the headlights, where they are, have their own way).
        const bool unlit = gameSettings(app).night == 0 || mirrorAsMain(at(app, camera + kCameraKind)) == kMirrorPass;
        if (!(unlit && !under && blockOffScreen(app, camera, index, block, boxRoom, fromInside)))
        {
            // Its vertices into view.
            u32 screen = 0;
            arenaRoom(app, &screen, count << 5);
            if (screen == 0)
                continue;
            vertices::colouredVerticesOf(app, camera, count, at(app, block + kBlockVertices),
                                                                  at(app, block + kBlockColours), screen);
            // Its polygon groups: the model's, the next, 7, 8, 9, into the lists 0, 1, 1, 3, 2.
            const u32 groups[][2] = {{model, 0}, {model + 1, 4}, {7, 4}, {8, 0xc}, {9, 8}};
            for (const auto& group : groups)
            {
                const u32 added = groupInto(index, group[0], screen, group[1]);
                drawn += added;
            }
            if (gameSettings(app).night == 0 && gameSettings(app).weather == 0)
            {
                const u32 added = groupInto(index, 0xa, screen, 0);
                drawn += added;
            }
            if (model == 4)
            {
                const u32 added = groupInto(index, 6, screen, 0x10);
                drawn += added;
            }
            // The headlights on it, its lights.
            const u32 lit = headlightsOnRoad(app, camera, count, index, screen, tails, heads, block, model,
                                              fromInside);
            drawn += lit;
        }
        // The port's: none of the rest of such a block is in view.
        if (under)
            continue;
        if (at(app, block + kBlockLightCount) != 0)
            glowBlockLights(app, camera, index);
        // Its object lists: three into the lists 1, 3, 2; a fourth into 0 outside split screen and
        // network races.
        const u32 objectLists[][2] = {{0, 4}, {8, 0xc}, {0x10, 8}};
        for (const auto& objects : objectLists)
        {
            const u32 added =
                objectsInto(index, kMinusOne, block + kBlockObjectLists + objects[0], 1, objects[1]);
            drawn += added;
        }
        if (gameSettings(app).night == 0 && gameSettings(app).weather == 0)
        {
            const u32 added = objectsInto(index, kMinusOne, block + kBlockObjectLists + 0x18, 1, 0);
            drawn += added;
        }
        // The buckets flushed past the model's most.
        if (s32(drawn) > s32(at(app, record + kModelMostPolygons)) && at(app, kWorldsDrawn) != 0)
        {
            drawBuckets(app, camera, tails, heads, buckets);
            drawn = 0;
        }
    }
    // The track's own objects, where it has lights.
    if (at(app, kColLights) != 0)
    {
        const u32 cars = ambientPlays(app) ? 1 : 0;
        objectsInto(0, at(app, at(app, kView) + kViewWorldEnd), kTrackObjects, cars, 8);
    }
    // The six lists into the buckets: a list's first and last, or an empty list's.
    for (u32 k = 0; k < kTrackLists; ++k)
    {
        safepoint(app);
        const u32 bucket = buckets + k * 8, head = at(app, heads + k * 4);
        if (head == 0)
            emptyPairTo(app, bucket);
        else
        {
            put(app, bucket, head);
            const u32 tail = at(app, tails + k * 4);
            put(app, tail, 0);
            put(app, bucket + 4, at(app, tails + k * 4));
        }
    }
    collide::layerNothing(app, 0, 1);
    collide::layerNothing(app, 0, 2);
}

// A sound source: its sound (+0xc, a word) and its kind (+0xe: 1 played at a random half-second).
constexpr u32 kSourceSound = 0xc, kSourceKind = 0xe;
constexpr u16 kSourceRandom = 1;
constexpr u32 kLoudest = 0x7f, kPanMiddle = 0x40, kRandomSlot = 0x13, kEffectRate = 0x10000, kPitchBelow = 0x10;

/* An int shifted right `k` towards 0, as the code's sar after the sign's
 * bias does it. */
u32 shiftedTowardZero(u32 value, unsigned k)
{
    const u32 bias = i32(value) < 0 ? (1u << k) - 1 : 0;
    return u32(i32(value + bias) >> k);
}

/* 0x41d210's: the sound source `source` heard from the camera: its distance
 * and side from the camera's place (port's placeAcrossOf)
 * made a volume (0x10000 over the distance's square, at most 0x7f) and a
 * pan; a source of kind 1 played in the ambient slot 0x13 at a random
 * half-second of its own (the frame counter's eighths against [0x552e44],
 * drawn anew), else, the first heard (`heard` 0), in slot 0x12 -- at
 * [the view's +0] less 0x10.  1 where this one played the ambient slot, else
 * `heard` as it came. */
u32 hearSource(App* app, u32 camera, u32 source, u32 heard)
{
    u32 across[2] = {};  // the two across values: the first over the camera's side, the second the side
    const int32_t distance = port::placeAcrossOf(app, camera + kCameraPlace, source, across);
    const u32 far = u32(i32(distance) >> 0xc), squared = u32(i32(far * far) >> 0xa);
    u32 volume = kLoudest;
    if (squared != 0)
    {
        const i32 loudness = i32(0x10000) / i32(squared);
        volume = loudness >= i32(kLoudest) ? kLoudest : u32(loudness);
    }
    const u32 pan = port::panFromSideOf(
        app, i32(shiftedTowardZero(across[0], 0xa) + kPanMiddle), i32(across[1]));
    const u16 kind = half(app, source + kSourceKind);
    u32 slot = kAmbientSlot;
    if (kind == kSourceRandom)
    {
        const u32 eighth = (at(app, kFrameCounter) & 0x3f) >> 3, last = at(app, kAmbientLast);
        if (eighth != last)
            return heard;
        slot = kRandomSlot;
    }
    else if (heard != 0)
        return heard;
    const u32 pitch = at(app, at(app, kView) + kViewStart) - kPitchBelow;
    port::slotEffectPlayed(app, i32(slot), i32(half(app, source + kSourceSound)),
                                                   kEffectRate, kPanMiddle, volume, pan, pitch);
    if (slot == kAmbientSlot)
        return 1;
    const u32 drawn = port::nextRandom(app);
    put(app, kAmbientLast, drawn & 7);
    return heard;
}

/* The heard of the sources at `sources` (hearSource), for ambientAround. */
u32 heardSources(App* app, u32 camera, u32 sources, u32 heard)
{
    return hearSource(app, camera, sources, heard);
}

/* 0x41d310's: view `index` the one drawn ([0x5dd830]) -- in the mirror's pass
 * given the first view's block.  The view's offset, as the code leaves it in
 * eax. */
u32 chooseView(App* app, u32 index)
{
    const u32 offset = index * kViewSize, view = kViews + offset;
    if (at(app, kPassKind) == kMirrorPass)
        put(app, view + kViewBlock, at(app, kViews + kViewBlock));
    put(app, kView, view);
    return offset;
}

constexpr double kSpeedToAngle = 65536.0;  // [0x536ccc]; a speed to the angle's units
// A car: its block (+0xc), its speed's x and z (+0xa4, +0xac), its flags (+0x200; 2 the threshold 0).
constexpr u32 kCarBlock = 0xc, kCarSpeedX = 0xa4, kCarSpeedZ = 0xac;
constexpr u8 kCarAnyThreshold = 2;
constexpr u32 kSlowThreshold = 0xb, kFastSpeed = 0x19, kPathSlow = 2, kPathFast = 3, kPathMode = 2;

/* An x87 fabs as the code takes it here: a value at most 0 negated (0 to
 * -0), a NaN kept to the bit. */
u32 negatedUnlessOver(u32 bits)
{
    return Float(0.0) >= floatOf(bits) ? bitsOf(float(-floatOf(bits))) : bits;
}

/* 0x41d350's: object `index` of the car's block set moving: the car's speed
 * (|x| + |z| of its speed) against its threshold (0, or 0xb for a car
 * without flag 2).  An object that moves when hit and is still: fast enough,
 * set on a path (2, or 3 at 25 and up) -- its angle from the car's move and
 * the path started -- or turning where there is none; -1.  Too slow, 1; one
 * moving already, 0; one that falls, 2; any other 1. */
u32 setObjectMoving(App* app, u32 car, u32 index)
{
    const u32 objects = at(app, at(app, car + kCarBlock) + kBlockAnimated);
    const u32 threshold = (byte(app, car + kCarFlags) & kCarAnyThreshold) != 0 ? 0 : kSlowThreshold;
    const u32 absX = negatedUnlessOver(at(app, car + kCarSpeedX));
    const u32 absZ = negatedUnlessOver(at(app, car + kCarSpeedZ));
    const u32 speed = u32(fp::toInteger<s32>(fp::add(floatOf(absX), floatOf(absZ))));
    const u32 object = objects + index * kAnimatedSize;
    const u32 stateNumber = half(app, object + kAnimatedState), state = kObjectStates + stateNumber * 3;
    const u8 moves = byte(app, object + kAnimatedMoves);
    if (moves != kMovesWhenHit)
        return moves == kFalls ? 2u : 1u;
    if (byte(app, state) != kStateStill)
        return 0;
    if (s32(speed) < s32(threshold))
        return 1;
    const u32 path =
        aiplan::playAnimation(app, s32(speed) < s32(kFastSpeed) ? kPathSlow : kPathFast);
    const u32 movedNumber = half(app, object + kAnimatedState);
    putByte(app, movedNumber * 3 + kObjectStates, u8(path));
    if (std::int8_t(byte(app, state)) < 0)
    {
        putByte(app, state, kStateTurning);
        return 0xffffffff;
    }
    const u32 z = u32(s32(u32(fp::toInteger<s32>(fp::mul(f32(app, car + kCarSpeedZ), Float(kSpeedToAngle))))) >> 8);
    const u32 x = u32(s32(u32(fp::toInteger<s32>(fp::mul(f32(app, car + kCarSpeedX), Float(kSpeedToAngle))))) >> 8);
    const u32 angle = frontend::simviews::angle(app, x, z);
    const u8 turn = u8(s32(angle) >> 8);
    putByte(app, state + 1, turn);
    const u32 number = half(app, object + kAnimatedState);
    aiplan::setAnimation(app, u32(s32(at(app, number * 3 + kObjectStates - 3)) >> 0x18),
                                                  kPathMode, 0, u32(s32(std::int8_t(turn))));
    putByte(app, state + 2, 0);
    return 0xffffffff;
}

constexpr double kAnglesScale = 1.52587890625e-05;  // [0x536cd4]
constexpr double kPitchYawScale = 1.52587890625e-05;  // [0x536cdc]; a 16-bit turn's radians

/* The turn about y by `angle` into the nine floats at `matrix` (ea::rotateAboutY, 0x4dfde0,
 * stdcall: the float in the word the code pushes, handed by its address). */
void turnAboutY(App* app, float* matrix, float angle)
{
    ea::host::rotateAboutY(app, matrix, &angle);
}

/* 0x41d510's: the turn matrix at `into` of the angles `first`, `second`
 * and `third` (16-bit turns, scaled by 0x536cd4): a turn about y by
 * -first's * (1 - second's) - second's * third's, one about y by the second
 * itself (unscaled, as the code has it), the two multiplied and the result by
 * the second's into `into`; the turns and their product the code's locals. */
void turnOfAngles(App* app, u32 first, u32 second, u32 third, u32 into)
{
    float yawTurn[9], secondTurn[9], product[9];
    const Float k = Float(kAnglesScale);
    const Float secondScaled = fp::mul(Float(s32(second)), k);
    const Float firstScaled = fp::mul(Float(s32(first)), k);
    const Float yawShare = fp::mul(-secondScaled, fp::sub(Float(1.0), firstScaled));
    const Float pitchShare = fp::mul(firstScaled, -fp::mul(k, Float(s32(third))));
    const float angle = float(fp::add(pitchShare, yawShare));
    turnAboutY(app, yawTurn, angle);
    turnAboutY(app, secondTurn, float(Float(s32(second))));
    float* const to = vertices::vec::floats(app, into);
    vertices::vec::multiply(yawTurn, to, product);
    vertices::vec::multiply(product, secondTurn, to);
}

/* 0x41d5a0's: the turn matrix at `into` of a pitch and a yaw (16-bit turns,
 * scaled by 0x536cdc): a turn about x by a quarter into `into`, about y by
 * the pitch turned back and by the yaw, all multiplied into `into`; the turns
 * and their product the code's locals. */
void turnOfPitchYaw(App* app, u32 pitch, u32 yaw, u32 into)
{
    constexpr float kQuarter = 0.25f;  // the word the code pushes for the turn about x
    float pitchTurn[9], yawTurn[9], product[9];
    const Float k = Float(kPitchYawScale);
    const float pitchAngle = float(fp::mul(Float(s32(pitch)), k));
    const float yawAngle = float(fp::mul(k, Float(s32(yaw))));
    float* const to = vertices::vec::floats(app, into);
    ea::host::rotateAboutX(app, to, &kQuarter);
    turnAboutY(app, pitchTurn, float(-Float(pitchAngle)));
    turnAboutY(app, yawTurn, yawAngle);
    vertices::vec::multiply(pitchTurn, to, product);
    vertices::vec::multiply(product, yawTurn, to);
}

/* 0x41d610's: View Distance set (0 Full .. 3 Close). */
void chooseViewDistance(App* app, u32 distance)
{
    gameSettings(app).viewDistance = distance;
}

constexpr u32 kViewDistanceCount = 4;

/* 0x41d870's: View Distance the next of its four (the pause menu's item) --
 * the next stored, then it wrapped round -- and the views' distances worked
 * out again, handed the division's quotient in eax as the code leaves it
 * (eax comes back as it went on some of its paths).  That eax. */
u32 viewDistanceOnward(App* app)
{
    const u32 next = gameSettings(app).viewDistance + 1;
    gameSettings(app).viewDistance = next;
    gameSettings(app).viewDistance = u32(i32(next) % i32(kViewDistanceCount));
    return render::viewDistancesSet(app);
}

// The models by distance (kModels): 3 records of 12 bytes, +8 the most polygons drawn of one (-1 no limit).
constexpr u32 kNoLimit = 0xffffffff;
// The drivers of types 7 and 8 (kDriverBits).
constexpr u16 kDriversUnlimited = 0x180;
// A block's +0x18, cleared where the models have no limit (not read in this file).
constexpr u32 kBlockField18 = 0x18;

/* 0x41d900's: on the drivers of types 7 and 8 the models' most polygons -1
 * (the buckets flushed after every block) and each block's +0x18 cleared. */
void unlimitedModels(App* app)
{
    if ((half(app, kDriverBits) & kDriversUnlimited) == 0)
        return;
    put(app, kModels + kModelSize + kModelMostPolygons, kNoLimit);
    put(app, kModels + 2 * kModelSize + kModelMostPolygons, kNoLimit);
    put(app, kModels + kModelMostPolygons, kNoLimit);
    for (u32 index = 0;; ++index)
    {
        safepoint(app);
        if (s32(index) >= s32(at(app, kLastBlock)))
            break;
        put(app, kBlocks + blockOffset(index) + kBlockField18, 0);
    }
}

/* 0x41da40's: the heap's block at [slot] freed, if there is one, and [slot]
 * 0.  eax as the code leaves it: the free's, or the slot where there was
 * none. */
u32 freeAtSlot(App* app, u32 slot)
{
    const u32 block = at(app, slot);
    if (block == 0)
        return slot;
    const u32 left = freeBlock(app, block);
    put(app, slot, 0);
    return left;
}

// Set by render (0x1234) as the track is drawn, 0 once it is let go of.
constexpr u32 kTrackMark = 0x5dd834;

/* 0x41da60's: the track let go of at the race's end: the arena, the
 * textures' file, the track's nodes, the views, the .col file, the paths and
 * the kinds' records.  eax as the code leaves it (the kinds' freeAtSlot's). */
u32 letGoOfTrack(App* app)
{
    put(app, kTrackMark, 0);
    freeTheArena(app);
    if (at(app, kTexturesFile) != 0)
        freeAtSlot(app, kTexturesFile);
    trackdata::closeTrack(app);
    startViewsOver(app);
    freeCollisionFile(app);
    aiplan::freePaths(app);
    return freeAtSlot(app, kTrackKinds);
}

// A pool's record: +0 the record taken (-1 none), +0xc, +0x10 its records, +0x18; 36 bytes a record.
constexpr u32 kPoolTaken = 0, kPoolC = 0xc, kPoolRecords = 0x10, kPool18 = 0x18, kPoolRecordSize = 36;
constexpr u32 kObjectPoolRecords = 0x800;

/* 0x41daa0's: the pool at `pool` of `count` records (allocated, unnamed):
 * none taken, +0x18 and +0xc 0.  Its records' address, as the code leaves it
 * in eax. */
u32 startPool(App* app, u32 pool, u32 count)
{
    put(app, pool + kPoolTaken, 0xffffffff);
    put(app, pool + kPool18, 0);
    const u32 records = allocate(app, kNoName2, count * kPoolRecordSize);
    put(app, pool + kPoolC, 0);
    put(app, pool + kPoolRecords, records);
    return records;
}

/* 0x41dae0's: startPool of the objects' pool, kObjectPoolRecords records.  Its records' address,
 * as the code leaves it in eax. */
u32 startObjectPool(App* app)
{
    return startPool(app, kObjectPool, kObjectPoolRecords);
}

constexpr float kTexturesShare = 15.0f;  // [0x536d1c]; the loading bar's share of the textures, 15
constexpr u32 kTextureRecordSize = 0x2c;
constexpr float kTexturesFrom = 43.0f, kTexturesStep = 15.0f;  // the loading bar's per cent, and a step

/* Entry `index` of the .qfs at `file`, 0 past its end. */
u32 packEntry(App* app, u32 file, u32 index)
{
    const u32 entry = frontend::simviews::packEntry(app, file, index);
    return entry;
}

/* The textures' count of the .qfs at `file`. */
u32 qfsTextures(App* app, u32 file)
{
    const u32 count = frontend::simviews::packCount(app, file);
    return count;
}

/* What loadTextures leaves in eax, ebx and ecx, which its code does not
 * save. */
struct TexturesLeft
{
    bool stopped;  // the loading stopped (else each texture gone through)
    u32 count;   // the textures' count, as last asked
    u32 stop;    // [0x55e88c] as last read, 15's bits before
    bool sized;    // a texture taken the ordinary way (ebx handed its side)
};

/* 0x41db10's: the textures of the .qfs at `file` taken by the driver, each
 * into its record from `records` (0x2c bytes apart) -- a grey driver's one
 * way, else the other (at 128; the port's 512) -- the loading bar moved on
 * from 43 per cent by its share of 15 a texture, until the loading stops. */
TexturesLeft takeQfsTextures(App* app, u32 file, u32 records)
{
    const u32 count = qfsTextures(app, file);
    float step = kTexturesStep, progress = kTexturesFrom;
    if (count != 0)
        step = float(fp::div(Float(kTexturesShare), Float(s32(count))));
    TexturesLeft left = {false, 0, bitsOf(kTexturesStep), false};
    for (u32 record = records, index = 0;; ++index)
    {
        safepoint(app);
        const u32 textures = qfsTextures(app, file);
        left.count = textures;
        if (s32(left.count) <= s32(index))
            return left;
        topUp(app);
        const u32 texture = packEntry(app, file, index);
        if (texture == 0)
            continue;
        if ((byte(app, kDriverBits) & kDriverGrey) != 0)
        {
            render::paletteTextured(app, texture, record);
        }
        else
        {
            constexpr u32 kTakeKind = 3;
            // port: each texture at its own size up to 512, not 128 (port_thrash.h)
            left.sized = true;
            frontend::rendereffects::loadShapeTexture(app, 0, texture,
                                                                      port::driver::kMaxTextureSide, record, kTakeKind);
        }
        progress = float(fp::add(Float(progress), Float(step)));
        // The per cent in the word the code pushes, the bar handed its address.
        u32 perCent = bitsOf(progress);
        graphics::loadingProgress(app, &perCent);
        left.stop = at(app, kLoadStopped);
        record += kTextureRecordSize;
        if (left.stop != 0)
        {
            left.stopped = true;
            return left;
        }
    }
}

/* 0x41dc60's: the opened textures taken by the driver (takeQfsTextures, into
 * the track's kinds' records; their count to 0x5dd854, 0x5dd85c and
 * 0x5dd860) and the file let go of; the records handed on.  eax as that
 * leaves it. */
u32 takeTrackTextures(App* app)
{
    if (at(app, kTexturesFile) != 0)
    {
        const u32 count = qfsTextures(app, at(app, kTexturesFile));
        const u32 records = at(app, kTrackKinds);
        put(app, kTexturesCount, count);
        takeQfsTextures(app, at(app, kTexturesFile), records);
        const u32 taken = at(app, kTexturesCount);
        put(app, kTexturesLeft, taken);
        put(app, kTexturesAll, taken);
        freeAtSlot(app, kTexturesFile);
        put(app, kTexturesFile, 0);
    }
    const u32 left = frontend::raceloading::horizonSetPieces(app, at(app, kTrackKinds));
    return left;
}

constexpr u32 kColLeast = 0x16800;       // the least of the game's memory the .col is given
// A chunk: +4 its kind (a word: 2 the vertices, 7 the lights, 8 the objects, 0xf the track's nodes),
// its records from +8; a vertex of it 8 bytes, +6 and +7 given 1 and 0x1f where 0.
constexpr u16 kChunkVertices = 2, kChunkLights = 7, kChunkObjects = 8, kChunkNodes = 0xf;
constexpr u32 kChunkKind = 4, kChunkRecords = 8, kChunkCount = 6, kColVertexSize = 8;

/* 0x41dcc0's: the track's .col file named `name` loaded, if it is there --
 * at least 0x16800 bytes of the game's memory for it (0x552e18) -- and its
 * chunks gone through: the vertices (their bytes +6 and +7 given 1 and 0x1f
 * where 0), the lights (0x5dd840), the objects (0x5dd844), each chunk of the
 * track's nodes opened; the file closed.  What the code leaves in eax: the
 * closing's, 0 where there is no file. */
u32 loadCollisionFile(App* app, u32 name)
{
    put(app, kColObjects, 0);
    put(app, kColLights, 0);
    const bool exists = ea::fileThere(app, name);
    if (!exists)
        return 0;
    const u32 file = collide::openColl(app, name);
    u32 size = collide::collSize(app);
    if (s32(size) > s32(kColLeast))
    {
        size = collide::collSize(app);
    }
    else
        size = kColLeast;
    const u32 memory = allocate(app, kNoName2, size);
    put(app, kColFile, memory);
    collide::readColl(app, file, memory);
    {
        const u32 chunks = collide::collCount(app);
        for (u32 index = 0; s32(index) < s32(chunks); ++index)
        {
            safepoint(app);
            const u32 chunk = collide::collChunkAt(app, at(app, kColFile), index);
            topUp(app);
            const u16 kind = half(app, chunk + kChunkKind);
            if (kind < kChunkLights)
            {
                if (kind != kChunkVertices)
                    continue;
                put(app, kColVertices, chunk + kChunkRecords);
                for (u32 vertex = 0;; ++vertex)
                {
                    safepoint(app);
                    if (s32(vertex) >= s32(u32(half(app, chunk + kChunkCount))))
                        break;
                    if (byte(app, at(app, kColVertices) + vertex * kColVertexSize + 7) == 0)
                        putByte(app, at(app, kColVertices) + vertex * kColVertexSize + 7, 0x1f);
                    if (byte(app, at(app, kColVertices) + vertex * kColVertexSize + 6) == 0)
                        putByte(app, at(app, kColVertices) + vertex * kColVertexSize + 6, 1);
                }
            }
            else if (kind == kChunkLights)
                put(app, kColLights, chunk);
            else if (kind <= kChunkObjects)
                put(app, kColObjects, chunk);
            else if (kind == kChunkNodes)
                trackdata::openTrack(app, chunk);
        }
    }
    // The closing's eax is what loadCollisions leaves.
    return collide::closeColl(app, file);
}

/* 0x41de10's: the .col file's memory freed, if there is some, and [0x552e18]
 * 0 (freeAtSlot has done it already). */
void freeCollisionFile(App* app)
{
    if (at(app, kColFile) == 0)
        return;
    freeAtSlot(app, kColFile);
    put(app, kColFile, 0);
}

// The objects' animation states (kObjectStates): 0x200 of 3 bytes, still as 0xff, 0, 0.
constexpr u32 kObjectStateCount = 0x200;

/* 0x41de40's: the objects' states all still, the sound's stream topped up
 * before each. */
void stillObjects(App* app)
{
    for (u32 index = 0; index < kObjectStateCount; ++index)
    {
        safepoint(app);
        topUp(app);
        const u32 state = kObjectStates + index * kObjectStateSize;
        putByte(app, state, kStateStill);
        putByte(app, state + 1, 0);
        putByte(app, state + 2, 0);
    }
}

/* 0x41de80's: the views as a race starts: the objects still, the first view
 * the one drawn and the cameras cleared (eax 0, as chooseView leaves it). */
u32 startTrackViews(App* app)
{
    stillObjects(app);
    chooseView(app, 0);
    load::clearCameras(app);
    return 255 * 3;  // the last of the cameras' 256 views times 3, as clearTrackCameras leaves it
}

// The views (kViews): +0 -1 as they start over (kNoBlock); the serial they start at.
constexpr u32 kViewCount = 4, kSerialStart = 0x1234;

/* 0x41deb0's: the views' serial started over and the four views on no block,
 * the sound's stream topped up before each. */
void startViewsOver(App* app)
{
    put(app, kViewSerial, kSerialStart);
    put(app, kViewSerialHigh, 0);
    for (u32 view = 0; view < kViewCount; ++view)
    {
        safepoint(app);
        topUp(app);
        put(app, kViews + view * kViewSize + kViewStart, kNoBlock);
    }
}

/* 0x41e070's: whether block `index` is drawn for the camera: in view (its
 * box) and within the view's reach of its centre, across the ground (x and
 * z) -- an x87 compare, a NaN counting as out of reach. */
bool blockDrawn(App* app, u32 camera, u32 index)
{
    const u32 block = kBlocks + blockOffset(index);
    const u32 outside = vertices::boxOutsideCore(
        app, camera, block + kBlockBox, camera + kCameraMatrix, camera + kCameraBox);
    if (outside != 0)
        return false;
    const u32 centre = block + kBlockCentre;
    const Float dz = fp::sub(f32(app, camera + kCameraPlace + 8), f32(app, centre + 8));
    const Float dx = fp::sub(f32(app, camera + kCameraPlace), f32(app, centre));
    const Float reach = f32(app, at(app, kView) + kViewReach);
    const Float squared = fp::add(fp::mul(dz, dz), fp::mul(dx, dx));
    return fp::mul(reach, reach) >= squared;
}

}  // namespace track
}  // namespace nfs3hp
