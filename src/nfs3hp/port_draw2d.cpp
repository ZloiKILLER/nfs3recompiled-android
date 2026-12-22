#include "game_settings.h"
#include "native_raceload.h"
#include "port_draw2d.h"
#include "port_text.h"
#include "port_shapes.h"
#include "port_thrash.h"
#include "native_graphics.h"
#include "crt.h"
#include "native_collide.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_appfiles.h"
#include "native_render.h"
#include "native_vertices.h"

#include <cstring>
#include <optional>

/* Each sum and product rounds as the x87 code rounds it: none fused. */
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

/* The game's 2D drawing, rewritten (port_draw2d.h): the screen quad
 * (0x563ab0) and the frames' own quads filled in, clipped and drawn;
 * rectangles, boxes, panels and frames of them (0x4d81b0-0x4d8930); a line,
 * a tile's texture over a rectangle (0x4d8b80, 0x4d8ed0); the 2D screens'
 * font made, its characters, texts and titles (0x4d9240-0x4da4a0); the menus'
 * pointer, the screens started afresh (0x4dab90, 0x4daf80); the quads of 640
 * by 480 scaled to the screen (0x4db000, 0x4db380).
 *
 * What these leave in ebx, ecx and
 * edx otherwise than the caller had them is read by no caller of the game's:
 * the callers' reads after each call, followed up through callers that
 * return what they were left, reach only one, the menus' panel lines
 * (0x46d3c0) after a text drawn through drawTextAt and drawMenuText -- the
 * upper half of ebx, into the word sums of the panel's layout
 * (0x46cf30, 0x46d180), whose words it never reaches.
 *
 * The x87 is the game's: a value the code loads and stores as a float goes
 * through nfs::Float as the code has it, a word it moves by mov is copied as
 * it is (a float's bits, NaN or not). */
