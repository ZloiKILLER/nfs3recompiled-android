#include "native_frontend_hudelements.h"
#include "crt.h"
#include "game_settings.h"
#include "native_carstate.h"
#include "native_frontend.h"
#include "native_frontend_hudrecords.h"
#include "native_frontend_hudlayout.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_raceloop.h"
#include "native_frontend_renderhud.h"
#include "native_graphics.h"
#include "port_hud.h"
#include "port_text.h"
#include "native_vertices.h"
#include "native_render.h"
#include <nfs3hp.h>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>

/* The race's HUD above the port's own drawing (port_hud.cpp), decompiled:
 *
 *   the elements     one instrument of the HUD drawn, by the kind of element it
 *                    is, as the pause screens' editor shows it, each element an
 *                    item there (0x45ab30, from the widget 0x45bcb0), and one
 *                    made again for the rectangle it now has (0x4853c0);
 *   the map's pane   stepped on in a split screen until both players' agree
 *                    (0x48e920);
 *   the HUD's text   a time, a percentage and a count, "Lap 2/3", a place among
 *                    so many and an ordinal's letters, formatted and handed to the
 *                    aligned text at 0x4897f0;
 *   the HUD's lines  a triangle and a line of the markers', with their clip
 *                    codes, and the line mesh's two ends.
 *
 * The HUD's state stays in arena memory, where the port's functions read it.
 *
 * Each function is a typed core in frontend::hudelements (native_frontend_hudelements.h).  A core of this file
 * calls another, and those of the HUD's other files (native_frontend_hudrecords.cpp, _hudz.cpp), as C++
 *, and the typed cores of other files too. */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::Float;
using nfs::u32;
using nfs::s32;

/* fild, fld and 0x4dfd56 with fistp (fe::FloatMath's) as plain values: no x87 behind them. */
class FloatMath
{
public:
    explicit FloatMath(Arena& arena) : m_guest(arena) {}
    static Float integer(std::int32_t value) { return Float(s32(value)); }
    Float load(u32 address) const { return Float(m_guest.floatAt(address)); }
    std::int32_t truncated(const Float& value)
    {
        const double chopped = crt::chop(m_guest.app(), double(value));
        return fp::toInteger<s32>(chopped);  // fistp
    }

private:
    Arena& m_guest;
};

// The numbers the elements show.
constexpr u32 kLapTime = 0x72522c;
constexpr u32 kPosition = 0x725234;

// A car, as 0x422bd0 gives it.
constexpr u32 kCarFlags = 0x200;             // byte; kCarIsCop: the cop's form of the HUD
constexpr std::uint8_t kCarIsCop = 0x20;
constexpr u32 kCarRatioA = 0x2c8;
constexpr u32 kCarRatioB = 0x2cc;
constexpr u32 kCarCount = 0x2d8;             // the count under a percentage
constexpr u32 kCarGood = 0x2dc;              // the percentage's part
constexpr u32 kCarOther = 0x2e0;             // and the rest of its whole
constexpr u32 kCarGear = 0x50b;              // byte
constexpr u32 kCarData = 0x528;              // its numbers: kDataGears, kDataRevLimit
constexpr u32 kCarRevs = 0x590;
constexpr u32 kDataGears = 8;
constexpr u32 kDataRevLimit = 0x1c4;

// The HUD's records (native_frontend_hudedit.cpp), by seat and by form.
constexpr u32 kRecordsPerSeat = 0x348;
constexpr u32 kRecordsPerForm = 0x1a4;
constexpr u32 kRectangleBytes = 16;

// The kinds of element, a rectangle each, by what they draw.
enum Kind : u32
{
    kSpeedFigures = 0,
    kSpeedDial = 1,
    kRevFigures = 2,
    kRevDial = 3,
    kLaps = 4,
    kLapTimeText = 5,
    kGrid = 6,
    kPercentAndCount = 7,
    kStartLights = 8,
    kKind9 = 9,
    kPlace = 10,
    kTimeZero = 11,
    kLabelLine = 12,
    kStandings = 13,
    kRatioFirst = 14,
    kKeyLine = 15,
    kSegmentMeter = 16,
    kMap = 17,
    kMarkers = 18,
    kRatioSecond = 19,
    kLabelRows = 20,
    kPanel = 21,
    kCopMap = 22,
};

/* The car a view looks at (0x422bd0, as C++). */
u32 cameraTarget(Arena& arena, u32 view)
{
    return carstate::targetOfCamera(arena.app(), view);
}

/* A render state set (0x431900, as C++). */
void renderState(Arena& arena, u32 state, u32 value)
{
    graphics::stateAnswer(arena.app(), state, value);
}

/* Line `number` of the language's text (0x4d1850, as C++; the word it is handed besides is 0: only a name past
 * the lines reads it). */
u32 languageLine(Arena& arena, std::uint32_t number)
{
    return u32(port::text::host::lineText(arena.app(), std::int32_t(number), 0u));
}

/* Whether a car is a cop's, as 0 or 1: the form of the HUD its view has. */
u32 formOf(const Arena& arena, u32 car)
{
    return (arena.byte(car + kCarFlags) & kCarIsCop) != 0 ? 1 : 0;
}

/* The queue's quads drawn. */
void flushQueue(Arena& arena, u32 queue)
{
    port::text::quadsFlushed(arena.app(), queue);
}

/* The queue's quad of the four corners from `first`. */
void queueQuad(Arena& arena, u32 queue, u32 first)
{
    port::text::quadQueued(arena.app(), queue, first, first + 1, first + 2, first + 3);
}

void unqueueQuad(Arena& arena, u32 queue, u32 first)
{
    port::text::quadUnqueued(arena.app(), queue, first, first + 1, first + 2, first + 3);
}

/* ---------------------------------------------------------------------------
 * An element made again: 0x4853c0
 * ------------------------------------------------------------------------- */

constexpr u32 kViewWidth = 0x7cdac8;
constexpr u32 kViewHeight = 0x7cdacc;

/* The start lights stand in one place on both players' screens: the rectangle
 * just set, by seat 1 or seat 2, copied to the other's and made again there. */
