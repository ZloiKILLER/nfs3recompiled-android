#include "port_snd.h"
#include "port_snd_voices.h"
#include "port_snd_calls.h"
#include "port_snd_mixer.h"
#include "port_snd_binaural.h"
#include "isnd_calls.h"
#include "native_ea_threads.h"
#include "native_game.h"

#include <SDL3/SDL.h>

/* EA's SND library, rewritten (port_snd.h says how): its voices -- taken,
 * freed, grouped -- their volume, pan and pitch on the mixer's channels, the
 * 100 Hz tick that moves their ramps, envelopes and LFOs, and the calls the
 * game makes on a sound by its handle.
 *
 * Each does what the game's code does to the game's memory and calls the
 * same of the game's code with the same arguments; its arithmetic is the
 * code's to the bit (imul's wrapping, idiv's quotient towards 0, the x87's
 * arithmetic through fp::).  Their locals are their own; where the game's
 * code reads one it set on no path -- the sides after an error that came
 * back -- the rewrite reads it where the code has it on the stack. */
namespace nfs3hp
{
namespace port
{

namespace
{

// The errors' sources and functions, and their texts.
constexpr Where kAllocChan{0x54e128, 0x54e138};
constexpr Where kEnter{0x54e314, 0x54e324}, kAddClient{0x54e314, 0x54e38c}, kRemoveClient{0x54e314, 0x54e3d8};
constexpr Where kVolume{0x54e5a8, 0x54e5b4}, kDetune{0x54ea0c, 0x54ea1c}, k3dPos{0x54ea64, 0x54ea74};
constexpr Where kPan{0x54eac0, 0x54eacc}, kStop{0x549b10, 0x54a060}, kAutovol{0x54b278, 0x54b288};
constexpr Where kSvol{0x54b2c0, 0x54b2cc}, kBend{0x54b2fc, 0x54b308}, kSpan{0x54b358, 0x54b364};
constexpr Where kSetdef{0x54b390, 0x54b3a0}, kPlay{0x54b3dc, 0x54b3e8};
constexpr u32 kFreeChanText = 0x54e148, kEnterText = 0x54e334, kAddClientText = 0x54e3a8;
constexpr u32 kRemoveClientText = 0x54e3f4, kVolText = 0x54e5bc, kDetuneText = 0x54ea30, k3dPosText = 0x54ea88;
constexpr u32 kPanText = 0x54ead4, kStopText = 0x54a06c, kAutovolText = 0x54b294, kSvolText = 0x54b2d4;
constexpr u32 kBendText = 0x54b318, kSpanText = 0x54b36c, kSetdefText = 0x54b3b0, kPlayText = 0x54b3f0;

constexpr Table<u32> kRandomState{0x5644e0};  // six words, the lowest last
constexpr Table<u32> kSines{0x5672ac};        // a quarter's, 0x10000 one
constexpr Table<float> kPitchSteps{0x56adec};   // 2 to the power 2^i/4096
constexpr Var<float> kStepScale{0x551af4};

int8_t sbyteAt(App* app, u32 at) { return app->getMemory<int8_t>(at); }
uint8_t byteAt(App* app, u32 at) { return app->getMemory<uint8_t>(at); }

Voice& voice(App* app, int32_t index) { return kVoices(app, index); }
PlatformVoice& platform(App* app, int32_t index) { return kPlatform(app, index); }

/* Whether voice w plays a sound of group `group`. */
bool inGroup(const Voice& w, uint8_t group) { return w.group == group && w.state == 1 && w.handle >= 0; }

}  // namespace

int32_t fail(App* app, Where where, u32 line, std::initializer_list<u32> arguments, u32 ifBusy)
{
    constexpr Table<u32> kWhere{0x552190};
    kWhere.set(app, 0, where.file);
    kWhere.set(app, 1, where.function);
    kWhere.set(app, 2, line);
    // Error as C++ (native_game.cpp's errorLeaves): the format, the first of `arguments` as every caller has it,
    // and the rest after it.  Error's hooks read nothing of what a call by address handed on.
    arena::Words more({});
    for (const u32* word = arguments.begin() + 1; word < arguments.end(); ++word)
        more.word[more.count++] = *word;
    const u32 left = ea::errorLeaves(app, ifBusy, *arguments.begin(), more);
    return int32_t(left);
}

/* 0x4e0d88's: EA's random number -- the sum of a 192-bit state with its
 * carries, the state then counted up by one. */
u32 nextRandom(App* app)
{
    uint64_t sum = uint64_t(kRandomState(app, 5)) + kRandomState(app, 4);
    kRandomState.set(app, 4, u32(sum));
    for (const int32_t i : {3, 2, 1})
    {
        sum = uint64_t(u32(sum)) + kRandomState(app, i) + (sum >> 32);
        kRandomState.set(app, i, u32(sum));
    }
    u32 n = u32(sum) + kRandomState(app, 0) + u32(sum >> 32);
    bool carry = true;
    for (const int32_t i : {5, 4, 3, 2, 1})
    {
        kRandomState.set(app, i, kRandomState(app, i) + 1);
        if (kRandomState(app, i) != 0)
        {
            carry = false;
            break;
        }
    }
    if (carry)
        ++n;
    kRandomState.set(app, 0, n);
    return n;
}

/* 0x5224e0's: a random offset of up to `range` either way (at most 0x10000,
 * none below 0). */
int32_t randomWithin(App* app, int32_t range)
{
    if (range > 0x10000)
        range = 0x10000;
    else if (range < 0)
        range = 0;
    const int32_t r = int32_t(nextRandom(app) & 0x7fff) - 0x4000;
    return imul(r, range) >> 14;
}

/* 0x52b230's: `bytes` bytes at `at`, big-endian; 1 to 3 of them signed. */
int32_t bigEndian(App* app, u32 at, int32_t bytes)
{
    u32 value = 0;
    for (u32 left = u32(bytes); left != 0; --left)
        value = (value << 8) + byteAt(app, at++);
    if (bytes == 1 && int32_t(value) > 0x7f)
        value -= 0x100;
    else if (bytes == 2 && int32_t(value) > 0x7fff)
        value -= 0x10000;
    else if (bytes == 3 && int32_t(value) > 0x7fffff)
        value -= 0x1000000;
    return int32_t(value);
}

/* 0x5229d0's: the next of a patch's tags, read on from `t.place`: its tag,
 * and for a tag with data its first up to 4 bytes as a number and where they
 * are.  0xfc pads; 0xff ends (false); 0xfd and 0xfe have no data.  A length
 * of 0xff is followed by a 4-byte one. */
bool readTag(App* app, Tag& t)
{
    while (byteAt(app, t.place) == 0xfc)
        ++t.place;
    t.tag = byteAt(app, t.place);
    if (t.tag == 0xff)
        return false;
    ++t.place;
    if (t.tag == 0xfd || t.tag == 0xfe)
        return true;
    u32 length = byteAt(app, t.place);
    if (length == 0xff)
    {
        length = u32(bigEndian(app, t.place + 1, 4));
        t.place += 4;
    }
    ++t.place;
    if (int32_t(length) >= 0 && int32_t(length) <= 4)
    {
        t.number = u32(bigEndian(app, t.place, int32_t(length)));
        t.data = t.place;
    }
    t.place += length;
    return true;
}

/* 0x5222f0's: `volume` panned by `pan` (0..127, 0x40 the middle), the far
 * side scaled down. */
Sides splitPan(int32_t pan, int32_t volume)
{
    Sides s{volume, volume};
    if (pan < 0x40)
        s.right = imul(pan, volume) >> 6;
    else if (pan > 0x40)
        s.left = imul(0x7f - pan, volume) >> 6;
    return s;
}

/* 0x52b1c0's: `volume` at `angle` (0x10000 a turn): the volume times 1 - sin
 * and 1 + sin, from the quarter's table, each at most 0x7f. */
Sides panAt(App* app, u32 angle, u32 volume)
{
    const u32 a = u32(int32_t(angle) >> 6);
    const u32 negative = (a & 0x200) ? 0xffffffff : 0;
    const u32 mirrored = (a & 0x100) ? 0xffffffff : 0;
    const u32 index = ((a ^ mirrored) & 0xff) - mirrored;
    const u32 sine = (kSines(app, int32_t(index)) ^ negative) - negative;
    const u32 left = (u32(0x10000) - sine) * volume >> 16;
    const u32 right = volume * (sine + 0x10000) >> 16;
    return {int32_t(left) > 0x7f ? 0x7f : int32_t(left), int32_t(right) > 0x7f ? 0x7f : int32_t(right)};
}

/* 0x5224b0's: panAt, both sides made positive. */
Sides panAtPositive(App* app, u32 angle, u32 volume)
{
    Sides s = panAt(app, angle, volume);
    if (s.left < 0)
        s.left = negated(s.left);
    if (s.right < 0)
        s.right = negated(s.right);
    return s;
}

/* 0x522320's: panAt for a voice played in Dolby surround, from the
 * surround's two levels it had: the side turned around that puts the sound
 * behind (a level below 0 is a side turned around). */
Sides panSurroundAt(App* app, u32 angle, u32 volume, int32_t front, int32_t back)
{
    Sides s = panAt(app, angle, volume);
    int32_t quadrant;
    if (front >= 0 && back >= 0)
        quadrant = back <= front ? 1 : 2;
    else if (front < 0 && back < 0)
        quadrant = back <= front ? 2 : 1;
    else
    {
        const int32_t f = front <= 0 ? negated(front) : front, b = back <= 0 ? negated(back) : back;
        quadrant = f <= b ? 3 : 4;
    }
    int32_t side = 0;
    if (!(int32_t(angle) < 0x4000 || int32_t(angle) >= 0xc000))
    {
        const int32_t louder = s.left >= s.right ? 4 : 3;
        if (quadrant <= 2)
            side = louder == 3 && quadrant == 2 ? 1 : 2;
    }
    else
    {
        const int32_t louder = s.left >= s.right ? 1 : 2;
        if (quadrant >= 3)
            side = louder == 2 && quadrant == 3 ? 1 : 2;
    }
    if (front < 0)
        s.left = negated(s.left);
    if (back < 0)
        s.right = negated(s.right);
    if (side == 1)
        s.left = negated(s.left);
    else if (side == 2)
        s.right = negated(s.right);
    return s;
}

/* 0x4ffc9c's: the voice a handle is on (its low five bits), or -8 when that
 * voice is free or holds another sound. */
int32_t voiceOfHandle(App* app, u32 handle)
{
    const int32_t index = int32_t(handle & 0x1f);
    if (int32_t(handle) >= 0 && index < kVoiceCount && voice(app, index).state != 0
        && handle == u32(voice(app, index).handle))
        return index;
    return kNoSound;
}

/* 0x4ff840's: whether voice `index` is among the first `count` allocVoices
 * picked. */
bool isPicked(App* app, int32_t index, int32_t count)
{
    bool picked = false;
    for (int32_t i = 0; i < count; ++i)
        if (kPicked(app, i) == index)
            picked = true;
    return picked;
}

/* 0x4ffb64's (iSNDfreechan): voice `index` freed, the tick it was freed at
 * kept.  A voice of a group ends the group's sound only when it is the last
 * of it playing, or the one marked to end it is ending already.  The ticks,
 * or the marked voice's offset, as the code leaves them. */
int32_t freeVoice(App* app, int32_t index)
{
    Voice& v = voice(app, index);
    const uint8_t group = v.group;
    if (group != 0)
    {
        int32_t count = 0, last = -1;
        for (int32_t i = 0; i < kVoiceCount; ++i)
        {
            const Voice& w = voice(app, i);
            if (w.group == group && w.handle >= 0 && w.state != 0)
            {
                ++count;
                if (w.endsGroup != 0)
                    last = i;
            }
        }
        if (count != 1)
        {
            // With none marked, the code looks a voice before the first.
            Voice& marked = voice(app, last);
            if (marked.state == 2 && index != last && count == 2)
            {
                v.state = 0;
                v.tick = kTicks(app);
                marked.state = 0;
                marked.tick = kTicks(app);
                return last * int32_t(sizeof(Voice));
            }
            if (marked.state == 1 && index == last)
            {
                marked.state = 2;
                return last * int32_t(sizeof(Voice));
            }
        }
    }
    else if (v.state == 0)
        fail(app, kAllocChan, 0x12a, {kFreeChanText, u32(index)});
    v.state = 0;
    v.tick = kTicks(app);
    return int32_t(kTicks(app));
}

/* 0x4ff86c's (iSNDallocchan): `count` voices of `mask` at `priority`: free
 * ones first, the longest free, then playing ones of the lowest priority
 * below 0x66, the oldest first -- their sounds stopped.  The handle -- new
 * high bits with the first voice -- into `handle` and onto the first voice;
 * the others marked as led by it.  The first voice, or -9. */
int32_t allocVoices(App* app, uint32_t mask, int32_t count, uint8_t priority, u32& handle)
{
    for (int32_t i = 0; i < count; ++i)
        kPicked.set(app, i, -1);
    kHandleSerial.set(app, int32_t(u32(kHandleSerial(app)) + 0x20));
    if (kHandleSerial(app) < 0)
        kHandleSerial.set(app, 0);
    const int32_t used = kVoicesUsed(app);
    int32_t found = 0;
    for (int32_t k = 0; k < count; ++k)
    {
        int32_t best = -1;
        uint32_t bestTime = 0xffffffff;
        for (int32_t i = 0; i < used; ++i)
        {
            const Voice& w = voice(app, i);
            if (!(mask & (1u << (i & 31))) || w.state != 0 || isPicked(app, i, found) || bestTime <= w.tick)
                continue;
            bestTime = w.tick;
            best = i;
        }
        if (best >= 0)
            kPicked.set(app, found++, int8_t(best));
    }
    for (int32_t k = found; k < count; ++k)
    {
        uint32_t lowest = 0x66, bestTime = 0xffffffff;
        int32_t best = -1;
        for (int32_t i = 0; i < used; ++i)
        {
            const Voice& w = voice(app, i);
            if (!(mask & (1u << (i & 31))) || isPicked(app, i, found))
                continue;
            if (int32_t(w.priority) < int32_t(lowest))
            {
                lowest = w.priority;
                bestTime = w.tick;
                best = i;
            }
            else if (w.priority == lowest && w.tick < bestTime)
            {
                bestTime = w.tick;
                best = i;
            }
        }
        if (best >= 0)
        {
            kPicked.set(app, found++, int8_t(best));
            if (found >= count)
                break;
        }
    }
    if (found != count)
        return kNoVoices;
    const int32_t first = kPicked(app, 0);
    handle = u32(kHandleSerial(app)) | u32(first);
    for (int32_t j = 0; j < found; ++j)
    {
        Voice& w = voice(app, kPicked(app, j));
        if (w.state == 1)
        {
            const u32 playing = u32(w.handle >= 0 ? w.handle : voice(app, w.leader).handle);
            stopSound(app, playing);
            const int32_t ended = soundStatus(app, playing);
            if (ended != 1)
            {
                for (int32_t b = j - 1; b >= 0; --b)
                    voice(app, kPicked(app, b)).state = 0;
                return kNoVoices;
            }
        }
        w.state = 1;
        w.tick = kTicks(app);
        w.priority = priority;
    }
    Voice& leader = voice(app, first);
    leader.handle = int32_t(handle);
    for (int32_t e = 1; e < found; ++e)
    {
        // Past the fourth, on into the patch's number, as the code has it.
        app->getMemory<uint8_t>(kVoices.address(kPicked(app, 0)) + 3 + u32(e)) = uint8_t(kPicked(app, e));
        Voice& w = voice(app, kPicked(app, e));
        w.handle = -1;
        w.leader = kPicked(app, 0);
    }
    return first;
}

/* 0x500e20's (iSNDenteraudio): into the library's lock -- an error first when
 * a DirectDraw surface is locked, outside the tick. */
void enterAudio(App* app)
{
    if (ea::surfaceIsLocked(app) && kInTick(app) == 0)
    {
        fail(app, kEnter, 0x114, {kEnterText}, 1);
    }
    lockEnter(app, kLock(app));
    kEntered.set(app, uint8_t(kEntered(app) + 1));
}

/* 0x500e7c's (iSNDleaveaudio): out of the library's lock. */
void leaveAudio(App* app)
{
    kEntered.set(app, uint8_t(kEntered(app) - 1));
    lockLeave(app, kLock(app));
}

/* 0x500e94's (iSNDserveradd100hzclient): `client` among the tick's clients;
 * its place. */
int32_t addTickClient(App* app, u32 client)
{
    if (kClientCount(app) >= 6)
        fail(app, kAddClient, 0x149, {kAddClientText});
    const int32_t n = kClientCount(app);
    kClients.set(app, n, client);
    kClientCount.set(app, int8_t(kClientCount(app) + 1));
    return n;
}

/* 0x500ef0's (iSNDserverremove100hzclient): `client` no longer a client, those
 * after it moved down; an error when it was none. */
int32_t removeTickClient(App* app, u32 client)
{
    for (int32_t i = 0; i < kClientCount(app); ++i)
        if (kClients(app, i) == client)
        {
            kClientCount.set(app, int8_t(kClientCount(app) - 1));
            for (; i < kClientCount(app); ++i)
                kClients.set(app, i, kClients(app, i + 1));
            return i;
        }
    return fail(app, kRemoveClient, 0x165, {kRemoveClientText}, client);
}

/* 0x500654's: channel `c`'s effect send: the mean of its two targets times
 * its send level, to its send's volume function.  That one's result, or 0
 * with no send. */
int32_t sendVolume(App* app, u32 c)
{
    Channel& ch = record<Channel>(app, c);
    if (ch.sendLevel == 0)
    {
        ch.send = 0;
        return 0;
    }
    ch.send = int8_t((ch.leftTarget + ch.rightTarget) >> 1);
    ch.send = int8_t(imul(ch.sendLevel, ch.send) >> 7);
    const u32 level = u32(int32_t(ch.send));
    // The send's levels setter (port_snd_mixer.h), its result: what it gives back.
    return volumeLevelsSet(app, app->getMemory<u32>(c + kChannelSetSend), c + kChannelSend, level, level);
}

/* 0x5006a4's: channel `index`'s volume to `left` and `right`, ramped there a
 * step a frame; and its send.  0. */
int32_t channelVolume(App* app, int32_t index, int32_t left, int32_t right)
{
    Channel& ch = kChannels(app, index);
    ch.leftTarget = int8_t(left);
    ch.rightTarget = int8_t(right);
    ch.leftWay = ch.left < left ? 1 : -1;
    ch.rightWay = ch.right < right ? 1 : -1;
    sendVolume(app, kChannels.address(index));
    return 0;
}

/* 0x52b500's: channel `index`'s send level, and its send set. */
int32_t channelSendLevel(App* app, int32_t index, uint8_t level)
{
    kChannels(app, index).sendLevel = int8_t(level);
    return sendVolume(app, kChannels.address(index));
}

/* 0x523310's: voice `index`'s send level, but for a 3D voice.  0. */
int32_t voiceSendLevel(App* app, int32_t index, int32_t level)
{
    if (platform(app, index).method != 3)
        channelSendLevel(app, index, uint8_t(level));
    return 0;
}

/* 0x5014a0's: what voice `index` plays at -- its volume times the voice's,
 * the envelope's and the master's, through its LFO and its volume curve,
 * kept in the voice's mixLevel. */
void refreshVolume(App* app, int32_t index)
{
    Voice& v = voice(app, index);
    int32_t a = imul(int16_t(uint32_t(v.volume) >> 16), v.level);
    a = imul(a, int16_t(uint32_t(v.envelope) >> 16));
    a = imul(int8_t(kMasterVolume(app)), a);
    v.mixLevel = int8_t(idiv(a, 0x1f417f));
    if (v.volumeLfo != 0)
        v.mixLevel = int8_t(idiv(imul(sbyteAt(app, v.volumeLfo + v.volumeLfoPlace), v.mixLevel), 0x7f));
    if (v.volumeCurve != 0)
    {
        const u32 i = u32(int32_t(v.mixLevel));
        v.mixLevel = int8_t(byteAt(app, v.volumeCurve + i));
    }
}

/* 0x501540's (iSNDvol): voice `index` to `volume` on its channel, panned as it
 * is (in surround or not); eacsnd's for a 3D voice.  A Dolby voice with no
 * pan set takes the angle the code never set: `unsetAngle`, what its caller
 * left there. */
int32_t voiceVolume(App* app, int32_t index, int32_t volume, u32 unsetAngle)
{
    PlatformVoice& p = platform(app, index);
    Sides s;
    if (p.method == 3)
    {
        const u32 answer =
            arena::sound<isnd::kDirectVol, &eacsnd::volume>(app, u32(index), u32(volume));
        return int32_t(answer);
    }
    // A placed voice's levels, the head model's where it renders it (port_snd_binaural.h).
    binaural::setCentered(index, false);
    if (p.method == 0 || p.method == 2)
        s = p.panSet != 0 ? splitPan(int8_t(voice(app, index).pan), volume)
                          : binaural::placedSides(app, index, u32(volume), panAtPositive(app, p.position, u32(volume)));
    else if (p.method == 1 && p.panSet == 0 && binaural::placing(app))
        s = binaural::placedSides(app, index, u32(volume), Sides{});
    else if (p.method == 1)
    {
        const u32 angle = p.panSet != 0 ? u32(int8_t(voice(app, index).pan) - 0x40) << 8 : unsetAngle;
        s = panSurroundAt(app, angle, u32(volume), p.surroundLeft, p.surroundRight);
        p.surroundLeft = int8_t(s.left);
        p.surroundRight = int8_t(s.right);
    }
    else
    {
        fail(app, kVolume, 0x30, {kVolText});
        s = Sides{};  // the sides an error left unset: 0
    }
    return channelVolume(app, index, s.left, s.right);
}

/* 0x502cb0's: voice `index`'s pitch with its bend (through its curve) and its
 * LFO.  The voice's address, as the code leaves it. */
u32 refreshPitch(App* app, int32_t index)
{
    Voice& v = voice(app, index);
    int32_t pitch = v.pitch;
    if (v.bendRange != 0)
    {
        const int32_t e = v.bendCurve != 0 ? sbyteAt(app, v.bendCurve + v.bend) : int32_t(v.bend);
        pitch += imul(e - 0x40, v.bendRange) >> 6;
    }
    if (v.pitchLfo != 0)
        pitch += imul(sbyteAt(app, v.pitchLfo + v.pitchLfoPlace) - 0x40, v.pitchLfoDepth) >> 6;
    v.playedPitch = int16_t(pitch);
    return kVoices.address(index);
}

/* 0x522e90's: 2 to the power cents/4096, as a float of the x87's: the table
 * holds it for each bit. */
nfs::Float pitchScale(App* app, int32_t cents)
{
    float f = 1.0f;
    const bool down = cents <= 0;
    const int32_t n = down ? imul(cents, -1) : cents;
    u32 bit = 1;
    for (int32_t k = 0; int32_t(bit) <= n; ++k, bit += bit)
        if (bit & u32(n))
        {
            const nfs::Float t = nfs::Float(kPitchSteps(app, k));
            f = float(down ? fp::div(nfs::Float(f), t) : fp::mul(nfs::Float(f), t));
        }
    return nfs::Float(f);
}

/* 0x522f10's: the mixer's step for a sample of `rate` at `pitch`, the mixer
 * at `mixRate`: rate * 2^(pitch/4096) / mix rate * [0x551af4], towards 0. */
int32_t stepFor(App* app, int32_t rate, int32_t mixRate, int32_t pitch)
{
    nfs::Float f = pitchScale(app, pitch);
    f = fp::mul(f, nfs::Float(rate));
    f = fp::div(f, nfs::Float(mixRate));
    f = fp::mul(f, nfs::Float(kStepScale(app)));
    return chopped<int32_t>(f);
}

/* 0x522f50's: channel `index`'s step (at most 0x80000), through its
 * resampler's function.  That one's result. */
int32_t channelStep(App* app, int32_t index, uint32_t step)
{
    const u32 c = kChannels.address(index);
    if (step > 0x80000)
        step = 0x80000;
    // The resampler's step setter (port_snd_mixer.h): what it gives back.
    return resamplerStepSet(app, app->getMemory<u32>(c + kChannelSetStep), c + kChannelResampler, step);
}

/* 0x502d30's (iSNDplatformdetune): voice `index` to `pitch`: its channel's
 * step, or eacsnd's rate for a 3D voice.  0, or -7 for no such method. */
int32_t detuneVoice(App* app, int32_t index, int32_t pitch)
{
    const PlatformVoice& p = platform(app, index);
    if (p.method <= 2)
    {
        const int32_t step = stepFor(app, p.rate, kMixRate(app), pitch);
        channelStep(app, index, uint32_t(step));
        return 0;
    }
    if (p.method == 3)
    {
        const nfs::Float f = fp::mul(pitchScale(app, pitch), nfs::Float(int32_t(p.rate)));
        const u32 rate = u32(chopped<int32_t>(f));
        const u32 answer = arena::sound<isnd::kDirectRate, &eacsnd::rate>(app, u32(index), rate);
        return int32_t(answer);
    }
    fail(app, kDetune, 0x22, {kDetuneText});
    return kNoMethod;
}

/* 0x502df0's (iSNDplatform3dpos): voice `index` to `position` (its low half
 * kept) and `elevation`: its channel's volumes panned by it (in surround or
 * not), or eacsnd's.  That one's result. */
int32_t placeVoice(App* app, int32_t index, uint32_t position, int32_t elevation)
{
    PlatformVoice& p = platform(app, index);
    p.panSet = 0;
    p.position = uint16_t(position);
    const u32 volume = u32(int32_t(voice(app, index).mixLevel));
    Sides s;
    if (p.method == 3)
    {
        const u32 answer =
            arena::sound<isnd::kDirectPos3d, &eacsnd::position>(app, u32(index), position, u32(elevation));
        return int32_t(answer);
    }
    // Placed: the head model's levels where it renders the voice (port_snd_binaural.h).
    binaural::setCentered(index, false);
    if ((p.method == 0 || p.method == 1 || p.method == 2) && binaural::placing(app))
        s = binaural::placedSides(app, index, volume, Sides{});
    else if (p.method == 1)
    {
        s = panSurroundAt(app, position, volume, p.surroundLeft, p.surroundRight);
        p.surroundLeft = int8_t(s.left);
        p.surroundRight = int8_t(s.right);
    }
    else if (p.method == 0 || p.method == 2)
        s = panAtPositive(app, position, volume);
    else
    {
        fail(app, k3dPos, 0x29, {k3dPosText});
        s = Sides{};  // the sides an error left unset: 0
    }
    return channelVolume(app, index, s.left, s.right);
}

/* 0x502ef0's (iSNDpan): voice `index` to `pan` (0..127): its channel's
 * volumes split by it (in surround or not), or eacsnd's for a 3D voice.  That
 * one's result. */
int32_t panVoice(App* app, int32_t index, int32_t pan)
{
    PlatformVoice& p = platform(app, index);
    p.panSet = 1;
    binaural::setCentered(index, false);
    const u32 volume = u32(int32_t(voice(app, index).mixLevel));
    Sides s;
    if (p.method == 0 || p.method == 2)
        s = splitPan(pan, int32_t(volume));
    else
    {
        const u32 angle = u32(pan - 0x40) << 8;
        if (p.method == 3)
        {
            const u32 answer =
                arena::sound<isnd::kDirectPos3d, &eacsnd::position>(app, u32(index), angle, 0u);
            return int32_t(answer);
        }
        if (p.method == 1)
        {
            s = panSurroundAt(app, angle, volume, p.surroundLeft, p.surroundRight);
            p.surroundLeft = int8_t(s.left);
            p.surroundRight = int8_t(s.right);
        }
        else
        {
            fail(app, kPan, 0x2e, {kPanText});
            s = Sides{};  // the sides an error left unset: 0
        }
    }
    return channelVolume(app, index, s.left, s.right);
}

/* 0x500604's (iSNDmixstop): channel `index` silenced at once -- its volume to
 * 0 and ramped there over a block -- freed, and the voice freed (what the
 * mixer calls when a channel ends).  0. */
int32_t silenceChannel(App* app, int32_t index)
{
    const u32 c = kChannels.address(index);
    channelVolume(app, index, 0, 0);
    rampChannel(app, c, 0x100u);
    kChannels(app, index).playing = 0;
    freeVoice(app, index);
    return 0;
}

/* 0x4e25c0's (iSNDstop): voice `index` stopped, on its channel or eacsnd's.
 * That one's result, or -7 for no such method. */
int32_t stopVoice(App* app, int32_t index)
{
    const uint8_t method = platform(app, index).method;
    if (method <= 2)
        return silenceChannel(app, index);
    if (method == 3)
    {
        const u32 answer = arena::sound<isnd::kDirectStopBuf, &eacsnd::stopBuffer>(app, u32(index));
        return int32_t(answer);
    }
    fail(app, kStop, 0x3a3, {kStopText});
    return kNoMethod;
}

/* 0x500c80's: the library's 100 Hz tick -- its clients (the streams), then
 * each playing voice's LFOs, volume ramp and envelope moved on, its pitch
 * and volume set again where they changed; a voice whose volume or envelope
 * ran out stopped.  The code keeps the volume it moved to, the ramp's target
 * or a segment's ticks in a register, where iSNDvol finds the angle of a Dolby voice
 * with no pan: so does the rewrite (`unsetAngle`). */
void tickSoundFrom(App* app)
{
    kInTick.set(app, uint8_t(kInTick(app) + 1));
    kTicks.set(app, kTicks(app) + 1);
    u32 unsetAngle = 0;
    for (int32_t index = 0; index < kVoiceCount; ++index)
    {
        Voice& v = voice(app, index);
        if (v.state != 1 || v.handle < 0)
            continue;
        if (v.pitchLfo != 0)
        {
            if (++v.pitchLfoPlace >= v.pitchLfoLength)
                v.pitchLfoPlace = 0;
            refreshPitch(app, index);
            detuneVoice(app, index, v.playedPitch);
        }
        bool changed = false;
        if (v.volumeLfo != 0)
        {
            changed = true;
            if (++v.volumeLfoPlace >= v.volumeLfoLength)
                v.volumeLfoPlace = 0;
        }
        bool stop = false;
        if (v.volumeStep != 0)
        {
            const int32_t value = int32_t(u32(v.volume) + u32(v.volumeStep));
            changed = true;
            v.volume = value;
            unsetAngle = u32(v.volumeStep < 0 ? v.volumeTarget : value);
            if (v.volumeStep < 0 ? value <= v.volumeTarget : value >= v.volumeTarget)
            {
                v.volumeStep = 0;
                v.volume = v.volumeTarget;
            }
            stop = v.volume < 0;
        }
        if (!stop)
        {
            if (v.envelopeStep != 0)
            {
                v.envelope = int32_t(u32(v.envelope) + u32(v.envelopeStep));
                changed = true;
            }
            if (v.envelopeTicks == 0)
            {
                if (++v.segment >= v.segments)
                    stop = true;
                else
                {
                    const u32 segment = v.envelopeSegments + u32(int32_t(v.segment)) * 8;
                    const int32_t ticks = app->getMemory<int32_t>(segment);
                    v.envelopeTicks = ticks < 0 ? 0x7fffffff : ticks;
                    unsetAngle = u32(v.envelopeTicks);
                    v.envelopeStep = idiv(int32_t((app->getMemory<u32>(segment + 4) << 16) - u32(v.envelope)),
                                          v.envelopeTicks);
                }
            }
            if (!stop)
            {
                v.envelopeTicks = int32_t(u32(v.envelopeTicks) - 1);
                if (changed)
                {
                    refreshVolume(app, index);
                    if (v.handle >= 0)
                    {
                        voiceVolume(app, index, v.mixLevel, unsetAngle);
                    }
                }
                continue;
            }
        }
        stopSound(app, u32(v.handle));
    }
    kInTick.set(app, uint8_t(kInTick(app) - 1));
}

/* 0x4e9670's (SNDstop): the sound of `handle` stopped -- its voice, or every
 * voice of its group.  0, -8 for no such sound, -10 before SNDinit. */
int32_t stopSound(App* app, u32 handle)
{
    if (kInited(app) == 0)
        return kNotStarted;
    enterAudio(app);
    const int32_t index = voiceOfHandle(app, handle);
    int32_t result = 0;
    if (index < 0)
        result = kNoSound;
    else if (const uint8_t group = voice(app, index).group; group == 0)
    {
        stopVoice(app, index);
    }
    else
        for (int32_t j = 0; j < kVoiceCount; ++j)
            if (inGroup(voice(app, j), group))
                stopVoice(app, j);
    leaveAudio(app);
    return result;
}

/* 0x4e8fd0's (SNDstatus): 0 while the sound of `handle` plays, 1 when it no
 * longer does, -10 before SNDinit. */
int32_t soundStatus(App* app, u32 handle)
{
    if (kInited(app) == 0)
        return kNotStarted;
    enterAudio(app);
    const int32_t index = voiceOfHandle(app, handle);
    leaveAudio(app);
    return index < 0 ? 1 : 0;
}

/* 0x4e9010's (SNDstopall): every voice's sound stopped.  The last one's
 * answer. */
int32_t stopAllSounds(App* app)
{
    int32_t r = 0;
    for (int32_t i = 0; i < kVoiceCount; ++i)
        r = stopSound(app, u32(voice(app, i).handle));
    return r;
}

/* 0x4e9420's (SNDautovol): the sound of `handle` (its group's voices) to
 * `target` over `ticks` (at least 1).  0, -8 for no such sound, -10 before
 * SNDinit. */
int32_t fadeSound(App* app, u32 handle, int32_t ticks, int32_t target)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if ((target > 0x7f || target < -1))
        fail(app, kAutovol, 0x40, {kAutovolText, u32(target)});
    enterAudio(app);
    const int32_t index = voiceOfHandle(app, handle);
    if (index >= 0)
    {
        const Voice& v = voice(app, index);
        if (ticks <= 0)
            ticks = 1;
        const int32_t to = int32_t(u32(target) << 16);
        for (int32_t j = 0; j < kVoiceCount; ++j)
        {
            Voice& w = voice(app, j);
            if (v.group == 0 ? &w != &v : !inGroup(w, v.group))
                continue;
            w.volumeTarget = to;
            w.volumeStep = idiv(int32_t(u32(to) - u32(w.volume)), ticks);
        }
    }
    leaveAudio(app);
    return index < 0 ? kNoSound : 0;
}

/* 0x4e9540's: the sound of `handle` (its group's voices) to `volume` at once,
 * in the library's lock.  0, -8 for no such sound. */
int32_t volumeNow(App* app, u32 handle, int32_t volume)
{
    const int32_t index = voiceOfHandle(app, handle);
    if (index < 0)
        return kNoSound;
    const Voice& v = voice(app, index);
    const int32_t to = int32_t(u32(volume) << 16);
    if (to == v.volume)
        return 0;
    for (int32_t j = 0; j < kVoiceCount; ++j)
    {
        Voice& w = voice(app, j);
        if (v.group == 0 ? &w != &v : !inGroup(w, v.group))
            continue;
        w.volume = to;
        w.volumeStep = 0;
        refreshVolume(app, j);
        voiceVolume(app, j, w.mixLevel, 0);
    }
    return 0;
}

/* 0x4e95fc's (SNDvol): volumeNow, the volume checked (0..127); also what the
 * rewrites call as C++ (port_sound_*.cpp, port_snd_stream.cpp). */
int32_t setVolume(App* app, u32 handle, int32_t volume)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if ((volume > 0x7f || volume < 0))
        fail(app, kSvol, 0x7b, {kSvolText, u32(volume)});
    enterAudio(app);
    const int32_t r = volumeNow(app, handle, volume);
    leaveAudio(app);
    return r;
}

