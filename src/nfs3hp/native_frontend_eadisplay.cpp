#include "native_frontend_eadisplay.h"
#include "native_load_saves.h"
#include "crt.h"
#include "native_game.h"
#include "native_ea_files.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_renderformats.h"
#include "native_frontend_simviews.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_debugscreen.h"
#include "native_frontend_appwindow.h"
#include "native_frontend.h"
#include "os_video.h"
#include "native_render.h"
#include <nfs3hp.h>
#include <lib/app.h>
#include <SDL3/SDL.h>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <cstddef>

namespace nfs3hp
{
namespace
{

/* A typed core called as C++ whose function changes no register but eax: the first `Taken` of `words` its arguments,
 * its result in eax. */
template <auto Core, std::size_t... I>
auto directOf(nfs::App* app, const nfs::u32* words, std::index_sequence<I...>)
{
    if constexpr (std::is_invocable_v<decltype(Core), nfs::App*, decltype(words[I])...>)
        return Core(app, words[I]...);
    else
        return Core(app, words[I]...);
}

template <auto Core, std::size_t Taken, typename... Words>
nfs::u32 directKept(nfs::App* app, Words... words)
{
    const nfs::u32 all[] = { nfs::u32(words)..., 0 };
    const auto result = directOf<Core>(app, all, std::make_index_sequence<Taken>{});
    if constexpr (std::is_same_v<std::remove_cv_t<decltype(result)>, nfs::u32>)
        return result;
    else
        return *result;
}

}  // namespace
}  // namespace nfs3hp

/* EA's libraries, the parts left of them:
 *
 *   the memory viewer  a full-screen browser of the memory pools, drawn through a
 *                      table of functions the caller hands in (0x497620 and all
 *                      down to 0x49a400).  The game reaches it only from two of the
 *                      library's debug keys (0x52b8d0, 0x52bb20, bound to keys 4 and
 *                      5 by 0x517de0 through 0x50c5d4), so it is a debug screen: its
 *                      tables are 0x56b170 and 0x56b198, its keys Up, Down, PgUp, PgDn,
 *                      Left, Right, Enter (a menu of VIEW and HEX DUMP), Space, C, H, S
 *                      and P;
 *   the text's fonts   0x4d0d50, read once;
 *   udff               a file or a block of memory read a word at a time (0x4dc0e0,
 *                      0x4dc1b0, 0x4dc1e0);
 *   a file's size      0x4e4360, 0x4e43a0;
 *   drawing surfaces   the bitmap drawn into (0x4ead90, 0x4eada0), and it saved as
 *                      a TGA, the screenshot, by a debug key too (0x4eaeb0 to 0x4eb160);
 *   DirectDraw         what the library would create a display with, reached from
 *                      0x507b10 and 0x507bc0 (0x4eb430 to 0x4ec1a0).
 *
 * All their state stays in arena memory.  Windows' functions and DirectDraw's methods are the
 * port's own, called as C++; what each function leaves in eax is kept.
 *
 * Each function is a typed core in frontend::eadisplay (native_frontend_eadisplay.h), in a frame of its own
 * where the game's function hands a buffer of its frame to a function that takes it by address
 * (fe::Locals).  A core calls this file's and native_frontend_ealibrary.cpp's as C++, and
 * the typed cores of EA's libraries, of native_frontend_eamisc.cpp and of the other files with a
 * header (_wata, _wina, _watb, _simc, _rendf). */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;

/* ---------------------------------------------------------------------------
 * The memory viewer's state
 * ------------------------------------------------------------------------- */
constexpr u32 kConsole = 0x79f5a4;       // the table of drawing functions
constexpr u32 kRowsTotal = 0x79f59c;     // the screen's height in characters
constexpr u32 kColumnsTotal = 0x79f5c0;  // its width
constexpr u32 kListCursor = 0x79f5a0;    // the block 0x499400 last gave
constexpr u32 kNeedHeader = 0x79f5a8;
constexpr u32 kBlockCount = 0x79f5ac;
constexpr u32 kLastColumn = 0x79f5b0;
constexpr u32 kRedrawAll = 0x79f5b4;
constexpr u32 kListTop = 0x79f5b8;       // the first screen row of the list
constexpr u32 kHeaderRow = 0x79f5bc;
constexpr u32 kBlockTable = 0x79f5c4;    // 8 bytes a block: the block, its owner's value
constexpr u32 kFirstShown = 0x79f5c8;
constexpr u32 kPageSize = 0x79f5cc;
constexpr u32 kListed = 0x79f5d0;
constexpr u32 kLastShown = 0x79f5d4;
constexpr u32 kPreviousSelected = 0x79f5d8;
constexpr u32 kBlockTableGiven = 0x79f5dc;
constexpr u32 kMenuEntries = 0x79f524;   // 12 bytes each: 8 of its name, its function
constexpr u32 kMenuCount = 0x5662e0;
constexpr u32 kMenuAdded = 0x9f25a0;
constexpr u32 kSelected = 0x55e558;
constexpr u32 kPoolShown = 0x55e55c;
constexpr u32 kPools = 0x9ef5c0;
constexpr u32 kHeaderKept = 0x55e560;
constexpr u32 kColumnsUsed = 0x55e564;
constexpr u32 kFirstColumn = 0x55e568;
constexpr u32 kColumnWidths = 0x55e56c;
constexpr u32 kListFresh = 0x55e590;
constexpr u32 kClearOld = 0x55e594;
constexpr u32 kClearColumns = 0x55e598;
constexpr u32 kClearRows = 0x55e59c;
constexpr u32 kSortChoosing = 0x55e5a0;
constexpr u32 kSortColumn = 0x55e5a4;
constexpr u32 kSortAscending = 0x55e5a8;
constexpr u32 kHexNumbers = 0x55e5ac;
constexpr u32 kShowFile = 0x55e5b0;      // the status line says the block's file
constexpr u32 kShapeBits = 0x566d54;     // bits a pixel by a shape's type

constexpr u32 kSpaceText = 0x53c094;     // " "
constexpr u32 kThreeLetters = 0x53c0dc;  // "%3s"

constexpr std::uint16_t kFreeBlock = 0x4246, kUsedBlock = 0x424d;  // 'FB', 'MB'
constexpr u32 kShpi = 0x53485049, kShpf = 0x53485046;

// The keys, as the console's function gives them.
constexpr u32 kKeyEnter = 0x0d, kKeyEscape = 0x1b, kKeyUp = 0x4800, kKeyPageUp = 0x4900;
constexpr u32 kKeyLeft = 0x4b00, kKeyRight = 0x4d00, kKeyDown = 0x5000, kKeyPageDown = 0x5100;

// What a menu row's function word holds (0 for none).
enum class MenuAction : u32
{
    None = 0,
    ViewShapes = 1,
    HexDump = 2,
};


/* The console: the functions the viewer draws through.  memViewerRun is handed one of two sets, the
 * window's or the mono screen's (debugscreen::viewerOnWindow and debugscreen::viewerOnMono, the debug keys'), and keeps
 * the choice in kConsole (0 the window's, 1 the mono screen's).  Each method calls the chosen set's
 * function as C++ with what the method is handed; the mono screen's start and end do nothing.  What a
 * function that does nothing leaves in eax, the set's table in the game, is 0 here. */
class Console
{
public:
    explicit Console(Arena& arena) : m_guest(arena) {}

    u32 begin() { return mono() ? 0 : frontend::debugscreen::windowStart(app()); }
    u32 end() { return mono() ? 0 : frontend::debugscreen::windowEnd(app()); }
    /* 0 columns, 1 rows, 2 pixels across, 3 down, 4 whether graphical. */
    u32 metric(u32 which)
    {
        return mono() ? frontend::debugscreen::monoSize(app(), which) : frontend::debugscreen::windowSize(app(), which);
    }
    /* At a column and a row, printf's arguments after them. */
    u32 print(std::initializer_list<u32> stack)
    {
        const auto word = [&](std::size_t i) { return i < stack.size() ? stack.begin()[i] : 0u; };
        // The format's words, after the column, the row and the format.
        arena::Words rest({});
        for (std::size_t i = 3; i < stack.size() && rest.count < arena::Words::kMost; ++i)
            rest.word[rest.count++] = word(i);
        if (!mono())
            return frontend::debugscreen::host::printAtCell(app(), word(0), word(1), word(2), rest);
        // The trace's print at a cell.
        ea::monoPrintedAt(app(), word(0), word(1), word(2), rest);
        return 0;
    }
    /* At a column and a row, a host text the format. */
    u32 printText(u32 x, u32 y, const std::string& text)
    {
        if (!mono())
            return frontend::debugscreen::host::printAtCell(app(), x, y, text.c_str(), arena::Words({}));
        ea::host::monoPrintedAt(app(), x, y, text.c_str(), arena::Words({}));
        return 0;
    }
    u32 drawShape(u32 shape, u32 bits, u32 x, u32 y)
    {
        (void)bits;
        return mono() ? frontend::debugscreen::showCentred(app(), shape) : frontend::debugscreen::blitOnBlack(app(), shape, x, y);
    }
    u32 key() { return mono() ? frontend::debugscreen::monoWaitKey(app()) : frontend::debugscreen::windowWaitKey(app()); }
    u32 init()
    {
        if (mono())
            frontend::debugscreen::monoClearJump(app());
        else
            frontend::debugscreen::nothing52b9d0(app());
        return 0;
    }
    /* A block of the screen cleared: column, row, columns, rows; the colour on the stack. */
    void clear(u32 x, u32 y, u32 w, u32 h, u32 colour)
    {
        if (mono())
            frontend::debugscreen::monoFill(app(), x, y, w, h, colour);
        else
            frontend::debugscreen::fillCells(app(), x, y, w, h, colour);
    }
    u32 colours(u32 foreground, u32 background)
    {
        if (mono())
            return frontend::debugscreen::monoAttribute(app(), foreground);
        frontend::debugscreen::setTextColours(app(), foreground, background);
        return 0;
    }

private:
    nfs::App* app() const { return m_guest.app(); }
    bool mono() const { return m_guest.dword(kConsole) != 0; }

    Arena& m_guest;
};

u32 sprintf1(Arena& arena, u32 buffer, u32 format, u32 value)
{
    return crt::sprintf(arena.app(), buffer, format, arena::Words{value});
}

/* The text sprintf makes of the format at `format` with `words`, as a host string. */
std::string formatted(Arena& arena, u32 format, const arena::Words& words)
{
    return crt::host::format(arena.app(), format, words);
}

std::string formatted1(Arena& arena, u32 format, u32 value)
{
    return formatted(arena, format, arena::Words{value});
}

/* 0x49a400 (memViewerFreeFileName) on a host string: its ?? become the first two digits no
 * file has, or xx if there is none. */
void freeFileName(nfs::App* app, std::string& name)
{
    std::size_t place = 0;
    while (name[place] != 0x3f)
        ++place;
    std::int32_t number = 0;
    for (; number < 100; ++number)
    {
        name[place] = char(number / 10 + 0x30);
        name[place + 1] = char(number % 10 + 0x30);
        if (!ea::host::fileThere(app, name.c_str()))
            break;
    }
    if (number >= 100)
    {
        name[place + 1] = 0x78;
        name[place] = name[place + 1];
    }
}

/* 0x4993b0: the first block of the pool shown. */
u32 firstBlock(Arena& arena)
{
    return arena.dword(arena.dword(kPools + arena.dword(kPoolShown) * 4) + 8);
}

/* 0x499480, 0x499490: a block's data and flags. */
u32 blockData(u32 block)
{
    return block + 0x10;
}

u32 blockFlags(Arena& arena, u32 block)
{
    return arena.word(block + 2);
}

/* 0x499460: a block's size, the block selected's for none. */
u32 blockSize(Arena& arena, u32 block)
{
    if (block == 0)
        block = arena.dword(arena.dword(kBlockTable) + arena.dword(kSelected) * 8);
    return arena.dword(block + 4);
}

/* 0x499580: whether a block is free space. */
bool blockIsFree(Arena& arena, u32 block)
{
    return arena.word(block) == kFreeBlock;
}

u32 listedBlock(Arena& arena, u32 index)
{
    return arena.dword(arena.dword(kBlockTable) + index * 8);
}

/* 0x499e90: the bits a pixel of a shape's type. */
u32 shapeBits(Arena& arena, u32 shape)
{
    return arena.byte((arena.dword(shape) & 0x7f) + kShapeBits);
}

/* The word 2 bytes on, as the code reads it: the top half of the dword at `at`, signed. */
u32 highWord(Arena& arena, u32 at)
{
    return u32(s32(arena.dword(at)) >> 16);
}

/* The first four bytes, each without its top bit, as one big-endian word: a pack's tag. */
u32 tagOf(Arena& arena, u32 at)
{
    u32 tag = 0;
    for (u32 i = 0; i < 4; ++i)
        tag = (tag << 8) | (arena.byte(at + i) & 0x7f);
    return tag;
}

/* The pool's numbers (0x499330), and 0x497d20 given them. */
struct PoolTotals
{
    u32 total, used, available, largest;
};

