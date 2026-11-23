#ifndef NFS3HP_NATIVE_RACESTART_H
#define NFS3HP_NATIVE_RACESTART_H

#include "native_arena.h"

/* native_racestart.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace racestart
{

// The game's 0x429100: the car put back on the road when the player asks; the value its code ends with
// (read by native_collide.cpp's controls).
void resetCarOf(nfs::App* app, nfs::u32 car);
// The game's 0x429b40: what wheel `wheel` (0 to 3) of the car is on.
nfs::u32 wheelSurfaceOf(nfs::App* app, nfs::u32 car,
                                         nfs::u32 wheel);
// The game's 0x42b900: the car's frame of race state between the physics'.
void updateCarOf(nfs::App* app, nfs::u32 car);
// The game's 0x42bb80: the start's grid, from the track's start.dat or worked out.
void loadStartGridOf(nfs::App* app);
// The game's 0x42bcb0: the car put on its grid place (`number` its handling's), its race state the start's.
void placeOnGridOf(nfs::App* app, nfs::u32 car, nfs::u32 number);

// The game's 0x42bc70 on host pointers: grid place `place`, its slice to [slice] and its place to the three
// words at `where`.
namespace host
{
void gridPlaceOf(nfs::App* app, nfs::u32 place, nfs::u32* slice, nfs::u32* where);
}  // namespace host

// The game's 0x4294c0: the car's slice to be put back on and the frames since, cleared (eax: the car).
void clearRespawnOf(nfs::App* app, nfs::u32 car);
// The game's 0x4296c0: the car's little shake started.
void startIdleShakeOf(nfs::App* app, nfs::u32 car);
}  // namespace racestart

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
