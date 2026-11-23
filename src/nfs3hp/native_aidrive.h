#ifndef NFS3HP_NATIVE_AIDRIVE_H
#define NFS3HP_NATIVE_AIDRIVE_H

#include "native_arena.h"

#include <optional>

/* native_aidrive.cpp's typed functions that other files call as C++.  Each may call
 * the game's other functions as C++.  Where one answers with "what the code
 * leaves in eax", that is the eax its thunk leaves. */
namespace nfs3hp
{
namespace aidrive
{

// The game's 0x404d30: a cop's start in Hot Pursuit: the slice behind it to [sliceOut], its place to [placeOut].
void placeCopAtStart(nfs::App* app, nfs::u32 cop, nfs::u32 sliceOut,
                     nfs::u32 placeOut);
// The game's 0x405220: cop put back behind the race's leader (on the road where `putBack` asks).
void jumpBehind(nfs::App* app, nfs::u32 cop, bool putBack);
// The game's 0x405740: a cop's driver, by its state.
void driveCop(nfs::App* app, nfs::u32 cop);
// The game's 0x405c80: the first human's car within 50 slices of slice, or 0.
nfs::u32 humanNearSliceOf(nfs::App* app, nfs::u32 slice);
// The game's 0x405cd0: whether a traffic car on the road is out of every human's sight.
bool unwatched(nfs::App* app, nfs::u32 car);
// The game's 0x405d40: an extra car brought onto the road, its life a random share of traffic's.
void trafficStartDone(nfs::App* app, nfs::u32 car);
// The game's 0x405dc0: an extra car taken off the road (a traffic car's and a cop's own leaving).
void takeOff(nfs::App* app, nfs::u32 car);
// The game's 0x405e20: an extra car's step (a traffic car's, a cop's, 0 for any other); what it gives.
nfs::u32 stepExtraCar(nfs::App* app, nfs::u32 car);
// The game's 0x405fd0: car's reversing set by `how` for `frames`.
void setReversing(nfs::App* app, nfs::u32 car, nfs::u32 how, nfs::u32 frames);
// The game's 0x406120: car, moving and slower than 10, turns its reversing over; whether it did.
bool reverseIfSlow(nfs::App* app, nfs::u32 car);
// reverseIfSlow for a caller that ignores its answer; always true.
inline void reverseWhenSlowDone(nfs::App* app, nfs::u32 car)
{
    reverseIfSlow(app, car);
}
// The game's 0x406e50: the way car goes, to the three floats at `out` (the code's esi); always true.
void wayToGoFor(nfs::App* app, nfs::u32 car, nfs::u32 out);
// The game's 0x4088f0: the computer's car's step, each frame; always true.
void stepCar(nfs::App* app, nfs::u32 car);
// The game's 0x405e60: the AI's driving tuning set as a race starts.
void tuneDriving(nfs::App* app);

// placeCopAtStart and wayToGoFor on host pointers: the slice's word and the place's three, the way's
// three floats, where the caller holds them.
namespace host
{
void placeCopAtStart(nfs::App* app, nfs::u32 cop, nfs::u32* sliceOut, nfs::u32* placeOut);
void wayToGoFor(nfs::App* app, nfs::u32 car, float* out);
// The game's 0x406160: as reverseIfSlow (0x406120), where the car's nose also points down along the three
// floats at `down`.
void reverseIfTipped(nfs::App* app, nfs::u32 car, const float* down);
}  // namespace host

}  // namespace aidrive

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
