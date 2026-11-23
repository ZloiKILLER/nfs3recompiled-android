#include "native_frontend_loop.h"
#include "native_frontend_hudedit.h"
#include "native_frontend_menulists.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_menuresults.h"
#include "native_frontend_screen.h"
#include "native_frontend_simviews.h"
#include "native_frontend.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "port.h"
#include "port_buttons.h"
#include "port_fields.h"
#include "port_obj3d.h"
#include <SDL3/SDL.h>
#include <iterator>

/* What the menu loop (port::loop, src/nfs3hp/port_loop.cpp) leaves to the
 * main menu's decompiled code: native whole, with no other code behind
 * them, a screen's items shown, whether
 * an item is, and the name of the screen shown.
 *
 * The screen shown is a pointer into the table of screens (0x559230).  An item
 * has handlers of its own, set by its widget: as the screen opens (+0x24).
 * An item can be greyed (its state's bit 0) or hidden (kHidden).
 *
 * The same screens serve a race as its pause screens (0x559234 set, their
 * own loop at 0x44bac0): no fades then, no art of their own, and only the
 * items marked for it.
 *
 * Each function is C++ on the records (menu_records.h); the handlers through
 * their IDs (menu_handlers.h). */
namespace nfs3hp
{

namespace
{

// The loop's state.
constexpr nfs::u32 kInRace = 0x559234;           // the menus are a race's pause screens
constexpr nfs::u32 kAfterRace = 0x662968;        // the menus opened on "postgame"
constexpr nfs::u32 kNetworkConnected = 0x7a22e0;

nfs::u32 itemAt(std::int32_t index)
{
    return menu::kItems + nfs::u32(index) * menu::kItemSize;
}

menu::Item& item(nfs::App* app, nfs::u32 at)
{
    return port::record<menu::Item>(app, at);
}

nfs::u32 dword(nfs::App* app, nfs::u32 at)
{
    return app->getMemory<nfs::u32>(at);
}

}

/* 0x44a660: whether an item is shown: in the pause screens, only one marked
 * for them. */
nfs::u32 frontend::loop::shownNow(App* app, u32 at)
{
    if (dword(app, kInRace) != 0 && (item(app, at).stateWord() & menu::kInRaceTooWord) == 0)
        return 0;
    return 1;
}

/* 0x44a960: every item's onShow handler (its widget template's: the registry at 0x557a84,
 * port::menus::itemInitialised; no .MNU keyword fills +0x24 and no code writes it), the screen
 * opening, through its ID, what it leaves in eax not read; an item for after a race only, or for
 * before one only, greyed out and hidden when it is not the time for it.  The network screens get
 * theirs. */
nfs::u32 frontend::loop::showItems(App* app, u32 screen)
{
    std::int16_t index = port::record<menu::Screen>(app, screen).firstItem;
    for (; item(app, itemAt(index)).type != menu::kEnd; ++index)
    {
        const nfs::u32 at = itemAt(index);
        const nfs::u32 handler = item(app, at).onShow;
        if (handler == 0)
            continue;
        menu::onShow(app, handler, at);
        menu::Item& shown = item(app, at);
        if (shown.postRaceOnly != 0 && dword(app, kAfterRace) == 0)
            shown.setStateWord(shown.stateWord() | menu::kGreyedAndHiddenWord);
        if (shown.mainOnly != 0 && dword(app, kAfterRace) != 0)
            shown.setStateWord(shown.stateWord() | menu::kGreyedAndHiddenWord);
    }
    // eax as the game's function leaves it: the end's offset in the
    // table, or what the network screens' art leaves.
    if (dword(app, kNetworkConnected) != 0)
    {
        const nfs::u32 art = frontend::screen::loadScreenArt(app);
        return art;
    }
    return nfs::u32(std::int32_t(index)) * menu::kItemSize;
}

/* 0x44ae00: the name of the screen shown, 0 for none. */
nfs::u32 frontend::loop::currentMenuName(App* app)
{
    const nfs::u32 screen = dword(app, menu::kCurrentScreen);
    return screen != 0 ? port::record<menu::Screen>(app, screen).name : 0;
}

}
