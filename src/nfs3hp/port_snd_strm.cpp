#include "port_snd.h"
#include "port_snd_stream.h"
#include "port_snd_stream_calls.h"
#include "native_ea_threads.h"
#include "native_frontend_appwindow.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <cstring>
#include <optional>

/* EA's SNDSTRM (cmn\sst.c, cmn\sstrstat.c) and the packet player under it
 * (cmn\spktplay.c), rewritten (port_snd.h says how): what plays a movie's
 * sound.  The movie's reader hands its chunks -- headers, data, loops, ends --
 * to a stream as requests; the stream's system task parses them, a header
 * starting the packet player on a voice, each data chunk submitted to it as a
 * packet the mixer plays; the packets played and done with are given back
 * through the stream's callbacks.
 *
 * The streams and the packet players stay in the game's memory (the mixer's
 * decoders take the packets from the players, the movie player reads the
 * streams' state); the records below say what is where.  Each function is
 * C++ with arguments and a result.  What the code leaves in registers besides
 * its result no caller reads: the movie player calls the streams' entries from
 * 0x495bc0, whose one caller, 0x4961b5, reads none of them, by the x86's
 * liveness at each call site followed through the returns; the rest of the
 * callers are the module's own.
 *
 * The movie file's chunk reader the streams take their chunks from is the
 * menus' (native_frontend_appwindow.cpp), its typed cores called as C++ (appwindow
 * below); the system tasks are the streamer's (port_snd_stream.cpp). */
