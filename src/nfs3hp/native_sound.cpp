#include <nfs3hp.h>
#include "isnd_calls.h"
#include "audio_probe.h"
#include <lib/memmap.h>
#include <SDL3/SDL.h>
#include <atomic>
#include <cstring>
#include <initializer_list>
#include <mutex>

/* The game's sound driver, eacsnd.dll, native and straight into SDL.
 *
 * eacsnd is the iSNDdirect* half of EA's SND library: the game (nfs3.exe) does
 * all the mixing -- the samples, the engine, the music stream, volume, pan and
 * pitch -- and the DLL only feeds what it mixes to DirectSound.  Its exports go
 * to the game through GetProcAddress (iSNDloaddll, pointers at 0x9ef61c..), and
 * of them only four do anything here -- this file's, bound
 * to the exports of those names, eacsnd having no game's code:
 *
 * - iSNDdirectcaps: the formats the card plays.  Ours plays stereo 16-bit at
 *   every rate, 0x3e08, as eacsnd worked out from our DirectSound -- and says
 *   it has 3D buffers (0x20000), so that Audio offers the game's 3D setup.
 *   It makes none (create3d below gives no slot), and the game, as it does on
 *   a card that made none, plays the 3D banks through its mixer; there the
 *   port's head model renders the placed voices for headphones
 *   (port_snd_binaural.h).
 * - iSNDdirectstart(flags, window): the rate and format the game picked from
 *   those (22050 Hz, stereo, 16-bit).
 * - iSNDdirectserve: called by the game's sound thread (0x48ec40), woken by
 *   its timer (0x48ed30) and inside its critical section [0xa09b04].  eacsnd
 *   read DirectSound's play cursor, worked out how far ahead to write and had
 *   the game mix that much into the buffer: the mixer, the first function
 *   iSNDdirectsetfunctions was given ([0xa3c104], 0x4e1a24, stdcall buffer and
 *   frames), with the game's 100 Hz tick ([0xa3c114], 0x4e1adc) between every
 *   hundredth of a second of frames -- the clock MAD movies and SNDstreampurge
 *   ([0xa09afc]) keep time by.
 * - iSNDdirectstop.
 *
 * Here serve has the game mix into a buffer of arena memory of our own and puts
 * that on an SDL audio stream, which converts it to the phone's rate: no
 * DirectSound, no ring buffer for SDL's thread to copy out of.  How far ahead
 * it keeps the stream is eacsnd's 20 ms to begin with, or two of the device's
 * buffers where those are longer, raised by what the device found missing
 * whenever it ran dry -- serve on time, or late by a pause the game's sound
 * thread takes now and then, which the stream then has to bridge -- and
 * lowered again when that does not come back (lowerAhead).
 *
 * Each is here as C++ with its words and its result (port::eacsnd,
 * isnd_calls.h), what native code calls through the game's pointer to it, and
 * as the export, a thin wrapper of it.  The mixer and the tick are called
 * through eacsnd's pointers to them, arena::sound: as C++ when they lead to
 * native_game.cpp's natives.
 *
 * eacsnd's twelve other exports -- the version, the game's functions,
 * recording, the 3D buffers -- are native in port_snd_isnd.cpp.  start never
 * makes DirectSound or asks for 3D buffers, so create3d gives the game none,
 * and vol, rate and pos3d only store what they are given while eacsnd's
 * DirectSound flag [0xa3c0b0] is 0, which nothing here sets. */

