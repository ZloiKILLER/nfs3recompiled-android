#include "native_frontend_menuresults.h"
#include "native_load_saves.h"
#include "crt.h"
#include "native_frontend_menuawards.h"
#include "game_settings.h"
#include "menu_records.h"
#include "native_collide.h"
#include "native_ea_memory.h"
#include "native_ea_threads.h"
#include "native_frontend.h"
#include "native_frontend_connect.h"
#include "native_frontend_draw.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_glue.h"
#include "native_frontend_loop.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_menupointer.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_menuscreens.h"
#include "native_frontend_screen.h"
#include "native_frontend_appfiles.h"
#include "native_graphics.h"
#include "port.h"
#include "port_draw2d.h"
#include "port_fields.h"
#include "port_loop.h"
#include "port_shapes.h"
#include "port_sound_effects.h"
#include "port_sound_music.h"
#include "port_sound_racesetup.h"
#include "port_sound_speech.h"
#include "port_text.h"
#include "port_view.h"
#include <nfs3hp.h>
#include <lib/timer.h>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <string>

/* What the menus lean on past their screens' handlers, decompiled:
 *
 *   the results tables   the widgets of the screens after a race: the race's
 *                        results with a column to sort by (type 0x17, 0x46d3c0
 *                        and its handlers), two lists of three columns (types
 *                        0x19 and 0x1a, 0x46e690 and 0x46f510, here the
 *                        standings and the rounds, from what they print) and the
 *                        players side by side (type 0x1b, 0x4703a0), which keep
 *                        their state in their items;
 *   the menu art         the chrome and the glow of the buttons (0x465d80);
 *   the front end's ends the title's art and its wait (0x472f20, 0x472fc0),
 *                        going in and coming out of the menus (0x473020,
 *                        0x473080) and the screens after a race (0x4732b0).
 *
 * Each function a typed core in frontend::menuresults (native_frontend_menuresults.h), called as C++: the
 * handlers by their IDs (menu_handlers_screens2.cpp), the rest by the files that need them.  Their
 * locals are C++'s, their texts host strings; the tables' items are read through their widgets'
 * records (below).  A core of the menu files is called as C++, and the port's and the libraries' too. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using nfs::u32;
using App = nfs::App;

// The menu engine's.
constexpr u32 kPointerX = 0x55e5e4;
constexpr u32 kPointerY = 0x55e5e8;
constexpr std::uint32_t kClick = 1, kClickVolume = 0x7f;

// Text and drawing.
constexpr std::uint32_t kFont = 0x12;

// The alignments the menus' text takes.
constexpr std::uint32_t kAlignLeft = 3, kAlignRight = 4, kAlignCentre = 5;

// Their colours.
constexpr std::uint32_t kGold = 0xffd59428, kBlue = 0xff0000aa, kBlack = 0xff000000;
constexpr std::uint32_t kRowText = 0xff649dfd, kPlayerText = 0x00ffe440, kHotText = 0x00ffe440;
constexpr std::uint32_t kDimmedText = 0x00004a96, kOutText = 0x00800000;
constexpr std::uint32_t kHotFrame = 0xffffe440;
constexpr std::uint32_t kBestLap = 0xffff0000, kOtherLap = 0xff007fff;

// The results, as the screens after a race read them.
constexpr u32 kResultsCount = 0x677d30;      // the racers
constexpr u32 kRoundsCount = 0x677d34;
constexpr u32 kRacerStatus = 0x2c4;          // 2 and 4: did not finish
constexpr u32 kRacerPlayer = 0x1f0;
constexpr u32 kRacerLapsDone = 0x2c8;
constexpr u32 kRacerTime = 0x238;
constexpr u32 kRacerLaps = 0x240;            // the time of each lap
constexpr u32 kRacerRoundsDone = 0x2cc;
constexpr u32 kRacerRoundsTime = 0x2d4;
constexpr std::uint32_t kStatusOut = 2, kStatusWrecked = 4;

constexpr std::uint32_t kRaceDuel = 3;

// The lines of text.
constexpr std::uint32_t kLineLaps = 0x193, kLineNoTime = 0xeb, kLineNoPlace = 0xed, kLineWrecked = 0xf5;
constexpr std::uint32_t kLineSortBy = 0x199, kLineLapTimes = 5, kLineWinner = 0x194;

// The game's formats.
constexpr u32 kFormatLapNumber = 0x53aeb4;   // "%d)"
constexpr u32 kFormatNumber = 0x53aeb8;      // "%d"
constexpr u32 kFormatOfTotal = 0x53aebc;     // "%d/%d"
constexpr u32 kFormatOfTotalAndName = 0x53aeec; // "%d/%d (%s)"
constexpr u32 kNoValue = 0x53aef8;

// The arrows' art.
constexpr u32 kArtUp = 0x53aec4, kArtDown = 0x53aecc, kArtUpHot = 0x53aed4, kArtDownHot = 0x53aedc;

// The tables slide in and out: 20 pixels a pass, out past the screen's edge.
constexpr int kSlideStep = 0x14;
constexpr int kSlidOut = 0x2a8;
enum SlideState { kSlideNone = 0, kSlideIn = 1, kSlideOut = 2, kSlideGone = 3 };

constexpr int kArrowSize = 0xc;

/* ---------------------------------------------------------------------------
 * The tables' widgets: their items' own fields, after the head (menu_records.h)
 * ------------------------------------------------------------------------- */

// The widget's record: native_frontend_menuresults.h.
using frontend::menuresults::Box;
using frontend::menuresults::TableShape;
using frontend::menuresults::kShapeUp;
using frontend::menuresults::kShapeDown;
using frontend::menuresults::kShapeUpLit;
using frontend::menuresults::kShapeDownLit;
using frontend::menuresults::kShapeSortMark;
using frontend::menuresults::ResultsItem;
using frontend::menuresults::StandingsItem;
using frontend::menuresults::SideBySideItem;

/* Half, towards zero. */
std::int32_t half(std::int32_t value)
{
    return (value - (value >> 31)) >> 1;
}

/* A field's word as the code reads it with a 16-bit load, unsigned; and a sum made in 32 bits stored back
 * in a word. */
std::uint32_t word(std::int16_t value)
{
    return std::uint16_t(value);
}

std::int16_t low16(u32 value)
{
    return std::int16_t(std::uint16_t(value));
}

std::int32_t smaller(std::int32_t a, std::int32_t b)
{
    return a < b ? a : b;
}

/* ---------------------------------------------------------------------------
 * Text and shapes
 * ------------------------------------------------------------------------- */

/* Line `number` of the language's text: its address in the game's memory. */
u32 line(App* app, std::uint32_t number)
{
    return u32(std::int32_t(port::text::host::lineText(app, std::int32_t(number))));
}

/* A text drawn in the menus' font at (x, y): what menuTextDrawn gives back. */
u32 drawText(App* app, const char* text, std::int32_t x, std::int32_t y, std::uint32_t align,
             std::uint32_t colour)
{
    return u32(std::int32_t(port::text::host::menuTextDrawn(app, text, x, y, kFont, std::int32_t(align), colour)));
}

/* The same for a text of the game's memory (a line of the language's, an item's), by its address. */
u32 drawGameText(App* app, u32 text, std::int32_t x, std::int32_t y, std::uint32_t align,
                 std::uint32_t colour)
{
    return drawText(app, arena::text(app, text), x, y, align, colour);
}

/* sprintf's text of one of the game's formats, on the host. */
std::string formatted(App* app, u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(app, format, words);
    return text;
}

u32 shapeNamed(App* app, u32 name)
{
    return u32(port::shapes::shapeNamed(app, name));
}

void drawShape(App* app, std::int32_t record, std::int32_t x, std::int32_t y)
{
    port::shapes::drawShapeOf(app, record, x, y);
}

u32 artTextures(App* app, u32 shape)
{
    return u32(port::shapes::artTexturesOf(app, shape, 0));
}

void click(App* app)
{
    port::playMenuEffectOf(app, kClick, kClickVolume);
}

/* ---- The texts other files make: menuawards's results' texts, menuwidgets's time, menuawards's fitted text, menuscreens's
 * ranks -- their host forms. ---- */

std::string nameText(App* app, u32 record)
{
    return frontend::menuawards::resultsName(app, record);
}

std::string carNameText(App* app, u32 record)
{
    return frontend::menuawards::resultsCarName(app, record);
}

std::string placeText(App* app, u32 record)
{
    return frontend::menuawards::resultsPlaceText(app, record);
}

