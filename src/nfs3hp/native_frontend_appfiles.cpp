#include "native_frontend_appfiles.h"
#include "native_ea_net.h"
#include "crt.h"
#include "native_game.h"
#include "native_carstate.h"
#include "native_controls_input.h"
#include "native_ea_files.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_glue.h"
#include "native_frontend_hudelements.h"
#include "native_frontend_hudlayout.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_eamisc.h"
#include "native_frontend_moviedisplay.h"
#include "native_frontend_netlibrary.h"
#include "port_snd_calls.h"
#include "native_frontend_netlinks.h"
#include "native_frontend_netsession.h"
#include "native_frontend_rendereffects.h"
#include "native_frontend_renderformats.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_eashapes.h"
#include "native_frontend_debugscreen.h"
#include "native_frontend_appwindow.h"
#include "native_load_saves.h"
#include "native_mix.h"
#include "port_snd_stream_calls.h"
#include "port_text.h"
#include "native_frontend.h"
#include <SDL3/SDL.h>
#include "port_timer.h"
#include <nfs3hp.h>
#include <game_float.h>
#include "os_files.h"
#include "os_system.h"
#include "native_render.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <cstddef>
#include <cstdio>

/* What sat among the C runtime in the rough map, decompiled, most of it the game's
 * and EA's own libraries:
 *
 *   the car's data      carp.txt read into a car's performance record, field by field,
 *                       and what the file left out filled from the default record;
 *   the HUD editor      an element dragged or resized with the mouse;
 *   the file loader     EA's asynchronous reader, its thread and its queues;
 *   the rest            the command line, the error box's text, the window's fields, the
 *                       timer, and the small functions the libraries share.
 *
 * All of the game's state stays in arena memory.  Each function's typed core takes its
 * arguments as parameters and hands back its result; what the game's code leaves in the
 * registers it does not save is not kept (no caller reads it).  Its calls of typed cores are C++
 *; what the game's data holds a function's address for is called by a switch over
 * the functions it can hold. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::Float;
using nfs::u16;
using nfs::u32;
using nfs::u8;
using nfs::s32;

// The C library's character classes, indexed by the character plus one: this bit is a digit.
constexpr u32 kCharacterClass = 0x564ef0;
constexpr std::uint8_t kClassDigit = 0x20;

bool isDigit(const Arena& arena, u32 classIndex)
{
    return (arena.byte(kCharacterClass + classIndex) & kClassDigit) != 0;
}

void copyDwords(Arena& arena, u32 to, u32 from, u32 count)
{
    arena.copyDwords(to, from, count);
}

/* A float moved as `fld dword; fstp dword` moves it. */
void moveFloat(Arena& arena, u32 to, u32 from)
{
    arena.setFloat(to, arena.floatAt(from));
}

/* What a wait does each time round, as the game's code has it at the head of its loop:
 * the game's lock let go, the thread's turn given up, and a safepoint. */
void giveWayInWait(nfs::App* app)
{
    app->unlockContext();
    SDL_Delay(0);
    app->lockContext();
    app->safepoint();
}

/* ---------------------------------------------------------------------------
 * carp.txt: a car's performance data
 * ------------------------------------------------------------------------- */

constexpr u32 kCarFileOffset = 0x55ed88;    // how far into the file the reader has come
constexpr u32 kCarFieldRead = 0x55ed8c;     // a byte a field, 1 when the file gave it
constexpr u32 kCarDefaults = 0x55f874;      // a record laid out as the car's, the defaults
constexpr u32 kCarFieldCount = 0x50;

enum class CarValue : std::uint8_t
{
    Integer,
    Float,
    Byte,
    Fixed,      // a float in the file, 16.16 in the record
};

/* A field of the file: where its values go in the record, and how many there are. */
struct CarField
{
    CarValue kind;
    std::uint16_t offset;
    std::uint8_t count;
};

constexpr CarValue I = CarValue::Integer, F = CarValue::Float, B = CarValue::Byte, X = CarValue::Fixed;

constexpr CarField kCarFields[kCarFieldCount] = {
    { I, 0, 1 },       // the first: an integer handed back to the caller, not in the record
    { I, 0x000, 1 },   { F, 0x004, 1 }, { I, 0x008, 1 },    { I, 0x00c, 1 },
    { I, 0x010, 1 },   { I, 0x014, 8 },  { I, 0x034, 8 },    { F, 0x094, 8 },
    { F, 0x0b4, 8 },   { F, 0x054, 8 }, { F, 0x074, 8 },    { F, 0x0d4, 8 },
    { F, 0x0f4, 8 },   { F, 0x114, 0x29 }, { F, 0x1b8, 1 }, { F, 0x1bc, 1 },
    { I, 0x1c0, 1 },   { I, 0x1c4, 1 },  { F, 0x1c8, 1 },   { F, 0x1cc, 1 },
    { F, 0x1d0, 1 },  { B, 0x1d4, 1 },  { F, 0x1d8, 1 },   { F, 0x1dc, 1 },
    { B, 0x1e0, 8 },  { B, 0x1e8, 8 }, { F, 0x1f0, 8 },   { F, 0x210, 8 },
    { F, 0x230, 1 },  { F, 0x234, 1 }, { I, 0x238, 1 },    { F, 0x23c, 1 },
    { F, 0x240, 1 },  { F, 0x244, 1 }, { F, 0x248, 1 },   { F, 0x24c, 1 },
    { F, 0x250, 1 },  { F, 0x254, 1 }, { F, 0x258, 1 },   { I, 0x25c, 3 },
    { I, 0x268, 3 },   { F, 0x274, 1 }, { F, 0x278, 1 },   { F, 0x27c, 1 },
    { F, 0x280, 1 },  { I, 0x284, 1 },  { I, 0x288, 1 },    { F, 0x28c, 1 },
    { F, 0x290, 1 },  { F, 0x294, 1 }, { F, 0x298, 1 },   { I, 0x29c, 1 },
    { F, 0x2a0, 1 },  { I, 0x2a4, 1 },  { I, 0x2a8, 1 },    { I, 0x2ac, 1 },
    { F, 0x2b0, 1 },  { F, 0x2b4, 1 }, { F, 0x2b8, 1 },   { I, 0x2bc, 1 },
    { X, 0x2c0, 1 },   { F, 0x2c4, 1 }, { F, 0x2c8, 1 },   { F, 0x2cc, 1 },
    { F, 0x2d0, 1 },  { F, 0x2d4, 1 }, { F, 0x2d8, 1 },   { F, 0x2dc, 1 },
    { F, 0x2e0, 1 },  { F, 0x2e4, 1 }, { F, 0x2e8, 1 },
    // Eight fields of fourteen floats, a table in eight rows.
    { F, 0x2ec + 0x38 * 0, 14 }, { F, 0x2ec + 0x38 * 1, 14 }, { F, 0x2ec + 0x38 * 2, 14 },
    { F, 0x2ec + 0x38 * 3, 14 },  { F, 0x2ec + 0x38 * 4, 14 }, { F, 0x2ec + 0x38 * 5, 14 },
    { F, 0x2ec + 0x38 * 6, 14 }, { F, 0x2ec + 0x38 * 7, 14 },
};

constexpr u32 kFieldReturned = 0;           // handed back through the caller's pointer
constexpr u32 kFieldMarkedPerValue = 26;    // its code marks it read after every value
constexpr u32 kFieldDefaultOddOne = 1;      // from elsewhere, not the default record
constexpr u32 kFieldDefaultWrongPlace = 16; // its default goes to the field before it
constexpr u32 kFieldFirstTableRow = 72;

// The room carDataRead has for a line, its 0 too.
constexpr u32 kCarLineBytes = 0x7d0;

/* The `wanted`-th number of a line, as 0x4b0700 and 0x4b07d0 pick it: runs of digits and the
 * like, counted by what separates them, the end of the line one of those -- and past it, the line's
 * buffer as it is, when the line has fewer (port: to the buffer's end, kCarLineBytes, and no further). */
template <typename Numeric>
std::string gatheredNumber(const char* line, u32 wanted, Numeric isNumeric)
{
    std::string number;
    std::int16_t separators = 0;
    const char* const end = line + kCarLineBytes;
    for (const char* at = line; at != end && std::int32_t(separators) <= s32(wanted); ++at)
    {
        const std::uint8_t c = std::uint8_t(*at);
        if (isNumeric(c))
        {
            if (s32(wanted) == std::int32_t(separators))
                number += char(c);
        }
        else
        {
            ++separators;
        }
    }
    return number;
}

/* The bytes at `address` of the game's memory as a host string reads them (its 0 too). */
const char* bytesAt(nfs::App* app, u32 address)
{
    return &app->getMemory<char>(address);
}

/* sprintf's text of the format at `format` with `words`, made on the host (crt::host::format). */
std::string formatted(nfs::App* app, u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(app, format, words);
    return text;
}

/* The game's format at `format` with its `n`th "%s" (counted from 0; one with no flags, width or
 * precision) made the host text `text` itself, each '%' of it doubled: __prtf copies such a string's
 * bytes as they are, and makes a "%%" a '%', so the format then makes what the game's makes with
 * `text` there, the words that string took left out. */
std::string withText(nfs::App* app, u32 format, unsigned n, const std::string& text)
{
    std::string spliced = bytesAt(app, format);
    std::size_t at = spliced.find("%s");
    for (; n != 0 && at != std::string::npos; --n)
        at = spliced.find("%s", at + 2);
    NFS2_ASSERT(at != std::string::npos);
    std::string escaped;
    for (const char c : text)
    {
        escaped += c;
        if (c == '%')
            escaped += '%';
    }
    spliced.replace(at, 2, escaped);
    return spliced;
}

}

/* 0x4b0700: the wanted integer of a line of values, 0 if what it found has anything but
 * digits and minus signs in it. */
u32 frontend::appfiles::carDataReadInteger(App* app, const char* line, u32 wanted)
{
    Arena arena(app);
    const std::string number = gatheredNumber(line, wanted, [&](std::uint8_t c) {
        return isDigit(arena, std::uint8_t(c + 1)) || c == '-';
    });
    const u32 value = crt::host::atoi(app, number.c_str());
    for (const char ch : number)
    {
        const std::uint8_t c = std::uint8_t(ch);
        if (!isDigit(arena, std::uint8_t(c + 1)) && c != '-')
            return 0;
    }
    return value;
}

/* 0x4b07b0: the same, for a field the caller keeps a byte of. */
u32 frontend::appfiles::carDataReadByte(App* app, const char* line, u32 wanted)
{
    return carDataReadInteger(app, line, wanted);
}

/* A float's bits as the float, as fld dword loads it. */
static Float floatOfBits(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return Float(value);
}

/* 0x4b07d0: the wanted float of a line of values, its bits in eax (the float itself its thunk
 * leaves on the x87, as the code does); 0 if what it found has anything but digits, points and minus
 * signs in it. */
u32 frontend::appfiles::carDataReadFloat(App* app, const char* line, u32 wanted)
{
    Arena arena(app);
    const std::string number = gatheredNumber(line, wanted, [&](std::uint8_t c) {
        return isDigit(arena, std::uint8_t(c + 1)) || c == '.' || c == '-';
    });
    const float parsed = float(crt::host::strtod(app, number.c_str(), nullptr));
    u32 bits;
    std::memcpy(&bits, &parsed, sizeof bits);
    for (const char ch : number)
    {
        const std::uint8_t c = std::uint8_t(ch);
        const u32 classIndex = std::uint8_t(c + 1);
        if (!isDigit(arena, classIndex) && c != '.' && c != '-')
        {
            bits = 0;
            break;
        }
    }
    return bits;
}

/* 0x4b08b0: a float of the file as 16.16 fixed point. */
u32 frontend::appfiles::carDataReadFixed(App* app, const char* line, u32 wanted)
{
    constexpr u32 kToFixed = 0x53eac0;    // a double
    const Float value = floatOfBits(carDataReadFloat(app, line, wanted));
    const Float scale = Float(app->getMemory<double>(kToFixed));
    return u32(fp::toInteger<s32>(fp::mul(value, scale)));
}

/* 0x4b0900: whether a line starts with a digit or a minus sign: values, not a key. */
u32 frontend::appfiles::carDataLineHasValues(App* app, const char* line)
{
    Arena arena(app);
    const std::uint8_t first = std::uint8_t(line[0]);
    return isDigit(arena, std::uint8_t(first + 1)) || first == '-' ? 1 : 0;
}

namespace
{
// The name (an arena address of its text) and number of each car field's key -- nfs3.exe 0x4af3b0.
struct CarKey
{
    u32 name;
    s32 number;
};
constexpr CarKey kKeys[kCarFieldCount] = {
    { 0x53e730, 0 },
    { 0x53e73c, 1 },
    { 0x53e748, 2 },
    { 0x53e754, 3 },
    { 0x53e754, 75 },
    { 0x53e760, 4 },
    { 0x53e76c, 5 },
    { 0x53e778, 6 },
    { 0x53e784, 7 },
    { 0x53e784, 76 },
    { 0x53e790, 8 },
    { 0x53e790, 77 },
    { 0x53e79c, 9 },
    { 0x53e79c, 78 },
    { 0x53e7a8, 10 },
    { 0x53e7b4, 11 },
    { 0x53e7b4, 79 },
    { 0x53e7c0, 12 },
    { 0x53e7cc, 13 },
    { 0x53e7d8, 14 },
    { 0x53e7e4, 15 },
    { 0x53e7f0, 16 },
    { 0x53e7fc, 17 },
    { 0x53e808, 18 },
    { 0x53e814, 19 },
    { 0x53e820, 20 },
    { 0x53e82c, 21 },
    { 0x53e838, 22 },
    { 0x53e844, 23 },
    { 0x53e850, 24 },
    { 0x53e85c, 25 },
    { 0x53e868, 26 },
    { 0x53e874, 27 },
    { 0x53e880, 28 },
    { 0x53e88c, 29 },
    { 0x53e898, 30 },
    { 0x53e8a4, 31 },
    { 0x53e8b0, 32 },
    { 0x53e8bc, 33 },
    { 0x53e8c8, 34 },
    { 0x53e8d4, 35 },
    { 0x53e8e0, 36 },
    { 0x53e8ec, 37 },
    { 0x53e8f8, 38 },
    { 0x53e904, 39 },
    { 0x53e910, 40 },
    { 0x53e91c, 41 },
    { 0x53e928, 42 },
    { 0x53e934, 43 },
    { 0x53e940, 44 },
    { 0x53e94c, 45 },
    { 0x53e958, 46 },
    { 0x53e964, 47 },
    { 0x53e970, 48 },
    { 0x53e97c, 49 },
    { 0x53e988, 50 },
    { 0x53e994, 51 },
    { 0x53e9a0, 52 },
    { 0x53e9ac, 53 },
    { 0x53e9b8, 54 },
    { 0x53e9c4, 55 },
    { 0x53e9d0, 56 },
    { 0x53e9dc, 57 },
    { 0x53e9e8, 58 },
    { 0x53e9f4, 59 },
    { 0x53ea00, 60 },
    { 0x53ea0c, 61 },
    { 0x53ea18, 62 },
    { 0x53ea24, 63 },
    { 0x53ea30, 64 },
    { 0x53ea3c, 65 },
    { 0x53ea48, 66 },
    { 0x53ea54, 67 },
    { 0x53ea60, 68 },
    { 0x53ea6c, 69 },
    { 0x53ea78, 70 },
    { 0x53ea84, 71 },
    { 0x53ea90, 72 },
    { 0x53ea9c, 73 },
    { 0x53eaa8, 74 }
};
}  // namespace

