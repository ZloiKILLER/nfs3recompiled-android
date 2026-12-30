#include <lib/thrashrenderer.h>
#include <lib/renderer.h>
#include <SDL3/SDL.h>
#include <lib/glcompat.h>
#include <lib/glfuncs.h>
#include <lib/drawthreads.h>
#include <lib/glthread.h>
#include <lib/rendertrace.h>
#include <lib/window.h>
#include <algorithm>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <thread>
#if defined(__ANDROID__) || defined(__linux__)
#include <pthread.h>
#endif
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace nfs
{

static const char g_preamble[] = NFS_GLSL_PREAMBLE;

/* The vertex shader: the fog factor is the corner's own, worked out as the triangle was put down
 * (fogByte below).  u_depthFrom pulls a batch's depth toward the view by Voodoo steps (one is 1.0
 * of g_position.z, 65536 to the whole range): an added pass -- the projected headlights' pool, a
 * light's glow -- lies on what it lights, cut into other triangles than the road, and in a
 * 24-bit buffer the two differ in the last bits; the Voodoo's 16 bits held them equal.  One step
 * is that same allowance, given in the vertex shader so the GPU keeps its early depth test. */
/* The corner's w is the game's own, 1/oow, so that the GPU interpolates the texture's coordinates in
 * perspective itself and the fragment shader samples them as they come, the texture's layer their third
 * -- smooth, though it is one all over the triangle, for the fetch rounds it: Mesa's compiler for an
 * Adreno 3xx spends five or six instructions a pixel on having a flat input at all.  The picture is what
 * it was: the coordinate the GPU interpolates is s/w over 1/w, the division the fragment shader did; the
 * depth is interpolated across the screen whatever w is, as GL has it; the colour, which the Voodoo
 * stepped across the screen, goes out times w and comes back times gl_FragCoord.w, 1/w as the screen
 * steps it, which gives it across the screen again.  The fog goes out as it is, and so along the depth:
 * the Voodoo2 looked it up at each pixel by its w.  A corner with no sensible 1/w (not positive, or past
 * 1e30 either way) keeps w 1.
 *
 * What the GPU has to run is kept short, for it runs it twice a corner and more (a tiled GPU bins the
 * triangles first): the place on the screen is a scale and an offset, not a matrix, and the offset has
 * the bias in it.  -1 is the nearest depth.  v_clear is what the fog leaves, 1 without any.
 *
 * Where each triangle has one colour (NFS_FLAT: the smoke, the spray) nothing is interpolated: the corner's own
 * goes out as it is.  With Shading Low (NFS_HALF, made for an Adreno 3xx) it is not marked flat for that: what is the
 * same at the three corners comes out as it is there too, and a flat input keeps the texture's fetch waiting, a third
 * more of a pixel's work by Mesa's compiler.  And there the corner does what the pixel would: the colour goes out times what the fog leaves of it,
 * beside the fog's own part (v_fog), which one addition mixes; and with one alpha all over, the least that the
 * texture's own must be over to pass the alpha test (v_least, a hair more than the division gives, for one that rounds
 * down where the two are the same) is known as well.
 *
 * And there the world's colours (NFS_SURFACE: all that does not go by an alpha) are left to run as the GPU has it, over
 * the surface: straight lines on the road, not on the screen.  That is three multiplications a pixel less, and with
 * them gone the fog's part can be left to the corners as above: 14 slots of Mesa's where there were 20.  Within a
 * polygon the shading is not quite the Voodoo's; along its sides both of two that meet have the same, and it lies still
 * on the ground, where the other slides over it as the view moves.  A polygon cut at the picture's edge must have
 * its new corners' colours by the surface too (vertices::clipPolygonWith), or its shading would change as it goes. */
static const char g_vertexShader[] =
"\n#if defined(NFS_SURFACE) || (defined(NFS_FLAT) && defined(NFS_HALF))\n"
"#define FOG_AT_CORNERS\n"
"#endif\n"
"invariant gl_Position;"
"in vec3 g_position;"
"in vec4 g_color;"
"in vec3 g_texCoord;"
"in vec4 g_layerFog;"
"out vec3 v_texCoord;"
"\n#if defined(NFS_FLAT) && !defined(NFS_HALF)\n"
"flat out vec3 v_color;"
"flat out float v_alpha;"
"\n#else\n"
"out vec3 v_color;"
"out float v_alpha;"
"\n#endif\n"
"out float v_clear;"
"\n#ifdef FOG_AT_CORNERS\n"
"out vec3 v_fog;"
"uniform vec3 u_fogColor;"
"\n#ifdef NFS_FLAT\n"
"out float v_least;"
"uniform float u_alphaRef;"
"\n#endif\n"
"\n#endif\n"
"uniform vec4 u_scale;"
"uniform float u_depthFrom;"
"void main()"
"{"
"    float oow = g_texCoord.p > 1e-30 && g_texCoord.p < 1e30 ? g_texCoord.p : 1.0;"
"    float w = 1.0 / oow;"
/* Divided, not times w: the same on a GPU that divides by a reciprocal, as every Adreno does, and a rounding less on
 * one that divides -- enough there to move a cut-out's edge by a pixel. */
"    v_texCoord = vec3(g_texCoord.st / 256.0 / oow, g_layerFog.x);"
"\n#if defined(NFS_FLAT) || defined(NFS_SURFACE)\n"
"    v_color = g_color.rgb;"
"    v_alpha = g_color.a;"
"\n#else\n"
"    v_color = g_color.rgb * w;"
"    v_alpha = g_color.a * w;"
"\n#endif\n"
"    v_clear = 1.0 - g_layerFog.z / 255.0;"
"\n#ifdef FOG_AT_CORNERS\n"
"    v_color *= v_clear;"
"    v_fog = u_fogColor * (1.0 - v_clear);"
"\n#ifdef NFS_FLAT\n"
"    v_least = g_color.a > 0.0 ? u_alphaRef * 1.000001 / g_color.a : 2.0;"
"\n#endif\n"
"\n#endif\n"
"    vec3 at = g_position * u_scale.xyz + vec3(-1.0, u_scale.w, u_depthFrom);"
"    gl_Position = vec4(at.xy, max(at.z, -1.0), 1.0) * w;"
"}";

/* The texture through the GPU's own sampler: bilinear, the nearest mipmap
 * level, wrapped or clamped -- what the game asks the Voodoo2 for, in one
 * fetch.  A Glide coordinate spans 256 over the whole texture, whatever its
 * size: divided by 256 in the vertex shader, where it costs three corners
 * rather than every pixel -- a power of two, so the division is exact either
 * side of the interpolation.  The texture is a layer of an array of the
 * textures of its size and format (a page), the layer the corner's own, so
 * that triangles of different textures are one draw.  An untextured one has a
 * white texture (setTexture), so that the colour is always the two multiplied;
 * where all of a batch are such (NFS_WHITE: the sky's colours, the dark plates
 * of the instruments) it is not fetched, half of what such a pixel costs.
 *
 * With a chroma key the texels of the key colour have to be dropped before
 * filtering, as the Voodoo2 did, or a halo of half-keyed colour rings every
 * cut-out edge; for those draws the four texels are fetched and weighed here,
 * from the mipmap level the GPU would take -- level 0, with nothing worked out,
 * when the texture has no other (every texture the game makes).
 *
 * One source, compiled in variants (ThrashRenderer::program): each block only
 * where a batch needs it -- the chroma key's (NFS_CHROMA), the alpha test's
 * discard (NFS_KILL), the fog's mix (NFS_FOG), the game's gamma (NFS_GAMMA),
 * a triangle's one colour for all of it (NFS_FLAT),
 * the hard edges of the track's cut-outs (NFS_CUT; with NFS_LIFT, of a texture
 * whose hidden texels are black: the filter mixed that black into the colour as
 * it mixed their 0 into the alpha, and dividing by the alpha takes it out).
 * A block left out is one that changes nothing for that batch: no triangle in
 * it fogged mixes in a fog of 0, and a batch of opaque triangles under an
 * alpha reference below 1 never discards.  A program that cannot discard keeps
 * the GPU's early depth test, which on an Adreno 3xx goes for the whole
 * program as soon as it has a discard in it.  So a blended batch that writes no
 * depth -- the sky, the lights on the road -- gives alpha 0 to what the alpha
 * test cuts (NFS_FADE), which blends to what is there already, and the pixels
 * hidden by the depth are never shaded.  The smoke and the spray write theirs,
 * but nearly nothing drawn later is hidden by it: EarlyDepth has them drawn
 * without.  The cut-outs keep the discard, but for the hidden ones, drawn last
 * (DrawPlan): NFS_CUT with NFS_FADE.
 *
 * Without the alpha test the alpha is 1: such a batch is opaque all over.  With NFS_HALF it is not written then
 * (OPAQUE), an instruction less: nothing reads the picture's alpha, and such a batch is not blended (drawPending). */
static const char g_fragmentShader[] =
/* NFS_HALF (Shading Low) has the colour written in half precision (COLOR), which an Adreno 3xx does faster than in
 * whole (Mesa's a3xx driver found so), and worked out in it (WORK); an 8-bit channel is a level off here and there.  The places, the
 * interpolated corners and all of a program that tests an alpha stay whole, so that every pixel cut stays the same: the
 * texture comes in one precision, and turning its colour into the other is more work than the whole sums.  And all with
 * the key or gamma. */
"\n#if !defined(NFS_HALF) || defined(NFS_CHROMA) || defined(NFS_GAMMA)\n"
"#define COLOR highp\n"
"#define WORK highp\n"
"#elif defined(NFS_KILL) || defined(NFS_CUT)\n"
"#define COLOR mediump\n"
"#define WORK highp\n"
"#else\n"
"#define COLOR mediump\n"
"#define WORK mediump\n"
"#endif\n"
"#if defined(NFS_HALF) && !defined(NFS_KILL) && !defined(NFS_FADE) && !defined(NFS_FLAT)\n"
"#define OPAQUE\n"
"#endif\n"
"#if defined(NFS_SURFACE) || (defined(NFS_FLAT) && defined(NFS_HALF))\n"
"#define FOG_AT_CORNERS\n"
"#endif\n"
"in vec3 v_texCoord;"
"\n#if defined(NFS_FLAT) && !defined(NFS_HALF)\n"
"flat in vec3 v_color;"
"flat in float v_alpha;"
"\n#else\n"
"in vec3 v_color;"
"in float v_alpha;"
"\n#endif\n"
"\n#ifdef FOG_AT_CORNERS\n"
"in vec3 v_fog;"
"\n#ifdef NFS_FLAT\n"
"in float v_least;"
"\n#endif\n"
"\n#else\n"
"in float v_clear;"
"\n#ifdef NFS_FOG\n"
"uniform WORK vec3 u_fogColor;"
"\n#endif\n"
"\n#endif\n"
"\n#ifdef OPAQUE\n"
"layout (location=0) out COLOR vec3 o_color;"
"\n#else\n"
"layout (location=0) out COLOR vec4 o_color;"
"\n#endif\n"
"uniform WORK sampler2DArray u_texture;"
"\n#ifdef NFS_KILL\n"
"uniform float u_alphaRef;"
"\n#endif\n"
"\n#ifdef NFS_GAMMA\n"
"uniform float u_gamma;"
"\n#endif\n"
"\n#ifdef NFS_CHROMA\n"
"uniform ivec3 u_chromaKeyBytes;"
"uniform int u_format;"
"uniform vec2 u_wrap;"
"uniform float u_levels;"
/* Whether a texel is the key colour, compared against the bytes a conversion
 * to RGBA8 gives the texel -- 565 widened by a shift, 1555 scaled, 4444 and
 * 8888 exact -- as the port's renderer before this one compared them. */
"bool keyed(vec4 t)"
"{"
"    ivec3 bytes;"
"    if (u_format == 1)"
"        bytes = ivec3(int(round(t.r * 31.0)) << 3, int(round(t.g * 63.0)) << 2, int(round(t.b * 31.0)) << 3);"
"    else if (u_format == 2)"
"        bytes = ivec3(round(t.rgb * 31.0)) * 255 / 31;"
"    else"
"        bytes = ivec3(round(t.rgb * 255.0));"
"    return all(equal(bytes, u_chromaKeyBytes));"
"}"
"vec4 texel(vec2 at, float size, int level)"
"{"
"    vec2 t = mix(clamp(at, 0.0, size - 1.0), mod(at, size), u_wrap);"
"    return texelFetch(u_texture, ivec3(ivec2(t), int(v_texCoord.z + 0.5)), level);"
"}"
"\n#endif\n"
"void main()"
"{"
"\n#if defined(NFS_FLAT) || defined(NFS_SURFACE)\n"
"    float across = 1.0;"
"\n#else\n"
"    float across = gl_FragCoord.w;"
"\n#endif\n"
"    WORK vec4 textureColor;"
"\n#ifdef NFS_CHROMA\n"
"    {"
"        float size = float(textureSize(u_texture, 0).x);"
"        vec2 texelPos = v_texCoord.xy * size;"
"        float scale = 1.0;"
"        int level = 0;"
"        if (u_levels > 1.0)"
"        {"
"            float rho = max(length(dFdx(texelPos)), length(dFdy(texelPos)));"
"            float lod = clamp(floor(log2(max(rho, 1e-6)) + 0.5), 0.0, u_levels - 1.0);"
"            scale = exp2(lod);"
"            level = int(lod);"
"        }"
"        float tile = max(size / scale, 1.0);"
"        vec2 pos = texelPos / scale;"
"        pos = mix(pos, mod(pos, tile), u_wrap);"
"        pos = mix(clamp(pos, 0.5, max(tile - 0.5, 0.5)), pos, u_wrap);"
"        vec2 base = floor(pos - 0.5);"
"        vec2 w = pos - 0.5 - base;"
"        vec4 t00 = texel(base, tile, level);"
"        vec4 t10 = texel(base + vec2(1.0, 0.0), tile, level);"
"        vec4 t01 = texel(base + vec2(0.0, 1.0), tile, level);"
"        vec4 t11 = texel(base + vec2(1.0, 1.0), tile, level);"
"        vec4 keep = vec4(keyed(t00) ? 0.0 : 1.0, keyed(t10) ? 0.0 : 1.0,"
"                         keyed(t01) ? 0.0 : 1.0, keyed(t11) ? 0.0 : 1.0);"
"        vec4 wgt = vec4((1.0 - w.x) * (1.0 - w.y), w.x * (1.0 - w.y),"
"                        (1.0 - w.x) * w.y,         w.x * w.y) * keep;"
"        float wsum = wgt.x + wgt.y + wgt.z + wgt.w;"
"        if (wsum <= 0.0) discard;"
"        textureColor = (t00 * wgt.x + t10 * wgt.y + t01 * wgt.z + t11 * wgt.w) / wsum;"
"    }"
"\n#elif defined(NFS_WHITE)\n"
"    textureColor = vec4(1.0);"
"\n#else\n"
"    textureColor = texture(u_texture, v_texCoord);"
"\n#endif\n"
"    WORK float alpha = 1.0;"
"\n#ifdef NFS_CUT\n"
"\n#ifdef NFS_FADE\n"
"    if (textureColor.a < 0.5) alpha = 0.0;"
/* For the division below: a black texel's 0 / 0 is no number, and blended by 0 may still not be 0. */
"    textureColor.a = max(textureColor.a, 0.5);"
"\n#else\n"
"    if (textureColor.a < 0.5) discard;"
"\n#endif\n"
"\n#ifdef NFS_LIFT\n"
"    textureColor.rgb /= textureColor.a;"
"\n#endif\n"
"\n#endif\n"
"\n#ifdef NFS_KILL\n"
"    alpha = v_alpha * across * textureColor.a;"
"\n#if defined(NFS_FLAT) && defined(NFS_HALF)\n"
"    bool under = textureColor.a <= v_least;"
"\n#else\n"
"    bool under = alpha <= u_alphaRef;"
"\n#endif\n"
"\n#ifdef NFS_FADE\n"
"    if (under) alpha = 0.0;"
"\n#else\n"
"    if (under) discard;"
"\n#endif\n"
"\n#endif\n"
"    WORK vec3 lit = v_color * across;"
"    WORK vec3 color = lit * textureColor.rgb;"
"\n#ifdef NFS_FOG\n"
"\n#ifdef FOG_AT_CORNERS\n"
"    WORK vec3 fog = v_fog;"
"    color += fog;"
"\n#else\n"
"    WORK float clear = v_clear;"
"    color = (color - u_fogColor) * clear + u_fogColor;"
"\n#endif\n"
"\n#endif\n"
"\n#ifdef NFS_GAMMA\n"
"    color = pow(max(color, vec3(0.0)), vec3(1.0 / max(u_gamma, 0.001)));"
"\n#endif\n"
"\n#ifdef OPAQUE\n"
"    o_color = color;"
"\n#else\n"
"    o_color = vec4(color, alpha);"
"\n#endif\n"
"}";

static const nfs::u32 s_maxVertices = ThrashRenderer::s_maxVertices;

// The vertex ring's size: more than a draw can hold (s_maxVertices), so that any draw fits in one go.
static constexpr nfs::u32 kRingVertices = 1u << 17;
static_assert(kRingVertices >= ThrashRenderer::s_maxVertices, "a draw must fit in the vertex ring");

// The index ring's size: a draw's corners at most.
static constexpr nfs::u32 kRingIndices = 1u << 18;
static_assert(kRingIndices >= ThrashRenderer::s_maxCorners, "a draw's indices must fit in their ring");

// Counted on for ever, what is put into a ring has its place in it by the remainder (ThrashRenderer::Ring).
static_assert(!(kRingVertices & (kRingVertices - 1)) && !(kRingIndices & (kRingIndices - 1))
              && !(sizeof(ThrashVertex) & (sizeof(ThrashVertex) - 1)), "a ring's bytes are a power of two");

/* Below this alpha reference an opaque triangle's alpha, 1 give or take its interpolation's last bit, is never
 * cut by the alpha test (program). */
static constexpr float kOpaqueRef = 0.99f;

/* The attributes' places, the same in every program, so that one vertex array serves them all. */
enum Attribute : GLuint
{
    kPosition, kColor, kTexCoord, kLayerFog
};

/* The vertex array's attributes from `ring` bytes on in the vertex ring, both bound: a draw's vertices count from 0,
 * and its indices take 16 bits (placeIndices). */
static void pointAt(std::size_t ring)
{
    const auto at = [ring](std::size_t field) { return reinterpret_cast<const void*>(ring + field); };
    constexpr GLsizei kSize = sizeof(ThrashVertex);
    glVertexAttribPointer(kPosition, 3, GL_FLOAT, GL_FALSE, kSize, at(offsetof(ThrashVertex, x)));
    glVertexAttribPointer(kColor, 4, GL_UNSIGNED_BYTE, GL_TRUE, kSize, at(offsetof(ThrashVertex, color)));
    glVertexAttribPointer(kTexCoord, 3, GL_FLOAT, GL_FALSE, kSize, at(offsetof(ThrashVertex, u)));
    glVertexAttribPointer(kLayerFog, 4, GL_UNSIGNED_BYTE, GL_FALSE, kSize, at(offsetof(ThrashVertex, layerFog)));
}

// One Voodoo depth step, in g_position.z (u_depthFrom).
static constexpr float kAddedPassBias = 1.0f;
// How far the GPU may move a corner to a place it tells apart, in pixels: a 16th where it has only the 4 bits
// OpenGL ES asks for (GL_SUBPIXEL_BITS), as an Adreno 3xx; a 256th with 8.
static std::atomic<float> s_cornerMoves{ 0.f };
/* Whether the GPU shades a program that cuts pixels whole, whatever hides them, and slowly at that: an Adreno 3xx.  What
 * is round is drawn without its corners there (Trimmer::round); others lose more by the new corners than they gain. */
static std::atomic<bool> s_cutsRounds{ false };

DrawCounters ThrashRenderer::s_counters;
ThrashRenderer::Watcher* ThrashRenderer::s_watcher = nullptr;

DrawCounters ThrashRenderer::takeCounters()
{
    const DrawCounters counters = s_counters;
    s_counters = DrawCounters();
    return counters;
}

static std::mutex s_poolMutex;
static std::vector<ThrashVertex*> s_pool;

static ThrashVertex* takeVertices()
{
    {
        std::lock_guard<std::mutex> lock(s_poolMutex);
        if (!s_pool.empty())
        {
            ThrashVertex* vertices = s_pool.back();
            s_pool.pop_back();
            return vertices;
        }
    }
    return new ThrashVertex[s_maxVertices];
}

static void giveVertices(ThrashVertex* vertices)
{
    std::lock_guard<std::mutex> lock(s_poolMutex);
    s_pool.push_back(vertices);
}

/* The draws the GL thread is done with, for the next: their lists keep the room they have, and a frame's work
 * asks for no new memory. */
static std::vector<std::shared_ptr<ThrashDraw>> s_draws;

static std::shared_ptr<ThrashDraw> takeDraw()
{
    {
        std::lock_guard<std::mutex> lock(s_poolMutex);
        if (!s_draws.empty())
        {
            std::shared_ptr<ThrashDraw> draw = std::move(s_draws.back());
            s_draws.pop_back();
            draw->ready = false;
            return draw;
        }
    }
    return std::make_shared<ThrashDraw>();
}

static void giveDraw(const std::shared_ptr<ThrashDraw>& draw)
{
    std::lock_guard<std::mutex> lock(s_poolMutex);
    s_draws.push_back(draw);
}

/* Glide's fog table w(i): 2^(3 + i/4) / (8 - i%4). */
static void fogW(float (&w)[64])
{
    for (int i = 0; i < 64; ++i)
        w[i] = float(std::pow(2.0, 3.0 + double(i >> 2)) / double(8 - (i & 3)));
}

/* A vertex's fog, from the table in force, as the Voodoo2 looked it up: its w's place among the table's
 * (fogW), the two entries about it mixed -- in eighths of a byte's 255, the table's own steps.  Worked out
 * here, as the triangle is put down, rather than in the vertex shader from the table: a table the game sets
 * (it changes it from one object to the next) then no longer ends a batch. */
static const std::array<float, 64> s_fogW = []() {
    std::array<float, 64> w{};
    float v[64];
    fogW(v);
    std::copy(v, v + 64, w.begin());
    return w;
}();

/* fogByte with w, 1/oow, worked out by the caller; w is read only when oow is above 0. */
static nfs::u8 fogByteOf(const std::array<float, 64>& table, float oow, float w)
{
    const std::array<float, 64>& s_w = s_fogW;
    float f;
    if (!(oow > 0.0f))
        f = 0.0f;
    else
    {
        if (w <= s_w[0])
            f = table[0];
        else if (w >= s_w[63])
            f = table[63];
        else
        {
            std::uint32_t bits;
            std::memcpy(&bits, &w, sizeof bits);
            const int octave = 4 * (int(bits >> 23) - 127);
            const int lo = octave + int(w >= s_w[size_t(octave + 1)]) + int(w >= s_w[size_t(octave + 2)])
                           + int(w >= s_w[size_t(octave + 3)]);
            const float span = s_w[size_t(lo + 1)] - s_w[size_t(lo)];
            const float t = span > 0.0f ? (w - s_w[size_t(lo)]) / span : 0.0f;
            f = table[size_t(lo)] + (table[size_t(lo + 1)] - table[size_t(lo)]) * t;
        }
    }
    return nfs::u8(std::lround(std::clamp(f, 0.0f, 1.0f) * 255.0f));
}

static nfs::u8 fogByte(const std::array<float, 64>& table, float oow)
{
    return fogByteOf(table, oow, oow > 0.0f ? 1.0f / oow : 0.0f);
}

ThrashRenderer::ThrashRenderer(Renderer* renderer, Shading shading, Mipmaps mipmaps)
    :   m_renderer(renderer)
    ,   m_depthBuffer(0)
    ,   m_framebuffer(0)
    ,   m_vertexBuffer(0)
    ,   m_vertexArray(0)
    ,   m_samplers{}
    ,   m_mipmaps(mipmaps)
    ,   m_shading(shading)
    ,   m_vertices(takeVertices())
    ,   m_vertexCount(0)
    ,   m_nextTexture(0)
    ,   m_texture(0)
    ,   m_textureLevels(1)
    ,   m_textureFormat(0)
    ,   m_renderStamp(1)
    ,   m_fogTableIndex(0)
    ,   m_fogTableRaw{}
    ,   m_fogTableValid(false)
    ,   m_fogMode(0)
    ,   m_fogColor(0)
    ,   m_alphaTestRef(0.f)
    ,   m_colorFactor(1.f)
    ,   m_alphaFactor(1.f)
    ,   m_zBuffer(true)
    ,   m_zTest(true)
    ,   m_depthAlways(false)
    ,   m_alphaBlend(true)
    ,   m_cull(false)
    ,   m_chromaKey(false)
    ,   m_wrapS(true)
    ,   m_wrapT(true)
    ,   m_cullMode(0)
    ,   m_chromaKeyColor(0)
    ,   m_clipMinX(0)
    ,   m_clipMinY(0)
    ,   m_clipMaxX(0)
    ,   m_clipMaxY(0)
    ,   m_gamma(1.f)
{
    m_fogTables.assign(1, std::array<float, 64>());
    m_fogViews.assign(1, std::array<float, 4>());
    glthread::post(m_renderer, [this]() { initGl(); });
    glthread::finish();
    m_lowColors = m_low;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[GFX] native THRASH renderer: a texture of OpenGL's for each of the game's");
}

ThrashRenderer::~ThrashRenderer()
{
    const unsigned int framebuffer = m_framebuffer, depthBuffer = m_depthBuffer;
    const unsigned int buffers[2] = { m_vertexBuffer, m_indexBuffer };
    const unsigned int vertexArray = m_vertexArray;
    glthread::post(m_renderer, [this, framebuffer, depthBuffer, buffers, vertexArray]() {
        for (unsigned int& page : m_glPages)
            if (page)
                glDeleteTextures(1, &page);
        m_glPages.clear();
        for (Programs& programs : m_programs)
        {
            for (Program& program : programs.variants)
                if (program.id)
                    glDeleteProgram(program.id);
            for (const unsigned int shader : { programs.vertex, programs.flatVertex, programs.surfaceVertex })
                glDeleteShader(shader);  // one that was never made is 0, which this takes
        }
        glDeleteSamplers(8, m_samplers);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteRenderbuffers(1, &depthBuffer);
        glDeleteBuffers(2, buffers);
        glDeleteVertexArrays(1, &vertexArray);
        for (const Mark& mark : m_marks)
            glDeleteSync(static_cast<GLsync>(mark.sync));
        m_marks.clear();
    });
    glthread::finish();
    giveVertices(m_vertices);
}

/* The errors GL has kept until now, each a line in the log.  Bounded: a lost context gives one at every call. */
static void logGlErrors(const char* when)
{
    for (int i = 0; i < 8; ++i)
    {
        const GLenum error = glGetError();
        if (error == GL_NO_ERROR)
            return;
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "[GFX] GL error 0x%x %s", unsigned(error), when);
    }
}

// The GPU and its driver, a line a process.
static void logDriver(int depthBits, int windowDepthBits)
{
    static bool s_logged = false;
    if (s_logged)
        return;
    s_logged = true;
    const auto text = [](GLenum name) {
        const char* value = (const char*)glGetString(name);
        return value ? value : "?";
    };
    GLint subpixelBits = 0, layers = 0;
    glGetIntegerv(GL_SUBPIXEL_BITS, &subpixelBits);
    glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &layers);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[GFX] %s, %s, %s; depth %d bits, the window's %d, subpixel %d bits, %d layers to a texture at most",
                text(GL_VENDOR), text(GL_RENDERER), text(GL_VERSION), depthBits, windowDepthBits, int(subpixelBits),
                int(layers));
}

void ThrashRenderer::initGl()
{
    loadGlFunctions();
    GLint subpixelBits = 0;
    glGetIntegerv(GL_SUBPIXEL_BITS, &subpixelBits);
    s_cornerMoves = 1.f / float(1 << std::clamp(int(subpixelBits), 4, 8));
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_BLEND);
    glGenVertexArrays(1, &m_vertexArray);
    glBindVertexArray(m_vertexArray);
    glGenBuffers(1, &m_vertexBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertexBuffer);
    /* By wrap, and by whether the texture has levels: with one, its nearest level is the only one, and a plain
     * bilinear sampler gives the same texel without a level to choose -- every texture the game makes has
     * one, its THRASH_talloc passing level 0 for both ends. */
    glGenSamplers(8, m_samplers);
    const char* const extensions = (const char*)glGetString(GL_EXTENSIONS);
    const bool fine = m_mipmaps == Mipmaps::High;
    const bool along = m_mipmaps != Mipmaps::Off && extensions
                       && std::strstr(extensions, "GL_EXT_texture_filter_anisotropic");
    if (m_mipmaps != Mipmaps::Off)
        SDL_Log("[GFX] textures with levels, %s, up to %d samples along", fine ? "two mixed" : "the nearest",
                !along ? 1 : fine ? 4 : 2);
    for (int i = 0; i < 8; ++i)
    {
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_MIN_FILTER,
                            (i & 4) ? GL_LINEAR : fine ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST);
        constexpr GLenum kMostAlong = 0x84FE;  // GL_TEXTURE_MAX_ANISOTROPY_EXT
        if (along && !(i & 4))
            glSamplerParameterf(m_samplers[i], kMostAlong, fine ? 4.f : 2.f);
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_WRAP_S, (i & 1) ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_WRAP_T, (i & 2) ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    }

    /* 24 bits of depth, which a Mali gives even for 16 asked.  The Voodoo's coarser 16 bits held
     * the added passes equal to the road under them; here the vertex shader gives them that
     * allowance (u_depthFrom).  No depth written by the fragment shader: that costs a tiled GPU
     * its early depth test, every hidden pixel shaded, and broke the test on an Adreno 5xx. */
    glGenRenderbuffers(1, &m_depthBuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, m_depthBuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, GLsizei(m_renderer->m_width),
                          GLsizei(m_renderer->m_height));
    glGenFramebuffers(1, &m_framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_renderer->m_texture, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_depthBuffer);
    GLenum drawBuffers[1] = { GL_COLOR_ATTACHMENT0 };
    glDrawBuffers(1, drawBuffers);
    GLint depthBits = 0;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                          GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &depthBits);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "[GFX] the picture's framebuffer is not complete: 0x%x, %ux%u",
                     unsigned(status), unsigned(m_renderer->m_width), unsigned(m_renderer->m_height));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glGetIntegerv(GL_DEPTH_BITS, &m_renderer->m_windowDepthBits);
    logDriver(int(depthBits), m_renderer->m_windowDepthBits);
    // The Adreno 4xx's driver drops draws after a framebuffer's invalidation.
    const char* const gpu = (const char*)glGetString(GL_RENDERER);
    m_invalidateDepth = !gpu || std::strstr(gpu, "Adreno (TM) 4") == nullptr;
    m_adreno3xx = gpu && std::strstr(gpu, "Adreno (TM) 3");
    s_cutsRounds = m_adreno3xx;
    m_renderer->m_windowAlways = m_adreno3xx;
    m_low = lowShading();
    SDL_Log("[GFX] shading %s", m_low ? "low" : "high");
    compileShaders();

    // The vertex array: a draw points it at its own place in the ring (pointAt).
    m_vertexRing.size = kRingVertices * nfs::u32(sizeof(ThrashVertex));
    m_indexRing.size = kRingIndices * nfs::u32(sizeof(GLushort));
    glBindVertexArray(m_vertexArray);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(m_vertexRing.size), nullptr, GL_STREAM_DRAW);
    pointAt(0);
    for (const GLuint attribute : {kPosition, kColor, kTexCoord, kLayerFog})
        glEnableVertexAttribArray(attribute);
    glGenBuffers(1, &m_indexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_indexBuffer);  // kept by the vertex array
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(m_indexRing.size), nullptr, GL_STREAM_DRAW);
    glBindVertexArray(0);
}

