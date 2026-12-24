#include "native_frontend_gamesession.h"
#include "native_load_saves.h"
#include "native_load_track.h"
#include "native_aiplan.h"
#include "native_track.h"
#include "native_carstate.h"
#include "crt.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_controls_input.h"
#include "native_ea_memory.h"
#include "native_ea_net.h"
#include "native_ea_support.h"
#include "native_ea_formats.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_racemain.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menulists.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_menuresults.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_netsession.h"
#include "native_frontend_pause.h"
#include "native_frontend_rendercars.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_simviews.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_simeffects.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_appwindow.h"
#include "native_graphics.h"
#include "port_lists.h"
#include "port_sound_calls.h"
#include "native_load_cardb.h"
#include "port_hud.h"
#include "port_text.h"
#include "native_vertices.h"
#include "native_raceload.h"
#include "port_snd_stream_calls.h"
#include "port_sound_music.h"
#include "port_sound_racesetup.h"
#include "native_render.h"
#include "port_timer.h"
#include <nfs3hp.h>
#include <game_extended.h>
#include <game_float.h>
#include <SDL3/SDL_log.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>

/* The game's loop, decompiled:
 *
 *   the game         its start (0x4a3390, 0x4b6020) and end (0x4a33a0), whether the
 *                    game is installed "remote" (0x4b62a0);
 *   a race           one session of it (0x4a3690): its loading (0x4a3400), its restart
 *                    (0x4a33b0), the loop that runs until it ends, what it hands back;
 *   the ghost        a car's pose recorded a tick in eight (0x477c20) and read back
 *                    between two of them (0x477d90), the recording begun (0x477a50),
 *                    its file written and read (0x4777d0, 0x477b50);
 *   a pose           18 bytes: a word of the car's, the road's slice and an offset from it
 *                    in three words (0x4778c0, 0x477850), then a rotation of four words
 *                    (0x477830, 0x4b6e80, 0x4b6ca0, 0x4b6d90), blended by
 *                    0x4b6a30;
 *   small ones       the panel behind the menus' items (0x4a75e0 and its two quads), a
 *                    frame round an item (0x459410), the 3D font let go (0x475b10),
 *                    the loading bar's corners scaled (0x495190).
 *
 * The replays depend on the poses, so all of it is held to the bit: the integers wrap as
 * the original's do, and the floats are written out through fp:: in the original's order,
 * each value stored and fetched back where the original stores and fetches it.  The state
 * stays in arena memory; the locals are C++'s, but for a panel's quad, which the clipper
 * takes at an address of the game's memory (it lies in the arena while it is drawn).
 *
 * Each function a typed core in frontend::gamesession (native_frontend_gamesession.h).  A core of this
 * file calls another, and native_frontend_raceloop.cpp's, as C++, and the typed
 * cores of other files too. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

// nfs3hp_main.cpp: whether the Network Mode is the Modern Patch's.
bool networkModern();

/* The port's own, by the patches of the port's race state change and
 * the port's loading screen change: the mark of a race, the end of the 4:3 loading screen
 * (nfs3hp_main.cpp). */
void raceRunning(bool running);
void loadingScreenFit(nfs::App* app, bool on);

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::Float;
using nfs::u16;
using nfs::u32;
using nfs::u64;
using nfs::s16;
using nfs::s32;
using nfs::s64;

// ---------------------------------------------------------------------------
// The game's data
// ---------------------------------------------------------------------------

// The race.
constexpr u32 kRaceAbort = 0x55e88c;         // nonzero: the load was stopped
constexpr u32 kRaceToggle = 0x552854;        // flips with each session
constexpr u32 kRaceEnd = 0x7d36b4;           // how it ended: 0 finished, 1 restart, else left
constexpr u32 kRaceLooping = 0x7d3698;       // nonzero: the loop goes round
constexpr u32 kMusicOn = 0x55e890;           // byte
constexpr u32 kNetworkSpoken = 0x7a22dc;     // word
constexpr u32 kNetworkHost = 0x7a22e0;
constexpr u32 kNetworkClosed = 0x7a22de;     // word
constexpr u32 kSettingsDwords = 0x83c;
constexpr u32 kChosenWidth = 0x55fec4;

// What a session returns to the menus.
constexpr u32 kSessionMenus = 0xb, kSessionRestart = 0xa, kSessionNext = 0xc;

// A session's calls.

// The loading bar's steps, floats' bits, on its way to 100.
constexpr u32 kProgress5 = 0x40a00000, kProgress10 = 0x41200000, kProgress35 = 0x420c0000;
constexpr u32 kProgress40 = 0x42200000, kProgress70 = 0x428c0000, kProgress75 = 0x42960000;
constexpr u32 kProgress90 = 0x42b40000, kProgress93 = 0x42ba0000, kProgress95 = 0x42be0000;
constexpr u32 kProgress100 = 0x42c80000;

// The road's slices.
constexpr u32 kSlices = 0x5dd948;
constexpr u32 kSliceBytes = 36;

// The clock.
constexpr u32 kTick = 0x7d3684;

// The ghost: what is being recorded, settings first and its poses after, and what was loaded.
constexpr u32 kRecording = 0x679050;
constexpr u32 kRecordedTicks = 0x67b140;
constexpr u32 kRecordedPoses = 0x67b144;
constexpr u32 kLoaded = 0x6ba5c4;
constexpr u32 kLoadedTicks = 0x6bc6b4;
constexpr u32 kLoadedPoses = 0x6bc6b8;
constexpr u32 kGhostBytes = 0x41574;
constexpr u32 kGhostHeaderBytes = 0x20f4;    // the settings and the ticks' count
constexpr s32 kGhostMostTicks = 0x3840;
constexpr u32 kPoseBytes = 18;
constexpr u32 kPoseRotation = 0xa;
constexpr u32 kGhostLoaded = 0x55d000;       // 1: a ghost's poses are there to read
constexpr u32 kKeptDwords = 0x5db;           // the settings a loaded ghost's leave as they were

// A car's pose.
constexpr u32 kCarWord = 6, kCarSlice = 0x1a;  // dwords whose upper half is the word
constexpr u32 kCarPosition = 0x98, kCarMatrix = 0xc0;

// ---------------------------------------------------------------------------
// The arithmetic these share
// ---------------------------------------------------------------------------