std::string topSpeedText(App* app, u32 record)
{
    return frontend::menuawards::resultsTopSpeedText(app, record);
}

std::string carLineText(App* app, u32 record, int n)
{
    return n == 0 ? frontend::menuawards::resultsCarLine0(app, record) : frontend::menuawards::resultsCarLine1(app, record);
}

std::string timeText(App* app, u32 time)
{
    return frontend::menuwidgets::host::timeText(app, time);
}

/* A text fitted to `room` and drawn (menuawards's textDrawFitted). */
void drawFitted(App* app, const std::string& text, std::int32_t x, std::int32_t y,
                std::uint32_t align, std::uint32_t colour, std::int32_t room)
{
    frontend::menuawards::host::textDrawFitted(app, text.c_str(), u32(x), u32(y), kFont, align, colour, u32(room));
}

/* A participant's two ranks in the series (menuscreens's resultsParticipantRanks). */
struct Ranks
{
    u32 first, second;
};

Ranks participantRanks(App* app, u32 record)
{
    Ranks ranks{ 0, 0 };
    frontend::menuscreens::host::resultsParticipantRanks(app, record, ranks.first, ranks.second);
    return ranks;
}

/* The game's "%d (%s)" (0x53aee4) of a number and a host text, as sprintf makes it. */
std::string numberAndName(u32 number, const std::string& text)
{
    return std::to_string(std::int32_t(number)) + " (" + text + ")";
}

/* ---------------------------------------------------------------------------
 * A table on the screen
 * ------------------------------------------------------------------------- */

bool pointerIn(App* app, const Box& box)
{
    return frontend::glue::pointerInBoxOf(app, box.top, box.left, box.width, box.height) != 0;
}

/* A table, for its functions: the results (ResultsItem) or the standings and rounds (StandingsItem). */
template <class Widget>
class Table
{
public:
    Table(App* app, u32 item) : app(app), item(item), r(port::record<Widget>(app, item))
    {
    }

    bool shown() const { return frontend::loop::shownNow(app, item) != 0; }

    std::int32_t x() const { return r.slideX; }
    std::int32_t y() const { return r.y; }
    std::int32_t width(int column) const { return r.widths[column]; }
    std::int32_t rowHeight() const { return r.rowHeight; }
    std::int32_t rows() const { return r.rows; }
    std::int32_t scroll() const { return r.scroll; }
    std::uint16_t state() const { return std::uint16_t(r.slide); }
    const Box& box(int column) const { return r.boxes[column]; }

    /* The table a step further on its way in or out. */
    void slide() const
    {
        if (state() == kSlideOut)
        {
            const std::int16_t moved = low16(word(r.slideX) + kSlideStep);
            r.slideX = moved;
            if (moved >= kSlidOut)
            {
                r.slideX = kSlidOut;
                r.slide = kSlideGone;
            }
        }
        if (state() == kSlideIn)
        {
            r.slideX = low16(word(r.slideX) - kSlideStep);
            if (x() <= r.x)
            {
                r.slide = kSlideNone;
                r.slideX = r.x;
            }
        }
    }

    void shaded(std::int32_t bx, std::int32_t by, std::int32_t w, std::int32_t h, std::uint32_t c1, std::uint32_t c2,
                std::uint32_t c3, std::uint32_t c4) const
    {
        const std::uint32_t colours[] = { c1, c2, c3, c4 };
        port::draw2d::host::shadedBox(app, bx, by, w, h, colours);
    }

    void text(const char* string, std::int32_t tx, std::int32_t ty, std::uint32_t align, std::uint32_t colour) const
    {
        drawText(app, string, tx, ty, align, colour);
    }

    void text(const std::string& string, std::int32_t tx, std::int32_t ty, std::uint32_t align,
              std::uint32_t colour) const
    {
        drawText(app, string.c_str(), tx, ty, align, colour);
    }

    /* A line of the language's text. */
    void line(std::uint32_t number, std::int32_t tx, std::int32_t ty, std::uint32_t align, std::uint32_t colour) const
    {
        drawGameText(app, nfs3hp::line(app, number), tx, ty, align, colour);
    }

    void fitted(const std::string& string, std::int32_t tx, std::int32_t ty, std::uint32_t colour,
                std::int32_t room) const
    {
        drawFitted(app, string, tx, ty, kAlignLeft, colour, room);
    }

    /* The lines between the rows, then the columns'. */
    void rowLines(std::int32_t shownRows, std::int32_t tableWidth) const
    {
        std::int32_t lineY = y() + rowHeight();
        for (std::int32_t i = 0; i < shownRows; ++i)
        {
            shaded(x(), lineY, tableWidth, 1, kBlue, kGold, kGold, kBlue);
            lineY += rowHeight();
        }
    }

    void columnLines(std::int32_t height, int lines) const
    {
        std::int32_t lineX = x() + width(0);
        for (int column = 1; column <= lines; ++column)
        {
            shaded(lineX, y(), 1, height, kBlue, kBlue, kGold, kGold);
            if (column < lines)  // past the last line there may be no column
                lineX += width(column);
        }
    }

    /* A column's title: centred or a little in, framed and lit under the
     * pointer, where Enter sorts by it. */
    void title(int column, u32 string, std::uint32_t align, bool canPoint, bool dimmed, std::int32_t inset) const
    {
        const Box& at = box(column);
        const std::int32_t left = at.left;
        const std::int32_t titleX = align == kAlignCentre ? left + half(at.width) : left + 10;
        const std::int32_t titleY = half(at.height) + at.top - 5;
        const bool hot = canPoint && pointerIn(app, at);
        if (hot)
            port::draw2d::host::outline(app, left + inset, at.top, at.width - inset, at.height - inset,
                                                   kHotFrame);
        drawGameText(app, string, titleX, titleY, align, dimmed ? kDimmedText : hot ? kHotText : kGold);
    }

    /* The two arrows, while there are more racers than rows. */
    void arrows(std::int32_t count, std::int32_t upNudge) const
    {
        if (rows() >= count)
            return;
        if (r.scroll != 0)
            arrow(r.up, kShapeUp, upNudge);
        if (rows() + scroll() < count)
            arrow(r.down, kShapeDown, 0);
    }

    bool isThisPlayer(u32 record) const
    {
        const u32 player = arena::at(app, record + kRacerPlayer);
        return player == gameSettings(app).localPlayer || (gameSettings(app).playMode == 1 && player == 1);
    }

    /* The six shapes named, in their places. */
    void loadArrows() const
    {
        static constexpr u32 kShapes[] = { kArtUp, kArtDown, kArtUpHot, kArtDownHot, kArtDown, kArtUp };
        for (int i = 0; i < 6; ++i)
            r.shapes[i] = low16(shapeNamed(app, kShapes[i]));
    }

    /* Not yet placed: it stands where its item does. */
    void placeIfNew() const
    {
        if (r.slideX != 0)
            return;
        r.slide = kSlideNone;
        r.slideX = r.x;
    }

    /* Whoever is this player, scrolled into view. */
    void scrollToPlayer(std::int32_t count) const
    {
        for (std::int32_t i = 0; i < count; ++i)
        {
            const u32 racer = frontend::menuscreens::resultsNth(app, 0, u32(i), 0, 0);
            if (racer == 0)
                return;
            if (isThisPlayer(racer) && i >= rows())
            {
                r.scroll = low16(u32(i) - word(r.rows) + 1);
                return;
            }
        }
    }

    App* const app;
    const u32 item;
    Widget& r;

private:
    void arrow(const Box& at, TableShape shape, std::int32_t nudge) const
    {
        const bool hot = pointerIn(app, at);
        const std::int16_t art = r.shapes[hot ? shape + kShapeUpLit : shape];
        drawShape(app, art, at.left, at.top + nudge);
    }
};

/* The pointer put on a box, three quarters along it, half way down. */
void setPointer(App* app, std::int32_t x, std::int32_t y)
{
    arena::put(app, kPointerX, u32(x));
    arena::put(app, kPointerY, u32(y));
    frontend::screen::setPointer(app, u32(x), u32(y));
}

void pointAtBox(App* app, const Box& box)
{
    setPointer(app, box.left + (3 * box.width) / 4, box.top + half(box.height));
}

/* ---------------------------------------------------------------------------
 * The little mark over a table's sorted column
 * ------------------------------------------------------------------------- */

/* 0x46cce0: "sort by" and an arrow over a column's title, over two lines as
 * wide as the words.  On the stack: the column's box, its top and left, then
 * its width and height, then the arrow's shape. */
