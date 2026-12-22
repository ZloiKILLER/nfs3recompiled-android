#include "native_ea_files.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_game.h"
#include "native_arena.h"
#include "crt.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "os_threads.h"
#include <lib/app.h>
#include <SDL3/SDL.h>

#include <cstring>
#include <optional>
#include <string>

/* EA's trace and log, files loaded whole into memory, and .viv archives.  Each
 * address is bound to the function of that name here (EA_SUPPORT_NATIVES), and the
 * game's code calls it by name.
 *
 * The trace: EA's monochrome monitor, text written straight into a
 * second display's text page of 80 by 25 cells of two bytes (the character,
 * its attribute) -- the page at 0x5644d0 (0xb0000 + 0x8000 a page, as
 * monoPage sets it), the cursor's byte offset into it at 0x5644d4, the top
 * row of the scrolling window at 0x5644d8, the attribute written at 0x5644d9,
 * the tab's width at 0x5644da.  It only writes while the trace's level
 * (0x5644c8) is 2 or more, under a lock of its own (0x5644c4, made as it is
 * first wanted, 0x4eb2e0).  The text understands backspace, tab, newline
 * (scrolling the window at the bottom), 0x0b (to the window's top) and 0x0c
 * (the page cleared), and 0x0e, the attribute in the byte after it.  The
 * game's own trace (0x42d510) was compiled out: an empty function.
 *
 * Files loaded whole (cmn\loadfile.c, loadfileadr): a file of the game's
 * (0x4e28d0 opens it, by name, in an archive or not, its size and handle) read
 * into a block allocated for it, the sound's stream topped up first; the
 * load's hook (0x567868), if one is set, may make another block of it.
 * Whether a file is there asks the same open, its complaint at a missing file
 * (0x56440c) off.
 *
 * A .viv archive ("BIGF", big-endian): its header -- 'BIGF', its size, the
 * files' count at 8, the header's size at 0xc -- and after it, from 0x10, each
 * file's offset and size and its name, ended.  openViv reads the header whole
 * into a block (byte-swapping the first, count and size words), findInViv
 * looks a file's name, without its path, up in it.
 *
 * Each is a typed function under a name of its own, with a thunk under the
 * game's name where its address is still called (the trace at a cell from
 * the console's table, the archive's look-up): it leaves the registers as the
 * game's code does.  Other files' typed functions -- the trace's lock made,
 * the window's rows moved, a file opened, read and closed, a block reserved
 * and freed, the runtime's -- are called as C++ (their
 * headers).  What the code keeps in its frame and hands a callee by address
 * -- a size, a handle's words, a name, a text -- is a C++ local here, the
 * callees taking host pointers; a name's text and, where the game's memory
 * holds it, its address, for the callees that still take it by address. */
