#ifndef NFS3HP_NATIVE_PURSUIT_H
#define NFS3HP_NATIVE_PURSUIT_H

#include "native_arena.h"

#include <game_extended.h>

/* native_pursuit.cpp's typed functions that other files call as C++.  Each may call the
 * game's other functions as C++.  A bool result is
 * always true.  What a
 * radio message's function gives is what its code leaves in eax. */
namespace nfs3hp
{
namespace pursuit
{

// The game's 0x408b30: the target speed of the car pulled over at the roadside.
void stopAtRoadside(nfs::App* app, nfs::u32 car);
// The game's 0x408bd0: 150 frames more to the lanes' time of where the car is.
void addLaneTime(nfs::App* app, nfs::u32 car);
// The game's 0x409660: the lanes' times that have begun, 22 on each.
void growLaneTimesBy(nfs::App* app);
// The game's 0x4096b0: the score of the lane the car will take.
void scoreLaneOf(nfs::App* app, nfs::u32 car);
// The game's 0x409c00: the cop's step, by its state.
void copStepOf(nfs::App* app, nfs::u32 cop);
// The game's 0x40b220: a cop's sighting of the car it chases, on the radio.
void radioSpottedOf(nfs::App* app, nfs::u32 car);
// The game's 0x40b330: a cop's report that it is in pursuit of its chased car.
void radioPursuitOf(nfs::App* app, nfs::u32 car);
// The game's 0x40b480: a cop's report that it lost the car.
void radioLostOf(nfs::App* app, nfs::u32 car);
// The game's 0x40b530: a cop's call for backup on its chased car.
void radioBackupOf(nfs::App* app, nfs::u32 car);
// The game's 0x40b670: a cop on patrol, the car it chases not a cop's.
void radioPatrolOf(nfs::App* app, nfs::u32 car);
// The game's 0x40b720: a roadblock, on the radio.
void radioRoadblockOf(nfs::App* app, nfs::u32 car);
// The game's 0x40b7f0: a message of nothing for the cop: nothing at all.
void radioNothingFor(nfs::App* app, nfs::u32 car);
// The game's 0x40b860: a ticket, on the radio.
void radioTicketOf(nfs::App* app, nfs::u32 car);
// The game's 0x40b910: an arrest, on the radio.
void radioArrestOf(nfs::App* app, nfs::u32 car);
// The game's 0x40b9c0: the car stopped, `how`, on the radio.
void radioStoppedOf(nfs::App* app, nfs::u32 car, nfs::u32 how);
// The game's 0x40bac0: an ambulance called, on the radio.
void radioAmbulanceOf(nfs::App* app, nfs::u32 car);
// The game's 0x40bba0: spikes laid, on the radio.
void radioSpikesOf(nfs::App* app, nfs::u32 car);
// The game's 0x40bc30: a cop's call for help with the place, on the radio.
void radioHelpOf(nfs::App* app, nfs::u32 car);
// The game's 0x40bca0: the pursuit resumed, on the radio.
void radioResumeOf(nfs::App* app, nfs::u32 car);
// The game's 0x40bd00: the pursuit called off, on the radio.
void radioAbortOf(nfs::App* app, nfs::u32 car);
// The game's 0x40bf50: the cop started again.
void copRestartOf(nfs::App* app, nfs::u32 cop);
// The game's 0x40bfe0: the traffic's top speed.
nfs::ExtendedResult trafficTopSpeed(nfs::App* app);
// The game's 0x40bff0: the car's target speed by the chased car's.
void followChasedCar(nfs::App* app, nfs::u32 car);
// The game's 0x40c160: the car's node from the car it follows.
void followCarOf(nfs::App* app, nfs::u32 car);
// The game's 0x40c210: whether the car's countdown runs out this frame.
bool countdownDoneOf(nfs::App* app, nfs::u32 car);
// The game's 0x40c270: the traffic's car's target speed.
void trafficTargetOf(nfs::App* app, nfs::u32 car);
// The game's 0x40c2f0: the traffic's car's step.
void trafficStepOf(nfs::App* app, nfs::u32 car);

// The game's 0x40a330: the radio's frames counted on.
void tickRadioFrames(nfs::App* app);
// The game's 0x40a6f0: the racers' and the cops' names put to their phrases, their speech banks
// loaded.
void namePhrasesOf(nfs::App* app);
}  // namespace pursuit

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
