#include <lib/rendertrace.h>
#include <lib/glcompat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#if defined(__ANDROID__) || defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace nfs
{
namespace rendertrace
{

namespace
{

#ifndef GL_TIME_ELAPSED_EXT
#define GL_TIME_ELAPSED_EXT 0x88BF
#endif
#ifndef GL_GPU_DISJOINT_EXT
#define GL_GPU_DISJOINT_EXT 0x8FBB
#endif

typedef void (GL_APIENTRYP GetQueryObjectui64v)(GLuint id, GLenum pname, GLuint64* params);

constexpr int kSpans = 2;
/* The GPU is timed in one frame of so many, and the answer read at the next such frame, when it is long there:
 * some drivers (an Adreno 308's, by its log) seem to finish the frame before they give anything, and asked every
 * frame the GPU and the GL thread worked by turns, not side by side.  Odd, so what is drawn every other frame
 * falls in half the timed ones too. */
constexpr unsigned kTimedEvery = 11;
constexpr std::uint64_t kPauseNs = 1000000000ull;  // a frame longer than this is a load or the game away
constexpr std::uint64_t kLateNs = 25000000ull;     // one that missed a refresh of a 60 Hz display, and some more

struct Timer
{
    GLuint query = 0;
    bool waiting = false;        // for its answer
    std::uint64_t ns = 0;        // answered this window
    unsigned answered = 0;
};

struct State
{
    bool checked = false;
    bool timers = false;
    // The context the queries were made in, null for none: query objects are each context's own.
    SDL_GLContext context = nullptr;
    GetQueryObjectui64v resultOf = nullptr;
    Timer timer[kSpans];
    int open = -1;               // the span a query is open on (one at a time)
    bool answers = false;        // the driver has given an answer once
    bool timed = false;          // this frame is one the GPU is asked in
    unsigned sinceTimed = 0;     // frames since the last such one
    std::uint64_t lastFrame = 0; // when the last frame ended, 0 for none
    bool sceneOpen = false;
    // This window's sums.
    std::uint64_t windowStart = 0;
    std::uint64_t windowCpu = 0;  // the GL thread's CPU time at its start
    std::uint64_t windowQueued = 0;  // and its time ready to run with no core free
    unsigned frames = 0;
    std::uint64_t cpu[kCpuKinds] = {};
    std::uint64_t sceneOnCpu = 0;  // of the scene's, the CPU time
    unsigned passes = 0, clears = 0, wholeClears = 0, draws = 0, uploads = 0;
    std::uint64_t uploadBytes = 0;
    unsigned disjoint = 0, skipped = 0;
    // The frames by the clock, [1] those the GPU was asked in: what the asking costs shows between the two.
    std::uint64_t frameNs[2] = {};
    std::uint64_t worstNs = 0;   // the longest frame, and how many were over kLateNs
    unsigned late = 0;
    unsigned renewals = 0;       // of the vertices' and the indices' rings (renewed), and how long all took
    std::uint64_t renewalNs = 0;
    unsigned frameCount[2] = {};
    std::uint64_t triangles = 0, solidTriangles = 0;
    std::uint64_t cuts[kCutKinds] = {};  // draws cut by each state (cut): one draw may count under several
    // The GPU's clock and load as the kernel tells them, sampled every 100 ms (gpuSample).
    int clockSource = -1;        // index into kClockFiles, -1 none readable
    std::uint64_t lastSample = 0;
    double clockSum = 0, busySum = 0;
    unsigned samples = 0, busySamples = 0;
    double clockMin = 0, clockMax = 0;
};

/* Where the kernel shows the GPU's clock and load: a Samsung's Mali, a Qualcomm's Adreno (also under
 * /sys/kernel/gpu), kgsl's own files.  The clock's unit differs (gpuSample).  Read where the app may:
 * SELinux may hide them.  kgsl's load in per cent came with the 4.4 kernels: the 3.10 and 3.18 ones an old Adreno's
 * phone has give only `pair`, the microseconds busy and those in all. */
struct ClockFile
{
    const char* clock;
    const char* busy;
    const char* pair;
};
constexpr ClockFile kClockFiles[] = {
    {"/sys/kernel/gpu/gpu_clock", "/sys/kernel/gpu/gpu_busy", nullptr},
    {"/sys/class/kgsl/kgsl-3d0/gpuclk", "/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", "/sys/class/kgsl/kgsl-3d0/gpubusy"},
    {"/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", nullptr, "/sys/class/kgsl/kgsl-3d0/gpubusy"},
};

bool readNumber(const char* path, double& value, double* second = nullptr)
{
    if (!path)
        return false;
    FILE* file = std::fopen(path, "r");
    if (!file)
        return false;
    char text[64] = {};
    const size_t got = std::fread(text, 1, sizeof text - 1, file);
    std::fclose(file);
    if (!got)
        return false;
    char* end = nullptr;
    value = std::strtod(text, &end);
    if (end == text)
        return false;
    if (second)
    {
        const char* const rest = end;
        *second = std::strtod(rest, &end);
        return end != rest;
    }
    return true;
}

State& state()
{
    static State s;
    return s;
}

bool hasExtension(const char* name)
{
#if NFS_GLES
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i)
    {
        const char* extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, GLuint(i)));
        if (extension && std::strcmp(extension, name) == 0)
            return true;
    }
#else
    (void)name;
#endif
    return false;
}

