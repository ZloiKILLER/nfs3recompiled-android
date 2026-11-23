#ifndef NFS3HP_NATIVE_FRONTEND_MENUC_H
#define NFS3HP_NATIVE_FRONTEND_MENUC_H

#include "native_frontend.h"
#include "native_arena.h"
#include "menu_records.h"
#include <cstddef>

/* native_frontend_menuresults.cpp's typed functions (the results tables after a race, the menus' art, the
 * title and the front end's ends), called as C++: the widgets' handlers by their IDs
 * (menu_handlers_screens2.cpp), the rest by the files that need them.  Its result is what the game's function leaves in eax, and
 * a void one leaves eax as it came. */
namespace nfs3hp
{
namespace frontend
{
namespace menuresults
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x45cb50: the HUD editor's element, hidden: nothing to do (eax left as it came).
void hudElementHidden(App* app);
// The game's 0x460760: the buttons' pulse from its brightest again (eax left as it came).
void resetButtonPulse(App* app);
// The game's 0x4654c0: the two values kept in the slots at 0x678954; the first back.
u32 setSliderComponents(App* app, u32 first, u32 second);
// The game's 0x465d60: no chrome, no glow (eax left as it came).
void clearMenuArtSlots(App* app);
// The game's 0x465d80: the chrome and the glow from the screen's art.
u32 loadMenuArtSlots(App* app, u32 art);
// The game's 0x46cce0: "sort by" and an arrow over a column's title (its box, then the arrow's shape).
u32 drawColumnSortMark(App* app, u32 topLeft, u32 widthHeight, u32 shape);
// The game's 0x46cdc0: the mark over the results' sorted column; edx left the column.
u32 resultsSortMark(App* app, u32 item);
// The game's 0x46cdf0: the column of a row under the pointer, for its popups: 1, 2 or 0.
u32 resultsPopupColumn(App* app, u32 item);
// The game's 0x46d180: the popup of a racer's lap times over the row under the pointer.
u32 resultsLapTimesPopup(App* app, u32 item);
// The game's 0x46d3c0: the results table drawn; edx left 0.
u32 resultsTableDraw(App* app, u32 item, u32 pointing);
// The game's 0x46df90: the results as their screen opens: sorted by place, the player's row in view.
void resultsTableShown(App* app, u32 item);
// The game's 0x46e0b0: the results' every pass: whether they are shown.
u32 resultsTablePass(App* app, u32 item);
// The game's 0x46e0d0: the results' boxes as the table stands now.
void resultsTableLayout(App* app, u32 item);
// The game's 0x46e270: the results' keys: 2 when one was used (edx too, ebx where it got to).
u32 resultsTableKey(App* app, u32 item, u32 menu, u32 key);
// The game's 0x46e640: the results hidden: 0.
u32 resultsTableHidden(App* app, u32 item);
// The game's 0x46e660: the mark over the standings' sorted column; edx left the column.
u32 standingsSortMark(App* app, u32 item);
// The game's 0x46e690: the standings table drawn; edx left 0.
u32 standingsTableDraw(App* app, u32 item, u32 pointing);
// The game's 0x46ef90: the standings as their screen opens.
void standingsTableShown(App* app, u32 item);
// The game's 0x46f0a0: the standings' every pass: whether they are shown.
u32 standingsTablePass(App* app, u32 item);
// The game's 0x46f0c0: the standings' boxes as the table stands now.
void standingsTableLayout(App* app, u32 item);
// The game's 0x46f200: the standings' keys.
u32 standingsTableKey(App* app, u32 item, u32 menu, u32 key);
// The game's 0x46f4c0: the standings hidden: 0.
u32 standingsTableHidden(App* app, u32 item);
// The game's 0x46f4e0: the mark over the rounds' sorted column; edx left the column.
u32 roundsSortMark(App* app, u32 item);
// The game's 0x46f510: the rounds table drawn; edx left 0.
u32 roundsTableDraw(App* app, u32 item, u32 pointing);
// The game's 0x46fe30: the rounds as their screen opens.
void roundsTableShown(App* app, u32 item);
// The game's 0x46fee0: the rounds' every pass: whether they are shown.
u32 roundsTablePass(App* app, u32 item);
// The game's 0x46ff00: the rounds' boxes as the table stands now.
void roundsTableLayout(App* app, u32 item);
// The game's 0x470040: the rounds' keys.
u32 roundsTableKey(App* app, u32 item, u32 menu, u32 key);
// The game's 0x470340: the rounds hidden: 0.
u32 roundsTableHidden(App* app, u32 item);
// The game's 0x470360: the players side by side: where the table stands, the first time.
void headToHeadShown(App* app, u32 item);
// The game's 0x470390: the side by side table's pass: nothing to do (eax left as it came).
void headToHeadPass(App* app);
// The game's 0x4703a0: the players side by side drawn; edx left 0.
u32 headToHeadDraw(App* app, u32 item);
// The game's 0x472f20: the title's picture, in the language's.
u32 titleDraw(App* app);
// The game's 0x472fc0: the title on the screen until a key, or until its time is up.
u32 titleWait(App* app);
// The game's 0x473010: a comparison with the intro's flag, for no one (eax left as it came).
void skipIntroCompare(App* app);
// The game's 0x473020: into the menus: the input's mode kept, the sound and the screens taken up.
u32 menusEnter(App* app);
// The game's 0x473080: out of the menus, all of it undone.
u32 menusLeave(App* app);
// The game's 0x4732b0: the screens after a race: the menu loop on postgame, its answer.
u32 postgameRun(App* app);
// The game's 0x477c00: the flag at 0x55d000 down: 0.
u32 clearLoadFlag(App* app);

/* The tables' widgets: their items' own fields after the head (menu_records.h); the postgame screen
 * lays them out too (native_frontend_menuscreens.cpp). */

#pragma pack(push, 1)

/* A box an item keeps for the pointer: top, left, width, height, as the head's own (boxTop..). */
struct Box
{
    std::int16_t top, left, width, height;
};
static_assert(sizeof(Box) == 8, "a box is four words");

/* A table's six shapes, by their places: the arrows up and down, the same under the pointer, the sort
 * mark's (the down arrow's art), and the up arrow's art once more, named and never drawn. */
enum TableShape { kShapeUp = 0, kShapeDown = 1, kShapeUpLit = 2, kShapeDownLit = 3, kShapeSortMark = 4 };

/* The results (widget 0x17, "summary"): its four columns' widths, its rows' height and how many it shows
 * at once, a box for each column's title, the arrows' boxes, its shapes, the first racer shown, the column
 * it is sorted by, how it slides (SlideState) and where it stands while it does. */
struct ResultsItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int16_t widths[4];   // 0x3c
    std::int16_t rowHeight;   // 0x44
    std::int16_t rows;        // 0x46
    Box boxes[4];             // 0x48
    Box up, down;             // 0x68, 0x70
    std::int16_t shapes[6];   // 0x78: TableShape
    std::int16_t scroll;      // 0x84
    std::int16_t sort;        // 0x86
    std::int16_t slide;       // 0x88
    std::int16_t slideX;      // 0x8a
    std::uint8_t tail[0xbc - 0x8c];
};
static_assert(sizeof(ResultsItem) == 0xbc, "an item is 0xbc bytes");
static_assert(offsetof(ResultsItem, widths) == 0x3c && offsetof(ResultsItem, rowHeight) == 0x44
                  && offsetof(ResultsItem, boxes) == 0x48 && offsetof(ResultsItem, up) == 0x68
                  && offsetof(ResultsItem, down) == 0x70 && offsetof(ResultsItem, shapes) == 0x78
                  && offsetof(ResultsItem, scroll) == 0x84 && offsetof(ResultsItem, slideX) == 0x8a,
              "the results' fields");

/* The standings and the rounds (widgets 0x19, "tourny", and 0x1a, "cop"): the same with three columns. */
struct StandingsItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int16_t widths[3];   // 0x3c
    std::int16_t rowHeight;   // 0x42
    std::int16_t rows;        // 0x44
    Box boxes[3];             // 0x46
    Box up, down;             // 0x5e, 0x66
    std::int16_t shapes[6];   // 0x6e: TableShape
    std::int16_t scroll;      // 0x7a
    std::int16_t sort;        // 0x7c
    std::int16_t slide;       // 0x7e
    std::int16_t slideX;      // 0x80
    std::uint8_t tail[0xbc - 0x82];
};
static_assert(sizeof(StandingsItem) == 0xbc, "an item is 0xbc bytes");
static_assert(offsetof(StandingsItem, widths) == 0x3c && offsetof(StandingsItem, rowHeight) == 0x42
                  && offsetof(StandingsItem, boxes) == 0x46 && offsetof(StandingsItem, up) == 0x5e
                  && offsetof(StandingsItem, down) == 0x66 && offsetof(StandingsItem, shapes) == 0x6e
                  && offsetof(StandingsItem, scroll) == 0x7a && offsetof(StandingsItem, slideX) == 0x80,
              "the standings' fields");

/* The players side by side (widget 0x1b, "performance"): the titles' column's width and a player's, the
 * rows' height, the five rows' titles (char*, the second for a speedometer of kind 3 or 4), how it slides
 * and where it stands while it does. */
struct SideBySideItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int16_t widths[3];   // 0x3c: the titles', the first player's, the second's
    std::int16_t rowHeight;   // 0x42
    u32 titles[5][2];         // 0x44
    std::int16_t slide;       // 0x6c
    std::int16_t slideX;      // 0x6e
    std::uint8_t tail[0xbc - 0x70];
};
static_assert(sizeof(SideBySideItem) == 0xbc, "an item is 0xbc bytes");
static_assert(offsetof(SideBySideItem, rowHeight) == 0x42 && offsetof(SideBySideItem, titles) == 0x44
                  && offsetof(SideBySideItem, slide) == 0x6c && offsetof(SideBySideItem, slideX) == 0x6e,
              "the side by side's fields");

#pragma pack(pop)

}  // namespace menuresults
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