namespace nfs3hp
{
namespace port
{

namespace
{

#pragma pack(push, 1)

/* A sound's format as the packet player takes it: its rate and, in a word,
 * its channels (the low 2 bits) and its representation (the rest). */
struct StreamHeader
{
    uint16_t rate;
    uint16_t format;
};
static_assert(sizeof(StreamHeader) == 4, "a stream's header");

/* What a patch says of the play, as iSNDpatchtohdr reads it from the tags. */
struct PatchSettings
{
    uint32_t voiceMask;       // tag 5
    int16_t pitch;
    int8_t priority;          // tag 6: the voice's priority
    int8_t level;             // 0x7f
    int8_t pan;               // 0x40
    int8_t send;              // tag 0x13
    int8_t bendRange;         // tag 0xa
    int8_t playPriority;      // tag 0x91
};
static_assert(sizeof(PatchSettings) == 0xc, "a patch's settings");

/* A request of a stream's.  Its chunks are the reader's; its handle is the
 * stream's serial and the stream's index. */
struct Request
{
    u32 chunks;
    u32 handle;
    int32_t submitted;        // the first packet's submission, -1 until then
    int32_t lastSubmitted;    // and the last one's
    u32 dataRate;           // bytes a second, times 256
    u32 played;             // frames
    u32 frames;
    u32 inPlayer;           // frames submitted
    int32_t packets;
    u32 loop;
    int16_t waits;            // the time it waits for before it parses on
    uint16_t other2a;
};
static_assert(sizeof(Request) == 0x2c, "a request");

/* One of the 16 streams at 0x9f254c. */
struct Stream
{
    u32 requests;           // the stream's requests
    u32 queue;              // and its chunks' reader
    int32_t voice;            // the voice the packet player plays on, -1 none
    int32_t player;           // the packet player
    int32_t serial;           // the requests', 0x100 a request
    uint8_t state;            // the player's: 0 stopped, 1 playing, 2 a new header waiting
    int8_t takes;             // the requests it takes
    int8_t holds;             // and those it holds
    int8_t playing;           // the one playing
    uint8_t queueGiven;       // whether the queue is the caller's
    uint8_t other19[3];
    StreamHeader playingHeader;
    StreamHeader parsedHeader;
    PatchSettings playingSettings;
    PatchSettings parsedSettings;
    PlayOptions options;
};
static_assert(sizeof(Stream) == 0x4c, "a stream");

/* A packet in a player's ring. */
struct Packet
{
    int32_t serial;
    int32_t frames;
    u32 data;
};

/* A packet as a caller offers it to SNDPKTPLAY_submit. */
struct Offered
{
    int32_t other0;
    int32_t frames;
    int32_t other8;
    u32 data;
};

/* One of the 16 packet players at 0xa0b044; its ring of packets follows. */
struct PacketPlayer
{
    int32_t voice;            // the voice's handle, -1 stopped
    int32_t serial;           // the packets', counted up
    int16_t size;             // the ring's packets
    uint16_t head;
    int16_t playing;          // the packet the mixer has, -1 none
    uint16_t count;           // the packets in the ring
    int32_t submitted;        // frames
    int32_t inHardware;       // those the mixer holds
    u32 memory;
    u32 freed;              // the packets' free callback
    u32 framesCallback;
    StreamHeader header;
    // The ring: Packet [size] from here.
};
static_assert(sizeof(PacketPlayer) == 0x28, "a packet player");

/* A request's state, as SNDSTRM_requeststatus gives it. */
struct RequestStatus
{
    int32_t state;            // 3 gone, 2 playing, 1 waiting, 0 not started
    u32 played;             // ms
    u32 left;
    u32 buffered;
};

#pragma pack(pop)

constexpr Table<u32> kStreams{0x9f254c};         // the 16 streams
constexpr Table<int8_t> kPlayerStream{0x9f258c};   // each packet player's stream
constexpr Table<u32> kPlayers{0xa0b044};         // the 16 packet players
constexpr Var<u32> kStreamerRestore{0xa09b30};   // the restore SNDrestore calls
constexpr u32 kRequestSize = sizeof(Request);
constexpr u32 kRingOffset = sizeof(PacketPlayer);
// What a packet player takes besides its packets: its head and one packet more.
constexpr u32 kPlayerOverhead = sizeof(PacketPlayer) + sizeof(Packet);

// Where the errors come from: the source's name and the function's.
constexpr Where kStatusError{0x54cc50, 0x54cc60}, kParseHeaderError{0x54ccb4, 0x54ccc0};
constexpr Where kParseDataError{0x54ccb4, 0x54cd14}, kTaskError{0x54ccb4, 0x54cd5c};
constexpr Where kCreateError{0x54ccb4, 0x54cdac};
constexpr Where kSubmitError{0x54fdc0, 0x54fdd0}, kSpaceError{0x54fdc0, 0x54fe20};
constexpr Where kOutstandingError{0x54fdc0, 0x54fe78}, kPurgeError{0x54fdc0, 0x54ff5c};
constexpr Where kStopError{0x54fdc0, 0x54ffac}, kHeaderError{0x54fff4, 0x550004};
constexpr Where kRateError{0x55006c, 0x55007c};

// The chunks' ids ('SCdl' and the others).
constexpr u32 kIdData = 0x6c444353, kIdHeader = 0x6c484353, kIdEnd = 0x6c454353, kIdLoop = 0x6c434353;

constexpr int32_t kFull = -13;
constexpr u32 kMaxQueuedBytes = 0x3d0900;

/* A loop's safepoint, as the game's code has one at each loop's head: the
 * arena's context handed over when another thread waits for it. */
void safepoint(App* app)
{
    app->safepoint();
}

Stream& stream(App* app, u32 s) { return record<Stream>(app, s); }
Request& request(App* app, u32 r) { return record<Request>(app, r); }
PacketPlayer& packetPlayer(App* app, u32 p) { return record<PacketPlayer>(app, p); }

/* A ring's packet. */
Packet& ringPacket(App* app, u32 p, int32_t i)
{
    return record<Packet>(app, p + kRingOffset + u32(i) * sizeof(Packet));
}

/* The packet player of index `index`. */
u32 playerOf(App* app, int32_t index) { return kPlayers(app, index); }

/* The request a stream plays. */
u32 playingRequest(const Stream& s) { return s.requests + u32(int32_t(s.playing)) * kRequestSize; }

int32_t giveBackPacket(App* app, u32 data);
void countPlayedFrames(App* app, int32_t index, u32 frames);

/* A packet player's free callback, set (`freed` non-0) or not, for the packet's data `data`.  createPlayer's only
 * caller sets it for every player: giveBackPacket as C++. */
void packetGivenBack(App* app, u32 freed, u32 data)
{
    if (freed != 0)
        giveBackPacket(app, data);
}

/* A quotient the x86 does not raise for: as the arm64 does the code's `div` by 0. */
u32 divided(u32 n, u32 by) { return by == 0 ? 0 : n / by; }

}  // namespace

namespace stream
{

/* 0x503760's (__U8D): the 64 bits high:low over `by` as its shifts divide
 * them -- 32 bits of quotient, the high part's overflow lost. */
u32 divide64(u32 low, u32 high, u32 by)
{
    u32 quotient = 0;
    for (int i = 0; i < 32; ++i)
    {
        high = high + high + (low >> 31);
        low += low;
        quotient += quotient;
        if (high >= by)
        {
            ++quotient;
            high -= by;
        }
    }
    return quotient;
}

}  // namespace stream

namespace
{

/* The milliseconds of `frames` frames at `rate` a second, through the 64-bit
 * product and division the code calls. */
u32 milliseconds(u32 frames, u32 rate)
{
    const uint64_t product = uint64_t(frames) * 1000;
    return stream::divide64(u32(product), u32(product >> 32), rate);
}

/* 0x523d90's (iSNDplatformpacketsize): the port's platform keeps no memory
 * of its own for a packet player. */
int32_t platformPacketBytes() { return 0; }

/* 0x4f3aa4's: stream `index` (0 to 15), 0 for none. */
u32 streamOf(App* app, int32_t index) { return index >= 0 && index < 0x10 ? kStreams(app, index) : 0; }

/* 0x4f3fd0's: the streams there are. */
int32_t streamsMade(App* app)
{
    int32_t n = 0;
    for (int32_t i = 0; i < 0x10; ++i)
        if (kStreams(app, i) != 0)
            ++n;
    return n;
}

/* 0x510a10's: the request of handle `handle`, 0 for none. */
u32 requestOfHandle(App* app, u32 handle)
{
    if (int32_t(handle) < 0)
        return 0;
    const u32 s = streamOf(app, int32_t(handle & 0xff));
    if (s == 0)
        return 0;
    const Stream& st = stream(app, s);
    for (int32_t i = 0; i < st.holds; ++i)
    {
        const u32 r = st.requests + u32(i) * kRequestSize;
        if (request(app, r).handle == handle)
            return r;
    }
    return 0;
}

/* 0x511210's: the memory a packet player of `packets` packets takes. */
u32 playerBytes(u32 packets)
{
    return packets * sizeof(Packet) + kPlayerOverhead + u32(platformPacketBytes());
}

/* 0x4f3a10's: the memory a stream of `requests` requests with a packet player
 * of `packets` packets takes. */
u32 streamBytes(u32 requests, u32 packets)
{
    return playerBytes(packets) + requests * kRequestSize + sizeof(Stream);
}

/* 0x4f3ab8's: request `handle` taken out of its stream, the rest moved up
 * (the playing one with them).  The stream. */
u32 takeOutRequest(App* app, u32 handle)
{
    const u32 s = kStreams(app, int32_t(handle & 0xff));
    Stream& st = stream(app, s);
    u32 kept = 0, to = 0, from = 0;
    for (int32_t i = 0; i < st.holds; ++i, from += kRequestSize)
    {
        const u32 r = st.requests + from;
        if (request(app, r).handle == handle)
            continue;
        if (st.playing == i)
            st.playing = int8_t(kept);
        const u32 d = st.requests + to;
        for (u32 k = 0; k < kRequestSize; k += 4)
            app->getMemory<u32>(d + k) = app->getMemory<u32>(r + k);
        ++kept;
        to += kRequestSize;
    }
    st.holds = int8_t(st.holds - 1);
    if (st.playing > st.holds)
        st.playing = int8_t(st.playing - 1);
    return s;
}

/* 0x5119b0's: a patch's settings as they are by default. */
void defaultSettings(PatchSettings& s)
{
    s.voiceMask = 0xffffffff;
    s.priority = 0;
    s.pitch = 0;
    s.level = 0x7f;
    s.pan = 0x40;
    s.send = 0;
    s.bendRange = 0;
    s.playPriority = 0;
}

/* 0x511bf0's (iSNDplatformcalcdatarate): the header's bytes a second, times
 * 256 -- its rate times channels times its representation's bytes a frame.
 * An unknown representation is an error, and the code goes on with the
 * bytes the caller left (`left`). */
int32_t dataRate(App* app, const StreamHeader& h, u32 left)
{
    const u32 frames = u32(h.rate) * (h.format & 3);
    const u32 representation = h.format & 0xfffc;
    u32 bytes = left;
    if (representation == 0xc)
        bytes = 0x88;
    else if (representation == 0x10)
        bytes = 0x33;
    else if (representation == 8)
        bytes = 0x100;
    else if (representation == 0)
        bytes = 0x200;
    else
        fail(app, kRateError, 0x1c, {0x550098, u32(h.format >> 2)});
    return imul(int32_t(frames), int32_t(bytes)) >> 8;
}

/* 0x5119d8's (iSNDpatchtohdr): the header and settings of patch `patch`, as
 * its tags give them -- the rate (0x5622 unless said), the channels, the
 * representation (from the bits a sample, or the compression), the frames
 * into `frames`.  0. */
int32_t patchToHeader(App* app, u32 patch, StreamHeader& header, PatchSettings& settings,
                     u32& frames)
{
    defaultSettings(settings);
    u32 bits = 0x10, compression = 0;
    Tag tag{patch + ((app->getMemory<uint8_t>(patch + 3) & 2) ? 8 : 4), 0, 0, 0};
    // The rate, and one channel.
    header.rate = 0x5622;
    header.format = uint16_t((header.format & 0xfffc) | 1);
    frames = 0;
    while (readTag(app, tag))
    {
        const u32 number = tag.number;
        switch (tag.tag)
        {
        case 0x81:
            bits = number;
            break;
        case 0x83:
            compression = number;
            break;
        case 0x91:
            settings.playPriority = int8_t(number);
            break;
        case 0x82:
            header.format = uint16_t((header.format & 0xfffc) | (number & 3));
            break;
        case 0x84:
            header.rate = uint16_t(number);
            break;
        case 0x85:
            frames = number;
            break;
        case 0x13:
            settings.send = int8_t(number);
            break;
        case 0xa:
            settings.bendRange = int8_t(number);
            break;
        case 5:
            settings.voiceMask = number;
            break;
        case 6:
            settings.priority = int8_t(number);
            break;
        default:
            break;
        }
    }
    // The representation: its bits on top of the channels' 2.
    const auto represent = [&](uint8_t representation) {
        header.format = uint16_t((header.format & 3) | representation);
    };
    if (compression != 0)
    {
        if (compression == 5)
            represent(0x18);
        else if (compression == 7)
            represent(0xc);
        else if (compression == 9)
            represent(0x10);
        else
            fail(app, kHeaderError, 0x64, {0x550014}, 0x54fff4);
    }
    else if (bits == 0x10)
        represent(0);
    else if (bits == 8)
        represent(8);
    else
        fail(app, kHeaderError, 0x77, {0x550040});
    return 0;
}

/* 0x511228's (SNDPKTPLAY_create): a packet player in the `size` bytes at
 * `memory`, its packets' free callback and its frames callback.  Its index;
 * -10 before SNDinit, -9 with 16, -6 for the platform's memory. */
int32_t createPlayer(App* app, u32 memory, u32 size, u32 freed, u32 frames)
{
    if (kInited(app) == 0)
        return kNotStarted;
    int32_t index = 0;
    if (playerOf(app, 0) != 0)
        for (;;)
        {
            ++index;
            if (index >= 0x10)
                return kNoVoices;
            if (playerOf(app, index) == 0)
                break;
        }
    if (platformPacketBytes() < 0)
        return -6;
    const u32 p = memory + u32(platformPacketBytes());
    const u32 left = size - u32(platformPacketBytes());
    kPlayers.set(app, index, p);
    PacketPlayer& pp = packetPlayer(app, p);
    pp.size = int16_t((left - kPlayerOverhead) / sizeof(Packet));
    pp.framesCallback = frames;
    pp.memory = memory;
    pp.freed = freed;
    pp.voice = -1;
    return index;
}

/* 0x5112d0's (SNDPKTPLAY_start): packet player `index` started on a voice,
 * the voice set up as the patch's settings (at `settingsAt`) and the play's
 * options (`optionsAt`) have it, and the platform's packet play started for
 * it, its sound the header at `headerAt`.  The voice's handle; -10 before
 * SNDinit, -9 for no voice, the platform's error. */
int32_t startPlayer(App* app, int32_t index, u32 headerAt, u32 settingsAt, u32 optionsAt)
{
    if (kInited(app) == 0)
        return kNotStarted;
    checkPlayOptions(app, optionsAt);
    const u32 p = playerOf(app, index);
    enterAudio(app);
    const PatchSettings& settings = record<PatchSettings>(app, settingsAt);
    const PlayOptions& options = record<PlayOptions>(app, optionsAt);
    // The voices' handle: allocVoices sets it before it gives back a voice, and it is read only then.
    u32 handle = 0;
    const int32_t allocated =
        allocVoices(app, settings.voiceMask, 1, uint8_t(settings.priority), handle);
    const int32_t v = allocated;
    if (v < 0)
    {
        leaveAudio(app);
        return kNoVoices;
    }
    PacketPlayer& pp = packetPlayer(app, p);
    pp.voice = int32_t(handle);
    pp.head = 0;
    pp.count = 0;
    pp.submitted = 0;
    pp.serial = 0;
    pp.inHardware = 0;
    pp.playing = -1;
    pp.header = record<StreamHeader>(app, headerAt);
    Voice& w = kVoices(app, v);
    w.bank = 0xff;
    w.pan = uint8_t(options.pan);
    w.pitch = settings.pitch;
    w.volumeStep = 0;
    w.envelopeStep = 0;
    w.envelopeTicks = 0x7fffffff;
    w.envelope = 0x7f0000;
    w.volume = int32_t(u32(int32_t(options.volume)) << 16);
    w.level = settings.level;
    w.patchPan = settings.pan;
    w.segments = 1;
    w.segment = 0;
    w.timbre20 = 0;
    w.spread = 1;
    w.bend = uint8_t(options.bend);
    w.timbreSend = settings.send;
    w.send = options.effectLevel;
    w.bendRange = int16_t(int32_t(settings.bendRange) * 100);
    w.group = 0;
    w.endsGroup = 0;
    w.envelopeSegments = w.volumeCurve = w.panCurve = w.bendCurve = w.volumeLfo = w.pitchLfo = 0;
    w.panAsked = options.pan;
    refreshPitch(app, v);
    refreshVolume(app, v);
    const int32_t send = idiv(imul(w.send, imul(w.timbreSend, kBusLevel(app))), 0x3f01);
    // The voice's pan as a signed byte, as the code takes it (sar 24).
    const int32_t played = playPackets(app, v, int8_t(w.pan), w.mixLevel, w.playedPitch, send,
                                      settings.playPriority, headerAt);
    if (played < 0)
    {
        freeVoice(app, v);
        leaveAudio(app);
        return played;
    }
    leaveAudio(app);
    return pp.voice;
}

/* 0x5114d4's (SNDPKTPLAY_submit): the packet `offered` (its frames and its
 * data) into packet player `index`'s ring.  Its serial; -10 before SNDinit,
 * -13 when the ring is full. */
int32_t submitPacket(App* app, int32_t index, const Offered& offered)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const u32 p = playerOf(app, index);
    PacketPlayer& pp = packetPlayer(app, p);
    if (pp.voice < 0)
        fail(app, kSubmitError, 0xc1, {0x54fde4});
    enterAudio(app);
    if (int32_t(int16_t(pp.count)) >= int32_t(pp.size) - 1)
    {
        leaveAudio(app);
        return kFull;
    }
    int32_t slot = int32_t(int16_t(pp.head)) + int32_t(int16_t(pp.count));
    if (slot >= pp.size)
        slot -= pp.size;
    Packet& packet = ringPacket(app, p, slot);
    packet.frames = offered.frames;
    packet.data = offered.data;
    packet.serial = pp.serial;
    pp.count = uint16_t(pp.count + 1);
    pp.submitted += offered.frames;
    const int32_t serial = pp.serial;
    pp.serial = serial + 1;
    leaveAudio(app);
    return serial;
}

/* 0x5115b8's (SNDPKTPLAY_submitspace): the packets packet player `index` has
 * room for; -10 before SNDinit. */
int32_t submitSpace(App* app, int32_t index)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const PacketPlayer& pp = packetPlayer(app, playerOf(app, index));
    if (pp.voice < 0)
        fail(app, kSpaceError, 0xf3, {0x54fe38});
    return int32_t(pp.size) - int32_t(int16_t(pp.count)) - 1;
}

/* 0x51162c's: the frames packet player `index` has outstanding, submitted
 * and in the hardware. */
int32_t framesOutstandingOf(App* app, int32_t index)
{
    const PacketPlayer& pp = packetPlayer(app, playerOf(app, index));
    if (pp.voice < 0)
        fail(app, kOutstandingError, 0x104, {0x54fe9c});
    return pp.submitted + pp.inHardware;
}

/* 0x511680's (SNDPKTPLAY_framesoutstanding): the same, in the library's lock;
 * -10 before SNDinit. */
int32_t framesOutstandingLocked(App* app, int32_t index)
{
    if (kInited(app) == 0)
        return kNotStarted;
    enterAudio(app);
    const int32_t frames = framesOutstandingOf(app, index);
    leaveAudio(app);
    return frames;
}

/* 0x511718's (SNDPKTPLAY_purge): the packets of packet player `index` with
 * serials `first` to `last` taken out of its ring (their free callback
 * called), the rest kept in order.  0; -10 before SNDinit. */
int32_t purgePackets(App* app, int32_t index, int32_t first, int32_t last)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const u32 p = playerOf(app, index);
    PacketPlayer& pp = packetPlayer(app, p);
    if (pp.voice < 0)
        fail(app, kPurgeError, 0x13d, {0x54ff70});
    enterAudio(app);
    int32_t to = int16_t(pp.head), from = int16_t(pp.head);
    const int32_t count = int16_t(pp.count);
    for (int32_t n = 0; n < count; ++n)
    {
        Packet& packet = ringPacket(app, p, from);
        if (packet.serial < first || packet.serial > last)
        {
            ringPacket(app, p, to) = packet;
            ++to;
            if (to >= pp.size)
                to = 0;
        }
        else
        {
            pp.count = uint16_t(pp.count - 1);
            pp.submitted -= packet.frames;
            // The code has the player, `to` and `from` in other registers too, which the callback does not read.
            packetGivenBack(app, pp.freed, packet.data);
        }
        if (++from >= pp.size)
            from = 0;
    }
    leaveAudio(app);
    return 0;
}

