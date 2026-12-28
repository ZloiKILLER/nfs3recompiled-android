#include "native_game.h"
#include "crt.h"
#include "crt_internal.h"
#include "port_snd.h"
#include "port_snd_calls.h"
#include "port_snd_mixer.h"
#include "isnd_calls.h"
#include "port_thrash.h"
#include "thrash.h"
#include "os_threads.h"
#include "os_system.h"
#include "native_frontend.h"
#include "native_frontend_appwindow.h"
#include "port_timer.h"
#include <SDL3/SDL.h>
#include <cstring>
#include <iterator>
#include <strings.h>
#include <unistd.h>

namespace nfs3hp::port
{
// port_snd_voices.cpp's (port_snd.h): the sound's tick.
void tickSoundFrom(nfs::App* app);
}

/* nfs3.exe's own functions the port has natively, which
 * the game's code calls by name: the game's side
 * of its two driver interfaces, THRASH and iSND, the logger they report
 * through, the functions of the game's that iSNDloaddll hands eacsnd, and the
 * fill the game's code clears and fills its memory with.  The names are EA's
 * where the game's own messages give them.
 *
 * Each is typed C++: its arguments its parameters, what it gives back its
 * result -- what the game's function gives back -- and what it calls of the
 * game's called as C++.  The four functions eacsnd calls (isnd_calls.h) keep
 * their thunks as well, for the sound's slots. */

