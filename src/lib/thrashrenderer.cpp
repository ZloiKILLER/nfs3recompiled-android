#include <lib/thrashrenderer.h>
#include <lib/renderer.h>
#include <SDL3/SDL.h>
#include <lib/glcompat.h>
#include <lib/glfuncs.h>
#include <lib/glthread.h>
#include <algorithm>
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
 * (fogByte below). */
static const char g_vertexShader[] = ""
"in vec3 g_position;"
"in vec4 g_color;"
"in vec3 g_texCoord;"
"in vec4 g_combine;"
"out vec3 v_texCoord;"
"out vec4 v_color;"
"out float v_fog;"
"flat out vec4 v_combine;"
"uniform mat4 u_transform;"
"void main()"
"{"
"    v_texCoord = g_texCoord;"
"    v_combine = g_combine;"
"    v_color = g_color;"
"    v_fog = g_combine.q > 0.5 ? g_combine.p / 255.0 : 0.0;"
"    gl_Position = u_transform * vec4(g_position, 1.0);"
"}";

/* The texture through the GPU's own sampler: bilinear, the nearest mipmap
 * level, wrapped or clamped -- what the game asks the Voodoo2 for, in one
 * fetch.  A Glide coordinate spans 256 over the whole texture, whatever its
 * size.
 *
 * With a chroma key the texels of the key colour have to be dropped before
 * filtering, as the Voodoo2 did, or a halo of half-keyed colour rings every
 * cut-out edge; for those draws the four texels are fetched and weighed here. */
static const char g_fragmentShader[] =
"in vec3 v_texCoord;"
"in vec4 v_color;"
"flat in vec4 v_combine;"
"in float v_fog;"
"layout (location=0) out vec4 o_color;"
"uniform sampler2D u_texture;"
"uniform vec3 u_fogColor;"
"uniform float u_alphaRef;"
"uniform bool u_chromaKey;"
"uniform ivec3 u_chromaKeyBytes;"
"uniform int u_format;"
"uniform float u_gamma;"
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
"    return texelFetch(u_texture, ivec2(t), level);"
"}"
"void main()"
"{"
"    vec2 uv = (v_texCoord.st / v_texCoord.p) / 256.0;"
"    vec4 textureColor;"
"    if (u_chromaKey) {"
"        float size = float(textureSize(u_texture, 0).x);"
"        vec2 texelPos = uv * size;"
"        float rho = max(length(dFdx(texelPos)), length(dFdy(texelPos)));"
"        float lod = clamp(floor(log2(max(rho, 1e-6)) + 0.5), 0.0, max(u_levels - 1.0, 0.0));"
"        float scale = exp2(lod);"
"        float tile = max(size / scale, 1.0);"
"        vec2 pos = texelPos / scale;"
"        pos = mix(pos, mod(pos, tile), u_wrap);"
"        pos = mix(clamp(pos, 0.5, max(tile - 0.5, 0.5)), pos, u_wrap);"
"        vec2 base = floor(pos - 0.5);"
"        vec2 w = pos - 0.5 - base;"
"        int level = int(lod);"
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
"    } else {"
"        textureColor = texture(u_texture, uv);"
"    }"
"    vec4 color = vec4(mix(v_color.rgb, v_color.rgb * textureColor.rgb, v_combine.s),"
"                      mix(v_color.a, v_color.a * textureColor.a, v_combine.t));"
"    if (color.a <= u_alphaRef) discard;"
"    color.rgb = mix(color.rgb, u_fogColor, clamp(v_fog, 0.0, 1.0));"
"    if (u_gamma != 1.0)"
"        color.rgb = pow(max(color.rgb, vec3(0.0)), vec3(1.0 / max(u_gamma, 0.001)));"
"    o_color = color;"
/* The Voodoo's 16-bit depth steps where the buffer has finer ones
 * (needsDepthSteps). */
"\n#ifdef NFS_DEPTH16\n"
"    gl_FragDepth = (floor(gl_FragCoord.z * 65536.0) + 0.5) / 65536.0;"
"\n#endif\n"
"}";

static const nfs::u32 s_maxVertices = ThrashRenderer::s_maxVertices;

DrawCounters ThrashRenderer::s_counters;
ThrashRenderer::Watcher* ThrashRenderer::s_watcher = nullptr;