/* 0x51181c's (SNDPKTPLAY_stop): packet player `index`'s voice stopped, its
 * packets purged, the one the mixer has given back too.  0; -10 before
 * SNDinit. */
int32_t stopPlayer(App* app, int32_t index)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const u32 p = playerOf(app, index);
    PacketPlayer& pp = packetPlayer(app, p);
    if (pp.voice < 0)
        fail(app, kStopError, 0x178, {0x54ffbc});
    enterAudio(app);
    stopSound(app, u32(pp.voice));
    purgePackets(app, index, 0, 0x7fffffff);
    if (pp.freed != 0 && pp.playing >= 0)
    {
        const u32 data = ringPacket(app, p, pp.playing).data;
        packetGivenBack(app, pp.freed, data);
    }
    pp.voice = -1;
    leaveAudio(app);
    return 0;
}

/* 0x5118d0's (SNDPKTPLAY_destroy): packet player `index` no more.  0; -10
 * before SNDinit. */
int32_t destroyPlayer(App* app, int32_t index)
{
    if (kInited(app) == 0)
        return kNotStarted;
    kPlayers.set(app, index, 0);
    return 0;
}

/* 0x5118fc's: the mixer's next packet of packet player `index`: the one it
 * had given back, the next taken -- its frames into `frames`.  Its data, 0
 * for none. */
