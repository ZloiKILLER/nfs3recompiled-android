#include "port_menus.h"
#include "menu_handlers.h"
#include "menu_records.h"
#include "crt.h"
#include "port_buttons.h"
#include "port_text.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <cstring>
#include <string>

/* The menu files and the screens they make, rewritten (port.h says how).
 *
 * A .MNU is a list of items, each a section and its keys:
 *
 *   ; a comment
 *   [button]
 *   x = 120
 *   y = 200
 *   codelink = MAIN_LOCATION_BUTTON
 *   text = kTextTrack
 *   nextmenu = location
 *
 * The section names the widget (the registry at 0x557a84: type, name, the
 * item a new one starts as), whose template the new item starts from.  A key
 * is looked up in the parser's table at 0x557c10 -- the widget it belongs to
 * (1 for every widget), its name, its kind, the item's field it fills -- and
 * its value stored there by kind: a number of 1, 2 or 4 bytes, a string kept
 * in the menus' string pool, a line of the language's text, a float.  Spaces
 * and tabs in a key are dropped; a value starts at its first other
 * character.  Names are matched as written, case and all -- widgets, keys,
 * screens, codelinks, text names (strcmp) -- but for a screen's handlers,
 * found by its name in any case.  A button's nextmenu loads that screen too,
 * and the ones it leads to, so opening the first screen reads every one
 * reachable from it.  The screens are 0x24 bytes each from 0x6040d0 (their
 * name, their handlers, their first item), the items 0xbc bytes each from
 * 0x604ee0 (menu_records.h).
 *
 * Quirks of the original, kept: a number is taken only when every character
 * of it is a digit, so a negative one reads as 0; a line that is neither a
 * section nor a key = value -- a key with nothing after its '=' included --
 * is skipped (port: and logged, where the original waits for a key first).
 *
 * Each function is C++ with its arguments and its result.  The line read,
 * the key, the value and the path the screens are read with are the host's
 * strings; the codelinks are split on the host.  Two of the C library's
 * functions are the runtime's: fgets's line and sscanf's text and float are
 * host buffers (crt::host). */
#if defined(__clang__)
#pragma clang fp contract(off)
#else
#pragma fp_contract(off)
#endif