/* Once, on the GL thread: what the GPU is and what it can say about itself. */
void check()
{
    State& s = state();
    if (s.checked)
        return;
    s.checked = true;
    const bool timerQuery = hasExtension("GL_EXT_disjoint_timer_query");
#if NFS_GLES
    if (timerQuery)
        s.resultOf = reinterpret_cast<GetQueryObjectui64v>(SDL_GL_GetProcAddress("glGetQueryObjectui64vEXT"));
    s.timers = s.resultOf != nullptr;
#endif
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[RENDER] %s, %s, %s; GPU timer queries %s",
                reinterpret_cast<const char*>(glGetString(GL_VENDOR)),
                reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
                reinterpret_cast<const char*>(glGetString(GL_VERSION)),
                s.timers ? "yes" : (timerQuery ? "listed, no entry point" : "no"));
    for (int i = 0; i < int(sizeof kClockFiles / sizeof kClockFiles[0]); ++i)
    {
        double clock = 0;
        if (readNumber(kClockFiles[i].clock, clock) && clock > 0)
        {
            s.clockSource = i;
            break;
        }
    }
    if (s.clockSource >= 0)
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[RENDER] GPU clock from %s", kClockFiles[s.clockSource].clock);
    else
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[RENDER] GPU clock: no file this app may read");
    s.windowStart = SDL_GetTicksNS();
    s.windowCpu = threadCpuNs();
    s.windowQueued = threadQueuedNs();
}

/* The clock and load now, every 100 ms: a governor moves the clock with the load, and the GPU's
 * milliseconds mean little without it. */
void gpuSample(std::uint64_t now)
{
    State& s = state();
    if (s.clockSource < 0 || now - s.lastSample < 100000000ull)
        return;
    s.lastSample = now;
    const ClockFile& file = kClockFiles[s.clockSource];
    double clock = 0, busy = 0, all = 0;
    if (readNumber(file.clock, clock))
    {
        /* The unit by the size: a Samsung's Mali gives kHz, a Qualcomm's /sys/kernel/gpu/gpu_clock MHz,
         * kgsl's files Hz -- and no GPU runs below 10 MHz or past 10 GHz. */
        const double mhz = clock < 1e4 ? clock : clock < 1e7 ? clock * 1e-3 : clock * 1e-6;
        s.clockSum += mhz;
        s.clockMin = s.samples ? std::min(s.clockMin, mhz) : mhz;
        s.clockMax = s.samples ? std::max(s.clockMax, mhz) : mhz;
        ++s.samples;
    }
    if (readNumber(file.busy, busy))
    {
        s.busySum += busy;
        ++s.busySamples;
    }
    else if (readNumber(file.pair, busy, &all) && all > 0)
    {
        s.busySum += 100.0 * busy / all;
        ++s.busySamples;
    }
}

