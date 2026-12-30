#include "screen_shapes.h"
#include "game_settings.h"
#include "native_controls_devices.h"
#include "native_controls_race.h"
#include "native_ea_files.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_pause.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_appfiles.h"
#include "native_frontend_appwindow.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_load_cardb.h"
#include "native_load_saves.h"
#include "native_load_track.h"
#include "crt.h"
#include "port_snd_stream_calls.h"
#include "port_text.h"
#include "os_files.h"
#include "os_system.h"

#include <game_extended.h>
#include <SDL3/SDL.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <type_traits>

/* The files the game saves and loads, and EA's formats under its loaders.
 * Each address is bound to the function of that name here
 * (LOAD_SAVES_NATIVES), and the game's code calls it by name.
 *
 * Replays: the race just run is replay.rp3, 0x296f8 bytes -- config.dat's
 * 0x20f0 (the race's settings) copied to its head at 0x7a3e50, its version
 * (2) at 0x7a56b0, whether the frames' log follows (0x7a5f40, the race's
 * [0x55d000] being 1) and the seed at 0x7a5f44, checksummed (0x478010,
 * 0x4781b0) and written whole, the log appended through stdio (0x477ac0),
 * and after it the port's mark of a race at 64 bits (kAt64BitsMark).
 * Loading reads it back the same way (0x477b00 the log) and checks it
 * (0x478090, 0x478100).  A replay kept is a copy of it under a name of the
 * player's in the replays' folder ([0x7a2f34], "<name>.rp3"; a ghost,
 * ghost.gst, likewise ".gst"); one picked from the list is copied back over
 * replay.rp3 and loaded.  The list (a menu's record: +0x48 how many, at most
 * 200, +0x4c the one chosen, +0x70 its block -- 8 bytes an entry, the name's
 * address and a byte, then the names) is the folder's "*.rp3", the last race
 * first.  The replays' screen shows a replay's track, laps, kind of race and
 * car (the replay's +0x196c, +0x1974, +0x1878, its player's +0x19b4 car at
 * +0x1a00 + 0x6c each) in four lines of 0x78 at 0x558d0c.
 *
 * records.dat: the records' table, 0x4197c bytes ([0x559408]; its first word
 * 0x10, the version), loaded or made empty, and saved back.
 *
 * config.dat (in [0x7a3034]): the game's settings, 0x20f0 bytes at 0x6fbb40
 * (its first word its length), loaded at the start -- made afresh with the
 * defaults when it is missing, of another length, older than nfs3.exe, or
 * another version ([0x6fbc10] against [0x7a3a58]) -- and saved as the menus
 * leave it, unless the game runs from a demo's command line ([0x55eb2e] 0x20)
 * or a replay is shown.  The language, [0x6fbb4c], is read from its name
 * at 0x7a2634.  The port saves it in the menus too, soon after a change: an app
 * swiped away never leaves them.
 *
 * EA's library under them: cmn\locatbig.c's BIG archives, of two kinds --
 * 0xc0fb (a 16-bit header's length at 2, each entry a 24-bit offset and size
 * and its name) and "BIGF" (the header's length at 0xc, each entry a 32-bit
 * offset and size and its name from 0x10), big-endian both -- an entry looked
 * up by its name (case aside) or by its index; cmn\savefile.c's savefileadr,
 * a block written to a file whole; and the fixed-point sine and cosine
 * (0x10000 a turn, 16.16 results) from the quarter wave at 0x5672ac.
 *
 * Each is a typed function under a name of its own.  The typed functions
 * other headers declare are called as C++ (the menus' files'),
 * Is3DSoundAvailable (native_game.cpp's) among them.  A path sprintf'd, a handle opened into, a FILETIME are this
 * file's own (std::string, C++ words), handed to the callees' host versions. */