u32 drawSortMark(App* app, u32 topLeft, u32 widthHeight, u32 shape)
{
    const std::int32_t top = std::int16_t(topLeft);
    const std::int32_t left = std::int16_t(topLeft >> 16);
    const std::int32_t halfWidth = half(std::int16_t(widthHeight));
    const u32 measured = line(app, kLineSortBy);
    const std::int32_t textWidth = std::int32_t(port::text::host::menuTextWidth(app, arena::text(app, measured), kFont));
    const std::int32_t centre = left + halfWidth;
    drawGameText(app, line(app, kLineSortBy), centre, top - 0x1e, kAlignCentre, kRowText);
    drawShape(app, std::int32_t(shape), left - 6 + halfWidth, top - 0xe);
    const std::int32_t halfText = half(textWidth);
    const std::int32_t from = centre - halfText, to = centre + halfText;
    port::draw2d::host::drawLine(app, from, top - 0xd, to, top - 0xd, 0xff5f78a9, 0xff5f78a9);
    return u32(std::int32_t(port::draw2d::host::drawLine(app, from, top - 0xc, to, top - 0xc, 0xff738cbd,
                                                       0xff738cbd)));
}

/* 0x46cdc0, 0x46e660, 0x46f4e0: that mark, over the table's own column,
 * which they leave in edx.  The column's box is read as two dwords of the item
 * (top and left, width and height) where the column says, as the code reads it. */
template <class Widget>
u32 drawTableSortMark(App* app, u32 item)
{
    const Widget& r = port::record<Widget>(app, item);
    const u32 column = u32(std::int32_t(r.sort));
    const u32 at = item + u32(offsetof(Widget, boxes)) + 8 * column;
    return frontend::menuresults::drawColumnSortMark(app, arena::at(app, at), arena::at(app, at + 4),
                                               u32(std::int32_t(r.shapes[kShapeSortMark])));
}

/* ---------------------------------------------------------------------------
 * The results, sorted by a column
 * ------------------------------------------------------------------------- */

/* The box over a row's column for its popups: below the titles, a row high, from `left`. */
Box rowBox(const ResultsItem& r, std::uint32_t left, std::uint32_t boxWidth)
{
    Box box;
    box.left = low16(left);
    box.top = low16(word(r.y) + word(r.rowHeight));
    box.width = low16(boxWidth + 1);
    box.height = low16(word(r.rowHeight) + 1);
    return box;
}

/* 0x46cdf0: which column of a row the pointer is in, for its popups: 1 the
 * lap times', 2 the metric's, 0 neither.  A wrecked racer has no laps. */
u32 resultsPopupUnderPointer(App* app, u32 item)
{
    const Table<ResultsItem> t(app, item);
    const ResultsItem& r = t.r;
    const std::uint32_t firstLeft = word(r.widths[0]) + word(r.slideX) + word(r.widths[1]);
    Box box = rowBox(r, firstLeft, word(r.widths[2]));
    for (std::int32_t row = 0; row < t.rows(); ++row)
    {
        if (pointerIn(app, box))
        {
            const u32 record = frontend::menuscreens::resultsNth(app, 0, u32(row + t.scroll()), 0, 0);
            if (record != 0 && arena::at(app, record + kRacerStatus) != kStatusWrecked)
                return 1;
            break;
        }
        box.top = low16(word(box.top) + word(r.rowHeight));
    }
    if (gameSettings(app).raceType != kRaceDuel)
    {
        box = rowBox(r, firstLeft + word(r.widths[2]), word(r.widths[3]));
        for (std::int32_t row = 0; row < t.rows(); ++row)
        {
            if (pointerIn(app, box))
            {
                if (frontend::menuscreens::resultsNth(app, 0, u32(row + t.scroll()), 0, 0) != 0)
                    return 2;
                break;
            }
            box.top = low16(word(box.top) + word(r.rowHeight));
        }
    }
    return 0;
}

/* 0x46d180: the popup with a racer's lap times, the best one lit, over the
 * row under the pointer.  What is left in eax is what it stopped at. */
u32 drawLapTimesPopup(App* app, u32 item)
{
    const Table<ResultsItem> t(app, item);
    const ResultsItem& r = t.r;
    Box box = rowBox(r, word(r.widths[0]) + word(r.slideX) + word(r.widths[1]), word(r.widths[2]));
    for (std::int32_t row = 0; row < t.rows(); ++row)
    {
        if (!pointerIn(app, box))
        {
            box.top = low16(word(box.top) + word(r.rowHeight));
            continue;
        }
        const u32 record = frontend::menuscreens::resultsNth(app, 0, u32(row + t.scroll()), 0, 0);
        if (record == 0)
            return 0;
        if (arena::at(app, record + kRacerStatus) == kStatusWrecked)
            return record;
        const std::int32_t laps = std::int32_t(gameSettings(app).laps);
        std::int32_t bestTime = std::int32_t(arena::at(app, record + kRacerLaps));
        std::int32_t best = 0;
        for (std::int32_t lap = 0; lap < laps; ++lap)
        {
            const std::int32_t time = std::int32_t(arena::at(app, record + kRacerLaps + 4 * lap));
            if (bestTime > time)
            {
                bestTime = time;
                best = lap;
            }
        }
        const std::int32_t top = box.top, left = box.left, width = box.width;
        static constexpr std::uint32_t kPopupColours[] = { 0xa0000040, 0xa0000040, 0xd0222222, 0xd0222222 };
        port::draw2d::host::drawFieldBox(app, left + 2, top + 2, width - 3, 15 * laps + 0x20,
                                                    kPopupColours);
        t.line(kLineLapTimes, left + half(width), top + 8, kAlignCentre, kHotText);
        std::int32_t lineY = top + 0x18;
        u32 last = u32(top);
        for (std::int32_t lap = 0; lap < laps; ++lap)
        {
            const std::uint32_t colour = lap == best ? kBestLap : kOtherLap;
            t.text(timeText(app, arena::at(app, record + kRacerLaps + 4 * lap)), left + width - 8, lineY,
                   kAlignRight, colour);
            const std::string number = formatted(app, kFormatLapNumber, arena::Words{u32(lap + 1)});
            last = drawText(app, number.c_str(), left + 8, lineY, kAlignLeft, colour);
            lineY += 0xf;
        }
        return last;
    }
    return u32(t.rows());
}

/* The last column: the laps done in a duel, the result otherwise. */
std::string lastColumnText(App* app, u32 record)
{
    if (gameSettings(app).raceType == kRaceDuel)
        return formatted(app, kFormatNumber, arena::Words{arena::at(app, record + kRacerLapsDone)});
    return topSpeedText(app, record);
}

/* One racer's row in the results' plain form. */
void drawResultsRowPlain(const Table<ResultsItem>& t, u32 record, std::int32_t rowY, bool dimmed)
{
    App* const app = t.app;
    const std::uint32_t colour = dimmed ? kDimmedText : kRowText;
    const std::uint32_t nameColour = t.isThisPlayer(record) ? kPlayerText : colour;
    std::int32_t x = t.x();
    t.line(kLineNoPlace, x + half(t.width(0)), rowY, kAlignCentre, colour);
    x += t.width(0);
    t.text(nameText(app, record), x + 10, rowY - 10, kAlignLeft, nameColour);
    t.fitted(carNameText(app, record), x + 10, rowY + 5, colour, t.width(1));
    x += t.width(1);
    t.line(kLineNoTime, x + half(t.width(2)), rowY, kAlignCentre, dimmed ? kDimmedText : kOutText);
    x += t.width(2);
    t.text(lastColumnText(app, record), x + half(t.width(3)), rowY, kAlignCentre, colour);
}

