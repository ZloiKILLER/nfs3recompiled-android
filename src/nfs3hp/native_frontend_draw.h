#ifndef NFS3HP_NATIVE_FRONTEND_DRAW_H
#define NFS3HP_NATIVE_FRONTEND_DRAW_H

#include "native_arena.h"

/* native_frontend_draw.cpp's typed functions (a slider's value and a two-axis slider's onto the
 * x87's stack, a .qfs loaded by its name), which other files call as C++.
 *
 * Each returns what the game's function leaves in eax -- or its value on the x87's stack. */
namespace nfs3hp
{
namespace frontend
{
namespace draw
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x469520: the value of the slider at `slider`, which its code leaves on the x87's stack.
double sliderStoredValue(App* app, u32 slider);
// The game's 0x46afd0: value `end` of the two-axis slider at `slider`, which its code leaves on the x87's stack.
double twoAxisValue(App* app, u32 slider, u32 end);
// The game's 0x4956f0: the .qfs file named at `fileName` loaded with the loader's flags (the game's code has them in edx), the menus' extension put after a name without one.
u32 loadQfsFlags(App* app, u32 fileName, u32 flags);
// The same on a host string, the file's name.
namespace host
{
u32 loadQfsFlags(App* app, const char* fileName, u32 flags);
}  // namespace host

}  // namespace draw
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
