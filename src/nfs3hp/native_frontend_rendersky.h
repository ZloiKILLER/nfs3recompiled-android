#ifndef NFS3HP_NATIVE_FRONTEND_RENDA_H
#define NFS3HP_NATIVE_FRONTEND_RENDA_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_rendersky.cpp's typed functions (the race's sky and what stands with it: the fog's
 * states, the sky's rings, the sun, the sky's colour, the dome's grid and its flashes, the sky's
 * polygon list's ends, a quad's record, the sparks on the screen, a string's width in the race's
 * font), which other files call as C++.  Each gives back what the game's function leaves
 * in eax. */
namespace nfs3hp
{
namespace frontend
{
namespace rendersky
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x470a60: the fog's amount, as fogDensity was last given it.
u32 fogAmount(App* app);
// The game's 0x470aa0: render state 0xf, the fog's colour, set and kept on a driver with a depth bias.
void fogColour(App* app, u32 colour);
// The game's 0x470ad0: render state 0xe for the fog's amount, kept, on a driver with a depth bias.
void fogDensity(App* app, u32 amount);
// The game's 0x470b20: the same, times `times`, the amount not kept; edx left the state's value.
void fogDensityTimes(App* app, u32 amount, u32 times);
// The game's 0x470b70: the fog's colour and amount both.
void fogBoth(App* app, u32 colour, u32 amount);
// The game's 0x470b90: the fog as a race starts: the amount unknown, no colour, state 0xe 0.
void fogReset(App* app);
// The game's 0x476fb0: how wide the string at `text` is drawn in the race's font.
u32 stringWidth(App* app, const char* text);
// The game's 0x4774b0: the current spark set's sparks put on the screen, those run out gone.
u32 sparksOnScreen(App* app);
// The quad 0x478cb0 makes a polygon's record of: its four vertices (eight dwords each, at their addresses in the
// game's memory), their four colours and its flag (0: no depth).
struct QuadSource
{
    u32 vertices[4];
    u32 colours[4];
    u32 flag;
};
// The game's 0x478dc0: the view's rectangle at 0x6fdc40, its right and bottom for its sizes.
u32 viewRectangle(App* app);
// The game's 0x479080: the sky's polygon list started, a mark first.
u32 skyListStart(App* app);
// The game's 0x4790d0: the list ended and kept for pass `pass`, a new one started.
void skyListKeep(App* app, u32 pass);
// The game's 0x479100: the list ended with a mark, its two ends to `out` (esi).
void skyListEnd(App* app, u32* out);
// The game's 0x479160: a band's three points (nine floats) from view `view` to `points`, raised by the float `rise`,
// the upper one `upperLength` long, its turn to `turn`.
u32 bandPoints(App* app, u32 view, u32 rise, u32 upperLength, float* points, u32 turn);
// The game's 0x4792e0: `count` points (three floats each) to `out`, on from the two at `in` and as far apart.
void curvePoints(u32 count, const float* in, float* out);
// The game's 0x479370: `count` points at `points` as vertices at `vertices` by view `view`'s camera, their clip codes
// to `codes`, in `colour`.
u32 bandVertices(App* app, u32 count, u32 view, u32 points, u32 vertices, u32 codes,
                   u32 colour);
// The game's 0x479500: a ring's two curves of nine points from view `view`, at the float `height`, the upper
// `upperLength` on, the turn to `turn`; with `ring` (the port's wide sky change) on the circle rather than a
// line.
u32 ringPoints(App* app, u32 view, u32 height, u32 upperLength, u32 turn, u32 upperCurve,
                 u32 lowerCurve, bool ring);
// The game's 0x479680: the ring of the sky's gradient from view `view`.
u32 skyGradientRing(App* app, u32 view);
// The game's 0x479860: `colour` with the fog's share of its colour, on a driver without a depth bias.
u32 foggedColour(App* app, u32 colour);
// The game's 0x4799d0: the ring of the fog's haze from view `view`.
u32 skyHazeRing(App* app, u32 view);
// The game's 0x479b90: the ring of the clouds from view `view`.
u32 skyCloudRing(App* app, u32 view);
// The game's 0x479ed0: the sun's quad for view `view`, when the track has one.
u32 sun(App* app, u32 view);
// The game's 0x47a4c0: whether the sky goes flat for car `car`'s view, the fog's colour set either way.
u32 skyFlat(App* app, u32 car);
// The game's 0x47adc0: the point at `point`'s height from its distance, down the sky's curve.
void pointHeight(App* app, u32 point);
// The game's 0x47ae10: the dome's grid made as the track loads.
u32 cloudGrid(App* app);
// The game's 0x47b350: the sky's flashes as a race starts.
u32 flashesReset(App* app);
// The game's 0x47b390: the same, for another caller.
u32 flashesResetAgain(App* app);
// The game's 0x47b3a0: the flash on the dome's grid, three by three about its cell.
u32 flashOnGrid(App* app);
// The game's 0x47b4f0: `count` points at `points` as vertices at `vertex` by view `view`'s camera, their colours and
// corners from `corners` moved by the floats `moveU` and `moveV`.
u32 domeVertices(App* app, u32 view, u32 count, u32 points, u32 corners, u32 vertex, u32 moveU,
                   u32 moveV);
// The game's 0x47b5c0: the sky's weather up to the race's tick: flashes, their thunder, the clouds' drift.
u32 skyWeather(App* app);

// The same on what the caller holds, with the same arithmetic.
namespace host
{
// The game's 0x478cb0: the polygon's record at `polygon` made a quad of the four vertices `quad` names, their
// four colours and its flag.
u32 quadRecord(App* app, u32 polygon, const QuadSource& quad);
// pointHeight of the point's three floats.
void pointHeight(App* app, float* point);
}  // namespace host

}  // namespace rendersky
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