void measureAndShow(Arena& arena, PoolTotals& totals)
{
    frontend::eadisplay::memPoolTotals(arena.app(), &totals.total, &totals.used,
                                                          &totals.available, &totals.largest);
    frontend::eadisplay::memViewerStatsLine(arena.app(), totals.total, totals.used,
                                                                totals.available, totals.largest);
}

}  // namespace

/* 0x497620: the viewer: the console's table in eax, until Escape. */
nfs::u32 frontend::eadisplay::memViewerRun(App* app, bool mono)
{
    Arena g(app);
    // The block table's room of its own when none is given (the original's under its stack pointer, when the stack had
    // 0x2000 bytes to spare), whose address the viewer keeps at kBlockTable while it runs.
    std::optional<arena::Locals> tableRoom;
    Console console(g);
    PoolTotals totals = {};
    g.setDword(kConsole, mono ? 1 : 0);
    console.init();
    u32 blocks = memPoolCountBlocks(app);
    if (const u32 given = g.dword(kBlockTableGiven))
        g.setDword(kBlockTable, given);
    else
    {
        tableRoom.emplace(app, 0x2000u);
        g.setDword(kBlockTable, tableRoom->address());
    }
    memViewerOpen(app);
    if (g.dword(kMenuAdded) == 0)
    {
        appfiles::registryAddEntry(app, 0x53bff8u, u32(MenuAction::ViewShapes));
        appfiles::registryAddEntry(app, 0x53c000u, u32(MenuAction::HexDump));
        g.setDword(kMenuAdded, 1);
    }
    memViewerFirstDraw(app, blocks);

    for (;;)
    {
        const u32 key = console.key();
        g.setDword(kSortChoosing, 0);
        bool moved = false;
        g.setDword(kRedrawAll, 0);
        g.setDword(kNeedHeader, 0);
        const u32 otherFile = g.dword(kShowFile) ^ 1;
        const u32 page = g.dword(kPageSize) - 1;
        const std::int32_t lastBlock = std::int32_t(g.dword(kListed) - 1);
        switch (key)
        {
        case kKeyDown:
        {
            g.setDword(kShowFile, 0);
            const u32 selected = g.dword(kSelected);
            g.setDword(kPreviousSelected, selected);
            if (lastBlock > std::int32_t(selected))
            {
                moved = true;
                g.setDword(kSelected, selected + 1);
            }
            const u32 last = g.dword(kLastShown);
            if (std::int32_t(last) < std::int32_t(g.dword(kSelected)))
            {
                g.setDword(kRedrawAll, 1);
                g.setDword(kFirstShown, g.dword(kFirstShown) + 1);
                g.setDword(kLastShown, last + 1);
            }
            break;
        }
        case kKeyUp:
        {
            const u32 selected = g.dword(kSelected);
            g.setDword(kPreviousSelected, selected);
            g.setDword(kShowFile, 0);
            if (std::int32_t(selected) > 0)
            {
                moved = true;
                g.setDword(kSelected, selected - 1);
            }
            const u32 first = g.dword(kFirstShown);
            if (std::int32_t(first) > std::int32_t(g.dword(kSelected)))
            {
                g.setDword(kRedrawAll, 1);
                g.setDword(kFirstShown, first - 1);
                g.setDword(kLastShown, g.dword(kLastShown) - 1);
            }
            break;
        }
        case kKeyPageDown:
        {
            g.setDword(kShowFile, 0);
            const u32 selected = g.dword(kSelected);
            const u32 last = g.dword(kLastShown);
            g.setDword(kPreviousSelected, selected);
            if (std::int32_t(selected) < std::int32_t(last))
            {
                g.setDword(kSelected, last);
                g.setDword(kRedrawAll, 1);
            }
            else if (lastBlock > std::int32_t(last))
            {
                if (std::int32_t(last + g.dword(kPageSize)) > std::int32_t(g.dword(kListed)))
                {
                    const u32 by = u32(lastBlock) - last;
                    g.setDword(kLastShown, u32(lastBlock));
                    g.setDword(kFirstShown, g.dword(kFirstShown) + by);
                }
                else
                {
                    g.setDword(kFirstShown, last);
                    g.setDword(kLastShown, last + page);
                }
                g.setDword(kRedrawAll, 1);
            }
            break;
        }
        case kKeyPageUp:
        {
            const u32 selected = g.dword(kSelected);
            const u32 first = g.dword(kFirstShown);
            g.setDword(kPreviousSelected, selected);
            g.setDword(kShowFile, 0);
            if (std::int32_t(selected) > std::int32_t(first))
            {
                g.setDword(kSelected, first);
                g.setDword(kRedrawAll, 1);
            }
            else if (std::int32_t(first) > 0)
            {
                if (std::int32_t(first - g.dword(kPageSize)) < 0)
                {
                    const u32 last = g.dword(kLastShown);
                    g.setDword(kFirstShown, 0);
                    g.setDword(kLastShown, last - first);
                }
                else
                {
                    g.setDword(kLastShown, first);
                    g.setDword(kFirstShown, first - page);
                }
                g.setDword(kRedrawAll, 1);
            }
            break;
        }
        case kKeyRight:
        {
            const u32 last = g.dword(kLastColumn);
            g.setDword(kShowFile, otherFile);
            if (std::int32_t(last) < 8)
            {
                g.setDword(kNeedHeader, 1);
                g.setDword(kFirstColumn, g.dword(kFirstColumn) + 1);
                g.setDword(kLastColumn, last + 1);
            }
            g.setDword(kRedrawAll, 1);
            break;
        }
        case kKeyLeft:
        {
            const u32 first = g.dword(kFirstColumn);
            g.setDword(kShowFile, otherFile);
            if (std::int32_t(first) > 2)
            {
                g.setDword(kNeedHeader, 1);
                g.setDword(kFirstColumn, first - 1);
                g.setDword(kLastColumn, g.dword(kLastColumn) - 1);
            }
            g.setDword(kRedrawAll, 1);
            break;
        }
        case 0x53:  // S: sort
            memViewerSortMode(app, blocks);
            break;
        case 0x48:  // H: hexadecimal or decimal
            g.setByte(kHexNumbers, std::uint8_t(g.byte(kHexNumbers) ^ 1));
            measureAndShow(g, totals);
            g.setDword(kRedrawAll, 1);
            break;
        case 0x43:  // C: the next pool
            g.setDword(kShowFile, 0);
            memViewerNextClass(app);
            g.setDword(kClearOld, 1);
            g.setDword(kListFresh, 1);
            memPoolTotals(app, &totals.total, &totals.used, &totals.available,
                                                   &totals.largest);
            blocks = memPoolCountBlocks(app);
            g.setDword(kBlockCount, blocks);
            g.setDword(kListed, memViewerListBlocks(app, blocks));
            memViewerStatsLine(app, totals.total, totals.used, totals.available,
                                                         totals.largest);
            g.setDword(kNeedHeader, 1);
            g.setDword(kRedrawAll, 1);
            break;
        case 0x20:  // Space: view the block
            memViewerViewShapes(app);
            measureAndShow(g, totals);
            g.setDword(kNeedHeader, 1);
            g.setDword(kRedrawAll, 1);
            break;
        case kKeyEnter:  // the menu of what to do with it
            memViewerMenu(app);
            measureAndShow(g, totals);
            g.setDword(kNeedHeader, 1);
            g.setDword(kRedrawAll, 1);
            break;
        case 0x50:  // P: print the map to a file
            memViewerWriteMap(app);
            break;
        default:
            break;
        }
        if (g.dword(kNeedHeader) == 1)
            memViewerHeader(app);
        if (moved || g.dword(kRedrawAll) == 1)
            memViewerRows(app);
        if (key == kKeyEscape)
            break;
    }
    memViewerClose(app);
    return kKeyEscape;
}

/* 0x497ba0: the viewer's state, and the screen's size, afresh. */
nfs::u32 frontend::eadisplay::memViewerOpen(App* app)
{
    Arena g(app);
    Console console(g);
    appfiles::windowSave(app, 0x79f3fcu);
    g.setDword(kSelected, 0);
    appfiles::textStateSave(app, 0x79f46cu);
    if (console.metric(4))
        ealibrary::fontUse(app, 0x5662e4u);
    console.begin();
    g.setDword(kRedrawAll, 1);
    g.setDword(kColumnsTotal, console.metric(0));
    g.setDword(kRowsTotal, console.metric(1));
    const u32 result = console.end();
    for (const u32 at : { kListCursor, kListed, kListTop, kHeaderKept, kHeaderRow, kPreviousSelected,
                            kFirstShown, kLastShown, kPageSize, kLastColumn, kColumnsUsed })
        g.setDword(at, 0);
    g.setDword(kRedrawAll, 1);
    g.setDword(kNeedHeader, 1);
    g.setDword(kListFresh, 1);
    for (const u32 at : { kClearOld, kClearColumns, kClearRows, kSortChoosing, kSortColumn })
        g.setDword(at, 0);
    g.setDword(kSortAscending, 1);
    g.setDword(kHexNumbers, 0);
    g.setDword(kBlockCount, 0);
    return result;
}

/* 0x497cb0: nothing, at the viewer's end. */
void frontend::eadisplay::memViewerClose(App* app)
{
    (void)app;
}

/* 0x497cc0: the whole screen, first: the numbers, the list, the header, its rows. */
void frontend::eadisplay::memViewerFirstDraw(App* app, u32 blocks)
{
    Arena g(app);
    PoolTotals totals = {};
    g.setDword(kBlockCount, blocks);
    measureAndShow(g, totals);
    g.setDword(kListed, memViewerListBlocks(app, blocks));
    memViewerHeader(app);
    memViewerRows(app);
}

/* 0x497d20: the numbers at the top, as many lines as they take: eax the total, edx
 * what is used, ebx free, ecx the largest free. */
nfs::u32 frontend::eadisplay::memViewerStatsLine(App* app, u32 total, u32 used, u32 available,
                                             u32 largest)
{
    Arena g(app);
    Console console(g);
    const u32 values[6] = { 0, 0, total, used, available, largest };
    static const u32 kHex[6] = { 0x53c00c, 0x53c01c, 0x53c028, 0x53c044, 0x53c05c, 0x53c074 };
    static const u32 kDecimal[6] = { 0x53c00c, 0x53c01c, 0x53c034, 0x53c050, 0x53c068, 0x53c084 };

    // The pool's name, which the code copies whole into its frame (over 8 bytes of 0x4975b0) and
    // prints from the copy: the same text where it is.
    const u32 poolName = g.dword(kPools + g.dword(kPoolShown) * 4);
    console.colours(0xc, 1);
    std::string line;
    std::string piece;

    // Prints the line so far and moves down.
    u32 row = 0;
    const auto putLine = [&] {
        console.begin();
        console.clear(0, row, g.dword(kColumnsTotal), 1, 1);
        console.printText(0, row, line);
        console.end();
    };
    u32 length = 0;
    for (u32 i = 0; i < 6; ++i)
    {
        if (i == 1)
            piece = formatted(g, kHex[i], arena::Words{poolName});
        else
        {
            const u32 value = i == 0 ? g.dword(kBlockCount) : values[i];
            piece = formatted1(g, g.dword(kHexNumbers) != 0 ? kHex[i] : kDecimal[i], value);
        }
        if (u32(piece.size()) + length + 1 > g.dword(kColumnsTotal) || i == 2)
        {
            putLine();
            ++row;
            if (std::int32_t(g.dword(kHeaderRow)) < std::int32_t(row))
                g.setDword(kHeaderRow, row);
            line = piece;
            length = u32(line.size());
        }
        else
        {
            if (i != 0)
                line += arena::text(app, kSpaceText);
            line += piece;
            length += 1 + u32(piece.size());
        }
    }
    putLine();
    const u32 lastRow = row;
    ++row;
    const u32 header = g.dword(kHeaderRow);
    if (std::int32_t(header) < std::int32_t(row))
    {
        g.setDword(kListTop, row);
        g.setDword(kHeaderRow, row);
    }
    return header;
}

/* 0x497fe0: the blocks of the pool into the table, in pools of odd number without the
 * free ones: eax how many to go through; how many it holds comes back. */
nfs::u32 frontend::eadisplay::memViewerListBlocks(App* app, u32 blocks)
{
    Arena g(app);
    const std::int32_t count = std::int32_t(blocks);
    const bool skipFree = (g.byte(kPoolShown) & 1) != 0;
    u32 listed = 0;
    for (std::int32_t i = 0; i < count; ++i)
    {
        // The game's code hands it i in eax too, which it does not read.
        u32 next, size, flags, zero;
        memPoolNextBlock(app, &next, &size, &flags, &zero);
        const u32 block = g.dword(kListCursor);
        if (g.word(block) == kFreeBlock && skipFree)
            continue;
        g.setDword(g.dword(kBlockTable) + u32(i) * 8, block);
        const std::uint16_t tag = g.word(block);
        ++listed;
        u32 owner = 0;
        if (tag != kFreeBlock)
            owner = appfiles::blockChecksum(app, next + 0x10, size);
        g.setDword(g.dword(kBlockTable) + u32(i) * 8 + 4, owner);
    }
    return listed;
}

