#include <SDL3/SDL_main.h>
#include <lib/file.h>
#include <lib/gamepad.h>
#include <lib/memmap.h>
#include <lib/timer.h>
#include <nfs3hp.h>
#include "os_system.h"
#include "os_window.h"
#include <lib/thrashrenderer.h>
#include <lib/renderer.h>
#include "game_settings.h"
#include "image_constants.h"
#include "native_carstate.h"
#include "native_controls_devices.h"
#include "native_controls_pipeline.h"
#include "native_controls_race.h"
#include "native_frontend_glue.h"
#include "native_frontend_menulists.h"
#include "native_frontend_rendercars.h"
#include "native_thrash.h"
#include "port_thrash.h"
#include "screen_shapes.h"
#include "func_log.h"
#include "diag_hooks.h"
#include "replay_trace.h"
#include "arena_map.h"
#include "audio_probe.h"
#include "menu_records.h"
#include "port_lists.h"
#include "port_loop.h"
#include "port_buttons.h"
#include "port_rumble.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef __ANDROID__
#include <SDL3/SDL_system.h>
#include <fcntl.h>
#include <jni.h>
#include <unistd.h>
#endif

using nfs3hp::gameSettings;

namespace nfs3hp
{
// menu_data.cpp: the port's versions of menu files, read in place of the game's.
void installMenuData();
// port_display.cpp: gamma, brightness and contrast on the game's graphics screens.
void installDisplaySliders(nfs::App* app);
// port_connect.cpp: the TCP/IP port and this phone's address on the connection screen.
void installConnectScreen(nfs::App* app);
// port_controls_menu.cpp: Touchscreen and Gamepads on the Controllers screens, Vibration on Force Feedback.
void installControlsButtons(nfs::App* app);

/* The MAD player runs on the game thread. Android's UI thread only requests
 * that its normal cleanup path run at the next frame boundary. */
static std::atomic_bool s_moviePlaying{false};
static std::atomic_bool s_movieSkip{false};

void moviePlaying(bool playing)
{
    s_movieSkip.store(false, std::memory_order_release);
    s_moviePlaying.store(playing, std::memory_order_release);
}

/* NFS_AUTO_REPLAY=1 (tools/replay_run.py): no movies, and from the first menu
 * straight to the last race's replay, once. */
static bool autoReplayAsked()
{
    static const bool on = []() {
        const char* value = SDL_getenv("NFS_AUTO_REPLAY");
        return value && *value && *value != '0';
    }();
    return on;
}

static bool takeAutoReplay()
{
    static bool s_taken = false;
    if (s_taken || !autoReplayAsked())
        return false;
    s_taken = true;
    return true;
}

bool movieSkipRequested()
{
    return autoReplayAsked() || s_movieSkip.load(std::memory_order_acquire);
}

static bool requestMovieSkip()
{
    if (!s_moviePlaying.load(std::memory_order_acquire)) return false;
    s_movieSkip.store(true, std::memory_order_release);
    return true;
}

/* The TCP/IP port a race is hosted and joined on (the port's network port change):
 * NFS_NET_PORT to start with, 9803 as the Modern Patch has it unless the player
 * chose 1030, the original's, and the connection screen moves it from there
 * (port_connect.cpp), as its Network Mode.  Every player of one race needs the same. */
static std::atomic<nfs::u32>& networkPortChosen()
{
    static std::atomic<nfs::u32> port{ []() {
        const char* value = SDL_getenv("NFS_NET_PORT");
        const int chosen = value ? SDL_atoi(value) : 0;
        return nfs::u32(chosen > 0 && chosen < 65536 ? chosen : 9803);
    }() };
    return port;
}

nfs::u32 networkPort()
{
    return networkPortChosen().load(std::memory_order_relaxed);
}

void setNetworkPort(nfs::u32 port)
{
    networkPortChosen().store(port, std::memory_order_relaxed);
}

/* Whether the Network Mode is the Modern Patch's: any port but the original's. */
bool networkModern()
{
    constexpr nfs::u32 kPortOriginal = 1030;
    return networkPort() != kPortOriginal;
}

/* Whether the player is driving.  A race is one call of the game's own -- set
 * up by 0x4a3400, taken down again by 0x4a35d0, each called from one place
 * only -- and both are marked (the port's race state change the first, the
 * native graphics::takeDownRace the second), so this follows it exactly
 * rather than guessing from the screen or from what the car is doing.  Atomic, as
 * s_loadingScreen: the log's watch reads both from its own thread. */
static std::atomic<bool> s_raceRunning{false};
/* The race's loading screen is up: the race is running, but nobody drives it
 * yet, so the touch controls stay hidden (layoutTick). */
static std::atomic<bool> s_loadingScreen{false};

void raceRunning(bool running)
{
    s_raceRunning = running;
    /* A load cut short leaves the race without finishing its setup, and so
     * without the end of the loading screen (loadingScreenFit). */
    if (!running)
    {
        nfs3hp::port::driver::fitFourThree(false);
        s_loadingScreen = false;
    }
}

/* The race taken down: the replay trace closed. */
static void raceDownStep(nfs::App* app)
{
    endReplayTrace(app);
}

/* The loading screen at 4:3 in the middle of a wide screen, as the Modern Patch
 * shows it (the port's loading screen change): from the start of the loading
 * picture, the whole picture black and everything drawn squeezed into the 4:3
 * rectangle in its middle; once the race is loaded, the whole screen again. */
void loadingScreenFit(nfs::App* app, bool on)
{
    if (on)
        nfs3hp::port::driver::clearPicture(app);
    nfs3hp::port::driver::fitFourThree(on);
    s_loadingScreen = on;
}

bool loadingScreenUp()
{
    return s_loadingScreen;
}

/* The NFS emblem of a dialog box over a race -- the pause menu's "Quit to:" and
 * the like (the port's widescreen change, around its draw in 0x4438d0).  The
 * game lays the box out for 640x480 and stretches it over the whole picture,
 * which the box and its buttons bear; the round emblem comes out an oval.  So
 * for its one draw each triangle narrows by the 4:3 factor towards its own left
 * edge, and the emblem is round again where it stands, at the box's corner --
 * the box as the game stretches it, as the Modern Patch has it. */
void dialogEmblem(bool drawing)
{
    nfs3hp::port::driver::squeezeToLeft(drawing);
}

bool raceIsRunning()
{
    return s_raceRunning;
}

/* From the race's end until its replay is saved, frames being drawn in between:
 * the settings at the replay's head are still the race's (controlsTick). */
static std::atomic<bool> s_raceEnding{false};

void raceEnding(bool ending)
{
    s_raceEnding = ending;
}

/* The depth a Screen Size entry reads (the port's full colour change): the mode
 * table's 16 is what the game keeps, but a race is drawn in full colour and,
 * with the game's 32-bit textures taken, in full colour throughout. */
nfs::u32 shownDepth(nfs::u32 depth)
{
    return depth == 16 ? 32 : depth;
}

/* View Distance at Full: the player's choice in the Graphics menu, [0x6fbc28],
 * Full to Close as 0 to 3.  At Full the game already draws the track at full
 * detail out to its far distance; the port's track detail change has the ones below
 * take that distance to 500 wherever the game held it shorter, and past it. */
static bool viewDistanceFull(nfs::App* app)
{
    return gameSettings(app).viewDistance == 0;
}

/* Which table of multipliers 0x41d620 scales the distances by: 0x41a8bc, whose
 * widest row leaves the far distance whole, or 0x41a8b0, whose widest row keeps
 * three quarters of it.  `reduced` is the game's own choice, [0x6fd4c8]; at Full
 * the distance is whole. */
nfs::u32 viewDistanceReduced(nfs::App* app, nfs::u32 reduced)
{
    return viewDistanceFull(app) ? 0u : reduced;
}

/* How far View Distance Full reaches, in 16.16: past the game's 500 (and the
 * Modern Patch's), because a wide screen shows more of the track at its sides,
 * where the blocks coming into view were out of a 4:3 picture.  The track's
 * own lists of the blocks seen from each still bound it (2026-10-22: 600 on
 * trial, better; 800 no better than 600 until the track lists grew
 * (native_loading.cpp, extendNeighbours, which reaches as far); with them 700). */
constexpr nfs::u32 kFullFarDistance = nfs::u32(700) << 16;

/* The far distance of each split-screen view, in 16.16: the game's 440, or at
 * Full the reach a single view has. */
nfs::u32 splitFarDistance(nfs::App* app, nfs::u32 distance)
{
    return viewDistanceFull(app) ? kFullFarDistance : distance;
}

/* A view's 500 -- the main view's far distance, the cull distance of the main
 * and split views -- in 16.16, or at Full kFullFarDistance. */
nfs::u32 fullFarDistance(nfs::App* app, nfs::u32 distance)
{
    return viewDistanceFull(app) ? kFullFarDistance : distance;
}

/* The rear-view mirror at the main view's distances.  A single-screen race has
 * two views (0x41d960): the main one from 0x41df10's first template, the
 * mirror from its fourth -- polygons culled beyond 150, the far distance 100,
 * the track's detailed model only to 40 and its middle one to 80, six blocks
 * of track -- so the mirror showed little behind the car, and the low model's
 * holes.  0x41d620 works out the main view's distances from View Distance;
 * here, before it turns them into floats for every view, the mirror takes the
 * main view's whole set, +0x20 to +0x4c of its 84-byte record (the camera's
 * own record at +0x1c stays).  Split screen has no mirror and is left alone. */
void mirrorFollowsMain(nfs::App* app)
{
    if (gameSettings(app).playMode == 1 || app->getMemory<nfs::u32>(0x5dd0dc) != 2)
        return;
    const nfs::u32 mainView = 0x5dd0e0;
    const nfs::u32 mirror = mainView + 0x54;
    for (nfs::u32 at = 0x20; at < 0x50; at += 4)
        app->getMemory<nfs::u32>(mirror + at) = app->getMemory<nfs::u32>(mainView + at);
}

/* A view pass's kind ([0x7a3d14], 1 for the mirror) where the game asks it to
 * leave something out of the mirror: the main view's 0, the mirror drawn in
 * full (the port's mirror detail change). */
nfs::u32 mirrorAsMain(nfs::u32 kind)
{
    return kind == 1 ? 0 : kind;
}

/* Wheel spin, per car.  The game turns a car's wheels by the frames elapsed
 * since one stamp shared by every car and every view (0x55fe28), written as
 * each view pass ends, so a car first drawn in a later pass of the same frame
 * -- the second split-screen view, the rear-view mirror -- saw no time pass and
 * its wheels stood still.  the port's car detail change routes the three reads of
 * that stamp here: 0x4b9140 and 0x4b9280 for the two wheel angles, and
 * 0x4b90e0, two ways, for the body.  Each keeps its own stamp per car, so a
 * car still advances once per frame, whichever view draws it first. */
nfs::u32 carWheelStamp(nfs::App* app, nfs::u32 car, nfs::u32 which)
{
    static std::unordered_map<nfs::u32, std::array<nfs::u32, 4>> s_stamps;
    const nfs::u32 frame = app->getMemory<nfs::u32>(0x7d3684);
    auto entry = s_stamps.try_emplace(car);
    nfs::u32& stamp = entry.first->second[which & 3];
    nfs::u32 last = entry.second ? app->getMemory<nfs::u32>(0x55fe28) : stamp;
    /* A stamp from an earlier race -- the frame count starts over and car
     * records are reused -- would freeze the wheels until the count caught up,
     * and one from long ago would spin them through hundreds of turns at once. */
    if (last > frame || frame - last > 4)
        last = frame - 1;
    stamp = frame;
    return last;
}

/* Screen Size and Render Scale: a race in a shape the player picks -- Auto,
 * the screen's own, whatever it is (16:9, 20:9, a tablet's 16:10, a
 * foldable open or shut), or 1:1, 5:4, 4:3, 3:2, 16:10, 16:9, 18:9, 19.5:9,
 * 20:9 or 21:9 -- at the screen's own resolution or 0.75 or 0.50 of it, in
 * place of the game's list of fixed sizes.  At the user's word, 2026-12-16;
 * Auto was Dynamic Fullscreen, which stopped at 1080 lines.  1:1 and 5:4 came
 * the same day, for a foldable's inner screen.
 *
 * Each shape is a mode of the Voodoo2 driver's table, one the race never
 * took (kShapeEntries), listed in the menu alone and in kShapeOrder's order
 * (graphics::screenModesListed).  Its size is the largest of its shape the
 * screen holds, times the Render Scale, never narrower than 1:1: a shape
 * narrower than the screen stands between bars at its sides, a wider one
 * between bars above and below, as the presenter puts any picture of a shape
 * not the screen's.  The driver opens each under kResolutionDynamic, the size
 * set just before (screenShapeRefresh).  Nothing of the game's art is redrawn:
 * every camera fits its view to the picture's shape -- on one wider than 4:3
 * more at the sides, on a narrower one the sides of 4:3 and more above and
 * below (widescreenHalfAngle, widescreenVerticalExact) -- and the HUD keeps
 * its proportions (widescreenHudRect).
 *
 * The size is worked out again as each race opens its mode (screenModeNative,
 * 0x4bef50), so a foldable opened or shut between races gets its new shape
 * at the next one; during a race the picture keeps its shape.  The settings
 * keep a mark for the shape and the scale in place of a width
 * (screen_shapes.h), which 0x4bee80 turns back into the mode at start. */
constexpr nfs::u32 kModeTable = 0xa92018;       // voodoo2a's modes, 40 bytes each
constexpr nfs::u32 kModeResolutions = 0xa922e8; // each mode's resolution id

namespace
{

struct ScreenShape
{
    const char* name;
    nfs::u32 across, down;  // 0 for the screen's own
};
constexpr ScreenShape kShapes[] = {
    {"Auto", 0, 0},   {"4:3", 4, 3},   {"3:2", 3, 2},       {"16:10", 16, 10}, {"16:9", 16, 9},
    {"18:9", 18, 9},  {"19.5:9", 39, 18}, {"20:9", 20, 9}, {"21:9", 21, 9}, {"1:1", 1, 1},
    {"5:4", 5, 4},
};
constexpr nfs::u32 kShapeCount = sizeof kShapes / sizeof kShapes[0];
/* The driver's modes the shapes take: those no card of its opened (their
 * available flag 0 in the driver, or a size of no use here: 320x200,
 * 400x256, 640x200, 640x350, 856x480, 512x256, 1280x1200, 1600x1200,
 * 400x300), and for 1:1 and 5:4 640x400 and 960x720, which no race takes
 * any more.  The menus keep 640x480 (1), the movies 320x240 (4); 800x600,
 * 512x384 and 1024x768 stay in the table, unlisted.  A shape's number is
 * what the settings keep (screen_shapes.h), so a new one goes at the end. */
constexpr nfs::u32 kShapeEntries[kShapeCount] = {3, 5, 7, 8, 11, 12, 14, 15, 16, 9, 10};
static_assert(sizeof kShapeEntries / sizeof kShapeEntries[0] == kShapeCount, "a mode for each shape");
/* The shapes in the menu's order: Auto, then from the narrowest. */
constexpr nfs::u32 kShapeOrder[kShapeCount] = {0, 9, 10, 1, 2, 3, 4, 5, 6, 7, 8};

/* Render Scale: a quarter at a time of the screen's own resolution. */
constexpr const char* kScaleNames[] = {"0.50", "0.75", "1.00"};
constexpr nfs::u32 kScaleQuarters[] = {2, 3, 4};
constexpr nfs::u32 kScaleCount = sizeof kScaleQuarters / sizeof kScaleQuarters[0];
constexpr nfs::u32 kFullScale = 2;

nfs::u32 s_renderScale = kFullScale;
nfs::u32 s_shapeWidth[kShapeCount] = {}, s_shapeHeight[kShapeCount] = {};

/* The size of the screen the game is drawn on, in pixels: its window's, or
 * before there is one, the display's. */
bool screenPixels(int& w, int& h)
{
    w = h = 0;
    int count = 0;
    if (SDL_Window** windows = SDL_GetWindows(&count))
    {
        if (count > 0)
            SDL_GetWindowSizeInPixels(windows[0], &w, &h);
        SDL_free(windows);
    }
    if (w <= 0 || h <= 0)
    {
        if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay()))
        {
            w = mode->w;
            h = mode->h;
        }
    }
    return w > 0 && h > 0;
}

/* Shape `shape`'s size at Render Scale `scale` for the screen as it is now,
 * landscape: the largest rectangle of the shape it holds (the screen's own
 * for Auto), never narrower than 1:1, times the scale; the height even, the
 * width a multiple of 8. */
void shapeSize(nfs::u32 shape, nfs::u32 scale, nfs::u32& width, nfs::u32& height)
{
    int w = 0, h = 0;
    if (!screenPixels(w, h))
    {
        w = 1920;
        h = 1080;
    }
    const std::uint64_t across = nfs::u32(SDL_max(w, h)), down = nfs::u32(SDL_min(w, h));
    std::uint64_t wide = kShapes[shape].across != 0 ? kShapes[shape].across : across;
    std::uint64_t high = kShapes[shape].across != 0 ? kShapes[shape].down : down;
    if (wide < high)
        wide = high = 1;
    std::uint64_t fitWidth, fitHeight;
    if (wide * down >= high * across)
    {
        fitWidth = across;
        fitHeight = across * high / wide;
    }
    else
    {
        fitHeight = down;
        fitWidth = down * wide / high;
    }
    const std::uint64_t quarters = kScaleQuarters[scale < kScaleCount ? scale : kFullScale];
    height = nfs::u32(fitHeight * quarters / 4) & ~1u;
    height = SDL_max(height, 240u);
    width = nfs::u32(((fitWidth * quarters / 4 + 4) / 8) * 8);
    width = SDL_max(width, (height + 7) / 8 * 8);
}

/* The shape a driver's mode is, or kShapeCount for none. */
nfs::u32 shapeOfMode(nfs::u32 mode)
{
    for (nfs::u32 i = 0; i < kShapeCount; ++i)
        if (kShapeEntries[i] == mode)
            return i;
    return kShapeCount;
}

/* Shape `shape`'s size put in the driver's table. */
void shapeEntrySized(nfs::App* app, nfs::u32 shape, nfs::u32 width, nfs::u32 height)
{
    s_shapeWidth[shape] = width;
    s_shapeHeight[shape] = height;
    const nfs::u32 mode = kModeTable + kShapeEntries[shape] * 40;
    app->getMemory<nfs::u32>(mode) = width;
    app->getMemory<nfs::u32>(mode + 4) = height;
}

/* The Render Scale list, Shading's and Mipmaps', rows of the menus' lists of the
 * port's own (menu_records.h's ListRow: its name, its lines' numbers to a 0, which may
 * be chosen and their colours -- none --, where its line chosen is kept), their
 * lines' texts after them, in an arena block of the port's own.  Shading's
 * lines are Auto, the port's, and High and Low as the language has them for
 * Special Effects, Mipmaps' its Off, Low and High; the line chosen is the
 * setting itself for both. */
constexpr nfs::u32 kScaleLineFirst = 0x880;  // past every number the game names (port_text.cpp)
constexpr nfs::u32 kAutoLine = kScaleLineFirst + kScaleCount;
constexpr nfs::u16 kHighText = 0xbb, kLowText = 0xb9, kOffText = 0xe5;
nfs::u32 s_listRows = 0, s_scaleChosen = 0, s_scaleTexts[kScaleCount] = {}, s_autoText = 0;

void portListsMade(nfs::App* app)
{
    static nfs::MemMap* const block = new nfs::MemMap(nfs::MemMap::granularity());
    const nfs::u32 at = block->getBlockStart();
    nfs::u32 next = at + 0x40;
    const auto text = [&](const char* s) {
        const nfs::u32 here = next;
        const std::size_t n = std::strlen(s) + 1;
        std::memcpy(&app->getMemory<char>(here), s, n);
        next += nfs::u32((n + 3) & ~std::size_t(3));
        return here;
    };
    const nfs::u32 name = text("renderscale");
    const nfs::u32 lines = next;
    for (nfs::u32 i = 0; i < kScaleCount; ++i)
        app->getMemory<nfs::u16>(lines + i * 2) = nfs::u16(kScaleLineFirst + i);
    app->getMemory<nfs::u16>(lines + kScaleCount * 2) = 0;
    next += (kScaleCount + 1) * 2 + 2;
    s_scaleChosen = next;
    app->getMemory<nfs::u32>(s_scaleChosen) = s_renderScale;
    next += 4;
    for (nfs::u32 i = 0; i < kScaleCount; ++i)
        s_scaleTexts[i] = text(kScaleNames[i]);
    s_autoText = text("Auto");
    const auto threeLines = [&](nfs::u16 first, nfs::u16 second, nfs::u16 third) {
        const nfs::u32 here = next;
        const nfs::u16 numbers[] = {first, second, third, 0};
        for (nfs::u32 i = 0; i < 4; ++i)
            app->getMemory<nfs::u16>(here + i * 2) = numbers[i];
        next += sizeof numbers;
        return here;
    };
    const nfs::u32 shading = text("shading"), shadingLines = threeLines(nfs::u16(kAutoLine), kHighText, kLowText);
    const nfs::u32 mipmaps = text("mipmaps"), mipmapsLines = threeLines(kOffText, kLowText, kHighText);
    s_listRows = at;
    const nfs::u32 rows[] = {name, lines, 0, 0, s_scaleChosen,
                             shading, shadingLines, 0, 0, SETTINGS_ADDRESS(portShading),
                             mipmaps, mipmapsLines, 0, 0, SETTINGS_ADDRESS(portMipmaps),
                             0};  // the rows end
    static_assert(sizeof rows <= 0x40, "the rows' room, before the texts");
    for (nfs::u32 i = 0; i < sizeof rows / sizeof rows[0]; ++i)
        app->getMemory<nfs::u32>(at + i * 4) = rows[i];
}

}  // namespace

bool screenShapeMode(nfs::u32 mode)
{
    return shapeOfMode(mode) < kShapeCount;
}

nfs::u32 screenShapeListed(nfs::u32 place)
{
    return place < kShapeCount ? kShapeEntries[kShapeOrder[place]] : 0;
}

