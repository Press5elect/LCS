# PS5_GTALCS

A loader that runs the Android release of the game (package `com.rockstargames.gtalcs`,
version 2.4) natively on a jailbroken PlayStation 5. The game's own ARM library runs under a JIT;
everything it asks Android for is answered by the loader. Only the loader is distributed: I
supply the APK and the OBB files from my own copy.

## How it works

| Part | Where | What it does |
| --- | --- | --- |
| CPU | `src/core/cpu.*` | Dynarmic's ARMv7 JIT runs the game's `libGTALcs.so`, one JIT per guest thread |
| Memory | `src/core/memory.*` | The guest's 32-bit address space in one 4 GiB host reservation, with a guest heap |
| Loader | `src/core/elf.*` | Loads and relocates the library, binds its imports, runs its constructors |
| Android | `src/hle/` | bionic libc, pthreads, GLES2/EGL, OpenAL, AAsset, liblog and a JNI environment, as host code |
| Activity | `src/game/app.*` | What the Java side did: start-up order, the Java methods the game calls, the gamepad |
| PC build | `src/host/` | Runs the game off screen with Mesa, for testing: boot log, screenshots, scripted presses |

What the loader does differently from the phone:

- **Fully offline.** Social Club start-up is answered offline (the game's own signed-out path);
  every online function of the game (Social Club sign-in and screen, cloud saves, analytics and
  telemetry, the network check) answers "signed out, no network"; and the online menu entries are
  taken out: the "Rockstar Games" tile of the main and pause menus (store, Warehouse and Social
  Club links), the Social Club sign-out in the game settings, and the two "Cloud Not Available"
  slots of the Load, Save and Delete Game screens. Links the game still asks to open
  are logged, not opened.
- **No touchscreen options.** The Controls page keeps Invert Look, Analog Sensitivity (the
  camera's look speed) and Restore Defaults; the phone's touch options are taken out: View Controls
  (the touch buttons' legend), Adjust Controls, Touch Layout, Touch Steering, Accelerometer, Left
  Handed Analog, and on Android Vibration Feedback (the phone's motor; the DualSense isn't driven).
- **Quit** in the game's menu closes the title.
- **Controls** go through the game's own gamepad support (the numbering its Java side used).
- **DualSense button icons.** The game's controller icons (an Android pad's A/B/X/Y, Back and
  Start) are replaced by Press5elect's DualSense button artwork (`tools/glyphs/dualsense-buttons.png`,
  cut out by `tools/make-glyphs.py`; nothing of the game's): Cross, Circle, Square, Triangle,
  OPTIONS, the touch pad, L1/L2/R1/R2, the sticks and the D-pad, wherever the game shows them. The
  iOS version shows the same icons.
- **ETC1 textures** are decoded to RGB8 when they are loaded, exactly; checked against Mesa's
  decoder by `tests/etc1_check.cpp`.
- **Videos** are not played yet: the game is told the intro has ended.

## On the PS5

The title is `PPSA99253`, one title for both versions of the game: the Android release and the
iOS release (below). Copy its folder to `/data/homebrew/PPSA99253/` and start it the way you start
other homebrew. Put the game's files, from your own copy, in the title's `game` folder,
`/data/homebrew/PPSA99253/game/`: the APK and its two OBB files, or the IPA (or the `lcs.app`
folder from its `Payload/`). The title starts the version it finds there. Updating the title over
its folder leaves `game/` as it is; deleting the title deletes the game's files with it (not the
saves, which are kept apart). With both versions there, the iOS one starts; the Game setting
(Options > Display > Enhancements, shown only then; `game=android` in settings.txt) picks the
other from the next start. The `PPSA99252` title of earlier builds is not needed any more: delete
it from the console.

Each version's own folders below still work as before. For the Android version, the first of these
that holds an APK is used, after `game/`:

| Folder | Where |
| --- | --- |
| `/data/lcs/` | the console's storage |
| `lcs/` | the top of a USB drive (`/mnt/usb0/lcs/`, `/mnt/usb1/lcs/`) or the extended storage (`/mnt/ext0/lcs/`) |

That folder holds the APK (any name ending in `.apk`, version 2.4) and its two OBB files
(`main.*.obb` and `patch.*.obb`) beside it. The game's own files and its saves are kept in
`/data/lcs/files/` and `/data/lcs/saves/`; the boot log is `/data/lcs/boot.log` (send it when
something goes wrong). If no APK is found, or the game does not start, the title says why in the
boot log and waits: close it with the PS button.

| Pad | Game |
| --- | --- |
| Cross, Circle, Square, Triangle | A, B, X, Y |
| L1, R1, L2, R2 | L1, R1, left and right triggers |
| L3, R3, sticks, D-pad | the same |
| Options | Start |
| Touch pad (press) | Back |

The controller can be set up in the game: Options > Controls has **Vibration** (Off, 50%, 100%;
default Off until it has been tried on a console), **Swap sticks** (the left stick moves the camera,
the right one walks and steers) and **Button Mapping**, a page with a row for each of Cross,
Circle, Square, Triangle, L1, R1, L2, R2, L3 and R3: each does the job of the button chosen, or
nothing. The D-pad, Options and the touch pad stay as they are (the menus and the settings panel
need them), and the settings panel always reads the pad unmapped, so a mapping can be put back
there. They are saved in `settings.txt` as `vibration`, `swap_sticks` and `map_cross`...`map_r3`
and take effect at once. Vibration is the game's own: the phone versions still make the PS2's
shakes (crashes, a car taking damage, explosions and gunfire within 70 units of the camera,
passing trains) but did nothing with them; they now drive the DualSense's large motor, by the
III engine's rules.

Optional settings go in `/data/lcs/settings.txt`, one `key=value` a line. These four are on unless
turned off there:

| Setting | What turning it off does |
| --- | --- |
| `glthread=0` | Mesa's glthread off: the game's OpenGL calls run on the game's render thread instead of a second CPU thread. |
| `fast_poll=0` | The render thread waits for the game's other threads with the 1 ms polling sleeps the game asks for, instead of 100 microsecond ones. |
| `unsafe_fp=0` | The CPU emulation's exact floating point, instead of Dynarmic's faster unsafe floating-point optimisations. |
| `skip_tap=0` | The title screen's "Tap To Continue" waits for Cross again. By default the title presses Cross for you there, so the game goes straight to the main menu. |

Two more take a number: `fps=N` (default 60) starts the game's frames at N a second, the rate it
was made for, so its cutscenes, animation and sound stay in step (`fps=0`: unpaced, as fast as the
display allows); `anisotropy=N` (default 16) sets the anisotropic filtering of the game's
mipmapped textures (`anisotropy=1`: off). The boot log reports the frame times every 600 frames
(minimum, average, maximum, and how many frames ran late), and names each frame that took more than
two frames' time with the texture decoding and file reading done in it (in the iOS build also the
time the game spent in its calls to the system and OpenGL, and the longest of those calls; a call
that runs game code in turn, such as a sort with the game's comparison, counts that code too, and
the main thread's CPU time in the frame). `profile=2` in the iOS build also samples every frame
that runs past 25 ms, a thousand times a second, and writes the samples once, at Quit Game, to
`/data/lcs-ios/frame-samples.txt`, for finding which code a long frame ran. At
start it says how Zink builds its pipelines on the console (optimal keys, pipeline libraries,
shader objects, the disk cache).

The game now runs at its highest detail: the title tells it the console's CPU clock, so it picks
the High preset (full draw distance and level of detail, more peds and cars), and its 3D scene is
drawn at the display's full resolution instead of a share of it. The display defaults are set
again once, at the first start of this version (the menu's own choices are kept after that).

| Setting | What it does |
| --- | --- |
| `render_scale=F` | The 3D scene's resolution as a share of the display's (default 1; 2: twice the width and height, supersampled). |
| `draw_distance=F` | The game's draw distance: how far away the scene is cut off (default: its own, from the detail level and the weather; above 1 draws farther). The Android version has its own setting for it (1.0 on High); the iOS version has none, so there the title multiplies the weather's far clip (up to 2000 units) by it. Also Options > Display > Enhancements, at once. Not yet tried on a console in the iOS version. |
| `detail_distance=F` | The detail distance: how far detailed buildings and objects are drawn before the game's simple far versions (LOD models) replace them, as a factor on the detail level's own distance (default 0: the game's own; 1.5, 2 or 3). Both versions: the camera's LOD multiplier (70 / field of view, times 3 on High) times this. The spawning distance of people and cars stays the game's. Also in the game's menu, at once. Not yet tried on a console. |
| `msaa=N` | Multisample anti-aliasing on the 3D scene, 2, 4 or 8 samples (default 0: off; not yet tried on a console). |
| `smaa=1` | SMAA (preset High) on the finished picture, menus and HUD included (default 0: off; not yet tried on a console). |
| `texture_upscale=N` | The game's textures remade at 2x, 4x or 6x on the GPU by RTE (default 0: off; not yet tried on a console). See below. |
| `texture_filter=NAME` | RTE's filter: `edge-lanczos2` (default), `lanczos3`, `easu`, `easu-rcas`, `fsrcnn`, `esr` (Real-ESRGAN), `xbrz` (pixel art). |
| `texture_memory=N` | The memory RTE may keep upscaled textures in, in MiB: `1024` (default), `2048`, `3072`, `4096`, or `0` (Auto: half of the free memory over 4 GiB, from 1 to 4 GiB). Past it, the least recently used are let go and remade when seen again. The boot log gives the console's free memory beside it (not yet tried on a console). |
| `renderer=vulkan` | The game's OpenGL ES carried out by the title's own renderer on Vulkan 1.4 (RADV), with no GL driver in between, instead of Mesa's GL on Zink (default `zink`; also Options > Display > Enhancements > Renderer, from the next start). Not yet tried on a console; texture upscaling and glthread are not available with it yet. |
| `rolling_fix=1` | The 60 fps car physics fix: a car or bike rolling with no gas is slowed by the game's rolling resistance as at 30 frames a second, whatever the frame rate. The game applies that brake once a frame with no time step (the PS2's 30 frames a second), so at 60 coasting vehicles slowed twice as fast. Scaled by the time step against a 30 fps frame's, only for shorter frames, as gta-stories-recompiled does for the PS2 game (default 0: the game's own; also Options > Game Settings > More Settings, at once). Not yet tried on a console. |
| `particle_fix=1` | The 60 fps particle fix: smoke, sparks, dust and splashes fade, turn, grow and animate at the 30 fps rate, and the continuous emitters (engine and tyre smoke, wheel dirt, exhaust, rain, fountains, rotor dust...) add particles at the 30 fps rate. The game moves particles on the time step but changes the rest once a frame, so at 60 they faded and grew twice as fast, vanished early, and twice as many were made. Only for frames shorter than 30 fps's, as gta-stories-recompiled does for the PS2 game (default 0: the game's own; also Options > Game Settings > More Settings, at once). The emitters are throttled in the Android version only. Not yet tried on a console. |
| `radio_fix=1` | The 60 fps radio fix: stations you are not listening to play on in real time. The game counts frames for them (33 ms each, the PS2's frame), so at 60 a station tuned back in had moved on twice as far (default 0: the game's own; also Options > Game Settings > More Settings, at once). Not yet tried on a console. |
| `cheats=0` | No Cheats entry in the pause menu (by default it is there). |
| `menu_settings=0` | These settings not in the game's own Options menu (by default they are there). See below. |
| `thread_layout=0` | The console places the game's threads as it likes (by default the game's main thread has core 0 to itself and its other threads run elsewhere). See below. |
| `profile=1` | Every 600 frames, where each thread's frame time goes: the game's own code and each call it makes. |