int32_t takeNextPacket(App* app, int32_t index, u32& frames)
{
    const u32 p = playerOf(app, index);
    PacketPlayer& pp = packetPlayer(app, p);
    if (pp.playing >= 0)
    {
        const u32 data = ringPacket(app, p, pp.playing).data;
        pp.playing = -1;
        packetGivenBack(app, pp.freed, data);
    }
    if (pp.count == 0)
        return 0;
    pp.playing = int16_t(pp.head);
    const Packet& packet = ringPacket(app, p, int16_t(pp.head));
    frames = packet.frames;
    pp.count = uint16_t(pp.count - 1);
    pp.head = uint16_t(pp.head + 1);
    pp.inHardware += packet.frames;
    pp.submitted -= packet.frames;
    if (int16_t(pp.head) >= pp.size)
        pp.head = 0;
    return int32_t(packet.data);
}

/* 0x511998's: `frames` frames of packet player `index` played by the
 * hardware, its frames callback told (the player's index and the frames): what
 * createPlayer's only caller sets for every player, as C++ (countPlayedFrames). */
void packetFramesHeard(App* app, int32_t index, u32 frames)
{
    const u32 c = playerOf(app, index);
    PacketPlayer& pp = packetPlayer(app, c);
    pp.inHardware -= int32_t(frames);
    if (pp.framesCallback != 0)
        countPlayedFrames(app, index, frames);
}

