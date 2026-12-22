#ifndef LIB_TIMER_H_
#define LIB_TIMER_H_

#include <lib/app.h>
#include <SDL3/SDL.h>

namespace nfs
{

nfs::u32 gameClockMs();

/* The game's time stops while the app is in the background: the clock it reads
 * (gameClockMs) stands still, and its timers wait to fire until the app is
 * back.  Otherwise the timer went on counting the game's ticks while the game
 * itself was stopped, and the game made up for all of them on its return --
 * a race went on without the player.  Called with true on the way to the
 * background, false on the way back. */
void suspendTime(bool suspended);

/* Whether it stands still: a loop that waits for the game's clock has nothing
 * to wait for until the app is back, and sleeps longer at a time. */
bool timeSuspended();

/* A one-shot timer.  Once its callback has returned, `finished` is called with
 * `handle`, on SDL's timer thread and without the context, for the owner to let
 * the timer go; the callback may have been stopped, and the Timer deleted, by
 * then, so nothing of it is read after the callback. */
class Timer
{
public:
    using Finished = void (*)(nfs::u32 handle);

    Timer(nfs::u32 delay, App* app, EntryFunction callback, nfs::u32 param, Finished finished, nfs::u32 handle);
    ~Timer();

    void cancel();
private:
    static Uint32 timerCallback(void* data, SDL_TimerID timerID, Uint32 interval);

private:
    App* m_app;
    EntryFunction   m_callback;
    nfs::u32      m_parameter;
    Finished        m_finished;
    nfs::u32      m_handle;
    SDL_TimerID     m_id;
};

}

#endif

