#ifndef NFS3HP_DIAG_HOOKS_H
#define NFS3HP_DIAG_HOOKS_H

#include <lib/app.h>

/* What the game's rewritten functions tell the diagnostics, when something
 * listens (nfs3hp_main.cpp sets them as the traces ask).  Null, as they are for
 * a player, each costs a test and links nothing. */
namespace nfs3hp
{
namespace diag
{

// A car's physics stepped (physics::carPhysics), the car in `car`.
inline void (*carStepped)(nfs::App* app, nfs::u32 car) = nullptr;
// The race being taken down (graphics::takeDownRace).
inline void (*raceDown)(nfs::App* app) = nullptr;
// The menus ask once a frame whether to go straight to the last race's replay.
inline bool (*takeAutoReplay)() = nullptr;
/* A block of the game's memory handed out (taken) or given back by one of its allocators (the arena
 * map, NFS_ARENA_MAP): `kind` the allocator ('h' the C heap, 't' THRASH's, 'e' EA's classes), its
 * body's start and size, EA's name for it if it has one. */
inline void (*blockNoted)(char kind, nfs::u32 start, nfs::u32 size, const char* name, bool taken) = nullptr;

}  // namespace diag
}  // namespace nfs3hp

#endif
