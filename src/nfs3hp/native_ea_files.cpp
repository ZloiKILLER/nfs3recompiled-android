#include "native_ea_files.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_game.h"
#include "native_arena.h"
#include "crt.h"
#include "os_threads.h"
#include "os_files.h"
#include "os_system.h"
#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <initializer_list>
#include <optional>
#include <type_traits>

/* EA's files (win\fileio.c, win\file.c, win\blockio.c): the handles the game
 * opens its files by -- whole, mapped into memory, or a buffer of its own
 * taken as one -- read, written and sought a block at a time under the lock
 * of the drive each is on, their errors reported; the drives, paths and
 * directories they are on; and the memory pages EA's library takes from
 * Windows (win\touchmem.c).  The game's code calls each function here by name.
 *
 * The handles are a table (its address at 0x5645a0, [0x56459c] of them, 0x40
 * unless the game asks for more) of 0x20 bytes each: +0 in use, +1 its
 * drive (1 for A:, the lock of 0x9ef760 by it), +2 a read under way, +4 the
 * file (the host's, by os::files' number for it; -1 for none), +8 how it was
 * opened (1 read, 2 write, 4 and 8 the others' sharing, 0x10 and 0x20 how it
 * is created, 0x100 to 0x400 Windows' flags for it, 0x800 mapped), +0xc the
 * block it is read and written by, +0x10 its mapping's word (-1 for a buffer
 * taken as a file, which is not the handle's to give back, else 0: a mapped
 * file's copy in memory is all the mapping there is), +0x14 where it is
 * mapped -- that copy -- or the buffer taken as a file, +0x18 where it is,
 * +0x1c how long.  A handle given out is the slot's index, its bits
 * flipped.  The table is taken under its own lock (0x564598); a handle
 * is read, written and sought under its drive's.  A file not found is not
 * looked for in the game's archive ([0x564504]): nothing sets the look-up the
 * original asks for first.
 *
 * Its errors go to fileReport (0x501050), which prints a report as its
 * level and the game's way of reporting ([0x56789c]) say; a file not opened
 * while [0x56440c] is set ends the game (Error).
 *
 * Each is a typed function under a name of its own; nothing of the game's
 * calls one.  Other files' typed functions -- the main thread
 * asked, a surface locked, the machine's memory, a copy, a sleep, a lock made
 * and freed, Error -- are called as C++ (their headers); the
 * files, drives and pages are the port's own (os_files.h, os_system.h): a
 * file read, written and sought straight on the host's.  The port's calls
 * give no error's code: an error reported is 0.  What the code keeps in its
 * frame and hands a callee by address -- a size, a handle's words, a report's
 * text -- is a C++ local here, the callees taking host pointers; the words a
 * caller hands for a result are host pointers too (null for none), the
 * game's memory's as arena::memory gives them. */
namespace nfs3hp
{
namespace ea
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u32;
using nfs::u8;
using nfs::s32;

using App = nfs::App;
// What a function gives back in eax
using Answer = std::optional<u32>;

// Where an Error is from: the file, the function, the line.
constexpr u32 kWhereFile = 0x552190, kWhereFunction = 0x552194, kWhereLine = 0x552198;
// A file not opened ends the game, when set.
constexpr u32 kErrorsFatal = 0x56440c;
// Whether the functions called on the main thread are checked for a surface
// locked.
constexpr u32 kSurfaceCheck = 0x564364;
// The reports' level, the table's lock, the handles, the drives' locks.
constexpr u32 kReportLevel = 0x564594, kHandlesLock = 0x564598, kHandleCount = 0x56459c, kHandles = 0x5645a0;
constexpr u32 kDriveLocks = 0x9ef760, kDriveLocksBytes = 0x80;
// The reports' way out: none, OutputDebugString, stdout, the game's log.
constexpr u32 kReportOutput = 0x56789c, kStdout = 0x566f72;
constexpr u32 kToDebugger = 1, kToStdout = 2, kToLog = 3;
// Windows' page, and how much memory there is to touch.
constexpr u32 kPageSize = 0x5678a0, kPhysicalMemory = 0x5678a4;
// The handles' table: a slot's size, the default count and block.
constexpr u32 kSlotShift = 5, kSlotBytes = 0x20, kDefaultHandles = 0x40, kDefaultBlock = 0x4000;
// A slot's fields.
constexpr u32 kInUse = 0, kDrive = 1, kReading = 2, kFile = 4, kHow = 8, kBlock = 0xc, kMapping = 0x10;
constexpr u32 kMemory = 0x14, kPlace = 0x18, kLength = 0x1c;
// How a handle is opened: read (and the others may read), to write made
// anew, mapped; the mapped bit in +9.
constexpr u32 kOpenFlags = 0x205, kWriteFlags = 0x232, kMapFlags = 0x805, kMapped = 0x800;
constexpr u8 kMappedHigh = kMapped >> 8;
// No file, no mapping.
constexpr u32 kNone = 0xffffffff;
// The game's strings: win\fileio.c's, win\file.c's, win\touchmem.c's, win\blockio.c's.
constexpr u32 kFileioC = 0x54a148, kOpenHandleName = 0x54a158, kOpenFailed = 0x54a164, kInfoFailed = 0x54a188;
constexpr u32 kOpenHandleWName = 0x54a1ac, kOpenMapHandleName = 0x54a1b8, kOpenHandleAName = 0x54a1c8;
constexpr u32 kMapInfoFailed = 0x54a1d4, kMapOpenFailed = 0x54a1fc;
constexpr u32 kLibCloseHandleName = 0x54a228, kCloseHandleName = 0x54a238, kReadHandleName = 0x54a244;
constexpr u32 kWriteHandleName = 0x54a250, kSeekHandleName = 0x54a25c;
constexpr u32 kNoPath = 0x54a294, kFileC = 0x54a298;
constexpr u32 kGetDirectoryName = 0x54a2d4, kGetDirectoryFailed = 0x54a2e4, kCreateFileFailed = 0x54a320;
constexpr u32 kReadFileFailed = 0x54a36c;
constexpr u32 kWriteFileFailed = 0x54a38c, kSetFilePointerFailed = 0x54a3ac;
constexpr u32 kSurfaceLocked = 0x54e42c, kTouchmemC = 0x54e454, kTouchMemPagesName = 0x54e464;
constexpr u32 kTouchMemFirst = 0x54e474, kBlockioC = 0x54e49c, kOpenBlockHandleName = 0x54e4ac;
constexpr u32 kBlockOpenFailed = 0x54e4bc, kBlockInfoFailed = 0x54e4e4, kBlockHandleFileName = 0x54e50c;
constexpr u32 kBlockFileUnsupported = 0x54e51c, kReadBlockHandleName = 0x54e548, kBlockReadFailed = 0x54e558;
constexpr u32 kSeekBlockHandleName = 0x54e578, kBlockSeekFailed = 0x54e588;
// The game's fill.
// The longest path copied as it is.
constexpr u32 kMaxPath = 0x104;

/* A word the caller hands the address of for a result, as a host pointer: null for 0, which the
 * code takes as none.  wordOf for one the code writes whatever its address. */
u32* wordAt(App* app, u32 address)
{
    return address == 0 ? nullptr : &app->getMemory<u32>(address);
}

u32* wordOf(App* app, u32 address)
{
    return &app->getMemory<u32>(address);
}

/* The game's memory at `address` as bytes. */
u8* bytesAt(App* app, u32 address)
{
    return &app->getMemory<u8>(address);
}

/* Error (0x401010, cdecl) as C++, its format the first of `words` and the rest after it.  What it
 * leaves in eax */
u32 errorWith(App* app, std::initializer_list<u32> words)
{
    arena::Words more({});
    for (const u32* word = words.begin() + 1; word < words.end(); ++word)
        more.word[more.count++] = *word;
    // What Error leaves in eax when it returns (the game ends in it otherwise); the eax the caller has at the
    // call is not known here: 0.
    return ea::errorLeaves(app, 0, *words.begin(), more);
}

/* Where an Error is from, as the code sets it. */
void where(App* app, u32 file, u32 function, u32 line)
{
    put(app, kWhereFile, file);
    put(app, kWhereFunction, function);
    put(app, kWhereLine, line);
}

/* Error (0x401010, cdecl) from `function` of `file` at `line` -- where it is from set first --
 * its format and words handed.  What it leaves in eax */
u32 error(App* app, u32 file, u32 function, u32 line, std::initializer_list<u32> words)
{
    where(app, file, function, line);
    return errorWith(app, words);
}

/* The lock of drive `drive` (1 for A:). */
u32 driveLock(App* app, u32 drive)
{
    return at(app, kDriveLocks + drive * 4);
}

/* The table's slot of index `index`, as the table is now. */
u32 slotAt(App* app, u32 index)
{
    return at(app, kHandles) + (index << kSlotShift);
}

/* The index of handle `handle` (its bits flipped) if the table is made and
 * it is within it -- in use or not. */
std::optional<u32> indexOf(App* app, u32 handle)
{
    const u32 index = ~handle;
    if (at(app, kHandles) == 0 || s32(index) < 0 || s32(index) >= s32(at(app, kHandleCount)))
        return std::nullopt;
    return index;
}

/* The index of handle `handle` if it is open. */
std::optional<u32> openIndexOf(App* app, u32 handle)
{
    const std::optional<u32> index = indexOf(app, handle);
    if (!index || byte(app, slotAt(app, *index) + kInUse) == 0)
        return std::nullopt;
    return index;
}

/* The length of the string at `text`, as strlen. */
u32 lengthOf(App* app, u32 text)
{
    u32 length = 0;
    while (byte(app, text + length) != 0)
        ++length;
    return length;
}

/* fileReport's way out (0x501050): the report's `text` sent the way [0x56789c] says --
 * OutputDebugString, printed (Message as its format, stdout flushed), or the game's log (trace);
 * anything else nowhere.  What the way leaves in eax back, the way's number when it goes nowhere.
 * nfs3.exe's data has stdout there and nothing of the game's sets it.  The code hands the other two
 * ways the text's address in eax, which a C++ string has none of: 0 for it. */
u32 sent(App* app, const std::string& text)
{
    const u32 way = at(app, kReportOutput);
    if (way == kToDebugger)
    {
        os::debugText(text.c_str());
        return 0;
    }
    if (way == kToStdout)
    {
        // Message takes its format by address (native_game.cpp): the text in the arena for it.
        const arena::LocalText printed(app, text.c_str());
        ea::messageOf(app, printed.address());
        const u32 flushed = crt::fflush(app, kStdout);
        return flushed;
    }
    if (way == kToLog)
    {
        host::monoPrinted(app, text.c_str(), arena::Words({}));
        return 0u;
    }
    return way;
}

/* fileReport (0x501050, cdecl): EA's report of `level` -- none if it is above the threshold at
 * `threshold` (0: always) -- the format `format` (the game's memory's, or a host string's text) and
 * its `words` formatted (vsprintf's text into the code's 1K) and sent (sent).  The threshold's address
 * when the level is above it. */
template <typename Format>
u32 report(App* app, u32 threshold, u32 level, Format format, const arena::Words& words)
{
    if (threshold != 0 && s32(level) > s32(at(app, threshold)))
        return threshold;
    std::string text;
    if constexpr (std::is_same_v<Format, u32>)
        text = crt::host::format(app, format, words);
    else
        text = crt::host::formatText(app, format, words);
    return sent(app, text);
}

/* An error `code` reported at level 1 with `format`. */
u32 reportError(App* app, u32 format, u32 code)
{
    return report(app, kReportLevel, 1, format, arena::Words({code}));
}

/* The system's error reported with `format`: the port's calls give none, 0. */
u32 reportLastError(App* app, u32 format)
{
    return reportError(app, format, 0);
}

}  // namespace