namespace nfs3hp
{

// nfs3hp_main.cpp: the game's controls to be brought after how the players drive.
void controlsChanged();

namespace load
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u32;
using nfs::u8;
using nfs::s32;

// Where an Error is from: the file, the function, the line; a file not
// opened (or an entry not found) ends the game, when set.
constexpr u32 kWhereFile = 0x552190, kWhereFunction = 0x552194, kWhereLine = 0x552198;
constexpr u32 kErrorsFatal = 0x56440c;
// The game's strings.
constexpr u32 kReplayName = 0x538bb4, kPercentS = 0x538bc0, kLapsFormat = 0x538bc4, kNoName = 0x538be8;
constexpr u32 kGhostExtension = 0x538bec, kKeptFormat = 0x538bf0, kGhostName = 0x538bf8;
constexpr u32 kReplayExtension = 0x538c14, kAllOfKind = 0x538c98, kRecordsFormat = 0x539578;
constexpr u32 kRecordsBlockName = 0x539588, kLanguageNames = 0x53afd8, kConfigBlockName = 0x53b008;
constexpr u32 kConfigFormat = 0x53b00c, kRaceReplayName = 0x540168, kReadWrite = 0x540174;
constexpr u32 kLocatbigC = 0x54b5a4, kTypeOfBigFileName = 0x54b5b4, kNoBigFile = 0x54b5c4;
constexpr u32 kNotBigFile = 0x54b5f4, kLocateBigEntryName = 0x54b620, kEntryNotFound = 0x54b630;
constexpr u32 kIndexNotFound = 0x54b658;
// The replays' screen's four lines; the replays' and the saves' folders.
constexpr u32 kReplayTrackLine = 0x558d0c, kReplayLapsLine = 0x558d84, kReplayKindLine = 0x558dfc;
constexpr u32 kReplayCarLine = 0x558e74, kReplayFolder = 0x7a2f34, kSaveFolder = 0x7a3034;
constexpr u32 kRecordsFolder = 0x7a2fb4;
// The replay's fields, its length; the replay of the race in memory.
constexpr u32 kReplayKind = 0x1878, kReplayTrack = 0x196c, kReplayLaps = 0x1974, kReplayPlayer = 0x19b4;
constexpr u32 kReplayCars = 0x1a00, kReplayBytes = 0x296f8, kRaceReplay = 0x7a3e50;
constexpr u32 kRaceReplayVersion = 0x7a56b0, kRaceReplayLogged = 0x7a5f40, kRaceReplaySeed = 0x7a5f44;
// The replays' list: its entries at most, the block's length, where its
// names end.
constexpr u32 kListEntries = 0xc8, kListBytes = 0x7b70, kListNamesEnd = 0x7538;
// The records' table, its length, its two parts.
constexpr u32 kRecords = 0x559408, kRecordsFirst = 0x55940c, kRecordsSecond = 0x559410;
constexpr u32 kRecordsBytes = 0x4197c, kRecordsVersion = 0x10;
// config.dat in memory, its length; the language and its name; whether the
// settings were made afresh; the version's word and the game's.
constexpr u32 kConfigBytes = 0x20f0, kLanguageName = 0x7a2634;
constexpr u32 kConfigMadeAfresh = 0x67900c, kGameVersion = 0x7a3a58;
// The camera's views chosen and the race's numbers for them.
constexpr u32 kViewNumbers = 0x55629c;
// The command line's flags (0x20 a demo's, 0x10 another); whether the
// controllers are known (loaded with config.dat when set).
constexpr u32 kCommandFlags = 0x55eb2e;
constexpr u8 kDemoCommand = 0x20, kOtherCommand = 0x10;
constexpr u32 kControllersKnown = 0x55b038;
// The sine's quarter wave.
constexpr u32 kQuarterWave = 0x5672ac;
// A random byte the game keeps, made with the seed.
constexpr u32 kRandomByte = 0x57126b;
// The game's functions are called as C++: the other typed files' (a car's id
// made, its name, its index by id, the controllers loaded, the frames' log
// written and read, the controls made afresh, the random numbers seeded, a
// file there, loaded and loaded quietly, a block's size, the game's memory,
// EA's handles opened, closed, read and written, the directory, the
// runtime's, the language's text, the tasks run, Error), and the menus'.
// Is3DSoundAvailable (native_game.cpp's ea::threeDSoundAvailable), called as C++.

using App = nfs::App;

/* Where an Error is from, as the code sets it. */
void where(App* app, u32 file, u32 function, u32 line)
{
    put(app, kWhereFile, file);
    put(app, kWhereFunction, function);
    put(app, kWhereLine, line);
}

/* The words of `words` from the `first`'th on, as the formatted ones take the rest. */
arena::Words wordsFrom(std::initializer_list<u32> words, std::size_t first)
{
    arena::Words rest({});
    std::size_t i = 0;
    for (const u32 word : words)
        if (i++ >= first && rest.count < arena::Words::kMost)
            rest.word[rest.count++] = word;
    return rest;
}

/* The language's text (port_text's 0x4d1850) of `id`, `handed` the value the call is handed
 * beside it. */
u32 languageText(App* app, u32 id, u32 handed)
{
    return port::text::lineText(app, std::int32_t(id), handed);
}

/* The tasks due run (the port's 0x4e7630) with 0. */
void runTasks(App* app)
{
    port::stream::runDueTasks(app, 0u);
}

/* Error (0x401010, cdecl) from `function` of `file` at `line` -- where it is from set first --
 * its format and words handed. */
void error(App* app, u32 file, u32 function, u32 line, std::initializer_list<u32> words)
{
    where(app, file, function, line);
    arena::Words rest({});
    for (const u32* word = words.begin() + 1; word < words.end(); ++word)
        rest.word[rest.count++] = *word;
    ea::error(app, *words.begin(), rest);
}

/* The big-endian number of `bytes` (2 to 4) at `address`. */
u32 bigEndianAt(App* app, u32 address, u32 bytes)
{
    const u32 word = at(app, address);
    const u32 swapped = word >> 24 | (word >> 8 & 0xff00) | (word << 8 & 0xff0000) | word << 24;
    return swapped >> ((0x20 - 8 * bytes) & 0x1f);
}

/* The length of the string at `text`, as strlen. */
u32 lengthOf(App* app, u32 text)
{
    u32 length = 0;
    while (byte(app, text + length) != 0)
        ++length;
    return length;
}

/* The string at `from` copied to `to`, its ending too. */
void copyText(App* app, u32 to, u32 from)
{
    for (u32 i = 0;; ++i)
    {
        const u8 c = placeAt<u8>(app, from + i);  // either may be a player's name in the settings
        placeAt<u8>(app, to + i) = c;
        if (c == 0)
            return;
    }
}

// The flags loadFile and loadFileQuietly are handed here.
constexpr u32 kLoadFlags = 0x10;

/* fileExists (0x4e0e60): whether the file named `name` is there. */
bool fileExists(App* app, u32 name)
{
    return ea::fileThere(app, name);
}

bool fileExists(App* app, const char* name)
{
    return ea::host::fileThere(app, name);
}

/* loadFile (0x4e0ec0): the file named `name` loaded whole into a block, 0 if
 * it is not. */
u32 loadFile(App* app, u32 name, u32 flags)
{
    return ea::loadWhole(app, name, flags);
}

u32 loadFile(App* app, const char* name, u32 flags)
{
    return ea::host::loadWhole(app, name, flags);
}

/* loadFileQuietly (0x4e0fe0): loadFile without the complaint at a missing file. */
u32 loadQuietly(App* app, const char* name, u32 flags)
{
    return ea::host::loadQuietly(app, name, flags);
}

/* The memory's block allocated (0x4e1620), named. */
u32 allocate(App* app, u32 name, u32 bytes, u32 flags)
{
    return ea::reserved(app, name, bytes, flags);
}

/* The memory's block freed (0x4e1890). */
u32 freeBlock(App* app, u32 block)
{
    return ea::purgeBlock(app, block);
}

/* The size asked for of the block `block` (0x4e15d0). */
u32 blockSize(App* app, u32 block)
{
    return ea::askedSize(app, block);
}

/* EA's closehandle (0x4e2da0): the handle `handle` closed. */
u32 closeHandle(App* app, u32 handle)
{
    return ea::closeChecked(app, handle);
}

/* EA's readhandle (0x4e2de0): `count` bytes of the handle `handle` read to `to`. */
u32 readHandle(App* app, u32 handle, u32 to, u32 count)
{
    return ea::readChecked(app, handle, to, count);
}

/* EA's openhandle (0x4e28d0): the file named `name` opened to read, its handle and the two words
 * the open gives to the three. */
u32 openHandle(App* app, const char* name, u32* handle, u32* where, u32* size)
{
    return ea::host::openedToRead(app, name, handle, where, size);
}

/* savefileadr (0x4eeae0): `count` bytes at `bytes` written to the file named `name`; how many
 * back. */
u32 saveFile(App* app, u32 name, u32 bytes, u32 count)
{
    return load::blockSaved(app, name, bytes, count);
}

u32 saveFile(App* app, const char* name, u32 bytes, u32 count)
{
    return load::host::blockSaved(app, name, bytes, count);
}

/* sprintf (0x4df690, cdecl): its words, the buffer first. */
void print(App* app, std::initializer_list<u32> words)
{
    const u32* const word = words.begin();
    crt::sprintf(app, word[0], word[1], wordsFrom(words, 2));
}

/* sprintf (0x4df690) into a buffer of this file's own: the text of `format` with `words` (the
 * arguments after the buffer and the format). */
std::string printed(App* app, u32 format, std::initializer_list<u32> words)
{
    std::string text = crt::host::format(app, format, wordsFrom(words, 0));
    return text;
}

// The kinds of race a replay may be of, and the language's text naming each
// (the switch's table at 0x446050); the tracks' texts from 0x66 on, the
// laps' 5; the last track; the replay's cars' records' length.
constexpr u32 kRaceKinds = 4;
constexpr u32 kKindTexts[kRaceKinds] = {0xd5, 0xd6, 0xd7, 0xdc};
constexpr u32 kTrackTexts = 0x66, kLapsText = 5, kLastTrack = 8, kReplayCarBytes = 0x6c;

/* What the replays' screen shows of the replay named `name` (an empty name
 * made replay.rp3 first): loaded whole (loadFileQuietly), and if its track
 * (0 to 8) and kind of race are known and it checks out (0x478090,
 * 0x478100), its track's name, its laps, its kind of race and its player's
 * car's name printed into the screen's four lines (0x558d0c on); then freed.
 * What free gives back -- or fileExists' or loadFileQuietly's 0;
 *. */
u32 showReplayInfo(App* app, const char* given)
{
    // sprintf's words past those handed are the frame's: the caller's
    // registers the thunk keeps where the code pushes them.
    const char* const name = given[0] == 0 ? arena::text(app, kReplayName) : given;
    const bool there = fileExists(app, name);
    if (!there)
        return 0;
    const u32 replay = loadQuietly(app, name, kLoadFlags);
    if (replay == 0)
        return replay;
    const s32 track = s32(at(app, replay + kReplayTrack));
    const u32 kind = at(app, replay + kReplayKind);
    const u32 kindText = kind < kRaceKinds ? kKindTexts[kind] : 0xffffffff;
    if (track <= s32(kLastTrack) && track >= 0 && s32(kindText) > 0)
    {
        const u32 valid = frontend::raceloading::savedResolvePlayers(app, replay);
        if (valid != 0)
        {
            const u32 checked = frontend::raceloading::savedResolveEntries(app, replay);
            if (checked != 0)
            {
                const u32 player = at(app, replay + kReplayPlayer);
                const u32 car = at(app, replay + player * kReplayCarBytes + kReplayCars);
                // The language's text, the replay handed beside the line.
                const auto text = [&](u32 id) { return languageText(app, id, replay); };
                const u32 trackName = text(u32(track) + kTrackTexts);
                print(app, {kReplayTrackLine, kPercentS, trackName});
                const u32 laps = text(kLapsText);
                print(app, {kReplayLapsLine, kLapsFormat, at(app, replay + kReplayLaps), laps});
                const u32 kindName = text(kindText);
                print(app, {kReplayKindLine, kPercentS, kindName});
                const u32 carName = nameOf(app, car);
                print(app, {kReplayCarLine, kPercentS, carName});
            }
        }
    }
    return freeBlock(app, replay);
}

/* A file kept in the replays' folder: `from` (fileExists, loadFile) written
 * as "<the replays' folder><name>.<extension>" (sprintf'd; savefileadr) and
 * freed.  1 if it was there and is written, else 0. */
u32 keepAs(App* app, u32 name, u32 extension, u32 from)
{
    const std::string path = printed(app, kKeptFormat, {kReplayFolder, name, extension});
    const bool there = fileExists(app, from);
    if (!there)
        return 0;
    const u32 block = loadFile(app, from, kLoadFlags);
    if (block == 0)
        return block;
    const u32 size = blockSize(app, block);
    const u32 written = saveFile(app, path.c_str(), block, size);
    freeBlock(app, block);
    return written != 0 ? 1 : 0;
}

u32 saveSettings(App* app);

/* A replay picked from the list made the race's replay and loaded: an empty
 * name is the last race's (replay.rp3 itself); another file's loaded whole
 * (loadFileQuietly), replay.rp3 written anew from it (savefileadr).  Then
 * config.dat saved (saveSettings) and the replay loaded (0x4bcb00).  1 if it was. */
u32 loadKept(App* app, const char* name)
{
    if (name[0] != 0)
    {
        const u32 replay = loadQuietly(app, name, kLoadFlags);
        if (replay == 0)
            return 0;
        const u32 size = blockSize(app, replay);
        const u32 written = saveFile(app, kReplayName, replay, size);
        freeBlock(app, replay);
        if (written == 0)
            return 0;
    }
    saveSettings(app);
    const u32 loaded = frontend::raceloading::readReplayKeepingSettings(app);
    return loaded != 0 ? 1 : 0;
}

}  // namespace

