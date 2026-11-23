#ifndef NFS3HP_NATIVE_CONTROLS_RACE_H
#define NFS3HP_NATIVE_CONTROLS_RACE_H

#include "native_arena.h"

/* native_controls_race.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace controls
{

// The game's 0x471270: the jolt of `car` hit, the blow's place (three floats, their bits) and its
// strength (a float's bits).
void crashWith(nfs::App* app, nfs::u32 car, nfs::u32 x, nfs::u32 y, nfs::u32 z,
               nfs::u32 strength);
// The game's 0x471440: the jolt of `car` bumped, from the right for `side` above 0, softer for
// `softness` 0 and 2.
void bump(nfs::App* app, nfs::u32 car, nfs::u32 side, nfs::u32 softness);
// The game's 0x4714f0: the kick of `car`'s gear changed.
void gearKick(nfs::App* app, nfs::u32 car);
// The game's 0x471dc0: whether `car` is the one the race's forces are played from.
bool forceCar(nfs::App* app, nfs::u32 car);
// The game's 0x471e10: a frame of the race's forces.
bool forcesFrame(nfs::App* app);
// The game's 0x471fb0: every force-feedback device's actuators off, if a race has a force
// controller.
void actuatorsOff(nfs::App* app);
// The game's 0x472b60: the controllers found compared with config.dat's, the effects made, the menus
// told.
bool loadDevices(nfs::App* app);

// The game's 0x470f40, 0x470f80 and 0x470fc0: every force effect stopped, if a race has a force controller;
void forcesStopped(nfs::App* app);
// The game's 0x471000: the forces stopped, or a Microsoft device's actuators on.
void forcesStoppedOrActuatorsOn(nfs::App* app);
// The game's 0x471070: the forces stopped, or a Microsoft device's actuators off.
void forcesStoppedOrActuatorsOff(nfs::App* app);
// The game's 0x4710f0: the car the force controller's player drives found.
void forceCarFound(nfs::App* app);
// The game's 0x4711e0: the race's forces started.
void raceForcesStarted(nfs::App* app);

}  // namespace controls
}  // namespace nfs3hp

#endif
