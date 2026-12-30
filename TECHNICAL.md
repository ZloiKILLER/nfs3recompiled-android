# NFS III: Hot Pursuit — Android: technical details

An Android port of **Need for Speed III: Hot Pursuit**. The original 1998 Win32
x86 game is C++ that runs on the phone's own processor, with no x86 emulated,
and every function is the port's own (see How the port is made). What it asked of Windows
-- files, threads, a window, DirectDraw, DirectSound, DirectInput, the network
-- the port answers itself on top of SDL3 and OpenGL ES; the game's Voodoo2
driver is the port's own C++ and draws with OpenGL ES.

Around the game the port has a launcher, touch controls, gamepad handling and
widescreen races.

## Game data you supply

The port needs neither nfs3.exe nor its DLLs. The game content is not in this
repository: bring `FEDATA` and `GAMEDATA` from a retail disc
of the 1998 release — the Europe "Sold Out Software" disc is known to match, and
a CD image works. Copy both folders somewhere writable and clear the read-only
attribute, or the game cannot write its settings and saves. That folder is what
you import in the launcher.

Nothing else is needed. The original read its data paths from `install.win`,
which its installer wrote, and refused to start without the disc in the drive.
The port gives the paths itself (`installPathsSet`, the game's 0x4a6e10: the
40-line table at 0x7a2634) and looks for no disc.

## Playing on a phone

The game's data is imported once, from a folder holding `FEDATA` and
`GAMEDATA`, a ZIP of them, or an image of the disc: an `.iso`, or the `.bin`
(`.img`) of a BIN/CUE pair, read in place (`DiscImage.java`: ISO 9660 in
2048-byte sectors or whole 2352-byte MODE1/MODE2 ones; the CUE sheet is not
needed).

Android 8.0 or newer on an ARM device with OpenGL ES 3.0: one APK holds
arm64-v8a and armeabi-v7a, and the installer takes the device's first, so 64-bit
Android always runs arm64-v8a. Testing happens on Android 13 and 17, and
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
request. An import backs up what it replaces in `.save-backups/<time>`, with the
data set's id and the time in `data-set.txt`, and waits for the game to be closed,
since the game writes those files back from memory. *Restore previous saves* puts
the active set's newest backup back and backs up what it replaces, so a second
restore undoes the first; files the import added stay. The last ten backups of
each set are kept; those of versions before 0.90 have no id and are neither
offered nor deleted.

The active data set lies in the data's root, the others in `.data-sets/<id>`
(`DataSetManager.java`). A switch moves the folders one by one, the mark
`.user-data-complete` last, so one cut short is finished or undone at the next
start (`finishSwitch`). Beside the sets: `.<id>.import` is an import being copied,
deleted if it was interrupted; `.<id>.part` the active set during a switch;
`.<id>.kept` data found in the way of a switch, never deleted. A delete begins by
renaming -- in the root the mark, to `.user-data-deleted`, of a stored set the
folder, to `.<id>.import` -- then the set's name and backups are forgotten, then the
files deleted, so one cut short is finished at the next start.

An import from a folder lists everything first, one query a folder, and stops if a
file has no usable name. A folder or a disc image is refused before anything is
copied if there is no room for it and 32 MB more; a ZIP does not say its size, so it
stops when the storage is full, with the same message. A first import that fails
deletes what it copied, unless there was data before it. In debug mode the log gets
the import's time and the retail disc's files it did not bring (`DataImporter.java`).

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

The game's two Controllers screens have a **Touchscreen** and a **Gamepads**
button before Dead Zone (above it, or in the pause menu on its line) that open the
launcher's Touch and Gamepads screens over the game; Back returns to it with the new settings in place
(`NFS3Activity.openSettings`, read back in `onResume`). Turning the touch
controls off is refused there while the game runs. Which pad is which player and
what its buttons do, Analog or Digital, and the keys that drive all change in the
running game (`nativeSetGamepadSlots`, `nativeSetGamepadButtons`,
`nativeControlsChanged`). The front end's Controllers screen has no Function Keys
button any more: the function keys open from a button under Keypad Minus on
Predefined Keys, where the game's Alt+P (a screen capture) is gone, along with
the capture itself. The key names on both key screens slide in and out with the
screen as Controllers' buttons do, still see-through and never selected (buttons
with the codelink `label`, `menu_data.cpp`). Long lists in the launcher show a scroll bar for a few
seconds when they open and while they move. A gamepad or a keyboard works the whole
launcher: what it has chosen wears a bright rim (`focusRim`, `LauncherTheme.kt`), and
left and right move a slider by one. With touch none of this shows.

The launcher is in English and 18 translations (`res/values-xx/translations.xml`). A
new language needs its folder, a line in both lists of `values/language.xml` and its
code in `localeFilters` of `android/app/build.gradle`: a folder not named there is
left out of the APK. A language chosen in the launcher overrides the language only
(`LocaleHelper`); display size, font size and DeX follow the phone.

**Language** holds **Launcher language** and **Game language**, the game's own texts
and voices, chosen apart. Each list shows what the active data set has
(`GameLanguages`): the texts by `fedata/text/text.eng`, `.ger`, `.fre`, `.spa`,
`.ita` and `.swe`, which a disc carries all six of; the voices by the race's countdown in
`gamedata/audio/speech/<language>/` (`cnteng.bnk`, `cntger`, `cntfrn`, `cntspn`,
`cntitl`), which a disc carries of its own edition alone. The choice goes to the game as it starts
(`NFS_GAME_LANGUAGE`, `NFS_GAME_SPEECH`; `languageChosen`,
`native_frontend_appfiles.cpp`), and one the data lacks is passed over. Nothing chosen, the texts
are in the language of the first voices found, English before the others, and the voices
in the texts' or the first there are; Swedish texts get English voices, as in the
original. The game itself has one language for both: what asks for a speech file goes by
`speechLanguage()` instead of the settings' `language`. A car's own speech
(`ipspch?.viv`, `cardes?`, `mandes?` in its folder) that the data lacks in that language is not heard.

The orientation is the launcher's as well as the game's: **Auto-rotate** is
`USER_LANDSCAPE`, both landscape directions as long as the system's rotation
lock lets apps turn, and the two fixed choices pin one direction each
(`GamePreferences.screenOrientation`). In the game the turn is told to SDL from
the display (`NFS3Activity.tellRotation`), not from the accelerometer, which is never
switched on. A DeX window takes the shape the player
gives it. Leaving the game, `NFS3Activity` asks for the launcher first and
finishes only once the launcher covers it (`finishBehindLauncher`, `onStop`; 10
seconds at most): Android may have ended the launcher's process during a race,
and while it started again no window asked for landscape and the screen turned
to portrait and back.

The frame rate is one of two modes (`NFS_FPS_CAP`, `src/nfs3hp/port_frames.h`).
**Normal** is the game as it was: the race runs in ticks of 1/64 s, the cars'
physics on every second one, and draws a frame after the ticks each pass of its
loop runs, held to 64 a second by the clock. A display of 60 Hz cannot show that
many: four times a second a pass ran two ticks, and the picture jumped twice as
far there. So on a display slower than the ticks Normal draws between them as
Unlimited does, its picture half a tick older. **Unlimited** draws a frame for
every refresh of the display: the race's ticks stay exactly as they are, and a
frame drawn between two of them shows the cars and the cameras between the last
two ticks' places, put into the game's records for the drawing only and taken
out again at once, so physics, replays and network races are the same in both
modes. The picture runs a tick (1/64 s) behind the race for it. How far a frame
stands between the two is counted from when the last tick was due, 1/64 s after
the one before, to the start of the loop's pass, not from when the tick ran: a
tick is found up to a refresh late and takes its own time (`Between`,
`port_frames.cpp`). Where a camera cuts, the frame shows the last tick as it is, cars and all.
The ghost car, the particles and the track's objects that move along a path (a knocked over sign, say)
are drawn as far behind the newest tick as the cars, and the streaks of sparks and rain are as long at any
refresh rate as at 64 frames. On Android 11 and later the game asks the display
for 64 Hz in Normal and for its fastest refresh in Unlimited. The rate the
display then really runs at comes from Android (a display listener in
`NFS3Activity`, `nfs::setDisplayRate`): the swap interval's rule and Normal's
drawing between ticks go by it, and in Unlimited the performance hint's time
for a frame. While the swap interval is 0, on a GPU that cannot keep to the
refresh, the clock holds Unlimited to the display's rate instead
(`m_unsyncedRefreshNs`), so its light scenes draw no frame that nobody would
see. A frame rate saved by an older version (30, 60) reads as Normal.

