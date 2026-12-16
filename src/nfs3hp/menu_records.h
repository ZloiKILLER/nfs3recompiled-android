#ifndef NFS3HP_MENU_RECORDS_H
#define NFS3HP_MENU_RECORDS_H

#include <game_thread.h>

#include <cstddef>
#include <cstdint>

/* The menus' records, as the game keeps them in its memory: the screens (0x24 bytes each from 0x6040d0),
 * the items (0xbc bytes each from 0x604ee0) and the widgets' variants of an item, the exe's tables the
 * menu files are read with.  One definition for every file: packed, at the game's offsets (asserted
 * below), read and written in place (port::record<T>(app, address)).
 *
 * Every item starts with the same head (NFS3HP_MENU_ITEM_HEAD, 0x3c bytes): its widget's type, its state,
 * its place and layer, its help and codelink, the box the pointer finds it in, its six handlers.  The
 * rest, from 0x3c, is its widget's: one struct each below, a whole item (0xbc bytes) long.  An item
 * starts as a copy of its widget's template (0xbc bytes; the templates lie closer than that, so the tail
 * past a widget's own fields carries the next templates' bytes, handler IDs among them -- never read).
 * The handler fields hold IDs (menu_handlers.h).  The names of the .MNU keywords that fill a field (the
 * parser's table at 0x557c10) are given in quotes.  A widget of a group's own that is not here is
 * declared in that group's file with the same head. */
