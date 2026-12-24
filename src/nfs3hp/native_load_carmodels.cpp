#include "native_ea_memory.h"
#include "native_ea_net.h"
#include "native_ea_support.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_text.h"
#include "native_game.h"
#include "native_graphics.h"
#include "native_arena.h"
#include "native_load_cardb.h"
#include "native_load_carmodels.h"
#include "native_load_saves.h"
#include "native_loading.h"
#include "port_menus.h"
#include "native_vertices.h"
#include "port_thrash.h"
#include "crt.h"
#include "os_system.h"
#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

/* The game's data: the cars' models and specs -- a car's carp.txt sent and
 * received over the network (the game's code from 0x49b540 to 0x49b9a9), the
 * cars' .fce models with their colours and their textures, from the .art,
 * the 00.tga or the car's .viv (0x49c700 to 0x49d596, 0x4b7a60, 0x4b7ba0),
 * and the players' own specs, carspecs\player1.spc and player2.spc (0x4dc3a0
 * to 0x4dcae1).  The game's code calls each function here by name.
 *
 * A car's carp.txt goes over the network as a header of 0x1c bytes (0 its
 * kind, 1 the car's id of 16 bytes, 0x14 its record's +0x380, 0x18 the
 * text's size) and then its bytes; the receiver keeps a record of its own
 * (0x55e5bc: +0 done, +4 the size, +8 the buffer, +0xc what is in, +0x10 the
 * FILE it is written to, the data path's Carp.txt, when there is no buffer).
 * Whole, the text is put into the car's folder's car.viv with the others.
 *
 * A car's model (the .fce loaded, made ready by 0x49cfa0) holds its
 * pictures' count at +0xc; its colours, 16 bytes each (hue, saturation,
 * brightness in 8.8 parts of a turn, and a fourth passed along), [+0x7fc] of
 * them at +0x800, and as many second colours ([+0x900]) at +0x904; its
 * textures' handles at +0x1e04.  A texture is made of the pictures' 32-bit
 * pixels (red, green, blue, alpha) scaled to a power of two no larger than
 * the size asked for, as 1555 words in a block of the game's memory (+0 the
 * width, +4 the height, +8 the pixels); a pixel with the top bit of its
 * alpha clear takes the car's colour (0x49cc50), one not quite opaque the
 * second colour.  The .art holds the pictures one after the other (+0 the
 * width, +4 the height, +8 the pixels); a .tga one picture (its 18 bytes'
 * header, the width at +0xc, the height at +0xe, its id's length at +0).
 *
 * The players' specs: a table of 50 for each player (0x8b9200 the first's,
 * 0x8b88a0 the second's), 0x30 bytes each: +0 a byte, whether it is in use,
 * +4 the car's id of 16 bytes, +0x14 the car's spec of 0x1c bytes (0x55d024
 * the default).  The file is the table whole; one not of this machine
 * (0x472940, by the game's module's name) is deleted and made anew.
 *
 * Each is a typed function (its core) under a name of its own.  A core calls
 * another of this file's as C++, and the other typed files' their headers declare as C++ too
 *; every other function of the game's, and Windows' through its imports, is
 * called directly.  A frame whose addresses a callee is handed is in the arena at the
 * code's depth (arena::Locals), and so do the frames the colour functions read before writing.
 * Strings are copied a byte after another, blocks a dword then a byte at a time (Watcom's
 * inlined strcpy, strcat and memcpy).  The x87's operations are fp's, in the game's order, a float
 * kept where the game stores one; chopping is the game's own (0x4dfd56). */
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

using i32 = std::int32_t;

// The network's carp.txt: the data path, the file it is written to, the
// receiver's record and what it takes next (0x12c bytes into the transfer's
// name), the .viv it is read from; the transfer's state's words.
constexpr u32 kDataPath = 0x7a28b4, kCarpFile = 0x79faac, kReceiver = 0x55e5bc, kTransferName = 0x79f97c;
constexpr u32 kNextBytes = 0x12c, kSendViv = 0x79f978, kTransferTitle = 0x79f5e0, kTransferWord = 0x79faa8;
// Its strings: "wb", "Carp.txt", "car.viv", "\carp.txt", "car.VIV".
constexpr u32 kWriteMode = 0x53c590, kCarpName = 0x53c584, kCarVivName = 0x53c594, kCarpPath = 0x53c59c;
constexpr u32 kCarVivPath = 0x53c5a8;
// The models': an empty name (the blocks' tag), "%s.viv", "car.fce", "%s.fce",
// "%s00.tga", "%s.art"; the .viv's ones.
constexpr u32 kNoName = 0x53c60c, kFceName = 0x53c634;
constexpr u32 kVivNoName = 0x53ff78;
// Their numbers: 6 (a double, the hue's sixths), 255 (a double); the two
// records of zeros nfs3.exe keeps among its code (0x4b7a10, 0x4b7a20).
constexpr u32 kFull = 0x53c668;
constexpr double kSix = 6.0;  // [0x53c660]
// Whether a pixel all black but its top bit is drawn as 0x8001.
constexpr u32 kBlackVisible = 0x7a3a6c;
// The specs: the players' tables, their names, the default spec; the path
// made, the folder before it, "carspecs\", ".spc".
constexpr u32 kFirstSpecs = 0x8b9200, kSecondSpecs = 0x8b88a0, kSpecsBytes = 0x960, kSpecBytes = 0x30;
constexpr u32 kSpecCount = 0x32, kFirstPlayer = 0x549784, kSecondPlayer = 0x54978c, kDefaultSpec = 0x55d024;
constexpr u32 kSpecPath = 0x564188, kSpecFolder = 0x7a2fb4, kSpecsFolder = 0x549770, kSpecExtension = 0x54977c;
// What is called: the paths' backslash, a file copied, the .viv's name the new car goes into;
// fopen, fclose, fwrite, mkdir, strrchr; sprintf; a file found in a .viv; fseek, fread; memmove; a
// model made ready; a texture allocated, its pixels given; vectors less another; __CHP; memset; a
// player's name valid; unlink, a file's size, access, chmod.  All typed,
// called as C++; the constant is __CHP's.
// The rest are the other typed files' (native_load_cardb.h, native_load_saves.h,
// native_ea_support.h, native_ea_memory.h, native_ea_net.h, native_graphics.h,
// native_vertices.h), called as C++: the car's folder marked, a car's record, id,
// folder's name, name, its index by id, the cars' data, a file put into a .viv, the transfer's
// state; a .viv opened, a file found in it, closed; a packet sent; the game's trace; the game's
// memory, memmove; a file loaded, there, loaded quietly; a texture allocated; a vector's length;
// a file's place in a .viv in memory; a spec file of this machine's; a file saved.

u16 half(nfs::App* app, u32 address)
{
    return app->getMemory<u16>(address);
}

void putHalf(nfs::App* app, u32 address, u16 value)
{
    app->getMemory<u16>(address) = value;
}

nfs::Float f64(nfs::App* app, u32 address)
{
    return nfs::Float(app->getMemory<double>(address));
}

/* Which table of specs player's is: the first's, the second's, or none. */
u32 specsOf(u32 player)
{
    return player == 0 ? kFirstSpecs : player == 1 ? kSecondSpecs : 0;
}

// A spec's fields: in use (a byte), its car's id (16 bytes), its car's spec (0x1c bytes).
constexpr u32 kSpecInUse = 0, kSpecCarId = 4, kSpecCar = 0x14, kCarIdBytes = 0x10, kCarSpecBytes = 0x1c;

/* 0x4529a0 (port::menus'): the path ended with a backslash. */
void endPath(App* app, u32 path)
{
    port::menus::backslashEnded(app, path);
}

