#include "game_settings.h"
#include "native_carstate.h"
#include "native_frontend_simcameras.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_hudelements.h"
#include "native_frontend_hudrecords.h"
#include "native_frontend_hudlayout.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_raceloading.h"
#include "native_frontend_gamesession.h"
#include "native_frontend_simopponents.h"
#include "native_frontend_simviews.h"
#include "native_frontend_renderhud.h"
#include "native_graphics.h"
#include "native_load_carmodels.h"
#include "native_render.h"
#include "native_vertices.h"
#include "crt.h"
#include "port_hud.h"
#include "port_sound_effects.h"
#include "port_text.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

/* The race HUD, rewritten (port.h says how; port_hud.h says what it holds).
 * The arithmetic is double, rounded to a float where the game stores a float
 * -- no x87.  Each function is a typed core called as C++; its values are C++
 * locals, but a buffer or record a callee of another file takes by address in
 * the game's memory (arena::Locals says which). */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{

// nfs3hp_main.cpp: the size a 4:3 screen fitted to the real one would have (the port's HUD scale change).
nfs::u32 hudReferenceWidth(nfs::App* app);
nfs::u32 hudReferenceHeight(nfs::App* app);

namespace port
{
namespace hud
{

namespace
{

float bitsToFloat(u32 bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

/* port_text's functions whose code leaves a value on the x87's stack, as C++ (port_text.h): 0x4d1390's text
 * scale set (the one before back), 0x4d1430's and 0x4d1480's widths of a text, 0x4d1000's text drawn at x, y
 * (how wide) -- with each one's answer, a text in the game's memory or on the host; the game's sprintf
 * (0x4df690); the typed cores of port_text and native_frontend_hudrecords: their answers. */
text::Width measuredAt(App* app, u32 string)
{
    if (inGameSettings(string))
        return text::host::textMeasured(app, placeOf(app, string));
    return text::textMeasured(app, string);
}

text::Width widthAt(App* app, u32 string)
{
    if (inGameSettings(string))
        return text::host::textMeasuredWithOverhang(app, placeOf(app, string));
    return text::textMeasuredWithOverhang(app, string);
}

text::Width widthAt(App* app, const char* string)
{
    return text::host::textMeasuredWithOverhang(app, string);
}

text::Width drawnAt(App* app, u32 string, u32 x, u32 y)
{
    if (inGameSettings(string))
        return text::host::textDrawn(app, placeOf(app, string), int32_t(x), int32_t(y));
    return text::textDrawn(app, string, int32_t(x), int32_t(y));
}

text::Width drawnAt(App* app, const char* string, u32 x, u32 y)
{
    return text::host::textDrawn(app, string, int32_t(x), int32_t(y));
}

void sprintfAt(App* app, u32 buffer, u32 format, arena::Words words)
{
    crt::sprintf(app, buffer, format, words);
}

void sprintfAt(App* app, char* buffer, u32 format, arena::Words words)
{
    crt::host::sprintf(app, buffer, format, words);
}

void languageLineAt(App* app, u32 number, u32 handed, u32& line)
{
    line = u32(text::lineText(app, int32_t(number), handed));
}

void characterHeightAt(App* app, u32 character, u32& height)
{
    height = text::characterHeight(app, character);
}

void characterDropAt(App* app, u32 character, u32& drop)
{
    drop = frontend::hudrecords::characterDrop(app, character);
}

void quadQueuedAt(App* app, u32 list, u32 a, u32 b, u32 c, u32 d)
{
    text::quadQueued(app, list, a, b, c, d);
}

/* A vertex of a quad taken from `surface` (0x49bcd0, port_text's quadTaken: it writes its address and its
 * number to the two words it is handed): `high` the address, `low` the number. */
void vertexPair(App* app, u32 surface, u32& high, u32& low)
{
    text::quadTaken(app, surface, &high, &low);
}

/* ---- 0x484040 ---- */

constexpr Var<u32> kTextColour{0x561b34};

/* The loading screen's text set up: grey, at the scale 1.0 (the old scale
 * the game's code leaves on the x87's stack is dropped). */
void loadingText(App* app)
{
    frontend::eadisplay::textLoadFonts(app);
    kTextColour.set(app, 0xffa0a0a0);
    text::textScaleSet(app, 0x3f800000);
    frontend::raceloading::stopCheck(app);
    frontend::hudrecords::beginFontSurfaces(app);
}

/* A float's bits, as a store of it leaves them. */
u32 bitsOfFloat(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* ---- 0x485c20 ---- */

/* The float at `b` into `a`, rounded through the x87 as a float load and store
 * does, and a's old bits into b. */
void swapFloats(u32& a, u32& b)
{
    const float second = float(double(bitsToFloat(b)));
    const u32 first = a;
    a = bitsOfFloat(second);
    b = first;
}

/* ---- 0x487350 ---- */

constexpr Table<u32> kRecordCounts{0x55d694};      // by group: how many records it has
constexpr u32 kRecords = 0x791b68;                 // by group (80 bytes) and record (16 bytes): four floats

/* Four integers added to group `group`'s records as four floats, its count up
 * by one.  (The code also stores them on its stack, where nothing reads them.) */
void fourAppended(App* app, u32 group, int32_t first, int32_t second, int32_t third, int32_t fourth)
{
    const u32 count = kRecordCounts(app, int32_t(group));
    const u32 record = kRecords + (count << 4) + 80 * group;
    app->getMemory<float>(record + 4) = float(double(second));
    app->getMemory<float>(record + 8) = float(double(third));
    app->getMemory<float>(record + 0xc) = float(double(fourth));
    app->getMemory<float>(record + 0) = float(double(first));
    kRecordCounts.set(app, int32_t(group), count + 1);
}

/* ---- 0x48cb50 ---- */

constexpr Var<int32_t> kHudRow{0x79c10c}, kHudColumn{0x79c110};
constexpr Var<float> kHudScale{0x79c114}, kHudOffsetX{0x79c11c}, kHudOffsetY{0x79c120};
constexpr Var<float> kTurnCosine{0x7930fc}, kTurnSine{0x793100};
constexpr Table<float> kHudScaleX{0x792878}, kHudCentreY{0x792888}, kHudCentreX{0x792890};

/* "indefinite" -- the NaN the x87 makes -- as a float's bits. */
bool isIndefinite(u32 bits)
{
    return (bits | 0x80000000) == 0xffc00000;
}

/* The point (x, y) -- the stack's two floats, `pushedX` and `pushedY` their
 * bits -- moved by the HUD's offset, scaled, turned if the HUD's mode is 1 (an
 * indefinite result taken for 0), and put through the gauge's own centre and
 * scale into the two floats at `out` (the game's memory or the caller's own).
 * (The code writes the scaled point back into its stack words, which nothing
 * reads after it.) */
void pointMoved(App* app, u32 gauge, u32 pushedX, u32 pushedY, float* out)
{
    const double scale = double(kHudScale(app));
    const float x = float(scale * (double(bitsToFloat(pushedX)) + double(kHudOffsetX(app))));
    const float y = float((double(bitsToFloat(pushedY)) + double(kHudOffsetY(app))) * scale);
    u32 turnedX, turnedY;  // the two floats' bits
    const u32 mode = gameSettings(app).hudAt(u32(kHudColumn(app)) * 0x348 + u32(kHudRow(app)) * 0x1a4).mapStyle;
    if (mode == 1)
    {
        const double cosine = double(kTurnCosine(app)), sine = double(kTurnSine(app));
        turnedX = bitsOfFloat(float(double(x) * cosine - double(y) * sine));
        if (isIndefinite(turnedX))
            turnedX = 0;
        turnedY = bitsOfFloat(float(sine * double(x) + cosine * double(y)));
        if (isIndefinite(turnedY))
            turnedY = 0;
    }
    else
    {
        turnedX = bitsOfFloat(x);
        turnedY = bitsOfFloat(y);
    }
    const float signF = gameSettings(app).mirrored != 0 ? -1.0f : 1.0f;
    const double sign = double(signF);
    const double gaugeScale = double(kHudScaleX(app, int32_t(gauge)));
    out[0] = float(((sign * gaugeScale) * double(bitsToFloat(turnedX))) + double(kHudCentreX(app, int32_t(gauge))));
    out[1] = float(double(kHudCentreY(app, int32_t(gauge))) - gaugeScale * double(bitsToFloat(turnedY)));
}

/* ---- 0x48cc60 ---- */

constexpr Var<float> kBoxHalf{0x53b9ac};
constexpr Table<u32> kBoxColours{0x792880};
constexpr u32 kBoxText = 0x76da48;

/* A box round (x, y), `width` and `height` away from it on each axis (times the HUD's
 * constant), put to the quad drawer with the corners' texture coordinates and
 * the gauge's colour: true when clipping left nothing of it to draw. */
bool boxDrawn(App* app, u32 gauge, u32 quadColour, u32 x, u32 y, u32 width, u32 height)
{
    const double half = double(kBoxHalf(app));
    const float a0 = bitsToFloat(x), a1 = bitsToFloat(y);
    const float a2 = bitsToFloat(width), a3 = bitsToFloat(height);
    const float low = float(double(a0) - half * double(a2));
    const float high = float(half * double(a2) + double(a0));
    const float far = float(double(a3) * half + double(a1));
    const float near = float(double(a1) - double(a3) * half);
    const u32 edgeA = 0x3c800000, edgeB = 0x3f7c0000;
    const u32 lowBits = bitsOfFloat(low), highBits = bitsOfFloat(high);
    const u32 farBits = bitsOfFloat(far), nearBits = bitsOfFloat(near);
    const u32 colour = kBoxColours(app, int32_t(gauge));
    return gaugeQuadOf(
        app, gauge, colour,
        arena::Words{nearBits, lowBits, farBits, highBits, edgeA, edgeA, edgeB, edgeB, quadColour, kBoxText});
}

/* ---- Shared by the text-drawing ones ---- */

/* The text aligned (this file's 0x4897f0) as C++. */
void alignedTextAt(App* app, u32 text, u32 scale, u32 colour, u32 x, u32 dx, u32 y, u32 mode)
{
    textAlignedOf(app, text, scale, colour, x, dx, y, mode);
}

void alignedTextAt(App* app, const char* text, u32 scale, u32 colour, u32 x, u32 dx, u32 y, u32 mode)
{
    textAlignedHostOf(app, text, scale, colour, x, dx, y, mode);
}

/* fistp after Watcom's __CHP: towards zero, or the x87's "integer indefinite". */
int32_t chopped(double value)
{
    if (!(value > -2147483649.0 && value < 2147483648.0))
        return int32_t(0x80000000);
    return int32_t(value);
}

/* ---- 0x48a220 ---- */

constexpr Var<u32> kIndicators{0x791b38};          // the indicators' records, 256 bytes each
constexpr Var<float> kIndicatorSize{0x791b14};
constexpr Var<float> kScaleA{0x53b87c}, kScaleB{0x53b880}, kScaleC{0x53b884}, kScaleD{0x53b888}, kScaleE{0x53b88c};

/* An indicator's corners worked out from its angle: the record's colours set,
 * the angle (times a constant, plus another) put through the sine and cosine
 * game function (0x4ea970, as simcameras's host version of it), two points of the
 * pointer out of them, and the needle's two others at the slope the arc
 * tangent gives.  Gives the address of the needle's right point. */
int32_t indicatorGeometry(App* app, u32 index, u32 angleBits, u32 colour)
{
    const float angle = bitsToFloat(angleBits);
    const u32 record = kIndicators(app) + (index << 8);
    const u32 centre = record + 0xc0, upper = record + 0x80, left = record + 0xa0, right = record + 0xe0;
    for (const u32 at : {record + 0x70, record + 0x50, record + 0x30, record + 0x10})
        app->getMemory<u32>(at) = colour;
    const float turn = float(double(angle) * double(kScaleA(app)) + double(kScaleB(app)));
    float sine, cosine;
    frontend::simcameras::host::sineCosine(app, &turn, &sine, &cosine);
    const double size = double(kIndicatorSize(app));
    const double reach = size * double(kScaleC(app));
    app->getMemory<float>(upper) = float(reach * double(cosine) + double(load<float>(app, centre)));
    app->getMemory<float>(upper + 4) = float(reach * double(sine) + double(load<float>(app, centre + 4)));
    if ((bitsOfFloat(sine) & 0x7fffffff) == 0)
        sine = bitsToFloat(0x800000);
    const double slope = double(cosine) / double(sine);
    const double arc = frontend::hudrecords::vectorLength(app, 0x3f800000, bitsOfFloat(float(slope)));
    const double inverse = 1.0 / arc;
    const double slope2 = double(cosine) / double(sine);
    const double wide = (size * double(kScaleD(app))) * double(kScaleE(app));
    const double along = inverse * wide;
    const double across = (-slope2) * along;
    app->getMemory<float>(left) = float(double(load<float>(app, centre)) + along);
    app->getMemory<float>(left + 4) = float(double(load<float>(app, centre + 4)) + across);
    app->getMemory<float>(right) = float(double(load<float>(app, centre)) - along);
    app->getMemory<float>(right + 4) = float(double(load<float>(app, centre + 4)) - across);
    return int32_t(right);
}

/* ---- 0x4897f0 ---- */

constexpr Var<u32> kScreenRight{0x7cdac8};
constexpr Var<float> kAlignPad{0x53b7dc};
constexpr Var<double> kCentreFactor{0x53b7e4};

/* A text drawn at the scale and in the colour given: at x as it is (mode 0),
 * pushed left to end at the screen's edge (mode 1) or centred round x + dx
 * (any other, mode 2 aside, which is drawn centred by the game's own).  Its
 * width is the x87 value the text function leaves on the stack.  (The code
 * writes the x it moved back into its stack word, which no caller reads.) */
template <class Text>  // a text in the game's memory (u32) or on the host (const char*)
void textAligned(App* app, Text text, u32 scale, u32 colour, u32 pushedX, u32 dx, u32 y, u32 mode)
{
    kTextColour.set(app, colour);
    text::textScaleSet(app, scale);
    u32 x;
    if (mode == 1)
    {
        const text::Width measured = widthAt(app, text);
        const u32 start = pushedX;
        const float width = float(measured.value);
        const double sum = double(int32_t(start)) + double(width);
        const float limit = float(double(int32_t(kScreenRight(app))));
        if (sum >= double(limit))
            pushedX = u32(chopped(double(limit) - double(width) + double(kAlignPad(app))));
        x = pushedX;
    }
    else if (mode == 2)  // (the text once more is not read by 0x4d10e0)
    {
        frontend::hudrecords::drawTextToRightEdge(app, text, dx, y);
        return;
    }
    else
    {
        const text::Width measured = widthAt(app, text);
        const u32 sum = pushedX + dx;
        const double width = measured.value;
        x = u32(chopped((double(int32_t(sum)) - width) * kCentreFactor(app)));
    }
    drawnAt(app, text, x, y);
}

/* ---- 0x489d70 ---- */

constexpr Var<float> kPercentA{0x53b83c}, kPercentB{0x53b840};
constexpr u32 kPercentFormat = 0x53b7f4;

/* A percentage -- the float given times a constant, chopped -- written with the
 * language's line, and drawn aligned. */
void percentDrawn(App* app, u32 valueBits, u32 firstLine, u32 scale, u32 colour, u32 x, u32 top)
{
    const bool first = firstLine != 0;
    const u32 y = x;          // (the code takes it before the calls)
    u32 line;
    languageLineAt(app, first ? 0x156u : 0x157u, 0, line);
    const double scaled = double(bitsToFloat(valueBits)) * double(first ? kPercentA(app) : kPercentB(app));
    const int32_t value = chopped(scaled);
    // The text sprintf writes, then drawn aligned.
    char buffer[0x100] = {};
    sprintfAt(app, buffer, kPercentFormat, arena::Words{u32(value), line});
    alignedTextAt(app, buffer, scale, colour, y, y, top, 2);
}

/* ---- 0x489b30 ---- */

constexpr u32 kRowFormat = 0x53b820;

/* A list's rows down the screen: a title line, a numbered line for each of
 * `count` rows, with the chosen one and the last in colours of their own, and
 * a footer.  The y of each is a float stepped by the box's height over the
 * rows and two. */
void rowsDrawn(App* app, u32 rowCount, u32 chosenNumber, u32 total, u32 scale, u32 colourRow,
               u32 colourChosen, u32 colourLast, u32 topAt, u32 bottomAt, u32 x)
{
    const int32_t count = int32_t(rowCount);
    const int32_t chosen = int32_t(chosenNumber) - 1;
    const int32_t top = int32_t(topAt), bottom = int32_t(bottomAt);
    const int32_t span = bottom - top;
    const double step = double(span) / double(count + 2);
    float place = float(double(top));  // the next line's y
    const float stepF = float(step);
    text::textScaleSet(app, scale);
    kTextColour.set(app, chosen == 0 ? colourChosen : colourRow);
    const auto advance = [&]() { place = float(double(place) + double(stepF)); };
    const auto lineAt = [&](const char* text) {
        const int32_t y = chopped(double(place));
        drawnAt(app, text, u32(y), x);
        advance();
    };
    // The title: the language's line 0x15a, at the first y.
    u32 text;
    {
        const int32_t y = chopped(double(place));
        languageLineAt(app, 0x15a, u32(y), text);
    }
    drawnAt(app, text, u32(chopped(double(place))), x);
    advance();
    for (int32_t row = 1; row <= count; ++row)
    {
        const u32 colour = row == chosen ? colourChosen : (row == int32_t(total) - 1 ? colourLast : colourRow);
        kTextColour.set(app, colour);
        // The row's number ("%d", in the four bytes the code's frame has for it).
        char number[16];
        sprintfAt(app, number, kRowFormat, arena::Words{u32(row)});
        lineAt(number);
    }
    kTextColour.set(app, chosen == -1 ? colourChosen : colourRow);
    const int32_t y = chopped(double(place));
    languageLineAt(app, 0x15b, u32(y), text);
    drawnAt(app, text, u32(y), x);
}

/* ---- 0x489c40 ---- */

constexpr u32 kTimeFormatA = 0x53b824, kTimeFormatB = 0x53b830;

/* A time in milliseconds written as seconds and tenths with the language's
 * line, drawn aligned, and under it the language's next line, a font's height
 * down. */
void timeDrawn(App* app, u32 milliseconds, u32 colour, u32 colourSecond, u32 x, u32 y, u32 scale)
{
    const int32_t time = int32_t(milliseconds);
    const u32 language = gameSettings(app).language;
    const u32 format = (language == 1 || language == 2 || language == 5) ? kTimeFormatA : kTimeFormatB;
    u32 line;
    languageLineAt(app, 0x15c, 0, line);
    const u32 tenths = u32((time / 100) % 10), seconds = u32(time / 1000);
    {
        // The text sprintf writes, then drawn aligned.
        char buffer[0x100] = {};
        sprintfAt(app, buffer, format, arena::Words{seconds, tenths, line});
        alignedTextAt(app, buffer, colour, x, y, y, scale, 2);
    }
    u32 height, width;
    characterHeightAt(app, 0x39, height);
    const u32 down = scale + height;
    characterDropAt(app, 0x39, width);
    const u32 sum = width + down;
    const float before = float(double(int32_t(sum)));
    u32 second;
    characterDropAt(app, 0x39, second);
    const int32_t middle = chopped(double(before) - double(int32_t(second)));
    languageLineAt(app, 0x15d, 0, line);
    alignedTextAt(app, line, colourSecond, x, y, y, u32(middle), 2);
}

/* ---- 0x48ea20 ---- */

constexpr Table<u32> kScaleSlots{0x7925d8};        // by view (16 bytes): four floats' bits
constexpr Var<float> kStepUp{0x53b9f4}, kStepDown{0x53b9f8}, kScaleFactor{0x53b9fc};
constexpr Table<u32> kViewScaleOut{0x792878}, kViewCentreXOut{0x792888}, kViewCentreYOut{0x792890};

/* The view's zoom stepped up (mode 0, to at most 4.0) or down (mode 1, to at
 * least 1.0), and the scale and the centre it makes written for the view. */
void zoomStepped(App* app, u32 view, u32 mode)
{
    const u32 slots = kScaleSlots.at + (view << 4);
    // The view's four floats' bits, copied as the code copies them.
    const u32 slot1 = app->getMemory<u32>(slots + 4);
    const u32 slot3 = app->getMemory<u32>(slots + 0xc);
    const u32 slot0 = app->getMemory<u32>(slots);
    const u32 slot2 = app->getMemory<u32>(slots + 8);
    const u32 record = carstate::targetOfCamera(app, view);
    const u32 second = (app->getMemory<uint8_t>(record + 0x200) & 0x20) != 0 ? 1 : 0;
    const u32 screens = gameSettings(app).playMode;
    const u32 first = screens == 1 ? 1 : 0;
    HudRecord& state = gameSettings(app).hudOf(view + first, second);
    if (mode == 0)
    {
        state.mapScale = float(double(state.mapScale) + double(kStepUp(app)));
        if (int32_t(state.mapScaleBits) > 0x40800000)
            state.mapScaleBits = 0x40800000;
    }
    else if (mode == 1)
    {
        state.mapScale = float(double(state.mapScale) + double(kStepDown(app)));
        if (int32_t(state.mapScaleBits) < 0x3f800000)
            state.mapScaleBits = 0x3f800000;
    }
    const float a = float(double(bitsToFloat(slot2)) - double(bitsToFloat(slot0)));
    const float b = float(double(bitsToFloat(slot3)) - double(bitsToFloat(slot1)));
    const float least = double(a) >= double(b) ? b : a;
    const double factor = double(kScaleFactor(app));
    app->getMemory<float>(kViewScaleOut.at + 4 * view) = float((double(least) * factor) * double(state.mapScale));
    if (state.mapScaleBits == 0x3f800000)
    {
        app->getMemory<float>(kViewCentreXOut.at + 4 * view) =
            float((double(bitsToFloat(slot0)) + double(bitsToFloat(slot2))) * factor);
        app->getMemory<float>(kViewCentreYOut.at + 4 * view) =
            float(factor * (double(bitsToFloat(slot1)) + double(bitsToFloat(slot3))));
    }
    frontend::hudrecords::refreshPane(app, view);
}

/* ---- 0x48e790 ---- */

constexpr Table<u32> kPaneResults{0x7925d0};

/* A view's pane state moved on one step: off to 2 (a fresh pane, its rectangle
 * set by the view's number), to 1 (opening), and back to 2 (settled, from the
 * saved rectangle) or 0; then the pane refreshed.  */
void paneStepped(App* app, u32 view)
{
    const u32 record = carstate::targetOfCamera(app, view);
    const u32 second = (app->getMemory<uint8_t>(record + 0x200) & 0x20) != 0 ? 1 : 0;
    const u32 first = gameSettings(app).playMode == 1 ? 1 : 0;
    const u32 index = view + first;
    const u32 height = second != 0 ? 0x16 : 0x11;
    if (view != 0 && gameSettings(app).playMode != 1)
        return;
    HudRecord& hudRecord = gameSettings(app).hudOf(index, second);
    HudRect& box = hudRecord.rects[height];
    if (hudRecord.mapStyle == 0)
    {
        hudRecord.mapStyle = 2;
        box.topBits = 0;
        box.bottomBits = 0x3f800000;
        box.leftBits = box.topBits;
        box.right = float(double(box.bottom));
        if (index == 1)
            box.bottomBits = 0x3f000000;
        else if (index == 2)
        {
            box.bottomBits = 0x3f800000;
            box.topBits = 0x3f000000;
        }
        hudRecord.mapScaleBits = 0x3f800000;
    }
    else if (hudRecord.mapStyle != 1)
        hudRecord.mapStyle = 1;
    else if ((box.leftBits & 0x7fffffff) == 0 && box.rightBits == 0x3f800000)
    {
        hudRecord.mapStyle = 2;
        box.leftBits = hudRecord.rects[23].leftBits;
        box.topBits = hudRecord.rects[23].topBits;
        box.rightBits = hudRecord.rects[23].rightBits;
        box.bottomBits = hudRecord.rects[23].bottomBits;
        hudRecord.mapScaleBits = 0x40800000;
    }
    else
        hudRecord.mapStyle = 0;
    u32 pane;
    pane = frontend::hudlayout::mapPaneIsSmall(app, view);
    kPaneResults.set(app, int32_t(view), pane);
    frontend::hudelements::rebuildElement(app, view, height);
    hudPaneSetOf(app, view);
    frontend::hudrecords::refreshPane(app, view);
}

/* ---- 0x484b70 ---- */

constexpr Var<int32_t> kScreenWidth{0x7cdac8}, kScreenHeight{0x7cdacc};
constexpr Var<float> kWidthScaleA{0x53b620}, kWidthScaleB{0x53b624}, kWidthScaleC{0x53b628}, kWidthScaleD{0x53b62c};

/* The HUD's four scales set from the screen's width: 640 and wider scale a
 * constant each by the width, narrower keep the constants. */
u32 scalesSet(App* app)
{
    const int32_t width = int32_t(hudReferenceWidth(app));   // (the port's HUD scale change: was [0x7cdac8])
    if (width >= 0x280)
    {
        const double w = double(width), base = double(kWidthScaleA(app));
        app->getMemory<float>(0x791b50) = float(w * base);
        app->getMemory<float>(0x791b3c) = float((w * double(kWidthScaleB(app))) * base);
        app->getMemory<float>(0x791b54) = float((w * double(kWidthScaleC(app))) * base);
        app->getMemory<float>(0x791b4c) = float(base * (w * double(kWidthScaleD(app))));
    }
    else
    {
        app->getMemory<u32>(0x791b3c) = 0x3f4ccccd;
        app->getMemory<u32>(0x791b54) = 0x3f19999a;
        app->getMemory<u32>(0x791b4c) = 0x3f000000;
        app->getMemory<u32>(0x791b50) = 0x3f800000;
    }
    return u32(width);
}

/* ---- 0x4870c0, 0x486f70 ---- */

/* A quad's corners p[0] to p[3] given their colour (word by word from the
 * last to the first) and the two floats the code copies down the same way. */
void cornerStyle(App* app, const u32 (&p)[4], u32 colour)
{
    const auto word = [&](u32 at) { return app->getMemory<u32>(at); };
    const auto set = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    const auto copyFloat = [&](u32 from, u32 to) { app->getMemory<float>(to) = float(double(app->getMemory<float>(from))); };
    set(p[3] + 0x10, colour);
    set(p[2] + 0x10, word(p[3] + 0x10));
    set(p[1] + 0x10, word(p[2] + 0x10));
    set(p[0] + 0x10, word(p[1] + 0x10));
    set(p[3] + 0x18, gameSettings(app).night != 0 ? 0x3ebf0000 : 0x3e020000);
    copyFloat(p[3] + 0x18, p[2] + 0x18);
    copyFloat(p[2] + 0x18, p[1] + 0x18);
    copyFloat(p[1] + 0x18, p[0] + 0x18);
    set(p[3] + 0x1c, 0x3d080000);
    copyFloat(p[3] + 0x1c, p[2] + 0x1c);
    copyFloat(p[2] + 0x1c, p[1] + 0x1c);
    copyFloat(p[1] + 0x1c, p[0] + 0x1c);
}

/* A quad from a rectangle's six words at `rect` (x, y at +0, +4 for the first corner,
 * +8, +0xc for the second, +0x10, +0x14 for the third and, as a float copy,
 * the fourth) on the surface `surface`, its colour `colour`.  Gives the third
 * corner's y word. */
int32_t cornersOfRectangle(App* app, const u32* rect, u32 colour, u32 surface)
{
    // Each side's two vertices: their addresses (high) and numbers (low).
    u32 p[4], number[4];
    for (int i = 0; i < 4; ++i)
        vertexPair(app, surface, p[i], number[i]);
    quadQueuedAt(app, surface, number[0], number[1], number[2], number[3]);
    cornerStyle(app, p, colour);
    app->getMemory<u32>(p[0]) = rect[0];
    app->getMemory<u32>(p[1]) = rect[2];
    app->getMemory<u32>(p[3]) = rect[4];
    app->getMemory<float>(p[2]) = float(double(app->getMemory<float>(p[3])));
    app->getMemory<u32>(p[0] + 4) = rect[1];
    app->getMemory<u32>(p[1] + 4) = rect[3];
    app->getMemory<u32>(p[3] + 4) = rect[5];
    const u32 thirdY = rect[5];
    app->getMemory<float>(p[2] + 4) = float(double(app->getMemory<float>(p[3] + 4)));
    return int32_t(thirdY);
}

/* The same quad with its eight places on the stack (x, y of each corner in
 * turn), the colour and the surface after them; the corners' words as they
 * are.  Gives the fourth corner's y word. */
int32_t cornersFromStack(App* app, const arena::Words& words)
{
    const u32 colour = words.word[8], surface = words.word[9];
    // Each side's two vertices: their addresses (high) and numbers (low).
    u32 p[4], number[4];
    for (int i = 0; i < 4; ++i)
        vertexPair(app, surface, p[i], number[i]);
    quadQueuedAt(app, surface, number[0], number[1], number[2], number[3]);
    cornerStyle(app, p, colour);
    for (int i = 0; i < 4; ++i)
        app->getMemory<u32>(p[i]) = words.word[2 * i];
    for (int i = 0; i < 4; ++i)
        app->getMemory<u32>(p[i] + 4) = words.word[2 * i + 1];
    return int32_t(words.word[7]);
}

/* ---- 0x485180 ---- */

constexpr u32 kLabels = 0x725278, kLabelTargets = 0x725238, kLabelIds = 0x725258;
constexpr u32 kLabelFormatShort = 0x53b658;

/* One of the HUD's labels (group A, slot B, shown on C) for the record D: its
 * target, its id, and its text -- the language's lines with the record's two
 * floats times a constant -- written with sprintf into the label. */
void labelSet(App* app, u32 group, u32 slotNumber, u32 shown, u32 record)
{
    int32_t slot = int32_t(slotNumber);
    if (slot >= 8)
        slot = 7;
    const u32 slotWord = u32(slot) * 4;
    if (record == 0)
    {
        app->getMemory<u32>(slotWord + kLabelTargets) = 0;
        return;
    }
    app->getMemory<u32>(slotWord + kLabelTargets) = app->getMemory<u32>(record + 0x220) + 0x34;
    app->getMemory<u32>(slotWord + kLabelIds) = app->getMemory<u32>(record + 0x2c8);
    const u32 label = u32(slot) * 40 + group * 320;
    app->getMemory<u32>(label + kLabels) = shown;
    app->getMemory<u32>(label + kLabels + 0x24) = record;
    const u32 screens = gameSettings(app).playMode;
    const u32 gate = (screens == 1 ? 1 : 0) + group;
    const u32 mode = gameSettings(app).hudOf(gate, 1).speedometerForm;
    u32 factor;
    bool wide;
    if (mode == 1 || mode == 2)
    {
        factor = 0x400f295f;
        wide = true;
    }
    else
    {
        factor = 0x40666666;
        wide = false;
    }
    const u32 dest = kLabels + group * 320 + u32(slot) * 40 + 4;
    const double scale = double(bitsToFloat(factor));
    u32 line;
    if (app->getMemory<int32_t>(record + 0x6f0) > 0x40000000)
    {
        u32 first, second, third;
        languageLineAt(app, 0x15e, u32(slot), first);
        languageLineAt(app, wide ? 0x156u : 0x157u, u32(slot), second);
        const int32_t one = chopped(double(app->getMemory<float>(record + 0x6f0)) * scale);
        languageLineAt(app, wide ? 0x156u : 0x157u, u32(slot), third);
        const int32_t two = chopped(double(app->getMemory<float>(record + 0x7c4)) * scale);
        // (the port's HUD scale change: the compact table's short format, the arguments left on the stack.)
        sprintfAt(app, dest, kLabelFormatShort, arena::Words{u32(two), third, u32(one), second, first});
        return;
    }
    languageLineAt(app, wide ? 0x156u : 0x157u, u32(slot), line);
    const int32_t value = chopped(double(app->getMemory<float>(record + 0x7c4)) * scale);
    sprintfAt(app, dest, kLabelFormatShort, arena::Words{u32(value), line});
}

/* ---- 0x485c30, 0x485f20, 0x4860b0, 0x4873e0: lines clipped to rectangles ---- */

constexpr u32 kClipFound = 0x791c08;               // the point a clip finds: x, then y (two floats)

/* Whether `a` is below `b` for the x87's compare and a jb: also when unordered. */
bool jumpBelow(double a, double b)
{
    return !(a >= b);
}

/* The point where the line of the segment (its four floats' bits at `segment`:
 * x0, y0, x1, y1) enters the rectangle (left, top, right, bottom at `rect`)
 * from the point `point` (two floats' bits) outside it, as the sides of the
 * rectangle it starts past are tried one after the other (left, right, then
 * below and above when the line is vertical or runs level).  Found, the point
 * is at 0x791c08, the side it is on set in the flags byte at `flagsAt`; not found,
 * the result is 0 -- but for `keep` clear, when it is the point anyway.  The
 * line is y = m x + c through the segment's end.  The pointers may be into
 * the game's memory or the caller's own. */
u32 clipPointOf(App* app, const u32* point, const u32* segment, const u32* rect, u32 keep, uint8_t* flagsAt)
{
    const auto f = [&](u32 offset) { return double(bitsToFloat(rect[offset / 4])); };
    const auto pf = [&](int i) { return double(bitsToFloat(point[i])); };
    const auto sf = [&](int i) { return double(bitsToFloat(segment[i])); };
    const auto addFlag = [&](uint8_t bit) { *flagsAt = uint8_t(*flagsAt | bit); };
    constexpr u32 g0 = kClipFound, g1 = kClipFound + 4;
    const float d8 = float(pf(0) - f(4));
    const float d18 = float(f(0xc) - pf(0));
    const float d14 = float(sf(0) - sf(2));
    const float d1c = float(pf(1) - f(0));
    float m = 0.0f;
    u32 d14Bits;
    std::memcpy(&d14Bits, &d14, sizeof d14Bits);
    if ((d14Bits & 0x7fffffff) != 0)
        m = float((sf(1) - sf(3)) / double(d14));
    const float c = float(sf(3) - double(m) * sf(2));
    u32 mBits;
    std::memcpy(&mBits, &m, sizeof mBits);
    const bool level = (mBits & 0x7fffffff) == 0;
    bool found = true;
    const double cc = double(c), mm = double(m);
    if (0.0 > double(d8))
    {
        const double t = mm * f(4) + cc;
        app->getMemory<float>(g1) = float(t);
        if (!(t >= f(0)))
        {
            const double u = (f(0) - cc) / mm;
            app->getMemory<float>(g0) = float(u);
            if (jumpBelow(u, f(4)))
                found = false;
            else if (double(app->getMemory<float>(g0)) > f(0xc))
                found = false;
            else
            {
                const uint8_t flags = *flagsAt;
                app->getMemory<float>(g1) = float(f(0));
                *flagsAt = uint8_t(flags | 1);
            }
        }
        else if (!(double(app->getMemory<float>(g1)) > f(8)))
        {
            const uint8_t flags = *flagsAt;
            app->getMemory<float>(g0) = float(f(4));
            *flagsAt = uint8_t(flags | 4);
        }
        else
        {
            const double u = (f(8) - cc) / mm;
            app->getMemory<float>(g0) = float(u);
            if (jumpBelow(u, f(4)))
                found = false;
            else if (double(app->getMemory<float>(g0)) > f(0xc))
                found = false;
            else
            {
                const uint8_t flags = *flagsAt;
                app->getMemory<float>(g1) = float(f(8));
                *flagsAt = uint8_t(flags | 2);
            }
        }
    }
    else if (0.0 > double(d18))
    {
        const double t = mm * f(0xc) + cc;
        app->getMemory<float>(g1) = float(t);
        if (!(t >= f(0)))
        {
            const double u = (f(0) - cc) / mm;
            app->getMemory<float>(g0) = float(u);
            if (jumpBelow(u, f(4)))
                found = false;
            else if (double(app->getMemory<float>(g0)) > f(0xc))
                found = false;
            else
            {
                const uint8_t flags = *flagsAt;
                app->getMemory<float>(g1) = float(f(0));
                *flagsAt = uint8_t(flags | 1);
            }
        }
        else if (!(double(app->getMemory<float>(g1)) > f(8)))
        {
            const uint8_t flags = *flagsAt;
            app->getMemory<float>(g0) = float(f(0xc));
            *flagsAt = uint8_t(flags | 8);
        }
        else
        {
            const double u = (f(8) - cc) / mm;
            app->getMemory<float>(g0) = float(u);
            if (jumpBelow(u, f(4)))
                found = false;
            else if (double(app->getMemory<float>(g0)) > f(0xc))
                found = false;
            else
            {
                const uint8_t flags = *flagsAt;
                app->getMemory<float>(g1) = float(f(8));
                *flagsAt = uint8_t(flags | 2);
            }
        }
    }
    else if (0.0 > double(d1c))
    {
        if (level)
        {
            const float start = float(sf(0)), left = float(f(0));
            const uint8_t flags = *flagsAt;
            app->getMemory<float>(g1) = left;
            app->getMemory<float>(g0) = start;
            *flagsAt = uint8_t(flags | 1);
        }
        else
        {
            const double u = (f(0) - cc) / mm;
            app->getMemory<u32>(g1) = rect[0];
            app->getMemory<float>(g0) = float(u);
            found = !(jumpBelow(u, f(4)) || double(app->getMemory<float>(g0)) > f(0xc));
            if (found)
                addFlag(1);
        }
    }
    else
    {
        if (level)
        {
            const float start = float(sf(0)), right = float(f(8));
            const uint8_t flags = *flagsAt;
            app->getMemory<float>(g1) = right;
            app->getMemory<float>(g0) = start;
            *flagsAt = uint8_t(flags | 2);
        }
        else
        {
            const double u = (f(8) - cc) / mm;
            app->getMemory<u32>(g1) = rect[2];
            app->getMemory<float>(g0) = float(u);
            found = !(jumpBelow(u, f(4)) || double(app->getMemory<float>(g0)) > f(0xc));
            if (found)
                addFlag(2);
        }
    }
    if (found || keep == 0)
        return g0;
    return 0;
}

/* ---- 0x485f20 ---- */

/* The segment (x0, y0, x1, y1: four floats' bits at `segment`) clipped to
 * the rectangle: its two ends into the four words at `out` (the clipped one
 * the clip finds when an end is outside), their sides in the flags dword at
 * `flagsAt` (cleared first); 1 for a segment wholly outside, else 0.  The
 * pointers may be into the game's memory or the caller's own; the two points
 * the code clips on its stack are locals. */
u32 segmentClipped(App* app, const u32* segment, const u32* rect, u32* out, uint8_t* flagsAt)
{
    const auto f = [&](u32 offset) { return double(bitsToFloat(rect[offset / 4])); };
    const auto s = [&](int i) { return double(bitsToFloat(segment[i])); };
    const auto r = [&](int i) { return f(4 * u32(i)); };
    const auto below = [](double a, double b) { return !(a >= b); };
    std::memset(flagsAt, 0, 4);
    u32 failed = 0;
    // Both ends past one side of the rectangle: nothing of it is in.
    if (!(s(0) >= r(1)) && below(s(2), r(1)))
        return 1;
    if (s(0) > r(3) && s(2) > r(3))
        return 1;
    if (!(s(1) >= r(0)) && below(s(3), r(0)))
        return 1;
    if (s(1) > r(2) && s(3) > r(2))
        return 1;
    const auto inside = [&](int x, int y) {
        return !below(s(x), r(1)) && !(s(x) > r(3)) && !below(s(y), r(0)) && !(s(y) > r(2));
    };
    u32 outside = 0;
    if (inside(0, 1))
    {
        out[0] = segment[0];
        out[1] = segment[1];
    }
    else
    {
        const u32 start[2] = {segment[0], segment[1]};
        const u32 found = clipPointOf(app, start, segment, rect, 1, flagsAt);
        if (found != 0)
        {
            out[0] = app->getMemory<u32>(found);
            out[1] = app->getMemory<u32>(found + 4);
        }
        else
            failed = 1;
        if (failed)
            outside = 1;
    }
    if (outside != 0)
        return outside;
    if (inside(2, 3))
    {
        out[2] = segment[2];
        out[3] = segment[3];
        return outside;
    }
    const u32 end[2] = {segment[2], segment[3]};
    const u32 found = clipPointOf(app, end, segment, rect, 1, flagsAt);
    if (found == 0)
        return 1;
    out[2] = app->getMemory<u32>(found);
    out[3] = app->getMemory<u32>(found + 4);
    return outside;
}

/* ---- 0x4860b0 ---- */

/* The segment (four floats' bits at `segment`) clipped to the rectangle into
 * up to two pieces: how many pieces (0, 1 or 2) to `count`, their ends (four
 * floats' bits each) to `out`; 0 for a segment that is wholly outside, 1
 * otherwise.  An end that is inside stays as it is; an outside one is the
 * clip's point.  The code's working on its stack is locals here; the clip's
 * flags go to a byte of it that the code never sets first and never reads
 * (`sides`: what it holds reaches nothing). */
u32 segmentPieces(App* app, const u32* segment, const u32* rect, u32& count, u32* out)
{
    const auto f = [&](u32 offset) { return double(bitsToFloat(rect[offset / 4])); };
    const auto s = [&](int i) { return double(bitsToFloat(segment[i])); };
    const auto r = [&](int i) { return f(4 * u32(i)); };
    const auto below = [](double a, double b) { return !(a >= b); };
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    uint8_t sides = 0;
    if ((below(s(0), r(1)) && below(s(2), r(1))) || (s(0) > r(3) && s(2) > r(3)) ||
        (below(s(1), r(0)) && below(s(3), r(0))) || (s(1) > r(2) && s(3) > r(2)))
        return 0;
    const auto inside = [&](int x, int y) {
        return !below(s(x), r(1)) && !(s(x) > r(3)) && !below(s(y), r(0)) && !(s(y) > r(2));
    };
    const auto clipFrom = [&](u32 x, u32 y, u32 keep) {
        const u32 point[2] = {x, y};
        return clipPointOf(app, point, segment, rect, keep, &sides);
    };
    const bool first = inside(0, 1), second = inside(2, 3);
    if (first && second)
    {
        count = 0;
        return 1;
    }
    if (first)
    {
        count = 1;
        out[2] = segment[2];
        u32 point[2];
        point[0] = out[2];
        out[3] = segment[3];
        point[1] = bitsOfFloat(float(double(bitsToFloat(out[3]))));
        const u32 found = clipPointOf(app, point, segment, rect, 0, &sides);
        out[0] = word(found);
        out[1] = word(found + 4);
        return 1;
    }
    if (second)
    {
        count = 1;
        out[0] = segment[0];
        u32 point[2];
        point[0] = out[0];
        out[1] = segment[1];
        point[1] = bitsOfFloat(float(double(bitsToFloat(out[1]))));
        const u32 found = clipPointOf(app, point, segment, rect, 0, &sides);
        out[2] = word(found);
        out[3] = word(found + 4);
        return 1;
    }
    const u32 found = clipFrom(segment[0], segment[1], 1);
    if (found == 0)
        return found;
    count = 2;
    out[0] = segment[0];
    out[1] = segment[1];
    out[2] = word(found);
    out[3] = word(found + 4);
    const u32 other = clipFrom(segment[2], segment[3], 0);
    out[4] = segment[2];
    out[5] = segment[3];
    out[6] = word(other);
    out[7] = word(other + 4);
    return 1;
}

/* ---- 0x4873e0 ---- */

constexpr Table<u32> kGroupRects{0x791b60};        // by group: the rectangle that clips its strokes
constexpr u32 kGroupPieces = 0x791b68;             // by group (80 bytes) and piece (16 bytes): the rectangles

/* A stroke (a segment, four floats' bits at `segment`, the game's memory or
 * the caller's own) of group `group` drawn in colour `colour` on `surface`:
 * mode 0 as it is, mode 1 clipped to the group's
 * rectangle, mode 2 clipped and then cut by each of the group's rectangles in
 * turn into the pieces that are left (a piece wholly cut away goes, one cut
 * in two makes two) -- each piece two vertices, 32 bytes each.  The code's
 * working on its stack is locals here, but the word the vertices' taking
 * (0x49bf40, hudrecords's takeVertices) writes its first vertex to, a host
 * local. */
void strokeDrawn(App* app, u32 group, u32 mode, const u32* segment, u32 colour, u32 surface)
{
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    const auto set = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    // `pairs` pairs of vertices taken from the surface: the first's address.
    const auto taken = [&](u32 pairs, u32& vertex) {
        vertex = 0;
        frontend::hudrecords::takeVertices(app, surface, pairs, &vertex);
    };
    u32 clipped[4] = {};       // the segment as drawn
    uint8_t sides[4] = {};     // the clip's flags, which nothing reads after
    if (mode == 0)
    {
        for (u32 i = 0; i < 4; ++i)
            clipped[i] = segment[i];
    }
    else if (segmentClipped(app, segment, &app->getMemory<u32>(kGroupRects(app, int32_t(group))), clipped, sides) != 0)
        return;
    if (mode != 2)
    {
        u32 vertex;
        taken(1, vertex);
        set(vertex, clipped[0]);
        set(vertex + 4, clipped[1]);
        set(vertex + 0x20, clipped[2]);
        set(vertex + 0x24, clipped[3]);
        set(vertex + 0x10, colour);
        set(vertex + 0x20 + 0x10, colour);
        return;
    }
    // The pieces, four words each: the code's room is ten of them (geometrically a segment less n
    // rectangles is at most n + 1 pieces); the array is larger so that no count can run past it.
    u32 pieces[16][4];
    u32 count = 1;                     // how many pieces
    u32 index = 0;                     // the piece being cut
    u32 out[8] = {};                   // segmentPieces' pieces
    u32 made = 0;                      // and how many
    for (u32 i = 0; i < 4; ++i)
        pieces[0][i] = clipped[i];
    while (int32_t(index) < int32_t(count))
    {
        u32 r = 0;
        const u32 rectCount = word(0x55d694 + group * 4);
        while (int32_t(r) < int32_t(rectCount))
        {
            const u32* rect = &app->getMemory<u32>(kGroupPieces + 80 * group + (r << 4));
            u32* const piece = pieces[index];
            if (segmentPieces(app, piece, rect, made, out) != 0)
            {
                if (made == 0)
                {
                    const u32 last = count - 1;
                    count = last;
                    if (int32_t(index) < int32_t(last))
                    {
                        std::memcpy(piece, pieces[last], sizeof pieces[last]);
                        r = 0xffffffff;
                    }
                    else
                        r = rectCount;
                }
                else if (made == 1)
                    std::memcpy(piece, out, 16);
                else if (made == 2)
                {
                    std::memcpy(piece, out, 16);
                    std::memcpy(pieces[count], out + 4, 16);
                    count = count + 1;
                }
            }
            r = r + 1;
        }
        index = index + 1;
    }
    if (count == 0)
        return;
    // (the count again, which 0x49bf40 does not read)
    u32 vertex;
    taken(count, vertex);
    for (u32 k = 0; int32_t(k) < int32_t(count); ++k)
    {
        const u32* const piece = pieces[k];
        set(vertex, piece[0]);
        set(vertex + 4, piece[1]);
        set(vertex + 0x20, piece[2]);
        app->getMemory<float>(vertex + 0x24) = float(double(bitsToFloat(piece[3])));
        set(vertex + 0x10, colour);
        set(vertex + 0x30, colour);
        vertex += 0x40;
    }
    return;
}

/* ---- 0x485a60 ---- */

constexpr Var<int32_t> kStandingsWidth{0x7d3684};
constexpr Var<float> kStandingsFactorA{0x53b67c};
constexpr Var<double> kStandingsFactorB{0x53b680}, kStandingsLimit{0x53b688};

/* How far apart two racers' rows in the standings are, for the order they go
 * in: when both are shown in the big form (flag and kind 3) the difference of
 * their places, else a distance of the rows' heights divided by the larger of
 * the two ratios of a row to the box, chopped to an integer -- 0 when there is
 * no ratio to speak of. */
int32_t standingsGap(App* app, u32 first, u32 second)
{
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    if (kStandingsWidth(app) <= 0x200)
        return 0;
    const int32_t high = int32_t(word(second + 8)), low = int32_t(word(first + 8));
    if (high == 0 || low == 0)
        return 0;
    const int32_t integer = chopped(double(app->getMemory<float>(second + 0x7c0)));
    const float size = float((double(integer) * double(kStandingsFactorA(app))) * kStandingsFactorB(app));
    const int32_t gap = low - high;
    const bool bigSecond = (app->getMemory<uint8_t>(second + 0x200) & 1) != 0 && word(second + 0x2c4) == 3;
    const bool bigFirst = (app->getMemory<uint8_t>(first + 0x200) & 1) != 0 && word(first + 0x2c4) == 3;
    if (bigSecond && bigFirst)
        return int32_t(word(first + 0x228) - word(second + 0x228));
    const double width = double(int32_t(kStandingsWidth(app) - 0x200));
    const float ratioSecond = float(bigSecond ? double(int32_t(word(second + 0x224))) / double(int32_t(word(second + 0x228) - 0x200))
                                              : double(high) / width);
    const float ratioFirst = float(bigFirst ? double(int32_t(word(first + 0x224))) / double(int32_t(word(first + 0x228) - 0x200))
                                             : double(low) / width);
    if (jumpBelow(1.0, double(size)))
    {
        if (double(size) >= double(ratioSecond))
            return chopped(double(gap) / double(size));
        return chopped(double(gap) / double(ratioSecond));
    }
    if (double(ratioFirst) > kStandingsLimit(app))
        return chopped(double(gap) / double(ratioFirst));
    if (double(ratioSecond) > kStandingsLimit(app))
        return chopped(double(gap) / double(ratioSecond));
    return 0;
}

/* ---- 0x486df0 ---- */

/* A quad of four corners given as eight floats (x, y of the box's sides in
 * the order the code has them) on the surface `surface` with a colour and two
 * more floats for each corner, each pair written to the corner that has it and
 * copied through the x87 to its neighbour.  Nothing is drawn for a box less
 * than a pixel each way (the sides chopped to integers). */
void quadOfBox(App* app, const arena::Words& words)
{
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    const auto set = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    const auto copyFloat = [&](u32 from, u32 to) { app->getMemory<float>(to) = float(double(app->getMemory<float>(from))); };
    const auto arg = [&](int i) { return words.word[i]; };
    const u32 surface = arg(9);
    const int32_t n3 = chopped(double(bitsToFloat(arg(3)))), n1 = chopped(double(bitsToFloat(arg(1))));
    if (n3 - 1 <= n1)
        return;
    const int32_t n2 = chopped(double(bitsToFloat(arg(2)))), n0 = chopped(double(bitsToFloat(arg(0))));
    if (n2 - 1 <= n0)
        return;
    u32 high[4], low[4];   // each side's two vertices: the address, the number
    for (int i = 0; i < 4; ++i)
        vertexPair(app, surface, high[i], low[i]);
    quadQueuedAt(app, surface, low[0], low[1], low[2], low[3]);
    const u32 p[4] = {high[0], high[1], high[2], high[3]};
    set(p[3] + 0x10, arg(8));
    set(p[2] + 0x10, word(p[3] + 0x10));
    set(p[1] + 0x10, word(p[2] + 0x10));
    set(p[0] + 0x10, word(p[1] + 0x10));
    set(p[3], arg(1));
    copyFloat(p[3], p[0]);
    set(p[2], arg(3));
    copyFloat(p[2], p[1]);
    set(p[1] + 4, arg(0));
    copyFloat(p[1] + 4, p[0] + 4);
    set(p[3] + 4, arg(2));
    copyFloat(p[3] + 4, p[2] + 4);
    set(p[3] + 0x18, arg(5));
    copyFloat(p[3] + 0x18, p[0] + 0x18);
    set(p[2] + 0x18, arg(7));
    copyFloat(p[2] + 0x18, p[1] + 0x18);
    set(p[1] + 0x1c, arg(4));
    copyFloat(p[1] + 0x1c, p[0] + 0x1c);
    set(p[3] + 0x1c, arg(6));
    copyFloat(p[3] + 0x1c, p[2] + 0x1c);
    return;
}

/* ---- 0x484070 ---- */

/* The race HUD set up as a race starts: its counters cleared, its colour slots
 * and pictures put, its batches, geometry, map, tables and columns started
 * (the columns given the screen's size as two floats), each pane drawn and
 * scrolled once, a stop check of the loading screen after each step. */
void startMapOutline(App* app);
void startHudTables(App* app);
void startColumns(App* app, u32 widthBits, u32 heightBits);

void startHud(App* app)
{
    const auto set = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    constexpr u32 kUnset = 0xffffffff;   // the colour slots' two words, and the light's fourth argument
    constexpr u32 kLightVector = 0x55d448;
    constexpr u32 kGrey = 0xffa0a0a0;
    // The loading screen's stop check (0x4a33d0).
    const auto prepared = [&] { frontend::raceloading::stopCheck(app); };
    // A picture's queue `queue` made ready (0x49bc80), its texture `texture`.
    const auto pictureTaken = [&](u32 queue, u32 texture) { frontend::hudlayout::queueStart(app, queue, texture); };
    for (const u32 at : {0x700234u, 0x70023cu, 0x700230u, 0x700238u, 0x791b1cu, 0x725228u, 0x725210u})
        set(at, 0);
    prepared();
    frontend::renderhud::loadHudPictures(app);
    prepared();
    set(0x55d338, kUnset);
    set(0x55d33c, kUnset);
    set(0x55b088, 4);
    // 0x4e01c0: the vector made a unit one in place.
    vertices::makeUnitVector(app, kLightVector, kLightVector);
    frontend::hudrecords::addLight(app, 0xff99aaaau, kLightVector, kUnset, 0u);
    const u32 texture = word(0x55d2f0 + 4 * word(0x55d2d8)) != 0 ? 0x67901c : 0;
    frontend::hudrecords::setTexture(app, texture);
    set(0x55b088, 3);
    set(0x791b44, kLightVector);
    frontend::hudrecords::setTexture(app, 0u);
    set(0x55b088, 0);
    frontend::hudrecords::setFlat(app, kGrey, kGrey, 0xff808080u);
    frontend::hudrecords::setTexture(app, 0u);
    pictureTaken(0x725748, 0);
    pictureTaken(0x749a38, word(0x791aec));
    pictureTaken(0x700248, word(0x791aec));
    pictureTaken(0x76da48, word(0x791a98));
    // The HUD's line mesh, its batches, the map's outline and the tables started, each followed by the stop check.
    frontend::hudelements::prepareLines(app);
    prepared();
    frontend::renderhud::setUpHudVertices(app);
    prepared();
    startMapOutline(app);
    prepared();
    startHudTables(app);
    prepared();
    // Two floats pushed, the screen's height first.
    const float width = float(double(int32_t(word(0x7cdac8)))), height = float(double(int32_t(word(0x7cdacc))));
    startColumns(app, bitsOfFloat(width), bitsOfFloat(height));
    // The panes drawn (0x4844c0) and their texts aligned (0x480a00), view 0 and then 1.
    const auto paneDrawn = [&](u32 view) {
        return hudPaneSetOf(app, view);
    };
    paneDrawn(0);
    prepared();
    paneDrawn(1);
    prepared();
    frontend::hudlayout::setAlignments(app, 0u);
    prepared();
    frontend::hudlayout::setAlignments(app, 1u);
    prepared();
    set(0x55d440, 1);
}

/* What the text-drawing functions below carry between their calls: the x87 value port_text's last call gave
 * back (the text scale before, or how wide a text is), where the game's code has it, st(0). */
struct Walk
{
    App* app;
    double value = 0.0;
    /* The menus' pointer's hot spot (0x4dab10), as C++: the two words at `x` and `y` of the game's memory. */
    void hotSpot(u32 x, u32 y)
    {
        frontend::menuwidgets::pointerHotSpot(app, reinterpret_cast<u32*>(nfs3hp::arena::memory(app, x)),
                                        reinterpret_cast<u32*>(nfs3hp::arena::memory(app, y)));
    }
    /* port_text's (the text scale set and the rest): the text scale set, the one before into `value`; a text in the
     * game's memory or on the host measured in whole pixels, measured, or drawn at x, y, how wide into `value`. */
    void textScale(u32 scale) { value = text::textScaleSet(app, scale); }
    void textMeasured(u32 text) { value = measuredAt(app, text).value; }
    void textWidth(u32 text) { value = widthAt(app, text).value; }
    void textDrawn(u32 text, u32 x, u32 y) { value = drawnAt(app, text, x, y).value; }
    void textMeasured(const char* text) { value = text::host::textMeasured(app, text).value; }
    void textWidth(const char* text) { value = text::host::textMeasuredWithOverhang(app, text).value; }
    void textDrawn(const char* text, u32 x, u32 y) { value = drawnAt(app, text, x, y).value; }
    /* The game's sprintf (0x4df690) into the host's `buffer`. */
    void sprintfInto(char* buffer, u32 format, const arena::Words& words) { sprintfAt(app, buffer, format, words); }};

/* ---- 0x48a3a0 ---- */

constexpr u32 kRankFormat = 0x53b820, kRankOfFormat = 0x53b8b0;   // "%d", " of %d"
constexpr Var<float> kRankPadRight{0x53b8b8}, kRankPadLeft{0x53b8bc};

/* A place "3rd of 8" drawn: the number (the scale `scaleMain`) and its ordinal
 * suffix (the scale `scaleSuffix`) and " of 8", one after the other from x, or
 * (mode 2) right to left to end at x2; kept inside the screen on the left to
 * right way -- moved left to end at its edge -- and from the other side kept
 * past its own length.  The text's widths are the x87 values the width
 * functions leave.  The x the code moves along in its stack argument's place
 * is a local here (nothing reads that word after). */
void rankDrawn(App* app, u32 number, u32 count, u32 scaleSuffix, u32 scaleMain, u32 colour,
               u32 left, u32 right, u32 y, u32 mode)
{
    // The texts sprintf makes, in the 0x10c bytes the code's frame has for them.
    char buffer[0x10c];
    Walk w{app};
    u32 suffix = 0;
    kTextColour.set(app, colour);
    w.textScale(scaleMain);
    w.sprintfInto(buffer, kRankFormat, arena::Words{number});
    w.textMeasured(buffer);
    const float widthNumber = float(w.value);
    w.textScale(scaleSuffix);
    suffix = frontend::hudelements::ordinalLetters(app, number);
    w.textMeasured(suffix);
    const float widths = float(w.value + double(widthNumber));
    w.textScale(scaleMain);
    w.sprintfInto(buffer, kRankOfFormat, arena::Words{count});
    w.textWidth(buffer);
    const float length = float(w.value + double(widths));
    if (mode != 2)
    {
        int32_t x = int32_t(left);
        const float limit = float(double(int32_t(kScreenRight(app))));
        if (!jumpBelow(double(x) + double(length), double(limit)))
            x = chopped((double(limit) - double(length)) + double(kRankPadRight(app)));
        w.textScale(scaleMain);
        w.sprintfInto(buffer, kRankFormat, arena::Words{number});
        w.textDrawn(buffer, u32(x), y);
        x = chopped(w.value + double(x));
        w.textScale(scaleSuffix);
        suffix = frontend::hudelements::ordinalLetters(app, number);
        w.textDrawn(suffix, u32(x), y);
        x = chopped(w.value + double(x));
        w.textScale(scaleMain);
        w.sprintfInto(buffer, kRankOfFormat, arena::Words{count});
        w.textDrawn(buffer, u32(x), y);
        return;
    }
    int32_t x = int32_t(right);
    if (jumpBelow(double(x), double(length)))
        x = chopped(double(length) + double(kRankPadLeft(app)));
    w.textScale(scaleMain);
    w.sprintfInto(buffer, kRankOfFormat, arena::Words{count});
    w.textWidth(buffer);
    x = chopped(double(x) - w.value);
    w.textDrawn(buffer, u32(x), y);
    w.textScale(scaleSuffix);
    suffix = frontend::hudelements::ordinalLetters(app, number);
    w.textWidth(suffix);
    x = chopped(double(x) - w.value);
    suffix = frontend::hudelements::ordinalLetters(app, number);
    w.textDrawn(suffix, u32(x), y);
    w.textScale(scaleMain);
    w.sprintfInto(buffer, kRankFormat, arena::Words{number});
    w.textWidth(buffer);
    x = chopped(double(x) - w.value);
    w.textDrawn(buffer, u32(x), y);
}

/* ---- 0x48a660 ---- */

constexpr Var<u32> kLabelsOn{0x55fe3c}, kMenuOpen{0x7a3d10}, kCursorX{0x55d6b0}, kCursorY{0x55d6b4};
constexpr Var<int32_t> kPaneRight{0x7d367c}, kPaneBottom{0x7d3678}, kRowGap{0x55d6c0}, kColumnGap{0x7925c0};
constexpr Var<int32_t> kLabelCount{0x5efda0}, kReplayOn{0x7cd948};
constexpr Var<float> kRowsFactorA{0x53b8c0}, kRowsFactorB{0x53b8c4};
constexpr Var<double> kRowsFactorC{0x53b8d4};
constexpr u32 kRaceCars = 0x5efac8, kPaneRects = 0x7497d8, kLabelRecords = 0x72529c;
constexpr u32 kHoverFlags = 0x55e5ec, kHoverReset = 0x563d3c, kMouseButtons = 0x55e5ed;
// The line the text of a kind of row is drawn in the colour of: kinds 1 to 7, anything else the last.
constexpr u32 kRowColours[7] = {0xff505050, 0xff505050, 0xff505050, 0xffa0a0a0, 0xffc0c0c0, 0x9ffafa00, 0x9ffafa00};

/* fistp as the code does it without __CHP: `value` rounded the way the x87's
 * control word says. */
int32_t stored(double value)
{
    return fp::toInteger<int32_t>(nfs::Float(value));
}

/* The HUD's table of labelled rows -- the racers on the screen `group` --
 * drawn from the top y (fourth argument) down, a row at a time: the name in
 * the colour of the row's kind, then the language's line of it ("%d %s" with
 * the label's number), and for the later kinds the text of the label itself in
 * the next column; the rows a text line and a half apart (the Modern Patch's
 * 12.414/13), the first x past the left edge (second argument) by the width
 * 4/640 of the HUD's reference.  While the mouse is on a row in the columns
 * (left and right edges, second and third arguments) and no pointer is
 * on the racer already, the racer is picked (its label's record) and shown.
 *  */
void drawLabelRows(App* app, u32 group, u32 scale, u32 leftAt, u32 rightAt, u32 topAt)
{
    // The row's number line sprintf makes, in the 0x3c bytes the code's frame has for it.
    char buffer[0x3c];
    const int32_t left = int32_t(leftAt), right = int32_t(rightAt);
    Walk w{app};
    u32 fontWidth = 0, fontHeight = 0, line = 0;
    const double width = double(int32_t(hudReferenceWidth(app)));   // (the port's HUD scale change: was [0x7cdac8])
    const double inset = (width * double(kRowsFactorA(app))) * double(kRowsFactorB(app));
    const int32_t textX = stored(inset) + left + 2;
    int32_t mouseX = 0, mouseY = 0;
    if (kLabelsOn(app) != 0 && kMenuOpen(app) == 0)
    {
        app->getMemory<u32>(kHoverReset) = 0;
        w.hotSpot(kCursorX.at, kCursorY.at);
        const u32 x = kCursorX(app) - 8;
        mouseX = kPaneRight(app) - int32_t(x);
        mouseY = kPaneBottom(app) - int32_t(kCursorY(app));
        kCursorX.set(app, x);
    }
    w.textScale(scale);
    fontWidth = frontend::hudrecords::characterDrop(app, 0x30u);
    fontHeight = text::characterHeight(app, 0x30u);
    const int32_t lineHeight = int32_t(fontHeight + fontWidth);   // the font's height and its width
    const int32_t rowStep = chopped((double(lineHeight) * 12.414) * kRowsFactorC(app));   // (the port's HUD scale change: was [0x53b8cc] = 20)
    int32_t y = int32_t(topAt) + stored(inset) + 2;
    const int32_t nameX = textX;
    const int32_t numberX = textX + kRowGap(app);
    const int32_t labelX = numberX + kColumnGap(app);
    for (int32_t i = 0; i < kLabelCount(app); ++i)
    {
        const u32 slotWord = u32(i) * 4;
        const u32 target = app->getMemory<u32>(slotWord + kLabelTargets);
        if (target == 0)
            continue;
        const u32 label = group * 320 + u32(i) * 40 + kLabels;
        const u32 kind = app->getMemory<u32>(label);
        kTextColour.set(app, kind - 1 > 6 ? 0xff505050 : kRowColours[kind - 1]);
        w.textDrawn(target, u32(nameX), u32(y));
        if (kind == 1 || kind == 2 || app->getMemory<u32>(slotWord + kLabelIds) == 1)
        {
            const u32 id = kind == 1 ? 0x14a : kind == 2 ? 0x14b : 0x14c;
            line = u32(text::lineText(app, int32_t(id), u32(nameX)));
            w.sprintfInto(buffer, line, arena::Words{});
        }
        else
        {
            line = u32(text::lineText(app, int32_t(0x14d), u32(nameX)));
            w.sprintfInto(buffer, 0x53b7f4, arena::Words{app->getMemory<u32>(slotWord + kLabelIds), line});
        }
        w.textDrawn(buffer, u32(numberX), u32(y));
        if (int32_t(kind) >= 4)
        {
            w.textDrawn(label + 4, u32(labelX), u32(y));
        }
        y += rowStep;
        if (kLabelsOn(app) == 0 || kMenuOpen(app) != 0)
            continue;
        if (mouseX <= left || mouseX >= right)
            continue;
        if (y - rowStep >= mouseY || y <= mouseY)
            continue;
        if ((app->getMemory<uint8_t>(kMouseButtons) & 1) == 0)
            continue;
        const u32 record = app->getMemory<u32>(group * 320 + u32(i) * 40 + kLabelRecords);
        const u32 racer = app->getMemory<u32>(kRaceCars + 4 * app->getMemory<u32>(record + 0x1f0));
        if ((app->getMemory<uint8_t>(racer + 0x200) & 1) != 0 && app->getMemory<u32>(racer + 0x2c4) == 3)
            continue;
        if ((app->getMemory<uint8_t>(racer + 0x200) & 1) != 0 && app->getMemory<u32>(racer + 0x2c4) == 4)
            continue;
        if (std::int32_t(gameSettings(app).replayMode) >= 2)
        {
            const u32 rect = kPaneRects + group * 368;
            if (mouseX >= app->getMemory<int32_t>(rect) && mouseX <= app->getMemory<int32_t>(rect + 8) &&
                mouseY >= app->getMemory<int32_t>(rect + 4) && mouseY <= app->getMemory<int32_t>(rect + 0xc))
                continue;
        }
        if (gameSettings(app).replayMode == 2 && kReplayOn(app) != 0)
            continue;
        app->getMemory<u32>(kHoverFlags) = 0;
        const u32 index = app->getMemory<u32>(app->getMemory<u32>(group * 320 + u32(i) * 40 + kLabelRecords) + 0x1f0);
        gameSettings(app).viewedPlayer = index;
        carstate::camerasAttached(app, group, index);
        frontend::hudrecords::rebuildView(app, group);
    }
    return;
}

/* ---- 0x48ae70 ---- */

constexpr Var<int32_t> kStandingRows{0x7254f8};      // how many rows the standings have
constexpr u32 kStandingRow = 0x7254fc;             // by row, 24 bytes: name, colour, value, colour, flag, racer
constexpr Var<float> kStandingsInsetA{0x53b924}, kStandingsInsetB{0x53b928};
constexpr Var<double> kStandingsHeightA{0x53b92c}, kStandingsHeightB{0x53b934};
constexpr Var<int32_t> kNameWidth{0x55d6c0}, kValueWidth{0x55d6c4};
constexpr u32 kRowCounts = 0x55d6a8;               // by group: how many rows are drawn
constexpr u32 kRowRects = 0x792340;                // by group (320) and row (20): left, top, right, bottom, racer
constexpr u32 kBlankText = 0x792320;
constexpr u32 kPlusText = 0x53b8dc, kMinusText = 0x53b8e0;

/* The racer's standings drawn at x (second argument), y (third) for group
 * `group` (fourth), the text at the scale given: a row of the table at a
 * time -- its name, then the line "Busted" or the value (a time, signed with
 * a sign column) -- each row's rectangle noted for the mouse (left, top,
 * right, bottom and the racer's number); then the mouse on one of the
 * rectangles, no pointer on a racer already and no player's own, picks the
 * racer and shows him.  Everything is the width and height of the HUD's
 * reference.  */
void drawStandings(App* app, u32 scale, u32 left, u32 firstY, u32 group)
{
    // A row's time as text.
    char buffer[0x128] = {};
    Walk w{app};
    u32 fontHeight = 0, line = 0;
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    const auto set = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    const double inset = (double(int32_t(hudReferenceWidth(app))) * double(kStandingsInsetA(app))) * double(kStandingsInsetB(app));
    const int32_t pad = stored(inset) + 2;
    const u32 x = left + u32(pad);
    u32 y = firstY + u32(pad);   // the top of the row being drawn
    w.textScale(scale);
    const double high = (double(int32_t(hudReferenceHeight(app))) * kStandingsHeightA(app)) * kStandingsHeightB(app);
    const u32 spacing = u32(chopped(high));
    fontHeight = text::characterHeight(app, 0x49u);
    const int32_t rowHeight = int32_t(spacing + fontHeight);
    const u32 countAt = kRowCounts + 4 * group;
    set(countAt, 0);
    int32_t count = 0;
    for (; count < kStandingRows(app); ++count)
    {
        const u32 row = kStandingRow + 24 * u32(count);
        kTextColour.set(app, word(row + 4));
        w.textDrawn(word(row), x, y);
        kTextColour.set(app, word(row + 0xc));
        const u32 nameEnd = u32(kNameWidth(app)) + x;
        u32 shown = 0, shownX = nameEnd;   // the text drawn after the name, and its x
        const char* shownHost = nullptr;   // or that text when it is the host's
        const u32 value = word(row + 8);
        if (word(row + 0x10) != 0)
        {
            line = u32(text::lineText(app, int32_t(0x14a), nameEnd));
            shown = line;
        }
        else if (value == 0)
        {
            shown = kBlankText;
            shownX = nameEnd + u32(kValueWidth(app));
        }
        else
        {
            frontend::hudelements::formatTime(app, buffer, value);
            if (int32_t(word(row + 8)) > 0)
            {
                w.textDrawn(kMinusText, u32(kNameWidth(app)) + x, y);
            }
            if (int32_t(word(row + 8)) < 0)
            {
                w.textDrawn(kPlusText, u32(kNameWidth(app)) + x, y);
            }
            shownHost = buffer;
            shownX = u32(kValueWidth(app)) + (u32(kNameWidth(app)) + x);
        }
        if (shownHost != nullptr)
            w.textDrawn(shownHost, shownX, y);
        else
            w.textDrawn(shown, shownX, y);
        const u32 used = word(countAt);
        const u32 rect = kRowRects + 320 * group + 20 * used;
        const int32_t top = int32_t(y);
        y += u32(rowHeight);
        app->getMemory<float>(rect) = float(int32_t(x));
        app->getMemory<float>(rect + 4) = float(top);
        app->getMemory<float>(rect + 8) = float(int32_t(u32(kNameWidth(app)) + x));
        set(rect + 0x10, word(row + 0x14));
        app->getMemory<float>(rect + 0xc) = float(int32_t(y));
        set(countAt, used + 1);
    }
    if (kLabelsOn(app) == 0 || kMenuOpen(app) != 0)
        return;
    set(kHoverReset, 0);
    w.hotSpot(kCursorX.at, kCursorY.at);
    const u32 cursor = kCursorX(app) - 8;
    const int32_t mouseY = kPaneBottom(app) - int32_t(kCursorY(app));
    kCursorX.set(app, cursor);
    const int32_t mouseX = kPaneRight(app) - int32_t(cursor);
    int32_t hit = -1;
    for (int32_t j = 0; j < int32_t(word(countAt)); ++j)
    {
        const u32 rect = kRowRects + 320 * group + 20 * u32(j);
        const float across = float(mouseX);
        if (jumpBelow(double(across), double(app->getMemory<float>(rect))))
            continue;
        if (jumpBelow(double(mouseY), double(app->getMemory<float>(rect + 4))))
            continue;
        if (double(across) > double(app->getMemory<float>(rect + 8)))
            continue;
        if (double(float(mouseY)) > double(app->getMemory<float>(rect + 0xc)))
            continue;
        hit = j;
        break;
    }
    if (hit == -1 || (app->getMemory<uint8_t>(kMouseButtons) & 1) == 0)
        return;
    const u32 index = word(kRowRects + 320 * group + 20 * u32(hit) + 0x10);
    const u32 racer = word(kRaceCars + 4 * index);
    if ((app->getMemory<uint8_t>(racer + 0x200) & 1) != 0 && word(racer + 0x2c4) == 3)
        return;
    if ((app->getMemory<uint8_t>(racer + 0x200) & 1) != 0 && word(racer + 0x2c4) == 4)
        return;
    if (std::int32_t(gameSettings(app).replayMode) >= 2)
    {
        const u32 rect = kPaneRects + group * 368;
        if (mouseX >= app->getMemory<int32_t>(rect) && mouseX <= app->getMemory<int32_t>(rect + 8) &&
            mouseY >= app->getMemory<int32_t>(rect + 4) && mouseY <= app->getMemory<int32_t>(rect + 0xc))
            return;
    }
    if (gameSettings(app).replayMode == 2 && kReplayOn(app) != 0)
        return;
    set(kHoverFlags, 0);
    gameSettings(app).viewedPlayer = index;
    carstate::camerasAttached(app, group, index);
    frontend::hudrecords::rebuildView(app, group);
    return;
}

/* ---- 0x48aa40 ---- */

constexpr Var<u32> kColumnsWidth{0x55d6b8}, kColumnsHeight{0x55d6bc}, kTextSize{0x791b4c};
constexpr Var<u32> kTimeWidth{0x55d6c8};
constexpr Var<int32_t> kTableRight{0x7925c0}, kTableBottom{0x7925c4}, kTableWidth{0x7925c8}, kTableHeight{0x7925cc};
constexpr u32 kRacerRecords = 0x5efc48;            // by racer: the record
constexpr Var<double> kColumnsA{0x53b8fc}, kColumnsB{0x53b904}, kRowsA{0x53b914}, kRowsB{0x53b91c};
constexpr Var<float> kColumnsC{0x53b90c}, kColumnsD{0x53b910};
constexpr u32 kColumnsFormat = 0x53b7f4, kCompactFormat = 0x53b658;   // "%d %s", twice
constexpr u32 kBarsText = 0x792320;

/* A string of the game's copied: bytes up to and with the NUL. */
void stringCopied(App* app, u32 to, u32 from)
{
    for (;; ++to, ++from)
    {
        const uint8_t c = app->getMemory<uint8_t>(from);
        app->getMemory<uint8_t>(to) = c;
        if (c == 0)
            break;
    }
}

u32 stringEnd(App* app, u32 at)
{
    while (app->getMemory<uint8_t>(at) != 0)
        ++at;
    return at;
}

/* The HUD's tables started for a screen of the size given (two floats, the
 * width first; the sizes the HUD fits itself to are the reference's): the
 * widths of the table's columns -- of a sign, of a time at the current
 * size -- as the widest of the texts that go in them, the name column as wide
 * as the widest racer's name, then the table's width, its height (a line of
 * the font and the row spacing for each racer) and the right edge from the
 * widest of the language's lines for the columns.  Of its two texts of 0x100
 * bytes are the host's. */
void startColumns(App* app, u32 widthBits, u32 heightBits)
{
    char first[0x100] = {};
    char second[0x100];
    Walk w{app};
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    // The width of the text at `text`, as the x87 value the width function leaves.
    const auto widthOf = [&](u32 text, double& width) {
        w.textWidth(text);
        width = w.value;
    };
    // The same of the host's text.
    const auto widthOfHost = [&](const char* text, double& width) {
        w.textWidth(text);
        width = w.value;
    };
    // The greater of two lines' widths as a float, the second's measured again as the code does.
    const auto widest = [&](u32 one, u32 other, float& wide) {
        double a, b;
        widthOf(one, a);
        const float stored = float(a);
        widthOf(other, b);
        double c;
        widthOf(jumpBelow(b, double(stored)) ? one : other, c);
        wide = float(c);
    };
    kColumnsWidth.set(app, widthBits);
    kColumnsHeight.set(app, heightBits);
    w.textScale(kTextSize(app));
    float wide;
    widest(kPlusText, kMinusText, wide);
    kValueWidth.set(app, chopped(double(wide)));
    frontend::hudelements::formatTime(app, first, 0u);
    double length;
    widthOfHost(first, length);
    kTimeWidth.set(app, u32(chopped(length)));
    stringCopied(app, kBarsText, kMinusText);
    for (;;)
    {
        double bars;
        widthOf(kBarsText, bars);
        if (!(double(int32_t(kTimeWidth(app))) > bars))
            break;
        stringCopied(app, stringEnd(app, kBarsText), kMinusText);
    }
    app->getMemory<uint8_t>(stringEnd(app, kBarsText) - 1) = 0;
    const double columns = (double(int32_t(hudReferenceWidth(app))) * kColumnsA(app)) * kColumnsB(app);
    kTimeWidth.set(app, kTimeWidth(app) + u32(chopped(columns)));
    kNameWidth.set(app, 0);
    for (int32_t racer = 0; racer < kLabelCount(app); ++racer)
    {
        const u32 record = word(kRacerRecords + 4 * u32(racer));
        if (record == 0 || word(record + 0x220) == 0)
            continue;
        double name;
        widthOf(word(record + 0x220) + 0x34, name);
        const float have = float(double(kNameWidth(app)));
        float taller = have;
        if (!jumpBelow(name, double(have)))
        {
            double again;
            widthOf(word(word(kRacerRecords + 4 * u32(racer)) + 0x220) + 0x34, again);
            taller = float(again);
        }
        kNameWidth.set(app, chopped(double(taller)));
    }
    const double wide2 = double(int32_t(hudReferenceWidth(app)));
    const int32_t nameStep = chopped((wide2 * kColumnsA(app)) * kColumnsB(app));
    const int32_t gap = stored((wide2 * double(kColumnsC(app))) * double(kColumnsD(app)));
    kNameWidth.set(app, kNameWidth(app) + nameStep);
    const int32_t sum = kNameWidth(app) + kValueWidth(app);
    kTableWidth.set(app, int32_t(kTimeWidth(app)) + sum + gap + 2);
    const double tall = (double(int32_t(hudReferenceHeight(app))) * kRowsA(app)) * kRowsB(app);
    const int32_t extra = chopped(tall);
    u32 fontHeight = 0;
    fontHeight = text::characterHeight(app, 0x49u);
    kTableBottom.set(app, (kLabelCount(app) + 1) * (int32_t(fontHeight) + extra));
    // The language's lines for the columns, the widest of each pair.
    u32 line;
    double a, b, c;
    line = u32(text::lineText(app, int32_t(0x14a), 0u));
    widthOf(line, a);
    kTableRight.set(app, chopped(a));
    line = u32(text::lineText(app, int32_t(0x14b), 0u));
    widthOf(line, b);
    {
        const float kept = float(double(int32_t(kTableRight(app))));
        float more = kept;
        if (!jumpBelow(b, double(kept)))
        {
            line = u32(text::lineText(app, int32_t(0x14b), 0u));
            widthOf(line, c);
            more = float(c);
        }
        kTableRight.set(app, chopped(double(more)));
    }
    line = u32(text::lineText(app, int32_t(0x14d), 0u));
    w.sprintfInto(first, kColumnsFormat, arena::Words{0x63, line});
    {
        double d;
        widthOfHost(first, d);
        const float kept = float(double(int32_t(kTableRight(app))));
        float more = kept;
        if (!jumpBelow(d, double(kept)))
        {
            widthOfHost(first, c);
            more = float(c);
        }
        kTableRight.set(app, chopped(double(more)));
    }
    const auto text = [&](u32 id, u32& into) { into = u32(text::lineText(app, int32_t(id), 0u)); };
    // The top speed lines: the compact format (the port's HUD scale change: was "%d %s - %d %s %s") with the rest as arguments.
    u32 l15e, l156a, l156b;
    text(0x15e, l15e);
    text(0x156, l156a);
    text(0x156, l156b);
    w.sprintfInto(first, kCompactFormat, arena::Words{0x3e7, l156b, 0x3e7, l156a, l15e});
    u32 m15e, m157a, m157b;
    text(0x15e, m15e);
    text(0x157, m157a);
    text(0x157, m157b);
    w.sprintfInto(second, kCompactFormat, arena::Words{0x3e7, m157b, 0x3e7, m157a, m15e});
    double widthFirst, widthSecond, widest2;
    widthOfHost(first, widthFirst);
    const float storedFirst = float(widthFirst);
    widthOfHost(second, widthSecond);
    if (jumpBelow(widthSecond, double(storedFirst)))
        widthOfHost(first, widest2);
    else
        widthOfHost(second, widest2);
    const float longest = float(widest2);
    const double screen = double(int32_t(hudReferenceWidth(app)));
    const int32_t sumNow = int32_t(kNameWidth(app)) + int32_t(kTableRight(app));
    const double with = double(sumNow) + double(longest);
    const double scaled = (screen * double(kColumnsC(app))) * double(kColumnsD(app));
    const float kept = float(with);
    const int32_t doubled = stored(scaled) * 2 + 4;
    kTableHeight.set(app, chopped(double(doubled) + double(kept)));
    return;
}

/* ---- 0x48cdb0 ---- */

constexpr Var<int32_t> kOutlineSamples{0x5dd940};
constexpr Var<u32> kOutlineBase{0x5dd948};
constexpr Var<double> kOutlineScale{0x53b9b4};
constexpr Var<float> kOutlineHalf{0x53b9bc};
constexpr Var<int32_t> kOutlineLength{0x79c118};
constexpr u32 kOutlinePoints = 0x792898, kOutlineCentre = 0x79c11c, kOutlineInverse = 0x79c114, kMapColours = 0x793098;
constexpr u32 kStateSize = 0x1a4;

/* A float of a state's, as bits, held between 1.0 and 4.0 (the integer
 * comparison of a float's bits the code makes, signed). */
void zoomHeld(HudRecord& state)
{
    const int32_t bits = int32_t(state.mapScaleBits);
    if (bits < 0x3f800000)
        state.mapScaleBits = 0x3f800000;
    else if (bits > 0x40800000)
        state.mapScaleBits = 0x40800000;
}

/* The track map's outline set up as a race starts, and its colours: the
 * views' zooms held in range, the outline's points -- one in every 128th of
 * the track's samples, scaled by 2^-16 -- centred (their bounding box's
 * middle taken away) and then divided by the farthest one's distance,
 * the first point repeated at the end, and the sixteen players' colours
 * brightened (through the HSV the load code has) into the map's colour
 * table.  */
void startMapOutline(App* app)
{
    // A colour's four words and its HSV's (the conversions 0x49c880, load's colourToHsv; 0x49ca50).
    u32 rgb[4] = {}, hsv[4] = {};
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    const auto set = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    const u32 record = carstate::targetOfCamera(app, 0u);
    u32 minY = 0x7f7fffff, minX = 0x7f7fffff, maxX = 0x800000, maxY = 0x800000, maxSquare = 0x800000;
    const u32 slot = (app->getMemory<uint8_t>(record + 0x200) & 0x20) != 0 ? 1 : 0;
    HudRecord& first = gameSettings(app).hudOf(0, slot);
    zoomHeld(first);
    if (gameSettings(app).playMode == 1)
    {
        zoomHeld(gameSettings(app).hudOf(1, slot));
        const u32 other = carstate::targetOfCamera(app, 1u);
        zoomHeld(gameSettings(app).hudOf(2, (app->getMemory<uint8_t>(other + 0x200) & 0x20) != 0 ? 1 : 0));
    }
    set(kOutlineLength.at, 0);
    for (int32_t i = 0; i < kOutlineSamples(app);)
    {
        const u32 sample = 36 * u32(i) + kOutlineBase(app);
        if (sample != 0)
        {
            const u32 n = u32(kOutlineLength(app));
            const float x = float(double(app->getMemory<int32_t>(sample)) * kOutlineScale(app));
            const float y = float(double(app->getMemory<int32_t>(sample + 8)) * kOutlineScale(app));
            app->getMemory<float>(kOutlinePoints + 8 * n) = x;
            app->getMemory<float>(kOutlinePoints + 8 * n + 4) = y;
            const double dx = double(x), dy = double(y);
            if (jumpBelow(dx, double(bitsToFloat(minX))))
                minX = bitsOfFloat(x);
            if (dx > double(bitsToFloat(maxX)))
                maxX = bitsOfFloat(x);
            if (jumpBelow(dy, double(bitsToFloat(minY))))
                minY = bitsOfFloat(y);
            if (dy > double(bitsToFloat(maxY)))
                maxY = bitsOfFloat(y);
            const double square = dx * dx + dy * dy;
            if (square > double(bitsToFloat(maxSquare)))
                maxSquare = bitsOfFloat(float(square));
        }
        i += kOutlineSamples(app) / 128;
        kOutlineLength.set(app, kOutlineLength(app) + 1);
    }
    const double centreX = -(double(bitsToFloat(maxX)) + double(bitsToFloat(minX)));
    const double centreY = -(double(bitsToFloat(maxY)) + double(bitsToFloat(minY)));
    const float half = kOutlineHalf(app);
    const int32_t count = kOutlineLength(app) + 1;
    kOutlineLength.set(app, count);
    app->getMemory<float>(kOutlineCentre) = float(centreX * double(half));
    app->getMemory<float>(kOutlineCentre + 4) = float(double(half) * centreY);
    const u32 last = kOutlinePoints + 8 * u32(count - 1);
    set(last, word(kOutlinePoints));
    set(last + 4, word(kOutlinePoints + 4));
    for (int32_t i = 0; i < count; ++i)
    {
        const u32 point = kOutlinePoints + 8 * u32(i);
        const double cx = double(app->getMemory<float>(kOutlineCentre)), cy = double(app->getMemory<float>(kOutlineCentre + 4));
        app->getMemory<float>(point) = float(cx + double(app->getMemory<float>(point)));
        app->getMemory<float>(point + 4) = float(cy + double(app->getMemory<float>(point + 4)));
    }
    const double root = frontend::simviews::squareRootOf(app, maxSquare);
    app->getMemory<float>(kOutlineInverse) = float(1.0 / root);
    for (int32_t i = 0; i < count; ++i)
    {
        const u32 point = kOutlinePoints + 8 * u32(i);
        const double scale = double(app->getMemory<float>(kOutlineInverse));
        app->getMemory<float>(point) = float(scale * double(app->getMemory<float>(point)));
        app->getMemory<float>(point + 4) = float(scale * double(app->getMemory<float>(point + 4)));
    }
    for (u32 c = 0; c < 16; ++c)
    {
        for (u32 k = 0; k < 4; ++k)
            rgb[k] = gameSettings(app).entries[c].colour[k];
        load::host::colourToHsv(rgb, hsv);
        int32_t value = int32_t(hsv[2] << 2);
        if (value > 0xff)
            value = 0xff;
        else if (value < 0x18)
            value = 0x18;
        hsv[2] = u32(value);
        load::host::hsvToColour(app, hsv, rgb);
        set(kMapColours + 4 * c, (rgb[0] << 16 | 0xff000000) | (rgb[1] << 8) | rgb[2]);
    }
    frontend::hudrecords::refreshPane(app, 0u);
    frontend::hudrecords::refreshPane(app, 1u);
    return;
}

/* ---- 0x48d110 ---- */

constexpr Var<float> kViewHalf{0x53b9c0}, kRectIn{0x53b9c4}, kRectOut{0x53b9c8}, kMapUnit{0x53b9d0};
constexpr Var<float> kMapSizeA{0x53b9cc}, kMapSizeB{0x53b9d4}, kMapSizeC{0x53b9d8}, kMapSizeD{0x53b9dc};
constexpr Var<u32> kRectsA{0x791b2c}, kRectsB{0x791b38};
constexpr u32 kPaneInts = 0x749758;                // by group (368) and shape (16): four ints
constexpr u32 kPaneFloats = 0x7925d8;              // by group (16): four floats
constexpr u32 kPaneMiddles = 0x792888;             // by group (4): middle y, then (0x8 further) middle x
constexpr u32 kPaneSizes = 0x792878;               // by group (4): the size of the smaller side, zoomed

/* The HUD's views fitted to the screen for group `group` (the first player's
 * record decides which of two shapes the panes take): their rectangles from
 * the pane table (ints, kept as floats), their middles and the size of the
 * smaller side zoomed by the view's own zoom; then the HUD's inset and band
 * drawn, up to four rectangles (the cockpit's, the mirrors', the map's) put
 * on the integers' list as chopped ints, and the sizes of the map's points
 * (the width of the HUD's reference by constants). */
void setHudViews(App* app, u32 group)
{
    const auto word = [&](u32 at) -> u32 { return app->getMemory<u32>(at); };
    const auto set = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    const auto floatAt = [&](u32 at) { return double(app->getMemory<float>(at)); };
    const auto integersAppended = [&](u32 index, u32 first, u32 second, u32 third, u32 fourth) {
        fourIntegersAppendedOf(app, index, first, second, third, fourth);
    };
    const u32 record = carstate::targetOfCamera(app, group);
    const u32 slot = (app->getMemory<uint8_t>(record + 0x200) & 0x20) != 0 ? 1 : 0;
    const u32 shape = slot != 0 ? 0x16 : 0x11;
    const u32 view = group + (gameSettings(app).playMode == 1 ? 1u : 0u);
    const u32 viewAt = view * 0x348 + slot * kStateSize;
    const u32 zoom = gameSettings(app).hudAt(viewAt).mapScaleBits;
    const u32 ints = kPaneInts + (shape << 4) + 368 * group;
    const float a = float(app->getMemory<int32_t>(ints)), b = float(app->getMemory<int32_t>(ints + 4));
    const float c = float(app->getMemory<int32_t>(ints + 8)), d = float(app->getMemory<int32_t>(ints + 0xc));
    const u32 rect = kPaneFloats + (group << 4);
    app->getMemory<float>(rect + 4) = a;
    app->getMemory<float>(rect + 0xc) = c;
    app->getMemory<float>(rect) = b;
    app->getMemory<float>(rect + 8) = d;
    const double half = double(kViewHalf(app));
    const float across = float(double(c) - double(a));
    app->getMemory<float>(kPaneMiddles + 8 + 4 * group) = float((double(a) + double(c)) * half);
    const float down = float(double(d) - double(b));
    app->getMemory<float>(kPaneMiddles + 4 * group) = float(half * (double(b) + double(d)));
    const float smaller = jumpBelow(double(d) - double(b), double(across)) ? down : across;
    app->getMemory<float>(kPaneSizes + 4 * group) = float((double(smaller) * half) * double(bitsToFloat(zoom)));
    frontend::hudrecords::refreshPane(app, group);
    render::hudInsetSet(app, group, rect);
    frontend::hudrecords::groupClearCount(app, group);
    if (group == 0 && gameSettings(app).hudAt(slot * kStateSize).rearView != 0)
    {
        const u32 inside = carstate::insideView(app, 0u) ? 1u : 0u;
        if (inside != 0)
            integersAppended(0, word(0x7497ec), word(0x7497e8), word(0x7497f4), word(0x7497f0));
    }
    const u32 kinds = viewAt;
    if (gameSettings(app).hudAt(kinds).tachometerForm == 2 || gameSettings(app).hudAt(kinds).tachometerForm == 3)
    {
        const u32 at = kRectsA(app) + 224 * group;
        const int32_t third = chopped(floatAt(at + 0x44) + double(kRectIn(app)));
        const int32_t last = chopped(floatAt(at + 0x40) + double(kRectIn(app)));
        const int32_t first = chopped(floatAt(at) + double(kRectOut(app)));
        const int32_t second = chopped(floatAt(at + 4) + double(kRectOut(app)));
        integersAppended(group, u32(second), u32(first), u32(third), u32(last));
    }
    if (gameSettings(app).hudAt(kinds).speedometerForm == 4 || gameSettings(app).hudAt(kinds).speedometerForm == 2)
    {
        const u32 at = kRectsB(app) + 256 * group;
        const int32_t third = chopped(floatAt(at + 0x44));
        const int32_t last = chopped(floatAt(at + 0x40));
        const int32_t first = chopped(floatAt(at));
        const int32_t second = chopped(floatAt(at + 4));
        integersAppended(group, u32(second), u32(first), u32(third), u32(last));
    }
    if (slot == 0 && gameSettings(app).raceType == 3)
    {
        const u32 at = 368 * group;
        integersAppended(group, word(at + 0x74985c), word(at + 0x749858), word(at + 0x749864), word(at + 0x749860));
    }
    const double screen = double(int32_t(hudReferenceWidth(app)));   // (the port's HUD scale change: was [0x7cdac8])
    const double unit = double(kMapUnit(app));
    const float one = float((screen * double(kMapSizeA(app))) * unit);
    const float two = float((screen * double(kMapSizeB(app))) * unit);
    const float three = float((screen * double(kMapSizeC(app))) * unit);
    const float four = float(unit * (screen * double(kMapSizeD(app))));
    app->getMemory<float>(0x7930e4) = one;
    app->getMemory<float>(0x7930f8) = two;
    app->getMemory<float>(0x793104) = three;
    app->getMemory<float>(0x7930ec) = four;
    app->getMemory<float>(0x7930dc) = app->getMemory<float>(0x7930e4);
    app->getMemory<float>(0x7930f0) = app->getMemory<float>(0x7930f8);
    app->getMemory<float>(0x7930f4) = app->getMemory<float>(0x793104);
    app->getMemory<float>(0x7930e8) = app->getMemory<float>(0x7930ec);
    set(0x7930e0, word(0x7930f4));
    set(0x7930d8, word(0x7930e0));
}

/* ---- 0x4844c0 ---- */

constexpr u32 kHudQuads = 0x749a38, kPictureQuads = 0x725748;
constexpr u32 kQuadQueued = 0x49bd30, kQuadUnqueued = 0x49bdc0;
constexpr Var<u32> kQuadsA{0x791acc}, kQuadsB{0x791ac8}, kQuadsC{0x791b30}, kQuadsD{0x791b24}, kQuadsE{0x791ac4}, kQuadsF{0x791ad0};
constexpr Var<u32> kQuadsG{0x791b20}, kQuadsH{0x791b48}, kQuadsI{0x791adc}, kQuadsJ{0x791ad8}, kQuadsK{0x791b38};
constexpr Var<u32> kPaneUp{0x791b1c}, kFrameFlags{0x7a3a58};
constexpr Var<uint16_t> kSizeA{0x791ae8}, kSizeB{0x791aea};
constexpr Var<float> kSplitA{0x53b5f8}, kSplitB{0x53b5fc};
constexpr Var<double> kInsetA{0x53b600}, kInsetB{0x53b608};
constexpr Var<float> kBoxHalf2{0x53b610}, kBoxFour{0x53b614}, kBoxThird{0x53b618}, kBoxThree{0x53b61c};
constexpr u32 kPaneScale = 0x724760, kPaneMids = 0x724768, kPaneBoxA = 0x724778, kPaneBoxB = 0x724758;

/* The HUD's pane of group `group` set up for a frame: its quads taken off
 * the lists (or put on them), its bands and the mirrors' and the map's panes
 * drawn when the player's record allows it, then the quads' numbers it
 * keeps spaced out (the cockpit's two sizes by 64 over each size, the rest
 * moved in by a fraction), and the pane's own box worked out from its scale. */
void setHudPane(App* app, u32 s)
{
    u32 paneSmall = 0;
    const auto set = [&](u32 at, u32 value) { app->getMemory<u32>(at) = value; };
    const auto floatAt = [&](u32 at) { return double(app->getMemory<float>(at)); };
    // A quad (four vertex numbers from `at`) on (0x49bd30) or off (0x49bdc0) the list at `list`.
    const auto quad = [&](u32 target, u32 list, u32 at) {
        if (target == kQuadQueued)
            text::quadQueued(app, list, at, at + 1, at + 2, at + 3);
        else
            text::quadUnqueued(app, list, at, at + 1, at + 2, at + 3);
    };
    const u32 view = (gameSettings(app).playMode == 1 ? 1u : 0u) + s;
    const u32 record = carstate::targetOfCamera(app, s);
    const u32 slot = (app->getMemory<uint8_t>(record + 0x200) & 0x20) != 0 ? 1 : 0;
    if (view != 0 && gameSettings(app).playMode != 1)
        return;
    const u32 viewAt = view * 0x348 + slot * kStateSize;
    quad(kQuadUnqueued, kHudQuads, kQuadsA(app) + 4 * s);
    frontend::renderhud::unqueueEightQuads(app, (s << 5) + kQuadsB(app));
    const u32 shown = gameSettings(app).hudAt(viewAt).shown;
    const bool drawn = shown != 0 && (kPaneUp(app) != 0 || gameSettings(app).replayMode != 2);
    if (drawn)
    {
        render::hudPicturePlaced(app, s);
        render::hudDialPlaced(app, s);
        render::hudBandBuilt(app, s);
        const u32 tachometer = gameSettings(app).hudAt(viewAt).tachometerForm;
        const bool flagged = (app->getMemory<uint8_t>(record + 0x200) & 4) != 0;
        if ((tachometer == 2 || tachometer == 3) && flagged)
        {
            frontend::renderhud::queueEightQuads(app, (s << 5) + kQuadsC(app));
            quad(kQuadQueued, kHudQuads, kQuadsD(app) + 7 * s);
        }
        else
        {
            frontend::renderhud::unqueueEightQuads(app, (s << 5) + kQuadsC(app));
            quad(kQuadUnqueued, kHudQuads, kQuadsD(app) + 7 * s);
        }
        const u32 speedometer = gameSettings(app).hudAt(viewAt).speedometerForm;
        u32 pair;
        if ((speedometer == 4 || speedometer == 2) && flagged)
        {
            frontend::renderhud::queueEightQuads(app, (s << 5) + kQuadsE(app));
            pair = kQuadsF(app) + 8 * s;
            quad(kQuadQueued, kHudQuads, pair);
            quad(kQuadQueued, kHudQuads, pair + 4);
            frontend::hudlayout::placeDialArt(app, view, slot, (s << 8) + kQuadsK(app));
        }
        else
        {
            frontend::renderhud::unqueueEightQuads(app, (s << 5) + kQuadsE(app));
            pair = kQuadsF(app) + 8 * s;
            quad(kQuadUnqueued, kHudQuads, pair);
            quad(kQuadUnqueued, kHudQuads, pair + 4);
        }
        paneSmall = frontend::hudlayout::mapPaneIsSmall(app, s);
        if (paneSmall != 0)
        {
            if ((kFrameFlags(app) & 2) == 0)
            {
                quad(kQuadQueued, kPictureQuads, 4 * s + kQuadsG(app));
            }
            frontend::renderhud::queueEightQuads(app, (s << 5) + kQuadsH(app));
        }
        else
        {
            frontend::renderhud::unqueueEightQuads(app, (s << 5) + kQuadsH(app));
            quad(kQuadUnqueued, kPictureQuads, 4 * s + kQuadsG(app));
        }
        if (gameSettings(app).hudAt(viewAt).opponentList != 0 && (kLabelCount(app) > 1 || slot != 0))
        {
            if ((kFrameFlags(app) & 2) == 0)
            {
                quad(kQuadQueued, kPictureQuads, kQuadsI(app) + 4 * s);
                frontend::renderhud::queueEightQuads(app, (s << 5) + kQuadsJ(app));
            }
        }
        else
        {
            frontend::renderhud::unqueueEightQuads(app, (s << 5) + kQuadsJ(app));
            if ((kFrameFlags(app) & 2) == 0)
            {
                quad(kQuadUnqueued, kPictureQuads, kQuadsI(app) + 4 * s);
            }
        }
    }
    else
    {
        const u32 shifted = s << 5;
        frontend::renderhud::unqueueEightQuads(app, kQuadsC(app) + shifted);
        quad(kQuadUnqueued, kHudQuads, kQuadsD(app) + 7 * s);
        frontend::renderhud::unqueueEightQuads(app, kQuadsE(app) + shifted);
        const u32 pair = kQuadsF(app) + 8 * s;
        quad(kQuadUnqueued, kHudQuads, pair);
        quad(kQuadUnqueued, kHudQuads, pair + 4);
        frontend::renderhud::unqueueEightQuads(app, kQuadsH(app) + shifted);
        const u32 own = 4 * s;
        quad(kQuadUnqueued, kPictureQuads, kQuadsG(app) + own);
        frontend::renderhud::unqueueEightQuads(app, kQuadsJ(app) + shifted);
        if ((kFrameFlags(app) & 2) == 0)
            quad(kQuadUnqueued, kPictureQuads, kQuadsI(app) + own);
        frontend::hudlayout::unqueueViewQuads(app, s);
    }
    // The pane's quads spaced out by the kind of view.
    const u32 kind = gameSettings(app).hudAt(viewAt).tachometerForm;
    if (kind != 0)
    {
        const u32 at = kRectsA(app) + 224 * s;
        const double scale = floatAt(kPaneScale + 4 * s);
        if (kind == 3)
        {
            const double first = double(kSizeA(app)), second = double(kSizeB(app));
            const float a = float(1.0 / (first * double(kSplitA(app))));
            const float b = float(double(kSplitB(app)) / first - double(a));
            app->getMemory<float>(at + 0x78) = a;
            app->getMemory<float>(at + 0x58) = b;
            app->getMemory<float>(at + 0x18) = a;
            const float c = float(1.0 / (double(kSplitA(app)) * second));
            set(at + 0x3c, bitsOfFloat(c));
            app->getMemory<float>(at + 0x38) = b;
            const float d = float(double(kSplitB(app)) / second - double(c));
            app->getMemory<float>(at + 0x7c) = d;
            set(at + 0x1c, bitsOfFloat(c));
            app->getMemory<float>(at + 0x5c) = d;
            const double shift = s != 0 ? kInsetA(app) : kInsetB(app);
            for (const u32 field : {0x18u, 0x38u, 0x58u, 0x78u})
                app->getMemory<float>(at + field) = float(floatAt(at + field) + shift);
            app->getMemory<float>(kPaneMids + 8 * s) = float((floatAt(at) + floatAt(at + 0x40)) * double(kBoxHalf2(app)));
            app->getMemory<float>(kPaneBoxA + 4 * s) = float(scale * double(kBoxFour(app)));
            app->getMemory<float>(kPaneBoxB + 4 * s) = float(scale * double(kBoxThird(app)));
            app->getMemory<float>(kPaneMids + 4 + 8 * s) = float(double(kBoxHalf2(app)) * (floatAt(at + 4) + floatAt(at + 0x44)));
        }
        else
        {
            const double three = scale * double(kBoxThree(app));
            app->getMemory<float>(kPaneBoxA + 4 * s) = float(three * double(kBoxFour(app)));
            app->getMemory<float>(kPaneBoxB + 4 * s) = float(three * double(kBoxThird(app)));
        }
    }
    hudViewsOf(app, s);
    render::hudPanelPlaced(app, s);
    if (slot == 0)
    {
        frontend::renderhud::prepareStandings(app, record);
    }
    render::hudTablePlaced(app, s);
}

/* ---- 0x484c10 ---- */

/* An integer halved as the code's sar, sub, sar does it: toward 0. */
int32_t halved(u32 value)
{
    return int32_t(value - u32(int32_t(value) >> 31)) >> 1;
}

constexpr u32 kTitleVertices = 0x724258;            // the standings' titles' boxes: 40 vertices of 32 bytes, x, y first
constexpr Var<float> kPictureToIndicator{0x53b630}; // the picture's width to the indicator's size
constexpr Var<u32> kHudTextScale{0x791b50};
constexpr Var<float> kTitleRoomScale{0x53b634};
constexpr Var<float> kTitleGapA{0x53b638}, kTitleGapB{0x53b63c}, kTitleGapC{0x53b640};

/* The HUD's layout started as a race starts: the 23 rectangles of each of the
 * two views placed for the screen's size, the HUD's scales set, element 9's
 * frame fitted, each view's dial, markers' frame and picture placed, the
 * replay bar and the grids laid; the indicator's size (the picture's width
 * times a constant) kept; each view's map views and panel, table, panel quad
 * and empty form placed.  Then the wider of the standings' two titles measured
 * at the HUD's text size, and the 40 vertices of the titles' boxes laid out
 * from it, the screen's size and a character's height: the second 20 the
 * first ones' corners, half the screen's height lower -- floats copied from
 * vertex to vertex through the x87 (a float's load and store). */
void startHudTables(App* app)
{
    const auto f = [&](u32 at) { return double(load<float>(app, at)); };
    const auto setFloat = [&](u32 at, double value) { store<float>(app, at, float(value)); };
    const auto copy = [&](u32 to, u32 from) { setFloat(to, f(from)); };
    const auto x = [](u32 vertex) { return kTitleVertices + 0x20 * vertex; };
    const auto y = [](u32 vertex) { return kTitleVertices + 0x20 * vertex + 4; };
    const u32 width = u32(kScreenWidth(app)), height = u32(kScreenHeight(app));
    for (u32 view = 0; view < 2; ++view)
        for (u32 element = 0; element < 23; ++element)
            render::hudRectPlaced(app, view, element, width, height);
    screenScalesOf(app);
    frontend::renderhud::fitFrameToScreen(app);
    for (u32 view = 0; view < 2; ++view)
        render::hudDialPlaced(app, view);
    for (u32 view = 0; view < 2; ++view)
        frontend::hudlayout::layMarkersFrame(app, view, width);
    frontend::hudlayout::layReplayBar(app, u32(0));
    frontend::hudlayout::layGrid(app, u32(0));
    frontend::hudlayout::layGrid(app, u32(1));
    for (u32 view = 0; view < 2; ++view)
        render::hudPicturePlaced(app, view);
    const u32 picture = kIndicators(app);
    kIndicatorSize.set(app, float((f(picture + 0x40) - f(picture)) * double(kPictureToIndicator(app))));
    for (u32 view = 0; view < 2; ++view)
    {
        hudViewsOf(app, view);
        render::hudPanelPlaced(app, view);
    }
    // port: which edge each table keeps to, told before the tables are placed.  The code placed them by the last race's,
    // and in the first race by none, which did no harm while a table's box stayed whole.  hudTablePanel cuts the box
    // down to the panel: the first race's opponents' times stood far above their place.
    for (u32 view = 0; view < 2; ++view)
        frontend::hudlayout::setAlignments(app, view);
    for (u32 view = 0; view < 2; ++view)
        render::hudTablePlaced(app, view);
    for (u32 view = 0; view < 2; ++view)
        frontend::hudlayout::layPanel(app, view);
    for (u32 view = 0; view < 2; ++view)
        frontend::hudlayout::layNothing(app, view);
    // The two titles measured (the scale before dropped): the wider of them, at the HUD's text size.  The extra word is
    // handed to the language's text only past its lines, which these are not.
    text::textScaleSet(app, kHudTextScale(app));
    const auto titleWidth = [&](u32 line) -> double {
        u32 title;
        languageLineAt(app, line, 0, title);
        return widthAt(app, title).value;
    };
    const double first = titleWidth(0x1a7);
    const float firstWidth = float(first);
    const double second = titleWidth(0x1a6);
    const double wider = titleWidth(second >= double(firstWidth) ? 0x1a6u : 0x1a7u);
    const float widest = float(wider);
    const int32_t titleRoom = stored(std::trunc(double(widest) * double(kTitleRoomScale(app))));
    u32 character;
    characterHeightAt(app, 0x21, character);
    // The integers of the layout, wrapping as the code's do.
    const u32 row = character + character;
    const int32_t halfWidth = halved(width);
    const double rowAsDouble = double(int32_t(row));
    const float rowFloat = float(rowAsDouble);
    const int32_t gap = stored(std::trunc(((rowAsDouble * double(kTitleGapA(app))) * double(kTitleGapB(app))) *
                                              double(kTitleGapC(app))));
    const u32 left = u32(halfWidth) - u32(titleRoom);
    const u32 leftOfGap = left - u32(gap);
    const u32 twoRows = row + row;
    const u32 right = u32(titleRoom) + u32(halfWidth);
    const u32 rightOfGap = right + u32(gap);
    const int32_t halfGap = halved(u32(gap));
    const u32 leftOfHalfGap = u32(halfGap) + left;
    const int32_t halfRow = halved(row);
    const u32 rowLessHalf = row - u32(halfRow);
    const u32 halfRowAndTwo = u32(halfRow) + twoRows;
    const u32 rightOfHalfGap = right - u32(halfGap);
    const int32_t halfHeight = halved(height);
    const auto asFloat = [](u32 value) { return double(int32_t(value)); };  // fild
    // The first 16 vertices.
    store<float>(app, y(1), rowFloat);
    store<float>(app, y(0), rowFloat);
    store<float>(app, y(5), rowFloat);
    store<float>(app, y(4), rowFloat);
    store<float>(app, y(9), rowFloat);
    store<float>(app, y(8), rowFloat);
    for (const u32 vertex : {2u, 1u, 7u})
        setFloat(x(vertex), asFloat(left));
    setFloat(x(3), asFloat(leftOfGap));
    setFloat(x(4), asFloat(left));
    for (const u32 vertex : {0u, 15u, 12u})
        copy(x(vertex), x(3));
    for (const u32 vertex : {3u, 2u, 7u, 6u, 11u})
        setFloat(y(vertex), asFloat(twoRows));
    setFloat(x(6), asFloat(right));
    setFloat(y(10), asFloat(twoRows));
    for (const u32 vertex : {5u, 11u, 8u})
        copy(x(vertex), x(6));
    setFloat(x(10), asFloat(rightOfGap));
    setFloat(x(9), asFloat(rightOfGap));
    setFloat(x(14), asFloat(leftOfHalfGap));
    setFloat(x(13), asFloat(leftOfHalfGap));
    setFloat(y(13), asFloat(rowLessHalf));
    copy(y(12), y(13));
    setFloat(y(15), asFloat(halfRowAndTwo));
    copy(y(14), y(15));
    setFloat(x(19), asFloat(rightOfHalfGap));
    setFloat(x(16), asFloat(rightOfHalfGap));
    // The rest: corners of those, half the screen's height lower, in the code's order.
    copy(x(18), x(10));
    copy(x(17), x(10));
    copy(y(17), y(13));
    copy(y(16), y(13));
    copy(y(19), y(15));
    copy(y(18), y(15));
    copy(x(23), x(0));
    copy(x(20), x(0));
    copy(x(22), x(1));
    copy(x(21), x(1));
    const double half = double(float(asFloat(u32(halfHeight))));
    copy(x(27), x(4));
    copy(x(24), x(4));
    copy(x(26), x(5));
    copy(x(25), x(5));
    copy(x(31), x(8));
    copy(x(28), x(8));
    copy(x(30), x(9));
    copy(x(29), x(9));
    copy(x(35), x(12));
    copy(x(32), x(12));
    copy(x(34), x(13));
    copy(x(33), x(13));
    store<u32>(app, x(39), load<u32>(app, x(16)));
    store<u32>(app, x(36), load<u32>(app, x(39)));
    setFloat(y(21), double(rowFloat) + half);
    setFloat(y(23), f(y(2)) + half);
    copy(x(38), x(17));
    copy(x(37), x(17));
    constexpr u32 lowered[][2] = {{27, 6}, {31, 10}, {33, 12}, {35, 14}, {37, 16}, {39, 18}};  // to, from
    for (const auto& pair : lowered)
        setFloat(y(pair[0]), f(y(pair[1])) + half);
    constexpr u32 copied[][2] = {{20, 21}, {22, 23}, {25, 21}, {26, 27}, {30, 31}, {32, 33},
                                 {34, 35}, {36, 37}, {38, 39}, {24, 25}, {29, 25}, {28, 25}};
    for (const auto& pair : copied)
        copy(y(pair[0]), y(pair[1]));
    return;
}

/* ---- 0x486340 ---- */

/* A place among words the caller holds (its own, or the arena's through getMemory): `bytes` past `words`, as the
 * code's addresses go -- each a dword's. */
struct At
{
    u32* words;
    u32 bytes;
    At operator+(u32 more) const { return {words, bytes + more}; }
    u32& word() const { return words[bytes / 4]; }
};

/* The quad `quad` (left, top, right, bottom: four floats) with its texture's
 * rectangle `tex` (u, v at the left top and the right bottom) cut by the
 * rectangle `rect`: 0 when they do not overlap (nothing written), else 1 and
 * the pieces of the quad outside the rectangle -- how many to `countAt`
 * (0 to 4), their quads to `outQuads` and their textures' rectangles to
 * `outTex` (16 bytes each).  Which sides of the quad the rectangle cuts (the
 * overlap's side inside the quad's: left 8, right 4, top 2, bottom 1) picks
 * the pieces; a texture's u or v at a cut is the quad's own interpolated,
 * worked out one of the code's two ways (the difference times the distance
 * over the side, or the distance times the slope worked out first).  Floats
 * the code moves as integers are copied as bits, the ones it moves through the
 * x87 as a float's load and store.  Its only caller (0x487620) hands it
 * places that do not overlap: the quad and its texture are read once.  The
 * places are words the caller holds. */
int32_t segmentsMetCore(At quad, At tex, At rect, At countAt, At outQuads, At outTex)
{
    const auto f = [&](At at) { return double(bitsToFloat(at.word())); };
    const auto bits = [&](At at) { return at.word(); };
    const auto setFloat = [&](At at, double value) { at.word() = bitsOfFloat(float(value)); };
    const auto put = [&](At at, u32 value) { at.word() = value; };
    const auto copy = [&](At to, At from) { put(to, bits(from)); };
    const auto fb = [](u32 value) { return double(bitsToFloat(value)); };
    // The overlap: on each side the inner of the two (a NaN takes the quad's right and bottom, the rectangle's
    // left and top).
    const u32 left = f(quad) > f(rect) ? bits(quad) : bits(rect);
    const u32 right = f(quad + 8) >= f(rect + 8) ? bits(rect + 8) : bits(quad + 8);
    const u32 top = f(quad + 4) > f(rect + 4) ? bits(quad + 4) : bits(rect + 4);
    const u32 bottom = f(quad + 0xc) >= f(rect + 0xc) ? bits(rect + 0xc) : bits(quad + 0xc);
    // A side is cut where the overlap's differs from the quad's (fcomp, je: not when unordered).
    const auto differs = [&](u32 value, At at) { return fb(value) < f(at) || fb(value) > f(at); };
    const u32 cut = (differs(left, quad) ? 8u : 0u) | (differs(right, quad + 8) ? 4u : 0u) |
                    (differs(top, quad + 4) ? 2u : 0u) | (differs(bottom, quad + 0xc) ? 1u : 0u);
    if (fb(left) >= fb(right))
        return 0;
    if (fb(top) >= fb(bottom))
        return 0;
    const double x0 = f(quad), y0 = f(quad + 4), x1 = f(quad + 8), y1 = f(quad + 0xc);
    const double u0 = f(tex), v0 = f(tex + 4), u1 = f(tex + 8), v1 = f(tex + 0xc);
    const double l = fb(left), r = fb(right), t = fb(top), b = fb(bottom);
    // u at x and v at y: the difference times the distance, over the side.
    const auto alongX = [&](double x) { return ((u1 - u0) * (x - x0)) / (x1 - x0) + u0; };
    const auto alongY = [&](double y) { return ((v1 - v0) * (y - y0)) / (y1 - y0) + v0; };
    const At q = outQuads, o = outTex;
    switch (cut)
    {
    case 0:
        put(countAt, 0);
        break;
    case 1:  // bottom
        put(countAt, 1);
        setFloat(q, x0);
        copy(q + 8, quad + 8);
        put(q + 4, bottom);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 8, tex + 8);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 4, alongY(b));
        break;
    case 2:  // top
        put(countAt, 1);
        setFloat(q, x0);
        copy(q + 8, quad + 8);
        put(q + 0xc, top);
        setFloat(q + 4, y0);
        copy(o, tex);
        copy(o + 8, tex + 8);
        copy(o + 4, tex + 4);
        setFloat(o + 0xc, alongY(t));
        break;
    case 3:  // top and bottom
    {
        put(countAt, 2);
        const double slopeV = (v1 - v0) / (y1 - y0);
        setFloat(q, x0);
        copy(q + 8, quad + 8);
        put(q + 0xc, top);
        setFloat(q + 4, y0);
        setFloat(q + 0x10, x0);
        copy(q + 0x18, quad + 8);
        put(q + 0x14, bottom);
        setFloat(q + 0x1c, y1);
        copy(o, tex);
        copy(o + 8, tex + 8);
        copy(o + 4, tex + 4);
        setFloat(o + 0xc, (t - y0) * slopeV + v0);
        copy(o + 0x10, tex);
        copy(o + 0x18, tex + 8);
        copy(o + 0x1c, tex + 0xc);
        setFloat(o + 0x14, (b - y0) * slopeV + v0);
        break;
    }
    case 4:  // right
        put(countAt, 1);
        setFloat(q + 8, x1);
        copy(q + 4, quad + 4);
        put(q, right);
        setFloat(q + 0xc, y1);
        copy(o + 8, tex + 8);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o, alongX(r));
        break;
    case 5:  // right and bottom
        put(countAt, 2);
        setFloat(q, x0);
        put(q + 8, right);
        put(q + 4, bottom);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, alongX(r));
        setFloat(o + 4, alongY(b));
        copy(q + 0x18, quad + 8);
        copy(q + 0x14, quad + 4);
        put(q + 0x10, right);
        setFloat(q + 0x1c, y1);
        copy(o + 0x18, tex + 8);
        copy(o + 0x14, tex + 4);
        copy(o + 0x1c, tex + 0xc);
        setFloat(o + 0x10, f(o + 8));
        break;
    case 6:  // right and top
        put(countAt, 2);
        setFloat(q, x0);
        put(q + 8, right);
        put(q + 0xc, top);
        setFloat(q + 4, y0);
        copy(o, tex);
        copy(o + 4, tex + 4);
        setFloat(o + 8, alongX(r));
        setFloat(o + 0xc, alongY(t));
        copy(q + 0x18, quad + 8);
        copy(q + 0x14, quad + 4);
        put(q + 0x10, right);
        setFloat(q + 0x1c, y1);
        copy(o + 0x18, tex + 8);
        copy(o + 0x14, tex + 4);
        copy(o + 0x1c, tex + 0xc);
        setFloat(o + 0x10, f(o + 8));
        break;
    case 7:  // right, top and bottom
    {
        put(countAt, 3);
        setFloat(q, x0);
        put(q + 8, right);
        put(q + 0xc, top);
        setFloat(q + 4, y0);
        copy(o, tex);
        copy(o + 4, tex + 4);
        const double slopeV = (v1 - v0) / (y1 - y0);
        setFloat(o + 8, alongX(r));
        setFloat(o + 0xc, (t - y0) * slopeV + v0);
        copy(q + 0x10, quad);
        put(q + 0x18, right);
        put(q + 0x14, bottom);
        setFloat(q + 0x1c, y1);
        copy(o + 0x10, tex);
        copy(o + 0x1c, tex + 0xc);
        setFloat(o + 0x18, alongX(r));
        setFloat(o + 0x14, (b - y0) * slopeV + v0);
        copy(q + 0x28, quad + 8);
        copy(q + 0x24, quad + 4);
        put(q + 0x20, right);
        setFloat(q + 0x2c, y1);
        copy(o + 0x28, tex + 8);
        copy(o + 0x24, tex + 4);
        copy(o + 0x2c, tex + 0xc);
        setFloat(o + 0x20, f(o + 8));
        break;
    }
    case 8:  // left
        put(countAt, 1);
        setFloat(q, x0);
        copy(q + 4, quad + 4);
        put(q + 8, left);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, alongX(l));
        break;
    case 9:  // left and bottom
        put(countAt, 2);
        setFloat(q, x0);
        copy(q + 4, quad + 4);
        put(q + 8, left);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, alongX(l));
        put(q + 0x10, left);
        put(q + 0x14, bottom);
        copy(q + 0x18, quad + 8);
        copy(q + 0x1c, quad + 0xc);
        copy(o + 0x10, o + 8);
        setFloat(o + 0x14, alongY(b));
        copy(o + 0x18, tex + 8);
        copy(o + 0x1c, tex + 0xc);
        break;
    case 10:  // left and top
        put(countAt, 2);
        setFloat(q, x0);
        copy(q + 4, quad + 4);
        put(q + 8, left);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, alongX(l));
        put(q + 0x10, left);
        setFloat(q + 0x14, y0);
        put(q + 0x1c, top);
        setFloat(q + 0x18, x1);
        copy(o + 0x10, o + 8);
        copy(o + 0x14, tex + 4);
        copy(o + 0x18, tex + 8);
        setFloat(o + 0x1c, alongY(t));
        break;
    case 11:  // left, top and bottom
    {
        put(countAt, 3);
        const double slopeV = (v1 - v0) / (y1 - y0);
        setFloat(q, x0);
        copy(q + 4, quad + 4);
        put(q + 8, left);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, alongX(l));
        put(q + 0x10, left);
        setFloat(q + 0x14, y0);
        put(q + 0x1c, top);
        setFloat(q + 0x18, x1);
        copy(o + 0x10, o + 8);
        copy(o + 0x14, tex + 4);
        copy(o + 0x18, tex + 8);
        setFloat(o + 0x1c, (t - y0) * slopeV + v0);
        put(q + 0x20, left);
        put(q + 0x24, bottom);
        copy(q + 0x28, quad + 8);
        copy(q + 0x2c, quad + 0xc);
        copy(o + 0x20, o + 8);
        setFloat(o + 0x24, (b - y0) * slopeV + v0);
        copy(o + 0x28, tex + 8);
        copy(o + 0x2c, tex + 0xc);
        break;
    }
    case 12:  // left and right
    {
        put(countAt, 2);
        const double slopeU = (u1 - u0) / (x1 - x0);
        setFloat(q, x0);
        copy(q + 4, quad + 4);
        put(q + 8, left);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, (l - x0) * slopeU + u0);
        copy(q + 0x18, quad + 8);
        copy(q + 0x14, quad + 4);
        put(q + 0x10, right);
        setFloat(q + 0x1c, y1);
        copy(o + 0x18, tex + 8);
        copy(o + 0x14, tex + 4);
        copy(o + 0x1c, tex + 0xc);
        setFloat(o + 0x10, (r - x0) * slopeU + u0);
        break;
    }
    case 13:  // left, right and bottom
    {
        put(countAt, 3);
        const double slopeU = (u1 - u0) / (x1 - x0);
        setFloat(q, x0);
        copy(q + 4, quad + 4);
        put(q + 8, left);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, (l - x0) * slopeU + u0);
        put(q + 0x10, left);
        put(q + 0x14, bottom);
        copy(q + 0x18, quad + 8);
        copy(q + 0x1c, quad + 0xc);
        copy(o + 0x10, o + 8);
        setFloat(o + 0x14, alongY(b));
        copy(o + 0x18, tex + 8);
        copy(o + 0x1c, tex + 0xc);
        copy(q + 0x28, quad + 8);
        copy(q + 0x24, quad + 4);
        put(q + 0x20, right);
        setFloat(q + 0x2c, y1);
        copy(o + 0x28, tex + 8);
        copy(o + 0x24, tex + 4);
        copy(o + 0x2c, tex + 0xc);
        setFloat(o + 0x20, (r - x0) * slopeU + u0);
        break;
    }
    case 14:  // left, right and top
    {
        put(countAt, 3);
        const double slopeU = (u1 - u0) / (x1 - x0);
        setFloat(q, x0);
        copy(q + 4, quad + 4);
        put(q + 8, left);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, (l - x0) * slopeU + u0);
        put(q + 0x10, left);
        setFloat(q + 0x14, y0);
        put(q + 0x1c, top);
        setFloat(q + 0x18, x1);
        setFloat(o + 0x10, alongX(l));
        copy(o + 0x14, tex + 4);
        copy(o + 0x18, tex + 8);
        setFloat(o + 0x1c, alongY(t));
        copy(q + 0x28, quad + 8);
        copy(q + 0x24, quad + 4);
        put(q + 0x20, right);
        setFloat(q + 0x2c, y1);
        copy(o + 0x28, tex + 8);
        copy(o + 0x24, tex + 4);
        copy(o + 0x2c, tex + 0xc);
        setFloat(o + 0x20, (r - x0) * slopeU + u0);
        break;
    }
    default:  // 15: all four
    {
        put(countAt, 4);
        const double slopeU = (u1 - u0) / (x1 - x0);
        const double slopeV = (v1 - v0) / (y1 - y0);
        setFloat(q, x0);
        copy(q + 4, quad + 4);
        put(q + 8, left);
        setFloat(q + 0xc, y1);
        copy(o, tex);
        copy(o + 4, tex + 4);
        copy(o + 0xc, tex + 0xc);
        setFloat(o + 8, (l - x0) * slopeU + u0);
        put(q + 0x10, left);
        setFloat(q + 0x14, y0);
        put(q + 0x1c, top);
        setFloat(q + 0x18, x1);
        copy(o + 0x10, o + 8);
        copy(o + 0x14, tex + 4);
        copy(o + 0x18, tex + 8);
        setFloat(o + 0x1c, (t - y0) * slopeV + v0);
        put(q + 0x20, left);
        put(q + 0x24, bottom);
        copy(q + 0x28, quad + 8);
        copy(q + 0x2c, quad + 0xc);
        copy(o + 0x20, o + 8);
        setFloat(o + 0x24, (b - y0) * slopeV + v0);
        copy(o + 0x28, tex + 8);
        copy(o + 0x2c, tex + 0xc);
        copy(q + 0x38, quad + 8);
        copy(q + 0x34, quad + 4);
        put(q + 0x30, right);
        setFloat(q + 0x3c, y1);
        copy(o + 0x38, tex + 8);
        copy(o + 0x34, tex + 4);
        copy(o + 0x3c, tex + 0xc);
        setFloat(o + 0x30, (r - x0) * slopeU + u0);
        break;
    }
    }
    return 1;
}

