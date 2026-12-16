#ifndef NFS3HP_AUDIO_PROBE_H
#define NFS3HP_AUDIO_PROBE_H

#include <SDL3/SDL_audio.h>

namespace nfs3hp
{

/* Right after SDL_Init: the sound device opened and its true rate measured
 * while the game loads, for the game's first sound to be at the right pitch
 * (native_sound.cpp). */
void startAudioProbe();

/* What the movies' own sound plays on (native_movie.cpp): the device the
 * game's sound plays on, open since the port's start; the format it takes;
 * and the ratio a stream on it runs at for a device that plays another rate
 * than it says.  0 when there is no device. */
SDL_AudioDeviceID movieSoundDevice(SDL_AudioSpec& output, float& ratio);

}  // namespace nfs3hp

#endif
