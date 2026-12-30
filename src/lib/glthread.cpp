#include <lib/drawthreads.h>
#include <lib/glthread.h>
#include <lib/renderer.h>
#include <SDL3/SDL.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace nfs
{
namespace glthread
{

namespace
{

struct Job
{
    Renderer*             renderer;
    std::function<void()> work;
};

/* These four are never destroyed: the GL thread waits on them for good, and main's return would wait for it. */
std::mutex&              s_mutex = *new std::mutex;
std::condition_variable& s_wake = *new std::condition_variable;  // work posted, or a release asked for
std::condition_variable& s_idle = *new std::condition_variable;  // the queue ran dry, a release done, a present done
std::deque<Job>&         s_jobs = *new std::deque<Job>;
bool                    s_busy = false;
bool                    s_releasing = false;
int                     s_presents = 0;
// For state(): the jobs and the presents run since the start, and whether the last present was a movie's.
std::uint64_t           s_jobsDone = 0;
std::uint64_t           s_framesDone = 0;
bool                    s_movie = false;
std::thread::id         s_threadId;
bool                    s_letGo = false;    // the GL thread is to let go of its context before its next job
bool                    s_away = false;     // the app is in the background: there is no window to draw to
/* The renderer whose context the GL thread has current, and whether that context is on the window or, with no
 * window to be had, off it (Renderer::setCurrentAway); its own, both. */
Renderer*               s_current = nullptr;
bool                    s_offWindow = false;
/* Another thread is making a context (creating), and the event that wakes it (wakeAgain). */
std::atomic<bool>       s_creating{false};
Uint32                  s_wakeEvent = 0;
/* The GL thread's own: when the job under way began, or what is counted of it; the frame's work before it, and
 * how much of both was waiting.  Then the last frame's work, for any thread (frameWork). */
Uint64                  s_jobFromNs = 0;
Uint64                  s_workNs = 0;
Uint64                  s_waitedNs = 0;
std::atomic<Uint64>     s_frameWorkNs{0};

void dropCurrent()
{
    if (s_current)
    {
        s_current->clearCurrent();
        s_current = nullptr;
    }
    s_offWindow = false;
}

void loop()
{
    drawthreads::join();
    std::unique_lock<std::mutex> lock(s_mutex);
    for (;;)
    {
        s_wake.wait(lock, []() { return s_letGo || !s_jobs.empty() || s_releasing; });
        if (s_letGo)  // before the jobs: the window may be gone by the time they have run
        {
            dropCurrent();
            s_letGo = false;
            s_idle.notify_all();
            continue;
        }
        if (s_jobs.empty())
        {
            dropCurrent();
            s_releasing = false;
            s_idle.notify_all();
            continue;
        }
        Job job = std::move(s_jobs.front());
        s_jobs.pop_front();
        s_busy = true;
        const bool away = s_away;
        lock.unlock();
        if (s_current != job.renderer)
        {
            s_offWindow = away || !job.renderer->setCurrent();
            if (s_offWindow)
                job.renderer->setCurrentAway();
            s_current = job.renderer;
        }
        s_jobFromNs = SDL_GetTicksNS();
        job.work();
        s_workNs += SDL_GetTicksNS() - s_jobFromNs;
        job.work = nullptr;
        lock.lock();
        s_busy = false;
        ++s_jobsDone;
        if (s_jobs.empty())
            s_idle.notify_all();
    }
}

/* SDL makes a context only while the app is in the foreground: a thread that asks for one in the background
 * (creating) sleeps in SDL until the app is back.  It sleeps on the same semaphore as the thread that pumps
 * the events, each wake of it lets one of the two go, and the pumping one could take them all: the game stood
 * still, the screen black, until a touch or two woke the other.  So the app's return is followed by an event
 * every 50 ms, each of them a wake, until the context is made. */
Uint32 SDLCALL wakeAgain(void* /*userdata*/, SDL_TimerID /*timer*/, Uint32 again)
{
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_away || !s_creating.load())  // away again: the next return starts another
            return 0;
    }
    SDL_Event event;
    SDL_zero(event);
    event.type = s_wakeEvent;
    SDL_PushEvent(&event);
    return again;
}

/* Called on the thread that pumps the events.
 *
 * Going to the background: SDL has the window's surface freed, which it can
 * only do while no thread has a context current on it.  The GL thread lets go
 * of the window and does its work off it from then on, so that the game never
 * waits for a thread that waits for a window.  Back in the foreground, SDL's
 * new surface ready, it lets go once more, and takes the window up again with
 * the next work: a context kept through the pause went on drawing into the old
 * surface -- nothing on the screen (2026-09-29).
 *
 * Never a wait without a limit here.  SDL holds the lock of its event watches
 * around this call; Android's UI thread wants that lock for a touch while it
 * holds the activity's, and the GL thread wants the activity's to swap: waiting
 * for the queue to run dry, all three waited for each other, and the game hung
 * for good.  400 ms, for SDL itself waits 500 before it frees the surface
 * regardless; coming back, there is nothing to wait for. */
bool SDLCALL lifecycleWatch(void* /*userdata*/, SDL_Event* event)
{
    const bool away = event->type == SDL_EVENT_WILL_ENTER_BACKGROUND;
    if (!away && event->type != SDL_EVENT_DID_ENTER_FOREGROUND)
        return true;
    bool letGo = true;
    {
        std::unique_lock<std::mutex> lock(s_mutex);
        s_away = away;
        s_letGo = true;
        s_wake.notify_one();
        if (away)
            letGo = s_idle.wait_for(lock, std::chrono::milliseconds(400), []() { return !s_letGo; });
    }
    if (!away && s_creating.load())
        SDL_AddTimer(50, wakeAgain, nullptr);
    SDL_Log("[GFX] %s: the GL thread %s", away ? "to the background" : "back in the foreground",
            !away ? "takes the window anew" : letGo ? "let go of the window" : "has not let go of the window yet");
    return true;
}

void start()
{
    std::thread thread(loop);
    s_threadId = thread.get_id();
    thread.detach();
    s_wakeEvent = SDL_RegisterEvents(1);
    SDL_AddEventWatch(lifecycleWatch, nullptr);
    SDL_Log("[GFX] OpenGL on a thread of its own");
}

/* The thread started with the first thing asked of it. */
void started()
{
    static const bool s_started = []() {
        start();
        return true;
    }();
    (void)s_started;
}

}