/* 0x498090: the columns' header, and the list's size under it. */
nfs::u32 frontend::eadisplay::memViewerHeader(App* app)
{
    Arena g(app);
    Console console(g);
    // The columns' titles (arena addresses of their texts) and whether each column is right-aligned.
    // nfs3.exe 0x4975b8, 0x4975dc.
    static constexpr u32 kTitles[9] = { 0x53bf4c, 0x53bf50, 0x53bf58, 0x53bf60, 0x53bf64, 0x53bf6c, 0x53bf74, 0x53bf7c, 0x53bf80 };
    static constexpr u32 kRightAligned[9] = { 0, 0, 1, 1, 1, 0, 1, 1, 1 };

    const u32 kept = g.dword(kHeaderKept);
    if (kept == 0)
    {
        const u32 top = g.dword(kListTop);
        g.setDword(kHeaderRow, top);
        g.setDword(kHeaderKept, top);
    }
    else
        g.setDword(kHeaderRow, kept);
    console.begin();
    console.clear(0, g.dword(kHeaderRow), g.dword(kColumnsTotal), 1, 1);

    // Columns 0 and 1 stay on the screen.
    std::int32_t x = 0;
    const auto sortedColumn = [&](u32 column) {
        return column == g.dword(kSortColumn) && g.dword(kSortChoosing) == 1;
    };
    for (u32 column = 0; column < 2; ++column)
    {
        if (sortedColumn(column))
            console.colours(3, 5);
        else
            console.colours(2, 1);
        console.print({ u32(x), g.dword(kHeaderRow), kTitles[column] });
        x = std::int32_t(u32(x) + g.dword(kColumnWidths + column * 4) + 1);
    }
    x = std::int32_t(u32(x) - 1);
    if (x > std::int32_t(g.dword(kColumnsUsed)))
        g.setDword(kColumnsUsed, u32(x));

    // The others from the first one shown, while they fit.
    for (std::int32_t column = std::int32_t(g.dword(kFirstColumn)); column < 9; ++column)
    {
        const u32 width = g.dword(u32(column) * 4 + kColumnWidths);
        const std::int32_t end = std::int32_t(u32(x) + width + 1);
        if (end >= std::int32_t(g.dword(kColumnsTotal)))
            break;
        std::int32_t columns = std::int32_t(g.dword(kColumnsUsed) - u32(x));
        if (columns <= std::int32_t(width + 1))
            columns = std::int32_t(width + 1);
        console.clear(u32(x), g.dword(kHeaderRow), u32(columns), 1, 1);
        const u32 title = kTitles[column];
        if (sortedColumn(u32(column)))
            console.colours(3, 5);
        else
            console.colours(2, 4);
        u32 at;
        if (kRightAligned[column] == 1)
            at = u32(end) - g.length(kTitles[column]);
        else
            at = u32(x) + 1;
        console.print({ at, g.dword(kHeaderRow), title });
        g.setDword(kLastColumn, u32(column));
        x = end;
        if (x > std::int32_t(g.dword(kColumnsUsed)))
            g.setDword(kColumnsUsed, u32(x));
    }

    g.setDword(kHeaderRow, g.dword(kHeaderRow) + 1);
    console.end();
    u32 result = g.dword(kHeaderRow);
    g.setDword(kListTop, result);
    if (g.dword(kListFresh) != 0)
    {
        const u32 listed = g.dword(kListed);
        g.setDword(kFirstShown, 0);
        u32 last = g.dword(kRowsTotal) - g.dword(kListTop) - 1;
        g.setDword(kSelected, 0);
        g.setDword(kLastShown, last);
        if (std::int32_t(last) >= std::int32_t(listed))
        {
            last = listed - 1;
            g.setDword(kLastShown, last);
        }
        result = g.dword(kLastShown) - g.dword(kFirstShown) - 1;
        g.setDword(kListFresh, 0);
        g.setDword(kPageSize, result);
    }
    return result;
}

/* 0x498370: the list's rows: the names' column, then a column at a time; only the
 * rows that changed, unless all are wanted (0x79f5b4). */
nfs::u32 frontend::eadisplay::memViewerRows(App* app)
{
    Arena g(app);
    Console console(g);
    // The code's copies of the space and of the owners' kinds' names (nfs3.exe 0x497600, 0x497604).
    const char spaceText[3] = { ' ', 0, 0 };
    static constexpr u32 kinds[3] = { 0x53bf88, 0x53bf8c, 0x53bf90 };
    // Whether this row is drawn: set before the first read, and what comes before leaves it, as in
    // the code (the columns' rows go over the same rows the names' did).
    u32 drawThis = 0;
    std::string buffer;
    console.begin();
    if (g.dword(kClearOld) != 0)
    {
        console.clear(0, g.dword(kHeaderRow), g.dword(kClearColumns), g.dword(kClearRows), 1);
        g.setDword(kClearOld, 0);
    }
    if (g.dword(kRedrawAll) != 0)
    {
        const std::int32_t room = std::int32_t(g.dword(kRowsTotal) - g.dword(kHeaderRow));
        const std::int32_t listed = std::int32_t(g.dword(kListed));
        const u32 rows = u32(room < listed ? room : listed);
        g.setDword(kClearRows, rows);
        console.clear(0, g.dword(kHeaderRow), g.dword(kColumnsUsed), rows, 1);
    }
    console.colours(0, 1);

    // A row is drawn if everything is, or it is the selection, old or new.
    const auto rowChanged = [&](u32 index, u32& row) {
        if (g.dword(kRedrawAll) == 0)
        {
            if (index == g.dword(kSelected) || index == g.dword(kPreviousSelected))
                drawThis = 1;
            else
            {
                ++row;
                drawThis = 0;
            }
        }
    };

    u32 row = g.dword(kListTop);
    u32 index = g.dword(kFirstShown);
    g.setDword(kPageSize, g.dword(kLastShown) - index + 1);
    for (; std::int32_t(index) < std::int32_t(g.dword(kLastShown) + 1); ++index)
    {
        drawThis = 1;
        rowChanged(index, row);
        if (drawThis != 1)
            continue;
        const u32 selected = g.dword(kSelected);
        if (g.word(listedBlock(g, index)) == kFreeBlock)
        {
            if (index == selected)
            {
                memViewerStatusLine(app, selected);
                console.clear(0, row, g.dword(kColumnsUsed), 1, 0xb);
                console.colours(0xa, 0xb);
            }
            else
            {
                console.clear(0, row, g.dword(kColumnsUsed), 1, 9);
                console.colours(8, 9);
            }
            buffer = formatted(g, 0x53c098, arena::Words({}));
        }
        else
        {
            if (index == selected)
            {
                memViewerStatusLine(app, selected);
                console.clear(0, row, g.dword(kColumnsUsed), 1, 7);
                console.colours(6, 7);
            }
            else
            {
                console.clear(0, row, g.dword(kColumnsUsed), 1, 1);
                console.colours(0, 1);
            }
            u32 name = directKept<ea::blockNameOf, 1>(g.app(), listedBlock(g, index) + 0x10);
            const u32 length = g.length(name);
            if (std::int32_t(length) > 0xc)
                name += length - 0xc;
            buffer = formatted(g, 0x53c0a4, arena::Words{0, name});
        }
        console.printText(0, row, buffer);
        ++row;
    }

    // The other columns.
    u32 x = g.dword(kColumnWidths) + g.dword(kColumnWidths + 4) + 1;
    for (std::int32_t column = std::int32_t(g.dword(kFirstColumn)); column <= std::int32_t(g.dword(kLastColumn)); ++column)
    {
        u32 columnRow = g.dword(kListTop);
        for (u32 i = g.dword(kFirstShown); std::int32_t(i) < std::int32_t(g.dword(kLastShown) + 1); ++i)
        {
            rowChanged(i, columnRow);
            if (drawThis != 1)
                continue;
            const bool isFree = blockIsFree(g, listedBlock(g, i));
            if (i == g.dword(kSelected))
            {
                if (isFree)
                    console.colours(0xa, 0xb);
                else
                    console.colours(6, 7);
            }
            else if (isFree)
                console.colours(8, 9);
            else
                console.colours(0, 1);
            const u32 at = x + 1;
            const auto spaceAfter = [&] {
                if (u32(column) != g.dword(kLastColumn))
                    buffer += spaceText;
            };
            // A column with nothing for this row leaves it empty.
            bool show = true;
            switch (column)
            {
            case 2:  // the size
                buffer = formatted1(g, g.dword(kHexNumbers) != 0 ? 0x53c0b4 : 0x53c0bc, blockSize(g, listedBlock(g, i)));
                spaceAfter();
                break;
            case 3:  // where it is
                buffer = formatted1(g, 0x53c0c4, blockData(listedBlock(g, i)));
                spaceAfter();
                break;
            case 4:  // its flags
            {
                // The letters in the arena for 0x498e40 to write over (ten of them, no end of their own: "%7.7s"
                // reads seven) and sprintf to read.
                const arena::LocalText flagText(app, "          ");
                memViewerFlagText(app, blockFlags(g, listedBlock(g, i)), flagText.address());
                buffer = formatted1(g, 0x53c0c8, flagText.address());
                spaceAfter();
                break;
            }
            case 5:
                buffer = formatted(g, 0x53c0d0, arena::Words({}));
                spaceAfter();
                break;
            case 7:  // its owner's value
                if (blockIsFree(g, listedBlock(g, i)))
                    show = false;
                else
                {
                    buffer = formatted1(g, 0x53c0d4, g.dword(g.dword(kBlockTable) + i * 8 + 4));
                    spaceAfter();
                }
                break;
            case 8:  // its owner's kind
            {
                const u32 kind = appfiles::shapeEndsAtBend(app, listedBlock(g, i));
                buffer = formatted1(g, kThreeLetters, kinds[kind]);
                break;
            }
            default:
                show = false;
                break;
            }
            if (show)
                console.printText(at, columnRow, buffer);
            ++columnRow;
        }
        x += g.dword(u32(column) * 4 + kColumnWidths) + 1;
        if (std::int32_t(x) > std::int32_t(g.dword(kColumnsUsed)))
            g.setDword(kColumnsUsed, x);
        g.setDword(kClearColumns, g.dword(kColumnsUsed));
    }
    return console.end();
}

/* 0x4989a0: the line at the bottom, of the block selected: eax its index. */
nfs::u32 frontend::eadisplay::memViewerStatusLine(App* app, u32 index)
{
    Arena g(app);
    Console console(g);
    char text[0x100] = {};
    const u32 kind = memBlockKind(app, index);
    memViewerDescribeBlock(app, index, kind, text);
    console.clear(0, g.dword(kRowsTotal), g.dword(kColumnsUsed), 1, 0xe);
    console.colours(0xd, 0xe);
    console.printText(0, g.dword(kRowsTotal), text);
    return console.colours(0, 1);
}

/* 0x498a40: what the status line says of a block: eax its index, edx its kind
 * (0x4994a0), the text into `text`. */
nfs::u32 frontend::eadisplay::memViewerDescribeBlock(App* app, u32 index, u32 kind, char* text)
{
    Arena g(app);
    const u32 showFile = g.dword(kShowFile);
    u32 count = 0, others = 0, packed = 0, unpacked = 0;
    if (showFile != 0)
    {
        const u32 name = directKept<ea::blockNameOf, 1>(g.app(), listedBlock(g, index) + 0x10);
        return crt::host::sprintf(g.app(), text, 0x53c1ac, arena::Words{name, 0x53c0e0});
    }
    switch (kind)
    {
    case 0:
        return crt::host::sprintf(g.app(), text, 0x53c148, arena::Words({}));
    case 1:
        return crt::host::sprintf(g.app(), text, 0x53c154, arena::Words({}));
    case 3:
    {
        memViewerCountShapes(app, listedBlock(g, index) + 0x10, &count, &others, &packed,
                                                      &unpacked);
        const u32 columns = g.dword(kColumnsTotal);
        return crt::host::sprintf(g.app(), text, std::int32_t(columns) < 0x46 ? 0x53c0e4u : 0x53c10cu, arena::Words{count, packed, unpacked, others});
    }
    case 4:
        return crt::host::sprintf(g.app(), text, 0x53c16c, arena::Words({}));
    case 5:
        return crt::host::sprintf(g.app(), text, 0x53c18c, arena::Words({}));
    default:
        return crt::host::sprintf(g.app(), text, 0x53c164, arena::Words({}));
    }
}

/* 0x498b70: the entries of a pack by what they are: eax the pack, edx the number of
 * them, ebx what is no picture (hot spots, palette animation, comments, palettes), ecx
 * the packed pictures, the stack's the others. */
