#ifndef NFS3HP_PORT_FRAMES_H
#define NFS3HP_PORT_FRAMES_H

#include <lib/app.h>

/* The frame rate modes (the launcher's Display screen, NFS_FPS_CAP):
 *
 * Normal (64): the game as it was -- the race runs in ticks of 1/64 s (the cars' physics on every second
 * one) and draws a frame after the ticks a pass of its loop runs (frontend::racemain::runRaceLoop), none on a
 * pass that runs none; the renderer holds the frames to 64 a second (Renderer::paceFrame).
 *
 * Unlimited (0): a frame for every refresh of the display.  The race's ticks stay exactly as they are; a
 * frame drawn between two of them shows the cars and the cameras between the last two ticks' places and
 * orientations, by how far the time has gone from the last tick to the next.  Those are put into the
 * game's records for the drawing only and the ticks' own put back at once after it, so what the race
 * computes never sees them: the physics, the replays and a network race are the same in both modes.  The
 * picture runs a tick behind the race (1/64 s) for it. */
namespace nfs3hp
{
namespace port
{
namespace frames
{

// Whether the player chose Unlimited.
bool unlimited();

// After a tick of the race (or a pass of a slowed replay that moves only the cameras): the cars' and the
// cameras' places and orientations kept, the newest two.
void ticked(nfs::App* app);

// The race started, restarted, paused or left: nothing to draw between until two ticks are kept again.
void forget();

// Whether the race draws on a pass of its loop that runs no tick: in Unlimited, once two ticks are kept.
bool drawsBetweenTicks();

/* For one frame of the race: the cars and the cameras between the last two ticks put into their records
 * while it lives (Unlimited, two ticks kept, the race not paused), the last tick's put back when it ends. */
class Between
{
public:
    Between(nfs::App* app, bool paused);
    ~Between();
    Between(const Between&) = delete;
    Between& operator=(const Between&) = delete;

private:
    nfs::App* m_app;
    bool m_active = false;
};

}  // namespace frames
}  // namespace port
}  // namespace nfs3hp

#endif
