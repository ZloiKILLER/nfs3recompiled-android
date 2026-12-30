#include "native_frontend_options.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "port.h"
#include "native_aiplan.h"
#include "crt.h"
#include "native_game.h"
#include "game_settings.h"
#include "native_controls_devices.h"
#include "native_controls_input.h"
#include "native_ea_memory.h"
#include "native_frontend.h"
#include "native_frontend_dialogs.h"
#include "native_frontend_glue.h"
#include "native_frontend_loop.h"
#include "native_frontend_menulists.h"
#include "port_buttons.h"
#include "port_dialogs.h"
#include "port_fields.h"
#include "port_loop.h"
#include "port_menus.h"
#include "port_shapes.h"
#include "port_snd_stream_calls.h"
#include "port_snd_voices.h"
#include "port_sound_effects.h"
#include "port_sound_music.h"
#include "port_sound_racesetup.h"
#include "port_text.h"
#include "screen_shapes.h"
#include "native_graphics.h"
#include <SDL3/SDL.h>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
#include "native_arena.h"

namespace nfs3hp
{

// nfs3hp_main.cpp: the port's control set over the game's defaults, one player's
// or split screen's; whether it laid it.
bool controlsReset(nfs::App* app, bool splitScreen);

namespace
{

/* The game's float operations on plain values: fild, the single-precision sum, difference and
 * product (fp::), what jb and ja read after fcom, and the truncation of 0x4dfd56 and fistp. */
struct FloatMath
{
    explicit FloatMath(fe::Arena& arena) : m_guest(arena) {}

    static nfs::Float integer(std::int32_t value) { return nfs::Float(nfs::s32(value)); }
    nfs::Float load(nfs::u32 address) const { return nfs::Float(m_guest.floatAt(address)); }
    nfs::Float add(const nfs::Float& a, const nfs::Float& b) { return fp::add(a, b); }
    nfs::Float sub(const nfs::Float& a, const nfs::Float& b) { return fp::sub(a, b); }
    nfs::Float mul(const nfs::Float& a, const nfs::Float& b) { return fp::mul(a, b); }
    bool above(const nfs::Float& a, const nfs::Float& b) { return a > b; }
    bool below(const nfs::Float& a, const nfs::Float& b) { return !(a >= b); }  // or unordered
    std::int32_t truncated(const nfs::Float& value)
    {
        const double chopped = crt::chop(m_guest.app(), double(value));
        return fp::toInteger<nfs::s32>(chopped);
    }

private:
    fe::Arena& m_guest;
};

}  // namespace
}  // namespace nfs3hp

/* The options screens, decompiled: where the player sets the sound, the keys,
 * the controllers and the graphics, before a race or, most of them, from a
 * race's pause screens.
 *
 *   options    MENUS/OPTIONS.MNU, the screen the others are reached from;
 *   audio      AUDIO.MNU (psaudio in a race): the five volumes, sliders;
 *   audfeed    the audio feed: three keys, for the time, the position and
 *              the speed in a race;
 *   funkeys    the function keys, and hardkeys, the fixed ones: lines of
 *              text, placed in rows;
 *   control1   the controllers: a reset to their defaults, and the way to
 *              force feedback and the dead zones;
 *   deadzone   (psdeadz) a controller's axes, each a slider with two ends;
 *   force      (psforce) force feedback, six sliders;
 *   graphics   the screen mode and the car's shading; advgrph, the rest.
 *
 * Each is a row of the handler table at 0x555c48 -- as the screen opens, as it
 * closes, on every pass of the menu loop -- and an item can be handed a key
 * handler (+0x30), a drawing one (+0x2c), a click (+0x64) or, a slider, a
 * function its moves go to (+0x78).  Those are here too, and the few functions
 * only these screens call.
 *
 * The settings stay in arena memory where the rest of the game reads them.
 * A screen keeps a copy of them as it opens, and its Cancel button puts the
 * copy back as it closes.  The widgets -- buttons, lists, sliders -- are the
 * menus' own (port_buttons, port_fields, native_frontend_glue).
 *
 * Each function a typed C++ function in frontend::options (native_frontend_options.h), its handlers
 * run through their IDs (menu_handlers_screens1.cpp) and handed to items and sliders as IDs
 * (menu::id).  It calls the other menu functions and the libraries' typed cores as C++.  Where several of the game's functions share
 * a body, the body stays a helper and each has a function of its own. */