nfs::u32 frontend::eadisplay::memViewerCountShapes(App* app, u32 pack, u32* count, u32* others,
                                               u32* packed, u32* unpacked)
{
    Arena g(app);
    // The entry's name: four bytes, and an end.
    u32 name[2] = {};
    *count = simviews::packCount(app, pack);
    u32 i = 0;
    for (; std::int32_t(i) < std::int32_t(*count); ++i)
    {
        appwindow::tableEntry(app, pack, i, &name[0]);
        const u32 shape = ealibrary::host::shapeFileFind(app, pack, reinterpret_cast<const char*>(name));
        const u32 type = g.dword(shape) & 0x7f;
        u32* counter;
        if (type == 0x7c || type == 0x6e || type == 0x6f || (type & 0x70) == 0x20)
            counter = others;
        else
            counter = (g.dword(shape) & 0x80) != 0 ? packed : unpacked;
        ++*counter;
    }
    return *count;
}

/* 0x498bf0: the menu along the bottom of what to do with the block, by arrows and
 * Enter. */
nfs::u32 frontend::eadisplay::memViewerMenu(App* app)
{
    Arena g(app);
    Console console(g);
    const std::int32_t count = std::int32_t(g.dword(kMenuCount));
    std::int32_t chosen = 0;

    const auto drawEntry = [&](std::int32_t i) {
        if (i == chosen)
            console.colours(0x12, 0x11);
        else
            console.colours(0x10, 0xf);
        const std::string text = formatted1(g, 0x53c1c0, u32(i) * 12 + kMenuEntries);
        console.begin();
        console.printText(u32(i) * 9, g.dword(kRowsTotal), text);
        console.end();
    };

    console.begin();
    console.clear(0, g.dword(kRowsTotal), g.dword(kColumnsUsed), 1, 0xf);
    console.end();
    for (std::int32_t i = 0; i < count; ++i)
        drawEntry(i);

    bool done = false;
    while (!done)
    {
        const u32 key = console.key();
        bool moved = false;
        switch (key)
        {
        case kKeyUp:
        case kKeyDown:
        case kKeyEscape:
            done = true;
            break;
        case kKeyRight:
            if (chosen < count - 1)
            {
                moved = true;
                ++chosen;
            }
            break;
        case kKeyLeft:
            if (chosen > 0)
            {
                moved = true;
                --chosen;
            }
            break;
        case kKeyEnter:
        {
            done = true;
            // The menu's rows, which memViewerRun adds (appfiles::registryAddEntry, which nothing else
            // calls): the shapes' view and the hex dump.
            switch (MenuAction(g.dword(u32(chosen) * 12 + kMenuEntries + 8)))
            {
            case MenuAction::ViewShapes: memViewerViewShapes(app); break;
            case MenuAction::HexDump: memViewerHexDump(app); break;
            default: break;
            }
            break;
        }
        default:
            break;
        }
        if (moved)
        {
            const std::int32_t first = chosen == 0 ? 0 : chosen - 1;
            const std::int32_t last = chosen == count - 1 ? count - 1 : chosen + 1;
            for (std::int32_t i = first; i < last + 1; ++i)
                drawEntry(i);
        }
    }
    return console.colours(0, 1);
}

/* 0x498e10: the next pool that exists. */
void frontend::eadisplay::memViewerNextClass(App* app)
{
    Arena g(app);
    u32 pool = g.dword(kPoolShown);
    do
        pool = (pool + 1) & 0xf;
    while (g.dword(pool * 4 + kPools) == 0);
    g.setDword(kPoolShown, pool);
}

/* 0x498e40: a block's flags in eax as letters at edx. */
nfs::u32 frontend::eadisplay::memViewerFlagText(App* app, u32 flags, u32 text)
{
    Arena g(app);
    g.setByte(text, (flags & 0x200) != 0 ? 'e' : ' ');
    g.setByte(text + 1, (flags & 0x2000) != 0 ? 'b' : ' ');
    g.setByte(text + 3, ' ');
    g.setByte(text + 4, ' ');
    g.setByte(text + 2, (flags & 0x10) != 0 ? 'h' : ' ');
    g.setByte(text + 5, (flags & 0x40) != 0 ? 'a' : ' ');
    const u32 last = (flags & 0x8000) != 0 ? 0x73 : 0x20;
    g.setByte(text + 7, ' ');
    g.setByte(text + 8, ' ');
    g.setByte(text + 9, ' ');
    g.setByte(text + 6, std::uint8_t(last));
    return last;
}

/* 0x498f00: choosing the column to sort by: the arrows move along the header, Up
 * sorts down it and Down up it, Escape leaves. */
nfs::u32 frontend::eadisplay::memViewerSortMode(App* app, u32 blocks)
{
    Arena g(app);
    Console console(g);
    const u32 listed = g.dword(kListed);
    g.setDword(kSortChoosing, 1);
    g.setDword(kSortColumn, 0);
    g.setDword(kSortAscending, 1);
    memViewerHeader(app);
    u32 result = blocks;  // what the last call gave

    const auto sort = [&] {
        // Column 4 has nothing to sort by.
        if (g.dword(kSortColumn) <= 6 && g.dword(kSortColumn) != 4)
        {
            crt::qsort(g.app(), g.dword(kBlockTable), listed, 8, [](App* app, u32 a, u32 b) {
                return frontend::eadisplay::memViewerCompare(app, a, b, 0u, 0u);
            });
        }
    };
    bool done = false;
    while (!done)
    {
        bool headerChanged = false;
        g.setDword(kRedrawAll, 0);
        const u32 key = console.key();
        result = key;
        switch (key)
        {
        case kKeyEscape:
            g.setDword(kSortChoosing, 0);
            done = true;
            headerChanged = true;
            break;
        case kKeyUp:
            g.setDword(kSortAscending, 0);
            sort();
            g.setDword(kRedrawAll, 1);
            g.setDword(kSortChoosing, 0);
            done = true;
            headerChanged = true;
            break;
        case kKeyDown:
            g.setDword(kSortAscending, 1);
            sort();
            g.setDword(kSortChoosing, 0);
            g.setDword(kRedrawAll, 1);
            done = true;
            headerChanged = true;
            break;
        case kKeyLeft:
        {
            const u32 column = g.dword(kSortColumn);
            if (std::int32_t(column) > 0)
            {
                headerChanged = true;
                g.setDword(kSortColumn, column - 1);
            }
            const u32 first = g.dword(kFirstColumn);
            if (std::int32_t(first) > 2)
            {
                const std::int32_t now = std::int32_t(g.dword(kSortColumn));
                if (now < std::int32_t(first) && now > 1)
                {
                    headerChanged = true;
                    const u32 last = g.dword(kLastColumn);
                    g.setDword(kRedrawAll, 1);
                    g.setDword(kFirstColumn, first - 1);
                    g.setDword(kLastColumn, last - 1);
                }
            }
            break;
        }
        case kKeyRight:
        {
            const u32 last = g.dword(kLastColumn);
            if (last == g.dword(kSortColumn) && std::int32_t(last) < 8)
            {
                headerChanged = true;
                g.setDword(kRedrawAll, 1);
                g.setDword(kFirstColumn, g.dword(kFirstColumn) + 1);
                const u32 column = g.dword(kSortColumn);
                g.setDword(kLastColumn, last + 1);
                g.setDword(kSortColumn, column + 1);
            }
            if (std::int32_t(g.dword(kLastColumn)) > std::int32_t(g.dword(kSortColumn)))
            {
                const u32 first = g.dword(kFirstColumn);
                if (std::int32_t(first) > 2 && g.dword(kSortColumn) == 1)
                    g.setDword(kSortColumn, first);
                else
                    g.setDword(kSortColumn, g.dword(kSortColumn) + 1);
                headerChanged = true;
            }
            break;
        }
        default:
            break;
        }
        // Its result is what the calls leave in eax.
        if (headerChanged)
            result = memViewerHeader(app);
        if (g.dword(kRedrawAll) == 1)
            result = memViewerRows(app);
    }
    return result;
}

/* 0x499150: qsort's comparison of two entries of the block table, by the sort column,
 * the way the sort goes (0x55e5a8): eax and edx the entries. */
nfs::u32 frontend::eadisplay::memViewerCompare(App* app, u32 a, u32 b, u32 columnFirst, u32 columnSecond)
{
    Arena g(app);
    const bool ascending = g.dword(kSortAscending) != 0;
    // What is compared, first and then on a tie; columns 5 and 6 compare what the
    // registers held.
    std::int32_t first = std::int32_t(columnFirst), second = std::int32_t(columnSecond);
    std::int32_t tieFirst = 0, tieSecond = 0;
    bool tie = false;
    const u32 column = g.dword(kSortColumn);
    switch (column)
    {
    case 1:  // by name: free space has none
    {
        const auto nameOf = [&](u32 block) {
            if ((blockFlags(g, block) & 0x4000) != 0)
                return u32(0x53c1c8);
            return directKept<ea::blockNameOf, 1>(g.app(), block + 0x10);
        };
        const u32 nameA = nameOf(g.dword(a));
        const u32 nameB = nameOf(g.dword(b));
        return crt::strcmp(g.app(), ascending ? nameA : nameB, ascending ? nameB : nameA);
    }
    case 2:  // by size, then where
    {
        const u32 blockA = g.dword(a), blockB = g.dword(b);
        const std::int32_t sizeA = std::int32_t(blockSize(g, blockA));
        const std::int32_t sizeB = std::int32_t(blockSize(g, blockB));
        tieSecond = std::int32_t(blockA + 0x10);
        tieFirst = std::int32_t(blockB + 0x10);
        first = ascending ? sizeA : sizeB;
        second = ascending ? sizeB : sizeA;
        tie = true;
        break;
    }
    case 0:
    case 3:  // by where, then size
    {
        const u32 blockA = g.dword(a), blockB = g.dword(b);
        const std::int32_t whereA = std::int32_t(blockA + 0x10);
        const std::int32_t whereB = std::int32_t(blockB + 0x10);
        tieSecond = std::int32_t(blockSize(g, blockA));
        tieFirst = std::int32_t(blockSize(g, blockB));
        first = ascending ? whereA : whereB;
        second = ascending ? whereB : whereA;
        tie = true;
        break;
    }
    case 5:
    case 6:
        break;
    default:
        first = second = 0;
        break;
    }
    if (first > second)
        return 1;
    if (first != second)
        return u32(-1);
    if (!tie)
        return 0;
    if (tieFirst < tieSecond)
        return 1;
    return tieFirst == tieSecond ? 0 : u32(-1);
}

/* 0x499330: the pool's numbers: its total, used, free and largest free into what eax,
 * edx, ebx and ecx point at.  (The code leaves the last's place in eax, which no caller reads: the
 * largest free here.) */
nfs::u32 frontend::eadisplay::memPoolTotals(App* app, u32* totalAt, u32* usedAt, u32* freeAt, u32* largestAt)
{
    Arena g(app);
    const u32 head = firstBlock(g);
    const u32 pool = g.dword(g.dword(kPoolShown) * 4 + kPools);
    *totalAt = g.dword(pool + 0xc) - head;
    u32 largest = 0, used = 0, available = 0;
    for (u32 block = firstBlock(g); block != 0; block = g.dword(block + 8))
    {
        const std::uint8_t kind = g.byte(block + 3);
        if ((kind & 0x40) != 0)
        {
            const u32 size = g.dword(block + 4);
            available += size;
            if (std::int32_t(largest) < std::int32_t(size))
                largest = size;
        }
        else if ((kind & 0x80) == 0)
            used += g.dword(block + 4);
    }
    *usedAt = used;
    *freeAt = available;
    *largestAt = largest;
    return largest;
}

/* 0x4993b0: the first block of the pool shown. */
nfs::u32 frontend::eadisplay::memPoolFirstBlock(App* app)
{
    Arena g(app);
    return firstBlock(g);
}

/* 0x4993d0: how many blocks of the two kinds the pool has. */
nfs::u32 frontend::eadisplay::memPoolCountBlocks(App* app)
{
    Arena g(app);
    u32 count = 0;
    for (u32 block = firstBlock(g); block != 0; block = g.dword(block + 8))
    {
        const std::uint16_t tag = g.word(block);
        if (tag == kUsedBlock || tag == kFreeBlock)
            ++count;
    }
    return count;
}

/* 0x499400: the next block, or the first if the list is to start again: where it is,
 * its size and flags to what edx, ebx and ecx point at, 0 to the stack's. */
nfs::u32 frontend::eadisplay::memPoolNextBlock(App* app, u32* blockAt, u32* sizeAt, u32* flagsAt,
                                           u32* zeroAt)
{
    Arena g(app);
    u32 block = g.dword(kListCursor);
    if (block == 0 || g.dword(kClearOld) != 0)
    {
        block = firstBlock(g);
        g.setDword(kClearOld, 0);
    }
    else
        block = g.dword(block + 8);
    *blockAt = block;
    *flagsAt = g.word(block + 2);
    *zeroAt = 0;
    const u32 size = g.dword(block + 4);
    *sizeAt = size;
    g.setDword(kListCursor, block);
    return size;
}

/* 0x499460: a block's size, the selected one's for none. */
nfs::u32 frontend::eadisplay::viewerBlockSize(App* app, u32 block)
{
    Arena g(app);
    return blockSize(g, block);
}

/* 0x499480: a block's data. */
nfs::u32 frontend::eadisplay::memBlockData(App* app, u32 block)
{
    return blockData(block);
}

