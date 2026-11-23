#ifndef NATIVE_FRONTEND_H_
#define NATIVE_FRONTEND_H_

#include "game_settings.h"
#include "menu_handlers.h"
#include "native_arena.h"
#include "os_threads.h"

#include <lib/app.h>
#include <game_thread.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <utility>

/* The game's menus, decompiled screen by screen, and the menu engine under
 * them a layer at a time, each function native whole.
 *
 * These are not about speed.  They are there to be read and changed.  The menus' state stays in arena memory, where the rest of
 * the game reads it, and what the menu engine does for a screen -- finding an
 * item, a line of text, a dialog box -- is a call into the game's own function
 * at its address.  A stand-in leaves memory and registers as the game's function does: eax its result, the registers it saves as they came (see
 * Restores), the return address and any stack arguments popped.  Not the
 * flags, which no caller of a C function reads, and not the stack below the returned esp. */
namespace nfs3hp
{
namespace fe
{

/* The game's memory, for a stand-in. */
class Arena
{
public:
    explicit Arena(nfs::App* app) : m_app(app) {}

    nfs::App* app() const { return m_app; }

    std::uint8_t byte(nfs::u32 address) const { return m_app->getMemory<nfs::u8>(address); }
    std::uint16_t word(nfs::u32 address) const { return m_app->getMemory<nfs::u16>(address); }
    std::uint32_t dword(nfs::u32 address) const { return m_app->getMemory<nfs::u32>(address); }
    void setByte(nfs::u32 address, std::uint8_t value) { m_app->getMemory<nfs::u8>(address) = value; }
    void setWord(nfs::u32 address, std::uint16_t value) { m_app->getMemory<nfs::u16>(address) = value; }
    void setDword(nfs::u32 address, std::uint32_t value) { m_app->getMemory<nfs::u32>(address) = value; }
    float floatAt(nfs::u32 address) const { return m_app->getMemory<float>(address); }
    void setFloat(nfs::u32 address, float value) { m_app->getMemory<float>(address) = value; }

    /* A zero-terminated string copied within arena memory, terminator and all. */
    void copyString(nfs::u32 to, nfs::u32 from);
    /* Its length, as strlen gives it. */
    std::uint32_t length(nfs::u32 string) const;
    /* Whether the string at `address` is `text`. */
    bool holds(nfs::u32 address, const char* text) const;
    /* `count` dwords, or bytes, copied forwards one at a time, as rep movsd or rep movsb copies them
     * (an overlap above `from` repeats what it copied).  Either end may name the settings block. */
    void copyDwords(nfs::u32 to, nfs::u32 from, nfs::u32 count);
    void copyBytes(nfs::u32 to, nfs::u32 from, nfs::u32 count);

    /* The lowest address of the core's locals in the arena (fe::Locals), laid out as the game's function had
     * them, for what the core hands to the game by address. */
    nfs::u32 locals() const { return m_locals; }
    void setLocals(nfs::u32 locals) { m_locals = locals; }

private:
    nfs::App* m_app;
    nfs::u32 m_locals = 0;
};

/* A typed core's own locals in the arena (arena::Locals): `bytes` of them, laid out as the game's
 * function had them, made arena's locals() for as long as this lives.  Only for locals whose address
 * something called is handed (a buffer, a string, strtok's pointer); C++ locals otherwise. */
class Locals
{
public:
    Locals(Arena& arena, nfs::u32 bytes) : m_locals(arena.app(), bytes)
    {
        arena.setLocals(m_locals.address());
    }

private:
    arena::Locals m_locals;
};

/* The game's lock at `section` entered or left (os::locks) from a menu's code: 0, what the code
 * has in eax after it. */
inline nfs::u32 enterLock(Arena& arena, nfs::u32 section)
{
    os::locks::enter(arena.app(), section);
    return 0;
}

inline nfs::u32 leaveLock(Arena& arena, nfs::u32 section)
{
    os::locks::leave(arena.app(), section);
    return 0;
}

}  // namespace fe

inline GameSettings& gameSettings(const fe::Arena& arena)
{
    return gameSettings(arena.app());
}

namespace fe
{

/* The x87 as the game's code uses it, for a stand-in that computes in
 * floating point as the game does: each sum and product rounded as the
 * control word asks (a float's precision in a race's pause screens, see
 * nfs::FloatEnv), a comparison leaving the status word as fcom leaves it, and
 * 0x4dfd56 -- frndint towards zero -- called where it is, the value on the
 * x87's stack.  A float in arena memory comes in and goes out as fld and
 * fst move it: Float(arena.floatAt(...)), float(value). */
class FloatMath
{
public:
    explicit FloatMath(Arena& arena) : m_guest(arena) {}

