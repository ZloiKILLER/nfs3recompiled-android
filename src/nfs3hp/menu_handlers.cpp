#include "menu_handlers.h"
#include "menu_handlers_run.h"

#include "native_frontend.h"
#include "native_frontend_simviews.h"
#include "native_frontend_view.h"
#include "native_load_saves.h"
#include "port_obj3d.h"
#include "port_view.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

/* The menus' handlers by ID (menu_handlers.h says what they are): the registry -- a table of
 * functions for each kind, an ID's index its place in it -- the calls through them, the exe's tables turned into IDs; and the handlers that are
 * the cores of files outside the menus' (the 3D object widget, the interior's view, the replay
 * and ghost saves), which the lead keeps.  The rest are put by menu_handlers_engine.cpp,
 * menu_handlers_widgets.cpp, menu_handlers_screens1.cpp and menu_handlers_screens2.cpp. */
namespace nfs3hp
{
namespace menu
{

namespace
{

/* A handler in the registry: the game's address it stands for (0 for one added), its name, its
 * function (of its kind's Signature, erased). */
struct Slot
{
    u32 address = 0;
    const char* name = nullptr;
    detail::Erased fn = nullptr;
};

struct Registry
{
    std::vector<Slot> slots[kKindCount];
};

const char* const kKindNames[kKindCount] = {
    "?",          "ScreenLoad", "ScreenEnter",  "ScreenExit",   "ScreenFrame", "ItemShow",   "ItemHide",
    "ItemDraw",   "ItemKey",    "ItemShown",    "ItemPass",     "ButtonClick", "RectOver",   "SelectTold",
    "SliderMoved", "ListChosen", "FieldChanged", "DialogAnswer", "SaveWrite",   "SaveExists", "CharTest",
};

/* The registry as the files put it; every ID of menu::id should have its function. */
Registry built()
{
    Registry r;
    detail::Registrar registrar(&r);
    detail::putOutside(registrar);
    detail::putEngine(registrar);
    detail::putWidgets(registrar);
    detail::putScreens1(registrar);
    detail::putScreens2(registrar);
    for (u32 kind = 1; kind < kKindCount; ++kind)
    {
        const std::vector<Slot>& slots = r.slots[kind];
        for (u32 index = 0; index < slots.size(); ++index)
        {
            if (slots[index].fn == nullptr)
                SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[MENU] %s %u: no function put", kKindNames[kind],
                                index);
        }
    }
    return r;
}

Registry& registry()
{
    static Registry r = built();
    return r;
}

/* The slot an ID names, null for none. */
Slot* slotOfId(u32 id)
{
    if (!isId(id))
        return nullptr;
    const u32 kind = u32(kindOf(id));
    if (kind == 0 || kind >= kKindCount)
        return nullptr;
    std::vector<Slot>& slots = registry().slots[kind];
    const u32 index = indexOf(id);
    return index < slots.size() ? &slots[index] : nullptr;
}

/* The slot a record's word `handler` names for a handler of `kind`: an ID of it; null for none. */
Slot* slotOf(Kind kind, u32 handler)
{
    if (!isId(handler) || kindOf(handler) != kind)
        return nullptr;
    Slot* slot = slotOfId(handler);
    return slot != nullptr && slot->fn != nullptr ? slot : nullptr;
}

/* A handler not found: said once for each kind and word. */
void reportMissing(Kind kind, u32 handler)
{
    static std::set<std::uint64_t> seen;
    if (!seen.insert(std::uint64_t(kind) << 32 | handler).second)
        return;
    SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[MENU] no handler: %s 0x%08x (%s)", kKindNames[u32(kind)],
                    handler, nameOf(handler));
}

/* The handler `handler` of kind K run on `args`: its eax. */
template <Kind K, typename... A>
u32 dispatch(App* app, u32 handler, A... args)
{
    const Slot* slot = slotOf(K, handler);
    if (slot == nullptr)
    {
        reportMissing(K, handler);
        return 0u;
    }
    const Fn<K> fn = reinterpret_cast<Fn<K>>(slot->fn);
    return fn(app, args...);
}

u32 wordAt(App* app, u32 at)
{
    return app->getMemory<u32>(at);
}

/* The exe's tables. */
constexpr u32 kScreenHandlers = 0x555c48;  // {char* name, the screen's first five words}, to a name 0
constexpr u32 kScreenHandlersRow = 24;
constexpr u32 kWidgets = 0x557a84;         // {type, char* name, item* template}, to a type 0
constexpr u32 kWidgetsRow = 12;
constexpr u32 kCharTests = 0x558c7c;       // seven languages' five tests
constexpr u32 kCharTestCount = 7 * 5;

}  // namespace

/* ---- The registry ---- */

