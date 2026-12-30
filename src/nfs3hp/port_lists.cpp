#include "port_lists.h"

#include <game_thread.h>
#include <lib/drawthreads.h>
#include <lib/rendertrace.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

#if defined(__ANDROID__) || defined(__linux__)
#include <pthread.h>
#endif

namespace nfs3hp
{
namespace port
{
namespace lists
{

namespace
{

struct Left
{
    Work work;
    App* app;
    u32 words[kWords];
    u32 copiedTo;  // where the words copied for it end
};

/* What is left here, by its number since the start; the thread is woken for this many at once, for a wake
 * costs both threads more than a short list -- fewer are drawn by whoever waits for them (finish). */
constexpr u32 kRoom = 1024, kToWake = 4;
Left s_left[kRoom];

/* The words copied (room), by their number since the start: how far they are taken, and how far read. */
constexpr u32 kCopies = 0x10000;
u32 s_copies[kCopies];
u32 s_copiesTaken = 0;
std::atomic<u32> s_copiesRead{0};

/* A thread is at what is left, and which: one at a time, whichever comes to it, so that all is done in order. */
std::atomic<bool> s_drawing{false};
std::atomic<std::thread::id> s_drawer{};
/* A thread waits for what is left (finishPending): the lists' thread leaves the rest of it to that one, which
 * has nothing else to do and, a phone's cores being what they are, as a rule the faster one. */
std::atomic<bool> s_wanted{false};

/* Never destroyed: the lists' thread waits on them for good, and main's return would wait for it. */
std::mutex& s_lock = *new std::mutex;
std::condition_variable& s_wake = *new std::condition_variable;   // the lists' thread called
std::condition_variable& s_drawn = *new std::condition_variable;  // the thread that was drawing has stopped
bool s_called = false;
std::atomic<bool> s_awake{false};   // the lists' thread was called, or is not asleep yet
std::atomic<bool> s_waiting{false}; // a thread sleeps till the drawing stops

std::atomic<std::uint64_t> s_drawnNs{0}, s_waitedNs{0};

/* Whether the lists are left with their thread, and whether the game's has no time to wait for it (frameDone): the
 * game thread's to change and to read; and the processor's time the lists' thread has taken since the frame before. */
bool s_apart = false;
bool s_pressed = false;
std::atomic<std::uint64_t> s_apartNs{0};

/* All that is left done on this thread, unless another is at it -- or until one wants it, if `giveWay`. */
bool drawLeft(bool giveWay)
{
    if (s_drawing.exchange(true, std::memory_order_seq_cst))
        return false;
    s_drawer.store(std::this_thread::get_id(), std::memory_order_relaxed);
    u32 done = s_done.load(std::memory_order_relaxed);
    while (done != s_posted.load(std::memory_order_acquire)
           && !(giveWay && s_wanted.load(std::memory_order_relaxed)))
    {
        const Left& next = s_left[done % kRoom];
        next.work(next.app, next.words);
        s_copiesRead.store(next.copiedTo, std::memory_order_release);
        s_done.store(++done, std::memory_order_release);
    }
    s_drawer.store(std::thread::id(), std::memory_order_relaxed);
    s_drawing.store(false, std::memory_order_seq_cst);
    if (s_waiting.load(std::memory_order_seq_cst))
    {
        const std::lock_guard<std::mutex> lock(s_lock);
        s_drawn.notify_all();
    }
    return true;
}

u32 leftNow()
{
    return s_posted.load(std::memory_order_seq_cst) - s_done.load(std::memory_order_acquire);
}

void loop()
{
#if defined(__ANDROID__) || defined(__linux__)
    pthread_setname_np(pthread_self(), "NFSLists");
#endif
    nfs::drawthreads::join();
    // The drawing's code runs none of a game thread's, and has a state to look at like any other.
    nfs::ThreadState state;
    state.init();
    const nfs::ThreadBinding bound(state);
    for (;;)
    {
        {
            std::unique_lock<std::mutex> lock(s_lock);
            s_wake.wait(lock, []() { return s_called; });
            s_called = false;
        }
        do
        {
            const Uint64 from = SDL_GetTicksNS(), worked = nfs::rendertrace::threadCpuNs();
            while (pending() && !s_wanted.load(std::memory_order_seq_cst) && drawLeft(true))
            {
            }
            s_drawnNs.fetch_add(SDL_GetTicksNS() - from, std::memory_order_relaxed);
            s_apartNs.fetch_add(nfs::rendertrace::threadCpuNs() - worked, std::memory_order_relaxed);
            s_awake.store(false, std::memory_order_seq_cst);
            // More may have come while it still counted as awake, and called nobody.
        } while (leftNow() >= kToWake && !s_wanted.load(std::memory_order_seq_cst)
                 && !s_awake.exchange(true, std::memory_order_seq_cst));
    }
}

void wake()
{
    if (s_awake.exchange(true, std::memory_order_seq_cst))
        return;
    static const bool s_started = []() {
        std::thread(loop).detach();
        return true;
    }();
    static_cast<void>(s_started);
    {
        const std::lock_guard<std::mutex> lock(s_lock);
        s_called = true;
    }
    s_wake.notify_one();
}

}  // namespace

bool drawing()
{
    return s_drawer.load(std::memory_order_relaxed) == std::this_thread::get_id();
}

void post(App* app, Work work, std::initializer_list<u32> words)
{
    if (!s_apart)
    {
        // Nothing is left then: frameDone saw to it.
        work(app, words.begin());
        s_copiesRead.store(s_copiesTaken, std::memory_order_relaxed);
        return;
    }
    const u32 posted = s_posted.load(std::memory_order_relaxed);
    if (posted - s_done.load(std::memory_order_acquire) == kRoom)
        finishPending();
    Left& next = s_left[posted % kRoom];
    next.work = work;
    next.app = app;
    std::copy(words.begin(), words.end(), next.words);
    next.copiedTo = s_copiesTaken;
    s_posted.store(posted + 1, std::memory_order_seq_cst);
    if (leftNow() >= kToWake && !s_awake.load(std::memory_order_seq_cst))
        wake();
}

u32* room(u32 words, u32& at)
{
    // In one piece: the end of the room is left out when they do not fit before it.
    const u32 toEnd = kCopies - s_copiesTaken % kCopies;
    at = s_copiesTaken + (words > toEnd ? toEnd : 0);
    if (at + words - s_copiesRead.load(std::memory_order_acquire) > kCopies)
        finishPending();
    s_copiesTaken = at + words;
    return s_copies + at % kCopies;
}

const u32* copied(u32 at)
{
    return s_copies + at % kCopies;
}

namespace
{

// finishPending for a thread that is not the one drawing.
[[gnu::noinline]] void waitForPending()
{
    const Uint64 from = SDL_GetTicksNS();
    // The arena's context stays with this thread: another that got it in between could come to wait here too.
    const App::KeepContext keep;
    s_wanted.store(true, std::memory_order_seq_cst);
    while (pending())
    {
        if (drawLeft(false))
            continue;
        // The lists' thread is at one of them, for a moment more as a rule.
        for (int i = 0; i < 2000 && s_drawing.load(std::memory_order_relaxed); ++i)
            SDL_CPUPauseInstruction();
        if (!s_drawing.load(std::memory_order_seq_cst))
            continue;
        std::unique_lock<std::mutex> lock(s_lock);
        s_waiting.store(true, std::memory_order_seq_cst);
        s_drawn.wait(lock, []() { return !s_drawing.load(std::memory_order_seq_cst); });
        s_waiting.store(false, std::memory_order_seq_cst);
    }
    s_wanted.store(false, std::memory_order_seq_cst);
    s_waitedNs.fetch_add(SDL_GetTicksNS() - from, std::memory_order_relaxed);
}

}  // namespace

void finishPending()
{
    if (!drawing())
        waitForPending();
}

void frameDone(std::uint64_t periodNs, std::uint64_t waitedNs)
{
    /* The processor's time the frame took, not the clock's: the game's thread sleeps out the rest of a frame in
     * more places than one.  On the average of the last sixteen or so, a frame counted twice its time at most --
     * a load's says nothing about the race's.  A phone lets a thread that does little take its time at a low
     * clock, up to about three quarters of a frame; more than that is a clock that rises no further.
     *
     * But not while the game's thread waits for the GL thread: then the GPU or the display holds the frames up, and
     * lists drawn sooner would only be waited with for longer.  It counts as waiting from an eighth of a frame on,
     * until it is under half of that; and it takes the lists back once the wait has room for what their thread draws
     * and a quarter of a frame more. */
    static std::uint64_t s_before = 0;
    static double s_average = 0, s_apartAverage = 0, s_waitAverage = 0;
    static bool s_waits = false;
    const std::uint64_t now = nfs::rendertrace::threadCpuNs();
    const std::uint64_t apartTook = s_apartNs.exchange(0, std::memory_order_relaxed);
    const bool first = s_before == 0 || now < s_before;
    const std::uint64_t took = now - s_before + apartTook;
    s_before = now;
    if (first || periodNs == 0)
        return;
    const double period = double(periodNs);
    const auto count = [period](double& average, std::uint64_t ns) {
        average += (std::min(double(ns), 2.0 * period) - average) / 16.0;
    };
    count(s_average, took);
    count(s_apartAverage, apartTook);
    count(s_waitAverage, waitedNs);
    s_waits = s_waitAverage > (s_waits ? 0.0625 : 0.125) * period;
    const bool apart = s_apart ? s_average > 0.5 * period && s_waitAverage < s_apartAverage + 0.25 * period
                               : s_average > 0.75 * period && !s_waits;
    s_pressed = apart && !s_waits;
    if (apart == s_apart)
        return;
    finish();
    s_apart = apart;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[LISTS] drawn by %s: a frame's work is %.1f ms of %.1f, the wait for the GL thread %.1f",
                apart ? "a thread of their own" : "the game's thread", s_average / 1e6, period / 1e6,
                s_waitAverage / 1e6);
}

bool pressed()
{
    return s_pressed;
}

Times takeTimes()
{
    Times times;
    times.drawn = s_drawnNs.exchange(0, std::memory_order_relaxed);
    times.waited = s_waitedNs.exchange(0, std::memory_order_relaxed);
    return times;
}

}  // namespace lists
}  // namespace port
}  // namespace nfs3hp
