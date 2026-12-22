#ifndef NFS3HP_PORT_CONV_H
#define NFS3HP_PORT_CONV_H

#include "native_arena.h"
#include "port.h"

#include <game_extended.h>

/* A car against the road: thirteen functions of the game's simulation (0x49fe70..0x4a2f03) as typed
 * C++ of the port's own -- parameters and results, the car's record where the game keeps it, the
 * floats through fp:: in the code's order, so a race comes out as the original's to the bit
 * (port_conv.cpp says what each does). */
namespace nfs3hp
{
namespace port
{
namespace conv
{

/* The typed functions other files call as C++: the registers the game's code hands
 * each as parameters, the words it pushes as values (or at `words`). */

// The game's 0x49fe70: a car's place on the track brought to its point.
void carNodeNow(App* app, u32 car);
// The game's 0x4a00d0, 0x4a0440 (floats): a car's height over the road, its lowest corner's.
nfs::ExtendedResult carHeightOverRoad(App* app, u32 car);
nfs::ExtendedResult carLowestPoint(App* app, u32 car);
// The game's 0x4a0980, 0x4a0a10: the road's frame as a car's frame and as the frame it follows,
// `facesBack` whether it faces back.
void frameFromRoad(App* app, u32 car, u32 facesBack);
void lastFrameFromRoad(App* app, u32 car, u32 facesBack);
// The game's 0x4a0f30: the frame a car follows brought onto the road's up at `up`, `upright` how
// upright it is (the stack word, a float's bits).
void followFrame(App* app, u32 car, const float* up, u32 upright);
// The game's 0x4a1090, 0x4a20c0: a car's four corners at the road from the frame it follows; its spin
// held to 2.4 either way.
void easeFrame(App* app, u32 car);
void clampSpin(App* app, u32 car);
// The game's 0x4a2e20: a car's spin put on its frame in `steps` a second.
void spinStep(App* app, u32 car, u32 steps);

// The game's 0x4a0d20: car's record set up for the race (`number` its first word), its mass and its
// three half sizes the four words at `words` in the game's memory -- the four words its stdcall
// takes.  Always true.
void scaleHandling(App* app, u32 car, u32 number, u32 words);
// The game's 0x4a2830: a step of the car's on the road.
void roadStep(App* app, u32 car);
// The game's 0x4a2c60: the car moved by its speed over a step.
void moveBySpeed(App* app, u32 car);

// The same with the words where the caller holds them.
namespace host
{
// scaleHandling's four words at `words`.
void scaleHandling(App* app, u32 car, u32 number, const u32* words);
}  // namespace host

}  // namespace conv
}  // namespace port
}  // namespace nfs3hp

#endif