namespace nfs3hp
{

void commMessageTrace(nfs::App* app);  // native_vertices.cpp

namespace
{

using arena::at;
using arena::put;

/* Watcom's C library in the game: the FILE of its stdout, __iob[1]. */
constexpr nfs::u32 kStdout = 0x566f72;

/* Where an Error comes from, for its text: each holds a file's name, a
 * function's and a line, in that order, set before the call. */
constexpr nfs::u32 kWhere = 0x552190;
constexpr nfs::u32 kCalledFrom = 0x55219c;  // what called that, where somebody says

constexpr nfs::u32 kWindow = 0x9f3d24;  // the game's window

}  // namespace

/* AcquireWindow's core (0x4eba70): the game's window. */
nfs::u32 ea::acquireWindow(nfs::App* app)
{
    return at(app, kWindow);
}

/* ---- The logger ---- */

namespace
{

constexpr nfs::u32 kErrorUnderWay = 0x5521a8;  // and another Error does nothing
constexpr nfs::u32 kErrorText = 0x56e010;
constexpr nfs::u32 kWhereFormat = 0x536004;       // "%s(%d) %s()\n"
constexpr nfs::u32 kCalledFromFormat = 0x536014;  // "CALLED FROM %s(%d) %s()\n"
constexpr nfs::u32 kErrorCaption = 0x536030;      // "Abort message:"
/* What the game sets about its errors. */
constexpr nfs::u32 kDebugOutput = 0x5643fc;  // the text to OutputDebugStringA as well
constexpr nfs::u32 kDebugStop = 0x55e8c0;    // and DebugBreak after it
constexpr nfs::u32 kErrorWhere = 0x564408;   // where it came from after the text
constexpr nfs::u32 kErrorLock = 0x564418;    // an ea::ErrorLock: called before the box, a critical section, left after it
constexpr nfs::u32 kErrorBefore = 0x56441c;  // 1 when the timer runs: its callbacks cleared before the box, after that

/* `format` with the file, line and function at `where`, then on the end of
 * Error's text, as Error's code does it -- sprintf's text (which the code
 * makes in its frame) made on the host, the copy inline. */
void addWhere(nfs::App* app, nfs::u32 where, nfs::u32 format)
{
    const std::string text = crt::host::format(
        app, format, arena::Words({at(app, where), at(app, where + 8), at(app, where + 4)}));
    nfs::u32 to = kErrorText;
    while (app->getMemory<nfs::u8>(to) != 0)
        ++to;
    for (std::size_t from = 0;; ++from, ++to)
    {
        const nfs::u8 c = from < text.size() ? nfs::u8(text[from]) : 0;
        app->getMemory<nfs::u8>(to) = c;
        if (c == 0)
            return;
    }
}

/* Message (0x4df6c0): printf to stdout -- vfprintf of `format` with the va_list over `words`, which is
 * the runtime's fprintf to its stdout with them.  How many characters. */
nfs::u32 printed(nfs::App* app, nfs::u32 format, const arena::Words& words)
{
    return crt::fprintf(app, kStdout, format, words);
}

/* Error (0x401010): the game's abort -- `format` with `words` the text, where it came from added, a
 * message box, and the game ended: by its own exit on its main thread.  On any other that exit would end
 * the one thread and leave the main one waiting behind a black screen, so the process is ended there and
 * then: the game has one of its own for each run, and nothing is left to save.  Only one at a time.
 * `ifBusy` what Error gives back when another error is under way already; otherwise what it gives back when it
 * returns (it does not: the game ends in it). */
nfs::u32 errorOf(nfs::App* app, nfs::u32 ifBusy, nfs::u32 format,
                                const arena::Words& words)
{
    commMessageTrace(app);
    if (at(app, kErrorUnderWay) != 0)
        return ifBusy;
    put(app, kErrorUnderWay, 1);
    if (format != 0)
    {
        // The text into the game's buffer: vsprintf of the va_list over the words, which is sprintf of them.
        crt::sprintf(app, kErrorText, format, words);
    }
    else
    {
        app->getMemory<nfs::u8>(kErrorText) = 0;
    }
    if (at(app, kDebugOutput) != 0)
    {
        os::debugText(arena::text(app, kErrorText));
        if (at(app, kDebugStop) != 0)
            os::debugBreak();
    }
    if (at(app, kErrorWhere) != 0)
    {
        if (at(app, kWhere) != 0)
            addWhere(app, kWhere, kWhereFormat);
        if (at(app, kCalledFrom) != 0)
            addWhere(app, kCalledFrom, kCalledFromFormat);
    }
    // Before the hooks: closing the driver may not come back.
    SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[ERROR] %s", arena::text(app, kErrorText));
    nfs::u32 lock = 0;
    // The hooks it keeps: the lock's (what the graphics' start puts there, called as C++, none reads a register; what it
    // gives back is the lock to leave after the box), then the timer's, which clears its callbacks.
    switch (ea::ErrorLock(at(app, kErrorLock)))
    {
    case ea::ErrorLock::CloseDriver:
        lock = frontend::appwindow::closeDriverOnly(app);
        break;
    case ea::ErrorLock::AskClose:
        lock = frontend::appwindow::graphicsAskClose(app);
        break;
    case ea::ErrorLock::None:
        break;
    }
    if (at(app, kErrorBefore) != 0)
        port::timerCallbacksCleared(app);
    // The error's box (the game asks for OK and Cancel; the port's has one button and gives no
    // answer: 0, so the game's OK path -- the text to stdout, then its own hook -- is never taken).
    os::messageBox(arena::text(app, kErrorText), arena::text(app, kErrorCaption), os::Box::error);
    if (lock != 0)
        os::locks::leave(app, lock);
    // SDL's word for it: the timer's thread, which the game's clock ticks on, has the main thread's os::threads::hostId.
    if (SDL_IsMainThread())
        crt::exit(app, 0u);
    crt::closeStreams(app);
    _exit(0);
}

}  // namespace

/* Message (0x4df6c0), cdecl (format, ...): printf to stdout. */
void ea::message(nfs::App* app, nfs::u32 format, arena::Words words)
{
    printed(app, format, words);
}

/* ---- iSND, the game's side: eacsnd loaded and called ---- */

namespace
{

constexpr nfs::u32 kSoundModule = 0x9ef600;   // 1 once eacsnd.dll is loaded
constexpr nfs::u32 kSoundOptions = 0x9ef608;  // what the sound is started with
/* The 14 pointers iSNDloaddll finds after setfunctions, at 0x9ef61c.. in this order (isnd.h,
 * kDirect*): each is only the flag that eacsnd is loaded, its callee is called directly
 * (arena::sound, isnd_calls.h). */
constexpr nfs::u32 kSoundFunctions = 0x9ef61c;
constexpr nfs::u32 kSoundFunctionCount = 14;
constexpr nfs::u32 kLoaded = 1;
constexpr nfs::u32 kSoundLock = 0xa09b04;     // a critical section's address: around start, stop and serve
constexpr nfs::u32 kSoundTick = 0xa09b08;     // 1 when the 100 Hz tick TickSoundLambda calls is on
constexpr nfs::u32 kSoundVersion = 0x100003;  // 16.3, what iSNDdllversion must say
/* What iSNDloaddll hands eacsnd's setfunctions, in its order: the game's functions by their
 * addresses, which eacsnd keeps.  The port's eacsnd calls four of them -- the mix, a buffer
 * stopped, a buffer's position and the tick -- as C++ (isnd_calls.h), and none of the others. */
constexpr nfs::u32 kSoundLambdas[] = {
    0x4e1a24,  // AcquireSoundDataLambda
    0x4e1a00,  // StopSoundBufferLambda
    0x4e1a88,  // abortmessagewrapper
    0x4e1a64,  // TraceSoundLambda
    0x4e1adc,  // TickSoundLambda
    0x4e1a34,  // PrintSoundLambda
    0x4e1a0c,  // AcquireSoundBufferPositionLambda
    0x4e1ae4,  // iSNDconvertsample
};
/* Strings: the file and functions iSND's errors are from, and the texts. */
constexpr nfs::u32 kSoundSource = 0x549b10;       // "win\sdriver.c"
constexpr nfs::u32 kFocusName = 0x549c18;         // "audiofocushandler"
constexpr nfs::u32 kLoadName = 0x549c6c;          // "iSNDloaddll"
constexpr nfs::u32 kCapsName = 0x549f20;          // "SNDcaps"

/* Error(arguments...) as iSND's code calls it: in "win\sdriver.c",
 * `function`, `line`. */
void soundError(nfs::App* app, nfs::u32 function, nfs::u32 line,
                std::initializer_list<nfs::u32> arguments)
{
    put(app, kWhere, kSoundSource);
    put(app, kWhere + 4, function);
    put(app, kWhere + 8, line);
    arena::Words rest({});
    for (const nfs::u32* word = arguments.begin() + 1; word < arguments.end(); ++word)
        rest.word[rest.count++] = *word;
    ea::error(app, *arguments.begin(), rest);
}

/* iSNDloaddll's work: `result` 0, -11 for the wrong version.  The port's eacsnd is built in, so
 * loading it and finding its functions always succeed (the game's errors for them are not
 * reached). */
void loadSound(nfs::App* app, nfs::u32& result)
{
    result = 0xffffffff;
    put(app, kSoundModule, kLoaded);
    const nfs::u32 found = port::eacsndVersion(app);
    if (found != kSoundVersion)
    {
        // "EACSND.DLL VERSION MISMATCH. REQUIRED %i.%i, FOUND %i.%i."
        result = 0xfffffff5;
        soundError(app, kLoadName, 0x169,
                   {0x549d1c, 0x10, 3, nfs::u32(nfs::s32(found) >> 16), found & 0xffff});
        return;
    }
    port::eacsndKeepFunctions(app, kSoundLambdas);
    for (nfs::u32 slot = kSoundFunctions; slot < kSoundFunctions + 4 * kSoundFunctionCount; slot += 4)
        put(app, slot, kLoaded);
    result = 0;
}

}  // namespace

/* iSNDloaddll's core (0x4e1dd4): eacsnd.dll loaded, its version checked, the
 * game's functions handed it and its own looked up.  0 if it was already, -1
 * or -11 after the Error. */
nfs::u32 ea::soundDriverLoaded(nfs::App* app)
{
    nfs::u32 result = 0;
    if (at(app, kSoundModule) == 0)
        loadSound(app, result);
    return result;
}

/* SNDcaps's core (0x4e21b0): what the card can, as iSNDdirectcaps says for
 * the game's window, 0x10000 added if that is above 0; eacsnd loaded first,
 * and the tick on.  (The word its callers hand it, -1, it
 * never reads.) */
nfs::u32 ea::soundCaps(nfs::App* app)
{
    if (at(app, kSoundTick) == 0)
        put(app, kSoundTick, 1);
    ea::soundDriverLoaded(app);
    // The window, which the sound's export is handed.
    const nfs::u32 window = ea::acquireWindow(app);
    if (window == 0)
    {
        // "SNDcaps - MAIN WINDOW HANDLE IS INVALID."
        soundError(app, kCapsName, 0x22d, {0x549f28});
    }
    const nfs::u32 caps = arena::sound<isnd::kDirectCaps, &port::eacsnd::caps>(app, window);
    return nfs::s32(caps) > 0 ? caps | 0x10000 : caps;
}

/* Is3DSoundAvailable's core (0x40faf0): 1 if SNDcaps has 0x20000, else 0. */
nfs::u32 ea::threeDSoundAvailable(nfs::App* app)
{
    return (ea::soundCaps(app) & 0x20000) != 0 ? 1u : 0u;
}

/* audiofocushandler (0x4e1d48): `focus` nonzero, the game has the focus and the
 * sound is started for its window with kSoundOptions; zero, it is stopped.
 * Under the sound's lock.  What it gives back: the window for the
 * focus, else `focus`. */
nfs::u32 ea::audioFocusSet(nfs::App* app, nfs::u32 focus)
{
    os::locks::enter(app, at(app, kSoundLock));
    nfs::u32 result = focus;
    if (focus != 0)
    {
        const nfs::u32 window = ea::acquireWindow(app);
        result = window;
        if (window == 0)
        {
            // "audiofocushandler - MAIN WINDOW HANDLE IS INVALID."
            soundError(app, kFocusName, 0x124, {0x549c2c});
        }
        arena::sound<isnd::kDirectStart, &port::eacsnd::start>(app, at(app, kSoundOptions), window);
    }
    else
        arena::sound<isnd::kDirectStop, &port::eacsnd::stop>(app);
    os::locks::leave(app, at(app, kSoundLock));
    return result;
}

/* SoundServeHandler's core (0x4e2234): iSNDdirectserve under the sound's
 * lock.  (What its caller had left in its result register no caller reads.) */
void ea::soundServed(nfs::App* app)
{
    os::locks::enter(app, at(app, kSoundLock));
    arena::sound<isnd::kDirectServe, &port::eacsnd::serve>(app);
    os::locks::leave(app, at(app, kSoundLock));
}

/* The four of the lambdas iSNDloaddll hands eacsnd (kSoundLambdas) that the
 * port's eacsnd calls, each to the game's own function behind it: stdcall.
 * eacsnd calls them as C++ (isnd_calls.h). */

/* AcquireSoundDataLambda's (0x4e1a24): (buffer, frames), the mix. */
nfs::u32 acquireSoundDataOf(nfs::App* app, nfs::u32 buffer,
                                             nfs::u32 frames)
{
    // 0x500864, the mix.
    port::mixFrames(app, buffer, nfs::s32(frames));
    return 0u;
}

/* StopSoundBufferLambda's (0x4e1a00): (buffer). */
nfs::u32 stopSoundBufferOf(nfs::App* app, nfs::u32 buffer)
{
    // 0x4ffb64, iSNDfreechan.
    return nfs::u32(port::freeVoice(app, nfs::s32(buffer)));
}

/* AcquireSoundBufferPositionLambda's (0x4e1a0c): (three words, the last
 * where the position goes). */
nfs::u32 acquireSoundBufferPositionOf(nfs::App* app, nfs::u32 first,
                                                       nfs::u32 second, nfs::u32 position)
{
    // 0x4ffce0.
    return nfs::u32(port::bufferPositioned(app, first, second, position));
}

/* TickSoundLambda's (0x4e1adc): the game's 100 Hz tick (kSoundTick).  The word
 * is 0 until SNDcaps or iSNDloaddll sets it to 1 (the tick is on), and nothing else
 * writes it: the tick is the library's own, port::tickSoundFrom.  Nobody reads its result: 0. */
nfs::u32 tickSoundOf(nfs::App* app)
{
    if (at(app, kSoundTick) != 0)
        port::tickSoundFrom(app);
    return 0u;
}

/* ---- THRASH, the game's side ---- */

namespace
{

constexpr nfs::u32 kRendererModule = 0x564a6c;
constexpr nfs::u32 kRendererIs3dfx = 0x564410;  // THRASH_about's record starts "XFD3"
constexpr nfs::u32 kThrashVersion = 0x68;       // 104, what THRASH_about must say

}  // namespace

/* THRASH_opendll (0x4f8390): the renderer's name -- from the game's table, "voodoo2a.dll" -- loaded
 * (the port's driver is the only one there is, and it always loads; thrash::kLoaded is the port's flag
 * for its 34 functions), state 0x1f set to 104, and THRASH_about asked whether it is 3dfx's and of
 * version 104.  1 if it loaded and is (or will not say), else 0, after a
 * Message when it is not. */
nfs::u32 ea::thrashOpened(nfs::App* app, nfs::u32 name)
{
    // The port has one driver, voodoo2a.dll; any other name is a library it does not have.
    put(app, kRendererModule, strcasecmp(arena::text(app, name), "voodoo2a.dll") == 0 ? 1 : 0);
    nfs::u32 opened = 0;
    if (at(app, kRendererModule) != 0)
    {
        // The game kept a pointer to each of the 34 exports; the port's driver is called directly, so a flag says it loaded.
        put(app, thrash::kLoaded, 1);
        opened = 1;
    }
    put(app, kRendererIs3dfx, 0);
    if (opened)
    {
        port::driver::setState(app, 0x1f, kThrashVersion);
        if (const nfs::u32 record = port::driver::about(app))
        {
            if (at(app, record) == 0x33444658)  // "XFD3"
                put(app, kRendererIs3dfx, 1);
            const nfs::u32 version = at(app, record + 8);
            if (version != kThrashVersion)
            {
                // "THRASH_opendll - DRIVER VERSION MISMATCH. LIBRARY WANTS 104. YOUR MODULE IS %d..."
                printed(app, 0x54d67c, arena::Words({version}));
                opened = 0;
            }
        }
    }
    return opened;
}

/* The game's fill (0x4e0721; 0x4e0716 spreads bl over ebx first, 0x4e070c
 * fills with zeros), EA's, not the runtime's memset: `count` bytes at `at` from the pattern --
 * up to an 8-byte boundary a byte, a word and a dword at a time, then 32 and 8
 * bytes at a time (as doubles when its two low bytes are one value other than
 * 0xff), then what is left.  The result is where it ends: past the bytes -- but for a last odd
 * one, which it ends on. */
namespace
{

/* The fill itself; `write` false only works out where it would end (the result). */
nfs::u32 fillRun(nfs::u8* memory, nfs::u32 at, nfs::s32 left, nfs::u32 pattern, bool write)
{
    auto put = [&](nfs::u32 bytes) {
        if (write)
            std::memcpy(memory + at, &pattern, bytes);
        at += bytes;
    };
    if (at & 7)
    {
        if ((at & 1) && left >= 1)
        {
            put(1);
            left -= 1;
        }
        if ((at & 2) && left >= 2)
        {
            put(2);
            left -= 2;
        }
        if ((at & 4) && left >= 4)
        {
            put(4);
            left -= 4;
        }
    }
    if (left >= 0)
    {
        // Eight bytes at a time: the pattern twice, as the dwords store it --
        // or, bl and bh alike and not 0xff, as a double the x87 loads from
        // the pattern pushed twice and stores (fld qword, fst qword), which
        // makes a signalling NaN of it quiet.
        nfs::u8 unit[8];
        std::memcpy(unit, &pattern, 4);
        std::memcpy(unit + 4, &pattern, 4);
        const bool x87 = (pattern & 0xff) != 0xff && (pattern & 0xff) == (pattern >> 8 & 0xff);
        if (x87)
        {
            // fld qword, and each fst qword stores the double it holds: a local here.
            double loaded;
            std::memcpy(&loaded, unit, 8);
            const double stored = double(nfs::Float(loaded));
            std::memcpy(unit, &stored, 8);
        }
        // 32 at a time: sub edx, 0x20 until it goes negative; then 8 at a time
        left -= 0x20;
        if (left >= 0)
        {
            // one fill for the whole run of 32-byte blocks
            const nfs::u32 blocks = nfs::u32(left) / 0x20 + 1;
            nfs::u8* to = write ? memory + at : nullptr;
            for (nfs::u32 i = 0; write && i < blocks * 4; ++i)
                std::memcpy(to + i * 8, unit, 8);
            at += blocks * 0x20;
            left -= nfs::s32(blocks * 0x20);
        }
        left += 0x18;
        while (left >= 0)
        {
            if (write)
                std::memcpy(memory + at, unit, 8);
            at += 8;
            left -= 8;
        }
        left += 8;
        if (left != 0)
        {
            if (left & 4)
                put(4);
            if (left & 2)
                put(2);
            if (left & 1)
            {
                if (write)
                    memory[at] = nfs::u8(pattern);  // the last byte: the end not moved past it
            }
        }
    }
    return at;
}

}  // namespace

/* 0x4e0721's core: `count` bytes at `at` of the pattern; where the fill stopped. */
nfs::u32 ea::fillPattern(nfs::App* app, nfs::u32 at, nfs::u32 count, nfs::u32 pattern)
{
    return fillRun(&app->getMemory<nfs::u8>(0), at, nfs::s32(count), pattern, true);
}

/* The fill's bytes when all four of the pattern are one value: each step, the
 * alignment's, the 32 and 8 at a time and the tail's, writes that value, and
 * the steps together cover the count exactly -- the x87's load and store change
 * no such double (a NaN would need 0xff, which takes the dwords' path).  A count
 * with its top bit set fills nothing, as the fill's signed tests have it. */
nfs::u32 ea::clearBytes(nfs::App* app, nfs::u32 at, nfs::u32 count)
{
    if (nfs::s32(count) > 0)
        std::memset(placeOf(app, at), 0, count);
    return fillRun(nullptr, at, nfs::s32(count), 0, false);  // where the fill stopped
}

void ea::fillBytes(nfs::App* app, nfs::u32 at, nfs::u32 count, nfs::u32 value)
{
    if (nfs::s32(count) > 0)
        std::memset(placeOf(app, at), int(value & 0xff), count);
}

/* Message (0x4df6c0) of `format` alone; what it gives back. */
nfs::u32 ea::messageOf(nfs::App* app, nfs::u32 format)
{
    return printed(app, format, arena::Words({}));
}

/* Error (0x401010); `ifBusy` is what it gives back when another error is under way; what it gives back when it returns. */
nfs::u32 ea::errorLeaves(nfs::App* app, nfs::u32 ifBusy, nfs::u32 format,
                                          arena::Words words)
{
    return errorOf(app, ifBusy, format, words);
}

/* Error (0x401010), cdecl (format, ...). */
void ea::error(nfs::App* app, nfs::u32 format, arena::Words words)
{
    errorOf(app, 0, format, words);
}

}  // namespace nfs3hp
