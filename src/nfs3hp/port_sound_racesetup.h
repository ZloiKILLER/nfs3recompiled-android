#ifndef NFS3HP_PORT_SOUND_RACESETUP_H
#define NFS3HP_PORT_SOUND_RACESETUP_H

#include "native_arena.h"
#include "port.h"

/* port_sound_racesetup.cpp's typed cores that the menus call as C++. */
namespace nfs3hp
{
namespace port
{

// The game's 0x4136e0: the race's first bank loaded into slot 0: its handle.
void raceBankLoadOf(App* app);
// The game's 0x4129c0: the race's sound set up (the slots emptied, the engines started, the speech reset, the cars'
// sounds' state cleared, the master volume set).
Result raceSoundInitOf(App* app);
// The game's 0x412b50: the race's sound ended (the master volume faded out, everything stopped and freed, the
// music stopped, the menus' volumes back): the music's setting kept.
int32_t raceSoundEndOf(App* app);
// The port's: what a stopped load had of the race's sound let go of: the banks removed and their copies freed, the
// speech's script freed.
void raceSoundLoadStopped(App* app);

}  // namespace port
}  // namespace nfs3hp

#endif
