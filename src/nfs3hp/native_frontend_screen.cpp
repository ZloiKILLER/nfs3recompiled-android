#include "native_frontend_screen.h"
#include "game_settings.h"
#include "native_controls_host.h"
#include "native_ea_memory.h"
#include "native_arena.h"
#include "crt.h"
#include "port_shapes.h"
#include "port_text.h"

#include <cstdint>

/* What the menus' screens do around their items: the pointer put where the
 * keys moved the selection, the screens' art loaded.  Each a typed function
 * in frontend::screen (native_frontend_screen.h), eax as the code leaves it.
 * The art's and the memory's functions they call as C++; what they ask of
 * the mouse they ask of the port (controls::di). */
namespace nfs3hp
{
namespace frontend
{

namespace
{

using arena::at;
using arena::put;
using nfs::u32;

constexpr u32 kInRace = 0x559234;          // the menus are a race's pause screens
// The pointer.
constexpr u32 kMouseX = 0x55e5e4, kMouseY = 0x55e5e8;   // where the menus have it, on a 640 by 480 screen
constexpr u32 kMouse = 0x554ee8;           // the mouse's handle, or none
constexpr u32 kPointerLeft = 0x5f38e0, kPointerTop = 0x5f38e4;
constexpr u32 kPointerRight = 0x5f38e8, kPointerBottom = 0x5f38ec;
constexpr u32 kPointerX = 0x5f38f0, kPointerY = 0x5f38f4;
// The screens' art.
constexpr u32 kNoTag = 0x537830;            // ""
constexpr u32 kPauseName = 0x53793c, kMainMultName = 0x537944, kPostGameName = 0x537950;
constexpr u32 kNetworkScreen = 0x555748;    // the screen is MAINMULT's, or a race's pause over the network
constexpr u32 kArtLeft = 0x5f3fc8, kArtTop = 0x5f3fcc;
constexpr u32 kItemLines = 0x5f3fdc, kItemLinesBytes = 0x64;
constexpr u32 kItemText = 0x5f3fd0, kItemTextBytes = 0x384;
constexpr u32 kDetail = 0x7a3a58;           // bit 2: no glow

/* The shapes the screens draw their items with: each its name, where its
 * number goes (a word). */
struct Shape
{
    u32 name;
    u32 to;
};
constexpr Shape kShapes[] = {
    {0x53795c, 0x5556cc},  // netw
    {0x537964, 0x5f4002},  // icon
    {0x53796c, 0x5f3ffe},  // icol
    {0x537974, 0x5f3ff8},  // rlit
    {0x53797c, 0x5f3ff4},  // glit
    {0x537984, 0x5f3ffc},  // ccba
    {0x53798c, 0x5f4000},  // ccya
    {0x537994, 0x5f3ffa},  // badg
};
constexpr Shape kGlows[] = {
    {0x53799c, 0x5f4004},  // gglo
    {0x5379a4, 0x5f3ff6},  // rglo
};

}  // namespace

/* 0x435230: the pointer put at x, y, inside its bounds, what the mouse has
 * buffered taken first.  Its result, which setPointer hands back: `x` without
 * a mouse, else the right bound when `x` is not left of the left one, else
 * GetDeviceData's answer. */
u32 screen::placePointer(App* app, u32 x, u32 y)
{
    u32 result = x;
    u32 events = 0xffffffff;  // INFINITE
    const u32 device = at(app, kMouse);
    if (device != 0)
    {
        // GetDeviceData(the device, 0x10, none, &(INFINITE), 0): the events dropped.
        result = controls::di::device::deviceData(app, device, 0x10, nullptr, &events, 0);
        const u32 left = at(app, kPointerLeft);
        if (nfs::s32(x) < nfs::s32(left))
            put(app, kPointerX, left);
        else
        {
            const u32 right = at(app, kPointerRight);
            result = right;
            put(app, kPointerX, nfs::s32(x) > nfs::s32(right) ? right : x);
        }
        const u32 top = at(app, kPointerTop);
        if (nfs::s32(y) < nfs::s32(top))
            put(app, kPointerY, top);
        else
        {
            const u32 bottom = at(app, kPointerBottom);
            put(app, kPointerY, nfs::s32(y) > nfs::s32(bottom) ? bottom : y);
        }
    }
    return result;
}

/* 0x49bfc0: the menus' pointer to x, y on a 640 by 480 screen, and the mouse's
 * to there on the screen's own in a race's pause screens, where the 3D card
 * draws the menus.  placePointer's result. */
u32 screen::setPointer(App* app, u32 x, u32 y)
{
    u32 pointerX = x, pointerY = y;
    put(app, kMouseY, y);
    put(app, kMouseX, x);
    if (at(app, kInRace) != 0)
    {
        pointerX = u32(port::text::screenX(app, nfs::s32(x)));
        pointerY = u32(port::text::screenY(app, nfs::s32(y)));
    }
    return screen::placePointer(app, pointerX, pointerY);
}

/* 0x440970: the screens' art for the one shown -- whether it is the network
 * game's, the shapes its items are drawn with (on the menus, not a race's
 * pause screens) -- and the items' buffers made anew, cleared.  The value of its last call. */
u32 screen::loadScreenArt(App* app)
{
    put(app, kArtTop, 0x251);
    put(app, kArtLeft, 0x87);
    // 0x44ae00's: the shown screen's name, or none (a plain read of the loop's data: that file is not
    // in the function checks).
    const u32 menu = at(app, 0x559230);
    const u32 name = menu != 0 ? at(app, menu + 0x14) : 0;
    u32 last = name;
    if (at(app, kInRace) != 0)
    {
        if (name != 0)
        {
            last = crt::strcmp(app, name, kPauseName);
            put(app, kNetworkScreen, last == 0 ? 1 : 0);
        }
    }
    else if (name != 0)
    {
        last = crt::strcmp(app, name, kMainMultName);
        if (last == 0)
            put(app, kNetworkScreen, 1);
        last = crt::strcmp(app, name, kPostGameName);
        if (last == 0)
            put(app, kNetworkScreen, last);
    }
    if (at(app, kInRace) == 0)
    {
        // A shape of the menus' art by its name (port_shapes.cpp's).
        auto load = [&](const Shape& shape) {
            const int32_t found = port::shapes::host::shapeNamed(app, arena::text(app, shape.name));
            last = u32(found);
            app->getMemory<nfs::u16>(shape.to) = nfs::u16(last);
        };
        for (const Shape& shape : kShapes)
            load(shape);
        if (!(arena::byte(app, kDetail) & 2))
            for (const Shape& shape : kGlows)
                load(shape);
    }
    // The items' buffers given back and made anew: the memory's (native_ea_memory.cpp's), a tag, the
    // bytes, the class.
    const u32 oldLines = at(app, kItemLines);
    if (oldLines != 0)
    {
        const u32 freed = ea::purgeBlock(app, oldLines);
        last = freed;
    }
    const u32 lines = ea::reserved(app, kNoTag, kItemLinesBytes, 0);
    last = lines;
    put(app, kItemLines, last);
    if (last != 0)
    {
        last = crt::memset(app, last, 0, kItemLinesBytes);
    }
    const u32 oldText = at(app, kItemText);
    if (oldText != 0)
    {
        const u32 freed = ea::purgeBlock(app, oldText);
        last = freed;
    }
    const u32 text = ea::reserved(app, kNoTag, kItemTextBytes, 0);
    last = text;
    put(app, kItemText, last);
    last = crt::memset(app, last, 0, kItemTextBytes);
    if (at(app, kInRace) == 0)
        gameSettings(app).networkLobby = 0;
    return last;
}

}  // namespace frontend
}  // namespace nfs3hp
