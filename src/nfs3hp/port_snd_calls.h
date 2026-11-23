#ifndef NFS3HP_PORT_SND_CALLS_H
#define NFS3HP_PORT_SND_CALLS_H

#include "native_arena.h"
#include "port.h"

/* The SND library's typed cores the other files call as C++: the banks (port_snd_play.cpp), the master volume,
 * the library's start and end, the driver's message and the sound thread (port_snd_driver.cpp), the effect bus and
 * the mixer's start (port_snd_fx.cpp), a channel's ramp (port_snd_mixer.cpp). */
namespace nfs3hp
{
namespace port
{

// The game's 0x4e8d20 (SNDbankadd): the bank at `bank` added, its handle into `handle`:
// downloadBank's result, -10 before SNDinit.
int32_t bankAdded(App* app, u32& handle, u32 bank);
// The game's 0x4e8db0 (SNDbankheadersize): the size of bank `bank`'s header.
int32_t bankHeaderSize(App* app, int32_t bank);
// The game's 0x4e8e20 (SNDbankheadercopy): bank `bank`'s header copied to `to`, which the bank is then.
int32_t copyBankHeader(App* app, u32 to, int32_t bank);
// The game's 0x413750: the voice bank of archive `archive` for speaker `speaker` into slot `slot`.
void voiceBankLoaded(App* app, const char* archive, int32_t speaker, int32_t slot);
// The game's 0x4e2228 (SNDsetrate): the priority offset set from the low word of `rate`.  0.
u32 priorityOffsetSet(App* app, u32 rate);
// The game's 0x4e2630 (SNDinit): the library started for mode `mode` (`second` the verification's second word):
// 0, or the driver's error.
int32_t libraryStarted(App* app, u32 mode, u32 second);
// The game's 0x4e73d0 (SNDmastervol): the master volume to `volume` (0..127); setMasterVolumeWith with the angle a
// voice with no pan set takes (what the caller's frame leaves where the code never set it).
int32_t setMasterVolume(App* app, int32_t volume);
int32_t setMasterVolumeWith(App* app, int32_t volume, u32 unsetAngle);
// The game's 0x4e26b4 (SNDrestore): the library ended (nothing before SNDinit).
void endLibrary(App* app);
// The game's 0x4e225c (iSNDmessageinit, stdcall, six words): the driver's message for window `window` (the second
// word), `command` (the fifth) 0 starting the driver, another ending it: 0.  `ifBusy` the caller's word, which an error is
// told.
int32_t driverMessage(App* app, u32 window, u32 command, u32 ifBusy);
// The game's 0x48ec40: the sound thread's function, its server run each time its event is set, until there is
// none: the event's close's result.
int32_t serveSounds(App* app);
// 0x48ec40 as a thread's entry.
void soundThread(App* app);
// The game's 0x4e9c70 (SNDfxinitbus): bus `bus` set to effect `type` with `first` and `second`, its master
// level `level`.
int32_t initEffectBus(App* app, int32_t bus, u32 type, int32_t first, int32_t second,
                     int32_t level);
// The game's 0x4e9dfc (SNDfxmasterlevel): bus `bus`'s master level to `level`.  0.
int32_t setBusMaster(App* app, int32_t bus, int32_t level);
// The game's 0x4fff18 (iSNDmixinit): the mixer started for the card's format `format`; a channel that ends
// is freed (freeVoice).  0.
int32_t startMixer(App* app, u32 format);
// The game's 0x5004c8: channel `channel`'s volume ramped over at most `frames` frames: the frames it took.
u32 rampChannel(App* app, u32 channel, u32 frames);
// The game's 0x52d160: the packet player whose voice is voice `voice`, -1 for none.
int32_t packetPlayerOfVoice(App* app, u32 voice);
// eacsnd's iSNDdllversion (port_snd_isnd.cpp): its version, 16.3, the card's formats to be asked again.
u32 eacsndVersion(App* app);
// eacsnd's iSNDdirectsetfunctions: the game's eight functions `functions` kept, in their order.
void eacsndKeepFunctions(App* app, const u32 (&functions)[8]);

}  // namespace port

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
