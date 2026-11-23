#include "game_settings.h"
#include "native_frontend_raceloading.h"
#include "native_load_cardb.h"
#include "crt.h"
#include "port_menus.h"
#include "port_snd_speech.h"
#include "port_sound_calls.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

/* The race's banks loaded, rewritten (port.h says how): the players' cars'
 * (from the car's archive, or by its model the audio folder's file), the
 * race's own -- crashes, the cops' and their radio in the units' folder, the
 * track's ambience by its number (and the weather), the speech's, the
 * co-driver's -- the loading bar turned after each.  The names are built as
 * the code builds them, on its stack, with its inlined strcpy and strcat and
 * sprintf.
 *
 * What it calls -- the banks' loads, the sprintf, the path's end (0x4529a0)
 * and the car's folder (0x4392b0) -- is called as C++. */
namespace nfs3hp
{
namespace port
{

namespace
{

constexpr u32 kAudioDir = 0x7a2ab4, kCarsDir = 0x7a28b4;
// The units' names, the game's data addresses of their text (nfs3.exe 0x41296c).
constexpr u32 kUnitNamesAt[7] = { 0x5369c4, 0x5369c8, 0x5369cc, 0x5369d0, 0x5369d4, 0x5369c4, 0x5369c4 };
constexpr Var<int32_t> kSurround{0x5525a4};
constexpr Var<uint8_t> kRaceFlags{0x55eb2e}, kRaceFlagsMore{0x55eb2f};
constexpr u32 kRacerSize = 0x6c;  // the racers' records, the model first

/* 0x4529a0 on a host path: a backslash after it unless it ends in one (an empty path gets one). */
void backslashed(std::string& path)
{
    if (path.empty() || path.back() != '\\')
        path += '\\';
}

/* "%02x" of a value. */
std::string hex2(u32 value)
{
    char text[16];
    std::snprintf(text, sizeof text, "%02x", value);
    return text;
}

/* The bank file's ending for car model `model` (as the menus number them). */
u32 modelEnding(int32_t model)
{
    if (model == 0x25b)
        return 0x536aa0;
    if (model >= 0x258)
        return 0x536aa8;
    if (model == 0x3e || model == 0x35)
        return 0x536ab0;
    return 0x536ab8;
}

/* A racer's car model (in the 0..0x31 the archives have, else 0). */
int32_t modelOf(App* app, int32_t racer)
{
    const int32_t model = int32_t(gameSettings(app).entryAt(u32(racer) * kRacerSize).car);
    return model < 0 || model > 0x31 ? 0 : model;
}

}  // namespace

/* 0x413bc0's: the race's banks loaded. */
void raceBanksLoaded(App* app)
{
    // The bank file's name and the units' folder; the units' names, read past the seven (a language past 6)
    // into the six words the code's frame has above them: zero here.
    std::string name, units;
    u32 unitNames[13] = {};
    const auto copy = [&](u32 from) { name = arena::text(app, from); };
    const auto copyString = [&](const std::string& from) { name = from; };
    const auto append = [&](u32 from) { name += arena::text(app, from); };
    // The units' name for the language (the table, then its zero words; none past them).
    const auto unitName = [&](u32 index) { return index < 13 ? unitNames[index] : 0u; };
    // The bank `name` names loaded into slot `slot`; the loading bar turned.
    const auto loadBank = [&](u32 slot) {
        bankLoaded(app, name.c_str(), int32_t(slot), 0u);
    };
    // The loading bar turned (0x4a33d0).
    const auto bar = [&]() {
        frontend::raceloading::stopCheck(app);
    };
    // The name built by "%s<ending>%02x" (the format's text from the game's data) of a folder and a value.
    const auto sprintf = [&](u32 format, const std::string& folder, u32 value) {
        const std::string text = arena::text(app, format);
        // The format's "%s" first, its "%02x" last.
        const std::size_t at = text.find("%s");
        const std::size_t end = text.find("%02x");
        name = folder + text.substr(at + 2, end - at - 2) + hex2(value) + text.substr(end + 4);
    };
    // The car of model `model` from its archive ("<cars><model name>\" and the bank's
    // file), loaded into slot `slot`.
    const auto carArchive = [&](int32_t model, u32 slot) {
        copy(kCarsDir);
        backslashed(name);
        const u32 folder = load::folderOf(app, u32(model));
        append(folder);
        backslashed(name);
        append(0x536ac0);
        carBankLoaded(app, name.c_str(), int32_t(slot));
    };
    // The units' names, the folder of the units in use.
    for (u32 i = 0; i < 7; ++i)
        unitNames[i] = kUnitNamesAt[i];
    const u32 unit = u32(gameSettings(app).language);
    if (unit <= 5)
        units = arena::text(app, kSpeechUnitFolders[unit]);
    int32_t other;
    if (gameSettings(app).playMode == 1)
    {
        // The split screen: each player's car, into banks 0 and 0x16; the third's
        // (a cop's) next.
        for (const auto& [entry, slot] : {std::pair<u32, u32>{0, 0}, {1, 0x16}})
        {
            const int32_t model = int32_t(gameSettings(app).entries[entry].car);
            if (model < 0 || model > 0x31)
            {
                copy(kAudioDir);
                append(modelEnding(model));
                loadBank(slot);
            }
            else
                carArchive(model, slot);
        }
        other = gameSettings(app).opponentCount != 0 ? modelOf(app, 3) : 0;
    }
    else
    {
        // The player's car: a cop's (the flags' bit 2) by its own number, else by
        // its model.
        const int32_t model = int32_t(gameSettings(app).entryAt(u32(gameSettings(app).localPlayer) * kRacerSize).car);
        if ((std::uint8_t(gameSettings(app).raceFlags) & 2) != 0)
        {
            copy(kAudioDir);
            const u32 cop = u32(gameSettings(app).cheatTrack) + 0x32;
            u32 ending;
            if (model == 0x25b)
                ending = 0x536ac8;
            else if (model >= 0x258)
                ending = 0x536ad0;
            else if (cop == 0x3e || cop == 0x35 || gameSettings(app).cheatTrack == 0x15)
                ending = 0x536ad8;
            else
                ending = 0x536ae0;
            append(ending);
            loadBank(0);
        }
        else
            carArchive(model, 0);
        // The other car: the opponent's.
        other = modelOf(app, gameSettings(app).localPlayer == 0 ? 1 : 0);
    }
    // The other car's (or the cop's) bank, as player 1's.
    carArchive(other, 1);
    bar();
    if (gameSettings(app).raceType == 3)
    {
        // The pursuit: the cops' sounds and their radio.
        copy(kAudioDir);
        append(kSurround(app) != 0 ? 0x536ae8 : 0x536af0);
        loadBank(5);
        bar();
        copyString(units);
        append(0x536af8);
        loadBank(8);
        bar();
    }
    // The crashes, the race's voices.
    copy(kAudioDir);
    append(kSurround(app) != 0 ? 0x536b00 : 0x536b08);
    loadBank(2);
    bar();
    const u32 voiceUnit = u32(gameSettings(app).language);
    copyString(units);
    append(0x536b0c);
    append(unitName(voiceUnit));
    loadBank(6);
    bar();
    copyString(units);
    append(0x536b10);
    append(unitName(u32(gameSettings(app).language)));
    loadBank(7);
    bar();
    // The track's ambience: by its number, its weather and night.
    const int32_t track = gameSettings(app).track;
    if (track < 9)
    {
        sprintf(kSurround(app) != 0 ? 0x536b14u : 0x536b20u, arena::text(app, kAudioDir), u32(track));
        u32 more = 0;
        if (gameSettings(app).weather != 0 && gameSettings(app).night != 0)
            more = 0x536b2c;
        else if (gameSettings(app).weather != 0)
            more = 0x536b30;
        else if (gameSettings(app).night != 0)
            more = 0x536b34;
        if (more != 0)
            append(more);
    }
    else
        sprintf(0x536b38, arena::text(app, kAudioDir), u32(track));
    loadBank(3);
    bar();
    copy(kAudioDir);
    append(0x536b44);
    loadBank(4);
    bar();
    if ((kRaceFlagsMore(app) & 1) != 0)
        return;
    // The speech of the track: its four banks, by the track's place in the four
    // (in the units' folder, or the audio one past 7).
    const auto trackSpeech = [&](u32 format, u32 slot, bool audioPast7) {
        const int32_t number = gameSettings(app).track;
        std::string folder = audioPast7 ? std::string(arena::text(app, kAudioDir)) : units;
        u32 value = u32(number);
        if (number <= 7)
        {
            folder = units;
            value = u32(number % 4);
        }
        sprintf(format, folder, value);
        loadBank(slot);
        bar();
    };
    const uint8_t mode = kRaceFlags(app);
    if (((mode & 0x10) != 0 || (mode & 0x20) != 0) && gameSettings(app).raceType == 3)
    {
        trackSpeech(0x536b4c, 0xb, true);
        trackSpeech(0x536b58, 0xc, true);
        trackSpeech(0x536b64, 0xd, true);
        trackSpeech(0x536b70, 0xe, true);
        return;
    }
    copyString(units);
    append(0x536b7c);
    loadBank(0xa);
    bar();
    if (gameSettings(app).raceOptionCopRadio != 0)
    {
        // The co-driver's.
        copyString(units);
        append(0x536b84);
        append(unitName(u32(gameSettings(app).language)));
        loadBank(9);
        bar();
    }
    if (gameSettings(app).raceType != 3)
        return;
    trackSpeech(0x536b4c, 0xb, false);
    trackSpeech(0x536b58, 0xc, false);
    trackSpeech(0x536b64, 0xd, false);
    trackSpeech(0x536b70, 0xe, false);
}

}  // namespace port
}  // namespace nfs3hp
