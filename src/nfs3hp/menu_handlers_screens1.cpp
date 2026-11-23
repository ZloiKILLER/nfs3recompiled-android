#include "menu_handlers.h"
#include "menu_handlers_run.h"

#include "native_frontend_cars.h"
#include "native_frontend_hudedit.h"
#include "native_frontend_menulists.h"
#include "native_frontend_options.h"
#include "native_frontend_pause.h"
#include "native_frontend_tracks.h"

/* The menus' handlers of group C (screens I: options, pause, controls, HUD -- native_frontend_options,
 * pause, hudedit, racemain, menulists, cars, tracks): those screens' handlers, their widgets' (the controls list,
 * the colour picker), their keys, clicks, sliders, dialogs' answers, the pause screens' saves and the
 * languages' character tests. Each ID of menu::id given the game's address it stood for (the bridge's) and
 * its function, which runs the core as the dispatch switches of the menu loop, the widgets and the dialogs
 * ran it.  This file is the group's: a core whose signature changes is changed here too (menu_handlers.h
 * says how). */
namespace nfs3hp
{
namespace menu
{

void detail::putScreens1(Registrar& r)
{
    // A screen opening (+0x08; the screens' table 0x555c48, by name).
    r.put(id::car1Enter, 0x426d60, "car1Enter",
          [](App* app, u32 menu) -> u32 { return run<frontend::cars::car1Enter>(app, menu); });
    r.put(id::car2Enter, 0x426ef0, "car2Enter",
          [](App* app, u32 menu) -> u32 { return run<frontend::cars::car2Enter>(app, menu); });
    r.put(id::opponentEnter, 0x4272a0, "opponentEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::cars::opponentEnter>(app, menu);
          });
    r.put(id::cedbasicEnter, 0x428360, "cedbasicEnter",
          [](App* app, u32 menu) -> u32 { return run<frontend::cars::tuningEnter>(app, menu); });
    r.put(id::audfeedEnter, 0x4374b0, "audfeedEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onFeedEnter>(app, menu);
          });
    r.put(id::funkeysEnter, 0x437600, "funkeysEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::funkeysEnter>(app, menu);
          });
    r.put(id::hardkeysEnter, 0x4377d0, "hardkeysEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::hardkeysEnter>(app, menu);
          });
    r.put(id::audioEnter, 0x437e00, "audioEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onAudioEnter>(app, menu);
          });
    r.put(id::control1Enter, 0x43d4d0, "control1Enter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onControlsEnter>(app, menu);
          });
    r.put(id::optionsEnter, 0x442aa0, "optionsEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onOptionsEnter>(app, menu);
          });
    r.put(id::deadzoneEnter, 0x4432c0, "deadzoneEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onDeadZoneEnter>(app, menu);
          });
    r.put(id::forceEnter, 0x447dd0, "forceEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onForceEnter>(app, menu);
          });
    r.put(id::graphicsEnter, 0x448440, "graphicsEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onGraphicsEnter>(app, menu);
          });
    r.put(id::advgrphEnter, 0x448610, "advgrphEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onAdvancedEnter>(app, menu);
          });
    r.put(id::locationEnter, 0x4487e0, "locationEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::tracks::locationEnter>(app, menu);
          });
    r.put(id::pauseEnter, 0x44cab0, "pauseEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::onPauseEnter>(app, menu);
          });
    r.put(id::psoptionEnter, 0x44d120, "psoptionEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::onOptionsEnter>(app, menu);
          });
    r.put(id::pscntl1Enter, 0x44d190, "pscntl1Enter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::onControlsEnter>(app, menu);
          });
    r.put(id::psgraphEnter, 0x44d2a0, "psgraphEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::onGraphicsEnter>(app, menu);
          });
    r.put(id::pshudEnter, 0x44d4c0, "pshudEnter",
          [](App* app, u32 menu) -> u32 { return run<frontend::pause::onHudEnter>(app, menu); });
    r.put(id::pshud1pEnter, 0x44d7a0, "pshud1pEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::onHud1Enter>(app, menu);
          });
    r.put(id::pshud2pEnter, 0x44dad0, "pshud2pEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::onHud2Enter>(app, menu);
          });
    r.put(id::hudLayoutEnter, 0x44de80, "hudLayoutEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::hudedit::layoutEnter>(app, menu);
          });
    r.put(id::aitunerEnter, 0x44e130, "aitunerEnter",
          [](App*, u32) -> u32 { return 0; });
    r.put(id::trkinfoEnter, 0x4568d0, "trkinfoEnter",
          [](App* app, u32 menu) -> u32 { return run<frontend::tracks::infoEnter>(app, menu); });
    r.put(id::cameraEnter, 0x45d920, "cameraEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::onCameraEnter>(app, menu);
          });
    r.put(id::hudEnter, 0x45e960, "hudEnter",
          [](App* app, u32 menu) -> u32 { return run<frontend::hudedit::hudEnter>(app, menu); });
    r.put(id::quittoEnter, 0x4b6930, "quittoEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::onQuitToEnter>(app, menu);
          });

    // A screen closing (+0x0c; the screens' table).
    r.put(id::car1Exit, 0x426ee0, "car1Exit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::car2Exit, 0x427040, "car2Exit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::opponentExit, 0x4272e0, "opponentExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::cedbasicExit, 0x4283b0, "cedbasicExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::cars::tuningExit>(app); });
    r.put(id::audfeedExit, 0x437590, "audfeedExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::options::onFeedExit>(app, menu);
          });
    r.put(id::funkeysExit, 0x4377c0, "funkeysExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::audioExit, 0x438070, "audioExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::options::onAudioExit>(app, menu);
          });
    r.put(id::control1Exit, 0x43d5f0, "control1Exit",
          [](App* app, u32, u32) -> u32 { return run<frontend::options::onControlsExit>(app); });
    r.put(id::deadzoneExit, 0x443430, "deadzoneExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::options::onDeadZoneExit>(app); });
    r.put(id::forceExit, 0x4481c0, "forceExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::options::onForceExit>(app); });
    r.put(id::graphicsExit, 0x4484e0, "graphicsExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::options::onGraphicsExit>(app, menu);
          });
    r.put(id::advgrphExit, 0x448770, "advgrphExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::options::onAdvancedExit>(app, menu);
          });
    r.put(id::locationExit, 0x4489e0, "locationExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::pauseExit, 0x44cf60, "pauseExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::psoptionExit, 0x44d160, "psoptionExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::pscntl1Exit, 0x44d220, "pscntl1Exit",
          [](App* app, u32, u32) -> u32 { return run<frontend::pause::onControlsExit>(app); });
    r.put(id::psgraphExit, 0x44d420, "psgraphExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::pause::onGraphicsExit>(app, menu);
          });
    r.put(id::pshudExit, 0x44d670, "pshudExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::pause::hudExit>(app, menu);
          });
    r.put(id::pshud1pExit, 0x44d9a0, "pshud1pExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::pause::hud1Exit>(app, menu);
          });
    r.put(id::pshud2pExit, 0x44dcd0, "pshud2pExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::pause::hud2Exit>(app, menu);
          });
    r.put(id::hudLayoutExit, 0x44dfd0, "hudLayoutExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::hudedit::layoutExit>(app); });
    r.put(id::aitunerExit, 0x44e140, "aitunerExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::trkinfoExit, 0x456990, "trkinfoExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::tracks::infoExit>(app); });
    r.put(id::cameraExit, 0x45d9e0, "cameraExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::pause::onCameraExit>(app, menu);
          });
    r.put(id::hudExit, 0x45f160, "hudExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::hudedit::hudExit>(app, menu);
          });

    // A screen's every pass (+0x10; the screens' table, nonzero leaves it).
    r.put(id::car1Frame, 0x426e20, "car1Frame",
          [](App* app, u32 menu) -> u32 { return run<frontend::cars::car1Frame>(app, menu); });
    r.put(id::car2Frame, 0x426f80, "car2Frame",
          [](App* app, u32 menu) -> u32 { return run<frontend::cars::car2Frame>(app, menu); });
    r.put(id::opponentFrame, 0x427190, "opponentFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::cars::opponentFrame>(app, menu);
          });
    r.put(id::audioFrame, 0x438260, "audioFrame",
          [](App* app, u32) -> u32 { return run<frontend::options::onAudioFrame>(app); });
    r.put(id::graphicsFrame, 0x448430, "graphicsFrame",
          [](App*, u32) -> u32 { return 0; });
    r.put(id::advgrphFrame, 0x4485a0, "advgrphFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::options::onAdvancedFrame>(app, menu);
          });
    r.put(id::locationFrame, 0x4487d0, "locationFrame",
          [](App* app, u32) -> u32 { return run<frontend::tracks::locationFrame>(app); });
    r.put(id::psgraphFrame, 0x44d3e0, "psgraphFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::pause::fitProjected>(app, menu);
          });
    r.put(id::trkinfoFrame, 0x456890, "trkinfoFrame",
          [](App* app, u32) -> u32 { return run<frontend::tracks::infoFrame>(app); });
    r.put(id::cameraFrame, 0x45d9a0, "cameraFrame",
          [](App* app, u32) -> u32 { return run<frontend::pause::ensureSomeCamera>(app); });
    r.put(id::hudFrame, 0x45f4c0, "hudFrame",
          [](App* app, u32 menu) -> u32 { return run<frontend::hudedit::hudFrame>(app, menu); });

    // An item as its screen opens (+0x24; the widgets' templates).
    r.put(id::controlsShow, 0x43d310, "controlsShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menulists::listPrepare>(app, item);
          });
    r.put(id::colourWheelShow, 0x43f030, "colourWheelShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menulists::pickerPrepare>(app, item);
          });
    r.put(id::hudItemShow, 0x45ca90, "hudItemShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::hudedit::placeElement>(app, item);
          });

    // An item as its screen closes (+0x28; the widgets' templates).
    r.put(id::colourWheelHide, 0x43f160, "colourWheelHide",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menulists::pickerShown>(app, item);
          });

    // An item drawn (+0x2c; the widgets' templates, then the screens' code).
    r.put(id::volumeSliderDraw, 0x437a90, "volumeSliderDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::options::onVolumeSliderDraw>(app, item, selected);
          });
    r.put(id::controlsDraw, 0x43c900, "controlsDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::menulists::controlsList>(app, item, selected);
          });
    r.put(id::colourWheelDraw, 0x43ebc0, "colourWheelDraw",
          [](App* app, u32 item, u32) -> u32 {
              return run<frontend::menulists::drawColourPicker>(app, item);
          });
    r.put(id::axisDraw, 0x442ff0, "axisDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::options::onAxisDraw>(app, item, selected);
          });

    // A key for an item (+0x30; the widgets' templates, then the screens' code).
    r.put(id::tuningDoneKey, 0x427e10, "tuningDoneKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::cars::doneKey>(app, item, menu, key);
          });
    r.put(id::tuningCancelKey, 0x427ea0, "tuningCancelKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::cars::cancelKey>(app, item, menu, key);
          });
    r.put(id::carListKey, 0x427f40, "carListKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::cars::carListKey>(app, item, menu, key);
          });
    r.put(id::tuningDefaultsKey, 0x427fb0, "tuningDefaultsKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::cars::defaultsKey>(app, item, menu, key);
          });
    r.put(id::feedTimeButtonKey, 0x437300, "feedTimeButtonKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::feedTimeButtonKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::feedTimeListKey, 0x437350, "feedTimeListKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::feedTimeListKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::feedPositionButtonKey, 0x437390, "feedPositionButtonKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::feedPositionButtonKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::feedPositionListKey, 0x4373e0, "feedPositionListKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::feedPositionListKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::feedSpeedButtonKey, 0x437420, "feedSpeedButtonKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::feedSpeedButtonKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::feedSpeedListKey, 0x437470, "feedSpeedListKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::feedSpeedListKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::controlsKey, 0x43cf80, "controlsKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::menulists::listKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::controlsCancelKey, 0x43d3f0, "controlsCancelKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::controlsCancelKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::colourWheelKey, 0x43ec40, "colourWheelKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::menulists::pickerKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::deadZoneCancelKey, 0x442db0, "deadZoneCancelKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::deadZoneCancelKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::deadZoneChooseKey, 0x443260, "deadZoneChooseKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::deadZoneChooseKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::deadZoneChooseKeyInRace, 0x443290, "deadZoneChooseKeyInRace",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::deadZoneChooseKeyInRace>(app, item, menu, uint16_t(key));
          });
    r.put(id::forceCancelKey, 0x447b40, "forceCancelKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::options::forceCancelKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::pauseCancelKey, 0x44d170, "pauseCancelKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::pause::cancelKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::hudLayoutDoneKey, 0x44de00, "hudLayoutDoneKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::hudedit::doneKey>(app, item, menu, key);
          });
    r.put(id::hudLayoutResetKey, 0x44de20, "hudLayoutResetKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::hudedit::resetKey>(app, item, menu, key);
          });

    // An item laid out, its screen up (+0x34; the widgets' templates).
    r.put(id::controlsShown, 0x43d2b0, "controlsShown",
          [](App* app, u32 item) -> u32 { return run<frontend::menulists::listFitBox>(app, item); });
    r.put(id::colourWheelShown, 0x43eff0, "colourWheelShown",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menulists::pickerFitBox>(app, item);
          });

    // An item's every pass (+0x38; the widgets' templates; 3 or 4 ends the pass).
    r.put(id::colourWheelPass, 0x43ef80, "colourWheelPass",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menulists::pickerPointerKind>(app, item);
          });

    // A button pressed (ButtonItem::onClick +0x64; the screens' code).
    r.put(id::car1EditClicked, 0x426c20, "car1EditClicked",
          [](App* app, u32) -> u32 { return run<frontend::cars::car1EditClicked>(app); });
    r.put(id::car2EditClicked, 0x426c40, "car2EditClicked",
          [](App* app, u32) -> u32 { return run<frontend::cars::car2EditClicked>(app); });
    r.put(id::car1ColourClicked, 0x426c60, "car1ColourClicked",
          [](App* app, u32) -> u32 { return run<frontend::cars::car1ColourClicked>(app); });
    r.put(id::car2ColourClicked, 0x426ce0, "car2ColourClicked",
          [](App* app, u32) -> u32 { return run<frontend::cars::car2ColourClicked>(app); });
    r.put(id::controlsResetClicked, 0x43d460, "controlsResetClicked",
          [](App* app, u32) -> u32 { return run<frontend::options::onResetClicked>(app); });
    r.put(id::pauseQuitClicked, 0x44c7b0, "pauseQuitClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::onQuitClicked>(app); });
    r.put(id::pauseRestartClicked, 0x44ca10, "pauseRestartClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::onRestartClicked>(app); });
    r.put(id::pauseSaveClicked, 0x44ca80, "pauseSaveClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::onSaveClicked>(app); });
    r.put(id::widescreenClicked, 0x44d270, "widescreenClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::onWidescreenClicked>(app); });
    r.put(id::cameraClicked, 0x45d840, "cameraClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::cameraKey>(app); });
    r.put(id::quitToReplayClicked, 0x4b6870, "quitToReplayClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::quitToReplay>(app); });
    r.put(id::quitToPostClicked, 0x4b6890, "quitToPostClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::quitToPost>(app); });
    r.put(id::quitToMainClicked, 0x4b68d0, "quitToMainClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::quitToMain>(app); });
    r.put(id::quitToSystemClicked, 0x4b6910, "quitToSystemClicked",
          [](App* app, u32) -> u32 { return run<frontend::pause::quitToSystem>(app); });

    // A slider moved (SliderItem::changed +0x78; the screens' code, frontend::glue::sliderSetOnMove).
    r.put(id::tuningEngineMoved, 0x4273e0, "tuningEngineMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::cars::engineMoved>(app, slider);
          });
    r.put(id::tuningBrakesMoved, 0x427470, "tuningBrakesMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::cars::brakesMoved>(app, slider);
          });
    r.put(id::tuningSteeringMoved, 0x427500, "tuningSteeringMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::cars::steeringMoved>(app, slider);
          });
    r.put(id::tuningGearsMoved, 0x427590, "tuningGearsMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::cars::gearsMoved>(app, slider);
          });
    r.put(id::tuningSuspensionMoved, 0x427620, "tuningSuspensionMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::cars::suspensionMoved>(app, slider);
          });
    r.put(id::tuningAeroMoved, 0x4276b0, "tuningAeroMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::cars::aeroMoved>(app, slider);
          });
    r.put(id::tuningTiresMoved, 0x427740, "tuningTiresMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::cars::tiresMoved>(app, slider);
          });
    r.put(id::menuMusicMoved, 0x437990, "menuMusicMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::audioMenuMusicMoved>(app, slider);
          });
    r.put(id::raceMusicMoved, 0x4379b0, "raceMusicMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::audioRaceMusicMoved>(app, slider);
          });
    r.put(id::effectsVolumeMoved, 0x4379d0, "effectsVolumeMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::audioEffectsMoved>(app, slider);
          });
    r.put(id::engineVolumeMoved, 0x437a20, "engineVolumeMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::audioEngineMoved>(app, slider);
          });
    r.put(id::speechVolumeMoved, 0x437a70, "speechVolumeMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::audioSpeechMoved>(app, slider);
          });
    r.put(id::axisMoved, 0x442ef0, "axisMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::onAxisMoved>(app, slider);
          });
    r.put(id::forceStrengthMoved, 0x447b60, "forceStrengthMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::onStrengthMoved>(app, slider);
          });
    r.put(id::forceRoadEffectsMoved, 0x447c40, "forceRoadEffectsMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::forceRoadEffectsMoved>(app, slider);
          });
    r.put(id::forceCollisionMoved, 0x447c70, "forceCollisionMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::forceCollisionMoved>(app, slider);
          });
    r.put(id::forceEngineMoved, 0x447ca0, "forceEngineMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::forceEngineMoved>(app, slider);
          });
    r.put(id::forceBodyRollMoved, 0x447cd0, "forceBodyRollMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::forceBodyRollMoved>(app, slider);
          });
    r.put(id::forceRoadGripMoved, 0x447d50, "forceRoadGripMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::forceRoadGripMoved>(app, slider);
          });
    r.put(id::effectsIntensityMoved, 0x448570, "effectsIntensityMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::options::onEffectsIntensityMoved>(app, slider);
          });
    r.put(id::pauseIntensityMoved, 0x44cf70, "pauseIntensityMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::pause::intensityMoved>(app, slider);
          });
    r.put(id::mapCopMoved, 0x44cfa0, "mapCopMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::pause::mapCopMoved>(app, slider);
          });
    r.put(id::mapRacerMoved, 0x44cfe0, "mapRacerMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::pause::mapRacerMoved>(app, slider);
          });
    r.put(id::mapFirstCopMoved, 0x44d020, "mapFirstCopMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::pause::mapFirstCopMoved>(app, slider);
          });
    r.put(id::mapFirstRacerMoved, 0x44d060, "mapFirstRacerMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::pause::mapFirstRacerMoved>(app, slider);
          });
    r.put(id::mapSecondCopMoved, 0x44d0a0, "mapSecondCopMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::pause::mapSecondCopMoved>(app, slider);
          });
    r.put(id::mapSecondRacerMoved, 0x44d0e0, "mapSecondRacerMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::pause::mapSecondRacerMoved>(app, slider);
          });

    // A dialog answered (0x558b18; handed to the dialog openers by the screens' code).
    r.put(id::tuningDefaultsAnswered, 0x427d80, "tuningDefaultsAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::cars::defaultsAnswered>(app, answer, keepUp);
          });
    r.put(id::controlsResetAnswered, 0x43d410, "controlsResetAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::options::onResetAnswered>(app, answer, keepUp);
          });
    r.put(id::overwriteAnswered, 0x447800, "overwriteAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::pause::overwriteAnswered>(app, answer, keepUp);
          });
    r.put(id::saveNameAnswered, 0x4478c0, "saveNameAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::pause::saveNameAnswered>(app, answer, keepUp);
          });
    r.put(id::pauseLeaveAnswered, 0x44c610, "pauseLeaveAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::pause::leaveAnswered>(app, answer, keepUp);
          });
    r.put(id::pauseRestartAnswered, 0x44c670, "pauseRestartAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::pause::restartAnswered>(app, answer, keepUp);
          });
    r.put(id::quitChoiceAnswered, 0x44c730, "quitChoiceAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::pause::quitChoiceAnswered>(app, answer, keepUp);
          });
    r.put(id::cameraAnswered, 0x45d770, "cameraAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::pause::cameraAnswered>(app, answer, keepUp);
          });
    r.put(id::quitToAnswered, 0x4b67b0, "quitToAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::pause::quitToAnswered>(app, answer, keepUp);
          });

    // The pause screens' save written (0x5591cc; askSaveName).
    r.put(id::seriesSaveWrite, 0x446550, "seriesSaveWrite",
          [](App* app, u32 name) -> u32 {
              return run<frontend::pause::writeSeriesSave>(app, name);
          });
    r.put(id::tournamentSaveWrite, 0x4468c0, "tournamentSaveWrite",
          [](App* app, u32 name) -> u32 {
              return run<frontend::pause::writeTournamentSave>(app, name);
          });

    // Whether a save of that name is there (0x5591d0; askSaveName).
    r.put(id::seriesSaveExists, 0x446510, "seriesSaveExists",
          [](App* app, u32 name) -> u32 {
              return run<frontend::pause::seriesSaveExists>(app, name);
          });
    r.put(id::ghostSaveExists, 0x446740, "ghostSaveExists",
          [](App* app, u32 name) -> u32 {
              return run<frontend::pause::ghostExists>(app, name);
          });
    r.put(id::tournamentSaveExists, 0x446950, "tournamentSaveExists",
          [](App* app, u32 name) -> u32 {
              return run<frontend::pause::tournamentSaveExists>(app, name);
          });
    r.put(id::replaySaveExists, 0x446a90, "replaySaveExists",
          [](App* app, u32 name) -> u32 {
              return run<frontend::pause::replayExists>(app, name);
          });

    // A language's test of a character or a line (the table 0x558c7c, seven languages of five).
    r.put(id::charInRange, 0x443510, "charInRange",
          [](App* app, u32 value) -> u32 {
              return run<frontend::menulists::byteInRange>(app, value);
          });
    r.put(id::textInRange, 0x443520, "textInRange",
          [](App* app, u32 value) -> u32 {
              return run<frontend::menulists::textInRange>(app, value);
          });
    r.put(id::charOfAddress, 0x4435c0, "charOfAddress",
          [](App* app, u32 value) -> u32 {
              return run<frontend::menulists::characterOfAddress>(app, value);
          });
    r.put(id::textOfAddress, 0x4435e0, "textOfAddress",
          [](App* app, u32 value) -> u32 {
              return run<frontend::menulists::textOfAddress>(app, value);
          });
    r.put(id::charInRangeAgain, 0x443620, "charInRangeAgain",
          [](App* app, u32 value) -> u32 {
              return run<frontend::menulists::byteInRangeAgain>(app, value);
          });
}

}  // namespace menu
}  // namespace nfs3hp