namespace nfs3hp
{
namespace ea
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;
using App = nfs::App;

// The trace's: its level, its lock; the monitor's page, the cursor, the
// window's top row, the attribute, the tab's width.
constexpr u32 kTraceLevel = 0x5644c8, kTraceLock = 0x5644c4;
constexpr u32 kMonoPage = 0x5644d0, kMonoCursor = 0x5644d4;
constexpr u32 kMonoTop = 0x5644d8, kMonoAttribute = 0x5644d9, kMonoTab = 0x5644da;
constexpr u32 kRowBytes = 0xa0, kPageBytes = 0xfa0, kLastRow = 0xf00;
// The page's rows and columns; the level the trace writes from; the page's
// place (0xb0000, 0x8000 a page).
constexpr s32 kRows = 0x19, kColumns = 0x50, kTraceWrites = 2;
constexpr u32 kMonoMemory = 0xb0000, kMonoPageShift = 0xf;
// The text's controls: backspace, tab, newline, the window's top, the page
// cleared (8 to 0xc, by the code's table at 0x4e0a48); the attribute's
// escape; the first byte written as it is.
constexpr u8 kBackspace = 8, kLastControl = 4, kAttributeEscape = 0x0e, kFirstPrinted = 0x20;
// EA's random numbers' six words (snd::eaRandom draws from them).
constexpr u32 kRandom = 0x5644e0;
// The loads': whether a missing file is complained of; the last file's size;
// the load's hook.
constexpr u32 kComplain = 0x56440c, kLoadedSize = 0x5643f8;
constexpr u32 kLoadHook = 0x567868;
constexpr u32 kWhere = 0x552190, kWhereFunction = 0x552194, kWhereLine = 0x552198;
constexpr u32 kLoadFile = 0x549928, kLoadFunction = 0x549938, kLoadLine = 0x4b;
// The archive's: fopen's mode "rb", the block's name ""; its mark 'BIGF', the
// header's words (its size at 0xc, the files' count at 8, the entries from
// 0x10, each its offset, size and name); the block's slack (0x20 in the block
// port_obj3d.cpp reads a header into) and its allocation's flags; fseek's
// SEEK_SET and SEEK_END; the name's length looked for.
constexpr u32 kReadBinary = 0x5376e4, kNoName = 0x537690, kVivMark = 0x42494746;
constexpr u32 kVivCount = 8, kVivHeaderSize = 0xc, kVivEntries = 0x10, kVivEntryName = 8;
constexpr u32 kVivSlack = 0x30, kVivLeastSlack = 0x20, kVivBlockFlags = 0x10;
constexpr u32 kSeekSet = 0, kSeekEnd = 2, kVivNameBytes = 0x1d;

/* The trace's lock, made the first time it is wanted (native_ea_threads.h's
 * newLock). */
void traceLockMade(App* app)
{
    if (at(app, kTraceLock) != 0)
        return;
    const u32 lock = ea::newLock(app);
    put(app, kTraceLock, lock);
}

/* The trace's lock taken or given back (os::locks). */
void traceEnter(App* app)
{
    os::locks::enter(app, at(app, kTraceLock));
}

void traceLeave(App* app)
{
    os::locks::leave(app, at(app, kTraceLock));
}

/* A word of an archive's, big-endian, as the host has it. */
u32 bigEndian(u32 word)
{
    return (word & 0xff) << 24 | (word & 0xff00) << 8 | (word & 0xff0000) >> 8 | (word & 0xff000000) >> 24;
}

}  // namespace

/* The .viv archive named `name` opened, its FILE to *file: its header's
 * size (big-endian at 0xc) read into the code's frame, a block of it and
 * 0x30 more allocated and cleared, the header read into it whole and its
 * first word, the files' count and the header's size byte-swapped.  The
 * block, or 0 -- the file closed and *file 0 when there is no block.  The
 * port's own: 0 too for a file without the mark or shorter than its header,
 * which the code would take a size for its block from. */
u32 host::vivOpened(App* app, u32 name, u32* file)
{
    return host::vivOpened(app, arena::text(app, name), file);
}

/* The same of a host string. */
u32 host::vivOpened(App* app, const char* name, u32* file)
{
    const u32 stream = crt::host::fopen(app, name, arena::text(app, kReadBinary));
    *file = stream;
    if (stream == 0)
        return 0;
    crt::fseek(app, stream, 0, kSeekEnd);
    const u32 length = crt::ftell(app, stream);
    crt::fseek(app, stream, 0, kSeekSet);
    u32 mark = 0;
    crt::host::fread(app, &mark, 4, 1, *file);
    crt::fseek(app, stream, kVivHeaderSize, kSeekSet);
    u32 size = 0;
    crt::host::fread(app, &size, 4, 1, *file);
    if (bigEndian(mark) != kVivMark || bigEndian(size) < kVivEntries || bigEndian(size) > length)
    {
        SDL_Log("[VIV] %s is no archive, or is cut short", name);
        crt::fclose(app, *file);
        *file = 0;
        return 0;
    }
    const u32 bytes = bigEndian(size) + kVivSlack;
    const auto block = ea::reserved(app, kNoName, bytes, kVivBlockFlags);
    if (block == 0)
    {
        crt::fclose(app, *file);
        *file = 0;
        return 0;
    }
    crt::memset(app, block, 0u, bytes);
    crt::fseek(app, *file, 0u, kSeekSet);
    crt::fread(app, block, bytes, 1u, *file);
    put(app, block, bigEndian(at(app, block)));
    put(app, block + kVivHeaderSize, bigEndian(at(app, block + kVivHeaderSize)));
    put(app, block + kVivCount, bigEndian(at(app, block + kVivCount)));
    return block;
}

/* The same, the FILE to [file]. */
u32 vivOpened(App* app, u32 name, u32 file)
{
    return host::vivOpened(app, name, &app->getMemory<u32>(file));
}