/* 0x446780: the ghost (ghost.gst) kept as "<name>.gst" in the replays'
 * folder (keepAs).  Called through the menus' table at 0x447a30. */
u32 ghostKeptAs(App* app, u32 name)
{
    return keepAs(app, name, kGhostExtension, kGhostName);
}

/* 0x446a10: the last race's replay (replay.rp3) kept as "<name>.rp3" in
 * the replays' folder (keepAs).  Called through the menus' table at
 * 0x447a30. */
u32 replayKeptAs(App* app, u32 name)
{
    return keepAs(app, name, kReplayExtension, kReplayName);
}

namespace
{

// The replays' list's menu record: its entries' count, the one chosen, its
// block; the language's text for the last race's entry.
constexpr u32 kListCount = 0x48, kListChosen = 0x4c, kListBlock = 0x70, kLastRaceText = 0x143;

/* The name at `name` cut at its first '.' -- with none, byte 0 of the
 * arena's memory cleared instead, as the code does. */
void cutAtDot(App* app, u32 name)
{
    u32 dot = name;
    while (byte(app, dot) != '.')
    {
        if (byte(app, dot) == 0)
        {
            dot = 0;
            break;
        }
        ++dot;
    }
    putByte(app, dot, 0);
}

/* The replays' list (the menu's record `list`) made of the files of
 * `extension` in the replays' folder: its block made anew (200 entries of
 * 8 bytes -- a name's address and a byte -- then the names), the last
 * race's first ("rp3" and replay.rp3 there: the language's text 0x143), then
 * each file found (findfirst on "*.<extension>" sprintf'd, findnext; its
 * name cut at its '.') while there is room; the count and the one chosen
 * kept within it.  The directory as it was after: what chdir gives back. */
u32 listReplayFiles(App* app, u32 list, u32 extension)
{
    const u32 old = at(app, list + kListBlock);
    if (old != 0)
    {
        freeBlock(app, old);
        put(app, list + kListBlock, 0);
    }
    put(app, list + kListCount, kListEntries);
    const u32 block = allocate(app, kNoName, kListBytes, 0);
    put(app, list + kListBlock, block);
    const u32 entriesEnd = at(app, list + kListCount) * 8 + at(app, list + kListBlock);
    const u32 namesEnd = entriesEnd + kListNamesEnd;
    u32 name = entriesEnd + 8;
    u32 count = 0;
    // The count'th entry: the name's address, and its byte cleared.
    const auto enter = [&] {
        put(app, at(app, list + kListBlock) + count * 8, name);
        putByte(app, at(app, list + kListBlock) + count * 8 + 4, 0);
    };
    const u32 other = crt::strcmp(app, extension, kReplayExtension);
    if (other == 0)
    {
        const bool there = fileExists(app, kReplayName);
        if (there)
        {
            // The language's text of the last race's entry.
            const auto lastRace = [&] { return languageText(app, kLastRaceText, kReplayExtension); };
            const u32 text = lastRace();
            copyText(app, name, text);
            enter();
            const u32 again = lastRace();
            name += lengthOf(app, again) + 1;
            count = 1;
        }
    }
    std::string directory;
    ea::host::currentDirectory(app, directory);
    crt::chdir(app, kReplayFolder);
    const std::string pattern = printed(app, kAllOfKind, {extension});
    u32 found = frontend::appfiles::host::findFirstFile(app, pattern.c_str());
    if (found != 0)
    {
        enter();
        cutAtDot(app, found);
        copyText(app, name, found);
        for (;;)
        {
            name += lengthOf(app, found) + 1;
            ++count;
            if (s32(count) >= s32(kListEntries))
                break;
            found = frontend::appfiles::findNextFile(app);
            if (found == 0)
                break;
            enter();
            cutAtDot(app, found);
            if (name + lengthOf(app, found) >= namesEnd)
                break;
            copyText(app, name, found);
        }
    }
    put(app, list + kListCount, count);
    if (count != 0)
    {
        if (s32(at(app, list + kListCount)) <= s32(at(app, list + kListChosen)))
            put(app, list + kListChosen, at(app, list + kListCount) - 1);
        if (s32(at(app, list + kListChosen)) < 0)
            put(app, list + kListChosen, 0);
    }
    else
        put(app, list + kListChosen, 0);
    return crt::host::chdir(app, directory.c_str());
}

}  // namespace

