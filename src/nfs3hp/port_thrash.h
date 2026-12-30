#ifndef NFS3HP_PORT_THRASH_H
#define NFS3HP_PORT_THRASH_H

#include "port.h"

#include <optional>
#include <vector>

namespace nfs
{
class ThrashRenderer;
}

/* The THRASH driver, the Voodoo2's (voodoo2a.dll), as the port's own C++
 * (port_thrash.cpp): the game's 34 THRASH_* calls, drawing straight through ThrashRenderer
 * (lib/thrashrenderer.h) -- no Glide under it, no DirectDraw, no Win32.  What
 * the game sees of the driver stays where voodoo2a has it: its descriptor and
 * mode table, its records and its variables, at their addresses in the DLL's
 * data.
 *
 * Here, besides, what the game layer (nfs3hp_main.cpp) asks of the picture
 * the driver draws. */
namespace nfs3hp
{
namespace port
{
namespace driver
{

struct Fit;  // port_vertex.h

/* A vertex as Glide had it: what the game hands the driver (native_vertices.cpp) -- the fields
 * voodoo2a set, the others 0. */
struct GrTmuVertex
{
    float sow;
    float tow;
    float oow;
};

struct GrVertex
{
    float x, y, z;
    float r, g, b;
    float ooz;
    float a;
    float oow;
    GrTmuVertex tmuvtx[2];
};

/* While set, every triangle the driver draws is also appended here, three
 * vertices each, as the game's vertices made them; a line as its two ends and
 * the second again. */
void traceTriangles(std::vector<GrVertex>* trace);
/* Whether a trace is being taken: a check nested in another must not take it
 * over. */
bool tracingTriangles();

/* Called on the game thread after every buffer swap, with the arena context
 * held, so the game layer can look at the game's state once a frame.  One
 * observer; null removes it. */
using SwapObserver = void (*)(App* app);
void setSwapObserver(SwapObserver observer);

/* The picture let go when the game ends with it still open (THRASH_restore never came). */
void shutdown();

/* Where the game's picture sits inside the window, in window pixels, and the
 * size of the picture itself: the letterbox rectangle the frame is shown in,
 * which turns a touch on the screen into a pixel of the game.  False while no
 * window is open. */
bool screenRect(int& x, int& y, int& w, int& h, int& pictureWidth, int& pictureHeight);

/* 4:3 in the middle of a picture of another shape: while on, everything the
 * game draws is squeezed into the 4:3 rectangle centred on the picture --
 * sideways on a wider one, from top to bottom on a narrower one -- as it would
 * have been drawn on a 4:3 screen.  For a screen the game only knows how to
 * stretch.  No effect on a 4:3 picture. */
void fitFourThree(bool on);

/* While on, every triangle is narrowed by the same factor towards its own left
 * corner (on a picture narrower than 4:3, made lower towards its own top one):
 * a picture of its own, like a dialog's emblem, keeps its shape on a wide or a
 * narrow screen while everything around it stays as the game stretched it. */
void squeezeToLeft(bool on);

/* How much narrower a 4:3 picture of the screen's height is than the screen: 1 for a screen no wider than
 * 4:3.  What squeezeToLeft narrows by. */
float fourThreeFactor();

/* The port's wide fog change: the view's projection (centre and scales, the game's [0x5600a4],
 * [0x5600a8], [0x56009c], [0x5600a0]) for the fog of what is drawn next -- looked up by the distance
 * from the eye rather than by depth -- or, with scales of 0, the game's depth fog. */
void fogProjection(float centreX, float centreY, float scaleX, float scaleY);

/* The whole picture black, whatever clip window the game has set: the bars
 * beside a 4:3 rectangle, before it is drawn. */
void clearPicture(App* app);

/* A screen resolution the Voodoo2 never had: the id the game layer puts in the
 * driver's mode table, beside Glide's GR_RESOLUTION_* ids, and
 * THRASH_setvideomode opens, above every one of Glide 2's and 3's.  The size
 * is the one the game layer works out from the screen it runs on, for the
 * shape and the Render Scale chosen (screen_shapes.h), and sets
 * (setDynamicResolution) before the window opens. */
constexpr u32 kResolutionDynamic = 0x83;
void setDynamicResolution(u32 width, u32 height);

/* A texture format the Voodoo2 never had: eight bits a channel, numbered as
 * Glide 3 numbers it for the Voodoo 4 and 5 (GR_TEXFMT_ARGB_8888), each texel
 * a little-endian 0xAARRGGBB.  THRASH_about maps the game's 32-bit format to
 * it (the port's full colour change), and the texels reach the renderer as they
 * are. */
constexpr u32 kTexFmtArgb8888 = 0x12;

/* What a pixel's alpha, of 255, must be above to be drawn (voodoo2a's alpha test, set once for all drawing), and
 * whether nothing of a polygon can be: its corners' colours, 0xAARRGGBB, all under that, as is then every pixel
 * between them, and no texture has more than 255 to multiply it by.  Asked with the colour of a polygon that has
 * one, or with each corner's. */
constexpr u32 kAlphaReference = 0x10;
constexpr bool underAlphaTest(u32 colour)
{
    return colour < kAlphaReference << 24;
}

/* A texture side the Voodoo2 never had: 512, past Glide 2's GR_LOD_256 (0).
 * THRASH_about offers it, its LOD is one less than 256's (-1), and the
 * renderer takes a negative LOD as a side of 256 doubled.  A track's
 * textures are asked for at 512, not the game's 128 (native_track.cpp), so
 * each keeps its own size up to it.  The game's other limits (256 for a car)
 * stand for art of up to 256; a shape or picture of 512 a side or more is
 * made a texture of 512 (texture512Side). */
constexpr u32 kMaxTextureSide = 0x200;
inline int32_t texture512Side(int32_t limit, int32_t side)
{
    return limit != 0 && limit < int32_t(kMaxTextureSide) && side >= int32_t(kMaxTextureSide)
               ? int32_t(kMaxTextureSide) : limit;
}
/* A texture record, Glide's GrTexInfo and voodoo2a's three words after it. */
constexpr u32 kRecordSmallLod = 0x00, kRecordLargeLod = 0x04, kRecordAspect = 0x08, kRecordFormat = 0x0c;
constexpr u32 kRecordTexels = 0x10, kRecordStart = 0x14, kRecordHalves = 0x18, kRecordBefore = 0x1c;
constexpr u32 kRecordBytes = 0x20;
/* voodoo2a's maps to Glide's numbers: an LOD by a size's log2, an aspect by
 * the two logs' difference (from -3, at kAspects - 3). */
constexpr u32 kLods = 0xa92338;
constexpr u32 kAspects = 0xa92344;

/* What of the textures touches only the game's memory, in
 * port_thrash_records.cpp, without the renderer. */

/* log2 of a power of two, from the exponent of the float it converts to. */
int32_t exponentOf(u32 value);
/* Glide's LOD of a side of 2 to the `log`: voodoo2a's table, and the port's
 * 512 (log 9) past it, one LOD under 256's. */
u32 lodOf(App* app, int32_t log);
/* THRASH texture record `record`, of one level, made `side` a side: a
 * texture allocated before its picture was fitted (the car screens' one,
 * 256 a side, which a .tga of 512 fills at 512).  A record of more levels is
 * left as it is. */
void resizeTexture(App* app, u32 record, u32 side);

/* Each of what follows, and of what is above, waits first for the polygon lists still to be drawn, but for the
 * clip, the fog's projection, the 4:3 fit, a texture's choice and single triangles, quads and lines, which take
 * their place among them (port_lists.h).
 *
 * The 34 exports as C++ (port_thrash.cpp): each one's words as its
 * parameters, in their order (thrash.h), and its result -- what voodoo2a
 * leaves in eax.  Native code calls them directly; the game looks the exports up by name only.
 *
 * An export that gives nothing back (Glide's void ones) leaves eax as its
 * caller had it. */

u32 about(App* app);
// port: `toWindow`, the frame this begins may be drawn straight to the window (ThrashRenderer::clear).
u32 clearWindow(App* app, bool toWindow = false);
u32 clip(App* app, u32 minX, u32 minY, u32 maxX, u32 maxY);
void drawLine(App* app, u32 a, u32 b);
// Drawn from vertices (eight words each) the caller holds, not the game's in the arena.
void drawLine(App* app, const u32* a, const u32* b);
void drawQuad(App* app, const u32* a, const u32* b, const u32* c, const u32* d);
void drawTri(App* app, const u32* a, const u32* b, const u32* c);
void drawLineMesh(App* app, u32 count, u32 vertices, u32 lines);
void drawLineStrip(App* app, u32 count, u32 vertices);
void drawPoint(App* app, u32 vertex);
void drawPointMesh(App* app, u32 count, u32 vertices, u32 points);
void drawPointStrip(App* app, u32 count, u32 vertices);
void drawQuad(App* app, u32 a, u32 b, u32 c, u32 d);
void drawQuadMesh(App* app, u32 count, u32 vertices, u32 quads);
void drawTri(App* app, u32 a, u32 b, u32 c);
/* The renderer, when a triangle handed to drawTri goes into its batch as it is, each corner read (port_vertex.h) and
 * put where `fitted` says; none when more is done to it, and drawTri is to do that. */
nfs::ThrashRenderer* plainBatch(App* app, Fit& fitted);
void drawTriFan(App* app, u32 count, u32 vertices);
void drawTriMesh(App* app, u32 count, u32 vertices, u32 triangles);
void drawTriStrip(App* app, u32 count, u32 vertices);
void flushWindow(App* app);
void idle(App* app);
u32 init(App* app);
u32 is(App* app);
u32 lockWindow(App* app);
void pageFlip(App* app);
u32 restore(App* app);
u32 selectDisplay(App* app, u32 board);
u32 setState(App* app, u32 state, u32 value);
/* setState of the texture drawn with, for the drawing of the polygon lists alone: what was left before a list is
 * done when it is drawn (lists::finish). */
void listTexture(App* app, u32 record);
/* Whether the renderer writes depth just now (thrash::kStateDepthWrite, or the depth state's
 * own); true with no renderer. */
bool depthWriting();
// Whether what is drawn just now, if its corners are opaque, has its colours run over its surface (ThrashRenderer).
bool surfaceColors();
u32 setTexture(App* app, u32 texture);
u32 setVideoMode(App* app, u32 mode, u32 buffers, u32 auxiliary);
u32 sync(App* app, u32 what);
u32 tAlloc(App* app, u32 width, u32 height, u32 format, u32 palette,
                            u32 levels);
u32 tReset(App* app);
u32 tUpdate(App* app, u32 texture, u32 texels, u32 palette);
/* The port's pictures (port_thrash.cpp): an FSH shape made one texture of its
 * own size in a THRASH record -- 0 for a kind it does not take; whether a shape
 * is taken; new texels into a picture's record.
 * With `blackClear` a 565 shape's black is see-through. */
u32 pictureTexture(App* app, u32 shape, bool blackClear = false);
/* What a small texture (a square of one level, 64 or less a side) shows, worked out from its texels
 * as they are downloaded (updateTexture), for the particles' squares (vertices::particlesOf): its
 * largest alpha.  Null for a texture not worked out. */
struct SpriteFootprint
{
    u32 side;
    u32 mostAlpha;
};
const SpriteFootprint* spriteFootprint(u32 texture);
/* Where such a texture shows more than `alpha`: an octagon in texels -- x, y and x + y, x - y between
 * their least and most -- outside which the GPU's bilinear filter gives that alpha or less.  Worked out
 * when first asked for and kept.  A square drawn with the texture reads it from half a texel in to half
 * a texel short of its far edges, where clamping and wrapping read the same.  Null where nothing is above
 * it, or the texture is opaque all over.  For the game's thread. */
struct SpriteOutline
{
    float least[4], most[4];  // x, y, x + y, x - y
};
const SpriteOutline* spriteOutline(u32 texture, u32 alpha);
/* The cabin's tiles, textures of 256 a side most of which is see-through or opaque all over: which parts of the
 * texture, just updated, are what (noteTile); and the upright quad a b c d drawn with it, by its parts that show
 * (drawTile), the opaque ones as covers (ThrashRenderer::setCabin). */
void noteTile(App* app, u32 texture);
void drawTile(App* app, u32 texture, u32 a, u32 b, u32 c, u32 d);
bool pictureTaken(App* app, u32 shape);
bool pictureUpdate(App* app, u32 record, u32 shape, bool blackClear);
u32 unlockWindow(App* app, u32 lock);
u32 window(App* app, u32 buffer);
u32 writeRect(App* app, u32 x, u32 y, u32 width, u32 height, u32 pixels);

}  // namespace driver
}  // namespace port
}  // namespace nfs3hp

#endif
