#include "native_frontend_eamisc.h"
#include "crt.h"
#include "native_game.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_ea_files.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_netlibrary.h"
#include "native_frontend_renderformats.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_debugscreen.h"
#include "native_frontend.h"
#include "os_threads.h"
#include "os_time.h"
#include "os_video.h"
#include "os_window.h"
#include "port_snd_stream_calls.h"
#include <game_float.h>
#include <nfs3hp.h>
#include "os_system.h"
#include <SDL3/SDL.h>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <utility>
#include "native_arena.h"

namespace nfs3hp
{
namespace
{

/* A block of `bytes` from the driver's table (nfs3.exe's 0x569038, which nothing writes): the font's
 * allocator (0x518f80), the one entry there is at +0x14, called as C++. */
nfs::u32 driverAllocate(fe::Arena& arena, nfs::u32 bytes)
{
    return frontend::renderformats::fontAlloc(arena.app(), bytes);
}

/* One of the debug box's driver hooks (0x56445c to 0x564468) called as the code calls it, no register
 * handed: the library's hook that answers 0, or what appfiles::screenInstallDriver puts there; those that
 * only count leave eax as it came, 0. */
nfs::u32 driverHook(fe::Arena& arena, nfs::u32 slot)
{
    nfs::App* const app = arena.app();
    switch (frontend::appfiles::DriverHook(arena.dword(slot)))
    {
    case frontend::appfiles::DriverHook::ScreenLockCountDown:
        frontend::appfiles::screenLockCountDown(app);
        return 0;
    case frontend::appfiles::DriverHook::ScreenLockCountUp:
        frontend::appfiles::screenLockCountUp(app);
        return 0;
    case frontend::appfiles::DriverHook::ScreenTakeSize: return frontend::appfiles::screenTakeSize(app);
    default: return frontend::eashapes::returnZero(app);
    }
}

}  // namespace
}  // namespace nfs3hp

/* What was left between the larger modules once they went native.  The rough map called
 * it menus, input and loop only because of its neighbours; it is EA's libraries' small
 * change and a little of the C runtime's x87:
 *
 *   DirectDraw      surfaces made, freed, relocked and measured, the display-mode
 *                   enumeration's callback (0x4ed330 to 0x4edbc0);
 *   start-up        the one-instance check, the RAM memory class, the text library, the
 *                   Japanese keyboard, the video buffers (0x4f91d0, 0x4f9270,
 *                   0x517b30, 0x517ba0, 0x518fd0);
 *   the file device its thread started, its operations found, waited for and completed
 *                   (0x4fb860 to 0x4fc780), its lock (0x50ea20, 0x50ea40);
 *   video windows   made, updated, freed (0x508c70 to 0x508e70);
 *   fonts           a .FNT made a font, a glyph found, a property set and read
 *                   (0x5199b0 to 0x519f10, 0x5257c0, 0x5259d0);
 *   palettes        6 and 8 bits a channel to a 32-bit palette (0x51de60, 0x51df60);
 *   the debug keys  bound by 0x517de0: the memory viewer, pause with its message box,
 *                   the screenshot with its banner, a display flag (0x524930 to
 *                   0x524de0, 0x517d70, 0x517da0);
 *   Watcom's x87    a long double's kind (0x52448c), and the start-up test for the
 *                   Pentium's FDIV bug (0x51f2a0), which does nothing on the port.
 *
 * All their state stays in arena memory.  What they call is the typed cores: EA's (events, locks,
 * memory given back, sleep, the system's tasks) and those of the files with a header (_eaa and
 * _eab, _wata, _watb, _watc, _netb, _rendf as C++); the display, its
 * surfaces and the window are the port's own (os_video.h, os_window.h); what each function leaves
 * in eax is kept.
 *
 * Each function is a typed core in frontend::eamisc (native_frontend_eamisc.h), in a frame of its own
 * where the game's function hands a buffer of its frame to a function that takes it by address
 * (fe::Locals).  A core of this file calls another as C++. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::Float;
using nfs::u32;
using nfs::s32;

// The error's place, read by Error when it says it.
constexpr u32 kErrorFile = 0x552190, kErrorFunction = 0x552194, kErrorLine = 0x552198;

// The DirectDraw report's channel and its lock.
constexpr u32 kReportChannel = 0x564ed4, kDrawLock = 0x564480;
// A display's record.
constexpr u32 kDisplayObject = 0x00, kDisplayLocked = 0x43c, kDisplayLockedBits = 0x440;
constexpr u32 kMainDisplay = 0x9f38d0;

/* Error, its place set first. */
void failAt(Arena& arena, u32 file, u32 function, u32 line, std::initializer_list<u32> formatAndValues)
{
    arena.setDword(kErrorFile, file);
    arena.setDword(kErrorFunction, function);
    arena.setDword(kErrorLine, line);
    // Error's format and the words after it, as the game's code pushes them.
    const u32 format = *formatAndValues.begin();
    arena::Words words({});
    for (const u32* value = formatAndValues.begin() + 1; value != formatAndValues.end(); ++value)
        words.word[words.count++] = *value;
    ea::error(arena.app(), format, words);
}

/* A line of the DirectDraw report: its level, its format, what it says. */
void report(Arena& arena, std::initializer_list<u32> levelFormatAndValues)
{
        const u32 level = *levelFormatAndValues.begin(), format = *(levelFormatAndValues.begin() + 1);
    arena::Words words({});
    for (const u32* value = levelFormatAndValues.begin() + 2; value != levelFormatAndValues.end(); ++value)
        words.word[words.count++] = *value;
    ea::reportedAt(arena.app(), kReportChannel, level, format, words);
}

}  // namespace

/* ---------------------------------------------------------------------------
 * DirectDraw
 * ------------------------------------------------------------------------- */

/* 0x4ed330: the display's surface given up and locked again, so that other threads get
 * the lock for a moment; 1 when it is locked where it was, 0 when not, which forgets the
 * surface and draws into the bitmap at 0x5643f0 instead.  How long it was held goes to
 * 0x564ee0, the longest to 0x564ee4. */
u32 frontend::eamisc::ddrawRelockSurface(App* app, u32 display)
{
    Arena g(app);
    constexpr u32 kHeld = 0x564ee0, kHeldLongest = 0x564ee4, kLockedAt = 0x564eec;
    const u32 surface = g.dword(display + kDisplayLocked);
    if (surface == 0)
        return 1;
    os::video::unlock(app, surface);
    const u32 held = os::time::ticks(g.app()) - g.dword(kLockedAt);
    g.setDword(kHeld, held);
    if (s32(held) > s32(g.dword(kHeldLongest)))
        g.setDword(kHeldLongest, held);
    fe::leaveLock(g, g.dword(kDrawLock));
    fe::enterLock(g, g.dword(kDrawLock));
    g.setDword(kLockedAt, os::time::ticks(g.app()));
    os::video::Locked locked;
    if (eadisplay::ddrawLockSurface(app, display, surface, &locked) == 0)
    {
        if (locked.pixels == g.dword(display + kDisplayLockedBits))
        {
            g.setDword(display + kDisplayLocked, surface);
            return 1;
        }
        os::video::unlock(app, surface);
    }
    g.setDword(display + kDisplayLockedBits, 0);
    g.setDword(display + kDisplayLocked, 0);
    g.setDword(kHeld, 0);
    fe::leaveLock(g, g.dword(kDrawLock));
    eadisplay::bitmapDrawInto(app, g.dword(0x5643f0));
    report(g, { 3, 0x54c0bc });
    return 0;
}

