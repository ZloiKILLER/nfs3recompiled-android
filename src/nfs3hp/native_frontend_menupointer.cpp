#include "native_frontend_menupointer.h"
#include "native_frontend_dialogs.h"
#include "crt.h"
#include "native_frontend.h"
#include "native_frontend_menulists.h"
#include "native_frontend_menuwidgets.h"
#include "native_frontend_menustart.h"
#include "native_ea_formats.h"
#include "native_ea_memory.h"
#include "native_ea_net.h"
#include "native_ea_support.h"

#include "native_frontend_draw.h"
#include "native_frontend_eadisplay.h"
#include "native_frontend_ealibrary.h"
#include "native_frontend_loop.h"
#include "native_frontend_menuawards.h"
#include "native_graphics.h"
#include "port_buttons.h"
#include "port_draw2d.h"
#include "port_shapes.h"
#include "port_text.h"
#include "menu_records.h"
#include "port.h"
#include <lib/app.h>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include "native_arena.h"

/* What the menus lean on, past their screens' handlers, decompiled:
 *
 *   the pointer     its art loaded and let go as the menus start and end, and
 *                   the two questions the lists and the network screens ask of it;
 *   the effects     what stands behind the buttons (port_buttons.cpp draws those):
 *                   the band of moving lines, a screen's own animation, and the
 *                   logo with its glint sweeping over;
 *   the lobby       the network screen's table of players;
 *   a pause's end   the menu's state put away as a race goes on.
 *
 * The rest of the address range around them is the movie player's, the network
 * protocol's, the window library's and the race's.
 *
 * Each function a C++ core in frontend::menupointer (native_frontend_menupointer.h), its locals C++'s.  A core
 * of the menu files is called as C++, the port's and the libraries' as C++ too. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using nfs::u32;

// The game's, shared.
constexpr u32 kArtFolder = 0x7a2db4;

std::int32_t int16At(const Arena& arena, u32 address)
{
    return std::int16_t(arena.word(address));
}

/* ---------------------------------------------------------------------------
 * The pointer
 * ------------------------------------------------------------------------- */

constexpr u32 kPointerArt = 0x55e5fc;           // mouse.fsh while it is loaded, or 0
constexpr u32 kPointerPath = 0x79fbe4;
constexpr u32 kPointerX = 0x55e5e4;
constexpr u32 kPointerY = 0x55e5e8;
constexpr u32 kPointerHotX = 0x563d3c;
constexpr u32 kPointerHotY = 0x563d40;
constexpr std::uint32_t kLoadHigh = 0x10;
constexpr ArenaString kPointerStrings[] = { { 0x53c5e4, "%smouse.fsh" } };

}  // namespace

/* 0x49c140, as the menus start: mouse.fsh made the pointer's textures, loaded
 * unless it already is, then the file let go. */
nfs::u32 frontend::menupointer::loadPointerArt(App* app)
{
    Arena arena(app);
    if (arena.dword(kPointerArt) == 0)
    {
        crt::sprintf(arena.app(), kPointerPath, kPointerStrings[0].address, arena::Words{kArtFolder});
        arena.setDword(kPointerArt, ea::loadWhole(app, kPointerPath, kLoadHigh));
    }
    menuwidgets::loadPointer(app, arena.dword(kPointerArt));
    const u32 freed = ea::purgeBlock(app, arena.dword(kPointerArt));
    arena.setDword(kPointerArt, 0);
    arena.setDword(kPointerHotX, 0);
    arena.setDword(kPointerHotY, 0);
    return freed;
}

/* 0x49c2a0, as the menus end: the file let go, if it is still loaded. */
void frontend::menupointer::freePointerArt(App* app)
{
    Arena arena(app);
    const u32 art = arena.dword(kPointerArt);
    if (art != 0)
    {
        ea::purgeBlock(app, art);
        arena.setDword(kPointerArt, 0);
    }
}

/* 0x49c1c0: the line of a list under the pointer, the list's top at `top`, lines
 * of `lineHeight` each; -1 when it stands above the top. */