namespace nfs3hp
{
// nfs3hp_main.cpp: whether a finger is what moves the game's pointer.
bool fingerDrivesPointer();

namespace port
{
namespace draw2d
{

namespace
{

using nfs::Float;

/* A corner of a quad as the clipper and the drivers take it: its place on the
 * screen, its depth and w, its colour, its clip code, its texture's place. */
#pragma pack(push, 1)
struct Vertex
{
    float x, y, z, w;
    uint32_t colour;
    uint8_t code;
    uint8_t unused[3];
    float u, v;
};
/* A menu shape known: its first tile at +0xc, its name at +0x10. */
struct Shape
{
    uint8_t head[0xc];
    int16_t firstTile;
    int16_t lastTile;
    char name[4];
};
#pragma pack(pop)
static_assert(sizeof(Vertex) == 0x20, "a vertex is 0x20 bytes");
static_assert(sizeof(Shape) == 0x14, "a shape is 0x14 bytes");

/* The 2D screens' quad, which each of these fills in and draws. */
constexpr u32 kQuadAt = 0x563ab0;
constexpr Records<Vertex> kQuad{kQuadAt};
/* The menus over a race -- its pause screens -- drawn as quads near the eye,
 * placed from 640 by 480; the 2D screens otherwise. */
constexpr Var<int32_t> kOverRace{0x559234};
/* The driver's flags: softtria's, the software triangles'. */
constexpr Var<uint8_t> kDriverFlags{0x7a3a58};
constexpr uint8_t kSofttria = 2, kSoftware = 6;
/* The 2D screens' depth and w. */
constexpr Var<float> kScreenDepth{0x563aa8}, kScreenW{0x563aac};
/* A pause screen's depth and w, and the texture's 1 and 0 (floats' bits). */
constexpr uint32_t kNearDepth = 0x37800080, kNearW = 0x3f7fff00, kOne = 0x3f800000, kTexel = 0x3b800000;
/* The clip's bounds, compared as the floats' bits: w, the left, the bottom,
 * the top, the right. */
constexpr Var<int32_t> kClipFar{0x7d34f8}, kClipLeft{0x7d34fc}, kClipBottom{0x7d3500}, kClipTop{0x7d3504};
constexpr Var<int32_t> kClipRight{0x7d350c};
/* The screen's size. */
constexpr Var<int32_t> kScreenWidth{0x7cdac8}, kScreenHeight{0x7cdacc};
/* The 640 by 480 measure: a 640th and a 480th, twice over. */
constexpr Var<double> kArtPerWidth{0x5496ec}, kArtPerHeight{0x5496f4};
constexpr Var<double> kShadePerWidth{0x5496fc}, kShadePerHeight{0x549704};
/* The fonts' constants: -1, an eighth, the pointer's 32 pixels. */
constexpr Var<float> kMinusOne{0x5496cc}, kPointerSize{0x5496e4};
constexpr Var<double> kEighth{0x5496d4};

/* The 2D screens' font: which of the fonts (the accented one, 0x24, its
 * characters found among the accented; 0x10 and 0xd at a half and three
 * quarters of their width), the colour, its texture's, a pixel's nudge to the
 * right (0 or 1; none with softtria), the language's accented characters,
 * the line the menus' highlight runs down. */
constexpr Var<int32_t> kFont{0x664650};
constexpr int32_t kAccentedFont = 0x24, kHalfFont = 0x10, kThreeQuarterFont = 0xd;
constexpr Var<uint32_t> kTextColour{0x563aa4}, kTextColourMore{0x559434};
constexpr Var<uint32_t> kFontTexture{0x8b7624};
constexpr Table<uint32_t> kFontTextures{0x8b7624};
constexpr Var<int32_t> kFontTextureIndex{0x8b7620};
constexpr Var<int32_t> kNudge{0x563aa0};
constexpr Var<u32> kAccents{0x564180};
constexpr Table<u32> kLanguageAccents{0x564160};
constexpr int32_t kFrench = 2;
constexpr Var<int32_t> kHighlightLine{0x7a1b98};
constexpr uint32_t kHighlight = 0xffe440;
/* The font's characters' squares: their places, widths and heights, a byte
 * each by the character's number (its code less 0x20, an accented one's 0xe0
 * on). */
constexpr Table<uint8_t> kGlyphU{0x8b7858}, kGlyphV{0x8b774a}, kGlyphWidth{0x8b7966}, kGlyphHeight{0x8b763c};
/* The font's bitmap as it is drawn into: the next place, the row's tallest,
 * the tallest row's. */
constexpr Var<u32> kFontBitmap{0x8b761c};
constexpr Var<int32_t> kFontX{0x8b7618}, kFontY{0x8b7614}, kRowHeight{0x564178}, kTallestRow{0x56417c};
/* The cosines: a quarter turn of 0x100 steps. */
constexpr Table<int32_t> kCosines{0x5672ac};
/* A title's sweep: three steps a character, counted down. */
constexpr Var<int32_t> kSweep{0x564184};

/* The menu shapes known, their tiles, how many of each. */
constexpr Records<Shape> kShapes{0x8b48c0};
constexpr Table<uint32_t> kTileTextures{0x8b5090, 0xc};
constexpr Var<int32_t> kShapeCount{0x8b7628}, kTileCount{0x8b762c};
constexpr int32_t kShapeSlots = 100;

/* The pointer: where it is, its kind (-2 none) and picture, the clock it
 * moved on by, whether the pointers are loaded; each kind's ten pictures'
 * textures and hot spots. */
constexpr Var<int32_t> kPointerX{0x55e5e4}, kPointerY{0x55e5e8};
constexpr Var<int32_t> kPointerKind{0x563d3c}, kPointerPicture{0x563d48}, kPointerMoved{0x563d44};
constexpr Var<int32_t> kPointersLoaded{0x8b7630};
constexpr Var<int32_t> kClock{0x79c1a4};
constexpr u32 kPointerTextures = 0x563b34, kPointerSpots = 0x563d4c;

/* What is not this file's: the render state, the clipped quad and line, a key. */

/* The render states these set: a texture, alpha's, a quad drawn by softtria. */
constexpr u32 kStateTexture = 1, kStateAlpha = 6, kStateShape = 0x2bf, kStateBlend = 2;
/* EA's bitmaps and fonts: a bitmap made, drawn into and let go; a font of a
 * file chosen, its colours, a character's width, its height (by pointers),
 * the character drawn; the file loaded and freed; sprintf. */
constexpr Var<uint8_t> kScreenDepthBits{0x565010};
/* The .ffn files' names: the accented font, the screens' font; the path. */
constexpr u32 kAccentedFontName = 0x5496b0, kScreenFontName = 0x5496bc, kFontPath = 0x7a2e34;
constexpr u32 kNoShape = 0x549630;  // "ERROR: shape %d"
/* The shapes' and the screens' functions: a shape made a texture, the
 * textures let go, the screens' states. */

uint32_t bitsOf(float f)
{
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}

float fromBits(uint32_t b)
{
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}

/* fld and fstp of a float; fild and fstp of a dword. */
float viaX87(float f)
{
    return float(Float(f));
}

float ofInt(int32_t i)
{
    return float(Float(i));
}

/* mov eax, v; sar edx, 0x1f; sub eax, edx; sar eax, 1: v halved toward 0. */
int32_t half(int32_t v)
{
    return int32_t(uint32_t(v) - uint32_t(v >> 31)) >> 1;
}

/* sar edx, 0x1f; shl edx, n; sbb eax, edx; sar eax, n: over 2^n toward 0. */
int32_t over(int32_t v, int n)
{
    return v < 0 ? int32_t(uint32_t(v) + ((1u << n) - 1)) >> n : v >> n;
}

/* The cosine of `angle` (0x100 a quarter turn) from the table, as the code
 * folds an angle into its quarter: a step past 0x100 the table's mirror, past
 * 0x200 the cosine's sign turned. */
int32_t cosine(App* app, int32_t angle)
{
    const uint32_t c = uint32_t(angle) + 0x100;
    const uint32_t negate = (c >> 9) & 1 ? 0xffffffffu : 0;
    const uint32_t mirror = (c >> 8) & 1 ? 0xffffffffu : 0;
    const uint32_t step = ((uint32_t(angle) ^ mirror) & 0xff) - mirror;
    return int32_t((uint32_t(kCosines(app, int32_t(step))) ^ negate) - negate);
}

/* The clip code of the vertex at `at`: 0x10 behind the eye or past the far
 * clip, else 8 above the clip, 4 below, 1 left of it, 2 right of it. */
uint8_t clipCode(App* app, const Vertex& v)
{
    const int32_t w = int32_t(bitsOf(v.w));
    if (w < 0 || w >= kClipFar(app))
        return 0x10;
    uint8_t code = 0;
    const int32_t y = int32_t(bitsOf(v.y));
    if (y < 0 || y < kClipTop(app))
        code |= 8;
    else if (y > kClipBottom(app))
        code |= 4;
    const int32_t x = int32_t(bitsOf(v.x));
    if (x < 0 || x < kClipLeft(app))
        code |= 1;
    else if (x > kClipRight(app))
        code |= 2;
    return code;
}

uint8_t clipCode(App* app, u32 at)
{
    return clipCode(app, load<Vertex>(app, at));
}

/* The clip codes of the four corners of the quad at `at`. */
void markCorners(App* app, u32 at)
{
    for (u32 corner = 0; corner < 4; ++corner)
        record<Vertex>(app, at + 0x20 * corner).code = clipCode(app, at + 0x20 * corner);
}

/* The clip codes of the four corners of a quad the function holds. */
void markCorners(App* app, Vertex (&quad)[4])
{
    for (Vertex& corner : quad)
        corner.code = clipCode(app, corner);
}

/* A quad the function holds clipped and drawn. */
void drawQuad(App* app, Vertex (&quad)[4])
{
    static_assert(sizeof(Vertex) == 0x20, "a vertex is eight words");
    u32* const words = reinterpret_cast<u32*>(&quad[0]);
    vertices::quadClippedOn(app, words, words + 8, words + 16, words + 24);
}

/* The quad at `at` clipped and drawn (the clipper lays its frame at esp, under the return address's slot). */
void drawQuad(App* app, u32 at, u32& r)
{
    r = vertices::quadClipped(app, at, at + 0x20, at + 0x40, at + 0x60);
}

/* The render state `state` set to `value`: the answer in `r`. */
void renderState(App* app, u32 state, u32 value, u32& r)
{
    const u32 answer = graphics::stateAnswer(app, state, value);
    r = answer;
}

/* The screen quad's depth and w as the 2D screens have them: the first
 * corner's last, through the x87, each of the others through it but the last
 * corner's depth, copied. */
void screenDepths(App* app)
{
    const float depth = kScreenDepth(app), w = kScreenW(app);
    kQuad(app, 0).w = viaX87(w);
    kQuad(app, 1).z = viaX87(depth);
    kQuad(app, 1).w = viaX87(w);
    kQuad(app, 2).z = viaX87(depth);
    kQuad(app, 2).w = viaX87(w);
    kQuad(app, 3).z = depth;
    kQuad(app, 3).w = viaX87(w);
    kQuad(app, 0).z = viaX87(depth);
}

}  // namespace

/* ---- 0x4d5840 ---- */

int32_t clipCodes(App* app, int32_t count, u32 vertices, u32 quads)
{
    int32_t i = 0;
    for (; i < count; ++i, quads += 0x10)
        for (u32 corner = 0; corner < 4; ++corner)
        {
            const u32 at = (app->getMemory<u32>(quads + 4 * corner) << 5) + vertices;
            record<Vertex>(app, at).code = clipCode(app, at);
        }
    return i;
}

/* ---- 0x4d81b0 ---- */

int32_t shadedRectangle(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                       const uint32_t colours[4])
{
    u32 r;
    if (kOverRace(app) != 0)
    {
        for (int32_t corner = 0; corner < 4; ++corner)
        {
            kQuad(app, corner).z = fromBits(kNearDepth);
            kQuad(app, corner).w = fromBits(kNearW);
        }
        left = text::screenX(app, left);
        right = text::screenX(app, right);
        top = text::screenY(app, top);
        bottom = text::screenY(app, bottom);
    }
    else
    {
        screenDepths(app);
    }
    kQuad(app, 3).x = ofInt(left);
    kQuad(app, 2).x = ofInt(right);
    kQuad(app, 1).y = ofInt(top);
    kQuad(app, 3).y = ofInt(bottom);
    kQuad(app, 0).colour = colours[0];
    kQuad(app, 0).x = viaX87(kQuad(app, 3).x);
    kQuad(app, 1).x = viaX87(kQuad(app, 2).x);
    kQuad(app, 0).y = viaX87(kQuad(app, 1).y);
    kQuad(app, 2).y = viaX87(kQuad(app, 3).y);
    kQuad(app, 1).colour = colours[1];
    kQuad(app, 2).colour = colours[2];
    kQuad(app, 3).colour = colours[3];
    renderState(app, kStateTexture, 0, r);
    markCorners(app, kQuadAt);
    if ((kDriverFlags(app) & kSofttria) != 0)
    {
        renderState(app, kStateShape, 2, r);
        driver::drawQuad(app, kQuadAt, kQuadAt + 0x20, kQuadAt + 0x40, kQuadAt + 0x60);
        renderState(app, kStateShape, 0, r);
    }
    else
        drawQuad(app, kQuadAt, r);
    return int32_t(r);
}

/* ---- 0x4d8550 ---- */

int32_t gradient(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                uint32_t from, uint32_t to)
{
    const uint32_t colours[4] = {from, to, to, from};
    return shadedRectangle(app, left, top, right, bottom, colours);
}

/* ---- 0x4d8860 ---- */

int32_t shadedBox(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                 const uint32_t colours[4])
{
    u32 r;
    if ((kDriverFlags(app) & kSofttria) != 0)
        renderState(app, kStateAlpha, 1, r);
    const int32_t drawn = shadedRectangle(app, x, y, x + width, y + height, colours);
    if ((kDriverFlags(app) & kSofttria) != 0)
    {
        renderState(app, kStateAlpha, 0, r);
        return int32_t(r);
    }
    return drawn;
}

/* ---- 0x4d8910 ---- */

int32_t filled(App* app, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t colour)
{
    return gradient(app, x, y, x + width, y + height, colour, colour);
}

/* ---- 0x4d8930 ---- */

int32_t outline(App* app, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t colour)
{
    u32 r;
    if ((kDriverFlags(app) & kSofttria) != 0)
        renderState(app, kStateAlpha, 1, r);
    const int32_t right = x + width, bottom = y + height;
    gradient(app, x - 1, y - 1, x, bottom + 1, colour, colour);
    gradient(app, right, y - 1, right + 1, bottom + 1, colour, colour);
    gradient(app, x - 1, y - 1, right + 1, y, colour, colour);
    const int32_t drawn = gradient(app, x - 1, bottom, right + 1, bottom + 1, colour, colour);
    if ((kDriverFlags(app) & kSofttria) != 0)
    {
        renderState(app, kStateAlpha, 0, r);
        return int32_t(r);
    }
    return drawn;
}

/* ---- 0x4d89f0 ---- */

int32_t panel(App* app, int32_t x, int32_t y, int32_t width, int32_t height)
{
    constexpr uint32_t kDark = 0xff282828, kLight = 0xff727eb3, kBlack = 0xff000000;
    const int32_t right = x + width, bottom = y + height;
    gradient(app, x, y, right, bottom, kDark, kDark);
    gradient(app, x - 1, y - 1, x, bottom + 1, kLight, kLight);
    gradient(app, right, y - 1, right + 1, bottom + 1, kBlack, kBlack);
    gradient(app, x - 1, y - 1, right + 1, y, kLight, kLight);
    return gradient(app, x - 1, bottom, right + 1, bottom + 1, kBlack, kBlack);
}

/* ---- 0x4d8ac0 ---- */

int32_t fieldBox(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                const uint32_t colours[4])
{
    constexpr uint32_t kLight = 0xff727eb3, kBlack = 0xff000000;
    const int32_t right = x + width, bottom = y + height;
    shadedRectangle(app, x, y, right, bottom, colours);
    line(app, x, y - 1, x, bottom, kLight, kBlack);
    line(app, right, y - 1, right, bottom, kLight, kBlack);
    line(app, x, y - 1, right, y - 1, kLight, kLight);
    return line(app, x, bottom, right, bottom, kBlack, kBlack);
}

/* 0x4d8ac0's: the field, but nothing (x back) on a race's pause screens. */
int32_t drawFieldBoxOf(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                      const uint32_t colours[4])
{
    if (kOverRace(app) != 0)
        return x;
    return fieldBox(app, x, y, width, height, colours);
}

/* ---- 0x4d8ed0 ---- */

int32_t line(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t from, uint32_t to)
{
    u32 r;
    if ((kDriverFlags(app) & kSofttria) != 0)
        renderState(app, kStateAlpha, 1, r);
    Vertex& q0 = kQuad(app, 0);
    Vertex& q1 = kQuad(app, 1);
    Vertex& q2 = kQuad(app, 2);
    Vertex& q3 = kQuad(app, 3);
    const float depth = kScreenDepth(app), w = kScreenW(app);
    q3.z = viaX87(depth);
    q3.w = viaX87(w);
    q2.z = viaX87(q3.z);
    q2.w = viaX87(q3.w);
    q3.colour = from;
    q0.colour = from;
    q3.x = ofInt(x0);
    q2.x = ofInt(x1);
    q2.y = ofInt(y0);
    q3.y = ofInt(y1);
    q1.z = viaX87(q2.z);
    q1.w = viaX87(q2.w);
    q0.x = viaX87(q3.x);
    q1.x = viaX87(q2.x);
    q0.y = viaX87(q2.y);
    q1.y = viaX87(q3.y);
    q0.z = q1.z;
    q2.colour = to;
    q1.colour = to;
    q0.w = viaX87(q1.w);
    renderState(app, kStateTexture, 0, r);
    // Its two ends.
    for (int32_t corner = 0; corner < 2; ++corner)
        kQuad(app, corner).code = clipCode(app, kQuad.address(corner));
    const u32 lineDone = render::lineDrawn(app, kQuadAt, kQuadAt + 0x20);
    r = lineDone;
    if ((kDriverFlags(app) & kSofttria) != 0)
        renderState(app, kStateAlpha, 0, r);
    return int32_t(r);
}

/* 0x4d8ed0's: the line, but nothing (x0 back) on a race's pause screens. */
int32_t drawLineOf(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t from,
                  uint32_t to)
{
    if (kOverRace(app) != 0)
        return x0;
    return line(app, x0, y0, x1, y1, from, to);
}

/* ---- 0x4d8b80 ---- */

int32_t tileRectangle(App* app, int32_t shape, int32_t left, int32_t right, int32_t top,
                     int32_t bottom, uint32_t from, uint32_t to)
{
    u32 r;
    const int32_t tile = kShapes(app, shape).firstTile;
    if (tile == -1)
    {
        // A shape not loaded: said in the log, and a key waited for.
        raceload::noHook(app);
        const u32 key = ea::waitKey(app);
        return int32_t(key);
    }
    Vertex& q0 = kQuad(app, 0);
    Vertex& q1 = kQuad(app, 1);
    Vertex& q2 = kQuad(app, 2);
    Vertex& q3 = kQuad(app, 3);
    const float depth = kScreenDepth(app), w = kScreenW(app);
    q3.z = viaX87(depth);
    q3.w = viaX87(w);
    q2.z = viaX87(q3.z);
    q2.w = viaX87(q3.w);
    q3.colour = from;
    q0.colour = from;
    q3.x = ofInt(left);
    q2.x = ofInt(right);
    q1.y = ofInt(top);
    q1.z = viaX87(q2.z);
    q1.w = viaX87(q2.w);
    q0.x = viaX87(q3.x);
    q1.x = viaX87(q2.x);
    q0.y = viaX87(q1.y);
    q2.colour = to;
    q1.colour = to;
    q0.z = viaX87(q1.z);
    q0.w = viaX87(q1.w);
    q3.y = ofInt(bottom);
    q2.y = viaX87(q3.y);
    renderState(app, kStateTexture, kTileTextures(app, tile), r);
    markCorners(app, kQuadAt);
    drawQuad(app, kQuadAt, r);
    return int32_t(r);
}

/* 0x4d8b80's: tileRectangle -- nothing on a race's pause screens. */
int32_t drawTileRectangleOf(App* app, int32_t shape, int32_t left, int32_t right, int32_t top,
                           int32_t bottom, uint32_t from, uint32_t to)
{
    if (kOverRace(app) != 0)
        return shape;
    return tileRectangle(app, shape, left, right, top, bottom, from, to);
}

/* ---- 0x4d9320 ---- */

int32_t accented(App* app, u32 c)
{
    const u32 language = u32(gameSettings(app).language);
    u32 accents = kAccents(app);
    uint8_t letter = uint8_t(c);
    if (gameSettings(app).language == kFrench && (letter == 0xc9 || letter == 0xe9))
    {
        // In French an e acute is an E.
        letter = uint8_t(crt::toupper(app, 0x65));
    }
    else if (letter >= 0xe0)
    {
        letter = uint8_t(letter - 0x20);
    }
    else
    {
        letter = uint8_t(crt::toupper(app, c & 0xff));
    }
    for (int32_t place = 0xe0;; ++place, ++accents)
    {
        const uint8_t a = app->getMemory<uint8_t>(accents);
        if (a == 0)
            return 0xe0;
        if (a == letter)
            return place;
    }
}

/* ---- 0x4d9240 ---- */

int32_t glyph(App* app, u32 text, int32_t index)
{
    const u32 measured = frontend::ealibrary::textMeasureUpTo(app, text, 1u);
    kGlyphWidth.set(app, index, uint8_t(measured + 1));
    // Its height, and the box's other numbers it is not asked for.
    u32 box[4] = {};
    frontend::appfiles::host::textMeasureBox(app, arena::text(app, text), nfs::s32(1), &box[0], &box[1], &box[2],
                                         &box[3]);
    const uint8_t measuredHeight = uint8_t(box[3]);
    kGlyphHeight.set(app, index, measuredHeight);
    const int32_t height = kGlyphHeight(app, index);
    if (height > kRowHeight(app))
        kRowHeight.set(app, height);
    const int32_t x = kFontX(app);
    if (int32_t(kGlyphWidth(app, index)) + x + 4 > 0xff)
    {
        // The next row.
        const int32_t row = kRowHeight(app);
        kFontY.set(app, kFontY(app) + row);
        if (row > kTallestRow(app))
            kTallestRow.set(app, row);
        kFontX.set(app, 0);
        kRowHeight.set(app, 0);
    }
    kGlyphU.set(app, index, uint8_t(kFontX(app)));
    kGlyphV.set(app, index, uint8_t(kFontY(app)));
    frontend::ealibrary::textDrawAt(app, text, u32(kFontX(app)), u32(kFontY(app)));
    return int32_t(kGlyphWidth(app, index));
}

/* ---- 0x4d93a0 ---- */

int32_t makeScreenFont(App* app)
{
    // The .ffn file's name, then a character to draw: 0x100 bytes in the arena, for sprintf, the file's
    // load and EA's font take it by address.
    const arena::Locals buffer(app, 0x100);
    const u32 name = buffer.address();
    u32 r;
    // A bitmap of 256 by 256, 32 bits, drawn into.
    r = frontend::ealibrary::windowBitmapCreateDefault(app, 0x100u, 0x100u, 0x20u, 0u);
    kFontBitmap.set(app, r);
    frontend::eadisplay::bitmapDrawInto(app, r);
    frontend::ealibrary::drawClearClip(app, kScreenDepthBits(app) == 8 ? 0xffu : 0u);
    kFontTextureIndex.set(app, 0);
    kFontY.set(app, 0);
    kFontX.set(app, 0);
    if (uint32_t(gameSettings(app).language) <= 5)
        kAccents.set(app, kLanguageAccents(app, std::int32_t(gameSettings(app).language)));
    // The accented characters, from the accented font.
    u32 accents = kAccents(app);
    crt::sprintf(app, name, kAccentedFontName, arena::Words({kFontPath}));
    const u32 accentedFile = ea::loadWhole(app, name, 0x10u);
    u32 file = accentedFile;
    frontend::ealibrary::fontUse(app, file);
    const u32 first = frontend::ealibrary::colourPack(app, 0u);
    const u32 second = frontend::ealibrary::colourPack(app, 0xffffffu);
    frontend::ealibrary::fontSetColours(app, second, first);
    app->getMemory<uint8_t>(name + 1) = 0;
    u32 index = 0xe0;
    for (;; ++accents, ++index)
    {
        const uint8_t c = app->getMemory<uint8_t>(accents);
        if (c == 0)
            break;
        app->getMemory<uint8_t>(name) = c == 'R' ? 'r' : c;
        if (c == '-')
            app->getMemory<uint8_t>(name) = '_';
        const int32_t width = glyph(app, name, int32_t(index));
        kFontX.set(app, kFontX(app) + width);
    }
    ea::purgeBlock(app, file);
    // The rest, from the screens' font.
    kFontX.set(app, 0);
    kFontY.set(app, 0x80);
    crt::sprintf(app, name, kScreenFontName, arena::Words({kFontPath}));
    const u32 screenFile = ea::loadWhole(app, name, 0x10u);
    file = screenFile;
    frontend::ealibrary::fontUse(app, file);
    const u32 screenFirst = frontend::ealibrary::colourPack(app, 0u);
    const u32 screenSecond = frontend::ealibrary::colourPack(app, 0xffffffu);
    frontend::ealibrary::fontSetColours(app, screenSecond, screenFirst);
    app->getMemory<uint8_t>(name + 1) = 0;
    u32 fontX = 0;
    for (u32 c = 0x20; c < 0x100; ++c)
    {
        app->getMemory<uint8_t>(name) = uint8_t(c);
        const int32_t width = glyph(app, name, int32_t(c - 0x20));
        fontX = u32(kFontX(app)) + u32(width);
        kFontX.set(app, int32_t(fontX));
    }
    // The bitmap the font's texture.
    frontend::eadisplay::bitmapDrawToScreen(app);
    const u32 slot = kFontTextures.address(kFontTextureIndex(app));
    const u32 shape = app->getMemory<u32>(kFontBitmap(app) + 0x20);
    const int32_t textured = shapes::textureOf(app, slot, shape, 0x100, (kDriverFlags(app) & kSofttria) != 0 ? 3u : 0u);
    r = u32(textured);
    r = frontend::ealibrary::windowBitmapFree(app, kFontBitmap(app));
    const u32 purged = ea::purgeBlock(app, file);
    r = purged;
    return int32_t(r);
}

/* ---- 0x4daf80 ---- */

int32_t resetScreens(App* app)
{
    u32 r;
    collide::screenStates(app);
    shapes::texturesLetGo(app);
    makeScreenFont(app);
    for (int32_t i = 0; i < kShapeSlots; ++i)
        kShapes(app, i).firstTile = -1;
    kShapeCount.set(app, 1);
    kTileCount.set(app, 0);
    for (int32_t i = 0; i < kShapeSlots; ++i)
        kShapes(app, i).name[0] = 0;
    renderState(app, kStateBlend, 0, r);
    return int32_t(r);
}

/* ---- 0x4d95c0 ---- */

int32_t screenCharacter(App* app, int32_t u, int32_t v, int32_t x, int32_t y, int32_t width,
                       int32_t height, uint32_t colour, u32 measure)
{
    if (kOverRace(app) != 0)
        return width;
    const float kU = fromBits(kTexel), kV = fromBits(kTexel);
    uint32_t topColour = colour, bottomColour = colour;
    int32_t advance, drawn;
    if (kFont(app) == kAccentedFont)
    {
        // The accented font overlaps its characters by a pixel; the menus'
        // highlight its own shadowed colour, white where the line crosses it.
        const uint32_t rgb = colour & 0xffffff;
        u += 1;
        y += 4;
        v += 3;
        advance = width - 1;
        drawn = height - 1;
        if (rgb == kHighlight)
        {
            topColour = 0xfffff180;
            bottomColour = 0xffd0ae28;
            if (kHighlightLine(app) > x && kHighlightLine(app) < x + advance)
                topColour = bottomColour = 0xffffffff;
        }
    }
    else
    {
        const int32_t halfHeight = half(height), halfWidth = half(width);
        if (kFont(app) == kHalfFont)
        {
            u += 1;
            y += 3;
            advance = halfWidth;
            v += 4;
            drawn = halfHeight;
        }
        else if (kFont(app) == kThreeQuarterFont)
        {
            advance = halfWidth + over(width, 2);
            drawn = over(height, 2) + halfHeight;
        }
        else
        {
            drawn = height;
            advance = width;
        }
    }
    if (drawn < 1)
        return advance;
    const float uf = ofInt(u), vf = ofInt(v);
    if (measure != 0)
        return advance;
    Vertex& q0 = kQuad(app, 0);
    Vertex& q1 = kQuad(app, 1);
    Vertex& q2 = kQuad(app, 2);
    Vertex& q3 = kQuad(app, 3);
    const float depth = kScreenDepth(app), w = kScreenW(app);
    q3.z = viaX87(depth);
    q3.w = viaX87(w);
    q2.z = q3.z;
    q2.w = viaX87(q3.w);
    q1.colour = topColour;
    q0.colour = topColour;
    q1.y = ofInt(y);
    const Float bottom = Float(y + drawn);
    q1.z = viaX87(q2.z);
    q1.w = viaX87(q2.w);
    q0.y = viaX87(q1.y);
    q3.y = float(bottom);
    q0.z = viaX87(q1.z);
    q3.colour = bottomColour;
    q2.colour = bottomColour;
    q0.w = viaX87(q1.w);
    q2.y = viaX87(q3.y);
    q3.x = ofInt(x);
    q0.x = viaX87(q3.x);
    const Float right = Float(x + advance);
    q2.x = float(right);
    q1.x = float(right);
    if ((kDriverFlags(app) & kSofttria) != 0)
        kNudge.set(app, 0);
    // The texture's corners, a 256th of the texture a texel.
    const Float u0 = fp::mul(Float(uf), Float(kU));
    const Float v0 = fp::mul(Float(vf), Float(kV));
    const Float u1 = fp::mul(Float(kU), fp::add(Float(width), Float(uf)));
    const Float v1 = fp::mul(Float(kV), fp::add(Float(vf), Float(height)));
    const float nudge = ofInt(kNudge(app));
    const Float x0 = fp::add(Float(q0.x), Float(nudge));
    const Float x1 = fp::add(Float(q1.x), Float(nudge));
    q3.u = float(u0);
    q1.v = float(v0);
    q0.x = float(x0);
    q1.x = float(x1);
    q0.u = viaX87(q3.u);
    q0.v = viaX87(q1.v);
    q2.u = float(u1);
    q3.v = float(v1);
    q1.u = q2.u;
    q2.v = float(v1);
    u32 r;
    const bool shape = (kDriverFlags(app) & kSofttria) != 0 && kNudge(app) == 0;
    if (shape)
        renderState(app, kStateShape, 1, r);
    markCorners(app, kQuadAt);
    // Drawn twice, to stand out, but with softtria or in the accented font.
    drawQuad(app, kQuadAt, r);
    if ((kDriverFlags(app) & kSofttria) == 0 && kFont(app) != kAccentedFont)
        drawQuad(app, kQuadAt, r);
    if ((kDriverFlags(app) & kSofttria) != 0 && kNudge(app) == 0)
        renderState(app, kStateShape, 0, r);
    // The quad's texture as it was.
    q1.v = 0.0f;
    q0.v = 0.0f;
    q0.u = 0.0f;
    q3.v = fromBits(kOne);
    q2.v = fromBits(kOne);
    q2.u = fromBits(kOne);
    q1.u = fromBits(kOne);
    q3.u = 0.0f;
    return advance;
}

/* 0x4d95c0 (stdcall 0x14): a character of a 2D screen's font drawn as the
 * screen quad: its square of the font's texture at eax, edx, [esp+4] wide
 * and [esp+8] high, at x ebx, y ecx, in the colour [esp+0xc] -- unless
 * [esp+0x14], which only measures it ([esp+0x10] the character, unread).
 * How far on the next character goes in eax: its width, less in the fonts
 * that overlap their characters.  Nothing on a race's pause screens, where it
 * is as wide as it is. */
/* ---- 0x4d9b90 ---- */

int32_t turnedCharacter(App* app, int32_t u, int32_t v, int32_t x, int32_t y, int32_t width,
                       int32_t height, uint32_t colour, u32 measure, int32_t turn, uint32_t scale)
{
    const float kU = fromBits(kTexel), kV = fromBits(kTexel);
    uint32_t topColour = colour, bottomColour = colour;
    int32_t scaledWidth, scaledHeight;
    if (kFont(app) == kAccentedFont)
    {
        // The accented font overlaps its characters by a pixel; the menus'
        // highlight (in its colour less a step) its own shadowed colour.
        const Float minusOne = Float(kMinusOne(app));
        const Float w = fp::add(Float(width), minusOne);
        const Float h = fp::add(minusOne, Float(height));
        const Float s = Float(fromBits(scale));
        const Float sw = fp::mul(w, s), sh = fp::mul(s, h);
        u += 1;
        v += 3;
        y += 4;
        scaledWidth = chopped<int32_t>(sw);
        scaledHeight = chopped<int32_t>(sh);
        if (colour == 0x1ffe43f)
        {
            bottomColour = 0xffd0ae28;
            topColour = 0xfffff180;
        }
    }
    else
    {
        const Float s = Float(fromBits(scale));
        const Float sw = fp::mul(Float(width), s), sh = fp::mul(s, Float(height));
        scaledWidth = chopped<int32_t>(sw);
        scaledHeight = chopped<int32_t>(sh);
    }
    if (kOverRace(app) != 0 || scaledHeight < 1)
        return scaledWidth;
    const float uf = ofInt(u), vf = ofInt(v);
    if (measure != 0)
        return scaledWidth;
    // Its top edge turned about its middle: the cosine of the turn, a 1024th
    // of the table's, of each half of its width, an eighth of a pixel's 1024th.
    const int32_t c = over(cosine(app, int32_t(int64_t(turn) % 0x400)), 10);
    const int32_t lean = over(int32_t(uint32_t(scaledWidth) * uint32_t(c)), 7);
    Vertex& q0 = kQuad(app, 0);
    Vertex& q1 = kQuad(app, 1);
    Vertex& q2 = kQuad(app, 2);
    Vertex& q3 = kQuad(app, 3);
    q3.colour = bottomColour;
    q2.colour = bottomColour;
    q1.colour = topColour;
    q0.colour = topColour;
    const int32_t left = x + half(scaledWidth) - lean;
    const int32_t right = half(scaledWidth + 1) + x + lean;
    const float depth = kScreenDepth(app), w = kScreenW(app);
    q3.z = depth;
    q3.w = viaX87(w);
    q1.y = ofInt(y);
    q2.z = viaX87(q3.z);
    q2.w = viaX87(q3.w);
    q0.y = viaX87(q1.y);
    q1.z = q2.z;
    q1.w = viaX87(q2.w);
    q0.z = q1.z;
    q0.w = viaX87(q2.w);
    q3.x = ofInt(left);
    q0.x = ofInt(left);
    const Float bottom = Float(y + scaledHeight);
    q2.x = ofInt(right);
    q3.y = float(bottom);
    q1.x = q2.x;
    q2.y = float(bottom);
    if ((kDriverFlags(app) & kSofttria) != 0)
        kNudge.set(app, 0);
    // The texture's corners, a 256th of the texture a texel.
    const Float u0 = fp::mul(Float(uf), Float(kU));
    const Float v0 = fp::mul(Float(vf), Float(kV));
    const Float u1 = fp::mul(Float(kU), fp::add(Float(uf), Float(width)));
    const Float v1 = fp::mul(fp::add(Float(vf), Float(height)), Float(kV));
    const float nudge = ofInt(kNudge(app));
    const Float x0 = fp::add(Float(q0.x), Float(nudge));
    const Float x1 = fp::add(Float(q1.x), Float(nudge));
    q3.u = float(u0);
    q1.v = float(v0);
    q0.x = float(x0);
    q1.x = float(x1);
    q0.u = viaX87(q3.u);
    q0.v = viaX87(q1.v);
    q2.u = float(u1);
    q1.u = float(u1);
    q3.v = float(v1);
    q2.v = float(v1);
    u32 r;
    if ((kDriverFlags(app) & kSofttria) != 0 && kNudge(app) == 0)
        renderState(app, kStateShape, 1, r);
    markCorners(app, kQuadAt);
    drawQuad(app, kQuadAt, r);
    if ((kDriverFlags(app) & kSofttria) == 0 && kFont(app) != kAccentedFont)
        drawQuad(app, kQuadAt, r);
    if ((kDriverFlags(app) & kSofttria) != 0 && kNudge(app) == 0)
        renderState(app, kStateShape, 0, r);
    q1.v = 0.0f;
    q0.v = 0.0f;
    q0.u = 0.0f;
    q3.u = 0.0f;
    q3.v = fromBits(kOne);
    q2.v = fromBits(kOne);
    q2.u = fromBits(kOne);
    q1.u = fromBits(kOne);
    return scaledWidth;
}

/* 0x4d9b90 (stdcall 0x1c): that character turned and scaled: its square at
 * eax, edx, [esp+4] wide and [esp+8] high, at x ebx, y ecx, in the colour
 * [esp+0xc] ([esp+0x10] the character, unread), only measured for
 * [esp+0x14]; its top edge turned by the angle [esp+0x18] (0x400 a turn)
 * against its bottom, all of it scaled by the float [esp+0x1c].  How wide it
 * comes out. */
/* ---- 0x4da4a0, 0x4da120 ---- */

namespace
{

/* A character's number in the font's squares: the accented font's from
 * among the accented characters, the others' its code less 0x20. */
int32_t glyphOf(App* app, uint8_t c)
{
    if (kFont(app) == kAccentedFont)
        return accented(app, c);
    return int32_t(c) - 0x20;
}

}  // namespace

/* 0x4da4a0's and 0x4da120's, on the text's bytes wherever they are (the game's memory or the host's). */
static int32_t screenTextOf(App* app, const uint8_t* text, int32_t x, int32_t y, u32 measure)
{
    if (kOverRace(app) != 0)
        return 0;
    const uint32_t colour = kTextColour(app) | kTextColourMore(app);
    u32 r;
    renderState(app, kStateTexture, kFontTexture(app), r);
    const int32_t start = x;
    for (;; ++text)
    {
        const uint8_t c = *text;
        if (c == 0)
            break;
        const int32_t g = glyphOf(app, c);
        const int32_t advance =
            screenCharacter(app, kGlyphU(app, g), kGlyphV(app, g), x, y, kGlyphWidth(app, g),
                            kGlyphHeight(app, g), colour, measure);
        x += advance;
    }
    return x - start;
}

static int32_t turnedTextOf(App* app, const uint8_t* text, int32_t x, int32_t y, uint32_t scale,
                           int32_t turn, uint32_t colour)
{
    if (kOverRace(app) != 0)
        return 0;
    u32 r;
    renderState(app, kStateTexture, kFontTexture(app), r);
    const int32_t start = x;
    for (;; ++text)
    {
        const uint8_t c = *text;
        if (c == 0)
            break;
        const int32_t g = glyphOf(app, c);
        const int32_t advance =
            turnedCharacter(app, kGlyphU(app, g), kGlyphV(app, g), x, y, kGlyphWidth(app, g),
                            kGlyphHeight(app, g), colour, 0, turn, scale);
        x += advance;
    }
    return x - start;
}

int32_t screenText(App* app, u32 text, int32_t x, int32_t y, u32 measure)
{
    return screenTextOf(app, &app->getMemory<uint8_t>(text), x, y, measure);
}

int32_t turnedText(App* app, u32 text, int32_t x, int32_t y, uint32_t scale, int32_t turn,
                  uint32_t colour)
{
    return turnedTextOf(app, &app->getMemory<uint8_t>(text), x, y, scale, turn, colour);
}

/* ---- 0x4da1e0 ---- */

static int32_t titleTextOf(App* app, const uint8_t* text, int32_t x, int32_t y, u32 start)
{
    if ((kDriverFlags(app) & kSofttria) != 0)
        return 0;
    if (kOverRace(app) != 0)
        return 1;
    u32 r;
    renderState(app, kStateTexture, kFontTexture(app), r);
    const int32_t length = int32_t(std::strlen(reinterpret_cast<const char*>(text)));
    if (start != 0)
        kSweep.set(app, length * 3 + 0x20);
    const int32_t sweep = kSweep(app);
    if (sweep <= -0xc)
        return 0;
    kSweep.set(app, sweep - 2);
    // Each character three steps behind the one before it, coming in over
    // twelve, turned and enlarged the less the nearer it is to its place.
    int32_t behind = length - 1;
    for (;; ++text, --behind)
    {
        const uint8_t c = *text;
        if (c == 0)
            return 1;
        const int32_t g = glyphOf(app, c);
        const int32_t width = kGlyphWidth(app, g), height = kGlyphHeight(app, g);
        const int32_t first = kSweep(app) - behind * 3;
        for (int32_t step = first; step <= first + 0xc; step += 3)
        {
            const int32_t e = step < 0 ? 0 : step > 0x20 ? 0x20 : step;
            const int32_t turn = over(cosine(app, 0x100 - e * 8), 8);
            const uint32_t scale = bitsOf(float(fp::add(fp::mul(Float(e), Float(kEighth(app))), Float(1.0))));
            const int32_t fade = (0x40 - e * 2) << 24;
            uint32_t alpha;
            if (step != first)
                alpha = e != 0 ? uint32_t(fade) : 0;
            else if (e != 0)
                alpha = uint32_t(fade);
            else if (first <= 0 && first > -0xc)
                alpha = uint32_t(((-first) / 3) * 50 + 50) << 24;
            else
            {
                // In its place: its shadow first, two of them.
                const int32_t u = kGlyphU(app, g), v = kGlyphV(app, g);
                turnedCharacter(app, u, v, x + 4, y + 4, width, height, 0xff000040, 0, turn, scale);
                turnedCharacter(app, u, v, x + 2, y + 2, width, height, 0xff000008, 0, turn, scale);
                alpha = 0xff000000;
            }
            turnedCharacter(app, kGlyphU(app, g), kGlyphV(app, g), x, y, width, height, alpha + kHighlight, 0,
                            turn, scale);
            if ((kDriverFlags(app) & kSoftware) != 0)
                break;
        }
        x += width - 1;
    }
}

int32_t titleText(App* app, u32 text, int32_t x, int32_t y, u32 start)
{
    return titleTextOf(app, &app->getMemory<uint8_t>(text), x, y, start);
}

/* ---- 0x4dab90 ---- */

int32_t pointer(App* app)
{
    const int32_t clock = kClock(app);
    // Not while a finger moves it: the finger is where the pointer is.
    if (kOverRace(app) != 0 || kPointerKind(app) == -2 || kPointersLoaded(app) == 0 || fingerDrivesPointer())
        return clock;
    u32 picture = u32(kPointerPicture(app));
    const u32 kind = u32(kPointerKind(app));
    if (app->getMemory<uint32_t>(kPointerTextures + 40 * kind + 4 * picture) == 0)
        picture = 0;
    const uint32_t texture = app->getMemory<uint32_t>(kPointerTextures + 40 * kind + 4 * picture);
    if (texture == 0)
        return int32_t(40 * kind);
    const u32 spot = kPointerSpots + 80 * kind + 8 * picture;
    const int32_t x = int32_t(u32(kPointerX(app)) - app->getMemory<u32>(spot));
    const int32_t y = int32_t(u32(kPointerY(app)) - app->getMemory<u32>(spot + 4));
    Vertex& q0 = kQuad(app, 0);
    Vertex& q1 = kQuad(app, 1);
    Vertex& q2 = kQuad(app, 2);
    Vertex& q3 = kQuad(app, 3);
    q0.x = ofInt(x);
    const Float left = Float(q0.x);
    for (int32_t corner = 0; corner < 4; ++corner)
    {
        kQuad(app, corner).z = 0.0f;
        kQuad(app, corner).w = fromBits(kNearW);
        kQuad(app, corner).colour = 0xffffffff;
    }
    q3.x = float(left);
    q0.y = ofInt(y);
    const Float size = Float(kPointerSize(app));
    q1.x = float(fp::add(left, size));
    const Float top = Float(q0.y);
    q1.y = float(top);
    q2.x = viaX87(q1.x);
    const Float lower = fp::add(size, top);
    q2.y = float(lower);
    q3.y = float(lower);
    u32 r;
    renderState(app, kStateTexture, texture, r);
    markCorners(app, kQuadAt);
    drawQuad(app, kQuadAt, r);
    // The quad's depth and w for the screens' quads again (as the pause
    // screens have them, the other way round).
    for (int32_t corner = 0; corner < 4; ++corner)
    {
        kQuad(app, corner).z = fromBits(kNearW);
        kQuad(app, corner).w = fromBits(kNearDepth);
    }
    // The next picture a few ticks on.
    const int32_t next = int32_t(u32(kPointerMoved(app)) + 3);
    if (next >= clock)
        return next;
    kPointerPicture.set(app, int32_t(u32(kPointerPicture(app)) + 1) % 10);
    kPointerMoved.set(app, clock);
    return clock;
}

/* ---- 0x4db000 ---- */

/* The four corners a quad starts as (nfs3.exe 0x4d5740, and the same at 0x4d57c0): eight words each, the depth
 * 0x37800080 and 0x3f7fff00. */
constexpr uint32_t kQuadTemplate[32] = {
    0, 0, 0x37800080, 0x3f7fff00, 0, 0, 0, 0, 0, 0, 0x37800080, 0x3f7fff00, 0, 0, 0, 0,
    0, 0, 0x37800080, 0x3f7fff00, 0, 0, 0, 0, 0, 0, 0x37800080, 0x3f7fff00, 0, 0, 0, 0 };

ArtScale pauseArtScale(App* app)
{
    ArtScale scale;
    const float width = float(kScreenWidth(app)), height = float(kScreenHeight(app));
    if (kOverRace(app) == 0 || width <= 0 || height <= 0)
        return scale;
    if (width * 3 > height * 4)
        scale.across = height * 4 / (width * 3);
    else if (width * 3 < height * 4)
        scale.down = width * 3 / (height * 4);
    return scale;
}

/* port: the corners of `quad`, on the screen at `xs` and `ys`, where its shape has them (ArtShape); left as the
 * game's code works them out where it keeps them all. */
template <typename Quad>
static void shaped(App* app, const Quad& quad, Float (&xs)[4], Float (&ys)[4])
{
    const ArtShape& shape = quad.shape;
    for (int32_t i = 0; i < 4; ++i)
    {
        const float x = float(quad.x[i]), y = float(quad.y[i]);
        const float edge = x < shape.left ? shape.left : x > shape.right ? shape.right : x;
        if (shape.scale.across != 1.0f && x != edge)
            xs[i] = Float((edge + (x - edge) * shape.scale.across) * float(kScreenWidth(app)) / 640.0f);
        if (shape.scale.down != 1.0f)
            ys[i] = Float((shape.middle + (y - shape.middle) * shape.scale.down) * float(kScreenHeight(app)) / 480.0f);
    }
}

int32_t texturedQuad(App* app, const ArtQuad& quad)
{
    // Its corners start as the code's template has them.
    Vertex corners[4];
    std::memcpy(corners, kQuadTemplate, sizeof corners);
    if (kOverRace(app) == 0)
        return quad.y[1];
    const Float sw = Float(kScreenWidth(app));
    const Float sh = Float(float(Float(kScreenHeight(app))));
    const Float perWidth = Float(kArtPerWidth(app)), perHeight = Float(kArtPerHeight(app));
    const Float x1 = fp::mul(fp::mul(Float(quad.x[1]), sw), perWidth);
    const Float y1 = fp::mul(fp::mul(Float(quad.y[1]), sh), perHeight);
    const Float x0 = fp::mul(fp::mul(Float(quad.x[0]), sw), perWidth);
    const Float x2 = fp::mul(fp::mul(Float(quad.x[2]), sw), perWidth);
    const Float y0 = fp::mul(fp::mul(Float(quad.y[0]), sh), perHeight);
    const Float y2 = fp::mul(fp::mul(Float(quad.y[2]), sh), perHeight);
    const Float x3 = fp::mul(fp::mul(sw, Float(quad.x[3])), perWidth);
    const Float y3 = fp::mul(fp::mul(Float(quad.y[3]), sh), perHeight);
    Float xs[4] = {x0, x1, x2, x3}, ys[4] = {y0, y1, y2, y3};
    shaped(app, quad, xs, ys);
    for (int32_t i = 0; i < 4; ++i)
    {
        Vertex& c = corners[i];
        c.x = float(xs[i]);
        c.y = float(ys[i]);
        c.u = fromBits(quad.u[i]);
        c.v = fromBits(quad.v[i]);
        c.colour = quad.colour;
    }
    u32 r;
    renderState(app, kStateTexture, quad.texture, r);
    markCorners(app, corners);
    drawQuad(app, corners);
    return int32_t(r);
}

/* ---- 0x4db380 ---- */

int32_t shadedQuad(App* app, const ShadedQuad& quad)
{
    Vertex corners[4];
    std::memcpy(corners, kQuadTemplate, sizeof corners);
    for (int32_t i = 0; i < 4; ++i)
    {
        Vertex& c = corners[i];
        if (kOverRace(app) != 0)
        {
            c.z = fromBits(kNearDepth);
            c.w = fromBits(kNearW);
        }
        else
        {
            c.z = kScreenDepth(app);
            c.w = kScreenW(app);
        }
    }
    u32 r;
    if ((kDriverFlags(app) & kSofttria) != 0)
        renderState(app, kStateAlpha, 1, r);
    const Float sh = Float(float(Float(kScreenHeight(app))));
    const Float sw = Float(kScreenWidth(app));
    const Float perWidth = Float(kShadePerWidth(app)), perHeight = Float(kShadePerHeight(app));
    const Float y1 = fp::mul(fp::mul(Float(quad.y[1]), sh), perHeight);
    const Float x0 = fp::mul(fp::mul(Float(quad.x[0]), sw), perWidth);
    const Float y0 = fp::mul(fp::mul(Float(quad.y[0]), sh), perHeight);
    const Float x1 = fp::mul(fp::mul(Float(quad.x[1]), sw), perWidth);
    const Float x2 = fp::mul(fp::mul(Float(quad.x[2]), sw), perWidth);
    const Float y2 = fp::mul(fp::mul(Float(quad.y[2]), sh), perHeight);
    const Float x3 = fp::mul(fp::mul(sw, Float(quad.x[3])), perWidth);
    const Float y3 = fp::mul(fp::mul(Float(quad.y[3]), sh), perHeight);
    Float xs[4] = {x0, x1, x2, x3}, ys[4] = {y0, y1, y2, y3};
    shaped(app, quad, xs, ys);
    for (int32_t i = 0; i < 4; ++i)
    {
        Vertex& c = corners[i];
        c.x = float(xs[i]);
        c.y = float(ys[i]);
        c.colour = quad.colour[i];
    }
    renderState(app, kStateTexture, 0, r);
    markCorners(app, corners);
    drawQuad(app, corners);
    if ((kDriverFlags(app) & kSofttria) != 0)
        renderState(app, kStateAlpha, 0, r);
    return int32_t(r);
}

/* 0x4db380 (stdcall 0x20): a quad in 640 by 480 measure, scaled to the
 * screen: its corners at eax, edx; ebx, ecx; [esp+4], [esp+8]; [esp+0xc],
 * [esp+0x10] -- each in its own colour, [esp+0x14] to [esp+0x20] --
 * untextured, clipped and drawn; alpha on for it with softtria.  Its
 * vertices start as 0x4d57c0 has them, at a race's pause screens' depth over
 * one, else at the 2D screens'. */
/* ---- The same as C++ for the menus' code (port_draw2d.h, host) ---- */

namespace host
{

int32_t shadedRectangle(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                       const uint32_t colours[4])
{
    return draw2d::shadedRectangle(app, left, top, right, bottom, colours);
}

int32_t gradient(App* app, int32_t left, int32_t top, int32_t right, int32_t bottom,
                            uint32_t from, uint32_t to)
{
    return draw2d::gradient(app, left, top, right, bottom, from, to);
}

int32_t filled(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                          uint32_t colour)
{
    return draw2d::filled(app, x, y, width, height, colour);
}

int32_t outline(App* app, int32_t x, int32_t y, int32_t width, int32_t height, uint32_t colour)
{
    return draw2d::outline(app, x, y, width, height, colour);
}

int32_t shadedBox(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                 const uint32_t colours[4])
{
    return draw2d::shadedBox(app, x, y, width, height, colours);
}

int32_t panel(App* app, int32_t x, int32_t y, int32_t width, int32_t height)
{
    return draw2d::panel(app, x, y, width, height);
}

int32_t drawFieldBox(App* app, int32_t x, int32_t y, int32_t width, int32_t height,
                    const uint32_t colours[4])
{
    return draw2d::drawFieldBoxOf(app, x, y, width, height, colours);
}

int32_t drawLine(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t from, uint32_t to)
{
    return draw2d::drawLineOf(app, x0, y0, x1, y1, from, to);
}

int32_t drawTileRectangle(App* app, int32_t shape, int32_t left, int32_t right, int32_t top,
                         int32_t bottom, uint32_t from, uint32_t to)
{
    return draw2d::drawTileRectangleOf(app, shape, left, right, top, bottom, from, to);
}

int32_t accented(App* app, u32 c)
{
    return draw2d::accented(app, c);
}

int32_t resetScreens(App* app)
{
    return draw2d::resetScreens(app);
}

int32_t screenCharacter(App* app, int32_t u, int32_t v, int32_t x, int32_t y, int32_t width,
                       int32_t height, uint32_t colour, u32 measure)
{
    return draw2d::screenCharacter(app, u, v, x, y, width, height, colour, measure);
}

int32_t screenText(App* app, const char* text, int32_t x, int32_t y, u32 measure)
{
    return screenTextOf(app, reinterpret_cast<const uint8_t*>(text), x, y, measure);
}

int32_t turnedText(App* app, const char* text, int32_t x, int32_t y, uint32_t scale, int32_t turn,
                  uint32_t colour)
{
    return turnedTextOf(app, reinterpret_cast<const uint8_t*>(text), x, y, scale, turn, colour);
}

int32_t titleText(App* app, const char* text, int32_t x, int32_t y, u32 start)
{
    return titleTextOf(app, reinterpret_cast<const uint8_t*>(text), x, y, start);
}

int32_t texturedQuad(App* app, const ArtQuad& quad)
{
    return draw2d::texturedQuad(app, quad);
}

int32_t shadedQuad(App* app, const ShadedQuad& quad)
{
    return draw2d::shadedQuad(app, quad);
}

int32_t pointerDrawn(App* app)
{
    return pointer(app);
}

}  // namespace host

}  // namespace draw2d
}  // namespace port
}  // namespace nfs3hp