While the game runs, a foreground service in its process (`GameKeepAlive`,
notification "Game running") tells Android the process is in use, so a race
left in the background is not ended to free memory: the game cannot save a race
and pick it up again.

In the background the game's time stands still (`nfs::suspendTime`), and a race
the player was driving comes back paused. It is paused too when the window has had
no focus for a quarter of a second: the notification shade, a system window, another
app beside the game. The game's view tells of the focus (`GameSurface` in
`NFS3Activity`), not the activity: Samsung's Android keeps the shade from an activity
in front. `pauseTick` (`src/nfs3hp/nfs3hp_main.cpp`) presses the game's own
Escape for both, only while the pause menu is not up and only where the game opens it
with that key. With a network game under way, in its
lobby as in its race, the time goes on instead, so that the other machines do
not wait for this one, and the absent player's car rolls with nothing held
(`controls::playerAway`). Only a change of picture -- the lobby to the race, the
race to the menus -- cannot be made without a window: this machine's game stands
there until the app is back, while its clock and its network threads go on, and
the others wait for it as long as their barriers do (up to two minutes), then go
on without it. The GL thread (`src/lib/glthread.cpp`) lets go of the
window and keeps its context on a surface of one pixel until the app is back:
uploads and drawing into textures go on, no frame is shown, and the loops that
wait for the game's clock sleep longer between two looks at it. The pads' motors
stop. Nothing in an SDL event watch waits without a limit: SDL holds a lock
around it that Android's UI thread wants, and the game used to hang for good on
its way to the background.

The launcher updates itself from this repository's releases (`AppUpdater.java`).
Once a day at its start -- **Advanced → Updates** turns that off and has a
check now -- it reads the latest release's tag from the address GitHub's
`releases/latest` page redirects to. A release is newer when its tag, `vX.YY`, is a
larger number than the installed version. Only then, or when that page does not answer, GitHub's API is asked
for its notes and its file, for it answers 60 questions an hour from one address, which a
mobile network shares among many phones; if it refuses, the file's address is made
from the tag. A line under **Play** then offers the release: its notes, Download,
Skip. The APK is downloaded into the app's cache and checked before Android's
installer gets it: this package, signed by the same key, a larger version code,
the size GitHub gave, if it gave one. Android asks the player once to allow the launcher to install
apps, and the player confirms the install; the data and the saves stay where they
are. If Android ends the launcher as that leave is given (Android 11 does), it goes on
with the install once it is back; otherwise the download is deleted at the launcher's
next start. So a release is a tag `vX.YY`, not a pre-release, with one `.apk` among its
files, called `nfs3hp-release-X.YY.apk`, and a version code larger than the last.

There is one build, the release. **Advanced** on the main menu says whether it
behaves as a debug build: with debug mode off nothing is written to the log -- the Java
side through `AppLog`/`SDLLog`, the native side through `NFS_LOG=0` (log
priority critical, and SDL's direct Android logging held back by
`android/app/jni/sdl_quiet.h`) -- and the game starts as a player has it. Only a
death is recorded either way, in `logs/crash.txt`. With it
on, the log is open and the screen's switches (`DebugOptions`) set the
diagnostic variables below when the game next starts. Each switch keeps its
launch-extra name, and a launch extra wins over the screen for that start:
`adb shell am start -n dev.nfs3hp.port/.SplashActivity --ez debug true --ez trace_ticks true`.
**Show FPS** beside it needs no debug mode: the frame rate on the game's screen (`NFS_SHOW_FPS`).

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