/* 0x4ed480: makesurface: a DirectDraw surface; eax the display, edx and ebx its size, ecx
 * and the stack: back buffers, the pixel format wanted (0 the primary's, above that not
 * written), the caps, a palette for it.  A surface that is not the primary and not in video
 * memory is made of the size asked.  It is locked once, to see that it can be: failing that,
 * unless the display says to keep it, it is released. */
u32 frontend::eamisc::ddrawMakeSurface(App* app, u32 display, u32 width, u32 height, u32 pages,
                                       u32 backBuffers, u32 formatWanted, u32 capsAsked, u32 palette)
{
    Arena g(app);
    constexpr u32 kCapsPrimary = 0x200, kCapsVideo = 0x400;
    /* What is asked -- back buffers, the size, the pixel format, the caps -- the port's display
     * does not need: it has the one picture it shows (os::video::makeSurface).  A pixel format above
     * 0 for a surface of its own size is one the library cannot write. */
    if ((capsAsked & (kCapsPrimary | kCapsVideo)) == 0 && s32(formatWanted) > 0)
        failAt(g, 0x54bb1c, 0x54c0d4, 0x458, { 0x54c0e0 });
    report(g, { 0xb, 0x54c120, width, height, pages, backBuffers + 1 });
    const u32 made = os::video::makeSurface(app, g.dword(display + kDisplayObject));
    report(g, { 0xf, 0x54c14c });
    // Locked once, to see that it can be: the port's surfaces always lock.
    fe::enterLock(g, g.dword(kDrawLock));
    os::video::Locked locked;
    eadisplay::ddrawLockSurface(app, 0u, made, &locked);
    os::video::unlock(app, made);
    fe::leaveLock(g, g.dword(kDrawLock));
    /* Its colour key (at 8 bits a pixel the palette's last entry) and the palette given it: the
     * port's surfaces have no key or palette of their own -- they show the display's palette. */
    NFS2_USE(palette);
    return made;
}

/* 0x4ed730: a surface released (edx), unlocked first if it is the one the display (eax,
 * or the main one) holds locked. */
u32 frontend::eamisc::ddrawFreeSurface(App* app, u32 display, u32 surface)
{
    Arena g(app);
    if (display == 0)
        display = kMainDisplay;
    if (surface == g.dword(display + kDisplayLocked))
        ealibrary::ddrawUnlockBitmap(app, display);
    // The references left: none, the surface is gone.
    os::video::closeSurface(surface);
    return 0;
}

/* 0x4ed770: the surface attached to one (eax) as its back buffer. */
u32 frontend::eamisc::ddrawBackSurface(App* app, u32 surface)
{
    return os::video::backBuffer(app, surface);
}

/* 0x4ed820: a surface's (eax) width, height, bits a pixel, pitch and video memory's
 * address, each to where its pointer says if it has one (nullptr: none).  The port's surfaces always tell:
 * they are laid out as the display's mode, and where the pixels are is told only by a lock (0
 * here).  What the last one written was, as the code leaves it in eax. */
u32 frontend::eamisc::ddrawSurfaceSize(App* app, u32 surface, u32* widthOut, u32* heightOut,
                                       u32* bitsOut, u32* pitchOut, u32* memoryOut)
{
    NFS2_USE(surface);
    const os::video::Format format = os::video::mode();
    u32 result = 0;
    if (widthOut != nullptr)
        *widthOut = result = format.width;
    if (heightOut != nullptr)
        *heightOut = result = format.height;
    if (pitchOut != nullptr)
        *pitchOut = result = u32(format.pitch);
    if (memoryOut != nullptr)
        *memoryOut = result = 0;
    if (bitsOut != nullptr)
    {
        if (format.bits == 0x10)
        {
            u32 bits = eadisplay::countBits(app, format.redMask);
            bits += eadisplay::countBits(app, format.greenMask);
            result = eadisplay::countBits(app, format.blueMask);
            *bitsOut = bits + result;
        }
        else
        {
            result = format.bits & 0xff;
            *bitsOut = result;
        }
    }
    return result;
}

/* 0x4edbc0: the display's modes' callback: which depths the card has (0x9f09a4), the mode
 * noted in the list of them (`list`, the display) while it has room, and reported; 0 ends the
 * modes, when the card has said more modes than it first counted.  A mode of the port's tells
 * no four-character code, caps or back buffers: none, a mode not of Mode X, one back buffer
 * counted with the front. */
u32 frontend::eamisc::ddrawEnumModeCallback(App* app, const os::video::Format& mode, u32 list)
{
    Arena g(app);
    constexpr u32 kModesSeen = 0x9f09a0, kDepths = 0x9f09a4;
    constexpr u32 kListCheck = 0x10, kListRoom = 0x08;
    u32 bits;
    if (mode.bits == 0x10)
    {
        bits = eadisplay::countBits(app, mode.redMask);
        bits += eadisplay::countBits(app, mode.greenMask);
        bits += eadisplay::countBits(app, mode.blueMask);
    }
    else
    {
        bits = mode.bits & 0xff;
    }
    std::uint8_t depth = 0;
    switch (bits)
    {
    case 8: depth = 1; break;
    case 15: depth = 2; break;
    case 16: depth = 4; break;
    case 24: depth = 8; break;
    case 32: depth = 0x10; break;
    default: break;
    }
    if (depth != 0)
        g.setByte(kDepths, g.byte(kDepths) | depth);
    if (list == 0)
        return 1;
    if (g.dword(list + kListCheck) != 0)
    {
        if (s32(g.dword(kModesSeen)) >= s32(g.dword(list + kListRoom)))
        {
            report(g, { 1, 0x54c1ec });
            return 0;
        }
        eadisplay::ddrawNoteMode(app, list, g.dword(kModesSeen), mode, 0u);
        constexpr u32 kFourCC = 0, kNotFullscreenOnly = 0x44, kNotModeX = 0x4e, kBuffers = 1;
        report(g, { 8, 0x54c1b4, 0x20, mode.width, mode.height, mode.bits, bits, u32(mode.pitch), kBuffers, kNotModeX,
                    kNotFullscreenOnly, kFourCC });
    }
    g.setDword(kModesSeen, g.dword(kModesSeen) + 1);
    return 1;
}

