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
  Club links) and the Social Club sign-out in the game settings. Links the game still asks to open
  are logged, not opened.
- **Quit** in the game's menu closes the title.
- **Controls** go through the game's own gamepad support (the numbering its Java side used).
- **DualSense button icons.** The game's controller icons (an Android pad's A/B/X/Y, Back and
  Start) are replaced by the title's own Cross, Circle, Square, Triangle, OPTIONS and touch pad
  glyphs (drawn by `tools/make-glyphs.py`; nothing of the game's), wherever the game shows them.
- **ETC1 textures** are decoded to RGB8 when they are loaded, exactly; checked against Mesa's
  decoder by `tests/etc1_check.cpp`.
- **Videos** are not played yet: the game is told the intro has ended.

## On the PS5

The title is `PPSA99252`. Copy its folder to `/data/homebrew/PPSA99252/` and start it the way you
start other homebrew. Put the game's files, from your own copy, in **one** of these folders (the
first one that holds an APK is used):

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

Optional settings go in `/data/lcs/settings.txt`, one `key=value` a line:

| Setting | What it does |
| --- | --- |
| `glthread=1` | Mesa's glthread: the game's OpenGL calls are handed to a second CPU thread. Off by default until a console run shows it helps. |

Every 600 frames the boot log gets a line of frame times: the frame rate, how many frames came at
120, 60 and 40 frames a second or slower, and where each frame's time went (the game's own work,
flushing, waiting for the GPU, presenting), and a profile line: how much of the game thread's
time goes to the library calls it makes (OpenGL ES, libc, threads) and which of them cost the
most.

The picture goes through OpenGL ES on Zink on RADV (Vulkan): the game's GLES calls are run by
Mesa's OpenGL ES on Zink, which draws with RADV, the Vulkan driver linked into the title. The
console's own OpenGL is not used.

## Building the PS5 build

Beside this checkout: `PS5_Vulkan` (its RADV link recipe, native tool and `libc.prx`, set up with
its `tools/setup-native-dependencies.sh` and `tools/build-radv.sh release`), `PS5_Mesa` and
`PS5_PayloadSDK`.

```bash
ps5/tools/build-mesa.sh        # RADV + Zink + ps5gl from PS5_Mesa's pin and ps5/patches/mesa -> .deps/mesa-ps5/
ps5/tools/build.sh             # the title -> dist/PPSA99252/ (eboot.bin, sce_sys/, sce_module/, notices)
python3 ps5/tools/stage-notices.py --check dist/PPSA99252
ps5/tools/make-release-zip.sh vX.Y.Z   # dist/PS5_GTALCS-vX.Y.Z.zip and dist/SHA256SUMS
```

The pins: PS5_Mesa in `ps5/tools/build-mesa.sh`, the payload SDK in `ps5/tools/setup-sdk.sh`,
Dynarmic, OpenAL Soft and miniz in `tools/fetch-deps.sh`. The changes each needs for the console
are in `ps5/patches/<name>/`.

## Building the PC test build

```bash
tools/fetch-deps.sh                      # Dynarmic, OpenAL Soft and miniz at their pins
cmake -S . -B build/host -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C build/host
build/host/gtalcs-host --apk GTALCS.apk --obb <folder with main.*.obb and patch.*.obb> \
    --data /tmp/lcs-data --frames 3600 --step-ms 16.667 --shot-every 600 --press 600:0:6
```

`--press FRAME:BUTTON[:FRAMES]` holds a button (0 = A, the game's numbering in `src/game/app.h`).
The boot log goes to `<data>/boot.log`, screenshots to `<data>/shots/`. `LCS_WAV=file.wav`
records the sound.

## Status

On the PC build the game reaches the menu, starts a new game and plays its cutscenes with
textures, subtitles and sound. Built with `-DLCS_GFX=ps5gl -DLCS_PS5GL=<ps5gl build>`, the PC build
draws through the same ps5gl and Zink as the console (on lavapipe), and its pictures match the EGL
build's.

On the console (build test-2922a25) the game ran for 16 minutes at 3840x2160: menus at 100 to 117
frames a second, in game 63 to 70, with sound, until the pause menu's Social Club entry crashed
it (that entry is gone since test-6bfc5ef). Build test-6932465 ran 17.5 minutes, opened the pause
menu and closed through Quit. Its frame times showed the game thread holding the frame rate (19 to
23 ms a frame in game, 45 to 55 fps), with the GPU never waited for and presenting free. Not yet
confirmed on a console: the DualSense icons, and the glthread setting.

## Licence

GPL-3.0-or-later with an attribution term (NOTICE): "PS5_GTALCS by Press5elect".