Git leaves `diagnostics/` out: in a clone take a replay of your own, and its trace
from the older build. The phone needs the car files the replay was recorded with. The
comparison stops at the first step that differs, and `--seconds n` after that many seconds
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
Android lets an app read for itself; there are lines only in debug mode),
`exits.txt` (from Android 11 on: how the app's last ten processes ended, by
Android's own record, with `exit-N-anr.txt` for a freeze and, from Android 12,
`exit-N-tombstone.pb` for a native crash), and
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
  at every start; the last run's stays as `game-previous.log`. The `[API]` and
  `[NET]` lines go to the system log only when this file does not take them (it
  is not open, or past its 32 MB). A `[WATCH]` line says that no frame has come:
  for three seconds with the GL thread stuck in its work, or for five with the
  game giving it none; the second is not said while the game loads, plays a
  movie, has another window in front or, outside a race, holds a network socket
  (`src/nfs3hp/port_log_watch.h`).
  Every five seconds of a network race a `[NET]` line sums up what the sockets
  moved: how evenly the other machines' input packets came, the longest gap and
  those over 45 ms; how long a packet lay on this device before the game took it
  (Local WiFi only, by the system's own time of arrival); and how many were lost
  and asked for again, here and by the others. A long gap with nothing lying here
  is the network's doing, not the game's.
- `game-java.log` and `launcher.log`: the Java side's lines (`AppLog.java`),
  the game's process and the launcher's. The game's file is begun anew the
  same way; the launcher's is begun anew past 4 MB.
  From the first Connect Players on it also
  says when the Wi-Fi is lost and connected again, and its frequency, signal and
  link speed as they change (`NFS3Activity.sayWifi`), never which network it is.
- `crash.txt`: a record for each death, in debug mode or not. One grown past
  256 KB is kept as `crash-previous.txt` at the next start and begun anew.
  - A signal (SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP, SIGSYS): the
    version, libmain.so's build id, the thread, the fault address, pc and lr,
    and two backtraces, by the frame pointers (each word read through
    `process_vm_readv`, so a broken chain cannot fault again) and by the
    unwinder. Every address is given as library + offset; the offsets in
    libmain.so are turned into functions and lines with the unstripped library
    of the same build, the one whose build id matches
    (`tools/keep_symbols.py` keeps it in `APK/symbols/<version>-<build id>/`;
    the build folder's own,
    `android/app/build/intermediates/merged_native_libs/release/`, is replaced
    by the next build). The handler puts the previous one back first, then
    lets the signal through to it, so the system's tombstone is written as
    before.
  - A C++ exception nothing caught (`std::terminate`): its type and text.
  - A Java exception nothing caught: in the Java log of that process, with its
    stack. `retrace` (of the SDK's command-line tools) with the build's map from
    `APK/symbols/` turns that into the source's classes and lines: the file name
    in each line is `r8-map-id-` and the map's `pg_map_id`.

The menus carry one button of the port's, the keyboard in the top-right corner:
a finger works them as a pointer, and the system's own back is the game's
Escape. The button is there for typing the game takes with no box on the
screen -- the main menu's cheat codes and a network game's chat from the menu
over a race -- and it follows the touch size and opacity settings. When the game asks for
a name, a tap on the line being typed in brings up the phone's keyboard and a
tap beside it puts it away; a box opened from a pad brings the keyboard up at
once, and with a real keyboard connected it never comes up. What is typed on a real
one reaches the game as characters all the same (`NFS3Activity.typeCharacter`): SDL
drops them while its own text input is off. An address gets the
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
where the touch controls steer and accelerate too while player one is on its axes.
Each button does what is chosen for it under Controls → Gamepads → Buttons: player
1's from the first pad, player 2's from the second. A pad's button and an
on-screen control say what they do (`race:handbrake`), and the native side looks
up what the game has bound to that as they are pressed (`Gamepad::setControls`,
from `controlsTick`): a key goes out as that key, an axis is pushed full. So a
control bound to another key in the game's Controllers screen goes on working from
the pad and the screen. The first pad's stick and triggers, which are the axes,
press the keys instead, past a third of their travel, where the game has keys
there. A control given a key of its own under Controls → Touch → Keys sends that
key, but for the steering and the pedals.

The game steers a key and an axis differently -- a key eases to full lock and back
-- so which of the two the steering and the pedals are on has to go with how the
players drive: on the first pad's axes with an Analog pad in slot one, else on keys
(`ControlProfile.wanted`). The port sees to that by itself, in the game's
`fedata/config/config.dat` as the game starts (`ControlProfile.driveWith`, backing
the file up first) and in the settings the running game keeps when a pad comes or
goes or the launcher's settings change (`controlsTick`,
`NFS3Activity.onControlsChanged`), a race's pause included. Only the steering and
the pedals are changed, in each player's set apart, and only where they are as the
port laid them last: it notes those in a place of the settings the game uses for
nothing (`GameSettings::portDriving`), and any others were bound by the player in
the game's Controllers screen and stay. Nor are they changed onto a key another
control has. With a Controllers screen open, what its Cancel puts back changes
alike. It waits for the end of a replay. In a race the steering
follows at once (`steeringTick`; a race's record has it for every tick); how the
brake is eased stays as the race began, since the record has that once. In a race
against another machine the bindings change as well, but both kinds of easing stay as
the race began, since the other machines were told of them then: a pad that wakes
after such a race has started steers by how far its stick is held, and the wheels
get there a little later than in a race begun with it.

A file that describes other devices than the port's two pads, a PC's, gets the
port's set whole, with the description of both: the game regenerates every binding
whenever the saved device list differs from what it finds. *Reset to Defaults* on
the Controllers screen brings the port's set back at once, for one player or for
split screen, whichever the screen shows (`NFS3Activity.onControlsReset`); Cancel
after it puts back what was there. The game's own keyboard defaults, which the
launcher's *Default in game* wrote up to 0.89, give way to the port's set.

Each pad is set to *Analog* or *Digital* under Controls → Gamepads. Analog is the
above: the stick steers, the triggers work the pedals' axis. Digital drives a
race as a keyboard does, and only a race — the menus are the same either way:
the D-pad steers left and right, D-pad up and the right trigger accelerate,
D-pad down and the left trigger brake (a trigger counts as held from a third of
its travel), and the stick does not steer. The keys behind them are, for player
one, the touch controls' own (Controls → Touch → Keys; the arrows where the game
has one of those for something else), so a digital first pad drives as the
on-screen controls do when there is no pad; for player two End, Page Down, Home
and Page Up — the keypad's 1, 3, 7 and 9 to the game, which hands those out in
its own split-screen defaults — bound for split screen's second player while
Gamepad 2 is digital. The game sees keys steering and steers them its own way,
easing to full lock and back, in a single race, split screen, a network race
and a replay alike. Split screen's set goes in whole when the game has remade the
sets itself (a changed device list; up to 0.89 its Reset to Defaults too): over two pads its own remake puts the
second pad's axes under player one's keys, the ones the touch controls send, so
the touch buttons would work player two's camera
(`ControlProfile.remadeByGame`). The two players never share a key: in a race a pad
never sends a key the other player drives with (`keyOf`, `gamepad.cpp`), so the
second one's D-pad's arrows, which steer player one whenever player one drives on
keys, stay quiet.

In a race of two players on one screen each pad keeps its player
(`GamepadSlots.InGame`): the slot of a pad that left waits for it, and only a pad
attached after that takes its place. At any other time the pads fill the slots from
the first one up. A device named `uinput-...` is a fingerprint sensor and no pad, as
for SDL. Neither is one with no vendor's and no product's number and no stick
(`GamepadSlots.isSystemsOwn`): a device the system makes for itself, such as the
`virtual-search` of a TV box, which used to hold a slot. The log names what was left
out ("not a gamepad: ..."); the keys of such a device reach the game as a keyboard's.

SDL makes a pad's mapping from what Android says of it. Where L2 and R2 are plain
buttons the port adds them to the mapping as the triggers (`mapTriggerButtons`,
`gamepad.cpp`). A pad whose buttons Android only numbers, such as a PS2 pad on a USB
adapter, is read by a table of which number is which button, by vendor and product
(`s_rawPads`); the log names each such button the first time it is pressed, so a
wrong row can be put right from a log.

On screen, the game decides which controls are up. In a race: two steering
buttons, the pedals and the rest, and the steering buttons turn the wheel the
way the game's keyboard steering does, easing to full lock and back, while a
pad's stick stays analog. The port switches the player's steering flag between
the two in the middle of a race (`steeringTick`, `src/nfs3hp/nfs3hp_main.cpp`),
which the game kept from the start, so a replay records it beside each tick's
controls -- bit 0 of the buttons' byte, which no action is bound to -- and plays
it back tick by tick (`replayCarTask`, `src/nfs3hp/native_frontend_raceloop.cpp`):
a race steered by touch and then by a pad replays as it was driven. Bound to a key,
steering is digital; on the first pad's axis it goes by which of the two steered
last. A replay that has the
flags is marked in its head, 2 at +0x19ac, a word that is otherwise 1 and that the
game reads nowhere; any other, the PC game's or an older build's, plays with the flag
its race ended on, as the game plays it. In the menus a finger is the game's own pointer: a tap
clicks where it lands, resting still for a quarter of a second presses and
drags, and a swipe clicks nothing; a slider is taken up at once; no controls stay
on screen. The menu over a paused race looks at the mouse 32 times a second only,
and picks its item by where the pointer was the time before; every frame drawn
tells it where the pointer stands (`port::text::host::pointerFollowed`), so a quick
tap is for the item it lands on. A tap on a replay's bar, looked at as seldom, holds
its press for 48 ms, and a tap made before the pause opened is forgotten. The layout
editor shows the controls exactly where the game puts them. **Notch safe zone**
(Controls → Touch, on by default) keeps the buttons clear of the camera cutout;
off, they can go right up to the edge of the screen. A finger can slide from one
steering button onto the other. A pen works as a finger does.

The phone's back button or gesture is Escape, in the menus and in a race; with
the on-screen keyboard open it closes the keyboard. In a race the gesture does not
start on a control at the screen's side, only beside it (Android 10 and later,
`TouchControlsOverlay.excludeBackGesture`). A real mouse moves the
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
finish. Below Android 12 a pad has one motor to Android and no strength to set: the
two are mixed into one level, and a weak one is played as short pulses
(`SDLHapticHandler_API26`, `SDLControllerManager.java`). The phone plays jolts, the engine by its
revs, and how hard the car corners (`GameHaptics`, Java); one whose motor is only on or
off gets a single short pulse for a hit and no cornering. They are sent as a game's
effects, so they play with Android's touch feedback switched off. How strong a pad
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
a 4:3 mode looks exactly as it did. The pause menu's window covers the whole
picture, and what stands in it keeps its place there, but its buttons, sliders
and axis arrows are drawn in the shape they have on a 4:3 screen, as its text is
(`pauseArtScale`, `port_draw2d.cpp`; the dialogs over it are as wide as they were).
The HUD editor frames each element by what
it draws, so a line of text can stand next to a gauge or at the edge of the
screen, in a cop's HUD and in each player's of a split screen too; there a drag
follows the finger or the mouse and stays in that player's half. The in-car cabin fills the width at its own proportions, centred, with a
little of the roof and the dashboard's lower edge cut off; on a screen narrower
than 4:3 it fills the height and a little of either side is cut off.

View Distance at Full draws the whole track out to the far distance in every mode, split screen and night included, as
the Modern Patch does; the other settings keep the original distances. On a view wider than 4:3 the sky's bands stand on
a ring round the view and the fog goes by the distance from the eye at every View Distance, as at Full
(`wideCorrections`, `nfs3hp_main.cpp`); on a 4:3 view below Full both are the game's own. The game sorts see-through
polygons (trees, fences) into 2000 buckets of a quarter of a unit, which end some 490 away; at Full those from 440 on
are 2 units deep and reach 840, past the 700 that Full draws (`depthBucketsOf`, `native_vertices.cpp`).

