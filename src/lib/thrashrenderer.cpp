#include <lib/thrashrenderer.h>
#include <lib/renderer.h>
#include <SDL3/SDL.h>
#include <lib/glcompat.h>
#include <lib/glfuncs.h>
#include <lib/glthread.h>
#include <lib/rendertrace.h>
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
 * (fogByte below).  u_depthBias pulls a batch's depth toward the view by Voodoo steps (one is 1.0
 * of g_position.z, 65536 to the whole range): an added pass -- the projected headlights' pool, a
 * light's glow -- lies on what it lights, cut into other triangles than the road, and in a
 * 24-bit buffer the two differ in the last bits; the Voodoo's 16 bits held them equal.  One step
 * is that same allowance, given in the vertex shader so the GPU keeps its early depth test. */
/* The corner's w is the game's own, 1/oow, so that the GPU interpolates the texture's coordinates in
 * perspective itself and the fragment shader samples them as they come: a coordinate worked out in the
 * fragment shader is a dependent fetch, which an Adreno 3xx cannot start before the shader runs.  The
 * picture is what it was: the coordinate the GPU interpolates is s/w over 1/w, the division the
 * fragment shader did; the depth is interpolated across the screen whatever w is, as GL has it; the
 * colour, which the Voodoo stepped across the screen, goes out times w and comes back times
 * gl_FragCoord.w, 1/w as the screen steps it, which gives it across the screen again.  The fog goes
 * out as it is, and so along the depth: the Voodoo2 looked it up at each pixel by its w.  A corner
 * with no sensible 1/w (not positive, or past 1e30 either way) keeps w 1. */
static const char g_vertexShader[] = ""
"invariant gl_Position;"
"in vec3 g_position;"
"in vec4 g_color;"
"in vec3 g_texCoord;"
"in vec4 g_combine;"
"in float g_layer;"
"out vec2 v_texCoord;"
"out vec4 v_color;"
"out float v_fog;"
"flat out float v_layer;"
"uniform mat4 u_transform;"
"uniform float u_depthBias;"
"void main()"
"{"
"    float q = g_texCoord.p > 1e-30 && g_texCoord.p < 1e30 ? g_texCoord.p : 1.0;"
"    float w = 1.0 / q;"
"    v_texCoord = g_texCoord.st / 256.0 / q;"
"    v_layer = g_layer;"
"    v_color = g_color * w;"
"    v_fog = g_combine.q > 0.5 ? g_combine.p / 255.0 : 0.0;"
"    gl_Position = u_transform * vec4(g_position.xy, max(g_position.z - u_depthBias, 0.0), 1.0) * w;"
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
 * the hard edges of the track's cut-outs (NFS_CUT; with NFS_LIFT, of a texture
 * whose hidden texels are black: the filter mixed that black into the colour as
 * it mixed their 0 into the alpha, and dividing by the alpha takes it out).
 * A block left out is one that changes nothing for that batch: no triangle in
 * it fogged mixes in a fog of 0, and a batch of opaque triangles under an
 * alpha reference below 1 never discards.  A program that cannot discard keeps
 * the GPU's early depth test, which on an Adreno 3xx goes for the whole
 * program as soon as it has a discard in it. */
static const char g_fragmentShader[] =
"in vec2 v_texCoord;"
"in vec4 v_color;"
"in float v_fog;"
"flat in float v_layer;"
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
"    return texelFetch(u_texture, ivec3(ivec2(t), int(v_layer)), level);"
"}"
"\n#endif\n"
"void main()"
"{"
"    vec2 uv = v_texCoord;"
"    vec4 shade = v_color * gl_FragCoord.w;"
"    vec4 textureColor;"
"\n#ifdef NFS_CHROMA\n"
"    {"
"        float size = float(textureSize(u_texture, 0).x);"
"        vec2 texelPos = uv * size;"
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
"    textureColor = texture(u_texture, vec3(uv, v_layer));"
"\n#endif\n"
"\n#ifdef NFS_CUT\n"
"    if (textureColor.a < 0.5) discard;"
"\n#ifdef NFS_LIFT\n"
"    textureColor.rgb /= textureColor.a;"
"\n#endif\n"
"    textureColor.a = 1.0;"
"\n#endif\n"
"    vec4 color = shade * textureColor;"
"\n#ifdef NFS_KILL\n"
"    if (color.a <= u_alphaRef) discard;"
"\n#endif\n"
"\n#ifdef NFS_FOG\n"
"    color.rgb = mix(color.rgb, u_fogColor, clamp(v_fog, 0.0, 1.0));"
"\n#endif\n"
"\n#ifdef NFS_GAMMA\n"
"    if (u_gamma != 1.0)"
"        color.rgb = pow(max(color.rgb, vec3(0.0)), vec3(1.0 / max(u_gamma, 0.001)));"
"\n#endif\n"
"    o_color = color;"
"}";

static const nfs::u32 s_maxVertices = ThrashRenderer::s_maxVertices;

// The vertex ring's size: more than a draw can hold (s_maxVertices), so that any draw fits in one go.
static constexpr nfs::u32 kRingVertices = 1u << 17;
static_assert(kRingVertices >= ThrashRenderer::s_maxVertices, "a draw must fit in the vertex ring");