namespace nfs3hp
{

namespace
{

using fe::Arena;
using fe::ArenaString;
using fe::Item;
using App = nfs::App;
using nfs::u32;

/* ---------------------------------------------------------------------------
 * What the screens share
 * ------------------------------------------------------------------------- */

/* An item's record, a slider's, and a screen's. */
menu::Item& itemAt(App* app, u32 item)
{
    return port::record<menu::Item>(app, item);
}

menu::SliderItem& sliderAt(App* app, u32 item)
{
    return port::record<menu::SliderItem>(app, item);
}

menu::Screen& screenAt(App* app, u32 screen)
{
    return port::record<menu::Screen>(app, screen);
}

constexpr nfs::u32 kInRace = 0x559234;          // the menus are a race's pause screens
// The rows a screen's items stand in, by their ypos: x and y, int16 every four
// bytes (see native_frontend_main.cpp).
constexpr nfs::u32 kRowX = 0x559c6c;
constexpr nfs::u32 kRowY = 0x559c94;

constexpr std::uint16_t kKeyEnter = 0x0d;

// The game's.
constexpr std::uint32_t kFloat0_6 = 0x3f19999a;    // 0.6f

/* A screen's selected item: its index from the screen's first, in the table
 * of items. */
nfs::u32 selectedItem(const Arena& arena, nfs::u32 menu)
{
    const menu::Screen& screen = screenAt(arena.app(), menu);
    return menu::kItems + menu::kItemSize * nfs::u32(screen.firstItem + screen.selected);
}

/* As a screen closes: whether its selected item is the button `codelink`, the
 * one that left it. */
bool leftBy(Arena& arena, nfs::u32 menu, const ArenaString& codelink)
{
    const menu::Item& item = itemAt(arena.app(), selectedItem(arena, menu));
    return item.type == menu::kButton && item.codelink != 0
           && port::menus::host::codelinkNames(arena.app(), arena::text(arena.app(), item.codelink), codelink.text);
}

bool inRace(const Arena& arena)
{
    return arena.dword(kInRace) != 0;
}

bool networkRace(const Arena& arena)
{
    return std::int32_t(gameSettings(arena).playMode) > 1;
}

/* Greyed out and hidden, the state and flags bytes as one word. */
void greyAndHide(Arena& arena, Item item)
{
    menu::Item& record = itemAt(arena.app(), item.address());
    record.setStateWord(std::uint16_t(record.stateWord() | menu::kGreyedAndHiddenWord));
}

void showAgain(Arena& arena, Item item)
{
    menu::Item& record = itemAt(arena.app(), item.address());
    record.setStateWord(std::uint16_t(record.stateWord() & ~menu::kGreyedAndHiddenWord));
}

/* `count` dwords from `from` to `to`, as rep movsd copies them. */
void copyDwords(Arena& arena, nfs::u32 to, nfs::u32 from, std::uint32_t count)
{
    arena.copyDwords(to, from, count);
}

/* A key for an item, handed on to the widget's own handler: eax the item, edx
 * the screen, ebx the key, as the menu loop hands them.  A button's, a cascade's and a list's
 * (menu::id::buttonKey, cascadeKey, dropListKey, the only ones handed here), through their dispatch
 * (menu_handlers.h). */
nfs::u32 passKey(Arena& arena, nfs::u32 handler, nfs::u32 item, nfs::u32 menu, std::uint16_t key)
{
    const nfs::u32 widened = nfs::u32(std::int32_t(std::int16_t(key)));
    return menu::onKey(arena.app(), handler, item, menu, widened);
}

/* A slider's value, as 0x46c9b0 gives it. */
nfs::Float readSliderValue(Arena& arena, nfs::u32 item, nfs::u32 end)
{
    return frontend::glue::sliderValue(arena.app(), item, end);
}

/* A float as the dword pushed for it. */
nfs::u32 floatBits(float value)
{
    nfs::u32 bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* A slider set to the float `value` (a two-axis one's end `end`), which 0x46c950 takes pushed. */
void setSliderValue(Arena& arena, nfs::u32 item, float value, nfs::u32 end)
{
    port::fields::sliderSetValueOf(arena.app(), item, floatBits(value), end);
}

/* The function a slider's moves go to (its ID), 0 for none. */
void setSliderOnMove(Arena& arena, nfs::u32 item, nfs::u32 function)
{
    frontend::glue::sliderSetOnMove(arena.app(), item, function);
}

/* The screen behind dimmed for a race's pause screen, by the shade the game's code pushes (the dimming
 * puts a race's own there). */
void dimBehind(Arena& arena)
{
    nfs::u32 shade = kFloat0_6;
    port::text::host::dimmed(arena.app(), shade);
}

/* Whether an item is shown (the 0xf the game's code hands it in edx it does not read). */
nfs::u32 itemShown(Arena& arena, nfs::u32 item)
{
    return frontend::loop::shownNow(arena.app(), item);
}

/* `count` bytes from `from` to `to`, memmove's. */
void copyBytes(Arena& arena, nfs::u32 to, nfs::u32 from, nfs::u32 count)
{
    ea::moveMemory(arena.app(), to, from, count);
}

/* The x87's compare and what je reads after it: equal, or unordered. */
bool same(Arena& arena, const nfs::Float& a, const nfs::Float& b)
{
    return !(a < b) && !(a > b);
}

/* The credits button of a screen, greyed out in a race over a network. */
void greyCreditsInNetworkRace(Arena& arena, nfs::u32 menu, const ArenaString& credits)
{
    if (Item item = fe::findItem(arena, menu, credits))
    {
        if (networkRace(arena))
            item.setDisabled(true);
    }
}

/* ---------------------------------------------------------------------------
 * options
 * ------------------------------------------------------------------------- */

constexpr ArenaString kAudioButton{ 0x5389ec, "AudioB" };
constexpr ArenaString kLoadButton{ 0x5389f4, "LOAD" };
constexpr ArenaString kOptionsCredits{ 0x537d8c, "credits" };

}  // namespace

/* 0x442aa0, options as it opens: no sound screen without sound, and in a
 * race over a network neither loading nor the credits. */
nfs::u32 frontend::options::onOptionsEnter(App* app, u32 menu)
{
    Arena arena(app);
    if (Item audio = fe::findItem(arena, menu, kAudioButton))
    {
        if (gameSettings(arena).installIsRemote != 0)
            audio.setDisabled(true);
    }
    if (Item load = fe::findItem(arena, menu, kLoadButton))
    {
        if (networkRace(arena))
            greyAndHide(arena, load);
    }
    greyCreditsInNetworkRace(arena, menu, kOptionsCredits);
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * audfeed: the audio feed's keys
 * ------------------------------------------------------------------------- */

/* Three keys, one of ten each (0 to 9), never two on the same: the time's,
 * the position's and the speed's.  A button and a list for each, B and C. */
constexpr std::int32_t kFeedKeys = 10;
// What they were as the screen opened, for its Cancel.
constexpr nfs::u32 kFeedTimeKept = 0x5f3914;
constexpr nfs::u32 kFeedPositionKept = 0x5f3910;
constexpr nfs::u32 kFeedSpeedKept = 0x5f3918;

constexpr ArenaString kFeedCredits{ 0x537494, "credits" };
constexpr ArenaString kFeedTimeButton{ 0x53749c, "AF_BFEEDTIME" };
constexpr ArenaString kFeedTimeList{ 0x5374ac, "AF_CFEEDTIME" };
constexpr ArenaString kFeedPositionButton{ 0x5374bc, "AF_BPOSITION" };
constexpr ArenaString kFeedPositionList{ 0x5374cc, "AF_CPOSITION" };
constexpr ArenaString kFeedSpeedButton{ 0x5374dc, "AF_BSPEED" };
constexpr ArenaString kFeedSpeedList{ 0x5374e8, "AF_CSPEED" };
constexpr ArenaString kFeedCancel{ 0x5374f4, "CANCEL_AUDFEED_OPTIONS" };

/* A feed's key moved on, round from 9 to 0, until no other feed has it. */
void moveOff(nfs::u32& feed, const nfs::u32& other1, const nfs::u32& other2)
{
    while (feed == other1 || feed == other2)
    {
        const std::int32_t next = std::int32_t(feed) + 1;
        feed = nfs::u32(next);
        if (next > kFeedKeys - 1)
            feed = 0;
    }
}

}  // namespace

/* 0x437250: the three feeds on keys of their own, the time first. */
nfs::u32 frontend::options::separateFeeds(App* app)
{
    Arena arena(app);
    nfs::u32* const feeds = gameSettings(arena).feedKeys;
    moveOff(feeds[0], feeds[1], feeds[2]);
    moveOff(feeds[1], feeds[0], feeds[2]);
    moveOff(feeds[2], feeds[0], feeds[1]);
    return gameSettings(arena).feedKeys[2];
}

namespace
{

/* 0x437300, 0x437390, 0x437420: a feed's button.  Enter moves it to the
 * next key, and on until no other feed has that one. */
nfs::u32 onFeedButtonKey(Arena& arena, nfs::u32 item, nfs::u32 menu, std::uint16_t key, const nfs::u32& feed,
                           const nfs::u32& other1, const nfs::u32& other2)
{
    if (key != kKeyEnter)
        return passKey(arena, menu::id::buttonKey, item, menu, key);
    nfs::u32 result;
    do
        result = passKey(arena, menu::id::buttonKey, item, menu, key);
    while (feed == other1 || feed == other2);
    return result;
}

/* 0x437350, 0x4373e0, 0x437470: a feed's list.  A key another feed has
 * is not taken: the feed stays where it was. */
nfs::u32 onFeedListKey(Arena& arena, nfs::u32 item, nfs::u32 menu, std::uint16_t key, nfs::u32& feed,
                         const nfs::u32& other1, const nfs::u32& other2)
{
    const nfs::u32 was = feed;
    const nfs::u32 result = passKey(arena, menu::id::cascadeKey, item, menu, key);
    const nfs::u32 now = feed;
    if (was != now && (now == other1 || now == other2))
        feed = was;
    return result;
}

}  // namespace

/* 0x4374b0, audfeed as it opens: the feeds kept for Cancel, each item its
 * key handler. */
nfs::u32 frontend::options::onFeedEnter(App* app, u32 menu)
{
    Arena arena(app);
    arena.setDword(kFeedTimeKept, gameSettings(arena).feedKeys[0]);
    arena.setDword(kFeedSpeedKept, gameSettings(arena).feedKeys[2]);
    arena.setDword(kFeedPositionKept, gameSettings(arena).feedKeys[1]);
    greyCreditsInNetworkRace(arena, menu, kFeedCredits);
    const struct
    {
        const ArenaString& codelink;
        menu::ItemKeyId handler;
    } items[] = {
        { kFeedTimeButton, menu::id::feedTimeButtonKey },         { kFeedTimeList, menu::id::feedTimeListKey },
        { kFeedPositionButton, menu::id::feedPositionButtonKey }, { kFeedPositionList, menu::id::feedPositionListKey },
        { kFeedSpeedButton, menu::id::feedSpeedButtonKey },       { kFeedSpeedList, menu::id::feedSpeedListKey },
    };
    for (const auto& entry : items)
    {
        if (Item item = fe::findItem(arena, menu, entry.codelink))
            itemAt(app, item.address()).onKey = entry.handler;
    }
    return 0;
}

/* 0x437590, audfeed as it closes: Cancel puts the feeds back; anything else
 * keeps them, on keys of their own. */
nfs::u32 frontend::options::onFeedExit(App* app, u32 menu)
{
    Arena arena(app);
    if (leftBy(arena, menu, kFeedCancel))
    {
        gameSettings(arena).feedKeys[0] = arena.dword(kFeedTimeKept);
        gameSettings(arena).feedKeys[2] = arena.dword(kFeedSpeedKept);
        gameSettings(arena).feedKeys[1] = arena.dword(kFeedPositionKept);
        return 0;
    }
    frontend::options::separateFeeds(app);
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * funkeys and hardkeys
 * ------------------------------------------------------------------------- */

constexpr ArenaString kKeysCredits{ 0x537494, "credits" };
/* Their lines of text, each placed by a row: the first by the ninth, a little
 * further right, the others by the first eight. */
constexpr ArenaString kKeyTexts[] = {
    { 0x53750c, "FUNTXT_1" },  { 0x537518, "FUNTXT_2" }, { 0x537524, "FUNTXT_3" },
    { 0x537530, "FUNTXT_4" },  { 0x53753c, "FUNTXT_56" }, { 0x537548, "FUNTXT_7" },
    { 0x537554, "FUNTXT_8" },  { 0x537560, "FUNTXT_9" }, { 0x53756c, "FUNTXT_10" },
};
constexpr std::uint32_t kFirstKeyTextRow = 8;
constexpr std::uint16_t kFirstKeyTextIndent = 0x9c;
constexpr std::uint16_t kKeyTextIndent = 0x96;
// Set as these screens open (the menu loop's kFadeIn).
constexpr nfs::u32 kFadeIn = 0x559c68;

/* 0x437600 (funkeys) and 0x4377d0 (hardkeys), alike as they open: the
 * lines of text placed in rows. */
nfs::u32 onKeysEnter(Arena& arena, nfs::u32 menu)
{
    arena.setDword(kFadeIn, 1);
    greyCreditsInNetworkRace(arena, menu, kKeysCredits);
    for (std::uint32_t i = 0; i < std::size(kKeyTexts); ++i)
    {
        if (Item text = fe::findItem(arena, menu, kKeyTexts[i]))
        {
            const std::uint32_t row = i == 0 ? kFirstKeyTextRow : i - 1;
            const std::uint16_t indent = i == 0 ? kFirstKeyTextIndent : kKeyTextIndent;
            menu::Item& placed = itemAt(arena.app(), text.address());
            placed.x = std::int16_t(arena.word(kRowX + 4 * row) + indent);
            placed.y = std::int16_t(arena.word(kRowY + 4 * row));
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * audio
 * ------------------------------------------------------------------------- */

/* The sound's settings: sixteen dwords from 0x6fbbd0, kept whole as the screen
 * opens.  The volumes are 0 to 127; a slider shows them from 0 to 1. */
constexpr std::uint32_t kSoundSettingsDwords = 16;
// A race's own effects and engine volumes, what its pause screen moves.
constexpr nfs::u32 kRaceEffectsVolume = 0x552920;
constexpr nfs::u32 kRaceEngineVolume = 0x552924;
// Byte: the race's volumes go back to the settings as the screen closes.
constexpr nfs::u32 kRaceVolumesToSettings = 0x552909;
// Byte: the race's music is playing.
constexpr nfs::u32 kRaceMusicPlaying = 0x55e890;
// Word: cleared when the sound has no 3D.
constexpr nfs::u32 kSound3d = 0x55636a;

// What the screen keeps as it opens.
constexpr nfs::u32 kSoundSettingsKept = 0x5f3920;
constexpr nfs::u32 kSoundSetupKept = 0x5f3970;
constexpr nfs::u32 kSoundOutputKept = 0x5f3968;
constexpr nfs::u32 kSetting1ecKept = 0x5f3964;
constexpr nfs::u32 kRaceEffectsKept = 0x5f3960;
constexpr nfs::u32 kRaceEngineKept = 0x5f396c;
// Set when the output changed, to apply kSoundSetting1ec as the screen closes.
constexpr nfs::u32 kOutputChanged = 0x554f34;

/* The five sliders, their items found as the screen opens, and for each
 * whether it is held selected: while one is, the music plays at the volume it
 * moves, or an effect does. */
constexpr nfs::u32 kMenuMusicSlider = 0x554f3c;
constexpr nfs::u32 kRaceMusicSlider = 0x554f40;
constexpr nfs::u32 kEffectsSlider = 0x554f44;
constexpr nfs::u32 kEngineSlider = 0x554f48;
constexpr nfs::u32 kSpeechSlider = 0x554f4c;
constexpr nfs::u32 kMenuMusicHeld = 0x554f24;
constexpr nfs::u32 kRaceMusicHeld = 0x554f20;
constexpr nfs::u32 kEffectsHeld = 0x554f28;
constexpr nfs::u32 kEngineHeld = 0x554f2c;
constexpr nfs::u32 kSpeechHeld = 0x554f30;
// The effect playing for a slider, 0 for none.
constexpr nfs::u32 kSample = 0x554f38;

// EA's SND library and the game's sound.
constexpr nfs::u32 kEffectsBank = 0x571124;
constexpr std::uint32_t kSliderEffect = 7;
constexpr std::uint8_t kSliderEffectPitch = 0x40;
constexpr std::uint32_t kMusicStream = 0xa;
constexpr std::uint32_t kMenuMusicStream = 1;

/* The music after a change of setting `setting` (`menuBack` the menus' tune back), port_sound_music.cpp's
 * core as C++. */
void applySound(Arena& arena, nfs::u32 setting, nfs::u32 menuBack)
{
    port::musicAfterSettingOf(arena.app(), setting, menuBack);
}
constexpr std::uint32_t kSoundRestartedText = 0x1e6;

// Around the sound's restart: the window taken, the picture flipped (by address).

constexpr double kVolumeToSlider = 1.0 / 127.0;    // the double at 0x537600
constexpr double kSliderToVolume = 127.0;          // at 0x537578 and after

constexpr ArenaString kAudioCredits{ 0x5375a0, "credits" };
constexpr ArenaString kMenuMusicCodelink{ 0x5375a8, "ASLD_MENUMUSIC" };
constexpr ArenaString kRaceMusicCodelink{ 0x5375b8, "ASLD_RACEMUSIC" };
constexpr ArenaString kEffectsCodelink{ 0x5375c8, "ASLD_SOUNDFX" };
constexpr ArenaString kEngineCodelink{ 0x5375d8, "ASLD_ENGINEVOLUME" };
constexpr ArenaString kSpeechCodelink{ 0x5375ec, "ASLD_SPEECHVOLUME" };
constexpr ArenaString kAudioCancel{ 0x537608, "CANCEL_AUDIO_OPTIONS" };

/* A dword of the arena's that is not in the settings, where a helper takes either. */
nfs::u32& arenaDword(const Arena& arena, nfs::u32 address)
{
    return *&arena.app()->getMemory<nfs::u32>(address);
}

/* The music's stream (SNDstreamautovol): its voice to `volume` over `ticks`. */
void streamVolume(Arena& arena, nfs::u32 ticks, nfs::u32 volume)
{
    port::stream::fadeStream(arena.app(), std::int32_t(ticks),
                                                   std::int32_t(volume));
}

/* A volume slider found, kept, drawn by the screen's own function, set to the
 * volume and told where its moves go. */
void setUpVolumeSlider(Arena& arena, nfs::u32 menu, const ArenaString& codelink, nfs::u32 slot,
                       const nfs::u32& volume, menu::SliderMovedId moved)
{
    const nfs::u32 item = fe::findItem(arena, menu, codelink).address();
    arena.setDword(slot, item);
    if (item == 0)
        return;
    itemAt(arena.app(), item).onDraw = menu::id::volumeSliderDraw;
    FloatMath x87(arena);
    const float value =
        float(x87.mul(FloatMath::integer(std::int32_t(volume)), nfs::Float(kVolumeToSlider)));
    setSliderOnMove(arena, item, moved);
    setSliderValue(arena, arena.dword(slot), value, 0);
}

}  // namespace

/* 0x437e00, audio as it opens (psaudio too): the settings kept, the sliders
 * set to the volumes. */
nfs::u32 frontend::options::onAudioEnter(App* app, u32 menu)
{
    Arena arena(app);
    if (menu == 0)
        return 0;
    if (inRace(arena))
        dimBehind(arena);
    if (ea::threeDSoundAvailable(arena.app()) == 0)
        arena.setWord(kSound3d, 0);
    if (!inRace(arena))
        greyCreditsInNetworkRace(arena, menu, kAudioCredits);

    arena.setDword(kSoundSetupKept, gameSettings(arena).soundSetup);
    arena.setDword(kRaceMusicHeld, 0);
    arena.setDword(kMenuMusicHeld, 0);
    arena.setDword(kEffectsHeld, 0);
    arena.setDword(kSoundOutputKept, gameSettings(arena).musicMode);
    arena.setDword(kEngineHeld, 0);
    arena.setDword(kSetting1ecKept, gameSettings(arena).menuMusicAsked);
    arena.setDword(kSpeechHeld, 0);
    arena.setDword(kSample, 0);

    setUpVolumeSlider(arena, menu, kMenuMusicCodelink, kMenuMusicSlider, gameSettings(arena).menuMusicVolume,
                      menu::id::menuMusicMoved);
    setUpVolumeSlider(arena, menu, kRaceMusicCodelink, kRaceMusicSlider, gameSettings(arena).raceMusicVolume,
                      menu::id::raceMusicMoved);
    setUpVolumeSlider(arena, menu, kEffectsCodelink, kEffectsSlider,
                      inRace(arena) ? arenaDword(arena, kRaceEffectsVolume) : gameSettings(arena).effectsVolume,
                      menu::id::effectsVolumeMoved);
    setUpVolumeSlider(arena, menu, kEngineCodelink, kEngineSlider,
                      inRace(arena) ? arenaDword(arena, kRaceEngineVolume) : gameSettings(arena).engineVolume,
                      menu::id::engineVolumeMoved);
    setUpVolumeSlider(arena, menu, kSpeechCodelink, kSpeechSlider, gameSettings(arena).speechVolume,
                      menu::id::speechVolumeMoved);

    if (!inRace(arena))
        streamVolume(arena, kMenuMusicStream, gameSettings(arena).menuMusicVolume);
    arena.setDword(kRaceEngineKept, arena.dword(kRaceEngineVolume));
    copyDwords(arena, kSoundSettingsKept, SETTINGS_ADDRESS(unknown090), kSoundSettingsDwords);
    arena.setDword(kRaceEffectsKept, arena.dword(kRaceEffectsVolume));
    return 0;
}

namespace
{

/* Fades the effect a slider plays, if any, and forgets it. */
void stopSample(Arena& arena)
{
    port::fadeSound(arena.app(), arena.dword(kSample), 5, -1);
    arena.setDword(kSample, 0);
}

/* The output's change applied, if there was one, outside a race. */
void applyOutputChange(Arena& arena)
{
    if (!inRace(arena) && arena.dword(kOutputChanged) != 0)
    {
        arena.setDword(kOutputChanged, 0);
        applySound(arena, gameSettings(arena).menuMusicAsked, 1);
    }
}

}  // namespace

/* 0x438070, audio as it closes.  In a race the race's own volumes go back
 * to the settings, and its music starts if it was turned up from nothing.
 * Cancel puts back what the screen kept. */
nfs::u32 frontend::options::onAudioExit(App* app, u32 menu)
{
    Arena arena(app);
    if (leftBy(arena, menu, kAudioCancel))
    {
        // port: before the music is set to the settings' volume, or started at it; the code did this last.
        arena.setDword(kRaceEffectsVolume, arena.dword(kRaceEffectsKept));
        arena.setDword(kRaceEngineVolume, arena.dword(kRaceEngineKept));
        copyDwords(arena, SETTINGS_ADDRESS(unknown090), kSoundSettingsKept, kSoundSettingsDwords);
    }
    if (!inRace(arena))
        streamVolume(arena, kMusicStream, gameSettings(arena).menuMusicVolume);
    for (const nfs::u32 cleared : { kRaceMusicSlider, kEffectsSlider, kEngineSlider, kSpeechSlider, kRaceMusicHeld,
                                      kMenuMusicHeld, kEffectsHeld, kEngineHeld, kSpeechHeld, kMenuMusicSlider })
        arena.setDword(cleared, 0);

    if (inRace(arena))
    {
        if (arena.byte(kRaceVolumesToSettings) != 0)
        {
            gameSettings(arena).effectsVolume = arena.dword(kRaceEffectsVolume);
            gameSettings(arena).engineVolume = arena.dword(kRaceEngineVolume);
        }
        if (arena.byte(kRaceMusicPlaying) == 0)
        {
            const nfs::u32 volume = gameSettings(arena).raceMusicVolume;
            if (volume != 0)
            {
                const nfs::u32 otherForm = std::int32_t(gameSettings(arena).musicMode) > 2 ? 1 : 0;
                port::raceMusicStarted(app, gameSettings(arena).track, volume,
                                                                    otherForm);
                arena.setByte(kRaceMusicPlaying, 1);
            }
        }
    }

    stopSample(arena);
    applyOutputChange(arena);
    return 0;
}

/* 0x438260, audio on every pass: a change of the setup starts the sound
 * over, a message up meanwhile; the output and the other setting are applied
 * as they change. */
nfs::u32 frontend::options::onAudioFrame(App* app)
{
    Arena arena(app);
    if (arena.dword(kSoundSetupKept) != gameSettings(arena).soundSetup)
    {
        arena.setDword(kSoundSetupKept, gameSettings(arena).soundSetup);
        fe::messageBox(arena, kSoundRestartedText);
        // The message drawn once before the sound stops, the screen under it.
        frontend::dialogs::fadedIn(app);
        graphics::windowTakenAndCleared(app);
        const nfs::u32 menu = port::loop::currentMenuOf(app);
        port::loop::drawItemsOf(app, menu);
        if (port::dialogs::dialogShownOf(app) != 0)
            port::dialogs::dialogPassOf(app);
        graphics::flipAndWait(app);
        port::musicStopped(app);
        port::musicStreamEndOf(app);
        port::banksRemoveOf(app);
        port::soundExitFrom(app);
        aiplan::restartLibrary(arena.app(), gameSettings(arena).soundSetup, 1);
        port::raceBankLoadOf(app);
        port::musicStreamMade(app);
        applySound(arena, gameSettings(arena).menuMusicAsked, 1);
        port::dialogs::closeDialogOf(app);
    }
    const nfs::u32 output = gameSettings(arena).musicMode;
    if (output != arena.dword(kSoundOutputKept))
    {
        arena.setDword(kSoundOutputKept, output);
        applySound(arena, output, 0);
        arena.setDword(kOutputChanged, 1);
    }
    const nfs::u32 setting = gameSettings(arena).menuMusicAsked;
    if (setting != arena.dword(kSetting1ecKept))
    {
        arena.setDword(kSetting1ecKept, setting);
        applySound(arena, setting, 1);
    }
    return 0;
}

namespace
{

/* 0x437990 and the four after it: a volume slider moved, its value back to
 * 0..127, cut towards zero.  The effects' and the engine's are the race's own
 * in a race. */
nfs::u32 onVolumeMoved(Arena& arena, nfs::u32 item, nfs::u32* volume, nfs::u32* raceVolume)
{
    nfs::Float value = readSliderValue(arena, item, 0);
    if (raceVolume != nullptr)
    {
        value = nfs::Float(float(value));   // kept as a float first: fstp dword, fld dword
        if (inRace(arena))
            volume = raceVolume;
    }
    FloatMath x87(arena);
    *volume = nfs::u32(x87.truncated(x87.mul(value, nfs::Float(kSliderToVolume))));
    // eax as the slider's value leaves it: the slider, which its code keeps there.
    return item;
}

}  // namespace

/* 0x437a90, a volume slider drawn.  Selected, it plays at its volume: the
 * music sliders the music, the others an effect, started the first time. */
nfs::u32 frontend::options::onVolumeSliderDraw(App* app, u32 item, u32 selected)
{
    Arena arena(app);
    // By address, and the slider's drawing below: the function leaves edx as these calls hand it.
    if (frontend::loop::shownNow(arena.app(), item) == 0)
        return 0;
    if (selected != 0)
    {
        if (item == arena.dword(kMenuMusicSlider) || item == arena.dword(kRaceMusicSlider))
        {
            const bool menuMusic = item == arena.dword(kMenuMusicSlider);
            const nfs::u32 held = menuMusic ? kMenuMusicHeld : kRaceMusicHeld;
            if (arena.dword(held) == 0)
            {
                if (!inRace(arena))
                    stopSample(arena);
                arena.setDword(held, 1);
            }
            if (!inRace(arena))
                streamVolume(arena, kMusicStream,
                             menuMusic ? gameSettings(arena).menuMusicVolume : gameSettings(arena).raceMusicVolume);
        }
        else
        {
            struct Effect
            {
                nfs::u32 slider;
                nfs::u32 held;
                nfs::u32 GameSettings::* volume;
            };
            const Effect effects[] = {
                { kEffectsSlider, kEffectsHeld, &GameSettings::effectsVolume },
                { kEngineSlider, kEngineHeld, &GameSettings::engineVolume },
                { kSpeechSlider, kSpeechHeld, &GameSettings::speechVolume },
            };
            for (const Effect& effect : effects)
            {
                if (item != arena.dword(effect.slider))
                    continue;
                if (arena.dword(effect.held) == 0)
                {
                    if (!inRace(arena))
                        streamVolume(arena, kMusicStream, gameSettings(arena).raceMusicVolume);
                    arena.setDword(effect.held, 1);
                    // The effect: bank, number, volume, pan 0 (ebx), pitch kSliderEffectPitch (pushed).
                    if (!inRace(arena) && arena.dword(kSample) == 0)
                        arena.setDword(kSample, nfs::u32(port::bankEffect(
                                                    app, std::int32_t(arena.dword(kEffectsBank)),
                                                    std::int32_t(kSliderEffect),
                                                    std::int32_t(gameSettings(arena).*effect.volume), 0u,
                                                    kSliderEffectPitch)));
                }
                if (!inRace(arena) && arena.dword(kSample) != 0)
                {
                    port::setVolume(app, arena.dword(kSample),
                                                          std::int32_t(gameSettings(arena).*effect.volume));
                }
                break;
            }
        }
    }
    else
    {
        for (const auto& slider : { std::pair<nfs::u32, nfs::u32>{ kMenuMusicSlider, kMenuMusicHeld },
                                    { kRaceMusicSlider, kRaceMusicHeld },
                                    { kEffectsSlider, kEffectsHeld },
                                    { kEngineSlider, kEngineHeld },
                                    { kSpeechSlider, kSpeechHeld } })
        {
            if (item == arena.dword(slider.first))
            {
                arena.setDword(slider.second, 0);
                break;
            }
        }
    }
    // None held: the menu's music at its own volume, the effect let go.
    if (arena.dword(kMenuMusicHeld) == 0 && arena.dword(kRaceMusicHeld) == 0 && arena.dword(kEffectsHeld) == 0
        && arena.dword(kEngineHeld) == 0 && arena.dword(kSpeechHeld) == 0 && !inRace(arena))
    {
        streamVolume(arena, kMusicStream, gameSettings(arena).menuMusicVolume);
        stopSample(arena);
    }
    return nfs::u32(port::fields::sliderDrawOf(arena.app(), item, selected));
}

namespace
{

/* ---------------------------------------------------------------------------
 * control1: the controllers
 * ------------------------------------------------------------------------- */

/* The controllers' records, 0x88 bytes each from 0x6fc970: the first dword
 * its kind (0 none), a bit for each of its eight axes, and each axis's two
 * ends, ints from 0 to 100. */
constexpr nfs::u32 kControllerSize = 0x88;
constexpr std::uint32_t kAxes = 8;
constexpr std::uint8_t kHasForceFeedback = 0x08;   // in the first byte

/* The players' controls (0x4904d0): one player's 0x34 bytes at 0x6fd240,
 * or both players' from 0x6fd20c; as the screen opens 0x68 bytes from there
 * are kept. */
constexpr nfs::u32 kControlsKept = 0x5f3cd0;
constexpr std::uint32_t kControlsBytes = 0x68;
constexpr std::uint32_t kOnePlayersControls = 0x34;
// Set by Cancel's Enter: the kept controls go back as the screen closes.
constexpr nfs::u32 kControlsCancelled = 0x5f3da4;

// The pictures of the controllers, joys.qfs, loaded into the frontend's art
// for as long as their twelve shapes are found by name, jy01 to jy12.
constexpr nfs::u32 kFrontendArt = 0x559228;
constexpr nfs::u32 kArtFolder = 0x7a2db4;
constexpr nfs::u32 kJoyShapes = 0x5f3d38;       // int16 each
constexpr std::uint32_t kJoyShapeCount = 12;

constexpr ArenaString kControlsCancel{ 0x53778c, "cancel" };
constexpr ArenaString kJoysFile{ 0x537794, "joys.qfs" };
constexpr ArenaString kPathFormat{ 0x5377a0, "%s%s" };
constexpr ArenaString kJoyShapeFormat{ 0x5377a8, "jy%2d" };
constexpr ArenaString kForceFeedbackButton{ 0x5377b0, "CTRL1_FORCEFEED" };
constexpr ArenaString kDeadZoneButton{ 0x5377c0, "CTRL1_DEADZONE" };
constexpr ArenaString kResetButton{ 0x5377d0, "reset" };

// The question before the reset: its line, its two buttons.
constexpr nfs::u32 kResetLines = 0x5f3db8;
constexpr nfs::u32 kResetButtons = 0x5f3dbc;
constexpr std::uint32_t kResetQuestion = 0x1ab;
constexpr std::uint32_t kYes = 0xc4;
constexpr std::uint32_t kNo = 0xc5;

}  // namespace

/* 0x43d4d0, control1 as it opens: the controls kept, the controllers'
 * pictures found, force feedback and the dead zones only with a controller
 * that has them. */
nfs::u32 frontend::options::onControlsEnter(App* app, u32 menu)
{
    Arena arena(app);
    if (menu == 0)
        return 0;
    arena.setDword(kControlsCancelled, 0);
    if (Item cancel = fe::findItem(arena, menu, kControlsCancel))
        itemAt(app, cancel.address()).onKey = menu::id::controlsCancelKey;
    const nfs::u32 controls = controls::controlSets(app, gameSettings(arena).playMode);
    copyBytes(arena, kControlsKept, controls, kControlsBytes);
    frontend::menulists::controlsKeptAt(app, kControlsKept);

    // The file's path and the shapes' names are host strings.
    const nfs::u32 art = arena.dword(kFrontendArt);
    const std::string path =
        crt::host::format(arena.app(), kPathFormat.address, arena::Words{kArtFolder, kJoysFile.address});
    arena.setDword(kFrontendArt, nfs::u32(port::buttons::host::shapesLoaded(app, path.c_str())));
    for (std::uint32_t i = 0; i < kJoyShapeCount; ++i)
    {
        std::string name = crt::host::format(arena.app(), kJoyShapeFormat.address, arena::Words{i + 1});
        if (name[2] == ' ')
            name[2] = '0';
        arena.setWord(kJoyShapes + 2 * i, std::uint16_t(port::shapes::host::shapeNamed(app, name.c_str())));
    }
    arena.setDword(kFrontendArt, art);

    Item force = fe::findItem(arena, menu, kForceFeedbackButton);
    if ((std::uint8_t(gameSettings(arena).devices[0].kind) & kHasForceFeedback) == 0 && force)
        force.setDisabled(true);
    Item deadZone = fe::findItem(arena, menu, kDeadZoneButton);
    if (gameSettings(arena).devices[0].kind == 0 && deadZone)
        deadZone.setDisabled(true);
    if (Item reset = fe::findItem(arena, menu, kResetButton))
        reset.setOnClick(menu::id::controlsResetClicked);
    return 0;
}

/* 0x43d5f0, control1 as it closes: after Cancel the controls go back --
 * in split screen only the first player's half, as the original has it --
 * and otherwise, outside a race, they are applied. */
nfs::u32 frontend::options::onControlsExit(App* app)
{
    Arena arena(app);
    frontend::menulists::waitingBindingPutBack(app);
    const nfs::u32 controls = controls::controlSets(app, gameSettings(arena).playMode);
    if (arena.dword(kControlsCancelled) != 0)
    {
        const std::uint32_t bytes = gameSettings(arena).playMode == 1 ? kControlsBytes : kOnePlayersControls;
        copyBytes(arena, controls, kControlsKept, bytes);
        frontend::menulists::controlsPutBack(app);
    }
    else if (!inRace(arena))
    {
        frontend::glue::noteDigitalControls(app);
    }
    return 0;
}

namespace
{

/* 0x43d3f0 (control1's Cancel), 0x442db0 (deadzone's), 0x447b40
 * (force's): Enter marks the screen cancelled, or not kept; the key goes on
 * to the button. */
nfs::u32 onCancelKey(Arena& arena, nfs::u32 item, nfs::u32 menu, std::uint16_t key, nfs::u32 flag,
                       nfs::u32 value)
{
    if (key == kKeyEnter)
        arena.setDword(flag, value);
    return passKey(arena, menu::id::buttonKey, item, menu, key);
}

}  // namespace

/* 0x43d460, the reset button: a question first. */
nfs::u32 frontend::options::onResetClicked(App* app)
{
    Arena arena(app);
    arena.setDword(kResetLines, fe::text(arena, kResetQuestion));
    arena.setDword(kResetButtons, fe::text(arena, kYes));
    arena.setDword(kResetButtons + 4, fe::text(arena, kNo));
    fe::Question question;
    question.lineCount = 1;
    question.lines = kResetLines;
    question.buttonCount = 2;
    question.buttons = kResetButtons;
    question.buttonHelp = 0;
    question.focus = 0;
    question.column = 0;
    question.callback = menu::id::controlsResetAnswered;
    fe::openQuestion(arena, question);
    return fe::kDialogHandled;
}

/* 0x43d410, the question answered: Yes puts the controls back to their
 * defaults, the one player's or both. */
nfs::u32 frontend::options::onResetAnswered(App* app, u32 answer, u32 close)
{
    Arena arena(app);
    arena.setByte(close, 0);
    if (answer == fe::kDialogEnter)
    {
        const std::uint32_t focus = fe::dialogFocus(arena);
        if (focus == 0)
        {
            const bool splitScreen = gameSettings(arena).playMode == 1;
            controls::defaultSets(app, splitScreen ? 1u : 0u);
            controlsReset(app, splitScreen);  // port: the port's set over them, on the phone
            arena.setByte(close, 1);
        }
        else if (focus == 1)
        {
            arena.setByte(close, 1);
        }
    }
    else if (answer == fe::kDialogEscape)
    {
        arena.setByte(close, 1);
    }
    return fe::kDialogHandled;
}

namespace
{

/* ---------------------------------------------------------------------------
 * deadzone: a controller's axes
 * ------------------------------------------------------------------------- */

/* The eight axes' sliders, each with two ends -- the axis's two ends, from
 * the top -- and a third, where the controller stands now.  The screen's data
 * from 0x558a10, 0xec bytes, cleared as it opens. */
constexpr nfs::u32 kDeadZoneData = 0x558a10;
constexpr std::uint32_t kDeadZoneDataBytes = 0xec;
constexpr nfs::u32 kAxisSliders = 0x558a10;     // eight items
constexpr nfs::u32 kAxisLastEnds = 0x558a30;    // two floats each, as last applied
constexpr nfs::u32 kControllerShown = 0x558a70;
constexpr nfs::u32 kControllerChosen = 0x558a74;
constexpr nfs::u32 kControllerState = 0x558a78; // what 0x4358f0 reads the controller into
constexpr nfs::u32 kAxisPositions = 0x558ac8;   // ints, 0 to 65535
// The ends as the screen opened, 64 bytes for each controller; put back as
// it closes unless kDeadZoneKept, which Cancel's Enter clears.
constexpr nfs::u32 kRangesKept = 0x660bc0;
constexpr std::uint32_t kRangesKeptSize = 0x40;
constexpr nfs::u32 kDeadZoneKept = 0x660fc0;

/* The list of controllers DZ_JOYSEL shows, 16 entries: a line of text each
 * (int16, 0x855 the first controller's name), whether it is there (int16)
 * and its colour. */
constexpr nfs::u32 kControllerListText = 0x555648;
constexpr nfs::u32 kControllerListShown = 0x555668;
constexpr nfs::u32 kControllerListColour = 0x555688;
constexpr std::uint32_t kControllerListEntries = 16;
constexpr std::uint32_t kFirstControllerName = 0x855;
constexpr std::uint32_t kControllerListColourValue = 0xff649dfd;

// A slider laid out in a race's pause screen: x, and y by its row (SliderItem::row its row among the
// shown ones, SliderItem::ownPlace 1 outside a race).
constexpr std::uint16_t kPauseSliderX = 0xf2;

constexpr float kHundredth = 0.01f;               // at 0x538a40 and 0x538d44
constexpr float kHundred = 100.0f;                // at 0x538a10, 0x538ca0 and after
constexpr float kMinimumGap = 0.1f;               // at 0x538a14
constexpr float kMinusMinimumGap = -0.1f;         // at 0x538a18
constexpr float kPositionScale = 1.0f / 65536.0f; // at 0x538a1c

constexpr ArenaString kDeadZoneCredits{ 0x538a44, "credits" };
constexpr ArenaString kDeadZoneCancel{ 0x538a4c, "DEAD_CANCEL" };
constexpr ArenaString kAxisCodelinks[kAxes] = {
    { 0x538a58, "SLDER_XAXIS" },    { 0x538a64, "SLDER_YAXIS" },    { 0x538a70, "SLDER_ZAXIS" },
    { 0x538a7c, "SLDER_ROTXAXIS" }, { 0x538a8c, "SLDER_ROTYAXIS" }, { 0x538a9c, "SLDER_ROTZAXIS" },
    { 0x538aac, "SLDER_SLIDEA" },   { 0x538abc, "SLDER_SLIDEB" },
};
constexpr ArenaString kControllerChoice{ 0x538acc, "DZ_JOYSEL" };
// Items the screen has and hides.
constexpr ArenaString kHiddenItems[] = {
    { 0x538a20, "TEST" }, { 0x538a28, "WHAT_R0" }, { 0x538a30, "WHAT_R1" }, { 0x538a38, "WHAT_R2" },
};

nfs::u32 controllerRanges(nfs::u32 controller)
{
    return SETTINGS_ADDRESS(devices[0].axisRange) + controller * kControllerSize;
}

}  // namespace

/* 0x43d9a0: the list, one entry for each controller there is. */
nfs::u32 frontend::options::fillControllerList(App* app)
{
    Arena arena(app);
    for (std::uint32_t i = 0; i < kControllerListEntries; ++i)
    {
        if (std::int32_t(i) < std::int32_t(gameSettings(arena).deviceCount))
        {
            arena.setWord(kControllerListText + 2 * i, std::uint16_t(i + kFirstControllerName));
            arena.setWord(kControllerListShown + 2 * i, 1);
            arena.setDword(kControllerListColour + 4 * i, kControllerListColourValue);
        }
        else
        {
            arena.setWord(kControllerListShown + 2 * i, 0);
        }
    }
    return kControllerListEntries;
}

/* 0x442e60: which axis a slider is, 0 for none. */
nfs::u32 frontend::options::axisIndex(App* app, u32 item)
{
    const Arena arena(app);
    for (std::uint32_t axis = 0; axis < kAxes; ++axis)
    {
        if (item == arena.dword(kAxisSliders + 4 * axis))
            return axis;
    }
    return 0;
}

/* 0x442dd0: an axis's two ends, from a slider's (0 to 1, from the top),
 * to the controller's record in hundredths, each applied when it changed.
 * The slider's first end is the record's second. */
nfs::u32 frontend::options::applyAxis(App* app, float first, float second, u32 controller, u32 axis)
{
    Arena arena(app);
    FloatMath x87(arena);
    const nfs::Float hundred = nfs::Float(kHundred);
    const nfs::Float firstScaled = x87.mul(nfs::Float(first), hundred);
    const nfs::Float secondScaled = x87.mul(hundred, nfs::Float(second));
    const std::int32_t firstEnd = x87.truncated(firstScaled);
    const std::int32_t secondEnd = x87.truncated(secondScaled);
    nfs::u32* const ends = gameSettings(arena).deviceAt(controller * kControllerSize).axisRange[axis];
    nfs::u32 result = ends[1];
    if (ends[1] != nfs::u32(firstEnd))
    {
        ends[1] = nfs::u32(firstEnd);
        result = controls::zoneSet(app, controller, axis, nfs::u32(1),
                                                          nfs::u32(firstEnd));
    }
    if (nfs::u32(secondEnd) != ends[0])
    {
        ends[0] = nfs::u32(secondEnd);
        result = controls::zoneSet(app, controller, axis, nfs::u32(0),
                                                          nfs::u32(secondEnd));
    }
    return result;
}

/* 0x442ef0, an axis's slider moved: its two ends kept a tenth apart, the
 * one that did not move giving way, and applied. */
nfs::u32 frontend::options::onAxisMoved(App* app, u32 item)
{
    Arena arena(app);
    const nfs::u32 onMove = sliderAt(app, item).changed;
    const nfs::u32 axis = frontend::options::axisIndex(app, item);
    const float first = float(readSliderValue(arena, item, 0));
    const float second = float(readSliderValue(arena, item, 1));
    const nfs::Float firstFromBottom = fp::sub(nfs::Float(1.0), nfs::Float(first));
    const float gap = float(fp::abs(fp::sub(firstFromBottom, nfs::Float(second))));
    FloatMath x87(arena);
    if (x87.below(firstFromBottom, nfs::Float(second)) || x87.below(nfs::Float(gap), nfs::Float(kMinimumGap)))
    {
        setSliderOnMove(arena, item, 0);
        const nfs::u32 last = kAxisLastEnds + 8 * axis;
        if (!same(arena, nfs::Float(first), nfs::Float(arena.floatAt(last))))
        {
            const float moved =
                float(fp::add(fp::sub(nfs::Float(1.0), nfs::Float(second)), nfs::Float(kMinusMinimumGap)));
            setSliderValue(arena, item, moved, 0);
        }
        else if (!same(arena, nfs::Float(second), nfs::Float(arena.floatAt(last + 4))))
        {
            const float moved =
                float(fp::add(fp::sub(nfs::Float(1.0), nfs::Float(first)), nfs::Float(kMinusMinimumGap)));
            setSliderValue(arena, item, moved, 1);
        }
        setSliderOnMove(arena, item, onMove);
    }
    const float firstNow = float(readSliderValue(arena, item, 0));
    const float secondNow = float(readSliderValue(arena, item, 1));
    arena.setDword(kAxisLastEnds + 8 * axis, floatBits(firstNow));
    arena.setDword(kAxisLastEnds + 8 * axis + 4, floatBits(secondNow));
    return frontend::options::applyAxis(app, firstNow, secondNow, arena.dword(kControllerChosen), axis);
}

/* 0x442ff0, an axis's slider drawn: its third end where the controller
 * stands now. */
nfs::u32 frontend::options::onAxisDraw(App* app, u32 item, u32 selected)
{
    Arena arena(app);
    // By address, and the slider's drawing below: the function leaves edx as these calls hand it.
    if (frontend::loop::shownNow(arena.app(), item) == 0)
        return 0;
    const nfs::u32 axis = frontend::options::axisIndex(app, item);
    const nfs::u32 onMove = sliderAt(app, item).changed;
    setSliderOnMove(arena, item, 0);
    controls::readState(app, arena.dword(kControllerChosen), kControllerState);
    FloatMath x87(arena);
    const nfs::Float position = x87.mul(FloatMath::integer(std::int32_t(arena.dword(kAxisPositions + 4 * axis))),
                                        nfs::Float(kPositionScale));
    const float value = float(x87.sub(nfs::Float(1.0), position));
    setSliderValue(arena, item, value, 2);
    setSliderOnMove(arena, item, onMove);
    return nfs::u32(port::fields::sliderDrawOf(arena.app(), item, selected));
}

/* 0x443070: a controller's axes shown, a slider for each it has, laid out
 * one under the other in a race's pause screen. */
nfs::u32 frontend::options::showController(App* app, u32 menu, u32 controller)
{
    Arena arena(app);
    if (menu == 0)
        return 0;
    arena.setDword(kControllerShown, controller);
    arena.setDword(kControllerChosen, controller);
    const nfs::u32 record = SETTINGS_ADDRESS(devices) + controller * kControllerSize;
    std::uint16_t order = 0;
    FloatMath x87(arena);
    for (std::uint32_t axis = 0; axis < kAxes; ++axis)
    {
        const nfs::u32 slider = arena.dword(kAxisSliders + 4 * axis);
        if (slider == 0)
            continue;
        menu::SliderItem& axisSlider = sliderAt(app, slider);
        if (inRace(arena))
        {
            axisSlider.x = std::int16_t(kPauseSliderX);
            axisSlider.y = std::int16_t(arena.word(kRowY + 4 * nfs::u32(std::int32_t(std::int16_t(order)))));
            axisSlider.ownPlace = 0;
        }
        else
        {
            axisSlider.ownPlace = 1;
        }
        if (record != 0 && (gameSettings(arena).deviceAt(controller * kControllerSize).axisMask & (1u << axis)) != 0)
        {
            const nfs::u32* const ends = gameSettings(arena).devices[arena.dword(kControllerChosen)].axisRange[axis];
            setSliderOnMove(arena, slider, menu::id::axisMoved);
            axisSlider.onDraw = menu::id::axisDraw;
            Item(arena, slider).setHidden(false);
            axisSlider.row = std::int16_t(order);
            // Not told of its own ends being set.
            setSliderOnMove(arena, slider, 0);
            const float first = float(
                x87.mul(FloatMath::integer(std::int32_t(ends[1])), nfs::Float(kHundredth)));
            setSliderValue(arena, slider, first, 0);
            const float second =
                float(x87.mul(FloatMath::integer(std::int32_t(ends[0])), nfs::Float(kHundredth)));
            setSliderValue(arena, slider, second, 1);
            ++order;
            setSliderOnMove(arena, slider, menu::id::axisMoved);
        }
        else
        {
            setSliderOnMove(arena, slider, 0);
            axisSlider.onDraw = menu::id::sliderDraw;
            Item(arena, slider).setHidden(true);
        }
    }
    nfs::u32 found = 0;
    for (const ArenaString& codelink : kHiddenItems)
    {
        Item item = fe::findItem(arena, menu, codelink);
        if (item)
            item.setHidden(true);
        found = item.address();
    }
    return found;
}

namespace
{

/* 0x443260 (the list in the menus) and 0x443290 (the button in a race),
 * DZ_JOYSEL's key: another controller chosen, its axes shown. */
nfs::u32 onChooseControllerKey(App* app, Arena& arena, nfs::u32 handler, nfs::u32 item,
                                 nfs::u32 menu, std::uint16_t key)
{
    const nfs::u32 result = passKey(arena, handler, item, menu, key);
    const nfs::u32 chosen = arena.dword(kControllerChosen);
    if (chosen != arena.dword(kControllerShown))
        frontend::options::showController(app, menu, chosen);
    return result;
}

}  // namespace

/* 0x4432c0, deadzone as it opens (psdeadz too): every controller's ends
 * kept, the sliders found, the first controller shown. */
nfs::u32 frontend::options::onDeadZoneEnter(App* app, u32 menu)
{
    Arena arena(app);
    if (menu == 0)
        return 0;
    if (inRace(arena))
        dimBehind(arena);
    frontend::options::fillControllerList(app);
    greyCreditsInNetworkRace(arena, menu, kDeadZoneCredits);
    arena.setDword(kDeadZoneKept, 1);
    if (Item cancel = fe::findItem(arena, menu, kDeadZoneCancel))
        itemAt(app, cancel.address()).onKey = menu::id::deadZoneCancelKey;
    for (nfs::u32 controller = 0; std::int32_t(controller) < std::int32_t(gameSettings(arena).deviceCount);
         ++controller)
        copyBytes(arena, kRangesKept + kRangesKeptSize * controller, controllerRanges(controller),
                  kRangesKeptSize);
    ea::clearBytes(arena.app(), kDeadZoneData, kDeadZoneDataBytes);
    for (std::uint32_t axis = 0; axis < kAxes; ++axis)
        arena.setDword(kAxisSliders + 4 * axis, fe::findItem(arena, menu, kAxisCodelinks[axis]).address());
    frontend::options::showController(app, menu, nfs::u32(0));
    if (Item choice = fe::findItem(arena, menu, kControllerChoice))
        itemAt(app, choice.address()).onKey = inRace(arena) ? menu::id::deadZoneChooseKeyInRace
                                                            : menu::id::deadZoneChooseKey;
    return 0;
}

/* 0x443430, deadzone as it closes: after Cancel every controller's ends go
 * back and are applied again. */
nfs::u32 frontend::options::onDeadZoneExit(App* app)
{
    Arena arena(app);
    if (arena.dword(kDeadZoneKept) != 0)
        return 0;
    for (nfs::u32 controller = 0; std::int32_t(controller) < std::int32_t(gameSettings(arena).deviceCount);
         ++controller)
    {
        const nfs::u32 kept = kRangesKept + kRangesKeptSize * controller;
        copyBytes(arena, controllerRanges(controller), kept, kRangesKeptSize);
        for (std::uint32_t axis = 0; axis < kAxes; ++axis)
        {
            if ((gameSettings(arena).devices[controller].axisMask & (1u << axis)) == 0)
                continue;
            controls::zoneSet(app, controller, nfs::u32(axis), nfs::u32(1),
                                                    arena.dword(kept + 8 * axis + 4));
            controls::zoneSet(app, controller, nfs::u32(axis), nfs::u32(0),
                                                    arena.dword(kept + 8 * axis));
        }
    }
    return 0;
}

namespace
{

/* ---------------------------------------------------------------------------
 * force: force feedback
 * ------------------------------------------------------------------------- */

/* Six sliders, their items from 0x6611e0, cleared as the screen opens and
 * closes.  The strength is the first controller's; the five effects, 0 to
 * 100, are kept from 0x6fd1f0 -- body roll and road grip never both: one
 * moved from 0 puts the other to 0. */
constexpr nfs::u32 kForceSliders = 0x6611e0;
constexpr std::uint32_t kForceSliderBytes = 0x18;
constexpr nfs::u32 kBodyRollSlider = 0x6611f0;
constexpr nfs::u32 kRoadGripSlider = 0x6611f4;
constexpr std::uint32_t kForceEffectsBytes = 0x14;
// What they were as the screen opened, and whether Cancel was pressed.
constexpr nfs::u32 kForceEffectsKept = 0x6611f8;
constexpr nfs::u32 kStrengthKept = 0x66120c;
constexpr nfs::u32 kForceCancelled = 0x661210;
// Byte: 0x10 hides road grip.
constexpr nfs::u32 kEdition = 0x55eb2e;
constexpr std::uint8_t kNoRoadGrip = 0x10;

// A slider laid out in a race's pause screen: its x, and its title's place (SliderItem::titleX, titleY).
constexpr std::uint16_t kPauseForceSliderX = 0x140;
/* Port: the sliders one under another with no gaps, under the Vibration button
 * (menu_data.cpp) -- the game left rows 1 and 5 empty (0, 2, 3, 4, 6, 7).  The
 * front end's in rows 1 to 6, the button in row 0; the pause menu's from y 115,
 * a row's 35 apart, the button over them at y 80.  At the user's word, 2026-12-16. */
constexpr std::uint16_t kForceFirstRow = 1;
constexpr std::uint16_t kPauseForceFirstY = 115;
constexpr std::uint16_t kPauseForceRowStep = 35;
constexpr std::uint16_t kPauseSliderLength = 0x40;
constexpr std::uint8_t kStrengthBrightness = 0x7f;
constexpr float kStrengthToBrightness = 128.0f;   // at 0x538ca4

constexpr ArenaString kForceCredits{ 0x538cbc, "FORCE_CREDITS" };
constexpr ArenaString kForceCodelinks[] = {
    { 0x538ccc, "FORCE_STICKVOLUME" }, { 0x538ce0, "FORCE_ROADEFFECTS" }, { 0x538cf4, "FORCE_COLLISION" },
    { 0x538d04, "FORCE_ENGINE" },      { 0x538d14, "FORCE_BODYROLL" },    { 0x538d24, "FORCE_ROADGRIP" },
};
constexpr ArenaString kForceCancel{ 0x538d34, "FORCE_CANCEL" };

}  // namespace

/* 0x447dd0, force as it opens (psforce too): the sliders set from the
 * settings, which are kept. */
nfs::u32 frontend::options::onForceEnter(App* app, u32 menu)
{
    Arena arena(app);
    if (menu == 0)
        return 0;
    if (inRace(arena))
        dimBehind(arena);
    ea::clearBytes(arena.app(), kForceSliders, kForceSliderBytes);
    if (Item credits = fe::findItem(arena, menu, kForceCredits))
    {
        if (networkRace(arena))
            credits.setDisabled(true);
    }
    for (std::uint32_t i = 0; i < std::size(kForceCodelinks); ++i)
        arena.setDword(kForceSliders + 4 * i, fe::findItem(arena, menu, kForceCodelinks[i]).address());

    struct Slider
    {
        std::uint16_t row;
        nfs::u32* setting;
        menu::SliderMovedId moved;
    };
    const Slider sliders[] = {
        { kForceFirstRow + 0, &gameSettings(arena).devices[0].gain, menu::id::forceStrengthMoved },
        { kForceFirstRow + 1, &gameSettings(arena).forceRoad, menu::id::forceRoadEffectsMoved },
        { kForceFirstRow + 2, &gameSettings(arena).forceCollision, menu::id::forceCollisionMoved },
        { kForceFirstRow + 3, &gameSettings(arena).forceEngine, menu::id::forceEngineMoved },
        { kForceFirstRow + 4, &gameSettings(arena).forceBodyRoll, menu::id::forceBodyRollMoved },
        { kForceFirstRow + 5, &gameSettings(arena).forceRoadGrip, menu::id::forceRoadGripMoved },
    };
    FloatMath x87(arena);
    for (std::uint32_t i = 0; i < std::size(sliders); ++i)
    {
        const nfs::u32 slot = kForceSliders + 4 * i;
        const nfs::u32 slider = arena.dword(slot);
        if (slider == 0)
            continue;
        const Slider& s = sliders[i];
        menu::SliderItem& forceSlider = sliderAt(app, slider);
        if (inRace(arena))
        {
            const std::uint16_t y = std::uint16_t(kPauseForceFirstY + kPauseForceRowStep * i);
            forceSlider.ownPlace = 0;
            forceSlider.row = std::int16_t(s.row);
            forceSlider.x = std::int16_t(kPauseForceSliderX);
            forceSlider.titleX = std::int16_t(kPauseSliderLength);
            forceSlider.y = std::int16_t(y);
            forceSlider.titleY = std::int16_t(y);
        }
        else
        {
            forceSlider.ownPlace = 1;
            forceSlider.row = std::int16_t(s.row);
        }
        // The strength is signed, the effects read as unsigned (fild qword).
        const nfs::Float setting = i == 0 ? FloatMath::integer(std::int32_t(*s.setting))
                                          : nfs::Float(double(*s.setting));
        const float value = float(x87.mul(setting, nfs::Float(kHundredth)));
        if (s.moved == menu::id::forceRoadGripMoved)
        {
            setSliderValue(arena, arena.dword(slot), value, 0);
            if (arena.byte(kEdition) & kNoRoadGrip)
                Item(arena, arena.dword(slot)).setHidden(true);
            else
                setSliderOnMove(arena, arena.dword(slot), s.moved);
        }
        else
        {
            setSliderValue(arena, arena.dword(slot), value, 0);
            setSliderOnMove(arena, arena.dword(slot), s.moved);
        }
    }

    if (Item cancel = fe::findItem(arena, menu, kForceCancel))
        itemAt(app, cancel.address()).onKey = menu::id::forceCancelKey;
    copyBytes(arena, kForceEffectsKept, SETTINGS_ADDRESS(forceCollision), kForceEffectsBytes);
    arena.setDword(kStrengthKept, gameSettings(arena).devices[0].gain);
    arena.setDword(kForceCancelled, 0);
    return 0;
}

/* 0x4481c0, force as it closes: Cancel puts the settings back; the strength
 * is applied either way. */
nfs::u32 frontend::options::onForceExit(App* app)
{
    Arena arena(app);
    if (arena.dword(kForceCancelled) == 1)
    {
        copyBytes(arena, SETTINGS_ADDRESS(forceCollision), kForceEffectsKept, kForceEffectsBytes);
        gameSettings(arena).devices[0].gain = arena.dword(kStrengthKept);
    }
    ea::clearBytes(arena.app(), kForceSliders, kForceSliderBytes);
    controls::gain(app, nfs::u32(0), gameSettings(arena).devices[0].gain);
    return 0;
}

/* 0x447b60, the strength moved: kept in hundredths, and the other sliders'
 * bars drawn the brighter for it. */
nfs::u32 frontend::options::onStrengthMoved(App* app, u32 item)
{
    Arena arena(app);
    const nfs::Float value = readSliderValue(arena, item, 0);
    FloatMath x87(arena);
    const nfs::Float hundredths = x87.mul(value, nfs::Float(kHundred));
    const nfs::Float scaled = x87.mul(value, nfs::Float(kStrengthToBrightness));
    const std::int32_t strength = x87.truncated(hundredths);
    const std::int32_t brightness = x87.truncated(scaled);
    gameSettings(arena).devices[0].gain = nfs::u32(strength);
    const std::uint8_t colour = std::uint8_t((nfs::u32(brightness) & 0xff) + kStrengthBrightness);
    nfs::u32 slider = 0;
    for (std::uint32_t i = 1; i < std::size(kForceCodelinks); ++i)
    {
        slider = arena.dword(kForceSliders + 4 * i);
        if (slider != 0)
        {
            frontend::glue::sliderSetColour(app, slider, nfs::u32(colour), nfs::u32(1));
        }
    }
    return slider;  // the handler's answer: the last slider coloured
}

namespace
{

/* 0x447c40, 0x447c70, 0x447ca0: an effect moved, kept in hundredths. */
nfs::u32 onForceMoved(Arena& arena, nfs::u32 item, nfs::u32& setting)
{
    FloatMath x87(arena);
    const std::int32_t value = x87.truncated(x87.mul(readSliderValue(arena, item, 0), nfs::Float(kHundred)));
    setting = nfs::u32(value);
    return nfs::u32(value);
}

/* 0x447cd0 (body roll) and 0x447d50 (road grip): moved from 0, the other
 * goes to 0, its slider too. */
nfs::u32 onExclusiveForceMoved(Arena& arena, nfs::u32 item, nfs::u32& setting, nfs::u32& other,
                                 nfs::u32 otherSlider)
{
    FloatMath x87(arena);
    const nfs::Float scaled = x87.mul(readSliderValue(arena, item, 0), nfs::Float(kHundred));
    const nfs::u32 bodyRoll = arena.dword(kBodyRollSlider);
    const std::int32_t value = x87.truncated(scaled);
    setSliderOnMove(arena, bodyRoll, 0);
    setSliderOnMove(arena, arena.dword(kRoadGripSlider), 0);
    if (value != 0)
    {
        const nfs::u32 slider = arena.dword(otherSlider);
        setting = nfs::u32(value);
        other = 0;
        setSliderValue(arena, slider, 0.0f, 0);
    }
    setSliderOnMove(arena, arena.dword(kRoadGripSlider), menu::id::forceRoadGripMoved);
    const nfs::u32 slider = arena.dword(kBodyRollSlider);
    setSliderOnMove(arena, slider, menu::id::forceBodyRollMoved);
    return slider;   // the handler's answer: the body roll's slider
}

/* ---------------------------------------------------------------------------
 * graphics and advgrph
 * ------------------------------------------------------------------------- */

/* The graphics settings: sixteen dwords from 0x6fbc10, kept whole as either
 * screen opens. */
constexpr nfs::u32 kGraphicsKept = 0x6627b0;
constexpr std::uint32_t kGraphicsSettingsDwords = 16;
// port: Shading and Mipmaps, which stand apart from them (GameSettings::portShading).
nfs::u32 s_shadingKept = 0, s_mipmapsKept = 0;
// The screen modes the driver offers, listed by 0x4482c0: 0x114 bytes each.
constexpr nfs::u32 kModes = 0x661220;
constexpr nfs::u32 kModeSize = 0x114;
constexpr nfs::u32 kModeCount = 0x559218;
constexpr nfs::u32 kModeHasDepthBuffer = 0x10;
// What the display can do (byte; 1 << the driver's type, 0x4b6020): 0x06
// the car's shading and the perspective.
constexpr nfs::u32 kDisplayFlags = 0x7a3a58;
constexpr std::uint8_t kDisplayShading = 0x06;
constexpr nfs::u32 kDisplayBuffering = 0x7a3a68;
// The z buffer's items, found as advgrph opens.
constexpr nfs::u32 kDepthBufferItem = 0x6627f0;
constexpr nfs::u32 kDepthBufferText = 0x6627f4;

constexpr ArenaString kCarShade{ 0x538d60, "CARSHADE" };
constexpr ArenaString kCarShadeText{ 0x538d6c, "CARSHADE_TEXT" };
constexpr ArenaString kGraphicsCredits{ 0x538d7c, "credits" };
constexpr ArenaString kGraphicsCancel{ 0x538d84, "CANCEL_GRAPHICS_OPTIONS" };
constexpr ArenaString kProjectedTextButton{ 0x538d9c, "PROJ_TEXT_BUTTON" };
constexpr ArenaString kProjectedTextList{ 0x538db0, "PROJ_TEXT_CASCADE" };
constexpr ArenaString kGermanOnly{ 0x538dc4, "germanonly" };
constexpr ArenaString kPerspectiveList{ 0x538dd0, "GRAPH_PERSP_CASCADE" };
constexpr ArenaString kPerspective{ 0x538de4, "GRAPH_PERSP" };
constexpr ArenaString kTrackLightingList{ 0x538df0, "GRAPH_TRACKLIGHTING_CASCADE" };
constexpr ArenaString kTrackLighting{ 0x538e0c, "GRAPH_TRACKLIGHTING" };
constexpr ArenaString kDepthBuffer{ 0x538e20, "Z_BUFFER" };
constexpr ArenaString kDepthBufferTextCodelink{ 0x538e2c, "Z_BUFFER_TEXT" };
constexpr ArenaString kEffectsIntensityCodelink{ 0x538e3c, "SFX_INTENSITY" };
constexpr ArenaString kAdvancedCancel{ 0x538e4c, "CANCEL_ADVGRAPHICS_OPTIONS" };

bool displayShading(const Arena& arena)
{
    return (arena.byte(kDisplayFlags) & kDisplayShading) != 0;
}

}  // namespace

/* 0x448440, graphics as it opens: the modes listed, the settings kept, no
 * car shading where the display has none; the port's Render Scale list on
 * the scale kept (screen_shapes.h). */
nfs::u32 frontend::options::onGraphicsEnter(App* app, u32 menu)
{
    Arena arena(app);
    renderScaleOffered(app);
    frontend::menulists::listModes(app);
    if (std::int32_t(gameSettings(arena).screenMode) >= std::int32_t(arena.dword(kModeCount)))
        gameSettings(arena).screenMode = 0;
    copyDwords(arena, kGraphicsKept, SETTINGS_ADDRESS(configVersion), kGraphicsSettingsDwords);
    s_shadingKept = gameSettings(arena).portShading;
    s_mipmapsKept = gameSettings(arena).portMipmaps;
    if (Item shade = fe::findItem(arena, menu, kCarShade))
    {
        if (displayShading(arena))
            shade.setDisabled(true);
    }
    if (Item text = fe::findItem(arena, menu, kCarShadeText))
    {
        if (displayShading(arena))
            greyAndHide(arena, text);
    }
    greyCreditsInNetworkRace(arena, menu, kGraphicsCredits);
    return 0;
}

/* 0x4484e0, graphics as it closes: Cancel puts the settings back; anything
 * else takes the mode chosen. */
nfs::u32 frontend::options::onGraphicsExit(App* app, u32 menu)
{
    Arena arena(app);
    if (leftBy(arena, menu, kGraphicsCancel))
    {
        copyDwords(arena, SETTINGS_ADDRESS(configVersion), kGraphicsKept, kGraphicsSettingsDwords);
        gameSettings(arena).portShading = s_shadingKept;
        gameSettings(arena).portMipmaps = s_mipmapsKept;
        return 0;
    }
    frontend::menulists::listModes(app);
    const nfs::u32 chosen = kModes + kModeSize * gameSettings(arena).screenMode;
    // port: Render Scale taken, and a shape kept as its mark (screen_shapes.h)
    renderScaleTaken(app);
    gameSettings(arena).screenWidth = screenWidthKept(arena.dword(chosen), arena.dword(chosen + 4));
    return 0;
}

/* 0x448610, advgrph as it opens: what the display and the mode cannot do
 * greyed out. */
nfs::u32 frontend::options::onAdvancedEnter(App* app, u32 menu)
{
    Arena arena(app);
    copyDwords(arena, kGraphicsKept, SETTINGS_ADDRESS(configVersion), kGraphicsSettingsDwords);
    // The mode chosen, a copy of its 0x114 bytes (in the game's frame; a C++ array here).  The game's
    // code has the screen in eax and the credits' codelink in edx here, for its next call.
    frontend::menulists::ModeCopy mode{};
    frontend::menulists::copyChosenModeTo(app, mode);
    greyCreditsInNetworkRace(arena, menu, kGraphicsCredits);
    if (Item german = fe::findItem(arena, menu, kGermanOnly))
        german.setHidden(gameSettings(arena).language != 1);
    if (!displayShading(arena))
    {
        if (Item item = fe::findItem(arena, menu, kPerspectiveList))
            greyAndHide(arena, item);
        if (Item item = fe::findItem(arena, menu, kPerspective))
            item.setDisabled(true);
        if (Item item = fe::findItem(arena, menu, kTrackLightingList))
            greyAndHide(arena, item);
        if (Item item = fe::findItem(arena, menu, kTrackLighting))
            item.setDisabled(true);
    }
    arena.setDword(kDepthBufferItem, fe::findItem(arena, menu, kDepthBuffer).address());
    Item text = fe::findItem(arena, menu, kDepthBufferTextCodelink);
    arena.setDword(kDepthBufferText, text.address());
    Item depth(arena, arena.dword(kDepthBufferItem));
    if (depth && text)
    {
        if (mode[kModeHasDepthBuffer / 4] == 0)
        {
            depth.setDisabled(true);
            greyAndHide(arena, text);
        }
        else
        {
            depth.setDisabled(false);
            showAgain(arena, text);
        }
    }
    if (Item intensity = fe::findItem(arena, menu, kEffectsIntensityCodelink))
    {
        /* Port: the original greys the slider out unless kDisplayFlags has
         * 0x40 -- 1 << the driver's type, and 0x40 is Direct3D's.
         * The port's renderer scales the effects' colours by it on any
         * driver, so the slider is always there (the port's menu unlock change
         * does the same to the game's code; the port's alpha intensity change makes
         * the value count). */
        sliderAt(app, intensity.address()).values[0] = floatBits(float(nfs::Float(gameSettings(arena).alphaIntensity)));
        setSliderOnMove(arena, intensity.address(), menu::id::effectsIntensityMoved);
    }
    return 0;
}

/* 0x4485a0, advgrph on every pass: projected text only with the buffering
 * that allows it and the setting on. */
nfs::u32 frontend::options::onAdvancedFrame(App* app, u32 menu)
{
    Arena arena(app);
    auto allowed = [&]() {
        return arena.dword(kDisplayBuffering) != 0 && gameSettings(arena).projectedText != 0;
    };
    if (Item button = fe::findItem(arena, menu, kProjectedTextButton))
        button.setDisabled(!allowed());
    if (Item list = fe::findItem(arena, menu, kProjectedTextList))
    {
        if (allowed())
            showAgain(arena, list);
        else
            greyAndHide(arena, list);
    }
    return 0;
}

/* 0x448770, advgrph as it closes: Cancel puts the settings back. */
nfs::u32 frontend::options::onAdvancedExit(App* app, u32 menu)
{
    Arena arena(app);
    if (leftBy(arena, menu, kAdvancedCancel))
        copyDwords(arena, SETTINGS_ADDRESS(configVersion), kGraphicsKept, kGraphicsSettingsDwords);
    return 0;
}

/* 0x448570, the effects' intensity moved, while it is shown. */
nfs::u32 frontend::options::onEffectsIntensityMoved(App* app, u32 item)
{
    Arena arena(app);
    if (itemShown(arena, item) == 0)
        return 0;
    gameSettings(arena).alphaIntensity = float(readSliderValue(arena, item, 0));
    // eax as the slider's value leaves it: the slider, which its code keeps there.
    return item;
}

/* The feeds' keys: a button's and a list's for each, one body each (onFeedButtonKey,
 * onFeedListKey) with the feed and the other two. */
nfs::u32 frontend::options::feedTimeButtonKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onFeedButtonKey(arena, item, menu, key, gameSettings(arena).feedKeys[0], gameSettings(arena).feedKeys[1],
                           gameSettings(arena).feedKeys[2]);
}

nfs::u32 frontend::options::feedPositionButtonKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onFeedButtonKey(arena, item, menu, key, gameSettings(arena).feedKeys[1], gameSettings(arena).feedKeys[0],
                           gameSettings(arena).feedKeys[2]);
}

nfs::u32 frontend::options::feedSpeedButtonKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onFeedButtonKey(arena, item, menu, key, gameSettings(arena).feedKeys[2], gameSettings(arena).feedKeys[0],
                           gameSettings(arena).feedKeys[1]);
}

nfs::u32 frontend::options::feedTimeListKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onFeedListKey(arena, item, menu, key, gameSettings(arena).feedKeys[0], gameSettings(arena).feedKeys[1],
                         gameSettings(arena).feedKeys[2]);
}

nfs::u32 frontend::options::feedPositionListKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onFeedListKey(arena, item, menu, key, gameSettings(arena).feedKeys[1], gameSettings(arena).feedKeys[0],
                         gameSettings(arena).feedKeys[2]);
}

nfs::u32 frontend::options::feedSpeedListKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onFeedListKey(arena, item, menu, key, gameSettings(arena).feedKeys[2], gameSettings(arena).feedKeys[0],
                         gameSettings(arena).feedKeys[1]);
}