void detail::Registrar::putErased(Kind kind, u32 id, u32 address, const char* name, Erased fn)
{
    Registry& r = *static_cast<Registry*>(m_registry);
    std::vector<Slot>& slots = r.slots[u32(kind)];
    const u32 index = indexOf(id);
    if (kindOf(id) != kind)
    {
        SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[MENU] %s: 0x%08x is not a %s", name, id, kKindNames[u32(kind)]);
        return;
    }
    if (slots.size() <= index)
        slots.resize(index + 1);
    if (slots[index].fn != nullptr)
        SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[MENU] %s: 0x%08x put twice (%s before)", name, id,
                        slots[index].name);
    slots[index] = Slot{address, name, fn};
}

u32 detail::added(Kind kind, const char* name, Erased fn)
{
    std::vector<Slot>& slots = registry().slots[u32(kind)];
    if (slots.size() > 0xffff)
    {
        SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[MENU] %s: no room for %s", kKindNames[u32(kind)], name);
        return 0;
    }
    slots.push_back(Slot{0, name, fn});
    return makeId(kind, u32(slots.size() - 1));
}

detail::Erased detail::replaced(u32 id, Erased fn)
{
    Slot* slot = slotOfId(id);
    if (slot == nullptr)
    {
        SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[MENU] 0x%08x: nothing to replace", id);
        return nullptr;
    }
    const Erased before = slot->fn;
    slot->fn = fn;
    return before;
}

detail::Erased detail::found(Kind kind, u32 handler)
{
    const Slot* slot = slotOf(kind, handler);
    return slot != nullptr ? slot->fn : nullptr;
}

const char* nameOf(u32 handler)
{
    const Slot* slot = slotOfId(handler);
    return slot != nullptr && slot->name != nullptr ? slot->name : "?";
}

/* ---- The calls ---- */

u32 onLoad(App* app, u32 handler, u32 menu)
{
    return dispatch<Kind::ScreenLoad>(app, handler, menu);
}

u32 onEnter(App* app, u32 handler, u32 menu)
{
    return dispatch<Kind::ScreenEnter>(app, handler, menu);
}

u32 onExit(App* app, u32 handler, u32 menu, u32 action)
{
    return dispatch<Kind::ScreenExit>(app, handler, menu, action);
}

u32 onFrame(App* app, u32 handler, u32 menu)
{
    return dispatch<Kind::ScreenFrame>(app, handler, menu);
}

u32 onShow(App* app, u32 handler, u32 item)
{
    return dispatch<Kind::ItemShow>(app, handler, item);
}

u32 onHide(App* app, u32 handler, u32 item)
{
    return dispatch<Kind::ItemHide>(app, handler, item);
}

u32 onDraw(App* app, u32 handler, u32 item, u32 selected)
{
    return dispatch<Kind::ItemDraw>(app, handler, item, selected);
}

u32 onKey(App* app, u32 handler, u32 item, u32 menu, u32 key)
{
    return dispatch<Kind::ItemKey>(app, handler, item, menu, key);
}

u32 onShown(App* app, u32 handler, u32 item)
{
    return dispatch<Kind::ItemShown>(app, handler, item);
}

u32 onPass(App* app, u32 handler, u32 item)
{
    return dispatch<Kind::ItemPass>(app, handler, item);
}

u32 onClick(App* app, u32 handler, u32 button)
{
    return dispatch<Kind::ButtonClick>(app, handler, button);
}

u32 onRectOver(App* app, u32 handler, u32 rect)
{
    return dispatch<Kind::RectOver>(app, handler, rect);
}

u32 onSelectTold(App* app, u32 handler, u32 list, u32 line)
{
    return dispatch<Kind::SelectTold>(app, handler, list, line);
}

u32 onSliderMoved(App* app, u32 handler, u32 slider)
{
    return dispatch<Kind::SliderMoved>(app, handler, slider);
}

u32 onListChosen(App* app, u32 handler, u32 list, u32 line)
{
    return dispatch<Kind::ListChosen>(app, handler, list, line);
}

u32 onFieldChanged(App* app, u32 handler, u32 field)
{
    return dispatch<Kind::FieldChanged>(app, handler, field);
}

u32 onDialogAnswer(App* app, u32 handler, u32 answer, u32 keepUp)
{
    return dispatch<Kind::DialogAnswer>(app, handler, answer, keepUp);
}

u32 saveWrite(App* app, u32 handler, u32 name)
{
    return dispatch<Kind::SaveWrite>(app, handler, name);
}

u32 saveExists(App* app, u32 handler, u32 name)
{
    return dispatch<Kind::SaveExists>(app, handler, name);
}

u32 charTest(App* app, u32 handler, u32 value)
{
    return dispatch<Kind::CharTest>(app, handler, value);
}

/* ---- The exe's tables ---- */

/* Every word of the tables that holds an address the registry's handlers stand for made its ID (the
 * only place an address of the game's is mapped to an ID, once, as the menus load): the screens' rows'
 * five handlers; every word of the widgets' templates, from the first template to the registry
 * after them -- an item is made by copying 0xbc bytes of its template, and the templates lie closer
 * than that, so an item's tail carries the next templates' handlers, which become IDs with them
 * (every code address in that block is a template's handler, and nothing reads an item's tail as
 * one); the languages' tests. */
