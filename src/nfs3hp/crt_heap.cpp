#include "crt_internal.h"
#include "diag_hooks.h"
#include "native_arena.h"
#include "native_thrash.h"
#include "crt.h"
#include "os_system.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <unordered_map>

/* The game's heap: malloc, free, realloc and calloc over the game's memory (os::memory), the blocks' addresses
 * the 32-bit arena addresses the game keeps.
 *
 * Memory comes in chunks of at least 64 KB, whole pages, cleared by the system; a block is laid out as the
 * original's was: 4 bytes the allocator keeps and the payload after them, the payload's size a multiple of 8 less
 * 4 and at least 12, so a payload is 8-byte aligned and the room past what was asked is the same.  What the
 * allocator knows of its blocks -- which are in use, which are free -- is kept on the host, in no block's bytes: a
 * game that writes past its block does not corrupt the allocator, only its neighbour.  A free block is found
 * first-fit by address and joined with the free blocks beside it within a chunk.  A chunk that is all one free
 * block is given back to the system when the heap needs to grow.
 *
 * What a block holds when it is handed out: zeros from a chunk never used, the old bytes from a block that was
 * freed (none of them replaced: no links are kept in a free block).  The game's reading a block before it writes it
 * would see either. */

namespace nfs3hp
{
namespace
{

using nfs::u32;

constexpr u32 kHeaderBytes = 4;        // a block's first bytes, before its payload
constexpr u32 kChunkHeader = 0x2c;     // a chunk's first bytes the heap leaves alone
constexpr u32 kChunkTail = 4;          // and its last
constexpr u32 kMinimumBlock = 0x10;
constexpr u32 kMinimumChunk = 0x10000;
constexpr u32 kPage = 4096;

class Heap
{
public:
    u32 allocate(nfs::App* app, u32 amount)
    {
        if (amount == 0 || amount > 0xffffffd4)
            return 0;
        const u32 need = blockSizeFor(amount);
        std::lock_guard<std::mutex> lock(mutex_);
        u32 block = take(need);
        if (block == 0)
        {
            shrinkLocked();
            if (!grow(app, need))
                return 0;
            block = take(need);
        }
        return block == 0 ? 0 : block + kHeaderBytes;
    }

    void release(u32 payload)
    {
        if (payload == 0)
            return;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = used_.find(payload);
        if (found == used_.end())
            return;  // none of the heap's blocks: nothing
        const u32 size = found->second;
        used_.erase(found);
        give(payload - kHeaderBytes, size);
    }

    u32 resize(nfs::App* app, u32 payload, u32 amount)
    {
        if (payload == 0)
            return allocate(app, amount);
        if (amount == 0)
        {
            release(payload);
            return 0;
        }
        u32 had;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto found = used_.find(payload);
            if (found == used_.end())
                return 0;
            had = found->second;
            if (expand(found, amount))
                return payload;
        }
        const u32 moved = allocate(app, amount);
        if (moved == 0)
            return 0;
        std::memcpy(&app->getMemory<nfs::u8>(moved), &app->getMemory<nfs::u8>(payload), had - kHeaderBytes);
        release(payload);
        return moved;
    }

    void shrink()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shrinkLocked();
    }

private:
    static u32 blockSizeFor(u32 amount)
    {
        u32 size = (amount + 0xb) & ~u32(7);
        return size < kMinimumBlock ? kMinimumBlock : size;
    }

    /* The chunk that holds `address`: its base, or 0. */
    u32 chunkOf(u32 address) const
    {
        auto next = chunks_.upper_bound(address);
        if (next == chunks_.begin())
            return 0;
        --next;
        return address < next->first + next->second ? next->first : 0;
    }

    /* A free block entered in the list. */
    void addFree(u32 start, u32 size)
    {
        free_[start] = size;
        if (size > largest_)
            largest_ = size;
    }

    /* A block of `need` bytes out of the first free one that holds it; its start, 0 for none. */
    u32 take(u32 need)
    {
        if (need > largest_)
            return 0;
        u32 most = 0;
        for (auto it = free_.begin(); it != free_.end(); ++it)
        {
            if (it->second < need)
            {
                most = std::max(most, it->second);
                continue;
            }
            const u32 start = it->first;
            u32 size = it->second;
            free_.erase(it);
            if (size - need >= kMinimumBlock)
            {
                addFree(start + need, size - need);
                size = need;
            }
            used_[start + kHeaderBytes] = size;
            return start;
        }
        largest_ = most;  // every free block seen: the largest is known
        return 0;
    }

    /* The block at `start`, `size` bytes, free, joined with the free blocks next to it in its chunk. */
    void give(u32 start, u32 size)
    {
        const u32 chunk = chunkOf(start);
        auto next = free_.lower_bound(start);
        if (next != free_.end() && next->first == start + size && chunkOf(next->first) == chunk)
        {
            size += next->second;
            next = free_.erase(next);
        }
        if (next != free_.begin())
        {
            auto before = std::prev(next);
            if (before->first + before->second == start && chunkOf(before->first) == chunk)
            {
                start = before->first;
                size += before->second;
                free_.erase(before);
            }
        }
        addFree(start, size);
    }