/* The archive's block `block` freed and its FILE at *file closed, *file 0:
 * what fclose gives back. */
u32 host::vivClosed(App* app, u32 block, u32* file)
{
    ea::purgeBlock(app, block);
    const u32 closed = crt::fclose(app, *file);
    *file = 0;
    return closed;
}

/* The same, the FILE at [file]. */
u32 vivClosed(App* app, u32 block, u32 file)
{
    return host::vivClosed(app, block, &app->getMemory<u32>(file));
}

namespace
{

/* _stricmp's difference of the names `a` and `b`: A to Z taken as a to z. */
u32 namesDiffer(const char* a, const char* b)
{
    const auto lower = [](u8 c) { return u8(c >= 'A' && c <= 'Z' ? c + 0x20 : c); };
    for (;; ++a, ++b)
    {
        const u8 c = lower(u8(*a)), d = lower(u8(*b));
        if (c != d || d == 0)
            return u32(c) - u32(d);
    }
}

/* The file named `wanted` (case aside, _stricmp) looked for among the
 * entries of the archive's header `header`.  Found, its offset byte-swapped
 * to *offsetTo and its size to *sizeTo; else both 0, as for no archive (a
 * header of 0).  A damaged archive's count may be more than its names: the
 * header's block ends the look-up too. */
VivSearch vivEntry(App* app, u32 header, const char* wanted, u32* offsetTo, u32* sizeTo)
{
    u32 entry = header + kVivEntries;
    const u32 end = header != 0 ? header + at(app, header + kVivHeaderSize) + kVivLeastSlack : 0;
    for (u32 index = 0; entry + kVivEntryName < end && index < at(app, header + kVivCount); ++index)
    {
        const u32 name = entry + kVivEntryName;
        if (namesDiffer(wanted, arena::text(app, name)) == 0)
        {
            const u32 sizeWord = at(app, entry + 4);
            *offsetTo = bigEndian(at(app, entry));
            *sizeTo = bigEndian(sizeWord);
            return VivSearch{entry, true, sizeWord};
        }
        entry = name;
        while (entry < end && byte(app, entry) != 0)
            ++entry;
        ++entry;
    }
    *offsetTo = 0;
    *sizeTo = 0;
    return VivSearch{entry, false, 0};
}

}  // namespace

/* The file named at `path` -- after its last backslash, 0x1d bytes of it,
 * copied into the code's frame (strncpy) -- looked up in the archive's
 * header `header` (vivEntry).  The frame's 0x24 bytes past the copy are 0:
 * a name of 0x1d bytes or more, which strncpy leaves without its ending,
 * the code compares on into what its frame held (the game's names are
 * shorter). */
VivSearch host::vivFile(App* app, u32 header, const char* path, u32* offsetTo, u32* sizeTo)
{
    char name[0x24] = {};
    const char* const slash = std::strrchr(path, '\\');
    std::strncpy(name, slash != nullptr ? slash + 1 : path, kVivNameBytes);
    return vivEntry(app, header, name, offsetTo, sizeTo);
}

/* 0x4679f0: the entry named `wanted` (as given, no path stripped) looked for in the archive's header
 * `header`, its offset to [offsetTo] and its size to [sizeTo]. */
VivSearch host::vivEntryNamed(App* app, u32 header, const char* wanted, u32* offsetTo, u32* sizeTo)
{
    return vivEntry(app, header, wanted, offsetTo, sizeTo);
}

/* The same of the path at `path`, the offset and size to [offsetTo] and [sizeTo]. */
VivSearch vivFile(App* app, u32 header, u32 path, u32 offsetTo, u32 sizeTo)
{
    return host::vivFile(app, header, arena::text(app, path), &app->getMemory<u32>(offsetTo),
                         &app->getMemory<u32>(sizeTo));
}

