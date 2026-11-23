#include "native_frontend_debugscreen.h"
#include "native_ea_formats.h"
#include "native_ea_support.h"
#include "native_ea_threads.h"
#include "native_game.h"
#include "crt.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_appwindow.h"
#include "native_frontend.h"
#include "native_arena.h"
#include "os_threads.h"
#include <nfs3hp.h>
#include "os_files.h"
#include "os_system.h"

#include <SDL3/SDL.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>

/* What EA's libraries put next to the C runtime in the original's code, decompiled:
 *
 *   TAPI's stubs     the delay-loaded functions of TAPI32.DLL the modem code calls;
 *   drawing          writepixel, the blending putpixel, the 4-bit expansion, shaperowbytes, and
 *                    the debug screen's text, boxes and colours (cmn\monomem.c).
 *
 * The state stays in arena memory. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using nfs::s32;

s32 s(u32 value)
{
    return s32(value);
}

u32 sar(u32 value, unsigned bits)
{
    return u32(s32(value) >> bits);
}

/* The inline memcpy: dwords, then what is left, upwards. */
void copyUp(Arena& arena, u32 to, u32 from, u32 count)
{
    for (u32 i = 0; i < count >> 2; ++i)
        arena.setDword(to + 4 * i, arena.dword(from + 4 * i));
    const u32 done = count & ~u32(3);
    for (u32 i = done; i < count; ++i)
        arena.setByte(to + i, arena.byte(from + i));
}

// EA's library.
constexpr u32 kErrorFile = 0x552190, kErrorFunction = 0x552194, kErrorLine = 0x552198;

// The current window, as the library keeps it.
constexpr u32 kClipLeft = 0x565000, kClipTop = 0x565004, kClipRight = 0x565008, kClipBottom = 0x56500c;
constexpr u32 kWindowDepth = 0x565010, kWindowFlag = 0x565012, kWindowPixels = 0x565014;
constexpr u32 kRowOffsets = 0x565020, kColumnOffsets = 0x565024;
constexpr u32 kScreenWidth = 0x564ff8, kScreenHeight = 0x564ffc;

}

// ---------------------------------------------------------------------------
// Pixels
// ---------------------------------------------------------------------------

/* 0x5236c0: shaperowbytes: a shape's bytes a row, by its type's bits and alignment. */
u32 frontend::debugscreen::shapeRowBytes(App* app, u32 shape)
{
    return host::shapeRowBytes(app, &app->getMemory<std::uint8_t>(shape));
}

/* The same of a shape's header in host memory: its first dword (the type) and the width in the upper
 * half of the dword at +2. */
u32 frontend::debugscreen::host::shapeRowBytes(App* app, const std::uint8_t* shape)
{
    Arena arena(app);
    constexpr u32 kBitsOfType = 0x566d54;
    const auto dword = [&](u32 offset) {
        u32 value;
        std::memcpy(&value, shape + offset, sizeof value);
        return value;
    };
    const u32 type = dword(0) & 0xff;
    if (type == 0x7b)
        return sar(dword(2), 16);
    if ((type & 0x80) != 0)
    {
        arena.setDword(kErrorFile, 0x551b0c);
        arena.setDword(kErrorFunction, 0x551b1c);
        arena.setDword(kErrorLine, 0x35);
        ea::error(app, 0x551b2cu, arena::Words({ type }));
    }
    u32 bits = arena.byte((dword(0) & 0x7f) + kBitsOfType);
    if (bits == 0xf)
        bits = 0x10;
    const u32 rowBits = sar(dword(2), 16) * bits;
    if ((dword(0) & 0xf0) == 0x40)
        return sar((rowBits + 0xf) & 0xfffffff0, 3);
    return sar((rowBits + 7) & 0xfffffff8, 3);
}

namespace
{

/* A channel under a pixel scaled by a 16.16 inverse alpha, rounded on the bit shifted out. */
u32 fixedProduct(u32 value, u32 scale)
{
    const std::int64_t product = std::int64_t(s32(value)) * std::int64_t(s32(scale));
    const u32 low = u32(product);
    const u32 high = u32(std::uint64_t(product) >> 32) << 16;
    return (low >> 16) + high + ((low >> 15) & 1);
}

}

/* 0x523760: a pixel with its alpha: a 16-bit window blended in place at once, any other through
 * readpixel and writepixel. */