/* ---- 0x487620 ---- */

constexpr Var<float> kClipMargin{0x53b698};         // the group's rectangle's right and bottom this much further

/* Group `group`'s quad -- the stack's ten words: left, top, right, bottom, the
 * texture's u, v at the left top and at the right bottom, the colour, the
 * surface -- clipped to the group's rectangle (its right and bottom a margin
 * further), the texture's corners moved with the sides: true when nothing is
 * left of it, else drawn (0x486df0) and false.  Mode 2 cuts the clipped quad by
 * each of the group's rectangles in turn (0x486340) into the pieces outside
 * them -- a piece wholly cut away goes, the rest stand in for it -- and draws
 * those.  The pieces and the cuts' results are words laid out as the code's
 * frame has them. */
bool gaugeQuad(App* app, u32 group, u32 mode, const arena::Words& words)
{
    const auto f = [&](u32 at) { return double(load<float>(app, at)); };
    const auto fb = [](u32 value) { return double(bitsToFloat(value)); };
    const auto arg = [&](int i) { return words.word[i]; };
    bool nothingLeft = true;   // until a piece is drawn
    // The quad's sides clipped, as bits: a NaN takes the rectangle's left and top, the quad's right and bottom.
    const u32 rect = kGroupRects(app, int32_t(group));
    const u32 left = fb(arg(0)) > f(rect) ? arg(0) : load<u32>(app, rect);
    const float rightEdge = float(f(rect + 8) + double(kClipMargin(app)));
    const u32 right = fb(arg(2)) >= double(rightEdge) ? bitsOfFloat(rightEdge) : arg(2);
    const u32 top = fb(arg(1)) > f(rect + 4) ? arg(1) : load<u32>(app, rect + 4);
    const float bottomEdge = float(f(rect + 0xc) + double(kClipMargin(app)));
    const u32 bottom = fb(arg(3)) >= double(bottomEdge) ? bitsOfFloat(bottomEdge) : arg(3);
    if (fb(left) > fb(right) || fb(top) > fb(bottom))
        return nothingLeft;
    // The texture's corners moved as far as the sides were, in proportion.
    const double x0 = fb(arg(0)), y0 = fb(arg(1)), x1 = fb(arg(2)), y1 = fb(arg(3));
    const double u0 = fb(arg(4)), v0 = fb(arg(5)), u1 = fb(arg(6)), v1 = fb(arg(7));
    const double l = fb(left), t = fb(top), r = fb(right), b = fb(bottom);
    const double acrossU = u1 - u0;
    const double overWidth = 1.0 / (x1 - x0);
    const float acrossV = float(v1 - v0);
    const double overHeight = 1.0 / (y1 - y0);
    const float leftU = float(((l - x0) * acrossU) * overWidth + u0);
    const float rightU = float(overWidth * (acrossU * (r - x1)) + u1);
    const float topV = float(((t - y0) * double(acrossV)) * overHeight + v0);
    const float bottomV = float(overHeight * ((b - y1) * double(acrossV)) + v1);
    const u32 texture[4] = {bitsOfFloat(leftU), bitsOfFloat(topV), bitsOfFloat(rightU), bitsOfFloat(bottomV)};
    const auto drawn = [&](u32 l0, u32 t0, u32 r0, u32 b0, const u32 (&uv)[4]) {
        return floatsQuadOf(app,
                                                     arena::Words{l0, t0, r0, b0, uv[0], uv[1], uv[2], uv[3], arg(8),
                                                                  arg(9)});
    };
    if (mode != 2)
    {
        drawn(left, top, right, bottom, texture);
        return false;
    }
    // The pieces (quads, then their textures' rectangles: 16 bytes each), and what a cut leaves: up to four
    // textures' rectangles and quads, and its count -- words as the code's frame has them from its ebp - 0x25a
    // (fifteen pieces of each), so that a piece past the fifteenth lands where the code's would.
    u32 cells[0xa1] = {};
    constexpr u32 kPieces = 0, kPiecesTexture = 0x3c, kCutTexture = 0x78, kCutQuads = 0x88, kCutCount = 0xa0;
    const auto copyPiece = [&](int32_t to, u32 quadFrom, u32 textureFrom) {
        for (u32 k = 0; k < 4; ++k)
            cells[kPieces + 4 * u32(to) + k] = cells[quadFrom + k];
        for (u32 k = 0; k < 4; ++k)
            cells[kPiecesTexture + 4 * u32(to) + k] = cells[textureFrom + k];
    };
    const auto cell = [&](u32 index) { return At{cells, 4 * index}; };
    const u32 clipped[4] = {left, top, right, bottom};
    for (u32 k = 0; k < 4; ++k)
        cells[kPieces + k] = clipped[k];
    int32_t count = 1;
    for (u32 k = 0; k < 4; ++k)
        cells[kPiecesTexture + k] = texture[k];
    for (int32_t i = 0; i < count; ++i)
    {
        for (int32_t j = 0; j < int32_t(kRecordCounts(app, int32_t(group))); ++j)
        {
            // 0x486340, as C++: the rectangle the group's record.
            const int32_t met =
                segmentsMetCore(cell(kPieces + 4 * u32(i)), cell(kPiecesTexture + 4 * u32(i)),
                                At{&app->getMemory<u32>(kRecords + group * 80 + 16 * u32(j)), 0}, cell(kCutCount),
                                cell(kCutQuads), cell(kCutTexture));
            const u32 cuts = cells[kCutCount];
            if (met == 0 || cuts > 4)
                continue;
            if (cuts == 0)
            {
                // Wholly cut away: the last piece takes its place, and is cut from the first rectangle.
                --count;
                if (i >= count)
                    break;
                copyPiece(i, kPieces + 4 * u32(count), kPiecesTexture + 4 * u32(count));
                j = -1;
                continue;
            }
            for (u32 extra = cuts - 1; extra >= 1; --extra)
            {
                copyPiece(count, kCutQuads + 4 * extra, kCutTexture + 4 * extra);
                ++count;
            }
            copyPiece(i, kCutQuads, kCutTexture);
        }
    }
    for (int32_t k = 0; k < count; ++k)
    {
        const u32 quad = kPieces + 4 * u32(k), uv = kPiecesTexture + 4 * u32(k);
        const u32 piece[4] = {cells[uv], cells[uv + 1], cells[uv + 2], cells[uv + 3]};
        drawn(cells[quad], cells[quad + 1], cells[quad + 2], cells[quad + 3], piece);
        nothingLeft = false;
    }
    return nothingLeft;
}

