#include "port_snd.h"
#include "port_snd_calls.h"
#include "port_snd_mixer.h"
#include "port_snd_stream_calls.h"
#include "native_frontend_racetick.h"
#include "native_mix.h"
#include "crt.h"

#include <cstring>

#pragma clang fp contract(off)

/* EA SND's mixer's own functions, rewritten (port.h says how): what the MMX
 * set's tables and set-ups hand a channel -- its volume set-up, its
 * resampler's state, step and frames needed -- and what a channel's decoder
 * is: PCM played once, looped, streamed from memory or from a file; XA ADPCM,
 * mono and stereo, in all those ways and with an intro before its loop; the
 * frame-coded sound (a bit reader, pulses, the synthesis filter); and the
 * conversions of a sample to floats and back.  native_mixer.cpp mixes with
 * most of the resamplers itself; these are the entries the game's code and the
 * library still call through the channels' pointers.
 *
 * Each is C++ with arguments and a result.  The records stay where the game
 * has them -- a channel's resampler, a decoder's state, the bit reader -- and
 * are read and written in place, in the order the code has it: the MMX
 * decoders (mix::xaMonoDecoded, mix::interpolatedMono8With ...) run on the
 * same memory.  Only the x87 is the host's: the floats the coded sound is made
 * of are doubles that are stored as floats where the code stores them (the
 * x87 at the 53 bits the port runs it at), and the sums are done in the order
 * its code has them.
 *
 * The mix (port_snd_mixer.cpp) calls them by the addresses a channel's slots
 * hold, a channel's start (port_snd_mixsetup.cpp) the set-ups by the
 * tables'. */
