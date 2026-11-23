#ifndef NFS3HP_NATIVE_EA_MEMORY_H
#define NFS3HP_NATIVE_EA_MEMORY_H

#include "native_arena.h"

/* native_ea_memory.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace ea
{

// The game's 0x4e15d0: the size asked for of the block whose body is at `body`.
nfs::u32 askedSize(nfs::App* app, nfs::u32 body);
// The game's 0x4e1620, reservememadr: `size` bytes of the class `flags` names, named `name` (or 0):
// the body's address, or 0.
nfs::u32 reserveBlock(nfs::App* app, nfs::u32 name, nfs::u32 size,
                                       nfs::u32 flags);
// reserveBlock for a caller that reads only the body's address, or 0.
inline nfs::u32 reserved(nfs::App* app, nfs::u32 name, nfs::u32 size,
                                          nfs::u32 flags)
{
    return reserveBlock(app, name, size, flags);
}
// reserved named by the text `name` (none for null), which the block is named by; `nameAt` where the
// game's memory holds it, 0 for a host string, which an Error's words, by address, have in the arena.
nfs::u32 reservedNamed(nfs::App* app, const char* name, nfs::u32 nameAt,
                                        nfs::u32 size, nfs::u32 flags);
// The same named by a host string (none for null).
namespace host
{
nfs::u32 reserved(nfs::App* app, const char* name, nfs::u32 size,
                                   nfs::u32 flags);
}  // namespace host
// The game's 0x4e1890, purgememadr: the block at `body` given back to its class: 1 (for none too), or
// 0 for one not in use.
nfs::u32 purgeBlock(nfs::App* app, nfs::u32 body);
// The game's 0x4ea4f0, memmove: `count` bytes from `from` to `to`; true (it cannot stop the game).
void moveMemory(nfs::App* app, nfs::u32 to, nfs::u32 from, nfs::u32 count);
// The game's 0x4e15e0: the name of the block at `body`, past its body and its class's bytes; 0 for
// one not named.
nfs::u32 blockNameOf(nfs::App* app, nfs::u32 body);

/* What creatememclass asks on the stack: how blocks are aligned, how the free block's start is, the
 * bytes each block takes past its body; whether blocks have "BEND" after them, the file and line,
 * their names; whether the class has a lock; what its creator said. */
struct ClassAsked
{
    nfs::u32 align, startAlign, blockBytes;
    bool bend, where, named, locked;
    nfs::u32 word;
};

/* What creatememclass's code leaves in ecx and edx: the HIGH block's mark's -- its name's bytes, or
 * its flags -- and the free block's neighbour before it in the free list. */
struct ClassMade
{
    nfs::u32 highMark, before;
};

// The game's 0x4e1230, creatememclass: class `index` (0 to 15) made, named `name`, over the `bytes`
// at `start`, as `asked`: the free block's size (0 for a class out of range); `made` what the code
// leaves in ecx and edx.
nfs::u32 createClass(nfs::App* app, nfs::u32 index, nfs::u32 name,
                                      nfs::u32 start, nfs::u32 bytes, const ClassAsked& asked, ClassMade& made);

}  // namespace ea

namespace ea
{
// The game's 0x4e19d0 (stdcall): `size` bytes of the default class, not named: the body's address, or 0.
nfs::u32 defaultReserved(nfs::App* app, nfs::u32 size);
// The game's 0x4e19f0 (stdcall): the block at `body` given back: purgememadr's answer.
nfs::u32 defaultPurged(nfs::App* app, nfs::u32 body);
}  // namespace ea

namespace ea
{
// The game's 0x4e1580: the size of the default class's largest free block, or 0.
nfs::u32 defaultLargest(nfs::App* app);
// The game's 0x4e1080: `block` put into class `cls`'s free list.
void freeLinked(nfs::App* app, nfs::u32 cls, nfs::u32 block);
// The game's 0x4e10e0: `block` taken out of its free list.
void freeUnlinked(nfs::App* app, nfs::u32 block);
// The game's 0x4e11f0: the bytes a block of the class `flags` names, named `name`, takes past its body.
nfs::u32 blockOverhead(nfs::App* app, nfs::u32 name, nfs::u32 flags);
// The game's 0x4e1120: `block` marked in use: `name`, `size`, the class's bytes `bytesOfClass`, `flags` (the
// first stack word), the blocks `before` and `after` it (the second and third): its bytes.
nfs::u32 blockMarked(nfs::App* app, nfs::u32 block, nfs::u32 name, nfs::u32 size,
                       nfs::u32 bytesOfClass, nfs::u32 flags, nfs::u32 before, nfs::u32 after);
}  // namespace ea

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