/* ---- 0x487a30 ---- */

// The sides a clip's point lands on (0x485c30's flags): the rectangle's top, bottom, left and right.
constexpr uint8_t kCutTop = 1, kCutBottom = 2, kCutLeft = 4, kCutRight = 8;

/* The triangle `points` (three corners, x and y floats: six words) drawn as far as it
 * lies in the rectangle `rect` (top, left, bottom, right), in `colour` on
 * `surface`: wholly inside, as it is (0x4870c0); else its corners reordered
 * (the outside ones moved back; the flags of which were inside are not looked
 * at again), its three sides clipped to the rectangle (0x485f20) and what is
 * left drawn as a quad (0x486f70) and a triangle, or the rectangle itself
 * when the triangle covers it -- the rectangle's corner between two cut sides
 * filling in.  The corner is a pair of words that start at 0: two cut
 * sides that do not meet at a corner leave it unwritten, and the code reads
 * what the stack held there. */
void boxQuads(App* app, u32* points, const u32* rect, u32 colour, u32 surface)
{
    u32 cornerY = 0, cornerX = 0;
    const auto f = [&](u32 bits) { return double(bitsToFloat(bits)); };
    const auto inside = [&](const u32* point) {
        return f(point[0]) >= f(rect[1]) && !(f(point[0]) > f(rect[3])) && f(point[1]) >= f(rect[0]) &&
               !(f(point[1]) > f(rect[2]));
    };
    const bool in0 = inside(points), in1 = inside(points + 2), in2 = inside(points + 4);
    // 0x4870c0 with the triangle at `corners`.
    const auto triangle = [&](const u32* corners) { rectangleQuadOf(app, corners, colour, surface); };
    // 0x486f70 with the quad's eight words.
    const auto quad = [&](const u32 (&corners)[8]) {
        stackQuadOf(app,
                    arena::Words{corners[0], corners[1], corners[2], corners[3], corners[4], corners[5], corners[6],
                                 corners[7], colour, surface});
    };
    if (in0 && in1 && in2)
    {
        triangle(points);
        return;
    }
    const auto swapped = [&](u32 a, u32 b) { floatsSwappedOf(app, &points[a], &points[b]); };
    if (!in0 && in1)
    {
        swapped(0, 2);
        swapped(1, 3);
    }
    if (!in1 && in2)
    {
        swapped(4, 2);
        swapped(5, 3);
    }
    if (!in0 && in1)
    {
        swapped(0, 2);
        swapped(1, 3);
    }
    // The three sides, each clipped to the rectangle: its ends (four floats) and the sides its clipped ends are on;
    // then the triangle handed to 0x4870c0 (three corners).
    u32 sides[3][4] = {};
    u32 clipped[3][4] = {};
    u32 cut[3] = {};
    u32 handed[6] = {};
    const u32 sideCorners[3][4] = {{0, 1, 2, 3}, {2, 3, 4, 5}, {4, 5, 0, 1}};
    for (u32 s = 0; s < 3; ++s)
        for (u32 k = 0; k < 4; ++k)
            sides[s][k] = points[sideCorners[s][k]];
    const auto clip = [&](u32 side) {
        return segmentClippedOf(app, sides[side], rect, clipped[side], reinterpret_cast<uint8_t*>(&cut[side]));
    };
    const u32 outside0 = clip(0);
    const u32 outside1 = clip(1);
    const u32 outside2 = clip(2);
    if (outside0 != 0 && outside1 != 0 && outside2 != 0)
        return;
    // The rectangle's corner where the two sides' cuts meet, at cornerX, cornerY; neither as it was when they do not.
    const auto corner = [&](u32 cutA, u32 cutB) {
        const uint8_t a = uint8_t(cutA), b = uint8_t(cutB);
        const auto meet = [&](uint8_t one, uint8_t other) {
            return ((a & one) && (b & other)) || ((b & one) && (a & other));
        };
        if (meet(kCutTop, kCutLeft))
        {
            cornerX = rect[1];
            cornerY = rect[0];
        }
        else if (meet(kCutBottom, kCutLeft))
        {
            cornerX = rect[1];
            cornerY = rect[2];
        }
        else if (meet(kCutTop, kCutRight))
        {
            cornerX = rect[3];
            cornerY = rect[0];
        }
        else if (meet(kCutBottom, kCutRight))
        {
            cornerX = rect[3];
            cornerY = rect[2];
        }
    };
    const auto handedTriangle = [&](u32 x1, u32 y1, u32 x2, u32 y2) {
        handed[0] = points[0];
        handed[1] = points[1];
        handed[2] = x1;
        handed[3] = y1;
        handed[4] = x2;
        handed[5] = y2;
    };
    if (in0)
    {
        if (in1)
        {
            if (cut[1] == cut[2])
            {
                quad({points[0], points[1], points[2], points[3], clipped[1][2], clipped[1][3], clipped[2][0], clipped[2][1]});
                return;
            }
            corner(cut[1], cut[2]);
            quad({points[0], points[1], points[2], points[3], clipped[1][2], clipped[1][3], cornerX, cornerY});
            handedTriangle(cornerX, cornerY, clipped[2][0], clipped[2][1]);
            triangle(handed);
            return;
        }
        if (cut[0] == cut[2])
        {
            handedTriangle(clipped[0][2], clipped[0][3], clipped[2][0], clipped[2][1]);
            triangle(handed);
            return;
        }
        if (cut[1] != 0)
        {
            quad({points[0], points[1], clipped[0][2], clipped[0][3], clipped[1][0], clipped[1][1], clipped[1][2], clipped[1][3]});
            handedTriangle(clipped[1][2], clipped[1][3], clipped[2][0], clipped[2][1]);
            triangle(handed);
            return;
        }
        corner(cut[0], cut[2]);
        quad({points[0], points[1], clipped[0][2], clipped[0][3], cornerX, cornerY, clipped[2][0], clipped[2][1]});
        return;
    }
    if (cut[0] != 0 || cut[1] != 0 || cut[2] != 0)
        return;
    // The triangle round the rectangle: the rectangle drawn.
    const u32 top = rect[0], left = rect[1], bottom = rect[2], right = rect[3];
    quad({left, top, right, top, right, bottom, left, bottom});
}

