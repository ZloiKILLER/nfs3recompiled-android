#include "port_snd_mixer.h"
#include "native_mix.h"
#include "port_snd_stream_calls.h"

#include <SDL3/SDL.h>
#include <initializer_list>

/* EA's SND mixer's set-up, rewritten (port_snd.h says how): what gives a mixer
 * channel the functions the mix (port_snd_mixer.cpp) uses.  iSNDmixstart
 * (port_snd_play.cpp) calls, through the tables the mixer's start fills, a
 * decoder's set-up for the sound's format and way of playing, its volume's and
 * its resampler's; setMixStep calls the resampler's step setter, which picks
 * the resampler by the step.
 *
 * The tables hold the MMX set, the only one the port has.  Of it, these are the
 * set-ups of the decoders the mixer knows -- PCM looped, once and streamed, XA
 * once, XA with an intro, XA stereo streamed from memory and from a file; the
 * others' are in port_snd_mixfuncs.cpp.
 *
 * A decoder's set-up, as the tables' entries take it (stdcall, 4 words): the
 * voice, the channel's decoder state, the sound's data and
 * length (or its stream), [esp+4] and [esp+8] more of the same, [esp+0xc] where
 * the decoder's function goes, [esp+0x10] the channel's second function.  The
 * state's size is what they give back.  Of the registers the original code leaves
 * changed, none is read by the one caller that counts (startChannel), nor by
 * the tables' entries in the game's code: they come back as they were. */
