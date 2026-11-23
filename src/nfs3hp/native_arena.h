#ifndef NFS3HP_NATIVE_ARENA_H
#define NFS3HP_NATIVE_ARENA_H

#include <lib/app.h>
#include "game_settings.h"
#include <cstring>
#include <initializer_list>
#include <optional>
#include <type_traits>

/* What the game's own functions that are native (native_game.cpp,
 * crt_*.cpp) need of the arena: its memory, and its code called as
 * the game's code calls it. */
namespace nfs3hp
{
namespace arena
{

inline nfs::u32 at(nfs::App* app, nfs::u32 address)
{
    return app->getMemory<nfs::u32>(address);
}

inline void put(nfs::App* app, nfs::u32 address, nfs::u32 value)
{
    app->getMemory<nfs::u32>(address) = value;
}

inline nfs::u8 byte(nfs::App* app, nfs::u32 address)
{
    return app->getMemory<nfs::u8>(address);
}

inline void putByte(nfs::App* app, nfs::u32 address, nfs::u8 value)
{
    app->getMemory<nfs::u8>(address) = value;
}

/* The game's memory at `address` as the port's own functions (os_*.h) take a buffer or a string
 * the game hands them: null for 0. */
inline char* memory(nfs::App* app, nfs::u32 address)
{
    return address == 0 ? nullptr : placeOf(app, address);
}

inline const char* text(nfs::App* app, nfs::u32 address)
{
    return memory(app, address);
}

/* `text` and its ending to `address` in the game's memory. */
inline void putText(nfs::App* app, nfs::u32 address, const char* text)
{
    char* const to = placeOf(app, address);
    for (nfs::u32 i = 0;; ++i)
    {
        to[i] = text[i];
        if (text[i] == 0)
            return;
    }
}

#ifndef NFS_LOCALS_FILL
#define NFS_LOCALS_FILL 0  // what a function's locals in the arena (Locals) start as
#endif

/* Room in the arena for a function's locals whose address it hands on -- to a function that takes
 * the game's memory, or into the game's data: `below` bytes under its base and `above` over it
 * (the layout the game's function had them in), zeroed, taken from the thread's room for them
 * (ThreadState::locals, from the top down) and given back when this ends. */
class Locals
{
public:
    Locals(nfs::App* app, nfs::u32 below, nfs::u32 above = 0)
        : thread_(nfs::thisThread()), top_(thread_.locals), base_(thread_.locals - ((above + 3) & ~3u)),
          start_((base_ - below) & ~3u)
    {
        thread_.locals = start_;
        if (top_ > start_)
            std::memset(&app->getMemory<nfs::u8>(start_), NFS_LOCALS_FILL, top_ - start_);
    }
    ~Locals() { thread_.locals = top_; }
    Locals(const Locals&) = delete;
    Locals& operator=(const Locals&) = delete;

    // The lowest of its bytes.
    nfs::u32 address() const { return start_; }
    nfs::u32 base() const { return base_; }
    nfs::u32 operator-(nfs::u32 offset) const { return base_ - offset; }
    nfs::u32 operator+(nfs::u32 offset) const { return base_ + offset; }

private:
    nfs::ThreadState& thread_;
    const nfs::u32 top_;
    const nfs::u32 base_;
    const nfs::u32 start_;
};

/* A host string where the game's code takes a text by address: copied into the arena (Locals),
 * its ending too, for as long as this lives -- for a function's host version (the `host`
 * namespace beside it) whose callees still take the text at an address.  Handed the `address`
 * the game's memory already holds it at (an arena version's own argument), that is the address
 * and nothing is copied; a null text is address 0. */
class LocalText
{
public:
    LocalText(nfs::App* app, const char* text, nfs::u32 address = 0)
        : locals_(app, (address != 0 || text == nullptr) ? 0 : nfs::u32(std::strlen(text) + 1)),
          address_(address != 0 || text == nullptr ? address : locals_.address())
    {
        if (address == 0 && text != nullptr)
            putText(app, address_, text);
    }

    nfs::u32 address() const { return address_; }

private:
    Locals locals_;
    nfs::u32 address_;
};

/* Words a callee takes by address in the arena (a record of the caller's, a vector): put in a
 * Locals of their own, in order, for as long as this lives. */
class LocalWords
{
public:
    LocalWords(nfs::App* app, std::initializer_list<nfs::u32> words)
        : locals_(app, nfs::u32(4 * words.size()))
    {
        nfs::u32 at = locals_.address();
        for (const nfs::u32 word : words)
        {
            put(app, at, word);
            at += 4;
        }
    }

    nfs::u32 address() const { return locals_.address(); }

private:
    Locals locals_;
};

/* The words a variadic function's caller pushes after the arguments it names
 * (sprintf's after the buffer and the format), as one value. */
struct Words
{
    static constexpr unsigned kMost = 16;
    nfs::u32 word[kMost] = {};
    unsigned count = 0;

    Words(std::initializer_list<nfs::u32> words)
    {
        for (const nfs::u32 w : words)
            if (count < kMost)
                word[count++] = w;
    }
};

}  // namespace arena
}  // namespace nfs3hp

#endif