/* One racer's row in the results; `popup`, a column of it dimmed under its popup. */
void drawResultsRow(const Table<ResultsItem>& t, u32 record, std::int32_t rowY, bool dimmed, u32 popup)
{
    App* const app = t.app;
    const std::uint32_t status = arena::at(app, record + kRacerStatus);
    const bool wrecked = status == kStatusWrecked;
    const std::uint32_t colour = dimmed ? kDimmedText : (status == kStatusOut || wrecked) ? kOutText : kRowText;
    const std::uint32_t nameColour = t.isThisPlayer(record) ? kPlayerText : colour;
    std::int32_t x = t.x();
    if (wrecked)
        t.line(kLineNoPlace, x + half(t.width(0)), rowY, kAlignCentre, colour);
    else
        t.text(placeText(app, record), x + half(t.width(0)), rowY, kAlignCentre, colour);
    x += t.width(0);
    t.text(nameText(app, record), x + 10, rowY - 10, kAlignLeft, nameColour);
    t.fitted(carNameText(app, record), x + 10, rowY + 5, colour, t.width(1));
    x += t.width(1);
    if (wrecked)
    {
        t.line(kLineWrecked, x + half(t.width(2)), rowY, kAlignCentre, colour);
        x += t.width(2);
        t.text(lastColumnText(app, record), x + half(t.width(3)), rowY, kAlignCentre, colour);
        return;
    }
    t.text(timeText(app, arena::at(app, record + kRacerTime)), x + half(t.width(2)), rowY, kAlignCentre,
           popup == 1 ? kDimmedText : colour);
    x += t.width(2);
    if (gameSettings(app).raceType == kRaceDuel)
    {
        const std::string laps = formatted(app, kFormatOfTotal,
                                           arena::Words{arena::at(app, record + kRacerLapsDone),
                                                        gameSettings(app).pursuitOutCount});
        t.text(laps, x + half(t.width(3)), rowY, kAlignCentre, colour);
    }
    else
    {
        t.text(topSpeedText(app, record), x + half(t.width(3)), rowY, kAlignCentre,
               popup == 2 ? kDimmedText : colour);
    }
}

/* The menus' keys taken by a dialog or a field: the tables dimmed. */
bool keysTaken(App* app)
{
    return u32(port::loop::keysTaken(app)) != 0;
}

/* 0x46d3c0: the results table: sliding, sorted as chosen, its box and lines,
 * the titles, a row for each racer shown, the popups, the arrows. */
void drawResults(App* app, u32 item, bool pointing)
{
    const Table<ResultsItem> t(app, item);
    const ResultsItem& r = t.r;
    if (!t.shown())
        return;
    t.slide();
    if (t.state() == kSlideGone)
        return;
    frontend::menuresults::resultsTableLayout(app, item);
    const bool dimmed = keysTaken(app);
    switch (word(r.sort))
    {
    case 0:
    case 2:
        frontend::menuscreens::resultsSort(app, 0, 1, 0);
        break;
    case 1:
        frontend::menuscreens::resultsSort(app, 0, 8, 0);
        break;
    case 3:
        frontend::menuscreens::resultsSort(app, 0, gameSettings(app).raceType == kRaceDuel ? 6u : 2u, 1);
        break;
    default:
        break;
    }
    const bool plain = frontend::menuscreens::postgameFinishers(app) != 0;
    const std::int32_t count = std::int32_t(arena::at(app, kResultsCount));
    const std::int32_t shownRows = smaller(t.rows(), count);
    const std::int32_t tableWidth = t.width(0) + t.width(1) + t.width(2) + t.width(3);
    const std::int32_t height = t.rowHeight() * (shownRows + 1);
    const bool canPoint = pointing && !plain;
    const u32 popup = canPoint ? frontend::menuresults::resultsPopupColumn(app, item) : 0;
    const std::int32_t x = t.x(), y = t.y();
    t.shaded(x - 2, y - 2, tableWidth + 4, 2, kBlue, kGold, kGold, kBlue);
    t.shaded(x - 2, y + height + 2, tableWidth + 4, 2, kGold, kGold, kGold, kGold);
    t.shaded(x - 2, y - 2, 2, height + 4, kBlue, kBlue, kGold, kGold);
    t.shaded(x + tableWidth, y - 2, 2, height + 4, kGold, kGold, kGold, kGold);
    t.shaded(x, y + t.rowHeight() - 1, tableWidth, 2, kBlue, kGold, kGold, kBlue);
    if (t.rows() < count)
        port::draw2d::host::outline(app, r.up.left - 3, r.up.top - 1, 0x12, height + 4, kGold);
    t.rowLines(shownRows, tableWidth);
    t.columnLines(height + 2, 3);
    if (t.state() == kSlideNone && count > 1 && !plain)
        frontend::menuresults::resultsSortMark(app, item);

    static constexpr std::uint32_t kTitles[] = { 227, 200, 40, 41 };
    static constexpr std::uint32_t kAligns[] = { kAlignCentre, kAlignLeft, kAlignCentre, kAlignCentre };
    for (int column = 0; column < 4; ++column)
    {
        u32 title = line(app, kTitles[column]);
        if (gameSettings(app).raceType == kRaceDuel && column == 3)
            title = line(app, kLineLaps);
        t.title(column, title, kAligns[column], canPoint, dimmed, 1);
    }

    std::int32_t rowY = y + t.rowHeight() + half(t.rowHeight()) - 5;
    std::int32_t place = t.scroll();
    for (std::int32_t row = 0; row < shownRows && place < count; ++row, ++place)
    {
        const u32 record = frontend::menuscreens::resultsNth(app, 0, u32(place), 0, 0);
        if (record == 0)
            break;
        if (plain)
            drawResultsRowPlain(t, record, rowY, dimmed);
        else
            drawResultsRow(t, record, rowY, dimmed, popup);
        rowY += t.rowHeight();
    }
    if (canPoint)
    {
        frontend::menuresults::resultsLapTimesPopup(app, item);
        port::view::metricPopupOf(app, item);
    }
    t.arrows(count, 1);
}

/* 0x46df90: the results as their screen opens: the arrows' art named, sorted
 * by place, the player's row in view. */
void resultsOnShow(App* app, u32 item)
{
    const Table<ResultsItem> t(app, item);
    if (!t.shown())
        return;
    const std::int32_t count = std::int32_t(arena::at(app, kResultsCount));
    t.loadArrows();
    t.placeIfNew();
    t.r.sort = 0;
    t.r.scroll = 0;
    frontend::menuscreens::resultsSort(app, 0, 1, 0);
    t.scrollToPlayer(count);
}

/* 0x46ef90: the same for the standings, sorted by their third column. */
void standingsOnShow(App* app, u32 item)
{
    const Table<StandingsItem> t(app, item);
    if (!t.shown())
        return;
    const std::int32_t count = std::int32_t(arena::at(app, kResultsCount));
    t.loadArrows();
    t.r.sort = 2;
    t.r.scroll = 0;
    t.placeIfNew();
    frontend::menuscreens::resultsSort(app, 0, 4, 1);
    t.scrollToPlayer(count);
}

/* 0x46fe30: the same for the second list, which its draw sorts. */
void roundsOnShow(App* app, u32 item)
{
    const Table<StandingsItem> t(app, item);
    if (!t.shown())
        return;
    t.loadArrows();
    t.r.sort = 2;
    t.placeIfNew();
    t.r.scroll = 0;
}

/* 0x46e0d0 (the results, four columns), 0x46f0c0 and 0x46ff00 (the others, three): the boxes as the
 * table stands now: a title's for each column, the whole table's, the arrows'. */
template <class Widget>
void layoutTable(App* app, u32 item, u32 countAt)
{
    constexpr int kColumnCount = int(sizeof(Widget::widths) / sizeof(Widget::widths[0]));
    const Table<Widget> t(app, item);
    Widget& r = t.r;
    if (!t.shown())
        return;
    const std::int32_t shownRows = smaller(t.rows(), std::int32_t(arena::at(app, countAt)));
    std::int32_t tableWidth = 0;
    for (int column = 0; column < kColumnCount; ++column)
        tableWidth += t.width(column);
    const std::int32_t height = (shownRows + 1) * t.rowHeight();
    const std::int16_t top = r.y;
    const std::int16_t x = r.slideX;
    std::int16_t left = x;
    for (int column = 0; column < kColumnCount; ++column)
    {
        Box& box = r.boxes[column];
        box.top = top;
        box.left = left;
        box.width = r.widths[column];
        box.height = r.rowHeight;
        left = low16(word(left) + word(r.widths[column]));
    }
    r.boxLeft = x;
    r.boxTop = top;
    r.boxWidth = low16(u32(tableWidth + 0x20));
    r.boxHeight = low16(u32(height));
    const std::int16_t arrowLeft = low16(word(x) + u32(tableWidth) + 0x14);
    r.up.top = top;
    r.up.left = arrowLeft;
    r.up.width = kArrowSize;
    r.up.height = kArrowSize;
    r.down.top = low16(word(top) + u32(height) - kArrowSize);
    r.down.left = arrowLeft;
    r.down.width = kArrowSize;
    r.down.height = kArrowSize;
}

