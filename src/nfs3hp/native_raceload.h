#ifndef NFS3HP_NATIVE_RACELOAD_H
#define NFS3HP_NATIVE_RACELOAD_H

#include "native_arena.h"

#include <game_extended.h>

#include <cstdint>

/* native_raceload.cpp's typed functions that other files call as C++.  A bool result of one that
 * calls on is always true, an optional one always holds a value. */
namespace nfs3hp
{
namespace raceload
{

// The game's 0x42ce10: car's distance into the race (+8) from its laps and node.
void setRaceDistance(nfs::App* app, nfs::u32 car);
// The game's 0x42cff0: the frame counter modulo 32, in 32nds -- what its thunk leaves on the x87's stack.
nfs::ExtendedResult fractionOfFrame(nfs::App* app);
// The game's 0x42d160: car's shadow and lights' frame placed; false when it has no shadow.
bool placeShadow(nfs::App* app, nfs::u32 car);
// The game's 0x42d500: a hook that does nothing.
void noHook(nfs::App* app);
// The game's 0x42d520: another hook that does nothing.
void noHook2(nfs::App* app);
// The game's 0x42d7f0: the message box closed and the message lines with it.
void closeAllMessages(nfs::App* app);
// The game's 0x42dd00: the race controls' tick taken from the game's timer, if it was given.
void stopTick(nfs::App* app);
// The game's 0x42dd60: whether the corner (the three signs) of other's box is inside box's.
bool cornerIn(nfs::App* app, nfs::u32 box, nfs::u32 other, std::int32_t firstSign,
              std::int32_t secondSign, std::int32_t thirdSign);
// The game's 0x42e010: cornerIn the other way round, box's corner in other's box.
bool cornerInBack(nfs::App* app, nfs::u32 box, nfs::u32 other, std::int32_t firstSign,
                  std::int32_t secondSign, std::int32_t thirdSign);
// The game's 0x42e2c0: cornerIn with the corner from other's axes worked out the other way about.
bool cornerIn2(nfs::App* app, nfs::u32 box, nfs::u32 other, std::int32_t firstSign,
               std::int32_t secondSign, std::int32_t thirdSign);
// The game's 0x42e4f0: cornerInBack worked out as cornerIn2 is.
bool cornerInBack2(nfs::App* app, nfs::u32 box, nfs::u32 other, std::int32_t firstSign,
                   std::int32_t secondSign, std::int32_t thirdSign);
// The game's 0x42ee10: car hits the wall (its normal, its point) at point; false when it moved away.
bool hit(nfs::App* app, nfs::u32 car, nfs::u32 point,
                        nfs::u32 normal, nfs::u32 wall);
// The game's 0x42efe0: car's box against the wall of normal through point within the float at
// `reach` (the address of the word the code pushes); what hit gave, or 0.
nfs::u32 boxHits(nfs::App* app, nfs::u32 car, nfs::u32 normal,
                                  nfs::u32 point, nfs::u32 reach);
// The same two on host pointers -- the three floats of each vector, and the reach's float, where the
// caller holds them (its own, or the arena's) -- with the same arithmetic; the car stays the
// arena's.
namespace host
{
bool hit(nfs::App* app, nfs::u32 car, const float* point, const float* normal,
                        const float* wall);
nfs::u32 boxHits(nfs::App* app, nfs::u32 car, const float* normal,
                                  const float* point, const float* reach);
}  // namespace host
// The game's 0x42f280: the cars a and b's collision at point answered; true (it calls nothing that stops).
void respond(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 point);

// The game's 0x42c530: the race's cars put back on the grid and their driving reset.
void restartCars(nfs::App* app);
// The game's 0x42c660: the cars' slots cleared.
void raceSlotsCleared(nfs::App* app);
// The game's 0x42c700: the race's cars loaded.
void raceCarsLoaded(nfs::App* app);
// The game's 0x42c7f0: the race's time step picked.
void timeStepPicked(nfs::App* app);
// The game's 0x42c830: the cars' tasks added.
void carTasksAdded(nfs::App* app);
// The game's 0x42cab0: the cars' tasks removed.
void carTasksRemoved(nfs::App* app);
// The game's 0x42cc20: the car's lap counted.
void lapsCounted(nfs::App* app, nfs::u32 car);
// The game's 0x42ce70: the race's cars updated.
void raceCarsUpdated(nfs::App* app);
// The game's 0x42d790: the message box opened and its lines made afresh.
void messagesOpened(nfs::App* app);
// The game's 0x42d800: the messages cleared.
void messagesCleared(nfs::App* app);
// The game's 0x42d810: the typed message at `text` sent.
void typedMessageSent(nfs::App* app, const char* text);
// The game's 0x42d9b0: the message lines shown.
void messageLinesShown(nfs::App* app);
// The game's 0x42dc20: the race controls' thread's work, for ever.
void raceControlsRun(nfs::App* app);
// The game's 0x42dc60, the game's timer's call: the ticks counted, every fourth the race controls woken.
void countTick(nfs::App* app);
// The game's 0x42d710: the message text `text` (`bytes` long, after its first byte) sent to every other
// machine of a network race but machine `from`, and added to the message lines; the message lines' head.
nfs::u32 sendToOthers(nfs::App* app, nfs::u32 from, nfs::u32 text,
                                     nfs::u32 bytes);
// The game's 0x42dc20: raceControlsRun as a thread's function; `parameter` as it came.
void raceControlsThread(nfs::App* app);
// The game's 0x42dc40: the race controls' thread woken.
void raceControlsWoken(nfs::App* app);
// The game's 0x42dcb0: the race controls' tick started.
void controlsTickStarted(nfs::App* app);

}  // namespace raceload
}  // namespace nfs3hp

#endif
