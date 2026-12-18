#ifndef LIB_RENDERTRACE_H_
#define LIB_RENDERTRACE_H_

#include <SDL3/SDL.h>
#include <cstdint>

/* NFS_RENDER_TRACE (the Advanced screen's trace_render): what a frame costs the
 * GL thread and the GPU, in a [RENDER] line every three seconds -- the scene
 * (the THRASH renderer's clears and draws), the present (the blit to the
 * window), the wait in the swap, the texture uploads, and the passes, clears and
 * draws a frame takes.  The GPU's own times come from timer queries
 * (GL_EXT_disjoint_timer_query) where the driver has them.  Off, every call is
 * one test of a flag.  Everything here runs on the GL thread. */
namespace nfs
{
namespace rendertrace
{

bool on();

enum class Span
{
    Scene,    // the first clear or draw of a frame to the THRASH swap
    Present,  // the blit to the window, up to the swap
};

// The GPU's time over a span, where the driver can say.
void begin(Span span);
void end(Span span);

// The GL thread's own time, added up by kind.
enum class Cpu
{
    Scene,
    Present,
    SwapWait,
    Upload,
    Frame2D,
};
void addCpu(Cpu kind, std::uint64_t ns);

/* The GL thread's time from here to the end of the scope, added to `kind`. */
class CpuScope
{
public:
    explicit CpuScope(Cpu kind) : m_kind(kind), m_start(on() ? SDL_GetTicksNS() : 0) {}
    ~CpuScope()
    {
        if (m_start)
            addCpu(m_kind, SDL_GetTicksNS() - m_start);
    }

private:
    Cpu m_kind;
    std::uint64_t m_start;
};

void pass();                       // a drawPending: one more go at the off-screen target
void clear(bool whole);
void draws(std::uint32_t count);
void upload(std::uint32_t bytes);  // a texture of the game's
// A draw's triangles: all of them, and those drawn as solid -- opaque, without blending (ThrashRenderer).
void triangles(std::uint32_t all, std::uint32_t solid);
void frameDone();                  // after the swap: the frame counted, the line written now and then

}  // namespace rendertrace
}  // namespace nfs

#endif /* !LIB_RENDERTRACE_H_ */