namespace
{

// Where the records' two parts are in the table; chmod's mode making
// records.dat writable (S_IREAD | S_IWRITE).
constexpr u32 kRecordsFirstAt = 0x16e0, kRecordsSecondAt = 4, kWritable = 0x180;

/* records.dat ("<[0x7a2fb4]>records.dat", sprintf'd) loaded, if it is not
 * already ([0x559408]): kept if it is whole -- an empty or a short file would
 * be read past its end -- and its first word is the version (0x10), else
 * freed; none kept, a table made empty (0x4197c bytes, the version first).
 * Its two parts' addresses to 0x55940c and 0x559410. */
void loadRecordsTable(App* app)
{
    if (at(app, kRecords) != 0)
        return;
    const std::string path = printed(app, kRecordsFormat, {kRecordsFolder});
    const bool there = fileExists(app, path.c_str());
    if (there)
    {
        // Loaded with flags 0.
        const u32 table = loadFile(app, path.c_str(), 0);
        const u32 bytes = table != 0 ? blockSize(app, table) : 0;
        if (bytes >= kRecordsBytes && at(app, table) == kRecordsVersion)
            put(app, kRecords, table);
        else
        {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "%s, %u bytes, is no records' table: an empty one made",
                        path.c_str(), unsigned(bytes));
            if (table != 0)
                freeBlock(app, table);
        }
    }
    if (at(app, kRecords) == 0)
    {
        const u32 table = allocate(app, kRecordsBlockName, kRecordsBytes, 0);
        put(app, kRecords, table);
        ea::clearBytes(app, table, kRecordsBytes);
        put(app, at(app, kRecords), kRecordsVersion);
    }
    const u32 table = at(app, kRecords);
    put(app, kRecordsFirst, table + kRecordsFirstAt);
    put(app, kRecordsSecond, table + kRecordsSecondAt);
}

/* The records' table, if loaded, freed. */
void freeRecordsTable(App* app)
{
    if (at(app, kRecords) == 0)
        return;
    freeBlock(app, at(app, kRecords));
    put(app, kRecords, 0);
}

/* The records' table, if loaded, saved as records.dat (sprintf'd; made
 * writable first if it is there; savefileadr) and freed.  The length of the
 * path printed (0 when no table was loaded, or it was not saved: it stays then,
 * for the next save to try again). */
u32 saveRecordsTable(App* app)
{
    if (at(app, kRecords) == 0)
        return 0;
    const std::string path = printed(app, kRecordsFormat, {kRecordsFolder});
    const bool there = fileExists(app, path.c_str());
    if (there)
        crt::host::chmod(app, path.c_str(), kWritable);
    if (saveFile(app, path.c_str(), at(app, kRecords), kRecordsBytes) == 0)
        return 0;
    freeRecordsTable(app);
    return u32(path.size());
}

}  // namespace

namespace
{

constexpr u32 kLanguages = 6;

/* The language ([0x6fbb4c]) from its name at 0x7a2634 -- english, german,
 * french, spanish, italian, swedish (the names 8 bytes apart at 0x53afd8): 0
 * to 5 -- left as it is for another name.  The last strcmp's difference back. */
u32 pickLanguage(App* app)
{
    u32 difference = 0;
    for (u32 language = 0; language < kLanguages; ++language)
    {
        const u32 d = crt::strcmp(app, kLanguageNames + 8 * language, kLanguageName);
        difference = d;
        if (difference == 0)
            gameSettings(app).language = language;
    }
    return difference;
}

/* The camera's four views chosen (0x6fbba8 on) made the race's view numbers
 * (0x6fbbc0 on): each the signed word at 0x55629e by the view chosen (the
 * dword below it read, its high half taken).  The last back. */
u32 cameraViewsFromChosen(App* app)
{
    u32 view = 0;
    for (std::size_t i = 0; i < 4; ++i)
    {
        view = u32(s32(at(app, gameSettings(app).cameraViewsChosen[i] * 2 + kViewNumbers)) >> 16);
        gameSettings(app).cameraViews[i] = view;
    }
    return view;
}

}  // namespace

namespace
{

// What the defaults copy: the 8 bytes after config.dat's length, and a car's
// tuning (7 floats).
constexpr u32 kDefaultHead = 0x55e8b8, kDefaultTuning = 0x55d024, kTuningWords = 7;
// A player's car list's length (makeCarId and the first car's index).
constexpr u32 kCarListLength = 0x13;
// The players' controls' force feedback's defaults: the collisions', the
// road's and its grip's, the engine's.
constexpr u32 kForceDefault = 0x64, kForceEngineDefault = 0x32;

/* A word's low half sign-extended, as the code reads one: a dword two bytes
 * below it, its high half taken (sar 16). */
u32 lowHalf(u32 word)
{
    return u32(s32(word << 16) >> 16);
}

/* config.dat's settings made afresh, its defaults: the record cleared
 * (memset), its length first and the 8 bytes at 0x55e8b8 after it; the race
 * (one player, no replay, a random seed), the camera's views
 * (cameraViewsFromChosen), the screen's size and depth (0x4cef00 and
 * 0x4cf160, handed the track's and the laps' words, as the code hands them),
 * the two cars' lists (0x438ad0, 0x439990), the language (pickLanguage) and
 * the speedometer it sets, the sound's volumes and 3D, the game's options,
 * the two players' colours and tuning, the controls (0x4904f0, each player),
 * and what a demo's command line sets; the controls' menus told (0x485880).
 * With the port's change of the port's track detail change in it: View Distance
 * starts Full. */
void makeDefaultSettings(App* app)
{
    // At the code's depth: Error, which a callee may raise, sees where.
    GameSettings& settings = gameSettings(app);
    crt::memset(
                                            app, SETTINGS_ADDRESS(fileSize), 0u, kConfigBytes);
    settings.fileSize = kConfigBytes;
    settings.defaultsStamp[0] = at(app, kDefaultHead);
    settings.defaultsStamp[1] = at(app, kDefaultHead + 4);
    const u32 seed = frontend::appwindow::tickCount(app);
    settings.raceSeed = seed;
    settings.unlockedAll = 0;
    settings.unlockedCars = 0;
    settings.replayMode = 0;
    settings.playMode = 0;
    settings.raceType = 0;
    settings.cameraViewsChosen[0] = 1;
    settings.cameraViewsChosen[2] = 3;
    const u32 track = lowHalf(settings.track);
    settings.cameraViewsChosen[3] = 0;
    settings.cameraViewsChosen[1] = 2;
    const u32 width = frontend::menuscreens::recordsHolder(app, track);
    settings.recordsHolder = lowHalf(width);
    cameraViewsFromChosen(app);
    settings.laps = 2;
    settings.backwards = 0;
    settings.mirrored = 0;
    settings.night = 0;
    settings.weather = 0;
    settings.seriesRace = 0;
    for (const std::size_t i : {0, 5, 2, 3, 4, 1})
        settings.chosenOptions[i] = 0;
    settings.track = 0;
    settings.seriesVariant = 0;
    const u32 laps = lowHalf(settings.laps);
    settings.unknown19ac = 1;
    settings.pursuitOption = 1;
    const u32 depth = frontend::menuwidgets::lapsToOption(app, laps);
    settings.lapsClass = lowHalf(depth);
    makeId(app, arena::memory(app, u32(SETTINGS_ADDRESS(players[0].carId))), kCarListLength);
    const u32 first = placeById(app, arena::memory(app, u32(SETTINGS_ADDRESS(players[0].carId))));
    settings.players[0].car = first;
    settings.players[0].unknown1c = 0;
    settings.players[0].transmission = 1;
    makeId(app, arena::memory(app, u32(SETTINGS_ADDRESS(players[1].carId))), kCarListLength);
    const u32 second = placeById(app, arena::memory(app, u32(SETTINGS_ADDRESS(players[1].carId))));
    settings.players[1].car = second;
    settings.players[1].unknown1c = 0;
    settings.opponentClass = 2;
    settings.trafficLevel = 2;
    settings.noTraffic = 0;
    settings.players[1].transmission = 1;
    pickLanguage(app);
    // The speedometer: English's (0) in mph, another language's in km/h.
    const u32 speedometer = settings.language == 0 ? 1 : 3;
    for (const std::size_t i : {2, 4, 1, 3, 5, 0})
        settings.hud[i].speedometerForm = speedometer;
    settings.menuMusicVolume = 0x64;
    settings.raceMusicVolume = 0x64;
    settings.effectsVolume = 0x64;
    settings.speechVolume = 0x7f;
    settings.engineVolume = 0x64;
    settings.soundRateKind = 1;
    settings.soundFlag98 = 1;
    settings.musicMode = 2;
    settings.menuMusicAsked = 0;
    settings.soundSurround = 0;
    const u32 threeD = ea::threeDSoundAvailable(app);
    settings.soundSetup = threeD != 0 ? 3 : 0;
    settings.feedKeys[0] = 1;
    settings.feedKeys[1] = 2;
    settings.feedKeys[2] = 3;
    settings.setting504 = 3;
    settings.deviceCount = 0;
    settings.forceDeviceCount = 0;
    settings.unknown1868 = 2;
    settings.screenMode = 0;
    settings.viewDistance = 0;  // the port's (the port's track detail change): View Distance Full, was Far (1)
    settings.detailLevel = 0;
    settings.useSpecular = 1;
    settings.useLights = 1;
    settings.skyDetail = 0;
    settings.effectsLevel = 0;
    settings.portPictureMark = GameSettings::kPictureMark;  // port: Shading at Auto, Mipmaps off
    settings.portShading = 0;
    settings.portMipmaps = 0;
    settings.projectedText = 1;
    settings.detailFlagFc = 1;
    settings.comPort = 0;
    settings.chosenModem = 0;
    settings.networkLobby = 0;
    settings.networkGame = 0;
    settings.players[0].colour[3] = 0x7f;
    settings.screenWidth = nfs3hp::kAutoFullMark;  // port: Auto at 1.00 (screen_shapes.h); the game's 640
    settings.viewAngle = 0;
    settings.players[1].colour[0] = 0xf;
    settings.players[1].colour[3] = 0x7f;
    settings.players[0].name[0] = 0;
    settings.players[1].colour[1] = 0;
    settings.players[1].colour[2] = 0;
    settings.players[1].name[0] = 0;
    settings.players[0].colour[0] = 0;
    settings.players[0].colour[1] = 0;
    settings.players[0].colour[2] = 0;
    for (u32 i = 0; i < kTuningWords; ++i)
        settingsAt<u32>(app, SETTINGS_ADDRESS(players[0].tuning) + i * 4) = at(app, kDefaultTuning + i * 4);
    for (u32 i = 0; i < kTuningWords; ++i)
        settingsAt<u32>(app, SETTINGS_ADDRESS(players[1].tuning) + i * 4) = at(app, kDefaultTuning + i * 4);
    copyText(app, SETTINGS_ADDRESS(phoneNumber), kConfigBlockName);
    // The language checked against the game's mode (0x472230) does nothing.
    controls::defaultSets(app, u32(0));
    controls::defaultSets(app, u32(1));
    const u8 command = byte(app, kCommandFlags);
    settings.forceCollision = kForceDefault;
    settings.forceRoad = kForceDefault;
    settings.forceEngine = kForceEngineDefault;
    settings.forceRoadGrip = kForceDefault;
    settings.forceBodyRoll = 0;
    if ((command & kDemoCommand) != 0)
    {
        settings.seriesVariant = 0;
        settings.noTraffic = 0;
        settings.laps = 1;
        const u32 demoLaps = lowHalf(settings.laps);
        settings.raceType = 3;
        settings.track = 3;
        const u32 demoDepth =
            frontend::menuwidgets::lapsToOption(app, demoLaps);
        settings.opponentClass = 2;
        settings.lapsClass = lowHalf(demoDepth);
    }
    else if ((command & kOtherCommand) != 0)
    {
        settings.seriesVariant = 0;
        settings.raceType = 0;
        settings.track = 3;
    }
    frontend::simcameras::hudDefaults(app);
}

}  // namespace

