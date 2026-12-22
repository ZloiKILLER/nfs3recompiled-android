#include "native_frontend_connect.h"
#include "native_frontend_menus.h"
#include "crt.h"
#include "game_settings.h"
#include "native_ea_memory.h"
#include "native_ea_net.h"
#include "native_ea_threads.h"
#include "native_game.h"
#include "native_frontend.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_glue.h"
#include "native_frontend_loop.h"
#include "native_frontend_netsession.h"
#include "native_frontend_netlibrary.h"
#include "native_raceload.h"
#include "port_buttons.h"
#include "port_dialogs.h"
#include "port_draw2d.h"
#include "port_loop.h"
#include "port_menus.h"
#include "port_snd_stream_calls.h"
#include "port_sound_music.h"
#include "native_graphics.h"
#include "menu_records.h"
#include "port.h"
#include <lib/app.h>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <cstddef>

namespace nfs3hp
{
namespace
{

/* A typed core called as C++ whose function changes no register but eax: the first `Taken` of `words` its arguments (the
 * rest what the game's code has in the other registers, which the function does not read); its
 * result. */
template <auto Core, std::size_t... I>
auto directOf(nfs::App* app, const nfs::u32* words, std::index_sequence<I...>)
{
    if constexpr (std::is_invocable_v<decltype(Core), nfs::App*, decltype(words[I])...>)
        return Core(app, words[I]...);
    else
        return Core(app, words[I]...);
}

template <auto Core, std::size_t Taken, typename... Words>
nfs::u32 directKept(nfs::App* app, Words... words)
{
    const nfs::u32 all[] = { nfs::u32(words)..., 0 };
    return nfs::u32(directOf<Core>(app, all, std::make_index_sequence<Taken>{}));
}

}  // namespace
}  // namespace nfs3hp

/* The network's menus, decompiled:
 *
 *   connect    MENUS/CONNECT.MNU: how the game is connected -- IPX, TCP/IP, modem,
 *              serial or RaceNet -- with the questions, lists and lines to type
 *              in each of them puts up, and their answers;
 *   ipx        IPX.MNU: the games found on the network, a game's name, creating
 *              one, joining one, the list looked for again every so often.
 *
 * The port hides RaceNet, the modem and the serial cable (the port's hidden connections change):
 * connect gives those three items no handler, so their questions below are not
 * reached any more; they are kept as the game has them.
 *
 * Each function a C++ core in frontend::connect (native_frontend_connect.h), run as a handler by
 * its ID (menu_handlers_screens2.cpp).  A core of the menu files is called as C++, the port's and
 * the libraries' as C++ too.
 * The network's own functions take what they are handed by address in the game's memory: the
 * program's own empty texts and zero bytes where the code copies them into its frame, and
 * createSession's frame, which stays in the arena (see there). */
namespace nfs3hp
{

/* The TCP/IP port a race is hosted and joined on, the launcher's (nfs3hp_main.cpp,
 * the port's network port change), and whether its Network Mode is the Modern Patch's. */
nfs::u32 networkPort();
bool networkModern();

namespace
{

using fe::Arena;
using fe::ArenaString;
using fe::Item;

/* The screen's item by its codelink, by name (frontend::menus::host::findItem); null when it has none. */
Item itemByCodelink(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    return Item(arena, frontend::menus::host::findItem(arena.app(), menu, codelink.text));
}
using App = nfs::App;
using nfs::u32;

/* ---------------------------------------------------------------------------
 * What these screens share
 * ------------------------------------------------------------------------- */

// The items' codelinks.
constexpr ArenaString kRaceNet{ 0x5378f8, "racenet" };
constexpr ArenaString kIpx{ 0x537900, "ipx" };
constexpr ArenaString kTcp{ 0x537904, "tcp" };
constexpr ArenaString kModem{ 0x537908, "modem" };
constexpr ArenaString kSerial{ 0x537910, "serial" };
constexpr ArenaString kJoinGame{ 0x537918, "joingame" };
constexpr ArenaString kCreateGame{ 0x537924, "creategame" };
constexpr ArenaString kRefreshList{ 0x537930, "refreshlist" };
constexpr ArenaString kGameName{ 0x537840, "gamename" };   // an edit box's, and the name IPX's own session goes by
constexpr ArenaString kEscape{ 0x5378e8, "escape" };
constexpr ArenaString kAllocName{ 0x537830, "" };          // the memory's name: none
constexpr ArenaString kColonSpace{ 0x537834, ": " };
constexpr ArenaString kComPortFormat{ 0x537838, "%s: %d" };

// The game's state.
constexpr nfs::u32 kConnectWord = 0x5556cc;       // int16, cleared as connect opens
constexpr nfs::u32 kRaceNetUnwanted = 0x5556ce;   // int16: RaceNet greyed out and hidden
constexpr nfs::u32 kTicks = 0x79c1a4;
constexpr nfs::u32 kGameList = 0x5f3ff0;          // int16 count, and +4 the games, 64 bytes each
constexpr nfs::u32 kNextRefresh = 0x5f3fec;
constexpr std::uint32_t kRefreshEvery = 0x500;
constexpr nfs::u32 kSelectList = 0x5556c8;        // the games' list on the screen
constexpr nfs::u32 kModemCount = 0x5f3df0;
constexpr nfs::u32 kModemNames = 0x5f3df4;        // 30 bytes each
constexpr std::int32_t kComPorts = 4;
constexpr nfs::u32 kNetworkKind = 0x7a22e4;
constexpr nfs::u32 kNetworkHost = 0x7a22da;       // int16
constexpr nfs::u32 kDevFlags = 0x55eb2e;          // byte
constexpr std::uint8_t kSkipNetwork = 0x10;         // no network at all: the fourth kind of race
constexpr nfs::u32 kRaceNetDial = 0x55e894;
constexpr nfs::u32 kHeldKey = 0x664648;

// A select list's rows (menu::SelectItem::texts), 8 bytes each (the text, and a byte 0 after it).
constexpr nfs::u32 kListRowSize = 8;
constexpr nfs::u32 kGameSize = 0x40;
constexpr nfs::u32 kGamesField = 4;


// What a screen's handler hands the menu loop: on to the selected button's nextmenu (port_loop.cpp).
constexpr nfs::u32 kMenuGoOn = 5;
constexpr nfs::u32 kMenuRaceNetDial = 0xa;
constexpr int kMessageRedraws = 15;

// A line of the language's text put in one of a dialog's arrays.
void putText(Arena& arena, nfs::u32 at, std::uint32_t id)
{
    arena.setDword(at, fe::text(arena, id));
}

/* 0x44b170: the screen drawn again and shown. */
void redrawMenu(Arena& arena)
{
    port::buttons::screenRedrawn(arena.app());
}

/* 0x444a60: the message to go on the next pass.  It reads no register. */
void endMessage(Arena& arena)
{
    port::dialogs::endMessageOf(arena.app());
}

void flush(Arena& arena)
{
    frontend::connect::flushKeys(arena.app(), 0);
}

/* The "join" button's look: grey with no games listed. */
void showJoinable(Arena& arena, Item join)
{
    const nfs::u32 games = arena.dword(kGameList);
    join.setDisabled(games == 0 || arena.word(games) == 0);
}

void greyIfThere(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    if (Item item = itemByCodelink(arena, menu, codelink))
        item.setDisabled(true);
}

}  // namespace

/* ---------------------------------------------------------------------------
 * Looking for games
 * ------------------------------------------------------------------------- */

/* 0x43f220: the games on the network looked for -- the pointer busy meanwhile,
 * the screen redrawn by 0x43f1f0 -- and shown as the rows of the list `list`:
 * one a game, or one line saying there are none. */
nfs::u32 frontend::connect::refreshGames(App* app, u32 list)
{
    constexpr nfs::u32 kBusyPointer = 3, kNormalPointer = 0;
    constexpr nfs::u32 kLookFor = 0x180;
    constexpr std::uint32_t kNoGames = 0xbd;
    Arena arena(app);
    setPointer(app, kBusyPointer);
    arena.setDword(kGameList, listSessions(app, kLookFor, SETTINGS_ADDRESS(players[0].name), 1, true));
    setPointer(app, kNormalPointer);
    arena.setDword(kNextRefresh, arena.dword(kTicks) + kRefreshEvery);

    menu::SelectItem& select = port::record<menu::SelectItem>(app, list);
    if (const nfs::u32 old = select.texts)
    {
        ea::purgeBlock(app, old);
        select.texts = 0;
    }
    const nfs::u32 games = arena.dword(kGameList);
    const std::int32_t count = std::int16_t(arena.word(games));
    if (count != 0)
    {
        select.count = nfs::u32(count);
        select.texts = ea::reserved(app, kAllocName.address,
                                                           nfs::u32(count + 1) * kListRowSize, 0);
        const nfs::u32 rows = select.texts;
        for (std::int32_t i = 0; i < count; ++i)
        {
            const nfs::u32 row = rows + nfs::u32(i) * kListRowSize;
            arena.setDword(row, arena.dword(games + kGamesField) + nfs::u32(i) * kGameSize);
            arena.setByte(row + 4, 0);
        }
    }
    else
    {
        select.count = 1;
        select.texts = ea::reserved(app, kAllocName.address, 2 * kListRowSize, 0);
        const nfs::u32 line = fe::text(arena, kNoGames);
        arena.setDword(select.texts, line);
        arena.setByte(select.texts + 4, 0);
    }
    // The eax it leaves is the item it was handed.
    port::buttons::selectLaidOut(arena.app(), list);
    return list;
}

/* ---------------------------------------------------------------------------
 * connect: IPX and TCP/IP's list, a TCP address
 * ------------------------------------------------------------------------- */

namespace
{

constexpr nfs::u32 kListTitle = 0x55571c;       // a line
constexpr nfs::u32 kListEntries = 0x5556f4;     // the entries' names
constexpr nfs::u32 kListEntryHelp = 0x555708;   // a line of help for each
constexpr nfs::u32 kListTicks = 0x5556e0;
constexpr nfs::u32 kListButtons = 0x555724;
constexpr nfs::u32 kListMode = 0x5f3fe8;        // what the list was opened for: 0 IPX, 1 TCP/IP, 2 a modem
constexpr nfs::u32 kKindTick = 0x5f3fe4;
constexpr nfs::u32 kOwnOnlyTick = 0x5f3fe0;

}  // namespace

/* 0x43f320: the list of how the game goes on the network, ticked as it is set. */
void frontend::connect::openProtocolList(App* app, u32 mode)
{
    Arena arena(app);
    crt::memset(arena.app(), kListEntries, 0, 0x14);
    crt::memset(arena.app(), kListEntryHelp, 0, 0x14);
    crt::memset(arena.app(), kListTitle, 0, 8);
    crt::memset(arena.app(), kListButtons, 0, 0xc);
    putText(arena, kListTitle, 0x15);
    putText(arena, kListEntries, 0x1b);
    putText(arena, kListEntries + 4, 0x1c);
    arena.setDword(kListEntries + 8, 0);
    putText(arena, kListEntries + 12, 0x1d);
    putText(arena, kListEntries + 16, 0x1e);
    putText(arena, kListEntryHelp, 0x1f);
    putText(arena, kListEntryHelp + 4, 0x20);
    arena.setDword(kListEntryHelp + 8, 0);
    putText(arena, kListEntryHelp + 12, 0x21);
    putText(arena, kListEntryHelp + 16, 0x22);
    putText(arena, kListButtons, 0xf9);
    putText(arena, kListButtons + 4, 0xc6);

    arena.setDword(kListMode, mode);
    if (mode <= 2)
    {
        gameSettings(arena).networkGame = 0;
        arena.setDword(kNetworkKind, mode == 2 ? 0 : 1);
    }
    arena.setDword(kKindTick, arena.dword(kNetworkKind) == 0);
    arena.setDword(kOwnOnlyTick, gameSettings(arena).networkGame == 0);
    port::dialogs::openListOf(app, 1, kListTitle, 2, kListEntries, kListTicks,
                                                     kListEntryHelp, 2, kListButtons, 0, 0, 0,
                                                     u32(menu::id::protocolListAnswered));
}

/* 0x43f4e0: a line to type the game's TCP address in. */
void frontend::connect::openAddressDialog(App* app)
{
    constexpr nfs::u32 kLines = 0x5f4008, kButtons = 0x5f4010;
    Arena arena(app);
    putText(arena, kLines, 0x17);
    putText(arena, kLines + 4, 0xa);
    putText(arena, kButtons, 0xf9);
    putText(arena, kButtons + 4, 0xc6);
    frontend::dialogs::openEdit(app, 2, kLines, 2, kButtons, 0, SETTINGS_ADDRESS(tcpAddress), 0x1d, 1,
                                menu::id::addressAnswered);
}

/* 0x43f640: the player's name typed for a game to create: the list next. */
nfs::u32 frontend::connect::gameNameAnswer(App* app, u32 answer, u32 closes)
{
    Arena arena(app);
    arena.setByte(closes, 0);
    if (answer == fe::kDialogEnter)
    {
        const std::uint32_t focus = fe::dialogFocus(arena);
        if (focus == 0)
            openProtocolList(app, 0);
        else if (focus == 1)
            arena.setByte(closes, 1);
    }
    else if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
    }
    return 0;
}

