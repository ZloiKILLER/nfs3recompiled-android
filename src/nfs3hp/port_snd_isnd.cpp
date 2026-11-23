#include "isnd_calls.h"
#include "port_snd.h"

#include <lib/app.h>
#include <game_types.h>

#include <SDL3/SDL.h>

#include <optional>

/* eacsnd's twelve exports native_sound.cpp leaves: the version, the game's
 * functions, recording, and the 3D buffers -- with eacsnd's own data in arena
 * memory as the one copy.  Rewritten (port.h says how): each is here as C++
 * with arguments and a result (nfs3hp::port), as the typed export native code
 * calls through the game's pointer to it (port::eacsnd, isnd_calls.h).
 *
 * Each does what eacsnd's code does on the port: the same memory written in
 * the same order, the game's functions called with the same arguments, the
 * same result.  play3d's way out of a failure clears the record at the
 * caller's stray buffer pointer, which its typed function is handed.
 *
 * eacsnd's other way, with DirectSound made (isnd::kDirectSoundMade) and 3D
 * buffers asked for (isnd::kIs3d), is not here: only eacsnd's start sets those,
 * and the port's start is native_sound.cpp's, which sets neither.  Should
 * either be set all the same, the core steps aside before it has done
 * anything (no answer), and the export fails (notNative).
 *
 * Their calls of the game's functions go through eacsnd's pointers to them,
 * arena::sound: native_game.cpp's natives, as C++. */

