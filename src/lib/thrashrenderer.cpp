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
 * goes out as it is. */
static const char g_vertexShader[] = ""
"invariant gl_Position;"
"in vec3 g_position;"
"in vec4 g_color;"
"in vec3 g_texCoord;"
"in vec4 g_layerFog;"
"out vec3 v_texCoord;"
"\n#ifdef NFS_FLAT\n"
"flat out vec3 v_color;"
"flat out float v_alpha;"
"\n#else\n"
"out vec3 v_color;"
"out float v_alpha;"
"\n#endif\n"
"out float v_clear;"
"uniform vec4 u_scale;"
"uniform float u_depthFrom;"
"void main()"
"{"
"    float oow = g_texCoord.p > 1e-30 && g_texCoord.p < 1e30 ? g_texCoord.p : 1.0;"
"    float w = 1.0 / oow;"
/* Divided, not times w: the same on a GPU that divides by a reciprocal, as every Adreno does, and a rounding less on
 * one that divides -- enough there to move a cut-out's edge by a pixel. */
"    v_texCoord = vec3(g_texCoord.st / 256.0 / oow, g_layerFog.x);"
"\n#ifdef NFS_FLAT\n"
"    v_color = g_color.rgb;"
"    v_alpha = g_color.a;"
"\n#else\n"
"    v_color = g_color.rgb * w;"
"    v_alpha = g_color.a * w;"
"\n#endif\n"
"    v_clear = 1.0 - g_layerFog.z / 255.0;"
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
 * white texture (setTexture), so that the colour is always the two multiplied.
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
 * hidden by the depth are never shaded.  The smoke and the spray keep the
 * discard: they write their depth, and a puff drawn later is compared with it.
 * So do the cut-outs, but for the hidden ones, drawn last (DrawPlan): NFS_CUT
 * with NFS_FADE.
 *
 * Without the alpha test the alpha is 1: such a batch is opaque all over. */
static const char g_fragmentShader[] =
"in vec3 v_texCoord;"
"\n#ifdef NFS_FLAT\n"
"flat in vec3 v_color;"
"flat in float v_alpha;"
"\n#else\n"
"in vec3 v_color;"
"in float v_alpha;"
"\n#endif\n"
"in float v_clear;"
"layout (location=0) out vec4 o_color;"
"uniform highp sampler2DArray u_texture;"
"\n#ifdef NFS_FOG\n"
"uniform vec3 u_fogColor;"
"\n#endif\n"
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
"\n#ifdef NFS_FLAT\n"
"    float across = 1.0;"
"\n#else\n"
"    float across = gl_FragCoord.w;"
"\n#endif\n"
"    vec4 textureColor;"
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
"\n#else\n"
"    textureColor = texture(u_texture, v_texCoord);"
"\n#endif\n"
"    float alpha = 1.0;"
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
"\n#ifdef NFS_FADE\n"
"    if (alpha <= u_alphaRef) alpha = 0.0;"
"\n#else\n"
"    if (alpha <= u_alphaRef) discard;"
"\n#endif\n"
"\n#endif\n"
"    vec3 color = v_color * across * textureColor.rgb;"
"\n#ifdef NFS_FOG\n"
"    color = (color - u_fogColor) * v_clear + u_fogColor;"
"\n#endif\n"
"\n#ifdef NFS_GAMMA\n"
"    color = pow(max(color, vec3(0.0)), vec3(1.0 / max(u_gamma, 0.001)));"
"\n#endif\n"
"    o_color = vec4(color, alpha);"
"}";

static const nfs::u32 s_maxVertices = ThrashRenderer::s_maxVertices;

// The vertex ring's size: more than a draw can hold (s_maxVertices), so that any draw fits in one go.
static constexpr nfs::u32 kRingVertices = 1u << 17;
static_assert(kRingVertices >= ThrashRenderer::s_maxVertices, "a draw must fit in the vertex ring");

// The index ring's size: a draw's corners at most.
static constexpr nfs::u32 kRingIndices = 1u << 18;
static_assert(kRingIndices >= ThrashRenderer::s_maxCorners, "a draw's indices must fit in their ring");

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
// OpenGL ES asks for (GL_SUBPIXEL_BITS); 0 with 8, too little to matter.
static std::atomic<float> s_cornerMoves{ 0.f };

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

ThrashRenderer::ThrashRenderer(Renderer* renderer)
    :   m_renderer(renderer)
    ,   m_depthBuffer(0)
    ,   m_framebuffer(0)
    ,   m_vertexBuffer(0)
    ,   m_vertexArray(0)
    ,   m_samplers{}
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
        for (Program& program : m_programs)
            if (program.id)
                glDeleteProgram(program.id);
        if (m_vertexShader)
            glDeleteShader(m_vertexShader);
        glDeleteSamplers(8, m_samplers);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteRenderbuffers(1, &depthBuffer);
        glDeleteBuffers(2, buffers);
        glDeleteVertexArrays(1, &vertexArray);
    });
    glthread::finish();
    giveVertices(m_vertices);
}

/* NFS_QCOM_BINNING (the Advanced screen's binning_gpu or binning_direct): how an Adreno splits the frame into
 * tiles, through GL_QCOM_binning_control -- "gpu" for its GPU-optimised binning, "direct" for no tiles at all.
 * Only how the GPU goes about the frame, never what it draws; a test bench for slow Adrenos. */
static void qcomBinningHint()
{
    const char* value = SDL_getenv("NFS_QCOM_BINNING");
    if (!value || !*value)
        return;
    const char* extensions = (const char*)glGetString(GL_EXTENSIONS);
    if (!extensions || !std::strstr(extensions, "GL_QCOM_binning_control"))
    {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[GFX] QCOM binning hint %s: no GL_QCOM_binning_control", value);
        return;
    }
    constexpr GLenum kBinningControlHint = 0x8FB0, kGpuOptimized = 0x8FB2, kDirectToFramebuffer = 0x8FB3;
    const bool direct = std::strcmp(value, "direct") == 0;
    glHint(kBinningControlHint, direct ? kDirectToFramebuffer : kGpuOptimized);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[GFX] QCOM binning hint %s (GL error 0x%x)",
                direct ? "direct" : "gpu", glGetError());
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
    s_cornerMoves = subpixelBits < 8 ? 1.f / 16.f : 0.f;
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
    for (int i = 0; i < 8; ++i)
    {
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_MIN_FILTER, (i & 4) ? GL_LINEAR : GL_LINEAR_MIPMAP_NEAREST);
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
    qcomBinningHint();
    compileShaders();

    // The vertex array: a draw points it at its own place in the ring (pointAt).
    m_ringBytes = std::size_t(kRingVertices) * sizeof(ThrashVertex);
    glBindVertexArray(m_vertexArray);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(m_ringBytes), nullptr, GL_STREAM_DRAW);
    pointAt(0);
    for (const GLuint attribute : {kPosition, kColor, kTexCoord, kLayerFog})
        glEnableVertexAttribArray(attribute);
    glGenBuffers(1, &m_indexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_indexBuffer);  // kept by the vertex array
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(kRingIndices * sizeof(GLushort)), nullptr, GL_STREAM_DRAW);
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

