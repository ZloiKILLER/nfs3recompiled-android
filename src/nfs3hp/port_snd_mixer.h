#ifndef NFS3HP_PORT_SND_MIXER_H
#define NFS3HP_PORT_SND_MIXER_H

#include "port_snd.h"
#include "port_sound_calls.h"

/* The mixer of EA's SND library and what starts it, rewritten (port.h says
 * how): the mixer's set-ups for a channel's decoder, volume and resampler, and
 * the tables of them (port_snd_mixsetup.cpp); the effect buses, the reverb's
 * start and the mixer's start (port_snd_fx.cpp); the mix itself, a block of
 * frames of every channel's decoded, resampled and added sound
 * (port_snd_mixer.cpp). */
namespace nfs3hp
{
namespace port
{

/* The mixer's functions, the MMX set's, as a channel record and the mixer's
 * tables hold them: one ID each (0: none), by what they do -- a decoder's,
 * volume's or resampler's set-up, a resampler's step setter, a volume's
 * levels setter, an add, a frames-needed, a resampler, a decoder, a channel's
 * second function, the output.  Each is a function of port_snd_mixer.cpp,
 * port_snd_mixsetup.cpp or port_snd_mixfuncs.cpp, which the mix and the
 * set-ups reach through a switch over the ID. */
enum class Mix : u32
{
    None = 0,
    // Decoders' set-ups (the format's frame in bytes, 'b' the second table's).
    SetupPcmOnce1, SetupPcmLooped1, SetupPcmStreamed1, SetupPcmFile1,
    SetupPcmOnce2, SetupPcmLooped2, SetupPcmStreamed2, SetupPcmFile2,
    SetupPcmOnce2b, SetupPcmLooped2b, SetupPcmStreamed2b, SetupPcmFile2b,
    SetupPcmOnce4, SetupPcmLooped4, SetupPcmStreamed4, SetupPcmFile4,
    SetupXaOnce, SetupXaIntro, SetupXaStream, SetupXaPacket,
    SetupXaStereoOnce, SetupXaStereoIntro, SetupXaStereoStream, SetupXaStereoFile,
    SetupCoded, SetupCodedStream, SetupCodedPacket,
    // Volumes' and resamplers' set-ups.
    SetupMono8Volume, SetupStereo8Volume, SetupMonoVolume, SetupStereoVolume,
    SetupMono8Resampler, SetupStereo8Resampler, SetupMonoResampler, SetupStereoResampler,
    // Resamplers' step setters and volumes' levels setters.
    Step8Mono, Step8Stereo, StepMono, StepStereo,
    Levels8Mono, Levels8Stereo, LevelsMono, LevelsStereo,
    // Adds, frames-needed and resamplers (under, at and over a step of 1; 8-bit ones down and up).
    Add8Mono, Add8Stereo, AddMono, AddStereo,
    NeededStereoSame, NeededMonoSame, NeededStereo8Same, NeededMono8Same,
    NeededStereoUnder, NeededMonoUnder, NeededMonoOver, NeededStereoOver,
    NeededMono8Down, NeededMono8Up, NeededStereo8Down, NeededStereo8Up,
    ResampleStereoSame, ResampleMonoSame, ResampleStereo8Same, ResampleMono8Same,
    ResampleStereoUnder, ResampleMonoUnder, ResampleMonoOver, ResampleStereoOver,
    ResampleMono8Down, ResampleMono8Up, ResampleStereo8Down, ResampleStereo8Up,
    // Decoders, and the channel's second function some set-ups give it.
    DecodePcmOnce, DecodePcmLooped, DecodePcmStreamed, DecodePcmFile,
    DecodeXaOnce, DecodeXaLoop, DecodeXaIntro, DecodeXaStream, DecodeXaPackets,
    DecodeXaStereoOnce, DecodeXaStereoLoop, DecodeXaStereoIntro, DecodeXaStereoStream, DecodeXaStereoFile,
    DecodeCoded, DecodeCodedStream, DecodeCodedPackets,
    SecondPcmOnce, SecondXaOnce, SecondXaStereoOnce, SecondCoded,
    // The output for the card's format.
    OutputStereo16, OutputMono8, OutputStereo8, OutputMono16,
};

/* The tables of the decoders' set-ups the mixer's start fills, the MMX set's
 * (port_snd_mixsetup.cpp). */
void pickPcmFirstSetups(App* app);
void pickPcmSecondSetups(App* app);
void pickXaSetups(App* app);
void pickLastSetups(App* app);

/* A decoder's set-up's arguments as a channel's start (startChannel, port_snd_play.cpp) hands them (stdcall, four
 * words): the voice, the channel's decoder state, the sound's data and its length or stream; on the stack the loop's start and end, where the decoder's function goes and where the channel's second
 * one. */
struct DecoderStart
{
    u32 voice, state, data, length, loopStart, loopEnd, decoderSlot, secondSlot;
};

/* What a channel's start and its volume and step (port_snd_play.cpp, port_snd_voices.cpp) call through the
 * mixer's tables and the channel's slots (port_snd_mixsetup.cpp).  The tables are given the MMX set only, and its
 * set-ups put only its functions in the slots: each of those is called as C++ by its Mix ID; a slot never set (0) or
 * the code's way past an error (the caller's stray words) does nothing (0 back, as for the resamplers' and a set-up's
 * state size).  What the function gives back. */
// A decoder's set-up (stdcall, four words; the first four words of `d`): the state's size.
int32_t decoderSetUp(App* app, u32 setup, const DecoderStart& d);
// A volume's set-up (cdecl: the state, the add's slot, the volume's slot): 0.
int32_t volumeSetUp(App* app, u32 setup, u32 state, u32 addSlot, u32 volumeSlot);
// A resampler's set-up (cdecl: the state, the step setter's slot, the frames needed's, the resampler's): 0.
int32_t resamplerSetUp(App* app, u32 setup, u32 state, u32 stepSlot, u32 neededSlot,
                      u32 resamplerSlot);
// A resampler's step setter (cdecl: the state, the step): 0.
int32_t resamplerStepSet(App* app, u32 setter, u32 state, u32 step);
// A volume's levels setter (cdecl: the state, left, right): 0.
int32_t volumeLevelsSet(App* app, u32 setter, u32 state, u32 left, u32 right);

/* The decoders' set-ups of the MMX set: the state's size.
 * PCM once, looped and streamed from memory (`frameBytes` a frame as the code counts it) and
 * XA once, with an intro, stereo streamed from memory and from a file are port_snd_mixsetup.cpp's; the rest
 * port_snd_mixfuncs.cpp's. */
int32_t pcmOnceDecoder(App* app, const DecoderStart& d, int32_t frameBytes);
int32_t pcmLoopedDecoder(App* app, const DecoderStart& d, int32_t frameBytes);
int32_t pcmStreamedDecoder(App* app, const DecoderStart& d, int32_t frameBytes);
int32_t pcmFileDecoder(App* app, const DecoderStart& d, int32_t frameBytes);
int32_t xaOnceDecoder(App* app, const DecoderStart& d);
int32_t xaIntroDecoder(App* app, const DecoderStart& d);
int32_t xaStreamDecoder(App* app, const DecoderStart& d);
int32_t xaPacketDecoder(App* app, const DecoderStart& d);
int32_t xaStereoOnceDecoder(App* app, const DecoderStart& d);
int32_t xaStereoIntroDecoder(App* app, const DecoderStart& d);
int32_t xaStereoStreamDecoder(App* app, const DecoderStart& d);
int32_t xaStereoFileDecoder(App* app, const DecoderStart& d);
int32_t codedDecoder(App* app, const DecoderStart& d);
int32_t codedStreamDecoder(App* app, const DecoderStart& d);
int32_t codedPacketDecoder(App* app, const DecoderStart& d);

/* The MMX set's 8-bit volume and resampler functions (port_snd_mixfuncs.cpp): 0x51f580 and 0x51f680 a mono and
 * a stereo source's volume set up, 0x51f5a4 (0x51f774) and 0x51f6a4 (0x51f874) their levels set, 0x51fc38 and
 * 0x52002c an 8-bit mono and stereo resampler set up, 0x51fb94 and 0x51ff88 its step set.  And what the mix
 * calls through a channel's slots that it has no own way for: 0x51f930 and 0x51f980 an 8-bit mono resampler's
 * frames needed for `frames` at a step over and under 1.0, 0x51fc80 and 0x51fcd0 a stereo one's; 0x51f9ac,
 * 0x51fa8c, 0x51fcfc and 0x51fe30 their resamplers (`count` frames of `source` into `target`); the decoders
 * (the state, the frames wanted, where they go: 1 or the frames given, -1 at the end) 0x52cba0 PCM from a file,
 * 0x529590 XA streamed, 0x5297c0 XA from packets, 0x529a54 stereo XA once, 0x529cfc stereo XA looped, 0x529f24
 * stereo XA with an intro, 0x52a668 frame-coded, 0x52a7e0 frame-coded streamed, 0x52a9c0 frame-coded from
 * packets. */
void monoVolumeHooked(App* app, u32 state, u32 addSlot, u32 volumeSlot);
void stereoVolumeHooked(App* app, u32 state, u32 addSlot, u32 volumeSlot);
void monoLevelsSet(App* app, u32 state, u32 left, u32 right);
void stereoLevelsSet(App* app, u32 state, u32 left, u32 right);
void mono8ResamplerSetUp(App* app, u32 state, u32 stepSlot, u32 neededSlot, u32 resamplerSlot);
void stereo8ResamplerSetUp(App* app, u32 state, u32 stepSlot, u32 neededSlot, u32 resamplerSlot);
void mono8StepSet(App* app, u32 state, u32 step);
void stereo8StepSet(App* app, u32 state, u32 step);
u32 mono8NeededDown(App* app, u32 state, u32 frames);
u32 mono8NeededUp(App* app, u32 state, u32 frames);
u32 stereo8NeededDown(App* app, u32 state, u32 frames);
u32 stereo8NeededUp(App* app, u32 state, u32 frames);
int32_t mono8ResampledDown(App* app, u32 state, u32 count, u32 source, u32 target);
int32_t mono8ResampledUp(App* app, u32 state, u32 count, u32 source, u32 target);
int32_t stereo8ResampledDown(App* app, u32 state, u32 count, u32 source, u32 target);
int32_t stereo8ResampledUp(App* app, u32 state, u32 count, u32 source, u32 target);
int32_t pcmFileDecoded(App* app, u32 state, int32_t wanted, u32 target);
int32_t xaStreamDecoded(App* app, u32 state, int32_t wanted, u32 target);
int32_t xaPacketsDecoded(App* app, u32 state, int32_t wanted, u32 target);
int32_t xaStereoOnceDecoded(App* app, u32 state, int32_t wanted, u32 target);
int32_t xaStereoLoopDecoded(App* app, u32 state, int32_t wanted, u32 target);
int32_t xaStereoIntroDecoded(App* app, u32 state, int32_t wanted, u32 target);
int32_t codedDecoded(App* app, u32 state, int32_t wanted, u32 target);
int32_t codedStreamDecoded(App* app, u32 state, int32_t wanted, u32 target);
int32_t codedPacketsDecoded(App* app, u32 state, int32_t wanted, u32 target);

/* 0x5230b8's (port_snd_mixsetup.cpp): the reverb's start, the first of the effect's functions (0x9f6a60) that
 * its set-up puts there and the mixer's start calls (port_snd_fx.cpp): its send cleared, its tail run out.
 * What the clearing gives back. */
int32_t startReverbTail(App* app);

/* The mix (port_snd_mixer.cpp): `frames` frames mixed into the output at
 * `target`, a block of at most 256 at a time.  And a
 * channel's volume ramped towards its target over at most `frames` frames,
 * each mixed by itself: the frames it took. */
void mixFrames(App* app, u32 target, int32_t frames);
u32 rampChannel(App* app, u32 channel, u32 frames);

/* The game's conversions of a sound's samples (cdecl, every register kept): `count` 16-bit samples at 0x5008a0,
 * 8-bit at 0x500b10 (by a table), each to a float; `frames` stereo float frames to 16-bit samples at 0x500910
 * (where the loop stopped); the XA state at `state` decoded by the x87 at 0x500990 (stereo) and 0x500b90 (mono). */
void samples16Converted(App* app, int32_t count, u32 from, u32 to);
void samples8Converted(App* app, int32_t count, u32 from, u32 to);
u32 floatsPacked(App* app, uint32_t frames, u32 from, u32 to);
void xaStereoConverted(App* app, u32 state);
void xaMonoConverted(App* app, u32 state);

}  // namespace port
}  // namespace nfs3hp

#endif