/* 0x4f3b44's: the packet player's free callback: the chunk of the packet's
 * data `data` given back to its stream's queue.  The queue's answer. */
int32_t giveBackPacket(App* app, u32 data)
{
    const u32 chunk = data - 0xc;
    const u32 s = kStreams(app, int32_t(app->getMemory<u32>(chunk) & 0xff));
    return int32_t(frontend::appwindow::streamFreeChunk(app, stream(app, s).queue, chunk));
}

/* 0x4f3b60's: the packet player's frames callback: `frames` frames of packet
 * player `index` played, counted off its stream's requests -- each played
 * through taken out. */
void countPlayedFrames(App* app, int32_t index, u32 frames)
{
    const u32 s = kStreams(app, int32_t(kPlayerStream(app, index)));
    u32 over = 0;
    for (;;)
    {
        const u32 r = stream(app, s).requests;
        Request& q = request(app, r);
        if (frames > q.inPlayer)
        {
            over = frames - q.inPlayer;
            frames -= over;
        }
        q.played += frames;
        q.inPlayer -= frames;
        if (q.played >= q.frames)
            takeOutRequest(app, q.handle);
        if (over == 0)
            break;
        frames = over;
        over = 0;
    }
}

/* 0x511ca0's: stream `index`'s queue's chunks to ask for at once: `count`.
 * 0; -10 before SNDinit, -8 for no stream. */
int32_t chunksAtOnce(App* app, u32 index, u32 count)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const u32 s = streamOf(app, int32_t(index));
    if (s == 0)
        return kNoSound;
    frontend::appwindow::streamSetLowWater(app, stream(app, s).queue, count);
    return 0;
}

/* 0x4f3ba4's (iSNDstreamparseheader): stream `s`'s header chunk `chunk`: its
 * patch made the request's header and data rate; a first header starts the
 * packet player, another of a different format waits for it to stop (2).
 * 0. */
