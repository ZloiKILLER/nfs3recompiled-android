#ifndef NFS3HP_PORT_H
#define NFS3HP_PORT_H

#include "native_arena.h"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>

/* The port proper: the game's code rewritten as C++ of its own -- functions
 * with arguments and results, the game's records as structs, its variables
 * by name -- rather than the x86's registers and flat memory.  A rewritten
 * function keeps its data where the game has it: Var and Table name a
 * variable or a table by its address and read or write it whole (the memory
 * may be unaligned, so through memcpy). */
namespace nfs3hp
{
namespace port
{

using App = nfs::App;
using u32 = nfs::u32;
using std::int16_t;
using std::int32_t;
using std::int8_t;
using std::uint16_t;
using std::uint32_t;
using std::uint8_t;

/* A variable of the game's, by its address. */
template <class T>
struct Var
{
    u32 at;
    T operator()(App* app) const { return app->getMemory<T>(at); }
    void set(App* app, T value) const { app->getMemory<T>(at) = value; }
};

/* A table of the game's records (or values), by its address; `stride` when
 * its entries lie further apart than the record is long. */
template <class T>
struct Table
{
    u32 at;
    u32 stride = sizeof(T);
    u32 address(int32_t i) const { return at + u32(i) * stride; }
    T operator()(App* app, int32_t i) const
    {
        T value;
        std::memcpy(&value, &app->getMemory<uint8_t>(address(i)), sizeof(T));
        return value;
    }
    void set(App* app, int32_t i, const T& value) const
    {
        std::memcpy(&app->getMemory<uint8_t>(address(i)), &value, sizeof(T));
    }
};

/* A record of the game's where it is: a reference into the game's memory, its
 * fields read and written one at a time, in the order the code has them (T
 * packed, so a field may sit anywhere).  For records that the game's code
 * and the rewrites share, and which the calls between them may change. */
template <class T>
T& record(App* app, u32 at)
{
    return *&app->getMemory<T>(at);
}

/* A table of such records. */
template <class T>
struct Records
{
    u32 at;
    u32 stride = sizeof(T);
    u32 address(int32_t i) const { return at + u32(i) * stride; }
    T& operator()(App* app, int32_t i) const { return record<T>(app, address(i)); }
};

/* A record of the game's at an address (in the arena, say), read and
 * written whole. */
template <class T>
T load(App* app, u32 at)
{
    T value;
    std::memcpy(&value, &app->getMemory<uint8_t>(at), sizeof(T));
    return value;
}

template <class T>
void store(App* app, u32 at, const T& value)
{
    std::memcpy(&app->getMemory<uint8_t>(at), &value, sizeof(T));
}

/* What a rewritten function that calls the game's code gives back: its
 * result -- what the game's code leaves in eax -- or nothing where the
 * function itself has none. */
using Result = std::optional<int32_t>;

/* fistp after Watcom's __CHP: `value` towards 0 as an integer, the x87's way
 * (its "integer indefinite" past the integer's range). */
template <class Int>
Int chopped(const nfs::Float& value)
{
    return fp::toInteger<Int>(std::trunc(value));
}

}  // namespace port
}  // namespace nfs3hp

#endif
