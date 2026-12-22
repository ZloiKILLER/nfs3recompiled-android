#include "game_settings.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend_raceloading.h"
#include "native_game.h"
#include "native_arena.h"
#include "native_load_cardb.h"
#include "native_load_carmodels.h"
#include "native_load_saves.h"
#include "native_load_track.h"
#include "crt.h"
#include "port_menus.h"
#include "os_files.h"
#include "os_system.h"
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

/* The game's data: the cars' database, read from the carmodel folder (its
 * path at 0x7a28b4) a car's folder at a time.  The game's code calls each by the name it has here.
 *
 * The cars are a list (its head at 0x554f70) of records of 0x3a4 bytes: +0
 * the next, +4 the .FEC's texts (their count, a word; +8 the fedata read in,
 * +0xc its offsets at +0x2f), +0x10 the car's name, +0x110 and +0x210 its
 * folder's, +0x310 its files' prefix ("car"), +0x315 the fedata's first four
 * bytes, +0x31c its id (16 bytes: for the game's own cars a number below 50
 * and zeros), +0x32c and +0x378 the .FEC's two quads, +0x334 and +0x338 its
 * specs (car.viv's), +0x380 its flags (1 a bonus car, 2, 4, 8, 0x10 a police
 * car, 0x20 a Ferrari or a Mercedes, 0x40), +0x384 a nibble of the fedata's,
 * +0x388 its class (0xff none), +0x38c to +0x3a0 more of the fedata's.  A
 * record by its place in the list goes through a cache of 50 (0x5f3c00); the
 * count is kept at 0x5f3cc8, the last car loaded at 0x554f74.  A car's
 * fedata is its folder's fedata.<language> or the entry of that name in its
 * car.viv (the port's own: fedata.eng there where the language's is not); it
 * must be of version 9.  loadCarList reads every folder in, sorts
 * the list (ordinary cars by name, then the police's, then those of no
 * class, then the rest), makes the car menus' items and colours
 * (0x554fa8.., 0x555138..) and the classes' lists (0x5552d8..).  The folders
 * and files are walked with FindFirstFileA's handles at 0x554f78 (folders,
 * their data at 0x5f3ac0) and 0x554f7c (files, at 0x5f3980).
 *
 * Each is a typed function of its own: it leaves eax as the code does.  Its
 * locals are C++'s (paths in host buffers); the code's frame stays in the
 * arena (arena::Locals), only where a callee still takes an
 * address in it in the game's memory or where the code reads a word of it
 * nothing wrote.  The functions of this file that
 * walk the folders and files are
 * called as C++, as is every other function of the game's without a
 * typed core and Windows' through its imports -- and the typed ones the
 * headers declare (this file's carRecord, carFolder, carIsPolice,
 * loadCarList too), their answer left in eax as the code leaves it. */
