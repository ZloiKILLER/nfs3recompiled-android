#include <lib/file.h>
#include <SDL3/SDL.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

/* The port's versions of the game's menu files, handed to the game in place of
 * the imported ones (nfs::File::setReadSubstitute); the imported data stays
 * as it was.
 *
 * MENUS/MAINSPLT.MNU, the main menu for two players on one machine, as the
 * CD has it, lacks two things MAIN.MNU and later copies of the file have:
 * - the makers' names drifting behind the items, MAIN.MNU's image `nfsl`
 *   (codelink texteffects) -- the same [image] put in after `mask`, where the
 *   later copies have it;
 * - car and opponent lists nine lines long (maxvisitem=9), not seven and five.
 * The rows the items stand in are moved up as the screen opens
 * (native_frontend_main.cpp, onSplitEnter), so the longer lists fit.
 *
 * MENUS/SETUP.MNU, the first screen: its "NFS Web Site" button opens Options
 * instead, the way the race screen's Options button does (nextmenu=options,
 * MAIN.MNU's text for it).  Its codelink goes too, or the screen's code
 * (0x452f80) would find it by SETUP_NfsWebSite and make it open the web
 * site again; the code passes over a button it does not find.
 *
 * MENUS/GRAPHICS.MNU and PSGRAPH.MNU, the Graphics screens of the front end
 * and of the pause menu: no Car Chrome and no Car Shading, which follow
 * Special Effects instead (GameSettings::carChromeAndShading), at the user's
 * word, 2026-12-16; the items under them close up, the front end's two rows
 * up, the pause menu's two buttons' heights.  No Horizon either, which follows
 * Special Effects too (skyLevel); in its place the port's Shading, how the
 * colours are worked out (GameSettings::portShading), and under it, in the
 * front end's alone, Mipmaps, smaller copies of the textures for what is far
 * off (portMipmaps), which are made as a race loads; 2026-12-30.
 *
 * MENUS/ADVGRPH.MNU and PSGRAPH.MNU, the graphics reached from the front end
 * and from the pause menu: no Perspective, which picks a rasteriser this port
 * does not have -- OpenGL interpolates perspective-correct by construction, so
 * the entry only ever stood there grey.  Advanced Graphics also gets gamma,
 * brightness and contrast, sliders of the same kind as Alpha Intensity
 * (port_display.cpp binds them), and then takes the eight rows of the front
 * end's table, the ones Graphics itself stands in, in place of six in the
 * middle of them.  The pause menu's has Alpha Intensity alone, in Perspective's
 * row: the display sliders were taken off it at the user's word (2026-11-13).
 *
 * MENUS/CONNECT.MNU, how the game is connected: IPX named for what it is here,
 * and under TCP/IP's button the Network Mode and this phone's address, in the
 * rows of the hidden modem and serial; port_connect.cpp fills them in.
 *
 * MENUS/CONTROL1.MNU and PSCNTL1.MNU, the Controllers screens of the front end
 * and of the pause menu: a Touchscreen and a Gamepads button over Dead Zone,
 * made from Dead Zone's own section without the screen it leads to --
 * port_controls_menu.cpp gives them their handlers.  The pause menu's stand a
 * button's height over each other.  The front end's has no Function Keys
 * button, and the buttons under it close up: the function keys open from
 * Predefined Keys (the user's word, 2026-12-16).  The port's two take the empty
 * row over Dead Zone and Dead Zone's own, and the buttons from there on go a
 * row down, to the first empty one.
 *
 * MENUS/HARDKEYS.MNU, Predefined Keys: no Alt+P, the screen capture, which the
 * port does not have; in its row under Keypad Minus a Function Keys button to
 * the screen of the function keys, Controllers' own button for it.
 *
 * MENUS/HARDKEYS.MNU and FUNKEYS.MNU: the keys' names, each a plate (image
 * sbut) with a text on it, which the game holds still as the screens open
 * (0x559c68), made buttons of Controllers' kind in the same rows, which slide
 * in and out with the screen; port_buttons.cpp keeps the pointer and the keys
 * off them by their codelink, "label".
 *
 * MENUS/FORCE.MNU and PSFORCE.MNU, the Force Feedback screens: a Vibration
 * button under the sliders, where the effects are felt -- the launcher's
 * choice, the same three -- named in its own text, which port_controls_menu.cpp
 * writes over the longest of them.  Done's section made into it: the front
 * end's in its table's row 0, the first, in the style of a screen's buttons;
 * the pause menu's over Stick Volume, where the sliders' names start; the
 * sliders go a row down and close up under it (native_frontend_options.cpp). */