/* 0x49cfa0: the FCE at `fce` made ready; the FCE. */
u32 modelReady(App* app, u32 fce)
{
    return loader::fceModelReady(app, fce);
}

/* 0x49c620: `texture` given the pixels. */
void textureGiven(App* app, u32 texture, u32 pixels, u32 width, u32 height)
{
    graphics::textureUpdated(app, texture, pixels, width, height);
}

/* 0x4721f0 (native_frontend_text's): whether `name` will do for a player's, 1 or 0. */
u32 nameWillDo(App* app, u32 name)
{
    return frontend::text::nameValid(app, name);
}

/* The menus' 0x452a00 (raceloading's): the file `from` copied to `to`. */
u32 copyFile(App* app, u32 to, u32 from)
{
    return frontend::raceloading::copyFile(app, to, from);
}

/* 0x439a50: car `car`'s record, or 0 past the last. */
u32 carRecord(App* app, i32 car)
{
    const u32 record = recordAt(app, u32(car));
    return record;
}

/* 0x439520: car `car`'s id, or 0. */
u32 carId(App* app, i32 car)
{
    return idOf(app, u32(car));
}

/* rep movsd, then rep movsb: `count` bytes from `from` to `to`, a dword at a time and the last
 * up to three a byte at a time. */
void copyGuest(App* app, u32 to, u32 from, u32 count)
{
    for (u32 n = count >> 2; n != 0; --n, to += 4, from += 4)
        put(app, to, at(app, from));
    for (u32 n = count & 3; n != 0; --n)
        putByte(app, to++, byte(app, from++));
}

/* Watcom's inlined strcpy: the string at `from` to `to`, its 0 too, a byte after another. */
void copyText(App* app, u32 to, u32 from)
{
    for (;;)
    {
        const u8 c = byte(app, from++);
        putByte(app, to++, c);
        if (c == 0)
            return;
    }
}

/* Watcom's inlined strcat: the string at `from` after the one at `to`. */
void appendText(App* app, u32 to, u32 from)
{
    while (byte(app, to) != 0)
        ++to;
    copyText(app, to, from);
}

}  // namespace

namespace
{

// The receiver's record: done, the size awaited, the buffer, what is in, the FILE written.
constexpr u32 kReceiverDone = 0, kReceiverSize = 4, kReceiverBuffer = 8, kReceiverIn = 0xc, kReceiverFile = 0x10;

/* 0x49b540's core: the receiver's record made ready for `bytes` bytes: into `buffer`, or with
 * none into the data path's Carp.txt, opened to write (0x4edfe8).  0, or -1 when it would not
 * open: the record is done then, as there is nowhere to put what comes. */
u32 beginReceive(App* app, u32 record, u32 bytes, u32 buffer)
{
    put(app, record + kReceiverIn, 0);
    put(app, record + kReceiverDone, 0);
    put(app, record + kReceiverSize, bytes);
    if (buffer != 0)
    {
        put(app, record + kReceiverFile, 0);
        put(app, record + kReceiverBuffer, buffer);
        return 0;
    }
    copyText(app, kCarpFile, kDataPath);
    endPath(app, kCarpFile);
    appendText(app, kCarpFile, kCarpName);
    const u32 file = crt::fopen(app, kCarpFile, kWriteMode);
    put(app, record + kReceiverFile, file);
    if (file == 0)
    {
        put(app, record + kReceiverBuffer, 0);
        put(app, record + kReceiverDone, 1);
        return 0xffffffff;
    }
    return 0;
}

// receiveCarpChunk's frame: four registers pushed, then 0x260 bytes -- the car's folder at -0x134
// and its carp.txt's path at -0x260, both handed to the functions it calls.
constexpr u32 kChunkPushed = 0x10, kChunkFrame = 0x260, kChunkFolder = 0x134, kChunkCarp = 0x260;
constexpr u32 kBackslash = 0x5c;

/* 0x49b5f0's core: `count` bytes at `data` taken by the receiver's record, unless it is done:
 * written to its file (fwrite; failing, the file closed, the record done, -1) or copied into its
 * buffer.  All in, the file closed and the receiver made ready for the next 0x12c bytes, into
 * the transfer's name; or, from the buffer, the record done and the car put together in its
 * folder (the data path's, made): its carp.txt copied in, car.viv made of it and the others, the
 * cars' data and the transfer's state brought up to date.  0.  The port's own: more bytes than
 * the size awaited are refused (the file closed, the record done, -1), and a car that loadCars
 * did not take is an Error. */
u32 receiveChunk(App* app, u32 record, u32 data, u32 count)
{
    if (at(app, record + kReceiverDone) != 0)
        return 0;
    const arena::Locals frame(app, kChunkFrame, kChunkPushed);
    const u32 folder = frame - kChunkFolder, carp = frame - kChunkCarp;
    const u32 file = at(app, record + kReceiverFile);
    const u32 left = at(app, record + kReceiverSize) - at(app, record + kReceiverIn);
    if (count > left || (file == 0 && at(app, record + kReceiverBuffer) == 0))
    {
        // The game's own sender ends at the size it gave: what goes past it has no place here.
        SDL_Log("[NET] a car's file refused: %u bytes more, %u awaited", unsigned(count), unsigned(left));
        if (file != 0)
            crt::fclose(app, file);
        put(app, record + kReceiverFile, 0);
        put(app, record + kReceiverDone, 1);
        return 0xffffffff;
    }
    if (file != 0)
    {
        const u32 written = crt::fwrite(app, data, count, 1u, file);
        if (written == 0)
        {
            crt::fclose(app, at(app, record + kReceiverFile));
            put(app, record + kReceiverFile, 0);
            put(app, record + kReceiverDone, 1);
            return 0xffffffff;
        }
    }
    else
        copyGuest(app, at(app, record + kReceiverBuffer) + at(app, record + kReceiverIn), data, count);
    const u32 in = at(app, record + kReceiverIn) + count;
    put(app, record + kReceiverIn, in);
    if (in != at(app, record + kReceiverSize))
        return 0;
    const u32 written = at(app, record + kReceiverFile);
    if (written != 0)
    {
        crt::fclose(app, written);
        put(app, record + kReceiverFile, 0);
        beginReceive(app, kReceiver, kNextBytes, kTransferName);
        return 0;
    }
    put(app, record + kReceiverDone, 1);
    copyText(app, folder, kDataPath);
    endPath(app, folder);
    const u32 last = crt::strrchr(app, folder, kBackslash);
    freePlayerFolder(app, last + 1);
    const std::string made = arena::text(app, last + 1);
    crt::mkdir(app, folder);
    endPath(app, folder);
    appendText(app, folder, kCarpName);
    copyFile(app, folder, kCarpFile);
    copyText(app, carp, folder);
    const u32 carpName = crt::strrchr(app, carp, kBackslash);
    copyText(app, carpName + 1, kCarVivName);
    const u32 viv = load::placeholderViv(app);
    copyFile(app, carp, viv);
    appendCarp(app, carp);
    loadCars(app);
    if (!lastCarIn(app, made.c_str()))
    {
        // No place left for it, or its files were not written.  The last car loaded is another then, the
        // player's own: with the flag of a received car its folder would be removed as the game quits.
        const arena::LocalText text(app, "Another player's car could not be added: too many cars, or no free space.");
        ea::error(app, text.address(), arena::Words({}));
        return 0xffffffff;
    }
    setLastId(app, kTransferTitle);
    nameLastCar(app, kTransferName);
    setLastFlags(app, at(app, kTransferWord));
    markLastAfterOthers(app);
    loadCars(app);
    return 0;
}

}  // namespace