/* checkSurfaceUnlocked (0x501010): 0 -- after an Error naming function
 * `name`, files not to be touched then -- on the main thread with the check
 * on ([0x564364]) and a surface locked; else 1. */
u32 surfaceUnlocked(App* app, u32 name)
{
    const bool onMain = ea::isThreadNow(app, 0u);
    if (!onMain || at(app, kSurfaceCheck) == 0)
        return 1;
    const bool locked = ea::surfaceIsLocked(app);
    if (!locked)
        return 1;
    errorWith(app, {kSurfaceLocked, name});
    return 0;
}

namespace
{

/* closeHandleSlot (0x4e3fe0): handle `handle` closed under its drive's
 * lock -- its copy in memory given back (whatever +0x10 holds but -1: none for
 * a file not mapped), its file closed (but -1) -- and its slot freed.  1, or 0
 * if it was not open. */
u32 closeSlot(App* app, u32 handle)
{
    const std::optional<u32> index = openIndexOf(app, handle);
    if (!index)
        return 0;
    const u32 drive = byte(app, slotAt(app, *index) + kDrive);
    os::locks::enter(app, driveLock(app, drive));
    if (at(app, slotAt(app, *index) + kMapping) != kNone)
        os::memory::release(at(app, slotAt(app, *index) + kMemory));
    const u32 file = at(app, slotAt(app, *index) + kFile);
    if (file != kNone)
        os::files::close(file);
    os::locks::leave(app, driveLock(app, drive));
    putByte(app, slotAt(app, *index) + kInUse, 0);
    return 1;
}

/* lockHandleDrive and unlockHandleDrive: handle `handle`'s drive's lock
 * entered or left (`enter`).  1, or 0 if it is not open. */
u32 lockDriveOf(App* app, u32 handle, bool enter)
{
    const std::optional<u32> index = openIndexOf(app, handle);
    if (!index)
        return 0;
    const u32 lock = driveLock(app, byte(app, slotAt(app, *index) + kDrive));
    if (enter)
        os::locks::enter(app, lock);
    else
        os::locks::leave(app, lock);
    return 1;
}

/* handleMemory (0x4e41f0): where handle `handle` is in memory (mapped, or a
 * buffer taken as a file); 0 if it is not, or not open. */
u32 memoryOf(App* app, u32 handle)
{
    const std::optional<u32> index = indexOf(app, handle);
    if (!index)
        return 0;
    const u32 slot = slotAt(app, *index);
    return byte(app, slot + kInUse) == 0 ? 0 : at(app, slot + kMemory);
}

}  // namespace

/* virtualAllocPages (0x501110): the port's pages for `bytes` -- rounded up to
 * whole pages there (the page's size asked the first time) -- read and
 * written; their address, or 0. */
u32 host::allocatePages(App* app, u32& bytes)
{
    if (at(app, kPageSize) == 0)
        put(app, kPageSize, os::memory::kPageSize);
    const u32 page = at(app, kPageSize);
    // cdq; idiv: worked in 64 bits, as the game's code does.
    const std::int64_t dividend = s32(bytes + page - 1);
    const u32 rounded = u32(dividend / std::int64_t(s32(page))) * page;
    bytes = rounded;
    return os::memory::allocate(app, rounded);
}

