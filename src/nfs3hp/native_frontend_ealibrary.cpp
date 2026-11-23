#include "native_frontend_ealibrary.h"
#include "native_ea_net.h"
#include "crt.h"
#include "native_game.h"
#include "native_ea_files.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_glue.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_netsession.h"
#include "native_frontend_netlibrary.h"
#include "native_frontend_netlinks.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_debugscreen.h"
#include "native_frontend_appwindow.h"
#include "native_load_saves.h"
#include "port_snd_stream_calls.h"
#include "native_frontend.h"
#include "os_time.h"
#include "os_video.h"
#include "os_window.h"
#include <SDL3/SDL.h>
#include <nfs3hp.h>
#include "os_files.h"
#include "os_system.h"
#include "os_net.h"
#include <array>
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
        return result;
}

}  // namespace
}  // namespace nfs3hp

/* EA's libraries from 0x4ec870 up, what was left of them:
 *
 *   DirectDraw        a display's mode, palette and the surface locked into a bitmap
 *                     (0x4ec870 to 0x4ed2a0, win\ddraw.c);
 *   bitmaps, shapes   a bitmap in memory made and freed (cmn\createw.c), a shape found in
 *                     its file, a shape's records, the copies that skip what is clear;
 *   fonts             font\textset.c, textcol.c, textfor.c and textpix.c: the font chosen,
 *                     its colours, a glyph found, a text drawn and measured;
 *   the low timer     win\lowtimer.c: a thread that runs up to eight functions;
 *   memory moves      the library's own memcpy and memmove, by bytes and by pixels;
 *   TCP, the modem    win\tcp.c, TAPI's callback and its shutting down;
 *   file requests     win\nfile.c: the threads that serve a queue of requests;
 *   net games         what opens and closes a transport, the machine's own address;
 *   memory blocks     a pool's dump, the checksum at a block's end, a block resized.
 *
 * All their state stays in arena memory.  The window, the display and the network are the port's
 * own (os_window.h, os_video.h, os_net.h).  What each function leaves in eax is kept.
 *
 * Each function is a typed core in frontend::ealibrary (native_frontend_ealibrary.h), in a frame of its own
 * where the game's function hands a buffer of its frame to a function that takes it by address
 * (fe::Locals).  A core calls this file's and native_frontend_eadisplay.cpp's as C++,
 * and the typed cores of EA's libraries, the port's and of native_frontend_eamisc.cpp, _glue.cpp and
 * the other files with a header (_wata, _watb, _watc, _wina, _netb, _netc) as C++.
 * 0x4f97c0 keeps eax as each call leaves it up to lineShutdown (0x5324d2), as the game's code
 * hands it there. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;

constexpr u32 kDefaultDisplay = 0x9f38d0;
constexpr u32 kDisplayLock = 0x564480;       // its critical section, by value
constexpr u32 kEaLog = 0x564ed4, kLineLog = 0x564454;
constexpr u32 kShapeBits = 0x566d54;         // the bits a pixel of each shape type has

// The fields of a display's record.
constexpr u32 kModeCount = 0x08, kModeNow = 0x0c, kModeTable = 0x10, kWidth = 0x14, kHeight = 0x18, kBits = 0x1c;
constexpr u32 kPalette = 0x24, kPaletteEntries = 0x30, kFirstChanged = 0x430, kLastChanged = 0x432;
constexpr u32 kLockedSurface = 0x43c, kLockedBits = 0x440, kPrimary = 0x444, kWindow = 0x454;
constexpr u32 kFullscreen = 0x45d, kOffsetX = 0x464, kOffsetY = 0x468;

// The font in use (0x4ef520 fills it).
constexpr u32 kPenX = 0x5671f8, kPenY = 0x5671fc, kFontOriginX = 0x567200, kFontOriginY = 0x567204;
constexpr u32 kFontBits = 0x567208, kFontAscent = 0x567210, kFontDescent = 0x567214, kFontHeight = 0x567218;
constexpr u32 kFontColourA = 0x567220, kFontColourB = 0x567224, kFontRamp = 0x567228, kFontGlyphCount = 0x567268;
constexpr u32 kFontPitch = 0x56726c, kFontVersion = 0x567270, kFontGlyphs = 0x567278, kFontPixels = 0x56727c;
constexpr u32 kFontDraw = 0x567288, kFontReader = 0x567294;
constexpr u32 kKerningCount = 0x56729c, kKerningTable = 0x5672a0, kFontRampGood = 0x5672a8;
constexpr u32 kPalette32 = 0xa0a814;         // 256 ARGB entries

// Where the error report's stamp goes before a call of 0x401010.
void errorAt(Arena& g, u32 file, u32 function, u32 line)
{
    g.setDword(0x552190, file);
    g.setDword(0x552194, function);
    g.setDword(0x552198, line);
}

void error(Arena& g, u32 text, std::initializer_list<u32> values = {})
{
    ea::error(g.app(), text, arena::Words(values));
}

/* The same where what it leaves in eax is handed back, which ea::error does not give: errorLeaves, eax 0 at the
 * call as the call had it. */
u32 errorLeft(Arena& g, u32 text, std::initializer_list<u32> values = {})
{
    return ea::errorLeaves(g.app(), 0u, text, arena::Words(values));
}

// 0x501050 on DirectDraw's log.
u32 report(Arena& g, u32 level, u32 text, std::initializer_list<u32> values = {})
{
    return ea::reportedAt(g.app(), kEaLog, level, text, arena::Words(values));
}

/* The palette's colours at `address` in the game's memory, as the display takes them. */
const os::video::Colour* coloursAt(Arena& g, u32 address)
{
    return &g.app()->getMemory<const os::video::Colour>(address);
}

/* Message (0x4df6c0) on `text` and `values`: what it leaves in eax for a text alone (messageOf), 0 with values,
 * whose callers do not read it. */
u32 message(Arena& g, u32 text, std::initializer_list<u32> values = {})
{
    if (values.size() == 0)
        return ea::messageOf(g.app(), text);
    ea::message(g.app(), text, arena::Words(values));
    return 0;
}

// What a loop waiting for another thread does on each pass.
void safepoint(nfs::App* app)
{
    app->safepoint();
}

// x / 2 rounded towards zero, as Watcom writes it (the sign taken off, then sar 1).
u32 half(u32 value)
{
    return u32(s32(value) / 2);
}

// A signed byte at an address the original reads as `mov r, [a - 3]; sar r, 0x18`.
u32 signedByteAt(Arena& g, u32 address)
{
    return u32(s32(g.dword(address - 3)) >> 24);
}

// A word read as `mov r, [a - 2]; shr r, 0x10`.
u32 wordAt(Arena& g, u32 address)
{
    return g.dword(address - 2) >> 16;
}

}  // namespace

/* 0x4ec870: a display (eax, 0 the library's own) put in the mode edx of its table, a
 * negative one 640x480x16; a window's client area made that size instead.  1 when the
 * mode came, 0 when none is known (and -1 on DirectDraw's "not exclusive", which the port's display
 * never says). */
nfs::u32 frontend::ealibrary::ddrawSetDisplayMode(App* app, u32 given, u32 mode)
{
    Arena g(app);
    report(g, 1, 0x54be18, { mode });
    const u32 display = given != 0 ? given : kDefaultDisplay;
    const os::video::Format now = os::video::mode();
    report(g, 0xe, 0x54be38, { 0, now.width, now.height, now.bits });
    if (g.byte(display + kFullscreen) == 0)
    {
        /* In a window: the client area, which the library centres on the desktop and sizes to the
         * display -- the port's window is the screen, neither moved nor sized, so its client area
         * is what comes. */
        const os::window::Area client = os::window::clientArea(g.dword(display + kWindow));
        g.setDword(display + kWidth, u32(client.right - client.left));
        g.setDword(display + kHeight, u32(client.bottom - client.top));
        g.setDword(display + kOffsetX, u32(client.left));
        g.setDword(display + kOffsetY, u32(client.top));
        g.setDword(display + kBits, now.bits);
        g.setDword(display + kModeNow, mode);
        return 1;
    }
    if (g.dword(display + kModeTable) == 0)
    {
        report(g, 1, 0x54be70);
        return 0;
    }
    u32 wide, tall, bits, refresh;
    if (s32(mode) < 0)
    {
        report(g, 0xe, 0x54bec0);
        wide = 0x280;
        tall = 0x1e0;
        bits = 0x10;
        refresh = 0;
    }
    else
    {
        if (s32(mode) >= s32(g.dword(display + kModeCount)))
            mode = 0;
        const u32 entry = g.dword(display + kModeTable) + mode * 20;
        bits = g.byte(entry + 0x12);
        tall = g.dword(entry + 4);
        wide = g.dword(entry);
        refresh = g.dword(entry + 8);
        report(g, 0xe, 0x54be98, { wide, tall, bits });
    }
    if (g.dword(display + kPalette) != 0)
    {
        const os::video::Colour black[0x100] = {};
        os::video::setPalette(app, g.dword(display + kPalette), 0, 0x100, black);
        g.setWord(display + kFirstChanged, 0);
        g.setWord(display + kLastChanged, 0xff);
    }
    report(g, 0xf, 0x54beec);
    // The mode is always had (0), whatever its refresh: the port's display is never another's to keep.
    NFS2_USE(refresh);
    os::video::setMode(app, g.dword(display), wide, tall, bits);
    report(g, 0xc, 0x54bf1c, { 0 });
    const os::video::Format got = os::video::mode();
    // What the mode gives past what was asked for is a border round the picture.
    const u32 gotWide = got.width;
    if (wide < gotWide)
    {
        g.setDword(display + kWidth, wide);
        g.setDword(display + kOffsetX, (gotWide - wide) >> 1);
    }
    else
    {
        g.setDword(display + kWidth, gotWide);
    }
    const u32 gotTall = got.height;
    if (tall < gotTall)
    {
        g.setDword(display + kHeight, tall);
        g.setDword(display + kOffsetY, (gotTall - tall) >> 1);
    }
    else
    {
        g.setDword(display + kHeight, gotTall);
    }
    // 1 when the mode has the bits asked for; else it is marked in the table as one that does not work.
    u32 result = 0;
    if (bits == got.bits)
    {
        result = 1;
    }
    else
    {
        const u32 flags = g.dword(display + kModeTable) + mode * 20 + 0xf;
        g.setByte(flags, g.byte(flags) | 0x80);
    }
    g.setDword(display + kBits, got.bits);
    g.setDword(display + kModeNow, mode);
    // The code flushes the registry's classes here: the port's settings are in memory, nothing to flush.
    const u32 bitsGot = g.dword(display + kBits);
    report(g, 2, 0x54bf4c, { wide, tall, bits, g.dword(display + kWidth), g.dword(display + kHeight), bitsGot });
    return result;
}

/* 0x4ecd50: a display's surfaces, its DirectDraw object and its table of modes gone. */
nfs::u32 frontend::ealibrary::ddrawDisposeDisplay(App* app, u32 given)
{
    Arena g(app);
    const u32 display = given != 0 ? given : kDefaultDisplay;
    if (g.dword(display) == 0)
        return given;
    report(g, 1, 0x54bf8c);
    fe::enterLock(g, g.dword(kDisplayLock));
    eadisplay::ddrawRemoveSurfaces(app, display);
    report(g, 0xa, 0x54bfa8);
    os::video::closeDisplay(g.dword(display));
    report(g, 0xa, 0x54bfc8);
    const u32 modes = g.dword(display + kModeTable);
    if (modes != 0)
    {
        ea::purgeBlock(app, modes);
    }
    g.setDword(display + kModeTable, 0);
    g.setDword(display + 4, 0);
    g.setDword(display + kPalette, 0);
    g.setDword(display, 0);
    return fe::leaveLock(g, g.dword(kDisplayLock));
}

/* 0x4ecf60: the colours changed since the last time told to the display's palette,
 * unless a surface is locked (an error) or the display has no palette. */