// The index ring's size: six indices for each four vertices at most.
static constexpr nfs::u32 kRingIndices = 1u << 18;
static_assert(kRingIndices >= ThrashRenderer::s_maxVertices / 4 * 6, "a draw's indices must fit in their ring");

/* Below this alpha reference an opaque triangle's alpha, 1 give or take its interpolation's last bit, is never
 * cut by the alpha test (program). */
static constexpr float kOpaqueRef = 0.99f;

/* The attributes' places, the same in every program, so that one vertex array serves them all. */
enum Attribute : GLuint
{
    kPosition, kColor, kTexCoord, kCombine, kLayer
};

// One Voodoo depth step, in g_position.z (u_depthBias).
static constexpr float kAddedPassBias = 1.0f;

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
static void logDriver(int depthBits)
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
                "[GFX] %s, %s, %s; depth %d bits, subpixel %d bits, %d layers to a texture at most", text(GL_VENDOR),
                text(GL_RENDERER), text(GL_VERSION), depthBits, int(subpixelBits), int(layers));
}

void ThrashRenderer::initGl()
{
    loadGlFunctions();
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
     * allowance (u_depthBias).  No depth written by the fragment shader: that costs a tiled GPU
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
    logDriver(int(depthBits));
    // The Adreno 4xx's driver drops draws after a framebuffer's invalidation.
    const char* const gpu = (const char*)glGetString(GL_RENDERER);
    m_invalidateDepth = !gpu || std::strstr(gpu, "Adreno (TM) 4") == nullptr;
    qcomBinningHint();
    compileShaders();

    /* The vertex array, once: the ring's buffer keeps its name when its storage is renewed, so the
     * pointers stay; a draw starts at its own place in the ring by its first vertex. */
    m_ringBytes = std::size_t(kRingVertices) * sizeof(ThrashVertex);
    glBindVertexArray(m_vertexArray);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(m_ringBytes), nullptr, GL_STREAM_DRAW);
    glVertexAttribPointer(kPosition, 3, GL_FLOAT, GL_FALSE, sizeof(ThrashVertex), (const void*)offsetof(ThrashVertex, x));
    glVertexAttribPointer(kColor, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(ThrashVertex),
                          (const void*)offsetof(ThrashVertex, color));
    glVertexAttribPointer(kTexCoord, 3, GL_FLOAT, GL_FALSE, sizeof(ThrashVertex), (const void*)offsetof(ThrashVertex, u));
    glVertexAttribPointer(kCombine, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(ThrashVertex),
                          (const void*)offsetof(ThrashVertex, combine));
    glVertexAttribPointer(kLayer, 1, GL_FLOAT, GL_FALSE, sizeof(ThrashVertex), (const void*)offsetof(ThrashVertex, layer));
    for (const GLuint attribute : {kPosition, kColor, kTexCoord, kCombine, kLayer})
        glEnableVertexAttribArray(attribute);
    glGenBuffers(1, &m_indexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_indexBuffer);  // kept by the vertex array
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(kRingIndices * sizeof(GLuint)), nullptr, GL_STREAM_DRAW);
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
    for (const int variant : {0, kKill, kFog, kKill | kFog, kCut | kFog, kCut | kLift | kFog})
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
    const GLuint fragment = compileShader(GL_FRAGMENT_SHADER, defines.c_str(), g_fragmentShader);
    p.id = glCreateProgram();
    glAttachShader(p.id, m_vertexShader);
    glAttachShader(p.id, fragment);
    glBindAttribLocation(p.id, kPosition, "g_position");
    glBindAttribLocation(p.id, kColor, "g_color");
    glBindAttribLocation(p.id, kTexCoord, "g_texCoord");
    glBindAttribLocation(p.id, kCombine, "g_combine");
    glBindAttribLocation(p.id, kLayer, "g_layer");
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
    glDetachShader(p.id, m_vertexShader);
    glDetachShader(p.id, fragment);
    glDeleteShader(fragment);
    p.transform = glGetUniformLocation(p.id, "u_transform");
    p.depthBias = glGetUniformLocation(p.id, "u_depthBias");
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

void ThrashRenderer::clear(nfs::u32 color)
{
    const nfs::u32 clipMinX = m_clipMinX, clipMinY = m_clipMinY, clipMaxX = m_clipMaxX, clipMaxY = m_clipMaxY;
    if (s_watcher)
        s_watcher->cleared(color, clipMinX, clipMinY, clipMaxX, clipMaxY);
    glthread::post(m_renderer, [this, color, clipMinX, clipMinY, clipMaxX, clipMaxY]() {
        clearFrame(color, clipMinX, clipMinY, clipMaxX, clipMaxY);
    });
}

/* Only the clip window is cleared, as on the Voodoo: the rear-view mirror is
 * drawn by clearing its rectangle and drawing the view behind into it.  A clip
 * window over the whole target is a clear of the whole of it, without the
 * scissor, which a tiled GPU may take for a partial one and load the old frame
 * for.  The target stays bound after it: the clear and the frame's draws are
 * one pass, not a clear-only pass and another that loads its result back.
 * The window's present binds its own (Renderer::presentFrame). */
