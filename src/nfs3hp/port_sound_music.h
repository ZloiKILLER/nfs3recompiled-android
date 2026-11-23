#ifndef NFS3HP_PORT_SOUND_MUSIC_H
#define NFS3HP_PORT_SOUND_MUSIC_H

#include "native_arena.h"
#include "port.h"

/* port_sound_music.cpp's typed cores that the menus call as C++; musicStopped and musicStarted are declared in
 * port_sound_slice.h as well. */
namespace nfs3hp
{
namespace port
{

// The game's 0x40feb0: SND ended at the game's exit, with the sound or the music on.
void soundExitFrom(App* app);
// The game's 0x40fed0: the music's old copy (<temp>temp.mus) made writable and deleted.
int32_t musicCopyDeleted(App* app);
// The game's 0x410030: the race's music picked for track `track`.
void raceMusicPrepared(App* app, u32 track);
// The game's 0x4103a0: the music after a change of setting `setting`, `menuBack` the menus' tune back.
void musicAfterSettingOf(App* app, u32 setting, u32 menuBack);
// The game's 0x410330: the music's CD stream made when the music is on.
void musicStreamMade(App* app);
// The game's 0x410370: the music's CD stream of `kilobytes` KB made when the music is on.
void musicStreamOf(App* app, u32 kilobytes);
// The game's 0x410460: the menus' tune 0x18 while there is no other asked for.
void musicMenuSixOf(App* app);
// The game's 0x4104f0: tune `tune` started at `volume` (`own`: a race's own tune).
void musicStarted(App* app, int32_t tune, int32_t volume, int32_t own);
// The game's 0x4107c0: a race's music started, tune `tune` (the race's own when `own` says so) at volume
// `volume`.
void raceMusicStarted(App* app, u32 tune, u32 volume, u32 own);
// The game's 0x4109d0: the music stopped, if it plays.
void musicStopped(App* app);
// The game's 0x410aa0: the music's stream ended.
void musicStreamEndOf(App* app);
// The game's 0x410b20: every bank removed from SND, the first's copy freed.
void banksRemoveOf(App* app);

}  // namespace port
}  // namespace nfs3hp

#endif