void frontend::ealibrary::ddrawApplyPalette(App* app, u32 given)
{
    Arena g(app);
    const u32 display = given != 0 ? given : kDefaultDisplay;
    if (g.dword(display + kLockedSurface) != 0)
    {
        errorAt(g, 0x54bb1c, 0x54bfd4, 0x37e);
        errorLeft(g, 0x54bfe4);
    }
    if (g.dword(display + kPalette) == 0 || s32(g.dword(display + kBits)) > 8)
        return;
    report(g, 1, 0x54c024);
    const u32 first = u32(s32(g.dword(display + kFirstChanged - 2)) >> 16);
    const u32 span = u32(s32(g.dword(display + kLastChanged - 2)) >> 16) - first;
    const u32 count = span + 1;
    if (s32(first) < 0x100 && s32(count) > 0)
    {
        const u32 entries = display + kPaletteEntries + first * 4;
        const u32 palette = g.dword(display + kPalette);
        os::video::setPalette(app, palette, first, count, coloursAt(g, entries));
        report(g, 1, 0x54c03c, { first, count, 0 });
    }
    g.setWord(display + kLastChanged, 0xffff);
    g.setWord(display + kFirstChanged, 0x100);
}

/* 0x4ed0f0: the surface edx of a display locked, its bits named in a bitmap (ebx, 0 for
 * none); what was locked before unlocked first.  1, or 0 when it could not be had: a
 * full-screen game out of focus or minimised, or Lock's error. */
nfs::u32 frontend::ealibrary::ddrawLockBitmap(App* app, u32 given, u32 surface, u32 bitmap)
{
    constexpr u32 kLockedNow = 0x5643e8, kLockFailed = 0x564ee8, kLockTime = 0x564eec, kLockHeld = 0x564ee0;
    constexpr u32 kNotNow = 0xeacbad;
    Arena g(app);
    os::video::Locked locked{};
    const u32 display = given != 0 ? given : kDefaultDisplay;
    if (surface != 0 && surface == g.dword(display + kLockedSurface))
        return 1;
    if (g.dword(display + kLockedSurface) != 0)
        ddrawUnlockBitmap(app, display);
    if (surface == 0)
    {
        g.setDword(kLockedNow, 0);
        return 1;
    }
    const u32 lock = g.dword(kDisplayLock);
    fe::enterLock(g, lock);
    // In fullscreen, not while the game has not the focus; the port's window is never minimised.
    bool mayLock = true;
    if (g.byte(display + kFullscreen) != 0 && appwindow::hasFocus(app) == 0)
        mayLock = false;
    const u32 status =
        mayLock ? eadisplay::ddrawLockSurface(app, display, surface, &locked) : kNotNow;
    g.setDword(kLockTime, os::time::ticks(g.app()));
    if (status != 0)
    {
        const u32 failedBefore = g.dword(kLockFailed);
        g.setDword(kLockHeld, u32(-1));
        if (failedBefore != 0)
        {
            report(g, 4, 0x54c064, { status });
            g.setDword(kLockFailed, 0);
        }
        const u32 held = g.dword(kDisplayLock);
        g.setDword(display + kLockedBits, 0);
        g.setDword(display + kLockedSurface, 0);
        fe::leaveLock(g, held);
        g.setDword(kLockedNow, 1);
        return 0;
    }
    if (g.dword(kLockFailed) == 0)
    {
        report(g, 4, 0x54c09c);
        g.setDword(kLockFailed, 1);
    }
    const u32 bits = locked.pixels;
    g.setDword(display + kLockedSurface, surface);
    g.setDword(display + kLockedBits, bits);
    if (bitmap != 0)
    {
        const u32 pitch = u32(locked.format.pitch);
        u32 first = locked.pixels;
        // A window's picture starts where the window is on the primary surface.
        if (g.byte(display + kFullscreen) == 0 && surface == g.dword(display + kPrimary))
        {
            first = g.dword(display + kOffsetY) * pitch + (locked.format.bits >> 3) * g.dword(display + kOffsetX)
                + locked.pixels;
        }
        eamisc::videoWindowUpdate(app, bitmap, pitch, first);
    }
    g.setDword(kLockedNow, 0);
    return 1;
}

/* 0x4ed2a0: the surface locked unlocked, how long it was held noted. */
nfs::u32 frontend::ealibrary::ddrawUnlockBitmap(App* app, u32 given)
{
    constexpr u32 kLockedNow = 0x5643e8;
    Arena g(app);
    const u32 display = given != 0 ? given : kDefaultDisplay;
    const u32 surface = g.dword(display + kLockedSurface);
    if (surface == 0)
    {
        g.setDword(kLockedNow, 0);
        return given;
    }
    os::video::unlock(app, surface);
    g.setDword(display + kLockedSurface, 0);
    g.setDword(display + kLockedBits, 0);
    const u32 held = os::time::ticks(g.app()) - g.dword(0x564eec);
    g.setDword(0x564ee0, held);
    if (s32(held) > s32(g.dword(0x564ee4)))
        g.setDword(0x564ee4, held);
    fe::leaveLock(g, g.dword(kDisplayLock));
    g.setDword(kLockedNow, 0);
    return held;
}

/* 0x4eee30: a bitmap of eax by edx pixels of ebx bits (0 the screen's) in the memory
 * flags of ecx: its header, a shape header at 0x38 and its pixels below; made with the
 * rows when the library can draw.  The stack's argument says to complain on failure; 0
 * on failure. */
nfs::u32 frontend::ealibrary::windowBitmapCreate(App* app, u32 width, u32 height, u32 bits, u32 flags,
                                             u32 complain)
{
    constexpr u32 kFile = 0x54c2b4, kFunction = 0x54c2c4, kBitmapMagic = 0x57494e44;
    Arena g(app);
    u32 depth = bits != 0 ? bits : g.dword(0x56438c);
    u32 cellBits = depth == 0xf ? 0x10 : depth;
    if (depth == 0)
    {
        depth = 8;
        cellBits = 8;
    }
    if (s32(width) < 0 || s32(width) > 0x4000 || s32(height) < 0 || s32(height) > 0x2000)
    {
        if (complain != 0)
        {
            errorAt(g, kFile, kFunction, 0x54);
            error(g, 0x54c2d8, { width, height, depth, 0x4000, 0x2000 });
        }
        return 0;
    }
    if (eashapes::shapeTypeForDepth(app, depth) == 0)
    {
        if (complain != 0)
        {
            errorAt(g, kFile, kFunction, 0x5f);
            error(g, 0x54c328, { width, height, depth });
        }
        return 0;
    }
    const u32 roundedBits = (width * cellBits + 7) & ~u32(7);
    const u32 wholeBits = u32((s32(roundedBits) / s32(cellBits)) * s32(cellBits));
    const u32 rowBytes = u32(s32(wholeBits) >> 3);
    const u32 size = rowBytes * height + 0x48;
    // The block's name, "%dx%dx%d" of its sizes, a host string.
    const std::string name =
        crt::host::format(app, 0x54c37cu, arena::Words({ width, height, depth }));
    errorAt(g, kFile, kFunction, 0x6a);
    const u32 block = ea::host::reserved(app, name.c_str(), size, flags);
    if (block == 0)
    {
        if (complain != 0)
        {
            errorAt(g, kFile, kFunction, 0x70);
            g.setDword(0x564400, g.dword(0x564400) + 1);
            const u32 largest = ea::defaultLargest(app);
            error(g, 0x54c388, { width, height, depth, size, largest });
        }
        return 0;
    }
    ea::clearBytes(g.app(), block, 0x48);
    const u32 header = block + 0x38;
    const u32 type = eashapes::shapeTypeForDepth(app, depth);
    g.setByte(header, 0);
    const u32 headerWord = g.dword(header) | (type & 0xff);
    g.setWord(header + 4, width);
    g.setDword(header, headerWord);
    g.setWord(header + 6, height);
    g.setDword(block, kBitmapMagic);
    g.setDword(block + 4, width);
    g.setDword(block + 0x14, width);
    g.setDword(block + 8, height);
    g.setDword(block + 0x18, height);
    g.setByte(block + 0x1c, depth & 0xff);
    g.setDword(block + 0x20, header);
    g.setByte(block + 0x1d, g.dword(header) & 0xff);
    const u32 canDraw = g.dword(0x568380);
    if (canDraw == 0)
    {
        ea::purgeBlock(app, block);
        if (complain != 0)
        {
            errorAt(g, kFile, kFunction, 0x8b);
            error(g, 0x54c3d8, { width, height, depth });
        }
        return 0;
    }
    g.setDword(block + 0x28, rowBytes);
    const u32 scanRow = eashapes::makeRow(app, 0x10u, rowBytes, 0u, height);
    g.setDword(block + 0x2c, scanRow);
    const u32 pixelRow = eashapes::makeRow(app, 0u, cellBits, 3u, width);
    const u32 scanRowKept = g.dword(block + 0x2c);
    g.setDword(block + 0x30, pixelRow);
    if (scanRowKept != 0 && pixelRow != 0)
        return block;
    ea::purgeBlock(app, block);
    if (complain != 0)
    {
        errorAt(g, kFile, kFunction, 0x99);
        error(g, 0x54c444, { width, height });
    }
    return 0;
}

/* 0x4ef190: 0x4eee30, complaining as the library's flag at 0x56440c says. */
nfs::u32 frontend::ealibrary::windowBitmapCreateDefault(App* app, u32 width, u32 height, u32 bits,
                                                    u32 flags)
{
    Arena g(app);
    const u32 complain = g.dword(0x56440c);
    return windowBitmapCreate(app, width, height, bits, flags, complain);
}

/* 0x4ef1b0: the clip rectangle filled with the colour in eax. */
nfs::u32 frontend::ealibrary::drawClearClip(App* app, u32 colour)
{
    Arena g(app);
    const u32 left = g.dword(0x565000), top = g.dword(0x565004);
    const u32 wide = g.dword(0x565008) - left, tall = g.dword(0x56500c) - top;
    return eashapes::drawFilledRect(app, left, top, wide, tall, colour);
}

namespace
{

/* 0x4ef1e0's: the shape named by the four bytes of `name` -- held at `nameAt` in the game's
 * memory, or a host string (nameAt 0), which the error's words and edx where the code has it
 * there for 0x509c00, all that take it by address, then find, in the arena (LocalText). */
u32 shapeFound(nfs::App* app, u32 file, const char* name, u32 nameAt)
{
    Arena g(app);
    const auto byteOf = [&](int i) { return u32(std::uint8_t(name[i])); };
    const u32 wanted = byteOf(0) | byteOf(1) << 8 | byteOf(2) << 16 | byteOf(3) << 24;
    bool searched = false;
    u32 entryAt = 0;
    u32 index = g.dword(file + 8);
    if (index != 0)
    {
        do
        {
            --index;
        } while (index != 0 && wanted != g.dword(file + index * 8 + 0x10));
        entryAt = file + index * 8;
        searched = true;
        if (wanted == g.dword(file + index * 8 + 0x10))
            return g.dword(file + index * 8 + 0x14) + file;
    }
    if (g.dword(0x56440c) == 0)
        return 0;
    const arena::LocalText named(app, name, nameAt);
    const u32 found = frontend::eashapes::findBlockHeader(app, file, searched ? entryAt : named.address());
    const u32 blockName = directKept<ea::blockNameOf, 1>(g.app(), found);
    const u32 shown = blockName != 0 ? blockName : 0x54c47c;
    errorAt(g, 0x54c480, 0x54c490, 0x4f);
    error(g, 0x54c49c, { named.address(), shown });
    return 0;
}

}  // namespace

/* 0x4ef1e0: the shape named by the four bytes at edx in the shape file eax: last to
 * first, the first entry the fallback.  None: 0, and an error if the flag at 0x56440c
 * says to (shapeFound). */
nfs::u32 frontend::ealibrary::shapeFileFind(App* app, u32 file, u32 nameAt)
{
    return shapeFound(app, file, arena::text(app, nameAt), nameAt);
}

/* The same of a host string's four bytes. */
nfs::u32 frontend::ealibrary::host::shapeFileFind(App* app, u32 file, const char* name)
{
    return shapeFound(app, file, name, 0);
}