/* 0x499490: a block's flags. */
nfs::u32 frontend::eadisplay::viewerBlockFlags(App* app, u32 block)
{
    Arena g(app);
    return blockFlags(g, block);
}

/* 0x4994a0: what a listed block is: 0 free, 1 the system's, 2 unknown, 3 a pack of
 * shapes, 4 or 5 unknown high or low. */
nfs::u32 frontend::eadisplay::memBlockKind(App* app, u32 index)
{
    Arena g(app);
    const u32 block = listedBlock(g, index);
    const u32 flags = blockFlags(g, block);
    const u32 size = blockSize(g, block);
    if (blockIsFree(g, block))
        return 0;
    if ((flags & 0x8000) != 0)
        return 1;
    if (size == 0)
        return 2;
    const u32 tag = tagOf(g, block + 0x10);
    if (tag == kShpi || tag == kShpf)
        return 3;
    return (flags & 0x10) != 0 ? 4 : 5;
}

/* 0x499580: 1 if a block is free space. */
nfs::u32 frontend::eadisplay::memBlockIsFree(App* app, u32 block)
{
    Arena g(app);
    return blockIsFree(g, block) ? 1 : 0;
}

/* 0x4995b0: VIEW: the shapes of a pack one at a time, Left and Right, until Escape; or a
 * bitmap, or a window. */
nfs::u32 frontend::eadisplay::memViewerViewShapes(App* app)
{
    Arena g(app);
    const fe::Locals frame(g, 0x64);
    Console console(g);
    const u32 fp = g.locals() + 0x4c;
    const u32 nameOut = fp - 0x4c;
    u32 count = 0, others = 0, packed = 0, unpacked = 0;
    const u32 block = appfiles::screenPixels(app);

    const auto centred = [&](u32 text, u32 shorterBy) {
        const u32 columns = g.dword(kColumnsTotal), rows = g.dword(kRowsTotal);
        console.begin();
        ealibrary::drawClearClip(app, ealibrary::colourPack(app, 0xff000000u));
        console.colours(2, 1);
        console.print({ u32(s32(columns - shorterBy) >> 1), u32(s32(rows) >> 1), text });
        console.clear(0, g.dword(kRowsTotal), g.dword(kColumnsTotal), 1, 0xe);
        console.colours(0xd, 0xe);
    };
    const auto shown = [&](u32 shape, u32 bits) {
        console.begin();
        const u32 x = u32(s32(console.metric(2) - highWord(g, shape + 2)) >> 1);
        const u32 y = u32(s32(console.metric(3) - highWord(g, shape + 4)) >> 1);
        console.drawShape(shape, bits, x, y);
        console.clear(0, g.dword(kRowsTotal), g.dword(kColumnsTotal), 1, 0xe);
        console.colours(0xd, 0xe);
    };

    const u32 tag = tagOf(g, block);
    if (tag == kShpi || tag == kShpf)
    {
        memViewerCountShapes(app, block, &count, &others, &packed, &unpacked);
        std::int32_t index = 0;
        bool done = false;
        while (!done)
        {
            index = index % std::int32_t(count);
            appwindow::tableEntry(app, block, u32(index), &app->getMemory<u32>(nameOut));
            const u32 shape = ealibrary::shapeFileFind(app, block, nameOut);
            const u32 type = g.dword(shape) & 0x7f;
            const u32 bits = g.byte(type + kShapeBits);
            const auto narrow = [&] { return std::int32_t(g.dword(kColumnsTotal)) < 0x46; };
            // The numbers of a picture, on the line below it.
            const auto pictureLine = [&] {
                const u32 packedInfo = g.dword(shape + 0xc);
                console.print({ 0, g.dword(kRowsTotal), narrow() ? 0x53c1d4u : 0x53c200u, nameOut,
                                highWord(g, shape + 2), highWord(g, shape + 4), bits, g.dword(shape) & 0xff,
                                u32(s32(packedInfo << 20) >> 20), u32(s32(packedInfo << 4) >> 20),
                                highWord(g, shape + 6), highWord(g, shape + 8) });
            };
            if (type == 0x7c || type == 0x6e || type == 0x6f)
            {
                centred(0x53c2d4, 0x1f);
                if (type == 0x6f)
                    console.print({ 0, g.dword(kRowsTotal), 0x53c314 });
                else if (type == 0x7c)
                    console.print({ 0, g.dword(kRowsTotal), 0x53c2f4 });
                else
                    console.print({ 0, g.dword(kRowsTotal), 0x53c300 });
            }
            else if ((type & 0x70) == 0x20)
            {
                centred(0x53c2b4, 0x1d);
                console.print({ 0, g.dword(kRowsTotal), narrow() ? 0x53c238u : 0x53c260u, nameOut,
                                highWord(g, shape + 2), highWord(g, shape + 4), g.dword(shape) & 0xff,
                                highWord(g, shape + 6), highWord(g, shape + 8) });
            }
            else if ((g.dword(shape) & 0x80) != 0)
            {
                centred(0x53c294, 0x1c);
                pictureLine();
            }
            else
            {
                shown(shape, bits);
                pictureLine();
            }
            console.end();

            const u32 key = console.key();
            if (key == kKeyLeft)
            {
                --index;
                if (index < 0)
                    index = std::int32_t(count) - 1;
            }
            else if (key == kKeyRight)
            {
                ++index;
                if (index >= std::int32_t(count))
                    index = 0;
            }
            else
                done = key == kKeyEscape;
        }
    }
    else
    {
        if (memViewerViewBitmap(app) == 0)
            memViewerViewWindow(app);
        console.key();
    }
    console.begin();
    ealibrary::drawClearClip(app, ealibrary::colourPack(app, 0xff000000u));
    return console.end();
}

/* 0x499b30: VIEW of a window: its bitmap and the numbers of it, or why not. */
nfs::u32 frontend::eadisplay::memViewerViewWindow(App* app)
{
    Arena g(app);
    Console console(g);
    const u32 window = appfiles::screenPixels(app);
    u32 valid = g.dword(window) == 0x57494e44 ? 1 : 0;
    if (valid != 0)
        valid = appfiles::windowCheck(app, window);

    const auto saying = [&](u32 text) {
        const u32 x = g.dword(kColumnsTotal) - g.length(text);
        const u32 rows = g.dword(kRowsTotal);
        console.begin();
        ealibrary::drawClearClip(app, ealibrary::colourPack(app, 0xff000000u));
        console.colours(2, 1);
        console.print({ x >> 1, u32(s32(rows) >> 1), text });
        return console.end();
    };
    if (valid == 0)
        return saying(0x53c31c);
    const u32 shape = g.dword(window + 0x20);
    const u32 bits = shapeBits(g, shape);
    if (bits == 0)
        return saying(0x53c350);

    console.begin();
    const u32 across = console.metric(2);
    const u32 x = u32(s32(across - highWord(g, shape + 2)) >> 1);
    const u32 down = console.metric(3);
    const u32 y = u32(s32(down - highWord(g, shape + 4)) >> 1);
    console.drawShape(shape, bits, x, y);
    console.clear(0, g.dword(kRowsTotal), g.dword(kColumnsTotal), 1, 0xe);
    console.colours(0xd, 0xe);
    console.print({ 0, g.dword(kRowsTotal), 0x53c388, g.dword(window + 4), g.dword(window + 8),
                    g.byte(window + 0x1c), g.byte(window + 0x1d),
                    g.byte(window + 0x1e) == 0 ? 0x53c378u : 0x53c380u });
    return console.end();
}

/* 0x499d30: VIEW of a bitmap, if the block is the size of one: its bits a pixel back,
 * 0 if it has none. */
nfs::u32 frontend::eadisplay::memViewerViewBitmap(App* app)
{
    Arena g(app);
    Console console(g);
    const u32 shape = appfiles::screenPixels(app);
    const u32 name = directKept<ea::blockNameOf, 1>(g.app(), shape);
    const u32 size = blockSize(g, shape - 0x10);
    const u32 bits = shapeBits(g, shape);
    if (bits < 8)
        return 0;
    const u32 area = highWord(g, shape + 2) * highWord(g, shape + 4) * (bits >> 3);
    if (size != area + 0x10)
        return bits;
    console.begin();
    const u32 x = u32(s32(console.metric(2) - highWord(g, shape + 2)) >> 1);
    const u32 y = u32(s32(console.metric(3) - highWord(g, shape + 4)) >> 1);
    console.drawShape(shape, bits, x, y);
    console.clear(0, g.dword(kRowsTotal), g.dword(kColumnsTotal), 1, 0xe);
    console.colours(0xd, 0xe);
    console.print({ 0, g.dword(kRowsTotal), 0x53c3b4, name, highWord(g, shape + 2), highWord(g, shape + 4), bits });
    console.end();
    return bits;
}

/* 0x499e90: a shape's bits a pixel. */
nfs::u32 frontend::eadisplay::memShapeBits(App* app, u32 shape)
{
    Arena g(app);
    return shapeBits(g, shape);
}

/* 0x499ea0: HEX DUMP of the block, by arrows and pages, until any other key. */
nfs::u32 frontend::eadisplay::memViewerHexDump(App* app)
{
    Arena g(app);
    Console console(g);
    u32 address = appfiles::screenPixels(app);
    const u32 perRow = std::int32_t(g.dword(kColumnsTotal)) < 0x50 ? 8 : 0x10;
    memViewerHexPage(app, address, perRow);
    bool done = false;
    while (!done)
    {
        const u32 key = console.key();
        const u32 page = g.dword(kRowsTotal) * perRow;
        switch (key)
        {
        case kKeyUp:
            address -= perRow;
            break;
        case kKeyDown:
            address += perRow;
            break;
        case kKeyPageUp:
            address -= page;
            break;
        case kKeyPageDown:
            address += page;
            break;
        default:
            done = true;
            break;
        }
        memViewerHexPage(app, address, perRow);
    }
    console.begin();
    console.clear(0, 0, g.dword(kColumnsTotal), g.dword(kRowsTotal) + 1, 1);
    return console.end();
}

/* 0x499f70: a screenful of the dump: eax the address, edx the bytes a row. */
nfs::u32 frontend::eadisplay::memViewerHexPage(App* app, u32 base, u32 perRow)
{
    Arena g(app);
    Console console(g);
    if (base == 0)
        return 0;
    u32 at = base;
    console.begin();
    console.clear(0, 0, g.dword(kColumnsTotal), g.dword(kRowsTotal) + 1, 1);
    console.colours(0, 1);
    u32 row = 0;
    for (; std::int32_t(row) < std::int32_t(g.dword(kRowsTotal)); ++row)
    {
        std::string line = formatted1(g, perRow == 8 ? 0x53c3dc : 0x53c3d4, perRow * row + base);
        for (std::int32_t i = 0; i < std::int32_t(perRow); ++i)
        {
            const u32 value = g.byte(at);
            ++at;
            line += formatted1(g, 0x53c3e4, value);
        }
        line += arena::text(app, kSpaceText);
        at -= perRow;
        for (std::int32_t i = 0; i < std::int32_t(perRow); ++i)
        {
            std::uint8_t c = g.byte(at);
            ++at;
            if (c < 0x20 || c > 0x7e)
                c = 0x2e;
            line += formatted1(g, 0x53c3ec, c);  // "%c" of a character that is never 0
        }
        console.printText(0, row, line);
    }
    return console.end();
}

