#ifndef LIB_RENDERER_H_
#define LIB_RENDERER_H_

#include <lib/app.h>
#include <lib/memmap.h>
#include <atomic>
#include <cmath>
#include <vector>

struct SDL_Renderer;
struct SDL_Texture;

namespace nfs
{

class Window;
class ThrashRenderer;

/* What the final blit does to the finished frame, as its shader takes them:
 * gamma and contrast 1 and brightness 0 leave the picture as it was drawn. */
struct DisplayAdjustment
{
    float gamma;
    float brightness;
    float contrast;
};
DisplayAdjustment displayAdjustment();
void setDisplayAdjustment(const DisplayAdjustment& adjustment);

/* The rate the display runs at now, in Hz, whenever Android has a new one (NFS3Activity's display listener, on
 * the UI thread): what the swap interval, the performance hint and the frames between ticks (port::frames) go by.
 * 0 until it is told. */
void setDisplayRate(float hz);
float displayRate();

class Renderer
{

    friend class ThrashRenderer;
public:
    Renderer(App* application, Window* window);
    ~Renderer();

    nfs::u32 lock(nfs::u32 index);
    void unlock(nfs::u32 index);

    void swap();
    /* How long a frame may take, in nanoseconds: the pace's own period, or with no cap the display's. */
    Uint64 framePeriod() const;
    // How long the last frame's present kept the game thread waiting for the GL thread, in nanoseconds.
    Uint64 presentWait() const { return m_presentNs; }
    // The race's loop slept so long for its next tick, having nothing to do: none of it a frame's work (paceFrame).
    static void idled(Uint64 ns) { s_idleNs += ns; }
    void setVideoMode(nfs::u32 w, nfs::u32 h, nfs::u32 bpp);
    void updatePalette(nfs::u32 colorCount, const nfs::u32* colors);
    nfs::u32 getVideoMemorySize() const { return m_videoMemory->getBlockSize(); }

    nfs::u32 getWidth() const     { return m_width; }
    nfs::u32 getHeight() const    { return m_height; }

    /* The on-screen rectangle the game's framebuffer is letterboxed into --
     * recomputed by present() only when the window's pixel size actually
     * changes (see m_lastWindowW/H).  It may reach a few pixels past the
     * window's edges (presentFrame).  Touch input needs exactly this rect to
     * map a tap's window coordinates back into game framebuffer coordinates,
     * so it is exposed here rather than kept private to present().
     *
     * Counted from the top of the window, the way a finger is reported, and
     * not from the bottom, the way OpenGL wants its viewport.  The two agree
     * while the letterbox is even, which is why they went unremarked -- until
     * the keyboard raised the picture and the finger, mapped through a
     * rectangle that had moved the other way, pressed twice as far above
     * itself as the picture had risen. */
    /* Worked out on the GL thread and read from the input threads, so under a
     * lock of its own: a rectangle read half before and half after a resize
     * would send a tap somewhere neither rectangle has it. */
    void getViewportRect(int& x, int& y, int& w, int& h) const
    {
        SDL_LockSpinlock(&m_viewportLock);
        x = m_vpX; y = m_lastWindowH - (m_vpY + m_keyboardShift + m_vpH); w = m_vpW; h = m_vpH;
        SDL_UnlockSpinlock(&m_viewportLock);
    }

    /* A frame of a movie, RGBA w x h, shown at (x, y) as dw x dh of the
     * game's picture (scaled by the GPU, filtered), the rest of it black.
     * The MAD player's software output skips the 16-bit surface for this
     * (native_movie.cpp). */
    void presentMovieFrame(std::vector<nfs::u8> rgba, nfs::u32 w, nfs::u32 h,
                           int x, int y, int dw, int dh);

    /* The renderer that last showed the game's DirectDraw picture: the one a
     * movie is shown through. */
    static Renderer* active();

    /* The phone's on-screen keyboard's height in window pixels, as Android has
     * it (NFS3Activity.watchKeyboardHeight); 0 while it is down. */
    static void setScreenKeyboardHeight(int pixels);
    /* The line the keyboard must stop under while it is up: its bottom, as a
     * fraction of the picture's height from the top -- the picture then rises
     * just far enough for the line to sit over the keyboard.  Below 0 for none:
     * a fixed raise (renderer.cpp, s_keyboardShiftFraction). */
    static void setKeyboardLine(float fraction);

