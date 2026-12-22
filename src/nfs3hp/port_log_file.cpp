/* Debug mode's log, kept in files of the game's folder as well as the system
 * log: logs/game.log, every line the game and SDL write, with a line of its own
 * when the game stands still (watchLoop); and, in debug mode or not,
 * logs/crash.txt, what is known when the game dies of a signal or of a C++
 * exception nothing caught.  The launcher's Logs screen sends the folder as it
 * is (LogBundle).
 *
 * The system log is not enough: some phones (Xiaomi's HyperOS among them)
 * keep an app's own lines out of it, so a player's report came back with no
 * line of the game in it, nor of its death.  A file is the game's own.
 *
 * game.log is begun anew at every start, the last one's kept as
 * game-previous.log: the run that died and the one after it.  crash.txt
 * gains a record per death; one grown past its limit is kept as
 * crash-previous.txt and begun anew.  The Logs screen's Clear empties the
 * folder. */

#include "os_net.h"
#include "port_log_watch.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <typeinfo>

#ifdef __ANDROID__
#include <cxxabi.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>
#endif

namespace nfs3hp
{

// nfs3hp_main.cpp
bool raceIsRunning();
bool loadingScreenUp();

namespace
{

// --------------------------------------------------------------- game.log

constexpr long kLogLimit = 32L << 20;  // past this the file says so and takes no more

std::mutex logLock;
FILE* logFile = nullptr;
long logBytes = 0;
SDL_LogOutputFunction systemOutput = nullptr;
void* systemOutputData = nullptr;

const char* priorityName(SDL_LogPriority priority)
{
    switch (priority)
    {
    case SDL_LOG_PRIORITY_TRACE: return "T";
    case SDL_LOG_PRIORITY_VERBOSE: return "V";
    case SDL_LOG_PRIORITY_DEBUG: return "D";
    case SDL_LOG_PRIORITY_INFO: return "I";
    case SDL_LOG_PRIORITY_WARN: return "W";
    case SDL_LOG_PRIORITY_ERROR: return "E";
    case SDL_LOG_PRIORITY_CRITICAL: return "F";
    default: return "?";
    }
}

/* The traces that come by the thousand: in the system log they would push the
 * other lines out, so they go there only when the file takes no more. */
bool bulkTrace(const char* message)
{
    return message && (std::strncmp(message, "[API]", 5) == 0 || std::strncmp(message, "[NET]", 5) == 0);
}

/* A line to the system log as before, and to game.log with the time and the
 * thread, written out at once: a death a moment later loses none of it. */
void SDLCALL logBoth(void* userdata, int category, SDL_LogPriority priority, const char* message)
{
    static_cast<void>(userdata);
    std::lock_guard<std::mutex> hold(logLock);
    const bool toFile = logFile && logBytes <= kLogLimit;
    if (systemOutput && !(toFile && bulkTrace(message)))
        systemOutput(systemOutputData, category, priority, message);
    if (!toFile)
        return;
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    tm local{};
    const time_t seconds = now.tv_sec;
    localtime_r(&seconds, &local);
    char stamp[48];
    std::snprintf(stamp, sizeof stamp, "%02d-%02d %02d:%02d:%02d.%03ld %5ld %s ", local.tm_mon + 1, local.tm_mday,
                  local.tm_hour, local.tm_min, local.tm_sec, long(now.tv_nsec / 1000000),
#ifdef __ANDROID__
                  long(gettid()),
#else
                  0L,
#endif
                  priorityName(priority));
    const int written = std::fprintf(logFile, "%s%s\n", stamp, message ? message : "");
    if (written > 0)
        logBytes += written;
    if (logBytes > kLogLimit)
        std::fputs("-- the log has reached its limit: nothing more is written to this file --\n", logFile);
    std::fflush(logFile);
}

// ------------------------------------------------- the watch over the frames

/* Whether the game may stand for a reason that is not its drawing's: another
 * window in front -- a message box, the notification shade -- or the network,
 * but in a race, where a stop is worth a line whichever machine it comes from. */
bool mayStand()
{
#ifdef __ANDROID__
    // The window keeps SDL's keyboard focus as long as it is there; only its flag follows the system's.
    SDL_Window* const window = SDL_GetKeyboardFocus();
    if (!window || !(SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS))
        return true;
#endif
    return !raceIsRunning() && os::net::mayWait();
}

/* A thread of debug mode's own, from the log's start to the process's end:
 * says where the drawing stands when no frame has come for three seconds, or
 * for five with nothing to draw (FrameWatch), and what the network moved (os::net::saySums).  It only looks:
 * it waits for none of the game's locks and uses none of its timers. */
void watchLoop()
{
    FrameWatch watch;
    for (;;)
    {
        SDL_Delay(FrameWatch::kEachMs);
        os::net::saySums(raceIsRunning());
        nfs::glthread::State drawing;
        const bool known = nfs::glthread::state(drawing);
        const FrameWatch::Stage stage = loadingScreenUp() ? FrameWatch::Stage::loadingScreen
                                      : raceIsRunning()   ? FrameWatch::Stage::race
                                                          : FrameWatch::Stage::menus;
        const FrameWatch::Finding finding = watch.tell(known ? &drawing : nullptr, stage, mayStand());
        if (finding == FrameWatch::Finding::none)
            continue;
        const char* where = stage == FrameWatch::Stage::loadingScreen ? "on the loading screen"
                          : stage == FrameWatch::Stage::race          ? "in a race"
                                                                      : "in the menus";
        if (finding == FrameWatch::Finding::lock)
        {
            SDL_Log("[WATCH] no frame for 3 s, %s: the drawing queue's lock is held", where);
            continue;
        }
        const bool stuck = finding == FrameWatch::Finding::drawing;
        SDL_Log("[WATCH] no frame for %d s, %s: %s; %u jobs queued, busy %d, releasing %d, making a context %d, "
                "%d presents pending, %llu frames before", stuck ? 3 : 5, where,
                stuck                 ? "the GL thread is stuck in its work"
                : os::net::mayWait()  ? "the GL thread has no work, the game asks it for none (a network race: it may "
                                        "wait for the other machine, see [NET])"
                                      : "the GL thread has no work, the game asks it for none",
                drawing.queued, int(drawing.busy), int(drawing.releasing), int(drawing.creating), drawing.presents,
                static_cast<unsigned long long>(drawing.framesDone));
    }
}

#ifdef __ANDROID__

// --------------------------------------------------------------- crash.txt

constexpr off_t kCrashLimit = 256 << 10;  // dozens of records: past this the file is begun anew

/* All the handler needs, made before any death: it may not allocate. */
char crashPath[512];
char buildId[2 * 20 + 1];
char gameVersion[64];
std::atomic<int> dying{0};
struct sigaction previous[NSIG];
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP, SIGSYS};

/* Writing without the C library's buffers (a signal handler's way). */
struct Out
{
    int fd;
    void text(const char* s) const
    {
        if (fd < 0 || !s)
            return;
        size_t n = std::strlen(s);
        while (n > 0)
        {
            const ssize_t w = write(fd, s, n);
            if (w <= 0)
                return;
            s += w;
            n -= size_t(w);
        }
    }
    void hex(uintptr_t v) const
    {
        char b[2 + 2 * sizeof v + 1];
        char* p = b + sizeof b - 1;
        *p = 0;
        do
        {
            *--p = "0123456789abcdef"[v & 15];
            v >>= 4;
        } while (v);
        *--p = 'x';
        *--p = '0';
        text(p);
    }
    void number(long v) const
    {
        char b[24];
        char* p = b + sizeof b - 1;
        *p = 0;
        const bool negative = v < 0;
        unsigned long u = negative ? 0ul - (unsigned long)v : (unsigned long)v;
        do
        {
            *--p = char('0' + u % 10);
            u /= 10;
        } while (u);
        if (negative)
            *--p = '-';
        text(p);
    }
};

const char* signalName(int sig)
{
    switch (sig)
    {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGFPE: return "SIGFPE";
    case SIGILL: return "SIGILL";
    case SIGABRT: return "SIGABRT";
    case SIGTRAP: return "SIGTRAP";
    case SIGSYS: return "SIGSYS";
    default: return "signal";
    }
}

/* An address as the library it is in and where in it: the offset is what the
 * unstripped libmain.so of the same build turns into a function and a line
 * (llvm-symbolizer, addr2line). */
void place(const Out& out, uintptr_t address)
{
    out.hex(address);
    Dl_info info{};
    if (address != 0 && dladdr(reinterpret_cast<void*>(address), &info) && info.dli_fname)
    {
        const char* name = std::strrchr(info.dli_fname, '/');
        out.text("  ");
        out.text(name ? name + 1 : info.dli_fname);
        out.text(" +");
        out.hex(address - reinterpret_cast<uintptr_t>(info.dli_fbase));
        if (info.dli_sname)
        {
            out.text("  ");
            out.text(info.dli_sname);
            out.text(" +");
            out.hex(address - reinterpret_cast<uintptr_t>(info.dli_saddr));
        }
    }
    out.text("\n");
}

/* A return address as it is without the signature a phone with pointer
 * authentication keeps in its upper bits, which no library holds.  The
 * instruction (xpaclri, on x30 alone) does nothing on a processor without. */
uintptr_t stripped(uintptr_t address)
{
#if defined(__aarch64__)
    register uintptr_t lr __asm__("x30") = address;
    __asm__("hint #7" : "+r"(lr));
    return lr;
#else
    return address;
#endif
}

/* A word of memory read without the risk of a second fault: the kernel says
 * whether the address could be read. */
bool readWord(uintptr_t at, uintptr_t& value)
{
    iovec local{&value, sizeof value};
    iovec remote{reinterpret_cast<void*>(at), sizeof value};
    return syscall(SYS_process_vm_readv, getpid(), &local, 1, &remote, 1, 0) == ssize_t(sizeof value);
}

struct Unwound
{
    const Out* out;
    int frames;
};

_Unwind_Reason_Code unwoundFrame(_Unwind_Context* context, void* user)
{
    Unwound& u = *static_cast<Unwound*>(user);
    const uintptr_t ip = _Unwind_GetIP(context);
    if (ip == 0 || u.frames >= 48)
        return _URC_END_OF_STACK;
    u.out->text("  #");
    u.out->number(u.frames++);
    u.out->text(" ");
    place(*u.out, ip);
    return _URC_NO_REASON;
}

/* The record's head: when, what, which thread, which build. */
void head(const Out& out, const char* what)
{
    out.text("\n==== ");
    out.text(what);
    out.text(" ====\ntime ");
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    out.number(long(now.tv_sec));
    out.text(" (unix)\nversion ");
    out.text(gameVersion);
    out.text("\nlibmain.so build id ");
    out.text(buildId[0] ? buildId : "unknown");
    char thread[17] = {};
    prctl(PR_GET_NAME, thread, 0, 0, 0);
    out.text("\nthread ");
    out.number(long(gettid()));
    out.text(" \"");
    out.text(thread);
    out.text("\"\n");
}

void backtraceInto(const Out& out)
{
    out.text("backtrace (unwinder):\n");
    Unwound u{&out, 0};
    _Unwind_Backtrace(unwoundFrame, &u);
}

void onSignal(int sig, siginfo_t* info, void* context)
{
    // The previous handler (the system's, which writes the tombstone) back at once: a fault in here goes to it.
    sigaction(sig, &previous[sig], nullptr);
    if (dying.exchange(1) == 0)
    {
        const Out out{open(crashPath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0660)};
        head(out, signalName(sig));
        out.text("signal ");
        out.number(sig);
        out.text(" code ");
        out.number(info ? info->si_code : 0);
        out.text(" fault address ");
        out.hex(info ? reinterpret_cast<uintptr_t>(info->si_addr) : 0);
        out.text("\n");
        uintptr_t pc = 0, lr = 0, sp = 0, fp = 0;
        if (context)
        {
            const ucontext_t* uc = static_cast<const ucontext_t*>(context);
#if defined(__aarch64__)
            pc = uc->uc_mcontext.pc;
            lr = stripped(uc->uc_mcontext.regs[30]);
            sp = uc->uc_mcontext.sp;
            fp = uc->uc_mcontext.regs[29];
#elif defined(__arm__)
            pc = uc->uc_mcontext.arm_pc;
            lr = uc->uc_mcontext.arm_lr;
            sp = uc->uc_mcontext.arm_sp;
            // Thumb code, the most of it here, keeps its frame pointer in r7.
            fp = (uc->uc_mcontext.arm_cpsr & 0x20) != 0 ? uc->uc_mcontext.arm_r7 : uc->uc_mcontext.arm_fp;
#endif
        }
        out.text("pc ");
        place(out, pc);
        out.text("lr ");
        place(out, lr);
        out.text("sp ");
        out.hex(sp);
        out.text("\n");
        /* The frame chain as the frame pointers have it (arm64 keeps them),
         * each word read through the kernel; then the unwinder's view. */
        out.text("backtrace (frame pointers):\n");
        for (int i = 0; i < 48 && fp != 0 && (fp & (sizeof(uintptr_t) - 1)) == 0; ++i)
        {
            uintptr_t next = 0, ret = 0;
            if (!readWord(fp, next) || !readWord(fp + sizeof(uintptr_t), ret) || ret == 0)
                break;
            out.text("  #");
            out.number(i);
            out.text(" ");
            place(out, stripped(ret));
            if (next <= fp)
                break;
            fp = next;
        }
        backtraceInto(out);
        if (out.fd >= 0)
            close(out.fd);
    }
    // Sent rather than met (abort, kill): sent again, to the handler now in place.
    if (!info || info->si_code <= 0 || sig == SIGABRT)
        syscall(SYS_tgkill, getpid(), gettid(), sig);
}

std::terminate_handler previousTerminate = nullptr;

/* A C++ exception nothing caught: its type and its text, then on to abort,
 * whose SIGABRT the handler above records with the stack. */
[[noreturn]] void onTerminate()
{
    const Out out{open(crashPath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0660)};
    head(out, "std::terminate");
    if (std::exception_ptr current = std::current_exception())
    {
        const std::type_info* type = abi::__cxa_current_exception_type();
        out.text("exception ");
        out.text(type ? type->name() : "?");
        out.text("\n");
        try
        {
            std::rethrow_exception(current);
        }
        catch (const std::exception& e)
        {
            out.text("what ");
            out.text(e.what());
            out.text("\n");
        }
        catch (...)
        {
        }
    }
    else
    {
        out.text("no exception: terminate called directly\n");
    }
    if (out.fd >= 0)
        close(out.fd);
    if (previousTerminate)
        previousTerminate();
    std::abort();
}

/* libmain.so's GNU build id, which names the exact build a record is of. */
int findBuildId(dl_phdr_info* info, size_t, void* user)
{
    static_cast<void>(user);
    if (!info->dlpi_name || !std::strstr(info->dlpi_name, "libmain.so"))
        return 0;
    for (int i = 0; i < info->dlpi_phnum; ++i)
    {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE)
            continue;
        const uint8_t* at = reinterpret_cast<const uint8_t*>(info->dlpi_addr + ph.p_vaddr);
        const uint8_t* end = at + ph.p_memsz;
        while (at + 12 <= end)
        {
            uint32_t nameSize, descSize, type;
            std::memcpy(&nameSize, at, 4);
            std::memcpy(&descSize, at + 4, 4);
            std::memcpy(&type, at + 8, 4);
            const uint8_t* name = at + 12;
            const uint8_t* desc = name + ((nameSize + 3) & ~3u);
            if (type == 3 /* NT_GNU_BUILD_ID */ && nameSize == 4 && std::memcmp(name, "GNU", 4) == 0)
            {
                const uint32_t n = descSize > 20 ? 20 : descSize;
                for (uint32_t k = 0; k < n; ++k)
                    std::snprintf(buildId + 2 * k, 3, "%02x", desc[k]);
                return 1;
            }
            at = desc + ((descSize + 3) & ~3u);
        }
    }
    return 1;
}

