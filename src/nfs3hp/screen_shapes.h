#ifndef NFS3HP_SCREEN_SHAPES_H_
#define NFS3HP_SCREEN_SHAPES_H_

#include <nfs3hp.h>

/* Screen Size and Render Scale (nfs3hp_main.cpp): the Graphics menu's choice
 * of a race's shape -- Auto, the screen's own, or 1:1 to 21:9 -- and of how
 * much of the screen's own resolution it is drawn at, in place of the game's
 * list of fixed sizes. */
namespace nfs3hp
{

/* What the settings keep as the screen width ([0x6fbc18]) for a shape, in
 * place of a width that differs from one screen to the next: kScreenShapeMark
 * with the Render Scale (0 to 2) at bits 4 to 7 and the shape (0 to 10) at bits
 * 0 to 3.  kAutoFullMark, which the settings kept for Dynamic Fullscreen and a
 * fresh import still writes (ControlProfile.IMPORT_SCREEN_WIDTH), is Auto at
 * 1.00. */
constexpr nfs::u32 kScreenShapeMark = 0xfe00;
constexpr nfs::u32 kAutoFullMark = 0xffff;

/* The shapes put in the Voodoo2 driver's mode table, and the Render Scale
 * and Shading lists made (main). */
void screenShapesStart(nfs::App* app);

/* The shape's mode for the saved width `width` (0x4bee80, the port's): for
 * one of the marks, its shape's mode, its Render Scale taken; `found` (the
 * game's nearest mode) for a width. */
nfs::u32 savedScreenMode(nfs::u32 found, nfs::u32 width);

/* The same as the menus start (0x4730d0): a width saved before the shapes
 * were -- a fixed size -- as 4:3 for one of up to 1024 pixels, 16:9 for a
 * wider one, at 1.00. */
nfs::u32 savedScreenModeAtStart(nfs::u32 found, nfs::u32 width);

/* What the settings keep for mode `mode` of width `width`: the mark for a
 * shape's mode, the width for any other. */
nfs::u32 screenWidthKept(nfs::u32 mode, nfs::u32 width);

/* Whether the driver's mode `mode` (an index into its table) is one of the
 * shapes. */
bool screenShapeMode(nfs::u32 mode);

/* The mode of the shape at place `place` of the Screen Size list, from 0, or
 * 0 past the last. */
nfs::u32 screenShapeListed(nfs::u32 place);

/* The shape's mode `mode` sized again for the screen and the Render Scale as
 * a race opens it, its size handed to the driver; true when the size changed.
 * False for any other mode. */
bool screenShapeRefresh(nfs::App* app, nfs::u32 mode);

/* The Graphics menu's line for a mode (a list entry, its line from +0x14):
 * a shape's its name. */
void screenShapeLabel(nfs::App* app, nfs::u32 entry);

/* Render Scale in the Graphics menu: the list's line chosen set from the
 * Render Scale as the screen opens, and taken as it closes with Done. */
void renderScaleOffered(nfs::App* app);
void renderScaleTaken(nfs::App* app);

/* The text of a line of the port's own lists -- Render Scale's, Shading's Auto
 * -- by its number (port_text.cpp's names past the language's), or 0 for a
 * number that is not one. */
nfs::u32 portListLine(nfs::App* app, nfs::u32 number);

/* The first of the port's own rows of the menus' lists (menu_records.h's
 * ListRow), Render Scale's and Shading's, a row of no name after them, for
 * port_buttons.cpp's lookup by name. */
nfs::u32 portListRows();

}

#endif
