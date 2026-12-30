#include <new>
#include <lib/renderer.h>
#include <lib/window.h>
#include <lib/gamepad.h>
#include <SDL3/SDL.h>
#include <lib/glcompat.h>
#include <lib/glfuncs.h>
#include <lib/drawthreads.h>
#include <lib/fpscounter.h>
#include <lib/glthread.h>
#include <lib/rendertrace.h>
#include <lib/timer.h>
#include <array>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>
#ifdef __ANDROID__
#include <EGL/egl.h>
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace
{

#ifdef NFS_TRACE_MSG
struct PresentStats
{
    unsigned update, present, swap, unlock0, unlockN;
    Uint64   last;
};
PresentStats g_ps = {0,0,0,0,0,0};
void tick(const char* what)
{
    if      (!SDL_strcmp(what, "update"))   g_ps.update++;
    else if (!SDL_strcmp(what, "present"))  g_ps.present++;
    else if (!SDL_strcmp(what, "swap"))     g_ps.swap++;
    else if (!SDL_strcmp(what, "unlock0"))  g_ps.unlock0++;
    else                                     g_ps.unlockN++;
    const Uint64 now = SDL_GetTicks();
    if (now - g_ps.last >= 1000)
    {
        SDL_Log("[GFX] per sec: update=%u present=%u swap=%u unlock(0)=%u unlock(n)=%u",
                g_ps.update, g_ps.present, g_ps.swap, g_ps.unlock0, g_ps.unlockN);
        g_ps.update = g_ps.present = g_ps.swap = g_ps.unlock0 = g_ps.unlockN = 0;
        g_ps.last = now;
    }
}
#else
inline void tick(const char*) {}
#endif
}