static GLuint compileShader(GLenum type, const char* defines, const char* body)
{
    const GLchar* sources[3] = { g_preamble, defines, body };
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 3, sources, nullptr);
    glCompileShader(shader);
    GLint status = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status)
    {
        GLchar log[2048];
        GLsizei length = 0;
        glGetShaderInfoLog(shader, sizeof log, &length, log);
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "[GFX] native THRASH shader (%s): %s", defines, log);
    }
    return shader;
}

/* The variants the frame's common batches use made at the start, with fog and without -- a race in clear weather has
 * none at all --, the rest when a batch first asks for one: a compiler's wait in the middle of the race.  The other
 * way of the colours has its own made as it is first chosen (takeShading), and kept. */
void ThrashRenderer::compileShaders()
{
    Programs& programs = m_programs[m_low];
    if (programs.vertex)
        return;
    programs.vertex = compileShader(GL_VERTEX_SHADER, "", g_vertexShader);
    programs.flatVertex = compileShader(GL_VERTEX_SHADER, m_low ? "#define NFS_HALF\n#define NFS_FLAT\n"
                                                                : "#define NFS_FLAT\n", g_vertexShader);
    if (m_low)
        programs.surfaceVertex = compileShader(GL_VERTEX_SHADER, "#define NFS_SURFACE\n", g_vertexShader);
    for (const int variant : {0, kKill, kFog, kKill | kFog, kCut, kCut | kFog, kCut | kLift, kCut | kLift | kFog,
                              kCut | kFade, kCut | kFog | kFade, kCut | kLift | kFade, kCut | kLift | kFog | kFade,
                              kFlat | kKill, kFlat | kKill | kFog, kKill | kFade,
                              kKill | kFog | kFade, kFlat | kKill | kFade, kFlat | kKill | kFog | kFade, kFlat,
                              kFlat | kFog, kWhite, kWhite | kFog, kWhite | kKill | kFade,
                              kWhite | kKill | kFog | kFade})
        program(variant);
}

/* Shading as chosen by now, taken where a frame begins: the corners the game's thread makes from here on (surfaceColors)
 * and the programs they are drawn with, on OpenGL's thread after all of the frame before, change together. */
void ThrashRenderer::takeShading()
{
    const bool low = lowShading();
    if (low == m_lowColors)
        return;
    m_lowColors = low;
    glthread::post(m_renderer, [this, low]() {
        m_low = low;
        SDL_Log("[GFX] shading %s", low ? "low" : "high");
        compileShaders();
    });
}

ThrashRenderer::Program& ThrashRenderer::program(int variant)
{
    if (variant & kChroma)
        variant |= kKill;  // the key's own discard is in its block
    Programs& programs = m_programs[m_low];
    Program& p = programs.variants[variant];
    if (p.id)
        return p;
    std::string defines;
    if (m_low)
        defines += "#define NFS_HALF\n";
    if (variant & kKill)
        defines += "#define NFS_KILL\n";
    if (variant & kFade)
        defines += "#define NFS_FADE\n";
    if (variant & kFog)
        defines += "#define NFS_FOG\n";
    if (variant & kGamma)
        defines += "#define NFS_GAMMA\n";
    if (variant & kChroma)
        defines += "#define NFS_CHROMA\n";
    if (variant & kCut)
        defines += "#define NFS_CUT\n";
    if (variant & kLift)
        defines += "#define NFS_LIFT\n";
    if (variant & kFlat)
        defines += "#define NFS_FLAT\n";
    if (variant & kWhite)
        defines += "#define NFS_WHITE\n";
    const bool surface = programs.surfaceVertex && !(variant & (kKill | kFlat));
    if (surface)
        defines += "#define NFS_SURFACE\n";
    const GLuint vertex = variant & kFlat ? programs.flatVertex : surface ? programs.surfaceVertex : programs.vertex;
    const GLuint fragment = compileShader(GL_FRAGMENT_SHADER, defines.c_str(), g_fragmentShader);
    p.id = glCreateProgram();
    glAttachShader(p.id, vertex);
    glAttachShader(p.id, fragment);
    glBindAttribLocation(p.id, kPosition, "g_position");
    glBindAttribLocation(p.id, kColor, "g_color");
    glBindAttribLocation(p.id, kTexCoord, "g_texCoord");
    glBindAttribLocation(p.id, kLayerFog, "g_layerFog");
    glLinkProgram(p.id);
    GLint status = 0;
    glGetProgramiv(p.id, GL_LINK_STATUS, &status);
    if (!status)
    {
        GLchar log[2048];
        GLsizei length = 0;
        glGetProgramInfoLog(p.id, sizeof log, &length, log);
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "[GFX] native THRASH program %d: %s", variant, log);
    }
    glDetachShader(p.id, vertex);
    glDetachShader(p.id, fragment);
    glDeleteShader(fragment);
    p.scale = glGetUniformLocation(p.id, "u_scale");
    p.depthFrom = glGetUniformLocation(p.id, "u_depthFrom");
    p.fogColor = glGetUniformLocation(p.id, "u_fogColor");
    p.alphaRef = glGetUniformLocation(p.id, "u_alphaRef");
    p.chromaKeyColor = glGetUniformLocation(p.id, "u_chromaKeyBytes");
    p.gamma = glGetUniformLocation(p.id, "u_gamma");
    p.wrap = glGetUniformLocation(p.id, "u_wrap");
    p.levels = glGetUniformLocation(p.id, "u_levels");
    p.format = glGetUniformLocation(p.id, "u_format");
    GLint current = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &current);
    glUseProgram(p.id);
    glUniform1i(glGetUniformLocation(p.id, "u_texture"), 0);
    glUseProgram(GLuint(current));
    return p;
}

void ThrashRenderer::clear(nfs::u32 color, bool toWindow)
{
    const nfs::u32 clipMinX = m_clipMinX, clipMinY = m_clipMinY, clipMaxX = m_clipMaxX, clipMaxY = m_clipMaxY;
    if (s_watcher)
        s_watcher->cleared(color, clipMinX, clipMinY, clipMaxX, clipMaxY);
    m_cleared = { clipMinX, clipMinY, clipMaxX, clipMaxY };
    if (m_cleared.empty())  // no window: all of the target
        m_cleared = { 0, 0, ~0u, ~0u };
    if (m_cleared.minX == 0 && m_cleared.minY == 0 && m_cleared.maxX >= m_renderer->m_width
        && m_cleared.maxY >= m_renderer->m_height)
        takeShading();  // the frame's first (clearFrame)
    glthread::post(m_renderer, [this, color, clipMinX, clipMinY, clipMaxX, clipMaxY, toWindow]() {
        clearFrame(color, clipMinX, clipMinY, clipMaxX, clipMaxY, toWindow);
    });
}

/* The frame's target: the picture's texture, blitted to the window in the end, or the window itself (clearFrame). */
void ThrashRenderer::bindTarget()
{
    if (m_inWindow)
    {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    // The picture's texture attached again only when it is another, or was made another size.
    if (m_attachedTexture != m_renderer->m_texture || m_attachedWidth != m_renderer->m_width
        || m_attachedHeight != m_renderer->m_height)
    {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_renderer->m_texture, 0);
        m_attachedTexture = m_renderer->m_texture;
        m_attachedWidth = m_renderer->m_width;
        m_attachedHeight = m_renderer->m_height;
    }
    /* A frame with no whole clear of its own after one drawn in the window: what the game means it to be drawn over is
     * not in the texture.  None does so (raceloop's pauseDraw tells which frames may go to the window); over black,
     * then, and not over an older picture. */
    if (m_pictureOld)
    {
        m_pictureOld = false;
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClearColor(0.f, 0.f, 0.f, 0.f);
        glClearDepth(1.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
}

// A rectangle of the game's, its rows counted from the top, in the target's own rows (m_inWindow).
void ThrashRenderer::setScissor(nfs::u32 minX, nfs::u32 minY, nfs::u32 maxX, nfs::u32 maxY) const
{
    glScissor(m_windowX + GLint(minX),
              m_windowY + (m_inWindow ? GLint(m_renderer->m_height) - GLint(maxY) : GLint(minY)), GLsizei(maxX - minX),
              GLsizei(maxY - minY));
}

/* Only the clip window is cleared, as on the Voodoo: the rear-view mirror is
 * drawn by clearing its rectangle and drawing the view behind into it.  A clip
 * window over the whole target is a clear of the whole of it, without the
 * scissor, which a tiled GPU may take for a partial one and load the old frame
 * for.  The target stays bound after it: the clear and the frame's draws are
 * one pass, not a clear-only pass and another that loads its result back.
 *
 * A clear of the whole begins a frame, and says where it goes.  Into the picture's
 * texture, which the present blits to the window: a pass more over all of the
 * screen, and all of it written to memory and read back.  Or, if the clear says it
 * may and the window shows the picture as it is (windowTakesPicture), straight into
 * the window, turned over by the vertex shader as the blit turns it: the same
 * picture in the same rows of memory. */
void ThrashRenderer::clearFrame(nfs::u32 color, nfs::u32 clipMinX, nfs::u32 clipMinY,
                                nfs::u32 clipMaxX, nfs::u32 clipMaxY, bool toWindow)
{
    const rendertrace::CpuScope timed(rendertrace::Cpu::Scene);
    rendertrace::begin(rendertrace::Span::Scene);
    glDepthMask(true);
    const bool whole = !(clipMaxX > clipMinX && clipMaxY > clipMinY)
        || (clipMinX == 0 && clipMinY == 0 && clipMaxX >= m_renderer->m_width && clipMaxY >= m_renderer->m_height);
    if (whole)
    {
        m_inWindow = toWindow && m_renderer->windowTakesPicture(m_windowX, m_windowY);
        if (!m_inWindow)
            m_windowX = m_windowY = 0;
        m_pictureOld = m_pictureOld && m_inWindow;
        if (toWindow && m_toldInWindow != int(m_inWindow))
        {
            m_toldInWindow = m_inWindow;
            SDL_Log("[GFX] the race is drawn %s", m_inWindow ? "straight to the window" : "in a texture, then copied");
        }
    }
    const Uint64 from = m_inWindow && whole ? SDL_GetTicksNS() : 0;
    markRings();
    bindTarget();
    rendertrace::clear(whole);
    if (!whole)
    {
        glEnable(GL_SCISSOR_TEST);
        setScissor(clipMinX, clipMinY, clipMaxX, clipMaxY);
    }
    else
    {
        glDisable(GL_SCISSOR_TEST);
    }
    glClearColor(float(color >> 16 & 0xff) / 255.0f, float(color >> 8 & 0xff) / 255.0f,
                 float(color & 0xff) / 255.0f, 0.0f);
    glClearDepth(1.0);
    // The window's depth may share its memory with a stencil: left out of the clear, the GPU might load both.
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | (m_inWindow && whole ? GL_STENCIL_BUFFER_BIT : 0));
    glDisable(GL_SCISSOR_TEST);
    if (whole)
        m_depthClearedWhole = true;
    if (from)
    {
        // The frame's first commands to the window: the driver may wait here for its next buffer, not in the swap.
        m_renderer->m_windowWaitNs = SDL_GetTicksNS() - from;
        glthread::waited(m_renderer->m_windowWaitNs);
        m_renderer->m_windowNew = false;
    }
}

void ThrashRenderer::render(nfs::u32 buffer)
{
    if (s_watcher)
        s_watcher->rendered(buffer);
    m_renderer->m_currentBuffer = buffer;
}

/* Far wrapped texture coordinates brought back by whole repeats: the GPU
 * interpolates them in floats, which lose the fraction far from the origin. */
static void rebase(float coord[3], const float oow[3])
{
    const auto isFar = ThrashRenderer::isFar;
    if (!(isFar(coord[0], oow[0]) || isFar(coord[1], oow[1]) || isFar(coord[2], oow[2])))
        return;
    if (!(oow[0] > 0.f && oow[1] > 0.f && oow[2] > 0.f))
        return;
    const double lowest = std::min(std::min(double(coord[0]) / oow[0], double(coord[1]) / oow[1]),
                                   double(coord[2]) / oow[2]);
    const double shift = std::floor(lowest / 256.0) * 256.0;
    for (int i = 0; i < 3; ++i)
        coord[i] = float(double(coord[i]) - shift * double(oow[i]));
}

/* NFS_EXACT_CHECK (the Advanced screen's check_exact): every fog worked out the quick way (fogBytes)
 * worked out the plain way too, and a difference logged -- [EXACT] lines; for a check run, nothing a
 * player needs. */
static bool exactCheck()
{
    static const bool s_on = [] {
        const char* value = SDL_getenv("NFS_EXACT_CHECK");
        return value && *value && *value != '0';
    }();
    return s_on;
}

/* The fog of a corner the plain way: its 1/w, through the port's wide fog change when the view has one --
 * 1/w of the corner's distance from the eye rather than of its depth, the depth times the length of
 * (x/z, y/z, 1), x/z and y/z the corner's place on the screen through the view's projection. */
static nfs::u8 plainFog(const ThrashVertex& v, const std::array<float, 4>* view, const std::array<float, 64>& table)
{
    float oow = v.oow;
    if (view)
    {
        const float across = (v.x - (*view)[0]) / (*view)[2];
        const float down = (v.y - (*view)[1]) / (*view)[3];
        oow /= std::sqrt(1.0f + across * across + down * down);
    }
    return fogByte(table, oow);
}

static void checkFog(const ThrashVertex& v, const std::array<float, 4>* view, const std::array<float, 64>& table,
                     nfs::u8 fog)
{
    static std::atomic<unsigned> s_checked{0}, s_differ{0};
    const unsigned checked = s_checked.fetch_add(1, std::memory_order_relaxed) + 1;
    const nfs::u8 plain = plainFog(v, view, table);
    if (plain != fog)
    {
        const unsigned differ = s_differ.fetch_add(1, std::memory_order_relaxed) + 1;
        if ((differ & (differ - 1)) == 0)
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[EXACT] fog differs (%u so far): %u quick, %u plain, oow %a",
                        differ, unsigned(fog), unsigned(plain), double(v.oow));
    }
    if (checked % 200000 == 0)
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[EXACT] fog: %u corners checked, %u differ", checked,
                    s_differ.load(std::memory_order_relaxed));
}

/* A fog projection (setFogProjection) made ready for its triangles: its centre, and one over its scales,
 * each as x, y, x, y; `fits` whether fogBytes may use it -- both scales within 2^-30 .. 2^30, the centre
 * under 2^30. */
struct FogView
{
    const std::array<float, 4>* view = nullptr;  // none: fogged by the depth alone
    float centre[4] = {};
    float inverse[4] = {};
    bool fits = true;

    FogView() = default;
    explicit FogView(const std::array<float, 4>& v)
        : view(&v), centre{ v[0], v[1], v[0], v[1] },
          inverse{ 1.0f / v[2], 1.0f / v[3], 1.0f / v[2], 1.0f / v[3] }
    {
        for (int i = 0; i < 2; ++i)
            fits = fits && std::fabs(v[i]) < 0x1p30f && std::fabs(v[i + 2]) > 0x1p-30f && std::fabs(v[i + 2]) < 0x1p30f;
    }
};

/* A fog table made ready for its corners: whether it is no fog at all, and the straight lines it is made of, for
 * fogBytes -- between the table's w's `i` and `i + 1` (fogW) the fog is start + slope * w, in 255ths and a half more,
 * and past the last w what it is there -- and how near to a byte's change its fog is not told apart (fogBytes). */
struct FogLines
{
    const std::array<float, 64>* table = nullptr;
    bool none = true;
    nfs::u32 close = 0;  // of 2^16
    float line[64][2];     // start, slope

    void set(const std::array<float, 64>& of)
    {
        table = &of;
        none = std::all_of(of.begin(), of.end(), [](float fog) { return fog == 0.0f; });
        if (none)
            return;
        // One over the way between two of the w's, and how many times that way the first of them is: 7, 6, 5 or 4.
        static const std::array<std::array<float, 2>, 63> s_ways = []() {
            std::array<std::array<float, 2>, 63> ways{};
            for (std::size_t i = 0; i < 63; ++i)
                ways[i] = { 255.0f / (s_fogW[i + 1] - s_fogW[i]), 255.0f * float(7 - (i & 3)) };
            return ways;
        }();
        float most = 0.0f;
        for (std::size_t i = 0; i < 63; ++i)
        {
            const float rise = of[i + 1] - of[i];
            most = std::max(most, std::fabs(rise));
            line[i][0] = 255.0f * of[i] - rise * s_ways[i][1] + 0.5f;
            line[i][1] = rise * s_ways[i][0];
        }
        line[63][0] = 255.0f * of[63] + 0.5f;
        line[63][1] = 0.0f;
        close = nfs::u32(most * (255.0f * 8.0f * 4.0f * 0x1p-4f)) + 34;
    }
};

#if defined(__ARM_NEON)
// The least of the lanes.
static inline nfs::u32 leastOf(uint32x4_t lanes)
{
#if defined(__aarch64__)
    return vminvq_u32(lanes);
#else
    const uint32x2_t both = vpmin_u32(vget_low_u32(lanes), vget_high_u32(lanes));
    return vget_lane_u32(vpmin_u32(both, both), 0);
#endif
}

/* The fogs of the corners from `out` on, 4 * kFours at once as long as so many are left before `end`, into their
 * layerFog: the byte plainFog gives each, without its divisions one by one.  Returns the first one left.
 *
 * The table is asked for w times the length of (x/z, y/z, 1), l.  Both that and one over it come of one root:
 * r = 1 / sqrt(l^2 / w^2), and they are l^2 * r and r / w^2.  The second one's bits tell the line (FogLines): the
 * table's w's, 1, 8/7, 8/6 and 8/5 of a power of two, are 8, 7, 6 and 5 eighths of one the other way up, so that each
 * step takes the same 2^21 off the bits, all the way.  The root, and without a view the reciprocal, are the estimate
 * and two of Newton's steps: 32 bits have neither four at a time, and a Cortex-A53 stands still for arm64's.
 *
 * The roundings are others than plainFog's.  Both lie next to the exact fog: w within 2^-20 of itself, and as a line
 * rises by the table's step over an eighth of w, the fog within 2^-17 of that step in 255ths; twice that where a w is
 * taken to the line beside its own, for the line through the table has no steps.  The line's own two numbers and the
 * sum add less than 2^-11.  So where it is further than FogLines::close, a little more than all that, from where the
 * byte changes, the byte is plainFog's; a corner closer than that is given to plainFog itself, one in five hundred or
 * so, and all of them when one has a 1/w or a length out of the range this holds in.
 *
 * Many at a time take little longer than four, for an in-order core has something to do while a result is on its way;
 * for the same reason whether those before are done is asked once the next ones are read. */
template <int kFours, bool kView>
static ThrashVertex* fogBytes(ThrashVertex* out, const ThrashVertex* const end, const FogView& view,
                              const FogLines& lines)
{
    const auto each = [](const auto& step) __attribute__((always_inline)) {
        for (int g = 0; g < kFours; ++g)
            step(g);
    };
    /* A step's results, all there before any is used: left to itself, the compiler works out one four after the other,
     * each result waited for. */
    const auto together = [](float32x4_t (&of)[kFours]) __attribute__((always_inline)) {
        if constexpr (kFours == 4)
            __asm__("" : "+w"(of[0]), "+w"(of[1]), "+w"(of[2]), "+w"(of[3]));
        else if constexpr (kFours == 2)
            __asm__("" : "+w"(of[0]), "+w"(of[1]));
    };
    // Two corners' `field` and the one after it.  Volatile keeps the reads in their order, one line of the cache after
    // another: that is what a core fetches ahead by.
    const auto two = [](const float& field) __attribute__((always_inline)) {
        const float* const next = &field + sizeof(ThrashVertex) / sizeof(float);
#if defined(__aarch64__)
        const auto both = [](const float* at) { return *reinterpret_cast<const volatile float64_t*>(at); };
        return vreinterpretq_f32_f64(vsetq_lane_f64(both(next), vdupq_n_f64(both(&field)), 1));
#else
        return vcombine_f32(vld1_f32(&field), vld1_f32(next));
#endif
    };
    /* 2^-40 <= 1/w < 2^40 by its bits: no zero, no negative, no infinity, no NaN; and the length's square under 2^40.
     * Up to `close` before the next byte or past its own is under twice that, once so much further on. */
    const uint32x4_t least = vdupq_n_u32(0x2b800000), most = vdupq_n_u32(0x53800000 - 0x2b800000),
                     longest = vdupq_n_u32(0x53800000), close = vdupq_n_u32(lines.close),
                     twice = vdupq_n_u32(lines.close << 17);
    const float32x4_t centre = vld1q_f32(view.centre), scale = vld1q_f32(view.inverse);
    // Of those before: how far past a byte's change each is, whether they are all in the range, and all done.
    nfs::u32 over[4 * kFours];
    uint32x4_t inRange = vdupq_n_u32(~0u);
    nfs::u32 done = ~0u;
    const auto finish = [&]() {
        if (done == ~0u) [[likely]]
            return;
        const bool all = leastOf(inRange) != ~0u;
        ThrashVertex* const from = out - 4 * kFours;
        for (int i = 0; i < 4 * kFours; ++i)
            if (all || over[i] < lines.close << 17)
                from[i].layerFog[2] = plainFog(from[i], view.view, *lines.table);
    };
    for (; end - out >= 4 * kFours; out += 4 * kFours)
    {
        float32x4_t oow[kFours], square[kFours], both[kFours], root[kFours], w[kFours], raised[kFours], a[kFours],
            b[kFours];
        uint32x4_t place[kFours], fixed[kFours];
        each([&](int g) {
            const ThrashVertex* const v = out + 4 * g;
            if constexpr (kView)
                a[g] = two(v[0].x);
            const float32x4_t first = two(v[0].oow);
            if constexpr (kView)
                b[g] = two(v[2].x);
            oow[g] = vuzpq_f32(first, two(v[2].oow)).val[0];
        });
        finish();
        uint32x4_t range = vsubq_u32(vreinterpretq_u32_f32(oow[0]), least), length = vdupq_n_u32(0);
        for (int g = 1; g < kFours; ++g)
            range = vmaxq_u32(range, vsubq_u32(vreinterpretq_u32_f32(oow[g]), least));
        if constexpr (kView)
        {
            each([&](int g) { a[g] = vsubq_f32(a[g], centre); b[g] = vsubq_f32(b[g], centre); });
            together(a);
            together(b);
            each([&](int g) { a[g] = vmulq_f32(a[g], scale); b[g] = vmulq_f32(b[g], scale); });
            together(a);
            together(b);
            each([&](int g) { a[g] = vmulq_f32(a[g], a[g]); b[g] = vmulq_f32(b[g], b[g]); });
            together(a);
            together(b);
            each([&](int g) {
#if defined(__aarch64__)
                a[g] = vpaddq_f32(a[g], b[g]);
#else
                a[g] = vcombine_f32(vpadd_f32(vget_low_f32(a[g]), vget_high_f32(a[g])),
                                    vpadd_f32(vget_low_f32(b[g]), vget_high_f32(b[g])));
#endif
            });
            each([&](int g) { square[g] = vmulq_f32(oow[g], oow[g]); });
            together(square);
            each([&](int g) { a[g] = vaddq_f32(a[g], vdupq_n_f32(1.0f)); });
            together(a);
            each([&](int g) { both[g] = vmulq_f32(square[g], a[g]); });
            together(both);
            each([&](int g) { root[g] = vrsqrteq_f32(both[g]); });
            together(root);
            for (int step = 0; step < 2; ++step)
            {
                each([&](int g) { b[g] = vmulq_f32(both[g], root[g]); });
                together(b);
                each([&](int g) { b[g] = vrsqrtsq_f32(b[g], root[g]); });
                together(b);
                each([&](int g) { root[g] = vmulq_f32(root[g], b[g]); });
                together(root);
            }
            each([&](int g) { length = vmaxq_u32(length, vreinterpretq_u32_f32(a[g])); });
            each([&](int g) { w[g] = vmulq_f32(a[g], root[g]); oow[g] = vmulq_f32(square[g], root[g]); });
        }
        else
        {
            each([&](int g) { w[g] = vrecpeq_f32(oow[g]); });
            for (int step = 0; step < 2; ++step)
            {
                each([&](int g) { b[g] = vrecpsq_f32(oow[g], w[g]); });
                each([&](int g) { w[g] = vmulq_f32(w[g], b[g]); });
            }
        }
        // The line, the first for a w under 1, the last past the table; and the w, no less than 1.
        each([&](int g) { place[g] = vqsubq_u32(vdupq_n_u32(0x3f800000), vreinterpretq_u32_f32(oow[g])); });
        each([&](int g) { w[g] = vmaxq_f32(w[g], vdupq_n_f32(1.0f)); });
        each([&](int g) { place[g] = vminq_u32(vshrq_n_u32(place[g], 21), vdupq_n_u32(63)); });
        each([&](int g) {
            const nfs::u64 first = vgetq_lane_u64(vreinterpretq_u64_u32(place[g]), 0),
                           second = vgetq_lane_u64(vreinterpretq_u64_u32(place[g]), 1);
            const float32x4x2_t ends = vuzpq_f32(vcombine_f32(vld1_f32(lines.line[nfs::u32(first)]),
                                                              vld1_f32(lines.line[first >> 32])),
                                                 vcombine_f32(vld1_f32(lines.line[nfs::u32(second)]),
                                                              vld1_f32(lines.line[second >> 32])));
            raised[g] = ends.val[0];
            b[g] = ends.val[1];
        });
        each([&](int g) { b[g] = vmulq_f32(b[g], w[g]); });
        each([&](int g) { raised[g] = vaddq_f32(raised[g], b[g]); });
        each([&](int g) { fixed[g] = vcvtq_n_u32_f32(raised[g], 16); });  // the byte is the third of its four
        each([&](int g) {
            const uint8x16_t bytes = vreinterpretq_u8_u32(fixed[g]);
            vst1q_lane_u8(&out[4 * g].layerFog[2], bytes, 2);
            vst1q_lane_u8(&out[4 * g + 1].layerFog[2], bytes, 6);
            vst1q_lane_u8(&out[4 * g + 2].layerFog[2], bytes, 10);
            vst1q_lane_u8(&out[4 * g + 3].layerFog[2], bytes, 14);
        });
        each([&](int g) { fixed[g] = vshlq_n_u32(vaddq_u32(fixed[g], close), 16); });
        each([&](int g) { vst1q_u32(over + 4 * g, fixed[g]); });
        for (int g = kFours / 2; g > 0; g /= 2)
            for (int i = 0; i < g; ++i)
                fixed[i] = vminq_u32(fixed[i], fixed[i + g]);
        inRange = vandq_u32(vcltq_u32(range, most), vcltq_u32(length, longest));
        done = leastOf(vandq_u32(inRange, vcgeq_u32(fixed[0], twice)));
    }
    finish();
    return out;
}
#endif

/* The fog of the corners from `out` to `end`, put down one after another, whichever polygons they are of; `kView`
 * whether through a view (FogView). */
template <bool kView>
static void fogCorners(ThrashVertex* out, ThrashVertex* const end, const FogView& view, const FogLines& lines)
{
#if defined(__ARM_NEON)
#if defined(__aarch64__)
    constexpr int kMost = 4;
#else
    constexpr int kMost = 2;  // of half the registers
#endif
    if (view.fits)
    {
        out = fogBytes<kMost, kView>(out, end, view, lines);
        out = fogBytes<1, kView>(out, end, view, lines);
        if (out != end)
        {
            const ThrashVertex last = end[-1];
            ThrashVertex four[4] = { out[0], end - out > 1 ? out[1] : last, last, last };
            fogBytes<1, kView>(four, four + 4, view, lines);
            for (int i = 0; out != end; ++i, ++out)
                out->layerFog[2] = four[i].layerFog[2];
        }
    }
#endif
    for (; out != end; ++out)
        out->layerFog[2] = plainFog(*out, view.view, *lines.table);
}

/* Whether any of a triangle's three corners has a texture coordinate to bring back (rebase): of those that may, one
 * triangle in seven has. */
static inline bool anyFar(const ThrashVertex* const corners)
{
#if defined(__ARM_NEON)
    static_assert(offsetof(ThrashVertex, oow) == offsetof(ThrashVertex, u) + 8, "s/w, t/w and 1/w in a row");
    const auto far = [](const ThrashVertex& corner) {  // ThrashRenderer::isFar
        const float32x4_t at = vld1q_f32(&corner.u);
        return vcagt_f32(vget_low_f32(at), vmul_lane_f32(vdup_n_f32(1024.f), vget_high_f32(at), 0));
    };
    const uint32x2_t any = vorr_u32(vorr_u32(far(corners[0]), far(corners[1])), far(corners[2]));
    return vget_lane_u64(vreinterpret_u64_u32(any), 0) != 0;
#else
    return std::any_of(corners, corners + 3, [](const ThrashVertex& corner) {
        return ThrashRenderer::isFar(corner.u, corner.oow) || ThrashRenderer::isFar(corner.v, corner.oow);
    });
#endif
}