void ThrashRenderer::bindTarget()
{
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
}

void ThrashRenderer::clearFrame(nfs::u32 color, nfs::u32 clipMinX, nfs::u32 clipMinY,
                                nfs::u32 clipMaxX, nfs::u32 clipMaxY)
{
    const rendertrace::CpuScope timed(rendertrace::Cpu::Scene);
    rendertrace::begin(rendertrace::Span::Scene);
    glDepthMask(true);
    bindTarget();
    const bool whole = !(clipMaxX > clipMinX && clipMaxY > clipMinY)
        || (clipMinX == 0 && clipMinY == 0 && clipMaxX >= m_renderer->m_width && clipMaxY >= m_renderer->m_height);
    rendertrace::clear(whole);
    if (!whole)
    {
        glEnable(GL_SCISSOR_TEST);
        glScissor(clipMinX, clipMinY, clipMaxX - clipMinX, clipMaxY - clipMinY);
    }
    else
    {
        glDisable(GL_SCISSOR_TEST);
    }
    glClearColor(float(color >> 16 & 0xff) / 255.0f, float(color >> 8 & 0xff) / 255.0f,
                 float(color & 0xff) / 255.0f, 0.0f);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    if (whole)
        m_depthClearedWhole = true;
}

void ThrashRenderer::render(nfs::u32 buffer)
{
    if (s_watcher)
        s_watcher->rendered(buffer);
    m_renderer->m_currentBuffer = buffer;
}

// A texture coordinate more than four repeats from the origin (rebase).
static inline bool isFar(float coord, float oow)
{
    return std::fabs(coord) > 1024.f * oow;
}

/* Far wrapped texture coordinates brought back by whole repeats: the GPU
 * interpolates them in floats, which lose the fraction far from the origin. */
