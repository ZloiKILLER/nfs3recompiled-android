#include "arena_map.h"
#include "diag_hooks.h"

#include <lib/memmap.h>
#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <unwind.h>
#include <sys/stat.h>

#include <cstdint>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <vector>

/* NFS_ARENA_MAP=1: the data map's raw material.  Every block an allocator of the game's memory hands out
 * -- the arena's own blocks (MemMap: files' copies, the heaps' chunks, sound and picture buffers), the C
 * heap's, THRASH's, EA's classes' -- is noted with its kind, EA's name for it and the calls that asked for
 * it (up to 8 return addresses, as offsets into libmain.so); one given back is dropped.  At three clocks of
 * a race (10 s, 100 s, 200 s) the whole arena that is in use is written to logs/arena-<clock>.bin with the
 * blocks alive then.  tools/arena_map.py finds the words that point into the arena and says which record
 * points at which.
 *
 * File "NFAM", u32 version 1, u32 clock, u32 ranges, u32 blocks; each range u32 start, u32 size; the
 * ranges' bytes in that order; each block u32 start, u32 size, u8 kind, u8 name's length, u8 calls,
 * u8 0, the name, the calls' u32 offsets. */
namespace nfs3hp
{
namespace
{

using nfs::u32;

struct Block
{
    u32 size = 0;
    char kind = 0;
    std::string name;
    std::vector<u32> calls;
};

std::mutex& s_lock = *new std::mutex;
// A block's start, by kind: an EA block lies inside a heap block, a heap block inside an arena block.
std::map<std::pair<char, u32>, Block>& s_blocks = *new std::map<std::pair<char, u32>, Block>;
uintptr_t s_libraryBase = 0;
void (*s_carStepped)(nfs::App*, u32) = nullptr;
u32 s_nextSnapshot = 0;

constexpr u32 kSnapshotClocks[] = {640, 6400, 12800};
constexpr u32 kClock = 0x7d3684;
constexpr int kCalls = 8;

struct Walk
{
    uintptr_t calls[kCalls + 2];
    int count = 0;
};

_Unwind_Reason_Code unwound(_Unwind_Context* context, void* argument)
{
    Walk& walk = *static_cast<Walk*>(argument);
    const uintptr_t pc = _Unwind_GetIP(context);
    if (pc != 0 && walk.count < kCalls + 2)
        walk.calls[walk.count++] = pc;
    return walk.count < kCalls + 2 ? _URC_NO_REASON : _URC_END_OF_STACK;
}

std::vector<u32> callers()
{
    Walk walk;
    _Unwind_Backtrace(unwound, &walk);
    std::vector<u32> calls;
    // The first two are this function and the note's.
    for (int i = 2; i < walk.count; ++i)
    {
        const uintptr_t pc = walk.calls[i];
        if (pc >= s_libraryBase && pc - s_libraryBase < 0x10000000)
            calls.push_back(u32(pc - s_libraryBase));
    }
    return calls;
}

void noted(char kind, u32 start, u32 size, const char* name, bool taken)
{
    std::vector<u32> calls = taken ? callers() : std::vector<u32>();
    const std::lock_guard<std::mutex> guard(s_lock);
    if (!taken)
    {
        s_blocks.erase({kind, start});
        return;
    }
    Block& block = s_blocks[{kind, start}];
    block.size = size;
    block.kind = kind;
    block.name = name ? name : "";
    if (block.name.size() > 255)
        block.name.resize(255);
    block.calls = std::move(calls);
}

void arenaNoted(u32 start, u32 size, bool taken)
{
    noted('m', start, size, nullptr, taken);
}

void snapshot(nfs::App* app, u32 clock)
{
    const char* root = SDL_GetAndroidExternalStoragePath();
    if (!root)
        return;
    const std::string folder = std::string(root) + "/logs";
    mkdir(folder.c_str(), 0770);
    const std::string path = folder + "/arena-" + std::to_string(clock) + ".bin";
    SDL_IOStream* file = SDL_IOFromFile(path.c_str(), "wb");
    if (!file)
    {
        SDL_Log("[ARENA] cannot write %s", path.c_str());
        return;
    }
    std::vector<std::pair<u32, u32>> ranges;
    nfs::MemMap::usedRanges(ranges);
    const std::lock_guard<std::mutex> guard(s_lock);
    const u32 header[5] = {0x4d41464e, 1, clock, u32(ranges.size()), u32(s_blocks.size())};
    SDL_WriteIO(file, header, sizeof header);
    std::uint64_t bytes = 0;
    for (const auto& range : ranges)
    {
        const u32 pair[2] = {range.first, range.second};
        SDL_WriteIO(file, pair, sizeof pair);
    }
    for (const auto& range : ranges)
    {
        SDL_WriteIO(file, &app->getMemory<nfs::u8>(range.first), range.second);
        bytes += range.second;
    }
    for (const auto& [key, block] : s_blocks)
    {
        const u32 pair[2] = {key.second, block.size};
        SDL_WriteIO(file, pair, sizeof pair);
        const nfs::u8 sizes[4] = {nfs::u8(block.kind), nfs::u8(block.name.size()), nfs::u8(block.calls.size()), 0};
        SDL_WriteIO(file, sizes, sizeof sizes);
        SDL_WriteIO(file, block.name.data(), block.name.size());
        SDL_WriteIO(file, block.calls.data(), block.calls.size() * 4);
    }
    SDL_CloseIO(file);
    SDL_Log("[ARENA] %s: %u ranges, %llu bytes, %u blocks", path.c_str(), unsigned(ranges.size()),
            static_cast<unsigned long long>(bytes), unsigned(s_blocks.size()));
}

void carStepped(nfs::App* app, u32 car)
{
    if (s_carStepped)
        s_carStepped(app, car);
    const u32 clock = app->getMemory<u32>(kClock);
    if (s_nextSnapshot < std::size(kSnapshotClocks) && clock >= kSnapshotClocks[s_nextSnapshot])
    {
        snapshot(app, clock);
        ++s_nextSnapshot;
    }
}

}  // namespace

void startArenaMap()
{
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&startArenaMap), &info) != 0)
        s_libraryBase = reinterpret_cast<uintptr_t>(info.dli_fbase);
    diag::blockNoted = noted;
    nfs::MemMap::s_noted = arenaNoted;
    s_carStepped = diag::carStepped;
    diag::carStepped = carStepped;
    SDL_Log("[ARENA] map on, libmain.so at %p", info.dli_fbase);
}

}  // namespace nfs3hp