/* ---- 0x489e00 ---- */

constexpr Var<u32> kDialQuads{0x791b2c};            // the dials' records, 0xe0 bytes a view
constexpr Var<u32> kDialTicks{0x791b34};            // the dials' ticks: 0x400 bytes a view, 32 of 32 bytes
constexpr u32 kDialSizes = 0x724758, kDialWidths = 0x724760, kDialCentres = 0x724768, kDialNeedles = 0x724778;
constexpr u32 kDialTextureA = 0x791ae8, kDialTextureB = 0x791aea;  // two words: the dial texture's sizes
constexpr Var<float> kRevsToAngle{0x53b844}, kAngleBase{0x53b848};
constexpr Var<float> kNeedleHalf{0x53b84c}, kNeedleA{0x53b850}, kNeedleB{0x53b854}, kNeedleC{0x53b858};
constexpr Var<float> kNeedleD{0x53b85c}, kNeedleE{0x53b860}, kNeedleF{0x53b864};
constexpr u32 kDialShiftOthers = 0x53b86c, kDialShiftFirst = 0x53b874;  // doubles
constexpr u32 kDialSurface = 0x749a38;

/* View `view`'s rev counter for `revs` of the car's limit `limit`: the dial's
 * 32 ticks white while the revs are under 5/6 of the limit, else red; the
 * needle's four corners in `colour`; the needle's angle from the revs, its
 * sine and cosine (0x4ea970's work).  For the round dial with
 * a texture (tachometer form 2) the needle's quad and the dial's centre are
 * laid out first from the texture's size, the other view's shifted.  Then the
 * needle's tip and its two sides (the side's slope from the arc tangent's
 * length, 0x497590), and the needle drawn as the triangle of those inside the
 * dial's rectangle (0x487a30), which takes the rectangle and the triangle by
 * address: they are put in the arena. */
