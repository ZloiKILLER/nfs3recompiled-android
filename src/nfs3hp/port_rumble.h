#ifndef NFS3HP_PORT_RUMBLE_H
#define NFS3HP_PORT_RUMBLE_H

#include <lib/app.h>

/* A pad's vibration from the race itself, on top of the game's force feedback.
 *
 * The game's effects follow one car, player one's, and from the car's events only its collisions,
 * bumps, landings and gear changes: a jolt the game sends again with the same parameters makes no call
 * at all (so it is never felt), a slide is not an effect of the game's, and in split screen player two
 * gets nothing.  This reads each player's car instead -- the way the PS3/Vita port of the Modern Patch
 * does it (github.com/Buyukcaglar/NFS3, src/runtime/dinput.c, MIT) -- and hands each pad slot two
 * things (nfs::Gamepad::raceRumble), one for each of the pad's motors:
 *   impact  a change of speed no brake can make, above 30 m/s^2 (walls, cars, hard landings), and an
 *           up-and-down jolt of the body (kerbs, rough ground off the road); a hit that fades, on the
 *           large motor
 *   slip    the car moving sideways to where its nose points, at speed: skids, slides, handbrake
 *           turns; a steady vibration while it lasts, on the small motor
 * As strong as the game's Force Feedback menu has it: the impact by its jolts' slider, the slip by its
 * road's, both by the pad's strength.  Only while a race is driven: not in its menu, not in a replay. */
namespace nfs3hp
{
namespace port
{
namespace rumble
{

// After a tick of a race being driven (not a replay's): each player's car sampled.
void ticked(nfs::App* app);

// Every frame: the effects faded by the time gone and sent to the pads; all off while not `driving`.
void frame(nfs::App* app, bool driving);

}  // namespace rumble
}  // namespace port
}  // namespace nfs3hp

#endif
