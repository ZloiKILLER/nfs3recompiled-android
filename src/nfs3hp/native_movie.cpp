#include <nfs3hp.h>
#include "native_ea_memory.h"
#include "native_frontend.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_moviedisplay.h"
#include "native_frontend_appwindow.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_thrash.h"
#include "port_snd.h"
#include "port_snd_stream_calls.h"
#include "port_text.h"
#include <lib/renderer.h>
#include <SDL3/SDL.h>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <type_traits>
#include <vector>

extern "C" {
#include <mad_decoder.h>
#include <mad_player.h>
}

/* The movies native: EA's MAD player, decoder and display of NFS III, which
 * decomp/mad has decompiled to C and checked against nfs3.exe bit for bit,
 * wired into the game here.
 *
 * - 0x495bc0 (showmad), the player: mad_player_play, the decoder called
 *   straight from it.  Everything it asks of the rest of the game -- EA's
 *   stream and sound libraries, memory, the clock, the keyboard, the display --
 *   goes through MadPlayerHost to the game's own functions, as the original
 *   calls them.  The pointers it hands around are the game's, as host
 *   pointers into its memory.  Its waits let the game's other threads run.
 * - 0x4df2b0, the frame on the screen: not converted to the 16-bit surface
 *   by 0x4fdc90, but to full colour here and handed to the renderer, which
 *   scales it onto its place on the GPU (Renderer::presentMovieFrame). */

namespace nfs3hp
{

// nfs3hp_main.cpp: a tap on the screen asks the movie to end.
bool movieSkipRequested();
void moviePlaying(bool playing);

namespace
{

using u8 = uint8_t;
using u32 = uint32_t;
using i32 = int32_t;

/* The player, with the decoder in it, shared by the native player and the
 * decoder's own entries. */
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

u32 r32(const u8* m, u32 at)
{
    u32 v;
    std::memcpy(&v, m + at, 4);
    return v;
}

i32 s32(const u8* m, u32 at)
{
    return i32(r32(m, at));
}

void w32(u8* m, u32 at, u32 v)
{
    std::memcpy(m + at, &v, 4);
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

bool showFrame(nfs::App* app, u32 frame)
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
    renderer->presentMovieFrame(fullColour(m + frame, w & ~1, h), nfs::u32(w & ~1), nfs::u32(h), x & ~1, y,
                                (w & ~1) * scale, h * scale);
    return true;
}

// ------------------------------------------------------------ the player

/* SNDplaysetdef (0x4e9b20, port_snd_voices.cpp's thunk) as showmad calls
 * it: the play's defaults into the block at `at` (never 0 here, so never its
 * error). */
void playDefaultsAt(nfs::App* app, nfs::u32 at)
{
    port::playDefaults(port::record<port::PlayOptions>(app, at));
}

}  // namespace

namespace
{

/* EA's memory, streams and sound, the clock, the keyboard and the display, as
 * showmad calls them: the game's functions' typed cores, called as C++ with
 * what each takes. */
struct Game
{
    nfs::App* app;
    u8* m;
    u32 scratch;  // arena room for the three records below, which game functions take by address
    bool dead = false;  // asked to stop in a call: the decoder (C) is let run to its end, nothing called
    u32 lastTicks = 0;

    static constexpr u32 kParams = 0x00;  // SNDplaysetdef's block, for as long as the sound plays
    static constexpr u32 kStatus = 0x80;  // SNDSTRM_requeststatus's four
    static constexpr u32 kMessage = 0xa0; // a fatal error's text
    static constexpr u32 kScratchSize = 0x100;

    u32 g(const void* p) const { return p ? u32(static_cast<const u8*>(p) - m) : 0; }
    void* h(u32 at) const { return at ? m + at : nullptr; }

    /* A function of the game's called with what it takes, the thread or not: its result as a word, 0
     * for none.  nfs::Stopped is not let through the decoder's C frames: caught here, the player
     * calls nothing more and runs to its end, and played() throws it again. */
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

    template <auto Core, typename... Args>
    u32 invoke(Args... args)
    {
        if constexpr (std::is_invocable_v<decltype(Core), nfs::App*, Args...>)
        {
            if constexpr (std::is_void_v<decltype(Core(app, args...))>)
            {
                Core(app, args...);
                return 0;
            }
            else
                return valueOf(Core(app, args...));
        }
        else
        {
            if constexpr (std::is_void_v<decltype(Core(app, args...))>)
            {
                Core(app, args...);
                return 0;
            }
            else
                return valueOf(Core(app, args...));
        }
    }

    template <auto Core, typename... Args>
    u32 call(Args... args)
    {
        if (dead)
            return 0;
        try
        {
            return invoke<Core>(args...);
        }
        catch (const nfs::Stopped&)
        {
            dead = true;
            return 0;
        }
    }