void setIndicator(App* app, u32 view, u32 revs, u32 limit, u32 colour)
{
    const auto f = [&](u32 at) { return double(load<float>(app, at)); };
    const auto setFloat = [&](u32 at, double value) { store<float>(app, at, float(value)); };
    const u32 record = kDialQuads(app) + view * 0xe0;
    const u32 tip = record + 0x80, sideA = record + 0xa0, sideB = record + 0xc0;
    const u32 row = view + (gameSettings(app).playMode == 1 ? 1u : 0u);
    const u32 car = carstate::targetOfCamera(app, view);
    const u32 cop = (load<uint8_t>(app, car + 0x200) & 0x20) != 0 ? 1u : 0u;
    const u32 tick = int32_t(limit * 5) / 6 > int32_t(revs) ? 0xffffffff : 0xffff7777;
    const u32 ticks = kDialTicks(app) + (view << 10);
    for (u32 i = 0; i < 32; ++i)
        store<u32>(app, ticks + 0x10 + 0x20 * i, tick);
    for (const u32 at : {0x70u, 0x50u, 0x30u, 0x10u})
        store<u32>(app, record + at, colour);
    // The angle, its sine and cosine.
    const float angle = float(double(int32_t(revs)) * double(kRevsToAngle(app)) + double(kAngleBase(app)));
    float sine, cosine;
    frontend::simcameras::host::sineCosine(app, &angle, &sine, &cosine);
    const u32 centre = kDialCentres + 8 * view;
    if (gameSettings(app).hudAt(row * 0x348 + cop * 0x1a4).tachometerForm == 2)
    {
        const double half = double(kNeedleHalf(app)), a = double(kNeedleA(app)), b = double(kNeedleB(app));
        const double c = double(kNeedleC(app)), d = double(kNeedleD(app)), widthScale = double(kNeedleE(app));
        const double centreScale = double(kNeedleF(app));
        const double up = (double(sine) * half + half) * a;
        const float firstSize = float(double(int32_t(load<uint16_t>(app, kDialTextureA))));
        const double overFirst = b / double(firstSize);
        const double across = a * (double(cosine) * half + half);
        const double secondSize = double(int32_t(load<uint16_t>(app, kDialTextureB)));
        const double overSecond = b / secondSize;
        const double inFirst = 1.0 / (double(firstSize) * c);
        const double inSecond = 1.0 / (secondSize * c);
        const double y = up * overFirst;
        const double x = across * overSecond;
        const float inFirstFloat = float(inFirst);
        const float left = float(x + double(inFirstFloat));
        const float halfFirst = float(overFirst * half);
        store<float>(app, record + 0x18, left);
        const double fromLeft = double(halfFirst) - f(record + 0x18);
        const double size = (overFirst * b) * d;
        const float scale = float(double(firstSize) * widthScale);
        const float top = float(y + inSecond);
        const float right = float((x + size) - double(inFirstFloat));
        const float bottom = float((y + size) - inSecond);
        store<float>(app, record + 0x1c, top);
        store<float>(app, record + 0x38, right);
        store<float>(app, record + 0x3c, top);
        store<float>(app, record + 0x58, right);
        store<float>(app, record + 0x5c, bottom);
        store<float>(app, record + 0x78, left);
        store<float>(app, record + 0x7c, bottom);
        const double width = f(kDialWidths + 4 * view);
        setFloat(centre, (((fromLeft * double(scale)) * width) * b) * centreScale + f(record));
        setFloat(centre + 4,
                 ((((double(halfFirst) - f(record + 0x1c)) * double(scale)) * width) * b) * centreScale + f(record + 4));
        const double shift = load<double>(app, view != 0 ? kDialShiftOthers : kDialShiftFirst);
        for (const u32 at : {0x18u, 0x38u, 0x58u, 0x78u})
            setFloat(record + at, f(record + at) + shift);
    }
    // The needle's tip, and its two sides across it at the needle's width.
    setFloat(tip, f(kDialSizes + 4 * view) * double(cosine) + f(centre));
    setFloat(tip + 4, f(kDialSizes + 4 * view) * double(sine) + f(centre + 4));
    if ((bitsOfFloat(sine) & 0x7fffffff) == 0)
        sine = bitsToFloat(0x800000);
    const float slope = float(double(cosine) / double(sine));
    const double length = frontend::hudrecords::vectorLength(app, 0x3f800000, bitsOfFloat(slope));
    const double inverse = 1.0 / length;
    const double steep = double(cosine) / double(sine);
    const double along = inverse * (f(kDialNeedles + 4 * view) * double(kNeedleHalf(app)));
    const double across = (-steep) * along;
    setFloat(sideA, f(centre) + along);
    setFloat(sideA + 4, f(centre + 4) + across);
    setFloat(sideB, f(centre) - along);
    setFloat(sideB + 4, f(centre + 4) - across);
    // The dial's rectangle (top, left, bottom, right) and the needle's three corners, handed on.
    u32 rect[4] = {};
    u32 corners[6] = {};
    rect[0] = load<u32>(app, record + 4);
    rect[2] = load<u32>(app, record + 0x44);
    rect[1] = load<u32>(app, record);
    rect[3] = load<u32>(app, record + 0x40);
    const u32 cornersFrom[6] = {tip, tip + 4, sideB, sideB + 4, sideA, sideA + 4};
    for (u32 k = 0; k < 6; ++k)
        corners[k] = load<u32>(app, cornersFrom[k]);
    boxQuads(app, corners, rect, 0xffffffffu, kDialSurface);
}