namespace nfs
{

/* Fraction of the picture's own height, for a keyboard with no line to stop
 * under (setKeyboardLine): one raised with the overlay's button where nothing
 * is typed.  Nineteen percent was fitted by eye to the name box with its Ok and
 * Cancel, before the keyboard's own height was known; the strip it frees at the
 * bottom is itself under the keyboard. */
static const float s_keyboardShiftFraction = 0.19f;

/* Written from the thread SDL raises the event on, read by present() on the
 * SDL thread and by the activity over JNI. */
static SDL_AtomicInt s_screenKeyboardVisible;

/* The keyboard's height in window pixels (Android's UI thread writes it), and
 * the line it stops under, in ten-thousandths of the picture's height from its
 * top, -1 for none (the game's thread writes it).  The line stays this far
 * clear of the keyboard, a fraction of the picture again. */
static SDL_AtomicInt s_screenKeyboardHeight;
static SDL_AtomicInt s_keyboardLine;
static const float s_keyboardLineMargin = 0.015f;

/* Both edges arrive here, which is why this watches SDL instead of asking
 * Android: SDL raises SHOWN from the task that opens the keyboard, and the
 * system back key routes through onNativeKeyboardFocusLost -> SDL_StopTextInput
 * -> HIDDEN.  A keyboard dismissed behind the game's back still reports. */
static bool SDLCALL keyboardEventWatch(void* /*userdata*/, SDL_Event* event)
{
    if (event->type == SDL_EVENT_SCREEN_KEYBOARD_SHOWN)
        SDL_SetAtomicInt(&s_screenKeyboardVisible, 1);
    else if (event->type == SDL_EVENT_SCREEN_KEYBOARD_HIDDEN)
        SDL_SetAtomicInt(&s_screenKeyboardVisible, 0);
    return true;
}


#if !NFS_GLES
void GLAPIENTRY errorCallback(GLenum /*source*/, GLenum type, GLuint /*id*/, GLenum severity, GLsizei /*length*/, const GLchar* message, const void* /*userParam*/)
{
    if (severity != GL_DEBUG_SEVERITY_NOTIFICATION)
    SDL_LogError(SDL_LOG_CATEGORY_RENDER, "OpenGL: %s type = 0x%x, severity = 0x%x, \"%s\"\n",
            (type == GL_DEBUG_TYPE_ERROR ? "** GL ERROR **" : ""),
            type, severity, message);
}
PFNGLDEBUGMESSAGECALLBACKPROC glDebugMessageCallback;
#endif

static const char g_blitPreamble[] = NFS_GLSL_PREAMBLE;

/* Blits m_texture over the whole viewport.  The viewport is already set to the
 * aspect-correct letterbox rectangle, so the quad is plain NDC and needs no
 * matrix.  v is flipped because the game's framebuffer has row 0 at the top. */
static const char g_blitVertexShader[] =
"in vec2 a_position;"
"in vec2 a_texCoord;"
"out vec2 v_texCoord;"
"void main()"
"{"
"    v_texCoord = a_texCoord;"
"    gl_Position = vec4(a_position, 0.0, 1.0);"
"}";

/* Picture adjustment is applied here, on the finished frame, rather than inside
 * the Glide renderer: one pass over the screen instead of work on every
 * fragment of every triangle, and it covers the 2D menus and the movies as well
 * as a race.  The game has a gamma of its own that reaches the Glide shader;
 * the two simply compose.  Above 1 gamma lifts the dark end hardest, which is
 * the point -- the night tracks are lit almost entirely by the car's own
 * headlights.
 *
 * The three sliders make one curve, the same for red, green and blue: gamma
 * first, then contrast around mid grey, then brightness as an offset
 * (adjustmentCurve).  It is worked out on the CPU when a slider moves, 256
 * points into a texture, and the shader looks a channel up in it -- three
 * fetches from 512 bytes that stay in the texture cache, where the formula
 * cost every pixel of the screen three pow.  The lookup is linear between the
 * points, which a stored level falls exactly on.  At the sliders' neutral
 * values the blit is the texel as it is, by a program of its own without
 * NFS_ADJUST: a branch on a uniform instead, the same way for every pixel, is
 * half of such a pixel's work on an Adreno 3xx, by Mesa's compiler. */
static const char g_blitFragmentShader[] =
"in vec2 v_texCoord;"
"layout (location=0) out vec4 o_color;"
"uniform sampler2D u_texture;"
"\n#ifdef NFS_ADJUST\n"
"uniform sampler2D u_curve;"
"vec2 point(float level)"
"{"
"    return vec2(level * (255.0 / 256.0) + 0.5 / 256.0, 0.5);"
"}"
"\n#endif\n"
"void main()"
"{"
"    vec4 texel = texture(u_texture, v_texCoord);"
"\n#ifdef NFS_ADJUST\n"
"    texel.r = texture(u_curve, point(texel.r)).r;"
"    texel.g = texture(u_curve, point(texel.g)).r;"
"    texel.b = texture(u_curve, point(texel.b)).r;"
"\n#endif\n"
"    o_color = texel;"
"}";

/* Whether the picture adjustment changes nothing (no curve): the sliders' own neutral values, and a hair
 * either side of them, which moves no stored level. */
static bool neutral(const DisplayAdjustment& adjustment)
{
    return std::fabs(adjustment.gamma - 1.0f) < 1e-4f && std::fabs(adjustment.contrast - 1.0f) < 1e-4f
        && std::fabs(adjustment.brightness) < 1e-4f;
}

/* The sliders' curve at the 256 stored levels: what the blit's formula gave a level before it was a lookup. */
static void adjustmentCurve(const DisplayAdjustment& adjustment, float (&curve)[256])
{
    const float exponent = 1.0f / std::max(adjustment.gamma, 0.001f);
    for (int i = 0; i < 256; ++i)
    {
        float c = std::pow(float(i) / 255.0f, exponent);
        c = (c - 0.5f) * adjustment.contrast + 0.5f + adjustment.brightness;
        curve[i] = std::clamp(c, 0.0f, 1.0f);
    }
}

/* The launcher sets them before the game starts, the way it does the frame cap
 * and the orientation, and the game's graphics screens move them from then on
 * (port_display.cpp).  The neutral value is what an unset or unparseable
 * variable means, so a missing launcher leaves the picture exactly as the game
 * drew it. */
static float envFloat(const char* name, float neutral, float low, float high)
{
    const char* value = SDL_getenv(name);
    const float parsed = value && *value ? float(SDL_atof(value)) : neutral;
    return (parsed >= low && parsed <= high) ? parsed : neutral;
}

/* Written by the game's thread as a slider moves, read by whichever thread
 * draws the frame. */
struct DisplayValues
{
    std::atomic<float> gamma{ envFloat("NFS_GAMMA", 1.f, 0.05f, 10.f) };
    std::atomic<float> brightness{ envFloat("NFS_BRIGHTNESS", 0.f, -1.f, 1.f) };
    std::atomic<float> contrast{ envFloat("NFS_CONTRAST", 1.f, 0.05f, 10.f) };
};

static DisplayValues& displayValues()
{
    static DisplayValues s_values;
    return s_values;
}

DisplayAdjustment displayAdjustment()
{
    DisplayValues& values = displayValues();
    return { values.gamma.load(std::memory_order_relaxed), values.brightness.load(std::memory_order_relaxed),
             values.contrast.load(std::memory_order_relaxed) };
}

void setDisplayAdjustment(const DisplayAdjustment& adjustment)
{
    DisplayValues& values = displayValues();
    values.gamma.store(adjustment.gamma, std::memory_order_relaxed);
    values.brightness.store(adjustment.brightness, std::memory_order_relaxed);
    values.contrast.store(adjustment.contrast, std::memory_order_relaxed);
}

/* 0 until Android has told it, and for good where nobody does (a PC). */
static std::atomic<float> s_displayHz{0.f};

void setDisplayRate(float hz)
{
    if (s_displayHz.exchange(hz, std::memory_order_relaxed) != hz)
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[GFX] display %.1f Hz", double(hz));
}

float displayRate()
{
    return s_displayHz.load(std::memory_order_relaxed);
}

namespace
{
std::atomic<Renderer*>* activeSlot()
{
    static std::atomic<Renderer*> slot{nullptr};
    return &slot;
}

/* The renderers alive, oldest first: a renderer let go while it is the active one hands that over
 * to the newest left.  The THRASH driver's own renderer was the active one when the game shut Glide
 * for a movie (the attract demo after the menus), and the movie's frames went to it after it was
 * deleted: the GL thread made the freed renderer's context current and crashed (an Adreno 308 tablet,
 * 0.84).  The newest one left takes the slot, or none: with no renderer left it stays empty until a
 * frame is shown, and active() answers the newest alive meanwhile. */
struct LiveRenderers
{
    std::mutex             lock;
    std::vector<Renderer*> all;
};

LiveRenderers& liveRenderers()
{
    static LiveRenderers live;
    return live;
}
}

/* A context is created current on the thread that creates it, and a window's
 * surface can be current on one thread only: the GL thread lets go of its
 * context first.  With the app in the background SDL waits here until it is
 * back, so the arena's lock is let go meanwhile: the game's other threads --
 * its timers, the network's -- go on. */
static SDL_GLContext createContext(App* app, SDL_Window* window)
{
    glthread::release();
    glthread::creating(true);
    app->unlockContext();
    const SDL_GLContext context = SDL_GL_CreateContext(window);
    if (!context)
        SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[GFX] no OpenGL context: %s", SDL_GetError());
    app->lockContext();
    glthread::creating(false);
    return context;
}

Renderer::Renderer(App* application, Window *window)
    :   m_application(application)
    ,   m_window(window)
    ,   m_renderer(createContext(application, m_window->m_window))
    ,   m_blitProgram(0)
    ,   m_adjustProgram(0)
    ,   m_blitCurveTexture(0)
    ,   m_blitVertexArray(0)
    ,   m_blitVertexBuffer(0)
    ,   m_videoMemory(new MemMap(800*600*2*2)) // double buffer 16 bits 800x600
    ,   m_currentBuffer(0)
    ,   m_depth(16)
    ,   m_swapInterval(0)
    ,   m_frameNs(0)
    ,   m_nextFrameNs(0)
    ,   m_frameStartNs(0)
    ,   m_presentNs(0)
    ,   m_convertBuffer(nullptr)
    ,   m_frame565(0)
    ,   m_frameRead(0)
    ,   m_frameDraw(0)
    ,   m_colorPalette()
    ,   m_lastWindowW(-1)
    ,   m_lastWindowH(-1)
    ,   m_vpX(0), m_vpY(0), m_vpW(0), m_vpH(0)
    ,   m_keyboardShift(0)
{
    SDL_SetAtomicInt(&s_screenKeyboardVisible, 0);
    SDL_SetAtomicInt(&s_keyboardLine, -1);
    SDL_AddEventWatch(keyboardEventWatch, nullptr);
    {
        LiveRenderers& live = liveRenderers();
        const std::lock_guard<std::mutex> guard(live.lock);
        live.all.push_back(this);
    }
    if (!setCurrent())  // the window's surface gone just as the context was made
        setCurrentAway();
    loadGlFunctions();
#if !NFS_GLES
    glDebugMessageCallback = (PFNGLDEBUGMESSAGECALLBACKPROC)SDL_GL_GetProcAddress("glDebugMessageCallback");
    if (glDebugMessageCallback)
    {
        glEnable(GL_DEBUG_OUTPUT);
        glDebugMessageCallback(errorCallback, 0);
    }
#endif

    glGenTextures(1, &m_texture);
    glBindTexture(GL_TEXTURE_2D, m_texture);

    initBlit();

    clearCurrent();
}

namespace
{

void logShader(GLuint shader, const char* what)
{
    GLint status = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (status)
        return;
    GLint maxLen = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &maxLen);
    if (maxLen > 1)
    {
        GLchar* log = static_cast<GLchar*>(malloc(maxLen));
        GLsizei len = 0;
        glGetShaderInfoLog(shader, maxLen, &len, log);
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "%s: %s", what, log);
        free(log);
    }
}