namespace nfs3hp
{

namespace
{

constexpr nfs::u32 kCaps = isnd::kCapsKept;          // iSNDdirectcaps's answer, kept; -1 until asked
// 0x23e08: stereo 16-bit at every rate, and 3D (the setup offered; no buffers made).
constexpr nfs::u32 kCapsValue = isnd::kCaps16BitStereo | isnd::kCapsAnyRate | isnd::kCaps3dBuffers;
constexpr nfs::u32 kMixFrames = 0x4000;      // the most mixed at once: 0.37 s at 44100 Hz

struct Sound
{
    std::mutex lock;                    // the device and stream, against start and stop on other threads
    SDL_AudioDeviceID device = 0;
    SDL_AudioStream* stream = nullptr;
    SDL_AudioSpec format{};
    bool started = false;
    nfs::u32 frameBytes = 4;
    nfs::u32 rate = 22050;

    nfs::MemMap* mixMap = nullptr;    // the arena memory the game mixes into

    /* How far ahead the stream is kept, in frames, and what the device found
     * missing since serve last looked, in bytes (SDL's thread adds to it). */
    nfs::u32 ahead = 0;
    nfs::u32 aheadLeast = 0;
    nfs::u32 aheadMost = 0;
    nfs::u32 aheadLateMost = 0;     // the most a late serve may raise it to
    nfs::u32 deviceFrames = 0;      // the device's buffer, in the game's frames
    std::atomic<int> missing{0};
    Uint64 lastServe = 0;

    /* The write-ahead's way back down (lowerAhead): when the quiet time it
     * looks at began, the least the stream held at a serve in it, in frames,
     * and how long it has to last; when the write-ahead was last lowered (0:
     * not since the last dry run or stall). */
    Uint64 quietFrom = 0;
    nfs::u32 quietLeast = 0;
    Uint64 quietFor = SDL_NS_PER_SECOND * 10;
    Uint64 loweredAt = 0;

    /* eacsnd's count to the next tick (0xa33910): frames left before it,
     * ticks since start, frames those ticks stand for. */
    int toTick = 0;
    nfs::u32 ticks = 0;
    nfs::u32 tickFrames = 0;

    /* The device's true rate, measured (rateCheck): what the stream held after
     * the last serve put frames on it (-1 for nothing to go by), the frames the
     * device took since the window began and when that was; the last window's
     * share of its rate it played (0 for none yet); the correction the stream
     * runs at for it. */
    long long heldAfter = -1;
    Uint64 windowStart = 0;
    nfs::u32 windowFrames = 0;
    double lastShare = 0.0;
    double correction = 1.0;
    bool rateLogged = false;