void frontend::debugscreen::putPixel(App* app, u32 x, u32 y, u32 colour)
{
    Arena arena(app);
    if (s(x) < s(arena.dword(kClipLeft)) || s(x) >= s(arena.dword(kClipRight)) || s(y) < s(arena.dword(kClipTop))
        || s(y) >= s(arena.dword(kClipBottom)))
        return;
    if (arena.byte(kWindowDepth) == 0x10 && arena.byte(kWindowFlag) == 0)
    {
        const u32 rows = arena.dword(kRowOffsets);
        const u32 at = arena.dword(arena.dword(kColumnOffsets) + x * 4) + arena.dword(rows + y * 4) + arena.dword(kWindowPixels);
        if (colour < 0x10000000)
            return;
        u32 mixed = colour;
        if (colour < 0xfc000000)
        {
            // The pixel's fields spread out and scaled by the inverse alpha, added to the colour.
            const u32 pixel = arena.word(at);
            const u32 spread = ((pixel << 16) & 0xf8000000) + (pixel & 0x1f) + ((pixel & 0x7e0) << 8);
            const std::uint64_t product = std::uint64_t(spread) * ((colour ^ 0xffffffff) >> 24);
            const u32 low = u32(product), high = u32(product >> 32) << 16;
            mixed = colour + high + ((low >> 5) & 0xff) + ((low >> 11) & 0xff00);
        }
        const u32 packed = ((mixed & 0xf80000) >> 8) + ((mixed >> 3) & 0x1f) + ((mixed & 0xfc00) >> 5);
        arena.setWord(at, std::uint16_t(packed));
        return;
    }
    const u32 alpha = colour >> 24;
    if (alpha == 0xff)
    {
        const u32 converted = ealibrary::colourPack(app, colour);
        writePixel(app, x, y, converted);
        return;
    }
    if (alpha == 0)
        return;
    const u32 red = (colour >> 16) & 0xff, green = (colour >> 8) & 0xff, blue = colour & 0xff;
    const u32 scale = 0x10000 - (alpha << 8);
    const u32 under = eashapes::colourToArgb(app, eashapes::readPixel(app, x, y));
    const u32 underAlpha = sar(under, 24) & 0xff, underRed = sar(under, 16) & 0xff;
    const u32 underGreen = sar(under, 8) & 0xff, underBlue = under & 0xff;
    const u32 outAlpha = 0xff - u32(s((0xff - alpha) * (0xff - underAlpha)) / 0xff);
    const auto channel = [&](u32 below, u32 own) {
        const u32 sum = fixedProduct(below, scale) + own;
        return s(sum) <= 0xff ? sum : u32(0xff);
    };
    const u32 outRed = channel(underRed, red);
    const u32 outGreen = channel(underGreen, green);
    const u32 outBlue = channel(underBlue, blue);
    const u32 argb = (outAlpha << 24) | (outRed << 16) | (outGreen << 8) | outBlue;
    const u32 converted = ealibrary::colourPack(app, argb);
    writePixel(app, x, y, converted);
}

/* 0x5239ec: a 4-bit shape's rows through a blending table onto 8-bit pixels: a pixel's nibble is
 * the table's high byte, what is under it the low. */
void frontend::debugscreen::blend4To8(App* app, u32* arguments)
{
    Arena arena(app);
    // Its words: the table, from, to, then the pairs, the rows and the two skips, which it changes.
    u32& pairs = arguments[3];
    u32& rows = arguments[4];
    u32& fromSkip = arguments[5];
    u32& toSkip = arguments[6];
    const u32 table = arguments[0];
    if (s(rows) <= 0)
        return;
    u32 from = arguments[1], to = arguments[2];
    const u32 width = pairs;
    if (s(width) < 1)
        return;
    const bool odd = (width & 1) != 0;
    pairs = width >> 1;
    const auto pixel = [&](u32 source, u32 under) {
        const std::uint8_t p = arena.byte(source);
        const u32 low = (u32(p >> 4) << 8) | arena.byte(under);
        const u32 high = (u32(p & 0xf) << 8) | arena.byte(under + 1);
        return u32(arena.byte(table + low)) | (u32(arena.byte(table + high)) << 8);
    };
    if (odd)
    {
        fromSkip = fromSkip + 1;
        toSkip = toSkip + 2;
    }
    do
    {
        for (u32 count = pairs; count != 0; --count)
        {
            const u32 second = pixel(from + 1, to + 2);
            const u32 first = pixel(from, to);
            arena.setDword(to, (second << 16) | first);
            from += 2;
            to += 4;
        }
        if (odd)
        {
            const u32 last = pixel(from, to);
            arena.setWord(to, std::uint16_t(last));
        }
        from += fromSkip;
        to += toSkip;
        rows = rows - 1;
    } while (rows != 0);
}