namespace nfs3hp
{
namespace menu
{

using nfs::u32;

/* ---- The tables ---- */

constexpr u32 kScreens = 0x6040d0;         // Screen[], kScreenCount of them
constexpr u32 kScreenCount = 0x660bb0;     // int32
constexpr u32 kItems = 0x604ee0;           // Item[2000]; a type 0 ends a screen's
constexpr u32 kItemCapacity = 2000;
constexpr u32 kItemSize = 0xbc;
constexpr u32 kWidgets = 0x557a84;         // WidgetRow[], to a type 0 (exe data)
constexpr u32 kKeywords = 0x557c10;        // KeywordRow[], to a widget 0 (exe data)
constexpr u32 kScreenHandlers = 0x555c48;  // ScreenHandlersRow[], to a name 0 (exe data)
constexpr u32 kLists = 0x5563e8;           // ListRow[], to a name 0
constexpr u32 kCurrentScreen = 0x559230;   // Screen*: the screen shown

#pragma pack(push, 1)

/* A screen: its handlers (IDs: as it opens, closes, every pass of the loop), its .MNU's name, its first
 * item (an index into the items), the item selected and the one before it (from the first; 100 for
 * none), whether it was edited, whether its onLoad ran. */
struct Screen
{
    u32 onLoad;            // 0x00: once after the menus are loaded (none in the game)
    u32 unused04;          // 0x04: 0 in every row of the table
    u32 onEnter;           // 0x08
    u32 onExit;            // 0x0c
    u32 onFrame;           // 0x10: nonzero leaves the screen
    u32 name;              // 0x14: char*
    std::int16_t firstItem;  // 0x18
    std::int16_t selected;   // 0x1a: 100 none
    std::int16_t previous;   // 0x1c
    std::int16_t edited;     // 0x1e
    std::int16_t loaded;     // 0x20: its onLoad ran
    std::uint8_t unused22[2];
};
static_assert(sizeof(Screen) == 0x24, "a screen is 0x24 bytes");
static_assert(offsetof(Screen, onEnter) == 0x08 && offsetof(Screen, onFrame) == 0x10, "a screen's handlers");
static_assert(offsetof(Screen, name) == 0x14 && offsetof(Screen, loaded) == 0x20, "a screen's fields");

constexpr std::int16_t kNoItem = 100;  // Screen::selected: none

/* The item's head: its widget's type (WidgetType); its state byte and flags byte (the bits below; as one
 * word, stateWord()); its place on the 640x480 screen; its layer ("priority", drawn from the highest down;
 * a sliding slider raises it by 2 while it slides); its help line and codelink (char*); whether it is for
 * after a race only ("postonly") or before one only ("mainonly"); the demo's marks ("EnableForDemo",
 * "EnableForE3Demo"); the box the pointer finds it in; its handlers (IDs). */
#define NFS3HP_MENU_ITEM_HEAD                                                                                  \
    u32 type;                 /* 0x00 */                                                                      \
    std::uint8_t state;       /* 0x04: kGreyed, kNoKeys */                                                    \
    std::uint8_t flags;       /* 0x05: kHasKeys, kInRaceToo, kHidden */                                       \
    std::int16_t x, y;        /* 0x06, 0x08 */                                                                \
    std::int16_t priority;    /* 0x0a */                                                                      \
    u32 help;                 /* 0x0c: char* */                                                               \
    u32 codelink;             /* 0x10: char*, names apart by spaces */                                        \
    std::int16_t postRaceOnly; /* 0x14 */                                                                     \
    std::int16_t mainOnly;    /* 0x16 */                                                                      \
    std::int16_t demoMark;    /* 0x18 */                                                                      \
    std::int16_t boxTop, boxLeft, boxWidth, boxHeight; /* 0x1a */                                             \
    std::uint8_t unused22[2];                                                                                 \
    u32 onShow;               /* 0x24: its screen opening */                                                  \
    u32 onHide;               /* 0x28: its screen closing */                                                  \
    u32 onDraw;               /* 0x2c: drawn, told whether selected */                                        \
    u32 onKey;                /* 0x30: a key, the item selected */                                            \
    u32 onShown;              /* 0x34: laid out, the screen up */                                             \
    u32 onPass;               /* 0x38: every pass */                                                          \
    std::uint16_t stateWord() const { return std::uint16_t(state | flags << 8); }                             \
    void setStateWord(std::uint16_t word)                                                                     \
    {                                                                                                          \
        state = std::uint8_t(word);                                                                           \
        flags = std::uint8_t(word >> 8);                                                                      \
    }

// The state byte (+0x04).
constexpr std::uint8_t kGreyed = 0x01;      // greyed out: not usable
constexpr std::uint8_t kNoKeys = 0x04;      // the fields': not taking keys
// The flags byte (+0x05).
constexpr std::uint8_t kNotChosen = 0x01;   // never selected, never under the pointer: a label (the port's)
constexpr std::uint8_t kHasKeys = 0x04;     // the keys to itself: an open list, a field typed into, a slider held
constexpr std::uint8_t kInRaceToo = 0x08;   // shown in the pause screens too
constexpr std::uint8_t kHidden = 0x10;      // hidden ("hidethis")
// The same as bits of stateWord().
constexpr std::uint16_t kGreyedWord = 0x0001;
constexpr std::uint16_t kHasKeysWord = 0x0400;
constexpr std::uint16_t kInRaceTooWord = 0x0800;
constexpr std::uint16_t kHiddenWord = 0x1000;
constexpr std::uint16_t kGreyedAndHiddenWord = 0x1001;

/* The widgets' types (WidgetRow::type, Item::type); 16 is a graph's, which has keywords but no widget. */
enum WidgetType : u32
{
    kEnd = 0,          // past a screen's last item
    kTitle = 2,
    kText = 3,
    kImage = 4,
    kButton = 5,
    kCheckBox = 6,
    kListBox = 7,      // "List"
    kObject3d = 8,     // "obj3d"
    kEditString = 9,   // "edstring"
    kEditInt = 10,     // "edint"
    kEditChar = 11,    // "edchar"
    kEditFloat = 12,   // "edfloat"
    kEditFixed = 13,   // "edfixed"
    kBoxOverlay = 14,
    kSlider = 15,
    kGraph = 16,
    kCascade = 17,
    kCarColours = 18,  // "carclrselect"
    kColourWheel = 19, // "colorwheel"
    kControls = 20,
    kSelectList = 21,
    kSpeech = 22,
    kSummary = 23,
    kRecords = 24,
    kTournament = 25,  // "tourny"
    kCop = 26,
    kPerformance = 27,
    kCompare = 28,
    kDropList = 29,
    kTextBox = 30,     // "TextBx"
    kHudItem = 31,
    kRect = 32,
    kInteriorBox = 33, // "InteriorBx"
    kCompass = 34,
};

/* An item of any widget: the head, the widget's bytes after it. */
struct Item
{
    NFS3HP_MENU_ITEM_HEAD
    std::uint8_t widget[0xbc - 0x3c];  // 0x3c: the widget's own (the structs below)
};

/* title and text: its text; its look ("texttype": 1 framed, scaled or swept in), the 2D screens' nudge
 * ("italic"), its alignment (3 placed by the race's table), its place ("ypos"), its sweep started again,
 * its colour's number ("color"), its scale (a float's bits), the list whose line it shows. */
struct TextItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 text;                 // 0x3c: char*
    std::int16_t look;        // 0x40
    std::int16_t nudge;       // 0x42
    std::int16_t align;       // 0x44
    std::int16_t place;       // 0x46
    std::int16_t restart;     // 0x48
    std::int16_t colour;      // 0x4a
    u32 scale;                // 0x4c
    u32 listName;             // 0x50: char*
    std::uint8_t tail[0xbc - 0x54];
};

/* image: its art's name ("image"), the file it is drawn from ("filename"), its shape, its alpha
 * ("fadelevel"), its frame ("borderColor"), how far it has slid in. */
struct ImageItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 image;                // 0x3c: char*
    u32 file;                 // 0x40: char*
    std::int16_t shape;       // 0x44
    std::int16_t unused46;
    std::int16_t alpha;       // 0x48
    std::int16_t framed;      // 0x4a
    std::int16_t slide;       // 0x4c
    std::uint8_t tail[0xbc - 0x4e];
};