/* The same of the size at `bytes` in the game's memory. */
u32 allocatePages(App* app, u32 bytes)
{
    return host::allocatePages(app, *&app->getMemory<u32>(bytes));
}

namespace
{

/* virtualFreePages (0x501180): the pages at `pages` given back; 1. */
u32 freePages(App* app, u32 pages)
{
    NFS2_USE(app);
    os::memory::release(pages);
    return 1;
}

/* What touchMemoryPages leaves: in eax the pages' count (or what the last
 * call left, or the start, when there is not a page to go over); in ebx the
 * page past the last gone over (or the memory there is); in edx the last
 * count down (or the remainder, or the bytes held to the memory). */
struct Touched
{
    u32 result;
    u32 end;
    u32 left;
};

/* touchMemoryPages (0x5011a0, EA's touchmempages): the pages of `bytes`
 * from `start` -- no more than the memory there is ([0x5678a4], asked of
 * the game the first time) -- gone over to have them in memory; its loops
 * count, but touch nothing.  An Error if the page's size is not known yet
 * (initmemman not called). */
Touched touchPages(App* app, u32 start, u32 bytes)
{
    u32 result = start;
    if (at(app, kPageSize) == 0)
    {
        const u32 stopped = error(app, kTouchmemC, kTouchMemPagesName, 0x32, {kTouchMemFirst});
        result = stopped;
    }
    if (at(app, kPhysicalMemory) == 0)
    {
        const u32 memory = ea::physicalBytes(app);
        put(app, kPhysicalMemory, memory);
        result = memory;
    }
    u32 end = at(app, kPhysicalMemory);
    const u32 page = at(app, kPageSize);
    if (s32(bytes) > s32(end))
        bytes = end;
    if (s32(bytes) >= s32(page))
    {
        end = (start + page - 1) & ~(page - 1);
        // cdq; idiv: worked in 64 bits, as the game's code does.
        const std::int64_t dividend = s32(bytes - (end - start) + (page - 1));
        const u32 pages = u32(dividend / std::int64_t(s32(page)));
        bytes = u32(dividend % std::int64_t(s32(page)));
        result = pages;
        for (u32 i = 0; s32(i) < s32(pages); ++i)
        {
            bytes = end;
            if (end >= start)
            {
                u32 count = 0;
                do
                {
                    ++count;
                    bytes -= page;
                } while (s32(count) < 0x20 && bytes >= start);
            }
            end += page;
        }
    }
    put(app, kPageSize, page);
    return Touched{result, end, bytes};
}

/* isSlash (0x4e2eb0): whether `c` is a slash, \ or /. */
bool isSlashChar(u8 c)
{
    return c == '\\' || c == '/';
}

/* From `place` to the first slash, or to the string's last character. */
char* toSlash(char* place)
{
    for (;;)
    {
        if (isSlashChar(u8(*place)))
            return place;
        const u8 next = u8(place[1]);
        ++place;
        if (next == 0)
            return place;
    }
}

/* volumeRoot (0x4e2ed0): the root of `path` to `root`: the path copied (at
 * most 0x104 bytes, memmove) and cut after the share of a \\server\share,
 * or else after its first slash -- or its last character, with none.  Where
 * the root ends: its ending put after it. */
char* rootOf(const char* path, char* root)
{
    *root = 0;
    const std::size_t length = std::strlen(path) + 1;
    std::memmove(root, path, length < kMaxPath ? length : kMaxPath);
    // A \\ looked for, a byte on at a time.
    char* place = root;
    if (*root != 0)
    {
        for (;;)
        {
            if (isSlashChar(u8(place[0])) && isSlashChar(u8(place[1])))
                break;
            const u8 next = u8(place[1]);
            ++place;
            if (next == 0)
                break;
        }
    }
    if (*place == 0)
    {
        // None: cut after the first slash.
        place = root;
        if (*root != 0)
            place = toSlash(root);
        place[1] = 0;
        return place;
    }
    // The server's name passed over, then the share's.
    place += 2;
    if (*place != 0)
        place = toSlash(place);
    if (*place != 0)
        ++place;
    while (*place != 0 && !isSlashChar(u8(*place)))
        ++place;
    place[1] = 0;
    return place;
}

/* fullPathName (0x4e2fd0): the full path of `path` to `out` (all of it,
 * whatever `room` says) -- the path in capitals where its volume does not
 * keep their case, and the file's name as the directory has it where the
 * volume keeps no Unicode names -- and 1.  The port has one volume, which
 * keeps both (os::files::kVolume).  The code's frame keeps the volume's
 * root, 0x110 bytes. */
u32 fullPath(App* app, u32 path, u32 out, u32 room)
{
    NFS2_USE(room);
    char root[0x110];
    const os::files::FullPath full = os::files::fullPath(arena::text(app, path));
    arena::putText(app, out, full.path.c_str());
    rootOf(arena::text(app, out), root);
    const os::files::Volume& volume = os::files::kVolume;
    if (!volume.keepsCase)
        os::text::upper(arena::memory(app, out));
    if (!volume.unicodeNames)
    {
        os::files::Found found;
        if (const auto search = os::files::findFirst(app, arena::text(app, path), found))
        {
            os::files::findClose(*search);
            arena::putText(app, out + full.nameAt, found.name.c_str());
        }
    }
    return 1;
}

/* driveOfPath (0x4e3120): the drive of `path`: its full path (or the
 * directory's, not found) cut to its root at `root`, looked for among
 * Windows' drives; the drive's letter, or that of the first after the last
 * there is, or 0 past Z.  Its buffers Windows' pages (virtualAllocPages, the
 * frame's word their size). */
u32 driveOf(App* app, u32 path, u32 root)
{
    u32 bytes = 0x1000;
    u32 buffer = host::allocatePages(app, bytes);
    const u32 full = fullPath(app, path, buffer, 0xfff);
    if (full == 0)
        currentDirectory(app, buffer);
    rootOf(arena::text(app, buffer), arena::memory(app, root));
    // The port's drives' list, as long as it counts it (its letters), and their bits.
    const u32 needed = u32(std::strlen(os::files::kDriveList));
    if (s32(needed) > 0xfff)
    {
        freePages(app, buffer);
        bytes = needed + 1;
        buffer = host::allocatePages(app, bytes);
    }
    arena::putText(app, buffer, os::files::kDriveList);
    const u32 drives = os::files::kDriveBits;
    u32 index = 0;
    u32 name = buffer;
    if (byte(app, name) != 0)
    {
        for (;;)
        {
            if ((drives & (1u << (index & 0x1f))) != 0)
            {
                if (crt::stricmp(app, name, root) == 0)
                    break;
                name += lengthOf(app, name) + 1;
            }
            ++index;
            if (s32(index) >= 0x20 || byte(app, name) == 0)
                break;
        }
    }
    freePages(app, buffer);
    return s32(index) >= 0x20 ? 0 : index + 'A';
}

/* driveLetter (0x4e3250): the drive letter of `path` (none: the
 * directory's, "."), from its full path -- in capitals -- if it starts X:;
 * 0 if not, or if the path has a |.  The path's text, the game's memory's or
 * a host string (none for null). */
u32 letterOf(App* app, const char* path)
{
    for (const char* place = path; place != nullptr; ++place)
    {
        const char c = *place;
        if (c == '|')
            return 0;
        if (c == 0)
            break;
    }
    std::string full = os::files::fullPath(path != nullptr ? path : arena::text(app, kNoPath)).path;
    os::text::upper(full.data());
    if (full.size() <= 1 || full[1] != ':')
        return 0;
    return u8(full[0]);
}

/* diskFreeBytes (0x4e32e0): the bytes free on the volume whose root is at
 * `root` -- the clusters free, their sectors, the sectors' bytes: the port's
 * one volume's. */
u32 bytesFree(App* app, u32 root)
{
    NFS2_USE(app);
    NFS2_USE(root);
    const os::files::Volume& volume = os::files::kVolume;
    return volume.freeClusters * volume.sectorsPerCluster * volume.bytesPerSector;
}

/* driveNumber (0x4e3330): the drive of `path` by its number, 1 for A:
 * (driveLetter); 0 for none.  The path's text, as driveLetter's. */
u32 numberOf(App* app, const char* path)
{
    const u32 letter = letterOf(app, path);
    if (letter == 0)
        return letter;
    return letter - 0x40;
}

/* setDirectory (0x4e3340, EA's setdirectory): the current directory set to
 * `path`; 1 (the port's never fails to be set: the Error the code has for
 * that is not reached). */
u32 changeDirectory(App* app, u32 path)
{
    os::files::setCurrentDirectory(arena::text(app, path));
    return 1;
}

}  // namespace