nfs::u32 frontend::menupointer::pointerListLine(App* app, std::int32_t top, std::int32_t lineHeight)
{
    Arena arena(app);
    const std::int32_t pointerY = std::int32_t(arena.dword(kPointerY));
    if (top > pointerY)
    {
        return u32(-1);
    }
    const std::int32_t below = std::int32_t(u32(pointerY) - u32(top) - 1u);
    return u32(below / lineHeight);
}

/* 0x49c240: whether the pointer is inside the rectangle at eax, edx, ebx wide
 * and ecx high, none of its edges counted.  edx left at what it last looked at. */
nfs::u32 frontend::menupointer::pointerOverRect(App* app, u32 x, u32 y, u32 width, u32 height)
{
    Arena arena(app);
    const std::int32_t pointerY = std::int32_t(arena.dword(kPointerY));
    if (std::int32_t(y) >= pointerY)
        return 0;
    const u32 bottom = y + height;
    if (std::int32_t(bottom) <= pointerY)
        return 0;
    const std::int32_t pointerX = std::int32_t(arena.dword(kPointerX));
    if (std::int32_t(x) >= pointerX)
        return 0;
    return std::int32_t(x + width) > pointerX ? 1 : 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * The effects
 * ------------------------------------------------------------------------- */

/* The band of moving lines behind a list (0x4a47c0). */
constexpr u32 kBandClosing = 0x55eb10;            // nonzero: the band shrinks
constexpr u32 kBandBottom = 0x55eb0c;
constexpr u32 kBandLight = 0x55eb14;              // the row the moving light is on
constexpr std::int32_t kBandShortest = 0x60;
constexpr std::int32_t kBandTallest = 0x1df;
constexpr std::int32_t kBandStep = 0x14;
constexpr std::int32_t kBandLightCycle = 0x12c;
constexpr u32 kLitColour = 0xff70b0f0;
constexpr u32 kDimColour = 0xff4060a0;
constexpr std::int32_t kBandRows = 0x26;
constexpr std::int32_t kBandMiddleRow = 0x13;
constexpr std::int32_t kRowGap = 10;
constexpr std::int32_t kBandFirstY = 0x63;
constexpr std::int32_t kBandRowFits = 0x83;         // a row's y from the first, past the band's bottom it shows
// A row: two lines, 2 pixels high, a pixel apart.  The first rows' ends are the
// game's table, int16 each; the rest reach the screen's edge.
constexpr u32 kUpperLineLeft = 0x55e988, kLowerLineLeft = 0x55e98a;
constexpr u32 kUpperLineRight = 0x55ea20, kLowerLineRight = 0x55ea22;
constexpr std::int32_t kLastRowWithEnds = 3;
constexpr std::int32_t kScreenRight = 0x27f;
// The short lines at the top, fading to the right, where the light ends its way.
constexpr std::int32_t kTopRows = 0x12;
constexpr std::int32_t kTopFirstY = 7;
constexpr u32 kTopUpperRight = 0x55ea30, kTopLowerRight = 0x55ea32;
constexpr std::int32_t kTopLightStart = 0xc8;
constexpr u32 kTopFade = 0x20;

/* A line of the band, two pixels high: its ends `endColour`, its middle `midColour`; the drawing's eax. */
u32 drawLine(Arena& arena, std::int32_t left, std::int32_t top, std::int32_t right, u32 endColour,
               u32 midColour)
{
    const u32 colours[4] = { endColour, midColour, midColour, endColour };
    return u32(port::buttons::colouredRectangleOf(
        arena.app(), std::int32_t(left), std::int32_t(top), std::int32_t(right), std::int32_t(top + 2),
        static_cast<const u32*>(colours)));
}

}  // namespace