/* The variants the frame's common batches use made at the start, the rest when a batch first asks for one. */
void ThrashRenderer::compileShaders()
{
    m_vertexShader = compileShader(GL_VERTEX_SHADER, "", g_vertexShader);
    m_flatVertexShader = compileShader(GL_VERTEX_SHADER, "#define NFS_FLAT\n", g_vertexShader);
    for (const int variant : {0, kKill, kFog, kKill | kFog, kCut | kFog, kCut | kLift | kFog, kCut | kFog | kFade,
                              kCut | kLift | kFog | kFade, kFlat | kKill, kFlat | kKill | kFog, kKill | kFade,
                              kKill | kFog | kFade, kFlat | kKill | kFade, kFlat | kKill | kFog | kFade, kFlat,
                              kFlat | kFog})
        program(variant);
}

ThrashRenderer::Program& ThrashRenderer::program(int variant)
{
    if (variant & kChroma)
        variant |= kKill;  // the key's own discard is in its block
    Program& p = m_programs[variant];
    if (p.id)
        return p;
    std::string defines;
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
    const GLuint vertex = variant & kFlat ? m_flatVertexShader : m_vertexShader;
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
    glScissor(GLint(minX), m_inWindow ? GLint(m_renderer->m_height) - GLint(maxY) : GLint(minY), GLsizei(maxX - minX),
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
        m_inWindow = toWindow && m_renderer->windowTakesPicture();
        m_pictureOld = m_pictureOld && m_inWindow;
        if (toWindow && drawsInWindow() && m_toldInWindow != int(m_inWindow))
        {
            m_toldInWindow = m_inWindow;
            SDL_Log("[GFX] the race is drawn %s", m_inWindow ? "straight to the window" : "in a texture, then copied");
        }
    }
    const Uint64 from = m_inWindow && whole ? SDL_GetTicksNS() : 0;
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
 * and past the last w what it is there. */
struct FogLines
{
    const std::array<float, 64>* table = nullptr;
    bool none = true;
    float line[64][2];  // start, slope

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
        for (std::size_t i = 0; i < 63; ++i)
        {
            const float rise = of[i + 1] - of[i];
            line[i][0] = 255.0f * of[i] - rise * s_ways[i][1] + 0.5f;
            line[i][1] = rise * s_ways[i][0];
        }
        line[63][0] = 255.0f * of[63] + 0.5f;
        line[63][1] = 0.0f;
    }
};

#if defined(__ARM_NEON)
/* Whether every lane is all ones. */
static inline bool allLanes(uint32x4_t lanes)
{
#if defined(__aarch64__)
    return vminvq_u32(lanes) == 0xffffffffu;
#else
    const uint32x2_t both = vand_u32(vget_low_u32(lanes), vget_high_u32(lanes));
    return (vget_lane_u32(both, 0) & vget_lane_u32(both, 1)) == 0xffffffffu;
#endif
}

/* The fogs of 4 * kFours corners at once, from `out` on, into their layerFog: the byte plainFog gives each, without
 * its divisions one by one.
 *
 * 1/w over the length plainFog divides it by is one over the w the table is asked for.  Its bits tell the line
 * (FogLines): the table's w's, 1, 8/7, 8/6 and 8/5 of a power of two, are 8, 7, 6 and 5 eighths of one the other way
 * up, so that each step takes the same 2^21 off the bits, all the way.  The roots and the reciprocals are the
 * estimates and two of Newton's steps each: 32 bits have neither four at a time, and a Cortex-A53 stands still for
 * arm64's.
 *
 * The roundings are others than plainFog's.  Both lie next to the exact fog: w within 2^-20 of itself, and as a line
 * rises by 255 at most over an eighth of w, the fog within 2^-9 of a 255th by it; the line's own two numbers and the
 * sum add less than 2^-11.  So where it is further than 2^-7, kClose, from where the byte changes, the byte is
 * plainFog's; a corner closer than that is given to plainFog itself, one in sixty or so.  The line through the table
 * has no steps, so a w taken to the line beside its own changes none of this.  False, and nothing kept, when a corner
 * has a 1/w not positive, or out of the range this holds in.
 *
 * Eight at a time take little longer than four, for an in-order core has something to do while a result is on its
 * way. */