/* button: its text, the screen it leads to ("nextmenu"), its style's name ("buttontype") and number
 * (0x40 bytes each at 0x559fe4), its place ("ypos"), its style's shapes, its glow and pulse, how far it
 * has slid in, its value, its alignment, the list it opens and that list's alignment ("listpos"), gap
 * ("listoff") and place ("listx", "listy"), its handler. */
struct ButtonItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 text;                 // 0x3c: char*
    u32 nextMenu;             // 0x40: char*
    u32 styleName;            // 0x44: char*
    std::int16_t style;       // 0x48
    std::int16_t place;       // 0x4a
    std::int16_t shape;       // 0x4c
    std::int16_t glow;        // 0x4e
    std::int16_t pulse;       // 0x50
    std::int16_t slide;       // 0x52
    std::int16_t value;       // 0x54
    std::int16_t align;       // 0x56
    u32 listName;             // 0x58: char*
    std::int16_t listAlign;   // 0x5c (its low byte)
    std::int16_t listGap;     // 0x5e
    std::int16_t listX;       // 0x60
    std::int16_t listY;       // 0x62
    u32 onClick;              // 0x64: a handler ID (menu::Kind::ButtonClick)
    std::uint8_t tail[0xbc - 0x68];
};

/* cascade, a list that pops up in place: its text, its place's number ("ypos"), whether it is open,
 * whether it has no title ("notitle"), its shapes, the line chosen, the lines it shows at most
 * ("maxvisitem"), shown at once, the first and last shown, its marks, its list ("listname"). */
struct CascadeItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 text;                 // 0x3c: char*
    std::int16_t place;       // 0x40
    std::int16_t open;        // 0x42
    std::int16_t noTitle;     // 0x44
    std::int16_t shapes[6];   // 0x46
    std::int16_t chosen;      // 0x52
    std::int16_t most;        // 0x54
    std::int16_t shown;       // 0x56
    std::int16_t first;       // 0x58
    std::int16_t last;        // 0x5a
    std::int16_t marks[2];    // 0x5c
    u32 listName;             // 0x60: char*
    std::uint8_t tail[0xbc - 0x64];
};

/* droplist: whether it is open, its shapes, which art ("invert", "flip"), the line chosen, the lines it
 * shows at most ("maxvisitem"), shown at once, the first and last shown, its marks, its list. */