namespace nfs3hp
{
namespace port
{

namespace
{

using Answer = std::optional<int32_t>;  // none: eacsnd's way with DirectSound, which the port has not

#pragma pack(push, 1)
/* One of the 16 buffers playing (isnd::kBuffers): the DirectSound objects
 * its sound plays on, its position's two words, rate, looping, volume. */
struct Buffer
{
    u32 active;             // IDirectSoundBuffer*: what plays, the slot's or a duplicate of it
    u32 main;               // IDirectSoundBuffer*: the slot's
    u32 buffer3d;           // IDirectSound3DBuffer*
    uint16_t positionA;       // pos3d's second argument
    uint16_t positionB;       // its third
    uint16_t rate;
    uint8_t looping;
    uint8_t volume;
    uint8_t slot;
    uint8_t other15[3];
};

/* One of the 64 sounds made (isnd::kSlots); slot 0 is never handed out. */
struct Slot
{
    u32 id;                 // 0: free
    u32 buffer;             // IDirectSoundBuffer*
    uint8_t other8[0x14];
};
#pragma pack(pop)
static_assert(sizeof(Buffer) == isnd::kBufferBytes && sizeof(Slot) == isnd::kSlotBytes, "eacsnd's records");

constexpr Records<Buffer> kBuffers{isnd::kBuffers};
constexpr Records<Slot> kSlots{isnd::kSlots};
constexpr Var<u32> kCapsKept{isnd::kCapsKept};
constexpr Table<u32> kFunctions{isnd::kFunctionMix};   // the game's eight functions, in the order given
constexpr Var<uint8_t> kDirectSoundMade{isnd::kDirectSoundMade}, kIs3d{isnd::kIs3d};
constexpr Var<double> kPositionScale{isnd::kPositionScale};

}  // namespace

/* iSNDdllversion's: 16.3, and the card's formats to be asked again. */
u32 eacsndVersion(App* app)
{
    kCapsKept.set(app, isnd::kFailure);
    return isnd::kVersion;
}

/* iSNDdirectsetfunctions': the game's eight functions kept, in their order. */
void eacsndKeepFunctions(App* app, const u32 (&functions)[8])
{
    for (int32_t i = 0; i < 8; ++i)
        kFunctions.set(app, i, functions[i]);
}

/* iSNDdirectvol's: buffer `buffer`'s volume's byte kept. */
Answer eacsndSetVolume(App* app, u32 buffer, u32 volume)
{
    if (kDirectSoundMade(app) != 0)
        return std::nullopt;
    kBuffers(app, int32_t(buffer)).volume = uint8_t(volume);
    return int32_t(0);
}

/* iSNDdirectrate's: buffer `buffer`'s rate's word kept. */
Answer eacsndSetRate(App* app, u32 buffer, u32 rate)
{
    if (kDirectSoundMade(app) != 0)
        return std::nullopt;
    kBuffers(app, int32_t(buffer)).rate = uint16_t(rate);
    return int32_t(0);
}

/* iSNDdirectpos3d's: the game's function asked where (`a`, `b`) is, into
 * three floats, which are scaled for DirectSound in the x87's arithmetic
 * (double, a float stored) -- for nothing, with no DirectSound, but as eacsnd
 * does -- and the two words kept in buffer `buffer`'s record. */
Answer eacsndPosition(App* app, u32 buffer, u32 a, u32 b)
{
    if (kDirectSoundMade(app) != 0)
        return std::nullopt;
    // eacsnd's pointer leads to AcquireSoundBufferPositionLambda (0x4e1a0c), whose work is 0x4ffce0's: the
    // floats where it is told, here `place`.
    float place[3] = {};
    if (arena::soundLeads<isnd::kFunctionBufferPosition>(app))
    {
        bufferPositioned(app, a, b, place);
    }
    const double scale = kPositionScale(app);
    for (float& f : place)
        f = float(double(f) * scale);
    Buffer& record = kBuffers(app, int32_t(buffer));
    record.positionA = uint16_t(a);
    record.positionB = uint16_t(b);
    return int32_t(0);
}

/* iSNDdirectcreate3dbuf's: no slot -- 0 -- without both 3D buffers and
 * DirectSound. */
Answer eacsndCreate3d(App* app)
{
    if (kIs3d(app) != 0 && kDirectSoundMade(app) != 0)
        return std::nullopt;
    return int32_t(0);
}

/* iSNDdirectremovebuf's: -1 without 3D buffers; with them and no DirectSound,
 * the slot `slot` freed.  (On that way eacsnd pushes a register, which nothing reads:
 * the word is not written.) */
Answer eacsndRemove3d(App* app, u32 slot)
{
    if (kIs3d(app) == 0)
        return int32_t(int32_t(isnd::kFailure));
    if (kDirectSoundMade(app) != 0)
        return std::nullopt;
    kSlots(app, int32_t(slot)).id = 0;
    return int32_t(0);
}

/* iSNDdirectplay3d's, without 3D buffers: eacsnd jumps straight to its way
 * out of a failure, which clears a buffer record by a pointer that is only set on the way that
 * plays, so the record it clears is wherever the caller's stray pointer
 * points: `strayBuffer`.  Its two objects there, the one that plays
 * unless it is the slot's own, and the 3D one, are released first, and -1
 * returned. */
Answer eacsndPlay3d(App* app, u32 strayBuffer)
{
    if (kIs3d(app) != 0)
        return std::nullopt;
    // The port makes no DirectSound object (isnd.h), so the objects there are nothing to Release.
    Buffer& buffer = record<Buffer>(app, strayBuffer);
    buffer.main = 0;
    buffer.active = 0;
    buffer.buffer3d = 0;
    return int32_t(int32_t(isnd::kFailure));
}

/* iSNDdirectstopbuf's, with no DirectSound: buffer `index`'s record's three
 * objects forgotten, and the game told through its own function that the
 * buffer stopped. */
Answer eacsndStop(App* app, u32 index)
{
    if (kDirectSoundMade(app) != 0)
        return std::nullopt;
    Buffer& record = kBuffers(app, int32_t(index));
    record.main = 0;
    record.active = 0;
    record.buffer3d = 0;
    arena::sound<isnd::kFunctionStopBuffer, &stopSoundBufferOf>(app, index);
    return int32_t(0);
}

/* ---- The exports, typed (isnd_calls.h) ---- */

namespace eacsnd
{

namespace
{

/* eacsnd's ways with DirectSound made or 3D buffers asked for, which nothing
 * on the port takes (see the top), and of which no code is left: should one
 * be taken all the same, the export fails as eacsnd's do -- -1 -- and says so
 * once. */
u32 notNative()
{
    NFS2_ASSERT(false && "eacsnd with DirectSound: not native");
    return isnd::kFailure;
}

/* A core's answer as the export gives it, for those that call nothing. */
u32 answered(const Answer& answer)
{
    return answer ? u32(*answer) : notNative();
}

}  // namespace

u32 recordStart(App*, u32, u32, u32, u32)
{
    return isnd::kFailure;
}

u32 recordPacket(App*, u32)
{
    return 0;
}

u32 recordStop(App*)
{
    return 0;
}

u32 create3d(App* app, u32, u32, u32, u32, u32, u32, u32)
{
    return answered(eacsndCreate3d(app));
}

u32 remove3d(App* app, u32 slot)
{
    return answered(eacsndRemove3d(app, slot));
}

u32 play3d(App* app, u32 strayBuffer, u32, u32, u32, u32, u32, u32, u32)
{
    return answered(eacsndPlay3d(app, strayBuffer));
}

u32 position(App* app, u32 buffer, u32 positionA, u32 positionB)
{
    return answered(eacsndPosition(app, buffer, positionA, positionB));
}

u32 volume(App* app, u32 buffer, u32 volume)
{
    return answered(eacsndSetVolume(app, buffer, volume));
}

u32 rate(App* app, u32 buffer, u32 rate)
{
    return answered(eacsndSetRate(app, buffer, rate));
}

u32 stopBuffer(App* app, u32 buffer)
{
    return answered(eacsndStop(app, buffer));
}

}  // namespace eacsnd
}  // namespace port

}  // namespace nfs3hp