/* 0x43f680: a TCP address typed: kept, looked up, and the game there joined,
 * with a message up meanwhile. */
nfs::u32 frontend::connect::addressAnswer(App* app, u32 answer, u32 closes)
{
    constexpr std::uint32_t kConnecting = 0xc;
    constexpr nfs::u32 kAddressBytes = 0x14, kFoundAddress = 0x7a03ac;
    Arena arena(app);
    const nfs::u32 typed = fe::dialogEditText(arena);
    arena.setByte(closes, 0);
    const std::uint32_t focus = fe::dialogFocus(arena);
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
        flush(arena);
        return 0;
    }
    if (answer != fe::kDialogEnter)
        return 0;
    if (focus == 1)
    {
        arena.setByte(closes, 1);
    }
    else if (focus == 0)
    {
        // The host's address, 0x14 bytes (the code's frame): findAddress copies it from where the lookup
        // left it (0x7a03ac), and joinSession is handed it there, the same bytes -- it reads them only for a
        // listed connection, and TCP's is not one.
        std::uint8_t endpoint[kAddressBytes];
        arena.copyString(SETTINGS_ADDRESS(tcpAddress), typed);
        if (host::findAddress(app, typed, endpoint) != 0)
        {
            arena.setByte(closes, 1);
            fe::messageBox(arena, kConnecting);
            for (int i = 0; i < kMessageRedraws; ++i)
                redrawMenu(arena);
            if (joinSession(app, kFoundAddress) != 0)
            {
                endMessage(arena);
                redrawMenu(arena);
                flush(arena);
                return kMenuGoOn;
            }
            // port: joinSession's message of why stays up; the original closes it here, never drawn.
            arena.setByte(closes, 0);
        }
    }
    flush(arena);
    return 0;
}

/* 0x43f760: TCP/IP's question answered: create (the list), join (an address). */
nfs::u32 frontend::connect::tcpAnswer(App* app, u32 answer, u32 closes)
{
    Arena arena(app);
    arena.setByte(closes, 0);
    const bool leaves = answer == fe::kDialogEscape || (answer == fe::kDialogEnter && fe::dialogFocus(arena) == 2);
    if (useTcp(app, SETTINGS_ADDRESS(players[0].name)) == 0)
    {
        // port: its message of why stays up, but for an answer that only leaves; the original closes it here always,
        // never drawn.
        if (leaves)
            arena.setByte(closes, 1);
        return 0;
    }
    if (answer == fe::kDialogEnter)
    {
        const std::uint32_t focus = fe::dialogFocus(arena);
        if (focus == 0)
            openProtocolList(app, 1);
        else if (focus == 1)
            openAddressDialog(app);
        else if (focus == 2)
            arena.setByte(closes, 1);
    }
    else if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
    }
    return 0;
}

/* 0x43f7e0: the list's answer: its first button makes what the list was opened
 * for, its second closes it, and an entry answered clears what it stands for. */
nfs::u32 frontend::connect::protocolListAnswer(App* app, u32 answer, u32 closes)
{
    Arena arena(app);
    arena.setByte(closes, 0);
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
        flush(arena);
        return 0;
    }
    if (answer != fe::kDialogEnter)
        return 0;
    const std::uint32_t focus = fe::dialogFocus(arena);
    if (focus == 0)
    {
        switch (arena.dword(kListMode))
        {
        case 0:
            if (arena.byte(kDevFlags) & kSkipNetwork)
            {
                arena.setByte(closes, 1);
                gameSettings(arena).raceType = 3;
                return kMenuGoOn;
            }
            if (createSession(app, fe::dialogEditText(arena), 1) != 0)
            {
                arena.setByte(closes, 1);
                return kMenuGoOn;
            }
            break;
        case 1:
            if (createSession(app, kGameName.address, 2) != 0)
            {
                arena.setByte(closes, 1);
                return kMenuGoOn;
            }
            break;
        case 2:
            gameSettings(arena).playMode = 2;
            arena.setWord(kNetworkHost, 1);
            if (startConnection(app, gameSettings(arena).chosenModem) != 0)
            {
                endMessage(arena);
                redrawMenu(arena);
                arena.setByte(closes, 1);
                return kMenuGoOn;
            }
            gameSettings(arena).playMode = 0;
            break;
        default:
            break;
        }
        flush(arena);
        return 0;
    }
    if (focus == 1)
    {
        arena.setByte(closes, 1);
        flush(arena);
        return 0;
    }
    switch (port::dialogs::listFocusOf(app))
    {
    case 0:
        arena.setDword(kNetworkKind, 0);
        break;
    case 1:
        arena.setDword(kKindTick, 0);
        break;
    case 3:
        arena.setDword(kOwnOnlyTick, 0);
        break;
    case 4:
        gameSettings(arena).networkGame = 0;
        break;
    default:
        break;
    }
    arena.setByte(closes, 0);
    flush(arena);
    return 0;
}

/* ---------------------------------------------------------------------------
 * connect: the serial cable and the modem
 * ------------------------------------------------------------------------- */

/* 0x43f550: "Modem: <its name>", in a buffer of its own, within 30 characters. */
nfs::u32 frontend::connect::modemLabel(App* app)
{
    constexpr nfs::u32 kLabel = 0x5f401c;
    constexpr std::uint32_t kLabelSize = 0x1e, kModemWord = 0x13;
    constexpr nfs::u32 kModemNameSize = 30;
    Arena arena(app);
    arena.copyString(kLabel, fe::text(arena, kModemWord));
    arena.copyString(kLabel + arena.length(kLabel), kColonSpace.address);
    const nfs::u32 name = kModemNames + gameSettings(arena).chosenModem * kModemNameSize;
    if (name != 0)
    {
        crt::strncat(arena.app(), kLabel, name, kLabelSize - arena.length(kLabel) - 1);
    }
    arena.setByte(kLabel + kLabelSize - 1, 0);
    return kLabel;
}