struct DropItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 text;                 // 0x3c: char*
    std::int16_t open;        // 0x40
    std::int16_t shapes[8];   // 0x42
    std::int16_t wide;        // 0x52
    std::int16_t right;       // 0x54
    std::int16_t chosen;      // 0x56
    std::int16_t most;        // 0x58
    std::int16_t shown;       // 0x5a
    std::int16_t first;       // 0x5c
    std::int16_t last;        // 0x5e
    std::int16_t marks[2];    // 0x60
    u32 listName;             // 0x64: char*
    std::uint8_t tail[0xbc - 0x68];
};

/* selectlist: its text, what it shows with no line ("emptytext"), its lines' count, the one chosen, the
 * lines it shows ("maxvis"), the first and last shown, its arrows' shapes and boxes, its lines' texts
 * (8 bytes each), the function told of a choice. */
struct SelectItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 text;                 // 0x3c: char*
    u32 empty;                // 0x40: char*
    std::int16_t unused44[2];
    u32 count;                // 0x48
    u32 chosen;               // 0x4c
    std::int16_t lines;       // 0x50
    std::int16_t shown;       // 0x52
    std::int16_t first;       // 0x54
    std::int16_t last;        // 0x56
    std::int16_t shapes[4];   // 0x58
    std::int16_t upBox[4];    // 0x60
    std::int16_t downBox[4];  // 0x68
    u32 texts;                // 0x70
    u32 told;                 // 0x74: a handler ID (menu::Kind::SelectTold)
    std::uint8_t tail[0xbc - 0x78];
};

/* checkbox: its text, whether it is ticked ("value"), its text's place ("boxPosition"). */
struct CheckItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 text;                 // 0x3c: char*
    std::int16_t ticked;      // 0x40
    std::uint8_t labelled;    // 0x42
    std::uint8_t tail[0xbc - 0x43];
};

/* TextBx: its text, whether the text is its own ("fAlloced"), the lines it takes ("nLines"), its width
 * and height, the lines it shows ("nLinesVisible"), its first line shown ("nFirstVisible"). */
struct TextBoxItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 text;                 // 0x3c: char*
    std::int16_t owned;       // 0x40
    std::int16_t lines;       // 0x42
    std::int16_t width;       // 0x44
    std::int16_t height;      // 0x46
    std::int16_t gap;         // 0x48
    std::int16_t first;       // 0x4a
    std::uint8_t tail[0xbc - 0x4c];
};

/* Rect: its corners' colours ("color0" to "color3"), its width and height, a frame's thickness, its
 * alignment, the function that draws over it, its kind ("style"). */
struct RectItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 colours[4];           // 0x3c
    std::int16_t width;       // 0x4c
    std::int16_t height;      // 0x4e
    std::int16_t thick;       // 0x50
    std::int16_t align;       // 0x52
    u32 over;                 // 0x54: a handler ID (menu::Kind::RectOver)
    u32 kind;                 // 0x58
    std::uint8_t tail[0xbc - 0x5c];
};

/* List: its width ("w"), the rows it shows ("nVisible"), the line chosen, the first shown, the function
 * told of a line chosen with the pointer, its lines (8 bytes each: the text, its first byte's top bit
 * marking it), their count. */
struct ListBoxItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::int16_t width;       // 0x3c
    std::int16_t rows;        // 0x3e
    std::int16_t chosen;      // 0x40
    std::int16_t first;       // 0x42
    u32 choose;               // 0x44: a handler ID (menu::Kind::ListChosen)
    u32 lines;                // 0x48
    std::int16_t count;       // 0x4c
    std::uint8_t tail[0xbc - 0x4e];
};

/* carclrselect: the player's car's colours, a list opened under a swatch: its label, the player ("player",
 * 0 or 1), the colour chosen and the one lit, how many, the chosen one's (ARGB), the player's car's
 * variable, whether it is open, its shapes, the car shown. */
