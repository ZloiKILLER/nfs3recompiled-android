#ifndef LIB_FPSCOUNTER_H_
#define LIB_FPSCOUNTER_H_

#include <cstdint>

/* The frame rate on the screen (NFS_SHOW_FPS, the Advanced screen's Show FPS):
 * the count of the frames that went out, and the plate the number stands on.
 * Neither knows of GL: the renderer counts after its swap and draws the plate
 * over the finished frame (Renderer::presentFrame). */
namespace nfs
{

/* The frames of the last second, once a second.  A frame costs an addition and
 * a comparison. */
class FpsCounter
{
public:
    // A frame went out at `now`, in nanoseconds; true when the number to show is another one.
    bool frame(std::uint64_t now);
    // The time to the next frame is not the game's (the window was away): the second begins again with it.
    void restart() { m_frames = -1; }
    // The number to show, -1 before the first second is over.
    int shown() const { return m_shown; }

private:
    std::uint64_t m_from = 0;
    int m_frames = -1;  // since m_from; -1: the next frame begins the second
    int m_shown = -1;
};

// Three digits of 5 x 7 with a pixel between them; a dark one above and below, two at the sides.
constexpr int kFpsPlateWidth = 21;
constexpr int kFpsPlateHeight = 9;
constexpr int kFpsPlateBytes = kFpsPlateWidth * kFpsPlateHeight * 4;

// The plate with `fps` (0 to 999) in its middle: RGBA, opaque, the top row first.
void drawFpsPlate(int fps, std::uint8_t (&rgba)[kFpsPlateBytes]);

}

#endif /* !LIB_FPSCOUNTER_H_ */
