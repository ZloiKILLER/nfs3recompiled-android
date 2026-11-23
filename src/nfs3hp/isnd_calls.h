#ifndef NFS3HP_ISND_CALLS_H
#define NFS3HP_ISND_CALLS_H

#include "isnd.h"
#include "port.h"

#include <SDL3/SDL.h>

#include <cstddef>
#include <optional>
#include <type_traits>

/* The calls between the game and its sound driver through the pointers each
 * keeps -- the game's to eacsnd's exports (isnd.h, kDirect*), eacsnd's to the
 * game's functions setfunctions handed it (isnd.h, kFunction*) -- as C++
 * calls of the port's own functions:
 *
 *     arena::sound<isnd::kDirectVol, &port::eacsnd::volume>(app, buffer, volume)
 *
 * The words are what the caller pushes, in its order: the callee's typed
 * function's parameters.  What the callee gives back. */
namespace nfs3hp
{

/* The four of the game's functions eacsnd calls (native_game.cpp): the
 * natives where the game's code was, each as C++ -- its words as its
 * parameters, its result. */
nfs::u32 acquireSoundDataOf(nfs::App* app, nfs::u32 buffer,
                                             nfs::u32 frames);
nfs::u32 stopSoundBufferOf(nfs::App* app, nfs::u32 buffer);
nfs::u32 acquireSoundBufferPositionOf(nfs::App* app, nfs::u32 first,
                                                       nfs::u32 second, nfs::u32 position);
nfs::u32 tickSoundOf(nfs::App* app);

namespace port
{

/* eacsnd's 14 exports the game keeps pointers to, as C++
 * (native_sound.cpp: caps, start, stop, serve; port_snd_isnd.cpp: the rest):
 * each one's words as its parameters, in their order (isnd.h), and its result
 * -- what eacsnd gives back.
 *
 * A way the port has not -- eacsnd with DirectSound -- asserts and
 * gives -1, as the exports do. */
namespace eacsnd
{

u32 caps(App* app, u32 window);
u32 start(App* app, u32 caps, u32 window);
u32 stop(App* app);
/* Recording: none to start, nothing to hand over or stop. */
u32 recordStart(App* app, u32, u32, u32, u32);
u32 recordPacket(App* app, u32);
u32 recordStop(App* app);
u32 serve(App* app);
u32 create3d(App* app, u32 channels, u32 format, u32 rate, u32 length, u32 loopStart,
               u32 loopEnd, u32 data);
u32 remove3d(App* app, u32 slot);
/* `strayBuffer` the caller's stale pointer: the record eacsnd's way out of a failure clears. */
u32 play3d(App* app, u32 strayBuffer, u32 slot, u32 buffer, u32 looping, u32 rate,
                            u32 volume, u32 positionA, u32 positionB);
u32 position(App* app, u32 buffer, u32 positionA, u32 positionB);
u32 volume(App* app, u32 buffer, u32 volume);
u32 rate(App* app, u32 buffer, u32 rate);
u32 stopBuffer(App* app, u32 buffer);

}  // namespace eacsnd
}  // namespace port

namespace arena
{

/* Each pointer's callee: its typed function and its words.  eacsnd's pointers
 * to the game's functions hold what iSNDdirectsetfunctions was handed,
 * iSNDloaddll's natives (native_game.cpp's kSoundLambdas,
 * port::eacsndKeepFunctions the only writer).  The game's pointers to
 * eacsnd's exports hold a nonzero flag iSNDloaddll sets.  Each pointer has exactly one callee, so it is
 * called directly; the pointer is only the flag that eacsnd has been loaded. */
template <nfs::u32 Slot>
struct SoundCallee;

#define NFS3HP_SOUND_CALLEE(slot, typed, words)                          \
    template <>                                                          \
    struct SoundCallee<isnd::slot>                                       \
    {                                                                    \
        static constexpr auto function = &typed;                         \
        static constexpr std::size_t count = words;                      \
    }

NFS3HP_SOUND_CALLEE(kDirectCaps, port::eacsnd::caps, 1);
NFS3HP_SOUND_CALLEE(kDirectStart, port::eacsnd::start, 2);
NFS3HP_SOUND_CALLEE(kDirectStop, port::eacsnd::stop, 0);
NFS3HP_SOUND_CALLEE(kDirectRecordStart, port::eacsnd::recordStart, 4);
NFS3HP_SOUND_CALLEE(kDirectRecordPacket, port::eacsnd::recordPacket, 1);
NFS3HP_SOUND_CALLEE(kDirectRecordStop, port::eacsnd::recordStop, 0);
NFS3HP_SOUND_CALLEE(kDirectServe, port::eacsnd::serve, 0);
NFS3HP_SOUND_CALLEE(kDirectCreate3dBuf, port::eacsnd::create3d, 7);
NFS3HP_SOUND_CALLEE(kDirectRemoveBuf, port::eacsnd::remove3d, 1);
NFS3HP_SOUND_CALLEE(kDirectPlay3d, port::eacsnd::play3d, 7);
NFS3HP_SOUND_CALLEE(kDirectPos3d, port::eacsnd::position, 3);
NFS3HP_SOUND_CALLEE(kDirectVol, port::eacsnd::volume, 2);
NFS3HP_SOUND_CALLEE(kDirectRate, port::eacsnd::rate, 2);
NFS3HP_SOUND_CALLEE(kDirectStopBuf, port::eacsnd::stopBuffer, 1);
// eacsnd's pointers to the game's functions.
NFS3HP_SOUND_CALLEE(kFunctionMix, acquireSoundDataOf, 2);
NFS3HP_SOUND_CALLEE(kFunctionStopBuffer, stopSoundBufferOf, 1);
NFS3HP_SOUND_CALLEE(kFunctionBufferPosition, acquireSoundBufferPositionOf, 3);
NFS3HP_SOUND_CALLEE(kFunctionTick, tickSoundOf, 0);

#undef NFS3HP_SOUND_CALLEE

/* Whether eacsnd is loaded as far as the pointer at Slot goes: it is set. */
template <nfs::u32 Slot>
inline bool soundLeads(nfs::App* app)
{
    return at(app, Slot) != 0;
}

/* What a call with the pointer unset gives: an export's failure, or 0 for the
 * game's functions. */
template <nfs::u32 Slot>
constexpr nfs::u32 soundUnknown()
{
    return Slot >= isnd::kDirectCaps && Slot <= isnd::kDirectStopBuf ? isnd::kFailure : 0;
}

/* The callee at Slot with `words`: its typed function. */
template <nfs::u32 Slot, auto Fn, typename... W>
inline nfs::u32 sound(nfs::App* app, W... words)
{
    static_assert(Fn == SoundCallee<Slot>::function, "the callee the pointer is to");
    static_assert(sizeof...(W) == SoundCallee<Slot>::count, "every word the callee takes");
    static_assert(isnd::exportAt(Slot).eacsnd == 0 || 4 * sizeof...(W) == isnd::exportAt(Slot).bytes,
                  "every word the export takes");
    if (!soundLeads<Slot>(app))
        return soundUnknown<Slot>();
    return nfs::u32(Fn(app, nfs::u32(words)...));
}

/* sound for eacsnd's play3d, whose way out of a failure clears the record at
 * a stray pointer: `strayBuffer`, what the caller's code leaves there. */
inline nfs::u32 soundPlay3d(nfs::App* app, nfs::u32 strayBuffer, nfs::u32 slot,
                            nfs::u32 buffer, nfs::u32 looping, nfs::u32 rate, nfs::u32 volume, nfs::u32 positionA,
                            nfs::u32 positionB)
{
    if (!soundLeads<isnd::kDirectPlay3d>(app))
        return soundUnknown<isnd::kDirectPlay3d>();
    return port::eacsnd::play3d(app, strayBuffer, slot, buffer, looping, rate, volume, positionA, positionB);
}

}  // namespace arena
}  // namespace nfs3hp

#endif