/* A double of the game's constants, as fld and fmul qword read it. */
Float doubleAt(const Arena& arena, u32 address)
{
    const std::uint64_t bits = std::uint64_t(arena.dword(address)) | (std::uint64_t(arena.dword(address + 4)) << 32);
    double value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

/* The upper half of the dword at `address`, a signed word as `mov; sar 16` makes it. */
s32 upperWord(const Arena& arena, u32 address)
{
    return s32(arena.dword(address)) >> 16;
}

/* upperWord of the words where the caller holds them, from the k-th: the word after it, signed. */
s32 upperWordOf(const u16* words, u32 k)
{
    u32 dword;
    std::memcpy(&dword, words + k, sizeof dword);
    return s32(dword) >> 16;
}

/* The game's fixed-point product, 16.16, inline at each of its uses: `imul; shl edx, 16;
 * shr eax, 16; adc eax, edx`.  The bit shifted out rounds it; the sum wraps. */
u32 fixedProduct(s32 a, s32 b, u32& shiftedHigh)
{
    const u64 product = u64(s64(a) * s64(b));
    shiftedHigh = u32(product >> 32) << 16;
    const u32 low = u32(product);
    return (low >> 16) + shiftedHigh + ((low >> 15) & 1);
}

u32 fixedProduct(s32 a, s32 b)
{
    u32 shiftedHigh;
    return fixedProduct(a, b, shiftedHigh);
}

/* The game's square root of a 16.16 number, inline at each of its uses: a straight line
 * for each power of two, from the tables at 0x5661c4 and 0x566248; 0 of 0. */
u32 fixedRoot(const Arena& arena, u32 value)
{
    if (value == 0)
        return 0;
    const u32 power = u32(31 - __builtin_clz(value));
    const u64 product = u64(value) * u64(arena.dword(0x5661c4 + power * 4));
    return ((u32(product) >> 16) | (u32(product >> 32) << 16)) + arena.dword(0x566248 + power * 4);
}

// ---------------------------------------------------------------------------
// What the functions below share
// ---------------------------------------------------------------------------

/* A float of its bits, as fld dword reads a stack argument. */
float floatOf(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* The tick's place in a recording: one pose a tick in eight, rounded towards 0 as Watcom's
 * `sar; shl; sbb; sar` does it. */
u32 poseIndex(u32 tick)
{
    return u32(s32(tick) / 8);
}

/* What the clipper gets for a vertex, the original's inline test four times over: a float's
 * bits as integers, so a negative one, its top bit set, is beyond the low side at once. */
constexpr u32 kClipFar = 0x7d34f8, kClipLeft = 0x7d34fc, kClipRight = 0x7d350c, kClipTop = 0x7d3504, kClipBottom = 0x7d3500;

std::uint8_t clipCode(const Arena& arena, const u32* vertex)
{
    const u32 depth = vertex[3];
    if ((depth & 0x80000000) != 0 || s32(depth) >= s32(arena.dword(kClipFar)))
        return 0x10;
    std::uint8_t code = 0;
    const u32 y = vertex[1];
    if ((y & 0x80000000) != 0 || s32(y) < s32(arena.dword(kClipTop)))
        code |= 8;
    else if (s32(y) > s32(arena.dword(kClipBottom)))
        code |= 4;
    const u32 x = vertex[0];
    if ((x & 0x80000000) != 0 || s32(x) < s32(arena.dword(kClipLeft)))
        code |= 1;
    else if (s32(x) > s32(arena.dword(kClipRight)))
        code |= 2;
    return code;
}

/* Four vertices of 32 bytes. */
constexpr u32 kVertexBytes = 0x20, kVertexColour = 0x10, kVertexCode = 0x14, kVertexU = 0x18, kVertexV = 0x1c;

// A vertex as both quad templates start it (nfs3.exe 0x4a6f80 and 0x4a7000, four alike): all zero but
// the word at 0xc.
constexpr u32 kVertexTemplate[kVertexBytes / 4] = {0, 0, 0, 0x3f7fff00, 0, 0, 0, 0};

// A quad's four vertices, eight words each.
using Quad = u32[4][kVertexBytes / 4];

// The four template vertices.
void templateQuadPut(Quad& quad)
{
    for (u32 i = 0; i < 4; ++i)
        for (u32 word = 0; word < kVertexBytes / 4; ++word)
            quad[i][word] = kVertexTemplate[word];
}

void setPlace(u32* vertex, u32 x, u32 y)
{
    const float place[2] = {float(Float(s32(x))), float(Float(s32(y)))};
    std::memcpy(vertex, place, sizeof place);
}

void clipAndDraw(Arena& arena, Quad& quad)
{
    for (u32 i = 0; i < 4; ++i)
        quad[i][kVertexCode / 4] = clipCode(arena, quad[i]);
    vertices::quadClippedOn(arena.app(), quad[0], quad[1], quad[2], quad[3]);
}

constexpr ArenaString kInitStrings[] = {
    { 0x53fe08, "Need For Speed III" },
    { 0x53fe1c, "Out of memory! %d" },
};

constexpr std::uint8_t kSavesNone = 0;

}  // namespace

// ---------------------------------------------------------------------------
// A pose
// ---------------------------------------------------------------------------

/* 0x4b6a30: the rotation and the position `fraction` (16.16) of the way from the first
 * to the second, each part on its own: the rotation is not made unit again. */
void frontend::gamesession::blend(App* app, u32 rotationFrom, u32 rotationTo, u32 positionFrom,
                              u32 positionTo, u32 fraction, u32 rotationOut, u32 positionOut)
{
    host::blend(&app->getMemory<u16>(rotationFrom), &app->getMemory<u16>(rotationTo), &app->getMemory<u32>(positionFrom),
                &app->getMemory<u32>(positionTo), fraction, &app->getMemory<u16>(rotationOut),
                &app->getMemory<u32>(positionOut));
}

/* blend on host pointers: the rotations four words each, the positions three 16.16 words; every
 * part read where the code reads it, after the parts before it are written. */
void frontend::gamesession::host::blend(const u16* rotationFrom, const u16* rotationTo, const u32* positionFrom,
                                  const u32* positionTo, u32 fraction, u16* rotationOut, u32* positionOut)
{
    const s32 to = s32(fraction);
    const s32 from = s32(0x10000 - fraction);
    const auto part = [&](s32 a, s32 b) { return fixedProduct(a, from) + fixedProduct(b, to); };

    rotationOut[0] = u16(part(s16(rotationFrom[0]), s16(rotationTo[0])));
    rotationOut[1] = u16(part(upperWordOf(rotationFrom, 0), upperWordOf(rotationTo, 0)));
    rotationOut[2] = u16(part(upperWordOf(rotationFrom, 1), upperWordOf(rotationTo, 1)));
    rotationOut[3] = u16(part(upperWordOf(rotationFrom, 2), upperWordOf(rotationTo, 2)));

    positionOut[0] = part(s32(positionFrom[0]), s32(positionTo[0]));
    positionOut[1] = part(s32(positionFrom[1]), s32(positionTo[1]));
    const u32 first = fixedProduct(s32(positionFrom[2]), from);
    u32 shiftedHigh;
    const u32 sum = first + fixedProduct(s32(positionTo[2]), to, shiftedHigh);
    positionOut[2] = sum;
}

/* 0x4b6ca0: the matrix of a rotation of four words, its nine parts 16.16. */
void frontend::gamesession::matrixOfRotation(App* app, u32 rotation, u32 out)
{
    host::matrixOfRotation(&app->getMemory<u16>(rotation), &app->getMemory<u32>(out));
}

/* matrixOfRotation on host pointers: the rotation's four words, the matrix's nine. */
void frontend::gamesession::host::matrixOfRotation(const u16* rotation, u32* out)
{
    constexpr u32 kOne = 0x10000000;
    const u32 x = u32(s32(s16(rotation[0])));
    const u32 y = u32(upperWordOf(rotation, 0));
    const u32 z = u32(upperWordOf(rotation, 1));
    const u32 w = u32(upperWordOf(rotation, 2));

    const u32 x2 = x + x, y2 = y + y, z2 = z + z;
    const u32 xw = x2 * w, yw = w * y2, zw = w * z2;
    const u32 xx = x2 * x, xy = x * y2, xz = x * z2;
    const u32 yy = y2 * y, yz = y * z2, zz = z2 * z;
    const u32 oneLessXX = kOne - xx;
    const auto scaled = [](u32 value) { return u32(s32(value) >> 12); };

    out[0] = scaled(kOne - yy - zz);
    out[1] = scaled(zw + xy);
    out[2] = scaled(xz - yw);
    out[3] = scaled(xy - zw);
    out[4] = scaled(oneLessXX - zz);
    out[5] = scaled(xw + yz);
    out[6] = scaled(xz + yw);
    out[7] = scaled(yz - xw);
    out[8] = scaled(oneLessXX - yy);
}

/* 0x4b6d90: the second rotation negated when that brings it nearer the first, the same
 * rotation the other way round: what makes the blend between two poses go the short way.
 * The squares of each sum and each difference, wrapping as the original's do. */
void frontend::gamesession::rotationNearest(App* app, u32 rotation, u32 other)
{
    Arena arena(app);
    const s32 a0 = s16(arena.word(rotation)), b0 = s16(arena.word(other));
    const s32 a1 = upperWord(arena, rotation), b1 = upperWord(arena, other);
    const s32 a2 = upperWord(arena, rotation + 2), b2 = upperWord(arena, other + 2);
    const s32 a3 = upperWord(arena, rotation + 4), b3 = upperWord(arena, other + 4);
    const auto square = [](s32 value) { return u32(value) * u32(value); };

    const s32 sums = s32(square(a0 + b0) + square(a1 + b1) + square(a2 + b2) + square(a3 + b3)) >> 14;
    const s32 differences = s32(square(a0 - b0) + square(a1 - b1) + square(a2 - b2) + square(a3 - b3)) >> 14;
    if (sums < differences)
    {
        const u16 first = arena.word(other), second = arena.word(other + 2);
        const u16 third = arena.word(other + 4), fourth = arena.word(other + 6);
        arena.setWord(other + 2, u16(0 - second));
        arena.setWord(other + 4, u16(0 - third));
        arena.setWord(other + 6, u16(0 - fourth));
        arena.setWord(other, u16(0 - first));
    }
}

/* 0x4b6e80: the rotation of a matrix (nine 16.16 words), the usual way: by the trace when that
 * is positive, else by the largest of the diagonal.  Its four parts are worked out first and
 * stored a quarter of that at `out`. */
void frontend::gamesession::rotationOfMatrix(App* app, const u32* matrix, u32 out)
{
    Arena arena(app);
    constexpr u32 kNextAxis[3] = { 1, 2, 0 };  // the original's copy of the table at 0x4b6a10
    u32 part[4];                               // x, y, z, w, at [ebp - 0x3c] in the original
    const auto at = [&](u32 row, u32 column) { return matrix[row * 3 + column]; };
    const auto difference = [](u32 a, u32 b) { return s32(a - b); };

    const u32 trace = at(0, 0) + at(1, 1) + at(2, 2);
    if (s32(trace) > 0)
    {
        const u32 root = fixedRoot(arena, trace + 0x10000);
        part[3] = u32(s32(root) >> 1);
        const s32 inverse = s32(0x80000000u / root);
        part[0] = fixedProduct(difference(at(1, 2), at(2, 1)), inverse);
        part[1] = fixedProduct(difference(at(2, 0), at(0, 2)), inverse);
        part[2] = fixedProduct(difference(at(0, 1), at(1, 0)), inverse);
    }
    else
    {
        u32 i = s32(at(1, 1)) > s32(at(0, 0)) ? 1 : 0;
        if (s32(at(i, i)) < s32(at(2, 2)))
            i = 2;
        const u32 j = kNextAxis[i];
        const u32 k = kNextAxis[j];

        const u32 root = fixedRoot(arena, at(i, i) - (at(j, j) + at(k, k)) + 0x10000);
        part[i] = u32(s32(root) >> 1);
        const s32 inverse = root != 0 ? s32(0x80000000u / root) : 0;
        part[3] = fixedProduct(difference(at(j, k), at(k, j)), inverse);
        part[j] = fixedProduct(s32(at(i, j) + at(j, i)), inverse);
        part[k] = fixedProduct(s32(at(i, k) + at(k, i)), inverse);
    }

    arena.setWord(out, u16(s32(part[0]) >> 2));
    arena.setWord(out + 2, u16(s32(part[1]) >> 2));
    arena.setWord(out + 4, u16(s32(part[2]) >> 2));
    arena.setWord(out + 6, u16(s32(part[3]) >> 2));
}

/* 0x477830: a pose's rotation from a matrix (nine 16.16 words). */
void frontend::gamesession::poseSetRotation(App* app, u32 pose, const u32* matrix)
{
    rotationOfMatrix(app, matrix, pose + kPoseRotation);
}

/* 0x4778c0: a position stored in a pose: the slice's word and the car's, then the offset
 * from the slice in three words.  The x87's own order: each slice's coordinate is stored as
 * a float and fetched back before it is taken off, and the last two offsets are stored and
 * fetched back before they are scaled, where the first goes on at the x87's width. */
void frontend::gamesession::poseSetPosition(App* app, u32 pose, u32 x, u32 y, u32 z, u32 slice,
                                        u32 car)
{
    Arena arena(app);
    const u32 sliceWord = slice;
    const u32 carWord = car;
    const u32 sliceAt = arena.dword(kSlices) + u32(s32(s16(u16(sliceWord)))) * kSliceBytes;
    const Float toUnits = doubleAt(arena, 0x53b0b8);
    const Float toOffset = doubleAt(arena, 0x53b0c0);

    const Float sliceX = fp::mul(Float(s32(arena.dword(sliceAt))), toUnits);
    const Float sliceY = fp::mul(Float(s32(arena.dword(sliceAt + 4))), toUnits);
    const Float atX = Float(floatOf(x));
    const Float sliceZInteger = Float(s32(arena.dword(sliceAt + 8)));
    const float storedX = float(sliceX);
    const Float offsetX = fp::sub(atX, Float(storedX));
    const Float sliceZ = fp::mul(toUnits, sliceZInteger);
    const Float scaledX = fp::mul(offsetX, toOffset);
    const Float atY = Float(floatOf(y));
    const Float atZ = Float(floatOf(z));
    arena.setWord(pose + 2, u16(sliceWord));
    const float storedY = float(sliceY);
    const float storedZ = float(sliceZ);
    arena.setWord(pose, u16(carWord));
    const Float offsetY = fp::sub(atY, Float(storedY));
    const Float offsetZ = fp::sub(atZ, Float(storedZ));
    const float keptY = float(offsetY);
    const float keptZ = float(offsetZ);

    const auto stored = [](const Float& value) { return s32(fp::toInteger<s32>(value)) >> 8; };
    arena.setWord(pose + 4, u16(stored(scaledX)));
    arena.setWord(pose + 6, u16(stored(fp::mul(Float(keptY), toOffset))));
    arena.setWord(pose + 8, u16(stored(fp::mul(Float(keptZ), toOffset))));
}

/* 0x477850: a pose's position again: its slice's point and its offset, three 16.16 words to
 * `out`. */
void frontend::gamesession::posePosition(App* app, u32 pose, u32* out)
{
    Arena arena(app);
    const u32 slice = arena.dword(kSlices) + u32(upperWord(arena, pose)) * kSliceBytes;
    const u32 x = arena.dword(slice) + (u32(upperWord(arena, pose + 2)) << 8);
    const u32 y = arena.dword(slice + 4) + (u32(upperWord(arena, pose + 4)) << 8);
    const u32 z = arena.dword(slice + 8) + (u32(upperWord(arena, pose + 6)) << 8);
    out[0] = x;
    out[1] = y;
    out[2] = z;
}

/* 0x477990: the position and matrix `fraction` of the way between two poses. */
void frontend::gamesession::poseBetween(App* app, u32 from, u32 to, u32 fraction, u32* positionOut,
                                    u32* matrixOut)
{
    u32 positionFrom[3], positionTo[3];
    nfs::u16 rotation[4];
    posePosition(app, from, positionFrom);
    posePosition(app, to, positionTo);
    host::blend(&app->getMemory<nfs::u16>(from + kPoseRotation), &app->getMemory<nfs::u16>(to + kPoseRotation),
                positionFrom, positionTo, fraction, rotation, positionOut);
    host::matrixOfRotation(rotation, matrixOut);
}

// ---------------------------------------------------------------------------
// The ghost
// ---------------------------------------------------------------------------

/* 0x4779e0: the recording's pose of an index, or none past its end. */
nfs::u32 frontend::gamesession::recordedAt(App*, u32 index)
{
    return s32(index) >= kGhostMostTicks ? u32(0) : kRecordedPoses + index * kPoseBytes;
}

/* 0x477a10: the loaded ghost's pose of an index, past its end the last but one. */
nfs::u32 frontend::gamesession::loadedAt(App* app, u32 index)
{
    Arena arena(app);
    const u32 ticks = arena.dword(kLoadedTicks);
    const u32 place = s32(index) < s32(ticks - 1) ? index : ticks - 2;
    return kLoadedPoses + place * kPoseBytes;
}

/* 0x477a50: a recording begun, with the settings of the race, unless this kind of game
 * records none. */
void frontend::gamesession::recordingStart(App* app)
{
    Arena arena(app);
    if (gameSettings(arena).replayMode != 0)
        return;
    ea::clearBytes(arena.app(), kRecording, kGhostBytes);
    copyDwords(arena, kRecording, SETTINGS_ADDRESS(fileSize), kSettingsDwords);
}

/* 0x477c20: a car's pose recorded at this tick, when the recording goes on and has room,
 * and its rotation made near the last one's. */
void frontend::gamesession::recordCar(App* app, u32 car)
{
    Arena arena(app);
    u32 matrix[9];  // [ebp - 0x30]: 16.16
    const u32 index = poseIndex(arena.dword(kTick));
    if (gameSettings(arena).replayMode != 0)
        return;
    const u32 pose = recordedAt(app, index);
    if (pose == 0)
        return;

    poseSetPosition(
        app, pose, arena.dword(car + kCarPosition), arena.dword(car + kCarPosition + 4),
        arena.dword(car + kCarPosition + 8), u32(upperWord(arena, car + kCarSlice)), u32(upperWord(arena, car + kCarWord)));
    const Float toFixed = doubleAt(arena, 0x53b0d8);
    for (u32 i = 0; i < 9; ++i)
    {
        const Float scaled = fp::mul(Float(arena.floatAt(car + kCarMatrix + i * 4)), toFixed);
        matrix[i] = u32(fp::toInteger<s32>(scaled));
    }
    poseSetRotation(app, pose, matrix);
    const u32 before = recordedAt(app, index - 1);
    if (before != 0)
        rotationNearest(app, before + kPoseRotation, pose + kPoseRotation);
    arena.setDword(kRecordedTicks, index);
}

/* 0x477d90: the loaded ghost's pose at this tick, between the two recorded round it: 1, or
 * 0 when no ghost is loaded.
 * port: `ticksBehind` ticks before it, for a frame drawn between two ticks (port::frames). */
nfs::u32 frontend::gamesession::playbackPose(App* app, u32* positionOut, u32* matrixOut, float ticksBehind)
{
    Arena arena(app);
    // The place in the recording, 16.16: a pose every eight ticks.
    const s64 at = std::max<s64>(0, (s64(arena.dword(kTick)) << 13) - s64(ticksBehind * 8192.0f));
    const u32 index = u32(at >> 16);
    if (arena.dword(kGhostLoaded) != 1)
    {
        return 0;
    }
    const u32 from = loadedAt(app, index);
    const u32 to = loadedAt(app, index + 1);
    const u32 fraction = u32(at & 0xffff);
    poseBetween(app, from, to, fraction, positionOut, matrixOut);
    return 1;
}

namespace
{
bool s_ghostNotSaved = false;  // port: the last race's ghost could not be saved
}

bool frontend::gamesession::ghostNotSaved()
{
    return s_ghostNotSaved;
}

/* 0x4777d0: the recording written to a file, only by one player alone in the kinds of
 * race that keep one. */
nfs::u32 frontend::gamesession::saveGhost(App* app, u32 name)
{
    Arena arena(app);
    s_ghostNotSaved = false;
    if (name == 0)
        return 0;
    const u32 ticks = arena.dword(kRecordedTicks);
    // port: nothing recorded, as when the load of a race against a ghost was stopped: the race before's ghost, which
    // the screens still offer, was written over.
    if (ticks == 0 || gameSettings(arena).playMode != 0)
        return 0;
    const u32 kind = gameSettings(arena).raceType;
    if (kind == 1 || kind == 2)
        return 0;
    s_ghostNotSaved = load::blockSaved(app, name, kRecording, ticks * kPoseBytes + kGhostHeaderBytes) == 0;
    return 0;
}

/* 0x477b50: a ghost's file read into the place for it, its settings taken but for those
 * kept aside before.  0 when it is not there, is too long or is not valid. */
nfs::u32 frontend::gamesession::loadGhost(App* app, const char* name)
{
    Arena arena(app);
    u32 kept[kKeptDwords];
    std::memcpy(kept, arena::memory(app, SETTINGS_ADDRESS(language)), sizeof kept);
    if (!ea::host::fileThere(app, name))
        return 0;
    if (frontend::eadisplay::host::fileSize(app, name) > kGhostBytes)
        return 0;
    ea::clearBytes(arena.app(), kLoaded, kGhostBytes);
    frontend::ealibrary::host::fileLoadInto(app, name, kLoaded);
    if (frontend::raceloading::savedResolveEntries(app, kLoaded) == 0)
        return 0;
    copyDwords(arena, SETTINGS_ADDRESS(fileSize), kLoaded, kSettingsDwords);
    arena.setDword(kGhostLoaded, 1);
    std::memcpy(arena::memory(app, SETTINGS_ADDRESS(language)), kept, sizeof kept);
    return 1;
}

// ---------------------------------------------------------------------------
// The panel
// ---------------------------------------------------------------------------

/* 0x4a7080: a flat quad of one colour, from the template at 0x4a6f80. */
void frontend::gamesession::panelQuad(App* app, u32 x0, u32 y0, u32 x1, u32 y1, u32 x2, u32 y2,
                                u32 x3, u32 y3, u32 colour)
{
    Arena arena(app);
    Quad quad;
    templateQuadPut(quad);
    setPlace(quad[0], x0, y0);
    setPlace(quad[1], x1, y1);
    setPlace(quad[2], x2, y2);
    setPlace(quad[3], x3, y3);
    for (u32 i = 0; i < 4; ++i)
        quad[i][kVertexColour / 4] = colour;
    graphics::sendState(app, 1, 0);
    clipAndDraw(arena, quad);
}

/* 0x4a7310: a quad of a texture, from the template at 0x4a7000: the fifth to twelfth
 * stack arguments its corners on the texture, then the texture and the colour. */
void frontend::gamesession::panelTexturedQuad(App* app, u32 x0, u32 y0, u32 x1, u32 y1, u32 x2,
                                        u32 y2, u32 x3, u32 y3, u32 u0, u32 v0, u32 u1, u32 v1,
                                        u32 u2, u32 v2, u32 u3, u32 v3, u32 texture, u32 colour)
{
    Arena arena(app);
    Quad quad;
    templateQuadPut(quad);
    setPlace(quad[0], x0, y0);
    setPlace(quad[1], x1, y1);
    setPlace(quad[2], x2, y2);
    setPlace(quad[3], x3, y3);
    const u32 u[4] = { u0, u1, u2, u3 }, v[4] = { v0, v1, v2, v3 };
    for (u32 i = 0; i < 4; ++i)
    {
        quad[i][kVertexColour / 4] = colour;
        quad[i][kVertexU / 4] = u[i];
        quad[i][kVertexV / 4] = v[i];
    }
    graphics::sendState(app, 1, texture);
    clipAndDraw(arena, quad);
}

/* 0x4a75e0: the panel, sized by the view: a dark quad, its edges shaded (two dark, two
 * light) and three pieces of the texture at [0x749a38] across its top: the left end, the
 * middle and the right end. */
void frontend::gamesession::panelDraw(App* app)
{
    Arena arena(app);
    constexpr u32 kPanelTexture = 0x749a38;
    constexpr u32 kBody = 0x3f10063f, kDark = 0x20000000, kLight = 0x20ffffff, kBar = 0xafffffff;
    constexpr u32 kBarTop = 0x3f440000, kBarBottom = 0x3f630000;
    s32 left0, top0, width0, height0;
    port::text::host::viewport(app, left0, top0, width0, height0);
    const u32 viewX = u32(left0), viewY = u32(top0);
    const u32 viewWidth = u32(width0), viewHeight = u32(height0);
    const auto divided = [](u32 value, s32 by) { return u32(s32(value) / by); };

    const u32 barHeight = divided(viewHeight * 32, 960);
    const u32 barEnd = divided(viewWidth * 21, 640);
    const u32 barReach = divided(viewWidth * 16, 640);
    const u32 border = divided(viewWidth * 3 + 0x140, 640);
    const u32 left = viewX + divided(viewWidth, 20);
    const u32 top = viewY + divided(viewHeight, 20) + barHeight;
    const u32 right = left + divided(viewWidth * 18, 20);
    const u32 bottom = top + divided(viewHeight * 18, 20);

    panelQuad(app, left, top, right, top, right, bottom, left, bottom, kBody);
    panelQuad(app, left + border, bottom - border, right - border, bottom - border, right,
                                       bottom, left, bottom, kDark);
    panelQuad(app, right - border, top + border, right, top, right, bottom,
                                       right - border, bottom - border, kDark);
    panelQuad(app, left, top, right, top, right - border, top + border, left + border,
                                       top + border, kLight);
    panelQuad(app, left, top, left + border, top + border, left + border,
                                       bottom - border, left, bottom, kLight);

    const u32 barLeft = left - barReach;
    const u32 barRight = barLeft + (right - left) + barReach * 2;
    const u32 barY = top - barHeight - barHeight;
    const auto bar = [&](u32 from, u32 to, u32 u0, u32 u1) {
        panelTexturedQuad(app, from, barY, to, barY, to, top, from, top, u0,
                                                          kBarTop, u1, kBarTop, u1, kBarBottom, u0, kBarBottom,
                                                          arena.dword(kPanelTexture), kBar);
    };
    bar(barLeft, barLeft + barEnd, 0x3f4d0000, 0x3f620000);
    bar(barLeft + barEnd, barRight - barEnd, 0x3f7b0000, 0x3f7b0000);
    bar(barRight - barEnd, barRight, 0x3f648000, 0x3f790000);
}

// ---------------------------------------------------------------------------
// A race
// ---------------------------------------------------------------------------

/* 0x4a3400: a race set up and loaded, the bar going up, each stage free to stop it: 1, and
 * then the session takes the race down, or 0.  The first stop goes through the end of the
 * loading screen and the others do not, as the port's patch has it; raceRunning(false) in
 * the race's taking down ends it for them. */
nfs::u32 frontend::gamesession::raceLoad(App* app)
{
    Arena arena(app);
    const auto progress = [&](u32 percent) {
        // The per cent in the word the code pushes, which the bar may write back to.
        u32 pushed = percent;
        graphics::loadingProgress(app, &pushed);
    };
    const auto stopped = [&] {
        frontend::raceloading::stopCheck(app);
        return arena.dword(kRaceAbort) != 0;
    };

    raceRunning(true);
    graphics::sendState(app, 0xd, 1);
    const u32 width = frontend::menulists::chosenModeWidth(app);
    arena.setDword(kChosenWidth, width);
    render::screenModeSet(app, width);
    raceloop::viewsLayout(
        app, (std::uint8_t(gameSettings(arena).entries[0].kind) & 8) != 0 ? u32(1) : u32(0));
    s32 viewLeft, viewTop, viewWidth, viewHeight;
    port::text::host::viewport(app, viewLeft, viewTop, viewWidth, viewHeight);
    controls::boundPointer(app, 0, 0, u32(viewWidth), u32(viewHeight));
    // The HUD's loading text and scales, then the loading screen; none of their results is read.
    port::hud::loadingTextOf(app, 0);
    port::hud::screenScalesOf(app);
    graphics::loadingScreenShown(app);
    port::hud::loadingTextOf(app, 0);
    recordingStart(app);
    progress(kProgress5);
    ea::menuKeysFlushed(app);
    frontend::netsession::raceLoadStep(app);
    if (stopped())
    {
        loadingScreenFit(app, false);
        return 1;
    }
    progress(kProgress10);
    frontend::netsession::raceMusicStep(app);
    if (stopped())
        return 1;
    progress(kProgress35);
    frontend::rendereffects::loadEffects(app);
    if (stopped())
        return 1;
    progress(kProgress40);
    if (frontend::simeffects::loadTrackPieces(app, gameSettings(arena).track) != 0)
        return 1;
    progress(kProgress70);
    load::weatherLoaded(app);
    if (stopped())
        return 1;
    progress(kProgress75);
    if (frontend::raceloading::raceCarSteps(app) != 0)
        return 1;
    progress(kProgress90);
    carstate::camerasSetUp(arena.app());
    progress(kProgress93);
    frontend::raceloading::raceSteps(app);
    if (stopped())
        return 1;
    progress(kProgress95);
    /* port: the load all done, the bar given the rest of its time to reach 100 per cent, as the
     * Modern Patch does it (graphics::loadingBarReached); a press hurries it, Escape stops the load. */
    for (;;)
    {
        progress(kProgress100);
        if (graphics::loadingBarReached())
            break;
        if (stopped())
            return 1;
    }
    if (frontend::racemain::raceSetUp(app) != 0)
        return 1;
    progress(kProgress100);
    loadingScreenFit(app, false);
    return 0;
}

namespace
{

/* port: a TCP/IP race in the Modern Patch's Network Mode works at its 64 bits, the loading and the
 * grid with it, as the Patch has the x87 from the start, and so does a replay of such a race; every
 * other race at the original's 24. */
class RacePrecision
{
public:
    explicit RacePrecision(nfs::App* app)
    {
        constexpr u32 kConnectionOpen = 0x55e71c, kTcp = 2;  // native_frontend_connect.cpp's
        constexpr u32 kReplayShown = 2;
        Arena arena(app);
        nfs::Tape& tape = nfs::Tape::s_race;
        tape.rewind();
        tape.replayed = 0;
        tape.lost = 0;
        nfs::ExtendedMode::s_on = gameSettings(arena).replayMode == kReplayShown
            ? load::replayAt64Bits()
            : s32(gameSettings(arena).playMode) > 1 && arena.dword(kConnectionOpen) == kTcp && networkModern();
        if (s32(gameSettings(arena).playMode) > 1)
            SDL_Log("[NET] race at %d bits", nfs::ExtendedMode::s_on ? 64 : 24);
    }
    ~RacePrecision()
    {
        // One lost was taken from the double, which the PC's may differ from: the race may have parted there.
        const nfs::Tape& tape = nfs::Tape::s_race;
        if (nfs::ExtendedMode::s_on)
            SDL_LogMessage(SDL_LOG_CATEGORY_APPLICATION,
                           tape.lost != 0 ? SDL_LOG_PRIORITY_ERROR : SDL_LOG_PRIORITY_INFO,
                           "[NET] 64-bit race: %u answers from the tape, %u lost", tape.replayed, tape.lost);
        nfs::ExtendedMode::s_on = false;
    }
    RacePrecision(const RacePrecision&) = delete;
    RacePrecision& operator=(const RacePrecision&) = delete;
};

}  // namespace

/* 0x4a3690: a whole race.  `mode` 1 starts it as finished unless told otherwise, `replay`
 * nonzero has the config read again after it.  A load stopped puts the settings back from the
 * copy made of them first.  What a callee reads left over from the code before it -- the copy's
 * esi and edi above all -- it finds as the original left them.  The answer goes to the menus. */
nfs::u32 frontend::gamesession::raceSession(App* app, u32 mode, u32 replay)
{
    Arena arena(app);
    const RacePrecision precision(app);
    u32 saved[kSettingsDwords];

    std::memcpy(saved, arena::memory(app, SETTINGS_ADDRESS(fileSize)), sizeof saved);
    arena.setDword(kRaceAbort, 0);
    ea::randomSeeded(app, gameSettings(arena).raceSeed);
    arena.setDword(kRaceToggle, arena.dword(kRaceToggle) == 0 ? 1 : 0);
    if (gameSettings(arena).replayMode != 2 && arena.dword(kGhostLoaded) != 1)
    {
        frontend::raceloading::rosterBuild(app);
    }

    const u32 stopped = u32(s32(s16(u16(raceLoad(app)))));
    arena.setDword(kRaceAbort, stopped);
    if (stopped != 0)
    {
        port::raceSoundLoadStopped(app);
        graphics::raceTakenDown(app, 1);
        std::memcpy(arena::memory(app, SETTINGS_ADDRESS(fileSize)), saved, sizeof saved);
        if (s32(gameSettings(arena).playMode) > 1 && arena.dword(kNetworkHost) != 0)
        {
            ea::networkClosed(app);
            arena.setWord(kNetworkClosed, 1);
            return kSessionMenus;
        }
        if (replay != 0)
        {
            load::configLoaded(app);
        }
        return mode != 0 ? kSessionNext : kSessionMenus;
    }

    arena.setDword(kRaceEnd, mode == 1 ? 0 : 2);
    while (arena.dword(kRaceLooping) != 0)
    {
        arena.setDword(kRaceLooping, 0);
        raceRestart(app);
        const u32 music = gameSettings(arena).raceMusicVolume;
        if (music != 0)
        {
            const u32 byMode = s32(gameSettings(arena).musicMode) > 2 ? 1 : 0;
            port::raceMusicStarted(app, gameSettings(arena).track, music,
                                                               byMode);
            arena.setByte(kMusicOn, 1);
        }
        else
        {
            arena.setByte(kMusicOn, 0);
        }
        port::stream::runDueTasks(app, 0);
        frontend::racemain::inputReset(app);
        frontend::racemain::runRaceLoop(app);
    }

    if (arena.dword(kRaceEnd) != 1 && replay == 0 && s32(gameSettings(arena).playMode) > 1
        && (arena.word(kNetworkSpoken) != 0 || arena.dword(kNetworkHost) == 0))
        arena.setDword(kRaceEnd, 2);
    port::raceSoundEndOf(app);
    port::musicStopped(app);
    graphics::raceTakenDown(app, arena.dword(kRaceEnd) != 1 ? u32(1) : u32(0));
    port::musicStreamEndOf(app);
    port::musicStreamOf(app, 0x12cu);
    if (replay == 0 && arena.dword(kRaceEnd) == 0)
    {
        frontend::menuawards::resultsBuild(app);
    }
    if (replay != 0)
    {
        load::configLoaded(app);
    }
    const u32 end = arena.dword(kRaceEnd);
    return end == 0 ? kSessionNext : end == 1 ? kSessionRestart : kSessionMenus;
}

// ---------------------------------------------------------------------------
// The game
// ---------------------------------------------------------------------------

/* 0x4b6020: the game started: its screen's first mode, the driver chosen and started, the
 * heap, the timer, the keys, the cars' list and the config, sound and music, the network's
 * reset and thread, the tables.  The x87 last, its word asking for what the race has.  The
 * heap's budget is the port's (the port's heap budget change). */
void frontend::gamesession::gameInit(App* app)
{
    Arena arena(app);
    constexpr u32 kWindowName = 0x53fe08, kOutOfMemory = 0x53fe1c;
    constexpr u32 kDriverType = 0x7a3a54, kDriverBit = 0x7a3a58, kLanguage = 0x7a3a50;
    constexpr u32 kPowerMessage = 0x218;
    constexpr u32 kHeapBudget = 64u * 1024u * 1024u;
    constexpr u32 kControlWord = 0x79f3ec, kControlWordKept = 0x79f3f4;

    arena.setDword(0x564384, 0x280);
    arena.setDword(0x564388, 0x1e0);
    arena.setDword(0x56438c, 0x10);
    arena.setDword(0x564390, 1);
    frontend::eamisc::singleInstanceCheck(app, kWindowName);
    arena.setDword(kChosenWidth, 1);
    arena.setDword(0x55fec8, 1);
    arena.setDword(0x55fec0, 1);
    frontend::rendercars::chooseDriver(app, kDriverType);

    const u32 driver = arena.dword(kDriverType);
    arena.setDword(kDriverBit, u32(1) << ((driver & 0xff) % 32));
    frontend::appwindow::checkMemory(app, arena.dword(kLanguage));

    const u32 heap = frontend::appfiles::heapStart(app, kHeapBudget);
    arena.setDword(0x7a1a78, heap);
    if (s32(heap) < 0xfce000)
    {
        ea::error(app, kOutOfMemory, arena::Words{ heap });
    }

    frontend::appwindow::checkLibrary(app, arena.dword(kDriverType), arena.dword(kLanguage));
    render::driverStarted(app, arena.dword(kDriverType), arena.dword(kLanguage));
    frontend::appwindow::videoClose(app);
    const u32 driverType = arena.dword(kDriverType);
    if (driverType != 1)
    {
        graphics::textureMemoryWarned(app, driverType, arena.dword(kLanguage));
    }
    render::screenModeSet(app, arena.dword(0x55fec8));
    arena.setDword(kChosenWidth, graphics::screenModeFor(app, arena.dword(0x55fecc)));
    raceloop::viewsLayout(app, 0);
    raceloop::projectionOnly(app, 0x7cdb68, 0x5a, 0);
    raceloop::useClip(app, 0x7cdb68);

    port::lists::finish();  // the lists' depth goes by these two
    arena.setDword(0x560094, 0x3f800000);
    arena.setDword(0x560098, 0);
    frontend::appwindow::handlerSet(app, kPowerMessage, frontend::appwindow::WindowHandler::DeviceAnswer);
    arena.setDword(0x564810, 0);
    port::timerStarted(app, 0x80);
    arena.setDword(0x5643d8, 0x80);
    frontend::appwindow::hookOn(app, 1, 0);
    frontend::appfiles::asyncInit(app, 0x14, 0);
    graphics::drawingBegun(app, 1, 1);
    controls::startInputCore(app);
    if ((arena.byte(0x55eb2e) & 0x20) != 0)
    {
        frontend::menuresults::titleWait(app);
    }
    frontend::simeffects::removeNumberedFolders(app);
    if (load::loadCars(app) != 0)
    {
        frontend::appwindow::fatalMessage(app, arena.dword(kLanguage));
    }
    if (load::carsListed(app) == 0)
    {
        frontend::appwindow::fatalMessage(app, arena.dword(kLanguage));
    }
    load::configLoaded(app);
    aiplan::bringUpSound(app, 0);
    port::musicStreamMade(app);
    ea::networkReset(app, 1);
    ea::threadStarted(app, &raceload::raceControlsThread, 0u, 1u, 0x7a3aacu);
    frontend::simeffects::makeRootTable(app);

    // fninit's control word, as fnstcw stores it (single precision, 0x7f); fldcw changes nothing here.
    arena.setWord(kControlWord, 0x7f);
    const u32 word = arena.dword(kControlWord);
    arena.setDword(kControlWordKept, word);
    arena.setDword(kControlWord, word & 0xfffff0ff);
}

/* 0x4b62a0: whether the install's kind at 0x7a26b4 starts "remote", which the game keeps
 * with 13 taken from each letter: decoded, as the comparison is handed it. */
nfs::u32 frontend::gamesession::installIsRemote(App* app)
{
    Arena arena(app);
    char word[6];
    for (u32 i = 0; i < 6; ++i)
        word[i] = char(std::uint8_t(arena.byte(0x55fdc0 + i) + 0xd));
    return crt::host::strncmp(app, arena::text(app, 0x7a26b4), word, 6) == 0 ? 1 : 0;
}

/* 0x495190: the loading bar's four corners, x and y of each, scaled by the view's size.
 * The last corner's products have their operands the other way round, as the x87 had them. */
void frontend::gamesession::barScale(App* app, u32 corner0, u32 corner1, u32 corner2, u32 corner3)
{
    Arena arena(app);
    u32 viewLeft, viewTop, viewWidth, viewHeight;
    frontend::pause::readRectTo(app, 0x7cdac0, viewLeft, viewTop, viewWidth, viewHeight);

    const Float scaleX = fp::mul(Float(s32(viewWidth)), Float(arena.floatAt(0x53be28)));
    const Float x0 = fp::mul(Float(arena.floatAt(corner0)), scaleX);
    const Float scaleY = fp::mul(Float(s32(viewHeight)), Float(arena.floatAt(0x53be2c)));
    const Float y0 = fp::mul(Float(arena.floatAt(corner0 + 4)), scaleY);
    arena.setFloat(corner0, float(x0));
    arena.setFloat(corner0 + 4, float(y0));

    const Float x1 = fp::mul(Float(arena.floatAt(corner1)), scaleX);
    const Float y1 = fp::mul(Float(arena.floatAt(corner1 + 4)), scaleY);
    arena.setFloat(corner1, float(x1));
    arena.setFloat(corner1 + 4, float(y1));

    const Float x2 = fp::mul(Float(arena.floatAt(corner2)), scaleX);
    const Float y2 = fp::mul(Float(arena.floatAt(corner2 + 4)), scaleY);
    arena.setFloat(corner2, float(x2));
    arena.setFloat(corner2 + 4, float(y2));

    const Float x3 = fp::mul(scaleX, Float(arena.floatAt(corner3)));
    const Float y3 = fp::mul(scaleY, Float(arena.floatAt(corner3 + 4)));
    arena.setFloat(corner3, float(x3));
    arena.setFloat(corner3 + 4, float(y3));
}

/* 0x43bcb0: always 1, what the loading screen asks. */
nfs::u32 frontend::gamesession::loadingScreenFlag(App*)
{
    return 1;
}

/* 0x459410: the frame of a menu's item (eax), in the colour edx: its place and size. */
nfs::u32 frontend::gamesession::itemFrame(App* app, u32 item, u32 colour)
{
    Arena arena(app);
    const u32 height = arena.dword(item + 0x64), width = arena.dword(item + 0x60);
    const u32 y = u32(upperWord(arena, item + 6)), x = u32(upperWord(arena, item + 4));
    return graphics::flatRectangle(app, x, y, width, height, colour);
}

/* 0x475b10: the 3D font at 0x679010 let go. */
nfs::u32 frontend::gamesession::freeLoadedBlock(App* app)
{
    Arena arena(app);
    constexpr u32 kBlock = 0x679010;
    const u32 block = arena.dword(kBlock);
    if (block == 0)
        return 0;
    const u32 result = ea::purgeBlock(app, block);
    arena.setDword(kBlock, 0);
    return result;
}

/* 0x4a3390: the game's start, and 0x4bc980 handed what it returned. */
void frontend::gamesession::gameStart(App* app)
{
    Arena arena(app);
    gameInit(app);
    raceloop::drawStart(app);
}

/* 0x4a33a0: its end. */
void frontend::gamesession::gameEnd(App* app)
{
    Arena arena(app);
    raceloop::drawEnd(app);
    graphics::gameEnded(app);
}

/* 0x4a33b0: what a race's loop does each time it goes round. */
void frontend::gamesession::raceRestart(App* app)
{
    Arena arena(app);
    raceloop::replayStart(app);
    frontend::simcameras::raceRestart(app);
    track::startTrackViews(arena.app());
    carstate::camerasSetUp(arena.app());
    port::sourcesResetOf(app);
}

/* 0x4a6f70: nothing, called as the game ends. */
void frontend::gamesession::nothingToEnd(App*)
{
}

}