    /* This renderer's context current on the calling thread, and let go of --
     * glthread's business, and the constructor's.  On the window: false when
     * the window has no surface to draw to.  Off it (setCurrentAway): on a
     * surface nobody sees, for the time there is no window. */
    bool setCurrent();
    void setCurrentAway();
    void clearCurrent();

private: // friend class ThrashRenderer
    void present(bool movie = false);
    /* present()'s GL work: the letterboxed blit of the frame, unless it was drawn in the window, and the swap. */
    void presentFrame(nfs::u32 width, nfs::u32 height);
    /* Whether a frame is to be drawn straight to the window: the window there to draw to, the picture as large as it,
     * pixel for pixel, and shown as it was drawn, so that it looks as the blit would have it; and not found slower so
     * than copied (judgeDirect).  `x`, `y`: where in the window it begins, 0 or less. */
    bool windowTakesPicture(int& x, int& y) const;
    // The frame rate's plate over the frame just blitted, the blit's program and quad still bound (NFS_SHOW_FPS).
    void drawFps(int windowWidth, int windowHeight);
    void followSwapWait(Uint64 now, Uint64 waited, bool inWindow);
    void judgeDirect(Uint64 now, double period, bool behind, bool inWindow);
    /* Sets vsync and works out the frame period from NFS_FPS_CAP, once.  Every
     * path that presents goes through here rather than calling
     * SDL_GL_SetSwapInterval itself. */
    void ensureFramePacing();
    /* Holds a new frame back until its time comes: one frame period after the
     * last one's.  Called by the two paths that swap -- the Glide swap and the
     * DirectDraw flip -- with the arena lock let go. */
    void paceFrame();

private:
    void update();
    /* Builds the shader, VAO and VBO that blit m_texture to the window.  The
     * old path used glBegin/glVertex3f and the fixed-function matrix stack,
     * none of which exists in GLES. */
    void initBlit();
    nfs::u32 getFrontBuffer() const;
    nfs::u32 getBackBuffer() const;

private:
    App* m_application;
    Window*         m_window;
    void*           m_renderer;
    unsigned int    m_texture;
    /* The GL thread's: where the frame about to be shown is, as the THRASH renderer tells it (its swap).  In m_texture,
     * to be blitted, as all others are; in the window already; or shown before, with nothing drawn since: m_texture
     * has only an older one. */
    enum class FrameIn { Texture, Window, Shown };
    FrameIn         m_frameIn = FrameIn::Texture;
    /* The window's depth buffer's bits; whether the window was taken anew since a frame last began in it; whether that
     * frame's depth is to be given up; and how long its first commands took, the driver's wait for a buffer. */
    int             m_windowDepthBits = 0;
    // An Adreno 3xx, which has no time to spare for the copy: never tried (ThrashRenderer::initGl).
    bool            m_windowAlways = false;
    bool            m_windowNew = true;
    bool            m_windowDepthDone = false;
    Uint64          m_windowWaitNs = 0;
    /* judgeDirect's: the race's frames drawn in the window; copied to it to see whether they come faster so, for the
     * first two seconds and the next, which count; or copied because they did.  How far apart they were in the window,
     * when the other way may be tried again, and how long after the next time. */
    enum class Way { Window, Turning, Trying, Copy };
    Way             m_way = Way::Window;
    double          m_windowPeriod = 0.0;
    Uint64          m_tryNext = 0;
    Uint64          m_tryAfter = 30 * SDL_NS_PER_SECOND;
    unsigned int    m_blitProgram;
    // The blit's that looks the sliders' curve up, and the curve's texture (texture unit 1).
    unsigned int    m_adjustProgram;
    unsigned int    m_blitCurveTexture;
    // The sliders the curve's texture was made for; NaN at first, which equals nothing.
    DisplayAdjustment m_curveOf{NAN, NAN, NAN};
    unsigned int    m_blitVertexArray;
    unsigned int    m_blitVertexBuffer;
    // The frame rate's plate (drawFps), made when first shown, and the number on it.
    unsigned int    m_fpsTexture = 0;
    int             m_fpsDrawn = -1;
    MemMap*         m_videoMemory;
    nfs::u32      m_currentBuffer;
    nfs::u32      m_width;
    nfs::u32      m_height;
    nfs::u32      m_depth;
    /* 0 until ensureFramePacing() has set vsync; 1 after. */
    int             m_swapInterval;
    // The GL thread's: the swap interval in force (-1 before frame pacing set one), and the window it is
    // judged over (followSwapWait).
    int             m_glSwapInterval = -1;
    Uint64          m_swapWindowStart = 0;
    unsigned        m_swapWindowFrames = 0;
    Uint64          m_swapWindowWait = 0;
    // The display's refresh in nanoseconds while the interval is 0, else 0: set there, read by paceFrame.
    std::atomic<Uint64> m_unsyncedRefreshNs{0};
    /* The frame period NFS_FPS_CAP asks for, in nanoseconds, 0 for none; and
     * when the next frame is due. */
    Uint64          m_frameNs;
    Uint64          m_nextFrameNs;
    /* For the performance hint (paceFrame): when this frame's work began --
     * the end of the last wait for its time -- and how much of it since went
     * waiting on the GPU and the display in present(). */
    Uint64          m_frameStartNs;
    Uint64          m_presentNs;
    static inline Uint64 s_idleNs = 0;  // and waiting for the race's next tick (idled); the game thread's
    /* Destination of the conversion to RGBA of a DirectDraw frame, sized in
     * setVideoMode().  The GL side's own: the conversion runs there, on the
     * copy of the arena's frame update() hands it. */
    nfs::u8*      m_convertBuffer;
    /* The 16-bit arena frame as an RGB565 texture, and the framebuffers that
     * copy it into m_texture on the GPU (update()). */
    unsigned int    m_frame565;
    unsigned int    m_frameRead;
    unsigned int    m_frameDraw;
    /* A movie frame, and its size (presentMovieFrame). */
    unsigned int    m_movieTexture = 0;
    nfs::u32      m_movieWidth = 0;
    nfs::u32      m_movieHeight = 0;
    nfs::u32      m_colorPalette[256];
    /* Letterbox viewport, recomputed in present() only when the window's
     * pixel size changes -- see getViewportRect(). m_lastWindowW/H start at
     * -1 so the first present() always computes it. */
    int             m_lastWindowW;
    int             m_lastWindowH;
    int             m_vpX, m_vpY, m_vpW, m_vpH;
    /* Pixels the picture is raised by while the on-screen keyboard is up, so
     * the game's own text field clears it.  Kept apart from m_vpY because that
     * one is cached until the window resizes, and a shift folded into it would
     * outlive the keyboard. */
    int             m_keyboardShift;
    mutable SDL_SpinLock m_viewportLock = 0;
};

}

#endif