namespace nfs3hp
{
namespace load
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using arena::putByte;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;
using App = nfs::App;

// The list and its records.
constexpr u32 kCarList = 0x554f70, kLastCar = 0x554f74, kCache = 0x5f3c00, kCount = 0x5f3cc8;
constexpr u32 kCursor = 0x5f3ccc, kRecordBytes = 0x3a4;
// The records' cache: 50 places, and the places' last.
constexpr u32 kCacheBytes = 0xc8, kLastCached = 0x31;
// A record's: its next, its texts (the count, the fedata, the offsets), its name, its folder (twice), its
// files' prefix, the fedata's first bytes, its id, the .FEC's quads, its specs, flags, nibble, class.
constexpr u32 kRecNext = 0, kRecTexts = 4, kRecFedata = 8, kRecOffsets = 0xc, kRecName = 0x10;
constexpr u32 kRecFolder = 0x110, kRecFolderToo = 0x210, kRecPrefix = 0x310, kRecHead = 0x315, kRecId = 0x31c;
constexpr u32 kRecFecFirst = 0x32c, kRecFecSecond = 0x378, kRecSpecsWord = 0x334, kRecSpecs = 0x338;
constexpr u32 kRecSpecsToo = 0x394, kRecFlags = 0x380, kRecNibble = 0x384, kRecClass = 0x388;
constexpr u32 kRecFedWord = 0x38c, kRecVersion = 0x38e, kRecFedBytes = 0x38f, kRecFedByte = 0x3a0;
// A record's flags, and the class of none.
constexpr u8 kBonus = 1, kFlag4 = 4, kAfterOthers = 8, kPolice = 0x10, kMaker = 0x20, kFlag40 = 0x40;
constexpr u32 kNoClass = 0xff;
// An id's bytes, and the numbers below which an id is one of the game's own cars.
constexpr u32 kIdBytes = 0x10, kGameCars = 0x32;
// The most cars read: 48 of the game's and the player's own besides Knockout, whose place is the end's in the menus'
// tables (49 places); and in all the cache's places, for the cars that came over the network.  Those are listed last,
// but a police car among the police's, before Knockout: the end's word may then fall on the next table's first.  Only
// the screen the race starts from is still drawn with such tables, as it closes, and shows its chosen car alone; they
// are made anew once those cars are gone (removeKeptCars).
constexpr u32 kMostOwnCars = 48, kMostCars = kLastCached + 1, kKnockoutId = 0x21;
// The fedata's: its version (9), its class, its nibble's word, its id, the texts' count and offsets.
constexpr u32 kFedVersion = 4, kFedClass = 0xa, kFedNibble = 0xc, kFedId = 0x18, kFedTextCount = 0x2d;
constexpr u32 kFedTextOffsets = 0x2f, kFedByte = 0x12, kFedWord = 0x16, kFedBytes = 0x28, kFedLastByte = 0x2c;
constexpr u32 kVersion = 9;
// The texts: the maker's first, the car's name third.
constexpr u32 kMakerText = 0, kNameText = 2;
// The folders' and files' walks: the handles, the find data, the names in it.
constexpr u32 kFolderFind = 0x554f78, kFileFind = 0x554f7c;
constexpr u32 kFolderData = 0x5f3ac0, kFolderName = 0x5f3aec, kFileData = 0x5f3980, kFileName = 0x5f39ac;
// What a car's name is where there is no record of it (0x32 to 0x1f3).
constexpr u32 kNoRecordName = 0x554f80;
// The other cars' names, folders and prefixes, by their numbers.
constexpr u32 kNamesFrom500 = 0x55c944, kFoldersTo499 = 0x55cfb0, kFoldersFrom500 = 0x55c92c;
constexpr u32 kPrefixesFrom600 = 0x55c75c;
// The carmodel folder, the language, the bonus cars unlocked, the options.
constexpr u32 kCarmodelPath = 0x7a28b4, kLanguage = 0x7a3a50, kOptions = 0x55eb2e;
// The menus': the cars' items, flags and colours; the car of id 0x21.
constexpr u32 kMenuHeads = 0x555130, kMenuColoursHead = 0x555204;
constexpr u32 kCarItems = 0x555138, kCarItemOn = 0x5551a2, kCarColours = 0x555214;
constexpr u32 kAllItems = 0x554fa8, kAllItemOn = 0x55500a, kAllColours = 0x55506c, kCar21 = 0x6fdc30;
constexpr u32 kWhite = 0xff649dfd, kGrey = 0x908080, kFirstItem = 0x7bd;
// The classes' lists: 0xc8 bytes each, their counts, and how many cars are not in them.
constexpr u32 kClassLists = 0x5552d8, kClassCounts = 0x5555f8, kNotListed = 0x554f50;
constexpr u32 kClassListBytes = 0xc8;
// The game's strings.
constexpr u32 kExistNam = 0x537658, kWriteBinary = 0x537664, kHexFolder = 0x537668, kPlayerFolder = 0x537670;
constexpr u32 kAllFiles = 0x537684, kDot = 0x537688, kDotDot = 0x53768c, kEmpty = 0x537690, kCar = 0x537694;
constexpr u32 kDuplicates = 0x5376a4, kTraffic = 0x5376d0, kFedataPath = 0x5376d8, kReadBinary = 0x5376e4;
constexpr u32 kCarVivUpper = 0x5376e8, kFerrari = 0x5376f0, kMercedes = 0x5376f8, kCarViv = 0x537704;
constexpr u32 kFedataName = 0x53770c, kFec = 0x537718, kPlaceViv = 0x537720, kCarpTxt = 0x537738;
constexpr u32 kReadUpdate = 0x537744;
constexpr u32 kBackslash = 0x5c, kWritableMode = 0x180, kSeekStart = 0, kSeekEnd = 2;
// Windows' functions, by their imports' slots.
// The game's functions, by address: a path ended with '\'; a file written
// whole (its edx is the code's); the runtime's ftell, fwrite, remove, chmod and
// rmdir (no typed cores).  The car's specs loaded, a player's settings checked,
// the .viv's (track's) lookup, its write and its parse, a file loaded, the
// game's memory, a .viv's opening, look-up and closing, the runtime's others,
// EA's fill and Error, the menus' file copied and language's name are the
// other files' (native_load_carmodels.h, native_load_track.h,
// native_ea_support.h, native_ea_memory.h, crt.h, native_game.h,
// native_frontend_raceloading.h), called as C++.
// This file's functions that walk the folders and files are called
// as C++; carFolder, carIsPolice and the carmodels' natives'
// (carRecord, loadCarList) as C++.

s32 s(u32 value)
{
    return s32(value);
}

u16 word16(App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

void putWord16(App* app, u32 address, u16 value)
{
    app->getMemory<u16>(address) = value;
}

/* A word's sign carried into a dword (movsx; or a dword's top half by sar 16). */
u32 widen(u16 value)
{
    return u32(s32(std::int16_t(value)));
}

/* The runtime's sprintf (0x4df690): the buffer, the format, its arguments (cdecl). */
u32 printTo(App* app, std::initializer_list<u32> words)
{
    const u32* const word = words.begin();
    arena::Words rest({});
    for (std::size_t i = 2; i < words.size(); ++i)
        rest.word[rest.count++] = word[i];
    return crt::sprintf(app, word[0], word[1], rest);
}

/* The game's memory handed out (0x4e1620, named ""), and given back. */
u32 allocate(App* app, u32 bytes)
{
    return ea::reserved(app, kEmpty, bytes, u32(0));
}

u32 release(App* app, u32 block)
{
    return ea::purgeBlock(app, block);
}

u32 carFolderAt(App* app, u32 place)
{
    return folderOf(app, place);
}

u32 policeAt(App* app, u32 place)
{
    return policeFlag(app, place);
}

/* The string at `from`, its 0 too, to `to`, a byte at a time from the first,
 * as the runtime's inlined strcpy copies. */
void copyString(App* app, u32 to, u32 from)
{
    for (;; ++to, ++from)
    {
        const u8 c = byte(app, from);
        putByte(app, to, c);
        if (c == 0)
            break;
    }
}

u32 stringLength(App* app, u32 string)
{
    u32 length = 0;
    while (byte(app, string + length) != 0)
        ++length;
    return length;
}

/* strcat, inlined: the string at `from` copied to the end of the one at `to`. */
void appendString(App* app, u32 to, u32 from)
{
    copyString(app, to + stringLength(app, to), from);
}

/* `bytes` from `from` to `to`, the dwords first, then the bytes left, as rep
 * movsd and rep movsb copy. */
void moveBytes(App* app, u32 to, u32 from, u32 bytes)
{
    for (u32 i = 0; i < bytes / 4; ++i, to += 4, from += 4)
        put(app, to, at(app, from));
    for (u32 i = 0; i < bytes % 4; ++i, ++to, ++from)
        putByte(app, to, byte(app, from));
}

/* Whether the `bytes` at a and b are alike (repe cmpsb). */
bool alike(App* app, u32 a, u32 b, u32 bytes)
{
    for (u32 i = 0; i < bytes; ++i)
        if (byte(app, a + i) != byte(app, b + i))
            return false;
    return true;
}

/* A list of cars as the code passes one: its head and its tail. */
struct CarList
{
    u32 head = 0, tail = 0;
};

CarList listAt(App* app, u32 pair)
{
    return {at(app, pair), at(app, pair + 4)};
}

void putList(App* app, u32 pair, const CarList& list)
{
    put(app, pair, list.head);
    put(app, pair + 4, list.tail);
}

u32 nextOf(App* app, u32 car)
{
    return at(app, car + kRecNext);
}

}  // namespace

namespace
{

/* 0x438340's: the path ended with '\' (0x4529a0 adds one where it has none);
 * what that leaves in eax. */
u32 endPath(App* app, u32 path)
{
    return port::menus::backslashEnded(app, path);
}

// The game's "\" (port::menus' 0x4529a0 appends it).
constexpr u32 kBackslashText = 0x539600;

/* The string at `from` in the game's memory, its 0 too, to the host's `to` (copyString's bytes);
 * appendText: after the string at `to` (appendString's). */
void copyText(App* app, char* to, u32 from)
{
    for (;; ++to, ++from)
    {
        *to = char(byte(app, from));
        if (*to == 0)
            break;
    }
}

void appendText(App* app, char* to, u32 from)
{
    copyText(app, to + std::strlen(to), from);
}

/* endPath on a host path: the game's "\" after it unless its last character is one, as 0x4529a0
 * ends one. */
void endHostPath(App* app, char* path)
{
    const std::size_t n = std::strlen(path);
    if (n == 0 || path[n - 1] != '\\')
        appendText(app, path, kBackslashText);
}

/* 0x438350's: whether the folder can be written to -- its exist.nam made
 * (fopen "wb"), closed and removed: 1, else fopen's 0.  A folder not there is
 * asked for first: the port's files make the folders a file written needs
 * (file.cpp), where Windows' open fails, and a free folder would never be found. */
u32 writable(App* app, const char* folder)
{
    if (!os::files::isDirectory(folder))
        return 0;
    char path[0x12c];
    std::strcpy(path, folder);
    endHostPath(app, path);
    appendText(app, path, kExistNam);
    const auto file = crt::host::fopen(app, path, arena::text(app, kWriteBinary));
    if (file == 0)
        return file;
    crt::fclose(app, file);
    crt::host::remove(app, path);
    return 1;
}

/* 0x4383f0's and 0x4384f0's: the first name made of a count from 0 by
 * `format` into the buffer `name` whose folder under the path `under` cannot
 * be written to (is not there). */
void freeFolderName(App* app, const char* under, u32 name, u32 format)
{
    char path[0x134];
    for (u32 count = 0;; ++count)
    {
        printTo(app, {name, format, count});
        std::strcpy(path, under);
        endHostPath(app, path);
        appendText(app, path, name);
        const auto free = writable(app, path);
        if (free == 0)
            return;
    }
}

}  // namespace

/* 0x4385a0's: the first "P%03d" folder not there in the carmodel folder, its
 * name into `name`. */
void freePlayerFolder(App* app, u32 name)
{
    char path[0x12c];
    copyText(app, path, kCarmodelPath);
    endHostPath(app, path);
    freeFolderName(app, path, name, kPlayerFolder);
}

/* Whether `name` is a folder freePlayerFolder makes: P000 to P049, as there are 50 places for cars. */
bool receivedFolderName(const char* name)
{
    return name[0] == 'P' && name[1] == '0' && name[2] >= '0' && name[2] <= '4' && name[3] >= '0' && name[3] <= '9'
           && name[4] == 0;
}

/* Whether the folder `name` is one a car from the network was put in: receiveChunk leaves its carp.txt loose
 * beside the car.viv.  A car of the player's own may be called so too, but has it in the car.viv alone. */
bool isReceivedFolder(App* app, const char* name)
{
    if (!receivedFolderName(name))
        return false;
    std::string path = arena::text(app, kCarmodelPath);
    if (path.empty() || path.back() != '\\')
        path += '\\';
    path += name;
    path += '\\';
    path += arena::text(app, kCarpTxt);
    return os::files::isFile(path.c_str());
}

namespace
{

/* The walks' search path, into `path`: the folder copied, ended with '\' and "*.*" (the code
 * strrchr's it for '\' first, the answer unused).  The folder's text, the game's memory's or a
 * host string: it is only copied. */
void searchPath(App* app, char* path, const char* folder)
{
    std::strcpy(path, folder);
    endHostPath(app, path);
    appendText(app, path, kAllFiles);
}

/* A walk: of the folders in a folder ("." and ".." passed over), or of its
 * files; the search's word, the find data, the name in it -- where the
 * callers take the name from. */
struct Walk
{
    u32 handle, data, name;
    bool folders;
};

constexpr Walk kFolders = {kFolderFind, kFolderData, kFolderName, true};
constexpr Walk kFiles = {kFileFind, kFileData, kFileName, false};

/* Whether what the walk found, `found` -- its name put where the walk keeps
 * it -- is what it looks for: a folder but "." and ".." (strcmp with each),
 * or a file. */
bool wanted(App* app, const Walk& walk, const os::files::Found& found)
{
    arena::putText(app, walk.name, found.name.c_str());
    const bool folder = found.directory;
    if (!walk.folders || !folder)
        return walk.folders == folder;
    for (const u32 dots : {kDot, kDotDot})
    {
        const auto order = crt::strcmp(app, dots, walk.name);
        if (order == 0)
            return false;
    }
    return true;
}

/* The walk's search closed, 0 in its word. */
void closeSearch(App* app, const Walk& walk)
{
    os::files::findClose(at(app, walk.handle));
    put(app, walk.handle, 0);
}

/* 0x4386b0's and 0x438870's: the walk's first in `folder` (a search of its
 * "*.*", kept in the walk's word): its name, or 0 -- the search closed --
 * where there is none.  The folder's text, as searchPath's. */
u32 firstFound(App* app, const Walk& walk, const char* folder)
{
    char path[0x12c];
    searchPath(app, path, folder);
    os::files::Found found;
    const auto search = os::files::findFirst(app, path, found);
    put(app, walk.handle, search.value_or(0));
    if (!search)
        return 0;
    for (;;)
    {
        const auto isWanted = wanted(app, walk, found);
        if (isWanted)
            return walk.name;
        if (!os::files::findNext(app, at(app, walk.handle), found))
            break;
    }
    closeSearch(app, walk);
    return 0;
}

/* 0x4387e0's and 0x438970's: the walk's next: its name, or 0 -- the search
 * closed -- at its end (0 too where there is no search). */
u32 nextFound(App* app, const Walk& walk)
{
    if (at(app, walk.handle) == 0)
        return 0;
    os::files::Found found;
    for (;;)
    {
        if (!os::files::findNext(app, at(app, walk.handle), found))
            break;
        const auto isWanted = wanted(app, walk, found);
        if (isWanted)
            return walk.name;
    }
    closeSearch(app, walk);
    return 0;
}

/* 0x438870's on the folder's text (firstFileIn's). */
u32 firstFileOf(App* app, const char* folder)
{
    return firstFound(app, kFiles, folder);
}

/* 0x4389d0's: the folder removed: each file in it made writable (chmod
 * 0x180) and removed, then the folder itself (rmdir; not its folders):
 * rmdir's answer.  The folder's text, the game's memory's or a host string:
 * it is copied, and chmod and rmdir have it on the host. */
u32 removeAll(App* app, const char* folder)
{
    char path[0x12c];
    for (auto name = firstFileOf(app, folder);;
         name = nextFileFound(app))
    {
        if (name == 0)
            break;
        std::strcpy(path, folder);
        endHostPath(app, path);
        appendText(app, path, name);
        crt::host::chmod(app, path, kWritableMode);
        crt::host::remove(app, path);
    }
    crt::host::chmod(app, folder, kWritableMode);
    return crt::host::rmdir(app, folder);
}

}  // namespace

namespace
{

/* 0x438a80's: the list's first car, the cursor at `cursor` set to it. */
u32 firstCarAt(App* app, u32 cursor)
{
    const u32 car = at(app, kCarList);
    put(app, cursor, car);
    return car;
}

/* 0x438aa0's: the car after the cursor's, the cursor moved on to it; 0 where
 * the cursor is at none (it left so). */
u32 nextCarAt(App* app, u32 cursor)
{
    const u32 car = at(app, cursor);
    if (car == 0)
        return 0;
    const u32 next = nextOf(app, car);
    put(app, cursor, next);
    return next;
}

}  // namespace

/* 0x438ad0's: the id of the number `number` into the 16 bytes at `id`: zeros,
 * the number first. */
void makeId(App* app, char* id, u32 number)
{
    static_cast<void>(app);
    std::memset(id, 0, kIdBytes);
    std::memcpy(id, &number, 4);
}

namespace
{

/* 0x438af0's and 0x438b10's: the list walked with its own cursor (0x5f3ccc):
 * the first car, the next, the cursor set to each. */
u32 firstListed(App* app)
{
    const u32 car = at(app, kCarList);
    put(app, kCursor, car);
    return car;
}

u32 nextListed(App* app)
{
    u32 car = at(app, kCursor);
    if (car != 0)
        car = nextOf(app, car);
    put(app, kCursor, car);
    return car;
}

/* 0x438b90's: the record put at the list's end (its next as it was), the
 * list walked with its own cursor. */
void appendRecord(App* app, u32 record)
{
    u32 car = firstListed(app);
    if (car == 0)
    {
        put(app, kCarList, record);
        return;
    }
    u32 last = car;
    while (car != 0)
    {
        const u32 next = nextListed(app);
        last = car;
        car = next;
    }
    put(app, last + kRecNext, record);
    put(app, record + kRecNext, car);
}

/* 0x438be0's: the cars in the list counted, the count kept (0x5f3cc8). */
u32 countList(App* app)
{
    u32 count = 0;
    for (u32 car = at(app, kCarList); car != 0; car = nextOf(app, car))
        ++count;
    put(app, kCount, count);
    return count;
}

/* 0x438c10's: the record taken out of the list, where it is in it: the car
 * before it, the record's next where it was the head, else 0. */
u32 unlink(App* app, u32 record)
{
    u32 car = at(app, kCarList);
    if (car == record)
    {
        const u32 next = nextOf(app, record);
        put(app, kCarList, next);
        return next;
    }
    for (; car != 0; car = nextOf(app, car))
        if (nextOf(app, car) == record)
        {
            put(app, car + kRecNext, nextOf(app, record));
            return car;
        }
    return 0;
}

/* 0x438c50's: the record (its next 0 first) put into the list before the
 * first car whose name its own is below (strcmp), else at its end. */
CarList insertByName(App* app, CarList list, u32 record)
{
    put(app, record + kRecNext, 0);
    if (list.head == 0)
    {
        list.head = list.tail = record;
        return list;
    }
    // The car whose next is looked at, 0 for the list's head.
    u32 link = 0;
    for (;;)
    {
        const u32 car = link == 0 ? list.head : nextOf(app, link);
        if (car == 0)
            break;
        const auto order = crt::strcmp(app, record + kRecName, car + kRecName);
        if (s(order) < 0)
        {
            put(app, record + kRecNext, car);
            if (link == 0)
                list.head = record;
            else
                put(app, link + kRecNext, record);
            break;
        }
        link = car;
        if (nextOf(app, link) == 0)
        {
            put(app, record + kRecNext, 0);
            put(app, list.tail + kRecNext, record);
            list.tail = record;
            break;
        }
    }
    return list;
}

/* 0x438cc0's: two lists joined, the second after the first. */
CarList joinLists(App* app, const CarList& first, const CarList& second)
{
    if (first.head == 0)
        return second;
    if (second.head == 0)
        return first;
    put(app, first.tail + kRecNext, second.head);
    return {first.head, second.tail};
}

/* 0x438d20's: the chain from `car` as a list, its last car the tail; `tail`
 * where the chain is empty. */
CarList chainOf(App* app, u32 car, u32 tail)
{
    const u32 head = car;
    for (; car != 0; car = nextOf(app, car))
        if (nextOf(app, car) == 0)
        {
            tail = car;
            break;
        }
    return {head, tail};
}

/* The cars of the list that `taken` says taken out of it into a list of their
 * own, by name (insertByName): 0x438d60's (the police cars), 0x438dc0's (of
 * no class) and 0x438e30's (the ordinary).  `saved` the bytes of
 * registers the code saves. */
template <class Taken>
CarList takeCars(App* app, u32 saved, Taken taken)
{
    CarList list;
    u32 car = at(app, kCarList);
    while (car != 0)
    {
        if (!taken(car))
        {
            car = nextOf(app, car);
            continue;
        }
        unlink(app, car);
        const auto inserted = insertByName(app, list, car);
        list = inserted;
        car = at(app, kCarList);
    }
    return list;
}

CarList takePolice(App* app)
{
    return takeCars(app, 0x14,
                    [&](u32 car) { return (byte(app, car + kRecFlags) & kPolice) != 0; });
}

CarList takeClassless(App* app)
{
    return takeCars(app, 0x10,
                    [&](u32 car) { return at(app, car + kRecClass) == kNoClass; });
}

CarList takeOrdinary(App* app)
{
    return takeCars(app, 0x14, [&](u32 car) {
        return at(app, car + kRecClass) != kNoClass && (byte(app, car + kRecFlags) & (kPolice | kAfterOthers)) == 0;
    });
}

/* 0x438eb0's: the list sorted: the ordinary cars by name, then the police's
 * by name, then those of no class by name, then the rest as they were; the
 * records' cache cleared.  The list's head, or clearCache's eax where it is
 * empty. */
u32 sortList(App* app)
{
    const auto cleared = crt::memset(app, kCache, 0, kCacheBytes);
    if (at(app, kCarList) == 0)
        return cleared;
    const auto ordinary = takeOrdinary(app);
    const auto police = takePolice(app);
    CarList sorted = joinLists(app, ordinary, police);
    const auto classless = takeClassless(app);
    sorted = joinLists(app, sorted, classless);
    // An empty rest's tail is the frame's word, never set: the join never uses it, it keeps the first.
    sorted = joinLists(app, sorted, chainOf(app, at(app, kCarList), 0));
    put(app, kCarList, sorted.head);
    return sorted.head;
}

}  // namespace

/* 0x439250's: the name of the car `car`: the table's for 500 to 599,
 * 0x554f80 for 50 to 499, else its record's +0x10 (0x10 where it has none). */
u32 nameOf(App* app, u32 car)
{
    if (s(car) >= 500 && s(car) <= 599)
        return at(app, car * 4 + kNamesFrom500);
    if (s(car) >= 50 && s(car) <= 499)
        return kNoRecordName;
    const auto record = recordAt(app, car);
    return record + kRecName;
}

/* 0x4392b0's: the folder's name of the car: its record's +0x110, else the
 * tables' for up to 499 and 500 to 599, else 0. */
u32 folderOf(App* app, u32 car)
{
    const auto record = recordAt(app, car);
    if (record != 0)
        return record + kRecFolder;
    if (s(car) <= 499)
        return at(app, car * 4 + kFoldersTo499);
    if (s(car) <= 599)
        return at(app, car * 4 + kFoldersFrom500);
    return 0;
}

/* 0x439300's: the prefix of the car's files: "car" for a record and for 50
 * to 599, the table's for 600 to 699, else "". */
u32 prefixOf(App* app, u32 car)
{
    const auto record = recordAt(app, car);
    if (record != 0 || (s(car) >= 50 && s(car) <= 599))
        return kCar;
    if (s(car) >= 600 && s(car) <= 699)
        return at(app, car * 4 + kPrefixesFrom600);
    return kEmpty;
}

/* 0x439520's: the id of the car (its record's +0x31c). */
u32 idOf(App* app, u32 car)
{
    const auto record = recordAt(app, car);
    return record + kRecId;
}

namespace
{

/* The car's flags (its record's dword at +0x380) by `mask`: 0x439570's (0x40),
 * 0x4395c0's (4), 0x439680's (1, a bonus car), 0x4396b0's (0x10, a police
 * car), 0x4396e0's (0x20, a Ferrari or a Mercedes). */
u32 flagsOf(App* app, u32 car, u32 mask)
{
    const auto record = recordAt(app, car);
    return at(app, record + kRecFlags) & mask;
}

/* 0x439620's: whether the id is a number: its words at +4 and +6 and its
 * dwords at +8 and +0xc 0, its first dword below 50. */
bool isNumeric(App* app, u32 id)
{
    return word16(app, id + 4) == 0 && word16(app, id + 6) == 0 && at(app, id + 8) == 0 && at(app, id + 0xc) == 0
           && at(app, id) < kGameCars;
}

}  // namespace

/* 0x439660's: the number of the id, -1 if it is not one. */
u32 numberOf(App* app, u32 id)
{
    return isNumeric(app, id) ? at(app, id) : 0xffffffff;
}

namespace
{

/* 0x439610's: whether the car's id (carId's) is one of the game's own: 1 or 0. */
u32 hasNumericId(App* app, u32 car)
{
    const auto id = idOf(app, car);
    return isNumeric(app, id) ? 1 : 0;
}

/* 0x439730's: the class of the car (its record's +0x388). */
u32 classOf(App* app, u32 car)
{
    const auto record = recordAt(app, car);
    return at(app, record + kRecClass);
}

}  // namespace

/* 0x439990's: the place in the list of the car whose id is the 16 bytes at
 * `id`, -1 if none. */
u32 placeById(App* app, const char* id)
{
    u32 place = 0;
    for (u32 car = at(app, kCarList); car != 0; car = nextOf(app, car), ++place)
        if (std::memcmp(id, &app->getMemory<char>(car + kRecId), kIdBytes) == 0)
            return place;
    return 0xffffffff;
}

/* 0x439a50's: the record of the car at `place` in the list: the cache's,
 * else the list walked and the record (or 0) cached; 0 above 49.  A place
 * below 0 walks the whole list and writes its 0 below the cache (the game's
 * bug). */
u32 recordAt(App* app, u32 place)
{
    if (s(place) > s(kLastCached))
        return 0;
    const u32 cached = at(app, place * 4 + kCache);
    if (cached != 0)
        return cached;
    u32 car = at(app, kCarList);
    for (u32 i = 0; car != 0 && i != place; ++i)
        car = nextOf(app, car);
    put(app, place * 4 + kCache, car);
    return car;
}

namespace
{

/* Whether the texts at `texts` (a record's +4: their count, a word; the
 * fedata at +4, the offsets at +8) have the text `index`. */
bool hasText(App* app, u32 texts, u32 index)
{
    return s(index) <= s(widen(word16(app, texts)) - 1);
}

/* 0x439af0's: the .FEC's text `index` of the texts: the fedata plus its
 * offset, 0 past the count. */
u32 textAt(App* app, u32 texts, u32 index)
{
    if (!hasText(app, texts, index))
        return 0;
    const u32 offsets = at(app, texts + 8);
    return at(app, texts + 4) + at(app, index * 4 + offsets);
}

/* 0x439b20's: the place in the list of the car named `name` (strcmp), -1 if
 * none. */
u32 placeByName(App* app, u32 name)
{
    u32 place = 0;
    for (u32 car = at(app, kCarList); car != 0; car = nextOf(app, car), ++place)
    {
        const auto order = crt::strcmp(app, name, car + kRecName);
        if (order == 0)
            return place;
    }
    return 0xffffffff;
}

/* 0x439bd0's: the fedata's .FEC texts given to the record: the fedata to its
 * +8, their count (the fedata's word at +0x2d) to +4, their offsets (+0x2f)
 * to +0xc; the offsets' address. */
u32 attachTexts(App* app, u32 record, u32 fedata)
{
    put(app, record + kRecFedata, fedata);
    putWord16(app, record + kRecTexts, word16(app, fedata + kFedTextCount));
    const u32 offsets = at(app, record + kRecFedata) + kFedTextOffsets;
    put(app, record + kRecOffsets, offsets);
    return offsets;
}

/* 0x439c10's: whether the record is a bonus car still locked: a bonus car
 * (flag 1) of the game's own whose bit of those unlocked (0x6fd2a8) -- 0x27
 * 1, 0x12 2, 0x11 4, 0x24 8, 0x31 0x10 -- is not set (all locked while none
 * is; any other number locked).  1 or 0. */
u32 lockedBonus(App* app, u32 record)
{
    if ((byte(app, record + kRecFlags) & kBonus) == 0)
        return 0;
    const u32 id = record + kRecId;
    if (!isNumeric(app, id))
        return 0;
    const u32 number = numberOf(app, id);
    u8 bit = 0;
    if (gameSettings(app).unlockedCars != 0)
        switch (number)
        {
        case 0x11: bit = 4; break;
        case 0x12: bit = 2; break;
        case 0x24: bit = 8; break;
        case 0x27: bit = 1; break;
        case 0x31: bit = 0x10; break;
        default: break;
        }
    return bit != 0 && (std::uint8_t(gameSettings(app).unlockedCars) & bit) != 0 ? 0 : 1;
}

/* 0x439d20's: an Error ("Duplicate cars found in carmodel folder!") for each
 * two cars of the same id (carId's).  What the code leaves in eax: the last
 * car's id -- the last round's search for its duplicates is empty -- or the
 * count where it is 0 or below. */
u32 checkDuplicates(App* app)
{
    const u32 count = at(app, kCount);
    u32 left = count;
    for (u32 place = 0; s(place) < s(count); ++place)
    {
        const auto id = idOf(app, place);
        left = id;
        for (u32 other = place + 1; s(other) < s(count); ++other)
        {
            const auto otherId = idOf(app, other);
            if (alike(app, id, otherId, kIdBytes))
            {
                ea::error(app, kDuplicates, arena::Words({}));
            }
        }
    }
    return left;
}

}  // namespace

/* 0x4396b0: whether the car eax is a police car (flag 0x10). */
u32 policeFlag(App* app, u32 car)
{
    return flagsOf(app, car, kPolice);
}

/* 0x4396e0: whether the car eax is a Ferrari or a Mercedes (flag 0x20, the
 * .FEC's first text). */
u32 makerFlag(App* app, u32 car)
{
    return flagsOf(app, car, kMaker);
}

namespace
{

/* 0x43a4f0's: whether the car can be chosen: not a police car; a car of flag
 * 0x40 of the game's own, not flag 4 nor a bonus car, can; else only the
 * player's own car (and in a split screen the second's).  1 or 0.  The code
 * also refuses a Ferrari or a Mercedes in Hot Pursuit (their licence's cut);
 * the port lets them race there. */
u32 selectable(App* app, u32 car)
{
    const auto police = policeAt(app, car);
    if (police != 0)
        return 0;
    const auto flag4 = flagsOf(app, car, kFlag4);
    if (flag4 == 0)
    {
        const auto numeric = hasNumericId(app, car);
        if (numeric != 0)
        {
            const auto bonus = flagsOf(app, car, kBonus);
            if (bonus == 0)
            {
                const auto flag40 = flagsOf(app, car, kFlag40);
                if (flag40 != 0)
                    return 1;
            }
        }
    }
    const GameSettings& settings = gameSettings(app);
    if (settings.playMode == 0)
        return car == settings.players[0].car ? 1 : 0;
    if (settings.playMode == 1)
        return car == settings.players[0].car || car == settings.players[1].car ? 1 : 0;
    return 0;
}

/* 0x43a580's: the classes' lists: of the cars that can be chosen (the count
 * less [0x554f50]), each in list 0 and in its class's (class + 1), 0xc8
 * bytes each at 0x5552d8, their counts at 0x5555f8; lists 0 to 3 sorted by
 * name (qsort with 0x43a4d0).  The count of list 0. */
u32 buildClassLists(App* app)
{
    const u32 listed = at(app, kCount) - at(app, kNotListed);
    for (const auto& clear : {std::pair<u32, u32>{kClassLists, 0x320}, {kClassCounts, 0x10}})
    {
        ea::clearBytes(app, clear.first, clear.second);
    }
    for (u32 place = 0; s(place) < s(listed); ++place)
    {
        const auto chosen = selectable(app, place);
        if (chosen == 0)
            continue;
        const auto cls = classOf(app, place);
        const u32 list = cls + 1;
        const auto record = recordAt(app, place);
        const u32 count = at(app, list * 4 + kClassCounts);
        put(app, list * 4 + kClassCounts, count + 1);
        put(app, list * kClassListBytes + count * 4 + kClassLists, record);
        const auto again = recordAt(app, place);
        const u32 all = at(app, kClassCounts) + 1;
        put(app, all * 4 + kClassLists - 4, again);
        put(app, kClassCounts, all);
    }
    for (u32 list = 0; list < 4; ++list)
        crt::qsort(app, kClassLists + kClassListBytes * list,
                                                  at(app, kClassCounts + 4 * list), 4u, &frontend::raceloading::carCompareNames);
    return at(app, kClassCounts);
}

/* 0x43b3f0's: the car's specs (0x49c700, of its folder's files of its prefix)
 * into its record's +0x338 and +0x394, the word it gives to +0x334.  0. */
u32 loadSpecs(App* app, u32 car)
{
    char path[0x134] = {};
    u32 word = 0;
    const auto record = recordAt(app, car);
    copyText(app, path, kCarmodelPath);
    endHostPath(app, path);
    const auto folder = carFolderAt(app, car);
    appendText(app, path, folder);
    endHostPath(app, path);
    const auto prefix = prefixOf(app, car);
    appendText(app, path, prefix);
    coloursRead(app, path, record + kRecSpecs, u32(0x10), &word,
                                               record + kRecSpecsToo);
    put(app, record + kRecSpecsWord, word);
    return 0;
}

/* 0x43b4f0's: the record's .FEC written to the file at `path`: 1, then its
 * quads at +0x32c and +0x378.  0, or 1 if it cannot be made. */
u32 writeFec(App* app, const char* path, u32 record)
{
    const u32 version = 1;
    const auto file = crt::host::fopen(app, path, arena::text(app, kWriteBinary));
    if (file == 0)
        return 1;
    crt::host::fwrite(app, static_cast<const void*>(&version), 4u, 1u, file);
    for (const u32 quad : {kRecFecFirst, kRecFecSecond})
        crt::fwrite(app, record + quad, 8, 1, file);
    crt::fclose(app, file);
    return 0;
}

/* 0x43b570's: the .FEC open as `file` read into the record: from its start, a
 * word, then its two quads (the first's words to +0x32c and +0x330, the
 * second's to +0x378 and +0x37c).  0, edx the record as the code leaves it;
 * or 1 if the first word is not read. */
u32 readFecBody(App* app, u32 file, u32 record)
{
    u32 version = 0, first[2] = {}, second[2] = {};
    crt::fseek(app, file, 0, kSeekStart);
    const auto read = crt::host::fread(app, &version, 4, 1, file);
    if (read != 1)
        return 1;
    crt::host::fread(app, first, 8, 1, file);
    crt::host::fread(app, second, 8, 1, file);
    put(app, record + kRecFecFirst, first[0]);
    put(app, record + kRecFecFirst + 4, first[1]);
    put(app, record + kRecFecSecond, second[0]);
    put(app, record + kRecFecSecond + 4, second[1]);
    return 0;
}

/* 0x43b630's: the .FEC open as `file` read into the record where its first
 * word is 1 (readFecBody): 0, else -1. */
u32 readFec(App* app, u32 file, u32 record)
{
    u32 version = 0;
    crt::fseek(app, file, 0, kSeekStart);
    crt::host::fread(app, &version, 4, 1, file);
    if (version == 1)
    {
        const auto body = readFecBody(app, file, record);
        if (body == 0)
            return 0;
    }
    return 0xffffffff;
}

/* 0x43b680's: the path of the car's .FEC into the buffer `path`: the carmodel
 * folder, its folder, its prefix and ".FEC".  What the code leaves in eax:
 * the prefix's address, its low byte 0 (the inlined strcat's al). */
void fecPath(App* app, u32 car, u32 path)
{
    copyString(app, path, kCarmodelPath);
    endPath(app, path);
    const auto folder = carFolderAt(app, car);
    appendString(app, path, folder);
    endPath(app, path);
    const auto prefix = prefixOf(app, car);
    appendString(app, path, prefix);
    appendString(app, path, kFec);
}

/* fecPath into a host buffer, for a caller whose path is its own (no readFec after it): the same
 * path. */
void fecHostPath(App* app, u32 car, char* path)
{
    copyText(app, path, kCarmodelPath);
    endHostPath(app, path);
    const auto folder = carFolderAt(app, car);
    appendText(app, path, folder);
    endHostPath(app, path);
    const auto prefix = prefixOf(app, car);
    appendText(app, path, prefix);
    appendText(app, path, kFec);
}

/* 0x43b740's: the car's .FEC read into its record (readFec) where it is
 * there, made anew (writeFec) where its first word is not 1.  0, or -1
 * where it fails. */
u32 loadFec(App* app, u32 car)
{
    char path[0x130] = {};
    u32 version = 0;
    const auto record = recordAt(app, car);
    fecHostPath(app, car, path);
    const auto file = crt::host::fopen(app, path, arena::text(app, kReadBinary));
    if (file == 0)
        return file;
    crt::host::fread(app, &version, 4, 1, file);
    const bool rewrite = version != 1;
    const auto read = readFec(app, file, record);
    crt::fclose(app, file);
    if (read != 0)
        return 0xffffffff;
    if (!rewrite)
        return 0;
    const auto written = writeFec(app, path, record);
    return written != 0 ? 0xffffffff : 0;
}

/* loadCarList's car file closed as it has it open: its car.viv (closeViv,
 * handed the word `file`), or the fedata's own file (fclose). */
void closeCarFile(App* app, u32 viv, u32& file)
{
    if (viv != 0)
        ea::host::vivClosed(app, viv, &file);
    else
        crt::fclose(app, file);
}

/* loadCarList's menu item `place`: its text's id, on, white -- off and grey
 * for a bonus car still locked. */
void menuItem(App* app, u32 place, u32 record, u32 items, u32 on, u32 colours)
{
    putWord16(app, place * 2 + on, 1);
    putWord16(app, place * 2 + items, u16(place + kFirstItem));
    put(app, place * 4 + colours, kWhite);
    if (lockedBonus(app, record) != 0)
    {
        putWord16(app, place * 2 + on, 0);
        put(app, place * 4 + colours, kGrey);
    }
}

// The fedata's words that set a record's flags where they are not 0.
struct FlagWord
{
    u32 offset;
    u8 flag;
};

constexpr FlagWord kFlagWords[] = {{6, kBonus}, {8, 2}, {0xe, kFlag4}, {0x10, kPolice}, {0x14, kFlag40}};

// The folders of the game's own cars, the bonus cars and the patches' among them, in capitals.
constexpr const char* kGameFolders[] = {"456G", "AMD7", "CORV", "COUT", "DIAB", "ELNI", "F355", "FFAL",
                                        "FM50", "HGTS", "JXJR", "JXK8", "JXKR", "KNOC", "LCOP", "LSTM",
                                        "MERC", "PELN", "SCIG", "SL60", "SR42", "VCOP", "WALM"};

// Whose car a folder holds, in the order they are read.
enum class CarOwner
{
    game,
    player,
    network,
};

struct CarFolder
{
    CarOwner owner;
    bool english;       // found to have its texts in English alone
    std::string upper;  // the name in capitals, as Windows orders names
    std::string name;
};

/* The folders in the carmodel folder but "traffic": the game's own, the player's, those that came over the
 * network, each by name.  The order decides which car is left out where there are too many or two have one id:
 * never one of the game's.  The last car read is the one just received. */
std::vector<CarFolder> carFolders(App* app)
{
    std::vector<CarFolder> folders;
    for (u32 folder = firstSubfolderIn(app, kCarmodelPath); folder != 0; folder = nextSubfolderFound(app))
    {
        if (crt::stricmp(app, folder, kTraffic) == 0)
            continue;
        CarFolder found{CarOwner::player, false, {}, arena::text(app, folder)};
        for (const char c : found.name)
            found.upper += c >= 'a' && c <= 'z' ? char(c - 0x20) : c;
        if (std::find(std::begin(kGameFolders), std::end(kGameFolders), found.upper) != std::end(kGameFolders))
            found.owner = CarOwner::game;
        else if (isReceivedFolder(app, found.name.c_str()))
            found.owner = CarOwner::network;
        folders.push_back(std::move(found));
    }
    std::sort(folders.begin(), folders.end(), [](const CarFolder& a, const CarFolder& b) {
        return std::tie(a.owner, a.upper, a.name) < std::tie(b.owner, b.upper, b.name);
    });
    return folders;
}

/* How long the file open as `file` is; it is left at its end. */
u32 lengthOf(App* app, u32 file)
{
    crt::fseek(app, file, 0, kSeekEnd);
    return crt::ftell(app, file);
}

/* Which of the files a race takes from the car's archive `viv` (open as `file`) and ends the game without -- the
 * model, its picture, the car's performance -- is not in it whole; "car.viv" for no archive, null for none. */
const char* missingFrom(App* app, u32 viv, u32 file)
{
    if (viv == 0)
        return "car.viv";
    const u32 bytes = lengthOf(app, file);
    for (const char* name : {"car.fce", "car00.tga", "carp.txt"})
    {
        u32 offset = 0, length = 0;
        ea::host::vivFileFound(app, viv, name, &offset, &length);
        if (length == 0 || offset > bytes || length > bytes - offset)
            return name;
    }
    return nullptr;
}

/* Whether the text `index` of the record's fedata, `length` bytes long, is there. */
bool textInside(App* app, u32 record, u32 index, u32 length)
{
    const u32 text = textAt(app, record + kRecTexts, index);
    return text != 0 && text - at(app, record + kRecFedata) < length;
}

/* The folders left out, for the player to read: their names, as many as a box has room for (one higher than the
 * screen could not be closed), the others counted. */
struct LeftOut
{
    std::string names;
    u32 more = 0;

