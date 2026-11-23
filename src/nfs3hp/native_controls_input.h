#ifndef NFS3HP_NATIVE_CONTROLS_INPUT_H
#define NFS3HP_NATIVE_CONTROLS_INPUT_H

#include "native_arena.h"

/* native_controls_input.cpp's typed functions that other files call as C++.  A joystick's number 16
 * is all of them, 19 every device. */
namespace nfs3hp
{
namespace controls
{

/* An axis's dead zone or saturation in percent, and where DirectInput
 * answered, the remainder of its hundredths. */
struct Zone
{
    nfs::u32 percent;
    std::optional<nfs::u32> remainder;
};

// The game's 0x434fd0: DirectInput stopped: the mouse let go and released, the keyboard, each
// joystick, then DirectInput itself.
void stopInput(nfs::App* app);
// The game's 0x4352d0: the pointer's bounds, and the pointer put back inside them, where there is a
// mouse.
void boundPointer(nfs::App* app, nfs::u32 left, nfs::u32 top, nfs::u32 right,
                  nfs::u32 bottom);
// The game's 0x435310: the mouse read and handed out to [buttonsAt], [xAt], [yAt] and [wheelAt] (none
// for 0); eax as the code leaves it.
nfs::u32 mouseRead(nfs::App* app, nfs::u32 buttonsAt, nfs::u32 xAt,
                                    nfs::u32 yAt, nfs::u32 wheelAt);
// The game's 0x434f20: DirectInput started, where it is not, and the mouse opened.
void startInputCore(nfs::App* app);
// The game's 0x435600: the joysticks, looked for once, and acquired: how many there are.
nfs::u32 lookForJoysticks(nfs::App* app);
// The game's 0x435690: joystick `joystick` described, where it is not yet: its record, or 0.
nfs::u32 describe(nfs::App* app, nfs::u32 joystick);
// The game's 0x4358f0: joystick `joystick` read into the DIJOYSTATE at `state`: `state`, or 0.
nfs::u32 readState(nfs::App* app, nfs::u32 joystick, nfs::u32 state);
// The game's 0x435b40: joystick `joystick`'s axis `axis`'s dead zone (`which` 0) or saturation set to
// `percent`.
Zone setZone(nfs::App* app, nfs::u32 joystick, nfs::u32 axis, nfs::u32 which,
             nfs::u32 percent);
// setZone for a caller that reads what the game's code leaves in eax: the percent, or -1.
inline nfs::u32 zoneSet(nfs::App* app, nfs::u32 joystick,
                                         nfs::u32 axis, nfs::u32 which, nfs::u32 percent)
{
    return setZone(app, joystick, axis, which, percent).percent;
}
// The game's 0x435d20: joystick `joystick`'s effects stopped and its actuators on, where it has
// force feedback.
void actuatorsOnFor(nfs::App* app, nfs::u32 joystick);
// The game's 0x435d90: joystick `joystick`'s actuators off, where it has force feedback.
void actuatorsOffFor(nfs::App* app, nfs::u32 joystick);
// The game's 0x435df0: joystick `joystick`'s force-feedback gain set to `percent`.
void gain(nfs::App* app, nfs::u32 joystick, nfs::u32 percent);
// The game's 0x435f10: an effect made on joystick `joystick` from the description `description` (words):
// its number, or -1.
nfs::u32 makeEffect(nfs::App* app, nfs::u32 joystick,
                                     const nfs::u32* description);
// The game's 0x4361e0: effect `effect` (0 or more) started, once: whether it plays.
nfs::u32 startOnce(nfs::App* app, nfs::u32 word);
// What startOnce leaves of effect `effect`: whether its record says it plays.
bool effectStarted(nfs::App* app, nfs::u32 effect);
// The game's 0x436230: effect `effect` (0 or more) stopped.
nfs::u32 stopOne(nfs::App* app, nfs::u32 word);
// The game's 0x436310: effect `effect` (0 or more) unloaded from its joystick: its HRESULT.
nfs::u32 unloadOne(nfs::App* app, nfs::u32 word);
// The game's 0x436330: effect `effect` (0 or more) changed where it is asked to (not null), from the
// words there -- the direction and the duration made DirectInput's in place -- and with `how` started
// or downloaded: whether anything changed.
bool changeEffect(nfs::App* app, nfs::u32 effect, nfs::u32 how,
                                 nfs::u32* direction, nfs::u32* duration, const nfs::u32* gain,
                                 const void* parameters, const nfs::u32* trigger, const nfs::u32* envelope);
// The game's 0x436930: the window's WM_SETCURSOR handler while the mouse is open, handed the window
// procedure's six words: 1.
nfs::u32 setCursorHandled(nfs::App* app, nfs::u32 window, nfs::u32 hwnd, nfs::u32 message,
                          nfs::u32 wParam, nfs::u32 lParam, nfs::u32 result);

namespace host
{
// The size of the record readState fills: a DIJOYSTATE (0x50 bytes) and the game's own after it, to 0x84.
constexpr nfs::u32 kJoystickStateWords = 0x21;
// readState into a record the caller holds (kJoystickStateWords words): whether the joystick was read.
bool readState(nfs::App* app, nfs::u32 joystick, nfs::u32* state);
// mouseRead handing out to host pointers, none for those not asked for; 0 where there is no mouse
// (where the game's code leaves the buttons' address, which no caller reads).
nfs::u32 mouseRead(nfs::App* app, nfs::u32* buttons, nfs::u32* x,
                                  nfs::u32* y, nfs::u32* wheel);
}  // namespace host

}  // namespace controls

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
