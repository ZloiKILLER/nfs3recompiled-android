#ifndef NFS3HP_CRT_INTERNAL_H
#define NFS3HP_CRT_INTERNAL_H

#include <lib/app.h>

#include <string>

/* What the pieces of the game's C library share (crt_heap.cpp, crt_stream.cpp, crt_format.cpp, crt_string.cpp,
 * crt_start.cpp).  The library's public functions are crt.h's. */
namespace nfs3hp
{
namespace crt
{

/* ---- errno: the calling thread's, in the numbers the game's library used. ---- */

constexpr nfs::u32 kENOENT = 1, kEBADF = 4, kENOMEM = 5, kEEXIST = 7, kEINVAL = 9, kEMFILE = 11, kENOSPC = 12,
                   kEDOM = 13, kERANGE = 14;

nfs::u32& errorNumber();

/* errno `value`. */
void setErrno(nfs::u32 value);

/* errno for the Windows error `error` (0 for a call of the port's that gives none); always -1. */
nfs::u32 setErrnoDos(nfs::u32 error);

/* ---- The heap ---- */

/* A block of `amount` bytes of the game's memory, 0 for none; a block given back; a block made `size` bytes, in place
 * if it can (0 and the block kept for none). */
nfs::u32 allocate(nfs::App* app, nfs::u32 amount);
void release(nfs::App* app, nfs::u32 block);
nfs::u32 resize(nfs::App* app, nfs::u32 block, nfs::u32 size);

/* ---- Streams ---- */

/* `text` written to the stream: how many characters, or -1. */
nfs::u32 putText(nfs::App* app, nfs::u32 stream, const std::string& text);

/* Every stream open flushed and closed, as the game's exit does. */
void closeStreams(nfs::App* app);

}  // namespace crt
}  // namespace nfs3hp

#endif