DrawCounters ThrashRenderer::takeCounters()
{
    const DrawCounters counters = s_counters;
    s_counters = DrawCounters();
    return counters;
}

/* Whether the shader writes depth in the Voodoo's 16-bit steps: for a depth
 * buffer finer than 16 bits, but not on an Adreno 5xx, whose finer depth is
 * what the game's polygons need (the headlights' mosaic was a depth fight). */
static bool needsDepthSteps(int depthBits, const char* renderer)
{
    if (renderer)
    {
        const char* adreno = SDL_strstr(renderer, "Adreno");
        if (adreno)
        {
            const char* model = adreno;
            while (*model && (*model < '0' || *model > '9'))
                ++model;
            if (model[0] == '5' && model[1] >= '0' && model[1] <= '9' && model[2] >= '0' && model[2] <= '9')
                return false;
        }
    }
    return depthBits > 16;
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
static nfs::u8 fogByte(const std::array<float, 64>& table, float oow)
{
    static const auto s_w = []() {
        std::array<float, 64> w{};
        float v[64];
        fogW(v);
        std::copy(v, v + 64, w.begin());
        return w;
    }();
    float f;
    if (!(oow > 0.0f))
        f = 0.0f;
    else
    {
        const float w = 1.0f / oow;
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

ThrashRenderer::ThrashRenderer(Renderer* renderer)
    :   m_renderer(renderer)
    ,   m_depthBuffer(0)
    ,   m_framebuffer(0)
    ,   m_vertexBuffer(0)
    ,   m_vertexArray(0)
    ,   m_program(0)
    ,   m_samplers{0, 0, 0, 0}
    ,   m_locations{}
    ,   m_depth16(false)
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
    m_fogColor[0] = m_fogColor[1] = m_fogColor[2] = 0.f;
    m_fogTables.assign(1, std::array<float, 64>());
    m_fogViews.assign(1, std::array<float, 4>());
    glthread::post(m_renderer, [this]() { initGl(); });
    glthread::finish();
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[GFX] native THRASH renderer: a texture of OpenGL's for each of the game's");
}

ThrashRenderer::~ThrashRenderer()
{
    const unsigned int framebuffer = m_framebuffer, depthBuffer = m_depthBuffer, program = m_program;
    const unsigned int vertexBuffer = m_vertexBuffer, vertexArray = m_vertexArray;
    glthread::post(m_renderer, [this, framebuffer, depthBuffer, program, vertexBuffer, vertexArray]() {
        for (unsigned int& texture : m_glTextures)
            if (texture)
                glDeleteTextures(1, &texture);
        m_glTextures.clear();
        glDeleteSamplers(4, m_samplers);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteRenderbuffers(1, &depthBuffer);
        glDeleteProgram(program);
        glDeleteBuffers(1, &vertexBuffer);
        glDeleteVertexArrays(1, &vertexArray);
    });
    glthread::finish();
    giveVertices(m_vertices);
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
    glGenSamplers(4, m_samplers);
    for (int i = 0; i < 4; ++i)
    {
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_WRAP_S, (i & 1) ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_WRAP_T, (i & 2) ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    }

    /* 24 bits of depth, as the phones have drawn with (the Voodoo's 16-bit steps in the shader,
     * needsDepthSteps). */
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
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    compileShaders(depthBits, (const char*)glGetString(GL_RENDERER));
}

static GLuint compileShader(GLenum type, const std::string& defines, const char* body)
{
    const GLchar* sources[3] = { g_preamble, defines.c_str(), body };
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
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "[GFX] native THRASH shader: %s", log);
    }
    return shader;
}