/* getDirectory (0x4e33a0, EA's getdirectory): the current directory to
 * `buffer` (0x1ff bytes there): its length, or an Error's answer if it
 * cannot be had or is longer. */
u32 currentDirectory(App* app, u32 buffer)
{
    std::string directory;
    const u32 answer = host::currentDirectory(app, directory);
    arena::putText(app, buffer, directory.c_str());
    return answer;
}

u32 host::currentDirectory(App* app, std::string& directory)
{
    // All of it, however long: the length says whether it fitted.
    directory = os::files::currentDirectory();
    const u32 length = u32(directory.size());
    if (length != 0 && length <= 0x1ff)
        return length;
    return error(app, kFileC, kGetDirectoryName, 0xe9, {kGetDirectoryFailed, length});
}

namespace
{

/* closeAllHandles (0x4e34c0): the handles' table gone, if there is one:
 * every handle open closed under its lock, its pages given back, the
 * drives' locks and its own freed. */
void closeTable(App* app)
{
    if (at(app, kHandles) == 0)
        return;
    os::locks::enter(app, at(app, kHandlesLock));
    if (s32(at(app, kHandleCount)) > 0)
    {
        u32 index = 0;
        do
        {
            if (byte(app, slotAt(app, index) + kInUse) != 0)
                closeSlot(app, ~index);
            ++index;
        } while (s32(index) < s32(at(app, kHandleCount)));
    }
    freePages(app, at(app, kHandles));
    put(app, kHandles, 0);
    for (u32 offset = 0; offset != kDriveLocksBytes; offset += 4)
    {
        const u32 lock = at(app, kDriveLocks + offset);
        if (lock != 0)
        {
            ea::lockFreed(app, lock);
            put(app, kDriveLocks + offset, 0);
        }
    }
    os::locks::leave(app, at(app, kHandlesLock));
    ea::lockFreed(app, at(app, kHandlesLock));
    put(app, kHandlesLock, 0);
}

/* initHandles (0x4e3430): the handles' table made anew for `count`
 * handles (0: 0x40): its lock made the first time, the table there closed
 * (closeAllHandles -- which frees the lock, left 0 for the rest), Windows'
 * pages taken for it under the lock (virtualAllocPages, the frame's word
 * their size), it and the drives' locks cleared.  Gives the value
 * result through LeaveCriticalSection. */
u32 makeTable(App* app, u32 count, u32 fallback)
{
    u32 result = fallback;  // the value the code is called with
    if (at(app, kHandlesLock) == 0)
    {
        const u32 lock = ea::newLock(app);
        put(app, kHandlesLock, lock);
    }
    if (at(app, kHandles) != 0)
        closeTable(app);
    os::locks::enter(app, at(app, kHandlesLock));
    if (count == 0)
        count = kDefaultHandles;
    u32 bytes = count << kSlotShift;
    const u32 table = host::allocatePages(app, bytes);
    put(app, kHandles, table);
    put(app, kHandleCount, count);
    if (table != 0)
    {
        ea::clearBytes(app, table, bytes);
        ea::clearBytes(app, kDriveLocks, kDriveLocksBytes);
        result = kDriveLocks + kDriveLocksBytes;  // past what the fill cleared, where the fill stopped
    }
    // LeaveCriticalSection keeps the result value: the count the code is called with, or where the fill stopped.
    os::locks::leave(app, at(app, kHandlesLock));
    return result;
}

/* takeHandleSlot (0x4e3570): a slot of the table taken, under its lock (the
 * table made first if there is none): the first not in use, cleared, in
 * use; its index -- the count of handles, none free. */
u32 takeSlot(App* app)
{
    if (at(app, kHandles) == 0)
        makeTable(app, 0, 0);
    os::locks::enter(app, at(app, kHandlesLock));
    const u32 count = at(app, kHandleCount);
    u32 index = 0;
    if (s32(count) > 0)
    {
        const u32 table = at(app, kHandles), end = count << kSlotShift;
        for (u32 offset = 0; byte(app, table + offset + kInUse) != 0;)
        {
            offset += kSlotBytes;
            ++index;
            if (s32(offset) >= s32(end))
                break;
        }
    }
    if (s32(index) < s32(at(app, kHandleCount)))
    {
        ea::clearBytes(app, slotAt(app, index), kSlotBytes);
        putByte(app, slotAt(app, index) + kInUse, 1);
    }
    os::locks::leave(app, at(app, kHandlesLock));
    return index;
}

/* deleteFile (0x4e3600): the file named `name` deleted; 1, or 0 if it
 * cannot be. */
u32 removeFile(App* app, u32 name)
{
    return os::files::remove(arena::text(app, name)) ? 1 : 0;
}

/* openFileHandle (0x4e3620): the file named `name` opened as `flags` say,
 * in a slot of the table (takeHandleSlot), its handle to *handleOut (0
 * till then): under its drive's lock -- made the first time -- the host's file
 * made or opened, its block `block` rounded up to the volume's sectors (none
 * asked: 0x4000), its length; copied into memory if asked to be mapped
 * (0x800, kept only if it is; the mapping's word left 0).  1 if opened;
 * else 0 and reported.  How it
 * is opened: +1 read, +2 written, +0x10 made, +0x20 emptied; the sharing
 * (+4, +8) and Windows' ways of buffering (0x100 to 0x400) mean nothing to
 * the port.  The name's text, the game's memory's or a host string: nothing
 * of the game's takes it by address. */
u32 openFile(App* app, const char* name, u32 flags, u32 block, u32* handleOut)
{
    const u32 taken = takeSlot(app);
    const u32 index = taken;
    *handleOut = 0;
    if (s32(index) < 0 || s32(index) >= s32(at(app, kHandleCount)))
        return 0;
    const u8 how = u8(flags), windowsHow = u8(flags >> 8);
    using os::files::Access;
    using os::files::Create;
    // Neither read nor written is read.
    const Access access = (how & 3) == 3 ? Access::readWrite : (how & 2) ? Access::write : Access::read;
    Create creation;
    if (how & 0x10)
        creation = (how & 0x20) ? Create::createAlways : Create::createNew;
    else
        creation = (how & 0x20) ? Create::truncateExisting : Create::openExisting;
    put(app, slotAt(app, index) + kHow, flags);
    const u32 drive = numberOf(app, name);
    putByte(app, slotAt(app, index) + kDrive, u8(drive));
    if (driveLock(app, drive) == 0)
    {
        const u32 lock = ea::newLock(app);
        put(app, kDriveLocks + drive * 4, lock);
    }
    os::locks::enter(app, driveLock(app, drive));
    const std::optional<os::Handle> file = os::files::open(app, name, access, creation);
    const u32 slot = slotAt(app, index);
    put(app, slot + kFile, file.value_or(kNone));
    u32 opened = 0;
    if (!file)
    {
        reportLastError(app, kCreateFileFailed);
        putByte(app, slotAt(app, index) + kInUse, 0);
    }
    else
    {
        const u32 sector = block != 0 ? os::files::kVolume.bytesPerSector : 0;
        if (sector != 0)
            put(app, slot + kBlock, block > sector ? (block + sector - 1) / sector * sector : sector);
        else
            put(app, slotAt(app, index) + kBlock, kDefaultBlock);
        put(app, slotAt(app, index) + kLength, os::files::size(app, *file).value_or(0xffffffff));
        bool mapped = false;
        if (windowsHow & kMappedHigh)
        {
            const u32 copy = os::files::copyToMemory(app, *file, at(app, slotAt(app, index) + kLength));
            put(app, slotAt(app, index) + kMemory, copy);
            mapped = at(app, slotAt(app, index) + kMemory) != 0;
        }
        if (!mapped)
        {
            const u32 high = slotAt(app, index) + kHow + 1;
            putByte(app, high, byte(app, high) & u8(~kMappedHigh));
        }
        *handleOut = index;
        *handleOut = ~index;
        opened = 1;
    }
    os::locks::leave(app, driveLock(app, drive));
    return opened;
}

/* handleInfo (0x4e3980): what handle `handle` is: how it was opened to
 * *howOut, its block to *blockOut, its length to *lengthOut, and the bytes
 * free on its drive to *freeOut (each may be null) -- the clusters free by
 * the sectors' bytes, not by the cluster's: the port's one volume's.  1 if
 * told, 0 if the handle is not open. */
u32 infoOf(App* app, u32 handle, u32* howOut, u32* blockOut, u32* lengthOut, u32* freeOut)
{
    const std::optional<u32> index = openIndexOf(app, handle);
    if (!index)
        return 0;
    const u32 drive = byte(app, slotAt(app, *index) + kDrive);
    os::locks::enter(app, driveLock(app, drive));
    if (howOut != nullptr)
        *howOut = at(app, slotAt(app, *index) + kHow);
    if (blockOut != nullptr)
        *blockOut = at(app, slotAt(app, *index) + kBlock);
    if (lengthOut != nullptr)
        *lengthOut = at(app, slotAt(app, *index) + kLength);
    const u32 told = 1;
    if (freeOut != nullptr)
        *freeOut = os::files::kVolume.freeClusters * os::files::kVolume.bytesPerSector;
    os::locks::leave(app, driveLock(app, drive));
    return told;
}

/* The other threads' turn between two blocks, as a sleep of 0 ms gives it, but for the stop: a thread asked
 * to stop ends at the drive's lock given back, not here, where it would keep the lock for good. */
void letOthersRun(App* app)
{
    app->unlockContext();
    SDL_Delay(0);
    app->lockContext();
}

/* readHandleBytes (0x4e3ae0): `count` bytes of handle `handle` read to
 * `buffer` -- no more than are left of it -- a block at a time, from its
 * memory if it is mapped (memmove), under its drive's lock (+2 set while;
 * cleared from elsewhere, the read stops).  How many were read (0 if it is
 * not open, or reported on an error). */
u32 readBytes(App* app, u32 handle, u8* buffer, u32 count)
{
    u32 got = 0;  // how many a block's read took
    const std::optional<u32> index = openIndexOf(app, handle);
    if (!index)
        return 0;
    const u32 offset = *index << kSlotShift;
    const u32 drive = byte(app, slotAt(app, *index) + kDrive);
    os::locks::enter(app, driveLock(app, drive));
    u32 slot = at(app, kHandles) + offset;
    if (s32(at(app, slot + kPlace)) > s32(at(app, slot + kLength)))
        put(app, slot + kPlace, at(app, slot + kLength));
    slot = at(app, kHandles) + offset;
    if (s32(at(app, slot + kPlace) + count) > s32(at(app, slot + kLength)))
        count = at(app, slot + kLength) - at(app, slot + kPlace);
    slot = at(app, kHandles) + offset;
    u32 block = at(app, slot + kBlock);
    putByte(app, slot + kReading, 1);
    u32 total = 0;
    while (count != 0)
    {
        if (byte(app, at(app, kHandles) + offset + kReading) == 0)
            break;
        if (block > count)
            block = count;
        slot = at(app, kHandles) + offset;
        const u32 memory = at(app, slot + kMemory);
        if (memory != 0)
        {
            std::memmove(buffer, arena::memory(app, at(app, slot + kPlace) + memory), block);
            got = block;
            letOthersRun(app);
        }
        else if (!os::files::read(app, at(app, slot + kFile), buffer, block, got))
        {
            // Not a read under way (the port's never are): reported, nothing read.
            reportError(app, kReadFileFailed, 0);
            total = 0;
            break;
        }
        slot = at(app, kHandles) + offset;
        const u32 place = at(app, slot + kPlace) + got;
        put(app, slot + kPlace, place);
        total += got;
        buffer += got;
        if (s32(place) > s32(at(app, slot + kLength)))
            put(app, slot + kPlace, at(app, slot + kLength));
        if (block > got)
            break;  // fewer than asked: the end
        count -= got;
    }
    putByte(app, at(app, kHandles) + offset + kReading, 0);
    os::locks::leave(app, driveLock(app, drive));
    return total;
}

/* writeHandleBytes (0x4e3cc0): `count` bytes at `buffer` written to handle
 * `handle` a block at a time -- to its memory if it is mapped (memmove), no
 * more than its length there -- under its drive's lock, its length grown as
 * it is written past.  How many were written (0 if it is not open, or
 * reported on an error). */
u32 writeBytes(App* app, u32 handle, const u8* buffer, u32 count)
{
    u32 wrote = 0;  // how many a block's write took
    const std::optional<u32> index = openIndexOf(app, handle);
    if (!index)
        return 0;
    const u32 offset = *index << kSlotShift;
    const u32 drive = byte(app, slotAt(app, *index) + kDrive);
    os::locks::enter(app, driveLock(app, drive));
    u32 slot = at(app, kHandles) + offset;
    if (s32(at(app, slot + kPlace)) > s32(at(app, slot + kLength)))
        put(app, slot + kPlace, at(app, slot + kLength));
    slot = at(app, kHandles) + offset;
    u32 block = at(app, slot + kBlock);
    if (at(app, slot + kMemory) != 0 && s32(at(app, slot + kPlace) + count) > s32(at(app, slot + kLength)))
        count = at(app, slot + kLength) - at(app, slot + kPlace);
    u32 total = 0;
    while (count != 0)
    {
        if (block > count)
            block = count;
        slot = at(app, kHandles) + offset;
        const u32 memory = at(app, slot + kMemory);
        if (memory != 0)
        {
            std::memmove(arena::memory(app, memory + at(app, slot + kPlace)), buffer, block);
            wrote = block;
            letOthersRun(app);
        }
        else if (!os::files::write(app, at(app, slot + kFile), buffer, block, wrote))
        {
            // Not a write under way (the port's never are): reported, nothing written.
            reportError(app, kWriteFileFailed, 0);
            total = 0;
            break;
        }
        slot = at(app, kHandles) + offset;
        put(app, slot + kPlace, at(app, slot + kPlace) + wrote);
        total += wrote;
        buffer += wrote;
        if (block > wrote)
            count = 0;  // fewer than asked: no more
        else
            count -= wrote;
        slot = at(app, kHandles) + offset;
        if (s32(at(app, slot + kPlace)) > s32(at(app, slot + kLength)))
            put(app, slot + kLength, at(app, slot + kPlace));
    }
    os::locks::leave(app, driveLock(app, drive));
    return total;
}

/* seekHandleTo (0x4e3e60): handle `handle` sought to `to`, kept within its
 * length, under its drive's lock -- the file itself too unless it is mapped;
 * then 1.  For a mapped one (a big file's entry in memory, bigFileOpenEntry)
 * the code gives back a local it never sets, what the call before left on the
 * stack; the port gives 1, the place kept within the length as for a file.
 * 0 if it is not open. */
u32 seekTo(App* app, u32 handle, u32 to)
{
    u32 sought = 1;
    const std::optional<u32> index = openIndexOf(app, handle);
    if (!index)
        return 0;
    const u32 drive = byte(app, slotAt(app, *index) + kDrive);
    os::locks::enter(app, driveLock(app, drive));
    u32 slot = slotAt(app, *index);
    const u32 length = at(app, slot + kLength);
    put(app, slot + kPlace, to);
    if (s32(to) > s32(length))
        put(app, slot + kPlace, length);
    else if (s32(to) < 0)
        put(app, slot + kPlace, 0);
    slot = slotAt(app, *index);
    if (at(app, slot + kMemory) == 0)
    {
        const u32 place = os::files::seek(app, at(app, slot + kFile), s32(at(app, slot + kPlace)), os::files::From::start)
                              .value_or(0xffffffff);
        put(app, slotAt(app, *index) + kPlace, place);
    }
    os::locks::leave(app, driveLock(app, drive));
    return sought;
}

/* handlePosition (0x4e3f30): where handle `handle` is: the file asked
 * unless it is mapped (an error reported, 0); 0 if it is not open. */
u32 placeOf(App* app, u32 handle)
{
    const std::optional<u32> index = openIndexOf(app, handle);
    if (!index)
        return 0;
    const u32 slot = slotAt(app, *index);
    if (at(app, slot + kMemory) == 0)
    {
        const std::optional<u32> place = os::files::seek(app, at(app, slot + kFile), 0, os::files::From::current);
        put(app, slotAt(app, *index) + kPlace, place.value_or(kNone));
        if (!place)
        {
            reportLastError(app, kSetFilePointerFailed);
            put(app, slotAt(app, *index) + kPlace, 0);
        }
    }
    return at(app, slotAt(app, *index) + kPlace);
}

/* openMemoryHandle (0x4e4140): `length` bytes at `memory` taken as a file,
 * mapped (0x800) on drive `drive` -- its lock made the first time -- read
 * and written by blocks of `block` (0: 0x4000), no file nor mapping (-1);
 * its handle to *handleOut.  1 if a slot was free, else 0. */
u32 openMemory(App* app, u32 memory, u32 length, u32 drive, u32 block, u32* handleOut)
{
    const u32 taken = takeSlot(app);
    const u32 index = taken;
    if (s32(index) < 0 || s32(index) >= s32(at(app, kHandleCount)))
        return 0;
    if (driveLock(app, drive) == 0)
    {
        const u32 lock = ea::newLock(app);
        put(app, kDriveLocks + drive * 4, lock);
    }
    u32 slot = slotAt(app, index);
    put(app, slot + kFile, kNone);
    put(app, slot + kHow, kMapped);
    putByte(app, slot + kDrive, u8(drive));
    if (block == 0)
        block = kDefaultBlock;
    slot = slotAt(app, index);
    put(app, slot + kMapping, kNone);
    put(app, slot + kPlace, 0);
    put(app, slot + kBlock, block);
    put(app, slot + kMemory, memory);
    put(app, slot + kLength, length);
    *handleOut = index;
    *handleOut = ~index;
    return 1;
}

}  // namespace

