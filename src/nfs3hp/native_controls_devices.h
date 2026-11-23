#ifndef NFS3HP_NATIVE_CONTROLS_DEVICES_H
#define NFS3HP_NATIVE_CONTROLS_DEVICES_H

#include "native_arena.h"

/* native_controls_devices.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace controls
{

// The game's 0x4904d0: the players' control sets in `mode`: the two players' on one screen in mode
// 1, else the one player's.
nfs::u32 playersSets(nfs::u32 mode);
// playersSets as a call of a core, the application first.
inline nfs::u32 controlSets(nfs::App*, nfs::u32 mode)
{
    return playersSets(mode);
}
// The game's 0x4904f0: every player's controls in `mode` as they start: whether it stopped at the
// keyboard's in mode 1.
bool startingSets(nfs::App* app, nfs::u32 mode);
// startingSets for a caller that reads what the game's code leaves in eax: the players' count, or
// where it stopped at the keyboard's, as the keyboard's copy left it.
inline nfs::u32 defaultSets(nfs::App* app, nfs::u32 mode)
{
    startingSets(app, mode);
    return nfs::u32(mode == 1 ? 2 : 1);  // (at the keyboard's, the game leaves its copy's eax: read by none)
}

// The keyboard's default control sets as the game restores them (nfs3.exe 0x490430): word `i` of the one
// player's 13 and then the two players' 26.
nfs::u32 keyboardDefault(nfs::u32 i);

}  // namespace controls

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
