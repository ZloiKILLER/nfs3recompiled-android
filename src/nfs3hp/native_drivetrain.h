#ifndef NFS3HP_NATIVE_DRIVETRAIN_H
#define NFS3HP_NATIVE_DRIVETRAIN_H

#include "native_arena.h"

/* native_drivetrain.cpp's typed functions that other files call as C++.  Each may call the game's
 * other functions as C++. */
namespace nfs3hp
{
namespace drivetrain
{

// The game's 0x4aaed1: the engine's force at car's wheels.
float forceAtWheels(nfs::App* app, nfs::u32 car);
// The game's 0x4a9bc4: car's driver's inputs read into it.
void readInputs(nfs::App* app, nfs::u32 car);
// The game's 0x4aab41: the grip of car's wheels.
void setWheelGrip(nfs::App* app, nfs::u32 car);

}  // namespace drivetrain

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