static void rebase(float coord[3], const float oow[3])
{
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

/* NFS_EXACT_CHECK (the Advanced screen's check_exact): every fog worked out the quick way (fogBytes,
 * the one-value tables) worked out the plain way too, and a difference logged -- [EXACT] lines; for a
 * check run, nothing a player needs. */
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

/* The root of `squared` over `oow`, both positive and well within a float's range, to 2^-20 of it or better:
 * on arm64 its own root and division, on 32 bits, which has neither four at a time, the estimates and two of
 * Newton's steps each. */
static inline float32x4_t rootOver(float32x4_t squared, float32x4_t oow)
{
#if defined(__aarch64__)
    return vdivq_f32(vsqrtq_f32(squared), oow);
#else
    float32x4_t root = vrsqrteq_f32(squared);
    root = vmulq_f32(root, vrsqrtsq_f32(vmulq_f32(squared, root), root));
    root = vmulq_f32(root, vrsqrtsq_f32(vmulq_f32(squared, root), root));
    float32x4_t inverse = vrecpeq_f32(oow);
    inverse = vmulq_f32(inverse, vrecpsq_f32(oow, inverse));
    inverse = vmulq_f32(inverse, vrecpsq_f32(oow, inverse));
    return vmulq_f32(vmulq_f32(squared, root), inverse);
#endif
}

/* The fogs of a triangle's three corners or a quad's four at once: the byte plainFog gives each corner,
 * without its divisions one by one. The fog, 255 times what the table's two entries mix to, is worked out here
 * with other roundings than plainFog's.  Both lie next to the exact one: w within 2^-19 of itself, its place
 * between two of the table's w's (never nearer each other than an eighth of w) within 2^-16, and so the fog
 * within 255 times that, 2^-8, of plainFog's.  So where it is further than twice that, kClose, from a half,
 * where the byte changes, the byte is plainFog's; a corner closer than that is given to plainFog itself, one
 * in sixty or so.  The line through the table has no steps, so a w taken to the segment beside its own changes
 * none of this. `constant` the byte of a table of one value (finishDraw), or -1.  False, and nothing worked
 * out, for corners one of which has a 1/w not positive, or anything out of the range this holds in. */
template <int kCorners>
static inline bool fogBytes(const ThrashVertex* out, const FogView& view, const std::array<float, 64>& table,
                            int constant, nfs::u8 (&fog)[4])
{
    static_assert(kCorners == 3 || kCorners == 4, "a triangle or a quad");
    constexpr int kLast = kCorners == 4 ? 3 : 0;  // the fourth lane: a triangle repeats its first corner
    constexpr float kClose = 0x1p-7f;
    if (!view.fits)
        return false;
    float32x4_t oow = vld1q_dup_f32(&out[kLast].oow);
    oow = vld1q_lane_f32(&out[0].oow, oow, 0);
    oow = vld1q_lane_f32(&out[1].oow, oow, 1);
    oow = vld1q_lane_f32(&out[2].oow, oow, 2);
    const float32x4_t one = vdupq_n_f32(1.0f);
    // The length of (x/z, y/z, 1), squared.
    float32x4_t squared = one;
    if (view.view)
    {
        const float32x4_t centre = vld1q_f32(view.centre), inverse = vld1q_f32(view.inverse);
        const float32x4_t xy01 = vcombine_f32(vld1_f32(&out[0].x), vld1_f32(&out[1].x));
        const float32x4_t xy23 = vcombine_f32(vld1_f32(&out[2].x), vld1_f32(&out[kLast].x));
        const float32x4_t a = vmulq_f32(vsubq_f32(xy01, centre), inverse);
        const float32x4_t b = vmulq_f32(vsubq_f32(xy23, centre), inverse);
        const float32x4_t aa = vmulq_f32(a, a), bb = vmulq_f32(b, b);
        squared = vaddq_f32(one, vcombine_f32(vpadd_f32(vget_low_f32(aa), vget_high_f32(aa)),
                                              vpadd_f32(vget_low_f32(bb), vget_high_f32(bb))));
    }
    // 2^-40 <= 1/w < 2^40 and 1 <= squared < 2^40, by their bits: no zero, no negative, no infinity, no NaN.
    const uint32x4_t oowFits = vcltq_u32(vsubq_u32(vreinterpretq_u32_f32(oow), vdupq_n_u32(0x2b800000)),
                                         vdupq_n_u32(0x53800000 - 0x2b800000));
    const uint32x4_t squaredFits = vcltq_u32(vsubq_u32(vreinterpretq_u32_f32(squared), vdupq_n_u32(0x3f800000)),
                                             vdupq_n_u32(0x53800000 - 0x3f800000));
    if (!allLanes(vandq_u32(oowFits, squaredFits)))
        return false;
    if (constant >= 0)
    {
        fog[0] = fog[1] = fog[2] = fog[3] = nfs::u8(constant);
        return true;
    }
    /* w held between the table's first w, 1, and the float before its last.  Its place among them (fogW):
     * four to an octave, at 1, 8/7, 8/6 and 8/5 of it, each a float of the same digits in every octave. */
    const float32x4_t w = vminq_f32(vmaxq_f32(rootOver(squared, oow), one), vdupq_n_f32(0x1.999998p15f));
    const uint32x4_t bits = vreinterpretq_u32_f32(w);
    const float32x4_t within = vreinterpretq_f32_u32(
        vorrq_u32(vandq_u32(bits, vdupq_n_u32(0x7fffff)), vdupq_n_u32(0x3f800000)));
    constexpr float k1 = float(8.0 / 7.0), k2 = float(8.0 / 6.0), k3 = float(8.0 / 5.0);
    const uint32x4_t past1 = vcgeq_f32(within, vdupq_n_f32(k1));
    const uint32x4_t past2 = vcgeq_f32(within, vdupq_n_f32(k2));
    const uint32x4_t past3 = vcgeq_f32(within, vdupq_n_f32(k3));
    auto chosen = [&](float first, float second, float third, float fourth) {
        return vbslq_f32(past3, vdupq_n_f32(fourth),
                         vbslq_f32(past2, vdupq_n_f32(third),
                                   vbslq_f32(past1, vdupq_n_f32(second), vdupq_n_f32(first))));
    };
    const float32x4_t t = vmulq_f32(vsubq_f32(within, chosen(1.0f, k1, k2, k3)),
                                    chosen(1.0f / (k1 - 1.0f), 1.0f / (k2 - k1), 1.0f / (k3 - k2), 1.0f / (2.0f - k3)));
    // The segment: four times the octave, and one for each place passed (a comparison's all ones is -1).
    const uint32x4_t segment = vsubq_u32(vshlq_n_u32(vsubq_u32(vshrq_n_u32(bits, 23), vdupq_n_u32(127)), 2),
                                         vaddq_u32(vaddq_u32(past1, past2), past3));
    const float* const entries = table.data();
    const float32x4_t pairs01 = vcombine_f32(vld1_f32(entries + vgetq_lane_u32(segment, 0)),
                                             vld1_f32(entries + vgetq_lane_u32(segment, 1)));
    const float32x4_t pairs23 = vcombine_f32(vld1_f32(entries + vgetq_lane_u32(segment, 2)),
                                             vld1_f32(entries + vgetq_lane_u32(segment, 3)));
    const float32x4x2_t ends = vuzpq_f32(pairs01, pairs23);
    const float32x4_t mixed = vaddq_f32(ends.val[0], vmulq_f32(vsubq_f32(ends.val[1], ends.val[0]), t));
    const float32x4_t raised = vaddq_f32(vmulq_f32(mixed, vdupq_n_f32(255.0f)), vdupq_n_f32(0.5f));
    const uint32x4_t whole = vcvtq_u32_f32(raised);  // the byte, but for a corner too close to a half
    const float32x4_t over = vsubq_f32(raised, vcvtq_f32_u32(whole));
    fog[0] = nfs::u8(vgetq_lane_u32(whole, 0));
    fog[1] = nfs::u8(vgetq_lane_u32(whole, 1));
    fog[2] = nfs::u8(vgetq_lane_u32(whole, 2));
    fog[3] = nfs::u8(vgetq_lane_u32(whole, 3));
    const uint32x4_t clear = vandq_u32(vcgtq_f32(over, vdupq_n_f32(kClose)), vcltq_f32(over, vdupq_n_f32(1.0f - kClose)));
    if (!allLanes(clear))
    {
        const nfs::u32 clears[4] = { vgetq_lane_u32(clear, 0), vgetq_lane_u32(clear, 1), vgetq_lane_u32(clear, 2),
                                     vgetq_lane_u32(clear, 3) };
        for (int i = 0; i < kCorners; ++i)
            if (!clears[i])
                fog[i] = plainFog(out[i], view.view, table);
    }
    return true;
}
#else
template <int kCorners>
static inline bool fogBytes(const ThrashVertex*, const FogView&, const std::array<float, 64>&, int, nfs::u8 (&)[4])
{
    return false;
}
#endif

/* A draw's corners finished, off the game's thread and the GL one: each triangle's far wrapped texture
 * coordinates brought back (a quad has none: finishQuad) and its or a quad's fog from the table it was drawn
 * under (fogBytes, fogByte). */
static void finishDraw(ThrashDraw& draw)
{
    // Each fog table's one value as its byte when all 64 entries are alike, else -1.
    int constants[64];
    const std::size_t tables = std::min<std::size_t>(draw.fogTables.size(), 64);
    for (std::size_t t = 0; t < tables; ++t)
    {
        const std::array<float, 64>& table = draw.fogTables[t];
        bool alike = true;
        for (int i = 1; i < 64 && alike; ++i)
            alike = std::memcmp(&table[size_t(i)], &table[0], sizeof(float)) == 0;
        constants[t] = alike && std::isfinite(table[0])
                           ? int(std::lround(std::clamp(table[0], 0.0f, 1.0f) * 255.0f)) : -1;
    }
    const bool check = exactCheck();
    FogView view;  // the last triangle's, `viewIndex` its number
    nfs::u32 viewIndex = 0;
    for (const ThrashRenderer::Finish& f : draw.finishes)
    {
        ThrashVertex* out = draw.vertices + f.first;
        const bool quad = (f.flags & ThrashRenderer::kQuad) != 0;
        if (!quad && (f.flags & (ThrashRenderer::kWrapS | ThrashRenderer::kWrapT)))
        {
            const float oow[3] = { out[0].oow, out[1].oow, out[2].oow };
            if (f.flags & ThrashRenderer::kWrapS)
            {
                float sow[3] = { out[0].u, out[1].u, out[2].u };
                rebase(sow, oow);
                for (int i = 0; i < 3; ++i)
                    out[i].u = sow[i];
            }
            if (f.flags & ThrashRenderer::kWrapT)
            {
                float tow[3] = { out[0].v, out[1].v, out[2].v };
                rebase(tow, oow);
                for (int i = 0; i < 3; ++i)
                    out[i].v = tow[i];
            }
        }
        if ((f.flags & ThrashRenderer::kFogged) && f.fogTable < draw.fogTables.size())
        {
            if (f.fogView != viewIndex)
            {
                viewIndex = f.fogView;
                view = viewIndex != 0 && viewIndex < draw.fogViews.size() ? FogView(draw.fogViews[viewIndex]) : FogView();
            }
            const std::array<float, 64>& table = draw.fogTables[f.fogTable];
            // A table of one value gives it at every w (fogByteOf mixes two equal entries), 0 at none.
            const int constant = f.fogTable < 64 ? constants[f.fogTable] : -1;
            nfs::u8 fog[4] = {};
            const int corners = quad ? 4 : 3;
            if (constant != 0)
            {
                const bool quick = quad ? fogBytes<4>(out, view, table, constant, fog)
                                        : fogBytes<3>(out, view, table, constant, fog);
                for (int i = 0; i < corners && !quick; ++i)
                    fog[i] = plainFog(out[i], view.view, table);
            }
            for (int i = 0; i < corners; ++i)
            {
                if (check)
                    checkFog(out[i], view.view, table, fog[i]);
                out[i].combine[2] = fog[i];
            }
        }
    }
}

/* The finisher's thread: draws handed over by renderPending, finished in turn (finishDraw), each marked
 * ready for the GL thread, which waits for it before drawing it -- by then, nearly always, it is. */
class Finisher
{
public:
    static Finisher& get()
    {
        static Finisher* s_finisher = new Finisher();  // for the process's life: never joined
        return *s_finisher;
    }

    void post(std::shared_ptr<ThrashDraw> draw)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_queue.push_back(std::move(draw));
        }
        m_wake.notify_one();
    }