/* closeHandle (0x4e2da0, EA's closehandle): checked for a surface locked,
 * then handle `handle` closed (closeHandleSlot); 1 if it was open. */
u32 closeChecked(App* app, u32 handle)
{
    where(app, kFileioC, kLibCloseHandleName, 0x19d);
    surfaceUnlocked(app, kCloseHandleName);
    return closeSlot(app, handle);
}

namespace
{

/* readHandle and writeHandle: `name` of win\fileio.c's at `line` checked
 * for a surface locked, then `count` bytes of handle `handle` read to or
 * written from `buffer`; how many. */
template <typename Buffer>
u32 transferChecked(App* app, u32 handle, Buffer buffer, u32 count, u32 name, u32 line,
                       u32 (*transfer)(App*, u32, Buffer, u32))
{
    where(app, kFileioC, name, line);
    surfaceUnlocked(app, name);
    return transfer(app, handle, buffer, count);
}

/* *word set to `value` where the caller handed a word for it.  For none (null) the code puts it
 * in a word of its own frame instead, which nothing reads after. */
void putAsked(u32* word, u32 value)
{
    if (word != nullptr)
        *word = value;
}

}  // namespace

/* seekHandle (0x4e2e60, EA's seekhandle): checked for a surface locked,
 * then handle `handle` sought to `to` (seekHandleTo); where it is then
 * (handlePosition), or 0 if it is not open. */