/* 0x43f610: "COM port: <n>", in a buffer of its own. */
nfs::u32 frontend::connect::comPortLabel(App* app)
{
    constexpr nfs::u32 kLabel = 0x5f403a;
    constexpr std::uint32_t kPortWord = 0x14;
    Arena arena(app);
    const nfs::u32 port = gameSettings(arena).comPort + 1;
    const nfs::u32 word = fe::text(arena, kPortWord);
    crt::sprintf(arena.app(), kLabel, kComPortFormat.address, arena::Words{word, port});
    return kLabel;
}

/* 0x43f960: the serial question's answer: connect, or the next COM port. */
nfs::u32 frontend::connect::serialAnswer(App* app, u32 answer, u32 closes)
{
    Arena arena(app);
    nfs::u32 result = 0;
    arena.setByte(closes, 0);
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
        flush(arena);
        return 0;
    }
    if (answer != fe::kDialogEnter)
        return 0;
    const std::uint32_t focus = fe::dialogFocus(arena);
    if (focus == 0)
    {
        gameSettings(arena).playMode = 3;
        if (startConnection(app, 0) != 0)
        {
            endMessage(arena);
            redrawMenu(arena);
            result = kMenuGoOn;
            arena.setByte(closes, 1);
        }
    }
    else if (focus == 1)
    {
        const std::int32_t next = std::int32_t(gameSettings(arena).comPort + 1) % kComPorts;
        gameSettings(arena).comPort = nfs::u32(next);
        comPortLabel(app);
    }
    else if (focus == 2)
    {
        arena.setByte(closes, 1);
    }
    flush(arena);
    return result;
}

/* 0x43fa00: the phone number typed: dialled. */
nfs::u32 frontend::connect::phoneAnswer(App* app, u32 answer, u32 closes)
{
    Arena arena(app);
    arena.setByte(closes, 0);
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
        flush(arena);
        return 0;
    }
    if (answer != fe::kDialogEnter)
        return 0;
    const std::uint32_t focus = fe::dialogFocus(arena);
    nfs::u32 result = 0;
    if (focus == 0)
    {
        arena.copyString(SETTINGS_ADDRESS(phoneNumber), fe::dialogEditText(arena));
        if (arena.length(SETTINGS_ADDRESS(phoneNumber)) == 0)
        {
            arena.setByte(closes, 0);
            return 0;
        }
        arena.setByte(closes, 1);
        arena.setWord(kNetworkHost, 0);
        gameSettings(arena).playMode = 2;
        if (startConnection(app, gameSettings(arena).chosenModem) != 0)
        {
            endMessage(arena);
            redrawMenu(arena);
            result = kMenuGoOn;
        }
    }
    else if (focus == 1)
    {
        arena.setByte(closes, 1);
    }
    flush(arena);
    return result;
}

/* 0x43faf0: the modem question's answer: dial (a line to type the number in),
 * wait for a call (the list), or with more than one modem the next of them. */
nfs::u32 frontend::connect::modemAnswer(App* app, u32 answer, u32 closes)
{
    constexpr nfs::u32 kModemButton = 0x5f3de0;
    Arena arena(app);
    arena.setByte(closes, 0);
    if (answer == fe::kDialogEscape)
    {
        arena.setByte(closes, 1);
        flush(arena);
        return 0;
    }
    if (answer != fe::kDialogEnter)
        return 0;
    std::uint32_t focus = fe::dialogFocus(arena);
    const std::int32_t modems = std::int32_t(arena.dword(kModemCount));
    if (modems > 1)
    {
        // The first button is the modem's name: the next modem.
        if (focus == 0)
        {
            arena.setByte(closes, 0);
            const std::int32_t next = std::int32_t(gameSettings(arena).chosenModem + 1) % modems;
            gameSettings(arena).chosenModem = nfs::u32(next);
            arena.setDword(kModemButton, modemLabel(app));
            return 0;
        }
        --focus;
    }
    if (focus == 0)
    {
        constexpr nfs::u32 kLines = 0x5f4050, kButtons = 0x5f4058;
        arena.setByte(closes, 0);
        putText(arena, kLines, 0x12);
        putText(arena, kLines + 4, 0xf);
        putText(arena, kButtons, 0xf9);
        putText(arena, kButtons + 4, 0xc6);
        fe::openDialog(arena, { 2, kLines, 2, kButtons, 0, SETTINGS_ADDRESS(phoneNumber), 0x1d, 2,
                                u32(menu::id::phoneAnswered) });
    }
    else if (focus == 1)
    {
        openProtocolList(app, 2);
        arena.setByte(closes, 0);
    }
    else if (focus == 2)
    {
        arena.setByte(closes, 1);
    }
    return 0;
}

/* 0x43ff50: the modem button: the question, the modem's name its first button
 * when there is more than one. */
nfs::u32 frontend::connect::modemClicked(App* app)
{
    constexpr nfs::u32 kLine = 0x5f4094, kButtons = 0x5f3de0;
    Arena arena(app);
    if (std::int32_t(gameSettings(arena).chosenModem) >= std::int32_t(arena.dword(kModemCount)))
        gameSettings(arena).chosenModem = 0;
    putText(arena, kLine, 0x12);
    nfs::u32 at = kButtons;
    if (std::int32_t(arena.dword(kModemCount)) > 1)
    {
        arena.setDword(at, modemLabel(app));
        at += 4;
    }
    putText(arena, at, 0x19);
    putText(arena, at + 4, 0x1a);
    putText(arena, at + 8, 0xc6);
    fe::openQuestion(arena, { 1, kLine, (at - kButtons) / 4 + 3, kButtons, 0, 0, 1, u32(menu::id::modemAnswered) });
    return 0;
}

/* 0x43fee0: the serial button: its question. */
nfs::u32 frontend::connect::serialClicked(App* app)
{
    constexpr nfs::u32 kLine = 0x5f4084, kButtons = 0x5f4088;
    Arena arena(app);
    putText(arena, kLine, 0x11);
    putText(arena, kButtons, 0x18);
    arena.setDword(kButtons + 4, comPortLabel(app));
    putText(arena, kButtons + 8, 0xc6);
    fe::openQuestion(arena, { 1, kLine, 3, kButtons, 0, 0, 1, u32(menu::id::serialAnswered) });
    return 0;
}

/* ---------------------------------------------------------------------------
 * connect: RaceNet and TCP/IP's buttons
 * ------------------------------------------------------------------------- */

/* 0x43fc20: the message that dial-up networking is missing, answered. */
nfs::u32 frontend::connect::raceNetMissingAnswer(App* app, u32 answer, u32 closes)
{
    Arena arena(app);
    if (answer != fe::kDialogEnter && answer != fe::kDialogEscape)
        return 0;
    fe::dialogFocus(arena);
    if (closes != 0)
        arena.setByte(closes, 1);
    return fe::kDialogHandled;
}

/* 0x43fc50: RaceNet's question answered: dial, or not. */
nfs::u32 frontend::connect::raceNetAnswer(App* app, u32 answer, u32 closes)
{
    Arena arena(app);
    if (answer == fe::kDialogEnter)
    {
        const std::uint32_t focus = fe::dialogFocus(arena);
        if (focus == 0)
        {
            arena.setDword(kRaceNetDial, 3);
            return kMenuRaceNetDial;
        }
        if (closes != 0)
            arena.setByte(closes, focus == 1 ? 1 : 0);
        return fe::kDialogHandled;
    }
    if (answer == fe::kDialogEscape)
    {
        if (closes != 0)
            arena.setByte(closes, 1);
        return fe::kDialogHandled;
    }
    return 0;
}

/* 0x43fd10: RaceNet's button: a question, or a message that dial-up networking
 * is missing. */
nfs::u32 frontend::connect::raceNetClicked(App* app)
{
    constexpr nfs::u32 kLines = 0x5f4064, kButtons = 0x5f406c;
    Arena arena(app);
    if (frontend::netsession::rasAvailable(app) != 0 || frontend::netsession::rasPhoneBook(app, 0) != 0)
    {
        putText(arena, kLines, 0x1f3);
        putText(arena, kLines + 4, 0x1f4);
        putText(arena, kButtons, 0xc4);
        putText(arena, kButtons + 4, 0xc5);
        fe::openQuestion(arena, { 2, kLines, 2, kButtons, 0, 0, 0, u32(menu::id::raceNetAnswered) });
    }
    else
    {
        putText(arena, kLines, 0x1c2);
        putText(arena, kButtons, 0xf9);
        fe::openQuestion(arena, { 1, kLines, 1, kButtons, 0, 0, 0, u32(menu::id::raceNetMissingAnswered) });
    }
    return 0;
}

/* 0x43fe50: TCP/IP's button: joining only, by an address at once; else a question. */
nfs::u32 frontend::connect::tcpClicked(App* app)
{
    Arena arena(app);
    if (gameSettings(arena).installIsRemote != 0)
    {
        if (useTcp(app, SETTINGS_ADDRESS(players[0].name)) != 0)
            openAddressDialog(app);
        return 0;
    }
    constexpr nfs::u32 kLine = 0x5f4074, kButtons = 0x5f4078;
    putText(arena, kLine, 0x10);
    putText(arena, kButtons, 0x15);
    putText(arena, kButtons + 4, 0x17);
    putText(arena, kButtons + 8, 0xc6);
    fe::openQuestion(arena, { 1, kLine, 3, kButtons, 0, 0, 1, u32(menu::id::tcpAnswered) });
    return 0;
}

/* ---------------------------------------------------------------------------
 * connect itself
 * ------------------------------------------------------------------------- */

/* 0x4405c0: connect as it opens: what this machine cannot do greyed out, the
 * buttons' handlers.  The port's own: RaceNet hidden with IPX and TCP/IP moved up
 * into its place, the modem and serial hidden (the port's hidden connections change),
 * none of the three with a handler -- the game gives them 0x43fd10, 0x43ff50
 * and 0x43fee0. */