/* 0x4e9710's: the sound of `handle` (its group's voices) to `bend`, where the
 * bend moves its pitch.  0, -8 for no such sound. */
int32_t bendNow(App* app, u32 handle, int32_t bend)
{
    const int32_t index = voiceOfHandle(app, handle);
    if (index < 0)
        return kNoSound;
    const Voice& v = voice(app, index);
    for (int32_t j = 0; j < kVoiceCount; ++j)
    {
        Voice& w = voice(app, j);
        if (v.group == 0 ? &w != &v : !inGroup(w, v.group))
            continue;
        if (u32(w.bend) == u32(bend) || w.bendRange == 0)
            continue;
        w.bend = uint8_t(bend);
        refreshPitch(app, j);
        detuneVoice(app, j, w.playedPitch);
    }
    return 0;
}

/* SNDpitchbend as C++ (port_sound_player.cpp): the words its error text reads 0. */
int32_t setBend(App* app, u32 handle, int32_t bend)
{
    return setBendFrom(app, handle, bend, 0, 0, 0);
}

/* 0x4e97e4's (SNDpitchbend): bendNow, the bend checked (0..127) -- its error
 * text's %i reading the three words the code pushes around the call (the
 * game's caller's), which lie past Error's words, the format's the first: they
 * go to Error after it. */
