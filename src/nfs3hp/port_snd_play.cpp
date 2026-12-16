#include "port_snd.h"
#include "port_snd_play.h"
#include "port_snd_calls.h"
#include "port_snd_mixer.h"
#include "port_snd_binaural.h"
#include "isnd_calls.h"
#include "native_ea_memory.h"

#ifdef __ANDROID__
#include <SDL3/SDL.h>
#endif

#include <cstdio>
#include <cstdlib>

/* EA's SND library, rewritten (port_snd.h says how): what a sound is played
 * from.  A bank (SNDbankadd) holds patches; a patch is a stream of tags --
 * each a byte, its data's length and up to 4 bytes of it -- that set up
 * timbres (0xfe ends one), each played on voices of its own when the play's
 * key and velocity are in its ranges; a timbre's sample (0xfd starts its
 * platform part) is played on a mixer's channel by playSample and
 * startChannel.  When a bank is added, its patches' offsets become addresses
 * and each sample's place is written into its tags (resolvePatch).
 *
 * Where the game's code reads a local it set on no path -- after an error
 * that came back -- the rewrite reads it where the code has it on the stack,
 * as the code finds it. */
namespace nfs3hp
{
namespace port
{

namespace
{

constexpr Where kTimbreError{0x54e638, 0x54e648}, kPatchError{0x54e638, 0x54e730};
constexpr Where kResolveError{0x54e638, 0x54e7ac}, kInfoError{0x54e890, 0x54e8a0};
constexpr Where kRemovePatError{0x54e910, 0x54e920}, kBankAllocError{0x54e960, 0x54e970};
constexpr Where kDownloadError{0x54e9b4, 0x54e9c4}, kPlayPlatformError{0x55194c, 0x55195c};
constexpr Where kPlatformResolveError{0x551a10, 0x551a20}, kMixStartError{0x54e184, 0x54e1cc};
constexpr Where kPacketError{0x551bb0, 0x551bc0}, kCheckError{0x551c50, 0x551c60};
constexpr Where kRemoveError{0x54b10c, 0x54b11c}, kAddError{0x54b198, 0x54b1a4};
constexpr Where kHeaderSizeError{0x54b1d0, 0x54b1e0}, kHeaderCopyError{0x54b228, 0x54b238};
constexpr Where kPatPresentError{0x54dc24, 0x54dc34}, kMasterError{0x54ab28, 0x54ab38};

constexpr uint16_t kPatchId = 0x5450;   // 'PT'
constexpr u32 kBankId = 0x6c4b4e42;   // 'BNKl'
constexpr u32 kDefaultEnvelope = 0x5678a8;
// The mixer's functions for each format, which iSNDmixinit set: the decoders'
// inits by format, compression and way of playing; the volume functions'
// inits by format; the resamplers' inits, plain and better.
constexpr Table<u32> kDecoderInits{0x9f6a6c};
constexpr Table<u32> kVolumeInits{0x9f6adc};
constexpr Table<u32> kResamplerInits{0x9f6aec}, kBetterResamplerInits{0x9f6afc};

uint8_t byteAt(App* app, u32 at) { return app->getMemory<uint8_t>(at); }
u32 wordAt(App* app, u32 at) { return app->getMemory<u32>(at); }

/* A patch's tags: past its 4-byte header, or 8 when bit 1 of byte 3 says. */
u32 patchTags(App* app, u32 patch) { return patch + ((byteAt(app, patch + 3) & 2) ? 8 : 4); }

/* A tag reader reading from `place`: its number and data are 0 (what the code's frame held)
 * until a tag of at most 4 bytes sets them. */
Tag readerAt(u32 place)
{
    Tag t{};
    t.place = place;
    return t;
}

/* A bank's patch table's entry `index`: at +0x14 for version 4, +0xc else. */
u32 patchSlot(App* app, u32 bank, int32_t index)
{
    return bank + u32(index) * 4 + (record<BankHeader>(app, bank).version == 4 ? 0x14 : 0xc);
}

/* A sample's frame: 4 for 16 bits mono, 8 stereo, 1 and 2 for 8 bits; 0
 * for another. */
u32 frameFormat(u32 bits, u32 channels)
{
    if (bits == 0x10 && channels == 1)
        return 4;
    if (bits == 0x10 && channels == 2)
        return 8;
    if (bits == 8 && channels == 1)
        return 1;
    if (bits == 8 && channels == 2)
        return 2;
    return 0;
}

/* A patch with more timbres in its play than the voices are: the code keeps
 * their handles in 16 words of its frame and runs over its own reader past
 * them.  No sound of the game's has that many; the game stops, saying so. */
[[noreturn]] void tooManyTimbres(u32 patch)
{
#ifdef __ANDROID__
    SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[SND] patch %x plays more than 16 timbres (port_snd_play.cpp)",
                    patch);
#else
    std::fprintf(stderr, "[SND] patch %x plays more than 16 timbres (port_snd_play.cpp)\n", patch);
#endif
    std::abort();
}

}  // namespace

/* 0x5017c0's: a timbre's settings that last the patch: its sample played once,
 * the play's pitch not counted, 0xf. */
void timbrePatchDefaults(Timbre& t)
{
    t.mode = 1;
    t.playPitch = 0;
    t.timbre6c = 0xf;
}

/* 0x5017d8's: a timbre's settings back to their defaults, its data's places
 * cleared. */
void clearTimbre(Timbre& t, Places& places)
{
    places.fill(0);
    t.lowVelocity = 0;
    t.highVelocity = 0x7f;
    t.lowKey = 0;
    t.highKey = 0x7f;
    t.voiceMask = 0xffffffff;
    t.priority = 0;
    t.rootKey = 0x3c;
    t.timbre20 = -1;
    t.segments = 1;
    t.bendRange = 0;
    t.voices = 1;
    t.pan = 0x40;
    t.panRandom = 0;
    t.volume = 0x7f;
    t.volumeRandom = 0;
    t.pitch = 0;
    t.pitchRandom = 0;
    t.volumeCurve = 0;
    t.send = 0;
    t.panCurve = 0;
    t.bendCurve = 0;
    t.envelopeStart = 0x7f;
    t.volumeLfo = 0;
    t.volumeLfoLength = 0;
    t.volumeLfoRandom = 0;
    t.pitchLfo = 0;
    t.pitchLfoLength = 0;
    t.pitchLfoRandom = 0;
    t.pitchLfoDepth = 0;
    t.spread = 1;
    t.envelope = kDefaultEnvelope;
}

/* 0x5018dc's: the data's places added to the timbre's curves, LFOs and
 * envelope (when it has one): their numbers are offsets from their data. */
void addDataPlaces(Timbre& t, const Places& places)
{
    t.volumeCurve += places[0x12];
    t.panCurve += places[0x15];
    t.bendCurve += places[0x17];
    t.volumeLfo += places[0x1d];
    t.pitchLfo += places[0x20];
    if (t.envelope != 0)
        t.envelope += places[0x19];
}

/* 0x501978's (iSNDplaytaggedtimbre): `timbre` played as `options` ask (their
 * pan, volume, bend, effect level), from the tags of its sample at `sample`,
 * its data's places, at `key` and `velocity`, `pitchOffset` added: voices
 * taken, set up from the timbre and the sample started on them.  The handle,
 * or what failed. */
int32_t playTimbre(App* app, Timbre& t, u32 sample, const PlayOptions& options,
                  const Places& places, int32_t key, int32_t velocity, int32_t pitchOffset)
{
    int32_t pan = options.pan;
    const int32_t volume = options.volume, bend = options.bend, effect = options.effectLevel;
    addDataPlaces(t, places);
    if ((volume < 0 || volume > 0x7f))
        fail(app, kTimbreError, 0x9e, {0x54e660, u32(volume)});
    if ((pan < 0 || pan > 0x7f))
        fail(app, kTimbreError, 0xa6, {0x54e694, u32(pan)});
    if ((effect < 0 || effect > 0x7f))
        fail(app, kTimbreError, 0xad, {0x54e6c4, u32(effect)});
    int32_t patchPan = t.pan;
    if (t.panRandom != 0)
        patchPan += randomWithin(app, t.panRandom);
    patchPan = patchPan > 0x7f ? 0x7f : patchPan < 0 ? 0 : patchPan;
    if ((bend < 0 || bend > 0x7f))
        fail(app, kTimbreError, 0xc3, {0x54e6f8, u32(bend)});
    // allocVoices' out-value: it writes the handle on every way that gives a voice, the only ways it is read.
    u32 handle = 0;
    const int32_t taken = allocVoices(app, t.voiceMask, t.voices, uint8_t(t.priority), handle);
    if (taken < 0)
        return taken;
    const int32_t index = taken;
    Voice& v = kVoices(app, index);
    v.spread = int8_t(t.spread);
    v.pitch = int16_t(t.pitch);
    v.pitch = int16_t(uint16_t(v.pitch) - uint16_t((u32(uint16_t(t.rootKey)) - u32(key)) * 0x64));
    if (t.playPitch != 0)
        v.pitch = int16_t(uint16_t(v.pitch) + uint16_t(pitchOffset));
    if (t.pitchRandom != 0)
        v.pitch = int16_t(uint16_t(v.pitch) + uint16_t(randomWithin(app, t.pitchRandom)));
    v.volumeCurve = t.volumeCurve;
    v.panCurve = t.panCurve;
    v.bendCurve = t.bendCurve;
    v.mode = uint8_t(t.mode);
    v.volume = int32_t(u32(volume) << 16);
    v.panAsked = int8_t(pan);
    v.volumeStep = 0;
    if (v.spread != 1)
        pan = imul(v.spread, pan - 0x40) + 0x40;
    pan = patchPan + pan - 0x40;
    pan = pan < 0 ? 0 : pan > 0x7f ? 0x7f : pan;
    if (v.panCurve != 0)
        pan = app->getMemory<int8_t>(v.panCurve + u32(pan));
    int32_t level = t.volume;
    if (t.volumeRandom != 0)
        level += randomWithin(app, t.volumeRandom);
    level = level > 0x7f ? 0x7f : level < -0x80 ? -0x80 : level;
    v.level = int8_t(idiv(imul(level, velocity), 0x7f));
    v.patchPan = int8_t(patchPan);
    v.pan = uint8_t(pan);
    v.bendRange = int16_t(uint16_t(t.bendRange) * 0x64);
    v.bend = uint8_t(bend);
    v.envelopeSegments = t.envelope;
    v.segment = 0;
    v.envelope = int32_t(u32(t.envelopeStart) << 16);
    v.segments = int8_t(t.segments);
    v.timbre20 = uint8_t(t.timbre20);
    const int32_t ticks = app->getMemory<int32_t>(v.envelopeSegments);
    v.envelopeTicks = ticks < 0 ? 0x7fffffff : ticks;
    v.envelopeStep = idiv(int32_t((wordAt(app, v.envelopeSegments + 4) << 16) - u32(v.envelope)), v.envelopeTicks);
    v.volumeLfo = t.volumeLfo;
    v.pitchLfo = t.pitchLfo;
    v.volumeLfoLength = uint8_t(t.volumeLfoLength);
    v.pitchLfoLength = uint8_t(t.pitchLfoLength);
    v.pitchLfoDepth = int16_t(t.pitchLfoDepth);
    v.volumeLfoPlace = 0;
    if (t.volumeLfoRandom != 0)
        v.volumeLfoPlace = uint8_t(nextRandom(app) % u32(t.volumeLfoLength));
    v.pitchLfoPlace = 0;
    if (t.pitchLfoRandom != 0)
        v.pitchLfoPlace = uint8_t(nextRandom(app) % u32(t.pitchLfoLength));
    refreshPitch(app, index);
    v.timbre6c = uint8_t(t.timbre6c);
    v.timbreSend = int8_t(t.send);
    v.send = int8_t(effect);
    v.bank = uint8_t(options.bank);
    v.patch = uint16_t(options.patch);
    refreshVolume(app, index);
    SamplePlay play{v.mixLevel, v.playedPitch, idiv(imul(v.send, imul(v.timbreSend, kBusLevel(app))), 0x3f01),
                    options.position, options.elevation, options.placed == 0 ? 1 : 0};
    const int32_t r = playSample(app, sample, t.mode, index, pan, play);
    if (r < 0)
    {
        freeVoice(app, index);
        return r;
    }
    return int32_t(handle);
}

/* 0x501de8's (iSNDplaytaggedpatch): `patch` played as `options` ask: its
 * timbres read from its tags, each played whose ranges hold the play's key
 * and velocity; several voices made a group, ended by the last.  The last
 * handle, or what failed (each timbre played stopped again).  A timbre before
 * any sample plays from where the code never set it: `sampleIfUnset`. */
int32_t playPatchFrom(App* app, u32 patch, const PlayOptions& options, u32 sampleIfUnset)
{
    if (patch == 0)
        return kNoSound;
    const int32_t velocity = options.velocity, key = options.key;
    if ((velocity < 0 || velocity > 0x7f))
        fail(app, kPatchError, 0x1a8, {0x54e744, u32(velocity)});
    if ((key < 0 || key > 0x7f))
        fail(app, kPatchError, 0x1b0, {0x54e778, u32(key)});
    // The timbre and its places: what clearTimbre and timbrePatchDefaults leave unset (tags 0x14, 0x16, 0x18
    // and 0x1a's numbers) no play reads.  The reader's words start as 0.
    Timbre timbre{};
    Places places{};
    std::array<u32, 16> handles;
    Tag tag = readerAt(patchTags(app, patch));
    timbrePatchDefaults(timbre);
    clearTimbre(timbre, places);
    enterAudio(app);
    const uint8_t group = nextGroup(app);
    int32_t result = kNoVoices, count = 0, pitchOffset = 0;
    u32 sample = sampleIfUnset;
    bool failed = false;
    const auto inRange = [&] {
        return velocity >= timbre.lowVelocity && velocity <= timbre.highVelocity && key >= timbre.lowKey
            && key <= timbre.highKey;
    };
    // A timbre played: its handle kept.
    const auto play = [&] {
        const int32_t r = playTimbre(app, timbre, sample, options, places, key, velocity,
                                    pitchOffset);
        result = r;
        if (result < 0)
            failed = true;
        else if (count < int32_t(handles.size()))
            handles[count] = u32(result);
        else
            tooManyTimbres(patch);
    };
    for (;;)
    {
        const bool more = readTag(app, tag);
        if (!more)
            break;
        if (tag.tag == 0xfd)
            sample = tag.place;
        else if (tag.tag == 0xfe)
        {
            if (inRange())
            {
                play();
                if (failed)
                    break;
                ++count;
            }
            clearTimbre(timbre, places);
        }
        else if (int32_t(tag.tag) < 0x26)
        {
            timbre.set(tag.tag, int32_t(tag.number));
            places[tag.tag] = tag.data;
            if (tag.tag == 0x24)
                pitchOffset = randomWithin(app, int32_t(tag.number));
        }
    }
    if (!failed && inRange())
    {
        play();
        if (!failed)
            ++count;
    }
    if (failed || count == 0)
    {
        leaveAudio(app);
        for (int32_t i = 0; i < count; ++i)
            stopSound(app, handles[i]);
        return result;
    }
    if (count == 1)
    {
        const int32_t index = voiceOfHandle(app, handles[0]);
        if (index >= 0)
        {
            kVoices(app, index).group = 0;
            kVoices(app, index).endsGroup = 0;
        }
    }
    else
    {
        // The last of them ends the group -- with none, the byte past 0.
        u32 last = 0;
        for (int32_t i = 0; i < count; ++i)
        {
            const int32_t index = voiceOfHandle(app, handles[i]);
            if (index < 0)
                continue;
            kVoices(app, index).endsGroup = 0;
            last = kVoices.address(index);
            kVoices(app, index).group = group;
        }
        record<Voice>(app, last).endsGroup = 1;
    }
    leaveAudio(app);
    return result;
}

/* playPatchFrom for the rewrites that play a patch as C++ (playByOptions,
 * port_snd_stream.cpp): with no sample held. */
int32_t playPatch(App* app, u32 patch, const PlayOptions& options)
{
    return playPatchFrom(app, patch, options, 0);
}

/* 0x5021ac's (iSNDresolvetaggedpatch): `patch`'s samples made addresses in the
 * bank at `base`, each 0xfd's tags through resolveSample; the patch marked
 * resolved.  The last one's result, -1 for none. */
int32_t resolvePatch(App* app, u32 patch, u32 base)
{
    int32_t result = -1;
    if (app->getMemory<uint16_t>(patch) != kPatchId)
        fail(app, kResolveError, 0x254, {0x54e7c4});
    if (byteAt(app, patch + 2) != 0)
        fail(app, kResolveError, 0x267, {0x54e7f4});
    if ((byteAt(app, patch + 3) & 1))
        fail(app, kResolveError, 0x26f, {0x54e82c});
    // Only the tags and the place are read: the reader's number and data are not.
    Tag tag{patchTags(app, patch), 0, 0, 0};
    while (readTag(app, tag))
        if (tag.tag == 0xfd)
        {
            const int32_t r = resolveSample(app, tag.place, base);
            result = r;
        }
    if (result >= 0)
        app->getMemory<uint8_t>(patch + 3) |= 1;
    return result;
}

/* 0x5022d0's: `patch`'s samples let go of -- eacsnd's 3D buffers among them
 * -- and the patch no longer resolved.  0. */
int32_t unresolvePatch(App* app, u32 patch)
{
    // Only the tags and the place are read: the reader's number and data are not.
    Tag tag{patchTags(app, patch), 0, 0, 0};
    while (readTag(app, tag))
        if (tag.tag == 0xfd)
            unresolveSample(app, tag.place);
    app->getMemory<uint8_t>(patch + 3) &= 0xfe;
    return 0;
}

/* 0x502330's (iSNDextracthdrinfo): what `patch`'s tags say of its sample,
 * into `info`: +0 tag 0x13, +1 0x1b (0xf), +2 bits, +3 compression, +4 the
 * rate (22050), +6 channels, +8 its length.  0. */
int32_t sampleInfo(App* app, u32 patch, u32 info)
{
    if (patch == 0)
        fail(app, kInfoError, 0x11, {0x54e8b4});
    if (app->getMemory<uint16_t>(patch) != kPatchId)
        fail(app, kInfoError, 0x17, {0x54e8e4});
    Tag tag = readerAt(patchTags(app, patch));
    app->getMemory<u32>(info + 8) = 0;
    app->getMemory<uint8_t>(info) = 0;
    app->getMemory<uint8_t>(info + 1) = 0xf;
    app->getMemory<uint8_t>(info + 2) = 0;
    app->getMemory<uint8_t>(info + 3) = 0;
    app->getMemory<uint8_t>(info + 6) = 0;
    app->getMemory<uint16_t>(info + 4) = 0x5622;
    while (readTag(app, tag))
        switch (tag.tag)
        {
        case 0x13: app->getMemory<uint8_t>(info) = uint8_t(tag.number); break;
        case 0x1b: app->getMemory<uint8_t>(info + 1) = uint8_t(tag.number); break;
        case 0x81: app->getMemory<uint8_t>(info + 2) = uint8_t(tag.number); break;
        case 0x82: app->getMemory<uint8_t>(info + 6) = uint8_t(tag.number); break;
        case 0x84: app->getMemory<uint16_t>(info + 4) = uint16_t(tag.number); break;
        case 0x83: app->getMemory<uint8_t>(info + 3) = uint8_t(tag.number); break;
        case 0x85: app->getMemory<u32>(info + 8) = tag.number; break;
        default: break;
        }
    return 0;
}

/* 0x502570's: whether bank `bank` is there to use: 0; -8 for none, -18 while
 * it is loaded. */
int32_t bankState(App* app, int32_t bank)
{
    if (bank < 0 || bank >= kBankCount || kBanks(app, bank).bank == 0)
        return kNoSound;
    return kBanks(app, bank).loading != 0 ? -18 : 0;
}

/* 0x5024a0's (iSNDbankremovepat): patch `index` of bank `bank` let go of and
 * gone from the bank.  0, -8 for none. */
int32_t removePatch(App* app, int32_t bank, int32_t index)
{
    const u32 b = kBanks(app, bank).bank;
    if (bankState(app, bank) != 0 || index < 0 || index >= int32_t(record<BankHeader>(app, b).patches))
        return kNoSound;
    const u32 patch = wordAt(app, patchSlot(app, b, index));
    if (patch == 0)
        return kNoSound;
    if (app->getMemory<uint16_t>(patch) != kPatchId)
        fail(app, kRemovePatError, 0x25, {0x54e934});
    unresolvePatch(app, patch);
    app->getMemory<u32>(patchSlot(app, b, index)) = 0;
    return 0;
}

/* 0x5025b0's (iSNDbankalloc): the first free bank handle; -9 for none. */
int32_t freeBankHandle(App* app)
{
    for (int32_t i = 0; i < kBankCount; ++i)
        if (kBanks(app, i).bank == 0)
            return i;
    fail(app, kBankAllocError, 0x10, {0x54e980});
    return kNoVoices;
}

/* 0x502620's (iSNDdownloadbank): `bank`'s patches made addresses (their
 * offsets from the bank's table) and resolved against `base`.  7, or 8 when
 * a patch was resolved (the code takes a resolved one's 8 for a failure). */
int32_t downloadBank(App* app, u32 bank, u32 base)
{
    int32_t result = 7;
    const BankHeader& header = record<BankHeader>(app, bank);
    if (header.version != 4 && header.version != 2)
        fail(app, kDownloadError, 0x1b, {0x54e9d8, header.version});
    for (int32_t i = 0; i < int32_t(header.patches); ++i)
    {
        const u32 slot = patchSlot(app, bank, i);
        const u32 offset = wordAt(app, slot);
        if (offset == 0)
            continue;
        const u32 patch = slot + offset;
        app->getMemory<u32>(slot) = patch;
        const int32_t r = resolvePatch(app, patch, base);
        if (r != 7)
            result = 8;
    }
    return result;
}

/* 0x522a80's (iSNDplatformresolve): a sample's tags at `tags` read; its place
 * in the bank at `base` made an address where tag 0x8a's data is; a 3D
 * sample's buffer made by eacsnd.  8. */
int32_t resolveSample(App* app, u32 tags, u32 base)
{
    u32 bits = 0x10, compression = 0, buffer = 0, offset = 0, samplePlace = 0, method = 0, length = 0;
    u32 rate = 0x5622, channels = 1, loopStart = 0xffffffff, loopEnd = 0xffffffff;
    u32 methodPlace = 0;
    // The format, 0 where nothing sets it.
    u32 format = 0;
    Tag tag = readerAt(tags);
    while (readTag(app, tag))
    {
        if (tag.tag == 0x88)
            offset = tag.number;
        else if (tag.tag == 0x8a)
            samplePlace = tag.data;
        else if (tag.tag == 0x93)
            buffer = tag.data;
        else if (tag.tag == 0x85)
            length = tag.number;
        else if (tag.tag == 0x81)
            bits = tag.number;
        else if (tag.tag == 0x82)
            channels = tag.number;
        else if (tag.tag == 0x84)
            rate = tag.number;
        else if (tag.tag == 0x83)
            compression = tag.number;
        else if (tag.tag == 0x86)
            loopStart = tag.number;
        else if (tag.tag == 0x87)
            loopEnd = tag.number;
        else if (tag.tag == 0x92)
        {
            method = tag.number;
            methodPlace = tag.data;
        }
        else if (tag.tag == 0xfe)
            break;
    }
    app->getMemory<u32>(samplePlace) = base + offset;
    if (method != 2)
        return 8;
    if (buffer == 0)
        fail(app, kPlatformResolveError, 0x4e, {0x551a34});
    if (compression == 7)
        format = 3;
    else if (compression == 9)
        format = 4;
    else if (compression == 0)
    {
        if (bits == 0x10)
            format = 0;
        else if (bits == 8)
            format = 2;
        else
            fail(app, kPlatformResolveError, 0x65, {0x551a90, bits});
    }
    else
        fail(app, kPlatformResolveError, 0x6d, {0x551ac4, compression});
    const u32 made = arena::sound<isnd::kDirectCreate3dBuf, &eacsnd::create3d>(
        app, channels, format, rate, length, loopStart, loopEnd, wordAt(app, samplePlace));
    app->getMemory<u32>(buffer) = made;
    if (made != 0)
        app->getMemory<uint8_t>(methodPlace) = 3;
    return 8;
}

/* 0x522d08's: a sample's tags at `tags`: its 3D buffer, if eacsnd made one,
 * let go of.  0, or eacsnd's answer.  With no such tags the code takes the
 * buffer and its place from where it never set them: 0. */
int32_t unresolveSample(App* app, u32 tags)
{
    u32 buffer = 0, method = 0, place = 0;
    Tag tag = readerAt(tags);
    while (readTag(app, tag))
    {
        if (tag.tag == 0x93)
            buffer = tag.data;
        else if (tag.tag == 0x92)
        {
            method = tag.number;
            place = tag.place;
        }
        else if (tag.tag == 0xfe)
            break;
    }
    if (method != 3)
        return 0;
    app->getMemory<uint8_t>(place) = 2;
    const u32 removed =
        arena::sound<isnd::kDirectRemoveBuf, &eacsnd::remove3d>(app, wordAt(app, buffer));
    return int32_t(removed);
}

/* 0x5000b8's (iSNDmixstart): channel `index` started on a sample: `format` its
 * bytes a frame (1, 2, 4 or 8), `compression` (0, 7 XA mono, 9 XA stereo),
 * `mode` how it plays (0 a stream, 1 once or looped, 2 in packets), and
 * `start` the rest.  Each of the channel's functions picked from the mixer's
 * tables for the format, its state set up.  0.  Past an error that came back,
 * the code takes the decoder and the resampler from where it never set them:
 * `decoderIfUnset` and `resamplerIfUnset`, and the volume functions from its stack.
 * What it calls through the tables and the slots is called as C++ where it is
 * the MMX set's (port_snd_mixer.h), as all the tables' entries are. */
int32_t startChannel(App* app, int32_t index, u32 format, u32 compression, u32 mode,
                    ChannelStart& start, u32 decoderIfUnset, u32 resamplerIfUnset)
{
    const u32 c = kChannels.address(index);
    const bool better = start.priority > 0x19;
    const Table<u32>& resamplers = better ? kBetterResamplerInits : kResamplerInits;
    u32 decoder = decoderIfUnset, resampler = resamplerIfUnset, volumes = 0;
    if (format & 4)
    {
        volumes = kVolumeInits(app, 2);
        decoder = 8;
        resampler = resamplers(app, 2);
    }
    else if (format & 8)
    {
        decoder = 0xc;
        volumes = kVolumeInits(app, 3);
        resampler = resamplers(app, 3);
    }
    else if (format & 1)
    {
        volumes = kVolumeInits(app, 0);
        decoder = 0;
        resampler = resamplers(app, 0);
    }
    else if (format & 2)
    {
        decoder = 4;
        volumes = kVolumeInits(app, 1);
        resampler = resamplers(app, 1);
    }
    else
        fail(app, kMixStartError, 0x105, {0x54e1dc});
    if (compression == 7)
    {
        if (format & 4)
            decoder = 0x10;
        else if (format & 8)
            decoder = 0x14;
        else
            fail(app, kMixStartError, 0x11d, {0x54e208});
    }
    else if (compression == 9)
    {
        if (format & 4)
            decoder = 0x18;
        else
            fail(app, kMixStartError, 0x12b, {0x54e208});
    }
    else if (compression != 0)
        fail(app, kMixStartError, 0x142, {0x54e22c});
    if (mode == 1)
    {
        if (start.loopEnd > 0)
            decoder += 1;
    }
    else if (mode == 2)
        decoder += 2;
    else if (mode == 0)
        decoder += 3;
    else
        fail(app, kMixStartError, 0x15a, {0x54e25c});
    const u32 init = kDecoderInits(app, int32_t(decoder));
    if (init == 0)
    {
        fail(app, kMixStartError, 0x178, {0x54e284});
    }
    else
        decoderSetUp(app, init,
                     DecoderStart{u32(index), c + kChannelDecoder, start.sample, u32(start.length),
                                  u32(start.loopStart), u32(start.loopEnd), c + kChannelDa8, c + kChannelDac});
    if (volumes == 0)
    {
        fail(app, kMixStartError, 0x18a, {0x54e2a8});
    }
    else
    {
        volumeSetUp(app, volumes, c + kChannelVolumes, c + kChannelDc0, c + kChannelSetVolume);
        volumeSetUp(app, volumes, c + kChannelSend, c + kChannelDe0, c + kChannelSetSend);
    }
    if (resampler == 0)
    {
        fail(app, kMixStartError, 0x197, {0x54e2d4});
    }
    else
        resamplerSetUp(app, resampler, c + kChannelResampler, c + kChannelSetStep, c + kChannelDb4,
                       c + kChannelDb8);
    if (start.step > 0x80000)
        start.step = 0x80000;
    resamplerStepSet(app, wordAt(app, c + kChannelSetStep), c + kChannelResampler, start.step);
    Channel& ch = kChannels(app, index);
    ch.left = int8_t(start.left);
    ch.right = int8_t(start.right);
    ch.leftTarget = int8_t(start.left);
    ch.rightTarget = int8_t(start.right);
    ch.sendLevel = int8_t(start.send);
    sendVolume(app, c);
    volumeLevelsSet(app, wordAt(app, c + kChannelSetVolume), c + kChannelVolumes, u32(start.left),
                    u32(start.right));
    ch.playing = 1;
    return 0;
}

/* 0x522510's (iSNDplatformplay): the sample whose tags are at `tags` played
 * on voice `index`'s channel, as `mode` (2: as a stream) and `pan` say, and
 * `play` the rest -- its position turned to the pan's in surround or 3D.  On
 * eacsnd's 3D buffer for a 3D sample, else on the mixer: startChannel's
 * result.  Past an error that came back, the sides and the frame's size are
 * what the code finds on its stack. */
int32_t playSample(App* app, u32 tags, int32_t mode, int32_t index, int32_t pan,
                  SamplePlay& play)
{
    u32 loopStart = 0xffffffff, loopEnd = 0xffffffff, priority = 0, samplePlace = 0, bufferPlace = 0;
    u32 length = 0, rate = 0x5622, channels = 1, compression = 0, method = 0, bits = 0x10, looped = 0;
    Sides s{0, 0};
    u32 frameBytes = 0;
    PlatformVoice& p = kPlatform(app, index);
    p.panSet = uint8_t(play.byPan);
    p.position = uint16_t(play.position);
    Tag tag{tags, 0, 0, 0};
    while (readTag(app, tag))
    {
        if (tag.tag == 0x8a)
            samplePlace = tag.data;
        else if (tag.tag == 0x93)
            bufferPlace = tag.data;
        else if (tag.tag == 0x85)
            length = tag.number;
        else if (tag.tag == 0x81)
            bits = tag.number;
        else if (tag.tag == 0x82)
            channels = tag.number;
        else if (tag.tag == 0x84)
            rate = tag.number;
        else if (tag.tag == 0x83)
            compression = tag.number;
        else if (tag.tag == 0x86)
            loopStart = tag.number;
        else if (tag.tag == 0x87)
        {
            loopEnd = tag.number;
            looped = 1;
        }
        else if (tag.tag == 0x91)
            priority = tag.number;
        else if (tag.tag == 0x92)
            method = tag.number;
        else if (tag.tag == 0xfe)
            break;
    }
    if (mode == 2)
    {
        loopStart = 0xffffffff;
        length = 0;
        loopEnd = 0xffffffff;
    }
    else
    {
        if (int32_t(loopStart) < -1)
            loopStart = 0xffffffff;
        if (int32_t(loopEnd) < -1)
            loopEnd = 0xffffffff;
    }
    p.rate = uint16_t(rate);
    p.bits = uint8_t(bits);
    p.channels = uint8_t(channels);
    p.compression = uint8_t(compression);
    p.id = length;
    bool mixer = true;
    // A placed voice's levels, the head model's where it renders it (port_snd_binaural.h).
    binaural::setCentered(index, false);
    if (method == 1)
    {
        if (channels != 1)
            fail(app, kPlayPlatformError, 0x7c, {0x551970});
        if (play.byPan != 0)
            play.position = u32(pan - 0x40) << 8;
        if (play.byPan == 0 && binaural::placing(app))
            s = binaural::placedSides(app, index, u32(play.volume), Sides{});
        else
        {
            s = panSurroundAt(app, play.position, u32(play.volume), p.surroundLeft, p.surroundRight);
            p.surroundLeft = int8_t(s.left);
            p.surroundRight = int8_t(s.right);
        }
        mixer = false;
    }
    else if (method == 3)
    {
        if (play.byPan != 0)
        {
            play.position = u32(pan - 0x40) << 8;
            play.elevation = 0;
        }
        const nfs::Float scaled = fp::mul(pitchScale(app, play.pitch), nfs::Float(int32_t(p.rate)));
        const int64_t frames = chopped<int64_t>(scaled);
        // The stray buffer pointer the code has there: the sample's priority (tag 0x91).
        const u32 played =
            arena::soundPlay3d(app, priority, wordAt(app, bufferPlace), u32(index), looped, u32(frames),
                               u32(play.volume), play.position, u32(play.elevation));
        if (int32_t(played) >= 0)
        {
            p.method = uint8_t(method);
            return 0;
        }
        method = 0;
    }
    else if (method != 0 && method != 2)
    {
        fail(app, kPlayPlatformError, 0xad, {0x5519ac});
        mixer = false;
    }
    if (mixer)
        s = play.byPan == 0 ? binaural::placedSides(app, index, u32(play.volume),
                                                   panAtPositive(app, play.position, u32(play.volume)))
                            : splitPan(pan, play.volume);
    if (const u32 bytes = frameFormat(bits, channels); bytes != 0)
        frameBytes = bytes;
    else
        fail(app, kPlayPlatformError, 0xbe, {0x5519e0});
    const int32_t step = stepFor(app, int32_t(rate), kMixRate(app), play.pitch);
    int32_t level = int32_t(priority) + kPriorityOffset(app);
    level = level > 0x64 ? 0x64 : level < 0 ? 0 : level;
    p.method = uint8_t(method);
    ChannelStart start{wordAt(app, samplePlace), int32_t(length), int32_t(loopStart), int32_t(loopEnd), s.left,
                       s.right, uint32_t(step), level, play.send};
    // The stray decoder and resampler the code has at the call: the sample's length and the sample.
    return startChannel(app, index, frameBytes, compression, u32(mode), start, start.length,
                        start.sample);
}

/* 0x523d94's (iSNDplatformpacketplay): channel `index` started on packets (a
 * stream's), described by `sample` (its rate, its representation), at `pan`,
 * `volume`, `pitch`, `send` and `priority`.  startChannel's result, -15 for a
 * representation it has none for, -7 for a frame. */
int32_t playPackets(App* app, int32_t index, int32_t pan, int32_t volume, int32_t pitch,
                   int32_t send, int32_t priority, u32 sample)
{
    PlatformVoice& p = kPlatform(app, index);
    p.panSet = 1;
    p.position = 0;
    p.id = 0;
    p.rate = app->getMemory<uint16_t>(sample);
    p.channels = byteAt(app, sample + 2) & 3;
    const u32 representation = app->getMemory<uint16_t>(sample + 2) & 0xfffc;
    if (representation == 0xc)
    {
        p.bits = 0x10;
        p.compression = 7;
    }
    else if (representation == 0x10)
    {
        p.bits = 0x10;
        p.compression = 9;
    }
    else if (representation == 8)
    {
        p.bits = 8;
        p.compression = 0;
    }
    else if (representation == 0)
    {
        p.bits = 0x10;
        p.compression = 0;
    }
    else
    {
        fail(app, kPacketError, 0x44, {0x551bd8});
        return -15;
    }
    const Sides s = splitPan(pan, volume);
    const u32 frameBytes = frameFormat(p.bits, p.channels);
    if (frameBytes == 0)
    {
        fail(app, kPacketError, 0x59, {0x551c18});
        return kNoMethod;
    }
    const int32_t step = stepFor(app, p.rate, kMixRate(app), pitch);
    priority += kPriorityOffset(app);
    priority = priority > 0x64 ? 0x64 : priority < 0 ? 0 : priority;
    p.method = 0;
    ChannelStart start{0, 0, -1, -1, s.left, s.right, uint32_t(step), priority, send};
    // The stray decoder and resampler the code has at the call: the priority and the frame's bytes.
    return startChannel(app, index, frameBytes, u32(int32_t(int8_t(p.compression))), 0, start,
                        u32(priority), frameBytes);
}

/* 0x523f90's (iSNDcheckplayopts): a play's options checked: key, velocity,
 * volume, bend, effect level, then the elevation of a 3D one or the pan, each
 * an error when out of range.  The last error's result, or the options' address
 * `at` with none. */
int32_t checkPlayOptions(App* app, u32 at)
{
    const PlayOptions& o = record<PlayOptions>(app, at);
    int32_t failed = int32_t(at);
    const struct
    {
        int8_t value;
        u32 line, text;
    } checks[] = {{o.key, 0xa, 0x551c74}, {o.velocity, 0xd, 0x551cac}, {o.volume, 0x10, 0x551ce8},
                  {o.bend, 0x13, 0x551d1c}, {o.effectLevel, 0x16, 0x551d54}};
    const auto check = [&](u32 line, u32 text, int32_t value) {
        failed = fail(app, kCheckError, line, {text, u32(value)}, u32(failed));
    };
    for (const auto& c : checks)
        if (c.value < 0)
            check(c.line, c.text, c.value);
    if (o.placed != 0)
    {
        if (o.elevation < -0x4000 || o.elevation > 0x3fff)
            check(0x20, 0x551dc4, o.elevation);
    }
    else if (o.pan < 0)
        check(0x1b, 0x551d90, o.pan);
    return failed;
}

/* 0x4e8bd0's: the first `count` patches of bank `bank` let go of.  0. */
int32_t removePatches(App* app, int32_t bank, int32_t count)
{
    for (int32_t i = 0; i < count; ++i)
        removePatch(app, bank, i);
    return 0;
}

/* 0x4e8c28's (SNDbankremove): bank `bank` gone (every bank for -1): its sounds
 * stopped, its patches let go of, its handle free.  0, -8 for no such bank,
 * -10 before SNDinit. */
int32_t removeBank(App* app, int32_t bank)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (bank == -1)
    {
        for (int32_t i = 0; i < kBankCount; ++i)
            removeBank(app, i);
        return 0;
    }
    if (kBanks(app, bank).loading != 0)
        fail(app, kRemoveError, 0x6f, {0x54b12c});
    if (bankState(app, bank) != 0)
        return kNoSound;
    const u32 b = kBanks(app, bank).bank;
    for (int32_t i = 0; i < kVoiceCount; ++i)
        if (int32_t(int8_t(kVoices(app, i).bank)) == bank)
            stopSound(app, u32(kVoices(app, i).handle));
    removePatches(app, bank, record<BankHeader>(app, b).patches);
    kBanks(app, bank).bank = 0;
    kBanks(app, bank).loading = 0;
    return 0;
}