/* A draw's corners finished, off the game's thread and the GL one: the far wrapped texture coordinates of its
 * triangles brought back (a quad has none, nor a run: finishQuad, openRun), and the fog of the fogged from the table
 * they were drawn under. */
static void finishDraw(ThrashDraw& draw)
{
    for (const ThrashRenderer::Finish& f : draw.finishes)
    {
        ThrashVertex* const out = draw.vertices + f.first;
        if (!anyFar(out))
            continue;
        const float oow[3] = { out[0].oow, out[1].oow, out[2].oow };
        if (f.wrapS)
        {
            float sow[3] = { out[0].u, out[1].u, out[2].u };
            rebase(sow, oow);
            for (int i = 0; i < 3; ++i)
                out[i].u = sow[i];
        }
        if (f.wrapT)
        {
            float tow[3] = { out[0].v, out[1].v, out[2].v };
            rebase(tow, oow);
            for (int i = 0; i < 3; ++i)
                out[i].v = tow[i];
        }
    }
    const bool check = exactCheck();
    FogView view;  // the last corners', `viewIndex` its number
    FogLines lines;
    nfs::u32 viewIndex = 0;
    for (const ThrashRenderer::Fog& fog : draw.fogs)
    {
        if (fog.table >= draw.fogTables.size())
            continue;
        if (lines.table != &draw.fogTables[fog.table])
            lines.set(draw.fogTables[fog.table]);
        if (lines.none)
            continue;  // as they were put down
        if (fog.view != viewIndex)
        {
            viewIndex = fog.view;
            view = viewIndex != 0 && viewIndex < draw.fogViews.size() ? FogView(draw.fogViews[viewIndex]) : FogView();
        }
        (view.view ? fogCorners<true> : fogCorners<false>)(draw.vertices + fog.first, draw.vertices + fog.end, view,
                                                           lines);
        for (nfs::u32 at = fog.first; at != fog.end && check; ++at)
            checkFog(draw.vertices[at], view.view, *lines.table, draw.vertices[at].layerFog[2]);
    }
}

/* The bytes of the state compared (Batch), and the fog's colour where both are fogged.  Not by memcmp: a call given the
 * address of flush's batch, it had the compiler guard the stack there, at every triangle and quad (settle). */
static inline bool sameState(const ThrashRenderer::Batch& a, const ThrashRenderer::Batch& b)
{
    constexpr std::size_t kFrom = offsetof(ThrashRenderer::Batch, page);
    const auto word = [](const ThrashRenderer::Batch& of, std::size_t number) {
        nfs::u64 bits;
        std::memcpy(&bits, reinterpret_cast<const char*>(&of) + kFrom + number * sizeof bits, sizeof bits);
        return bits;
    };
    static_assert(ThrashRenderer::kStateBytes % sizeof(nfs::u64) == 0, "whole words");
    nfs::u64 apart = 0;
    for (std::size_t i = 0; i < ThrashRenderer::kStateBytes / sizeof(nfs::u64); ++i)
        apart |= word(a, i) ^ word(b, i);
    return apart == 0 && (!a.fogged || !b.fogged || a.fogColor == b.fogColor);
}

/* Whether a batch is drawn with blending: not where each pixel it draws is opaque.  Cut-outs that leave no depth are
 * (DrawPlan's hidden ones): their cut pixels are blended with an alpha of 0. */
static bool blended(const ThrashRenderer::Batch& batch)
{
    return !batch.solid && !(batch.cutOut && batch.zBuffer);
}

/* Whether a batch's texture is taken with its levels: only the world's, which writes its depth (or is a hidden cut-out,
 * drawn last).  The sky's pictures and the HUD's are laid out by the texel, half of one short of the edge: any further
 * out, and the picture's other end shows there, the foot of the hills as dashes over them. */
static bool withLevels(const ThrashRenderer::Batch& batch)
{
    return batch.levels > 1 && (batch.zBuffer || batch.cutOut);
}

// Whether a batch is added to what is there and compared with its depth: it lies on what it lights, and is drawn nearer.
static bool addedOn(const ThrashRenderer::Batch& batch)
{
    return !batch.alphaBlend && batch.zTest && !batch.zTestAlways;
}

/* How a draw goes to the GPU: its batches put together, the sky after what hides it, and the indices of all of it in
 * that order.  Made on the finisher's thread, for the GL thread has more to do.
 *
 * The game changes the state from one piece of the track, one car, one sign to the next, and comes back to the one it
 * had: a race's draw with the mirror is some five hundred batches of a few dozen states.  Each is a call that costs
 * the driver more than its triangles, and a tiled GPU reads all the calls again for every tile.
 *
 * Nearly all batches compare their depth, and the opaque of them leave it.  Those go first, in a stretch of such
 * batches, each with the others of its state wherever they stood: the nearest is seen, whichever is drawn first.  Only
 * of two at one and the same depth it is the later.  Surfaces that cross have such a pixel here and there, and it does
 * not matter whose colour it takes; a polygon laid on another, corner on corner, has them all over, so it is drawn
 * after that one (findAgain): among the solid in a group no earlier than its, on a cut-out in the layer after its, and
 * on something blended in its turn among what is blended.  Nothing else in the view changes its place for it.  The cars,
 * which the game draws after the track, go before what they hide of it (order).
 * What is blended comes next, in the game's order; a batch joins the last of its state when nothing blended drawn
 * since lies on the same place.  port: it is blended with what is behind it.  The game goes through the road piece by
 * piece, the lines of each after it, and a line that reaches over the next piece was blended with the sky and then
 * hid the road: light specks in the lines.
 * What is added there -- the headlights' light, laid on the road again -- comes a step nearer (kAddedPassBias), and so
 * over the foot of a post that stands in it.  The posts are cut-outs and come after the light: those that lie on it
 * keep their place among what is blended (kOnLight).
 *
 * The game draws the sky first, flat -- over whatever is there, leaving no depth -- and the road, the ground and the
 * houses over it: a third of the pixels a race shades are sky nobody sees.  So where a draw begins with such batches,
 * all on a part of the target just cleared, they go behind the opaque ones that follow, seen only where the depth is
 * still the clear's.  Every pixel gets the colour it got: an opaque batch does not look at what is under it, and
 * nothing it draws is as far as the clear's depth, 1 (the game's depth is 1 less a share of 1 over the distance).
 * A split screen's two views are one draw, each with its sky: the batches are planned a view at a time (viewEnd).
 *
 * And the game draws the cabin last, over a third of the race it hides.  Its covers (ThrashRenderer::setCabin) go
 * first instead, leaving a depth nearer than the main view's, so that the rest is not coloured under them.  So does
 * the rear-view mirror, a view in the main one's sky: all of its depths are nearer (mirrorOf).
 *
 * The track's cut-outs go nearest first after the solid, but those hidden by nearer ones last (order, takeHidden). */
class DrawPlan
{
public:
    void make(ThrashDraw& draw)
    {
        draw.steps.clear();
        draw.order.resize(draw.batches.empty() ? 0 : draw.batches.back().cornerEnd);
        m_at = 0;
        look(draw);
        m_front.clear();
        const std::size_t start = barsOf(draw);
        if (start != 0)
            addAlone(draw, 0, 1.f, false);
        const Mirror mirror = mirrorOf(draw, start);
        if (mirror.first != mirror.end)
        {
            group(draw, mirror.scene, mirror.end);
            order(draw, mirror.first, mirror.scene, kMirrorSkyDepth);
            for (std::size_t i = mirror.first; i < mirror.end; ++i)
                m_seen[i].drawn = true;
        }
        covers(draw, start + skyOf(draw, start));
        if (mirror.first != mirror.end)
            m_front.push_back(windowOf(draw, draw.batches[mirror.first]));
        for (std::size_t from = start, end; from < draw.batches.size(); from = end)
        {
            end = viewEnd(draw, from);
            const std::size_t scene = from + skyOf(draw, from);
            group(draw, scene, end);
            order(draw, from, scene, 1.f);
        }
    }

    // Whether a triangle may reach into what the last plan drew before the main view: the covers, the mirror's window.
    bool reachesFront(const ThrashDraw& draw, const nfs::u16* corners) const
    {
        Box box;
        for (int i = 0; i < 3; ++i)
        {
            const ThrashVertex& v = draw.vertices[corners[i]];
            box = { std::min(box.x0, v.x - 1.f), std::min(box.y0, v.y - 1.f), std::max(box.x1, v.x + 1.f),
                    std::max(box.y1, v.y + 1.f) };
        }
        return std::any_of(m_front.begin(), m_front.end(), [&box](const Box& front) { return front.touches(box); });
    }

private:
    using Batch = ThrashRenderer::Batch;
    using Step = ThrashRenderer::Step;
    using Area = ThrashRenderer::Area;

    static constexpr nfs::u32 kNone = ~0u;
    /* A cover's depth, of the buffer's: before the main view, which begins at 0.2 (simviews::viewPass), by more than
     * the step an added pass comes nearer (kAddedPassBias), and behind all the rear-view mirror's, which end there. */
    static constexpr float kCoverDepth = 0.19995f;
    // The mirror's sky's, where the mirror is drawn first: behind all else of the mirror's, before the covers.
    static constexpr float kMirrorSkyDepth = 0.19994f;
    /* takeHidden's: the least triangle worth asking about, in pixels; how much of the rectangle round one it hides, half
     * of that being its own and a leaf's texture two thirds full; and the share seen under which one goes last. */
    static constexpr float kLeast = 500.f, kFill = 0.35f, kShown = 0.5f;

    // What a batch or a group covers: a rectangle of the picture, a pixel wider all round.
    struct Box
    {
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;

        bool touches(const Box& other) const
        {
            return (x0 <= other.x1) & (other.x0 <= x1) & (y0 <= other.y1) & (other.y0 <= y1);
        }
        // The part of it `other` covers too; false where they have no pixel in common.
        bool shares(const Box& other, Box& both) const
        {
#if defined(__ARM_NEON)
            // Both ways at once, and one branch: a race's cut-outs ask this some thousand times a frame.
            const float32x2_t low = vld1_f32(&x0), high = vld1_f32(&x1);
            const float32x2_t itsLow = vld1_f32(&other.x0), itsHigh = vld1_f32(&other.x1);
            const uint32x2_t apart = vorr_u32(vcle_f32(itsHigh, low), vcle_f32(high, itsLow));
            if (vget_lane_u64(vreinterpret_u64_u32(apart), 0) != 0)
                return false;
            vst1_f32(&both.x0, vmax_f32(low, itsLow));
            vst1_f32(&both.x1, vmin_f32(high, itsHigh));
#else
            // One comparison tells it of most.
            if (other.x1 <= x0 || x1 <= other.x0 || other.y1 <= y0 || y1 <= other.y0)
                return false;
            both = { std::max(x0, other.x0), std::max(y0, other.y0), std::min(x1, other.x1), std::min(y1, other.y1) };
#endif
            return (both.x0 < both.x1) & (both.y0 < both.y1);
        }
        float size() const { return (x1 - x0) * (y1 - y0); }
        void add(const Box& other)
        {
            x0 = std::min(x0, other.x0);
            y0 = std::min(y0, other.y0);
            x1 = std::max(x1, other.x1);
            y1 = std::max(y1, other.y1);
        }
    };

    /* What a batch is: those of a stretch, in the order they are drawn in -- the cut-outs on added light with the
     * blended, and what is opaque and laid on a blended one -- and the rest, which end it. */
    enum Kind : nfs::u32 { kSolid, kCutOuts, kBlended, kOnLight, kOther };

    // A batch: where its vertices, quads and runs begin, how many corners it has.
    struct Seen
    {
        nfs::u32 first, quad, run, corners;
        Kind kind;
        bool within;    // one of its cut-outs laid on another of its own: their order may not be turned round
        bool drawn;     // before its turn: a cover, or the mirror's
        bool under;     // compares none, and is drawn after the mirror instead of before it (mirrorOf)
        nfs::u32 next;  // the next batch of its group
        nfs::u32 laid;  // where m_laid's of it begin: the batches it has a polygon laid on (findAgain)
        nfs::u32 window;     // its own, in m_windows: the same number is the same window
        nfs::u32 group = 0;  // its own, in m_groups
        bool car = false;    // drawn before the rest of its group: opaque, of a car (nothing else comes in runs)
        bool plain = false;  // opaque, laid on nothing and with no run in it: nine in ten are (joinedPlainly)
        // boxOf's, once it was asked: what the batch covers, and its nearest and its farthest, in the game's depths.
        bool boxed = false;
        Box box = {};
        float nearest = 0.f, farthest = 0.f;
    };
    struct Group
    {
        nfs::u32 head, last;
        Step step;
        bool cars = false;   // a car's batch in it
        bool after = false;  // laid on what another group draws, and so after that one
        bool late = false;   // a car's batch in it keeps its turn: so do those after it, which may lie on it
    };
    struct Cover
    {
        nfs::u32 number;  // the batch's
        Box box;
    };
    // What compares its depth and is drawn after a stretch's cut-outs, and its farthest, in the game's.
    struct Later
    {
        Box box;
        float farthest;
    };
    /* A large triangle of the cut-outs (takeHidden): its corners, their place in the draw's order, the step they are
     * of -- of m_hiddenSteps then --, what it covers and its depth, a plane over the picture. */
    struct Large
    {
        nfs::u16 corners[3];
        nfs::u32 at, step;
        Box box;
        float depth, across, down;
    };
    // The mirror's batches: its sky up to `scene`, the rest up to `end`; none where `end` is `first`.
    struct Mirror
    {
        std::size_t first, scene, end;
    };
    // A batch's window, as windowOf has it, and a batch it is of.
    struct Window
    {
        Box box;
        const Batch* of;
    };
    /* A polygon's key, and the batch that put it there, all draws' counted on: one of a draw before is a free place. */
    struct Place
    {
        nfs::u32 key = 0, by = 0;
    };
    // What is asked of a group by every batch that looks for its own, apart from the rest for the sake of the cache.
    struct Asked
    {
        nfs::u32 page;     // sameState's first question
        Kind kind;
        nfs::u32 stretch;  // the first group of its stretch
        nfs::u32 layer;    // of the opaque: one more than that of the cut-outs it is laid on
        Box box;           // empty for the opaque: nobody asks for theirs
    };

    // Whether a batch compares its depth, as nearer or as near.
    static bool compared(const Batch& batch) { return batch.zTest && !batch.zTestAlways; }

    static Kind kindOf(const Batch& batch)
    {
        if (compared(batch) && blended(batch))
            return kBlended;
        return !compared(batch) || !batch.zBuffer ? kOther : batch.cutOut ? kCutOuts : kSolid;
    }

    void look(const ThrashDraw& draw)
    {
        const std::size_t batches = draw.batches.size();
        m_seen.resize(batches + 1);  // one more, for where the last one's m_laid end
        m_windows.clear();
        m_opaqueEnd = 0;
        m_anyCover = false;
        nfs::u32 first = 0, corner = 0, quad = 0, run = 0, window = 0;
        for (std::size_t i = 0; i < batches; ++i)
        {
            const Batch& batch = draw.batches[i];
            if (i == 0 || !sameWindow(batch, draw.batches[i - 1]))
                window = windowNumber(draw, batch);
            const Kind kind = kindOf(batch);
            m_seen[i] = { first, quad, run, batch.cornerEnd - corner, kind, false, false, false, kNone, 0, window };
            if (kind < kBlended)
                m_opaqueEnd = i + 1;
            m_anyCover = m_anyCover || batch.cabin == ThrashRenderer::kCover;
            first = batch.end;
            corner = batch.cornerEnd;
            quad = batch.quadEnd;
            run = batch.runEnd;
        }
        findAgain(draw);
    }

    // The number of a batch's window; there are a handful.
    nfs::u32 windowNumber(const ThrashDraw& draw, const Batch& batch)
    {
        const auto known = std::find_if(m_windows.begin(), m_windows.end(),
                                        [&](const Window& window) { return sameWindow(batch, *window.of); });
        const nfs::u32 number = nfs::u32(known - m_windows.begin());
        if (known == m_windows.end())
            m_windows.push_back({ windowOf(draw, batch), &batch });
        return number;
    }

    /* Which opaque batches have a polygon that lies on one before it, corner on corner: at one depth all over, where
     * the later is seen; and on which batches (m_laid).  A polygon is known by the bits of its corners' x and y, mixed
     * and added up, the same whichever corner comes first; two that only seem to lie so cost a call, no pixel.  Those
     * of a run, a car's, are left out: nothing opaque lies on a car.  Nor is anything asked past the last opaque batch.
     * The table is not emptied for each draw: what an earlier one put there is told by its number (Place::by). */
    void findAgain(const ThrashDraw& draw)
    {
        // Three polygons at most for six corners: two triangles, and the quad they may be.  Half the table stays free.
        std::size_t others = draw.vertexCount - 4 * draw.quads.size();
        for (const ThrashRenderer::Run& run : draw.runs)
            others -= run.end - run.first;
        const std::size_t most = std::min<std::size_t>(draw.quads.size() + others / 2, draw.vertexCount) + 2;
        unsigned shift = 32 - 8;
        while ((std::size_t(1) << (32 - shift)) < 2 * most)
            --shift;
        const nfs::u32 last = (1u << (32 - shift)) - 1;
        if (m_places.size() <= last)
            m_places.resize(last + 1);
        const std::size_t batches = draw.batches.size();
        if (m_placedFrom > ~0u - nfs::u32(batches))
        {
            std::fill(m_places.begin(), m_places.end(), Place());
            m_placedFrom = 1;
        }
        const nfs::u32 from = std::exchange(m_placedFrom, m_placedFrom + nfs::u32(batches));
        m_laid.clear();
        Place* const places = m_places.data();
        const nfs::u32* const quads = draw.quads.data();
        const ThrashRenderer::Run* const runs = draw.runs.data();
        const ThrashVertex* const vertices = draw.vertices;
        nfs::u32 halved = 0;  // the key of a quad cut in two by a batch's end (finishQuad)
        for (std::size_t i = 0; i < m_opaqueEnd; ++i)
        {
            const Batch& batch = draw.batches[i];
            Seen& seen = m_seen[i];
            seen.laid = nfs::u32(m_laid.size());
            const nfs::u32 half = std::exchange(halved, 0);
            const Kind kind = seen.kind;
            if (kind == kOther)
                continue;
            const auto cornerKey = [vertices](nfs::u32 at) __attribute__((always_inline)) {
                nfs::u32 place[2];
                std::memcpy(place, &vertices[at], sizeof place);
                return place[0] ^ (place[1] << 16 | place[1] >> 16);
            };
            const auto samePlace = [vertices](nfs::u32 a, nfs::u32 b) {
                return std::memcmp(&vertices[a], &vertices[b], 2 * sizeof(float)) == 0;
            };
            // Notes what lies on the place of `key`; the place, for a polygon that is there now.
            // In line, this and `put`: the compiler, with no profile of them, made a call a polygon of it.
            const auto find = [&](nfs::u32 key) __attribute__((always_inline)) {
                nfs::u32 to = key * 0x9e3779b1u >> shift;
                for (nfs::u32 by; (by = places[to].by) >= from; to = (to + 1) & last) [[unlikely]]
                {
                    if (places[to].key != key)
                        continue;
                    if (kind == kBlended)
                        break;
                    const nfs::u32 on = by - from;
                    if (on == nfs::u32(i))
                        seen.within = kind == kCutOuts;
                    else if (m_laid.size() == seen.laid || m_laid.back() != on)
                        m_laid.push_back(on);
                    break;
                }
                return places + to;
            };
            const auto put = [&](nfs::u32 key, nfs::u32 by) __attribute__((always_inline)) {
                key |= 1;  // as a quad cut in two is known, `halved` of 0 being none
                *find(key) = { key, from + by };
            };
            // What is laid on both halves comes after the see-through one.
            if (half != 0)
                put(half, m_seen[i - 1].kind == kBlended ? nfs::u32(i - 1) : nfs::u32(i));
            nfs::u32 quad = seen.quad, run = seen.run, at = seen.first;
            const nfs::u32 quadEnd = batch.quadEnd, runEnd = batch.runEnd, end = batch.end;
            // Quads alone, as most of the track is: nothing is asked of where the next begins.
            if (4 * (quadEnd - quad) == end - at)
                for (; at != end; at += 4)
                    put(cornerKey(at) + cornerKey(at + 1) + cornerKey(at + 2) + cornerKey(at + 3), nfs::u32(i));
            while (at != end)
            {
                if (run != runEnd && runs[run].first == at)
                {
                    at = runs[run++].end;
                    continue;
                }
                if (quad != quadEnd && quads[quad] == at)
                {
                    put(cornerKey(at) + cornerKey(at + 1) + cornerKey(at + 2) + cornerKey(at + 3), nfs::u32(i));
                    ++quad;
                    at += 4;
                    continue;
                }
                nfs::u32 key = cornerKey(at) + cornerKey(at + 1) + cornerKey(at + 2);
                if (draw.vertexCount - at >= 6 && samePlace(at + 2, at + 3)
                    && (quad == draw.quads.size() || quads[quad] > at + 3)
                    && (run == draw.runs.size() || runs[run].first > at + 3) && samePlace(at, at + 5))
                {
                    if (at + 3 == end)
                    {
                        // The other half is the next batch's: the one is see-through, the other not.
                        put(key, nfs::u32(i));
                        halved = (key + cornerKey(at + 4)) | 1;
                        find(halved);
                        break;
                    }
                    // A quad's two triangles (finishQuad): each known by itself, and both as the quad is.
                    put(key, nfs::u32(i));
                    put(cornerKey(at + 3) + cornerKey(at + 4) + cornerKey(at + 5), nfs::u32(i));
                    key += cornerKey(at + 4);
                    at += 3;
                }
                at += 3;
                put(key, nfs::u32(i));
            }
            seen.plain = kind < kBlended && m_laid.size() == seen.laid && !seen.within && seen.run == runEnd;
        }
        for (std::size_t i = m_opaqueEnd; i <= batches; ++i)
            m_seen[i].laid = nfs::u32(m_laid.size());
    }

    // Batch `number` with what it covers and its depths, worked out the first time.
    const Seen& boxOf(const ThrashDraw& draw, std::size_t number)
    {
        Seen& seen = m_seen[number];
        if (!seen.boxed)
            box(draw.vertices + seen.first, draw.vertices + draw.batches[number].end, m_windows[seen.window].box, seen);
        return seen;
    }

    /* The least and the greatest x, y and z of the vertices from `v` to `end`, into `seen`, a pixel wider all round
     * and within the window; anything where one is out of all reason, or no number: of that the GPU may make anything. */
    static void box(const ThrashVertex* v, const ThrashVertex* const end, const Box& window, Seen& seen)
    {
        constexpr float kSane = 1e8f, kAll = 1e9f;
        seen.boxed = true;
#if defined(__ARM_NEON)
        // Four at a time; the colour goes along in the fourth place, and nobody asks for it.
        float32x4_t low = vdupq_n_f32(kAll), high = vdupq_n_f32(-kAll);
        if (end - v >= 4)
        {
            float32x4_t least[4], most[4];
            for (int i = 0; i < 4; ++i)
                least[i] = most[i] = vld1q_f32(&v[i].x);
            for (v += 4; end - v >= 4; v += 4)
                for (int i = 0; i < 4; ++i)
                {
                    const float32x4_t at = vld1q_f32(&v[i].x);
                    least[i] = vminq_f32(least[i], at);
                    most[i] = vmaxq_f32(most[i], at);
                }
            low = vminq_f32(vminq_f32(least[0], least[1]), vminq_f32(least[2], least[3]));
            high = vmaxq_f32(vmaxq_f32(most[0], most[1]), vmaxq_f32(most[2], most[3]));
        }
        for (; v != end; ++v)
        {
            const float32x4_t at = vld1q_f32(&v->x);
            low = vminq_f32(low, at);
            high = vmaxq_f32(high, at);
        }
        const uint32x4_t within = vandq_u32(vcgtq_f32(low, vdupq_n_f32(-kSane)), vcltq_f32(high, vdupq_n_f32(kSane)));
        const uint32x4_t sane = vdupq_n_u32(leastOf(vsetq_lane_u32(~0u, within, 3)));
        low = vbslq_f32(sane, low, vdupq_n_f32(-kAll));
        high = vbslq_f32(sane, high, vdupq_n_f32(kAll));
        const float32x4_t in = vld1q_f32(&window.x0), one = vdupq_n_f32(1.f);
        vst1q_f32(&seen.box.x0,
                  vcombine_f32(vmax_f32(vget_low_f32(vsubq_f32(low, one)), vget_low_f32(in)),
                               vmin_f32(vget_low_f32(vaddq_f32(high, one)), vget_high_f32(in))));
        vst1q_lane_f32(&seen.nearest, low, 2);
        vst1q_lane_f32(&seen.farthest, high, 2);
#else
        float low[3] = { kAll, kAll, kAll }, high[3] = { -kAll, -kAll, -kAll };
        bool sane = true;
        for (; v != end; ++v)
        {
            const float at[3] = { v->x, v->y, v->z };
            for (int k = 0; k < 3; ++k)
            {
                sane &= at[k] > -kSane && at[k] < kSane;
                low[k] = at[k] < low[k] ? at[k] : low[k];
                high[k] = at[k] > high[k] ? at[k] : high[k];
            }
        }
        const Box own = sane ? Box{ low[0] - 1.f, low[1] - 1.f, high[0] + 1.f, high[1] + 1.f }
                             : Box{ -kAll, -kAll, kAll, kAll };
        seen.nearest = sane ? low[2] : -kAll;
        seen.farthest = sane ? high[2] : kAll;
        seen.box = { std::max(own.x0, window.x0), std::max(own.y0, window.y0), std::min(own.x1, window.x1),
                     std::min(own.y1, window.y1) };
#endif
    }

    // A batch's window, all of the target where it has none.
    static Box windowOf(const ThrashDraw& draw, const Batch& batch)
    {
        const float x1 = float(draw.width), y1 = float(draw.height);
        if (batch.clipMaxX <= batch.clipMinX || batch.clipMaxY <= batch.clipMinY)
            return { 0.f, 0.f, x1, y1 };
        return { float(batch.clipMinX), float(batch.clipMinY), std::min(x1, float(batch.clipMaxX)),
                 std::min(y1, float(batch.clipMaxY)) };
    }

    // Whether the draw begins on the clear's colour and depth all over the target.
    static bool allCleared(const ThrashDraw& draw)
    {
        const Area& cleared = draw.cleared;
        return cleared.minX == 0 && cleared.minY == 0 && cleared.maxX >= draw.width && cleared.maxY >= draw.height;
    }

    static bool sameWindow(const Batch& a, const Batch& b)
    {
        return a.clipMinX == b.clipMinX && a.clipMinY == b.clipMinY && a.clipMaxX == b.clipMaxX
               && a.clipMaxY == b.clipMaxY;
    }

    /* Where the view that begins with batch `from` ends: with the draw, or at another sky, in a window that lies over
     * or under those of all batches before it; not at the mirror's, drawn already. */
    std::size_t viewEnd(const ThrashDraw& draw, std::size_t from) const
    {
        nfs::u32 top = ~0u, bottom = 0;
        for (std::size_t i = 0; i < draw.batches.size(); ++i)
        {
            // One in the window of the batch before tells nothing new, but where that is all of the target.
            const Batch& batch = draw.batches[i];
            if (i != 0 && m_seen[i].window == m_seen[i - 1].window && batch.clipMaxX > batch.clipMinX
                && batch.clipMaxY > batch.clipMinY)
                continue;
            if (i > from && batch.clipMaxY > batch.clipMinY && (batch.clipMinY >= bottom || batch.clipMaxY <= top)
                && !m_seen[i].drawn && skyOf(draw, i) != 0)
                return i;
            const bool clipped = batch.clipMaxX > batch.clipMinX && batch.clipMaxY > batch.clipMinY;
            top = std::min(top, clipped ? batch.clipMinY : 0);
            bottom = std::max(bottom, clipped ? batch.clipMaxY : draw.height);
        }
        return draw.batches.size();
    }

    // How many batches from `from` on are a view's sky, all in one window; 0 when what follows cannot hide it.
    std::size_t skyOf(const ThrashDraw& draw, std::size_t from) const
    {
        const Area& cleared = draw.cleared;
        const bool all = allCleared(draw);
        const auto onCleared = [&](const Batch& batch) {
            const bool clipped = batch.clipMaxX > batch.clipMinX && batch.clipMaxY > batch.clipMinY;
            return all || (clipped && batch.clipMinX >= cleared.minX && batch.clipMinY >= cleared.minY
                           && batch.clipMaxX <= cleared.maxX && batch.clipMaxY <= cleared.maxY);
        };
        std::size_t end = from;
        while (end < draw.batches.size())
        {
            const Batch& batch = draw.batches[end];
            if ((batch.zTest && !batch.zTestAlways) || batch.zBuffer || !onCleared(batch)
                || m_seen[end].window != m_seen[from].window)
                break;
            ++end;
        }
        return end < draw.batches.size() && m_seen[end].kind < kBlended ? end - from : 0;
    }

    // How many batches come before the first view's sky: the bars of the game's Wide Screen, drawn first, or none.
    std::size_t barsOf(const ThrashDraw& draw) const
    {
        return draw.batches.size() > 1 && allCleared(draw) && !compared(draw.batches[0]) && !draw.batches[0].zBuffer
                       && m_seen[0].window != m_seen[1].window && skyOf(draw, 1) != 0
                   ? 1 : 0;
    }

