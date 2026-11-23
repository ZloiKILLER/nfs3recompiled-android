#ifndef NFS3HP_NATIVE_LOAD_TRACK_H
#define NFS3HP_NATIVE_LOAD_TRACK_H

#include "native_arena.h"

/* native_load_track.cpp's typed functions that other files call as C++.  A std::optional result is
 * always engaged and a bool one always true. */
namespace nfs3hp
{
namespace load
{

/* What packCache leaves: the buffer (or 0), and what its code leaves in edx, which no caller
 * reads: where the writing stopped (writeBig's file), the buffer's size, the header's size or
 * the size's place. */
struct Packed
{
    nfs::u32 buffer, left;
};

// The game's 0x40e000: the opponents' speeds loaded; the second half's index, or 0.
nfs::u32 loadSpeeds(nfs::App* app);
// The game's 0x40f230: the track's cameras cleared.
void clearCameras(nfs::App* app);
// The game's 0x40f280: the track's cameras loaded, their files' path starting `path`; how many.
nfs::u32 loadCameras(nfs::App* app, nfs::u32 path);
// The game's 0x418fe0: the node of the file named `name` in the cache, or 0.
nfs::u32 findCached(nfs::App* app, nfs::u32 cache, nfs::u32 name);
// The game's 0x419460: the cache written as a BIGF archive into a block of its own, its size to
// [sizeTo].
Packed packCache(nfs::App* app, nfs::u32 cache, nfs::u32 sizeTo);
// packCache's buffer (or 0).
inline nfs::u32 packedCache(nfs::App* app, nfs::u32 cache, nfs::u32 sizeTo)
{
    return packCache(app, cache, sizeTo).buffer;
}
// The game's 0x4195f0: a cache made of the BIGF archive at `data`, or 0.
nfs::u32 openCache(nfs::App* app, nfs::u32 data);
// The game's 0x41d8a0: the path of the track's file named by its end `end`.
nfs::u32 trackFile(nfs::App* app, nfs::u32 end);
// The game's 0x477ac0: the ghost written to the stream `stream` at `offset`.
void writeGhostTo(nfs::App* app, nfs::u32 stream, nfs::u32 offset);
// The game's 0x477b00: the ghost read from the handle `handle`.
void readGhostFrom(nfs::App* app, nfs::u32 handle);

// The game's 0x41dbc0: the track's textures loaded.
void trackTexturesLoaded(nfs::App* app);
// The game's 0x477a90: the race's ghost saved.
void ghostSaved(nfs::App* app);
// The game's 0x478340: the horizon of the track `track` read.
void horizonRead(nfs::App* app, nfs::u32 track);
// The game's 0x4dcd20: the weather's shapes loaded.
void weatherLoaded(nfs::App* app);

}  // namespace load
}  // namespace nfs3hp

#endif