void shareStartLights(Arena& arena, u32 seat, u32 form, u32 width, u32 height)
{
    if (seat != 1 && seat != 2)
        return;
    const u32 otherSeat = 3 - seat;
    const u32 otherView = seat == 1 ? 1 : 0;
    const u32 otherForm = formOf(arena, cameraTarget(arena, otherView));
    gameSettings(arena).hudOf(otherSeat, otherForm).rects[kStartLights] = gameSettings(arena).hudOf(seat, form).rects[kStartLights];
    render::hudRectPlaced(arena.app(), otherView, kStartLights, width, height);
    frontend::hudlayout::setAlignments(arena.app(), otherView);
}

}  // namespace

/* 0x4853c0: one element of a view's HUD made again for the rectangle it now
 * has.  A dial's band comes with the forms that
 * have one; a kind with nothing of its own goes without. */
nfs::u32 frontend::hudelements::rebuildElement(App* app, u32 view, u32 element)
{
    Arena arena(app);
    const u32 width = arena.dword(kViewWidth), height = arena.dword(kViewHeight);
    const u32 seat = view + (gameSettings(arena).playMode == 1 ? 1 : 0);
    const u32 form = formOf(arena, cameraTarget(arena, view));
    if (element == kStartLights)
        shareStartLights(arena, seat, form, width, height);
    render::hudRectPlaced(app, view, element, width, height);
    const u32 placed = hudlayout::setAlignments(app, view);
    const u32 seatBytes = seat * kRecordsPerSeat, formBytes = form * kRecordsPerForm;
    const u32 recordBytes = seatBytes + formBytes;
    switch (element)
    {
    case kSpeedFigures:
        return render::hudPicturePlaced(app, view);
    case kSpeedDial:
    {
        render::hudPicturePlaced(app, view);
        const u32 shown = gameSettings(arena).hudAt(recordBytes).speedometerForm;
        if (shown == 4 || shown == 2)
            return render::hudBandBuilt(app, view);
        return recordBytes;
    }
    case kRevFigures:
        return render::hudDialPlaced(app, view);
    case kRevDial:
    {
        render::hudDialPlaced(app, view);
        const u32 shown = gameSettings(arena).hudAt(recordBytes).tachometerForm;
        if (shown == 2 || shown == 3)
            return render::hudBandBuilt(app, view);
        return recordBytes;
    }
    case kGrid:
        return hudlayout::layGrid(app, view);
    case kStartLights:
        return hudlayout::layReplayBar(app, view);
    case kKind9:
        raceloop::viewsLayout(app, form);
        return renderhud::fitFrameToScreen(app);
    case kStandings:
    case kLabelRows:
        return render::hudTablePlaced(app, view);
    case kSegmentMeter:
        return hudlayout::layNothing(app, view);
    case kMap:
    case kCopMap:
        // 0x48d110's core.
        port::hud::hudViewsOf(app, view);
        return render::hudPanelPlaced(app, view);
    case kMarkers:
        return hudlayout::layMarkersFrame(app, view, width);
    case kPanel:
        return hudlayout::layPanel(app, view);
    default:
        // A kind with nothing of its own gives the jump table's index;
        // one past the table what placing it gave.
        return element <= kCopMap ? element : placed;
    }
}

namespace
{

/* ---------------------------------------------------------------------------
 * An element drawn: 0x45ab30
 * ------------------------------------------------------------------------- */

// An element's item.
constexpr u32 kItemKind = 0x3c;              // its kind; the second view's from kKindsPerView on
constexpr u32 kItemLeftAlone = 0x70;         // nonzero: the editor's pointer is not on it
constexpr std::int32_t kKindsPerView = 23;

// The rectangles the elements are drawn in, by view and kind.
constexpr u32 kBoxes = 0x749758;
constexpr u32 kBoxesPerView = 0x170;
constexpr u32 kBoxLeft = 0, kBoxTop = 4, kBoxRight = 8, kBoxBottom = 0xc;
// How each kind's text is aligned, by view and kind.
constexpr u32 kAlignments = 0x725690;
constexpr u32 kAlignmentsPerView = 0x5c;

constexpr u32 kPulse = 0x79c1a4;             // counts on, frame by frame
constexpr u32 kDisplayFlags = 0x7a3a58;      // byte
constexpr std::uint8_t kCardWithAlpha = 2;
constexpr u32 kStateShape = 0x2bf;           // set around what is drawn apart on a card with alpha

constexpr u32 kColourGrey = 0xffa0a0a0;
constexpr u32 kColourWhite = 0xffffffff;
constexpr u32 kColourRow = 0xff707070;
constexpr u32 kColourNoAlpha = 0x7fffffff;

// The text's scales.
constexpr u32 kScaleSmall = 0x791b3c;
constexpr u32 kScaleRows = 0x791b4c;
constexpr u32 kScaleLabel = 0x791b50;
constexpr u32 kScaleLarge = 0x791b54;
constexpr u32 kFullScaleSpeed = 0x42b2d1ec;  // a float, 89.41: the speed at which a speedometer is full

// The vertex groups and queues.
constexpr u32 kBackQueue = 0x725748;         // the panels behind the instruments
constexpr u32 kBackVertices = 0x725758;      // their corners, 0x20 each: x and y first
constexpr u32 kDialQueue = 0x749a38;
constexpr u32 kOverQueue = 0x76da48;
constexpr u32 kBackQuads = 0x791adc;         // the first of the back queue's corners
constexpr u32 kBackGroup = 0x791ad8;
constexpr u32 kSpeedGroup = 0x791ac4;
constexpr u32 kSpeedQuads = 0x791ad0;
constexpr u32 kSpeedVertices = 0x791b38;
constexpr u32 kRevGroup = 0x791b30;
constexpr u32 kRevQuads = 0x791b24;
constexpr u32 kRevVertices = 0x791b2c;
constexpr u32 kMapGroup = 0x791b48;
constexpr u32 kMapQuads = 0x791b20;
constexpr u32 kPanelQuads = 0x791acc;
constexpr u32 kLightsA = 0x749a40;
constexpr u32 kLightsB = 0x749a44;

constexpr u32 kListWidths = 0x724780;        // by view

// The port's functions the elements end in.

/* What 0x45ab30 works out for every kind. */
struct Element
{
    Arena& arena;
    u32 item;
    u32 view;       // 0 or 1
    u32 kind;
    u32 car;        // the car the view looks at
    u32 colour;
    u32 top;        // the box's top and the text's alignment, as they were at the start
    u32 alignment;