    /* The rear-view mirror, where it can be drawn before the rest: the first other window with a sky of its own that
     * begins opaque, all it draws nearer than the main view.  Its sky then goes behind its scene and leaves a depth, and
     * the main view is not coloured under the mirror: in its window the game draws a sky, the mirror's sky over that and
     * the mirror's road over both.
     * The draw must be all of its frame.  What the game draws on the mirror's place before it must be behind the
     * covers' depth, or compare none, like the instruments: those compare the covers' then, over all of the main view,
     * and are under the mirror as before (Seen::under).  What comes after must compare none, or be nearer than the
     * mirror's sky. */
    Mirror mirrorOf(const ThrashDraw& draw, std::size_t start)
    {
        const Mirror none = { 0, 0, 0 };
        constexpr float kSky = kMirrorSkyDepth * 65536.f, kMain = kCoverDepth * 65536.f + kAddedPassBias;
        if (!draw.last || !allCleared(draw))
            return none;
        std::size_t first = start + 1, sky = 0;
        for (; first < draw.batches.size(); ++first)
            if (m_seen[first].window != m_seen[first - 1].window && draw.batches[first].solid
                && (sky = skyOf(draw, first)) != 0)
                break;
        if (sky == 0)
            return none;
        const Mirror mirror = { first, first + sky, windowEnd(draw, first) };
        for (std::size_t i = mirror.scene; i < mirror.end; ++i)
            if (m_seen[i].kind == kOther || !(boxOf(draw, i).farthest < kSky))
                return none;
        const Box window = windowOf(draw, draw.batches[first]);
        Box nearer;  // of what the main view has before the covers' depth
        m_under.clear();
        for (std::size_t i = start + skyOf(draw, start); i < draw.batches.size();
             i = i + 1 == first ? mirror.end : i + 1)
        {
            const Seen& seen = boxOf(draw, i);
            const bool compares = compared(draw.batches[i]);
            if (i > first)
            {
                if (compares && !(seen.farthest < kSky) && seen.box.touches(window))
                    return none;
            }
            else if (compares)
            {
                if (!(seen.nearest > kMain))
                    nearer.add(seen.box);
            }
            else if (!draw.batches[i].zBuffer && !nearer.touches(seen.box))
                m_under.push_back(nfs::u32(i));
            else if (seen.box.touches(window))
                return none;
        }
        if (nearer.touches(window))
            return none;
        for (const nfs::u32 i : m_under)
            m_seen[i].under = true;
        return mirror;
    }

    // The first batch after `from` with another window.
    std::size_t windowEnd(const ThrashDraw& draw, std::size_t from) const
    {
        std::size_t end = from + 1;
        while (end < draw.batches.size() && m_seen[end].window == m_seen[from].window)
            ++end;
        return end;
    }

    /* The covers, drawn first: all of them, or none where the picture could change by it.  The draw must be all of its
     * frame; what was drawn before a cover on the same place must compare its depth, the cover's being nearer, and
     * what comes after must not, or be nearer still.  (The countdown's letters turn half into the main view's depths:
     * while they are over the dashboard, it is drawn where the game draws it.) */
    void covers(ThrashDraw& draw, std::size_t sky)
    {
        m_covers.clear();
        if (!m_anyCover || !draw.last || !allCleared(draw))
            return;
        for (std::size_t i = sky; i < draw.batches.size(); ++i)
            if (draw.batches[i].cabin == ThrashRenderer::kCover)
                m_covers.push_back({ nfs::u32(i), boxOf(draw, i).box });
        constexpr float kDepth = kCoverDepth * 65536.f;
        for (std::size_t i = sky; i < draw.batches.size() && !m_covers.empty(); ++i)
        {
            const Batch& batch = draw.batches[i];
            if (batch.cabin)
                continue;
            const Seen& seen = boxOf(draw, i);
            const bool compares = compared(batch);
            const bool behind = compares && seen.nearest - kAddedPassBias > kDepth;
            const bool before = !compares || seen.farthest < kDepth;
            if (std::any_of(m_covers.begin(), m_covers.end(), [&](const Cover& cover) {
                    return !(i < cover.number ? behind : before) && seen.box.touches(cover.box);
                }))
                m_covers.clear();
        }
        for (const Cover& cover : m_covers)
        {
            addAlone(draw, cover.number, kCoverDepth, true);
            m_seen[cover.number].drawn = true;
            addFront(draw, cover.number);
        }
    }

    // A cover's quads are rectangles of the picture, each hiding all behind it.
    void addFront(const ThrashDraw& draw, std::size_t number)
    {
        const Batch& batch = draw.batches[number];
        for (nfs::u32 quad = m_seen[number].quad; quad != batch.quadEnd; ++quad)
        {
            const ThrashVertex &a = draw.vertices[draw.quads[quad]], &c = draw.vertices[draw.quads[quad] + 2];
            Box shown;
            if (Box{ a.x, a.y, c.x, c.y }.shares(windowOf(draw, batch), shown))
                m_front.push_back(shown);
        }
    }

    // Whether a batch of this kind is light added to what is there.
    static bool added(const Batch& batch, Kind kind)
    {
        return kind == kBlended && !batch.alphaBlend;
    }

    // Whether light added in the stretch lies where `box` does.
    bool onLight(std::size_t stretch, const Box& box) const
    {
        for (std::size_t k = stretch; k < m_groups.size(); ++k)
            if (added(m_groups[k].step.state, m_asked[k].kind) && box.touches(m_asked[k].box))
                return true;
        return false;
    }

    // Where m_laid's of batch `number` end.
    std::size_t laidEnd(std::size_t number) const { return m_seen[number + 1].laid; }

    /* Where batch `number` goes for what it is laid on, of the batches from `from` on in this stretch: into `layer`, in
     * no group before `least`; false where that is something blended, or drawn among it, so that it keeps its turn. */
    bool layerOf(std::size_t number, std::size_t from, nfs::u32 stretch, nfs::u32& layer, nfs::u32& least) const
    {
        const std::size_t end = laidEnd(number);
        for (std::size_t k = m_seen[number].laid; k < end; ++k)
        {
            const Seen& on = m_seen[m_laid[k]];
            if (m_laid[k] < from || on.drawn || on.group < stretch)
                continue;  // drawn already
            const Asked& asked = m_asked[on.group];
            if (asked.kind >= kBlended)
                return false;
            layer = std::max(layer, asked.layer + (asked.kind == kCutOuts ? 1 : 0));
            if (asked.kind == kSolid)
                least = std::max(least, on.group);
        }
        return true;
    }

    void group(const ThrashDraw& draw, std::size_t from, std::size_t end)
    {
        m_groups.clear();
        m_asked.clear();
        m_later.clear();
        // What the views after this one draw, and what comes after them: the hidden cut-outs leave no depth for it.
        for (std::size_t i = end; i < draw.batches.size(); ++i)
            if (!m_seen[i].drawn && compared(draw.batches[i]))
                m_later.push_back({ boxOf(draw, i).box, boxOf(draw, i).farthest });
        nfs::u32 stretch = 0;
        bool light = false;  // whether the stretch has anything added
        bool firstStretch = false;  // whether another of what compares its depth would be of the first
        // What a car's batch of the stretch waited for, those after it do: they may lie on it (Group::late).
        nfs::u32 carLayer = 0;
        bool carTurn = false;
        Batch under;
        for (std::size_t i = from; i < end; ++i)
        {
            const Seen& seen = m_seen[i];
            if (seen.drawn
                || (seen.plain && firstStretch && !(light && seen.kind == kCutOuts)
                    && joinedPlainly(draw.batches[i], i)))
                continue;
            if (seen.under)
            {
                under = draw.batches[i];
                under.zTest = true;
                under.zTestAlways = false;
            }
            const Batch& batch = seen.under ? under : draw.batches[i];
            const float depth = seen.under ? kCoverDepth : 0.f;
            if (!m_groups.empty() && (seen.kind == kOther) != (m_asked.back().kind == kOther))
            {
                stretch = nfs::u32(m_groups.size());
                light = carTurn = false;
                carLayer = 0;
            }
            Kind kind = seen.kind;
            firstStretch = stretch == 0 && kind != kOther;
            const bool ofCar = kind == kSolid && seen.run != batch.runEnd;
            nfs::u32 layer = ofCar ? carLayer : 0, least = stretch;
            if (kind < kBlended && (!layerOf(i, from, stretch, layer, least) || (ofCar && carTurn)))
                kind = kBlended;
            if (ofCar)
            {
                carLayer = layer;
                carTurn = kind == kBlended;
            }
            const Box box = kind < kBlended && !(light && kind == kCutOuts) ? Box() : boxOf(draw, i).box;
            if (light && kind == kCutOuts && onLight(stretch, box))
                kind = kOnLight;
            light = light || added(batch, kind);
            if (compared(draw.batches[i]) && (kind >= kBlended || stretch != 0 || layer != 0))
                m_later.push_back({ boxOf(draw, i).box, boxOf(draw, i).farthest });
            std::size_t to = m_groups.size();
            for (std::size_t k = m_groups.size(); k-- > (kind == kSolid ? least : stretch) && !seen.within;)
            {
                const Asked& asked = m_asked[k];
                if (asked.kind == kind && asked.page == batch.page && asked.layer == layer
                    && m_groups[k].step.depth == depth && sameState(m_groups[k].step.state, batch))
                {
                    to = k;
                    break;
                }
                // The cut-outs hide each other whichever comes first, and wait only for what is blended.
                if (kind >= kBlended && asked.kind >= kBlended && !(kind == kOnLight && asked.kind == kOnLight)
                    && box.touches(asked.box))
                    break;
            }
            m_seen[i].group = nfs::u32(to);
            const std::size_t laidTo = kind == kSolid ? laidEnd(i) : seen.laid;
            const bool runs = ofCar && kind == kSolid;
            const bool car = runs && seen.laid == laidTo && (to == m_groups.size() || !m_groups[to].late);
            bool after = false;
            for (std::size_t k = seen.laid; k < laidTo; ++k)
                after = after || m_seen[m_laid[k]].group != to;
            m_seen[i].car = car;
            if (to == m_groups.size())
            {
                m_asked.push_back({ batch.page, kind, stretch, layer, box });
                m_groups.push_back({ nfs::u32(i), nfs::u32(i),
                                     { batch, seen.first, 0, 0, 0, depth }, car, after,
                                     runs && !car });
                continue;
            }
            Group& joined = m_groups[to];
            joined.cars = joined.cars || car;
            joined.after = joined.after || after;
            joined.late = joined.late || (runs && !car);
            m_asked[to].box.add(box);
            join(joined, i, batch);
        }
    }

    // Batch `number` after the others of `group`; its corners and its end count once all are there (addGroup).
    void join(Group& group, std::size_t number, const Batch& batch)
    {
        m_seen[group.last].next = nfs::u32(number);
        group.last = nfs::u32(number);
        Batch& state = group.step.state;
        state.mayKill |= batch.mayKill;
        state.oneColour &= batch.oneColour;
        state.white &= batch.white;
        state.fogColor = state.fogged ? state.fogColor : batch.fogColor;
        state.fogged |= batch.fogged;
    }

    /* A plain batch (Seen::plain) of a view's first stretch put to the last group of its state, which is all group
     * does with one.  False where there is no such group yet. */
    bool joinedPlainly(const Batch& batch, std::size_t number)
    {
        Seen& seen = m_seen[number];
        for (std::size_t k = m_asked.size(); k-- > 0;)
        {
            const Asked& asked = m_asked[k];
            if (asked.page != batch.page || asked.kind != seen.kind || asked.layer != 0
                || !sameState(m_groups[k].step.state, batch))
                continue;
            seen.group = nfs::u32(k);
            join(m_groups[k], number, batch);
            return true;
        }
        return false;
    }

    /* The steps of a view, its sky the batches from `sky` to `scene` at the depth `far`, and their indices.  A sky
     * nearer than the clear's depth, the mirror's, leaves it where it is opaque: the main view comes after it. */
    void order(ThrashDraw& draw, std::size_t sky, std::size_t scene, float far)
    {
        for (std::size_t from = 0, to = 0; from < m_groups.size(); from = to)
        {
            while (to < m_groups.size() && m_asked[to].stretch == from)
                ++to;
            /* First the groups with cars in them: the player's own hides a twentieth of the picture, road mostly, which is
             * so never coloured.  Where the track has a part in such a group, the cars go before that (addGroup). */
            nfs::u32 layers = 1;
            for (const bool cars : {true, false})
                for (std::size_t k = from; k < to; ++k)
                {
                    layers = std::max(layers, m_asked[k].layer + 1);
                    if (m_asked[k].kind == kSolid && m_asked[k].layer == 0
                        && (m_groups[k].cars && !m_groups[k].after) == cars)
                        addGroup(draw, k);
                }
            /* The track's cut-outs (leaves, fences, lattices) nearest first.  The game gives them farthest first, as
             * blending needs it, but a pixel of theirs is drawn whole or not at all, so that the depth alone says
             * which is seen; the nearest first, the GPU can leave out some of what they hide.  Turning the order
             * round is enough: the groups here, the triangles of each where its indices are written. */
            const std::size_t cutOuts = draw.steps.size();
            const bool nothingAfter = draw.last && far == 1.f;
            addCutOuts(draw, from, to, 0);
            if (nothingAfter)
                takeHidden(draw, cutOuts);
            for (nfs::u32 layer = 1; layer < layers; ++layer)
            {
                for (std::size_t k = from; k < to; ++k)
                    if (m_asked[k].kind == kSolid && m_asked[k].layer == layer)
                        addGroup(draw, k);
                addCutOuts(draw, from, to, layer);
            }
            for (; sky < scene; ++sky)
                addAlone(draw, sky, far, far < 1.f && draw.batches[sky].solid);
            if (nothingAfter)
                addHidden(draw);
            for (std::size_t k = from; k < to; ++k)
                if (m_asked[k].kind >= kBlended)
                    addGroup(draw, k);
        }
    }

    // The cut-outs of a layer, of the groups from `from` to `to`, nearest first.
    void addCutOuts(ThrashDraw& draw, std::size_t from, std::size_t to, nfs::u32 layer)
    {
        for (std::size_t k = to; k-- > from;)
            if (m_asked[k].kind == kCutOuts && m_asked[k].layer == layer)
            {
                addGroup(draw, k);
                if (!m_seen[m_groups[k].head].within)
                    reverse(draw.order.data() + draw.steps.back().indexAt, draw.steps.back().corners);
            }
    }

    void addGroup(ThrashDraw& draw, std::size_t number)
    {
        const Group& group = m_groups[number];
        draw.steps.push_back(group.step);
        draw.steps.back().indexAt = m_at;
        for (nfs::u32 i = group.cars ? group.head : kNone; i != kNone; i = m_seen[i].next)
            if (m_seen[i].car)
                addIndices(draw, i);
        for (nfs::u32 i = group.head; i != kNone; i = m_seen[i].next)
            if (!m_seen[i].car)
                addIndices(draw, i);
        draw.steps.back().end = draw.batches[group.last].end;
        draw.steps.back().corners = m_at - draw.steps.back().indexAt;
    }

    // A batch by itself at a depth of its own, compared with what is there, and left if `leaves`.
    void addAlone(ThrashDraw& draw, std::size_t number, float depth, bool leaves)
    {
        const Batch& batch = draw.batches[number];
        draw.steps.push_back({ batch, m_seen[number].first, batch.end, m_at, m_seen[number].corners, depth });
        Batch& state = draw.steps.back().state;
        state.zTest = true;
        state.zTestAlways = false;
        state.zBuffer = leaves;
        state.levels = 1;  // the sky's or the cabin's, for all the depth it may leave (withLevels)
        addIndices(draw, number);
    }

    void addIndices(ThrashDraw& draw, std::size_t number)
    {
        indices(draw, number, draw.order.data() + m_at);
        m_at += m_seen[number].corners;
    }

    /* A program that cuts pixels away has no early depth test on an Adreno 3xx: a row of trees behind another is
     * shaded whole, and half of what the track's cut-outs shaded was such.  So a large triangle of theirs mostly hidden
     * by nearer ones is drawn after them and the sky, blended: alpha 0 where it is cut, 1 where not.  That is the same
     * picture, and the pixels hidden are never shaded.
     * It leaves no depth, so nothing that is behind it and compares its depth may come later: they are drawn farthest
     * first, and one before which that cannot be told stays with the rest (stepOfHidden).  Not where more is drawn
     * after this draw, or after the view, the mirror's.  How much of it is hidden is a guess, from the rectangles round
     * the triangles and in front of the view (m_front): a wrong one costs time, no pixel.
     * Takes them out of the steps from `from` on, the cut-outs' just added, nearest first; addHidden draws them. */
    void takeHidden(ThrashDraw& draw, std::size_t from)
    {
        m_kept.clear();
        m_large.clear();
        m_hidden.clear();
        m_hiddenSteps.clear();
        for (std::size_t s = from; s < draw.steps.size(); ++s)
        {
            const Step& step = draw.steps[s];
            for (nfs::u32 at = step.indexAt; at != step.indexAt + step.corners; at += 3)
            {
                Large large;
                if (!largeAt(draw, step.state, at, large))
                    continue;
                large.step = nfs::u32(s);
                const float part = 1.f / large.box.size();
                float shown = 1.f;
                Box both;
                for (const Box& front : m_front)
                    if (front.shares(large.box, both))
                        shown -= both.size() * part;
                for (std::size_t k = 0; k < m_kept.size() && shown >= kShown; ++k)
                    if (m_kept[k].shares(large.box, both))
                        shown *= 1.f - kFill * both.size() * part;
                if (shown < kShown)
                    m_large.push_back(large);
                else
                    m_kept.push_back(large.box);
            }
        }
        while (!m_large.empty())
        {
            if (stepOfHidden(draw, m_large.back()))
                m_hidden.push_back(m_large.back());
            m_large.pop_back();
        }
        if (m_hidden.empty())
            return;
        // The rest move up in the order.
        std::size_t next = m_hidden.size();
        m_at = draw.steps[from].indexAt;
        for (std::size_t s = from; s < draw.steps.size(); ++s)
        {
            Step& step = draw.steps[s];
            const nfs::u32 first = step.indexAt, end = first + step.corners;
            step.indexAt = m_at;
            for (nfs::u32 at = first; at != end; at += 3)
            {
                if (next != 0 && m_hidden[next - 1].at == at)
                {
                    --next;
                    continue;
                }
                std::copy_n(draw.order.begin() + at, 3, draw.order.begin() + m_at);
                m_at += 3;
            }
            step.corners = m_at - step.indexAt;
        }
        draw.steps.erase(std::remove_if(draw.steps.begin() + std::ptrdiff_t(from), draw.steps.end(),
                                        [](const Step& step) { return step.corners == 0; }),
                         draw.steps.end());
    }

    /* Finds `large` a step of the hidden, after those of m_hidden, all that go so far, that are behind it on its
     * place; false where it stays, for one of those is not behind it all over, or something that is drawn after the
     * cut-outs is not in front of it. */
    bool stepOfHidden(const ThrashDraw& draw, Large& large)
    {
        Box both;
        for (const Later& later : m_later)
            if (later.box.shares(large.box, both)
                && !(least(large.depth, large.across, large.down, both) - kAddedPassBias > later.farthest))
                return false;
        std::size_t to = 0;
        for (const Large& far : m_hidden)
        {
            if (!far.box.shares(large.box, both))
                continue;
            const bool oneQuad = far.corners[0] == large.corners[2] && far.corners[2] == large.corners[0];
            // By a step at least: two in one plane come out a little apart, whichever way the rounding goes.
            if (!oneQuad
                && !(least(far.depth - large.depth, far.across - large.across, far.down - large.down, both)
                     > kAddedPassBias))
                return false;
            to = std::max(to, std::size_t(far.step));
        }
        const Step& own = draw.steps[large.step];
        while (to < m_hiddenSteps.size() && !sameState(m_hiddenSteps[to].state, own.state))
            ++to;
        if (to == m_hiddenSteps.size())
        {
            m_hiddenSteps.push_back(own);
            m_hiddenSteps.back().corners = 0;
        }
        Step& step = m_hiddenSteps[to];
        step.first = std::min(step.first, own.first);
        step.end = std::max(step.end, own.end);
        step.corners += 3;
        if (!step.state.fogged)
            step.state.fogColor = own.state.fogColor;
        step.state.fogged = step.state.fogged || own.state.fogged;
        step.state.white = step.state.white && own.state.white;
        large.step = nfs::u32(to);
        return true;
    }

    void addHidden(ThrashDraw& draw)
    {
        for (std::size_t s = 0; s < m_hiddenSteps.size(); ++s)
        {
            draw.steps.push_back(m_hiddenSteps[s]);
            draw.steps.back().indexAt = m_at;
            draw.steps.back().state.zBuffer = false;
            for (const Large& large : m_hidden)
                if (large.step == s)
                {
                    std::copy_n(large.corners, 3, draw.order.begin() + m_at);
                    m_at += 3;
                }
        }
    }

    // The least a plane over the picture has within a box.
    static float least(float depth, float across, float down, const Box& box)
    {
        return depth + std::min(across * box.x0, across * box.x1) + std::min(down * box.y0, down * box.y1);
    }

    // The triangle whose indices are at `at` of the draw's order, if it is one of kLeast pixels or more.
    static bool largeAt(const ThrashDraw& draw, const Batch& batch, nfs::u32 at, Large& out)
    {
        std::copy_n(draw.order.begin() + at, 3, out.corners);
        const ThrashVertex &a = draw.vertices[out.corners[0]], &b = draw.vertices[out.corners[1]],
                           &c = draw.vertices[out.corners[2]];
        const float bx = b.x - a.x, by = b.y - a.y, bz = b.z - a.z, cx = c.x - a.x, cy = c.y - a.y, cz = c.z - a.z;
        const float twice = bx * cy - cx * by;
        if (!(std::fabs(twice) >= 2.f * kLeast && std::fabs(twice) < 1e8f))
            return false;
        const Box window = windowOf(draw, batch);
        const Box box = { std::min({ a.x, b.x, c.x }), std::min({ a.y, b.y, c.y }), std::max({ a.x, b.x, c.x }),
                          std::max({ a.y, b.y, c.y }) };
        if (!box.shares(window, out.box))
            return false;
        out.at = at;
        out.across = (bz * cy - cz * by) / twice;
        out.down = (cz * bx - bz * cx) / twice;
        out.depth = a.z - out.across * a.x - out.down * a.y;
        return true;
    }

    // A group's triangles, the last one first, each as it was.
    static void reverse(nfs::u16* corners, nfs::u32 count)
    {
        for (nfs::u32 low = 0, high = count; low + 3 < high; low += 3)
        {
            high -= 3;
            std::swap_ranges(corners + low, corners + low + 3, corners + high);
        }
    }

    /* A batch's indices into `out`: a triangle's three vertices as they lie, a quad's a b c and c d a, the order
     * both were drawn in as two triangles, a run's its own. */
    void indices(const ThrashDraw& draw, std::size_t number, nfs::u16* out) const
    {
        const Batch& batch = draw.batches[number];
        const nfs::u32 end = batch.end;
        nfs::u32 at = m_seen[number].first;
        const nfs::u32* quad = draw.quads.data() + m_seen[number].quad;
        const nfs::u32* const quadEnd = draw.quads.data() + batch.quadEnd;
        const ThrashRenderer::Run* run = draw.runs.data() + m_seen[number].run;
        const ThrashRenderer::Run* const runEnd = draw.runs.data() + batch.runEnd;
        // Several numbers at once, the first in the lowest bits: that is where a phone's and a PC's memory begins.
        const auto put = [&out](auto numbers) {
            std::memcpy(out, &numbers, sizeof numbers);
            out += sizeof numbers / sizeof *out;
        };
        // Quads alone, as most of the track is: nothing is asked of where the next begins.
        if (run == runEnd && nfs::u32(quadEnd - quad) * 4 == end - at)
        {
            nfs::u64 first = at * 0x0001000100010001ull + 0x0002000200010000ull;
            nfs::u32 second = at * 0x00010001u + 0x00000003u;
            for (; at != end; at += 4, first += 0x0004000400040004ull, second += 0x00040004u)
            {
                put(first);
                put(second);
            }
        }
        // A run whose corners were all there already has none of its own: it may stand at the batch's end.
        while (at != end || run != runEnd)
        {
            if (run != runEnd && run->first == at)
            {
                const nfs::u32* const from = draw.indices.data() + run->indexFirst;
                const std::size_t count = run->indexEnd - run->indexFirst;
                for (std::size_t i = 0; i < count; ++i)
                    out[i] = nfs::u16(from[i]);
                out += count;
                at = run->end;
                ++run;
                continue;
            }
            if (quad != quadEnd && *quad == at)
            {
                put(at * 0x0001000100010001ull + 0x0002000200010000ull);
                put(at * 0x00010001u + 0x00000003u);
                at += 4;
                ++quad;
                continue;
            }
            // Triangles, as far as the next of the others.
            const nfs::u32 until = std::min(quad != quadEnd ? *quad : end, run != runEnd ? run->first : end);
            for (; at != until; at += 3)
            {
                put(at * 0x00010001u + 0x00010000u);
                put(nfs::u16(at + 2));
            }
        }
    }

    // Kept from one draw to the next for the room they have.
    std::vector<Seen> m_seen;
    std::vector<Window> m_windows;  // the batches', each once
    std::size_t m_opaqueEnd = 0;    // one past the last opaque batch
    bool m_anyCover = false;
    std::vector<Cover> m_covers;  // drawn before all others but the mirror
    std::vector<nfs::u32> m_under;  // mirrorOf's
    std::vector<nfs::u32> m_laid;  // findAgain's: the batches others are laid on, by Seen::laid
    std::vector<Place> m_places;   // findAgain's: the polygons' keys, each where its bits say or in the next free
    nfs::u32 m_placedFrom = 1;     // Place::by of the next draw's first batch
    std::vector<Group> m_groups;
    std::vector<Asked> m_asked;  // by the groups' numbers
    std::vector<Box> m_front;    // the covers' rectangles and the mirror's window: nothing is seen behind them
    std::vector<Later> m_later;
    // takeHidden's: the large triangles that stay, those that look hidden, and those drawn last, farthest first
    std::vector<Box> m_kept;
    std::vector<Large> m_large, m_hidden;
    std::vector<Step> m_hiddenSteps;
    nfs::u32 m_at = 0;           // where the next indices go
};

/* The headlights' light is the road's and the walls' own triangles drawn again, added on, a step nearer than they lie
 * (kAddedPassBias).  But the GPU puts a corner at the nearest of the places it tells apart, 16 to a pixel on an Adreno
 * 3xx, and the depth goes along: near the car the road's changes by fifty steps from one row to the next, a wall's
 * beside it by as much from one column to the next, and a corner moved by a 16th of a pixel moves it by three.  The
 * light and what it lies on have the same corners and yet are not always moved alike: each corner goes out times its w,
 * the light's its own, and divided by that again it may differ in the last bit, which is enough between two places; and
 * where the light is cut to its spot (Trimmer) its corners are new.  Then a whole triangle of light was under the wall
 * for a frame, and there again in the next one.
 * So each of its triangles comes nearer by what its depth changes over such a move, at most by all the triangle's, where
 * it is seen from the side (bring).  A corner two triangles share takes the more of theirs.  Only what leaves no depth:
 * nothing is compared with it.  What of it reaches into the cabin or the mirror, where they are drawn first (DrawPlan),
 * comes no nearer than the main view begins, for they are right before that: held so once it is trimmed (hold), or the
 * new corners would lie on a triangle bent back, under the road again. */
class Nearer
{
public:
    void bring(ThrashDraw& draw)
    {
        const float move = s_cornerMoves;
        for (ThrashRenderer::Step& step : draw.steps)
        {
            if (!addedOn(step.state) || step.state.zBuffer)
                continue;
            const nfs::u16* const order = draw.order.data() + step.indexAt;
            if (m_by.size() < step.end)
                m_by.resize(step.end, 0.f);
            for (nfs::u32 at = 0; at != step.corners; at += 3)
            {
                const float by = of(draw.vertices[order[at]], draw.vertices[order[at + 1]],
                                    draw.vertices[order[at + 2]], move);
                for (nfs::u32 i = at; i != at + 3; ++i)
                    m_by[order[i]] = std::max(m_by[order[i]], by);
            }
            for (nfs::u32 at = 0; at != step.corners; ++at)
            {
                float& z = draw.vertices[order[at]].z;
                step.held = step.held || z >= kMainDepth;
                z -= std::exchange(m_by[order[at]], 0.f);
            }
        }
    }

    void hold(ThrashDraw& draw, const DrawPlan& plan)
    {
        for (const ThrashRenderer::Step& step : draw.steps)
            for (nfs::u32 at = step.indexAt; step.held && at != step.indexAt + step.corners; at += 3)
                if (const nfs::u16* const corners = draw.order.data() + at; plan.reachesFront(draw, corners))
                    for (int i = 0; i < 3; ++i)
                    {
                        float& z = draw.vertices[corners[i]].z;
                        z = std::max(z, kMainDepth);
                    }
    }

private:
    // The nearest of the main view's depths, a fifth of them all (simviews::viewPass); the mirror's are before it.
    static constexpr float kMainDepth = 0.2f * 65536.f;

    static float of(const ThrashVertex& a, const ThrashVertex& b, const ThrashVertex& c, float move)
    {
        const float bx = b.x - a.x, by = b.y - a.y, bz = b.z - a.z, cx = c.x - a.x, cy = c.y - a.y, cz = c.z - a.z;
        const float change = (std::fabs(bz * cy - cz * by) + std::fabs(cz * bx - bz * cx)) * move;
        const float twice = std::fabs(bx * cy - cx * by), most = std::max({ 0.f, bz, cz }) - std::min({ 0.f, bz, cz });
        return change < twice * most ? change / twice : change >= 0.f && most < 65536.f ? most : 0.f;  // 0 for a NaN
    }

    std::vector<float> m_by;  // by the draw's vertices, 0 but for the step at hand; kept for the room it has
};