constexpr std::uint16_t kEnter = 0x0d, kKeyRight = 0x4d00, kKeyLeft = 0x4b00, kKeyPageUp = 0x4900, kKeyPageDown = 0x5100;

/* 0x46e270: the results' keys: Enter on a title sorts by it, left and right
 * go along the titles, the arrows scroll.  2 when a key was used. */
u32 resultsKey(App* app, u32 item, std::uint16_t key)
{
    const Table<ResultsItem> t(app, item);
    ResultsItem& r = t.r;
    u32 hovered = 0xffffffff;  // the title the pointer is over, if any
    if (!t.shown())
    {
        return 0;
    }
    const bool plain = frontend::menuscreens::postgameFinishers(app) != 0;
    const std::int32_t count = std::int32_t(arena::at(app, kResultsCount));
    const bool sortable = count > 1 && !plain;
    for (int column = 0; column < 4; ++column)
    {
        if (pointerIn(app, t.box(column)))
        {
            hovered = u32(column);
            break;
        }
    }
    bool used = false;
    if (key == kEnter && sortable && hovered <= 3)
    {
        r.sort = low16(hovered);
        used = true;
        click(app);
    }
    if (sortable && (key == kKeyRight || key == kKeyLeft))
    {
        std::int32_t column = std::int32_t(hovered) + (key == kKeyRight ? 1 : -1);
        column = column < 0 ? 0 : column > 3 ? 3 : column;
        pointAtBox(app, t.box(column));
        used = true;
    }
    if (t.rows() < count)
    {
        if (key == kKeyPageUp && r.scroll != 0)
        {
            click(app);
            r.scroll = low16(word(r.scroll) - 1);
            used = true;
            pointAtBox(app, r.up);
        }
        if (key == kKeyPageDown)
        {
            if (t.rows() + t.scroll() < count)
            {
                click(app);
                r.scroll = low16(word(r.scroll) + 1);
                used = true;
                pointAtBox(app, r.down);
            }
        }
        if (key == kEnter)
        {
            if (pointerIn(app, r.up) && r.scroll != 0)
            {
                click(app);
                r.scroll = low16(word(r.scroll) - 1);
                used = true;
            }
            if (pointerIn(app, r.down) && t.rows() + t.scroll() < count)
            {
                click(app);
                r.scroll = low16(word(r.scroll) + 1);
                used = true;
            }
        }
    }
    const u32 result = used ? 2 : 0;
    return result;
}

/* 0x46f200, 0x470040: the keys of the others.  0x470040 takes left and
 * right both as the next title, and points with that one's width and height
 * at the top and left of the one after it (the last title's: the up arrow's
 * box, which follows the titles' in the item): the game's own slip. */
u32 standingsKey(App* app, u32 item, std::uint16_t key, bool rounds, u32 countAt)
{
    const Table<StandingsItem> t(app, item);
    StandingsItem& r = t.r;
    u32 hovered = 0xffffffff;  // the title the pointer is over, if any
    if (!t.shown())
    {
        return 0;
    }
    const bool plain = frontend::menuscreens::postgameFinishers(app) != 0;
    const std::int32_t count = std::int32_t(arena::at(app, countAt));
    for (int column = 0; column < 3; ++column)
    {
        if (pointerIn(app, t.box(column)))
        {
            hovered = u32(column);
            break;
        }
    }
    bool used = false;
    if (key == kEnter && !plain && std::int32_t(hovered) >= 0)
    {
        r.sort = low16(hovered);
        used = true;
        click(app);
    }
    if (!plain && (key == kKeyRight || key == kKeyLeft))
    {
        used = true;
        if (rounds)
        {
            const u32 title = u32((std::int32_t(hovered) + 1) % 3);
            const Box& box = t.box(int(title));
            const Box& after = title < 2 ? r.boxes[title + 1] : r.up;
            setPointer(app, after.left + (3 * box.width) / 4, after.top + half(box.height));
        }
        else
        {
            std::int32_t column = std::int32_t(hovered) + (key == kKeyRight ? 1 : -1);
            column = column < 0 ? 0 : column > 2 ? 2 : column;
            pointAtBox(app, t.box(column));
        }
    }
    if (t.rows() < count)
    {
        if (key == kKeyPageUp && r.scroll != 0)
        {
            click(app);
            r.scroll = low16(word(r.scroll) - 1);
            used = true;
            pointAtBox(app, r.up);
        }
        if (key == kKeyPageDown)
        {
            if (t.rows() + t.scroll() < count)
            {
                click(app);
                r.scroll = low16(word(r.scroll) + 1);
                used = true;
                pointAtBox(app, r.down);
            }
        }
        if (key == kEnter)
        {
            if (pointerIn(app, r.up) && r.scroll != 0)
            {
                click(app);
                r.scroll = low16(word(r.scroll) - 1);
                used = true;
            }
            if (pointerIn(app, r.down) && t.rows() + t.scroll() < count)
            {
                click(app);
                r.scroll = low16(word(r.scroll) + 1);
                used = true;
            }
        }
    }
    const u32 result = used ? 2 : 0;
    return result;
}

/* The standings' box: its background and lines, as 0x46e690 and 0x46f510
 * both draw it. */
void drawStandingsBox(const Table<StandingsItem>& t, std::int32_t shownRows, std::int32_t tableWidth,
                      std::int32_t height, std::int32_t count, int columnLines)
{
    App* const app = t.app;
    const StandingsItem& r = t.r;
    const std::int32_t x = t.x(), y = t.y();
    port::draw2d::host::outline(app, x, y, tableWidth + 2, height + 2, kBlack);
    t.shaded(x - 2, y - 2, tableWidth + 4, 2, kBlue, kGold, kGold, kBlue);
    t.shaded(x - 2, y + height + 2, tableWidth + 4, 2, kGold, kGold, kGold, kGold);
    t.shaded(x - 2, y - 2, 2, height + 4, kBlue, kBlue, kGold, kGold);
    t.shaded(x + tableWidth, y - 2, 2, height + 4, kGold, kGold, kGold, kGold);
    if (t.rows() < count)
        port::draw2d::host::outline(app, r.up.left - 3, r.up.top - 3, 0x12, height + 6, kGold);
    t.shaded(x, y + t.rowHeight() - 1, tableWidth, 2, kBlue, kGold, kGold, kBlue);
    t.rowLines(shownRows, tableWidth);
    t.columnLines(height, columnLines);
}

/* 0x46e690: a series' standings: each racer's name and car, his rank and
 * place, and his other rank. */
void drawStandings(App* app, u32 item, bool pointing)
{
    const Table<StandingsItem> t(app, item);
    if (!t.shown())
        return;
    t.slide();
    if (t.state() == kSlideGone)
        return;
    frontend::menuresults::standingsTableLayout(app, item);
    const bool dimmed = keysTaken(app);
    const bool plain = frontend::menuscreens::postgameFinishers(app) != 0;
    switch (word(t.r.sort))
    {
    case 0:
        frontend::menuscreens::resultsSort(app, 0, 8, 0);
        break;
    case 1:
        frontend::menuscreens::resultsSort(app, 0, 3, 1);
        break;
    case 2:
        frontend::menuscreens::resultsSort(app, 0, 4, 1);
        break;
    default:
        break;
    }
    const std::int32_t count = std::int32_t(arena::at(app, kResultsCount));
    const std::int32_t shownRows = smaller(t.rows(), count);
    const std::int32_t height = t.rowHeight() * (shownRows + 1);
    const std::int32_t tableWidth = t.width(0) + t.width(1) + t.width(2);
    drawStandingsBox(t, shownRows, tableWidth, height, count, 3);
    if (!plain && t.state() == kSlideNone)
        frontend::menuresults::standingsSortMark(app, item);

    static constexpr std::uint32_t kTitles[] = { 200, 239, 240 };
    static constexpr std::uint32_t kAligns[] = { kAlignLeft, kAlignCentre, kAlignCentre };
    for (int column = 0; column < 3; ++column)
        t.title(column, line(app, kTitles[column]), kAligns[column], !plain && pointing, dimmed, 0);

    std::int32_t rowY = t.y() + t.rowHeight() + half(t.rowHeight()) - 5;
    std::int32_t place = t.scroll();
    for (std::int32_t row = 0; row < shownRows && place < count; ++row, ++place)
    {
        const u32 record = frontend::menuscreens::resultsNth(app, 0, u32(place), 0, 0);
        if (record == 0)
            break;
        const bool out = arena::at(app, record + kRacerStatus) == kStatusOut;
        const Ranks ranks = participantRanks(app, record);
        const std::uint32_t colour = dimmed ? kDimmedText : (!plain && out) ? kOutText : kRowText;
        const std::uint32_t nameColour = t.isThisPlayer(record) ? kPlayerText : colour;
        std::int32_t x = t.x();
        t.text(nameText(app, record), x + 10, rowY - 10, kAlignLeft, nameColour);
        t.fitted(carNameText(app, record), x + 10, rowY + 5, colour, t.width(0));
        x += t.width(0);
        if (plain)
        {
            t.line(kLineNoTime, x + half(t.width(1)), rowY, kAlignCentre, dimmed ? kDimmedText : kOutText);
        }
        else
        {
            const std::string placeName = placeText(app, record);
            t.text(numberAndName(ranks.first, placeName), x + half(t.width(1)),
                   rowY, kAlignCentre, colour);
        }
        x += t.width(1);
        t.text(formatted(app, kFormatNumber, arena::Words{ranks.second}), x + half(t.width(2)), rowY,
               kAlignCentre, colour);
        rowY += t.rowHeight();
    }
    t.arrows(count, 0);
}

