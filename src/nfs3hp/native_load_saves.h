#ifndef NFS3HP_NATIVE_LOAD_SAVES_H
#define NFS3HP_NATIVE_LOAD_SAVES_H

#include "native_arena.h"

/* native_load_saves.cpp's typed functions that other files call as C++.  A std::optional result is
 * always engaged and a bool one always true. */
namespace nfs3hp
{
namespace load
{

// What findEntry finds: the entry's name's address, 0 for none.
struct BigEntry
{
    nfs::u32 name;
};

// The game's 0x472940: 1 if the file named `name` was written before the one named `other`, else 0.
nfs::u32 writtenBefore(nfs::App* app, nfs::u32 name,
                                        nfs::u32 other);
// The same on host strings, the files' names.
namespace host
{
nfs::u32 writtenBefore(nfs::App* app, const char* name, const char* other);
}  // namespace host
// The game's 0x4ea040, EA's findbigentry: the entry of the BIG archive named `name`, or with no
// name the index'th; its offset to [offsetTo] and its size to [sizeTo].
BigEntry findEntry(nfs::App* app, nfs::u32 archive, nfs::u32 name,
                                  nfs::u32 index, nfs::u32 offsetTo, nfs::u32 sizeTo);
namespace host
{
// findEntry into host words (null for none).
BigEntry findEntry(nfs::App* app, nfs::u32 archive, nfs::u32 name, nfs::u32 index,
                   nfs::u32* offsetTo, nfs::u32* sizeTo);
// findEntry of the entry named by a host string (null: the index'th), into host words (null for none).
BigEntry findEntryNamed(nfs::App* app, nfs::u32 archive, const char* name, nfs::u32 index,
                        nfs::u32* offsetTo, nfs::u32* sizeTo);
// locateEntry of the same: an Error for an entry not found.
BigEntry locateEntryNamed(nfs::App* app, nfs::u32 archive, const char* name, nfs::u32 index,
                          nfs::u32* offsetTo, nfs::u32* sizeTo);
}  // namespace host
// The game's 0x4ea290, EA's locatebigentry: findEntry's, and an Error for an entry not found.
BigEntry locateEntry(nfs::App* app, nfs::u32 archive,
                                    nfs::u32 name, nfs::u32 index, nfs::u32 offsetTo, nfs::u32 sizeTo);
// locateEntry's name's address (0 for none).
inline nfs::u32 locatedEntry(nfs::App* app, nfs::u32 archive,
                                              nfs::u32 name, nfs::u32 index, nfs::u32 offsetTo,
                                              nfs::u32 sizeTo)
{
    return locateEntry(app, archive, name, index, offsetTo, sizeTo).name;
}
// The game's 0x4eebb0: savefileadr with its Errors off; how many bytes it wrote.
nfs::u32 saveBlockQuietly(nfs::App* app, nfs::u32 name,
                                           nfs::u32 bytes, nfs::u32 count);
// The same on a host string, the file's name.
namespace host
{
nfs::u32 saveBlockQuietly(nfs::App* app, const char* name,
                                           nfs::u32 bytes, nfs::u32 count);
}  // namespace host
// The game's 0x4f2380: the sine of the angle (a turn 65536), 16.16.
nfs::u32 sineOf(nfs::App* app, nfs::u32 angle);
// The game's 0x4f23f0: the cosine of the angle, as sineOf.
nfs::u32 cosineOf(nfs::App* app, nfs::u32 angle);

// The game's 0x44f510: the records' table loaded if it is not.
void recordsTableLoaded(nfs::App* app);
// The game's 0x44f5f0: the records' table saved and freed; the length of the path printed (0 for no table,
// or for one not saved, which stays loaded).
nfs::u32 recordsTableSaved(nfs::App* app);
// The records' table freed and not saved, for one loaded only to be looked at.
void recordsTableFreed(nfs::App* app);
// The game's 0x446990: the kept replay named `name` made the race's; 1 if it was.
nfs::u32 keptReplayLoaded(nfs::App* app, const char* name);
// The game's 0x446780: the ghost kept as "<name>.gst" in the replays' folder; 1 if it was kept, else 0.
nfs::u32 ghostKeptAs(nfs::App* app, nfs::u32 name);
// The game's 0x446a10: the last race's replay kept as "<name>.rp3" in the replays' folder; the same.
nfs::u32 replayKeptAs(nfs::App* app, nfs::u32 name);
// The game's 0x446060: the replay named `name`'s information read into the screen's lines.
nfs::u32 replayInfoShown(nfs::App* app, const char* name);
// The game's 0x4475a0: the replay files of the extension at `extension` listed into the menu's record `list`.
nfs::u32 replaysListed(nfs::App* app, nfs::u32 list,
                                        nfs::u32 extension);
// The game's 0x472820: config.dat saved.
void configSaved(nfs::App* app);
// config.dat saved if the settings are not what it holds and have stood still for a moment -- or `atOnce`:
// for the menus' loop, on every pass.
void configSavedIfChanged(nfs::App* app, bool atOnce = false);
// The game's 0x472980: config.dat loaded.
void configLoaded(nfs::App* app);
// The game's 0x4bd1e0: the race's replay saved.
void replaySaved(nfs::App* app);
// The port's: that failed after the last race: replay.rp3, if there is one, is an older race's.
bool replayNotSaved();
// The game's 0x4bd2e0: the race's replay read; its answer.
nfs::u32 replayRead(nfs::App* app);
// The port's: the replay read last keeps the steering's flag of every tick (raceloop::replayCarTask).
bool replayKeepsSteering();
// The port's: the replay read last is of a race at the Modern Patch's 64 bits (gamesession's RacePrecision).
bool replayAt64Bits();
// The game's 0x472300: the race's camera views made from the ones chosen; the last.
nfs::u32 cameraViewsSet(nfs::App* app);
// The game's 0x4e9f00, EA's typeofbigfile: the kind of the BIG archive at `archive`.
nfs::u32 bigFileKindOf(nfs::App* app, nfs::u32 archive);
// The game's 0x4eeae0, EA's savefileadr: `count` bytes at `bytes` made the file named `name`; how many, 0
// for a file not saved.
nfs::u32 blockSaved(nfs::App* app, nfs::u32 name, nfs::u32 bytes,
                                     nfs::u32 count);
// The same on a host string, the file's name.
namespace host
{
nfs::u32 blockSaved(nfs::App* app, const char* name, nfs::u32 bytes,
                                     nfs::u32 count);
}  // namespace host

}  // namespace load
}  // namespace nfs3hp

#endif
