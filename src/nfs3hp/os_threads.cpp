#include "os_threads.h"

#include <lib/drawthreads.h>
#include <lib/memmap.h>
#include <lib/mutex.h>
#include <lib/window.h>

#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nfs3hp
{
namespace os
{

namespace
{

/* ---- What the port keeps for the game's threads, events and named locks ---- */

struct Thread;
struct Event;

/* The numbers the game is handed for them: a range of their own. */
constexpr Handle kFirstHandle = 0x40000001;

/* What a handle stands for: a thread (none for a handle of a thread the port did not start, or of
 * the one asking -- current's), an event, or a named lock (nothing but its number). */
struct Held
{
    enum class Kind
    {
        thread,
        event,
        lock,
    };
    Kind kind;
    std::shared_ptr<Thread> thread;
    std::shared_ptr<Event> event;
};

/* A thread start made: `body`.  It runs once let go (letGo); `handles` is how many of its handles are held (current's are not its), and
 * the last let go stops it.  `state` is its game thread state, which stop tells to stop. */
struct Thread
{
    App* app = nullptr;
    std::function<void()> body;
    nfs::u32 id = 0;
    nfs::ThreadState state;

    std::mutex goLock;
    std::condition_variable goSignal;
    bool letGo = false;
    bool stopping = false;

    // Under s_heldLock.
    SDL_Thread* running = nullptr;
    unsigned handles = 0;
};

/* A thread waiting on events (events::waitOn), and what wakes it. */
struct Waiter
{
    std::condition_variable signal;
};

/* An event: set or not, cleared by the wait that finds it unless it is manual; pulsed (set for
 * those waiting then); who waits on it now.  Under s_eventLock. */
struct Event
{
    bool manual = false;
    bool set = false;
    bool pulsed = false;
    std::vector<Waiter*> waiting;
};

/* What follows is never destroyed: the process may end (System.exit) with the game's threads
 * still waiting on it. */
std::mutex& s_heldLock = *new std::mutex;
std::unordered_map<Handle, Held>& s_held = *new std::unordered_map<Handle, Held>;
Handle s_nextHandle = kFirstHandle;
/* Every thread start made and still held, in the order they were made: what is stopped when the
 * game ends. */
std::vector<std::shared_ptr<Thread>>& s_threads = *new std::vector<std::shared_ptr<Thread>>;
/* The ids of start's threads: 2, 3 and on (1 is any other thread's). */
nfs::u32 s_lastId = 1;

/* The port's id of the host thread running. */
thread_local nfs::u32 t_hostId = 1;

/* One lock for every event: a wait on several sees each of them change.  Each thread that waits has a
 * condition of its own, so that an event wakes those waiting on it and no others: with one condition for
 * them all, two wakes in three were of threads with nothing to do.  s_waiters is every thread waiting. */
std::mutex& s_eventLock = *new std::mutex;
std::vector<Waiter*>& s_waiters = *new std::vector<Waiter*>;

/* A handle for `held`.  Under s_heldLock. */
Handle holdLocked(Held held)
{
    const Handle handle = s_nextHandle++;
    s_held.emplace(handle, std::move(held));
    return handle;
}

Handle hold(Held held)
{
    const std::lock_guard<std::mutex> guard(s_heldLock);
    return holdLocked(std::move(held));
}

/* Every thread waiting on an event woken: one told to stop sees it. */
void wakeEventWaiters()
{
    const std::lock_guard<std::mutex> guard(s_eventLock);
    for (Waiter* waiter : s_waiters)
        waiter->signal.notify_one();
}

/* `thread` let go to run. */
void letGo(Thread& thread)
{
    {
        const std::lock_guard<std::mutex> guard(thread.goLock);
        thread.letGo = true;
    }
    thread.goSignal.notify_all();
}

/* `thread` told to stop -- woken where it waits on an event, or on the window's events (by its
 * id) -- and waited for until it has ended.  Nothing for one stopped already.  One never let go
 * is let go to end at once, without running. */
void stopThread(Thread& thread)
{
    SDL_Thread* running;
    {
        const std::lock_guard<std::mutex> guard(s_heldLock);
        running = std::exchange(thread.running, nullptr);
    }
    if (!running)
        return;
    {
        const std::lock_guard<std::mutex> guard(thread.goLock);
        thread.stopping = true;
        thread.letGo = true;
    }
    thread.state.stopAsked = true;
    wakeEventWaiters();
    SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "Waiting for thread 0x%x", unsigned(thread.id));
    SDL_Event event;
    SDL_zero(event);
    event.type = nfs::g_threadStopEvent;
    event.user.code = 0;
    event.user.data1 = reinterpret_cast<void*>(static_cast<uintptr_t>(thread.id));
    event.user.data2 = nullptr;
    event.user.windowID = 0;
    SDL_PushEvent(&event);
    thread.goSignal.notify_all();
    SDL_WaitThread(running, nullptr);
}

/* A thread's start: once let go, the body on a game thread state of its own (bound: nfs::thisThread),
 * set up as the application sets one up for the program's start (App::runThreadFunction): its room
 * for records in the game's memory, the context taken while it runs. */
int runThread(void* data)
{
    Thread& thread = *static_cast<Thread*>(data);
    t_hostId = thread.id;
    nfs::drawthreads::settle();
    {
        std::unique_lock<std::mutex> guard(thread.goLock);
        thread.goSignal.wait(guard, [&] { return thread.letGo; });
        if (thread.stopping)
            return 0;
    }
    nfs::MemMap locals(1024 * 1024);
    nfs::ThreadState& state = thread.state;
    state.init();
    const nfs::ThreadBinding bound(state);
    {
        // Told to stop while it was being set up: it stops at its first wait.
        const std::lock_guard<std::mutex> guard(thread.goLock);
        if (thread.stopping)
            state.stopAsked = true;
    }
    const nfs::LockContext context(*thread.app);
    state.locals = locals.getBlockStart() + locals.getBlockSize();
    try
    {
        thread.body();
    }
    catch (const nfs::Stopped&)
    {
        // Asked to stop while it waited, or ended itself (threads::exit): the thread ends here.
    }
    return 0;
}

/* A thread made, its first handle, run from the start (SDL's thread) and let go unless
 * `suspended`. */
threads::Started made(App* app, std::shared_ptr<Thread> thread, bool suspended)
{
    thread->app = app;
    thread->handles = 1;
    threads::Started started{};
    {
        const std::lock_guard<std::mutex> guard(s_heldLock);
        thread->id = ++s_lastId;
        started = {holdLocked(Held{Held::Kind::thread, thread, nullptr}), thread->id};
        s_threads.push_back(thread);
        thread->running = SDL_CreateThread(&runThread, "thread", thread.get());
    }
    if (!suspended)
        letGo(*thread);
    return started;
}

/* The thread of handle `handle`, if it is one start made. */
std::shared_ptr<Thread> threadOf(Handle handle)
{
    const std::lock_guard<std::mutex> guard(s_heldLock);
    const auto found = s_held.find(handle);
    if (found == s_held.end() || found->second.kind != Held::Kind::thread)
        return nullptr;
    return found->second.thread;
}

/* The event of handle `handle`, if it is one. */
std::shared_ptr<Event> eventOf(Handle handle)
{
    const std::lock_guard<std::mutex> guard(s_heldLock);
    const auto found = s_held.find(handle);
    if (found == s_held.end() || found->second.kind != Held::Kind::event)
        return nullptr;
    return found->second.event;
}

}  // namespace

namespace
{

/* The handle `handle` of kind `kind` let go; false for no handle of that kind. */
bool releaseHeld(Handle handle, Held::Kind kind)
{
    std::shared_ptr<Thread> last;
    {
        const std::lock_guard<std::mutex> guard(s_heldLock);
        const auto found = s_held.find(handle);
        if (found == s_held.end() || found->second.kind != kind)
            return false;
        if (found->second.kind == Held::Kind::thread && found->second.thread && --found->second.thread->handles == 0)
            last = found->second.thread;
        s_held.erase(found);
    }
    if (last)
    {
        stopThread(*last);
        // Ended and held by nothing: nothing to stop when the game ends.
        const std::lock_guard<std::mutex> guard(s_heldLock);
        for (auto it = s_threads.begin(); it != s_threads.end(); ++it)
        {
            if (*it == last)
            {
                s_threads.erase(it);
                break;
            }
        }
    }
    return true;
}

}  // namespace

namespace locks
{

namespace
{

/* The mutexes, in chunks that are never moved or freed once made, so that the lookup by a token
 * (index 1 on; a token is the chunk's number and the place in it) takes no lock: made and let go of
 * rarely, looked up by every thread at once. */
constexpr nfs::u32 kChunkLocks = 256, kChunks = 256;
std::atomic<std::recursive_mutex*> s_chunks[kChunks];

/* What is under s_makeLock: the first token not yet handed out, and the tokens let go of, the last
 * the first to be handed out again. */
std::mutex& s_makeLock = *new std::mutex;
nfs::u32 s_nextToken = 1;
std::vector<nfs::u32>& s_freeTokens = *new std::vector<nfs::u32>;

/* The mutex for the token 0 (a lock never made), and for any other the game never made. */
std::recursive_mutex& s_unmade = *new std::recursive_mutex;

/* The mutex of `token`, or null for one that was never handed out. */
std::recursive_mutex* find(nfs::u32 token)
{
    if (token == 0 || token >= kChunkLocks * kChunks)
        return nullptr;
    std::recursive_mutex* chunk = s_chunks[token / kChunkLocks].load(std::memory_order_acquire);
    return chunk ? chunk + token % kChunkLocks : nullptr;
}

/* The lock of `token`.  One the game never made (0, as a lock word the game never filled is) -- a
 * critical section Windows would not have taken either -- is one lock shared by them all, said once
 * in the log. */
std::recursive_mutex& lockAt(nfs::u32 token)
{
    if (std::recursive_mutex* lock = find(token))
        return *lock;
    static bool s_said = false;
    if (!s_said)
    {
        s_said = true;
        SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[LOCK] 0x%08x taken without being made", unsigned(token));
    }
    return s_unmade;
}

}  // namespace

nfs::u32 make()
{
    const std::lock_guard<std::mutex> guard(s_makeLock);
    if (!s_freeTokens.empty())
    {
        const nfs::u32 token = s_freeTokens.back();
        s_freeTokens.pop_back();
        return token;
    }
    if (s_nextToken >= kChunkLocks * kChunks)
        return 0;
    const nfs::u32 token = s_nextToken++;
    if (!s_chunks[token / kChunkLocks].load(std::memory_order_relaxed))
        s_chunks[token / kChunkLocks].store(new std::recursive_mutex[kChunkLocks], std::memory_order_release);
    return token;
}

nfs::u32 remove(nfs::u32 token)
{
    const std::lock_guard<std::mutex> guard(s_makeLock);
    const nfs::u32 before = s_freeTokens.empty() ? 0 : s_freeTokens.back();
    s_freeTokens.push_back(token);
    return before;
}

void enter(App* app, nfs::u32 section)
{
    std::recursive_mutex& lock = lockAt(section);
    /* A lock nobody else holds -- overwhelmingly the common case, since most of the game's locks
     * guard something brief -- is taken without letting the context go.  The context is shared
     * by every thread, so on a screen where more than one thread takes a lock at a high rate
     * (seen on the device: one thread alone at 18000+ lock/time/unlock triples a second while the
     * Camera/Graphics settings screens are open, others doing the same at the same time), letting
     * it go and taking it back on every call made the context's own mutex, not the lock, the one
     * every thread fought over.  The context is let go only when the lock is held by another
     * thread, which is the case that needs it: that thread may itself wait for the context, and
     * can give the lock back only once it has it. */
    if (lock.try_lock())
        return;
    app->unlockContext();
    lock.lock();
    app->lockContext();
    // The caller, thrown out of here, would never give the lock back, and whoever waited for it next would hang.
    if (nfs::thisThread().stopAsked)
    {
        lock.unlock();
        nfs::throwStopped();
    }
}

void leave(App* app, nfs::u32 section)
{
    lockAt(section).unlock();
    /* The context is let go and taken back only for a thread that waits for it: with none waiting
     * (contextWanted counts each before it blocks) nobody could take it in between, and the pair cost
     * two of the host's mutex calls on every leave of the game's memory, sound and file locks. */
    if (app->contextWanted())
    {
        app->unlockContext();
        app->lockContext();
    }
    nfs::stopIfAsked();
}

Handle named(App* app, const char* name, bool held)
{
    NFS2_USE(name);
    const Handle handle = hold(Held{Held::Kind::lock, nullptr, nullptr});
    // Taken at once -- nothing else can hold it -- with the context let go and taken back, as a
    // lock waited for.
    if (held)
    {
        app->unlockContext();
        app->lockContext();
        nfs::stopIfAsked();
    }
    return handle;
}

}  // namespace locks

namespace threads
{

Started start(App* app, std::function<void()> body, bool suspended)
{
    const std::shared_ptr<Thread> thread = std::make_shared<Thread>();
    thread->body = std::move(body);
    const Started started = made(app, thread, suspended);
    if (App::traceApi())
        SDL_Log("[API] thread started suspended=%d -> h=%u tid=%u", int(suspended), unsigned(started.handle),
                unsigned(started.id));
    return started;
}

void resume(App* app, Handle thread)
{
    NFS2_USE(app);
    const std::shared_ptr<Thread> found = threadOf(thread);
    NFS2_ASSERT(found);
    if (found)
        letGo(*found);
}

void stop(App* app, Handle thread)
{
    const std::shared_ptr<Thread> found = threadOf(thread);
    app->unlockContext();
    if (found)
        stopThread(*found);
    app->lockContext();
    nfs::stopIfAsked();
}

void exit()
{
    nfs::thisThread().stopAsked = true;
    throw nfs::Stopped();
}

bool close(Handle thread)
{
    return releaseHeld(thread, Held::Kind::thread);
}

namespace
{

/* What shutdown and the thread that watches over it share, under `lock`: the thread now waited for, and
 * whether all of them have ended. */
struct EndWatch
{
    std::mutex lock;
    std::condition_variable signal;
    nfs::u32 waitedFor = 0;
    bool over = false;
};

/* A thread that never ends would keep the game on a black screen for good: 3 s after shutdown began to wait
 * for the threads still left, the process ends without them.  The waits of the game's own exit functions,
 * before that, are not watched.  The game has saved what it saves by then. */
int watchEnd(void* data)
{
    EndWatch& watch = *static_cast<EndWatch*>(data);
    std::unique_lock<std::mutex> guard(watch.lock);
    if (watch.signal.wait_for(guard, std::chrono::seconds(3), [&] { return watch.over; }))
        return 0;
    SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[EXIT] thread 0x%x has not ended: the process ends without it",
                    unsigned(watch.waitedFor));
    _exit(0);
}

}  // namespace

void shutdown()
{
    std::vector<std::shared_ptr<Thread>> threads;
    {
        const std::lock_guard<std::mutex> guard(s_heldLock);
        threads = s_threads;
    }
    EndWatch watch;
    SDL_Thread* const watcher = SDL_CreateThread(&watchEnd, "end watch", &watch);
    for (const std::shared_ptr<Thread>& thread : threads)
    {
        {
            const std::lock_guard<std::mutex> guard(watch.lock);
            watch.waitedFor = thread->id;
        }
        stopThread(*thread);
    }
    {
        const std::lock_guard<std::mutex> guard(watch.lock);
        watch.over = true;
    }
    watch.signal.notify_all();
    SDL_WaitThread(watcher, nullptr);
}

Handle current(App* app)
{
    NFS2_USE(app);
    return hold(Held{Held::Kind::thread, nullptr, nullptr});
}

nfs::u32 currentId(App* app)
{
    NFS2_USE(app);
    return 0;
}

nfs::u32 hostId()
{
    return t_hostId;
}

void sleep(App* app, nfs::u32 ms)
{
    app->unlockContext();
    SDL_Delay(ms);
    app->lockContext();
    nfs::stopIfAsked();
}

}  // namespace threads

