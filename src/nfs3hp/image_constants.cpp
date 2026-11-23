#include "image_constants.h"

#ifdef NFS_MEMORY_CHECK
#include <SDL3/SDL.h>
#include <chrono>
#include <cstring>
#include <set>
#include <thread>
#include <vector>
#endif

namespace nfs3hp
{

void constantsMoved(nfs::App* app)
{
#ifdef NFS_MEMORY_CHECK
    /* The pool as the image has it (the arena holds nothing else yet), then each changed byte logged once. */
    const nfs::u8* const pool = app->memoryBase() + kConstantPool;
    std::vector<nfs::u8> image(pool, pool + (kConstantPoolEnd - kConstantPool));
    std::thread([pool, image = std::move(image)] {
        std::set<nfs::u32> logged;
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (std::memcmp(pool, image.data(), image.size()) == 0)
                continue;
            for (nfs::u32 i = 0; i < nfs::u32(image.size()); ++i)
            {
                if (pool[i] != image[i] && logged.insert(i).second)
                    SDL_Log("[CONSTANTS] written in the pool: 0x%06x = 0x%02x (the image's 0x%02x)",
                            unsigned(kConstantPool + i), unsigned(pool[i]), unsigned(image[i]));
            }
        }
    }).detach();
#else
    (void)app;
#endif
}

}  // namespace nfs3hp