namespace
{

// The header sent: the car's id at +1, its record's +0x380 at +0x14, the text's size at +0x18;
// 0x1c bytes in all.
constexpr u32 kHeaderCarId = 1, kHeaderCarWord = 0x14, kHeaderSize = 0x18, kHeaderBytes = 0x1c;
constexpr u32 kCarRecordWord = 0x380;

/* 0x4ea290: the file named `name` in the .viv at `viv` found, its place to [place] and its size
 * to [size]. */
void findVivEntry(App* app, u32 viv, const char* name, u32* place, u32* size)
{
    host::locateEntryNamed(app, viv, name, u32(0), place, size);
}

/* Whether a copy of `count` bytes from `from` to `to` lands on its source from above (memmove's
 * backwards: it gives `from` back; forwards, the end of the bytes written). */
bool movesBackwards(u32 from, u32 to, u32 count)
{
    return to > from && to < from + count;
}

/* 0x4ea4f0: `count` bytes from `from` to `to`. */
void moveMemory(App* app, u32 from, u32 to, u32 count)
{
    ea::moveMemory(app, to, from, count);
}

/* 0x49b800's core: car's carp.txt made ready to send: the header (+1 the car's id, +0x14 its
 * record's +0x380, +0x18 the text's size) filled in from the car's folder's car.VIV, opened (its
 * handle to 0x79f978) and its FILE put at the text; the car's name to the transfer's name, and
 * the header's 0x1c bytes sent to every machine (0x4a60e0).  The FILE. */
u32 beginSend(App* app, u32 header, u32 car)
{
    u32 size = 0, file = 0, place = 0;
    const u32 record = carRecord(app, i32(car));
    const u32 id = carId(app, i32(car));
    copyGuest(app, header + kHeaderCarId, id, kCarIdBytes);
    // The car's carp.txt: the data path, ended with a backslash, the car's folder and the carp's name.
    std::string path = arena::text(app, kDataPath);
    if (path.empty() || path.back() != '\\')
        path += '\\';
    const u32 folder = folderOf(app, car);
    path += arena::text(app, folder);
    path += arena::text(app, kCarpPath);
    // The .viv beside it: car.VIV in the same folder.
    const std::size_t lastBackslash = path.rfind('\\');
    const std::string viv = path.substr(0, lastBackslash + 1) + arena::text(app, kCarVivPath);
    const u32 opened = ea::host::vivOpened(app, viv.c_str(), &file);
    put(app, kSendViv, opened);
    ea::host::vivFileFound(app, at(app, kSendViv), path.substr(lastBackslash + 1).c_str(), &place, &size);
    crt::fseek(app, file, place, 0);
    put(app, header + kHeaderSize, size);
    put(app, header + kHeaderCarWord, at(app, record + kCarRecordWord));
    const u32 name = nameOf(app, car);
    copyText(app, kTransferName, name);
    ea::packetSent(app, u32(0), header, kHeaderBytes);
    return file;
}

}  // namespace

namespace
{

// A colour as red, green, blue and a fourth, and as hue, saturation, brightness and the fourth:
// a dword each.
constexpr u32 kRed = 0, kGreen = 4, kBlue = 8, kFourth = 0xc;
constexpr u32 kHue = 0, kSaturation = 4, kBrightness = 8;
// The hue's sixths in 16.16: green's third and blue's; the hue's sixths to a turn; 8.8 parts.
constexpr i32 kGreenThird = 0x20000, kBlueThird = 0x40000, kSixths = 6, kTurn = 0x100, kTop = 0xff;

/* cdq; idiv: `dividend` over `divisor`, the quotient and the remainder -- worked in 64 bits as
 * the game's code does, the quotient's low half. */
std::pair<u32, u32> divide(nfs::s64 dividend, u32 divisor)
{
    const nfs::s64 by = s32(divisor);
    return {u32(nfs::u64(dividend / by)), u32(nfs::u64(dividend % by))};
}

/* `a` over `b` in 16.16: the whole part, then the remainder's (cdq; idiv; shrd; sar; idiv). */
u32 fixedOver(u32 a, u32 b)
{
    const auto [whole, rest] = divide(s32(a), b);
    const nfs::s64 shifted = nfs::s64((nfs::u64(u32(s32(rest) >> 16)) << 32) | u32(rest << 16));
    return (whole << 16) + divide(shifted, b).first;
}

/* `a` times `b` in 16.16, rounded by the bit shifted out (imul; shl; shr; adc). */
u32 fixedTimes(u32 a, u32 b)
{
    const nfs::s64 product = nfs::s64(s32(a)) * s32(b);
    const u32 low = u32(nfs::u64(product));
    return (low >> 16) + (u32(nfs::u64(product) >> 32) << 16) + ((low >> 15) & 1);
}

/* `value` held to 0 to 255. */
u32 toByte(u32 value)
{
    return s32(value) < 0 ? 0 : s32(value) > kTop ? u32(kTop) : value;
}

/* 0x49c880's core: the colour at `rgb` -- red, green, blue, 0 to 255, and a fourth -- as hue,
 * saturation and brightness to `hsv`: the hue in 8.8 parts of a turn (its sixth from which of
 * the three is largest), the others 0 to 255, each held to 0 to 255; the fourth as it is.  A hue
 * below 0 has its high word counted on (inc word [hsv + 2]), as the code does.  The colour is
 * read again where the code reads it, after the first writes: the two may be one.  The brightness
 * stored. */
u32 rgbToHsvOf(const u32* rgb, u32* hsv)
{
    constexpr u32 red_ = kRed / 4, green_ = kGreen / 4, blue_ = kBlue / 4, fourth_ = kFourth / 4;
    constexpr u32 hue_ = kHue / 4, saturation_ = kSaturation / 4, brightness_ = kBrightness / 4;
    const u32 red = rgb[red_], green = rgb[green_], blue = rgb[blue_];
    const u32 greenBlueMost = s32(blue) < s32(green) ? green : blue;
    const u32 most = s32(greenBlueMost) < s32(red) ? red : greenBlueMost;
    const u32 greenBlueLeast = s32(green) < s32(blue) ? green : blue;
    const u32 least = s32(greenBlueLeast) > s32(red) ? red : greenBlueLeast;
    const u32 fourth = rgb[fourth_];
    hsv[hue_] = 0;
    hsv[saturation_] = 0;
    hsv[fourth_] = fourth;
    const u32 range = most - least;
    hsv[brightness_] = most;
    if (most != 0 && range != 0)
    {
        hsv[saturation_] = divide(s32(range << 8), most).first;
        u32 hue;
        if (most == rgb[red_])
            hue = fixedOver(rgb[green_] - rgb[blue_], range);
        else if (const u32 g = rgb[green_]; most == g)
            hue = fixedOver(rgb[blue_] - rgb[red_], range) + kGreenThird;
        else
            hue = fixedOver(rgb[red_] - g, range) + kBlueThird;
        hsv[hue_] = hue;
        const u32 sixth = divide(s32(hsv[hue_]), kSixths).first;
        hsv[hue_] = sixth;
        if (s32(sixth) < 0)
            hsv[hue_] += 0x10000;   // the hue's high half counted on, as the code's inc word [hsv + 2]
    }
    hsv[hue_] = fixedTimes(kTurn, hsv[hue_]);
    hsv[hue_] = toByte(hsv[hue_]);
    hsv[saturation_] = toByte(hsv[saturation_]);
    const u32 brightness = toByte(hsv[brightness_]);
    hsv[brightness_] = brightness;
    return brightness;
}

/* rgbToHsvOf on the game's memory. */
u32 rgbToHsvAt(App* app, u32 rgb, u32 hsv)
{
    return rgbToHsvOf(&app->getMemory<u32>(rgb), &app->getMemory<u32>(hsv));
}

}  // namespace