void ThrashRenderer::compileShaders(int depthBits, const char* renderer)
{
    m_depth16 = needsDepthSteps(depthBits, renderer);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[GFX] depth in %s (%d bits, %s)",
                m_depth16 ? "the Voodoo's 16-bit steps" : "the GPU's own precision", depthBits,
                renderer ? renderer : "?");

    const GLuint vertex = compileShader(GL_VERTEX_SHADER, "", g_vertexShader);
    const GLuint fragment = compileShader(GL_FRAGMENT_SHADER, m_depth16 ? "#define NFS_DEPTH16 1\n" : "",
                                          g_fragmentShader);
    m_program = glCreateProgram();
    glAttachShader(m_program, vertex);
    glAttachShader(m_program, fragment);
    glLinkProgram(m_program);
    GLint status = 0;
    glGetProgramiv(m_program, GL_LINK_STATUS, &status);
    if (!status)
    {
        GLchar log[2048];
        GLsizei length = 0;
        glGetProgramInfoLog(m_program, sizeof log, &length, log);
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "[GFX] native THRASH program: %s", log);
    }
    glDeleteShader(vertex);
    glDeleteShader(fragment);

    m_locations.position = glGetAttribLocation(m_program, "g_position");
    m_locations.color = glGetAttribLocation(m_program, "g_color");
    m_locations.texCoord = glGetAttribLocation(m_program, "g_texCoord");
    m_locations.combine = glGetAttribLocation(m_program, "g_combine");
    m_locations.transform = glGetUniformLocation(m_program, "u_transform");
    m_locations.fogColor = glGetUniformLocation(m_program, "u_fogColor");
    m_locations.alphaRef = glGetUniformLocation(m_program, "u_alphaRef");
    m_locations.chromaKey = glGetUniformLocation(m_program, "u_chromaKey");
    m_locations.chromaKeyColor = glGetUniformLocation(m_program, "u_chromaKeyBytes");
    m_locations.format = glGetUniformLocation(m_program, "u_format");
    m_locations.gamma = glGetUniformLocation(m_program, "u_gamma");
    m_locations.wrap = glGetUniformLocation(m_program, "u_wrap");
    m_locations.levels = glGetUniformLocation(m_program, "u_levels");
    m_locations.texture = glGetUniformLocation(m_program, "u_texture");
    glUseProgram(m_program);
    glUniform1i(m_locations.texture, 0);
    glUseProgram(0);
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
 * drawn by clearing its rectangle and drawing the view behind into it. */
void ThrashRenderer::clearFrame(nfs::u32 color, nfs::u32 clipMinX, nfs::u32 clipMinY,
                                nfs::u32 clipMaxX, nfs::u32 clipMaxY)
{
    glDepthMask(true);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_renderer->m_texture, 0);
    if (clipMaxX > clipMinX && clipMaxY > clipMinY)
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
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!(clipMaxX > clipMinX && clipMaxY > clipMinY)
        || (clipMinX == 0 && clipMinY == 0 && clipMaxX >= m_renderer->m_width && clipMaxY >= m_renderer->m_height))
        m_depthClearedWhole = true;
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
    const float limit = 1024.f;
    if (!(std::fabs(coord[0]) > limit * oow[0] || std::fabs(coord[1]) > limit * oow[1]
          || std::fabs(coord[2]) > limit * oow[2]))
        return;
    if (!(oow[0] > 0.f && oow[1] > 0.f && oow[2] > 0.f))
        return;
    const double lowest = std::min(std::min(double(coord[0]) / oow[0], double(coord[1]) / oow[1]),
                                   double(coord[2]) / oow[2]);
    const double shift = std::floor(lowest / 256.0) * 256.0;
    for (int i = 0; i < 3; ++i)
        coord[i] = float(double(coord[i]) - shift * double(oow[i]));
}

/* A draw's corners finished, off the game's thread and the GL one: each triangle's far wrapped texture
 * coordinates brought back and its fog from the table it was drawn under (fogByte). */