    void add(const std::string& name)
    {
        if (names.size() > 200)
            ++more;
        else
            names += (names.empty() ? "" : ", ") + name;
    }

    std::string text(const char* why) const
    {
        if (names.empty())
            return {};
        return why + names + (more != 0 ? " and " + std::to_string(more) + " more" : std::string()) + ".\n";
    }
};

}  // namespace

/* 0x439d90's: the cars read in: each folder in the carmodel folder but
 * "traffic" and those already in the list -- its fedata.<language>, or that
 * entry of its car.VIV, read whole; of version 9, and of the ids 15 or 16
 * only where the options (0x55eb2e) ask -- made a record (its flags, class
 * and the rest from the fedata, its texts, name, folder), put at the list's
 * end, its specs and .FEC loaded.  Then the list counted and sorted, the car
 * menus' items and colours made, the classes' lists, the duplicates checked
 * for, the players' settings checked.  0, or -1 where memory fails.
 *
 * The port's own: the folders in an order of their own (carFolders), and a car
 * the game would end at left out instead, with a line in the log -- past the
 * places there are, of the id of another, without its texts or without a file
 * a race needs.  The first two are told to the player as well. */
u32 loadCars(App* app)
{
    // The file open, the data's offset and length in it (each kept from one folder to the next).
    u32 file = 0, offset = 0, length = 0;
    crt::memset(app, kCache, 0, kCacheBytes);
    // The port's own: the last car of an earlier call is not this one's, and its record may be freed.
    put(app, kLastCar, 0);
    // The cars counted: the next one's place.
    u32 count = countList(app);
    // Those of them that did not come over the network, but for Knockout.
    u32 own = 0;
    for (u32 car = at(app, kCarList); car != 0; car = nextOf(app, car))
        if ((byte(app, car + kRecFlags) & kAfterOthers) == 0 && numberOf(app, car + kRecId) != kKnockoutId
            && !isReceivedFolder(app, arena::text(app, car + kRecFolder)))
            ++own;
    LeftOut noPlace, sameId;
    std::vector<CarFolder> folders = carFolders(app);
    for (std::size_t next = 0; next < folders.size(); ++next)
    {
        const CarFolder found = folders[next];
        // The name where the walk keeps it: it is taken by address below.
        const u32 folder = kFolderName;
        arena::putText(app, folder, found.name.c_str());
        const bool received = found.owner == CarOwner::network;
        bool listed = false;
        for (u32 car = at(app, kCarList); car != 0 && !listed; car = nextOf(app, car))
        {
            const auto order = crt::strcmp(app, car + kRecFolder, folder);
            listed = order == 0;
        }
        if (listed)
            continue;
        // The folder's path, and its fedata.<language> in it.
        std::string path = arena::text(app, kCarmodelPath);
        if (path.empty() || path.back() != '\\')
            path += '\\';
        ++count;
        path += arena::text(app, folder);
        const auto language = frontend::raceloading::screenSizeNumberOf(app, at(app, kLanguage));
        path += crt::host::format(app, kFedataPath, arena::Words{language});
        const auto opened = crt::host::fopen(app, path.c_str(), arena::text(app, kReadBinary));
        file = opened;
        u32 viv = 0;
        const std::size_t slash = path.rfind('\\');
        const std::string vivPath = path.substr(0, slash + 1) + crt::host::format(app, kCarVivUpper, arena::Words({}));
        const char* missing = nullptr;
        if (opened != 0)
        {
            crt::fseek(app, opened, 0, kSeekEnd);
            const auto bytes = crt::ftell(app, file);
            length = bytes;
            offset = 0;
            // A race takes the rest from the car.VIV all the same.
            u32 beside = 0;
            const u32 archive = ea::host::vivOpened(app, vivPath.c_str(), &beside);
            missing = missingFrom(app, archive, beside);
            ea::host::vivClosed(app, archive, &beside);
        }
        else
        {
            // Not there: the entry of that name in the folder's car.VIV.
            const auto openedViv = ea::host::vivOpened(app, vivPath.c_str(), &file);
            viv = openedViv;
            if (viv == 0)
            {
                --count;
                continue;
            }
            missing = missingFrom(app, viv, file);
            const u32 bytes = lengthOf(app, file);
            ea::host::vivFileFound(app, viv, path.substr(slash + 1).c_str(), &offset, &length);
            // Many a car made since has its texts in English alone.
            if (length == 0)
            {
                ea::host::vivFileFound(app, viv, "fedata.eng", &offset, &length);
                // The player's others first: such a car takes neither the place nor the number of one of them.
                if (length != 0 && found.owner == CarOwner::player && !found.english)
                {
                    closeCarFile(app, viv, file);
                    --count;
                    const auto after =
                        std::find_if(folders.begin() + std::ptrdiff_t(next) + 1, folders.end(),
                                     [](const CarFolder& other) { return other.owner == CarOwner::network; });
                    folders.insert(after, found)->english = true;
                    continue;
                }
            }
            if (offset > bytes || length > bytes - offset)
                length = 0;
        }
        if (length == 0 || (missing != nullptr && !received))
        {
            SDL_Log("[CARS] %s left out: %s missing or cut short", found.name.c_str(), length == 0 ? "fedata" : missing);
            closeCarFile(app, viv, file);
            --count;
            continue;
        }
        // The record and the fedata's memory.
        const auto record = allocate(app, kRecordBytes);
        const auto fedata = allocate(app, length + 1);
        if (record == 0 || fedata == 0)
        {
            closeCarFile(app, viv, file);
            if (record != 0)
                release(app, record);
            if (fedata != 0)
                release(app, fedata);
            return 0xffffffff;
        }
        crt::memset(app, record, 0, kRecordBytes);
        crt::fseek(app, file, offset, kSeekStart);
        crt::fread(app, fedata, length, 1, file);
        putByte(app, fedata + length, 0);
        closeCarFile(app, viv, file);
        // Its version: 9.
        const u32 version = widen(word16(app, fedata + kFedVersion));
        putByte(app, record + kRecVersion, u8(version));
        if (version != kVersion)
        {
            release(app, record);
            release(app, fedata);
            --count;
            continue;
        }
        const u32 nibble = widen(word16(app, fedata + kFedNibble)) & 0xf;
        putByte(app, record + kRecNibble, byte(app, record + kRecNibble) & 0xf0);
        put(app, record + kRecNibble, at(app, record + kRecNibble) | nibble);
        moveBytes(app, record + kRecId, fedata + kFedId, kIdBytes);
        crt::memset(app, record + kRecHead, 0, 5);
        moveBytes(app, record + kRecHead, fedata, 4);
        for (const FlagWord& flag : kFlagWords)
            if (word16(app, fedata + flag.offset) != 0)
                putByte(app, record + kRecFlags, byte(app, record + kRecFlags) | flag.flag);
        putByte(app, record + kRecFedByte, byte(app, fedata + kFedByte));
        putWord16(app, record + kRecFedWord, word16(app, fedata + kFedWord));
        put(app, record + kRecClass, widen(word16(app, fedata + kFedClass)));
        for (u32 i = 0; i < 4; ++i)
            putByte(app, record + kRecFedBytes + i, byte(app, fedata + kFedBytes + i));
        const u8 options = byte(app, kOptions);
        putByte(app, record + kRecFedBytes + 4, byte(app, fedata + kFedLastByte));
        if (options & 0x30)
        {
            const u32 id = record + kRecId;
            if (numberOf(app, id) != 0xf && numberOf(app, id) != 0x10)
            {
                release(app, record);
                release(app, fedata);
                --count;
                continue;
            }
        }
        // Its texts (attachTexts' 1: the code's way out where it is 0 is never taken): the maker's (a Ferrari
        // or a Mercedes), its name.
        attachTexts(app, record, fedata);
        // What the game would end at, left out.  A received car has the placeholder's id until setLastId.
        u32 same = 0;
        if (!received)
            for (u32 car = at(app, kCarList); car != 0 && same == 0; car = nextOf(app, car))
                if (alike(app, car + kRecId, record + kRecId, kIdBytes))
                    same = car;
        std::string leftOut;
        if (!textInside(app, record, kMakerText, length) || !textInside(app, record, kNameText, length))
            leftOut = "its fedata has no name";
        else if (same != 0)
        {
            const std::string other = arena::text(app, same + kRecFolder);
            leftOut = "its number is that of " + other;
            sameId.add(found.name + " (same as " + other + ")");
        }
        else if (count > kMostCars
                 || (!received && own >= kMostOwnCars && numberOf(app, record + kRecId) != kKnockoutId))
        {
            leftOut = "no place left";
            noPlace.add(found.name);
        }
        if (!leftOut.empty())
        {
            SDL_Log("[CARS] %s left out: %s", found.name.c_str(), leftOut.c_str());
            release(app, record);
            release(app, fedata);
            --count;
            continue;
        }
        for (const u32 maker : {kFerrari, kMercedes})
        {
            const auto order = crt::stricmp(app, maker, textAt(app, record + kRecTexts, kMakerText));
            if (order == 0)
                putByte(app, record + kRecFlags, byte(app, record + kRecFlags) | kMaker);
        }
        copyString(app, record + kRecName, textAt(app, record + kRecTexts, kNameText));
        copyString(app, record + kRecFolder, folder);
        copyString(app, record + kRecFolderToo, folder);
        crt::strncpy(app, record + kRecPrefix, kCar, u32(4));
        put(app, record + kRecNext, 0);
        appendRecord(app, record);
        put(app, kLastCar, record);
        if (!received && numberOf(app, record + kRecId) != kKnockoutId)
            ++own;
        loadSpecs(app, count - 1);
        loadFec(app, count - 1);
    }
    // The list counted and sorted; the menus' items.
    countList(app);
    sortList(app);
    putWord16(app, kMenuHeads, 0xc1);
    putWord16(app, kMenuHeads + 2, 0xbe);
    putWord16(app, kMenuHeads + 4, 0xbf);
    putWord16(app, kMenuHeads + 6, 0xc0);
    for (u32 i = 0; i < 4; ++i)
        put(app, kMenuColoursHead + 4 * i, kWhite);
    // The cars up to the police's.
    u32 place = 0;
    for (; s(place) < s(at(app, kCount)); ++place)
    {
        const auto record = recordAt(app, place);
        const auto police = policeAt(app, place);
        if (police != 0)
            break;
        menuItem(app, place, record, kCarItems, kCarItemOn, kCarColours);
    }
    putWord16(app, place * 2 + kCarItems, 0);
    // All the cars up to the one of id 0x21, its place kept.
    for (place = 0; s(place) < s(at(app, kCount)); ++place)
    {
        const auto record = recordAt(app, place);
        const auto id = idOf(app, place);
        if (numberOf(app, id) == kKnockoutId)
        {
            put(app, kCar21, place);
            break;
        }
        menuItem(app, place, record, kAllItems, kAllItemOn, kAllColours);
    }
    putWord16(app, place * 2 + kAllItems, 0);
    buildClassLists(app);
    checkDuplicates(app);
    playerSpecs(app, u32(0));
    playerSpecs(app, u32(1));
    // Only as the game starts: the list is read again at every return to the menus, and while a car comes over the
    // network, where a box would hold up the connection.
    static bool told = false;
    if (!told)
    {
        told = true;
        const std::string text =
            noPlace.text(("There is room for " + std::to_string(kMostOwnCars) + " cars. Left out: ").c_str())
            + sameId.text("Two cars have the same number. Left out: ");
        if (!text.empty())
        {
            // The box waits for the player: the other threads run meanwhile.
            app->unlockContext();
            os::messageBox(text.c_str(), "Car folders", os::Box::plain);
            app->lockContext();
        }
    }
    return 0;
}

namespace
{

/* copyCarAsNew's path to the new folder's car.viv. */
void newVivPath(App* app, u32 path, u32 folder)
{
    copyString(app, path, folder);
    endPath(app, path);
    appendString(app, path, kCarViv);
}

/* 0x43ae60's: a copy of the car `car` as a new car named `name`: a new
 * folder ("%04X") in the carmodel folder, the car's car.viv copied into it,
 * its fedata.<language> entry given the name and a new id (CoCreateGuid),
 * the .viv written back; the list loaded again and the new car's record
 * given back -- the folder removed and 0 where it fails.  The entry's done
 * again while it is found: the ids' loop leaves the languages' count at 4
 * (the game's bug), the language is always the game's.  edx as the code
 * leaves it.  No caller in the game. */
u32 copyAsNew(App* app, u32 name, u32 car)
{
    const arena::Locals frame(app, 0x604, 4 + 0x14);
    // The frame's: the .viv's length (handed to callees), the paths.
    const u32 vivBytes = frame - 0x18;
    const u32 vivPath = frame - 0x154, carVivPath = frame - 0x280, folder = frame - 0x3ac;
    const u32 carFolderPath = frame - 0x4d8, models = frame - 0x604;
    const auto fail = [&]() -> u32 {
        removeAll(app, arena::text(app, folder));
        return 0;
    };
    copyString(app, models, kCarmodelPath);
    endPath(app, models);
    copyString(app, folder, models);
    // The new folder's name after the carmodel folder's path.
    freeFolderName(app, arena::text(app, models), folder + stringLength(app, folder), kHexFolder);
    const auto made = crt::mkdir(app, folder);
    if (made != 0)
        return 0;
    // The car's car.viv copied into the new folder.
    copyString(app, carFolderPath, models);
    const auto carFolder = carFolderAt(app, car);
    appendString(app, carFolderPath, carFolder);
    newVivPath(app, carVivPath, carFolderPath);
    newVivPath(app, vivPath, folder);
    frontend::raceloading::copyFile(app, vivPath, carVivPath);
    newVivPath(app, vivPath, folder);
    const auto data = ea::loadQuietly(app, vivPath, u32(0x10));
    // The .viv parsed; the frame's word, never set, where it is not loaded.
    u32 viv = at(app, frame - 0xc);
    if (data != 0)
    {
        const auto parsed = openCache(app, data);
        viv = parsed;
    }
    release(app, data);
    // The fedata's entry: the name added, a new id.
    for (u32 language = 0; s(language) < 7; ++language)
    {
        const auto languageName = frontend::raceloading::screenSizeNumber(app);
        printTo(app, {vivPath, kFedataName, languageName});
        const auto entry = findCached(app, viv, vivPath);
        if (entry == 0)
            continue;
        const auto block = allocate(app, at(app, entry + 0x20) + stringLength(app, name) + 1);
        if (block == 0)
            continue;
        moveBytes(app, block, at(app, entry + 0x24), at(app, entry + 0x20));
        moveBytes(app, at(app, entry + 0x20) + block, name, stringLength(app, name) + 1);
        put(app, block + 0x37, at(app, entry + 0x20));
        release(app, at(app, entry + 0x24));
        put(app, entry + 0x24, block);
        put(app, entry + 0x20, at(app, entry + 0x20) + stringLength(app, name) + 1);
        // The entry's new id: the port makes none (it says so in the log), so the copy fails here.
        os::debugBreak();
        return fail();
    }
    // The .viv written over the copy, the list loaded again.
    newVivPath(app, vivPath, folder);
    crt::remove(app, vivPath);
    const auto saved = packedCache(app, viv, vivBytes);
    if (saved != 0 && at(app, vivBytes) != 0)
        saveBlockQuietly(app, vivPath, saved, at(app, vivBytes));
    release(app, saved);
    const auto loaded = loadCars(app);
    if (loaded != 0)
        return fail();
    const auto place = placeByName(app, name);
    return recordAt(app, place);
}

/* 0x43ba30's: the dword `word` byte-swapped in place (its bytes as memory holds them); the dword
 * swapped. */
u32 swapInPlace(u32& word)
{
    u8 bytes[4];
    std::memcpy(bytes, &word, sizeof bytes);
    u32 swapped = 0;
    for (u32 i = 0; i < 4; ++i)
        swapped |= u32(bytes[i]) << (8 * (3 - i));
    word = swapped;
    return swapped;
}

/* 0x43ba70's: the dword `value` written big-endian to the file: fwrite's answer. */
u32 writeSwapped(App* app, u32 file, u32 value)
{
    u32 word = value;
    swapInPlace(word);
    return crt::host::fwrite(app, static_cast<const void*>(&word), 4u, 1u, file);
}

}  // namespace

/* 0x43baa0's: the carp.txt beside the .viv at `vivPath` appended to it, 0x200
 * bytes a time, and its first entry (+0x10, +0x14) pointed at it: where it
 * starts (the .viv's old length) and how long it is, big-endian.  The .viv's
 * fclose's answer. */
u32 appendCarp(App* app, u32 vivPath)
{
    char carpPath[0x10c];
    char buffer[0x200];
    copyText(app, carpPath, vivPath);
    // strrchr's '\' (the runtime's answers as the host's): carp.txt after it -- at 1 where there is
    // none, as the code copies it after strrchr's 0.
    char* const slash = std::strrchr(carpPath, char(kBackslash));
    if (slash != nullptr)
        copyText(app, slash + 1, kCarpTxt);
    else
        copyString(app, 1, kCarpTxt);
    const auto viv = crt::fopen(app, vivPath, kReadUpdate);
    const auto carp = crt::host::fopen(app, carpPath, arena::text(app, kReadBinary));
    crt::fseek(app, viv, 0, kSeekEnd);
    const auto vivLength = crt::ftell(app, viv);
    crt::fseek(app, carp, 0, kSeekEnd);
    const auto carpLength = crt::ftell(app, carp);
    crt::fseek(app, carp, 0, kSeekStart);
    for (;;)
    {
        const auto read = crt::host::fread(app, static_cast<void*>(buffer), 1u, 0x200u, carp);
        if (read == 0)
            break;
        crt::host::fwrite(app, static_cast<const void*>(buffer), 1u, read, viv);
        if (read != 0x200)
            break;
    }
    crt::fclose(app, carp);
    crt::fseek(app, viv, 0x10, kSeekStart);
    writeSwapped(app, viv, vivLength);
    crt::fseek(app, viv, 0x14, kSeekStart);
    writeSwapped(app, viv, carpLength);
    return crt::fclose(app, viv);
}

/* 0x43bc40's: the string at `name` made the last car loaded's name, as much of
 * it as the record has room for.  The code hands it to sprintf as the format,
 * with the room (0x100) its argument: the name comes from another machine, and
 * a % in it would write where it likes.  0. */
u32 nameLastCar(App* app, u32 name)
{
    const u32 car = at(app, kLastCar);
    if (car == 0)
        return 0;
    constexpr u32 kNameRoom = kRecFolder - kRecName;
    crt::strncpy(app, car + kRecName, name, kNameRoom - 1);
    putByte(app, car + kRecName + kNameRoom - 1, 0);
    return 0;
}

/* Whether the last car the last loadCars read is the one in the folder `folder`. */
bool lastCarIn(App* app, const char* folder)
{
    const u32 car = at(app, kLastCar);
    return car != 0 && std::strcmp(arena::text(app, car + kRecFolder), folder) == 0;
}

/* 0x43bc00: the 16 bytes at `id` made the last car loaded's id; the count
 * copied (rep movsd's), 0 where there is none. */
u32 setLastId(App* app, u32 id)
{
    const u32 car = at(app, kLastCar);
    if (car != 0)
        moveBytes(app, car + kRecId, id, kIdBytes);
    return car != 0 ? kIdBytes : 0;
}

/* 0x43bc70: `flags` made the last car loaded's flags; the car. */
u32 setLastFlags(App* app, u32 flags)
{
    const u32 car = at(app, kLastCar);
    if (car != 0)
        put(app, car + kRecFlags, flags);
    return car;
}

/* 0x43bc90: the last car loaded given flag 8 (put after the others by
 * sortCars); the car. */
u32 markLastAfterOthers(App* app)
{
    const u32 car = at(app, kLastCar);
    if (car != 0)
        putByte(app, car + kRecFlags, byte(app, car + kRecFlags) | kAfterOthers);
    return car;
}

/* The typed cores of the thunks above, for callers that call them as C++ (native_load_cardb.h). */
void slashAdded(App* app, u32 path)
{
    endPath(app, path);
}

u32 folderRemoved(App* app, u32 folder)
{
    return removeAll(app, arena::text(app, folder));
}

u32 host::folderRemoved(App* app, const char* folder)
{
    return removeAll(app, folder);
}

u32 firstSubfolderIn(App* app, u32 folder)
{
    return firstFound(app, kFolders, arena::text(app, folder));
}

u32 nextSubfolderFound(App* app)
{
    return nextFound(app, kFolders);
}

u32 firstFileIn(App* app, u32 folder)
{
    return firstFound(app, kFiles, arena::text(app, folder));
}

u32 nextFileFound(App* app)
{
    return nextFound(app, kFiles);
}

u32 firstListedCar(App* app)
{
    return firstListed(app);
}

u32 nextListedCar(App* app)
{
    return nextListed(app);
}

u32 carsListed(App* app)
{
    return at(app, kCount);
}

u32 classOfCar(App* app, u32 car)
{
    return classOf(app, car);
}

u32 numericIdOf(App* app, u32 car)
{
    return hasNumericId(app, car);
}

u32 flag40Of(App* app, u32 car)
{
    return flagsOf(app, car, kFlag40);
}

u32 flag4Of(App* app, u32 car)
{
    return flagsOf(app, car, kFlag4);
}

u32 bonusFlagOf(App* app, u32 car)
{
    return flagsOf(app, car, kBonus);
}

u32 classListsBuilt(App* app)
{
    return buildClassLists(app);
}

u32 bonusLocked(App* app, u32 record)
{
    return lockedBonus(app, record);
}

u32 fecTextOf(App* app, u32 texts, u32 index)
{
    return textAt(app, texts, index);
}

void fecPathOf(App* app, u32 car, u32 path)
{
    fecPath(app, car, path);
}

u32 fecWritten(App* app, u32 path, u32 record)
{
    return writeFec(app, arena::text(app, path), record);
}

void host::fecPathOf(App* app, u32 car, char* path)
{
    fecHostPath(app, car, path);
}

u32 host::fecWritten(App* app, const char* path, u32 record)
{
    return writeFec(app, path, record);
}

u32 placeholderViv(App*)
{
    return kPlaceViv;
}

}  // namespace load
}  // namespace nfs3hp