Special Effects takes three other settings of the game's with it, whose items
are gone from Graphics in the menus and in the pause menu: Car Chrome and Car
Shading are on unless it is Off, and the sky follows its three levels, which
Horizon had the same: whole at High, without the clouds and the lightning at
Low, none at Off (`GameSettings::carChromeAndShading`, `skyLevel`). In Horizon's
place stands Shading, the port's: how the colours are worked out. High is as the
Voodoo had them; Low is the lighter way made for an Adreno 3xx: in half
precision, a level of 255 off here and there, and the light on the road, the
walls and the cars over their surface, not in straight lines over the screen, so
that it lies still on the ground as the view moves and differs a little close to
the camera (see `NFS_HALF` and `NFS_SURFACE` below). Auto, where it starts, is
Low on an Adreno 3xx and High on every other GPU. It is taken as the next frame
begins, in the pause menu at once; the programs of the way not used before are
compiled then, a wait of a moment the first time.

Mipmaps, under Shading in the front-end Graphics screen, makes smaller copies
(levels) of the opaque textures and the track's cut-outs, for the game gives
every texture one level: their far picture is calm, for a third more texture
memory. Low takes the nearest level and filters twice anisotropic, or the road
ahead would blur; High mixes two levels and filters 4 times, finer and dearer. A
cut-out's level keeps the share of whole texels its texture has, or leaves would
thin out (`addLevels`). The sky's pictures and the HUD's, which write no depth,
are drawn without (`withLevels`). It is another picture than the game's, so it
starts at Off; a `[GFX]` line says which there is. The levels are made as the
textures load, so it is taken when a race opens, and the pause menu does not
have it. Shading and Mipmaps are kept in `config.dat` where the game keeps
nothing, with a mark (`portPictureMark`): a file without the mark is at Auto and
Off.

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

### The road beside the camera

A corner of the track that comes to stand in the very plane the camera stands in has no
place on the screen: its 1/z is infinite. The game puts a tiny z in place of a 0
everywhere it projects a point but in one function, the one the whole road goes through
(0x4bf4c0): there it asks for a z of 1 by mistake. The triangles that had such a corner
were not drawn, so now and then a piece of the road between the camera and the car was gone
for a single frame, and the more frames are drawn, the more often one of them meets such a
corner. The port keeps these corners a millimetre off that plane (`offCameraPlane` in
`native_vertices.cpp`). The game's own tiny z, a 65536th, would leave a gap some pixels wide
along the edges such a triangle shares with others.

### The ground under the cabin's and the bumper's view

The game draws nothing nearer than a metre. These two cameras ride 0.6 m over the car's
middle, and where a bump or a slope across brings them under some 0.7 m from the ground, the
ground at the bottom of the picture is nearer than that: it was cut away, and the sky's
colour stood in its place. The port draws what was cut (`nearPieceDrawn` in
`native_vertices.cpp`), and the headlights' light on it, unless the view is within some
3 cm of the ground or in it. The pieces have the thin slice of depth between the cabin with
its instruments and the nearest of the world, and lie in it in their own order. Only ground
under the view is drawn so: a wall or a hillside the car runs into is cut a metre off as
before, for whole it would fill the picture for a frame. The mirror, whose depths begin at
its near plane, and the cameras behind the car are as they were.

### Full colour

The picture is drawn with eight bits a channel, races and menus alike, with no
dithering. Textures that are 32-bit on the disc stay 32-bit: most of the cars'
paint, the HUD, the cabin's dashboard, smoke, lights and sky, and the menus'
track pictures, car comparison and logos. The original let only its Direct3D
drivers take them and shrank them to 16 bits for a Voodoo2; here the Voodoo2
driver takes them too (`port_thrash.cpp`), so Screen Size reads "x 32". Art that
is 16-bit on the disc — the track surfaces and most of the menu backgrounds —
stays as it is.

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

The step alone is not enough where the depth changes fast from one pixel to the
next: on the road close by, and on a wall beside the car. The pool has the corners
of what it lies on, but its own 1/oow, and the corners go to the GPU times w: divided
by it again, two that were the same may differ in the last bit. The GPU puts a corner
at the nearest place it tells apart, 16 to a pixel on an Adreno 3xx
(`GL_SUBPIXEL_BITS` 4) and 256 on most others, so now and then such a pair comes out
a 16th of a pixel apart, several steps of depth, and the whole triangle of light is
under the wall for a frame. Mesa's software GPU made to place corners so lost it in 16
to 25 frames of 100, and it is the likeliest reason why the light on a wall flickered
at night on an Adreno 308.
So the Finisher brings each triangle of light nearer by what its depth changes over
such a move (`Nearer`), never by more than all of the triangle's, and where the cabin
or the mirror is drawn first not before the main view's nearest depth. It is the same as
moving the light a 16th of a pixel, so what stands before the wall is lit by it along
its edge at most, a pixel here and there.

The pool's oow is the light's depth over the camera's: above 1 where the light is behind
the camera, as it always is from the bumper, and as the lights of a car behind the player
are. The game held each corner's to 1 by itself. They all came out 1, the pool lay flat on
each triangle, and where the near plane cuts one its brightness went by the corner the
clipper's fan began at: now and then the road by the car flashed for a single frame. The
port's driver takes an oow over 1 as it is and fogs it as it does 1, so it is left alone
(`render::inverseWsHeld`), and the pool lies as the light throws it.

A police car's turning beacon lights the track by its corners, those within its beam. The
game's beam began 3.5 m from the car and turns 11 degrees a tick, so a corner little
further off than that was past the beam's near end for a single tick of each turn, and the
whole piece of wall or road that has it flashed for a frame: at an arrest by a wall, on
every turn. For the track the beam begins at 1 m now, as the cars' headlights' does
(`beaconDistances` in `native_track.cpp`), and the light on such a wall swells and fades as it
does further off. For the cars it still begins at 3.5 m: the beam gives a car, and the cabin,
its colour all at once, and one beside a police car would go bright and dark four times a
second.

### Rear-view mirror

In a single race the mirror is drawn as the main view is: the same draw
distance, the near track model, cars at full size, the sky with its clouds and
lightning, the cars' lights and their reflection on a wet road, the headlights'
light on the road, and the cars' shadows moved by the sun. The cars' chrome and
shine stay off in it: they would draw every car there twice. The original cut
all of that down for the mirror (a reach of 100 against 500, the far track
model, cars at 0.6 of their size, a flat sky). There is no menu option
(`nfs3hp_main.cpp`, `mirrorFollowsMain`, `mirrorAsMain`).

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
  shows the phone's address ("No network" without one, "No Wi-Fi" on mobile data
  alone, "No Wi-Fi access" while Android 17 keeps the game from it) and has the
  Network Mode: Modern Patch, its port 9803 and its races at 64 bits (see below),
  or Original, port 1030 and 24 bits (`NFS_NET_PORT`).

The game's own connection screen calls IPX "Local WiFi", and has the Network
Mode and the phone's address under its buttons: the port's version of
`MENUS/CONNECT.MNU` (`src/nfs3hp/menu_data.cpp`) and `src/nfs3hp/port_connect.cpp`.

A TCP/IP join that finds no game says so with the address and this phone's Network
Mode (`noGameAt`, `src/nfs3hp/native_frontend_connect.cpp`), for a host in the other
mode is on another port. The original closes the message of a failed join, as that of a
port it could not open, before it is seen.

Android sends an app's traffic over mobile data when the Wi-Fi has no internet, and a
machine on that Wi-Fi is not reached from there. The activity watches for such a Wi-Fi
(`NFS3Activity.watchWifi`), and a TCP connection to an address in its subnet is put on
it (`putOnWifi`, `src/lib/socket.cpp`). Nothing else is: not the process, not IPX.

Android 17 keeps an app from every address of its Wi-Fi until the player allows it. The
game asks when Connect Players opens (`NFS3Activity.onConnectPlayers`); in Android's
settings the permission is Nearby devices. Without it neither IPX nor TCP/IP reaches a
machine on the Wi-Fi. A race over the internet does not need it.

A race is lockstep: every machine simulates every car from the players'
inputs, so the port works the x87 as a PC does in a race (every player needs
the same precision, see below), and the game's
version is checked when a machine joins. The port reports nfs3.exe's own,
"27, 2.0" — the version resource the phone has no copy of, and the string the
Modern Patch keeps in its data. The network the game's code calls is the port's
`src/nfs3hp/os_net.cpp` (TCP, and IPX carried on UDP) over the phone's sockets
(`src/lib/socket.cpp`); `NFS_NET_TRACE=1` writes a
join into the log in debug mode (switch `net_trace`).

