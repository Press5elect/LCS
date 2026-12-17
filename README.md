# PS5_GTALCS

A loader that runs the game's phone releases natively on a jailbroken PlayStation 5, as one
homebrew title, `PPSA99253`:

- the **Android release** (package `com.rockstargames.gtalcs`, version 2.4): its ARMv7 library on
  Dynarmic's A32 JIT;
- the **iOS release** (version 2.4.152): its arm64 executable on Dynarmic's A64 JIT.

Everything the game asks of Android or iOS is answered by the loader. The picture goes through
OpenGL ES on Zink on RADV (the Vulkan driver linked into the title), or through the title's own
renderer on Vulkan 1.4. Only the loader is distributed: I supply the game's files (APK and OBB, or
IPA) from my own copy.

**Latest release: [v1.0.0](https://github.com/Press5elect/LCS/releases/tag/v1.0.0)** (17 December 2026).
No game files come with it, and none ever will.

## How it works

| Part | Where | What it does |
| --- | --- | --- |
| CPU | `src/core/cpu.*`, `src/ios/cpu64.*` | Dynarmic's ARMv7 (Android) or ARMv8 (iOS) JIT, one per guest thread |
| Memory | `src/core/memory.*` | The guest's address space in one host reservation, with a guest heap |
| Android | `src/core/elf.*`, `src/hle/` | Loads the library; bionic libc, pthreads, GLES2/EGL, OpenAL, AAsset, liblog and JNI as host code |
| Android activity | `src/game/app.*` | What the Java side did: start-up order, the Java methods the game calls, the gamepad |
| iOS | `src/ios/` | Mach-O loader; libSystem, libc++, the Objective-C runtime, Foundation, UIKit, GLKit, OpenGL ES 2, OpenAL and GameController |
| Settings | `src/core/options*`, `src/core/menu_rows.*` | The settings panel, and the same settings as pages of the game's own Options menu |
| Game fixes | `src/core/game_fixes.h`, `src/core/timing_fixes.*` | The 60 fps fixes and the draw and detail distances, each behind a setting |
| Graphics | `src/gfx/` | Zink (`gfx_ps5gl.cpp`) or the Vulkan 1.4 renderer (`vk/`), SMAA, RTE texture upscaling, the panel's drawing |
| Console | `ps5/src/` | The PS5 title: display, pad, audio, clock, thread layout, boot log |
| PC builds | `src/host/`, `src/ios/host/` | Run either version off screen with Mesa, for testing: boot log, screenshots, scripted presses |

What the loader does differently from the phone:

- **Fully offline.** Social Club start-up is answered offline (the game's own signed-out path);
  every online function of the game (Social Club sign-in and screen, cloud saves, analytics and
  telemetry, the network check) answers "signed out, no network"; and the online menu entries are
  taken out: the "Rockstar Games" tile of the main and pause menus (store, Warehouse and Social
  Club links), the Social Club sign-out in the game settings, and the two "Cloud Not Available"
  slots of the Load, Save and Delete Game screens. Links the game still asks to open are logged,
  not opened. The iOS version's "play gate" before a new game is answered offline (passed).
- **A controller game.** The game's own gamepad support drives it. The phone's touch options are
  taken out of the Controls page (View Controls, Adjust Controls, Touch Layout, Touch Steering,
  Accelerometer, Left Handed Analog, and Android's Vibration Feedback). Instead it holds
  Vibration, Swap Sticks and Button Mapping (below).
- **Vibration** is the game's own: the phone versions still make the PS2's pad shakes (crashes, a
  car taking damage, explosions and gunfire within 70 units of the camera, passing trains) but did
  nothing with them. They now drive the DualSense's large motor.
- **DualSense button icons.** The game's controller icons (an Android pad's A/B/X/Y, Back and
  Start) are replaced by Press5elect's DualSense button artwork (`tools/glyphs/dualsense-buttons.png`,
  cut out by `tools/make-glyphs.py`; nothing of the game's), in both versions.
- **Quit** in the game's menus closes the title (iOS: a Quit tile added to the main and pause
  menus, after the game's "Are you sure?").
- **A Cheats entry** in the pause menu (after Resume) opens the game's own cheats page, which the
  release keeps but no menu leads to.
- **Textures:** Android's ETC1 is decoded to RGB8 when loaded, exactly (checked against Mesa's
  decoder by `tests/etc1_check.cpp`); iOS's PVRTC on the CPU with AVX2, on four threads for large
  images.
- **Videos** are not played yet: the game is told the intro has ended.

## On the PS5

Copy the title's folder to `/data/homebrew/PPSA99253/` and start it the way you start other
homebrew. Put the game's files, from your own copy, in the title's `game` folder,
`/data/homebrew/PPSA99253/game/`: the APK and its two OBB files, or the IPA (or the `lcs.app`
folder from its `Payload/`). The title starts the version it finds there. With both there, the iOS
one starts, and the Game setting (`game=android`) picks the other from the next start. Updating the
title over its folder leaves `game/` as it is; deleting the title deletes the game's files with it,
not the saves, which are kept apart. The `PPSA99252` title of earlier builds is not needed any more.

The older folders still work, after `game/`:

| Version | Folders | Saves, settings and boot log |
| --- | --- | --- |
| Android | `/data/lcs/`, or `lcs/` on a USB drive (`/mnt/usb0/`, `/mnt/usb1/`) or the extended storage (`/mnt/ext0/`) | `/data/lcs/` (`files/`, `saves/`, `settings.txt`, `boot.log`) |
| iOS | `/data/lcs-ios/`, or `lcs-ios/` on the same drives | `/data/lcs-ios/` (`home/`, `settings.txt`, `boot.log`) |

An Android folder holds the APK (any name ending in `.apk`, version 2.4) with its `main.*.obb` and
`patch.*.obb` beside it. The first start of the iOS version unpacks the IPA's `Payload/lcs.app`
beside it (about 1.9 GB), with its progress on the screen; an interrupted unpack carries on at the
next start. If the game cannot be found or started, the title says why on the screen and in the
boot log and waits: close it with the PS button. Send the boot log when something goes wrong.

| Pad | Game |
| --- | --- |
| Cross, Circle, Square, Triangle | A, B, X, Y |
| L1, R1, L2, R2 | L1, R1, left and right triggers |
| L3, R3, sticks, D-pad | the same |
| Options | Start (pause) |
| Touch pad (press) | Back (Android) |
| Options + touch pad | the title's settings panel |

## Settings

The settings are in three places, all the same settings, saved to the version's `settings.txt`:

- **The game's own Options menu**, drawn by the game's frontend in its font and with its sounds:
  - Options > Display > **Enhancements**: SMAA, MSAA, 3D Resolution, Draw Distance, Detail
    Distance, Texture Filtering, Texture Upscaling, Upscaling Filter, Upscaling Memory, Frame Rate.
  - Options > **Game Settings**: Renderer (and Game, when both versions are there), the Cheats
    entry, Settings in the Game's Menu, GL on Its Own Thread, and a **More Settings** row leading to
    the 60 fps fixes and any row Game Settings has no room for (such as the performance log).
  - Options > **Controls**: Vibration, Swap Sticks, and **Button Mapping**, a page with a row for
    each of Cross, Circle, Square, Triangle, L1, R1, L2, R2, L3 and R3. Each can do the job of any
    of them, or nothing. The D-pad, Options and the touch pad cannot be remapped, so the menus and
    the panel can always be reached.
- **The settings panel**: press Options and the touch pad together. The game pauses; up and down
  choose, left and right (or Cross) change, Circle closes and saves.
- **`settings.txt`**, one `key=value` a line.

Changes to the frame rate, SMAA, texture filtering, the draw and detail distances, the controller
rows and the 60 fps fixes take effect at once. The others take effect at the next start: the menu
says "(restart)" and the panel shows them in amber.

Defaults are the game's own behaviour at its best settings. The title tells the game the console's
CPU clock, so it picks its High preset, and draws the 3D scene at the display's full resolution.
Enhancements and fixes are off until chosen.

### Picture

| Setting | What it does |
| --- | --- |
| `render_scale=F` | The 3D scene's resolution as a share of the display's (default 1; 2: twice the width and height, supersampled). |
| `msaa=N` | Multisample anti-aliasing on the 3D scene, 2, 4 or 8 samples (default 0: off). |
| `smaa=1` | SMAA (preset High) on the finished picture, menus and HUD included (default 0: off). |
| `anisotropy=N` | Anisotropic filtering of the game's mipmapped textures (default 16; 1: off). |
| `draw_distance=F` | How far away the scene is cut off (default: the game's own, from the detail level and the weather; above 1 draws farther). The Android version has its own setting for it (1.0 on High); the iOS version has none, so there the title multiplies the weather's far clip (up to 2000 units) by it. |
| `detail_distance=F` | How far detailed buildings and objects are drawn before the game's simple far versions (LOD models) replace them: 1.5, 2 or 3 times the detail level's own distance (default 0: the game's own). The spawning distance of people and cars stays the game's. |
| `texture_upscale=N` | The game's textures remade at 2x, 4x or 6x on the GPU by RTE (default 0: off). Zink only for now. See below. |
| `texture_filter=NAME` | RTE's filter: `edge-lanczos2` (default), `lanczos3`, `easu`, `easu-rcas`, `fsrcnn`, `esr` (Real-ESRGAN), `xbrz` (pixel art). |
| `texture_memory=N` | The memory RTE may keep upscaled textures in, in MiB: `1024` (default), `2048`, `3072`, `4096`, or `0` (Auto: half of the free memory over 4 GiB, from 1 to 4 GiB). Past it, the least recently used are let go and remade when seen again. |
| `renderer=vulkan` | The game's OpenGL ES carried out by the title's own renderer on Vulkan 1.4 (RADV), with no GL driver in between, instead of Mesa's GL on Zink (default `zink`). Texture upscaling and glthread are not available with it yet. |
| `fps=N` | The game's frames a second (default 60, the rate it was made for, so cutscenes, animation and sound stay in step; `fps=0`: unpaced). |

### The 60 fps fixes

The game was made for the PS2's 30 frames a second, and some of its code counts frames instead of
time, so at 60 those things ran twice as fast. Each fix scales them by the time step against a 30 fps
frame's, only for shorter frames, as gta-stories-recompiled does for the PS2 game. All default to 0
(the game's own) and are on Options > Game Settings > More Settings.

| Setting | What it fixes |
| --- | --- |
| `rolling_fix=1` | A car or bike rolling with no gas slowed twice as fast: the game applies its rolling resistance once a frame. |
| `particle_fix=1` | Smoke, sparks, dust and splashes faded, turned, grew and animated twice as fast and vanished early, and the continuous emitters (engine and tyre smoke, wheel dirt, exhaust, rain, fountains, rotor dust...) made twice as many. The emitters are throttled in the Android version only. |
| `radio_fix=1` | Stations you are not listening to ran at twice real time: the game advances them 33 ms (a PS2 frame) every frame. |

### Controller

| Setting | What it does |
| --- | --- |
| `vibration=F` | The game's shakes on the DualSense: `0` (default), `0.5` or `1`. |
| `swap_sticks=1` | The left stick moves the camera, the right one walks and steers. |
| `map_cross=B` ... `map_r3=B` | What each button does: the job of button `B` (`cross`, `circle`, `square`, `triangle`, `l1`, `r1`, `l2`, `r2`, `l3`, `r3`) or `none`. |

### The title

| Setting | What it does |
| --- | --- |
| `game=ios` / `game=android` | Which version starts when both are there. |
| `cheats=0` | No Cheats entry in the pause menu. |
| `menu_settings=0` | The settings not in the game's own Options menu. |
| `glthread=0` | Mesa's glthread off (Zink only): the game's OpenGL calls run on its own thread instead of a second CPU thread. |
| `thread_layout=0` | The console places the game's threads as it likes (by default the game's main thread has core 0 to itself and its other threads run elsewhere). |
| `profile=1` | Every 600 frames, where each thread's frame time goes: the game's own code and each call it makes. `profile=2` (iOS) also samples every frame over 25 ms and writes the samples at Quit Game to `frame-samples.txt`. |
| `fast_poll=0` | (Android) The render thread waits for the game's other threads with the 1 ms sleeps the game asks for, instead of 100 microsecond ones. |
| `unsafe_fp=0` | (Android; default on) Dynarmic's exact floating point instead of its faster unsafe optimisations. On iOS it is off by default and `unsafe_fp=1` turns it on. |
| `skip_tap=0` | The title screen's "Tap To Continue" waits for Cross again (by default the title presses it for you). |
| `resolution=WxH` | (iOS) The size of the game's screen. |

The boot log reports the frame times every 600 frames (minimum, average, maximum and late frames)
and names each frame that took more than two frames' time, with what was done in it.

### Texture upscaling

Texture upscaling is RTE (Runtime Texture Enhancement, "RTE by Press5elect", with parts from "OGBox
by Press5elect"), the same library OGBox uses. A texture whose texels stay the same for a second
and which the game draws with is remade on the GPU, a few a frame, at the chosen factor and filter;
the game's draws then sample the new image (its mipmaps included). RTE works inside Zink's own
Vulkan device and command buffer, through texture hooks added to Zink (`ps5/patches/mesa/0005`):
nothing waits for the GPU, and with upscaling off nothing changes. Only 2D colour textures are
upscaled, and a texture the game samples without mipmaps uses only the largest image. It is not yet
available with the Vulkan renderer.

### Speed

- The game's GL calls run on Mesa's glthread, beside the game's own thread (Zink). The title
  answers the few questions the game asks of GL (bound buffers, framebuffer completeness, unpack
  alignment) from its own records, so the game's thread never waits for the driver.
- The time comes from the processor's own counter: `clock_gettime(CLOCK_MONOTONIC)`, a system call
  of about 1 microsecond on the console, becomes a read of about 11 nanoseconds (Crux2's clock,
  checked against the kernel's once a second).
- The game's main thread has core 0 to itself, as OGBox and Crux2 place their emulated CPUs.
- iOS: the game's MP3 decoding runs as a native libmpg123 1.34.1, and two hot functions of its zlib
  and libpng (`inflate_fast` and the Paeth filter) run as native code after a check of the game's
  bytes. The game's files are read through the title's own buffered reader.

### Recompiled game code (iOS, private builds only)

`tools/recomp64` turns the iOS game's arm64 functions into C ahead of time (99.4% of its
instructions; the rest stays on Dynarmic), from the player's own copy of the game:

```bash
python3 tools/recomp64/decode.py <Payload/lcs.app/lcs> <work>/insns.pkl
python3 tools/recomp64/recomp64.py <Payload/lcs.app/lcs> <work>/insns.pkl <work>/out --slide=-0xFEFA8000
cp src/ios/recomp/rt.h <work>/out/
cmake -S . -B <work>/build -DLCS_RECOMP_DIR=<work>/out
```

The output is the game's code: it stays outside the repository, and a build made with it must
never be published. Such a build shows the setting "Recompiled game code" (`recomp`, default off)
and checks that the code matches the game before using it. `tests/recomp/difftest.cpp` compares
each instruction form against Dynarmic from random states (4,208 forms, 1,000 states each: all
equal). On the PC the game thread's time was the same as Dynarmic's (3.3 ms a frame in the city):
Dynarmic is already close to native for this code. The title's patches to the game's code (the 60
fps fixes, the distances) act on the Dynarmic path only. Not tried on a console.

## Status on the console

- **iOS version, Vulkan renderer** (build test-118855c): 7.5 minutes of play at render scale 2 with
  MSAA 4x, on a 3840x2160 display at 60 Hz. In game it held 60 frames a second (16.7 ms frames, none
  late, the game's thread about 10 ms a frame); Quit Game closed the title; the game's shakes
  reached the DualSense (whether the motor ran was not reported); the car physics fix acted. Characters were shaded in black and white
  patches on RADV. That was the game's shader taking `pow` of a negative number, fixed in test-6738866,
  not yet confirmed on the console.
- **Android version, Zink** (builds test-2922a25 and test-6932465): 16 and 17.5 minutes of play at
  3840x2160. The menus ran at 100 to 117 frames a second, play at 63 to 70 (test-2922a25) and 45 to
  55 (test-6932465, held by the game's thread at 19 to 23 ms a frame); the pause menu and Quit
  worked.
- **Not yet tried on a console:** the Android version on the Vulkan renderer, SMAA, texture
  upscaling, the particle and radio fixes, the draw and detail distances, Button Mapping, Swap Sticks
  and the More Settings page.

## Building the PS5 build

Beside this checkout: `PS5_Vulkan` (its RADV link recipe, native tool and `libc.prx`, set up with
its `tools/setup-native-dependencies.sh` and `tools/build-radv.sh release`), `PS5_Mesa` and
`PS5_PayloadSDK`.

```bash
tools/fetch-deps.sh --check    # the pins against upstream's newest
ps5/tools/build-mesa.sh        # RADV + Zink + ps5gl from PS5_Mesa's pin and ps5/patches/mesa -> .deps/mesa-ps5/
ps5/tools/build.sh             # the title, both versions in one eboot -> dist/PPSA99253/
python3 ps5/tools/stage-notices.py --check dist/PPSA99253
ps5/tools/make-release-zip.sh vX.Y.Z   # dist/PS5_GTALCS-vX.Y.Z.zip and dist/SHA256SUMS
```

The pins: PS5_Mesa in `ps5/tools/build-mesa.sh`, the payload SDK in `ps5/tools/setup-sdk.sh`, and
Dynarmic, OpenAL Soft, miniz, RTE, glslang, Vulkan Memory Allocator and libmpg123 (a release
tarball, checked against its SHA-256) in `tools/fetch-deps.sh`. The changes each needs for the
console are in `ps5/patches/<name>/`.

## Building the PC test builds

```bash
tools/fetch-deps.sh
cmake -S . -B build/host -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C build/host gtalcs-host gtalcs-ios-host
# Android
build/host/gtalcs-host --apk GTALCS.apk --obb <folder with main.*.obb and patch.*.obb> \
    --data /tmp/lcs-data --frames 3600 --step-ms 16.667 --shot-every 600 --press 600:0:6
# iOS
build/host/gtalcs-ios-host --bundle <Payload/lcs.app> --data /tmp/lcs-ios-data --renderer vulkan \
    --frames 3600 --press A:1300-1306 --shot-at 3000
```

Each reads `settings.txt` from its `--data` folder (the Android one with `--menu-settings`), as the
console title does. The Android host's `--press FRAME:BUTTON[:FRAMES]` holds a button (0 = A, the
game's numbering in `src/game/app.h`); the iOS host's `--press BUTTON:FIRST-LAST` takes `A`, `B`, `X`,
`Y`, the D-pad, `MENU`, `TOUCH`, `LUP`, `R2` and the right stick (`RLEFT`, `RRIGHT`, `RUP`,
`RDOWN`). With `-DLCS_GFX=ps5gl` the PC builds draw through the same ps5gl and Zink as the console
(on lavapipe), and `--rte FACTOR[:FILTER]` turns on texture upscaling; `--renderer vulkan` draws
through the title's Vulkan renderer. The boot log goes to `<data>/boot.log`, screenshots to
`<data>/shots/`. `LCS_WAV=file.wav` records the sound.

## Release notes

### v1.0.0 (17 December 2026)

The first release.

**Added**

- One title, `PPSA99253`, for both phone releases: the Android release (ARMv7, Dynarmic A32) and
  the iOS release (arm64, Dynarmic A64), started from the title's `game` folder.
- Two renderers: OpenGL ES on Zink on RADV (default), and the title's own Vulkan 1.4 renderer
  (`renderer=vulkan`).
- Fully offline: every online function answers "signed out, no network", and the online menu
  entries are taken out.
- Controller play: the touch options taken out; Vibration from the game's own shakes, Swap Sticks
  and Button Mapping; DualSense button icons; Quit and a Cheats entry in the game's menus.
- Settings in the game's own Options menu (Enhancements, Game Settings, More Settings, Controls),
  in a panel (Options + touch pad) and in `settings.txt`.
- Picture: 3D resolution, MSAA, SMAA, anisotropic filtering, draw distance, detail distance, and
  RTE texture upscaling (Zink).
- The 60 fps fixes, off by default: car rolling resistance, particles, radio stations.
- Speed: Mesa's glthread, an 11 ns clock, the game's main thread on a core of its own, native MP3,
  inflate and PNG filter code for the iOS version.

## Licence

GPL-3.0-or-later with an attribution term (NOTICE): "PS5_GTALCS by Press5elect".