    // fild
    static nfs::Float integer(std::int32_t value) { return nfs::Float(nfs::s32(value)); }
    nfs::Float load(nfs::u32 address) const { return nfs::Float(m_guest.floatAt(address)); }

    // The game's single precision, to the bit, with nothing of the x87 behind it (fp::, fpu.h).
    nfs::Float add(const nfs::Float& a, const nfs::Float& b) { return fp::add(a, b); }
    nfs::Float sub(const nfs::Float& a, const nfs::Float& b) { return fp::sub(a, b); }
    nfs::Float mul(const nfs::Float& a, const nfs::Float& b) { return fp::mul(a, b); }

    /* fcom a, b and what a jump after it reads: ja, and jb (true unordered). */
    bool above(const nfs::Float& a, const nfs::Float& b);
    bool below(const nfs::Float& a, const nfs::Float& b);

    /* 0x4dfd56 and fistp: `value` cut to an integer towards zero. */
    std::int32_t truncated(const nfs::Float& value);

private:
    Arena& m_guest;
};

/* A string of the game's own data, at the address the game keeps it: a
 * codelink, a list's name.  A stand-in hands the address to the game, which
 * compares or keeps it, so it has to be that one and not a copy. */
struct ArenaString
{
    nfs::u32 address;
    const char* text;
};

/* ---------------------------------------------------------------------------
 * The menu engine's data
 * ------------------------------------------------------------------------- */

/* A screen: 36 bytes in the table at 0x6040d0, one for each MENUS/<name>.MNU
 * loaded.  0x442b10 fills the first five fields from the handler table at
 * 0x555c48, found there by the screen's name. */
namespace menu
{
constexpr nfs::u32 kOnLoad = 0x00;      // once, after the menus are loaded (0x449990)
constexpr nfs::u32 kOnEnter = 0x08;     // as the screen opens (0x44ab40)
constexpr nfs::u32 kOnExit = 0x0c;      // as it closes (0x44aa30, 0x44b1a0)
constexpr nfs::u32 kOnFrame = 0x10;     // every pass of the menu loop (0x44b230); nonzero leaves the screen
constexpr nfs::u32 kName = 0x14;        // char*, the .MNU's name
constexpr nfs::u32 kFirstItem = 0x18;   // int16, its first item in the item table
constexpr nfs::u32 kSelected = 0x1a;    // int16, the item selected, counted from the first
constexpr nfs::u32 kSize = 0x24;
}

/* An item of a screen: 188 bytes in the table at 0x604ee0.  The fields the
 * .MNU keywords fill are in the parser's table at 0x557c10 (keyword, kind,
 * field); the screens' code sets the rest. */
namespace item
{
constexpr nfs::u32 kTable = 0x604ee0;
constexpr nfs::u32 kSize = 0xbc;
constexpr nfs::u32 kType = 0x00;        // the widget: 5 a button, 17 a cascade... (registry at 0x557aa8)
constexpr nfs::u32 kState = 0x04;       // byte; kDisabled greys the item out
constexpr nfs::u32 kFlags = 0x05;       // byte; kHidden hides it, as `hidethis` does
constexpr nfs::u32 kX = 0x06;           // int16, "x", on the 640x480 screen
constexpr nfs::u32 kY = 0x08;           // int16, "y"
constexpr nfs::u32 kHelp = 0x0c;        // char*, "help": its line of help text
constexpr nfs::u32 kCodelink = 0x10;    // char*, "codelink": the name code finds it by
constexpr nfs::u32 kText = 0x3c;        // char*, "text"
constexpr nfs::u32 kNextMenu = 0x40;    // char*, a button's "nextmenu"
constexpr nfs::u32 kListName = 0x58;    // char*, a button's "listname": the list it pops up
constexpr nfs::u32 kOnClick = 0x64;     // a button's handler, set by code
constexpr std::uint8_t kDisabled = 0x01;
constexpr std::uint8_t kHidden = 0x10;
}

/* An item, found by its codelink; null when the screen has none by that name. */
class Item
{
public:
    Item(Arena& arena, nfs::u32 address) : m_guest(&arena), m_address(address) {}