template <int kFours>
static inline bool fogBytes(ThrashVertex* out, const FogView& view, const FogLines& lines)
{
    constexpr float kClose = 0x1p-7f;
    const auto each = [](const auto& step) {
        for (int g = 0; g < kFours; ++g)
            step(g);
    };
    float32x4_t oow[kFours], over[kFours], root[kFours], inverse[kFours], w[kFours], raised[kFours];
    float32x4_t a[kFours], b[kFours];
    uint32x4_t whole[kFours], place[kFours];
    // Volatile keeps the reads in this order, one line of the cache after another: that is what a core fetches ahead by.
    const auto oowOf = [](const ThrashVertex& corner) { return *static_cast<const volatile float*>(&corner.oow); };
    each([&](int g) {
        const ThrashVertex* const v = out + 4 * g;
        oow[g] = vdupq_n_f32(oowOf(v[0]));
        oow[g] = vsetq_lane_f32(oowOf(v[1]), oow[g], 1);
        oow[g] = vsetq_lane_f32(oowOf(v[2]), oow[g], 2);
        oow[g] = vsetq_lane_f32(oowOf(v[3]), oow[g], 3);
    });
    if (view.view)
    {
        // The length of (x/z, y/z, 1), squared, and one over its root.
        const float32x4_t centre = vld1q_f32(view.centre), scale = vld1q_f32(view.inverse);
        each([&](int g) {
            const ThrashVertex* const v = out + 4 * g;
            a[g] = vcombine_f32(vld1_f32(&v[0].x), vld1_f32(&v[1].x));
            b[g] = vcombine_f32(vld1_f32(&v[2].x), vld1_f32(&v[3].x));
        });
        each([&](int g) { a[g] = vsubq_f32(a[g], centre); b[g] = vsubq_f32(b[g], centre); });
        each([&](int g) { a[g] = vmulq_f32(a[g], scale); b[g] = vmulq_f32(b[g], scale); });
        each([&](int g) { a[g] = vmulq_f32(a[g], a[g]); b[g] = vmulq_f32(b[g], b[g]); });
        each([&](int g) {
            a[g] = vcombine_f32(vpadd_f32(vget_low_f32(a[g]), vget_high_f32(a[g])),
                                vpadd_f32(vget_low_f32(b[g]), vget_high_f32(b[g])));
        });
        each([&](int g) { a[g] = vaddq_f32(a[g], vdupq_n_f32(1.0f)); });
        each([&](int g) { root[g] = vrsqrteq_f32(a[g]); });
        for (int step = 0; step < 2; ++step)
        {
            each([&](int g) { b[g] = vmulq_f32(a[g], root[g]); });
            each([&](int g) { b[g] = vrsqrtsq_f32(b[g], root[g]); });
            each([&](int g) { root[g] = vmulq_f32(root[g], b[g]); });
        }
        each([&](int g) { oow[g] = vmulq_f32(oow[g], root[g]); });
    }
    /* 2^-40 <= 1/w < 2^40 by its bits: no zero, no negative, no infinity, no NaN; nor was the length one of those,
     * whose root's estimate is 0 or a NaN. */
    uint32x4_t fits = vdupq_n_u32(~0u);
    each([&](int g) {
        fits = vandq_u32(fits, vcltq_u32(vsubq_u32(vreinterpretq_u32_f32(oow[g]), vdupq_n_u32(0x2b800000)),
                                         vdupq_n_u32(0x53800000 - 0x2b800000)));
    });
    // The line, the first for a w under 1, the last past the table; and the w, no less than 1.
    each([&](int g) { place[g] = vqsubq_u32(vdupq_n_u32(0x3f800000), vreinterpretq_u32_f32(oow[g])); });
    each([&](int g) { inverse[g] = vrecpeq_f32(oow[g]); });
    each([&](int g) { place[g] = vminq_u32(vshrq_n_u32(place[g], 21), vdupq_n_u32(63)); });
    for (int step = 0; step < 2; ++step)
    {
        each([&](int g) { b[g] = vrecpsq_f32(oow[g], inverse[g]); });
        each([&](int g) { inverse[g] = vmulq_f32(inverse[g], b[g]); });
    }
    if (!allLanes(fits))
        return false;
    each([&](int g) { w[g] = vmaxq_f32(inverse[g], vdupq_n_f32(1.0f)); });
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
    each([&](int g) { whole[g] = vcvtq_u32_f32(raised[g]); });  // the byte, but for a corner too close to where it changes
    each([&](int g) { over[g] = vcvtq_f32_u32(whole[g]); });
    each([&](int g) { over[g] = vsubq_f32(raised[g], over[g]); });
    // On its way from one byte to the next, further than kClose from both.
    each([&](int g) { place[g] = vcaltq_f32(vsubq_f32(over[g], vdupq_n_f32(0.5f)), vdupq_n_f32(0.5f - kClose)); });
    uint32x4_t clear = place[0];
    each([&](int g) { clear = vandq_u32(clear, place[g]); });
    each([&](int g) {
        const uint8x16_t bytes = vreinterpretq_u8_u32(whole[g]);
        vst1q_lane_u8(&out[4 * g].layerFog[2], bytes, 0);
        vst1q_lane_u8(&out[4 * g + 1].layerFog[2], bytes, 4);
        vst1q_lane_u8(&out[4 * g + 2].layerFog[2], bytes, 8);
        vst1q_lane_u8(&out[4 * g + 3].layerFog[2], bytes, 12);
    });
    if (!allLanes(clear))
        each([&](int g) {
            nfs::u32 clears[4];
            vst1q_u32(clears, place[g]);
            for (int i = 0; i < 4; ++i)
                if (!clears[i])
                    out[4 * g + i].layerFog[2] = plainFog(out[4 * g + i], view.view, *lines.table);
        });
    return true;
}
#endif

/* The fog of the corners from `out` to `end`, put down one after another, whichever polygons they are of. */
static void fogCorners(ThrashVertex* out, ThrashVertex* const end, const FogView& view, const FogLines& lines)
{
    while (out != end)
    {
        const std::ptrdiff_t left = end - out;
#if defined(__ARM_NEON)
        if (view.fits && left >= 8 && fogBytes<2>(out, view, lines))
        {
            out += 8;
            continue;
        }
        if (view.fits && left >= 4 && fogBytes<1>(out, view, lines))
        {
            out += 4;
            continue;
        }
        if (view.fits && left < 4)
        {
            const ThrashVertex last = end[-1];
            ThrashVertex four[4] = { out[0], left > 1 ? out[1] : last, last, last };
            if (fogBytes<1>(four, view, lines))
            {
                for (int i = 0; out != end; ++i, ++out)
                    out->layerFog[2] = four[i].layerFog[2];
                continue;
            }
        }
#endif
        for (ThrashVertex* const few = out + std::min<std::ptrdiff_t>(left, 4); out != few; ++out)
            out->layerFog[2] = plainFog(*out, view.view, *lines.table);
    }
}

/* A draw's corners finished, off the game's thread and the GL one: the far wrapped texture coordinates of its
 * triangles brought back (a quad has none, nor a run: finishQuad, openRun), and the fog of the fogged from the table
 * they were drawn under. */
static void finishDraw(ThrashDraw& draw)
{
    for (const ThrashRenderer::Finish& f : draw.finishes)
    {
        ThrashVertex* const out = draw.vertices + f.first;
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
        fogCorners(draw.vertices + fog.first, draw.vertices + fog.end, view, lines);
        for (nfs::u32 at = fog.first; at != fog.end && check; ++at)
            checkFog(draw.vertices[at], view.view, *lines.table, draw.vertices[at].layerFog[2]);
    }
}

static bool sameState(const ThrashRenderer::Batch& a, const ThrashRenderer::Batch& b)
{
    return a.page == b.page && a.levels == b.levels && a.format == b.format
           && a.wrapS == b.wrapS && a.wrapT == b.wrapT && a.zTest == b.zTest && a.zTestAlways == b.zTestAlways
           && a.zBuffer == b.zBuffer && a.alphaBlend == b.alphaBlend && a.cull == b.cull
           && a.chromaKey == b.chromaKey && a.cullMode == b.cullMode && a.clipMinX == b.clipMinX
           && a.clipMinY == b.clipMinY && a.clipMaxX == b.clipMaxX && a.clipMaxY == b.clipMaxY
           && a.gamma == b.gamma && a.solid == b.solid && a.cutOut == b.cutOut && a.cabin == b.cabin
           && (!a.fogged || !b.fogged || a.fogColor == b.fogColor);
}

/* Whether a batch is drawn with blending: not where each pixel it draws is opaque.  Cut-outs that leave no depth are
 * (DrawPlan's hidden ones): their cut pixels are blended with an alpha of 0. */