/* 0x4b0940: which field a line of the file is the key of: its name and its number in brackets
 * both somewhere in the line, by the table at 0x4af3b0.  1 and the field's index through the
 * pointer, or 0. */
u32 frontend::appfiles::carDataFindKey(App* app, const char* line, u32* indexOut)
{
    Arena arena(app);
    constexpr u32 kNumberFormat = 0x53ead0;
    char numbered[0x64] = {};
    for (u32 field = 0; field < kCarFieldCount; ++field)
    {
        const u32 name = kKeys[field].name;
        if (name == 0)
            continue;
        const u32 number = u32(kKeys[field].number);
        crt::host::sprintf(app, numbered, kNumberFormat, arena::Words{number});
        // strstr, the runtime's on the host's (crt_*.cpp): where it is, or none.
        if (std::strstr(line, bytesAt(app, name)) == nullptr)
            continue;
        if (std::strstr(line, numbered) != nullptr)
        {
            *indexOut = field;
            return 1;
        }
    }
    return 0;
}

/* 0x4b09d0: the next line of the file, lowered and without its spaces, into `out`; where the
 * file stands is kept at 0x55ed88 and handed back.  port: `out` has room for `size` bytes, and a longer
 * line is cut to them, the file read on to its end (the code wrote past its buffer: a damaged file's). */
u32 frontend::appfiles::carDataNextLine(App* app, u32 text, char* out, u32 size, u32 length)
{
    Arena arena(app);
    const s32 last = s32(length - 1);
    u32 position = arena.dword(kCarFileOffset);
    if (text != 0 && s32(position) <= last)
    {
        std::uint8_t c = arena.byte(text + position);
        while ((c == 0 || c == '\r' || c == '\n') && s32(position) < last)
        {
            ++position;
            c = arena.byte(text + position);
        }
        u32 written = 0;
        while (c != '\r' && c != '\n' && s32(position) < last)
        {
            arena.setDword(kCarFileOffset, position);
            if (c != ' ' && written + 1 < size)
            {
                const u32 lowered = crt::tolower(arena.app(), c);
                ++written;
                out[written - 1] = char(u8(lowered));
            }
            position = arena.dword(kCarFileOffset) + 1;
            c = arena.byte(text + position);
        }
        out[written] = 0;
    }
    arena.setDword(kCarFileOffset, position);
    return position;
}

/* 0x4b0bb0: the fields the file did not give, from the default record at 0x55f874; or, with
 * edx not 0, the whole default record. */
u32 frontend::appfiles::carDataFillDefaults(App* app, u32 record, u32 whole)
{
    Arena arena(app);
    constexpr u32 kRecordBytes = 0x4ac;
    constexpr u32 kFirstField = 0x55f3c8;
    constexpr u32 kTableFloats = 0x70;
    if (record == 0)
        return 0;
    if (whole != 0)
    {
        copyDwords(arena, record, kCarDefaults, kRecordBytes / 4);
        return kRecordBytes;
    }
    for (u32 index = 0; index < kCarFieldCount; ++index)
    {
        if (arena.byte(kCarFieldRead + index) != 0 || index == kFieldReturned)
            continue;
        const CarField& field = kCarFields[index];
        const u32 from = kCarDefaults + field.offset, to = record + field.offset;
        if (index == kFieldDefaultOddOne)
            arena.setDword(record, arena.dword(kFirstField));
        else if (index == kFieldDefaultWrongPlace)
            arena.setDword(to - 4, arena.dword(from));
        else if (index >= kFieldFirstTableRow)
        {
            const u32 table = kCarFields[kFieldFirstTableRow].offset;
            for (u32 i = 0; i < kTableFloats; ++i)
                moveFloat(arena, record + table + 4 * i, kCarDefaults + table + 4 * i);
        }
        else if (field.count == 1 && field.kind != CarValue::Byte)
            arena.setDword(to, arena.dword(from));
        else
            for (u32 i = 0; i < field.count; ++i)
            {
                if (field.kind == CarValue::Byte)
                    arena.setByte(to + i, arena.byte(from + i));
                else if (field.kind == CarValue::Float)
                    moveFloat(arena, to + 4 * i, from + 4 * i);
                else
                    arena.setDword(to + 4 * i, arena.dword(from + 4 * i));
            }
    }
    return record;
}

/* 0x4b1380: carp.txt into a car's performance record: lines of keys, each followed by a line of
 * values.  The result is how many fields it gave; what it left out comes from the defaults. */
u32 frontend::appfiles::carDataRead(App* app, u32 record, u32 text, u32 length, u32 firstOut)
{
    Arena arena(app);
    // The line's buffer, kept from line to line: a number asked for past a line's end is read on
    // into what longer lines left there.
    char line[kCarLineBytes] = {};
    u32 fieldAt = 0;
    if (text == 0 || length == 0)
        return 0;
    arena.setDword(kCarFileOffset, 0);
    crt::memset(arena.app(), kCarFieldRead, 0, kCarFieldCount);

    const auto readField = [&](u32 index) {
        const CarField& field = kCarFields[index];
        const u32 to = record + field.offset;
        for (u32 i = 0; i < field.count; ++i)
        {
            if (field.kind == CarValue::Integer)
                arena.setDword(to + 4 * i, carDataReadInteger(app, line, i));
            else if (field.kind == CarValue::Fixed)
                arena.setDword(to + 4 * i, carDataReadFixed(app, line, i));
            else if (field.kind == CarValue::Byte)
                arena.setByte(to + i, u8(carDataReadByte(app, line, i)));
            else
            {
                arena.setFloat(to + 4 * i, float(floatOfBits(carDataReadFloat(app, line, i))));
            }
            if (index == kFieldMarkedPerValue)
                arena.setByte(kCarFieldRead + fieldAt, 1);
        }
    };

    u32 position = 0;
    bool keyFound = false;
    while (position < length - 1)
    {
        position = carDataNextLine(app, text, line, kCarLineBytes, length);
        if (carDataLineHasValues(app, line) == 0)
        {
            keyFound = carDataFindKey(app, line, &fieldAt) != 0;
            continue;
        }
        const u32 index = fieldAt;
        if (keyFound && arena.byte(kCarFieldRead + index) == 0 && index < kCarFieldCount)
        {
            if (index == kFieldReturned)
            {
                if (firstOut != 0)
                    arena.setDword(firstOut, carDataReadInteger(app, line, 0));
            }
            else
            {
                readField(index);
            }
            arena.setByte(kCarFieldRead + fieldAt, 1);
        }
        keyFound = false;
    }

    u32 fieldsRead = 0;
    for (u32 i = 0; i < kCarFieldCount; ++i)
        fieldsRead += arena.byte(kCarFieldRead + i);
    if (fieldsRead != kCarFieldCount)
    {
        carDataFillDefaults(app, record, 0);
    }
    // port: no more gears than the record's tables have places for (tuneHandling writes a number of each to the
    // car's), whatever a damaged file says: the first set's count and the second's.
    constexpr s32 kMostGears = 8;
    for (const u32 count : { record + 8, record + 0xc })
        arena.setDword(count, u32(std::clamp(s32(arena.dword(count)), 0, kMostGears)));
    return fieldsRead;
}

/* ---------------------------------------------------------------------------
 * Windows' side of things: the exception's name, NPS's DLLs, the install's paths
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kDllNames = 0x55eca0, kDllPath = 0x7a2020;
constexpr u32 kDllLoaded = 0x55ec80, kDllHandles = 0x55ec90;

/* strncat (0x4eedf0) of a host string, its loop byte for byte: at most `count` bytes of `added`
 * after the string at `to`, always ended. */
void appendText(Arena& arena, u32 to, const char* added, u32 count)
{
    u32 at = to;
    while (arena.byte(at) != 0)
        ++at;
    for (; count != 0; --count, ++at, ++added)
    {
        const std::uint8_t c = std::uint8_t(*added);
        arena.setByte(at, c);
        if (c == 0)
            break;
    }
    arena.setByte(at, 0);
}

}

/* 0x4a54f0: an NPS DLL loaded, and with edx 0 every function of it looked up into its slot.  The port has
 * no NPS DLL (EA's online service): every load fails, 0. */
u32 frontend::appfiles::npsLoadDll(App* app, u32 path, u32 type)
{
    NFS2_USE(app);
    NFS2_USE(path);
    NFS2_USE(type);
    return 0;
}

/* 0x4a5780: whether the settings' NPS key says this is a developer's install: 1 for any of the
 * five words at 0x53dab8.  The port has no such key: 0. */
u32 frontend::appfiles::npsDevelopMode(App* app)
{
    NFS2_USE(app);
    return 0;
}

/* 0x4a5880: the path of an NPS DLL from the settings, at 0x7a2020, with backslashes; on a
 * developer's install under the name's _DEVELOP value.  1 when it is there.  The port has no NPS key in its
 * settings: 0. */
u32 frontend::appfiles::npsDllPath(App* app, u32 type)
{
    NFS2_USE(app);
    NFS2_USE(type);
    return 0;
}
/* 0x4a59c0: an NPS DLL of a type loaded once; a message box if it cannot be. */
u32 frontend::appfiles::npsEnsureDll(App* app, u32 type)
{
    Arena arena(app);
    constexpr u32 kLoadFailedFormat = 0x53daf0, kLoadFailedTitle = 0x53db30, kNoPathFormat = 0x53db44, kNoPathTitle = 0x53db90;
    if (arena.dword(kDllLoaded + 4 * type) != 0)
        return 0;
    if (npsDllPath(app, type) == 1)
    {
        const u32 handle = npsLoadDll(app, kDllPath, type);
        arena.setDword(kDllHandles + 4 * type, handle);
        if (handle != 0)
        {
            arena.setDword(kDllLoaded + 4 * type, arena.dword(kDllLoaded + 4 * type) + 1);
            return 1;
        }
        // The system's error, which the port does not give: 0.
        const u32 error = 0;
        const std::string failed = formatted(app, kLoadFailedFormat, arena::Words{type, arena.dword(kDllNames + 4 * type), kDllPath, error});
        os::messageBox(failed.c_str(), arena::text(app, kLoadFailedTitle), os::Box::plain);
        os::debugText(failed.c_str());
        return 0;
    }
    const std::string noPath = formatted(app, kNoPathFormat, arena::Words{type, arena.dword(kDllNames + 4 * type)});
    os::messageBox(noPath.c_str(), arena::text(app, kNoPathTitle), os::Box::plain);
    return 0;
}

namespace
{

// The game's six languages, English first: their names, and their texts' files (text.eng ...).
constexpr u32 kLanguageNames = 0x55fd24, kLanguageFiles = 0x563a68, kLanguageCount = 6;
// Swedish has no voices of its own on a disc: the game speaks English to it.
constexpr u32 kEnglish = 0, kSwedish = 5;

// Whose voices are heard (speechLanguage).
u32 s_speechLanguage = kEnglish;

std::string languageName(nfs::App* app, u32 language)
{
    return arena::text(app, Arena(app).dword(kLanguageNames + 4 * language));
}

/* Whether the data has the texts of `language`: a disc carries those of all six. */
bool written(nfs::App* app, u32 language)
{
    const std::string path = std::string("fedata\\text\\") + arena::text(app, Arena(app).dword(kLanguageFiles + 4 * language));
    return os::files::isFile(path.c_str());
}

/* Whether the data has the voices of `language`, which a disc carries of its own edition alone: the race's
 * countdown in gamedata\audio\speech\<language>\, by the name the game asks it by.  The launcher's list goes
 * by the same file (GameLanguages). */
bool spoken(nfs::App* app, u32 language)
{
    static const char* const kCountdowns[kLanguageCount] = {"cnteng", "cntger", "cntfrn", "cntspn", "cntitl", "cnteng"};
    const std::string path =
        "gamedata\\audio\\speech\\" + languageName(app, language) + "\\" + kCountdowns[language] + ".bnk";
    return os::files::isFile(path.c_str());
}

/* The language named in the environment's `variable`, where the data has it (`there`); kLanguageCount for
 * none, or one it has not got. */
u32 languageAsked(nfs::App* app, const char* variable, bool (*there)(nfs::App*, u32))
{
    const char* const asked = SDL_getenv(variable);
    for (u32 language = 0; asked != nullptr && language < kLanguageCount; ++language)
        if (SDL_strcasecmp(asked, languageName(app, language).c_str()) == 0 && there(app, language))
            return language;
    return kLanguageCount;
}

/* The language of the texts, and whose voices go with them: what the player chose in the launcher
 * (NFS_GAME_LANGUAGE, NFS_GAME_SPEECH), where the data has it.  Nothing chosen, the texts are in the language of
 * the data's own voices (the first of the six it has; English with none), and the voices in the texts', or the
 * data's own where it has not got those. */
u32 languageChosen(nfs::App* app)
{
    u32 own = 0;
    while (own < kLanguageCount && !spoken(app, own))
        ++own;
    if (own == kLanguageCount)
        own = kEnglish;
    u32 language = languageAsked(app, "NFS_GAME_LANGUAGE", written);
    if (language == kLanguageCount)
        language = own;
    u32 speech = languageAsked(app, "NFS_GAME_SPEECH", spoken);
    if (speech == kLanguageCount)
        speech = spoken(app, language) ? language : language == kSwedish && spoken(app, kEnglish) ? kEnglish : own;
    s_speechLanguage = speech;
    SDL_Log("[LANGUAGE] texts %s, voices %s", languageName(app, language).c_str(), languageName(app, speech).c_str());
    return language;
}

}

