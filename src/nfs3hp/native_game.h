#ifndef NFS3HP_NATIVE_GAME_H
#define NFS3HP_NATIVE_GAME_H

#include "native_arena.h"

/* nfs3.exe's own functions native_game.cpp has as typed C++: the game's window, EA's fill, the
 * logger, the game's side of iSND and of THRASH.  EA's fill comes in its three forms: the two whose
 * bytes are all one value, which come to a memset, and 0x4e0721 with a pattern of four bytes. */
namespace nfs3hp
{
namespace ea
{

// 0x4eba70 AcquireWindow: the game's window.
nfs::u32 acquireWindow(nfs::App* app);
// 0x4e070c: `count` bytes at `at` cleared -- none for a count with its top bit set; where the fill stopped.
nfs::u32 clearBytes(nfs::App* app, nfs::u32 at, nfs::u32 count);
// 0x4e0716: `count` bytes at `at` of `value`'s low byte -- none for a count with its top bit set.
void fillBytes(nfs::App* app, nfs::u32 at, nfs::u32 count, nfs::u32 value);
// 0x4e0721: `count` bytes at `at` of the four-byte `pattern`; where the fill stopped.
nfs::u32 fillPattern(nfs::App* app, nfs::u32 at, nfs::u32 count, nfs::u32 pattern);
// THRASH_opendll, 0x4f8390: the renderer `name` ("voodoo2", or with an "a") loaded and looked up: 1 if it loaded
// and is (or will not say) 3dfx's of version 104, else 0.
nfs::u32 thrashOpened(nfs::App* app, nfs::u32 name);
// Message, 0x4df6c0, cdecl: `format` printed to stdout (no arguments); what it gives back (what the print gave).
nfs::u32 messageOf(nfs::App* app, nfs::u32 format);
// What Error calls before its box (the word at 0x564418): the graphics' start puts one in, the window's close takes it
// out.  The driver closed without its window (the game's 0x524620), or the system's request to close (0x5175b0).
enum class ErrorLock : nfs::u32
{
    None = 0,
    CloseDriver,
    AskClose,
};
// Error, 0x401010, as error; `ifBusy` is what it gives back when another error is under way (the game ends in it
// otherwise).
nfs::u32 errorLeaves(nfs::App* app, nfs::u32 ifBusy, nfs::u32 format,
                                      arena::Words words);
// Error, 0x401010, cdecl: the game's abort, `format` with `words`; the game ends in it.
void error(nfs::App* app, nfs::u32 format, arena::Words words);
// Message, 0x4df6c0, cdecl: printf to stdout, `format` with `words`.
void message(nfs::App* app, nfs::u32 format, arena::Words words);
// audiofocushandler, 0x4e1d48: the sound started for the game's window when `focus` is not 0, stopped when it is,
// under the sound's lock; what it gives back (the window, or `focus`).
nfs::u32 audioFocusSet(nfs::App* app, nfs::u32 focus);
// iSNDloaddll, 0x4e1dd4: eacsnd loaded, its version checked, the game's functions handed it and its own looked up:
// 0 (also when it was already), -1 or -11 after the Error.  The registers it is handed it does not read.
nfs::u32 soundDriverLoaded(nfs::App* app);
// SNDcaps, 0x4e21b0: eacsnd loaded and asked what the card can for the game's window, 0x10000 added if that is
// above 0.  The word its callers hand it (-1) it does not read.
nfs::u32 soundCaps(nfs::App* app);
// Is3DSoundAvailable, 0x40faf0: 1 if SNDcaps has 0x20000, else 0.
nfs::u32 threeDSoundAvailable(nfs::App* app);
// SoundServeHandler, 0x4e2234: eacsnd's serve under the sound's lock.  What its caller had
// left in its result register is not read.
void soundServed(nfs::App* app);

}  // namespace ea

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