int32_t parseHeader(App* app, u32 s, u32 chunk)
{
    Stream& st = stream(app, s);
    const u32 requestAt = playingRequest(st);
    Request& r = request(app, requestAt);
    u32 frames = 0;  // set by the patch's header first of all
    patchToHeader(app, chunk + 8, st.parsedHeader, st.parsedSettings, frames);
    r.frames = frames;
    frontend::appwindow::streamFreeChunk(app, st.queue, chunk);
    const int32_t rate = dataRate(app, st.parsedHeader, requestAt);
    r.dataRate = u32(rate);
    if (std::memcmp(&st.playingHeader, &st.parsedHeader, sizeof(StreamHeader)) != 0
        || std::memcmp(&st.playingSettings, &st.parsedSettings, sizeof(PatchSettings)) != 0)
    {
        if (st.playingHeader.rate != 0)
        {
            st.state = 2;
            return 0;
        }
        st.playingHeader = st.parsedHeader;
        st.playingSettings = st.parsedSettings;
    }
    if (st.state != 1)
    {
        const int32_t v = startPlayer(app, st.player, s + 0x1c, s + 0x24, s + 0x3c);
        st.voice = v;
        if (st.voice < 0)
            fail(app, kParseHeaderError, 0x115, {0x54ccd8});
        st.state = 1;
    }
    return 0;
}

/* 0x4f3cc8's (iSNDstreamparseloop): stream `s`'s loop chunk `chunk`: its
 * count the request's loop.  1. */
int32_t parseLoop(App* app, u32 s, u32 chunk)
{
    const Stream& st = stream(app, s);
    frontend::appwindow::streamFreeChunk(app, st.queue, chunk);
    // The chunk is read after it was given back, as the code does.
    request(app, playingRequest(st)).loop = app->getMemory<u32>(chunk + 8);
    return 1;
}

/* 0x4f3d00's (iSNDstreamparsedata): stream `s`'s data chunk `chunk`
 * submitted to its packet player as a packet -- the chunk marked with the
 * request's handle, its frames counted.  1. */
int32_t parseData(App* app, u32 s, u32 chunk)
{
    const Stream& st = stream(app, s);
    Request& r = request(app, playingRequest(st));
    // The packet offered: its frames and its data (the rest the player does not read).
    Offered offered{};
    offered.frames = int32_t(app->getMemory<u32>(chunk + 8));
    offered.data = chunk + 0xc;
    app->getMemory<u32>(chunk) = r.handle;
    r.inPlayer += u32(offered.frames);
    r.packets += 1;
    const int32_t submitted = submitPacket(app, st.player, offered);
    r.lastSubmitted = submitted;
    if (r.lastSubmitted < 0)
        fail(app, kParseDataError, 0x158, {0x54cd28, u32(r.lastSubmitted)}, 0x54cd14);
    if (r.submitted < 0)
        r.submitted = r.lastSubmitted;
    return 1;
}

/* 0x4f3dac's (iSNDstreamparseend): stream `s`'s end chunk `chunk`: the next
 * request plays.  1. */
int32_t parseEnd(App* app, u32 s, u32 chunk)
{
    Stream& st = stream(app, s);
    frontend::appwindow::streamFreeChunk(app, st.queue, chunk);
    st.playing = int8_t(st.playing + 1);
    return 1;
}

/* 0x4f3dc4's: stream `s`'s chunk handed on by its id; another given back.
 * What the handler gave (1 for another). */
int32_t parseChunk(App* app, u32 s, u32 chunk)
{
    switch (app->getMemory<u32>(chunk))
    {
    case kIdData:
        return parseData(app, s, chunk);
    case kIdHeader:
        return parseHeader(app, s, chunk);
    case kIdEnd:
        return parseEnd(app, s, chunk);
    case kIdLoop:
        return parseLoop(app, s, chunk);
    default:
        frontend::appwindow::streamFreeChunk(app, stream(app, s).queue, chunk);
        return 1;
    }
}

/* 0x4f3e1c's: whether stream `s` waits before it parses on: for the time its
 * request waits for, while the queue holds less -- unless the queue is done
 * (2).  1 to wait. */
int32_t waitsForQueue(App* app, u32 s)
{
    const Stream& st = stream(app, s);
    Request& r = request(app, playingRequest(st));
    if (r.dataRate == 0 || r.waits == 0)
        return 0;
    if (r.waits < 0)
        return 1;
    u32 bytes = frontend::appwindow::channelBytes(app, st.queue);
    if (bytes > kMaxQueuedBytes)
        bytes = kMaxQueuedBytes;
    if (divided(bytes * 1000, r.dataRate) >= u32(int32_t(r.waits)))
    {
        r.waits = 0;
        return 0;
    }
    const u32 state = frontend::appwindow::channelState(app, st.queue);
    if ((state & 0xff) != 2)
        return 1;
    r.waits = 0;
    return 0;
}

/* 0x4f3ebc's (iSNDstreamsystemtask): each stream with requests served: a new
 * header's player started once the old one has played out, then (unless it
 * waits) its queue's chunks parsed -- 10 at most, or as many as the player
 * has room for.  0; nothing while a surface is locked. */
