#include "native_frontend_draw.h"
#include "native_ea_formats.h"
#include "native_arena.h"
#include "port_text.h"

#include <iterator>
#include <utility>

/* What is left here of the menus' drawing: a slider's value and a two-axis
 * slider's, onto the x87's stack (0x469520, 0x46afd0), and a .qfs loaded by
 * its name (0x4956f0).  The rest is the port's own: the sliders and the
 * other widgets that hold a value port_fields.cpp's, the buttons, lists and
 * the menu items' layout port_buttons.cpp's, the text and the fonts
 * port_text.cpp's, the 2D drawing port_draw2d.cpp's, the menus' shapes
 * port_shapes.cpp's.
 *
 * Each function is a typed core in frontend::draw (native_frontend_draw.h), called as C++. */
namespace nfs3hp
{
namespace frontend
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u32;
using nfs::s32;

// The pointer, on a 640 by 480 screen.
constexpr u32 kPointerX = 0x55e5e4, kPointerY = 0x55e5e8;
// The menus' clock, in ticks.
constexpr u32 kClock = 0x79c1a4;
// The sliders' kinds: their parts' count (a word each, at 0x55a4e0 + 2 * kind),
// their parts' colours and those of a part under the pointer (0xc0 bytes a
// kind, 0x20 a part), their parts' shapes (0x18 bytes a kind, 4 a part).
constexpr u32 kSliderParts = 0x55a4de;
constexpr u32 kPartColours = 0x55a4ec, kHotPartColours = 0x55a96c;
constexpr u32 kPartShapes = 0x678aae;
// The screen's size.
constexpr u32 kScreenWidth = 0x7cdac8, kScreenHeight = 0x7cdacc;
// The renderer's state bits: 2 for a 3D card's alpha.
constexpr u32 kRenderFlags = 0x7a3a58;
// The menus' text in the fonts' quads rather than on the 2D screens (not 0).
constexpr u32 kMenu3d = 0x559234;

nfs::Float loadFloat(nfs::App* app, u32 address)
{
    return nfs::Float(app->getMemory<float>(address));
}

}  // namespace

/* 0x469520: the value of the slider at eax (its thunk leaves it on the x87's stack). */
double draw::sliderStoredValue(App* app, u32 slider)
{
    return loadFloat(app, slider + 0x54);
}

/* 0x46afd0: the value of the slider at eax, end edx's. */
double draw::twoAxisValue(App* app, u32 slider, u32 end)
{
    return loadFloat(app, slider + end * 4 + 0x54);
}

/* 0x4956f0: the .qfs file named `fileName` loaded with the loader's `flags` (the formats'
 * 0x4f2e20): the name copied into a buffer of its own, [0x55e544]'s extension put after it where it
 * has none of its own; the block, or 0. */
nfs::u32 draw::loadQfsFlags(App* app, u32 fileName, u32 flags)
{
    return host::loadQfsFlags(app, arena::text(app, fileName), flags);
}

/* The same of a host string: it is what is copied into the buffer. */
nfs::u32 draw::host::loadQfsFlags(App* app, const char* fileName, u32 flags)
{
    // The name built in a buffer of its own.
    std::string name = fileName;
    std::ptrdiff_t at_ = std::ptrdiff_t(name.size());
    // Back from its end to a '.', ':', '/' or '\\', or its start.
    for (;;)
    {
        at_ -= 1;
        if (at_ <= 0)
            break;
        const char c = name[std::size_t(at_)];
        if (c == '.' || c == ':' || c == '/' || c == '\\')
            break;
    }
    if (at_ < 0 || name[std::size_t(at_)] != '.')
        name += arena::text(app, at(app, 0x55e544));
    return ea::packLoaded(app, name.c_str(), flags);
}

}  // namespace frontend
}  // namespace nfs3hp