/* 0x46f510: the second list of racers: each one's name and car, a count of
 * his against the count at 0x6fd4b8, his time once he has reached it. */
void drawRounds(App* app, u32 item, bool pointing)
{
    const Table<StandingsItem> t(app, item);
    if (!t.shown())
        return;
    t.slide();
    if (t.state() == kSlideGone)
        return;
    frontend::menuresults::roundsTableLayout(app, item);
    const bool dimmed = keysTaken(app);
    const bool plain = frontend::menuscreens::postgameFinishers(app) != 0;
    switch (word(t.r.sort))
    {
    case 0:
        frontend::menuscreens::resultsSort(app, 1, 8, 0);
        break;
    case 1:
        frontend::menuscreens::resultsSort(app, 1, 5, 1);
        break;
    case 2:
        frontend::menuscreens::resultsSort(app, 1, 7, 0);
        break;
    default:
        break;
    }
    const std::int32_t count = std::int32_t(arena::at(app, kRoundsCount));
    const std::int32_t shownRows = smaller(t.rows(), count);
    const std::int32_t height = t.rowHeight() * (shownRows + 1);
    const std::int32_t tableWidth = t.width(0) + t.width(1) + t.width(2);
    drawStandingsBox(t, shownRows, tableWidth, height, count, 2);
    if (!plain && t.state() == kSlideNone)
        frontend::menuresults::roundsSortMark(app, item);

    static constexpr std::uint32_t kTitles[] = { 200, 247, 405 };
    static constexpr std::uint32_t kAligns[] = { kAlignLeft, kAlignCentre, kAlignCentre };
    for (int column = 0; column < 3; ++column)
        t.title(column, line(app, kTitles[column]), kAligns[column], pointing && !plain, dimmed, 1);

    std::int32_t rowY = t.y() + t.rowHeight() + half(t.rowHeight()) - 5;
    std::int32_t place = t.scroll();
    for (std::int32_t row = 0; row < shownRows && place < count; ++row, ++place)
    {
        const u32 record = frontend::menuscreens::resultsNth(app, 1, u32(place), 0, 0);
        if (record == 0)
            break;
        const std::uint32_t colour = dimmed ? kDimmedText : kRowText;
        std::int32_t x = t.x();
        t.text(nameText(app, record), x + 10, rowY - 10, kAlignLeft, colour);
        t.fitted(carNameText(app, record), x + 10, rowY + 5, colour, t.width(0));
        x += t.width(0);
        if (plain)
        {
            t.line(kLineNoPlace, x + half(t.width(1)), rowY, kAlignCentre, colour);
            x += t.width(1);
            t.line(kLineNoTime, x + half(t.width(2)), rowY, kAlignCentre, dimmed ? kDimmedText : kOutText);
        }
        else
        {
            const std::int32_t won = std::int32_t(arena::at(app, record + kRacerRoundsDone));
            const std::int32_t toWin = std::int32_t(gameSettings(app).pursuitWinCount);
            std::string rounds;
            if (won >= toWin)
            {
                const u32 winner = line(app, kLineWinner);
                rounds = formatted(app, kFormatOfTotalAndName, arena::Words{u32(won), u32(toWin), winner});
            }
            else
            {
                rounds = formatted(app, kFormatOfTotal, arena::Words{u32(won), u32(toWin)});
            }
            t.text(rounds, x + half(t.width(1)), rowY, kAlignCentre, colour);
            x += t.width(1);
            if (won >= toWin)
                t.text(timeText(app, arena::at(app, record + kRacerRoundsTime)), x + half(t.width(2)), rowY,
                       kAlignCentre, colour);
            else
                t.line(kLineNoPlace, x + half(t.width(2)), rowY, kAlignCentre, colour);
        }
        rowY += t.rowHeight();
    }
    t.arrows(count, 0);
}

/* ---------------------------------------------------------------------------
 * The players side by side
 * ------------------------------------------------------------------------- */

constexpr int kSideRows = 5;
constexpr u32 kRacerBests[] = { 0x268, 0x270, 0x278, 0x280 };

/* 0x470360: where the table stands, the first time. */
void sideBySideOnShow(App* app, u32 item)
{
    SideBySideItem& r = port::record<SideBySideItem>(app, item);
    if (frontend::loop::shownNow(app, item) != 0 && r.slideX == 0)
    {
        r.slide = 0;
        r.slideX = r.x;
    }
}

/* 0x4703a0: a column for this player, and in split screen one for the other:
 * his name, two lines of his car's, four times, or kNoValue for one he has not. */
void drawSideBySide(App* app, u32 item)
{
    SideBySideItem& r = port::record<SideBySideItem>(app, item);
    if (frontend::loop::shownNow(app, item) == 0)
        return;
    if (word(r.slide) == kSlideOut)
    {
        const std::int16_t moved = low16(word(r.slideX) + kSlideStep);
        r.slideX = moved;
        if (moved >= kSlidOut)
        {
            r.slideX = kSlidOut;
            r.slide = kSlideGone;
        }
    }
    if (word(r.slide) == kSlideIn)
    {
        r.slideX = low16(word(r.slideX) - kSlideStep);
        if (r.slideX <= r.x)
        {
            r.slide = kSlideNone;
            r.slideX = r.x;
        }
    }
    const bool dimmed = keysTaken(app);
    const std::int32_t lastPlayer = gameSettings(app).playMode == 1 ? 1 : 0;
    const std::uint32_t kind = gameSettings(app).hud[0].speedometerForm;
    const u32 second = kind == 3 || kind == 4 ? 1 : 0;
    const std::int32_t titles = r.widths[0];
    const std::int32_t rowHeight = r.rowHeight;
    const std::int32_t tableWidth = titles + r.widths[1] + (lastPlayer ? r.widths[2] : 0);
    const std::int32_t height = 6 * rowHeight;
    const std::int32_t x = r.slideX, y = r.y;
    auto shaded = [&](std::int32_t bx, std::int32_t by, std::int32_t w, std::int32_t h, std::uint32_t c1, std::uint32_t c2,
                      std::uint32_t c3, std::uint32_t c4) {
        const std::uint32_t colours[] = { c1, c2, c3, c4 };
        port::draw2d::host::shadedBox(app, bx, by, w, h, colours);
    };
    port::draw2d::host::outline(app, x, y, tableWidth + 2, height + 2, kBlack);
    shaded(x - 2, y - 2, tableWidth + 4, 2, kBlue, kGold, kGold, kBlue);
    shaded(x - 2, y + height + 2, tableWidth + 4, 2, kGold, kGold, kGold, kGold);
    shaded(x - 2, y - 2, 2, height + 4, kBlue, kBlue, kGold, kGold);
    shaded(x + tableWidth, y - 2, 2, height + 4, kGold, kGold, kGold, kGold);
    shaded(x, y + rowHeight - 1, tableWidth, 2, kBlue, kGold, kGold, kBlue);
    std::int32_t lineX = x;
    for (std::int32_t i = 0; i <= lastPlayer; ++i)
    {
        lineX += r.widths[i];
        shaded(lineX, y, 1, height + 2, kBlue, kBlue, kGold, kGold);
    }
    std::int32_t lineY = y + rowHeight;
    for (int i = 0; i < kSideRows; ++i)
    {
        shaded(x, lineY, tableWidth, 1, kBlue, kGold, kGold, kBlue);
        lineY += rowHeight;
    }

    const std::uint32_t titleColour = dimmed ? kDimmedText : kGold;
    std::int32_t titleY = y + rowHeight + half(rowHeight);
    for (int i = 0; i < kSideRows; ++i)
    {
        drawGameText(app, r.titles[i][second], x + 10, titleY - 10, kAlignLeft, titleColour);
        titleY += rowHeight;
    }

    std::int32_t columnX = x + titles;
    const std::uint32_t colour = dimmed ? kDimmedText : kRowText;
    const std::uint32_t nameColour = dimmed ? kDimmedText : kPlayerText;
    for (std::int32_t player = 0; player <= lastPlayer; ++player)
    {
        const std::int32_t room = r.widths[1 + player];
        const std::int32_t centre = columnX + half(room);
        std::int32_t rowY = half(rowHeight) + y - 5;
        u32 record = frontend::menuscreens::resultsParticipantById(app, 0, gameSettings(app).localPlayer + player);
        if (record == 0)
            record = frontend::menuscreens::resultsParticipantById(app, 1, gameSettings(app).localPlayer + player);
        drawText(app, nameText(app, record).c_str(), centre, rowY, kAlignCentre, nameColour);
        rowY += rowHeight;
        drawFitted(app, carLineText(app, record, 0), centre, rowY - 10, kAlignCentre, colour, room);
        drawFitted(app, carLineText(app, record, 1), centre, rowY + 5, kAlignCentre, colour, room);
        rowY += rowHeight;
        for (const u32 field : kRacerBests)
        {
            const u32 value = arena::at(app, record + field + 4 * second);
            if (value != 0)
                drawText(app, timeText(app, value).c_str(), centre, rowY, kAlignCentre, colour);
            else
                drawGameText(app, kNoValue, centre, rowY, kAlignCentre, kDimmedText);
            rowY += rowHeight;
        }
        columnX += room;
    }
}

