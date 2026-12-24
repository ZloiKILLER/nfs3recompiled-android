#include <lib/app.h>
#include <lib/mutex.h>
#include <SDL3/SDL.h>
#include <game_types.h>

#include <algorithm>

#ifdef NFS_MEMORY_CHECK
#include <dlfcn.h>
#include <mutex>
#include <set>
#endif

namespace nfs
{

int App::s_traceApi = -1;

#ifdef NFS_MEMORY_CHECK
void App::settingsTouched(nfs::u32 address)
{
    static std::mutex& lock = *new std::mutex;
    static std::set<uintptr_t>& seen = *new std::set<uintptr_t>;
    const uintptr_t from = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    const std::lock_guard<std::mutex> guard(lock);
    if (!seen.insert(from).second)
        return;
    Dl_info info{};
    const uintptr_t base = dladdr(reinterpret_cast<void*>(from), &info) != 0
                               ? reinterpret_cast<uintptr_t>(info.dli_fbase) : 0;
    SDL_Log("[SETTINGS] +0x%x by address at libmain.so+0x%llx", unsigned(address - 0x6fbb40u),
            static_cast<unsigned long long>(from - base));
}
#endif

bool App::readTraceApi()
{
    // read once, on first use; SDL_getenv is safe before SDL_Init
    const char* v = SDL_getenv("NFS_TRACE_API");
    s_traceApi = v && *v && *v != '0' ? 1 : 0;
    return s_traceApi != 0;
}

void App::traceApiOn()
{
    s_traceApi = 1;
}

App::App(nfs::u32 baseAddress, const std::vector<Section>& sections)
    :   m_memory(MemMap::init(baseAddress, sections))
    ,   m_executionContext(new Mutex("ExecutionContext"))
    ,   m_ts{}
{
#if (defined(__aarch64__) || defined(__arm__)) && defined(__GNUC__)
    /* memoryBase() reads m_memory without telling the compiler: told here that it is read, or it might leave
     * the store out as one nothing looks at. */
    __asm__ volatile("" : : "r"(&m_memory) : "memory");
#endif
}

App::~App()
{
    MemMap::fini();
    delete m_executionContext;
}

void throwStopped()
{
    throw Stopped();
}

void App::runThreadFunction(ThreadFunction function)
{
    if (m_ts.stopAsked)
    {
        return;
    }
    nfs::MemMap threadLocals(1024 * 1024);
    m_ts.init();
    const nfs::ThreadBinding bound(m_ts);
    LockContext ctx(*this);
    m_ts.locals = threadLocals.getBlockStart() + threadLocals.getBlockSize();
    try
    {
        function(this);
    }
    catch (const nfs::Stopped&)
    {
        // Asked to stop while it waited: the thread ends here.
    }
}

int App::runCallback(EntryFunction callback, nfs::u32 parameter)
{
    /* The timer's callbacks come on its own thread (lib/timer.h) about 126 times a second.
     * Mapping a fresh 1 MB room for records for each and unmapping it again took
     * half of that thread's time.  Calls never overlap on one host thread, so
     * each thread keeps its room, and its game thread state, for good. */
    thread_local nfs::MemMap* threadLocals = nullptr;
    thread_local nfs::ThreadState state;
    if (m_ts.stopAsked)
    {
        return 0;
    }
    if (!threadLocals)
    {
        threadLocals = new nfs::MemMap(1024 * 1024);
    }
    state.init();
    const nfs::ThreadBinding bound(state);
    LockContext ctx(*this);
    state.locals = threadLocals->getBlockStart() + threadLocals->getBlockSize();
    try
    {
        return int(callback(this, parameter));
    }
    catch (const nfs::Stopped&)
    {
        return 0;  // the game ended while the callback waited
    }
}

/* KeepContext's count: while it is above zero, this thread neither hands the
 * context over at a safepoint nor lets it go in an API call that waits (Sleep,
 * a frame's flip...).  A wait for another arena thread inside a check would
 * hang; the natives checked draw and compute, and do not. */
static thread_local unsigned t_keepContext = 0;

App::KeepContext::KeepContext()
{
    ++t_keepContext;
}

App::KeepContext::~KeepContext()
{
    --t_keepContext;
}

void App::lockContext()
{
    if (t_keepContext)
    {
        return;
    }
    acquireContext(m_executionContext, 1);
}

/* Takes the context `depth` levels deep.  A thread that has to wait for it is
 * counted while it waits, so that the thread running meets a safepoint and
 * hands it over (yieldContext). */
void App::acquireContext(Mutex* executionContext, nfs::u32 depth)
{
    if (!executionContext->tryLock())
    {
        if (m_contextWaiters.fetch_add(1, std::memory_order_relaxed) == 0)
        {
            m_contextWantedSince.store(SDL_GetTicksNS(), std::memory_order_relaxed);
        }
        executionContext->lock();
        m_contextWaiters.fetch_sub(1, std::memory_order_relaxed);
        m_contextHandoffs.fetch_add(1, std::memory_order_release);
    }
    for (nfs::u32 i = 1; i < depth; ++i)
    {
        executionContext->lock();
    }
}

/* A safepoint found a thread waiting for the context (contextWanted).  Once
 * that thread has waited out a slice, the context goes to it: every level of
 * this thread's hold let go, a moment for the waiter to wake and take it --
 * a mutex let go and taken straight back would, more often than not, go to
 * the same thread again -- then this thread queues for it like any other.
 * The slice is 2 ms, a tenth of Windows 98's: the sound's timer and mixer come
 * back quickly, and a thread that computes flat out still hands over rarely.
 * The clock is read on one check in 64 only, to keep a hot loop cheap while a
 * waiter's slice runs. */
void App::yieldContext()
{
    static constexpr std::uint64_t kSliceNs = 2000000;
    if ((++m_yieldPolls & 63) != 0 || t_keepContext)
    {
        return;
    }
    Mutex* executionContext = m_executionContext;
    if (!contextWanted()
        || SDL_GetTicksNS() - m_contextWantedSince.load(std::memory_order_relaxed) < kSliceNs)
    {
        return;
    }
    /* How often this happens, on the 1st, 2nd, 4th, 8th... time: rare in play,
     * and each line says how long the waiter had waited. */
    static unsigned s_yields = 0;
    ++s_yields;
    if ((s_yields & (s_yields - 1)) == 0)
    {
        SDL_Log("[SAFEPOINT] handoff %u, the waiter waited %.1f ms", s_yields,
                double(SDL_GetTicksNS() - m_contextWantedSince.load(std::memory_order_relaxed)) / 1e6);
    }
    const unsigned handoffs = m_contextHandoffs.load(std::memory_order_acquire);
    const nfs::u32 depth = executionContext->unlockAll();
    for (int i = 0; i < 200 && contextWanted()
                    && m_contextHandoffs.load(std::memory_order_acquire) == handoffs; ++i)
    {
        if (i < 20)
        {
            SDL_CPUPauseInstruction();
        }
        else
        {
            SDL_DelayNS(20000);
        }
    }
    acquireContext(executionContext, depth);
}

void App::unlockContext()
{
    if (t_keepContext)
    {
        return;
    }
    m_executionContext->unlock();
}


}