void post(Renderer* renderer, std::function<void()> work)
{
    started();
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_jobs.push_back(Job{renderer, std::move(work)});
    }
    s_wake.notify_one();
}

void finish()
{
    started();
    if (std::this_thread::get_id() == s_threadId)
        return;
    std::unique_lock<std::mutex> lock(s_mutex);
    s_idle.wait(lock, []() { return s_jobs.empty() && !s_busy; });
}

void release()
{
    started();
    if (std::this_thread::get_id() == s_threadId)
    {
        dropCurrent();
        return;
    }
    std::unique_lock<std::mutex> lock(s_mutex);
    s_releasing = true;
    s_wake.notify_one();
    s_idle.wait(lock, []() { return s_jobs.empty() && !s_busy && !s_releasing; });
}

unsigned long long presentPosted(int frames, bool movie)
{
    started();
    const Uint64 start = SDL_GetTicksNS();
    std::unique_lock<std::mutex> lock(s_mutex);
    ++s_presents;
    s_movie = movie;
    s_idle.wait(lock, [frames]() { return s_presents <= frames; });
    return SDL_GetTicksNS() - start;
}

void waited(std::uint64_t ns)
{
    s_waitedNs += ns;
}

std::uint64_t frameWork()
{
    return s_frameWorkNs.load(std::memory_order_relaxed);
}

void presentDone()
{
    started();
    const Uint64 now = SDL_GetTicksNS();
    const Uint64 spent = s_workNs + (now - s_jobFromNs);
    s_frameWorkNs.store(spent > s_waitedNs ? spent - s_waitedNs : 0, std::memory_order_relaxed);
    s_jobFromNs = now;
    s_workNs = s_waitedNs = 0;
    std::lock_guard<std::mutex> lock(s_mutex);
    --s_presents;
    ++s_framesDone;
    s_idle.notify_all();
}

bool offWindow()
{
    return s_offWindow;
}

void retakeWindow()
{
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_away)
        s_letGo = true;
}

void creating(bool under)
{
    started();
    s_creating.store(under);
}

bool state(State& now)
{
    const std::unique_lock<std::mutex> lock(s_mutex, std::try_to_lock);
    if (!lock)
        return false;
    now.jobsDone = s_jobsDone;
    now.framesDone = s_framesDone;
    now.queued = unsigned(s_jobs.size());
    now.presents = s_presents;
    now.busy = s_busy;
    now.releasing = s_releasing;
    now.creating = s_creating.load();
    now.away = s_away;
    now.movie = s_movie;
    return true;
}

}
}