/* The volume sliders' moves: one body (onVolumeMoved) with the volume each moves, and for the
 * effects and the engine the race's own. */
nfs::u32 frontend::options::audioMenuMusicMoved(App* app, u32 item)
{
    Arena arena(app);
    return onVolumeMoved(arena, item, &gameSettings(arena).menuMusicVolume, nullptr);
}

nfs::u32 frontend::options::audioRaceMusicMoved(App* app, u32 item)
{
    Arena arena(app);
    return onVolumeMoved(arena, item, &gameSettings(arena).raceMusicVolume, nullptr);
}

nfs::u32 frontend::options::audioEffectsMoved(App* app, u32 item)
{
    Arena arena(app);
    return onVolumeMoved(arena, item, &gameSettings(arena).effectsVolume, &arenaDword(arena, kRaceEffectsVolume));
}

nfs::u32 frontend::options::audioEngineMoved(App* app, u32 item)
{
    Arena arena(app);
    return onVolumeMoved(arena, item, &gameSettings(arena).engineVolume, &arenaDword(arena, kRaceEngineVolume));
}

nfs::u32 frontend::options::audioSpeechMoved(App* app, u32 item)
{
    Arena arena(app);
    return onVolumeMoved(arena, item, &gameSettings(arena).speechVolume, nullptr);
}