struct CarColoursItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 label;                // 0x3c: char*
    std::int16_t player;      // 0x40
    std::int16_t unknown42;
    std::int32_t chosen;      // 0x44
    std::int32_t highlighted; // 0x48
    std::int32_t count;       // 0x4c
    std::uint32_t colour;     // 0x50
    u32 car;                  // 0x54
    std::int16_t open;        // 0x58
    std::int16_t unknown5a;
    std::int16_t arrow;       // 0x5c
    std::int16_t box;         // 0x5e
    std::int32_t shownCar;    // 0x60
    std::uint8_t tail[0xbc - 0x64];
};

/* edint: a whole number typed in, within `least` and `most` ("min", "max") where `checked` is 1
 * ("bminmax"), shown with a unit's name ("unittype" 1 or 2: "impstr", "metstr"); where it is kept, the
 * cursor, the text typed, the function told when it changes. */
struct IntFieldItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 label;                // 0x3c: char*
    std::int16_t editing;     // 0x40: "status"
    std::uint8_t checked;     // 0x42
    std::uint8_t unknown43;
    std::int32_t least, most; // 0x44
    std::uint8_t unitsShown;  // 0x4c
    std::uint8_t unknown4d[3];
    u32 unit, units;          // 0x50: char*
    u32 value;                // 0x58
    std::int32_t cursor;      // 0x5c
    char typed[12];           // 0x60
    u32 changed;              // 0x6c: a handler ID (menu::Kind::FieldChanged)
    std::uint8_t tail[0xbc - 0x70];
};

/* edstring: a text typed into a buffer of its own (`maxLength`), copied where it is kept when Enter takes
 * it; its cursor blinks. */
struct StringFieldItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 label;                // 0x3c: char*
    std::int16_t editing;     // 0x40: "status"
    std::int16_t blink;       // 0x42
    u32 target;               // 0x44
    u32 buffer;               // 0x48
    std::int16_t maxLength;   // 0x4c
    std::int16_t unknown4e;
    u32 changed;              // 0x50: a handler ID (menu::Kind::FieldChanged)
    std::uint8_t tail[0xbc - 0x54];
};

/* edchar: a byte, as edint. */
struct CharFieldItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 label;                // 0x3c: char*
    std::int16_t editing;     // 0x40: "status"
    std::uint8_t checked;     // 0x42
    std::uint8_t least, most; // 0x43
    std::uint8_t unitsShown;  // 0x45
    std::uint8_t unknown46[2];
    u32 unit, units;          // 0x48: char*
    u32 value;                // 0x50
    std::int32_t cursor;      // 0x54
    char typed[8];            // 0x58
    u32 changed;              // 0x60: a handler ID (menu::Kind::FieldChanged)
    std::uint8_t tail[0xbc - 0x64];
};

/* edfloat and edfixed: a float, a 16.16 number; shown with `decimals` ("nfractdig"). */
struct FloatFieldItem
{
    NFS3HP_MENU_ITEM_HEAD
    u32 label;                // 0x3c: char*
    std::int16_t editing;     // 0x40: "status"
    std::uint8_t checked;     // 0x42
    std::uint8_t unknown43;
    u32 least, most;          // 0x44: a float's bits (edfloat), an integer (edfixed)
    std::uint8_t unitsShown;  // 0x4c
    std::uint8_t unknown4d[3];
    u32 unit, units;          // 0x50: char*
    u32 value;                // 0x58
    std::int32_t cursor;      // 0x5c
    std::int32_t decimals;    // 0x60
    char typed[16];           // 0x64
    u32 changed;              // 0x74: a handler ID (menu::Kind::FieldChanged)
    std::uint8_t tail[0xbc - 0x78];
};

/* A slider's part: the rectangle it is drawn in. */
struct SliderPart
{
    std::int16_t y, x, width, height;
};

/* slider: a value of 0 to 1 dragged along a track (kind 0: its parts the thumb, the track, the arrows) or
 * a two-axis one (kind 2: four thumbs across and up an area, a bar's thumb, the area); kind 1 none.  Its
 * value shown as a percentage ("percenttype"), placed by its row of the menus' table ("useypos"), its
 * alpha ("usealpha", "alpha"), its row ("ypos"), its kind ("slidertype"), its step ("snap"), the arrows'
 * steps and the values of its three ends (floats' bits), its title and labels and where they go, the
 * function told of a change, its parts' rectangles ("p0_w" ...), the arrows' repeat, whether it is held,
 * its layer as it was shown, how far it has slid. */
