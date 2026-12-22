# NFS III: Hot Pursuit — Android: technical details

An Android port of **Need for Speed III: Hot Pursuit**. The original 1998 Win32
x86 game is C++ that runs on the phone's own processor, with no x86 emulated:
it began as a static recompilation and was rewritten from there until every
function is the port's own (see How the port is made). What it asked of Windows
-- files, threads, a window, DirectDraw, DirectSound, DirectInput, the network
-- the port answers itself on top of SDL3 and OpenGL ES; the game's Voodoo2
driver is the port's own C++ and draws with OpenGL ES.

Based on [motor-dev/nfs-recompiled](https://github.com/motor-dev/nfs-recompiled),
the recompilation this port started from, which targets desktop. This project adds the
Android target: a launcher, touch controls, gamepad handling, widescreen races,
and a number of fixes in the graphics layer that only showed up once the game
ran on a phone.

## Game data you supply

The executables are in the repository, as upstream, so a clone builds and runs
as-is. The game content is not: bring `FEDATA` and `GAMEDATA` from a retail disc
of the 1998 release — the Europe "Sold Out Software" disc is known to match, and
a CD image works. Copy both folders somewhere writable and clear the read-only
attribute, or the game cannot write its settings and saves. That folder is what
you import in the launcher.

Nothing else is needed. The original read its data paths from `install.win`,
which its installer wrote, and refused to start without the disc in the drive.
The port gives the paths itself (`installPathsSet`, the game's 0x4a6e10: the
40-line table at 0x7a2634, the language the first of the six whose
`gamedata/audio/speech/` folder the data has) and looks for no disc.

## Playing on a phone

The game's data is imported once, from a folder holding `FEDATA` and
`GAMEDATA`, a ZIP of them, or an image of the disc: an `.iso`, or the `.bin`
(`.img`) of a BIN/CUE pair, read in place (`DiscImage.java`: ISO 9660 in
2048-byte sectors or whole 2352-byte MODE1/MODE2 ones; the CUE sheet is not
needed).

Android 8.0 or newer on an ARM device with OpenGL ES 3.0: one APK holds
arm64-v8a and armeabi-v7a, and the installer takes the device's first, so 64-bit
Android always runs arm64-v8a. Testing happens on Android 13, and
Android 10 was confirmed by a tester; 8 and 9 install but have not been played
on yet.

1. Put the game data folder on the device, e.g. `/sdcard/nfs3-og`.
2. Launch the app, import that folder, make it the active data set.
3. Play.

An import leaves the game ready for a phone: the gamepad control set (see
Controls), View Distance at Full, races at Screen Size Auto and Render Scale
1.00 (the screen's own shape and resolution) and a HUD arranged for a
phone — the standings and the maps in the corners rather than under your thumbs
— are written into its `config.dat` once, as the last step. Data straight off
the disc has no `config.dat` yet — the game makes it the first time it runs —
and gets the same at that first start. From then on the file is the player's,
and the game's own Heads Up Display screen rearranges it.

**Data → Saves** exports the active data set's progress to a ZIP and imports
one (`SaveGameManager.java`): `fedata/save` (tournaments, knockouts, ghosts and
replays), the last ghost and replay in the data's root (`ghost.gst`,
`replay.rp3`), the records (`fedata/stats/records.dat`) and both players' car
tuning (`fedata/stats/carspecs/player1.spc`, `player2.spc`), with `config.dat` on
request. An import backs up what it replaces in `.save-backups/<time>` and waits
for the game to be closed, since the game writes those files back from memory.

A race also starts sooner than the original's: the game used to copy the whole
of the track it was about to play, 7 to 14 MB, into a file of its own and play
from the copy. That was for a 1998 CD drive; here the track is played where it
lies.

The launcher holds what the game cannot ask for itself: **Controls → Touch** (the
on-screen controls, their layout editor, the key each one sends),
**Controls → Gamepads** (which pad is which player, Analog or Digital for each,
the key each button sends), **Controls → Force Feedback** (where the game's
effects are felt: off, the phone or the gamepad), **Display** (orientation, frame
rate) and **Advanced** (below).

The game's two Controllers screens have a **Touchscreen** button above Dead
Zone that opens the launcher's Touch screen over the game; Back returns to it
with the new layout in place. Turning the touch controls off is refused there
while the game runs. The front end's Controllers screen has no Function Keys
button any more: the function keys open from a button under Keypad Minus on
Predefined Keys, where the game's Alt+P (a screen capture) is gone, along with
the capture itself. The key names on both key screens slide in and out with the
screen as Controllers' buttons do, still see-through and never selected (buttons
with the codelink `label`, `menu_data.cpp`). Long lists in the launcher show a scroll bar for a few
seconds when they open and while they move.

The orientation is the launcher's as well as the game's: **Auto-rotate** is
`USER_LANDSCAPE`, both landscape directions as long as the system's rotation
lock lets apps turn, and the two fixed choices pin one direction each
(`GamePreferences.screenOrientation`). A DeX window takes the shape the player
gives it. Leaving the game, `NFS3Activity` asks for the launcher first and
finishes only once the launcher covers it (`finishBehindLauncher`, `onStop`; 10
seconds at most): Android may have ended the launcher's process during a race,
and while it started again no window asked for landscape and the screen turned
to portrait and back.

The frame rate is one of two modes (`NFS_FPS_CAP`, `src/nfs3hp/port_frames.h`).
**Normal** is the game as it was: the race runs in ticks of 1/64 s, the cars'
physics on every second one, and draws a frame after the ticks each pass of its
loop runs, held to 64 a second by the clock. **Unlimited** draws a frame for
every refresh of the display: the race's ticks stay exactly as they are, and a
frame drawn between two of them shows the cars and the cameras between the last
two ticks' places, put into the game's records for the drawing only and taken
out again at once, so physics, replays and network races are the same in both
modes. The picture runs a tick (1/64 s) behind the race for it. On Android 11 and
later the game asks the display for 64 Hz in Normal and for its fastest refresh
in Unlimited. A frame rate saved by an older version (30, 60) reads as Normal.

While the game runs, a foreground service in its process (`GameKeepAlive`,
notification "Game running") tells Android the process is in use, so a race
left in the background is not ended to free memory: the game cannot save a race
and pick it up again.

The launcher updates itself from this repository's releases (`AppUpdater.java`).
Once a day at its start -- **Advanced → Updates** turns that off and has a
check now -- it asks GitHub's API for the latest release, with the last answer's
ETag. A release is newer when its tag, `vX.YY`, is a larger number than the
installed version; then a line under **Play** offers it: its notes, Download,
Skip. The APK is downloaded into the app's cache and checked before Android's
installer gets it: this package, signed by the same key, a larger version code,
the size GitHub gave. Android asks the player once to allow the launcher to install
apps, and the player confirms the install; the data and the saves stay where they
are. The download is deleted at the launcher's next start. So a release is a tag
`vX.YY`, not a pre-release, with one `.apk` among its files and a version code
larger than the last.

There is one build, the release. **Advanced** on the main menu says whether it
behaves as a debug build: with debug mode off nothing is written to the log -- the Java
side through `AppLog`/`SDLLog`, the native side through `NFS_LOG=0` (log
priority critical, and SDL's direct Android logging held back by
`android/app/jni/sdl_quiet.h`) -- and the game starts as a player has it. With it
on, the log is open and the screen's switches (`DebugOptions`) set the
diagnostic variables below when the game next starts. Each switch keeps its
launch-extra name, and a launch extra wins over the screen for that start:
`adb shell am start -n dev.nfs3hp.port/.SplashActivity --ez debug true --ez trace_ticks true`.