int32_t setBendFrom(App* app, u32 handle, int32_t bend, u32 textFirst, u32 textSecond,
                    u32 textThird)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if ((bend < 0 || bend > 0x7f))
        fail(app, kBend, 0x78, {kBendText, textFirst, textSecond, textThird});
    enterAudio(app);
    const int32_t r = bendNow(app, handle, bend);
    leaveAudio(app);
    return r;
}

/* 0x4e9850's (SNDpos3d): the sound of `handle` (its group's voices) to 3D
 * `position` (its low half), `elevation` (kept to -0x4000..0x3fff).  0, -8 for
 * no such sound, -10 before SNDinit. */
int32_t placeSound(App* app, u32 handle, u32 position, int32_t elevation)
{
    if (kInited(app) == 0)
        return kNotStarted;
    position &= 0xffff;
    if (elevation > 0x3fff)
        elevation = 0x3fff;
    else if (elevation < -0x4000)
        elevation = -0x4000;
    enterAudio(app);
    const int32_t index = voiceOfHandle(app, handle);
    if (index >= 0)
    {
        const Voice& v = voice(app, index);
        for (int32_t j = 0; j < kVoiceCount; ++j)
        {
            const Voice& w = voice(app, j);
            if (v.group == 0 ? &w != &v : !inGroup(w, v.group))
                continue;
            placeVoice(app, j, position, elevation);
        }
    }
    leaveAudio(app);
    return index < 0 ? kNoSound : 0;
}