bool screenShapeRefresh(nfs::App* app, nfs::u32 mode)
{
    const nfs::u32 shape = shapeOfMode(mode);
    if (shape >= kShapeCount)
        return false;
    nfs::u32 width, height;
    shapeSize(shape, s_renderScale, width, height);
    nfs3hp::port::driver::setDynamicResolution(width, height);
    if (width == s_shapeWidth[shape] && height == s_shapeHeight[shape])
        return false;
    SDL_Log("[SCREEN] %s at %s: %ux%u -> %ux%u", kShapes[shape].name, kScaleNames[s_renderScale],
            unsigned(s_shapeWidth[shape]), unsigned(s_shapeHeight[shape]), unsigned(width), unsigned(height));
    shapeEntrySized(app, shape, width, height);
    return true;
}

nfs::u32 savedScreenMode(nfs::u32 found, nfs::u32 width)
{
    if (width == kAutoFullMark)
    {
        s_renderScale = kFullScale;
        return kShapeEntries[0];
    }
    if ((width & 0xff00) == kScreenShapeMark)
    {
        const nfs::u32 shape = width & 0xf, scale = (width >> 4) & 0xf;
        s_renderScale = scale < kScaleCount ? scale : kFullScale;
        return kShapeEntries[shape < kShapeCount ? shape : 0];
    }
    return found;
}

nfs::u32 savedScreenModeAtStart(nfs::u32 found, nfs::u32 width)
{
    if (width == kAutoFullMark || (width & 0xff00) == kScreenShapeMark)
        return savedScreenMode(found, width);
    s_renderScale = kFullScale;
    return kShapeEntries[width > 1024 ? 4 : 1];  // 16:9, 4:3
}

nfs::u32 screenWidthKept(nfs::u32 mode, nfs::u32 width)
{
    const nfs::u32 shape = shapeOfMode(mode);
    return shape < kShapeCount ? kScreenShapeMark | (s_renderScale << 4) | shape : width;
}

void renderScaleOffered(nfs::App* app)
{
    if (s_scaleChosen != 0)
        app->getMemory<nfs::u32>(s_scaleChosen) = s_renderScale;
}

void renderScaleTaken(nfs::App* app)
{
    if (s_scaleChosen == 0)
        return;
    const nfs::u32 chosen = app->getMemory<nfs::u32>(s_scaleChosen);
    s_renderScale = chosen < kScaleCount ? chosen : kFullScale;
}

nfs::u32 portListLine(nfs::App* app, nfs::u32 number)
{
    static_cast<void>(app);
    if (number == kAutoLine)
        return s_autoText;
    if (number < kScaleLineFirst || number >= kScaleLineFirst + kScaleCount)
        return 0;
    return s_scaleTexts[number - kScaleLineFirst];
}

nfs::u32 portListRows()
{
    return s_listRows;
}

/* View Angle ([0x6fbc40]) in the Graphics menu: Normal, 0 -- the game's Wide,
 * 90 degrees -- Narrow, 1, 75, and Wide, 2, 105, the Modern Patch's widest
 * (the port's View Angle change). */
constexpr nfs::u32 kViewAngleList = 0x55675c;   // the settings record's (0x556758) list of its choices
constexpr nfs::u16 kNormalText = 0xaf, kNarrowText = 0x113, kWideText = 0x112;

nfs::u32 viewAngleFor(nfs::App* app, nfs::u32 angle)
{
    return gameSettings(app).viewAngle == 2 ? 105u : angle;
}

/* The menu's three choices, a list of text lines ending at a zero, in a arena
 * block of the port's own (the game's list has no room for a third). */
void viewAngleStart(nfs::App* app)
{
    static nfs::MemMap* const block = new nfs::MemMap(nfs::MemMap::granularity());
    const nfs::u32 list = block->getBlockStart();
    const nfs::u16 lines[] = {kNormalText, kNarrowText, kWideText, 0};
    for (nfs::u32 i = 0; i < 4; ++i)
        app->getMemory<nfs::u16>(list + i * 2) = lines[i];
    app->getMemory<nfs::u32>(kViewAngleList) = list;
}

/* The shapes put in the driver's table at start (main), sized for the
 * display at 1.00, Auto's size handed to the driver for the window it opens
 * first; the port's lists made. */
void screenShapesStart(nfs::App* app)
{
    for (nfs::u32 shape = 0; shape < kShapeCount; ++shape)
    {
        nfs::u32 width, height;
        shapeSize(shape, kFullScale, width, height);
        shapeEntrySized(app, shape, width, height);
        const nfs::u32 mode = kModeTable + kShapeEntries[shape] * 40;
        app->getMemory<nfs::u32>(mode + 16) = 1;
        app->getMemory<nfs::u32>(kModeResolutions + kShapeEntries[shape] * 4) =
            nfs3hp::port::driver::kResolutionDynamic;
    }
    nfs3hp::port::driver::setDynamicResolution(s_shapeWidth[0], s_shapeHeight[0]);
    portListsMade(app);
    SDL_Log("[SCREEN] Auto %ux%u", unsigned(s_shapeWidth[0]), unsigned(s_shapeHeight[0]));
}

/* The Graphics menu's line for a mode as 0x448210 has just written it (a
 * list entry: the mode at +0, its line from +0x14 on, 0x100 bytes of room):
 * a shape's by its name. */
void screenShapeLabel(nfs::App* app, nfs::u32 entry)
{
    const nfs::u32 shape = shapeOfMode(app->getMemory<nfs::u32>(entry));
    if (shape >= kShapeCount)
        return;
    char* line = &app->getMemory<char>(entry + 0x14);
    SDL_strlcpy(line, kShapes[shape].name, 0x100);
}

/* Wide Screen in the Graphics menu ([0x6fbc4c]) has a race of one screen drawn
 * between bars: a view less high than the screen ([0x7cdba4] against
 * [0x7cdae4]). */
static bool letterboxed(nfs::App* app)
{
    return raceIsRunning() && gameSettings(app).wideScreen != 0 && gameSettings(app).playMode != 1
           && nfs::s32(app->getMemory<nfs::u32>(0x7cdba4)) < nfs::s32(app->getMemory<nfs::u32>(0x7cdae4));
}

/* A camera's horizontal half field of view, in whole degrees, for the view it
 * draws into (the port's widescreen change, in 0x4dbce0).
 *
 * The projection takes both angles and works a focal length out of each --
 * half the width over the tangent of the horizontal, half the height over the
 * tangent of the vertical (0x4fd2b0, through the game's own sine table).
 * Nothing is distorted only while those two come out equal, which asks that the
 * tangents stand in the ratio of the view's sides.  The game's own rule, the
 * vertical angle being 13/16 of the horizontal one in whole degrees, gives that
 * ratio at a single angle and drifts either side of it: about 1.27 at a
 * horizontal half angle of 30 degrees, 1.35 at 45, 1.52 at 60, where a 4:3
 * screen asks for 1.33.  So the original squeezed its picture at close angles
 * and stretched it at wide ones by a few percent -- little enough to pass on a
 * 4:3 monitor, plain enough to see through the wide cinema cameras of a replay
 * or a finish.
 *
 * The vertical angle stays exactly what the game made it, and the horizontal
 * one becomes the one that view's shape asks for.  On a wide screen that is
 * Hor+ -- the vertical view unchanged, more of the world at the sides -- and on
 * any screen it is the game's proportions put right, at every camera angle,
 * which is what a round wheel wants.  On a view narrower than 4:3 (1:1, 5:4: a
 * foldable's inner screen) it is Vert+ instead: the horizontal angle the view
 * would have at 4:3, so the sides show what they show on 4:3, and the vertical
 * one opened to the view's shape (widescreenVerticalExact), more of the sky and
 * the road.  The view is the rectangle being drawn into ([0x7cdba0]), so split
 * screen's halves each get their own shape. */
float widescreenHalfAngleExact(nfs::App* app, nfs::u32 half, nfs::u32 vertical);

nfs::u32 widescreenHalfAngle(nfs::App* app, nfs::u32 half, nfs::u32 vertical)
{
    const float across = widescreenHalfAngleExact(app, half, vertical);
    const nfs::s32 rounded = nfs::s32(SDL_lround(double(across)));
    return rounded > 0 && rounded < 90 ? nfs::u32(rounded) : half;
}

/* The same angle unrounded, for the float projection (0x4bf260), which takes
 * its angles as floats: in whole degrees the two focal lengths came apart by
 * the rounding -- 0.9 percent wider than high at View Angle Normal on a 20:9
 * screen, 1.9 at Wide -- and the picture was stretched across by as much. */
/* The width and height the camera's angles are worked out for, false for none
 * to be had. */
static bool cameraView(nfs::App* app, nfs::s32& width, nfs::s32& height)
{
    /* Outside a race the view rectangle is stale: a race leaves its own there
     * (1920x1080 on a 1080p race) and the menus never set it again, so the
     * Player Car screen, drawn at 640x480, got Hor+ after the first race --
     * even one quit on its loading screen.  There the screen is the view. */
    const nfs::u32 at = raceIsRunning() ? 0x7cdba0 : 0x7cdae0;
    width = nfs::s32(app->getMemory<nfs::u32>(at));
    /* Behind Wide Screen's bars the game projects through the whole screen's
     * height (0x4beb00's rectangle) and draws only into the bars' (0x4beb40's,
     * [0x7cdb98]): the angle is the whole screen's. */
    height = nfs::s32(app->getMemory<nfs::u32>(letterboxed(app) ? 0x7cdae4 : at + 4));
    return width > 0 && height > 0;
}

/* port: whether the view being drawn needs the sky and the fog fitted to its width: at View Distance Full, and at
 * any distance on a view wider than 4:3, whose sides the game's own sky and flat fog do not reach.  The 16 is the
 * most that rounding adds, the width to a multiple of 8 and the height to an even number (shapeSize): 4:3 stays
 * 4:3. */
bool wideCorrections(nfs::App* app)
{
    nfs::s32 width, height;
    return gameSettings(app).viewDistance == 0
           || (cameraView(app, width, height) && std::int64_t(width) * 3 > std::int64_t(height) * 4 + 16);
}

/* The tangent of the game's vertical half angle `down`, in degrees, times `over` and divided
 * by `under`, as an angle in degrees. */
static double angleWidened(nfs::s32 down, double over, double under)
{
    return SDL_atan(SDL_tan(double(down) * SDL_PI_D / 180.0) * over / under) * 180.0 / SDL_PI_D;
}

float widescreenHalfAngleExact(nfs::App* app, nfs::u32 half, nfs::u32 vertical)
{
    nfs::s32 width, height;
    const nfs::s32 down = nfs::s32(vertical);
    if (!cameraView(app, width, height) || down <= 0 || down >= 90 || nfs::s32(half) <= 0 || half >= 90)
        return float(half);
    // Vert+ on a view narrower than 4:3: the sides of 4:3.
    const bool narrow = std::int64_t(width) * 3 < std::int64_t(height) * 4;
    const double across = narrow ? angleWidened(down, 4.0, 3.0) : angleWidened(down, double(width), double(height));
    return across > 0.5 && across < 89.5 ? float(across) : float(half);
}

/* The vertical half angle for the game's `vertical` (widescreenHalfAngle's Vert+): on a view
 * narrower than 4:3 the one its shape asks for beside the 4:3 horizontal angle, anywhere else
 * `vertical` itself. */
float widescreenVerticalExact(nfs::App* app, nfs::u32 half, nfs::u32 vertical)
{
    nfs::s32 width, height;
    const nfs::s32 down = nfs::s32(vertical);
    if (!cameraView(app, width, height) || down <= 0 || down >= 90 || nfs::s32(half) <= 0 || half >= 90
        || std::int64_t(width) * 3 >= std::int64_t(height) * 4)
        return float(down);
    const double opened = angleWidened(down, 4.0 * double(height), 3.0 * double(width));
    return opened > 0.5 && opened < 89.5 ? float(opened) : float(down);
}

nfs::u32 widescreenVertical(nfs::App* app, nfs::u32 half, nfs::u32 vertical)
{
    const nfs::s32 rounded = nfs::s32(SDL_lround(double(widescreenVerticalExact(app, half, vertical))));
    return rounded > 0 && rounded < 90 ? nfs::u32(rounded) : vertical;
}

/* Wide Screen's view height (the port's widescreen change, in 0x4be5e0): the
 * game's half of the width -- a 2:1 view -- on a screen narrower than 2:1, where
 * that leaves bars above and below; on a wider one, where 2:1 was taller than
 * the screen, kLetterbox's -- 2.76:1, Ultra Panavision's. */
constexpr double kLetterbox = 2.76;

nfs::u32 letterboxHeight(nfs::u32 width, nfs::u32 height, nfs::u32 half)
{
    if (nfs::s32(width) <= 0 || nfs::s32(height) <= 0 || width < height * 2)
        return half;
    return nfs::u32(SDL_min(nfs::s32(height), nfs::s32(SDL_lround(double(width) / kLetterbox))));
}

/* The half width a zoomed camera's x scale is made of (the port's widescreen change,
 * in 0x4dbde0).  The replay's and the finish's television cameras set their
 * projection from their zoom rather than an angle: x scale half the view's width
 * times the zoom, y scale half its height times the zoom and times 1.34834
 * ([0x54972c]), the game's 4:3.  Those agree on a 4:3 view; on a 16:9 one the y
 * scale is a quarter short and the cars come out squashed.  On a view wider than
 * 4:3 the x scale takes the y scale's size, half the height times 1.34834, so
 * pixels are square again, the vertical view is the game's and more of the
 * world shows at the sides.  Only an active race gets Hor+; a 4:3 race keeps
 * the game's half width.  (The Player Car screen does not come through here, as
 * a log showed: it takes the angle projection, see widescreenHalfAngle.) */
float zoomHalfWidth(nfs::App* app)
{
    const float halfWidth = app->getMemory<float>(0x5600ac);
    const float halfHeight = app->getMemory<float>(0x5600b0);
    if (!raceIsRunning() || !(halfWidth * 3.0f > halfHeight * 4.0f))
        return halfWidth;
    return float(double(halfHeight) * app->getMemory<double>(0x54972c));
}

/* The half height the zoom's y scale is made of: on a view narrower than 4:3 the height that
 * half width has on 4:3, so the sides show what 4:3 shows, pixels are as square as they are on
 * 4:3 and more of the world shows above and below (Vert+, as widescreenHalfAngle); else the
 * view's own. */
float zoomHalfHeight(nfs::App* app)
{
    const float halfWidth = app->getMemory<float>(0x5600ac);
    const float halfHeight = app->getMemory<float>(0x5600b0);
    if (!raceIsRunning() || !(halfWidth * 3.0f < halfHeight * 4.0f))
        return halfHeight;
    return halfWidth * 0.75f;
}

/* The rectangle the in-car cabin is drawn in (the port's cabin fit change): field
 * 0 to 3 of x, y, width and height.  The game takes the view's own rectangle
 * ([0x7cdb98]), and the cabin picture and the wheel over it are drawn for 4:3, so
 * on a wider screen they stretched with it.  Here the cabin keeps the view's
 * width and takes the height that width has on a 4:3 screen, centred on the view
 * from top to bottom: the dashboard and the wheel keep their proportions and fill
 * the view from side to side, and what no longer fits runs off the top and the
 * bottom alike, where the game's clip window cuts it -- a little of the roof, a
 * little of the dashboard's lower edge.  Standing on the bottom edge instead, the
 * whole of the extra height went upwards and the wheel rose into the road.
 * Centred, a point halfway down the picture stays halfway down the screen, as
 * on 4:3.  How much taller comes from the screen rather than the view, so a
 * split-screen half, which the game squashes to half height on a 4:3 screen too,
 * keeps that look and loses the same share.  On a screen narrower than 4:3 (1:1,
 * 5:4) it is the other way about: the cabin keeps the view's height and takes the
 * width that height has on 4:3, centred from side to side, and a little of either
 * side runs off the view.  A 4:3 screen keeps the game's own rectangle. */
nfs::u32 cabinRect(nfs::App* app, nfs::u32 field)
{
    const nfs::s32 x = nfs::s32(app->getMemory<nfs::u32>(0x7cdb98));
    const nfs::s32 y = nfs::s32(app->getMemory<nfs::u32>(0x7cdb9c));
    const nfs::s32 width = nfs::s32(app->getMemory<nfs::u32>(0x7cdba0));
    const nfs::s32 height = nfs::s32(app->getMemory<nfs::u32>(0x7cdba4));
    const nfs::u32 screenWidth = app->getMemory<nfs::u32>(0x7cdae0);
    const nfs::u32 screenHeight = app->getMemory<nfs::u32>(0x7cdae4);
    nfs::s32 fitHeight = height, fitWidth = width;
    if (height > 0 && screenHeight && screenWidth * 3 > screenHeight * 4)
        fitHeight = nfs::s32(SDL_lround(double(height) * double(screenWidth) * 3.0 / (double(screenHeight) * 4.0)));
    else if (width > 0 && screenWidth && screenWidth * 3 < screenHeight * 4)
        fitWidth = nfs::s32(SDL_lround(double(width) * double(screenHeight) * 4.0 / (double(screenWidth) * 3.0)));
    switch (field)
    {
    case 0: return nfs::u32(x + (width - fitWidth) / 2);
    case 1: return nfs::u32(y + (height - fitHeight) / 2);
    case 2: return nfs::u32(fitWidth);
    default: return nfs::u32(fitHeight);
    }
}

/* The size the HUD works its sizes out from (the port's HUD scale change).  The
 * game takes them from the screen it draws on -- the frame around each element
 * and its insets, the gap beside it, the text -- as a fraction of its width,
 * which on a 4:3 screen is the same as a fraction of its height.  Any other
 * shape is not, so what those reads get instead is the 4:3 screen that fits in
 * this one: on a wider screen the width that height would have, on a taller one
 * the height that width would have.  A border then stays the thickness it was
 * drawn with and text the size.  Where an element sits is a separate question,
 * answered in widescreenHudRect; these only say how big its parts are. */
nfs::u32 hudReferenceWidth(nfs::App* app)
{
    const nfs::u32 width = app->getMemory<nfs::u32>(0x7cdac8);
    const nfs::u32 height = app->getMemory<nfs::u32>(0x7cdacc);
    if (!height || width * 3 <= height * 4)
        return width;
    return (height * 4) / 3;
}

nfs::u32 hudReferenceHeight(nfs::App* app)
{
    const nfs::u32 width = app->getMemory<nfs::u32>(0x7cdac8);
    const nfs::u32 height = app->getMemory<nfs::u32>(0x7cdacc);
    if (!width || height * 4 <= width * 3)
        return height;
    return (width * 3) / 4;
}

/* How a HUD element is drawn on the screen in use against its layout: whether
 * its left and right edges move or its top and bottom, and by what factor about
 * their centre.  False for an element drawn as laid out -- all of them on a
 * 4:3 screen.  See widescreenHudRect. */
static bool widescreenHudScale(nfs::App* app, nfs::u32 element, bool& across, double& scale)
{
    const nfs::u32 width = app->getMemory<nfs::u32>(0x7cdae0);
    const nfs::u32 height = app->getMemory<nfs::u32>(0x7cdae4);
    if (!height || !width || width * 3 == height * 4)
        return false;
    const bool picture = element == 1 || element == 3 || element == 6 || element == 8 || element == 21;
    if (width * 3 < height * 4)
    {
        /* Narrower than 4:3 (1:1, 5:4): every one of them keeps its width, a
         * fraction of the screen's as laid out, and loses as much height as the
         * screen is taller than 4:3. */
        across = false;
        scale = double(width) * 3.0 / (double(height) * 4.0);
        return picture;
    }
    const double narrow = double(height) * 4.0 / (double(width) * 3.0);
    if (element == 1 || element == 3 || element == 6 || element == 8)
    {
        across = true;
        scale = narrow;
        return true;
    }
    if (element == 21)
    {
        across = false;
        scale = 1.0 / narrow;
        return true;
    }
    return false;
}

/* HUD elements the game draws as pictures keep their shape on a wide screen,
 * or a narrow one (the port's widescreen change, at the end of 0x480910).  The game lays every
 * element out as a fraction of the screen -- the DashHud .POS files, kept in
 * config.dat -- and 0x480910 turns that into pixels by the screen's width and
 * height, so on 16:9 each came out a third wider than it was drawn.  The analog
 * speedometer and tachometer, the tutorial icon and the replay bar (elements 1,
 * 3, 6 and 8 of the 23 a .POS file lists) are narrowed about their centre by as
 * much as the screen is wider than 4:3, and the spike belt indicator (21) is
 * made taller by as much instead: the elements, and the ways, the Modern Patch
 * settled on.  On a screen narrower than 4:3 all five are made lower instead,
 * by as much as the screen is taller (widescreenHudScale).  Everything else
 * keeps its layout, still a fraction of the screen.  The layout itself stays as
 * laid out, so a 4:3 screen finds the HUD as it was;
 * the HUD editor is told the difference (hudLayoutDesigned, hudLayoutsDrawn).
 * `slot` is the element's offset in the table of pixel rectangles at 0x749758:
 * 23 per player, four ints each -- x0, y0, x1, y1.  How much wider is taken from
 * the screen mode itself, not from the size 0x480910 was handed, which in
 * split screen is one player's half. */
void widescreenHudRect(nfs::App* app, nfs::u32 slot)
{
    bool across;
    double scale;
    if (!widescreenHudScale(app, (slot % (23 * 16)) / 16, across, scale))
        return;
    const nfs::u32 rect = 0x749758 + slot;
    const nfs::u32 first = across ? 0 : 4, second = across ? 8 : 12;  // x0 and x1, or y0 and y1
    const double a = double(nfs::s32(app->getMemory<nfs::u32>(rect + first)));
    const double b = double(nfs::s32(app->getMemory<nfs::u32>(rect + second)));
    const double centre = (a + b) / 2.0, half = (b - a) * scale / 2.0;
    app->getMemory<nfs::u32>(rect + first) = nfs::u32(nfs::s32(SDL_lround(centre - half)));
    app->getMemory<nfs::u32>(rect + second) = nfs::u32(nfs::s32(SDL_lround(centre + half)));
}

