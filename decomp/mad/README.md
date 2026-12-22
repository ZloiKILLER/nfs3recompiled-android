# NFS3's video: the MAD decoder and the player

The films of Need for Speed III (`fedata\movies\titleav.mad`, `demoav1..3.mad`): the MAD
decoder and the `showmad` player, rewritten in C99 from the machine code of `nfs3.exe` and
checked against it bit for bit. The port builds them with the game (`CMakeLists.txt`) and calls
them from `src/nfs3hp/native_movie.cpp`; a frame goes to the screen through OpenGL, and the port
has no need of the original's software output.

| File | What |
|---|---|
| `src/mad_decoder.c/.h` | The MAD decoder: codes, coefficients, the inverse DCT (AAN), prediction, writing the rows. 13 functions |
| `src/mad_player.c/.h` | The `showmad` player, the `initrender` frame queue, the clock, the `sub_4960e0` wrapper. 13 functions |
| `src/mad_tables.h` | Tables and constants from `nfs3.exe` |

## Map of the functions

| Address | EA's name | C | What it does |
|---|---|---|---|
| `sub_4960e0` | — | `mad_play_movie` | `fedata\movies\` + the name; `-nomovie`; sound and music paused; the mode by the CPU's clock |
| `sub_495bc0` | `showmad` | `mad_player_play` | The player: stream, preloading, sound, main loop, skipping, the end |
| `sub_4957a0` | `initrender` | `mad_queue_open` | 6 frame buffers, the display opened |
| `sub_495860` | | `mad_queue_close` | The buffers freed, the display closed |
| `sub_495890` | | `mad_queue_free_buffer` | A free buffer or NULL |
| `sub_4958c0` | | `mad_queue_put` | Into the queue by time |
| `sub_495920` | | `mad_queue_show` | The last frame that is due shown, late ones dropped |
| `sub_495a10` | | `mad_clock_start` | The clock from `GetTickCount` |
| `sub_495a50` | | `mad_clock_now` | The time, pulled towards the sound (a 7/8 filter, a jump above 264 ms) |
| `sub_495b10` | | `mad_check_key` | Any key stops it |
| `sub_495b30` | | `mad_drain_channel` | Sound chunks thrown away if there is no sound |
| `sub_495b60` | | `mad_next_video_chunk` | The next MADk/MADm/MADe, other chunks passed over |
| `sub_4f30d0` | | `mad_build_tables` | The tables of codes, clamping and vectors |
| `sub_4f3350` | | `mad_skip_bits` | n bits skipped |
| `sub_4f33b0` | | `mad_read_small` | A motion vector / brightness shift, −16..16 |
| `sub_4f33e0` | | `mad_fill_dc` | A block of DC alone |
| `sub_4f3420` | | `mad_predict_luma` | 8x8 luma from the reference frame, half a pixel |
| `sub_4f34f0` | | `mad_predict_chroma` | 8x8 chroma from the reference frame |
| `sub_4f3560` | | `mad_begin_frame` | A frame's start: the bits, the dequantisation matrix |
| `sub_4f3600` | | `mad_decode_macroblock` | A 16x16 macroblock |
| `sub_510e48` | | `mad_decode_block` | A block's coefficients |
| `sub_510cbd` | | `mad_idct` | The 8x8 inverse DCT |
| `sub_510a50` / `sub_510bb3` | | `mad_idct_row` / `mad_idct_col` | Its passes (partly on the x87) |
| `sub_510ff8` | | `mad_put_row` | A row of 16 pixels into packed YUV |

## Formats

**A video chunk** in EA's stream:
`+0x00` the tag `MADk` (a key frame) / `MADm` (a difference frame) / `MADe` (a difference frame
nothing is predicted from, so the player may drop it); `+0x0c` the frame's duration, ms in 16.16;
`+0x10`/`+0x12` width/height (int16); `+0x15` the quantiser; `+0x18` the bit stream.

**The bit stream**: 16-bit little-endian words, the highest bit first. A macroblock in a
difference frame: `00` — all of it coded; `1` + a vector — all of it predicted; `01` + 6 bits of
mask + a vector — block by block. Coefficients: DC 8 bits, MPEG-1 codes (B.14), the escape
`000001` + level:10 + run:6, the block's end `10`. The scan order is a transposed zigzag.

**The decoder's output** is not RGB but packed YUV 4:2:2, 32 bits for two pixels, the bytes
`Cr, Cb, Y of the right one, Y of the left one`, each component 7 bits (0..127).

## What the player calls outside itself

In C all of these are fields of `MadPlayerHost` / `MadMovieHost`, one for each of the original's
calls. `MadPlayerHost::wait` is the port's own: a moment slept each time round a loop that has
nothing to show yet, where the original asked the clock again at once.

| Address | What | Arguments in the original |
|---|---|---|
| `sub_4e1620` / `sub_4e1890` | EA's memory, `reservememadr` / `purgememadr` (`cmn\memstd.c`) | the size; the block |
| `sub_4cfa80` | Create an EA stream | (2, 2, 2, buffer, 0x100000) |
| `sub_4cfe70` | A channel for the sound chunks `SC..` | (stream, 2, 0xffff, 'SC') |
| `sub_4cfca0` | A stream's setting | (stream, 1, 2) |
| `sub_4cfef0` | Open a file in a stream | (stream, path, 0, 0) → file |
| `sub_4d0300` / `sub_4d03c0` | The next chunk / give a chunk back | the channel; the channel, the chunk |
| `sub_4d04c0` / `sub_4d0460` | Has the stream ended? / how many chunks are waiting | the channel |
| `sub_4cfd30` | Close a stream | the stream |
| `sub_4e9b20` | `SNDplaysetdef` (`cmn\splysdef.c`) | (parameters, 0x1e) |
| `sub_4f3a10` / `sub_4f3a60` | A sound stream's memory / create it | (1); (channel, parameters, 1, 0x1e, memory, size) |
| `sub_4f3a80` | Start the sound | (player, 0, file) → a handle or <0 |
| `sub_4f2f50` | `SNDSTRM_requeststatus` (`cmn\sstrstat.c`) | [0] = 3 — played to the end, [1] — ms played |
| `sub_4f43c0` | Stop the sound and free it | the player |
| `sub_4f2790` | `GetTickCount` | — |
| `sub_4e7630` | Pump the messages | (0) |
| `sub_4df340` | The display's mode (`[0x8ca2d4]`), 2 is software | — |
| `sub_451960` | Whether a key is down (`GetAsyncKeyState`) | (1) |
| `sub_4df1f0` / `sub_4df2b0` / `sub_4df310` | Open the display / show a frame / close it | (x, y, w, h, mode, 1); the frame; — |
| `sub_4e0e60` | Is there a file? | the path |
| `sub_4f0240` | Clear the input queue | — |
| `sub_4d5d30` / `sub_4d5d70` | Pause / resume the game's sound | — |
| `sub_410aa0` / `sub_410330` | Stop / start the music | — |

A film's sound is decoded by EA's packet player inside `nfs3.exe`; `eacsnd.dll` is only a layer
over DirectSound (`iSNDdirect*`).

## Found along the way

- **Films always use the software output**: the player opens the display with the flag 1, and the
  path through a DirectDraw overlay is not used. Mode 1/2/3 goes by the CPU's clock (<133 MHz,
  <200 MHz, above); the port reports 2 GHz, so in the port it is mode 3, full 2x interpolation.
- **MADe frames are almost always dropped**: in the software mode the player sets the skip flag
  itself, so after the preloading (up to 6 frames) MADe are not decoded. On a PC the films ran at
  a reduced frame rate, and a native player can show them more smoothly than the original.
- **The original's bug**: in the clamping table the value 127 is not filled in and gives 0, so
  the brightest sample turns black. Kept as it is.
- **x87**: the inverse DCT rounds through the "magic number" 1.5·2⁵², and the result depends on
  the x87's precision. The C code computes in `double` = 53 bits, as the port's emulator did.
  Before the first race the game does `fninit` (64 bits), so on a PC the films after a race run
  at 64 bits; no difference was found in the pixels.

## Where the C code departs from the original on purpose

Only where the original corrupts memory or reads garbage; on valid data the behaviour is the
same:

- `mad_decode_block`: on a damaged stream the original writes coefficients past the block, by the
  garbage after the scan table. Here it is the `overflow` flag and an exit from the block; the
  flag is cleared at each frame's start.
- `mad_queue_open`: a damaged film's motion vectors at the picture's edge point outside the frame.
  A vector is 16 pixels at most each way, so 17 rows of zeros kept before and after each frame
  hold whatever it reads.
- `mad_player_play`: if a film does not start with a key frame, the original reads the reference
  frame through an uninitialised pointer. Here the frame itself is taken.
- Little-endian only (x86, arm64): the decoder, like the original, addresses bytes inside 32-bit
  words.
- Build without FMA (`-ffp-contract=off`): otherwise the inverse DCT can differ from the original
  in the integer part (35 such cases were found).