/* 0x4ef2b0: ebx 4-bit pixels from eax to edx, a zero one not copied. */
nfs::u32 frontend::ealibrary::copyNibblesKeyed(App* app, u32 from, u32 to, u32 pixels)
{
    Arena g(app);
    const s32 count = s32(pixels);
    s32 i = 0;
    while (i < count)
    {
        const u32 at = u32(i >> 1);
        const std::uint8_t source = g.byte(from + at);
        const u32 pixel = (i & 1) != 0 ? u32(source) >> 4 : u32(source & 0xf);
        if (pixel == 0)
        {
        }
        else
        {
            const std::uint8_t kept = g.byte(to + at);
            const u32 value = (i & 1) != 0 ? (pixel << 4) | (kept & 0xf) : pixel | (kept & 0xf0);
            g.setByte(to + at, std::uint8_t(value));
        }
        ++i;
    }
    return u32(i);
}

/* 0x4ef320: ebx bytes from eax to edx, a 0xff not copied. */
nfs::u32 frontend::ealibrary::copyBytesKeyed(App* app, u32 from, u32 to, u32 count)
{
    Arena g(app);
    do
    {
        const std::uint8_t pixel = g.byte(from++);
        if (pixel != 0xff)
            g.setByte(to, pixel);
        ++to;
    } while (--count != 0);
    return from;
}

/* 0x4ef340: ebx words from eax to edx, a zero one not copied. */
nfs::u32 frontend::ealibrary::copyWordsKeyed(App* app, u32 from, u32 to, u32 count)
{
    Arena g(app);
    do
    {
        const std::uint16_t pixel = g.word(from);
        if (pixel != 0)
            g.setWord(to, pixel);
        to += 2;
        from += 2;
    } while (--count != 0);
    return from;
}

/* 0x4ef370: ebx 3-byte pixels from eax to edx, an all-zero one not copied. */
void frontend::ealibrary::copyTriplesKeyed(App* app, u32 from, u32 to, u32 count)
{
    Arena g(app);
    do
    {
        if ((g.dword(from - 1) >> 8) != 0)
        {
            g.setByte(to, g.byte(from));
            g.setByte(to + 1, g.byte(from + 1));
            g.setByte(to + 2, g.byte(from + 2));
        }
        to += 3;
        from += 3;
    } while (--count != 0);
}

/* 0x4ef3c0: ebx ARGB pixels from eax to edx, one with no alpha not copied. */
nfs::u32 frontend::ealibrary::copyLongsKeyed(App* app, u32 from, u32 to, u32 count)
{
    Arena g(app);
    do
    {
        const u32 pixel = g.dword(from);
        if ((pixel >> 24) != 0)
            g.setDword(to, pixel);
        to += 4;
        from += 4;
    } while (--count != 0);
    return from;
}

/* 0x4ef3f0: a shape (eax) drawn at edx, ebx with its key colour clear: the palette's
 * entry 0 for 4 bits, 0xff else, emptied for the time; an 8-bit shape on a 16-bit screen
 * through a palette of its own, made in the frame. */
nfs::u32 frontend::ealibrary::shapeDrawKeyed(App* app, u32 shape, u32 x, u32 y)
{
    Arena g(app);
    // The shape's palette in 565, whose address goes into the game's data (0x9f09b0) for the blit.
    const arena::Locals palette(app, 0x400);
    const u32 bits = g.byte((g.dword(shape) & 0x7f) + kShapeBits);
    const u32 key = kPalette32 + (bits == 4 ? 0 : 0xff) * 4;
    const u32 keptColour = g.dword(key);
    eashapes::Span fixed = eashapes::Span::None;
    u32 type = 0;
    g.setDword(key, 0);
    if (bits == 8 && g.byte(0x565010) == 0x10)
    {
        // The game's code hands it y and 0x7b in ebx and ecx too, which it does not read.
        const u32 pointer = eashapes::clut16aPointer(app, shape, palette.address());
        g.setDword(0x9f09b0, pointer);
        type = 0x7b;
        fixed = eashapes::Span::SpanTo16Keyed;
    }
    eashapes::moveShape(app, shape, x, y, eashapes::Blitters::EabKeyed, fixed, type);
    g.setDword(key, keptColour);
    return keptColour;
}

/* 0x4ef4c0: 0x4ef3f0 with the shape's own offset taken off the position. */
nfs::u32 frontend::ealibrary::shapeDrawKeyedAtHotspot(App* app, u32 shape, u32 x, u32 top)
{
    Arena g(app);
    const u32 y = top - u32(s32(g.dword(shape + 8)) >> 16);
    const u32 offsetX = u32(s32(g.dword(shape + 6)) >> 16);
    // The game's code hands it offsetX in ecx too, which it does not read.
    return shapeDrawKeyed(app, shape, x - offsetX, y);
}

/* 0x4ef520: the font at eax taken into use. */
nfs::u32 frontend::ealibrary::fontUse(App* app, u32 font)
{
    constexpr u32 kFontMagic = 0x464e5400;  // "FNT" in the file's first three bytes
    Arena g(app);
    const u32 first = g.dword(font);
    const u32 tag = ((first >> 24) | ((first >> 8) & 0xff00) | ((first << 8) & 0xff0000) | (first << 24)) & 0xffffff00;
    if (tag != kFontMagic)
    {
        errorAt(g, 0x54c4cc, 0x54c4dc, 0x54);
        error(g, 0x54c4e4, { font });
    }
    g.setDword(kFontOriginX, signedByteAt(g, font + 0x10));
    g.setDword(kFontOriginY, signedByteAt(g, font + 0x11));
    g.setDword(kFontAscent, signedByteAt(g, font + 0x12));
    const u32 descent = signedByteAt(g, font + 0x13);
    g.setDword(0x567274, font);
    g.setDword(kFontDescent, descent);
    const u32 height = descent + g.dword(kFontAscent);
    const u32 pixels = g.dword(font + 0x1c) + font;
    g.setDword(kFontVersion, 0x64);
    g.setDword(0x56720c, 1);
    g.setDword(kFontPixels, pixels);
    g.setDword(kFontGlyphCount, g.word(font + 0xa));
    g.setDword(kFontHeight, height);
    g.setDword(0x5672a4, 0);
    g.setDword(kKerningTable, 0);
    g.setDword(0x56721c, height);
    g.setDword(kFontGlyphs, font + g.dword(font + 0x14));
    const u32 pixelBits = g.byte((g.dword(pixels) & 0x7f) + kShapeBits);
    g.setDword(kFontBits, pixelBits);
    const u32 wide = u32(s32(g.dword(pixels + 2)) >> 16);
    const u32 rowBits = (pixelBits * wide + 7) & ~u32(7);
    g.setDword(kFontPitch, u32(s32(rowBits) >> 3));
    // Wide characters when the file says so, or when it has more glyphs than a byte counts.
    const bool wideText = (u32(s32(g.dword(font + 0xc)) >> 16) & 3) == 2
        || s32(g.dword(kFontGlyphCount)) > 0xff || wordAt(g, font + 0x20) > 0xff;
    g.setDword(kFontReader, u32(wideText ? FontReader::Words : FontReader::Bytes));
    g.setDword(kFontColourA, 0);
    g.setDword(kFontColourB, 0);
    g.setDword(kFontRampGood, 0);
    ea::clearBytes(g.app(), kFontRamp, 0x40);
    return eashapes::initTextDraw(app);
}

/* 0x4ef6c0: the palette's entry nearest to the colour in edx, of those in use at
 * 0x5650c4. */
nfs::u32 frontend::ealibrary::paletteNearest(App* app, u32 colour)
{
    Arena g(app);
    const s32 red = s32((colour >> 16) & 0xff), green = s32((colour >> 8) & 0xff), blue = s32(colour & 0xff);
    s32 nearest = 0x1869f;
    u32 best = 0;
    for (u32 i = 0; i < 0x100; ++i)
    {
        const u32 entry = kPalette32 + i * 4;
        if (g.byte(0x5650c4 + i) == 0)
            continue;
        const s32 dg = green - s32(g.byte(entry + 1));
        const s32 dr = red - s32(g.byte(entry + 2));
        const s32 db = blue - s32(g.byte(entry));
        const s32 distance = db * db + dg * dg + dr * dr;
        if (distance < nearest)
        {
            best = i;
            nearest = distance;
        }
    }
    return best;
}

/* 0x4ef760: the ARGB colour in eax as the screen's depth (0x565010) stores it. */
nfs::u32 frontend::ealibrary::colourPack(App* app, u32 colour)
{
    Arena g(app);
    const std::uint8_t depth = g.byte(0x565010);
    const u32 blue5 = (colour >> 3) & 0x1f;
    if (depth <= 8)
    {
        const u32 table = g.dword(0x5650c0);
        if (table != 0)
            return g.byte(table + (((colour & 0xf80000) >> 9) + blue5 + ((colour & 0xf800) >> 6)));
        return paletteNearest(app, colour);
    }
    if (depth == 0xf)
        return colour == 0 ? 0 : ((colour & 0xf80000) >> 9) + blue5 + ((colour & 0xf800) >> 6) + 0x8000;
    if (depth == 0x10)
        return ((colour & 0xf80000) >> 8) + blue5 + ((colour & 0xfc00) >> 5);
    return depth < 0x18 ? 0 : colour;
}

/* 0x4ef830: the font's two colours (eax, edx): sixteen steps from one to the other for
 * the shades of an anti-aliased glyph, packed for the screen. */
void frontend::ealibrary::fontSetColours(App* app, u32 ink, u32 back)
{
    Arena g(app);
    const u32 depth = g.byte(0x565010);
    g.setDword(0x5672a4, 0);
    if (depth == 8 && ink >= 0x100)
    {
        errorAt(g, 0x54c534, 0x54c544, 0x3c);
        errorLeft(g, 0x54c550, { depth, ink, back });
    }
    if (ink == g.dword(kFontColourA) && back == g.dword(kFontColourB) && g.dword(kFontRampGood) != 0)
        return;
    g.setDword(kFontColourA, ink);
    g.setDword(kFontColourB, back);
    g.setDword(kFontRampGood, 0);
    const u32 inkArgb = eashapes::colourToArgb(app, ink);
    const u32 backArgb = eashapes::colourToArgb(app, back);
    const u32 inkRed = (inkArgb >> 16) & 0xff, inkGreen = (inkArgb >> 8) & 0xff, inkBlue = inkArgb & 0xff;
    const u32 backRed = (backArgb >> 16) & 0xff, backGreen = (backArgb >> 8) & 0xff, backBlue = backArgb & 0xff;
    for (u32 step = 0; step < 16; ++step)
    {
        const u32 red = (backRed * (15 - step) + inkRed * step) >> 4;
        const u32 green = (backGreen * (15 - step) + inkGreen * step) >> 4;
        const u32 blue = (backBlue * (15 - step) + inkBlue * step) >> 4;
        const u32 packed =
            colourPack(app, (step << 28) | (red << 16) | (green << 8) | blue);
        g.setDword(kFontRamp + step * 4, packed);
    }
    eashapes::textPalette(app);
}

/* 0x4efa10: the record for the character eax among ebx records of ecx bytes at edx,
 * sorted by the word at each one's start; 0 if none. */
nfs::u32 frontend::ealibrary::fontGlyphSearch(App* app, u32 character, u32 table, u32 count, u32 stride)
{
    Arena g(app);
    u32 left = count;
    while (left != 0)
    {
        const u32 probe = table + u32(s32(left) >> 1) * stride;
        const u32 difference = character - wordAt(g, probe);
        if (difference == 0)
            return probe;
        if (s32(difference) > 0)
        {
            --left;
            table = probe + stride;
        }
        left = u32(s32(left) >> 1);
    }
    return 0;
}

/* 0x4efa70: the glyph of the character eax in the font in use: where a table of the
 * printable characters would have it, else searched for. */