void tablesConverted(App* app)
{
    std::vector<std::pair<u32, u32>> byAddress;  // the game's address, its ID; by address
    for (u32 kind = 1; kind < kKindCount; ++kind)
    {
        const std::vector<Slot>& slots = registry().slots[kind];
        for (u32 index = 0; index < slots.size(); ++index)
        {
            if (slots[index].fn != nullptr && slots[index].address != 0)
                byAddress.emplace_back(slots[index].address, makeId(Kind(kind), index));
        }
    }
    std::sort(byAddress.begin(), byAddress.end());
    for (std::size_t i = 1; i < byAddress.size(); ++i)
    {
        if (byAddress[i].first == byAddress[i - 1].first)
            SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "[MENU] 0x%08x put twice", byAddress[i].first);
    }
    const auto convert = [app, &byAddress](u32 at) {
        const u32 word = wordAt(app, at);
        if (isId(word))
            return;
        const auto it = std::lower_bound(byAddress.begin(), byAddress.end(), std::make_pair(word, u32(0)));
        if (it != byAddress.end() && it->first == word)
            app->getMemory<u32>(at) = it->second;
    };
    for (u32 row = kScreenHandlers; wordAt(app, row) != 0; row += kScreenHandlersRow)
    {
        for (u32 i = 1; i <= 5; ++i)
            convert(row + 4 * i);
    }
    u32 first = kWidgets;
    for (u32 row = kWidgets; wordAt(app, row) != 0; row += kWidgetsRow)
    {
        const u32 templ = wordAt(app, row + 8);
        if (templ != 0)
            first = std::min(first, templ);
    }
    for (u32 at = first; at < kWidgets; at += 4)
        convert(at);
    for (u32 i = 0; i < kCharTestCount; ++i)
        convert(kCharTests + 4 * i);
}

/* ---- The handlers in files outside the menus' ---- */

void detail::putOutside(Registrar& r)
{
    // An item as its screen opens (+0x24; the widgets' templates).
    r.put(id::interiorBoxShow, 0x465370, "interiorBoxShow",
          [](App* app, u32) -> u32 { return run<frontend::simviews::viewLoadCar>(app); });
    r.put(id::object3dShow, 0x467700, "object3dShow",
          [](App* app, u32 item) -> u32 {
              return run<port::obj3d::objectShown>(app, item);
          });

    // An item as its screen closes (+0x28; the widgets' templates).
    r.put(id::interiorBoxHide, 0x465360, "interiorBoxHide",
          [](App* app, u32 item) -> u32 { return run<frontend::simviews::viewNoEntry>(app, item); });
    r.put(id::object3dHide, 0x467930, "object3dHide",
          [](App* app, u32 item) -> u32 {
              return run<port::obj3d::objectHidden>(app, item);
          });

    // An item drawn (+0x2c; the widgets' templates, then the screens' code).
    r.put(id::interiorBoxDraw, 0x464fd0, "interiorBoxDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::view::viewFrameOf>(app, item, selected);
          });
    r.put(id::object3dDraw, 0x466cf0, "object3dDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::obj3d::drawObject>(app, item, selected);
          });

    // A key for an item (+0x30; the widgets' templates, then the screens' code).
    r.put(id::interiorBoxKey, 0x4651e0, "interiorBoxKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::view::panKeyOf>(app, item, key);
          });
    r.put(id::object3dKey, 0x4675b0, "object3dKey",
          [](App* app, u32 item, u32, u32) -> u32 {
              return run<port::obj3d::objectKey>(app, item);
          });

    // An item laid out, its screen up (+0x34; the widgets' templates).
    r.put(id::interiorBoxShown, 0x465320, "interiorBoxShown",
          [](App* app, u32 item) -> u32 { return run<frontend::simviews::viewLaidOut>(app, item); });
    r.put(id::object3dShown, 0x467650, "object3dShown",
          [](App* app, u32 item) -> u32 {
              return run<port::obj3d::objectUp>(app, item);
          });

    // An item's every pass (+0x38; the widgets' templates; 3 or 4 ends the pass).
    r.put(id::interiorBoxPass, 0x4652f0, "interiorBoxPass",
          [](App* app, u32) -> u32 { return run<frontend::view::widgetState>(app); });
    r.put(id::object3dPass, 0x4675d0, "object3dPass",
          [](App* app, u32 item) -> u32 {
              return run<port::obj3d::objectPass>(app, item);
          });

    // The pause screens' save written (0x5591cc; askSaveName).
    r.put(id::ghostSaveWrite, 0x446780, "ghostSaveWrite",
          [](App* app, u32 name) -> u32 { return run<load::ghostKeptAs>(app, name); });
    r.put(id::replaySaveWrite, 0x446a10, "replaySaveWrite",
          [](App* app, u32 name) -> u32 { return run<load::replayKeptAs>(app, name); });
}

}  // namespace menu
}  // namespace nfs3hp
