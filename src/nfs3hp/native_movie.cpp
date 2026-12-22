#include <nfs3hp.h>
#include "audio_probe.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_moviedisplay.h"
#include "native_game.h"
#include "port_snd.h"
#include "port_snd_stream_calls.h"
#include "port_text.h"
#include <lib/file.h>
#include <lib/renderer.h>
#include <lib/timer.h>
#include <SDL3/SDL.h>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

extern "C" {
#include <mad_decoder.h>
#include <mad_player.h>
}

/* The movies: EA's MAD player and decoder of NFS III, which decomp/mad has
 * decompiled to C and checked against nfs3.exe bit for bit, played by the
 * port's own file reader and sound.
 *
 * - 0x495bc0 (showmad), the player: mad_player_play as it is, every decision
 *   of the original's (its six frames queued, the MADe frames dropped, the
 *   skips to a key frame, its clock pulled towards the sound, the wait for the
 *   sound's end).  What it asks of the rest of the game goes through
 *   MadPlayerHost, and here the host is the port's:
 * - the file: read straight from the data, chunk by chunk, as the player asks
 *   for more -- the chunks whose tag begins "SC" to the sound, the rest to the
 *   picture, as the game's stream sorted them (0x4cfe70's rule).  The game read
 *   it through EA's asynchronous file system, a thread of its own whose turn
 *   comes as the port's threads hand the context over, which differs from one
 *   phone to another; on some of them the stream ended with none of the
 *   movie's chunks ("showmad - no MAD chunks found") from a file that holds
 *   them.  A plain read does not hang on anything.
 * - the sound: its EA XA ADPCM decoded here, as the game's mixer decodes it
 *   (0x52d250, its predictors and nibbles), at the level the mixer gives it --
 *   the play's 0x7f times the master volume (0x5014a0), through its 16-bit
 *   multiply and its doubled output (0x520920) -- on an SDL stream of its own
 *   on the game's sound device.  What it has played is the player's clock, as
 *   SNDSTRM_requeststatus was.
 * - memory, the clock, the keyboard and the display: as before, the game's own
 *   functions; 0x4df2b0's frame in full colour to the renderer, which scales it
 *   onto its place on the GPU (Renderer::presentMovieFrame).
 *
 * Debug mode's log (logs/game.log) says what each movie read and played. */

