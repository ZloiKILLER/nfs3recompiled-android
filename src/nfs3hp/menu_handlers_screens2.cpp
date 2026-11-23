#include "menu_handlers.h"
#include "menu_handlers_run.h"

#include "native_frontend_connect.h"
#include "native_frontend_main.h"
#include "native_frontend_menuawards.h"
#include "native_frontend_menuresults.h"
#include "native_frontend_menustart.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_showcase.h"

/* The menus' handlers of group D (screens II: flow, results, network -- native_frontend_main, menuscreens,
 * showcase, connect, menuawards, menuresults, menupointer, menuwidgets, menustart): those screens' handlers, their widgets' (the
 * records and results sheets, the HUD items, the compass, the car comparison), their clicks, sliders and
 * dialogs' answers. Each ID of menu::id given the game's address it stood for (the bridge's) and its
 * function, which runs the core as the dispatch switches of the menu loop, the widgets and the dialogs ran
 * it.  This file is the group's: a core whose signature changes is changed here too (menu_handlers.h says
 * how). */
namespace nfs3hp
{
namespace menu
{

void detail::putScreens2(Registrar& r)
{
    // A screen opening (+0x08; the screens' table 0x555c48, by name).
    r.put(id::mainmultEnter, 0x440470, "mainmultEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::mainmenu::multiEnter>(app, menu);
          });
    r.put(id::connectEnter, 0x4405c0, "connectEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::connect::connectEnter>(app, menu);
          });
    r.put(id::ipxEnter, 0x440890, "ipxEnter",
          [](App* app, u32 menu) -> u32 { return run<frontend::connect::ipxEnter>(app, menu); });
    r.put(id::creditsEnter, 0x442850, "creditsEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::creditsOnEnter>(app, menu);
          });
    r.put(id::loadsaveEnter, 0x447470, "loadsaveEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::loadSaveOnEnter>(app, menu);
          });
    r.put(id::postgameEnter, 0x44efd0, "postgameEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::postgameOnEnter>(app, menu);
          });
    r.put(id::recordsEnter, 0x450f70, "recordsEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::recordsOnEnter>(app, menu);
          });
    r.put(id::setupEnter, 0x452f80, "setupEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::setupOnEnter>(app, menu);
          });
    r.put(id::showcaseEnter, 0x4535e0, "showcaseEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::showcase::showcaseEnter>(app, menu);
          });
    r.put(id::slidesEnter, 0x453c00, "slidesEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::showcase::slidesEnter>(app, menu);
          });
    r.put(id::historyEnter, 0x454260, "historyEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::showcase::historyEnter>(app, menu);
          });
    r.put(id::compareEnter, 0x454500, "compareEnter",
          [](App* app, u32) -> u32 { return run<frontend::showcase::compareEnter>(app); });
    r.put(id::compare2Enter, 0x454580, "compare2Enter",
          [](App* app, u32) -> u32 { return run<frontend::showcase::compare2Enter>(app); });
    r.put(id::interiorEnter, 0x454d10, "interiorEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::showcase::interiorEnter>(app, menu);
          });
    r.put(id::credits1Enter, 0x454ea0, "credits1Enter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::credits1OnEnter>(app, menu);
          });
    r.put(id::mainEnter, 0x45d050, "mainEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::mainmenu::mainEnter>(app, menu);
          });
    r.put(id::mainspltEnter, 0x45d360, "mainspltEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::mainmenu::splitEnter>(app, menu);
          });
    r.put(id::levelEnter, 0x45d630, "levelEnter",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::levelOnEnter>(app, menu);
          });

    // A screen closing (+0x0c; the screens' table).
    r.put(id::mainmultExit, 0x4405b0, "mainmultExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::mainmenu::multiExit>(app); });
    r.put(id::connectExit, 0x440730, "connectExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::connect::connectExit>(app, menu);
          });
    r.put(id::ipxExit, 0x440960, "ipxExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::creditsExit, 0x442980, "creditsExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::menuscreens::creditsOnExit>(app); });
    r.put(id::loadsaveExit, 0x447590, "loadsaveExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::postgameExit, 0x44f500, "postgameExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::menuscreens::postgameOnExit>(app); });
    r.put(id::recordsExit, 0x450fd0, "recordsExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::showcaseExit, 0x453830, "showcaseExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::showcase::showcaseExit>(app); });
    r.put(id::slidesExit, 0x453f50, "slidesExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::historyExit, 0x4543e0, "historyExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::showcase::historyExit>(app); });
    r.put(id::compare2Exit, 0x454710, "compare2Exit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::interiorExit, 0x454d50, "interiorExit",
          [](App*, u32, u32) -> u32 { return 0; });
    r.put(id::credits1Exit, 0x454e80, "credits1Exit",
          [](App* app, u32, u32) -> u32 { return run<frontend::menuscreens::credits1OnExit>(app); });
    r.put(id::mainExit, 0x45d2f0, "mainExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::mainmenu::mainExit>(app); });
    r.put(id::mainspltExit, 0x45d620, "mainspltExit",
          [](App* app, u32, u32) -> u32 { return run<frontend::mainmenu::splitExit>(app); });
    r.put(id::racetypeExit, 0x45dab0, "racetypeExit",
          [](App* app, u32 menu, u32) -> u32 {
              return run<frontend::menuscreens::raceTypeOnExit>(app, menu);
          });

    // A screen's every pass (+0x10; the screens' table, nonzero leaves it).
    r.put(id::mainmultFrame, 0x4403f0, "mainmultFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::mainmenu::multiFrame>(app, menu);
          });
    r.put(id::ipxFrame, 0x440810, "ipxFrame",
          [](App* app, u32 menu) -> u32 { return run<frontend::connect::ipxFrame>(app, menu); });
    r.put(id::creditsFrame, 0x442580, "creditsFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::creditsOnFrame>(app, menu);
          });
    r.put(id::loadsaveFrame, 0x447370, "loadsaveFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::loadSaveOnFrame>(app, menu);
          });
    r.put(id::postgameFrame, 0x44eda0, "postgameFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::menuscreens::postgameOnFrame>(app, menu);
          });
    r.put(id::recordsFrame, 0x450f20, "recordsFrame",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::recordsOnFrame>(app); });
    r.put(id::setupFrame, 0x452f60, "setupFrame",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::setupOnFrame>(app); });
    r.put(id::showcaseFrame, 0x4537d0, "showcaseFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::showcase::showcaseFrame>(app, menu);
          });
    r.put(id::slidesFrame, 0x453ef0, "slidesFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::showcase::slidesFrame>(app, menu);
          });
    r.put(id::historyFrame, 0x454310, "historyFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::showcase::historyFrame>(app, menu);
          });
    r.put(id::compare2Frame, 0x454660, "compare2Frame",
          [](App* app, u32) -> u32 { return run<frontend::showcase::compare2Frame>(app); });
    r.put(id::compareFrame, 0x454690, "compareFrame",
          [](App* app, u32) -> u32 { return run<frontend::showcase::compareFrame>(app); });
    r.put(id::interiorFrame, 0x454d40, "interiorFrame",
          [](App*, u32) -> u32 { return 0; });
    r.put(id::mainFrame, 0x45cff0, "mainFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::mainmenu::mainFrame>(app, menu);
          });
    r.put(id::mainspltFrame, 0x45d300, "mainspltFrame",
          [](App* app, u32 menu) -> u32 {
              return run<frontend::mainmenu::splitFrame>(app, menu);
          });

    // An item as its screen opens (+0x24; the widgets' templates).
    r.put(id::recordsShow, 0x450770, "recordsShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuawards::recordsSheetLoad>(app, item);
          });
    r.put(id::compareShow, 0x454bf0, "compareShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuawards::carCompareLoadArt>(app, item);
          });
    r.put(id::compassShow, 0x457680, "compassShow",
          [](App* app, u32) -> u32 { return run<frontend::menuawards::dirPadLoadShapes>(app); });
    r.put(id::summaryShow, 0x46df90, "summaryShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::resultsTableShown>(app, item);
          });
    r.put(id::tournamentShow, 0x46ef90, "tournamentShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::standingsTableShown>(app, item);
          });
    r.put(id::copShow, 0x46fe30, "copShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::roundsTableShown>(app, item);
          });
    r.put(id::performanceShow, 0x470360, "performanceShow",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::headToHeadShown>(app, item);
          });

    // An item as its screen closes (+0x28; the widgets' templates).
    r.put(id::recordsHide, 0x450950, "recordsHide",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuawards::recordsSheetSave>(app, item);
          });
    r.put(id::compassHide, 0x457670, "compassHide",
          [](App* app, u32 item) -> u32 {
              run<frontend::menuawards::dirPadNothing>(app); return item;
          });
    r.put(id::hudItemHide, 0x45cb50, "hudItemHide",
          [](App* app, u32 item) -> u32 {
              run<frontend::menuresults::hudElementHidden>(app); return item;
          });
    r.put(id::summaryHide, 0x46e0b0, "summaryHide",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::resultsTablePass>(app, item);
          });
    r.put(id::tournamentHide, 0x46f0a0, "tournamentHide",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::standingsTablePass>(app, item);
          });
    r.put(id::copHide, 0x46fee0, "copHide",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::roundsTablePass>(app, item);
          });
    r.put(id::performanceHide, 0x470390, "performanceHide",
          [](App* app, u32 item) -> u32 {
              run<frontend::menuresults::headToHeadPass>(app); return item;
          });

    // An item drawn (+0x2c; the widgets' templates, then the screens' code).
    r.put(id::awardsSpeakDraw, 0x44ed30, "awardsSpeakDraw",
          [](App* app, u32, u32) -> u32 {
              return run<frontend::menuawards::awardsSpeakForSheet>(app);
          });
    r.put(id::recordsDraw, 0x44fc70, "recordsDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::menuawards::recordsSheetDraw>(app, item, selected);
          });
    r.put(id::compareDraw, 0x4549c0, "compareDraw",
          [](App* app, u32 item, u32) -> u32 {
              return run<frontend::menuawards::carCompareDraw>(app, item);
          });
    r.put(id::compassDraw, 0x457460, "compassDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::menuawards::dirPadDraw>(app, item, selected);
          });
    r.put(id::hudItemDraw, 0x45bcb0, "hudItemDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::menustart::drawElement>(app, item, selected);
          });
    r.put(id::summaryDraw, 0x46d3c0, "summaryDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::menuresults::resultsTableDraw>(app, item, selected);
          });
    r.put(id::tournamentDraw, 0x46e690, "tournamentDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::menuresults::standingsTableDraw>(app, item, selected);
          });
    r.put(id::copDraw, 0x46f510, "copDraw",
          [](App* app, u32 item, u32 selected) -> u32 {
              return run<frontend::menuresults::roundsTableDraw>(app, item, selected);
          });
    r.put(id::performanceDraw, 0x4703a0, "performanceDraw",
          [](App* app, u32 item, u32) -> u32 {
              return run<frontend::menuresults::headToHeadDraw>(app, item);
          });

    // A key for an item (+0x30; the widgets' templates, then the screens' code).
    r.put(id::recordsKey, 0x450a90, "recordsKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::menuawards::recordsSheetKey>(app, item, menu, key);
          });
    r.put(id::compassKey, 0x4575a0, "compassKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::menuawards::dirPadKey>(app, item, menu, key);
          });
    r.put(id::hudItemKey, 0x45bd20, "hudItemKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::menustart::elementKey>(app, item, menu, uint16_t(key));
          });
    r.put(id::summaryKey, 0x46e270, "summaryKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::menuresults::resultsTableKey>(app, item, menu, key);
          });
    r.put(id::tournamentKey, 0x46f200, "tournamentKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::menuresults::standingsTableKey>(app, item, menu, key);
          });
    r.put(id::copKey, 0x470040, "copKey",
          [](App* app, u32 item, u32 menu, u32 key) -> u32 {
              return run<frontend::menuresults::roundsTableKey>(app, item, menu, key);
          });

    // An item laid out, its screen up (+0x34; the widgets' templates).
    r.put(id::recordsShown, 0x450970, "recordsShown",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuawards::recordsSheetLayout>(app, item);
          });
    r.put(id::compassShown, 0x457630, "compassShown",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuawards::dirPadLayout>(app, item);
          });
    r.put(id::hudItemShown, 0x45c9d0, "hudItemShown",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menustart::elementToRecord>(app, item);
          });
    r.put(id::summaryShown, 0x46e0d0, "summaryShown",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::resultsTableLayout>(app, item);
          });
    r.put(id::tournamentShown, 0x46f0c0, "tournamentShown",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::standingsTableLayout>(app, item);
          });
    r.put(id::copShown, 0x46ff00, "copShown",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::roundsTableLayout>(app, item);
          });

    // An item's every pass (+0x38; the widgets' templates; 3 or 4 ends the pass).
    r.put(id::recordsPass, 0x450e30, "recordsPass",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuawards::recordsSheetIdle>(app, item);
          });
    r.put(id::compassPass, 0x457620, "compassPass",
          [](App* app, u32) -> u32 { return run<frontend::menuawards::dirPadAnswer>(app); });
    r.put(id::hudItemPass, 0x45b940, "hudItemPass",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menustart::pickResizeCursor>(app, item);
          });
    r.put(id::summaryPass, 0x46e640, "summaryPass",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::resultsTableHidden>(app, item);
          });
    r.put(id::tournamentPass, 0x46f4c0, "tournamentPass",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::standingsTableHidden>(app, item);
          });
    r.put(id::copPass, 0x470340, "copPass",
          [](App* app, u32 item) -> u32 {
              return run<frontend::menuresults::roundsTableHidden>(app, item);
          });

    // A button pressed (ButtonItem::onClick +0x64; the screens' code).
    r.put(id::tcpClicked, 0x43fe50, "tcpClicked",
          [](App* app, u32) -> u32 { return run<frontend::connect::tcpClicked>(app); });
    r.put(id::createGameClicked, 0x440040, "createGameClicked",
          [](App* app, u32) -> u32 { return run<frontend::connect::createGameClicked>(app); });
    r.put(id::refreshClicked, 0x4400b0, "refreshClicked",
          [](App* app, u32) -> u32 { return run<frontend::connect::refreshClicked>(app); });
    r.put(id::multiBackClicked, 0x4400d0, "multiBackClicked",
          [](App* app, u32) -> u32 { return run<frontend::mainmenu::multiBack>(app); });
    r.put(id::creditsNextPage, 0x442370, "creditsNextPage",
          [](App* app, u32 button) -> u32 {
              return run<frontend::menuscreens::creditsNextPage>(app, button);
          });
    r.put(id::creditsPreviousPage, 0x4423e0, "creditsPreviousPage",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::creditsPreviousPage>(app); });
    r.put(id::loadSaveShowTournaments, 0x446ad0, "loadSaveShowTournaments",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::loadSaveShowTournaments>(app);
          });
    r.put(id::loadSaveShowKnockouts, 0x446b10, "loadSaveShowKnockouts",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::loadSaveShowKnockouts>(app); });
    r.put(id::loadSaveShowReplays, 0x446b60, "loadSaveShowReplays",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::loadSaveShowReplays>(app); });
    r.put(id::loadSaveShowGhosts, 0x446ba0, "loadSaveShowGhosts",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::loadSaveShowGhosts>(app); });
    r.put(id::loadSaveLoadNow, 0x446c50, "loadSaveLoadNow",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::loadSaveLoadNow>(app); });
    r.put(id::loadSaveDeleteClicked, 0x447030, "loadSaveDeleteClicked",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::loadSaveDeleteClicked>(app); });
    r.put(id::postgameSaveKnockoutClicked, 0x44e460, "postgameSaveKnockoutClicked",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::postgameSaveKnockoutClicked>(app);
          });
    r.put(id::postgameSaveTournamentClicked, 0x44e480, "postgameSaveTournamentClicked",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::postgameSaveTournamentClicked>(app);
          });
    r.put(id::postgameSaveGhostClicked, 0x44e4a0, "postgameSaveGhostClicked",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::postgameSaveGhostClicked>(app);
          });
    r.put(id::postgameMainMenuClicked, 0x44e5b0, "postgameMainMenuClicked",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::postgameMainMenuClicked>(app);
          });
    r.put(id::postgameNetworkMainMenuClicked, 0x44e600, "postgameNetworkMainMenuClicked",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::postgameNetworkMainMenuClicked>(app);
          });
    r.put(id::postgameQuitClicked, 0x44e690, "postgameQuitClicked",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::postgameQuitClicked>(app); });
    r.put(id::postgameSaveReplayClicked, 0x44e6a0, "postgameSaveReplayClicked",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::postgameSaveReplayClicked>(app);
          });
    r.put(id::postgameCannotSaveReplay, 0x44e6c0, "postgameCannotSaveReplay",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::postgameCannotSaveReplay>(app);
          });
    r.put(id::postgameViewReplayClicked, 0x44e710, "postgameViewReplayClicked",
          [](App* app, u32) -> u32 {
              return run<frontend::menuscreens::postgameViewReplayClicked>(app);
          });
    r.put(id::postgameToggleSheets, 0x44e7a0, "postgameToggleSheets",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::postgameToggleSheets>(app); });
    r.put(id::recordsDeleteClicked, 0x450eb0, "recordsDeleteClicked",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::recordsDeleteClicked>(app); });
    r.put(id::setupTwoPlayersClicked, 0x452d40, "setupTwoPlayersClicked",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::setupTwoPlayersClicked>(app); });
    r.put(id::setupWebSiteClicked, 0x452e60, "setupWebSiteClicked",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::setupWebSiteClicked>(app); });
    r.put(id::setupOnePlayerClicked, 0x452f20, "setupOnePlayerClicked",
          [](App* app, u32) -> u32 { return run<frontend::menuscreens::setupOnePlayerClicked>(app); });
    r.put(id::nextSlideClicked, 0x453840, "nextSlideClicked",
          [](App* app, u32) -> u32 { return run<frontend::showcase::nextSlide>(app); });
    r.put(id::previousSlideClicked, 0x453860, "previousSlideClicked",
          [](App* app, u32) -> u32 { return run<frontend::showcase::previousSlide>(app); });
    r.put(id::credits1NextClicked, 0x454e40, "credits1NextClicked",
          [](App* app, u32 button) -> u32 {
              return run<frontend::menuscreens::credits1NextClicked>(app, button);
          });
    r.put(id::playerNameClicked, 0x45cef0, "playerNameClicked",
          [](App* app, u32) -> u32 { return run<frontend::mainmenu::playerName>(app); });
    r.put(id::player2NameClicked, 0x45cf70, "player2NameClicked",
          [](App* app, u32) -> u32 { return run<frontend::mainmenu::player2Name>(app); });

    // Drawn over a rectangle (RectItem::over +0x54; the screens' code).
    r.put(id::loadSaveDescriptionOver, 0x4470e0, "loadSaveDescriptionOver",
          [](App* app, u32 rect) -> u32 {
              return run<frontend::menuscreens::loadSaveDrawDescription>(app, rect);
          });

    // A select list's line chosen (SelectItem::told +0x74; the screens' code).
    r.put(id::loadSaveSelectionTold, 0x4471a0, "loadSaveSelectionTold",
          [](App* app, u32 list, u32 line) -> u32 {
              return run<frontend::menuscreens::loadSaveSelectionMoved>(app, list, line);
          });

    // A slider moved (SliderItem::changed +0x78; the screens' code, frontend::glue::sliderSetOnMove).
    r.put(id::interiorZoomMoved, 0x454cf0, "interiorZoomMoved",
          [](App* app, u32 slider) -> u32 {
              return run<frontend::showcase::zoomMoved>(app, slider);
          });

    // A dialog answered (0x558b18; handed to the dialog openers by the screens' code).
    r.put(id::gameNameAnswered, 0x43f640, "gameNameAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::gameNameAnswer>(app, answer, keepUp);
          });
    r.put(id::addressAnswered, 0x43f680, "addressAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::addressAnswer>(app, answer, keepUp);
          });
    r.put(id::tcpAnswered, 0x43f760, "tcpAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::tcpAnswer>(app, answer, keepUp);
          });
    r.put(id::protocolListAnswered, 0x43f7e0, "protocolListAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::protocolListAnswer>(app, answer, keepUp);
          });
    r.put(id::serialAnswered, 0x43f960, "serialAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::serialAnswer>(app, answer, keepUp);
          });
    r.put(id::phoneAnswered, 0x43fa00, "phoneAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::phoneAnswer>(app, answer, keepUp);
          });
    r.put(id::modemAnswered, 0x43faf0, "modemAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::modemAnswer>(app, answer, keepUp);
          });
    r.put(id::raceNetMissingAnswered, 0x43fc20, "raceNetMissingAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::raceNetMissingAnswer>(app, answer, keepUp);
          });
    r.put(id::raceNetAnswered, 0x43fc50, "raceNetAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::connect::raceNetAnswer>(app, answer, keepUp);
          });
    r.put(id::multiLeaveAnswered, 0x43fcb0, "multiLeaveAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::mainmenu::multiLeaveAnswer>(app, answer, keepUp);
          });
    r.put(id::loadSaveDeleteAnswered, 0x446ff0, "loadSaveDeleteAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::menuscreens::loadSaveDeleteAnswered>(app, answer, keepUp);
          });
    r.put(id::postgameLeaveAnswered, 0x44e510, "postgameLeaveAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::menuscreens::postgameLeaveAnswered>(app, answer, keepUp);
          });
    r.put(id::recordsDeleteAnswered, 0x450e50, "recordsDeleteAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::menuscreens::recordsDeleteAnswered>(app, answer, keepUp);
          });
    r.put(id::setupRaceAnswered, 0x452ac0, "setupRaceAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::menuscreens::setupRaceAnswered>(app, answer, keepUp);
          });
    r.put(id::setupWebSiteRefused, 0x452d80, "setupWebSiteRefused",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::menuscreens::setupWebSiteRefused>(app, answer, keepUp);
          });
    r.put(id::setupWebSiteAnswered, 0x452de0, "setupWebSiteAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::menuscreens::setupWebSiteAnswered>(app, answer, keepUp);
          });
    r.put(id::playerNameAnswered, 0x45cdd0, "playerNameAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::mainmenu::playerNameAnswer>(app, answer, keepUp);
          });
    r.put(id::player2NameAnswered, 0x45ce60, "player2NameAnswered",
          [](App* app, u32 answer, u32 keepUp) -> u32 {
              return run<frontend::mainmenu::player2NameAnswer>(app, answer, keepUp);
          });
}

}  // namespace menu
}  // namespace nfs3hp