namespace
{

// config.dat not to be saved, when set; the copy's word cleared before it is.
constexpr u32 kConfigNotSaved = 0x55e88c, kConfigCleared = 0x1860;

// The settings as config.dat was last read or saved -- or was to be saved, so that configSavedIfChanged does
// not try the same ones over and over on a full phone; as it last saw them, and since when (SDL's
// milliseconds); how long they stand still before it saves them, for a slider held changes them all the time.
GameSettings s_savedSettings, s_seenSettings;
nfs::u64 s_seenSince = 0;
constexpr nfs::u64 kSettledMs = 500;

/* The settings to compare: without the race's seed, a new one each time the menus open, and how far the race
 * has come, another at every pause. */
GameSettings comparedSettings(App* app)
{
    GameSettings settings = gameSettings(app);
    settings.raceSeed = 0;
    settings.lastTickRaced = 0;
    return settings;
}

/* config.dat saved: a copy of the settings (allocated), its +0x1860
 * cleared, written as "<[0x7a3034]>config.dat" (sprintf'd; savefileadr) and
 * freed -- unless the game runs from a demo's command line, a replay is
 * shown, there is no room for it (0x4516a0), or [0x55e88c] says not to.  0
 * when it ran from a demo's command line or a replay is shown, the room's
 * answer when it did not save, else the length of the path printed. */
u32 saveSettings(App* app)
{
    if ((byte(app, kCommandFlags) & kDemoCommand) != 0 || gameSettings(app).replayMode != 0)
        return 0;
    const u32 room = frontend::raceloading::diskHasRoom(app, kConfigBytes);
    if (room == 0 || at(app, kConfigNotSaved) != 0)
        return room;
    const u32 copy = allocate(app, kConfigBlockName, kConfigBytes, 0);
    for (u32 i = 0; i < kConfigBytes; i += 4)
        put(app, copy + i, settingsAt<u32>(app, SETTINGS_ADDRESS(fileSize) + i));
    put(app, copy + kConfigCleared, 0);
    s_savedSettings = comparedSettings(app);
    const std::string path = printed(app, kConfigFormat, {kSaveFolder});
    saveFile(app, path.c_str(), copy, kConfigBytes);
    freeBlock(app, copy);
    return u32(path.size());
}

/* The last write time of the file named `name` into the two words at `to`.
 * The port keeps no times for files: every file's is 0, as is one's that is
 * not there (the code's _lopen takes HFILE_ERROR for a file). */
void writeTimeOf(const char* name, u32 (&to)[2])
{
    NFS2_USE(name);
    to[0] = 0;
    to[1] = 0;
}

}  // namespace

/* 1 if the file named `name` was written before the one named `other`
 * (writeTimeOf each, the first's earlier), else 0. */
u32 host::writtenBefore(App* app, const char* name, const char* other)
{
    NFS2_USE(app);
    u32 first[2], second[2];
    writeTimeOf(name, first);
    writeTimeOf(other, second);
    const auto time = [](const u32 (&words)[2]) { return nfs::u64(words[1]) << 32 | words[0]; };
    return time(first) < time(second) ? 1 : 0;
}

u32 writtenBefore(App* app, u32 name, u32 other)
{
    return host::writtenBefore(app, arena::text(app, name), arena::text(app, other));
}

