#include "game_settings.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_load_cardb.h"
#include "crt.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_hudlayout.h"
#include "port_hud.h"
#include "port_menus.h"
#include "port_snd_speech.h"
#include "port_snd_stream_calls.h"
#include "port_sound_calls.h"
#include "port_sound_effects.h"
#include "port_sound_speech.h"

#include <cstdint>
#include <cstring>
#include <string>

/* The race's speech, rewritten (port.h says how): what the cops' radio and the
 * race's voices say, each player's (two in the split screen) played in turn
 * from a queue, and faded with the distance of whoever speaks; the co-driver
 * that calls the track's turns as the car comes up to them; the description
 * of a track or a car spoken over the menus' music (but for loading its
 * bank, native_snd_speech.cpp's).
 *
 * Each function is C++ with arguments and a result.  The integer arithmetic
 * is the game's to the bit (its multiplications by 127 and 63, its divisions
 * toward 0); the co-driver's floating point is the game's too, in doubles,
 * with the integer conversions the x87 makes.  What it calls is called as
 * C++.
 *
 * The game's state, per player: kSaid (8 apart) a line said, kToTell one to
 * tell the game of, kPlaying a line playing, kRadioSound the radio's sound,
 * kLineKind the line's kind, kToClear a line to clear, kLineSound the line's
 * sound, kQueued the lines queued (in the two queues, 0x24 bytes a line),
 * kOtherSound another sound, kRadioSpeaker (8 apart) who speaks on the radio,
 * kRadioOn the radio on; the radio's last chatter and the last cop line. */