    /* The waits of the original are loops, where the game's other threads
     * get their turn (safepoints); these are the same waits. */
    void letOthersRun()
    {
        if (dead)
            return;
        try
        {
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

void* hostAlloc(void* u, uint32_t size)
{
    Game& G = game(u);
    return G.h(G.call<ea::reserved>(0x53be88u, size, r32(G.m, 0x5643f4)));
}

void hostRelease(void* u, void* block)
{
    Game& G = game(u);
    G.call<ea::purgeBlock>(G.g(block));
}

void* hostStreamCreate(void* u, void* buffer, uint32_t size)
{
    Game& G = game(u);
    return G.h(G.call<frontend::appwindow::streamCreate>(2u, 2u, 2u, G.g(buffer), size));
}

void* hostStreamChannel(void* u, void* stream)
{
    Game& G = game(u);
    return G.h(G.call<frontend::appwindow::streamChannel>(G.g(stream), 2u));
}

/* 0x4cfca0 takes the tag and the mask besides the channel: channel 1, the sound's,
 * gets the tag 'SC' (0x4353) under the mask 0xffff (the original's showmad leaves them in
 * registers from 0x4cfe70 rather than setting them again, so the decompiled call shows two arguments).
 * Without them that channel takes every chunk and the movie's channel waits for ever. */
void hostStreamSetup(void* u, void* stream)
{
    Game& G = game(u);
    G.call<frontend::appwindow::streamSetRule>(G.g(stream), 1u, 0xffffu, 0x4353u, 2u);
}

void* hostStreamOpen(void* u, void* stream, const char* path)
{
    Game& G = game(u);
    return G.h(G.call<frontend::appwindow::streamOpenFile>(G.g(stream), G.g(path), 0u, 0u));
}

const uint8_t* hostStreamNext(void* u, void* channel)
{
    Game& G = game(u);
    G.letOthersRun();
    return static_cast<const uint8_t*>(G.h(G.call<frontend::appwindow::streamNextChunk>(G.g(channel))));
}

void hostStreamRelease(void* u, void* channel, const uint8_t* chunk)
{
    Game& G = game(u);
    G.call<frontend::appwindow::streamFreeChunk>(G.g(channel), G.g(chunk));
}

int32_t hostStreamEnded(void* u, void* channel)
{
    Game& G = game(u);
    G.letOthersRun();
    const i32 ended = i32(G.call<frontend::appwindow::channelDone>(G.g(channel)));
    return G.dead ? 1 : ended;
}

int32_t hostStreamPending(void* u, void* channel)
{
    Game& G = game(u);
    return i32(G.call<frontend::appwindow::channelBytes>(G.g(channel)));
}

void hostStreamClose(void* u, void* stream)
{
    Game& G = game(u);
    G.call<frontend::appwindow::streamClose>(G.g(stream));
}

void hostSoundDefaults(void* u, void* params, int32_t count)
{
    Game& G = game(u);
    static_cast<void>(count);  // the original hands it to the next call through a register SNDplaysetdef keeps
    G.call<playDefaultsAt>(G.scratch + Game::kParams);
    std::memcpy(params, G.m + G.scratch + Game::kParams, 0x20);
}

/* 0x4f3a10 takes edx too: 0x1e, which showmad leaves there from
 * SNDplaysetdef (0x4e9b20 keeps it). */
uint32_t hostSoundMemory(void* u, int32_t streams)
{
    Game& G = game(u);
    return G.call<port::stream::streamMemoryOf>(u32(streams), 0x1eu);
}

/* The block SNDplaysetdef filled stays where it was filled: the sound
 * player may keep pointing at it, as at the original's stack frame. */
void* hostSoundCreate(void* u, void* channel, void* params, int32_t streams, int32_t count, void* memory,
                      uint32_t size)
{
    Game& G = game(u);
    std::memcpy(G.m + G.scratch + Game::kParams, params, 0x20);
    // stdcall: the memory and its size pushed.
    return G.h(G.call<port::stream::createQueued>(G.g(channel),
                                                                  G.scratch + Game::kParams, u32(streams), u32(count),
                                                                  G.g(memory), size));
}

int32_t hostSoundStart(void* u, void* sound, void* file)
{
    Game& G = game(u);
    return i32(G.call<port::stream::requestData>(G.g(sound), 0u, G.g(file)));
}

void hostSoundStatus(void* u, int32_t handle, int32_t status[4])
{
    Game& G = game(u);
    G.letOthersRun();
    G.call<port::stream::requestStatusOf>(u32(handle), G.scratch + Game::kStatus);
    std::memcpy(status, G.m + G.scratch + Game::kStatus, 16);
    if (G.dead || G.skipping())
        status[0] = 3;
}

void hostSoundDestroy(void* u, void* sound)
{
    Game& G = game(u);
    G.call<port::stream::destroyStreamOf>(i32(G.g(sound)));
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
    Game& G = game(u);
    // No renderer yet, or a frame it cannot take: that frame is not shown.
    showFrame(G.app, G.g(frame));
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

}

/* showmad's work: the movie `name` played, `skipExtra` the word that drops
 * MADe frames (and that a tap marks), `unused`, the quality and "software" as
 * the player takes them.  Room of its own in the arena while it plays, for the
 * three records the player hands the game's sound, stream and error functions by
 * address (the play's options, which the sound keeps pointing at, a request's
 * status, an Error's text).  Whether the game stopped in it. */
bool madPlayed(nfs::App* app, const char* name, int32_t* skipExtra, int32_t unused,
               int32_t quality, int32_t software)
{
    u8* m = memoryOf(app);
    const arena::Locals scratch(app, Game::kScratchSize + 0xc);
    Game G{app, m, (scratch.address() + 0xf) & ~0xfu};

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
    SDL_Log("[MAD] %d frames shown, %d dropped, %d skipped to a key frame, %d MADe not decoded",
            p.s.frames_shown, p.s.frames_dropped, p.s.dropped_catching_up, p.s.extra_skipped);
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