namespace
{

/* 0x4dfd56 (__CHP): `value` chopped toward 0, and stored as a dword (fistp). */
u32 chopToInteger(App* app, const nfs::Float& value)
{
    const double whole = crt::chop(app, double(value));
    return u32(fp::toInteger<s32>(nfs::Float(whole)));
}

}  // namespace

namespace host
{
namespace
{

/* hsvToRgbAt below on host pointers (this file's): the colour's four words at `hsv` to the four
 * at `rgb`, each read again where the code reads it -- the two may be one.  The blue stored. */
u32 hsvToRgbAt(App* app, const u32* hsv, u32* rgb)
{
    const auto in = [&](u32 offset) { return hsv[offset / 4]; };
    const auto out = [&](u32 offset) { return rgb[offset / 4]; };
    const auto set = [&](u32 offset, u32 value) { rgb[offset / 4] = value; };
    set(kFourth, in(kFourth));
    const u32 brightness = in(kBrightness);
    if (s32(brightness) <= 0)
    {
        set(kGreen, 0);
        set(kBlue, 0);
        set(kRed, 0);
    }
    else if (s32(in(kSaturation)) <= 0)
    {
        set(kRed, brightness);
        set(kGreen, brightness);
        set(kBlue, brightness);
    }
    else
    {
        const u32 hue = in(kHue);
        const u32 sixth = u32(s32(hue * u32(kSixths)) >> 8);
        const u32 fraction = chopToInteger(
            app, fp::sub(fp::mul(nfs::Float(s32(hue)), nfs::Float(kSix)), nfs::Float(s32(sixth << 8))));
        const u32 part = fixedOver(fraction, kTurn);
        const u32 saturation = in(kSaturation);
        const u32 low = u32(s32(in(kBrightness) * (kTurn - saturation)) >> 8);
        const u32 falling = u32(s32((kTurn - fixedTimes(saturation, part)) * in(kBrightness)) >> 8);
        const u32 full = in(kBrightness);
        const u32 rising = u32(s32((kTurn - fixedTimes(saturation, 0x10000 - part)) * full) >> 8);
        switch (sixth)
        {
        case 0:
            set(kRed, in(kBrightness));
            set(kGreen, rising);
            set(kBlue, low);
            break;
        case 1:
            set(kRed, falling);
            set(kGreen, in(kBrightness));
            set(kBlue, low);
            break;
        case 2:
            set(kRed, low);
            set(kGreen, in(kBrightness));
            set(kBlue, rising);
            break;
        case 3:
            set(kRed, low);
            set(kGreen, falling);
            set(kBlue, in(kBrightness));
            break;
        case 4:
            set(kGreen, low);
            set(kRed, rising);
            set(kBlue, in(kBrightness));
            break;
        case 5:
            set(kRed, full);
            set(kGreen, low);
            set(kBlue, falling);
            break;
        default:
            break;
        }
    }
    set(kRed, toByte(out(kRed)));
    set(kGreen, toByte(out(kGreen)));
    const u32 held = toByte(out(kBlue));
    set(kBlue, held);
    return held;
}

}  // namespace
}  // namespace host

namespace
{

/* 0x49ca50's core: the colour at `hsv` as hue, saturation and brightness to `rgb` as red, green
 * and blue, each held to 0 to 255, and the fourth as it is: none bright, black; none saturated,
 * grey; else by the hue's sixth (the x87's (hue * 6) less its whole sixths, chopped), the
 * switch's six cases (nfs3.exe's table at 0x49ca34) -- a sixth out of them leaves the three as
 * they were before the holding.  The colour is read again where the code reads it, after the
 * first writes: the two may be one.  The blue stored. */
u32 hsvToRgbAt(App* app, u32 hsv, u32 rgb)
{
    return host::hsvToRgbAt(app, &app->getMemory<u32>(hsv), &app->getMemory<u32>(rgb));
}

}  // namespace

namespace
{

// A 1555 pixel: its top bit, and a channel's five bits at 10 (red), 5 (green) and 0 (blue).
constexpr u32 kPixelTop = 0x8000, kPixelBlueBits = 0xff;

/* What 0x49cc50 gives: the pixel, and its red and green with the top bit. */
struct Tinted
{
    u32 pixel, redGreen;
};

/* 0x49cc50's core: the 1555 pixel in the colour at `color` (hue, saturation, brightness, the
 * fourth): 0 unless its top bit is set; else its blue (as a brightness, over 255 less the
 * colour's fourth unless that is 255) times the colour's brightness, held to 255, makes the
 * colour's red, green and blue (hsvToRgbAt), 1555 again with the top bit.  The colour asked as
 * hue, saturation and brightness and as red, green and blue, which the code keeps in its frame,
 * are its own here. */
Tinted tint(App* app, u32 pixel, const u32* color)
{
    if ((pixel & kPixelTop) == 0)
        return Tinted{0, 0};
    u32 hsv[4], rgb[4] = {};  // rgb: a sixth outside 0..5 would leave its three unwritten
    const u32 blue = ((pixel & 0xffff) << 3) & kPixelBlueBits;
    float scale = float(nfs::Float(s32(blue)));
    if (color[kFourth / 4] != kTop)
        scale = float(fp::div(nfs::Float(scale),
                              fp::sub(f64(app, kFull), nfs::Float(s32(color[kFourth / 4])))));
    hsv[kHue / 4] = color[kHue / 4];
    hsv[kSaturation / 4] = color[kSaturation / 4];
    const u32 brightness =
        chopToInteger(app, fp::mul(nfs::Float(s32(color[kBrightness / 4])), nfs::Float(scale)));
    hsv[kBrightness / 4] = brightness;
    if (s32(hsv[kBrightness / 4]) > kTop)
        hsv[kBrightness / 4] = kTop;
    hsv[kFourth / 4] = color[kFourth / 4];
    host::hsvToRgbAt(app, hsv, rgb);
    const u32 redGreen = ((u32(s32(rgb[kRed / 4]) >> 3) << 10) | kPixelTop)
                           | (u32(s32(rgb[kGreen / 4]) >> 3) << 5);
    return Tinted{u32(s32(rgb[kBlue / 4]) >> 3) | redGreen, redGreen};
}

// A model's colours' count (+0x7fc) and its colours (+0x800); its second colours' count (+0x900)
// and its second colours (+0x904); 16 bytes a colour.
constexpr u32 kModelColors = 0x7fc, kModelColor = 0x800, kModelSeconds = 0x900, kModelSecond = 0x904;
constexpr u32 kColorShift = 4;
// The distance to beat at first (the code's float bits 0x447a0000).
constexpr float kStartDistance = 1000.0f;

/* Red, green and blue at `rgb` to floats at `to`, each a float of the dword (fild; fstp). */
void rgbToFloats(const u32* rgb, float* to)
{
    to[0] = float(nfs::Float(s32(rgb[kRed / 4])));
    to[1] = float(nfs::Float(s32(rgb[kGreen / 4])));
    to[2] = float(nfs::Float(s32(rgb[kBlue / 4])));
}

/* 0x49d240's core: which of the model's colours (as many as it has of both kinds) is nearest the
 * colour at `color`, as red, green and blue (hsvToRgbAt each): the first nearer than 1000 and
 * every other one nearer; 0 if none.  The distance is the vectors' (0x4e0000 the difference,
 * 0x4e06a0 its length, on the x87's stack) compared there with the best, as the code does: C0
 * set below it, or unordered.  The index. */
u32 nearestColor(App* app, u32 model, const u32* color)
{
    // A model's colour as floats, the one asked, and their difference.
    float tried[3] = {}, wanted[3] = {}, difference[3] = {};
    u32 rgb[4] = {};
    float best = kStartDistance;
    u32 nearest = 0;
    host::hsvToRgbAt(app, color, rgb);
    rgbToFloats(rgb, wanted);
    for (u32 index = 0; s32(index) < s32(at(app, model + kModelColors))
                          && s32(index) < s32(at(app, model + kModelSeconds));
         ++index)
    {
        host::hsvToRgbAt(app, &app->getMemory<u32>(model + kModelColor + (index << kColorShift)), rgb);
        rgbToFloats(rgb, tried);
        vertices::vec::offset<false>(1, wanted, tried, difference);
        const double length = vertices::vec::length(difference);
        const float distance = float(length);
        const bool below = (fp::compare(nfs::Float(length), nfs::Float(best)) & 0x100) != 0;
        if (below)
        {
            nearest = index;
            best = distance;
        }
    }
    return nearest;
}

}  // namespace