void logProgram(GLuint program, const char* what)
{
    GLint status = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &status);
    if (status)
        return;
    GLint maxLen = 0;
    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &maxLen);
    if (maxLen > 1)
    {
        GLchar* log = static_cast<GLchar*>(malloc(maxLen));
        GLsizei len = 0;
        glGetProgramInfoLog(program, maxLen, &len, log);
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "%s: %s", what, log);
        free(log);
    }
}

}

// The blit's program, plain or with the sliders' curve (NFS_ADJUST), its textures' units set.
static GLuint blitProgram(bool adjusts)
{
    const GLuint program = glCreateProgram();
    for (const bool vertex : { true, false })
    {
        const GLchar* const source[3] = { g_blitPreamble, adjusts ? "#define NFS_ADJUST\n" : "",
                                          vertex ? g_blitVertexShader : g_blitFragmentShader };
        const GLuint shader = glCreateShader(vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
        glShaderSource(shader, 3, source, nullptr);
        glCompileShader(shader);
        logShader(shader, vertex ? "blit vertex shader" : "blit fragment shader");
        glAttachShader(program, shader);
        glDeleteShader(shader);  // with the program
    }
    glBindAttribLocation(program, 0, "a_position");
    glBindAttribLocation(program, 1, "a_texCoord");
    glLinkProgram(program);
    logProgram(program, "blit program");
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "u_texture"), 0);
    glUniform1i(glGetUniformLocation(program, "u_curve"), 1);
    glUseProgram(0);
    return program;
}

void Renderer::initBlit()
{
    m_blitProgram = blitProgram(false);
    m_adjustProgram = blitProgram(true);

    /* The curve: a row of 256 half floats, the precision the lookup between two points keeps; filled when
     * the sliders first leave neutral (presentFrame). */
    glGenTextures(1, &m_blitCurveTexture);
    glBindTexture(GL_TEXTURE_2D, m_blitCurveTexture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R16F, 256, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    /* x, y, u, v -- triangle strip: top-left, bottom-left, top-right, bottom-right */
    static const float quad[16] = {
        -1.0f,  1.0f, 0.0f, 0.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 1.0f, 0.0f,
         1.0f, -1.0f, 1.0f, 1.0f,
    };

    glGenVertexArrays(1, &m_blitVertexArray);
    glBindVertexArray(m_blitVertexArray);
    glGenBuffers(1, &m_blitVertexBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, m_blitVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);

    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4*sizeof(float), 0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4*sizeof(float), (const void*)(2*sizeof(float)));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);
}

Renderer::~Renderer()
{
    {
        LiveRenderers& live = liveRenderers();
        const std::lock_guard<std::mutex> guard(live.lock);
        live.all.erase(std::remove(live.all.begin(), live.all.end(), this), live.all.end());
        Renderer* expected = this;
        activeSlot()->compare_exchange_strong(expected, live.all.empty() ? nullptr : live.all.back());
    }
    SDL_RemoveEventWatch(keyboardEventWatch, nullptr);
    glthread::release();
    rendertrace::contextGone(static_cast<SDL_GLContext>(m_renderer));
    // The arena's frame memory: a renderer is made anew for every change between the menus and a race.
    delete m_videoMemory;
    free(m_convertBuffer);
    SDL_GL_DestroyContext(static_cast<SDL_GLContext>(m_renderer));
}

bool Renderer::setCurrent()
{
    bool taken = SDL_GL_MakeCurrent(m_window->m_window, static_cast<SDL_GLContext>(m_renderer));
#ifdef __ANDROID__
    // SDL says yes with the window's surface gone too: it takes the context with no surface, or nothing at all.
    taken = taken && eglGetCurrentSurface(EGL_DRAW) != EGL_NO_SURFACE;
#endif
    if (!taken)
    {
        static unsigned s_failures = 0;
        if (++s_failures <= 8u)
            SDL_Log("[GFX] the window has no surface to draw to (%u)", s_failures);
        return false;
    }
    m_windowNew = true;
    /* The swap interval belongs to the surface, and a new one -- the app back from the background -- starts
     * at 1: the one in force is given to it, and judged anew (followSwapWait). */
    if (m_glSwapInterval >= 0)
    {
        SDL_GL_SetSwapInterval(m_glSwapInterval);
        m_swapWindowStart = 0;
    }
    return true;
}

/* On a surface of one pixel that is never shown.  What the game uploads and draws into its textures while
 * there is no window is kept, and the picture is whole when the window is back. */
void Renderer::setCurrentAway()
{
#ifdef __ANDROID__
    const EGLDisplay display = EGLDisplay(SDL_EGL_GetCurrentDisplay());
    static const EGLint size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    // Where the window's config has no such surface this is EGL_NO_SURFACE, which asks for none at all.
    static const EGLSurface nowhere =
        eglCreatePbufferSurface(display, EGLConfig(SDL_EGL_GetCurrentConfig()), size);
    if (!eglMakeCurrent(display, nowhere, nowhere, EGLContext(m_renderer)))
    {
        static unsigned s_failures = 0;
        if (++s_failures <= 8u)
            SDL_Log("[GFX] no context without the window: 0x%x", unsigned(eglGetError()));
    }
#endif
}

void Renderer::clearCurrent()
{
    SDL_GL_MakeCurrent(m_window->m_window, nullptr);
}