/* 0x4e8c1c's: SNDbankremove of `bank` -- what SNDbankadd leaves SNDrestore to
 * call for the banks; also what the rewrites call as C++ (port_sound_*.cpp). */
int32_t removeEveryBank(App* app, int32_t bank)
{
    return removeBank(app, bank);
}

/* 0x4e8d20's (SNDbankadd): the bank at `bank` added: its handle into
 * `handle`, its patches made addresses.  downloadBank's result, -10 before
 * SNDinit. */
int32_t addBank(App* app, u32 bank, u32& handle)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (wordAt(app, bank) != kBankId)
        fail(app, kAddError, 0x5b, {0x54b1b0});
    const int32_t free = freeBankHandle(app);
    handle = u32(free);
    kBanks(app, free).bank = bank;
    kBanks(app, free).loaded = bank;
    kBankHook.set(app, 1);
    return downloadBank(app, bank, bank);
}

/* 0x4e8db0's (SNDbankheadersize): the size of bank `bank`'s header; an error
 * for no such bank, -10 before SNDinit. */
int32_t bankHeaderSize(App* app, int32_t bank)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (bankState(app, bank) != 0)
        fail(app, kHeaderSizeError, 0x47, {0x54b1f4});
    return int32_t(record<BankHeader>(app, kBanks(app, bank).bank).headerSize);
}