    /* The probe (startAudioProbe): the device opened as the port starts, before
     * the game, and each of the device's buffers taken -- when, and the device's
     * frames taken up to it, on SDL's audio thread -- until the game's sound
     * starts and the rate is worked out from them (finishProbe). */
    static constexpr int kProbeMost = 512;
    Uint64 probeStart = 0;
    bool probing = false;
    std::atomic<int> probeCount{0};
    Uint64 probeTimes[kProbeMost]{};
    uint64_t probeFrames[kProbeMost]{};
    uint64_t probeTaken = 0;
};

Sound& sound()
{
    static Sound* s = new Sound;
    return *s;
}

/* On SDL's audio thread, with the stream locked: what it wanted beyond what was
 * queued is what ran dry. */
void SDLCALL streamWanted(void* userdata, SDL_AudioStream*, int additional, int)
{
    Sound* s = static_cast<Sound*>(userdata);
    if (additional > 0)
        s->missing.fetch_add(additional, std::memory_order_relaxed);
}

void closeDevice(Sound& s)
{
    if (s.stream)
        SDL_DestroyAudioStream(s.stream);
    if (s.device)
        SDL_CloseAudioDevice(s.device);
    s.stream = nullptr;
    s.device = 0;
}

/* The device's buffer NFS_AUDIO_FRAMES asks for, in its own frames (480 is
 * 10 ms at 48000 Hz), to measure on a phone how short one it can take; 0,
 * unset: SDL's choice, 20 ms on Android. */
int framesAsked()
{
    const char* asked = SDL_getenv("NFS_AUDIO_FRAMES");
    const int frames = asked ? SDL_atoi(asked) : 0;
    return frames >= 64 && frames <= 4096 ? frames : 0;
}

/* The device as the port opens it: 16-bit stereo at the phone's own rate
 * (NFS_AUDIO_RATE, from AudioManager) -- a device at any other rate is
 * resampled by Android, off its low-latency path. */
SDL_AudioSpec outputSpec()
{
    SDL_AudioSpec output{SDL_AUDIO_S16, 2, 22050};
    const char* nativeRate = SDL_getenv("NFS_AUDIO_RATE");
    const int phoneRate = nativeRate ? SDL_atoi(nativeRate) : 0;
    if (phoneRate >= 8000 && phoneRate <= 192000)
        output.freq = phoneRate;
    return output;
}

/* The rate the device says it runs at, once it is open. */
int saidRate(const Sound& s)
{
    SDL_AudioSpec opened{};
    int frames = 0;
    return SDL_GetAudioDeviceFormat(s.device, &opened, &frames) ? opened.freq : 0;
}

/* On SDL's audio thread, each of the device's buffers as it is taken: when, and
 * the frames taken so far. */
void SDLCALL probeTaken(void* userdata, const SDL_AudioSpec* spec, float*, int bytes)
{
    Sound* s = static_cast<Sound*>(userdata);
    const int i = s->probeCount.load(std::memory_order_relaxed);
    if (i >= Sound::kProbeMost || spec->channels <= 0)
        return;
    s->probeTaken += uint64_t(bytes) / (sizeof(float) * uint64_t(spec->channels));
    s->probeTimes[i] = SDL_GetTicksNS();
    s->probeFrames[i] = s->probeTaken;
    s->probeCount.store(i + 1, std::memory_order_release);
}

/* The probe's result: the device's frames a second, the slope of its frames
 * taken against the time by least squares, over its buffers after the first
 * 150 ms (a device takes its first ones at once, to fill itself); 0 with less
 * than 300 ms or 6 buffers of those.  Where two buffers are further apart than
 * three of them last at `said`, the rate the device says -- three are all it
 * has in hand -- the phone paused, which would bend the line: it then begins
 * again three buffers on, or after the last of those it takes at once, with the
 * device full. */
double probeRate(const Sound& s, int count, int said)
{
    if (count < 2)
        return 0.0;
    const Uint64 from = s.probeTimes[0] + SDL_NS_PER_MS * 150;
    int first = 0;
    while (first < count && s.probeTimes[first] < from)
        ++first;
    const Uint64 most = 3 * s.probeFrames[0] * SDL_NS_PER_SECOND;
    for (int i = first; i < count; ++i)
        if ((s.probeTimes[i] - s.probeTimes[i - 1]) * Uint64(said) > most)
            for (first = i + 3; first < count && 2 * (s.probeTimes[first] - s.probeTimes[first - 1]) * Uint64(said)
                                                     < s.probeFrames[0] * SDL_NS_PER_SECOND;)
                ++first;
    const int n = count - first;
    if (n < 6 || s.probeTimes[count - 1] - s.probeTimes[first] < SDL_NS_PER_MS * 300)
        return 0.0;
    double mt = 0.0, mf = 0.0;
    for (int i = first; i < count; ++i)
    {
        mt += double(s.probeTimes[i] - s.probeTimes[first]) / double(SDL_NS_PER_SECOND);
        mf += double(s.probeFrames[i] - s.probeFrames[first]);
    }
    mt /= n;
    mf /= n;
    double tt = 0.0, tf = 0.0;
    for (int i = first; i < count; ++i)
    {
        const double t = double(s.probeTimes[i] - s.probeTimes[first]) / double(SDL_NS_PER_SECOND) - mt;
        tt += t * t;
        tf += t * (double(s.probeFrames[i] - s.probeFrames[first]) - mf);
    }
    return tt > 0.0 ? tf / tt : 0.0;
}

/* The correction the stream runs at for a device that plays `share` of the rate
 * it says: within 2% it is taken at its word. */
double correctionFor(double share)
{
    if (share <= 0.0 || SDL_fabs(share - 1.0) < 0.02)
        return 1.0;
    const double correction = 1.0 / share;
    return correction < 0.6 || correction > 1.6 ? 1.0 : correction;
}

/* The probe ended as the game's sound starts: waited for until its buffers
 * give a rate (mostly within half a second of its start, 1.5 s at most), its
 * callback taken off, the device's true rate worked out and the correction set
 * from it -- for the one mix-up phones make, 44100 and 48000, by its exact
 * ratio.  Any other share is sooner a measurement gone wrong, and is left to
 * rateCheck. */
void finishProbe(Sound& s)
{
    s.probing = false;
    const Uint64 deadline = s.probeStart + SDL_NS_PER_MS * 1500;
    const int said = saidRate(s);
    for (;;)
    {
        const int count = s.probeCount.load(std::memory_order_acquire);
        if (count > 1 && probeRate(s, count, said) > 0.0)
            break;
        if (SDL_GetTicksNS() >= deadline || count >= Sound::kProbeMost)
            break;
        SDL_Delay(5);
    }
    SDL_SetAudioPostmixCallback(s.device, nullptr, nullptr);
    const int count = s.probeCount.load(std::memory_order_acquire);
    const double perSecond = probeRate(s, count, said);
    const Uint64 waited = SDL_GetTicksNS() - s.probeStart;
    if (perSecond <= 0.0 || said <= 0)
    {
        SDL_Log("[SND] probe: too few of the device's buffers in a row (%d in %u ms), its rate taken at its word",
                count, unsigned(waited / SDL_NS_PER_MS));
        return;
    }
    const double share = perSecond / double(said);
    s.correction = 1.0;
    for (const double exact : {44100.0 / 48000.0, 48000.0 / 44100.0})
        if (SDL_fabs(share / exact - 1.0) < 0.025)
            s.correction = 1.0 / exact;
    const bool odd = s.correction == 1.0 && SDL_fabs(share - 1.0) >= 0.02;
    SDL_Log("[SND] probe: the device plays %.0f of its %d Hz (%.4f%s), %d buffers in %u ms: the stream fed %.4f as "
            "fast", perSecond, said, share, odd ? ", neither 44100 nor 48000: not trusted" : "", count,
            unsigned(waited / SDL_NS_PER_MS), s.correction);
}

/* The device, and a stream from the game's format to it.  The device the probe
 * opened is the one, its rate worked out first; a device opened again (another
 * format) keeps the correction found. */
bool openDevice(Sound& s, const SDL_AudioSpec& game)
{
    if (s.stream && s.format.format == game.format && s.format.channels == game.channels
        && s.format.freq == game.freq)
        return true;
    if (s.probing && s.device)
        finishProbe(s);
    else
    {
        closeDevice(s);
        SDL_AudioSpec output = outputSpec();
        s.device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &output);
        if (!s.device)
        {
            SDL_Log("[SND] no output: %s", SDL_GetError());
            return false;
        }
    }
    SDL_PauseAudioDevice(s.device);
    SDL_AudioSpec output = outputSpec();
    s.stream = SDL_CreateAudioStream(&game, &output);
    if (!s.stream || !SDL_SetAudioStreamGetCallback(s.stream, &streamWanted, &s)
        || !SDL_BindAudioStream(s.device, s.stream))
    {
        SDL_Log("[SND] no stream: %s", SDL_GetError());
        closeDevice(s);
        return false;
    }
    s.format = game;
    SDL_AudioSpec opened{};
    int frames = 0;
    s.deviceFrames = 0;
    if (SDL_GetAudioDeviceFormat(s.device, &opened, &frames) && frames > 0 && opened.freq > 0)
        s.deviceFrames = nfs::u32(uint64_t(frames) * nfs::u32(game.freq) / nfs::u32(opened.freq));
    if (frames > 0)
        SDL_Log("[SND] native: the game's %d Hz %d-bit %s to %d Hz, %d frames a buffer", game.freq,
                int(SDL_AUDIO_BITSIZE(game.format)), game.channels == 2 ? "stereo" : "mono", opened.freq,
                frames);
    SDL_SetAudioStreamFrequencyRatio(s.stream, float(s.correction));
    return true;
}

/* The device's true rate, from what it takes, once the game plays -- the probe
 * found it before the first sound; this one follows a device changed under the
 * game (a headset connected): some phones' drivers say one rate
 * and play at another (48000 said, 44100 played), and every sound then comes
 * out that much lower or higher.  Over windows of 4 s, the game's frames the
 * device took -- what the stream held after the last serve, less what it holds
 * now, and what it found missing -- against the time; two windows in a row
 * agreeing on a rate more than 2% off the one it runs at, the stream is set to
 * feed it at its true rate.  A stall -- the game busy, the app in the
 * background -- starts the window again. */
void rateCheck(Sound& s, nfs::u32 queued, int missingBytes, bool stalled, Uint64 now)
{
    constexpr Uint64 kWindow = SDL_NS_PER_SECOND * 4;
    if (stalled || s.heldAfter < 0)
    {
        s.windowStart = now;
        s.windowFrames = 0;
        return;
    }
    const long long taken = s.heldAfter - (long long)queued + missingBytes / int(s.frameBytes);
    if (taken > 0)
        s.windowFrames += nfs::u32(taken);
    const Uint64 span = now - s.windowStart;
    if (span < kWindow)
        return;
    const double perSecond = double(s.windowFrames) * double(SDL_NS_PER_SECOND) / double(span);
    /* The share of its rate the device plays: the stream feeds it the game's
     * frames `correction` as fast, and it takes share times that.  The
     * device's own, whatever the correction: the correction that answers it is
     * 1 / share. */
    const double share = perSecond / (double(s.rate) * s.correction);
    s.windowStart = now;
    s.windowFrames = 0;
    const bool agreed = s.lastShare > 0.0 && SDL_fabs(share / s.lastShare - 1.0) < 0.01;
    s.lastShare = share;
    if (!s.rateLogged)
    {
        s.rateLogged = true;
        SDL_Log("[SND] the device plays %.4f of its rate (%.0f of the game's %u frames a second)", share,
                perSecond, s.rate);
    }
    if (!agreed)
        return;
    const double correction = correctionFor(share);
    if (SDL_fabs(correction / s.correction - 1.0) < 0.02)
        return;
    {
        std::lock_guard<std::mutex> guard(s.lock);  // a movie's thread reads it (movieSoundDevice)
        s.correction = correction;
    }
    s.lastShare = 0.0;
    SDL_SetAudioStreamFrequencyRatio(s.stream, float(s.correction));
    SDL_Log("[SND] the device plays %.4f of its rate: the stream fed %.4f as fast from now", share,
            s.correction);
}

/* port: the write-ahead lowered again after the pause it was raised for, or one
 * hitch would leave the sound that much behind the picture for good.  After a
 * quiet time, 10 s with no dry run or stall, it goes down 16 frames every
 * 100 ms, for as long as the least the stream held in that time leaves room for
 * one more of the device's buffers and 5 ms, and not below aheadLeast; then the
 * next quiet time begins.  A dry run within a minute of a lowering: the phone
 * pauses more often than the quiet time shows, so that is doubled, up to 80 s,
 * for the next pause to fall into it.  A device that takes nothing, paused with
 * the app away in a network game, shows no quiet: the time begins again. */
void lowerAhead(Sound& s, nfs::u32 queued, bool ranDry, bool stalled, Uint64 now)
{
    constexpr nfs::u32 kStep = 16;
    if (ranDry || stalled)
    {
        if (ranDry && s.loweredAt != 0 && now - s.loweredAt < SDL_NS_PER_SECOND * 60
            && s.quietFor < SDL_NS_PER_SECOND * 80)
            s.quietFor *= 2;
        s.loweredAt = 0;
        s.quietFrom = now;
        s.quietLeast = ~0u;
        return;
    }
    if (queued < s.quietLeast)
        s.quietLeast = queued;
    if (now - s.quietFrom < s.quietFor)
        return;
    if (s.ahead <= s.aheadLeast || s.quietLeast < s.deviceFrames + s.rate / 200 + kStep)
    {
        if (s.loweredAt > s.quietFrom)
            SDL_Log("[SND] no pause for %u s: %u frames ahead (%u ms) from now",
                    unsigned(s.quietFor / SDL_NS_PER_SECOND), s.ahead, s.ahead * 1000 / s.rate);
        s.quietFrom = now;
        s.quietLeast = ~0u;
        return;
    }
    if (now - s.loweredAt < SDL_NS_PER_MS * 100)
        return;
    if (queued > s.ahead)
    {
        s.quietFrom = now;
        s.quietLeast = ~0u;
        return;
    }
    s.ahead -= kStep;
    s.quietLeast -= kStep;
    s.loweredAt = now;
}

}  // namespace

