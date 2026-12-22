#include "os_time.h"

#include <lib/timer.h>
#include <lib/window.h>

#include <memory>
#include <mutex>
#include <time.h>
#include <unordered_map>
#ifdef _WIN32
# define localtime_r(a, b) localtime_s(b, a)
#endif

namespace nfs3hp
{
namespace os
{
namespace time
{

nfs::u32 ticks(App* app)
{
    NFS2_USE(app);
    return nfs::gameClockMs();
}

Date now()
{
    time_t seconds;
    struct tm local;
    ::time(&seconds);
    localtime_r(&seconds, &local);
    Date date;
    date.year = nfs::u32(local.tm_year + 1900);  // tm_year counts from 1900
    date.month = nfs::u32(local.tm_mon + 1);
    date.dayOfWeek = nfs::u32(local.tm_wday);
    date.day = nfs::u32(local.tm_mday);
    date.hour = nfs::u32(local.tm_hour);
    date.minute = nfs::u32(local.tm_min);
    date.second = nfs::u32(local.tm_sec);
    date.millisecond = 0;
    return date;
}

}  // namespace time

namespace timers
{

namespace
{

/* The timers set and neither gone off nor stopped, by the number the game holds (1 on, 0 is none).
 * Made from inside a timer's callback (the game sets the next one there), let go when that callback
 * has returned (finished) or stopped by the game's threads, so under s_timersLock. */
std::mutex s_timersLock;
std::unordered_map<Handle, std::unique_ptr<nfs::Timer>> s_timers;
Handle s_lastTimer = 0;

/* The timer `timer` taken out of the map, or none; deleted by the caller, outside the lock. */
std::unique_ptr<nfs::Timer> taken(Handle timer)
{
    std::unique_ptr<nfs::Timer> t;
    const std::lock_guard<std::mutex> guard(s_timersLock);
    const auto found = s_timers.find(timer);
    if (found != s_timers.end())
    {
        t = std::move(found->second);
        s_timers.erase(found);
    }
    return t;
}

/* A timer that has gone off let go, its callback returned: the game never stops those, it only sets
 * the next, and at 128 a second they would pile up for as long as it runs. */
void finished(nfs::u32 timer)
{
    taken(timer);
}

}  // namespace

Handle start(App* app, nfs::u32 delay, nfs::EntryFunction callback, nfs::u32 user)
{
    /* One shot: Timer::timerCallback returns 0, so SDL fires it once and drops it.  The game sets
     * the next one from inside the callback. */
    Handle handle;
    {
        // Made under the lock: one that goes off at once waits in `finished` until it is in the map.
        const std::lock_guard<std::mutex> guard(s_timersLock);
        handle = ++s_lastTimer;
        s_timers.emplace(handle, std::make_unique<nfs::Timer>(delay, app, callback, user, &finished, handle));
    }
#ifdef NFS_TRACE_MSG
    /* Rate limited -- the game sets one at ~126 Hz, so the hit counter plus the timestamp is what
     * gives the rate; a screen that stops setting them shows up as the counter going quiet. */
    static unsigned hits = 0;
    if (nfs::eventTraceRateLimit(hits))
        NFS_MSG_TRACE("timer start  id=%u delay=%ums user=0x%08x (arm %u)", unsigned(handle),
                      unsigned(delay), unsigned(user), hits);
#endif
    return handle;
}

void stop(App* app, Handle timer)
{
    NFS2_USE(app);
    const std::unique_ptr<nfs::Timer> t = taken(timer);
    NFS_MSG_TRACE("timer stop   id=%u found=%d", unsigned(timer), int(t != nullptr));
    if (t)
        t->cancel();
}

void shutdown()
{
    std::unordered_map<Handle, std::unique_ptr<nfs::Timer>> timers;
    {
        const std::lock_guard<std::mutex> guard(s_timersLock);
        timers.swap(s_timers);
    }
}

}  // namespace timers

}  // namespace os
}  // namespace nfs3hp