nfs::u32 frontend::ealibrary::fontGlyphFind(App* app, u32 character)
{
    constexpr u32 kGlyphBytes = 0xb;
    Arena g(app);
    const u32 version = g.dword(kFontVersion);
    const u32 glyphs = g.dword(kFontGlyphs);
    if (s32(version) < 0x64)
    {
        errorAt(g, 0x54c5ac, 0x54c5bc, 0x64);
        error(g, 0x54c5cc);
    }
    const u32 guess = glyphs + (character - 0x20) * kGlyphBytes;
    if (wordAt(g, guess) == character)
        return guess;
    return fontGlyphSearch(app, character, glyphs, g.dword(kFontGlyphCount), kGlyphBytes);
}

/* 0x4efb10: the kerning of the pair eax, edx in the font's table. */
nfs::u32 frontend::ealibrary::fontKerning(App* app, u32 character, u32 previous)
{
    Arena g(app);
    const std::uint16_t second = std::uint16_t(character), first = std::uint16_t(previous);
    const u32 count = g.dword(kKerningCount);
    u32 pair = g.dword(kKerningTable);
    u32 i = 0;
    for (; s32(i) < s32(count); ++i, pair += 8)
    {
        if (second == g.word(pair + 2) && first == g.word(pair))
        {
            return signedByteAt(g, pair + 4);
        }
    }
    return 0;
}

namespace
{

/* The font's reader (kFontReader) on the text's pointer `cursor`: its next character.  fontUse puts
 * bytes or wide characters in it and nothing else writes it.  None: 0, the text's end. */
u32 readNext(Arena& g, u32 reader, const std::uint8_t*& cursor)
{
    switch (frontend::ealibrary::FontReader(reader))
    {
    case frontend::ealibrary::FontReader::Bytes: return frontend::eashapes::nextByte(cursor);
    case frontend::ealibrary::FontReader::Words: return frontend::eashapes::nextChar(g.app(), cursor);
    default: return 0;
    }
}

/* A glyph drawn by the font's blitter (kFontDraw): x, y, the font's pixels and the glyph's width, the
 * words `words`.  frontend::eashapes::initTextDraw puts one of its three in it, frontend::appfiles::textMeasureBox
 * its measure for the while.  None: nothing drawn. */
void drawGlyph(Arena& g, u32 draw, u32 x, u32 y, u32 pixels, u32 wide, const std::array<u32, 4>& words)
{
    nfs::App* const app = g.app();
    switch (frontend::ealibrary::GlyphDraw(draw))
    {
    case frontend::ealibrary::GlyphDraw::Alpha:
        frontend::eashapes::textAlpha(app, x, y, pixels, wide, words[0], words[1], words[2], words[3]);
        return;
    case frontend::ealibrary::GlyphDraw::Mono:
        frontend::eashapes::textMono(app, x, y, pixels, wide, words[0], words[1], words[2], words[3]);
        return;
    case frontend::ealibrary::GlyphDraw::Plotted:
        frontend::eashapes::textPlotted(app, x, y, pixels, wide, words[0], words[1], words[2], words[3]);
        return;
    case frontend::ealibrary::GlyphDraw::Measure:
        frontend::appfiles::textMeasureGlyph(app, s32(x), s32(y), s32(words[1]), s32(words[2]));
        return;
    default:
        return;
    }
}

}  // namespace

/* 0x4efb50's body: the text at `cursor` (`missing`: the caller had none, an error) drawn at the pen, which ends
 * where it began: newlines, tabs on the stops at 0x5651c8, kerning, and a box for what has no glyph if asked. */
nfs::u32 frontend::ealibrary::textDrawn(App* app, const std::uint8_t* cursor, bool missing)
{
    Arena g(app);
    u32 x = g.dword(kPenX) + g.dword(kFontOriginX);
    u32 y = g.dword(kPenY) + g.dword(kFontOriginY);
    const u32 draw = g.dword(kFontDraw), reader = g.dword(kFontReader);
    const u32 kerning = g.dword(kKerningTable);
    const u32 lineStart = g.dword(kPenX);
    if (missing)
    {
        errorAt(g, 0x54c5ac, 0x54c600, 0x9e);
        error(g, 0x54c608);
    }
    u32 spaceAdvance = 0;
    const u32 space = fontGlyphFind(app, 0x20u);
    if (space != 0)
        spaceAdvance = signedByteAt(g, space + 8);
    u32 character = 0;
    for (;;)
    {
        const u32 previous = character;
        character = readNext(g, reader, cursor);
        if (s32(character) <= 0x20)
        {
            if (character == 0)
                break;
            if (character == 10)
            {
                const u32 line = g.dword(kFontAscent) + g.dword(kFontDescent);
                x = lineStart;
                y += line;
                continue;
            }
            if (g.dword(0x5651c8) == 0 || character != 9)
            {
                x += spaceAdvance;
                continue;
            }
            const s32 stops = s32(g.dword(0x5651c4));
            for (s32 i = 0; i < stops; ++i)
            {
                const u32 stop = g.dword(g.dword(0x5651c8) + u32(i) * 4);
                if (s32(x) < s32(stop))
                {
                    x = stop;
                    break;
                }
            }
            continue;
        }
        const u32 glyph = fontGlyphFind(app, character);
        if (glyph == 0)
        {
            if (g.dword(0x5651cc) != 0)
            {
                const u32 tall = half(g.dword(kFontHeight));
                const u32 wide = half(tall);
                // The game's code hands it y in edx too, which it keeps: the box's top, its height tall.
                const u32 colour = colourPack(app, 0xffaa0000u);
                eashapes::drawFilledRect(app, x, y, wide - 2, tall, colour);
                x += wide;
            }
            continue;
        }
        const u32 glyphWide = wordAt(g, glyph + 4), glyphTall = wordAt(g, glyph + 6);
        if (kerning != 0)
            x += fontKerning(app, character, previous);
        const u32 penX = x + signedByteAt(g, glyph + 9);
        const u32 penY = y + signedByteAt(g, glyph + 0xa);
        drawGlyph(g, draw, penX, penY, g.dword(kFontPixels), glyphWide,
                  { glyphTall, g.byte(glyph + 2), g.byte(glyph + 3), g.dword(kFontPitch) });
        x += signedByteAt(g, glyph + 8);
    }
    const u32 originX = g.dword(kFontOriginX);
    const u32 originY = g.dword(kFontOriginY);
    g.setDword(kPenX, x - originX);
    g.setDword(kPenY, y - originY);
    return originY;
}

/* 0x4efb50: the text at eax drawn at the pen. */
nfs::u32 frontend::ealibrary::textDrawAtPen(App* app, u32 text)
{
    return frontend::ealibrary::textDrawn(app, reinterpret_cast<const std::uint8_t*>(arena::memory(app, text)), text == 0);
}

/* The same of a host string. */
nfs::u32 frontend::ealibrary::host::textDrawAtPen(App* app, const char* text)
{
    return textDrawn(app, reinterpret_cast<const std::uint8_t*>(text), false);
}

/* 0x4efe30: the pen moved to edx, ebx and the text at eax drawn. */
nfs::u32 frontend::ealibrary::textDrawAt(App* app, u32 text, u32 x, u32 y)
{
    appfiles::textSetPen(app, x, y);
    return textDrawAtPen(app, text);
}

/* 0x4efe50: how wide the first edx characters of the text at eax are. */
nfs::u32 frontend::ealibrary::textMeasureUpTo(App* app, u32 text, u32 limit)
{
    Arena g(app);
    const std::uint8_t* cursor = reinterpret_cast<const std::uint8_t*>(arena::memory(app, text));
    const u32 kerning = g.dword(kKerningTable);
    u32 width = 0, previous = 0;
    s32 count = 0;
    if (text == 0)
    {
        errorAt(g, 0x54c624, 0x54c634, 0x47);
        error(g, 0x54c640);
    }
    while (count < s32(limit))
    {
        // The kerning reads the character before.
        const u32 before = previous;
        const u32 character = readNext(g, g.dword(kFontReader), cursor);
        previous = character;
        if (character == 0)
            break;
        const u32 glyph = fontGlyphFind(app, character);
        ++count;
        if (glyph == 0)
            continue;
        width += signedByteAt(g, glyph + 8);
        if (kerning != 0)
            width += fontKerning(app, character, before);
    }
    return width;
}

/* 0x4efef0: how wide a text is, up to 256 characters. */
nfs::u32 frontend::ealibrary::textMeasureAll(App* app, u32 text)
{
    return textMeasureUpTo(app, text, 0x100u);
}

/* 0x4eff00: a bitmap freed: its surface if it was the screen's, its rows, its memory. */
nfs::u32 frontend::ealibrary::windowBitmapFree(App* app, u32 bitmap)
{
    Arena g(app);
    const u32 surface = g.dword(bitmap + 0x34);
    if (surface != 0)
    {
        eamisc::ddrawFreeSurface(app, kDefaultDisplay, surface);
    }
    const u32 scanRow = g.dword(bitmap + 0x2c);
    if (scanRow != 0)
    {
        eashapes::removeRow(app, scanRow);
    }
    const u32 pixelRow = g.dword(bitmap + 0x30);
    if (pixelRow != 0)
    {
        eashapes::removeRow(app, pixelRow);
    }
    g.setByte(bitmap + 0x1d, 0);
    g.setByte(bitmap + 0x1c, 0);
    g.setDword(bitmap, 0x57494e6b);
    return ea::purgeBlock(app, bitmap);
}

/* 0x4f00d0: the next key (0x4cc970), its low word. */
nfs::u32 frontend::ealibrary::keyNextLow16(App* app)
{
    Arena g(app);
    return glue::nextKey(app) & 0xffff;
}

/* 0x4f00e0: the next key handed on to 0x50c584. */
nfs::u32 frontend::ealibrary::keyNextDispatch(App* app)
{
    Arena g(app);
    return eashapes::dispatchKey(app, glue::nextKey(app) & 0xffff);
}

/* 0x4f00f0: the key hook's flag at 0x5651d0 set from eax (not 0 = on). */
nfs::u32 frontend::ealibrary::keySetHookFlag(App* app, u32 flag)
{
    Arena g(app);
    g.setDword(0x5651d0, flag);
    return flag;
}

/* 0x4f01f0: the keys' table at 0x564818 cleared and the state marked open, with its
 * lock made the first time. */
void frontend::ealibrary::inputStateOpen(App* app)
{
    Arena g(app);
    if (g.dword(0x561290) == 0)
        g.setDword(0x561290, ea::newLock(app));
    g.setDword(0x7f7488, 1);
    ea::clearBytes(app, 0x564818u, 0x80u);
}

/* 0x4f0230: the state marked closed. */
void frontend::ealibrary::inputStateClose(App* app)
{
    Arena g(app);
    g.setDword(0x7f7488, 0);
}

/* 0x4f22e0: the file named at eax read into edx, its size kept at 0x5643f8.  edx, or 0 if
 * empty.  Port: the music stream is no longer topped up before the read (0x4ff7c0). */
nfs::u32 frontend::ealibrary::fileLoadInto(App* app, u32 name, u32 into)
{
    return host::fileLoadInto(app, arena::text(app, name), into);
}

/* The same of a host string. */
nfs::u32 frontend::ealibrary::host::fileLoadInto(App* app, const char* name, u32 into)
{
    Arena g(app);
    u32 size = 0, start = 0, handle = 0;
    ea::host::openedToRead(app, name, &handle, &start, &size);
    if (size == 0)
        return 0;
    ea::readChecked(app, handle, into, size);
    g.setDword(0x5643f8, size);
    ea::closeChecked(app, handle);
    return into;
}

/* 0x4f24e0: a shape's record of type 0x6f (its hot spot), past the record's head; 0 if
 * none.  A shape of a type with no pixels is an error. */
nfs::u32 frontend::ealibrary::shapeFindHotspot(App* app, u32 shape)
{
    constexpr u32 kHotspotRecord = 0x6f;
    Arena g(app);
    if (shape == 0)
        return 0;
    if (g.byte((g.dword(shape) & 0x7f) + kShapeBits) == 0)
    {
        errorAt(g, 0x54cad4, 0x54cb28, 0x69);
        error(g, 0x54cb38, { g.dword(shape) & 0xff });
    }
    u32 record = shape;
    while (record != 0)
    {
        if ((g.dword(record) & 0xff) == kHotspotRecord)
            return record + 8;
        const u32 next = u32(s32(g.dword(record)) >> 8);
        record = next == 0 ? 0 : record + next;
    }
    return 0;
}