namespace nfs3hp
{

/* The Vibration button's text as the menu file has it: the longest it ever
 * says, the room port_controls_menu.cpp writes into. */
extern const char kVibrationPlaceholder[] = "Vibration: Gamepad";

namespace
{

bool endsWith(const std::string& text, const char* suffix)
{
    const std::string tail(suffix);
    if (text.size() < tail.size())
        return false;
    for (size_t i = 0; i < tail.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(text[text.size() - tail.size() + i])) != tail[i])
            return false;
    return true;
}

std::string lower(std::string text)
{
    for (char& c : text)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool readWhole(const std::string& path, std::string& out)
{
    size_t size = 0;
    void* data = SDL_LoadFile(path.c_str(), &size);
    if (!data)
        return false;
    out.assign(static_cast<const char*>(data), size);
    SDL_free(data);
    return true;
}

std::vector<std::string> splitLines(const std::string& text)
{
    std::vector<std::string> lines;
    for (size_t at = 0; at <= text.size();)
    {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        lines.push_back(line);
        at = end + 1;
    }
    return lines;
}

std::string joinLines(const std::vector<std::string>& lines, const std::string& eol)
{
    std::string joined;
    for (size_t i = 0; i < lines.size(); ++i)
    {
        joined += lines[i];
        if (i + 1 < lines.size())
            joined += eol;
    }
    return joined;
}

std::string endOfLine(const std::string& text)
{
    return text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
}

/* A section of a .MNU: its "[kind]" line and the lines up to the next. */
using Section = std::vector<std::string>;

std::vector<Section> splitSections(const std::vector<std::string>& lines)
{
    std::vector<Section> sections(1);  // what stands before the first "["
    for (const std::string& line : lines)
    {
        if (!line.empty() && line[0] == '[')
            sections.emplace_back();
        sections.back().push_back(line);
    }
    return sections;
}

std::vector<std::string> joinSections(const std::vector<Section>& sections)
{
    std::vector<std::string> lines;
    for (const Section& section : sections)
        lines.insert(lines.end(), section.begin(), section.end());
    return lines;
}

/* The value of `key` (lower case) in the section, lower case; empty without it. */
std::string valueOf(const Section& section, const std::string& key)
{
    const std::string prefix = key + "=";
    for (const std::string& line : section)
        if (lower(line).rfind(prefix, 0) == 0)
            return lower(line.substr(prefix.size()));
    return std::string();
}

/* `key` set to `value`; false where the section has no such line.  The key keeps
 * the file's spelling: the game matches keys case for case (strcmp, 0x448f00),
 * and "texty" for the file's "textY" would be a key it does not know -- the
 * slider's name then never comes to its row. */
bool setValue(Section& section, const std::string& key, const std::string& value)
{
    const std::string prefix = key + "=";
    for (std::string& line : section)
    {
        if (lower(line).rfind(prefix, 0) == 0)
        {
            line = line.substr(0, prefix.size()) + value;
            return true;
        }
    }
    return false;
}

/* The new sliders: their codelinks (port_display.cpp finds them by these),
 * their names and the step that lands on every 5%, so that the setting that
 * leaves the picture alone can be hit exactly.  Ranges in port_display.cpp. */
struct AdjustmentSlider
{
    const char* codelink;
    const char* title;
    const char* step;
};
constexpr AdjustmentSlider kAdjustmentSliders[3] = {
    { "DISPLAY_GAMMA", "Gamma", "0.033333" },
    { "DISPLAY_BRIGHTNESS", "Brightness", "0.050000" },
    { "DISPLAY_CONTRAST", "Contrast", "0.033333" },
};

/* A new slider out of Alpha Intensity's section, without the labels at the ends
 * of its bar; false where it is not laid out as expected. */
bool makeAdjustmentSlider(Section& slider, const AdjustmentSlider& made)
{
    Section kept;
    for (const std::string& line : slider)
    {
        const std::string key = lower(line);
        if (key.rfind("minlabeltext=", 0) != 0 && key.rfind("maxlabeltext=", 0) != 0)
            kept.push_back(line);
    }
    slider = kept;
    return setValue(slider, "codelink", made.codelink) && setValue(slider, "text", made.title)
        && setValue(slider, "snap", made.step) && setValue(slider, "r0_step", made.step);
}

/* View Angle's button and list under the name players know it by (the port's
 * View Angle change, nfs3hp_main.cpp's viewAngleFor). */
constexpr const char* kFieldOfView = "Field of View";

/* The CD's ADVGRPH.MNU with Perspective out, what stands above it a row up and
 * the sliders in the rows below, View Angle named Field of View; empty when it
 * is not laid out as expected. */
std::string fixAdvancedGraphics(const std::string& original)
{
    /* The rows the sliders stand in, and where the plate under a slider's name
     * goes for each: its x and y are those of the row (0x559c6c, 0x559c94). */
    constexpr int kAlphaRow = 4;
    struct Plate { const char* x; const char* y; };
    constexpr Plate kPlates[4] = { { "4", "278" }, { "9", "313" }, { "16", "348" }, { "27", "383" } };

    bool perspective = false, cascade = false, plate = false, slider = false;
    int moved = 0;
    std::vector<Section> out;
    for (const Section& section : splitSections(splitLines(original)))
    {
        const std::string codelink = valueOf(section, "codelink");
        const std::string list = valueOf(section, "listname");
        if (codelink == "graph_persp" || codelink == "graph_persp_cascade")
        {
            (codelink == "graph_persp" ? perspective : cascade) = true;
            continue;
        }
        out.push_back(section);
        Section& kept = out.back();
        if (list == "viewlevel" || list == "zbuffer" || list == "viewangle" || list == "projtex")
        {
            const std::string row = valueOf(kept, "ypos");
            if (row.size() != 1 || row[0] < '1' || row[0] > '4')
                return std::string();
            setValue(kept, "ypos", std::string(1, char(row[0] - 1)));
            if (list == "viewangle")
                setValue(kept, "text", kFieldOfView);
            ++moved;
        }
        else if (codelink == "sfx_intensity")
        {
            const Section alpha = kept;
            if (!setValue(kept, "ypos", std::to_string(kAlphaRow)))
                return std::string();
            for (int i = 0; i < 3; ++i)
            {
                Section made = alpha;
                if (!makeAdjustmentSlider(made, kAdjustmentSliders[i])
                    || !setValue(made, "ypos", std::to_string(kAlphaRow + 1 + i)))
                    return std::string();
                out.push_back(made);
            }
            slider = true;
        }
        else if (valueOf(kept, "image") == "sbut")
        {
            const Section first = kept;
            if (!setValue(kept, "x", kPlates[0].x) || !setValue(kept, "y", kPlates[0].y))
                return std::string();
            for (int i = 1; i < 4; ++i)
            {
                Section made = first;
                setValue(made, "x", kPlates[i].x);
                setValue(made, "y", kPlates[i].y);
                out.push_back(made);
            }
            plate = true;
        }
    }
    // Each of the four lists has its button and its cascade.
    if (!perspective || !cascade || !plate || !slider || moved != 8)
        return std::string();
    return joinLines(joinSections(out), endOfLine(original));
}

/* Whether a section is Car Chrome's or Car Shading's, a button or its list. */
bool carLooksItem(const Section& section)
{
    const std::string list = valueOf(section, "listname");
    return list == "carchrome" || list == "carlight";
}

/* Horizon's, a button or its list, made Shading's (nfs3hp_main.cpp's list) where it stands; how many were. */
int shadingForHorizon(std::vector<Section>& sections)
{
    int made = 0;
    for (Section& section : sections)
        if (valueOf(section, "listname") == "hrzlevel" && setValue(section, "listname", "shading")
            && setValue(section, "text", "Shading"))
            ++made;
    return made;
}

/* How far an item moves up when the items at `removed` are taken out: a
 * place for each of them above it. */
int placesAbove(const std::vector<int>& removed, int at)
{
    int places = 0;
    for (int place : removed)
        if (place < at)
            ++places;
    return places;
}

/* The CD's GRAPHICS.MNU without Car Chrome and Car Shading, and what stood
 * under them as many rows up as were taken out above it -- discs lay the
 * screen out differently (one has Wide Screen in row 1, one a mirror and the
 * view distance at its end); the port's Render Scale (screen_shapes.h) under
 * Screen Size, a button and its list as Screen Size's, in row 1, and what is
 * under it a row down; Shading in Horizon's place and Mipmaps, made from it
 * the same way, under it: as many rows in all as the disc's; empty when it is
 * not laid out as expected. */
std::string fixGraphics(const std::string& original)
{
    const std::vector<Section> sections = splitSections(splitLines(original));
    std::vector<int> removed;  // the rows taken out
    int removedSections = 0, horizonRow = -1;
    for (const Section& section : sections)
        if (valueOf(section, "listname") == "hrzlevel")
            horizonRow = std::atoi(valueOf(section, "ypos").c_str());
        else if (carLooksItem(section))
        {
            const std::string row = valueOf(section, "ypos");
            if (row.empty())
                return std::string();
            const int at = std::atoi(row.c_str());
            if (std::find(removed.begin(), removed.end(), at) == removed.end())
                removed.push_back(at);
            ++removedSections;
        }
    // A button and its list for each of the two, in rows of their own.
    if (removedSections != 4 || removed.size() != 2 || horizonRow <= 0)
        return std::string();
    std::vector<Section> out;
    int scale = 0, mipmaps = 0;  // Render Scale's button and list made, and Mipmaps'
    for (const Section& section : sections)
    {
        if (carLooksItem(section))
            continue;
        out.push_back(section);
        const std::string row = valueOf(section, "ypos");
        if (row.empty())
            continue;
        const int at = std::atoi(row.c_str());
        if (std::find(removed.begin(), removed.end(), at) != removed.end())
            return std::string();
        // Row 0 is Screen Size's and the title's and the bottom buttons' (each its own); the rest a row down, two under
        // Horizon's.
        const int place = at - placesAbove(removed, at);
        if (place > 0 && !setValue(out.back(), "ypos", std::to_string(place + (at > horizonRow ? 2 : 1))))
            return std::string();
        if (valueOf(section, "listname") == "hrzlevel")
        {
            Section made = section;
            if (!setValue(made, "listname", "mipmaps") || !setValue(made, "text", "Mipmaps")
                || !setValue(made, "ypos", std::to_string(place + 2)))
                return std::string();
            out.push_back(made);
            ++mipmaps;
        }
        if (valueOf(section, "listname") == "winsize")
        {
            Section made = section;
            if (place != 0 || !setValue(made, "listname", "renderscale") || !setValue(made, "text", "Render Scale")
                || !setValue(made, "ypos", "1"))
                return std::string();
            out.push_back(made);
            ++scale;
        }
    }
    if (scale != 2 || mipmaps != 2 || shadingForHorizon(out) != 2)
        return std::string();
    return joinLines(joinSections(out), endOfLine(original));
}

/* The CD's PSGRAPH.MNU with Perspective out and Alpha Intensity, under its own
 * name, in its place, and without Car Chrome and Car Shading: the buttons
 * under each of the three taken out a button's height up, and Alpha Intensity
 * with them; Shading in Horizon's place; View Angle named Field of View; empty
 * when it is not laid out as expected. */
std::string fixPauseGraphics(const std::string& original)
{
    constexpr int kStep = 20;  // the buttons' rows
    const std::vector<Section> sections = splitSections(splitLines(original));
    std::vector<int> removed;  // the y of each button taken out
    int perspectiveY = -1;
    for (const Section& section : sections)
    {
        const bool perspective = valueOf(section, "codelink") == "graph_persp";
        if (perspective || carLooksItem(section))
        {
            const std::string y = valueOf(section, "y");
            if (y.empty())
                return std::string();
            removed.push_back(std::atoi(y.c_str()));
            if (perspective)
                perspectiveY = removed.back();
        }
    }
    if (perspectiveY < 0 || removed.size() != 3)
        return std::string();
    bool slider = false;
    std::vector<Section> out;
    for (const Section& section : sections)
    {
        if (valueOf(section, "codelink") == "graph_persp" || carLooksItem(section))
            continue;
        out.push_back(section);
        if (valueOf(section, "codelink") == "sfx_intensity")
        {
            // In Perspective's row, where the buttons above it have closed up to.
            const int y = perspectiveY - kStep * placesAbove(removed, perspectiveY);
            if (!setValue(out.back(), "y", std::to_string(y)) || !setValue(out.back(), "texty", std::to_string(y)))
                return std::string();
            slider = true;
            continue;
        }
        if (valueOf(section, "buttontype") != "blist")
            continue;
        if (valueOf(section, "listname") == "viewangle")
            setValue(out.back(), "text", kFieldOfView);
        const int y = std::atoi(valueOf(section, "y").c_str());
        if (const int up = placesAbove(removed, y))
            if (!setValue(out.back(), "y", std::to_string(y - kStep * up)))
                return std::string();
    }
    if (!slider || shadingForHorizon(out) != 1)
        return std::string();
    return joinLines(joinSections(out), endOfLine(original));
}

/* The CD's MAINSPLT.MNU with the two changes; empty when it has them already
 * or is not laid out as expected. */
std::string fixSplitMenu(const std::string& original)
{
    if (lower(original).find("image=nfsl") != std::string::npos)
        return std::string();
    const std::vector<std::string> lines = splitLines(original);

    // Sections: where each starts, and the lists' and the mask's.
    std::vector<std::string> out;
    bool afterMask = false, logoIn = false;
    std::string sectionList;
    std::vector<size_t> maxVisible;  // the lines of the section now open
    auto closeSection = [&]() {
        if (sectionList == "cars" || sectionList == "car2" || sectionList == "opcars")
            for (size_t line : maxVisible)
                out[line] = "maxvisitem=9";
        sectionList.clear();
        maxVisible.clear();
    };
    for (const std::string& line : lines)
    {
        const std::string key = lower(line);
        if (!key.empty() && key[0] == '[')
        {
            closeSection();
            if (afterMask && !logoIn)
            {
                for (const char* logo : { "[image]", "x=236", "y=118", "priority=6", "codelink=texteffects",
                                          "image=nfsl", "fadelevel=0", "" })
                    out.push_back(logo);
                logoIn = true;
            }
        }
        else if (key == "image=mask")
            afterMask = true;
        else if (key.rfind("listname=", 0) == 0)
            sectionList = key.substr(9);
        else if (key.rfind("maxvisitem=", 0) == 0)
            maxVisible.push_back(out.size());
        out.push_back(line);
    }
    closeSection();
    if (!logoIn)
        return std::string();
    return joinLines(out, endOfLine(original));
}

/* The CD's SETUP.MNU with the web site button turned into Options; empty when
 * it has no such button. */
std::string fixSetupMenu(const std::string& original)
{
    std::vector<std::string> lines = splitLines(original);

    // The section the button is in: from the [button] before its codelink to
    // the next section.
    size_t codelink = lines.size();
    for (size_t i = 0; i < lines.size(); ++i)
        if (lower(lines[i]) == "codelink=setup_nfswebsite")
            codelink = i;
    if (codelink == lines.size())
        return std::string();
    size_t end = codelink + 1;
    while (end < lines.size() && (lines[end].empty() || lines[end][0] != '['))
        ++end;
    lines[codelink] = "codelink=SETUP_OPTIONS";
    bool text = false;
    for (size_t i = codelink + 1; i < end; ++i)
    {
        if (lower(lines[i]).rfind("text=", 0) == 0)
        {
            lines[i] = "text=kMenuMAINOptions001";
            lines.insert(lines.begin() + std::ptrdiff_t(i) + 1, "nextmenu=options");
            text = true;
            break;
        }
    }
    if (!text)
        return std::string();
    return joinLines(lines, endOfLine(original));
}

/* A line of text of the connection screen; text the place port_connect.cpp
 * writes into, its length the room it has there. */
Section connectText(const char* codelink, const char* text, int x, int y, int colour, int row, int align)
{
    return { "[text]", "x=" + std::to_string(x), "y=" + std::to_string(y), "priority=0",
             std::string("codelink=") + codelink, "postonly=0", "mainonly=0", "EnableForDemo=1", "EnableForE3Demo=1",
             "", std::string("text=") + text, "texttype=0", "color=" + std::to_string(colour), "italic=0",
             "scale=0.000000", "ypos=" + std::to_string(row), "align=" + std::to_string(align), "", "" };
}

/* The CD's CONNECT.MNU with those changes; empty when it is not laid out as
 * expected. */
std::string fixConnectMenu(const std::string& original)
{
    // Rows 4 and 5 of the table at 0x559c6c, 0x559c94; align 3 stands a text beside its row.
    constexpr int kModeRow = 4, kAddressRow = 5, kAddressRowX = 9, kAddressRowY = 313;
    constexpr int kYellow = 0, kBlue = 1, kBesideRow = 3, kPlateText = 11;
    bool ipx = false, tcp = false;
    std::vector<Section> out;
    for (const Section& section : splitSections(splitLines(original)))
    {
        const std::string codelink = valueOf(section, "codelink");
        out.push_back(section);
        if (codelink == "ipx")
        {
            ipx = setValue(out.back(), "text", "Local WiFi");
        }
        else if (codelink == "tcp")
        {
            Section mode;
            for (const std::string& line : section)
            {
                const std::string key = lower(line);
                if (key.rfind("help=", 0) != 0 && key.rfind("nextmenu=", 0) != 0)
                    mode.push_back(line);
            }
            tcp = setValue(mode, "codelink", "NET_MODE") && setValue(mode, "text", "Network Mode")
                && setValue(mode, "ypos", std::to_string(kModeRow));
            if (!tcp)
                return std::string();
            out.push_back(mode);
            out.push_back(connectText("NET_MODE_VALUE", "00000000000000000000", 0, 0, kYellow, kModeRow, kBesideRow));
            out.push_back({ "[image]", "x=" + std::to_string(kAddressRowX), "y=" + std::to_string(kAddressRowY),
                            "priority=6", "postonly=0", "mainonly=0", "EnableForDemo=1", "EnableForE3Demo=1", "",
                            "image=sbut", "fadelevel=95", "borderColor=0", "", "" });
            out.push_back(connectText("NET_ADDRESS_LABEL", "Your IP", kAddressRowX + kPlateText, kAddressRowY, kBlue, 0, 0));
            out.push_back(connectText("NET_ADDRESS_VALUE", "000.000.000.000", 0, 0, kYellow, kAddressRow, kBesideRow));
        }
    }
    if (!ipx || !tcp)
        return std::string();
    return joinLines(joinSections(out), endOfLine(original));
}

/* The CD's CONTROL1.MNU or PSCNTL1.MNU with the port's two buttons before Dead
 * Zone, each Dead Zone's section again: in row `row`, an empty one, and the
 * next, what stands from there to the next empty row moved down by one (front
 * end), or on its line, from the left edge Done stands at and in the middle
 * (pause menu, `row` -1: the list of keys reaches down to that line and, in
 * split screen, takes the taps on anything over it); empty when Dead Zone is
 * not where it should be. */
std::string addControlsButtons(const std::string& original, int row)
{
    struct Button { const char* codelink; const char* text; const char* x; const char* align; };
    constexpr Button kButtons[] = { { "CTRL1_TOUCH", "Touchscreen...", "64", "0" },
                                    { "CTRL1_GAMEPADS", "Gamepads...", "320", "2" } };
    constexpr int kCount = int(std::size(kButtons));
    bool made = false;
    std::vector<Section> sections = splitSections(splitLines(original)), out;
    // The front end's rows: the second button's freed.
    const auto rowOf = [](const Section& section) { return std::atoi(valueOf(section, "ypos").c_str()); };
    int empty = row + 1;
    while (row >= 0 && std::any_of(sections.begin(), sections.end(),
                                   [&](const Section& section) { return rowOf(section) == empty; }))
        ++empty;
    for (Section& section : sections)
        if (row >= 0 && rowOf(section) > row && rowOf(section) < empty
            && !setValue(section, "ypos", std::to_string(rowOf(section) + 1)))
            return std::string();
    for (const Section& section : sections)
    {
        if (!made && valueOf(section, "codelink") == "ctrl1_deadzone")
        {
            for (int i = 0; i < kCount; ++i)
            {
                Section button;
                for (const std::string& line : section)
                    if (lower(line).rfind("nextmenu=", 0) != 0)
                        button.push_back(line);
                made = setValue(button, "codelink", kButtons[i].codelink) && setValue(button, "text", kButtons[i].text);
                if (made && row >= 0)
                    made = setValue(button, "ypos", std::to_string(row + i));
                else if (made)
                    made = setValue(button, "x", kButtons[i].x) && setValue(button, "align", kButtons[i].align);
                if (!made)
                    return std::string();
                out.push_back(button);
            }
        }
        out.push_back(section);
    }
    if (!made)
        return std::string();
    return joinLines(joinSections(out), endOfLine(original));
}

/* The front end's CONTROL1.MNU without its Function Keys button, the items under
 * it a row up; empty when it is not laid out as expected. */
std::string withoutFunctionKeys(const std::string& original)
{
    if (original.empty())
        return original;
    const std::vector<Section> sections = splitSections(splitLines(original));
    int removed = -1;
    for (const Section& section : sections)
        if (valueOf(section, "nextmenu") == "funkeys")
        {
            const std::string row = valueOf(section, "ypos");
            if (removed >= 0 || row.empty() || std::atoi(row.c_str()) <= 0)
                return std::string();
            removed = std::atoi(row.c_str());
        }
    if (removed < 0)
        return std::string();
    std::vector<Section> out;
    for (const Section& section : sections)
    {
        if (valueOf(section, "nextmenu") == "funkeys")
            continue;
        out.push_back(section);
        const std::string row = valueOf(section, "ypos");
        const int at = row.empty() ? 0 : std::atoi(row.c_str());
        if (at > removed && !setValue(out.back(), "ypos", std::to_string(at - 1)))
            return std::string();
    }
    return joinLines(joinSections(out), endOfLine(original));
}

// Dead Zone stands in row 2 of the front end's table, row 1 is empty.
std::string fixControls(const std::string& original) { return addControlsButtons(withoutFunctionKeys(original), 1); }
std::string fixPauseControls(const std::string& original) { return addControlsButtons(original, -1); }

/* The CD's FORCE.MNU or PSFORCE.MNU with the Vibration button: Done's section,
 * restyled `style` (none: kept) and placed in row `row` (front end) or at
 * (x, y) aligned `align` (pause menu); empty when Done is not found. */
std::string addVibrationButton(const std::string& original, const char* style, int row, int x, int y, int align)
{
    /* The front end's plates under the sliders' names (image sbut), one for
     * each slider: put in its row, rows 1 to 6, at the row's x and y
     * (0x559c6c, 0x559c94), as ADVGRPH.MNU's are.  The CD's six stood where
     * the game's rows were not, one of them under the button's row and one
     * under none. */
    struct Plate { int x, y; };
    constexpr Plate kPlates[6] = { { 5, 173 }, { 2, 208 }, { 1, 243 }, { 4, 278 }, { 9, 313 }, { 16, 348 } };
    int plates = row < 0 ? 6 : 0;  // the pause menu has none
    bool made = false;
    std::vector<Section> out;
    for (const Section& section : splitSections(splitLines(original)))
    {
        out.push_back(section);
        if (plates < 6 && valueOf(section, "image") == "sbut")
        {
            if (!setValue(out.back(), "x", std::to_string(kPlates[plates].x))
                || !setValue(out.back(), "y", std::to_string(kPlates[plates].y)))
                return std::string();
            ++plates;
        }
        if (made || valueOf(section, "codelink") != "escape done")
            continue;
        Section button = section;
        made = setValue(button, "codelink", "FF_OUTPUT") && setValue(button, "text", kVibrationPlaceholder);
        if (made && style)
            made = setValue(button, "buttontype", style);
        if (made && row >= 0)
            made = setValue(button, "ypos", std::to_string(row));
        if (made && row < 0)
            made = setValue(button, "x", std::to_string(x)) && setValue(button, "y", std::to_string(y))
                && setValue(button, "align", std::to_string(align));
        if (!made)
            return std::string();
        out.push_back(button);
    }
    if (!made || plates != 6)
        return std::string();
    return joinLines(joinSections(out), endOfLine(original));
}

/* The CD's HARDKEYS.MNU without Alt+P -- its key, its plate (the one at the key's
 * height) and what it does -- and in its row, the fifth (row 4 of the front end's
 * table, where the keys' rows stand), a Function Keys button in the style of
 * Controllers' own; empty when it is not laid out as expected. */
/* The value of `key` in the section as the file spells it; empty without it. */
std::string spelledValueOf(const Section& section, const std::string& key)
{
    const std::string prefix = key + "=";
    for (const std::string& line : section)
        if (lower(line).rfind(prefix, 0) == 0)
            return line.substr(prefix.size());
    return std::string();
}

/* The keys' names of Predefined Keys or Function Keys made label buttons: each
 * plate and the name on it out, a button of the tab style with the name in the
 * row of the table (0x559c6c, 0x559c94) at the name's height -- rows 0 to 7,
 * F1 the ninth, as the screens' code places the keys' descriptions; empty when
 * a name is not in a row or the plates are not as many. */
std::string keyNamesAsButtons(const std::string& original)
{
    static const int kRowHeights[] = { 138, 173, 208, 243, 278, 313, 348, 383, 103 };
    std::vector<Section> out;
    std::vector<Section> names;
    int plates = 0;
    for (const Section& section : splitSections(splitLines(original)))
    {
        if (valueOf(section, "image") == "sbut")
        {
            ++plates;
            continue;
        }
        if (!section.empty() && lower(section[0]) == "[text]" && valueOf(section, "color") == "1"
            && valueOf(section, "codelink").empty())
        {
            const int y = std::atoi(valueOf(section, "y").c_str());
            int row = -1;
            for (int i = 0; i < int(std::size(kRowHeights)); ++i)
                if (kRowHeights[i] == y)
                    row = i;
            if (row < 0)
                return std::string();
            names.push_back({ "[button]", "x=0", "y=0", "priority=11", "codelink=label", "postonly=0",
                              "mainonly=0", "EnableForDemo=0", "EnableForE3Demo=0", "",
                              "text=" + spelledValueOf(section, "text"), "buttontype=tab", "value=0", "listpos=0",
                              "listoff=0", "listx=0", "listy=0", "ypos=" + std::to_string(row), "align=0", "",
                              "" });
            continue;
        }
        out.push_back(section);
    }
    if (names.empty() || int(names.size()) != plates)
        return std::string();
    out.insert(out.end(), names.begin(), names.end());
    return joinLines(joinSections(out), endOfLine(original));
}

std::string fixHardKeys(const std::string& original)
{
    const std::vector<Section> sections = splitSections(splitLines(original));
    std::string keyY;
    for (const Section& section : sections)
        if (valueOf(section, "text") == "kmenuhardkeysaltp001")
            keyY = valueOf(section, "y");
    if (keyY.empty())
        return std::string();
    int taken = 0;
    std::vector<Section> out;
    for (const Section& section : sections)
    {
        if (valueOf(section, "text") == "kmenuhardkeysaltp001" || valueOf(section, "codelink") == "funtxt_7"
            || (valueOf(section, "image") == "sbut" && valueOf(section, "y") == keyY))
        {
            ++taken;
            continue;
        }
        out.push_back(section);
    }
    if (taken != 3)
        return std::string();
    // CONTROL1.MNU's Function Keys button, without its codelink, which nothing reads.
    out.push_back({ "[button]", "x=0", "y=0", "priority=11", "postonly=0", "mainonly=0", "EnableForDemo=0",
                    "EnableForE3Demo=0", "", "text=kMenuCONTROL1Function001", "nextmenu=funkeys", "buttontype=tab",
                    "value=0", "listpos=0", "listoff=0", "listx=0", "listy=0", "ypos=4", "align=0", "", "" });
    return keyNamesAsButtons(joinLines(joinSections(out), endOfLine(original)));
}

std::string fixFunctionKeys(const std::string& original) { return keyNamesAsButtons(original); }

// First of the list: row 0 of the front end's table, the sliders under it (native_frontend_options.cpp); the
// pause menu's names stand at x 64, the sliders from y 115.
std::string fixForce(const std::string& original) { return addVibrationButton(original, "tab", 0, 0, 0, 0); }
std::string fixPauseForce(const std::string& original) { return addVibrationButton(original, nullptr, -1, 64, 80, 0); }

std::string cacheDirectory()
{
#ifdef __ANDROID__
    const char* cache = SDL_GetAndroidCachePath();
    return cache ? std::string(cache) + "/" : std::string();
#else
    char* pref = SDL_GetPrefPath("nfs3hp", "port");
    std::string path = pref ? pref : "";
    SDL_free(pref);
    return path;
#endif
}

/* The port's version of the menu file at `path`, made once a run by `fix` from
 * the file the game would have read and kept as `name` in the cache; empty
 * when there is none, and the game reads its own. */
struct MadeMenu
{
    std::string made;
    bool tried = false;
};

std::string portMenu(const std::string& path, const char* name, std::string (*fix)(const std::string&),
                     MadeMenu& state)
{
    if (state.tried)
        return state.made;
    state.tried = true;
    std::string original;
    if (!readWhole(path, original))
        return state.made;
    const std::string fixed = fix(original);
    const std::string directory = cacheDirectory();
    if (fixed.empty() || directory.empty())
        return state.made;
    const std::string copy = directory + lower(name);
    if (!SDL_SaveFile(copy.c_str(), fixed.data(), fixed.size()))
    {
        SDL_Log("[FE] %s: cannot write %s: %s", name, copy.c_str(), SDL_GetError());
        return state.made;
    }
    SDL_Log("[FE] %s: the port's version, %s", name, copy.c_str());
    state.made = copy;
    return state.made;
}

std::string menuData(const std::string& path)
{
    static MadeMenu split, setup, graphics, advanced, pause, connect, controls, pauseControls, force, pauseForce,
        hardKeys, functionKeys;
    if (endsWith(path, "/fedata/menus/mainsplt.mnu"))
        return portMenu(path, "MAINSPLT.MNU", fixSplitMenu, split);
    if (endsWith(path, "/fedata/menus/setup.mnu"))
        return portMenu(path, "SETUP.MNU", fixSetupMenu, setup);
    if (endsWith(path, "/fedata/menus/graphics.mnu"))
        return portMenu(path, "GRAPHICS.MNU", fixGraphics, graphics);
    if (endsWith(path, "/fedata/menus/advgrph.mnu"))
        return portMenu(path, "ADVGRPH.MNU", fixAdvancedGraphics, advanced);
    if (endsWith(path, "/fedata/menus/psgraph.mnu"))
        return portMenu(path, "PSGRAPH.MNU", fixPauseGraphics, pause);
    if (endsWith(path, "/fedata/menus/connect.mnu"))
        return portMenu(path, "CONNECT.MNU", fixConnectMenu, connect);
    if (endsWith(path, "/fedata/menus/control1.mnu"))
        return portMenu(path, "CONTROL1.MNU", fixControls, controls);
    if (endsWith(path, "/fedata/menus/hardkeys.mnu"))
        return portMenu(path, "HARDKEYS.MNU", fixHardKeys, hardKeys);
    if (endsWith(path, "/fedata/menus/funkeys.mnu"))
        return portMenu(path, "FUNKEYS.MNU", fixFunctionKeys, functionKeys);
    if (endsWith(path, "/fedata/menus/pscntl1.mnu"))
        return portMenu(path, "PSCNTL1.MNU", fixPauseControls, pauseControls);
    if (endsWith(path, "/fedata/menus/force.mnu"))
        return portMenu(path, "FORCE.MNU", fixForce, force);
    if (endsWith(path, "/fedata/menus/psforce.mnu"))
        return portMenu(path, "PSFORCE.MNU", fixPauseForce, pauseForce);
    return std::string();
}

}

void installMenuData()
{
    nfs::File::setReadSubstitute(menuData);
}

}