namespace
{

// nfs3.exe's path's room (GetModuleFileNameA); the allocation's flags for
// config.dat's block; the effects' volume as the sound has it.
constexpr u32 kConfigBlockFlags = 0x10, kEffectsVolumeNow = 0x552920;
// The race's kind a demo runs.
constexpr u32 kDemoRaceType = 3;

/* config.dat loaded at the start ("<[0x7a3034]>config.dat", sprintf'd;
 * opened unless the game runs from a demo's command line, its handle and the
 * open's two words its own): read into a block and copied over the settings
 * if it is 0x20f0 bytes and not older than nfs3.exe (writtenBefore), the
 * sound's volume taken from it; else closed and deleted (an old one), and the
 * settings made afresh (makeDefaultSettings), [0x67900c] set -- as for
 * another length or another version.  Then the race's kind for a demo or the
 * other command line, the random seed and byte, the language, the detail
 * ([0x6fbb54], 0x4b62a0), and the controllers (0x472b60) if they are known.
 *. */
void loadSettings(App* app)
{
    GameSettings& settings = gameSettings(app);
    u32 where = 0, handle = 0, size = 0;  // size: the open writes it whenever it runs, and it is read only after one
    // The game's executable's path, C:\ and its name.
    const std::string exe = os::kProgramPath;
    const std::string path = printed(app, kConfigFormat, {kSaveFolder});
    runTasks(app);
    if ((byte(app, kCommandFlags) & kDemoCommand) == 0)
    {
        const bool there = fileExists(app, path.c_str());
        if (there)
            openHandle(app, path.c_str(), &handle, &where, &size);
    }
    runTasks(app);
    const auto makeAfresh = [&] {
        put(app, kConfigMadeAfresh, 1);
        makeDefaultSettings(app);
    };
    if (handle == 0)
        makeAfresh();
    else
    {
        const u32 bytes = size;
        u32 older = 1;
        if (bytes == kConfigBytes)
        {
            const u32 o =
                host::writtenBefore(app, path.c_str(), exe.c_str());
            older = o;
        }
        if (older != 0)
        {
            put(app, kConfigMadeAfresh, 1);
            closeHandle(app, handle);
            crt::host::unlink(app, path.c_str());
            makeDefaultSettings(app);
        }
        else
        {
            put(app, kConfigMadeAfresh, 0);
            const u32 block = allocate(app, kConfigBlockName, size, kConfigBlockFlags);
            readHandle(app, handle, block, size);
            closeHandle(app, handle);
            for (u32 i = 0; i < kConfigBytes; i += 4)
                settingsAt<u32>(app, SETTINGS_ADDRESS(fileSize) + i) = at(app, block + i);
            freeBlock(app, block);
            put(app, kEffectsVolumeNow, settings.effectsVolume);
        }
    }
    // Another length, or another version: made afresh too.
    if (settings.fileSize != kConfigBytes)
        makeAfresh();
    if (at(app, kGameVersion) != settings.configVersion)
        put(app, kConfigMadeAfresh, 1);
    const u8 command = byte(app, kCommandFlags);
    if ((command & kDemoCommand) != 0)
        settings.raceType = kDemoRaceType;
    else if ((command & kOtherCommand) != 0)
        settings.raceType = 0;
    const u32 seed = frontend::appwindow::tickCount(app);
    settings.raceSeed = seed;
    const u32 random = frontend::appwindow::tickCount(app);
    putByte(app, kRandomByte, u8(random));
    ea::randomSeeded(app, settings.raceSeed);
    pickLanguage(app);
    settings.networkGame = 0;
    const u32 remote = frontend::gamesession::installIsRemote(app);
    settings.installIsRemote = remote;
    if (at(app, kControllersKnown) != 0)
    {
        controls::loadDevices(app);
        put(app, kControllersKnown, 0);
    }
    settings.pictureChecked();  // port: a file of the disc's, or of an earlier build, has none
    s_savedSettings = comparedSettings(app);
}

}  // namespace

namespace
{

// The replay read for showing, if any (cleared when replay.rp3 is not
// there); the seed a replay keeps, and the race's frames, its seed when no
// replay was read; whether the frames' log is kept (1); the replay's version.
constexpr u32 kReplayRead = 0x7cda58, kReplaySeedKept = 0x55fe40, kRaceFrames = 0x7d3684;
constexpr u32 kReplayLogKept = 0x55d000, kReplayVersion = 2;
bool s_replayNotSaved = false;  // port: the last race's replay could not be saved
// port: the mark of a replay whose record has the steering's flag of every tick (raceloop::replayCarTask), at the
// place in its head of a setting that is always 1 and that the game reads nowhere.
constexpr u32 kReplaySteering = kRaceReplay + u32(offsetof(GameSettings, unknown19ac));
constexpr u32 kSteeringNotKept = 1, kSteeringKept = 2;
bool s_replayKeepsSteering = false;  // port: the replay read last has the mark
// port: what ends the file of a race run at the Modern Patch's 64 bits (gamesession's RacePrecision), whose replay
// has to run at them too.  The PC game reads as far as the log, and nothing after it.
constexpr char kAt64BitsMark[8] = "NFSP64";
bool s_replayAt64Bits = false;  // port: the replay read last has it

/* The race just run saved as replay.rp3 (sprintf'd) -- if there was one
 * ([0x6fd3ac]), the race not a network's with its own players only, and no
 * network game on (0x4cf040): config.dat's settings copied to its head, its
 * version, whether the frames' log follows and the seed set, checksummed
 * (0x478010, 0x4781b0) and written (savefileadr); the log appended (0x477ac0),
 * and after it the port's mark of a race at 64 bits, to the file opened "rb+" --
 * not where the save failed, for an older replay stays there then.  The last
 * call's answer (0 when nothing was saved: the network answer when it excluded
 * the replay, the names' check when nothing is appended, fclose's otherwise). */
u32 saveReplayFile(App* app)
{
    const GameSettings& settings = gameSettings(app);
    s_replayNotSaved = false;
    if (settings.lastTickRaced == 0 || (s32(settings.playMode) > 1 && settings.networkGame != 0))
        return 0;
    const u32 network = frontend::menuscreens::postgameReplayExcluded(app);
    if (network != 0)
        return network;
    const std::string path = printed(app, kRaceReplayName, {});
    if (at(app, kReplayRead) == 0)
        put(app, kReplaySeedKept, at(app, kRaceFrames));
    for (u32 i = 0; i < kConfigBytes; i += 4)
        put(app, kRaceReplay + i, settingsAt<u32>(app, SETTINGS_ADDRESS(fileSize) + i));
    put(app, kRaceReplayVersion, kReplayVersion);
    put(app, kRaceReplayLogged, at(app, kReplayLogKept) == 1 ? 1 : 0);
    put(app, kRaceReplaySeed, at(app, kReplaySeedKept));
    put(app, kReplaySteering, kSteeringKept);  // port
    frontend::pause::checkSaveable(app, kRaceReplay);
    const u32 namesChecked = frontend::raceloading::savedNameEntries(app, kRaceReplay);
    if (saveFile(app, path.c_str(), kRaceReplay, kReplayBytes) == 0)
    {
        s_replayNotSaved = true;
        return 0;
    }
    const bool logged = at(app, kReplayLogKept) == 1;
    const bool at64Bits = nfs::ExtendedMode::s_on;  // the race's still: its session is not over yet
    if (!logged && !at64Bits)
        return namesChecked;
    const u32 file = crt::host::fopen(app, path.c_str(),
                                                                                    arena::text(app, kReadWrite));
    if (file == 0)
        return 0;
    if (logged)
        writeGhostTo(app, file, kReplayBytes);
    if (at64Bits)
    {
        crt::fseek(app, file, 0, 2);  // the file's end
        crt::host::fwrite(app, kAt64BitsMark, 1, sizeof kAt64BitsMark, file);
    }
    return crt::fclose(app, file);
}

/* replay.rp3 (sprintf'd) read into the race's replay (0x7a3e50) -- its
 * frames' log too (0x477b00) if it says one follows, and the port's mark after
 * them -- and checked (0x478090, 0x478100): 1 if it was there and checks out,
 * else 0 (and [0x7cda58] cleared when it is not there). */
u32 readReplayFile(App* app)
{
    s_replayKeepsSteering = false;
    s_replayAt64Bits = false;
    // The open's handle and the other two words it gives.
    u32 handle = 0, size, where = 0;
    const std::string path = printed(app, kRaceReplayName, {});
    openHandle(app, path.c_str(), &handle, &where, &size);
    const u32 file = handle;
    if (file == 0)
    {
        put(app, kReplayRead, 0);
        return 0;
    }
    readHandle(app, file, kRaceReplay, kReplayBytes);
    if (at(app, kRaceReplayLogged) != 0)
        readGhostFrom(app, file);
    char mark[sizeof kAt64BitsMark];
    s_replayAt64Bits = ea::host::readChecked(app, file, mark, sizeof mark) == sizeof mark
        && std::memcmp(mark, kAt64BitsMark, sizeof mark) == 0;
    closeHandle(app, file);
    const u32 valid = frontend::raceloading::savedResolvePlayers(app, kRaceReplay);
    const u32 checked = frontend::raceloading::savedResolveEntries(app, kRaceReplay);
    // port: the mark is kept here and taken out of the head, which becomes the settings: config.dat, and the
    // replays saved from them, are not to have it.
    s_replayKeepsSteering = at(app, kReplaySteering) == kSteeringKept;
    if (s_replayKeepsSteering)
        put(app, kReplaySteering, kSteeringNotKept);
    return valid != 0 && checked != 0 ? 1 : 0;
}

}  // namespace