/* 0x4f9060: one more change to what the display shows, counted at 0x56717c. */
u32 frontend::eamisc::ddrawNoteChange(App* app)
{
    Arena g(app);
    g.setDword(0x56717c, g.dword(0x56717c) + 1);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Start-up
 * ------------------------------------------------------------------------- */

/* 0x4f91d0: the mutex by the window class's name (eax, or the name kept, or the program's
 * first argument).  When it existed already the other instance's window is brought up and
 * this one leaves, or says 1 when 0x567188 is clear. */
u32 frontend::eamisc::singleInstanceCheck(App* app, u32 name)
{
    Arena g(app);
    constexpr u32 kClassName = 0x5612a4, kMutex = 0x9f3d40, kProgramName = 0x9f38c8, kMustLeave = 0x567188;
    if (g.dword(kClassName) == 0)
        g.setDword(kClassName, name != 0 ? name : g.dword(g.dword(kProgramName)));
    if (name == 0)
        name = g.dword(kClassName);
    const os::Handle mutex =
        os::locks::named(app, name != 0 ? &app->getMemory<const char>(name) : nullptr, true);
    g.setDword(kMutex, mutex);
    // Another copy shows by the mutex being there already, as the system's last error would say:
    // the port keeps no error, so there is none.
    constexpr bool kAlreadyThere = false;
    if (!kAlreadyThere)
        return 0;
    // The other copy's window brought up: the port runs one game, there is no other window.
    if (g.dword(kMustLeave) == 0)
        return 1;
    ealibrary::exitGameNow(app);
    return 0;
}

/* 0x4f9260: the RAM class's purge callback: nothing can be purged. */
u32 frontend::eamisc::memClassNoPurge(App*)
{
    return 0;
}

/* 0x4f9270: the memory class "RAM" (eax its base, edx its size). */
u32 frontend::eamisc::memClassCreateRam(App* app, u32 base, u32 size)
{
    Arena g(app);
    constexpr u32 kPools = 0x9ef5c0;
    // Aligned to 8, the free block's start to 0x20, 0x10 bytes a block; "BEND", the file and line,
    // names, a lock; 0x4f9260 its creator's word.
    const ea::ClassAsked asked = { 8, 0x20, 0x10, true, true, true, true, 0x4f9260 };
    ea::ClassMade made = {};
    const u32 result = ea::createClass(app, 0u, 0x54d92cu, base, size, asked, std::ref(made));
    const u32 pools = g.dword(kPools);
    g.setDword(kPools + 4, pools);
    return result;
}

/* 0x517b30: the text library's state cleared, once, and its end (0x517b70) to run at exit. */
u32 frontend::eamisc::eaTextStart(App* app)
{
    Arena g(app);
    constexpr u32 kStarted = 0x568f30, kState = 0x5671f4, kStateBytes = 0xb8;
    if (g.dword(kStarted) != 0)
        return 0;  // eax as it came in the game's code, which no caller reads
    ea::clearBytes(g.app(), kState, kStateBytes);
    g.setDword(kStarted, 1);
    return ealibrary::atexitJump(app, [](App* app) { frontend::eamisc::eaTextEnd(app); });
}

/* 0x517b70: the text library's end. */
u32 frontend::eamisc::eaTextEnd(App* app)
{
    Arena g(app);
    constexpr u32 kStarted = 0x568f30, kState = 0x5671f4, kStateBytes = 0xb8;
    if (g.dword(kStarted) == 0)
        return 0;  // eax as it came in the game's code, which no caller reads
    eashapes::freeTextDraw(app);
        const u32 filled = ea::clearBytes(g.app(), kState, kStateBytes);
    g.setDword(kStarted, 0);
    return filled;
}

/* 0x517ba0: 1 and the NEC PC-98's scan codes when the keyboard is one (Japanese, subtype
 * 0xd01 to 0xd04). */
u32 frontend::eamisc::keyboardIsPc98(App* app)
{
    Arena g(app);
    constexpr u32 kJapanese = 7, kScanTable = 0x561298, kPc98Scans = 0x568f34;
    // The port's keyboard is of no type and subtype the system names (0), so never the PC-98's.
    constexpr u32 type = 0;
    constexpr s32 subtype = 0;
    if (type != kJapanese || subtype < 0xd01 || subtype > 0xd04)
        return 0;
    g.setDword(kScanTable, kPc98Scans);
    return 1;
}

/* 0x518040: the load's hook (see native_ea_support.cpp) switched on. */
u32 frontend::eamisc::eaSetLoadHook(App* app)
{
    Arena g(app);
    g.setDword(0x567868, 1);
    return 0;  // eax as it came in the game's code, which no caller reads
}

/* 0x518fd0: the video buffers' table, once: eax of them, 400 by default, 32 bytes each,
 * and the list of their numbers. */
u32 frontend::eamisc::videoBuffersStart(App* app, u32 asked)
{
    Arena g(app);
    constexpr u32 kCount = 0x569054, kRecords = 0x569058, kFreeList = 0x56905c, kUsed = 0x569060;
    u32 result = asked;
    if (g.dword(kRecords) != 0)
        return result;
    const u32 count = result != 0 ? result : 400;
    g.setDword(kCount, count);
    g.setDword(kRecords, driverAllocate(g, count << 5));
    const u32 total = g.dword(kCount);
    const u32 list = driverAllocate(g, total * 4);
    const u32 lastCount = g.dword(kCount);
    g.setDword(kUsed, 0);  // ecx as the allocation (0x518f80 through the driver's pointer, which keeps ecx) was given it
    result = 0;
    for (; s32(result) < s32(lastCount); ++result)
        g.setDword(list + result * 4, result);
    g.setDword(kFreeList, list);
    g.setDword(kCount, lastCount);
    return result;
}

/* ---------------------------------------------------------------------------
 * The debug keys
 * ------------------------------------------------------------------------- */

/* 0x517d70: key 0x17: the display's flag at 0x564390 flipped and the mode set again. */
u32 frontend::eamisc::debugKeyDisplayFlag(App* app)
{
    Arena g(app);
    g.setByte(0x564390, g.byte(0x564390) ^ 1);
    return renderformats::setDisplayMode(app, g.dword(0x564384), g.dword(0x564388), g.dword(0x56438c));
}

/* 0x517da0: key 0x16: the screen saved as snap.tga, and a banner that says so. */
u32 frontend::eamisc::debugKeyScreenshot(App* app)
{
    Arena g(app);
    // The window's two descriptions kept in the arena: appfiles::windowRestore hands the first on to the game's bitmap lock.
    const arena::Locals window(app, 0x70);
    appfiles::windowSave(app, window.address());
    appfiles::windowApply(app);
    // The game's code hands 0x4eb160 a 4 in edx too, which it keeps: the banner's time.
    eadisplay::bitmapSaveTga(app, 0x550698u);
    debugBanner(app, 0x5506a4u, 4u);
    return appfiles::windowRestore(app, window.address());
}

/* 0x517de0: the debug keys bound, Ctrl+Escape set to leave. */
u32 frontend::eamisc::debugKeysBind(App* app)
{
    Arena g(app);
    g.setDword(0x564810, 1);
    eashapes::registerKey(app, 4u, eashapes::DebugKey::ViewerFirst);
    eashapes::registerKey(app, 5u, eashapes::DebugKey::ViewerSecond);
    eashapes::registerKey(app, 0x10u, eashapes::DebugKey::Pause);
    eashapes::registerKey(app, 0x18u, eashapes::DebugKey::ExitConfirm);
    eashapes::registerKey(app, 0x16u, eashapes::DebugKey::Screenshot);
    return eashapes::registerKey(app, 0x17u, eashapes::DebugKey::DisplayFlag);
}

/* 0x524930: what is on the screen copied into the bitmap (eax): edx, ebx where. */
u32 frontend::eamisc::debugBoxCopyScreen(App* app, u32 bitmap, u32 x, u32 y)
{
    Arena g(app);
    appfiles::windowApply(app);
    return ealibrary::shapeMoveWithSpot(app, g.dword(bitmap + 0x20), x, y);
}

/* 0x524950: the bitmap (eax) back on the screen: edx, ebx where. */
u32 frontend::eamisc::debugBoxPutBack(App* app, u32 bitmap, u32 x, u32 y)
{
    Arena g(app);
    appfiles::windowApply(app);
    // 0x4f09c0 hands the registers as they are on to the blitter it chose: the shape, x, y.
    appfiles::blitDispatchAt(app, g.dword(bitmap + 0x20), x, y);
    return eadisplay::bitmapDrawToScreen(app);
}

/* 0x524970: a box of text (eax) at edx, ebx, ecx wide and the first stack argument high,
 * what it covers kept and put back; waits for the mouse's buttons (the second argument's
 * mask) to come up and then for a key or a button.  The answer: 1 for the first button or Y. */
u32 frontend::eamisc::debugBoxAsk(App* app, u32 text, u32 x, u32 y, u32 width, u32 height,
                                  u32 mask)
{
    Arena g(app);
    // The window's two descriptions kept: drawing goes back into the first as a bitmap (appfiles::windowRestore
    // hands its address on to the game's bitmap lock), so it stays in the arena.
    const arena::Locals windowRecord(app, 0x70);
    constexpr u32 kView = 0x56502c;
    constexpr u32 kDriverBegin = 0x564460, kDriverEnd = 0x564464, kDriverBeginCopy = 0x56445c, kButtons = 0x564468;
    const u32 window = windowRecord.address();
    appfiles::TextState textKept;
    // 0x4feffc answers 0 to what the game's code hands it: 0xffffffff, then 0 and the height (which edx keeps for
    // the bitmap), at the end its first answer.  The registers the calls below take in the game's code as the calls
    // before left them (the height in ecx, the box's right and bottom in ebx and ecx, white's ink in eax) handed.
    eashapes::returnZero(app);
    eashapes::returnZero(app);
    const u32 bitmap = ealibrary::windowBitmapCreateDefault(app, width, height,
                                                                                g.dword(0x56438c), g.dword(0x5643f4));
    appfiles::windowSave(app, window);
    appfiles::host::textStateSave(app, textKept);
    ealibrary::fontUse(app, 0x5662e4u);
    const u32 bottom = height + y, right = x + width;
    debugscreen::setRectClip(app, kView, x, y, right, bottom);
    driverHook(g, kDriverBegin);
    eadisplay::bitmapDrawInto(app, bitmap);  // x in edx too, not read
    debugBoxCopyScreen(app, bitmap, x, y);  // the height in ecx too, not read
    appfiles::windowApply(app);
    const u32 black = ealibrary::colourPack(app, 0xff000000u);
    eashapes::drawFilledRect(app, x, y, width, height, black);
    const u32 red = ealibrary::colourPack(app, 0xffaa0000u);
    debugscreen::drawBox(app, x + 4, y + 4, right - 5, bottom - 4, red);
    const u32 white = ealibrary::colourPack(app, 0xffffffffu);
    ealibrary::fontSetColours(app, white, 0u);
    debugscreen::textCentred(app, text, y + 9);
    driverHook(g, kDriverEnd);
    debugscreen::clipWholeRect(app, kView);
    eadisplay::bitmapDrawToScreen(app);
    while ((driverHook(g, kButtons) & mask) != 0)
    {
    }
    u32 answer, key;
    for (;;)
    {
        key = ealibrary::keyNextLow16(app);
        answer = driverHook(g, kButtons) & mask;
        if (key != 0 || answer != 0)
            break;
    }
    answer &= 1;
    if ((key | 0x20) == 0x79)
        answer = 1;
    debugscreen::setRectClip(app, kView, x, y, right, y + height);
    driverHook(g, kDriverBeginCopy);
    debugBoxPutBack(app, bitmap, x, y);
    driverHook(g, kDriverEnd);
    appfiles::host::textStateRestore(app, textKept);
    appfiles::windowRestore(app, window);
    ealibrary::windowBitmapFree(app, bitmap);
    eashapes::returnZero(app);
    return answer;
}

/* 0x524c30: a line of text (eax) along the foot of the screen for edx of time, what it
 * covers put back after. */
u32 frontend::eamisc::debugBanner(App* app, u32 text, u32 time)
{
    Arena g(app);
    // The window's two descriptions kept in the arena, as in debugBoxAsk.
    const arena::Locals windowRecord(app, 0x70);
    constexpr u32 kView = 0x56502c;
    constexpr u32 kDriverBegin = 0x564460, kDriverEnd = 0x564464, kDriverBeginCopy = 0x56445c;
    constexpr u32 kScreenWidth = 0x564384, kScreenHeight = 0x564388, kBannerHeight = 0xa;
    const u32 window = windowRecord.address();
    appfiles::TextState textKept;
    // As in 0x524970: 0x4feffc answers 0 (the banner's height handed it in edx, which keeps it for the bitmap);
    // what the calls take in registers the calls before left handed.
    eashapes::returnZero(app);
    eashapes::returnZero(app);
    const u32 bitmap = ealibrary::windowBitmapCreateDefault(
        app, g.dword(kScreenWidth), kBannerHeight, g.dword(0x56438c), g.dword(0x5643f4));
    appfiles::windowSave(app, window);
    appfiles::host::textStateSave(app, textKept);
    ealibrary::fontUse(app, 0x5662e4u);
    eadisplay::bitmapDrawInto(app, bitmap);
    const u32 screenHeight = g.dword(kScreenHeight);
    debugscreen::setRectClip(app, kView, 0u, screenHeight - kBannerHeight, g.dword(kScreenWidth),
                                            screenHeight);
    driverHook(g, kDriverBegin);
    debugBoxCopyScreen(app, bitmap, 0, g.dword(kScreenHeight) - kBannerHeight);
    appfiles::windowApply(app);
    const u32 black = ealibrary::colourPack(app, 0xff000000u);
    eashapes::drawFilledRect(app, 0u, g.dword(kScreenHeight) - kBannerHeight,
                                               g.dword(kScreenWidth), kBannerHeight, black);
    const u32 white = ealibrary::colourPack(app, 0xffffffffu);
    ealibrary::fontSetColours(app, white, 0u);
    debugscreen::textCentred(app, text, g.dword(kScreenHeight) - 9);
    driverHook(g, kDriverEnd);
    eadisplay::bitmapDrawToScreen(app);
    eadisplay::bitmapDrawToScreen(app);
    appfiles::timerWait(app, time);
    appfiles::windowApply(app);
    driverHook(g, kDriverBeginCopy);
    debugBoxPutBack(app, bitmap, 0u, g.dword(kScreenHeight) - kBannerHeight);
    driverHook(g, kDriverEnd);
    appfiles::host::textStateRestore(app, textKept);
    appfiles::windowRestore(app, window);
    ealibrary::windowBitmapFree(app, bitmap);
    return eashapes::returnZero(app);
}

/* 0x524d90: key 0x10: pause: the box in the middle of the screen until a key. */
u32 frontend::eamisc::debugKeyPause(App* app)
{
    Arena g(app);
    const u32 y = u32(s32(g.dword(0x564388)) / 2) - 8;
    const u32 x = u32(s32(g.dword(0x564384)) / 2) - 0x90;
    return debugBoxAsk(app, 0x551e80, x, y, 0x120, 0x18, 1);
}

/* 0x524dd0, 0x524de0: keys 4 and 5: the memory viewer's two ways in. */
u32 frontend::eamisc::debugKeyViewerFirst(App* app)
{
    Arena g(app);
    return debugscreen::viewerOnWindow(app);
}

u32 frontend::eamisc::debugKeyViewerSecond(App* app)
{
    Arena g(app);
    return debugscreen::viewerOnMono(app);
}

/* 0x52e440: text (eax) with a filled box behind it, at the text state's position. */
u32 frontend::eamisc::textBackgroundBox(App* app, const char* text)
{
    Arena g(app);
    constexpr u32 kX = 0x5671f8, kY = 0x5671fc, kColourFore = 0x567220, kColourBack = 0x567224;
    appfiles::TextState textKept;
    appfiles::host::textStateSave(app, textKept);
    appfiles::textSetAttribute(app, 0u);
    ealibrary::fontSetColours(app, g.dword(kColourFore), g.dword(kColourBack));
    // The box the text covers: its left and top, its width and height.
    u32 offsetX = 0, offsetY = 0, width = 0, height = 0;
    appfiles::host::textMeasure(app, text, &offsetX, &offsetY, &width, &height);
    eashapes::drawFilledRect(app, g.dword(kX) + offsetX, g.dword(kY) + offsetY, width, height,
                                               g.dword(kColourBack));
    appfiles::host::textStateRestore(app, textKept);
    return ealibrary::host::textDrawAtPen(app, text);
}

/* ---------------------------------------------------------------------------
 * The file device
 * ------------------------------------------------------------------------- */

namespace
{
constexpr u32 kFileDevices = 0x9f4f60, kFileDeviceSize = 0x68, kFileDeviceStarting = 0x9f4f64, kFileListLock = 0x9f4f74;
constexpr u32 kFileDeviceLock = 0x1c, kFileDeviceDone = 0x38;
constexpr u32 kOpFlags = 0x0c;
}

/* 0x4fb860: FILE_startdevice: the device's (eax) thread, if it has none: its two lists,
 * its events and lock, and the wait until the thread says it runs. */
u32 frontend::eamisc::fileDeviceStart(App* app, u32 index)
{
    Arena g(app);
    const u32 offset = index * kFileDeviceSize;
    const auto device = [&] { return g.dword(kFileDevices) + offset; };
    if (g.dword(device()) != 0)
        return g.dword(kFileDevices);
    const u32 token = fileLockEnter(app, kFileListLock);
    g.setDword(device() + 0x18, 0);
    netlibrary::qinit(app, device() + kFileDeviceLock, netid::QueuePriority::SortKey, 0u);
    netlibrary::qinitpeer(app, device() + kFileDeviceDone, netid::QueuePriority::Default, 0u, device() + kFileDeviceLock);
    const u32 event = ea::newAutoEvent(app);
    g.setDword(device() + 0x54, event);
    const u32 manualEvent = ea::newManualEvent(app);
    g.setDword(device() + 0x5c, manualEvent);
    const u32 lock = ea::newLock(app);
    const u32 context = device() + 4;
    g.setDword(context + 0x5c, 1);
    g.setDword(context + 0x54, lock);
    g.setDword(context + 0x60, 0xff);
    g.setDword(kFileDeviceStarting, index);
    const u32 thread = ea::threadStarted(app, &frontend::ealibrary::asyncFileThread, 0u, 1u, context);
    if (thread == 0)
        failAt(g, 0x54dcac, 0x54dcb8, 0xb6, { 0x54dccc });
    else if (g.dword(device()) == 0)
    {
        ea::eventWaited(app, g.dword(device() + 0x5c));
    }
    return fileLockLeave(app, kFileListLock, token);
}

/* 0x4fbd10: an operation by its id (edx) on a device (eax): the one under way (and -1 to
 * *ebx), one queued (and 1), or a finished one (and 0). */
u32 frontend::eamisc::host::fileOpFind(App* app, u32 device, u32 id, u32* where)
{
    Arena g(app);
    *where = 0;
    const u32 current = g.dword(device + 0x18);
    if (current != 0 && id == g.dword(current + 4))
    {
        *where = 0xffffffff;
        return current;
    }
    const u32 queued = netlibrary::qfind(app, device + kFileDeviceLock, &eashapes::keyMatches, id);
    if (queued != 0)
    {
        *where = 1;
        return queued;
    }
    return netlibrary::qfind(app, device + kFileDeviceDone, &eashapes::keyMatches, id);
}

/* The same with `where` in the game's memory. */
u32 frontend::eamisc::fileOpFind(App* app, u32 device, u32 id, u32 where)
{
    return host::fileOpFind(app, device, id, &app->getMemory<u32>(where));
}

/* 0x4fc340: an operation's state (eax its id): 0 still going, -1 it failed, -3 no such,
 * or its result's byte. */
u32 frontend::eamisc::fileOpStatus(App* app, u32 id)
{
    Arena g(app);
    const u32 device = g.dword(kFileDevices) + (id & 0x1f) * kFileDeviceSize;
    const u32 token = g.dword(device) != 0 ? fileLockEnter(app, device + kFileDeviceLock) : 0;
    u32 where;
    const u32 op = host::fileOpFind(app, device, id, &where);
    u32 status;
    if (where != 0)
        status = 0;
    else if (op == 0)
        status = 0xfffffffd;
    else if (g.dword(op + kOpFlags) & 2)
        status = 0xffffffff;
    else
        status = u32(s32(std::int8_t(g.byte(op + 0x10))));
    if (g.dword(device) != 0)
        fileLockLeave(app, device + kFileDeviceLock, token);
    return status;
}

/* 0x4fc600: FILE_completeop: a finished operation (`id`) taken off its device's list
 * and its record given back; what it answers by its kind, the handle closed or the memory
 * freed where the operation made them for the caller. */
u32 frontend::eamisc::fileOpComplete(App* app, u32 id)
{
    Arena g(app);
    constexpr u32 kOpKind = 0x08, kOpSucceeded = 0x10, kOpHandle = 0x18, kOpCount = 0x24, kOpPosition = 0x28, kOpBlock = 0x2c;
    constexpr u32 kFreeBlocks = 0x9f4f90;
    const u32 device = g.dword(kFileDevices) + (id & 0x1f) * kFileDeviceSize;
    u32 answer = 0;
    u32 op = 0;
    if (device != 0)
        op = netlibrary::qfetch(app, device + kFileDeviceDone, &eashapes::keyMatches, id);
    if (op == 0)
        failAt(g, 0x54dcac, 0x54deec, 0x3ad, { 0x54defc });
    switch (g.dword(op + kOpKind))
    {
    case 0:
        if ((g.dword(op + kOpFlags) & 2) != 0 && g.dword(op + kOpHandle) != 0)
        {
                        ea::slotClosed(app, g.dword(op + kOpHandle));
        }
        else
            answer = g.dword(op + kOpHandle);
        break;
    case 1:
                answer = ea::slotClosed(app, g.dword(op + kOpHandle));
        break;
    case 2:
    case 3:
        answer = g.dword(op + kOpPosition);
        break;
    case 4:
    case 6:
        answer = g.dword(op + kOpCount);
        break;
    case 8:
        answer = 0;
        break;
    case 9:
    {
        const u32 block = g.dword(op + kOpBlock);
        if (block == 0)
            break;
        if ((g.dword(op + kOpFlags) & 2) == 0 && g.byte(op + kOpSucceeded) == 1)
        {
            netlibrary::qbottom(app, kFreeBlocks, block);
            answer = g.dword(block + 4);
        }
        else
        {
            if (g.dword(block + 0xc) != 0)
            {
                ea::slotClosed(app, g.dword(block + 0xc));
            }
            ea::purgeBlock(app, block);
        }
        break;
    }
    case 10:
    {
        const u32 block = g.dword(op + kOpBlock);
        if (block == 0)
            break;
        ea::slotClosed(app, g.dword(block + 0xc));
        answer = 1;
        ea::purgeBlock(app, block);
        break;
    }
    default:  // 5, 7 and past the table
        answer = g.byte(op + kOpSucceeded) == 1 ? 1 : 0;
        break;
    }
    if (g.dword(op + kOpFlags) & 1)
    {
        ea::pagesFreed(app, g.dword(op + kOpBlock));
    }
    g.setDword(op + 4, 0);
    netlibrary::qbottom(app, kFileListLock, op);
    return answer;
}

/* 0x4fc780: waits until an operation (eax its id) has finished, on the device's thread
 * running the system's tasks; its state, as 0x4fc340 gives it; -3 for no such. */
u32 frontend::eamisc::fileOpWait(App* app, u32 id)
{
    Arena g(app);
    const u32 offset = (id & 0x1f) * kFileDeviceSize;
    const u32 device = g.dword(kFileDevices) + offset;
    if (id == 0 || g.dword(device) == 0)
        return 0xfffffffd;
    u32 found;
    do
    {
        const u32 token = g.dword(device) != 0 ? fileLockEnter(app, device + kFileDeviceLock) : 0;
        const u32 op = host::fileOpFind(app, device, id, &found);
        found &= op != 0 ? 1 : 0;
        if (g.dword(device) != 0)
            fileLockLeave(app, device + kFileDeviceLock, token);
        if (found != 0)
        {
            if (ea::isThreadNow(app, 0))
            {
                port::stream::runDueTasks(app, 0);
                ea::sleepFor(app, 1);
            }
            else
            {
                ea::eventWaited(app, g.dword(g.dword(kFileDevices) + offset + 0x5c));
            }
        }
    } while (found != 0);
    return fileOpStatus(app, id);
}

/* 0x50ea20: the critical section of a lock (eax) entered; 0, the token 0x50ea40 is given. */
u32 frontend::eamisc::fileLockEnter(App* app, u32 lock)
{
    Arena g(app);
    fe::enterLock(g, g.dword(lock + 0x18));
    return 0;
}

/* 0x50ea40: and left. */
u32 frontend::eamisc::fileLockLeave(App* app, u32 lock, u32 /*token, not read*/)
{
    Arena g(app);
    return fe::leaveLock(g, g.dword(lock + 0x18));
}

/* ---------------------------------------------------------------------------
 * Video windows
 * ------------------------------------------------------------------------- */

namespace
{
constexpr u32 kWindowFile = 0x54f53c, kWindowOne = 0x56502c, kWindowTwo = 0x565064;
}

/* 0x508c70: makevideowindow: a window of eax by edx, in one of the two fixed records
 * (where -1 or -2 is the first stack argument) or a record of its own; 0 for a size past
 * 2400x1600 or no memory. */
u32 frontend::eamisc::videoWindowMake(App* app, u32 width, u32 height, u32 bits, u32 passedOn,
                                      u32 where, u32 passedOn2, u32 passedOn3)
{
    Arena g(app);
    constexpr u32 kFunction = 0x54f594, kMaxWidth = 0x960, kMaxHeight = 0x640, kRecordSize = 0x38;
    if (s32(width) < 0 || s32(width) > s32(kMaxWidth) || s32(height) < 0 || s32(height) > s32(kMaxHeight))
    {
        failAt(g, kWindowFile, kFunction, 0x32, { 0x54f5a4, width, height, kMaxWidth, kMaxHeight });
        return 0;
    }
    u32 window;
    if (where == 0xffffffff)
    {
        window = kWindowOne;
    }
    else if (where == 0xfffffffe)
    {
        window = kWindowTwo;
    }
    else
    {
        g.setDword(kErrorFile, kWindowFile);
        g.setDword(kErrorFunction, kFunction);
        g.setDword(kErrorLine, 0x3d);
        // reservememadr: its third word the caller's ebx, `where`.
        window = ea::reserved(app, 0x54f5f4u, kRecordSize, where);
    }
    if (window == 0)
    {
        g.setDword(kErrorFile, kWindowFile);
        g.setDword(kErrorFunction, kFunction);
        g.setDword(kErrorLine, 0x41);
        const u32 largest = ea::defaultLargest(app);
        ea::error(g.app(), 0x54f5fc, arena::Words{width, height, largest});
        return 0;
    }
    eashapes::initVideoWindow(app, window, width, height, bits, passedOn, passedOn2, passedOn3);
    return window;
}

/* 0x508da0: updatevideowindow: the window (eax, or the screen's) given a new row table
 * when its row size (edx) changed, ebx its bits, and its clip kept inside it. */
u32 frontend::eamisc::videoWindowUpdate(App* app, u32 window, u32 rowBytes, u32 bits)
{
    Arena g(app);
    constexpr u32 kWidth = 0x04, kHeight = 0x08, kClipLeft = 0x0c, kClipTop = 0x10, kClipRight = 0x14, kClipBottom = 0x18;
    constexpr u32 kBits = 0x20, kRowBytes = 0x28, kRows = 0x2c;
    if (window == 0)
        window = 0x564ff4;
    g.setDword(window + kBits, bits);
    if (rowBytes != g.dword(window + kRowBytes))
    {
        const u32 rows = g.dword(window + kRows);
        if (rows != 0)
        {
            eashapes::removeRow(app, rows);
        }
        g.setDword(window + kRowBytes, rowBytes);
        const u32 made = eashapes::makeRow(app, 0u, rowBytes, 0u, g.dword(window + kHeight));
        g.setDword(window + kRows, made);
        if (made == 0)
            failAt(g, kWindowFile, 0x54f63c, 0x5e, { 0x54f650, g.dword(window + kWidth), g.dword(window + kHeight) });
    }
    if (s32(g.dword(window + kWidth)) < s32(g.dword(window + kClipLeft)))
        g.setDword(window + kClipLeft, g.dword(window + kWidth));
    if (s32(g.dword(window + kHeight)) < s32(g.dword(window + kClipTop)))
        g.setDword(window + kClipTop, g.dword(window + kHeight));
    const u32 right = g.dword(window + kClipRight);
    if (s32(right) > s32(g.dword(window + kWidth)))
        g.setDword(window + kClipRight, g.dword(window + kWidth));
    else if (s32(right) < s32(g.dword(window + kClipLeft)))
        g.setDword(window + kClipRight, g.dword(window + kClipLeft));
    const u32 bottom = g.dword(window + kClipBottom);
    if (s32(bottom) > s32(g.dword(window + kHeight)))
        g.setDword(window + kClipBottom, g.dword(window + kHeight));
    else if (s32(bottom) < s32(g.dword(window + kClipTop)))
        g.setDword(window + kClipBottom, g.dword(window + kClipTop));
    return bottom;
}

/* 0x508e70: a window's (eax) row tables freed, and its record unless it is a fixed one. */
u32 frontend::eamisc::videoWindowFree(App* app, u32 window)
{
    Arena g(app);
    u32 result = window;
    const u32 rows = g.dword(window + 0x2c);
    if (rows != 0)
    {
        result = eashapes::removeRow(app, rows);
        g.setDword(window + 0x2c, 0);
    }
    const u32 otherRows = g.dword(window + 0x30);
    if (otherRows != 0)
    {
        result = eashapes::removeRow(app, otherRows);
        g.setDword(window + 0x30, 0);
    }
    if (window == kWindowOne || window == kWindowTwo)
        return result;
    return ea::purgeBlock(app, window);
}

/* ---------------------------------------------------------------------------
 * Fonts
 * ------------------------------------------------------------------------- */

namespace
{
constexpr u32 kFontRowCount = 0x20, kFontVersion = 0x28, kFontGlyphs = 0x30, kFontScaleX = 0xc0, kFontScaleY = 0xc4, kFontScale = 0xc8;
constexpr u32 kFontStyle = 0xcc, kFontDirty = 0xbc;
constexpr u32 kFloatToFixed = 0x551ee8;
constexpr double kFixedToFloat = 1.52587890625e-05;  // [0x551ee0]

double doubleAt(Arena& g, u32 address)
{
    return g.app()->getMemory<double>(address);
}
}

/* 0x5199b0: the glyph of a character (eax) found by halves in a table of records (edx)
 * sorted by it: ebx of them, ecx bytes each; 0 when it has none. */
u32 frontend::eamisc::fontFindGlyph(App* app, u32 character, u32 table, u32 count, u32 size)
{
    Arena g(app);
    u32 left = count;
    while (left != 0)
    {
        const u32 probe = table + u32(s32(left) >> 1) * size;
        const u32 difference = character - g.word(probe);
        if (difference == 0)
            return probe;
        if (s32(difference) > 0)
        {
            --left;
            table = probe + size;
        }
        left = u32(s32(left) >> 1);
    }
    return 0;
}

/* 0x519a50: FONT_getcharacter: the glyph of a character (edx) in a font (eax): 11 bytes a
 * record, straight at its place for a font in order, or found. */
u32 frontend::eamisc::fontGlyph(App* app, u32 font, u32 character)
{
    Arena g(app);
    constexpr u32 kRecord = 11, kFirstCharacter = 0x20, kOldestVersion = 0x64;
    const u32 glyphs = g.dword(font + kFontGlyphs);
    if (s32(g.dword(font + kFontVersion)) < s32(kOldestVersion))
        failAt(g, 0x5507ac, 0x5507bc, 0x160, { 0x5507d0 });
    const u32 place = glyphs + (character - kFirstCharacter) * kRecord;
    if (g.word(place) == character)
        return place;
    return fontFindGlyph(app, character, glyphs, g.dword(font + kFontRowCount), kRecord);
}

/* 0x519ea0: how many bits a pixel a shape's type (the byte at eax) gives a font's glyph:
 * 1 for the one-bit types, 4 for all else. */
u32 frontend::eamisc::fontBitsPerPixel(App* app, u32 shape)
{
    Arena g(app);
    const u32 type = g.dword(shape) & 0xff;
    return type == 0x01 || type == 0x44 || type == 0x56 || type == 0x60 || type == 0x79 ? 1 : 4;
}

/* 0x519f10: FONT_create: a font's record for a .FNT in memory (eax): 0 without memory. */
u32 frontend::eamisc::fontCreate(App* app, u32 data)
{
    Arena g(app);
    constexpr u32 kRecordSize = 0xe0;
    constexpr u32 kSignature = 0x464e5400;  // FNT, its version byte left out
    const u32 shape = g.dword(data + 0x1c) + data;
    const u32 font = driverAllocate(g, kRecordSize);
    if (font == 0)
        return 0;
    const u32 first = g.dword(data);
    const u32 signature = ((first >> 24) | ((first >> 8) & 0xff00) | ((first << 8) & 0xff0000) | (first << 24)) & 0xffffff00;
    if (signature != kSignature)
        failAt(g, 0x550840, 0x550850, 0x6d, { 0x55085c, data });
    crt::memset(g.app(), font, 0, kRecordSize);
    const auto signedByte = [&](u32 address) { return u32(s32(std::int8_t(g.byte(address)))); };
    g.setDword(font + kFontVersion, 0x64);
    g.setDword(font + 0x04, signedByte(data + 0x10));
    g.setDword(font + 0x08, signedByte(data + 0x11));
    g.setDword(font + 0x10, signedByte(data + 0x12));
    g.setDword(font + 0x14, signedByte(data + 0x13));
    g.setDword(font + 0x18, signedByte(data + 0x13) + signedByte(data + 0x12));
    g.setDword(font + 0x1c, signedByte(data + 0x13) + signedByte(data + 0x12));
    g.setDword(font + 0x48, 0);
    g.setDword(font + kFontRowCount, g.word(data + 0xa));
    g.setDword(font + 0x2c, data);
    g.setDword(font + 0x34, shape);
    g.setDword(font + kFontGlyphs, data + g.dword(data + 0x14));
    const u32 bits = fontBitsPerPixel(app, shape);
    g.setDword(font + 0x0c, bits);
    const u32 shapeRows = u32(s32(g.dword(shape + 2)) >> 16);
    const u32 rowBits = fontBitsPerPixel(app, shape) * shapeRows;
    g.setDword(font + 0x24, u32(s32((rowBits + 7) & 0xfffffff8) >> 3));
    // The font's text reader (appwindow's next character, or its next byte): which one, as in ealibrary's font.
    ealibrary::FontReader draw = ealibrary::FontReader::Words;
    if ((u32(s32(g.dword(data + 0xc)) >> 16) & 3) != 2 && s32(g.dword(font + kFontRowCount)) <= 0xff && g.word(data + 0x20) <= 0xff)
        draw = ealibrary::FontReader::Bytes;
    g.setDword(font + 0x40, u32(draw));
    renderformats::fontSetOrigin(app, font, 0u, 0u);
    fontSetProperty(app, font, 0, 0);
    fontSetProperty(app, font, 5, 0);
    fontSetProperty(app, font, 6, 0);
    fontSetProperty(app, font, 7, 0);
    fontSetProperty(app, font, 0xc, 0xffffffff);
    fontSetProperty(app, font, 8, 0xffffffff);
    fontSetProperty(app, font, 9, 0xffffff);
    fontSetProperty(app, font, 0xa, 0xff000000);
    fontSetProperty(app, font, 0xb, 0xff000000);
    g.setByte(font + kFontDirty, 1);
    const u32 glyph = fontGlyph(app, font, 0x41);
    const u32 capHeight = g.byte(glyph + 3) + signedByte(glyph + 10);
    g.setDword(font + 0x14, g.dword(font + 0x10) - capHeight);
    g.setDword(font + 0x10, capHeight);
    return font;
}

/* 0x5257c0: a font's (eax) property (edx) set to ebx: the scales in 16.16, the spacing
 * they give, the style's bits, colours and the shadow's; property 0 sets the scales to 1. */
u32 frontend::eamisc::fontSetProperty(App* app, u32 font, u32 property, u32 value)
{
    Arena g(app);
    const auto scaled = [&](u32 fixed) -> Float {
        return fp::mul(Float(nfs::s64(nfs::u64(fixed))), Float(kFixedToFloat));
    };
    const auto setBit = [&](std::uint8_t bit) {
        const std::uint8_t style = g.byte(font + kFontStyle);
        g.setByte(font + kFontStyle, value == 1 ? style | bit : style & std::uint8_t(~bit));
    };
    const auto setColour = [&](u32 field) {
        if (value != g.dword(font + field))
        {
            g.setByte(font + kFontDirty, 1);
            g.setDword(font + field, value);
        }
    };
    if (property == 0)
    {
        fontSetProperty(app, font, 1, 0);
        fontSetProperty(app, font, 2, 0x10000);
        value = 0x10000;
        property = 3;
    }
    switch (property)
    {
    case 1:
        g.setFloat(font + kFontScaleX, float(scaled(value)));
        break;
    case 2:
        g.setFloat(font + kFontScaleY, float(scaled(value)));
        break;
    case 3:
        g.setFloat(font + kFontScale, float(scaled(value)));
        break;
    case 4:
    {
        const Float pixels = fp::div(scaled(value), Float(g.floatAt(font + kFontScale)));
        value = u32(fp::toInteger<s32>(pixels));
        g.setDword(font + 0x18, value);
        break;
    }
    case 5: setBit(1); break;
    case 6: setBit(2); break;
    case 7: setBit(4); break;
    case 8: setColour(0x6c); break;
    case 9: setColour(0x70); break;
    case 0xa: setColour(0x74); break;
    case 0xb: setColour(0x78); break;
    case 0xc:
        g.setDword(font + 0x60, value);
        g.setDword(font + 0x64, value);
        g.setDword(font + 0x68, value);
        g.setDword(font + 0x5c, value);
        break;
    case 0xd: g.setDword(font + 0x5c, value); break;
    case 0xe: g.setDword(font + 0x60, value); break;
    case 0xf: g.setDword(font + 0x64, value); break;
    case 0x10: g.setDword(font + 0x68, value); break;
    default: break;
    }
    return value;
}

/* 0x5259d0: a font's (eax) property (edx) read back, as 0x5257c0 sets it; ecx for one
 * it has not.  Nothing in the game calls it. */
u32 frontend::eamisc::fontGetProperty(App* app, u32 font, u32 asked, u32 otherwise)
{
    Arena g(app);
    const u32 property = asked - 1;
    const auto fixed = [&](u32 field) {
        return u32(fp::toInteger<s32>(fp::mul(Float(g.floatAt(font + field)), Float(doubleAt(g, kFloatToFixed)))));
    };
    const auto bit = [&](std::uint8_t mask) -> u32 { return (g.byte(font + kFontStyle) & mask) ? 1 : 0; };
    switch (property)
    {
    case 0: return fixed(kFontScaleX);
    case 1: return fixed(kFontScaleY);
    case 2: return fixed(kFontScale);
    case 3:
    {
        const Float spacing = fp::mul(Float(s32(g.dword(font + 0x18))), Float(g.floatAt(font + kFontScale)));
        return u32(fp::toInteger<s32>(fp::mul(spacing, Float(doubleAt(g, kFloatToFixed)))));
    }
    case 4: return bit(1);
    case 5: return bit(2);
    case 6: return bit(4);
    case 7: return g.dword(font + 0x6c);
    case 8: return g.dword(font + 0x70);
    case 9: return g.dword(font + 0x74);
    case 0xa: return g.dword(font + 0x78);
    case 0xb:
    case 0xc: return g.dword(font + 0x5c);
    case 0xd: return g.dword(font + 0x60);
    case 0xe: return g.dword(font + 0x64);
    case 0xf: return g.dword(font + 0x68);
    default: return otherwise;
    }
}

/* ---------------------------------------------------------------------------
 * Palettes
 * ------------------------------------------------------------------------- */

/* 0x51de60: eax colours of 3 bytes of 6 bits each (edx) to 4 bytes of 8 (ebx), the last
 * colour's alpha 0. */
u32 frontend::eamisc::paletteFrom6Bits(App* app, u32 count, u32 from, u32 to)
{
    Arena g(app);
    u32 result = to;
    const auto widen = [&](u32 at) -> u32 {
        const s32 sum = s32(g.byte(at)) * 0xff + 0x20;
        return u32(sum / 0x3f);
    };
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        g.setByte(to + 3, i == 0xff ? 0 : 0xff);
        g.setByte(to + 2, std::uint8_t(widen(from)));
        g.setByte(to + 1, std::uint8_t(widen(from + 1)));
        result = widen(from + 2);
        g.setByte(to, std::uint8_t(result));
        to += 4;
        from += 3;
    }
    return result;
}