nfs::u32 frontend::connect::connectEnter(App* app, u32 menu)
{
    constexpr nfs::u32 kConnectionRaceNet = 3, kConnectionIpx = 1, kConnectionTcp = 2;
    Arena arena(app);
    arena.setWord(kConnectWord, 0);
    gameSettings(arena).networkLobby = 0;
    gameSettings(arena).raceType = 0;

    Item raceNet = itemByCodelink(arena, menu, kRaceNet);
    if (connectionAvailable(app, kConnectionRaceNet) == 0 && raceNet)
        raceNet.setDisabled(true);
    if (arena.word(kRaceNetUnwanted) != 0 && raceNet)
    {
        nfs3hp::menu::Item& item = port::record<nfs3hp::menu::Item>(app, raceNet.address());
        item.setStateWord(std::uint16_t(item.stateWord() | nfs3hp::menu::kGreyedAndHiddenWord));
    }
    if (connectionAvailable(app, kConnectionIpx) == 0)
        greyIfThere(arena, menu, kIpx);
    if (connectionAvailable(app, kConnectionTcp) == 0)
        greyIfThere(arena, menu, kTcp);
    listModems(app, kModemCount);
    if (arena.dword(kModemCount) == 0)
        greyIfThere(arena, menu, kModem);
    if (gameSettings(arena).installIsRemote != 0)
    {
        greyIfThere(arena, menu, kRaceNet);
        greyIfThere(arena, menu, kModem);
        greyIfThere(arena, menu, kSerial);
    }

    if (Item hidden = itemByCodelink(arena, menu, kRaceNet))
    {
        hidden.setHidden(true);
        const nfs::u32 ipx = itemByCodelink(arena, menu, kIpx).address();
        const nfs::u32 tcp = itemByCodelink(arena, menu, kTcp).address();
        const std::int16_t raceNetRow = port::record<nfs3hp::menu::Item>(app, hidden.address()).y;
        if (ipx != 0 && tcp != 0)
        {
            nfs3hp::menu::Item& ipxItem = port::record<nfs3hp::menu::Item>(app, ipx);
            if (ipxItem.y != raceNetRow)
            {
                port::record<nfs3hp::menu::Item>(app, tcp).y = ipxItem.y;
                ipxItem.y = raceNetRow;
            }
        }
    }
    if (Item tcp = itemByCodelink(arena, menu, kTcp))
        tcp.setOnClick(menu::id::tcpClicked);
    if (Item modem = itemByCodelink(arena, menu, kModem))
        modem.setHidden(true);
    if (Item serial = itemByCodelink(arena, menu, kSerial))
        serial.setHidden(true);
    return 0;
}

/* 0x440730: connect as it closes: the network's mode from the button chosen. */
nfs::u32 frontend::connect::connectExit(App* app, u32 menu)
{
    constexpr nfs::u32 kButton = 5;
    Arena arena(app);
    const nfs3hp::menu::Screen& screen = port::record<nfs3hp::menu::Screen>(app, menu);
    const std::int32_t index = std::int32_t(screen.firstItem) + screen.selected;
    const nfs3hp::menu::Item& chosen =
        port::record<nfs3hp::menu::Item>(app, nfs3hp::menu::kItems + nfs::u32(index) * nfs3hp::menu::kItemSize);
    gameSettings(arena).playMode = 0;
    const nfs::u32 codelink = chosen.codelink;
    if (chosen.type != kButton || codelink == 0)
        return 0;
    // 0x4429c0: whether one of the codelink's names, apart by spaces, is `name`.
    const auto is = [&](const ArenaString& name) {
        return port::menus::host::codelinkNames(app, arena::text(app, codelink), name.text);
    };
    if (is(kModem))
        gameSettings(arena).playMode = 2;
    if (is(kSerial))
        gameSettings(arena).playMode = 3;
    if (is(kIpx))
        gameSettings(arena).playMode = 4;
    if (is(kTcp))
        gameSettings(arena).playMode = 4;
    if (is(kRaceNet))
        gameSettings(arena).playMode = 4;
    return 0;
}

/* ---------------------------------------------------------------------------
 * ipx
 * ------------------------------------------------------------------------- */

/* 0x440040: "create game": a line to type the player's name in. */
nfs::u32 frontend::connect::createGameClicked(App* app)
{
    constexpr nfs::u32 kLine = 0x5f409c, kButtons = 0x5f40a8;
    Arena arena(app);
    putText(arena, kLine, 0xe);
    putText(arena, kButtons, 0xf9);
    putText(arena, kButtons + 4, 0xc6);
    fe::openDialog(arena, { 1, kLine, 2, kButtons, 0, SETTINGS_ADDRESS(players[0].name), 0xa, 1,
                            u32(menu::id::gameNameAnswered) });
    return 0;
}

/* 0x440810: ipx on every pass: the games looked for again when it is time and
 * no dialog is up. */
nfs::u32 frontend::connect::ipxFrame(App* app, u32 menu)
{
    Arena arena(app);
    const nfs::u32 now = arena.dword(kTicks);
    if (std::int32_t(now) > std::int32_t(arena.dword(kNextRefresh))
        && port::dialogs::dialogShownOf(app) == 0)
    {
        arena.setDword(kNextRefresh, now + kRefreshEvery);
        if (const nfs::u32 list = arena.dword(kSelectList))
            refreshGames(app, list);
    }
    if (Item join = itemByCodelink(arena, menu, kJoinGame))
        showJoinable(arena, join);
    return 0;
}

/* 0x440890: ipx as it opens: the name's edit box, the buttons' handlers, and
 * the refresh due at once. */
nfs::u32 frontend::connect::ipxEnter(App* app, u32 menu)
{
    constexpr nfs::u32 kNameLength = 0xb;
    Arena arena(app);
    if (const nfs::u32 name = itemByCodelink(arena, menu, kGameName).address())
        setEditField(app, name, SETTINGS_ADDRESS(ipxGameName), 0, kNameLength);
    if (Item create = itemByCodelink(arena, menu, kCreateGame))
        create.setOnClick(menu::id::createGameClicked);
    if (Item join = itemByCodelink(arena, menu, kJoinGame))
    {
        join.setOnClick(menu::id::joinListedGame);
        showJoinable(arena, join);
    }
    if (Item refresh = itemByCodelink(arena, menu, kRefreshList))
    {
        refresh.setOnClick(menu::id::refreshClicked);
        arena.setDword(kNextRefresh, 0);
    }
    if (Item back = itemByCodelink(arena, menu, kEscape))
        back.setOnClick(menu::id::multiBackClicked);
    if (gameSettings(arena).installIsRemote != 0)
        greyIfThere(arena, menu, kCreateGame);
    return 0;
}

/* ---------------------------------------------------------------------------
 * What the menus call of the network's session: the connections there are, the
 * games on them, a game created or joined, a modem or a cable started
 * ------------------------------------------------------------------------- */

