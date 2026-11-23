#include "menu_handlers.h"
#include "menu_handlers_run.h"

#include "port_loop.h"

/* The menus' handlers of group A (the menu engine: the loop, the dialogs, the menu files): the loop's own
 * dialogs' answers (port_loop.cpp). Each ID of menu::id given the game's address it stood for (the
 * bridge's) and its function, which runs the core as the dispatch switches of the menu loop, the widgets
 * and the dialogs ran it.  This file is the group's: a core whose signature changes is changed here too
 * (menu_handlers.h says how). */
namespace nfs3hp
{
namespace menu
{

void detail::putEngine(Registrar& r)
{
    // A dialog answered (0x558b18; handed to the dialog openers by the screens' code).
    r.put(id::raceName1Answered, 0x44af90, "raceName1Answered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<port::loop::player1NameAnswerOf>(app, answer, keepUp);
          });
    r.put(id::raceName2Answered, 0x44b040, "raceName2Answered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<port::loop::player2NameAnswerOf>(app, answer, keepUp);
          });
    r.put(id::quitAnswered, 0x44b0f0, "quitAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<port::loop::quitAnswerOf>(app, answer, keepUp);
          });
}

}  // namespace menu
}  // namespace nfs3hp
