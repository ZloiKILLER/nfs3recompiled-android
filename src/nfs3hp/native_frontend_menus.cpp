#include "native_frontend_menus.h"
#include "menu_records.h"
#include "native_frontend.h"
#include "port_menus.h"

/* The item lookup the screens use: a screen's item by its codelink.
 *
 * The .MNU files that make the screens and their items, the codelink match
 * the lookup is made with, and a screen's handlers by its name are
 * rewritten whole in src/nfs3hp/port_menus.cpp (port::menus); the lookup
 * calls the match as C++ (port::menus::host::codelinkNames), on the
 * codelinks and names where they are. */
namespace nfs3hp
{

namespace
{

const menu::Item& itemAt(nfs::App* app, std::int32_t index)
{
    return port::record<menu::Item>(app, menu::kItems + nfs::u32(index) * menu::kItemSize);
}

/* 0x442a40's: the item of the screen at `screen` whose codelink names `name`, 0 when it has none: its
 * items from its first to the end of the screen, an item of type 0. */
nfs::u32 itemNamed(nfs::App* app, nfs::u32 screen, const char* name)
{
    const std::int32_t first = port::record<menu::Screen>(app, screen).firstItem;
    for (std::int32_t index = first;; ++index)
    {
        const menu::Item& item = itemAt(app, index);
        if (item.type == menu::kEnd)
            return 0;
        if (item.codelink != 0 && name != nullptr
            && port::menus::host::codelinkNames(app, &app->getMemory<char>(item.codelink), name))
            return menu::kItems + nfs::u32(index) * menu::kItemSize;
    }
}

}

/* 0x442a40: a screen's item by its codelink (the name at `name` in the game's memory), 0 when it has
 * none.  Nothing it does can stop the game. */
nfs::u32 frontend::menus::findItem(App* app, u32 menu, u32 name)
{
    return itemNamed(app, menu, name != 0 ? &app->getMemory<char>(name) : nullptr);
}

nfs::u32 frontend::menus::host::findItem(App* app, u32 menu, const char* name)
{
    return itemNamed(app, menu, name);
}

}