u32 seekChecked(App* app, u32 handle, u32 to)
{
    where(app, kFileioC, kSeekHandleName, 0x219);
    surfaceUnlocked(app, kSeekHandleName);
    const u32 sought = seekTo(app, handle, to);
    if (sought == 0)
        return sought;
    return placeOf(app, handle);
}

namespace
{

/* openHandle (0x4e28d0, EA's openhandle): the file named `name` opened to
 * read (0x205), its handle to *handleOut, its length to *lengthOut, where it
 * starts in it to *startOut (0; either may be null: the code's own words
 * then, which nothing reads, so nothing is put there).  1 if opened, else 0 -- and
 * with [0x56440c] set, an Error.  The name's text, and where the game's
 * memory holds it: 0 for a host string, which Error, which takes its words by
 * address, has in the arena (LocalText) until it has a host form. */
u32 readOpened(App* app, const char* name, u32 nameAt, u32* handleOut, u32* startOut,
                  u32* lengthOut)
{
    where(app, kFileioC, kOpenHandleName, 0x9b);
    surfaceUnlocked(app, kOpenHandleName);
    putAsked(lengthOut, 0);
    putAsked(startOut, 0);
    const u32 opened = openFile(app, name, kOpenFlags, 0, handleOut);
    if (opened != 0)
    {
        const u32 told = infoOf(app, *handleOut, nullptr, nullptr, lengthOut, nullptr);
        if (told != 0)
            return 1;
        if (at(app, kErrorsFatal) != 0)
        {
            const arena::LocalText named(app, name, nameAt);
            error(app, kFileioC, kOpenHandleName, 0xc1, {kInfoFailed, named.address()});
        }
        closeSlot(app, *handleOut);
        *handleOut = 0;
        putAsked(lengthOut, 0);
        return 0;
    }
    if (at(app, kErrorsFatal) != 0)
    {
        const arena::LocalText named(app, name, nameAt);
        error(app, kFileioC, kOpenHandleName, 0xba, {kOpenFailed, named.address()});
    }
    return 0;
}

}  // namespace