namespace
{

// The kinds of connection the machine has: at most 7 of these.
constexpr nfs::u32 kConnections = 0x55e724;
constexpr nfs::u32 kConnectionSize = 44;
constexpr nfs::u32 kConnectionNameEnd = 0xe;      // byte: 14 characters at most
constexpr nfs::u32 kConnectionKind = 0x10;        // 1 IPX, 2 TCP/IP, 3 RaceNet
constexpr nfs::u32 kConnectionListed = 0x14;      // nonzero: the comm library told of it (0x49f200)
constexpr nfs::u32 kConnectionGuid = 0x18;        // 16 bytes
constexpr nfs::u32 kConnectionCount = 0x55e718;
constexpr std::int32_t kMostConnections = 7;
constexpr nfs::u32 kCurrentConnection = 0x55e71c; // the kind open, or 0
constexpr nfs::u32 kGatherFound = 0x55e720;
constexpr nfs::u32 kConnectionsLock = 0x55e864;
constexpr nfs::u32 kGatherGuid = 0x55e878;
constexpr nfs::u32 kComm = 0x7a0390;              // the comm library's object
constexpr nfs::u32 kProtocolGuid = 0x55e868;
constexpr std::uint32_t kKindIpx = 1, kKindTcp = 2;
constexpr std::uint32_t kGameBaud = 0x2580, kGameBlocks = 0x64, kGameSlots = 8;
constexpr ArenaString kTcpName{ 0x53c6d0, "TCP" };
constexpr ArenaString kIpxName{ 0x53c6d4, "IPX" };
constexpr ArenaString kGatherName{ 0x53c6d8, "TCP gather" };
constexpr ArenaString kDirectPlay{ 0x53c6e4, "DirectPlay" };
constexpr ArenaString kDirectPlayIpx{ 0x53c6f0, "DirectPlay IPX" };
constexpr ArenaString kDirectPlayTcp{ 0x53c700, "DirectPlay TCP" };
constexpr ArenaString kPeerNameFormat{ 0x53c710, "P %d" };

// The games found: a count and the list, 64 bytes each -- the name, four words
// from a byte each of the session's, the address.
constexpr nfs::u32 kSessionCount = 0x55e858;      // int16; kGameList points here
constexpr nfs::u32 kSessionList = 0x55e85c;
constexpr nfs::u32 kSessionStore = 0x79fce0;
constexpr std::int16_t kMostSessions = 0x14;
constexpr nfs::u32 kSessionWords = 0x1c;
constexpr nfs::u32 kSessionAddress = 0x2c;
constexpr nfs::u32 kPeerAddressSize = 0x14;

// A new game's state.
constexpr nfs::u32 kConnectionState = 0x7a22e0;   // 1 a modem, 2 a cable, 3 a network game under way
constexpr nfs::u32 kSessionSetUp = 0x7a2214;      // byte
constexpr nfs::u32 kHostName = 0x7a2215;
constexpr nfs::u32 kSessionPlayers = 0x7a2276;    // int16
constexpr nfs::u32 kMachineNumber = 0x7a2278;     // int16
constexpr nfs::u32 kMachineSlots = 0x7a227a;      // int16, 8 of them
constexpr nfs::u32 kRosterHere = 0x7a2296;        // int16: the host has told us who plays
constexpr nfs::u32 kHandshake = 0x7a22a2;         // int16: the other end's hello came
constexpr nfs::u32 kConnectionLost = 0x7a22dc;    // int16
constexpr nfs::u32 kConnectionLostToo = 0x7a22de; // int16
constexpr nfs::u32 kHostsKind = 0x7a228c;         // what the host has for kNetworkKind
constexpr nfs::u32 kCommName = 0x7a043c;
constexpr nfs::u32 kCommBlocks = 0x7a046c;
constexpr nfs::u32 kCommJoined = 0x7a0434;
constexpr nfs::u32 kEndpoint = 0x7a03ac;
constexpr nfs::u32 kConnectionRecords = 0x7a22e8; // 7, 108 bytes each
constexpr nfs::u32 kNetworkOpen = 0x55e860;
constexpr nfs::u32 kCommWaitBlocks = 0x5643f4;
constexpr nfs::u32 kQuit = 0x564819;              // byte: the game is asked to stop

// Peers waiting to be let in.
constexpr nfs::u32 kAdmissionsClosed = 0x55e710;
constexpr nfs::u32 kPeersKnown = 0x7a01e0;
constexpr nfs::u32 kQueueHead = 0x7a01e4;
constexpr nfs::u32 kQueueTail = 0x7a01e8;
constexpr nfs::u32 kQueueLength = 0x7a01ec;
constexpr nfs::u32 kQueue = 0x7a01f0;             // 6, 31 bytes each: a name of 11, an address
constexpr nfs::u32 kQueuedSize = 31, kQueuedAddress = 0xb;
constexpr std::int32_t kMostQueued = 6, kMostPeers = 7;
constexpr nfs::u32 kPeerSlots = 0x7a02e8;         // 7 pointers
constexpr nfs::u32 kPeerStore = 0x7a0304;         // 7 addresses

// What the network library is handed in place of this file's functions to call back (serviceFound,
// sessionFound, queuePeerByName, queuePeer): it calls each itself, by being handed any value but 0.
constexpr nfs::u32 kTold = 1;
// The network's lock.
constexpr nfs::u32 kNetworkLock = 0x55ecb4;

constexpr std::uint32_t kNoConnection = 0xc2;       // the message: it could not connect
constexpr nfs::u32 kTimerRate = 0x5643d8;

/* `count` bytes, as `rep movsd` and `rep movsb` copy them. */
void copyBytes(Arena& arena, nfs::u32 to, nfs::u32 from, nfs::u32 count)
{
    arena.copyDwords(to, from, count / 4);
    arena.copyBytes(to + (count & ~3u), from + (count & ~3u), count & 3);
}

nfs::u32 connectionAt(nfs::u32 index)
{
    return kConnections + index * kConnectionSize;
}

/* 0x49f6a0 (frontend::connect::enqueuePeer) of a host name: the name and the address at the
 * queue's tail; what the division leaves in eax and edx goes on to the caller. */
nfs::u32 enqueuePeerNamed(App* app, const char* name, nfs::u32 address)
{
    Arena arena(app);
    const nfs::u32 tail = arena.dword(kQueueTail);
    const nfs::u32 place = kQueue + tail * kQueuedSize;
    arena::putText(app, place, name);
    copyBytes(arena, place + kQueuedAddress, address, kPeerAddressSize);
    const std::int32_t next = std::int32_t(tail + 1);
    arena.setDword(kQueueLength, arena.dword(kQueueLength) + 1);
    arena.setDword(kQueueTail, nfs::u32(next % kMostQueued));
    return nfs::u32(next / kMostQueued);
}

/* port: the message of a TCP/IP join that reached no game, at `address` as the player typed it.  The two Network
 * Modes are on different ports, so a host in the other mode is not found either. */
void noGameAt(App* app, const char* address)
{
    constexpr nfs::u32 kLineRoom = 64, kMessageTime = 0x400;
    // The message draws its lines from here while it is up: their two addresses, then the lines.
    static const nfs::u32 s_lines = crt::malloc(app, 8 + 2 * kLineRoom);
    Arena arena(app);
    if (s_lines == 0 || *address == 0)
    {
        fe::messageBox(arena, kNoConnection);
        return;
    }
    const nfs::u32 first = s_lines + 8, second = first + kLineRoom;
    std::snprintf(&app->getMemory<char>(first), kLineRoom, "No game at %s.", address);
    std::snprintf(&app->getMemory<char>(second), kLineRoom, "Network Mode must match (yours: %s).",
                  networkModern() ? "Modern Patch" : "Original");
    arena.setDword(s_lines, first);
    arena.setDword(s_lines + 4, second);
    frontend::dialogs::openMessage(app, 2, s_lines, kMessageTime, 1, 0);
}

}  // namespace

/* 0x49e360: whether the machine has a connection of this kind, the connections
 * looked for if it does not seem to. */
nfs::u32 frontend::connect::connectionAvailable(App* app, u32 kind)
{
    Arena arena(app);
    const auto listed = [&] {
        for (std::int32_t i = 0; i < std::int32_t(arena.dword(kConnectionCount)); ++i)
            if (arena.dword(connectionAt(nfs::u32(i)) + kConnectionKind) == kind)
                return true;
        return false;
    };
    if (listed())
        return 1;
    findConnections(app);
    return listed() ? 1 : 0;
}

/* 0x49f150: the connections looked for, once: Winsock's IPX, its TCP/IP, and
 * what the comm library has. */
nfs::u32 frontend::connect::findConnections(App* app)
{
    Arena arena(app);
    nfs::u32 lock = 0;   // the lock made, when it was made
    if (arena.dword(kConnectionsLock) == 0)
    {
        lock = ea::newLock(app);
        arena.setDword(kConnectionsLock, lock);
    }
    if (arena.dword(kConnectionCount) == 0)
    {
        arena.setDword(kNetworkKind, 1);
        frontend::netlibrary::ipxOpenWinsock(app, kIpxName.address);
        if (frontend::netlibrary::tcpOpenWinsock(app, kGatherName.address) != 0)
            arena.setDword(kGatherFound, 1);
        return enumerateServices(app, kGameBaud, kGameBlocks, kGameSlots);
    }
    return lock;
}

/* 0x49f030: the list of connections made anew, TCP/IP's gathering among them if
 * Winsock has it; none without dial-up networking's say-so. */
nfs::u32 frontend::connect::enumerateServices(App* app, u32 baud, u32 blocks, u32 slots)
{
    Arena arena(app);
    port::stream::runDueTasks(app, 0u);
    arena.setDword(kConnectionCount, 0);
    const nfs::u32 found = frontend::netsession::getServices(app, kTold, baud, blocks, slots);
    if (found == 0)
        return found;
    if (arena.dword(kGatherFound) != 0)
    {
        const nfs::u32 n = arena.dword(kConnectionCount);
        const nfs::u32 connection = connectionAt(n);
        arena.setDword(connection + kConnectionKind, kKindTcp);
        crt::strncpy(arena.app(), connection, kTcpName.address, kConnectionNameEnd + 1);
        arena.setByte(connection + kConnectionNameEnd, 0);
        copyBytes(arena, connection + kConnectionGuid, kGatherGuid, 16);
        arena.setDword(connection + kConnectionListed, 0);
        arena.setDword(kConnectionCount, n + 1);
    }
    const nfs::u32 dialUp = frontend::netsession::rasAvailable(app);
    if (dialUp == 0)
        arena.setDword(kConnectionCount, 0);
    return dialUp;
}

/* 0x49f200: one the comm library has, told by name: DirectPlay's IPX and TCP/IP
 * named as such, anything else an IPX of its name. */
nfs::u32 frontend::connect::serviceFound(App* app, u32 guid, u32 name)
{
    Arena arena(app);
    port::stream::runDueTasks(app, 0u);
    if (std::int32_t(arena.dword(kConnectionCount)) >= kMostConnections)
        return 0;
    const nfs::u32 n = arena.dword(kConnectionCount);
    const nfs::u32 connection = connectionAt(n);
    const nfs::u32 nameSize = kConnectionNameEnd + 1;
    if (crt::strstr(arena.app(), name, kDirectPlay.address) != 0)
    {
        if (crt::strstr(arena.app(), name, kIpxName.address) != 0)
        {
            crt::strncpy(arena.app(), connection, kDirectPlayIpx.address, nameSize);
        }
        else if (crt::strstr(arena.app(), name, kTcpName.address) != 0)
        {
            crt::strncpy(arena.app(), connection, kDirectPlayTcp.address, nameSize);
        }
    }
    else
    {
        arena.setDword(connection + kConnectionKind, kKindIpx);
        crt::strncpy(arena.app(), connection, name, nameSize);
    }
    arena.setByte(connection + kConnectionNameEnd, 0);
    copyBytes(arena, connection + kConnectionGuid, guid, 16);
    arena.setDword(connection + kConnectionListed, 1);
    arena.setDword(kConnectionCount, n + 1);
    return 1;
}

/* 0x49e3d0: the games on the connection of this kind, sorted by name; the
 * connection opened first if another is open, `redraw` run as a system task
 * meanwhile. */
