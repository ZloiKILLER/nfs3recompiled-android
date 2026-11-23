#ifndef NFS3HP_PORT_SOUND_SPEECH_H
#define NFS3HP_PORT_SOUND_SPEECH_H

#include "native_arena.h"
#include "port.h"

/* port_sound_speech.cpp's typed cores that the menus call as C++.  Their locals are their own, or reserved in the
 * arena where an address of one must reach the game's memory. */
namespace nfs3hp
{
namespace port
{

// The game's 0x4c9490: the description, if it is spoken, stopped (`unchanged` back with nothing to stop).
void descriptionStopped(App* app);
// The game's 0x4c95f0: a description spoken -- track `track` of kind `kind` (0x32 the menus', 0x34 the cars', 0x33 a
// part of the one loaded) in language `language`.
int32_t descriptionStarted(App* app, u32 track, u32 kind, u32 language);
// The game's 0x4c9860: the system tasks run, then the description's tick.
int32_t descriptionServed(App* app);
// The game's 0x4c9890: the race voice bank `index` loaded.
void raceVoiceBankLoaded(App* app, u32 index);
// The game's 0x4c9990: effect `group` * 16 + `index` of the car or the scenery bank spoken: its handle.
int32_t carLineSpoken(App* app, u32 index, u32 group);
// The game's 0x4c99d0: the spoken line faded out.
int32_t spokenStopOf(App* app);
// The game's 0x4c99f0 (and 0x4c95e0): the spoken line's status.
int32_t spokenStatusOf(App* app);
// The game's 0x4c9240 (native_snd_speech.cpp): the description bank of the file `base` (".bnk" added) loaded, if it
// is there and none is: 1, or 0.
int32_t descriptionLoaded(App* app, const char* base);
// The game's 0x4c9a00: the race voice banks removed and their header copies freed.
int32_t raceVoiceBanksFreed(App* app);

}  // namespace port
}  // namespace nfs3hp

#endif