static bool blended(const ThrashRenderer::Batch& batch)
{
    return !batch.solid && !(batch.cutOut && batch.zBuffer);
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
 * after everything that was before it (findAgain).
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
        const Mirror mirror = mirrorOf(draw);
        if (mirror.first != mirror.end)
        {
            group(draw, mirror.scene, mirror.end);
            order(draw, mirror.first, mirror.scene, kMirrorSkyDepth);
            for (std::size_t i = mirror.first; i < mirror.end; ++i)
                m_seen[i].drawn = true;
        }
        covers(draw, skyOf(draw, 0));
        if (mirror.first != mirror.end)
            m_front.push_back(windowOf(draw, draw.batches[mirror.first]));
        for (std::size_t from = 0, end; from < draw.batches.size(); from = end)
        {
            end = viewEnd(draw, from);
            const std::size_t scene = from + skyOf(draw, from);
            group(draw, scene, end);
            order(draw, from, scene, 1.f);
        }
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
            // One comparison tells it of most.
            if (other.x1 <= x0 || x1 <= other.x0 || other.y1 <= y0 || y1 <= other.y0)
                return false;
            both = { std::max(x0, other.x0), std::max(y0, other.y0), std::min(x1, other.x1), std::min(y1, other.y1) };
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
     * blended -- and the rest, which end it. */
    enum Kind : nfs::u32 { kSolid, kCutOuts, kBlended, kOnLight, kOther };

    // A batch: where its vertices, quads and runs begin, how many corners it has.
    struct Seen
    {
        nfs::u32 first, quad, run, corners;
        Kind kind;
        bool again;     // opaque, a polygon of it laid on one before it (findAgain)
        bool drawn;     // before its turn: a cover, or the mirror's
        bool under;     // compares none, and is drawn after the mirror instead of before it (mirrorOf)
        nfs::u32 next;  // the next batch of its group
        // boxOf's, once it was asked: what the batch covers, and its nearest and its farthest, in the game's depths.
        bool boxed = false;
        Box box = {};
        float nearest = 0.f, farthest = 0.f;
    };
    struct Group
    {
        nfs::u32 head, last;
        Step step;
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
        nfs::u32 corners[3];
        nfs::u32 at, step;
        Box box;
        float depth, across, down;
    };
    // The mirror's batches: its sky up to `scene`, the rest up to `end`; none where `end` is `first`.
    struct Mirror
    {
        std::size_t first, scene, end;
    };
    // What is asked of a group by every batch that looks for its own, apart from the rest for the sake of the cache.
    struct Asked
    {
        nfs::u32 page;     // sameState's first question
        Kind kind;
        nfs::u32 stretch;  // the first group of its stretch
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
        m_seen.resize(draw.batches.size());
        nfs::u32 first = 0, corner = 0, quad = 0, run = 0;
        for (std::size_t i = 0; i < draw.batches.size(); ++i)
        {
            const Batch& batch = draw.batches[i];
            m_seen[i] = { first, quad, run, batch.cornerEnd - corner, kindOf(batch), false, false, false,
                          kNone };
            first = batch.end;
            corner = batch.cornerEnd;
            quad = batch.quadEnd;
            run = batch.runEnd;
        }
        findAgain(draw);
    }

    /* Which opaque batches have a polygon that lies on one before it, corner on corner: at one depth all over, where
     * the later is seen.  A polygon is known by the bits of its corners' x and y, mixed and added up, the same
     * whichever corner comes first; two that only seem to lie so cost a few calls, no pixel.  Those of a run, a car's,
     * are left out: nothing opaque lies on a car. */
    void findAgain(const ThrashDraw& draw)
    {
        unsigned shift = 32 - 10;
        while ((std::size_t(1) << (32 - shift)) < draw.vertexCount / 2 && shift > 8)
            --shift;
        m_places.assign(std::size_t(1) << (32 - shift), 0);
        nfs::u32* const places = m_places.data();
        const nfs::u32 last = nfs::u32(m_places.size() - 1);
        const nfs::u32* const quads = draw.quads.data();
        const ThrashRenderer::Run* const runs = draw.runs.data();
        for (std::size_t i = 0; i < draw.batches.size(); ++i)
        {
            const Batch& batch = draw.batches[i];
            Seen& seen = m_seen[i];
            if (seen.kind == kOther)
                continue;
            bool again = false;
            nfs::u32 quad = seen.quad, run = seen.run;
            const nfs::u32 quadEnd = batch.quadEnd, runEnd = batch.runEnd;
            const auto cornerKey = [vertices = draw.vertices](nfs::u32 at) {
                nfs::u32 place[2];
                std::memcpy(place, &vertices[at], sizeof place);
                return place[0] ^ (place[1] << 16 | place[1] >> 16);
            };
            for (nfs::u32 at = seen.first, end = batch.end; at != end;)
            {
                if (run != runEnd && runs[run].first == at)
                {
                    at = runs[run++].end;
                    continue;
                }
                nfs::u32 key = cornerKey(at) + cornerKey(at + 1) + cornerKey(at + 2);
                if (quad != quadEnd && quads[quad] == at)
                {
                    key += cornerKey(at + 3);
                    ++quad;
                    ++at;
                }
                at += 3;
                key |= 1;  // 0 is a free place
                nfs::u32 to = key * 0x9e3779b1u >> shift;
                while (places[to] != 0 && places[to] != key)
                    to = (to + 1) & last;
                again |= places[to] == key;
                places[to] = key;
            }
            seen.again = again && seen.kind != kBlended;
        }
    }

    /* The least and the greatest x, y and z of the vertices from `v` to `end`; false, or a NaN among them, where one
     * is no number. */
    static bool reach(const ThrashVertex* v, const ThrashVertex* end, float (&low)[4], float (&high)[4])
    {
#if defined(__ARM_NEON)
        // Two at a time; the colour goes along in the fourth place, and nobody asks for it.
        float32x4_t low1 = vdupq_n_f32(1e9f), low2 = low1, high1 = vdupq_n_f32(-1e9f), high2 = high1;
        for (; end - v >= 2; v += 2)
        {
            const float32x4_t one = vld1q_f32(&v[0].x), two = vld1q_f32(&v[1].x);
            low1 = vminq_f32(low1, one);
            high1 = vmaxq_f32(high1, one);
            low2 = vminq_f32(low2, two);
            high2 = vmaxq_f32(high2, two);
        }
        if (v != end)
        {
            const float32x4_t one = vld1q_f32(&v->x);
            low1 = vminq_f32(low1, one);
            high1 = vmaxq_f32(high1, one);
        }
        vst1q_f32(low, vminq_f32(low1, low2));
        vst1q_f32(high, vmaxq_f32(high1, high2));
        return true;
#else
        std::fill(low, low + 4, 1e9f);
        std::fill(high, high + 4, -1e9f);
        bool numbers = true;
        for (; v != end; ++v)
        {
            const float at[3] = { v->x, v->y, v->z };
            for (int k = 0; k < 3; ++k)
            {
                numbers &= at[k] == at[k];
                low[k] = at[k] < low[k] ? at[k] : low[k];
                high[k] = at[k] > high[k] ? at[k] : high[k];
            }
        }
        return numbers;
#endif
    }

    // Batch `number` with what it covers and its depths, worked out the first time.
    const Seen& boxOf(const ThrashDraw& draw, std::size_t number)
    {
        Seen& seen = m_seen[number];
        if (seen.boxed)
            return seen;
        const Batch& batch = draw.batches[number];
        constexpr float kSane = 1e8f;
        float low[4], high[4];
        const bool sane = reach(draw.vertices + seen.first, draw.vertices + batch.end, low, high) && low[0] > -kSane
                          && low[1] > -kSane && low[2] > -kSane && high[0] < kSane && high[1] < kSane && high[2] < kSane;
        Box box{ -1e9f, -1e9f, 1e9f, 1e9f };  // of what the GPU may make anything
        if (sane)
            box = { low[0] - 1.f, low[1] - 1.f, high[0] + 1.f, high[1] + 1.f };
        seen.nearest = sane ? low[2] : -1e9f;
        seen.farthest = sane ? high[2] : 1e9f;
        const Box window = windowOf(draw, batch);
        seen.box = { std::max(box.x0, window.x0), std::max(box.y0, window.y0), std::min(box.x1, window.x1),
                     std::min(box.y1, window.y1) };
        seen.boxed = true;
        return seen;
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
     * or under those of all batches before it. */
    std::size_t viewEnd(const ThrashDraw& draw, std::size_t from) const
    {
        nfs::u32 top = ~0u, bottom = 0;
        for (std::size_t i = 0; i < draw.batches.size(); ++i)
        {
            const Batch& batch = draw.batches[i];
            if (i > from && batch.clipMaxY > batch.clipMinY && (batch.clipMinY >= bottom || batch.clipMaxY <= top)
                && skyOf(draw, i) != 0)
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
                || !sameWindow(batch, draw.batches[from]))
                break;
            ++end;
        }
        return end < draw.batches.size() && m_seen[end].kind < kBlended ? end - from : 0;
    }

    /* The rear-view mirror, where it can be drawn before the rest: the first other window with a sky of its own that
     * begins opaque, all it draws nearer than the main view.  Its sky then goes behind its scene and leaves a depth, and
     * the main view is not coloured under the mirror: in its window the game draws a sky, the mirror's sky over that and
     * the mirror's road over both.
     * The draw must be all of its frame.  What the game draws on the mirror's place before it must be behind the
     * covers' depth, or compare none, like the instruments: those compare the covers' then, over all of the main view,
     * and are under the mirror as before (Seen::under).  What comes after must compare none, or be nearer than the
     * mirror's sky. */
    Mirror mirrorOf(const ThrashDraw& draw)
    {
        const Mirror none = { 0, 0, 0 };
        constexpr float kSky = kMirrorSkyDepth * 65536.f, kMain = kCoverDepth * 65536.f + kAddedPassBias;
        if (!draw.last || !allCleared(draw))
            return none;
        std::size_t first = 1, sky = 0;
        for (; first < draw.batches.size(); ++first)
            if (draw.batches[first].solid && !sameWindow(draw.batches[first], draw.batches[first - 1])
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
        for (std::size_t i = skyOf(draw, 0); i < draw.batches.size(); i = i + 1 == first ? mirror.end : i + 1)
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
    static std::size_t windowEnd(const ThrashDraw& draw, std::size_t from)
    {
        std::size_t end = from + 1;
        while (end < draw.batches.size() && sameWindow(draw.batches[end], draw.batches[from]))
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
        if (!draw.last || !allCleared(draw))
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

    void group(const ThrashDraw& draw, std::size_t from, std::size_t end)
    {
        m_groups.clear();
        m_asked.clear();
        m_later.clear();
        nfs::u32 stretch = 0;
        bool light = false;  // whether the stretch has anything added
        Batch under;
        for (std::size_t i = from; i < end; ++i)
        {
            const Seen& seen = m_seen[i];
            if (seen.drawn)
                continue;
            if (seen.under)
            {
                under = draw.batches[i];
                under.zTest = true;
                under.zTestAlways = false;
            }
            const Batch& batch = seen.under ? under : draw.batches[i];
            const float depth = seen.under ? kCoverDepth : 0.f;
            if (!m_groups.empty() && (seen.again || (seen.kind == kOther) != (m_asked.back().kind == kOther)))
            {
                stretch = nfs::u32(m_groups.size());
                light = false;
            }
            Kind kind = seen.kind;
            const Box box = kind < kBlended && !(light && kind == kCutOuts) ? Box() : boxOf(draw, i).box;
            if (light && kind == kCutOuts && onLight(stretch, box))
                kind = kOnLight;
            light = light || added(batch, kind);
            if (compared(draw.batches[i]) && (kind >= kBlended || stretch != 0))
                m_later.push_back({ boxOf(draw, i).box, boxOf(draw, i).farthest });
            std::size_t to = m_groups.size();
            for (std::size_t k = m_groups.size(); k-- > stretch;)
            {
                const Asked& asked = m_asked[k];
                if (asked.kind == kind && asked.page == batch.page && m_groups[k].step.depth == depth
                    && sameState(m_groups[k].step.state, batch))
                {
                    to = k;
                    break;
                }
                // The cut-outs hide each other whichever comes first, and wait only for what is blended.
                if (kind >= kBlended && asked.kind >= kBlended && !(kind == kOnLight && asked.kind == kOnLight)
                    && box.touches(asked.box))
                    break;
            }
            if (to == m_groups.size())
            {
                m_asked.push_back({ batch.page, kind, stretch, box });
                m_groups.push_back({ nfs::u32(i), nfs::u32(i),
                                     { batch, seen.first, batch.end, 0, seen.corners, depth } });
                continue;
            }
            Group& joined = m_groups[to];
            m_asked[to].box.add(box);
            m_seen[joined.last].next = nfs::u32(i);
            joined.last = nfs::u32(i);
            Step& step = joined.step;
            step.end = batch.end;
            step.corners += seen.corners;
            step.state.mayKill = step.state.mayKill || batch.mayKill;
            step.state.oneColour = step.state.oneColour && batch.oneColour;
            if (!step.state.fogged)
                step.state.fogColor = batch.fogColor;
            step.state.fogged = step.state.fogged || batch.fogged;
        }
    }

    /* The steps of a view, its sky the batches from `sky` to `scene` at the depth `far`, and their indices.  A sky
     * nearer than the clear's depth, the mirror's, leaves it where it is opaque: the main view comes after it. */
    void order(ThrashDraw& draw, std::size_t sky, std::size_t scene, float far)
    {
        for (std::size_t from = 0, to = 0; from < m_groups.size(); from = to)
        {
            while (to < m_groups.size() && m_asked[to].stretch == from)
                ++to;
            for (std::size_t k = from; k < to; ++k)
                if (m_asked[k].kind == kSolid)
                    addGroup(draw, k);
            /* The track's cut-outs (leaves, fences, lattices) nearest first.  The game gives them farthest first, as
             * blending needs it, but a pixel of theirs is drawn whole or not at all, so that the depth alone says
             * which is seen; the nearest first, the GPU can leave out some of what they hide.  Turning the order
             * round is enough: the groups here, the triangles of each where its indices are written. */
            const std::size_t cutOuts = draw.steps.size();
            const bool nothingAfter = draw.last && far == 1.f;
            for (std::size_t k = to; k-- > from;)
                if (m_asked[k].kind == kCutOuts)
                {
                    addGroup(draw, k);
                    reverse(draw.order.data() + draw.steps.back().indexAt, draw.steps.back().corners);
                }
            if (nothingAfter)
                takeHidden(draw, cutOuts);
            for (; sky < scene; ++sky)
                addAlone(draw, sky, far, far < 1.f && draw.batches[sky].solid);
            if (nothingAfter)
                addHidden(draw);
            for (std::size_t k = from; k < to; ++k)
                if (m_asked[k].kind >= kBlended)
                    addGroup(draw, k);
        }
    }

    void addGroup(ThrashDraw& draw, std::size_t number)
    {
        const Group& group = m_groups[number];
        draw.steps.push_back(group.step);
        draw.steps.back().indexAt = m_at;
        for (nfs::u32 i = group.head; i != kNone; i = m_seen[i].next)
            addIndices(draw, i);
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
            if (!oneQuad
                && !(least(far.depth - large.depth, far.across - large.across, far.down - large.down, both) > 0.f))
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
    static void reverse(nfs::u32* corners, nfs::u32 count)
    {
        for (nfs::u32 low = 0, high = count; low + 3 < high; low += 3)
        {
            high -= 3;
            std::swap_ranges(corners + low, corners + low + 3, corners + high);
        }
    }

    /* A batch's indices into `out`: a triangle's three vertices as they lie, a quad's a b c and c d a, the order
     * both were drawn in as two triangles, a run's its own. */
    void indices(const ThrashDraw& draw, std::size_t number, nfs::u32* out) const
    {
        const Batch& batch = draw.batches[number];
        const nfs::u32 end = batch.end;
        nfs::u32 at = m_seen[number].first;
        const nfs::u32* quad = draw.quads.data() + m_seen[number].quad;
        const nfs::u32* const quadEnd = draw.quads.data() + batch.quadEnd;
        const ThrashRenderer::Run* run = draw.runs.data() + m_seen[number].run;
        const ThrashRenderer::Run* const runEnd = draw.runs.data() + batch.runEnd;
        // A run whose corners were all there already has none of its own: it may stand at the batch's end.
        while (at != end || run != runEnd)
        {
            if (run != runEnd && run->first == at)
            {
                out = std::copy(draw.indices.data() + run->indexFirst, draw.indices.data() + run->indexEnd, out);
                at = run->end;
                ++run;
                continue;
            }
            out[0] = at;
            out[1] = at + 1;
            out[2] = at + 2;
            if (quad != quadEnd && *quad == at)
            {
                out[3] = at + 2;
                out[4] = at + 3;
                out[5] = at;
                out += 6;
                at += 4;
                ++quad;
                continue;
            }
            out += 3;
            at += 3;
        }
    }

    // Kept from one draw to the next for the room they have.
    std::vector<Seen> m_seen;
    std::vector<Cover> m_covers;  // drawn before all others but the mirror
    std::vector<nfs::u32> m_under;  // mirrorOf's
    std::vector<nfs::u32> m_places;  // findAgain's: the polygons' keys, each where its bits say or in the next free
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
 * laid on another corner on corner, stays whole. */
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
    }

    // Every texture forgotten.
    void forget() { m_pages.clear(); }

    void cut(ThrashDraw& draw)
    {
        if (draw.alphaTestRef * 255.f < float(kLit) - 0.5f || !worthALook(draw))
            return;
        // Every triangle's pieces first, their new corners behind the draw's, and what each texture's would save.
        m_vertices = draw.vertices;
        m_next = draw.vertexCount;
        m_pieces.clear();
        m_cuts.clear();
        each(draw, [&](const Step& step, const nfs::u32* corners, const Seen* seen) {
            const std::size_t before = m_pieces.size();
            if (seen)
            {
                Tally& tally = tallyOf(step, seen);
                if (tally.cut && !pieces(draw, step.state, *seen, corners, tally.saved))
                    tally.cut = false;
            }
            m_cuts.push_back(nfs::u32(m_pieces.size() - before));
        }, [](Step&) {});
        bool any = false;
        for (const Tally& tally : m_tallies)
            any = any || tally.cut;
        if (!any || 2 * draw.order.size() + m_pieces.size() > ThrashRenderer::s_maxCorners)
            return;
        draw.vertexCount = m_next;
        const nfs::u32 *piece = m_pieces.data(), *cuts = m_cuts.data();
        bool changed = false, emptied = false;
        m_out.clear();
        each(draw, [&](const Step& step, const nfs::u32* corners, const Seen* seen) {
            const bool cut = seen && tallyOf(step, seen).cut;
            changed = changed || cut;
            m_out.insert(m_out.end(), cut ? piece : corners, cut ? piece + *cuts : corners + 3);
            piece += *cuts++;
        }, [&](Step& step) {
            if (changed)
            {
                step.indexAt = nfs::u32(draw.order.size());
                step.corners = nfs::u32(m_out.size());
                for (const nfs::u32 vertex : m_out)
                    step.end = std::max(step.end, vertex + 1);
                draw.order.insert(draw.order.end(), m_out.begin(), m_out.end());
                emptied = emptied || m_out.empty();
            }
            changed = false;
            m_out.clear();
        });
        if (emptied)
            draw.steps.erase(std::remove_if(draw.steps.begin(), draw.steps.end(),
                                            [](const Step& step) { return step.corners == 0; }),
                             draw.steps.end());
    }

private:
    using Batch = ThrashRenderer::Batch;
    using Step = ThrashRenderer::Step;

    // The least alpha a texel can be seen with, of 255: the game's alpha test takes what is above 16 (setAlphaTestRef).
    static constexpr nfs::u32 kLit = 16;
    // What a piece costs besides its pixels, in pixels: its corners, twice over on a GPU that draws in tiles.
    static constexpr float kPiece = 150.f;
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
                const nfs::u8* const at = texels.data() + (std::size_t(y) * size + x) * bytes;
                const nfs::u32 alpha = format == TF_ARGB_8888   ? at[3]
                                       : format == TF_ARGB_4444 ? (at[1] >> 4) * 17u
                                                                : (at[0] & 1) * 255u;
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

    /* The triangles of a draw's steps that may be cut, one after another, each with what is seen of its texture, or
     * null where that is drawn whole; and after each step's `after`. */
    template <typename Triangle, typename After>
    void each(ThrashDraw& draw, const Triangle& triangle, const After& after)
    {
        for (Step& step : draw.steps)
        {
            const Batch& state = step.state;
            const bool compares = state.zTest && !state.zTestAlways && step.depth == 0.f;
            if (!blended(state) || !state.mayKill || state.chromaKey || state.cutOut || state.levels != 1
                || (state.zTest && state.zBuffer) || (compares && state.alphaBlend) || state.page >= m_pages.size())
                continue;
            const auto& page = m_pages[state.page];
            for (nfs::u32 at = step.indexAt; at != step.indexAt + step.corners; at += 3)
            {
                const nfs::u32* const corners = draw.order.data() + at;
                const std::size_t layer = draw.vertices[corners[0]].layerFog[0];
                const Seen* const seen = layer < page.size() ? page[layer].get() : nullptr;
                triangle(step, corners, seen && seen->toEdge && !(state.wrapS && state.wrapT) ? nullptr : seen);
            }
            after(step);
        }
    }

    // A texture's tally in a step's view; the last one asked for is nearly always the one.
    Tally& tallyOf(const Step& step, const Seen* seen)
    {
        const Batch& state = step.state;
        const nfs::u32 window[4] = { state.clipMinX, state.clipMinY, state.clipMaxX, state.clipMaxY };
        const auto same = [&](const Tally& tally) {
            return tally.seen == seen && std::equal(window, window + 4, tally.window);
        };
        if (m_last < m_tallies.size() && same(m_tallies[m_last]))
            return m_tallies[m_last];
        m_last = std::size_t(std::find_if(m_tallies.begin(), m_tallies.end(), same) - m_tallies.begin());
        if (m_last == m_tallies.size())
            m_tallies.push_back({ seen, { window[0], window[1], window[2], window[3] }, 0, 0.f, false });
        return m_tallies[m_last];
    }

    // Whether any texture's triangles are so large that cutting them may pay: those are marked `cut`.
    bool worthALook(ThrashDraw& draw)
    {
        m_tallies.clear();
        each(draw, [&](const Step& step, const nfs::u32* corners, const Seen* seen) {
            if (!seen)
                return;
            const ThrashVertex &a = draw.vertices[corners[0]], &b = draw.vertices[corners[1]],
                               &c = draw.vertices[corners[2]];
            Tally& tally = tallyOf(step, seen);
            ++tally.triangles;
            tally.saved += std::fabs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) * 0.5f;
        }, [](Step&) {});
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
    bool pieces(const ThrashDraw& draw, const Batch& state, const Seen& seen, const nfs::u32* corners, float& saved)
    {
        Corner whole[3];
        nfs::u32 alpha = 0;
        float s[3], t[3], far = 0.f;
        for (int i = 0; i < 3; ++i)
        {
            const ThrashVertex& v = draw.vertices[corners[i]];
            if (!(v.oow > 1e-9f && v.oow < 1e9f))
                return false;
            whole[i] = { { v.x, v.y, v.z, v.oow },
                         { float(v.color & 0xff), float(v.color >> 8 & 0xff), float(v.color >> 16 & 0xff),
                           float(v.color >> 24) }, v.u, v.v, float(v.layerFog[2]) * v.oow, corners[i] };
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
        if (const float move = s_cornerMoves; move != 0.f && state.zTest && !state.zTestAlways)
            comeNearer(whole, move);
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
                        m_pieces.insert(m_pieces.end(), { a[0].vertex, a[i - 1].vertex, a[i].vertex });
                }
        }
        return true;
    }

    /* For the new corners of a triangle that lies on another, the light on the road, on a GPU that moves each corner by
     * so much (s_cornerMoves).  Its depth goes along, and near the car, where the road's changes by fifty steps from
     * one row to the next, that is more than the step an added pass is nearer (kAddedPassBias).  The draw's corners are
     * the road's too, moved as they are; a new one is not, and the light would dip under the road.  So it comes nearer
     * by what the depth changes over such a move, at most by all the triangle's, where it is seen from the side. */
    static void comeNearer(Corner (&c)[3], float move)
    {
        const auto from = [&c](int i, int k) { return c[i].place[k] - c[0].place[k]; };
        const float bx = from(1, 0), by = from(1, 1), bz = from(1, 2);
        const float dx = from(2, 0), dy = from(2, 1), dz = from(2, 2);
        const float change = (std::fabs(bz * dy - dz * by) + std::fabs(dz * bx - bz * dx)) * move;
        const float twice = std::fabs(bx * dy - dx * by), most = std::max({ 0.f, bz, dz }) - std::min({ 0.f, bz, dz });
        const float nearer = change < twice * most ? change / twice : most;
        for (Corner& corner : c)
            corner.place[2] -= nearer;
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
        Corner other[8];
        std::copy(whole, whole + 3, out);
        int count = 3;
        const auto cutAt = [&](float Corner::*coordinate, float at, float sign) {
            count = side(out, count, coordinate, at, sign, other);
            std::copy(other, other + count, out);
        };
        if (part.s0 > box.s0)
            cutAt(&Corner::u, part.s0, 1.f);
        if (part.s1 < box.s1)
            cutAt(&Corner::u, part.s1, -1.f);
        if (part.t0 > box.t0)
            cutAt(&Corner::v, part.t0, 1.f);
        if (part.t1 < box.t1)
            cutAt(&Corner::v, part.t1, -1.f);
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

    /* What of a polygon has a coordinate past `at` (`sign` 1) or before it (-1): a coordinate over oow, so that it is
     * told, and found on a side, without the division.  A side's new corner is worked out from the same end whichever
     * way round it is asked: two triangles with a side in common keep it so. */
    static int side(const Corner* in, int count, float Corner::*coordinate, float at, float sign, Corner* out)
    {
        const auto past = [&](const Corner& c) { return sign * (c.*coordinate - at * c.place[3]); };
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
    ThrashVertex* m_vertices = nullptr;  // the draw's
    nfs::u32 m_next = 0;                 // where the next new corner goes
    // Kept from one draw to the next for the room they have: its textures; its triangles' pieces, how much of them each
    // one has; a step's new indices.
    std::vector<Tally> m_tallies;
    std::size_t m_last = 0;
    std::vector<nfs::u32> m_pieces, m_cuts, m_out;
};

/* The finisher's thread: draws handed over by renderPending, finished in turn (finishDraw), planned (DrawPlan) and
 * trimmed (Trimmer), each marked ready for the GL thread, which waits for it before drawing it -- by then, nearly
 * always, it is.  Between them the textures come, each before the draws that were made with it. */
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
            m_trimmer.cut(*draw);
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
    Trimmer m_trimmer;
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

void ThrashRenderer::flush()
{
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
    batch.cutOut = m_cutOut;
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

/* The plan's indices after the last draw's in the index ring, written as the vertices are (drawPending); its
 * vertex array is bound, and the buffer with it.  They count from the draw's first vertex, which 16 bits do for
 * (s_maxVertices): half the bytes to write, and for the GPU to read, once for the tiles' lists and again to draw.
 * Returns the place of the first. */
std::size_t ThrashRenderer::placeIndices(const ThrashDraw& draw)
{
    const std::size_t count = draw.order.size();
    if (m_indexRingAt + count > kRingIndices)
    {
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(kRingIndices * sizeof(GLushort)), nullptr, GL_STREAM_DRAW);
        m_indexRingAt = 0;
    }
    const std::size_t at = m_indexRingAt;
    const GLintptr offset = GLintptr(at * sizeof(GLushort));
    const GLsizeiptr bytes = GLsizeiptr(count * sizeof(GLushort));
    const auto place = [&](GLushort* out) {
        const nfs::u32* const order = draw.order.data();  // asked once, or each number written has it asked again
        for (std::size_t i = 0; i < count; ++i)
            out[i] = GLushort(order[i]);
    };
    void* mapped = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, offset, bytes,
                                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    bool written = false;
    if (mapped)
    {
        place(static_cast<GLushort*>(mapped));
        written = glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER) == GL_TRUE;
    }
    if (!written)
    {
        std::vector<GLushort> indices(count);
        place(indices.data());
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, offset, bytes, indices.data());
    }
    m_indexRingAt += count;
    return at;
}

void ThrashRenderer::drawPending(const ThrashDraw& draw)
{
    const rendertrace::CpuScope timed(rendertrace::Cpu::Scene);
    rendertrace::begin(rendertrace::Span::Scene);
    rendertrace::pass();
    rendertrace::draws(std::uint32_t(draw.steps.size()));
    bindTarget();
    glBindVertexArray(m_vertexArray);
    glViewport(0, 0, draw.width, draw.height);
    ++m_drawSerial;
    // glOrtho(0, w, 0, h, 0, -65536): a scale here, and -1 added in the vertex shader.
    constexpr float kDepthScale = 2.0f / 65536.0f;
    // The last where y begins: at the first row of the picture's texture, or at the window's last (m_inWindow).
    const float up = m_inWindow ? -1.0f : 1.0f;
    const float scale[4] = { 2.0f / float(draw.width), up * 2.0f / float(draw.height), kDepthScale, -up };
    glActiveTexture(GL_TEXTURE0);

    /* The vertices after the last draw's in the ring, written without waiting for the GPU, which reads
     * only what earlier draws put before them; a full ring is given new storage, the old left to the
     * draws still reading it. */
    const std::size_t bytes = sizeof(ThrashVertex) * draw.vertexCount;
    glBindBuffer(GL_ARRAY_BUFFER, m_vertexBuffer);
    if (m_ringAt + bytes > m_ringBytes)
    {
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(m_ringBytes), nullptr, GL_STREAM_DRAW);
        m_ringAt = 0;
    }
    void* mapped = glMapBufferRange(GL_ARRAY_BUFFER, GLintptr(m_ringAt), GLsizeiptr(bytes),
                                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    bool written = false;
    if (mapped)
    {
        std::memcpy(mapped, draw.vertices, bytes);
        written = glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE;
    }
    if (!written)
        glBufferSubData(GL_ARRAY_BUFFER, GLintptr(m_ringAt), GLsizeiptr(bytes), draw.vertices);
    pointAt(m_ringAt);
    m_ringAt += bytes;
    const std::size_t indexAt = placeIndices(draw);

    nfs::u32 solidCorners = 0;
    const Batch* previous = nullptr;
    Program* current = nullptr;
    bool scissor = false;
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
        /* Blended and writing no depth, a pixel the alpha test cuts is one of alpha 0: the same picture, and the
         * GPU keeps its early depth test, which a discard takes from the whole draw. */
        if ((variant & (kKill | kCut)) && !(variant & kChroma) && blended(batch) && !(batch.zTest && batch.zBuffer))
            variant |= kFade;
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
            || (batch.levels <= 1) != (previous->levels <= 1))
            glBindSampler(0, m_samplers[(batch.wrapS ? 1 : 0) + (batch.wrapT ? 2 : 0) + (batch.levels <= 1 ? 4 : 0)]);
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
        const bool biased = !batch.alphaBlend && batch.zTest && !batch.zTestAlways;
        const float depthFrom = biased ? -1.0f - kAddedPassBias * kDepthScale : -1.0f;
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
}

// Read as each triangle is taken: the mode a triangle is fogged by is the one
// it was drawn in.
void ThrashRenderer::setFogMode(nfs::u32 mode)
{
    m_fogMode = mode;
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
    auto found = m_textures.find(address);
    if (found == m_textures.end())
        found = m_textures.find(0);
    if (found == m_textures.end())
        return;
    const Texture& texture = found->second;
    // Another texture on the same page is the same batch: only the corners' layer changes.
    if (texture.page != m_texturePage || texture.levels != m_textureLevels || texture.format != m_textureFormat)
        flush();
    m_texture = texture.index;
    m_textureLevels = texture.levels;
    m_textureFormat = texture.format;
    m_texturePage = texture.page;
    m_textureLayer = texture.layer;
    m_textureOpaque = texture.opaque;
    m_textureCutOut = texture.cutOut;
    found->second.useStamp = m_renderStamp;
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
    Page page = {width, height, levels, format, picture, shape, nfs::u32(std::clamp<std::size_t>(fit, 1, 256)), {}};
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
    if (texture.useStamp == m_renderStamp && m_vertexCount)
        renderPending();
    // The chroma key's comparison (keyed() in the shader) by format.
    const int kind = format == TF_RGB_565 ? 1 : format == TF_ARGB_1555 ? 2 : format == TF_ARGB_4444 ? 3 : 0;
    const bool fresh = texture.size != size || texture.levels != levels || texture.format != kind;
    placeTexture(texture, size, size, levels, format, false);
    texture.size = size;
    texture.levels = levels;
    texture.format = kind;

    std::vector<nfs::u8> copied(static_cast<const nfs::u8*>(data),
                                  static_cast<const nfs::u8*>(data) + texels * texelBytes);
    if (format == TF_ARGB_1555)
        alphaBitDown(copied);
    // Its alpha changes with its texels: what is batched with it is drawn as the old ones were.
    const bool opaque = opaqueTexels(format, copied);
    texture.opaque = opaque;  // read per triangle (finishTriangle): no batch ends for it
    texture.cutOut = !track || format != TF_ARGB_1555 || opaque ? 0 : hiddenBlack(copied) ? kCut | kLift : kCut;
    if (texture.index == m_texture)
    {
        m_textureLevels = levels;
        m_textureFormat = kind;
        m_texturePage = texture.page;
        m_textureLayer = texture.layer;
        m_textureOpaque = opaque;
        m_textureCutOut = texture.cutOut;
    }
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
    if (texture.useStamp == m_renderStamp && m_vertexCount)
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
        m_textureCutOut = 0;
    }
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
    const bool shared = opaqueCorner(out[0]) && opaqueCorner(out[2])
                        && (m_textureOpaque || m_textureCutOut || m_cabin == kCover || m_alphaFactor == 0.f);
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
    {
        const ThrashVertex second[3] = { out[2], out[3], out[0] };
        finishTriangle(out);
        out = m_vertices + m_vertexCount;  // after the first, or in its place where that was not taken
        std::copy(second, second + 3, out);
        finishTriangle(out);
        return;
    }
    finishCorners(out, 4, shared && opaqueCorner(out[1]));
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