int32_t streamSystemTask(App* app)
{
    if (ea::surfaceIsLocked(app))
        return 0;
    for (int32_t i = 0; i < 0x10; ++i)
    {
        safepoint(app);
        const u32 s = kStreams(app, i);
        if (s == 0 || stream(app, s).holds == 0)
            continue;
        Stream& st = stream(app, s);
        if (st.state == 2)
        {
            const int32_t left = framesOutstandingLocked(app, st.player);
            if (left > 0)
                continue;
            st.playingHeader = st.parsedHeader;
            stopPlayer(app, st.player);
            const int32_t v = startPlayer(app, st.player, s + 0x1c, s + 0x24, s + 0x3c);
            st.voice = v;
            if (st.voice < 0)
                fail(app, kTaskError, 0x235, {0x54cd74});
            st.state = 1;
        }
        const int32_t waits = waitsForQueue(app, s);
        if (waits != 0)
            continue;
        int32_t chunks = 10;
        if (st.state == 1)
        {
            const int32_t room = submitSpace(app, st.player);
            chunks = room;
            if (chunks == 0)
                continue;
        }
        enterAudio(app);
        // The loop's test: the last chunk's answer (0 the first time round, and while
        // the queue gives none).
        u32 handled = 0;
        for (;;)
        {
            safepoint(app);
            --chunks;
            const u32 chunk = frontend::appwindow::streamNextChunk(app, st.queue);
            if (chunk != 0)
            {
                const int32_t r = parseChunk(app, s, chunk);
                handled = u32(r);
            }
            if (handled == 0 || chunks <= 0)
                break;
        }
        leaveAudio(app);
    }
    return 0;
}

/* 0x4f4440's (SNDSTRM_purge): stream `index`'s player stopped, its queue
 * emptied when made here, its requests and headers cleared.  0; -10 before
 * SNDinit, -8 for no stream. */
int32_t purgeStream(App* app, int32_t index)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const u32 s = streamOf(app, index);
    if (s == 0)
        return kNoSound;
    Stream& st = stream(app, s);
    if (st.voice >= 0)
        stopPlayer(app, st.player);
    st.voice = -1;
    if (st.queueGiven == 0)
        frontend::appwindow::streamFlush(app, st.queue);
    st.holds = 0;
    st.playing = 0;
    st.state = 0;
    std::memset(&st.playingHeader, 0, sizeof(StreamHeader));
    std::memset(&st.parsedHeader, 0, sizeof(StreamHeader));
    std::memset(&st.playingSettings, 0, sizeof(PatchSettings));
    std::memset(&st.parsedSettings, 0, sizeof(PatchSettings));
    return 0;
}

/* 0x4f43c0's (SNDSTRM_destroy): stream `index` purged and gone -- its packet
 * player, its queue when made here; the last takes the streams' task.  0;
 * -10 before SNDinit, -8 for no stream. */
int32_t destroyStream(App* app, int32_t index)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const u32 s = streamOf(app, index);
    if (s == 0)
        return kNoSound;
    purgeStream(app, index);
    if (streamsMade(app) == 1)
    {
        stream::unscheduleTask(app, stream::SystemTask::Streams);
        kStreamerRestore.set(app, 0);
    }
    const Stream& st = stream(app, s);
    destroyPlayer(app, st.player);
    if (st.queueGiven == 0)
        frontend::appwindow::streamClose(app, st.queue);
    kStreams.set(app, index, 0);
    return 0;
}

/* 0x4f3a90's: every stream destroyed (the streams' restore).  0. */
int32_t destroyEveryStream(App* app)
{
    for (int32_t i = 0; i < 0x10; ++i)
        destroyStream(app, i);
    return 0;
}

/* 0x4f3fec's (iSNDstreamcreate): a stream of `requests` requests (1 to 127)
 * in the `size` bytes at `memory`, its packet player of `packets` packets,
 * the play's `options`; its queue `queue` when `given`, else one made in the
 * memory left.  The first stream adds the streams' task.  Its index; -10
 * before SNDinit, -9 with 16 streams. */
int32_t createStream(App* app, u32 options, u32 requests, u32 packets, u32 memory, u32 size,
                    u32 queue, u32 given)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if ((int32_t(requests) <= 0 || int32_t(requests) >= 0x80))
        fail(app, kCreateError, 0x280, {0x54cdc0, requests}, 0x54cdac);
    if (memory == 0)
        fail(app, kCreateError, 0x285, {0x54ce10}, 0x54cdac);
    int32_t slot = 0;
    if (kStreams(app, 0) != 0)
        for (;;)
        {
            ++slot;
            if (slot >= 0x10)
                return kNoVoices;
            if (kStreams(app, slot) == 0)
                break;
        }
    const u32 s = memory;
    Stream& st = stream(app, s);
    u32 free = memory + sizeof(Stream);
    size -= sizeof(Stream);
    st.requests = free;
    free += requests * kRequestSize;
    size -= requests * kRequestSize;
    const u32 playerAt = free;
    free += playerBytes(packets);
    size -= playerBytes(packets);
    st.player = createPlayer(app, playerAt, playerBytes(packets), 1u, 1u);
    if (st.player < 0)
        return st.player;
    kPlayerStream.set(app, st.player, int8_t(slot));
    if (given != 0)
    {
        if (int32_t(size) < 0)
            fail(app, kCreateError, 0x2b5, {0x54ce34}, 0x54ccb4);
        st.queue = queue;
        st.queueGiven = 1;
    }
    else
    {
        if (int32_t(size) < 0x6000)
            fail(app, kCreateError, 0x2c2, {0x54ce34}, 0x2c2);
        // stdcall: the memory's size pushed.
        const u32 made = frontend::appwindow::streamCreate(app, requests + 1, 1u, 1u, free, size);
        st.queue = made;
        st.queueGiven = 0;
        // The block's size: the call has nothing in its result register but the queue's, which a
        // reader that has no size to give leaves there.
        const u32 block = frontend::appwindow::channelRingSize(app, made);
        // The queue is to ask for a third of a block's chunks at once -- of the
        // stream the code names by the queue's address, which is none.
        chunksAtOnce(app, st.queue, u32(idiv(int32_t(block), 3)));
    }
    st.serial = 0;
    st.voice = -1;
    st.takes = int8_t(requests);
    st.options = record<PlayOptions>(app, options);
    if (streamsMade(app) == 0)
    {
        stream::scheduleTask(app, stream::SystemTask::Streams, 0, 1);
        kStreamerRestore.set(app, u32(Restore::Streams));
    }
    kStreams.set(app, slot, s);
    purgeStream(app, slot);
    return slot;
}