Most of these settings can also be changed in the game: press Options and the touch pad together.
The game pauses and the title's settings panel opens over it. Up and down choose a setting, left
and right (or Cross) change it, and Circle closes the panel and saves the choices to `settings.txt`.
SMAA, the draw distance, texture filtering and the frame rate change at once. MSAA, the 3D
resolution, the cheats entry, glthread, the thread layout and the performance log take effect at the next start (the
panel shows those in amber).

The same settings are also in the game's own Options menu (`menu_settings=0`, or the panel's
"Settings in the game's menu" set to Off, takes them out at the next start), drawn and changed by the game's frontend in its
font and with its sounds, as if the game had them: Options > Display has an Enhancements row,
leading to a page with the graphics settings (SMAA, MSAA, 3D resolution, draw distance, detail distance, texture
filtering, texture upscaling and its filter, frame rate), Options > Game Settings has the
others (the cheats entry, this setting, glthread, the game thread's core, the performance log) and
a More Settings row, leading to the 60 fps fixes (and any row Game Settings has no room for), and Options > Controls has
the controller's (above). Left and right (or Cross)
change a row; a choice that takes effect at the next start says "(restart)". The choices are saved
to `settings.txt` two seconds after the last change. The panel stays as it is. Both builds; any
other version of the game keeps its menu as it is.

Texture upscaling is RTE (Runtime Texture Enhancement, "RTE by Press5elect", with parts from
"OGBox by Press5elect"), the same library OGBox uses. A texture whose texels stay the same for a
second and which the game draws with is remade on the GPU, a few a frame, at the chosen factor and
filter; the game's draws then sample the new image (its mipmaps included) instead. RTE works inside
Zink's own Vulkan device and command buffer, through texture hooks added to Zink
(`ps5/patches/mesa/0005`): nothing waits for the GPU, and with upscaling off nothing changes. Images
are kept within 1 GiB of GPU memory; the oldest go when it is full. Only 2D colour textures are
upscaled (not render targets or anything the game draws into), and a texture the game samples
without mipmaps uses only the largest image. Both settings take effect at the next start.

The pause menu has a Cheats entry, after Resume. It opens the game's own cheats page, which the
release keeps but no menu leads to (its tile has the game's sunglasses icon): Invincibility, three
weapon sets, Drive On Water, Armour, wanted level up and clear, fast and slow time, four kinds of
weather, and a fast or slow clock. Choosing a cheat runs it and returns to the game.

The game's GL calls run on Mesa's glthread, beside the game's own thread. The title answers the
few questions the game and the title's own GL layer ask of GL (which buffer is bound at each draw,
whether a framebuffer is complete, the unpack alignment) from its own records, so the game's
thread never stops to wait for the driver to catch up.

The title reads the time from the processor's own counter: clock_gettime (CLOCK_MONOTONIC), a
system call of about 20 microseconds on the console, becomes a read of about 12 nanoseconds for the
game, the iOS build's clocks, glthread and the graphics driver alike (Crux2's clock, checked against
the kernel's once a second; the boot log's `clock:` lines say what it costs and how far apart the two
were). The game's main thread (the emulated CPU and its GL calls) has core 0 to itself, both of its
hardware threads, and the game's other threads start on the other cores, as OGBox and Crux2 place
their emulated CPUs (`thread_layout=0` leaves the placement to the console; the boot log's
`threads:` line says what was done).