    u32 box(u32 field) const { return arena.dword(kBoxes + view * kBoxesPerView + kind * kRectangleBytes + field); }
    bool leftAlone() const { return arena.dword(item + kItemLeftAlone) != 0; }
    bool cardWithAlpha() const { return (arena.byte(kDisplayFlags) & kCardWithAlpha) != 0; }
};

/* The HUD's text drawn aligned (port_hud's), as C++. */
void alignedText(Arena& arena, u32 text, u32 scale, u32 colour, u32 x, u32 dx, u32 y, u32 mode)
{
    port::hud::textAlignedOf(arena.app(), text, scale, colour, x, dx, y, mode);
}

/* A line of the language's text at its place in the element's box, in `scale`, the box read before the line. */
void drawLanguageLine(Arena& arena, const Element& e, u32 scale, std::uint32_t line)
{
    const u32 left = e.box(kBoxLeft), right = e.box(kBoxRight);
    const u32 text = languageLine(arena, line);
    alignedText(arena, text, scale, e.colour, left, right, e.top, e.alignment);
}

/* The gears' list down a speedometer's side: the chosen one and the last in
 * colours of their own when the editor's pointer is elsewhere. */
void drawGearRows(const Element& e, u32 left, u32 right, u32 bottom)
{
    Arena& arena = e.arena;
    const bool leftAlone = e.leftAlone();
    const u32 scale = arena.dword(kScaleLarge);
    const u32 gear = arena.byte(e.car + kCarGear);
    const u32 gears = arena.dword(arena.dword(e.car + kCarData) + kDataGears) - 2;
    if (leftAlone)
    {
        port::hud::listRowsOf(arena.app(), gears, gear, 0u, scale, kColourRow, kColourGrey,
                                                    0u, left, right, bottom);
    }
    else
    {
        port::hud::listRowsOf(arena.app(), gears, gear, 0u, scale, e.colour, e.colour,
                                                    e.colour, left, right, bottom);
    }
}

/* The frame around the element's item, for the one the editor's pointer is on. */
void frameItem(const Element& e)
{
    frontend::gamesession::itemFrame(e.arena.app(), e.item, e.colour & kColourNoAlpha);
}

/* Kind 0: the speed in figures, and the gears' rows in the box's right part. */
void drawSpeedFigures(const Element& e)
{
    constexpr double kRowsShare = 0.75;  // [0x539bfc]
    Arena& arena = e.arena;
    const u32 seat = (gameSettings(arena).playMode == 1 ? 1 : 0) + e.view;
    const u32 form = gameSettings(arena).hudOf(seat, formOf(arena, e.car)).speedometerForm;
    const u32 firstUnits = form == 1 || form == 2 ? 1 : 0;
    port::hud::percentTextOf(arena.app(), kFullScaleSpeed, firstUnits,
                                                   arena.dword(kScaleLabel), e.colour, e.box(kBoxRight), e.top);
    FloatMath math(arena);
    const Float left = FloatMath::integer(std::int32_t(e.box(kBoxLeft)));
    const Float right = FloatMath::integer(std::int32_t(e.box(kBoxRight)));
    const float rightStored = float(right);
    const float rows = float(fp::mul(fp::sub(right, left), Float(kRowsShare)));
    const float rowsLeft = float(fp::sub(Float(rightStored), Float(rows)));
    const u32 rowsRight = u32(math.truncated(Float(rightStored)));
    const u32 rowsStart = u32(math.truncated(Float(rowsLeft)));
    drawGearRows(e, rowsStart, rowsRight, e.box(kBoxBottom));
}

/* Kind 1: the speedometer's dial, its needle and the gears' rows. */
void drawSpeedDial(const Element& e)
{
    Arena& arena = e.arena;
    const u32 view = e.view;
    const u32 seat = view + (gameSettings(arena).playMode == 1 ? 1 : 0);
    const u32 form = formOf(arena, e.car);
    port::hud::indicatorGeometryOf(arena.app(), view, kFullScaleSpeed,
                                                         e.colour);
    frontend::hudlayout::placeDialArt(arena.app(), seat, form,
                                                         arena.dword(kSpeedVertices) + (view << 8));
    frontend::renderhud::queueEightQuads(arena.app(), arena.dword(kSpeedGroup) + (view << 5));
    const u32 quads = arena.dword(kSpeedQuads) + view * 8;
    queueQuad(arena, kDialQueue, quads);
    queueQuad(arena, kDialQueue, quads + 4);
    drawGearRows(e, e.box(kBoxLeft), e.box(kBoxRight), e.box(kBoxBottom));
    flushQueue(arena, kDialQueue);
    if (!e.cardWithAlpha() || e.leftAlone())
        return;
    unqueueQuad(arena, kDialQueue, quads);
    frameItem(e);
}

/* Kind 2: the revs in figures. */
void drawRevFigures(const Element& e)
{
    Arena& arena = e.arena;
    port::hud::timeTextOf(arena.app(), arena.dword(e.car + kCarRevs),
                                                arena.dword(kScaleLabel), arena.dword(kScaleLarge), e.colour,
                                                e.box(kBoxRight), e.top);
}

/* Kind 3: the tachometer: its corners' texture coordinates for the size of its
 * art, half a texel in, and moved across to this view's part of it; its centre
 * and scales; its quad and its needle. */
void drawRevDial(const Element& e)
{
    constexpr u32 kArtWidth = 0x791ae8, kArtHeight = 0x791aea;  // words
    constexpr float kDoubled = 2.0f;  // [0x539c04]
    constexpr float kArtExtent = 64.0f;  // [0x539c08]
    constexpr double kFirstViewShift = 0.5;  // [0x539c0c]
    constexpr double kSecondViewShift = 0.75;  // [0x539bfc]; 0.5 and 0.75
    constexpr float kHalf = 0.5f;  // [0x539c14]
    constexpr float kToTextScale = 4.0f;  // [0x539c18]
    constexpr float kToNeedleScale = 21.333334f;  // [0x539c1c]; 4.0 and 21.33
    constexpr u32 kDialScale = 0x724760;     // by view
    constexpr u32 kNeedleScale = 0x724758;   // by view
    constexpr u32 kTextScale = 0x724778;     // by view
    constexpr u32 kDialCentre = 0x724768;    // by view, x and y
    constexpr u32 kViewVertices = 0xe0;
    constexpr u32 kU0 = 0x18, kV0 = 0x1c, kU1 = 0x38, kV1 = 0x3c, kU2 = 0x58, kV2 = 0x5c, kU3 = 0x78, kV3 = 0x7c;
    constexpr u32 kFirstX = 0, kFirstY = 4, kThirdX = 0x40, kThirdY = 0x44;

    Arena& arena = e.arena;
    const u32 view = e.view;
    const u32 corners = arena.dword(kRevVertices) + view * kViewVertices;

    const Float one(1.0);
    const Float doubled(kDoubled);
    const Float extent(kArtExtent);
    const Float artWidth = FloatMath::integer(arena.word(kArtWidth));
    const Float artHeight = FloatMath::integer(arena.word(kArtHeight));
    const float halfU = float(fp::div(one, fp::mul(artWidth, doubled)));
    const float halfV = float(fp::div(one, fp::mul(doubled, artHeight)));
    const float endU = float(fp::sub(fp::div(extent, artWidth), Float(halfU)));
    const float endV = float(fp::sub(fp::div(extent, artHeight), Float(halfV)));
    arena.setFloat(corners + kU0, halfU);
    arena.setFloat(corners + kV0, halfV);
    arena.setFloat(corners + kU1, endU);
    arena.setFloat(corners + kV1, halfV);
    arena.setFloat(corners + kU2, endU);
    arena.setFloat(corners + kV2, endV);
    arena.setFloat(corners + kU3, halfU);
    arena.setFloat(corners + kV3, endV);

    const Float shift = Float(view != 0 ? kSecondViewShift : kFirstViewShift);
    for (const u32 u : { kU0, kU1, kU2, kU3 })
        arena.setFloat(corners + u, float(fp::add(Float(arena.floatAt(corners + u)), shift)));

    const Float scale(arena.floatAt(kDialScale + view * 4));
    const Float half(kHalf);
    const Float sumX = fp::add(Float(arena.floatAt(corners + kFirstX)), Float(arena.floatAt(corners + kThirdX)));
    const Float sumY = fp::add(Float(arena.floatAt(corners + kFirstY)), Float(arena.floatAt(corners + kThirdY)));
    arena.setFloat(kDialCentre + view * 8, float(fp::mul(sumX, half)));
    arena.setFloat(kDialCentre + view * 8 + 4, float(fp::mul(half, sumY)));
    arena.setFloat(kTextScale + view * 4, float(fp::mul(scale, Float(kToTextScale))));
    arena.setFloat(kNeedleScale + view * 4, float(fp::mul(scale, Float(kToNeedleScale))));

    frontend::renderhud::queueEightQuads(arena.app(), arena.dword(kRevGroup) + (view << 5));
    const u32 quad = arena.dword(kRevQuads) + view * 7;
    queueQuad(arena, kDialQueue, quad);
    const u32 limit = arena.dword(arena.dword(e.car + kCarData) + kDataRevLimit);
    const u32 revs = arena.dword(e.car + kCarRevs);
    port::hud::indicatorQuadOf(arena.app(), view, revs, limit, e.colour);
    flushQueue(arena, kDialQueue);
    unqueueQuad(arena, kDialQueue, quad);
    if (!e.cardWithAlpha() || e.leftAlone())
        return;
    frameItem(e);
}

/* Kind 7: what share a car's two numbers make, in percent, and a count. */
void drawPercent(const Element& e)
{
    Arena& arena = e.arena;
    const u32 part = arena.dword(e.car + kCarGood);
    const u32 whole = part + arena.dword(e.car + kCarOther);
    // idiv, its dividend sign extended; the quotient's low half.
    const u32 percent = whole != 0 ? u32(std::int64_t(s32(part * 100)) / s32(whole)) : 100;
    frontend::hudelements::drawPercentAndCount(
        arena.app(), percent, arena.dword(e.car + kCarCount), arena.dword(kScaleSmall), e.colour, e.box(kBoxLeft),
        e.box(kBoxRight), e.top, e.alignment);
}

/* Kind 10: the place among the racers; in the first language with its letters,
 * for which it takes the large scale too. */
void drawPlace(const Element& e)
{
    Arena& arena = e.arena;
    const bool plain = gameSettings(arena).language != 0;
    const u32 left = e.box(kBoxLeft), right = e.box(kBoxRight);
    const u32 small = arena.dword(kScaleSmall);
    if (plain)
    {
        const u32 among = frontend::raceloop::racerCount(arena.app());
        frontend::hudelements::drawPlaceAmong(arena.app(), arena.dword(kPosition), among, small,
                                                                e.colour, left, right, e.top, e.alignment);
        return;
    }
    const u32 large = arena.dword(kScaleLarge);
    const u32 among = frontend::raceloop::racerCount(arena.app());
    port::hud::rankTextOf(arena.app(), arena.dword(kPosition), among, large, small,
                                                e.colour, left, right, e.top, e.alignment);
}

/* The panel behind a list: its quad queued, on a card without alpha. */
void queueListPanel(const Element& e)
{
    Arena& arena = e.arena;
    if (e.cardWithAlpha())
        return;
    queueQuad(arena, kBackQueue, arena.dword(kBackQuads) + e.view * 4);
    frontend::renderhud::queueEightQuads(arena.app(), arena.dword(kBackGroup) + (e.view << 5));
}

/* The list's panel, its first and third corners, as a flat rectangle in the
 * colour without its alpha: for the element the editor's pointer is on. */
void frameListPanel(const Element& e)
{
    constexpr u32 kFirstX = 0, kFirstY = 4, kThirdX = 0x40, kThirdY = 0x44;
    Arena& arena = e.arena;
    if (e.leftAlone())
        return;
    const u32 corner = kBackVertices + ((arena.dword(kBackQuads) + e.view * 4) << 5);
    FloatMath math(arena);
    const u32 bottom = u32(math.truncated(math.load(corner + kThirdY)));
    const u32 right = u32(math.truncated(math.load(corner + kThirdX)));
    const u32 top = u32(math.truncated(math.load(corner + kFirstY)));
    const u32 left = u32(math.truncated(math.load(corner + kFirstX)));
    graphics::flatRectangle(arena.app(), left, top, right, bottom, e.colour & kColourNoAlpha);
}

/* Kind 13: the standings: its rectangle's element made again first, as they grow. */
void drawStandings(const Element& e)
{
    Arena& arena = e.arena;
    // The view the game's code hands it is not read.
    frontend::renderhud::prepareStandings(arena.app(), e.car);
    frontend::hudelements::rebuildElement(arena.app(), e.view, kStandings);
    queueListPanel(e);
    port::hud::standingsOf(arena.app(), arena.dword(kScaleRows),
                                                 e.box(kBoxLeft), arena.dword(kListWidths + e.view * 4), e.view);
    frameListPanel(e);
}

/* Kind 20: the list of labels. */
void drawLabelRows(const Element& e)
{
    Arena& arena = e.arena;
    queueListPanel(e);
    port::hud::labelRowsOf(arena.app(), e.view, arena.dword(kScaleRows),
                                                 e.box(kBoxLeft), e.box(kBoxRight), arena.dword(kListWidths + e.view * 4));
    frameListPanel(e);
}

/* Kinds 17 and 22: the track's map and what is on it (its panel on a card without
 * alpha), then the mesh of its lines and the queues, the last under kStateShape on
 * a card with alpha. */
void drawMap(const Element& e)
{
    Arena& arena = e.arena;
    const u32 view = e.view;
    port::hud::mapPointsOf(arena.app(), view, e.car);
    frontend::renderhud::queueEightQuads(arena.app(), arena.dword(kMapGroup) + (view << 5));
    if (!e.cardWithAlpha())
    {
        const u32 quad = arena.dword(kMapQuads) + view * 4;
        queueQuad(arena, kBackQueue, quad);
        flushQueue(arena, kBackQueue);
        unqueueQuad(arena, kBackQueue, quad);
    }
    frontend::hudelements::flushLines(arena.app());
    flushQueue(arena, kDialQueue);
    if (e.cardWithAlpha())
        renderState(arena, kStateShape, 1);
    flushQueue(arena, kOverQueue);
    if (e.cardWithAlpha())
        renderState(arena, kStateShape, 0);
}

/* Kind 8: the fonts and the views' text flushed, the lights lit, the bands drawn. */
void drawLights(const Element& e)
{
    Arena& arena = e.arena;
    port::text::host::fontsDrawn(arena.app());
    frontend::hudlayout::unqueueViewQuads(arena.app(), 0);
    if (gameSettings(arena).playMode == 1)
        frontend::hudlayout::unqueueViewQuads(arena.app(), 1);
    arena.setDword(kLightsB, 0);
    arena.setDword(kLightsA, 0);
    render::startLightsDrawn(arena.app(), 0xc, 5, 8, 3, 0);
    flushQueue(arena, kDialQueue);
    render::hudBandBuilt(arena.app(), 0);
    if (gameSettings(arena).playMode == 1)
    {
        render::hudBandBuilt(arena.app(), 1);
    }
}

/* Kind 6: the grid in the colour, or none when the editor's pointer is elsewhere,
 * and its second pass under kStateShape on a card with alpha. */
void drawGrid(const Element& e)
{
    Arena& arena = e.arena;
    frontend::hudlayout::setGridHighlight(arena.app(), 0, e.view, e.leftAlone() ? 0 : e.colour);
    if (!e.cardWithAlpha())
        return;
    renderState(arena, kStateShape, 1);
    frontend::hudlayout::drawGridHighlight(arena.app(), e.view);
    renderState(arena, kStateShape, 0);
}

/* An element's colour: white or grey, by its kind, when the editor's pointer is
 * elsewhere; on it, a pulse of the frame's counter. */
u32 elementColour(Arena& arena, u32 item, u32 kind)
{
    if (arena.dword(item + kItemLeftAlone) != 0)
        return frontend::renderhud::kindIsText(arena.app(), kind) != 0 ? kColourGrey : kColourWhite;
    std::uint8_t pulse = std::uint8_t((arena.dword(kPulse) & 0x7f) * 2);
    if (pulse > 0x7f)
        pulse = std::uint8_t(0xff - pulse);
    const std::uint8_t rest = std::uint8_t(0x80 - pulse);
    const u32 low = rest > 0x40 ? 0x40 : rest;
    return 0xff000000 | ((pulse + 0x80u) << 16) | (low << 8) | low;
}

}  // namespace