private:
    Finisher()
    {
        std::thread([this]() {
#if defined(__ANDROID__) || defined(__linux__)
            pthread_setname_np(pthread_self(), "NFSFinish");
#endif
            run();
        }).detach();
    }

    void run()
    {
        while (true)
        {
            std::shared_ptr<ThrashDraw> draw;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_wake.wait(lock, [this]() { return !m_queue.empty(); });
                draw = std::move(m_queue.front());
                m_queue.pop_front();
            }
            finishDraw(*draw);
            {
                std::lock_guard<std::mutex> lock(draw->finishing);
                draw->ready = true;
            }
            draw->finished.notify_all();
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::shared_ptr<ThrashDraw>> m_queue;
};

static bool sameState(const ThrashRenderer::Batch& a, const ThrashRenderer::Batch& b)
{
    return a.page == b.page && a.levels == b.levels && a.format == b.format
           && a.wrapS == b.wrapS && a.wrapT == b.wrapT && a.zTest == b.zTest && a.zTestAlways == b.zTestAlways
           && a.zBuffer == b.zBuffer && a.alphaBlend == b.alphaBlend && a.cull == b.cull
           && a.chromaKey == b.chromaKey && a.cullMode == b.cullMode && a.clipMinX == b.clipMinX
           && a.clipMinY == b.clipMinY && a.clipMaxX == b.clipMaxX && a.clipMaxY == b.clipMaxY
           && a.gamma == b.gamma && a.solid == b.solid && a.cutOut == b.cutOut
           && (!a.fogged || !b.fogged || a.fogColor == b.fogColor);
}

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
    if (a.solid != b.solid || a.cutOut != b.cutOut)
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
    Batch batch;
    batch.end = m_vertexCount;
    batch.quadEnd = nfs::u32(m_quads.size());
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
    batch.fogColor = m_fogColor;
    batch.solid = m_solid;
    batch.cutOut = m_cutOut;
    m_pendingKill = m_pendingFog = false;
    // The same state as the batch before, nothing between them: one draw, not two.
    if (!m_batches.empty() && sameState(m_batches.back(), batch))
    {
        Batch& last = m_batches.back();
        last.end = batch.end;
        last.quadEnd = batch.quadEnd;
        last.mayKill = last.mayKill || batch.mayKill;
        if (!last.fogged)
            last.fogColor = batch.fogColor;
        last.fogged = last.fogged || batch.fogged;
        ++counters.merged;
        return;
    }
    ++counters.drawCalls;
    m_batches.push_back(batch);
}