The picture goes through OpenGL ES on Zink on RADV (Vulkan): the game's GLES calls are run by
Mesa's OpenGL ES on Zink, which draws with RADV, the Vulkan driver linked into the title. The
console's own OpenGL is not used.

## The iOS build (test)

The same title runs the iOS release of the game (version 2.4.152) when it finds that instead: its arm64 executable on Dynarmic's A64 JIT, with libSystem, libc++, the Objective-C
runtime, Foundation, UIKit, GLKit, OpenGL ES 2, OpenAL and GameController answered by the loader
(`src/ios/`). The two versions keep their saves and settings apart.
The game's MP3 decoding (its bundled libmpg123) is answered by a native libmpg123 1.34.1 linked into
the title (`src/ios/mpg123_64.cpp`), so the game's ARM copy of it never runs.
Two hot functions of the game's own zlib 1.2.8 and libpng 1.6.39 (`inflate_fast` and the Paeth
row filter) run as native code (`src/ios/native_fns.cpp`), after a check that the game's bytes are
the expected ones; they decode every PNG the menus load (opening the pause menu on the PC: 0.44 s
of game code, now 0.34 s). The game's files are read through the title's own buffered reader.

Put the game's IPA, from your own copy, in the title's `game` folder, or in **one** of
`/data/lcs-ios/` or `lcs-ios/` on a USB drive (`/mnt/usb0/lcs-ios/`, `/mnt/usb1/lcs-ios/`,
`/mnt/ext0/lcs-ios/`). The first start unpacks the IPA's `Payload/lcs.app` beside it (on a USB
drive, onto that drive), with its progress on the screen
(per cent, MB, files, time left; about 1.9 GB). An interrupted unpack carries on where it stopped at
the next start. The unpacked `lcs.app` folder can also be copied there directly. Without an IPA, or
if it cannot be unpacked, the title says so on the screen. Saves and settings are kept in `/data/lcs-ios/home/`, the boot
log is `/data/lcs-ios/boot.log`.