/* 0x4e9950's (SNDpan): the sound of `handle` (its group's voices) to `pan`
 * (0..127): spread about the middle by each voice's spread, moved by its
 * patch's pan, through its pan curve.  0, -8 for no such sound, -10 before
 * SNDinit. */
int32_t panSound(App* app, u32 handle, int32_t pan)
{
    if (kInited(app) == 0)
        return kNotStarted;
    if ((pan > 0x7f || pan < 0))
        fail(app, kSpan, 0x47, {kSpanText, u32(pan)});
    enterAudio(app);
    const int32_t index = voiceOfHandle(app, handle);
    if (index >= 0 && voice(app, index).panAsked != pan)
    {
        Voice& v = voice(app, index);
        v.panAsked = int8_t(pan);
        for (int32_t j = 0; j < kVoiceCount; ++j)
        {
            Voice& w = voice(app, j);
            if (v.group == 0 ? &w != &v : !inGroup(w, v.group))
                continue;
            int32_t p = w.spread != 1 ? imul(w.spread, pan - 0x40) + 0x40 : pan;
            p += w.patchPan - 0x40;
            p = p > 0x7f ? 0x7f : p < 0 ? 0 : p;
            if (w.panCurve != 0)
                p = sbyteAt(app, w.panCurve + u32(p));
            w.pan = uint8_t(p);
            panVoice(app, j, p);
        }
    }
    leaveAudio(app);
    return index < 0 ? kNoSound : 0;
}

