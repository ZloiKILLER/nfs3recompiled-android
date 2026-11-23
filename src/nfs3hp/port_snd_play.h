#ifndef NFS3HP_PORT_SND_PLAY_H
#define NFS3HP_PORT_SND_PLAY_H

#include "native_arena.h"
#include "port.h"

/* port_snd_play.cpp's typed core that the menus call as C++; declared in port_snd.h as well. */
namespace nfs3hp
{
namespace port
{

// The game's 0x4e8c1c: SNDbankremove of bank `bank`.
int32_t removeEveryBank(App* app, int32_t bank);

}  // namespace port

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
