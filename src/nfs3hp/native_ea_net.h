#ifndef NFS3HP_NATIVE_EA_NET_H
#define NFS3HP_NATIVE_EA_NET_H

#include "native_arena.h"

#include <type_traits>

/* native_ea_net.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace ea
{

// The game's 0x4a60e0: a packet of `length` bytes at `packet` sent to the connection `connection`,
// or with 0 to all; its result.
nfs::u32 sendPacketTo(nfs::App* app, nfs::u32 connection,
                                     const nfs::u8* packet, nfs::u32 length);
// sendPacketTo for a caller whose packet is the game's data at `packet`.
inline nfs::u32 packetSent(nfs::App* app, nfs::u32 connection,
                                          nfs::u32 packet, nfs::u32 length)
{
    return sendPacketTo(app, connection, &app->getMemory<nfs::u8>(packet), length);
}
// The same, named for the callers that read the result.
inline nfs::u32 packetAnswer(nfs::App* app, nfs::u32 connection,
                                            nfs::u32 packet, nfs::u32 length)
{
    return packetSent(app, connection, packet, length);
}
namespace host
{
// packetSent for a caller whose packet is its own (a local): the bytes at `packet`.
inline nfs::u32 packetSent(nfs::App* app, nfs::u32 connection,
                                          const void* packet, nfs::u32 length)
{
    return sendPacketTo(app, connection, static_cast<const nfs::u8*>(packet), length);
}
inline nfs::u32 packetAnswer(nfs::App* app, nfs::u32 connection,
                                            const void* packet, nfs::u32 length)
{
    return packetSent(app, connection, packet, length);
}
}  // namespace host
// The game's 0x4a6650: the number of the machine whose connection is `connection`, or -1.
nfs::u32 machineOf(nfs::App* app, nfs::u32 connection);
// The game's 0x510110: EA's runs unpacked from `source` to `to`: the length unpacked.
nfs::u32 unpackRuns(nfs::App* app, nfs::u32 source, nfs::u32 to);
// The game's 0x510760: EA's DXT1 image unpacked from `source` to `to`, the blocks too for
// `blocksToo` not 0: the length.
nfs::u32 unpackDxt(nfs::App* app, nfs::u32 source, nfs::u32 to, nfs::u32 blocksToo);
// The game's 0x510870: EA's byte pairs unpacked from `source` to `to`: the length.
nfs::u32 unpackPairs(nfs::App* app, nfs::u32 source, nfs::u32 to);
// The game's 0x50ed50 (its one caller has the tables read): EA's Huffman with runs unpacked
// from `source` to `to`: the length unpacked.
nfs::u32 unpackHuffman(nfs::App* app, nfs::u32 source, nfs::u32 to);
// The game's 0x49f1c0: the index of the session `id` in the sessions' table, or -1.
nfs::u32 sessionIndexOf(nfs::App* app, nfs::u32 id);
// The game's 0x49ecb0: the connection `connection` dropped: its result.
nfs::u32 connectionDropped(nfs::App* app, nfs::u32 connection);
// The game's 0x49ecf0: the machine `machine` announced gone to the others: its result.
nfs::u32 machineLeftAnnounced(nfs::App* app, nfs::u32 machine);
// The game's 0x4a6390: the network's state made anew, the second lost flag cleared too for
// `alsoLostToo` not 0: what the last clearing leaves.
nfs::u32 networkReset(nfs::App* app, nfs::u32 alsoLostToo);
// The game's 0x4a65e0: the network closed: its result.
nfs::u32 networkClosed(nfs::App* app);
// The game's 0x4a6690: the machine of the player `player` (its low 16 bits).
nfs::u32 machineOfPlayerNumber(nfs::App* app, nfs::u32 player);
// The game's 0x4f4c50: NET's trace of the call named `name`: its result.
nfs::u32 netCallTraced(nfs::App* app, nfs::u32 name);
// The game's 0x4f5280: the connections restored, if some are being
void connectionsRestored(nfs::App* app);
// The game's 0x50dc20: the element `element` unlinked from the queue `queue`: its result.
nfs::u32 queueUnlinked(nfs::App* app, nfs::u32 queue, nfs::u32 element);
// The game's 0x50dde0: the queue `queue`'s lock freed: its result.
nfs::u32 queueLockFreed(nfs::App* app, nfs::u32 queue);
// The game's 0x50e1d0: how many elements the queue `queue` holds.
nfs::u32 queueLengthOf(nfs::App* app, nfs::u32 queue);
// The game's 0x49eed0: the network game ended, if it is under way
void networkGameEnded(nfs::App* app);
// The game's 0x4f4f50, NET_shutgame: the NET object `net`'s game shut, `how` handed to its function.
nfs::u32 netGameShut(nfs::App* app, nfs::u32 net, nfs::u32 how);
// The game's 0x4f4f90, NET_endgame: the NET object `net`'s game ended.
nfs::u32 netGameEnded(nfs::App* app, nfs::u32 net);
// The game's 0x4f5040: the NET object `net`'s check asked with its game, `player` and `third`, which the check's function reads.
nfs::u32 netPlayerChecked(nfs::App* app, nfs::u32 net,
                                           nfs::u32 player, nfs::u32 third);
// The game's 0x50e150, qremove: the element taken out of the queue; 1 if it was there, `forNone`
// (the caller's own value) asked for none.
nfs::u32 queueRemoved(nfs::App* app, nfs::u32 queue,
                                       nfs::u32 element, nfs::u32 forNone);
// The game's 0x50e220, qposition: the element's index in the queue, or -1.
nfs::u32 queuePositionOf(nfs::App* app, nfs::u32 queue,
                                          nfs::u32 element);
// The game's 0x50e470, qfindindex: the queue's element `index`, or 0.
nfs::u32 queueElementAt(nfs::App* app, nfs::u32 queue,
                                         nfs::u32 index);

}  // namespace ea

}  // namespace nfs3hp

#endif