void ThrashRenderer::renderPending()
{
    if (!m_vertexCount)
        return;
    flush();
    std::shared_ptr<ThrashDraw> draw = std::make_shared<ThrashDraw>();
    draw->vertices = m_vertices;
    draw->vertexCount = m_vertexCount;
    draw->batches.swap(m_batches);
    draw->fogTables = m_fogTables;
    draw->fogViews = m_fogViews;
    draw->alphaTestRef = m_alphaTestRef;
    draw->chromaKeyColor = m_chromaKeyColor;
    draw->width = m_renderer->m_width;
    draw->height = m_renderer->m_height;
    draw->finishes.swap(m_finishes);
    m_finishes.clear();
    draw->quads.swap(m_quads);
    m_quads.clear();
    // The next frame's are about as many.
    m_batches.reserve(draw->batches.size());
    m_finishes.reserve(draw->finishes.size());
    m_quads.reserve(draw->quads.size());
    // A watcher reads the draw finished: finished here, on the game's thread.
    if (s_watcher)
    {
        finishDraw(*draw);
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
            draw->finished.wait(lock, [&draw]() { return draw->ready; });
        }
        drawPending(*draw);
        giveVertices(draw->vertices);
    });
    m_vertexCount = 0;
    m_fogTables.front() = m_fogTables[m_fogTableIndex];
    m_fogTables.resize(1);
    m_fogTableIndex = 0;
    m_fogViews.front() = m_fogViews[size_t(m_fogViewIndex)];
    m_fogViews.resize(1);
    m_fogViewIndex = 0;
    ++m_renderStamp;
    // What the handed-over triangles may still use is the GL thread's to draw before any upload: free now.
    for (const Slot& slot : m_heldSlots)
        m_pages[slot.page].free.push_back(slot.layer);
    m_heldSlots.clear();
}

/* The indices of the batches with quads in them, one batch after another, into `out`: a triangle's three
 * vertices as they lie, a quad's a b c and c d a, the order both were drawn in as two triangles.  `base` the
 * draw's first vertex in the ring.  Returns how many. */
static std::size_t quadIndices(const ThrashDraw& draw, nfs::u32 base, GLuint* out)
{
    GLuint* const start = out;
    nfs::u32 first = 0, quad = 0;
    for (const ThrashRenderer::Batch& batch : draw.batches)
    {
        if (batch.quadEnd != quad)
        {
            nfs::u32 at = first;
            while (at != batch.end)
            {
                const bool atQuad = quad != batch.quadEnd && draw.quads[quad] == at;
                const GLuint v = base + at;
                out[0] = v;
                out[1] = v + 1;
                out[2] = v + 2;
                out += 3;
                at += 3;
                if (atQuad)
                {
                    out[0] = v + 2;
                    out[1] = v + 3;
                    out[2] = v;
                    out += 3;
                    ++at;
                    ++quad;
                }
            }
        }
        first = batch.end;
    }
    return std::size_t(out - start);
}

/* quadIndices after the last draw's in the index ring, written as the vertices are (drawPending); its vertex
 * array is bound, and the buffer with it.  Returns the place of the first. */
