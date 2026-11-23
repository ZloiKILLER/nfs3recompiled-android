#ifndef NFS3HP_PORT_OBJ3D_H
#define NFS3HP_PORT_OBJ3D_H

#include "native_arena.h"
#include "port.h"

/* The menus' 3D object, rewritten (port.h says how): the obj3d widget that
 * shows a car (or the game's logo) turning on a menu screen -- its handlers
 * (shown, hidden, drawn, a key, the mouse let go, passed over), the loader
 * that reads the car's .viv a part at a time (its header, the model, its
 * texture and shapes) while the screen runs, the fade between two cars, the
 * object turned by the clock or dragged by the mouse, its lights' flares,
 * its rectangle on the screen, the logo's quad.
 *
 * Each function is a typed core under its own name, its result what the
 * game's code leaves in eax; the menus call the handlers by their handler IDs
 * (menu_handlers.cpp).  The cores call each other and the other files' cores
 * as C++.
 *
 * The x87's arithmetic is the game's to the bit: each product and sum through
 * fp::, in the order and with the operands the code has, under the control
 * word as it is; a value stored as a float where the code stores one. */
namespace nfs3hp
{
namespace port
{
namespace obj3d
{

/* ---- The typed cores ---- */

/* They keep their values as C++.  The flare's `esp` is the game's esp at its
 * entry (at the return address): its frame lies under it, in the arena,
 * for the point's vertex the code reads before it writes all of it. */

/* Car `car`'s .viv path into `buffer`: the cars' folder, the car's own, its
 * files' prefix, ".VIV". */
int32_t carVivPathOf(App* app, int32_t car, u32 buffer);
/* The generic car's and the track's .viv paths into `buffer`; the model's
 * name of number `n` ("go%02d"), in a buffer of the game's. */
int32_t genericVivPathOf(App* app, u32 buffer);
int32_t genericModelNameOf(App* app, int32_t n);
int32_t trackVivPathOf(App* app, u32 buffer);
int32_t trackModelNameOf(App* app, int32_t n);

/* A light's flare: a quad of the flares' texture at the 3D point `x`, `y`,
 * `z` (floats' bits) in `colour`, `size` across, turned by its distance --
 * in a room of the renderer's, its record handed back; 0 when it is behind
 * the eye or off the screen.  `zSlot` where the code's z argument lies in
 * the arena (a z of 0 is written there as the code does), 0 for none. */
int32_t flare(App* app, u32 x, u32 y, u32 z, uint32_t colour, u32 size, u32 zSlot);
/* Light `index` of model `model` turned by `matrix` and moved by the offset
 * (floats' bits) into `out`: 0 when the model has no such light. */
int32_t lightPlace(App* app, u32 model, int32_t index, float out[3], const float* matrix,
                   const u32 offset[3]);
/* A headlight's (and a taillight's) flare, by how far the light faces the
 * eye, its alpha scaled by `alpha`: the flare's record joined to the list
 * `pair` (the renderer's first and last). */
int32_t headlightFlare(App* app, u32 pair[2], u32 model, const float* matrix, u32 position, int32_t index,
                      u32 alpha);
int32_t taillightFlare(App* app, u32 pair[2], u32 model, const float* matrix, u32 position, int32_t index,
                      u32 alpha);
/* The flares of every light of `model` into the list `out` (two words). */
void lightFlares(App* app, u32 model, const float* matrix, u32 position, u32 alpha, u32* out);

/* The object dragged round by the mouse while its button is down. */
void dragSpin(App* app, u32 item, u32 pressed);
/* The object's rectangle on the screen into `rect`: its model's box turned
 * as the object is, projected, the smallest rectangle round it. */
int32_t screenBounds(App* app, u32 item, u32 rect);

/* The handlers. */
int32_t drawObject(App* app, u32 item, u32 pressed);
int32_t objectKey(App* app, u32 item);
int32_t objectPass(App* app, u32 item);
int32_t objectUp(App* app, u32 item);
int32_t objectShown(App* app, u32 item);
int32_t objectHidden(App* app, u32 item);

/* The loader: started afresh; the files of the object's car chosen; the
 * .viv's first bytes, its header, the model, the texture and the shapes read;
 * the model taken over by the object; its state run a step. */
int32_t resetLoaderOf(App* app, u32 loader);
int32_t chooseFilesOf(App* app, u32 item);
int32_t readPreheadOf(App* app, u32 loader);
int32_t readHeadOf(App* app, u32 loader);
int32_t readPartOf(App* app, u32 loader, int part);
int32_t takeModelOf(App* app, u32 item);
int32_t fadeInOf(App* app, u32 item);
int32_t fadeOutOf(App* app, u32 item);
void wantedChangedOf(App* app, u32 item);
int32_t runLoaderOf(App* app, u32 item);
/* The object's car's colour into `out` (4 words); its texture made. */
int32_t carColourOf(App* app, u32 item, u32* out);
int32_t makeTextureOf(App* app, u32 item);

/* The logo: the shape's texture over the rectangle at `x`, `y`, `width` by
 * `height`, in `colour`, as a quad of the 2D screens. */
int32_t drawLogoOf(App* app, u32 texture, int32_t x, int32_t y, int32_t width, int32_t height,
                  uint32_t colour);

}  // namespace obj3d
}  // namespace port

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
