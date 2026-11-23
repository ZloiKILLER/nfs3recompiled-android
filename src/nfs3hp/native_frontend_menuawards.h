#ifndef NFS3HP_NATIVE_FRONTEND_MENUB_H
#define NFS3HP_NATIVE_FRONTEND_MENUB_H

#include "native_frontend.h"
#include "native_arena.h"
#include "menu_records.h"
#include <cstddef>

#include <string>

/* native_frontend_menuawards.cpp's typed functions (the menu loop's pass, the race's awards, the records'
 * tables and their sheet, text in a column, the codes, the showcase's car sheets, the race's
 * results as the menus keep them, the direction pad), which other files call as C++; the widgets'
 * handlers among them are run by ID (menu_handlers_screens2.cpp).  Its result is what the game's function leaves in eax, and a void one
 * leaves eax as it came. */
namespace nfs3hp
{
namespace frontend
{
namespace menuawards
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x44bdd0: a pass over the shown screen: its items drawn, a dialog's over them, the pointer on top.
void menuDrawPass(App* app);
// The game's 0x44be20: out of the menus, and any dialog closed.
void menuLeave(App* app);
// The game's 0x44e7d0: no one has won anything.
u32 awardsClear(App* app);
// The game's 0x44e7f0: an award to a player; the award back, edx left the player's offset.
void awardsGrant(App* app, u32 award, u32 player);
// The game's 0x44e820: what a player won in this race, by the kind of race.
void awardsForRace(App* app, u32 player);
// The game's 0x44ea60: the next line of this kind a player has won said, its flag spent.
u32 awardsSpeak(App* app, u32 kind);
// The game's 0x44ed30: the lines of the postgame sheet shown.
u32 awardsSpeakForSheet(App* app);
// The game's 0x44f6e0: qsort's: two records' places by the key asked for, then by the time; edx left the order.
u32 recordsCompare(App* app, u32 slotA, u32 slotB);
// The game's 0x44f830: the records' ranks by a key; the count ranked back.
u32 recordsSortBy(App* app, u32 key);
// The game's 0x44f8d0: how many records a track's list has, for a class of laps.
u32 recordsCount(App* app, u32 track, u32 lapsClass);
// The game's 0x44f910: the record at a rank, or 0.
u32 recordByRank(App* app, u32 rank);
// The game's 0x44f960: whether a time gets into the chosen list.
u32 recordsTimeQualifies(App* app, u32 time);
// The game's 0x44f9b0: no record of any track or laps is this race's any more.
u32 recordsClearMarks(App* app);
// The game's 0x44fa10: a record (by value on the stack; newRecord where it is) into the chosen list, its ranks written.
u32 recordsInsert(App* app, u32 newRecord);
// The game's 0x44fb20: whether the holder of the best lap is this race's.
u32 recordsHolderMark(App* app);
// The game's 0x44fb30: a new holder of the best lap; ecx left with the mark.
u32 recordsSetHolder(App* app, u32 driver, u32 line0, u32 line1, u32 time, u32 mark);
// The game's 0x44fc00: the RECORDS sheet's mark on the column it is sorted by.
u32 recordsSheetSortMark(App* app, u32 item);
// The game's 0x44fc70: the RECORDS sheet drawn, on every pass.
u32 recordsSheetDraw(App* app, u32 item, u32 hovering);
// The game's 0x450770: the RECORDS sheet as its screen opens.
void recordsSheetLoad(App* app, u32 item);
// The game's 0x450950: the RECORDS sheet's records saved as the screen closes.
u32 recordsSheetSave(App* app, u32 item);
// The game's 0x450970: the RECORDS sheet's boxes, from its columns and where it has slid to.
void recordsSheetLayout(App* app, u32 item);
// The game's 0x450a90: the RECORDS sheet's keys; edx left the answer.
u32 recordsSheetKey(App* app, u32 item, u32 menu, u32 key);
// The game's 0x450e30: the RECORDS sheet's slot with nothing to do: 0.
u32 recordsSheetIdle(App* app, u32 item);
// The game's 0x450fe0: a participant's race into the chosen list and its best lap: which it got.
u32 recordsEnterResult(App* app, u32 found);
// The game's 0x4512f0: the players' races entered, and what they got turned into awards.
void recordsEnterPlayers(App* app);
// The game's 0x452090: a text cut to a width in a font, its end made "..." when cut.
void textFit(App* app, u32 text, u32 most, u32 font);
// The game's 0x452120: a copy of a text, fitted to a width, drawn.
void textDrawFitted(App* app, u32 text, u32 x, u32 y, u32 font, u32 align, u32 colour,
                     u32 most);
// The game's 0x452410: the screen's picture taken.
u32 menuCaptureScreen(App* app);
// The game's 0x452420: a key against a code: 1 when the code is done; ebx left at the next letter.
u32 cheatAdvance(App* app, u32 key, u32 progress, u32 code);
// The game's 0x4524e0: a key typed on any screen: "GO" and a track, and the codes.
u32 cheatKey(App* app, u32 key);
// The game's 0x4530c0: whether a car's showcase art exists.
u32 carArtExists(App* app, u32 car);
// The game's 0x4534d0: the screen left remembered for the car screen's way back.
u32 carViewRemember(App* app, u32 name);
// The game's 0x453940: a page of the showcase car's statistics.
u32 carStatsDraw(App* app);
// The game's 0x453f60: the showcase car's specifications, the one selected lit.
u32 carSpecsDraw(App* app);
// The game's 0x454730: whether a car is in the class shown.
u32 carPassesFilter(App* app, u32 car);
// The game's 0x454780: the list of the class's cars with a bar of the statistic chosen.
u32 carListDraw(App* app);
// The game's 0x4549c0: two cars' statistics compared.
u32 carCompareDraw(App* app, u32 item);
// The game's 0x454bf0: the comparison's bars' art loaded.
void carCompareLoadArt(App* app, u32 item);
// The game's 0x455020: whether a network player's car has dropped out of the results.
u32 resultsHiddenRemote(App* app, u32 car);
// The game's 0x455060: nothing: what a network game does more here (eax left as it came).
void resultsNetworkNothing(App* app);
// The game's 0x455070: a tournament's race scored.
void tournamentScore(App* app);
// The game's 0x455140: a knockout's round: the last still in is out.
void knockoutEliminate(App* app);
// The game's 0x455210: the race's finishers copied into a table of results.
void resultsCollectFinishers(App* app, u32 table, u32 count);
// The game's 0x455280: the race's cars with a lap result copied into a table of results.
void resultsCollectLaps(App* app, u32 table, u32 count);
// The game's 0x4552f0: the results settled: those out marked, the lapped timed, the places.
void resultsAssign(App* app);
// The game's 0x455410: the race's results made as the race ends.
void resultsBuild(App* app);
// The game's 0x455570: a participant's name into a buffer.
u32 resultsName(App* app, u32 found, u32 buffer);
// The game's 0x4555c0: a participant's place, in words, into a buffer.
u32 resultsPlaceText(App* app, u32 found, u32 buffer);
// The game's 0x455600: a participant's car's name into a buffer.
u32 resultsCarName(App* app, u32 found, u32 buffer);
// The game's 0x455660: the first line of a participant's car's text into a buffer.
u32 resultsCarLine0(App* app, u32 found, u32 buffer);
// The game's 0x4556c0: the second line of a participant's car's text into a buffer.
u32 resultsCarLine1(App* app, u32 found, u32 buffer);
// The game's 0x455720: a participant's top speed written out into a buffer.
u32 resultsTopSpeedText(App* app, u32 found, u32 buffer);
// textDrawFitted of a host text.
namespace host
{
void textDrawFitted(App* app, const char* text, u32 x, u32 y, u32 font, u32 align, u32 colour,
                   u32 most);
}  // namespace host
// The same six texts as host strings: what each writes into its buffer.
std::string resultsName(App* app, u32 found);
std::string resultsPlaceText(App* app, u32 found);
std::string resultsCarName(App* app, u32 found);
std::string resultsCarLine0(App* app, u32 found);
std::string resultsCarLine1(App* app, u32 found);
std::string resultsTopSpeedText(App* app, u32 found);
// The game's 0x457270: the direction pad's arrow the pointer is on, or -1.
u32 dirPadUnderPointer(App* app);
// The game's 0x4572d0: whether the pointer is on the direction pad's centre.
u32 dirPadCentreUnderPointer(App* app);
// The game's 0x457340: an arrow chosen: the direction it stands for handed on.
u32 dirPadChoose(App* app, u32 arrow);
// The game's 0x457460: the direction pad drawn.
u32 dirPadDraw(App* app, u32 item, u32 active);
// The game's 0x4575a0: the direction pad's keys.
u32 dirPadKey(App* app, u32 item, u32 menu, u32 key);
// The game's 0x457620: the direction pad's slot that always answers -3.
u32 dirPadAnswer(App* app);
// The game's 0x457630: the direction pad's box round the item.
u32 dirPadLayout(App* app, u32 item);
// The game's 0x457670: the direction pad's slot with nothing in it (eax left as it came).
void dirPadNothing(App* app);
// The game's 0x457680: the direction pad's shapes by name.
void dirPadLoadShapes(App* app);

/* The RECORDS sheet's widget (0x18, menu::kRecords), its item's own fields after the head (the postgame
 * screen lays it out too, native_frontend_menuscreens.cpp). */

/* A box as the sheet keeps its columns' and arrows' (and as the items' head keeps the pointer's,
 * boxTop..boxHeight). */
struct SheetBox
{
    std::int16_t top;     // 0x00
    std::int16_t left;    // 0x02
    std::int16_t width;   // 0x04
    std::int16_t height;  // 0x06
};
static_assert(sizeof(SheetBox) == 8, "a sheet's box is 8 bytes");

constexpr u32 kSheetColumns = 6;

/* The RECORDS sheet: its columns' widths, its rows' height and how many rows (from the .MNU); the
 * boxes of its columns (their headers) and of its two arrows; its columns' titles (the language's);
 * the track and laps' class it shows; its arrows' shapes, lit and not, and the sort mark's; the
 * first row shown (the scroll); the column it is sorted by (1 to 6); its slide (0 at rest, 1 coming
 * in, 2 going out, 3 out) and where it has slid to.  Its head's box (boxTop..boxHeight) is the
 * header's: its height the whole sheet's. */
struct RecordsSheetItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int16_t columnWidths[kSheetColumns];  // 0x3c
    std::int16_t rowHeight;                    // 0x48
    std::int16_t rows;                         // 0x4a
    SheetBox columnBoxes[kSheetColumns];       // 0x4c
    SheetBox upBox;                            // 0x7c
    SheetBox downBox;                          // 0x84
    u32 titles[kSheetColumns];                 // 0x8c: char*
    std::int16_t shownTrack;                   // 0xa4
    std::int16_t shownLapsClass;               // 0xa6
    std::int16_t upShape;                      // 0xa8
    std::int16_t downShape;                    // 0xaa
    std::int16_t upLitShape;                   // 0xac
    std::int16_t downLitShape;                 // 0xae
    std::int16_t sortMarkShape;                // 0xb0
    std::int16_t sortUpShape;                  // 0xb2
    std::int16_t firstRow;                     // 0xb4
    std::int16_t sortKey;                      // 0xb6
    std::int16_t slide;                        // 0xb8
    std::int16_t slideX;                       // 0xba
};
static_assert(sizeof(RecordsSheetItem) == menu::kItemSize, "the RECORDS sheet is a whole item");
static_assert(offsetof(RecordsSheetItem, columnWidths) == 0x3c && offsetof(RecordsSheetItem, rows) == 0x4a,
              "the sheet's columns and rows");
static_assert(offsetof(RecordsSheetItem, columnBoxes) == 0x4c && offsetof(RecordsSheetItem, upBox) == 0x7c
                  && offsetof(RecordsSheetItem, downBox) == 0x84,
              "the sheet's boxes");
static_assert(offsetof(RecordsSheetItem, titles) == 0x8c && offsetof(RecordsSheetItem, shownTrack) == 0xa4,
              "the sheet's titles");
static_assert(offsetof(RecordsSheetItem, upShape) == 0xa8 && offsetof(RecordsSheetItem, sortUpShape) == 0xb2,
              "the sheet's shapes");
static_assert(offsetof(RecordsSheetItem, firstRow) == 0xb4 && offsetof(RecordsSheetItem, slideX) == 0xba,
              "the sheet's scroll and slide");
static_assert(offsetof(RecordsSheetItem, boxTop) == 0x1a && offsetof(RecordsSheetItem, boxHeight) == 0x20,
              "the sheet's header box");

}  // namespace menuawards
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