namespace
{

// The two kinds of BIG archive, as typeofbigfile names them, and their marks:
// 0xc0fb's first two bytes, "BIGF" its first four.
constexpr u32 kBigC0fb = 1, kBigF = 2;
constexpr u32 kC0fbMark = 0xc0fb, kBigFMark = 0x42494746;
// Where each kind's entries start, and the bytes of an entry's offset and of
// its size (its name after them).
constexpr u32 kC0fbEntries = 6, kBigFEntries = 0x10, kC0fbNumber = 3, kBigFNumber = 4;

/* EA's typeofbigfile (cmn\locatbig.c): the kind of BIG archive at `archive`
 * -- kBigC0fb, kBigF, else 0; none at all, or not one, an Error while
 * [0x56440c] is set. */
u32 bigFileKind(App* app, u32 archive)
{
    if (archive == 0 && at(app, kErrorsFatal) != 0)
        error(app, kLocatbigC, kTypeOfBigFileName, 0x11, {kNoBigFile});
    if (bigEndianAt(app, archive, 2) == kC0fbMark)
        return kBigC0fb;
    if (bigEndianAt(app, archive, 4) == kBigFMark)
        return kBigF;
    if (at(app, kErrorsFatal) != 0)
        error(app, kLocatbigC, kTypeOfBigFileName, 0x21, {kNotBigFile, archive});
    return 0;
}

/* The length of the BIG archive's header -- 0xc0fb's 16-bit one at 2 and
 * its 4 bytes, BIGF's at 0xc -- or 0 if it is none. */
u32 bigHeaderBytes(App* app, u32 archive)
{
    const u32 kind = bigFileKind(app, archive);
    if (kind == kBigC0fb)
        return bigEndianAt(app, archive + 2, 2) + 4;
    if (kind == kBigF)
        return bigEndianAt(app, archive + 0xc, 4);
    return 0;
}

/* From the 0xc0fb entry at `entry` on, the first whose name's first four
 * letters are those at `name`, case aside (each or-ed with 0x20), or where
 * the walk reaches `end` (compared signed, as the code does).  A name's end
 * is looked for a dword at a time from its fifth byte, by (dword - 0x01010101)
 * & 0x80808080: a byte over 0x80 passes for an end too, and where none of the
 * dword's four is 0 the walk stops there, as the code's does. */
u32 skipToFourLetters(App* app, u32 entry, u32 end, const char* name)
{
    // The name's first four bytes (a shorter name's rest zero).
    char first[4] = {};
    std::strncpy(first, name, 4);
    u32 four;
    std::memcpy(&four, first, 4);
    const u32 letters = four | 0x20202020;
    const auto anEnd = [](u32 dword) { return (dword - 0x1010101) & 0x80808080; };
    while (s32(entry) < s32(end))
    {
        if ((at(app, entry + kC0fbEntries) | 0x20202020) == letters)
            break;
        u32 dword = entry + kC0fbEntries + 4;
        while (anEnd(at(app, dword)) == 0)
            dword += 4;
        u32 i = 0;
        while (i < 4 && byte(app, dword + i) != 0)
            ++i;
        entry = dword + (i < 4 ? i + 1 : 4);
        if (i == 4)
            break;
    }
    return entry;
}

}  // namespace

/* EA's findbigentry: the entry of the BIG archive named `name` (case aside;
 * 0xc0fb's names' first four letters looked at first), or with no name the
 * index'th: its offset to [offsetTo] and its size to [sizeTo] (either may be
 * 0), its name's address back -- 0, and the two 0, if there is none.
 *. */
BigEntry findEntry(App* app, u32 archive, u32 name, u32 index, u32 offsetTo,
                                  u32 sizeTo)
{
    return host::findEntry(app, archive, name, index, offsetTo != 0 ? &app->getMemory<u32>(offsetTo) : nullptr,
                           sizeTo != 0 ? &app->getMemory<u32>(sizeTo) : nullptr);
}

/* findEntry into host words (null for none). */
BigEntry host::findEntry(App* app, u32 archive, u32 name, u32 index, u32* offsetTo, u32* sizeTo)
{
    return host::findEntryNamed(app, archive, name != 0 ? arena::text(app, name) : nullptr, index, offsetTo,
                                sizeTo);
}

/* findEntry of the entry named by a host string (null for none: the index'th), into host words (null for none). */
BigEntry host::findEntryNamed(App* app, u32 archive, const char* name, u32 index, u32* offsetTo,
                              u32* sizeTo)
{
    const u32 header = bigHeaderBytes(app, archive);
    const u32 end = archive + header;
    const u32 kind = bigFileKind(app, archive);
    const auto none = [&] {
        if (offsetTo != nullptr)
            *offsetTo = 0;
        if (sizeTo != nullptr)
            *sizeTo = 0;
        return BigEntry{0};
    };
    if (kind != kBigC0fb && kind != kBigF)
        return none();
    const u32 number = kind == kBigC0fb ? kC0fbNumber : kBigFNumber;
    u32 entry = archive + (kind == kBigC0fb ? kC0fbEntries : kBigFEntries);
    if (entry >= end)
        return none();
    for (u32 counted = 0;; ++counted)
    {
        if (name != nullptr && kind == kBigC0fb)
            entry = skipToFourLetters(app, entry, end, name);
        bool match = name == nullptr && counted == index;
        if (name != nullptr)
        {
            const u32 difference = crt::host::stricmp(app, arena::text(app, entry + 2 * number), name);
            match = difference == 0;
        }
        if (match)
        {
            if (offsetTo != nullptr)
                *offsetTo = bigEndianAt(app, entry, number);
            if (sizeTo != nullptr)
                *sizeTo = bigEndianAt(app, entry + number, number);
            return BigEntry{entry + 2 * number};
        }
        entry += lengthOf(app, entry + 2 * number) + 2 * number + 1;
        if (entry >= end)
            return none();
    }
}

/* EA's locatebigentry: findEntry's, and an Error for an entry not found
 * while [0x56440c] is set. */
BigEntry locateEntry(App* app, u32 archive, u32 name, u32 index, u32 offsetTo,
                                    u32 sizeTo)
{
    const BigEntry found = findEntry(app, archive, name, index, offsetTo, sizeTo);
    if (found.name != 0 || at(app, kErrorsFatal) == 0)
        return found;
    if (name != 0)
    {
        error(app, kLocatbigC, kLocateBigEntryName, 0xef, {kEntryNotFound, name});
        return BigEntry{0};
    }
    error(app, kLocatbigC, kLocateBigEntryName, 0xf1, {kIndexNotFound, index});
    return BigEntry{0};
}