std::size_t ThrashRenderer::placeIndices(const ThrashDraw& draw, nfs::u32 base)
{
    // How many: three for each three vertices, six for each quad's four, the batches with quads alone.
    std::size_t count = 0;
    nfs::u32 first = 0, quad = 0;
    for (const Batch& batch : draw.batches)
    {
        if (batch.quadEnd != quad)
            count += batch.end - first + (batch.quadEnd - quad) * 2;
        first = batch.end;
        quad = batch.quadEnd;
    }
    if (m_indexRingAt + count > kRingIndices)
    {
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(kRingIndices * sizeof(GLuint)), nullptr, GL_STREAM_DRAW);
        m_indexRingAt = 0;
    }
    const std::size_t at = m_indexRingAt;
    const GLintptr offset = GLintptr(at * sizeof(GLuint));
    const GLsizeiptr bytes = GLsizeiptr(count * sizeof(GLuint));
    void* mapped = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, offset, bytes,
                                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    bool written = false;
    if (mapped)
    {
        quadIndices(draw, base, static_cast<GLuint*>(mapped));
        written = glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER) == GL_TRUE;
    }
    if (!written)
    {
        std::vector<GLuint> indices(count);
        quadIndices(draw, base, indices.data());
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, offset, bytes, indices.data());
    }
    m_indexRingAt += count;
    return at;
}

// Whether a batch is drawn with blending: not where each pixel it draws is opaque.
static bool blended(const ThrashRenderer::Batch& batch)
{
    return !batch.solid && !batch.cutOut;
}