/* 0x523b00: writepixel: a colour already in the window's format, at its depth. */
void frontend::debugscreen::writePixel(App* app, u32 x, u32 y, u32 colour)
{
    Arena arena(app);
    if (s(x) < s(arena.dword(kClipLeft)) || s(x) >= s(arena.dword(kClipRight)) || s(y) < s(arena.dword(kClipTop))
        || s(y) >= s(arena.dword(kClipBottom)))
        return;
    const u32 at = arena.dword(arena.dword(kRowOffsets) + y * 4) + arena.dword(arena.dword(kColumnOffsets) + x * 4) + arena.dword(kWindowPixels);
    const std::uint8_t depth = arena.byte(kWindowDepth);
    switch (depth)
    {
    case 0xf:
    case 0x10:
        arena.setWord(at, std::uint16_t(colour));
        return;
    case 0x18:
        arena.setWord(at, std::uint16_t(colour));
        arena.setByte(at + 2, std::uint8_t(colour >> 16));
        return;
    case 0x20:
        arena.setDword(at, colour);
        return;
    case 8:
        arena.setByte(at, std::uint8_t(colour));
        return;
    default:
        break;
    }
    if (depth != 4)
    {
        arena.setDword(kErrorLine, 0x53);
        arena.setDword(kErrorFile, 0x551b68);
        arena.setDword(kErrorFunction, 0x551b78);
        ea::errorLeaves(app, depth, 0x551b84u, arena::Words({ depth }));
    }
    // Four bits a pixel, or what a depth that is none falls through to.
    const u32 where = at;
    if ((x & 1) != 0)
    {
        const std::uint8_t high = std::uint8_t(colour << 4);
        const std::uint8_t merged = (arena.byte(where) & 0xf) | high;
        arena.setByte(where, merged);
        return;
    }
    const std::uint8_t merged = (arena.byte(where) & 0xf0) | std::uint8_t(colour);
    arena.setByte(where, merged);
}

// ---------------------------------------------------------------------------
// The debug screen
// ---------------------------------------------------------------------------

/* 0x52b6c0: a rect's clip, each edge held inside its width and height. */
u32 frontend::debugscreen::setRectClip(App* app, u32 rect, u32 leftAsked, u32 topAsked, u32 rightAsked, u32 bottomAsked)
{
    Arena arena(app);
    const auto held = [](u32 value, u32 most) {
        const u32 positive = s(value) < 0 ? 0 : value;
        return s(positive) > s(most) ? most : positive;
    };
    const u32 wide = arena.dword(rect + 4), high = arena.dword(rect + 8);
    const u32 left = held(leftAsked, wide), right = held(rightAsked, wide);
    const u32 top = held(topAsked, high), bottom = held(bottomAsked, high);
    arena.setDword(rect + 0x14, right);
    arena.setDword(rect + 0x10, top);
    arena.setDword(rect + 0x18, bottom);
    arena.setDword(rect + 0xc, left);
    return rect;
}

/* 0x52b720: a box's outline, its corners in any order, as four filled rects. */
u32 frontend::debugscreen::drawBox(App* app, u32 left, u32 top, u32 right, u32 bottom, u32 colour)
{
    if (s(left) > s(right))
        std::swap(left, right);
    if (s(bottom) < s(top))
        std::swap(top, bottom);
    const u32 wide = right - left + 1;
    const u32 high = bottom - top - 1;
    eashapes::drawFilledRect(app, left, top, wide, 1, colour);
    eashapes::drawFilledRect(app, right, top + 1, 1, high, colour);
    eashapes::drawFilledRect(app, left, top + 1, 1, high, colour);
    return eashapes::drawFilledRect(app, left, bottom, wide, 1, colour);
}