/* locateEntry of the entry named by a host string (null: the index'th), into host words (null for none).  The
 * Error's `%s` takes the name at an address, so a name goes into the arena for it. */
BigEntry host::locateEntryNamed(App* app, u32 archive, const char* name, u32 index, u32* offsetTo,
                                u32* sizeTo)
{
    const BigEntry found = host::findEntryNamed(app, archive, name, index, offsetTo, sizeTo);
    if (found.name != 0 || at(app, kErrorsFatal) == 0)
        return found;
    if (name != nullptr)
    {
        const arena::LocalText named(app, name);
        error(app, kLocatbigC, kLocateBigEntryName, 0xef, {kEntryNotFound, named.address()});
        return BigEntry{0};
    }
    error(app, kLocatbigC, kLocateBigEntryName, 0xf1, {kIndexNotFound, index});
    return BigEntry{0};
}

namespace
{

/* The player told that a file was not saved (the log names it): once while the game runs, for on a full
 * phone every save after it fails too. */
void tellNotSaved(App* app)
{
    static bool s_told = false;
    if (s_told)
        return;
    s_told = true;
    // The box waits for the player: the other threads, the sound's above all, run meanwhile.
    app->unlockContext();
    os::messageBox("The game could not save a file. The phone's storage may be full.\n\n"
                   "You can play on, but new settings, records and replays may be lost until there is free space.",
                   "File not saved", os::Box::warning);
    app->lockContext();
}

/* EA's savefileadr (cmn\savefile.c): `count` bytes at `bytes` made the file
 * named `name`; how many, 0 if it was not saved -- the file that was there is
 * kept then (but see File::replaceWith).  The code emptied that one first and ended the game with an Error
 * at a failure; the port's goes on, the player told while [0x56440c] is set. */
u32 saveBlock(App* app, const char* name, u32 bytes, u32 count)
{
    if (os::files::save(app, name, arena::memory(app, bytes), count))
        return count;
    if (at(app, kErrorsFatal) != 0)
        tellNotSaved(app);
    return 0;
}

/* `save`, savefileadr called directly, the player not told of a failure: [0x56440c]
 * cleared about it.  How many bytes it wrote. */
template <typename Save>
u32 savedQuietly(App* app, Save save)
{
    const u32 fatal = at(app, kErrorsFatal);
    put(app, kErrorsFatal, 0);
    const u32 written = save();
    put(app, kErrorsFatal, fatal);
    return written;
}

}  // namespace

/* savefileadr, a failure not told (savedQuietly). */
u32 saveBlockQuietly(App* app, u32 name, u32 bytes, u32 count)
{
    return savedQuietly(app, [&] { return saveFile(app, name, bytes, count); });
}

/* The same of a host string, savefileadr's host version called. */
u32 host::saveBlockQuietly(App* app, const char* name, u32 bytes, u32 count)
{
    return savedQuietly(app, [&] { return load::host::blockSaved(app, name, bytes, count); });
}

namespace
{

/* The quarter wave's entry (16.16) for the angle's 1024th `step`: its low
 * byte the entry, counted back from the quarter's end in an odd quarter (bit
 * 8), negated in the second half (bit 9). */
u32 quarterWaveAt(App* app, u32 step)
{
    const u32 index = (step >> 8 & 1) != 0 ? 0x100 - (step & 0xff) : step & 0xff;
    const u32 value = at(app, index * 4 + kQuarterWave);
    return (step >> 9 & 1) != 0 ? 0 - value : value;
}

/* The angle's 64th left over (0 to 63) times 2 pi in 0.16 (0x6487e), less
 * its low 9 bits: the step towards the next 1024th. */
s32 stepLeft(u32 angle)
{
    return s32(angle & 0x3f) * 0x6487e >> 9;
}

/* The wave's slope at `step` (its value a quarter on, a quarter back for the
 * cosine's) times the step left, as the code scales them (16.16 by 4, 0.16 by
 * 2^9, the product by 2^21): a 32-bit product, its overflow dropped. */
s32 slopeTimes(s32 slope, u32 angle)
{
    return s32(u32(slope >> 2) * u32(stepLeft(angle))) >> 21;
}

}  // namespace

/* The sine of the angle (0x10000 a turn), 16.16: the quarter wave's entry
 * for its 1024th, and the cosine's times the 64th left added. */
u32 sineOf(App* app, u32 angle)
{
    const u32 step = u32(s32(angle) >> 6);
    const u32 sine = quarterWaveAt(app, step);
    const u32 cosine = quarterWaveAt(app, step + 0x100);
    return u32(slopeTimes(s32(cosine), angle)) + sine;
}

/* The cosine of the angle, as sineOf: the quarter wave's entry a quarter on,
 * and the sine's times the 64th left taken off. */
u32 cosineOf(App* app, u32 angle)
{
    const u32 step = u32(s32(angle) >> 6);
    const u32 cosine = quarterWaveAt(app, step + 0x100);
    const u32 sine = quarterWaveAt(app, step);
    return u32(slopeTimes(s32(0 - sine), angle)) + cosine;
}

/* The typed cores of the thunks above, for callers that call them as C++ (native_load_saves.h). */
void recordsTableLoaded(App* app)
{
    loadRecordsTable(app);
}

u32 recordsTableSaved(App* app)
{
    return saveRecordsTable(app);
}

void recordsTableFreed(App* app)
{
    freeRecordsTable(app);
}

u32 keptReplayLoaded(App* app, const char* name)
{
    return loadKept(app, name);
}

u32 replayInfoShown(App* app, const char* name)
{
    return showReplayInfo(app, name);
}

u32 replaysListed(App* app, u32 list, u32 extension)
{
    return listReplayFiles(app, list, extension);
}

void configSaved(App* app)
{
    saveSettings(app);
}

void configSavedIfChanged(App* app, bool atOnce)
{
    // Not a replay's settings, nor a block that config.dat would be refused with.
    if (gameSettings(app).fileSize != kConfigBytes || gameSettings(app).replayMode != 0
        || at(app, kConfigNotSaved) != 0)
        return;
    const GameSettings now = comparedSettings(app);
    if (std::memcmp(&now, &s_savedSettings, sizeof now) == 0)
        return;
    if (atOnce)
    {
        saveSettings(app);
        return;
    }
    const nfs::u64 time = SDL_GetTicks();
    if (std::memcmp(&now, &s_seenSettings, sizeof now) != 0)
    {
        s_seenSettings = now;
        s_seenSince = time;
        return;
    }
    if (time - s_seenSince >= kSettledMs)
        saveSettings(app);
}

void configLoaded(App* app)
{
    loadSettings(app);
    controlsChanged();
}

bool replayNotSaved()
{
    return s_replayNotSaved;
}

void replaySaved(App* app)
{
    saveReplayFile(app);
}

u32 replayRead(App* app)
{
    return readReplayFile(app);
}

bool replayKeepsSteering()
{
    return s_replayKeepsSteering;
}

bool replayAt64Bits()
{
    return s_replayAt64Bits;
}

u32 cameraViewsSet(App* app)
{
    return cameraViewsFromChosen(app);
}

u32 bigFileKindOf(App* app, u32 archive)
{
    return bigFileKind(app, archive);
}

u32 blockSaved(App* app, u32 name, u32 bytes, u32 count)
{
    return saveBlock(app, arena::text(app, name), bytes, count);
}

u32 host::blockSaved(App* app, const char* name, u32 bytes, u32 count)
{
    return saveBlock(app, name, bytes, count);
}

}  // namespace load
}  // namespace nfs3hp
