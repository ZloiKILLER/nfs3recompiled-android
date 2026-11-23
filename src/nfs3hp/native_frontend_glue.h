#ifndef NFS3HP_NATIVE_FRONTEND_GLUE_H
#define NFS3HP_NATIVE_FRONTEND_GLUE_H

#include "native_arena.h"

/* native_frontend_glue.cpp's typed functions (what the main menu calls of the game's own: the
 * controls' digital flags, the sliders' entries, the attract mode's movies, the network's locks,
 * the mouse and the keyboard as keys), which other files call as C++.
 *
 * Each takes its arguments as parameters and returns what the game's function leaves in eax -- or
 * nothing where that is no result, a slider's value as the float its code leaves on the x87's stack. */
namespace nfs3hp
{
namespace frontend
{
namespace glue
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x43c000: whether `binding` is digital: 1 unless a controller's that is not a game pad.
u32 bindingIsDigital(App* app, u32 binding);
// The game's 0x43c040: the game mode's control set looked at, whose steering, throttle and brake are digital.
u32 noteDigitalControls(App* app);
// The game's 0x46c9b0: the slider's value (a range's end `end`), as a float, which its code leaves on the x87's
// stack.
double sliderValue(App* app, u32 slider, u32 end);
// The game's 0x46cac0: the function the slider's moves go to.
void sliderSetOnMove(App* app, u32 slider, u32 function);
// The game's 0x46cca0: the slider's bar's colours, `first` (bl, +0x3e) and `second` (dl, +0x3f).
void sliderSetColour(App* app, u32 slider, u32 second, u32 first);
// The game's 0x4960e0: the movie named played from the movies' folder, when movies are on; 1.
u32 playMovie(App* app, u32 movie);
// The game's 0x4961e0: the attract mode's wait started again, from the clock now.
void resetAttractTimer(App* app);
// The game's 0x496200: the main menu's attract mode, every pass; 1 when a movie played.
u32 attractMode(App* app);
// The game's 0x49a4d0: the network's three locks freed and forgotten, its record cleared.
void freeNetworkLocks(App* app);
// The game's 0x49ab60: 1 when in a network race every other machine's player is ready.
u32 allPlayersReady(App* app);
// The game's 0x49c080: the mouse read into the menus' as a key: Enter, Escape or 0.
u32 mouseKey(App* app);
// The game's 0x49c1f0: whether the menus' pointer is inside `box` (y, x, width, height, words).
u32 pointerInBox(App* app, u32 box);
// The same with the box in hand: its top, left, width and height (the box's words, sign-widened).
u32 pointerInBoxOf(App* app, std::int32_t top, std::int32_t left, std::int32_t width, std::int32_t height);
// The game's 0x4cc970: the next key off the keyboard's ring: its scan code high, its character low.
u32 nextKey(App* app);

}  // namespace glue
}  // namespace frontend

}  // namespace nfs3hp

#endif