    /* The block `found` made `amount` bytes where it is -- the tail it no longer needs freed, or the free block
     * after it taken in -- or false. */
    bool expand(std::unordered_map<u32, u32>::iterator found, u32 amount)
    {
        const u32 need = blockSizeFor(amount);
        const u32 start = found->first - kHeaderBytes;
        const u32 size = found->second;
        if (need <= size)
        {
            if (size - need >= kMinimumBlock)
            {
                found->second = need;
                give(start + need, size - need);
            }
            return true;
        }
        const auto after = free_.find(start + size);
        if (after == free_.end() || chunkOf(after->first) != chunkOf(start))
            return false;
        const u32 more = need - size;
        if (after->second < more)
            return false;
        const u32 left = after->second - more;
        free_.erase(after);
        if (left >= kMinimumBlock)
        {
            addFree(start + need, left);
            found->second = need;
        }
        else
        {
            found->second = size + more + left;
        }
        return true;
    }

    /* Chunks that are all one free block given back to the system. */
    void shrinkLocked()
    {
        for (auto chunk = chunks_.begin(); chunk != chunks_.end();)
        {
            const auto whole = free_.find(chunk->first + kChunkHeader);
            if (whole != free_.end() && whole->second == chunk->second - kChunkHeader - kChunkTail)
            {
                free_.erase(whole);
                os::memory::release(chunk->first);
                chunk = chunks_.erase(chunk);
            }
            else
            {
                ++chunk;
            }
        }
    }

    /* A new chunk with room for a block of `need` bytes; false for none. */
    bool grow(nfs::App* app, u32 need)
    {
        std::uint64_t size = std::uint64_t(need) + kChunkHeader + kChunkTail + 4;
        if (size < kMinimumChunk)
            size = kMinimumChunk;
        size = (size + kPage - 1) & ~std::uint64_t(kPage - 1);
        if (size > 0xfffff000ull)
            return false;
        const u32 base = os::memory::allocate(app, u32(size));
        if (base == 0)
            return false;
        chunks_[base] = u32(size);
        addFree(base + kChunkHeader, u32(size) - kChunkHeader - kChunkTail);
        return true;
    }

    std::mutex mutex_;
    std::map<u32, u32> chunks_;              // a chunk's base, its size
    std::map<u32, u32> free_;                // a free block's start, its size (the header's 4 bytes included)
    u32 largest_ = 0;                        // no free block is larger
    std::unordered_map<u32, u32> used_;      // a block's payload, its size
};

Heap& gameHeap()
{
    static Heap heap;
    return heap;
}

/* voodoo2a's own heap, for THRASH's records. */
Heap& thrashHeap()
{
    static Heap heap;
    return heap;
}

}  // namespace

namespace crt
{

u32 allocate(nfs::App* app, u32 amount)
{
    const u32 block = gameHeap().allocate(app, amount);
    if (diag::blockNoted && block != 0)
        diag::blockNoted('h', block, amount, nullptr, true);
    return block;
}

void release(nfs::App*, u32 block)
{
    if (diag::blockNoted && block != 0)
        diag::blockNoted('h', block, 0, nullptr, false);
    gameHeap().release(block);
}

u32 resize(nfs::App* app, u32 block, u32 size)
{
    const u32 moved = gameHeap().resize(app, block, size);
    if (diag::blockNoted && moved != 0)
    {
        if (block != 0)
            diag::blockNoted('h', block, 0, nullptr, false);
        diag::blockNoted('h', moved, size, nullptr, true);
    }
    return moved;
}

}  // namespace crt

namespace crt
{

nfs::u32 malloc(nfs::App* app, nfs::u32 size)
{
    return crt::allocate(app, size);
}

nfs::u32 free(nfs::App* app, nfs::u32 block)
{
    crt::release(app, block);
    return block;
}

nfs::u32 realloc(nfs::App* app, nfs::u32 block, nfs::u32 size)
{
    return crt::resize(app, block, size);
}

nfs::u32 calloc(nfs::App* app, nfs::u32 count, nfs::u32 size)
{
    const nfs::u32 bytes = count * size;
    const nfs::u32 block = crt::allocate(app, bytes);
    if (block != 0)
        std::memset(&app->getMemory<nfs::u8>(block), 0, bytes);
    return block;
}

nfs::u32 heapShrink(nfs::App*)
{
    gameHeap().shrink();
    return 0;
}

}  // namespace crt

/* voodoo2a's malloc and free, for THRASH's records. */
nfs::u32 thrashMalloc(nfs::App* app, nfs::u32 amount)
{
    const nfs::u32 block = thrashHeap().allocate(app, amount);
    if (diag::blockNoted && block != 0)
        diag::blockNoted('t', block, amount, nullptr, true);
    return block;
}

void thrashFree(nfs::App*, nfs::u32 pointer)
{
    if (diag::blockNoted && pointer != 0)
        diag::blockNoted('t', pointer, 0, nullptr, false);
    thrashHeap().release(pointer);
}

}  // namespace nfs3hp
