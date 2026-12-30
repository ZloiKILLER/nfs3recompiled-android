#include "game_settings.h"
#include "native_ea_memory.h"
#include "native_ea_support.h"
#include "native_frontend_appfiles.h"
#include "crt.h"
#include "port_snd_calls.h"
#include "port_sound_slice.h"

#include <cstdint>
#include <string>

/* The race's banks from the game's archives, rewritten (port.h says how): a
 * bank read out of a .viv archive (0x43b830 opens one, 0x43b9d0 finds a file
 * in it, 0x43b9b0 closes it) into memory and added to SND -- its header
 * copied out where SND asks -- or, missing from the archive, the bank file of
 * the audio folder loaded instead (port_sound_music.cpp's bankLoaded).
 *
 * The game's state: 0x571124 the banks (12 bytes each: the handle, then at
 * +8 the memory it is in). */
namespace nfs3hp
{
namespace port
{

namespace
{

constexpr u32 kAllocName = 0x536a58;  // what the bank's memory is allocated as
constexpr u32 kBankNotKept = 7;  // what SND answers when it wants the header copied out
constexpr Var<int32_t> kSurround{0x5525a4};
// The speakers' names, the game's data addresses of their text (nfs3.exe 0x412920).
constexpr u32 kSpeakerNames[0xc] = { 0x536980, 0x536984, 0x536988, 0x53698c, 0x536990, 0x536994,
                                     0x536998, 0x53699c, 0x5369a0, 0x5369a4, 0x5369a8, 0x5369ac };
// The units' names likewise (nfs3.exe 0x412950).
constexpr u32 kUnitNames[7] = { 0x5369b0, 0x5369b4, 0x5369b8, 0x5369bc, 0x5369c0, 0x5369b0, 0x5369b0 };
constexpr u32 kAudioFolder = 0x7a2ab4;

#pragma pack(push, 1)
struct GameBank
{
    int32_t handle;
    int32_t other;
    u32 copy;
};
#pragma pack(pop)
constexpr Records<GameBank> kGameBanks{0x571124};

}  // namespace

/* 0x413750's core: the voice bank of archive `archive` -- or, no such
 * archive, the units' one (0x412950's names) of the audio folder -- for
 * speaker `speaker` (a name of 0x412920's, now and then the plain one; all
 * for 0x63) into bank slot `slot`.  The code's two arrays of names lie on
 * its stack, the speakers' then the units', and past the units' end are the
 * four words the archive's functions leave their results in (0 when the
 * names are read): an index past their ends reads those. */
void voiceBankLoaded(App* app, const char* archive, int32_t speaker, int32_t slot)
{
    constexpr u32 kSpeakers = 0xc, kUnits = 7, kWordsAfter = 4;
    u32 names[kSpeakers + kUnits + kWordsAfter] = {};
    for (u32 k = 0; k < kSpeakers; ++k)
        names[k] = kSpeakerNames[k];
    for (u32 k = 0; k < kUnits; ++k)
        names[kSpeakers + k] = kUnitNames[k];
    const auto nameAt = [&](u32 index) { return index < kSpeakers + kUnits + kWordsAfter ? names[index] : 0u; };
    const auto there = ea::host::fileThere(app, archive);
    std::string path = archive;
    if (there == 0)
    {
        // No such archive: the units' bank file of the audio folder.
        const u32 unit = nameAt(kSpeakers + frontend::appfiles::speechLanguage());
        path = crt::host::format(app, 0x536a28, arena::Words{kAudioFolder, unit});
    }
    u32 stream = 0, offset = 0, size = 0, handle = 0;
    const auto opened = ea::host::vivOpened(app, path.c_str(), &stream);
    const u32 file = u32(opened);
    bool plain = speaker == 0x63;
    if (!plain)
    {
        // Now and then (in 16 of 100) the plain one.
        const u32 random = nextRandom(app);
        plain = random % 100 <= 0xf;
    }
    std::string name;
    if (!plain)
    {
        const u32 speakerName = nameAt(u32(speaker));
        name = crt::host::format(app, 0x536a48, arena::Words{speakerName});
    }
    else
    {
        name = crt::host::format(app, 0x536a38, arena::Words{});
    }
    // Found or not, its result is not read: the size word says.
    ea::host::vivFileFound(app, file, name.c_str(), &offset, &size);
    if (size == 0)
    {
        // The archive has no such bank: it is closed again and nothing loaded.
        ea::host::vivClosed(app, file, &stream);
        return;
    }
    const auto reserved = ea::reserved(app, kAllocName, size, 0);
    u32 memory = u32(reserved);
    // The bank read from its place in the archive.
    crt::fseek(app, stream, offset, 0);
    crt::fread(app, memory, size, 1, stream);
    ea::host::vivClosed(app, file, &stream);
    const int32_t added = bankAdded(app, handle, memory);
    if (u32(added) == kBankNotKept)
    {
        // SND keeps no bank but its header: that copied out, the bank's memory freed.
        const int32_t headerSize = bankHeaderSize(app, int32_t(handle));
        const auto copyReserved = ea::reserved(app, kAllocName, u32(headerSize), 0);
        const u32 copy = u32(copyReserved);
        copyBankHeader(app, copy, int32_t(handle));
        ea::purgeBlock(app, memory);
        memory = copy;
    }
    GameBank& bank = kGameBanks(app, slot);
    bank.handle = int32_t(handle);
    bank.copy = memory;
}

/* 0x4138e0's: player `player`'s car bank of archive `archiveName` -- the
 * second player's in the split screen, the first's, or another's (surround or
 * not) -- or, missing from the archive, the audio folder's bank file of that
 * name.  Nothing reads what the code gave back (the bank's handle; for a bank
 * the audio folder gave, the archive's close). */
void carBankLoaded(App* app, const char* archiveName, int32_t player)
{
    u32 stream = 0, offset = 0, size = 0, handle = 0;
    const auto opened = ea::host::vivOpened(app, archiveName, &stream);
    const u32 archive = u32(opened);
    // The bank's name in the archive, and the file's ending without it.
    u32 inArchive, ending;
    const int32_t split = gameSettings(app).playMode;
    if (split == 1 && split != player)
    {
        inArchive = 0x536a5c;
        ending = 0x536a68;
    }
    else if (player == 0)
    {
        inArchive = 0x536a70;
        ending = 0x536a78;
    }
    else
    {
        inArchive = kSurround(app) != 0 ? 0x536a80 : 0x536a8c;
        ending = 0x536a98;
    }
    // Found or not, its result is not read: the size word says.
    ea::host::vivFileFound(app, archive, arena::text(app, inArchive), &offset, &size);
    if (size != 0)
    {
        const auto reserved = ea::reserved(app, kAllocName, size, 0);
        u32 memory = u32(reserved);
        // The bank read from its place in the archive.
        crt::fseek(app, stream, offset, 0);
        crt::fread(app, memory, size, 1, stream);
        ea::host::vivClosed(app, archive, &stream);
        const int32_t added = bankAdded(app, handle, memory);
        if (u32(added) == kBankNotKept)
        {
            // SND keeps no bank but its header: that copied out, the bank's memory freed.
            const int32_t headerSize = bankHeaderSize(app, int32_t(handle));
            const auto copyReserved = ea::reserved(app, kAllocName, u32(headerSize), 0);
            const u32 copy = u32(copyReserved);
            copyBankHeader(app, copy, int32_t(handle));
            ea::purgeBlock(app, memory);
            memory = copy;
        }
        GameBank& bank = kGameBanks(app, player);
        bank.copy = memory;
        bank.handle = int32_t(handle);
        return;
    }
    // The archive has no such bank: the audio folder's file of its own.
    const std::string name = std::string(arena::text(app, kAudioFolder)) + arena::text(app, ending);
    bankLoaded(app, name.c_str(), player, 0);
    ea::host::vivClosed(app, archive, &stream);
}

}  // namespace port
}  // namespace nfs3hp