nfs::u32 frontend::menupointer::drawBand(App* app)
{
    Arena arena(app);
    // The band grows or shrinks to where it is going.
    const std::int32_t bandBottom = std::int32_t(arena.dword(kBandBottom));
    if (arena.dword(kBandClosing) != 0)
    {
        if (bandBottom > kBandShortest)
            arena.setDword(kBandBottom, u32(bandBottom - kBandStep));
    }
    else
    {
        if (bandBottom < kBandTallest)
            arena.setDword(kBandBottom, u32(bandBottom + kBandStep));
        if (std::int32_t(arena.dword(kBandBottom)) > kBandTallest)
            arena.setDword(kBandBottom, u32(kBandTallest));
    }
    // The light moves a row a pass, and starts again.
    const u32 light = arena.dword(kBandLight);
    arena.setDword(kBandLight, light != 0 ? light - 1 : u32(kBandLightCycle));

    // The rows, brightest in the middle, as far down as the band is.
    for (std::int32_t row = 0; row < kBandRows; ++row)
    {
        const std::int32_t fromEnd = row <= kBandMiddleRow ? row : kBandRows - row;
        const std::int32_t brightness = fromEnd * 224 / kBandMiddleRow + 0x1f;
        const u32 tint = u32(row) == arena.dword(kBandLight) ? kLitColour : kDimColour;
        const u32 colour = menuwidgets::scaleColour(app, tint, brightness);
        if (row * kRowGap + kBandRowFits <= std::int32_t(arena.dword(kBandBottom)))
            continue;
        const std::int32_t y = row * kRowGap + kBandFirstY;
        const u32 slot = 4 * u32(row);
        const bool toEdge = row > kLastRowWithEnds;
        drawLine(arena, int16At(arena, kUpperLineLeft + slot), y,
                 toEdge ? kScreenRight : int16At(arena, kUpperLineRight + slot), colour, colour);
        drawLine(arena, int16At(arena, kLowerLineLeft + slot), y + 3,
                 toEdge ? kScreenRight : int16At(arena, kLowerLineRight + slot), colour, colour);
    }

    u32 drawn = 0;
    for (std::int32_t row = 0; row < kTopRows; ++row)
    {
        const u32 tint = std::int32_t(arena.dword(kBandLight)) - kTopLightStart == row ? kLitColour : kDimColour;
        const u32 faded = menuwidgets::scaleColour(app, tint, std::int32_t(kTopFade));
        const std::int32_t y = row * kRowGap + kTopFirstY;
        const u32 slot = 4 * u32(row);
        drawLine(arena, 0, y, int16At(arena, kTopUpperRight + slot), tint, faded);
        drawn = drawLine(arena, 0, y + 3, int16At(arena, kTopLowerRight + slot), tint, faded);
    }
    return drawn;
}

namespace
{

/* A screen's own animation, every pass, by the screen's name (0x4a49c0). */
constexpr ArenaString kEffectScreens[] = {
    { 0x53cf78, "showcase" },
    { 0x53cf84, "compare2" },
    { 0x53cf90, "history" },
};

}  // namespace

nfs::u32 frontend::menupointer::drawScreenEffect(App* app)
{
    Arena arena(app);
    const u32 name = loop::currentMenuName(app);
    if (crt::strcmp(arena.app(), name, kEffectScreens[0].address) == 0)
        menuawards::carStatsDraw(app);
    if (crt::strcmp(arena.app(), name, kEffectScreens[1].address) == 0)
        menuawards::carListDraw(app);
    u32 result = crt::strcmp(arena.app(), name, kEffectScreens[2].address);
    if (result == 0)
        result = menuawards::carSpecsDraw(app);
    return result;
}

namespace
{

/* The logo: logo.qfs made a texture (0x4a4390), its four pictures and its
 * glint for the screen shown (0x4a4ba0), all of it drawn (0x4a4c20). */
constexpr ArenaString kLogoStrings[] = {
    { 0x53cf18, "%s%s" },
    { 0x53cf0c, "logo.qfs" },
    { 0x53cf20, "logo" },
};
constexpr const char* kGlintName = "glw0";
constexpr ArenaString kTrackInfoScreen{ 0x53cfa4, "trkinfo" };
constexpr u32 kDisplayFlags = 0x7a3a58;           // byte
constexpr std::uint8_t kNoTranslucency = 0x02;
constexpr u32 kLogoTexture = 0x7a1b94;
constexpr u32 kLogoTextureSize = 0x100;
constexpr u32 kLogoTextureModeNoTranslucency = 3;

}  // namespace