/* 0x51df60: eax colours of 3 bytes (edx) to 4 (ebx), the last colour's alpha 0. */
u32 frontend::eamisc::paletteFrom8Bits(App* app, u32 count, u32 from, u32 to)
{
    Arena g(app);
    u32 result = count;
    for (u32 i = 0; s32(i) < s32(count); ++i)
    {
        g.setByte(to + 3, i == 0xff ? 0 : 0xff);
        g.setByte(to + 2, g.byte(from));
        g.setByte(to + 1, g.byte(from + 1));
        const std::uint8_t last = g.byte(from + 2);
        g.setByte(to, last);
        to += 4;
        from += 3;
        result = to;
    }
    return result;
}

/* ---------------------------------------------------------------------------
 * Watcom's long doubles and the FDIV test
 * ------------------------------------------------------------------------- */

/* 0x52448c: what a long double (eax) is: 0 zero, 1 a number, 2 NaN, 3 infinity, 4 denormal. */
u32 frontend::eamisc::longDoubleKind(App* app, u32 value)
{
    Arena g(app);
    const std::uint16_t exponent = g.word(value + 8) & 0x7fff;
    const u32 fractionLow = g.dword(value), fractionHigh = g.dword(value + 4);
    if (exponent == 0x7fff)
        return fractionHigh == 0x80000000 && fractionLow == 0 ? 3 : 2;
    if (exponent != 0)
        return 1;
    return fractionHigh == 0 && fractionLow == 0 ? 0 : 4;
}

/* 0x51f2a0, the runtime's initializer of priority 3: the start-up test of the Pentium's FDIV
 * bug, which ran only on an x87 of the 80387's or later noted in _real87 (0x5644c1).  The port's
 * runtime notes none (0x4ff5dc): nothing. */
void frontend::eamisc::fdivBugCheck(App*)
{
}

}  // namespace nfs3hp