**Live functions log** (`live_counter`, under Traces) records
which of the game's functions run. With it on (and debug mode) the game starts
a timer, `ITIMER_PROF`, that every 4 ms of CPU time interrupts the running
thread; the handler walks its frame-pointer chain and counts the addresses in
`libmain.so` (`src/nfs3hp/func_log.cpp`): the function the time is spent in, and
every function with a call in progress. Nothing is added to the game's code and
with the switch off none of it exists. A thread appends what changed to
`functions.bin` in the game's `logs` folder
(`/sdcard/Android/data/dev.nfs3hp.port/files/logs/`) every two seconds, and
the log's `[FUNCS]` lines say how it goes. It is a sample: a function that runs a few
times in a session may not be in it. Play a session -- menus, a race, its replay
-- leave the game, then:

```bash
adb pull /sdcard/Android/data/dev.nfs3hp.port/files/logs/functions.bin
python tools/profile_report.py functions.bin [libmain.so] [report.md]
```

The report sorts the functions into `native_*.cpp` and the typed port
(`port_*.cpp`) by the source files in the library's debug info,
and says how many of each were seen, how the time divides, and what runs in
each 20 seconds. The log also notes the x87's precision: every control word the
game sets reaches `FloatEnv::s_controlHook` (`include/game_float.h`, null otherwise), each
thread's last one is kept, and each sample carries the precision control its
thread was under, so the report divides the time between 24, 53 and 64 bits and
counts the words set.

The report needs the unstripped `libmain.so` of the build the APK was
made from (`android/app/build/intermediates/cxx/*/*/obj/arm64-v8a/`); the build
id in `functions.bin` is checked against it.

**Comparing builds by a replay.** A replay is the race driven again from its
recorded inputs, the opponents and the physics included, so the same replay on two
builds must drive the same cars. `replay_trace` (under Traces,
`src/nfs3hp/replay_trace.cpp`) writes every car at every physics step to
`logs/trace-race.bin` or `logs/trace-replay.bin`; a replay's first pass only, since
it goes round again at its end. A network race is written at the same moments on
every machine, on a PC by `tools/modern_trace.py`. `tools/replay_run.py` plays one on the phone with
nothing touched (launch extra `auto_replay`: no movies, from the first menu straight
into `replay.rp3`) and fetches the trace; `tools/replay_compare.py` says whether two
traces match, or the first step, car and field that differ:

```bash
python tools/replay_run.py new.bin --replay diagnostics/replay-golden/test2.rp3 --compare diagnostics/replay-golden/traces/test2-a.bin
```

It stops at the first step that differs, and `--seconds n` after that many seconds
of the race alike, for a quick look. The unlocked screen has to stay on. Two runs of
one build match to the bit. The physics
is chaotic, so a tolerance means little over a whole race: at 53 bits instead of 24
the first bit differs at the start, the cars are half a metre apart after 22 seconds
and up to 1.7 km apart after 219. A replay recorded under other arithmetic plays
differently for the same reason.

**The data map**, for moving the game's data out of the arena into C++ objects.
`tools/arena_map.py static` groups every address of the data the sources name into
variables (a `kName = 0x...` starts one) with the files that name each; `stores` lists
the code that writes a data address into the data (a pointer made at run time);
`tools/image_pointers.py` reads nfs3.exe's relocations, after checking its data
against the port's image, and says which variable of the initialised data points at
which. What the heaps hold needs the phone: `arena_map` (Advanced, Traces) notes every
block the allocators hand out -- the arena's own, the C heap's, THRASH's, EA's
classes' -- with who asked for it, and at 10, 100 and 200 seconds of a race writes
the arena in use to `logs/arena-<clock>.bin`
(`src/nfs3hp/arena_map.cpp`). Then

```bash
python tools/arena_map.py runtime arena-640.bin arena-6400.bin arena-12800.bin --lib libmain.so [--target 6fbb40:6fdc30]
```

says which record points at which, and with `--target` which words hold an
address in that range (the settings block's holders). A build configured with
`-DNFS_MEMORY_CHECK=ON` logs, once for each place, every access to the
settings block by address rather than through `gameSettings()` or `placeOf()`
(`[SETTINGS]` lines, with the place in `libmain.so` to give to llvm-symbolizer),
and writes where the block was and in the pool of floating constants (`[CONSTANTS]`).
`tools/data_leaves.py` finds the leaves: variables nothing points at, whose every use
reads or writes them in place, never hands their address on. Its first use moved the
doubles and floats of nfs3.exe's constant pool (0x536000 to 0x552000) that the code
reads into `constexpr` values (`src/nfs3hp/image_constants.h`), each with the address it
came from: `constexpr double kChaseReach = 300.0;  // [0x5361c4]`.

**Logs** (Data -> Logs, in English in every language like Advanced) gathers what
the diagnostics have written (`LogBundle.java`): the files in the game's `logs`
folder -- `functions.bin` and what other traces put there -- plus `cars.bin` and
`ai.bin` beside it, the app's own lines of the system log (`logcat -d`, which
Android lets an app read for itself; there are lines only in debug mode), and
`device.txt` (the build, the phone, the debug switches). *Export to a file* asks for a
place with the system's file picker; *Share* opens the share menu with the zip
attached; *Send to the developer* opens a letter to the address in
`developer_email` (`res/values/strings.xml`; the button is gone if it is empty)
with the zip attached. The zip for Share and Send is made in the cache and
reached through `FileProvider` (`res/xml/log_paths.xml`). *Clear logs* deletes
the files and runs `logcat -c`, which the system may refuse; it will not run
while the game is, since the game has the files open.

Debug mode also keeps its log in that folder, since some phones (Xiaomi's
HyperOS among them) keep an app's own lines out of the system log: a report
from one came back with no line of the game in it, nor of its death.
- `game.log`: every line the game and SDL write, with the time and the thread,
  each written out at once (`src/nfs3hp/port_log_file.cpp`). It is begun anew
  at every start; the last run's stays as `game-previous.log`.
- `game-java.log` and `launcher.log`: the Java side's lines (`AppLog.java`),
  the game's process and the launcher's. The game's file is begun anew the
  same way; the launcher's is begun anew past 4 MB.
- `crash.txt`: a record for each death, added and never begun anew.
  - A signal (SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP, SIGSYS): the
    version, libmain.so's build id, the thread, the fault address, pc and lr,
    and two backtraces, by the frame pointers (each word read through
    `process_vm_readv`, so a broken chain cannot fault again) and by the
    unwinder. Every address is given as library + offset; the offsets in
    libmain.so are turned into functions and lines with the unstripped library
    of the same build, the one whose build id matches
    (`android/app/build/intermediates/merged_native_libs/release/`, which the
    next build replaces). The handler puts the previous one back first, then
    lets the signal through to it, so the system's tombstone is written as
    before.
  - A C++ exception nothing caught (`std::terminate`): its type and text.
  - A Java exception nothing caught: in the Java log of that process, with its
    stack.

