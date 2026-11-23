#include "menu_handlers.h"
#include "menu_handlers_run.h"

#include "port_buttons.h"
#include "port_fields.h"
#include "menu_records.h"

/* The menus' handlers of group B (the widgets: port_buttons.cpp, port_fields.cpp,
 * native_frontend_glue.cpp): the widgets' templates' handlers -- text, image, button, cascade, drop list,
 * select list, check box, box overlay, speech, rectangle, text box, the lists, the ed* fields, the car's
 * colours, the slider -- and the network game's join. Each ID of menu::id given the game's address it
 * stood for (the bridge's) and its function, which runs the core as the dispatch switches of the menu
 * loop, the widgets and the dialogs ran it.  This file is the group's: a core whose signature changes is
 * changed here too (menu_handlers.h says how). */
namespace nfs3hp
{
namespace menu
{

void detail::putWidgets(Registrar& r)
{
    // An item as its screen opens (+0x24; the widgets' templates).
    r.put(id::textBoxShow, 0x456170, "textBoxShow",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::textBoxShowing>(app, item);
          });
    r.put(id::carColoursShow, 0x456ea0, "carColoursShow",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::colourListShownOf>(app, item);
          });
    r.put(id::editIntShow, 0x458010, "editIntShow",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::fieldShown>(app, item, u32(kEditInt));
          });
    r.put(id::editStringShow, 0x4583b0, "editStringShow",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::stringFieldShownOf>(app, item);
          });
    r.put(id::editCharShow, 0x4588a0, "editCharShow",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::fieldShown>(app, item, u32(kEditChar));
          });
    r.put(id::editFloatShow, 0x458d90, "editFloatShow",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::fieldShown>(app, item, u32(kEditFloat));
          });
    r.put(id::editFixedShow, 0x4592b0, "editFixedShow",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::fieldShown>(app, item, u32(kEditFixed));
          });
    r.put(id::speechShow, 0x45fca0, "speechShow",
          [](App*, u32 item) -> u32 { return item; });
    r.put(id::textShow, 0x4600b0, "textShow",
          [](App* app, u32 item) -> u32 { return run<port::buttons::textShowing>(app, item); });
    r.put(id::imageShow, 0x460440, "imageShow",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::imageShowing>(app, item);
          });
    r.put(id::buttonShow, 0x461900, "buttonShow",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::buttonShowing>(app, item);
          });
    r.put(id::cascadeShow, 0x4623a0, "cascadeShow",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::cascadeShowing>(app, item);
          });
    r.put(id::checkBoxShow, 0x462b20, "checkBoxShow",
          [](App*, u32 item) -> u32 { return item; });
    r.put(id::selectListShow, 0x462c30, "selectListShow",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::selectShowing>(app, item);
          });
    r.put(id::dropListShow, 0x463e60, "dropListShow",
          [](App* app, u32 item) -> u32 { return run<port::buttons::dropShowing>(app, item); });
    r.put(id::listShow, 0x465c10, "listShow",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::listBoxShownOf>(app, item);
          });
    r.put(id::sliderShow, 0x46cc50, "sliderShow",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::sliderWidgetShownOf>(app, item);
          });

    // An item as its screen closes (+0x28; the widgets' templates).
    r.put(id::textBoxHide, 0x4561d0, "textBoxHide",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::textBoxHiding>(app, item);
          });
    r.put(id::carColoursHide, 0x457250, "carColoursHide",
          [](App*, u32 item) -> u32 { return item; });
    r.put(id::editIntHide, 0x458050, "editIntHide",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::fieldHidden>(app, item);
          });
    r.put(id::editStringHide, 0x458410, "editStringHide",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::stringFieldHiddenOf>(app, item);
          });
    r.put(id::editCharHide, 0x4588e0, "editCharHide",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::fieldHidden>(app, item);
          });
    r.put(id::editFloatHide, 0x458dd0, "editFloatHide",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::fieldHidden>(app, item);
          });
    r.put(id::editFixedHide, 0x4592f0, "editFixedHide",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::fieldHidden>(app, item);
          });
    r.put(id::speechHide, 0x45fcb0, "speechHide",
          [](App*, u32 item) -> u32 { return item; });
    r.put(id::selectListHide, 0x462ce0, "selectListHide",
          [](App* app, u32 item) -> u32 { return run<port::buttons::selectHiding>(app, item); });
    r.put(id::listHide, 0x465c60, "listHide",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::listBoxHiddenOf>(app, item);
          });
    r.put(id::sliderHide, 0x46cc10, "sliderHide",
          [](App* app, u32 item) -> u32 { return port::fields::sliderWidgetHiddenOf(app, item); });

    // An item drawn (+0x2c; the widgets' templates, then the screens' code).
    r.put(id::textBoxDraw, 0x455e30, "textBoxDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::buttons::textBoxDrawn>(app, item, selected);
          });
    r.put(id::carColoursDraw, 0x456ce0, "carColoursDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::fields::listDrawn>(app, item, selected);
          });
    r.put(id::editIntDraw, 0x457c40, "editIntDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::fields::intDrawn>(app, item, selected);
          });
    r.put(id::editStringDraw, 0x4580b0, "editStringDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::fields::stringDrawn>(app, item, selected);
          });
    r.put(id::editCharDraw, 0x458480, "editCharDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::fields::charDrawn>(app, item, selected);
          });
    r.put(id::editFloatDraw, 0x458940, "editFloatDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::fields::floatDrawn>(app, item, selected, false);
          });
    r.put(id::editFixedDraw, 0x458e30, "editFixedDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::fields::floatDrawn>(app, item, selected, true);
          });
    r.put(id::rectDraw, 0x45fae0, "rectDraw",
          [](App* app, u32 item, u32) -> u32 {
              return run<port::buttons::rectDrawn>(app, item);
          });
    r.put(id::speechDraw, 0x45fc90, "speechDraw",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::textDraw, 0x45fcd0, "textDraw",
          [](App* app, u32 item, u32) -> u32 { return run<port::buttons::textDrawn>(app, item); });
    r.put(id::imageDraw, 0x460100, "imageDraw",
          [](App* app, u32 item, u32) -> u32 { return run<port::buttons::imageDrawn>(app, item); });
    r.put(id::buttonDraw, 0x4607c0, "buttonDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::buttons::buttonDrawn>(app, item, selected);
          });
    r.put(id::cascadeDraw, 0x461d00, "cascadeDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::buttons::cascadeDrawn>(app, item, selected);
          });
    r.put(id::checkBoxDraw, 0x4629c0, "checkBoxDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::buttons::checkDrawn>(app, item, selected);
          });
    r.put(id::boxOverlayDraw, 0x462b90, "boxOverlayDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::buttons::overlayDrawn>(app, item, selected);
          });
    r.put(id::selectListDraw, 0x462d20, "selectListDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::buttons::selectDrawn>(app, item, selected);
          });
    r.put(id::dropListDraw, 0x4634d0, "dropListDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::buttons::dropDrawn>(app, item, selected);
          });
    r.put(id::listDraw, 0x465500, "listDraw",
          [](App* app, u32 item, u32) -> u32 {
              return run<port::fields::listBoxDrawn>(app, item);
          });
    r.put(id::sliderDraw, 0x46cae0, "sliderDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<port::fields::sliderDrawOf>(app, item, selected);
          });

    // A key for an item (+0x30; the widgets' templates, then the screens' code).
    r.put(id::textBoxKey, 0x456020, "textBoxKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::buttons::textBoxKeyed>(app, item, key);
          });
    r.put(id::carColoursKey, 0x457030, "carColoursKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::fields::listKey>(app, item, key);
          });
    r.put(id::editIntKey, 0x457e30, "editIntKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::fields::intKey>(app, item, key);
          });
    r.put(id::editStringKey, 0x4581f0, "editStringKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::fields::stringKey>(app, item, key);
          });
    r.put(id::editCharKey, 0x458690, "editCharKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::fields::charKey>(app, item, key);
          });
    r.put(id::editFloatKey, 0x458b80, "editFloatKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::fields::floatKey>(app, item, key, false);
          });
    r.put(id::editFixedKey, 0x459090, "editFixedKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::fields::floatKey>(app, item, key, true);
          });
    r.put(id::buttonKey, 0x461270, "buttonKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::buttons::buttonKeyed>(app, item, key);
          });
    r.put(id::cascadeKey, 0x4624a0, "cascadeKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::buttons::cascadeKeyed>(app, item, key);
          });
    r.put(id::checkBoxKey, 0x462ad0, "checkBoxKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::buttons::checkKeyed>(app, item, key);
          });
    r.put(id::selectListKey, 0x462fa0, "selectListKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::buttons::selectKeyed>(app, item, key);
          });
    r.put(id::dropListKey, 0x463ff0, "dropListKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::buttons::listKeyed>(app, item, key);
          });
    r.put(id::listKey, 0x465a30, "listKey",
          [](App* app, u32 item, u32, u32 key) -> u32 {
              return run<port::fields::listBoxKeyed>(app, item, key);
          });
    r.put(id::sliderKey, 0x46cb80, "sliderKey",
          [](App* app, u32 item, u32, u32) -> u32 {
              // Its code reads the key from cx, which the menu loop's call leaves 0: never the key handed.
              return run<port::fields::sliderWidgetKeyOf>(app, item, u32(0));
          });

    // An item laid out, its screen up (+0x34; the widgets' templates).
    r.put(id::textBoxShown, 0x456110, "textBoxShown",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::textBoxLaidOut>(app, item);
          });
    r.put(id::carColoursShown, 0x4571e0, "carColoursShown",
          [](App* app, u32 item) -> u32 { return run<port::fields::listLaidOut>(app, item); });
    r.put(id::editIntShown, 0x457f70, "editIntShown",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::layoutIntFieldOf>(app, item);
          });
    r.put(id::editStringShown, 0x458340, "editStringShown",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::layoutStringFieldOf>(app, item);
          });
    r.put(id::editCharShown, 0x4587e0, "editCharShown",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::layoutCharFieldOf>(app, item);
          });
    r.put(id::editFloatShown, 0x458ce0, "editFloatShown",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::layoutFloatFieldOf>(app, item);
          });
    r.put(id::editFixedShown, 0x459210, "editFixedShown",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::layoutFixedFieldOf>(app, item);
          });
    r.put(id::textShown, 0x460070, "textShown",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::textLaidOut>(app, item);
          });
    r.put(id::imageShown, 0x460410, "imageShown",
          [](App* app, u32 item) -> u32 { port::buttons::imageLaidOut(app, item); return item; });
    r.put(id::buttonShown, 0x4613e0, "buttonShown",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::menuItemLaidOut>(app, item);
          });
    r.put(id::cascadeShown, 0x4628d0, "cascadeShown",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::cascadeLaidOut>(app, item);
          });
    r.put(id::checkBoxShown, 0x462b30, "checkBoxShown",
          [](App* app, u32 item) -> u32 { return run<port::buttons::checkLaidOut>(app, item); });
    r.put(id::selectListShown, 0x4633d0, "selectListShown",
          [](App* app, u32 item) -> u32 { port::buttons::selectLaidOut(app, item); return item; });
    r.put(id::dropListShown, 0x464560, "dropListShown",
          [](App* app, u32 item) -> u32 { return run<port::buttons::dropLaidOut>(app, item); });
    r.put(id::listShown, 0x465ba0, "listShown",
          [](App* app, u32 item) -> u32 {
              return run<port::fields::listBoxLaidOut>(app, item);
          });
    r.put(id::sliderShown, 0x46cbe0, "sliderShown",
          [](App* app, u32 item) -> u32 { return port::fields::sliderWidgetLaidOut(app, item); });

    // An item's every pass (+0x38; the widgets' templates; 3 or 4 ends the pass).
    r.put(id::cascadePass, 0x462320, "cascadePass",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::cascadePassOf>(app, item);
          });
    r.put(id::selectListPass, 0x462f90, "selectListPass",
          [](App*, u32) -> u32 { return 0; });
    r.put(id::dropListPass, 0x463de0, "dropListPass",
          [](App* app, u32 item) -> u32 {
              return run<port::buttons::dropListPassOf>(app, item);
          });

    // A button pressed (ButtonItem::onClick +0x64; the screens' code).
    r.put(id::joinListedGame, 0x43fdd0, "joinListedGame",
          [](App* app, u32) -> u32 { return run<port::buttons::joined>(app); });
}

}  // namespace menu
}  // namespace nfs3hp