nfs::u32 frontend::connect::listSessions(App* app, u32 lookFor, u32 player, u32 kind, bool redraw)
{
    Arena arena(app);
    // An empty text and a zero byte, whose addresses go to the service and the lister, which only read them: the
    // game's empty text for both.
    const nfs::u32 blank = kAllocName.address, none = kAllocName.address;
    arena.setWord(kSessionCount, 0);
    const nfs::u32 index = directKept<ea::sessionIndexOf, 1>(arena.app(), kind);
    const nfs::u32 current = arena.dword(kCurrentConnection);
    if (current != kind)
    {
        if (current != 0)
        {
            frontend::netsession::killService(app, kComm);
        }
        arena.setDword(kCurrentConnection, 0);
        if (frontend::netsession::initService(app, kComm, 0, kProtocolGuid, connectionAt(index) + kConnectionGuid,
                                           0, blank, player) == 0)
            return kSessionCount;
        arena.setDword(kCurrentConnection, kind);
    }
    arena.setDword(kSessionList, kSessionStore);
    if (redraw)
    {
        // The screen redrawn while the games are looked for (listingRedraw), a system task.
        port::stream::scheduleTask(app, port::stream::SystemTask::ListingRedraw, 4, 0);
    }
    // The service's own lister reads the callback, what to look for and the byte, which
    // NET_getgames hands on.
    if (frontend::netsession::getGames(app, kComm, kTold, lookFor, none) == 0)
    {
        if (redraw)
        {
            port::stream::unscheduleTask(app, port::stream::SystemTask::ListingRedraw);
        }
        return kSessionCount;
    }
    if (redraw)
    {
        port::stream::unscheduleTask(app, port::stream::SystemTask::ListingRedraw);
    }

    const std::int32_t count = std::int16_t(arena.word(kSessionCount));
    if (count <= 1)
        return kSessionCount;
    const auto game = [&](std::int32_t i) { return arena.dword(kSessionList) + nfs::u32(i) * kGameSize; };
    // A selection sort by name: the least name yet, and a game's 64 bytes swapped, the C++'s.  (strcmp's
    // sign: the first byte that differs, unsigned, as the runtime's.)
    for (std::int32_t i = 0; i < count; ++i)
    {
        std::int32_t chosen = i;
        std::string least = arena::text(app, game(i));
        for (std::int32_t j = i; j < count; ++j)
        {
            if (std::strcmp(least.c_str(), arena::text(app, game(j))) > 0)
            {
                least = arena::text(app, game(j));
                chosen = j;
            }
        }
        if (chosen != i)
        {
            std::uint8_t swap[kGameSize];
            for (nfs::u32 b = 0; b < kGameSize; ++b)
                swap[b] = arena.byte(game(i) + b);
            copyBytes(arena, game(i), game(chosen), kGameSize);
            for (nfs::u32 b = 0; b < kGameSize; ++b)
                arena.setByte(game(chosen) + b, swap[b]);
        }
    }
    return kSessionCount;
}

/* 0x49f380: a game found, told by the comm library: put on the list, unless the
 * list is full or has it. */
nfs::u32 frontend::connect::sessionFound(App* app, u32 comm, u32 session, u32 address)
{
    Arena arena(app);
    if (std::int16_t(arena.word(kSessionCount)) >= kMostSessions)
        return 0;
    const std::int32_t count = std::int16_t(arena.word(kSessionCount));
    const nfs::u32 list = arena.dword(kSessionList);
    for (std::int32_t i = 0; i < count; ++i)
    {
        const nfs::u32 there = list + nfs::u32(i) * kGameSize + kSessionAddress;
        if (ea::netPlayerChecked(app, comm, address, there) != 0)
        {
            return 1;
        }
    }
    const nfs::u32 game = list + nfs::u32(count) * kGameSize;
    // The name is what the answering machine sent, maybe with no end: no more than its field takes.
    crt::strncpy(arena.app(), game, session, kSessionWords - 1);
    arena.setByte(game + kSessionWords - 1, 0);
    for (nfs::u32 i = 0; i < 4; ++i)
        arena.setDword(game + kSessionWords + 4 * i, arena.byte(session + i + 0x20));
    copyBytes(arena, game + kSessionAddress, address, kPeerAddressSize);
    const std::uint16_t was = arena.word(kSessionCount);
    arena.setWord(kSessionCount, std::uint16_t(was + 1));
    return 1;
}

/* 0x49e5f0: a game created on the connection of this kind, under `name`, and the
 * network's state made anew for it; on a connection of Winsock's own, on the port
 * the launcher says (the port's network port change). */
nfs::u32 frontend::connect::createSession(App* app, u32 name, u32 kind)
{
    Arena arena(app);
    // The service's open copies a text as the game's name and the maker reads a byte, neither written: the game's
    // empty text for both.
    const nfs::u32 local = kAllocName.address, none = kAllocName.address;
    const nfs::u32 index = directKept<ea::sessionIndexOf, 1>(arena.app(), kind);
    clearPeerSlots(app);
    directKept<ea::networkReset, 1>(arena.app(), 1);
    arena.setDword(kConnectionState, 3);
    arena.setWord(kSessionPlayers, 1);
    arena.setByte(kSessionSetUp, 1);
    arena.setWord(kMachineNumber, 0);
    arena.setWord(kMachineSlots, 0);
    arena.copyString(kHostName, name);
    for (nfs::u32 i = 1; i < 8; ++i)
        arena.setWord(kMachineSlots + 2 * i, 0xffff);
    clearQueue(app, 0);
    arena.copyString(kCommName, name);
    arena.setDword(kCommBlocks, arena.dword(kNetworkKind) == 0 ? 2 : 8);
    if (arena.dword(kCurrentConnection) != 0)
    {
        frontend::netsession::killService(app, kComm);
    }
    arena.setDword(kCurrentConnection, 0);
    const nfs::u32 connection = connectionAt(index);
    const bool listed = arena.dword(connection + kConnectionListed) != 0;
    const nfs::u32 port = listed ? 0 : networkPort();
    const nfs::u32 onPeer = listed ? 0 : kTold;
    if (frontend::netsession::initService(app, kComm, onPeer, kProtocolGuid, connection + kConnectionGuid,
                                       port, local, name) == 0)
    {
        fe::messageBox(arena, kNoConnection);
        directKept<ea::networkReset, 1>(arena.app(), 0);
        return 0;
    }
    arena.setDword(kCurrentConnection, kind);
    frontend::netsession::sessionReset(app);
    raceload::messagesOpened(app);
    if (arena.dword(connection + kConnectionListed) != 0)
    {
        arena.setDword(kCommWaitBlocks, 0x10);
        // The service's own maker reads the name, the byte and the handler, which NET_newgame hands
        // on.
        const nfs::u32 created =
            frontend::netsession::newGame(app, kComm, kCommName, none, kTold);
        arena.setDword(kCommWaitBlocks, 0);
        if (created == 0)
        {
            fe::messageBox(arena, kNoConnection);
            ea::connectionsRestored(arena.app());
            raceload::closeAllMessages(app);
            frontend::glue::freeNetworkLocks(app);
            directKept<ea::networkReset, 1>(arena.app(), 0);
            return 0;
        }
    }
    arena.setDword(kNetworkOpen, 1);
    return 1;
}

/* 0x49e800: the game at `endpoint` joined: the comm library told, and the wait
 * until the host has said who plays and that the versions agree. */
nfs::u32 frontend::connect::joinSession(App* app, u32 endpoint)
{
    constexpr std::uint16_t kNotYetANumber = 0xfffe;
    Arena arena(app);
    // A zero byte, whose address goes to the joiner, which only reads it: the game's empty text.
    const nfs::u32 none = kAllocName.address;
    const nfs::u32 index = directKept<ea::sessionIndexOf, 1>(arena.app(), arena.dword(kCurrentConnection));
    directKept<ea::networkReset, 1>(arena.app(), 1);
    arena.setByte(kSessionSetUp, 1);
    arena.setWord(kMachineNumber, kNotYetANumber);
    arena.setWord(kNetworkHost, 0);
    arena.setDword(kConnectionState, 3);

    const auto lost = [&] {
        fe::messageBox(arena, kNoConnection);
        arena.setWord(kConnectionLost, 1);
        ea::connectionsRestored(arena.app());
        arena.setWord(kConnectionLost, 0);
        directKept<ea::networkClosed, 0>(arena.app());
        return nfs::u32(0);
    };

    if (arena.dword(connectionAt(index) + kConnectionListed) != 0)
    {
        // The service's own joiner reads the endpoint and the byte, which NET_setgame hands on.
        if (std::int32_t(frontend::netsession::setGame(app, kComm, endpoint, none, index)) <= 0)
        {
            fe::messageBox(arena, kNoConnection);
            directKept<ea::networkReset, 1>(arena.app(), 0);
            return 0;
        }
        while (arena.dword(kCommJoined) == 0)
        {
            if (frontend::netsession::hostGone(app) != 0)
            {
                ea::networkGameEnded(app);
                directKept<ea::networkReset, 1>(arena.app(), 0);
                return 0;
            }
        }
    }
    frontend::netsession::sessionReset(app);
    const nfs::u32 record = setUpEndpoint(app, kEndpoint, 0);
    if (frontend::netsession::sendQueued(app, record, 0xd2, 7, kComm) == 0)
    {
        if (arena.dword(kCurrentConnection) == kKindTcp)
            noGameAt(app, gameSettings(arena).tcpAddress);
        else
            fe::messageBox(arena, kNoConnection);
        arena.setWord(kConnectionLost, 1);
        ea::networkGameEnded(app);
        ea::connectionsRestored(arena.app());
        arena.setWord(kConnectionLost, 0);
        frontend::glue::freeNetworkLocks(app);
        directKept<ea::networkReset, 1>(arena.app(), 0);
        return 0;
    }
    while (arena.word(kRosterHere) == 0)
    {
        if (frontend::netsession::hostGone(app) != 0 || arena.word(kConnectionLost) != 0)
            return lost();
    }
    arena.setDword(kNetworkKind, arena.dword(kHostsKind));
    raceload::messagesOpened(app);
    if (frontend::netsession::compareVersions(app, 0) == 0)
        return lost();
    return 1;
}