namespace
{

/* The window's rows below its top moved up one (native_ea_memory.h's moveMemory),
 * the last cleared (0x4e070c), the cursor at its start -- once the cursor is
 * past the page. */
void scrolled(App* app)
{
    if (s32(at(app, kMonoCursor)) < s32(kPageBytes))
        return;
    const u32 top = byte(app, kMonoTop);
    const u32 page = at(app, kMonoPage);
    ea::moveMemory(app, page + top * kRowBytes, page + (top + 1) * kRowBytes,
                                                 (kRows - 1 - top) * kRowBytes);
    ea::clearBytes(app, at(app, kMonoPage) + kLastRow, kRowBytes);
    put(app, kMonoCursor, kLastRow);
}

/* The monitor's page cleared, a dword at a time, under the trace's lock,
 * while the trace's level is 2 or more.  The cursor stays. */
void pageCleared(App* app)
{
    if (s32(at(app, kTraceLevel)) < kTraceWrites)
        return;
    traceLockMade(app);
    traceEnter(app);
    for (u32 offset = 0; offset < kPageBytes; offset += 4)
        put(app, at(app, kMonoPage) + offset, 0);
    traceLeave(app);
}

/* The text `text` written at the monitor's cursor: each byte from 0x20 a
 * cell in the attribute (the window scrolled first if the cursor is past the
 * page); 8 a cell back, 9 on to the next tab, 0xa the next row's start
 * (scrolled), 0xb the window's top, 0xc the page cleared and the window's
 * top; 0x0e the next byte the attribute.  The code does it while the trace's
 * level is 2 or more, which its callers have asked already (nfs3.exe's data
 * has 2, and nothing of the game's sets it). */
void monoText(App* app, const char* text)
{
    const u32 length = u32(std::strlen(text));
    bool attributeNext = false;
    for (u32 i = 0; s32(i) < s32(length); ++i)
    {
        const u8 c = u8(text[i]);
        if (attributeNext)
        {
            attributeNext = false;
            putByte(app, kMonoAttribute, c);
            continue;
        }
        attributeNext = c == kAttributeEscape;
        const u32 cursor = at(app, kMonoCursor);
        if (c >= kFirstPrinted)
        {
            scrolled(app);
            const u32 next = at(app, kMonoCursor) + 2;
            const u32 cell = (u32(byte(app, kMonoAttribute)) << 8) | c;
            put(app, kMonoCursor, next);
            app->getMemory<u16>(at(app, kMonoPage) + next - 2) = u16(cell);
            continue;
        }
        const u8 control = u8(c - kBackspace);
        if (control > kLastControl)
            continue;
        switch (control)
        {
        case 0:  // backspace
            if (s32(cursor) >= 2)
                put(app, kMonoCursor, cursor - 2);
            break;
        case 1:  // tab: the column on to the next multiple of the tab's width
        {
            const u32 tab = byte(app, kMonoTab);
            if (tab <= 1)
                break;
            const s32 rowStart = s32(cursor) / s32(kRowBytes) * s32(kRowBytes);
            const s32 column = (s32(cursor) - rowStart) / 2;
            const u32 columnBytes = u32((column / s32(tab) + 1) * s32(tab) * 2);
            put(app, kMonoCursor, columnBytes + u32(rowStart));
            break;
        }
        case 2:  // newline: the next row's start, the window scrolled at the bottom
        {
            const u32 row = u32(s32(cursor) / s32(kRowBytes));
            put(app, kMonoCursor, (row + 1) * kRowBytes);
            scrolled(app);
            break;
        }
        case 3:  // the window's top
            put(app, kMonoCursor, byte(app, kMonoTop) * kRowBytes);
            break;
        case 4:  // the page cleared, the window's top
            pageCleared(app);
            put(app, kMonoCursor, byte(app, kMonoTop) * kRowBytes);
            break;
        }
    }
}

/* A format's arguments as the trace's callers hand them: the words a typed
 * caller has, or the va_list -- the arena address of the next one -- of a
 * call whose caller pushed them. */
struct Arguments
{
    const arena::Words* words;
    u32 list;
};

/* The text vsprintf makes of `format` (the game's memory's, or a host
 * string) with `arguments`, into the code's 0x100 bytes of frame (the text
 * longer than that runs on in the room after them). */
template <typename Format>
std::string traceText(App* app, Format format, const Arguments& arguments)
{
    std::string text;
    if (arguments.words != nullptr)
    {
        if constexpr (std::is_same_v<Format, u32>)
            text = crt::host::format(app, format, *arguments.words);
        else
            text = crt::host::formatText(app, format, *arguments.words);
    }
    else
    {
        std::string buffer(0x1000, '\0');
        u32 list = arguments.list;
        if constexpr (std::is_same_v<Format, u32>)
            crt::host::vsprintf(app, buffer.data(), format, list);
        else
            crt::host::vsprintfText(app, buffer.data(), format, list);
        text = buffer.c_str();
    }
    return text;
}

/* EA's trace, printf's way, the format `format` and its `arguments`, written
 * to the monitor (monoText) under the trace's lock -- formatted (vsprintf)
 * into the code's frame. */
template <typename Format>
void tracePrinted(App* app, Format format, const Arguments& arguments)
{
    traceLockMade(app);
    traceEnter(app);
    const std::string text = traceText(app, format, arguments);
    monoText(app, text.c_str());
    traceLeave(app);
}

/* The cursor moved to `column` and `row`, if they are on the page. */
void cursorTo(App* app, u32 column, u32 row)
{
    if (s32(column) >= 0 && s32(column) < kColumns && s32(row) >= 0 && s32(row) < kRows)
        put(app, kMonoCursor, (row * u32(kColumns) + column) * 2);
}

/* 0x4e0980's: tracePrinted at `column` and `row` (the cursor moved there,
 * once the lock is taken, if they are on the page), the format's
 * `arguments`; nothing while the trace's level is under 2. */
template <typename Format>
void printedAt(App* app, u32 column, u32 row, Format format, const Arguments& arguments)
{
    if (s32(at(app, kTraceLevel)) < kTraceWrites)
        return;
    // The cursor is moved after the lock is taken: tracePrinted's own steps,
    // with the move between them.
    traceLockMade(app);
    traceEnter(app);
    cursorTo(app, column, row);
    const std::string text = traceText(app, format, arguments);
    monoText(app, text.c_str());
    traceLeave(app);
}

/* The scrolling window's top row `row` (0 to 24, else as it was), under the
 * trace's lock. */
void windowTopSet(App* app, u32 row)
{
    traceLockMade(app);
    traceEnter(app);
    if (s32(row) >= 0 && s32(row) < kRows)
        putByte(app, kMonoTop, u8(row));
    traceLeave(app);
}

/* The monitor's page `page`: 0xb0000 + page * 0x8000, kept and back. */
u32 monitorPage(App* app, u32 page)
{
    const u32 address = (page << kMonoPageShift) + kMonoMemory;
    put(app, kMonoPage, address);
    return address;
}

}  // namespace