nfs::u32 frontend::menupointer::startLogoTexture(App* app)
{
    Arena arena(app);
    // The path as sprintf makes it, on the host.
    const std::string path =
        crt::host::format(app, kLogoStrings[0].address, arena::Words{kArtFolder, kLogoStrings[1].address});
    const u32 file = draw::host::loadQfsFlags(app, path.c_str(), 0u);
    const u32 shape = frontend::ealibrary::shapeFileFind(app, file, kLogoStrings[2].address);
    const u32 mode = (arena.byte(kDisplayFlags) & kNoTranslucency) != 0 ? kLogoTextureModeNoTranslucency : 0;
    port::shapes::host::texture(app, kLogoTexture, shape, std::int32_t(kLogoTextureSize),
                                                      mode);
    return ea::purgeBlock(app, file);
}

namespace
{

// The four shapes' names, in the game's data (nfs3.exe 0x4a4050).
constexpr u32 kLogoPictureNames[4] = { 0x53cee4, 0x53ceec, 0x53cef4, 0x53cefc };
constexpr u32 kGlintShape = 0x8b7634;
constexpr u32 kLogoPictures = 0x55eb18;
constexpr std::int32_t kLogoPictureCount = 4;
constexpr u32 kMenuShapeFile = 0x559228;

}  // namespace

nfs::u32 frontend::menupointer::loadLogoPictures(App* app)
{
    Arena arena(app);
    const u32 name = loop::currentMenuName(app);
    arena.setDword(kGlintShape, u32(port::shapes::host::shapeNamed(app, kGlintName)));
    // Track info shows the first picture only.
    std::int32_t pictures = kLogoPictureCount;
    if (name != 0 && crt::strcmp(arena.app(), name, kTrackInfoScreen.address) == 0)
        pictures = 1;
    u32 record = 0;
    for (std::int32_t i = 0; i < pictures; ++i)
    {
        const u32 slot = 4 * u32(i);
        const u32 shape = ea::shapeLocated(app, arena.dword(kMenuShapeFile),
                                                                         kLogoPictureNames[i]);
        // (ecx, as the call before left it, handed on: not read.)
        record = u32(port::shapes::host::artTextures(app, shape, 0));
        arena.setDword(kLogoPictures + slot, record);
    }
    return record;
}