namespace nfs3hp
{

// nfs3hp_main.cpp: a tap on the screen asks the movie to end.
bool movieSkipRequested();
void moviePlaying(bool playing);

namespace
{

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using i16 = int16_t;
using i32 = int32_t;

/* The player, with the decoder in it. */
MadPlayer& player()
{
    static MadPlayer* p = []() {
        MadPlayer* made = new MadPlayer;
        std::memset(made, 0, sizeof *made);
        return made;
    }();
    return *p;
}

u8* memoryOf(nfs::App* app)
{
    return reinterpret_cast<u8*>(&app->getMemory<nfs::u8>(0));
}

u32 le32(const u8* p)
{
    return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24;
}

i32 s32(const u8* m, u32 at)
{
    return i32(le32(m + at));
}

constexpr u32 tagOf(char a, char b, char c, char d)
{
    return u32(u8(a)) | u32(u8(b)) << 8 | u32(u8(c)) << 16 | u32(u8(d)) << 24;
}

// ------------------------------------------------------------------ display

/* 0x4df2b0's frame in full colour: the packed 7-bit 4:2:2 the decoder writes
 * (bytes Cr, Cb, Y of the right pixel, Y of the left) through BT.601 as the
 * game's tables have it (0x4fda20) -- y doubled, chroma about 64 -- but to
 * eight bits a channel, without the 5/6-bit rounding and dither. */
std::vector<u8> fullColour(const u8* frame, i32 w, i32 h)
{
    std::vector<u8> rgba(size_t(w) * size_t(h) * 4);
    u8* out = rgba.data();
    auto channel = [](float v) {
        const float c = v < 0.f ? 0.f : v > 255.f ? 255.f : v;
        return u8(c + 0.5f);
    };
    const i32 pairs = w / 2 * h;
    for (i32 i = 0; i < pairs; ++i)
    {
        const u8* word = frame + size_t(i) * 4;
        const float cr = float(word[0]) - 64.f + 0.5f;
        const float cb = float(word[1]) - 64.f + 0.5f;
        const float r = 2.f * (1.402f * cr);
        const float g = 2.f * (-0.3441f * cb - 0.7141f * cr);
        const float b = 2.f * (1.772f * cb);
        const u8 ys[2] = {word[3], word[2]};  // left, right
        for (int k = 0; k < 2; ++k)
        {
            const float y = 2.f * float(ys[k]) + 1.f;
            out[0] = channel(y + r);
            out[1] = channel(y + g);
            out[2] = channel(y + b);
            out[3] = 0xff;
            out += 4;
        }
    }
    return rgba;
}

/* What 0x4df1f0 kept of the display it opened. */
constexpr u32 kDisplayMode = 0x8ca2d4;  // 2: the software path, the one the player always takes
constexpr u32 kDisplayX = 0x8ca2e0, kDisplayY = 0x8ca2dc, kDisplayW = 0x8ca2d0, kDisplayH = 0x8ca2c4;
constexpr u32 kDisplayQuality = 0x8ca2cc;  // 0: 1x; 1-3: 2x

bool showFrame(nfs::App* app, const u8* frame)
{
    const u8* m = memoryOf(app);
    if (s32(m, kDisplayMode) != 2)
        return false;
    nfs::Renderer* renderer = nfs::Renderer::active();
    if (!renderer)
        return false;
    const i32 x = s32(m, kDisplayX), y = s32(m, kDisplayY);
    const i32 w = s32(m, kDisplayW), h = s32(m, kDisplayH);
    const i32 quality = s32(m, kDisplayQuality);
    if (w < 2 || h < 1 || w > 1024 || h > 1024 || quality < 0 || quality > 3)
        return false;
    const i32 scale = quality == 0 ? 1 : 2;
    renderer->presentMovieFrame(fullColour(frame, w & ~1, h), nfs::u32(w & ~1), nfs::u32(h), x & ~1, y,
                                (w & ~1) * scale, h * scale);
    return true;
}

// ------------------------------------------------------------------ the game

/* The clock, the keyboard and the display, as showmad calls them: the game's
 * functions' typed cores, called as C++ with what each takes. */
struct Sound;

struct Game
{
    nfs::App* app;
    Sound* sound = nullptr;  // the sound playing, handle 0
    bool dead = false;  // asked to stop in a call: the decoder (C) is let run to its end, nothing called
    u32 lastTicks = 0;

    template <typename T>
    static u32 valueOf(const T& v)
    {
        return u32(v);
    }
    template <typename T>
    static u32 valueOf(const std::optional<T>& v)
    {
        return v ? u32(*v) : 0;
    }

    /* A function of the game's called with what it takes: its result as a word, 0 for none.
     * nfs::Stopped is not let through the decoder's C frames: caught here, the player calls
     * nothing more and runs to its end, and played() throws it again. */
    template <auto Core, typename... Args>
    u32 call(Args... args)
    {
        if (dead)
            return 0;
        try
        {
            if constexpr (std::is_void_v<decltype(Core(app, args...))>)
            {
                Core(app, args...);
                return 0;
            }
            else
                return valueOf(Core(app, args...));
        }
        catch (const nfs::Stopped&)
        {
            dead = true;
            return 0;
        }
    }

    /* The waits of the original are loops, where the game's other threads
     * get their turn (safepoints); these are the same waits.  In the
     * background the clock and the sound they wait for stand still, and a
     * loop would only keep the processor busy: it sleeps. */
    void letOthersRun()
    {
        if (dead)
            return;
        try
        {
            if (nfs::timeSuspended())
                ea::sleepFor(app, 50);
            app->safepoint();
        }
        catch (const nfs::Stopped&)
        {
            dead = true;
        }
    }

