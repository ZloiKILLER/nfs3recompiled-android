#ifndef NFS3HP_NATIVE_GRAPHICS_H
#define NFS3HP_NATIVE_GRAPHICS_H

#include "native_arena.h"

/* native_graphics.cpp's typed functions that other files call as C++.  Each takes its
 * inputs as parameters and gives its result back -- none leaves anything in a register for its
 * caller. */
namespace nfs3hp
{
namespace graphics
{

// The game's 0x431900: the render state `state` set to `value` (stateAnswer for its answer).
void sendState(nfs::App* app, nfs::u32 state, nfs::u32 value);
// The game's 0x431900 as C++ that gives its answer back (the driver's, 1 for a state not sent).
nfs::u32 stateAnswer(nfs::App* app, nfs::u32 state, nfs::u32 value);
// The game's 0x433d40: a quad of a polygon list with colours of its own drawn.
void colouredQuadRecord(nfs::App* app, nfs::u32 record);
// The game's 0x4347d0: a line of a polygon list drawn.
void lineRecord(nfs::App* app, nfs::u32 record);
// The game's 0x482940: player's message box in the HUD, `text` in it.
void messageBox(nfs::App* app, nfs::u32 player, nfs::u32 text);
// messageBox with its result (the last state's last answer).
nfs::u32 messageBoxDrawn(nfs::App* app, nfs::u32 player, nfs::u32 text);
// The game's 0x495230: the loading bar at the per cent in *perCent (the word the code pushes, a float's
// bits; 101 written back there past 100, then the bar's share).
void loadingProgress(nfs::App* app, nfs::u32* perCent);
// Port: whether the loading bar's last move was drawn where it was asked to go -- the bar is paced
// to take its time, and a load all done waits at 100 per cent until this says so.
bool loadingBarReached();
// The game's 0x49c600: a texture of `width` by `height` allocated.
void textureAllocated(nfs::App* app, nfs::u32 width, nfs::u32 height);
// The same with its handle, as the driver gives it, as the result.
nfs::u32 textureHandle(nfs::App* app, nfs::u32 width, nfs::u32 height);
// textureAllocated's handle.
inline nfs::u32 allocatedTexture(nfs::App* app, nfs::u32 width,
                                                  nfs::u32 height)
{
    return textureHandle(app, width, height);
}
// The game's 0x49c620: `texture` given the `width` by `height` 1555 pixels at `pixels`.
void textureUpdated(nfs::App* app, nfs::u32 texture, nfs::u32 pixels,
                    nfs::u32 width, nfs::u32 height);
// The game's 0x4bee80: the screen mode the Screen Size list would have for `width`, 1 for none.
nfs::u32 screenModeFor(nfs::App* app, nfs::u32 width);
// The game's 0x4f8830: the screen's functions kept for the driver.
void screenFunctionsSet(nfs::App* app);
// The game's 0x517610 (the screen's function for a mode that 0x4f8830 keeps): the screen set to `width` by `height`,
// `bits` deep; 1, or 0 when the driver would not open.
nfs::u32 videoModeSet(nfs::App* app, nfs::u32 width, nfs::u32 height,
                                      nfs::u32 bits);

// The game's 0x434a00: a frame ended, the picture flipped if `flip`, flushed if `flush`, and the window cleared for
// the next.  port: `toWindow` the next may be drawn straight to the window (ThrashRenderer::clear).
void frameEnd(nfs::App* app, bool flip, bool flush, bool toWindow = false);
// port: the frame flipped as frameEnd flips it, the window not cleared: the next frame does that.
void frameFlipped(nfs::App* app);
// The game's 0x434b20: the driver waited for and the window taken.
void windowSynced(nfs::App* app);
// The game's 0x434b40: the picture flushed and flipped.
void flushFlip(nfs::App* app);
// The game's 0x459350: a rectangle drawn flat between (left, top) and (right, bottom) in `colour`; what
// THRASH_drawquad gives back.
nfs::u32 flatRectangle(nfs::App* app, nfs::s32 left, nfs::s32 top,
                                        nfs::s32 right, nfs::s32 bottom, nfs::u32 colour);
// The game's 0x459440: the HUD editor's frame about `element` in `colour`.
void editorFrame(nfs::App* app, nfs::u32 element, nfs::u32 colour);
// The game's 0x4bebe0: the clip rectangle drawn in set to x, y, `wide` by `high`; what 0x4bf1b0 gives back.
nfs::u32 clipSet(nfs::App* app, nfs::s32 x, nfs::s32 y,
                                  nfs::s32 wide, nfs::s32 high);
// The game's 0x4be570: screen mode `mode`'s width into *widthAt and height into *heightAt; *zeroAt and
// *alsoZeroAt set to 0.
void modeSized(nfs::App* app, nfs::u32 mode, nfs::u32* zeroAt, nfs::u32* alsoZeroAt,
               nfs::u32* widthAt, nfs::u32* heightAt);
// The game's 0x4be8e0: the quads around the view.
void viewSurround(nfs::App* app);
// The game's 0x4bed90: the screen modes added to the Screen Size list.
void screenModesListed(nfs::App* app);
// The game's 0x4bc160: the race's frame drawn for pass `pass`.
void raceFrameDrawn(nfs::App* app, nfs::u32 pass);
// The game's 0x488a80: the cabin's instruments loaded.
void cabinInstrumentsLoaded(nfs::App* app);
// The same with its result (THRASH_about's record, sprintf's answer, 0 or the gauges' y).
nfs::u32 cabinLoaded(nfs::App* app);
// The game's 0x494bd0: the loading aborted.
void loadingAborted(nfs::App* app);
// The game's 0x494fa0: the loading screen shown (nothing when it is turned off).
void loadingScreenShown(nfs::App* app);
// The game's 0x49bf60: the line mesh at `mesh` flushed; what THRASH_drawlinemesh gives back, the mesh's
// address when there is none.
nfs::u32 lineMeshFlushed(nfs::App* app, nfs::u32 mesh);
// The game's 0x4a35d0: the race taken down, 0x495600 for `extra` nonzero; what the track's letting go gives back.
nfs::u32 raceTakenDown(nfs::App* app, nfs::u32 extra);
// The game's 0x4b5ea0: the texture memory warning for driver type `type`, index `index`.
void textureMemoryWarned(nfs::App* app, nfs::u32 type, nfs::u32 index);
// The game's 0x4b6250: what the game does as it ends; THRASH_restore's answer.
nfs::u32 gameEnded(nfs::App* app);
// The game's 0x4d5cc0: drawing begun, the textures reset first if `reset`, the buffers cleared if `clear`.
void drawingBegun(nfs::App* app, nfs::u32 reset, nfs::u32 clear);
// The game's 0x4d5d30: both buffers cleared.
void clearTwice(nfs::App* app);
// The game's 0x4d5d70: both buffers cleared, then the textures reset.
void clearTwiceAndReset(nfs::App* app);
// The game's 0x4d5d30 and 0x4d5d70 with the driver's last answer (the last clearing's: the flips and the textures'
// reset leave it).
nfs::u32 clearedTwice(nfs::App* app);
nfs::u32 clearedTwiceAndReset(nfs::App* app);
// The game's 0x4d5ed0: the shape `shape` into `texture`, `size` wide at most, `limit` into the height's slot.
void shapeIntoTextureOf(nfs::App* app, nfs::u32 texture, nfs::u32 shape,
                        nfs::u32 size, nfs::u32 limit);
// The game's 0x4d5f40: an art texture of `size`, its format at `formatAt`, cleared if `clear`; its handle.
nfs::u32 artTexture(nfs::App* app, nfs::u32 size, nfs::u32 formatAt,
                                     nfs::u32 clear);
// The game's 0x4d9120: the window taken and cleared.
void windowTakenAndCleared(nfs::App* app);
// The game's 0x4d9140: the picture flushed, flipped and waited for; the tick waited for.
void flipAndWait(nfs::App* app);
// The game's 0x517170: the driver of slot `slot` taken back (its library and pointers); the slot's last word.
nfs::u32 driverSlotUsed(nfs::App* app, nfs::u32 slot);
// The game's 0x517370: the driver in use kept in slot `slot`; the slot's first word's index.
nfs::u32 driverSlotKept(nfs::App* app, nfs::u32 slot);
// The game's 0x517890: window `window` taken and the frame buffer locked for the screen record `screen` (the
// pixels' address kept in the record); 1, or 0 when it would not lock.
nfs::u32 frameBufferLocked(nfs::App* app, nfs::u32 screen,
                                            nfs::u32 window);
// The game's 0x5178d0: the frame buffer let go of.
void frameLockReleased(nfs::App* app);
// The game's 0x524650: the driver closed when it is open, the game's window destroyed too for `destroyWindow`
// (0x524640, the game's end's: true).
void driverClosed(nfs::App* app, bool destroyWindow);
// The game's 0x5244e0, the driver's idle task: THRASH_idle.
void driverIdled(nfs::App* app);
// The game's 0x4d1120: a box drawn behind the 3D card's font's text at x, y, `width` wide.
void textBox(nfs::App* app, nfs::s32 x, nfs::s32 y, float width);
// The game's 0x4c5c00: the "please wait" message put up.
void waitMessage(nfs::App* app);
// The game's 0x4a39f0: its main, with the command line's `argc` and `argv` (the C runtime's start calls it);
// true when it returned.
void gameRun(nfs::App* app, nfs::u32 argc, nfs::u32 argv);

// The game's 0x524640, the driver closed with the window destroyed too at the game's end (an atexit function).
void closeDriverAtExit(nfs::App* app);

}  // namespace graphics

}  // namespace nfs3hp

#endif