    explicit operator bool() const { return m_address != 0; }
    nfs::u32 address() const { return m_address; }

    void setDisabled(bool disabled);
    void setHidden(bool hidden);
    void setX(std::int16_t x) { m_guest->setWord(m_address + item::kX, std::uint16_t(x)); }
    void setHelp(nfs::u32 text) { m_guest->setDword(m_address + item::kHelp, text); }
    void setText(nfs::u32 text) { m_guest->setDword(m_address + item::kText, text); }
    void setListName(nfs::u32 name) { m_guest->setDword(m_address + item::kListName, name); }
    /* A button's handler: an ID (menu_handlers.h, menu::id). */
    void setOnClick(nfs::u32 handler) { m_guest->setDword(m_address + item::kOnClick, handler); }

private:
    Arena* m_guest;
    nfs::u32 m_address;
};

/* ---------------------------------------------------------------------------
 * The menu engine's functions, called where they are
 * ------------------------------------------------------------------------- */

/* 0x442a40: the screen's item by its codelink. */
Item findItem(Arena& arena, nfs::u32 menu, const ArenaString& codelink);
/* 0x4d1850: a line of the language's text, by its number. */
nfs::u32 text(Arena& arena, std::uint32_t id);
/* 0x452020: how wide a text is drawn in a font, in pixels. */
std::int32_t textWidth(Arena& arena, nfs::u32 text, std::uint32_t font);
/* 0x444be0: a message of one line and one button, over the screen. */
void messageBox(Arena& arena, std::uint32_t textId);

/* The dialog box over a screen (0x444c20): lines of text, a row of buttons,
 * and a line to type in.  While it is up the menu loop hands it the keys
 * (0x445e60); a key that answers it calls `callback` with eax the answer
 * (kDialogEnter or kDialogEscape) and edx a byte, 1, that the callback clears
 * to keep the dialog up.  What the callback returns goes on to the menu loop,
 * its kDialogHandled as 0: the key is spent.  See native_frontend_dialogs.cpp. */
struct Dialog
{
    std::uint32_t lineCount;
    nfs::u32 lines;            // char*[lineCount]
    std::uint32_t buttonCount;
    nfs::u32 buttons;          // char*[buttonCount]
    std::uint32_t focus;         // the button highlighted first
    nfs::u32 edit;             // the text typed into, copied first into the dialog's own buffer
    std::uint32_t editLength;    // the most characters
    std::uint32_t editMode;      // handed with the buffer to 0x443860; 1 for a name
    nfs::u32 callback;
};
void openDialog(Arena& arena, const Dialog& dialog);
/* 0x444c10: the dialog's own buffer, what was typed. */
nfs::u32 dialogEditText(Arena& arena);
/* 0x4446c0: which button is highlighted, 0 for the first. */
std::uint32_t dialogFocus(Arena& arena);

/* The same box without a line to type in (0x4446d0): a question and its
 * buttons.  Its keys come back the same way, through `callback`. */
struct Question
{
    std::uint32_t lineCount;
    nfs::u32 lines;            // char*[lineCount]
    std::uint32_t buttonCount;
    nfs::u32 buttons;          // char*[buttonCount]
    nfs::u32 buttonHelp;       // char*[buttonCount]: a line of help for each button (0x445ac0), or 0
    std::uint32_t focus;         // the button highlighted first
    std::uint32_t column;        // nonzero: the buttons one above the other, not in a row
    nfs::u32 callback;
};
void openQuestion(Arena& arena, const Question& question);

constexpr std::uint32_t kDialogEnter = 1;   // Enter, or a click (0x444f50)
constexpr std::uint32_t kDialogEscape = 3;  // Escape
constexpr std::uint32_t kDialogHandled = 2;

/* What a screen's handler hands the menu loop (0x44b230) besides 0, nothing. */
// Back screen by screen to the first one (0x44aec0, until the screen at 0x6040d0).
constexpr nfs::u32 kMenuBackToFirst = 4;
// The attract-mode movie has played over the screen: it closes without fading
// out (0x44aa30), and the loop goes on.
constexpr nfs::u32 kMenuMoviePlayed = 9;

/* 1 when the menu's last input came from the mouse (0x451960, from
 * 0x49c000's poll), 0 when from the keys. */
constexpr nfs::u32 kInputFromMouse = 0x664658;

}  // namespace fe

}  // namespace nfs3hp

#endif
