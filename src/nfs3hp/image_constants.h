#pragma once

#include <lib/app.h>

namespace nfs3hp
{

/* The compiler's pool of floating constants in nfs3.exe's data (0x536000 to 0x552000): the doubles and
 * floats the game's code reads with fld and fmul.  The port's code holds the ones it reads as constexpr
 * values (`constexpr double kName = 0.7;  // [0x53628c]`, the address where nfs3.exe keeps it); their
 * bytes stay in the arena as the image has them, so a read left at the old address reads the same.
 * Nothing in the game writes the numbers; a few strings among them are filled in as it runs (the
 * opponent's picture name at 0x537090 takes its digit).  In a build with NFS_MEMORY_CHECK a thread
 * compares the pool with the image's bytes each second and logs each byte that differs (`[CONSTANTS]`). */
constexpr nfs::u32 kConstantPool = 0x536000, kConstantPoolEnd = 0x552000;

/* Once the arena is made, before the game runs. */
void constantsMoved(nfs::App* app);

}  // namespace nfs3hp