/* 0x45ab30: an element of the HUD drawn for its view, `item` its item. */
void frontend::hudelements::drawElement(App* app, u32 item)
{
    Arena arena(app);
    constexpr std::uint32_t kLabelLineId = 0x5fd, kKeyLineId = 0x151;
    constexpr u32 kKeyAlignment = 4;
    constexpr u32 kKeyColour = 0x9ffafa00, kMeterColour = 0xff151f1f, kMarkersColour = 0x8f004f00;

    const std::int32_t number = std::int32_t(arena.dword(item + kItemKind));
    const u32 view = number >= kKindsPerView ? 1 : 0;
    const u32 kind = u32(view != 0 ? number - kKindsPerView : number);
    const u32 top = arena.dword(kBoxes + view * kBoxesPerView + kind * kRectangleBytes + kBoxTop);
    const u32 alignment = arena.dword(kAlignments + view * kAlignmentsPerView + kind * 4);
    const u32 car = cameraTarget(arena, view);
    const u32 colour = elementColour(arena, item, kind);
    const Element e{ arena, item, view, kind, car, colour, top, alignment };
    const u32 small = arena.dword(kScaleSmall);
    switch (kind)
    {
    case kSpeedFigures:
        drawSpeedFigures(e);
        break;
    case kSpeedDial:
        drawSpeedDial(e);
        break;
    case kRevFigures:
        drawRevFigures(e);
        break;
    case kRevDial:
        drawRevDial(e);
        break;
    case kLaps:
        drawLaps(app, 0, gameSettings(arena).laps, small, colour, e.box(kBoxLeft),
                                          e.box(kBoxRight), top, alignment);
        break;
    case kLapTimeText:
        drawTime(app, arena.dword(kLapTime), small, colour, e.box(kBoxLeft),
                                          e.box(kBoxRight), top, alignment);
        break;
    case kGrid:
        drawGrid(e);
        break;
    case kPercentAndCount:
        drawPercent(e);
        break;
    case kStartLights:
        drawLights(e);
        break;
    case kKind9:
        hudlayout::flushFrameQueue(app);
        if (!e.leftAlone())
            frameItem(e);
        break;
    case kPlace:
        drawPlace(e);
        break;
    case kTimeZero:
        drawTime(app, 0, small, colour, e.box(kBoxLeft), e.box(kBoxRight), top,
                                          alignment);
        break;
    case kLabelLine:
        drawLanguageLine(arena, e, arena.dword(kScaleLarge), kLabelLineId);
        break;
    case kStandings:
        drawStandings(e);
        break;
    case kRatioFirst:
        drawRatio(app, arena.dword(car + kCarRatioA), gameSettings(arena).pursuitOutCount,
                                           small, colour, e.box(kBoxLeft), e.box(kBoxRight), top, alignment);
        break;
    case kKeyLine:
    {
        Element line = e;
        line.colour = e.leftAlone() ? kKeyColour : colour;
        line.top = e.box(kBoxTop);
        line.alignment = kKeyAlignment;
        drawLanguageLine(arena, line, small, kKeyLineId);
        break;
    }
    case kSegmentMeter:
    {
        const u32 meterColour = e.leftAlone() ? kMeterColour : colour;
        const u32 left = e.box(kBoxLeft), meterTop = e.box(kBoxTop);
        render::meterDrawn(arena.app(), view, left, meterTop, e.box(kBoxRight) - left,
                                                 e.box(kBoxBottom) - meterTop, u32(-1), meterColour);
        break;
    }
    case kMap:
    case kCopMap:
        drawMap(e);
        break;
    case kMarkers:
    {
        const u32 markerColour = e.leftAlone() ? kMarkersColour : colour;
        port::hud::markersOf(app, view, car, car, markerColour);
        break;
    }
    case kRatioSecond:
        drawRatio(app, arena.dword(car + kCarRatioB), gameSettings(arena).pursuitWinCount,
                                           small, colour, e.box(kBoxLeft), e.box(kBoxRight), top, alignment);
        break;
    case kLabelRows:
        drawLabelRows(e);
        break;
    case kPanel:
        queueQuad(arena, kDialQueue, arena.dword(kPanelQuads) + view * 4);
        flushQueue(arena, kDialQueue);
        break;
    default:
        break;
    }
}