/* 0x52b860: a line of text centred, the pen put back. */
u32 frontend::debugscreen::textCentred(App* app, u32 text, u32 y)
{
    Arena arena(app);
    constexpr u32 kPenX = 0x5671f8, kPenY = 0x5671fc, kWindowWidth = 0x564384;
    const u32 width = ealibrary::textMeasureAll(app, text);
    const u32 room = arena.dword(kWindowWidth) - width;
    const u32 x = u32(s(room) / 2);
    const u32 penX = arena.dword(kPenX), penY = arena.dword(kPenY);
    appfiles::textSetPen(app, x, y);
    const u32 result = ealibrary::textDrawAtPen(app, text);
    arena.setDword(kPenX, penX);
    arena.setDword(kPenY, penY);
    return result;
}

/* 0x52b8b0: a rect's clip to all of it. */
u32 frontend::debugscreen::clipWholeRect(App* app, u32 rect)
{
    Arena arena(app);
    return setRectClip(app, rect, 0, 0, arena.dword(rect + 4), arena.dword(rect + 8));
}

/* 0x52b8d0, 0x52bb20: the memory viewer on the two drivers' tables. */
u32 frontend::debugscreen::viewerOnWindow(App* app)
{
    return eadisplay::memViewerRun(app, false);
}

u32 frontend::debugscreen::viewerOnMono(App* app)
{
    return eadisplay::memViewerRun(app, true);
}

/* 0x52b8e0: the debug window's start: 0x4ead20, then the jump to the text's start. */
u32 frontend::debugscreen::windowStart(App* app)
{
    appfiles::windowApply(app);
    return appwindow::textStart(app);
}

/* 0x52b8f0: and its end. */
u32 frontend::debugscreen::windowEnd(App* app)
{
    return eadisplay::bitmapDrawToScreen(app);
}

/* 0x52b910: the window driver's sizes: 0 and 1 in characters of 8 pixels, 2 and 3 in pixels. */
u32 frontend::debugscreen::windowSize(App* app, u32 which)
{
    Arena arena(app);
    const auto characters = [](u32 pixels) {
        const u32 eighth = sar(s(pixels) < 0 ? pixels + 7 : pixels, 3);
        const u32 sign = sar(eighth, 31);
        return (eighth ^ sign) - sign;
    };
    switch (which)
    {
    case 1: return characters(arena.dword(kScreenHeight)) - 1;
    case 2: return arena.dword(kScreenWidth);
    case 3: return arena.dword(kScreenHeight);
    case 4: return u32(1);
    default: return characters(arena.dword(kScreenWidth));
    }
}

namespace
{

/* The text 0x52b970 makes, made by `print` (vsprintf's or sprintf's, on a buffer as a host pointer). */
template <typename Print>
std::string printed(Print print)
{
    std::string buffer(0x1000, '\0');
    print(buffer.data());
    return buffer.c_str();
}

}  // namespace

/* 0x52b970: a line printed at a character cell: the column, the row, and the format with its words. */
u32 frontend::debugscreen::host::printAtCell(App* app, u32 column, u32 row, u32 format,
                                      const arena::Words& words)
{
    const std::string text = printed([&](char* to) { crt::host::sprintf(app, to, format, words); });
    return frontend::debugscreen::textAt(app, text.c_str(), column << 3, row << 3);
}

/* The same of a host string's format. */
u32 frontend::debugscreen::host::printAtCell(App* app, u32 column, u32 row, const char* format,
                                      const arena::Words& words)
{
    const std::string text = printed([&](char* to) { crt::host::sprintfText(app, to, format, words); });
    return frontend::debugscreen::textAt(app, text.c_str(), column << 3, row << 3);
}

/* 0x52b9d0: the driver's hook that does nothing -- eax as it was; 0 back to a caller as C++. */
u32 frontend::debugscreen::nothing52b9d0(App* app)
{
    (void)app;
    return 0;
}

/* 0x52b9e0: a shape drawn on black. */
u32 frontend::debugscreen::blitOnBlack(App* app, u32 shape, u32 x, u32 y)
{
    const u32 black = ealibrary::colourPack(app, 0xff000000);
    ealibrary::drawClearClip(app, black);
    return appfiles::blitDispatchAt(app, shape, x, y);
}