/* The same change on an element's layout, the fractions of the screen the game
 * keeps it at: four floats, top, left, bottom and right (the port's HUD editor change).
 * By `scale` for as it is drawn, by its inverse for as it is laid out. */
static void scaleHudLayout(nfs::App* app, nfs::u32 rect, bool across, double scale)
{
    const nfs::u32 first = across ? 4 : 0, second = across ? 12 : 8;  // left and right, or top and bottom
    const double a = nfs3hp::placeAt<float>(app, rect + first), b = nfs3hp::placeAt<float>(app, rect + second);
    const double centre = (a + b) / 2.0, half = (b - a) * scale / 2.0;
    nfs3hp::placeAt<float>(app, rect + first) = float(centre - half);
    nfs3hp::placeAt<float>(app, rect + second) = float(centre + half);
}

/* The HUD editor writing an element's place into its layout, from the rectangle
 * it moves -- the one drawn: put back as laid out, or every edit would narrow a
 * gauge that drawing then narrows again.  `rect` is the layout's four floats. */
void hudLayoutDesigned(nfs::App* app, nfs::u32 rect, nfs::u32 element)
{
    bool across;
    double scale;
    if (widescreenHudScale(app, element, across, scale))
        scaleHudLayout(app, rect, across, 1.0 / scale);
}

/* The standings table's rectangle made the panel it is drawn as
 * (the port's HUD editor change, at the end of 0x481c50).  The table's layout is
 * a box half the screen wide and a third high, and 0x481c50 draws the table as
 * a panel only as big as its rows: at the box's left edge, as wide as the widest
 * row ([0x7925c8], or [0x7925cc] for the table's other layout), and from the
 * box's bottom up or its top down, as the table keeps to one or the other -- top
 * and bottom it leaves at [0x724780] and [0x724788] per player.  Nothing else
 * reads the rest of the box, but the HUD editor framed the whole of it and
 * measured every other element against it.  Here the pixel rectangle becomes
 * the panel: the left edge and the edge the panel keeps to do not move, so the
 * table is drawn where it was, and the editor frames what is on the screen.
 * The table is element 13 of the 23 per player at 0x749758, or 20 in its other
 * layout. */
void hudTablePanel(nfs::App* app, nfs::u32 player, bool otherLayout)
{
    const nfs::s32 width = nfs::s32(app->getMemory<nfs::u32>(otherLayout ? 0x7925cc : 0x7925c8));
    const nfs::s32 top = nfs::s32(app->getMemory<nfs::u32>(0x724780 + player * 4));
    const nfs::s32 bottom = nfs::s32(app->getMemory<nfs::u32>(0x724788 + player * 4));
    if (width <= 0 || bottom <= top || player > 1)
        return;
    const nfs::u32 rect = 0x749758 + player * 23 * 16 + (otherLayout ? 20 : 13) * 16;
    const nfs::s32 left = nfs::s32(app->getMemory<nfs::u32>(rect));
    app->getMemory<nfs::u32>(rect + 4) = nfs::u32(top);
    app->getMemory<nfs::u32>(rect + 8) = nfs::u32(left + width);
    app->getMemory<nfs::u32>(rect + 12) = nfs::u32(bottom);
}

/* Buffer swaps so far, counted in onSwap: how old a measurement is. */
static nfs::u32 s_swaps = 0;

/* Where each HUD element really is on the screen, as the HUD editor draws it
 * (the port's HUD editor change, around the call 0x45bcb0 makes to 0x45ab30 for
 * every element, every frame).  An element's layout is a box, and what the game
 * draws in it is often far smaller -- a line of text at one side of it, a panel
 * at one corner -- yet the editor framed the box and measured every other element
 * against it, so an element blinked red over empty space.  What is drawn is
 * measured here instead, from every quad the element queues meanwhile
 * (hudQueueQuad): the game's 2D is queued, text glyph by glyph, and drawn
 * later in the frame, all of it together, so what reaches the driver during an
 * element's turn is somebody else's.  Kept with the element's rectangle at the
 * time, so the same measurement still holds once the element has moved: an
 * element draws the same thing wherever it stands.  An element that queues
 * nothing, or something far bigger than its box -- a strip across the whole
 * screen is not what the player means by the element -- keeps its box, as the
 * game had it. */
struct HudDrawn
{
    nfs::u32  swap = 0;       // s_swaps when measured; 0 is never
    nfs::s32 x0, y0, x1, y1; // what was drawn, pixels
    nfs::s32 left, top, right, bottom;  // the element's rectangle then
};
/* Per view and per element.  The editor names an element by a number, 0 to 45:
 * the first view's 23 and then the second's, which is the second player's of a
 * split screen.  Which of a player's two layouts, the racer's or the cop's, a
 * view shows goes by its car and not by the number (hudLayoutsDrawn). */
static HudDrawn s_hudDrawn[2][23];

static bool hudDrawnFresh(const HudDrawn& drawn)
{
    return drawn.swap && s_swaps - drawn.swap <= 2;
}

/* The quads queued while an element draws: none while nobody measures. */
static bool s_hudMeasuring = false;
static float s_hudX0, s_hudY0, s_hudX1, s_hudY1;

/* One quad into one of the game's 2D queues (the port's HUD editor change, at the
 * start of 0x49bd30): four vertex numbers into the queue's vertices, 32 bytes
 * each from list+0x10, x and y the first two floats. */
void hudQueueQuad(nfs::App* app, nfs::u32 list, nfs::u32 a, nfs::u32 b, nfs::u32 c, nfs::u32 d)
{
    if (!s_hudMeasuring)
        return;
    for (nfs::u32 vertex : { a, b, c, d })
    {
        if (vertex >= 0x1000)
            continue;
        const float x = app->getMemory<float>(list + 0x10 + vertex * 32);
        const float y = app->getMemory<float>(list + 0x10 + vertex * 32 + 4);
        s_hudX0 = SDL_min(s_hudX0, x);
        s_hudY0 = SDL_min(s_hudY0, y);
        s_hudX1 = SDL_max(s_hudX1, x);
        s_hudY1 = SDL_max(s_hudY1, y);
    }
}

void hudEditorDraw(nfs::App* app, nfs::u32 object, bool begin)
{
    if (begin)
    {
        s_hudMeasuring = true;
        s_hudX0 = s_hudY0 = 1e9f;
        s_hudX1 = s_hudY1 = -1e9f;
        return;
    }
    s_hudMeasuring = false;
    const nfs::u32 index = app->getMemory<nfs::u32>(object + 0x3c);
    if (index >= 46)
        return;
    HudDrawn& drawn = s_hudDrawn[index / 23][index % 23];
    const nfs::s32 left = nfs::s16(app->getMemory<nfs::u16>(object + 6));
    const nfs::s32 top = nfs::s16(app->getMemory<nfs::u16>(object + 8));
    const nfs::s32 right = nfs::s32(app->getMemory<nfs::u32>(object + 0x60));
    const nfs::s32 bottom = nfs::s32(app->getMemory<nfs::u32>(object + 0x64));
    const int x0 = int(SDL_floor(s_hudX0)), y0 = int(SDL_floor(s_hudY0));
    const int x1 = int(SDL_ceil(s_hudX1)), y1 = int(SDL_ceil(s_hudY1));
    if (x1 <= x0 || y1 <= y0 || x1 - x0 > 2 * (right - left) + 64 || y1 - y0 > 2 * (bottom - top) + 64)
    {
        drawn.swap = 0;
        return;
    }
    /* Said once for each new shape, not for every step of a drag.  The
     * rectangle the game itself drew the element into is said with it: that is
     * what a line of text is centred between (0x4897f0), and it is the
     * element's layout in pixels (0x480910) as 0x4800a0 leaves it, not the
     * box the editor moves. */
    const nfs::u32 pixels = 0x749758 + index * 16;
    if (!drawn.swap || x0 - left != drawn.x0 - drawn.left || y0 - top != drawn.y0 - drawn.top
        || x1 - right != drawn.x1 - drawn.right || y1 - bottom != drawn.y1 - drawn.bottom)
        SDL_Log("[HUDEDIT] element %u drawn at %d,%d-%d,%d in its box %d,%d-%d,%d, the game's %d,%d-%d,%d",
                unsigned(index % 23), x0, y0, x1, y1, int(left), int(top), int(right), int(bottom),
                int(nfs::s32(app->getMemory<nfs::u32>(pixels))),
                int(nfs::s32(app->getMemory<nfs::u32>(pixels + 4))),
                int(nfs::s32(app->getMemory<nfs::u32>(pixels + 8))),
                int(nfs::s32(app->getMemory<nfs::u32>(pixels + 12))));
    drawn.swap = s_swaps ? s_swaps : 1;
    drawn.x0 = x0;
    drawn.y0 = y0;
    drawn.x1 = x1;
    drawn.y1 = y1;
    drawn.left = left;
    drawn.top = top;
    drawn.right = right;
    drawn.bottom = bottom;
}

/* How far an element's box reaches past what it draws, on one side -- 0 left,
 * 1 right, 2 top, 3 bottom -- from its last measurement: what the box may lose
 * off the edge of the screen while the drawing stays on it.  The HUD editor
 * keeps the box itself on the screen while an element is dragged
 * (the port's HUD editor change, 0x45a120's four clamps), so a line of text in
 * the middle of a box half the screen wide could never come near the edge.
 * Negative where the drawing spills out of the box: it stays on the screen
 * then.  0 for an element not measured, which leaves the game's own rule.
 *
 * What made this shake near the left edge was not the slack but what the game
 * did underneath it: it re-decided every frame whether an element's text was
 * centred in it or put against one of its edges, and near an edge a pixel of
 * movement flipped the answer.  It does not any more -- an element's text is
 * always centred in it (the port's HUD editor change) -- so what an element draws
 * stands in the same place in its box wherever the box goes, which is what
 * makes this measurement worth anything. */
nfs::s32 hudDragSlack(nfs::App* app, nfs::u32 object, nfs::u32 side)
{
    const nfs::u32 index = app->getMemory<nfs::u32>(object + 0x3c);
    if (index >= 46 || !hudDrawnFresh(s_hudDrawn[index / 23][index % 23]))
        return 0;
    const HudDrawn& measured = s_hudDrawn[index / 23][index % 23];
    switch (side)
    {
    case 0: return measured.x0 - measured.left;
    case 1: return measured.right - measured.x1;
    case 2: return measured.y0 - measured.top;
    default: return measured.bottom - measured.y1;
    }
}

/* Around the frame 0x45bcb0 draws about an element (0x459440, from the
 * element's rectangle): for the length of the call the rectangle is what was
 * drawn, measured a moment before, then it is put back.  `drawn` before the
 * call, not after it. */
void hudEditorFrame(nfs::App* app, nfs::u32 object, bool drawn)
{
    static nfs::u32 s_object = 0;
    static nfs::u16 s_left, s_top;
    static nfs::u32 s_right, s_bottom;
    if (!drawn)
    {
        if (s_object != object)
            return;
        app->getMemory<nfs::u16>(object + 6) = s_left;
        app->getMemory<nfs::u16>(object + 8) = s_top;
        app->getMemory<nfs::u32>(object + 0x60) = s_right;
        app->getMemory<nfs::u32>(object + 0x64) = s_bottom;
        s_object = 0;
        return;
    }
    const nfs::u32 index = app->getMemory<nfs::u32>(object + 0x3c);
    if (index >= 46 || !hudDrawnFresh(s_hudDrawn[index / 23][index % 23]))
        return;
    const HudDrawn& measured = s_hudDrawn[index / 23][index % 23];
    s_object = object;
    s_left = app->getMemory<nfs::u16>(object + 6);
    s_top = app->getMemory<nfs::u16>(object + 8);
    s_right = app->getMemory<nfs::u32>(object + 0x60);
    s_bottom = app->getMemory<nfs::u32>(object + 0x64);
    app->getMemory<nfs::u16>(object + 6) = nfs::u16(measured.x0);
    app->getMemory<nfs::u16>(object + 8) = nfs::u16(measured.y0);
    app->getMemory<nfs::u32>(object + 0x60) = nfs::u32(measured.x1);
    app->getMemory<nfs::u32>(object + 0x64) = nfs::u32(measured.y1);
}

/* What the HUD editor's test answered, in the log whenever the answer changes
 * ([HUDEDIT]): the element being moved and where to, as fractions of the screen,
 * and the element in its way.  The test hands that one back through the local
 * at [ebp-0x10] of 0x459db0, and only when it found one: an element off the
 * screen, or one refused for split screen's half, is said as such.  Read while
 * the layouts are still as the test saw them. */
static void traceHudLayoutTest(nfs::App* app, nfs::u32 element, nfs::u32 rect,
                               nfs::u32 mode, nfs::u32 base, bool answered, nfs::u32 other)
{
    static int s_last = -2;
    static nfs::u32 s_lastElement = ~0u;
    const bool fits = answered;
    const float y0 = nfs3hp::placeAt<float>(app, rect), x0 = nfs3hp::placeAt<float>(app, rect + 4);
    const float y1 = nfs3hp::placeAt<float>(app, rect + 8), x1 = nfs3hp::placeAt<float>(app, rect + 12);
    int blocker = -1;
    nfs::u32 variant = 0;
    if (!fits && y0 >= 0 && x0 >= 0 && y1 <= 1 && x1 <= 1)
    {
        /* One of the front end's items, 0xbc bytes each from 0x604ee0 (the
         * array 0x459670 searches), or the local was never written. */
        if (other >= 0x604ee0 && other < 0x604ee0 + 1024 * 0xbc && (other - 0x604ee0) % 0xbc == 0)
            blocker = int(app->getMemory<nfs::u32>(other + 0x3c) % 23);
    }
    const int answer = fits ? -2 : blocker;
    if (answer == s_last && element == s_lastElement)
        return;
    s_last = answer;
    s_lastElement = element;
    if (fits)
        SDL_Log("[HUDEDIT] element %u (mode %u) at top %.3f left %.3f bottom %.3f right %.3f: free",
                unsigned(element), unsigned(mode), y0, x0, y1, x1);
    else if (blocker < 0)
        SDL_Log("[HUDEDIT] element %u (mode %u) at top %.3f left %.3f bottom %.3f right %.3f: refused, no element in the way",
                unsigned(element), unsigned(mode), y0, x0, y1, x1);
    else
        for (variant = 0; variant < 2; ++variant)
        {
            /* Read into floats first: getMemory hands back an accessor, which
             * a variadic call would pass as it is rather than as its value. */
            const nfs::u32 in = base + variant * 0x1a4 + nfs::u32(blocker) * 16;
            const float top = nfs3hp::placeAt<float>(app, in), left = nfs3hp::placeAt<float>(app, in + 4);
            const float bottom = nfs3hp::placeAt<float>(app, in + 8), right = nfs3hp::placeAt<float>(app, in + 12);
            SDL_Log("[HUDEDIT] element %u (mode %u) at top %.3f left %.3f bottom %.3f right %.3f: element %d in the way,"
                    " layout %u top %.3f left %.3f bottom %.3f right %.3f (as tested)",
                    unsigned(element), unsigned(mode), y0, x0, y1, x1, blocker, unsigned(variant),
                    top, left, bottom, right);
        }
}

/* Around the HUD editor's test of whether an element may stand where it is
 * (0x459670), which reads every other element's layout.  Before the test,
 * `drawn` sets the player's two layouts, 0x1a4 apart, as the test should see
 * them, and the call after it puts back exactly what was there -- the test calls
 * nothing that could come back here, so one copy is enough:
 *  - as drawn.  An element the editor measured a moment ago (hudEditorDraw)
 *    stands for what it drew, over the width and the height of the HUD,
 *    [0x7cdac8] and [0x7cdacc], the way the editor turns pixels into its
 *    fractions -- the element being moved too, at its rectangle now, moved as
 *    far as its drawing reached past it when measured, so the test's first
 *    check, that it is on the screen, asks it of what is drawn: the rest of the
 *    box may hang off the edge (hudDragSlack).  An element not measured falls
 *    back on its layout, the ones a wide screen draws narrowed or taller made
 *    so, and the standings table on its panel (hudTablePanel);
 *  - a little inside their frames.  The test counts any overlap at all, and the
 *    places it compares are fractions of the screen worked back from pixels, so
 *    a finger putting two frames edge to edge met them by a pixel or two and the
 *    element blinked red with nothing in its way.  Every other element is taken
 *    in by kSlack of the screen on each side, a quarter of its size at most, so
 *    two frames may touch, or overlap by that much.
 * Before the test it is handed its arguments (the rectangle being tried, the
 * player, the element and the editor's mode); after it, its answer and the
 * item in the way it handed back (0 when none). */
void hudLayoutsDrawn(nfs::App* app, bool drawn, nfs::u32 rect, nfs::u32 playerIn,
                     nfs::u32 elementIn, nfs::u32 modeIn, nfs::u32 fits, nfs::u32 blockerItem)
{
    const nfs::u32 kElements = 23;
    const float kSlack = 0.01f;
    static float s_saved[2][kElements][4];
    static float s_savedTried[4];
    static bool s_triedMeasured = false;
    static nfs::u32 s_base = 0, s_element = 0, s_rect = 0, s_mode = 0;
    if (!drawn)
    {
        if (!s_base)
            return;
        traceHudLayoutTest(app, s_element, s_rect, s_mode, s_base, fits != 0, blockerItem);
        for (nfs::u32 layout = 0; layout < 2; ++layout)
            for (nfs::u32 element = 0; element < kElements; ++element)
                for (nfs::u32 edge = 0; edge < 4; ++edge)
                    nfs3hp::placeAt<float>(app, s_base + layout * 0x1a4 + element * 16 + edge * 4) = s_saved[layout][element][edge];
        if (s_triedMeasured)
            for (nfs::u32 edge = 0; edge < 4; ++edge)
                nfs3hp::placeAt<float>(app, s_rect + edge * 4) = s_savedTried[edge];
        s_triedMeasured = false;
        s_base = 0;
        return;
    }
    const nfs::u32 player = playerIn;
    s_element = elementIn;
    s_rect = rect;
    s_mode = modeIn;
    const nfs::u32 slot = player + (gameSettings(app).playMode == 1 ? 1 : 0);
    s_base = SETTINGS_ADDRESS(hud[0].rects) + slot * 0x348;
    const nfs::u32 hudWidth = app->getMemory<nfs::u32>(0x7cdac8);
    const nfs::u32 hudHeight = app->getMemory<nfs::u32>(0x7cdacc);
    const bool measurable = player < 2 && hudWidth && hudHeight;
    auto putFractions = [&](nfs::u32 at, nfs::s32 left, nfs::s32 top, nfs::s32 right, nfs::s32 bottom) {
        nfs3hp::placeAt<float>(app, at) = float(top) / float(hudHeight);
        nfs3hp::placeAt<float>(app, at + 4) = float(left) / float(hudWidth);
        nfs3hp::placeAt<float>(app, at + 8) = float(bottom) / float(hudHeight);
        nfs3hp::placeAt<float>(app, at + 12) = float(right) / float(hudWidth);
    };

    /* Which of the player's two layouts is being edited, as the test itself
     * picks it (elementFits): the cop's, 1, where the car is a cop's.  What is
     * on the screen is that one, so an element measured says nothing about the
     * other: they are different HUDs. */
    const nfs::u32 form = measurable
        && (app->getMemory<nfs::u8>(carstate::targetOfCamera(app, player) + 0x200) & 0x20) != 0 ? 1 : 0;
    if (measurable && s_element < kElements && hudDrawnFresh(s_hudDrawn[player][s_element]))
    {
        for (nfs::u32 edge = 0; edge < 4; ++edge)
            s_savedTried[edge] = nfs3hp::placeAt<float>(app, s_rect + edge * 4);
        const HudDrawn& measured = s_hudDrawn[player][s_element];
        const nfs::u32 object = s_rect - 0x40;
        const nfs::s32 left = nfs::s16(app->getMemory<nfs::u16>(object + 6));
        const nfs::s32 top = nfs::s16(app->getMemory<nfs::u16>(object + 8));
        const nfs::s32 right = nfs::s32(app->getMemory<nfs::u32>(object + 0x60));
        const nfs::s32 bottom = nfs::s32(app->getMemory<nfs::u32>(object + 0x64));
        putFractions(s_rect, left + measured.x0 - measured.left, top + measured.y0 - measured.top,
                     right + measured.x1 - measured.right, bottom + measured.y1 - measured.bottom);
        s_triedMeasured = true;
    }

    for (nfs::u32 layout = 0; layout < 2; ++layout)
        for (nfs::u32 element = 0; element < kElements; ++element)
        {
            const nfs::u32 rect = s_base + layout * 0x1a4 + element * 16;
            for (nfs::u32 edge = 0; edge < 4; ++edge)
                s_saved[layout][element][edge] = nfs3hp::placeAt<float>(app, rect + edge * 4);
            if (measurable && layout == form && element != s_element
                && hudDrawnFresh(s_hudDrawn[player][element]))
            {
                const HudDrawn& measured = s_hudDrawn[player][element];
                putFractions(rect, measured.x0, measured.y0, measured.x1, measured.y1);
            }
            else if (element == (layout ? 20u : 13u) && measurable)
            {
                const nfs::u32 panel = 0x749758 + player * 23 * 16 + element * 16;
                const nfs::s32 panelLeft = nfs::s32(app->getMemory<nfs::u32>(panel));
                const nfs::s32 panelTop = nfs::s32(app->getMemory<nfs::u32>(panel + 4));
                const nfs::s32 panelRight = nfs::s32(app->getMemory<nfs::u32>(panel + 8));
                const nfs::s32 panelBottom = nfs::s32(app->getMemory<nfs::u32>(panel + 12));
                if (panelRight > panelLeft && panelBottom > panelTop)
                    putFractions(rect, panelLeft, panelTop, panelRight, panelBottom);
            }
            else
            {
                bool across;
                double scale;
                if (widescreenHudScale(app, element, across, scale))
                    scaleHudLayout(app, rect, across, scale);
            }
            const float top = nfs3hp::placeAt<float>(app, rect), left = nfs3hp::placeAt<float>(app, rect + 4);
            const float bottom = nfs3hp::placeAt<float>(app, rect + 8), right = nfs3hp::placeAt<float>(app, rect + 12);
            const float down = SDL_min(kSlack, (bottom - top) / 4), in = SDL_min(kSlack, (right - left) / 4);
            if (down > 0)
            {
                nfs3hp::placeAt<float>(app, rect) = top + down;
                nfs3hp::placeAt<float>(app, rect + 8) = bottom - down;
            }
            if (in > 0)
            {
                nfs3hp::placeAt<float>(app, rect + 4) = left + in;
                nfs3hp::placeAt<float>(app, rect + 12) = right - in;
            }
        }
}

