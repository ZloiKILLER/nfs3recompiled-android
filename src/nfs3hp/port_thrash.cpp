#include "port_thrash.h"
#include "port_lists.h"
#include "port_vertex.h"
#include "game_settings.h"
#include "native_frontend_appwindow.h"
#include "native_game.h"
#include "native_thrash.h"
#include "os_window.h"
#include "thrash.h"

#include <lib/renderer.h>
#include <lib/thrashrenderer.h>
#include <lib/window.h>
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>

/* voodoo2a's own arithmetic -- its vertices, its fog table -- rounds as its
 * x87 code rounds: a product rounded to float straight from a fused
 * multiply-add would round once where that code rounds twice.  The port's own
 * sums on the picture keep the compiler's default (below). */
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

/* voodoo2a, the THRASH driver of the Voodoo2, rewritten (port_thrash.h).
 *
 * voodoo2a drew through Glide, which the port used to emulate under it, and
 * set the card up through Win32: glide2x.dll loaded and its functions looked
 * up, DirectDraw for the screen on a card that shared one, the mode opened on
 * the game's window thread when the game asked for that.  None of that is
 * here.  Each export does what the game saw of it with the port's Glide under
 * it: the same records and variables in voodoo2a's data, the same results,
 * the same calls of the game's own functions it was handed, and the same
 * renderer calls in the same order.  Glide's part is folded
 * in: a call of the port's Glide that did nothing is gone, one that did is the
 * renderer call it made.
 *
 * What the Win32 calls left besides -- a handle for the event, a COM block for
 * DirectDraw's object, glide2x.dll's library -- is not taken any more, so the
 * handles and blocks of what the game opens later come out one apart from
 * before; the game only keeps them.
 *
 * The game was built against every THRASH driver, so it relies on what a
 * stdcall function promises and nothing more: the stack cleaned up, ebx, esi,
 * edi and ebp kept, a result in eax where there is one.  Calls voodoo2a
 * crashed in on the port -- a state set with no window open, Glide's renderer
 * pointers cleared by THRASH_is or THRASH_about under an open window -- do
 * nothing here. */

