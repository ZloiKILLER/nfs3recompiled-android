#ifndef NFS3HP_NATIVE_FRONTEND_LOOPB_H
#define NFS3HP_NATIVE_FRONTEND_LOOPB_H

#include "native_frontend.h"
#include "native_arena.h"

/* native_frontend_raceloop.cpp's typed functions (the race's loop around the simulation: laps and
 * standings, the race's end, the replay's record, the views, the pause's frame), which other files
 * call as C++.  Its result is what the callers read (none for a function that returns void). */
namespace nfs3hp
{
namespace frontend
{
namespace raceloop
{

using App = nfs::App;
using u32 = nfs::u32;

// The game's 0x4bc100: the view a player's race HUD is drawn in, by the form.
u32 viewForHud(App* app, u32 form);
// The game's 0x4bc130: the view a player's scene is drawn in, by the form.
u32 viewForScene(App* app, u32 form);
// The game's 0x4bc560: the pointer shown while the mouse moves, hidden 640 ticks after.
void pointerIdle(App* app);
// The game's 0x4bc620: the frame ended, told whether it is the first under a pause.
void endFrame(App* app, u32 paused, bool toWindow);
// The game's 0x4bc650: the race's text and its count drawn.
void textAndCount(App* app);
// port: the race's last frame flipped, if it is not yet.
void frameShown(App* app);
// The game's 0x4bc680: the frame of a paused race, the menu over it if `menu`.
u32 pauseDraw(App* app, u32 menu);
// The game's 0x4bc820: nothing.
void nothing(App* app);
// The game's 0x4bc980: the race's drawing started, its arena made.
void drawStart(App* app);
// The game's 0x4bc990: the arena let go, the drawing ended.
void drawEnd(App* app);
// The game's 0x4bc9a0: the replay's mode back to 0.
void replayModeOff(App* app);
// The game's 0x4bc9b0: 32 bytes packed, the length to `length`; the packed row's place.
u32 packRow(App* app, u32 row, u32& length);
// The game's 0x4bca80: and back, the bytes read to `length`; the row's place.
u32 unpackRow(App* app, u32 packed, u32& length);
// The game's 0x4bcb90: the race's start: the record cleared, or played from the top.
void replayStart(App* app);
// The game's 0x4bcd60: the race's end: the replay saved while it was recording.
void replayEnd(App* app);
// The game's 0x4bcda0: a block's four rows (128 bytes at `block`, handed by value) packed onto the record.
void storeBlock(App* app, u32 block);
// The game's 0x4bcee0: a block's four rows (0x80 bytes) taken off the record into `block`.
void takeBlock(App* app, nfs::u8* block);
// The game's 0x4bd000: this tick's controls of a player onto his block, 32 of them packed away;
// the port's `portBits` added to the recorded buttons' byte (the steering flag, replayCarTask's).
void recordControls(App* app, u32 player, nfs::u8 portBits = 0);
// The game's 0x4bd090: a player's controls for this tick off the record, the television told.
void playControls(App* app, u32 player);
// The game's 0x4bd380: a car's task each tick: the ghost of the player's own, the record or its playback.
void replayCarTask(App* app, u32 car);
// The game's 0x4bd3f0: the pointer in the middle of a choice of the strip of four.
u32 pointerAtChoice(App* app, u32 choice);
// The game's 0x4bd9d0: the worth an event gives a car, the most kept.
u32 noteEvent(App* app, u32 worth, u32 index);
// The game's 0x4bda00: each car's worth into this moment's row, the most kept.
void recordEvents(App* app);
// The game's 0x4be020: the next number of a text at *cursor (the caller's word), the cursor moved on.
u32 readNumber(App* app, u32* cursor);
// The game's 0x4be5e0: all the race's views from the mode's size and the form's mirror.
u32 viewsLayout(App* app, u32 form);
// The game's 0x4bed20: a view's projection (the angle, whether mirrored) and clip.
u32 useWithProjection(App* app, u32 view, u32 angle, u32 mirrored);
// The game's 0x4bed50: only a view's projection.
void projectionOnly(App* app, u32 view, u32 angle, u32 mirrored);
// The game's 0x4bed70: only a view's clip.
u32 useClip(App* app, u32 view);
// The game's 0x4c4820: the config saved.
void saveConfig(App* app);
// The game's 0x4c4830: everything the race holds, let go.
u32 teardown(App* app);
// The game's 0x4c4d80: the race told to stop.
u32 stop(App* app);
// The game's 0x4c4de0: whether a player's asked and the race may stop now; it is stopped then.
u32 asked(App* app, u32 key);
// The game's 0x4c9d90: the records at their table cleared.
u32 clearRecords(App* app);
// The game's 0x4cdd00: the standings emptied, then made.
void standingsStart(App* app);
// The game's 0x4cdd30: the qsort's comparison of the cars at *a and *b.
u32 compareCars(App* app, u32 a, u32 b);
// The game's 0x4cde00: the places: those still in it sorted, 0 for the others.
void standingsUpdate(App* app);
// The game's 0x4cded0: a car's place.
u32 placeOf(App* app, u32 car);
// The game's 0x4cdee0: how many a place is among.
u32 racerCount(App* app);
// The game's 0x4cdef0: the car a place ahead of `place` from 2 on.
u32 carInPlace(App* app, u32 place);
// The game's 0x4cdf10: the performance summary's times of a car.
u32 performanceTimes(App* app, u32 car);
// The game's 0x4ce280: a car's task each tick: its lap's top speed, the lap's end and time, how far on.
void carTask(App* app, u32 car);
// The game's 0x4ce5a0: a car the race ended before it was home: its order and made-up times.
void estimateRest(App* app, u32 car);
// The game's 0x4ce750: the race over: the states set, those still racing given their order.
void closeRace(App* app, u32 state);
// The game's 0x4ce800: a list's cars, but those home or out, to a state.
void setStates(App* app, u32 list, u32 count, u32 state);
// The game's 0x4ce840: whether everyone not out is home long enough.
u32 allFinishedKnockout(App* app);
// The game's 0x4ce8e0: whether everyone is home long enough; the short times cleared then.
u32 allFinishedTimed(App* app);
// The game's 0x4ce960: whether knockout's sides are done.
u32 allFinishedSides(App* app);
// The game's 0x4ceae0: each tick: whether the race has ended, then it is closed.
void checkRaceEnd(App* app);
// The game's 0x4ceb50: times too short to be true, gone.
void clearShortTimes(App* app);
// The game's 0x4d5d10: the drawn flag cleared.
u32 clearDrawnFlag(App* app);
// The game's 0x4dbce0: the projection a view asks for: its place and size, the angle and whether mirrored.
void setProjection(App* app, u32 x, u32 y, u32 width, u32 height, u32 angle, u32 mirrored);

}  // namespace raceloop
}  // namespace frontend
}  // namespace nfs3hp

#endif