    /* A tap on the screen ends the movie, as a key would. */
    bool skipping() const { return movieSkipRequested(); }
};

Game& game(void* user)
{
    return *static_cast<Game*>(user);
}

// ------------------------------------------------------------------ the file

constexpr u32 kSoundTag = 0x4353;             // 'SC' under 0xffff: the sound's channel
constexpr u32 kMostChunk = 0x100000 - 8;      // the game's stream's ring: a chunk past it ended the file
constexpr size_t kMostWaiting = 0x100000;     // read ahead for the sound up to the ring's size

struct Movie;

/* A chunk as the file has it: its tag, its length (the header counted) and
 * what follows. */
struct Chunk
{
    std::unique_ptr<u8[]> bytes;
    u32 length = 0;
};

/* One of the stream's two channels: the picture's (everything but the sound)
 * and the sound's. */
struct Channel
{
    Movie* movie = nullptr;
    std::deque<Chunk> waiting;
    size_t bytes = 0;
};

struct Movie
{
    Game* game = nullptr;
    std::string path;
    std::unique_ptr<nfs::File> file;
    u32 size = 0, at = 0;
    bool ended = true;  // nothing more to read
    const char* why = "not opened";
    Channel picture, sound;
    std::vector<Chunk> out;  // handed to the player, not yet given back
    size_t waitingBytes = 0;
    u32 pictureChunks = 0, soundChunks = 0;

    Movie() { picture.movie = sound.movie = this; }

    void end(const char* reason)
    {
        if (!ended)
            why = reason;
        ended = true;
        file.reset();
    }

    /* The next chunk off the file to its channel; false at the file's end. */
    bool readChunk()
    {
        if (ended)
            return false;
        if (size - at < 8)
        {
            if (size != at)
                SDL_Log("[MAD] %s: %u bytes past the last chunk at %u", path.c_str(), size - at, at);
            end("the file's end");
            return false;
        }
        u8 head[8];
        u32 got = 0;
        if (!file->read(head, 8, &got) || got != 8)
        {
            SDL_Log("[MAD] %s: %u of a chunk's 8 header bytes read at %u (errno %d)", path.c_str(), got, at, errno);
            end("a read that failed");
            return false;
        }
        const u32 tag = le32(head), length = le32(head + 4);
        if (length < 8 || length > kMostChunk || length > size - at)
        {
            SDL_Log("[MAD] %s: a chunk '%.4s' at %u of %u bytes, in a file of %u: the movie ends there", path.c_str(),
                    reinterpret_cast<const char*>(head), at, length, size);
            end("a broken chunk");
            return false;
        }
        Chunk chunk;
        chunk.bytes.reset(new u8[length]);
        chunk.length = length;
        std::memcpy(chunk.bytes.get(), head, 8);
        got = 0;
        if (length > 8 && (!file->read(chunk.bytes.get() + 8, length - 8, &got) || got != length - 8))
        {
            SDL_Log("[MAD] %s: %u of chunk '%.4s''s %u bytes read at %u (errno %d)", path.c_str(), got,
                    reinterpret_cast<const char*>(head), length - 8, at + 8, errno);
            end("a read that failed");
            return false;
        }
        at += length;
        Channel& to = (tag & 0xffff) == kSoundTag ? sound : picture;
        (&to == &sound ? soundChunks : pictureChunks)++;
        to.bytes += length;
        waitingBytes += length;
        to.waiting.push_back(std::move(chunk));
        // The stream ended a file at a chunk whose tag is its end id: 0 (0x4cfef0's last word).
        if (tag == 0)
            end("a chunk tagged 0");
        return true;
    }

    /* Channel `c`'s next chunk; nullptr when none waits.  The picture's is
     * read for, to the file's end; the sound's are those reading for the
     * picture (or for the sound, soundAhead) brought, as the game's stream
     * had those its reading had brought -- a drain of the sound's (0x495b30)
     * does not read the file through. */
    const u8* next(Channel& c)
    {
        while (&c == &picture && c.waiting.empty() && readChunk())
        {
        }
        if (c.waiting.empty())
            return nullptr;
        Chunk chunk = std::move(c.waiting.front());
        c.waiting.pop_front();
        c.bytes -= chunk.length;
        waitingBytes -= chunk.length;
        out.push_back(std::move(chunk));
        return out.back().bytes.get();
    }

    void release(const u8* chunk)
    {
        for (auto it = out.begin(); it != out.end(); ++it)
            if (it->bytes.get() == chunk)
            {
                out.erase(it);
                return;
            }
    }