void Renderer::setVideoMode(nfs::u32 w, nfs::u32 h, nfs::u32 bpp)
{
    // Arena LFB remains two-byte RGB565 for Glide; allocate for the actual mode.
    // This also covers the existing 1024x768 mode, beyond the old 800x600 buffer.
    const size_t bytes = size_t(w) * h * 2 * 2;
    if (!w || !h || bytes > 128u * 1024u * 1024u) throw std::bad_alloc();
    if (bytes > m_videoMemory->getBlockSize()) {
        // The old one first: together they are the most the game ever asks for at once.
        delete m_videoMemory;
        m_videoMemory = nullptr;
        m_videoMemory = new MemMap(nfs::u32(bytes));
    }
    m_currentBuffer = 0;
    m_lastWindowW = m_lastWindowH = -1;
    m_width = w;
    m_height = h;
    m_depth = bpp;

    /* The per-frame path is glTexSubImage2D, so the storage has to be allocated
     * here and in the format update() will actually upload -- 5_6_5 for the
     * 16-bit surface, RGBA bytes for the palettised one. */
    const nfs::u32 width = w, height = h;
    glthread::post(this, [this, width, height]() {
        glBindTexture(GL_TEXTURE_2D, m_texture);
        glDisable(GL_DITHER);
        /* Sized internal format, deliberately, and eight bits per channel for
         * both arena depths.  This used to ask for the unsized GL_RGB, which
         * each implementation is free to resolve as it likes: desktop GL picked
         * 8 bits per channel while GLES on Mali picked a genuine RGB565 -- 32
         * colour levels per channel instead of 256.  Everything the Glide
         * renderer draws lands in this texture, so on the phone the whole 3D
         * image was being quantised to 16 bits and then dithered on top, which
         * is invisible in a still frame and crawls as soon as anything moves.
         * Measured directly: "render target R8 G8 B8" on Windows against
         * "R5 G6 B5" on the device. */
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        // Or the filter mixes the opposite edge into an enlarged picture's outermost pixels.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        /* Scratch for the palettised frame's colours, sized once per mode change: the target is RGBA8, and GL takes no
         * palette.  A 16-bit frame goes to the GPU as it is (update). */
        free(m_convertBuffer);
        m_convertBuffer = reinterpret_cast<nfs::u8*>(malloc(size_t(width) * height * 4));

        if (!m_frameRead)
        {
            glGenFramebuffers(1, &m_frameRead);
            glGenFramebuffers(1, &m_frameDraw);
        }
        // Of the last mode's size: made again by the first frame that needs it.
        if (m_frame565)
            glDeleteTextures(1, &m_frame565);
        m_frame565 = 0;
    });
}

void Renderer::updatePalette(nfs::u32 colorCount, const nfs::u32* colors)
{
    NFS2_ASSERT(colorCount <= 256);
    memcpy(m_colorPalette, colors, colorCount*4);
}

nfs::u32 Renderer::getFrontBuffer() const
{
    return m_videoMemory->getBlockStart() + m_currentBuffer * m_width * m_height * 2;
}

nfs::u32 Renderer::getBackBuffer() const
{
    return m_videoMemory->getBlockStart() + (1 - m_currentBuffer) * m_width * m_height * 2;
}

/* The frame rate on the screen (NFS_SHOW_FPS): null while it is not asked for.  The GL thread's, and one for
 * all the renderers, which come and go between the menus and a race. */
static FpsCounter* fpsCounter()
{
    static FpsCounter s_counter;
    static const bool s_shown = [] {
        const char* value = SDL_getenv("NFS_SHOW_FPS");
        return value && *value == '1';
    }();
    return s_shown ? &s_counter : nullptr;
}

/* At the window's upper edge, in the middle, over the top of the race's mirror: clear of the road, the touch
 * controls, the dials and the map, and above the pause's title.  In the blit's own pass and with its program:
 * one more draw, and the digits' texture written only when the number is another one. */
void Renderer::drawFps(int windowWidth, int windowHeight)
{
    const int fps = fpsCounter()->shown();
    if (fps < 0)
        return;
    const bool made = m_fpsTexture != 0;
    if (!made)
        glGenTextures(1, &m_fpsTexture);
    glBindTexture(GL_TEXTURE_2D, m_fpsTexture);
    if (!made)
    {
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kFpsPlateWidth, kFpsPlateHeight);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    if (fps != m_fpsDrawn)
    {
        nfs::u8 plate[kFpsPlateBytes];
        drawFpsPlate(fps, plate);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kFpsPlateWidth, kFpsPlateHeight, GL_RGBA, GL_UNSIGNED_BYTE, plate);
        m_fpsDrawn = fps;
    }
    // The plate's pixels are whole ones of the window, 4 on a 1080 high screen: at most 3.75 % of the height.
    const int scale = std::max(1, windowHeight / 240);
    const int width = kFpsPlateWidth * scale, height = kFpsPlateHeight * scale;
    glViewport((windowWidth - width) / 2, windowHeight - height, width, height);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindTexture(GL_TEXTURE_2D, m_texture);
}

/* The pads are read on the game's thread, the frame goes to the GL thread, and
 * the game waits only if that is still a frame behind -- that wait now stands
 * for the time present() used to spend in the swap (paceFrame). */
void Renderer::present(bool movie)
{
    tick("present");
    Gamepad::update();
    const nfs::u32 width = m_width, height = m_height;
    glthread::post(this, [this, width, height]() { presentFrame(width, height); });
    m_presentNs += glthread::presentPosted(1, movie);
}

bool Renderer::windowTakesPicture(int& x, int& y) const
{
    if ((!m_windowAlways && m_way != Way::Window) || glthread::offWindow() || m_windowDepthBits < 24
        || SDL_GetAtomicInt(&s_screenKeyboardVisible) || !neutral(displayAdjustment()))
        return false;
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(m_window->m_window, &w, &h);
    /* Or a little larger, its width a multiple of 8 (shapeSize), on a screen of 2340 x 1080 say: placed as the blit
     * places it, and cut at the sides.  A smaller one leaves columns the blit has black. */
    x = (w - int(m_width)) / 2;
    y = (h - int(m_height)) / 2;
    return w <= int(m_width) && h <= int(m_height) && int(m_width) - w < 8 && int(m_height) - h < 8;
}