/* What is blended and mostly not seen, cut down to where it is.  The stars are a texture with some fifty lit texels,
 * laid over all of the sky; the headlights' light is a spot, laid on whole pieces of the road, the nearest of them half
 * the picture.  A fifth of what a race at night shaded was such: alpha under the alpha test's, added to what was there
 * as nothing at all.
 *
 * So the finisher looks through each texture with holes as it comes (learn) for the parts of it that can pass the
 * test, and its triangles are drawn as their pieces over those, where that is the lesser work (cut).  What is left out
 * has no pixel that passes, by the texture's alpha alone, whatever its colour and its fog.  All a corner has goes in
 * straight lines over the picture, so that a piece's corners are found on the triangle's sides, and its pixels are the
 * triangle's, but for the last bit of a colour.
 *
 * A side that one triangle has a new corner on and the next one has not is no longer one line to the GPU: a pixel of it
 * would now and then be drawn twice or not at all.  So all of a texture's triangles in a view are cut, or none, two
 * that meet at the same places, and only a texture with nothing to see at its edges, where another's triangle may go
 * on.  The clouds and the hills, which do go on so, are drawn whole.
 *
 * Only what is drawn without leaving a depth, and where its own does not matter to the last bit: at a depth all its own
 * like the sky, comparing none, or added, a step nearer than the road it lies on (kAddedPassBias).  A shadow, a polygon
 * laid on another corner on corner, stays whole.
 *
 * And what does leave its depth but faces the eye, the sprites added to the picture above all (round): such has one
 * depth all over, so a piece of it has that very depth.  Round things on squares, about half of whose pixels are under
 * the test, and each is shaded whole on an Adreno 3xx, whose depth cannot stop a program that cuts pixels.  So their
 * corners are cut off, eight sides left of four.  Of a puff of smoke there is little to take: the game lays it on the
 * inside of its texture. */
class Trimmer
{
public:
    // The texture that is now on `layer` of `page`, one level of it, as the GPU is given it.
    void learn(nfs::u32 page, nfs::u32 layer, nfs::u32 size, TextureFormat format, const std::vector<nfs::u8>& texels)
    {
        if (m_pages.size() <= page)
            m_pages.resize(page + 1);
        if (m_pages[page].size() <= layer)
            m_pages[page].resize(layer + 1);
        std::unique_ptr<Seen>& seen = m_pages[page][layer];
        seen = std::make_unique<Seen>();
        if (!look(size, format, texels, *seen))
            seen.reset();
        if (m_rounds.size() <= page)
            m_rounds.resize(page + 1);
        if (m_rounds[page].size() <= layer)
            m_rounds[page].resize(layer + 1);
        m_rounds[page][layer] = s_cutsRounds && size <= kMostRound ? roundOf(size, format, texels) : nullptr;
    }

    // Every texture forgotten.
    void forget()
    {
        m_pages.clear();
        m_rounds.clear();
    }

    void cut(ThrashDraw& draw)
    {
        if (draw.alphaTestRef * 255.f < float(kLit) - 0.5f || !worthALook(draw))
            return;
        // Every triangle's pieces first, their new corners behind the draw's, and what each texture's would save.
        m_vertices = draw.vertices;
        m_next = draw.vertexCount;
        m_pieces.clear();
        for (Row& row : m_rows)
        {
            Tally& tally = m_tallies[row.tally];
            row.piece = nfs::u32(m_pieces.size());
            for (nfs::u32 at = row.first; at != row.end && tally.cut; at += 3)
                tally.cut = pieces(draw, draw.steps[row.step].state, *tally.seen, draw.order.data() + at, tally.saved);
            row.pieceEnd = nfs::u32(m_pieces.size());
        }
        bool any = false;
        for (const Tally& tally : m_tallies)
            any = any || tally.cut;
        if (!any || 2 * draw.order.size() + m_pieces.size() > ThrashRenderer::s_maxCorners)
            return;
        draw.vertexCount = m_next;
        bool emptied = false;
        // Each step anew that has a row cut: its pieces, and between them what is left whole.
        for (std::size_t r = 0; r < m_rows.size();)
        {
            const nfs::u32 number = m_rows[r].step;
            Step& step = draw.steps[number];
            nfs::u32 whole = step.indexAt;
            bool changed = false;
            m_out.clear();
            for (; r < m_rows.size() && m_rows[r].step == number; ++r)
            {
                const Row& row = m_rows[r];
                if (!m_tallies[row.tally].cut)
                    continue;
                m_out.insert(m_out.end(), draw.order.begin() + whole, draw.order.begin() + row.first);
                m_out.insert(m_out.end(), m_pieces.begin() + row.piece, m_pieces.begin() + row.pieceEnd);
                whole = row.end;
                changed = true;
            }
            if (!changed)
                continue;
            m_out.insert(m_out.end(), draw.order.begin() + whole,
                         draw.order.begin() + step.indexAt + step.corners);
            step.indexAt = nfs::u32(draw.order.size());
            step.corners = nfs::u32(m_out.size());
            for (const nfs::u32 vertex : m_out)
                step.end = std::max(step.end, vertex + 1);
            draw.order.insert(draw.order.end(), m_out.begin(), m_out.end());
            emptied = emptied || m_out.empty();
        }
        if (emptied)
            draw.steps.erase(std::remove_if(draw.steps.begin(), draw.steps.end(),
                                            [](const Step& step) { return step.corners == 0; }),
                             draw.steps.end());
    }

    /* The corners of what is round cut off: of the steps blended and cut by the test that leave their depth, each run
     * of triangles with a side in common, a quad's two, that lies at one depth and has one alpha, where that saves more
     * than its new corners cost. */
    void round(ThrashDraw& draw)
    {
        if (!s_cutsRounds || draw.alphaTestRef * 255.f < float(kLit) - 0.5f)
            return;
        m_vertices = draw.vertices;
        for (Step& step : draw.steps)
        {
            const Batch& state = step.state;
            if (!blended(state) || !state.mayKill || !state.zTest || !(state.zBuffer || step.freed) || state.chromaKey
                || state.cutOut || state.levels != 1 || state.page >= m_rounds.size() || step.depthOnly)
                continue;
            const auto& page = m_rounds[state.page];
            m_out.clear();
            const nfs::u32 end = step.indexAt + step.corners;
            nfs::u32 whole = step.indexAt;  // what is left whole from here on is not in m_out yet: nearly always all
            nfs::u32 slanted = 0;           // the end of the last triangle told by the first question, most of them
            for (nfs::u32 at = step.indexAt, next; at != end; at = next)
            {
                const ThrashVertex& one = draw.vertices[draw.order[at]];
                next = at + 3;
                // Does it face the eye, and is not the side of one that does not?
                if (one.oow != draw.vertices[draw.order[at + 1]].oow || one.oow != draw.vertices[draw.order[at + 2]].oow
                    || (slanted == at && at != step.indexAt && joined(draw, at - 3, at)))
                {
                    slanted = next;
                    continue;
                }
                const nfs::u8 layer = one.layerFog[0];
                if (layer >= page.size() || !page[layer])
                    continue;
                while (next != end && joined(draw, at, next))
                    next += 3;
                const nfs::u32 room = draw.vertexCount;
                m_pieces.clear();
                if (!cornersOff(draw, page, at, next))
                {
                    draw.vertexCount = room;
                    continue;
                }
                m_out.insert(m_out.end(), draw.order.begin() + whole, draw.order.begin() + at);
                m_out.insert(m_out.end(), m_pieces.begin(), m_pieces.end());
                whole = next;
            }
            if (whole == step.indexAt)
                continue;
            m_out.insert(m_out.end(), draw.order.begin() + whole, draw.order.begin() + end);
            if (draw.order.size() + m_out.size() > ThrashRenderer::s_maxCorners)
                continue;
            step.indexAt = nfs::u32(draw.order.size());
            step.corners = nfs::u32(m_out.size());
            step.end = std::max(step.end, draw.vertexCount);
            draw.order.insert(draw.order.end(), m_out.begin(), m_out.end());
        }
        draw.steps.erase(std::remove_if(draw.steps.begin(), draw.steps.end(),
                                        [](const Step& step) { return step.corners == 0; }),
                         draw.steps.end());
    }

private:
    using Batch = ThrashRenderer::Batch;
    using Step = ThrashRenderer::Step;

    // The largest texture looked at for what is round, and the least run of triangles asked about, in pixels: smaller
    // ones cost the processor more than they spare the GPU.
    static constexpr nfs::u32 kMostRound = 128;
    static constexpr float kLeastRound = 4000.f;
    /* What of a texture has an alpha of 16 times `level` or more, by eight sides: how far it goes right, left, down,
     * up, and to the four corners, in the game's coordinates, the filter's reach with it. */
    struct Round
    {
        float most[16][8];
    };
    static constexpr float kAcross8[8] = { 1.f, -1.f, 0.f, 0.f, 1.f, -1.f, 1.f, -1.f };
    static constexpr float kDown8[8] = { 0.f, 0.f, 1.f, -1.f, 1.f, -1.f, -1.f, 1.f };

    // The least alpha a texel can be seen with, of 255: the game's alpha test takes what is above 16 (setAlphaTestRef).
    static constexpr nfs::u32 kLit = 16;
    // What a piece costs besides its pixels, in pixels: its corners, twice over on a GPU that draws in tiles.
    static constexpr float kPiece = 150.f;
    // And one corner more of a polygon, with the triangle it makes.
    static constexpr float kCorner = 40.f;
    // Two parts of a texture this few texels apart are one.
    static constexpr float kApart = 64.f;
    static constexpr std::size_t kMostParts = 32;
    // How many repeats of a texture from its own a triangle may lie, and over how many.
    static constexpr float kRepeats = 1024.f, kAcross = 8.f;

    // A part of a texture, in the game's coordinates, 256 to a repeat, and its highest alpha.
    struct Part
    {
        float s0, t0, s1, t1;
        nfs::u32 alpha;

        bool meets(const Part& other, float across = 0.f, float down = 0.f) const
        {
            return s0 < other.s1 + across && other.s0 + across < s1 && t0 < other.t1 + down && other.t0 + down < t1;
        }
        float size() const { return (s1 - s0) * (t1 - t0); }
        Part with(const Part& other) const
        {
            return { std::min(s0, other.s0), std::min(t0, other.t0), std::max(s1, other.s1), std::max(t1, other.t1),
                     std::max(alpha, other.alpha) };
        }
    };
    struct Seen
    {
        std::vector<Part> parts;  // none: nothing of it is
        bool toEdge = false;      // some of it at the texture's edge: only for a texture that repeats
    };

    /* For the draw at hand, a texture in one view, which its window tells: what cutting its triangles saves, in pixels,
     * all of theirs to begin with, and whether they are cut. */
    struct Tally
    {
        const Seen* seen;
        nfs::u32 window[4];
        nfs::u32 triangles;
        float saved;
        bool cut;
    };
    /* Triangles of one step and one texture, by their indices' places in the order, one after another; the number of
     * their tally, and where their pieces are in m_pieces. */
    struct Row
    {
        nfs::u32 step, tally, first, end, piece, pieceEnd;
    };

    /* A corner of a piece: all that goes in a straight line over the picture, the fog too once it is times oow (it goes
     * along the depth, g_vertexShader); `vertex` the draw's, or kNew. */
    static constexpr nfs::u32 kNew = ~0u;
    struct Corner
    {
        float place[4];  // x, y, z, oow
        float colour[4];
        float u, v, fog;
        nfs::u32 vertex;
    };
    // Four numbers worked on at once, in NEON or SSE.
    typedef float Four __attribute__((vector_size(16)));
    static Four four(const float (&of)[4])
    {
        Four out;
        std::memcpy(&out, of, sizeof(out));
        return out;
    }
    static void store(float (&to)[4], Four from) { std::memcpy(to, &from, sizeof(from)); }

    // What of a texture is seen; false where it is to be drawn whole.
    static bool look(nfs::u32 size, TextureFormat format, const std::vector<nfs::u8>& texels, Seen& seen)
    {
        const std::size_t bytes = format == TF_ARGB_8888 ? 4 : 2;
        if (format == TF_RGB_565 || texels.size() != std::size_t(size) * size * bytes)
            return false;
        // One texel in the game's coordinates; the filter takes a texel's colour to the middles of those round it.
        const float texel = 256.f / float(size), reach = 0.5f + 1.f / 16.f;
        nfs::u32 lit = 0, x0 = size, y0 = size, x1 = 0, y1 = 0, most = 0;
        const auto partOf = [&](nfs::u32 left, nfs::u32 top, nfs::u32 right, nfs::u32 bottom, nfs::u32 alpha) {
            return Part{ (float(left) - reach) * texel, (float(top) - reach) * texel,
                         (float(right + 1) + reach) * texel, (float(bottom + 1) + reach) * texel, alpha };
        };
        bool few = true;
        for (nfs::u32 y = 0; y < size; ++y)
            for (nfs::u32 x = 0; x < size; ++x)
            {
                const nfs::u32 alpha = alphaOf(texels.data() + (std::size_t(y) * size + x) * bytes, format);
                if (alpha < kLit)
                    continue;
                ++lit;
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = y;
                most = std::max(most, alpha);
                few = few && lit * 8 <= size * size
                      && add(seen.parts, partOf(x, y, x, y, alpha), kApart * texel * texel);
                if (!few && (x0 == 0 || y0 == 0 || x1 == size - 1 || y1 == size - 1))
                    return false;
            }
        seen.toEdge = lit != 0 && (x0 == 0 || y0 == 0 || x1 == size - 1 || y1 == size - 1);
        if (few && apart(seen.parts))
            return true;
        seen.parts.assign(1, partOf(x0, y0, x1, y1, most));
        return !seen.toEdge;
    }

    static nfs::u32 alphaOf(const nfs::u8* texel, TextureFormat format)
    {
        return format == TF_ARGB_8888   ? texel[3]
               : format == TF_ARGB_4444 ? (texel[1] >> 4) * 17u
                                        : (texel[0] & 1) * 255u;
    }

    // A texture's Round; none for one opaque at its corners, which has nothing to cut off.
    static std::unique_ptr<Round> roundOf(nfs::u32 size, TextureFormat format, const std::vector<nfs::u8>& texels)
    {
        const std::size_t bytes = format == TF_ARGB_8888 ? 4 : 2;
        if (format == TF_RGB_565 || texels.size() != std::size_t(size) * size * bytes)
            return nullptr;
        constexpr float kNone = -1e9f;
        auto round = std::make_unique<Round>();
        std::fill(&round->most[0][0], &round->most[0][0] + 16 * 8, kNone);
        // A texel round the texture as well, which a repeated one is filtered with at its edges.
        const int last = int(size) - 1;
        for (int y = -1; y <= last + 1; ++y)
            for (int x = -1; x <= last + 1; ++x)
            {
                const std::size_t at = std::size_t(y & last) * size + std::size_t(x & last);
                const nfs::u32 level = alphaOf(texels.data() + at * bytes, format) >> 4;
                float (&most)[8] = round->most[level];
                for (int i = 0; level != 0 && i < 8; ++i)
                    most[i] = std::max(most[i], (float(x) + 0.5f) * kAcross8[i] + (float(y) + 0.5f) * kDown8[i]);
            }
        for (int level = 14; level > 0; --level)
            for (int i = 0; i < 8; ++i)
                round->most[level][i] = std::max(round->most[level][i], round->most[level + 1][i]);
        std::copy_n(round->most[1], 8, round->most[0]);
        const float whole = float(size);
        if (round->most[1][4] >= 2.f * whole - 2.f && round->most[1][5] >= -2.f && round->most[1][6] >= whole - 2.f
            && round->most[1][7] >= whole - 2.f)
            return nullptr;
        // The filter takes a texel's alpha up to a texel from its middle, each way; a sixteenth for the GPU's rounding.
        for (auto& most : round->most)
            for (int i = 0; i < 8; ++i)
                most[i] = (most[i] + (1.f + 1.f / 16.f) * (i < 4 ? 1.f : 2.f)) * (256.f / whole);
        return round;
    }

    static bool near(const ThrashVertex& a, const ThrashVertex& b)
    {
        return std::fabs(a.x - b.x) + std::fabs(a.y - b.y) < 1.f / 64.f;
    }

    /* Whether the triangle whose corners begin at `at` in the draw's order has a side in common with one of the last few
     * from `from` on, near enough: a quad's two cut at the screen's edge have it worked out twice. */
    static bool joined(const ThrashDraw& draw, nfs::u32 from, nfs::u32 at)
    {
        // Nearly always told by the depth: each sprite has its own, and what differs in it is not cut.
        const nfs::u16* const own = draw.order.data() + at;
        const float oow = draw.vertices[draw.order[from]].oow;
        if ((draw.vertices[own[0]].oow == oow) + (draw.vertices[own[1]].oow == oow) + (draw.vertices[own[2]].oow == oow) < 2)
            return false;
        for (nfs::u32 other = at, tries = 0; other != from && tries < 6; ++tries)
        {
            other -= 3;
            const nfs::u16* const its = draw.order.data() + other;
            int same = 0;
            for (int i = 0; i < 3; ++i)
                same += own[i] == its[0] || own[i] == its[1] || own[i] == its[2];
            if (same >= 2)
                return true;
            same = 0;
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 3; ++k)
                    same += near(draw.vertices[own[i]], draw.vertices[its[k]]);
            if (same >= 2)
                return true;
        }
        return false;
    }

    // round's, for the triangles from `from` to `to`: put to m_pieces without their corners; false where they are to stay.
    bool cornersOff(ThrashDraw& draw, const std::vector<std::unique_ptr<Round>>& page, nfs::u32 from, nfs::u32 to)
    {
        // By itself, a triangle may lie on another that is not known here: a new corner on their side would tear it.
        if (to - from == 3)
            return false;
        const ThrashVertex& one = draw.vertices[draw.order[from]];
        const Round* const round = page[one.layerFog[0]].get();  // there is one: more than one triangle joined
        if (!(one.oow > 1e-9f && one.oow < 1e9f))
            return false;
        float saved = 0.f;  // their area, in pixels; the small ones, most of all, go no further
        for (nfs::u32 at = from; at != to; at += 3)
        {
            const ThrashVertex &a = draw.vertices[draw.order[at]], &b = draw.vertices[draw.order[at + 1]],
                               &c = draw.vertices[draw.order[at + 2]];
            saved += std::fabs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) * 0.5f;
        }
        if (!(saved >= kLeastRound))
            return false;
        // What of the texture passes the test, the corners' alpha being what it is.
        const nfs::u32 alpha = one.color >> 24;
        const float least = draw.alphaTestRef * (255.f * 255.f * 0.999f);
        const int level = std::min(int(least / float(std::max(alpha, 1u))) >> 4, 15);
        // Twice how far from the texture's middle a corner may be: what is laid beyond its edges repeats it, and stays.
        const float inside = 257.f * one.oow;
        float laid = 0.f;                                   // their area on the texture
        float far[4] = { -1e30f, -1e30f, -1e30f, -1e30f };  // how far they go there: right, left, down, up
        for (nfs::u32 at = from; at != to; at += 3)
        {
            const ThrashVertex* a[3];
            for (int i = 0; i < 3; ++i)
            {
                const ThrashVertex& v = *(a[i] = draw.vertices + draw.order[at + i]);
                if (v.z != one.z || v.oow != one.oow || v.color >> 24 != alpha || v.layerFog[0] != one.layerFog[0]
                    || !(std::fabs(v.u * 2.f - 256.f * one.oow) < inside)
                    || !(std::fabs(v.v * 2.f - 256.f * one.oow) < inside))
                    return false;
                far[0] = std::max(far[0], v.u);
                far[1] = std::max(far[1], -v.u);
                far[2] = std::max(far[2], v.v);
                far[3] = std::max(far[3], -v.v);
            }
            laid += std::fabs((a[1]->u - a[0]->u) * (a[2]->v - a[0]->v) - (a[2]->u - a[0]->u) * (a[1]->v - a[0]->v)) * 0.5f;
        }
        if (!(laid > 0.f))
            return false;
        /* The sides worth a cut: one that goes in less than a pixel takes next to nothing, and at a quad's two sharp
         * corners it leaves a side as short. */
        float most[8];
        bool cuts[8], any = false;
        for (int i = 0; i < 8; ++i)
        {
            most[i] = round->most[level][i] * one.oow;
            const float in = (i < 4 ? far[i] : far[i & 1] + far[i == 5 || i == 6 ? 3 : 2]) - most[i];
            cuts[i] = in > 0.f && in * in * saved > (i < 4 ? 1.f : 2.f) * laid;
            if (i < 4 && cuts[i])
                far[i] = most[i];
            any = any || cuts[i];
        }
        if (!any)
            return false;
        for (nfs::u32 at = from; at != to; at += 3)
        {
            Corner a[12], other[12];
            for (int i = 0; i < 3; ++i)
                a[i] = cornerOf(draw.vertices[draw.order[at + i]], draw.order[at + i]);
            int count = 3;
            bool touched = false;
            for (int i = 0; i < 8 && count >= 3; ++i)
            {
                const float across = -kAcross8[i], down = -kDown8[i], limit = most[i];
                const auto past = [=](const Corner& c) { return c.u * across + c.v * down + limit; };
                if (!cuts[i] || std::all_of(a, a + count, [&](const Corner& c) { return past(c) >= 0.f; }))
                    continue;
                count = side(a, count, past, other);
                std::copy(other, other + count, a);
                touched = true;
            }
            // Two cuts that meet on the quad's own diagonal give their corner twice.  What none of them touched stays,
            // however thin.
            int kept = touched ? 0 : count;
            for (int i = kept; i < count; ++i)
            {
                const Corner& before = a[kept ? kept - 1 : count - 1];
                if (std::fabs(a[i].place[0] - before.place[0]) + std::fabs(a[i].place[1] - before.place[1]) >= 1.f / 64.f)
                    a[kept++] = a[i];
            }
            count = kept;
            if (count < 3)
                continue;
            /* A sliver among its triangles may turn over as the GPU puts its corners to the places it has
             * (s_cornerMoves), and a pixel under it is drawn twice, a bright dot in an added light: whole, then. */
            for (int i = 2; i < count; ++i)
                if ((count > 3 || a[0].vertex == kNew || a[1].vertex == kNew || a[2].vertex == kNew)
                    && !broad(a[0], a[i - 1], a[i]))
                    return false;
            saved -= size(a, count) + float(count - 3) * kCorner;
            if (!(saved > 0.f) || draw.vertexCount + nfs::u32(count) > ThrashRenderer::s_maxVertices)
                return false;
            m_next = draw.vertexCount;
            for (int i = 0; i < count; ++i)
                if (a[i].vertex == kNew)
                    a[i].vertex = put(a[i], one.layerFog[0]);
            draw.vertexCount = m_next;
            for (int i = 2; i < count; ++i)
                m_pieces.insert(m_pieces.end(), { nfs::u16(a[0].vertex), nfs::u16(a[i - 1].vertex), nfs::u16(a[i].vertex) });
        }
        return true;
    }

    // Whether a triangle is a quarter of a pixel high or more on its longest side: a corner moves by a 16th at most.
    static bool broad(const Corner& a, const Corner& b, const Corner& c)
    {
        const float bx = b.place[0] - a.place[0], by = b.place[1] - a.place[1];
        const float cx = c.place[0] - a.place[0], cy = c.place[1] - a.place[1];
        const float twice = bx * cy - cx * by;
        const float longest = std::max({ bx * bx + by * by, cx * cx + cy * cy,
                                         (cx - bx) * (cx - bx) + (cy - by) * (cy - by) });
        return twice * twice >= longest * (1.f / 16.f);
    }

    static Corner cornerOf(const ThrashVertex& v, nfs::u32 number)
    {
        return { { v.x, v.y, v.z, v.oow },
                 { float(v.color & 0xff), float(v.color >> 8 & 0xff), float(v.color >> 16 & 0xff),
                   float(v.color >> 24) }, v.u, v.v, float(v.layerFog[2]) * v.oow, number };
    }

    // A texel put to the parts it meets or nearly does, which it may join; false where there are too many of them.
    static bool add(std::vector<Part>& parts, Part own, float apart)
    {
        for (std::size_t i = 0; i < parts.size();)
        {
            const Part both = parts[i].with(own);
            if (!parts[i].meets(own) && both.size() > parts[i].size() + own.size() + apart)
            {
                ++i;
                continue;
            }
            own = both;
            parts[i] = parts.back();
            parts.pop_back();
            i = 0;
        }
        parts.push_back(own);
        return parts.size() <= kMostParts;
    }

    // Whether no part lies on another, or on one of the next repeat's: what lies on two would be drawn twice.
    static bool apart(const std::vector<Part>& parts)
    {
        for (const Part& a : parts)
            for (const Part& b : parts)
                for (const float across : { -256.f, 0.f, 256.f })
                    for (const float down : { -256.f, 0.f, 256.f })
                        if ((&a != &b || across != 0.f || down != 0.f) && a.meets(b, across, down))
                            return false;
        return true;
    }

    // The number of a texture's tally in a step's view; the last one asked for is nearly always the one.
    nfs::u32 tallyOf(const Step& step, const Seen* seen)
    {
        const Batch& state = step.state;
        const nfs::u32 window[4] = { state.clipMinX, state.clipMinY, state.clipMaxX, state.clipMaxY };
        const auto same = [&](const Tally& tally) {
            return tally.seen == seen && std::equal(window, window + 4, tally.window);
        };
        if (m_last < m_tallies.size() && same(m_tallies[m_last]))
            return nfs::u32(m_last);
        m_last = std::size_t(std::find_if(m_tallies.begin(), m_tallies.end(), same) - m_tallies.begin());
        if (m_last == m_tallies.size())
            m_tallies.push_back({ seen, { window[0], window[1], window[2], window[3] }, 0, 0.f, false });
        return nfs::u32(m_last);
    }

    /* Whether any texture's triangles are so large that cutting them may pay: those are marked `cut`.  And the rows of
     * one texture's triangles that may be cut (m_rows), of the steps that may: it is looked up once for all of a row. */
    bool worthALook(const ThrashDraw& draw)
    {
        m_tallies.clear();
        m_rows.clear();
        for (std::size_t number = 0; number < draw.steps.size(); ++number)
        {
            const Step& step = draw.steps[number];
            const Batch& state = step.state;
            const bool compares = state.zTest && !state.zTestAlways && step.depth == 0.f;
            if (!blended(state) || !state.mayKill || state.chromaKey || state.cutOut || state.levels != 1
                || (state.zTest && state.zBuffer) || (compares && state.alphaBlend) || state.page >= m_pages.size())
                continue;
            const auto& page = m_pages[state.page];
            const nfs::u16* const order = draw.order.data();
            const auto layerAt = [&](nfs::u32 at) { return draw.vertices[order[at]].layerFog[0]; };
            for (nfs::u32 at = step.indexAt, end = at + step.corners; at != end;)
            {
                const nfs::u32 first = at;
                const nfs::u8 layer = layerAt(at);
                const Seen* const seen = layer < page.size() ? page[layer].get() : nullptr;
                if (!seen || (seen->toEdge && !(state.wrapS && state.wrapT)))
                {
                    // Drawn whole.
                    do
                        at += 3;
                    while (at != end && layerAt(at) == layer);
                    continue;
                }
                const nfs::u32 of = tallyOf(step, seen);
                Tally& tally = m_tallies[of];
                do
                {
                    const ThrashVertex &a = draw.vertices[order[at]], &b = draw.vertices[order[at + 1]],
                                       &c = draw.vertices[order[at + 2]];
                    tally.saved += std::fabs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) * 0.5f;
                    at += 3;
                } while (at != end && layerAt(at) == layer);
                tally.triangles += (at - first) / 3;
                m_rows.push_back({ nfs::u32(number), of, first, at, 0, 0 });
            }
        }
        bool any = false;
        for (Tally& tally : m_tallies)
        {
            tally.cut = tally.saved > float(tally.triangles) * kPiece;
            any = any || tally.cut;
        }
        return any;
    }

    /* The triangle's pieces over what is seen of its texture, as triangles put to m_pieces, their cost taken from
     * `saved`; false where it is nothing to cut, or nothing is left to save. */
    bool pieces(const ThrashDraw& draw, const Batch& state, const Seen& seen, const nfs::u16* corners, float& saved)
    {
        Corner whole[3];
        nfs::u32 alpha = 0;
        float s[3], t[3], far = 0.f;
        for (int i = 0; i < 3; ++i)
        {
            const ThrashVertex& v = draw.vertices[corners[i]];
            if (!(v.oow > 1e-9f && v.oow < 1e9f))
                return false;
            whole[i] = cornerOf(v, corners[i]);
            alpha = std::max(alpha, v.color >> 24);
            const float w = 1.f / v.oow;
            s[i] = v.u * w;
            t[i] = v.v * w;
            far += std::fabs(s[i]) + std::fabs(t[i]);
        }
        const Part box = { std::min({ s[0], s[1], s[2] }), std::min({ t[0], t[1], t[2] }),
                           std::max({ s[0], s[1], s[2] }), std::max({ t[0], t[1], t[2] }), 0 };
        if (!(far < 256.f * kRepeats) || (state.wrapS && box.s1 - box.s0 > 256.f * kAcross)
            || (state.wrapT && box.t1 - box.t0 > 256.f * kAcross))
            return false;
        // The highest alpha there can be is its texel's by its corner's: both of 255.
        const float least = draw.alphaTestRef * (255.f * 255.f * 0.999f);
        const Shares shares(whole, far);
        const nfs::u8 layer = draw.vertices[corners[0]].layerFog[0];
        for (const Part& part : seen.parts)
        {
            if (float(part.alpha * alpha) < least)
                continue;
            // The repeats it may lie on the triangle in; one, the texture's own, where there are no others.
            int fromS = 0, toS = 0, fromT = 0, toT = 0;
            if (state.wrapS)
                fromS = repeat(box.s0 - part.s1) + 1, toS = repeat(box.s1 - part.s0 + 1.f);
            if (state.wrapT)
                fromT = repeat(box.t0 - part.t1) + 1, toT = repeat(box.t1 - part.t0 + 1.f);
            for (int down = fromT; down <= toT; ++down)
                for (int across = fromS; across <= toS; ++across)
                {
                    const Part one = { part.s0 + 256.f * float(across), part.t0 + 256.f * float(down),
                                       part.s1 + 256.f * float(across), part.t1 + 256.f * float(down), 0 };
                    if (!one.meets(box))
                        continue;
                    Corner a[8];
                    const int count = piece(whole, shares, box, one, a);
                    if (count < 3)
                        continue;
                    saved -= size(a, count) + kPiece;
                    if (!(saved > 0.f) || m_next + nfs::u32(count) > ThrashRenderer::s_maxVertices)
                        return false;
                    for (int i = 0; i < count; ++i)
                        if (a[i].vertex == kNew)
                            a[i].vertex = put(a[i], layer);
                    for (int i = 2; i < count; ++i)
                        for (const int corner : { 0, i - 1, i })
                            m_pieces.push_back(nfs::u16(a[corner].vertex));
                }
        }
        return true;
    }

    // Which repeat of a texture a coordinate is in, or the one before where it is as good as at its start.
    static int repeat(float at)
    {
        return int(at * (1.f / 256.f) + (kRepeats + 2.f - 1.f / 1024.f)) - int(kRepeats + 2.f);
    }

    /* How much of each of a triangle's corners there is in the point of it that has a texture coordinate: their
     * shares of 1, but for a factor the three have in common, of a sign that makes them positive within the triangle.
     * They go in straight lines over the texture, as the coordinates over oow and oow itself do over the picture. */
    struct Shares
    {
        float none[3], across[3], down[3];
        bool known;   // not where the corners are as good as on one line of the texture, or one point
        bool turned;  // whether the texture lies on the triangle turned over

        // `far` the sum of the corners' coordinates: what a float leaves out goes with its square.
        Shares(const Corner (&c)[3], float far)
        {
            float all = 0.f;
            for (int i = 0; i < 3; ++i)
            {
                const Corner &p = c[(i + 1) % 3], &q = c[(i + 2) % 3];
                none[i] = p.u * q.v - p.v * q.u;
                across[i] = p.v * q.place[3] - p.place[3] * q.v;
                down[i] = p.place[3] * q.u - p.u * q.place[3];
                all += none[i] * c[i].place[3];
            }
            known = std::fabs(all) > far * far * 1e-6f * c[0].place[3] * c[1].place[3] * c[2].place[3];
            turned = all < 0.f;
            for (int i = 0; i < 3 && turned; ++i)
            {
                none[i] = -none[i];
                across[i] = -across[i];
                down[i] = -down[i];
            }
        }
        // The corner of a piece that has these texture coordinates.
        Corner corner(const Corner (&c)[3], float s, float t) const
        {
            const float a = none[0] + across[0] * s + down[0] * t, b = none[1] + across[1] * s + down[1] * t,
                        d = none[2] + across[2] * s + down[2] * t;
            const float one = 1.f / (a + b + d);
            const float p = a * one, q = b * one, r = d * one;
            Corner out;
            store(out.place, four(c[0].place) * p + four(c[1].place) * q + four(c[2].place) * r);
            store(out.colour, four(c[0].colour) * p + four(c[1].colour) * q + four(c[2].colour) * r);
            out.u = s * out.place[3];
            out.v = t * out.place[3];
            out.fog = c[0].fog * p + c[1].fog * q + c[2].fog * r;
            out.vertex = kNew;
            return out;
        }
    };

    /* What of a triangle has the texture coordinates of `part`; how many corners it has, none where nothing.  A star
     * lies within one as a rule: its corners are then the part's. */
    static int piece(const Corner (&whole)[3], const Shares& shares, const Part& box, const Part& part, Corner* out)
    {
        // The least and the most of each share over the part, which it takes at two of its corners.
        const float wide = part.s1 - part.s0, high = part.t1 - part.t0;
        bool within = shares.known;
        for (int i = 0; i < 3 && shares.known; ++i)
        {
            const float first = shares.none[i] + shares.across[i] * part.s0 + shares.down[i] * part.t0;
            const float right = shares.across[i] * wide, below = shares.down[i] * high;
            if (!(first + std::max(right, 0.f) + std::max(below, 0.f) > 0.f))
                return 0;  // all of it past one side
            within = within && first + std::min(right, 0.f) + std::min(below, 0.f) > 0.f;
        }
        if (within)
        {
            const float s[4] = { part.s0, part.s1, part.s1, part.s0 };
            const float t[4] = { part.t0, part.t0, part.t1, part.t1 };
            for (int k = 0; k < 4; ++k)
                out[shares.turned ? 3 - k : k] = shares.corner(whole, s[k], t[k]);
            return 4;
        }
        // From one to the other, side by side.
        Corner other[8];
        const Corner* from = whole;
        Corner* to = out;
        int count = 3;
        const auto cutAt = [&](float Corner::*coordinate, float at, float sign) {
            count = side(from, count, [=](const Corner& c) { return sign * (c.*coordinate - at * c.place[3]); }, to);
            from = to;
            to = to == out ? other : out;
        };
        if (part.s0 > box.s0)
            cutAt(&Corner::u, part.s0, 1.f);
        if (part.s1 < box.s1)
            cutAt(&Corner::u, part.s1, -1.f);
        if (part.t0 > box.t0)
            cutAt(&Corner::v, part.t0, 1.f);
        if (part.t1 < box.t1)
            cutAt(&Corner::v, part.t1, -1.f);
        if (from != out)
            std::copy(from, from + count, out);
        return count;
    }

    // A new corner put down behind the draw's.
    nfs::u32 put(const Corner& corner, nfs::u8 layer)
    {
        const auto byte = [](float of) { return nfs::u32(of + 0.5f); };
        const float* const colour = corner.colour;
        m_vertices[m_next] = { corner.place[0], corner.place[1], corner.place[2],
                               byte(colour[0]) | byte(colour[1]) << 8 | byte(colour[2]) << 16 | byte(colour[3]) << 24,
                               corner.u, corner.v, corner.place[3],
                               { layer, 0, nfs::u8(byte(corner.fog / corner.place[3])), 0 } };
        return m_next++;
    }

    // The area of a polygon, in pixels.
    static float size(const Corner* corners, int count)
    {
        const auto across = [&](int i) { return corners[i].place[0] - corners[0].place[0]; };
        const auto down = [&](int i) { return corners[i].place[1] - corners[0].place[1]; };
        float twice = 0.f;
        for (int i = 2; i < count; ++i)
            twice += across(i - 1) * down(i) - across(i) * down(i - 1);
        return std::fabs(twice) * 0.5f;
    }

    /* What of a polygon has a coordinate past another: `past` how far, over oow, so that it is told, and found on a
     * side, without the division.  A side's new corner is worked out from the same end whichever way round it is asked:
     * two triangles with a side in common keep it so. */
    template <typename Past>
    static int side(const Corner* in, int count, const Past& past, Corner* out)
    {
        int put = 0;
        for (int i = 0; i < count; ++i)
        {
            const Corner &from = in[i], &to = in[i + 1 == count ? 0 : i + 1];
            const float one = past(from), other = past(to);
            if (one >= 0.f)
                out[put++] = from;
            if ((one >= 0.f) == (other >= 0.f))
                continue;
            const bool turned = to.place[0] < from.place[0]
                                || (to.place[0] == from.place[0] && to.place[1] < from.place[1]);
            const Corner &a = turned ? to : from, &b = turned ? from : to;
            const float way = turned ? other / (other - one) : one / (one - other);
            const auto mixed = [way](const auto& p, const auto& q) { return p + (q - p) * way; };
            Corner& c = out[put++];
            store(c.place, mixed(four(a.place), four(b.place)));
            store(c.colour, mixed(four(a.colour), four(b.colour)));
            c.u = mixed(a.u, b.u);
            c.v = mixed(a.v, b.v);
            c.fog = mixed(a.fog, b.fog);
            c.vertex = kNew;
        }
        return put;
    }

    std::vector<std::vector<std::unique_ptr<Seen>>> m_pages;  // by page and layer; none where a texture is drawn whole
    std::vector<std::vector<std::unique_ptr<Round>>> m_rounds;  // none where it is square, large or has no holes
    ThrashVertex* m_vertices = nullptr;  // the draw's
    nfs::u32 m_next = 0;                 // where the next new corner goes
    // Kept from one draw to the next for the room they have: its textures; its triangles' pieces, how much of them each
    // one has; a step's new indices.
    std::vector<Tally> m_tallies;
    std::size_t m_last = 0;
    std::vector<Row> m_rows;
    std::vector<nfs::u16> m_pieces, m_out;
};