namespace nfs3hp
{
namespace port
{

namespace
{

// What the code calls: EA's sine and cosine, memset, the packet players, the MMX decoders.

// The memory as the code reads and writes it.
uint32_t word(App* app, u32 at) { return load<uint32_t>(app, at); }
void setWord(App* app, u32 at, uint32_t v) { store<uint32_t>(app, at, v); }
uint16_t half(App* app, u32 at) { return load<uint16_t>(app, at); }
void setHalf(App* app, u32 at, uint16_t v) { store<uint16_t>(app, at, v); }
int32_t signedHalf(App* app, u32 at) { return load<int16_t>(app, at); }
uint8_t byteAt(App* app, u32 at) { return load<uint8_t>(app, at); }
void setByte(App* app, u32 at, uint8_t v) { store<uint8_t>(app, at, v); }
int32_t signedByte(App* app, u32 at) { return load<int8_t>(app, at); }
int32_t signedWord(App* app, u32 at) { return load<int32_t>(app, at); }
double singleAt(App* app, u32 at) { return double(load<float>(app, at)); }
double doubleAt(App* app, u32 at) { return load<double>(app, at); }
void setSingle(App* app, u32 at, double v) { store<float>(app, at, float(v)); }

/* A float held as the bits the game keeps it in. */
float floatOf(uint32_t bits)
{
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}
uint32_t bitsOf(float f)
{
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    return bits;
}

/* `bytes` copied from `from` to `to` as rep movsd and rep movsb do it:
 * forward, dwords and then bytes (where they overlap, forward is what is
 * meant). */
void copyForward(App* app, u32 to, u32 from, uint32_t bytes)
{
    uint8_t* d = &app->getMemory<uint8_t>(to);
    const uint8_t* s = &app->getMemory<uint8_t>(from);
    if (uint64_t(to) + bytes <= from || uint64_t(from) + bytes <= to)
    {
        std::memcpy(d, s, bytes);
        return;
    }
    uint32_t i = 0;
    for (uint32_t n = bytes >> 2; n != 0; --n, i += 4)
    {
        uint32_t w;
        std::memcpy(&w, s + i, 4);
        std::memcpy(d + i, &w, 4);
    }
    for (uint32_t n = bytes & 3; n != 0; --n, ++i)
        d[i] = s[i];
}

/* memset by the game's fill (0x4e0640): the byte 0, how many. */
void clearBytes(App* app, u32 where, uint32_t bytes)
{
    crt::memset(app, where, 0u, u32(bytes));
}

/* Halves written to `at`, moving on: a decoder's output. */
struct Output
{
    App* app;
    u32 at;
    void put(uint16_t v)
    {
        setHalf(app, at, v);
        at += 2;
    }
};

#pragma pack(push, 1)

/* A channel's resampler (kChannelResampler): the position in the source --
 * the frame, the fraction of the next, 16.16 -- and the step, then the frames
 * of the last block that the next one is put after, in the layout each of the
 * four formats has, and (8 bit) the slots of the functions the step selects. */
struct Resampler8Mono
{
    uint32_t frame, fraction, step;
    uint8_t earlierFrame;   // the frame before the kept one
    uint8_t keptFrame;      // the last block's last frame
    uint8_t hasEarlier;
    uint8_t hasKept;
    int8_t leftover;        // frames the last block took beyond the step's
    uint8_t other11[3];
    uint32_t stepSlot, neededSlot, resamplerSlot;
};
static_assert(sizeof(Resampler8Mono) == 0x20, "a resampler's state");

struct Resampler8Stereo
{
    uint32_t frame, fraction, step;
    uint8_t earlier[2];     // left, right
    uint8_t kept[2];
    uint8_t hasEarlier;
    uint8_t hasKept;
    int8_t leftover;
    uint8_t other13;
    uint32_t stepSlot, neededSlot, resamplerSlot;
};
static_assert(sizeof(Resampler8Stereo) == 0x20, "a resampler's state");

#pragma pack(pop)

// Where each format keeps its flags, for the frames needed.
struct Flags
{
    u32 earlier, kept, leftover;
};
constexpr Flags kMono8Flags{0xe, 0xf, 0x10}, kStereo8Flags{0x10, 0x11, 0x12};

// The functions the step selects for each format: frames needed and resampler, down / same / up.
struct StepFunctions
{
    Flags flags;
    u32 neededDown, neededSame, neededUp;
    u32 down, same, up;
};
constexpr StepFunctions kMono8Steps{kMono8Flags, u32(Mix::NeededMono8Down), u32(Mix::NeededMono8Same), u32(Mix::NeededMono8Up), u32(Mix::ResampleMono8Down), u32(Mix::ResampleMono8Same), u32(Mix::ResampleMono8Up)};
constexpr StepFunctions kStereo8Steps{kStereo8Flags, u32(Mix::NeededStereo8Down), u32(Mix::NeededStereo8Same), u32(Mix::NeededStereo8Up), u32(Mix::ResampleStereo8Down), u32(Mix::ResampleStereo8Same), u32(Mix::ResampleStereo8Up)};

/* The volume as the MMX multiplies by it: the level in the top byte and,
 * as a word, the level times 256. */
uint32_t volumeLevel(uint32_t v) { return (v << 24) | ((v << 8) & 0xffff); }

/* A mono source's volume setter: the add's slot and the volume's slot given
 * the MMX set's functions (0x51f5dd and 0x51f5a4). */
void hookMonoVolume(App* app, u32 state, u32 addSlot, u32 volumeSlot)
{
    setWord(app, state + 0x10, addSlot);
    setWord(app, addSlot, u32(Mix::Add8Mono));
    setWord(app, state + 0x14, volumeSlot);
    setWord(app, volumeSlot, u32(Mix::Levels8Mono));
}

/* A mono source's volume: left twice, then right twice. */
void setMonoLevels(App* app, u32 state, uint32_t left, uint32_t right)
{
    setWord(app, state, volumeLevel(left));
    setWord(app, state + 4, volumeLevel(left));
    setWord(app, state + 8, volumeLevel(right));
    setWord(app, state + 0xc, volumeLevel(right));
}

void hookStereoVolume(App* app, u32 state, u32 addSlot, u32 volumeSlot)
{
    setWord(app, state + 8, addSlot);
    setWord(app, addSlot, u32(Mix::Add8Stereo));
    setWord(app, state + 0xc, volumeSlot);
    setWord(app, volumeSlot, u32(Mix::Levels8Stereo));
}

/* A stereo source's volume: right's level over left's word, twice. */
void setStereoLevels(App* app, u32 state, uint32_t left, uint32_t right)
{
    const uint32_t v = (right << 24) | ((left << 8) & 0xffff);
    setWord(app, state, v);
    setWord(app, state + 4, v);
}

/* A pan's two sides from `angle` (64ths of EA's sine table's steps): the sine
 * and cosine of angle >> 6 (0x4eac60 leaves them in two words), each moved by
 * the rest (angle & 63) towards the other.  The two values. */
int32_t panOffsets(App* app, uint32_t angle, int32_t& first, int32_t& second)
{
    const uint32_t rest = angle & 0x3f;
    u32 sineWord = 0, cosineWord = 0;
    frontend::racetick::host::angleParts(app, uint32_t(int32_t(angle) >> 6), &sineWord, &cosineWord);
    const int32_t sine = int32_t(sineWord), cosine = int32_t(cosineWord);
    const int32_t step = imul(int32_t(rest), 0x6487e) >> 9;
    first = int32_t(uint32_t(sine) + uint32_t(imul(cosine >> 2, step) >> 0x15));
    second = int32_t(uint32_t(cosine) - uint32_t(imul(step, sine >> 2) >> 0x15));
    return second;
}

/* A voice's place for DirectSound 3D, as three floats at `to`: x, y and z
 * from the angle `angle` around and the elevation (EA's sine table's
 * elevation, 0x400 up at a turn's quarter, and the pan's sides).  The result: the pan's
 * second side. */
int32_t voiceBufferPosition(App* app, uint32_t angle, uint32_t elevation, float* to)
{
    const uint32_t lift = 0x400 - uint32_t(int32_t(elevation & 0xffff) >> 6);
    u32 cosineWord = 0, sineWord = 0;
    frontend::racetick::host::angleParts(app, lift, &sineWord, &cosineWord);
    const int32_t cosElevation = int32_t(cosineWord), sinElevation = int32_t(sineWord);
    int32_t first, second;
    // The call at 0x51f520.
    panOffsets(app, angle, first, second);
    const double c1 = doubleAt(app, 0x54e174), c2 = doubleAt(app, 0x54e17c);
    to[0] = float((double(cosElevation) * double(first)) * c1);
    to[1] = float(double(sinElevation) * c2);
    to[2] = float(c1 * (double(cosElevation) * double(second)));
    return second;
}

/* An 8-bit mono resampler set up: its position at the start, no frames kept,
 * its step setter's slot given the function that sets the step. */
void setupResampler8Mono(App* app, u32 s, u32 stepSlot, u32 neededSlot, u32 resamplerSlot)
{
    auto& st = record<Resampler8Mono>(app, s);
    st.frame = 0;
    st.fraction = 0;
    st.hasEarlier = 0;
    st.keptFrame = 0;
    st.hasKept = 0;
    st.leftover = 1;
    st.stepSlot = stepSlot;
    st.neededSlot = neededSlot;
    st.resamplerSlot = resamplerSlot;
    setWord(app, st.stepSlot, u32(Mix::Step8Mono));
}

void setupResampler8Stereo(App* app, u32 s, u32 stepSlot, u32 neededSlot, u32 resamplerSlot)
{
    auto& st = record<Resampler8Stereo>(app, s);
    st.frame = 0;
    st.fraction = 0;
    st.hasEarlier = 0;
    st.hasKept = 0;
    st.leftover = 0;
    st.stepSlot = stepSlot;
    st.neededSlot = neededSlot;
    st.resamplerSlot = resamplerSlot;
    setWord(app, st.stepSlot, u32(Mix::Step8Stereo));
}

/* A resampler's step set: across 1.0 (or from one) the frames it keeps are
 * dropped and the position starts afresh; the functions that count the frames
 * needed and resample are the step's -- over 1.0 (down), 1.0 (same) or under
 * (up). */
void setResamplerStep(App* app, u32 s, uint32_t step, const StepFunctions& fn)
{
    const uint32_t old = word(app, s + 8);
    if ((old >= 0x10000 || step >= 0x10000) && step != old && !(old > 0x10000 && step > 0x10000))
    {
        setByte(app, s + fn.flags.earlier, 0);
        setByte(app, s + fn.flags.kept, 0);
        setByte(app, s + fn.flags.leftover, 0);
        setWord(app, s + 4, 0);
        setWord(app, s, 0);
    }
    setWord(app, s + 8, step);
    u32 needed = fn.neededDown, resampler = fn.down;
    if (step < 0x10000)
        needed = fn.neededUp, resampler = fn.up;
    else if (step == 0x10000)
        needed = fn.neededSame, resampler = fn.same;
    setWord(app, word(app, s + 0x18), needed);
    setWord(app, word(app, s + 0x1c), resampler);
}

/* The source frames `frames` take at a step over 1.0, the leftover the last
 * block had counted in and what this one leaves kept. */
uint32_t framesNeededDown(App* app, u32 s, uint32_t frames, const Flags& flags)
{
    const uint32_t used = (((frames - 1) * word(app, s + 8) + word(app, s + 4)) >> 16) + 1;
    uint32_t needed = used + uint32_t(signedByte(app, s + flags.leftover));
    if (byteAt(app, s + flags.kept) == 0)
        ++needed;
    setByte(app, s + flags.leftover, uint8_t(((word(app, s + 8) * frames + word(app, s + 4)) >> 16) - used));
    return needed;
}

/* At a step under 1.0: less the frame kept before. */
uint32_t framesNeededUp(App* app, u32 s, uint32_t frames, const Flags& flags)
{
    uint32_t needed = (((frames - 1) * word(app, s + 8) + word(app, s + 4)) >> 16) + 1;
    if (byteAt(app, s + flags.kept) == 0)
        ++needed;
    return needed - uint32_t(signedByte(app, s + flags.earlier));
}

/* 0x5270f0 and 0x527170 (`interpolated`: mix::interpolatedMono8With,
 * interpolatedStereo8With), the MMX interpolations of a block's frames but
 * the last: the position's fraction kept as 16.16 in a local (`position`,
 * which it is handed for the cell the code gives it) and back. */
void interpolateBlock(App* app, void (*interpolated)(App*, const mix::Interpolate&, u32*), u32 s, uint32_t count,
                      u32 source, u32 target)
{
    const uint32_t step = word(app, s + 8);
    const u32 whole = step >> 16, fraction = step << 16;
    u32 position = word(app, s + 4) << 16;
    interpolated(app, mix::Interpolate{count, source, target, s, 0, whole, fraction}, &position);
    setWord(app, s + 4, position >> 16);
}

/* A block's last frame, one sample between source samples a and b by the
 * fraction `fraction`: (65535 - f) * a and f * b, each to its high half. */
uint32_t lastSample8(int32_t a, int32_t b, uint32_t fraction)
{
    const uint32_t first = uint32_t(imul(a * 0x100, int32_t(0xffff - fraction))) >> 16;
    const uint32_t second = uint32_t(imul(b * 0x100, int32_t(fraction))) >> 16;
    return first + second;
}

/* An 8-bit mono block resampled down (a step over 1.0): the frame kept from
 * the last block put in front, all but the last frame by the MMX
 * interpolation, the last here; the next block's start and what it leaves
 * kept. */
int32_t resampleDown8Mono(App* app, u32 s, uint32_t count, u32 source, u32 target)
{
    auto& st = record<Resampler8Mono>(app, s);
    if (st.hasKept != 0)
    {
        --source;
        setByte(app, source, st.keptFrame);
    }
    if (--count != 0)
        interpolateBlock(app, mix::interpolatedMono8With, s, count, source, target);
    const uint32_t i = st.frame, fraction = st.fraction;
    const uint32_t last = lastSample8(signedByte(app, source + i), signedByte(app, source + i + 1), fraction);
    setByte(app, target + count, uint8_t(int32_t(last) >> 8));
    st.keptFrame = byteAt(app, source + st.frame + 1);
    const uint32_t position = st.fraction + st.step;
    st.fraction = position & 0xffff;
    st.frame += position >> 16;
    const int32_t outcome = st.leftover;
    st.hasKept = 1;
    st.frame = uint32_t(outcome);
    return outcome;
}

/* The same under 1.0: the frames kept from the last two blocks first, and
 * whether the next block needs this one's last frame kept. */
int32_t resampleUp8Mono(App* app, u32 s, uint32_t count, u32 source, u32 target)
{
    auto& st = record<Resampler8Mono>(app, s);
    if (st.hasKept != 0)
    {
        --source;
        setByte(app, source, st.keptFrame);
    }
    if (st.hasEarlier != 0)
    {
        --source;
        setByte(app, source, st.earlierFrame);
    }
    st.frame = 0;
    if (--count != 0)
        interpolateBlock(app, mix::interpolatedMono8With, s, count, source, target);
    const uint32_t i = st.frame, fraction = st.fraction;
    const uint32_t last = lastSample8(signedByte(app, source + i), signedByte(app, source + i + 1), fraction);
    setByte(app, target + count, uint8_t(int32_t(last) >> 8));
    st.keptFrame = byteAt(app, source + st.frame + 1);
    const uint32_t position = st.fraction + st.step;
    const uint32_t step = st.step;
    st.fraction = position & 0xffff;
    st.frame += position >> 16;
    if (st.fraction < step)
        st.hasEarlier = 0;
    else
    {
        st.hasEarlier = 1;
        st.earlierFrame = byteAt(app, source + st.frame);
    }
    st.hasKept = 1;
    return int32_t(st.fraction);  // its callers read no answer
}

/* An 8-bit stereo block's last frame at `last`: each side between source
 * frames [s] and [s]+1 by the fraction at +4; the next frame's two bytes
 * kept. */
void lastFrame8Stereo(App* app, Resampler8Stereo& st, u32 source, u32 last)
{
    const uint32_t i = st.frame, fraction = st.fraction;
    setByte(app, last,
            uint8_t(int32_t(lastSample8(signedByte(app, source + i * 2), signedByte(app, source + i * 2 + 2),
                                        fraction)) >> 8));
    setByte(app, last + 1,
            uint8_t(int32_t(lastSample8(signedByte(app, source + i * 2 + 1), signedByte(app, source + i * 2 + 3),
                                        fraction)) >> 8));
    st.kept[0] = byteAt(app, source + i * 2 + 2);
    st.kept[1] = byteAt(app, source + i * 2 + 3);
}

/* An 8-bit stereo block resampled down, as 8-bit mono. */
int32_t resampleDown8Stereo(App* app, u32 s, uint32_t count, u32 source, u32 target)
{
    auto& st = record<Resampler8Stereo>(app, s);
    if (st.hasKept != 0)
    {
        const uint8_t right = st.kept[1], left = st.kept[0];
        setByte(app, --source, right);
        setByte(app, --source, left);
    }
    if (--count != 0)
        interpolateBlock(app, mix::interpolatedStereo8With, s, count, source, target);
    lastFrame8Stereo(app, st, source, target + count * 2);
    const uint32_t position = st.fraction + st.step;
    st.fraction = position & 0xffff;
    st.frame += position >> 16;
    const int32_t outcome = st.leftover;
    st.hasKept = 1;
    st.frame = uint32_t(outcome);
    return outcome;
}

int32_t resampleUp8Stereo(App* app, u32 s, uint32_t count, u32 source, u32 target)
{
    auto& st = record<Resampler8Stereo>(app, s);
    if (st.hasKept != 0)
    {
        const uint8_t right = st.kept[1], left = st.kept[0];
        setByte(app, --source, right);
        setByte(app, --source, left);
    }
    if (st.hasEarlier != 0)
    {
        const uint8_t right = st.earlier[1], left = st.earlier[0];
        setByte(app, --source, right);
        setByte(app, --source, left);
    }
    st.frame = 0;
    if (--count != 0)
        interpolateBlock(app, mix::interpolatedStereo8With, s, count, source, target);
    lastFrame8Stereo(app, st, source, target + count * 2);
    const uint32_t position = st.fraction + st.step;
    const uint32_t step = st.step;
    st.fraction = position & 0xffff;
    st.frame += position >> 16;
    if (st.fraction < step)
        st.hasEarlier = 0;
    else
    {
        st.hasEarlier = 1;
        st.earlier[0] = byteAt(app, source + st.frame * 2);
        st.earlier[1] = byteAt(app, source + st.frame * 2 + 1);
    }
    st.hasKept = 1;
    return int32_t(st.fraction);  // its callers read no answer
}

/* ---------------------------------------------------------------- PCM */

#pragma pack(push, 1)
struct PcmFile
{
    uint32_t data, chunkFrames, frame, stream;
    int16_t shift;
    uint16_t taken;  // frames taken from the stream since the last release
};
#pragma pack(pop)

/* PCM streamed from a file: the frames taken last time given back, each chunk
 * copied, the next asked of the stream's packet player (which leaves the
 * chunk's length where it is told); none, and the rest is silence.  The frames
 * taken this time. */
int32_t playPcmFromFile(App* app, u32 s, int32_t wanted, u32 target)
{
    auto& st = record<PcmFile>(app, s);
    if (st.taken != 0)
    {
        stream::packetFramesPlayedOf(app, int32_t(st.stream), u32(st.taken));
        st.taken = 0;
    }
    while (wanted > 0)
    {
        if (int32_t(st.frame) >= int32_t(st.chunkFrames))
        {
            u32 length = 0;
            const int32_t next = stream::packetTaken(app, int32_t(st.stream), length);
            const u32 packet = u32(next);
            st.data = packet;
            if (packet == 0)
            {
                if (st.taken != 0)
                    clearBytes(app, target, uint32_t(wanted) << (st.shift & 0x1f));
                break;
            }
            st.frame = 0;
            st.chunkFrames = length;
        }
        uint32_t n = st.chunkFrames - st.frame;
        if (int32_t(n) > wanted)
            n = uint32_t(wanted);
        const uint32_t shift = uint32_t(int32_t(st.shift)) & 0x1f;
        copyForward(app, target, st.data + (st.frame << shift), n << shift);
        wanted -= int32_t(n);
        st.frame += n;
        st.taken = uint16_t(st.taken + n);
        target += n << shift;
    }
    return st.taken;
}

/* PCM streamed from a file set up, after its packet player (0x52d160): a
 * frame of `frameBytes` bytes; the decoder's slot given the decoder.  0x14,
 * the state's size. */
int32_t setupPcmFile(App* app, u32 stream, int32_t frameBytes, u32 decoderSlot, u32 s)
{
    const u32 player = u32(packetPlayerOfVoice(app, stream));
    auto& st = record<PcmFile>(app, s);
    st.data = 0;
    st.chunkFrames = 0xffffffff;
    st.frame = 0;
    st.taken = 0;
    st.stream = player;
    st.shift = int16_t(frameBytes >> 1);
    setWord(app, decoderSlot, u32(Mix::DecodePcmFile));
    return 0x14;
}

/* ------------------------------------------------------------ XA, mono */

/* The XA decoders' block's place: frame * 15 / 28 (15 bytes a block of 28
 * frames), cdq; idiv as the code has it. */
uint32_t xaMonoBlockBytes(uint32_t frame) { return uint32_t(idiv(imul(int32_t(frame), 15), 0x1c)); }

/* The stereo decoders': frame * 30 / 28 (30 bytes a block of 28 frames). */
uint32_t xaStereoBlockBytes(uint32_t frame) { return uint32_t(idiv(int32_t(frame * 30), 0x1c)); }

/* The frames a decoder kept from its last block, `there` of them from
 * `from`: as many as are wanted copied out to the output (the pointer in
 * the word at `outSlot`) and the rest moved to the front.  How many were
 * copied. */
int32_t copyKeptMono(App* app, int32_t there, u32 from, int32_t wanted, u32 outSlot)
{
    Output out{app, word(app, outSlot)};
    int32_t copied = wanted;
    if (there < copied)
        copied = there;
    int32_t i = 0;
    for (; i < copied; ++i)
        out.put(half(app, from + 2 * i));
    const int32_t start = i;
    for (; i < there; ++i)
        setHalf(app, from + 2 * (i - start), half(app, from + 2 * i));
    setWord(app, outSlot, out.at);
    return copied;
}

/* The same for stereo -- a frame is two halves. */
int32_t copyKeptStereo(App* app, int32_t there, u32 from, int32_t wanted, u32 outSlot)
{
    Output out{app, word(app, outSlot)};
    int32_t copied = wanted;
    if (there < copied)
        copied = there;
    int32_t i = 0;
    for (; i < copied; ++i)
    {
        out.put(half(app, from + 4 * i));
        out.put(half(app, from + 4 * i + 2));
    }
    const int32_t start = i;
    for (; i < there; ++i)
    {
        setHalf(app, from + 4 * (i - start), half(app, from + 4 * i));
        setHalf(app, from + 4 * (i - start) + 2, half(app, from + 4 * i + 2));
    }
    setWord(app, outSlot, out.at);
    return copied;
}

// The frames a decoder keeps, as halves from `base`; `index` signed, as the code adds it.
u32 keptAt(u32 base, int32_t index) { return base + u32(index) * 2; }

void decodeXaMono(App* app, u32 s)
{
    mix::xaMonoDecoded(app, s);
}

void decodeXaStereo(App* app, u32 s)
{
    mix::xaStereoDecoded(app, s);
}

/* Mono XA streamed from memory: the state has the chunk's data at +0x10, its
 * length at +0x14, the frame at +0x18, the frames kept at +0x1c and from
 * +0x1e.  The kept frames, whole blocks of the chunk, the block across its
 * end; at its end the next chunk asked of the refill (the data's and the
 * length's slots handed), its first eight bytes the decoder's history; none,
 * and the rest is silence.  1; -1 with no chunk. */
int32_t playXaMonoStreamed(App* app, u32 s, int32_t wanted, u32 target)
{
    if (word(app, s + 0x10) == 0)
        return -1;
    setWord(app, s + 0xc, target);
    if (wanted > 0)
    {
        do
        {
            if (half(app, s + 0x1c) != 0)
            {
                const int32_t copied = copyKeptMono(app, signedHalf(app, s + 0x1c), s + 0x1e, wanted, s + 0xc);
                setHalf(app, s + 0x1c, uint16_t(half(app, s + 0x1c) - copied));
                wanted -= copied;
            }
            else if (signedWord(app, s + 0x18) + 0x1b < signedWord(app, s + 0x14))
            {
                uint32_t blocks =
                    uint32_t(imul(idiv(int32_t(word(app, s + 0x14) - word(app, s + 0x18)), 0x1c), 0x1c));
                if (wanted < int32_t(blocks))
                    blocks = uint32_t(imul(idiv(wanted + 0x1b, 0x1c), 0x1c));
                setWord(app, s, blocks);
                setWord(app, s + 8, word(app, s + 0x10) + xaMonoBlockBytes(word(app, s + 0x18)));
                decodeXaMono(app, s);
                setWord(app, s + 0x18, word(app, s + 0x18) + blocks);
                wanted -= int32_t(blocks);
            }
            else
            {
                if (word(app, s + 0x10) != 1 && signedWord(app, s + 0x14) > signedWord(app, s + 0x18))
                {
                    setWord(app, s, 0x1c);
                    setWord(app, s + 8, word(app, s + 0x10) + xaMonoBlockBytes(word(app, s + 0x18)));
                    decodeXaMono(app, s);
                    const uint32_t frame = word(app, s + 0x18) + 0x1c;
                    const uint32_t overshoot = frame - word(app, s + 0x14);
                    setWord(app, s + 0x18, frame);
                    wanted -= int32_t(0x1c - overshoot);
                    setWord(app, s + 0xc, word(app, s + 0xc) - overshoot * 2);
                }
                stream::refillChunk(app, s + 0x10, s + 0x14);
                const u32 data = word(app, s + 0x10);
                if (data == 0)
                {
                    clearBytes(app, word(app, s + 0xc), uint32_t(wanted) * 2);
                    setWord(app, s + 0xc, word(app, s + 0xc) + uint32_t(wanted) * 2);
                    wanted = 0;
                    break;
                }
                setHalf(app, s + 6, half(app, data));
                setHalf(app, s + 4, half(app, data + 2));
                setWord(app, s + 0x18, 0);
                setWord(app, s + 0x10, data + 8);
            }
        } while (wanted > 0);
    }
    setWord(app, s + 0xc, word(app, s + 0xc) + uint32_t(wanted) * 2);
    for (; wanted < 0; ++wanted)
    {
        setHalf(app, keptAt(s + 0x1e, signedHalf(app, s + 0x1c)), half(app, word(app, s + 0xc)));
        setWord(app, s + 0xc, word(app, s + 0xc) + 2);
        setHalf(app, s + 0x1c, uint16_t(half(app, s + 0x1c) + 1));
    }
    return 1;
}

/* Mono XA from a packet player: the state has the packet's data at +0x10, its
 * length at +0x14, the frame at +0x18, the player at +0x1c, the frames taken
 * since the last release at +0x20, the frames kept at +0x24 and from +0x26.
 * The frames taken last time given back (0x511998), the kept frames, the
 * packet's whole blocks and the block across its end; at its end the next
 * packet (0x5118fc), its first eight bytes the decoder's history; none, and
 * the rest is silence -- what a block left over kept.  The frames taken this
 * time. */
int32_t playXaMonoPackets(App* app, u32 s, int32_t wanted, u32 target)
{
    setWord(app, s + 0xc, target);
    if (word(app, s + 0x20) != 0)
    {
        stream::packetFramesPlayedOf(app, int32_t(word(app, s + 0x1c)), u32(word(app, s + 0x20)));
        setWord(app, s + 0x20, 0);
    }
    while (wanted > 0)
    {
        if (half(app, s + 0x24) != 0)
        {
            const int32_t copied = copyKeptMono(app, signedHalf(app, s + 0x24), s + 0x26, wanted, s + 0xc);
            setHalf(app, s + 0x24, uint16_t(half(app, s + 0x24) - copied));
            setWord(app, s + 0x20, word(app, s + 0x20) + uint32_t(copied));
            wanted -= copied;
            continue;
        }
        const uint32_t length = word(app, s + 0x14);
        if (signedWord(app, s + 0x18) + 0x1b < int32_t(length))
        {
            uint32_t blocks = uint32_t(imul(idiv(int32_t(length - word(app, s + 0x18)), 0x1c), 0x1c));
            if (int32_t(blocks) > wanted)
                blocks = uint32_t(imul(idiv(wanted + 0x1b, 0x1c), 0x1c));
            setWord(app, s + 8, word(app, s + 0x10) + xaMonoBlockBytes(word(app, s + 0x18)));
            setWord(app, s, blocks);
            decodeXaMono(app, s);
            setWord(app, s + 0x18, word(app, s + 0x18) + blocks);
            setWord(app, s + 0x20, word(app, s + 0x20) + blocks);
            wanted -= int32_t(blocks);
            continue;
        }
        if (int32_t(length) > signedWord(app, s + 0x18))
        {
            setWord(app, s + 8, word(app, s + 0x10) + xaMonoBlockBytes(word(app, s + 0x18)));
            setWord(app, s, 0x1c);
            decodeXaMono(app, s);
            const uint32_t frame = word(app, s + 0x18) + 0x1c;
            const uint32_t overshoot = frame - word(app, s + 0x14);
            const uint32_t inside = 0x1c - overshoot;
            setWord(app, s + 0x18, frame);
            const u32 out = word(app, s + 0xc);
            wanted -= int32_t(inside);
            setWord(app, s + 0xc, out - overshoot * 2);
            setWord(app, s + 0x20, word(app, s + 0x20) + inside);
        }
        const int32_t next = stream::packetTaken(app, int32_t(word(app, s + 0x1c)), record<u32>(app, s + 0x14));
        const u32 packet = u32(next);
        setWord(app, s + 0x10, packet);
        if (packet != 0)
        {
            setHalf(app, s + 6, half(app, packet));
            setHalf(app, s + 4, half(app, packet + 2));
            setWord(app, s + 0x18, 0);
            setWord(app, s + 0x10, packet + 8);
            continue;
        }
        if (wanted <= 0)
            continue;
        if (word(app, s + 0x20) != 0)
            clearBytes(app, word(app, s + 0xc), uint32_t(wanted) * 2);
        setWord(app, s + 0xc, word(app, s + 0xc) + uint32_t(wanted) * 2);
        wanted = 0;
    }
    setWord(app, s + 0xc, word(app, s + 0xc) + uint32_t(wanted) * 2);
    if (wanted < 0)
    {
        const uint32_t over = uint32_t(-wanted);
        copyForward(app, keptAt(s + 0x26, signedHalf(app, s + 0x24)), word(app, s + 0xc), over * 2);
        setHalf(app, s + 0x24, uint16_t(half(app, s + 0x24) + over));
        setWord(app, s + 0x20, word(app, s + 0x20) - over);
    }
    return int32_t(word(app, s + 0x20));
}

/* ---------------------------------------------------------- XA, stereo */

/* Stereo XA played once: the state has mix::xaStereo's head (the frames to
 * decode, the history of both sides, +0xc where it reads and +0x10 where it
 * writes), the data at +0x14, the length at +0x18, the frame at +0x1c, the
 * samples kept at +0x20 (two a frame) and from +0x24.  As the mono's, two
 * samples a frame.  1; -1 at its end. */
int32_t playXaStereoOnce(App* app, u32 s, int32_t wanted, u32 target)
{
    if (signedWord(app, s + 0x1c) >= signedWord(app, s + 0x18))
        return -1;
    Output out{app, target};
    const int32_t held = signedHalf(app, s + 0x20);
    if (wanted <= (held >> 1))
    {
        const int32_t samples = wanted * 2;
        int32_t i = 0;
        for (; i < samples; ++i)
            out.put(half(app, s + 0x24 + 2 * i));
        uint32_t left = 0;
        for (; i < signedHalf(app, s + 0x20); ++i, ++left)
            setHalf(app, s + 0x24 + 2 * left, half(app, s + 0x24 + 2 * i));
        setHalf(app, s + 0x20, uint16_t(left));
        setWord(app, s + 0x10, out.at);
        return 1;
    }
    for (int32_t i = 0; i < held; ++i)
        out.put(half(app, s + 0x24 + 2 * i));
    const int32_t rest = wanted - (held >> 1);
    int32_t left = signedWord(app, s + 0x18) - signedWord(app, s + 0x1c);
    if (left < 0)
        left = 0;
    const int32_t n = rest >= left ? left : rest;
    setWord(app, s + 0x10, out.at);
    setWord(app, s, uint32_t(n));
    setWord(app, s + 0xc, word(app, s + 0x14) + xaStereoBlockBytes(word(app, s + 0x1c)));
    decodeXaStereo(app, s);
    setWord(app, s + 0x1c, word(app, s + 0x1c) + uint32_t(n) - word(app, s));
    out.at = word(app, s + 0x10);
    if (left == n)
    {
        int32_t silence = (rest - n - int32_t(word(app, s + 0x1c) - word(app, s + 0x18))) * 2;
        for (; silence > 0; --silence)
            out.put(0);
        setWord(app, s + 0x10, out.at);
    }
    else
    {
        int32_t over = -(0x1c - rest % 0x1c);
        if (over == -0x1c)
            over = 0;
        over *= 2;
        uint32_t kept = 0;
        for (int32_t k = over; k < 0; ++k, ++kept)
            setHalf(app, s + 0x24 + 2 * kept, half(app, out.at + 2 * u32(k)));
        setHalf(app, s + 0x20, uint16_t(kept));
    }
    return 1;
}

/* Stereo XA looped: the state has the data at +0x14, the frame at +0x1c, the
 * loop's start at +0x20, the length at +0x24, the frames kept at +0x28 and
 * from +0x2c, the history of the four at the loop at +0x108 and the decoder's
 * slot at +0x110.  As the mono's.  1. */
int32_t playXaStereoLooped(App* app, u32 s, int32_t wanted, u32 target)
{
    setWord(app, s + 0x10, target);
    if (wanted > 0)
    {
        do
        {
            if (half(app, s + 0x28) != 0)
            {
                const int32_t copied = copyKeptStereo(app, signedHalf(app, s + 0x28), s + 0x2c, wanted, s + 0x10);
                setHalf(app, s + 0x28, uint16_t(half(app, s + 0x28) - copied));
                wanted -= copied;
            }
            else if (signedWord(app, s + 0x1c) + 0x1b < signedWord(app, s + 0x24))
            {
                setWord(app, s + 0xc, word(app, s + 0x14) + xaStereoBlockBytes(word(app, s + 0x1c)));
                setWord(app, s, 0x1c);
                decodeXaStereo(app, s);
                setWord(app, s + 0x1c, word(app, s + 0x1c) + 0x1c);
                wanted -= 0x1c;
            }
            else
            {
                const u32 saved = word(app, s + 0x10);
                setWord(app, s + 0xc, word(app, s + 0x14) + xaStereoBlockBytes(word(app, s + 0x1c)));
                setWord(app, s, 0x1c);
                setWord(app, s + 0x10, s + 0x2c);
                decodeXaStereo(app, s);
                setWord(app, s + 0x1c, word(app, s + 0x1c) + 0x1c);
                const uint16_t overshoot = uint16_t(half(app, s + 0x1c) - half(app, s + 0x24));
                setHalf(app, s + 0x28, uint16_t(0x1c - overshoot + 1));
                setHalf(app, s + 6, half(app, s + 0x108));
                setHalf(app, s + 4, half(app, s + 0x10a));
                setHalf(app, s + 0xa, half(app, s + 0x10c));
                setHalf(app, s + 8, half(app, s + 0x10e));
                setWord(app, s + 0x1c, uint32_t(imul(idiv(int32_t(word(app, s + 0x20)), 0x1c), 0x1c)));
                if (int32_t(word(app, s + 0x20)) % 0x1c != 0)
                {
                    // Its 28 frames in the arena: the decoder is handed them in the state.
                    const arena::Locals locals(app, 0x70);
                    const u32 block = locals.address();
                    setWord(app, s, 0x1c);
                    setWord(app, s + 0xc, word(app, s + 0x14) + xaStereoBlockBytes(word(app, s + 0x1c)));
                    setWord(app, s + 0x10, block);
                    decodeXaStereo(app, s);
                    const uint32_t frame = word(app, s + 0x1c) + 0x1c;
                    const uint32_t from = frame - word(app, s + 0x20);
                    setWord(app, s + 0x1c, frame);
                    u32 sample = block + 4 * (0x1c - from);
                    for (int32_t j = 0; int32_t(from) > 0 && j < int32_t(from); ++j, sample += 4)
                    {
                        const u32 kept = s + 0x2c + u32(signedHalf(app, s + 0x28)) * 4;
                        setHalf(app, kept, half(app, sample));
                        setHalf(app, s + 0x2c + u32(signedHalf(app, s + 0x28)) * 4 + 2, half(app, sample + 2));
                        setHalf(app, s + 0x28, uint16_t(half(app, s + 0x28) + 1));
                    }
                }
                setWord(app, s + 0x10, saved);
            }
        } while (wanted > 0);
    }
    setWord(app, s + 0x10, word(app, s + 0x10) + uint32_t(wanted) * 4);
    for (; wanted < 0; ++wanted)
    {
        const u32 out = word(app, s + 0x10);
        const u32 kept = s + 0x2c + u32(signedHalf(app, s + 0x28)) * 4;
        setHalf(app, kept, half(app, out));
        setHalf(app, kept + 2, half(app, out + 2));
        setWord(app, s + 0x10, out + 4);
        setHalf(app, s + 0x28, uint16_t(half(app, s + 0x28) + 1));
    }
    return 1;
}

/* Stereo XA with an intro: as the mono's, two samples a frame.  1. */
int32_t playXaStereoIntro(App* app, u32 s, int32_t wanted, u32 target)
{
    Output out{app, target};
    const int32_t held = signedHalf(app, s + 0x28);
    const auto putKeptFrame = [&](int32_t i) {
        out.put(half(app, s + 0x2c + 4 * u32(i)));
        out.put(half(app, s + 0x2e + 4 * u32(i)));
    };
    if (held >= wanted)
    {
        int32_t i = 0;
        for (; i < wanted; ++i)
            putKeptFrame(i);
        uint32_t left = 0;
        for (; i < signedHalf(app, s + 0x28); ++i, ++left)
        {
            setHalf(app, s + 0x2c + 4 * left, half(app, s + 0x2c + 4 * u32(i)));
            setHalf(app, s + 0x2e + 4 * left, half(app, s + 0x2e + 4 * u32(i)));
        }
        setHalf(app, s + 0x28, uint16_t(left));
        setWord(app, s + 0x10, out.at);
        return 1;
    }
    for (int32_t i = 0; i < held; ++i)
        putKeptFrame(i);
    setWord(app, s + 0x10, out.at);
    int32_t rest = wanted - held;
    int32_t n = signedWord(app, s + 0x20) - signedWord(app, s + 0x1c) - 0x1b;
    if (n > rest)
        n = rest;
    if (n < 0)
        n = 0;
    setWord(app, s, uint32_t(n));
    setWord(app, s + 0xc, word(app, s + 0x14) + xaStereoBlockBytes(word(app, s + 0x1c)));
    decodeXaStereo(app, s);
    setWord(app, s + 0x1c, word(app, s + 0x1c) + uint32_t(n) - word(app, s));
    const int32_t over = signedWord(app, s);
    uint32_t kept = 0;
    for (int32_t k = over; k < 0; ++k, ++kept)
    {
        const u32 from = word(app, s + 0x10) + 4 * u32(k);
        setHalf(app, s + 0x2c + 4 * kept, half(app, from));
        setHalf(app, s + 0x2e + 4 * kept, half(app, from + 2));
    }
    rest -= n;
    setHalf(app, s + 0x28, uint16_t(kept));
    setWord(app, s + 0x10, word(app, s + 0x10) - 4 * kept);
    if (int32_t(word(app, s + 0x20) - word(app, s + 0x1c)) < 0x1c)
    {
        setHalf(app, s + 0x108, half(app, s + 6));
        setHalf(app, s + 0x10a, half(app, s + 4));
        setHalf(app, s + 0x10c, half(app, s + 0xa));
        setHalf(app, s + 0x10e, half(app, s + 8));
        setWord(app, word(app, s + 0x110), u32(Mix::DecodeXaStereoLoop));
        if (rest > 0)
            playXaStereoLooped(app, s, rest, word(app, s + 0x10));
    }
    return 1;
}

/* ------------------------------------------------------- frame-coded */

/* The bit reader the coded sound reads its bits through (the state's first
 * three words): the next byte, the bits, how many there are.  The next `n`
 * bits (a mask of the table at 0x56b1d0 over the bits), the reader topped up
 * with a byte when fewer than 8 are left. */
uint32_t readCodedBits(App* app, u32 r, uint32_t n)
{
    const uint32_t value = word(app, n * 4 + 0x56b1d0) & word(app, r + 4);
    const uint32_t left = word(app, r + 8) - n;
    setWord(app, r + 8, left);
    setWord(app, r + 4, word(app, r + 4) >> (n & 0x1f));
    if (int32_t(left) < 8)
    {
        const uint32_t next = uint32_t(byteAt(app, word(app, r))) << (left & 0x1f);
        setWord(app, r, word(app, r) + 1);
        setWord(app, r + 8, left + 8);
        setWord(app, r + 4, word(app, r + 4) | next);
    }
    return value;
}

/* `n` bits passed over. */
void skipCodedBits(App* app, u32 r, uint32_t n)
{
    setWord(app, r + 4, word(app, r + 4) >> (n & 0x1f));
    const uint32_t left = word(app, r + 8) - n;
    setWord(app, r + 8, left);
    if (int32_t(left) < 8)
    {
        const uint32_t next = uint32_t(byteAt(app, word(app, r))) << (left & 0x1f);
        setWord(app, r + 4, word(app, r + 4) | next);
        setWord(app, r + 8, left + 8);
        setWord(app, r, word(app, r) + 1);
    }
}

/* A subframe's pulses, every `step`-th of 0x6c floats given to `put` (index,
 * the float's bits).  Kind 0: two bits each -- 0, -2.0, 0 or 2.0.  Otherwise
 * the codes of the tables at 0x56b2f4 (the next state by the low byte) and
 * 0x56b4f4 (the next table, the bits it took, the value): past 3 the value;
 * 2 or 3 a run of zeros (6 bits + 7); 0 or 1 a count of 1 bits from 7, then
 * its sign. */
template <class Put>
void readPulses(App* app, u32 r, uint32_t kind, int32_t step, Put&& put)
{
    int32_t i = 0;
    if (kind == 0)
    {
        do
        {
            const uint32_t pair = word(app, r + 4) & 3;
            uint32_t bits = 1, value = 0;
            if (pair == 1)
                bits = 2, value = 0xc0000000;
            else if (pair == 3)
                bits = 2, value = 0x40000000;
            put(i, value);
            skipCodedBits(app, r, bits);
            i += step;
        } while (i < 0x6c);
        return;
    }
    uint32_t table = 0;
    do
    {
        const uint32_t code = byteAt(app, (table << 8) + (word(app, r + 4) & 0xff) + 0x56b2f4);
        const uint32_t entry = code * 0xc;
        table = word(app, entry + 0x56b4f4);
        skipCodedBits(app, r, word(app, entry + 0x56b4f8));
        if (int32_t(code) > 3)
        {
            put(i, word(app, entry + 0x56b4fc));
            i += step;
        }
        else if (int32_t(code) > 1)
        {
            int32_t run = int32_t(readCodedBits(app, r, 6) + 7);
            if (int32_t(uint32_t(imul(run, step)) + uint32_t(i)) > 0x6c)
                run = step != 0 ? idiv(0x6c - i, step) : 0;
            for (int32_t k = 0; k < run; ++k, i += step)
                put(i, 0);
        }
        else
        {
            uint32_t count = 7;
            while (readCodedBits(app, r, 1) == 1)
                count += 1;
            const uint32_t negative = readCodedBits(app, r, 1) != 1;
            if (negative)
                count = 0u - count;
            put(i, bitsOf(float(int32_t(count))));
            i += step;
        }
    } while (i < 0x6c);
}

/* The odd samples between the even ones of an excitation (or the even
 * between the odd), 54 of them from `first` on: each from its neighbours 1,
 * 3 and 5 samples away either side, by the weights at 0x5520ec, 0x5520f4 and
 * 0x5520fc.  The samples from -5 to 5 + 108 must be there. */
void interpolateExcitation(App* app, float* first)
{
    const double c1 = doubleAt(app, 0x5520ec), c2 = doubleAt(app, 0x5520f4), c3 = doubleAt(app, 0x5520fc);
    for (int32_t i = 0; i < 0x1b0 / 8; ++i)
    {
        float* p = first + 2 * i;
        double sum = (double(p[-1]) + double(p[1])) * c1;
        sum = sum + (double(p[-3]) + double(p[3])) * c2;
        sum = sum + (double(p[-5]) + double(p[5])) * c3;
        *p = float(sum);
    }
}

/* The synthesis filter's 12 coefficients from the 12 reflection coefficients
 * at `k`, step by step through a lattice, a float at each step (the sums run
 * on in the x87's registers, the doubles here). */
void lattice(App* app, u32 k, float* out)
{
    float reflection[12];
    for (u32 i = 0; i < 12; ++i)
        reflection[i] = load<float>(app, k + 4 * i);
    float a[12];  // a[0] the lattice's -1st, a[i + 1] its i-th
    float history[12];
    a[0] = 1.0f;
    for (int32_t i = 0; i < 11; ++i)
        a[i + 1] = reflection[i];
    for (int32_t n = 0; n < 12; ++n)
    {
        double acc = -double(reflection[11]) * double(a[11]);
        for (int32_t e = 10; e >= 0; --e)
        {
            acc = acc - double(reflection[e]) * double(a[e]);
            a[e + 1] = float(double(reflection[e]) * acc + double(a[e]));
        }
        const float latest = float(acc);
        a[0] = latest;
        history[n] = latest;
        float result = latest;
        if (n > 0)
        {
            double sum = double(latest);
            for (int32_t i = 0; i < n; ++i)
                sum = sum - double(out[i]) * double(history[n - 1 - i]);
            result = float(sum);
        }
        out[n] = result;
    }
}

/* `blocks` of 12 samples of the excitation from sample `first` (at +0x684 of
 * the state) through the synthesis filter: its 12 coefficients from the
 * reflection coefficients at +0x114, each sample the excitation there plus
 * the 12 last outputs (a ring at +0x144) by them; the sample stored plus 0
 * (or 1.5 * 2^23, which rounds it to a whole number).  Unrolled by 12 as the
 * code is: of each 12, the 4th and the 11th add the output as stored (a
 * float), the others as the x87 holds it. */
void synthesize(App* app, u32 s, uint32_t first, int32_t blocks, bool round)
{
    float coefficients[12];
    lattice(app, s + 0x114, coefficients);
    const double offset = round ? double(floatOf(0x4b400000)) : 0.0;
    u32 block = first * 4 + s + 0x684;
    for (int32_t b = 0; b < blocks; ++b, block += 0x30)
        for (u32 j = 0; j < 12; ++j)
        {
            const u32 x = block + 4 * j;
            double sum = double(coefficients[0]) * singleAt(app, s + 0x144 + 4 * ((12 - j) % 12)) + singleAt(app, x);
            for (u32 k = 1; k < 12; ++k)
                sum = sum + double(coefficients[k]) * singleAt(app, s + 0x144 + 4 * ((k + 12 - j) % 12));
            const u32 ring = s + 0x144 + 4 * (11 - j);
            setSingle(app, ring, sum);
            if (j == 3 || j == 10)
                sum = singleAt(app, ring);
            setSingle(app, x, sum + offset);
        }
}

/* A frame-coded sound's decoder set up, the mixer's emms first: its bit
 * reader on the data after the first byte, its header (a flag, a shift, a
 * scale and the gains -- 64 floats, each the scale times the last) and its
 * history cleared. */
int32_t startCoded(App* app, u32 data, u32 s)
{
    setWord(app, s + 8, 8);
    setWord(app, s + 4, byteAt(app, data));
    setWord(app, s, data + 1);
    setWord(app, s + 0xc, readCodedBits(app, s, 1));
    setWord(app, s + 0x10, 0x20 - readCodedBits(app, s, 4));
    const uint32_t first = readCodedBits(app, s, 4) + 1;
    setSingle(app, s + 0x14, double(int64_t(first)) * doubleAt(app, 0x552104));
    const uint32_t shift = readCodedBits(app, s, 6);
    const double scale = double(int64_t(shift)) * doubleAt(app, 0x55210c) + doubleAt(app, 0x552114);
    for (u32 a = s + 4; a != s + 0x100; a += 4)
        setSingle(app, a + 0x14, singleAt(app, a + 0x10) * scale);
    for (u32 a = s + 4; a != s + 0x34; a += 4)
    {
        setWord(app, a + 0x110, 0);
        setWord(app, a + 0x140, 0);
    }
    for (u32 a = s + 4; a != s + 0x514; a += 4)
        setWord(app, a + 0x170, 0);
    return int32_t(s + 0x510);
}

/* One frame of 432 samples, the mixer's emms first: the change of the 12
 * reflection coefficients (6 bits each for 4, 5 for 8, by the tables at
 * 0x56b1f4 and 0x56b234, a quarter of it a step); 4 subframes of 108, each
 * the past excitation at its lag by one gain plus the pulses (every other
 * one, the rest interpolated and the gain scaled) by the other; the
 * excitation kept, then the synthesis filter over 12, 12, 12 and 396
 * samples, the coefficients a step nearer before each. */
int32_t decodeCodedFrame(App* app, u32 s, uint32_t round)
{
    float deltas[12];
    const double quarter = doubleAt(app, 0x55211c);
    const auto delta = [&](int32_t i, uint32_t index, u32 table) {
        deltas[i] = float((singleAt(app, index * 4 + table) - singleAt(app, s + 0x114 + 4 * u32(i))) * quarter);
    };
    const uint32_t firstBits = readCodedBits(app, s, 6);
    const uint32_t shortBlock = firstBits < word(app, s + 0x10) ? 1 : 0;
    delta(0, firstBits, 0x56b1f4);
    for (int32_t i = 1; i < 4; ++i)
        delta(i, readCodedBits(app, s, 6), 0x56b1f4);
    for (int32_t i = 4; i < 12; ++i)
        delta(i, readCodedBits(app, s, 5), 0x56b234);
    float buffer[5 + 108 + 5] = {};  // the excitation, with 5 zeros either side for the interpolation
    float* excitation = buffer + 5;
    uint32_t lagBase = 0xd8;
    for (uint32_t sub = 0; sub != 0x6c0; sub += 0x1b0)
    {
        const uint32_t lag = lagBase - readCodedBits(app, s, 8);
        const double gain1 = double(float(double(readCodedBits(app, s, 4)) * doubleAt(app, 0x552124)));
        double gain2 = singleAt(app, s + readCodedBits(app, s, 6) * 4 + 0x14);
        const auto put = [&](int32_t i, uint32_t bits) { excitation[i] = floatOf(bits); };
        if (word(app, s + 0xc) == 0)
            readPulses(app, s, shortBlock, 1, put);
        else
        {
            const uint32_t phase = readCodedBits(app, s, 1);
            const uint32_t second = readCodedBits(app, s, 1);
            readPulses(app, s, shortBlock, 2, [&](int32_t i, uint32_t bits) { excitation[phase + i] = floatOf(bits); });
            if (second != 0)
            {
                for (int32_t k = 0; k < 0x1b0 / 8; ++k)
                    excitation[1 - int32_t(phase) + 2 * k] = 0.0f;
            }
            else
            {
                for (int32_t i = 0; i < 5; ++i)
                {
                    buffer[i] = 0.0f;
                    buffer[5 + 108 + i] = 0.0f;
                }
                interpolateExcitation(app, excitation + 1 - int32_t(phase));
                gain2 = double(float(gain2 * doubleAt(app, 0x55212c)));
            }
        }
        const u32 lagAt = lag * 4 + s;
        for (uint32_t i = 0; i != 0x1b0; i += 4)
            setSingle(app, s + sub + 4 + i + 0x680,
                      gain1 * singleAt(app, lagAt + i + 0x174) + gain2 * double(excitation[i / 4]));
        lagBase += 0x6c;
    }
    copyForward(app, s + 0x174, s + 0x834, 0x510);
    const u32 places[4][2] = {{0, 1}, {0xc, 1}, {0x18, 1}, {0x24, 0x21}};
    for (const auto& p : places)
    {
        for (u32 i = 0; i < 12; ++i)
            setSingle(app, s + 0x114 + 4 * i, double(deltas[i]) + singleAt(app, s + 0x114 + 4 * i));
        synthesize(app, s, p[0], int32_t(p[1]), round != 0);
    }
    return int32_t(s + 0xd44);  // as the last synthesis leaves it: past the last sample it filtered
}

/* A decoded frame's samples as dwords, each to 16 bits, clipped by its low 17
 * bits as the code tests them.  The last sample as written (`to` with none). */
uint32_t clipToWords(App* app, u32 from, u32 to, int32_t count)
{
    uint32_t last = to;
    for (int32_t i = 0; i < count; ++i)
    {
        uint32_t v = word(app, from + 4 * u32(i)) & 0x1ffff;
        if (v > 0x7fff && v < 0x18000)
            v = v >= 0x10000 ? 0x8000 : 0x7fff;
        setHalf(app, to + 2 * u32(i), uint16_t(v));
        last = v;
    }
    return last;
}

/* A frame-coded sound: what is left of the frame (432 samples as dwords at
 * +0x684, the length at +0xd44, the samples of the frame left at +0xd48, the
 * frames played at +0xd4c) first, then frame after frame; past the end,
 * silence.  1; -1 at its end. */
int32_t playCoded(App* app, u32 s, int32_t wanted, u32 out)
{
    const uint32_t played = word(app, s + 0xd4c);
    if (played >= word(app, s + 0xd44))
        return -1;
    int32_t over = int32_t(played + uint32_t(wanted) - word(app, s + 0xd44));
    setWord(app, s + 0xd4c, played + uint32_t(wanted));
    if (over > 0)
        wanted -= over;
    else
        over = 0;
    const u32 frame = s + 0x684;
    const auto copy = [&](int32_t n) {
        clipToWords(app, frame + ((0x1b0 - word(app, s + 0xd48)) << 2), out, n);
        out += uint32_t(n) * 2;
        setWord(app, s + 0xd48, word(app, s + 0xd48) - uint32_t(n));
        wanted -= n;
    };
    int32_t n = int32_t(word(app, s + 0xd48));
    if (wanted < n)
        n = wanted;
    copy(n);
    if (wanted > 0)
    {
        do
        {
            decodeCodedFrame(app, s, 1);
            setWord(app, s + 0xd48, 0x1b0);
            copy(wanted < 0x1b0 ? wanted : 0x1b0);
        } while (wanted > 0);
    }
    for (; over > 0; --over, out += 2)
        setHalf(app, out, 0);
    return 1;
}

/* A frame-coded sound set up, its decoder by startCoded.  0xd50, the state's
 * size. */
int32_t setupCoded(App* app, u32 data, uint32_t length, u32 s, u32 decoderSlot,
                  u32 playedSlot)
{
    startCoded(app, data, s);
    setWord(app, s + 0xd48, 0);
    setWord(app, s + 0xd4c, 0);
    setWord(app, s + 0xd44, length);
    setWord(app, decoderSlot, u32(Mix::DecodeCoded));
    setWord(app, playedSlot, u32(Mix::SecondCoded));
    return 0xd50;
}

/* A chunk's raw block (a first byte of 0): the bit reader after the byte and
 * the one that follows it, 8 bits there. */
void startRawBlock(App* app, u32 s, u32 chunk)
{
    setWord(app, s + 4, byteAt(app, chunk + 1));
    setWord(app, s + 8, 8);
    setWord(app, s, word(app, s + 0xd44) + 2);
}

/* A frame-coded sound streamed from memory: the chunk at +0xd44, its samples
 * at +0xd48, the sample in it at +0xd4c and the samples of the decoded frame
 * left at +0xd50.  Frame after frame, the chunk's end asked of the refill
 * (the chunk's and its samples' slots handed); a chunk starting with 0 a
 * raw block, any other its decoder's set-up; none, and the rest is silence.
 * 1; -1 with no chunk. */
int32_t playCodedStreamed(App* app, u32 s, int32_t wanted, u32 out)
{
    if (word(app, s + 0xd44) == 0)
        return -1;
    while (wanted > 0)
    {
        if (signedWord(app, s + 0xd4c) >= signedWord(app, s + 0xd48))
        {
            const int32_t refilled = stream::refillChunk(app, s + 0xd44, s + 0xd48);
            const u32 more = u32(refilled);
            const u32 chunk = word(app, s + 0xd44);
            if (more != 0 || chunk == 0)
            {
                clearBytes(app, out, uint32_t(wanted) * 2);
                setWord(app, s + 0xd4c, 0);
                setWord(app, s + 0xd48, 0);
                return 1;
            }
            if (byteAt(app, chunk) == 0)
                startRawBlock(app, s, chunk);
            else
                startCoded(app, chunk + 1, s);
            setWord(app, s + 0xd4c, 0);
        }
        if (signedWord(app, s + 0xd50) <= 0)
        {
            decodeCodedFrame(app, s, 1);
            setWord(app, s + 0xd50, 0x1b0);
        }
        int32_t n = signedWord(app, s + 0xd48) - signedWord(app, s + 0xd4c);
        if (wanted < n)
            n = wanted;
        if (n > signedWord(app, s + 0xd50))
            n = signedWord(app, s + 0xd50);
        clipToWords(app, ((0x1b0 - word(app, s + 0xd50)) << 2) + s + 0x684, out, n);
        setWord(app, s + 0xd4c, word(app, s + 0xd4c) + uint32_t(n));
        out += uint32_t(n) * 2;
        setWord(app, s + 0xd50, word(app, s + 0xd50) - uint32_t(n));
        wanted -= n;
    }
    return 1;
}

/* A frame-coded sound streamed set up, its first chunk to come.  0xd54, the
 * state's size. */
void setupCodedStreamed(App* app, u32 s, u32 decoderSlot, u32 resultSlot)
{
    setWord(app, s + 0xd44, 1);
    setWord(app, s + 0xd48, 0);
    setWord(app, s + 0xd4c, 0);
    setWord(app, s + 0xd50, 0);
    setWord(app, resultSlot, 0);
    setWord(app, decoderSlot, u32(Mix::DecodeCodedStream));
}

/* A frame-coded sound from a packet player: the packet at +0xd44, its
 * samples at +0xd48, the player at +0xd4c, the frames taken since the last
 * release at +0xd50, and (words) the sample in the packet at +0xd54 and the
 * samples of the decoded frame left at +0xd56.  As the streamed one's, the
 * packets from 0x5118fc, those taken given back (0x511998).  The frames taken
 * this time. */
int32_t playCodedPackets(App* app, u32 s, int32_t wanted, u32 out)
{
    if (word(app, s + 0xd50) != 0)
    {
        stream::packetFramesPlayedOf(app, int32_t(word(app, s + 0xd4c)), u32(word(app, s + 0xd50)));
        setWord(app, s + 0xd50, 0);
    }
    while (wanted > 0)
    {
        if (int32_t(half(app, s + 0xd54)) >= signedWord(app, s + 0xd48))
        {
            const int32_t next = stream::packetTaken(app, int32_t(word(app, s + 0xd4c)), record<u32>(app, s + 0xd48));
            const u32 packet = u32(next);
            setWord(app, s + 0xd44, packet);
            if (packet == 0)
            {
                if (word(app, s + 0xd50) != 0)
                    clearBytes(app, out, uint32_t(wanted) * 2);
                setHalf(app, s + 0xd54, 0);
                setWord(app, s + 0xd48, 0);
                break;
            }
            if (byteAt(app, packet) != 0)
            {
                startCoded(app, packet + 1, s);
            }
            else
                startRawBlock(app, s, packet);
            setHalf(app, s + 0xd54, 0);
        }
        if (signedHalf(app, s + 0xd56) <= 0)
        {
            decodeCodedFrame(app, s, 1);
            setHalf(app, s + 0xd56, 0x1b0);
        }
        int32_t n = int32_t(word(app, s + 0xd48) - half(app, s + 0xd54));
        if (wanted < n)
            n = wanted;
        if (signedHalf(app, s + 0xd56) < n)
            n = signedHalf(app, s + 0xd56);
        clipToWords(app, ((0x1b0 - u32(signedHalf(app, s + 0xd56))) << 2) + s + 0x684, out, n);
        setHalf(app, s + 0xd54, uint16_t(half(app, s + 0xd54) + n));
        setWord(app, s + 0xd50, word(app, s + 0xd50) + uint32_t(n));
        out += uint32_t(n) * 2;
        setHalf(app, s + 0xd56, uint16_t(half(app, s + 0xd56) - n));
        wanted -= n;
    }
    return int32_t(word(app, s + 0xd50));
}

/* A frame-coded sound from a packet player set up, its player by 0x52d160.
 * 0xd58, the state's size. */
int32_t setupCodedPackets(App* app, u32 sound, u32 s, u32 decoderSlot, u32 resultSlot)
{
    const u32 player = u32(packetPlayerOfVoice(app, sound));
    setWord(app, s + 0xd44, 0);
    setWord(app, s + 0xd48, 0);
    setHalf(app, s + 0xd54, 0);
    setHalf(app, s + 0xd56, 0);
    setWord(app, s + 0xd4c, player);
    setWord(app, s + 0xd50, 0);
    setWord(app, resultSlot, 0);
    setWord(app, decoderSlot, u32(Mix::DecodeCodedPackets));
    return 0xd58;
}

/* ------------------------------------------------------ conversions */

/* 16-bit samples to floats, eight at a time (read, then written) and the
 * rest one by one. */
void shortsToFloats(App* app, int32_t count, u32 from, u32 to)
{
    if (count > 7)
    {
        count -= 7;
        do
        {
            float v[8];
            for (u32 i = 0; i < 8; ++i)
                v[i] = float(load<int16_t>(app, from + 2 * i));
            for (u32 i = 0; i < 8; ++i)
                store<float>(app, to + 4 * i, v[i]);
            from += 0x10;
            to += 0x20;
            count -= 8;
        } while (count > 0);
        count += 7;
    }
    for (; count > 0; --count, from += 2, to += 4)
        store<float>(app, to, float(load<int16_t>(app, from)));
}

/* 8-bit samples to floats by the table at 0xa0c2a0, four at a time (read,
 * then written) and the rest one by one. */
void bytesToFloats(App* app, int32_t count, u32 from, u32 to)
{
    if (count > 3)
    {
        count -= 3;
        do
        {
            uint32_t v[4];
            for (u32 i = 0; i < 4; ++i)
                v[i] = word(app, byteAt(app, from + i) * 4 + 0xa0c2a0);
            for (u32 i = 0; i < 4; ++i)
                setWord(app, to + 4 * i, v[i]);
            from += 4;
            to += 0x10;
            count -= 4;
        } while (count > 0);
        count += 3;
    }
    for (; count > 0; --count, ++from, to += 4)
        setWord(app, to, word(app, byteAt(app, from) * 4 + 0xa0c2a0));
}

/* `frames` of stereo floats at `from`: each frame's two sides added and
 * halved, rounded to a whole number by adding 1.5 * 2^23 (the float written
 * back over the left side), then clipped to 16 bits by its low 20 bits as
 * the code tests them. */
u32 floatsToWords(App* app, uint32_t frames, u32 from, u32 to)
{
    const u32 end = (frames << 3) + from;
    const double half_ = doubleAt(app, 0x54e304), rounder = doubleAt(app, 0x54e30c);
    u32 a = from;
    for (; a < end; a += 8, to += 2)
    {
        const float rounded = float((singleAt(app, a + 4) + singleAt(app, a)) * half_ + rounder);
        store<float>(app, a, rounded);
        const uint32_t bits = bitsOf(rounded) & 0xfffff;
        uint16_t w = uint16_t(bits);
        if (bits > 0x7fff && bits < 0xf8000)
            w = bits >= 0x80000 ? 0x8000 : 0x7fff;
        setHalf(app, to, w);
    }
    return a;  // where the loop stopped, as the code leaves it
}

/* The history of stereo XA and of mono, kept by the code in the game's
 * variables. */
constexpr u32 kXaFirst = 0x56ad50, kXaSecond = 0x56ad60, kXaNibbles = 0xa0baa0;
constexpr u32 kStereoHistory = 0x567870, kMonoHistory = 0x567880;

/* Stereo XA by the x87, 28 frames a block of 30 bytes: two header bytes -- a
 * filter for each side, and a shift for each -- then the nibbles, a byte a
 * frame, the high one the left side's.  Each side a float, the sum of its
 * last two by the filter's pair of coefficients and the nibble's value; the
 * history (the four floats at 0x567870) as stored.  The state: [+0] frames
 * left, [+4..+0x10] the history, [+0x14] the data, [+0x18] where. */
void decodeXaStereoFloats(App* app, u32 s)
{
    u32 from = word(app, s + 0x14), to = word(app, s + 0x18);
    uint32_t h[4];
    for (u32 i = 0; i < 4; ++i)
    {
        h[i] = word(app, s + 4 + 4 * i);
        setWord(app, kStereoHistory + 4 * i, h[i]);
    }
    while (signedWord(app, s) > 0)
    {
        setWord(app, s, word(app, s) - 0x1c);
        const uint32_t lo = byteAt(app, from) & 0xf, hi = byteAt(app, from) >> 4;
        const double secondLo = singleAt(app, lo * 4 + kXaSecond), firstLo = singleAt(app, lo * 4 + kXaFirst);
        const double secondHi = singleAt(app, hi * 4 + kXaSecond), firstHi = singleAt(app, hi * 4 + kXaFirst);
        const u32 shiftHi = u32(byteAt(app, from + 1) >> 4) << 6, shiftLo = u32(byteAt(app, from + 1) & 0xf) << 6;
        from += 2;
        for (int32_t n = 0x1c; n > 0; n -= 2)
        {
            for (u32 half_ = 0; half_ < 2; ++half_)
            {
                // The first half takes (a, b, c, d) = (h0, h1, h2, h3); the second (h1, h0, h3, h2).
                const u32 a = half_ == 0 ? 0 : 1, b = half_ == 0 ? 1 : 0;
                const u32 c = half_ == 0 ? 2 : 3, d = half_ == 0 ? 3 : 2;
                const uint8_t code = byteAt(app, from + half_);
                const double left = (double(floatOf(h[a])) * firstHi + double(floatOf(h[b])) * secondHi)
                                    + singleAt(app, shiftHi + u32(code >> 4) * 4 + kXaNibbles);
                const double right = (double(floatOf(h[c])) * firstLo + double(floatOf(h[d])) * secondLo)
                                     + singleAt(app, shiftLo + u32(code & 0xf) * 4 + kXaNibbles);
                setSingle(app, to + 8 * half_, left);
                h[b] = bitsOf(float(left));
                setSingle(app, to + 8 * half_ + 4, right);
                h[d] = bitsOf(float(right));
            }
            from += 2;
            to += 0x10;
        }
    }
    setWord(app, s + 0x18, to);
    for (u32 i = 0; i < 4; ++i)
    {
        setWord(app, kStereoHistory + 4 * i, h[i]);
        setWord(app, s + 4 + 4 * i, h[i]);
    }
}

/* Mono XA by the x87, 28 samples a block of 15 bytes: a header byte -- the
 * filter and the shift -- then the nibbles, the high one first.  Each sample
 * a float, the sum of the last two by the filter's pair of coefficients and
 * the nibble's value; a pair at a time, the second of one going into the next
 * as the x87 holds it.  The history (the last two, as stored) is the
 * variables 0x567880 and 0x567884.  The state: [+0] samples left, [+4] and
 * [+8] the history, [+0xc] the data, [+0x10] where. */
void decodeXaMonoFloats(App* app, u32 s)
{
    u32 from = word(app, s + 0xc), to = word(app, s + 0x10);
    setWord(app, kMonoHistory, word(app, s + 4));
    setWord(app, kMonoHistory + 4, word(app, s + 8));
    while (signedWord(app, s) > 0)
    {
        setWord(app, s, word(app, s) - 0x1c);
        const uint32_t filter = byteAt(app, from) >> 4;
        const double second = singleAt(app, filter * 4 + kXaSecond), first = singleAt(app, filter * 4 + kXaFirst);
        const u32 shift = u32(byteAt(app, from) & 0xf) << 6;
        ++from;
        const double lastSample = singleAt(app, kMonoHistory), beforeLast = singleAt(app, kMonoHistory + 4);
        double a = lastSample, b = lastSample, c = beforeLast * second;
        double y1 = 0, y2 = 0;
        for (int32_t n = 0; n < 14; ++n)
        {
            const uint8_t code = byteAt(app, from + u32(n));
            y1 = (c + a * first) + singleAt(app, shift + u32(code >> 4) * 4 + kXaNibbles);
            const double bSecond = b * second;
            setSingle(app, to + u32(n) * 8, y1);
            y2 = (bSecond + y1 * first) + singleAt(app, shift + u32(code & 0xf) * 4 + kXaNibbles);
            setSingle(app, to + u32(n) * 8 + 4, y2);
            c = y1 * second;
            a = y2;
            b = y2;
        }
        from += 0xe;
        to += 0x70;
        setSingle(app, kMonoHistory + 4, y1);
        setSingle(app, kMonoHistory, y2);
    }
    setWord(app, s + 4, word(app, kMonoHistory));
    setWord(app, s + 8, word(app, kMonoHistory + 4));
    setWord(app, s + 0x10, to);
}

}  // namespace

/* The 8-bit volume and resampler functions and the decoders' set-ups here, as
 * C++ (port_snd_mixer.h), and the game's entries over them. */

void monoVolumeHooked(App* app, u32 state, u32 addSlot, u32 volumeSlot)
{
    hookMonoVolume(app, state, addSlot, volumeSlot);
}

void stereoVolumeHooked(App* app, u32 state, u32 addSlot, u32 volumeSlot)
{
    hookStereoVolume(app, state, addSlot, volumeSlot);
}

void monoLevelsSet(App* app, u32 state, u32 left, u32 right)
{
    setMonoLevels(app, state, left, right);
}

void stereoLevelsSet(App* app, u32 state, u32 left, u32 right)
{
    setStereoLevels(app, state, left, right);
}

void mono8ResamplerSetUp(App* app, u32 state, u32 stepSlot, u32 neededSlot, u32 resamplerSlot)
{
    setupResampler8Mono(app, state, stepSlot, neededSlot, resamplerSlot);
}

void stereo8ResamplerSetUp(App* app, u32 state, u32 stepSlot, u32 neededSlot, u32 resamplerSlot)
{
    setupResampler8Stereo(app, state, stepSlot, neededSlot, resamplerSlot);
}

void mono8StepSet(App* app, u32 state, u32 step)
{
    setResamplerStep(app, state, step, kMono8Steps);
}

void stereo8StepSet(App* app, u32 state, u32 step)
{
    setResamplerStep(app, state, step, kStereo8Steps);
}

/* 0x527520's and its kin's: PCM streamed from a file, `frameBytes` a frame --
 * the second function's slot none, the packet player the voice's.  0x14. */
int32_t pcmFileDecoder(App* app, const DecoderStart& d, int32_t frameBytes)
{
    setWord(app, d.secondSlot, 0);
    return setupPcmFile(app, d.voice, frameBytes, d.decoderSlot, d.state);
}

/* 0x529778's: XA streamed set up, its first chunk to come (the length the
 * chunk's).  0x54, the state's size. */
int32_t xaStreamDecoder(App* app, const DecoderStart& d)
{
    const u32 s = d.state;
    setWord(app, s + 0x10, 1);
    setWord(app, s + 0x18, 0);
    setHalf(app, s + 0x1c, 0);
    setHalf(app, s + 6, 0);
    setHalf(app, s + 4, 0);
    setWord(app, s + 0x14, d.length);
    setWord(app, d.decoderSlot, u32(Mix::DecodeXaStream));
    setWord(app, d.secondSlot, 0);
    return 0x54;
}

/* 0x5299f4's: XA from a packet player set up, its player by 0x52d160 (the
 * length the packet's).  0x5c, the state's size. */
int32_t xaPacketDecoder(App* app, const DecoderStart& d)
{
    const u32 player = u32(packetPlayerOfVoice(app, d.voice));
    const u32 s = d.state;
    setWord(app, s + 0x10, 0);
    setWord(app, s + 0x18, 0);
    setHalf(app, s + 0x24, 0);
    setHalf(app, s + 6, 0);
    setHalf(app, s + 4, 0);
    setWord(app, s + 0x20, 0);
    setWord(app, s + 0x1c, player);
    setWord(app, s + 0x14, d.length);
    setWord(app, d.decoderSlot, u32(Mix::DecodeXaPackets));
    setWord(app, d.secondSlot, 0);
    return 0x5c;
}

/* 0x529c2c's: stereo XA played once set up.  0x90, the state's size. */
int32_t xaStereoOnceDecoder(App* app, const DecoderStart& d)
{
    const u32 s = d.state;
    setWord(app, s + 0x1c, 0);
    setHalf(app, s + 0x20, 0);
    setHalf(app, s + 6, 0);
    setHalf(app, s + 4, 0);
    setHalf(app, s + 0xa, 0);
    setHalf(app, s + 8, 0);
    setWord(app, s + 0x14, d.data);
    setWord(app, s + 0x18, d.length);
    setWord(app, d.decoderSlot, u32(Mix::DecodeXaStereoOnce));
    setWord(app, d.secondSlot, u32(Mix::SecondXaStereoOnce));
    return 0x90;
}

/* 0x52a144's: stereo XA with an intro set up (the loop's start and the
 * length on the stack).  0x114, the state's size. */
int32_t xaStereoIntroDecoder(App* app, const DecoderStart& d)
{
    const u32 s = d.state;
    setWord(app, s + 0x1c, 0);
    setHalf(app, s + 0x28, 0);
    setHalf(app, s + 6, 0);
    setHalf(app, s + 4, 0);
    setHalf(app, s + 0xa, 0);
    setHalf(app, s + 8, 0);
    setWord(app, s + 0x14, d.data);
    setWord(app, s + 0x18, d.length);
    setWord(app, s + 0x20, d.loopStart);
    setWord(app, s + 0x24, d.loopEnd);
    setWord(app, s + 0x110, d.decoderSlot);
    setWord(app, d.decoderSlot, u32(Mix::DecodeXaStereoIntro));
    setWord(app, d.secondSlot, 0);
    return 0x114;
}

/* 0x52a790's: a frame-coded sound set up, its decoder by 0x52de94. */
int32_t codedDecoder(App* app, const DecoderStart& d)
{
    return setupCoded(app, d.data, d.length, d.state, d.decoderSlot, d.secondSlot);
}

/* 0x52a970's: a frame-coded sound streamed set up.  0xd54, the state's size. */
int32_t codedStreamDecoder(App* app, const DecoderStart& d)
{
    setupCodedStreamed(app, d.state, d.decoderSlot, d.secondSlot);
    return 0xd54;
}

/* 0x52ab70's: a frame-coded sound from a packet player set up, its player by
 * 0x52d160. */
int32_t codedPacketDecoder(App* app, const DecoderStart& d)
{
    return setupCodedPackets(app, d.voice, d.state, d.decoderSlot, d.secondSlot);
}

/* What the mix calls through a channel's slots (port_snd_mixer.h). */

// ---------------------------------------------------------------- pan

int32_t bufferPositioned(App* app, uint32_t angle, uint32_t elevation, float* to)
{
    return voiceBufferPosition(app, angle, elevation, to);
}

int32_t bufferPositioned(App* app, uint32_t angle, uint32_t elevation, u32 to)
{
    return voiceBufferPosition(app, angle, elevation, &app->getMemory<float>(to));
}

// ---------------------------------------------------------- resamplers

u32 mono8NeededDown(App* app, u32 state, u32 frames)
{
    return framesNeededDown(app, state, frames, kMono8Flags);
}

u32 mono8NeededUp(App* app, u32 state, u32 frames)
{
    return framesNeededUp(app, state, frames, kMono8Flags);
}

u32 stereo8NeededDown(App* app, u32 state, u32 frames)
{
    return framesNeededDown(app, state, frames, kStereo8Flags);
}

u32 stereo8NeededUp(App* app, u32 state, u32 frames)
{
    return framesNeededUp(app, state, frames, kStereo8Flags);
}

int32_t mono8ResampledDown(App* app, u32 state, u32 count, u32 source, u32 target)
{
    return resampleDown8Mono(app, state, count, source, target);
}

int32_t mono8ResampledUp(App* app, u32 state, u32 count, u32 source, u32 target)
{
    return resampleUp8Mono(app, state, count, source, target);
}

int32_t stereo8ResampledDown(App* app, u32 state, u32 count, u32 source, u32 target)
{
    return resampleDown8Stereo(app, state, count, source, target);
}

int32_t stereo8ResampledUp(App* app, u32 state, u32 count, u32 source, u32 target)
{
    return resampleUp8Stereo(app, state, count, source, target);
}

// ------------------------------------------------------------ decoders

int32_t pcmFileDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playPcmFromFile(app, state, wanted, target);
}

int32_t xaStreamDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playXaMonoStreamed(app, state, wanted, target);
}

