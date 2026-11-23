#ifndef NFS3HP_NATIVE_EA_FILES_H
#define NFS3HP_NATIVE_EA_FILES_H

#include "native_arena.h"

#include <string>

/* native_ea_files.cpp's typed functions that other files call as C++.  Their `host` versions take the caller's own memory -- a name, a buffer,
 * the words a result goes to (null for none) -- the arena ones the game's at an address (0 for none). */
namespace nfs3hp
{
namespace ea
{

// The game's 0x4e28d0, EA's openhandle: the file named `name` opened to read, its handle to
// [handleOut], where it starts to [startOut], its length to [lengthOut]: 1 if opened, else 0.
nfs::u32 openToRead(nfs::App* app, nfs::u32 name,
                                     nfs::u32 handleOut, nfs::u32 startOut, nfs::u32 lengthOut);
// The same into host words (null for none).
nfs::u32 openedToRead(nfs::App* app, nfs::u32 name, nfs::u32* handleOut,
                                       nfs::u32* startOut, nfs::u32* lengthOut);
// The game's 0x4e2ae0, EA's openhandlew: the file named `name` made anew to write, its handle to
// [handleOut], 0 to [startOut], its length to [lengthOut]: 1 if opened, else 0.
nfs::u32 openToWrite(nfs::App* app, nfs::u32 name,
                                      nfs::u32 handleOut, nfs::u32 startOut, nfs::u32 lengthOut);
// The same two on a host string, the file's name: none of the game's code takes it by address but
// openToRead's Errors, which find it in the arena.  openedToRead and openedToWrite: the words host ones too.
namespace host
{
nfs::u32 openToRead(nfs::App* app, const char* name,
                                     nfs::u32 handleOut, nfs::u32 startOut, nfs::u32 lengthOut);
nfs::u32 openToWrite(nfs::App* app, const char* name,
                                      nfs::u32 handleOut, nfs::u32 startOut, nfs::u32 lengthOut);
nfs::u32 openedToRead(nfs::App* app, const char* name, nfs::u32* handleOut,
                                       nfs::u32* startOut, nfs::u32* lengthOut);
nfs::u32 openedToWrite(nfs::App* app, const char* name, nfs::u32* handleOut,
                                        nfs::u32* startOut, nfs::u32* lengthOut);
// errorsAsOpened of a host string, the file's name.
nfs::u32 errorsAsOpened(nfs::App* app, const char* name, nfs::u32* handleOut,
                        nfs::u32* startOut, nfs::u32* lengthOut, nfs::u32 errorsAs);
// readChecked into, and writeChecked from, the host's `buffer`.
nfs::u32 readChecked(nfs::App* app, nfs::u32 handle, void* buffer,
                                      nfs::u32 count);
nfs::u32 writeChecked(nfs::App* app, nfs::u32 handle, const void* buffer,
                                       nfs::u32 count);
// allocatePages of the size `bytes`, rounded up there.
nfs::u32 allocatePages(nfs::App* app, nfs::u32& bytes);
// reportedAt of the format `format`'s text.
nfs::u32 reportedAt(nfs::App* app, nfs::u32 threshold, nfs::u32 level,
                                     const char* format, arena::Words words);
}  // namespace host
// The game's 0x4e2da0, EA's closehandle: handle `handle` closed: 1 if it was open.
nfs::u32 closeChecked(nfs::App* app, nfs::u32 handle);
// The game's 0x4e2de0, EA's readhandle: `count` bytes of handle `handle` read to `buffer`: how many.
nfs::u32 readChecked(nfs::App* app, nfs::u32 handle, nfs::u32 buffer,
                                      nfs::u32 count);
// The game's 0x4e2e20, EA's writehandle: `count` bytes at `buffer` written to handle `handle`: how
// many.
nfs::u32 writeChecked(nfs::App* app, nfs::u32 handle,
                                       nfs::u32 buffer, nfs::u32 count);
// The game's 0x4e2e60, EA's seekhandle: handle `handle` sought to `to`: where it is then, or 0.
nfs::u32 seekChecked(nfs::App* app, nfs::u32 handle, nfs::u32 to);
// The game's 0x4e33a0, EA's getdirectory: the current directory to `buffer`: its length, or an
// Error's answer.
nfs::u32 currentDirectory(nfs::App* app, nfs::u32 buffer);
namespace host
{
// The same into a host string: all of it, however long.
nfs::u32 currentDirectory(nfs::App* app, std::string& directory);
}  // namespace host
// The game's 0x501010: 0 -- after an Error naming function `name` -- on the main thread with the
// check on and a surface locked; else 1.
nfs::u32 surfaceUnlocked(nfs::App* app, nfs::u32 name);
// The game's 0x501110: Windows' pages for the bytes at `bytes` (rounded up there): their address, or
// 0.
nfs::u32 allocatePages(nfs::App* app, nfs::u32 bytes);
// The game's 0x501180: Windows' pages at `pages` given back: VirtualFree's answer.
nfs::u32 pagesFreed(nfs::App* app, nfs::u32 pages);
// The game's 0x4e3330: the drive of the path at `path` by its number, 1 for A:; 0 for none.
nfs::u32 driveNumberOf(nfs::App* app, nfs::u32 path);
// The game's 0x501050, cdecl: a report at `level` -- nothing when above the threshold at `threshold`
// (0: none) -- of `format` with `words`, sent the way the game set: what the way leaves in eax.
nfs::u32 reportedAt(nfs::App* app, nfs::u32 threshold,
                                     nfs::u32 level, nfs::u32 format, arena::Words words);

// The game's 0x4e2ab0: openedToRead with [0x56440c] (an Error if it fails) set to `errorsAs` for the call.
nfs::u32 errorsAsOpened(nfs::App* app, nfs::u32 name,
                                         nfs::u32* handleOut, nfs::u32* startOut, nfs::u32* lengthOut,
                                         nfs::u32 errorsAs);
// The game's 0x4e3620: the file named `name` opened as `flags` say (block `block`), its handle to [handleOut].
nfs::u32 fileHandleOpened(nfs::App* app, nfs::u32 name,
                                           nfs::u32 flags, nfs::u32 block, nfs::u32 handleOut);
// The same on a host string, the file's name; fileOpened, the handle to a host word.
namespace host
{
nfs::u32 fileHandleOpened(nfs::App* app, const char* name,
                                           nfs::u32 flags, nfs::u32 block, nfs::u32 handleOut);
nfs::u32 fileOpened(nfs::App* app, const char* name, nfs::u32 flags,
                                     nfs::u32 block, nfs::u32* handleOut);
}  // namespace host
// The game's 0x4e3e60: handle `handle` sought to `to`: 1 if it was, else 0.
nfs::u32 handleSought(nfs::App* app, nfs::u32 handle, nfs::u32 to);
// The game's 0x4e3ae0: `count` bytes of handle `handle` read to `buffer`: how many.
nfs::u32 bytesRead(nfs::App* app, nfs::u32 handle, nfs::u32 buffer,
                                    nfs::u32 count);
// The game's 0x4e3cc0: `count` bytes at `buffer` written to handle `handle`: how many.
nfs::u32 bytesWritten(nfs::App* app, nfs::u32 handle,
                                       nfs::u32 buffer, nfs::u32 count);
// The game's 0x4e3980: what handle `handle` is: how it was opened to [howOut], its block to [blockOut], its
// length to [lengthOut], the free bytes to [freeOut] (each pointer may be 0).
nfs::u32 handleInfoOf(nfs::App* app, nfs::u32 handle,
                                       nfs::u32 howOut, nfs::u32 blockOut, nfs::u32 lengthOut,
                                       nfs::u32 freeOut);
// bytesRead, bytesWritten and handleInfoOf on host memory.
namespace host
{
nfs::u32 bytesRead(nfs::App* app, nfs::u32 handle, void* buffer,
                                    nfs::u32 count);
nfs::u32 bytesWritten(nfs::App* app, nfs::u32 handle, const void* buffer,
                                       nfs::u32 count);
nfs::u32 handleInfo(nfs::App* app, nfs::u32 handle, nfs::u32* howOut,
                                     nfs::u32* blockOut, nfs::u32* lengthOut, nfs::u32* freeOut);
}  // namespace host
// The game's 0x4e41f0: where handle `handle` is in memory (mapped), or 0.
nfs::u32 handleMemoryOf(nfs::App* app, nfs::u32 handle);
// The game's 0x4e3600: the file named `name` deleted: DeleteFile's answer.
nfs::u32 fileRemoved(nfs::App* app, nfs::u32 name);
// The game's 0x4e3430: the handles' table made anew for `count` handles.
nfs::u32 handlesMade(nfs::App* app, nfs::u32 count);
// The game's 0x5011a0, EA's touchmempages: the pages of `bytes` from `start` gone over: `start`, or what
// its loops leave in eax.
nfs::u32 memoryTouched(nfs::App* app, nfs::u32 start,
                                        nfs::u32 bytes);
// The game's 0x501270, EA's openblockhandle: the file `name` opened to read, its handle to [handleOut],
// where it starts to [startOut], its length to [lengthOut], its block to [blockOut]: 1 if opened, else 0.
nfs::u32 blockOpened(nfs::App* app, nfs::u32 name,
                                      nfs::u32 handleOut, nfs::u32 startOut, nfs::u32 lengthOut,
                                      nfs::u32 blockOut);
// The game's 0x4e3fe0 (and 0x5013a0, EA's closeblockhandle, which jumps to it): handle `handle`'s slot closed.
nfs::u32 slotClosed(nfs::App* app, nfs::u32 handle);
// The game's 0x5013b0, EA's readblockhandle: `blocks` blocks of `handle` read to `buffer`: the bytes read.
nfs::u32 blocksRead(nfs::App* app, nfs::u32 handle,
                                     nfs::u32 buffer, nfs::u32 blocks);
// blockOpened and blocksRead on host memory.
namespace host
{
nfs::u32 blockOpened(nfs::App* app, nfs::u32 name, nfs::u32* handleOut,
                                      nfs::u32* startOut, nfs::u32* lengthOut, nfs::u32* blockOut);
nfs::u32 blocksRead(nfs::App* app, nfs::u32 handle, void* buffer,
                                     nfs::u32 blocks);
}  // namespace host
// The game's 0x501450, EA's seekblockhandle: `handle` sought to block `to`: where it is then.
nfs::u32 blocksSought(nfs::App* app, nfs::u32 handle, nfs::u32 to);

// The game's 0x4e40a0: handle `handle`'s drive's lock entered: 1, or 0 if it is not open.
nfs::u32 handleDriveLocked(nfs::App* app, nfs::u32 handle);
// The game's 0x4e40f0: handle `handle`'s drive's lock left: 1, or 0 if it is not open.
nfs::u32 handleDriveUnlocked(nfs::App* app, nfs::u32 handle);
// The game's 0x4e4140: `length` bytes at `memory` taken as a file on drive `drive`, read and written by blocks of
// `block`; its handle to [handleOut]: 1 if a slot was free, else 0.
nfs::u32 memoryOpened(nfs::App* app, nfs::u32 memory, nfs::u32 length,
                                       nfs::u32 drive, nfs::u32 block, nfs::u32 handleOut);

}  // namespace ea

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