/* 0x4e8e20's (SNDbankheadercopy): bank `bank`'s header copied to `to`, which
 * the bank is then: its patches' addresses moved with it.  0, the header
 * size's error, -10 before SNDinit. */
int32_t copyBankHeader(App* app, u32 to, int32_t bank)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (to == 0)
        fail(app, kHeaderCopyError, 0x4c, {0x54b24c});
    const int32_t size = bankHeaderSize(app, bank);
    if (size < 0)
        return size;
    // EA's memmove (0x4ea4f0).
    ea::moveMemory(app, to, kBanks(app, bank).bank, u32(size));
    const u32 from = kBanks(app, bank).bank;
    for (int32_t i = 0; i < int32_t(record<BankHeader>(app, from).patches); ++i)
    {
        const u32 table = record<BankHeader>(app, from).version == 4 ? 0x14 : 0xc;
        const u32 p = wordAt(app, from + table + u32(i) * 4);
        if (p != 0)
            app->getMemory<u32>(to + table + u32(i) * 4) = p - from + to;
    }
    kBanks(app, bank).bank = to;
    return 0;
}

/* 0x4fb1e0's (SNDbankpatpresent): whether bank `bank` has patch `patch`: 1 or
 * 0; -8 when the bank the code checks is none -- bank 0, or 1 for a bank
 * below 0, whichever was asked -- -10 before SNDinit. */