/* 0x4f2790: GetTickCount. */
nfs::u32 frontend::ealibrary::lowTimerTicks(App* app)
{
    Arena g(app);
    return os::time::ticks(g.app());
}

namespace
{
constexpr u32 kLowTimerLock = 0x9f0c34, kLowTimerTable = 0x9f0c00, kLowTimerEvent = 0x5652ac;
}

/* 0x4f27a0: the low timer's thread: at each signal of its event, the functions of the
 * table run in turn, until its lock is gone. */
nfs::u32 frontend::ealibrary::lowTimerThread(App* app)
{
    Arena g(app);
    g.setDword(kLowTimerEvent, ea::newAutoEvent(app));
    if (g.dword(kLowTimerLock) != 0)
    {
        do
        {
            safepoint(app);
            ea::eventWaited(app, g.dword(kLowTimerEvent));
            const u32 lock = g.dword(kLowTimerLock);
            if (lock != 0)
            {
                fe::enterLock(g, lock);
                if (g.dword(kLowTimerTable) != 0)
                {
                    u32 slot = 0;
                    do
                    {
                        const u32 at = slot;
                        slot += 4;
                        // What lowTimerAdd was given: the gatherings' pulse and the services' poll, each
                        // called as C++.
                        switch (netid::LowTimer(g.dword(at + kLowTimerTable)))
                        {
                        case netid::LowTimer::GatherPulse: netlinks::gatherPulseStart(app); break;
                        case netid::LowTimer::PollServices: netsession::pollServices(app); break;
                        case netid::LowTimer::None: break;
                        }
                    } while (slot < 0x20 && g.dword(slot + kLowTimerTable) != 0);
                }
                fe::leaveLock(g, g.dword(kLowTimerLock));
            }
        } while (g.dword(kLowTimerLock) != 0);
    }
    const u32 result = directKept<ea::eventClosed, 1>(g.app(), g.dword(kLowTimerEvent), 0);
    g.setDword(kLowTimerEvent, 0);
    return result;
}

/* 0x4f2890: the low timer started: its end at exit (0x4f2830), its lock, its thread. */
nfs::u32 frontend::ealibrary::lowTimerStart(App* app)
{
    Arena g(app);
    atexitJump(app, &ea::lowTimerStopped);
    const u32 lock = ea::newLock(app);
    g.setDword(kLowTimerLock, lock);
    fe::enterLock(g, lock);
    const u32 made = ea::threadStarted(app, [](App* app) { frontend::ealibrary::lowTimerThread(app); }, 0u, 2u,
                                         0x9f0c20u);
    if (made != 0)
    {
        fe::leaveLock(g, g.dword(kLowTimerLock));
        return made;
    }
    ea::lockFreed(app, g.dword(kLowTimerLock));
    g.setDword(kLowTimerLock, 0);
    errorAt(g, 0x54cbd8, 0x54cbe8, 0x4d);
    return errorLeft(g, 0x54cbf8);
}

/* 0x4f2930: the function eax added to the low timer's table unless it is there; the
 * timer started if it was not. */
nfs::u32 frontend::ealibrary::lowTimerAdd(App* app, netid::LowTimer timer)
{
    const u32 function = u32(timer);
    Arena g(app);
    if (g.dword(kLowTimerLock) == 0)
        lowTimerStart(app);
    fe::enterLock(g, g.dword(kLowTimerLock));
    s32 empty = -1;
    for (u32 i = 0; i < 8; ++i)
    {
        const u32 present = g.dword(kLowTimerTable + i * 4);
        if (present == 0 && empty < 0)
        {
            empty = s32(i);
            continue;
        }
        if (function == present)
        {
            return fe::leaveLock(g, g.dword(kLowTimerLock));
        }
    }
    if (empty != -1)
        g.setDword(kLowTimerTable + u32(empty) * 4, function);
    return fe::leaveLock(g, g.dword(kLowTimerLock));
}

/* 0x4f2a60: the low timer's event signalled, if it has one. */
void frontend::ealibrary::lowTimerSignal(App* app)
{
    Arena g(app);
    const u32 event = g.dword(kLowTimerEvent);
    if (event != 0)
    {
        ea::eventSet(app, event);
    }
}

/* 0x4f2a78: the runtime's atexit (a jmp). */
nfs::u32 frontend::ealibrary::atexitJump(App* app, void (*function)(App* app))
{
    return crt::atexit(app, function);
}

/* 0x4f2a7d: exit(0).  What follows it is the jump table of 0x4f2ad0: it does not
 * come back. */
nfs::u32 frontend::ealibrary::exitGameNow(App* app)
{
    Arena g(app);
    crt::exit(g.app(), 0);
}

/* 0x4f2ad0: memcpy of ebx bytes from eax to edx, ecx of them by bytes to align it, a
 * Duff's device on 16 words by its jump table at 0x4f2a90, the last bytes one at a time.
 * The address after the last byte written. */
nfs::u32 frontend::ealibrary::memCopyAligned(App* app, u32 from, u32 to, u32 size, u32 lead)
{
    Arena g(app);
    if (lead != 0)
    {
        size -= lead;
        for (u32 i = 0; i < lead; ++i)
            g.setByte(to++, g.byte(from++));
    }
    const u32 entry = u32(s32(size) >> 2) & 0xf;
    u32 blocks = u32(s32(size) >> 6);
    const auto move = [&]() {
        const u32 value = g.dword(from);
        from += 4;
        g.setDword(to, value);
        to += 4;
    };
    if (entry != 0)
        for (u32 slot = 16 - entry; slot < 16; ++slot)
            move();
    while (--blocks != u32(-1))
        for (u32 slot = 0; slot < 16; ++slot)
            move();
    const u32 tail = size & 3;
    for (u32 i = 0; i < tail; ++i)
    {
        g.setByte(to + i, g.byte(from + i));
    }
    return to;
}

/* 0x4f2bf0: memmove of ebx bytes from eax to edx: from the end when they overlap or are
 * few, by 0x4f2ad0 else. */
nfs::u32 frontend::ealibrary::memMoveLibrary(App* app, u32 from, u32 to, u32 size)
{
    Arena g(app);
    if (s32(size) >= 4 && (to <= from || to >= from + size))
        return memCopyAligned(app, from, to, size, (4 - (from & 3)) & 3);
    for (u32 left = size; left-- != 0;)
        g.setByte(to + left, g.byte(from + left));
    return from;
}

/* 0x4f2c40 and its like: 0x4f2bf0 from edx to eax (these take the destination
 * first), ebx counting half bytes, bytes, words, three bytes or longs. */
nfs::u32 frontend::ealibrary::memMoveHalfBytes(App* app, u32 to, u32 from, u32 count)
{
    return memMoveLibrary(app, from, to, u32(s32(count) >> 1));
}

nfs::u32 frontend::ealibrary::memMoveBytes(App* app, u32 to, u32 from, u32 count)
{
    return memMoveLibrary(app, from, to, count);
}

nfs::u32 frontend::ealibrary::memMoveWords(App* app, u32 to, u32 from, u32 count)
{
    return memMoveLibrary(app, from, to, count * 2);
}

nfs::u32 frontend::ealibrary::memMoveTriples(App* app, u32 to, u32 from, u32 count)
{
    return memMoveLibrary(app, from, to, count * 3);
}

nfs::u32 frontend::ealibrary::memMoveLongs(App* app, u32 to, u32 from, u32 count)
{
    return memMoveLibrary(app, from, to, count << 2);
}

/* 0x4f2cb0: a shape moved (eax) to a place in memory (edx, ebx), the place's low twelve
 * bits of each kept in its fields at 0xc and 0xe. */
nfs::u32 frontend::ealibrary::shapeMoveWithSpot(App* app, u32 shape, u32 x, u32 y)
{
    Arena g(app);
    const u32 result = eashapes::moveShape(app, shape, x, y, eashapes::Blitters::EabMemMove);
    g.setWord(shape + 0xc, g.word(shape + 0xc) & 0xf000);
    g.setDword(shape + 0xc, g.dword(shape + 0xc) | (x & 0xfff));
    // The code's ebx is stored by its low half alone: the word's high bits.
    const u32 kept = g.word(shape + 0xe) & 0xf000;
    g.setWord(shape + 0xe, std::uint16_t(kept));
    g.setDword(shape + 0xc, g.dword(shape + 0xc) | ((y & 0xfff) << 16));
    return result;
}

namespace
{
constexpr u32 kTcpLogLevel = 0x566de0;     // the transport's trace, from 4 on
constexpr u32 kSockPort = 0x00, kSockThread = 0x04, kSockHandle = 0x18, kSockCallback = 0x3c, kSockArgument = 0x40;
constexpr u32 kSockStop = 0x46, kSockRunning = 0x47;
}

/* 0x4f7450: a listening socket on the port eax: its record, its thread (0x4f68c0)
 * waited for till it runs or gives up.  The record, or 0. */
nfs::u32 frontend::ealibrary::tcpOpen(App* app, u32 port, u32 callback, u32 argument)
{
    Arena g(app);
    u32 portKept = port;
    errorAt(g, 0x54d2d0, 0x54d358, 0x31a);
    const u32 record = ea::reserved(app, 0x54d368u, 0x48u, g.dword(0x5643f4));
    ea::clearBytes(g.app(), record, 0x48);
    g.setDword(record + 0x1c, u32(-1));
    const u32 handle = netlibrary::tcpListenSocket(app, portKept);
    g.setDword(record + kSockHandle, handle);
    g.setDword(record + kSockCallback, callback);
    g.setDword(record + kSockArgument, argument);
    const u32 given = portKept;
    if (given != 0)
    {
        g.setDword(record + kSockPort, given);
    }
    else
    {
        // No port asked for: the one the system gave, kept as an address holds it, in network order.
        if (const auto own = os::net::localName(app, g.dword(record + kSockHandle)))
            g.setDword(record + kSockPort, os::net::networkOrder(own->port));
    }
    if (s32(g.dword(kTcpLogLevel)) >= 4)
    {
        netlibrary::host::commEvent(app, 0x54d370u, &portKept, &app->getMemory<u32>(record + kSockHandle), 4u, 1u, 0u);
    }
    u32 running = 0;
    const u32 socket = g.dword(record + kSockHandle);
    if (socket != os::net::kNoSocket && os::net::listen(app, socket, 5) == os::net::Error::none)
    {
        g.setDword(0x9f37f0, record);
        if (ea::threadStarted(app, &frontend::netlibrary::tcpServerThread, 0u, 2u, record + kSockThread) != 0)
        {
            running = 1;
            for (;;)
            {
                safepoint(app);
                const std::uint8_t state = g.byte(record + kSockRunning);
                if (state != 0 || state != g.byte(record + kSockStop))
                {
                    running = g.byte(record + kSockRunning);
                    break;
                }
                if (!ea::isThreadNow(app, 0u))
                {
                    ea::sleepFor(app, 0u);
                }
                else
                {
                    port::stream::runDueTasks(app, 0u);
                }
                ea::sleepFor(app, 1u);
            }
        }
    }
    if (running != 0)
        return record;
    if (s32(g.dword(kTcpLogLevel)) >= 4)
    {
        netlibrary::commEvent(app, 0x54d380u, 0u, 0u, 0u, 1u, 0u);
    }
    tcpClose(app, record);
    return 0;
}

/* 0x4f75d0: a socket's record closed: its thread told and waited for, the socket, the
 * memory. */
nfs::u32 frontend::ealibrary::tcpClose(App* app, u32 record)
{
    Arena g(app);
    if (s32(g.dword(kTcpLogLevel)) >= 4)
    {
        netlibrary::commEvent(app, 0x54d390u, 0u, 0u, 0u, 0u, 0u);
    }
    if (g.byte(record + kSockRunning) != 0)
    {
        g.setByte(record + kSockStop, 1);
        do
        {
            safepoint(app);
            if (!ea::isThreadNow(app, 0u))
            {
                ea::sleepFor(app, 0u);
            }
            else
            {
                port::stream::runDueTasks(app, 0u);
            }
            ea::sleepFor(app, 1u);
        } while (g.byte(record + kSockRunning) != 0);
    }
    const u32 socket = g.dword(record + kSockHandle);
    if (socket != os::net::kNoSocket)
        os::net::close(app, socket);
    ea::purgeBlock(app, record);
    return 1;
}