/* The smoke and the spray, which the game has leave their depth, drawn without.  A program that cuts pixels and leaves a
 * depth has no early depth test on an Adreno, and an Adreno 3xx shades all of it: a good part of a cloud lies under the
 * road its puffs stand on, or behind a hill or a car.  One that leaves none gives alpha 0 to what the test cuts
 * (NFS_FADE), the same picture, and what is hidden is never shaded.
 *
 * A puff's depth matters only where something drawn later and farther lies on it, which it hid.  The puffs come
 * farthest first; what comes after them is the rain, small drops all over the picture, a few of them behind the smoke.
 * So the depth is left after the puffs, by itself and without a colour, only on those few places (piece): pieces of the
 * puffs, with the texture's alpha as it lies on them.  A pixel just at the test's edge may there go the other way once
 * in a great while.  Where too much lies behind them, or they are not in their order, they stay as they were; and of
 * drops and lights in one call, those that are in it at its end go without.
 *
 * Only what faces the eye, a sprite of one depth all over, so that a piece of it has that very depth; and only in a
 * frame's last draw, for nothing is known here of what comes in the next. */
class EarlyDepth
{
public:
    [[gnu::noinline]] void free(ThrashDraw& draw)
    {
        for (std::size_t s = draw.last ? draw.steps.size() : 0; s-- > 0;)
        {
            const Batch& state = draw.steps[s].state;
            if (!blended(state) || !state.mayKill || !state.zTest || state.zTestAlways || !state.zBuffer
                || state.chromaKey || state.cutOut || state.levels != 1 || draw.steps[s].depth != 0.f)
                continue;
            const nfs::u32 from = spritesOf(draw, draw.steps[s]), end = draw.steps[s].indexAt + draw.steps[s].corners;
            const nfs::u32 vertices = draw.vertexCount;
            if (from == end || !piecesOf(draw, s))
            {
                draw.vertexCount = vertices;
                continue;
            }
            Step pieces = draw.steps[s];
            // The step's first part as it was, where not all of it goes.
            std::size_t own = s;
            if (from != pieces.indexAt)
            {
                draw.steps.insert(draw.steps.begin() + std::ptrdiff_t(s), pieces);
                draw.steps[own++].corners = from - pieces.indexAt;
            }
            Step& step = draw.steps[own];
            step.indexAt = from;
            step.corners = end - from;
            step.state.zBuffer = false;
            step.freed = true;
            if (m_out.empty())
                continue;
            pieces.state.fogged = pieces.state.cull = false;
            pieces.state.gamma = 1.f;  // the program is one there is
            pieces.depthOnly = true;
            pieces.first = vertices;
            pieces.end = draw.vertexCount;
            pieces.indexAt = nfs::u32(draw.order.size());
            pieces.corners = nfs::u32(m_out.size());
            draw.order.insert(draw.order.end(), m_out.begin(), m_out.end());
            draw.steps.insert(draw.steps.begin() + std::ptrdiff_t(own) + 1, pieces);
        }
    }

private:
    using Batch = ThrashRenderer::Batch;
    using Step = ThrashRenderer::Step;

    // The nearest of the main view's depths (Nearer): what the mirror leaves hides all of that, and stays.
    static constexpr float kMainDepth = 0.2f * 65536.f;
    // The share of the picture the puffs have to cover, for a look at what comes later to pay.
    static constexpr float kLeast = 0.05f;
    // How many sprites may lie behind the one before them, and how many corners and pieces are looked at, at most.
    static constexpr int kMostTurned = 8;
    static constexpr nfs::u32 kMostCorners = 6000, kMostPieces = 512;
    // Two depths as near as this may come out either way: four of the steps of a buffer of 24 bits.
    static constexpr float kAsNear = 1.f / 64.f;

    struct Box
    {
        float x0, y0, x1, y1;

        bool touches(const Box& other) const
        {
            return (x0 <= other.x1) & (other.x0 <= x1) & (y0 <= other.y1) & (other.y0 <= y1);
        }
        Box with(const Box& other) const
        {
            return { std::min(x0, other.x0), std::min(y0, other.y0), std::max(x1, other.x1), std::max(y1, other.y1) };
        }
    };
    /* A triangle of a step, or a quad's two at once: its corners, the last one twice where it has three, and the least
     * and the most of their places and depths. */
    struct Shape
    {
        const ThrashVertex* corners[4];
        nfs::u32 indices;
        float least[4], most[4];

        Shape(const ThrashDraw& draw, nfs::u32 at, nfs::u32 end)
        {
            const nfs::u16* const order = draw.order.data() + at;
            const bool quad = end - at >= 6 && order[0] == order[5] && order[2] == order[3];
            indices = quad ? 6 : 3;
            for (int i = 0; i < 3; ++i)
                corners[i] = draw.vertices + order[i];
            corners[3] = quad ? draw.vertices + order[4] : corners[2];
#if defined(__ARM_NEON)
            // x, y, z and the colour, which nobody asks for.
            const float32x4_t a = vld1q_f32(&corners[0]->x), b = vld1q_f32(&corners[1]->x),
                              c = vld1q_f32(&corners[2]->x), d = vld1q_f32(&corners[3]->x);
            vst1q_f32(least, vminq_f32(vminq_f32(a, b), vminq_f32(c, d)));
            vst1q_f32(most, vmaxq_f32(vmaxq_f32(a, b), vmaxq_f32(c, d)));
#else
            const auto to = [this](int number, float ThrashVertex::*of) {
                const float a = corners[0]->*of, b = corners[1]->*of, c = corners[2]->*of, d = corners[3]->*of;
                least[number] = std::min(std::min(a, b), std::min(c, d));
                most[number] = std::max(std::max(a, b), std::max(c, d));
            };
            to(0, &ThrashVertex::x);
            to(1, &ThrashVertex::y);
            to(2, &ThrashVertex::z);
#endif
        }
        Box box() const { return { least[0], least[1], most[0], most[1] }; }
        // Twice its area.
        float twice() const
        {
            const auto across = [this](int i, int k) { return corners[i]->x - corners[k]->x; };
            const auto down = [this](int i, int k) { return corners[i]->y - corners[k]->y; };
            return std::fabs(across(2, 0) * down(3, 1) - across(3, 1) * down(2, 0));
        }
    };
    // Triangles one after another of one depth and colour, a quad's two as a rule: where they are in the draw's order.
    struct Sprite
    {
        nfs::u32 at, end;
        float z;
        Box box;
    };
    struct Point
    {
        float x, y;
    };

    /* The last sprites of a step, the last of all first, as far back as each lies behind those drawn after it, or beside
     * them; returns where they begin in the draw's order, or its end where they cover too little. */
    nfs::u32 spritesOf(const ThrashDraw& draw, const Step& step)
    {
        m_sprites.clear();
        float twice = 0.f, farthest = 0.f;
        int turned = 0;
        m_nearest = 1e9f;
        const ThrashVertex* after = nullptr;
        const nfs::u32 end = step.indexAt + step.corners;
        nfs::u32 from = end;
        while (from != step.indexAt)
        {
            const nfs::u16* const six = draw.order.data() + from - 6;
            const bool quad = from - step.indexAt >= 6 && six[0] == six[5] && six[2] == six[3];
            const nfs::u32 at = from - (quad ? 6 : 3);
            const Shape shape(draw, at, from);
            const ThrashVertex &a = *shape.corners[0], &b = *shape.corners[1], &c = *shape.corners[2],
                               &d = *shape.corners[3];
            const float z = shape.least[2];
            if (!((z == shape.most[2]) & (z >= kMainDepth) & (a.oow == b.oow) & (a.oow == c.oow) & (a.oow == d.oow)
                  & (a.color == b.color) & (a.color == c.color) & (a.color == d.color)))
                break;
            const Box box = shape.box();
            if (z < farthest
                && (++turned > kMostTurned
                    || std::any_of(m_sprites.begin(), m_sprites.end(),
                                   [&](const Sprite& other) { return z < other.z && other.box.touches(box); })))
                break;
            twice += shape.twice();
            if (after && z == after->z && a.oow == after->oow && a.color == after->color
                && a.layerFog[0] == after->layerFog[0])
                m_sprites.back() = { at, m_sprites.back().end, z, m_sprites.back().box.with(box) };
            else
                m_sprites.push_back({ at, from, z, box });
            m_nearest = std::min(m_nearest, z);
            farthest = std::max(farthest, z);
            after = &a;
            from = at;
        }
        m_sorted = turned == 0;
        return twice > 2.f * kLeast * float(draw.width) * float(draw.height) ? from : end;
    }

    /* The pieces of the sprites that what is drawn after step `s` needs the depth of, to m_out and behind the draw's
     * vertices; false where they are too many, or too large. */
    bool piecesOf(ThrashDraw& draw, std::size_t s)
    {
        m_out.clear();
        const Batch& own = draw.steps[s].state;
        const float bias = addedOn(own) ? kAddedPassBias : 0.f, nearest = m_nearest - bias - kAsNear;
        Box all = m_sprites.front().box;
        for (const Sprite& sprite : m_sprites)
            all = all.with(sprite.box);
        all = within(all, own);
        nfs::u32 looked = 0, pieces = 0;
        float room = 0.25f * (all.x1 - all.x0) * (all.y1 - all.y0);  // the pixels the pieces may have
        for (std::size_t later = s + 1; later < draw.steps.size(); ++later)
        {
            const Step& step = draw.steps[later];
            if (!step.state.zTest || step.state.zTestAlways || step.depthOnly)
                continue;
            const Box seen = within(all, step.state);
            if (!(seen.x0 < seen.x1 && seen.y0 < seen.y1))
                continue;
            if ((looked += step.corners) > kMostCorners)
                return false;
            const float itsBias = addedOn(step.state) ? kAddedPassBias : 0.f;
            const nfs::u32 end = step.indexAt + step.corners;
            for (nfs::u32 at = step.indexAt; at != end;)
            {
                const Shape shape(draw, at, end);
                at += shape.indices;
                const float farthest = step.depth != 0.f ? step.depth * 65536.f : shape.most[2] - itsBias;
                // Half a pixel wider all round, for the places the GPU puts the corners to.
                const Box box = { shape.least[0] - 0.5f, shape.least[1] - 0.5f, shape.most[0] + 0.5f,
                                  shape.most[1] + 0.5f };
                if (farthest <= nearest || !box.touches(seen))
                    continue;
                // The nearest first: from the first that is behind it on, all are as a rule.
                for (const Sprite& sprite : m_sprites)
                {
                    if (sprite.z - bias - kAsNear >= farthest)
                    {
                        if (m_sorted)
                            break;
                        continue;
                    }
                    if (!sprite.box.touches(box))
                        continue;
                    const Box both = { std::max(box.x0, sprite.box.x0), std::max(box.y0, sprite.box.y0),
                                       std::min(box.x1, sprite.box.x1), std::min(box.y1, sprite.box.y1) };
                    room -= (both.x1 - both.x0) * (both.y1 - both.y0);
                    if (++pieces > kMostPieces || !(room > 0.f) || !piece(draw, sprite, both))
                        return false;
                }
            }
        }
        return draw.order.size() + m_out.size() <= ThrashRenderer::s_maxCorners;
    }

    // The part of a box within a batch's window.
    static Box within(const Box& box, const Batch& batch)
    {
        if (batch.clipMaxX <= batch.clipMinX || batch.clipMaxY <= batch.clipMinY)
            return box;
        return { std::max(box.x0, float(batch.clipMinX)), std::max(box.y0, float(batch.clipMinY)),
                 std::min(box.x1, float(batch.clipMaxX)), std::min(box.y1, float(batch.clipMaxY)) };
    }

    // What of a sprite is within a box, put down; false where there is no room for it.
    bool piece(ThrashDraw& draw, const Sprite& sprite, const Box& box)
    {
        const nfs::u16* const order = draw.order.data() + sprite.at;
        const ThrashVertex* corners[4];
        for (int i = 0; i < 3; ++i)
            corners[i] = draw.vertices + order[i];
        // A quad's two are one polygon, unless the texture is bent along their side, or they are.
        if (sprite.end - sprite.at == 6 && order[0] == order[5] && order[2] == order[3])
        {
            corners[3] = draw.vertices + order[4];
            const auto evenly = [&](float ThrashVertex::*of) {
                const float most = std::fabs(corners[0]->*of - corners[2]->*of) + std::fabs(corners[1]->*of - corners[3]->*of);
                return std::fabs(corners[0]->*of + corners[2]->*of - corners[1]->*of - corners[3]->*of) <= most * 1e-5f;
            };
            if (evenly(&ThrashVertex::x) && evenly(&ThrashVertex::y) && evenly(&ThrashVertex::u)
                && evenly(&ThrashVertex::v))
                return polygon(draw, corners, 4, box);
        }
        for (nfs::u32 at = 0; at != sprite.end - sprite.at; at += 3)
        {
            for (int i = 0; i < 3; ++i)
                corners[i] = draw.vertices + order[at + i];
            if (!polygon(draw, corners, 3, box))
                return false;
        }
        return true;
    }

    bool polygon(ThrashDraw& draw, const ThrashVertex* const* corners, int count, const Box& box)
    {
        const ThrashVertex &a = *corners[0], &b = *corners[1], &c = *corners[2];
        const float bx = b.x - a.x, by = b.y - a.y, cx = c.x - a.x, cy = c.y - a.y, twice = bx * cy - cx * by;
        if (!(std::fabs(twice) > 1e-3f))
            return true;
        // The box, and what each side leaves of it: as a rule all or nothing.
        Point points[12] = { { box.x0, box.y0 }, { box.x1, box.y0 }, { box.x1, box.y1 }, { box.x0, box.y1 } };
        int left = 4;
        for (int i = 0; i < count; ++i)
        {
            const ThrashVertex &from = *corners[i], &to = *corners[i + 1 == count ? 0 : i + 1];
            const float across = twice > 0.f ? from.y - to.y : to.y - from.y;
            const float down = twice > 0.f ? to.x - from.x : from.x - to.x;
            const auto past = [&](const Point& p) { return (p.x - from.x) * across + (p.y - from.y) * down; };
            const Point least = { across > 0.f ? box.x0 : box.x1, down > 0.f ? box.y0 : box.y1 };
            const Point most = { across > 0.f ? box.x1 : box.x0, down > 0.f ? box.y1 : box.y0 };
            if (!(past(most) > 0.f))
                return true;
            if (past(least) >= 0.f)
                continue;
            Point other[12];
            int put = 0;
            for (int k = 0; k < left; ++k)
            {
                const Point &p = points[k], &q = points[k + 1 == left ? 0 : k + 1];
                const float one = past(p), two = past(q);
                if (one >= 0.f)
                    other[put++] = p;
                if ((one >= 0.f) != (two >= 0.f))
                {
                    const float way = one / (one - two);
                    other[put++] = { p.x + (q.x - p.x) * way, p.y + (q.y - p.y) * way };
                }
            }
            left = put;
            if (left < 3)
                return true;
            std::copy(other, other + left, points);
        }
        const nfs::u32 first = draw.vertexCount;
        if (first + nfs::u32(left) > ThrashRenderer::s_maxVertices)
            return false;
        const float one = 1.f / twice, bu = b.u - a.u, bv = b.v - a.v, cu = c.u - a.u, cv = c.v - a.v;
        const float ux = (bu * cy - cu * by) * one, uy = (cu * bx - bu * cx) * one;
        const float vx = (bv * cy - cv * by) * one, vy = (cv * bx - bv * cx) * one;
        for (int i = 0; i < left; ++i)
        {
            const float x = points[i].x - a.x, y = points[i].y - a.y;
            ThrashVertex& v = draw.vertices[first + nfs::u32(i)] = a;
            v.x = points[i].x;
            v.y = points[i].y;
            v.u = a.u + ux * x + uy * y;
            v.v = a.v + vx * x + vy * y;
        }
        draw.vertexCount += nfs::u32(left);
        for (int i = 2; i < left; ++i)
            m_out.insert(m_out.end(), { nfs::u16(first), nfs::u16(first + nfs::u32(i) - 1), nfs::u16(first + nfs::u32(i)) });
        return true;
    }

    // Kept from one draw to the next for the room they have.
    std::vector<Sprite> m_sprites;
    std::vector<nfs::u16> m_out;
    float m_nearest = 0.f;  // of m_sprites
    bool m_sorted = false;  // each of them as far as the one before it, or farther
};

/* The finisher's thread: draws handed over by renderPending, finished in turn (finishDraw), planned (DrawPlan), their
 * light brought nearer (Nearer) and trimmed (Trimmer), each marked ready for the GL thread, which waits for it before
 * drawing it -- by then, nearly always, it is.  Between them the textures come, each before the draws that were made with it. */
class Finisher
{
public:
    static Finisher& get()
    {
        static Finisher* s_finisher = new Finisher();  // for the process's life: never joined
        return *s_finisher;
    }

    void post(std::shared_ptr<ThrashDraw> draw) { put({ std::move(draw), {} }); }

    // A texture of one level that has holes, or stands where one stood; without texels, that no texture is left.
    struct Texture
    {
        nfs::u32 page = 0, layer = 0, size = 0;
        TextureFormat format = TF_RGB_565;
        std::shared_ptr<const std::vector<nfs::u8>> texels;
    };
    void post(Texture texture) { put({ nullptr, std::move(texture) }); }

private:
    struct Job
    {
        std::shared_ptr<ThrashDraw> draw;  // or
        Texture texture;
    };

    void put(Job job)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_queue.push_back(std::move(job));
        }
        m_wake.notify_one();
    }

    Finisher()
    {
        std::thread([this]() {
#if defined(__ANDROID__) || defined(__linux__)
            pthread_setname_np(pthread_self(), "NFSFinish");
#endif
            drawthreads::join();
            run();
        }).detach();
    }

    void run()
    {
        while (true)
        {
            Job job;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_wake.wait(lock, [this]() { return !m_queue.empty(); });
                job = std::move(m_queue.front());
                m_queue.pop_front();
            }
            if (!job.draw)
            {
                const Texture& texture = job.texture;
                if (texture.texels)
                    m_trimmer.learn(texture.page, texture.layer, texture.size, texture.format, *texture.texels);
                else
                    m_trimmer.forget();
                continue;
            }
            const std::shared_ptr<ThrashDraw> draw = std::move(job.draw);
            finishDraw(*draw);
            m_plan.make(*draw);
            m_nearer.bring(*draw);
            m_trimmer.cut(*draw);
            m_early.free(*draw);
            m_trimmer.round(*draw);
            m_nearer.hold(*draw, m_plan);
            {
                std::lock_guard<std::mutex> lock(draw->finishing);
                draw->ready = true;
            }
            draw->finished.notify_all();
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Job> m_queue;
    DrawPlan m_plan;
    Nearer m_nearer;
    Trimmer m_trimmer;
    EarlyDepth m_early;
};

// For trace_render: the states in which batch b differs from a, the one before it (rendertrace::Cut); a draw cut
// by the fog's colour alone gives 0.
static std::uint32_t cutReasons(const ThrashRenderer::Batch& a, const ThrashRenderer::Batch& b)
{
    std::uint32_t r = 0;
    if (a.page != b.page)
        r |= a.shape == b.shape ? rendertrace::kCutPage | rendertrace::kCutFull : rendertrace::kCutPage;
    if (a.levels != b.levels || a.format != b.format)
        r |= rendertrace::kCutFormat;
    if (a.wrapS != b.wrapS || a.wrapT != b.wrapT)
        r |= rendertrace::kCutWrap;
    if (a.zTest != b.zTest || a.zTestAlways != b.zTestAlways || a.zBuffer != b.zBuffer)
        r |= rendertrace::kCutDepth;
    if (a.alphaBlend != b.alphaBlend)
        r |= rendertrace::kCutBlend;
    if (a.solid != b.solid || a.cutOut != b.cutOut || a.cabin != b.cabin)
        r |= rendertrace::kCutSolid;
    if (a.cull != b.cull || a.cullMode != b.cullMode)
        r |= rendertrace::kCutCull;
    if (a.chromaKey != b.chromaKey)
        r |= rendertrace::kCutChroma;
    if (a.clipMinX != b.clipMinX || a.clipMinY != b.clipMinY || a.clipMaxX != b.clipMaxX || a.clipMaxY != b.clipMaxY)
        r |= rendertrace::kCutScissor;
    if (a.gamma != b.gamma)
        r |= rendertrace::kCutGamma;
    return r;
}

// Out of line: in settle, every triangle and quad saved the registers this needs, though few come here.
[[gnu::noinline]] void ThrashRenderer::flush()
{
    m_alike = 0;
    DrawCounters& counters = s_counters;
    if (m_vertexCount == (m_batches.empty() ? 0 : m_batches.back().end))
    {
        ++counters.emptyCalls;
        return;
    }
    forgetCorners(0);  // a batch's indices name its own vertices
    Batch batch;
    batch.end = m_vertexCount;
    batch.quadEnd = nfs::u32(m_quads.size());
    batch.runEnd = nfs::u32(m_runs.size());
    batch.cornerEnd = m_cornerCount;
    batch.page = m_texturePage;
    batch.shape = m_texturePage < m_pages.size() ? m_pages[m_texturePage].shape : kNoPage;
    batch.white = m_texturePage < m_pages.size() && m_pages[m_texturePage].white;
    batch.levels = m_textureLevels;
    batch.format = m_textureFormat;
    batch.wrapS = m_wrapS;
    batch.wrapT = m_wrapT;
    batch.zTest = m_zTest;
    batch.zTestAlways = m_depthAlways;
    batch.zBuffer = m_zBuffer;
    batch.alphaBlend = m_alphaBlend;
    batch.cull = m_cull;
    batch.chromaKey = m_chromaKey;
    batch.cullMode = m_cullMode;
    batch.clipMinX = m_clipMinX;
    batch.clipMinY = m_clipMinY;
    batch.clipMaxX = m_clipMaxX;
    batch.clipMaxY = m_clipMaxY;
    batch.gamma = m_gamma;
    batch.fogTable = 0;
    batch.mayKill = m_pendingKill;
    batch.fogged = m_pendingFog;
    batch.oneColour = m_pendingOneColour;
    batch.fogColor = m_fogColor;
    batch.solid = m_solid;
    batch.cutOut = nfs::u16(m_cutOut);
    batch.cabin = m_cabin == kCover && !m_solid ? kRoundCovers : m_cabin;
    m_pendingKill = m_pendingFog = false;
    m_pendingOneColour = true;
    // The same state as the batch before, nothing between them: one draw, not two.
    if (!m_batches.empty() && sameState(m_batches.back(), batch))
    {
        Batch& last = m_batches.back();
        last.end = batch.end;
        last.quadEnd = batch.quadEnd;
        last.runEnd = batch.runEnd;
        last.cornerEnd = batch.cornerEnd;
        last.mayKill = last.mayKill || batch.mayKill;
        last.oneColour = last.oneColour && batch.oneColour;
        last.white = last.white && batch.white;
        if (!last.fogged)
            last.fogColor = batch.fogColor;
        last.fogged = last.fogged || batch.fogged;
        ++counters.merged;
        return;
    }
    ++counters.drawCalls;
    m_batches.push_back(batch);
}