    /* For the sound: a chunk of its read ahead, as long as what waits stays
     * within the game's ring; false when none can be had now. */
    bool soundAhead()
    {
        while (sound.waiting.empty() && waitingBytes < kMostWaiting && readChunk())
        {
        }
        return !sound.waiting.empty();
    }
};

Channel& channelOf(void* channel)
{
    return *static_cast<Channel*>(channel);
}

// ------------------------------------------------------------------ the sound

/* XA's predictors as the game's mixer keeps them (0x56ad70, 0x56ad80): for
 * each filter, two words for the first sample of a byte and two for the
 * second.  The header's nibble picks one of sixteen; the game reads all
 * sixteen where it keeps them, so those past the four are read there too. */
constexpr u32 kPredictorsFirst = 0x56ad70, kPredictorsSecond = 0x56ad80;

struct Predictors
{
    i32 first[16][2];
    i32 second[16][2];
};

/* The mixer's nibbles (0x521f7c): a nibble at a shift, times 256. */
i32 nibbleAt(u32 shift, u32 nibble)
{
    return ((i32(nibble << 28) >> 16) >> shift) * 256;
}

i16 clamp16(i32 v)
{
    return i16(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

/* A movie's sound: its header's format, an SDL stream of its own on the
 * game's device, and what has been put on it. */
struct Sound
{
    Channel* channel = nullptr;
    SDL_AudioStream* stream = nullptr;
    float ratio = 1.f;  // what the stream runs at (movieSoundDevice)
    i32 rate = 22050;
    i32 level = 0;      // the mixer's: the master volume, << 8
    Predictors predictors{};
    bool ended = false;  // its end chunk, or the file's
    uint64_t framesPut = 0;
    u32 dataChunks = 0, cutChunks = 0;
    bool badShiftSeen = false;
    u32 lastPlayed = 0, movedAt = 0;  // the ms played last seen, and the game's clock when they changed
    bool stoodStill = false;
    std::vector<i16> pcm;

    ~Sound()
    {
        if (stream)
            SDL_DestroyAudioStream(stream);
    }

    /* The header chunk (SCHl): "PT", then tags, each a byte, its length and
     * its value high byte first; 0xfc to 0xfe mark sections, 0xff ends them.
     * The format the port plays: stereo EA XA (compression 7), every movie of
     * the game's. */
    bool header(const u8* chunk, u32 length)
    {
        const u8* p = chunk + 8;
        const u8* end = chunk + length;
        if (length < 12 || std::memcmp(p, "PT\0\0", 4) != 0)
        {
            SDL_Log("[MAD] sound: a header that is not a patch ('%.4s'), no sound", reinterpret_cast<const char*>(p));
            return false;
        }
        p += 4;
        i32 channels = 1, compression = -1, samples = -1;
        rate = 22050;
        while (p < end)
        {
            const u8 tag = *p++;
            if (tag == 0xff)
                break;
            if (tag >= 0xfc)
                continue;
            if (p >= end)
                break;
            const u8 size = *p++;
            if (size > end - p)
                break;
            u32 value = 0;
            for (u8 i = 0; i < size; ++i)
                value = value << 8 | p[i];
            p += size;
            switch (tag)
            {
            case 0x82: channels = i32(value); break;
            case 0x83: compression = i32(value); break;
            case 0x84: rate = i32(value); break;
            case 0x85: samples = i32(value); break;
            default: break;
            }
        }
        SDL_Log("[MAD] sound: %d channels, compression %d, %d Hz, %d samples", channels, compression, rate, samples);
        if (channels != 2 || compression != 7 || rate < 4000 || rate > 96000)
        {
            SDL_Log("[MAD] sound: not stereo EA XA, the movie plays without it");
            return false;
        }
        return true;
    }

    /* A data chunk (SCDl): its frames, the four last samples it starts from
     * (the left's newer and older, the right's), then 30-byte blocks of 28
     * frames -- the predictors' nibbles, the shifts', 28 bytes of a frame's
     * two nibbles.  As 0x52d250 decodes them, at the mixer's level. */
    void data(const u8* chunk, u32 length)
    {
        ++dataChunks;
        if (length < 8 + 12)
        {
            ++cutChunks;
            return;
        }
        const u8* body = chunk + 8;
        u32 frames = le32(body);
        const u32 blocksThere = (length - 8 - 12) / 30;
        if ((frames + 27) / 28 > blocksThere)
        {
            if (cutChunks++ == 0)
                SDL_Log("[MAD] sound: a data chunk of %u frames with room for %u blocks, cut", frames, blocksThere);
            frames = blocksThere * 28;
        }
        if (frames == 0)
            return;
        auto word = [](const u8* p) { return i16(u16(p[0] | p[1] << 8)); };
        i16 a1 = word(body + 4), a0 = word(body + 6), b1 = word(body + 8), b0 = word(body + 10);
        const u8* block = body + 12;
        const u32 blocks = (frames + 27) / 28;
        pcm.resize(size_t(blocks) * 28 * 2);
        i16* to = pcm.data();
        const i32 levelWord = i16(u16(level));
        auto out = [levelWord](i16 sample) {
            const i16 scaled = i16(u32(i32(sample) * levelWord) >> 16);  // pmulhw
            return clamp16(2 * i32(scaled));                             // the output doubled
        };
        for (u32 b = 0; b < blocks; ++b, block += 30)
        {
            const u32 pl = block[0] >> 4, pr = block[0] & 0xf;
            const u32 sl = block[1] >> 4, sr = block[1] & 0xf;
            if ((sl > 12 || sr > 12) && !badShiftSeen)
            {
                badShiftSeen = true;
                SDL_Log("[MAD] sound: a shift past the mixer's 13 (%u, %u)", sl, sr);
            }
            const i32 c0l = predictors.first[pl][0], c1l = predictors.first[pl][1];
            const i32 c0r = predictors.first[pr][0], c1r = predictors.first[pr][1];
            const i32 e0l = predictors.second[pl][0], e1l = predictors.second[pl][1];
            const i32 e0r = predictors.second[pr][0], e1r = predictors.second[pr][1];
            for (u32 k = 0; k < 14; ++k)
            {
                const u8 x = block[2 + 2 * k], y = block[3 + 2 * k];
                const u32 dl = u32(i32(a0) * c0l) + u32(i32(a1) * c1l) + u32(nibbleAt(sl, x >> 4));
                const u32 dr = u32(i32(b0) * c0r) + u32(i32(b1) * c1r) + u32(nibbleAt(sr, x & 0xf));
                const i16 l1 = i16(dl >> 8), r1 = i16(dr >> 8);
                const u32 dl2 = u32(i32(l1) * e0l) + u32(i32(a1) * e1l) + u32(nibbleAt(sl, y >> 4));
                const u32 dr2 = u32(i32(r1) * e0r) + u32(i32(b1) * e1r) + u32(nibbleAt(sr, y & 0xf));
                const i16 l2 = i16(dl2 >> 8), r2 = i16(dr2 >> 8);
                *to++ = out(l1);
                *to++ = out(r1);
                *to++ = out(l2);
                *to++ = out(r2);
                a0 = l1;
                a1 = l2;
                b0 = r1;
                b1 = r2;
            }
        }
        SDL_PutAudioStreamData(stream, pcm.data(), int(frames * 4));
        framesPut += frames;
    }

    u32 queuedFrames() const
    {
        const int bytes = SDL_GetAudioStreamQueued(stream);
        return bytes > 0 ? u32(bytes) / 4 : 0;
    }

    /* The sound's end: what SDL's resampler still holds let out, so that the
     * stream runs empty and the player's wait for the end ends. */
    void endHere()
    {
        ended = true;
        SDL_FlushAudioStream(stream);
    }

    /* The ratio asked for again: the game's sound may find the device's true
     * rate, or that of another one connected, with the movie playing. */
    void followDevice()
    {
        SDL_AudioSpec output{};
        float now = ratio;
        if (!movieSoundDevice(output, now) || now == ratio)
            return;
        ratio = now;
        SDL_SetAudioStreamFrequencyRatio(stream, ratio);
        SDL_Log("[MAD] sound: the device's ratio %.4f from now", double(ratio));
    }

    /* The stream topped up to half a second ahead, from the sound's chunks as
     * they come. */
    void feed()
    {
        Movie& movie = *channel->movie;
        while (!ended && queuedFrames() < u32(rate / 2))
        {
            if (!movie.soundAhead())
            {
                if (movie.ended)
                    endHere();  // no end chunk: what was read is all
                return;
            }
            Chunk chunk = std::move(channel->waiting.front());
            channel->waiting.pop_front();
            channel->bytes -= chunk.length;
            movie.waitingBytes -= chunk.length;
            const u32 tag = le32(chunk.bytes.get());
            if (tag == tagOf('S', 'C', 'D', 'l'))
            {
                followDevice();
                data(chunk.bytes.get(), chunk.length);
            }
            else if (tag == tagOf('S', 'C', 'E', 'l'))
                endHere();
        }
    }

    /* What has been played, in ms. */
    u32 playedMs() const
    {
        const uint64_t queued = queuedFrames();
        const uint64_t played = framesPut > queued ? framesPut - queued : 0;
        return u32(played * 1000 / uint64_t(rate));
    }
};

// ------------------------------------------------------------------ the host

void* hostAlloc(void*, uint32_t size)
{
    return std::calloc(1, size ? size : 1);
}

void hostRelease(void*, void* block)
{
    std::free(block);
}

void* hostStreamCreate(void* u, void*, uint32_t)
{
    Movie* movie = new Movie;
    movie->game = &game(u);
    return &movie->picture;
}

void* hostStreamChannel(void*, void* stream)
{
    return &channelOf(stream).movie->sound;
}

void hostStreamSetup(void*, void*)
{
    // The sound's rule ('SC' to its channel) is the reader's own.
}

void* hostStreamOpen(void*, void* stream, const char* path)
{
    Movie& movie = *channelOf(stream).movie;
    movie.path = path;
    movie.file = std::make_unique<nfs::File>(path, nfs::File::Mode::read, nfs::File::Disposition::openExisting);
    if (!*movie.file)
    {
        SDL_Log("[MAD] %s: not opened (errno %d)", path, errno);
        movie.file.reset();
        movie.why = "a file not opened";
        return nullptr;
    }
    movie.size = movie.file->size();
    movie.at = 0;
    movie.ended = false;
    movie.why = "";
    SDL_Log("[MAD] %s: %u bytes", path, movie.size);
    return &movie;
}

const uint8_t* hostStreamNext(void* u, void* channel)
{
    game(u).letOthersRun();
    Channel& c = channelOf(channel);
    return c.movie->next(c);
}

void hostStreamRelease(void*, void* channel, const uint8_t* chunk)
{
    channelOf(channel).movie->release(chunk);
}

int32_t hostStreamEnded(void* u, void* channel)
{
    Game& G = game(u);
    G.letOthersRun();
    Channel& c = channelOf(channel);
    while (c.waiting.empty() && c.movie->readChunk())
    {
    }
    return G.dead || c.waiting.empty() ? 1 : 0;
}

int32_t hostStreamPending(void*, void* channel)
{
    Channel& c = channelOf(channel);
    if (&c == &c.movie->sound)
        c.movie->soundAhead();
    return i32(c.bytes);
}

void hostStreamClose(void*, void* stream)
{
    Movie* movie = channelOf(stream).movie;
    SDL_Log("[MAD] %s: %u of %u bytes read, %u chunks to the picture and %u to the sound, the reading ended by %s",
            movie->path.c_str(), movie->at, movie->size, movie->pictureChunks, movie->soundChunks,
            movie->ended ? movie->why : "the movie's end");
    delete movie;
}

void hostSoundDefaults(void*, void* params, int32_t)
{
    std::memset(params, 0, 0x20);
}

uint32_t hostSoundMemory(void*, int32_t)
{
    return sizeof(Sound);
}

void* hostSoundCreate(void*, void* channel, void*, int32_t, int32_t, void*, uint32_t)
{
    Sound* sound = new Sound;
    sound->channel = &channelOf(channel);
    return sound;
}

/* The sound started: its header taken, the stream opened on the game's
 * device.  0, its handle, or -1 for a movie played without it. */
int32_t hostSoundStart(void* u, void* player, void*)
{
    Game& G = game(u);
    Sound& sound = *static_cast<Sound*>(player);
    Movie& movie = *sound.channel->movie;
    if (!movie.soundAhead())
    {
        SDL_Log("[MAD] sound: none in the file");
        return -1;
    }
    Chunk chunk = std::move(sound.channel->waiting.front());
    sound.channel->waiting.pop_front();
    sound.channel->bytes -= chunk.length;
    movie.waitingBytes -= chunk.length;
    if (le32(chunk.bytes.get()) != tagOf('S', 'C', 'H', 'l'))
    {
        SDL_Log("[MAD] sound: it begins with '%.4s', not a header; no sound", reinterpret_cast<const char*>(chunk.bytes.get()));
        return -1;
    }
    if (!sound.header(chunk.bytes.get(), chunk.length))
        return -1;
    SDL_AudioSpec output{};
    const SDL_AudioDeviceID device = movieSoundDevice(output, sound.ratio);
    if (!device || SDL_AudioDevicePaused(device))
    {
        SDL_Log("[MAD] sound: the game's sound device is %s; no sound", device ? "paused" : "not open");
        return -1;
    }
    const SDL_AudioSpec source{SDL_AUDIO_S16, 2, sound.rate};
    sound.stream = SDL_CreateAudioStream(&source, &output);
    if (!sound.stream || !SDL_BindAudioStream(device, sound.stream))
    {
        SDL_Log("[MAD] sound: no stream: %s", SDL_GetError());
        return -1;
    }
    SDL_SetAudioStreamFrequencyRatio(sound.stream, sound.ratio);
    const u8* m = memoryOf(G.app);
    for (u32 p = 0; p < 16; ++p)
        for (u32 k = 0; k < 2; ++k)
        {
            sound.predictors.first[p][k] = i16(u16(m[kPredictorsFirst + p * 4 + k * 2] | m[kPredictorsFirst + p * 4 + k * 2 + 1] << 8));
            sound.predictors.second[p][k] = i16(u16(m[kPredictorsSecond + p * 4 + k * 2] | m[kPredictorsSecond + p * 4 + k * 2 + 1] << 8));
        }
    const i32 master = i32(int8_t(port::kMasterVolume(G.app)));
    sound.level = (master << 8) & 0xffff;
    SDL_Log("[MAD] sound: at master volume %d, on the device at %d Hz (ratio %.4f)", master, output.freq,
            double(sound.ratio));
    sound.feed();
    sound.movedAt = nfs::gameClockMs();
    G.sound = &sound;
    return 0;
}

/* SNDSTRM_requeststatus's four: [0] 3 once the sound has played out, or has
 * stood still for 2 seconds (the player waits for its end, which would never
 * come with the phone's output lost), else 2; [1] the ms played. */
void hostSoundStatus(void* u, int32_t handle, int32_t status[4])
{
    Game& G = game(u);
    G.letOthersRun();
    status[0] = 3;
    status[1] = 0;
    status[2] = 0;
    status[3] = 0;
    Sound* sound = handle == 0 ? G.sound : nullptr;
    if (sound)
    {
        sound->feed();
        const u32 played = sound->playedMs();
        status[1] = i32(played);
        status[0] = sound->ended && sound->queuedFrames() == 0 ? 3 : 2;
        const u32 now = nfs::gameClockMs();
        if (played != sound->lastPlayed)
        {
            sound->lastPlayed = played;
            sound->movedAt = now;
        }
        else if (i32(now - sound->movedAt) > 2000)
        {
            if (!sound->stoodStill && status[0] != 3)
                SDL_Log("[MAD] sound: it stands still at %u ms", played);
            sound->stoodStill = true;
            status[0] = 3;
        }
    }
    if (G.dead || G.skipping())
        status[0] = 3;
}

void hostSoundDestroy(void* u, void* player)
{
    Sound* sound = static_cast<Sound*>(player);
    if (game(u).sound == sound)
        game(u).sound = nullptr;
    if (sound->stream)
        SDL_Log("[MAD] sound: %llu frames decoded from %u data chunks (%u cut), %u ms played, %s",
                static_cast<unsigned long long>(sound->framesPut), sound->dataChunks, sound->cutChunks,
                sound->playedMs(), sound->ended ? "to its end" : "stopped before its end");
    delete sound;
}

/* After a tap or once the game is closing, time runs out at once: the
 * frames still queued and the sound are not waited for. */
uint32_t hostTicks(void* u)
{
    Game& G = game(u);
    G.letOthersRun();
    const u32 now = G.call<frontend::ealibrary::lowTimerTicks>();
    if (G.dead || G.skipping())
        return G.lastTicks += 0x10000000;
    return G.lastTicks = now;
}

void hostPump(void* u)
{
    Game& G = game(u);
    G.call<port::stream::runDueTasks>(0u);
}

/* The player has nothing to do yet: a millisecond slept, the game's other
 * threads let run. */
void hostWait(void* u)
{
    game(u).call<ea::sleepFor>(1u);
}

int32_t hostDisplayMode(void* u)
{
    Game& G = game(u);
    return i32(G.call<frontend::moviedisplay::displayMode>());
}

int32_t hostKeyPressed(void* u)
{
    Game& G = game(u);
    const i32 pressed = i32(G.call<port::text::menuKeyOf>(1u));
    return G.dead || G.skipping() ? 1 : pressed;
}

void hostDisplayOpen(void* u, int32_t x, int32_t y, int32_t w, int32_t hgt, int32_t quality, int32_t software)
{
    Game& G = game(u);
    G.call<frontend::moviedisplay::displayOpen>(u32(x), u32(y), u32(w), u32(hgt), u32(quality), u32(software));
}

void hostDisplayFrame(void* u, const uint8_t* frame)
{
    // No renderer yet, or a frame it cannot take: that frame is not shown.
    showFrame(game(u).app, frame);
}

void hostDisplayClose(void* u)
{
    Game& G = game(u);
    G.call<frontend::moviedisplay::displayClose>();
}

/* The game's error (sub_401010) would end the game over a broken movie file; the
 * port's gives the movie up and the game goes on (the player returns). */
void hostFatal(void*, const char* message)
{
    SDL_Log("[MAD] movie skipped: %s", message);
}

}  // namespace

/* showmad's work: the movie `name` played, `skipExtra` the word that drops
 * MADe frames (and that a tap marks), `unused`, the quality and "software" as
 * the player takes them.  Whether the game stopped in it. */
bool madPlayed(nfs::App* app, const char* name, int32_t* skipExtra, int32_t unused,
               int32_t quality, int32_t software)
{
    const u8* m = memoryOf(app);
    Game G{app};

    MadPlayerHost host;
    std::memset(&host, 0, sizeof host);
    host.user = &G;
    host.alloc = hostAlloc;
    host.release_memory = hostRelease;
    host.stream_create = hostStreamCreate;
    host.stream_channel = hostStreamChannel;
    host.stream_setup = hostStreamSetup;
    host.stream_open = hostStreamOpen;
    host.stream_next = hostStreamNext;
    host.stream_release = hostStreamRelease;
    host.stream_ended = hostStreamEnded;
    host.stream_pending = hostStreamPending;
    host.stream_close = hostStreamClose;
    host.sound_defaults = hostSoundDefaults;
    host.sound_memory = hostSoundMemory;
    host.sound_create = hostSoundCreate;
    host.sound_start = hostSoundStart;
    host.sound_status = hostSoundStatus;
    host.sound_destroy = hostSoundDestroy;
    host.ticks = hostTicks;
    host.pump = hostPump;
    host.wait = hostWait;
    host.display_mode = hostDisplayMode;
    host.key_pressed = hostKeyPressed;
    host.display_open = hostDisplayOpen;
    host.display_frame = hostDisplayFrame;
    host.display_close = hostDisplayClose;
    host.fatal = hostFatal;
    host.screen_width = s32(m, 0x564384);
    host.screen_height = s32(m, 0x564388);

    MadPlayer& p = player();
    p.host = &host;
    std::memset(&p.s, 0, sizeof p.s);
    SDL_Log("[MAD] native: %s", name);
    mad_player_play(&p, name, skipExtra, unused, quality, software);
    if (G.skipping())
        *skipExtra = 1;  // as the game's player marks a tap
    SDL_Log("[MAD] %dx%d, %d frames shown, %d dropped, %d skipped to a key frame, %d MADe not decoded%s",
            p.s.width, p.s.height, p.s.frames_shown, p.s.frames_dropped, p.s.dropped_catching_up,
            p.s.extra_skipped, G.skipping() ? ", ended by a tap" : G.dead ? ", ended as the game closes" : "");
    p.host = nullptr;
    return G.dead;
}

namespace
{
struct MovieSession
{
    MovieSession() { moviePlaying(true); }
    ~MovieSession() { moviePlaying(false); }
};
}

namespace movie
{

/* 0x495bc0's as C++ (port_snd_stream_calls.h). */
void played(nfs::App* app, const char* name, int32_t& skip, int32_t quality, int32_t software)
{
    MovieSession session;
    if (madPlayed(app, name, &skip, 0, quality, software))
    {
        nfs::thisThread().stopAsked = true;
        throw nfs::Stopped();
    }
}

}

}