// Whose voices the game's speech is in (installPathsSet's).
u32 frontend::appfiles::speechLanguage()
{
    return s_speechLanguage;
}

/* 0x4a6e10: the install's paths, the table at 0x7a2634 its 40 lines of 128 bytes, and its
 * language.  The original read them from install.win, which its installer wrote; the port has
 * the one install there is -- fedata\ and gamedata\ in the data's root -- and gives them itself.
 * Line 0 is the language; the others the folders the game puts a file's name after, as found by
 * watching every file the game opens.  The speech has a line for each language with voices of its
 * own, 10 to 14, English's Swedish's too.  A line the game never takes holds its own marker,
 * SLOTnn\, so a use of it shows in the log as a file not found in that folder.  The original's
 * reader stored its last line once more, as line 40 just past the table (fgets at the file's
 * end left it in place): so does this. */
void frontend::appfiles::installPathsSet(App* app)
{
    Arena arena(app);
    constexpr u32 kLines = 0x7a2634, kLinesBytes = 0x1400, kLineStride = 7, kLineCount = 40;
    constexpr u32 kLanguage = 0x7a3a50;
    const u32 language = languageChosen(app);
    const auto line = [&](u32 slot) -> std::string {
        switch (slot)
        {
        case 0: return languageName(app, language);
        case 2: return ".\\";
        case 3: return "gamedata\\tracks\\";
        case 5: return "gamedata\\carmodel\\";
        case 6: return "gamedata\\render\\pc\\";
        case 7: return "gamedata\\dashhud\\";
        case 8: return "gamedata\\audio\\pc\\";
        case 9: return "gamedata\\audio\\sfx\\";
        case 10:
        case 11:
        case 12:
        case 13:
        case 14:
        {
            const u32 speech = slot == 10 && speechLanguage() == kSwedish ? kSwedish : slot - 10;
            return "gamedata\\audio\\speech\\" + languageName(app, speech) + "\\";
        }
        case 15: return "fedata\\art\\";
        case 16: return "fedata\\text\\";
        case 17: return "fedata\\text\\";
        case 18: return "fedata\\save\\";
        case 19: return "fedata\\stats\\";
        case 20: return "fedata\\config\\";
        case 21: return "fedata\\stats\\carspecs\\";
        case 22: return "fedata\\art\\slides\\";
        case 23: return "fedata\\art\\track\\";
        case 24: return "fedata\\art\\showcase\\";
        case 25: return "fedata\\movies\\";
        default:
        {
            char marker[16];
            std::snprintf(marker, sizeof marker, "SLOT%02u\\", unsigned(slot));
            return marker;
        }
        }
    };
    crt::memset(arena.app(), kLines, 0, kLinesBytes);
    for (u32 slot = 0; slot < kLineCount; ++slot)
        arena::putText(app, kLines + (slot << kLineStride), line(slot).c_str());
    arena::putText(app, kLines + (kLineCount << kLineStride), line(kLineCount - 1).c_str());
    arena.setDword(kLanguage, language);
}

/* 0x4f0330: findfirst: the first file, not a folder, a pattern finds, its path at 0x9f0ac9.  The
 * search is kept at 0x5651d4 (-1 for none); the name found is put after the pattern's folder as
 * strncat puts it. */
u32 frontend::appfiles::findFirstFile(App* app, u32 pattern)
{
    return host::findFirstFile(app, arena::text(app, pattern));
}

u32 frontend::appfiles::host::findFirstFile(App* app, const char* pattern)
{
    Arena arena(app);
    constexpr u32 kHandle = 0x5651d4, kPattern = 0x9f09c4, kPatternFolder = 0x9f09c0, kFound = 0x9f0ac9;
    constexpr u32 kPathMost = 0x104;
    if (arena.dword(kHandle) != 0xffffffffu)
        os::files::findClose(arena.dword(kHandle));
    // strncpy, the runtime's on the host's (crt_*.cpp): the pattern, zeros to make up the room.
    std::strncpy(arena::memory(app, kPattern), pattern, kPathMost);
    s32 folder = s32(arena.length(kPattern));
    while (folder > 0 && arena.byte(kPattern + folder) != '\\' && arena.byte(kPattern + folder) != ':')
        --folder;
    if (folder != 0)
        ++folder;
    arena.setDword(kPatternFolder, u32(folder));
    os::files::Found found;
    const auto search = os::files::findFirst(app, arena::text(app, kPattern), found);
    arena.setDword(kHandle, search.value_or(0xffffffffu));
    if (!search)
        return 0;
    const u32 kept = arena.dword(kPatternFolder);
    arena.setByte(kFound + kept, 0);
    crt::strncpy(arena.app(), kFound, kPattern, kept);
    appendText(arena, kFound, found.name.c_str(), kPathMost);
    if (os::files::isFile(arena::text(app, kFound)))
        return kFound;
    return findNextFile(app);
}

/* 0x4f0280: findnext: the next file, not a folder, or 0 and the search closed. */
u32 frontend::appfiles::findNextFile(App* app)
{
    Arena arena(app);
    constexpr u32 kHandle = 0x5651d4, kPattern = 0x9f09c4, kPatternFolder = 0x9f09c0, kFound = 0x9f0ac9;
    constexpr u32 kPathMost = 0x104;
    if (arena.dword(kHandle) == 0xffffffffu)
        return 0;
    os::files::Found found;
    for (;;)
    {
        if (!os::files::findNext(app, arena.dword(kHandle), found))
        {
            os::files::findClose(arena.dword(kHandle));
            arena.setDword(kHandle, 0xffffffffu);
            return 0;
        }
        const u32 kept = arena.dword(kPatternFolder);
        arena.setByte(kFound + kept, 0);
        crt::strncpy(arena.app(), kFound, kPattern, kept);
        appendText(arena, kFound, found.name.c_str(), kPathMost);
        if (os::files::isFile(arena::text(app, kFound)))
            return kFound;
    }
}

/* 0x4a46f0: the colour of a car's badge in the showcase, by the words in its name. */
u32 frontend::appfiles::carBadgeColour(App* app)
{
    Arena arena(app);
    constexpr u32 kCarNameTexts = 0x554fa8;
    constexpr u32 kOtherColour = 0xff4060a0;
    struct Badge
    {
        u32 word, colour;
    };
    static constexpr Badge kBadges[] = {
        { 0x53cf40, 0xfffbb829 }, { 0x53cf48, 0xff64ffff }, { 0x53cf50, 0xff0000ff },
        { 0x53cf5c, 0xff0000ff }, { 0x53cf68, 0xffc02028 }, { 0x53cf70, 0xffbbeeff },
    };
    const std::int16_t id = std::int16_t(arena.word(kCarNameTexts + 2 * gameSettings(arena).players[0].car));
    // The game's code hands it edx as it has it, which only the controllers' names would hand on (and
    // set their own): none here.
    const u32 name = u32(port::text::lineText(app, std::int32_t(id), u32(0)));
    for (const Badge& badge : kBadges)
        if (crt::strstr(arena.app(), name, badge.word) != 0)
            return badge.colour;
    return kOtherColour;
}

/* ---------------------------------------------------------------------------
 * The window's description checked (win\validwin.c)
 * ------------------------------------------------------------------------- */

namespace
{
constexpr u32 kErrorFile = 0x552190, kErrorFunction = 0x552194, kErrorLine = 0x552198;
}

/* 0x4f4920: a field of a window's description within its limits; an error if not and the
 * check is on.  Stack: the most, and whether the field is one the game must have. */
u32 frontend::appfiles::windowCheckField(App* app, u32 window, u32 value, u32 name, u32 least, u32 most,
                                       u32 wanted)
{
    Arena arena(app);
    constexpr u32 kChecking = 0x56440c, kFile = 0x54cf04, kFunction = 0x54cf14;
    if (s32(value) >= s32(least) && s32(value) <= s32(most))
        return 1;
    if (arena.dword(kChecking) == 0)
        return 0;
    arena.setDword(kErrorFile, kFile);
    arena.setDword(kErrorFunction, kFunction);
    const u32 at4 = arena.dword(window + 4), at8 = arena.dword(window + 8);
    const u32 kindByte = arena.byte(window + 0x1c);
    if (least == most)
    {
        arena.setDword(kErrorLine, wanted != 0 ? 0x14 : 0x16);
        ea::error(arena.app(), wanted != 0 ? 0x54cf28u : 0x54cf7cu, arena::Words{name, value, least, at4, at8, kindByte, window});
    }
    else
    {
        arena.setDword(kErrorLine, wanted != 0 ? 0x1b : 0x1d);
        ea::error(arena.app(), wanted != 0 ? 0x54cfd0u : 0x54d028u, arena::Words{name, value, least, most, at4, at8, kindByte, window});
    }
    return 0;
}

/* 0x4f4a80: a window's description checked, field by field: 1 when all are in their limits. */
u32 frontend::appfiles::windowCheck(App* app, u32 window)
{
    Arena arena(app);
    constexpr u32 kMagic = 0x57494e44;    // 'WIND'
    constexpr u32 kLargest = 0x4000;
    const auto check = [&](u32 value, u32 name, u32 least, u32 most, u32 wanted) {
        return windowCheckField(app, window, value, name, least, most, wanted);
    };
    u32 all = check(arena.dword(window), 0x54d080, kMagic, kMagic, 1);
    all &= check(arena.dword(window + 4), 0x54d084, 1, kLargest, 0);
    all &= check(arena.dword(window + 8), 0x54d08c, 1, kLargest, 0);
    all &= check(arena.byte(window + 0x1c), 0x54d094, 1, 0x20, 0);
    all &= check(arena.byte(window + 0x1d), 0x54d098, 0, 0x7f, 1);
    all &= check(arena.dword(window + 0xc), 0x54d0a0, 0, kLargest, 0);
    all &= check(arena.dword(window + 0x14), 0x54d0a8, 0, kLargest, 0);
    all &= check(arena.dword(window + 0x10), 0x54d0b0, 0, kLargest, 0);
    all &= check(arena.dword(window + 0x18), 0x54d0b8, 0, kLargest, 0);
    return all;
}

namespace
{

/* 0x4f0b60's body: `text`, at most `given` characters of it (0x100 at the most), run through the text's own measure
 * with its output turned aside: the box it covers into the four words. */
u32 measuredBox(nfs::App* app, const char* text, s32 given, u32* leftOut, u32* topOut, u32* widthOut,
                u32* heightOut)
{
    Arena arena(app);
    constexpr u32 kPenX = 0x5671f8, kPenY = 0x5671fc;
    constexpr u32 kBoxLeft = 0x9f0bdc, kBoxTop = 0x9f0bd8, kBoxRight = 0x9f0bd0, kBoxBottom = 0x9f0bd4;
    constexpr u32 kPutGlyph = 0x567288;
    constexpr u32 kLongest = 0x100;
    // The copy of the text's start the measure draws from: its end after the length, the rest zeros.
    char copy[kLongest + 1] = {};
    const u32 penX = arena.dword(kPenX), penY = arena.dword(kPenY);
    frontend::appfiles::textSetPen(app, 0, 0);
    arena.setDword(kBoxLeft, 0);
    arena.setDword(kBoxTop, 0);
    arena.setDword(kBoxRight, 0);
    arena.setDword(kBoxBottom, 0);
    const u32 length = given > s32(kLongest) ? kLongest : u32(given);
    std::strncpy(copy, text, length);
    const u32 put1 = arena.dword(kPutGlyph);
    arena.setDword(kPutGlyph, u32(frontend::ealibrary::GlyphDraw::Measure));
    if (copy[0] != 0)
    {
        frontend::ealibrary::host::textDrawAtPen(app, copy);
    }
    *leftOut = arena.dword(kBoxLeft);
    *topOut = arena.dword(kBoxTop);
    const s32 width = s32(arena.dword(kBoxRight) - arena.dword(kBoxLeft));
    const s32 least = s32(arena.dword(kPenX));
    *widthOut = u32(width < least ? least : width);
    *heightOut = arena.dword(kBoxBottom) - arena.dword(kBoxTop);
    frontend::appfiles::textSetPen(app, penX, penY);
    arena.setDword(kPutGlyph, put1);
    return put1;
}

}  // namespace

/* 0x4f0b60: a string run through the text's own measure (0x4efb50) with its output turned
 * aside: the box it covers, into host words. */
u32 frontend::appfiles::host::textMeasureBox(App* app, const char* text, s32 given, u32* leftOut,
                                         u32* topOut, u32* widthOut, u32* heightOut)
{
    return measuredBox(app, text, given, leftOut, topOut, widthOut, heightOut);
}

/* 0x4fb710: a shift key's lock light set to what is asked, by pressing it: 0 caps, 1 num, 2 scroll.
 * The port's keyboard has no lock lights: each is out (0), and the key pressed to light one is
 * nothing the port does -- 0 either way.  Any other lock is handed back. */
u32 frontend::appfiles::lockKeySet(App* app, u32 lock, u32 wanted)
{
    NFS2_USE(wanted);
    if (lock > 2)
        return lock;
    return 0;
}

/* ---------------------------------------------------------------------------
 * The command line
 * ------------------------------------------------------------------------- */

/* 0x4a5080: the game's command line, last word first: switches into the flags at 0x55eb2c and
 * the settings from 0x7a1fa0 on; a help or a word it does not know, and a box lists them.  0 then,
 * and when a server was asked for without what it takes; 1 otherwise. */