void ThrashRenderer::renderPending(bool last)
{
    if (!m_vertexCount)
        return;
    flush();
    std::shared_ptr<ThrashDraw> draw = takeDraw();
    draw->vertices = m_vertices;
    draw->vertexCount = m_vertexCount;
    draw->batches.swap(m_batches);
    m_batches.clear();
    draw->fogTables = m_fogTables;
    draw->fogViews = m_fogViews;
    draw->alphaTestRef = m_alphaTestRef;
    draw->chromaKeyColor = m_chromaKeyColor;
    draw->width = m_renderer->m_width;
    draw->height = m_renderer->m_height;
    draw->finishes.swap(m_finishes);
    m_finishes.clear();
    draw->fogs.swap(m_fogs);
    m_fogs.clear();
    draw->quads.swap(m_quads);
    m_quads.clear();
    draw->runs.swap(m_runs);
    m_runs.clear();
    draw->indices.swap(m_indices);
    draw->indexCount = m_indexCount;
    m_indexCount = 0;
    draw->last = last;
    draw->cleared = m_cleared;
    m_cleared = Area();
    // A watcher reads the draw finished: finished here, on the game's thread.
    if (s_watcher)
    {
        static DrawPlan s_plan;
        finishDraw(*draw);
        s_plan.make(*draw);
        draw->ready = true;
        s_watcher->drawn(*draw);
    }
    else
        Finisher::get().post(draw);
    m_vertices = takeVertices();
    glthread::post(m_renderer, [this, draw]() {
        {
            const rendertrace::CpuScope timed(rendertrace::Cpu::FinishWait);
            std::unique_lock<std::mutex> lock(draw->finishing);
            if (!draw->ready)
            {
                const Uint64 from = SDL_GetTicksNS();
                draw->finished.wait(lock, [&draw]() { return draw->ready; });
                glthread::waited(SDL_GetTicksNS() - from);
            }
        }
        drawPending(*draw);
        giveVertices(draw->vertices);
        giveDraw(draw);
    });
    m_vertexCount = m_cornerCount = 0;
    m_fogTables.front() = m_fogTables[m_fogTableIndex];
    m_fogTables.resize(1);
    m_fogTableIndex = 0;
    // The first is none: the one in force goes on as the second, for a view that sets the same again (setFogProjection).
    m_fogViews = { std::array<float, 4>(), m_fogViews[size_t(m_fogViewIndex)] };
    m_fogViewIndex = 1;
    m_fogViewNow = m_fogViews[1][2] != 0.f ? 1 : 0;
    ++m_renderStamp;
    // What the handed-over triangles may still use is the GL thread's to draw before any upload: free now.
    for (const Slot& slot : m_heldSlots)
        m_pages[slot.page].free.push_back(slot.layer);
    m_heldSlots.clear();
}

/* A mark in the GPU's work, as a frame begins and before its pass does, which a mark in the middle might cut in two:
 * once the GPU is past it, all put into the rings so far has been read.  One for an eighth of a ring at least, every
 * other frame of a race or so. */
void ThrashRenderer::markRings()
{
    if (!m_frameBegins)
        return;
    m_frameBegins = false;
    const auto due = [](const Ring& ring) { return ring.written - ring.marked >= ring.size / 8; };
    if (!due(m_vertexRing) && !due(m_indexRing))
        return;
    if (const GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0))
    {
        m_marks.push_back({ sync, m_vertexRing.written, m_indexRing.written });
        m_vertexRing.marked = m_vertexRing.written;
        m_indexRing.marked = m_indexRing.written;
    }
}

/* The place for `bytes` in `ring`, its buffer bound to `target`: after what the last draw put there, or at the start
 * again, over what the GPU has read (markRings).  It is as a rule many frames past that, and is never waited for: where
 * it is not, the buffer is given new storage, the old left to the draws still reading it.  That is dear -- an Adreno's
 * kernel driver clears all of it, and maps it a page of 4 KB at a time --, and was done at every end of a ring. */
std::size_t ThrashRenderer::ringRoom(Ring& ring, unsigned int target, std::size_t bytes)
{
    const auto toNextLap = [&ring]() { return (0u - ring.written) & (ring.size - 1); };
    if (bytes > toNextLap() && toNextLap() != 0)
        ring.written += toNextLap();  // in one piece: the end is left out
    const auto full = [&ring, bytes]() { return ring.written - ring.read + bytes > ring.size; };
    while (full() && !m_marks.empty())
    {
        const GLsync sync = static_cast<GLsync>(m_marks.front().sync);
        const GLenum passed = glClientWaitSync(sync, 0, 0);
        if (passed != GL_ALREADY_SIGNALED && passed != GL_CONDITION_SATISFIED)
            break;
        glDeleteSync(sync);
        // Not back behind what new storage has made free since the mark.
        const auto read = [](Ring& of, nfs::u32 upTo) { of.read += std::max(std::int32_t(upTo - of.read), 0); };
        read(m_vertexRing, m_marks.front().vertices);
        read(m_indexRing, m_marks.front().indices);
        m_marks.pop_front();
    }
    if (full())
    {
        const Uint64 from = rendertrace::on() ? SDL_GetTicksNS() : 0;
        glBufferData(target, GLsizeiptr(ring.size), nullptr, GL_STREAM_DRAW);
        if (from)
            rendertrace::renewed(SDL_GetTicksNS() - from);
        ring.written += toNextLap();
        ring.read = ring.written;
        // The marks neither ring needs now: of fences that never pass, or fail, more and more would be left, and on an
        // Adreno each may hold a file open.
        const auto past = [](const Ring& of, nfs::u32 mark) { return std::int32_t(mark - of.read) <= 0; };
        while (!m_marks.empty() && past(m_vertexRing, m_marks.front().vertices)
               && past(m_indexRing, m_marks.front().indices))
        {
            glDeleteSync(static_cast<GLsync>(m_marks.front().sync));
            m_marks.pop_front();
        }
    }
    const std::size_t at = ring.written & (ring.size - 1);
    ring.written += nfs::u32(bytes);
    return at;
}

/* The plan's indices after the last draw's in the index ring, written as the vertices are (drawPending); its
 * vertex array is bound, and the buffer with it.  They count from the draw's first vertex, which 16 bits do for
 * (s_maxVertices): half the bytes to write, and for the GPU to read, once for the tiles' lists and again to draw.
 * Returns the place of the first. */
std::size_t ThrashRenderer::placeIndices(const ThrashDraw& draw)
{
    const GLsizeiptr bytes = GLsizeiptr(draw.order.size() * sizeof(GLushort));
    const GLintptr offset = GLintptr(ringRoom(m_indexRing, GL_ELEMENT_ARRAY_BUFFER, std::size_t(bytes)));
    void* mapped = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, offset, bytes,
                                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    bool written = false;
    if (mapped)
    {
        std::memcpy(mapped, draw.order.data(), std::size_t(bytes));
        written = glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER) == GL_TRUE;
    }
    if (!written)
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, offset, bytes, draw.order.data());
    return std::size_t(offset) / sizeof(GLushort);
}

void ThrashRenderer::drawPending(const ThrashDraw& draw)
{
    const rendertrace::CpuScope timed(rendertrace::Cpu::Scene);
    rendertrace::begin(rendertrace::Span::Scene);
    rendertrace::pass();
    rendertrace::draws(std::uint32_t(draw.steps.size()));
    markRings();  // a frame that no clear began
    bindTarget();
    glBindVertexArray(m_vertexArray);
    glViewport(m_windowX, m_windowY, draw.width, draw.height);
    ++m_drawSerial;
    // glOrtho(0, w, 0, h, 0, -65536): a scale here, and -1 added in the vertex shader.
    constexpr float kDepthScale = 2.0f / 65536.0f;
    // The last where y begins: at the first row of the picture's texture, or at the window's last (m_inWindow).
    const float up = m_inWindow ? -1.0f : 1.0f;
    const float scale[4] = { 2.0f / float(draw.width), up * 2.0f / float(draw.height), kDepthScale, -up };
    glActiveTexture(GL_TEXTURE0);

    /* The vertices after the last draw's in the ring, written without waiting for the GPU, which reads
     * none of what is written over (ringRoom). */
    const std::size_t bytes = sizeof(ThrashVertex) * draw.vertexCount;
    glBindBuffer(GL_ARRAY_BUFFER, m_vertexBuffer);
    const std::size_t at = ringRoom(m_vertexRing, GL_ARRAY_BUFFER, bytes);
    void* mapped = glMapBufferRange(GL_ARRAY_BUFFER, GLintptr(at), GLsizeiptr(bytes),
                                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    bool written = false;
    if (mapped)
    {
        std::memcpy(mapped, draw.vertices, bytes);
        written = glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE;
    }
    if (!written)
        glBufferSubData(GL_ARRAY_BUFFER, GLintptr(at), GLsizeiptr(bytes), draw.vertices);
    pointAt(at);
    const std::size_t indexAt = placeIndices(draw);

    nfs::u32 solidCorners = 0;
    const Batch* previous = nullptr;
    Program* current = nullptr;
    bool scissor = false, depthOnly = false;
    float depth = 0.f;  // Step::depth, of the one before
    for (const Step& step : draw.steps)
    {
        const Batch& batch = step.state;
        const nfs::u32 corners = step.corners;
        if (rendertrace::on())
            rendertrace::cut(previous ? cutReasons(*previous, batch) : rendertrace::kCutPass);
        // The program the batch needs: only the blocks of the fragment shader its triangles use.
        int variant = batch.cutOut;
        if (batch.chromaKey)
            variant |= kChroma | kKill;
        else if (batch.mayKill || draw.alphaTestRef >= kOpaqueRef)
            variant |= kKill;
        if (batch.fogged)
            variant |= kFog;
        if (batch.gamma != 1.f)
            variant |= kGamma;
        if (batch.oneColour && blended(batch) && !batch.cutOut)
            variant |= kFlat;
        // One that is opaque all over and added: its alpha is asked for, which the programs without the test leave out.
        if (m_low && blended(batch) && !(variant & (kKill | kCut | kFlat)))
            variant |= kKill;
        /* Blended and writing no depth, a pixel the alpha test cuts is one of alpha 0: the same picture, and the
         * GPU keeps its early depth test, which a discard takes from the whole draw. */
        if ((variant & (kKill | kCut)) && !(variant & kChroma) && blended(batch) && !(batch.zTest && batch.zBuffer))
            variant |= kFade;
        // Only for what there is much of: each program is one more to make before the race.
        if (batch.white && !(variant & ~(kFog | kKill | kFade)) && !(variant & kKill) == !(variant & kFade))
            variant |= kWhite;
        Program& p = program(variant);
        if (&p != current)
        {
            glUseProgram(p.id);
            current = &p;
        }
        if (p.serial != m_drawSerial)
        {
            p.serial = m_drawSerial;
            glUniform4fv(p.scale, 1, scale);
            if (p.alphaRef >= 0)
                glUniform1f(p.alphaRef, draw.alphaTestRef);
            if (p.chromaKeyColor >= 0)
                glUniform3i(p.chromaKeyColor, GLint(draw.chromaKeyColor >> 16 & 0xff),
                            GLint(draw.chromaKeyColor >> 8 & 0xff), GLint(draw.chromaKeyColor & 0xff));
        }
        if (batch.fogged && p.fogColorSet != batch.fogColor)
        {
            p.fogColorSet = batch.fogColor;
            glUniform3f(p.fogColor, float(batch.fogColor >> 16 & 0xff) / 255.f,
                        float(batch.fogColor >> 8 & 0xff) / 255.f, float(batch.fogColor & 0xff) / 255.f);
        }
        if (!previous || batch.page != previous->page)
            glBindTexture(GL_TEXTURE_2D_ARRAY, batch.page < m_glPages.size() ? m_glPages[batch.page] : 0);
        if (p.levels >= 0 && p.levelsSet != float(batch.levels))
        {
            p.levelsSet = float(batch.levels);
            glUniform1f(p.levels, p.levelsSet);
        }
        if (p.format >= 0 && p.formatSet != batch.format)
        {
            p.formatSet = batch.format;
            glUniform1i(p.format, batch.format);
        }
        if (!previous || batch.wrapS != previous->wrapS || batch.wrapT != previous->wrapT
            || withLevels(batch) != withLevels(*previous))
            glBindSampler(0, m_samplers[(batch.wrapS ? 1 : 0) + (batch.wrapT ? 2 : 0) + (withLevels(batch) ? 0 : 4)]);
        const float wrapS = batch.wrapS ? 1.f : 0.f, wrapT = batch.wrapT ? 1.f : 0.f;
        if (p.wrap >= 0 && (p.wrapSSet != wrapS || p.wrapTSet != wrapT))
        {
            p.wrapSSet = wrapS;
            p.wrapTSet = wrapT;
            glUniform2f(p.wrap, wrapS, wrapT);
        }
        if (!previous || batch.zTest != previous->zTest)
        {
            if (batch.zTest)
                glEnable(GL_DEPTH_TEST);
            else
                glDisable(GL_DEPTH_TEST);
        }
        // GR_CMP_ALWAYS keeps the test, and the write, on (the rear-view mirror).
        if (batch.zTest && (!previous || !previous->zTest || batch.zTestAlways != previous->zTestAlways))
            glDepthFunc(batch.zTestAlways ? GL_ALWAYS : GL_LEQUAL);
        if (!previous || batch.zBuffer != previous->zBuffer)
            glDepthMask(batch.zBuffer ? GL_TRUE : GL_FALSE);
        if (step.depthOnly != depthOnly)
        {
            depthOnly = step.depthOnly;
            const GLboolean colours = depthOnly ? GL_FALSE : GL_TRUE;
            glColorMask(colours, colours, colours, colours);
        }
        if (!previous || blended(batch) != blended(*previous))
        {
            if (blended(batch))
                glEnable(GL_BLEND);
            else
                glDisable(GL_BLEND);
        }
        if (batch.solid)
            solidCorners += corners;
        if (!previous || batch.alphaBlend != previous->alphaBlend)
        {
            if (batch.alphaBlend)
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
            else
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ZERO);
        }
        // An added pass compared against the depth: one Voodoo step nearer.
        const float depthFrom = addedOn(batch) ? -1.0f - kAddedPassBias * kDepthScale : -1.0f;
        if (p.depthFromSet != depthFrom)
        {
            p.depthFromSet = depthFrom;
            glUniform1f(p.depthFrom, depthFrom);
        }
        if (p.gamma >= 0 && p.gammaSet != batch.gamma)
        {
            p.gammaSet = batch.gamma;
            glUniform1f(p.gamma, batch.gamma);
        }
        if (!previous || batch.cull != previous->cull)
        {
            if (batch.cull)
            {
                glEnable(GL_CULL_FACE);
                glCullFace(GL_BACK);
            }
            else
            {
                glDisable(GL_CULL_FACE);
            }
        }
        if (batch.cull && (!previous || !previous->cull || batch.cullMode != previous->cullMode))
            glFrontFace((batch.cullMode == 2) != m_inWindow ? GL_CW : GL_CCW);
        // Into the picture's texture without a Y flip: the game's y is GL's there; the blit turns the picture over.
        const bool clipped = batch.clipMaxX > batch.clipMinX && batch.clipMaxY > batch.clipMinY;
        if (!previous || clipped != scissor)
        {
            if (clipped)
                glEnable(GL_SCISSOR_TEST);
            else
                glDisable(GL_SCISSOR_TEST);
        }
        if (clipped && (!previous || !scissor || batch.clipMinX != previous->clipMinX
                        || batch.clipMinY != previous->clipMinY || batch.clipMaxX != previous->clipMaxX
                        || batch.clipMaxY != previous->clipMaxY))
            setScissor(batch.clipMinX, batch.clipMinY, batch.clipMaxX, batch.clipMaxY);
        scissor = clipped;
        previous = &batch;
        if (step.depth != depth)
        {
            depth = step.depth;
            glDepthRangef(depth, depth != 0.f ? depth : 1.0f);
        }
        // Told which vertices the indices name: a driver that has to know looks for them otherwise.
        glDrawRangeElements(GL_TRIANGLES, step.first, step.end - 1, GLsizei(corners), GL_UNSIGNED_SHORT,
                            reinterpret_cast<const void*>((indexAt + step.indexAt) * sizeof(GLushort)));
    }
    if (depth != 0.f)
        glDepthRangef(0.0f, 1.0f);
    if (depthOnly)
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindSampler(0, 0);
    glBindVertexArray(0);
    glEnable(GL_BLEND);  // as initGl left it, for whoever draws next
    rendertrace::triangles(draw.batches.empty() ? 0 : draw.batches.back().cornerEnd / 3, solidCorners / 3);
}

void ThrashRenderer::swap()
{
    m_renderer->ensureFramePacing();
    renderPending(true);
    if (s_watcher)
        s_watcher->swapped();
    DrawCounters& counters = s_counters;
    ++counters.frames;
    m_renderer->paceFrame();
    glthread::post(m_renderer, [this]() {
        glDisable(GL_SCISSOR_TEST);
        m_renderer->m_frameIn = m_inWindow ? Renderer::FrameIn::Window
            : m_pictureOld ? Renderer::FrameIn::Shown : Renderer::FrameIn::Texture;
        /* The frame's depth is done with, and the next frame clears it, as this one did: told so, a tiled GPU
         * (Mali, Adreno) does not write it back to memory.  The window's after the last that is drawn there
         * (Renderer::presentFrame). */
        m_renderer->m_windowDepthDone = m_inWindow && m_invalidateDepth;
        if (m_depthClearedWhole && m_invalidateDepth && !m_inWindow)
        {
            glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
            const GLenum depth = GL_DEPTH_ATTACHMENT;
            glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &depth);
        }
        m_depthClearedWhole = false;
        m_pictureOld = m_pictureOld || m_inWindow;
        m_inWindow = false;
        m_windowX = m_windowY = 0;
        // Once a process, after the first frame with something drawn.
        static bool s_firstFrame = true;
        if (s_firstFrame && m_drawSerial != 0)
        {
            s_firstFrame = false;
            logGlErrors("by the end of the first frame");
        }
        rendertrace::end(rendertrace::Span::Scene);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glUseProgram(0);
        m_frameBegins = true;  // the next one
        // The picture's filtering is the texture's own, set where it is made (Renderer::setVideoMode).
    });
    m_renderer->present();
    m_vertexCount = m_cornerCount = 0;
}

void ThrashRenderer::snapshot(std::vector<nfs::u32>& out) const
{
    auto word = [&out](nfs::u32 w) { out.push_back(w); };
    auto real = [&out](float f) {
        nfs::u32 bits;
        std::memcpy(&bits, &f, sizeof bits);
        out.push_back(bits);
    };
    word(m_vertexCount);
    for (nfs::u32 i = 0; i < m_vertexCount; ++i)
    {
        nfs::u32 words[sizeof(ThrashVertex) / 4];
        std::memcpy(words, &m_vertices[i], sizeof words);
        out.insert(out.end(), words, words + sizeof words / 4);
    }
    word(nfs::u32(m_quads.size()));
    for (const nfs::u32 quad : m_quads)
        word(quad);
    word(m_indexCount);
    for (nfs::u32 i = 0; i < m_indexCount; ++i)
        word(m_indices[i]);
    word(nfs::u32(m_batches.size()));
    for (const Batch& b : m_batches)
    {
        for (const nfs::u32 w : {b.end, b.quadEnd, b.page, b.levels, nfs::u32(b.format), nfs::u32(b.wrapS),
                                   nfs::u32(b.wrapT), nfs::u32(b.zTest), nfs::u32(b.zTestAlways),
                                   nfs::u32(b.zBuffer), nfs::u32(b.alphaBlend), nfs::u32(b.cull),
                                   nfs::u32(b.chromaKey), b.cullMode, b.clipMinX, b.clipMinY, b.clipMaxX,
                                   b.clipMaxY, nfs::u32(b.fogTable)})
            word(w);
        real(b.gamma);
    }
    std::vector<std::pair<nfs::u32, Texture>> textures(m_textures.begin(), m_textures.end());
    std::sort(textures.begin(), textures.end(),
              [](const std::pair<nfs::u32, Texture>& a, const std::pair<nfs::u32, Texture>& b) {
                  return a.first < b.first;
              });
    word(nfs::u32(textures.size()));
    for (const auto& texture : textures)
        for (const nfs::u32 w : {texture.first, texture.second.index, texture.second.size, texture.second.levels,
                                   texture.second.useStamp, nfs::u32(texture.second.format)})
            word(w);
    for (const nfs::u32 w : {m_nextTexture, m_texture, m_textureLevels, nfs::u32(m_textureFormat),
                               m_renderStamp, nfs::u32(m_fogTables.size()), nfs::u32(m_fogTableIndex),
                               nfs::u32(m_fogTableValid), m_fogMode, nfs::u32(m_zBuffer), nfs::u32(m_zTest),
                               nfs::u32(m_depthAlways), nfs::u32(m_alphaBlend), nfs::u32(m_cull),
                               nfs::u32(m_chromaKey), nfs::u32(m_wrapS), nfs::u32(m_wrapT), m_cullMode,
                               m_chromaKeyColor, m_clipMinX, m_clipMinY, m_clipMaxX, m_clipMaxY})
        word(w);
    for (const auto& table : m_fogTables)
        for (const float f : table)
            real(f);
    for (const nfs::u8 b : m_fogTableRaw)
        word(b);
    word(m_fogColor);
    for (const float f : {m_alphaTestRef, m_colorFactor, m_alphaFactor, m_gamma})
        real(f);
}

void ThrashRenderer::setZWrite(bool enable)
{
    if (enable != m_zBuffer)
    {
        flush();
        m_zBuffer = enable;
    }
}

void ThrashRenderer::setZTest(bool enable)
{
    if (enable != m_zTest)
    {
        flush();
        m_zTest = enable;
    }
}

void ThrashRenderer::setDepthAlways(bool always)
{
    if (always != m_depthAlways)
    {
        flush();
        m_depthAlways = always;
    }
}

void ThrashRenderer::setAlphaBlendDst(AlphaBlend method)
{
    if (m_alphaBlend != (method == AB_1mSrcAlpha))
    {
        flush();
        m_alphaBlend = method == AB_1mSrcAlpha;
    }
}

// The target holds eight bits a channel: nothing to dither.
void ThrashRenderer::setDither(bool)
{
}

void ThrashRenderer::setCabin(Cabin part)
{
    if (part != m_cabin)
    {
        flush();
        m_cabin = part;
    }
}

void ThrashRenderer::setCullMode(nfs::u32 mode)
{
    const bool enable = mode != 0;
    if (enable != m_cull || mode != m_cullMode)
    {
        flush();
        m_cull = enable;
        m_cullMode = mode;
    }
}

void ThrashRenderer::setChromakeyMode(bool enable)
{
    if (enable != m_chromaKey)
    {
        flush();
        m_chromaKey = enable;
    }
}

/* Each batch is drawn with one sampler: a change ends the batch. */
void ThrashRenderer::setTexClampMode(bool wrapS, bool wrapT)
{
    if (wrapS != m_wrapS || wrapT != m_wrapT)
    {
        flush();
        m_wrapS = wrapS;
        m_wrapT = wrapT;
    }
}

void ThrashRenderer::setChromakeyValue(nfs::u32 color)
{
    m_chromaKeyColor = color;
}

void ThrashRenderer::setClipWindow(nfs::u32 minX, nfs::u32 minY, nfs::u32 maxX, nfs::u32 maxY)
{
    if (minX != m_clipMinX || minY != m_clipMinY || maxX != m_clipMaxX || maxY != m_clipMaxY)
    {
        flush();
        m_clipMinX = minX;
        m_clipMinY = minY;
        m_clipMaxX = maxX;
        m_clipMaxY = maxY;
    }
}

void ThrashRenderer::setGamma(float correction)
{
    if (correction != m_gamma)
    {
        flush();
        m_gamma = correction;
    }
}

void ThrashRenderer::setColorFactor(float colorFactor)
{
    m_colorFactor = colorFactor;
}

void ThrashRenderer::setAlphaFactor(float alphaFactor)
{
    m_alphaFactor = alphaFactor;
    m_alike = 0;
}

// Read as each triangle is taken: the mode a triangle is fogged by is the one
// it was drawn in.
void ThrashRenderer::setFogMode(nfs::u32 mode)
{
    m_fogMode = mode;
    m_alike = 0;
}

void ThrashRenderer::setFogColor(nfs::u32 color)
{
    color &= 0xffffff;
    if (color != m_fogColor)
    {
        flush();
        m_fogColor = color;
    }
}

// A repeat of the table in force changes nothing: the game sets the same one
// for every view of a race, and a flush each time cost a draw call each.
void ThrashRenderer::setFogTable(const nfs::u8* table)
{
    if (m_fogTableValid && std::memcmp(table, m_fogTableRaw, sizeof m_fogTableRaw) == 0)
        return;
    ++s_counters.fogTables;
    // No flush: the table is read as each triangle is put down (fogByte), not by the shader.
    std::memcpy(m_fogTableRaw, table, sizeof m_fogTableRaw);
    m_fogTableValid = true;
    std::array<float, 64> factors;
    for (int i = 0; i < 64; ++i)
        factors[i] = float(table[i]) / 255.f;
    m_fogTables.push_back(factors);
    m_fogTableIndex = int(m_fogTables.size()) - 1;
    m_alike = 0;
}

void ThrashRenderer::setFogProjection(float centreX, float centreY, float scaleX, float scaleY)
{
    const bool on = scaleX != 0.f && scaleY != 0.f && std::isfinite(scaleX) && std::isfinite(scaleY);
    const std::array<float, 4> view = on ? std::array<float, 4>{centreX, centreY, scaleX, scaleY}
                                         : std::array<float, 4>{};
    if (m_fogViews[size_t(m_fogViewIndex)] == view)
        return;
    // No flush either: read as each triangle is put down, as the table is.
    m_fogViews.push_back(view);
    m_fogViewIndex = int(m_fogViews.size()) - 1;
    m_fogViewNow = on ? nfs::u16(m_fogViewIndex) : 0;
    m_alike = 0;
}

void ThrashRenderer::setAlphaTestRef(nfs::u32 value)
{
    const float ref = float(value & 0xff) / 255.f;
    if (ref != m_alphaTestRef)
    {
        flush();
        m_alphaTestRef = ref;
        m_leastShown = (value & 0xff) << 24;
    }
}

/* The texture downloaded to this address, or the one-texel one downloaded to 0
 * when the window opened, for an address nothing was downloaded to. */
void ThrashRenderer::setTexture(nfs::u32, nfs::u32 address)
{
    Lately& lately = m_lately[address / 8 % kLately];
    if (lately.texture == nullptr || lately.address != address)
        [[unlikely]]
    {
        auto found = m_textures.find(address);
        if (found == m_textures.end())
            found = m_textures.find(address = 0);
        if (found == m_textures.end())
            return;
        // Under the address it was found by: one nothing was downloaded to may have a texture yet.
        m_lately[address / 8 % kLately] = { address, &found->second };
        return selectTexture(found->second);
    }
    selectTexture(*lately.texture);
}

inline void ThrashRenderer::selectTexture(Texture& texture)
{
    // Another texture on the same page is the same batch: only the corners' layer changes.
    if (texture.page != m_texturePage || texture.levels != m_textureLevels || texture.format != m_textureFormat)
        flush();
    if (texture.opaque != m_textureOpaque || texture.cutOut != m_textureCutOut)
        m_alike = 0;
    m_texture = texture.index;
    m_textureLevels = texture.levels;
    m_textureFormat = texture.format;
    m_texturePage = texture.page;
    m_textureLayer = texture.layer;
    m_textureOpaque = texture.opaque;
    m_textureCutOut = texture.cutOut;
    texture.useStamp = m_renderStamp;
}

/* A free layer of a page of this shape, a new page made if none has one.  A page holds about 2 MB, all its
 * levels counted, at most 256 layers (the least OpenGL ES 3.0 allows): the game keeps few textures of one
 * shape at a time -- the Voodoo2 it was made for held 8 MB of them in all.  Larger pages did not save a draw
 * in test2's race: its draws are cut between shapes, not between two pages of one (trace_render's "full page").
 * The port's pictures (`picture`), of the menus and the loading screen, mostly have a size of their own each:
 * the first page of a shape holds one, each further page of it twice as many as the one before. */
ThrashRenderer::Slot ThrashRenderer::takeSlot(nfs::u32 width, nfs::u32 height, nfs::u32 levels, TextureFormat format,
                                              bool picture)
{
    nfs::u32 alike = 0, shape = nfs::u32(m_pages.size());
    for (nfs::u32 i = 0; i < m_pages.size(); ++i)
    {
        Page& page = m_pages[i];
        if (page.width != width || page.height != height || page.levels != levels || page.format != format
            || page.picture != picture)
            continue;
        if (!alike++)
            shape = i;
        if (!page.free.empty())
        {
            const nfs::u32 layer = page.free.back();
            page.free.pop_back();
            return {i, layer};
        }
    }
    std::size_t layerBytes = 0;
    for (nfs::u32 across = width, down = height, lod = 0; lod < levels; ++lod, across >>= 1, down >>= 1)
        layerBytes += std::size_t(std::max(across, 1u)) * std::max(down, 1u) * (format == TF_ARGB_8888 ? 4 : 2);
    std::size_t fit = layerBytes ? (std::size_t(2) << 20) / layerBytes : 256;
    if (picture)
        fit = std::min(fit, std::size_t(1) << std::min(alike, 8u));
    Page page = {width, height, levels, format, picture, width * height == 1, shape,
                 nfs::u32(std::clamp<std::size_t>(fit, 1, 256)), {}};
    if (rendertrace::on())
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[RENDER] texture page %u: %ux%u, %u levels, format %d, %u layers, %.1f MB, page %u of its shape",
                    unsigned(m_pages.size()), unsigned(width), unsigned(height), unsigned(levels), int(format),
                    unsigned(page.capacity), double(layerBytes) * page.capacity / 1048576.0, unsigned(alike + 1));
    for (nfs::u32 layer = page.capacity; layer-- > 1;)
        page.free.push_back(layer);
    // The finisher outlives the renderers, whose pages have the same numbers: with the first, the last one's go.
    if (m_pages.empty())
        Finisher::get().post(Finisher::Texture());
    m_pages.push_back(std::move(page));
    return {nfs::u32(m_pages.size() - 1), 0};
}