namespace nfs3hp
{
namespace port
{

namespace
{

constexpr Table<u32> kDecoderSetups{0x9f6a6c};   // the 28 set-ups, by format and way
constexpr Table<float> kXaFloats{0xa0baa0};        // 13 shifts of 16 nibbles each
constexpr Table<int32_t> kXaIntegers{0xa0bea0};
constexpr Table<u32> kPacketPlayers{0xa0b044};   // 16 packet players (0: none)
constexpr Var<int32_t> kReverbIdle{0xa0d2a0};      // blocks since a channel last sent; the tail stops at 500
constexpr u32 kReverbSendBuffer = 0xa0caa0;      // 16-bit stereo, a block of it

void setWord(App* app, u32 at, u32 value) { app->getMemory<u32>(at) = value; }
void setHalf(App* app, u32 at, uint16_t value) { app->getMemory<uint16_t>(at) = value; }
void setByte(App* app, u32 at, uint8_t value) { app->getMemory<uint8_t>(at) = value; }
u32 word(App* app, u32 at) { return app->getMemory<u32>(at); }

/* A frame's bytes as a shift's count: the code halves 1, 2 and 4 (an
 * arithmetic shift). */
u32 frameShift(int32_t frameBytes) { return u32(frameBytes >> 1); }

/* The decoders' set-ups from index `first` on. */
void fillSetups(App* app, int32_t first, std::initializer_list<u32> setups)
{
    for (const u32 s : setups)
        kDecoderSetups.set(app, first++, s);
}

}  // namespace

/* 0x52c9a0's: PCM played once: its data, its length in frames, and
 * `frameBytes` a frame; the decoder it is played with and the channel's second
 * function put where they go.  The state's size, 0x10. */
u32 setUpPcmOnce(App* app, u32 state, u32 data, u32 length, int32_t frameBytes, u32 decoderSlot,
                   u32 secondSlot)
{
    setWord(app, state + 4, 0);
    setWord(app, state, data);
    setWord(app, state + 8, length);
    setWord(app, state + 0xc, frameShift(frameBytes));
    setWord(app, decoderSlot, u32(Mix::DecodePcmOnce));
    setWord(app, secondSlot, u32(Mix::SecondPcmOnce));
    return 0x10;
}

/* 0x52ca48's: PCM looped from `loopStart` to `loopEnd`.  0x14. */
u32 setUpPcmLooped(App* app, u32 state, u32 data, u32 loopStart, u32 loopEnd, int32_t frameBytes,
                     u32 decoderSlot)
{
    setWord(app, state + 4, 0);
    setWord(app, state, data);
    setWord(app, state + 8, loopStart);
    setWord(app, state + 0xc, loopEnd);
    setWord(app, state + 0x10, frameShift(frameBytes));
    setWord(app, decoderSlot, u32(Mix::DecodePcmLooped));
    return 0x14;
}

/* 0x52cb74's: PCM streamed, its chunks from the stream's refill.  0x10. */
u32 setUpPcmStreamed(App* app, u32 state, int32_t frameBytes, u32 decoderSlot)
{
    setWord(app, state, 1);
    setWord(app, state + 4, 0);
    setWord(app, state + 8, 0);
    setWord(app, state + 0xc, frameShift(frameBytes));
    setWord(app, decoderSlot, u32(Mix::DecodePcmStreamed));
    return 0x10;
}

/* 0x529104's: XA played once: its data and length.  0x54. */
u32 setUpXaOnce(App* app, u32 state, u32 data, u32 length, u32 decoderSlot, u32 secondSlot)
{
    setWord(app, state + 0x18, 0);
    setHalf(app, state + 0x1c, 0);
    setHalf(app, state + 6, 0);
    setHalf(app, state + 4, 0);
    setWord(app, state + 0x10, data);
    setWord(app, state + 0x14, length);
    setWord(app, decoderSlot, u32(Mix::DecodeXaOnce));
    setWord(app, secondSlot, u32(Mix::SecondXaOnce));
    return 0x54;
}

/* 0x529534's: XA with an intro, then its loop (`loopStart`, `loopEnd`); the
 * decoder's place kept in the state.  0x9c. */
u32 setUpXaIntro(App* app, u32 state, u32 data, u32 length, u32 loopStart, u32 loopEnd,
                   u32 decoderSlot, u32 secondSlot)
{
    setWord(app, state + 0x18, 0);
    setHalf(app, state + 0x24, 0);
    setHalf(app, state + 6, 0);
    setHalf(app, state + 4, 0);
    setWord(app, state + 0x10, data);
    setWord(app, state + 0x14, length);
    setWord(app, state + 0x1c, loopStart);
    setWord(app, state + 0x20, loopEnd);
    setWord(app, state + 0x98, decoderSlot);
    setWord(app, decoderSlot, u32(Mix::DecodeXaIntro));
    setWord(app, secondSlot, 0);
    return 0x9c;
}

/* The history a stereo XA decoder starts from, the same in both. */
void clearStereoXa(App* app, u32 state)
{
    setWord(app, state + 0x1c, 0);
    setWord(app, state + 0x20, 0);
    setHalf(app, state + 6, 0);
    setHalf(app, state + 4, 0);
    setHalf(app, state + 0xa, 0);
    setHalf(app, state + 8, 0);
}

/* 0x52a354's: stereo XA streamed from memory, from `stream`.  0x90. */
u32 setUpXaStereoStream(App* app, u32 state, u32 stream, u32 decoderSlot, u32 secondSlot)
{
    setWord(app, state + 0x14, 1);
    clearStereoXa(app, state);
    setWord(app, state + 0x18, stream);
    setWord(app, decoderSlot, u32(Mix::DecodeXaStereoStream));
    setWord(app, secondSlot, 0);
    return 0x90;
}

/* 0x52d160's: the packet player whose voice is voice `voice` (its index), -1
 * for none. */
int32_t packetPlayerOfVoice(App* app, u32 voice)
{
    for (int32_t i = 0; i < 0x10; ++i)
    {
        const u32 player = kPacketPlayers(app, i);
        if (player != 0 && u32(voiceOfHandle(app, word(app, player))) == voice)
            return i;
    }
    return -1;
}

/* 0x52a5b4's: stereo XA streamed from a file through the packet player of
 * voice `voice`, from `stream`.  0x98. */
u32 setUpXaStereoFile(App* app, u32 voice, u32 state, u32 stream, u32 decoderSlot, u32 secondSlot)
{
    const int32_t player = packetPlayerOfVoice(app, voice);
    setWord(app, state + 0x14, 0);
    clearStereoXa(app, state);
    setWord(app, state + 0x28, 0);
    setWord(app, state + 0x24, u32(player));
    setWord(app, state + 0x18, stream);
    setWord(app, decoderSlot, u32(Mix::DecodeXaStereoFile));
    setWord(app, secondSlot, 0);
    return 0x98;
}

/* 0x51f750's and 0x51f850's: a mono and a stereo source's volume functions
 * (MMX): the add's slot and the volume's slot given the functions, the state
 * keeping where they are. */
void setUpMonoVolume(App* app, u32 state, u32 addSlot, u32 volumeSlot)
{
    setWord(app, state + 0x10, addSlot);
    setWord(app, addSlot, u32(Mix::AddMono));
    setWord(app, state + 0x14, volumeSlot);
    setWord(app, volumeSlot, u32(Mix::LevelsMono));
}

void setUpStereoVolume(App* app, u32 state, u32 addSlot, u32 volumeSlot)
{
    setWord(app, state + 8, addSlot);
    setWord(app, addSlot, u32(Mix::AddStereo));
    setWord(app, state + 0xc, volumeSlot);
    setWord(app, volumeSlot, u32(Mix::LevelsStereo));
}

/* 0x5203a0's and 0x5207e4's: a mono and a stereo resampler (MMX): its position
 * and fraction at the start, its history empty, its step setter, frames-needed
 * and resampling slots kept, the step setter given its function. */
void setUpMonoResampler(App* app, u32 state, u32 stepSlot, u32 neededSlot, u32 resampleSlot)
{
    setWord(app, state, 0);
    setWord(app, state + 4, 0);
    setByte(app, state + 0x10, 0);
    setHalf(app, state + 0xe, 0);
    setByte(app, state + 0x11, 0);
    setByte(app, state + 0x12, 1);
    setWord(app, state + 0x14, stepSlot);
    setWord(app, state + 0x18, neededSlot);
    setWord(app, state + 0x1c, resampleSlot);
    setWord(app, word(app, state + 0x14), u32(Mix::StepMono));
}

void setUpStereoResampler(App* app, u32 state, u32 stepSlot, u32 neededSlot, u32 resampleSlot)
{
    setWord(app, state, 0);
    setWord(app, state + 4, 0);
    setByte(app, state + 0x14, 0);
    setByte(app, state + 0x15, 0);
    setByte(app, state + 0x16, 0);
    setWord(app, state + 0x18, stepSlot);
    setWord(app, state + 0x1c, neededSlot);
    setWord(app, state + 0x20, resampleSlot);
    setWord(app, word(app, state + 0x18), u32(Mix::StepStereo));
}

namespace
{

/* A resampler's functions for a step under, at and over 1 (0x10000): the
 * frames-needed function and the resampler. */
struct StepFunctions
{
    u32 needed, resample;
};

/* The step setters: the step (16.16) kept, the history dropped when it crosses
 * 1 (or, from past 1, comes back to it or under); the resampler and its
 * frames-needed picked by the step against 1.  `flags` is where the history's
 * three flags are, `slots` where the two slots are. */
void setResamplerStep(App* app, u32 state, u32 step, u32 flags, u32 slots, const StepFunctions& under,
                      const StepFunctions& same, const StepFunctions& over)
{
    const u32 old = word(app, state + 8);
    const bool keep = (old < 0x10000 && step < 0x10000) || step == old || (old > 0x10000 && step > 0x10000);
    if (!keep)
    {
        setByte(app, state + flags, 0);
        setByte(app, state + flags + 1, 0);
        setByte(app, state + flags + 2, 0);
        setWord(app, state + 4, 0);
        setWord(app, state, 0);
    }
    setWord(app, state + 8, step);
    const StepFunctions& pick = step < 0x10000 ? under : step == 0x10000 ? same : over;
    setWord(app, word(app, state + slots), pick.needed);
    setWord(app, word(app, state + slots + 4), pick.resample);
}

}  // namespace

/* 0x5202fc's and 0x520740's: the mono and the stereo resampler by its step. */
void setMonoStep(App* app, u32 state, u32 step)
{
    setResamplerStep(app, state, step, 0x10, 0x18, {u32(Mix::NeededMonoUnder), u32(Mix::ResampleMonoUnder)}, {u32(Mix::NeededMonoSame), u32(Mix::ResampleMonoSame)}, {u32(Mix::NeededMonoOver), u32(Mix::ResampleMonoOver)});
}

void setStereoStep(App* app, u32 state, u32 step)
{
    setResamplerStep(app, state, step, 0x14, 0x1c, {u32(Mix::NeededStereoUnder), u32(Mix::ResampleStereoUnder)}, {u32(Mix::NeededStereoSame), u32(Mix::ResampleStereoSame)}, {u32(Mix::NeededStereoOver), u32(Mix::ResampleStereoOver)});
}

/* 0x521d80's: the PCM decoders' first set-ups' table, the MMX set's. */
void pickPcmFirstSetups(App* app)
{
    fillSetups(app, 0, {u32(Mix::SetupPcmOnce1), u32(Mix::SetupPcmLooped1), u32(Mix::SetupPcmStreamed1), u32(Mix::SetupPcmFile1), u32(Mix::SetupPcmOnce2), u32(Mix::SetupPcmLooped2), u32(Mix::SetupPcmStreamed2), u32(Mix::SetupPcmFile2)});
}

/* 0x521e60's: the second table of the PCM set-ups. */
void pickPcmSecondSetups(App* app)
{
    fillSetups(app, 8, {u32(Mix::SetupPcmOnce2b), u32(Mix::SetupPcmLooped2b), u32(Mix::SetupPcmStreamed2b), u32(Mix::SetupPcmFile2b), u32(Mix::SetupPcmOnce4), u32(Mix::SetupPcmLooped4), u32(Mix::SetupPcmStreamed4), u32(Mix::SetupPcmFile4)});
}

/* 0x521f30's: the XA float table: for each of 13 shifts, the 16 nibbles
 * (signed, at the top of a word) shifted down, as floats. */
void fillXaFloatTable(App* app)
{
    for (int32_t shift = 0; shift < 13; ++shift)
        for (int32_t k = 0; k < 16; ++k)
            kXaFloats.set(app, shift * 16 + k, float((int32_t(uint32_t(k) << 28) >> 16) >> shift));
}

/* 0x521f7c's: the same as integers, times 256. */
void fillXaIntegerTable(App* app)
{
    for (int32_t shift = 0; shift < 13; ++shift)
        for (int32_t k = 0; k < 16; ++k)
            kXaIntegers.set(app, shift * 16 + k, ((int32_t(uint32_t(k) << 28) >> 16) >> shift) * 256);
}

/* 0x521fc0's: the XA decoders' set-ups' table, its tables first. */
void pickXaSetups(App* app)
{
    fillXaFloatTable(app);
    fillXaIntegerTable(app);
    fillSetups(app, 16, {u32(Mix::SetupXaOnce), u32(Mix::SetupXaIntro), u32(Mix::SetupXaStream), u32(Mix::SetupXaPacket), u32(Mix::SetupXaStereoOnce), u32(Mix::SetupXaStereoIntro), u32(Mix::SetupXaStereoStream), u32(Mix::SetupXaStereoFile)});
}

/* 0x5220a0's: the last of the decoders' set-ups' tables. */
void pickLastSetups(App* app)
{
    kDecoderSetups.set(app, 24, u32(Mix::SetupCoded));
    kDecoderSetups.set(app, 26, u32(Mix::SetupCodedStream));
    kDecoderSetups.set(app, 27, u32(Mix::SetupCodedPacket));
}

/* 0x5230b8's: the reverb's start: its send cleared, its tail run out (500).
 * What the clearing gives back. */
int32_t startReverbTail(App* app)
{
    kReverbIdle.set(app, 0x1f4);
    mix::accumulatorCleared(app, kReverbSendBuffer, 0x200);
    return 0;
}

/* The decoders' set-ups here as the tables' entries do them (port_snd_mixer.h),
 * from the set-up's arguments as the comment above says. */

int32_t pcmOnceDecoder(App* app, const DecoderStart& d, int32_t frameBytes)
{
    return int32_t(setUpPcmOnce(app, d.state, d.data, d.length, frameBytes, d.decoderSlot, d.secondSlot));
}

int32_t pcmLoopedDecoder(App* app, const DecoderStart& d, int32_t frameBytes)
{
    setWord(app, d.secondSlot, 0);
    return int32_t(setUpPcmLooped(app, d.state, d.data, d.loopStart, d.loopEnd, frameBytes, d.decoderSlot));
}

int32_t pcmStreamedDecoder(App* app, const DecoderStart& d, int32_t frameBytes)
{
    setWord(app, d.secondSlot, 0);
    return int32_t(setUpPcmStreamed(app, d.state, frameBytes, d.decoderSlot));
}

int32_t xaOnceDecoder(App* app, const DecoderStart& d)
{
    return int32_t(setUpXaOnce(app, d.state, d.data, d.length, d.decoderSlot, d.secondSlot));
}

int32_t xaIntroDecoder(App* app, const DecoderStart& d)
{
    return int32_t(setUpXaIntro(app, d.state, d.data, d.length, d.loopStart, d.loopEnd, d.decoderSlot, d.secondSlot));
}

int32_t xaStereoStreamDecoder(App* app, const DecoderStart& d)
{
    return int32_t(setUpXaStereoStream(app, d.state, d.length, d.decoderSlot, d.secondSlot));
}

int32_t xaStereoFileDecoder(App* app, const DecoderStart& d)
{
    return int32_t(setUpXaStereoFile(app, d.voice, d.state, d.length, d.decoderSlot, d.secondSlot));
}

/* A channel's start's calls through the tables and the slots (port_snd_mixer.h
 * says how): each typed function called as C++. */

int32_t decoderSetUp(App* app, u32 setup, const DecoderStart& d)
{
    switch (setup)
    {
    case u32(Mix::SetupPcmOnce1): return pcmOnceDecoder(app, d, 1);
    case u32(Mix::SetupPcmLooped1): return pcmLoopedDecoder(app, d, 1);
    case u32(Mix::SetupPcmStreamed1): return pcmStreamedDecoder(app, d, 1);
    case u32(Mix::SetupPcmFile1): return pcmFileDecoder(app, d, 1);
    case u32(Mix::SetupPcmOnce2): return pcmOnceDecoder(app, d, 2);
    case u32(Mix::SetupPcmLooped2): return pcmLoopedDecoder(app, d, 2);
    case u32(Mix::SetupPcmStreamed2): return pcmStreamedDecoder(app, d, 2);
    case u32(Mix::SetupPcmFile2): return pcmFileDecoder(app, d, 2);
    case u32(Mix::SetupPcmOnce2b): return pcmOnceDecoder(app, d, 2);
    case u32(Mix::SetupPcmLooped2b): return pcmLoopedDecoder(app, d, 2);
    case u32(Mix::SetupPcmStreamed2b): return pcmStreamedDecoder(app, d, 2);
    case u32(Mix::SetupPcmFile2b): return pcmFileDecoder(app, d, 2);
    case u32(Mix::SetupPcmOnce4): return pcmOnceDecoder(app, d, 4);
    case u32(Mix::SetupPcmLooped4): return pcmLoopedDecoder(app, d, 4);
    case u32(Mix::SetupPcmStreamed4): return pcmStreamedDecoder(app, d, 4);
    case u32(Mix::SetupPcmFile4): return pcmFileDecoder(app, d, 4);
    case u32(Mix::SetupXaOnce): return xaOnceDecoder(app, d);
    case u32(Mix::SetupXaIntro): return xaIntroDecoder(app, d);
    case u32(Mix::SetupXaStream): return xaStreamDecoder(app, d);
    case u32(Mix::SetupXaPacket): return xaPacketDecoder(app, d);
    case u32(Mix::SetupXaStereoOnce): return xaStereoOnceDecoder(app, d);
    case u32(Mix::SetupXaStereoIntro): return xaStereoIntroDecoder(app, d);
    case u32(Mix::SetupXaStereoStream): return xaStereoStreamDecoder(app, d);
    case u32(Mix::SetupXaStereoFile): return xaStereoFileDecoder(app, d);
    case u32(Mix::SetupCoded): return codedDecoder(app, d);
    case u32(Mix::SetupCodedStream): return codedStreamDecoder(app, d);
    case u32(Mix::SetupCodedPacket): return codedPacketDecoder(app, d);
    default:
        return 0;
    }
}

int32_t volumeSetUp(App* app, u32 setup, u32 state, u32 addSlot, u32 volumeSlot)
{
    switch (setup)
    {
    case u32(Mix::SetupMono8Volume): monoVolumeHooked(app, state, addSlot, volumeSlot); break;
    case u32(Mix::SetupStereo8Volume): stereoVolumeHooked(app, state, addSlot, volumeSlot); break;
    case u32(Mix::SetupMonoVolume): setUpMonoVolume(app, state, addSlot, volumeSlot); break;
    case u32(Mix::SetupStereoVolume): setUpStereoVolume(app, state, addSlot, volumeSlot); break;
    default:
        return 0;
    }
    return 0;
}

int32_t resamplerSetUp(App* app, u32 setup, u32 state, u32 stepSlot, u32 neededSlot,
                      u32 resamplerSlot)
{
    switch (setup)
    {
    case u32(Mix::SetupMono8Resampler): mono8ResamplerSetUp(app, state, stepSlot, neededSlot, resamplerSlot); break;
    case u32(Mix::SetupStereo8Resampler): stereo8ResamplerSetUp(app, state, stepSlot, neededSlot, resamplerSlot); break;
    case u32(Mix::SetupMonoResampler): setUpMonoResampler(app, state, stepSlot, neededSlot, resamplerSlot); break;
    case u32(Mix::SetupStereoResampler): setUpStereoResampler(app, state, stepSlot, neededSlot, resamplerSlot); break;
    default:
        return 0;
    }
    return 0;
}

int32_t resamplerStepSet(App* app, u32 setter, u32 state, u32 step)
{
    switch (setter)
    {
    case u32(Mix::Step8Mono): mono8StepSet(app, state, step); break;
    case u32(Mix::Step8Stereo): stereo8StepSet(app, state, step); break;
    case u32(Mix::StepMono): setMonoStep(app, state, step); break;
    case u32(Mix::StepStereo): setStereoStep(app, state, step); break;
    default:
        return 0;
    }
    return 0;
}

int32_t volumeLevelsSet(App* app, u32 setter, u32 state, u32 left, u32 right)
{
    switch (setter)
    {
    case u32(Mix::Levels8Mono):
    case u32(Mix::LevelsMono): monoLevelsSet(app, state, left, right); break;
    case u32(Mix::Levels8Stereo):
    case u32(Mix::LevelsStereo): stereoLevelsSet(app, state, left, right); break;
    default:
        return 0;
    }
    return 0;
}

}  // namespace port
}  // namespace nfs3hp