/* ---------------------------------------------------------------------------
 * The menus' art
 * ------------------------------------------------------------------------- */

constexpr u32 kChromeTexture = 0x55a4d0;
constexpr u32 kChromeBuffer = 0x55a4d4;
constexpr u32 kChromeBufferSize = 0x55a4d8;
constexpr u32 kGlowTexture = 0x678a54;
constexpr u32 kGlowTransform = 0x678a58;
constexpr u32 kGlowMode = 0x678a78;
constexpr u32 kDisplayFlags = 0x7a3a58;
constexpr std::uint8_t kNoTranslucency = 0x02;
constexpr u32 kArtChrome = 0x53abb8, kArtGlow = 0x53abc0;
constexpr std::uint32_t kOne = 0x3f800000;

/* 0x465d60: no chrome, no glow. */
void clearMenuArt(App* app)
{
    arena::put(app, kGlowTexture, 0);
    arena::put(app, kChromeBuffer, 0);
    arena::put(app, kChromeTexture, 0);
}

/* A shape if it is square, of the size it should be. */
bool isSquareOf(App* app, u32 shape, std::uint16_t size)
{
    return app->getMemory<std::uint16_t>(shape + 4) == size && app->getMemory<std::uint16_t>(shape + 6) == size;
}

/* 0x465d80: the chrome and the glow, from the screen's art: textures of 256
 * and 32 pixels, or none if the art has none of that size.  The glow's
 * corners are the texture's. */
u32 loadMenuArt(App* app, u32 art)
{
    clearMenuArt(app);
    if (art == 0)
        return 0;
    arena::put(app, kChromeBufferSize, 4);
    arena::put(app, kChromeBuffer, graphics::artTexture(app, 0x100, kChromeBufferSize, 0));
    const u32 chrome = frontend::ealibrary::shapeFileFind(app, art, kArtChrome);
    if (chrome != 0 && isSquareOf(app, chrome, 0x100))
    {
        const std::uint32_t format = (arena::byte(app, kDisplayFlags) & kNoTranslucency) ? 4 : 0;
        port::shapes::textureOf(app, kChromeTexture, chrome, 0x100, format);
    }
    else
    {
        arena::put(app, kChromeTexture, 0);
    }
    const u32 glow = frontend::ealibrary::shapeFileFind(app, art, kArtGlow);
    if (glow != 0 && isSquareOf(app, glow, 0x20))
    {
        // The code has the texture made into a local of its frame and copied to the glow's slot; made
        // straight into the slot, as the chrome's is (textureOf writes it once the texture is allocated, and
        // nothing it does after reads the slot).
        port::shapes::textureOf(app, kGlowTexture, glow, 0x20, 0);
        const u32 texture = arena::at(app, kGlowTexture);
        static constexpr std::uint32_t kCorners[] = { 0, 0, kOne, 0, kOne, kOne, 0, kOne };
        for (std::size_t i = 0; i < std::size(kCorners); ++i)
            arena::put(app, kGlowTransform + 4 * u32(i), kCorners[i]);
        arena::putByte(app, kGlowMode, 0xc);
        return texture;
    }
    arena::put(app, kGlowTexture, 0);
    return glow;
}

/* ---------------------------------------------------------------------------
 * The front end's ends
 * ------------------------------------------------------------------------- */

constexpr u32 kLanguageIndex = 0x7a3a50;
constexpr u32 kArtFolder = 0x7a2db4;
constexpr std::uint32_t kLanguageCount = 7;
// The letter of each language (nfs3.exe 0x4721b8).
constexpr char kLanguageCodes[kLanguageCount] = { 'E', 'G', 'F', 'S', 'I', 'W', 0 };
constexpr u32 kFormatTitle = 0x53b030;       // "%stitle_%c.qfs"
constexpr u32 kBack = 0x53b040;
constexpr std::uint32_t kLoadFlags = 0x10;
constexpr u32 kTitleTexture = 0x8b7638;
constexpr std::int32_t kTitleTicks = 0x180;
constexpr u32 kInputMode = 0x56438c;
constexpr u32 kInputFlags = 0x564390;
constexpr u32 kSavedInputMode = 0x679008;
constexpr u32 kSavedInputFlags = 0x679004;
constexpr u32 kAfterRace = 0x8b7630;
constexpr u32 kLoadFlag = 0x55d000;

/* 0x472f20: the title's picture, in the language's. */
u32 drawTitle(App* app)
{
    port::draw2d::host::resetScreens(app);
    // The language's letter: the code copies the seven to its frame and reads the copy at the language's
    // index; an index past them read the frame's bytes past the copy, never written -- 0 here.
    const u32 language = arena::at(app, kLanguageIndex);
    const std::uint32_t code = language < kLanguageCount ? std::uint8_t(kLanguageCodes[language]) : 0;
    const std::string name = formatted(app, kFormatTitle, arena::Words{kArtFolder, code});
    const u32 file = frontend::draw::host::loadQfsFlags(app, name.c_str(), kLoadFlags);
    if (file == 0)
        return 0;
    const u32 shape = frontend::ealibrary::shapeFileFind(app, file, kBack);
    arena::put(app, kTitleTexture, artTextures(app, shape));
    graphics::windowTakenAndCleared(app);
    drawShape(app, std::int32_t(arena::at(app, kTitleTexture)), 0, 0);
    graphics::flipAndWait(app);
    return ea::purgeBlock(app, file);
}

/* 0x472fc0: the title on the screen until a key, or until its time is up.  port: asleep between two looks, as
 * graphics::flipAndWait. */
u32 waitOnTitle(App* app)
{
    if (gameSettings(app).installIsRemote == 0)
        frontend::menuresults::titleDraw(app);
    frontend::appfiles::timerSinceLast(app);
    frontend::connect::flushKeys(app, 0);
    std::int32_t elapsed = 0;
    for (;;)
    {
        const u32 key = u32(std::int32_t(port::text::host::menuKey(app, 1)));
        if (key != 0 || elapsed >= kTitleTicks)
            return key;
        port::descriptionServed(app);
        const u32 ticks = frontend::appfiles::timerSinceLast(app);
        elapsed += std::int32_t(ticks);
        if (elapsed > kTitleTicks)
            return ticks;
        ea::sleepFor(app, nfs::timeSuspended() ? 50 : 1);
    }
}

/* 0x473020: into the menus: the input's mode kept and the menus', the sound
 * and the screens taken up. */