namespace nfs3hp
{
namespace port
{
namespace driver
{

namespace
{

using arena::at;
using arena::put;
using arena::byte;

/* ---- voodoo2a's data, at its load address (RVA + 0xa82200) ---- */

/* What the game is handed: THRASH_about's descriptor and its lists. */
constexpr u32 kInfo = 0xa91f54;            // thrash::kAbout*, thrash::kAboutBytes
constexpr u32 kTextureFormats = 0xa91fd4;  // the descriptor's formats, a dword each, 9 of them
constexpr u32 kUnknownList = 0xa92000;     // the descriptor's 4 of what is not known
constexpr u32 kModes = 0xa92018;           // 17 modes of thrash::kModeBytes, the first unused
constexpr u32 kResolutions = 0xa922e8;     // each mode's resolution: Glide's id, or the port's
/* voodoo2a's map of THRASH's formats to Glide's (its LOD and aspect maps,
 * kLods and kAspects, in port_thrash.h). */
constexpr u32 kFormats = 0xa92348;
/* The card as Glide described it, GrHwConfiguration: the boards, then the
 * first one's type, frame buffer megabytes, revision, texture units, SLI and
 * its first unit's revision and megabytes. */
constexpr u32 kHardware = 0xa93714;
/* Strings: the name, and the Glide versions THRASH_is weighs; Watcom's
 * character classes (_IsTable), a byte's at its value + 1. */
constexpr u32 kName = 0xa916d4;            // "3Dfx Voodoo"
constexpr u32 kVersionLow = 0xa916ec;      // "2.42"
constexpr u32 kVersionHigh = 0xa916f4;     // "2.5"
constexpr u32 kCharacterClasses = 0xa92578;

/* Its variables. */
constexpr Var<uint8_t> kFlags{0xa91ef4};     // kSetUp, kWindowOpen
constexpr Var<u32> kFlagsWord{0xa91ef4};
constexpr uint8_t kSetUp = 1, kWindowOpen = 2;
constexpr Var<u32> kRush{0xa91ef8};        // 1 on a card of type 1, which shares the screen: never here
constexpr Var<u32> kClearColour{0xa91efc}; // thrash::kStateClearColour
constexpr Var<uint16_t> kClearDepth{0xa91f00};
constexpr Var<u32> kClearDepthWord{0xa91f00};
constexpr Var<u32> kBuffer{0xa91f04};      // the buffer drawn into, THRASH_window's less one
constexpr Var<u32> kWindow{0xa91f08};      // the game's window: thrash::kStateWindow, or the lambda's
constexpr Var<u32> kSwapInterval{0xa91f0c};// thrash::kStateFlipRate
constexpr Var<u32> kTakeScreen{0xa91f10};  // thrash::kState107: voodoo2a took the screen by DirectDraw by it
constexpr Var<u32> kWidth{0xa91f18};       // the window's size
constexpr Var<u32> kHeight{0xa91f1c};
constexpr Var<u32> kSmooth{0xa91f20};      // thrash::kStateAntiAlias
constexpr Var<u32> kTwoPass{0xa91f24};     // trilinear mipmapping, thrash::kMipLinear
constexpr Var<u32> kTextures{0xa91f28};    // the last record THRASH_talloc made; each points at the one before
constexpr Var<u32> kCombineLocal{0xa91f2c};// thrash::kStateShade's
constexpr Var<u32> kFindWindow{0xa91f30};  // 1 when the game gave its lambda for the window (thrash::kLambda*)
constexpr Var<u32> kLog{0xa91f34};
constexpr Var<u32> kLockHook{0xa91f38};    // 1 when the game gave its lock lambda: it is told 1 before a lock of the frame buffer and 0 after
constexpr Var<u32> kExecute{0xa91f3c};     // what ran voodoo2a's mode set on the window's thread
constexpr Var<u32> kWindowMode{0xa91f44};  // thrash::kStateWindowMode
constexpr Var<u32> kTexturing{0xa92354};   // 1 while a texture is selected, 0 while none; -1 at first
constexpr Var<u32> kTextureNext{0xa937a8}; // the next free address of texture memory
constexpr u32 kDefaultLog = 0xa83a80;      // 0xa83a80, voodoo2a's own log, the lambda's default

// voodoo2a's fog table's top.
constexpr float kFogScale = 255.0f;          // [0xa916cc]

/* Texture memory as the port's Glide gave it out: each texture takes one slot
 * of it, whatever its size, so that each address is one texture's -- the key
 * ThrashRenderer keeps the texture under. */
constexpr u32 kTextureSlot = 8;
constexpr u32 kTextureMemoryLow = kTextureSlot;     // grTexMinAddress(0)
constexpr u32 kTextureMemoryHigh = 16 * 1024 * 1024;  // grTexMaxAddress(0)
// The window's own two, of one texel each (openPicture), below them all and kept by resetTextures.
constexpr u32 kClearTexture = 0;  // selected for an address nothing was downloaded to (ThrashRenderer::setTexture)
constexpr u32 kWhiteTexture = 4;  // what an untextured draw selects
static_assert(kWhiteTexture < nfs::ThrashRenderer::kOwnAddresses
              && nfs::ThrashRenderer::kOwnAddresses <= kTextureMemoryLow);

constexpr u32 kOutOfMemory = 0x53fe1c;       // "Out of memory! %d"

// The track's textures' file from its reading until they are made of it, else 0 (native_load_track.cpp,
// native_track.cpp).  The sky's shapes load in between, none of them as ARGB1555.
constexpr u32 kTrackShapes = 0x5dd850;

/* ---- The picture ---- */

float asFloat(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

u32 asBits(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

nfs::Renderer* s_screen = nullptr;        // the window, and the frame buffer the game locks
nfs::ThrashRenderer* s_renderer = nullptr;
SwapObserver s_swapObserver = nullptr;
std::vector<GrVertex>* s_trace = nullptr;
u32 s_dynamicWidth = 1920, s_dynamicHeight = 1080;  // kResolutionDynamic's, until it is set
/* fitFourThree: x becomes s_fit.offset + x * s_fit.scale for everything drawn,
 * and y s_fit.offsetY + y * s_fit.scaleY; squeezeToLeft: each triangle narrowed
 * by s_squeezeScale, or on a narrow picture made lower by s_squeezeScaleY. */
Fit s_fit;
float s_squeezeScale = 1.0f, s_squeezeScaleY = 1.0f;
/* The clip window as THRASH_clip last set it, put back after clearPicture. */
u32 s_clipWindow[4];
bool s_clipWindowSet = false;

// Shading as the Graphics menus have it.
nfs::ThrashRenderer::Shading shadingChosen(App* app)
{
    using Shading = nfs::ThrashRenderer::Shading;
    const u32 chosen = gameSettings(app).portShading;
    return chosen == 1 ? Shading::High : chosen == 2 ? Shading::Low : Shading::Auto;
}

// Mipmaps as the Graphics menu has them, for the textures of the picture opened now.
nfs::ThrashRenderer::Mipmaps mipmapsChosen(App* app)
{
    using Mipmaps = nfs::ThrashRenderer::Mipmaps;
    const u32 chosen = gameSettings(app).portMipmaps;
    return chosen == 1 ? Mipmaps::Low : chosen == 2 ? Mipmaps::High : Mipmaps::Off;
}

/* The window, opened: grSstWinOpen as the port's Glide had it -- the
 * resolution's size (Glide's, the port's own ids, or 640x480 for one it does
 * not know), a Renderer on the game's window at it, ThrashRenderer on that,
 * and its two textures of one texel. */
void openPicture(App* app, u32 window, u32 resolution)
{
    static const struct { u32 width, height; } kGlideSizes[] = {
        {320, 200}, {320, 240}, {400, 256}, {512, 384}, {640, 200}, {640, 350}, {640, 400},
        {640, 480}, {800, 600}, {960, 720}, {856, 480}, {512, 256}, {1024, 768},
    };
    u32 width = 640, height = 480;
    if (resolution < sizeof kGlideSizes / sizeof kGlideSizes[0])
    {
        width = kGlideSizes[resolution].width;
        height = kGlideSizes[resolution].height;
    }
    else if (resolution == kResolutionDynamic)
    {
        width = s_dynamicWidth;
        height = s_dynamicHeight;
    }
    else
    {
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Unsupported resolution: %d", resolution);
    }
    try
    {
        s_screen = new nfs::Renderer(app, os::window::get(window));
        s_screen->setVideoMode(width, height, 16);
    }
    catch (const std::bad_alloc&)
    {
        // The game ends with its own message, "Out of memory! %d", where it used to end with none.
        ea::error(app, kOutOfMemory, arena::Words{width * height * 4});
        throw;
    }
    s_renderer = new nfs::ThrashRenderer(s_screen, shadingChosen(app), mipmapsChosen(app));
    // Of two formats, so that the white one's page has nothing but white on it (ThrashRenderer::Page::white).
    const uint16_t clear = 0x3ff, white = 0xffff;
    s_renderer->setTextureData(0, kClearTexture, &clear, 8, 8, nfs::TF_ARGB_1555);
    s_renderer->setTextureData(0, kWhiteTexture, &white, 8, 8, nfs::TF_ARGB_4444);
}

/* The window let go: grSstWinClose, and grGlideShutdown. */
void closePicture()
{
    if (s_renderer)
    {
        delete s_renderer;
        s_renderer = nullptr;
    }
    if (s_screen)
    {
        delete s_screen;
        s_screen = nullptr;
    }
}

/* ---- The game's vertices (port_vertex.h) ---- */

/* A batch slot as Glide's vertex, for the trace. */
GrVertex traced(const nfs::ThrashVertex& v)
{
    GrVertex out = {};
    out.x = v.x;
    out.y = v.y;
    out.oow = v.oow;
    out.a = float(v.color >> 24);
    out.r = float(v.color & 0xff);
    out.g = float(v.color >> 8 & 0xff);
    out.b = float(v.color >> 16 & 0xff);
    out.tmuvtx[0].sow = v.u;
    out.tmuvtx[0].tow = v.v;
    out.ooz = v.z;
    return out;
}

}  // namespace
}  // namespace driver
}  // namespace port
}  // namespace nfs3hp

/* The port's own arithmetic on the picture -- the 4:3 fit, the emblem's
 * narrowing, a line's width -- with the compiler's default contraction, as
 * glide2x.cpp had it, so that the same expressions round as they did. */
#if defined(__clang__)
#pragma clang fp contract(on)
#endif

namespace nfs3hp
{
namespace port
{
namespace driver
{

void fitFourThree(bool on)
{
    if (lists::behind())
    {
        lists::post(nullptr, [](App*, const u32* words) { fitFourThree(words[0] != 0); }, {on ? 1u : 0u});
        return;
    }
    s_fit = Fit();
    if (!on || !s_screen)
        return;
    const float width = float(s_screen->getWidth()), height = float(s_screen->getHeight());
    if (height <= 0 || width <= 0)
        return;
    if (width * 3 > height * 4)
    {
        s_fit.scale = height * 4 / (width * 3);
        s_fit.offset = (width - height * 4 / 3) / 2;
    }
    else if (width * 3 < height * 4)
    {
        // Narrower than 4:3 (1:1, 5:4): the 4:3 rectangle between bars above and below.
        s_fit.scaleY = width * 3 / (height * 4);
        s_fit.offsetY = (height - width * 3 / 4) / 2;
    }
}

/* Each triangle narrowed by the 4:3 factor towards its own leftmost corner, so
 * a picture laid out for 640x480 and stretched over a wide one -- the NFS
 * emblem of a dialog box -- keeps its shape where it stands.  Both triangles
 * of a quad hold one of its left corners, so the quad narrows as one.  On a
 * picture narrower than 4:3 each is made lower instead, towards its own top
 * corner, by as much as the picture is taller than 4:3. */
void squeezeToLeft(bool on)
{
    if (lists::behind())
    {
        lists::post(nullptr, [](App*, const u32* words) { squeezeToLeft(words[0] != 0); }, {on ? 1u : 0u});
        return;
    }
    s_squeezeScale = on ? fourThreeFactor() : 1.0f;
    s_squeezeScaleY = 1.0f;
    if (on && s_screen)
    {
        const float width = float(s_screen->getWidth()), height = float(s_screen->getHeight());
        if (width > 0 && width * 3 < height * 4)
            s_squeezeScaleY = width * 3 / (height * 4);
    }
}

void fogProjection(float centreX, float centreY, float scaleX, float scaleY)
{
    if (lists::behind())
    {
        lists::post(nullptr, [](App*, const u32* words) {
            fogProjection(asFloat(words[0]), asFloat(words[1]), asFloat(words[2]), asFloat(words[3]));
        }, {asBits(centreX), asBits(centreY), asBits(scaleX), asBits(scaleY)});
        return;
    }
    if (s_renderer)
        s_renderer->setFogProjection(centreX, centreY, scaleX, scaleY);
}

float fourThreeFactor()
{
    if (!s_screen)
        return 1.0f;
    const float width = float(s_screen->getWidth()), height = float(s_screen->getHeight());
    return height > 0 && width * 3 > height * 4 ? height * 4 / (width * 3) : 1.0f;
}

namespace
{

/* A triangle in the batch narrowed, then fitted. */
void place(nfs::ThrashVertex* out)
{
    if (s_squeezeScale != 1.0f)
    {
        const float left = std::min(std::min(out[0].x, out[1].x), out[2].x);
        for (int i = 0; i < 3; ++i)
            out[i].x = left + (out[i].x - left) * s_squeezeScale;
    }
    if (s_squeezeScaleY != 1.0f)
    {
        const float top = std::min(std::min(out[0].y, out[1].y), out[2].y);
        for (int i = 0; i < 3; ++i)
            out[i].y = top + (out[i].y - top) * s_squeezeScaleY;
    }
    for (int i = 0; i < 3; ++i)
        s_fit(out[i]);
}

void batchTriangle(const nfs::ThrashVertex& a, const nfs::ThrashVertex& b, const nfs::ThrashVertex& c)
{
    nfs::ThrashVertex* out = s_renderer->reserveTriangle();
    out[0] = a;
    out[1] = b;
    out[2] = c;
    s_renderer->finishTriangle(out);
}

/* grDrawLine as the port's Glide drew it: fitted, then four triangles, a
 * pixel wide on each side, the outer corners clear. */
void batchLine(nfs::ThrashVertex a, nfs::ThrashVertex b)
{
    s_fit(a);
    s_fit(b);
    float orthX = a.y - b.y;
    float orthY = b.x - a.x;
    float len = std::sqrt(orthX * orthX + orthY * orthY);
    if (!(len > 0.0f))
        return;  // no length, no pixels
    orthX /= len / 2;
    orthY /= len / 2;
    nfs::ThrashVertex a1 = a;
    a1.color &= 0x00ffffff;
    a1.x -= orthX;
    a1.y -= orthY;
    nfs::ThrashVertex a2 = a;
    nfs::ThrashVertex a3 = a;
    a3.color &= 0x00ffffff;
    a3.x += orthX;
    a3.y += orthY;
    nfs::ThrashVertex b1 = b;
    b1.color &= 0x00ffffff;
    b1.x -= orthX;
    b1.y -= orthY;
    nfs::ThrashVertex b2 = b;
    nfs::ThrashVertex b3 = b;
    b3.color &= 0x00ffffff;
    b3.x += orthX;
    b3.y += orthY;
    batchTriangle(a1, b1, a2);
    batchTriangle(b1, b2, a2);
    batchTriangle(a2, b2, a3);
    batchTriangle(b2, b3, a3);
}

}  // namespace
}  // namespace driver
}  // namespace port
}  // namespace nfs3hp

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace nfs3hp
{
namespace port
{
namespace driver
{

namespace
{

/* ---- Drawing ---- */

/* How voodoo2a draws, by its two flags (0xa848e0 pointed its drawing so):
 * Glide's own triangles and lines; antialiased ones (thrash::kStateAntiAlias),
 * of which the port's Glide drew nothing; or trilinear mipmapping in two
 * passes (thrash::kMipLinear), each triangle twice and no lines. */
struct Drawing
{
    bool twoPass, smooth;
    explicit Drawing(App* app) : twoPass(kTwoPass(app) != 0), smooth(kSmooth(app) != 0) {}
};

/* grDrawTriangle(a, b, c): traced, then narrowed and fitted into the batch. */
void plainTriangle(const u32* a, const u32* b, const u32* c)
{
    if (!s_renderer)
    {
        if (s_trace)
            for (const u32* corner : {a, b, c})
            {
                nfs::ThrashVertex v;
                readVertex(corner, v);
                s_trace->push_back(traced(v));
            }
        return;
    }
    nfs::ThrashVertex* out = s_renderer->reserveTriangle();
    readVertex(a, out[0]);
    readVertex(b, out[1]);
    readVertex(c, out[2]);
    if (s_trace)
        for (int i = 0; i < 3; ++i)
            s_trace->push_back(traced(out[i]));
    place(out);
    s_renderer->finishTriangle(out);
}

/* A triangle as voodoo2a's drawing draws it.  In two passes (0xa83930,
 * 0xa839b0): the texture weighted by its LOD fraction -- a blend the port's
 * Glide took as nothing -- then by one less it, added on, which it took as the
 * destination blended whole from then on. */
void triangle(const Drawing& d, const u32* a, const u32* b, const u32* c)
{
    if (!d.twoPass)
    {
        if (!d.smooth)
            plainTriangle(a, b, c);
        return;
    }
    if (!d.smooth)
        plainTriangle(a, b, c);
    if (s_renderer)
        s_renderer->setAlphaBlendDst(nfs::AB_1);
    if (!d.smooth)
        plainTriangle(a, b, c);
}

/* A quad: triangles a b c and c d a, in the batch as its four corners -- but traced, squeezed towards each
 * triangle's own corner, or in two passes, as the two triangles they are. */
void quad(const Drawing& d, const u32* a, const u32* b, const u32* c, const u32* e)
{
    if (!d.twoPass && !d.smooth && s_renderer && !s_trace && s_squeezeScale == 1.0f && s_squeezeScaleY == 1.0f)
    {
        nfs::ThrashVertex* out = s_renderer->reserveQuad();
        readVertex(a, out[0]);
        readVertex(b, out[1]);
        readVertex(c, out[2]);
        readVertex(e, out[3]);
        const Fit fitted = s_fit;  // asked once for the four, not again after each number written
        if (!fitted.nothing())
            for (int i = 0; i < 4; ++i)
                fitted(out[i]);
        s_renderer->finishQuad(out);
        return;
    }
    triangle(d, a, b, c);
    triangle(d, c, e, a);
}

/* What shows of the cabin's tiles (noteTile), by their records: rectangles of texels from (x0, y0) up to (x1, y1),
 * opaque all over or not. */
constexpr u32 kTileSide = 256;
struct TilePart
{
    u32 x0, y0, x1, y1;
    bool opaque;
};
std::unordered_map<u32, std::vector<TilePart>>& tileParts()
{
    static std::unordered_map<u32, std::vector<TilePart>> s_parts;
    return s_parts;
}

// std::ceil, which 32-bit ARM has no instruction for: a call.
double roundedUp(double value)
{
#if defined(__arm__)
    if (std::fabs(value) < 0x1p31)
    {
        const double whole = double(int32_t(value));
        return std::copysign(whole < value ? whole + 1.0 : whole, value);
    }
#endif
    return std::ceil(value);
}

/* The quad a b c e of a cabin's tile, by its texture's parts (drawTile).  A part's sides go to the first pixels
 * whose middles are in it, and its texture coordinates to where the whole quad has them there: every pixel is one
 * part's and gets the colour the whole quad gave it. */
void tile(const Drawing& d, u32 texture, const u32* a, const u32* b, const u32* c, const u32* e)
{
    const auto noted = tileParts().find(texture);
    if (noted == tileParts().end() || d.twoPass || d.smooth || !s_renderer || s_trace || s_squeezeScale != 1.0f
        || s_squeezeScaleY != 1.0f)
        return quad(d, a, b, c, e);
    nfs::ThrashVertex from, to;  // two corners across from each other
    readVertex(a, from);
    readVertex(c, to);
    s_fit(from);
    s_fit(to);
    // Pixels to a step of the texture coordinates, which are 256 to the texture, a texel each, times 1/w.
    const double across = (double(to.x) - from.x) / (double(to.u) - from.u);
    const double down = (double(to.y) - from.y) / (double(to.v) - from.v);
    // The quad goes on half a texel past the texture's far sides, and the parts there with it.
    const auto pixel = [&](u32 texel, double start, double end, double first, double scale) {
        const double at = texel == kTileSide ? end : start + (double(texel) * from.oow - first) * scale;
        return roundedUp(std::clamp(at, start, end) - 0.5);
    };
    const auto xOf = [&](u32 texel) { return pixel(texel, from.x, to.x, from.u, across); };
    const auto yOf = [&](u32 texel) { return pixel(texel, from.y, to.y, from.v, down); };
    using nfs::ThrashRenderer;
    for (const auto kind : { ThrashRenderer::kCover, ThrashRenderer::kRoundCovers })
    {
        s_renderer->setCabin(kind);
        for (const TilePart& part : noted->second)
        {
            if (part.opaque != (kind == ThrashRenderer::kCover))
                continue;
            const double x[2] = { xOf(part.x0), xOf(part.x1) }, y[2] = { yOf(part.y0), yOf(part.y1) };
            if (!(x[0] < x[1]) || !(y[0] < y[1]))
                continue;
            nfs::ThrashVertex* const out = s_renderer->reserveQuad();
            for (int i = 0; i < 4; ++i)
            {
                const double cornerX = x[i == 1 || i == 2], cornerY = y[i >= 2];
                out[i] = from;
                out[i].x = float(cornerX);
                out[i].y = float(cornerY);
                out[i].u = float(from.u + (cornerX - from.x) / across);
                out[i].v = float(from.v + (cornerY - from.y) / down);
            }
            s_renderer->finishQuad(out);
        }
    }
    s_renderer->setCabin(ThrashRenderer::kNoCabin);
}

/* A line, drawn only as Glide's own: none in two passes (0xa83a30, a bare
 * ret), and grAADrawLine drew nothing. */
void line(const Drawing& d, const u32* a, const u32* b)
{
    if (d.twoPass || d.smooth)
        return;
    nfs::ThrashVertex ends[2];
    readVertex(a, ends[0]);
    readVertex(b, ends[1]);
    if (s_trace)
    {
        s_trace->push_back(traced(ends[0]));
        s_trace->push_back(traced(ends[1]));
        s_trace->push_back(traced(ends[1]));
    }
    if (!s_renderer)
        return;
    batchLine(ends[0], ends[1]);
}

/* The n-th of a mesh's vertices: an index times the vertex's size. */
const u32* meshVertex(App* app, u32 vertices, u32 index)
{
    return &app->getMemory<u32>(vertices + (at(app, index) << 5));
}

/* The vertex at an arena address. */
const u32* vertexAt(App* app, u32 address)
{
    return &app->getMemory<u32>(address);
}

/* ---- Textures ---- */

/* THRASH_talloc(width, height, format, palette, levels): a record of Glide's
 * LODs, aspect and format, where it lies in texture memory, 3 (both halves
 * of the mipmap) and the record before -- from voodoo2a's own malloc, which
 * THRASH_treset gives them back to; 0 when it does not fit.  It starts in the
 * next 2 MB bank if it would straddle one. */
int32_t allocateTexture(App* app, u32 width, u32 height, u32 format, u32 levelCount)
{
    const int32_t widthLog = exponentOf(width);
    const int32_t heightLog = exponentOf(height);
    const int32_t levels = int32_t(levelCount);
    const int32_t largest = widthLog > heightLog ? widthLog : heightLog;
    int32_t smallest = largest - levels;
    if (smallest < 0)
        smallest = 0;
    const u32 largeLod = lodOf(app, largest);
    const u32 smallLod = lodOf(app, smallest);
    const u32 aspect = byte(app, kAspects + u32(widthLog - heightLog));
    const u32 size = kTextureSlot;
    u32 start = kTextureNext(app);
    const u32 firstBank = (start - kTextureMemoryLow) & 0xffe00000;
    const u32 lastBank = (size + start - 1 - kTextureMemoryLow) & 0xffe00000;
    if (lastBank != firstBank)
    {
        start = kTextureMemoryLow + lastBank;
        kTextureNext.set(app, start);
    }
    const u32 top = (kTextureMemoryHigh + 0xf) & ~u32(0xf);
    u32 record = 0;
    if (int32_t(top - start) >= int32_t(size))
    {
        record = thrashMalloc(app, kRecordBytes);
    }
    if (record != 0)
    {
        put(app, record + kRecordLargeLod, largeLod);
        put(app, record + kRecordSmallLod, smallLod);
        put(app, record + kRecordAspect, aspect);
        put(app, record + kRecordFormat, byte(app, kFormats + format));
        put(app, record + kRecordTexels, 0);
        put(app, record + kRecordHalves, 3);
        put(app, record + kRecordStart, start);
        kTextureNext.set(app, start + size);
        put(app, record + kRecordBefore, kTextures(app));
        kTextures.set(app, record);
    }
    return int32_t(record);
}

/* The formats the renderer takes, which alphaOf reads. */
bool formatTaken(u32 format)
{
    return format == 0xa || format == 0xb || format == 0xc || format == kTexFmtArgb8888;
}

/* The small textures' footprints (spriteFootprint), by their records: each with its texels' alphas, none
 * for a texture opaque all over, and the outlines asked for so far (spriteOutline). */
struct Footprint
{
    SpriteFootprint footprint;
    std::vector<nfs::u8> alphas;
    std::vector<std::pair<u32, SpriteOutline>> outlines;  // by the alpha
};
std::unordered_map<u32, Footprint>& footprints()
{
    static std::unordered_map<u32, Footprint> s_footprints;
    return s_footprints;
}

// The alpha of the texel `i` of `format`'s at `data`.
u32 alphaOf(u32 format, const nfs::u8* data, u32 i)
{
    if (format == 0xa)  // RGB 565
        return 0xff;
    if (format == 0xb)  // ARGB 1555
        return (data[i * 2 + 1] & 0x80) != 0 ? 0xff : 0;
    if (format == 0xc)  // ARGB 4444
        return u32(data[i * 2 + 1] >> 4) * 0x11;
    return data[i * 4 + 3];  // ARGB 8888, the bytes B, G, R, A
}

/* The footprint of a texture of `side` texels a side, its `format`'s texels at `data`, to the record's
 * place, or the place cleared for one it cannot be (spriteFootprint). */
void noteFootprint(u32 record, u32 side, u32 format, const nfs::u8* data)
{
    footprints().erase(record);
    if (side == 0 || side > 64)
        return;
    Footprint f = { { side, 0 }, {}, {} };
    u32 leastAlpha = 0xff;
    for (u32 i = 0; i < side * side; ++i)
    {
        const u32 alpha = alphaOf(format, data, i);
        f.footprint.mostAlpha = std::max(f.footprint.mostAlpha, alpha);
        leastAlpha = std::min(leastAlpha, alpha);
    }
    if (leastAlpha != 0xff)
    {
        f.alphas.resize(std::size_t(side) * side);
        for (u32 i = 0; i < side * side; ++i)
            f.alphas[i] = nfs::u8(alphaOf(format, data, i));
    }
    footprints()[record] = std::move(f);
}

/* Between four texels' middles the filter goes from one to the next along x and along y, so that in any
 * rectangle there it gives the most at a corner.  Each such cell is cut into kFine by kFine, and one of
 * those counts, all of it, when a corner of it is above the alpha: the outline is the least octagon round
 * them, never within what shows, and at most a kFine-th of a texel off it; and kMore of a texel outside,
 * for the GPU's own steps between texels and the corners' rounding.  Texel j stands at j + 0.5. */
bool outlineOf(const nfs::u8* alphas, u32 side, u32 alpha, SpriteOutline& out)
{
    constexpr int kFine = 8;
    constexpr float kMore = 1.0f / 64;
    // In kFine-ths of a texel from the first texel's middle.
    int least[4], most[4];
    std::fill(least, least + 4, 1 << 20);
    std::fill(most, most + 4, -(1 << 20));
    // A square of `size` at (x, y): its x, y, x + y and x - y, least and most.
    struct Span { int low[4], high[4]; };
    const auto spanOf = [](int x, int y, int size) {
        return Span{ { x, y, x + y, x - y - size }, { x + size, y + size, x + y + 2 * size, x - y + size } };
    };
    const auto within = [&](const Span& s) {
        bool all = true;
        for (int k = 0; k < 4; ++k)
            all = all && s.low[k] >= least[k] && s.high[k] <= most[k];
        return all;
    };
    const auto add = [&](const Span& s) {
        for (int k = 0; k < 4; ++k)
        {
            least[k] = std::min(least[k], s.low[k]);
            most[k] = std::max(most[k], s.high[k]);
        }
    };
    // The cells that show all over first: most of the others then need no closer look.
    for (const bool whole : { true, false })
    {
        for (u32 y = 0; y + 1 < side; ++y)
        {
            for (u32 x = 0; x + 1 < side; ++x)
            {
                const nfs::u8* const at = alphas + y * side + x;
                const u32 a = at[0], b = at[1], c = at[side], d = at[side + 1];
                if (std::max({ a, b, c, d }) <= alpha || (std::min({ a, b, c, d }) > alpha) != whole)
                    continue;
                const Span cell = spanOf(int(x) * kFine, int(y) * kFine, kFine);
                if (within(cell))
                    continue;
                if (whole)
                {
                    add(cell);
                    continue;
                }
                const auto shows = [&](int i, int j) {
                    return (a * u32(kFine - i) + b * u32(i)) * u32(kFine - j) + (c * u32(kFine - i) + d * u32(i)) * u32(j)
                           > alpha * u32(kFine * kFine);
                };
                for (int j = 0; j < kFine; ++j)
                    for (int i = 0; i < kFine; ++i)
                        if (shows(i, j) || shows(i + 1, j) || shows(i, j + 1) || shows(i + 1, j + 1))
                            add(spanOf(int(x) * kFine + i, int(y) * kFine + j, 1));
            }
        }
    }
    if (least[0] > most[0])
        return false;
    // The first texel's middle is at 0.5 of x and of y: at 1 of x + y, and at 0 of x - y.
    static const float kMiddle[4] = { 0.5f, 0.5f, 1.0f, 0.0f };
    for (int k = 0; k < 4; ++k)
    {
        out.least[k] = float(least[k]) / kFine + kMiddle[k] - kMore;
        out.most[k] = float(most[k]) / kFine + kMiddle[k] + kMore;
    }
    return true;
}

/* THRASH_treset, and a window opening: every texture given up, texture memory
 * free again, every record given back. */
void resetTextures(App* app)
{
    footprints().clear();
    tileParts().clear();
    if (s_renderer)
        s_renderer->resetTextures();
    kTextureNext.set(app, kTextureMemoryLow);
    while (const u32 record = kTextures(app))
    {
        const u32 before = at(app, record + kRecordBefore);
        thrashFree(app, record);
        kTextures.set(app, before);
    }
}

/* THRASH_tupdate(record, texels, palette): new texels for a record, to the
 * renderer in their format -- grTexDownloadMipMap's four the port took, the
 * rest nothing -- with the arena context let go meanwhile.  A palette went to
 * a table the port's Glide did not keep.  port: the track's are told to the
 * renderer as such, for the edges of its cut-outs (ThrashRenderer::Batch). */
u32 updateTexture(App* app, u32 record, u32 texels)
{
    if (texels == 0)
        return record;
    put(app, record + kRecordTexels, texels);
    tileParts().erase(record);
    const u32 format = at(app, record + kRecordFormat);
    const void* data = &app->getMemory<const nfs::u8>(texels);
    const u32 largeLod = at(app, record + kRecordLargeLod), smallLod = at(app, record + kRecordSmallLod);
    {
        // One level, square (Glide's aspect 1x1, 3), in a format the renderer takes: its footprint.
        constexpr u32 kAspectSquare = 3;
        const bool taken = formatTaken(format);
        const bool one = largeLod == smallLod && at(app, record + kRecordAspect) == kAspectSquare;
        const u32 side = int32_t(largeLod) < 0 ? u32(256) << (0 - largeLod) : u32(256) >> largeLod;
        noteFootprint(record, taken && one ? side : 0, format, static_cast<const nfs::u8*>(data));
    }
    if (!s_renderer)
        return record;
    const bool track = at(app, kTrackShapes) != 0;
    app->unlockContext();
    const u32 start = at(app, record + kRecordStart);
    if (format == 0xa)  // GR_TEXFMT_RGB_565
        s_renderer->setTextureData(0, start, data, largeLod, smallLod, nfs::TF_RGB_565);
    else if (format == 0xb)  // GR_TEXFMT_ARGB_1555
        s_renderer->setTextureData(0, start, data, largeLod, smallLod, nfs::TF_ARGB_1555, track);
    else if (format == 0xc)  // GR_TEXFMT_ARGB_4444
        s_renderer->setTextureData(0, start, data, largeLod, smallLod, nfs::TF_ARGB_4444);
    else if (format == kTexFmtArgb8888)
        s_renderer->setTextureData(0, start, data, largeLod, smallLod, nfs::TF_ARGB_8888);
    app->lockContext();
    return record;
}

/* THRASH_settexture(record), and THRASH_setstate 1: the texture drawn with,
 * or none -- the colour and alpha factors following, the texture times the
 * vertex colour or the vertex colour alone. */
void selectTexture(App* app, u32 record)
{
    if (record == 0)
    {
        if (kTexturing(app) != 0)
        {
            if (s_renderer)
            {
                s_renderer->setColorFactor(0.f);
                s_renderer->setTexture(0, kWhiteTexture);
                s_renderer->setAlphaFactor(0.f);
            }
            kTexturing.set(app, 0);
        }
        return;
    }
    if (s_renderer)
        s_renderer->setTexture(0, at(app, record + kRecordStart));
    if (kTexturing(app) != 1)
    {
        if (s_renderer)
        {
            s_renderer->setColorFactor(1.f);
            s_renderer->setAlphaFactor(1.f);
        }
        kTexturing.set(app, 1);
    }
}

/* ---- State ---- */

/* 0xa83830 and 0xa83870: Glide's fog table for a density -- 1 - e^(-d w)
 * at each of its 64 w, scaled to 1 at the last, times 255 -- worked out as
 * voodoo2a's code works it out, x87 operation by operation in double.
 * w(i) = 2^(3 + i/4) / (8 - i%4), exact (Watcom's pow of 2 with a whole
 * exponent). */
double fogW(int i)
{
    return std::ldexp(1.0, 3 + (i >> 2)) / double(8 - (i & 3));
}

double fogExp(double w, float density)
{
    const double x = -(w * double(density));
    const double t = 1.4426950408889634 * x;
    const double fraction = fp::rem(t, 1.0);
    return fp::scale(1.0 + fp::f2xm1(fraction), t);
}

void fogTable(float density, uint8_t (&table)[64])
{
    const float scale = float(1.0 / (1.0 - fogExp(fogW(63), density)));
    for (int i = 0; i < 64; ++i)
    {
        float value = float((1.0 - fogExp(fogW(i), density)) * double(scale));
        u32 bits;
        std::memcpy(&bits, &value, sizeof bits);
        if (int32_t(bits) > 0x3f800000)
            value = 1.0f;
        else if (0.0 > double(value))  // fcomp leaves a NaN as it is
            value = 0.0f;
        const double scaled = double(value) * double(kFogScale);
        table[i] = uint8_t(fp::toInteger<int32_t>(scaled));
    }
}

/* The table for the density 1 / `value`, `value` not 0: the last few kept, for a frame sets the same two or three
 * by turns.  By itself, so that setState needs no room for one. */
[[gnu::noinline]] const uint8_t* fogTableOf(u32 value)
{
    static struct
    {
        u32 value;
        uint8_t table[64];
    } s_kept[4];
    static u32 s_next = 0;
    for (const auto& kept : s_kept)
        if (kept.value == value)
            return kept.table;
    auto& kept = s_kept[s_next++ % 4];
    fogTable(float(1.0 / double(int32_t(value))), kept.table);
    kept.value = value;
    return kept.table;
}

/* NFS_CULL=0/1/2 overrides the game's culling, for A/B tests on a GPU that
 * takes the other winding as the front; read once. */
u32 culling(u32 mode)
{
    // Not inlined: the address of `end` would put a stack guard on every state set.
    static const int overrideMode = []() __attribute__((noinline)) {
        const char* value = std::getenv("NFS_CULL");
        if (!value)
            return -1;
        char* end = nullptr;
        const unsigned long chosen = std::strtoul(value, &end, 0);
        return end != value && *end == '\0' && chosen <= 2 ? int(chosen) : -1;
    }();
    return overrideMode >= 0 ? u32(overrideMode) : mode;
}

/* The blend: the destination by one less the source's alpha, or whole; a
 * source factor the port's Glide did not take (1, 4, 4, 0 aside) leaves it as
 * it was. */
void blend(u32 destination)
{
    if (!s_renderer)
        return;
    if (destination == 5)  // GR_BLEND_ONE_MINUS_SRC_ALPHA
        s_renderer->setAlphaBlendDst(nfs::AB_1mSrcAlpha);
    else if (destination == 4)  // GR_BLEND_ONE
        s_renderer->setAlphaBlendDst(nfs::AB_1);
}

}  // namespace

/* THRASH_setstate(state, value): one piece of the driver's state, to the
 * renderer or to voodoo2a's variables.  1 for done, 0 for a state or value it
 * does not take. */
bool depthWriting()
{
    lists::finish();
    return s_renderer ? s_renderer->zWrite() : true;
}

bool surfaceColors()
{
    lists::finish();
    return s_renderer && s_renderer->surfaceColors();
}

void listTexture(App* app, u32 record)
{
    selectTexture(app, record);
}

u32 setState(App* app, u32 state, u32 value)
{
    lists::finish();
    nfs::ThrashRenderer* const r = s_renderer;
    u32 result = 1;
    switch (state)
    {
    case thrash::kStateTexture:
        selectTexture(app, value);
        break;
    case thrash::kStateCull:
        if (r)
            r->setCullMode(culling(value));
        break;
    case thrash::kStateClearColour:
        kClearColour.set(app, value);
        break;
    case thrash::kStateDepth:
        // Off: compared always, not written.  On, z or w: compared
        // less-or-equal and written, cleared to the farthest.
        if (value == thrash::kDepthOff)
        {
            if (r)
            {
                r->setZTest(true);
                r->setDepthAlways(true);
                r->setZWrite(false);
            }
        }
        else if (value == thrash::kDepthZ || value == thrash::kDepthW)
        {
            if (r)
            {
                r->setZTest(true);
                r->setZTest(true);
                r->setDepthAlways(false);
            }
            kClearDepthWord.set(app, 0xffff);
            if (r)
                r->setZWrite(true);
        }
        else
        {
            result = 0;
        }
        break;
    case thrash::kStateDither:
        if (r)
            r->setDither(value != 0);
        break;
    case thrash::kStateShade:  // the vertex colour alone, or modulating the texture
    {
        kCombineLocal.set(app, value == thrash::kShadeFlat ? 1 : 0);
        if (!r)
            break;
        if (kTexturing(app) == 1)
        {
            r->setColorFactor(1.f);
            r->setAlphaFactor(1.f);
        }
        else
        {
            r->setColorFactor(0.f);
            r->setTexture(0, kWhiteTexture);
            r->setAlphaFactor(0.f);
        }
        break;
    }
    case thrash::kStateTextureFilter:  // always bilinear here
    case thrash::kStateLodBias:        // the levels are the GPU's to pick
        break;
    case thrash::kStateAntiAlias:
        kSmooth.set(app, value);
        break;
    case thrash::kStateTransparency:  // the chroma key; the alpha test is always greater
        if (value == thrash::kTransparencyNone)
        {
            if (r)
                r->setChromakeyMode(false);
        }
        else if (value == thrash::kTransparencyChromaKey || value == thrash::kTransparencyAlpha)
        {
            if (r)
                r->setChromakeyMode(value == thrash::kTransparencyChromaKey);
        }
        else
        {
            result = 0;
        }
        break;
    case thrash::kStateMipFilter:  // kMipLinear is kMipPoint in two passes
    {
        u32 twoPass = 0;
        if (value == thrash::kMipLinear)
            twoPass = 1;  // THRASH_setstate writes kMipPoint over the argument
        if (twoPass != kTwoPass(app))
        {
            kTwoPass.set(app, twoPass);
            blend(5);
        }
        break;
    }
    case thrash::kStateChromaKey:
        if (r)
            r->setChromakeyValue(value);
        break;
    case thrash::kStateTextureAddress:
        if (r)
            r->setTexClampMode(value != thrash::kAddressClamp, value != thrash::kAddressClamp);
        break;
    case thrash::kStateFogDensity:  // fog by density -- 1 / value -- or off
        if (value == 0)
        {
            if (r)
                r->setFogMode(0);
        }
        else
        {
            if (r)
                r->setFogMode(2);  // GR_FOG_WITH_TABLE
            const uint8_t* const table = fogTableOf(value);
            if (r)
                r->setFogTable(table);
            result = 0;  // what voodoo2a gives back here
        }
        break;
    case thrash::kStateFogColour:
        if (r)
            r->setFogColor(value);
        break;
    case thrash::kStateWindowMode:
        kWindowMode.set(app, value);
        break;
    case thrash::kStateLambdas:  // four of a record at once, or all four cleared
        if (value != 0)
        {
            kFindWindow.set(app, at(app, value + thrash::kLambdaAcquireWindow) != 0 ? 1 : 0);
            kExecute.set(app, at(app, value + thrash::kLambdaExecute));
            kLog.set(app, at(app, value + thrash::kLambdaLog));
            kLockHook.set(app, at(app, value + thrash::kLambdaLockWindow) != 0 ? 1 : 0);
        }
        else
        {
            kExecute.set(app, 0);
            kLog.set(app, 0);
            kLockHook.set(app, 0);
            kFindWindow.set(app, 0);
        }
        break;
    case thrash::kStateFog:
        if (value == thrash::kFogOff)
        {
            if (r)
                r->setFogMode(0);
        }
        else if (value == thrash::kFogOn || value == thrash::kFogLinear || value == thrash::kFogExp
                 || value == thrash::kFogExp2)
        {
            if (r)
                r->setFogMode(2);
        }
        else
        {
            result = 0;
        }
        break;
    case thrash::kStateDepthBias:
    case thrash::kStateDepthBiasAlternative:  // the port's Glide kept no bias
        break;
    case thrash::kStateWindow:
        kWindow.set(app, value);
        break;
    case thrash::kStateLogLambda:
        kLog.set(app, value);
        break;
    case thrash::kStateExecuteLambda:
        kExecute.set(app, value);
        break;
    case thrash::kStateLockWindowLambda:
        kLockHook.set(app, value != 0 ? 1 : 0);
        break;
    case thrash::kStateGamma:
        if (r)
            r->setGamma(asFloat(value));
        break;
    case thrash::kStateFlipRate:
        kSwapInterval.set(app, value);
        break;
    case thrash::kStateBlend:
        switch (value)
        {
        case thrash::kBlendSourceAlpha: blend(5); break;
        case thrash::kBlendSourceAlphaOne: blend(4); break;
        case thrash::kBlendZeroInverseSourceAlpha: blend(5); break;
        case thrash::kBlendDestinationColourZero: break;  // a blend the port's Glide did not take
        default: result = 0; break;
        }
        break;
    case thrash::kStateFogAlphas:  // fog from the game's own table, or off
        if (value == 0)
        {
            if (r)
                r->setFogMode(0);
        }
        else if (r)
        {
            r->setFogMode(2);
            r->setFogTable(&app->getMemory<nfs::u8>(value));
        }
        break;
    case thrash::kStateDepthWrite:
        if (r)
            r->setZWrite(value == 1);
        break;
    case thrash::kState107:
        kTakeScreen.set(app, value);
        break;
    case thrash::kState108:  // Glide's grSstControl, which the port's did not take
        if (kRush(app) != 0)
            result = 0;
        break;
    default:
        result = 0;
        break;
    }
    return result;
}

namespace
{

/* ---- The window ---- */

/* grSstQueryHardware as the port's Glide answered it: one Voodoo2, 64 MB of
 * frame buffer, revision 222, one texture unit of 16 MB, revision 1.  The
 * frame buffer is the port's size (a Voodoo2 had 4): measureModes gives a mode
 * as many colour buffers as fit in it, and the game lists only a mode with two,
 * which a shape at a tablet's resolution has only from about 40 MB up
 * (screen_shapes.h).  Nothing else reads it. */
void queryHardware(App* app)
{
    put(app, kHardware, 1);
    put(app, kHardware + 4, 3);  // GR_SSTTYPE_Voodoo2
    put(app, kHardware + 8, 64);
    put(app, kHardware + 0xc, 222);
    put(app, kHardware + 0x10, 1);
    put(app, kHardware + 0x14, 0);
    put(app, kHardware + 0x18, 1);
    put(app, kHardware + 0x1c, 16);
}

/* 0xa83ac0: from the card, how many colour and auxiliary buffers each mode
 * can have in the frame buffer's memory, and the descriptor's card type and
 * texture memory.  port: voodoo2a gave the modes 960 wide none without a second
 * card (SLI); here that is a shape's own size, 4:3 on a screen of 720 lines
 * (screen_shapes.h). */
void measureModes(App* app, u32 info)
{
    int32_t memory = int32_t(at(app, kHardware + 8) << 20);
    const u32 type = at(app, kHardware + 4);
    const u32 rush = type == 1 ? 1 : 0;
    kRush.set(app, rush);
    u32 sli = 0;
    if (rush == 0)
        sli = at(app, kHardware + 0x14);
    if (sli != 0)
        memory += memory;
    u32 mode = kModes + thrash::kModeBytes;
    for (int i = 1; i <= 16; ++i, mode += thrash::kModeBytes)
    {
        const u32 colourBuffers = mode + thrash::kModeColourBuffers, auxBuffers = mode + thrash::kModeAuxBuffers;
        const int32_t pixels = int32_t(at(app, mode + thrash::kModeWidth) * at(app, mode + thrash::kModeHeight));
        const int32_t frame = (int32_t(at(app, mode + thrash::kModeBits)) >> 3) * pixels;
        put(app, colourBuffers, u32(memory / frame));
        if (int32_t(at(app, mode + thrash::kModeWidth)) > 0x320 && kRush(app) != 0)
            put(app, colourBuffers, 0);
        if (at(app, mode + thrash::kModeAvailable) == 0 || int32_t(at(app, colourBuffers)) <= 0)
        {
            put(app, auxBuffers, 0);
            put(app, colourBuffers, 0);
            continue;
        }
        put(app, auxBuffers, at(app, colourBuffers) - 1);
        if (int32_t(at(app, colourBuffers)) > 3)
            put(app, colourBuffers, 3);
        if (int32_t(at(app, auxBuffers)) > 3)
            put(app, auxBuffers, 3);
    }
    put(app, info + thrash::kAboutSubType, type);
    if (type == 0)
    {
        const u32 revision = at(app, kHardware + 0xc);
        if ((int32_t(revision) >> 8) == 1)
            put(app, info + thrash::kAboutSubType, 2);
        if ((int32_t(revision) >> 12) == 1)
            put(app, info + thrash::kAboutSubType, 3);
        if (revision == 0 && int32_t(at(app, kHardware + 8)) >= 6)
        {
            kTakeScreen.set(app, 0);
            put(app, info + thrash::kAboutSubType, 3);
        }
    }
    const u32 texture = kTextureMemoryHigh - kTextureMemoryLow - kTextureMemoryLow;
    put(app, info + thrash::kAboutVideoMemory, texture);
    if (int32_t(texture) > 0)
        put(app, info + thrash::kAboutVideoMemory, (texture + 0xf) & ~u32(0xf));
    put(app, info + thrash::kAboutTotalMemory, 1);
}

/* 0xa84180(mode, buffers, auxiliary): the window opened in that mode, and
 * the driver's state set to its defaults.  A window already open is closed
 * first; no buffers at all only closes it, and gives back 0. */
int32_t openMode(App* app, u32 mode, u32 buffers, u32 auxiliary)
{
    if (kFlags(app) & kWindowOpen)
    {
        closePicture();
        kFlags.set(app, uint8_t(kFlags(app) & ~kWindowOpen));
    }
    if (buffers == 0)
        return int32_t(0);
    u32 resolution = 0xff;  // GR_RESOLUTION_NONE: the window's own size, which the port's Glide did not know
    if (kRush(app) == 0 || kWindowMode(app) == 0)
        resolution = at(app, kResolutions + mode * 4);
    const u32 entry = kModes + mode * thrash::kModeBytes;
    if (auxiliary != 0 && int32_t(buffers) > int32_t(at(app, entry + thrash::kModeAuxBuffers)))
        auxiliary = 0;
    openPicture(app, kWindow(app), resolution);
    if (kRush(app) == 0)
    {
        kWidth.set(app, s_screen->getWidth());
        kHeight.set(app, s_screen->getHeight());
    }
    else
    {
        kWidth.set(app, at(app, entry + thrash::kModeWidth));
        kHeight.set(app, at(app, entry + thrash::kModeHeight));
    }
    resetTextures(app);
    s_renderer->setAlphaTestRef(kAlphaReference);
    static const u32 kDefaults[][2] = {
        {thrash::kStateTexture, 0}, {thrash::kStateCull, thrash::kCullCounterClockwise},
        {thrash::kStateTextureFilter, thrash::kFilterLinear}, {thrash::kStateShade, 1},
        {thrash::kStateTransparency, thrash::kTransparencyAlpha}, {thrash::kStateMipFilter, thrash::kMipPoint},
        {thrash::kStateClearColour, 0}, {thrash::kStateChromaKey, 0}, {thrash::kStateDither, 1},
        {thrash::kStateFogDensity, 0}, {thrash::kStateFogColour, 0xffffffff},
        {thrash::kStateBlend, thrash::kBlendSourceAlpha}, {thrash::kStateTextureAddress, thrash::kAddressClamp},
        {thrash::kStateGamma, 0x3f800000}, {thrash::kStateDepthBias, 0}, {thrash::kStateLodBias, 0},
    };
    for (const auto& pair : kDefaults)
        setState(app, pair[0], pair[1]);
    setState(app, thrash::kStateDepth, int32_t(auxiliary) >= 1 ? thrash::kDepthW : thrash::kDepthOff);
    kFlags.set(app, uint8_t(kFlags(app) | kWindowOpen));
    return 1;
}

/* The game's hook around the frame buffer's locks, when it has set one (kLockHook is 1 then).  The game's lambdas
 * are THRASH_setstate's (kStateLambdas, kStateLockWindowLambda); the port's code hands them once, the
 * driver's start's record at 0x56afd0, which nothing writes: its lock lambda
 * (+0x14) is the graphics' lock, native_frontend_appwindow.cpp's graphicsLock. */
void lockHook(App* app, u32 locking)
{
    if (kLockHook(app) != 0)
        frontend::appwindow::graphicsLock(app, locking);
}

/* ---- THRASH_is ---- */

uint8_t characterClass(App* app, uint8_t c)
{
    return byte(app, kCharacterClasses + u32(uint8_t(c + 1)));
}

/* 0xa86b30, strcmp of a host text with one in the game's memory: -1, 0 or 1. */
int32_t compareText(App* app, const char* a, u32 b)
{
    for (;; ++a, ++b)
    {
        const uint8_t x = uint8_t(*a), y = byte(app, b);
        if (x != y)
            return x < y ? -1 : 1;
        if (x == 0)
            return 0;
    }
}

}  // namespace

void traceTriangles(std::vector<GrVertex>* trace)
{
    lists::finish();
    s_trace = trace;
}

bool tracingTriangles()
{
    return s_trace != nullptr;
}

void setSwapObserver(SwapObserver observer)
{
    s_swapObserver = observer;
}

bool screenRect(int& x, int& y, int& w, int& h, int& pictureWidth, int& pictureHeight)
{
    if (!s_screen)
        return false;
    s_screen->getViewportRect(x, y, w, h);
    pictureWidth = int(s_screen->getWidth());
    pictureHeight = int(s_screen->getHeight());
    return w > 0 && h > 0 && pictureWidth > 0 && pictureHeight > 0;
}

void clearPicture(App* app)
{
    lists::finish();
    if (!s_screen || !s_renderer)
        return;
    app->unlockContext();
    s_renderer->setClipWindow(0, 0, s_screen->getWidth(), s_screen->getHeight());
    s_renderer->clear(0);
    if (s_clipWindowSet)
        s_renderer->setClipWindow(s_clipWindow[0], s_clipWindow[1], s_clipWindow[2], s_clipWindow[3]);
    app->lockContext();
}

void setDynamicResolution(u32 width, u32 height)
{
    s_dynamicWidth = width;
    s_dynamicHeight = height;
}

/* ---- voodoo2a's exports, typed (port_thrash.h) ---- */

namespace
{

constexpr u32 kCornerWords = thrash::kVertexBytes / 4;

/* A draw of the game's own left in its place among the lists still to be drawn: `work` with `corners` copied, for
 * the game may write the next one over them, and `more` after their place.  False when there are none, and it is
 * to be drawn here and now. */
bool leftToDraw(App* app, lists::Work work, std::initializer_list<const u32*> corners, u32 more = 0)
{
    if (!lists::behind())
        return false;
    u32 at;
    u32* to = lists::room(u32(corners.size()) * kCornerWords, at);
    for (const u32* const corner : corners)
    {
        std::memcpy(to, corner, thrash::kVertexBytes);
        to += kCornerWords;
    }
    lists::post(app, work, {at, more});
    return true;
}

}  // namespace

/* THRASH_drawtri(a, b, c). */
void drawTri(App* app, u32 a, u32 b, u32 c)
{
    drawTri(app, vertexAt(app, a), vertexAt(app, b), vertexAt(app, c));
}

nfs::ThrashRenderer* plainBatch(App* app, Fit& fitted)
{
    const Drawing d(app);
    if (d.twoPass || d.smooth || s_trace || s_squeezeScale != 1.0f || s_squeezeScaleY != 1.0f)
        return nullptr;
    fitted = s_fit;
    return s_renderer;
}

/* THRASH_drawtri on vertices (eight words each) the caller holds. */
void drawTri(App* app, const u32* a, const u32* b, const u32* c)
{
    const auto left = [](App* its, const u32* words) {
        const u32* const v = lists::copied(words[0]);
        triangle(Drawing(its), v, v + kCornerWords, v + 2 * kCornerWords);
    };
    if (!leftToDraw(app, left, {a, b, c}))
        triangle(Drawing(app), a, b, c);
}

/* THRASH_drawquad(a, b, c, d). */
void drawQuad(App* app, u32 a, u32 b, u32 c, u32 d)
{
    drawQuad(app, vertexAt(app, a), vertexAt(app, b), vertexAt(app, c), vertexAt(app, d));
}

/* THRASH_drawquad on vertices (eight words each) the caller holds. */
void drawQuad(App* app, const u32* a, const u32* b, const u32* c, const u32* d)
{
    const auto left = [](App* its, const u32* words) {
        const u32* const v = lists::copied(words[0]);
        quad(Drawing(its), v, v + kCornerWords, v + 2 * kCornerWords, v + 3 * kCornerWords);
    };
    if (!leftToDraw(app, left, {a, b, c, d}))
        quad(Drawing(app), a, b, c, d);
}

void drawTile(App* app, u32 texture, u32 a, u32 b, u32 c, u32 d)
{
    const u32 *const v0 = vertexAt(app, a), *const v1 = vertexAt(app, b), *const v2 = vertexAt(app, c),
              *const v3 = vertexAt(app, d);
    const auto left = [](App* its, const u32* words) {
        const u32* const v = lists::copied(words[0]);
        tile(Drawing(its), words[1], v, v + kCornerWords, v + 2 * kCornerWords, v + 3 * kCornerWords);
    };
    if (!leftToDraw(app, left, {v0, v1, v2, v3}, texture))
        tile(Drawing(app), texture, v0, v1, v2, v3);
}

/* THRASH_drawquadmesh(count, vertices, quads): four vertex indices each. */
void drawQuadMesh(App* app, u32 count, u32 vertices, u32 quads)
{
    u32 entry = quads;
    if (lists::behind())
    {
        for (int32_t i = 0; i < int32_t(count); ++i, entry += 0x10)
            drawQuad(app, meshVertex(app, vertices, entry), meshVertex(app, vertices, entry + 4),
                     meshVertex(app, vertices, entry + 8), meshVertex(app, vertices, entry + 0xc));
        return;
    }
    const Drawing d(app);
    for (int32_t i = 0; i < int32_t(count); ++i, entry += 0x10)
        quad(d, meshVertex(app, vertices, entry), meshVertex(app, vertices, entry + 4),
             meshVertex(app, vertices, entry + 8), meshVertex(app, vertices, entry + 0xc));
}

/* THRASH_drawtrimesh(count, vertices, triangles): three indices each. */
void drawTriMesh(App* app, u32 count, u32 vertices, u32 triangles)
{
    lists::finish();
    const Drawing d(app);
    u32 entry = triangles;
    for (int32_t i = 0; i < int32_t(count); ++i, entry += 0xc)
        triangle(d, meshVertex(app, vertices, entry), meshVertex(app, vertices, entry + 4),
                 meshVertex(app, vertices, entry + 8));
}

/* THRASH_drawtrifan(count, vertices): count triangles around the first
 * vertex, the n-th of it, n + 1 and n + 2. */
void drawTriFan(App* app, u32 count, u32 vertices)
{
    lists::finish();
    const Drawing d(app);
    const u32* const fan = vertexAt(app, vertices);
    for (int32_t i = 0; i < int32_t(count); ++i)
        triangle(d, fan, fan + u32(i + 1) * kCornerWords, fan + u32(i + 2) * kCornerWords);
}

/* THRASH_drawtristrip(count, vertices): count triangles along the strip, the
 * n-th of vertices n, n + 1 and n + 2 -- every other one n, n + 2, n + 1, all
 * of them wound the same way. */
void drawTriStrip(App* app, u32 count, u32 vertices)
{
    lists::finish();
    const Drawing d(app);
    for (int32_t i = 0; i < int32_t(count); ++i)
    {
        const u32* const first = vertexAt(app, vertices + u32(i) * thrash::kVertexBytes);
        const u32* const second = first + kCornerWords;
        const u32* const third = second + kCornerWords;
        if (i & 1)
            triangle(d, first, third, second);
        else
            triangle(d, first, second, third);
    }
}

/* THRASH_drawline(a, b). */
void drawLine(App* app, u32 a, u32 b)
{
    drawLine(app, vertexAt(app, a), vertexAt(app, b));
}

/* THRASH_drawline on vertices (eight words each) the caller holds. */
void drawLine(App* app, const u32* a, const u32* b)
{
    const auto left = [](App* its, const u32* words) {
        const u32* const v = lists::copied(words[0]);
        line(Drawing(its), v, v + kCornerWords);
    };
    if (!leftToDraw(app, left, {a, b}))
        line(Drawing(app), a, b);
}

/* THRASH_drawlinemesh(count, vertices, lines): two indices each. */
void drawLineMesh(App* app, u32 count, u32 vertices, u32 lines)
{
    u32 entry = lines;
    if (lists::behind())
    {
        for (int32_t i = 0; i < int32_t(count); ++i, entry += 8)
            drawLine(app, meshVertex(app, vertices, entry), meshVertex(app, vertices, entry + 4));
        return;
    }
    const Drawing d(app);
    for (int32_t i = 0; i < int32_t(count); ++i, entry += 8)
        line(d, meshVertex(app, vertices, entry), meshVertex(app, vertices, entry + 4));
}

/* THRASH_drawlinestrip(count, vertices): count lines, the n-th from vertex n
 * to n + 1. */
void drawLineStrip(App* app, u32 count, u32 vertices)
{
    lists::finish();
    const Drawing d(app);
    for (int32_t i = 0; i < int32_t(count); ++i)
        line(d, vertexAt(app, vertices + u32(i) * thrash::kVertexBytes),
             vertexAt(app, vertices + u32(i + 1) * thrash::kVertexBytes));
}

/* THRASH_drawpoint(vertex), _drawpointmesh(count, vertices, points) and
 * _drawpointstrip(count, vertices): Glide's points, of which the port's drew
 * none. */
void drawPoint(App* app, u32 vertex)
{
    lists::finish();
    NFS2_USE(app);
    NFS2_USE(vertex);
}

void drawPointMesh(App* app, u32 count, u32 vertices, u32 points)
{
    lists::finish();
    NFS2_USE(app);
    NFS2_USE(count);
    NFS2_USE(vertices);
    NFS2_USE(points);
}

void drawPointStrip(App* app, u32 count, u32 vertices)
{
    lists::finish();
    NFS2_USE(app);
    NFS2_USE(count);
    NFS2_USE(vertices);
}

/* THRASH_talloc(width, height, format, palette, levels). */
u32 tAlloc(App* app, u32 width, u32 height, u32 format, u32 palette, u32 levels)
{
    lists::finish();
    NFS2_USE(palette);
    const int32_t record = allocateTexture(app, width, height, format, levels);
    return u32(record);
}

/* THRASH_treset: 1. */
u32 tReset(App* app)
{
    lists::finish();
    resetTextures(app);
    return 1;
}

/* The port's pictures: an FSH shape (its type at +0, its width and height at
 * +4 and +6, its texels from +0x10, row after row) made one texture of its own
 * size, at most kMaxPictureSide a side, in a record of THRASH_talloc's like any
 * other -- drawn by its record, given up with the rest (THRASH_treset).  The
 * kinds taken: 565, 1555, 4444 and 8888, each as it is; 8 bits through the
 * shape's own palette and 24 bits, both made 8888.  With `blackClear` (the
 * menus' art) a 565 shape's black is see-through (8888 then, the colours
 * whole), and a palettised one keys out a colour whose alpha has no top bit,
 * as the menus' 1555 conversion of it does; elsewhere (the loading screen,
 * drawn by the game into a 16-bit screen) it is opaque.  The game's tiles of
 * 32 pixels are gone: every picture is one texture. */
namespace
{

constexpr u32 kMaxPictureSide = 2048;

/* getshapeclut's (0x4fd1c0): the palette among the records that follow a shape, or 0.  The
 * menus read its colours from +0x10 on, four bytes each: B, G, R, A. */
u32 paletteOf(App* app, u32 shape)
{
    u32 record = shape;
    while (record != 0)
    {
        const u32 type = at(app, record) & 0xff;
        if (record != shape && (type == 0x22 || type == 0x24 || type == 0x23 || type == 0x29 || type == 0x2a
                                || type == 0x2c || type == 0x2d || type == 0x2e))
            return record;
        const u32 next = u32(int32_t(at(app, record)) >> 8);
        record = next != 0 ? record + next : 0;
    }
    return 0;
}

/* The shape's texels as a picture takes them, or false for a shape not taken. */
bool pictureTexels(App* app, u32 shape, bool blackClear, nfs::TextureFormat& format, u32& width, u32& height,
                   std::vector<nfs::u8>& keyed, const void*& texels)
{
    const u32 kind = byte(app, shape);
    switch (kind)
    {
    case 0x78: format = blackClear ? nfs::TF_ARGB_8888 : nfs::TF_RGB_565; break;
    case 0x7e: format = nfs::TF_ARGB_1555; break;
    case 0x6d: format = nfs::TF_ARGB_4444; break;
    case 0x7d: format = nfs::TF_ARGB_8888; break;
    case 0x7b: format = nfs::TF_ARGB_8888; break;
    case 0x7f: format = nfs::TF_ARGB_8888; break;
    default: return false;
    }
    width = app->getMemory<nfs::u16>(shape + 4);
    height = app->getMemory<nfs::u16>(shape + 6);
    if (width == 0 || height == 0 || width > kMaxPictureSide || height > kMaxPictureSide)
        return false;
    texels = &app->getMemory<const nfs::u8>(shape + 0x10);
    const std::size_t count = std::size_t(width) * height;
    if (kind == 0x7b)
    {
        // B, G, R, A from the palette; see-through where the colour's alpha has no top bit (menus).
        const u32 palette = paletteOf(app, shape);
        if (palette == 0)
            return false;
        const nfs::u8* from = static_cast<const nfs::u8*>(texels);
        const nfs::u8* colours = &app->getMemory<const nfs::u8>(palette + 0x10);
        keyed.resize(count * 4);
        for (std::size_t i = 0; i < count; ++i)
        {
            const nfs::u8* c = colours + std::size_t(from[i]) * 4;
            keyed[i * 4] = c[0];
            keyed[i * 4 + 1] = c[1];
            keyed[i * 4 + 2] = c[2];
            keyed[i * 4 + 3] = !blackClear || (c[3] & 0x80) != 0 ? 0xff : 0;
        }
        texels = keyed.data();
        return true;
    }
    if (kind == 0x7f)
    {
        // B, G, R, opaque.
        const nfs::u8* from = static_cast<const nfs::u8*>(texels);
        keyed.resize(count * 4);
        for (std::size_t i = 0; i < count; ++i)
        {
            keyed[i * 4] = from[i * 3];
            keyed[i * 4 + 1] = from[i * 3 + 1];
            keyed[i * 4 + 2] = from[i * 3 + 2];
            keyed[i * 4 + 3] = 0xff;
        }
        texels = keyed.data();
        return true;
    }
    if (kind == 0x78 && blackClear)
    {
        // B, G, R, A, each channel widened to eight bits; black left see-through.
        const nfs::u8* from = static_cast<const nfs::u8*>(texels);
        keyed.resize(std::size_t(width) * height * 4);
        for (std::size_t i = 0; i < std::size_t(width) * height; ++i)
        {
            const u32 p = u32(from[i * 2] | from[i * 2 + 1] << 8);
            const u32 r = p >> 11 & 0x1f, g = p >> 5 & 0x3f, b = p & 0x1f;
            keyed[i * 4] = nfs::u8(b << 3 | b >> 2);
            keyed[i * 4 + 1] = nfs::u8(g << 2 | g >> 4);
            keyed[i * 4 + 2] = nfs::u8(r << 3 | r >> 2);
            keyed[i * 4 + 3] = p != 0 ? 0xff : 0;
        }
        texels = keyed.data();
    }
    return true;
}

}  // namespace

bool pictureTaken(App* app, u32 shape)
{
    nfs::TextureFormat format;
    u32 width, height;
    std::vector<nfs::u8> keyed;
    const void* texels;
    const u32 kind = byte(app, shape);
    if (kind == 0x78 || kind == 0x7b || kind == 0x7f)
    {
        // Its size alone (and a palette for 8 bits): the conversion is pictureTexture's.
        width = app->getMemory<nfs::u16>(shape + 4);
        height = app->getMemory<nfs::u16>(shape + 6);
        return width != 0 && height != 0 && width <= kMaxPictureSide && height <= kMaxPictureSide
               && (kind != 0x7b || paletteOf(app, shape) != 0);
    }
    return pictureTexels(app, shape, false, format, width, height, keyed, texels);
}

bool pictureUpdate(App* app, u32 record, u32 shape, bool blackClear)
{
    lists::finish();
    nfs::TextureFormat format;
    u32 width, height;
    std::vector<nfs::u8> keyed;
    const void* texels;
    if (record == 0 || !pictureTexels(app, shape, blackClear, format, width, height, keyed, texels))
        return false;
    if (!s_renderer)
        return true;
    const u32 start = at(app, record + kRecordStart);
    app->unlockContext();
    s_renderer->setPictureData(start, texels, width, height, format);
    app->lockContext();
    return true;
}

u32 pictureTexture(App* app, u32 shape, bool blackClear)
{
    constexpr u32 kPictureFormat = 4;  // the record's: THRASH's 565, which nothing reads back
    if (!pictureTaken(app, shape))
        return 0;
    const int32_t record = allocateTexture(app, 0x100, 0x100, kPictureFormat, 1);
    if (record != 0)
        pictureUpdate(app, u32(record), shape, blackClear);
    return u32(record);
}

/* THRASH_tupdate(record, texels, palette): the record. */
u32 tUpdate(App* app, u32 texture, u32 texels, u32 palette)
{
    lists::finish();
    NFS2_USE(palette);
    return updateTexture(app, texture, texels);
}

/* By blocks of 4 by 4 texels, each looked at with the texels right round it, which the GPU's filter mixes in at
 * its sides -- past the texture's far sides the last ones again or, wrapped, the first: a row's blocks of a kind
 * side by side are a part, and it goes on down while they are the same. */
void noteTile(App* app, u32 texture)
{
    lists::finish();
    constexpr u32 kBlock = 4, kBlocks = kTileSide / kBlock;
    enum : nfs::u8 { kEmpty = 1, kOpaque = 2 };  // both: mixed
    const u32 format = at(app, texture + kRecordFormat);
    if (!formatTaken(format))
        return;
    const nfs::u8* const texels = &app->getMemory<const nfs::u8>(at(app, texture + kRecordTexels));
    nfs::u8 kinds[kBlocks][kBlocks] = {};
    for (u32 y = 0; y < kTileSide; ++y)
        for (u32 x = 0; x < kTileSide; ++x)
        {
            const u32 alpha = alphaOf(format, texels, y * kTileSide + x);
            const nfs::u8 kind = alpha == 0 ? kEmpty : alpha == 0xff ? kOpaque : kEmpty | kOpaque;
            for (const u32 j : { (y + kTileSide - 1) % kTileSide, std::min(y + 1, kTileSide - 1) })
                for (const u32 i : { (x + kTileSide - 1) % kTileSide, std::min(x + 1, kTileSide - 1) })
                    kinds[j / kBlock][i / kBlock] |= kind;
        }
    std::vector<TilePart>& parts = tileParts()[texture];
    parts.clear();
    for (u32 j = 0; j < kBlocks; ++j)
        for (u32 i = 0, end; i < kBlocks; i = end)
        {
            const nfs::u8 kind = kinds[j][i];
            for (end = i + 1; end < kBlocks && kinds[j][end] == kind;)
                ++end;
            if (kind == kEmpty)
                continue;
            const TilePart run = { i * kBlock, j * kBlock, end * kBlock, (j + 1) * kBlock, kind == kOpaque };
            const auto above = std::find_if(parts.begin(), parts.end(), [&](const TilePart& part) {
                return part.x0 == run.x0 && part.x1 == run.x1 && part.y1 == run.y0 && part.opaque == run.opaque;
            });
            if (above != parts.end())
                above->y1 = run.y1;
            else
                parts.push_back(run);
        }
}

/* THRASH_settexture(record): 1. */
u32 setTexture(App* app, u32 texture)
{
    if (lists::behind())
    {
        lists::post(app, [](App* its, const u32* words) { setTexture(its, words[0]); }, {texture});
        return 1;
    }
    selectTexture(app, texture);
    return 1;
}

/* THRASH_window(buffer): which buffer to draw into, counted from 1; 0 is 1. */
u32 window(App* app, u32 buffer)
{
    lists::finish();
    if (buffer == 0)
        buffer = 1;
    kBuffer.set(app, buffer - 1);
    if (s_renderer)
        s_renderer->render(buffer - 1);
    return 1;
}

/* THRASH_clearwindow: colour and depth cleared to what THRASH_setstate set,
 * the arena context let go meanwhile; the depth back. */
u32 clearWindow(App* app, bool toWindow)
{
    lists::finish();
    const u32 depth = kClearDepth(app);
    if (s_renderer)
    {
        s_renderer->setShading(shadingChosen(app));
        app->unlockContext();
        s_renderer->clear(kClearColour(app), toWindow);
        app->lockContext();
    }
    return depth;
}

/* THRASH_flushwindow and THRASH_idle: nothing to do on a Voodoo2. */
void flushWindow(App* app)
{
    NFS2_USE(app);
}

void idle(App* app)
{
    NFS2_USE(app);
}

/* THRASH_pageflip: the buffers swapped -- with nothing ever pending -- the
 * arena context let go meanwhile, then the game layer's look at the frame. */
void pageFlip(App* app)
{
    lists::finish();
    if (s_renderer)
    {
        app->unlockContext();
        s_renderer->swap();
        app->lockContext();
        lists::frameDone(s_screen->framePeriod(), s_screen->presentWait());
        nfs::stopIfAsked();  // the frame's end: a thread asked to stop goes no further
        if (s_swapObserver)
            s_swapObserver(app);
    }
}

/* THRASH_sync(what): 0 waits for the card, 1 asks whether it is busy, 2 waits
 * for the start of a vertical retrace, 3 tells how much of the FIFO is free.
 * The port's Glide was never busy and had no retrace, which voodoo2a waited
 * for four million tries before it gave up, and a FIFO 0xfff short of full. */
u32 sync(App* app, u32 what)
{
    NFS2_USE(app);
    return what == 1 ? 1 : what == 3 ? 0xf000 : 0;
}

/* THRASH_clip(minX, minY, maxX, maxY): 1. */
u32 clip(App* app, u32 minX, u32 minY, u32 maxX, u32 maxY)
{
    if (lists::behind())
    {
        lists::post(app, [](App* its, const u32* words) { clip(its, words[0], words[1], words[2], words[3]); },
                    {minX, minY, maxX, maxY});
        return 1;
    }
    s_clipWindow[0] = minX;
    s_clipWindow[1] = minY;
    s_clipWindow[2] = maxX;
    s_clipWindow[3] = maxY;
    s_clipWindowSet = true;
    if (s_renderer)
        s_renderer->setClipWindow(minX, minY, maxX, maxY);
    return 1;
}

/* THRASH_lockwindow: the frame buffer locked for the game to write into, as a
 * record of voodoo2a's malloc -- the pixels, the stride, 4 (R5G6B5), the
 * window's size and the buffer -- or 0, the game's lock hook told before and,
 * when there is no lock, after.  (voodoo2a then asked for a read lock as well,
 * which the port's Glide refused.) */
u32 lockWindow(App* app)
{
    lists::finish();
    lockHook(app, 1);
    u32 record = 0;
    if (s_screen)
    {
        const u32 buffer = kBuffer(app);
        const u32 pixels = s_screen->lock(buffer);
        const u32 stride = s_screen->getWidth() * 2;
        record = thrashMalloc(app, thrash::kLockBytes);
        if (record != 0)
        {
            put(app, record + thrash::kLockData, pixels);
            put(app, record + thrash::kLockFormat, 4);
            put(app, record + thrash::kLockStride, stride);
            put(app, record + thrash::kLockWidth, kWidth(app));
            put(app, record + thrash::kLockHeight, kHeight(app));
            put(app, record + thrash::kLockBuffer, kBuffer(app));
        }
    }
    if (record == 0)
        lockHook(app, 0);
    return record;
}

/* THRASH_unlockwindow(record): the lock let go, the record freed, the hook
 * told: 1. */
u32 unlockWindow(App* app, u32 lock)
{
    lists::finish();
    if (lock != 0)
    {
        if (s_screen)
            s_screen->unlock(at(app, lock + thrash::kLockBuffer));
        thrashFree(app, lock);
        lockHook(app, 0);
    }
    return 1;
}

/* THRASH_writerect(x, y, width, height, pixels): 565 pixels written into the
 * buffer drawn into, the game's lock hook told around -- 0, from the port's
 * Glide, which did not.  (THRASH_readrect went with the screen capture, its one
 * caller.) */
u32 writeRect(App* app, u32 x, u32 y, u32 width, u32 height, u32 pixels)
{
    NFS2_USE(x);
    NFS2_USE(y);
    NFS2_USE(width);
    NFS2_USE(height);
    NFS2_USE(pixels);
    lockHook(app, 1);
    lockHook(app, 0);
    return 0;
}

/* THRASH_about: the driver described, once -- its name, what it can do, its
 * texture formats and its modes -- from a look at the card. */
u32 about(App* app)
{
    if (at(app, kInfo) == 0)
    {
        std::memset(&app->getMemory<nfs::u8>(kInfo), 0, thrash::kAboutBytes);
        put(app, kInfo + thrash::kAboutSignature, thrash::kSignature3dfx);
        put(app, kInfo + thrash::kAboutVersion, 0x68);
        for (const u32 field : {thrash::kAboutMinTextureWidth, thrash::kAboutTextureWidthMultiple,
                                  thrash::kAboutMinTextureHeight, thrash::kAboutTextureHeightMultiple,
                                  thrash::kAboutClipAlign})
            put(app, kInfo + field, 1);
        put(app, kInfo + thrash::kAboutSize, thrash::kAboutBytes);
        put(app, kInfo + thrash::kAboutMaxTextureWidth, kMaxTextureSide);  // port: voodoo2a 0x100
        put(app, kInfo + thrash::kAboutUnknownCount, 4);
        put(app, kInfo + thrash::kAboutModeCount, 0x10);
        put(app, kInfo + thrash::kAboutModes, kModes);
        put(app, kInfo + thrash::kAboutMaxTextureHeight, kMaxTextureSide);  // port: voodoo2a 0x100
        app->getMemory<nfs::u8>(kInfo + thrash::kAboutCaps) =
            nfs::u8((app->getMemory<nfs::u8>(kInfo + thrash::kAboutCaps) | 0xe) & 0xfe);
        put(app, kInfo + thrash::kAboutUnknown, kUnknownList);
        put(app, kInfo + thrash::kAboutTextureFormatCount, 9);
        put(app, kInfo + thrash::kAboutTextureFormats, kTextureFormats);
        /* the port's full colour change: THRASH format 6, ARGB 8888, taken,
         * and handed to the renderer as such. */
        put(app, kTextureFormats + 6 * 4, 1);
        app->getMemory<nfs::u8>(kFormats + 6) = nfs::u8(kTexFmtArgb8888);
        std::strcpy(&app->getMemory<char>(kInfo + thrash::kAboutName), &app->getMemory<char>(kName));
        put(app, kInfo + thrash::kAboutSubType, 0);
        if (!(kFlags(app) & kSetUp))
        {
            // glide2x.dll loaded for a look: one board, the card described.
            if (kLog(app) == 0)
                kLog.set(app, kDefaultLog);
            queryHardware(app);
        }
        measureModes(app, kInfo);
    }
    return kInfo;
}

/* THRASH_selectdisplay(board): 1 for one of the boards, else 0. */
u32 selectDisplay(App* app, u32 board)
{
    return int32_t(board) < int32_t(at(app, kHardware)) ? 1 : 0;
}

/* THRASH_init: Glide up, board 0, the modes measured.  The number of boards,
 * or 0 when it was already up.  (voodoo2a also had THRASH_restore run at its
 * exit, which never comes on the port.) */
u32 init(App* app)
{
    u32 result = 0;
    if (!(kFlags(app) & kSetUp))
    {
        if (kLog(app) == 0)
            kLog.set(app, kDefaultLog);
        queryHardware(app);
        if (0 < int32_t(at(app, kHardware)))
        {
            result = at(app, kHardware);
            measureModes(app, kInfo);
            if (result != 0)
                kFlagsWord.set(app, kSetUp);
        }
    }
    return result;
}

/* THRASH_is: how well voodoo2a would drive what there is -- for Glide 2.42 up
 * to 2.5, 100; past it, 95; older, 0.  The port's Glide never says which it
 * is: voodoo2a read its version from a buffer of its frame that nothing wrote,
 * what its stack held there; here that buffer is empty, older, 0.  (Its
 * VOODOO2_IS from the environment never is: its C library's start-up, which
 * would have filled the environment, never runs on the port.)  The game keeps
 * the export's pointer but never calls it. */
u32 is(App* app)
{
    const char* const version = "";  // the version text the Glide library never gave: empty
    if (kLog(app) == 0)
        kLog.set(app, kDefaultLog);
    queryHardware(app);
    // From its first digit, or its end.
    const char* number = version;
    while (*number != 0 && !(characterClass(app, uint8_t(*number)) & 0x20))
        ++number;
    if (compareText(app, number, kVersionLow) < 0)
        return 0;
    if (compareText(app, number, kVersionHigh) <= 0)
        return 100;
    return 95;
}

/* THRASH_setvideomode(mode, buffers, auxiliary): the game's window found, by
 * its lambda when it gave one, and the mode opened: 1 when it opened, or 0
 * for no buffers.  (voodoo2a took the screen by DirectDraw first,
 * brought the window forward and, when the game gave it a way, had the
 * window's own thread open the mode while it waited: none of which the port's
 * Win32 did anything with.) */
u32 setVideoMode(App* app, u32 mode, u32 buffers, u32 auxiliary)
{
    lists::finish();
    // The lambda the port's code hands (lockHook says where; kFindWindow is 1 then): the record's +4, AcquireWindow
    // (ea::acquireWindow), which only reads the game's window.
    if (kFindWindow(app) != 0)
        kWindow.set(app, ea::acquireWindow(app));
    const int32_t opened = openMode(app, mode, buffers, auxiliary);
    return u32(opened);
}

/* THRASH_restore: everything let go, the window first: 1. */
u32 restore(App* app)
{
    lists::finish();
    if (kFlagsWord(app) != 0)
    {
        if ((kFlags(app) & kWindowOpen))
            setVideoMode(app, 0, 0, 0);
        if (kExecute(app) != 0)
            kExecute.set(app, 0);
        closePicture();
        kLog.set(app, 0);
        kFlagsWord.set(app, 0);
    }
    return 1;
}

/* The game ends with the picture still open: the ThrashRenderer let go, then the Renderer it draws in. */
void shutdown()
{
    lists::finish();
    closePicture();
}

const SpriteFootprint* spriteFootprint(u32 texture)
{
    const auto found = footprints().find(texture);
    return found != footprints().end() ? &found->second.footprint : nullptr;
}

const SpriteOutline* spriteOutline(u32 texture, u32 alpha)
{
    const auto found = footprints().find(texture);
    if (found == footprints().end() || found->second.alphas.empty() || alpha >= found->second.footprint.mostAlpha)
        return nullptr;
    Footprint& f = found->second;
    for (const auto& known : f.outlines)
        if (known.first == alpha)
            return &known.second;
    SpriteOutline outline;
    if (!outlineOf(f.alphas.data(), f.footprint.side, alpha, outline))
        return nullptr;
    f.outlines.emplace_back(alpha, outline);
    return &f.outlines.back().second;
}

}  // namespace driver
}  // namespace port

}  // namespace nfs3hp