void Renderer::presentFrame(nfs::u32 width, nfs::u32 height)
{
    const FrameIn frameIn = std::exchange(m_frameIn, FrameIn::Texture);
    /* No window to show the frame on.  The swap that would have waited for the GPU and for the display is
     * not there either, so the wait is made here: the GPU's work done, then a few frames a second while the
     * game's time stands still, or about the display's rate in a network race, which goes on. */
    if (glthread::offWindow())
    {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const Uint64 from = SDL_GetTicksNS();
        if (FpsCounter* const fps = fpsCounter())
            fps->restart();
        glFinish();
        SDL_Delay(timeSuspended() ? 50 : 15);
        glthread::waited(SDL_GetTicksNS() - from);
        glthread::retakeWindow();
        glthread::presentDone();
        return;
    }
    /* Nothing drawn since the frame before, or a frame begun in a window that is not the one there now (the app back
     * from the background): there is no picture to show, and the display keeps the last one. */
    const bool inWindow = frameIn == FrameIn::Window;
    if (frameIn == FrameIn::Shown || (inWindow && m_windowNew))
    {
        glthread::presentDone();
        return;
    }
    const Uint64 presentStart = rendertrace::on() ? SDL_GetTicksNS() : 0;
    rendertrace::begin(rendertrace::Span::Present);
    /* The window's: the THRASH renderer leaves its own target bound from the frame's clear to its swap,
     * so that the clear and the draws are one pass. */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, m_texture);
    int w, h;
    SDL_GetWindowSizeInPixels(m_window->m_window, &w, &h);
    SDL_LockSpinlock(&m_viewportLock);

    /* The letterbox math below only ever changes when the window's pixel
     * size does -- window resizes/rotations are rare compared to how often
     * present() runs (every game frame), and phase-2 touch input reads the
     * same rect via getViewportRect(), so it is worth keeping it cheap to
     * call from there too rather than recomputing on every present(). */
    if (w != m_lastWindowW || h != m_lastWindowH)
    {
        float gameAspect = float(width) / float(height);
        float windowAspect = float(w) / float(h);
        if (windowAspect > gameAspect)
        {
            m_vpH = h;
            m_vpW = int(h * gameAspect + 0.5f);
            m_vpX = (w - m_vpW) / 2;
            m_vpY = 0;
        }
        else
        {
            m_vpW = w;
            m_vpH = int(w / gameAspect + 0.5f);
            m_vpX = 0;
            m_vpY = (h - m_vpH) / 2;
        }
        /* A picture made for this rectangle, its width rounded to a multiple of 8 (shapeSize): shown pixel for
         * pixel, two columns at most cut or left black at each side, rather than all of it resampled. */
        if (std::abs(m_vpW - int(width)) < 8 && std::abs(m_vpH - int(height)) < 8)
        {
            m_vpW = int(width);
            m_vpH = int(height);
            m_vpX = (w - m_vpW) / 2;
            m_vpY = (h - m_vpH) / 2;
        }
        m_lastWindowW = w;
        m_lastWindowH = h;
    }

    /* Recomputed every frame rather than cached with the letterbox: it follows
     * the keyboard, not the window size. */
    m_keyboardShift = 0;
    if (SDL_GetAtomicInt(&s_screenKeyboardVisible))
    {
        const int line = SDL_GetAtomicInt(&s_keyboardLine);
        const int keyboard = SDL_GetAtomicInt(&s_screenKeyboardHeight);
        if (line >= 0 && keyboard > 0)
        {
            // How far above the window's bottom the line's bottom is, unraised; it must clear the keyboard.
            const int lineAbove = m_vpY + int(m_vpH * (1.f - float(line) / 10000.f) + 0.5f);
            const int wanted = keyboard + int(m_vpH * s_keyboardLineMargin + 0.5f);
            m_keyboardShift = std::clamp(wanted - lineAbove, 0, h);
        }
        else if (line < 0)
            m_keyboardShift = int(m_vpH * s_keyboardShiftFraction + 0.5f);
    }
    const int vpX = m_vpX, vpY = m_vpY + m_keyboardShift, vpW = m_vpW, vpH = m_vpH;
    SDL_UnlockSpinlock(&m_viewportLock);

    if (!inWindow)
    {
        glViewport(0, 0, w, h);
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    /* Render the game texture into the aspect-ratio-correct viewport.  The quad
     * is in NDC, so the letterbox rectangle is expressed purely by the viewport
     * and no projection matrix is needed. */
    glViewport(vpX, vpY, vpW, vpH);

    /* The Glide renderer leaves depth test, culling and blending enabled; none makes
     * sense for the blit or the frame counter, and it re-sets all per draw call.  In a frame
     * drawn in the window the front faces are the other way round: the counter would be culled. */
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);

    const DisplayAdjustment adjustment = displayAdjustment();
    const bool adjust = !neutral(adjustment);
    glUseProgram(adjust ? m_adjustProgram : m_blitProgram);
    if (adjust)
    {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, m_blitCurveTexture);
        // The curve made again only when a slider has moved.
        if (adjustment.gamma != m_curveOf.gamma || adjustment.contrast != m_curveOf.contrast
            || adjustment.brightness != m_curveOf.brightness)
        {
            float curve[256];
            adjustmentCurve(adjustment, curve);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RED, GL_FLOAT, curve);
            m_curveOf = adjustment;
        }
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_texture);
    glBindVertexArray(m_blitVertexArray);
    if (!inWindow)
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (fpsCounter())
        drawFps(w, h);
    // After the last that is drawn, as the picture's depth is given up (ThrashRenderer::swap).
    if (inWindow && m_windowDepthDone)
    {
        const GLenum gone[] = { GL_DEPTH, GL_STENCIL };
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, gone);
    }

    glBindVertexArray(0);
    glUseProgram(0);
    glEnable(GL_BLEND);

    // No glFlush: the swap submits the frame itself.
    rendertrace::end(rendertrace::Span::Present);
    const Uint64 swapStartForPacing = SDL_GetTicksNS();
    const Uint64 swapStart = presentStart ? swapStartForPacing : 0;
    if (presentStart)
        rendertrace::addCpu(rendertrace::Cpu::Present, swapStart - presentStart);
    const bool swapped = SDL_GL_SwapWindow(m_window->m_window);
    if (!swapped)
    {
        static unsigned s_failures = 0;
        if (++s_failures <= 8u || (s_failures % 600u) == 0u)
            SDL_Log("[GFX] swap failed (%u): %s", s_failures, SDL_GetError());
        // The surface is gone: the window's present one is asked for, and not flat out.
        SDL_Delay(16);
        glthread::retakeWindow();
    }
#ifdef __ANDROID__
    /* Android can give the window another surface with SDL's pause and return cancelling out, the app told of
     * neither: the swap may then go on saying yes to the old one, with nothing on the screen. */
    else if (eglGetCurrentSurface(EGL_DRAW)
             != SDL_GetPointerProperty(SDL_GetWindowProperties(m_window->m_window),
                                       SDL_PROP_WINDOW_ANDROID_SURFACE_POINTER, nullptr))
        glthread::retakeWindow();
#endif
    const Uint64 swapEnd = SDL_GetTicksNS();
    glthread::waited(swapEnd - swapStartForPacing);
    if (presentStart)
        rendertrace::addCpu(rendertrace::Cpu::SwapWait, swapEnd - swapStart);
    if (FpsCounter* const fps = swapped ? fpsCounter() : nullptr)
        fps->frame(swapEnd);
    rendertrace::frameDone();
    // A driver that waits for the window's next buffer waits as a frame begins in it, not in the swap after it.
    followSwapWait(swapEnd, swapEnd - swapStartForPacing + (inWindow ? m_windowWaitNs : 0), inWindow);
    /* The single point where a frame actually reaches the screen, for both the
     * DirectDraw/2D menu path and the THRASH driver's (ThrashRenderer::swap()
     * ends up here too).  Every message-trace line carries this count, which is how
     * "the game was told about the key" gets tied to "a new frame came out". */
    NFS_MSG_FRAME();
    glthread::presentDone();
}

