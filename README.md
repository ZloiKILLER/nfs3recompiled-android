# NFS III: Hot Pursuit — Android

Need for Speed III: Hot Pursuit, the 1998 PC game, running natively on Android
phones.

Not a recompile anymore. The game is C++ that runs on the phone's own processor,
with no x86 emulated: it started as a static recompilation of the original
Windows executable
([motor-dev/nfs-recompiled](https://github.com/motor-dev/nfs-recompiled)) and
was rewritten from there into the port's own code. What it asked of Windows
and DirectX is answered on SDL3 and OpenGL ES, and its 3dfx driver is
rewritten to draw with OpenGL ES itself. This
project makes it a phone game: a launcher, touch controls, two
gamepads with split screen, vibration, widescreen races at up to the
display's full refresh rate, and full-colour textures.

Network races work: phone with phone over Wi-Fi (IPX or TCP/IP), and phone
with a PC over TCP/IP, as host or client.

Racing online against PC players on the Modern Patch works, and the race stays
in sync. On the TCP/IP connection screen, set Network Mode to:

- **Modern Patch** (port 9803) for a PC with the Modern Patch 1.6.0 or newer;
- **Original** (port 1030) for a PC with the original game.

Everyone in a race needs the same mode and the same car files: a car mod on one
side only puts the race out of sync. In Modern Patch mode, all phones need
version 0.88 or newer.

The game's data comes from your own disc: its folders, a ZIP of them, or an
image of the disc (ISO or BIN/CUE), which the launcher reads directly.

<img src="screenshots/title.jpg" alt="the title screen" width="49%">
<img src="screenshots/car-select.jpg" alt="choosing a car" width="49%">
<img src="screenshots/multiplayer.jpg" alt="two phones in a network race lobby" width="49%">
<img src="screenshots/race-widescreen.jpg" alt="a widescreen race" width="49%">
<img src="screenshots/race-touch.jpg" alt="racing on the touch controls" width="49%">
<img src="screenshots/pause-menu.jpg" alt="the pause menu over a race" width="49%">
<img src="screenshots/split-screen.jpg" alt="split screen for two players" width="49%">
<img src="screenshots/race-snow.jpg" alt="a snow track with the touch controls" width="49%">


## Playing

You need:

- a device with Android 8.0 or newer, ARMv7 and ARMv8 CPU, and OpenGL ES 3.0 graphics;
- the game's data from your own copy: the original ISO or BIN\CUE dump, or the `FEDATA` and `GAMEDATA` folders of
  the 1998 retail disc.

1. Copy image or both FEDATA and GAMEDATA folders to the phone, for example to `/sdcard/YOUR_FOLDER`.
2. Install the app, open it and import that folder, or the image's `.iso` or
   `.bin`.
3. Play.

How it works, building it, and every setting: [TECHNICAL.md](TECHNICAL.md).

Need for Speed III: Hot Pursuit is the property of Electronic Arts. This
repository contains no game content.
