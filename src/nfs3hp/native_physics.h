#ifndef NFS3HP_NATIVE_PHYSICS_H
#define NFS3HP_NATIVE_PHYSICS_H

#include "native_arena.h"

/* native_physics.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace physics
{

// The game's 0x4ae4c1 (a car's +0x608): car's physics for the frame; what the code leaves in eax (always true).
void stepCar(nfs::App* app, nfs::u32 car);

}  // namespace physics

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
