#ifndef NFS3HP_NATIVE_FRONTEND_WATC_H
#define NFS3HP_NATIVE_FRONTEND_WATC_H

#include "native_frontend.h"
#include "native_arena.h"
#include <cstdint>

/* native_frontend_debugscreen.cpp's typed functions (TAPI's stubs, the debug screen's drawing), which other
 * files call as C++.  Each calls the game's other functions as C++; its
 * result is what the game's function leaves in eax.
 * A function that takes the address of the words pushed for it (`arguments`: a format's) reads them
 * there. */
namespace nfs3hp
{
namespace frontend
{
namespace debugscreen
{

using App = nfs::App;
using u32 = nfs::u32;
using s32 = nfs::s32;

// The game's 0x5236c0: shaperowbytes: a shape's bytes a row, by its type's bits and alignment.
u32 shapeRowBytes(App* app, u32 shape);
// The game's 0x523760: a pixel with its alpha: a 16-bit window blended in place at once.
void putPixel(App* app, u32 x, u32 y, u32 colour);
// The game's 0x5239ec: a 4-bit shape's rows through a blending table onto 8-bit pixels: `arguments` the seven
// words its caller pushes (the table, from, to, the pairs, the rows, the two skips), which it changes.
void blend4To8(App* app, u32* arguments);
// The game's 0x523b00: writepixel: a colour already in the window's format, at its depth.
void writePixel(App* app, u32 x, u32 y, u32 colour);
// The game's 0x52b6c0: a rect's clip, each edge held inside its width and height.
u32 setRectClip(App* app,
                  u32 rect, u32 leftAsked, u32 topAsked, u32 rightAsked, u32 bottomAsked);
// The game's 0x52b720: a box's outline, its corners in any order, as four filled rects.
u32 drawBox(App* app, u32 left, u32 top, u32 right, u32 bottom, u32 colour);
// The game's 0x52b860: a line of text centred, the pen put back.
u32 textCentred(App* app, u32 text, u32 y);
// The game's 0x52b8b0: a rect's clip to all of it.
u32 clipWholeRect(App* app, u32 rect);
// The game's 0x52b8d0: the memory viewer on the window driver's table.
u32 viewerOnWindow(App* app);
// The game's 0x52bb20: the memory viewer on the mono driver's table.
u32 viewerOnMono(App* app);
// The game's 0x52b8e0: the debug window's start.
u32 windowStart(App* app);
// The game's 0x52b8f0: and its end.
u32 windowEnd(App* app);
// The game's 0x52b910: the window driver's sizes: 0 and 1 in characters of 8 pixels, 2 and 3 in pixels.
u32 windowSize(App* app, u32 which);
// The game's 0x52b9d0: the driver's hook that does nothing.
u32 nothing52b9d0(App* app);
// The game's 0x52b9e0: a shape drawn on black.
u32 blitOnBlack(App* app, u32 shape, u32 x, u32 y);
// The game's 0x52ba00: the text's colours by the debug screen's numbers.
void setTextColours(App* app, u32 ink, u32 paper);
// The game's 0x52ba70: a debug-screen colour, one of the CGA's by its number, in the window's format.
u32 debugColour(App* app, u32 colour);
// The game's 0x52bac0: the window driver's key: one waited for, its letter in capitals.
u32 windowWaitKey(App* app);
// The game's 0x52baf0: a filled box in character cells, in a debug colour.
u32 fillCells(App* app, u32 left, u32 top, u32 wide, u32 high, u32 colour);
// The game's 0x52bb50: the mono driver's sizes.
u32 monoSize(App* app, u32 which);
// The game's 0x52bb80: the mono screen cleared.
void monoClearJump(App* app);
// The game's 0x52bb90: a shape centred on the cleared screen, on black.
u32 showCentred(App* app, u32 shape);
// The game's 0x52bbf0: the mono screen's attribute, from a debug colour.
u32 monoAttribute(App* app, u32 colour);
// The game's 0x52bd00: a debug colour's mono attribute.
u32 monoAttributeOf(App* app, u32 colour);
// The game's 0x52bd20: the mono driver's key: as the window's.
u32 monoWaitKey(App* app);
// The game's 0x52bd50: a box of spaces on the mono screen.
void monoFill(App* app, u32 left, u32 top, u32 wide, u32 high, u32 colour);
// The game's 0x52e4e0: a line of text at a position.
u32 textAt(App* app, const char* text, u32 x, u32 y);
namespace host
{
// shapeRowBytes of a shape's header in host memory.
u32 shapeRowBytes(App* app, const std::uint8_t* shape);
// The game's 0x52b970: a line printed at a character cell: the column, the row, the format (the game's string, or
// a host string) and its words.
u32 printAtCell(App* app, u32 column, u32 row, u32 format, const arena::Words& words);
u32 printAtCell(App* app, u32 column, u32 row, const char* format, const arena::Words& words);
}  // namespace host
// The game's 0x52ee00: the window's clip, held inside the screen.
u32 setClip(App* app, u32 leftAsked, u32 topAsked, u32 rightAsked, u32 bottomAsked);
// The game's 0x52f318: TAPI32.DLL loaded if it is not, a function looked up into its slot.
u32 tapiFind(App* app, u32 name, u32 slot);
// The game's 0x52f535: lineAnswer.
u32 lineAnswer(App* app, u32 callHandle, u32 userUserInfo, u32 size);
// The game's 0x52f661: lineClose.
u32 lineClose(App* app, u32 line);
// The game's 0x52f969: lineDeallocateCall.
u32 lineDeallocateCall(App* app, u32 callHandle);
// The game's 0x52fb2e: lineDrop.
u32 lineDrop(App* app, u32 callHandle, u32 userUserInfo, u32 size);
// The game's 0x530747: lineGetDevCaps.
u32 lineGetDevCaps(App* app, u32 lineApp, u32 device, u32 apiVersion, u32 extVersion, u32 caps);
// The game's 0x53083d: lineGetDevConfig.
u32 lineGetDevConfig(App* app, u32 device, void* config, u32 deviceClass);
// The game's 0x530a4e: lineGetID.
u32 lineGetID(App* app,
                u32 line, u32 address, u32 callHandle, u32 select, void* deviceId, u32 deviceClass);
// The game's 0x530b4d: lineGetLineDevStatus.
u32 lineGetLineDevStatus(App* app, u32 line, void* status);
// The game's 0x5310be: lineInitialize.
u32 lineInitialize(App* app,
                     u32 lineAppOut, u32 instance, u32 callback, u32 appName, u32 devicesOut);
// The game's 0x5311c0: lineMakeCall.
u32 lineMakeCall(App* app, u32 line, u32 callOut, u32 destination, u32 country, u32 callParams);
// The game's 0x53138f: lineNegotiateAPIVersion.
u32 lineNegotiateAPIVersion(App* app,
                              u32 lineApp, u32 device, u32 lowVersion, u32 highVersion, u32 versionOut, void* extensionId);
// The game's 0x531439: lineOpen.
u32 lineOpen(App* app,
               u32 lineApp, u32 device, u32 lineOut, u32 apiVersion, u32 extVersion, u32 callbackInstance, u32 privileges, u32 mediaModes, u32 callParams);
// The game's 0x531f31: lineSetDevConfig.
u32 lineSetDevConfig(App* app, u32 device, const void* config, u32 size, u32 deviceClass);
// The game's 0x532162: lineSetStatusMessages.
u32 lineSetStatusMessages(App* app, u32 line, u32 lineStates, u32 addressStates);
// The game's 0x5324d2: lineShutdown.
u32 lineShutdown(App* app, u32 lineApp);


}  // namespace debugscreen
}  // namespace frontend

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
