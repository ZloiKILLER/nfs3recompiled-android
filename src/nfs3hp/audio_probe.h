#ifndef NFS3HP_AUDIO_PROBE_H
#define NFS3HP_AUDIO_PROBE_H

namespace nfs3hp
{

/* Right after SDL_Init: the sound device opened and its true rate measured
 * while the game loads, for the game's first sound to be at the right pitch
 * (native_sound.cpp). */
void startAudioProbe();

}  // namespace nfs3hp

#endif
