#ifndef NFS3HP_PORT_FRAMES_H
#define NFS3HP_PORT_FRAMES_H

#include <lib/app.h>

/* The frame rate modes (the launcher's Display screen, NFS_FPS_CAP):
 *
 * Normal (64): the game as it was -- the race runs in ticks of 1/64 s (the cars' physics on every second
 * one) and draws a frame after the ticks a pass of its loop runs (frontend::racemain::runRaceLoop), none on a
 * pass that runs none; the renderer holds the frames to 64 a second (Renderer::paceFrame).  A display of 60 Hz
 * cannot show that many: four times a second a pass ran two ticks, and the picture jumped twice as far there.  So on
 * a display slower than the ticks the frames are drawn between them as in Unlimited.
 *
 * Unlimited (0): a frame for every refresh of the display.  The race's ticks stay exactly as they are; a
 * frame drawn between two of them shows the cars and the cameras between the last two ticks' places and
 * orientations, by how far the time has gone from the last tick to the next.  Those are put into the
 * game's records for the drawing only and the ticks' own put back at once after it, so what the race
 * computes never sees them: the physics, the replays and a network race are the same in both modes.  The
 * picture runs a tick behind the race (1/64 s) for it.
 *
 * How far the time has gone is counted from when the tick was due, a 64th of a second after the one before,
 * not from when it ran: a pass finds a tick up to a refresh late, and the tick's own work takes its time.
 * The ghost, the particles and the track's objects that move along a path (a knocked over sign, say), which are
 * not among those records, are drawn ticksBehind() before their newest place, and the streaks of sparks and rain get their length by stepsDrawn(); the rain's and the
 * snow's own fall stays at the ticks' places. */
namespace nfs3hp
{
namespace port
{
namespace frames
{

// A pass of the race's loop begins: the time its frame is drawn for.
void passBegins();

// After a step of the race, a tick (or a half frame of a slowed replay that moves only the cameras, `ticks`
// 0): the cars' and the cameras' places and orientations kept, the newest two.
void ticked(nfs::App* app, int ticks = 1);

// The race started, restarted, paused or left: nothing to draw between until two ticks are kept again.
void forget();

// Whether the race draws on a pass of its loop that runs no tick: in Unlimited, and in Normal on a display slower than
// the ticks, once two ticks are kept; not where a key has just taken another camera, which the next tick moves to its car.
bool drawsBetweenTicks(nfs::App* app);

// Whether the frame being drawn stands between two steps: a Between lives and is in use.
bool drawing();

// How many ticks of the race (0 to 1) the frame being drawn stands behind the newest; 0 when not drawing().
float ticksBehind();

// While drawing(): the time the frame stands at, in steps of the race; it never starts anew.
double stepsDrawn();

/* For one frame of the race: the cars and the cameras between the last two ticks put into their records
 * while it lives (drawsBetweenTicks, the race not paused), the last tick's put back when it ends. */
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