/* 0x4e0980: printedAt, its column, row, format and the format's arguments (`words`). */
void monoPrintedAt(App* app, u32 column, u32 row, u32 format, arena::Words words)
{
    printedAt(app, column, row, format, Arguments{&words, 0});
}

/* The same of a host string's format. */
void host::monoPrintedAt(App* app, u32 column, u32 row, const char* format, arena::Words words)
{
    printedAt(app, column, row, format, Arguments{&words, 0});
}

/* 0x4e08f0: EA's trace, printf's way, `format` and its arguments (`words`): tracePrinted while the trace's
 * level is 2 or more. */
void monoPrinted(App* app, u32 format, arena::Words words)
{
    if (s32(at(app, kTraceLevel)) < kTraceWrites)
        return;
    tracePrinted(app, format, Arguments{&words, 0});
}

/* The same of a host string's format. */
void host::monoPrinted(App* app, const char* format, arena::Words words)
{
    if (s32(at(app, kTraceLevel)) < kTraceWrites)
        return;
    tracePrinted(app, format, Arguments{&words, 0});
}

/* 0x4e0ca0: the monitor's page cleared (pageCleared). */
void monoCleared(App* app)
{
    pageCleared(app);
}

/* 0x4e0d50: the attribute the monitor's text is written in, `attribute`'s
 * low byte; eax left as handed. */
u32 monoAttributeSet(App* app, u32 attribute)
{
    putByte(app, kMonoAttribute, u8(attribute));
    return attribute;
}

/* EA's random numbers seeded from `seed`: their six words, each the one
 * before plus a constant.  The last back. */
u32 randomSeeded(App* app, u32 seed)
{
    static const u32 steps[] = {0xf22d0e56, 0x96041893, 0x3df3b646, 0x40dde76d, 0x97327ae1, 0xd1a9fbe7};
    for (u32 i = 0; i < 6; ++i)
    {
        seed += steps[i];
        put(app, kRandom + 4 * i, seed);
    }
    return seed;
}