int32_t bankHasPatch(App* app, int32_t bank, int32_t patch)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if (bankState(app, bank < 0 ? 1 : 0) != 0)
        return kNoSound;
    const u32 b = kBanks(app, bank).bank;
    if (patch < 0)
        fail(app, kPatPresentError, 0x3b, {0x54dc48, u32(patch)});
    if (patch >= int32_t(record<BankHeader>(app, b).patches))
        return 0;
    const uint8_t version = record<BankHeader>(app, b).version;
    if (version != 2 && version != 4)
        fail(app, kPatPresentError, 0x47, {0x54dc78, version});
    return wordAt(app, patchSlot(app, b, patch)) != 0 ? 1 : 0;
}

/* 0x4e73d0's (SNDmastervol): the master volume to `volume` (0..127), every
 * playing voice's set again; a voice with no pan set takes `unsetAngle`, what
 * the caller's frame leaves where the code never set the angle.  0, -10 before
 * SNDinit. */
int32_t setMasterVolumeWith(App* app, int32_t volume, u32 unsetAngle)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if ((volume < 0 || volume > 0x7f))
        fail(app, kMasterError, 0x51, {0x54ab48, u32(volume)});
    enterAudio(app);
    kMasterVolume.set(app, uint8_t(volume));
    for (int32_t i = 0; i < kVoiceCount; ++i)
    {
        const Voice& v = kVoices(app, i);
        if (v.state != 1 || v.handle < 0)
            continue;
        refreshVolume(app, i);
        voiceVolume(app, i, v.mixLevel, unsetAngle);
    }
    leaveAudio(app);
    return 0;
}

/* setMasterVolumeWith for the rewrites that call SNDmastervol as C++ (port_sound_effects.cpp):
 * their frames leave 0 for the unset angle. */
int32_t setMasterVolume(App* app, int32_t volume)
{
    return setMasterVolumeWith(app, volume, 0);
}

/* 0x4e8d20's (SNDbankadd) as the game calls it: the handle into `handle`, the bank at `bank`. */
int32_t bankAdded(App* app, u32& handle, u32 bank)
{
    return addBank(app, bank, handle);
}

}  // namespace port
}  // namespace nfs3hp