namespace
{

/* ---------------------------------------------------------------------------
 * The map's pane: 0x48e920
 * ------------------------------------------------------------------------- */

}  // namespace

/* 0x48e920: the first view's map stepped on and, in a split screen, the second's
 * until both are of one style and either both or neither as wide as the view
 * (the kind of map each has by its form).  Five steps go through all a map can
 * be; no more are made, as a small map the player has made as wide as the view
 * leaves the two with nothing to agree on. */
void frontend::hudelements::stepMapPanes(App* app)
{
    Arena arena(app);
    port::hud::paneStepOf(app, 0u);
    if (gameSettings(arena).playMode != 1)
        return;
    const u32 firstForm = formOf(arena, cameraTarget(arena, 0));
    const u32 secondForm = formOf(arena, cameraTarget(arena, 1));
    const HudRecord& first = gameSettings(arena).hudOf(1, firstForm);
    const HudRecord& second = gameSettings(arena).hudOf(2, secondForm);
    const HudRect& firstBox = first.rects[firstForm != 0 ? kCopMap : kMap];
    const HudRect& secondBox = second.rects[secondForm != 0 ? kCopMap : kMap];
    // The test the step itself goes by (paneStepped): a small map moved to the left edge is still a small one.
    const auto full = [](const HudRect& box) { return (box.leftBits & 0x7fffffff) == 0 && box.rightBits == 0x3f800000; };
    for (int step = 0; step < 5; ++step)
    {
        if (first.mapStyle == second.mapStyle && full(firstBox) == full(secondBox))
            return;
        port::hud::paneStepOf(app, 1u);
    }
}