/* 0x49a120: P: the pool's numbers and blocks into a file of a free name. */
nfs::u32 frontend::eadisplay::memViewerWriteMap(App* app)
{
    Arena g(app);
    // The frame stays for what sprintf reads of it as text: the flags' letters have no end of their
    // own and run on into the numbers 0x499330 gives and what follows them, a free block's kind
    // after its one letter into the FILE and the 0 after it (the file's name, its lines and the
    // owners' kinds' names are C++'s).
    const fe::Locals frame(g, 0x37c);
    Console console(g);
    const u32 fp = g.locals() + 0x364 - 0x82;
    const u32 dash = fp - 0x2e2, flagText = fp + 0x56, kindText = fp + 0x72;
    // The owners' kinds' names (nfs3.exe 0x497610).
    static constexpr u32 kinds[3] = { 0x53bf88, 0x53bf8c, 0x53bf90 };
    std::string name = arena::text(app, 0x53c3f0);
    freeFileName(app, name);
    const u32 file = crt::host::fopen(g.app(), name.c_str(), arena::text(app, 0x53c400));
    if (file == 0)
    {
        console.print({ 0, 0, 0x53c564 });
        return crt::fclose(g.app(), file);
    }
    // Where they are matters: what a free block's kind has after its one letter runs on
    // into these, and the file prints it so.
    g.setDword(fp + 0x76, file);
    memPoolTotals(app, &g.app()->getMemory<u32>(fp + 0x62), &g.app()->getMemory<u32>(fp + 0x66),
                                           &g.app()->getMemory<u32>(fp + 0x6a), &g.app()->getMemory<u32>(fp + 0x6e));
    const auto hex = [&] { return g.dword(kHexNumbers) != 0; };
    crt::fprintf(g.app(), file, hex() ? 0x53c404u : 0x53c41cu, arena::Words{g.dword(fp + 0x62)});
    crt::fprintf(g.app(), file, hex() ? 0x53c434u : 0x53c44cu, arena::Words{g.dword(fp + 0x66)});
    crt::fprintf(g.app(), file, hex() ? 0x53c464u : 0x53c47cu, arena::Words{g.dword(fp + 0x6a)});
    crt::fprintf(g.app(), file, hex() ? 0x53c494u : 0x53c4b4u, arena::Words{g.dword(fp + 0x6e)});
    crt::fprintf(g.app(), file, 0x53c4d4, arena::Words({}));
    for (u32 i = 0; std::int32_t(i) < std::int32_t(g.dword(kListed)); ++i)
    {
        g.setByte(dash, 0x2d);
        g.setByte(dash + 1, 0);
        const u32 block = listedBlock(g, i);
        const u32 size = blockSize(g, block);
        const u32 data = blockData(block);
        u32 owner = 0;
        g.setDword(fp + 0x7a, 0);
        memViewerFlagText(app, blockFlags(g, block), flagText);
        std::string line;
        if (blockIsFree(g, block))
        {
            g.setByte(kindText, 0x20);
            line = formatted(g, 0x53c504, arena::Words({}));
        }
        else
        {
            const u32 entry = g.dword(kBlockTable) + i * 8;
            owner = g.dword(entry + 4);
            // The game's code hands it the owner in edx too, which it does not read.
            const u32 kind = appfiles::shapeEndsAtBend(app, g.dword(entry));
            sprintf1(g, kindText, kThreeLetters, kinds[kind]);
            const u32 blockName = directKept<ea::blockNameOf, 1>(g.app(), listedBlock(g, i) + 0x10);
            line = formatted(g, 0x53c518, arena::Words{0, blockName});
        }
        line += formatted(g, hex() ? 0x53c524u : 0x53c544u, arena::Words{size, data, flagText, dash, 0, owner, kindText});
        crt::host::fprintf(g.app(), file, line.c_str(), arena::Words({}));
    }
    return crt::fclose(g.app(), file);
}

/* 0x49a400: the file's name free: its ?? become the first two digits no file has, or
 * xx if there is none. */
nfs::u32 frontend::eadisplay::memViewerFreeFileName(App* app, u32 name)
{
    Arena g(app);
    u32 place = 0;
    while (g.byte(name + place) != 0x3f)
        ++place;
    std::int32_t number = 0;
    for (; number < 100; ++number)
    {
        g.setByte(name + place, std::uint8_t(number / 10 + 0x30));
        g.setByte(name + place + 1, std::uint8_t(number % 10 + 0x30));
        if (!ea::fileThere(app, name))
            break;
    }
    if (number >= 100)
    {
        g.setByte(name + place + 1, 0x78);
        g.setByte(name + place, g.byte(name + place + 1));
    }
    return 1;
}

namespace
{

/* What 0x4d0d50 copies of a glyph (0x4efa70) into a font's tables. */
constexpr u32 kFontSmall = 0x840188;     // the small screen's font: a second one, nudged
constexpr u32 kFontNumber = 0x840184;
constexpr u32 kFontScale = 0x84018c;
constexpr u32 kFontShapes = 0x83f6a0;
constexpr u32 kLoadedShapes = 0x567218;

}  // namespace

/* 0x4d0d50: the text's fonts: their files by the screen's width, the widths and places
 * of their glyphs into the tables at 0x83f4e0 and on, and each made a texture. */
nfs::u32 frontend::eadisplay::textLoadFonts(App* app)
{
    Arena g(app);
    std::string firstName;
    std::string secondName;
    constexpr u32 kFolder = 0x7a29b4;
    if (std::int32_t(g.dword(0x7cdac8)) >= 0x280)
    {
        firstName = formatted(g, 0x540b94, arena::Words{kFolder});
        g.setDword(kFontSmall, 0);
    }
    else
    {
        firstName = formatted(g, 0x540ba4, arena::Words{kFolder});
        secondName = formatted(g, 0x540bb0, arena::Words{kFolder});
        g.setDword(kFontSmall, 1);
    }
    if (!ea::host::fileThere(app, firstName.c_str()))
        return 0;
    if (secondName[0] != 0 && !ea::host::fileThere(app, secondName.c_str()))
        return 0;

    const u32 first = ea::host::loadWhole(app, firstName.c_str(), 0x10u);
    ealibrary::fontUse(app, first);
    const u32 shapes = g.dword(kLoadedShapes);
    g.setDword(kFontNumber, 0);
    g.setDword(kFontScale, 0x3f800000);
    g.setDword(kFontShapes, shapes);
    for (u32 i = 0; i < 0xe0; ++i)
    {
        const u32 character = i + 0x20;
        const u32 glyph = ealibrary::fontGlyphFind(app, character);
        if (glyph == 0)
            continue;
        g.setByte(i + 0x83fc40, g.byte(glyph + 2));
        g.setByte(i + 0x83fe00, g.byte(glyph + 3));
        g.setByte(i + 0x83f8c0, g.byte(glyph + 4));
        g.setByte(i + 0x83f700, g.byte(glyph + 6));
        std::uint8_t advance = g.byte(glyph + 8);
        if (g.dword(kFontSmall) == 0)
            ++advance;
        else if (character == 0x50 || character == 0x4d || character == 0x20 || character == 0x2f)
            --advance;
        g.setByte(i + 0x83f4e0, advance);
        g.setByte(i + 0x83ffc0, g.byte(glyph + 9));
        g.setByte(i + 0x83fa80, g.byte(glyph + 0xa));
    }
    render::pictureTextured(app);
    u32 result = ea::purgeBlock(app, first);
    if (secondName[0] == 0)
        return result;

    g.setDword(kFontNumber, 1);
    const u32 second = ea::host::loadWhole(app, secondName.c_str(), 0x10u);
    ealibrary::fontUse(app, second);
    g.setDword(kFontShapes + 4, g.dword(kLoadedShapes));
    for (u32 i = 0; i < 0xe0; ++i)
    {
        const u32 glyph = ealibrary::fontGlyphFind(app, i + 0x20);
        if (glyph == 0)
            continue;
        g.setByte(i + 0x83fd20, g.byte(glyph + 2));
        g.setByte(i + 0x83fee0, g.byte(glyph + 3));
        g.setByte(i + 0x83f9a0, g.byte(glyph + 4));
        g.setByte(i + 0x83f7e0, g.byte(glyph + 6));
        g.setByte(i + 0x83f5c0, g.byte(glyph + 8));
        g.setByte(i + 0x8400a0, g.byte(glyph + 9));
        g.setByte(i + 0x83fb60, g.byte(glyph + 0xa));
    }
    render::pictureTextured(app);
    result = ea::purgeBlock(app, second);
    g.setDword(kFontNumber, 0);
    return result;
}

/* 0x4dc0e0: a udff opened on a file named in eax (a host string, null for none) or the memory at edx,
 * one and not both; ebx whether what goes wrong is an error: a record of 12 bytes, or none. */
nfs::u32 frontend::eadisplay::udffOpen(App* app, const char* name, u32 memory, u32 complain)
{
    Arena g(app);
    // By address: what it leaves in ebx and edx is what this function leaves there.
    const u32 record = ea::reserved(app, 0x549734u, 0xcu, 0x10u);
    if (record == 0)
    {
        if (complain != 0)
        {
            ea::error(app, 0x549738u, arena::Words({}));
        }
        return 0;
    }
    if ((name == nullptr) == (memory == 0))
    {
        ea::purgeBlock(app, record);
        if (complain != 0)
        {
            ea::error(app, 0x549758u, arena::Words({}));
        }
        return 0;
    }
    if (memory != 0)
    {
        g.setDword(record + 4, 0);
        g.setDword(record, 1);
        g.setDword(record + 8, memory);
        return record;
    }
    u32 start = 0, length = 0;  // where the file starts in its handle and how long it is: nothing reads them
    g.setDword(record, 0);
    g.setDword(record + 8, 0);
    ea::host::openedToRead(app, name, &app->getMemory<u32>(record + 4), &start, &length);
    if (g.dword(record + 4) != 0)
        return record;
    ea::purgeBlock(app, record);
    return 0;
}

/* 0x4dc1b0: a udff closed: its file, if it has one, and its record. */
nfs::u32 frontend::eadisplay::udffClose(App* app, u32 record)
{
    Arena g(app);
    if (record == 0)
        return 0;
    if (g.dword(record) == 0)
    {
        const u32 handle = g.dword(record + 4);
        if (handle != 0)
        {
            ea::closeChecked(app, handle);
        }
    }
    return ea::purgeBlock(app, record);
}

/* 0x4dc1e0: the next word of a udff. */
nfs::u32 frontend::eadisplay::udffReadWord(App* app, u32 record)
{
    Arena g(app);
    u32 word = 0;
    if (g.dword(record) == 0)
    {
        // The registers it leaves are what 0x4f2a7d hands on to exit.
        if (ea::host::readChecked(app, g.dword(record + 4), &word, 4) == 0)
            ealibrary::exitGameNow(app);
    }
    else
    {
        word = g.dword(g.dword(record + 8));
        g.setDword(record + 8, g.dword(record + 8) + 4);
    }
    return word;
}

/* 0x4e4360: a file's size, the way of opening it in edx. */
nfs::u32 frontend::eadisplay::fileSizeOpened(App* app, u32 name, u32 mode)
{
    return host::fileSizeOpened(app, arena::text(app, name), mode);
}

/* The same of a host string. */
nfs::u32 frontend::eadisplay::host::fileSizeOpened(App* app, const char* name, u32 mode)
{
    u32 handle = 0, start = 0, size = 0;
    ea::host::errorsAsOpened(app, name, &handle, &start, &size, mode);
    if (handle != 0)
    {
        ea::closeChecked(app, handle);
    }
    return size;
}

/* 0x4e43a0: a file's size. */
nfs::u32 frontend::eadisplay::fileSize(App* app, u32 name)
{
    return fileSizeOpened(app, name, 1u);
}

nfs::u32 frontend::eadisplay::host::fileSize(App* app, const char* name)
{
    return fileSizeOpened(app, name, 1u);
}

namespace
{

constexpr u32 kDisplay = 0x9f38d0;       // the display's record
constexpr u32 kDrawTarget = 0x564ff4;    // the bitmap being drawn into, 14 words
constexpr u32 kScreenBitmap = 0x565048;
constexpr u32 kStandInBitmap = 0x5643f0;
constexpr u32 kDrawLeft = 0x565000, kDrawTop = 0x565004, kDrawRight = 0x565008, kDrawBottom = 0x56500c;
constexpr u32 kDrawBits = 0x565010;
constexpr u32 kDrawHeight = 0x564ffc;
constexpr u32 kDrawCallback = 0x567dcc;  // not 0 once the driver's screen lock (appwindow::graphicsPalette) is in place

void copyWords(Arena& g, u32 to, u32 from, u32 words)
{
    for (u32 i = 0; i < words; ++i)
        g.setDword(to + i * 4, g.dword(from + i * 4));
}

/* What 0x4eada0 is: drawing goes into the bitmap in eax, or the screen for none. */
u32 drawInto(Arena& g, u32 bitmap)
{
    u32 result = 1;
    if (bitmap != 0)
        result = frontend::appfiles::windowCheck(g.app(), bitmap);
    if (result == 0)
        return 0;
    if (g.dword(kDrawCallback) != 0)
    {
        // The screen's functions (native_graphics.cpp, screenFunctionsSet) flag the driver's lock as in place.
        result = frontend::appwindow::graphicsPalette(g.app(), bitmap);
    }
    else if (bitmap == 0)
        frontend::ealibrary::ddrawUnlockBitmap(g.app(), kDisplay);
    else
        result = frontend::ealibrary::ddrawLockBitmap(g.app(), kDisplay, g.dword(bitmap + 0x34),
                                                                         bitmap);
    if (bitmap == 0)
    {
        ea::clearBytes(g.app(), kDrawTarget, 0x38);
        g.setByte(kDrawBits, g.byte(kScreenBitmap));
        g.setByte(kDrawBits + 1, g.byte(kScreenBitmap + 1));
        g.setByte(kDrawBits + 2, g.byte(kScreenBitmap + 2));
        g.setDword(0x565024, g.dword(0x56505c));
        return result;
    }
    if (result != 0)
    {
        copyWords(g, kDrawTarget, bitmap, 14);
        return result;
    }
    // The bitmap could not be had: a little one instead, made once.
    if (g.dword(kStandInBitmap) == 0)
        g.setDword(kStandInBitmap, frontend::ealibrary::windowBitmapCreateDefault(
                                       g.app(), 8u, 8u, g.dword(0x56438c), g.dword(0x5643f4)));
    copyWords(g, kDrawTarget, g.dword(kStandInBitmap), 14);
    return result;
}

}  // namespace

/* 0x4ead90: drawing goes to the screen. */
nfs::u32 frontend::eadisplay::bitmapDrawToScreen(App* app)
{
    Arena g(app);
    return drawInto(g, 0);
}