/* funkeys and hardkeys as they open: one body (onKeysEnter), instruction for instruction. */
nfs::u32 frontend::options::funkeysEnter(App* app, u32 menu)
{
    Arena arena(app);
    return onKeysEnter(arena, menu);
}

nfs::u32 frontend::options::hardkeysEnter(App* app, u32 menu)
{
    Arena arena(app);
    return onKeysEnter(arena, menu);
}

/* The Cancel buttons' keys of control1, deadzone and force: one body (onCancelKey) with what Enter
 * marks. */
nfs::u32 frontend::options::controlsCancelKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onCancelKey(arena, item, menu, key, kControlsCancelled, 1);
}

nfs::u32 frontend::options::deadZoneCancelKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onCancelKey(arena, item, menu, key, kDeadZoneKept, 0);
}

nfs::u32 frontend::options::forceCancelKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onCancelKey(arena, item, menu, key, kForceCancelled, 1);
}

/* DZ_JOYSEL's keys: one body (onChooseControllerKey) with the widget's own handler, the list's in
 * the menus, the button's in a race. */
nfs::u32 frontend::options::deadZoneChooseKey(App* app, u32 item, u32 menu, std::uint16_t key)
{
    Arena arena(app);
    return onChooseControllerKey(app, arena, menu::id::dropListKey, item, menu, key);
}