/* 0x4e9b20's (SNDplaysetdef): a play's options to their defaults. */
void playDefaults(PlayOptions& o)
{
    o.patch = -1;
    o.bank = -1;
    o.key = 0x3c;
    o.velocity = 0x7f;
    o.pan = 0x40;
    o.volume = 0x7f;
    o.bend = 0x40;
    o.effectLevel = 0x7f;
    o.placed = 0;
    o.position = 0;
    o.elevation = 0;
}

/* 0x4e9bf8's: the patch a play's options name played; -8 for none. */
int32_t playByOptions(App* app, const PlayOptions& options)
{
    const int32_t bank = options.bank;
    if (bankState(app, bank) < 0)
        return kNoSound;
    const u32 b = kBanks(app, bank).bank;
    const BankHeader& header = record<BankHeader>(app, b);
    if (options.patch < 0 || int32_t(header.patches) <= options.patch)
        return kNoSound;
    const u32 patch = app->getMemory<u32>(b + u32(options.patch) * 4 + (header.version == 4 ? 0x14 : 0xc));
    return playPatch(app, patch, options);
}

/* 0x4e9ba0's (SNDplay): playByOptions; -10 before SNDinit. */
int32_t playSound(App* app, const PlayOptions& options)
{
    if (kInited(app) == 0)
        return kNotStarted;
    return playByOptions(app, options);
}

/* 0x501670's: what the sound of `handle` plays at, -8 for none, -10 before
 * SNDinit. */
int32_t playingLevel(App* app, u32 handle)
{
    if (kInited(app) == 0)
        return kNotStarted;
    enterAudio(app);
    const int32_t index = voiceOfHandle(app, handle);
    leaveAudio(app);
    return index < 0 ? kNoSound : voice(app, index).mixLevel;
}

/* 0x501938's: a new group's number: one past the last that no playing voice
 * has, never 0. */
uint8_t nextGroup(App* app)
{
    uint8_t group = kGroupSerial(app);
    for (bool taken = true; taken;)
    {
        if (++group == 0)
            ++group;
        taken = false;
        for (int32_t i = 0; i < kVoiceCount && !taken; ++i)
            taken = voice(app, i).state != 0 && voice(app, i).group == group;
    }
    kGroupSerial.set(app, group);
    return group;
}

}  // namespace port
}  // namespace nfs3hp
