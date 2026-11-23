#ifndef NFS3HP_PORT_HUD_H
#define NFS3HP_PORT_HUD_H

#include "native_arena.h"
#include "port.h"

#include <initializer_list>

/* The race HUD, rewritten as the port's own, without the x87 (port.h says
 * how; port_hud.cpp): its gauges, needles and the track's map, one function
 * at a time.  The arithmetic is the host's doubles rounded to a float where
 * the game stores a float (the game's single-precision race is not followed:
 * only what is drawn sees it), as port_view.h has it.
 *
 * Each function here is a typed core the game's code calls by name, as C++. */
namespace nfs3hp
{
namespace port
{
namespace hud
{

// The game's 0x487350: group `group`'s records added to with the four integers as floats (`fourth` the word the
// call pushes).
void fourIntegersAppendedOf(App* app, u32 group, u32 first, u32 second, u32 third, u32 fourth);
// 0x485180's core (labelTextSet).
void labelTextSetOf(App* app, u32 group, u32 slot, u32 shown, u32 record);
// The game's 0x485a60: the gap between the cars `first` and `second`.
u32 standingsGapOf(App* app, u32 first, u32 second);

/* The typed cores, called as C++ by the HUD's own code and the menus' (native_frontend_hudelements, _hudx, _loopa, ...);
 * Each takes what its callers hand it and the words the call
 * pushes, as C++ values (what the code writes back into its own words, nothing reads after it). */

// The game's 0x4844c0: the HUD's pane of group `group` set up for a frame (the three words after it are the
// caller's, not read).
void hudPaneSetOf(App* app, u32 group);
// The game's 0x484040: the loading screen's text set up; `passed` back, as it came.
int32_t loadingTextOf(App* app, u32 passed);
// The game's 0x484070: the race HUD set up as a race starts (the two words the caller hands are not
// read).
void hudStartedOf(App* app);
// The game's 0x484b70: the HUD's four scales set from the screen's width: the width.
int32_t screenScalesOf(App* app);
// The game's 0x485c20: the float at `b` into `a`, rounded as a float's load and store, and `a`'s old bits into `b`.
void floatsSwappedOf(App* app, u32* a, u32* b);
// The game's 0x485f20: segment `segment` (four words) clipped to rectangle `rect` (four words) into `out`, its
// flags at `flagsAt`: the clip's answer.
u32 segmentClippedOf(App* app, const u32* segment, const u32* rect, u32* out, uint8_t* flagsAt);
// The game's 0x486df0: a quad of a box's floats (its ten words as the call pushes them).
void floatsQuadOf(App* app, const arena::Words& words);
// The game's 0x486f70: a quad from the stack's ten words.
int32_t stackQuadOf(App* app, const arena::Words& words);
// The game's 0x4870c0: a rectangle's quad: the rectangle's six words at `rect`, `colour`, on `surface`.
int32_t rectangleQuadOf(App* app, const u32* rect, u32 colour, u32 surface);
// The game's 0x487620: group `group`'s quad (ten words: the sides, the texture's corners, the colour, the surface)
// clipped to the group's rectangle and drawn, mode 2 cut by the group's other rectangles too: true when nothing was
// left of it to draw.
bool gaugeQuadOf(App* app, u32 group, u32 mode, const arena::Words& words);
// The game's 0x4897f0: text `text` at scale `scale` in `colour`, aligned by `mode` at `x` (+`dx`), `y`.
int32_t textAlignedOf(App* app, u32 text, u32 scale, u32 colour, u32 x, u32 dx, u32 y, u32 mode);
// The same of a text on the host.
int32_t textAlignedHostOf(App* app, const char* text, u32 scale, u32 colour, u32 x, u32 dx, u32 y, u32 mode);
// The game's 0x489b30: a list of `count` rows, `chosen` (1 on) and the last (`total` - 1) in colours of their own, between `top` and `bottom` at `x`.
int32_t listRowsOf(App* app, u32 count, u32 chosen, u32 total, u32 scale, u32 colourRow, u32 colourChosen, u32 colourLast, u32 top, u32 bottom, u32 x);
// The game's 0x489c40: `time` (ms) as seconds and tenths with the language's lines, at `x`, `y`.
int32_t timeTextOf(App* app, u32 time, u32 colour, u32 colourSecond, u32 x, u32 y, u32 scale);
// The game's 0x489d70: a percentage of the float `value` (its bits) with the language's line (`first`: the first), drawn aligned.
int32_t percentTextOf(App* app, u32 value, u32 first, u32 scale, u32 colour, u32 x, u32 top);
// The game's 0x489e00: view `view`'s rev counter for `revs` of the car's limit `limit`, the needle in `colour`.
void indicatorQuadOf(App* app, u32 view, u32 revs, u32 limit, u32 colour);
// The game's 0x48a220: indicator `index`'s corners from `angle` (its bits), in `colour`.
int32_t indicatorGeometryOf(App* app, u32 index, u32 angle, u32 colour);
// The game's 0x48a3a0: place `place` among `among` with the language's letters.
int32_t rankTextOf(App* app, u32 place, u32 among, u32 scaleSuffix, u32 scaleMain, u32 colour, u32 left, u32 right, u32 top, u32 mode);
// The game's 0x48a660: group `group`'s list of labels.
void labelRowsOf(App* app, u32 group, u32 scale, u32 left, u32 right, u32 top);
// The game's 0x48ae70: the standings of view `group`.
void standingsOf(App* app, u32 scale, u32 left, u32 top, u32 group);
// The game's 0x48b5f0: the car `other` marked on view `view`'s markers box as `car` sees it, the box in `colour`:
// 1, or 0 when it is out of reach.
int32_t markersOf(App* app, u32 view, u32 car, u32 other, u32 colour);
// The game's 0x48cc60: gauge `gauge`'s box round (x, y), `width` and `height` from it (floats' bits), in `quadColour`:
// true when nothing was left of it to draw.
bool boxOf(App* app, u32 gauge, u32 quadColour, u32 x, u32 y, u32 width, u32 height);
// The game's 0x48d110: group `group`'s map views set.
void hudViewsOf(App* app, u32 group);
// The game's 0x48d4c0: view `view`'s track map round the car `car` (the two words after them are the caller's, not read).
void mapPointsOf(App* app, u32 view, u32 car);
// The game's 0x48e790: view `view`'s map pane stepped.
void paneStepOf(App* app, u32 view);
// The game's 0x48ea20: view `view`'s zoom stepped (`step` 0 up, 1 down).
void zoomStepOf(App* app, u32 view, u32 step);

}  // namespace hud
}  // namespace port

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