/* As the port starts, right after SDL_Init and long before the game's first
 * sound or frame: the device opened and playing silence, each buffer it takes
 * noted, so that by the game's sound start its true rate is known (finishProbe)
 * -- the game's load takes longer than the half second that needs. */
void startAudioProbe()
{
    Sound& s = sound();
    std::lock_guard<std::mutex> guard(s.lock);
    if (s.device)
        return;
    if (framesAsked() > 0)
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, SDL_getenv("NFS_AUDIO_FRAMES"));
    SDL_AudioSpec output = outputSpec();
    s.device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &output);
    if (!s.device)
    {
        SDL_Log("[SND] probe: no output: %s", SDL_GetError());
        return;
    }
    s.probeCount.store(0, std::memory_order_relaxed);
    s.probeTaken = 0;
    s.probeStart = SDL_GetTicksNS();
    if (!SDL_SetAudioPostmixCallback(s.device, &probeTaken, &s))
    {
        SDL_Log("[SND] probe: %s", SDL_GetError());
        return;  // the device stays, its rate taken at its word
    }
    s.probing = true;
    SDL_ResumeAudioDevice(s.device);
}

namespace port
{
namespace eacsnd
{

/* iSNDdirectcaps(window): the formats, as eacsnd's 0xa32c28 found them on
 * our DirectSound, kept where it kept them. */
u32 caps(App* app, u32)
{
    app->getMemory<nfs::u32>(kCaps) = kCapsValue;
    return kCapsValue;
}

/* iSNDdirectstart(flags, window): the rate in the second byte of the flags,
 * the format in the first, as 0xa33150 reads them.  0, or -1 for none or
 * no device. */
u32 start(App*, u32 flags, u32)
{
    nfs::u32 rate = 0;
    if (flags & isnd::kCaps22050)
        rate = 22050;
    else if (flags & isnd::kCaps16000)
        rate = 16000;
    else if (flags & isnd::kCaps32000)
        rate = 32000;
    else if (flags & isnd::kCaps44100)
        rate = 44100;
    else if (flags & isnd::kCaps11025)
        rate = 11025;
    SDL_AudioSpec game{};
    if (flags & isnd::kCaps16BitStereo)
        game = {SDL_AUDIO_S16, 2, 0};
    else if (flags & isnd::kCaps8BitStereo)
        game = {SDL_AUDIO_U8, 2, 0};
    else if (flags & isnd::kCaps16BitMono)
        game = {SDL_AUDIO_S16, 1, 0};
    else if (flags & isnd::kCaps8BitMono)
        game = {SDL_AUDIO_U8, 1, 0};
    game.freq = int(rate);
    if (rate == 0 || game.channels == 0)
    {
        SDL_Log("[SND] start: no rate or format in 0x%x", flags);
        return nfs::u32(-1);
    }

    Sound& s = sound();
    std::lock_guard<std::mutex> guard(s.lock);
    if (!openDevice(s, game))
        return nfs::u32(-1);
    if (!s.mixMap)
        s.mixMap = new nfs::MemMap(kMixFrames * 4);
    SDL_ClearAudioStream(s.stream);
    const bool otherRate = s.rate != rate;
    s.rate = rate;
    s.frameBytes = nfs::u32(SDL_AUDIO_BYTESIZE(game.format) * game.channels);
    /* eacsnd's write-ahead on a card that is not emulated: 20 ms, in whole
     * 16-frame steps -- or two of the device's buffers, where a device asks
     * for more at a time than that and would run dry on every one of them, or
     * where NFS_AUDIO_FRAMES set them, to measure with less than 20 ms; the
     * most, a quarter of a second, and a late serve's 120 ms. */
    s.aheadMost = (rate / 4) & ~0xfu;
    s.aheadLateMost = (rate * 120 / 1000) & ~0xfu;
    s.aheadLeast = framesAsked() > 0 && s.deviceFrames > 0 ? 0 : (rate * 20 / 1000) & ~0xfu;
    const nfs::u32 twoBuffers = (2 * s.deviceFrames + 0xf) & ~0xfu;
    if (twoBuffers > s.aheadLeast)
        s.aheadLeast = twoBuffers < s.aheadMost ? twoBuffers : s.aheadMost;
    if (otherRate || s.ahead < s.aheadLeast || s.ahead > s.aheadMost)
        s.ahead = s.aheadLeast;
    SDL_Log("[SND] write-ahead from %u frames (%u ms), the device's buffer %u", s.ahead, s.ahead * 1000 / rate,
            s.deviceFrames);
    s.missing.store(0, std::memory_order_relaxed);
    s.lastServe = 0;
    s.toTick = 0;
    s.ticks = 0;
    s.tickFrames = 0;
    s.heldAfter = -1;
    s.lastShare = 0.0;
    s.started = true;
    SDL_ResumeAudioDevice(s.device);
    return 0;
}

/* iSNDdirectstop().  The device stays open for the next start.  0. */
u32 stop(App*)
{
    Sound& s = sound();
    std::lock_guard<std::mutex> guard(s.lock);
    s.started = false;
    if (s.device)
        SDL_PauseAudioDevice(s.device);
    if (s.stream)
        SDL_ClearAudioStream(s.stream);
    return 0;
}

}  // namespace eacsnd
}  // namespace port

