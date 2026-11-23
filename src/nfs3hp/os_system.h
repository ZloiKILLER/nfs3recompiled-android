#ifndef NFS3HP_OS_SYSTEM_H
#define NFS3HP_OS_SYSTEM_H

#include <game_types.h>
#include <lib/app.h>

/* The port's own system services, as the game's code needs them: the objects it holds by handle,
 * the process (leaving, its name, its command line and environment, the standard streams), the
 * memory pages it takes, its text (capitals, the code page, wide characters), message boxes and
 * the debugger's log.  Plain C++ on src/lib's application and MemMap; the game's code keeps in its
 * own memory only what it stores there itself. */
namespace nfs3hp
{
namespace os
{

using App = nfs::App;

/* An object the port holds for the game -- a thread, an event or a named lock by os::threads' own
 * number (os_threads.h); a file or a search by os::files' (os_files.h); a socket by os::net's; a window by
 * os::window's, a display, surface or palette by os::video's -- the number the game keeps in its memory.
 * Each kind has a table and a close of its own: a number means nothing to another's. */
using Handle = nfs::u32;

/* ---- The process ---- */

/* The game ends: said in the log with its exit code, the window's thread asked to stop, and the
 * thread that asks ends here (nfs::Stopped, caught at its top). */
[[noreturn]] void exitProcess(App* app, nfs::u32 code);

/* A stop for a debugger: the port logs it and goes on. */
void debugBreak();

/* The path the game is given for its own executable: C:\ and its name.  Its command line is that name alone (no
 * arguments) and its environment is empty. */
constexpr const char* kProgramPath = "C:\\nfs3.exe";

/* The module handle the game is given for its own executable. */
constexpr Handle kProgramModule = 1;

/* The standard streams, 0 input, 1 output, 2 errors: a file of os::files' of a copy of each
 * (files::standard). */
Handle standardStream(App* app, int stream);


/* ---- Memory ---- */

namespace memory
{

/* The size of the pages the game is told of. */
constexpr nfs::u32 kPageSize = 4096;

/* `bytes` of the game's memory, cleared: their address, 0 when there is not that much. */
nfs::u32 allocate(App* app, nfs::u32 bytes);

/* The memory at `address` (allocate's, or a file's copy) given back. */
void release(nfs::u32 address);

/* The block of the game's memory `address` is in: where it starts and how long it is. */
struct Region
{
    nfs::u32 base;
    nfs::u32 size;
};
Region regionOf(nfs::u32 address);

/* What the machine is said to have: 256 MB of memory, all of it free, and 2 GB of addresses. */
constexpr nfs::u32 kPhysicalBytes = 0x10000000;
constexpr nfs::u32 kAddressBytes = 0x7fffffff;

}  // namespace memory

/* ---- Text ---- */

namespace text
{

/* The port's text is one byte a character, no lead bytes: the code page it reports. */
constexpr nfs::u32 kCodePage = 850;

/* The string `text` in capitals, in place. */
void upper(char* text);

/* The `length` bytes at `text` in capitals, in place. */
void upper(char* text, nfs::u32 length);

/* Up to `count` bytes of `from` made wide characters into `to` (none written for a null `to`):
 * a byte-order mark (0xfffe) first, then a character for each byte, up to and with the first
 * zero byte of `from`.  How many bytes it took. */
int widen(const char* from, int count, nfs::u16* to);

}  // namespace text

/* ---- Messages ---- */

/* A message box's look. */
enum class Box
{
    plain,
    error,
    warning,
};

/* The box `text` under `caption` shown, waited for: it has one button and no answer. */
void messageBox(const char* text, const char* caption, Box look);

/* `text` to the debugger: the log. */
void debugText(const char* text);



}  // namespace os
}  // namespace nfs3hp

#endif