struct SliderItem
{
    NFS3HP_MENU_ITEM_HEAD
    std::uint8_t percent;     // 0x3c
    std::uint8_t ownPlace;    // 0x3d
    std::uint8_t alphaOn;     // 0x3e
    std::uint8_t alpha;       // 0x3f
    std::int16_t row;         // 0x40
    std::int16_t kind;        // 0x42
    std::uint32_t step;       // 0x44
    std::uint32_t arrowSteps[3];  // 0x48
    std::uint32_t values[3];  // 0x54
    u32 title;                // 0x60: char*
    std::int16_t titleX, titleY;  // 0x64
    u32 labels[3];            // 0x68: char*
    std::uint8_t labelsBelow; // 0x74: "rangepos"
    std::uint8_t alignment;   // 0x75: "textpos"
    std::uint8_t unknown76[2];
    u32 changed;              // 0x78: a handler ID (menu::Kind::SliderMoved)
    SliderPart parts[6];      // 0x7c
    std::int32_t repeatClock; // 0xac
    std::int16_t held;        // 0xb0
    std::int16_t shownPriority;  // 0xb2: the item's priority as it was shown
    std::uint8_t repeat;      // 0xb4
    std::uint8_t unknownb5;
    std::int16_t slide;       // 0xb6
    std::uint8_t tail[0xbc - 0xb8];
};

/* ---- The exe's tables' rows ---- */

/* A widget: its type, its name (char*, the .MNU's section), the item a new one starts as. */
struct WidgetRow
{
    u32 type, name, templ;
};

/* A keyword of the .MNU files: the widget it belongs to (1 every one), its name, the kind of its value
 * (0 byte, 1 word, 2 dword, 3 long, 4 string, 5 text, 6 float), the field it fills (an address in the
 * first item, 0x604ee0). */
struct KeywordRow
{
    u32 widget, name, kind, field;
};

/* A screen's handlers by its name (matched in any case): the screen's first five words (IDs once the
 * menus are loaded, menu::tablesConverted). */
struct ScreenHandlersRow
{
    u32 name;
    u32 handlers[5];  // onLoad, unused04, onEnter, onExit, onFrame
};

/* A list of the lists' table: its name, its lines (a text number each, to 0), which may be chosen, their
 * colours, where its line chosen is kept. */
struct ListRow
{
    u32 name, lines, allowed, colours, chosen;
};

#pragma pack(pop)

static_assert(sizeof(Item) == kItemSize, "an item is 0xbc bytes");
static_assert(offsetof(Item, type) == 0x00 && offsetof(Item, state) == 0x04 && offsetof(Item, flags) == 0x05,
              "an item's type and state");
static_assert(offsetof(Item, x) == 0x06 && offsetof(Item, priority) == 0x0a && offsetof(Item, help) == 0x0c,
              "an item's place");
static_assert(offsetof(Item, codelink) == 0x10 && offsetof(Item, postRaceOnly) == 0x14
                  && offsetof(Item, demoMark) == 0x18 && offsetof(Item, boxTop) == 0x1a
                  && offsetof(Item, boxHeight) == 0x20,
              "an item's codelink and box");
static_assert(offsetof(Item, onShow) == 0x24 && offsetof(Item, onHide) == 0x28 && offsetof(Item, onDraw) == 0x2c
                  && offsetof(Item, onKey) == 0x30 && offsetof(Item, onShown) == 0x34
                  && offsetof(Item, onPass) == 0x38 && offsetof(Item, widget) == 0x3c,
              "an item's handlers");
static_assert(sizeof(TextItem) == kItemSize && offsetof(TextItem, scale) == 0x4c
                  && offsetof(TextItem, listName) == 0x50,
              "a text");
static_assert(sizeof(ImageItem) == kItemSize && offsetof(ImageItem, file) == 0x40
                  && offsetof(ImageItem, slide) == 0x4c,
              "an image");