/* The swap interval by how the frames go: 1, a frame a refresh at most and in step with it, while the GPU keeps
 * up; 0 while it does not.  Behind, a frame waits in the swap for the GPU to give a buffer back, and then for
 * the next refresh as well -- a 20 ms frame shown at 30 a second on a 60 Hz panel instead of 50.  Android
 * shows whole buffers, so 0 does not tear.  Judged over two seconds at a time: 0 when the swap waited more
 * than half a refresh a frame and the frames came slower than the refresh, 1 again when the wait is under a
 * sixth of one.  A phone that holds its rate never leaves 1.  At 0 nothing in the swap holds a light scene to
 * the display's rate, so Unlimited's frames are held to it by the clock (paceFrame). */
void Renderer::followSwapWait(Uint64 now, Uint64 waited, bool inWindow)
{
    if (m_glSwapInterval < 0)
        return;
    bool follows = true;
#ifdef __ANDROID__
    /* Before Android 12 a frame queued with interval 0 takes the place of the one that waits, and the display takes a
     * frame whose drawing is not done and stands still for it: with the GPU behind, half the frames drawn were never
     * shown.  From 12 on the newest finished one is taken, and interval 0 only frees a queue that is short. */
    static const bool s_newest = SDL_GetAndroidSDKVersion() >= 31;
    follows = s_newest;
#endif
    if (!follows && m_windowAlways)
        return;
    if (!m_swapWindowStart)
    {
        m_swapWindowStart = now;
        m_swapWindowFrames = 0;
        m_swapWindowWait = 0;
        return;
    }
    ++m_swapWindowFrames;
    m_swapWindowWait += waited;
    const Uint64 span = now - m_swapWindowStart;
    if (span < 2 * SDL_NS_PER_SECOND)
        return;
    // SDL's own number is the rate as the surface was made, before the display took up the one asked for.
    float hz = s_displayHz.load(std::memory_order_relaxed);
    if (!(hz > 1.f))
    {
        hz = 60.f;
        if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(m_window->m_window)))
            if (mode->refresh_rate > 1.f)
                hz = mode->refresh_rate;
    }
    const double refresh = 1e9 / double(hz);
    const double period = double(span) / double(m_swapWindowFrames);
    const double wait = double(m_swapWindowWait) / double(m_swapWindowFrames);
    int interval = m_glSwapInterval;
    const bool behind = wait > refresh * 0.5 && period > refresh * 1.1;
    const bool freed = interval == 1 && behind && follows;
    // Not by an interval that is about to be another: 0 may do more for the window's frames than the copy does.
    if (!m_windowAlways && !freed)
        judgeDirect(now, period, behind, inWindow);
    if (freed)
        interval = 0;
    else if (interval == 0 && wait < refresh / 6.0)
        interval = 1;
    if (interval != m_glSwapInterval && SDL_GL_SetSwapInterval(interval))
    {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[GFX] swap interval %d: frames %.1f ms apart, %.1f ms of each in the swap (a refresh %.1f ms)",
                    interval, period / 1e6, wait / 1e6, refresh / 1e6);
        m_glSwapInterval = interval;
    }
    m_unsyncedRefreshNs.store(m_glSwapInterval == 0 ? Uint64(refresh) : 0, std::memory_order_relaxed);
    m_swapWindowStart = now;
    m_swapWindowFrames = 0;
    m_swapWindowWait = 0;
}

/* Whether the race's frames are drawn in the window or copied to it, where they need not be drawn in it
 * (m_windowAlways), by the two seconds just judged.  The copy is a pass over the whole screen, all of it written to
 * memory and read back: at a phone's 2400 x 1080 about half of what a frame moves.  But the picture's texture is one
 * buffer more between the GPU and the display: a GPU behind the display's rate draws ahead in it, where in the window it
 * may have to wait for a buffer to come back.  Which is more hangs on the phone and its driver, so it is tried: behind in the window, the frames are
 * copied for four seconds, and go on so only if they came closer together.  If not, the window has them again, and the
 * copy is not tried for a while, each time a longer one.  And copied frames that have come to keep up with the display
 * are given back to the window after as long, not at once: with a buffer too few they may keep up only copied, and
 * would go to and fro every few seconds. */
void Renderer::judgeDirect(Uint64 now, double period, bool behind, bool inWindow)
{
    switch (m_way)
    {
    case Way::Window:
        if (!behind || !inWindow || now < m_tryNext)
            return;
        m_windowPeriod = period;
        m_way = Way::Turning;
        break;
    case Way::Turning:
        m_way = Way::Trying;
        return;
    case Way::Trying:
        m_way = period < m_windowPeriod * 0.97 ? Way::Copy : Way::Window;
        m_tryNext = now + m_tryAfter;
        m_tryAfter = std::min<Uint64>(2 * m_tryAfter, 600 * SDL_NS_PER_SECOND);
        break;
    case Way::Copy:
        if (behind || m_glSwapInterval != 1 || now < m_tryNext)
            return;
        m_way = Way::Window;
        break;
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[GFX] the race is %s: frames %.1f ms apart, %.1f in the window",
                m_way == Way::Window ? "drawn in the window"
                : m_way == Way::Copy ? "copied to the window"
                                     : "copied, to see",
                period / 1e6, m_windowPeriod / 1e6);
}

void Renderer::setScreenKeyboardHeight(int pixels)
{
    SDL_SetAtomicInt(&s_screenKeyboardHeight, std::max(0, pixels));
}

void Renderer::setKeyboardLine(float fraction)
{
    SDL_SetAtomicInt(&s_keyboardLine, fraction < 0.f ? -1 : int(std::clamp(fraction, 0.f, 1.f) * 10000.f + 0.5f));
}

/* The one that showed a frame last, or else the newest alive.  With voodoo2a the THRASH screen is
 * the only renderer there is: the race's let go left the slot empty, the menus' screen after it
 * never takes it (its frames are THRASH swaps, not update()), and every frame of the attract demo
 * after a race or a replay went nowhere -- the menu's last picture stood still for the whole movie
 * (the Adreno 308 tablet, 0.85). */
Renderer* Renderer::active()
{
    if (Renderer* const shown = activeSlot()->load())
        return shown;
    LiveRenderers& live = liveRenderers();
    const std::lock_guard<std::mutex> guard(live.lock);
    return live.all.empty() ? nullptr : live.all.back();
}