The DualSense is the game's extended gamepad (its own controller support): Cross, Circle, Square,
Triangle are A, B, X, Y; L1, R1, L2, R2, the sticks and the D-pad are the same; Options is the
pause button. `/data/lcs-ios/settings.txt` takes `glthread=0` (off; on by default),
`unsafe_fp=1` (Dynarmic's unsafe FP; off by default, untested on the console), `skip_tap=0`
("Tap To Continue" waits for Cross again; by default the game goes straight to the main menu) and
`resolution=WxH`, `fps=N` (default: the rate the game asks for, 60; `fps=0`: unpaced) and
`anisotropy=N` (default 16; 1: off), and `render_scale=F`, `msaa=N`, `smaa=1`, `texture_upscale=N`, `texture_filter=NAME`, `renderer=vulkan`, `cheats=0`,
`menu_settings=0`, `thread_layout=0` and `profile=1` as in the Android build, and the same settings panel (Options and the touch pad;
without the draw distance, which the iOS game does not have) (its 3D scene is drawn at the display's full resolution). The game's PVRTC textures
are decoded on the CPU when they load, with AVX2 for the common 4-bit format, and on four threads that
stay up for images of 128x128 and larger. The main and pause menus have a Quit tile, which closes the
title after the game's "Are you sure?".

On the PC build (`gtalcs-ios-host`) the iOS game boots, is driven through its menus by the
controller, and starts a new game: the opening cutscene with subtitles, then play in the world.
Rockstar's "play gate" before a new game is answered offline (passed). As in the Android build, the
"Rockstar Games" tile of the main and pause menus and the Social Club sign-out in the game settings
are taken out, and so are the touchscreen's options on the Controls page. Not yet done: the intro video (skipped), CoreGraphics text
for the few screens that draw with it. Not yet run on a console.

### Recompiled game code (iOS build, private builds only)

`tools/recomp64` turns the iOS game's arm64 functions into C ahead of time (99.4% of its
instructions; the rest stays on Dynarmic), from the player's own copy of the game:

```bash
python3 tools/recomp64/decode.py <Payload/lcs.app/lcs> <work>/insns.pkl
python3 tools/recomp64/recomp64.py <Payload/lcs.app/lcs> <work>/insns.pkl <work>/out --slide=-0xFEFA8000
cp src/ios/recomp/rt.h <work>/out/
cmake -S . -B <work>/build -DLCS_RECOMP_DIR=<work>/out
```

The output is the game's code: it stays outside the repository, and a build made with it must
never be published. Such a build shows the setting "Recompiled game code" (`recomp`, default
off); it checks that the code matches the game before using it. `tests/recomp/difftest.cpp`
compares each instruction form against Dynarmic from random states (4,208 forms, 1,000 states
each: all equal, save a test-only case at the top of the address space). On the PC, the route
from the title into the city ran through with the recompiled code, and the game thread's own
time was the same as Dynarmic's (3.3 ms a frame in the city): Dynarmic is already close to
native for this code, and the frame's time is in the GL calls. Not tried on a console.

## Building the PS5 build

Beside this checkout: `PS5_Vulkan` (its RADV link recipe, native tool and `libc.prx`, set up with
its `tools/setup-native-dependencies.sh` and `tools/build-radv.sh release`), `PS5_Mesa` and
`PS5_PayloadSDK`.

```bash
ps5/tools/build-mesa.sh        # RADV + Zink + ps5gl from PS5_Mesa's pin and ps5/patches/mesa -> .deps/mesa-ps5/
ps5/tools/build.sh             # the title, both versions of the game in one eboot -> dist/PPSA99253/
python3 ps5/tools/stage-notices.py --check dist/PPSA99253
ps5/tools/make-release-zip.sh vX.Y.Z   # dist/PS5_GTALCS-vX.Y.Z.zip and dist/SHA256SUMS
```

The pins: PS5_Mesa in `ps5/tools/build-mesa.sh`, the payload SDK in `ps5/tools/setup-sdk.sh`,
Dynarmic, OpenAL Soft, miniz, RTE and libmpg123 (a release tarball, checked against its SHA-256) in
`tools/fetch-deps.sh`. The changes each needs for the console
are in `ps5/patches/<name>/`.

## Building the PC test build

```bash
tools/fetch-deps.sh                      # Dynarmic, OpenAL Soft, miniz, RTE and libmpg123 at their pins
cmake -S . -B build/host -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C build/host
build/host/gtalcs-host --apk GTALCS.apk --obb <folder with main.*.obb and patch.*.obb> \
    --data /tmp/lcs-data --frames 3600 --step-ms 16.667 --shot-every 600 --press 600:0:6
```

With `-DLCS_GFX=ps5gl`, `--rte FACTOR[:FILTER]` (e.g. `--rte 4:easu`) turns on texture upscaling.
`--press FRAME:BUTTON[:FRAMES]` holds a button (0 = A, the game's numbering in `src/game/app.h`).
The boot log goes to `<data>/boot.log`, screenshots to `<data>/shots/`. `LCS_WAV=file.wav`
records the sound.

## Status

On the PC build the game reaches the menu, starts a new game and plays its cutscenes with
textures, subtitles and sound. Built with `-DLCS_GFX=ps5gl -DLCS_PS5GL=<ps5gl build>`, the PC build
draws through the same ps5gl and Zink as the console (on lavapipe), and its pictures match the EGL
build's. With `--renderer vulkan` the PC build draws through the title's own OpenGL ES on Vulkan 1.4
(`src/gfx/vk`) instead.

On the console (build test-2922a25) the game ran for 16 minutes at 3840x2160: menus at 100 to 117
frames a second, in game 63 to 70, with sound, until the pause menu's Social Club entry crashed
it (that entry is gone since test-6bfc5ef). Build test-6932465 ran 17.5 minutes, opened the pause
menu and closed through Quit. Its frame times showed the game thread holding the frame rate (19 to
23 ms a frame in game, 45 to 55 fps), with the GPU never waited for and presenting free. Not yet
confirmed on a console: the DualSense icons, and the glthread setting.

## Licence

GPL-3.0-or-later with an attribution term (NOTICE): "PS5_GTALCS by Press5elect".