/* A race's music, played from the track's own file rather than from a copy of
 * it (the port's music stream change).  The game copied the whole track -- 7 to 14
 * MB -- into a file of its own at every race start and streamed from that; on a
 * phone that is megabytes written to flash and seconds of loading for nothing.
 *
 * The name is the game's own.  0x4107c0 spells the track out to open its index
 * file -- the audio directory, the track, rock or tech, and ".map" or ".lin" --
 * and then spells the copy's name over it for the stream.  The first is kept
 * here as the game opens it, and put back in place of the second with ".mus"
 * for its extension: the track beside its index.  It goes into the game's own
 * buffer, which held that very name a moment ago and so has the room for it.
 *
 * Anything unexpected -- no name kept, or one with no extension to replace --
 * leaves the game's own name alone, and the stream finds no file where the copy
 * used to be: a race without music rather than a race with the wrong one. */
static char s_musicIndex[256];

void musicIndexOpened(const char* path)
{
    s_musicIndex[0] = '\0';
    for (size_t i = 0; i + 1 < sizeof(s_musicIndex); ++i)
    {
        const char letter = path[i];
        s_musicIndex[i] = letter;
        s_musicIndex[i + 1] = '\0';
        if (!letter)
            return;
    }
    /* Longer than any name of the game's: keep none rather than half of one. */
    s_musicIndex[0] = '\0';
}

void musicStreamFile(std::string& path)
{
    const size_t length = SDL_strlen(s_musicIndex);
    if (length < 5 || s_musicIndex[length - 4] != '.')
        return;
    SDL_memcpy(s_musicIndex + length - 4, ".mus", 5);
    path = s_musicIndex;
    SDL_Log("[MUSIC] streaming %s", s_musicIndex);
}

#ifdef __ANDROID__
/* NFS3Activity's method `name` run on a copy of the settings the game keeps, or of
 * others like them: `settings`, the settings file word for word, with `more` after
 * it.  If it says it changed them, what it changed is taken back: the controls'
 * three sets and what the port notes of them, or with `whole` everything. */
template <typename... More>
static bool settingsByActivity(GameSettings& settings, bool whole, const char* name, const char* signature, More... more)
{
    const jsize kSize = sizeof(GameSettings);
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = env ? static_cast<jobject>(SDL_GetAndroidActivity()) : nullptr;
    if (!activity)
        return false;
    bool laid = false;
    jclass cls = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(cls, name, signature);
    jbyteArray config = method ? env->NewByteArray(kSize) : nullptr;
    if (config)
    {
        jbyte* block = reinterpret_cast<jbyte*>(&settings);
        env->SetByteArrayRegion(config, 0, kSize, block);
        laid = env->CallBooleanMethod(activity, method, config, more...) == JNI_TRUE && !env->ExceptionCheck();
        const auto takeBack = [&](size_t from, size_t size) {
            env->GetByteArrayRegion(config, jsize(from), jsize(size), block + from);
        };
        if (laid && whole)
            takeBack(0, sizeof(GameSettings));
        else if (laid)
        {
            takeBack(offsetof(GameSettings, portDrivingMark), sizeof(settings.portDrivingMark) + sizeof(settings.portDriving));
            takeBack(offsetof(GameSettings, controls), sizeof(settings.controls));
        }
        env->DeleteLocalRef(config);
    }
    if (env->ExceptionCheck())
    {
        env->ExceptionClear();
        laid = false;
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return laid;
}
#endif

/* A new player's settings (the port's first settings change).  With no settings
 * file of its own -- data copied straight off the disc has none, the game makes
 * it the first time it runs -- or none it would take, the game starts its
 * settings over (0x472980, 0x4723f0), and the first time the front end
 * comes up it chooses what suits the machine (0x472d10, View Distance among
 * it).  Right after that the phone's go over them: NFS3Activity.onFirstSettings
 * lays them on the block the game keeps, as an import writes them into a
 * settings file that came with the data.  Returns whether it did, for the caller to have the game take
 * up the new bindings and save the file. */
bool firstSettings(nfs::App* app)
{
    bool laid = false;
#ifdef __ANDROID__
    laid = settingsByActivity(gameSettings(app), true, "onFirstSettings", "([B)Z");
#else
    (void)app;
#endif
    SDL_Log("[SETTINGS] a new player's settings: %s", laid ? "the phone's, over the game's" : "the game's own");
    return laid;
}

/* The Controllers screen's Reset to Defaults (native_frontend_options.cpp): over
 * the game's own defaults, one player's or split screen's, the port's set
 * (NFS3Activity.onControlsReset).  Returns whether it was laid. */
bool controlsReset(nfs::App* app, bool splitScreen)
{
    bool laid = false;
#ifdef __ANDROID__
    laid = settingsByActivity(gameSettings(app), false, "onControlsReset", "([BZ)Z", jboolean(splitScreen));
#else
    (void)app;
#endif
    SDL_Log("[SETTINGS] %s controls reset: %s", splitScreen ? "split screen's" : "one player's",
            laid ? "the port's" : "the game's own");
    return laid;
}

/* How the players drive may not be how the game's controls stand: a pad came or
 * went, Analog or Digital or the touch controls' keys were chosen anew
 * (NFS3Activity.nativeControlsChanged, on the Android UI thread), or the game
 * read its settings file again, at its start and after a replay.  They are
 * brought together on one of the next frames (controlsTick). */
static std::atomic<bool> s_controlsChanged{false};

void controlsChanged()
{
    s_controlsChanged = true;
}

/* The port's controls laid over `settings` for how the players drive now, where
 * they are the port's to change (NFS3Activity.onControlsChanged).  Returns
 * whether anything changed. */
static bool controlsLaid(GameSettings& settings)
{
#ifdef __ANDROID__
    return settingsByActivity(settings, false, "onControlsChanged", "([B)Z");
#else
    (void)settings;
    return false;
#endif
}

// The most of Render_GetTm's buffer a view pass used since the last call
// (native_vertices.cpp, at 0x4bbd70).
nfs::u32 takeArenaPeak();
// Whether a finger is what moves the game's pointer (pointerTick).
bool fingerDrivesPointer();
}