/* 0x52ba00: the text's colours by the debug screen's numbers. */
void frontend::debugscreen::setTextColours(App* app, u32 ink, u32 paper)
{
    const u32 inkColour = debugColour(app, ink);
    const u32 paperColour = debugColour(app, paper);
    ealibrary::fontSetColours(app, inkColour, paperColour);
}

/* 0x52ba70: a debug-screen colour, one of the CGA's by its number, in the window's format. */
u32 frontend::debugscreen::debugColour(App* app, u32 colour)
{
    static constexpr u32 kColours[19] = {
        0xff00aaaa, 0xff000000, 0xffffffff, 0xff0000aa, 0xff000000, 0xffffffff, 0xff00aaaa, 0xffffffff, 0xff000000, 0xffaa0000,
        0xffffffff, 0xffaa0000, 0xffffff50, 0xffffffff, 0xff0000aa, 0xffaa0000, 0xffffffff, 0xffffffff, 0xffaa0000,
    };
    return ealibrary::colourPack(app, colour > 0x12 ? 0xff00aaaa : kColours[colour]);
}

namespace
{

/* 0x52bac0's body: a key waited for, its letter in capitals. */
u32 keyWaitedFor(Arena& arena)
{
    frontend::ealibrary::keySetHookFlag(arena.app(), 1);
    u32 key;
    do
        key = ea::waitKey(arena.app());
    while (key == 0);
    return s(key) >= 0x61 && s(key) <= 0x7a ? key - 0x20 : key;
}

}

u32 frontend::debugscreen::windowWaitKey(App* app)
{
    Arena arena(app);
    return keyWaitedFor(arena);
}

/* 0x52baf0: a filled box in character cells, in a debug colour. */
u32 frontend::debugscreen::fillCells(App* app, u32 left, u32 top, u32 wide, u32 high, u32 colour)
{
    const u32 shown = debugColour(app, colour);
    return eashapes::drawFilledRect(app, left << 3, top << 3, wide << 3, high << 3, shown);
}

/* 0x52bb50: the mono driver's sizes. */
u32 frontend::debugscreen::monoSize(App* app, u32 which)
{
    Arena arena(app);
    switch (which)
    {
    case 1: return u32(0x18);
    case 2: return arena.dword(kScreenWidth);
    case 3: return arena.dword(kScreenHeight);
    case 4: return u32(0);
    default: return u32(0x50);
    }
}

/* 0x52bb80: the mono screen cleared, by 0x4e0ca0, which the code jumps to. */
void frontend::debugscreen::monoClearJump(App* app)
{
    ea::monoCleared(app);
}

/* 0x52bb90: a shape centred on the cleared screen, on black. */
u32 frontend::debugscreen::showCentred(App* app, u32 shape)
{
    Arena arena(app);
    appfiles::windowApply(app);
    appwindow::textStart(app);
    const u32 shapeWide = sar(arena.dword(shape + 2), 16);
    const u32 roomX = monoSize(app, 2);
    const u32 shapeHigh = sar(arena.dword(shape + 4), 16);
    const u32 roomY = monoSize(app, 3);
    const u32 x = sar(roomX - shapeWide, 1), y = sar(roomY - shapeHigh, 1);
    const u32 black = ealibrary::colourPack(app, 0xff000000);
    ealibrary::drawClearClip(app, black);
    ea::monoCleared(app);
    appfiles::blitDispatchAt(app, shape, x, y);
    return eadisplay::bitmapDrawToScreen(app);
}

/* 0x52bbf0: the mono screen's attribute, from a debug colour. */
u32 frontend::debugscreen::monoAttribute(App* app, u32 colour)
{
    // 0x52bd00 called as C++, what it gives back in eax on to the jump to 0x4e0d50.
    const u32 attribute = monoAttributeOf(app, colour);
    return ea::monoAttributeSet(app, attribute);
}

/* 0x52bd00: a debug colour's mono attribute. */
u32 frontend::debugscreen::monoAttributeOf(App* app, u32 colour)
{
    static constexpr std::uint8_t kBright[19] = { 0, 0, 0, 1, 0, 1, 1, 1, 0, 0, 1, 1, 0, 1, 1, 1, 1, 1, 0 };
    return colour <= 0x12 && kBright[colour] != 0 ? 0x70 : 7;
}