/* 0x49e9d0: the TCP/IP connection opened on the launcher's port, if it is not
 * open; a message if it cannot be. */
nfs::u32 frontend::connect::useTcp(App* app, u32 player)
{
    Arena arena(app);
    // An empty text, whose address goes to the service, which only reads it: the game's empty text.
    const nfs::u32 blank = kAllocName.address;
    const nfs::u32 current = arena.dword(kCurrentConnection);
    if (current == kKindTcp)
        return 1;
    if (current != 0)
    {
        frontend::netsession::killService(app, kComm);
    }
    arena.setDword(kCurrentConnection, 0);
    const nfs::u32 index = directKept<ea::sessionIndexOf, 1>(arena.app(), kKindTcp);
    if (frontend::netsession::initService(app, kComm, 0, kProtocolGuid, connectionAt(index) + kConnectionGuid,
                                       networkPort(), blank, player) == 0)
    {
        fe::messageBox(arena, kNoConnection);
        return 0;
    }
    arena.setDword(kCurrentConnection, kKindTcp);
    return 1;
}

/* 0x49ea70: a host's name made an address on the launcher's port, with TCP/IP
 * open; a message if it is no host. */
nfs::u32 frontend::connect::findAddress(App* app, u32 host, u32 address)
{
    return host::findAddress(app, host, &app->getMemory<std::uint8_t>(address));
}

/* The same into the caller's own 0x14 bytes. */
nfs::u32 frontend::connect::host::findAddress(App* app, u32 host, std::uint8_t* address)
{
    Arena arena(app);
    if (arena.dword(kCurrentConnection) != kKindTcp)
        return 0;
    if (host == 0)
        return 0;
    // The service's own lookup reads the host, the port and where the address goes, which its call
    // through the table hands on.
    if (frontend::netsession::servicePollCall(app, kComm, host, networkPort(), kEndpoint) != 0)
    {
        std::memcpy(address, &app->getMemory<std::uint8_t>(kEndpoint), kPeerAddressSize);
        return 1;
    }
    noGameAt(app, arena::text(app, host));
    return 0;
}

/* 0x49efb0: a connection's record: its three timeouts, a quarter of the timer's
 * rate, and the address it goes to. */
nfs::u32 frontend::connect::setUpEndpoint(App* app, u32 address, u32 connection)
{
    return host::setUpEndpoint(app, &app->getMemory<std::uint8_t>(address), connection);
}

/* The same with the address the caller's own 0x14 bytes. */
nfs::u32 frontend::connect::host::setUpEndpoint(App* app, const std::uint8_t* address, u32 connection)
{
    const nfs::u32 record = kConnectionRecords + nfs::u32(std::int32_t(std::int16_t(connection))) * 108;
    const std::int32_t rate = std::int32_t(app->getMemory<nfs::u32>(kTimerRate));
    const std::uint16_t timeout = std::uint16_t(rate / 4);
    app->getMemory<std::uint16_t>(record + 0x2a) = timeout;
    app->getMemory<std::uint16_t>(record + 0x2c) = timeout;
    app->getMemory<std::uint16_t>(record + 0x2e) = timeout;
    std::memcpy(&app->getMemory<std::uint8_t>(record + 0x34), address, kPeerAddressSize);
    if (app->getMemory<nfs::u32>(kNetworkKind) == 2)
        app->getMemory<nfs::u32>(record + 0x24) = 1;
    return record;
}

/* 0x49f470: a peer with a name of its own, in the queue to be let in. */
nfs::u32 frontend::connect::queuePeerByName(App* app, u32 peer)
{
    Arena arena(app);
    if (arena.dword(kAdmissionsClosed) != 0)
        return 0;
    const std::int32_t known = std::int32_t(arena.dword(kPeersKnown));
    if (known >= kMostPeers)
        return 0;
    arena.setDword(kPeersKnown, nfs::u32(known) + 1);
    enqueuePeer(app, peer + 0x48, peer);
    return 1;
}

/* 0x49f4b0: a peer at an address, in the queue under a name made up, "P 2",
 * unless it is known already. */
nfs::u32 frontend::connect::queuePeer(App* app, u32 address)
{
    Arena arena(app);
    if (arena.dword(kAdmissionsClosed) != 0 || std::int32_t(arena.dword(kPeersKnown)) >= kMostPeers)
        return 0;
    if (rememberPeer(app, address) == 0)
        return 1;
    const nfs::u32 known = arena.dword(kPeersKnown) + 1;
    arena.setDword(kPeersKnown, known);
    const std::string name = crt::host::format(app, kPeerNameFormat.address, arena::Words{known});
    enqueuePeerNamed(app, name.c_str(), address);
    return 1;
}

/* 0x49f5c0: a peer's address kept, in the first of seven free; 0 if it is there
 * or none is free. */
nfs::u32 frontend::connect::rememberPeer(App* app, u32 address)
{
    Arena arena(app);
    for (nfs::u32 i = 0; i < nfs::u32(kMostPeers); ++i)
    {
        const nfs::u32 there = arena.dword(kPeerSlots + 4 * i);
        if (there != 0 && ea::netPlayerChecked(app, kComm, address, there) != 0)
            return 0;
    }
    for (nfs::u32 i = 0; i < nfs::u32(kMostPeers); ++i)
    {
        if (arena.dword(kPeerSlots + 4 * i) == 0)
        {
            const nfs::u32 slot = kPeerStore + i * kPeerAddressSize;
            arena.setDword(kPeerSlots + 4 * i, slot);
            copyBytes(arena, slot, address, kPeerAddressSize);
            return 1;
        }
    }
    return 0;
}

/* 0x49f6a0: a peer's name and address, at the queue's tail; what the division
 * leaves in eax and edx goes on to the caller. */
nfs::u32 frontend::connect::enqueuePeer(App* app, u32 name, u32 address)
{
    return host::enqueuePeer(app, name, &app->getMemory<nfs::u8>(address));
}

/* The same with the address the caller's own 0x14 bytes. */
nfs::u32 frontend::connect::host::enqueuePeer(App* app, u32 name, const nfs::u8* address)
{
    Arena arena(app);
    const nfs::u32 tail = arena.dword(kQueueTail);
    const nfs::u32 place = kQueue + tail * kQueuedSize;
    // The name is what the peer sent, maybe with no end: no more than there is room for before the address.
    crt::strncpy(arena.app(), place, name, kQueuedAddress - 1);
    arena.setByte(place + kQueuedAddress - 1, 0);
    std::memcpy(&app->getMemory<nfs::u8>(place + kQueuedAddress), address, kPeerAddressSize);
    const std::int32_t next = std::int32_t(tail + 1);
    arena.setDword(kQueueLength, arena.dword(kQueueLength) + 1);
    arena.setDword(kQueueTail, nfs::u32(next % kMostQueued));
    return nfs::u32(next / kMostQueued);
}

/* 0x4c41d0: the modems' names, at most 15, in `list`: a count and 30 bytes each. */
nfs::u32 frontend::connect::listModems(App* app, u32 list)
{
    constexpr std::int32_t kMostModems = 15;
    constexpr nfs::u32 kNameSize = 30;
    Arena arena(app);
    if (list == 0)
        return 0;
    nfs::u32 last = ea::clearBytes(arena.app(), list, 0x1c8u);
    for (;;)
    {
        const std::int32_t n = std::int32_t(arena.dword(list));
        if (n >= kMostModems)
            return last;
        const nfs::u32 name = frontend::netlibrary::modemName(app, nfs::u32(n));
        if (name == 0)
            return 0;
        arena.copyString(list + 4 + nfs::u32(n) * kNameSize, name);
        arena.setDword(list, arena.dword(list) + 1);
        // eax as the copy leaves it: the offset, its low byte the terminator.
        last = (nfs::u32(n) * kNameSize) & 0xffffff00;
    }
}

/* 0x4c4230: a modem's or a cable's link set up: its port, the phone number if it
 * dials, its timeouts from the timer's rate. */
nfs::u32 frontend::connect::setUpLink(App* app, u32 service)
{
    Arena arena(app);
    frontend::netsession::sessionReset(app);
    raceload::messagesOpened(app);
    arena.setWord(kSessionPlayers, 2);
    if (arena.dword(kConnectionState) == 1)
    {
        arena.setDword(0x7a234c, 0);
        arena.setDword(0x7a2350, 0);
        arena.setDword(0x7a2324, service);
        if (arena.word(kNetworkHost) == 0)
            arena.setDword(0x7a2350, SETTINGS_ADDRESS(phoneNumber));
    }
    else
    {
        arena.setDword(0x7a2320, gameSettings(arena).comPort);
    }
    const std::int32_t rate = std::int32_t(arena.dword(kTimerRate));
    arena.setWord(0x7a2312, std::uint16_t(rate / 16));
    const std::int32_t divided = rate / (arena.dword(kConnectionState) == 1 ? 5 : 10);
    arena.setWord(0x7a2314, std::uint16_t(divided));
    arena.setWord(0x7a2316, std::uint16_t(divided));
    arena.setDword(0x7a232c, 0);
    arena.setDword(0x7a2330, 0);
    arena.setDword(0x7a2334, 3);
    arena.setDword(0x7a2328, 9);
    return 3;
}

/* 0x4c4310: hello said to the other end, its hello awaited; on a cable the later
 * of the two, or the greater name, hosts.  0 if the two are one and the same. */