The menus carry one button of the port's, the keyboard in the top-right corner:
a finger works them as a pointer, and the system's own back is the game's
Escape. The button is there for typing the game takes with no box on the
screen -- the main menu's cheat codes and a network game's chat from the menu
over a race -- and it follows the touch size and opacity settings. When the game asks for
a name, a tap on the line being typed in brings up the phone's keyboard and a
tap beside it puts it away; a box opened from a pad brings the keyboard up at
once, and with a real keyboard connected it never comes up. An address gets the
keyboard's digits with a dot. A tap on the
player's name beside its tab opens the same box. A pad's buttons follow the same
two worlds — the racing set while a race is driven, confirm and back everywhere
else.

The first screen's **NFS Web Site** button opens **Options** instead, the way
the race screen's Options button does, so the options are a tap away from the
start. The game reads the port's version of `MENUS/SETUP.MNU` in place of the
imported one (`src/nfs3hp/menu_data.cpp`, as for `MAINSPLT.MNU`): that button
takes the race screen's text and `nextmenu=options`, and loses its codelink, by
which the screen's code (`0x452f80`) would otherwise make it open the web
site again. The imported data is left as it is.

### Controls

The game always sees two joysticks, `NFS Gamepad 1` and
`NFS Gamepad 2`, each with two axes: X steers, Y carries both pedals — the right
trigger pulls it up to accelerate, the left one down to brake. Gamepad 1 is
where the touch controls steer and accelerate too. Every other button arrives as
a keyboard key, chosen per button under Controls → Gamepads → Buttons: player
1's from the first pad, player 2's from the second.

*Gamepad ON* writes a matching control set into the game's
`fedata/config/config.dat`, backing the file up first, and the description of
both devices with it — the game regenerates every binding whenever the saved
device list differs from what it finds. *Default in game* writes the game's own
keyboard defaults instead. Those put split screen's second player on keys the
first pad's buttons send, so while a split-screen race runs on them the pads
send nothing but Escape.

Each pad is set to *Analog* or *Digital* under Controls → Gamepads. Analog is the
above: the stick steers, the triggers work the pedals' axis. Digital drives a
race as a keyboard does, and only a race — the menus are the same either way:
the D-pad steers left and right, D-pad up and the right trigger accelerate,
D-pad down and the left trigger brake (a trigger counts as held from a third of
its travel), and the stick does not steer. Each of those sends the player's own
key, and the control set binds it: player one's are the keys the touch
controls send, so a digital first pad is written as the set the on-screen
controls drive with when there is no pad; player two's are End, Page Down, Home
and Page Up — the keypad's 1, 3, 7 and 9 to the game, which hands those out in
its own split-screen defaults — bound for split screen's second player while
Gamepad 2 is digital. The game sees keys steering and steers them its own way,
easing to full lock and back, in a single race, split screen, a network race
and a replay alike. The launcher rewrites the set as the game starts whenever a
pad's setting changed, and also when the game has remade the sets itself (a
changed device list, Reset To Defaults): over two pads its own remake puts the
second pad's axes under player one's keys, the ones the touch controls send, so
the touch buttons would work player two's camera
(`ControlProfile.remadeByGame`). The two players never share a key: the second pad never
sends one of the first player's, so its D-pad's arrows, which steer player one
whenever player one drives on keys, stay quiet in a race.

On screen, the game decides which controls are up. In a race: two steering
buttons, the pedals and the rest, and the steering buttons turn the wheel the
way the game's keyboard steering does, easing to full lock and back, while a
pad's stick stays analog. The port switches the player's steering flag between
the two in the middle of a race (`steeringTick`, `src/nfs3hp/nfs3hp_main.cpp`),
which the game kept from the start, so a replay records it beside each tick's
controls -- bit 0 of the buttons' byte, which no action is bound to -- and plays
it back tick by tick (`replayCarTask`, `src/nfs3hp/native_frontend_raceloop.cpp`):
a race steered by touch and then by a pad replays as it was driven. A replay
recorded before 0.83 has nothing there and plays analog. In the menus a finger is the game's own pointer: a tap
clicks where it lands, resting still for a quarter of a second presses and
drags, and a swipe clicks nothing; no controls stay on screen. The layout
editor shows the controls exactly where the game puts them. **Notch safe zone**
(Controls → Touch, on by default) keeps the buttons clear of the camera cutout;
off, they can go right up to the edge of the screen.

The phone's back button or gesture is Escape, in the menus and in a race; with
the on-screen keyboard open it closes the keyboard. A real mouse moves the
game's cursor to its own pointer and clicks with its buttons, races included.

### Vibration

The game's own force-feedback effects are implemented
(`src/lib/forcefeedback.cpp`) and translated to rumble. Only
the first force-feedback device gets them — Gamepad 1 or the phone. Where they
are felt is one choice under Controls → Force
Feedback: *Off*, *Phone* or *Gamepad*, never the phone and a pad at once. A pad
is driven natively through SDL (`src/lib/sdl-backend/gamepad.cpp`), on its two
motors, as the PS3/Vita port of the Modern Patch mixes them: the game's constant
and ramp effects and its slow periodic ones on the large motor, the fast ones
(period under 60 ms) on the small one. The game's engine effect stays off the
pad: its strength hardly changes all race and only its rate follows the revs,
which a rumble motor cannot play, so on a pad it was a steady hum from start to
finish. The phone plays jolts, the engine by its
revs, and how hard the car corners (`GameHaptics`, Java). How strong a pad
plays is set in the game's own Force Feedback menu.

The game's two Force Feedback screens, in the front end and in a race's pause
menu, have the same choice as their first item: a **Vibration** button that
steps through Off, Phone and Gamepad and writes the launcher's preference, so
both always show the same value (`src/nfs3hp/port_controls_menu.cpp`; the
button is added to `FORCE.MNU` and `PSFORCE.MNU` by `menu_data.cpp`). The
sliders follow it in one column, with none of the original's empty rows.