namespace
{

// The .fce's colours' count, its colours (0x100 bytes: 16 at most), its 12 bytes at +0x28.
constexpr u32 kFceColorsBytes = 0x100, kFceTwelve = 0x28, kTwelveBytes = 0xc, kMostColors = 0x10;
// fseek's whence: from the start, from where it is.
constexpr u32 kSeekSet = 0, kSeekCurrent = 1;

}  // namespace

/* 0x49c700's core: the colours of the model car.fce in the .viv named `name` ("%s.viv"): their
 * count ([+0x7fc]) to *count, the first `wanted` of them (16 at most) as red, green, blue and
 * the fourth, a byte each, to `colors` on; its 12 bytes at +0x28 to `twelve`.  Not found, a trace
 * of mrc.c's line 0x5a and *count 0. */
void coloursRead(App* app, const char* name, u32 colors, u32 wanted, u32* count, u32 twelve)
{
    u32 file = 0, place = 0, found = 0;
    u32 read = 0, hsv[0x40] = {}, rgb[4] = {};
    *count = 0;
    const std::string vivName = std::string(name) + ".viv";
    const u32 viv = ea::host::vivOpened(app, vivName.c_str(), &file);
    if (viv == 0)
        return;
    ea::host::vivFile(app, viv, arena::text(app, kFceName), &place, &found);
    if (found == 0)
    {
        ea::host::vivClosed(app, viv, &file);
        // mrc.c's trace (line 0x5a), compiled out: the words the code pushes for it go unread.
        ea::traceOff(app);
        return;
    }
    const auto seekFrom = [&](u32 offset) {
        crt::fseek(app, file, place, kSeekSet);
        crt::fseek(app, file, offset, kSeekCurrent);
    };
    seekFrom(kModelColors);
    crt::host::fread(app, &read, 4, 1, file);
    seekFrom(kModelColor);
    crt::host::fread(app, hsv, kFceColorsBytes, 1, file);
    seekFrom(kFceTwelve);
    crt::fread(app, twelve, kTwelveBytes, 1, file);
    ea::host::vivClosed(app, viv, &file);
    for (u32 index = 0; s32(index) < s32(wanted) && index < kMostColors; ++index)
    {
        host::hsvToRgbAt(app, hsv + 4 * index, rgb);
        const u32 colorAt = colors + index * 4;
        putByte(app, colorAt, u8(rgb[0]));
        putByte(app, colorAt + 1, u8(rgb[1]));
        putByte(app, colorAt + 2, u8(rgb[2]));
        putByte(app, colorAt + 3, u8(rgb[3]));
    }
    *count = read;
}

namespace
{

// A 32-bit pixel: red, green, blue, alpha a byte each; a 1555 word's channels at 10, 5 and 0.
constexpr u32 kPixelGreen = 1, kPixelBlue = 2, kPixelAlpha = 3, kAlphaHalf = 0x80, kAlphaFull = 0xff;
constexpr u32 kBlackDrawn = 0x8001;
// The texture's sides: the largest power of two no larger than the picture's, from 512 down.
constexpr u32 kSides[] = {0x200, 0x100, 0x80, 0x40, 0x20, 0x10, 8, 4, 2};

/* 0x49cd00's core: the `width` by `height` pixels at `pixels` (32 bits each) scaled to `toWidth`
 * by `toHeight` 1555 words at `to`, the nearest pixel of each: the top bit from the alpha's being
 * any; tinted (tint, as deep as the code calls it) in the colour `color` where the alpha's top
 * bit is clear, else in `second` where it is not 0xff -- when there is the colour; 0x8000 drawn
 * as 0x8001 while [0x7a3a6c]'s low bit is set.  The steps are the x87's quotients stored as
 * floats, the nearest pixel the step's sum chopped (0x4dfd56). */
void scaleInto(App* app, u32 to, u32 pixels, u32 width, u32 height, u32 toWidth,
               u32 toHeight, const u32* color, u32 second)
{
    const nfs::Float across = fp::div(nfs::Float(s32(width)), nfs::Float(s32(toWidth)));
    const nfs::Float down = fp::div(nfs::Float(s32(height)), nfs::Float(s32(toHeight)));
    const float columnStep = float(across), rowStep = float(down);
    for (u32 row = 0; s32(row) < s32(toHeight); ++row)
    {
        const u32 sourceRow =
            chopToInteger(app, fp::mul(nfs::Float(s32(row)), nfs::Float(rowStep)));
        const u32 line = pixels + ((sourceRow * width) << 2);
        float x = 0.0f;
        const auto nearest = [&]() -> u32 {
            const u32 column = chopToInteger(app, nfs::Float(x));
            return line + (column << 2);
        };
        for (u32 column = 0; s32(column) < s32(toWidth); ++column)
        {
            const u32 alphaSource = nearest();
            const u32 top = byte(app, alphaSource + kPixelAlpha) != 0 ? kPixelTop : 0;
            const u32 source = nearest();
            const u32 high = u32(byte(app, source + kPixelBlue)) >> 3;
            const u32 low = u32(byte(app, source)) >> 3;
            const u32 middle = u32(byte(app, source + kPixelGreen)) >> 3;
            const u32* tintIn = nullptr;  // the colour a tint is in, if any
            if (color != nullptr && byte(app, source + kPixelAlpha) < kAlphaHalf)
                tintIn = color;
            else if (second != 0)
            {
                const u32 alpha = nearest();
                if (byte(app, alpha + kPixelAlpha) < kAlphaFull)
                    tintIn = &app->getMemory<u32>(second);
            }
            u32 pixel;
            if (tintIn != nullptr)
            {
                const u32 plain = ((high << 10) | top | (middle << 5) | low) & 0xffff;
                pixel = tint(app, plain, tintIn).pixel;
            }
            else
                pixel = low | top | (high << 10) | (middle << 5);
            putHalf(app, to, u16(pixel));
            if ((at(app, kBlackVisible) & (half(app, to) == kPixelTop ? 1u : 0u)) != 0)
                putHalf(app, to, kBlackDrawn);
            x = float(fp::add(nfs::Float(x), nfs::Float(columnStep)));
            to += 2;
        }
    }
}

/* 0x49cea0's core: the `width` by `height` pixels at `pixels` made a texture at `texture`: its
 * size ([texture], [texture + 4]) the largest power of two no larger than the width, 512 at most
 * (the port's: 256 in the game's code, 512 reached only where the size asked for is 512,
 * port_thrash.h) -- or the size asked for when the width is larger than it -- and the pixels
 * scaled to it at texture + 8, in the colours `color` and `second`. */
void fitInto(App* app, u32 texture, u32 pixels, u32 width, u32 height,
                            u32 asked, const u32* color, u32 second)
{
    u32 size = 1;
    if (s32(width) > s32(asked))
        size = asked;
    else
        for (const u32 side : kSides)
            if (s32(width) >= s32(side))
            {
                size = side;
                break;
            }
    put(app, texture + 4, size);
    put(app, texture, size);
    scaleInto(app, texture + 8, pixels, width, height, at(app, texture), at(app, texture + 4), color,
            second);
}

}  // namespace

