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

- **Social Club** start-up is answered offline (the game's own signed-out path).
- **Controls** go through the game's own gamepad support (the numbering its Java side used).
- **ETC1 textures** are decoded to RGB8 when they are loaded, exactly; checked against Mesa's
  decoder by `tests/etc1_check.cpp`.
- **Videos** are not played yet: the game is told the intro has ended.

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
textures, subtitles and sound. The PS5 build is not done yet, and nothing has run on a console.

## Licence

GPL-3.0-or-later with an attribution term (NOTICE): "PS5_GTALCS by Press5elect".
