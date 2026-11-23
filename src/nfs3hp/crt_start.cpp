#include "crt_internal.h"
#include "game_numbers.h"
#include "native_ea_formats.h"
#include "native_frontend.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_netsession.h"
#include "native_frontend_netlinks.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_appwindow.h"
#include "native_graphics.h"
#include "native_arena.h"
#include "crt.h"
#include "os_files.h"
#include "os_system.h"
#include "port_snd_calls.h"
#include "port_timer.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

/* The game's start and end, and the sorts' comparisons: what the game's C library does around the game's own code.
 *
 * The start: the x87 set up, the stack where the game's frames lie, the environment, argc and argv, the game's main
 * (graphics::gameRun), then exit.  The end: the functions the game registered with atexit run, last first, once; the
 * streams flushed and closed; the process told to end.  Nothing else of the original's start-up and shutdown is done:
 * no runtime tables, no thread data, no signals, no exception records. */

namespace nfs3hp
{
namespace
{

using nfs::u32;

}  // namespace

/* ---- qsort and bsearch: the game's own order (game_numbers.h), each comparison the caller's function. ---- */

namespace
{

struct Comparison
{
    nfs::App* app;
    crt::Comparator compare;
};

/* The caller's comparison on the elements at a and b: its result. */
nfs::s32 compare(void* context, u32 a, u32 b)
{
    const Comparison& c = *static_cast<const Comparison*>(context);
    return nfs::s32(c.compare(c.app, a, b));
}

}  // namespace

nfs::u32 crt::qsort(nfs::App* app, nfs::u32 base, nfs::u32 count, nfs::u32 size,
                             Comparator function)
{
    // The pivot's copy, which the caller's function is handed by address: a dword of the arena.
    const arena::Locals pivot(app, 4);
    Comparison comparison{app, function};
    numbers::qsort(app, base, count, size, pivot.address(), compare, &comparison);
    return 0;
}

nfs::u32 crt::bsearch(nfs::App* app, nfs::u32 key, nfs::u32 base, nfs::u32 count,
                               nfs::u32 size, Comparator function)
{
    Comparison comparison{app, function};
    return numbers::bsearch(key, base, count, size, compare, &comparison);
}

/* ---- atexit and exit ---- */

namespace
{

std::mutex g_exitMutex;
std::vector<crt::ExitFunction> g_exitFunctions;  // atexit's, in the order given
bool g_exitRun = false;

/* The functions registered with atexit run, last first, once. */
void runExitFunctions(nfs::App* app)
{
    std::vector<crt::ExitFunction> functions;
    {
        std::lock_guard<std::mutex> lock(g_exitMutex);
        if (g_exitRun)
            return;
        g_exitRun = true;
        functions = g_exitFunctions;
    }
    for (std::size_t left = functions.size(); left != 0; --left)
        functions[left - 1](app);
}

/* The game ends with `code`: its atexit functions run, the streams closed, the process told to stop (the thread
 * ends there: nfs::Stopped). */
[[noreturn]] void endGame(nfs::App* app, u32 code)
{
    runExitFunctions(app);
    crt::closeStreams(app);
    os::exitProcess(app, code);
}

}  // namespace

/* atexit: `function` among the 32 run at exit; 0, or -1 when they are full. */
nfs::u32 crt::atexit(nfs::App*, ExitFunction function)
{
    std::lock_guard<std::mutex> lock(g_exitMutex);
    if (g_exitFunctions.size() >= 0x20)
        return 0xffffffff;
    g_exitFunctions.push_back(function);
    return 0;
}

void crt::exit(nfs::App* app, nfs::u32 status)
{
    endGame(app, status);
}

/* __fatal_runtime_error: the message at `message` to the standard error's file, and the game ended with `code`. */
void crt::fatalRuntimeError(nfs::App* app, nfs::u32 message, nfs::u32 code)
{
    nfs::u32 wrote = 0;
    const char* const text = arena::text(app, message);
    os::files::write(app, os::standardStream(app, 2), text, nfs::u32(std::strlen(text)), wrote);
    crt::closeStreams(app);
    os::exitProcess(app, code);
}

/* ---- The start ---- */

namespace
{

/* The game's globals argc and argv, where its code reads them. */
constexpr u32 kArgc = 0x9f38bc, kArgv = 0x9f38c0, kArgcCopy = 0x9f38c4, kArgvCopy = 0x9f38c8;
constexpr u32 kProgramArgc = 0xa18210, kProgramArgv = 0xa18214;

/* argc and argv for the game's main, into the game's memory and its globals; false for no memory.  The command
 * line is the program's name alone: one argument, its path. */
bool makeArguments(nfs::App* app, u32& argc, u32& argv)
{
    const std::vector<std::string> words{os::kProgramPath};
    u32 textBytes = 0;
    for (const std::string& word : words)
        textBytes += u32(word.size()) + 1;
    const u32 count = u32(words.size());
    const u32 block = crt::allocate(app, ((count + 1) * 4 + textBytes + 3) & ~3u);
    if (block == 0)
        return false;
    u32 text = block + (count + 1) * 4;
    for (u32 i = 0; i < count; ++i)
    {
        arena::put(app, block + i * 4, text);
        arena::putText(app, text, words[i].c_str());
        text += u32(words[i].size()) + 1;
    }
    arena::put(app, block + count * 4, 0);
    argc = count;
    argv = block;
    arena::put(app, kArgc, argc);
    arena::put(app, kArgv, argv);
    arena::put(app, kProgramArgc, argc);
    arena::put(app, kProgramArgv, argv);
    arena::put(app, kArgcCopy, argc);
    arena::put(app, kArgvCopy, argv);
    return true;
}

}  // namespace

/* The program's start (crt.h). */
void crt::start(nfs::App* app)
{
    nfs::thisThread().fenv.init();  // the x87 as the game's code expects it: its control word and no status
    u32 argc = 0, argv = 0;
    if (!makeArguments(app, argc, argv))
        return;
    // The game's main, and exit when it returns.
    graphics::gameRun(app, argc, argv);
    endGame(app, 0);
}

}  // namespace nfs3hp
