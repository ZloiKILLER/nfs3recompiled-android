#include <lib/timer.h>
#include <lib/drawthreads.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#if defined(__ANDROID__) || defined(__linux__)
#include <pthread.h>
#endif

namespace nfs
{

static void wakeTimers();

/* suspendTime(): whether the game's time stands still, since when, and how long
 * it has stood still before, all told -- which the clock leaves out. */
static std::atomic<bool> s_suspended{false};
static std::atomic<Uint64> s_standsAt{0};  // the clock then: what it shows until the time goes on
static std::atomic<Uint64> s_suspendedFor{0};

void suspendTime(bool suspended)
{
    if (suspended == s_suspended.load())
        return;
    if (suspended)
    {
        s_standsAt.store(SDL_GetTicks() - s_suspendedFor.load());
        s_suspended.store(true);
    }
    else
    {
        const Uint64 stood = SDL_GetTicks() - s_suspendedFor.load() - s_standsAt.load();
        s_suspendedFor.fetch_add(stood);
        s_suspended.store(false);
        SDL_Log("[TIME] the game's time stood still for %.1f s in the background", double(stood) / 1000.0);
        wakeTimers();
    }
}

bool timeSuspended()
{
    return s_suspended.load();
}

/* NFS_TIME_SCALE (debug mode, Traces: replay_fast): the game's time runs this many
 * times as fast, for a replay to be checked sooner.  A replay's steps come from the
 * recording, not from the clock, so what it comes to is the same. */
static Uint32 timeScale()
{
    static const Uint32 scale = [] {
        const char* value = SDL_getenv("NFS_TIME_SCALE");
        const int asked = value ? SDL_atoi(value) : 1;
        return Uint32(asked > 1 ? asked : 1);
    }();
    return scale;
}

nfs::u32 gameClockMs()
{
    // While it stands, of one word: the time stood is added up before the clock goes on, and read with it, it would
    // set the clock back by all of it.
    const Uint64 now = s_suspended.load() ? s_standsAt.load() : SDL_GetTicks() - s_suspendedFor.load();
    nfs::u32 result = (nfs::u32)(now * timeScale());
    return result;
}

namespace
{

struct GameTimer
{
    nfs::u32 number;
    Uint64 due;  // SDL_GetTicksNS then
    App* app;
    EntryFunction callback;
    nfs::u32 param;
};

/* The timers still to go off -- one, as a rule -- and their thread, which sleeps until the first of them is due or
 * another is set. */
class GameTimers
{
public:
    static GameTimers& get()
    {
        static GameTimers* s_timers = new GameTimers();  // for the process's life: never joined
        return *s_timers;
    }

    nfs::u32 start(App* app, nfs::u32 delay, EntryFunction callback, nfs::u32 param)
    {
        const nfs::u32 scaled = std::max(delay / timeScale(), nfs::u32(1));
        nfs::u32 number;
        {
            const std::lock_guard<std::mutex> guard(m_lock);
            number = ++m_last;
            m_timers.push_back({ number, SDL_GetTicksNS() + SDL_MS_TO_NS(Uint64(scaled)), app, callback, param });
        }
        // One set from a callback is looked at when that has returned.
        if (std::this_thread::get_id() != m_thread)
            SDL_SignalSemaphore(m_wake);
        return number;
    }

    bool stop(nfs::u32 number)
    {
        const std::lock_guard<std::mutex> guard(m_lock);
        const auto found = std::find_if(m_timers.begin(), m_timers.end(),
                                        [number](const GameTimer& timer) { return timer.number == number; });
        if (found == m_timers.end())
            return false;
        m_timers.erase(found);
        return true;
    }

    void wake() { SDL_SignalSemaphore(m_wake); }

    void stopAll()
    {
        // One may be going off, and set the next: its turn first, which with the game's end is a short one.
        for (int waited = 0; waited < 1000; ++waited)
        {
            {
                const std::lock_guard<std::mutex> guard(m_lock);
                m_timers.clear();
                if (!m_goingOff)
                    return;
            }
            SDL_Delay(1);
        }
    }

private:
    GameTimers() : m_wake(SDL_CreateSemaphore(0))
    {
        std::thread thread([this]() { run(); });
        m_thread = thread.get_id();
        thread.detach();
    }

    void run()
    {
#if defined(__ANDROID__) || defined(__linux__)
        pthread_setname_np(pthread_self(), "NFSTimer");
#endif
        drawthreads::settle();  // made from the game's raised thread, maybe
        for (;;)
        {
            GameTimer timer;
            const int wait = next(timer);
            if (wait == 0)
            {
                timer.app->runCallback(timer.callback, timer.param);
                const std::lock_guard<std::mutex> guard(m_lock);
                m_goingOff = false;
            }
            else if (wait < 0)
                SDL_WaitSemaphore(m_wake);
            else
                SDL_WaitSemaphoreTimeout(m_wake, Sint32(wait));
        }
    }

    /* The first that is due taken out into `timer`, and 0; or how many milliseconds until there is one, below 0
     * for as long as none is set.  In the background (suspendTime) they wait, and go off once the app is back
     * (wakeTimers): they are set again by what they call, so one that never went off would stop them for good; one
     * that goes off late only runs late. */
    int next(GameTimer& timer)
    {
        const std::lock_guard<std::mutex> guard(m_lock);
        const auto first = std::min_element(m_timers.begin(), m_timers.end(),
                                            [](const GameTimer& a, const GameTimer& b) { return a.due < b.due; });
        if (first == m_timers.end())
            return -1;
        const Uint64 now = SDL_GetTicksNS();
        if (first->due > now)
            return int((first->due - now + SDL_NS_PER_MS - 1) / SDL_NS_PER_MS);
        if (s_suspended.load())
            return -1;
        timer = *first;
        m_timers.erase(first);
        m_goingOff = true;
        return 0;
    }

    std::mutex m_lock;
    std::vector<GameTimer> m_timers;
    nfs::u32 m_last = 0;
    bool m_goingOff = false;  // a callback runs just now
    SDL_Semaphore* m_wake;
    std::thread::id m_thread;
};

}

static void wakeTimers()
{
    GameTimers::get().wake();
}

nfs::u32 startTimer(App* app, nfs::u32 delay, EntryFunction callback, nfs::u32 param)
{
    return GameTimers::get().start(app, delay, callback, param);
}

bool stopTimer(nfs::u32 number)
{
    return GameTimers::get().stop(number);
}

void stopTimers()
{
    GameTimers::get().stopAll();
}

}
