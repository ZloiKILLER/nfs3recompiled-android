#ifndef NFS3HP_CRT_H
#define NFS3HP_CRT_H

#include <cstring>
#include <initializer_list>
#include <string>

#include "native_arena.h"

/* The game's C library (crt_*.cpp), for the game's own code that calls it directly: the functions of the C
 * runtime the game was built with, as typed C++ on the host's library.  Each works on the game's memory alone: what
 * the game's code passed in registers comes as parameters and the result goes back.  Strings, memory and numbers are
 * libc's on the bytes of the game's memory (crt_string.cpp), the streams are a table of handles over the port's files
 * (crt_stream.cpp), the heap is the port's own allocator over the game's memory (crt_heap.cpp), formatted text is
 * made by the game's own rules (crt_format.cpp), and what feeds the game's numbers -- the decimal conversions,
 * rand, qsort, exp -- is game_numbers.h's.
 *
 * Each takes its arguments as C++ parameters and gives its result. */
namespace nfs3hp
{
namespace crt
{

// memset: `count` bytes at `buffer` of `value`'s low byte; the buffer.
nfs::u32 memset(nfs::App* app, nfs::u32 buffer, nfs::u32 value, nfs::u32 count);
// strcmp: -1, 0 or 1 as the first byte that differs, unsigned, is below or above.
nfs::u32 strcmp(nfs::App* app, nfs::u32 a, nfs::u32 b);
// strncmp: at most `count` bytes; the first difference of unsigned bytes, or 0.
nfs::u32 strncmp(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 count);
// _stricmp: strcmp's difference with A to Z taken as a to z.
nfs::u32 stricmp(nfs::App* app, nfs::u32 a, nfs::u32 b);
// strncpy: the string, then zeros to make up `count`; the buffer.
nfs::u32 strncpy(nfs::App* app, nfs::u32 buffer, nfs::u32 string, nfs::u32 count);
// strncat: at most `count` bytes of `added` after `string`, always ended; the string.
nfs::u32 strncat(nfs::App* app, nfs::u32 string, nfs::u32 added, nfs::u32 count);
// strrchr: where `c`'s low byte is last, the end included, or 0.
nfs::u32 strrchr(nfs::App* app, nfs::u32 string, nfs::u32 c);
// strstr: where `wanted` first is, or 0 -- the string itself for an empty one.
nfs::u32 strstr(nfs::App* app, nfs::u32 string, nfs::u32 wanted);
// toupper and tolower: a to z and A to Z moved; anything else as it is.
nfs::u32 toupper(nfs::App* app, nfs::u32 c);
nfs::u32 tolower(nfs::App* app, nfs::u32 c);
// atoi: the number, past white space and a sign, wrapping in 32 bits.
nfs::u32 atoi(nfs::App* app, nfs::u32 string);
// __CHP: `value` cut to an integer towards zero (frndint under the chop mode); a NaN or an infinity as it is.  The
// game's code hands it st(0) and takes it back there.
double chop(nfs::App* app, double value);
// exp: e to `power`, which the game's code leaves on the x87's stack, under the thread's control word.
double exponent(nfs::App* app, double power);
// __reporterror's struct exception: the maths' error `flags` on the doubles at `a` and `b` -- the result the error's
// type says, errno set.
double reportError(nfs::App* app, nfs::u32 flags, nfs::u32 a, nfs::u32 b);

/* The formatted ones, cdecl: the named arguments and then `words`, the rest, as the game's code pushed them; how many
 * characters (sscanf: how many fields). */
// sprintf.
nfs::u32 sprintf(nfs::App* app, nfs::u32 buffer, nfs::u32 format, arena::Words words);
// fprintf: how many characters, or -1.
nfs::u32 fprintf(nfs::App* app, nfs::u32 stream, nfs::u32 format, arena::Words words);
// sscanf, by the game's own conversions, the conversions' pointers taken from `words`.
nfs::u32 sscanf(nfs::App* app, nfs::u32 string, nfs::u32 format, arena::Words words);

// malloc: the block, or 0.
nfs::u32 malloc(nfs::App* app, nfs::u32 size);
// free.
nfs::u32 free(nfs::App* app, nfs::u32 block);
// realloc: the block, or 0.
nfs::u32 realloc(nfs::App* app, nfs::u32 block, nfs::u32 size);
// calloc: `count` things of `size` bytes, zeroed; the block, or 0.
nfs::u32 calloc(nfs::App* app, nfs::u32 count, nfs::u32 size);
// fopen: the stream, or 0.
nfs::u32 fopen(nfs::App* app, nfs::u32 name, nfs::u32 mode);
// feof: whether reading `stream` has met its end (the game's code tests the FILE's flag inline).
nfs::u32 feof(nfs::App* app, nfs::u32 stream);
// fclose: 0, or -1.
nfs::u32 fclose(nfs::App* app, nfs::u32 stream);
// fread: how many things read.
nfs::u32 fread(nfs::App* app, nfs::u32 buffer, nfs::u32 size, nfs::u32 count, nfs::u32 stream);
// fseek: 0, or -1.
nfs::u32 fseek(nfs::App* app, nfs::u32 stream, nfs::u32 offset, nfs::u32 whence);
// A sort's comparison of the elements at `a` and `b` (by their addresses): below 0, 0 or above, as an s32.
using Comparator = nfs::u32 (*)(nfs::App* app, nfs::u32 a, nfs::u32 b);
// qsort: `count` things of `size` bytes at `base`, by `compare`.
nfs::u32 qsort(nfs::App* app, nfs::u32 base, nfs::u32 count, nfs::u32 size, Comparator compare);
// strtok: the next token, or 0.
nfs::u32 strtok(nfs::App* app, nfs::u32 string, nfs::u32 parts);
// rand.
nfs::u32 rand(nfs::App* app);
// getenv: the value, or 0.
nfs::u32 getenv(nfs::App* app, nfs::u32 name);
// exit: the game ends -- atexit's functions run and the streams close, then the process is told to stop with `status`.
[[noreturn]] void exit(nfs::App* app, nfs::u32 status);
// unlink (remove): the file `path` deleted; 0, or -1 and errno.
nfs::u32 unlink(nfs::App* app, nfs::u32 path);
nfs::u32 remove(nfs::App* app, nfs::u32 path);
// chdir: the current directory `path`; 0, or -1 and errno.
nfs::u32 chdir(nfs::App* app, nfs::u32 path);
// rmdir: the directory `path` removed; 0, or -1 and errno.
nfs::u32 rmdir(nfs::App* app, nfs::u32 path);
// chmod: the port keeps no attributes: -1 and errno.
nfs::u32 chmod(nfs::App* app, nfs::u32 path, nfs::u32 mode);
// access: 0 if `path` is there, and not read-only when `mode` asks for writing (2); else -1 and errno.
nfs::u32 access(nfs::App* app, nfs::u32 path, nfs::u32 mode);
// ftell: where `stream` is, or -1.
nfs::u32 ftell(nfs::App* app, nfs::u32 stream);
// fflush: `stream` flushed -- for none, every one -- 0, or -1.
nfs::u32 fflush(nfs::App* app, nfs::u32 stream);
// mkdir: 0, or -1.
nfs::u32 mkdir(nfs::App* app, nfs::u32 path);
// srand: the generator's seed set to `seed`; the seed it had.
nfs::u32 srand(nfs::App* app, nfs::u32 seed);
// fwrite: `count` items of `size` bytes from `buffer` to `stream`; how many.
nfs::u32 fwrite(nfs::App* app, nfs::u32 buffer, nfs::u32 size, nfs::u32 count, nfs::u32 stream);
// time: now as a time_t, also into `timer` unless it is 0.
nfs::u32 time(nfs::App* app, nfs::u32 timer);
// getcwd: the current directory into `buffer`'s `size` bytes (a new block for none); the buffer, or 0.
nfs::u32 getcwd(nfs::App* app, nfs::u32 buffer, nfs::u32 size);
// _getdiskfree: the drive's free space (1 A:, 0 current) into the diskfree_t at `info`; 0, or -1.
nfs::u32 getdiskfree(nfs::App* app, nfs::u32 drive, nfs::u32 info);
// setenv: the process's environment takes no variable: -1 where one would be set, 0 for one that is there and is not
// to be replaced.
nfs::u32 setenv(nfs::App* app, nfs::u32 name, nfs::u32 value, nfs::u32 replace);
// A function run at exit.
using ExitFunction = void (*)(nfs::App* app);
// atexit: `function` to the 32 run at exit; 0, or -1 when they are full.
nfs::u32 atexit(nfs::App* app, ExitFunction function);
// kbhit: whether a key is waiting (none: the port has no console).
nfs::u32 kbhit(nfs::App* app);
// getch: the next character; -1 for none.
nfs::u32 getch(nfs::App* app);
// acos of `x` under the thread's x87 control word, its status word and errno set as the original's runtime sets
// them (IF@DACOS).
double arcCosine(double x);

// errno `value`; errno for the Windows error `error`, -1.
nfs::u32 setErrno(nfs::App* app, nfs::u32 value);
nfs::u32 setErrnoDos(nfs::App* app, nfs::u32 error);
// _mbslen: the characters in the string `s`.
nfs::u32 mbslen(nfs::App* app, nfs::u32 s);
// mbstowcs: the string at `from` into the wide string at `to`, `most` at most; how many.
nfs::u32 mbstowcs(nfs::App* app, nfs::u32 to, nfs::u32 from, nfs::u32 most);
// __wputenv: the process's environment takes no variable: -1.
nfs::u32 wputenv(nfs::App* app, nfs::u32 pair);
// memmove: `count` bytes from `from` to `to`; `to`.
nfs::u32 memmove(nfs::App* app, nfs::u32 to, nfs::u32 from, nfs::u32 count);
// itoa: `value` in `base` into `out` (signed in base 10); `out`.
nfs::u32 itoa(nfs::App* app, nfs::u32 value, nfs::u32 out, nfs::u32 base);
// _mbvtop, _mbclen, _mbccmp, _mbsinc and _mbterm: one byte a character.
nfs::u32 mbvtop(nfs::App* app, nfs::u32 c, nfs::u32 to);
nfs::u32 mbclen(nfs::App* app, nfs::u32 p);
nfs::u32 mbccmp(nfs::App* app, nfs::u32 a, nfs::u32 b);
nfs::u32 mbsinc(nfs::App* app, nfs::u32 p);
nfs::u32 mbterm(nfs::App* app, nfs::u32 p);
// __fatal_runtime_error: the message at `message` to the standard error, and the game ended with `code`.
[[noreturn]] void fatalRuntimeError(nfs::App* app, nfs::u32 message, nfs::u32 code);
// _nheapshrink: the heap's empty chunks given back; 0.
nfs::u32 heapShrink(nfs::App* app);
// strtod: the number at `s` as a double, its end at [end] unless `end` is 0.
double strtod(nfs::App* app, nfs::u32 s, nfs::u32 end);
// fgets: the line of `stream` in `buffer`, `n` bytes at most with its 0; the buffer, or 0.
nfs::u32 fgets(nfs::App* app, nfs::u32 buffer, nfs::u32 n, nfs::u32 stream);
// __shutdown_stream: the stream given up, its file closed if `close` is not 0; -1 for one not open.
nfs::u32 streamShutdown(nfs::App* app, nfs::u32 stream, nfs::u32 close);
// bsearch: the element of `count` of `size` bytes at `base` that `compare` finds equal to `key`, or 0.
nfs::u32 bsearch(nfs::App* app, nfs::u32 key, nfs::u32 base, nfs::u32 count, nfs::u32 size,
                 Comparator compare);

/* The same on host memory, for callers that keep their texts, paths and buffers in C++ (a local, a std::string) -- or
 * that hand the game's memory as a host pointer (arena::memory).  The arena versions above are these on the bytes at
 * their addresses.  The words a format or a scan takes stay the game's values (numbers, the game's strings'
 * addresses); `argp` a va_list: the arena address of its next argument, moved on past what was taken.  A format at an
 * address of the game's memory is `format`; a host string's, `...Text`.  None is overloaded, so each can be a
 * template's argument. */
namespace host
{
// sprintf's text of the format with `words`.
std::string format(nfs::App* app, nfs::u32 format, const arena::Words& words);
std::string formatText(nfs::App* app, const char* format, const arena::Words& words);
// sprintf into `buffer`, a 0 after: how many characters.
nfs::u32 sprintf(nfs::App* app, char* buffer, nfs::u32 format, const arena::Words& words);
nfs::u32 sprintfText(nfs::App* app, char* buffer, const char* format, const arena::Words& words);
// vsprintf into `buffer`, a 0 after, the arguments from the va_list `argp` on: how many characters.
nfs::u32 vsprintf(nfs::App* app, char* buffer, nfs::u32 format, nfs::u32& argp);
nfs::u32 vsprintfText(nfs::App* app, char* buffer, const char* format, nfs::u32& argp);
// sscanf of the text `string`: each conversion's result to the next of `targets` (host pointers; the game's memory as
// arena::memory gives it); how many fields were assigned.
nfs::u32 sscanf(nfs::App* app, const char* string, nfs::u32 format,
                std::initializer_list<void*> targets);
nfs::u32 sscanfText(nfs::App* app, const char* string, const char* format,
                    std::initializer_list<void*> targets);
// atoi of the text `string`.
nfs::u32 atoi(nfs::App* app, const char* string);
// strtod of the text `s`: the double, where it stopped into *end unless `end` is null.
double strtod(nfs::App* app, const char* s, const char** end);
// itoa into `out`: `value` in `base` (signed in base 10); `out`.
char* itoa(nfs::App* app, nfs::u32 value, char* out, nfs::u32 base);
// strncmp and _stricmp of the bytes at `a` and `b`.
nfs::u32 strncmp(nfs::App* app, const char* a, const char* b, nfs::u32 count);
nfs::u32 stricmp(nfs::App* app, const char* a, const char* b);
// fopen of the file `name` with the mode `mode`: the stream, or 0.
nfs::u32 fopen(nfs::App* app, const char* name, const char* mode);
// fprintf of the format `format` with `words` to `stream`: how many characters.
nfs::u32 fprintf(nfs::App* app, nfs::u32 stream, const char* format, arena::Words words);
// fread into `buffer` and fwrite from it: how many things.
nfs::u32 fread(nfs::App* app, void* buffer, nfs::u32 size, nfs::u32 count, nfs::u32 stream);
nfs::u32 fwrite(nfs::App* app, const void* buffer, nfs::u32 size, nfs::u32 count,
                nfs::u32 stream);
// fgets into `buffer`'s `n` bytes: the buffer, or null.
char* fgets(nfs::App* app, char* buffer, nfs::u32 n, nfs::u32 stream);
// getcwd into `buffer`'s `size` bytes: the buffer, or null.
char* getcwd(nfs::App* app, char* buffer, nfs::u32 size);
// unlink, remove, chdir, access, mkdir, rmdir and chmod of the path `path`.
nfs::u32 unlink(nfs::App* app, const char* path);
nfs::u32 remove(nfs::App* app, const char* path);
nfs::u32 chdir(nfs::App* app, const char* path);
nfs::u32 access(nfs::App* app, const char* path, nfs::u32 mode);
nfs::u32 mkdir(nfs::App* app, const char* path);
nfs::u32 rmdir(nfs::App* app, const char* path);
nfs::u32 chmod(nfs::App* app, const char* path, nfs::u32 mode);
// getdiskfree of drive `drive` into the four words at `info`: 0.
nfs::u32 getdiskfree(nfs::App* app, nfs::u32 drive, nfs::u32* info);
// The long double `value` times 10 to the `n`, in place.
void ldScale10x(nfs::App* app, nfs::Float80& value, nfs::u32 n);
// _mbvtop, _mbclen and _mbccmp on the bytes at `to`, `p`, `a` and `b`.
unsigned char* mbvtop(nfs::App* app, nfs::u32 c, unsigned char* to);
nfs::u32 mbclen(nfs::App* app, const unsigned char* p);
nfs::u32 mbccmp(nfs::App* app, const unsigned char* a, const unsigned char* b);
}  // namespace host

// floor and ceil of the double `value`, as the game's code leaves it on the x87's stack: the value, rounded as the
// x87's control word has it, the status word left as their compares leave it.
nfs::Float floored(nfs::App* app, nfs::Float value);
nfs::Float ceiled(nfs::App* app, nfs::Float value);

// The program's start: the x87 set up, the environment, argc and argv, the game's main, then exit.  On the main thread
// as App::runThreadFunction starts it.
void start(nfs::App* app);

}  // namespace crt
}  // namespace nfs3hp

#endif