nfs::u32 frontend::options::deadZoneChooseKeyInRace(App* app, u32 item, u32 menu,
                                                      std::uint16_t key)
{
    Arena arena(app);
    return onChooseControllerKey(app, arena, menu::id::buttonKey, item, menu, key);
}

/* The force effects' sliders moved: one body (onForceMoved) with the setting each moves, and for
 * body roll and road grip one (onExclusiveForceMoved) with the other's too. */
nfs::u32 frontend::options::forceRoadEffectsMoved(App* app, u32 item)
{
    Arena arena(app);
    return onForceMoved(arena, item, gameSettings(arena).forceRoad);
}

nfs::u32 frontend::options::forceCollisionMoved(App* app, u32 item)
{
    Arena arena(app);
    return onForceMoved(arena, item, gameSettings(arena).forceCollision);
}

nfs::u32 frontend::options::forceEngineMoved(App* app, u32 item)
{
    Arena arena(app);
    return onForceMoved(arena, item, gameSettings(arena).forceEngine);
}

nfs::u32 frontend::options::forceBodyRollMoved(App* app, u32 item)
{
    Arena arena(app);
    return onExclusiveForceMoved(arena, item, gameSettings(arena).forceBodyRoll, gameSettings(arena).forceRoadGrip,
                                 kRoadGripSlider);
}

nfs::u32 frontend::options::forceRoadGripMoved(App* app, u32 item)
{
    Arena arena(app);
    return onExclusiveForceMoved(arena, item, gameSettings(arena).forceRoadGrip, gameSettings(arena).forceBodyRoll,
                                 kBodyRollSlider);
}

}
