#ifndef NFS3HP_PORT_FIELDS_H
#define NFS3HP_PORT_FIELDS_H

#include "native_arena.h"
#include "port.h"

/* The menus' widgets that hold a value, rewritten (port.h says how;
 * port_fields.cpp): the fields typed into -- a text (edstring), a whole number
 * (edint), a byte (edchar), a float (edfloat), a 16.16 fixed number (edfixed)
 * --, the list of lines (List), the sliders single and two-axis (slider), the
 * car's colours (carclrselect) and the car records' colours they show and
 * set, with what they draw a field's text and its cursor with.
 *
 * C++ functions with their real parameters; the menus' handlers by ID
 * (menu_handlers_widgets.cpp) run the widgets' ones, the other files call the
 * rest by name. */
namespace nfs3hp
{
namespace port
{
namespace fields
{

/* The cores other files call. */

// The game's 0x439760: how many colours car `car` has, its custom one counted.
int32_t colourCount(App* app, u32 car);
// The game's 0x439780: car `car`'s custom colour's number.
int32_t customColourOf(App* app, u32 car);
// The game's 0x439790: the colour player `player` chose for car `car`, -1 for no player.
int32_t chosenColour(App* app, u32 car, int32_t player);
// The game's 0x4397d0: car `car`'s colour for player `player` set to `colour` and saved.
int32_t colourSet(App* app, u32 car, int32_t player, int32_t colour);
// The game's 0x4398c0: player `player`'s custom colour of car `car` set to the bytes b0..b3 and saved.
int32_t customColourSet(App* app, u32 car, int32_t player, uint8_t b0, uint8_t b1, uint8_t b2,
                       uint8_t b3);
// The game's 0x439ab0: car `car`'s text number `n`.
int32_t carTextOf(App* app, u32 car, int32_t n);
// The game's 0x456a20: the colours' list item `item`'s colours taken from its car.
int32_t listRefreshed(App* app, u32 item);
// The game's 0x46c950: the slider `item` set to `value` (a two-axis one's axis `axis`).
int32_t sliderSetValueOf(App* app, u32 item, u32 value, u32 axis);
// The game's 0x46cae0: the slider `item` drawn, worked by the mouse first where `hot`.
int32_t sliderDrawOf(App* app, u32 item, u32 hot);
// The game's 0x472360: the custom colours taken into the settings (true).
void customColoursRefreshed(App* app);
// The game's 0x439810 (stdcall 0xc): colour `colour` of car `car` -- its custom one, the player's, for the last -- its
// four bytes to `out0` to `out3` (the game's memory): 0, or -1 past them.
int32_t carColourBytes(App* app, u32 car, int32_t colour, int32_t player, u32 out0, u32 out1,
                      u32 out2, u32 out3);
// The same, the four bytes to `out` (left as they were for the -1).
int32_t carColourBytes(App* app, u32 car, int32_t colour, int32_t player, uint8_t (&out)[4]);
// The game's 0x4d8570: the triangle x0, y0; x1, y1; x2, y2, its colours c0..c2.
int32_t triangle(App* app, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                u32 c0, u32 c1, u32 c2);

/* The widgets' handlers' cores (menu_handlers_widgets.cpp).  `item` the item; `hot` 1 when it is the selected
 * one; `keyWord` the key as the menu loop hands it (its character low, a scan code in the high byte). */

// The game's 0x456ce0: the colours' list `item` drawn, worked by the mouse first where `hot`.
int32_t listDrawn(App* app, u32 item, u32 hot);
// The game's 0x456ea0: the colours' list `item` shown: shut, its shapes found, its colours taken.
int32_t colourListShownOf(App* app, u32 item);
// The game's 0x457030: a key on the colours' list `item`: its answer.
int32_t listKey(App* app, u32 item, u32 keyWord);
// The game's 0x4571e0: the colours' list `item` laid out.
int32_t listLaidOut(App* app, u32 item);
// The game's 0x457c40: the edint `item` drawn, lit where `hot`.
int32_t intDrawn(App* app, u32 item, u32 hot);
// The game's 0x457e30: a key on the edint `item`: its answer.
int32_t intKey(App* app, u32 item, u32 keyWord);
// The game's 0x457f70, 0x458340, 0x4587e0, 0x458ce0, 0x459210: the edint, edstring, edchar, edfloat, edfixed `item`
// laid out.
int32_t layoutIntFieldOf(App* app, u32 item);
int32_t layoutStringFieldOf(App* app, u32 item);
int32_t layoutCharFieldOf(App* app, u32 item);
int32_t layoutFloatFieldOf(App* app, u32 item);
int32_t layoutFixedFieldOf(App* app, u32 item);
// The game's 0x458010, 0x4588a0, 0x458d90, 0x4592b0: the field `item` of widget `type` (menu::kEditInt,
// kEditChar, kEditFloat, kEditFixed) shown, typing stopped, its function told where it has one and a value.
int32_t fieldShown(App* app, u32 item, u32 type);
// The game's 0x458050, 0x4588e0, 0x458dd0, 0x4592f0: the field `item` hidden, typing stopped.
int32_t fieldHidden(App* app, u32 item);
// The game's 0x4580b0: the edstring `item` drawn, lit where `hot`.
int32_t stringDrawn(App* app, u32 item, u32 hot);
// The game's 0x4581f0: a key on the edstring `item`: its answer.
int32_t stringKey(App* app, u32 item, u32 keyWord);
// The game's 0x4583b0: the edstring `item` shown, its buffer allocated: what is left in eax.
int32_t stringFieldShownOf(App* app, u32 item);
// The game's 0x458410: the edstring `item` hidden, its buffer freed: what is left in eax.
int32_t stringFieldHiddenOf(App* app, u32 item);
// The game's 0x458480: the edchar `item` drawn, lit where `hot`.
int32_t charDrawn(App* app, u32 item, u32 hot);
// The game's 0x458690: a key on the edchar `item`: its answer.
int32_t charKey(App* app, u32 item, u32 keyWord);
// The game's 0x458940 and 0x458e30: the edfloat or (`fixed`) edfixed `item` drawn, lit where `hot`.
int32_t floatDrawn(App* app, u32 item, u32 hot, bool fixed);
// The game's 0x458b80 and 0x459090: a key on the edfloat or (`fixed`) edfixed `item`: its answer.
int32_t floatKey(App* app, u32 item, u32 keyWord, bool fixed);
// The game's 0x465500: the list of lines `item` drawn.
int32_t listBoxDrawn(App* app, u32 item);
// The game's 0x465a30: a key on the list of lines `item`: its answer.
int32_t listBoxKeyed(App* app, u32 item, u32 keyWord);
// The game's 0x465ba0: the list of lines `item` laid out.
int32_t listBoxLaidOut(App* app, u32 item);
// The game's 0x465c10: the list of lines `item` shown: what is left in eax.
int32_t listBoxShownOf(App* app, u32 item);
// The game's 0x465c60: the list of lines `item` hidden, its lines freed: what is left in eax.
int32_t listBoxHiddenOf(App* app, u32 item);
// The game's 0x46cb80: a key on the slider `item` (`keyWord`'s low word, as its code reads cx): its answer, 0 for a
// kind with none.
int32_t sliderWidgetKeyOf(App* app, u32 item, u32 keyWord);
// The game's 0x46cbe0: the slider `item` laid out: what its code leaves in eax.
u32 sliderWidgetLaidOut(App* app, u32 item);
// The game's 0x46cc10: the slider `item` hidden, its layer put back: what its code leaves in eax.
u32 sliderWidgetHiddenOf(App* app, u32 item);
// The game's 0x46cc50: the slider `item` shown: its parts' art and sizes, set up, its value set: its answer.
int32_t sliderWidgetShownOf(App* app, u32 item);

}  // namespace fields
}  // namespace port
}  // namespace nfs3hp

#endif
