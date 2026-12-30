#ifndef NFS3HP_NATIVE_RENDER_H
#define NFS3HP_NATIVE_RENDER_H

#include "native_arena.h"
#include <game_float.h>
#include <cstring>

/* native_render.cpp's typed functions that other files call as C++. */
namespace nfs3hp
{
namespace render
{

/* The x87's single precision by a float's own arithmetic.  A sum or a difference of two floats, stored, is the x87's
 * as it stands; a product or a quotient is wherever it stays clear of the ends of a float's range.
 *
 * Whether `value`, one of those worked out as a float, does.  A zero is not told from one too small here. */
inline bool fitsFloat(float value)
{
    nfs::u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return (bits << 1) - 0x02000000u < 0xfc000000u;
}

// The same of `product`, a * b: a zero is right where one of them is.
inline bool fitsProduct(float product, float a, float b)
{
    return fitsFloat(product) || (product == 0.0f && (a == 0.0f || b == 0.0f));
}

// a * b and a / b as the x87 stores them.
inline float times(float a, float b)
{
    const float product = a * b;
    return fitsProduct(product, a, b) ? product : float(fp::mul(double(a), double(b)));
}

inline float over(float a, float b)
{
    const float quotient = a / b;
    return fitsFloat(quotient) || (quotient == 0.0f && a == 0.0f) ? quotient : float(fp::div(double(a), double(b)));
}

// The game's 0x434870: the polygon lists' drawers chosen for the driver's abilities.
void choosePolygonDrawers(nfs::App* app);

// The functions below run their typed cores (native_render.cpp).
// Everything a core reads is an argument or the game's memory.

// The game's 0x41d620: the views' distances for View Distance; its result.
nfs::u32 viewDistancesSet(nfs::App* app);
// The game's 0x472d10: the detail settings for the machine; its result.
nfs::u32 detailSettingsSet(nfs::App* app);
// The game's 0x4bef50: screen mode `mode` opened from the driver's list.
void screenModeSet(nfs::App* app, nfs::u32 mode);
// The game's 0x4d0a10: the 2D picture at [0x56727c] made a texture.
void pictureTextured(nfs::App* app);
// The game's 0x4d41a0: the paletted picture `picture` as a texture into the record `record`.
void paletteTextured(nfs::App* app, nfs::u32 picture, nfs::u32 record);
// The game's 0x4de070: view `view`'s smoke, `count` particles, the list's two dwords to `list`.
void smokeDrawn(nfs::App* app, nfs::u32 view, nfs::u32 count, nfs::u32* list);
// The game's 0x4de700: view `view`'s spray streaks, `count` of them, the live ones counted to `liveCount`, the list's two dwords to `list`.
void streaksDrawn(nfs::App* app, nfs::u32 view, nfs::u32 count, nfs::u32* liveCount,
                  nfs::u32* list);
// The game's 0x434870 as the code runs it: the polygon lists' drawers chosen.
void polygonDrawersSet(nfs::App* app);
// The game's 0x4b59c0: driver `driver` started, the window's message `message`.
void driverStarted(nfs::App* app, nfs::u32 driver, nfs::u32 message);
// The game's 0x4b7d30: the textures of the car `car`, its 3D shape `shape`.
void carTexturesMade(nfs::App* app, nfs::u32 car, nfs::u32 shape);
// The game's 0x47a880: the sky of the pass `view`, the two words it makes at `to`.
void viewSkyMade(nfs::App* app, nfs::u32 view, nfs::u32* to);
// The game's 0x41d960: the views for a race.
void raceViewsSet(nfs::App* app);
// The game's 0x494cb0: the loading screen, the picture `picture` shown.
void loadingPictureShown(nfs::App* app, nfs::u32 picture);
// The game's 0x4800a0: the dark band behind player `player`'s HUD in split screen; its result.
nfs::u32 hudBandBuilt(nfs::App* app, nfs::u32 player);
// The game's 0x487210: the rectangle of floats at `rect` kept for player `player`, moved in by the HUD's border;
// its result.
nfs::u32 hudInsetSet(nfs::App* app, nfs::u32 player, nfs::u32 rect);

// The game's 0x480910: the HUD rectangle of element `element` of view `view`, the view's size `width` by `height`.
void hudRectPlaced(nfs::App* app, nfs::u32 view, nfs::u32 element, nfs::u32 width,
                   nfs::u32 height);
// The game's 0x480fc0, 0x4812e0, 0x481aa0 and 0x481c50: view `view`'s picture, dial, map panel and table of the HUD
// placed; the result each leaves.
nfs::u32 hudPicturePlaced(nfs::App* app, nfs::u32 view);
nfs::u32 hudDialPlaced(nfs::App* app, nfs::u32 view);
nfs::u32 hudPanelPlaced(nfs::App* app, nfs::u32 view);
nfs::u32 hudTablePlaced(nfs::App* app, nfs::u32 view);
// The game's 0x48c0e0: a meter of segments at (`x`, `y`) `width` by `height`, the first `lit` of them lit, `corner`
// the colour of two corners; its result (`view` is an argument the code does not read).
nfs::u32 meterDrawn(nfs::App* app, nfs::u32 view, nfs::u32 x,
                                     nfs::u32 y, nfs::u32 width, nfs::u32 height, nfs::u32 lit,
                                     nfs::u32 corner);
// The game's 0x48c7c0: the start lights' panel, `first`..`fourth` the quads of its lamps, `lit` the stack's word;
// its result.
nfs::u32 startLightsDrawn(nfs::App* app, nfs::u32 first,
                                           nfs::u32 second, nfs::u32 third, nfs::u32 fourth, nfs::u32 lit);

// The game's 0x49d800: the glare's two colours `first` and `second` set, darkened by the sun's glare.
void glareColoursSet(nfs::App* app, nfs::u32 first, nfs::u32 second);
// The game's 0x4b56e0: the transform buffer's size set to `size` and the buffer allocated; the allocator's result.
nfs::u32 transformBufferAllocated(nfs::App* app, nfs::u32 size);
// The game's 0x4b97b0: car `car`'s colour `colour` at night; the colour.
nfs::u32 nightColourOf(nfs::App* app, nfs::u32 car, nfs::u32 colour);
// The game's 0x4b9bc0 and 0x4bb200: a car's lights, a medium car's, for the view `view`.
void carLightsDrawn(nfs::App* app, nfs::u32 car, nfs::u32 view);
void mediumCarLightsDrawn(nfs::App* app, nfs::u32 car, nfs::u32 view);
// The game's 0x4bae00: a detailed car's lights (and the car), for the view `view`.
void detailedCarLightsDrawn(nfs::App* app, nfs::u32 car, nfs::u32 view);
// The game's 0x4c0b20: a line between the vertices at `first` and `second`; its result.
nfs::u32 lineDrawn(nfs::App* app, nfs::u32 first, nfs::u32 second);
// The same on vertices (eight words each) the caller holds; a vertex's depth is written as the code writes it.
void lineDrawnOn(nfs::App* app, nfs::u32* first, nfs::u32* second);
// The game's 0x4ddb40: the sparks of view `view`'s group.
void sparksDrawn(nfs::App* app, nfs::u32 view);
// The game's 0x4d3f50: a texture from the picture at `picture`, its palette's word `palette`, its corners `corners`, `side`
// the square's side, `format` the address of the format's word; the handle.
nfs::u32 squareTextureMade(nfs::App* app, nfs::u32 picture,
                                            nfs::u32* palette, nfs::u32 corners, nfs::u32 side,
                                            nfs::u32 format);
// The game's 0x47f650: the frame around a HUD element, eight quads at `quads`, around the box `left`, `top`,
// `right`, `bottom`; its result.
nfs::u32 hudFrameBuilt(nfs::App* app, nfs::u32 quads, nfs::u32 top,
                                        nfs::u32 left, nfs::u32 bottom, nfs::u32 right);

// The functions of this file the game's code reaches, as cores: the arguments the
// callers hand in the first four registers in turn, then the words they push.
// 0x41df10: a view record.
nfs::u32 viewRecordMade(nfs::App* app, nfs::u32 kind, nfs::u32 size,
                                         nfs::u32 record);
// 0x475b50: the text `text` (host bytes, 0 ending it) at (`x`, `y`) in the solid font, `scale`, `size`, `texture` and `matrix` (nine floats,
// nullptr for none) the words it takes on the stack (the first one lowest).
void solidTextDrawn(nfs::App* app, const nfs::u8* text, nfs::u32 x, nfs::u32 y, nfs::u32 scale,
                    nfs::u32 size, nfs::u32 texture, const float* matrix);
// 0x491bc0: a light's halo on the road for the view `view` -- its place `x`, `y`, `z`, `colour`, the track's
// `segment`, `size`, the car's `axes` and `streak` (1 for a headlight's streak) the words it takes on the stack (the
// first one lowest); the record made, 0 for none.
nfs::u32 roadLightDrawn(nfs::App* app, nfs::u32 view, nfs::u32 x, nfs::u32 y,
                                         nfs::u32 z, nfs::u32 colour, nfs::u32 segment, nfs::u32 size,
                                         nfs::u32 axes, nfs::u32 streak);
// 0x491190: a light's glow for the view `view`, its place `x`, `y`, `z` and its kind `kind` the words it takes on the
// stack (the first one lowest).
nfs::u32 glowDrawn(nfs::App* app, nfs::u32 view, nfs::u32 x, nfs::u32 y,
                                    nfs::u32 z, nfs::u32 kind);
// 0x4d4ae0: the textures of the cabin's pictures -- the compressed one `compressed` (or 0), the plain ones `plain` and
// `plainSecond` -- into the records at `records`, `format` (the format's word) and `piece` where the word it takes
// on the stack goes (its first one); the records used, 0 when a texture could not be had.
nfs::u32 cabinTexturesMade(nfs::App* app, nfs::u32 compressed, nfs::u32 plain,
                                            nfs::u32 plainSecond, nfs::u32 records, nfs::u32 format,
                                            nfs::u32* piece);
// 0x47a1f0: the flat sky.
nfs::u32 flatSkyDrawn(nfs::App* app);
// 0x47b7d0: the colours of `count` vertices at `vertices` darkened by the glare.
nfs::u32 glareVerticesSet(nfs::App* app, nfs::u32 count,
                                           nfs::u32 vertices);
// 0x47a190: the sky of view `view`.
void skyDrawn(nfs::App* app, nfs::u32 view);
// 0x47b850, 0x4946e0, 0x4880b0, 0x488470: the sky dome, the lightning, the needles and the bar gauges of view/car `view`.
void skyDomeDrawn(nfs::App* app, nfs::u32 view);
void lightningDrawn(nfs::App* app, nfs::u32 view);
void needlesDrawn(nfs::App* app, nfs::u32 view);
void barGaugesDrawn(nfs::App* app, nfs::u32 view);
// 0x4bf790: the triangle of the three vertices at `corners` clipped by z, `codes` their three clip codes, `any` the
// codes or-ed.
void clippedByZ(nfs::App* app, const nfs::u32* corners, const nfs::u8* codes, nfs::u32 any);
// 1/w (+0xc) of the `count` corners of a polygon THRASH is handed: under 0 made 0, over 1 left as it is (the port's change).
void inverseWsHeld(nfs::App* app, const nfs::u32* corners, nfs::u32 count);
// 0x41b9b0, 0x482b00 and 0x482620: the view pass, the HUD and the countdown of the race, `view` the pass (the
// countdown takes none).
void viewPassDrawn(nfs::App* app, nfs::u32 view);
void hudDrawn(nfs::App* app, nfs::u32 view);
void countdownDrawn(nfs::App* app);
// 0x4a4410: the ten bouncing pictures of a 2D screen.
void bouncersDrawn(nfs::App* app);
// 0x418990: player `player`'s chase at level `level`.
void chaseLevelRaised(nfs::App* app, nfs::u32 level, nfs::u32 player);
// 0x4c20e0: the quad a, b, c, d whose corners carry z to the screen.
void quadByZDrawn(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c, nfs::u32 d);
// 0x433e30: the triangles with colours of their own from `record` on, while the next is a triangle too, for a
// driver without the card's (the other polygon drawer's); the record it stopped at (0 at the end).
nfs::u32 colouredTrianglesOf(nfs::App* app, nfs::u32 record);
// 0x4d4580: a piece texture, `y` and `barArgument` the words it takes on the stack (the first one lowest).
nfs::u32 pieceTextureMade(nfs::App* app, nfs::u32 pieces, nfs::u32 record, nfs::u32 format,
                          nfs::u32 x, nfs::u32 y, nfs::u32 barArgument);
// 0x4cb670: the drawing's depth and polygon buckets cleared (and the alpha colours, on a driver with alpha); the
// the result it leaves, the second clear's.
nfs::u32 buffersCleared(nfs::App* app);

/* The road's light a car's tail light throws in the wet (roadLightOf): the only polygons drawn
 * with the texture record 0x8b486c.  Additive, raised 0.125 over the road, one car's in the same
 * plane as the next car's.  Drawn without writing depth (the port's change): its depth written,
 * the next car's light -- biased by the same Voodoo step (thrashrenderer.cpp, u_depthFrom) -- was
 * compared with it on the last bits of the 24-bit depth and trembled where the two overlap, and
 * a car's shadow was cut where a light lay before it; the Voodoo's 16-bit steps held such planes
 * equal and drew both.  Its flare (lightGlowOf, another texture) keeps writing: the car's body,
 * drawn after it, must stay behind it. */
constexpr nfs::u32 kRoadLightTexture = 0x8b486c;

/* The projected headlights' pool (projectedTriangleOf): the road's own triangles drawn again,
 * additive, with the texture record 0x8b4814, a pass for each car's light (track's
 * headlightsOnRoad).  The same case as the road light: one car's pool written, the next car's
 * over it -- the bot's on the player's -- fought it on the last bits, a mosaic where the two
 * overlap and at their edges.  Triangles (kind 1, flags 0x13), so the guard sits in the
 * triangle drawers too, collide::trianglesByZ and vertices::triangleListOf. */
constexpr nfs::u32 kHeadlightPoolTexture = 0x8b4814;

/* Depth writes held off while the polygons drawn are road lights or headlight pools (hold with
 * each polygon's texture record), and given back as they were when the list is done. */
class RoadLightDepth
{
public:
    explicit RoadLightDepth(nfs::App* app);
    ~RoadLightDepth();
    void hold(nfs::u32 texture)
    {
        const bool roadLight = texture == kRoadLightTexture || texture == kHeadlightPoolTexture;
        if (roadLight != m_held && m_before)
            turn(roadLight);
    }

private:
    void turn(bool roadLight);

    nfs::App* m_app;
    bool m_before;
    bool m_held = false;
};

}  // namespace render

}  // namespace nfs3hp

#endif