namespace
{
/* How hard player one's car corners, for the phone's own vibration, about every
 * 40 ms while a race is drawn.  It is the load the game's Body Roll force
 * feedback is made of (0x4716e0): [car+0x924] against the scale at 0x5efde4,
 * full where the game clamps that effect.  Read from the car rather than taken
 * from the effect, which the game only computes while its Body Roll slider is
 * above zero -- a pad's setting the phone should not depend on.  The car is the
 * one force feedback follows (0x678b54); while its flag at +0x164 is set or
 * +0x15c is negative the game stops its effects, and there is no cornering to
 * feel either. */
void phoneTick(nfs::App* app)
{
    static Uint64 last = 0;
    const Uint64 now = SDL_GetTicks();
    if (now - last < 40)
        return;
    last = now;
    float turn = 0;
    const nfs::u32 car = app->getMemory<nfs::u32>(0x678b54);
    const float scale = app->getMemory<float>(0x5efde4);
    if (car && scale > 0 && app->getMemory<nfs::u16>(car + 0x164) == 0
        && app->getMemory<float>(car + 0x15c) >= 0)
        turn = SDL_min(1.0f, SDL_fabsf(app->getMemory<float>(car + 0x924)) / scale);
    nfs::Gamepad::phoneTick(turn);
}

/* The game's controls brought after how the players drive, while the game runs,
 * and told to the pads and the on-screen controls (nfs::Gamepad::setControls).
 *
 * In a race they are taken up as leaving the pause menu's Controllers takes them
 * up.  With a Controllers screen open, what it keeps for Cancel changes alike, or
 * Cancel would bring back controls nobody sends any more.  It waits while the
 * screen waits for a key, and while a race loads or a replay is shown, whose
 * settings are not the player's.  Till then the pads and the screen press what
 * is bound (gamepad.cpp).
 *
 * A race against another machine is no exception: a binding only says what this
 * machine makes its player's bytes from, and those go to every machine alike.
 * How the car takes them there, eased or at once, stays as the race began
 * (steeringTick).
 *
 * Whether each player's steering and pedals are on keys, which the next race
 * begins with, is noted once no race runs: a replay of this one begins with what
 * it began with itself. */
void controlsTick(nfs::App* app)
{
    static nfs::u32 s_told[nfs::Gamepad::kSlotCount][nfs::Gamepad::kFunctionCount];
    static bool s_kindsDue = false;
    nfs3hp::GameSettings& settings = gameSettings(app);
    if (settings.fileSize != sizeof(nfs3hp::GameSettings) || nfs3hp::s_raceEnding)
        return;
    const bool racing = nfs3hp::raceIsRunning();
    if (nfs3hp::s_controlsChanged && settings.replayMode == 0 && !nfs3hp::frontend::menulists::bindingWaits()
        && !(racing && nfs3hp::loadingScreenUp()))
    {
        nfs3hp::s_controlsChanged = false;
        const nfs::u32 kept = nfs3hp::frontend::menulists::controlsKept();
        std::unique_ptr<nfs3hp::GameSettings> before;
        if (kept)
            before = std::make_unique<nfs3hp::GameSettings>(settings);
        const bool changed = nfs3hp::controlsLaid(settings);
        if (kept)
        {
            nfs::u32* const sets = before->controls[settings.playMode == 1 ? 1 : 0];
            constexpr size_t kTwoSets = 2 * sizeof(before->controls[0]);
            nfs::u32 (&note)[3][4] = nfs3hp::frontend::menulists::controlsKeptNote();
            std::memcpy(sets, &app->getMemory<nfs::u8>(kept), kTwoSets);
            std::memcpy(before->portDriving, note, sizeof(note));
            if (nfs3hp::controlsLaid(*before))
            {
                std::memcpy(&app->getMemory<nfs::u8>(kept), sets, kTwoSets);
                std::memcpy(note, before->portDriving, sizeof(note));
            }
        }
        if (changed)
        {
            if (racing)
            {
                nfs3hp::controls::forceCarFound(app);
                nfs3hp::controls::playersBound(app);
            }
            SDL_Log("[CONTROLS] changed to how the players drive now%s", racing ? ", in the race" : "");
        }
    }

    const bool splitScreen = settings.playMode == 1;
    for (nfs::u32 player = 0; player < nfs::Gamepad::kSlotCount; ++player)
    {
        nfs::u32 now[nfs::Gamepad::kFunctionCount] = {};
        if (player == 0 || splitScreen)
            std::memcpy(now, settings.controls[splitScreen ? player + 1 : 0], sizeof(now));
        if (std::memcmp(now, s_told[player], sizeof(now)) == 0)
            continue;
        std::memcpy(s_told[player], now, sizeof(now));
        s_kindsDue = true;
        nfs::Gamepad::Controls controls;
        for (nfs::u32 function = 0; function < nfs::Gamepad::kFunctionCount; ++function)
        {
            /* A binding: its kind in the low byte, 4 a key, its scan code in the next, or 1 a way along
             * an axis, from its start in the third byte to its end in the second, the axis and the
             * device in the top one's halves. */
            const nfs::u32 binding = now[function];
            nfs::Gamepad::Control& control = controls[function];
            if ((binding & 0xff) == 4)
                control.key = SDL_Scancode(nfs3hp::os::window::sdlKeyOf(binding >> 8 & 0xffff));
            else if ((binding & 0xff) == 1)
            {
                control.device = int(binding >> 28);
                control.axis = binding >> 24 & 0xf;
                control.direction = (binding >> 8 & 0xff) > (binding >> 16 & 0xff) ? 1 : -1;
            }
        }
        nfs::Gamepad::setControls(player, controls);
    }
    if (s_kindsDue && !racing && settings.replayMode == 0)
    {
        s_kindsDue = false;
        nfs3hp::frontend::glue::noteDigitalControls(app);
    }
}

/* The on-screen steering buttons steer the way the game steers for a key.  A
 * car takes the steering it is given as it is while its player's steering is
 * analog, and turns towards it -- to full lock at the car's rate at
 * [params+0x240], back to the centre at +0x244 -- while that player's record
 * says it is digital: [[car+0x220]+0x24], checked at 0x4aa26b, one of the
 * records at 0x6fd52c, 0x6c each.  The game fills that flag at the start of a
 * race from the kind of binding steering has (0x43c040, then 0x49adba).
 *
 * Here it follows the binding through the race: a key's steering is digital, so
 * a player whose controls move between keys and a pad in the middle of one
 * (controlsTick, or by hand in the pause menu's Controllers) steers as they
 * would had the race begun that way.  On the first slot's axis it is digital
 * while the on-screen buttons are what steers player one, and the pad's stick
 * lowers it again. */
void steeringTick(nfs::App* app)
{
    constexpr nfs::u32 kPlayerCars = 0x5efa48;
    static int s_last[2] = {-1, -1};
    if (!nfs3hp::raceIsRunning() || nfs3hp::loadingScreenUp())
    {
        s_last[0] = s_last[1] = -1;
        return;
    }
    /* Not in a race against another machine ([0x6fd3b0] 2 modem, 3 serial, 4
     * network): every machine drives every car from the players' inputs alone,
     * and each learned this flag from the others as the race began (message 9,
     * 0x43da60), so a flag changed here and nowhere else drives this car
     * differently on this machine than on the rest.  A race begun on keys and
     * gone on with on a stick keeps the easing: the wheels turn towards where the
     * stick is, no further. */
    if (gameSettings(app).playMode >= 2)
        return;
    /* A replay is the race driven again from what the game recorded of it, so
     * the car is steered the way it was steered then, tick by tick: the flag
     * goes into the record beside each tick's controls and comes back off it
     * (native_frontend_raceloop.cpp's replayCarTask), and nothing here touches
     * it.  ([0x6fd3a0] is 2 while a replay runs, as 0x4bcb00 sets it.) */
    const bool replay = gameSettings(app).replayMode == 2;
    const bool splitScreen = gameSettings(app).playMode == 1;
    for (nfs::u32 player = 0; player < (splitScreen ? 2u : 1u); ++player)
    {
        // Player one's car is the one the race keeps for this machine's player; split screen's second is the next.
        const nfs::u32 car = app->getMemory<nfs::u32>(kPlayerCars + 4 * (splitScreen ? player : gameSettings(app).localPlayer));
        if (!car)
            continue;
        const nfs::u32 record = app->getMemory<nfs::u32>(car + 0x220);
        if (record < SETTINGS_ADDRESS(entries) || record >= SETTINGS_ADDRESS(entries) + 16 * 0x6c || (record - SETTINGS_ADDRESS(entries)) % 0x6c)
            continue;
        nfs::u32& flag = nfs3hp::settingsAt<nfs::u32>(app, record + 0x24);
        const nfs::u32 steering = gameSettings(app).controls[splitScreen ? player + 1 : 0][nfs::Gamepad::kSteerLeft];
        // Its kind in the low byte, 0 for none, 1 an axis, whose device is in the top 4 bits.
        const bool touch = player == 0 && (steering & 0xff) == 1 && steering >> 28 == 0 && nfs::Gamepad::touchSteering();
        const nfs::u32 digital = replay || (steering & 0xff) == 0 ? flag
            : touch ? 1u : nfs3hp::frontend::glue::bindingIsDigital(app, steering);
        if (flag != digital)
            flag = digital;
        if (s_last[player] != int(digital))
        {
            SDL_Log("[STEERING] player %u: %s%s", unsigned(player),
                    digital ? "the game's keyboard steering" : "analog (pad)",
                    replay ? ", as the replay was recorded" : touch ? ", touch buttons on the pad's axis" : "");
            s_last[player] = int(digital);
        }
    }
}

bool s_tracePointer = false;
bool s_traceTicks = false;
bool s_traceInput = false;

/* NFS_INPUT_TRACE: what player one's car is being driven with and where it has
 * got to, once every eight ticks of the game's clock -- the same eight a replay
 * is recorded by.  A replay is the race run again from what was recorded of it,
 * so a race and its replay should read the same here: the same numbers in the
 * player's record at the same tick, and the car in the same place.  Where the
 * two part company is what makes a replay a different drive, and which of the
 * two columns parts company first says whether it is the input that differs or
 * what the game does with it.  The record is the one at [car+0x220], six of its
 * words from +0x1c: the gearbox, the steering as given, the flag that says
 * whether the car turns towards it, the pedals.  The place is the car's own
 * (+0x98), which is what the ghost recorder writes down too. */
void traceInput(nfs::App* app)
{
    static nfs::u32 s_step = ~nfs::u32(0);
    if (!nfs3hp::raceIsRunning())
    {
        s_step = ~nfs::u32(0);
        return;
    }
    const nfs::u32 step = app->getMemory<nfs::u32>(0x7d3684) >> 3;
    if (step == s_step)
        return;
    s_step = step;
    const nfs::u32 car = app->getMemory<nfs::u32>(0x678b54);
    if (!car)
        return;
    const nfs::u32 record = app->getMemory<nfs::u32>(car + 0x220);
    if (record < SETTINGS_ADDRESS(entries) || record >= SETTINGS_ADDRESS(entries) + 16 * 0x6c || (record - SETTINGS_ADDRESS(entries)) % 0x6c)
        return;
    SDL_Log("[INPUT] step %u mode %u rec %08x %08x %08x %08x %08x %08x at %.1f %.1f %.1f",
            unsigned(step), unsigned(gameSettings(app).replayMode),
            unsigned(nfs3hp::settingsAt<nfs::u32>(app, record + 0x1c)),
            unsigned(nfs3hp::settingsAt<nfs::u32>(app, record + 0x20)),
            unsigned(nfs3hp::settingsAt<nfs::u32>(app, record + 0x24)),
            unsigned(nfs3hp::settingsAt<nfs::u32>(app, record + 0x28)),
            unsigned(nfs3hp::settingsAt<nfs::u32>(app, record + 0x2c)),
            unsigned(nfs3hp::settingsAt<nfs::u32>(app, record + 0x30)),
            double(app->getMemory<float>(car + 0x98)), double(app->getMemory<float>(car + 0x9c)),
            double(app->getMemory<float>(car + 0xa0)));
}

/* NFS_TICK_TRACE: once a second, the game's own clock against real time and
 * against the frames drawn.  [0x7d3684] is that clock -- zeroed as a race is
 * set up (0x4c4740) and read all over the game, the replay's recorder among
 * them: 0x477c20 keeps one sample of a car for every eight of these, so how
 * fast this counts is how finely a replay remembers a drive, and how fast a
 * replay plays back.  What the trace says is ticks in the second, frames in the
 * second, and the two divided: if the clock counts frames rather than time,
 * that quotient sits at 1 and everything timed by it follows the frame rate. */
/* [VIEW], every two seconds of a race: what drawing further than View
 * Distance's 500 would meet (2026-09-26).
 *   far      the far distance of a single view and of split screen's halves
 *            ([0x5dd108], [0x5dd15c], 16.16)
 *   fog      where the track's vertex fog starts and ends ([0x552e04],
 *            [0x552e08]): past its end the track is the fog's colour alone
 *   buffer   the most of Render_GetTm's buffer one view pass took, against its
 *            size ([0x7a3d04]): past it the rest of the pass is not drawn
 * and once a race, how far the track's own lists of what each block can see
 * reach (block records of 0x5c0 bytes at 0x571370, the centre at +0x78, the
 * list at +0xb4, four bytes an entry, -1 ending it; [0x5dd83c] the last block):
 * a block no list names is never drawn, however far the view reaches. */
bool playerDriving(nfs::App* app);

void viewTick(nfs::App* app)
{
    static bool reachLogged = false;
    static Uint64 last = 0;
    if (!nfs3hp::raceIsRunning())
    {
        reachLogged = false;
        return;
    }
    if (!reachLogged && playerDriving(app))
    {
        reachLogged = true;
        const nfs::s32 lastBlock = nfs::s32(app->getMemory<nfs::u32>(0x5dd83c));
        std::vector<float> reach;
        unsigned longest = 0;
        for (nfs::s32 block = 0; block <= lastBlock && block < 2000; ++block)
        {
            const nfs::u32 record = 0x571370 + nfs::u32(block) * 0x5c0;
            const float x = app->getMemory<float>(record + 0x78);
            const float z = app->getMemory<float>(record + 0x80);
            float farthest = 0.0f;
            unsigned listed = 0;
            for (; listed < 300; ++listed)
            {
                const nfs::s32 other = nfs::s16(app->getMemory<nfs::u16>(record + 0xb4 + listed * 4));
                if (other < 0 || other > lastBlock)
                    break;
                const nfs::u32 at = 0x571370 + nfs::u32(other) * 0x5c0;
                const float dx = app->getMemory<float>(at + 0x78) - x;
                const float dz = app->getMemory<float>(at + 0x80) - z;
                farthest = std::max(farthest, std::sqrt(dx * dx + dz * dz));
            }
            longest = std::max(longest, listed);
            reach.push_back(farthest);
        }
        if (!reach.empty())
        {
            std::sort(reach.begin(), reach.end());
            const std::size_t n = reach.size();
            unsigned under = 0;
            for (float r : reach)
                under += r < 500.0f;
            SDL_Log("[VIEW] %u blocks; what a block's list reaches: least %.0f, a tenth under %.0f, median %.0f, "
                    "most %.0f; %u blocks reach less than 500; longest list %u",
                    unsigned(n), double(reach.front()), double(reach[n / 10]), double(reach[n / 2]),
                    double(reach.back()), under, longest);
        }
    }
    const Uint64 now = SDL_GetTicks();
    if (now - last < 2000)
        return;
    last = now;
    const nfs::u32 peak = nfs3hp::takeArenaPeak();
    SDL_Log("[VIEW] far %.0f, split %.0f; fog %.0f to %.0f; buffer %u of %u KB",
            double(nfs::s32(app->getMemory<nfs::u32>(0x5dd108))) / 65536.0,
            double(nfs::s32(app->getMemory<nfs::u32>(0x5dd15c))) / 65536.0,
            double(app->getMemory<float>(0x552e04)), double(app->getMemory<float>(0x552e08)),
            unsigned(peak >> 10), unsigned(app->getMemory<nfs::u32>(0x7a3d04) >> 10));
}

struct TickTrace
{
    nfs::u32 clock = 0;
    nfs::u32 swaps = 0;
    Uint64     at = 0;
    // The GPU, looked at every frame: load in percent times clock in MHz.
    double     gpuLoad = 0;
    double     gpuClock = 0;
    double     gpuBusy = 0;
    unsigned   gpuLooks = 0;
    bool       gpuHidden = false;
    /* How many of the game's ticks each frame took, 0 to 4 and more: the
     * race's clock follows a timer the game re-arms itself, and a late timer
     * shows up here as frames that run several ticks at once. */
    nfs::u32 frameClock = 0;
    unsigned   ticksAFrame[5] = {};
};
TickTrace s_ticks;

/* A number the kernel shows in a file of its own, such as "  85%"; -1 where
 * there is no such file or an app may not read it. */
int readKernelNumber(const char* path)
{
#ifdef __ANDROID__
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    char text[32];
    const ssize_t length = read(fd, text, sizeof text - 1);
    close(fd);
    if (length <= 0)
        return -1;
    text[length] = 0;
    return int(SDL_strtol(text, nullptr, 10));
#else
    (void)path;
    return -1;
#endif
}

/* How busy the GPU is and how fast the governor runs it, as Samsung's kernels
 * show them to any app (/sys/kernel/gpu); the clock is in kHz there. */
void lookAtGpu()
{
    if (s_ticks.gpuHidden)
        return;
    const int load = readKernelNumber("/sys/kernel/gpu/gpu_busy");
    const int clock = readKernelNumber("/sys/kernel/gpu/gpu_clock");
    if (load < 0 || clock < 0)
    {
        s_ticks.gpuHidden = true;
        return;
    }
    const double megahertz = clock >= 10000 ? clock / 1000.0 : double(clock);
    s_ticks.gpuLoad += load;
    s_ticks.gpuClock += megahertz;
    s_ticks.gpuBusy += load / 100.0 * megahertz;
    ++s_ticks.gpuLooks;
}

void traceTicks(nfs::App* app)
{
    const Uint64 now = SDL_GetTicks();
    const nfs::u32 clock = app->getMemory<nfs::u32>(0x7d3684);
    lookAtGpu();
    if (clock >= s_ticks.frameClock)
        ++s_ticks.ticksAFrame[SDL_min(clock - s_ticks.frameClock, nfs::u32(4))];
    s_ticks.frameClock = clock;
    if (!s_ticks.at || clock < s_ticks.clock)
    {
        s_ticks.clock = clock;
        s_ticks.swaps = nfs3hp::s_swaps;
        s_ticks.at = now;
        s_ticks.gpuLoad = s_ticks.gpuClock = s_ticks.gpuBusy = 0;
        s_ticks.gpuLooks = 0;
        return;
    }
    const Uint64 span = now - s_ticks.at;
    if (span < 1000)
        return;
    const nfs::u32 ticks = clock - s_ticks.clock;
    const nfs::u32 frames = nfs3hp::s_swaps - s_ticks.swaps;
    const nfs::DrawCounters drawn = nfs::ThrashRenderer::takeCounters();
    SDL_Log("[TICKS] %u in %llu ms (%.1f/s), %u frames (%.1f/s), %.2f ticks a frame, clock %u, mode %u; "
            "%u triangles a frame, %u fogged, %u fog tables, %u batches (%u empty, %u merged), %u cut",
            unsigned(ticks), (unsigned long long)span, double(ticks) * 1000.0 / double(span),
            unsigned(frames), double(frames) * 1000.0 / double(span),
            frames ? double(ticks) / double(frames) : 0.0, unsigned(clock),
            unsigned(gameSettings(app).replayMode),
            frames ? drawn.triangles / unsigned(frames) : 0u, frames ? drawn.fogged / unsigned(frames) : 0u,
            drawn.fogTables, frames ? drawn.drawCalls / unsigned(frames) : 0u,
            frames ? drawn.emptyCalls / unsigned(frames) : 0u, frames ? drawn.merged / unsigned(frames) : 0u,
            frames ? drawn.cut / unsigned(frames) : 0u);
    const nfs3hp::port::lists::Times lists = nfs3hp::port::lists::takeTimes();
    if (frames)
        SDL_Log("[LISTS] a frame: their thread drew %.2f ms, the game waited or drew them itself %.2f ms",
                double(lists.drawn) / 1e6 / double(frames), double(lists.waited) / 1e6 / double(frames));
    /* The GPU's side of the same second: its work is the busy share of its
     * clock, so M cycles a frame compares seconds the governor ran at
     * different clocks; the cap is the highest clock it may take just now. */
    if (s_ticks.gpuLooks && frames)
    {
        const int cap = readKernelNumber("/sys/kernel/gpu/gpu_max_clock");
        SDL_Log("[GPU] %.0f%% at %.0f MHz, cap %d MHz, %.2f Mcycles a frame; "
                "night %u, split %u",
                s_ticks.gpuLoad / s_ticks.gpuLooks, s_ticks.gpuClock / s_ticks.gpuLooks,
                cap >= 10000 ? cap / 1000 : cap,
                s_ticks.gpuBusy / s_ticks.gpuLooks / (double(frames) * 1000.0 / double(span)),
                unsigned(gameSettings(app).night), unsigned(gameSettings(app).playMode));
    }
    /* And the x87's special cases this second, all threads together: compares
     * that met a NaN, and fistp with no integer to store. */
    static unsigned s_unordered = 0, s_indefinite = 0;
    const unsigned unordered = nfs::FloatEnv::s_unordered, indefinite = nfs::FloatEnv::s_indefinite;
    /* The C runtime's rand() (0x4eb1fc) keeps its seed at +0xc of the
     * thread's data, which it finds through the pointer at [0x567764]:
     * 0x4ff0ec returns the main thread's block [0x9f642c]; once a thread has
     * been started, 0x51e7a8 looks it up with TlsGetValue([0x567760]). */
    const nfs::u32 threadData = app->getMemory<nfs::u32>(0x9f642c);
    if (ticks)
        SDL_Log("[STEP] frames with 0/1/2/3/4+ ticks: %u/%u/%u/%u/%u; NaN compares %u, fistp indefinite %u; "
                "thread data by %08x, tls %08x, main seed %08x",
                s_ticks.ticksAFrame[0], s_ticks.ticksAFrame[1], s_ticks.ticksAFrame[2], s_ticks.ticksAFrame[3],
                s_ticks.ticksAFrame[4], unordered - s_unordered, indefinite - s_indefinite,
                unsigned(app->getMemory<nfs::u32>(0x567764)), unsigned(app->getMemory<nfs::u32>(0x567760)),
                threadData ? unsigned(app->getMemory<nfs::u32>(threadData + 0xc)) : 0u);
    s_unordered = unordered;
    s_indefinite = indefinite;
    SDL_memset(s_ticks.ticksAFrame, 0, sizeof s_ticks.ticksAFrame);
    s_ticks.gpuLoad = s_ticks.gpuClock = s_ticks.gpuBusy = 0;
    s_ticks.gpuLooks = 0;
    s_ticks.clock = clock;
    s_ticks.swaps = nfs3hp::s_swaps;
    s_ticks.at = now;
}

/* A finger on the picture, or a real mouse, as the game's own pointer.
 *
 * The game has no idea where a pointer is: its DirectInput mouse reports how
 * far it moved, and 0x435310 adds that to the cursor it keeps itself at
 * 0x5f38f0 and 0x5f38f4, clamped to the bounds 0x4352d0 set -- the whole
 * 640x480 of a menu, or the race viewport.  Either way the cursor counts in
 * pixels of the picture, so the movement is worked out here from where the
 * pointer is on the screen: that place, less where the cursor stands, is what
 * the game is told it moved.  It arrives through the same buffered queue a
 * mouse fills, in the same order, so the game applies it the same way -- and
 * the cursor is read again every frame, so the game warping it itself
 * (0x49bfc0, moving it onto a highlighted item) corrects the next answer
 * rather than throwing it off.  A mouse goes the same way rather than by the
 * distance it moved: that distance counts in pixels of the phone's screen, up
 * to three times the 640 a menu spans, and the game's cursor ran away from the
 * system pointer it was meant to follow.
 *
 * Both queue up on the Android UI thread and are turned into movement here, on
 * the game thread, where the arena context is held.  A press waits a frame
 * before its release can follow, so a click too quick to span a frame is still
 * a press the game sees.  A finger on the menus (TouchPointer.java hands over
 * where it lands, moves and lifts) is judged here by what is under it, the
 * screen's items (port::loop::widgetUnderPoint): a slider or a colour picker
 * is taken up at once and dragged; anything else clicks on a tap, and
 * a finger held still on it presses and holds (a list's arrow repeating); a
 * finger slid up or down a list of lines scrolls it a line at a time; slid
 * anywhere else it only points.  While a finger is what moves the pointer, the
 * game's cursor is not drawn (fingerDrivesPointer).
 *
 * While the player drives, the finger is no pointer: the race has nothing to
 * point at, and its standings table sits under the steering buttons, where a
 * thumb that slid off one landed on a name and the view went over to that
 * opponent.  Touches that arrive then are dropped, and a press still held from
 * the menu is let go.  The pause menu and everything after the race take it
 * back.  A mouse keeps working in a race, as it does in the original. */
struct PointerInput
{
    int   source;   // kSourceTouch, kSourceMouse, kSourceTouchpad
    int   action;   // a finger: kTouchDown, kTouchMove, kTouchUp
    float x, y;     // window pixels; for the touchpad, how far the finger moved
    int   buttons;  // a mouse: bit 0 left, 1 right, 2 middle; the touchpad: bit 0
};
/* The touchpad is the other way a finger can work the pointer, picked in the
 * launcher (TouchpadPointer.java): the finger moves the cursor by as far as it
 * slides, wherever it is on the screen, rather than putting it under itself --
 * one pixel of the game's cursor for each pixel of the screen, the way it went
 * when it reached the game as a relative mouse, before 0.74.  Its moves add up
 * in the queue, and only the whole pixels go out; the rest waits for the next. */
const int kSourceTouch = 0, kSourceMouse = 1, kSourceTouchpad = 2;
float s_touchpadRestX, s_touchpadRestY;
/* A touch's actions: the pointer pressed, moved, let go (the touch script's); a finger landing, moving,
 * lifting, taken away (TouchPointer.java's), which pointerTick turns into those by what is under it. */
const int kTouchDown = 0, kTouchMove = 1, kTouchUp = 2;
const int kFingerDown = 3, kFingerMove = 4, kFingerUp = 5, kFingerCancel = 6;
const int kPointerQueue = 32;

SDL_Mutex*   s_touchMutex;
PointerInput s_pointerQueue[kPointerQueue];
int          s_pointerCount;
int          s_pointerHanded;  // of them, the first ones the game's thread is at now (pointerTick)
bool         s_touchHeld;
int          s_mouseButtons;

nfs::s32 clampAxis(nfs::s32 value, nfs::s32 low, nfs::s32 high)
{
    return value < low ? low : (value > high ? high : value);
}

/* The player is driving: a race is up, its menu is not open over it
 * (0x4bc680 keeps [0x7a3d10] set while it is), and what is on the screen is
 * not a replay.  A replay is a race as far as the game is concerned -- the same
 * loop, the same cars, the same HUD -- but nobody is driving: the player's
 * hands are for the replay's own bar, which is worked with the pointer, and for
 * the camera.  The game says which it is in [0x6fd3a0]: 0 a race, 1 split
 * screen, 2 a replay, as 0x4bcb00 sets it while it plays one back. */
bool playerDriving(nfs::App* app)
{
    return nfs3hp::raceIsRunning() && app->getMemory<nfs::u32>(0x7a3d10) == 0
        && gameSettings(app).replayMode != 2;
}

/* NFS3Activity's say in something, by the name of its method taking a boolean;
 * from the game thread, which SDL has attached to the VM.  False while there
 * is no activity to tell yet. */
bool tellActivity(const char* method, bool value)
{
#ifdef __ANDROID__
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return false;
    jclass cls = env->GetObjectClass(activity);
    jmethodID id = env->GetMethodID(cls, method, "(Z)V");
    if (id)
        env->CallVoidMethod(activity, id, jboolean(value ? JNI_TRUE : JNI_FALSE));
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
#else
    (void)method;
    (void)value;
#endif
    return true;
}

bool frontEndTakingText(nfs::App* app);

/* What a finger on the menus is doing: nothing yet decided (landed, not moved past its slop), pressing the
 * pointer (a drag, or held still past kFingerHoldMs), scrolling a list, swiping the screen's 3D model to the
 * next or the last of its list (the car's, the opponent's, the track's), or only pointing. */
enum class FingerUse
{
    None,
    Landed,
    Pressing,
    Scrolling,
    Swiping,
    Pointing,
};
// Where a finger was along a list, and when: how fast it went as it lifted.
struct FingerAt
{
    Uint64 ns;
    nfs::s32 y;
};
const int kFingerTrail = 8;
struct Finger
{
    FingerUse use = FingerUse::None;
    // All on the menus' 640x480: where it landed and where it was last counted along a list or a swipe; how far
    // it may wander and still tap (the phone's own touch slop), and a millimetre of the screen.
    nfs::s32 downX = 0, downY = 0, lastY = 0, lastX = 0;
    nfs::s32 slop = 8;
    float mm = 4.0f;
    // Where the picture stood as it landed: its whole gesture is placed on that.  A press off a text's line puts
    // the keyboard away, and the picture sliding back down under a still finger was taken for the finger moving,
    // which lost the tap on the box's Ok or Cancel.
    int rectX = 0, rectY = 0, rectW = 0, rectH = 0;
    Uint64 downMs = 0;
    nfs::u32 list = 0;      // the list it landed on (an open cascade's, drop list's or select list's item), or 0
    bool caught = false;    // it landed on that list as it was still rolling: it stops it, and clicks nothing
    nfs::u32 carousel = 0;  // the drop list a swipe steps (carouselList), where it landed on nothing that works
    bool swiped = false;    // the swipe has stepped it
    // Landed on nothing that works: the nearest point of the nearest item that does, where a tap or a hold
    // goes; and how far a hold took it from the finger, which it keeps while it drags.
    bool nearFound = false;
    nfs::s32 nearX = 0, nearY = 0;
    nfs::s32 shiftX = 0, shiftY = 0;
    FingerAt trail[kFingerTrail];
    int trailTaken = 0;
};
Finger s_finger;
// How long a finger rests before it presses and holds; how far it slides along a list for each line, on the
// menus' 640x480.  How far, in millimetres of the screen, a finger that lands on nothing that works reaches
// for the nearest item that does, a swipe goes for each step and at least for one.
const Uint64 kFingerHoldMs = 250;
const nfs::s32 kFingerLine = 16;
const float kFingerReachMm = 10.0f, kSwipeStepMm = 12.0f, kSwipeLeastMm = 3.0f;

/* The phone's own measure `name` (NFS3Activity: NFS_TOUCH_SLOP, its touch slop in the screen's pixels;
 * NFS_PIXELS_PER_MM), or `otherwise` where it is not given. */
float phoneMeasure(const char* name, float otherwise)
{
    const char* given = SDL_getenv(name);
    const float value = given != nullptr ? float(SDL_atof(given)) : 0.0f;
    return value > 0.0f ? value : otherwise;
}
/* A list let go of as the finger slid along it rolls on and slows, as a phone's lists do: how fast it
 * goes (on the menus' 640x480 a second, later lines for more than 0) and the part of a line it has gone. */
struct Fling
{
    nfs::u32 list = 0;
    float speed = 0, rest = 0;
    Uint64 lastNs = 0;
};
Fling s_fling;
// How far back a finger's speed is taken as it lifts; how fast it must go for the list to roll on, and the
// fastest the list rolls; how quickly the list slows (its speed falls by e each 1/kFlingSlowing of a second),
// and how slow it may go before it stops.
const Uint64 kFlingTrailNs = 100 * SDL_NS_PER_MS;
const float kFlingLeast = 120.0f, kFlingFastest = 2400.0f;
const float kFlingSlowing = 2.5f, kFlingSlowest = 40.0f;

/* A list rolling on: as far as it went since the last frame, in whole lines; it stops where it slows enough,
 * where it reaches its end or goes away, and in a race. */
void flingTick(bool driving)
{
    if (s_fling.list == 0)
        return;
    if (driving || nfs3hp::port::buttons::listScrollEnded())
    {
        s_fling.list = 0;
        return;
    }
    const Uint64 now = SDL_GetTicksNS();
    const float seconds = float(double(now - s_fling.lastNs) / double(SDL_NS_PER_SECOND));
    s_fling.lastNs = now;
    const float slowed = std::exp(-kFlingSlowing * seconds);
    s_fling.rest += s_fling.speed * (1.0f - slowed) / kFlingSlowing;
    s_fling.speed *= slowed;
    const int lines = int(s_fling.rest / float(kFingerLine));
    if (lines != 0)
    {
        nfs3hp::port::buttons::scrollListBy(s_fling.list, lines);
        s_fling.rest -= float(lines * kFingerLine);
    }
    if (std::fabs(s_fling.speed) < kFlingSlowest)
        s_fling.list = 0;
}

/* Where the finger is along its list now. */
void fingerTrail(Finger& f, nfs::s32 y)
{
    f.trail[f.trailTaken % kFingerTrail] = {SDL_GetTicksNS(), y};
    ++f.trailTaken;
}

/* The finger lifting at `y` off the list it slid along: how fast it went over its last kFlingTrailNs, on the
 * menus' 640x480 a second, down for more than 0; 0 where it had stopped. */
float fingerSpeed(const Finger& f, nfs::s32 y)
{
    const Uint64 now = SDL_GetTicksNS();
    const FingerAt* from = nullptr;
    for (int i = 1; i <= kFingerTrail && i <= f.trailTaken; ++i)
    {
        const FingerAt& at = f.trail[(f.trailTaken - i) % kFingerTrail];
        if (now - at.ns > kFlingTrailNs)
            break;
        from = &at;
    }
    if (from == nullptr || now - from->ns < 8 * SDL_NS_PER_MS)
        return 0.0f;
    return float(y - from->y) * float(SDL_NS_PER_SECOND) / float(now - from->ns);
}
// A tap's press, let go on the next frame so that it is a poll of its own; when it was made; how long it lasts at
// least on a replay, whose bar looks at the button 32 times a second (simviews::panelPointer): longer than from
// one look to the next.
bool s_releaseTap = false;
Uint64 s_tapMs = 0;
const Uint64 kReplayPressMs = 48;
// The last pointer was a finger's: the game's cursor is not drawn.
bool s_fingerDrives = false;

/* Whether a finger landing on a widget of type `type` takes it up at once: a slider, the colour pickers --
 * they follow the pointer while it is held.  Not the HUD editor's elements, which follow it too: pressed as the
 * finger lands, the editor would take up the element chosen before (hudEditorDrag), so they wait for the hold. */
bool takenUpAtOnce(nfs::s32 type)
{
    using namespace nfs3hp::menu;
    return type == kSlider || type == kCarColours || type == kColourWheel;
}

/* The line the game's name box types into, in the 640x480 its menus are laid
 * out in, as 0x444350 draws its frame.  The box itself is four floats at
 * 0x661050 -- top, left, bottom, right -- that 0x444c20 fits around its text
 * as it opens it; the line is centred across it, as wide as [0x661070] (the
 * widest letter times the letters a name can have, and the cursor, 240 at
 * most), and 20 tall from one above the text, which sits 90 above the box's
 * bottom (the -30 and -60 at 0x538b08).  A finger is no cursor, so the line
 * reaches a little way beyond itself -- short of the prompt above it and of
 * Ok and Cancel below. */
bool textFieldRect(nfs::App* app, nfs::s32& left, nfs::s32& top,
                   nfs::s32& right, nfs::s32& bottom)
{
    const float boxLeft = app->getMemory<float>(0x661054), boxRight = app->getMemory<float>(0x66105c);
    const float boxBottom = app->getMemory<float>(0x661058);
    const nfs::s32 width = nfs::s32(app->getMemory<nfs::u32>(0x661070));
    if (!(boxRight > boxLeft) || width <= 0 || width > 640)
        return false;
    left = nfs::s32(boxLeft) + (nfs::s32(boxRight - boxLeft) - width) / 2;
    right = left + width;
    top = nfs::s32(boxBottom - 90) - 1;
    bottom = top + 20;
    return true;
}

bool inTextField(nfs::App* app, nfs::s32 x, nfs::s32 y)
{
    nfs::s32 left, top, right, bottom;
    return textFieldRect(app, left, top, right, bottom)
        && x >= left - 10 && x <= right + 10 && y >= top - 10 && y <= bottom + 10;
}

bool chatPanelOpen(nfs::App* app);

/* The network chat's message box -- the messages and the line typed under them -- in the menus' 640x480, as the
 * panel draws it each frame (native_frontend_menulists.cpp, kBoxLeft and on): beside the lobby's players, or over
 * a network race's pause.  Only while the panel is open: the same words serve other screens otherwise.  Over a
 * race the 640x480 is stretched across the whole picture (port_draw2d.cpp, the quads over a race), while the
 * cursor counts in the picture's pixels; in the lobby both are the menus' 640x480. */
bool chatBoxRect(nfs::App* app, nfs::s32& left, nfs::s32& top, nfs::s32& right, nfs::s32& bottom)
{
    if (!chatPanelOpen(app))
        return false;
    left = nfs::s32(app->getMemory<nfs::u32>(0x5f3fbc));
    right = nfs::s32(app->getMemory<nfs::u32>(0x5f3fb8));
    top = nfs::s32(app->getMemory<nfs::u32>(0x5f3fc4));
    bottom = nfs::s32(app->getMemory<nfs::u32>(0x5f3fc0));
    return right > left && bottom > top && bottom <= 480;
}

/* Whether the chat takes what is typed now, rather than a name box over it: the panel open, nobody driving. */
bool chatTyping(nfs::App* app)
{
    return !playerDriving(app) && !frontEndTakingText(app) && chatPanelOpen(app);
}

/* A press on the picture while the name box is up: on its line the phone's
 * keyboard comes up, anywhere else it goes away (NFS3Activity.onTextFieldTap).
 * The chat the same by its message box, which raises no keyboard of itself
 * (textEntryTick): the panel stands open over the lobby and the pause, where
 * a keyboard nobody asked for would hide it.  The press goes on to the game
 * either way. */
/* A press from the cursor's bounds into the 640x480 the boxes are laid out in: the same in the menus, the
 * picture's pixels over a race, where that 640x480 is stretched across it (chatBoxRect). */
bool pressIn640(nfs::App* app, nfs::s32 x, nfs::s32 y, nfs::s32& boxX, nfs::s32& boxY)
{
    const nfs::s32 lowX = nfs::s32(app->getMemory<nfs::u32>(0x5f38e0)), lowY = nfs::s32(app->getMemory<nfs::u32>(0x5f38e4));
    const nfs::s32 highX = nfs::s32(app->getMemory<nfs::u32>(0x5f38e8));
    const nfs::s32 highY = nfs::s32(app->getMemory<nfs::u32>(0x5f38ec));
    if (highX <= lowX || highY <= lowY)
        return false;
    boxX = nfs::s32((int64_t(x) - lowX) * 640 / (highX - lowX));
    boxY = nfs::s32((int64_t(y) - lowY) * 480 / (highY - lowY));
    return true;
}

void textFieldPress(nfs::App* app, nfs::s32 x, nfs::s32 y)
{
    nfs::s32 boxX, boxY;
    if (frontEndTakingText(app))
    {
        // The name box over a race's pause (the replay's name) is stretched as the chat is.
        const bool inside = pressIn640(app, x, y, boxX, boxY) && inTextField(app, boxX, boxY);
        SDL_Log("[TEXT] press at %d,%d %s the name's line", int(x), int(y), inside ? "on" : "off");
        tellActivity("onTextFieldTap", inside);
        return;
    }
    nfs::s32 left, top, right, bottom;
    if (!chatTyping(app) || !chatBoxRect(app, left, top, right, bottom) || !pressIn640(app, x, y, boxX, boxY))
        return;
    const bool inside = boxX >= left - 10 && boxX <= right + 10 && boxY >= top - 10 && boxY <= bottom + 10;
    SDL_Log("[TEXT] press at %d,%d (%d,%d of 640x480) %s the chat's box %d..%d across, %d..%d down", int(x), int(y),
            int(boxX), int(boxY), inside ? "on" : "off", int(left), int(right), int(top), int(bottom));
    tellActivity("onTextFieldTap", inside);
}

void pointerTick(nfs::App* app)
{
    if (!s_touchMutex)
        return;
    const bool driving = playerDriving(app);
    if (s_releaseTap)
    {
        const bool replay = nfs3hp::raceIsRunning() && !driving && app->getMemory<nfs::u32>(0x7a3d10) == 0;
        if (replay && SDL_GetTicks() - s_tapMs < kReplayPressMs)
            return;
        nfs::Mouse::pressPointer(0, false);
        s_touchHeld = false;
        s_releaseTap = false;
    }
    if (driving)
        s_finger.use = FingerUse::None;
    // A finger resting where it landed presses and holds: an arrow repeats, a button stays down -- the nearest
    // that works where it is on nothing that does.  Not on a list, where a press would choose a line the finger
    // may only be about to slide.
    if (s_finger.use == FingerUse::Landed && s_finger.list == 0 && SDL_GetTicks() - s_finger.downMs >= kFingerHoldMs
        && !s_touchHeld)
    {
        Finger& f = s_finger;
        if (f.nearFound)
        {
            nfs::Mouse::movePointer(f.nearX - nfs::s32(app->getMemory<nfs::u32>(0x5f38f0)),
                                    f.nearY - nfs::s32(app->getMemory<nfs::u32>(0x5f38f4)));
            f.shiftX = f.nearX - f.downX;
            f.shiftY = f.nearY - f.downY;
        }
        nfs::Mouse::pressPointer(0, true);
        s_touchHeld = true;
        f.use = FingerUse::Pressing;
    }
    /* On the race's loading screen a tap is a click and nothing more: it hurries the loading bar
     * (graphics::loadingProgress), and is not handed to the game, whose queue would keep it for
     * the race to find. */
    const bool loading = nfs3hp::loadingScreenUp();
    if (driving && s_touchHeld)
    {
        nfs::Mouse::pressPointer(0, false);
        s_touchHeld = false;
    }
    flingTick(driving);
    SDL_LockMutex(s_touchMutex);
    const bool none = s_pointerCount == 0;
    SDL_UnlockMutex(s_touchMutex);
    if (none)
        return;

    int rectX, rectY, rectW, rectH, pictureW, pictureH;
    if (!nfs3hp::port::driver::screenRect(rectX, rectY, rectW, rectH, pictureW, pictureH))
        return;
    (void)pictureW;
    (void)pictureH;
    /* The cursor counts in whatever space the game gave it, which is the whole
     * of the picture in a race and the 640x480 its menus are laid out in --
     * 0x4352d0 sets the bounds either way.  So a touch is placed in those
     * bounds rather than in pixels of the picture, and follows the menus
     * wherever they are drawn. */
    const nfs::s32 lowX = nfs::s32(app->getMemory<nfs::u32>(0x5f38e0));
    const nfs::s32 lowY = nfs::s32(app->getMemory<nfs::u32>(0x5f38e4));
    const nfs::s32 highX = nfs::s32(app->getMemory<nfs::u32>(0x5f38e8));
    const nfs::s32 highY = nfs::s32(app->getMemory<nfs::u32>(0x5f38ec));
    /* The HUD editor over a split screen keeps a drag's pointer in the half its element belongs to, by bounds
     * that are less high than the picture (hudEditorDrag): a touch is still placed on the whole picture, and
     * then kept in them.  Round an element as high as its half they close; the touch is taken all the same, or
     * the lift that ends the drag, and with it these bounds, would never come. */
    nfs::s32 topY = lowY, bottomY = highY;
    if (gameSettings(app).playMode == 1 && nfs3hp::raceIsRunning()
        && highX == nfs::s32(app->getMemory<nfs::u32>(0x7cdac8)))
    {
        topY = 0;
        bottomY = nfs::s32(app->getMemory<nfs::u32>(0x7cdacc));
    }
    if (highX <= lowX || bottomY <= topY)
        return;

    SDL_LockMutex(s_touchMutex);
    // Never the last place: a lift that comes meanwhile takes it when all are full (queuePointer).
    const int count = std::min(s_pointerCount, kPointerQueue - 1);
    PointerInput inputs[kPointerQueue];
    SDL_memcpy(inputs, s_pointerQueue, count * sizeof(PointerInput));
    s_pointerHanded = count;
    SDL_UnlockMutex(s_touchMutex);

    /* Where the game has the cursor now; from here on it is followed in step
     * with what it is told, since it only catches up when the game next reads
     * the queue -- once for everything handed over this frame. */
    nfs::s32 atX = clampAxis(nfs::s32(app->getMemory<nfs::u32>(0x5f38f0)), lowX, highX);
    nfs::s32 atY = clampAxis(nfs::s32(app->getMemory<nfs::u32>(0x5f38f4)), lowY, highY);

    int taken = 0;
    for (; taken < count; ++taken)
    {
        const PointerInput& input = inputs[taken];
        if (input.source == kSourceTouchpad)
        {
            s_fingerDrives = false;
            if (driving)
                continue;
            s_touchpadRestX += input.x;
            s_touchpadRestY += input.y;
            const nfs::s32 moveX = nfs::s32(s_touchpadRestX), moveY = nfs::s32(s_touchpadRestY);
            s_touchpadRestX -= float(moveX);
            s_touchpadRestY -= float(moveY);
            const nfs::s32 toX = clampAxis(atX + moveX, lowX, highX), toY = clampAxis(atY + moveY, lowY, highY);
            nfs::Mouse::movePointer(toX - atX, toY - atY);
            atX = toX;
            atY = toY;
            const bool down = (input.buttons & 1) != 0;
            if (s_tracePointer)
                SDL_Log("[POINTER] touchpad %+.0f,%+.0f button %s -> cursor %d,%d of %dx%d", input.x, input.y,
                        down ? "down" : "up", int(toX), int(toY), int(highX), int(highY));
            if (down && !s_touchHeld)
            {
                textFieldPress(app, toX, toY);
                nfs::Mouse::pressPointer(0, true);
                s_touchHeld = true;
                ++taken;
                break;  // as for a finger: the release waits for the next frame
            }
            if (!down && s_touchHeld)
            {
                nfs::Mouse::pressPointer(0, false);
                s_touchHeld = false;
            }
            continue;
        }
        const bool touch = input.source == kSourceTouch;
        if (touch && loading)
        {
            if (input.action == kTouchDown || input.action == kFingerUp)
                nfs::Mouse::notePress();
            continue;
        }
        if (touch && driving)
            continue;
        int onX = rectX, onY = rectY, onW = rectW, onH = rectH;
        if (touch && input.action == kFingerDown)
        {
            s_finger.rectX = rectX;
            s_finger.rectY = rectY;
            s_finger.rectW = rectW;
            s_finger.rectH = rectH;
        }
        else if (touch && input.action > kFingerDown && s_finger.rectW > 0 && s_finger.rectH > 0)
        {
            onX = s_finger.rectX;
            onY = s_finger.rectY;
            onW = s_finger.rectW;
            onH = s_finger.rectH;
        }
        nfs::s32 toX = clampAxis(
            lowX + nfs::s32(SDL_lround(double(input.x - onX) * double(highX - lowX) / double(onW))), lowX, highX);
        nfs::s32 toY = clampAxis(
            topY + nfs::s32(SDL_lround(double(input.y - onY) * double(bottomY - topY) / double(onH))), lowY, highY);
        if (touch && input.action >= kFingerDown)
        {
            s_fingerDrives = true;
            Finger& f = s_finger;
            const auto moveTo = [&](nfs::s32 x, nfs::s32 y) {
                nfs::Mouse::movePointer(x - atX, y - atY);
                atX = x;
                atY = y;
            };
            if (input.action == kFingerDown)
            {
                /* The button still held for a finger whose lift was lost: let go where the pointer stands, a
                 * poll of its own, and this finger lands on the next frame. */
                if (s_touchHeld && !s_releaseTap)
                {
                    nfs::Mouse::pressPointer(0, false);
                    s_touchHeld = false;
                    break;
                }
                textFieldPress(app, toX, toY);
                moveTo(toX, toY);
                /* Over a race the pointer goes by the picture's pixels, the pause menu's items lie on 640x480, and a
                 * replay's bar and a network game's chat take the finger where no item is: there only a slider is
                 * looked for, with the menu open, and every tap stays where it landed. */
                const bool race = nfs3hp::raceIsRunning();
                nfs::s32 itemX = toX, itemY = toY;
                nfs::s32 type = -1;
                if (!race)
                    type = nfs3hp::port::loop::widgetUnderPoint(app, toX, toY);
                else if (app->getMemory<nfs::u32>(0x7a3d10) != 0 && pressIn640(app, toX, toY, itemX, itemY)
                         && nfs3hp::port::loop::widgetUnderPoint(app, itemX, itemY) == nfs3hp::menu::kSlider)
                    type = nfs3hp::menu::kSlider;
                f.downX = toX;
                f.downY = toY;
                f.lastX = toX;
                f.lastY = toY;
                f.downMs = SDL_GetTicks();
                // The phone's own measures, on the menus' 640x480 as they are drawn now.
                const float menuPerPixel = float(bottomY - topY) / float(rectH);
                f.slop = std::max<nfs::s32>(
                    4, nfs::s32(SDL_lroundf(phoneMeasure("NFS_TOUCH_SLOP", 24.0f) * menuPerPixel)));
                f.mm = phoneMeasure("NFS_PIXELS_PER_MM", 16.0f) * menuPerPixel;
                f.shiftX = f.shiftY = 0;
                f.swiped = false;
                // A finger landing stops a list rolling on; landing on that list it does nothing else.
                f.list = race ? 0 : nfs3hp::port::loop::listUnderPoint(app, toX, toY);
                f.caught = f.list != 0 && f.list == s_fling.list;
                s_fling.list = 0;
                f.trailTaken = 0;
                fingerTrail(f, toY);
                // On nothing that works: a tap or a hold goes to the nearest item that does, a swipe steps the
                // screen's 3D model.
                const bool works = f.list != 0 || nfs3hp::port::loop::worksUnderFinger(type);
                f.nearFound = !race && !works && nfs3hp::port::loop::nearestWorkingItem(
                    app, toX, toY, nfs::s32(SDL_lroundf(kFingerReachMm * f.mm)), f.nearX, f.nearY);
                f.carousel = race || works ? 0 : nfs3hp::port::loop::carouselList(app);
                if (s_tracePointer)
                    SDL_Log("[POINTER] finger down at %d,%d on a widget of type %d%s%s, slop %d, %.1f a mm", int(toX),
                            int(toY), int(type), f.list != 0 ? ", a list" : "",
                            f.nearFound ? ", an item near" : "", int(f.slop), double(f.mm));
                if (takenUpAtOnce(type) && !s_touchHeld)
                {
                    nfs::Mouse::pressPointer(0, true);
                    s_touchHeld = true;
                    f.use = FingerUse::Pressing;
                    ++taken;
                    break;  // the press is a poll of its own
                }
                f.use = FingerUse::Landed;
                /* The landing is a poll of its own: a dialog highlights the button under the pointer as it is drawn
                 * and reads the mouse after, so a finger down and up within a frame would press the button
                 * highlighted before. */
                ++taken;
                break;
            }
            if (input.action == kFingerMove)
            {
                if (f.use == FingerUse::Landed)
                {
                    const nfs::s32 dx = toX - f.downX, dy = toY - f.downY;
                    if (dx * dx + dy * dy > f.slop * f.slop)
                    {
                        if (f.list != 0 && dy * dy > dx * dx)
                        {
                            f.use = FingerUse::Scrolling;
                            nfs3hp::port::buttons::scrollListBy(f.list, 0);
                        }
                        else if (f.carousel != 0 && dx * dx > dy * dy)
                            f.use = FingerUse::Swiping;
                        else
                            f.use = FingerUse::Pointing;
                    }
                }
                if (f.use == FingerUse::Pressing)
                    moveTo(clampAxis(toX + f.shiftX, lowX, highX), clampAxis(toY + f.shiftY, lowY, highY));
                else if (f.use == FingerUse::Pointing)
                    moveTo(toX, toY);
                else if (f.use == FingerUse::Swiping)
                {
                    // The model follows the finger, a step for each kSwipeStepMm: to the left the next.
                    const nfs::s32 step = std::max<nfs::s32>(f.slop, nfs::s32(SDL_lroundf(kSwipeStepMm * f.mm)));
                    int steps = 0;
                    for (; toX - f.lastX <= -step; f.lastX -= step)
                        ++steps;
                    for (; toX - f.lastX >= step; f.lastX += step)
                        --steps;
                    if (steps != 0)
                    {
                        nfs3hp::port::buttons::stepDropList(f.carousel, steps);
                        f.swiped = true;
                    }
                }
                else if (f.use == FingerUse::Scrolling)
                {
                    // The lines follow the finger, a line for each kFingerLine: up the list shows the lines after.
                    // The pointer stays where the finger landed.
                    int lines = 0;
                    for (; toY - f.lastY <= -kFingerLine; f.lastY -= kFingerLine)
                        ++lines;
                    for (; toY - f.lastY >= kFingerLine; f.lastY += kFingerLine)
                        --lines;
                    if (lines != 0)
                        nfs3hp::port::buttons::scrollListBy(f.list, lines);
                    fingerTrail(f, toY);
                }
                continue;
            }
            // Lifted or taken away.
            const FingerUse was = f.use;
            f.use = FingerUse::None;
            if (was == FingerUse::Swiping && input.action == kFingerUp)
            {
                // A short swipe that stepped nothing yet steps once, the way it went.
                const nfs::s32 dx = toX - f.downX;
                if (!f.swiped && (dx < 0 ? -dx : dx) >= nfs::s32(SDL_lroundf(kSwipeLeastMm * f.mm)))
                    nfs3hp::port::buttons::stepDropList(f.carousel, dx < 0 ? 1 : -1);
            }
            else if (was == FingerUse::Scrolling && input.action == kFingerUp)
            {
                // Let go as it slid: the list rolls on the way the finger went, from the part of a line it had
                // gone.
                float speed = -fingerSpeed(f, toY);
                if (std::fabs(speed) >= kFlingLeast)
                {
                    speed = speed > kFlingFastest ? kFlingFastest : speed < -kFlingFastest ? -kFlingFastest : speed;
                    s_fling = {f.list, speed, float(f.lastY - toY), SDL_GetTicksNS()};
                    nfs3hp::port::buttons::scrollListBy(f.list, 0);
                }
                if (s_tracePointer)
                    SDL_Log("[POINTER] list let go at %.0f a second%s", double(speed),
                            s_fling.list != 0 ? ", rolling on" : "");
            }
            else if (was == FingerUse::Pressing && s_touchHeld)
            {
                moveTo(clampAxis(toX + f.shiftX, lowX, highX), clampAxis(toY + f.shiftY, lowY, highY));
                nfs::Mouse::pressPointer(0, false);
                s_touchHeld = false;
            }
            else if (was == FingerUse::Landed && input.action == kFingerUp && !f.caught && !s_touchHeld)
            {
                // A tap: a click where it landed (or on the nearest item that works, where it landed on nothing
                // that does), let go on the next frame.
                if (f.nearFound)
                    moveTo(f.nearX, f.nearY);
                nfs::Mouse::pressPointer(0, true);
                s_touchHeld = true;
                s_releaseTap = true;
                s_tapMs = SDL_GetTicks();
                ++taken;
                break;
            }
            continue;
        }
        if (!touch)
            s_fingerDrives = false;
        if (touch && input.action == kTouchDown && !s_touchHeld)
        {
            textFieldPress(app, toX, toY);
        }
        // Preserve the actual hit point: name text can be covered by a dropdown.
        nfs::Mouse::movePointer(toX - atX, toY - atY);
        atX = toX;
        atY = toY;
        if (s_tracePointer)
        {
            if (touch)
                SDL_Log("[POINTER] finger %s window %.0f,%.0f -> cursor %d,%d of %dx%d",
                        input.action == kTouchDown ? "down" : (input.action == kTouchUp ? "up" : "move"),
                        input.x, input.y, int(toX), int(toY), int(highX), int(highY));
            else
                SDL_Log("[POINTER] mouse buttons %d window %.0f,%.0f -> cursor %d,%d of %dx%d",
                        input.buttons, input.x, input.y, int(toX), int(toY), int(highX), int(highY));
        }
        if (touch)
        {
            if (input.action == kTouchDown && !s_touchHeld)
            {
                nfs::Mouse::pressPointer(0, true);
                s_touchHeld = true;
                ++taken;
                break;  // the release waits for the next frame, so the press is its own poll
            }
            if (input.action == kTouchUp && s_touchHeld)
            {
                nfs::Mouse::pressPointer(0, false);
                s_touchHeld = false;
            }
            continue;
        }
        bool pressed = false;
        for (int button = 0; button < 3; ++button)
        {
            const int bit = 1 << button;
            if ((input.buttons ^ s_mouseButtons) & bit)
            {
                const bool down = (input.buttons & bit) != 0;
                nfs::Mouse::pressPointer(nfs::u32(button), down);
                pressed = pressed || down;
            }
        }
        s_mouseButtons = input.buttons;
        if (pressed)
        {
            ++taken;
            break;  // likewise
        }
    }

    SDL_LockMutex(s_touchMutex);
    s_pointerHanded = 0;
    s_pointerCount -= taken;
    if (s_pointerCount > 0)
        SDL_memmove(s_pointerQueue, s_pointerQueue + taken, s_pointerCount * sizeof(PointerInput));
    SDL_UnlockMutex(s_touchMutex);
}

/* One step of a pointer, from the Android UI thread.  A move that follows
 * another move of the same pointer, with nothing in between, replaces it: only
 * the last place reached matters, and a queue that filled up would drop the
 * release at the end of it.  Not one the game's thread is at: what replaced it
 * would go with it, unseen.  In a full queue a finger's lift takes the last
 * place all the same: one lost would leave the button held. */
void queuePointer(const PointerInput& input)
{
    if (!s_touchMutex)
        return;
    SDL_LockMutex(s_touchMutex);
    if (input.source == kSourceTouchpad && s_pointerCount > s_pointerHanded)
    {
        /* The touchpad counts how far, so its moves add up instead. */
        PointerInput& last = s_pointerQueue[s_pointerCount - 1];
        if (last.source == kSourceTouchpad && last.buttons == input.buttons)
        {
            last.x += input.x;
            last.y += input.y;
            SDL_UnlockMutex(s_touchMutex);
            return;
        }
    }
    else if (s_pointerCount > s_pointerHanded)
    {
        const PointerInput& last = s_pointerQueue[s_pointerCount - 1];
        const bool move = input.source == kSourceTouch ? input.action == kTouchMove || input.action == kFingerMove : true;
        const bool lastMove = last.source == kSourceTouch ? last.action == kTouchMove || last.action == kFingerMove : true;
        if (move && lastMove && last.source == input.source && last.buttons == input.buttons)
            --s_pointerCount;
    }
    const bool lift = input.source == kSourceTouch
                   && (input.action == kTouchUp || input.action == kFingerUp || input.action == kFingerCancel);
    if (s_pointerCount < kPointerQueue)
        s_pointerQueue[s_pointerCount++] = input;
    else if (lift)
        s_pointerQueue[kPointerQueue - 1] = input;
    SDL_UnlockMutex(s_touchMutex);
}

}  // namespace