u32 frontend::appfiles::commandLineRead(App* app, u32 count, u32 words)
{
    Arena arena(app);
    constexpr u32 kSettings = 0x7a1fa0, kSettingsBytes = 0x7c;
    constexpr u32 kHelpWords = 0x55ec3c, kHelpWordCount = 5;
    constexpr u32 kFlags = 0x55eb2c, kFlagNames = 0x55eb34, kFlagCount = 0x21, kFlagHelps = 0x55ebb8;
    constexpr u32 kNumberedPrefix = 0x53d684, kNumberFormat = 0x53d68c, kNumbered = 0x55fdbc;
    constexpr std::uint8_t kNumberedFlag = 0x20;
    constexpr u32 kNameWords = 0x55ec50, kNameWordCount = 0xc;
    constexpr u32 kServerName = 0x7a1fa0, kServerNameMost = 0x3c, kPort = 0x7a1fdc, kCode = 0x7a1fe0, kCodeMost = 0xb;
    constexpr u32 kOtherNumbers = 0x7a1fec, kNeeded = 0x7a1ff8;
    constexpr u32 kUsage = 0x7a1ba0;
    // The number sscanf reads a switch's into.
    u32 number = 0;
    // sscanf of a part of the word, the number to `out`.
    const auto scanned = [&](const char* text, void* out) {
        const u32 fields = crt::host::sscanf(app, text, kNumberFormat, {out});
        return fields;
    };
    bool help = false, understood = false;
    ea::clearBytes(arena.app(), kSettings, kSettingsBytes);
    u32 at = count;
    for (;;)
    {
        --at;
        if (at == 0)
            break;
        const u32 argument = arena.dword(words + 4 * at);
        understood = false;
        for (u32 i = 0; i < kHelpWordCount; ++i)
            if (crt::stricmp(arena.app(), argument, arena.dword(kHelpWords + 4 * i)) == 0)
                help = true;
        if (!help)
            for (u32 i = 0; i < kFlagCount; ++i)
            {
                if (crt::stricmp(arena.app(), argument, arena.dword(kFlagNames + 4 * i)) != 0)
                    continue;
                const u32 flags = kFlags + 4 * (i / 32);
                arena.setDword(flags, arena.dword(flags) | (u32(1) << ((s32(i + 1) % 32 - 1) & 31)));
                understood = true;
                break;
            }
        // The word in capitals, as _strupr makes them: a to z and nothing else.
        std::string word = bytesAt(app, argument);
        for (char& c : word)
            if (c >= 'a' && c <= 'z')
                c = char(c - 0x20);
        if (!understood && crt::host::strncmp(app, word.c_str(), arena::text(app, kNumberedPrefix), 4) == 0
            && scanned(word.c_str() + 4, &number) != 0)
        {
            const u32 value = number;
            const u32 flags = kFlags + 4 * u32(s32(value) / 32);
            arena.setByte(flags, arena.byte(flags) | kNumberedFlag);
            understood = true;
            arena.setDword(kNumbered, value);
        }
        if (!understood)
            for (u32 i = 0; i < kNameWordCount; ++i)
            {
                const u32 name = arena.dword(kNameWords + 4 * i);
                const u32 length = arena.length(name);
                if (crt::host::strncmp(app, word.c_str(), bytesAt(app, name), length) != 0)
                    continue;
                const char* const rest = word.c_str() + length;
                if (i == 0)
                {
                    const u32 restLength = u32(std::strlen(rest));
                    if (restLength != 0 && restLength < kServerNameMost)
                    {
                        arena::putText(app, kServerName, rest);
                        understood = true;
                    }
                }
                else if (i == 1)
                {
                    if (scanned(rest, arena::memory(app, kPort)) != 0)
                        understood = true;
                }
                else if (i == 2)
                {
                    understood = true;
                    crt::strncpy(arena.app(), kCode, argument + length, kCodeMost);
                }
                else if (scanned(rest, arena::memory(app, kOtherNumbers + 4 * i)) != 0)
                {
                    understood = true;
                }
            }
        if (understood && !help)
            continue;

        crt::sprintf(arena.app(), kUsage, 0x53d6ac, arena::Words{0x53d6a8, 0x53d69c, 0x53d690});
        if (!help)
        {
            crt::sprintf(arena.app(), kUsage + arena.length(kUsage), 0x53d70c, arena::Words{argument});
        }
        crt::sprintf(arena.app(), kUsage + arena.length(kUsage), 0x53d724, arena::Words({}));
        for (u32 i = 0; i < kFlagCount; ++i)
        {
            const u32 name = arena.dword(kFlagNames + 4 * i);
            if (arena.byte(name) == 0)
                continue;
            const std::string spaces(0xe - arena.length(name), ' ');
            // The spaces as the format's second string.
            const std::string format = withText(app, 0x53d728, 1, spaces);
            crt::host::sprintfText(app, arena::memory(app, kUsage + arena.length(kUsage)),
                                            format.c_str(), arena::Words{name, arena.dword(kFlagHelps + 4 * i)});
        }
        os::messageBox(arena::text(app, kUsage), arena::text(app, understood ? 0x53d748u : 0x53d734u), os::Box::plain);
        return 0;
    }
    if (arena.dword(kPort) != 0
        && (arena.length(kServerName) == 0 || arena.length(kCode) == 0 || arena.dword(kNeeded) == 0))
    {
        os::messageBox(arena::text(app, 0x53d764), arena::text(app, 0x53d750), os::Box::plain);
        return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 * EA's asynchronous file reader (win\async.c): a thread, its record at 0x9f0be0, queues of
 * requests in the record -- free, done, done with a callback, waiting
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kAsync = 0x9f0be0, kAsyncWake = 0x9f0be4;
constexpr u32 kAsyncEvent = 0, kAsyncClosing = 4, kAsyncFile = 8, kAsyncFileStart = 0xc, kAsyncFileSize = 0x10;
constexpr u32 kAsyncSharedBuffer = 0x14, kAsyncCurrent = 0x18;
constexpr u32 kAsyncFree = 0x1c, kAsyncDone = 0x38, kAsyncDoneCallback = 0x54, kAsyncWaiting = 0x70, kAsyncRequests = 0x8c;
constexpr u32 kRequestBytes = 0x28;
constexpr u32 kRequestId = 4, kRequestBuffer = 8, kRequestOffset = 0xc, kRequestSize = 0x10, kRequestPool = 0x14;
constexpr u32 kRequestOwned = 0x18, kRequestName = 0x1c, kRequestKind = 0x20, kRequestCallback = 0x24;
constexpr u32 kNextRequestId = 0x565284, kCurrentPool = 0x5643f4;
constexpr u32 kAsyncSource = 0x54c680;


/* What every assert of the library's leaves for the error's text. */
void reportError(Arena& arena, u32 file, u32 function, u32 line, u32 message)
{
    arena.setDword(kErrorFile, file);
    arena.setDword(kErrorFunction, function);
    arena.setDword(kErrorLine, line);
    ea::error(arena.app(), message, arena::Words({}));
}

u32 asyncRecord(const Arena& arena)
{
    return arena.dword(kAsync);
}

/* The requests of a queue thrown away: their name and buffer freed, back on the free queue. */
void asyncDrain(Arena& arena, u32 queue)
{
    nfs::App* const app = arena.app();
    for (u32 request = frontend::netlibrary::qpop(app, asyncRecord(arena) + queue); request != 0;
         request = frontend::netlibrary::qpop(app, asyncRecord(arena) + queue))
    {
        const u32 name = arena.dword(request + kRequestName);
        if (name != 0)
        {
            ea::purgeBlock(app, name);
        }
        const u32 buffer = arena.dword(request + kRequestOwned);
        if (buffer != 0)
        {
            ea::purgeBlock(app, buffer);
        }
        frontend::netlibrary::qpush(app, asyncRecord(arena) + kAsyncFree, request);
    }
}

/* The reader's thread woken: its event set (the game's code hands it the event's slot in eax too,
 * which it does not read). */
void asyncWake(Arena& arena)
{
    const u32 event = arena.dword(asyncRecord(arena) + kAsyncEvent);
    ea::eventPosted(arena.app(), event);
}

}

/* 0x4f0cb0: a queue's search: whether a request has this id. */
u32 frontend::appfiles::asyncRequestHasId(App* app, u32 request, u32 id)
{
    Arena arena(app);
    return id == arena.dword(request + kRequestId) ? 1 : 0;
}

/* 0x4f0cc0: nothing found. */
u32 frontend::appfiles::asyncNoRequest(App* app)
{
    return 0;
}

/* 0x4f0cd0: what the thread is at told to stop, and waited for.  With no reader, no result: eax
 * as it came, which its thunk does. */
u32 frontend::appfiles::asyncCancelCurrent(App* app)
{
    Arena arena(app);
    if (asyncRecord(arena) == 0)
        return 0;
    const u32 request = arena.dword(asyncRecord(arena) + kAsyncCurrent);
    if (request != 0)
        arena.setDword(request + kRequestKind, 0);
    asyncWake(arena);
    for (;;)
    {
        const u32 record = asyncRecord(arena);
        if (arena.dword(record + kAsyncEvent) == 0 || request == 0 || request != arena.dword(record + kAsyncCurrent))
            return record;
        ea::sleepFor(app, 0);
    }
}

/* 0x4f0d20: the system task: finished requests' callbacks, in the game's own thread. */
u32 frontend::appfiles::asyncRunCallbacks(App* app)
{
    Arena arena(app);
    if (ea::queueLengthOf(app, asyncRecord(arena) + kAsyncDoneCallback) == 0)
        return 0;
    for (u32 request = netlibrary::qpoplast(app, asyncRecord(arena) + kAsyncDoneCallback); request != 0;
         request = netlibrary::qpoplast(app, asyncRecord(arena) + kAsyncDoneCallback))
    {
        const u32 owned = arena.dword(request + kRequestOwned);
        const bool kept = owned != 0 && owned != arena.dword(asyncRecord(arena) + kAsyncSharedBuffer);
        netlibrary::qpush(app, asyncRecord(arena) + (kept ? kAsyncDone : kAsyncFree), request);
        // The request's callback, with its id, would be called here: the requests are asked for with none
        // (asyncRead's; asyncReadAt has no other caller, asyncSetFile's none), so none comes here.
    }
    return 0;
}

/* 0x4f0da0: the reader started, with room for twice this many requests: its record, its queues,
 * its task and its thread, waited for.  `memoryClass` the class its record is reserved in: what
 * the caller's code has in ebx, which the game's code hands on to reservememadr as it is. */
u32 frontend::appfiles::asyncInit(App* app, u32 requests, u32 memoryClass)
{
    Arena arena(app);
    constexpr u32 kFunction = 0x54c68c, kTag = 0x54c6c8;
    if (ea::surfaceIsLocked(app))
        reportError(arena, kAsyncSource, kFunction, 0xc4, 0x54c698);
    if (asyncRecord(arena) != 0)
        asyncShutdown(app);
    arena.setDword(kErrorFile, kAsyncSource);
    arena.setDword(kErrorLine, 0xc8);
    arena.setDword(kErrorFunction, kFunction);
    const u32 bytes = requests * kRequestBytes + kAsyncRequests;
    const u32 record = ea::reserved(app, kTag, bytes, memoryClass);
    arena.setDword(kAsync, record);
    ea::clearBytes(arena.app(), record, bytes);
    arena.setDword(asyncRecord(arena) + kAsyncSharedBuffer, asyncRecord(arena));
    for (const u32 queue : { kAsyncFree, kAsyncDone, kAsyncDoneCallback, kAsyncWaiting })
    {
        netlibrary::qinit(app, asyncRecord(arena) + queue, netid::QueuePriority::Default, 0);
    }
    u32 request = asyncRecord(arena) + kAsyncRequests;
    for (u32 i = requests; i != 0; --i, request += kRequestBytes)
    {
        netlibrary::qpush(app, asyncRecord(arena) + kAsyncFree, request);
    }
    // The game's code hands it 0xffffffff in ecx too, which it does not read.
    port::stream::scheduleTask(app, port::stream::SystemTask::AsyncFiles, 4, 3);
    if (ea::threadStarted(app, [](App* app) { frontend::appfiles::asyncThreadMain(app); }, 0u, 1u,
                          kAsyncWake) == 0)
    {
        reportError(arena, kAsyncSource, kFunction, 0xde, 0x54c6d4);
    }
    for (;;)
    {
        const u32 current = asyncRecord(arena);
        const u32 event = arena.dword(current + kAsyncEvent);
        if (event != 0)
            return current;
        ea::sleepFor(app, event);
    }
}

/* 0x4f0f40: the reader stopped and everything it holds freed. */
u32 frontend::appfiles::asyncShutdown(App* app)
{
    Arena arena(app);
    constexpr u32 kFunction = 0x54c704;
    // No result with no reader: what the call left in eax, whether a surface is locked -- 0, as the
    // game ends in the error where one is.
    if (ea::surfaceIsLocked(app))
        reportError(arena, kAsyncSource, kFunction, 0x108, 0x54c710);
    if (asyncRecord(arena) == 0)
        return 0;
    arena.setDword(asyncRecord(arena) + kAsyncClosing, 1);
    asyncCancelCurrent(app);
    while (arena.dword(asyncRecord(arena) + kAsyncEvent) != 0)
    {
        ea::sleepFor(app, 0);
    }
    asyncDrain(arena, kAsyncWaiting);
    asyncDrain(arena, kAsyncDone);
    asyncDrain(arena, kAsyncDoneCallback);
    port::stream::unscheduleTask(app, port::stream::SystemTask::AsyncFiles);
    ea::queueLockFreed(app, asyncRecord(arena) + kAsyncFree);
    ea::queueLockFreed(app, asyncRecord(arena) + kAsyncDone);
    ea::queueLockFreed(app, asyncRecord(arena) + kAsyncWaiting);
    ea::queueLockFreed(app, asyncRecord(arena) + kAsyncDoneCallback);
    const u32 file = arena.dword(asyncRecord(arena) + kAsyncFile);
    if (file != 0)
    {
        ea::closeChecked(app, file);
    }
    const u32 result = ea::purgeBlock(app, asyncRecord(arena));
    arena.setDword(kAsync, 0);
    return result;
}

/* 0x4f1370: the file the reader reads from next, by name; 0 for none.  A request of kind 2. */
u32 frontend::appfiles::asyncSetFile(App* app, u32 name)
{
    Arena arena(app);
    constexpr u32 kFunction = 0x54c7a4, kTag = 0x54c780;
    constexpr u32 kKindSetFile = 2;
    if (asyncRecord(arena) == 0)
        reportError(arena, kAsyncSource, kFunction, 0x203, 0x54c7b4);
    const u32 request = netlibrary::qpop(app, asyncRecord(arena) + kAsyncFree);
    if (request == 0)
        return 0;
    arena.setDword(request + kRequestBuffer, 0);
    arena.setDword(request + kRequestOffset, 0);
    arena.setDword(request + kRequestSize, 0);
    arena.setDword(request + kRequestKind, kKindSetFile);
    arena.setDword(request + kRequestCallback, 0);
    const u32 id = arena.dword(kNextRequestId);
    arena.setDword(request + kRequestOwned, 0);
    arena.setDword(request + kRequestId, id);
    arena.setDword(request + kRequestPool, arena.dword(kCurrentPool));
    arena.setDword(kNextRequestId, id + 1);
    if (name != 0)
    {
        arena.setDword(kErrorFile, kAsyncSource);
        arena.setDword(kErrorFunction, kFunction);
        arena.setDword(kErrorLine, 0x214);
        const u32 copy = ea::reserved(app, kTag, arena.length(name) + 1, arena.dword(kCurrentPool));
        arena.setDword(request + kRequestName, copy);
        arena.copyString(copy, name);
    }
    else
    {
        arena.setDword(request + kRequestName, 0);
    }
    netlibrary::qpush(app, asyncRecord(arena) + kAsyncWaiting, request);
    // The game's code hands it the event's slot in eax too, which it does not read.
    const u32 posted = ea::eventPosted(app, arena.dword(asyncRecord(arena) + kAsyncEvent));
    return posted;
}

/* 0x4f1500: a read of the open file asked for, with a callback or none: its id, 0 with no free
 * request.  A request of kind 3. */
u32 frontend::appfiles::asyncReadAt(App* app, u32 offset, u32 buffer, u32 size, u32 callback)
{
    Arena arena(app);
    constexpr u32 kFunction = 0x54c820, kKindRead = 3;
    if (asyncRecord(arena) == 0)
        reportError(arena, kAsyncSource, kFunction, 0x27d, 0x54c83c);
    const u32 request = netlibrary::qpop(app, asyncRecord(arena) + kAsyncFree);
    if (request == 0)
        return 0;
    const u32 id = arena.dword(kNextRequestId);
    arena.setDword(request + kRequestId, id);
    const u32 record = asyncRecord(arena);
    arena.setDword(kNextRequestId, id + 1);
    const u32 start = arena.dword(record + kAsyncFileStart);
    arena.setDword(request + kRequestKind, kKindRead);
    arena.setDword(request + kRequestOwned, 0);
    arena.setDword(request + kRequestName, 0);
    arena.setDword(request + kRequestSize, size);
    arena.setDword(request + kRequestBuffer, buffer);
    arena.setDword(request + kRequestOffset, start + offset);
    arena.setDword(request + kRequestPool, arena.dword(kCurrentPool));
    arena.setDword(request + kRequestCallback, callback);
    netlibrary::qpush(app, record + kAsyncWaiting, request);
    asyncWake(arena);
    return arena.dword(request + kRequestId);
}

/* 0x4f15d0: a read with no callback. */
u32 frontend::appfiles::asyncRead(App* app, u32 offset, u32 buffer, u32 size)
{
    // On to 0x4f1500 as they came, the callback none.
    return asyncReadAt(app, offset, buffer, size, 0);
}

/* 0x4f1790: a read's end: 1 done, -1 failed, 0 not yet. */
u32 frontend::appfiles::asyncReadStatus(App* app, u32 id)
{
    Arena arena(app);
    constexpr u32 kFunction = 0x54c8ec;
    if (asyncRecord(arena) == 0)
        reportError(arena, kAsyncSource, kFunction, 0x377, 0x54c900);
    const u32 request = netlibrary::qfetch(app, asyncRecord(arena) + kAsyncDone, &appfiles::asyncRequestHasId, id);
    if (request == 0)
        return 0;
    netlibrary::qpush(app, asyncRecord(arena) + kAsyncFree, request);
    return arena.dword(request + kRequestKind) != 0 ? 1 : 0xffffffffu;
}

/* 0x4f1820: the reader's thread: a request at a time from the waiting queue, until it is told
 * to close.  Port: no read waits for the music stream to be topped up first (0x4ff670, 0x4ff7f0),
 * as the game's did so one CD drive would not seek under the music. */
u32 frontend::appfiles::asyncThreadMain(App* app)
{
    Arena arena(app);
    constexpr u32 kFunction = 0x54c930;
    constexpr u32 kKindLoad = 1, kKindSetFile = 2, kKindRead = 3, kKindClose = 4;
    // The handle a load opens (the open puts 0 there first).
    u32 handle = 0;
    const u32 event = ea::newAutoEvent(app);
    {
        const u32 record = asyncRecord(arena);
        arena.setDword(record + kAsyncEvent, event);
        arena.setDword(record + kAsyncCurrent, 0);
        arena.setDword(record + kAsyncClosing, 0);
    }
    for (;;)
    {
        if (arena.dword(asyncRecord(arena) + kAsyncClosing) != 0)
        {
            const u32 file = arena.dword(asyncRecord(arena) + kAsyncFile);
            if (file != 0)
            {
                ea::closeChecked(app, file);
            }
            arena.setDword(asyncRecord(arena) + kAsyncFile, 0);
            arena.setDword(asyncRecord(arena) + kAsyncCurrent, 0);
            ea::eventClosed(app, arena.dword(asyncRecord(arena) + kAsyncEvent));
            const u32 record = asyncRecord(arena);
            arena.setDword(record + kAsyncEvent, 0);
            return record;
        }
        const u32 request = netlibrary::qpoplast(app, asyncRecord(arena) + kAsyncWaiting);
        if (request == 0)
        {
            ea::eventWaited(app, arena.dword(asyncRecord(arena) + kAsyncEvent));
            continue;
        }
        arena.setDword(asyncRecord(arena) + kAsyncCurrent, request);
        const auto finished = [&] {
            const u32 queue = arena.dword(request + kRequestCallback) != 0 ? kAsyncDoneCallback : kAsyncDone;
            netlibrary::qpush(app, asyncRecord(arena) + queue, request);
        };
        const u32 kind = arena.dword(request + kRequestKind);
        if (kind == kKindLoad)
        {
            const u32 name = arena.dword(request + kRequestName);
            const std::string path = bytesAt(app, name);
            ea::purgeBlock(app, name);
            arena.setDword(request + kRequestName, 0);
            ea::host::openedToRead(app, path.c_str(), &handle,
                                                         &app->getMemory<u32>(request + kRequestOffset),
                                                         &app->getMemory<u32>(request + kRequestSize));
            arena.setDword(request + kRequestOwned, 0);
            const u32 file = handle;
            if (file != 0)
            {
                if (arena.dword(request + kRequestBuffer) == 0)
                {
                    arena.setDword(kErrorFile, kAsyncSource);
                    arena.setDword(kErrorFunction, kFunction);
                    arena.setDword(kErrorLine, 0x3a7);
                    const u32 memory = ea::host::reserved(app, path.c_str(), arena.dword(request + kRequestSize), arena.dword(request + kRequestPool));
                    arena.setDword(request + kRequestOwned, memory);
                    arena.setDword(request + kRequestBuffer, memory);
                }
                else
                {
                    arena.setDword(request + kRequestOwned, arena.dword(asyncRecord(arena) + kAsyncSharedBuffer));
                }
                ea::handleDriveLocked(app, handle);
                // The game's code hands it the request in ebx too, which it does not read.
                ea::seekChecked(app, handle, arena.dword(request + kRequestOffset));
                if (ea::readChecked(app, handle, arena.dword(request + kRequestBuffer), arena.dword(request + kRequestSize)) == 0)
                    arena.setDword(request + kRequestKind, 0);
                ea::handleDriveUnlocked(app, handle);
                ea::closeChecked(app, handle);
                handle = 0;
                if (arena.dword(request + kRequestKind) == 0
                    && arena.dword(request + kRequestOwned) != arena.dword(asyncRecord(arena) + kAsyncSharedBuffer))
                {
                    ea::purgeBlock(app, arena.dword(request + kRequestOwned));
                    arena.setDword(request + kRequestOwned, 0);
                    arena.setDword(request + kRequestBuffer, 0);
                }
            }
            else
            {
                arena.setDword(request + kRequestBuffer, 0);
            }
            finished();
        }
        else if (kind == kKindSetFile)
        {
            const u32 file = arena.dword(asyncRecord(arena) + kAsyncFile);
            if (file != 0)
            {
                ea::closeChecked(app, file);
            }
            arena.setDword(asyncRecord(arena) + kAsyncFile, 0);
            if (arena.dword(request + kRequestName) != 0)
            {
                const u32 record = asyncRecord(arena);
                ea::openToRead(app, arena.dword(request + kRequestName), record + kAsyncFile, record + kAsyncFileStart, record + kAsyncFileSize);
                ea::purgeBlock(app, arena.dword(request + kRequestName));
                arena.setDword(request + kRequestName, 0);
            }
            netlibrary::qpush(app, asyncRecord(arena) + kAsyncFree, request);
        }
        else if (kind == kKindRead)
        {
            if (arena.dword(asyncRecord(arena) + kAsyncFile) == 0)
            {
                arena.setDword(request + kRequestKind, 0);
            }
            else
            {
                ea::handleDriveLocked(app, arena.dword(asyncRecord(arena) + kAsyncFile));
                ea::seekChecked(app, arena.dword(asyncRecord(arena) + kAsyncFile), arena.dword(request + kRequestOffset));
                if (ea::readChecked(app, arena.dword(asyncRecord(arena) + kAsyncFile), arena.dword(request + kRequestBuffer), arena.dword(request + kRequestSize)) == 0)
                    arena.setDword(request + kRequestKind, 0);
                ea::handleDriveUnlocked(app, arena.dword(asyncRecord(arena) + kAsyncFile));
            }
            finished();
        }
        else if (kind == kKindClose)
        {
            const u32 file = arena.dword(asyncRecord(arena) + kAsyncFile);
            if (file != 0)
            {
                ea::closeChecked(app, file);
            }
            const u32 record = asyncRecord(arena);
            arena.setDword(record + kAsyncFile, 0);
            netlibrary::qpush(app, record + kAsyncFree, request);
        }
        else
        {
            reportError(arena, kAsyncSource, kFunction, 0x3fb, 0x54c940);
        }
        arena.setDword(asyncRecord(arena) + kAsyncCurrent, 0);
        ea::sleepFor(app, 1);
    }
}

/* ---------------------------------------------------------------------------
 * The small ones the libraries share
 * ------------------------------------------------------------------------- */

namespace
{

constexpr u32 kTicks = 0x79c1a4;

/* A tail call with the count (ebx) turned from one size into another's, the pixels (eax) and where
 * they go (edx) on to the copy behind the spans' front doors as they came: the memmove's forward copy
 * (0x5033e4, native_mix.cpp's), its eax `to` past the bytes. */
template <typename Scale>
u32 tailScaled(nfs::App* app, u32 from, u32 to, u32 count, Scale scale)
{
    return mix::copiedForward(app, to, from, scale(count));
}

u32 half(u32 count) { return u32(s32(count) >> 1); }
u32 twice(u32 count) { return count + count; }
u32 fourTimes(u32 count) { return count << 2; }

}

/* 0x4f0630: the timer's ticks. */
u32 frontend::appfiles::timerNow(App* app)
{
    Arena arena(app);
    return arena.dword(kTicks);
}

/* 0x4f0650: the ticks since the last time it was asked. */
u32 frontend::appfiles::timerSinceLast(App* app)
{
    Arena arena(app);
    constexpr u32 kLast = 0x5651dc;
    const u32 last = arena.dword(kLast);
    const u32 now = timerNow(app);
    arena.setDword(kLast, now);
    return now - last;
}

/* 0x4f06e0: ticks waited for, the system's tasks run meanwhile. */
u32 frontend::appfiles::timerWait(App* app, u32 ticks)
{
    Arena arena(app);
    const u32 until = ticks + timerNow(app);
    u32 overdue = timerNow(app) - until;
    while (s32(overdue) < 0)
    {
        giveWayInWait(app);
        port::stream::runDueTasks(app, 0u);
        overdue = timerNow(app) - until;
    }
    return overdue;
}

/* 0x4f0840: the screen's colour depth, as the text keeps it. */
u32 frontend::appfiles::textDepth(App* app)
{
    Arena arena(app);
    return arena.dword(0x567218);
}

/* 0x4f0850: the text's pen. */
void frontend::appfiles::textSetPen(App* app, u32 x, u32 y)
{
    Arena arena(app);
    arena.setDword(0x5671fc, y);
    arena.setDword(0x5671f8, x);
}

/* 0x4f0860: the text's attribute set, and on to what follows it, 0x50c0d0. */
void frontend::appfiles::textSetAttribute(App* app, u32 value)
{
    Arena arena(app);
    arena.setDword(0x56720c, value);
    eashapes::initTextDraw(app);
}

/* The spans' front doors in the copy set the port's processor has (0x4f09c0), its table at
 * 0x56524c: a count of pixels turned into one of bytes (halved for 4 bits, doubled for 16, three
 * times for 24, four times for 32).  The sets of the other processors are gone. */
u32 frontend::appfiles::mixD4Bit(App* app, u32 from, u32 to, u32 count)
{
    return tailScaled(app, from, to, count, half);
}

u32 frontend::appfiles::mixD16Bit(App* app, u32 from, u32 to, u32 count)
{
    return tailScaled(app, from, to, count, twice);
}

u32 frontend::appfiles::mixD32Bit(App* app, u32 from, u32 to, u32 count)
{
    return tailScaled(app, from, to, count, fourTimes);
}

/* Three times the count, for 24 bits; the pixels in eax (and in ecx too, which the copy does not
 * read), where they go in edx. */
u32 frontend::appfiles::mixD24Bit(App* app, u32 samples, u32 to, u32 count)
{
    return mix::copiedForward(app, to, samples, count * 3);
}

/* 0x4f09c0: the shape drawn by the blitters of the copy set the port's processor has, MMX's, the
 * fourth in the table at 0x565274 (the game chose one the first time it drew, by the processor):
 * the shape and its place (eax, edx and ebx, which the game's code hands on as they came).  The
 * MMX blitter's emms is nothing here: the x87 is not shared. */
u32 frontend::appfiles::blitDispatchAt(App* app, u32 shape, u32 x, u32 y)
{
    return eashapes::moveShape(app, shape, x, y, eashapes::Blitters::Mmx);
}

/* 0x4f0a10: the same, the place the two 12-bit fields of the shape's position word. */
u32 frontend::appfiles::blitShapeAtPosition(App* app, u32 shape)
{
    Arena arena(app);
    const u32 position = arena.dword(shape + 0xc);
    const u32 y = u32(s32(position << 4) >> 20), x = u32(s32(position << 20) >> 20);
    return blitDispatchAt(app, shape, x, y);
}

/* 0x4f0a90: a surface filled with a colour and drawn. */
u32 frontend::appfiles::surfaceFillAndDraw(App* app, u32 x, u32 y, u32 width, u32 height, u32 colour)
{
    Arena arena(app);
    const u32 surface = ealibrary::windowBitmapCreateDefault(app, width, height, 0x20, 0);
    const u32 words = arena.dword(surface + 8) * arena.dword(surface + 0x28);
    ea::fillPattern(app, arena.dword(surface + 0x20) + 0x10, words, colour);
    eashapes::drawAlphaShape(app, arena.dword(surface + 0x20), x, y);
    return ealibrary::windowBitmapFree(app, surface);
}

/* 0x4f0af0: the text's measure, in place of its drawing: the box grown by a glyph.  Its arguments
 * are a glyph drawer's, four on the stack. */
u32 frontend::appfiles::textMeasureGlyph(App* app, s32 x, s32 y, s32 width, s32 height)
{
    Arena arena(app);
    constexpr u32 kLeft = 0x9f0bdc, kTop = 0x9f0bd8, kRight = 0x9f0bd0, kBottom = 0x9f0bd4;
    const s32 left = s32(arena.dword(kLeft));
    arena.setDword(kLeft, u32(x <= left ? x : left));
    const s32 top = s32(arena.dword(kTop));
    const u32 newTop = u32(y <= top ? y : top);
    arena.setDword(kTop, newTop);
    const s32 right = s32(arena.dword(kRight));
    const s32 reach = s32(u32(x) + u32(width));
    arena.setDword(kRight, u32(reach < right ? right : reach));
    const s32 bottom = s32(arena.dword(kBottom));
    const s32 foot = s32(u32(y) + u32(height));
    const u32 newBottom = u32(foot < bottom ? bottom : foot);
    arena.setDword(kBottom, newBottom);
    return u32(bottom);
}

/* 0x4f0c90: 0x4f0b60 with room for the whole string. */
u32 frontend::appfiles::host::textMeasure(App* app, const char* text, u32* leftOut, u32* topOut,
                                      u32* widthOut, u32* heightOut)
{
    return textMeasureBox(app, text, s32(0x100), leftOut, topOut, widthOut, heightOut);
}

/* 0x4f4650: a string and a value into the next row of the table at 0x79f524. */
u32 frontend::appfiles::registryAddEntry(App* app, u32 name, u32 value)
{
    Arena arena(app);
    constexpr u32 kCount = 0x5662e0, kNames = 0x79f524, kValues = 0x79f52c, kRowBytes = 12;
    arena.copyString(kNames + arena.dword(kCount) * kRowBytes, name);
    const u32 row = arena.dword(kCount);
    arena.setDword(kValues + row * kRowBytes, value);
    arena.setDword(kCount, row + 1);
    return row * 3;
}

/* 0x4f46b0: the current screen's surface's pixels. */
u32 frontend::appfiles::screenPixels(App* app)
{
    Arena arena(app);
    return arena.dword(arena.dword(0x55e558) * 8 + arena.dword(0x79f5c4)) + 0x10;
}

namespace
{
constexpr u32 kWindowFirst = 0x564ff4, kWindowSecond = 0x56502c, kWindowDwords = 0xe;
}

/* 0x4f46d0: the window's two descriptions, kept. */
u32 frontend::appfiles::windowSave(App* app, u32 to)
{
    Arena arena(app);
    copyDwords(arena, to, kWindowFirst, kWindowDwords);
    copyDwords(arena, to + kWindowDwords * 4, kWindowSecond, kWindowDwords);
    return to;
}

/* 0x4f4700: the window's descriptions put back as 0x4f46d0 kept them: the check off, for it. */
u32 frontend::appfiles::windowRestore(App* app, u32 from)
{
    Arena arena(app);
    constexpr u32 kChecking = 0x56440c;
    const u32 checking = arena.dword(kChecking);
    arena.setDword(kChecking, 0);
    const u32 result = eadisplay::bitmapDrawInto(app, from);   // as it came
    arena.setDword(kChecking, checking);
    copyDwords(arena, kWindowSecond, from + kWindowDwords * 4, kWindowDwords);
    return result;
}

namespace
{
constexpr u32 kTextState = 0x5671f4, kTextStateDwords = 0x2e;
}

/* 0x4f4740: the text's whole state, kept at `to` (the game's memory). */
void frontend::appfiles::textStateSave(App* app, u32 to)
{
    Arena arena(app);
    copyDwords(arena, to, kTextState, kTextStateDwords);
}

/* The same into host words. */
void frontend::appfiles::host::textStateSave(App* app, TextState& to)
{
    std::memcpy(to.words, &app->getMemory<u32>(kTextState), sizeof to.words);
}

/* 0x4f4760: and put back. */
void frontend::appfiles::textStateRestore(App* app, u32 from)
{
    Arena arena(app);
    copyDwords(arena, kTextState, from, kTextStateDwords);
    eashapes::textPalette(app);
}

/* The same from host words. */
void frontend::appfiles::host::textStateRestore(App* app, const TextState& from)
{
    std::memcpy(&app->getMemory<u32>(kTextState), from.words, sizeof from.words);
    eashapes::textPalette(app);
}

/* 0x4f4780: the checksum of a block, by the table at 0x566b54. */
u32 frontend::appfiles::blockChecksum(App* app, u32 start, u32 size)
{
    Arena arena(app);
    const u32 end = start + size;
    constexpr u32 kTable = 0x566b54;
    u32 sum = 0xfbea;
    for (u32 at = start; at < end; ++at)
    {
        const u32 index = (sum & 0xff) ^ arena.byte(at);
        sum = (sum >> 8) ^ arena.word(kTable + index * 2);
    }
    return sum;
}

/* 0x4f47c0: how a shape's file ends: 1 at a BEND, 0 not, 2 of a kind that has no such end. */
u32 frontend::appfiles::shapeEndsAtBend(App* app, u32 shape)
{
    Arena arena(app);
    constexpr u32 kBend = 0x42454e44;
    const std::uint8_t flags = arena.byte(shape + 3);
    if ((flags & 2) == 0 || (flags & 0xc0) != 0)
        return 2;
    const u32 raw = arena.dword(shape + 0x10 + arena.dword(shape + 4));
    const u32 word = (raw >> 24) | ((raw >> 8) & 0xff00) | ((raw << 8) & 0xff0000) | (raw << 24);
    return word == kBend ? 1 : 0;
}

/* 0x4f87e0: a graphics driver's DLL opened: the name given, after a '!', or the environment's. */
u32 frontend::appfiles::thrashOpenByName(App* app, u32 given)
{
    Arena arena(app);
    constexpr u32 kDriverVariable = 0x54d700;
    constexpr u32 kStarted = 0x564a68, kOpened = 0x564a6c;
    u32 name = given;
    if (arena.byte(given) == '!')
    {
        name = given + 1;
    }
    else
    {
        const u32 fromEnvironment = crt::getenv(arena.app(), kDriverVariable);
        if (fromEnvironment != 0)
            name = fromEnvironment;
    }
    if (arena.dword(kStarted) == 0)
        arena.setDword(kStarted, 1);
    if (arena.dword(kOpened) != 0)
    {
        appwindow::releaseDriverSlot(app);
    }
    return ea::thrashOpened(app, name);
}

/* 0x4f90e0: the window shown again, its descriptions kept through it. */
u32 frontend::appfiles::windowReshow(App* app)
{
    Arena arena(app);
    if (arena.dword(0x565028) == 0)
        return 1;
    if (arena.dword(0x567dcc) == 0)
        return eamisc::ddrawRelockSurface(app, 0x9f38d0);
    // Kept in the arena: windowRestore hands the first description on to the game's bitmap lock.
    const arena::Locals record(app, 0x70);
    const u32 kept = record.address();
    windowSave(app, kept);
    eadisplay::bitmapDrawToScreen(app);
    windowRestore(app, kept);
    return 1;
}

/* 0x4f92b0: the heap's block allocated and handed over. */
u32 frontend::appfiles::heapStart(App* app, u32 size)
{
    Arena arena(app);
    const u32 block = crt::malloc(app, size);
    arena.setDword(0x5644fc, block);
    return eamisc::memClassCreateRam(app, block, size);
}

/* 0x4f92d0: 64 megabytes of it: the port's heap budget change's, 16 in the game. */
u32 frontend::appfiles::heapStartDefault(App* app)
{
    return heapStart(app, 0x4000000);
}

/* 0x4f9320: the fonts' system started, once.  Started already, no result: eax as it came, which
 * its thunk does. */
u32 frontend::appfiles::fontsStart(App* app)
{
    Arena arena(app);
    if (arena.dword(0x567194) != 0)
        return 0;
    eamisc::videoBuffersStart(app, 0);
    arena.setDword(0x567190, eamisc::fontCreate(app, 0x569064));
    const u32 result = ealibrary::atexitJump(app, [](App* app) { frontend::appwindow::videoClose(app); });
    // The 1 the code put in ecx before atexit, which keeps it.
    arena.setDword(0x567194, 1);
    return result;
}

/* 0x4f99f0: TAPI's line opened, the callback at 0x4f9500. */
u32 frontend::appfiles::tapiInitialize(App* app, u32 instance, u32 wanted)
{
    Arena arena(app);
    constexpr u32 kLines = 0x9f4d90, kLineApp = 0x9f4d74, kCallback = 0x4f9500;
    arena.setDword(0x9f4d7c, wanted);
    arena.setDword(0x9f4d88, 0);
    arena.setDword(0x9f4da8, 0);
    arena.setDword(0x9f4da4, 0);
    arena.setDword(0x9f4da0, 0);
    arena.setDword(0x9f4d94, 0);
    const u32 result = debugscreen::lineInitialize(app, kLineApp, instance, kCallback,
                                                                          u32(0), kLines);
    if (result != 0)
        return 0xa;
    return arena.dword(kLines) == 0 ? 7 : result;
}

/* 0x4f9920: TAPI set up for the modem games: 0, or what went wrong. */
u32 frontend::appfiles::tapiSetup(App* app, u32 wanted)
{
    Arena arena(app);
    constexpr u32 kTapiReady = 0x5671a8;
    constexpr u32 kFailed = 0xa;
    arena.setDword(0x9f4d9c, 0);
    if (arena.dword(kTapiReady) == 0xffffffffu)
    {
        arena.setDword(kErrorFile, 0x54da88);
        arena.setDword(kErrorFunction, 0x54da98);
        arena.setDword(kErrorLine, 0x123);
        ea::error(arena.app(), 0x54daa4, arena::Words({}));
        return kFailed;
    }
    // The window's module, for TAPI: the port's windows have none of their own, 0.
    ea::acquireWindow(app);
    const u32 instance = 0;
    const u32 first = tapiInitialize(app, instance, u32(1));
    if (first != 0)
    {
        ealibrary::lineShutdown(app);
        return first;
    }
    if (netlibrary::tapiOpenLine(app) != 0)
    {
        netlibrary::tapiGetCommHandleConfig(app);
        ealibrary::lineShutdown(app);
        ea::sleepFor(app, 0x1f4);
        // The instance and the wanted, which the code keeps in ecx and ebx across the calls (where
        // TAPI's stub keeps them: the port's TAPI changes no register).
        if (tapiInitialize(app, instance, wanted) != kFailed)
        {
            if (netlibrary::tapiOpenLine(app) != 0)
                return 0;
            return kFailed;
        }
    }
    ealibrary::lineShutdown(app);
    return kFailed;
}

/* 0x4fb380: the screen's size and depth from the driver's record into the global ones. */
u32 frontend::appfiles::screenTakeSize(App* app)
{
    Arena arena(app);
    arena.setDword(0x56436c, arena.dword(0x9f4f3c));
    arena.setDword(0x564370, arena.dword(0x9f4f38));
    arena.setDword(0x564374, arena.dword(0x9f4f54));
    return arena.dword(0x564374);
}

/* 0x4fb3b0 and 0x4fb3c0: the screen's lock count.  No result: their caller (eamisc's driverHook)
 * hands back 0. */
u32 frontend::appfiles::screenLockCountUp(App* app)
{
    Arena arena(app);
    arena.setDword(0x9f4f48, arena.dword(0x9f4f48) + 1);
    return 0;
}

u32 frontend::appfiles::screenLockCountDown(App* app)
{
    Arena arena(app);
    arena.setDword(0x9f4f48, arena.dword(0x9f4f48) - 1);
    return 0;
}

/* 0x4fb3d0: the driver's record set up for the screen, and these functions hooked in. */
u32 frontend::appfiles::screenInstallDriver(App* app)
{
    Arena arena(app);
    arena.setDword(0x9f4f44, arena.dword(0x564384));
    arena.setDword(0x9f4f50, 0);
    arena.setDword(0x9f4f48, 0);
    arena.setDword(0x9f4f4c, 0);
    arena.setDword(0x564368, 1);
    arena.setDword(0x56445c, u32(DriverHook::ScreenLockCountDown));
    arena.setDword(0x564460, u32(DriverHook::ScreenLockCountDown));
    arena.setDword(0x9f4f40, arena.dword(0x564388));
    arena.setDword(0x564468, u32(DriverHook::ScreenTakeSize));
    arena.setDword(0x564464, u32(DriverHook::ScreenLockCountUp));
    return 1;
}

/* 0x4fb700: the num lock off. */
u32 frontend::appfiles::numLockOff(App* app)
{
    Arena arena(app);
    return lockKeySet(app, 1, 0);
}

/* 0x4fb790: a directory's search: a big file's entry opened by its name, 0 when found. */
u32 frontend::appfiles::bigFileOpenEntry(App* app, u32 big, u32 search)
{
    Arena arena(app);
    u32 entryOffset = 0, entrySize = 0;  // where the entry is in the archive, and how big
    const u32 wantedFile = arena.dword(search);
    const bool anyFile = arena.byte(wantedFile) == 0;
    if (!anyFile && crt::strcmp(arena.app(), big + 0x14, arena.dword(search)) != 0)
        return 1;
    const load::BigEntry found = load::host::findEntry(
        app, arena.dword(big + 0x10), arena.dword(search + 4), u32(0), &entryOffset, &entrySize);
    if (found.name == 0)
        return anyFile ? 1 : 0;
    const u32 handle = ea::memoryOpened(app, arena.dword(big + 0x10) + entryOffset, entrySize, arena.dword(big + 8), 0u, search + 8);
    arena.setDword(search + 0xc, handle);
    return 0;
}

/* 0x4ead20: the window as it stands set: an error if it is locked. */
u32 frontend::appfiles::windowApply(App* app)
{
    Arena arena(app);
    constexpr u32 kLockedBy = 0x9f3d2f, kWindow = 0x56502c;
    if (arena.byte(kLockedBy) != 0)
    {
        arena.setDword(kErrorFile, 0x54b6c8);
        arena.setDword(kErrorFunction, 0x54b6d8);
        arena.setDword(kErrorLine, 0x5d);
        ea::error(app, 0x54b6e8u, arena::Words({ arena.byte(kLockedBy) }));
    }
    return eadisplay::bitmapDrawInto(app, kWindow);
}

/* 0x4f8930: the graphics started: the driver's settings in the environment the first time, the
 * display mode, and the libraries over it. */
u32 frontend::appfiles::graphicsStart(App* app)
{
    Arena arena(app);
    constexpr u32 kHeap = 0x5644fc, kModeSet = 0x564364, kWidth = 0x564384, kHeight = 0x564388, kDepth = 0x56438c;
    constexpr u32 kYes = 0x54d7d8, kNo = 0x54d7f0, kEmpty = 0x54d7ac;
    struct Setting
    {
        u32 name, value, overwrite;
    };
    static constexpr Setting kSettings[] = {
        { 0x54d7b0, kEmpty, 0 }, { 0x54d7c0, kEmpty, 0 }, { 0x54d7dc, kYes, 1 }, { 0x54d7f4, kNo, 1 }, { 0x54d800, kNo, 1 },
        { 0x54d80c, kNo, 1 }, { 0x54d818, kNo, 1 }, { 0x54d824, kYes, 1 }, { 0x54d834, kNo, 1 }, { 0x54d844, kNo, 1 },
        { 0x54d854, kNo, 1 }, { 0x54d864, kNo, 1 }, { 0x54d870, kYes, 1 },
    };
    ea::threadsSetUp(app, 0u);
    if (arena.dword(kHeap) == 0)
    {
        heapStartDefault(app);
    }
    if (arena.dword(kModeSet) == 0)
    {
        for (const Setting& setting : kSettings)
        {
            crt::setenv(app, setting.name, setting.value, setting.overwrite);
        }
        const u32 shown = renderformats::setDisplayMode(app, arena.dword(kWidth), arena.dword(kHeight), arena.dword(kDepth));
        if (arena.dword(kModeSet) == 0)
            return shown;
    }
    appwindow::paletteSet(app, 0, 0x100, 0x568c30);
    port::timerStarted(app, arena.dword(0x5643d8));
    eamisc::eaTextStart(app);
    ealibrary::fontUse(app, 0x5662e4);
    const u32 black = ealibrary::colourPack(app, 0xff000000u);
    // The game's code hands black in edx to the second too, which it does not read, for the colours'.
    const u32 white = ealibrary::colourPack(app, 0xffffffffu);
    ealibrary::fontSetColours(app, white, black);
    fontsStart(app);
    if (arena.dword(0x564368) == 0)
    {
        screenInstallDriver(app);
    }
    // What it gives back in eax the game's code has on to 0x4f01f0, which does not read it.
    numLockOff(app);
    ealibrary::inputStateOpen(app);
    eamisc::keyboardIsPc98(app);
    // Its own address handed in eax, which it does not read.
    eashapes::returnZero(app);
    ealibrary::keySetHookFlag(app, 1);
    // What the code holds in edi meanwhile (no callee touches it): the keys' hook.
    arena.setDword(0x564404, 0x517d60);
    eamisc::debugKeysBind(app);
    ealibrary::asyncFilesInit(app, 0, 0);
    eamisc::eaSetLoadHook(app);
    moviedisplay::projectionViewDegrees(app, 0x1e, 0x14, arena.dword(kWidth), arena.dword(kHeight));
    return moviedisplay::projectionCentre(app, 0, 0);
}

/* 0x47a970: the sky's shape for a track: its description's words in the shape's name give the
 * sun's direction and what shines. */
u32 frontend::appfiles::skyLoad(App* app, u32 shapes, u32 shapeName)
{
    Arena arena(app);
    constexpr u32 kLoaded = 0x55d27c;
    constexpr u32 kToRadiansA = 0x53b330, kToRadiansB = 0x53b328, kDistance = 0x53b338;
    constexpr u32 kFirstWord = 0x53b300, kSecondWord = 0x53b304, kThirdWord = 0x53b308;
    constexpr u32 kFogWord = 0x53b30c, kNoFogWord = 0x53b314, kBrightWord = 0x53b31c;
    arena.setDword(kLoaded, 0);
    const u32 shape = ea::shapeLocated(app, shapes, shapeName);
    if (shape == 0)
        return 0;
    const u32 name = ealibrary::shapeFindHotspot(app, shape);
    if (name == 0)
        return 0;
    // The number after a word of the name (in a copy of it, cut after the digits), or no number and
    // it ends.
    bool ended = false;
    const auto numberAfter = [&](u32 word) -> s32 {
        std::string copy = bytesAt(app, name);
        char* const found = std::strstr(copy.data(), arena::text(app, word));
        if (found == nullptr)
        {
            ended = true;
            return 0;
        }
        char* at = found + 1;
        while (*at != 0 && isDigit(arena, std::uint8_t(std::uint8_t(*at) + 1)))
            ++at;
        *at = 0;
        return s32(crt::host::atoi(app, found + 1));
    };
    const s32 first = numberAfter(kFirstWord);
    if (ended)
        return 0;
    const s32 second = numberAfter(kSecondWord);
    if (ended)
        return 0;
    const s32 third = numberAfter(kThirdWord);
    if (ended)
        return 0;
    arena.setDword(0x55d29c, crt::strstr(arena.app(), name, kFogWord) != 0 ? 1 : 0);
    arena.setDword(0x55d2a0, crt::strstr(arena.app(), name, kNoFogWord) != 0 ? 0 : 1);
    arena.setDword(0x55d2a4, crt::strstr(arena.app(), name, kBrightWord) != 0 ? 1 : 0);

    const Float toA = Float(app->getMemory<double>(kToRadiansA));
    const Float toB = Float(app->getMemory<double>(kToRadiansB));
    const Float distance = Float(app->getMemory<double>(kDistance));
    // The sine and the cosine (native_frontend_simcameras.cpp's): what each would leave on the x87's stack.
    const auto sine = [&](u32 argument) { return Float(simcameras::sineValue(app, argument)); };
    const auto cosine = [&](u32 argument) { return Float(simcameras::cosineValue(app, argument)); };
    const auto scaled = [&](u32 slot, Float value) { arena.setFloat(slot, float(fp::mul(value, distance))); };
    const Float firstAngle = fp::mul(Float(first), toA);
    const Float thirdAngle = fp::mul(Float(third), toB);
    const float firstStored = float(firstAngle);
    arena.setFloat(0x55d298, float(thirdAngle));
    u32 angle;
    std::memcpy(&angle, &firstStored, sizeof angle);
    const auto argumentFor = [&](s32 degrees) {
        float value = float(fp::mul(Float(degrees), toA));
        u32 bits;
        std::memcpy(&bits, &value, sizeof bits);
        return bits;
    };
    Float kept = fp::mul(cosine(angle), distance);
    const u32 secondBits = argumentFor(second);
    arena.setFloat(0x55d280, float(kept));
    scaled(0x55d284, cosine(secondBits));
    scaled(0x55d288, sine(angle));
    kept = fp::mul(cosine(angle), distance);
    const u32 besideBits = argumentFor(s32(u32(second) - 0x5a));
    arena.setFloat(0x55d28c, float(kept));
    scaled(0x55d290, cosine(besideBits));
    scaled(0x55d294, sine(angle));
    const u32 result = rendereffects::loadShapeTexture(app, shapes, shapeName, 0x80, 0x6ff9cc, 7);
    arena.setDword(kLoaded, 1);
    return result;
}

/* ---------------------------------------------------------------------------
 * The HUD editor: an element under the mouse
 * ------------------------------------------------------------------------- */

/* the port's HUD editor change's changes, in nfs3hp_main.cpp: the layout as laid out and not as
 * drawn, and how far past the screen's edge a box that draws nothing there may go. */
void hudLayoutDesigned(nfs::App* app, nfs::u32 rect, nfs::u32 element);
nfs::s32 hudDragSlack(nfs::App* app, nfs::u32 object, nfs::u32 side);

namespace
{

constexpr u32 kScreenWidth = 0x7cdac8, kScreenHeight = 0x7cdacc;
constexpr u32 kMouseX = 0x55e5e4, kMouseY = 0x55e5e8;
constexpr u32 kPercentToX = 0x539bd4, kPercentToY = 0x539bdc, kLastPixel = 0x539be4;   // doubles
constexpr u32 kXToPercent = 0x539bec, kYToPercent = 0x539bf4;                          // doubles

// An element of the HUD editor's.
constexpr u32 kElFlags = 5, kElX = 6, kElY = 8, kElPercentY = 0x1a, kElPercentX = 0x1c, kElWidth = 0x1e, kElHeight = 0x20;
constexpr u32 kElView = 0x3c, kElDesigned = 0x50, kElRight = 0x60, kElBottom = 0x64, kElGrabX = 0x68, kElGrabY = 0x6c;
constexpr u32 kElMoved = 0x70, kElPartner = 0x74, kElHandle = 0x78, kElEdges = 0x79, kElDragging = 0x7c;
constexpr std::uint8_t kFlagDragged = 4;
constexpr u32 kDragStart = 0x677e00, kEditedCamera = 0x677dfc, kEditedSide = 0x677df8;
constexpr u32 kSplitScreen = 1;  // GameSettings::playMode
constexpr std::int16_t kSmallestSide = 0x1a;

/* 0x4dfd56 (__CHP) and fistp: `value` cut to an integer towards zero, as fe::X87::truncated has it. */
std::int32_t truncated(nfs::App* app, Float value)
{
    const double chopped = crt::chop(app, double(value));
    return fp::toInteger<s32>(chopped);
}

}

/* 0x459fe0: an element dropped: where it now is into the layout's table, the HUD rebuilt, and
 * its place on the screen worked out from its percentages again, the percentages from what the
 * drag began with. */
u32 frontend::appfiles::hudEditorDrop(App* app, u32 element, u32 start)
{
    Arena arena(app);
    constexpr u32 kToX = 0x539bbc, kToY = 0x539bc4, kSize = 0x539bcc;   // doubles
    u32 result = element;
    if (gameSettings(arena).playMode != kSplitScreen)
    {
        const auto chop = [&](Float value) { return truncated(app, value); };
        const auto constant = [&](u32 at) { return Float(app->getMemory<double>(at)); };
        const auto wordField = [&](u32 field) { return Float(nfs::s16(arena.word(element + field))); };
        const auto sized = [&](u32 field, u32 screen) {
            return u32(s32(nfs::s16(arena.word(element + field)))) * screen;
        };
        // The element's view in edx across 0x422bd0 (handed to it too, which keeps it), on to 0x4853c0.
        const u32 view = arena.dword(element + kElView);
        const u32 target = carstate::targetOfCamera(app, 0);
        const u32 side = (arena.byte(target + 0x200) & 0x20) != 0 ? 1 : 0;
        const u32 layout = SETTINGS_ADDRESS(hud[0].rects) + side * u32(sizeof(HudRecord)) + (view << 4);
        copyDwords(arena, layout, element + kElDesigned, 4);
        hudLayoutDesigned(app, layout, view); /* port: the layout as laid out, not as drawn */
        hudelements::rebuildElement(app, 0, view);
        render::hudBandBuilt(app, 0);
        arena.setWord(element + kElPercentX, arena.word(start + 2));
        arena.setWord(element + kElPercentY, arena.word(start));

        const u32 width = arena.dword(kScreenWidth), height = arena.dword(kScreenHeight);
        const Float toX = constant(kToX);
        arena.setWord(element + kElX, std::uint16_t(chop(fp::mul(Float(s32(sized(kElPercentX, width))), toX))));
        const Float toY = constant(kToY);
        arena.setWord(element + kElY, std::uint16_t(chop(fp::mul(Float(s32(sized(kElPercentY, height))), toY))));
        const Float across = fp::mul(toX, Float(s32(sized(kElWidth, width))));
        const Float rightEdge = fp::add(across, wordField(kElX));
        result = sized(kElHeight, height);
        const Float down = fp::mul(toY, Float(s32(result)));
        const Float size = constant(kSize);
        const Float right = fp::add(rightEdge, size);
        const Float bottomEdge = fp::add(down, wordField(kElY));
        const std::int32_t rightPixel = chop(right);
        const Float bottom = fp::add(size, bottomEdge);
        arena.setDword(element + kElRight, u32(rightPixel));
        arena.setDword(element + kElBottom, u32(chop(bottom)));
    }
    const u32 partner = arena.dword(element + kElPartner);
    arena.setDword(element + kElMoved, 1);
    if (partner != 0)
    {
        arena.setDword(partner + kElMoved, 1);
        arena.setDword(element + kElPartner, 0);
    }
    return result;
}

/* 0x45a120: an element under the mouse, each frame: the drag begun when the button goes down
 * (where it was grabbed, the pointer held inside what it may reach), carried on while it stays
 * down -- moved, or with handles resized by its edges, held on the screen -- and the element
 * dropped when it comes up. */
u32 frontend::appfiles::hudEditorDrag(App* app, u32 element)
{
    Arena arena(app);
    const auto chop = [&](Float value) { return truncated(app, value); };
    const auto constant = [&](u32 at) { return Float(app->getMemory<double>(at)); };
    const auto i16 = [&](u32 field) -> s32 { return s32(nfs::s16(arena.word(element + field))); };
    const auto wordField = [&](u32 field) { return Float(nfs::s16(arena.word(element + field))); };
    const auto dwordField = [&](u32 field) { return Float(s32(arena.dword(element + field))); };
    const auto setWordTo = [&](u32 field, std::int32_t value) { arena.setWord(element + field, std::uint16_t(value)); };
    const auto screenWidth = [&] { return arena.dword(kScreenWidth); };
    const auto screenHeight = [&] { return arena.dword(kScreenHeight); };
    const auto integerOf = [&](u32 value) { return Float(s32(value)); };
    const auto mouseX = [&] { return fp::mul(integerOf(arena.dword(kMouseX) * screenWidth()), constant(kPercentToX)); };
    const auto mouseY = [&] { return fp::mul(integerOf(arena.dword(kMouseY) * screenHeight()), constant(kPercentToY)); };
    const auto fit = [&] {
        const Float half = constant(kLastPixel);
        const Float acrossPixels = fp::add(fp::mul(integerOf(u32(i16(kElWidth)) * screenWidth()), constant(kPercentToX)), wordField(kElX));
        arena.setDword(element + kElRight, u32(chop(fp::add(acrossPixels, half))));
        const u32 tall = u32(i16(kElHeight)) * screenHeight();
        const Float percentX = fp::div(fp::mul(wordField(kElX), constant(kXToPercent)), integerOf(screenWidth()));
        const Float downPixels = fp::add(fp::mul(integerOf(tall), constant(kPercentToY)), wordField(kElY));
        const Float bottom = fp::add(half, downPixels);
        arena.setDword(element + kElBottom, u32(chop(bottom)));
        setWordTo(kElPercentX, chop(percentX));
        setWordTo(kElPercentY, chop(fp::div(fp::mul(wordField(kElY), constant(kYToPercent)), integerOf(screenHeight()))));
    };
    const auto percentYNow = [&] {
        setWordTo(kElPercentY, chop(fp::div(fp::mul(wordField(kElY), constant(kYToPercent)), integerOf(screenHeight()))));
    };
    const auto percentXNow = [&] {
        setWordTo(kElPercentX, chop(fp::div(fp::mul(wordField(kElX), constant(kXToPercent)), integerOf(screenWidth()))));
    };

    // The box's size on the screen, what the editing camera's layout adds to its height.
    const Float boxWidth = fp::mul(integerOf(u32(i16(kElWidth)) * screenWidth()), constant(kPercentToX));
    const Float boxHeight = fp::mul(integerOf(u32(i16(kElHeight)) * screenHeight()), constant(kPercentToY));
    const u32 camera = arena.dword(kEditedCamera);
    const u32 widthPixels = u32(chop(boxWidth));
    u32 heightPixels = u32(chop(boxHeight));
    if (camera == 0 || camera == 1)
    {
        const u32 row = arena.dword(kEditedSide) * 368;
        heightPixels += arena.dword(row + 0x7497b4) - arena.dword(row + 0x7497ac);
    }

    if (glue::mouseKey(app) == 0)
    {
        if (arena.word(element + kElDragging) == 0)
            return element;
        const std::uint8_t flags = arena.byte(element + kElFlags);
        arena.setWord(element + kElDragging, 0);
        arena.setByte(element + kElFlags, flags & std::uint8_t(~kFlagDragged));
        hudEditorDrop(app, element, kDragStart);
        // What it leaves in eax the game's code hands back: no result, which no caller reads.
        controls::boundPointer(app, u32(0), u32(0), screenWidth(), screenHeight());
        return 0;
    }

    if (arena.word(element + kElDragging) == 0)
    {
        copyDwords(arena, kDragStart, element + kElPercentY, 2);
        arena.setByte(element + kElFlags, arena.byte(element + kElFlags) | kFlagDragged);
        const u32 handle = arena.dword(element + kElHandle);
        if (handle == 0 || handle == 0x108 || handle == 0x208 || handle == 0x409 || handle == 0x50a || handle == 0x60b)
            arena.setDword(element + kElGrabX, u32(chop(fp::sub(mouseX(), wordField(kElX)))));
        else if (handle == 0x809 || handle == 0x90b || handle == 0xa0a)
            arena.setDword(element + kElGrabX, u32(chop(fp::sub(dwordField(kElRight), mouseX()))));
        if (handle == 0 || handle == 0x108 || handle == 0x409 || handle == 0x50a || handle == 0x809 || handle == 0x90b)
            arena.setDword(element + kElGrabY, u32(chop(fp::sub(mouseY(), wordField(kElY)))));
        else if (handle == 0x208 || handle == 0x60b || handle == 0xa0a)
            arena.setDword(element + kElGrabY, u32(chop(fp::sub(dwordField(kElBottom), mouseY()))));
        fit();
        if (gameSettings(arena).playMode == kSplitScreen && arena.dword(element + kElView) != 8)
        {
            const u32 tall = screenHeight();
            const s32 halfTall = s32(tall) / 2;
            const u32 mouseRaw = arena.dword(kMouseY) * tall;
            const Float heightAsFloat = integerOf(tall);
            const Float mouse = fp::mul(integerOf(mouseRaw), constant(kPercentToY));
            const Float below = fp::sub(dwordField(kElBottom), mouse);
            const Float above = fp::sub(mouse, wordField(kElY));
            // Inside the half of the screen the mouse is in.
            if (s32(arena.dword(kMouseY)) < 0xf0)
            {
                const u32 top = u32(chop(above));
                const u32 bottom = u32(chop(fp::sub(Float(halfTall), below)));
                controls::boundPointer(app, 0, top, screenWidth(), bottom);
            }
            else
            {
                const Float lowest = fp::sub(heightAsFloat, below);
                const u32 bottom = u32(chop(lowest));
                const Float highest = fp::add(fp::add(above, Float(halfTall)), Float(1.0));
                const u32 top = u32(chop(highest));
                controls::boundPointer(app, 0, top, screenWidth(), bottom);
            }
        }
        const u32 view = arena.dword(element + kElView);
        const u32 second = s32(view) >= 0x17 ? 1 : 0;
        arena.setDword(kEditedSide, second);
        arena.setDword(kEditedCamera, second != 0 ? view - 0x17 : arena.dword(element + kElView));
        arena.setWord(element + kElDragging, 1);
    }

    const u32 tall = screenHeight();
    const u32 mouseRawY = arena.dword(kMouseY) * tall;
    if (arena.dword(element + kElHandle) == 0)
    {
        const Float x = mouseX();
        const Float y = fp::mul(integerOf(mouseRawY), constant(kPercentToY));
        setWordTo(kElX, chop(fp::sub(x, dwordField(kElGrabX))));
        setWordTo(kElY, chop(fp::sub(y, dwordField(kElGrabY))));

        u32 room = screenWidth() - widthPixels;
        room += u32(hudDragSlack(app, element, 1)); /* port: what is drawn stays on the screen */
        if (i16(kElX) > s32(room))
            setWordTo(kElX, std::int32_t(arena.word(kScreenWidth) - widthPixels + u32(hudDragSlack(app, element, 1)))); /* port */
        if (nfs::s16(arena.word(element + kElX)) < nfs::s16(-hudDragSlack(app, element, 0))) /* port: was 0 */
            arena.setWord(element + kElX, std::uint16_t(-hudDragSlack(app, element, 0))); /* port: was 0 */
        room = screenHeight() - heightPixels;
        room += u32(hudDragSlack(app, element, 3)); /* port */
        if (i16(kElY) > s32(room))
            setWordTo(kElY, std::int32_t(arena.word(kScreenHeight) - heightPixels + u32(hudDragSlack(app, element, 3)))); /* port */
        if (nfs::s16(arena.word(element + kElY)) < nfs::s16(-hudDragSlack(app, element, 2))) /* port: was 0 */
            arena.setWord(element + kElY, std::uint16_t(-hudDragSlack(app, element, 2))); /* port: was 0 */
        fit();
    }
    else
    {
        const std::uint8_t edges = arena.byte(element + kElEdges);
        const auto oneOver = [&](u32 size) { return fp::div(Float(1.0), integerOf(size)); };
        const auto bottomPixel = [&] { return arena.dword(element + kElBottom); };
        const auto rightPixel = [&] { return arena.dword(element + kElRight); };
        const Float one = Float(1.0);
        if ((edges & 1) != 0)
        {
            // By its top edge.
            const Float y = fp::mul(integerOf(mouseRawY), constant(kPercentToY));
            setWordTo(kElY, chop(fp::sub(y, dwordField(kElGrabY))));
            const Float scaled = fp::mul(integerOf(bottomPixel() - u32(i16(kElY)) + 1), constant(kYToPercent));
            const Float perPixel = oneOver(screenHeight());
            const std::int32_t percent = chop(fp::mul(scaled, perPixel));
            setWordTo(kElHeight, percent);
            if (std::int16_t(percent) < kSmallestSide)
            {
                const Float smallest = fp::mul(integerOf(tall * 26), constant(kPercentToY));
                setWordTo(kElHeight, kSmallestSide);
                setWordTo(kElY, chop(fp::add(fp::sub(dwordField(kElBottom), smallest), one)));
            }
            else if (i16(kElY) < 0)
            {
                const Float wanted = fp::mul(fp::mul(dwordField(kElBottom), constant(kYToPercent)), perPixel);
                const Float whole = fp::add(wanted, one);
                setWordTo(kElY, 0);
                setWordTo(kElHeight, chop(whole));
            }
            percentYNow();
        }
        else if ((edges & 2) != 0)
        {
            // By its bottom edge.
            const Float y = fp::mul(integerOf(mouseRawY), constant(kPercentToY));
            arena.setDword(element + kElBottom, u32(chop(fp::add(y, dwordField(kElGrabY)))));
            const Float scaled = fp::mul(integerOf(bottomPixel() - u32(i16(kElY)) + 1), constant(kYToPercent));
            const Float perPixel = oneOver(screenHeight());
            const std::int32_t percent = chop(fp::mul(scaled, perPixel));
            setWordTo(kElHeight, percent);
            if (std::int16_t(percent) < kSmallestSide)
            {
                const Float smallest = fp::mul(integerOf(tall * 26), constant(kPercentToY));
                setWordTo(kElHeight, kSmallestSide);
                arena.setDword(element + kElBottom, u32(chop(fp::add(fp::add(smallest, wordField(kElY)), constant(kLastPixel)))));
            }
            else if (s32(screenHeight()) <= s32(bottomPixel()))
            {
                arena.setDword(element + kElBottom, screenHeight() - 1);
                const Float scaledRest = fp::mul(integerOf(screenHeight() - u32(i16(kElY))), constant(kYToPercent));
                setWordTo(kElHeight, chop(fp::mul(scaledRest, perPixel)));
            }
        }
        const u32 wide = screenWidth();
        if ((edges & 4) != 0)
        {
            // By its left edge.
            setWordTo(kElX, chop(fp::sub(mouseX(), dwordField(kElGrabX))));
            const Float scaled = fp::mul(integerOf(rightPixel() - u32(i16(kElX)) + 1), constant(kXToPercent));
            const Float perPixel = oneOver(wide);
            const std::int32_t percent = chop(fp::mul(scaled, perPixel));
            setWordTo(kElWidth, percent);
            if (std::int16_t(percent) < kSmallestSide)
            {
                const Float smallest = fp::mul(integerOf(wide * 26), constant(kPercentToX));
                setWordTo(kElWidth, kSmallestSide);
                setWordTo(kElX, chop(fp::add(fp::sub(dwordField(kElRight), smallest), one)));
            }
            else if (i16(kElX) < 0)
            {
                const Float wanted = fp::mul(fp::mul(integerOf(rightPixel() + 1), constant(kXToPercent)), perPixel);
                setWordTo(kElX, 0);
                setWordTo(kElWidth, chop(wanted));
            }
            percentXNow();
        }
        else if ((edges & 8) != 0)
        {
            // By its right edge.
            arena.setDword(element + kElRight, u32(chop(fp::add(mouseX(), dwordField(kElGrabX)))));
            const Float scaled = fp::mul(integerOf(rightPixel() - u32(i16(kElX)) + 1), constant(kXToPercent));
            const Float perPixel = oneOver(wide);
            const std::int32_t percent = chop(fp::mul(scaled, perPixel));
            setWordTo(kElWidth, percent);
            if (std::int16_t(percent) < kSmallestSide)
            {
                const Float smallest = fp::mul(integerOf(wide * 26), constant(kPercentToX));
                setWordTo(kElWidth, kSmallestSide);
                arena.setDword(element + kElRight, u32(chop(fp::add(fp::add(smallest, wordField(kElX)), constant(kLastPixel)))));
            }
            else if (s32(wide) <= s32(rightPixel()))
            {
                arena.setDword(element + kElRight, wide - 1);
                const Float scaledRest = fp::mul(integerOf(wide - u32(i16(kElX))), constant(kXToPercent));
                setWordTo(kElWidth, chop(fp::mul(scaledRest, perPixel)));
            }
        }
    }
    // The game's code hands it the element in edx too, which it does not read.
    const u32 moved = hudlayout::elementMoved(app, element);
    arena.setDword(element + kElMoved, moved);
    if (moved == 0)
        return 0;
    copyDwords(arena, kDragStart, element + kElPercentY, 2);
    return element;
}

}