namespace
{

/* The game mixes frames into buffer, with its tick between every hundredth of
 * a second of them, as 0xa33910 has it do: the frames to the next tick worked
 * out from the ticks so far, so none drift.  Both through eacsnd's pointers to
 * them (arena::sound). */
void mixFrames(nfs::App* app, Sound& s, nfs::u32 buffer, nfs::u32 frames)
{
    while (frames > 0)
    {
        if (s.toTick <= 0)
        {
            ++s.ticks;
            arena::sound<isnd::kFunctionTick, &tickSoundOf>(app);
            const nfs::u32 due = nfs::u32(uint64_t(s.ticks) * s.rate / 100) - s.tickFrames;
            s.toTick = int(due & 0xffffff0);
            s.tickFrames += nfs::u32(s.toTick);
            if (s.ticks > 30000)
            {
                s.ticks = 0;
                s.tickFrames = 0;
            }
            if (s.toTick <= 0)
                continue;
        }
        const nfs::u32 now = frames < nfs::u32(s.toTick) ? frames : nfs::u32(s.toTick);
        s.toTick -= int(now);
        arena::sound<isnd::kFunctionMix, &acquireSoundDataOf>(app, buffer, now);
        frames -= now;
        buffer += now * s.frameBytes;
    }
}

}  // namespace