/* 0x4f7660: the first field of a record. */
nfs::u32 frontend::ealibrary::tcpFirstField(App* app, u32 record)
{
    Arena g(app);
    return g.dword(record);
}

/* 0x4f7670: a name (edx) made an address (ecx) on the port ebx, or on the word at eax if
 * that is 0: a dotted number or a host's.  1, or 0 for no name, an unfinished one (the
 * dot at its end) or no such host. */
nfs::u32 frontend::ealibrary::tcpResolve(App* app, u32 portAt, u32 name, u32 port, u32 address)
{
    Arena g(app);
    if (name == 0)
        return 0;
    const u32 length = g.length(name);
    if (length == 0 || g.byte(name + length - 1) == 0x2e)
        return 0;
    const std::optional<std::uint32_t> number = os::net::resolve(app, arena::text(app, name));
    // The address as the game keeps it (os_net.h), the internet's, in the 20 bytes it has room for.
    ea::clearBytes(g.app(), address, 0x14);
    g.setWord(address, 2);
    if (!number)
        return 0;
    g.setDword(address + 4, *number);
    std::uint16_t value = std::uint16_t(port);
    if (port == 0)
    {
        value = g.word(portAt);
    }
    g.setWord(address + 2, os::net::networkOrder(value));
    return 1;
}

/* 0x4f7750: an address (edx) as text at ebx, its port through ecx if asked for. */
nfs::u32 frontend::ealibrary::tcpAddressText(App* app, u32 address, u32 text, u32 portOut)
{
    Arena g(app);
    const u32 number = g.dword(address + 4);
    arena::putText(app, text, os::net::addressText(number).c_str());
    if (portOut != 0)
    {
        g.setDword(portOut, os::net::networkOrder(g.word(address + 2)));
    }
    return 1;
}

/* 0x4f77c0: whether the 16 bytes at edx and at ebx are the same. */
nfs::u32 frontend::ealibrary::tcpSameAddress(App* app, u32 a, u32 b)
{
    Arena g(app);
    for (u32 i = 0; i < 0x10; ++i)
        if (g.byte(a + i) != g.byte(b + i))
            return 0;
    return 1;
}

/* 0x4f77f0: a socket's own address (getsockname) into edx. */
nfs::u32 frontend::ealibrary::tcpLocalName(App* app, u32 record, u32 out)
{
    Arena g(app);
    const u32 socket = g.dword(record + kSockHandle);
    const std::optional<os::net::Endpoint> own = os::net::localName(app, socket);
    if (!own)
        return 0;
    os::net::putInet(app, out, *own);
    return 1;
}

/* 0x4f9088: the end of 0x4f9070, called on its own: 0. */
nfs::u32 frontend::ealibrary::lineNoFlag(App* app)
{
    return 0;
}

namespace
{
constexpr u32 kLineText = 0x9f4dac, kLineLast = 0x56abb4, kLineFormat = 0x5347b0;
constexpr u32 kLineDone = 0x9f4d98, kLineResult = 0x9f4d9c, kLineCall = 0x9f4da4, kLineHandle = 0x9f4da0;

// A line in the modem's log; the text kept as the last one.
u32 lineLog(Arena& g, u32 text)
{
    g.setDword(kLineLast, text);
    return ea::reportedAt(g.app(), kLineLog, 1u, text, arena::Words({}));
}

/* wsprintfA's formatting: the port formats nothing here (it says so in the log). */
void lineFormat(Arena& g, u32 buffer, u32 format, std::initializer_list<u32> words)
{
    static_cast<void>(g);
    static_cast<void>(buffer);
    static_cast<void>(format);
    static_cast<void>(words);
    os::debugBreak();
}

void lineFinish(Arena& g, u32 result)
{
    g.setDword(kLineResult, result);
    g.setDword(kLineDone, 1);
}
}

/* 0x4f9500: TAPI's callback (hDevice, message, instance, three parameters; stdcall): each
 * message told to the log; a call's state answered or dropped, its end the result the
 * connecting screen waits for at 0x9f4d9c, under 0x9f4d98. */
void frontend::ealibrary::lineCallback(App* app, u32 device, u32 what, u32 instance, u32 p1, u32 p2,
                                       u32 p3)
{
    constexpr u32 kReply = 12, kCallInfo = 8, kCallState = 2, kNewCall = 1;
    Arena g(app);
    static_cast<void>(instance);  // the callback's instance word: not read
    const auto format = [&](u32 text) { lineFormat(g, kLineText, text, { p1, p2, p3 }); };
    switch (what)
    {
    case kNewCall:
        format(0x54d998);
        lineLog(g, kLineText);
        return;
    case kCallInfo:
    {
        format(0x54d934);
        lineLog(g, kLineText);
        std::uint8_t status[0x58] = {};  // the line's device status, which TAPI would fill
        debugscreen::lineGetLineDevStatus(app, g.dword(kLineHandle), status);
        return;
    }
    case kReply:
        format(0x54d968);
        lineLog(g, kLineText);
        if (p2 != 0)
            lineFinish(g, 0xf);
        return;
    case kCallState:
        format(0x54d9cc);
        lineLog(g, kLineText);
        switch (p1)
        {
        case 1:
            debugscreen::lineDeallocateCall(app, g.dword(kLineCall));
            g.setDword(kLineDone, p1);
            return;
        case 2:
            debugscreen::lineAnswer(app, device, 0u, 0u);
            g.setDword(kLineCall, device);
            return;
        case 0x40:
            lineFinish(g, 0xc);
            return;
        case 0x100:
            netlibrary::tapiGetModemHandle(app);
            lineFinish(g, 9);
            return;
        case 0x4000:
            lineFinish(g, p2 == 8 ? 0xe : p2 == 0x20 ? 0xc : p2 == 0x40 ? 0xd : 0xb);
            return;
        default:
            return;
        }
    default:
        lineFormat(g, kLineText, 0x54da00, { what, p1, p2, p3 });
        lineLog(g, kLineText);
        return;
    }
}

/* 0x4f97c0: the modem shut: a second's wait, the call dropped, the line closed, the
 * reading thread or its handle gone, the buffers freed and TAPI told. */
nfs::u32 frontend::ealibrary::lineShutdown(App* app)
{
    Arena g(app);
    ea::sleepFor(app, 0x3e8u);
    const u32 call = g.dword(kLineCall);
    if (call != 0)
    {
        debugscreen::lineDeallocateCall(app, call);
    }
    const u32 line = g.dword(kLineHandle);
    if (line != 0)
    {
        if (debugscreen::lineClose(app, line) != 0)
            lineLog(g, 0x54da3c);
    }
    const u32 reader = g.dword(0x9f4d84);
    if (reader != 0 && g.dword(reader + 0x38) != u32(-1))
    {
        const u32 thread = g.dword(reader + 0x38);
        netlinks::serialClose(app, thread);
        g.setDword(0x9f4d84, 0);
    }
    else
    {
        const u32 handle = g.dword(0x9f4da8);
        if (handle != 0)
        {
            // Its handle let go; the code logs one that would not be, which the port's always are.
            os::files::close(handle);
        }
    }
    const u32 buffer = g.dword(0x9f4d88);
    if (buffer != 0)
    {
        ea::purgeBlock(app, buffer);
        g.setDword(0x9f4d88, 0);
    }
    if (g.dword(0x9f4d94) != 0)
    {
        for (s32 i = 0; i < s32(g.dword(0x9f4d80)); ++i)
        {
            const u32 entry = g.dword(g.dword(0x9f4d94) + u32(i) * 8 + 4);
            if (entry != 0)
            {
                ea::purgeBlock(app, entry);
            }
        }
        ea::purgeBlock(app, g.dword(0x9f4d94));
        g.setDword(0x9f4d94, 0);
    }
    const u32 result = debugscreen::lineShutdown(app, g.dword(0x9f4d74));
    return result != 0 ? lineLog(g, 0x54da70) : result;
}

namespace
{
constexpr u32 kFileThreads = 0x9f4f60, kFileThreadIndex = 0x9f4f64, kFileRecords = 0x9f4f68, kFileLock = 0x9f4f6c;
constexpr u32 kFileFree = 0x9f4f74, kFileHandles = 0x9f4f90, kFileStop = 0x5671f0;
constexpr u32 kThreadBytes = 0x68;
}

/* 0x4fbc30: a file opened (eax) as edx asks; a name with a '|' is a pack and a member,
 * and is looked for among the open packs, as is a name that did not open when ebx says.
 * The handle in the frame, or 0. */
nfs::u32 frontend::ealibrary::asyncOpenFile(App* app, u32 name, u32 mode, u32 search)
{
    constexpr u32 kSearch = 0x104, kMember = 0x108, kResult = 0x10c, kHandle = 0x110;
    Arena g(app);
    // In the arena: the search record whose address is stored in the record itself and passed to the file functions.
    const fe::Locals frame(g, 0x128);
    const u32 pack = g.locals();
    u32 bar = name;
    while (g.byte(bar) != '|' && g.byte(bar) != 0)
        ++bar;
    if (g.byte(bar) != '|')
        bar = 0;
    g.setDword(pack + kMember, name);
    g.setDword(pack + kSearch, pack);
    g.setDword(pack + kHandle, 0);
    g.setDword(pack + kResult, 0);
    if (bar == 0)
    {
        g.setDword(pack + kHandle, ea::fileHandleOpened(app, name, mode, 0u, pack + kResult));
        g.setByte(pack, 0);
    }
    else
    {
        const u32 length = bar - name;
        // By address: the ebx and edx it leaves are left at the end (edx read here).
        crt::strncpy(app, pack, name, length);
        g.setDword(pack + kMember, bar + 1);
        g.setByte(pack + length, 0);
    }
    if (search != 0 && g.dword(pack + kHandle) == 0)
    {
        netlibrary::qsafeiterate(app, kFileHandles, &frontend::appfiles::bigFileOpenEntry, pack + kSearch);
    }
    return g.dword(pack + kResult);
}

/* 0x4fbda0: a thread of the file requests: a request of the highest priority it may
 * take from its queue, served; put on the queue of what is done, its callback told. */
