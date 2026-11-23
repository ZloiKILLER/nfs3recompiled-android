#ifndef NFS3HP_NATIVE_LOAD_CARMODELS_H
#define NFS3HP_NATIVE_LOAD_CARMODELS_H

#include "native_arena.h"

/* native_load_carmodels.cpp's typed functions that other files call as C++.  A std::optional result
 * is always engaged and a bool one always true. */
namespace nfs3hp
{
namespace load
{

// The game's 0x49c700: the colours of car.fce in the .viv named `name`: their count to [count],
// the first `wanted` of them to `colors`, its 12 bytes to `twelve`.
void coloursRead(nfs::App* app, const char* name, nfs::u32 colors, nfs::u32 wanted,
                 nfs::u32* count, nfs::u32 twelve);
// The game's 0x4b7a60: car's model named `name` loaded from the .viv at `viv`, its texture `most`
// at most each way, in the colour at `color` when there is one; the model's block.
nfs::u32 vivModelLoaded(nfs::App* app, nfs::u32 car, const char* name,
                                       nfs::u32 most, nfs::u32 color, nfs::u32 viv);
// The game's 0x4b7ba0: another of the model named `name` in the .viv at `viv`, given car's
// model's texture; the block.
nfs::u32 vivModelCopied(nfs::App* app, nfs::u32 car, const char* name,
                                       nfs::u32 viv);
// The game's 0x4dc940: player's specs loaded (or made anew and saved); the answer of its last step.
nfs::u32 playerSpecs(nfs::App* app, nfs::u32 player);

// The game's 0x49c880: the colour at `rgb` as hue, saturation and brightness to `hsv`; the brightness stored.
nfs::u32 colourToHsv(nfs::App* app, nfs::u32 rgb, nfs::u32 hsv);
// The game's 0x49ca50: the colour at `hsv` made red, green and blue to `rgb`; the blue stored.
nfs::u32 hsvToColour(nfs::App* app, nfs::u32 hsv, nfs::u32 rgb);
namespace host
{
// colourToHsv on host pointers: the four words at `rgb` to the four at `hsv` (the two may be one array), the
// brightness returned.
nfs::u32 colourToHsv(const nfs::u32* rgb, nfs::u32* hsv);
// hsvToColour on host pointers: the four words at `hsv` to the four at `rgb` (which may be the
// same), with the same arithmetic.
nfs::u32 hsvToColour(nfs::App* app, const nfs::u32* hsv, nfs::u32* rgb);
}  // namespace host
// The game's 0x49d320: the .tga at `tga` loaded as the model's texture, `most` at most, the texture at `texture`,
// the colour `color`, whether to upload `upload`, where to copy `copyTo`; the texture, or what the last step gives.
nfs::u32 tgaLoaded(nfs::App* app, nfs::u32 model, nfs::u32 tga,
                                    nfs::u32 most, nfs::u32 texture, nfs::u32 color, nfs::u32 upload,
                                    nfs::u32 copyTo);
// The game's 0x49d450: the model named `name` loaded, `most` at most each way, the colour `color`; the model.
nfs::u32 modelLoaded(nfs::App* app, nfs::u32 name, nfs::u32 most,
                                      nfs::u32 color);
// The same named by a host string.
namespace host
{
nfs::u32 modelLoaded(nfs::App* app, const char* name, nfs::u32 most,
                                      nfs::u32 color);
// tgaLoaded with the colour (hue, saturation, brightness, the fourth) as host words, null for none.
nfs::u32 tgaLoaded(nfs::App* app, nfs::u32 model, nfs::u32 tga, nfs::u32 most,
                   nfs::u32 texture, const nfs::u32* color, nfs::u32 upload, nfs::u32 copyTo);
}  // namespace host
// The game's 0x4dc490: the place in the player's specs of the car with the id at `id`, -1 for none.
nfs::u32 specIndexOf(nfs::App* app, nfs::u32 player, nfs::u32 id);
// The game's 0x4dca50: the player's specs saved.
nfs::u32 specsSavedOf(nfs::App* app, nfs::u32 player);
// The game's 0x49b540: the car file's receiving begun for the record `record`, `bytes` bytes into `buffer`.
nfs::u32 carpReceiveBegun(nfs::App* app, nfs::u32 record,
                                           nfs::u32 bytes, nfs::u32 buffer);
// The game's 0x49b5f0: `count` bytes at `data` received into the record `record`'s file.
nfs::u32 carpChunkReceived(nfs::App* app, nfs::u32 record,
                                            nfs::u32 data, nfs::u32 count);
// The game's 0x49b800: the car `car`'s file's sending begun with the header `header`; the file.
nfs::u32 carpSendBegun(nfs::App* app, nfs::u32 header,
                                        nfs::u32 car);

}  // namespace load

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