namespace
{

/* 0x4a4c20: a logo item (an image, menu::ImageItem) at x, y.  The item's clock (its int16 at
 * +0x46, past its shape) crosses over the four pictures, a whole turn in 0x400 steps.  Every 300
 * passes a glint comes: it spins in from the right, grows over the logo, spinning, and shrinks again,
 * a flash either side of the logo at the height of it. */
constexpr std::int16_t kClockTurn = 0x400;
constexpr std::int16_t kClockStep = 2;
constexpr u32 kGlintCountdown = 0x55eb28;
constexpr u32 kGlintLeft = 0x7a1b98;              // where it stands as it comes in, else 0
constexpr std::int32_t kGlintCycle = 0x12c;
constexpr std::int32_t kInEnd = 0x34;               // its time as it comes in, then grows, then shrinks
constexpr std::int32_t kGrowEnd = 0x52;
constexpr std::int32_t kChangeLength = 0x1e;
constexpr std::int32_t kFlashAt = 0xf;
constexpr u32 kGlintComingY = 0x55ea78;           // int16 for each time, as it comes in
constexpr u32 kBigGlintKey = 0x2d;
constexpr float kBigGlint = 75.0f, kSmallGlint = 8.0f;
constexpr u32 kAdditiveBlend = 0x68;
constexpr u32 kGlintGrowX = 0x46, kGlintShrinkX = 0x47, kGlintY = 0x3c;
constexpr u32 kFlashX = 0x47, kFlashY = 0x39, kFlashNudge = 0x1e;
constexpr std::int32_t kOtherFlashAngle = 0xb4;
constexpr std::int32_t kGrowFlashAngle = 0x1e, kShrinkFlashAngle = 0x37;
// The game's constants, doubles.
constexpr u32 kComingScale = 0x53cfe4, kOneHalf = 0x53cfec, kThirtieth = 0x53cffc;
constexpr u32 kGrowBias = 0x53cff4, kFive = 0x53d004, kShrinkBias = 0x53d024;
constexpr u32 kFlashScale = 0x53d00c, kFifteenth = 0x53d014, kFlashLeast = 0x53d01c;

double gameDouble(const Arena& arena, u32 address)
{
    const std::uint32_t words[2] = { arena.dword(address), arena.dword(address + 4) };
    double value;
    std::memcpy(&value, words, sizeof value);
    return value;
}

u32 floatBits(float value)
{
    u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

struct Logo
{
    Arena& arena;
    u32 x, y;
    u32 picture, nextPicture;
    u32 pictureColour, nextPictureColour;

    void blend(bool additive)
    {
        graphics::sendState(arena.app(), kAdditiveBlend, additive ? 1u : 0u);
    }
    void glint(u32 atX, u32 atY, u32 nudge, std::int32_t angle, float scale)
    {
        port::buttons::turnedShape(
            arena.app(), std::int32_t(arena.dword(kGlintShape)), std::int32_t(atX),
            std::int32_t(atY), std::int32_t(nudge), angle, floatBits(scale));
    }

    void drawPictures()
    {
        port::shapes::host::drawArt(
            arena.app(), std::int32_t(picture), std::int32_t(x), std::int32_t(y), pictureColour);
        if (nextPicture != 0)
        {
            port::shapes::host::drawArt(
                arena.app(), std::int32_t(nextPicture), std::int32_t(x), std::int32_t(y), nextPictureColour);
        }
    }
    void flash(std::int32_t angle, float scale)
    {
                const auto glintByAddress = [&](std::int32_t turn) { glint(kFlashX, kFlashY, kFlashNudge, turn, scale); };
        blend(true);
        glintByAddress(angle);
        glintByAddress(angle + kOtherFlashAngle);
        graphics::stateAnswer(arena.app(), kAdditiveBlend, 0u);
    }
};

}  // namespace

void frontend::menupointer::drawLogo(App* app, u32 item, u32 x, u32 y)
{
    Arena arena(app);
    menu::ImageItem& logoItem = port::record<menu::ImageItem>(app, item);
    const u32 name = loop::currentMenuName(app);

    // The clock goes round.
    const std::uint16_t advanced = std::uint16_t(logoItem.unused46 + kClockStep);
    logoItem.unused46 = std::int16_t(std::int16_t(advanced) >= kClockTurn ? std::uint16_t(0) : advanced);
    const std::int32_t clock = logoItem.unused46;

    // The two pictures it is between, and how far: each as opaque as the other is not.
    const std::int32_t pictureNumber = clock / 256;
    const std::int32_t between = clock % 256;
    Logo logo{ arena, x, y, 0, 0, 0, 0 };
    logo.picture = arena.dword(kLogoPictures + 4 * u32(pictureNumber));
    logoItem.shape = std::int16_t(logo.picture);
    logo.nextPicture = arena.dword(kLogoPictures + 4 * u32((pictureNumber + 1) % kLogoPictureCount));
    logo.pictureColour = (u32(0xff - between) << 24) | 0xffffff;
    logo.nextPictureColour = (u32(between) << 24) | 0xffffff;

    // Track info holds the first picture.
    if (name != 0 && crt::strcmp(arena.app(), name, kTrackInfoScreen.address) == 0)
    {
        logo.picture = arena.dword(kLogoPictures);
        logo.nextPicture = 0;
        logo.pictureColour = 0xffffffff;
        logoItem.shape = std::int16_t(logo.picture);
    }

    const double glintSize =
        frontend::eadisplay::keyStateByte(app, kBigGlintKey) != 0 ? kBigGlint : kSmallGlint;

    // The glint's own clock.
    const u32 countdown = arena.dword(kGlintCountdown);
    arena.setDword(kGlintCountdown, countdown != 0 ? countdown - 1 : u32(kGlintCycle));
    const std::int32_t time = 2 * (kGlintCycle - std::int32_t(arena.dword(kGlintCountdown)));
    const std::int32_t angle = 10 * time;
    arena.setDword(kGlintLeft, 0);

    if (time < kInEnd)
    {
        const double scaled = fp::mul(nfs::Float(time), gameDouble(arena, kComingScale));
        arena.setDword(kGlintLeft, u32(640 - angle));
        const float scale = float(fp::add(scaled, gameDouble(arena, kOneHalf)));
        logo.blend(true);
        logo.glint(arena.dword(kGlintLeft), u32(int16At(arena, kGlintComingY + 2 * u32(time))), 0, angle, scale);
        logo.blend(false);
        logo.drawPictures();
    }
    else if (time - kInEnd < kChangeLength)
    {
        const std::int32_t step = time - kInEnd;
        const double biased = fp::add(glintSize, gameDouble(arena, kGrowBias));
        const double grown = fp::mul(fp::mul(biased, nfs::Float(step)), gameDouble(arena, kThirtieth));
        const float scale = float(fp::add(grown, gameDouble(arena, kFive)));
        logo.blend(true);
        logo.glint(kGlintGrowX, kGlintY, 0, angle, scale);
        logo.blend(false);
        logo.drawPictures();
        if (step > kFlashAt)
        {
            const std::int32_t past = step - kFlashAt;
            const double flashed = fp::mul(fp::mul(nfs::Float(past), gameDouble(arena, kFlashScale)),
                                           gameDouble(arena, kFifteenth));
            logo.flash(past * 25 / kFlashAt + kGrowFlashAngle, float(fp::add(flashed, gameDouble(arena, kFlashLeast))));
        }
    }
    else if (time - kGrowEnd < kChangeLength)
    {
        const std::int32_t step = time - kGrowEnd;
        const double biased = fp::add(glintSize, gameDouble(arena, kShrinkBias));
        const double shrunk = fp::mul(fp::mul(biased, nfs::Float(step)), gameDouble(arena, kThirtieth));
        const float scale = float(fp::sub(glintSize, shrunk));
        logo.blend(true);
        logo.glint(kGlintShrinkX, kGlintY, 0, angle, scale);
        logo.blend(false);
        logo.drawPictures();
        if (step < kFlashAt)
        {
            const double flashed = fp::mul(fp::mul(nfs::Float(step), gameDouble(arena, kFlashScale)),
                                           gameDouble(arena, kFifteenth));
            logo.flash(step * 25 / kFlashAt + kShrinkFlashAngle, float(fp::sub(1.0, flashed)));
        }
    }
    else
    {
        logo.drawPictures();
    }
}

namespace
{

/* ---------------------------------------------------------------------------
 * The network screen's table of players (0x49ae30)
 * ------------------------------------------------------------------------- */

constexpr u32 kMyPlayer = 0x7a2278;               // int16
constexpr u32 kPlayerCount = 0x7a2276;            // int16
constexpr u32 kNetworkKind = 0x7a22e4;            // 0 two machines, else up to eight
constexpr u32 kMachinePlayers = 0x7a227a;         // int16 each: a slot's player, -1 none
constexpr u32 kLobbyLock = 0x55ecb4;
// A player's record, as they all see it.
constexpr u32 kPlayerRecords = 0x79f5f0;
constexpr u32 kPlayerRecordSize = 0x60;
constexpr u32 kRecordSlot = 0x04;
constexpr u32 kRecordReady = 0x08;                // byte
constexpr u32 kRecordName = 0x09;
constexpr u32 kRecordGears = 0x15;                // byte: 0 one line of the language, else the one before
constexpr u32 kRecordCarMake = 0x29;
constexpr u32 kRecordCarModel = 0x39;
constexpr u32 kRecordRed = 0x49, kRecordGreen = 0x4a, kRecordBlue = 0x4b;
constexpr u32 kRecordFlags = 0x50;                // byte
constexpr std::uint8_t kFlagIcon = 0x10;            // an icon instead of its colour
constexpr u32 kIconsDrawn = 0x55e5d0;
constexpr u32 kAllReady = 0x55e5b4;
constexpr u32 kLightOffsets = 0x55e5d4;           // int16: a ready light's place on its row
// The table.
constexpr u32 kFont = 0x12;
constexpr u32 kHeadColour = 0xff649dfd, kRowColour = 0xffffff;
constexpr u32 kAlignLeft = 0, kAlignCentre = 2;
constexpr u32 kHeadName = 0xc3, kHeadCar = 2, kHeadColour2 = 0x24, kHeadGears = 0x25;
constexpr u32 kColumnName = 2, kColumnCar = 0x60, kColumnColourHead = 0xef, kColumnGearsHead = 0x109;
constexpr u32 kColumnSwatch = 0xe9, kColumnSwatchEnd = 0xf8, kColumnGears = 0xff;
constexpr std::int32_t kRowsFromTop = 0x12, kRowHeight = 16, kSwatchBottom = 0xd;
constexpr u32 kSwatchWidth = 0xf, kSwatchHeight = 0xb, kSwatchFrame = 0xff488cfd;
constexpr u32 kNameWidth = 0x5f;
constexpr u32 kTextOpenSlot = 0x27, kTextGears = 0xe1;
constexpr const char* kLobbyStillComing = "...";
constexpr const char* kLobbySpace = " ";

/* A text of the table (the game's, or the row's car made on the host). */
void lobbyText(Arena& arena, const char* text, u32 x, std::int32_t y, u32 align, u32 colour)
{
    port::text::host::menuTextDrawn(arena.app(), text, std::int32_t(x), y, kFont,
                                               std::int32_t(align), colour);
}

/* Line `number` of the language's text (edx, which only a name past the lines reads, 0). */
const char* languageText(Arena& arena, u32 number)
{
    return arena::text(arena.app(), u32(std::int32_t(port::text::host::lineText(arena.app(), std::int32_t(number), 0))));
}

/* A row whose player's details have come. */
void drawPlayerRow(Arena& arena, u32 x, std::int32_t slot, std::int32_t rowY)
{
    const u32 record = kPlayerRecords + kPlayerRecordSize * u32(slot);
    fe::enterLock(arena, arena.dword(kLobbyLock));
    const u32 swatchX = x + kColumnSwatch;
    const u32 swatchY = u32(rowY + 2);
    if ((arena.byte(record + kRecordFlags) & kFlagIcon) != 0)
    {
        frontend::menulists::drawPlayerIcon(arena.app(), swatchX, swatchY);
        arena.setDword(kIconsDrawn, arena.dword(kIconsDrawn) + 1);
    }
    else
    {
        const u32 colour = 0xff000000u | (u32(arena.byte(record + kRecordRed)) << 16)
            | (u32(arena.byte(record + kRecordGreen)) << 8) | arena.byte(record + kRecordBlue);
        port::draw2d::host::gradient(arena.app(), std::int32_t(swatchX), std::int32_t(swatchY),
                                                std::int32_t(x + kColumnSwatchEnd), rowY + kSwatchBottom, colour,
                                                colour);
        port::draw2d::host::outline(arena.app(), std::int32_t(swatchX), std::int32_t(swatchY),
                                               std::int32_t(kSwatchWidth), std::int32_t(kSwatchHeight), kSwatchFrame);
    }
    frontend::menuawards::textDrawFitted(arena.app(), record + kRecordName, x + kColumnName, u32(rowY), kFont,
                                    kAlignLeft, kRowColour, kNameWidth);
    const u32 gears = kTextGears + (arena.byte(record + kRecordGears) == 0 ? 1 : 0);
    lobbyText(arena, languageText(arena, gears), x + kColumnGears, rowY, kAlignLeft, kRowColour);

    // Its car, make and model, a space between them when there is a make.
    std::string car = arena::text(arena.app(), record + kRecordCarMake);
    if (!car.empty())
        car += kLobbySpace;
    car += arena::text(arena.app(), record + kRecordCarModel);
    lobbyText(arena, car.c_str(), x + kColumnCar, rowY, kAlignLeft, kRowColour);
    fe::leaveLock(arena, arena.dword(kLobbyLock));

    // The host, at the top, has no light to show.
    if (slot != 0)
    {
        const std::int32_t lightOffset = int16At(arena, kLightOffsets + 2 * u32(slot));
        frontend::menulists::drawPulsingIcon(arena.app(), u32(arena.byte(record + kRecordReady)), u32(slot),
                                         x + u32(lightOffset), swatchY);
    }
}

}  // namespace

void frontend::menupointer::drawLobbyPlayers(App* app, u32 x, u32 y)
{
    Arena arena(app);
    /* The game's code goes on to ask about a complaint it never has, so the message that
     * would follow it at the end never shows. */
    ea::machineOfPlayerNumber(app, u32(int16At(arena, kMyPlayer)));
    const std::int32_t slots = arena.dword(kNetworkKind) == 0 ? 2 : 8;

    const std::int32_t headY = std::int32_t(y + 2);
    lobbyText(arena, languageText(arena, kHeadName), x + kColumnName, headY, kAlignLeft, kHeadColour);
    lobbyText(arena, languageText(arena, kHeadCar), x + kColumnCar, headY, kAlignLeft, kHeadColour);
    lobbyText(arena, languageText(arena, kHeadColour2), x + kColumnColourHead, headY, kAlignCentre,
              kHeadColour);
    lobbyText(arena, languageText(arena, kHeadGears), x + kColumnGearsHead, headY, kAlignLeft,
              kHeadColour);
    arena.setDword(kIconsDrawn, 0);

    for (std::int32_t slot = 0; slot < slots; ++slot)
    {
        const std::int32_t rowY = std::int16_t(y + kRowsFromTop + kRowHeight * slot);
        const u32 machinePlayer = kMachinePlayers + 2 * u32(slot);
        const u32 recordSlot = kPlayerRecords + kPlayerRecordSize * u32(slot) + kRecordSlot;
        if (std::int16_t(arena.word(machinePlayer)) == -1)
        {
            // Open: a player who has gone is forgotten, under the lock.
            if (u32(slot) == arena.dword(recordSlot))
            {
                fe::enterLock(arena, arena.dword(kLobbyLock));
                if (std::int16_t(arena.word(machinePlayer)) == -1)
                    arena.setDword(recordSlot, 0);
                fe::leaveLock(arena, arena.dword(kLobbyLock));
            }
            lobbyText(arena, languageText(arena, kTextOpenSlot), x + kColumnName, rowY + 1, kAlignLeft,
                      kRowColour);
        }
        else if (u32(slot) != arena.dword(recordSlot))
        {
            // Joined, its details still on their way.
            lobbyText(arena, kLobbyStillComing, x + kColumnName, rowY, kAlignLeft, kRowColour);
        }
        else
        {
            drawPlayerRow(arena, x, slot, rowY);
        }
    }

    /* With others in the game it asks each one's machine, and does nothing with
     * the answer: whether all are ready, kept at 0, is a check that lost its end. */
    arena.setDword(kAllReady, 0);
    if (std::int16_t(arena.word(kPlayerCount)) >= 2)
    {
        for (std::int32_t player = 0; player < std::int16_t(arena.word(kPlayerCount)); ++player)
        {
            ea::machineOfPlayerNumber(app, u32(player));
        }
    }
}

/* ---------------------------------------------------------------------------
 * A pause's end
 * ------------------------------------------------------------------------- */

/* 0x4bc670: what the race's view pass does as a pause ends. */
nfs::u32 frontend::menupointer::endPause(App* app)
{
    Arena arena(app);
    menulists::waitingBindingPutBack(app);  // port: the other machines can end it with the controls' screen open
    menuawards::menuLeave(app);  // the menu no longer up, its dialog closed
    return menustart::resetRaceMouse(app);
}

}