void installCrashRecord(const std::string& folder)
{
    std::snprintf(crashPath, sizeof crashPath, "%s/crash.txt", folder.c_str());
    if (const char* version = SDL_getenv("NFS_VERSION"))
        std::snprintf(gameVersion, sizeof gameVersion, "%s", version);
    else
        std::snprintf(gameVersion, sizeof gameVersion, "%s", "unknown");
    dl_iterate_phdr(findBuildId, nullptr);
    struct sigaction action{};
    action.sa_sigaction = onSignal;
    sigemptyset(&action.sa_mask);
    // bionic gives every thread a signal stack of its own; a fault in the handler goes to the one restored.
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    for (int sig : kSignals)
        sigaction(sig, &action, &previous[sig]);
    previousTerminate = std::set_terminate(onTerminate);
}

/* The game's logs folder, made if it is not there; empty for none. */
std::string logsFolder()
{
    const char* root = SDL_GetAndroidExternalStoragePath();
    if (!root || !*root)
        return {};
    const std::string folder = std::string(root) + "/logs";
    mkdir(folder.c_str(), 0770);
    return folder;
}

#endif  // __ANDROID__

}  // namespace

/* The deaths recorded from here on, in debug mode or not: nothing is written
 * before one.  Called once: the handlers before are kept to be put back. */
void startCrashRecord()
{
#ifdef __ANDROID__
    const std::string folder = logsFolder();
    if (folder.empty())
        return;
    const std::string path = folder + "/crash.txt";
    struct stat kept{};
    if (stat(path.c_str(), &kept) == 0 && kept.st_size > kCrashLimit)
        std::rename(path.c_str(), (folder + "/crash-previous.txt").c_str());
    installCrashRecord(folder);
#endif
}

/* Debug mode's log file, begun before anything has a line to write, and the
 * watch that writes into it. */
void startLogFiles()
{
    os::net::startSums();
    std::thread(watchLoop).detach();
#ifdef __ANDROID__
    const std::string folder = logsFolder();
    if (folder.empty())
        return;
    const std::string path = folder + "/game.log";
    std::rename(path.c_str(), (folder + "/game-previous.log").c_str());
    logFile = std::fopen(path.c_str(), "w");
    SDL_GetLogOutputFunction(&systemOutput, &systemOutputData);
    if (logFile)
        SDL_SetLogOutputFunction(logBoth, nullptr);
    SDL_Log("[log] this run's log: %s (crash records in crash.txt)", path.c_str());
#endif
}

}  // namespace nfs3hp