namespace port
{
namespace eacsnd
{

/* iSNDdirectserve(): the stream topped up to its write-ahead.  The
 * game's sound thread comes every 10 to 16 ms; one that ran dry raises the
 * write-ahead by what was missing.  Late by more than 60 ms, it paused: the
 * write-ahead has to bridge such a pause if it comes again, so it is raised to
 * the pause's length, up to 120 ms.  Late by more than 150 ms, the game was
 * busy elsewhere -- a race loading -- and that leaves it be, or one load would
 * put the sound that much behind.  lowerAhead brings it down again when the
 * pauses do not come back.  0. */
u32 serve(App* app)
{
    Sound& s = sound();
    SDL_AudioStream* stream;
    {
        std::lock_guard<std::mutex> guard(s.lock);
        if (!s.started || !s.stream || !s.mixMap)
            return 0;
        stream = s.stream;
    }

    const Uint64 now = SDL_GetTicksNS();
    const Uint64 gap = s.lastServe == 0 ? 0 : now - s.lastServe;
    // The first serve finds it empty; a stall is none of the write-ahead's.
    const bool stalled = s.lastServe == 0 || gap > SDL_NS_PER_MS * 150;
    const bool late = gap > SDL_NS_PER_MS * 60;
    s.lastServe = now;
    const int missing = s.missing.exchange(0, std::memory_order_relaxed);
    const nfs::u32 most = late ? s.aheadLateMost : s.aheadMost;
    if (missing > 0 && !stalled && s.ahead < most)
    {
        nfs::u32 wanted = s.ahead + nfs::u32(missing) / s.frameBytes;
        if (late)
        {
            const nfs::u32 pause = nfs::u32(gap * s.rate / SDL_NS_PER_SECOND);
            if (pause > wanted)
                wanted = pause;
        }
        wanted = (wanted + 0xf) & ~0xfu;
        s.ahead = wanted < most ? wanted : most;
        SDL_Log("[SND] the device ran dry by %d frames%s: %u frames ahead (%u ms) from now",
                missing / int(s.frameBytes), late ? " after a pause" : "", s.ahead, s.ahead * 1000 / s.rate);
    }

    const int queuedBytes = SDL_GetAudioStreamQueued(stream);
    const nfs::u32 queued = queuedBytes > 0 ? nfs::u32(queuedBytes) / s.frameBytes : 0;
    rateCheck(s, queued, missing, stalled, now);
    lowerAhead(s, queued, missing > 0 && !stalled, stalled, now);
    s.heldAfter = queued;
    if (queued >= s.ahead)
        return 0;
    nfs::u32 frames = (s.ahead - queued) & ~0xfu;
    if (frames > kMixFrames)
        frames = kMixFrames;
    if (frames == 0)
        return 0;

    const nfs::u32 buffer = s.mixMap->getBlockStart();
    std::memset(&app->getMemory<nfs::u8>(buffer), 0, frames * s.frameBytes);
    mixFrames(app, s, buffer, frames);

    std::lock_guard<std::mutex> guard(s.lock);
    if (s.started && s.stream == stream)
    {
        SDL_PutAudioStreamData(stream, &app->getMemory<nfs::u8>(buffer), int(frames * s.frameBytes));
        s.heldAfter = (long long)queued + frames;
    }
    return 0;
}

}  // namespace eacsnd
}  // namespace port

}

namespace nfs3hp
{

SDL_AudioDeviceID movieSoundDevice(SDL_AudioSpec& output, float& ratio)
{
    Sound& s = sound();
    std::lock_guard<std::mutex> guard(s.lock);
    output = outputSpec();
    ratio = float(s.correction);
    return s.device;
}

}  // namespace nfs3hp