A pad also vibrates from the race itself (`src/nfs3hp/port_rumble.cpp`), the
way the PS3/Vita port of the Modern Patch
([Buyukcaglar/NFS3](https://github.com/Buyukcaglar/NFS3), MIT) does it. The
player's car is read on every tick of the race: a change of speed no brake can
make (walls, cars, hard landings, above 30 m/s²) and an up-and-down jolt of the
body (kerbs, rough ground) play as a hit that fades, on the large motor; a
slide — the car going sideways to where its nose points, at speed — plays on the
small motor, steady while it lasts, stronger the more sideways the car goes.
Each motor plays the stronger of the race's effect and the game's. This catches
the hits the game sends no effect for, and in split screen Gamepad 2 gets it
for player two's car, which the game gives no force feedback at all. The hit
follows the game's jolts slider, the slide its road slider, both its pad
strength; nothing plays in the pause menu or a replay, and the phone keeps its
own effects. The choice takes over from the two switches
0.76 had, one under Controls → Touch and one under Controls → Gamepads: the pad
if its switch was on, otherwise the phone if its switch was. Nothing vibrates on
a button press.

### Widescreen races

Options → Graphics → Screen Size offers shapes rather than sizes: Auto (the
screen's own shape, whatever it is -- 16:9, 20:9, a tablet's 16:10, a foldable
open or shut), 1:1, 5:4, 4:3, 3:2, 16:10, 16:9, 18:9, 19.5:9, 20:9 and 21:9. Render Scale
under it draws the race at 1.00, 0.75 or 0.50 of the screen's own resolution.
The race's size is the largest rectangle of the shape the screen holds, times
the scale, never narrower than 1:1; a shape other than the screen's stands
between black bars. There is no 1080 cap any more: at 1.00 a race is drawn at
the screen's full resolution. The size is worked out again as each race opens
its mode, so a foldable opened or shut between races gets its new shape at the
next one (during a race the picture keeps its shape between bars). Each shape
is one of the Voodoo2 driver's mode-table entries its card never opened, under
a resolution id of the port's own, and only these are listed; the settings
keep a mark of the shape and the scale in place of a width
(`src/nfs3hp/screen_shapes.h`). A fresh import starts at Auto, 1.00; a fixed
size saved by an older version comes back as 4:3, or as 16:9 if it was wider
than 1024. Render Scale is a list of the port's own, added after the game's
lists, in the front-end Graphics screen only (the pause menu has no Screen
Size). On a closed list (cascade), a finger on the value right of the arrow
counts as being on the arrow, because the arrows of the rows stand on a curve
and the row above was often nearer. A race then
opens the view sideways instead of stretching it: the vertical angle stays what
the game draws and the horizontal one widens with the screen, in every view —
chase and in-car, the mirror, both halves of split screen. On a shape narrower
than 4:3 (1:1, 5:4, a foldable's inner screen) it is the other way about: the
sides show what 4:3 shows and the vertical angle opens, more sky and road
(Vert+), the replay's zoom cameras included. The menus stay 4:3;
only the race switches mode, and its loading screen is shown at 4:3 in the
middle, between black bars (above and below on a narrow screen). The pause
screens' text, sized by the width there, is lowered to its row and set in the
middle of its button.

The HUD keeps the proportions it was drawn with: frames, text and the points on
the map are sized as on the 4:3 screen that fits, and the gauges drawn as
pictures keep their shape (on a narrow screen they are made lower instead of
narrower). The layout saved in `config.dat` is never touched, so
a 4:3 mode looks exactly as it did. The HUD editor frames each element by what
it draws, so a line of text can stand next to a gauge or at the edge of the
screen. The in-car cabin fills the width at its own proportions, centred, with a
little of the roof and the dashboard's lower edge cut off; on a screen narrower
than 4:3 it fills the height and a little of either side is cut off.

View Distance at Full draws the whole track out to the far distance in every
mode, split screen and night included, as the Modern Patch does; the other
settings keep the original distances.

Alpha intensity in Advanced Graphics works here as well. The original applies it
only on its Direct3D driver, so on this one the slider used to move and change
nothing.

Gamma, brightness and contrast are sliders on the game's own Advanced Graphics
screen. The port hands the game its own versions of two menu files
(`src/nfs3hp/menu_data.cpp`): Advanced Graphics with the three sliders, of Alpha
Intensity's kind, and both it and Graphics in the pause menu without Perspective,
which picked a rasteriser this port does not have; the pause menu's Alpha
Intensity stands in its row. `src/nfs3hp/port_display.cpp` runs after Advanced
Graphics' handlers, which stay as the checks hold them: the picture follows a
slider at once, as all three act on the finished frame, Cancel puts it back, and
anything else writes the values to the launcher's preferences, which hand them to
the game as it starts and carry them in its settings file. The three names are in
English in every language.

### Full colour

The picture is drawn with eight bits a channel, races and menus alike, with no
dithering. Textures that are 32-bit on the disc stay 32-bit: most of the cars'
paint, the HUD, smoke, lights and sky, and the menus' track pictures, car
comparison and logos. The original let only its Direct3D drivers take them and
shrank them to 16 bits for a Voodoo2; here the Voodoo2 driver takes them too
(`port_thrash.cpp`), so Screen Size reads "x 32". Art that is 16-bit
on the disc — the track surfaces and most of the menu backgrounds — stays as it
is.

### Projected headlights

With projected headlights the game draws the lit road a second time over
itself, and that pass hands the driver texture coordinates up to thirty
repeats of the road texture away from the origin. On Mali GPUs that was enough
to lose the fraction of a texel per pixel, and the lit area broke into moving
blocks — the same artefact the Modern Patch shows under dgVoodoo. A triangle
whose wrapped coordinates lie that far out is moved back by a whole number of
repeats before it is drawn (worked out in double, so nothing it samples
changes), and the lit road draws clean.

The headlights' light pool, a car's shadow and the glow of its lights in the
rain are laid on the road with a less-or-equal depth test. The Voodoo kept 16
bits of depth, and a decal came out equal to the road under it; the finer depth
a phone's GPU keeps differs in the last bits from pixel to pixel, and the decals
flickered against the road and each other. The projected headlights' pool is
the road's own triangles drawn again with the light added, but cut and clipped
differently, so its depth differs from the road's in the last bits. The depth
buffer has 24 bits (a Mali gives 24 even when asked for 16), and every added
pass (blended with the destination kept whole) is drawn one Voodoo depth step,
1/65536 of the range, nearer: the vertex shader moves it, which is the
allowance the Voodoo's 16 bits gave. Earlier builds rounded depth to 16-bit
steps in the fragment shader instead; a shader that writes depth costs a tiled
GPU (Mali, Adreno, PowerVR) its early depth test, so every hidden pixel was
shaded, and on an Adreno 5xx it broke the depth test outright (the wheels
showed through the body). The tail lights' reflection on a wet road (texture
record `0x8b486c`) and the projected headlights' pool (`0x8b4814`) write no
depth at all (`render::RoadLightDepth`, in both polygon drawer sets: the
reflection's quads in `collide::quadsByZ` and `vertices::quadListOf`, the
pool's triangles in `collide::trianglesByZ` and `vertices::triangleListOf`):
two cars' lights overlap at the same depth, and with the step each could win
the test in turn, which made the overlap and the pools' edges tremble.

### Rear-view mirror

In a single race the mirror is drawn as the main view is: the same draw
distance, the near track model, cars at full size, the sky with its clouds and
lightning, the cars' lights and the headlights' light. The original cut all of
that down for the mirror (a reach of 100 against 500, the far track model, cars
at 0.6 of their size, a flat sky). There is no menu option (`nfs3hp_main.cpp`,
`mirrorFollowsMain`, `mirrorAsMain`).

### Ferrari and Mercedes

The game marks every car whose maker is Ferrari or Mercedes (flag 0x20 of its
record, from the `.FEC`'s maker text) and keeps them out of Hot Pursuit -- out
of the player's cars and, with the player in a police car, out of the
opponents' -- and shows no sparkle or puff of smoke round them as they are put
back on the road. The port lifts both: they race in Hot Pursuit, and the
sparkle shows for every car (`native_load_cardb.cpp`'s `selectable`,
`port_loop.cpp`'s race settings, `native_racestart.cpp`'s `respawnEffectsOf`).
They have no police radio lines of their own (`IPSPCH*.VIV`), so the radio
describes them with the general ones, as it does the El Niño.

### Network races

The game's Connection screen offers IPX and TCP/IP; RaceNet, Modem and Serial
are hidden, as nothing carries them any more.

- **IPX** finds races on the local network, phone with phone. It is carried on
  UDP: an IPX socket is the UDP port of the same number (the game's 0x452 is
  UDP 1106), a node is the phone's IPv4 address, and a broadcast goes to every
  network's broadcast address. Only the port speaks it; a PC would need an IPX
  wrapper.
- **TCP/IP** connects to an address: phone with phone, or phone with a PC
  running the Modern Patch (tested both ways with 1.6.1). The connection screen
  shows the phone's address and has the Network Mode: Modern Patch, its port 9803
  and its races at 64 bits (see below), or Original, port 1030 and 24 bits
  (`NFS_NET_PORT`).

The game's own connection screen calls IPX "Local WiFi", and has the Network
Mode and the phone's address under its buttons: the port's version of
`MENUS/CONNECT.MNU` (`src/nfs3hp/menu_data.cpp`) and `src/nfs3hp/port_connect.cpp`.

A race is lockstep: every machine simulates every car from the players'
inputs, so the port works the x87 as a PC does in a race (every player needs
the same precision, see below), and the game's
version is checked when a machine joins. The port reports nfs3.exe's own,
"27, 2.0" — the version resource the phone has no copy of, and the string the
Modern Patch keeps in its data. The network the game's code calls is the port's
`src/nfs3hp/os_net.cpp` (TCP, and IPX carried on UDP) over the phone's sockets
(`src/lib/socket.cpp`); `NFS_NET_TRACE=1` writes a
join into the log in debug mode (switch `net_trace`).

A car one machine does not have is sent to it before the race: its `carp.txt`
comes over the network and is put, with a placeholder model
(`fedata/plac/car.viv`), into the first free folder `P000`, `P001`... of
`gamedata/carmodel`. The game removes these folders when it starts, when it
comes back to its menus and when it quits.

A player who joined and tapped RACE is ready, and the game then closes every
button but RACE. The port leaves Back open on the screens entered from the
lobby, so a ready player can return to the list of players
(`readyMayGoBack`, `src/nfs3hp/port_loop.cpp`). The mark goes as the next
screen opens, as it always did, so RACE is tapped again there.

### The x87's precision

A PC of 1998 raced in single precision: before every race the game takes the
x87's precision control down to 24 bits (fldcw at 0x4a3e8d and 0x4a3ed3), and
every sum, product and quotient of the physics and of the opponents' driving
keeps a float's significand. The single precision starts as the game leaves its
menus, so a race's loading and its replay run in it too. The Modern Patch drops
that fldcw and races at 64 bits. The port's arithmetic is the original race's, all
the time but in a TCP/IP race of the Modern Patch's Network Mode: 24 bits in the race as on a PC, and in the menus too, where the original
had 64; a replay comes out the same to the bit whichever the menus and the
tables built at the start are in. Every machine of a network race needs the same.

Single precision rounds sums, products, quotients and roots only: sin, cos and
atan2 (fsin, fcos, fpatan) keep their full width, as on the x87, until the next
operation or a float store rounds them. So a value between operations is a double,
holding a float's 24 bits with the x87's wider exponent; the operations are `fp::`
in `include/game_float.h`, which work out the exact result's side of a tie, and come out
as the x87's to the bit. There is no x87 under them, only its control word: the
thread's `FloatEnv` (`include/game_float.h`), which starts at single precision and which
the game's runtime sets and reads as it did the x87's (`_control87`). Where the
code itself loads a control word around its work, its arithmetic goes by it: 64
bits to turn numbers into text and back in the runtime, and chopping for an
integer. The HUD and view rewrites (`port_view`, `port_hud`) compute in doubles,
which only what is drawn sees.

**The Modern Patch's 64 bits.** A TCP/IP race in the Modern Patch's Network Mode, its
loading included, is worked out as the Patch (1.6.0 or newer) works it out; versions
before 1.6.0 race at 24 bits. `RacePrecision` in `native_frontend_gamesession.cpp`
turns it on. The race's files take their floats as `nfs::Extended`
(`include/game_extended.h`, by `src/nfs3hp/race_float.h`): a double and a bound on how
far it may be from the x87's register. Where the bound cannot change the float
stored, the double is stored; else the steps behind the value, kept on a tape, are
worked out again in 64-bit integers. Sine, cosine and arctangent are its own series
in pairs of doubles (`src/nfs3hp/game_extended.cpp`). With the mode off the same code
gives `fp::`'s 24 bits. At 64 bits it matters where the code keeps a value in a
register and where it stores it as a float or a double, which 24 bits do not show:
new race code has to follow the original there too. A replay plays at 24 bits, one
of such a race too.

## What the old processors asked for, removed

The game measured the processor at start-up and chose by it: movies' quality and
whether to drop their in-between frames, the detail settings of a first start, MMX
routines or plain ones for the sound's mixing and the 2D copies, the x87's copies.
It also worked round the Pentium's FDIV bug. None of this is on the port: the
measuring and the choices are gone, with the plain mixing routines, the copy sets
other than the one used, the FDIV test and Watcom's software doubles it divided
with, and the x87's detection. The detail is at the game's highest and movies are
decoded at their best quality, though the display mode the port gives the movie
player still has it skip the in-between (MADe) frames. A movie still drops a frame
that is late against its sound; that is keeping them together, not the processor's
speed.

A movie file with no picture in it — copies of the game with the movies cut
out keep each one's name as an empty or dummy file — is skipped as a missing
one is, where showmad would have ended the game with "no MAD chunks found"
(`holdsMovie`, `src/nfs3hp/native_frontend_glue.cpp`).

A movie the player cannot play is given up; the game goes on, and debug mode's
log says why ("[MAD] movie skipped: ..."). The original went on with each of
these cases, into memory that was not the movie's, or waited for ever
(`decomp/mad/src/mad_player.c`, `mad_decoder.c`):
- a first frame whose picture is not 16 to 1024 pixels a side, or whose width is
  not whole 16-pixel macroblocks, or whose frame time is not above 0;
- no memory for the stream or the frames (no memory for the sound: the movie
  plays without it);
- a video chunk too short for its header: skipped;
- a bitstream that runs past its chunk: the decoder reads zeros there;
- a chunk length shorter than a chunk's header or longer than the stream's ring
  (1 MB), or past the file's end: the file is taken to end there.

The player is the original's, every decision kept; what it calls is the port's
(`native_movie.cpp`). The file is read straight from the data, chunk by chunk as
the player asks for more, the chunks tagged "SC" to the sound and the rest to the
picture, as the game's stream sorted them. The game read it through EA's
asynchronous file system, on a thread whose turn depends on how the port's
threads hand the context over -- different from phone to phone; on some phones
the stream ended with none of a good file's chunks ("no MAD chunks found"). The
sound (stereo EA XA ADPCM, 22050 Hz, in every movie of the game) is decoded as
the game's mixer decodes it (`0x52d250`) at the level it plays it at (the master
volume), onto an SDL stream of its own on the game's sound device; what has
played is the player's clock. Debug mode's log says what each movie read and
played: the file's size, the chunks to each side, how the reading ended, the
sound's format and frames, and why a movie was not played.

Also gone: the software renderers' code (driver slot 0, their polygon drawers and
quad subdivision, their blend tables; the polygons sorted by depth buckets stay,
for a race with the Z-buffer off), two tables of reciprocals built at start-up
that nothing reads, and the wait for the music before each file the game loads.
The game topped the music stream up first, so that one CD drive would not seek
under the music; on the phone the stream reads on between a load's blocks.

## The port's system services

On a PC the game asked Windows for files, threads, a window, DirectDraw, sound,
input and the network. There is no Windows under the port, emulated or
otherwise: where the game's code made such a call, the native code calls the
port's own API as plain C++, `nfs3hp::os` in `src/nfs3hp/os_*.cpp`, and passes on
what the game needs from the answer. Its parts:

- `os_files`: files, directories and drives, with paths as the game writes them
  (`X:\` or a leading `\` for the data's root, any case) found whatever the case
  of the files on the device; mapped views of a file.
- `os_system`: the objects the game holds by handle, the process (leaving, its
  name, command line and environment, the standard streams), memory pages,
  modules loaded by name, text (capitals, the code page, wide characters),
  message boxes, the debugger's log, the settings and the executable's version.
- `os_threads`: threads, locks and events. The game's threads share one context
  and hand it over whenever one waits.
- `os_time`: the game's millisecond clock, which stands still while the app is
  in the background, the date and time, and one-shot timers that call the game
  back.
- `os_net`: TCP connections, and IPX carried on UDP inside the local network.
- `os_window`: the one window, and the keys, typed text and the game's own
  messages as the port's events.
- `os_video`: the display (EA's display library, the menus and the movies): its
  modes, its screen and back buffer to lock and draw into, and a palette.

Under them is `src/lib` (namespace `nfs`): the application (`lib/app.h`: the
game's memory, its threads' states, the context they share and its
safepoints), files, memory maps, locks, timers, the window, the renderer and
its surfaces and palette, sockets, pads and force feedback. What the game
looked up under its registry paths is answered where it asks: the THRASH
driver and its description, the desktop folder
(`native_frontend_appwindow.cpp`).

## How the port is made

Every function of the game is C++ that runs on the phone's own processor: no
x86 is emulated, and nothing is generated any more. The port began as
motor-dev's static recompilation -- nfs3.exe and its DLLs translated into C++
on a virtual x86 -- and was rewritten from there, a subsystem at a time, until
no code of that kind was left; then the virtual CPU, its x87, the dispatcher
and the generator were deleted. What stays of the original is its data and the
way its functions call each other.

**The game's memory.** The game's data lies in one flat block at the
original's addresses: its variables, tables and records where nfs3.exe kept
them, so the files it saves and the network packets are the original's to the
byte.
`src/nfs3hp/disassembly` holds that image: the data sections of nfs3.exe and
its two DLLs (`*.DGROUP.cpp`), and `nfs3hp.cpp`, which lays them out at their
addresses with room for their BSS. The generator made them once from the
original files; they are ordinary sources now. None of the original's code is
in memory: an address outside those sections is closed, so a read of one stops
the game with its address. What the port once read out of nfs3.exe's code --
strings, tables and constants inside the original's functions -- is C++ data
beside the function that reads it, each with a comment naming its address in
nfs3.exe.
The data is moving out of that block into C++ objects, with real pointers on
armv7 and armv8 alike, the files kept in the original's formats (the data map
below). Out already: the settings block, config.dat's layout (`g_gameSettings`,
`src/nfs3hp/game_settings.h`; its fields' old addresses stay as names where the
game's data holds them, resolved by `placeOf`), and the floating constants the
code reads (`constexpr`, `src/nfs3hp/image_constants.h`).

**Calls.** A function calls another as C++, by name, with C++ parameters:
host pointers and references for what the caller owns, its buffers, strings
and vectors as C++ locals. A record stays in the game's memory only where its
address goes into the game's data and outlives the call -- a pointer in a game
record, a callback's context, a list linked into the game's lists -- and then
only the record itself (`arena::Locals`, `src/nfs3hp/native_arena.h`), taken
from the thread's room for such records; each says why it has to be there.
The game's data
still holds function addresses -- a table of handlers, a callback, a task, a
thread's start -- and they stay as the identifiers the data keeps: where the
original calls through one, the port reads the address and a `switch` over the
addresses that can be there calls each function as C++ with its arguments; an
address no case knows is logged as critical (`[CALL] ... not known`) and not
called. Nothing is called by its address any more: there is no table of
functions by address, and the register calling convention the game's Watcom
code was compiled with (arguments in eax, edx, ebx and ecx) is gone -- every
function takes its arguments as C++ parameters. The DLLs the game loads
(voodoo2a, eacsnd) are names with addresses for `GetProcAddress`; the port calls
their functions as C++ (`port_thrash.h`, `isnd_calls.h`). A timer's callback
is a C++ function (`nfs::EntryFunction`, `os::timers::start`), and a thread
the game makes runs the C++ function its start address names
(`native_ea_threads.cpp`, `runThread`).

**A thread.** `nfs::ThreadState` is all a game thread has: the top of its
room for records in the game's memory (`locals`), its floating-point
environment (`FloatEnv`, the control and status words the game's runtime sets
and reads) and whether it has been asked to stop. It is no function's
parameter: a host thread is bound to its state where it starts running the
game's code (`App::runThreadFunction`, `App::runCallback`, `os::threads`'
`runThread`) and reads it as `nfs::thisThread()` (`include/game_thread.h`).
The game's threads -- its own, the timer, the sound's -- take one
lock between them, as on Windows 98, and hand it over at the safepoints of
their waiting loops (`lib/app.h`).

**Unreachable code.** What nothing could call is gone. The DirectDraw mode
setting, which only a branch the port's driver never takes reached, went with
that branch: the screen's function sets every mode.

**Checking a change.** A replay of a race (see Comparing builds by a replay)
is the check: the same build gives the same race to the bit, so a rewrite that
keeps the numbers must keep the replay's trace bit for bit
(`diagnostics/replay-golden/test2.rp3` and its trace), and one that changes
them is judged by how the race plays. The HUD, the look-back camera and other
pictures are checked by eye on a phone.

### Where each part is

- The THRASH driver behind the renderer, voodoo2a, is the port's own
  (`port_thrash.h`, `port_thrash.cpp`): its 34 exports draw straight through
  `ThrashRenderer` (`src/lib/thrashrenderer.cpp` -- the game's textures as
  layers of OpenGL ES array textures, a page for each size, level count and
  format, the formats as they are, the GPU's filtering), with no
  Glide, no glide2x.dll and no DirectDraw under it. Triangles of one state are
  one draw whatever their texture on the page, the layer the vertex's own; the
  fragment shader is compiled in variants with only the blocks a batch needs
  (chroma key, alpha test, fog, the game's gamma); opaque triangles under the
  normal blend are drawn with blending off, which gives the same colour and
  lets a tiled GPU drop what they hide; the vertices go through a ring buffer
  written unsynchronised. A frame is one pass: the clear and the draws, then
  the blit to the window, which applies the picture sliders through a
  256-point curve. Each corner's w is the game's own 1/oow, so the GPU
  interpolates the texture coordinates in perspective and the fragment shader
  samples them as they come (a coordinate worked out in the shader is a
  dependent fetch, slow on an Adreno 3xx); the colour and the fog still step
  across the screen as the Voodoo's did, sent out times w and taken back times
  `gl_FragCoord.w`. The chroma key's four-texel filter takes level 0 straight
  away when a texture has no other level, which is every texture the game makes. The swap interval drops to 0 while the GPU cannot keep to
  the display's refresh and returns to 1 when it can (`Renderer::followSwapWait`).
  The Android game is linked with ThinLTO, `-ffp-contract=off` kept through the
  link. On arm64 the Finisher works out a triangle's three fog distances side by
  side in NEON, and a fog table of one value skips the lookup; the object clip
  codes (0x4bf4c0) and the vector turn (0x4e03b0) go four at a time; each is the
  same IEEE operations in the same order, checked against the plain way with
  `NFS_EXACT_CHECK`. Leaving one of the game's locks hands the context over only
  when a thread waits for it. What the game sees of the
  driver stays in voodoo2a's data, where the game patches its mode table; its
  records come from voodoo2a's own heap. It draws as voodoo2a did: Glide's
  triangles, its lines as four triangles, trilinear mipmapping's two passes.
  The port's own features are in it: the 4:3 fit of the loading screen, the
  dialog emblem's narrowing, the Screen Size shapes and Render Scale
  resolution, full-colour textures. softtria, the software renderer, is not
  built; the file stays among the bundled ones, which the game's integrity
  check looks for.
- The drawing: vertices turned and projected, clipping, the track's and
  objects' polygons and their depth sorting, particles, the cars' lights and
  detail (`native_vertices.cpp`); the triangles and quads clipped and drawn,
  the sky and lightning, the solid lettering and the countdown, a view's pass,
  smoke and spray, the HUD's frames, gauges and tables, the cabin, a car's and
  the 2D pictures' textures while a race loads (`native_render.cpp`); and what
  drives the driver -- render states, the frame, the window, screen modes and
  the Screen Size list, the textures, the menus' art, the polygon lists'
  drawers, the loading screen and bar (`native_graphics.cpp`). In a race these are about three quarters of the
  game thread's time. A particle's square that cannot show is not drawn
  (`vertices::particlesOf`, streaks aside): the alpha test (16 of 255) cuts
  every pixel of it once its alpha times the most its texture has, a step more
  for the filter's rounding, comes to 16 x 255 or less (15 or less for a
  texture not worked out); fading as it grows, it is the particle at its
  largest. A square of 32 x 32 pixels or more is drawn as the part of it inside
  its texture's footprint, three quads (`trimmedParticle`): an octagon by x, y,
  x + y and x - y round what the bilinear filter can read of the texels above
  an alpha -- 0, 7, 15, 31 or 63, the highest that the square's own alpha makes
  invisible -- which `port::driver::spriteFootprint` works out, with the
  texture's most alpha, as a texture of 64 or less a side is downloaded.
  Outside it no pixel passes the alpha test, so the picture is the same. On
  test2 the two take about 15 and 16 per cent of the particles' pixels on the
  screen. A new particle looks for its
  slot only once its tick and the Effects level let it be made
  (`simeffects::spawnParticle`); the look writes nothing.
- The sound: eacsnd, the driver, puts what the game mixes straight onto an SDL
  audio stream (`native_sound.cpp`, the rest of its exports
  `port_snd_isnd.cpp`); EA's SND library -- voices, banks, patches, the 100 Hz
  tick, streams (`port_snd*.cpp`) -- its mixer (`port_snd_mixer.cpp`) and the
  channels' set-ups, resamplers and decoders (PCM, XA ADPCM, EA's frame-coded
  speech; `port_snd_mixsetup.cpp`, `port_snd_mixfuncs.cpp`), the mixing,
  written for MMX, as plain loops that give the same samples
  (`native_mix.cpp`), and the game's own use of it: music, effects, engines,
  sirens, cops, the announcer, the co-driver and the radio, 3D positions
  (`port_sound_*.cpp`, `native_snd_*.cpp`).
- The game's side of the two drivers and the logger they report through
  (`native_game.cpp`): the renderer loaded and its functions looked up, eacsnd
  loaded and driven, `Error` and `Message`, the game's fill.
- The port's own C runtime for the game's code (`crt.h`, `crt_*.cpp`) on the
  host's libc: strings, files and streams (a FILE the game keeps is a number
  over a host file), `sprintf` and `sscanf`, time, the environment, the heap
  (an allocator of the port's in the game's memory), the start and the exit.
  What decides the game's numbers is the original's own arithmetic, kept in
  `game_numbers.cpp`: decimal text to binary and back, `qsort`'s order, `rand`,
  `exp`, `acos`, `floor`, `ceil` and the chop. (`diagnostics/original-c-runtime-map.md`
  maps the C runtime nfs3.exe was linked with, by Open Watcom's names.)
- EA's platform libraries (`native_ea_threads.cpp`, `native_ea_memory.cpp`,
  `native_ea_files.cpp`, `native_ea_support.cpp`, `native_ea_formats.cpp`,
  `native_ea_net.cpp`): threads, events and locks, the memory classes, file
  handles, `.viv` and BIG archives, the unpackers, the network layer (NET,
  CONN, the queues), the low timer.
- The controls (`native_controls_*.cpp`): DirectInput as the game used it,
  the control sets for each player's device, `config.dat`'s controllers, the
  race's force feedback and each frame's inputs, and the queue of inputs that
  feeds the cars and the network race. There is no DirectInput under them: the
  port answers each of its calls itself (`native_controls_host.cpp`) from its
  pads, mouse and keyboard (`lib/gamepad.h`) and force feedback
  (`lib/forcefeedback.h`).
- The race: where a car is on the track (`native_trackdata.cpp`), its race
  state each frame and the start grid (`native_racestart.cpp`), the race's cars
  loaded, laps and places, the race-controls thread (`native_raceload.cpp`),
  the physics (`native_physics.cpp`, `native_drivetrain.cpp`,
  `native_handling.cpp`, `port_conv.cpp`), collisions (`native_collide.cpp`),
  the cars' state (`native_carstate.cpp`), the opponents' and the traffic's
  driving (`native_ai*.cpp`, `native_aidrive.cpp`, `native_aiplan.cpp`), the
  police (`native_pursuit.cpp`), the HUD's layout (`port_hud.cpp`) and the
  views (`port_view.cpp`).
- Loading and saving: EA's RefPack decoder, FCE models and a track's FRD
  (`native_loading.cpp`; the formats are the ones OpenNFS reads, the
  structures the game's own), a race's files, the track's cameras, paths,
  textures, sky and weather (`native_load_track.cpp`), the cars' database
  (`native_load_cardb.cpp`), the cars' models and specs
  (`native_load_carmodels.cpp`), replays, records and `config.dat`
  (`native_load_saves.cpp`).
- The movies (`native_movie.cpp`): EA's MAD player, decoder and display,
  decompiled to C in `decomp/mad`, the file read and the sound played by the
  port's own code; each frame goes to the screen in full colour, scaled on the
  GPU.
- The menus: the 57 screens of the handler table at `0x555c48` and what they
  call (`native_frontend_*.cpp`, each with its header and named for what it
  holds: `menuscreens`, `rendersky`, `netsession`...), and under them the
  menu engine in layers -- the text and fonts (`port_text.cpp`), the 2D
  drawing (`port_draw2d.cpp`), the shapes and art (`port_shapes.cpp`), the
  widgets (`port_buttons.cpp`, `port_fields.cpp`, `port_obj3d.cpp`), the
  `.mnu` loader (`port_menus.cpp`), the menu loop (`port_loop.cpp`) and the
  dialogs (`port_dialogs.cpp`). The menus' state stays in the game's memory,
  where the race reads it (`native_frontend.h` lays out a screen and an
  item). Their arithmetic is the game's single precision
  (`fe::FloatMath`), so a box in a race's pause screens lands where the
  game puts it, to the pixel.
- The port's system services (see The port's system services): `os_*.cpp`.

## Building

### Android

Requires Android SDK with **NDK 28.2.13676358**, build-tools 36.0.0, compileSdk
36, and a JDK (Android Studio's bundled JBR works). The app is arm64-v8a and armeabi-v7a (the second with `-fmax-type-align=1`: 32-bit
ARM faults on a float at an unaligned address, where the game keeps some), minSdk 26, so it installs on Android 8.0 and later. The floor is `java.nio.file`,
which the launcher reads and writes the game's files with; every platform call
above 26 is behind a version check with a fallback.

SDL3 is built from source on Android and is not vendored here — clone it first:

```bash
git clone --depth 1 --branch release-3.4.2 https://github.com/libsdl-org/SDL third_party/SDL
```

Then build:

```bash
cd android
./gradlew assembleRelease
```

The APK lands in `android/app/build/outputs/apk/release/` unsigned: align it
with `zipalign -p 4` and sign it with `apksigner` and the key in `APK/`. Testing needs no other build: the launcher's Advanced screen
opens the log and the diagnostic switches.

### CMake options

| Option | Default | Description |
|---|---|---|
| `NFS_TRACE_MSG` | `OFF` | Traces the window's events and the game's timers. Very verbose. |
| `NFS2_ASSERT_TRAP` | `OFF` | Unsupported-path asserts break into the debugger instead of logging. |

## Environment variables

Read once at startup. On Android the launcher sets `NFS_ORIENTATION`,
`NFS_FPS_CAP`, `NFS_GAMMA`, `NFS_BRIGHTNESS`, `NFS_CONTRAST`, the `NFS_TOUCH_*`
keys and one variable per pad button from its own screens, and `NFS_AUDIO_RATE`
from the phone; the rest keep their defaults.

| Variable | Default | Description |
|---|---|---|
| `NFS_FPS_CAP` | `64` | The frame rate mode: `64` Normal, a frame for each of the race's 64 ticks a second, kept by the clock; `0` Unlimited, a frame for every refresh of the display, the race drawn between its ticks (`port_frames`). Between ticks a pass of the race loop that ran nothing and drew nothing sleeps a millisecond, where the PC's loop went straight round asking the clock; spinning kept the phone's biggest core busy and warm. |
| `NFS_GAMMA`, `NFS_BRIGHTNESS`, `NFS_CONTRAST` | `1.0`, `0`, `1.0` | Applied to the finished frame in the final blit, so menus and movies are covered as well as a race. Where they start; Advanced Graphics moves them from there. At all three neutral the blit is a plain copy, without the per-pixel `pow`. |
| `NFS_ORIENTATION` | unset | `auto` allows both landscape directions as the rotation lock allows; anything else pins one. Must be set before `SDL_Init`. |
| `NFS_LOG` | on | `0` (debug mode off, the launcher's Advanced screen) writes nothing to the log: log priority critical, and SDL's direct Android logging held back (`android/app/jni/sdl_quiet.h`). With debug mode off the launcher sets none of the diagnostic variables. |
| `NFS_NET_PORT` | `9803` | TCP port of network races, as the Modern Patch has it, and with it the Network Mode: any but `1030`, the original's, is the Modern Patch's, whose races are at 64 bits. |
| `NFS_NET_TRACE` | off | `1` (extra `net_trace`) writes a network race into the log: EA's comm library events and packet sends (`[COMM]`), up to 400 datagrams per socket instead of 16 (`[NET]`). For finding where two machines stop on the way into a race. |
| `NFS_REPLAY_TRACE` | off | `1` (debug mode, Traces: `replay_trace`) every car at every physics step to `logs/trace-*.bin` (see Comparing builds by a replay). |
| `NFS_AUTO_REPLAY` | off | `1` (debug mode, launch extra `auto_replay`) no movies, and from the first menu straight into the replay in `replay.rp3`. |
| `NFS_RENDER_TRACE` | off | `1` (debug mode, Traces: `trace_render`) a `[RENDER]` line every three seconds: the GL thread's milliseconds a frame for the scene, the present, the wait in the swap, texture uploads and the 2D frame; the GPU's own milliseconds for the scene and the present by timer queries where the driver has `GL_EXT_disjoint_timer_query`; and the passes, clears, draws and textures uploaded a frame. Once at the start, the GPU's name and whether it has timer queries and `GL_QCOM_binning_control` (`src/lib/rendertrace.cpp`). Each line also has the GPU's clock and load where the kernel lets the app read them (a Samsung's Mali, an Adreno), and the share of triangles drawn solid -- opaque under the normal blend, drawn with blending off, which lets a tiled GPU drop what they hide. The line ends with why the draws are cut: for each state a draw changes from the one before (page, format, wrap, depth, blend, solid, cull, chroma, scissor, gamma) or the first of a pass, how many draws a frame it cut; "full page" is the part of "page" that went to another page of the same shape, the first being full. Each texture page made has a line of its own. The GPU clock is read in the unit its file has (kHz on a Mali, MHz in a Qualcomm's `/sys/kernel/gpu/gpu_clock`, Hz in kgsl). |
| `NFS_QCOM_BINNING` | unset | `gpu` (debug mode, Traces: `binning_gpu`) or `direct` (`binning_direct`) sets `GL_QCOM_binning_control` on an Adreno: GPU-optimised tiling, or none. Only how the GPU goes through the frame, never what it draws; a `[GFX]` line says what was set. |
| `NFS_EXACT_CHECK` | unset | `1` (debug mode, Traces: `check_exact`) works out what the NEON paths do four at a time -- the Finisher's fog, the vector turn (0x4e03b0) and the object clip codes (0x4bf4c0) -- the plain way too and logs `[EXACT]` lines: a count every 200000 and each power-of-two difference. For a check run only. |
| `NFS_FUNC_LOG` | off | `1` (debug mode, switch `live_counter`) samples which functions run, to `functions.bin` (see Live functions log). |
| `NFS_AUDIO_RATE` | unset | The output's own sample rate. The game mixes at 22050 Hz and SDL converts to this; a device opened at any other rate is resampled by Android, off its low-latency path. Unset, the device opens at SDL's default. Some phones' drivers say one rate and play another (48000 said, 44100 played), which puts every sound off pitch: the device's frames taken are measured against the clock as the port starts and in a race, and two 4-second windows in a row agreeing on a rate more than 2% off set the stream to it (`native_sound.cpp`, `rateCheck`). |
| `NFS_TOUCH_STEER_LEFT` etc. | unset | Keys the touch overlay sends for steering and the pedals, so that endpoint can report them as axes. |
| `NFS_GAMEPAD1_SOUTH` etc. | built-in defaults | What a pad button sends, as `NFS_GAMEPAD<n>_<BUTTON>`: an SDL key name (`Space`, `Return`), `axis:steer_left`, `axis:steer_right`, `axis:accelerate`, `axis:brake`, or empty for nothing. `_UI` after it is the same button in the menus. `LEFT_TRIGGER` and `RIGHT_TRIGGER` are the triggers read as buttons, empty by default; the launcher gives them the pedals' keys for a pad set to Digital. |

## Credits

- [motor-dev/nfs-recompiled](https://github.com/motor-dev/nfs-recompiled) — the
  recompilation this port started from.
- [libsdl-org/SDL](https://github.com/libsdl-org/SDL) — SDL3, zlib licence.
- [americusmaximus/AZHP](https://github.com/americusmaximus/AZHP) — AutoZone Hot
  Pursuit, MIT licence.

Need for Speed III: Hot Pursuit is the property of Electronic Arts. This
repository contains no game content — no tracks, cars, audio or video. Those you
bring from your own disc.