A TCP connection whose other end goes without a word -- a phone out of the
Wi-Fi's reach or switched off -- fails after about 15 seconds
(`Socket::setLiveness`), and the race ends as a lost session; by itself the
system would try on for many minutes. A packet that cannot be used -- a number
in it past its table, too few bytes, or come when none is awaited -- is dropped,
and the log says so once for each kind (`[NET] packet kind N refused`).

A car one machine does not have is sent to it before the race: its `carp.txt`
comes over the network and is put, with a placeholder model
(`fedata/plac/car.viv`), into the first free folder `P000`, `P001`... of
`gamedata/carmodel`. The game removes these folders when it starts, when it
comes back to its menus and when it quits: only `P000` to `P049`, and only one
with the `carp.txt` the transfer leaves loose in it, or an empty one. A car of the
player's own in a folder like `P911` stays. A car's text announced as larger than
1 MB is refused, and a received car that finds no place, or whose files could not
be written, ends the game with a message.

The car list (`loadCars`, `src/nfs3hp/native_load_cardb.cpp`) reads the folders of
`gamedata/carmodel` in a fixed order: the game's own cars, then the player's, then
those that came over the network, each by name. There is room for 48 cars of the
game and the player besides Knockout, 50 in all with received ones. A car past
that, or with the number (id) of one already listed, is left out, and a box at the
start names it. A car of the player's without texts in the game's language shows
its English ones and is read after the player's others. A car whose `car.viv`
is damaged, or lacks `car.fce`, `car00.tga` or `carp.txt`, is left out with a
`[CARS]` or `[VIV]` line in the log.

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
the time but in a TCP/IP race of the Modern Patch's Network Mode and its replay: 24
bits in the race as on a PC, and in the menus too, where the original had 64; a replay comes out the same to the bit whichever the menus and the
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
new race code has to follow the original there too. A replay of such a race runs at
64 bits as well: the port ends its `replay.rp3` with a mark of 8 bytes (`NFSP64`),
after all that the PC game reads. Every other replay, and one saved before the mark,
plays at 24 bits. When such a race or its replay ends the log says `[NET] 64-bit
race: N answers from the tape, N lost`; lost has to be 0, for a lost one was taken
from the double and the race may have parted from the PC's there.
`tools/check_x87.cpp` compares this arithmetic with a PC processor's own x87 on random
and edge values, to the bit; run it (the commands are at its top) before a change of
`include/game_extended.h` or `src/nfs3hp/game_extended.cpp` goes to a phone.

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
- a motion vector that points above or below the picture: it reads zeros there too
  (17 rows are kept before and after each frame, as far as a vector reaches);
