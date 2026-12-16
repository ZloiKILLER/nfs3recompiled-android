#ifndef NFS3HP_PORT_SND_BINAURAL_H
#define NFS3HP_PORT_SND_BINAURAL_H

#include "port_snd.h"

/* The port's 3D sound for headphones: the game's own 3D setup (Audio's "3D",
 * the setup flag [0x5525a4]) heard through a model of the head instead of the
 * DirectSound3D buffers the PC's card gave it.
 *
 * Every voice the game places by its angle around the listener (0 ahead,
 * 0x4000 to the right, a 16-bit turn), with headphones out, has its channel's
 * two levels set even -- its volume alone -- and the mixer, in place of the
 * plain mono add, renders it from that angle: the far ear's delay (Woodworth's
 * interaural time), each ear's head shadow (Brown and Duda's one-pole shelf),
 * a little broadband level difference, and a duller sound from behind.  The
 * game's distance stays its volume; it gives no height.  Voices panned by a
 * pan (the menus', the player's own car) and stereo sounds are mixed as ever.
 * On the phone's speaker, or with any other setup, nothing changes: the game
 * pans as it always did.
 *
 * The voices' side (placing, setCentered) runs on the game's thread, the
 * mixer's (added, idle) on the sound thread under the library's lock. */
namespace nfs3hp
{
namespace port
{
namespace binaural
{

/* Whether sound goes out to headphones, as Android tells it (NFS3Activity's
 * audio device callback). */
void setHeadphones(bool on);

/* Whether a placed voice is rendered by the head model now: the 3D setup on,
 * headphones out and the mixer's output stereo 16-bit. */
bool placing(App* app);

/* The levels voice `index` was given: even, for the head model (true), or the
 * game's own (false); and what the mixer asks of them. */
void setCentered(int32_t index, bool centered);
bool centered(int32_t index);

/* The game's sides for a voice placed at its angle, or, the head model
 * rendering it, the voice's volume on both: which of the two is marked. */
Sides placedSides(App* app, int32_t index, u32 volume, const Sides& panned);

/* Channel `index`'s block of `count` mono frames at `source` (16-bit, or
 * 8-bit when `eightBit`), at its levels `left` and `right` (even), from its
 * voice's angle, added with saturation into the stereo 16-bit accumulator at
 * `target`. */
void added(App* app, int32_t index, int32_t left, int32_t right, bool eightBit, int32_t count, u32 source,
           u32 target);

/* Channel `index` played nothing this block: its head's state starts over
 * with its next sound. */
void idle(int32_t index);

}  // namespace binaural
}  // namespace port
}  // namespace nfs3hp

#endif