/* openHandle (readOpened) of the name at `name`, its words at the addresses handed. */
u32 openToRead(App* app, u32 name, u32 handleOut, u32 startOut, u32 lengthOut)
{
    return readOpened(app, arena::text(app, name), name, wordOf(app, handleOut), wordAt(app, startOut),
                      wordAt(app, lengthOut));
}

/* The same into host words. */
u32 openedToRead(App* app, u32 name, u32* handleOut, u32* startOut, u32* lengthOut)
{
    return readOpened(app, arena::text(app, name), name, handleOut, startOut, lengthOut);
}

/* The same of a host string. */
u32 host::openToRead(App* app, const char* name, u32 handleOut, u32 startOut, u32 lengthOut)
{
    return readOpened(app, name, 0, wordOf(app, handleOut), wordAt(app, startOut), wordAt(app, lengthOut));
}

/* And into host words. */
u32 host::openedToRead(App* app, const char* name, u32* handleOut, u32* startOut,
                          u32* lengthOut)
{
    return readOpened(app, name, 0, handleOut, startOut, lengthOut);
}

namespace
{

/* openHandleErrorsAs (0x4e2ab0): openHandle (into host words) with [0x56440c]
 * -- an Error if it fails -- as `errorsAs` says for the call. */
u32 openErrorsAs(App* app, u32 name, u32* handleOut, u32* startOut, u32* lengthOut,
                    u32 errorsAs)
{
    const u32 saved = at(app, kErrorsFatal);
    put(app, kErrorsFatal, errorsAs);
    const u32 opened = ea::openedToRead(app, name, handleOut, startOut, lengthOut);
    put(app, kErrorsFatal, saved);
    return opened;
}

}  // namespace

/* openHandleToWrite (0x4e2ae0, EA's openhandlew): the file named `name`
 * opened to write -- made anew (0x232) -- its handle to *handleOut, its
 * length to *lengthOut and 0 to *startOut (either may be null: the code's
 * own words then, which nothing reads, so nothing is put there).  1 if
 * opened, else 0; a file opened that tells nothing of itself closed again.
 * The name's text, the game's memory's or a host string: nothing of the
 * game's takes it by address. */
u32 host::openedToWrite(App* app, const char* name, u32* handleOut, u32* startOut,
                           u32* lengthOut)
{
    put(app, kWhereFile, kFileioC);
    put(app, kWhereLine, 0xdf);
    put(app, kWhereFunction, kOpenHandleWName);
    surfaceUnlocked(app, kOpenHandleWName);
    const u32 opened = openFile(app, name, kWriteFlags, 0, handleOut);
    u32 result = 0;
    if (opened == 0)
    {
        *handleOut = 0;
        putAsked(lengthOut, 0);
    }
    else
    {
        const u32 told = infoOf(app, *handleOut, nullptr, nullptr, lengthOut, nullptr);
        if (told != 0)
            result = 1;
        else
        {
            closeSlot(app, *handleOut);
            *handleOut = 0;
            putAsked(lengthOut, 0);
        }
    }
    putAsked(startOut, 0);
    return result;
}

/* The same of the name at `name`, its words at the addresses handed. */
u32 openToWrite(App* app, u32 name, u32 handleOut, u32 startOut, u32 lengthOut)
{
    return host::openedToWrite(app, arena::text(app, name), wordOf(app, handleOut), wordAt(app, startOut),
                               wordAt(app, lengthOut));
}

/* And of a host string. */
u32 host::openToWrite(App* app, const char* name, u32 handleOut, u32 startOut,
                         u32 lengthOut)
{
    return host::openedToWrite(app, name, wordOf(app, handleOut), wordAt(app, startOut), wordAt(app, lengthOut));
}

namespace
{

/* openMapHandle (0x4e2ba0, EA's openmaphandle): the file named `name`
 * opened mapped into memory (0x805), its handle to *handleOut, its length
 * to *lengthOut, 0 to *startOut (either may be null: the code's own words
 * then, which nothing reads, so nothing is put there); where it is mapped,
 * or 0. */
u32 openMapped(App* app, u32 name, u32* handleOut, u32* startOut, u32* lengthOut)
{
    where(app, kFileioC, kOpenMapHandleName, 0x141);
    surfaceUnlocked(app, kOpenHandleAName);
    putAsked(lengthOut, 0);
    putAsked(startOut, 0);
    const u32 opened = openFile(app, arena::text(app, name), kMapFlags, 0, handleOut);
    if (opened != 0)
    {
        const u32 told = infoOf(app, *handleOut, nullptr, nullptr, lengthOut, nullptr);
        if (told != 0)
            return memoryOf(app, *handleOut);
        if (at(app, kErrorsFatal) != 0)
            error(app, kFileioC, kOpenMapHandleName, 0x150, {kMapInfoFailed, name});
        closeSlot(app, *handleOut);
        *handleOut = 0;
        putAsked(lengthOut, 0);
        return 0;
    }
    if (at(app, kErrorsFatal) != 0)
        error(app, kFileioC, kOpenMapHandleName, 0x162, {kMapOpenFailed, name});
    return 0;
}

/* openBlockHandle (0x501270, EA's openblockhandle): the file named `name`
 * opened to read (0x205), its handle to *handleOut, its block to *blockOut,
 * its length to *lengthOut and 0 to *startOut.  1 if opened, else 0 -- an
 * Error with [0x56440c] set. */
u32 openBlocks(App* app, u32 name, u32* handleOut, u32* startOut, u32* lengthOut,
                  u32* blockOut)
{
    const u32 opened = openFile(app, arena::text(app, name), kOpenFlags, 0, handleOut);
    if (opened == 0)
    {
        if (at(app, kErrorsFatal) != 0)
            error(app, kBlockioC, kOpenBlockHandleName, 0x52, {kBlockOpenFailed, name});
        *handleOut = 0;
        return 0;
    }
    const u32 told = infoOf(app, *handleOut, nullptr, blockOut, lengthOut, nullptr);
    if (told != 0)
    {
        *startOut = 0;
        return 1;
    }
    if (at(app, kErrorsFatal) != 0)
        error(app, kBlockioC, kOpenBlockHandleName, 0x58, {kBlockInfoFailed, name});
    closeSlot(app, *handleOut);
    *handleOut = 0;
    return 0;
}

/* blockHandleFile (0x501360, EA's blockhandlefile): not supported -- an
 * Error, and 0. */
u32 noBlockFile(App* app)
{
    error(app, kBlockioC, kBlockHandleFileName, 0x66, {kBlockFileUnsupported});
    return 0;
}

/* readBlockHandle (0x5013b0, EA's readblockhandle): `blocks` blocks of
 * handle `handle` read to `buffer` (readHandleBytes), its block told into
 * the code's frame (handleInfo); the bytes read, 0 if the handle tells
 * nothing (an Error with [0x56440c] set). */
u32 readBlocks(App* app, u32 handle, u8* buffer, u32 blocks)
{
    u32 block = 0;
    const u32 told = infoOf(app, handle, nullptr, &block, nullptr, nullptr);
    if (told == 0)
    {
        if (at(app, kErrorsFatal) != 0)
            error(app, kBlockioC, kReadBlockHandleName, 0xd6, {kBlockReadFailed});
        return 0;
    }
    return readBytes(app, handle, buffer, block * blocks);
}

/* seekBlockHandle (0x501450, EA's seekblockhandle): handle `handle` sought
 * to `to` (seekHandleTo) -- an Error if it is not open -- and where it is
 * (handlePosition). */
u32 seekBlocks(App* app, u32 handle, u32 to)
{
    const u32 sought = seekTo(app, handle, to);
    if (sought == 0)
    {
        error(app, kBlockioC, kSeekBlockHandleName, 0x115, {kBlockSeekFailed});
    }
    return placeOf(app, handle);
}

}  // namespace