- a coefficient past its block: the rest of that frame comes out wrong, and the
  next frame is decoded as usual;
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
played is the player's clock. The stream follows the device's true rate as the
game's sound finds it, with the movie playing too. At the end the player waits for
the sound to play out, but not for one that has stood still for 2 seconds. Each
turn of its waits with nothing to show sleeps a millisecond
(`MadPlayerHost::wait`), and 50 in the background; the original asked the clock
again at once. Debug mode's log says what each movie read and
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
  of the files on the device; mapped views of a file. A save is written beside the
  old file as `<name>.part`, brought to the disk and moved over it, so a kill or a
  full phone leaves the old one whole; the player is told once when a save fails
  (not for a car's tuning, `carspecs`, which fails silently as in the original), and
  the game goes on. Two exceptions: where the folder refuses the move, the file
  itself is written over; and `replay.rp3` after a race against a ghost has the
  ghost's record appended in place after that, as the original does.
- `os_system`: the objects the game holds by handle, the process (leaving, its
  name, command line and environment, the standard streams), memory pages,
  modules loaded by name, text (capitals, the code page, wide characters),
  message boxes, the debugger's log, the settings and the executable's version.
- `os_threads`: threads, locks and events. The game's threads share one context
  and hand it over whenever one waits. An event set wakes the threads that wait on
  it and no others. At the game's end the threads still left are
  waited for 3 seconds, then the process ends without them. It ends with its
  activity too, whatever ended that: a second SDL main in one process does not start.
- `os_time`: the game's millisecond clock, which stands still while the app is
  in the background (reading it never sleeps: a loop that waits on it does so
  itself), the date and time, and one-shot timers that call the game back, on
  a thread of the port's (`lib/timer.h`).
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
x86 is emulated, and nothing is generated any more. The port began as a static
recompilation (see Credits) -- nfs3.exe and its DLLs translated into C++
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
  format, the formats as they are, the GPU's filtering), with no Glide, no
  glide2x.dll and no DirectDraw under it. Triangles of one state are one draw
  whatever their texture on the page, the layer the vertex's own; the fragment
  shader is compiled in variants with only the blocks a batch needs (chroma key,
  alpha test, fog, the game's gamma, the hard edges of the track's cut-outs, and,
  for the smoke and the spray, a colour that is the triangle's own and not worked
  out at each pixel, but on an Adreno 3xx, where Mesa's compiler has that dearer by
  a third; what is blended and writes no depth gives alpha 0 where the
  alpha test cuts it, not a discard, which would cost the early depth test);
  opaque triangles under the normal blend are drawn with blending off, which
  gives the same colour and lets a tiled GPU drop what they hide; the track's
  cut-outs (leaves, fences, lattices: its 1555 textures with hidden texels, told
  by [0x5dd850], the track's texture file, not being 0 while they are made) are
  drawn with a hard edge at half the filtered alpha and without blending, where
  all corners are opaque and the depth is tested and written -- their soft edge
  blended with the sky and wrote the depth, and scenery sorted after them never
  filled it: a light outline that came and went as the camera turned --, and
  where every hidden texel is black the colour is divided by the alpha, or the
  edge would be dark; the fog's colour is the batch's own, so each half of a
  split screen has its own; an untextured triangle is drawn with a white texture
  of one texel, not looked up where a program without it will do (`NFS_WHITE`);
  the vertices go through a ring buffer written unsynchronised. A
  frame is one pass: the clear and the draws, then the blit to the window, which
  applies the picture sliders through a 256-point curve. A race's frame that the
  blit would only copy (Render Scale 1.00, the picture as large as the window or a
  few columns wider, the sliders neutral) is drawn straight to the window,
  turned over by the vertex shader (`ThrashRenderer::clearFrame`,
  `Renderer::windowTakesPicture`): a pass less over all of the screen, and all of
  it once less written to memory and read back. The menus, the loading screens
  and a paused race, whose picture may be drawn over, are blitted all the same.
  An Adreno 3xx has no time to spare for the blit, by estimate 2.5 to 5 ms of a
  60 Hz frame's 16.7 at 1280x800. Elsewhere the frames go so unless they come
  slower for it: the picture's texture is also one buffer more between the GPU and
  the display, and without it a GPU that takes longer than a refresh for a frame
  may wait for the window's next buffer instead of drawing ahead. So a GPU that is
  behind the display has its frames copied for four seconds, and for as long as it
  is behind and half a minute at least if they came closer together
  (`Renderer::judgeDirect`); else the window has them again. The window is asked
  for with a depth buffer of 24 bits for it, and where there is none such, every
  frame is copied. An Adreno 3xx, and any GPU at Shading Low (see Widescreen
  races), works the colours out in half precision (`NFS_HALF` in the fragment
  shader),
  which Mesa's driver for it found faster to write than whole: a level of 255 off
  here and there, seldom two; what the alpha test compares stays whole, so that the same
  pixels are cut. A picture made for the
  window is shown pixel for pixel: its width is a multiple of 8, so on a
  2340x1080 screen two columns are cut at each side. Each corner's w is the
  game's own 1/oow, so the GPU interpolates the texture coordinates in
  perspective and the fragment shader samples them as they come (a coordinate
  worked out in the shader is a dependent fetch, slow on an Adreno 3xx); the
  colour still steps across the screen as the Voodoo's did, sent out times w and
  taken back times `gl_FragCoord.w`; the fog is interpolated in perspective,
  along the depth, as the Voodoo2 looked it up at each pixel by its w. Shading
  Low has the colour of all that does not go by an alpha in perspective too
  (`NFS_SURFACE`), which costs it nothing, and has the fog's part mixed at the
  corners: a third less for a pixel of the road in the fog. Within a polygon near
  the camera the shading is then a few levels of 255 from the Voodoo's, more
  where its corners differ much; along the sides that polygons share it is the
  same. The clippers work out a new corner's colour by the surface for it
  (`ThrashRenderer::surfaceColors`), or a polygon would change its shading as the
  edge of the picture cuts it. The
  chroma key's four-texel filter takes level 0 straight away when a texture has
  no other level, which is every texture the game makes. From Android 12 on the
  swap interval drops to 0 while the GPU cannot keep to the display's refresh and
  returns to 1 when it can (`Renderer::followSwapWait`); the surface the window
  gets after a return from the background is given the one in force. The Android
  game is linked with ThinLTO, `-ffp-contract=off` kept through the link. The
  Finisher works out a draw's fog in one go, sixteen corners at a time in NEON
  (eight on armeabi-v7a), and a fog table of no fog is skipped; the track's
  vertices, an object's corners with their clip codes (0x4bf4c0) and the vector
  turn (0x4e03b0) go four at a time, the test which facets of a car's part face
  the eye eight at a time. Each is the same IEEE operations in the same order, or
  gives the same numbers by another way; `NFS_EXACT_CHECK` works most of them out
  the plain way as well and compares. A polygon over the screen's edge is cut
  four numbers at a time
  (`clipPolygonNeon`). Leaving one of the game's locks hands the context over
  only when a thread waits for it. The Finisher also plans each draw
  (`DrawPlan`): of what compares its depth, nearly all of a race, the opaque
  batches go first, all of one state together, for the nearest is seen whichever
  is drawn first (a polygon laid on another, corner on corner, still comes after
  it, a quad on two triangles too), the cars before the track, so that the road
  they hide is not coloured; then the sky, which the game draws first, only
  where the depth is still the clear's (a split screen is planned a view at a time, for each has its
  sky); then what is blended, in the game's order, a batch with the last of its
  state when nothing blended drawn since lies on the same place. A race's frame
  with the mirror and the instruments is some 40 calls to the GPU for the game's
  500 batches, with over a third fewer pixels coloured. The lines on the road
  are so blended with the road; where one reached over a piece the game draws
  later, it was blended with the sky, a light speck. A triangle or a quad whose
  corners are all under the alpha test's 16 of 255 is not drawn (`cutWhole`),
  for no pixel of it could pass; the two there are most of -- the haze of a
  clear sky's dome, a dull car's glare -- are left out where they are made. What
  is blended and leaves no depth is drawn only where its texture shows: the
  stars are some fifty lit texels of 4096, laid over all of the sky, the
  headlights' light is a spot, laid on whole pieces of the road, and seven
  eighths of the pixels they coloured at night were under the test. The Finisher
  finds the lit parts of a texture as it comes, and its triangles are drawn as
  their pieces over them (`Trimmer`), all of a texture's in a view or none, or
  the sides they share would no longer meet; the new corners' colours are bytes
  again, so that a pixel may be 1 to 3 of 255 off, or, at the very edge of what
  the test takes, up to its 16. What does leave its depth but faces the eye, the
  sprites added to the picture above all, has one all over: round things on
  squares, about half of them under the test, which an Adreno 3xx is given
  without their corners (`Trimmer::round`). The smoke's and the spray's own
  depth would cost them the early depth test, and half of a cloud can lie under
  the road or behind a hill: they are drawn without it, and it is left after them
  only on the few places where something drawn later lies behind them, a drop of
  rain (`EarlyDepth`). The light comes a little nearer than
  it lies, by what its depth changes over as much of a pixel as the GPU may move
  a corner, or it would dip under the road or the wall it lies on (`Nearer`, see
  Projected headlights). The track's cut-outs go nearest first, the game's order turned round: a pixel of theirs is whole or nothing,
  so the depth alone decides which is seen (where two lie at one depth, a pixel
  here and there takes the other's colour; where one lies on another corner on
  corner, all of them, and those keep their order). One drawn after the headlights'
  light on the road, on the same place, keeps its turn: that light is added a
  step nearer than it lies, and would light the foot of a post that stands in
  it. An Adreno 3xx tests no depth before a program that cuts pixels away, and
  half of what the cut-outs coloured lay behind nearer ones: large triangles
  that are mostly so are drawn after the sky instead, blended by an alpha of 1
  or 0 and leaving no depth (`takeHidden`), where nothing drawn later can lie
  behind them. The cabin, which the game draws last over the whole view, is
  drawn by the parts of its tiles that show (`port::driver::drawTile`), found in
  blocks of 4 x 4 texels once, when a tile's texture is made. The parts opaque
  all over go to the GPU before everything else, at a depth in front of the main
  view's: the road under the dashboard is never coloured. While something not
  wholly behind them or in front of them lies over them, the countdown's letters
  say, they go where the game has them. The rear-view mirror goes before even
  those, its sky behind its scene (`mirrorOf`): all it draws is nearer than the
  main view, whose sky and road are so never coloured under it, and what the
  game draws between the two and without a depth, the instruments, compares the
  dashboard's to stay under it. A car goes to the renderer by its parts
  (`ModelPart`, `submitPartsOf` in `native_vertices.cpp`): their polygons'
  corners, numbered when the model is loaded, are each put down once and drawn
  through their indices (`ThrashRenderer::openRun`). A block of the track whose
  road is all off the screen is left out before its vertices are turned
  (`blockOffScreen`, `native_track.cpp`). What the game sees of the driver stays
  in voodoo2a's data, where the game patches its mode table; its records come
  from voodoo2a's own heap. It draws as voodoo2a did: Glide's triangles, its
  lines as four triangles, trilinear mipmapping's two passes. The port's own
  features are in it: the 4:3 fit of the loading screen, the dialog emblem's
  narrowing, the Screen Size shapes and Render Scale resolution, full-colour
  textures. softtria, the software renderer, is not part of the port.
- The polygon lists are drawn by the game's thread as it makes them, or, once a
  frame's work takes three quarters of a frame's time, on a thread of their own,
  NFSLists (`port_lists.h`, `port_lists.cpp`), until it is back under half: the
  game then leaves each list there and goes on with the next, and what it
  changes or draws itself in between -- render states, the clip, single
  triangles, quads and lines -- waits its turn among them. A call the game needs
  the answer to, a frame's end and a view pass's start wait until all is drawn;
  the thread that waits draws what is left itself. While the game's thread waits
  for the GL thread anyway, because the GPU or the display holds the frames up,
  it draws the lists itself however long its work takes; from NFSLists it takes
  them back once the wait has room for that thread's work (`lists::frameDone`).
- A frame of the race goes to the GL thread as soon as it is drawn, not as the
  next one begins, as in 1998: that is up to a frame's time less between the
  player's hand and the picture. Only where the lists have their own thread and
  the game's no time to spare are the last of them drawn while it runs the next
  ticks; the frame then goes out when no tick is due, or as the next one begins
  (`raceloop::frameShown`).
- The threads a frame is made on -- the game's own, the GL thread, the
  Finisher, NFSLists -- and the sound's run one step above the others, and
  Android's performance hint has those of the frame (`lib/drawthreads.h`).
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
  for the filter's rounding, comes to 4064 or less, just under 16 x 255 (15 or less for a
  texture not worked out); fading as it grows, it is the particle at its
  largest. A square of 32 x 32 pixels or more is drawn as the part of it inside
  its texture's outline, three quads (`trimmedParticle`): an octagon by x, y,
  x + y and x - y, an eighth of a texel at most outside the place where the
  bilinear filter gives more than an alpha -- the highest that the square's own
  alpha makes invisible -- which `port::driver::spriteOutline` works out when it
  is first asked for, for textures of 64 or less a side, and keeps. Outside it no
  pixel passes the alpha test; at its sides the GPU steps the texture and the
  colour from other corners, and one pixel in a thousand or two comes out a step
  or a few of 255 away. A new particle looks for its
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
  (`port_sound_*.cpp`, `native_snd_*.cpp`). The phone's output may go away: a
  stream that died in the background, or gives no callback for 3 seconds, is built
  again, and if none can be opened that is tried twice a second
  (`android/app/jni/SDL_aaudio.c`). Meanwhile the sound's clock stands still, so
  the music's fade is waited for at most 3 seconds. How far ahead the stream is
  kept starts at two of the device's buffers (20 ms at least) and is raised when
  the device runs dry; after 10 seconds without a dry run it goes down again, for
  as long as the stream still holds one buffer and 5 ms to spare, so that one hitch
  does not leave the sound behind the picture (`lowerAhead`). A phone that runs dry
  again within a minute of that has the 10 seconds doubled, up to 80. A tune whose
  index or `.mus`
  is missing or empty is not started and the race goes on without music; one cut
  short falls silent where it ends; the sounds of an empty `.bnk` are left out.
  Debug mode's log names the file.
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
  (`native_load_saves.cpp`). `config.dat` is saved in the menus too, half a second
  after the last change, since an app swiped away never leaves them -- but not while
  connected to a network game, nor while a dialog is up or an item is being edited --
  and in the pause menu the same way, at once on its first screen;
  a `records.dat` that is cut short counts as none.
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
  dialogs (`port_dialogs.cpp`). A row whose list the game has not got, as menu
  files of another version name them (`rearcamera`, `mirrorlevel`, `fog`,
  `hudtypesingle`, `hudtypesplit`), is hidden, and a line of a `.mnu` that is
  neither a section nor `key = value` is skipped, each with a line in the log;
  the original stands still at both until a key comes. The menus' state stays in the game's memory,
  where the race reads it (`native_frontend.h` lays out a screen and an
  item). Their arithmetic is the game's single precision
  (`fe::FloatMath`), so a box in a race's pause screens lands where the
  game puts it, to the pixel.