namespace
{

/* ---------------------------------------------------------------------------
 * The HUD's text
 * ------------------------------------------------------------------------- */

constexpr ArenaString kLettersTh{ 0x53b7cc, "th" };
constexpr ArenaString kLettersSt{ 0x53b7d0, "st" };
constexpr ArenaString kLettersNd{ 0x53b7d4, "nd" };
constexpr ArenaString kLettersRd{ 0x53b7d8, "rd" };
constexpr ArenaString kLettersStrings[] = { kLettersTh, kLettersSt, kLettersNd, kLettersRd };

}  // namespace

/* 0x4896f0: the letters after a place: "st", "nd", "rd", or "th" for 4 to 20
 * and all the rest. */
nfs::u32 frontend::hudelements::ordinalLetters(App*, u32 number)
{
    const std::int32_t place = std::int32_t(number);
    if (place > 3 && place < 21)
        return kLettersTh.address;
    switch (place % 10)
    {
    case 1:
        return kLettersSt.address;
    case 2:
        return kLettersNd.address;
    case 3:
        return kLettersRd.address;
    default:
        return kLettersTh.address;
    }
}

namespace
{

/* A time's formats, by language. */
constexpr u32 kTimeFormats = 0x55d6cc;

}  // namespace

/* 0x489750: a time in 64ths of a second, written without its sign into `buffer`
 * (a host text) as minutes, seconds and hundredths, in the language's format. */
