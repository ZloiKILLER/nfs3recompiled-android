#include "os_video.h"

#include <lib/palette.h>
#include <lib/renderer.h>
#include <lib/surface.h>
#include "os_window.h"

#include <lib/window.h>

#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace nfs3hp
{
namespace os
{
namespace video
{

namespace
{

/* A display: the renderer it shows in once it has a window.  The renderer is the port's, held in
 * s_renderers, not the display's: a display let go leaves its surfaces a renderer to draw in. */
struct Display
{
    nfs::Renderer* renderer = nullptr;
};

/* What the game holds, by the number it is handed (1 on, 0 is none; one count for the three kinds,
 * so that a number is one kind's alone) and the renderers the displays show in, all let go when the
 * game ends (shutdown).  Under s_lock. */
std::mutex s_lock;
Handle s_lastHandle = 0;
std::unordered_map<Handle, std::unique_ptr<Display>> s_displays;
std::unordered_map<Handle, std::unique_ptr<nfs::Surface>> s_surfaces;
std::unordered_map<Handle, std::unique_ptr<nfs::Palette>> s_palettes;
std::vector<std::unique_ptr<nfs::Renderer>> s_renderers;

static_assert(sizeof(Colour) == 4, "a palette's colour as the game keeps it");

constexpr Format describe(nfs::u32 bits)
{
    return { 640, 480, std::int32_t(640 * (bits / 8)), bits, bits == 8 ? 0u : 0xf800u, bits == 8 ? 0u : 0x07e0u,
             bits == 8 ? 0u : 0x001fu, 60 };
}

constexpr std::array<Format, 4> kModes = { describe(16), describe(8), describe(16), describe(8) };

/* The bits a pixel of the mode the display is in. */
nfs::u32 s_bits = 16;

template <typename T>
T* object(std::unordered_map<Handle, std::unique_ptr<T>>& table, Handle handle)
{
    const std::lock_guard<std::mutex> guard(s_lock);
    const auto found = table.find(handle);
    return found != table.end() ? found->second.get() : nullptr;
}

nfs::Renderer* rendererOf(Handle display)
{
    Display* const shown = object(s_displays, display);
    return shown != nullptr ? shown->renderer : nullptr;
}

template <typename T>
Handle hold(std::unordered_map<Handle, std::unique_ptr<T>>& table, std::unique_ptr<T> made)
{
    const std::lock_guard<std::mutex> guard(s_lock);
    const Handle handle = ++s_lastHandle;
    table.emplace(handle, std::move(made));
    return handle;
}

Handle surfaceOf(nfs::Renderer* renderer, nfs::u32 buffer)
{
    return hold(s_surfaces, std::unique_ptr<nfs::Surface>(new nfs::Surface(renderer, buffer)));
}

}  // namespace

const std::array<Format, 4>& modes()
{
    return kModes;
}

Format mode()
{
    return describe(s_bits);
}

Handle openDisplay(App* app)
{
    NFS2_USE(app);
    return hold(s_displays, std::unique_ptr<Display>(new Display()));
}

void showIn(App* app, Handle display, Handle window)
{
    Display* const shown = object(s_displays, display);
    nfs::Window* const in = window::get(window);
    if (shown == nullptr || in == nullptr)
        return;
    std::unique_ptr<nfs::Renderer> renderer(new nfs::Renderer(app, in));
    shown->renderer = renderer.get();
    const std::lock_guard<std::mutex> guard(s_lock);
    s_renderers.push_back(std::move(renderer));
}

void setMode(App* app, Handle display, nfs::u32 width, nfs::u32 height, nfs::u32 bits)
{
    NFS2_USE(app);
    s_bits = bits == 8 ? 8 : 16;
    if (nfs::Renderer* const renderer = rendererOf(display))
        renderer->setVideoMode(width, height, bits);
}

Handle makeSurface(App* app, Handle display)
{
    NFS2_USE(app);
    return surfaceOf(rendererOf(display), 0);
}

Handle backBuffer(App* app, Handle surface)
{
    NFS2_USE(app);
    nfs::Surface* const front = object(s_surfaces, surface);
    return surfaceOf(front != nullptr ? front->getRenderer() : nullptr, 1);
}

std::optional<Locked> lock(App* app, Handle surface)
{
    NFS2_USE(app);
    nfs::Surface* const locked = object(s_surfaces, surface);
    if (locked == nullptr)
        return std::nullopt;
    return Locked{ locked->lock(), mode() };
}

void unlock(App* app, Handle surface)
{
    nfs::Surface* const locked = object(s_surfaces, surface);
    if (locked == nullptr)
        return;
    app->unlockContext();
    locked->unlock();
    app->lockContext();
}

Handle makePalette(App* app, Handle display, const Colour* colours)
{
    NFS2_USE(app);
    return hold(s_palettes, std::unique_ptr<nfs::Palette>(new nfs::Palette(rendererOf(display), colours, 256)));
}

void setPalette(App* app, Handle palette, nfs::u32 first, nfs::u32 count, const Colour* colours)
{
    NFS2_USE(app);
    object(s_palettes, palette)->setEntries(colours, first, count);
}

void closeDisplay(Handle display)
{
    std::unique_ptr<Display> gone;
    const std::lock_guard<std::mutex> guard(s_lock);
    const auto found = s_displays.find(display);
    if (found == s_displays.end())
        return;
    gone = std::move(found->second);
    s_displays.erase(found);
}

void closeSurface(Handle surface)
{
    std::unique_ptr<nfs::Surface> gone;
    {
        const std::lock_guard<std::mutex> guard(s_lock);
        const auto found = s_surfaces.find(surface);
        if (found == s_surfaces.end())
            return;
        gone = std::move(found->second);
        s_surfaces.erase(found);
    }
}

void shutdown()
{
    /* The surfaces and palettes, which draw in a renderer, before the renderers. */
    std::lock_guard<std::mutex> guard(s_lock);
    s_surfaces.clear();
    s_palettes.clear();
    s_displays.clear();
    s_renderers.clear();
}

}  // namespace video
}  // namespace os
}  // namespace nfs3hp
