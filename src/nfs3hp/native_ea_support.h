#ifndef NFS3HP_NATIVE_EA_SUPPORT_H
#define NFS3HP_NATIVE_EA_SUPPORT_H

#include "native_arena.h"

/* native_ea_support.cpp's typed functions that other files call as C++.  Their `host` versions take the caller's own memory -- a name, a text,
 * the words a result goes to. */
namespace nfs3hp
{
namespace ea
{

/* Where a look-up in an archive's entries ended: the entry it stopped at,
 * whether it is the one, and that entry's size's word as it read it. */
struct VivSearch
{
    nfs::u32 entry;
    bool found;
    nfs::u32 sizeWord;
};

// The game's 0x42d510: the game's own trace, compiled out: nothing.
void traceOff(nfs::App* app);
// The game's 0x43b830: the archive named `name` opened, its FILE to [file]: its header's block, or 0, for
// a file that is no archive too.
nfs::u32 vivOpened(nfs::App* app, nfs::u32 name, nfs::u32 file);
// The game's 0x43b9b0: the archive's block `block` given back and the FILE at [file] closed.
nfs::u32 vivClosed(nfs::App* app, nfs::u32 block, nfs::u32 file);
// The game's 0x43b9d0: the file named `path` looked for in the archive's header `header` (0: found nowhere):
// found, its offset to [offsetTo] and its size to [sizeTo].
VivSearch vivFile(nfs::App* app, nfs::u32 header, nfs::u32 path,
                                 nfs::u32 offsetTo, nfs::u32 sizeTo);
// The same three on host words and a host path.
namespace host
{
nfs::u32 vivOpened(nfs::App* app, nfs::u32 name, nfs::u32* file);
nfs::u32 vivOpened(nfs::App* app, const char* name, nfs::u32* file);
nfs::u32 vivClosed(nfs::App* app, nfs::u32 block, nfs::u32* file);
VivSearch vivFile(nfs::App* app, nfs::u32 header, const char* path, nfs::u32* offsetTo, nfs::u32* sizeTo);
// The game's 0x4679f0: the entry named `wanted` (no path stripped) looked for in the header `header`.
VivSearch vivEntryNamed(nfs::App* app, nfs::u32 header, const char* wanted, nfs::u32* offsetTo, nfs::u32* sizeTo);
// vivFile for a caller that asks only whether it was found.
inline bool vivFileFound(nfs::App* app, nfs::u32 header, const char* path, nfs::u32* offsetTo, nfs::u32* sizeTo)
{
    return vivFile(app, header, path, offsetTo, sizeTo).found;
}
}  // namespace host
// vivFile for a caller that asks only whether it was found.
inline bool vivFileFound(nfs::App* app, nfs::u32 header, nfs::u32 path,
                                        nfs::u32 offsetTo, nfs::u32 sizeTo)
{
    const VivSearch search = vivFile(app, header, path, offsetTo, sizeTo);
    return search.found;
}
// The game's 0x4e0980: EA's trace at column `column` and row `row` (the cursor moved there, if they
// are on the page), printf's way, `format` with `words` -- while the trace's level is 2 or more,
// under the trace's lock.
void monoPrintedAt(nfs::App* app, nfs::u32 column, nfs::u32 row, nfs::u32 format,
                   arena::Words words);
// The game's 0x4e08f0: EA's trace, printf's way, `format` with `words`, while the trace's level is 2 or more.
//
void monoPrinted(nfs::App* app, nfs::u32 format, arena::Words words);
// The same of a host string's format.
namespace host
{
void monoPrinted(nfs::App* app, const char* format, arena::Words words);
void monoPrintedAt(nfs::App* app, nfs::u32 column, nfs::u32 row, const char* format,
                   arena::Words words);
}  // namespace host
// The game's 0x4e0ca0: the monitor's page cleared under the trace's lock, while the trace's level is
// 2 or more.
void monoCleared(nfs::App* app);
// The game's 0x4e0d50: the attribute the monitor's text is written in, `attribute`'s low byte: eax
// as it is handed (`attribute`).
nfs::u32 monoAttributeSet(nfs::App* app, nfs::u32 attribute);
// The game's 0x4e0dee: the random numbers seeded from `seed`: the last word.
nfs::u32 randomSeeded(nfs::App* app, nfs::u32 seed);
// The game's 0x4e0e60: whether the file named `name` is there.
bool fileThere(nfs::App* app, nfs::u32 name);
// The game's 0x4e0ec0, loadfileadr: the file named `name` loaded whole, flags `flags`: the block, or
// 0.
nfs::u32 loadWhole(nfs::App* app, nfs::u32 name, nfs::u32 flags);
// The same two on a host string, the file's name: the block is named by its text; the load's hook
// (ealibrary::blockCheckCrc) and an Error, which take it by address, have it in the arena while they run.
namespace host
{
bool fileThere(nfs::App* app, const char* name);
nfs::u32 loadWhole(nfs::App* app, const char* name, nfs::u32 flags);
// loadQuietly of a host string.
nfs::u32 loadQuietly(nfs::App* app, const char* name, nfs::u32 flags);
}  // namespace host
// The game's 0x4e0fe0: loadWhole with the complaint at a missing file off: the block, or 0.
nfs::u32 loadQuietly(nfs::App* app, nfs::u32 name, nfs::u32 flags);

}  // namespace ea

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