nfs::u32 frontend::hudelements::formatTime(App* app, char* buffer, u32 timeWord)
{
    Arena arena(app);
    const std::int32_t time = std::int32_t(timeWord);
    constexpr std::int32_t kTicksPerSecond = 64, kSecondsPerMinute = 60;
    const std::int32_t magnitude = time > 0 ? time : std::int32_t(u32(0) - u32(time));
    const std::int32_t seconds = magnitude / kTicksPerSecond;
    const std::int32_t hundredths = (magnitude % kTicksPerSecond) * 100 / kTicksPerSecond;
    const u32 format = arena.dword(kTimeFormats + gameSettings(arena).language * 4);
    const u32 written = crt::host::sprintf(arena.app(), buffer, format, arena::Words{u32(seconds / kSecondsPerMinute), u32(seconds % kSecondsPerMinute), u32(hundredths)});
    return written;
}

namespace
{

constexpr u32 kTextBufferBytes = 0x100;

/* What 0x4897f0 takes on the stack, and what the functions over it pass on. */
struct TextPlace
{
    u32 scale, colour, left, right, top, how;
};

void drawPlaced(Arena& arena, const char* text, const TextPlace& place)
{
    port::hud::textAlignedHostOf(arena.app(), text, place.scale, place.colour, place.left, place.right,
                                 place.top, place.how);
}

/* sprintf's text of the format at `format` with `words`, made on the host (crt::host::format). */
std::string formatted(Arena& arena, u32 format, const arena::Words& words)
{
    std::string text = crt::host::format(arena.app(), format, words);
    return text;
}

/* drawPlaced of a host string. */
void drawPlacedText(Arena& arena, const std::string& text, const TextPlace& place)
{
    drawPlaced(arena, text.c_str(), place);
}

}  // namespace

/* 0x4898b0: a time at its place. */
void frontend::hudelements::drawTime(App* app, u32 time, u32 scale, u32 colour, u32 left, u32 right, u32 top, u32 how)
{
    Arena arena(app);
    const TextPlace place{ scale, colour, left, right, top, how };
    char buffer[kTextBufferBytes] = {};
    formatTime(app, buffer, time);
    drawPlaced(arena, buffer, place);
}

namespace
{

constexpr ArenaString kPercentFormat{ 0x53b7ec, "%d%% %s" };
constexpr ArenaString kCountFormat{ 0x53b7f4, "%d %s" };
constexpr ArenaString kPercentStrings[] = { kPercentFormat, kCountFormat };
constexpr std::uint32_t kPercentLine = 0x152, kCountOfOneLine = 0x153, kCountLine = 0x154;
constexpr u32 kPercentSign = '%';

}  // namespace

/* 0x489900: "85% ..." at its place and, a percent sign's height below it, how
 * many: one has a line of its own. */
void frontend::hudelements::drawPercentAndCount(App* app, u32 percent, u32 count, u32 scale, u32 colour, u32 left, u32 right, u32 top, u32 how)
{
    Arena arena(app);
    const TextPlace place{ scale, colour, left, right, top, how };
    const u32 line = languageLine(arena, kPercentLine);
    drawPlacedText(arena, formatted(arena, kPercentFormat.address, arena::Words{percent, line}), place);
    std::string counted;
    if (count == 1)
    {
        const u32 one = languageLine(arena, kCountOfOneLine);
        counted = formatted(arena, one, arena::Words({}));
    }
    else
    {
        const u32 many = languageLine(arena, kCountLine);
        counted = formatted(arena, kCountFormat.address, arena::Words{count, many});
    }
    TextPlace below = place;
    below.top = place.top + port::text::characterHeight(arena.app(), kPercentSign);
    drawPlacedText(arena, counted, below);
}

namespace
{

constexpr ArenaString kLapsWordFirst{ 0x53b7fc, "%s %d/%d" };
constexpr ArenaString kLapsWordLast{ 0x53b808, "%d/%d %s" };
constexpr ArenaString kLapsStrings[] = { kLapsWordFirst, kLapsWordLast };
constexpr std::uint32_t kLapsLine = 0x155;
constexpr u32 kLanguageWordFirst = 2;

}  // namespace

/* 0x4899d0: a count of a total with its word, first in one language and last
 * in the rest. */
void frontend::hudelements::drawLaps(App* app, u32 done, u32 total, u32 scale, u32 colour, u32 left, u32 right, u32 top, u32 how)
{
    Arena arena(app);
    const TextPlace place{ scale, colour, left, right, top, how };
    const u32 line = languageLine(arena, kLapsLine);
    const std::string text = gameSettings(arena).language == kLanguageWordFirst
        ? formatted(arena, kLapsWordFirst.address, arena::Words{line, done, total})
        : formatted(arena, kLapsWordLast.address, arena::Words{done, total, line});
    drawPlacedText(arena, text, place);
}

namespace
{

constexpr ArenaString kRatioFormat{ 0x53b814, "%s: %d/%d" };
constexpr ArenaString kRatioStrings[] = { kRatioFormat };
constexpr std::uint32_t kRatioLine = 0x14d;

}  // namespace

/* 0x489a50: a line of the language's with a count of a total. */
void frontend::hudelements::drawRatio(App* app, u32 done, u32 total, u32 scale, u32 colour, u32 left, u32 right, u32 top, u32 how)
{
    Arena arena(app);
    const TextPlace place{ scale, colour, left, right, top, how };
    const u32 line = languageLine(arena, kRatioLine);
    const std::string text = formatted(arena, kRatioFormat.address, arena::Words{ line, done, total });
    drawPlacedText(arena, text, place);
}

namespace
{

constexpr ArenaString kPlaceFormatPos{ 0x53b890, "Pos. %d/%d" };
constexpr ArenaString kPlaceFormatOf{ 0x53b89c, "%d\xba de %d" };
constexpr ArenaString kPlaceFormat{ 0x53b8a8, "%d/%d" };
constexpr ArenaString kPlaceStrings[] = { kPlaceFormatPos, kPlaceFormatOf, kPlaceFormat };
constexpr u32 kLanguagePos = 2, kLanguageOf = 3;

}  // namespace