/* 0x52bd20: the mono driver's key: as the window's. */
u32 frontend::debugscreen::monoWaitKey(App* app)
{
    Arena arena(app);
    return keyWaitedFor(arena);
}

/* 0x52bd50: a box of spaces on the mono screen. */
void frontend::debugscreen::monoFill(App* app, u32 left, u32 top, u32 wide, u32 high, u32 colour)
{
    Arena arena(app);
    constexpr u32 kSpace = 0x5520b4;
    const u32 bottom = high + top;
    monoAttribute(app, colour);
    u32 row = top;
    if (s(bottom) > s(row))
    {
        const u32 count = wide;
        do
        {
            if (s(wide) > 0)
            {
                const u32 right = left + count;
                u32 column = left;
                do
                {
                    ea::monoPrintedAt(app, column, row, kSpace, arena::Words({}));
                    ++column;
                } while (s(column) < s(right));
            }
            ++row;
        } while (s(row) < s(bottom));
    }
}

// ---------------------------------------------------------------------------
// The debug screen's text and the window's clip
// ---------------------------------------------------------------------------

/* 0x52e4e0: a line of text at a position. */
u32 frontend::debugscreen::textAt(App* app, const char* text, u32 x, u32 y)
{
    appfiles::textSetPen(app, x, y);
    return eamisc::textBackgroundBox(app, text);
}

/* 0x52ee00: the window's clip, held inside the screen. */
u32 frontend::debugscreen::setClip(App* app, u32 leftAsked, u32 topAsked, u32 rightAsked, u32 bottomAsked)
{
    Arena arena(app);
    const auto held = [](u32 value, u32 most) {
        const u32 positive = s(value) < 0 ? 0 : value;
        return s(positive) > s(most) ? most : positive;
    };
    const u32 wide = arena.dword(kScreenWidth), high = arena.dword(kScreenHeight);
    const u32 left = held(leftAsked, wide), right = held(rightAsked, wide);
    const u32 top = held(topAsked, high), bottom = held(bottomAsked, high);
    arena.setDword(kClipRight, right);
    arena.setDword(kClipTop, top);
    arena.setDword(kClipBottom, bottom);
    arena.setDword(kClipLeft, left);
    return left;
}

// ---------------------------------------------------------------------------
// TAPI32.DLL, loaded when the modem code first asks
// ---------------------------------------------------------------------------

namespace
{

constexpr u32 kLineUnavailable = 0x80000049;  // LINEERR_OPERATIONUNAVAIL

/* A stub of TAPI's: the function looked for the first time.  The port has no TAPI32.DLL,
 * so tapiFind finds none and the slot is set to -1: the call fails, the line unavailable. */
template <std::size_t Count>
u32 tapiStub(nfs::App* app, u32 slot, u32 name, const std::array<u32, Count>& words)
{
    Arena arena(app);
    if (arena.dword(slot) == 0)
    {
        const u32 failed = frontend::debugscreen::tapiFind(app, name, slot);
        if (failed != 0)
        {
            arena.setDword(slot, 0xffffffff);
            return failed;
        }
    }
    // The slot is -1 now: no function of the DLL's is there to call.
    (void)words;
    return kLineUnavailable;
}

}

/* 0x52f318: TAPI32.DLL loaded if it is not, a function looked up into its slot.  The port has no TAPI32.DLL:
 * the load fails (the library's word is -1 from then on) and no function is found. */
u32 frontend::debugscreen::tapiFind(App* app, u32 name, u32 slot)
{
    Arena arena(app);
    constexpr u32 kTapi = 0x56d12c;
    (void)name;
    (void)slot;
    if (arena.dword(kTapi) == 0)
        arena.setDword(kTapi, 0xffffffff);
    return kLineUnavailable;
}

/* 0x52f535: lineAnswer. */
u32 frontend::debugscreen::lineAnswer(App* app, u32 callHandle, u32 userUserInfo, u32 size)
{
    return tapiStub<3>(app, 0x56d14c, 0x56ba50, { callHandle, userUserInfo, size });
}

/* 0x52f661: lineClose. */
u32 frontend::debugscreen::lineClose(App* app, u32 line)
{
    return tapiStub<1>(app, 0x56d15c, 0x56ba98, { line });
}