void frontend::ealibrary::asyncFileThread(App* app)
{
    enum { kOpen, kNothing, kRead, kWrite, kSize, kSeek, kExists, kDelete, kNoError, kMap, kRemove };
    constexpr std::uint8_t kFinished = 1, kFailed = 0xfe;
    Arena g(app);
    const u32 thread = g.dword(kFileThreads) + g.dword(kFileThreadIndex) * kThreadBytes;
    const u32 busyEvent = g.dword(thread + 0x5c);
    g.setDword(thread, 1);
    ea::eventPulse(app, busyEvent);
    if (g.dword(kFileStop) != 0)
    {
        g.setDword(thread, 0);
        return;
    }
    const u32 queue = thread + 0x1c, done = thread + 0x38;
    const auto failed = [&](u32 request) { return (s32(g.dword(request + 0xc) << 0x1e) >> 0x1f) != 0; };
    const auto noteError = [&](u32 request) { g.setDword(request + 0x14, directKept<ea::lastErrorOf, 0>(g.app())); };
    const auto serve = [&](u32 request) {
        const u32 operation = g.dword(request + 8);
        switch (operation)
        {
        case kOpen:
        {
            const u32 flags = g.byte(request + 0x24);
            u32 mode = 3, search = 0;
            if ((flags & 1) != 0)
            {
                search = 1;
                mode = 5;
            }
            else
            {
                if ((g.byte(request + 0x24) & 2) != 0)
                    mode = 0x13;
                if ((g.byte(request + 0x24) & 4) != 0)
                    mode |= 0x20;
            }
            if ((g.byte(request + 0x24) & 8) != 0)
                mode |= 0x800;
            if ((g.byte(request + 0x24) & 0x10) != 0)
                mode |= 0x100;
            if ((g.byte(request + 0x24) & 0x20) != 0)
                mode |= 0x200;
            const u32 handle = asyncOpenFile(app, g.dword(request + 0x2c), mode, search);
            g.setDword(request + 0x18, handle);
            if (handle != 0)
            {
                g.setByte(request + 0x10, kFinished);
            }
            else
            {
                const u32 code = directKept<ea::lastErrorOf, 0>(g.app());
                g.setByte(request + 0x10, kFailed);
                g.setDword(request + 0x14, code);
            }
            break;
        }
        case kNothing:
            g.setByte(request + 0x10, kFinished);
            break;
        case kRead:
        case kWrite:
        {
            if (ea::handleSought(app, g.dword(request + 0x18), g.dword(request + 0x24)) != 0)
            {
                const u32 moved = operation == kRead
                    ? ea::bytesRead(app, g.dword(request + 0x18), g.dword(request + 0x2c),
                                                          g.dword(request + 0x28))
                    : ea::bytesWritten(app, g.dword(request + 0x18), g.dword(request + 0x2c),
                                                             g.dword(request + 0x28));
                g.setByte(request + 0x10, kFinished);
                g.setDword(request + 0x28, moved);
            }
            const u32 code = directKept<ea::lastErrorOf, 0>(g.app());
            g.setDword(request + 0x14, code);
            if (code != 0)
                g.setByte(request + 0x10, kFailed);
            break;
        }
        case kExists:
        {
            const u32 handle = asyncOpenFile(app, g.dword(request + 0x2c), 5u, 1u);
            g.setDword(request + 0x18, handle);
            if (handle != 0)
            {
                ea::slotClosed(app, handle);
                g.setDword(request + 0x24, 1);
            }
            else
            {
                g.setDword(request + 0x24, 0);
            }
            g.setByte(request + 0x10, kFinished);
            break;
        }
        case kSize:
        {
            u32 size = 0;
            const u32 got = ea::host::handleInfo(app, g.dword(request + 0x18), nullptr, nullptr, &size, nullptr);
            if (got != 0)
            {
                g.setByte(request + 0x10, kFinished);
                g.setDword(request + 0x24, size);
            }
            else
            {
                g.setByte(request + 0x10, kFailed);
                g.setDword(request + 0x24, 0);
                noteError(request);
            }
            break;
        }
        case kSeek:
        {
            if (appwindow::fileSizeAndSeek(app, g.dword(request + 0x18), g.dword(request + 0x28)) != 0)
            {
                g.setByte(request + 0x10, kFinished);
            }
            else
            {
                g.setByte(request + 0x10, kFailed);
                noteError(request);
            }
            break;
        }
        case kNoError:
            g.setDword(request + 0x14, 0);
            g.setByte(request + 0x10, kFinished);
            break;
        case kMap:
        {
            const u32 record = g.dword(request + 0x2c);
            if (record == 0)
                break;
            const u32 handle = asyncOpenFile(app, record + 0x14, 0x805u, 1u);
            g.setDword(record + 0xc, handle);
            if (handle != 0)
            {
                g.setByte(request + 0x10, kFinished);
                g.setDword(record + 0x10, ea::handleMemoryOf(app, g.dword(record + 0xc)));
            }
            else
            {
                g.setByte(request + 0x10, kFailed);
                noteError(request);
            }
            break;
        }
        case kRemove:
            ea::queueRemoved(app, kFileHandles, g.dword(request + 0x2c), 0u);
             // the answer is not read
            g.setByte(request + 0x10, kFinished);
            break;
        case kDelete:
            if (ea::fileRemoved(app, g.dword(request + 0x2c)) != 0)
            {
                g.setByte(request + 0x10, kFinished);
            }
            else
            {
                g.setByte(request + 0x10, kFailed);
                noteError(request);
            }
            break;
        default:
        {
            g.setDword(0x552198, 0x1f7);
            const u32 unknown = g.dword(g.dword(thread + 0x18) + 8);
            g.setDword(0x552190, 0x54dcac);
            g.setDword(0x552194, 0x54de64);
            error(g, 0x54de78, { unknown });
            break;
        }
        }
    };
    do
    {
        safepoint(app);
        const u32 token = g.dword(thread) != 0 ? eamisc::fileLockEnter(app, queue) : 0;
        const u32 next = netlibrary::qpop(app, queue);
        u32 request = next;
        g.setDword(thread + 0x18, next);
        if (next != 0 && s32(g.byte(next + 0x11)) > s32(g.dword(thread + 0x64)))
        {
            netlibrary::qinsert(app, queue, next);
             // put back
            g.setDword(thread + 0x18, 0);
            request = 0;
        }
        if (g.dword(thread) != 0)
        {
            eamisc::fileLockLeave(app, queue, token);
        }
        if (g.dword(thread + 0x18) == 0)
        {
            ea::eventWaited(app, g.dword(thread + 0x54));
            continue;
        }
        if (!failed(request))
            serve(request);
        const u32 token2 = g.dword(thread) != 0 ? eamisc::fileLockEnter(app, queue) : 0;
        netlibrary::qpush(app, done, request);
        const u32 live = g.dword(thread);
        g.setDword(thread + 0x18, 0);
        if (live != 0)
        {
            eamisc::fileLockLeave(app, queue, token2);
        }
        if (g.dword(request + 0x20) != 0)
        {
            g.setByte(request + 0xc, g.byte(request + 0xc) | 8);
            const u32 status = failed(request) ? u32(-1) : u32(s32(g.dword(request + 0xd)) >> 24);
            appwindow::fileOpEnded(app, appwindow::FileOpStage(g.dword(request + 0x20)), g.dword(request + 4), status,
                              g.dword(request + 0x1c));
        }
        ea::eventPulse(app, g.dword(thread + 0x5c));
    } while (g.dword(kFileStop) == 0);
    g.setDword(thread, 0);
}

/* 0x4fc170: the file requests ended, at exit: what is open closed, each thread woken
 * and waited for, its events and queues gone, the memory and the lock. */
void frontend::ealibrary::asyncFilesShutdown(App* app)
{
    Arena g(app);
    if (g.dword(kFileThreads) == 0)
        return;
    for (;;)
    {
        const u32 open = netlibrary::qpop(app, kFileHandles);
        if (open == 0)
            break;
        ea::slotClosed(app, g.dword(open + 0xc));
        directKept<ea::pagesFreed, 1>(g.app(), open);
    }
    g.setDword(kFileStop, 1);
    for (u32 at = 0; at != 0xd00; at += kThreadBytes)
    {
        const u32 thread = g.dword(kFileThreads) + at;
        if (g.dword(thread) == 0)
            continue;
        ea::eventSet(app, g.dword(thread + 0x54));
        while (g.dword(thread) != 0)
        {
            safepoint(app);
            ea::sleepFor(app, 0u);
        }
        directKept<ea::eventClosed, 1>(g.app(), g.dword(thread + 0x54));
        ea::eventSetClosed(app, g.dword(thread + 0x5c));
        directKept<ea::queueLockFreed, 1>(g.app(), thread + 0x38);
        directKept<ea::queueLockFreed, 1>(g.app(), thread + 0x1c);
    }
    directKept<ea::pagesFreed, 1>(g.app(), g.dword(kFileRecords));
    directKept<ea::pagesFreed, 1>(g.app(), g.dword(kFileThreads));
    directKept<ea::queueLockFreed, 1>(g.app(), kFileFree);
    directKept<ea::queueLockFreed, 1>(g.app(), kFileHandles);
    ea::lockFreed(app, g.dword(kFileLock));
    g.setDword(kFileThreads, 0);
}

/* 0x4fc250: the file requests set up, once: eax handles (0: 0x40), edx records (0:
 * 0x40) on the free queue, room for the threads, the lock, the end at exit. */
nfs::u32 frontend::ealibrary::asyncFilesInit(App* app, u32 handles, u32 records)
{
    constexpr u32 kRecordBytes = 0x30;
    Arena g(app);
    if (g.dword(kFileThreads) != 0)
        return 1;
    if (records == 0)
        records = 0x40;
    ea::handlesMade(app, handles != 0 ? handles : 0x40);
    netlibrary::qinit(app, kFileFree, netid::QueuePriority::Default, 0u);
    netlibrary::qinit(app, kFileHandles, netid::QueuePriority::Default, 0u);
    u32 size = 0xd00;  // each allocation's size, rounded up to whole pages by allocatePages
    g.setDword(kFileThreads, ea::host::allocatePages(app, size));
    ea::clearBytes(app, g.dword(kFileThreads), size);
    size = records * kRecordBytes;
    const u32 memory = ea::host::allocatePages(app, size);
    g.setDword(kFileRecords, memory);
    ea::clearBytes(app, memory, size);
    const u32 bytes = size;
    u32 record = g.dword(kFileRecords);
    for (u32 left = bytes / kRecordBytes; left != 0; --left)
    {
        netlibrary::qpush(app, kFileFree, record);
        record += kRecordBytes;
    }
    g.setDword(kFileLock, ea::newLock(app));
    g.setDword(0x9f4f70, u32(-1));
    atexitJump(app, &frontend::ealibrary::asyncFilesShutdown);
    return 1;
}

namespace
{

/* What the transport's open is handed for the services' poll (0x4f53f0), which the transport calls with each packet that comes: a flag the transport keeps, set. */
constexpr u32 kNetPollHandler = 1;

/* A gathering's transport's function (its NET object's +8: the kind, which IPX's or TCP's transport is), each
 * called as C++ with the arguments it takes: the start, the stop, the open, the close and the own address. */
u32 transportStart(nfs::App* app, netid::Kind transport)
{
    switch (transport)
    {
    case netid::Kind::Ipx: return frontend::netsession::ipxStartup(app);
    case netid::Kind::Tcp: return frontend::netlibrary::tcpStartWinsock(app);
    case netid::Kind::None: break;
    }
    return 0;
}

u32 transportStop(nfs::App* app, netid::Kind transport)
{
    switch (transport)
    {
    case netid::Kind::Ipx: return frontend::netsession::winsockClose(app);
    case netid::Kind::Tcp: return frontend::netlibrary::tcpStopWinsock(app);
    case netid::Kind::None: break;
    }
    return 0;
}

u32 transportOpen(nfs::App* app, netid::Kind transport, u32 opening, u32 net)
{
    switch (transport)
    {
    case netid::Kind::Ipx: return frontend::netsession::ipxOpen(app, opening, net, kNetPollHandler);
    case netid::Kind::Tcp: return frontend::ealibrary::tcpOpen(app, opening, net, kNetPollHandler);
    case netid::Kind::None: break;
    }
    return 0;
}

u32 transportClose(nfs::App* app, netid::Kind transport, u32 socket)
{
    switch (transport)
    {
    case netid::Kind::Ipx: return frontend::netsession::ipxClose(app, socket);
    case netid::Kind::Tcp: return frontend::ealibrary::tcpClose(app, socket);
    case netid::Kind::None: break;
    }
    return 0;
}

u32 transportOwnAddress(nfs::App* app, netid::Kind transport, u32 socket, u32 address)
{
    switch (transport)
    {
    case netid::Kind::Ipx: return frontend::netsession::ipxOwnAddress(app, socket, address);
    case netid::Kind::Tcp: return frontend::ealibrary::tcpLocalName(app, socket, address);
    case netid::Kind::None: break;
    }
    return 0;
}
}  // namespace

/* 0x514280: a game on a transport opened: `net` the game's record, `opening` the argument of
 * the transport's opening; the first one also starts the transport and its timer.  Its
 * address (edx), name and password (the stack's) kept.  0xfa, or 0. */
