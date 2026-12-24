#include <lib/drawthreads.h>
#include <SDL3/SDL.h>
#include <atomic>
#include <mutex>
#ifdef __ANDROID__
#include <sys/resource.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#endif

namespace nfs
{
namespace drawthreads
{

namespace
{

std::mutex s_lock;
std::vector<std::int32_t> s_ids;
std::atomic<unsigned> s_count{0};

#ifdef __ANDROID__
// Android's THREAD_PRIORITY_DISPLAY, as SDLActivity asks for, and THREAD_PRIORITY_URGENT_DISPLAY.
constexpr int kDisplay = -4, kUrgentDisplay = -8;

void setNice(int nice)
{
    if (setpriority(PRIO_PROCESS, id_t(gettid()), nice) != 0)
    {
        static std::atomic<bool> s_said{false};
        if (!s_said.exchange(true))
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[PERF] priority %d refused: %s", nice, std::strerror(errno));
    }
}
#endif

}

void raise()
{
#ifdef __ANDROID__
    if (getpriority(PRIO_PROCESS, id_t(gettid())) > kUrgentDisplay)
        setNice(kUrgentDisplay);
#endif
}

void settle()
{
#ifdef __ANDROID__
    if (getpriority(PRIO_PROCESS, id_t(gettid())) < kDisplay)
        setNice(kDisplay);
#endif
}

void join()
{
    raise();
#ifdef __ANDROID__
    const std::lock_guard<std::mutex> guard(s_lock);
    s_ids.push_back(std::int32_t(gettid()));
    s_count.store(unsigned(s_ids.size()), std::memory_order_release);
#endif
}

std::vector<std::int32_t> ids()
{
    const std::lock_guard<std::mutex> guard(s_lock);
    return s_ids;
}

unsigned count()
{
    return s_count.load(std::memory_order_acquire);
}

}
}