void Renderer::presentMovieFrame(std::vector<nfs::u8> rgba, nfs::u32 w, nfs::u32 h,
                                 int x, int y, int dw, int dh)
{
    const nfs::u32 width = m_width, height = m_height;
    glthread::post(this, [this, w, h, x, y, dw, dh, width, height, rgba = std::move(rgba)]() {
        const rendertrace::CpuScope timed(rendertrace::Cpu::Frame2D);
        if (!m_frameRead || !m_frameDraw)
            return;
        if (!m_movieTexture)
            glGenTextures(1, &m_movieTexture);
        glBindTexture(GL_TEXTURE_2D, m_movieTexture);
        if (w != m_movieWidth || h != m_movieHeight)
        {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(w), GLsizei(h), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            m_movieWidth = w;
            m_movieHeight = h;
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GLsizei(w), GLsizei(h), GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        /* Into the picture's texture: black, and the frame scaled onto its
         * place by the GPU.  Both textures have their first row at the top,
         * which a framebuffer blit keeps. */
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_frameRead);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_movieTexture, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_frameDraw);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_texture, 0);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, GLsizei(width), GLsizei(height));
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        glBlitFramebuffer(0, 0, GLint(w), GLint(h), x, y, x + dw, y + dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    });
    present(true);
}

void Renderer::update()
{
    tick("update");
    activeSlot()->store(this);
    /* The arena's frame as it is now: the game writes the next one into the
     * same memory while the GL thread is still converting this one. */
    const nfs::u32 width = m_width, height = m_height;
    const bool deep = m_depth == 16;
    const nfs::u8* front = &m_application->getMemory<nfs::u8>(getFrontBuffer());
    std::vector<nfs::u8> frame(front, front + size_t(width) * height * (deep ? 2 : 1));
    std::array<nfs::u32, 256> palette;
    if (!deep)
        std::copy(m_colorPalette, m_colorPalette + 256, palette.begin());
    glthread::post(this, [this, width, height, deep, frame = std::move(frame), palette]() {
        const rendertrace::CpuScope timed(rendertrace::Cpu::Frame2D);
        if (!m_convertBuffer)
            return;
        if (deep)
        {
            /* The 16-bit arena frame goes to the GPU as it is, into a texture of
             * its own format, and the GPU copies it into the target, widening it
             * to eight bits a channel on the way.  Made by the first such frame:
             * the THRASH renderer, which draws the menus and the races, has none. */
            if (!m_frame565)
            {
                glGenTextures(1, &m_frame565);
                glBindTexture(GL_TEXTURE_2D, m_frame565);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB565, width, height, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
            glBindTexture(GL_TEXTURE_2D, m_frame565);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, frame.data());
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_frameRead);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_frame565, 0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_frameDraw);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_texture, 0);
            glDisable(GL_SCISSOR_TEST);
            glBlitFramebuffer(0, 0, GLint(width), GLint(height), 0, 0, GLint(width), GLint(height),
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            return;
        }
        glBindTexture(GL_TEXTURE_2D, m_texture);
        /* Storage and filtering are set up once in setVideoMode(): they are
         * texture object state, so re-sending them every frame is pure
         * overhead, and glTexImage2D would additionally reallocate the storage
         * each time. */
        nfs::u8* screenData = m_convertBuffer;
        /* Palette entries keep the layout the old GL_UNSIGNED_INT_8_8_8_8
         * upload implied -- first component in the most significant byte
         * -- so unpack them into R,G,B,A memory order and upload as
         * GL_UNSIGNED_BYTE, which is both endian-independent and available
         * in GLES.  The destination is a persistent buffer: this used to
         * malloc and free ~1.9 MB every single frame. */
        const nfs::u8* srcData = frame.data();
        for (nfs::u32 i = 0; i < width*height; ++i)
        {
            const nfs::u32 c = palette[srcData[i]];
            screenData[i*4 + 0] = nfs::u8(c >> 24);
            screenData[i*4 + 1] = nfs::u8(c >> 16);
            screenData[i*4 + 2] = nfs::u8(c >> 8);
            screenData[i*4 + 3] = nfs::u8(c);
        }
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height,
                        GL_RGBA, GL_UNSIGNED_BYTE, screenData);
    });
    present();
}

nfs::u32 Renderer::lock(nfs::u32 index)
{
    return index == 0 ? getFrontBuffer() : getBackBuffer();
}

void Renderer::unlock(nfs::u32 index)
{
    tick(index == 0 ? "unlock0" : "unlockN");
    if (index == 0)
    {
        /* This used to be SDL_GL_SetSwapInterval(0) -- presumably to push the
         * unlocked front buffer out without waiting for a refresh.  But the
         * interval is context-global and nothing ever restored it, so one
         * DirectDraw unlock left the whole process running without vsync for
         * good.  Pace this present like every other one instead. */
        ensureFramePacing();
        update();
    }
}

/* The frame rate mode the player chose (NFS_FPS_CAP): Normal, 64 -- a frame
 * for each of the race's 64 ticks a second, as the game drew, kept by the
 * clock (paceFrame) -- or Unlimited, 0: a frame for every refresh of the
 * display, vsync the only pace while the GPU keeps up and the clock while the
 * swap goes without it (the race draws the ones between two ticks in between,
 * port::frames).  On Android 11 and later the activity asks the display for 64
 * or for its fastest refresh (NFS3Activity).
 *
 * vsync stays at one refresh: Android's Surface allows no swap interval above
 * one.  Only once: from then on the interval is followSwapWait's, and every new
 * surface is given it (setCurrent). */
void Renderer::ensureFramePacing()
{
    if (m_swapInterval != 0)
        return;
    glthread::post(this, [this]() {
        SDL_GL_SetSwapInterval(1);
        m_glSwapInterval = 1;
        m_swapWindowStart = 0;
    });
    m_swapInterval = 1;
    const char* capEnv = SDL_getenv("NFS_FPS_CAP");
    const int cap = capEnv ? SDL_atoi(capEnv) : 64;
    /* 0: no cap, the display's own refresh the only pace. */
    m_frameNs = cap > 0 ? SDL_NS_PER_SECOND / Uint64(cap) : 0;
    // With the display's rate: setDisplayRate's first line can come before the log's file is open.
    const double hz = double(s_displayHz.load(std::memory_order_relaxed));
    if (cap > 0)
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "frame pacing: vsync, %d frames a second by the clock, display %.1f Hz", cap, hz);
    else
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "frame pacing: vsync, no cap, display %.1f Hz", hz);
}