namespace
{

// A model's pictures' count (+0xc).  A picture of the .art: its width, its height, its 32-bit
// pixels at +8.  A texture's block: its width, its height, its 1555 words at +8; a block of the
// game's memory allocated at 16 bytes' alignment.
constexpr u32 kModelPictures = 0xc, kPictureWidth = 0, kPictureHeight = 4, kPicturePixels = 8;
// A model's textures' handles (+0x1e04 on, one a picture).
constexpr u32 kModelTexture = 0x1e04;
constexpr u32 kTextureWidth = 0, kTextureHeight = 4, kTexturePixels = 8, kBlockAlign = 0x10;
// A .tga's header: its id's length (+0), its width (+0xc) and height (+0xe), little-endian
// words; the pixels after its 18 bytes and the id.
constexpr u32 kTgaIdLength = 0, kTgaWidth = 0xc, kTgaHeight = 0xe, kTgaHeader = 0x12;
// A file loaded as it is, or quietly (0x4e0ec0's mode).
constexpr u32 kLoadPlain = 0, kLoadQuiet = 0x10;

/* A texture's block's bytes for `most` a side: two bytes a pixel and the width and height. */
u32 textureBytes(u32 most)
{
    return most * most * 2 + kTexturePixels;
}

/* 0x49d130's core: the textures of the model from the .art's pictures at `picture`, `most` at
 * most each way, in the colour `color` -- and the model's second colours' first, if it has them:
 * each picture fitted into a block of the game's memory (fitInto), allocated as a texture
 * (0x49c600, its handle to the model's +0x1e04 on) and given the pixels (0x49c620); a picture of
 * no size has no texture (0).  Only for a model of more than one picture -- the block, which the
 * code allocated and lost for the others, allocated only then (a port). */
void loadArt(App* app, u32 model, u32 picture, u32 most, const u32* color)
{
    const u32 count = at(app, model + kModelPictures);
    if (s32(count) <= 1)
        return;
    const u32 block = ea::reserved(app, kNoName, textureBytes(most), kBlockAlign);
    const u32 seconds = at(app, model + kModelSeconds);
    const u32 second = seconds != 0 ? model + kModelSecond : 0;
    for (u32 index = 0; s32(index) < s32(count); ++index)
    {
        const u32 handle = model + index * 4 + kModelTexture;
        if (at(app, picture + kPictureWidth) != 0 && at(app, picture + kPictureHeight) != 0)
        {
            fitInto(app, block, picture + kPicturePixels, at(app, picture + kPictureWidth),
                           at(app, picture + kPictureHeight), most, color, second);
            const u32 texture = graphics::allocatedTexture(
                app, at(app, block + kTextureWidth), at(app, block + kTextureHeight));
            put(app, handle, texture);
            textureGiven(app, texture, block + kTexturePixels, at(app, block + kTextureWidth),
                              at(app, block + kTextureHeight));
        }
        else
            put(app, handle, 0);
        picture += ((at(app, picture + kPictureWidth) * at(app, picture + kPictureHeight)) << 2) + kPicturePixels;
    }
    if (block != 0)
        ea::purgeBlock(app, block);
}

/* 0x49d320's core: the model's texture from the .tga at `tga`, `most` at most each way (a .tga of
 * 512 a side or more at 512, for a model of the one picture it is read for: the port's,
 * port_thrash.h): in the second colour of the model's nearest the colour at `color` (the first
 * without that colour; none without second colours) -- a model of one picture only, and a
 * picture of some size, else no texture (0); the texture `texture`, or one allocated (0x49c600),
 * its handle to the model's +0x1e04, given the pixels (0x49c620) when `upload` says so; the
 * fitted pixels copied to `copyTo` when there is one.  The block of the game's memory they were
 * fitted in freed.  What the load gives back: the texture of a model of one picture and a
 * .tga of some size, the .tga's id's length for one of no size, else the model's pictures'
 * count -- the copy's end (the start when it overlaps its source from above) where one was
 * made, the block's freeing's answer where one was. */
u32 loadTga(App* app, u32 model, u32 tga, u32 most, u32 texture, const u32* color,
                            u32 upload, u32 copyTo)
{
    const auto word = [&](u32 offset) { return u32(byte(app, tga + offset) | byte(app, tga + offset + 1) << 8); };
    if (at(app, model + kModelPictures) == 1)
        most = u32(port::driver::texture512Side(s32(most), int32_t(word(kTgaWidth))));
    const u32 block = ea::reserved(app, kNoName, textureBytes(most), kBlockAlign);
    u32 second = 0;
    if (at(app, model + kModelSeconds) != 0)
    {
        u32 nearest = 0;
        if (color != nullptr)
        {
            const u32 found = nearestColor(app, model, color);
            nearest = found;
        }
        second = model + kModelSecond + (nearest << kColorShift);
    }
    const u32 pictures = at(app, model + kModelPictures);
    u32 result = pictures;
    if (pictures == 1)
    {
        const u32 width = word(kTgaWidth), height = word(kTgaHeight);
        const u32 idLength = byte(app, tga + kTgaIdLength);
        result = idLength;
        if (width != 0 && height != 0)
        {
            fitInto(app, block, tga + kTgaHeader + idLength, width, height, most, color, second);
            if (texture == 0)
            {
                const u32 handle = graphics::allocatedTexture(
                    app, at(app, block + kTextureWidth), at(app, block + kTextureHeight));
                texture = handle;
            }
            else
            {
                // port: the texture given made the fitted size, 256 or 512 (port_thrash.h)
                port::driver::resizeTexture(app, texture, at(app, block + kTextureWidth));
            }
            result = texture;
            put(app, model + kModelTexture, texture);
            if (upload != 0)
                textureGiven(app, texture, block + kTexturePixels, at(app, block + kTextureWidth),
                             at(app, block + kTextureHeight));
        }
        else
            put(app, model + kModelTexture, 0);
    }
    if (copyTo != 0)
    {
        const u32 from = block + kTexturePixels;
        const u32 bytes = (at(app, block + kTextureWidth) * 2) * at(app, block + kTextureHeight);
        moveMemory(app, from, copyTo, bytes);
        result = movesBackwards(from, copyTo, bytes) ? from : copyTo + bytes;
    }
    if (block != 0)
    {
        const u32 freed = ea::purgeBlock(app, block);
        result = freed;
    }
    return result;
}

/* 0x49d450's core: the car's model named `name`: "%s.fce" loaded and made ready, its texture from
 * "%s00.tga" when it is of one picture and the file named `name` is there, else from "%s.art" (each
 * path sprintf'd, a string of this function's own);
 * `most` at most each way, in its colour `color` (of as many as it has).  The files loaded
 * freed; the model. */
u32 loadModel(App* app, const char* name, u32 most, u32 color)
{
    std::string path = std::string(name) + ".fce";
    const u32 fce = ea::host::loadWhole(app, path.c_str(), kLoadPlain);
    const u32 model = modelReady(app, fce);
    path = std::string(name) + "00.tga";
    bool fromTga = false;
    if (at(app, model + kModelPictures) == 1)
    {
        const bool exists = ea::host::fileThere(app, name);
        fromTga = exists;
    }
    // The colour asked for: the model's colour `color` modulo as many as it has (idiv's
    // remainder), or none.
    const auto colorOf = [&]() -> const u32* {
        const u32 colors = at(app, model + kModelColors);
        if (s32(colors) <= 0)
            return nullptr;
        return &app->getMemory<u32>(model + kModelColor + (divide(s32(color), colors).second << kColorShift));
    };
    if (fromTga)
    {
        const u32 tga = ea::host::loadWhole(app, path.c_str(), kLoadQuiet);
        loadTga(app, model, tga, most, 0, colorOf(), 1, 0);
        if (tga != 0)
            ea::purgeBlock(app, tga);
    }
    else
    {
        path = std::string(name) + ".art";
        const u32 art = ea::host::loadWhole(app, path.c_str(), kLoadQuiet);
        loadArt(app, model, art, most, colorOf());
        if (art != 0)
            ea::purgeBlock(app, art);
    }
    return model;
}

}  // namespace