void ThrashRenderer::drawPending(const ThrashDraw& draw)
{
    const rendertrace::CpuScope timed(rendertrace::Cpu::Scene);
    rendertrace::begin(rendertrace::Span::Scene);
    rendertrace::pass();
    rendertrace::draws(std::uint32_t(draw.batches.size()));
    bindTarget();
    glBindVertexArray(m_vertexArray);
    glViewport(0, 0, draw.width, draw.height);
    ++m_drawSerial;
    // glOrtho(0, w, 0, h, 0, -65536).
    const float w = float(draw.width), h = float(draw.height);
    const float matrix[16] = {
        2.0f / w, 0.0f,     0.0f,            0.0f,
        0.0f,     2.0f / h, 0.0f,            0.0f,
        0.0f,     0.0f,     2.0f / 65536.0f, 0.0f,
        -1.0f,    -1.0f,    -1.0f,           1.0f,
    };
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
    const GLint base = GLint(m_ringAt / sizeof(ThrashVertex));
    m_ringAt += bytes;
    // The first index of the draw's in their ring, moved on batch by batch.
    std::size_t indexAt = draw.quads.empty() ? 0 : placeIndices(draw, nfs::u32(base));

    nfs::u32 first = 0, firstQuad = 0;
    nfs::u32 solidCorners = 0;
    const Batch* previous = nullptr;
    Program* current = nullptr;
    bool scissor = false;
    for (const Batch& batch : draw.batches)
    {
        if (rendertrace::on())
        {
            rendertrace::cut(previous ? cutReasons(*previous, batch) : rendertrace::kCutPass);
            rendertrace::opaqueDraw(batch.solid && batch.cutOut == 0, batch.page);
        }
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
        Program& p = program(variant);
        if (&p != current)
        {
            glUseProgram(p.id);
            current = &p;
        }
        if (p.serial != m_drawSerial)
        {
            p.serial = m_drawSerial;
            glUniformMatrix4fv(p.transform, 1, GL_FALSE, matrix);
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
        // Its triangles' corners: a quad has six, of four vertices.
        const nfs::u32 corners = batch.end - first + (batch.quadEnd - firstQuad) * 2;
        if (batch.solid)
            solidCorners += corners;
        if (!previous || batch.alphaBlend != previous->alphaBlend)
        {
            if (batch.alphaBlend)
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
            else
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ZERO);
        }
        // An added pass compared against the depth: one Voodoo step nearer (u_depthBias).
        const bool biased = !batch.alphaBlend && batch.zTest && !batch.zTestAlways;
        const float bias = biased ? kAddedPassBias : 0.0f;
        if (p.depthBiasSet != bias)
        {
            p.depthBiasSet = bias;
            glUniform1f(p.depthBias, bias);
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
            glFrontFace(batch.cullMode == 2 ? GL_CW : GL_CCW);
        // No Y flip: the game's y is GL's here; the blit turns the picture over.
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
            glScissor(batch.clipMinX, batch.clipMinY, batch.clipMaxX - batch.clipMinX,
                      batch.clipMaxY - batch.clipMinY);
        scissor = clipped;
        previous = &batch;
        if (batch.quadEnd != firstQuad)
        {
            // Told which vertices the indices name: a driver that has to know looks for them otherwise.
            glDrawRangeElements(GL_TRIANGLES, GLuint(base) + first, GLuint(base) + batch.end - 1, GLsizei(corners),
                                GL_UNSIGNED_INT, reinterpret_cast<const void*>(indexAt * sizeof(GLuint)));
            indexAt += corners;
        }
        else
        {
            glDrawArrays(GL_TRIANGLES, base + GLint(first), GLsizei(corners));
        }
        first = batch.end;
        firstQuad = batch.quadEnd;
    }
    glBindSampler(0, 0);
    glBindVertexArray(0);
    glEnable(GL_BLEND);  // as initGl left it, for whoever draws next
    rendertrace::triangles((draw.vertexCount + nfs::u32(draw.quads.size()) * 2) / 3, solidCorners / 3);
}

void ThrashRenderer::swap()
{
    m_renderer->ensureFramePacing();
    renderPending();
    if (s_watcher)
        s_watcher->swapped();
    DrawCounters& counters = s_counters;
    ++counters.frames;
    m_renderer->paceFrame();
    glthread::post(m_renderer, [this]() {
        glDisable(GL_SCISSOR_TEST);
        /* The frame's depth is done with, and the next frame clears it, as this one did: told so, a tiled GPU
         * (Mali, Adreno) does not write it back to memory. */
        if (m_depthClearedWhole && m_invalidateDepth)
        {
            glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
            const GLenum depth = GL_DEPTH_ATTACHMENT;
            glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &depth);
        }
        m_depthClearedWhole = false;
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
    m_vertexCount = 0;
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
}

void ThrashRenderer::setAlphaTestRef(nfs::u32 value)
{
    const float ref = float(value & 0xff) / 255.f;
    if (ref != m_alphaTestRef)
    {
        flush();
        m_alphaTestRef = ref;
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
    glthread::post(m_renderer, [this, slot, capacity, size, levels, format, copied = std::move(copied)]() mutable {
        upload(slot, capacity, size, size, levels, format, copied);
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
    glthread::post(m_renderer, [this, slot, capacity, width, height, format, copied = std::move(copied)]() mutable {
        upload(slot, capacity, width, height, 1, format, copied);
    });
}

void ThrashRenderer::upload(Slot slot, nfs::u32 capacity, nfs::u32 width, nfs::u32 height, nfs::u32 levels,
                            TextureFormat format, std::vector<nfs::u8>& texels)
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

void ThrashRenderer::finishTriangle(ThrashVertex* out)
{
    finishCorners(out, 3, opaqueCorner(out[0]) && opaqueCorner(out[1]) && opaqueCorner(out[2]));
}

/* The four corners serve both triangles where all that is worked out by the triangle comes out the same for
 * the two: whether it is opaque, or a cut-out (finishCorners) -- corner b tells one, d the other, when a and c
 * are opaque -- and no wrapped texture coordinate to bring back (rebase), which moves a triangle's corners by its
 * own nearest repeat. */
void ThrashRenderer::finishQuad(ThrashVertex* out)
{
    const bool shared = opaqueCorner(out[0]) && opaqueCorner(out[2])
                        && (m_alphaFactor == 0.f || m_textureOpaque || m_textureCutOut);
    bool apart = shared && opaqueCorner(out[1]) != opaqueCorner(out[3]);
    for (int i = 0; i < 4; ++i)
        apart = apart || (m_wrapS && isFar(out[i].u, out[i].oow)) || (m_wrapT && isFar(out[i].v, out[i].oow));
    if (apart)
    {
        out[5] = out[0];
        out[4] = out[3];
        out[3] = out[2];
        finishTriangle(out);
        finishTriangle(out + 3);
        return;
    }
    finishCorners(out, 4, shared && opaqueCorner(out[1]));
}

/* What a triangle or a quad needs of the renderer's state, taken now; the work on its corners -- the texture
 * coordinates brought back, the fog -- left to the finisher's thread (finishDraw), off the game's.  `full`
 * whether all its corners are opaque; a quad's is false too when its texture is neither opaque nor a cut-out
 * (finishQuad), where it would change nothing. */
void ThrashRenderer::finishCorners(ThrashVertex* out, nfs::u32 count, bool full)
{
    // Whether the alpha test cannot cut it (program): the texture is opaque too, or its alpha is not used.
    const bool opaque = full && (m_alphaFactor == 0.f || m_textureOpaque);
    const bool fogged = (m_fogMode & 0x3) == 0x2;
    const nfs::u8 combine[4] = { nfs::u8(m_colorFactor != 0.f), nfs::u8(m_alphaFactor != 0.f), 0,
                                   nfs::u8(fogged) };
    const float layer = float(m_textureLayer);
    for (nfs::u32 i = 0; i < count; ++i)
    {
        std::memcpy(out[i].combine, combine, sizeof combine);
        out[i].layer = layer;
    }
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
    const bool quad = count == 4;
    // A quad has nothing to bring back (finishQuad): the fog alone.
    const nfs::u8 flags = quad ? nfs::u8(fogged ? kFogged | kQuad : 0)
                               : nfs::u8((m_wrapS ? kWrapS : 0) | (m_wrapT ? kWrapT : 0) | (fogged ? kFogged : 0));
    if (flags)
        m_finishes.push_back({m_vertexCount, nfs::u16(m_fogTableIndex),
                              nfs::u16(m_fogViews[size_t(m_fogViewIndex)][2] != 0.f ? m_fogViewIndex : 0), flags});
    if (quad)
        m_quads.push_back(m_vertexCount);
    m_vertexCount += count;
    DrawCounters& counters = s_counters;
    const unsigned triangles = quad ? 2 : 1;
    counters.triangles += triangles;
    if (fogged)
        counters.fogged += triangles;
}

}