/* 0x52f969: lineDeallocateCall. */
u32 frontend::debugscreen::lineDeallocateCall(App* app, u32 callHandle)
{
    return tapiStub<1>(app, 0x56d184, 0x56bb68, { callHandle });
}

/* 0x52fb2e: lineDrop. */
u32 frontend::debugscreen::lineDrop(App* app, u32 callHandle, u32 userUserInfo, u32 size)
{
    return tapiStub<3>(app, 0x56d19c, 0x56bbc8, { callHandle, userUserInfo, size });
}

/* 0x530747: lineGetDevCaps. */
u32 frontend::debugscreen::lineGetDevCaps(App* app, u32 lineApp, u32 device, u32 apiVersion, u32 extVersion, u32 caps)
{
    return tapiStub<5>(app, 0x56d238, 0x56bed4, { lineApp, device, apiVersion, extVersion, caps });
}

/* 0x53083d: lineGetDevConfig. */
u32 frontend::debugscreen::lineGetDevConfig(App* app, u32 device, void* config, u32 deviceClass)
{
    (void)config;  // the port has no TAPI: nothing is written to it
    return tapiStub<2>(app, 0x56d244, 0x56bf04, { device, deviceClass });
}

/* 0x530a4e: lineGetID. */
u32 frontend::debugscreen::lineGetID(App* app, u32 line, u32 address, u32 callHandle, u32 select, void* deviceId, u32 deviceClass)
{
    (void)deviceId;  // the port has no TAPI: nothing is written to it
    return tapiStub<5>(app, 0x56d260, 0x56bf7c, { line, address, callHandle, select, deviceClass });
}

/* 0x530b4d: lineGetLineDevStatus. */
u32 frontend::debugscreen::lineGetLineDevStatus(App* app, u32 line, void* status)
{
    (void)status;  // the port has no TAPI: nothing is written to it
    return tapiStub<1>(app, 0x56d26c, 0x56bfa0, { line });
}

/* 0x5310be: lineInitialize. */
u32 frontend::debugscreen::lineInitialize(App* app, u32 lineAppOut, u32 instance, u32 callback, u32 appName, u32 devicesOut)
{
    return tapiStub<5>(app, 0x56d2b8, 0x56c114, { lineAppOut, instance, callback, appName, devicesOut });
}

/* 0x5311c0: lineMakeCall. */
u32 frontend::debugscreen::lineMakeCall(App* app, u32 line, u32 callOut, u32 destination, u32 country, u32 callParams)
{
    return tapiStub<5>(app, 0x56d2c4, 0x56c14c, { line, callOut, destination, country, callParams });
}

/* 0x53138f: lineNegotiateAPIVersion. */
u32 frontend::debugscreen::lineNegotiateAPIVersion(App* app, u32 lineApp, u32 device, u32 lowVersion, u32 highVersion, u32 versionOut, void* extensionId)
{
    (void)extensionId;  // the port has no TAPI: nothing is written to it
    return tapiStub<5>(app, 0x56d2dc, 0x56c1b8, { lineApp, device, lowVersion, highVersion, versionOut });
}

/* 0x531439: lineOpen. */
u32 frontend::debugscreen::lineOpen(App* app, u32 lineApp, u32 device, u32 lineOut, u32 apiVersion, u32 extVersion, u32 callbackInstance, u32 privileges, u32 mediaModes, u32 callParams)
{
    return tapiStub<9>(app, 0x56d2e4, 0x56c1e8, { lineApp, device, lineOut, apiVersion, extVersion, callbackInstance, privileges, mediaModes, callParams });
}

/* 0x531f31: lineSetDevConfig. */
u32 frontend::debugscreen::lineSetDevConfig(App* app, u32 device, const void* config, u32 size, u32 deviceClass)
{
    (void)config;
    return tapiStub<3>(app, 0x56d374, 0x56c4a8, { device, size, deviceClass });
}

/* 0x532162: lineSetStatusMessages. */
u32 frontend::debugscreen::lineSetStatusMessages(App* app, u32 line, u32 lineStates, u32 addressStates)
{
    return tapiStub<3>(app, 0x56d390, 0x56c534, { line, lineStates, addressStates });
}

/* 0x5324d2: lineShutdown. */
u32 frontend::debugscreen::lineShutdown(App* app, u32 lineApp)
{
    return tapiStub<1>(app, 0x56d3bc, 0x56c614, { lineApp });
}

}