/* 0x48a320: a place among so many, as the language writes it. */
void frontend::hudelements::drawPlaceAmong(App* app, u32 place, u32 among, u32 scale, u32 colour, u32 left, u32 right, u32 top, u32 how)
{
    Arena arena(app);
    const TextPlace at{ scale, colour, left, right, top, how };
    const u32 language = gameSettings(arena).language;
    const u32 format = language == kLanguagePos ? kPlaceFormatPos.address
        : language == kLanguageOf ? kPlaceFormatOf.address : kPlaceFormat.address;
    const std::string text = formatted(arena, format, arena::Words{ place, among });
    drawPlacedText(arena, text, at);
}

namespace
{

/* ---------------------------------------------------------------------------
 * The HUD's lines
 * ------------------------------------------------------------------------- */

// The bounds a line's vertex is clipped by.
constexpr u32 kClipDepth = 0x7d34f8;
constexpr u32 kClipLeft = 0x7d34fc;
constexpr u32 kClipBottom = 0x7d3500;
constexpr u32 kClipTop = 0x7d3504;
constexpr u32 kClipRight = 0x7d350c;
constexpr std::uint8_t kPastLeft = 1, kPastRight = 2, kPastBottom = 4, kPastTop = 8, kPastDepth = 0x10;

// A vertex on the line layer: x and y as integers.
constexpr u32 kVertexBytes = 0x20;
constexpr u32 kVertexX = 0, kVertexY = 4, kVertexDepth = 0xc, kVertexColour = 0x10, kVertexClip = 0x14;
constexpr u32 kBlankVerticesBytes = 3 * kVertexBytes;
// What the triangle's three vertices start from (nfs3.exe 0x489630), in words.
constexpr u32 kTriangleBlanks[kBlankVerticesBytes / 4] = {
    0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0,
    0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0,
    0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0};
// The line's two, and an empty one (nfs3.exe 0x489690).
constexpr u32 kLineBlanks[kBlankVerticesBytes / 4] = {
    0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0,
    0, 0, 0, 0x3f7fff00, 0xffffffff, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0};
constexpr u32 kStateTexture = 1;              // set to none

/* A vertex's clip code.  A negative number is past its low bound whatever the
 * bound. */
std::uint8_t clipCode(const Arena& arena, u32 vertex)
{
    const auto before = [&](u32 value, u32 bound) { return s32(value) < 0 || s32(value) < s32(arena.dword(bound)); };
    const u32 depth = arena.dword(vertex + kVertexDepth);
    if (s32(depth) < 0 || s32(depth) >= s32(arena.dword(kClipDepth)))
        return kPastDepth;
    std::uint8_t code = 0;
    const u32 y = arena.dword(vertex + kVertexY);
    if (before(y, kClipTop))
        code |= kPastTop;
    else if (s32(y) > s32(arena.dword(kClipBottom)))
        code |= kPastBottom;
    const u32 x = arena.dword(vertex + kVertexX);
    if (before(x, kClipLeft))
        code |= kPastLeft;
    else if (s32(x) > s32(arena.dword(kClipRight)))
        code |= kPastRight;
    return code;
}

/* The vertices at `frame` from the blank ones, the points' x and y and the
 * colour on them, and their clip codes. */
void placeVertices(Arena& arena, u32 frame, const u32* blanks, std::initializer_list<u32> coordinates, u32 colour)
{
    for (u32 at = 0; at < kBlankVerticesBytes; at += 4)
        arena.setDword(frame + at, blanks[at / 4]);
    u32 vertex = frame;
    for (const u32* coordinate = coordinates.begin(); coordinate != coordinates.end(); coordinate += 2, vertex += kVertexBytes)
    {
        arena.setDword(vertex + kVertexX, coordinate[0]);
        arena.setDword(vertex + kVertexY, coordinate[1]);
        arena.setDword(vertex + kVertexColour, colour);
    }
    for (u32 placed = frame; placed != vertex; placed += kVertexBytes)
        arena.setByte(placed + kVertexClip, clipCode(arena, placed));
}

}  // namespace

/* 0x48b2a0: a triangle in a colour, filled or as three lines. */
nfs::u32 frontend::hudelements::drawTriangle(App* app, u32 x0, u32 y0, u32 x1, u32 y1, u32 x2, u32 y2, u32 filled, u32 colour)
{
    Arena arena(app);
    // The vertices in the arena: vertices::triangleClipped and render::lineDrawn take them by address.
    const arena::Locals corners(app, kBlankVerticesBytes);
    const u32 first = corners.address();
    placeVertices(arena, first, kTriangleBlanks, { x0, y0, x1, y1, x2, y2 }, colour);
    const u32 second = first + kVertexBytes, third = second + kVertexBytes;
    renderState(arena, kStateTexture, 0);
    if (filled != 0)
        return vertices::triangleClipped(arena.app(), first, second, third);
    render::lineDrawn(app, first, second);
    render::lineDrawn(app, second, third);
    return render::lineDrawn(app, third, first);
}

/* 0x48b4a0: a line in a colour. */
nfs::u32 frontend::hudelements::drawLine(App* app, u32 x0, u32 y0, u32 x1, u32 y1, u32 colour)
{
    Arena arena(app);
    // The vertices in the arena: render::lineDrawn takes them by address.
    const arena::Locals corners(app, kBlankVerticesBytes);
    const u32 first = corners.address();
    placeVertices(arena, first, kLineBlanks, { x0, y0, x1, y1 }, colour);
    renderState(arena, kStateTexture, 0);
    return render::lineDrawn(app, first, first + kVertexBytes);
}

namespace
{

constexpr u32 kLineMesh = 0x793108;

}

/* 0x48e770: the HUD's line mesh flushed. */
nfs::u32 frontend::hudelements::flushLines(App* app)
{
    return graphics::lineMeshFlushed(app, kLineMesh);
}

/* 0x48e780: the HUD's line mesh made ready. */
nfs::u32 frontend::hudelements::prepareLines(App* app)
{
    Arena arena(app);
    return hudrecords::resetSurface(app, kLineMesh);
}

}