/* The queries made again in the context current now, when it is another: every renderer has a context of its
 * own -- the menus', a race's -- and a query of one names nothing in the next.  What the old one had in flight
 * is let go.  None as SDL tells it is the one there was, off the window (Renderer::setCurrentAway). */
void followContext()
{
#if NFS_GLES
    State& s = state();
    if (!s.timers)
        return;
    const SDL_GLContext current = SDL_GL_GetCurrentContext();
    if (!current || current == s.context)
        return;
    s.context = current;
    for (Timer& timer : s.timer)
    {
        glGenQueries(1, &timer.query);
        timer.waiting = false;
    }
    s.open = -1;
#endif
}

/* The answer to the last timed frame's query, by now long there.  Read at once, not asked after first: an NVIDIA
 * driver says it is there only when asked a second time.  But not before the driver has said so once: one that
 * never has an answer would be waited for without end.  Read and let go if not `good`. */
void collect(Timer& timer, bool good)
{
#if NFS_GLES
    State& s = state();
    if (!timer.waiting)
        return;
    if (!s.answers)
    {
        GLuint available = 0;
        glGetQueryObjectuiv(timer.query, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
        {
            ++s.skipped;
            return;
        }
        s.answers = true;
    }
    GLuint64 ns = 0;
    s.resultOf(timer.query, GL_QUERY_RESULT, &ns);
    if (good)
    {
        timer.ns += ns;
        ++timer.answered;
    }
    timer.waiting = false;
#else
    (void)timer;
    (void)good;
#endif
}

double perFrame(std::uint64_t ns, unsigned frames)
{
    return frames ? double(ns) / 1e6 / double(frames) : 0.0;
}

}  // namespace

bool on()
{
    static const bool s_on = [] {
        const char* value = SDL_getenv("NFS_RENDER_TRACE");
        return value && *value && *value != '0';
    }();
    return s_on;
}

std::uint64_t threadCpuNs()
{
#if defined(__ANDROID__) || defined(__linux__)
    timespec time;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) == 0)
        return std::uint64_t(time.tv_sec) * 1000000000ull + std::uint64_t(time.tv_nsec);
#endif
    return 0;
}

std::uint64_t threadQueuedNs()
{
#if defined(__ANDROID__) || defined(__linux__)
    char path[64];
    SDL_snprintf(path, sizeof path, "/proc/self/task/%ld/schedstat", long(syscall(SYS_gettid)));
    double ran = 0, queued = 0;
    if (readNumber(path, ran, &queued))
        return std::uint64_t(queued);
#endif
    return 0;
}

void contextGone(SDL_GLContext context)
{
    if (!on())
        return;
    State& s = state();
    if (!context || context != s.context)
        return;
    s.context = nullptr;
    s.open = -1;
    s.sceneOpen = false;
    for (Timer& timer : s.timer)
        timer.waiting = false;
}

void begin(Span span)
{
    if (!on())
        return;
    check();
    followContext();
    State& s = state();
    if (span == Span::Scene)
    {
        if (s.sceneOpen)
            return;
        s.sceneOpen = true;
    }
    else if (s.sceneOpen)
    {
        end(Span::Scene);  // a scene the window's present came to without a THRASH swap: it ends here
    }
#if NFS_GLES
    if (!s.timed || !s.context || s.open >= 0)
        return;
    Timer& timer = s.timer[int(span)];
    if (timer.waiting)
        return;
    glBeginQuery(GL_TIME_ELAPSED_EXT, timer.query);
    timer.waiting = true;
    s.open = int(span);
#endif
}