u32 enterMenus(App* app)
{
    collide::screenStates(app);
    graphics::sendState(app, 3, 0);
    graphics::drawingBegun(app, 1, 0);
    const u32 mode = arena::at(app, kInputMode);
    arena::put(app, kSavedInputMode, mode);
    arena::put(app, kInputMode, 0x10);
    frontend::ealibrary::inputStateClose(app);
    const u32 flags = arena::at(app, kInputFlags);
    arena::put(app, kSavedInputFlags, flags);
    arena::putByte(app, kInputFlags, std::uint8_t(flags | 4));
    port::raceBankLoadOf(app);
    port::draw2d::host::resetScreens(app);
    return frontend::menupointer::loadPointerArt(app);
}

/* 0x473080: out of them, all of it undone. */
u32 leaveMenus(App* app)
{
    // The music stopped (the 0 in eax its code hands it, not read), the banks removed.
    port::musicStopped(app);
    port::banksRemoveOf(app);
    arena::put(app, 0x55b034, 0);
    frontend::menupointer::freePointerArt(app);
    arena::put(app, kInputMode, arena::at(app, kSavedInputMode));
    const u32 flags = arena::at(app, kSavedInputFlags);
    arena::put(app, kInputFlags, flags);
    port::fields::customColoursRefreshed(app);
    load::configSaved(app);
    port::shapes::texturesLetGo(app);
    return frontend::raceloop::clearDrawnFlag(app);
}

/* 0x4732b0: the screens after a race: the voices its kind has, the menu loop
 * on postgame, its answer. */
u32 runPostgame(App* app)
{
    constexpr u32 kPostgame = 0x53b054, kLoadingOff = 0x55e88c;
    frontend::menuresults::menusEnter(app);
    arena::put(app, kLoadingOff, 0);  // port: left set by a load stopped with Escape, it kept the settings unsaved
    gameSettings(app).replayMode = 0;
    arena::put(app, kAfterRace, 1);
    switch (gameSettings(app).raceType)
    {
    case 1:
        port::raceVoiceBankLoaded(app,
                                                        gameSettings(app).seriesVariant == 0 ? 2u : 3u);
        break;
    case 2:
        port::raceVoiceBankLoaded(app, 1);
        break;
    default:
        port::raceVoiceBankLoaded(app, 4);
        break;
    }
    port::raceVoiceBankLoaded(app, 0);
    const u32 answer = u32(port::loop::menuLoopOf(app, kPostgame, nullptr));
    port::raceVoiceBanksFreed(app);
    frontend::menuawards::awardsClear(app);
    arena::put(app, kAfterRace, 0);
    frontend::menuresults::menusLeave(app);
    return answer;
}

}

/* ---------------------------------------------------------------------------
 * The typed cores (native_frontend_menuresults.h)
 * ------------------------------------------------------------------------- */

nfs::u32 frontend::menuresults::resultsTablePass(App* app, u32 item)
{
    return loop::shownNow(app, item);
}

nfs::u32 frontend::menuresults::standingsTablePass(App* app, u32 item)
{
    return loop::shownNow(app, item);
}

nfs::u32 frontend::menuresults::roundsTablePass(App* app, u32 item)
{
    return loop::shownNow(app, item);
}

nfs::u32 frontend::menuresults::resultsTableHidden(App* app, u32 item)
{
    loop::shownNow(app, item);
    return u32(0);
}

nfs::u32 frontend::menuresults::standingsTableHidden(App* app, u32 item)
{
    loop::shownNow(app, item);
    return u32(0);
}

nfs::u32 frontend::menuresults::roundsTableHidden(App* app, u32 item)
{
    loop::shownNow(app, item);
    return u32(0);
}

nfs::u32 frontend::menuresults::resultsTableDraw(App* app, u32 item, u32 pointing)
{
    drawResults(app, item, pointing != 0);
    return u32(0);
}

nfs::u32 frontend::menuresults::standingsTableDraw(App* app, u32 item, u32 pointing)
{
    drawStandings(app, item, pointing != 0);
    return u32(0);
}

nfs::u32 frontend::menuresults::roundsTableDraw(App* app, u32 item, u32 pointing)
{
    drawRounds(app, item, pointing != 0);
    return u32(0);
}

nfs::u32 frontend::menuresults::resultsPopupColumn(App* app, u32 item)
{
    return resultsPopupUnderPointer(app, item);
}

nfs::u32 frontend::menuresults::resultsLapTimesPopup(App* app, u32 item)
{
    return drawLapTimesPopup(app, item);
}

void frontend::menuresults::resultsTableShown(App* app, u32 item)
{
    resultsOnShow(app, item);
}

void frontend::menuresults::standingsTableShown(App* app, u32 item)
{
    standingsOnShow(app, item);
}

void frontend::menuresults::resultsTableLayout(App* app, u32 item)
{
    layoutTable<ResultsItem>(app, item, kResultsCount);
}

nfs::u32 frontend::menuresults::loadMenuArtSlots(App* app, u32 item)
{
    return loadMenuArt(app, item);
}

nfs::u32 frontend::menuresults::titleDraw(App* app)
{
    return drawTitle(app);
}

nfs::u32 frontend::menuresults::titleWait(App* app)
{
    return waitOnTitle(app);
}

nfs::u32 frontend::menuresults::menusEnter(App* app)
{
    return enterMenus(app);
}

nfs::u32 frontend::menuresults::menusLeave(App* app)
{
    return leaveMenus(app);
}

nfs::u32 frontend::menuresults::postgameRun(App* app)
{
    return runPostgame(app);
}

/* 0x45cb50: the HUD editor's element, hidden: nothing to do. */
void frontend::menuresults::hudElementHidden(nfs::App* )
{
}

/* 0x470390: the side by side table has nothing to do on a pass. */
void frontend::menuresults::headToHeadPass(nfs::App* )
{
}

/* 0x473010: a comparison with the intro's flag, for no one. */
void frontend::menuresults::skipIntroCompare(nfs::App* )
{
}

/* 0x460760: the buttons' pulse starts again from its brightest, as the
 * selected item changes. */
void frontend::menuresults::resetButtonPulse(nfs::App* app)
{
    arena::put(app, 0x559fdc, 0xff);
}

/* 0x465d60: no chrome, no glow. */
void frontend::menuresults::clearMenuArtSlots(nfs::App* app)
{
    clearMenuArt(app);
}

/* 0x4654c0: the two values on the stack kept, in the slots at 0x678954.  What
 * is left in eax is the first. */
nfs::u32 frontend::menuresults::setSliderComponents(App* app, u32 first, u32 second)
{
    arena::put(app, 0x678958, second);
    arena::put(app, 0x678954, first);
    return first;
}

nfs::u32 frontend::menuresults::drawColumnSortMark(App* app, u32 topLeft, u32 widthHeight, u32 shape)
{
    return drawSortMark(app, topLeft, widthHeight, shape);
}

nfs::u32 frontend::menuresults::resultsSortMark(App* app, u32 item)
{
    return drawTableSortMark<ResultsItem>(app, item);
}

nfs::u32 frontend::menuresults::standingsSortMark(App* app, u32 item)
{
    return drawTableSortMark<StandingsItem>(app, item);
}

nfs::u32 frontend::menuresults::roundsSortMark(App* app, u32 item)
{
    return drawTableSortMark<StandingsItem>(app, item);
}

nfs::u32 frontend::menuresults::resultsTableKey(App* app, u32 item, u32, u32 key)
{
    return resultsKey(app, item, std::uint16_t(key));
}

void frontend::menuresults::standingsTableLayout(App* app, u32 item)
{
    layoutTable<StandingsItem>(app, item, kResultsCount);
}

nfs::u32 frontend::menuresults::standingsTableKey(App* app, u32 item, u32, u32 key)
{
    return standingsKey(app, item, std::uint16_t(key), false, kResultsCount);
}

void frontend::menuresults::roundsTableShown(App* app, u32 item)
{
    roundsOnShow(app, item);
}

void frontend::menuresults::roundsTableLayout(App* app, u32 item)
{
    layoutTable<StandingsItem>(app, item, kRoundsCount);
}

nfs::u32 frontend::menuresults::roundsTableKey(App* app, u32 item, u32, u32 key)
{
    return standingsKey(app, item, std::uint16_t(key), true, kRoundsCount);
}

void frontend::menuresults::headToHeadShown(App* app, u32 item)
{
    sideBySideOnShow(app, item);
}

nfs::u32 frontend::menuresults::headToHeadDraw(App* app, u32 item)
{
    drawSideBySide(app, item);
    return 0;
}

/* 0x477c00: the flag at 0x55d000 down. */
nfs::u32 frontend::menuresults::clearLoadFlag(App* app)
{
    arena::put(app, kLoadFlag, 0);
    return 0;
}

}
