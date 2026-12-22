#include "os_system.h"
#include "os_files.h"
#include "os_net.h"
#include "os_threads.h"
#include "os_window.h"

#include <SDL3/SDL.h>
#include <cctype>
#include <cstring>
#include <lib/memmap.h>
#include <new>
#ifndef _WIN32
# include <sys/mman.h>
#endif

namespace nfs3hp
{
namespace os
{

void exitProcess(App* app, nfs::u32 code)
{
    // Said (the window's quit has the same).
    NFS2_USE(app);
    SDL_Log("[EXIT] exitProcess(%u)", unsigned(code));
    window::quit();  // the window's thread told to stop
    nfs::thisThread().stopAsked = true;
    throw nfs::Stopped();
}

void debugBreak()
{
    NFS2_ASSERT(false);
}

Handle standardStream(App* app, int stream)
{
    NFS2_USE(app);
    return files::standard(stream);
}


namespace memory
{

nfs::u32 allocate(App* app, nfs::u32 bytes)
{
    nfs::MemMap* map = nullptr;
    try
    {
        map = new nfs::MemMap(bytes);
    }
    catch (const std::bad_alloc&)
    {
        SDL_Log("[API] VirtualAlloc failed: size=%u", unsigned(bytes));
        return 0;
    }
    char* const start = &app->getMemory<char>(map->getBlockStart());
#ifndef _WIN32
    // The block is whole pages: given back to the kernel, they come back as zeros when first touched, and what the
    // game never touches takes no memory.
    if (madvise(start, map->getBlockSize(), MADV_DONTNEED) != 0)
#endif
        std::memset(start, 0, bytes);
    if (App::traceApi())
        SDL_Log("[API] VirtualAlloc size=%u -> 0x%x..0x%x", unsigned(bytes), unsigned(map->getBlockStart()),
                unsigned(map->getBlockStart() + map->getBlockSize()));
    return map->getBlockStart();
}

void release(nfs::u32 address)
{
    if (address == 0)
        return;
    nfs::MemMap* block = nfs::MemMap::findBlock(address);
    if (App::traceApi())
        SDL_Log("[API] VirtualFree addr=0x%x -> block 0x%x..0x%x", unsigned(address),
                block ? unsigned(block->getBlockStart()) : 0u,
                block ? unsigned(block->getBlockStart() + block->getBlockSize()) : 0u);
    delete block;
}

Region regionOf(nfs::u32 address)
{
    const nfs::MemMap* block = nfs::MemMap::findBlock(address);
    return Region{block->getBlockStart(), block->getBlockSize()};
}

}  // namespace memory

namespace text
{

void upper(char* text)
{
    for (char* c = text; *c; ++c)
        *c = char(std::toupper(*c));
}

void upper(char* text, nfs::u32 length)
{
    for (nfs::u32 i = 0; i < length; ++i)
        text[i] = char(std::toupper(text[i]));
}

int widen(const char* from, int count, nfs::u16* to)
{
    int taken = 0;
    if (to)
        *to++ = 0xfffe;
    for (int i = 0; i < count; ++i)
    {
        taken++;
        // The bytes are gone through only as they are written: with no `to`, the first one is
        // looked at again each time.
        if (to)
            *to++ = nfs::u16(nfs::u8(*from++));
        if (!*from)
            break;
    }
    return taken;
}

}  // namespace text

void messageBox(const char* text, const char* caption, Box look)
{
    const SDL_MessageBoxFlags flags = look == Box::error     ? SDL_MESSAGEBOX_ERROR
                                      : look == Box::warning ? SDL_MESSAGEBOX_WARNING
                                                             : SDL_MessageBoxFlags(0);
    SDL_ShowSimpleMessageBox(flags, caption, text, nullptr);
}

void debugText(const char* text)
{
    SDL_Log("%s", text);
}



}  // namespace os
}  // namespace nfs3hp
