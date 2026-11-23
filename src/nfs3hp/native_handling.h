#ifndef NFS3HP_NATIVE_HANDLING_H
#define NFS3HP_NATIVE_HANDLING_H

#include "native_arena.h"

/* native_handling.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace handling
{

// How an axle's tyres ended: gripping or sliding.
enum class AxleEnd { Stopped, Gripped, Slid };

// The game's 0x4aca4f: the forces of car's axle at `axle` (its record).
AxleEnd axleTyres(nfs::App* app, nfs::u32 car, nfs::u32 axle);
// axleTyres for a caller that asks only whether the forces were set (always).
inline bool axleForcesSet(nfs::App* app, nfs::u32 car, nfs::u32 axle)
{
    return axleTyres(app, car, axle) != AxleEnd::Stopped;
}
// The game's 0x4aa8e7: car settled when it is all but stopped and upright; the value is 0.
nfs::u32 settleCar(nfs::App* app, nfs::u32 car);
// The game's 0x4a78d6: car's handling made for the race from its player's setup; always true.
void tuneHandling(nfs::App* app, nfs::u32 car);
// The game's 0x4a8bb9: the automatic gearbox's choice for car (0 for no change, else the gear).
nfs::u32 gearChoice(nfs::App* app, nfs::u32 car);
// The game's 0x4aa4f4: car's speeds along its axes, its clutch, throttle and slip cleared; always true.
void matchToSpeed(nfs::App* app, nfs::u32 car);
// The game's 0x4aa79f: car's drive put back (gear, forces, speeds along the axes cleared).
void resetDrive(nfs::App* app, nfs::u32 car);

}  // namespace handling

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