/* readHandle's core (0x4e2de0): transferChecked of readBytes, as
 * win\fileio.c's readhandle at its line, into the host's `buffer`. */
u32 host::readChecked(App* app, u32 handle, void* buffer, u32 count)
{
    return transferChecked(app, handle, static_cast<u8*>(buffer), count, kReadHandleName, 0x1d4, readBytes);
}

/* The same into the game's memory at `buffer`. */
u32 readChecked(App* app, u32 handle, u32 buffer, u32 count)
{
    return host::readChecked(app, handle, bytesAt(app, buffer), count);
}

/* writeHandle's core (0x4e2e20): transferChecked of writeBytes, as
 * win\fileio.c's writehandle at its line, from the host's `buffer`. */
u32 host::writeChecked(App* app, u32 handle, const void* buffer, u32 count)
{
    return transferChecked(app, handle, static_cast<const u8*>(buffer), count, kWriteHandleName, 0x1dd,
                           writeBytes);
}

/* The same from the game's memory at `buffer`. */
u32 writeChecked(App* app, u32 handle, u32 buffer, u32 count)
{
    return host::writeChecked(app, handle, bytesAt(app, buffer), count);
}

u32 handleDriveLocked(App* app, u32 handle)
{
    return lockDriveOf(app, handle, true);
}

u32 handleDriveUnlocked(App* app, u32 handle)
{
    return lockDriveOf(app, handle, false);
}

u32 memoryOpened(App* app, u32 memory, u32 length, u32 drive, u32 block,
                                  u32 handleOut)
{
    return openMemory(app, memory, length, drive, block, wordOf(app, handleOut));
}

/* 0x501180's and 0x501050's typed cores (native_ea_files.h). */
u32 pagesFreed(App* app, u32 pages)
{
    return freePages(app, pages);
}

u32 driveNumberOf(App* app, u32 path)
{
    return numberOf(app, arena::text(app, path));
}

u32 reportedAt(App* app, u32 threshold, u32 level, u32 format, arena::Words words)
{
    return report(app, threshold, level, format, words);
}

u32 host::reportedAt(App* app, u32 threshold, u32 level, const char* format,
                                      arena::Words words)
{
    return report(app, threshold, level, format, words);
}

/* 0x5011a0's, 0x501270's, 0x4e3fe0's (0x5013a0 jumps to it), 0x5013b0's and 0x501450's typed cores
 * (native_ea_files.h). */
u32 errorsAsOpened(App* app, u32 name, u32* handleOut, u32* startOut,
                                    u32* lengthOut, u32 errorsAs)
{
    return openErrorsAs(app, name, handleOut, startOut, lengthOut, errorsAs);
}

u32 host::errorsAsOpened(App* app, const char* name, u32* handleOut, u32* startOut,
                         u32* lengthOut, u32 errorsAs)
{
    const u32 saved = at(app, kErrorsFatal);
    put(app, kErrorsFatal, errorsAs);
    const u32 opened = ea::host::openedToRead(app, name, handleOut, startOut, lengthOut);
    put(app, kErrorsFatal, saved);
    return opened;
}

u32 fileHandleOpened(App* app, u32 name, u32 flags, u32 block, u32 handleOut)
{
    return host::fileHandleOpened(app, arena::text(app, name), flags, block, handleOut);
}

u32 host::fileHandleOpened(App* app, const char* name, u32 flags, u32 block,
                                            u32 handleOut)
{
    return openFile(app, name, flags, block, wordOf(app, handleOut));
}

u32 host::fileOpened(App* app, const char* name, u32 flags, u32 block,
                                      u32* handleOut)
{
    return openFile(app, name, flags, block, handleOut);
}

u32 handleSought(App* app, u32 handle, u32 to)
{
    return seekTo(app, handle, to);
}

u32 bytesRead(App* app, u32 handle, u32 buffer, u32 count)
{
    return readBytes(app, handle, bytesAt(app, buffer), count);
}

u32 host::bytesRead(App* app, u32 handle, void* buffer, u32 count)
{
    return readBytes(app, handle, static_cast<u8*>(buffer), count);
}

u32 bytesWritten(App* app, u32 handle, u32 buffer, u32 count)
{
    return writeBytes(app, handle, bytesAt(app, buffer), count);
}

u32 host::bytesWritten(App* app, u32 handle, const void* buffer, u32 count)
{
    return writeBytes(app, handle, static_cast<const u8*>(buffer), count);
}

u32 handleInfoOf(App* app, u32 handle, u32 howOut, u32 blockOut, u32 lengthOut,
                                  u32 freeOut)
{
    return infoOf(app, handle, wordAt(app, howOut), wordAt(app, blockOut), wordAt(app, lengthOut),
                  wordAt(app, freeOut));
}

u32 host::handleInfo(App* app, u32 handle, u32* howOut, u32* blockOut,
                                      u32* lengthOut, u32* freeOut)
{
    return infoOf(app, handle, howOut, blockOut, lengthOut, freeOut);
}

u32 handleMemoryOf(App* app, u32 handle)
{
    return memoryOf(app, handle);
}

u32 fileRemoved(App* app, u32 name)
{
    return removeFile(app, name);
}

u32 handlesMade(App* app, u32 count)
{
    return makeTable(app, count, count);
}

u32 memoryTouched(App* app, u32 start, u32 bytes)
{
    const auto touched = touchPages(app, start, bytes);
    return touched.result;
}

u32 blockOpened(App* app, u32 name, u32 handleOut, u32 startOut, u32 lengthOut,
                                 u32 blockOut)
{
    return openBlocks(app, name, wordOf(app, handleOut), wordOf(app, startOut), wordAt(app, lengthOut),
                      wordAt(app, blockOut));
}

u32 host::blockOpened(App* app, u32 name, u32* handleOut, u32* startOut,
                                       u32* lengthOut, u32* blockOut)
{
    return openBlocks(app, name, handleOut, startOut, lengthOut, blockOut);
}

u32 slotClosed(App* app, u32 handle)
{
    return closeSlot(app, handle);
}

u32 blocksRead(App* app, u32 handle, u32 buffer, u32 blocks)
{
    return readBlocks(app, handle, bytesAt(app, buffer), blocks);
}

u32 host::blocksRead(App* app, u32 handle, void* buffer, u32 blocks)
{
    return readBlocks(app, handle, static_cast<u8*>(buffer), blocks);
}

u32 blocksSought(App* app, u32 handle, u32 to)
{
    return seekBlocks(app, handle, to);
}

}  // namespace ea
}  // namespace nfs3hp