/* 0x4f4258's (iSNDstreamrequest): a request on stream `index` for time
 * `time`: of `bytes` bytes at `data` -- `how` 0 read from the queue, 1 read
 * from it whole, 2 the chunks given (`data`).  Its handle; -10 before SNDinit,
 * -8 for no stream, -13 when it is full, -1 for no chunks. */
int32_t requestStream(App* app, u32 index, u32 time, u32 bytes, u32 data, u32 how)
{
    if (kInited(app) == 0)
        return kNotStarted;
    const u32 s = streamOf(app, int32_t(index));
    if (s == 0)
        return kNoSound;
    enterAudio(app);
    Stream& st = stream(app, s);
    if (st.holds >= st.takes)
    {
        leaveAudio(app);
        return kFull;
    }
    Request& r = request(app, st.requests + u32(int32_t(st.holds)) * kRequestSize);
    if (how == 0 || how == 1)
    {
        r.chunks = how == 0 ? frontend::appwindow::streamOpenFile(app, st.queue, bytes, data, kIdEnd)
                            : frontend::appwindow::streamOpenMemory(app, st.queue, bytes, 0u, kIdEnd);
    }
    else
        r.chunks = data;
    if (r.chunks == 0)
    {
        leaveAudio(app);
        return -1;
    }
    st.serial = int32_t(u32(st.serial) + 0x100);
    if (st.serial < 0)
        st.serial = 0;
    r.handle = u32(st.serial) | index;
    r.waits = int16_t(time);
    st.holds = int8_t(st.holds + 1);
    r.dataRate = 0;
    r.submitted = -1;
    r.lastSubmitted = -1;
    r.played = 0;
    r.inPlayer = 0;
    r.packets = 0;
    r.loop = 0;
    // Its frames (and what the header gives) are the header's to set.
    leaveAudio(app);
    return int32_t(r.handle);
}

/* 0x4f2f50's (SNDSTRM_requeststatus): request `handle`'s state into the
 * four words at `out` -- 3 gone, 2 playing, 1 waiting, 0 not started -- with
 * the ms it has played and has left and those buffered.  0; -10 before
 * SNDinit, -8 for no stream. */
int32_t requestStatus(App* app, u32 handle, u32 out)
{
    RequestStatus& status = record<RequestStatus>(app, out);
    status = RequestStatus{};
    if (kInited(app) == 0)
        return kNotStarted;
    if (int32_t(handle) < 0)
        return kNoSound;
    const u32 s = streamOf(app, int32_t(handle & 0xff));
    if (s == 0)
        return kNoSound;
    enterAudio(app);
    const auto done = [&]() -> int32_t {
        leaveAudio(app);
        return 0;
    };
    const u32 r = requestOfHandle(app, handle);
    if (r == 0)
    {
        status.state = 3;
        return done();
    }
    const Request& q = request(app, r);
    if (q.submitted < 0)
    {
        status.state = 0;
        return done();
    }
    const Stream& st = stream(app, s);
    u32 rate;
    if (r == st.requests)
    {
        status.state = 2;
        rate = st.playingHeader.rate;
    }
    else
    {
        status.state = 1;
        rate = st.parsedHeader.rate;
    }
    status.played = milliseconds(q.played, rate);
    status.left = milliseconds(q.frames - q.played, rate);
    if (q.inPlayer > kMaxQueuedBytes)
        fail(app, kStatusError, 0x9b, {0x54cc78});
    status.buffered = divided(q.inPlayer * 1000, rate);
    return done();
}

}  // namespace

namespace stream
{

/* 0x4f3ebc (iSNDstreamsystemtask) as the tasks' run calls it
 * (port_snd_stream.h), and 0x4f3a90 as SNDrestore does
 * (port_snd_stream_calls.h). */
int32_t streamsTask(App* app)
{
    return streamSystemTask(app);
}

int32_t streamsRestored(App* app)
{
    return destroyEveryStream(app);
}

/* 0x5118fc and 0x511998 as the mixer calls them (port_snd_stream_calls.h). */
int32_t packetTaken(App* app, int32_t index, u32& frames)
{
    return takeNextPacket(app, index, frames);
}

void packetFramesPlayedOf(App* app, int32_t index, u32 frames)
{
    packetFramesHeard(app, index, frames);
}

/* 0x4f3a10, 0x4f3a60, 0x4f3a80, 0x4f2f50 and 0x4f43c0 as the movie player
 * calls them (port_snd_stream_calls.h). */
u32 streamMemoryOf(App* app, u32 requests, u32 packets)
{
    static_cast<void>(app);
    return streamBytes(requests, packets);
}

int32_t createQueued(App* app, u32 queue, u32 options, u32 requests, u32 packets,
                    u32 memory, u32 size)
{
    return createStream(app, options, requests, packets, memory, size, queue, 1);
}

int32_t requestData(App* app, u32 index, u32 time, u32 chunks)
{
    return requestStream(app, index, time, 0, chunks, 2);
}

int32_t requestStatusOf(App* app, u32 handle, u32 out)
{
    return requestStatus(app, handle, out);
}

int32_t destroyStreamOf(App* app, int32_t index)
{
    return destroyStream(app, index);
}

}  // namespace stream

}  // namespace port
}  // namespace nfs3hp