/* ---- 0x48b5f0 ---- */

constexpr Var<u32> kMarkerQuads{0x791ac8};          // the markers' frame: eight quads, 32 bytes a view
constexpr u32 kMarkersBox = kPaneInts + 18 * 16;    // the markers' box among a view's rectangles: left, top, right, bottom
constexpr Var<int32_t> kSliceCount{0x5dd940};       // the track's slices
constexpr Var<u32> kSlices{0x5dd948};               // 36 bytes each: x, y, z (ints), the sideways vector's bytes, the sides
constexpr u32 kMarkerReach = 0x53b93c;              // (a double) the farthest a car is marked, either way
constexpr Var<float> kDistanceScale{0x53b944};
constexpr u32 kDistanceScale2 = 0x53b94c;           // (a double) and the screen's scale of the projection
constexpr Var<float> kZoomMost{0x53b954}, kMarkerHalf{0x53b958};
constexpr double kSliceToWorld = 1.52587890625e-05;  // [0x53b95c]
constexpr double kRoadReach = 600.0;  // [0x53b964]
constexpr double kRoadEdge = 2.5;  // [0x53b96c]
constexpr u32 kCarWidthScale = 0x53b97c, kCarLengthScale = 0x53b984;
constexpr double kProjection = 0.5;  // [0x53b974]
constexpr u32 kRoadColour = 0x8f00ff00, kOwnMarkerColour = 0x2f007f00;

