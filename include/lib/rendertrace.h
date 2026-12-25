#ifndef LIB_RENDERTRACE_H_
#define LIB_RENDERTRACE_H_

#include <SDL3/SDL.h>
#include <cstdint>

/* NFS_RENDER_TRACE (the Advanced screen's trace_render): what a frame costs the
 * GL thread and the GPU, in a [RENDER] line every three seconds -- the scene
 * (the THRASH renderer's clears and draws), the present (the blit to the
 * window), the wait in the swap, the texture uploads, the wait for the
 * finisher's thread, and the passes, clears and draws a frame takes.  The GPU's
 * own times come from timer queries (GL_EXT_disjoint_timer_query) where the
 * driver has them, in one frame of eleven: asked in every one, an Adreno 308
 * seems to finish each frame first; the line has both kinds of frame, by the
 * clock.  Without them the thread's CPU time beside the scene's tells
 * its work from its waits for the GPU, which some drivers (Adreno 3xx, 5xx) make
 * inside the scene.  Off, every call is one test of a flag.  Everything here
 * runs on the GL thread, but for on, threadCpuNs and contextGone. */
namespace nfs
{
namespace rendertrace
{

bool on();

// The CPU time the calling thread has had, in nanoseconds; 0 where the system does not say.
std::uint64_t threadCpuNs();

/* `context` is about to be destroyed, the GL thread done with it: its queries go with it.  Its address alone
 * does not tell the next one from it, which often gets the same. */
void contextGone(SDL_GLContext context);

enum class Span
{
    Scene,    // the first clear or draw of a frame to the THRASH swap
    Present,  // the blit to the window, up to the swap
};

// The GPU's time over a span, where the driver can say.
void begin(Span span);
void end(Span span);

// The GL thread's own time, added up by kind: by the clock, waits inside it and all.
enum class Cpu
{
    Scene,
    Present,
    SwapWait,
    Upload,
    Frame2D,
    FinishWait,  // for the finisher's thread, before a draw it has not finished (ThrashRenderer)
};
constexpr int kCpuKinds = 6;
// `onCpu` how much of it the thread was running, where the caller knows (CpuScope).
void addCpu(Cpu kind, std::uint64_t ns, std::uint64_t onCpu = 0);

/* The GL thread's time from here to the end of the scope, added to `kind`. */
class CpuScope
{
public:
    explicit CpuScope(Cpu kind)
        : m_kind(kind), m_start(on() ? SDL_GetTicksNS() : 0), m_cpuStart(m_start ? threadCpuNs() : 0) {}
    ~CpuScope()
    {
        if (!m_start)
            return;
        const std::uint64_t onCpu = threadCpuNs() - m_cpuStart;
        addCpu(m_kind, SDL_GetTicksNS() - m_start, onCpu);
    }

private:
    Cpu m_kind;
    std::uint64_t m_start;
    std::uint64_t m_cpuStart;
};

void pass();                       // a drawPending: one more go at the off-screen target
void clear(bool whole);
void draws(std::uint32_t count);
void upload(std::uint32_t bytes);  // a texture of the game's
// A draw's triangles: all of them, and those drawn as solid -- opaque, without blending (ThrashRenderer).
void triangles(std::uint32_t all, std::uint32_t solid);
/* Why a draw is a draw of its own, not part of the one before: each state it changes (ThrashRenderer's
 * Batch), or kCutPass for the first draw of a pass. */
enum Cut : std::uint32_t
{
    kCutPass = 1u << 0,
    kCutPage = 1u << 1,     // another page of textures
    kCutFormat = 1u << 2,   // another level count or format on the same page id
    kCutWrap = 1u << 3,
    kCutDepth = 1u << 4,    // test, test always, or write
    kCutBlend = 1u << 5,
    kCutSolid = 1u << 6,
    kCutCull = 1u << 7,
    kCutChroma = 1u << 8,
    kCutScissor = 1u << 9,
    kCutGamma = 1u << 10,
    kCutFull = 1u << 11,    // of kCutPage's, those to a page of the same shape: the textures did not fit on one
};
constexpr int kCutKinds = 12;
void cut(std::uint32_t reasons);
/* A draw, in the order drawn: `opaque` one drawn as solid, which the game's near buckets hold nearly all of,
 * `page` its page of textures.  Counts the opaque ones, and those whose page an earlier one had with nothing
 * but opaque draws between: at most so many would go if the near buckets went by page. */
void opaqueDraw(bool opaque, std::uint32_t page);
void frameDone();                  // after the swap: the frame counted, the line written now and then

}  // namespace rendertrace
}  // namespace nfs

#endif /* !LIB_RENDERTRACE_H_ */