#ifdef __ANDROID__
namespace
{

/* How long each frame's work took, told to Android (ADPF, the performance hint
 * API: Android 13, libandroid.so) against how long a frame may take.  The phone
 * runs the game thread on a big core it holds at half its clock; told a frame
 * went over, it raises that core's clock for the thread, and told they come in
 * early, lowers it -- instead of guessing from load.  Every thread a frame is made
 * on is in it (drawthreads): the session is made again when another joins them.
 * Looked up at run time: the app starts on Android 8, where none of it exists and
 * nothing happens. */
class PerformanceHint
{
public:
    void report(Uint64 targetNs, Uint64 workNs)
    {
        if (!m_tried || (m_session && m_threads != drawthreads::count()))
            start(targetNs);
        if (!m_session)
            return;
        if (targetNs != m_target && m_update)
        {
            m_update(m_session, int64_t(targetNs));
            m_target = targetNs;
        }
        if (workNs > 0)
            m_report(m_session, int64_t(workNs));
    }

private:
    typedef void* (*GetManager)();
    typedef void* (*CreateSession)(void*, const int32_t*, size_t, int64_t);
    typedef int (*ReportWork)(void*, int64_t);
    typedef int (*UpdateTarget)(void*, int64_t);
    typedef void (*CloseSession)(void*);

    void start(Uint64 targetNs)
    {
        m_tried = true;
        if (m_session && m_close)
            m_close(m_session);
        m_session = nullptr;
        void* library = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        GetManager getManager = library ? GetManager(dlsym(library, "APerformanceHint_getManager")) : nullptr;
        CreateSession create = library ? CreateSession(dlsym(library, "APerformanceHint_createSession")) : nullptr;
        m_report = library ? ReportWork(dlsym(library, "APerformanceHint_reportActualWorkDuration")) : nullptr;
        m_update = library ? UpdateTarget(dlsym(library, "APerformanceHint_updateTargetWorkDuration")) : nullptr;
        m_close = library ? CloseSession(dlsym(library, "APerformanceHint_closeSession")) : nullptr;
        void* manager = getManager ? getManager() : nullptr;
        const std::vector<int32_t> threads = drawthreads::ids();
        m_threads = unsigned(threads.size());
        if (manager && create && m_report)
            m_session = create(manager, threads.data(), threads.size(), int64_t(targetNs));
        m_target = targetNs;
        /* Which step it stopped at: no API before Android 13, no manager, or a
         * device whose power HAL takes no hint sessions (an S20+ on Android 13). */
        const char* state = m_session ? "on"
                          : !create ? "not in this Android"
                          : !manager ? "no manager"
                          : "not supported by this device";
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[PERF] performance hint %s (frame %.1f ms, %u threads)",
                    state, double(targetNs) / 1e6, m_threads);
    }

    bool m_tried = false;
    void* m_session = nullptr;
    ReportWork m_report = nullptr;
    UpdateTarget m_update = nullptr;
    CloseSession m_close = nullptr;
    Uint64 m_target = 0;
    unsigned m_threads = 0;  // how many the session was made for
};

PerformanceHint s_performanceHint;

}
#endif

void Renderer::paceFrame()
{
    static thread_local bool s_joined = false;
    if (!s_joined)
    {
        s_joined = true;
        drawthreads::join();
    }
    const Uint64 now = SDL_GetTicksNS();
    // The [FRAMES] line's sums: the frames' work, and how long they waited for their time.
    static Uint64 s_workNs = 0;
    static Uint64 s_waitedNs = 0;
    /* The work since the last frame went out, less the waiting in present().  The log's is also less the wait for
     * the race's next tick; the hint's is not, and in Normal on a display of over 64 Hz Android so keeps the cores'
     * clocks up. */
    if (m_frameStartNs && now > m_frameStartNs)
    {
        const Uint64 spent = now - m_frameStartNs;
        const Uint64 work = spent > m_presentNs ? spent - m_presentNs : 0;
        s_workNs += work > s_idleNs ? work - s_idleNs : 0;
#ifdef __ANDROID__
        s_performanceHint.report(framePeriod(), std::max(work, Uint64(glthread::frameWork())));
#endif
    }
    m_presentNs = 0;
    s_idleNs = 0;
    // Unlimited has a period only while the swap goes without the display: a frame more than it shows is lost work.
    const Uint64 period = m_frameNs ? m_frameNs : m_unsyncedRefreshNs.load(std::memory_order_relaxed);
    if (period)
    {
        /* The first frame, or one that came a whole period late or more: count
         * from now, rather than rush the frames after it to catch up. */
        if (!m_nextFrameNs || now >= m_nextFrameNs + period)
            m_nextFrameNs = now;
        else if (now < m_nextFrameNs)
        {
            s_waitedNs += m_nextFrameNs - now;
            SDL_DelayNS(m_nextFrameNs - now);
        }
        m_nextFrameNs += period;
    }
    m_frameStartNs = SDL_GetTicksNS();

    // Now and then, for the logcat: the frames a second (every frame, the menus' and the THRASH driver's) and how
    // long each stood ready before its time came, 0 while the display paces them; with trace_render also a frame's
    // work on this thread, and its CPU time.
    static Uint64 s_countedFrom = 0;
    static Uint64 s_cpuFrom = 0, s_queuedFrom = 0;
    static unsigned s_frames = 0;
    const Uint64 ticks = SDL_GetTicks();
    ++s_frames;
    if (s_countedFrom == 0)
    {
        s_countedFrom = ticks;
        s_cpuFrom = rendertrace::threadCpuNs();
        s_queuedFrom = rendertrace::threadQueuedNs();
    }
    else if (ticks - s_countedFrom >= 3000)
    {
        char own[120] = "";
        if (rendertrace::on())
        {
            const Uint64 cpu = rendertrace::threadCpuNs(), queued = rendertrace::threadQueuedNs();
            SDL_snprintf(own, sizeof own, "; a frame: game thread %.2f ms (CPU %.2f, no core free %.2f)",
                         double(s_workNs) / 1e6 / double(s_frames),
                         double(cpu - s_cpuFrom) / 1e6 / double(s_frames),
                         double(queued - s_queuedFrom) / 1e6 / double(s_frames));
            s_cpuFrom = cpu;
            s_queuedFrom = queued;
        }
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[FRAMES] %.1f a second, %.1f ms of each waited for the clock%s",
                    double(s_frames) * 1000.0 / double(ticks - s_countedFrom),
                    double(s_waitedNs) / 1e6 / double(s_frames), own);
        s_countedFrom = ticks;
        s_workNs = 0;
        s_waitedNs = 0;
        s_frames = 0;
    }
}

Uint64 Renderer::framePeriod() const
{
    const float hz = s_displayHz.load(std::memory_order_relaxed);
    return m_frameNs ? m_frameNs : Uint64(double(SDL_NS_PER_SECOND) / double(hz > 1.f ? hz : 60.f));
}

void Renderer::swap()
{
    tick("swap");
    ensureFramePacing();

    m_currentBuffer = 1 - m_currentBuffer;
    paceFrame();
    update();
}

}