nfs::u32 frontend::ealibrary::netOpen(App* app, u32 net, u32 address, u32 opening, u32 name,
                                  u32 password)
{
    constexpr u32 kTransportsOpen = 0x5689e4;
    Arena g(app);
    const u32 open = g.dword(kTransportsOpen) + 1;
    g.setDword(kTransportsOpen, open);
    if (open == 1)
    {
        if (transportStart(app, netid::Kind(g.dword(net + 8))) == 0)
            return 0;
        lowTimerAdd(app, netid::LowTimer::GatherPulse);
    }
    const netid::Kind transport = netid::Kind(g.dword(net + 8));
    const u32 socket = transportOpen(app, transport, opening, net);
    g.setDword(net + 0xc, socket);
    if (socket == 0)
        return 0;
    transportOwnAddress(app, transport, socket, net + 0x30);
    g.setDword(net + 0x9c, 1);
    ea::moveMemory(app, net + 0x8c, address, 0x10u);
    crt::strncpy(g.app(), net + 0x44, name, 0x33);
    crt::strncpy(g.app(), net + 0x78, password, 0x13);
    return 0xfa;
}

/* 0x514320: a game's transport closed: the game ended, what it was waiting for done;
 * the last one stops the timer and the transport.  What the end said. */
nfs::u32 frontend::ealibrary::netClose(App* app, u32 net)
{
    constexpr u32 kTransportsOpen = 0x5689e4;
    Arena g(app);
    const u32 socket = g.dword(net + 0xc);
    u32 result = 1;
    if (socket == 0)
        return result;
    if (g.dword(net + 0x14) != 0 || g.dword(net + 0xa0) != 0)
        result = ea::netGameEnded(app, net);
    const u32 waiting = g.dword(net + 0xa8);
    g.setDword(net + 0x9c, 0);
    if (waiting != 0)
    {
        do
        {
            safepoint(app);
            if (!ea::isThreadNow(app, 0u))
            {
                ea::sleepFor(app, 0u);
            }
            else
            {
                // Port: the other threads get to run, the transport's among them.
                app->unlockContext();
                SDL_Delay(0);
                app->lockContext();
                port::stream::runDueTasks(app, 0u);
            }
            safepoint(app);
        } while (g.dword(net + 0xa8) != 0);
    }
    g.setDword(net + 0xc, 0);
    transportClose(app, netid::Kind(g.dword(net + 8)), socket);
    const u32 open = g.dword(kTransportsOpen) - 1;
    g.setDword(kTransportsOpen, open);
    if (open != 0)
        return result;
    ea::removeTimer(app, u32(netid::LowTimer::GatherPulse));
    return transportStop(app, netid::Kind(g.dword(net + 8)));
}

/* 0x5150f0: the machine's own address as text at eax: from the dial-up connections' (RasEnumEntries
 * and RasGetProjectionInfo of rasapi32.dll, if it found them: it finds none), else its host name's. */
nfs::u32 frontend::ealibrary::netLocalAddress(App* app, u32 out)
{
    Arena g(app);
    g.setByte(out, 0);
    // The dial-up connections' own addresses are asked of rasapi32.dll if it is found; the port has none (loadRasApi
    // finds none and puts 0 in both functions), so no connection is listed.
    netlinks::loadRasApi(app);
    // The machine's own name's address: where the others on the local network reach it.
    const std::optional<std::uint32_t> own = os::net::resolve(app, os::net::kHostName);
    if (!own)
        return 0;
    arena::putText(app, out, os::net::addressText(*own).c_str());
    return 1;
}

/* 0x517bf0: a pool's blocks written out: name, size, room, owner, checksum, kind, and
 * the total of what is free. */
nfs::u32 frontend::ealibrary::memPoolDump(App* app, u32 which)
{
    constexpr u32 kPools = 0x9ef5c0, kLine = 0x568fb4, kRow = 0x568ff7;
    Arena g(app);
    const u32 pool = which & 0xf;
    message(g, kLine);
    message(g, kLine);
    message(g, 0x550614);
    u32 total = 0;
    u32 block = g.dword(g.dword(pool * 4 + kPools) + 8);
    while (block != 0)
    {
        const u32 data = block + 0x10;
        const u32 named = directKept<ea::blockNameOf, 1>(g.app(), data);
        const u32 name = named != 0 ? named : 0x550658;
        const std::uint8_t flags = g.byte(block + 3);
        if ((flags & 0x40) != 0)
        {
            const u32 size = g.dword(block + 4);
            total += size;
            message(g, kRow, { 0x55065c, data, size, g.dword(block + 8) - block, g.word(block + 2), 0, 0x550610 });
        }
        else
        {
            const u32 size = g.dword(block + 4);
            u32 checksum = 0;
            if (size != 0 && (flags & 0x80) == 0)
                checksum = appfiles::blockChecksum(app, data, size);
            const u32 kind = appfiles::shapeEndsAtBend(app, block);
            const u32 label = g.dword(kind * 4 + 0x569020);
            const u32 sizeNow = g.dword(block + 4);
            message(g, kRow, { name, data, sizeNow, g.dword(block + 8) - block, g.word(block + 2), checksum, label });
        }
        const std::uint8_t flagsNow = g.byte(block + 3);
        if ((flagsNow & 4) != 0 && (flagsNow & 0x40) == 0)
        {
            const u32 end = data + g.dword(block + 4);
            const u32 first = g.dword(end + 4), second = g.dword(end + 8);
            if (first != 0)
                message(g, 0x550668, { first, second });
        }
        message(g, 0x550670);
        block = g.dword(block + 8);
    }
    message(g, 0x550674, { total, total });
    return message(g, kLine);
}

/* 0x517d60: the dump of the library's pool now. */
nfs::u32 frontend::ealibrary::memPoolDumpDefault(App* app)
{
    Arena g(app);
    return memPoolDump(app, g.dword(0x5643f4));
}

namespace
{
u32 byteSwapped(u32 value)
{
    return (value >> 24) | ((value >> 8) & 0xff00) | ((value << 8) & 0xff0000) | (value << 24);
}
}

/* 0x517e50: whether a block ends with the "CRCF" tag of what was loaded with a
 * checksum. */
nfs::u32 frontend::ealibrary::blockHasCrcTag(App* app, u32 block)
{
    Arena g(app);
    const u32 size = ea::askedSize(app, block);
    if (s32(size) < 0xc)
        return 0;
    return byteSwapped(g.dword(size + block - 0xc)) == byteSwapped(g.dword(0x5506b4)) ? 1 : 0;
}

/* 0x517eb0: whether a block's checksum holds; one with no tag does. */
nfs::u32 frontend::ealibrary::blockCrcGood(App* app, u32 block)
{
    Arena g(app);
    const u32 size = ea::askedSize(app, block);
    if (blockHasCrcTag(app, block) == 0)
        return 1;
    const u32 stored = g.dword(block + size - 4);
    return stored == appfiles::blockChecksum(app, block, size - 0xc) ? 1 : 0;
}

/* 0x517f10: a block checked as edx names it: no tag or a bad sum an error if asked for
 * and 0; a good one has its tail cut off.  The block. */
nfs::u32 frontend::ealibrary::blockCheckCrc(App* app, u32 block, u32 name)
{
    constexpr u32 kFile = 0x5506bc, kFunction = 0x5506cc;
    Arena g(app);
    if (block == 0)
        return 0;
    if (blockHasCrcTag(app, block) == 0)
    {
        if (g.dword(0x569030) == 0)
            return block;
        const u32 size = ea::askedSize(app, block);
        if (g.dword(0x56440c) != 0)
        {
            errorAt(g, kFile, kFunction, 0x57);
            error(g, 0x5506e0, { name, size });
        }
        return 0;
    }
    if (blockCrcGood(app, block) == 0)
    {
        if (g.dword(0x56440c) != 0)
        {
            const u32 size = ea::askedSize(app, block);
            const u32 stored = g.dword(size + block - 4);
            const u32 sum = appfiles::blockChecksum(app, block, size - 0xc);
            errorAt(g, kFile, kFunction, 0x68);
            error(g, 0x550720, { name, size, stored, sum });
        }
        return 0;
    }
    const u32 size = ea::askedSize(app, block);
    blockResize(app, block, size - g.dword(0x56902c));
    return block;
}

/* 0x524bb0: the question of leaving (Y/N) over the screen, the game left on a yes;
 * the screen let go first if it is held. */
nfs::u32 frontend::ealibrary::exitConfirm(App* app)
{
    Arena g(app);
    if (g.dword(0x564364) != 0)
    {
        if (!ea::isThreadNow(app, 0u))
        {
            fe::enterLock(g, g.dword(kDisplayLock));
            fe::leaveLock(g, g.dword(kDisplayLock));
        }
        else
        {
            eadisplay::bitmapDrawToScreen(app);
        }
    }
    const u32 y = half(g.dword(0x564388)) - 8;
    const u32 x = half(g.dword(0x564384)) - 0x50;
    const u32 answer = eamisc::debugBoxAsk(app, 0x551e74u, x, y, 0xa0u, 0x18u, 7u);
    return answer != 0 ? exitGameNow(app) : answer;
}

/* 0x524df0: a block (eax) made the size edx in place, as far as there is room up to
 * the next: -1 as much as can be; what is past made a free block if it is worth it. */
nfs::u32 frontend::ealibrary::blockResize(App* app, u32 block, u32 size)
{
    constexpr u32 kPools = 0x9ef5c0;
    Arena g(app);
    const u32 header = block - 0x10;
    const u32 owner = g.word(header + 2);
    const u32 pool = g.dword((owner & 0xf) * 4 + kPools);
    const u32 lock = g.dword(pool + 0x38);
    if (lock != 0)
        fe::enterLock(g, lock);
    u32 next = g.dword(header + 8);
    if ((g.byte(next + 3) & 0x40) != 0)
    {
        ea::freeUnlinked(app, next);
        next = g.dword(next + 8);
        g.setDword(header + 8, next);
    }
    u32 asked = size;
    if (s32(size) < 8)
    {
        if (size == u32(-1))
        {
            asked = 0x40000000;
        }
        else if (s32(size) >= 0)
        {
            asked = 8;
        }
        else if (g.dword(0x56440c) != 0)
        {
            g.setDword(0x552190, 0x551ea0);
            g.setDword(0x552194, 0x551eb0);
            g.setDword(0x552198, 0x63);
            error(g, 0x551ec0, { size });
        }
    }
    const u32 blockName = directKept<ea::blockNameOf, 1>(g.app(), block, owner);
    const u32 overhead = ea::blockOverhead(app, blockName, owner);
    const u32 granule = g.dword(pool + 0x28) - 1;
    u32 room = ((asked + overhead + 0x10 + granule) & ~granule) - 0x10;
    const u32 span = next - header - 0x10;
    if (s32(room) > s32(span))
    {
        size = span - overhead;
        room = span;
    }
    ea::moveMemory(app, block + size, g.dword(header + 4) + block, overhead);
    g.setDword(header + 4, size);
    if (s32(span - room) > 0x40)
    {
        const u32 rest = block + 0x10 + room;
        ea::blockMarked(app, rest, 0u, 0u, 0u, 0u, header, next);
        ea::freeLinked(app, pool, rest);
        g.setDword(next + 0xc, rest);
        g.setDword(header + 8, rest);
    }
    const u32 lockNow = g.dword(pool + 0x38);
    if (lockNow != 0)
        fe::leaveLock(g, lockNow);
    return block;
}

/* 0x4ea440: how many files the BIG archive at eax holds, by its kind (0x4e9f00): kind
 * 1 a big-endian word at +4, kind 2 a big-endian dword at +8; 0 for another. */
nfs::u32 frontend::ealibrary::bigFileCount(App* app, u32 archive)
{
    Arena g(app);
    const u32 kind = load::bigFileKindOf(app, archive);
    if (kind == 1)
        return __builtin_bswap32(g.dword(archive + 4)) >> 16;
    if (kind == 2)
        return __builtin_bswap32(g.dword(archive + 8));
    return 0;
}

/* 0x4ea4a0: the name of file `index` of the BIG archive at `archive` (0x4ea290 finds it), or an
 * empty name for none. */
std::string frontend::ealibrary::bigFileName(App* app, u32 archive, u32 index)
{
    const u32 from = load::host::locateEntryNamed(app, archive, nullptr, index, nullptr, nullptr).name;
    if (from == 0)
        return std::string();
    return arena::text(app, from);
}

}