/* 0x4eada0: drawing goes into a bitmap. */
nfs::u32 frontend::eadisplay::bitmapDrawInto(App* app, u32 bitmap)
{
    Arena g(app);
    return drawInto(g, bitmap);
}

/* 0x4eaeb0: pixels read off what is drawn into, at their width: eax, edx the left and
 * top, ebx, ecx the size, the stack's where to. */
nfs::u32 frontend::eadisplay::bitmapReadPixels(App* app, u32 left, u32 y, u32 width, u32 rows, u32 out)
{
    Arena g(app);
    const u32 bits = (u32(g.byte(kDrawBits)) + 7) & ~u32(7);
    const u32 right = left + width;
    for (--rows; rows != u32(-1); --rows, ++y)
    {
        for (u32 x = left; std::int32_t(x) < std::int32_t(right); ++x)
        {
            const u32 pixel = eashapes::readPixel(app, x, y);
            if (bits == 8)
            {
                g.setByte(out, std::uint8_t(pixel));
                ++out;
            }
            else if (bits == 0x10)
            {
                g.setWord(out, std::uint16_t(pixel));
                out += 2;
            }
            else if (bits == 0x18)
            {
                g.setWord(out, std::uint16_t(pixel));
                g.setByte(out + 2, std::uint8_t(pixel >> 16));
                out += 3;
            }
            else if (bits == 0x20)
            {
                g.setDword(out, pixel);
                out += 4;
            }
        }
    }
    return right;
}

/* 0x4eaf60: the size of a TGA of what is drawn into. */
nfs::u32 frontend::eadisplay::bitmapTgaSize(App* app)
{
    Arena g(app);
    const u32 bits = (u32(g.byte(kDrawBits)) + 7) & ~u32(7);
    const u32 width = g.dword(kDrawRight) - g.dword(kDrawLeft);
    const u32 height = g.dword(kDrawBottom) - g.dword(kDrawTop);
    const u32 pixelBits = width * height * bits;
    // A signed division by 8, towards zero.
    const u32 rounded = pixelBits + (std::int32_t(pixelBits) < 0 ? 7 : 0);
    u32 size = u32(s32(rounded) >> 3) + 0x12;
    if (bits == 8)
        size += 0x300;
    return size;
}

/* 0x4eafc0: a TGA of what is drawn into, at eax: its header, its palette, its pixels. */
nfs::u32 frontend::eadisplay::bitmapWriteTga(App* app, u32 tga)
{
    Arena g(app);
    std::uint8_t palette[0x300] = {};
    const u32 width = g.dword(kDrawRight) - g.dword(kDrawLeft);
    const u32 height = g.dword(kDrawBottom) - g.dword(kDrawTop);
    const u32 bits = (u32(g.byte(kDrawBits)) + 7) & ~u32(7);
    const bool paletted = bits == 8;
    g.setByte(tga, 0);
    g.setByte(tga + 1, paletted ? 1 : 0);
    g.setWord(tga + 3, 0);
    g.setByte(tga + 2, paletted ? 1 : 2);
    g.setWord(tga + 5, paletted ? 0x100 : 0);
    g.setByte(tga + 0x11, 0x20);
    g.setByte(tga + 7, paletted ? 0x18 : 0);
    g.setWord(tga + 8, g.word(kDrawLeft));
    g.setByte(tga + 0x10, std::uint8_t(bits));
    g.setWord(tga + 0xa, std::uint16_t(g.word(kDrawHeight) - g.word(kDrawBottom)));
    g.setWord(tga + 0xc, std::uint16_t(width));
    g.setWord(tga + 0xe, std::uint16_t(height));
    u32 out = tga + 0x12;
    if (paletted)
    {
        appwindow::paletteGet(app, 0u, 0x100u, palette);
        for (u32 i = 0; i < 0x300; i += 3)
        {
            g.setByte(out, palette[i + 2]);
            g.setByte(out + 1, palette[i + 1]);
            g.setByte(out + 2, palette[i]);
            out += 3;
        }
    }
    const u32 top = g.dword(kDrawTop);
    u32 result = bitmapReadPixels(app, g.dword(kDrawLeft), top,
                                                             g.dword(kDrawRight) - g.dword(kDrawLeft),
                                                             g.dword(kDrawBottom) - top, out);
    if (g.byte(kDrawBits) == 0x10)
        result = renderformats::row565To1555(app, out, out, width * height);
    return result;
}

namespace
{

/* 0x4eb160's, the TGA saved by `save` (savefileadr) of its buffer and size. */
template <typename Save>
u32 tgaSaved(nfs::App* app, Save save)
{
    Arena g(app);
    // The window's two descriptions, in the arena: appfiles::windowRestore hands the first on to the game's bitmap lock.
    const arena::Locals savedRecord(app, 0x70);
    const u32 saved = savedRecord.address();
    const u32 size = frontend::eadisplay::bitmapTgaSize(app);
    const u32 buffer = ea::defaultReserved(app, size);
    if (buffer == 0)
        return 0;
    frontend::eadisplay::bitmapWriteTga(app, buffer);
    frontend::appfiles::windowSave(app, saved);
    frontend::eadisplay::bitmapDrawToScreen(app);
    const u32 result = save(buffer, size);
    frontend::appfiles::windowRestore(app, saved);
    ea::defaultPurged(app, buffer);
    return result;
}

}  // namespace

/* 0x4eb160: what is drawn into saved as a TGA to the file named in eax; the file's
 * save's answer, 0 without the memory for it (tgaSaved). */
nfs::u32 frontend::eadisplay::bitmapSaveTga(App* app, u32 name)
{
    return tgaSaved(app, [&](u32 buffer, u32 size) {
        return load::blockSaved(app, name, buffer, size);
    });
}

/* The same to the file named by a host string, savefileadr's host version called. */
nfs::u32 frontend::eadisplay::host::bitmapSaveTga(App* app, const char* name)
{
    return tgaSaved(app, [&](u32 buffer, u32 size) {
        return load::host::blockSaved(app, name, buffer, size);
    });
}

/* 0x4eb1c0: a key's state, by its number. */
nfs::u32 frontend::eadisplay::keyStateByte(App* app, u32 key)
{
    Arena g(app);
    return g.byte(key + 0x564818);
}

namespace
{

/* The library's log of DirectDraw. */
u32 report(Arena& g, u32 level, u32 text, std::initializer_list<u32> values = {})
{
    // eax: the report's answer.
    return ea::reportedAt(g.app(), 0x564ed4u, level, text, arena::Words(values));
}

/* The palette's colours at `address` in the game's memory, as the display takes them. */
const os::video::Colour* coloursAt(Arena& g, u32 address)
{
    return &g.app()->getMemory<const os::video::Colour>(address);
}

constexpr u32 kDisplayLock = 0x564480;
constexpr u32 kDisplayError = 0x56825c;
constexpr u32 kModeCount = 0x9f09a0, kModesDefault = 0x9f09a8;
constexpr u32 kCapabilities = 0x564ed8;

// Offsets in the display's record.
constexpr u32 kClipper = 0x4, kModesRoom = 0x8, kModeIndex = 0xc, kModes = 0x10, kWidth = 0x14, kHeight = 0x18;
constexpr u32 kBitsWanted = 0x1c, kPalette = 0x24, kPaletteEntries = 0x30;
constexpr u32 kPrimary = 0x444, kBack = 0x448, kPrimaryWindow = 0x44c, kBackWindow = 0x450, kWindow = 0x454;
constexpr u32 kBits = 0x45c, kFullscreen = 0x45d, kModeX = 0x45f, kPages = 0x463;

}  // namespace

/* 0x4eb430: DirectDrawCreate for the driver edx names; the object, and how many have
 * been tried, told to the log.  The port has one display, whatever the driver: it is always
 * made (no error, 0). */
nfs::u32 frontend::eadisplay::ddrawCreate(App* app, u32 driver)
{
    Arena g(app);
    const u32 object = os::video::openDisplay(app);
    const u32 tries = g.dword(0x9f3d3c) + 1;
    g.setDword(0x9f3d3c, tries);
    report(g, 0xd, 0x54b73c, { driver, object, tries, 0 });
    return object;
}

/* 0x4eb490: the primary surface of a display, as asked in edx, else whatever will do. */
nfs::u32 frontend::eadisplay::ddrawMakePrimary(App* app, u32 display, u32 wanted)
{
    Arena g(app);
    const auto make = [&](u32 backs, u32 flags) {
        return eamisc::ddrawMakeSurface(app, display, g.dword(display + kWidth),
                                                            g.dword(display + kHeight), g.dword(display + kBitsWanted),
                                                            backs, 0u, flags, g.dword(display + kPalette));
    };
    const auto backs = [&] { return u32(g.byte(display + kPages)) - 1; };
    report(g, 0xe, 0x54b77c);
    u32 surface = make(backs(), wanted);
    if (surface != 0)
        return surface;
    u32 flags = wanted & ~u32(0x4800);
    report(g, 0xe, 0x54b7a8);
    surface = make(backs(), flags);
    if (surface == 0)
    {
        flags |= (wanted & 0x4000) != 0 ? 0x800 : 0x4000;
        report(g, 0xe, 0x54b7cc);
        surface = make(backs(), flags);
    }
    if (surface != 0 || g.byte(display + kPages) <= 1)
        return surface;
    report(g, 0xe, 0x54b7fc);
    flags &= ~u32(0x4800);
    g.setByte(display + kPages, 1);
    return make(0, flags);
}

/* 0x4eb5e0: a surface locked: the display, the surface, and where its pixels are and their
 * layout in `locked`.  The error back: the port's surfaces are never lost, so a lock always
 * comes (0), and the library's way back from a lost one -- the surfaces restored, the display
 * made again, the palette given again -- is never taken.  A handle that is no surface does not
 * lock (1, as the port's DirectDraw answered a method it did not have).  It is called only as
 * C++: its description is the port's (os::video::Locked), which no caller by address could
 * hand. */
nfs::u32 frontend::eadisplay::ddrawLockSurface(App* app, u32 display, u32 surface,
                                           os::video::Locked* locked)
{
    NFS2_USE(display);
    const std::optional<os::video::Locked> had = os::video::lock(app, surface);
    if (!had)
        return 1;
    *locked = *had;
    return 0;
}

/* 0x4eb880: the bits set in eax. */
nfs::u32 frontend::eadisplay::countBits(App* app, u32 value)
{
    u32 count = 0;
    for (u32 bits = value; bits != 0; bits &= bits - 1)
        ++count;
    return count;
}

/* 0x4eb8a0: a mode (as a surface's description had it) into the display's list of modes at
 * the index edx, if there is one; with ecx it is the mode now, too.  A mode of the port's tells
 * its pixel format and its refresh, and neither back buffers nor any of the caps the list
 * marks. */
void frontend::eadisplay::ddrawNoteMode(App* app, u32 display, u32 index,
                                        const os::video::Format& mode, u32 current)
{
    Arena g(app);
    const auto popcount = [](u32 bits) {
        u32 count = 0;
        for (; bits != 0; bits &= bits - 1)
            ++count;
        return count;
    };
    u32 bits;
    const std::uint8_t bitCount = std::uint8_t(mode.bits);
    if (mode.bits == 0x10)
    {
        bits = popcount(mode.redMask);
        bits += popcount(mode.greenMask);
        bits += popcount(mode.blueMask);
    }
    else
        bits = bitCount;
    const std::uint8_t bitsByte = std::uint8_t(bits);
    if (std::int32_t(index) >= 0)
    {
        const u32 offset = index * 20;
        g.setDword(g.dword(display + kModes) + offset, mode.width);
        g.setDword(g.dword(display + kModes) + offset + 4, mode.height);
        g.setByte(g.dword(display + kModes) + offset + 0x12, bitCount);
        g.setByte(g.dword(display + kModes) + offset + 0x13, bitsByte);
        g.setWord(g.dword(display + kModes) + offset + 0x10, 1);
        g.setDword(g.dword(display + kModes) + offset + 0xc, g.dword(kCapabilities));
        // The refresh, which the port's modes always tell.
        g.setDword(g.dword(display + kModes) + offset + 8, mode.refresh);
    }
    if (current != 0)
    {
        if (std::int32_t(index) >= 0)
        {
            const std::uint8_t clip = g.byte(display + 0x460);
            const u32 modes = g.dword(display + kModes);
            const u32 at = modes + index * 20 + 0xc;
            g.setByte(at, clip != 0 ? g.byte(at) | 0x10 : g.byte(at) & 0xef);
        }
        if (g.byte(display + kFullscreen) != 0)
        {
            g.setDword(display + kWidth, mode.width);
            g.setDword(display + kHeight, mode.height);
        }
        g.setDword(display + kBitsWanted, mode.bits);
        g.setByte(display + kBits, bitsByte);
    }
}

/* 0x4ebaf0: DirectDraw, the driver chosen or the first or the emulation, its second
 * interface, and what its capabilities mean to the library.  The port's display is the
 * interface the library asks for, and it has none of the card's capabilities the library looks
 * for (overlays, blits, stretching, ...): their report says 0, and the library's are none. */