int32_t xaPacketsDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playXaMonoPackets(app, state, wanted, target);
}

int32_t xaStereoOnceDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playXaStereoOnce(app, state, wanted, target);
}

int32_t xaStereoLoopDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playXaStereoLooped(app, state, wanted, target);
}

int32_t xaStereoIntroDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playXaStereoIntro(app, state, wanted, target);
}

int32_t codedDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playCoded(app, state, wanted, target);
}

int32_t codedStreamDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playCodedStreamed(app, state, wanted, target);
}

int32_t codedPacketsDecoded(App* app, u32 state, int32_t wanted, u32 target)
{
    return playCodedPackets(app, state, wanted, target);
}

// ------------------------------------------------------- conversions

/* The conversions' cores (port_snd_mixer.h): the result register as it was, the registers kept, as the game's code has them. */
void samples16Converted(App* app, int32_t count, u32 from, u32 to)
{
    shortsToFloats(app, count, from, to);
}

void samples8Converted(App* app, int32_t count, u32 from, u32 to)
{
    bytesToFloats(app, count, from, to);
}

u32 floatsPacked(App* app, uint32_t frames, u32 from, u32 to)
{
    return floatsToWords(app, frames, from, to);
}

void xaStereoConverted(App* app, u32 state)
{
    decodeXaStereoFloats(app, state);
}

void xaMonoConverted(App* app, u32 state)
{
    decodeXaMonoFloats(app, state);
}

}  // namespace port
}  // namespace nfs3hp