namespace
{

/* Whether the file named `name` is there: opened (openToRead, its handle,
 * where and size into the code's frame) with the complaint at a missing one
 * off -- so no Error takes the name by address -- closed again
 * (closeChecked). */
bool thereOpened(App* app, const char* name)
{
    u32 handle = 0, where = 0, size = 0;
    const u32 complain = at(app, kComplain);
    put(app, kComplain, 0);
    ea::host::openedToRead(app, name, &handle, &where, &size);
    if (handle != 0)
        ea::closeChecked(app, handle);
    put(app, kComplain, complain);
    return handle != 0;
}

/* loadfileadr: the file named `name` loaded whole into a block allocated
 * with `flags`; its size kept at 0x5643f8.  The load's hook (0x567868), if
 * set, is handed the block, the name and the flags, and what it gives back is
 * the block (none: the block freed).  The block, or 0.  The open's handle,
 * where and size are the code's frame's words.  The name's text, and its
 * address where the game's memory holds it (0 for a host string): the block
 * is named by its text, and the hook and Error, which take it by address,
 * find a host string's in the arena (LocalText) until they have host forms.
 * Port: the music stream is no longer topped up before and after the load
 * (0x4ff7c0, 0x4ff7e0), which kept one CD drive from seeking under the music;
 * the stream reads on between the load's blocks. */
u32 loadOf(App* app, const char* name, u32 nameAt, u32 flags)
{
    u32 size = 0, where = 0, handle = 0;
    const auto opened = nameAt != 0 ? ea::openedToRead(app, nameAt, &handle, &where, &size)
                                    : ea::host::openedToRead(app, name, &handle, &where, &size);
    if (opened == 0 || size == 0)
    {
        // Not there, or empty: closed if it was opened.
        if (handle != 0)
            ea::closeChecked(app, handle);
        return 0;
    }
    const u32 bytes = size;
    put(app, kWhere, kLoadFile);
    put(app, kWhereLine, kLoadLine);
    put(app, kWhereFunction, kLoadFunction);
    const auto block = ea::reservedNamed(app, name, nameAt, bytes, flags);
    if (block != 0)
    {
        ea::readChecked(app, handle, block, size);
        put(app, kLoadedSize, size);
    }
    ea::closeChecked(app, handle);
    if (at(app, kLoadHook) == 0 || block == 0)
        return block;
    // The hook is a flag in the game's memory: 0 in nfs3.exe's data; eamisc::eaSetLoadHook switches it on,
    // and the check of a block's CRC then runs as C++ on the block and the name, which is all it reads.
    u32 other;
    {
        const arena::LocalText named(app, name, nameAt);
        other = frontend::ealibrary::blockCheckCrc(app, block, named.address());
    }
    if (other == 0)
        ea::purgeBlock(app, block);
    return other;
}

}  // namespace

/* Whether the file named `name` is there (thereOpened). */
bool fileThere(App* app, u32 name)
{
    return thereOpened(app, arena::text(app, name));
}

/* The same of a host string. */
bool host::fileThere(App* app, const char* name)
{
    return thereOpened(app, name);
}

/* loadOf the file named at `name`. */
u32 loadWhole(App* app, u32 name, u32 flags)
{
    return loadOf(app, arena::text(app, name), name, flags);
}

/* loadOf a host string. */
u32 host::loadWhole(App* app, const char* name, u32 flags)
{
    return loadOf(app, name, 0, flags);
}

/* loadWhole with the complaint at a missing file off. */
u32 loadQuietly(App* app, u32 name, u32 flags)
{
    const u32 complain = at(app, kComplain);
    put(app, kComplain, 0);
    const auto block = ea::loadWhole(app, name, flags);
    put(app, kComplain, complain);
    return block;
}

/* The same of a host string. */
u32 host::loadQuietly(App* app, const char* name, u32 flags)
{
    const u32 complain = at(app, kComplain);
    put(app, kComplain, 0);
    const auto block = ea::host::loadWhole(app, name, flags);
    put(app, kComplain, complain);
    return block;
}

/* 0x42d510's core: the game's own trace, compiled out: nothing. */
void traceOff(App*)
{
}

}  // namespace ea
}  // namespace nfs3hp