void end(Span span)
{
    if (!on())
        return;
    State& s = state();
    if (span == Span::Scene)
        s.sceneOpen = false;
#if NFS_GLES
    if (s.open != int(span))
        return;
    glEndQuery(GL_TIME_ELAPSED_EXT);
    s.open = -1;
#endif
}

void addCpu(Cpu kind, std::uint64_t ns, std::uint64_t onCpu)
{
    State& s = state();
    s.cpu[int(kind)] += ns;
    if (kind == Cpu::Scene)
        s.sceneOnCpu += onCpu;
}

void pass()
{
    if (!on())
        return;
    ++state().passes;
}

void clear(bool whole)
{
    if (!on())
        return;
    ++state().clears;
    if (whole)
        ++state().wholeClears;
}

void draws(std::uint32_t count)
{
    if (on())
        state().draws += count;
}

void upload(std::uint32_t bytes)
{
    if (!on())
        return;
    ++state().uploads;
    state().uploadBytes += bytes;
}

void renewed(std::uint64_t ns)
{
    if (!on())
        return;
    ++state().renewals;
    state().renewalNs += ns;
}

void triangles(std::uint32_t all, std::uint32_t solid)
{
    if (!on())
        return;
    state().triangles += all;
    state().solidTriangles += solid;
}

void cut(std::uint32_t reasons)
{
    if (!on())
        return;
    State& s = state();
    for (int i = 0; i < kCutKinds; ++i)
        if (reasons & (1u << i))
            ++s.cuts[i];
}

