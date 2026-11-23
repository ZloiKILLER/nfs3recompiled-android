#include "crt_internal.h"
#include "game_numbers.h"
#include "native_arena.h"
#include "crt.h"
#include "os_files.h"
#include "os_system.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <bitset>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

/* The game's C library on the host's: strings, memory, characters, numbers, directories and files' names, the time,
 * the environment, errno and the console.  What the game's numbers depend on is game_numbers.h's own; the rest is libc
 * on the bytes of the game's memory (`app->getMemory`), the results the C standard gives -- with the original's small
 * differences kept where a caller could see them (strcmp's -1, 0 and 1; atoi's wrapping; a stricmp that folds A to Z
 * alone). */

namespace nfs3hp
{
namespace
{

using nfs::u32;
using nfs::u8;

char* hostBytes(nfs::App* app, u32 address)
{
    return placeOf(app, address);
}

/* Whether `a` and `b`, each `*Length` bytes from its address, share no byte and neither wraps past 4 GB. */
bool apart(u32 a, u32 aLength, u32 b, u32 bLength)
{
    const std::uint64_t aEnd = std::uint64_t(a) + aLength, bEnd = std::uint64_t(b) + bLength;
    return aEnd <= 0x100000000ull && bEnd <= 0x100000000ull && (aEnd <= b || bEnd <= a);
}

}  // namespace

/* ---- errno: the calling thread's ---- */

namespace crt
{

u32& errorNumber()
{
    thread_local u32 s_errno = 0;
    return s_errno;
}

void setErrno(u32 value)
{
    errorNumber() = value;
}

u32 setErrnoDos(u32 error)
{
    // The Windows error as the original's errno: a file not found, a name too long or one that is there already
    // by name; any other as a bad argument.
    u32 value;
    if (error == 0x7b || error == 2 || error == 3)
        value = kENOENT;
    else if (error == 0xb7)
        value = kEEXIST;
    else
        value = kEINVAL;
    errorNumber() = value;
    return 0xffffffff;
}

}  // namespace crt

/* ---- Strings and memory ---- */

nfs::u32 crt::memset(nfs::App* app, nfs::u32 buffer, nfs::u32 value, nfs::u32 count)
{
    if (count != 0)
        std::memset(hostBytes(app, buffer), int(value & 0xff), count);
    return buffer;
}

nfs::u32 crt::memmove(nfs::App* app, nfs::u32 to, nfs::u32 from, nfs::u32 count)
{
    if (count != 0)
        std::memmove(hostBytes(app, to), hostBytes(app, from), count);
    return to;
}

/* strcmp: -1, 0 or 1 as the first byte that differs, unsigned, is below or above. */
nfs::u32 crt::strcmp(nfs::App* app, nfs::u32 a, nfs::u32 b)
{
    const int d = std::strcmp(hostBytes(app, a), hostBytes(app, b));
    return d < 0 ? 0xffffffff : d > 0 ? 1 : 0;
}

/* strncmp: the first difference of unsigned bytes, or 0. */
nfs::u32 crt::strncmp(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 count)
{
    return host::strncmp(app, hostBytes(app, a), hostBytes(app, b), count);
}

nfs::u32 crt::host::strncmp(nfs::App*, const char* a, const char* b, nfs::u32 count)
{
    for (; count != 0; ++a, ++b, --count)
    {
        const u8 c = u8(*a), d = u8(*b);
        if (c != d)
            return u32(c) - u32(d);
        if (c == 0)
            break;
    }
    return 0;
}

/* _stricmp: the difference of unsigned bytes with A to Z taken as a to z and nothing else folded. */
nfs::u32 crt::stricmp(nfs::App* app, nfs::u32 a, nfs::u32 b)
{
    return host::stricmp(app, hostBytes(app, a), hostBytes(app, b));
}

nfs::u32 crt::host::stricmp(nfs::App*, const char* a, const char* b)
{
    const auto lower = [](u8 c) { return u8(c >= 'A' && c <= 'Z' ? c + 0x20 : c); };
    for (;; ++a, ++b)
    {
        const u8 c = lower(u8(*a)), d = lower(u8(*b));
        if (c != d || d == 0)
            return u32(c) - u32(d);
    }
}

/* strncpy: the string, then zeros to make up `count`.  A byte at a time, each read before it is written, where the
 * string and the buffer share a byte. */
nfs::u32 crt::strncpy(nfs::App* app, nfs::u32 buffer, nfs::u32 string, nfs::u32 count)
{
    const u32 length = u32(strnlen(hostBytes(app, string), count));
    if (apart(buffer, count, string, length + (length < count ? 1 : 0)))
    {
        std::memcpy(hostBytes(app, buffer), hostBytes(app, string), length);
        std::memset(hostBytes(app, buffer) + length, 0, count - length);
        return buffer;
    }
    u32 to = buffer, from = string;
    for (; count != 0 && arena::byte(app, from) != 0; --count)
        arena::putByte(app, to++, arena::byte(app, from++));
    for (; count != 0; --count)
        arena::putByte(app, to++, 0);
    return buffer;
}

/* strncat: at most `count` bytes of `added` after `string`, always ended. */
nfs::u32 crt::strncat(nfs::App* app, nfs::u32 string, nfs::u32 added, nfs::u32 count)
{
    u32 to = string;
    while (arena::byte(app, to) != 0)
        ++to;
    for (u32 from = added; count != 0; --count, ++to, ++from)
    {
        const u8 c = arena::byte(app, from);
        arena::putByte(app, to, c);
        if (c == 0)
            break;
    }
    arena::putByte(app, to, 0);
    return string;
}

nfs::u32 crt::strrchr(nfs::App* app, nfs::u32 string, nfs::u32 c)
{
    const char* const from = hostBytes(app, string);
    const char* const found = std::strrchr(from, int(u8(c)));
    return found != nullptr ? string + u32(found - from) : 0;
}

nfs::u32 crt::strstr(nfs::App* app, nfs::u32 string, nfs::u32 wanted)
{
    const char* const from = hostBytes(app, string);
    const char* const found = std::strstr(from, hostBytes(app, wanted));
    return found != nullptr ? string + u32(found - from) : 0;
}

/* strtok: the next token of `string` -- 0 to go on where the last call of this thread stopped -- parted by the bytes
 * of `parts`; ended in place; 0 when there is none. */
nfs::u32 crt::strtok(nfs::App* app, nfs::u32 text, nfs::u32 parts)
{
    thread_local u32 s_next = 0;
    if (text == 0)
    {
        text = s_next;
        if (text == 0)
            return 0;
    }
    std::bitset<256> parting;
    for (u32 at = parts; arena::byte(app, at) != 0; ++at)
        parting.set(arena::byte(app, at));
    while (arena::byte(app, text) != 0 && parting.test(arena::byte(app, text)))
        ++text;
    if (arena::byte(app, text) == 0)
        return 0;
    for (u32 at = text; arena::byte(app, at) != 0; ++at)
        if (parting.test(arena::byte(app, at)))
        {
            arena::putByte(app, at, 0);
            s_next = at + 1;
            return text;
        }
    s_next = 0;
    return text;
}

/* toupper and tolower: a to z and A to Z moved; anything else as it is. */
nfs::u32 crt::toupper(nfs::App*, nfs::u32 c)
{
    const nfs::s32 value = nfs::s32(c);
    return value >= 'a' && value <= 'z' ? c - 0x20 : c;
}

nfs::u32 crt::tolower(nfs::App*, nfs::u32 c)
{
    const nfs::s32 value = nfs::s32(c);
    return value >= 'A' && value <= 'Z' ? c + 0x20 : c;
}

/* atoi and atol: the game's own conversion (game_numbers.h). */
nfs::u32 crt::atoi(nfs::App* app, nfs::u32 string)
{
    return host::atoi(app, hostBytes(app, string));
}

nfs::u32 crt::host::atoi(nfs::App*, const char* string)
{
    return numbers::atoi(string);
}

/* itoa: `value` signed in base 10 -- a '-' first -- unsigned in any other, into `out`; `out`. */
char* crt::host::itoa(nfs::App*, nfs::u32 value, char* out, nfs::u32 base)
{
    char* to = out;
    if (base == 10 && nfs::s32(value) < 0)
    {
        value = 0 - value;
        *to++ = '-';
    }
    char reversed[40];
    int n = 0;
    do
    {
        reversed[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[value % base];
        value /= base;
    } while (value != 0);
    while (n != 0)
        *to++ = reversed[--n];
    *to = 0;
    return out;
}

nfs::u32 crt::itoa(nfs::App* app, nfs::u32 value, nfs::u32 out, nfs::u32 base)
{
    host::itoa(app, value, hostBytes(app, out), base);
    return out;
}

/* strtod: the number at `s` as the game's own conversion makes it (game_numbers.h); where it stopped into [end]
 * unless `end` is 0.  A number out of a double's range sets errno ERANGE. */
double crt::host::strtod(nfs::App*, const char* s, const char** end)
{
    bool range = false;
    const double d = numbers::strtod(s, end, &range);
    if (range)
        crt::setErrno(crt::kERANGE);
    return d;
}

double crt::strtod(nfs::App* app, nfs::u32 s, nfs::u32 end)
{
    const char* stopped = nullptr;
    const double d = host::strtod(app, hostBytes(app, s), &stopped);
    if (end != 0)
        arena::put(app, end, s + u32(stopped - hostBytes(app, s)));
    return d;
}

/* The long double at `value` times 10 to the `n`. */
void crt::host::ldScale10x(nfs::App*, nfs::Float80& value, nfs::u32 n)
{
    numbers::scale10(value, n);
}

/* ---- The multibyte characters: the port's text is one byte a character, no lead bytes. ---- */

nfs::u32 crt::mbslen(nfs::App* app, nfs::u32 s)
{
    return u32(std::strlen(hostBytes(app, s)));
}

nfs::u32 crt::mbstowcs(nfs::App* app, nfs::u32 to, nfs::u32 from, nfs::u32 most)
{
    u32 made = 0;
    if (to == 0)
        return u32(std::strlen(hostBytes(app, from)));
    for (; most != 0; --most, ++from, to += 2, ++made)
    {
        const u8 c = arena::byte(app, from);
        app->getMemory<nfs::u16>(to) = c;
        if (c == 0)
            break;
    }
    return made;
}

nfs::u32 crt::mbvtop(nfs::App* app, nfs::u32 c, nfs::u32 to)
{
    host::mbvtop(app, c, reinterpret_cast<unsigned char*>(hostBytes(app, to)));
    return to;
}

unsigned char* crt::host::mbvtop(nfs::App*, nfs::u32 c, unsigned char* to)
{
    if (c & 0xff00)
    {
        to[1] = u8(c);
        to[0] = u8(c >> 8);
    }
    else
        to[0] = u8(c);
    return to;
}

nfs::u32 crt::mbclen(nfs::App*, nfs::u32)
{
    return 1;
}

nfs::u32 crt::host::mbclen(nfs::App*, const unsigned char*)
{
    return 1;
}

nfs::u32 crt::mbccmp(nfs::App* app, nfs::u32 a, nfs::u32 b)
{
    return host::mbccmp(app, reinterpret_cast<const unsigned char*>(hostBytes(app, a)),
                        reinterpret_cast<const unsigned char*>(hostBytes(app, b)));
}

nfs::u32 crt::host::mbccmp(nfs::App*, const unsigned char* a, const unsigned char* b)
{
    return a[0] != b[0] ? u32(a[0]) - b[0] : 0;
}

nfs::u32 crt::mbsinc(nfs::App*, nfs::u32 p)
{
    return p + 1;
}

nfs::u32 crt::mbterm(nfs::App* app, nfs::u32 p)
{
    return arena::byte(app, p) == 0 ? 1 : 0;
}

/* ---- Files and directories, by the port's own file layer (os_files.h): each 0, or -1 and errno. ---- */

namespace
{

/* What the call gave: 0, or errno and -1. */
u32 callResult(bool succeeded)
{
    if (succeeded)
        return 0;
    crt::setErrnoDos(0);
    return 0xffffffff;
}

}  // namespace

nfs::u32 crt::host::unlink(nfs::App*, const char* path)
{
    return callResult(os::files::remove(path));
}

nfs::u32 crt::unlink(nfs::App* app, nfs::u32 path)
{
    return host::unlink(app, arena::text(app, path));
}

nfs::u32 crt::host::remove(nfs::App* app, const char* path)
{
    return host::unlink(app, path);
}

nfs::u32 crt::remove(nfs::App* app, nfs::u32 path)
{
    return unlink(app, path);
}

nfs::u32 crt::host::chdir(nfs::App*, const char* path)
{
    os::files::setCurrentDirectory(path);
    return 0;
}

nfs::u32 crt::chdir(nfs::App* app, nfs::u32 path)
{
    return host::chdir(app, arena::text(app, path));
}

nfs::u32 crt::host::rmdir(nfs::App*, const char* path)
{
    return callResult(os::files::removeDirectory(path));
}

nfs::u32 crt::rmdir(nfs::App* app, nfs::u32 path)
{
    return host::rmdir(app, arena::text(app, path));
}

nfs::u32 crt::host::mkdir(nfs::App*, const char* path)
{
    return callResult(os::files::makeDirectory(path));
}

nfs::u32 crt::mkdir(nfs::App* app, nfs::u32 path)
{
    return host::mkdir(app, arena::text(app, path));
}

/* chmod: the port keeps no attributes, so no file's can be set: always -1. */
nfs::u32 crt::host::chmod(nfs::App*, const char*, nfs::u32)
{
    return callResult(false);
}

nfs::u32 crt::chmod(nfs::App* app, nfs::u32 path, nfs::u32 mode)
{
    return host::chmod(app, arena::text(app, path), mode);
}

/* access: 0 if there is such a file; the port reports its files read-only, so asking to write one (mode 2) is refused. */
nfs::u32 crt::host::access(nfs::App*, const char* path, nfs::u32 mode)
{
    if (!os::files::isFile(path))
        return callResult(false);
    if ((mode & 2) != 0)
    {
        crt::setErrnoDos(5);  // ERROR_ACCESS_DENIED
        return 0xffffffff;
    }
    return 0;
}

nfs::u32 crt::access(nfs::App* app, nfs::u32 path, nfs::u32 mode)
{
    return host::access(app, arena::text(app, path), mode);
}

/* getcwd: the current directory into `buffer`'s `size` bytes -- or, for no buffer, into a block of `size` bytes or as
 * many as it takes -- null for none or one too small. */
char* crt::host::getcwd(nfs::App*, char* buffer, nfs::u32 size)
{
    const std::string& directory = os::files::currentDirectory();
    const u32 length = u32(directory.size());
    if (length == 0)
    {
        crt::setErrnoDos(0);
        return nullptr;
    }
    if (buffer == nullptr || length > size)
    {
        crt::setErrno(crt::kERANGE);
        return nullptr;
    }
    std::memcpy(buffer, directory.c_str(), directory.size() + 1);
    return buffer;
}

nfs::u32 crt::getcwd(nfs::App* app, nfs::u32 buffer, nfs::u32 size)
{
    if (buffer != 0)
        return host::getcwd(app, arena::memory(app, buffer), size) != nullptr ? buffer : 0;
    const std::string& directory = os::files::currentDirectory();
    if (directory.empty())
    {
        crt::setErrnoDos(0);
        return 0;
    }
    const u32 block = crt::allocate(app, std::max<u32>(size, u32(directory.size()) + 1));
    if (block == 0)
    {
        crt::setErrno(crt::kENOMEM);
        return 0;
    }
    std::memcpy(hostBytes(app, block), directory.c_str(), directory.size() + 1);
    return block;
}

/* _getdiskfree: the volume of drive `drive` into the diskfree_t at `info`: total and free clusters, sectors a cluster,
 * bytes a sector; 0.  Every drive has the port's one volume. */
nfs::u32 crt::getdiskfree(nfs::App* app, nfs::u32 drive, nfs::u32 info)
{
    return host::getdiskfree(app, drive, &app->getMemory<nfs::u32>(info));
}

/* The same into the four words at `info`. */
nfs::u32 crt::host::getdiskfree(nfs::App*, nfs::u32, nfs::u32* info)
{
    const os::files::Volume& volume = os::files::kVolume;
    info[0] = volume.totalClusters;
    info[1] = volume.freeClusters;
    info[2] = volume.sectorsPerCluster;
    info[3] = volume.bytesPerSector;
    return 0;
}

/* ---- The time ---- */

nfs::u32 crt::time(nfs::App* app, nfs::u32 timer)
{
    const u32 now = u32(std::time(nullptr));
    if (timer != 0)
        arena::put(app, timer, now);
    return now;
}

/* ---- The environment: the process's is empty.  No variable is found, and it takes none: setenv gives -1. ---- */

nfs::u32 crt::getenv(nfs::App*, nfs::u32)
{
    return 0;
}

nfs::u32 crt::setenv(nfs::App*, nfs::u32, nfs::u32, nfs::u32)
{
    return 0xffffffff;
}

nfs::u32 crt::wputenv(nfs::App*, nfs::u32)
{
    return 0xffffffff;
}

/* ---- errno's setters, for callers outside the library ---- */

nfs::u32 crt::setErrno(nfs::App*, nfs::u32 value)
{
    crt::setErrno(value);
    return 0;
}

nfs::u32 crt::setErrnoDos(nfs::App*, nfs::u32 error)
{
    return crt::setErrnoDos(error);
}

/* ---- The console: the port has none.  No key waits, none comes, what is written goes nowhere. ---- */

/* kbhit: whether a key is waiting -- none; it lets the other threads run, as a wait on the console does. */
nfs::u32 crt::kbhit(nfs::App* app)
{
    app->unlockContext();
    SDL_Delay(0);
    app->lockContext();
    app->safepoint();
    return 0;
}

nfs::u32 crt::getch(nfs::App*)
{
    return 0xffffffff;
}

/* ---- The maths ---- */

double crt::chop(nfs::App*, double value)
{
    return numbers::chop(value);
}

double crt::exponent(nfs::App*, double power)
{
    nfs::u16 status = nfs::thisThread().fenv.status.word;
    nfs::u32 error = 0;
    const double result = numbers::exp(nfs::thisThread().fenv.control.word, status, power, error);
    nfs::thisThread().fenv.status.word = status;
    if (error != 0)
        crt::setErrno(error);
    return result;
}

double crt::reportError(nfs::App* app, nfs::u32 flags, nfs::u32 a, nfs::u32 b)
{
    nfs::u32 error = 0;
    const double result = numbers::mathError(flags, app->getMemory<double>(a), app->getMemory<double>(b), error);
    crt::setErrno(error);
    return result;
}

nfs::Float crt::floored(nfs::App*, nfs::Float value)
{
    nfs::u16 status = nfs::thisThread().fenv.status.word;
    const double result = numbers::floor(nfs::thisThread().fenv.control.word, status, value);
    nfs::thisThread().fenv.status.word = status;
    return result;
}

nfs::Float crt::ceiled(nfs::App*, nfs::Float value)
{
    nfs::u16 status = nfs::thisThread().fenv.status.word;
    const double result = numbers::ceil(nfs::thisThread().fenv.control.word, status, value);
    nfs::thisThread().fenv.status.word = status;
    return result;
}

/* IF@DACOS (0x4f9482): acos of `x` under the thread's control word; its status word and errno as the
 * original's runtime leaves them. */
double crt::arcCosine(double x)
{
    nfs::u16 status = nfs::thisThread().fenv.status.word;
    nfs::u32 error = 0;
    const double result = numbers::acos(nfs::thisThread().fenv.control.word, status, x, error);
    nfs::thisThread().fenv.status.word = status;
    if (error != 0)
        crt::setErrno(error);
    return result;
}

/* ---- rand, srand and the sorts: the game's own (game_numbers.h) ---- */

nfs::u32 crt::rand(nfs::App*)
{
    return numbers::rand();
}

nfs::u32 crt::srand(nfs::App*, nfs::u32 seed)
{
    return numbers::srand(seed);
}

}  // namespace nfs3hp
