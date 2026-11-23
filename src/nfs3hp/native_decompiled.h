#ifndef NFS3HP_NATIVE_DECOMPILED_H
#define NFS3HP_NATIVE_DECOMPILED_H

#include "native_arena.h"

/* native_decompiled.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace decompiled
{

// The game's 0x49d640: the sun's lighting back to the game's defaults.
void sunLightingReset(nfs::App* app);
// The game's 0x418840: the effects and engine volumes handed between the settings and the race;
// what its code leaves in eax.
nfs::u32 swapRaceVolumes(nfs::App* app);
// The game's 0x42c590: the race's handling tunings set to the game's own; what its code leaves in eax.
nfs::u32 resetHandlingTunings(nfs::App* app);

}  // namespace decompiled
}  // namespace nfs3hp

#endif