/* Whether a finger is what moves the game's pointer, so its cursor is not drawn (port_draw2d's pointer):
 * set by a finger on the menus, cleared by a mouse or the touchpad, which need it. */
bool nfs3hp::fingerDrivesPointer()
{
    return s_fingerDrives;
}

namespace
{

void queueScreenTouch(int action, float x, float y)
{
    PointerInput input = {};
    input.source = kSourceTouch;
    input.action = action;
    input.x = x;
    input.y = y;
    queuePointer(input);
}

/* How far the finger slid on the touchpad, in window pixels, and whether it
 * holds the button. */
void queueTouchpad(float dx, float dy, int buttons)
{
    PointerInput input = {};
    input.source = kSourceTouchpad;
    input.action = kTouchMove;
    input.x = dx;
    input.y = dy;
    input.buttons = buttons & 1;
    queuePointer(input);
}

/* Where a real mouse is, in window pixels, and which of its buttons are down. */
void queueMouse(float x, float y, int buttons)
{
    PointerInput input = {};
    input.source = kSourceMouse;
    input.action = kTouchMove;
    input.x = x;
    input.y = y;
    input.buttons = buttons & 7;
    queuePointer(input);
}

#ifndef __ANDROID__
/* NFS_TOUCH_SCRIPT, desktop diagnostics: touches on the picture at set times, so
 * a run with no hand on the mouse walks the menus exactly the way a finger does
 * on a phone -- through queueScreenTouch, the same path.  "ms@x,y" taps pixel
 * x,y of the game's picture that many milliseconds after startup, and
 * "ms@key:Name" presses a key by its SDL name.  Steps are separated by ';' and
 * run in order.  Each run is logged as [TOUCHSCRIPT]. */
struct ScriptStep
{
    Uint64      at;
    bool        key;
    float       x, y;
    SDL_Keycode code;
};
std::vector<ScriptStep> s_script;
size_t s_scriptNext = 0;
int s_scriptLift = 0;  // frames until the tap or key in progress lifts
float s_scriptX = 0, s_scriptY = 0;
SDL_Keycode s_scriptKey = SDLK_UNKNOWN;  // the key held, if it is a key

void loadTouchScript()
{
    const char* text = SDL_getenv("NFS_TOUCH_SCRIPT");
    if (!text)
        return;
    std::string all(text);
    size_t start = 0;
    while (start < all.size())
    {
        size_t end = all.find(';', start);
        if (end == std::string::npos)
            end = all.size();
        const std::string step = all.substr(start, end - start);
        start = end + 1;
        const size_t at = step.find('@');
        if (at == std::string::npos)
            continue;
        ScriptStep s = {};
        s.at = Uint64(SDL_strtoull(step.substr(0, at).c_str(), nullptr, 10));
        const std::string what = step.substr(at + 1);
        if (what.compare(0, 4, "key:") == 0)
        {
            s.key = true;
            s.code = SDL_GetKeyFromName(what.substr(4).c_str());
            if (s.code == SDLK_UNKNOWN)
                continue;
        }
        else if (SDL_sscanf(what.c_str(), "%f,%f", &s.x, &s.y) != 2)
            continue;
        s_script.push_back(s);
    }
    SDL_Log("[TOUCHSCRIPT] %d steps", int(s_script.size()));
}

void pushScriptKey(SDL_Keycode code, bool down)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.timestamp = SDL_GetTicksNS();
    event.key.key = code;
    event.key.scancode = SDL_GetScancodeFromKey(code, nullptr);
    event.key.down = down;
    SDL_PushEvent(&event);
}