nfs::u32 frontend::connect::shakeHands(App* app)
{
    constexpr std::uint8_t kHello = 7;
    constexpr nfs::u32 kTheirTicks = 0x7d3654, kTheirName = 0x7d3658;
    constexpr nfs::u32 kOtherEndsName = 0x7a25dc;
    constexpr nfs::u32 kHelloBytes = 0x14, kNameAt = 8;
    Arena arena(app);
    // The packet: the kind, the ticks at +4, the name at +8 (the code's frame; its bytes the code does not
    // write are 0 here: statusPacket keeps them where nothing reads them), a 0 after it.
    std::uint8_t packet[kHelloBytes + 1] = {};
    const nfs::u32 ticks = arena.dword(kTicks);
    packet[0] = kHello;
    std::memcpy(packet + 4, &ticks, 4);
    std::strncpy(reinterpret_cast<char*>(packet + kNameAt), gameSettings(arena).players[0].name, kHelloBytes - kNameAt);
    const char* const myName = reinterpret_cast<const char*>(packet + kNameAt);
    ea::host::packetSent(app, 0u, packet, kHelloBytes);
    while (arena.word(kHandshake) == 0)
    {
        if (frontend::netsession::hostGone(app) != 0)
            return 0;
    }
    arena.setWord(kHandshake, 0);
    if (arena.dword(kConnectionState) == 2)
    {
        const auto weHost = [&] {
            gameSettings(arena).localPlayer = 0;
            arena.setWord(kMachineNumber, 0);
            arena.setWord(kNetworkHost, 1);
        };
        const auto theyHost = [&] {
            arena.setWord(kNetworkHost, 0);
            gameSettings(arena).localPlayer = 1;
            arena.setWord(kMachineNumber, 1);
        };
        const std::int32_t mine = std::int32_t(ticks);
        const std::int32_t theirs = std::int32_t(arena.dword(kTheirTicks));
        if (mine > theirs)
        {
            weHost();
        }
        else if (mine < theirs)
        {
            theyHost();
        }
        else
        {
            const std::int32_t order = std::strcmp(myName, arena::text(app, kTheirName));
            if (order == 0)
                return 0;
            if (order < 0)
                theyHost();
            else
                weHost();
        }
    }
    if (arena.word(kNetworkHost) != 0)
    {
        arena.copyString(kOtherEndsName, kTheirName);
        arena.copyString(kHostName, SETTINGS_ADDRESS(players[0].name));
    }
    return 1;
}

/* 0x4c3f90: a modem or the cable started, under a message: the link, the two ends
 * shaking hands, and the host saying who plays; a message if any of it fails. */
nfs::u32 frontend::connect::startConnection(App* app, u32 service)
{
    constexpr nfs::u32 kLines = 0x7d3664;
    constexpr nfs::u32 kMessageTime = 0x14d;
    Arena arena(app);
    const auto enterLock = [&] {
        fe::enterLock(arena, arena.dword(kNetworkLock));
    };
    const auto leaveLock = [&] {
        fe::leaveLock(arena, arena.dword(kNetworkLock));
    };
    const nfs::u32 mode = gameSettings(arena).playMode;
    if (mode == 2)
    {
        arena.setDword(kConnectionState, 1);
    }
    else if (mode == 3)
    {
        arena.setDword(kNetworkKind, 0);
        gameSettings(arena).networkGame = 0;
        arena.setDword(kConnectionState, 2);
    }
    putText(arena, kLines, 0xc);
    putText(arena, kLines + 4, 0xb);
    frontend::dialogs::openMessage(app, 2, kLines, kMessageTime, 1, 0);
    for (int i = 0; i < kMessageRedraws; ++i)
        redrawMenu(arena);
    setUpLink(app, service);

    nfs::u32 started = 0;
    const nfs::u32 state = arena.dword(kConnectionState);
    if (state == 1)
    {
        if (arena.word(kNetworkHost) == 0)
        {
            port::musicStopped(app);
        }
        started = frontend::netlibrary::modemOpenNetwork(app, kConnectionRecords, 0xd2, 7);
        if (arena.word(kNetworkHost) == 0)
        {
            port::musicStarted(app, 0x16,
                                                     std::int32_t(gameSettings(arena).menuMusicVolume), 0);
        }
    }
    else if (state == 2)
    {
        started = frontend::netlibrary::serialOpenNetwork(app, kConnectionRecords, 0xd2, 7);
    }
    if (started != 0)
    {
        enterLock();
        if (shakeHands(app) == 0)
        {
            arena.setWord(kConnectionLost, 1);
            arena.setWord(kConnectionLostToo, 1);
            ea::connectionsRestored(arena.app());
            leaveLock();
            started = 0;
        }
        else if (arena.word(kNetworkHost) != 0)
        {
            leaveLock();
            frontend::netsession::sendSetup(app);
        }
        else
        {
            while (arena.word(kRosterHere) == 0)
            {
                port::stream::runDueTasks(app, 0u);
                if (frontend::netsession::hostGone(app) != 0)
                {
                    started = 0;
                    arena.setWord(kConnectionLost, 1);
                    arena.setWord(kConnectionLostToo, 1);
                    ea::connectionsRestored(arena.app());
                    break;
                }
                if (arena.word(kConnectionLost) != 0)
                {
                    ea::connectionsRestored(arena.app());
                    started = 0;
                    break;
                }
            }
            arena.setDword(kNetworkKind, arena.dword(kHostsKind));
            leaveLock();
        }
    }
    if (started == 0)
    {
        while (arena.byte(kQuit) != 0)
        {
            port::stream::runDueTasks(app, 0u);
        }
        fe::messageBox(arena, kNoConnection);
        directKept<ea::networkClosed, 0>(arena.app());
    }
    return started;
}

/* 0x43dab0: a player's three words as a packet tells them, into its record of
 * 108 bytes. */
nfs::u32 frontend::connect::applyPlayerVector(App* app, u32 packet)
{
    constexpr nfs::u32 kRecordSize = 108;
    Arena arena(app);
    constexpr nfs::u32 kRecords = 16;
    const nfs::u32 player = arena.byte(packet + 1);
    if (player >= kRecords)
    {
        frontend::netsession::packetRefused(9);
        return 0;
    }
    const nfs::u32 record = kRecordSize * player;
    gameSettings(arena).entryAt(record).digital[0] = arena.dword(packet + 4);
    gameSettings(arena).entryAt(record).digital[1] = arena.dword(packet + 8);
    const nfs::u32 last = arena.dword(packet + 0xc);
    gameSettings(arena).entryAt(record).digital[2] = last;
    return last;
}

/* 0x43f1f0: the screen drawn once, while the games are looked for. */
nfs::u32 frontend::connect::listingRedraw(App* app)
{
    graphics::windowTakenAndCleared(app);
    port::loop::drawItemsOf(app,
                                                  port::loop::currentMenuOf(app));
    frontend::glue::mouseKey(app);
    port::draw2d::host::pointerDrawn(app);
    graphics::flipAndWait(app);
    return 0;
}

/* 0x4400b0: "refresh": the games looked for again. */
nfs::u32 frontend::connect::refreshClicked(App* app)
{
    Arena arena(app);
    if (const nfs::u32 list = arena.dword(kSelectList))
        refreshGames(app, list);
    return 0;
}

/* 0x451940: the keys waiting thrown away; `held` is the key now counted as held. */
nfs::u32 frontend::connect::flushKeys(App* app, u32 held)
{
    Arena arena(app);
    arena.setDword(kHeldKey, held);
    while (frontend::glue::nextKey(app) != 0)
    {
    }
    return 0;
}

/* 0x458450: an edit box's text, its length and its third argument, if the box
 * is on the screen now. */
nfs::u32 frontend::connect::setEditField(App* app, u32 field, u32 text, u32 third, u32 length)
{
    if (frontend::loop::shownNow(app, field) == 0)
        return 0;
    menu::StringFieldItem& edit = port::record<menu::StringFieldItem>(app, field);
    edit.changed = third;   // a handler's ID (none here: 0)
    edit.maxLength = std::int16_t(length);
    edit.target = text;
    return 1;
}

/* 0x49c0e0: the mouse's pointer: -1 back to the one before, -3 as it is, and any
 * other number one of 13 shapes, -2 none; its result what the division leaves. */
nfs::u32 frontend::connect::setPointer(App* app, u32 asked)
{
    constexpr nfs::u32 kPointer = 0x563d3c, kPointerBefore = 0x563d40;
    constexpr std::int32_t kShapes = 13, kBack = -1, kKeep = -3;
    Arena arena(app);
    const std::int32_t shape = std::int32_t(asked);
    if (shape == kKeep)
        return asked;
    if (shape == kBack)
    {
        arena.setDword(kPointer, arena.dword(kPointerBefore));
        return asked;
    }
    arena.setDword(kPointerBefore, arena.dword(kPointer));
    arena.setDword(kPointer, nfs::u32(shape % kShapes));
    return nfs::u32(shape / kShapes);
}

/* 0x49f520: the seven kept addresses forgotten. */
nfs::u32 frontend::connect::clearPeerSlots(App* app)
{
    Arena arena(app);
    for (nfs::u32 i = 0; i < nfs::u32(kMostPeers); ++i)
        arena.setDword(kPeerSlots + 4 * i, 0);
    return nfs::u32(kMostPeers);
}

/* 0x49f650: the queue of peers emptied. */
nfs::u32 frontend::connect::clearQueue(App* app, u32 handed)
{
    Arena arena(app);
    arena.setDword(kQueueHead, 0);
    arena.setDword(kQueueTail, 0);
    arena.setDword(kQueueLength, 0);
    arena.setDword(kPeersKnown, 0);
    return handed;
}

}