- The port's system services (see The port's system services): `os_*.cpp`.

## Building

### Android

Requires Android SDK with **NDK 28.2.13676358**, build-tools 36.0.0, compileSdk
37, and a JDK (Android Studio's bundled JBR works). The app is arm64-v8a and armeabi-v7a (the second with `-fmax-type-align=1`: 32-bit
ARM faults on a float at an unaligned address, where the game keeps some), minSdk 26, so it installs on Android 8.0 and later. The floor is `java.nio.file`,
which the launcher reads and writes the game's files with; every platform call
above 26 is behind a version check with a fallback.

SDL3 is built from source on Android and is not vendored here — clone it first:

```bash
git clone --depth 1 --branch release-3.4.2 https://github.com/libsdl-org/SDL third_party/SDL
```

One of its files is replaced: SDL's AAudio code is compiled from
`android/app/jni/SDL_aaudio.c`, a copy of 3.4.2's file with the port's changes
(marked "The port's:"), and `third_party/SDL` stays as it was cloned. With a later
SDL the copy has to be made anew; CMake stops if SDL's own file is not found.

Then build:

```bash
cd android
./gradlew assembleRelease
```

The APK lands in `android/app/build/outputs/apk/release/` unsigned: align it
with `zipalign -p 4` and sign it with `apksigner` and the key in `APK/` (git leaves that
folder out: a clone needs a key of its own). For a build that leaves this machine, then run
`python tools/keep_symbols.py APK/<file>.apk`: it keeps the unstripped
libraries, R8's map of the Java code, the commit and the changes since it in
`APK/symbols/`, so that a crash report from that build can still be read later.
Testing needs no other build: the launcher's Advanced screen opens the log and the
diagnostic switches.

R8 leaves out the Java and Kotlin code and the resources nothing reaches. It cannot
see what native code finds by name, so `android/app/proguard-rules.pro` keeps
`NFS3Activity` and SDL's classes whole: a method native code is to call belongs in
one of them, or gets a rule there. Nothing is renamed.

On Windows `android/build.bat` runs the same command from any folder; a machine whose
`JAVA_HOME` or `ANDROID_HOME` are not the ones to build with sets them in
`android/local.bat`, which git leaves alone. CMake warns if `third_party/SDL` is at
another commit than the port's, and Gradle's own download is checked by its sum
(`gradle-wrapper.properties`).

### CMake options

| Option | Default | Description |
|---|---|---|
| `NFS_TRACE_MSG` | `OFF` | Traces the window's events and the game's timers. Very verbose. |
| `NFS2_ASSERT_TRAP` | `OFF` | Unsupported-path asserts break into the debugger instead of logging. |
| `NFS_MEMORY_CHECK` | `OFF` | Logs what still reaches the settings block and the constants by address (see The data map). For a check build only. |
| `NFS_THINLTO` | `ON` | Links the Android game with ThinLTO. |
| `NFS_PROFILE_RECORD` | `OFF` | Makes the Android game record the profile its ABI is optimised by (see below). `build.bat -PrecordProfile` sets it. |

### The profile

The Android game is compiled with a profile of its ABI, `tools/profile/arm64-v8a.profdata`
or `tools/profile/armeabi-v7a.profdata`: how often its branches and calls were
taken in recorded races, each ABI's in a build of its own, for the one's does not
fit the other's code. The races were run in an emulator, as it is the counts that
matter and not the time: the replays of a race by day, of one at night with the
police and of a split-screen one in the rain, from behind the car and from the
cabin, with the instruments and the mirror; and three driven as they went, by day,
at night with the police and in the rain. The compiler inlines and lays out the
code by it, which takes some 8 % off the processor's work; the arithmetic is the
same, and the replays match to the bit. Code changed since is compiled as
without a profile, so it need not be made anew for each change, but is worth it
after one to what a race runs most, and before a release that changed much.

What was new or changed in 0.94 has its counts from four made-up races -- by day,
at night with the police in the rain, split-screen, and from behind the car -- of
the same code run on a PC under an emulated ARM processor, weighted to as many
frames as the recorded races have; all other functions keep the recorded ones.
On arm64 the code is also put in the order that suits a Cortex-A53, an old phone's
core (`-mtune`, `CMakeLists.txt`). To record both ABIs anew:

1. `build.bat -PrecordProfile`, sign and install it, on a phone of either ABI. It
   counts all it runs: not for playing.
2. `python tools/replay_run.py out.bin --replay <recording>.rp3 --extra replay_fast`
   for each recording, and after each pull `logs/game.profraw` from the game's
   folder, which it writes at the replay's end (`replay_trace.cpp`).
3. The NDK's `llvm-profdata merge -o tools/profile/<abi>.profdata *.profraw`,
   then the ordinary build. `llvm-profdata show --all-functions` of the old and of a
   new one lists each function with its code's sum: where the two differ, the old
   profile no longer fits.

## Environment variables

Read once at startup. On Android the launcher sets `NFS_ORIENTATION`,
`NFS_FPS_CAP`, `NFS_SHOW_FPS`, `NFS_GAMMA`, `NFS_BRIGHTNESS`, `NFS_CONTRAST`,
`NFS_NET_PORT`, `NFS_PAD_RUMBLE` and one variable per pad button from the
player's settings, `NFS_AUDIO_RATE`, `NFS_TOUCH_SLOP` and `NFS_PIXELS_PER_MM` from the
phone, and `NFS_LOG` and `NFS_VERSION`. In debug mode it also sets those of the switches
that are on. The rest keep their defaults.