namespace nfs3hp
{
namespace port
{

namespace
{

constexpr Table<int32_t> kSaid{0x7dd334, 8}, kToTell{0x7dd340}, kPlaying{0x7dd348}, kRadioSound{0x7dd350},
    kLineKind{0x7dd358}, kToClear{0x7dd368}, kLineSound{0x7dd370}, kQueued{0x7dd378}, kRadioDistance{0x7dd388},
    kOtherSound{0x7dd390}, kRadioSpeaker{0x7dd818, 8}, kRadioOn{0x7dd81c, 8};
constexpr u32 kQueueFirst = 0x7dd398, kQueueSecond = 0x7dd5d8;   // the two queues of lines

constexpr Var<int32_t> kLineLock{0x560118}, kLastChatter{0x560ac4}, kLastCopLine{0x560ac8};
constexpr Var<int32_t> kSurround{0x5525a4}, kStereo{0x55292c};
constexpr Var<int32_t> kRaceTime{0x7d3684};
constexpr Table<u32> kCars{0x5efa48};
constexpr Table<u32> kRaceCars{0x5efc48};
constexpr Var<int32_t> kRaceCarCount{0x5efda0};

// The co-driver's: each player's script of calls (a pointer) and its lap, the script's start.
constexpr Table<u32> kScript{0x7dd380};
constexpr Table<int32_t> kScriptLap{0x7dd360};
constexpr Var<u32> kScriptStart{0x7dd828};
constexpr Var<u32> kTrackLength{0x5dd940};
constexpr u32 kCallCodes = 0x560ae2, kCallEffects = 0x560ac9;   // by call: mirrored, and its effect
constexpr Var<float> kRevsScale{0x540330};
constexpr Var<double> kLeadScale{0x540334};

// The description's: bank, header copy, part, state.
constexpr Var<int32_t> kDescriptionOn{0x7dd830}, kDescriptionLoaded{0x7dd838}, kDescriptionKind{0x7dd83c};
constexpr Var<int32_t> kDescriptionBank{0x7dd844}, kDescriptionPart{0x7dd834}, kDescriptionStopped{0x560af8};
constexpr Var<u32> kDescriptionHeader{0x7dd84c};
constexpr Var<int32_t> kSpokenSound{0x7dd82c};
constexpr u32 kCarsFolder = 0x7a28b4;
constexpr Table<u32> kCarNames{0x560b50}, kMenuTracks{0x560afc}, kCarTracks{0x560b18};

// What is not rewritten yet.
constexpr u32 kDescriptionFormat = 0x54030c, kScriptFolder = 0x7a27b4;
constexpr u32 kSecondPlayerSuffix = 0x540354;

int32_t bankHandle(App* app, int32_t i) { return kSpeechBankHandles(app, i); }

/* A pan (0..0xffff around) as stereo's (0..127), as the game's code makes it. */
int32_t stereoPanOf(uint32_t pan)
{
    const uint32_t a = int32_t(pan) > 0x3fff && int32_t(pan) < 0xc000 ? 0xbfff - pan : (pan + 0x4000) & 0xffff;
    return int32_t(a) >> 8;
}

/* A distance's volume: the part of 0x15f9 it leaves, over 0x15f9, times 127. */
int32_t distanceVolume(int32_t distance)
{
    return idiv(imul(int32_t(0x15f9u - uint32_t(distance)), 0x7f), 0x15f9);
}

/* A level of the speech: the setting times 127, times `level`, over 2^14. */
int32_t speechLevel(App* app, int32_t level)
{
    const int32_t setting = gameSettings(app).speechVolume;
    return imul(level, int32_t((uint32_t(setting) << 7) - uint32_t(setting))) >> 14;
}

u32 queueOf(int32_t player) { return player != 0 ? kQueueSecond : kQueueFirst; }

}  // namespace

/* 0x4c8ac0: each player's line said, when its sound is done: marked over (the
 * line lock cleared). */
static void linesSaidMarked(App* app)
{
    for (int32_t p = 0; p < 2; ++p)
    {
        const int32_t status = soundStatus(app, u32(kOtherSound(app, p)));
        if (status == 0)
            continue;
        if (kSaid(app, p) == 0)
            continue;
        kLineLock.set(app, 0);
        kSaid.set(app, p, 0);
        kToClear.set(app, p, 0);
    }
}

/* 0x4c85a0: line `l` said, or queued (16 at most) while the player's line
 * plays; held back while a line is being said (the line lock), silent over the
 * radio for kind 5.  The result: the player's place in the tables (times 4),
 * the told game's answer, or the line's place in the queue (times 9). */
int32_t lineSaid(App* app, const SpeechLine& l)
{
    const int32_t p = l.player > 1 ? 0 : l.player;
    const int32_t placeInTables = p * 4;
    if (kPlaying(app, p) == 0)
    {
        if (kLineLock(app) != 0)
            return placeInTables;
        // Over the radio a line of kind 5 plays at no volume.
        const int32_t volume = kRadioOn(app, 0) != 0 && l.kind == 5 ? 0 : l.volume;
        const int32_t handle = bankEffect(app, l.bank, l.effect, volume, l.pan, uint8_t(l.pitch));
        kLineSound.set(app, p, handle);
        kPlaying.set(app, p, 1);
        if (l.kind == 2)
        {
            kToTell.set(app, p, 1);
            return int32_t(frontend::hudlayout::setGridHighlight(app, u32(l.delay), u32(p), 0));
        }
        if (l.kind == 4 || l.kind == 3)
            kLineKind.set(app, p, l.kind);
        return placeInTables;
    }
    const int32_t count = kQueued(app, p);
    if (count >= 0x10)
        return placeInTables;
    kQueued.set(app, p, count + 1);
    const u32 to = queueOf(l.player) + u32(count) * 9 * 4;
    std::memcpy(&app->getMemory<uint8_t>(to), &l, sizeof(SpeechLine));
    return int32_t(u32(count) * 9);
}

/* 0x4c86d0: player's speech tick: a line done ended (the game told, where it
 * asked), the next of the queue played and the queue moved up. */
void playerSpeechTicked(App* app, int32_t player)
{
    linesSaidMarked(app);
    const int32_t p = player > 1 ? 0 : player;
    if (kPlaying(app, p) != 0)
    {
        const int32_t status = soundStatus(app, u32(kLineSound(app, p)));
        if (status != 0)
        {
            const int32_t toTell = kToTell(app, p);
            kPlaying.set(app, p, 0);
            if (toTell != 0)
            {
                kToTell.set(app, p, 0);
                frontend::hudlayout::setGridHighlight(app, 0xffffffff, u32(p), 0);
            }
            if (kLineKind(app, p) == 4)
                kLineKind.set(app, p, 0);
        }
    }
    if (kQueued(app, p) != 0 && kPlaying(app, p) == 0)
    {
        lineSaid(app, record<SpeechLine>(app, queueOf(p)));
        const int32_t left = kQueued(app, p) - 1;
        kQueued.set(app, p, left);
        if (left != 0)
            for (int32_t b = 0; b < kQueued(app, p); ++b)
            {
                const u32 to = queueOf(p) + u32(b) * 0x24;
                for (u32 k = 0; k < 0x24; k += 4)
                    app->getMemory<u32>(to + k) = app->getMemory<u32>(to + 0x24 + k);
            }
    }
}

/* 0x4c8810's: the radio's sound of `player` ticked: when it is done, its
 * line's volume back; else, the speaker still the one, at `distance`, `pitch`
 * and `pan`: its volume, pitch and place set.  (SNDvol takes no frame pointer here.) */
int32_t radioSoundTicked(App* app, u32 speaker, u32 pan, int32_t pitch, int32_t distance,
                        int32_t player)
{
    const u32 sound = u32(kRadioSound(app, player));
    const int32_t done = soundStatus(app, sound);
    if (done != 0 && kRadioOn(app, player) != 0)
    {
        kRadioOn.set(app, player, 0);
        if (kPlaying(app, player) == 0)
            return player * 8;
        // The setting times 127 times 127 over 2^14.
        const uint32_t setting = uint32_t(gameSettings(app).speechVolume);
        const int32_t volume = int32_t(setting + (((setting << 6) - setting) << 8)) >> 14;
        return setVolume(app, u32(kLineSound(app, player)), volume);
    }
    if (kRadioOn(app, player) == 0 || speaker != u32(kRadioSpeaker(app, player)))
        return player * 8;
    const int32_t level = distance < 0x15f9 ? distanceVolume(distance) : 0;
    const int32_t volume = imul(level, int32_t((uint32_t(gameSettings(app).speechVolume) << 7) - uint32_t(gameSettings(app).speechVolume))) >> 14;
    setVolume(app, sound, volume);
    const int32_t bend = int32_t(uint32_t(pitch) << 6) / 0x10000;
    // SND's bend's error text names the player, the pan and the sound.
    setBendFrom(app, sound, bend, u32(player), pan, sound);
    if (kSurround(app) != 0)
        return placeSound(app, sound, kStereo(app) != 0 ? pan : 0, 0);
    return panSound(app, sound, kStereo(app) != 0 ? stereoPanOf(pan) : 0x40);
}

/* 0x4c89b0's: the radio of `player`, if it is off, on: `speaker` at `distance`,
 * `pitch`, `pan` -- a chatter of 10 at random, not the last one -- the lines
 * playing lowered for it.  The chatter's sound (its handle), or the player. */
int32_t radioStarted(App* app, u32 speaker, int32_t distance, int32_t pitch, u32 pan,
                    int32_t player)
{
    if (kRadioOn(app, player) != 0)
        return player;
    u32 chatter = nextRandom(app) % 10;
    while (chatter == u32(kLastChatter(app)))
        chatter = nextRandom(app) % 10;
    kRadioOn.set(app, player, 1);
    kRadioSpeaker.set(app, player, int32_t(speaker));
    const int32_t volume = distanceVolume(distance);
    const int32_t bend = int32_t(uint32_t(pitch) << 6) / 0x10000;
    const int32_t pitchOf = bend > 0x7f ? 0x7f : bend;
    if (kPlaying(app, 0) != 0 && player == 0)
        setVolume(app, u32(kLineSound(app, 0)), 0);
    if (kPlaying(app, 1) != 0 && player == 0)
        setVolume(app, u32(kLineSound(app, 1)), 0);
    const int32_t handle = bankEffect(app, bankHandle(app, kSpeechBankCopRadio),
                                                                 int32_t(chatter), volume, pan, uint8_t(pitchOf));
    kLastChatter.set(app, int32_t(chatter));
    kRadioSound.set(app, player, handle);
    return handle;
}

/* 0x4c8b30's: `player`'s cop radio of `kind` (1 a chase, 2, 3, else), from
 * `distance`, unless the race is replayed: a line of its kind at random, not
 * the last one, at the distance's volume -- the lines playing lowered for it.
 * The line (its effect); the distance when replayed. */
int32_t copRadioStarted(App* app, int32_t player, int32_t kind, int32_t distance)
{
    if (gameSettings(app).replayMode != 0)
        return distance;
    int32_t choices, first;
    switch (kind)
    {
    case 1: choices = 3; first = 0x20; break;
    case 2: choices = 1; first = 0x13; break;
    case 3: choices = 2; first = 0x11; break;
    default: choices = 2; first = 0x10; break;
    }
    const int32_t volume = distanceVolume(distance);
    kRadioDistance.set(app, player, volume);
    int32_t line = first + int32_t(nextRandom(app) % u32(choices));
    if (choices != 1)
        while (line == kLastCopLine(app))
            line = first + int32_t(nextRandom(app) % u32(choices));
    const u32 pan = gameSettings(app).playMode == 1 ? (player != 0 ? kSideRight : kSideLeft) : 0;
    const int32_t playing = kPlaying(app, 0);
    kSaid.set(app, player, 1);
    if (playing != 0 && player == 0)
        setVolume(app, u32(kLineSound(app, 0)), 0);
    if (kPlaying(app, 1) != 0 && player == 0)
        setVolume(app, u32(kLineSound(app, 1)), 0);
    kLineLock.set(app, 1);
    const int32_t handle = bankEffect(app, bankHandle(app, kSpeechBankCopRadio),
                                                                 line, volume, pan, uint8_t(0x40));
    kOtherSound.set(app, player, handle);
    if (first == 0x20)
        kToClear.set(app, player, 1);
    musicEventResumed(app);
    kLastCopLine.set(app, line);
    return line;
}

/* 0x4c8ca0's: a line of the speech bank queued: `effect`, kind 2, `delay`, for
 * player `player` (its side in the split screen).  Its ninth word, which the
 * code never writes and nothing reads, 0. */
static void speechLineQueued(App* app, u32 effect, u32 delay, u32 player)
{
    SpeechLine l{};
    l.pitch = 0x40;
    l.volume = 0x7f;
    l.pan = gameSettings(app).playMode == 1 ? (player != 0 ? kSideRight : kSideLeft) : 0;
    l.effect = int32_t(effect);
    l.player = int32_t(player);
    l.delay = int32_t(delay);
    l.bank = bankHandle(app, kSpeechBankSpeech);
    l.kind = 2;
    lineSaid(app, l);
}

/* 0x4c8370's: the speech set up for the race: each player's lines, radio and
 * description cleared, the co-driver's script of the track (by its number, its
 * direction's file) loaded.  The script, as loaded. */
Result speechSetUp(App* app)
{
    for (int32_t p = 0; p < 2; ++p)
    {
        kPlaying.set(app, p, 0);
        kRadioOn.set(app, p, 0);
        kQueued.set(app, p, 0);
        kToClear.set(app, p, 0);
        kLineKind.set(app, p, 0);  // port: one left from the race before refused the race voice's lines
    }
    const u32 track = u32(gameSettings(app).track);
    kLineLock.set(app, 0);
    kDescriptionLoaded.set(app, 0);
    kDescriptionOn.set(app, 0);
    // The script's file name.
    std::string name = crt::host::format(app, kDescriptionFormat, arena::Words{kScriptFolder, track, track});
    name += arena::text(app, gameSettings(app).backwards != 0 ? 0x540320 : 0x540328);
    const u32 loaded = ea::host::loadQuietly(app, name.c_str(), 0u);
    const Result script = int32_t(loaded);
    kScriptStart.set(app, u32(*script));
    kScript.set(app, 1, u32(*script));
    kScript.set(app, 0, u32(*script));
    kScriptLap.set(app, 1, 0);
    kScriptLap.set(app, 0, 0);
    return script;
}

/* 0x4c8440's: the co-driver's script freed. */
void speechScriptFreed(App* app)
{
    const u32 script = kScriptStart(app);
    if (script == 0)
        return;
    ea::purgeBlock(app, script);
    kScriptStart.set(app, 0);
    kScript.set(app, 1, 0);
    kScript.set(app, 0, 0);
}

/* 0x4c8f90's: a line of the race voice's bank queued -- `effect`, `kind`, for
 * `player` -- once the race is under way (0x200 ticks): the line's kind kept
 * as the player's.  The line's delay and ninth word, which the code never
 * writes and nothing reads (the delay only for kind 2, which no caller asks
 * for), 0. */
void raceLineQueued(App* app, u32 effect, u32 kind, u32 player)
{
    if (kRaceTime(app) < 0x200)
        return;
    SpeechLine l{};
    l.pitch = 0x40;
    l.volume = 0x7f;
    l.pan = gameSettings(app).playMode == 1 ? (player != 0 ? kSideRight : kSideLeft) : 0;
    l.effect = int32_t(effect);
    l.player = int32_t(player);
    l.kind = int32_t(kind);
    l.bank = bankHandle(app, kSpeechBankLines);
    kLineKind.set(app, int32_t(player), int32_t(kind));
    lineSaid(app, l);
}

/* 0x4c9010's: `player`'s race voice for `event`, unless one is queued: for 1,
 * line 1 mostly, else 10 or 11; for 8, 8 or 9; else the event's own. */
void raceEventLineQueued(App* app, u32 player, u32 event)
{
    if (kLineKind(app, int32_t(player)) != 0)
        return;
    u32 effect;
    if (event == 1)
    {
        if (nextRandom(app) % 100 > 0x46)
            effect = (nextRandom(app) & 1) + 0xa;
        else
            effect = 1;
    }
    else if (event == 8)
        effect = (nextRandom(app) & 1) + 8;
    else
        effect = event;
    return raceLineQueued(app, effect, 4, player);
}

/* 0x4c9090's: the race voice's line for `player` about `car`'s gap to the
 * leader (`toSay`: to be said): the gap (0x485a60's, or 0x380 with none).
 * With no car first the gap stays as the code has it, the car's own address
 * (every caller passes the car there). */
void gapLineQueued(App* app, u32 car, u32 player, u32 toSay)
{
    if ((load<uint8_t>(app, car + 0x200) & 1) != 0 && load<u32>(app, car + 0x2c4) == 3)
        return;
    u32 gap = car;
    for (int32_t i = 0; i < kRaceCarCount(app); ++i)
    {
        const u32 other = kRaceCars(app, i);
        if (load<int32_t>(app, other + 0x2bc) == 1)
        {
            // 0x485a60 (port_hud.cpp's), which only reads the cars.
            gap = hud::standingsGapOf(app, other, car);
            break;
        }
    }
    if (kLineKind(app, int32_t(player)) != 0)
        return;
    if (load<int32_t>(app, car + 8) == 0)
        gap = 0x380;
    if (toSay == 0)
        return;
    if (int32_t(gap) < 0x40)
    {
        if (load<int32_t>(app, car + 0x2bc) != 1)
            gap = 0x40;
        else
        {
            return raceLineQueued(app, (nextRandom(app) & 1) + 0xa, 4, player);
        }
    }
    if (int32_t(gap) > 0x300)
        return raceLineQueued(app, (nextRandom(app) & 1) + 0x1d, 4, player);
    // The code takes the random number's low bit after a shift by 4: always 0.
    (void)nextRandom(app);
    const u32 effect = u32(int32_t(gap) / 64) + 0x11 - 1;
    return raceLineQueued(app, effect, 4, player);
}

/* 0x4c91a0's: `player`'s race voice for a lap time (`seconds` less 3), unless
 * one is queued: by tens of seconds where the voice has them, else line 0x4a. */
void lapTimeLineQueued(App* app, u32 player, int32_t seconds)
{
    seconds = int32_t(uint32_t(seconds) + 3);
    if (kLineKind(app, int32_t(player)) != 0 || seconds < 0x32)
        return;
    const int32_t language = gameSettings(app).hud[0].speedometerForm;
    const bool metric = gameSettings(app).language == 0;
    // By tens of seconds: as the code's two tests of the voice's language
    // and of the units go.
    bool tens;
    if (seconds < 0xd2 && (language == 1 || language == 2 || (language == 0 && metric)))
        tens = true;
    else if (seconds >= 0x136)
        tens = false;
    else if (language == 1 || language == 2)
        tens = false;
    else if (language != 0)
        tens = true;
    else
        tens = !metric;
    const u32 effect = tens ? u32(seconds / 10 + 0x2b) : 0x4a;
    return raceLineQueued(app, effect, 4, player);
}

/* 0x4c8d10's: `player`'s co-driver (the game's option on): along the track's
 * script of calls, as the car comes up to each -- by its speed, a little ahead
 * -- the call queued; the script started over on a new lap, or when the car
 * stops or goes backwards. */
void coDriverTicked(App* app, int32_t player)
{
    if (kScript(app, player) == 0 || gameSettings(app).raceOptionCopRadio == 0)
        return;
    if (player == 0 && std::int32_t(gameSettings(app).laps) <= kScriptLap(app, 0))
        return;
    const u32 car = player == 0 && gameSettings(app).playMode != 1 ? kCars(app, std::int32_t(gameSettings(app).localPlayer)) : kCars(app, player);
    uint32_t speedBits = load<uint32_t>(app, car + 0x7c0);
    const int32_t ahead = load<int32_t>(app, car + 0x224);
    const u32 script = kScript(app, player);
    u32 length = kTrackLength(app);
    int32_t position = load<int32_t>(app, script);
    int32_t reach = load<int32_t>(app, script + 4);
    // The revs, unsigned (as they are unless 0 is at or above them), scaled and
    // chopped.
    const float revs = load<float>(app, car + 0x4f4);
    const float unsignedRevs = 0.0 < revs || revs != revs ? revs : -revs;
    const int32_t revsScaled = truncatedInteger(double(unsignedRevs) * double(kRevsScale(app)));
    if (reach < 2)
        reach = 2;
    if (gameSettings(app).backwards != 0)
    {
        speedBits ^= 0x80000000u;
        position = int32_t(length) - position;
    }
    float speed;
    std::memcpy(&speed, &speedBits, 4);
    // How far ahead: the speed (fistp'd) times the call's reach (16.16,
    // rounded), over 2^16, a sixth of it.
    const int32_t speedInteger = nearestInteger(double(speed) * kLeadScale(app));
    const int64_t product = int64_t(speedInteger) * reach;
    const u32 low = u32(product), high = u32(uint64_t(product) >> 32);
    const int32_t rounded = int32_t((low >> 16) + (high << 16) + ((low >> 15) & 1));
    int32_t lead = rounded / 0x10000 / 6;
    // The speed below 0 (a NaN is not); or the car goes backwards.
    if (double(speed) < 0.0 || load<int32_t>(app, car + 0x998) != 0)
    {
        kScriptLap.set(app, player, load<int32_t>(app, kCars(app, player) + 0x204));
        kScript.set(app, player, kScriptStart(app));
        return;
    }
    position = int32_t(u32(position) + u32(length) * u32(kScriptLap(app, player)));
    lead = int32_t(u32(lead) + u32(ahead));
    // The script's next word: its pointer moved on by one, read.
    const auto next = [&]() {
        const u32 at = kScript(app, player) + 4;
        kScript.set(app, player, at);
        return load<int32_t>(app, at);
    };
    u32 pointer = 0;
    bool passed = false;
    if (position < ahead)
    {
        // Passed: skipped to the end of this entry's calls.
        kScript.set(app, player, kScript(app, player) + 4);
        int32_t word;
        do
            word = next();
        while (word > -1);
        pointer = kScript(app, player);
        passed = true;
    }
    else if (lead >= position)
    {
        kScript.set(app, player, kScript(app, player) + 4);
        for (;;)
        {
            const int32_t word = next();
            pointer = kScript(app, player);
            if (word <= -1)
                break;
            u32 code = u32(word);
            if (gameSettings(app).mirrored != 0)
                code = load<uint8_t>(app, u32(word) + kCallCodes);
            u32 delay;
            if (code == 0xf)
            {
                u32 mine = load<int32_t>(app, kScript(app, player) + 4) == 0x11 ? 0xb : 3;
                delay = gameSettings(app).mirrored != 0 ? (mine == 3 ? 0xb : 3) : mine;
            }
            else
                delay = u32(int32_t(int8_t(load<uint8_t>(app, code + kCallEffects + 3))));
            if (code == 0xc && revsScaled <= 0x3c)
                continue;
            speechLineQueued(app, code, delay, u32(player));
        }
        passed = true;
    }
    if (passed)
        kScript.set(app, player, pointer + 4);
    const u32 after = kScript(app, player);
    if (load<u32>(app, after) == 0xfffffffe)
    {
        kScript.set(app, player, kScriptStart(app));
        kScriptLap.set(app, player, kScriptLap(app, player) + 1);
    }
}

/* 0x4c9340's: the description's part `part` spoken. */
static void descriptionSpoken(App* app, u32 part)
{
    const int32_t handle = speechEffect(app, kDescriptionBank(app),
                                                                   int32_t(part), 0x7f, 0u, uint8_t(0x40));
    kSpokenSound.set(app, handle);
    kDescriptionPart.set(app, int32_t(part));
    kDescriptionOn.set(app, 1);
}

/* The music's stream to `volume` (0x4e7470's answer). */
static int32_t musicTo(App* app, int32_t volume)
{
    return stream::fadeStream(app, 0x64, volume);
}

/* The music up to its volume again, as the description ends (0x4e7470's
 * answer). */
static int32_t musicBackUp(App* app)
{
    kDescriptionStopped.set(app, 0);
    return musicTo(app, gameSettings(app).menuMusicVolume);
}

/* A block of the game's freed (0x4e1890): its answer. */
static int32_t blockFreed(App* app, u32 block)
{
    const u32 r = ea::purgeBlock(app, block);
    return int32_t(r);
}

/* 0x4c9380's: the description's tick: the next part spoken when one is done;
 * when they are (or it is stopped), the bank removed and the music back up. */
static void descriptionTicked(App* app)
{
    if (kDescriptionOn(app) == 0)
        return;
    if (kDescriptionKind(app) == 0x33)
    {
        if (kDescriptionStopped(app) == 0)
        {
            const int32_t status = soundStatus(app, u32(kSpokenSound(app)));
            if (status == 0)
                return;
        }
        fadeSound(app, u32(kSpokenSound(app)), 0, -1);
        kDescriptionOn.set(app, 0);
        musicBackUp(app);
        return;
    }
    if (kDescriptionStopped(app) != 0)
    {
        fadeSound(app, u32(kSpokenSound(app)), 0, -1);
        removeEveryBank(app, kDescriptionBank(app));
        const u32 header = kDescriptionHeader(app);
        if (header != 0)
        {
            blockFreed(app, header);
            kDescriptionHeader.set(app, 0);
        }
        kDescriptionOn.set(app, 0);
        kDescriptionLoaded.set(app, 0);
        musicBackUp(app);
        return;
    }
    const int32_t status = soundStatus(app, u32(kSpokenSound(app)));
    if (status == 0)
        return;
    const int32_t part = kDescriptionPart(app) + 1;
    kDescriptionPart.set(app, part);
    const int32_t has = bankHasPatch(app, kDescriptionBank(app), part);
    if (has != 0)
        return descriptionSpoken(app, u32(kDescriptionPart(app)));
    kDescriptionStopped.set(app, 1);
}

/* 0x4c9490's: the description, if it is spoken, stopped: its tick once more,
 * the music back up. */
void descriptionStopped(App* app)
{
    if (kDescriptionOn(app) == 0)
        return;
    kDescriptionStopped.set(app, 1);
    descriptionTicked(app);
    musicTo(app, gameSettings(app).menuMusicVolume);
}

/* 0x4c95f0's: a description spoken -- track `track` of the menus' (kind 0x32)
 * or of the cars' (0x34) in language `language`, or (0x33) part `track` of
 * the one loaded -- the music lowered to half for it. */
int32_t descriptionStarted(App* app, u32 track, u32 kind, u32 language)
{
    if (kDescriptionOn(app) != 0)
    {
        descriptionStopped(app);
    }
    const auto musicDown = [&]() {
        const int32_t volume = gameSettings(app).menuMusicVolume;
        const int32_t r = musicTo(app, volume / 2);
        kDescriptionKind.set(app, int32_t(kind));
        return r;
    };
    if (kind == 0x33)
    {
        if (kDescriptionLoaded(app) == 0)
            return 0;
        musicDown();
        descriptionSpoken(app, track);
        return 0;
    }
    if ((kind != 0x32 && kind != 0x34) || int32_t(track) < 0 || int32_t(track) > 0x31)
        return 0;
    const Table<u32>& names = kind == 0x32 ? kMenuTracks : kCarTracks;
    // The bank file's name, a backslash after each folder (0x4529a0).
    std::string name = arena::text(app, kCarsFolder);
    const auto backslashed = [&] {
        if (name.empty() || name.back() != '\\')
            name += '\\';
    };
    backslashed();
    name += arena::text(app, load::folderOf(app, track));
    backslashed();
    name += arena::text(app, load<u32>(app, names.address(int32_t(language))));
    // The description bank loaded (0x4c9240, native_snd_speech.cpp's: it asks SND to add the bank).
    const int32_t loaded = descriptionLoaded(app, name.c_str());
    if (loaded == 0)
        return 0;
    musicDown();
    descriptionSpoken(app, 0);
    return 0;
}

/* 0x4c9860's: the system tasks run, then the description's tick.  Its callers read no result: 0. */
int32_t descriptionServed(App* app)
{
    stream::runDueTasks(app, 0u);
    descriptionTicked(app);
    return 0;
}

/* 0x4c9890's: the race voice bank `index` loaded -- from the units' folder
 * (one of five), "2" more in the split screen -- as bank 2 (the description's
 * loaded mark set) or 1.  Nothing reads what the code gave back (the bank's handle, or
 * the file name's address with the effects off). */
void raceVoiceBankLoaded(App* app, u32 index)
{
    std::string name;
    const u32 units = frontend::appfiles::speechLanguage();
    if (units <= 5)
        name = arena::text(app, kSpeechUnitFolders[units]);
    name += arena::text(app, load<u32>(app, kCarNames.address(int32_t(index))));
    if (gameSettings(app).playMode == 1)
        name += arena::text(app, kSecondPlayerSuffix);
    const bool second = index != 0;
    bankLoaded(app, name.c_str(), second ? 2 : 1, 0u);
    if (second)
        kDescriptionLoaded.set(app, 1);
}

/* 0x4c9990's: effect `group` * 16 + `index` of the car bank (index above 4) or the
 * scenery bank, spoken at full volume.  The sound's handle. */
int32_t carLineSpoken(App* app, u32 index, u32 group)
{
    const int32_t bank = bankHandle(app, int32_t(index) > 4 ? kSpeechBankCar : kSpeechBankScenery);
    const int32_t handle = speechEffect(app, bank,
                                                                   int32_t((group << 4) + index), 0x7f, 0u,
                                                                   uint8_t(0x40));
    kSpokenSound.set(app, handle);
    return handle;
}

/* 0x4c9a00's: the race voice banks removed and their header copies freed.
 */
int32_t raceVoiceBanksFreed(App* app)
{
    const auto removed = [&](int32_t bank) {
        return removeEveryBank(app, bankHandle(app, bank));
    };
    const auto freed = [&](Var<u32> pointer) {
        const u32 block = pointer(app);
        if (block != 0)
        {
            blockFreed(app, block);
            pointer.set(app, 0);
        }
    };
    removed(kSpeechBankScenery);
    removed(kSpeechBankCar);
    freed(Var<u32>{0x571138});
    if (kDescriptionLoaded(app) != 0)
    {
        removed(kSpeechBankCar);
        freed(Var<u32>{0x571144});
    }
    kDescriptionLoaded.set(app, 0);
    return 0;
}

/* 0x4c95e0's, 0x4c99f0's: the spoken line's status. */
int32_t spokenStatusOf(App* app)
{
    return soundStatus(app, u32(kSpokenSound(app)));
}

/* 0x4c99d0's: the spoken line faded out. */
int32_t spokenStopOf(App* app)
{
    return fadeSound(app, u32(kSpokenSound(app)), 0, -1);
}

}  // namespace port
}  // namespace nfs3hp