/* The signed byte at `at` times 512: the code's sar 24 and shl 9 of the word that ends with it. */
int32_t byteTimes512(App* app, u32 at)
{
    return int32_t(load<int8_t>(app, at)) * 512;
}

/* The car `other` marked on view `view`'s markers box as `car` sees it,
 * `colour` the box's: the box's frame queued (0x47fbe0), nothing when the
 * other is farther than the reach sideways or ahead (the frame taken out
 * again, 0x47fcb0, and 0).  Else, at a zoom from the distance between them,
 * the box filled (0x47d1d0) and drawing clipped to it (0x4bebe0); this car's
 * triangle; the road's two edges as lines from slice to slice (0x48b4a0),
 * from the one 200 behind the car on, a step of slices at a time (the larger
 * the less the zoom) until the steps add up to 1000, each slice's sideways vector
 * (0x4e0050) out from its point to each side, put in the car's view (the dot
 * products with its sides' and ahead axes, 0x4e01f0) and on the box -- a slice
 * too far away (0x4965b0) skipped and the edges broken there; the other's box,
 * turned by the difference of the two cars' headings (0x4ea9c0, 0x4ea930,
 * 0x4ea950), and this car's.  Then the viewport put back and 1.  A slice's
 * point goes to 0x4965b0 (simopponents's quickDistanceOf, which takes the game's
 * memory) in the arena; the cars' difference and the edges' vectors
 * are C++ floats (the dot products and the scaling 0x4e01f0 and 0x4e0050 do on
 * them).  `marked` says whether it was. */
void markersDrawn(App* app, u32 view, u32 car, u32 other, u32 colour, bool& marked)
{
    const auto f = [&](u32 at) { return double(load<float>(app, at)); };
    const auto word = [&](u32 at) { return load<u32>(app, at); };
    const auto floats = [&](u32 at) { return vertices::vec::floats(app, at); };
    const auto dot = [&](const float* a, const float* b) { return vertices::vec::dot(a, b); };
    const auto clipped = [&](u32 x, u32 y, u32 wide, u32 high) {
        graphics::clipSet(app, int32_t(x), int32_t(y), int32_t(wide), int32_t(high));
    };
    const auto stated = [&](u32 value) { graphics::stateAnswer(app, u32(0x68), value); };
    const auto boxFilled = [&](const u32 (&corners)[8], u32 boxColour) {
        frontend::renderhud::drawBox(app, corners[0], corners[1], corners[2], corners[3], corners[4], corners[5],
                                 corners[6], corners[7], u32(1), boxColour);
    };
    const float sign = gameSettings(app).mirrored != 0 ? -1.0f : 1.0f;
    // The viewport (0x4beb80), kept to be put back.
    u32 viewLeft, viewTop, viewWidth, viewHeight;
    {
        int32_t left, top, wide, high;
        text::host::viewport(app, left, top, wide, high);
        viewLeft = u32(left);
        viewTop = u32(top);
        viewWidth = u32(wide);
        viewHeight = u32(high);
    }
    frontend::renderhud::queueEightQuads(app, (view << 5) + kMarkerQuads(app));
    // Where the other is from this car, along its sides and ahead of it.
    float apart[3];
    apart[0] = float(f(other + 0x98) - f(car + 0x98));
    apart[1] = float(f(other + 0x9c) - f(car + 0x9c));
    const u32 box = kMarkersBox + 0x170 * view;
    const float left = float(double(int32_t(word(box))));
    const float top = float(double(int32_t(word(box + 4))));
    apart[2] = float(f(other + 0xa0) - f(car + 0xa0));
    const float height = float(double(int32_t(word(box + 0xc) - word(box + 4))));
    const float width = float(double(int32_t(word(box + 8) - word(box))));
    const float sideways = float(dot(floats(car + 0x190), apart));
    const float ahead = float(dot(floats(car + 0x1a8), apart));
    const double reach = load<double>(app, kMarkerReach);
    const auto size = [](float value) { return 0.0 > double(value) ? float(-double(value)) : value; };
    if (double(size(sideways)) > reach || double(size(ahead)) > reach)
    {
        marked = false;
        frontend::renderhud::unqueueEightQuads(app, (view << 5) + kMarkerQuads(app));
        return;
    }
    // The zoom: 1 from the farthest, up to kZoomMost close by.
    const float squared = float(double(sideways) * double(sideways) + double(ahead) * double(ahead));
    const double distance = (frontend::simviews::squareRootOf(app, bitsOfFloat(squared)) *
                             double(kDistanceScale(app))) *
                            load<double>(app, kDistanceScale2);
    const double nearness = 1.0 > distance ? distance : 1.0;
    const double zoomed = (1.0 - nearness) * double(kZoomMost(app));
    const float zoomedFloat = float(zoomed);
    const double zoom = 1.0 > zoomed ? 1.0 : double(double(zoomedFloat) > double(kZoomMost(app)) ? 5.0f : zoomedFloat);
    const float scale = float(zoom);
    // The box filled, and drawing clipped to it.
    const u32 l = bitsOfFloat(left), t = bitsOfFloat(top);
    const u32 r = bitsOfFloat(float(double(left) + double(width))), b = bitsOfFloat(float(double(top) + double(height)));
    boxFilled({l, t, r, t, r, b, l, b}, colour);
    clipped(u32(stored(std::trunc(double(left)))), u32(stored(std::trunc(double(top)))), u32(stored(std::trunc(double(width)))), u32(stored(std::trunc(double(height)))));
    stated(1);
    const double half = double(kMarkerHalf(app));
    const float middleY = float(half * double(height) + double(top));
    const float middleX = float(double(width) * half + double(left));
    frontend::hudelements::drawTriangle(app, l, t, r, t, bitsOfFloat(middleX), bitsOfFloat(middleY), u32(1), kOwnMarkerColour);
    // A place in the car's view on the box: across it and ahead of it (the dot products with its sides' and ahead
    // axes), at the zoom.
    const double s = double(scale), w = double(width), h = double(height), x0 = double(left), y0 = double(top);
    const double mirror = double(sign), projection = kProjection;
    const double toScreen = load<double>(app, kDistanceScale2);
    const auto placed = [&](double across, double aheadOf, u32& x, u32& y) {
        const double sidewaysOnBox = (((across * s) * w) * projection) * mirror;
        const double aheadOnBox = (projection * ((s * (-aheadOf)) * h)) * toScreen;
        x = bitsOfFloat(float(((half * w) + x0) + toScreen * sidewaysOnBox));
        y = bitsOfFloat(float(aheadOnBox + ((h * half) + y0)));
    };
    // The road's edges, from slice to slice: a slice's point (ints) and its sideways vector (signed bytes) as
    // floats, the vector scaled to each side (the left by its word at 0x20, the right by minus the one at 0x1c) and
    // added to the point, the car's place taken away.  The products with the car's up axis (0x19c) the code also
    // takes go to a place it does not read.
    const int32_t step = int32_t(u32(stored(double(kZoomMost(app)))) + 1 - u32(stored(double(scale))));
    int32_t slice = int32_t(word(car + 0x1c)) - 200;
    if (slice < 0)
        slice += kSliceCount(app);
    // The slice's point; the edges' vectors.
    float point[3] = {};
    float leftEdge[3], rightEdge[3];
    int32_t travelled = -500;
    bool broken = true;  // no slice before this one to draw from
    u32 leftX = 0, leftY = 0, rightX = 0, rightY = 0;
    do
    {
        const u32 lastLeftX = leftX, lastLeftY = leftY, lastRightX = rightX, lastRightY = rightY;
        const u32 at = kSlices(app) + u32(slice) * 36;
        for (u32 k = 0; k < 3; ++k)
            point[k] = float(double(int32_t(word(at + 4 * k))) * kSliceToWorld);
        const double distanceToSlice =
            frontend::simopponents::host::quickDistanceOf(app, point, floats(car + 0x98));
        if (distanceToSlice > kRoadReach)
        {
            broken = true;
            slice += 1;
            if (slice >= kSliceCount(app))
                slice -= kSliceCount(app);
            travelled = int32_t(u32(travelled) + u32(step));
            continue;
        }
        const double toWorld = kSliceToWorld;
        for (u32 k = 0; k < 3; ++k)
        {
            leftEdge[k] = float(double(byteTimes512(app, at + 0x18 + k)) * toWorld);
            std::memcpy(&rightEdge[k], &leftEdge[k], sizeof leftEdge[k]);
        }
        const float leftReach = float(double(int32_t(word(at + 0x20))) * toWorld + kRoadEdge);
        vertices::vec::scaleBy(1, leftEdge, leftReach, leftEdge);
        for (u32 k = 0; k < 3; ++k)
            leftEdge[k] = float(double(point[k]) + double(leftEdge[k]));
        for (u32 k = 0; k < 3; ++k)
            leftEdge[k] = float(double(leftEdge[k]) - f(car + 0x98 + 4 * k));
        const float leftAcross = float(dot(leftEdge, floats(car + 0x190)));
        const float leftAhead = float(dot(leftEdge, floats(car + 0x1a8)));
        placed(double(leftAcross), double(leftAhead), leftX, leftY);
        if (!broken)
            frontend::hudelements::drawLine(app, lastLeftX, lastLeftY, leftX, leftY, kRoadColour);
        const float rightReach = float(-(double(int32_t(word(at + 0x1c))) * kSliceToWorld +
                                         kRoadEdge));
        vertices::vec::scaleBy(1, rightEdge, rightReach, rightEdge);
        for (u32 k = 0; k < 3; ++k)
            rightEdge[k] = float(double(point[k]) + double(rightEdge[k]));
        for (u32 k = 0; k < 3; ++k)
            rightEdge[k] = float(double(rightEdge[k]) - f(car + 0x98 + 4 * k));
        const float rightAcross = float(dot(rightEdge, floats(car + 0x190)));
        const double rightAhead = dot(rightEdge, floats(car + 0x1a8));  // used as it comes, not as the float it is kept as
        placed(double(rightAcross), rightAhead, rightX, rightY);
        if (!broken)
            frontend::hudelements::drawLine(app, lastRightX, lastRightY, rightX, rightY, kRoadColour);
        broken = false;
        int32_t next = int32_t(u32(slice) + u32(step));
        if (step < 0)
        {
            if (next < 0)
                next += kSliceCount(app);
        }
        else if (next >= kSliceCount(app))
            next -= kSliceCount(app);
        slice = next;
        travelled = int32_t(u32(travelled) + u32(step));
    } while (travelled < 500);
    // The marks' half sizes from a car's width and length, the viewport's size and the zoom: at least kMarkerHalf,
    // else a half.
    const auto halfSize = [&](u32 of, u32 sizeAt, u32 scaleAt, u32 screenSize, bool zoomLast) {
        const double screen = double(int32_t(screenSize));
        const double sized = ((f(of + sizeAt) * projection) * screen) * load<double>(app, scaleAt);
        const float value = zoomLast ? float(sized * s) : float(s * sized);
        return double(value) >= half ? value : 0.5f;
    };
    // The other's box at its place, turned by the difference of the cars' headings.
    const float otherWidth = halfSize(other, 0x114, kCarWidthScale, viewWidth, true);
    const float otherLength = halfSize(other, 0x11c, kCarLengthScale, viewHeight, false);
    u32 markX, markY;
    placed(double(sideways), double(ahead), markX, markY);
    const float otherAhead = float(mirror * f(other + 0x1a8));
    const double otherHeading =
        frontend::simcameras::angleOfFloatsValue(app, bitsOfFloat(otherAhead), word(other + 0x1b0));
    const float carAhead = float(mirror * f(car + 0x1a8));
    const float otherHeadingFloat = float(otherHeading);
    const double carHeading =
        frontend::simcameras::angleOfFloatsValue(app, bitsOfFloat(carAhead), word(car + 0x1b0));
    const float turn = float(double(otherHeadingFloat) - carHeading);
    const float sine = float(frontend::simcameras::sineValue(app, bitsOfFloat(turn)));
    const float cosine = float(frontend::simcameras::cosineValue(app, bitsOfFloat(turn)));
    {
        const double hw = double(otherWidth), hl = double(otherLength), sn = double(sine), cs = double(cosine);
        const double mx = double(bitsToFloat(markX)), my = double(bitsToFloat(markY));
        const double widthCos = hw * cs, widthSin = hw * sn, lengthSin = hl * sn, lengthCos = hl * cs;
        const double minusWidthCos = (-hw) * cs, minusWidthSin = (-hw) * sn;
        const float minusLengthSin = float((-hl) * sn);
        const float minusLengthCos = float(double(float(-hl)) * cs);
        const float rightX2 = float(widthCos + mx), rightY2 = float(widthSin + my);
        const float leftX2 = float(minusWidthCos + mx), leftY2 = float(minusWidthSin + my);
        const float lengthCosFloat = float(lengthCos);
        const u32 corners[8] = {
            bitsOfFloat(float((minusWidthCos + mx) - double(minusLengthSin))),
            bitsOfFloat(float((minusWidthSin + my) + double(minusLengthCos))),
            bitsOfFloat(float((widthCos + mx) - double(minusLengthSin))),
            bitsOfFloat(float((widthSin + my) + double(minusLengthCos))),
            bitsOfFloat(float(double(rightX2) - lengthSin)),
            bitsOfFloat(float(double(rightY2) + double(lengthCosFloat))),
            bitsOfFloat(float(double(leftX2) - lengthSin)),
            bitsOfFloat(float(double(leftY2) + double(lengthCosFloat))),
        };
        boxFilled(corners, kRoadColour);
    }
    // This car's box, at the box's middle, not turned.
    {
        const float ownX = float((w * half) + x0);
        const float ownY = float((half * h) + y0);
        const float ownWidth = halfSize(car, 0x114, kCarWidthScale, viewWidth, true);
        const float ownLength = halfSize(car, 0x11c, kCarLengthScale, viewHeight, false);
        const double mx = double(ownX), my = double(ownY), hw = double(ownWidth), hl = double(ownLength);
        const u32 boxLeft = bitsOfFloat(float(mx - hw)), boxRight = bitsOfFloat(float(hw + mx));
        const u32 boxTop = bitsOfFloat(float(my - hl)), boxBottom = bitsOfFloat(float(my + hl));
        boxFilled({boxLeft, boxTop, boxRight, boxTop, boxRight, boxBottom, boxLeft, boxBottom}, kRoadColour);
    }
    clipped(viewLeft, viewTop, viewWidth, viewHeight);
    stated(0);
    marked = true;
}

/* ---- 0x48d4c0 ---- */

constexpr u32 kMapPanes = 0x7925d8;                 // by view (16 bytes): the map pane's top, left, bottom, right
constexpr Table<u32> kMapOutlineShown{0x7925d0};    // by view: the outline is drawn
constexpr Table<u32> kMapStrokeModes{0x792880};     // by view: the strokes' mode (0x4873e0)
constexpr Var<int32_t> kMapOutlineCount{0x79c118};  // the outline's points
constexpr u32 kMapOutline = 0x792898;               // the outline's points: x, y floats
constexpr Table<u32> kMapHitCounts{0x55e2b4};       // by view: the cars' rectangles the pointer is tried on
constexpr u32 kMapHits = 0x7925f8;                  // by view (320 bytes) and car (20): left, top, right, bottom, the car
constexpr u32 kMapSurface = 0x793108;
constexpr Var<float> kMapHalf{0x53b9e0}, kMapTurnScale{0x53b9ec}, kMapLineHalf{0x53b9f0};
constexpr u32 kMapSliceScale = 0x53b9e4;            // a double
constexpr Var<u32> kMapClicks{0x55fe3c};            // the map's cars may be picked with the pointer
constexpr Table<u32> kCarColours{0x793098};         // by car
constexpr Var<u32> kOwnBoxWidth{0x793104}, kOwnBoxHeight{0x7930f4};
constexpr Var<u32> kCarBoxWidth{0x7930ec}, kCarBoxHeight{0x7930e8};
constexpr Var<u32> kCopBoxWidth{0x7930f8}, kCopBoxHeight{0x7930f0};
constexpr Var<u32> kGhostBoxWidth{0x7930e0}, kGhostBoxHeight{0x7930d8};
constexpr Table<u32> kPlayerCars{0x5efac8}, kMapCars{0x5efc48}, kCopCars{0x5efa88};
constexpr Var<int32_t> kMapCarCount{0x5efda0}, kCopCarCount{0x5efd88};

/* View `view`'s track map round the car `car`: the HUD's row and form chosen
 * (0x79c110, 0x79c10c), the pane's middle when zoomed; the map turned with
 * the car when its style is 1 (the road's heading over the 12 slices behind
 * and ahead, 0x4e8f28, a half turn more for a car the other way and on a
 * backwards track; its sine and cosine to 0x7930fc, 0x793100 by 0x4ea970);
 * the car placed (0x48cb50), the map moved to keep it in the middle when
 * zoomed, and its rectangle kept for the pointer.  The outline: on a narrow
 * screen as pairs of points inside the pane (0x49bf40), else as strokes
 * (0x4873e0); the start line across the road and, for a cop, the line at the
 * slice of the pursuit's mark; the cops' cars (flashing) and the other cars
 * in their colours, a ghost's place, the car and, for a cop's view of another,
 * the cop's own (0x48cc60), those that are drawn kept for the pointer.  With
 * the pointer on (0x55fe3c) the car under it named, and picked with a click:
 * the view follows it (0x4215c0, 0x485640).  What the code gives.
 * The vertex taken (0x49bf40, hudrecords's takeVertices) and the ghost's pose
 * (0x477d90, gamesession's playbackPose), which those write by address, lie in the
 * arena for the call; the points and segments are kept as their
 * words. */