| Variable | Default | Description |
|---|---|---|
| `NFS_FPS_CAP` | `64` | The frame rate mode: `64` Normal, a frame for each of the race's 64 ticks a second, kept by the clock, and on a slower display drawn between the ticks; `0` Unlimited, a frame for every refresh of the display, the race drawn between its ticks (`port_frames`). Between ticks a pass of the race loop that ran nothing and drew nothing sleeps a millisecond, where the PC's loop went straight round asking the clock; spinning kept the phone's biggest core busy and warm. |
| `NFS_SHOW_FPS` | off | `1` (Advanced, **Show FPS**, with debug mode or without; launch extra `show_fps`) the frames that reached the screen in the last second, on a small plate at the window's upper edge, in the middle (`lib/fpscounter.h`, `Renderer::drawFps`). Counted after the swap, menus and movies too, so a single hitch does not show; the time in the background is left out. One small draw in the final blit's pass, its texture written when the number changes; off, a test of a flag. |
| `NFS_GAMMA`, `NFS_BRIGHTNESS`, `NFS_CONTRAST` | `1.0`, `0`, `1.0` | Applied to the finished frame in the final blit, so menus and movies are covered as well as a race. Where they start; Advanced Graphics moves them from there. At all three neutral the blit is a plain copy, without the per-pixel `pow`. |
| `NFS_ORIENTATION` | unset | `auto` allows both landscape directions as the rotation lock allows; anything else pins one. Must be set before `SDL_Init`. |
| `NFS_LOG` | on | `0` (debug mode off, the launcher's Advanced screen) writes nothing to the log: log priority critical, and SDL's direct Android logging held back (`android/app/jni/sdl_quiet.h`); the crash records in `logs/crash.txt` are kept either way. With debug mode off the launcher sets none of the diagnostic variables. |
| `NFS_NET_PORT` | `9803` | TCP port of network races, as the Modern Patch has it, and with it the Network Mode: any but `1030`, the original's, is the Modern Patch's, whose races are at 64 bits. |
| `NFS_NET_TRACE` | off | `1` (extra `net_trace`) writes a network race into the log: EA's comm library events and packet sends (`[COMM]`), up to 400 calls per socket instead of 16 (`[NET]`). For finding where two machines stop on the way into a race. In debug mode, with this or without, the calls after those are summed in a `[NET]` line every five seconds: packets and bytes each way, failed calls, and in a race the longest gap between a machine's input packets and the share of gaps over 45 ms. |
| `NFS_TICK_TRACE`, `NFS_INPUT_TRACE`, `NFS_POINTER_TRACE` | off | `1` (debug mode, Traces: `trace_ticks`, `trace_input`, `trace_pointer`) logs the game's clock, what player one drives with, and the cursor. |
| `NFS_TRACE_API` | off | `1` (debug mode, Traces: `trace_api`) logs the calls to the port's system services (`[API]`). Very heavy. |
| `NFS_ARENA_MAP` | off | `1` (debug mode, Traces: `arena_map`), see The data map. |
| `NFS_TIME_SCALE` | `1` | The game's time runs this many times as fast (debug mode, Traces: `replay_fast`, 8). |
| `NFS_REPLAY_TRACE` | off | `1` (debug mode, Traces: `replay_trace`) every car at every physics step to `logs/trace-*.bin` (see Comparing builds by a replay). |
| `NFS_AUTO_REPLAY` | off | `1` (debug mode, launch extra `auto_replay`) no movies, and from the first menu straight into the replay in `replay.rp3`. |
| `NFS_RENDER_TRACE` | off | `1` (debug mode, Traces: `trace_render`) a `[RENDER]` line every three seconds: the frames a second, the longest frame and how many took over 25 ms; the GL thread's milliseconds a frame for the scene, the present, the wait in the swap, texture uploads, the 2D frame and the wait for the finisher's thread, then the thread's CPU time in all and of the scene, and how long it stood ready with no core free, and how often the vertex or the index ring came round to what the GPU had not read yet and was given new storage, and how long that took -- an Adreno 3xx or 5xx waits for the GPU inside the scene, and there the scene's time less its CPU time is the waiting; the GPU's own milliseconds for the scene and the present by timer queries where the driver has `GL_EXT_disjoint_timer_query`, taken in one frame of eleven so that the asking does not slow the rest, with how long a frame took with the GPU asked and without (far apart, the driver makes the asking dear); and the passes, clears, draws and textures uploaded a frame. Once at the start, the GPU's name and whether it has timer queries (`src/lib/rendertrace.cpp`). Each line also has the GPU's clock and load where the kernel lets the app read them (a Samsung's Mali, an Adreno), and the share of triangles drawn solid -- opaque under the normal blend, drawn with blending off, which lets a tiled GPU drop what they hide. The `[FRAMES]` line, there in debug mode without this too, has the frames a second and how many milliseconds of each waited for the frame clock; with this on it also has the game thread's milliseconds a frame, less its waits for the GL thread, the frame clock and the race's next tick, its CPU time and its own wait for a core. The `[RENDER]` line ends with why the draws are cut: for each state a draw changes from the one before (page, format, wrap, depth, blend, solid, cull, chroma, scissor, gamma) or the first of a pass, how many draws a frame it cut; "full page" is the part of "page" that went to another page of the same shape, the first being full. Each texture page made has a line of its own. The GPU clock is read in the unit its file has (kHz on a Mali, MHz in a Qualcomm's `/sys/kernel/gpu/gpu_clock`, Hz in kgsl). |
| `NFS_EXACT_CHECK` | unset | `1` (debug mode, Traces: `check_exact`) works out what the NEON paths do four at a time -- the Finisher's fog, the track's vertices, the vector turn (0x4e03b0), an object's vertices (0x4bf4c0), the corners of a car's parts, the sun's light on a car and the place of its shine -- the plain way too and logs `[EXACT]` lines: a count every 200000 and each power-of-two difference. For a check run only. |
| `NFS_FUNC_LOG` | off | `1` (debug mode, switch `live_counter`) samples which functions run, to `functions.bin` (see Live functions log). |
| `NFS_AUDIO_RATE` | unset | The output's own sample rate. The game mixes at 22050 Hz and SDL converts to this; a device opened at any other rate is resampled by Android, off its low-latency path. Unset, the device opens at SDL's default. Some phones' drivers say one rate and play another (48000 said, 44100 played), which puts every sound off pitch: the device's frames taken are measured against the clock as the port starts, where only this mix-up is believed and answered by its exact ratio (`finishProbe`), and in a race, where two 4-second windows in a row agreeing on any rate more than 2% off set the stream to it (`native_sound.cpp`, `rateCheck`). |
| `NFS_AUDIO_FRAMES` | unset | For measuring only (debug mode, launch extra `--ei audio_frames 480`): the output's buffer in its own frames, 64 to 4096; 480 is 10 ms at 48000 Hz. The sound is then kept two of these buffers ahead, without the usual least of 20 ms. The log's `[SND] ... ran dry` lines show whether the phone keeps up. Unset, SDL takes 20 ms on Android. |
| `NFS_CULL` | unset | `0`, `1` or `2` in place of the game's own culling, for a test. |
| `NFS_VERSION` | unset | The app's version, for the log and `crash.txt`. |
| `NFS_PAD_RUMBLE` | on | `0`: the pads do not vibrate (Force Feedback is Off or Phone). |
| `NFS_TOUCH_SLOP`, `NFS_PIXELS_PER_MM` | `24`, `16` | The phone's touch slop in pixels and its pixels per millimetre, for a finger in the menus. |
| `NFS_TOUCH_SCRIPT` | unset | Not on Android: taps and keys at set times, `ms@x,y` or `ms@key:Name`, separated by `;`. |
| `NFS_GAMEPAD1_SOUTH` etc. | built-in defaults | What a pad button does, as `NFS_GAMEPAD<n>_<BUTTON>`: `race:` and one of its player's controls (`race:steer_left`, `race:accelerate`, `race:handbrake`; `s_functions` in `gamepad.cpp`), an SDL key name (`Up`, `Return`), or empty for nothing. `_UI` after it is the same button in the menus. `LEFT_TRIGGER` and `RIGHT_TRIGGER` are the triggers read as buttons, `STICK_LEFT` and `STICK_RIGHT` the left stick pushed to one side: they count only where the game has a key there. |

## Credits

- [motor-dev/nfs-recompiled](https://github.com/motor-dev/nfs-recompiled) — the
  recompilation this port started from.
- [libsdl-org/SDL](https://github.com/libsdl-org/SDL) — SDL3, zlib licence.
- [americusmaximus/AZHP](https://github.com/americusmaximus/AZHP) — AutoZone Hot
  Pursuit, MIT licence.
- [melroy89/nfs3-re](https://github.com/melroy89/nfs3-re) — notes on the Modern
  Patch's executable, Apache 2.0 licence: a reference for its x87 precision and
  for a few function names.

Need for Speed III: Hot Pursuit is the property of Electronic Arts. This
repository contains no game content — no tracks, cars, audio or video. Those you
bring from your own disc.
