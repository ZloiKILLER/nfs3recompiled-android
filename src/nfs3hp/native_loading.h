#ifndef NFS3HP_NATIVE_LOADING_H
#define NFS3HP_NATIVE_LOADING_H

#include "native_arena.h"

/* native_loading.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace loader
{

// The game's 0x49cfa0: the FCE model in memory at `fce` turned into the game's polygon records; the FCE.
nfs::u32 fceModelReady(nfs::App* app, nfs::u32 fce);
// The game's 0x5102a4: EA's RefPack data at `data` unpacked to `to` (`whole` 0: nothing unpacked); the
// unpacked size, as the code leaves it in eax.
nfs::u32 refpackUnpacked(nfs::App* app, nfs::u32 data, nfs::u32 to, nfs::u32 whole);
// The game's 0x419c20: the track's .frd read into its blocks.
void frdLoaded(nfs::App* app);

}  // namespace loader

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