/* A key is held for a few frames like a tap: a race reads its keys once a frame
 * rather than from messages, and a press let go in the same frame never
 * registered there. */
void scriptTick()
{
    if (s_scriptLift > 0 && --s_scriptLift == 0)
    {
        if (s_scriptKey != SDLK_UNKNOWN)
            pushScriptKey(s_scriptKey, false);
        else
            queueScreenTouch(kTouchUp, s_scriptX, s_scriptY);
        s_scriptKey = SDLK_UNKNOWN;
    }
    if (s_scriptLift > 0 || s_scriptNext >= s_script.size() || SDL_GetTicks() < s_script[s_scriptNext].at)
        return;
    const ScriptStep& step = s_script[s_scriptNext++];
    if (step.key)
    {
        SDL_Log("[TOUCHSCRIPT] key %s", SDL_GetKeyName(step.code));
        pushScriptKey(step.code, true);
        s_scriptKey = step.code;
        s_scriptLift = 3;
        return;
    }
    int rectX, rectY, rectW, rectH, pictureW, pictureH;
    if (!nfs3hp::port::driver::screenRect(rectX, rectY, rectW, rectH, pictureW, pictureH))
        return;
    s_scriptX = float(rectX) + step.x * float(rectW) / float(pictureW);
    s_scriptY = float(rectY) + step.y * float(rectH) / float(pictureH);
    SDL_Log("[TOUCHSCRIPT] tap %.0f,%.0f of %dx%d", step.x, step.y, pictureW, pictureH);
    queueScreenTouch(kTouchDown, s_scriptX, s_scriptY);
    s_scriptLift = 3;
}
#endif

/* Which of the two on-screen layouts belongs on the screen, told to the Android
 * side each time it changes.  The player is driving while a race is up and its
 * menu is not open over it.  That menu is 0x4bc680's to open and close, once a
 * frame of the race: it sets [0x7a3d10] as the menu comes up and clears it as it
 * goes, and nothing else writes it.  (Not [0x559234], which reads as if it
 * should do: the game sets that one for its screens drawn at the race's own
 * resolution, the loading screen among them, and it stays set for the whole of a
 * race that was never paused.)  So the controls follow the game instead of the
 * player pressing a button to say which of the two they are looking at. */
void layoutTick(nfs::App* app)
{
    static int last = -1;
    // Not while the loading screen is still up: nothing to drive yet.
    const bool driving = playerDriving(app) && !nfs3hp::loadingScreenUp();
    /* The pads follow the same signal as the on-screen controls: their buttons
     * are the racing ones while a race is being driven, and the menu's -- one
     * to confirm, one to go back, the D-pad to move -- everywhere else, a
     * replay included.  With the menu open over a race the button that opened
     * it closes it too (Gamepad::Context::Pause). */
    const bool paused = nfs3hp::raceIsRunning() && app->getMemory<nfs::u32>(0x7a3d10) != 0;
    nfs::Gamepad::context(driving ? nfs::Gamepad::Context::Race
                            : paused ? nfs::Gamepad::Context::Pause : nfs::Gamepad::Context::Menu);
    if (last == int(driving))
        return;
#ifdef __ANDROID__
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return;  // nothing to tell yet; asked again next frame
    jclass cls = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(cls, "onGameDriving", "(Z)V");
    if (method)
        env->CallVoidMethod(activity, method, jboolean(driving ? JNI_TRUE : JNI_FALSE));
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
#endif
    SDL_Log("[LAYOUT] %s, screen %ux%u", driving ? "race" : "menu",
            unsigned(app->getMemory<nfs::u32>(0x7cdae0)), unsigned(app->getMemory<nfs::u32>(0x7cdae4)));
    last = int(driving);
}

/* Which of the racing layout's buttons player one's car has any use for: the
 * gears only with a manual gearbox, the spike strip only in a police car.  The
 * car is the one the game's first view follows (0x422bd0: [[0x5e10b0]+8]).
 * Its gearbox is its player's record's at +0x1c -- 1 automatic, 0 manual, the
 * car screen's Transmission list ("trans", 0x5561da) as kept for player one at
 * [0x6fd2d4], copied into the record for the race (0x49ad7c) and read by the
 * car when it shifts (0x43149a).  A police car carries bit 0x20 of its flags
 * byte at +0x200: the bit the game tells the siren from the horn by (0x43154e)
 * and picks the pause screen by (0x44d4fb). */
void raceControlsTick(nfs::App* app)
{
    static int s_last = -1;
    if (!nfs3hp::raceIsRunning())
    {
        s_last = -1;
        return;
    }
    const nfs::u32 view = app->getMemory<nfs::u32>(0x5e10b0);
    const nfs::u32 car = view ? nfs::u32(app->getMemory<nfs::u32>(view + 8)) : 0;
    if (!car)
        return;
    const nfs::u32 record = app->getMemory<nfs::u32>(car + 0x220);
    if (record < SETTINGS_ADDRESS(entries) || record >= SETTINGS_ADDRESS(entries) + 16 * 0x6c || (record - SETTINGS_ADDRESS(entries)) % 0x6c)
        return;
    const bool gears = nfs3hp::settingsAt<nfs::u32>(app, record + 0x1c) != 1;
    const bool spikes = (app->getMemory<nfs::u8>(car + 0x200) & 0x20) != 0;
    const int state = int(gears) | int(spikes) << 1;
    if (state == s_last)
        return;
#ifdef __ANDROID__
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return;  // asked again next frame
    jclass cls = env->GetObjectClass(activity);
    jmethodID method = env->GetMethodID(cls, "onRaceControls", "(ZZ)V");
    if (method)
        env->CallVoidMethod(activity, method, jboolean(gears ? JNI_TRUE : JNI_FALSE),
                            jboolean(spikes ? JNI_TRUE : JNI_FALSE));
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
#endif
    SDL_Log("[CONTROLS] gears %s, spike strip %s", gears ? "shown (manual)" : "hidden (automatic)",
            spikes ? "shown (police car)" : "hidden");
    s_last = state;
}

/* The phone's keyboard, raised by the game rather than by a button.
 *
 * The game puts up a little box to take a name -- a line of text with Ok and
 * Cancel -- and nothing in it takes focus: on a keyboard you simply type.  So
 * the box itself is the signal that typing is wanted, and the keyboard comes up
 * with it however it was opened, never beside a real keyboard (NFS3Activity);
 * a tap off the line puts it away and one on the line brings it back
 * (textFieldPress).  The network lobby's chat panel, open, takes typing too, in
 * the menus and over a race's pause.  Whichever way, the keyboard goes when the
 * typing does, and driving lowers it whatever else is true -- nothing types while
 * driving, and a keyboard left up over a race would be a keyboard nobody could
 * put away.
 *
 * The keyboard is the kind the text wants (androidInputType): a network address
 * or a phone number on the digits with a dot, a name or a word with no
 * suggestions -- each letter goes in as it is typed, and nothing corrects a
 * name -- a chat message as a message is typed anywhere.
 *
 * Android is asked on its own thread, which is where SDL's text input has to be
 * started and stopped from (nativeToggleKeyboard). */
enum class Typing
{
    None,
    Words,    // a name or a word: the game's line to type in
    Address,  // a network address or a phone number
    Message,  // the chat panel's line
};
// What is typed now, for nativeToggleKeyboard on Android's thread (textEntryTick keeps it).
std::atomic<int> s_typing{int(Typing::None)};
/* Whether the front end has its string box up -- "Please enter your name", a
 * line to type in and Ok and Cancel under it.
 *
 * Every screen that asks for a string asks through one function, 0x444c20:
 * it is handed the buffer, how long a string may be and what to call
 * afterwards, and it puts the box up.  What it sets is what this reads: a byte
 * at [0x558b10] that says a box of some kind is up, and [0x558b14] for which
 * kind -- 2 and 4 are the boxes that only ask a question, 3 is the one that
 * takes typing.  So the answer holds wherever the box was opened from: the
 * player's name in the race setup, the same name on the car screen, anything
 * else that asks for a word.  The items themselves were the wrong place to look
 * -- each screen hands its own handler out, and the first two the port watched
 * were the car screen's, which a player who renames themselves from the main
 * menu never touches. */
bool frontEndTakingText(nfs::App* app)
{
    return app->getMemory<nfs::u8>(0x558b10) != 0
        && app->getMemory<nfs::u32>(0x558b14) == 3;
}

/* Whether the network lobby's chat panel is open, taking what is typed (native_frontend_menulists.cpp, panelKey):
 * the panel there ([0x5556cc], its shape, none without a network game) and open ([0x555748]). */
bool chatPanelOpen(nfs::App* app)
{
    return app->getMemory<nfs::u16>(0x5556cc) != 0 && app->getMemory<nfs::u32>(0x555748) != 0;
}

/* What the game is taking typed now.  The line to type in keeps the buffer it was opened on ([0x558c58]): the
 * network address's or the phone number's take digits. */
Typing typingNow(nfs::App* app)
{
    if (playerDriving(app))
        return Typing::None;
    if (frontEndTakingText(app))
    {
        const nfs::u32 source = app->getMemory<nfs::u32>(0x558c58);
        return source == SETTINGS_ADDRESS(tcpAddress) || source == SETTINGS_ADDRESS(phoneNumber) ? Typing::Address
                                                                                                 : Typing::Words;
    }
    if (chatPanelOpen(app))
        return Typing::Message;
    return Typing::None;
}

void textEntryTick(nfs::App* app)
{
    static int last = -1;
    const int typing = int(typingNow(app));
    /* The keyboard stops just under the box typed in, wherever the game has it this frame -- its 640x480 covers
     * the whole picture, in the menus and stretched over a race (chatBoxRect): the chat's message box, or the
     * name box whole, its Ok and Cancel with it (its rectangle at 0x661050, textFieldRect). */
    {
        nfs::s32 left, top, right, bottom;
        float line = -1.f;
        if (Typing(typing) == Typing::Message && chatBoxRect(app, left, top, right, bottom))
            line = float(bottom + 4) / 480.f;
        else if ((Typing(typing) == Typing::Words || Typing(typing) == Typing::Address) && frontEndTakingText(app))
        {
            const float boxBottom = app->getMemory<float>(0x661058);
            if (boxBottom > 0.f && boxBottom <= 480.f)
                line = (boxBottom + 4.f) / 480.f;
        }
        nfs::Renderer::setKeyboardLine(line);
    }
    if (typing == last)
        return;
    s_typing = typing;
    /* From one kind of text straight to another: the keyboard goes, to come back as the new kind. */
    if (last > 0 && typing > 0 && !tellActivity("onTextEntry", false))
        return;  // asked again next frame
    /* The chat raises none of itself: a tap on its message box does (textFieldPress). */
    if (!tellActivity("onTextEntry", typing != 0 && Typing(typing) != Typing::Message))
        return;
    last = typing;
    static const char* const kTyped[] = {"typing over: keyboard down", "a name or a word", "an address",
                                         "a chat message"};
    nfs::s32 left, top, right, bottom;
    if (typing != 0 && frontEndTakingText(app) && textFieldRect(app, left, top, right, bottom))
        SDL_Log("[TEXT] %s is asked for; its line runs %d..%d across, %d..%d down", kTyped[typing], int(left),
                int(right), int(top), int(bottom));
    else
        SDL_Log("[TEXT] %s%s", kTyped[typing], typing != 0 ? " is asked for" : "");
}

/* The app in the background: the game's time stands still, but for a network
 * game under way (backgroundWatch), and one that ends meanwhile leaves nothing
 * for it to run on for.  Seen to as the app leaves and at every swap after. */
constexpr nfs::u32 kNetworkConnected = 0x7a22e0;  // 1 a modem, 2 a cable, 3 a network game under way
std::mutex s_awayLock;  // s_away, and the time stopped or not by it
bool s_away = false;

void timeWhileAway(nfs::App* app)
{
    const std::lock_guard<std::mutex> guard(s_awayLock);
    if (s_away)
        nfs::suspendTime(app->getMemory<nfs::u32>(kNetworkConnected) == 0);
}

void setAway(nfs::App* app, bool away)
{
    {
        const std::lock_guard<std::mutex> guard(s_awayLock);
        s_away = away;
        if (!away)
            nfs::suspendTime(false);
    }
    timeWhileAway(app);
}

void pushEscape(bool down)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.timestamp = SDL_GetTicksNS();
    event.key.scancode = SDL_SCANCODE_ESCAPE;
    event.key.key = SDLK_ESCAPE;
    event.key.down = down;
    SDL_PushEvent(&event);
}

/* Held a little while, as the back gesture holds it (NFS3Activity): the game
 * reads the key once a frame and a press shorter than that can go unseen. */
Uint32 SDLCALL releaseEscape(void*, SDL_TimerID, Uint32)
{
    pushEscape(false);
    return 0;
}

/* Since when the window has no focus, and when the app came back to a race that was being driven, in SDL's
 * milliseconds; 0 for neither, or once the race stands paused for it.  Written by backgroundWatch and by
 * nativeWindowFocus. */
std::atomic<Uint64> s_unfocusedAt{0}, s_returnedAt{0};

/* port: the game's own pause menu, opened with the game's own key, over a race whose player cannot drive: the
 * app is back from the background, or its window has lost the focus -- to the notification shade, a system
 * window, another app beside the game -- and the touch controls have let go.  On the way to the background the
 * focus goes first, so its loss counts only once it has lasted a while.  The phone's keyboard and the volume
 * panel take no focus.
 *
 * The same key closes the menu, so it is pressed only while the menu is not up, and not again while the game
 * may still be about to take the last press; and only where the game opens the menu with it: not over the
 * loading screen, where it abandons the load, over a replay, in the race's first ticks (raceloop::asked), as
 * the race ends, or in a race against another machine ([0x6fd3b0] 2 and more), which no one player may stop.
 * With the menu up the lost focus is done with: a floating window can keep it, and the race goes on when the
 * player says so. */
void pauseTick(nfs::App* app)
{
    constexpr nfs::u32 kPauseMenu = 0x7d36a0, kRaceOver = 0x7d369c, kRaceTick = 0x7d3684;
    constexpr nfs::s32 kFirstPauseTick = 0x140;
    constexpr Uint64 kUnfocusedMs = 250, kReturnedMs = 50;
    constexpr int kPressFrames = 60;
    static int s_pressFrames = 0;  // frames left for the game to take the last press
    static Uint64 s_pressedAt = 0;  // when that was: on its way as the app went to the background, it is lost
    if (nfs::timeSuspended())
        return;  // in the background nothing is pressed, and a press on its way waits too
    if (!nfs3hp::raceIsRunning())
    {
        s_returnedAt = 0;
        s_pressFrames = 0;
        return;
    }
    if (app->getMemory<nfs::u32>(kPauseMenu) != 0 || app->getMemory<nfs::u32>(0x7a3d10) != 0)
    {
        s_unfocusedAt = 0;
        s_returnedAt = 0;
        s_pressFrames = 0;
        return;
    }
    if (s_pressFrames > 0 && s_returnedAt <= s_pressedAt)
    {
        --s_pressFrames;
        return;
    }
    if (!playerDriving(app) || nfs3hp::loadingScreenUp() || gameSettings(app).playMode >= 2
        || app->getMemory<nfs::u32>(kRaceOver) != 0)
        return;
    if (app->getMemory<nfs::s32>(kRaceTick) < kFirstPauseTick)
    {
        s_returnedAt = 0;  // back in time for the start: the race goes on
        return;
    }
    const Uint64 unfocusedAt = s_unfocusedAt, returnedAt = s_returnedAt;
    const Uint64 now = SDL_GetTicks();
    const bool unfocused = unfocusedAt != 0 && now - unfocusedAt >= kUnfocusedMs;
    const bool returned = returnedAt != 0 && now - returnedAt >= kReturnedMs;
    if (!unfocused && !returned)
        return;
    SDL_Log("[PAUSE] the race paused: %s", unfocused ? "the window has no focus" : "back from the background");
    s_pressFrames = kPressFrames;
    s_pressedAt = now;
    pushEscape(true);
    SDL_AddTimer(150, releaseEscape, nullptr);
}

/* A race of two players on one screen under way, its loading and its pause
 * included, told to the Android side as it begins and ends: while it lasts each
 * pad keeps its player (NFS3Activity.onSplitScreenRacing). */
void splitScreenTick(nfs::App* app)
{
    static bool s_told = false;
    const bool racing = nfs3hp::raceIsRunning() && gameSettings(app).playMode == 1;
    if (racing != s_told && tellActivity("onSplitScreenRacing", racing))
        s_told = racing;
}

/* Every buffer swap: the finger and the mouse on the picture, which layout the
 * controls should be showing and which of the race's buttons, whether the pads'
 * keys go out, whether each pad keeps its player, a race its player cannot drive
 * paused, the phone's cornering, the pads' race vibration, the game's controls
 * and how each player steers. */
void onSwap(nfs::App* app)
{
    ++nfs3hp::s_swaps;
    timeWhileAway(app);
#ifndef __ANDROID__
    scriptTick();
#endif
    pointerTick(app);
    layoutTick(app);
    raceControlsTick(app);
    textEntryTick(app);
    splitScreenTick(app);
    pauseTick(app);
    phoneTick(app);
    nfs3hp::port::rumble::frame(app, playerDriving(app) && !nfs3hp::loadingScreenUp());
    controlsTick(app);
    steeringTick(app);
    viewTick(app);
    if (s_traceTicks)
        traceTicks(app);
    if (s_traceInput)
        traceInput(app);
}

/* The app to the background and back, on the thread that pumps the events.
 *
 * The game's time stands still in the background (nfs::suspendTime): before,
 * its timer went on counting while the game itself was stopped, and on the
 * player's return the race made up for every tick at once -- the opponents had
 * driven on meanwhile.  And a race the player was driving comes back paused
 * (pauseTick), as a PC game does when it loses the screen.
 *
 * With a network game under way, in its lobby as in its race, the time goes on:
 * a machine whose clock stood still answered no one, and the others waited for
 * it until the connection was given up.  The absent player's car rolls on with
 * nothing held (controls::playerAway).  Only a new picture -- the race's, the
 * menus' after it -- waits for the window (Renderer, createContext): the others
 * wait at their barriers then.  The pads' motors stop either way.
 *
 * The window's focus is not SDL's to tell here: nativeWindowFocus. */
bool s_pauseOnReturn = false;