namespace
{

// A car's model (+0x8a4) and its colour as hue, saturation and brightness (+0x8a8 on).
constexpr u32 kCarModel = 0x8a4, kCarColor = 0x8a8;

}  // namespace

/* 0x4b7a60's core: the model named `name` in the .viv at `viv` (0x4ea290 finds "%s.fce" and
 * "%s00.tga" in it): the .fce copied into a block of the game's memory and made ready, its
 * texture from the .tga, `most` at most each way -- in the colour at `color` (red, green, blue
 * and the fourth, a byte each: as hue, saturation and brightness to the car's +0x8a8 on) when
 * there is one.  The block. */
u32 vivModelLoaded(App* app, u32 car, const char* name, u32 most, u32 color, u32 viv)
{
    u32 place = 0, size = 0;
    u32 hsv[4] = {}, rgb[4] = {};  // 16 zero bytes each (nfs3.exe 0x4b7a10 and 0x4b7a20 held zeros)
    findVivEntry(app, viv, (std::string(name) + ".fce").c_str(), &place, &size);
    const u32 fce = viv + place;
    const u32 block = ea::reserved(app, kVivNoName, size, u32(0));
    ea::moveMemory(app, block, fce, size);
    modelReady(app, block);
    findVivEntry(app, viv, (std::string(name) + "00.tga").c_str(), &place, &size);
    const u32 tga = viv + place;
    const u32* asked = nullptr;
    if (color != 0)
    {
        // The cast entry's colour (named in the settings block).
        rgb[kRed / 4] = placeAt<u8>(app, color);
        rgb[kGreen / 4] = placeAt<u8>(app, color + 1);
        rgb[kBlue / 4] = placeAt<u8>(app, color + 2);
        rgb[kFourth / 4] = placeAt<u8>(app, color + 3);
        rgbToHsvOf(rgb, hsv);
        put(app, car + kCarColor + kHue, hsv[kHue / 4]);
        put(app, car + kCarColor + kSaturation, hsv[kSaturation / 4]);
        put(app, car + kCarColor + kBrightness, hsv[kBrightness / 4]);
        asked = hsv;
    }
    loadTga(app, block, tga, most, 0, asked, 1, 0);
    vertices::modelMade(app, block);
    return block;
}

/* 0x4b7ba0's core: another of the model named `name` in the .viv at `viv`: "%s.fce" copied into a
 * block of the game's memory, given the texture of the car's model and made ready.  The block;
 *. */
u32 vivModelCopied(App* app, u32 car, const char* name, u32 viv)
{
    u32 place = 0, size = 0;
    findVivEntry(app, viv, (std::string(name) + ".fce").c_str(), &place, &size);
    const u32 fce = viv + place;
    const u32 block = ea::reserved(app, kVivNoName, size, u32(0));
    moveMemory(app, fce, block, size);
    put(app, block + kModelTexture, at(app, at(app, car + kCarModel) + kModelTexture));
    modelReady(app, block);
    vertices::modelMade(app, block);
    return block;
}

namespace
{

// A file's size asked for with this mode; chmod's read and write; access's write.
constexpr u32 kSizeMode = 0x10, kReadWrite = 0x180, kWritable = 2;

/* Player's spec `index`'s 0x30 bytes, or 0: no table for the player, or the index outside 0 to 49. */
u32 specSlot(u32 player, i32 index)
{
    const u32 table = specsOf(player);
    if (table == 0 || index < 0 || index >= i32(kSpecCount))
        return 0;
    return table + u32(index) * kSpecBytes;
}

/* Player's table of specs' name: the first's, the second's, or 0. */
u32 specsName(u32 player)
{
    return player == 0 ? kFirstPlayer : player == 1 ? kSecondPlayer : 0;
}

/* Whether the `count` bytes at `a` are those at `b` (repe cmpsb). */
bool sameBytes(App* app, u32 a, u32 b, u32 count)
{
    for (u32 i = 0; i < count; ++i)
        if (byte(app, a + i) != byte(app, b + i))
            return false;
    return true;
}

/* 0x4dc3a0's core: player's spec `index` marked in use or not; nothing for an index outside. */
void markSpec(App* app, u32 player, i32 index, u8 inUse)
{
    const u32 slot = specSlot(player, index);
    if (slot != 0)
        putByte(app, slot + kSpecInUse, inUse);
}

/* 0x4dc3f0's core: whether player's spec `index` is in use; 0 for none. */
u8 specInUse(App* app, u32 player, i32 index)
{
    const u32 slot = specSlot(player, index);
    return slot != 0 ? byte(app, slot + kSpecInUse) : 0;
}

/* 0x4dc440's core: player's spec `index`'s car id's address, or 0. */
u32 specCarId(u32 player, i32 index)
{
    const u32 slot = specSlot(player, index);
    return slot != 0 ? slot + kSpecCarId : 0;
}

/* 0x4dc490's core: the first of player's specs whose car id is the 16 bytes at `id`, in use or
 * not; -1 for none. */
i32 specOfCar(App* app, u32 player, u32 id)
{
    if (specsOf(player) == 0)
        return -1;
    for (i32 index = 0; index < i32(kSpecCount); ++index)
        if (sameBytes(app, specSlot(player, index) + kSpecCarId, id, kCarIdBytes))
            return index;
    return -1;
}

/* 0x4dc500's core: player's first spec not in use, or -1. */
i32 firstFreeSpec(App* app, u32 player)
{
    if (specsOf(player) == 0)
        return -1;
    for (i32 index = 0; index < i32(kSpecCount); ++index)
        if (specInUse(app, player, index) == 0)
            return index;
    return -1;
}

/* 0x4dc5a0's core: player's spec `index` given the car id at `id` and the spec at `spec`, each
 * cleared (0x4e0640) where there is none; nothing for an index outside. */
void storeSpec(App* app, u32 player, i32 index, u32 id, u32 spec)
{
    const u32 slot = specSlot(player, index);
    if (slot == 0)
        return;
    if (id != 0)
        copyGuest(app, slot + kSpecCarId, id, kCarIdBytes);
    else
        crt::memset(app, slot + kSpecCarId, 0u, kCarIdBytes);
    if (spec != 0)
        copyGuest(app, slot + kSpecCar, spec, kCarSpecBytes);
    else
        crt::memset(app, slot + kSpecCar, 0u, kCarSpecBytes);
}

/* 0x4dc670's core: player's specs made anew: the table cleared, then each car there is (to the
 * first there is not) given a spec in use, its id and the default spec, while there are specs
 * free.  How many. */
i32 makeDefaultSpecs(App* app, u32 player)
{
    i32 made = 0;
    const u32 table = specsOf(player);
    if (table == 0)
        return made;
    crt::memset(app, table, 0u, kSpecsBytes);
    for (i32 car = 0;; ++car)
    {
        const u32 record = carRecord(app, car);
        if (record != 0 && made < i32(kSpecCount))
        {
            const u32 id = carId(app, car);
            if (id != 0)
            {
                storeSpec(app, player, made, id, kDefaultSpec);
                markSpec(app, player, made, 1);
                ++made;
            }
        }
        if (record == 0)
            return made;
    }
}

/* 0x4dc710's core: player's specs brought up to the cars there are: each in use whose car is no
 * longer known (0x439990) cleared and marked free; each car there is (to the first there is not)
 * without a spec given one, free, its id and the default spec.  Whether anything was added or
 * taken. */
bool refreshSpecsOf(App* app, u32 player)
{
    bool changed = false;
    const u32 table = specsOf(player);
    if (table == 0)
        return changed;
    for (i32 index = 0; index < i32(kSpecCount); ++index)
    {
        if (specInUse(app, player, index) == 0)
            continue;
        const u32 id = specCarId(player, index);
        if (id == 0)
            continue;
        const u32 known = placeById(app, arena::memory(app, u32(id)));
        if (known != 0xffffffff)
            continue;
        storeSpec(app, player, index, 0, 0);
        markSpec(app, player, index, 0);
        changed = true;
    }
    for (i32 car = 0;; ++car)
    {
        const u32 record = carRecord(app, car);
        if (record != 0)
        {
            const u32 id = carId(app, car);
            if (id != 0)
            {
                const i32 found = specOfCar(app, player, id);
                const i32 free = found >= 0 ? -1 : firstFreeSpec(app, player);
                if (free != -1)
                {
                    storeSpec(app, player, free, id, kDefaultSpec);
                    markSpec(app, player, free, 1);
                    changed = true;
                }
            }
        }
        if (record == 0)
            return changed;
    }
}

/* 0x4dc800's core: the specs' file of the player named `name`, made at 0x564188: the folder
 * ([0x7a2fb4] on), "carspecs\", the name, ".spc".  Its address. */
u32 makeSpecPath(App* app, u32 name)
{
    putByte(app, kSpecPath, 0);
    copyText(app, kSpecPath, kSpecFolder);
    appendText(app, kSpecPath, kSpecsFolder);
    appendText(app, kSpecPath, name);
    appendText(app, kSpecPath, kSpecExtension);
    return kSpecPath;
}

/* 0x4dc8b0's core: player's specs from the file's `bytes` bytes at `file` (0x30 at least), a
 * spec's 0x30 bytes at a time, 50 at most.  How many. */
i32 readSpecsFrom(App* app, u32 player, u32 file, u32 bytes)
{
    const u32 table = specsOf(player);
    i32 index = 0;
    if (file == 0 || table == 0 || bytes < kSpecBytes)
        return index;
    for (u32 offset = 0; s32(offset) < s32(bytes) && index < i32(kSpecCount); offset += kSpecBytes)
    {
        copyGuest(app, table + u32(index) * kSpecBytes, file + offset, kSpecBytes);
        ++index;
    }
    return index;
}

u32 saveSpecs(App* app, u32 player);

/* 0x4dca50's core: player's specs saved, when the player's name will do: the file made writable
 * if it is there and is not (chmod 0x180), the specs brought up to the cars there are, the table
 * written whole (0x4eebb0).  What that gives, or 0. */
u32 saveSpecs(App* app, u32 player)
{
    const u32 name = specsName(player), table = specsOf(player);
    if (name == 0)
        return 0;
    const u32 valid = nameWillDo(app, name);
    if (valid == 0 || table == 0)
        return 0;
    const u32 path = makeSpecPath(app, name);
    const bool exists = ea::fileThere(app, path);
    if (exists)
    {
        const u32 locked = crt::access(app, path, kWritable);
        if (locked != 0)
            crt::chmod(app, path, kReadWrite);
    }
    refreshSpecsOf(app, player);
    return saveBlockQuietly(app, path, table, kSpecsBytes);
}

}  // namespace

