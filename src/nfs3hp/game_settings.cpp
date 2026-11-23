#include "game_settings.h"

#include <SDL3/SDL.h>
#include <cstring>

#ifdef NFS_MEMORY_CHECK
#include <chrono>
#include <set>
#include <thread>
#endif

namespace nfs3hp
{

alignas(16) GameSettings g_gameSettings{};

namespace
{

constexpr nfs::u8 kStale = 0xa5;  // the arena's bytes where the block was

}  // namespace

void settingsMoved(nfs::App* app)
{
    nfs::u8* const old = app->memoryBase() + kGameSettingsAddress;
    std::memset(old, kStale, sizeof(GameSettings));
#ifdef NFS_MEMORY_CHECK
    /* A write to the old place: each byte's first logged, the pattern put back. */
    std::thread([old] {
        std::set<nfs::u32> logged;
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            for (nfs::u32 i = 0; i < nfs::u32(sizeof(GameSettings)); ++i)
            {
                if (old[i] == kStale)
                    continue;
                if (logged.insert(i).second)
                    SDL_Log("[SETTINGS] written where the block was: +0x%x = 0x%02x", unsigned(i), unsigned(old[i]));
                old[i] = kStale;
            }
        }
    }).detach();
#endif
}

}  // namespace nfs3hp
