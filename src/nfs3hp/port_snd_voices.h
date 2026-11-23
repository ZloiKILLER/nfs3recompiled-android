#ifndef NFS3HP_PORT_SND_VOICES_H
#define NFS3HP_PORT_SND_VOICES_H

#include "native_arena.h"
#include "port.h"

/* port_snd_voices.cpp's typed cores that the menus call as C++; declared in port_snd.h as well, which holds the
 * game's addresses this one may not. */
namespace nfs3hp
{
namespace port
{

// The game's 0x4e9420 (SNDautovol): the sound of `handle` to volume `target` over `ticks`: 0, -8 for no such sound,
// -10 before SNDinit.
int32_t fadeSound(App* app, u32 handle, int32_t ticks, int32_t target);
// The game's 0x4e95fc (SNDvol): the sound of `handle` at volume `volume` (0..127).
int32_t setVolume(App* app, u32 handle, int32_t volume);
// The game's 0x4e8fd0 (SNDstatus): 0 while the sound of `handle` plays, 1 when it no longer does, -10 before
// SNDinit.
int32_t soundStatus(App* app, u32 handle);
// The game's 0x4e9010 (SNDstopall): every sound stopped.
int32_t stopAllSounds(App* app);
// The game's 0x4e97e4 (SNDpitchbend): the sound of `handle` bent by `bend` (0..127; the registers its
// error text reads 0).
int32_t setBend(App* app, u32 handle, int32_t bend);
// The game's 0x4e9950 (SNDpan): the sound of `handle` panned to `pan` (0..127): 0, -8 for no such
// sound, -10 before SNDinit.
int32_t panSound(App* app, u32 handle, int32_t pan);

}  // namespace port

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