namespace nfs3hp
{
namespace port
{
namespace menus
{

namespace
{

using nfs::Float;

/* ---- The records (menu_records.h) ---- */

/* How a key's value is stored (KeywordRow::kind). */
enum Kind : u32
{
    kByte = 0,
    kWord = 1,
    kDword = 2,
    kLong = 3,
    kString = 4,
    kText = 5,
    kFloat = 6,
};

/* ---- The game's variables ---- */

constexpr Records<menu::WidgetRow> kWidgetRows{menu::kWidgets};
constexpr Records<menu::KeywordRow> kKeywordRows{menu::kKeywords};
constexpr Records<menu::Screen> kScreens{menu::kScreens};
constexpr int32_t kItemCapacity = int32_t(menu::kItemCapacity);
// The item made last (-1 for none), the menus' string pool and how much of
// it is used (64K), the screens there are, the path of the .MNU read for
// the error messages.
constexpr Var<int32_t> kLastItem{0x660bac};
constexpr Var<u32> kPoolUsed{0x660ba8};
constexpr Var<int32_t> kMenuCount{menu::kScreenCount};
constexpr Var<u32> kMenuPath{0x55921c};
constexpr u32 kPool = 0x5f40d0, kPoolSize = 0x10000;
// The names of the language's lines of text, for the text values.
constexpr Table<u32> kTextNames{0x561c44};
constexpr int32_t kTextNameCount = 0x789;
// The C library's character classes (Watcom's _IsTable, indexed by c + 1).
constexpr u32 kCharClasses = 0x564ef0;
constexpr uint8_t kDigit = 0x20;
// The widget a keyword names every widget with, a button's.
constexpr u32 kAnyWidget = 1, kButton = menu::kButton;
// fgets's bytes at most, its 0 among them (the line is char[0x502] in the code).
constexpr u32 kLineMost = 0x501;

// The game's strings: the codelinks' separators, "%f", "kText", "kMenu", the
// menus' folder, "%s.mnu", "rb", "nextmenu", ".mnu", the folder's ending.
constexpr u32 kSeparators = 0x5389e8, kFloatFormat = 0x538f70, kTextPrefix = 0x538f74, kMenuPrefix = 0x538f7c;
constexpr u32 kMenusDirectory = 0x538f84, kMenuFileFormat = 0x538f94, kReadBinary = 0x538f9c;
constexpr u32 kNextMenu = 0x538fa0, kMenuExtension = 0x538fac, kBackslash = 0x539600;

/* ---- Small things ---- */

u32 word(App* app, u32 at)
{
    return app->getMemory<u32>(at);
}

uint8_t byteAt(App* app, u32 at)
{
    return app->getMemory<uint8_t>(at);
}

void setByte(App* app, u32 at, uint8_t value)
{
    app->getMemory<uint8_t>(at) = value;
}

/* A string of the game's memory, on the host. */
const char* text(App* app, u32 at)
{
    return &app->getMemory<char>(at);
}

/* The game's string functions, inline: how long a string is, one copied (two
 * bytes a turn, the same bytes as strcpy), one appended. */
u32 length(App* app, u32 s)
{
    u32 n = 0;
    while (byteAt(app, s + n) != 0)
        ++n;
    return n;
}

void copyString(App* app, u32 to, u32 from)
{
    for (;; ++to, ++from)
    {
        const uint8_t c = byteAt(app, from);
        setByte(app, to, c);
        if (c == 0)
            break;
    }
}

void appendString(App* app, u32 to, u32 from)
{
    copyString(app, to + length(app, to), from);
}

/* rep movsd / rep movsb of `bytes` bytes, forwards. */
void copyBlock(App* app, u32 to, u32 from, u32 bytes)
{
    for (u32 i = 0; i < bytes / 4; ++i)
        app->getMemory<u32>(to + 4 * i) = word(app, from + 4 * i);
    for (u32 i = bytes & ~3u; i < bytes; ++i)
        setByte(app, to + i, byteAt(app, from + i));
}

/* inc dl, the class table indexed by it, test 0x20: a digit. */
bool isDigit(App* app, uint8_t c)
{
    return (byteAt(app, kCharClasses + uint8_t(c + 1)) & kDigit) != 0;
}

/* The item `index`'s address: ((index * 3 << 4) - index) * 4 on from the
 * table, 32 bits wide. */
u32 itemAt(int32_t index)
{
    return menu::kItems + u32(index) * menu::kItemSize;
}

/* The path `path` ended with a '\' (0x4529a0's, on the host). */
void backslashAdded(App* app, std::string& path)
{
    if (path.empty() || path.back() != '\\')
        path += text(app, kBackslash);
}

/* fgets of the runtime's (0x4f0570) into `line`, its bytes up to their 0: false at the file's end.  Its buffer is char[0x502] in the code (the bytes past what it reads are not looked
 * at). */
bool lineRead(App* app, u32 file, std::string& line)
{
    std::string buffer(kLineMost + 1, ' ');
    const char* const read = crt::host::fgets(app, buffer.data(), kLineMost, file);
    if (read == nullptr)
        return false;
    line = buffer.c_str();
    return true;
}

/* sscanf(text, "%f", &value) of the runtime's (0x4f0548): how many it read (EOF for none), the float's
 * bits to `bits`.  Where it writes no float the code reads its local unset: 0
 * here. */
u32 floatScanned(App* app, const std::string& value, u32& bits)
{
    u32 read = 0;
    const u32 n = crt::host::sscanf(app, value.c_str(), kFloatFormat, {&read});
    bits = read;
    return n;
}

}  // namespace

/* ---- The item lookup ---- */

/* 0x4429c0's on the host: whether a codelink names `name`.  A codelink may hold several names, apart by the
 * separators (strtok's, on a copy of it, in the code: a name runs from a character that is no separator to
 * the next separator or the end). */
bool host::codelinkNames(App* app, const char* codelink, const char* name)
{
    const char* const separators = text(app, kSeparators);
    const auto separator = [&](char c) { return c != 0 && std::strchr(separators, c) != nullptr; };
    const std::size_t nameLength = std::strlen(name);
    for (const char* p = codelink;;)
    {
        while (separator(*p))
            ++p;
        if (*p == 0)
            return false;
        const char* const start = p;
        while (*p != 0 && !separator(*p))
            ++p;
        if (std::size_t(p - start) == nameLength && std::memcmp(start, name, nameLength) == 0)
            return true;
        if (*p == 0)
            return false;
        ++p;
    }
}

/* 0x4429c0's: whether the codelink at `codelink` names the name at `name`; 0 for none of either. */
int32_t codelinkMatched(App* app, u32 codelink, u32 name)
{
    if (codelink == 0 || name == 0)
        return 0;
    return host::codelinkNames(app, text(app, codelink), text(app, name)) ? 1 : 0;
}

namespace
{

/* 0x442b10's: a screen's handlers, found by its name in the table at
 * 0x555c48; a screen not there keeps the ones it has. */
void handlersAssigned(App* app, u32 screen)
{
    menu::Screen& s = record<menu::Screen>(app, screen);
    for (u32 entry = menu::kScreenHandlers; word(app, entry) != 0; entry += sizeof(menu::ScreenHandlersRow))
    {
        if (crt::stricmp(app, word(app, entry), s.name) != 0)
            continue;
        const menu::ScreenHandlersRow& h = record<menu::ScreenHandlersRow>(app, entry);
        s.onLoad = h.handlers[0];
        s.unused04 = h.handlers[1];
        s.onEnter = h.handlers[2];
        s.onExit = h.handlers[3];
        s.onFrame = h.handlers[4];
        return;
    }
}

/* ---- The parser's tables ---- */

/* 0x448f00's: a key's row in the keyword table, for a widget of `type`: one
 * of its own or one every widget has.  -1 for none. */
int32_t keywordFound(App* app, const std::string& keyword, u32 type)
{
    for (int32_t i = 0;; ++i)
    {
        const menu::KeywordRow& row = kKeywordRows(app, i);
        if (row.widget == 0)
            return -1;
        if (keyword == text(app, row.name) && (type == row.widget || row.widget == kAnyWidget))
            return i;
    }
}

/* 0x448f50's: a string kept in the menus' string pool; 0 when it is full. */
u32 stringStored(App* app, const std::string& string)
{
    const u32 used = kPoolUsed(app);
    const u32 bytes = u32(std::strlen(string.c_str()));
    if (used + bytes + 1 >= kPoolSize)
        return 0;
    const u32 copy = kPool + used;
    arena::putText(app, copy, string.c_str());
    kPoolUsed.set(app, kPoolUsed(app) + bytes + 1);
    return copy;
}

/* 0x448fd0's: a widget's type by its name, -1 when there is none of it. */
int32_t widgetTyped(App* app, const char* name)
{
    for (int32_t i = 0;; ++i)
    {
        const menu::WidgetRow& w = kWidgetRows(app, i);
        if (w.type == 0)
            return -1;
        if (std::strcmp(name, text(app, w.name)) == 0)
            return int32_t(w.type);
    }
}

/* 0x449020's: a widget's name by its type, 0 for none.  Nothing calls it. */
[[maybe_unused]] u32 widgetNamed(App* app, u32 type)
{
    for (int32_t i = 0;; ++i)
    {
        const menu::WidgetRow& w = kWidgetRows(app, i);
        if (w.type == 0)
            return 0;
        if (w.type == type)
            return w.name;
    }
}

/* 0x449060's: an item made a widget of `type`, from its template; a type not
 * in the registry leaves it as it is.  Its result: the item's size when it was
 * made, else the registry row's offset past the last. */
int32_t itemInitialised(App* app, u32 index, u32 type)
{
    int32_t row = 0;
    while (kWidgetRows(app, row).type != 0 && kWidgetRows(app, row).type != type)
        ++row;
    if (kWidgetRows(app, row).type == 0)
        return int32_t(u32(row) * sizeof(menu::WidgetRow));
    const u32 from = kWidgetRows(app, row).templ;
    const u32 to = itemAt(int32_t(index));
    copyBlock(app, to, from, menu::kItemSize);
    return int32_t(menu::kItemSize);
}

/* 0x4490e0's: the widget a key "[name]" makes, -1 for a key that is no
 * section.  The closing bracket is cut off the key. */
int32_t sectionTyped(App* app, std::string& key)
{
    if (key.empty() || key[0] != '[')
        return -1;
    if (key.back() != ']')
        return -1;
    key.pop_back();
    return widgetTyped(app, key.c_str() + 1);
}

/* ---- The values ---- */

/* 0x449130's, 0x449170's: a number (atoi's or atol's, the same code), when
 * every character is a digit; else 0.  (atoi's leading blanks and sign make
 * no digits: such a text is 0 either way.) */
int32_t numberParsed(App* app, const std::string& value)
{
    u32 number = 0;
    for (const char c : value)
    {
        if (c == 0)
            break;
        if (!isDigit(app, uint8_t(c)))
            return 0;
        number = number * 10 + uint8_t(c) - '0';
    }
    return int32_t(number);
}

/* 0x4491b0's: a float, into `parsed` (the thunk leaves it on the x87's
 * stack), when sscanf reads one and every character is a digit, '.', or '-';
 * 0.0 otherwise.  For a text of nothing (sscanf's EOF, no float written) the
 * code takes its local unset: 0 here (floatScanned). */
void floatParsed(App* app, const std::string& value, float& parsed)
{
    u32 bits = 0;
    const u32 read = floatScanned(app, value, bits);
    u32 loaded = 0;
    if (read != 0)
    {
        for (const char* c = value.c_str();; ++c)
        {
            if (*c == 0)
            {
                loaded = bits;
                break;
            }
            if (isDigit(app, uint8_t(*c)) || *c == '.' || *c == '0' || *c == '-')
                continue;
            break;
        }
    }
    float f;
    std::memcpy(&f, &loaded, sizeof f);
    parsed = float(Float(f));  // fld dword
}

/* 0x449240's: an item's field set from a key's value, by the key's kind.
 * Its result: how many bytes it stored, or the value for a kind there is not. */
int32_t fieldSet(App* app, u32 index, int32_t keyword, const std::string& value)
{
    const menu::KeywordRow& row = kKeywordRows(app, keyword);
    const u32 field = itemAt(int32_t(index)) + (row.field - menu::kItems);
    switch (row.kind)
    {
    case kByte:
    case kWord:
    case kDword:
    case kLong:
    {
        const int32_t n = numberParsed(app, value);
        const u32 size = row.kind == kByte ? 1 : row.kind == kWord ? 2 : 4;
        std::memcpy(&app->getMemory<uint8_t>(field), &n, size);  // little endian
        return int32_t(size);
    }
    case kString:
        app->getMemory<u32>(field) = stringStored(app, value);
        return 4;
    case kText:
    {
        // "kText..." or "kMenu...": the language's line of that name; any
        // other value, or a name not found, the string itself.
        const u32 string = stringStored(app, value);
        u32 line = 0;
        const bool named = crt::strstr(app, string, kTextPrefix) == string
                           || crt::strstr(app, string, kMenuPrefix) == string;
        if (named)
        {
            for (int32_t id = 0; id < kTextNameCount; ++id)
            {
                const u32 name = kTextNames(app, id);
                if (crt::strcmp(app, string, name) != 0)
                    continue;
                // The name, handed on to the text lookup.
                const int32_t found = text::host::lineText(app, id, name);
                line = u32(found);
                break;
            }
        }
        app->getMemory<u32>(field) = line != 0 ? line : string;
        return 4;
    }
    case kFloat:
    {
        float f = 0.0f;
        floatParsed(app, value, f);
        std::memcpy(&app->getMemory<uint8_t>(field), &f, sizeof f);
        return 4;
    }
    }
    // A kind there is not stores nothing.
    return 0;
}

/* ---- The file ---- */

/* 0x4493b0's: the next "key = value" of a .MNU, or a section's "[key]";
 * blank lines and comments (';') skipped, `lineCount` counting the lines
 * read, `path` the file's for the log.  0 at the end of the file. */
int32_t entryRead(App* app, u32 file, const std::string& path, std::string& key, std::string& value, u32& lineCount)
{
    std::string line;
    for (;;)
    {
        key.clear();
        value.clear();
        if (!lineRead(app, file, line))
            return 0;
        ++lineCount;

        // Line ends, anywhere in the line, cut.
        const std::size_t end = line.find_first_of("\r\n");
        if (end != std::string::npos)
            line.resize(end);
        if (line.empty() || line[0] == ';')
            continue;

        // The key: up to '=', without its spaces and tabs.
        std::size_t index = 0;
        while (index < line.size())
        {
            const char c = line[index++];
            if (c == '=')
                break;
            if (c != ' ' && c != '\t')
                key += c;
        }
        if (key.empty())
            continue;
        if (index == line.size() && key.back() != ']')
        {
            // Neither a section nor a key with a value: no '=', or nothing after it.
            SDL_Log("[FE] %s: line %u skipped: %.80s", path.c_str(), unsigned(lineCount), line.c_str()); /* port */
            continue;
        }

        // The value: the rest, from its first character that is no space.
        while (index < line.size() && (line[index] == ' ' || line[index] == '\t'))
            ++index;
        value = line.substr(index);
        return 1;
    }
}

/* 0x449990's: a screen's onLoad handler, once. */
void onLoadCalled(App* app, u32 screen)
{
    menu::Screen& s = record<menu::Screen>(app, screen);
    if (s.loaded != 0)
        return;
    if (s.onLoad != 0)
    {
        // Through its ID (menu_handlers.h).  None is known: every row of the handler table (0x555c48) has 0
        // there, and the screens' table starts zeroed (.bss).
        menu::onLoad(app, s.onLoad, screen);
    }
    record<menu::Screen>(app, screen).loaded = 1;
}

}  // namespace

/* 0x449510's: the screen `name` loaded -- with every screen its buttons lead
 * to -- unless it is loaded already.  With `reset`, every screen, item and
 * string loaded so far is let go first.  A screen whose .MNU cannot be
 * opened stays, without items. */
int32_t menusLoaded(App* app, u32 name, u32 reset)
{
    // The exe's tables of handlers hold IDs from here on (menu_handlers.h): the screens and items made below
    // start with IDs.
    menu::tablesConverted(app);
    std::string key, value;
    u32 lineCount = 0;

    if (reset != 0)
    {
        kLastItem.set(app, -1);
        kPoolUsed.set(app, 0);
        kMenuCount.set(app, 0);
        for (int32_t i = 0; i < kItemCapacity; ++i)
            app->getMemory<u32>(itemAt(i)) = 0;
    }
    else
    {
        int32_t i = 0;
        for (; i < kMenuCount(app); ++i)
            if (crt::strcmp(app, name, kScreens(app, i).name) == 0)
                break;
        if (i < kMenuCount(app))
            return 1;
    }

    // A screen added at the end of the table, its handlers by its name: the
    // name given, or the last item's nextmenu, read after the screen's record
    // is cleared.
    const auto addMenu = [&](u32 menuName, bool fromItem) {
        const int32_t count = kMenuCount(app);
        const u32 screen = kScreens.address(count);
        crt::memset(app, screen, 0, u32(sizeof(menu::Screen)));
        kScreens(app, count).name =
            fromItem ? record<menu::ButtonItem>(app, itemAt(kLastItem(app))).nextMenu : menuName;
        kMenuCount.set(app, count + 1);
        handlersAssigned(app, screen);
    };
    addMenu(name, false);

    // Each screen added, the ones its buttons add included.
    for (int32_t index = kMenuCount(app) - 1; index < kMenuCount(app); ++index)
    {
        const u32 screen = kScreens.address(index);
        std::string path = text(app, kMenusDirectory);
        backslashAdded(app, path);
        path += crt::host::format(app, kMenuFileFormat, arena::Words{kScreens(app, index).name});
        const u32 file = crt::host::fopen(app, path.c_str(), text(app, kReadBinary));
        if (file == 0)
            continue;
        // The code keeps the path's address here, on its stack, for errors no code of the port's gives: no
        // address of the game's memory holds it here.
        kMenuPath.set(app, 0);
        record<menu::Screen>(app, screen).firstItem = int16_t(uint16_t(u32(kLastItem(app))) + 1);
        lineCount = 0;

        for (;;)
        {
            if (entryRead(app, file, path, key, value, lineCount) == 0)
                break;

            // A section: the next item, a widget of its type.
            const int32_t type = sectionTyped(app, key);
            if (type != -1)
            {
                const int32_t last = kLastItem(app);
                if (last >= kItemCapacity)
                    continue;
                kLastItem.set(app, last + 1);
                itemInitialised(app, u32(last + 1), u32(type));
                continue;
            }

            // A key: the last item's field set.
            const int32_t last = kLastItem(app);
            const int32_t keyword = keywordFound(app, key, record<menu::Item>(app, itemAt(last)).type);
            if (keyword == -1)
                continue;
            fieldSet(app, u32(last), keyword, value);

            // A button's nextmenu: that screen added, unless it is there.
            const menu::KeywordRow& row = kKeywordRows(app, keyword);
            if (row.widget != kButton)
                continue;
            if (crt::strcmp(app, row.name, kNextMenu) != 0)
                continue;
            const u32 next = record<menu::ButtonItem>(app, itemAt(kLastItem(app))).nextMenu;
            if (byteAt(app, next) == 0)
                continue;
            int32_t known = 0;
            for (; known < kMenuCount(app); ++known)
                if (crt::strcmp(app, record<menu::ButtonItem>(app, itemAt(kLastItem(app))).nextMenu,
                                         kScreens(app, known).name) == 0)
                    break;
            if (known != kMenuCount(app))
                continue;
            addMenu(0, true);
        }
        crt::fclose(app, file);
        // The screen's end: an item made of type 0, which leaves it as it is.
        const int32_t end = kLastItem(app) + 1;
        kLastItem.set(app, end);
        itemInitialised(app, u32(end), 0);
    }

    for (int32_t i = 0; i < kMenuCount(app); ++i)
        onLoadCalled(app, kScreens.address(i));
    return 1;
}

/* 0x4529a0's core: the path at `path` ended with a '\'; 0. */
u32 backslashEnded(App* app, u32 path)
{
    const u32 n = length(app, path);
    if (n == 0 || byteAt(app, path + n - 1) != '\\')
        appendString(app, path, kBackslash);
    return 0;
}

u32 pathBackslashed(App* app, u32 path)
{
    return backslashEnded(app, path);
}

}  // namespace menus
}  // namespace port
}  // namespace nfs3hp