void frameDone()
{
    if (!on())
        return;
    check();
    followContext();
    State& s = state();
    ++s.frames;
    const std::uint64_t now = SDL_GetTicksNS();
    if (s.lastFrame && now - s.lastFrame < kPauseNs)
    {
        s.frameNs[s.timed] += now - s.lastFrame;
        ++s.frameCount[s.timed];
        s.worstNs = std::max(s.worstNs, now - s.lastFrame);
        if (now - s.lastFrame > kLateNs)
            ++s.late;
    }
    s.lastFrame = now;
    s.timed = s.timers && ++s.sinceTimed >= kTimedEvery;
#if NFS_GLES
    if (s.timed)
    {
        s.sinceTimed = 0;
        GLint disjoint = 0;
        glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
        if (disjoint)
            ++s.disjoint;
        for (Timer& timer : s.timer)
            collect(timer, !disjoint);
    }
#endif
    gpuSample(now);
    const std::uint64_t span = now - s.windowStart;
    if (span < 3000000000ull)
        return;
    const std::uint64_t threadCpu = threadCpuNs(), threadQueued = threadQueuedNs();
    const unsigned f = s.frames;
    const Timer& scene = s.timer[int(Span::Scene)];
    const Timer& present = s.timer[int(Span::Present)];
    char gpu[240] = "no GPU times";
    if (s.timers)
        SDL_snprintf(gpu, sizeof gpu, "GPU scene %.2f ms (%u timed), present %.2f ms (%u timed)%s",
                     scene.answered ? double(scene.ns) / 1e6 / double(scene.answered) : 0.0, scene.answered,
                     present.answered ? double(present.ns) / 1e6 / double(present.answered) : 0.0, present.answered,
                     s.disjoint ? ", some left out: disjoint" : "");
    if (s.frameCount[0] && s.frameCount[1])
        SDL_snprintf(gpu + std::strlen(gpu), sizeof gpu - std::strlen(gpu),
                     "; a frame with the GPU asked %.1f ms, without %.1f ms", perFrame(s.frameNs[1], s.frameCount[1]),
                     perFrame(s.frameNs[0], s.frameCount[0]));
    char clock[120] = "";
    if (s.samples)
        SDL_snprintf(clock, sizeof clock, "; GPU clock %.0f MHz (%.0f-%.0f)%s", s.clockSum / s.samples, s.clockMin,
                     s.clockMax, "");
    if (s.busySamples)
        SDL_snprintf(clock + std::strlen(clock), sizeof clock - std::strlen(clock), ", busy %.0f%%",
                     s.busySum / s.busySamples);
    char solid[160];
    SDL_snprintf(solid, sizeof solid, "; solid %.0f%% of %.0f triangles",
                 s.triangles ? 100.0 * double(s.solidTriangles) / double(s.triangles) : 0.0,
                 f ? double(s.triangles) / f : 0.0);
    // The draws' cuts, the commonest first.
    static const char* const kCutNames[kCutKinds] = { "pass",  "page", "format", "wrap",    "depth", "blend",
                                                      "solid", "cull", "chroma", "scissor", "gamma", "full page" };
    char cuts[256] = "; cuts a frame:";
    {
        int order[kCutKinds];
        for (int i = 0; i < kCutKinds; ++i)
            order[i] = i;
        std::sort(order, order + kCutKinds, [&s](int a, int b) { return s.cuts[a] > s.cuts[b]; });
        for (int i = 0; i < kCutKinds && s.cuts[order[i]]; ++i)
            SDL_snprintf(cuts + std::strlen(cuts), sizeof cuts - std::strlen(cuts), "%s %s %.1f", i ? "," : "",
                         kCutNames[order[i]], f ? double(s.cuts[order[i]]) / f : 0.0);
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[RENDER] %.1f frames a second, the longest %.1f ms, %u over %.0f ms; a frame: GL thread scene %.2f ms (CPU %.2f), present %.2f ms, "
                "swap wait %.2f ms, uploads %.2f ms, 2D frame %.2f ms, finisher wait %.2f ms, "
                "GL thread CPU %.2f ms, no core free %.2f ms; vertex and index buffers renewed %u times, %.2f ms each; "
                "%s; %.2f passes, %.2f clears (%.2f whole), %.1f draws, %.2f textures (%.1f KB)%s%s%s%s",
                double(f) * 1e9 / double(span), double(s.worstNs) / 1e6, s.late, double(kLateNs) / 1e6,
                perFrame(s.cpu[int(Cpu::Scene)], f), perFrame(s.sceneOnCpu, f),
                perFrame(s.cpu[int(Cpu::Present)], f), perFrame(s.cpu[int(Cpu::SwapWait)], f),
                perFrame(s.cpu[int(Cpu::Upload)], f), perFrame(s.cpu[int(Cpu::Frame2D)], f),
                perFrame(s.cpu[int(Cpu::FinishWait)], f), perFrame(threadCpu - s.windowCpu, f),
                perFrame(threadQueued - s.windowQueued, f), s.renewals, perFrame(s.renewalNs, s.renewals), gpu,
                f ? double(s.passes) / f : 0.0, f ? double(s.clears) / f : 0.0, f ? double(s.wholeClears) / f : 0.0,
                f ? double(s.draws) / f : 0.0, f ? double(s.uploads) / f : 0.0,
                f ? double(s.uploadBytes) / 1024.0 / f : 0.0, s.skipped ? ", some frames untimed" : "", clock,
                solid, cuts);
    for (Timer& timer : s.timer)
    {
        timer.ns = 0;
        timer.answered = 0;
    }
    std::memset(s.cpu, 0, sizeof s.cpu);
    s.sceneOnCpu = 0;
    s.frames = s.passes = s.clears = s.wholeClears = s.draws = s.uploads = 0;
    s.uploadBytes = 0;
    s.disjoint = s.skipped = 0;
    s.worstNs = s.renewalNs = 0;
    s.late = s.renewals = 0;
    std::memset(s.frameNs, 0, sizeof s.frameNs);
    std::memset(s.frameCount, 0, sizeof s.frameCount);
    s.triangles = s.solidTriangles = 0;
    std::memset(s.cuts, 0, sizeof s.cuts);
    s.clockSum = s.busySum = 0;
    s.samples = s.busySamples = 0;
    s.windowStart = now;
    s.windowCpu = threadCpu;
    s.windowQueued = threadQueued;
}

}  // namespace rendertrace
}  // namespace nfs
