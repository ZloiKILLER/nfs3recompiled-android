#include "port_snd_mixer.h"
#include "port_snd_calls.h"
#include "native_mix.h"

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstring>

/* EA's SND effects (cmn\seffect.c, cmn\sfxlevel.c, win\sdfxinit.c) and the
 * mixer's start (mix\smixer.c), rewritten (port_snd.h says how).  One effect
 * bus: its type, its two parameters and its master level at 0xa0a25c (0x10 a
 * bus); a voice sends to it at its own level (+0x39) scaled by the bus's.  The
 * reverb: 4 delay lines in 0xa0d2b4.. of prime lengths, their state at
 * 0xa181b0..0xa18200, their gains at 0x56ae3c; the mixer (port_snd_mixer.cpp)
 * runs it.  The mixer's start: its tables of functions (the MMX set), its
 * three buffers, its output for the card's format.
 *
 * Each is here as C++ with arguments and a result; the float arithmetic is the
 * code's in double with float stores (the port's x87 is double). */
namespace nfs3hp
{
namespace port
{

namespace
{

/* A bus: its effect type, its master level (0..127) and its two parameters. */
struct Bus
{
    int32_t type, level, first, second;
};
static_assert(sizeof(Bus) == 0x10, "SND's effect bus");

constexpr Records<Bus> kBuses{0xa0a25c};
constexpr Var<u32> kSetFx{0x9ef654};                // non-0 once SNDfxinitbus has set the bus type: eacsnd's start applies it
constexpr Table<u32> kFxFunctions{0x9f6a60};        // non-0 once the reverb's set-up has set: its start, its send, its end
constexpr Var<uint8_t> kIntegerSend{0x9f6a5b};        // the reverb's send in 16 bits, as the MMX set has it
constexpr Var<uint8_t> kFrameShift{0x9f6a5a};         // the accumulator's frame shift (0: 16-bit stereo)
constexpr Var<u32> kOutputFunction{0x9f6b20};
constexpr Var<uint16_t> kBlockBytes{0x9f6a58};        // a 256-frame block's output, in bytes
constexpr Var<u32> kAccumulator{0x9fbca8}, kDecoded{0x9fbcac}, kResampled{0x9fbcb0};
constexpr int32_t kChannelCount = 16;

// The reverb's delay lines and what is kept for them: a line's four words
// each lie at 4 bytes a line from the base.
constexpr Table<u32> kLineStarts{0xa181d0};         // the line's first word
constexpr Table<u32> kReadAt{0xa181b0}, kStartAt{0xa181c0}, kStateAt{0xa181e0}, kEndAt{0xa181f0};
constexpr Table<u32> kWriteAt{0xa0d2a0};
constexpr Table<float> kGaps{0x56ae2c}, kGains{0x56ae3c};
constexpr Var<double> kLineGrowth{0x551b00};
constexpr u32 kFirstLine = 0xa0d2b4, kLinesBytes = 0xaf00;

constexpr Where kSetFxError{0x54eb00, 0x54eb10}, kFxLevelError{0x54eb4c, 0x54eb5c};
constexpr Where kInitBusError{0x54b41c, 0x54b42c}, kMasterError{0x54b41c, 0x54b540}, kReinitError{0x54e184, 0x54e194};

/* fistp after __CHP: `value` towards 0, the x87's "integer indefinite" past the
 * integer's range. */
int32_t truncated(double value)
{
    if (!(value > -2147483649.0 && value < 2147483648.0))
        return INT32_MIN;
    return int32_t(value);
}

/* The smallest prime from `n` on (2 for what is below it). */
int32_t primeFrom(int32_t n)
{
    if (n < 2)
        return 2;
    for (;; ++n)
    {
        bool prime = true;
        for (int32_t d = 2; int64_t(d) * d <= n; ++d)
            if (n % d == 0)
            {
                prime = false;
                break;
            }
        if (prime)
            return n;
    }
}

/* The effect bus's send of voice `index`: the voice's bytes at +0x38 (the
 * timbre's) and +0x39 (the level it sends at) for bus `bus`. */
int8_t& timbreSend(App* app, int32_t index, int32_t bus)
{
    return record<int8_t>(app, kVoices.address(index) + offsetof(Voice, timbreSend) + u32(bus));
}

int8_t& sendOf(App* app, int32_t index, int32_t bus)
{
    return record<int8_t>(app, kVoices.address(index) + offsetof(Voice, send) + u32(bus));
}

/* Voice `index`'s send to bus `bus` at `level` (0..127): the voice's timbre's
 * send times it times the bus's level, over 0x3f01, to the mixer.  The
 * mixer's answer. */
int32_t sendVoice(App* app, int32_t index, int32_t bus, int32_t level, int32_t& scaled)
{
    sendOf(app, index, bus) = int8_t(level);
    scaled = idiv(imul(imul(timbreSend(app, index, bus), level), kBuses(app, bus).level), 0x3f01);
    return voiceSendLevel(app, index, scaled);
}

}  // namespace

/* 0x523200's: the smallest prime from `rate` times `seconds` (towards 0) on:
 * the length of a delay line. */
int32_t reverbLineLength(int32_t rate, float seconds)
{
    return primeFrom(truncated(double(rate) * double(seconds)));
}

/* 0x52325c's: the reverb started for `rate`: its delay lines cleared, each of
 * the 4 a prime length on from the last (the first 0.1 s long, each next the
 * last's times 0x551b00), its gain 1 less the one in 0x56ae2c on. */
void startReverb(App* app, int32_t rate)
{
    std::memset(&app->getMemory<uint8_t>(kFirstLine), 0, kLinesBytes);
    u32 line = kFirstLine;
    float seconds = 0.1f;
    for (int32_t i = 1; i <= 4; ++i)
    {
        kLineStarts.set(app, i, line);
        const int32_t length = reverbLineLength(rate, seconds);
        kGains.set(app, i, float(1.0 - double(kGaps(app, i))));
        const u32 start = kLineStarts(app, i);
        line += u32(length) * 4;
        const u32 last = u32(length) * 4 - 4 + start;
        kReadAt.set(app, i, start);
        kStartAt.set(app, i, start);
        kEndAt.set(app, i, last);
        kWriteAt.set(app, i, last);
        kStateAt.set(app, i, 0);
        seconds = float(double(seconds) * kLineGrowth(app));
    }
}

/* 0x502ff0's (iSNDwinsetfx): the bus's effect type `type` made the mixer's:
 * none (0), or one of the reverbs (5..120) -- the reverb started at the mixer's
 * rate, its functions the mixer's.  0; an error for another type. */
int32_t applyBusEffect(App* app, u32 type)
{
    if (type == 0)
        return 0;
    bool known = false;
    for (const u32 t : {5u, 10u, 20u, 30u, 40u, 50u, 100u, 110u, 120u})
        known = known || type == t;
    if (!known)
        return fail(app, kSetFxError, 0x24, {0x54eb20, type}, type);
    startReverb(app, int32_t(kMixRate(app)));
    kFxFunctions.set(app, 0, 1);
    kFxFunctions.set(app, 1, 1);
    kFxFunctions.set(app, 2, 1);
    return 0;
}

/* 0x5030ac's: bus effect type `type` set where eacsnd's start finds it, and
 * now when the library runs.  0. */
int32_t setBusType(App* app, u32 type)
{
    kSetFx.set(app, 1);
    if (kInited(app) != 0)
        applyBusEffect(app, type);
    return 0;
}

/* 0x5030d0's (SNDfxlevel): the send to bus `bus` (0 only) of the sound
 * `handle` set to `level` (0..127): the voice's, or each playing voice's of
 * its group -- scaled by the bus's level.  What the voice's send gave back (0
 * with none); -10 before SNDinit, -8 for no sound.  A level an error let by is
 * the next group voice's too: the code keeps what it computed in the register
 * that held the level. */
int32_t setBusSend(App* app, u32 handle, int32_t bus, int32_t level)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (bus >= 1 || bus < 0)
        fail(app, kFxLevelError, 0x3a, {0x54eb68, u32(bus)}, 0x3a);
    if (level > 0x7f || level < 0)
        fail(app, kFxLevelError, 0x3d, {0x54eb90, u32(level)}, 0x3d);
    enterAudio(app);
    const int32_t index = voiceOfHandle(app, handle);
    if (index < 0)
    {
        leaveAudio(app);
        return kNoSound;
    }
    const uint8_t group = kVoices(app, index).group;
    int32_t scaled;
    int32_t sent = 0;
    if (group == 0)
        sent = sendVoice(app, index, bus, level, scaled);
    else
        for (int32_t i = 0; i < kVoiceCount; ++i)
        {
            const Voice& w = kVoices(app, i);
            if (w.group != group || w.state != 1 || w.handle < 0)
                continue;
            sent = sendVoice(app, i, bus, level, scaled);
            level = scaled;
        }
    leaveAudio(app);
    return sent;
}

/* 0x4e9dfc's (SNDfxmasterlevel): bus `bus`'s master level set to `level`
 * (0..127), each voice's send set again with it.  0. */
int32_t setBusMaster(App* app, int32_t bus, int32_t level)
{
    if (bus < 0 || bus >= 1)
        fail(app, kMasterError, 0xc2, {0x54b554, u32(bus)}, u32(bus));
    if (level < 0 || level > 0x7f)
        fail(app, kMasterError, 0xc8, {0x54b57c, u32(level)}, 0x54b540);
    kBuses(app, bus).level = level;
    // 0x5030c4's: nothing to do for the bus's level (it gives 0).
    for (int32_t i = 0; i < kVoiceCount; ++i)
        setBusSend(app, u32(kVoices(app, i).handle), bus, sendOf(app, i, bus));
    return 0;
}

/* 0x4e9c70's (SNDfxinitbus): bus `bus` (0 only) set to effect type `type` with
 * parameters `first` and `second` (-1 for 127), its master level `level` (0
 * for no effect).  What setBusMaster gave. */
int32_t initEffectBus(App* app, int32_t bus, u32 type, int32_t first, int32_t second, int32_t level)
{
    if (bus < 0 || bus >= 1)
        fail(app, kInitBusError, 0x52, {0x54b43c, u32(bus)}, 0x54b42c);
    if (first == -1)
        first = 0x7f;
    else if (first < 0 || first > 0x7f)
        fail(app, kInitBusError, 0x5a, {0x54b468, u32(first)}, 0x5a);
    if (second == -1)
        second = 0x7f;
    else if (second < 0 || second > 0x7f)
        fail(app, kInitBusError, 0x62, {0x54b48c, u32(second)}, 0x54b42c);
    Bus& b = kBuses(app, bus);
    b.type = int32_t(type);
    b.first = first;
    b.second = second;
    const int32_t set = setBusType(app, type);
    if (kInited(app) == 0)
    {
        if (set < 0)
            fail(app, kInitBusError, 0x7b, {0x54b4f8}, 0x7b);
    }
    else if (set < 0)
        fail(app, kInitBusError, 0x74, {0x54b4b0}, u32(set));
    return setBusMaster(app, bus, type == 0 ? 0 : level);
}

/* 0x500008's (iSNDmixreinit): the mixer's output function and its block's
 * bytes for the card's format (the low byte of `formats`: 8, 2, 4, 1 in that order
 * of preference).  0; an error for another. */
int32_t setMixerOutput(App* app, u32 formats)
{
    const u32 format = formats & 0xff;
    struct Output
    {
        u32 function;
        uint16_t bytes;
    };
    Output output;
    if (format & 8)
        output = {0x9f6b18, 0x400};
    else if (format & 2)
        output = {0x9f6b10, 0x200};
    else if (format & 4)
        output = {0x9f6b14, 0x200};
    else if (format & 1)
        output = {0x9f6b0c, 0x100};
    else
    {
        fail(app, kReinitError, 0xbc, {0x54e1a4}, formats);
        return 0;
    }
    kOutputFunction.set(app, app->getMemory<u32>(output.function));
    kBlockBytes.set(app, output.bytes);
    return 0;
}

/* 0x4ffd84's: the mixer's functions, the MMX set (the only one the port has):
 * its volume functions, resamplers and outputs; the send in 16
 * bits and the accumulator's frames unshifted.  The code leaves the output
 * function in its result. */
u32 pickMixerFunctions(App* app)
{
    struct Set
    {
        u32 at, value;
    };
    static const Set sets[] = {
        {0x9f6adc, u32(Mix::SetupMono8Volume)}, {0x9f6ae0, u32(Mix::SetupStereo8Volume)}, {0x9f6ae4, u32(Mix::SetupMonoVolume)}, {0x9f6ae8, u32(Mix::SetupStereoVolume)},
        {0x9f6afc, u32(Mix::SetupMono8Resampler)}, {0x9f6b00, u32(Mix::SetupStereo8Resampler)}, {0x9f6b04, u32(Mix::SetupMonoResampler)}, {0x9f6aec, u32(Mix::SetupMono8Resampler)},
        {0x9f6af0, u32(Mix::SetupStereo8Resampler)}, {0x9f6af4, u32(Mix::SetupMonoResampler)}, {0x9f6b08, u32(Mix::SetupStereoResampler)}, {0x9f6af8, u32(Mix::SetupStereoResampler)},
        {0x9f6b0c, u32(Mix::OutputMono8)}, {0x9f6b10, u32(Mix::OutputStereo8)}, {0x9f6b18, u32(Mix::OutputStereo16)},
        {0x9f6b14, u32(Mix::OutputMono16)}};
    kIntegerSend.set(app, 1);
    for (const Set& s : sets)
        store(app, s.at, s.value);
    kFrameShift.set(app, 0);
    return u32(Mix::OutputStereo16);
}

/* 0x4fff18's (iSNDmixinit): the mixer started for the card's format `format`,
 * a channel that ended is told to freeVoice: its tables, its 3 buffers
 * 8-aligned, its functions, its output; its channels free, its accumulator
 * cleared, the effect's start.  0. */
int32_t startMixer(App* app, u32 format)
{
    pickPcmFirstSetups(app);
    pickPcmSecondSetups(app);
    pickXaSetups(app);
    pickLastSetups(app);
    kAccumulator.set(app, 0x9f6b28);
    kDecoded.set(app, 0x9f7330);
    kResampled.set(app, 0x9fb498);
    for (const Var<u32>& buffer : {kAccumulator, kDecoded, kResampled})
        buffer.set(app, (buffer(app) + 7) & ~7u);
    pickMixerFunctions(app);
    setMixerOutput(app, format);
    for (int32_t i = 0; i < kChannelCount; ++i)
        kChannels(app, i).playing = 0;
    const u32 accumulator = kAccumulator(app);
    mix::accumulatorCleared(app, accumulator, 0x200);
    // The effect's start, which takes no argument: the reverb's, once its set-up has set it.
    if (kFxFunctions(app, 0) != 0)
        startReverbTail(app);
    return 0;
}

}  // namespace port
}  // namespace nfs3hp

