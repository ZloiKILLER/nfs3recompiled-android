#ifndef NFS3HP_NATIVE_CONTROLS_QUEUE_H
#define NFS3HP_NATIVE_CONTROLS_QUEUE_H

#include "native_arena.h"

/* native_controls_queue.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace controls
{

// The game's 0x48f6e0: choice `choice` of `count` stepped by the first player's buttons.
nfs::u8 stepChoice(nfs::App* app, nfs::u8 choice, nfs::u32 count);
// The game's 0x48f710: choice `choice` of three stepped by the first player's buttons.
nfs::u8 stepChoiceOfThree(nfs::App* app, nfs::u8 choice);
// The game's 0x4c60c0: this machine's four bytes at `actions` in a race over the network, queued and
// sent; eax as the code leaves it.
nfs::u32 sendInput(nfs::App* app, nfs::u32 actions);
// The game's 0x4c6530: player's four bytes at `actions` queued for its next frame: 1 if they were,
// else 0.
nfs::u32 queuePlayerInput(nfs::App* app, nfs::u32 player, nfs::u32 actions);
// The game's 0x4c6080 (a network packet's handler): the packet at `packet`, `length` bytes, but its
// first (its type) appended to the packet being built: the bytes appended (eax and edx as the code
// leaves them; ebx it leaves the packet's start).
nfs::u32 packetAppended(nfs::App* app, nfs::u32 packet, nfs::u32 length);
// The game's 0x4c61e0 (a network packet's handler): the input's packet at `packet` from machine
// `machine` queued: eax as the code leaves it (`machine` while packets are not taken).
nfs::u32 inputReceived(nfs::App* app, nfs::u32 machine, nfs::u32 packet);

// The game's 0x48f6a0: player's frame of the race's controls taken; eax as the code leaves it.
nfs::u32 carControlsTaken(nfs::App* app, nfs::u32 player);
// The game's 0x48f7b0: whether function key `key` is held (`edge` 0) or was pressed this frame (`edge` nonzero).
nfs::u32 functionKeyHeld(nfs::App* app, nfs::u32 key, nfs::u32 edge);
// The game's 0x48f820: function key `key` held; eax as the code leaves it.
nfs::u32 functionKeyHeldDown(nfs::App* app, nfs::u32 key);
// The game's 0x48f8d0: whether key `key` is down (`edge` 0) or was pressed this frame (`edge` nonzero).
nfs::u32 keyDownNow(nfs::App* app, nfs::u32 key, nfs::u32 edge);
// The game's 0x4c67a0: frame `frame` taken from the queue.
void queuedFrameTaken(nfs::App* app, nfs::u32 frame);
// The game's 0x4c6840: player's taken controls copied to the caller's four bytes at `to`; the bytes copied.
nfs::u32 controlsCopied(nfs::App* app, nfs::u32 player, nfs::u8* to);
// The game's 0x4c6970: the frame the players meet at.
nfs::u32 framesMet(nfs::App* app);
// The game's 0x4c69a0: how many frames were taken from the queue.
nfs::u32 framesTakenCount(nfs::App* app);
// The game's 0x4c6a40: the queue's delays set; eax as the code leaves it.
nfs::u32 queueDelaysSet(nfs::App* app);

}  // namespace controls
}  // namespace nfs3hp

#endif
