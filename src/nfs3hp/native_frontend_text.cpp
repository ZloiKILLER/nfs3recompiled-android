#include "native_frontend_text.h"
#include "menu_handlers.h"
#include "game_settings.h"
#include "native_frontend_menulists.h"
#include "native_arena.h"
#include "port_text.h"
#include <SDL3/SDL.h>

/* The menus' text: a display mode's or a controller's name -- names the
 * language's text (port_text.cpp) gives past its own lines -- and the checks
 * of a player's name and of a line typed in.
 *
 * Each function a typed core in frontend::text (native_frontend_text.h): its arguments as the
 * registers the game's function takes them in, what it leaves in eax back.  A core of this file
 * calls another as C++. */
namespace nfs3hp
{
namespace frontend
{

namespace
{

using arena::at;
using arena::byte;
using arena::put;
using nfs::u32;

// Display modes (0x448400): 0x114 bytes each, the name at 0x14.
constexpr u32 kDisplayModes = 0x661220;
constexpr u32 kModeBytes = 0x114;
constexpr u32 kModeName = 0x14;
// Controllers: how many there are, 0x88 bytes each from 0x6fc970, a name at 4
// unless its byte is 0; the menu's rows of them, whether shown and their
// colour.
constexpr u32 kControllerBytes = 0x88;
constexpr u32 kControllerRowShown = 0x555668;  // int16 each
constexpr u32 kControllerRowColour = 0x555688;
constexpr u32 kControllerColour = 0xff649dfd;
constexpr u32 kUnnamedControllerText = 0x54, kNoControllerText = 0x27;
constexpr u32 kNameLength = 10;  // a player's name: 1 to 10 characters

void putHalf(nfs::App* app, u32 address, nfs::u16 value)
{
    app->getMemory<nfs::u16>(address) = value;
}

/* repne scasb for the 0: the string's length. */
u32 stringLength(nfs::App* app, u32 string)
{
    u32 length = 0;
    const char* const text = placeOf(app, string);  // a player's name is in the settings
    while (text[length] != 0)
        ++length;
    return length;
}

}  // namespace

/* 0x448400: display mode eax - 0x7a8's name. */
nfs::u32 text::displayModeName(App* app, u32 mode)
{
    NFS2_USE(app);
    return (mode - 0x7a8) * kModeBytes + kDisplayModes + kModeName;
}

/* 0x43d9f0: the controller's name -- "none" past the controllers there are,
 * a line of the language's for one without a name of its own -- its row of
 * the menu shown, in its colour. */
nfs::u32 text::controllerName(App* app, u32 controller)
{
    if (nfs::s32(controller) >= nfs::s32(gameSettings(app).deviceCount))
    {
        putHalf(app, kControllerRowShown + controller * 2, 0);
        const int32_t text = port::text::lineText(app, std::int32_t(kNoControllerText), controller);
        return u32(text);
    }
    const u32 row = controller * kControllerBytes;
    u32 name;
    if (std::uint8_t(gameSettings(app).deviceAt(row).name[0]) != 0)
        name = row + SETTINGS_ADDRESS(devices[0].name);
    else
    {
        const int32_t text = port::text::lineText(app, std::int32_t(kUnnamedControllerText), controller);
        name = u32(text);
    }
    putHalf(app, kControllerRowShown + controller * 2, 1);
    put(app, kControllerRowColour + controller * 4, kControllerColour);
    return name;
}

/* 0x4721f0: whether the name will do for a player's: 1 to 10
 * characters.  0 for none. */
nfs::u32 text::nameValid(App* app, u32 name)
{
    if (name == 0)
        return 0;
    bool valid = false;
    if (stringLength(app, name) >= 1)
        valid = stringLength(app, name) <= kNameLength;
    return valid ? 1 : 0;
}

/* ---- What may be typed in a dialog's line: the checks of 0x443860's
 * modes. ---- */
namespace
{

constexpr u32 kCharacterKinds = 0x564ef0;  // the runtime's table of each byte's kind, from -1
constexpr u32 kLanguageChecks = 0x558c80;  // 0x14 bytes a language: its checks of a line, by mode
constexpr u32 kLanguageCheckBytes = 0x14;
constexpr u32 kShortName = 8;

/* The language's check of a line at `offset` of its row, through its
 * pointer; 1 when it has none.  Every language's row (seven from 0x558c7c, in the
 * game's data; nothing writes them) has the same two: 0x443520 at +0 and 0x4435e0 at +8 of
 * kLanguageChecks' -- menulists's -- IDs once the menus are loaded, called through them (menu_handlers.h). */
u32 languageCheck(nfs::App* app, u32 line, u32 offset)
{
    const u32 row = gameSettings(app).language * 5 << 2;
    const u32 check = at(app, row + kLanguageChecks + offset);
    if (check == 0)
        return 1;
    return menu::charTest(app, check, line);
}

}  // namespace

/* 0x443630: whether the character may be in a short name: a letter or
 * a digit, '_' or '-'.  1 or 0. */
nfs::u32 text::shortNameCharacter(App* app, u32 character)
{
    const nfs::u8 low = nfs::u8(character);
    const nfs::u8 next = nfs::u8(low + 1);
    if (byte(app, u32(next) + kCharacterKinds) & 0xe0)
        return 1;
    return low == '_' || low == '-' ? 1 : 0;
}

/* 0x443660: whether the text is a short name: 0 to 8 of those. */
nfs::u32 text::shortNameValid(App* app, u32 line)
{
    if (line == 0)
        return 0;
    const u32 length = stringLength(app, line);
    if (nfs::s32(length) < 0 || nfs::s32(length) > nfs::s32(kShortName))
        return 0;
    for (u32 i = 0; nfs::s32(i) < nfs::s32(length); ++i)
    {
        const u32 allowed = shortNameCharacter(app, u32(placeAt<nfs::u8>(app, line + i)));
        if (nfs::u8(allowed) == 0)
            return 0;
    }
    return 1;
}

/* 0x443700, 0x443780: whether the language takes the line as a
 * player's name (mode 1), as a file's (mode 2). */
nfs::u32 text::languageNameValid(App* app, u32 line)
{
    return languageCheck(app, line, 0);
}

nfs::u32 text::languageFileNameValid(App* app, u32 line)
{
    return languageCheck(app, line, 8);
}

/* 0x443860: whether the line will do in the mode: 0 a short name, 1
 * and 2 the language's checks; never an empty one, nor in another mode. */
nfs::u32 text::lineAllowed(App* app, u32 line, u32 mode)
{
    if (line == 0 || placeAt<nfs::u8>(app, line) == 0 || mode > 2)
        return 0;
    u32 allowed;
    if (mode == 0)
        allowed = shortNameValid(app, line);
    else if (mode == 1)
        allowed = languageNameValid(app, line);
    else
        allowed = languageFileNameValid(app, line);
    return nfs::u8(allowed);
}

}  // namespace frontend
}  // namespace nfs3hp