/* 0x4dc940's core: player's specs loaded, when the player's name will do: the table cleared; a
 * file of another machine's (0x472940, by the program's path) deleted, and with none the specs made anew and saved; else the file
 * read in and freed, and saved again if bringing it up to the cars there are changed it -- made
 * anew instead when it would not load.  The player for one with no
 * table, 0 for a name that will not do, else what the last of the specs' functions gave;
 *. */
u32 playerSpecs(App* app, u32 player)
{
    const u32 table = specsOf(player), name = specsName(player);
    if (name == 0)
        return player;
    const u32 valid = nameWillDo(app, name);
    if (valid == 0 || table == 0)
        return valid;
    crt::memset(app, table, 0u, kSpecsBytes);
    const u32 path = makeSpecPath(app, name);
    // The program's path, C:\ and its name.
    const std::string module = os::kProgramPath;
    const bool exists = ea::fileThere(app, path);
    bool anew = !exists;
    if (!anew)
    {
        const u32 foreign =
            host::writtenBefore(app, arena::text(app, path), module.c_str());
        if (foreign != 0)
        {
            crt::unlink(app, path);
            anew = true;
        }
    }
    if (anew)
    {
        makeDefaultSpecs(app, player);
        return saveSpecs(app, player);
    }
    const u32 size = frontend::eadisplay::fileSize(app, path);
    const u32 file = ea::loadQuietly(app, path, kSizeMode);
    if (file == 0)
    {
        const i32 made = makeDefaultSpecs(app, player);
        return u32(made);
    }
    if (s32(size) > 0)
        readSpecsFrom(app, player, file, size);
    ea::purgeBlock(app, file);
    const bool changed = refreshSpecsOf(app, player);
    if (!changed)
        return 0;
    return saveSpecs(app, player);
}

/* The typed cores of the thunks above, for callers that call them as C++ (native_load_carmodels.h). */
u32 colourToHsv(App* app, u32 rgb, u32 hsv)
{
    return rgbToHsvAt(app, rgb, hsv);
}

u32 host::colourToHsv(const u32* rgb, u32* hsv)
{
    return rgbToHsvOf(rgb, hsv);
}

u32 hsvToColour(App* app, u32 hsv, u32 rgb)
{
    return hsvToRgbAt(app, hsv, rgb);
}

u32 host::hsvToColour(App* app, const u32* hsv, u32* rgb)
{
    return host::hsvToRgbAt(app, hsv, rgb);
}

u32 tgaLoaded(App* app, u32 model, u32 tga, u32 most, u32 texture, u32 color,
                               u32 upload, u32 copyTo)
{
    return loadTga(app, model, tga, most, texture, color != 0 ? &app->getMemory<u32>(color) : nullptr, upload,
                   copyTo);
}

u32 host::tgaLoaded(App* app, u32 model, u32 tga, u32 most, u32 texture, const u32* color,
                    u32 upload, u32 copyTo)
{
    return loadTga(app, model, tga, most, texture, color, upload, copyTo);
}

u32 modelLoaded(App* app, u32 name, u32 most, u32 color)
{
    return loadModel(app, arena::text(app, name), most, color);
}

/* The same named by a host string. */
u32 host::modelLoaded(App* app, const char* name, u32 most, u32 color)
{
    return loadModel(app, name, most, color);
}

u32 specIndexOf(App* app, u32 player, u32 id)
{
    return u32(specOfCar(app, player, id));
}

u32 specsSavedOf(App* app, u32 player)
{
    return saveSpecs(app, player);
}

u32 carpReceiveBegun(App* app, u32 record, u32 bytes, u32 buffer)
{
    return beginReceive(app, record, bytes, buffer);
}

u32 carpChunkReceived(App* app, u32 record, u32 data, u32 count)
{
    return receiveChunk(app, record, data, count);
}

u32 carpSendBegun(App* app, u32 header, u32 car)
{
    return beginSend(app, header, car);
}

}  // namespace load
}  // namespace nfs3hp