namespace events
{

namespace
{

/* What a wait finds: the place of the event set, or the time up. */
constexpr nfs::u32 kTimeUp = 0x102;

/* `waiter`, once in `list`, taken out of it. */
void waiterGone(std::vector<Waiter*>& list, const Waiter* waiter)
{
    list.erase(std::find(list.begin(), list.end(), waiter));
}

/* `event` set: every thread waiting on it woken.  Under s_eventLock. */
void wakeWaiters(const Event& event)
{
    for (Waiter* waiter : event.waiting)
        waiter->signal.notify_one();
}

/* The events at [begin, end) waited on, `ms` at most (negative as a 32-bit number: for ever),
 * as each wait goes: every one of them found set taken (cleared, unless manual), the first one's
 * place answered; the time up with none set, or the thread asked to stop (its caller throws).  A
 * pulsed event others still wait on is cleared once this one has seen it. */
nfs::u32 waitOn(Event* const* begin, Event* const* end, nfs::u32 ms)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(nfs::s32(ms) < 0 ? 0 : ms);
    Waiter self;
    std::unique_lock<std::mutex> guard(s_eventLock);
    nfs::u32 result = kTimeUp;
    for (Event* const* e = begin; e < end; ++e)
        (*e)->waiting.push_back(&self);
    s_waiters.push_back(&self);
    for (;;)
    {
        for (Event* const* e = begin; e < end; ++e)
        {
            if ((*e)->set)
            {
                if (result == kTimeUp)
                    result = nfs::u32(e - begin);
                if (!(*e)->manual)
                    (*e)->set = false;
            }
        }
        if (result != kTimeUp || ms == 0 || nfs::thisThread().stopAsked)
            break;
        if (nfs::s32(ms) < 0)
            self.signal.wait(guard);
        else if (self.signal.wait_until(guard, until) == std::cv_status::timeout)
            break;
    }
    for (Event* const* e = begin; e < end; ++e)
    {
        waiterGone((*e)->waiting, &self);
        if ((*e)->pulsed && !(*e)->waiting.empty())
            (*e)->set = false;
    }
    waiterGone(s_waiters, &self);
    return result;
}

}  // namespace

