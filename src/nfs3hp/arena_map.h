#ifndef NFS3HP_ARENA_MAP_H
#define NFS3HP_ARENA_MAP_H

namespace nfs3hp
{

/* NFS_ARENA_MAP=1 (debug mode, Traces: arena_map): every block of the game's memory noted with who took
 * it, and three snapshots of the whole arena in a race (logs/arena-*.bin) for tools/arena_map.py -- the
 * data map for moving the game's memory out of the arena.  Call after startReplayTrace. */
void startArenaMap();

}  // namespace nfs3hp

#endif