bool SDLCALL backgroundWatch(void* userdata, SDL_Event* event)
{
    nfs::App* app = static_cast<nfs::App*>(userdata);
    if (event->type == SDL_EVENT_WILL_ENTER_BACKGROUND)
    {
        s_pauseOnReturn = playerDriving(app) && !nfs3hp::loadingScreenUp()
                       && gameSettings(app).playMode < 2;
        // The focus goes about now, and comes back just after the return.
        s_unfocusedAt = 0;
        s_returnedAt = 0;
        const bool connected = app->getMemory<nfs::u32>(kNetworkConnected) != 0;
        setAway(app, true);
        nfs3hp::controls::playerAway(true);
        nfs::Gamepad::suspendRumble(true);
        SDL_Log("[TIME] to the background%s", connected ? "; the network game goes on"
                                              : s_pauseOnReturn ? "; the race comes back paused" : "");
    }
    else if (event->type == SDL_EVENT_DID_ENTER_FOREGROUND)
    {
        setAway(app, false);
        nfs3hp::controls::playerAway(false);
        nfs::Gamepad::suspendRumble(false);
        if (s_pauseOnReturn)
        {
            s_pauseOnReturn = false;
            s_returnedAt = SDL_GetTicks();
        }
    }
    return true;
}
}

#ifdef __ANDROID__
#include <SDL3/SDL_system.h>
#include <SDL3/SDL.h>
#include <lib/renderer.h>
#include <jni.h>
#endif

static std::string getExeDirectory(const char* argv0)
{
    std::string path(argv0);
    for (auto& c : path)
        if (c == '\\') c = '/';
    auto pos = path.rfind('/');
    if (pos != std::string::npos)
        return path.substr(0, pos + 1);
    return "./";
}

#ifdef __ANDROID__
/* The launcher's text `name` (res/values), in the launcher's language; empty without one. */
static std::string launcherText(const char* name)
{
    std::string result;
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity)
        return result;
    env->PushLocalFrame(16);
    jclass cls = env->GetObjectClass(activity);
    jobject resources = env->CallObjectMethod(
        activity, env->GetMethodID(cls, "getResources", "()Landroid/content/res/Resources;"));
    jobject package = env->CallObjectMethod(activity, env->GetMethodID(cls, "getPackageName", "()Ljava/lang/String;"));
    const jint id = env->CallIntMethod(
        resources, env->GetMethodID(env->GetObjectClass(resources), "getIdentifier",
                                    "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)I"),
        env->NewStringUTF(name), env->NewStringUTF("string"), package);
    if (id != 0)
    {
        jstring text = static_cast<jstring>(
            env->CallObjectMethod(resources, env->GetMethodID(env->GetObjectClass(resources), "getString",
                                                              "(I)Ljava/lang/String;"), id));
        const char* chars = text ? env->GetStringUTFChars(text, nullptr) : nullptr;
        if (chars)
        {
            result = chars;
            env->ReleaseStringUTFChars(text, chars);
        }
    }
    if (env->ExceptionCheck())
        env->ExceptionClear();
    env->PopLocalFrame(nullptr);
    env->DeleteLocalRef(activity);
    return result;
}
#endif

int main(int argc, char* argv[])
{
#ifdef __ANDROID__
    /* There is no argv[1]/argv[2] on Android and argv[0] carries no directory
     * (SDL synthesizes it), so getExeDirectory()'s fallback would resolve to
     * the process cwd, not the app's data.  SDL_GetAndroidExternalStoragePath()
     * is Context.getExternalFilesDir() -- app-private but world-readable, which
     * is where the first-run import screen copies fedata/ and gamedata/
     * into.  There is no separate "CD" location on Android: both point here. */
    NFS2_USE(argc);
    NFS2_USE(argv);
    const char* dataPath = SDL_GetAndroidExternalStoragePath();
    if (!dataPath)
    {
        // The phone's storage is not there: said in the launcher's own words, and the launcher comes back.
        const std::string reason = SDL_GetError(), text = launcherText("error_external_storage");
        SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[DATA] no external storage: %s", reason.c_str());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "", text.empty() ? reason.c_str() : text.c_str(), nullptr);
        return 1;
    }
    nfs::File::setDataDirectory(dataPath);
    nfs::File::setCdDirectory(dataPath);
#else
    if (argc >= 3)
    {
        nfs::File::setDataDirectory(argv[1]);
        nfs::File::setCdDirectory(argv[2]);
    }
    else if (argc == 2)
    {
        nfs::File::setDataDirectory(argv[1]);
        nfs::File::setCdDirectory(argv[1]);
    }
    else
    {
        std::string exeDir = getExeDirectory(argv[0]);
        nfs::File::setDataDirectory(exeDir.c_str());
        nfs::File::setCdDirectory(exeDir.c_str());
    }
#endif
    nfs3hp::installMenuData();
    /* The game pumps its message queue from a arena thread, which is not
     * the thread SDL considers "main" on Android.  SDL only warns about
     * it, but the warning is a modal dialog that has to be dismissed on
     * every single launch.  Suppress the dialog rather than the check:
     * nothing downstream depends on it, and a real fix means moving the
     * pump onto the SDL main thread, which is a much larger change. */
    SDL_SetHint(SDL_HINT_ASSERT, "always_ignore");
    /* No poll sentinels.  On Android SDL_WaitEvent spins with them: each round
     * of its wait pumps events, the pump puts a sentinel on the queue, and
     * anything put on the queue wakes the waiter -- which is itself.  The
     * game's window thread waits in SDL_WaitEvent for good (GetMessageA), so a
     * profile showed that thread taking most of a core, polling joysticks and
     * the clock without end, and the heat of it pulling the big cores' clock
     * down.  Nothing in the port asks for sentinels: SDL_PollEvent is not
     * used, and the pump wants real events only.  The pads are updated once a
     * frame instead (Gamepad::update). */
    SDL_SetHint(SDL_HINT_POLL_SENTINEL, "0");
    /* Without this the game starts in portrait on Android, and the manifest
     * cannot stop it: SDLActivity.setOrientationBis() calls
     * setRequestedOrientation() at runtime and overrides screenOrientation.
     * It derives what to allow from SDL_HINT_ORIENTATIONS, and with the hint
     * unset it decides nothing is explicitly allowed, which for a resizable
     * window means SCREEN_ORIENTATION_FULL_USER -- i.e. whatever the system
     * auto-rotate setting says.  The game is landscape only; NFS_ORIENTATION
     * just picks whether it may turn over: "auto" allows both landscape
     * directions, anything else pins one.  The hint has to agree with the
     * activity's requested orientation, because setOrientationBis derives the
     * request from the hint and would otherwise undo it. */
    {
        /* SDL maps LandscapeLeft to SCREEN_ORIENTATION_LANDSCAPE and
         * LandscapeRight to its reverse, so naming one of them here is what
         * pins that direction; naming both hands the choice to the sensor. */
        const char* orientation = SDL_getenv("NFS_ORIENTATION");
        const bool autoRotate = orientation && SDL_strcasecmp(orientation, "auto") == 0;
        const bool reversed = orientation && SDL_strcasecmp(orientation, "landscape_reverse") == 0;
        SDL_SetHint(SDL_HINT_ORIENTATIONS,
                    autoRotate ? "LandscapeLeft LandscapeRight"
                    : reversed ? "LandscapeRight" : "LandscapeLeft");
    }
    /* A pen's touch goes the finger's way (NFS3Activity), so SDL makes no mouse of the pen: hovering, it moved
     * the game's cursor by as far as the pen went, away from where it pointed. */
    SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
    /* SDL_INIT_GAMEPAD is what turns raw joysticks into the mapped
     * SDL_EVENT_GAMEPAD_* stream window.cpp translates into keystrokes. */
    nfs3hp::startCrashRecord();  // logs/crash.txt, in debug mode or not (port_log_file.cpp)
    /* Debug mode off (NFS_LOG=0, the launcher's Debug screen) writes nothing
     * to the log: every line below critical -- the port's diagnostics and
     * SDL's own -- is dropped before it is formatted. */
    if (const char* log = SDL_getenv("NFS_LOG"); log && SDL_strcmp(log, "0") == 0)
        SDL_SetLogPriorities(SDL_LOG_PRIORITY_CRITICAL);
    else
        nfs3hp::startLogFiles();  // debug mode: logs/game.log too (port_log_file.cpp)
    /* Debug mode's "Live functions log": which functions run, sampled, to
     * functions.bin (func_log.cpp). */
#ifdef __ANDROID__
    if (const char* funcLog = SDL_getenv("NFS_FUNC_LOG"); funcLog && *funcLog && *funcLog != '0')
        nfs3hp::startFunctionLog();
    if (const char* trace = SDL_getenv("NFS_REPLAY_TRACE"); trace && *trace && *trace != '0')
        nfs3hp::startReplayTrace();
    if (const char* map = SDL_getenv("NFS_ARENA_MAP"); map && *map && *map != '0')
        nfs3hp::startArenaMap();
#endif
    nfs3hp::diag::takeAutoReplay = nfs3hp::takeAutoReplay;
    nfs3hp::diag::raceDown = nfs3hp::raceDownStep;
    SDL_Init(SDL_INIT_EVENTS|SDL_INIT_VIDEO|SDL_INIT_AUDIO|SDL_INIT_JOYSTICK|SDL_INIT_GAMEPAD);
    /* The sound device's true rate measured while the game loads, so the
     * game's first sound is at the right pitch (native_sound.cpp). */
    nfs3hp::startAudioProbe();
    /* The window's wait (os::window) consumes key, text, quit and the port's own
     * events; everything else falls through its switch and is thrown away.  The
     * pad is read by polling its state (Gamepad::update), never from
     * events.  Leaving those event types enabled meant a connected controller,
     * reporting at its native rate, kept the queue non-empty -- so SDL_WaitEvent
     * never actually blocked and the window's wait ran SDL_PumpEvents thousands
     * of times a second for nothing.  A simpleperf profile showed that thread
     * burning most of a core inside SDL with zero game code on it. */
    SDL_SetJoystickEventsEnabled(false);
    SDL_SetGamepadEventsEnabled(false);
    {
        nfs3hp::Application app;
        nfs3hp::settingsMoved(&app);
        nfs3hp::constantsMoved(&app);
        nfs3hp::installDisplaySliders(&app);
        nfs3hp::installConnectScreen(&app);
        nfs3hp::installControlsButtons(&app);

        /* Car detail is chosen by distance alone -- there is no per-car role
         * anywhere in the selection.  The table at 0x55fdf4 holds four floats
         * per "cardetail" setting: three level-of-detail switch distances and a
         * cull distance, and level 0 (High) switches away from the detailed
         * model at 30 while culling only at 300.  The player's car sits inside
         * 30 under every chase camera, which is the whole reason it alone looks
         * detailed; opponents, traffic and the second player drop a level as
         * soon as they are further away than that.
         *
         * Holding the detailed model out to the cull distance makes every car
         * match the player's.  It costs CPU rather than GPU -- THRASH
         * takes screen-space vertices, so the game transforms all that geometry
         * itself.  Only the High row is touched: Medium and Low stay as they
         * were, and the cull distance itself is left alone so the draw
         * distance does not change. */
        {
            /* Twice the cull distance rather than the distance itself: split
             * screen scales the three switch distances by 0.75, and the rear-view
             * mirror scales them and the cull distance by 0.6 (0x4bb5d0), both
             * at once in a split-screen mirror.  Twice the cull distance stays at
             * or beyond the cull distance under all of those, so a car is either
             * on the detailed model or not drawn at all, in every view.  Held at
             * just the cull distance, split screen drew every car beyond 225 as
             * the tiny box. */
            const nfs::u32 highRow = 0x55fdf4;
            const float cull = app.getMemory<float>(highRow + nfs::u32(12));
            for (nfs::u32 level = 0; level < 3; ++level)
                app.getMemory<float>(highRow + level * 4) = cull * 2.0f;
            /* The distances alone did not do it.  Once every car has its level,
             * 0x4bbad0 charges each car it will draw 4 minus that level against
             * a budget per setting -- 10, 8 and 6 in the table at 0x4b7a50 -- and
             * while over, drops the furthest car at medium to low, or failing that
             * the furthest detailed car to medium.  It never touches the car the
             * view follows and never goes below low.  The player's car spends 4
             * of High's 10, so with three other cars in view all of them end up
             * on the low model, whose wheels are part of the body and do not turn,
             * however close they are: detail that fell with the number of cars
             * and, of all places, up close.  The game reads the table on every
             * call, so lifting High's budget once is enough. */
            nfs3hp::frontend::rendercars::detailBudgetLifted();
        }
        const char* pointerTrace = SDL_getenv("NFS_POINTER_TRACE");
        s_tracePointer = pointerTrace && *pointerTrace && *pointerTrace != '0';
        const char* tickTrace = SDL_getenv("NFS_TICK_TRACE");
        s_traceTicks = tickTrace && *tickTrace && *tickTrace != '0';
        const char* inputTrace = SDL_getenv("NFS_INPUT_TRACE");
        s_traceInput = inputTrace && *inputTrace && *inputTrace != '0';
        s_touchMutex = SDL_CreateMutex();
#ifndef __ANDROID__
        loadTouchScript();
#endif
        nfs3hp::port::driver::setSwapObserver(onSwap);
        SDL_AddEventWatch(backgroundWatch, static_cast<nfs::App*>(&app));

        /* The screen sizes the Graphics menu offers: the shapes (Screen Size,
         * Render Scale) in place of the driver's fixed sizes.  The driver's data
         * is in place from construction on -- LoadLibrary does not copy it
         * again -- so this sticks. */
        nfs3hp::screenShapesStart(&app);
        /* 512x384, the one size the list held below the game's own 640x480.  A
         * phone has pixels to spare and every menu is drawn for 640x480, so it
         * leaves the table the same way the widescreen modes join it: by the
         * available flag. */
        app.getMemory<nfs::u32>(0xa92018 + 6 * 40 + 16) = 0;
        nfs3hp::viewAngleStart(&app);

        app.execute();
    }
    SDL_Quit();
    return 0;
}

#ifdef __ANDROID__
/* The overlay's keyboard button, both ways.  It goes through SDL rather than
 * SDLActivity.showTextInput() because showing the Android keyboard is only half
 * of it: SDL_SendKeyboardText drops every character while text input is
 * inactive, so a keyboard raised behind SDL's back deletes (backspace is a key
 * event, ungated) but types nothing.  Starting and stopping through SDL also
 * raises the shown/hidden events the renderer listens to, so the picture rises
 * and drops on its own.
 *
 * Called on the Android UI thread; so is SDL's own SDL_StopTextInput from
 * SDLDummyEdit.onKeyPreIme when the system back key closes the keyboard. */
static SDL_Window* keyboardWindow()
{
    SDL_Window* window = SDL_GetKeyboardFocus();
    if (!window)
    {
        int count = 0;
        SDL_Window* const* windows = SDL_GetWindows(&count);
        if (count > 0)
            window = windows[0];
    }
    return window;
}

/* The Android keyboard for what is typed (textEntryTick's Typing), as an EditorInfo input type: digits with a
 * dot for an address; a message as a message is typed; anything else -- a name, a word, a cheat typed on the
 * main menu with the overlay's button -- with each word's first letter up for a name and no suggestions, so
 * that each letter goes in as it is typed and nothing corrects it. */
static Sint64 androidInputType(int typing)
{
    constexpr Sint64 kClassText = 0x1, kClassNumber = 0x2, kNumberDecimal = 0x2000;
    constexpr Sint64 kCapWords = 0x2000, kCapSentences = 0x4000, kAutoCorrect = 0x8000, kNoSuggestions = 0x80000;
    constexpr Sint64 kShortMessage = 0x40;
    switch (Typing(typing))
    {
    case Typing::Address:
        return kClassNumber | kNumberDecimal;
    case Typing::Message:
        return kClassText | kShortMessage | kCapSentences | kAutoCorrect;
    case Typing::Words:
        return kClassText | kCapWords | kNoSuggestions;
    default:
        return kClassText | kNoSuggestions;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeToggleKeyboard(JNIEnv*, jclass)
{
    SDL_Window* window = keyboardWindow();
    if (!window)
        return;

    if (SDL_TextInputActive(window))
    {
        SDL_StopTextInput(window);
        return;
    }
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_ANDROID_INPUTTYPE_NUMBER, androidInputType(s_typing));
    SDL_StartTextInputWithProperties(window, props);
    SDL_DestroyProperties(props);
}
/* Whether the keyboard the overlay's button raises is up, as SDL has it -- the
 * system back key closes it rather than leaving the screen it types into. */
/* The phone's keyboard's height in window pixels, 0 while it is down (NFS3Activity.watchKeyboardHeight), for the
 * picture to rise just over it. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeKeyboardHeight(JNIEnv*, jclass, jint pixels)
{
    nfs::Renderer::setScreenKeyboardHeight(int(pixels));
}

extern "C" JNIEXPORT jboolean JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeKeyboardActive(JNIEnv*, jclass)
{
    SDL_Window* window = keyboardWindow();
    return window && SDL_TextInputActive(window) ? JNI_TRUE : JNI_FALSE;
}
// The rate the display runs at now (NFS3Activity's display listener).  Called on the Android UI thread.
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeDisplayRate(JNIEnv*, jclass, jfloat hz)
{
    nfs::setDisplayRate(hz);
}
/* The game's window has the focus or has lost it, for pauseTick, as the picture's own view is told it
 * (NFS3Activity.GameSurface).  Not SDL's focus events: SDL has them from the activity, and a Samsung phone keeps
 * an activity in front from hearing that the notification shade has taken the focus.  Called on the Android UI
 * thread. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeWindowFocus(JNIEnv*, jclass, jboolean focus)
{
    s_unfocusedAt = focus ? 0 : SDL_GetTicks();
}
/* A character typed on a real keyboard (NFS3Activity): SDL makes no text of its keys unless its text input is on,
 * and that raises the phone's keyboard.  Pushed as SDL's own text events are, for the window's thread to take
 * (os_window.cpp); a character the game's fonts have none for (Latin-1) is left out, a dead key's too, which
 * comes with its top bit set.  Called on the Android UI thread. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeTypedCharacter(JNIEnv*, jclass, jint character)
{
    // UTF-8, one text for each character: an event keeps a pointer to its text.
    static const auto s_texts = []() {
        std::array<std::array<char, 3>, 256> texts = {};
        for (int c = 0x20; c < 0x100; ++c)
            texts[size_t(c)] = c < 0x80 ? std::array<char, 3>{char(c)}
                                        : std::array<char, 3>{char(0xc0 | c >> 6), char(0x80 | (c & 0x3f))};
        return texts;
    }();
    if (character < 0x20 || character > 0xff)
        return;
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.text = s_texts[size_t(character)].data();
    SDL_PushEvent(&event);
}
/* A finger on the game's picture: where it is, in window pixels, and whether it
 * presses, only points, or lets go.  The overlay takes its own buttons first,
 * and TouchPointer.java decides when a finger presses; what reaches here is
 * what the game's pointer does (see pointerTick).  Called on the Android UI
 * thread. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeScreenTouch(JNIEnv*, jclass, jint action, jfloat x, jfloat y)
{
    queueScreenTouch(int(action), float(x), float(y));
}
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeMoviePlaying(JNIEnv*, jclass)
{
    return nfs3hp::s_moviePlaying.load(std::memory_order_acquire) ? JNI_TRUE : JNI_FALSE;
}
/* Whether the game's time stands still, as in the background but for a network game. */
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeTimeStands(JNIEnv*, jclass)
{
    return nfs::timeSuspended() ? JNI_TRUE : JNI_FALSE;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeSkipMovie(JNIEnv*, jclass)
{
    return nfs3hp::requestMovieSkip() ? JNI_TRUE : JNI_FALSE;
}
/* A finger on the touchpad (TouchpadPointer.java): how far it slid, in window
 * pixels, and whether it holds the button, bit 0.  Called on the Android UI
 * thread. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeTouchpad(JNIEnv*, jclass, jfloat dx, jfloat dy, jint buttons)
{
    queueTouchpad(float(dx), float(dy), int(buttons));
}
/* A real mouse, or a touchpad Android drives as one: where its pointer is, in
 * window pixels, and which buttons are down -- bit 0 left, 1 right, 2 middle.
 * Called on the Android UI thread. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeMousePointer(JNIEnv*, jclass, jfloat x, jfloat y, jint buttons)
{
    queueMouse(float(x), float(y), int(buttons));
}
/* Which physical pad is Gamepad 1 and which is Gamepad 2, resolved by the
 * launcher's rules (GamepadSlots.java) and sent again whenever Android attaches
 * or detaches an input device.  Called on the Android UI thread; the slots
 * themselves are only touched on the game thread, on the next frame. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeSetGamepadSlots(JNIEnv* env, jclass, jstring first, jstring second)
{
    const char* a = first ? env->GetStringUTFChars(first, nullptr) : nullptr;
    const char* b = second ? env->GetStringUTFChars(second, nullptr) : nullptr;
    nfs::Gamepad::setSlotDescriptors(a, b);
    if (a)
        env->ReleaseStringUTFChars(first, a);
    if (b)
        env->ReleaseStringUTFChars(second, b);
}
/* An on-screen control of the racing layout, by the function it is for
 * (ControlProfile's), pressed or let go.  Called on the Android UI thread. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeTouchControl(JNIEnv*, jclass, jint function, jboolean down)
{
    nfs::Gamepad::touchControl(nfs::u32(function), down == JNI_TRUE);
}
/* How the players drive has changed: the game's controls follow on one of the
 * next frames (controlsTick).  Called on the Android UI thread. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeControlsChanged(JNIEnv*, jclass)
{
    nfs3hp::controlsChanged();
}
/* What a slot's pad does in a race, changed in the launcher over the running
 * game: GamepadButtons.raceValues.  Called on the Android UI thread; taken on
 * the next frame. */
extern "C" JNIEXPORT void JNICALL
Java_dev_nfs3hp_port_NFS3Activity_nativeSetGamepadButtons(JNIEnv* env, jclass, jint slot, jobjectArray values)
{
    std::vector<std::string> given;
    const jsize count = values ? env->GetArrayLength(values) : 0;
    for (jsize i = 0; i < count; ++i)
    {
        jstring value = static_cast<jstring>(env->GetObjectArrayElement(values, i));
        const char* chars = value ? env->GetStringUTFChars(value, nullptr) : nullptr;
        given.emplace_back(chars ? chars : "");
        if (chars)
            env->ReleaseStringUTFChars(value, chars);
        env->DeleteLocalRef(value);
    }
    nfs::Gamepad::setRaceButtons(nfs::u32(slot), std::move(given));
}
#endif
