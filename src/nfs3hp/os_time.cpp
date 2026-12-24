#include "os_time.h"

#include <lib/timer.h>
#include <lib/window.h>

#include <time.h>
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

Handle start(App* app, nfs::u32 delay, nfs::EntryFunction callback, nfs::u32 user)
{
    const Handle handle = nfs::startTimer(app, delay, callback, user);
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
    const bool found = nfs::stopTimer(timer);
    NFS2_USE(found);
    NFS_MSG_TRACE("timer stop   id=%u found=%d", unsigned(timer), int(found));
}

void shutdown()
{
    nfs::stopTimers();
}

}  // namespace timers

}  // namespace os
}  // namespace nfs3hp
