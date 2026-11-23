#ifndef NFS3HP_NATIVE_MIX_H
#define NFS3HP_NATIVE_MIX_H

#include "native_arena.h"

/* native_mix.cpp's typed functions that the mixer's rewrites call as C++. */
namespace nfs3hp
{
namespace mix
{

/* An interpolation's words, in the order the caller pushes them: the frames, the source, the output, where the
 * whole position's dword and the fraction's are, the step's whole and its fraction. */
struct Interpolate
{
    nfs::u32 count, source, target, wholeAt, fractionAt, stepWhole, stepFraction;
};

// The game's 0x5270f0, 0x527170, 0x527210 and 0x527290: 8-bit mono, 8-bit stereo, 16-bit mono and 16-bit
// stereo frames interpolated; both positions written back, the fraction's into the caller's `*fraction` (read
// from there first; a.fractionAt not read).
void interpolatedMono8With(nfs::App* app, const Interpolate& a, nfs::u32* fraction);
void interpolatedStereo8With(nfs::App* app, const Interpolate& a, nfs::u32* fraction);
void interpolatedMono16With(nfs::App* app, const Interpolate& a, nfs::u32* fraction);
void interpolatedStereo16With(nfs::App* app, const Interpolate& a, nfs::u32* fraction);
// The game's 0x52d1a0 and 0x52d250: the XA decoder's state at `state` decoded, mono and stereo.
void xaMonoDecoded(nfs::App* app, nfs::u32 state);
void xaStereoDecoded(nfs::App* app, nfs::u32 state);
// The game's 0x5209a0 (cdecl, eax as it came): `dwords` dwords at `target` cleared.
void accumulatorCleared(nfs::App* app, nfs::u32 target, nfs::s32 dwords);
// The game's 0x51f5dd and 0x51f6c7: a block of `count` 8-bit mono (stereo) frames at `source` added, at the volumes
// at `volumes`, into the accumulator at `target`.
void mono8Added(nfs::App* app, nfs::u32 volumes, nfs::u32 count, nfs::u32 source, nfs::u32 target);
void stereo8Added(nfs::App* app, nfs::u32 volumes, nfs::u32 count, nfs::u32 source, nfs::u32 target);
// The game's 0x520830, 0x520870 and 0x520a10: the accumulator's `frames` frames at `source` into the output at
// `target`, as 8-bit mono, 8-bit stereo and 16-bit mono.
void mono8Output(nfs::App* app, nfs::u32 frames, nfs::u32 source, nfs::u32 target);
void stereo8Output(nfs::App* app, nfs::u32 frames, nfs::u32 source, nfs::u32 target);
void mono16Output(nfs::App* app, nfs::u32 frames, nfs::u32 source, nfs::u32 target);
// The game's 0x5033e5 (eax `to`, edx `from`, ebx `bytes`) and 0x5033e4 (eax `from`, edx `to`): the memmove's forward
// copy of `bytes` from `from` to `to`; the eax it leaves, `to` past them.
nfs::u32 copiedForward(nfs::App* app, nfs::u32 to, nfs::u32 from, nfs::u32 bytes);

}  // namespace mix

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