Handle make(App* app, bool manual, bool set, const char* name)
{
    NFS2_USE(app);
    NFS2_USE(name);
    const std::shared_ptr<Event> event = std::make_shared<Event>();
    event->manual = manual;
    event->set = set;
    return hold(Held{Held::Kind::event, nullptr, event});
}

bool close(Handle event)
{
    return releaseHeld(event, Held::Kind::event);
}

bool set(App* app, Handle event)
{
    NFS2_USE(app);
    const std::shared_ptr<Event> e = eventOf(event);
    if (!e)
    {
        NFS2_ASSERT(false);
        return false;
    }
    const std::lock_guard<std::mutex> guard(s_eventLock);
    e->pulsed = false;
    e->set = true;
    wakeWaiters(*e);
    return true;
}

bool reset(App* app, Handle event)
{
    NFS2_USE(app);
    NFS2_USE(event);
    NFS2_ASSERT(false);
    return false;
}

void pulse(App* app, Handle event)
{
    NFS2_USE(app);
    const std::shared_ptr<Event> e = eventOf(event);
    if (!e)
        return;
    const std::lock_guard<std::mutex> guard(s_eventLock);
    if (!e->waiting.empty())
    {
        e->pulsed = true;
        e->set = true;
        wakeWaiters(*e);
    }
}

Wait waitAny(App* app, const Handle* handles, nfs::u32 count, nfs::u32 ms)
{
    std::vector<std::shared_ptr<Event>> kept(count);
    std::vector<Event*> events(count);
    for (nfs::u32 i = 0; i < count; ++i)
    {
        kept[i] = eventOf(handles[i]);
        events[i] = kept[i].get();
        if (!events[i])
        {
            NFS2_ASSERT(false);
            return Wait{Ended::failed, 0};
        }
    }
    app->unlockContext();
    const nfs::u32 result = waitOn(events.data(), events.data() + count, ms);
    app->lockContext();
    nfs::stopIfAsked();
    if (result == kTimeUp)
        return Wait{Ended::timeUp, 0};
    return Wait{Ended::set, result};
}

Wait wait(App* app, Handle event, nfs::u32 ms)
{
    return waitAny(app, &event, 1, ms);
}

}  // namespace events

}  // namespace os
}  // namespace nfs3hp