static_assert(sizeof(ButtonItem) == kItemSize && offsetof(ButtonItem, nextMenu) == 0x40
                  && offsetof(ButtonItem, value) == 0x54 && offsetof(ButtonItem, listName) == 0x58
                  && offsetof(ButtonItem, listY) == 0x62 && offsetof(ButtonItem, onClick) == 0x64,
              "a button");
static_assert(sizeof(CascadeItem) == kItemSize && offsetof(CascadeItem, chosen) == 0x52
                  && offsetof(CascadeItem, listName) == 0x60,
              "a cascade");
static_assert(sizeof(DropItem) == kItemSize && offsetof(DropItem, wide) == 0x52 && offsetof(DropItem, most) == 0x58
                  && offsetof(DropItem, listName) == 0x64,
              "a drop list");
static_assert(sizeof(SelectItem) == kItemSize && offsetof(SelectItem, count) == 0x48
                  && offsetof(SelectItem, lines) == 0x50 && offsetof(SelectItem, texts) == 0x70
                  && offsetof(SelectItem, told) == 0x74,
              "a select list");
static_assert(sizeof(CheckItem) == kItemSize && offsetof(CheckItem, labelled) == 0x42, "a check box");
static_assert(sizeof(TextBoxItem) == kItemSize && offsetof(TextBoxItem, first) == 0x4a, "a text box");
static_assert(sizeof(RectItem) == kItemSize && offsetof(RectItem, width) == 0x4c && offsetof(RectItem, over) == 0x54
                  && offsetof(RectItem, kind) == 0x58,
              "a rectangle");
static_assert(sizeof(ListBoxItem) == kItemSize && offsetof(ListBoxItem, choose) == 0x44
                  && offsetof(ListBoxItem, count) == 0x4c,
              "a list");
static_assert(sizeof(CarColoursItem) == kItemSize && offsetof(CarColoursItem, colour) == 0x50
                  && offsetof(CarColoursItem, shownCar) == 0x60,
              "the car's colours");
static_assert(sizeof(IntFieldItem) == kItemSize && offsetof(IntFieldItem, value) == 0x58
                  && offsetof(IntFieldItem, typed) == 0x60 && offsetof(IntFieldItem, changed) == 0x6c,
              "an edint");
static_assert(sizeof(StringFieldItem) == kItemSize && offsetof(StringFieldItem, maxLength) == 0x4c
                  && offsetof(StringFieldItem, changed) == 0x50,
              "an edstring");
static_assert(sizeof(CharFieldItem) == kItemSize && offsetof(CharFieldItem, unit) == 0x48
                  && offsetof(CharFieldItem, value) == 0x50 && offsetof(CharFieldItem, changed) == 0x60,
              "an edchar");
static_assert(sizeof(FloatFieldItem) == kItemSize && offsetof(FloatFieldItem, decimals) == 0x60
                  && offsetof(FloatFieldItem, typed) == 0x64 && offsetof(FloatFieldItem, changed) == 0x74,
              "an edfloat");
static_assert(sizeof(SliderPart) == 8, "a slider's part is 8 bytes");
static_assert(sizeof(SliderItem) == kItemSize && offsetof(SliderItem, step) == 0x44
                  && offsetof(SliderItem, values) == 0x54 && offsetof(SliderItem, title) == 0x60
                  && offsetof(SliderItem, labels) == 0x68 && offsetof(SliderItem, changed) == 0x78
                  && offsetof(SliderItem, parts) == 0x7c && offsetof(SliderItem, repeatClock) == 0xac
                  && offsetof(SliderItem, slide) == 0xb6,
              "a slider");
static_assert(sizeof(WidgetRow) == 12, "a widget's row is 12 bytes");
static_assert(sizeof(KeywordRow) == 16, "a keyword's row is 16 bytes");
static_assert(sizeof(ScreenHandlersRow) == 24, "a row of the screens' handlers is 24 bytes");
static_assert(sizeof(ListRow) == 0x14, "a list is 0x14 bytes");

}  // namespace menu
}  // namespace nfs3hp

#endif
