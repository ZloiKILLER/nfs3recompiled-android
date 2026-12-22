#ifndef NFS3HP_PORT_LOG_WATCH_H
#define NFS3HP_PORT_LOG_WATCH_H

#include <lib/glthread.h>

#include <cstdint>

namespace nfs3hp
{

/* Debug mode's watch over the frames: told every half second how far the drawing has come (glthread::state),
 * it finds out once that none has come with nothing to account for it: for three seconds with the GL thread
 * stuck, for five with the game giving it nothing to do.  It counts the times it was told and not a clock, so
 * a phone that stops the whole process for a while makes no freeze of it.
 * No thread and no lock in here (port_log_file.cpp has them): a test runs it on its own. */
class FrameWatch
{
public:
    static constexpr unsigned kEachMs = 500;
    static constexpr int kTimes = 6;
    static constexpr int kStillTimes = 10;  // the title picture stands three seconds, and the menus load after it

    // What the game has on the screen, as the frames go.
    enum class Stage
    {
        menus,
        race,
        loadingScreen,
    };

    enum class Finding
    {
        none,
        drawing,  // the GL thread has work and does not get on with it, whatever the game is at
        game,     // the GL thread has none: the game's thread asks for nothing
        lock,     // the queue's lock is never let go
    };

    /* `drawing` null when its lock was taken.  `excused`: the game may stand for a reason the drawing does not
     * know -- a message box or another window in front, a wait for the network. */
    Finding tell(const nfs::glthread::State* drawing, Stage stage, bool excused)
    {
        if (!drawing)
            return found(++m_locked >= kTimes, Finding::lock);
        m_locked = 0;
        const bool newFrame = drawing->framesDone != m_frames;
        const bool gotOn = drawing->jobsDone != m_jobs;
        m_frames = drawing->framesDone;
        m_jobs = drawing->jobsDone;
        if (newFrame || drawing->away)
        {
            m_stage = stage;
            m_stuck = m_still = 0;
            m_said = false;
            return Finding::none;
        }
        const bool work = drawing->busy || drawing->queued != 0 || drawing->presents > 0 || drawing->releasing
                       || drawing->creating;
        m_stuck = work && !gotOn ? m_stuck + 1 : 0;
        // Loading: its screen is up, a race has been set up or taken down since the last frame, or textures go in.
        const bool loading = stage != m_stage || stage == Stage::loadingScreen || gotOn;
        const bool started = m_frames != 0;
        m_still = started && !loading && !drawing->movie && !excused ? m_still + 1 : 0;
        if (m_stuck >= kTimes)
            return found(true, Finding::drawing);
        return found(m_still >= kStillTimes && !work, Finding::game);
    }

private:
    // Once for each stop: the next frame makes ready for another.
    Finding found(bool now, Finding what)
    {
        if (!now || m_said)
            return Finding::none;
        m_said = true;
        return what;
    }

    std::uint64_t m_frames = 0, m_jobs = 0;  // as last told
    Stage m_stage = Stage::menus;            // at the last frame
    int m_stuck = 0, m_still = 0, m_locked = 0;  // times in a row
    bool m_said = false;
};

}  // namespace nfs3hp

#endif