static void finishDraw(ThrashDraw& draw)
{
    for (const ThrashRenderer::Finish& f : draw.finishes)
    {
        ThrashVertex* out = draw.vertices + f.first;
        if (f.flags & (ThrashRenderer::kWrapS | ThrashRenderer::kWrapT))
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
            const std::array<float, 4>* view =
                f.fogView != 0 && f.fogView < draw.fogViews.size() ? &draw.fogViews[f.fogView] : nullptr;
            for (int i = 0; i < 3; ++i)
            {
                float oow = out[i].oow;
                if (view)
                {
                    /* The port's wide fog change: 1/w of the corner's distance from the eye rather than
                     * of its depth -- the depth times the length of (x/z, y/z, 1), x/z and y/z the
                     * corner's place on the screen through the view's projection. */
                    const float across = (out[i].x - (*view)[0]) / (*view)[2];
                    const float down = (out[i].y - (*view)[1]) / (*view)[3];
                    oow /= std::sqrt(1.0f + across * across + down * down);
                }
                out[i].combine[2] = fogByte(draw.fogTables[f.fogTable], oow);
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
    return a.texture == b.texture && a.levels == b.levels && a.format == b.format
           && a.wrapS == b.wrapS && a.wrapT == b.wrapT && a.zTest == b.zTest && a.zTestAlways == b.zTestAlways
           && a.zBuffer == b.zBuffer && a.alphaBlend == b.alphaBlend && a.cull == b.cull
           && a.chromaKey == b.chromaKey && a.cullMode == b.cullMode && a.clipMinX == b.clipMinX
           && a.clipMinY == b.clipMinY && a.clipMaxX == b.clipMaxX && a.clipMaxY == b.clipMaxY
           && a.gamma == b.gamma;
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
    batch.texture = m_texture;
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
    // The same state as the batch before, nothing between them: one draw, not two.
    if (!m_batches.empty() && sameState(m_batches.back(), batch))
    {
        m_batches.back().end = batch.end;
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
    std::copy(m_fogColor, m_fogColor + 3, draw->fogColor);
    draw->alphaTestRef = m_alphaTestRef;
    draw->chromaKeyColor = m_chromaKeyColor;
    draw->width = m_renderer->m_width;
    draw->height = m_renderer->m_height;
    draw->finishes.swap(m_finishes);
    m_finishes.clear();
    // NFS_FINISH_INLINE (the debug switch finish_inline): finished here, on the game's thread, as before.
    static const bool s_inline = [] {
        const char* value = SDL_getenv("NFS_FINISH_INLINE");
        return value && *value && *value != '0';
    }();
    if (s_watcher || s_inline)
    {
        finishDraw(*draw);
        draw->ready = true;
        if (s_watcher)
            s_watcher->drawn(*draw);
    }
    else
        Finisher::get().post(draw);
    m_vertices = takeVertices();
    glthread::post(m_renderer, [this, draw]() {
        {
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
}

void ThrashRenderer::drawPending(const ThrashDraw& draw)
{
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_renderer->m_texture, 0);
    glBindVertexArray(m_vertexArray);
    glViewport(0, 0, draw.width, draw.height);
    glUseProgram(m_program);
    // glOrtho(0, w, 0, h, 0, -65536).
    const float w = float(draw.width), h = float(draw.height);
    const float matrix[16] = {
        2.0f / w, 0.0f,     0.0f,            0.0f,
        0.0f,     2.0f / h, 0.0f,            0.0f,
        0.0f,     0.0f,     2.0f / 65536.0f, 0.0f,
        -1.0f,    -1.0f,    -1.0f,           1.0f,
    };
    glUniformMatrix4fv(m_locations.transform, 1, GL_FALSE, matrix);
    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(ThrashVertex) * draw.vertexCount, draw.vertices, GL_STREAM_DRAW);
    glVertexAttribPointer(m_locations.position, 3, GL_FLOAT, GL_FALSE, sizeof(ThrashVertex),
                          (const void*)offsetof(ThrashVertex, x));
    glEnableVertexAttribArray(m_locations.position);
    glVertexAttribPointer(m_locations.color, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(ThrashVertex),
                          (const void*)offsetof(ThrashVertex, color));
    glEnableVertexAttribArray(m_locations.color);
    glVertexAttribPointer(m_locations.texCoord, 3, GL_FLOAT, GL_FALSE, sizeof(ThrashVertex),
                          (const void*)offsetof(ThrashVertex, u));
    glEnableVertexAttribArray(m_locations.texCoord);
    glVertexAttribPointer(m_locations.combine, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(ThrashVertex),
                          (const void*)offsetof(ThrashVertex, combine));
    glEnableVertexAttribArray(m_locations.combine);
    glUniform3f(m_locations.fogColor, draw.fogColor[0], draw.fogColor[1], draw.fogColor[2]);
    glUniform1f(m_locations.alphaRef, draw.alphaTestRef);
    glUniform3i(m_locations.chromaKeyColor, GLint(draw.chromaKeyColor >> 16 & 0xff),
                GLint(draw.chromaKeyColor >> 8 & 0xff), GLint(draw.chromaKeyColor & 0xff));

    nfs::u32 first = 0;
    const Batch* previous = nullptr;
    bool scissor = false;
    for (const Batch& batch : draw.batches)
    {
        if (!previous || batch.texture != previous->texture)
        {
            glBindTexture(GL_TEXTURE_2D, batch.texture < m_glTextures.size() ? m_glTextures[batch.texture] : 0);
            glUniform1f(m_locations.levels, float(batch.levels));
            glUniform1i(m_locations.format, batch.format);
        }
        if (!previous || batch.wrapS != previous->wrapS || batch.wrapT != previous->wrapT)
        {
            glBindSampler(0, m_samplers[(batch.wrapS ? 1 : 0) + (batch.wrapT ? 2 : 0)]);
            glUniform2f(m_locations.wrap, batch.wrapS ? 1.f : 0.f, batch.wrapT ? 1.f : 0.f);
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
        if (!previous || batch.alphaBlend != previous->alphaBlend)
        {
            if (batch.alphaBlend)
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
            else
                glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ZERO);
        }
        if (!previous || batch.chromaKey != previous->chromaKey)
            glUniform1i(m_locations.chromaKey, batch.chromaKey ? 1 : 0);
        if (!previous || batch.gamma != previous->gamma)
            glUniform1f(m_locations.gamma, batch.gamma);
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
        glDrawArrays(GL_TRIANGLES, GLint(first), GLsizei(batch.end - first));
        first = batch.end;
    }
    glBindSampler(0, 0);
}

void ThrashRenderer::swap()
{
    m_renderer->ensureFramePacing();
    renderPending();
    if (s_watcher)
        s_watcher->swapped();
    DrawCounters& counters = s_counters;
    ++counters.frames;
    counters.depth16Frames += m_depth16;
    m_renderer->paceFrame();
    glthread::post(m_renderer, [this]() {
        glDisable(GL_SCISSOR_TEST);
        /* The frame's depth is done with, and the next frame clears it, as this one did: told so, a tiled GPU
         * (Mali, Adreno) does not write it back to memory. */
        if (m_depthClearedWhole)
        {
            glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
            const GLenum depth = GL_DEPTH_ATTACHMENT;
            glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &depth);
            m_depthClearedWhole = false;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glUseProgram(0);
        glBindTexture(GL_TEXTURE_2D, m_renderer->m_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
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
    word(nfs::u32(m_batches.size()));
    for (const Batch& b : m_batches)
    {
        for (const nfs::u32 w : {b.end, b.texture, b.levels, nfs::u32(b.format), nfs::u32(b.wrapS),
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
    for (const float f : {m_fogColor[0], m_fogColor[1], m_fogColor[2], m_alphaTestRef, m_colorFactor,
                          m_alphaFactor, m_gamma})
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
    const float r = float((color >> 16) & 0xff) / 255.f;
    const float g = float((color >> 8) & 0xff) / 255.f;
    const float b = float(color & 0xff) / 255.f;
    if (r != m_fogColor[0] || g != m_fogColor[1] || b != m_fogColor[2])
    {
        flush();
        m_fogColor[0] = r;
        m_fogColor[1] = g;
        m_fogColor[2] = b;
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
    if (found->second.index != m_texture)
    {
        flush();
        m_texture = found->second.index;
        m_textureLevels = found->second.levels;
        m_textureFormat = found->second.format;
    }
    found->second.useStamp = m_renderStamp;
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

/* The game's texels as they are, every level it supplies: 565 and 4444 in
 * formats of their own (4444 with its channels put right by the texture's
 * swizzle), 8888 as bytes swizzled from B, G, R, A, and only 1555 turned
 * round a bit into OpenGL's 5551.  The GL thread gives the texture storage of
 * that size, levels and format, or keeps what it had when they are the same. */
void ThrashRenderer::setTextureData(nfs::u32, nfs::u32 address, const void* data, nfs::u32 largeMipmap,
                                    nfs::u32 smallMipmap, TextureFormat format)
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
    texture.size = size;
    texture.levels = levels;
    texture.format = kind;
    if (texture.index == m_texture)
    {
        m_textureLevels = levels;
        m_textureFormat = kind;
    }

    std::vector<nfs::u8> copied(static_cast<const nfs::u8*>(data),
                                  static_cast<const nfs::u8*>(data) + texels * texelBytes);
    if (format == TF_ARGB_1555)
        alphaBitDown(copied);
    const nfs::u32 index = texture.index;
    if (s_watcher)
        s_watcher->uploaded(index, size, levels, format, fresh, copied);
    glthread::post(m_renderer, [this, index, size, levels, format, fresh, copied = std::move(copied)]() mutable {
        if (fresh && index < m_glTextures.size() && m_glTextures[index])
        {
            glDeleteTextures(1, &m_glTextures[index]);
            m_glTextures[index] = 0;
        }
        upload(index, size, size, levels, format, copied);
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
    texture.size = width;
    texture.levels = 1;
    texture.format = kind;
    if (texture.index == m_texture)
    {
        m_textureLevels = 1;
        m_textureFormat = kind;
    }
    std::vector<nfs::u8> copied(static_cast<const nfs::u8*>(data),
                                  static_cast<const nfs::u8*>(data) + std::size_t(width) * height * texelBytes);
    if (format == TF_ARGB_1555)
        alphaBitDown(copied);
    const nfs::u32 index = texture.index;
    // Always made afresh: its size is its own, not a square of the Voodoo's.
    glthread::post(m_renderer, [this, index, width, height, format, copied = std::move(copied)]() mutable {
        if (index < m_glTextures.size() && m_glTextures[index])
        {
            glDeleteTextures(1, &m_glTextures[index]);
            m_glTextures[index] = 0;
        }
        upload(index, width, height, 1, format, copied);
    });
}

void ThrashRenderer::upload(nfs::u32 index, nfs::u32 width, nfs::u32 height, nfs::u32 levels, TextureFormat format,
                            std::vector<nfs::u8>& texels)
{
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
    if (index >= m_glTextures.size())
        m_glTextures.resize(index + 1, 0);
    GLuint& name = m_glTextures[index];
    if (!name)
    {
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexStorage2D(GL_TEXTURE_2D, GLsizei(levels), internal, GLsizei(width), GLsizei(height));
        if (format == TF_ARGB_4444)
        {
            // OpenGL reads A R G B as R G B A: each channel from the next one along.
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_GREEN);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_ALPHA);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_RED);
        }
        else if (format == TF_ARGB_8888)
        {
            // B, G, R, A in memory: red and blue change places.
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
        }
    }
    else
    {
        glBindTexture(GL_TEXTURE_2D, name);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const nfs::u8* level = texels.data();
    for (nfs::u32 across = width, down = height, lod = 0; lod < levels; ++lod, across >>= 1, down >>= 1)
    {
        glTexSubImage2D(GL_TEXTURE_2D, GLint(lod), 0, 0, GLsizei(across), GLsizei(down), layout, type, level);
        level += std::size_t(across) * down * texelBytes;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

/* THRASH_treset: every texture but the window's one-texel one given up --
 * after what is queued is drawn, which may still use them. */
void ThrashRenderer::resetTextures()
{
    renderPending();
    std::vector<nfs::u32> released;
    for (auto it = m_textures.begin(); it != m_textures.end();)
    {
        if (it->first == 0)
        {
            ++it;
            continue;
        }
        released.push_back(it->second.index);
        it = m_textures.erase(it);
    }
    if (s_watcher)
        s_watcher->released(released);
    glthread::post(m_renderer, [this, released]() {
        for (const nfs::u32 index : released)
            if (index < m_glTextures.size() && m_glTextures[index])
            {
                glDeleteTextures(1, &m_glTextures[index]);
                m_glTextures[index] = 0;
            }
    });
}

/* What a triangle needs of the renderer's state, taken now; the work on its corners -- the texture
 * coordinates brought back, the fog -- left to the finisher's thread (finishDraw), off the game's. */
void ThrashRenderer::finishTriangle(ThrashVertex* out)
{
    const bool fogged = (m_fogMode & 0x3) == 0x2;
    const nfs::u8 combine[4] = { nfs::u8(m_colorFactor != 0.f), nfs::u8(m_alphaFactor != 0.f), 0,
                                   nfs::u8(fogged) };
    for (int i = 0; i < 3; ++i)
        std::memcpy(out[i].combine, combine, sizeof combine);
    const nfs::u8 flags = nfs::u8((m_wrapS ? kWrapS : 0) | (m_wrapT ? kWrapT : 0) | (fogged ? kFogged : 0));
    if (flags)
        m_finishes.push_back({m_vertexCount, nfs::u16(m_fogTableIndex),
                              nfs::u16(m_fogViews[size_t(m_fogViewIndex)][2] != 0.f ? m_fogViewIndex : 0), flags});
    m_vertexCount += 3;
    DrawCounters& counters = s_counters;
    ++counters.triangles;
    if (fogged)
        ++counters.fogged;
}

}