/* A texture's layer given up: free at once when nothing is pending that may draw with it, else when what is
 * pending has been handed to the GL thread (renderPending), which draws it before any upload after. */
void ThrashRenderer::giveSlot(Texture& texture)
{
    if (texture.page == kNoPage)
        return;
    if (m_vertexCount)
        m_heldSlots.push_back({texture.page, texture.layer});
    else
        m_pages[texture.page].free.push_back(texture.layer);
    texture.page = kNoPage;
}

void ThrashRenderer::placeTexture(Texture& texture, nfs::u32 width, nfs::u32 height, nfs::u32 levels,
                                  TextureFormat format, bool picture)
{
    if (texture.page != kNoPage)
    {
        const Page& page = m_pages[texture.page];
        if (page.width == width && page.height == height && page.levels == levels && page.format == format
            && page.picture == picture)
            return;
    }
    // The current texture moves: what is batched so far was drawn with its old place.
    if (texture.index == m_texture)
        flush();
    giveSlot(texture);
    const Slot slot = takeSlot(width, height, levels, format, picture);
    texture.page = slot.page;
    texture.layer = slot.layer;
}

/* Whether every texel of every level is opaque, the alpha a texel gives the shader 1: a 565 texture
 * always; the others by their alpha bits (1555 already turned to 5551 by alphaBitDown). */
static bool opaqueTexels(TextureFormat format, const std::vector<nfs::u8>& texels)
{
    switch (format)
    {
    case TF_RGB_565:
        return true;
    case TF_ARGB_1555:
    case TF_ARGB_4444:
    {
        const std::size_t count = texels.size() / 2;
        for (std::size_t i = 0; i < count; ++i)
        {
            nfs::u16 texel;
            std::memcpy(&texel, texels.data() + 2 * i, 2);
            if (format == TF_ARGB_1555 ? !(texel & 1) : (texel >> 12) != 0xf)
                return false;
        }
        return true;
    }
    case TF_ARGB_8888:
        for (std::size_t i = 3; i < texels.size(); i += 4)
            if (texels[i] != 0xff)
                return false;
        return true;
    }
    return false;
}

/* A1 R5 G5 B5 to R5 G5 B5 A1: the alpha bit from the top to the bottom, as
 * OpenGL's 5551 has it. */
static void alphaBitDown(std::vector<nfs::u8>& texels)
{
    for (std::size_t i = 0; i + 1 < texels.size(); i += 2)
    {
        const nfs::u16 p = nfs::u16(texels[i] | texels[i + 1] << 8);
        const nfs::u16 q = nfs::u16(p << 1 | p >> 15);
        texels[i] = nfs::u8(q);
        texels[i + 1] = nfs::u8(q >> 8);
    }
}

/* Whether every hidden texel (alpha 0) of a 5551 texture is black. */
static bool hiddenBlack(const std::vector<nfs::u8>& texels)
{
    for (std::size_t i = 0; i + 1 < texels.size(); i += 2)
        if (!(texels[i] & 1) && (texels[i] | texels[i + 1]))
            return false;
    return true;
}

/* Mipmaps: more levels after the one there is, `size` texels a side, each half of the one before, down to one of
 * four; returns how many there are then.  A cut-out (`cutOut`, a texture's) keeps the share of its texels that are
 * whole, or its leaves would thin out far off: those the most of which was whole, and of equals every other one.  Where
 * the hidden ones are black (kLift) they give nothing to a colour, and stay black. */
static nfs::u32 addLevels(std::vector<nfs::u8>& texels, nfs::u32 size, TextureFormat format, bool cutOut, bool lift)
{
    // Where the colours and the alpha begin in a texel, and how many bits they have.
    struct Channel { nfs::u32 at, bits; };
    static constexpr Channel k565[4] = { { 11, 5 }, { 5, 6 }, { 0, 5 }, { 0, 0 } };
    static constexpr Channel k5551[4] = { { 11, 5 }, { 6, 5 }, { 1, 5 }, { 0, 1 } };
    static constexpr Channel k4444[4] = { { 8, 4 }, { 4, 4 }, { 0, 4 }, { 12, 4 } };
    static constexpr Channel k8888[4] = { { 0, 8 }, { 8, 8 }, { 16, 8 }, { 24, 8 } };
    const Channel* const channels = format == TF_RGB_565 ? k565 : format == TF_ARGB_1555 ? k5551
        : format == TF_ARGB_4444 ? k4444 : k8888;
    /* The four of a texel worked on at once, in NEON or SSE, and the first level read from the texels as it is halved,
     * not kept in numbers first: this is on the game's thread, and most of it that level's. */
    typedef float Four __attribute__((vector_size(16)));
    typedef nfs::u32 Bits __attribute__((vector_size(16)));
    Bits begin = {}, mask = {};
    Four one = {};
    for (int c = 0; c < 4; ++c)
    {
        begin[c] = channels[c].at;
        mask[c] = ((1u << channels[c].bits) - 1) << channels[c].at;
        one[c] = 1.f / float(1u << channels[c].at);
    }
    const std::size_t bytes = format == TF_ARGB_8888 ? 4 : 2;
    const auto texelAt = [&texels, bytes](std::size_t i) {
        nfs::u32 texel = 0;
        nfs::u16 half = 0;
        if (bytes == 4)
            std::memcpy(&texel, texels.data() + i * 4, 4);
        else
            std::memcpy(&half, texels.data() + i * 2, 2);
        return texel | half;
    };
    std::size_t whole = 0;
    for (std::size_t i = 0; cutOut && i < std::size_t(size) * size; ++i)
        whole += (texelAt(i) & mask[3]) != 0;
    const float share = float(whole) / (float(size) * float(size));
    std::vector<std::array<float, 4>> level(std::size_t(size / 2) * (size / 2));
    std::vector<float> order;  // the cut-out's alphas, each a little more or less by its place
    nfs::u32 levels = 1;
    for (; size > 4; ++levels)
    {
        const std::size_t row = size;
        size >>= 1;
        order.clear();
        const auto halve = [&](const auto& read) {
            for (std::size_t y = 0; y < size; ++y)
                for (std::size_t x = 0; x < size; ++x)
                {
                    const std::size_t at = 2 * y * row + 2 * x;
                    const Four a = read(at), b = read(at + 1), c = read(at + row), d = read(at + row + 1);
                    Four sum;
                    if (lift)
                    {
                        const float weights = a[3] + b[3] + c[3] + d[3];
                        sum = a * a[3] + b * b[3] + c * c[3] + d * d[3];
                        sum = weights > 0.f ? sum / weights : Four{};
                        sum[3] = weights * 0.25f;
                    }
                    else
                        sum = (a + b + c + d) * 0.25f;
                    std::memcpy(&level[y * size + x], &sum, sizeof sum);
                    if (cutOut)
                        order.push_back(sum[3] + 1e-3f * float((x * 5 + y * 3) % 8));
                }
        };
        if (levels == 1)
            halve([&](std::size_t i) {
                const nfs::u32 texel = texelAt(i);
                return __builtin_convertvector(Bits{ texel, texel, texel, texel } & mask, Four) * one;
            });
        else
            halve([&level](std::size_t i) {
                Four texel;
                std::memcpy(&texel, &level[i], sizeof texel);
                return texel;
            });
        const std::size_t count = std::size_t(size) * size;
        const std::vector<float> alphas = order;
        const std::size_t cut = std::size_t(std::lround((1.f - share) * float(count)));  // how many of them
        if (cutOut && cut < count)
            std::nth_element(order.begin(), order.begin() + std::ptrdiff_t(cut), order.end());
        std::size_t to = texels.size();
        texels.resize(to + count * bytes);
        for (std::size_t i = 0; i < count; ++i, to += bytes)
        {
            const bool hidden = cutOut && (cut >= count || alphas[i] < order[cut]);
            Four sum;
            std::memcpy(&sum, &level[i], sizeof sum);
            sum = hidden && lift ? Four{} : sum + 0.5f;
            if (cutOut)
                sum[3] = hidden ? 0.f : 1.f;
            const Bits placed = __builtin_convertvector(sum, Bits) << begin;
            const nfs::u32 texel = placed[0] | placed[1] | placed[2] | placed[3];
            const nfs::u16 half = nfs::u16(texel);
            if (bytes == 4)
                std::memcpy(texels.data() + to, &texel, 4);
            else
                std::memcpy(texels.data() + to, &half, 2);
        }
    }
    return levels;
}

/* The game's texels as they are, every level it supplies: 565 and 4444 in
 * formats of their own (4444 with its channels put right by the texture's
 * swizzle), 8888 as bytes swizzled from B, G, R, A, and only 1555 turned
 * round a bit into OpenGL's 5551.  The GL thread gives the texture storage of
 * that size, levels and format, or keeps what it had when they are the same. */
void ThrashRenderer::setTextureData(nfs::u32, nfs::u32 address, const void* data, nfs::u32 largeMipmap,
                                    nfs::u32 smallMipmap, TextureFormat format, bool track)
{
    // A LOD under Glide's 0 (the port's 512, port_thrash.h) a side of 256 doubled.
    const auto sideOf = [](nfs::u32 lod) {
        return nfs::s32(lod) < 0 ? nfs::u32(256) << (0 - lod) : nfs::u32(256) >> lod;
    };
    const nfs::u32 size = sideOf(largeMipmap);
    const nfs::u32 smallest = sideOf(smallMipmap);
    const nfs::u32 texelBytes = format == TF_ARGB_8888 ? 4 : 2;
    nfs::u32 levels = 0;
    std::size_t texels = 0;
    for (nfs::u32 at = size; at >= smallest && at; at >>= 1, ++levels)
        texels += std::size_t(at) * at;
    if (!levels)
        return;

    auto found = m_textures.find(address);
    if (found == m_textures.end())
    {
        Texture texture = { m_nextTexture++, 0, 0, 0, 0 };
        found = m_textures.emplace(address, texture).first;
    }
    Texture& texture = found->second;
    /* Triangles queued with this texture are drawn before it changes: they
     * were the old picture's on the Voodoo, rasterised as they came. */
    if ((texture.useStamp == m_renderStamp || texture.index == m_texture) && m_vertexCount)
        renderPending();
    // The chroma key's comparison (keyed() in the shader) by format.
    const int kind = format == TF_RGB_565 ? 1 : format == TF_ARGB_1555 ? 2 : format == TF_ARGB_4444 ? 3 : 0;
    std::vector<nfs::u8> copied(static_cast<const nfs::u8*>(data),
                                  static_cast<const nfs::u8*>(data) + texels * texelBytes);
    if (format == TF_ARGB_1555)
        alphaBitDown(copied);
    // Its alpha changes with its texels: what is batched with it is drawn as the old ones were.
    const bool opaque = opaqueTexels(format, copied);
    texture.opaque = opaque;  // read per triangle (finishTriangle): no batch ends for it
    texture.cutOut = !track || format != TF_ARGB_1555 || opaque ? 0 : hiddenBlack(copied) ? kCut | kLift : kCut;
    if (m_mipmaps != Mipmaps::Off && levels == 1 && (opaque || texture.cutOut))
        levels = addLevels(copied, size, format, texture.cutOut != 0, (texture.cutOut & kLift) != 0);

    const bool fresh = texture.size != size || texture.levels != levels || texture.format != kind;
    placeTexture(texture, size, size, levels, format, false);
    texture.size = size;
    texture.levels = levels;
    texture.format = kind;
    if (texture.index == m_texture)
    {
        m_textureLevels = levels;
        m_textureFormat = kind;
        m_texturePage = texture.page;
        m_textureLayer = texture.layer;
        m_textureOpaque = opaque;
        m_alike = 0;
        m_textureCutOut = texture.cutOut;
    }
    Page& page = m_pages[texture.page];
    page.white = page.white && std::all_of(copied.begin(), copied.end(), [](nfs::u8 byte) { return byte == 0xff; });
    const nfs::u32 index = texture.index;
    if (s_watcher)
        s_watcher->uploaded(index, size, levels, format, fresh, copied);
    const Slot slot = {texture.page, texture.layer};
    const nfs::u32 capacity = m_pages[slot.page].capacity;
    const auto shared = std::make_shared<const std::vector<nfs::u8>>(std::move(copied));
    if (format != TF_RGB_565 && levels == 1 && !s_watcher)
        Finisher::get().post({ slot.page, slot.layer, size, format, shared });
    glthread::post(m_renderer, [this, slot, capacity, size, levels, format, shared]() {
        upload(slot, capacity, size, size, levels, format, *shared);
    });
}

void ThrashRenderer::setPictureData(nfs::u32 address, const void* data, nfs::u32 width, nfs::u32 height,
                                    TextureFormat format)
{
    if (!width || !height)
        return;
    const nfs::u32 texelBytes = format == TF_ARGB_8888 ? 4 : 2;
    auto found = m_textures.find(address);
    if (found == m_textures.end())
    {
        Texture texture = { m_nextTexture++, 0, 0, 0, 0 };
        found = m_textures.emplace(address, texture).first;
    }
    Texture& texture = found->second;
    if ((texture.useStamp == m_renderStamp || texture.index == m_texture) && m_vertexCount)
        renderPending();
    const int kind = format == TF_RGB_565 ? 1 : format == TF_ARGB_1555 ? 2 : format == TF_ARGB_4444 ? 3 : 0;
    // On a page of its own size, not a square of the Voodoo's.
    placeTexture(texture, width, height, 1, format, true);
    texture.size = width;
    texture.levels = 1;
    texture.format = kind;
    std::vector<nfs::u8> copied(static_cast<const nfs::u8*>(data),
                                  static_cast<const nfs::u8*>(data) + std::size_t(width) * height * texelBytes);
    if (format == TF_ARGB_1555)
        alphaBitDown(copied);
    const bool opaque = opaqueTexels(format, copied);
    texture.opaque = opaque;  // read per triangle (finishTriangle): no batch ends for it
    texture.cutOut = 0;
    if (texture.index == m_texture)
    {
        m_textureLevels = 1;
        m_textureFormat = kind;
        m_texturePage = texture.page;
        m_textureLayer = texture.layer;
        m_textureOpaque = opaque;
        m_alike = 0;
        m_textureCutOut = 0;
    }
    m_pages[texture.page].white = false;
    const Slot slot = {texture.page, texture.layer};
    const nfs::u32 capacity = m_pages[slot.page].capacity;
    glthread::post(m_renderer, [this, slot, capacity, width, height, format, copied = std::move(copied)]() {
        upload(slot, capacity, width, height, 1, format, copied);
    });
}

void ThrashRenderer::upload(Slot slot, nfs::u32 capacity, nfs::u32 width, nfs::u32 height, nfs::u32 levels,
                            TextureFormat format, const std::vector<nfs::u8>& texels)
{
    const rendertrace::CpuScope timed(rendertrace::Cpu::Upload);
    rendertrace::upload(std::uint32_t(texels.size()));
    GLenum internal = GL_RGBA8, layout = GL_RGBA, type = GL_UNSIGNED_BYTE;
    nfs::u32 texelBytes = 2;
    switch (format)
    {
    case TF_RGB_565:
        internal = GL_RGB565;
        layout = GL_RGB;
        type = GL_UNSIGNED_SHORT_5_6_5;
        break;
    case TF_ARGB_1555:
        internal = GL_RGB5_A1;
        type = GL_UNSIGNED_SHORT_5_5_5_1;
        break;
    case TF_ARGB_4444:
        internal = GL_RGBA4;
        type = GL_UNSIGNED_SHORT_4_4_4_4;
        break;
    default:
        texelBytes = 4;
        break;
    }
    if (slot.page >= m_glPages.size())
        m_glPages.resize(slot.page + 1, 0);
    GLuint& name = m_glPages[slot.page];
    if (!name)
    {
        // The page's storage, all its layers, made with its first texture.  Out of memory, the log tells it.
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D_ARRAY, name);
        logGlErrors("before a texture page was made");
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, GLsizei(levels), internal, GLsizei(width), GLsizei(height),
                       GLsizei(capacity));
        const GLenum error = glGetError();
        const std::size_t pageBytes = texels.size() * capacity;  // the texels are one layer's
        if (error == GL_NO_ERROR)
            m_pageBytes += pageBytes;
        else
            SDL_LogError(SDL_LOG_CATEGORY_RENDER,
                         "[GFX] GL error 0x%x for texture page %u: %ux%u, %u levels, format %d, %u layers, %.1f MB, "
                         "%.1f MB of pages before it", unsigned(error), unsigned(slot.page), unsigned(width),
                         unsigned(height), unsigned(levels), int(format), unsigned(capacity),
                         double(pageBytes) / 1048576.0, double(m_pageBytes) / 1048576.0);
        if (format == TF_ARGB_4444)
        {
            // OpenGL reads A R G B as R G B A: each channel from the next one along.
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_R, GL_GREEN);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_G, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_B, GL_ALPHA);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_A, GL_RED);
        }
        else if (format == TF_ARGB_8888)
        {
            // B, G, R, A in memory: red and blue change places.
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_B, GL_RED);
        }
    }
    else
    {
        glBindTexture(GL_TEXTURE_2D_ARRAY, name);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const nfs::u8* level = texels.data();
    for (nfs::u32 across = width, down = height, lod = 0; lod < levels; ++lod, across >>= 1, down >>= 1)
    {
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, GLint(lod), 0, 0, GLint(slot.layer), GLsizei(across), GLsizei(down), 1,
                        layout, type, level);
        level += std::size_t(across) * down * texelBytes;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

/* THRASH_treset: every texture but the window's own given up -- after what is
 * queued is drawn, which may still use them. */
void ThrashRenderer::resetTextures()
{
    renderPending();
    std::fill(std::begin(m_lately), std::end(m_lately), Lately());
    std::vector<nfs::u32> released;
    for (auto it = m_textures.begin(); it != m_textures.end();)
    {
        if (it->first < kOwnAddresses)
        {
            ++it;
            continue;
        }
        released.push_back(it->second.index);
        giveSlot(it->second);
        it = m_textures.erase(it);
    }
    if (s_watcher)
        s_watcher->released(released);
    // The pages stay, their layers free for the next textures; the GL thread has nothing to give up.
}

static inline bool opaqueCorner(const ThrashVertex& corner)
{
    return (corner.color >> 24) == 0xff;
}

/* Whether the alpha test cuts every pixel of a triangle or a quad: its corners' alpha is under the reference, so that
 * between them is too, and the texture's, 1 at most, multiplies it.  The GPU would shade all of it, behind the hills
 * as well, to throw it away: a program that discards has no early depth test on an Adreno 3xx.  A corner of the
 * reference's own alpha is left to the test, for what is interpolated from it may be off by a float's last bit. */
inline bool ThrashRenderer::cutWhole(const ThrashVertex* corners, nfs::u32 count) const
{
    return std::all_of(corners, corners + count, [this](const ThrashVertex& c) { return c.color < m_leastShown; });
}

void ThrashRenderer::finishTriangle(ThrashVertex* out)
{
    if (cutWhole(out, 3))
        return;
    finishCorners(out, 3, opaqueCorner(out[0]) && opaqueCorner(out[1]) && opaqueCorner(out[2]));
}

/* The four corners serve both triangles where all that is worked out by the triangle comes out the same for
 * the two: whether it is opaque, or a cut-out (finishCorners) -- corner b tells one, d the other, when a and c
 * are opaque -- and no wrapped texture coordinate to bring back (rebase), which moves a triangle's corners by its
 * own nearest repeat. */
void ThrashRenderer::finishQuad(ThrashVertex* out)
{
    if (cutWhole(out, 4))
        return;
    const bool mayBeFull = m_textureOpaque || m_textureCutOut || m_cabin == kCover || m_alphaFactor == 0.f;
    const bool shared = opaqueCorner(out[0]) && opaqueCorner(out[2]) && mayBeFull;
    bool apart = shared && opaqueCorner(out[1]) != opaqueCorner(out[3]);
#if defined(__ARM_NEON)
    if (m_wrapS || m_wrapT)
    {
        // isFar of the eight coordinates at once: each comparison of its own is a stop for an in-order core.
        const auto far = [out](int i) {
            const float32x4_t uv = vabsq_f32(vcombine_f32(vld1_f32(&out[i].u), vld1_f32(&out[i + 1].u)));
            const float32x4_t oow = vcombine_f32(vld1_dup_f32(&out[i].oow), vld1_dup_f32(&out[i + 1].oow));
            return vcgtq_f32(uv, vmulq_f32(oow, vdupq_n_f32(1024.f)));
        };
        const uint32x4_t farPairs = vorrq_u32(far(0), far(2));
        const nfs::u64 farUV =
            vget_lane_u64(vreinterpret_u64_u32(vorr_u32(vget_low_u32(farPairs), vget_high_u32(farPairs))), 0);
        apart = apart || (farUV & ((m_wrapS ? 0xffffffffull : 0) | (m_wrapT ? 0xffffffffull << 32 : 0))) != 0;
    }
#else
    for (int i = 0; i < 4; ++i)
        apart = apart || (m_wrapS && isFar(out[i].u, out[i].oow)) || (m_wrapT && isFar(out[i].v, out[i].oow));
#endif
    if (apart)
        return finishApart(out);
    const bool full = shared && opaqueCorner(out[1]);
    finishCorners(out, 4, full);
    // Without mayBeFull, one with opaque corners is settled as this one was.
    if ((full || !mayBeFull) && (m_solid || m_cutOut || !m_pendingOneColour))
        m_alike = (m_fogMode & 0x3) == 0x2 ? kAlikeFogged : kAlike;
}

void ThrashRenderer::finishQuadsAlike(nfs::u32 quads)
{
    if (m_alike == 0)
    {
        const bool fogged = settle(m_textureOpaque || m_textureCutOut || m_cabin == kCover || m_alphaFactor == 0.f);
        if (!m_solid && !m_cutOut && m_pendingOneColour)
        {
            // Blended ones, whose colours are looked at (finishCorners): each by itself.
            for (nfs::u32 i = 0; i < quads; ++i)
                finishQuad(m_vertices + m_vertexCount);
            return;
        }
        if (fogged)
            fogTo(m_vertexCount);
        m_alike = fogged ? kAlikeFogged : kAlike;
    }
    const nfs::u32 end = m_vertexCount + quads * 4;
    for (nfs::u32 first = m_vertexCount; first != end; first += 4)
        m_quads.push_back(first);
    m_vertexCount = end;
    m_cornerCount += quads * 6;
    s_counters.triangles += quads * 2;
    if (m_alike == kAlikeFogged)
    {
        m_fogs.back().end = end;
        s_counters.fogged += quads * 2;
    }
}

/* A quad's two triangles laid out, for one whose corners do not serve both.  By itself: few are, and finishQuad needs
 * no room of its own for the copies. */
[[gnu::noinline]] void ThrashRenderer::finishApart(ThrashVertex* out)
{
    const ThrashVertex second[3] = { out[2], out[3], out[0] };
    finishTriangle(out);
    out = m_vertices + m_vertexCount;  // after the first, or in its place where that was not taken
    std::copy(second, second + 3, out);
    finishTriangle(out);
}

/* How the triangles put down next are drawn, by what the renderer's state and `full`, whether all their corners
 * are opaque, give: the batch before them ended where that is another way.  Whether they are fogged. */
bool ThrashRenderer::settle(bool full)
{
    // Whether the alpha test cannot cut it (program): the texture is opaque too, or its alpha is not used.
    const bool opaque = full && (m_textureOpaque || m_cabin == kCover || m_alphaFactor == 0.f);
    const bool fogged = (m_fogMode & 0x3) == 0x2;
    /* Solid: opaque under the normal blend, drawn with blending off.  Its alpha is exactly 1 -- three
     * corners of 1 interpolate to 1, a texture's 1 times 1 is 1 -- so blending gave source x 1 + destination
     * x 0, the source itself, and the alpha written is the same 1.  Off, a tiled GPU can drop what it hides
     * (Mali's forward pixel kill, Adreno's low-resolution depth), which blending stops for the whole draw. */
    const bool solid = opaque && m_alphaBlend && !m_chromaKey;
    /* port: a cut-out of the track's that writes its depth has a hard edge, at half the texture's filtered alpha.
     * The soft one blended with what was there already and wrote the depth too: with the scenery behind it drawn
     * after it, as the game's sorting by mean depth now and then has it, the edge kept the sky's colour, a light
     * outline.  One with a corner less than opaque, fading into view, is blended as ever. */
    const int cutOut = full && !opaque && m_alphaBlend && !m_chromaKey && m_zTest && m_zBuffer ? m_textureCutOut : 0;
    if (solid != m_solid || cutOut != m_cutOut)
    {
        flush();  // the triangles before this one, as they were
        m_solid = solid;
        m_cutOut = cutOut;
    }
    if ((!opaque && !cutOut) || m_chromaKey)
        m_pendingKill = true;
    if (fogged)
        m_pendingFog = true;
    return fogged;
}

// Solid or a cut-out, as settle has it: what else there is goes by an alpha, or is added.
bool ThrashRenderer::surfaceColors() const
{
    return m_lowColors && m_alphaBlend && !m_chromaKey
           && (m_textureOpaque || m_cabin == kCover || m_alphaFactor == 0.f || (m_textureCutOut && m_zTest && m_zBuffer));
}

/* What a triangle or a quad needs of the renderer's state, taken now; the work on its corners -- the texture
 * coordinates brought back, the fog -- left to the finisher's thread (finishDraw), off the game's.  `full`
 * whether all its corners are opaque; a quad's is false too when its texture is neither opaque nor a cut-out
 * (finishQuad), where it would change nothing. */
void ThrashRenderer::finishCorners(ThrashVertex* out, nfs::u32 count, bool full)
{
    const bool fogged = settle(full);
    // Asked of the blended ones alone: the smoke and the spray are, and nothing of the road's or a car's body.
    if (m_pendingOneColour && !m_solid && !m_cutOut)
        for (nfs::u32 i = 1; i < count; ++i)
            m_pendingOneColour = m_pendingOneColour && out[i].color == out[0].color;
    const nfs::u8 layerFog[4] = { nfs::u8(m_textureLayer), 0, 0, 0 };
    for (nfs::u32 i = 0; i < count; ++i)
        std::memcpy(out[i].layerFog, layerFog, sizeof layerFog);
    const bool quad = count == 4;
    if (quad)
        m_quads.push_back(m_vertexCount);
    else if (m_wrapS || m_wrapT)
        m_finishes.push_back({m_vertexCount, m_wrapS, m_wrapT});  // a quad has nothing to bring back (finishQuad)
    if (fogged)
        fogTo(m_vertexCount + count);
    m_vertexCount += count;
    DrawCounters& counters = s_counters;
    const unsigned triangles = quad ? 2 : 1;
    m_cornerCount += triangles * 3;
    counters.triangles += triangles;
    if (fogged)
        counters.fogged += triangles;
}

/* The corners from the last put down so far up to `end` are fogged, from the table and through the projection in
 * force: with those before them, where those are fogged alike. */
void ThrashRenderer::fogTo(nfs::u32 end)
{
    const nfs::u16 table = nfs::u16(m_fogTableIndex), view = m_fogViewNow;
    if (!m_fogs.empty() && m_fogs.back().end == m_vertexCount && m_fogs.back().table == table
        && m_fogs.back().view == view)
        m_fogs.back().end = end;
    else
        m_fogs.push_back({m_vertexCount, end, table, view});
}

void ThrashRenderer::forgetCorners(nfs::u32 corners)
{
    if (m_known.size() < corners)
        m_known.resize(corners);
    if (++m_cornerStamp != 0)
        return;
    // The stamps come round again: none of the corners kept may have the first ones.
    std::fill(m_known.begin(), m_known.end(), Known());
    m_cornerStamp = 1;
}

ThrashRenderer::OpenRun ThrashRenderer::openRun(bool full, nfs::u32 triangles)
{
    if (m_vertexCount + triangles * 3 > s_maxVertices || m_cornerCount + triangles * 3 > s_maxCorners)
        renderPending();
    m_runFogged = settle(full);
    m_pendingOneColour = false;  // not looked at: a car's or a sign's are shaded
    if (m_indices.size() < m_indexCount + triangles * 3)
        m_indices.resize(std::max<std::size_t>(m_indexCount + triangles * 3, m_indices.size() * 2));
    nfs::u32* const index = m_indices.data() + m_indexCount;
    return { m_vertices, m_vertexCount, index, index, m_known.data(), m_cornerStamp,
             { nfs::u8(m_textureLayer), 0, 0, 0 } };
}

void ThrashRenderer::closeRun(const OpenRun& run)
{
    const nfs::u32 corners = nfs::u32(run.index - run.begun);
    if (corners == 0 && run.vertex == m_vertexCount)
        return;
    const nfs::u32 end = m_indexCount + corners;
    if (m_runFogged && run.vertex != m_vertexCount)
        fogTo(run.vertex);
    // Right after the run before it, it is more of the same.
    const nfs::u32 batchRuns = m_batches.empty() ? 0 : m_batches.back().runEnd;
    if (m_runs.size() > batchRuns && m_runs.back().end == m_vertexCount)
    {
        m_runs.back().end = run.vertex;
        m_runs.back().indexEnd = end;
    }
    else
    {
        m_runs.push_back({ m_vertexCount, run.vertex, m_indexCount, end });
    }
    m_vertexCount = run.vertex;
    m_indexCount = end;
    m_cornerCount += corners;
    s_counters.triangles += corners / 3;
    if (m_runFogged)
        s_counters.fogged += corners / 3;
}

}