void mapPoints(App* app, u32 view, u32 car)
{
    const auto f = [&](u32 at) { return double(load<float>(app, at)); };
    const auto word = [&](u32 at) { return load<u32>(app, at); };
    const auto put = [&](u32 at, u32 value) { store<u32>(app, at, value); };
    const auto setFloat = [&](u32 at, double value) { store<float>(app, at, float(value)); };
    const auto fb = [](u32 value) { return double(bitsToFloat(value)); };
    const u32 pane = kMapPanes + 16 * view;
    const u32 paneTop = word(pane), paneLeft = word(pane + 4), paneBottom = word(pane + 8), paneRight = word(pane + 0xc);
    const u32 player = gameSettings(app).playMode == 1 ? view : gameSettings(app).localPlayer;
    kHudColumn.set(app, int32_t(view + (gameSettings(app).playMode == 1 ? 1u : 0u)));
    kHudRow.set(app, (load<uint8_t>(app, car + 0x200) & 0x20) != 0 ? 1 : 0);
    const auto hudRecord = [&]() -> HudRecord& {
        return gameSettings(app).hudAt(u32(kHudColumn(app)) * 0x348 + u32(kHudRow(app)) * 0x1a4);
    };
    const u32 mapScale = hudRecord().mapScaleBits;
    kMapHitCounts.set(app, int32_t(view), 0);
    const u32 centreY = 0x792888 + 4 * view, centreX = 0x792890 + 4 * view, scaleAt = 0x792878 + 4 * view;
    if (int32_t(mapScale) > 0x3f800000)
    {
        const double half = double(kMapHalf(app));
        const double middleY = (fb(paneTop) + fb(paneBottom)) * half;
        const double middleX = half * (fb(paneLeft) + fb(paneRight));
        setFloat(centreY, middleY);
        setFloat(centreX, middleX);
    }
    if (hudRecord().mapStyle == 1)
    {
        // The road's heading: the slices' sideways bytes summed over the 12 ahead, then over the 12 behind (from the
        // one past the last when it runs off the first), as the code chops it at each slice.
        const int32_t slices = kSliceCount(app);
        int32_t along = 0, across = 0;
        int32_t slice = int32_t(word(car + 0x1c));
        for (int32_t i = 0; i < 12; ++i)
        {
            const u32 at = kSlices(app) + u32(slice) * 36;
            along = int32_t(u32(along) + u32(byteTimes512(app, at + 0x14)));
            across = int32_t(u32(across) + u32(byteTimes512(app, at + 0x16)));
            if (++slice >= slices)
                slice = 0;
        }
        slice = int32_t(word(car + 0x1c));
        for (int32_t i = 0; i < 12; ++i)
        {
            const u32 at = kSlices(app) + u32(slice) * 36;
            const double scale = load<double>(app, kMapSliceScale);
            const double nextAlong = double(byteTimes512(app, at + 0x14)) * scale + double(along);
            along = stored(std::trunc(nextAlong));
            const double nextAcross = scale * double(byteTimes512(app, at + 0x16)) + double(across);
            across = stored(std::trunc(nextAcross));
            if (--slice < 0)
                slice = slices;
        }
        int32_t turn = int32_t(vectorAngle(app, along, across));
        if (int32_t(word(car + 0x998)) >= 0x94)
        {
            turn += 0x200;
            if (turn >= 0x200)
                turn -= 0x400;
        }
        if (gameSettings(app).backwards != 0)
        {
            turn += 0x200;
            if (turn >= 0x200)
                turn -= 0x400;
        }
        const float angle = float(double(turn) * double(kMapTurnScale(app)));
        frontend::simcameras::host::sineCosine(app, &angle, vertices::vec::floats(app, kTurnSine.at),
                                         vertices::vec::floats(app, kTurnCosine.at));
    }
    // The car on the map; zoomed in, the map moved so that it is in the middle.  0x48cb50's point, kept here as
    // its two floats' bits.
    const auto pointPlaced = [&](u32 x, u32 y, u32 (&out)[2]) {
        float placed[2];
        pointMoved(app, view, x, y, placed);
        std::memcpy(out, placed, sizeof placed);
    };
    u32 carPoint[2];
    pointPlaced(word(car + 0x98), word(car + 0xa0), carPoint);
    if (int32_t(mapScale) > 0x3f800000)
    {
        const double x = fb(carPoint[0]), y = fb(carPoint[1]), oldX = f(centreX), oldY = f(centreY);
        carPoint[0] = bitsOfFloat(float(x - oldX));
        carPoint[1] = bitsOfFloat(float(y - oldY));
        const double offsetX = fb(carPoint[0]), offsetY = fb(carPoint[1]);
        setFloat(centreX, oldX - offsetX);
        setFloat(centreY, oldY - offsetY);
        carPoint[0] = bitsOfFloat(float(offsetX + f(centreX)));
        carPoint[1] = bitsOfFloat(float(offsetY + f(centreY)));
    }
    // A car's rectangle on the map kept for the pointer: its box's size times kMapHalf each way.
    const auto hitKept = [&](const u32 (&point)[2], u32 widthAt, u32 heightAt, u32 id) {
        const double half = double(kMapHalf(app));
        const double halfWidth = f(widthAt) * half, halfHeight = half * f(heightAt);
        const double x = fb(point[0]), y = fb(point[1]);
        const u32 count = kMapHitCounts(app, int32_t(view));
        const u32 hit = kMapHits + 320 * view + 20 * count;
        setFloat(hit, x - halfWidth);
        setFloat(hit + 4, y - halfHeight);
        setFloat(hit + 8, halfWidth + x);
        setFloat(hit + 0xc, halfHeight + y);
        put(hit + 0x10, id);
        kMapHitCounts.set(app, int32_t(view), count + 1);
    };
    if (kMapClicks(app) != 0)
        hitKept(carPoint, kOwnBoxWidth.at, kOwnBoxHeight.at, word(car + 0x1f0));
    // The outline's point `index` on the screen: turned with the map in style 1 (an indefinite result taken for 0),
    // then mirrored, scaled and put round the map's middle.  x as it comes (for the first test against the pane), and
    // both as floats.
    struct OnMap
    {
        double xUnrounded;
        float x, y;
    };
    const auto outlined = [&](u32 index) {
        const u32 at = kMapOutline + 8 * index;
        u32 turnedX, turnedY;
        if (hudRecord().mapStyle == 1)
        {
            const double x = f(at), y = f(at + 4), sine = double(kTurnSine(app)), cosine = double(kTurnCosine(app));
            turnedX = bitsOfFloat(float(x * cosine - y * sine));
            turnedY = bitsOfFloat(float(x * sine + y * cosine));
            if (isIndefinite(turnedX))
                turnedX = 0;
            if (isIndefinite(turnedY))
                turnedY = 0;
        }
        else
        {
            turnedX = word(at);
            turnedY = word(at + 4);
        }
        const double mirror = gameSettings(app).mirrored != 0 ? -1.0 : 1.0;
        const double scale = f(scaleAt);
        OnMap p;
        p.y = float(f(centreY) - scale * fb(turnedY));
        p.xUnrounded = (mirror * scale) * fb(turnedX) + f(centreX);
        p.x = float(p.xUnrounded);
        return p;
    };
    // A segment (four floats' bits) stroked (0x4873e0).
    const auto stroked = [&](const u32 (&segment)[4], u32 colour) {
        strokeDrawn(app, view, kMapStrokeModes(app, int32_t(view)), segment, colour, kMapSurface);
    };
    if (kMapOutlineShown(app, int32_t(view)) != 0 && kScreenWidth(app) < 0x280)
    {
        // A narrow screen: the outline as pairs of points, where both ends are inside the pane (a side's bit set for
        // a point past it: left 1, right 2, bottom 4, top 8).
        const auto outside = [&](const OnMap& p) {
            u32 sides = 0;
            if (!(p.xUnrounded >= f(pane + 4)))
                sides |= 1;
            else if (double(p.x) >= f(pane + 0xc))
                sides |= 2;
            if (!(double(p.y) >= f(pane)))
                sides |= 8;
            else if (double(p.y) >= f(pane + 8))
                sides |= 4;
            return sides;
        };
        OnMap point = outlined(0);
        u32 sides = outside(point);
        for (int32_t i = 1; i < kMapOutlineCount(app); ++i)
        {
            const OnMap last = point;
            const u32 lastSides = sides;
            point = outlined(u32(i));
            sides = outside(point);
            if ((sides | lastSides) != 0)
                continue;
            // 0x49bf40 puts the first vertex's address in a word it is handed.
            u32 vertex = 0;
            frontend::hudrecords::takeVertices(app, kMapSurface, u32(1), &vertex);
            store<float>(app, vertex, last.x);
            store<float>(app, vertex + 4, last.y);
            put(vertex + 0x10, 0xffffffff);
            store<float>(app, vertex + 0x20, point.x);
            store<float>(app, vertex + 0x24, point.y);
            put(vertex + 0x30, 0xffffffff);
        }
    }
    else
    {
        // The outline as strokes from point to point.
        OnMap last = outlined(0);
        for (int32_t i = 1; i < kMapOutlineCount(app); ++i)
        {
            const OnMap point = outlined(u32(i));
            const u32 segment[4] = {bitsOfFloat(last.x), bitsOfFloat(last.y), bitsOfFloat(point.x), bitsOfFloat(point.y)};
            stroked(segment, 0xffffffff);
            last = point;
        }
    }
    // A line across the road at slice `at` (its x and z ints), turned with the map in style 1, kMapLineHalf of the
    // road's sideways bytes (0x18, 0x1a) each way: a segment, stroked in `colour`.
    u32 place[2];
    const auto lineAcross = [&](u32 at, u32 colour) {
        const double scale = load<double>(app, kMapSliceScale);
        pointPlaced(bitsOfFloat(float(scale * double(int32_t(word(at))))), bitsOfFloat(float(double(int32_t(word(at + 8))) * scale)), place);
        const double sliceScale = load<double>(app, kMapSliceScale);
        const double sideA = double(byteTimes512(app, at + 0x18)) * sliceScale;
        const double sideB = sliceScale * double(byteTimes512(app, at + 0x1a));
        float first, second;
        if (hudRecord().mapStyle == 1)
        {
            const double cosine = double(kTurnCosine(app)), sine = double(kTurnSine(app));
            first = float((sideA * cosine) - (sine * sideB));
            second = float((sideA * sine) + (cosine * sideB));
        }
        else
        {
            first = float(sideA);
            second = float(sideB);
        }
        const double half = double(kMapLineHalf(app));
        const double mirror = gameSettings(app).mirrored != 0 ? -1.0 : 1.0;
        const double across = (mirror * half) * double(first);
        const double along = half * double(second);
        const double x = fb(place[0]), y = fb(place[1]);
        u32 segment[4];
        segment[1] = bitsOfFloat(float(y - along));
        segment[0] = bitsOfFloat(float(across + x));
        segment[3] = bitsOfFloat(float(along + y));
        segment[2] = bitsOfFloat(float(x - across));
        stroked(segment, colour);
    };
    lineAcross(kSlices(app), 0xffffffff);
    if (kHudRow(app) != 0)
    {
        const u32 mark = 80 * word(car + 0x714);
        if (word(0x7dd850 + mark) != 0)
            lineAcross(kSlices(app) + 36 * word(0x7dd884 + mark), 0xff339955);
    }
    // The cops' cars, flashing: a colour by the car and the clock.
    u32 carPlace[2];
    // A car's box drawn at carPlace: whether clipping left nothing of it.
    const auto boxed = [&](u32 colour, u32 widthAt, u32 heightAt) {
        return boxOf(app, view, colour, carPlace[0], carPlace[1], word(widthAt),
                                              word(heightAt));
    };
    for (int32_t i = 0; i < kCopCarCount(app); ++i)
    {
        const u32 cop = kCopCars(app, i);
        if (cop == 0 || word(cop + 0x624) == 0)
            continue;
        const int32_t clock = int32_t(word(0x7d3684)) / 32;
        const int32_t phase = int32_t(word(cop + 0x1f0) + u32(clock)) % 2;
        const u32 colour = phase == 0 ? 0x7ff80000 : 0x7f0000f8;
        pointPlaced(word(cop + 0x98), word(cop + 0xa0), carPlace);
        boxed(colour, kCopBoxWidth.at, kCopBoxHeight.at);
    }
    // The other cars in their colours: not those of another team where the viewer's is set, nor (but for the
    // viewer's own kind) a racer of kind 4.
    for (int32_t i = 0; i < kMapCarCount(app); ++i)
    {
        const u32 other = kMapCars(app, i);
        if (other == car)
            continue;
        const u32 team = word(0x6fdc30);
        if (team == placeAt<u32>(app, word(other + 0x220) + 0x14) &&
            team != placeAt<u32>(app, word(kPlayerCars(app, int32_t(player)) + 0x220) + 0x14))
            continue;
        if ((load<uint8_t>(app, other + 0x200) & 1) != 0 && word(other + 0x2c4) == 4)
        {
            const u32 viewer = kPlayerCars(app, int32_t(player));
            if ((load<uint8_t>(app, viewer + 0x200) & 1) == 0 || word(viewer + 0x2c4) != 4)
                continue;
        }
        pointPlaced(word(other + 0x98), word(other + 0xa0), carPlace);
        const bool nothingLeft =
            boxed(kCarColours(app, int32_t(word(other + 0x1f0))), kCarBoxWidth.at, kCarBoxHeight.at);
        if (kMapClicks(app) != 0 && !nothingLeft)
            hitKept(carPlace, kCarBoxWidth.at, kCarBoxHeight.at, word(other + 0x1f0));
    }
    // A ghost's place, in the first car's colour.
    if (word(0x55d000) == 1)
    {
        const u32 ghostColour = kCarColours(app, 0);
        // The pose: its place (three words) and its matrix (nine), written where 0x477d90 is handed.
        u32 position[3] = {}, matrix[9] = {};
        frontend::gamesession::playbackPose(app, position, matrix);
        const u32 positionX = position[0], positionZ = position[2];
        const double scale = load<double>(app, kMapSliceScale);
        pointPlaced(bitsOfFloat(float(scale * double(int32_t(positionX)))), bitsOfFloat(float(double(int32_t(positionZ)) * scale)), carPlace);
        boxed((ghostColour & 0xffffff) | 0x7f000000, kGhostBoxWidth.at, kGhostBoxHeight.at);
    }
    // The car itself.
    {
        boxOf(app, view, kCarColours(app, int32_t(word(car + 0x1f0))), carPoint[0], carPoint[1], kOwnBoxWidth(app), kOwnBoxHeight(app));
    }
    // A cop's view of another car: the cop's own car as well.
    const u32 viewer = kPlayerCars(app, int32_t(player));
    if ((load<uint8_t>(app, viewer + 0x200) & 0x20) != 0 && (load<uint8_t>(app, car + 0x200) & 0x20) == 0)
    {
        pointPlaced(word(viewer + 0x98), word(viewer + 0xa0), carPlace);
        const u32 own = kPlayerCars(app, int32_t(player));
        const bool nothingLeft =
            boxed(kCarColours(app, int32_t(word(own + 0x1f0))), kCarBoxWidth.at, kCarBoxHeight.at);
        if (kMapClicks(app) != 0 && !nothingLeft)
        {
            hitKept(carPlace, kCarBoxWidth.at, kCarBoxHeight.at, word(kPlayerCars(app, int32_t(player)) + 0x1f0));
        }
    }
    // The pointer: the car under it named, and picked with a click.
    if (kMapClicks(app) == 0 || word(0x7a3d10) != 0)
        return;
    put(0x563d3c, word(0x7a3d10));
    frontend::menuwidgets::pointerHotSpot(app, reinterpret_cast<u32*>(nfs3hp::arena::memory(app, 0x55e2bc)),
                                    reinterpret_cast<u32*>(nfs3hp::arena::memory(app, 0x55e2c0)));
    const u32 hotX = word(0x55e2bc) - 8;
    put(0x55e2bc, hotX);
    u32 x = word(0x7d367c) - hotX;
    const u32 y = word(0x7d3678) - word(0x55e2c0);
    int32_t picked = -1;
    for (int32_t i = 0; i < int32_t(kMapHitCounts(app, int32_t(view))); ++i)
    {
        const u32 hit = kMapHits + 320 * view + 20 * u32(i);
        const float atX = float(double(int32_t(x)));
        if (!(double(atX) >= f(hit)))
            continue;
        const double atY = double(int32_t(y));
        if (!(atY >= f(hit + 4)) || double(atX) > f(hit + 8) || double(float(atY)) > f(hit + 0xc))
            continue;
        picked = i;
        break;
    }
    if (picked == -1)
        return;
    const u32 pickedAt = kMapHits + 320 * view + 20 * u32(picked) + 0x10;
    const auto pickedCar = [&]() { return kPlayerCars(app, int32_t(word(pickedAt))); };
    bool follow = (load<uint8_t>(app, 0x55e5ed) & 1) != 0;
    if (follow && (load<uint8_t>(app, pickedCar() + 0x200) & 1) != 0 && word(pickedCar() + 0x2c4) == 3)
        follow = false;
    if (follow && (load<uint8_t>(app, pickedCar() + 0x200) & 1) != 0 && word(pickedCar() + 0x2c4) == 4)
        follow = false;
    if (follow && int32_t(gameSettings(app).replayMode) >= 2)
    {
        const u32 rect = 0x7497d8 + 0x170 * view;
        if (int32_t(x) >= int32_t(word(rect)) && int32_t(x) <= int32_t(word(rect + 8)) &&
            int32_t(y) >= int32_t(word(rect + 4)) && int32_t(y) <= int32_t(word(rect + 0xc)))
            follow = false;
    }
    if (follow && gameSettings(app).replayMode == 2 && word(0x7cd948) != 0)
        follow = false;
    if (follow)
    {
        put(0x55e5ec, 0);
        const u32 followed = word(pickedAt);
        gameSettings(app).viewedPlayer = followed;
        carstate::camerasAttached(app, view, followed);
        frontend::hudrecords::rebuildView(app, view);
    }
    // The picked car's name by the pointer, kept inside the screen.
    text::textScaleSet(app, 0x3f19999a);
    const u32 name = word(pickedCar() + 0x220) + 0x34;
    const text::Width measured = widthAt(app, name);
    const int32_t nameWidth = stored(std::trunc(measured.value));
    if (int32_t(u32(nameWidth) + x) >= kScreenWidth(app))
        x = u32(kScreenWidth(app) - 8) - u32(nameWidth);
    drawnAt(app, word(pickedCar() + 0x220) + 0x34, x, y - 0x10);
}

}  // namespace

/* 0x484040's, as C++: the loading screen's text set up; `passed` back, as it came. */
int32_t loadingTextOf(App* app, u32 passed)
{
    loadingText(app);
    return int32_t(passed);
}

/* 0x484070's, as C++: the race HUD set up as a race starts.  */
void hudStartedOf(App* app)
{
    startHud(app);
}

/* 0x484b70's, as C++: the HUD's four scales set from the screen's width: the width. */
int32_t screenScalesOf(App* app)
{
    return int32_t(scalesSet(app));
}

/* 0x485c20's, as C++: the float at `b` into `a`, rounded as a float's load and store, and `a`'s old bits into `b`. */
void floatsSwappedOf(App*, u32* a, u32* b)
{
    swapFloats(*a, *b);
}

/* 0x485f20's, as C++: segment `segment` clipped to rectangle `rect` into `out`, its flags at `flagsAt`: the clip's
 * answer, 0 where the segment is inside. */
u32 segmentClippedOf(App* app, const u32* segment, const u32* rect, u32* out, uint8_t* flagsAt)
{
    return segmentClipped(app, segment, rect, out, flagsAt);
}

/* 0x486df0's, as C++: a quad of a box's floats (its ten words as the call pushes them).  */
void floatsQuadOf(App* app, const arena::Words& words)
{
    quadOfBox(app, words);
}

/* 0x486f70's, as C++: a quad from the stack's ten words. */
int32_t stackQuadOf(App* app, const arena::Words& words)
{
    return cornersFromStack(app, words);
}

/* 0x4870c0's, as C++: a rectangle's quad. */
int32_t rectangleQuadOf(App* app, const u32* rect, u32 colour, u32 surface)
{
    return cornersOfRectangle(app, rect, colour, surface);
}

/* 0x487620's, as C++: group `group`'s quad (the ten words as the call pushes them) clipped and drawn in mode `mode`:
 * true when nothing was left of it to draw. */
bool gaugeQuadOf(App* app, u32 group, u32 mode, const arena::Words& words)
{
    return gaugeQuad(app, group, mode, words);
}

/* 0x4897f0's, as C++: text `text` at scale `scale` in `colour`, aligned by `mode` at `x` (+`dx`), `y`.  The drawing
 * hands back nothing: 0. */
int32_t textAlignedOf(App* app, u32 text, u32 scale, u32 colour, u32 x, u32 dx, u32 y, u32 mode)
{
    if (inGameSettings(text))   // a name of the settings block (a racer's entry): read where the block is kept
        textAligned(app, static_cast<const char*>(placeOf(app, text)), scale, colour, x, dx, y, mode);
    else
        textAligned(app, text, scale, colour, x, dx, y, mode);
    return 0;
}

int32_t textAlignedHostOf(App* app, const char* text, u32 scale, u32 colour, u32 x, u32 dx, u32 y, u32 mode)
{
    textAligned(app, text, scale, colour, x, dx, y, mode);
    return 0;
}

/* 0x489b30's, as C++: a list of `count` rows, `chosen` (1 on) and the last (`total` - 1) in colours of their own, between `top` and `bottom` at `x`. */
int32_t listRowsOf(App* app, u32 count, u32 chosen, u32 total, u32 scale, u32 colourRow, u32 colourChosen, u32 colourLast, u32 top, u32 bottom, u32 x)
{
    rowsDrawn(app, count, chosen, total, scale, colourRow, colourChosen, colourLast, top, bottom, x);
    return 0;
}

/* 0x489c40's, as C++: `time` (ms) as seconds and tenths with the language's lines, at `x`, `y`. */
int32_t timeTextOf(App* app, u32 time, u32 colour, u32 colourSecond, u32 x, u32 y, u32 scale)
{
    timeDrawn(app, time, colour, colourSecond, x, y, scale);
    return 0;
}

/* 0x489d70's, as C++: a percentage of the float `value` (its bits) with the language's line (`first`: the first), drawn aligned. */
int32_t percentTextOf(App* app, u32 value, u32 first, u32 scale, u32 colour, u32 x, u32 top)
{
    percentDrawn(app, value, first, scale, colour, x, top);
    return 0;
}

/* 0x489e00's, as C++: view `view`'s rev counter for `revs` of the limit `limit`, the needle in `colour`. */
void indicatorQuadOf(App* app, u32 view, u32 revs, u32 limit, u32 colour)
{
    setIndicator(app, view, revs, limit, colour);
}

/* 0x48a220's, as C++: indicator `index`'s corners from `angle` (its bits), in `colour`. */
int32_t indicatorGeometryOf(App* app, u32 index, u32 angle, u32 colour)
{
    return indicatorGeometry(app, index, angle, colour);
}

/* 0x48a3a0's, as C++: place `place` among `among` with the language's letters.  The drawing hands back nothing: 0. */
int32_t rankTextOf(App* app, u32 place, u32 among, u32 scaleSuffix, u32 scaleMain, u32 colour, u32 left, u32 right, u32 top, u32 mode)
{
    rankDrawn(app, place, among, scaleSuffix, scaleMain, colour, left, right, top, mode);
    return 0;
}

/* 0x48a660's, as C++: group `group`'s list of labels. */
void labelRowsOf(App* app, u32 group, u32 scale, u32 left, u32 right, u32 top)
{
    drawLabelRows(app, group, scale, left, right, top);
}

/* 0x48ae70's, as C++: the standings of view `group`. */
void standingsOf(App* app, u32 scale, u32 left, u32 top, u32 group)
{
    drawStandings(app, scale, left, top, group);
}

/* 0x48b5f0's, as C++: the car `other` marked on view `view`'s markers box as `car` sees it, the box in `colour`: 1,
 * or 0 when it is out of reach. */
int32_t markersOf(App* app, u32 view, u32 car, u32 other, u32 colour)
{
    bool marked = false;
    markersDrawn(app, view, car, other, colour, marked);
    return marked ? 1 : 0;
}

/* 0x48cc60's, as C++: gauge `gauge`'s box round (x, y), `width` and `height` from it (floats' bits), in `quadColour`:
 * true when nothing was left of it to draw. */
bool boxOf(App* app, u32 gauge, u32 quadColour, u32 x, u32 y, u32 width, u32 height)
{
    return boxDrawn(app, gauge, quadColour, x, y, width, height);
}

/* 0x48d110's, as C++: group `group`'s map views set. */
void hudViewsOf(App* app, u32 group)
{
    setHudViews(app, group);
}

/* 0x48d4c0's, as C++: view `view`'s track map round the car `car`. */
void mapPointsOf(App* app, u32 view, u32 car)
{
    mapPoints(app, view, car);
}

/* 0x48e790's, as C++: view `view`'s map pane stepped. */
void paneStepOf(App* app, u32 view)
{
    paneStepped(app, view);
}

/* 0x48ea20's, as C++: view `view`'s zoom stepped (`step` 0 up, 1 down). */
void zoomStepOf(App* app, u32 view, u32 step)
{
    zoomStepped(app, view, step);
}

/* 0x4844c0's, as C++ (port_hud.h): the pane of group `group` set up. */
void hudPaneSetOf(App* app, u32 group)
{
    setHudPane(app, group);
}

/* 0x487350's, as C++: four integers added to group `group`'s records as floats (`fourth` the word the call
 * pushes). */
void fourIntegersAppendedOf(App* app, u32 group, u32 first, u32 second, u32 third, u32 fourth)
{
    fourAppended(app, group, int32_t(first), int32_t(second), int32_t(third), int32_t(fourth));
}

/* 0x485180's core: the label of racer `record` for `shown` set in slot `slot` of player `group`'s map. */
void labelTextSetOf(App* app, u32 group, u32 slot, u32 shown, u32 record)
{
    labelSet(app, group, slot, shown, record);
}

u32 standingsGapOf(App* app, u32 first, u32 second)
{
    return u32(standingsGap(app, first, second));
}

}  // namespace hud
}  // namespace port
}  // namespace nfs3hp
