#include "native_frontend.h"
#include "menu_records.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_menus.h"
#include "crt.h"
#include "port_text.h"
#include <SDL3/SDL.h>
#include <string>

/* What the decompiled screens share: arena memory, the items of a screen, the
 * menu engine's functions called as C++, and when a port function runs at
 * all.  See native_frontend.h. */
namespace nfs3hp
{
namespace fe
{

void Arena::copyString(nfs::u32 to, nfs::u32 from)
{
    char* const target = placeOf(m_app, to);
    const char* const source = placeOf(m_app, from);
    for (nfs::u32 i = 0;; ++i)
    {
        const char c = source[i];
        target[i] = c;
        if (c == 0)
            return;
    }
}

void Arena::copyDwords(nfs::u32 to, nfs::u32 from, nfs::u32 count)
{
    /* In one go where a dword at a time comes to the same: both stretches clear of the settings' block, which is kept
     * elsewhere, and the one written not begun within the one read. */
    const nfs::u32 bytes = 4 * count;
    const auto clear = [bytes](nfs::u32 at) {
        return at + bytes <= kGameSettingsAddress || at >= kGameSettingsAddress + nfs::u32(sizeof(GameSettings));
    };
    if (clear(to) && clear(from) && to - from >= bytes) [[likely]]
    {
        std::memmove(&m_app->getMemory<char>(to), &m_app->getMemory<char>(from), bytes);
        return;
    }
    for (nfs::u32 i = 0; i < count; ++i)
    {
        nfs::u32 word;
        std::memcpy(&word, placeOf(m_app, from + 4 * i), 4);
        std::memcpy(placeOf(m_app, to + 4 * i), &word, 4);
    }
}

void Arena::copyBytes(nfs::u32 to, nfs::u32 from, nfs::u32 count)
{
    for (nfs::u32 i = 0; i < count; ++i)
        *placeOf(m_app, to + i) = *placeOf(m_app, from + i);
}

std::uint32_t Arena::length(nfs::u32 string) const
{
    const char* const text = placeOf(m_app, string);
    std::uint32_t n = 0;
    while (text[n] != 0)
        ++n;
    return n;
}

bool Arena::holds(nfs::u32 address, const char* text) const
{
    for (;; ++address, ++text)
    {
        if (byte(address) != std::uint8_t(*text))
            return false;
        if (*text == 0)
            return true;
    }
}

/* The item's record (menu_records.h). */
static nfs3hp::menu::Item& record(Arena& arena, nfs::u32 address)
{
    return port::record<nfs3hp::menu::Item>(arena.app(), address);
}

void Item::setDisabled(bool disabled)
{
    nfs3hp::menu::Item& it = record(*m_guest, m_address);
    it.state = std::uint8_t(disabled ? it.state | nfs3hp::menu::kGreyed : it.state & ~nfs3hp::menu::kGreyed);
}

void Item::setHidden(bool hidden)
{
    nfs3hp::menu::Item& it = record(*m_guest, m_address);
    it.flags = std::uint8_t(hidden ? it.flags | nfs3hp::menu::kHidden : it.flags & ~nfs3hp::menu::kHidden);
}

/* 0x442a40 as C++ (frontend::menus::findItem): it calls nothing of the game's. */
Item findItem(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    return Item(arena, frontend::menus::findItem(arena.app(), menu, codelink.address));
}

/* The helpers below call their cores as C++. */
nfs::u32 text(Arena& arena, std::uint32_t id)
{
    // edx only reaches a name past the language's lines, which the menus never ask for.
    const int32_t line = port::text::host::lineText(arena.app(), std::int32_t(id), 0u);
    return nfs::u32(line);
}

std::int32_t textWidth(Arena& arena, nfs::u32 text, std::uint32_t font)
{
    const char* const string = text != 0 ? &arena.app()->getMemory<char>(text) : nullptr;
    const int32_t width = port::text::host::menuTextWidth(arena.app(), string, font);
    return std::int32_t(width);
}

void messageBox(Arena& arena, std::uint32_t textId)
{
    frontend::dialogs::messageById(arena.app(), textId);
}

void openDialog(Arena& arena, const Dialog& dialog)
{
    frontend::dialogs::openEdit(arena.app(), dialog.lineCount, dialog.lines, dialog.buttonCount,
                                dialog.buttons, dialog.focus, dialog.edit, dialog.editLength, dialog.editMode,
                                dialog.callback);
}

void openQuestion(Arena& arena, const Question& question)
{
    frontend::dialogs::openQuestion(arena.app(), question.lineCount, question.lines,
                                    question.buttonCount, question.buttons, question.buttonHelp, question.focus,
                                    question.column, question.callback);
}

nfs::u32 dialogEditText(Arena& arena)
{
    return frontend::dialogs::editText(arena.app());
}

std::uint32_t dialogFocus(Arena& arena)
{
    return frontend::dialogs::focusedButton(arena.app());
}

bool FloatMath::above(const nfs::Float& a, const nfs::Float& b)
{
    return a > b;  // c0 and c3 clear: neither below, equal nor unordered
}

bool FloatMath::below(const nfs::Float& a, const nfs::Float& b)
{
    return fp::compare(a, b) & 0x100;  // c0: below, or unordered
}

std::int32_t FloatMath::truncated(const nfs::Float& value)
{
    // 0x4dfd56, __CHP: frndint towards zero.
    const double chopped = crt::chop(m_guest.app(), double(value));
    return fp::toInteger<nfs::s32>(chopped);  // fistp
}

}
}
