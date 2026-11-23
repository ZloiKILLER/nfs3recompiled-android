#ifndef NFS3HP_MENU_HANDLERS_RUN_H
#define NFS3HP_MENU_HANDLERS_RUN_H

#include "menu_handlers.h"

#include <optional>
#include <type_traits>

/* For the menu_handlers*.cpp files only: a core of the game's run as a handler, as the switches of
 * the menu loop, the widgets and the dialogs called it before the handlers had IDs, and its result as eax.  A core that
 * gives none gives 0 here (no caller of such a handler reads eax). */
namespace nfs3hp
{
namespace menu
{
namespace detail
{

template <class T>
u32 eaxOf(const T& value)
{
    if constexpr (std::is_integral_v<T> || std::is_enum_v<T>)
        return u32(value);
    else
        return value ? u32(value) : 0u;  // an optional result: none gives 0
}

/* `Core` called with `args`, the App and the thread first (or the App alone, for a core that
 * takes no thread). */
template <auto Core, typename... A>
u32 run(App* app, A... args)
{
    if constexpr (std::is_invocable_v<decltype(Core), App*, A...>)
    {
        if constexpr (std::is_void_v<decltype(Core(app, args...))>)
        {
            Core(app, args...);
            return 0;
        }
        else
            return eaxOf(Core(app, args...));
    }
    else
    {
        if constexpr (std::is_void_v<decltype(Core(app, args...))>)
        {
            Core(app, args...);
            return 0;
        }
        else
            return eaxOf(Core(app, args...));
    }
}

}  // namespace detail
}  // namespace menu
}  // namespace nfs3hp

#endif