nfs::u32 frontend::eadisplay::ddrawInit(App* app, u32 given)
{
    Arena g(app);
    constexpr u32 kDriver = 0x9f0990, kNames = 0x564390;
    const u32 display = given != 0 ? given : kDisplay;
    if (g.dword(kDisplayLock) == 0)
        g.setDword(kDisplayLock, ea::newLock(app));
    const u32 specific = g.dword(kDriver) | g.dword(kDriver + 4) | g.dword(kDriver + 8) | g.dword(kDriver + 0xc);
    u32 first = 0;
    if ((g.byte(kNames) & 0x80) == 0)
    {
        if (specific != 0)
        {
            report(g, 1, 0x54b8f8);
            first = ddrawCreate(app, kDriver);
        }
        if (first == 0)
        {
            report(g, 1, 0x54b918);
            first = ddrawCreate(app, 0u);
        }
    }
    if (first == 0)
    {
        report(g, 1, 0x54b934);
        first = ddrawCreate(app, 2u);
        if (first == 0)
        {
            g.setDword(display, 0);
            g.setDword(kDisplayError, 0x54b948);
            return 0;
        }
    }
    // The display is its own second interface: no error.
    g.setDword(display, first);
    report(g, 0xd, 0x54b960, { 0 });
    report(g, 0xd, 0x54b98c, { 0, 0, 0 });
    g.setDword(kCapabilities, 0);
    g.setDword(kDisplayError, 0);
    return g.dword(display) != 0 ? 1 : 0;
}

/* 0x4ebe50: the display taken: its cooperative level, the list of its modes, a clipper
 * if it is in a window.  1 if all went well, else why at 0x56825c. */
nfs::u32 frontend::eadisplay::ddrawAccessDisplay(App* app, u32 given)
{
    Arena g(app);
    const u32 display = given != 0 ? given : kDisplay;
    const auto failed = [&](u32 why) {
        g.setDword(kDisplayError, why);
        return u32(0);
    };
    if (g.dword(display) == 0)
        return failed(0x54b9f8);
    if (g.dword(display + kWindow) == 0)
        return failed(0x54ba18);
    /* Fullscreen and exclusive, or in a window: the port's display is shown in the window either
     * way, and it is always had (no error). */
    report(g, 0xd, g.byte(display + kFullscreen) != 0 ? 0x54ba34 : 0x54ba68);
    os::video::showIn(app, g.dword(display), g.dword(display + kWindow));
    report(g, 2, 0x54ba9c, { 0 });

    /* The display's modes, each handed to the library's callback (0x4edbc0) with the display:
     * all of them, whatever the callback answers, as the port has always told them. */
    const auto tellModes = [&] {
        for (const os::video::Format& mode : os::video::modes())
            eamisc::ddrawEnumModeCallback(app, mode, display);
        return u32(0);
    };
    g.setDword(kModeCount, 0);
    report(g, 8, 0x54bacc);
    tellModes();
    report(g, 8, 0x54bb10, { g.dword(kModeCount) });
    if (const u32 old = g.dword(display + kModes))
    {
        ea::purgeBlock(app, old);
        g.setDword(display + kModes, 0);
    }
    const u32 counted = g.dword(kModeCount);
    g.setDword(display + kModesRoom, counted);
    if (std::int32_t(counted) < 0x10)
        g.setDword(display + kModesRoom, 0x10);
    g.setDword(0x552198, 0x1c5);
    g.setDword(0x552194, 0x54bb28);
    g.setDword(0x552190, 0x54bb1c);
    const u32 modes =
        ea::reserved(app, 0x54bb3cu, g.dword(display + kModesRoom) * 20, g.dword(0x5643f4));
    g.setDword(display + kModes, modes);
    if (modes == 0)
    {
        g.setDword(kDisplayError, 0x54bb48);
        return 0;
    }
    g.setDword(kModesDefault, 0);
    g.setDword(kModeCount, 0);
    const u32 enumerated = tellModes();
    report(g, 4, 0x54bb70, { g.dword(kModeCount), g.dword(kModesDefault), enumerated });
    g.setDword(display + 0x28, 0x300);
    g.setDword(display + 0x2c, 0x100);
    g.setDword(display + kModesRoom, g.dword(kModeCount));
    // A window's clipper, to keep its pictures inside it: the port's window is the screen, it has none.
    g.setDword(display + kClipper, 0);
    g.setDword(kDisplayError, 0);
    return 1;
}

/* 0x4ec0d0: a display's surfaces and their windows gone. */
nfs::u32 frontend::eadisplay::ddrawRemoveSurfaces(App* app, u32 display)
{
    Arena g(app);
    report(g, 1, 0x54bbcc);
    // The system's own picture flipped back to the front first: the port's display has no other.
    if (const u32 window = g.dword(display + kBackWindow))
    {
        eamisc::videoWindowFree(app, window);
    }
    if (const u32 window = g.dword(display + kPrimaryWindow))
    {
        eamisc::videoWindowFree(app, window);
    }
    g.setDword(display + kPrimaryWindow, 0);
    const u32 back = g.dword(display + kBack);
    g.setDword(display + kBackWindow, 0);
    if (back != 0)
    {
        eamisc::ddrawFreeSurface(app, display, back);
    }
    if (const u32 primary = g.dword(display + kPrimary))
    {
        eamisc::ddrawFreeSurface(app, display, primary);
    }
    g.setDword(display + kBack, 0);
    g.setDword(display + kPrimary, 0);
    report(g, 0xa, 0x54bbfc);
    return 1;
}

/* 0x4ec1a0: the display configured as its record says: what was made gone, the palette,
 * the primary surface, the back buffer and the windows on them. */
nfs::u32 frontend::eadisplay::ddrawConfigDisplay(App* app, u32 given)
{
    Arena g(app);
    constexpr u32 kLibraryMemory = 0x436, kVideoMemory = 0x435, kSystemMemory = 0x434, kPagesWanted = 0x437;
    constexpr u32 kForceDoubleBuffer = 0x45e;
    report(g, 1, 0x54bc20);
    const u32 display = given != 0 ? given : kDisplay;
    if (g.dword(display + 0x440) != 0)
    {
        g.setDword(0x552190, 0x54bb1c);
        g.setDword(0x552194, 0x54bc3c);
        g.setDword(0x552198, 0x201);
        ea::error(g.app(), 0x54bc50, arena::Words({}));
    }
    fe::enterLock(g, g.dword(kDisplayLock));
    ddrawRemoveSurfaces(app, display);

    const std::uint8_t pagesWanted = g.byte(display + kPagesWanted);
    if (pagesWanted < 1)
        g.setByte(display + kPagesWanted, 1);
    else if (pagesWanted > 2)
    {
        g.setDword(kDisplayError, 0x54bc94);
        fe::leaveLock(g, g.dword(kDisplayLock));
        return 0;
    }
    // Whether the display can clip and flip in hardware: the port's display has neither of those caps.
    g.setByte(display + 0x460, 0);
    g.setByte(display + 0x462, 0);

    u32 flags = 0;
    if (g.byte(display + kForceDoubleBuffer) != 0)
    {
        g.setByte(display + kLibraryMemory, 0);
        g.setByte(display + kVideoMemory, 1);
        g.setByte(display + kPagesWanted, 2);
        flags |= 0x2a00;
        g.setByte(display + kPages, 1);
    }
    else if (g.byte(display + kLibraryMemory) != 0)
    {
        g.setByte(display + kSystemMemory, 1);
        g.setByte(display + kVideoMemory, 1);
    }
    if (display == kDisplay)
        flags |= 0x200;
    if (g.byte(display + kPages) > 1)
    {
        const bool notVideo = g.byte(display + kVideoMemory) != 0 || g.byte(display + kSystemMemory) != 0;
        if (g.byte(display + 0x460) == 0 && g.byte(display + 0x462) != 0)
            flags |= 0x800;
        else if (g.byte(display + kForceDoubleBuffer) != 0 || !notVideo)
            flags |= 0x4000;
        else
            flags |= 0x800;
    }

    if (const u32 palette = g.dword(display + kPalette))
        os::video::setPalette(app, palette, 0, 0x100, coloursAt(g, display + kPaletteEntries));
    else
        g.setDword(display + kPalette,
                   os::video::makePalette(app, g.dword(display), coloursAt(g, display + kPaletteEntries)));
    g.setWord(display + 0x432, 0xff);
    g.setByte(display + kModeX, 0);
    const std::uint8_t library = g.byte(display + kLibraryMemory);
    g.setWord(display + 0x430, 0);

    const u32 memoryName = library != 0 ? 0x54bcb8 : (flags & 0x4000) != 0 ? 0x54bcc0 : 0x54bcc8;
    const u32 kindName = g.byte(display + kPages) > 1 && (flags & 0x800) == 0 ? 0x54bcd0 : 0x54bcdc;
    report(g, 8, 0x54bcec, { kindName, memoryName });

    u32 surface = ddrawMakePrimary(app, display, flags);
    bool modeX = true;
    if (surface != 0)
    {
        // A surface of the port's is never in Mode X.
        modeX = false;
        g.setByte(display + kModeX, 0);
    }
    else
        g.setByte(display + kModeX, 1);
    if (modeX)
    {
        report(g, 0xe, 0x54bd10);
        g.setByte(display + kPagesWanted, 2);
        g.setByte(display + kPages, g.byte(display + kPagesWanted));
        if (surface != 0)
        {
            eamisc::ddrawFreeSurface(app, display, surface);
        }
        surface = ddrawMakePrimary(app, display, flags);
    }
    if (surface == 0)
    {
        g.setDword(kDisplayError, 0x54bd38);
        fe::leaveLock(g, g.dword(kDisplayLock));
        return 0;
    }
    // The clipper set on it: the port has none (ddrawAccessDisplay).  The surface's mode noted as the mode now.
    ddrawNoteMode(app, display, g.dword(display + kModeIndex), os::video::mode(), 1u);

    const std::uint8_t pages = g.byte(display + kPages);
    g.setDword(display + kPrimary, surface);
    if (pages > 1)
        // The display in edx too, which it does not read.
        g.setDword(display + kBack, eamisc::ddrawBackSurface(app, surface));
    else if (g.byte(display + kLibraryMemory) == 0 && g.byte(display + kPagesWanted) > 1)
    {
        if (g.byte(display + kVideoMemory) == 0 && g.byte(display + kSystemMemory) == 0)
        {
            report(g, 0xe, 0x54bd5c);
            g.setDword(display + kBack, eamisc::ddrawMakeSurface(
                                            app, display, g.dword(display + kWidth), g.dword(display + kHeight),
                                            g.dword(display + kBitsWanted), 0u, 0u, 0x4040u, 0u));
        }
        if (g.dword(display + kBack) == 0)
        {
            report(g, 0xe, 0x54bd84);
            g.setDword(display + kBack, eamisc::ddrawMakeSurface(
                                            app, display, g.dword(display + kWidth), g.dword(display + kHeight),
                                            g.dword(display + kBitsWanted), 0u, 0u, 0x840u, 0u));
        }
    }

    /* A video window on a surface: its pitch the mode's, where its pixels are not known until it is
     * locked (0). */
    const auto windowOn = [&](u32 surfaceAt, u32 which) {
        return eamisc::videoWindowMake(app, g.dword(display + kWidth), g.dword(display + kHeight),
                                                           u32(os::video::mode().pitch), u32(g.byte(display + kBits)),
                                                           which, 0u, g.dword(surfaceAt));
    };
    if (g.dword(display + kPrimary) != 0)
        g.setDword(display + kPrimaryWindow, windowOn(display + kPrimary, u32(-1)));
    if (g.dword(display + kBack) != 0)
        g.setDword(display + kBackWindow, windowOn(display + kBack, u32(-2)));
    else if (g.byte(display + kPagesWanted) > 1)
    {
        report(g, 4, 0x54bdac);
        const u32 window = ealibrary::windowBitmapCreateDefault(
            app, g.dword(display + kWidth), g.dword(display + kHeight), u32(g.byte(display + kBits)),
            g.dword(display + 0x20));
        g.setDword(display + kBackWindow, window);
        copyWords(g, 0x565064, window, 14);
    }

    const u32 flipping = g.byte(display + kPages) > 1 ? 0x46 : 0x20;
    const u32 system = g.byte(display + kSystemMemory) != 0 ? 0x42 : 0x20;
    const u32 memory = g.byte(display + kLibraryMemory) != 0 ? 0x4c : g.byte(display + kVideoMemory) != 0 ? 0x44 : 0x56;
    const u32 modeXLetter = g.byte(display + kModeX) != 0 ? 0x58 : 0x20;
    report(g, 8, 0x54bdd8, { g.dword(display + kWidth), g.dword(display + kHeight), g.dword(display + kBitsWanted),
                             g.byte(display + kBits), g.dword(g.dword(display + kPrimaryWindow) + 0x28),
                             g.byte(display + kPagesWanted), modeXLetter, memory, system, flipping });
    fe::leaveLock(g, g.dword(kDisplayLock));
    // The display's change hook, which nfs3.exe's data has set and nothing clears: called as C++.
    eamisc::ddrawNoteChange(app);
    return 1;
}

}  // namespace nfs3hp
