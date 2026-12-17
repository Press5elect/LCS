# PS5_GTALCS

**Grand Theft Auto: Liberty City Stories — Android and iOS mobile releases running on a jailbroken PlayStation 5.**

PS5_GTALCS is a native PS5 homebrew loader for the game's original mobile releases. It supplies the Android or iOS environment expected by the original executable and translates the guest ARM code with [Dynarmic](https://github.com/azahar-emu/dynarmic). Both mobile versions run from one PS5 title:

- **Android 2.4** — ARMv7 guest code translated with Dynarmic's A32 JIT.
- **iOS 2.4.152** — arm64 guest code translated with Dynarmic's A64 JIT.

The loader is the only part distributed here. **No game, APK, OBB, IPA, app bundle, save data or other copyrighted game files are included.** You must supply the corresponding files from your own legally obtained copy.

[Download the latest release](https://github.com/Press5elect/LCS/releases/latest) · [Report a problem](https://github.com/Press5elect/LCS/issues) · [License](LICENSE) · [Legal notices](NOTICE)

---

## At a glance

| | |
| --- | --- |
| Platform | Jailbroken PlayStation 5 with homebrew support |
| Homebrew title ID | `PPSA99253` |
| Android guest | `com.rockstargames.gtalcs`, version `2.4`, ARMv7 / A32 JIT |
| iOS guest | Version `2.4.152`, arm64 / A64 JIT |
| Graphics | OpenGL ES through Mesa Zink on RADV, or the title's Vulkan 1.4 renderer |
| Input | DualSense; controller-first interface, no touchscreen controls |
| Network | Offline; online game services and menu entries are disabled |
| Latest release | [v1.0.0 — 17 December 2026](https://github.com/Press5elect/LCS/releases/tag/v1.0.0) |

> [!IMPORTANT]
> This is an unofficial compatibility loader, not a Rockstar Games release and not a native reimplementation of the game. It is not affiliated with or supported by Rockstar Games, Take-Two Interactive, Sony Interactive Entertainment, or the original Android/iOS developers.

> [!WARNING]
> Supply only game files from your own legally obtained copy. Do not upload APKs, OBBs, IPAs, decrypted app bundles, game assets, saves or firmware in issues or pull requests. The repository and release archive contain the loader, not the game.

## What it does

### One PS5 title for both mobile releases

The title looks for the original mobile game files in its `game/` directory. It can run the Android release or the iOS release without installing either mobile operating system on the console.

When both versions are present, the iOS release starts by default. Select the Android version in **Options → Game Settings → Game**; the choice is applied on the next start. You can also set `game=android` in `settings.txt`.

### A controller-first game

The phone interfaces are adapted for a DualSense controller:

- Touchscreen-only control options are removed from the game's Controls menu.
- The game's own controller input is used for movement, camera and menus.
- Game-generated vibration events are routed to the DualSense vibration interface.
- Android-style controller glyphs are replaced with Press5elect's DualSense button artwork.
- **Swap Sticks** and **Button Mapping** are available under Options → Controls.
- A **Quit** entry closes the PS5 title. A **Cheats** entry opens the cheats page already present in the game.

### Offline by design

The loader does not provide online services. Social Club startup follows the game's signed-out path; sign-in, cloud saves, analytics, telemetry and network checks are answered as offline. Related online menu entries and links are removed or suppressed. Links the game still tries to open are logged rather than launched.

### Graphics and image quality

Two graphics paths are available:

| Renderer | Description | Notes |
| --- | --- | --- |
| **Zink** (default) | The game's OpenGL ES calls are implemented by Mesa Zink on the PS5 RADV Vulkan driver. | RTE texture upscaling and Mesa glthread are available on this path. |
| **Vulkan** | The title's own OpenGL ES renderer, backed directly by Vulkan 1.4 / RADV. | RTE texture upscaling and glthread are not available on this path yet. |

Available picture options include:

- 3D render scale, including supersampling.
- MSAA and SMAA.
- Anisotropic texture filtering.
- Draw distance and detailed-geometry distance controls.
- RTE runtime texture upscaling on the Zink path, with selectable filters and memory limits.
- Frame-rate selection.

Most enhancements are **off by default**. The default settings retain the game's own behaviour, with its 3D scene rendered at the display resolution.

### Optional 60 FPS behaviour fixes

Some routines in the game use frame counts rather than elapsed time. At 60 FPS, this can make certain effects or behaviours run twice as fast as intended. Optional fixes adjust:

- Vehicle rolling resistance.
- Particle effects and continuous emitters.
- Radio stations that are not currently selected.

These fixes are disabled by default. Enable them individually under **Options → Game Settings → More Settings** and check the result in your own gameplay.

### Performance work

The project includes platform-specific work intended to reduce avoidable CPU overhead, including a dedicated game thread layout, a low-overhead console clock, Mesa glthread on the Zink path, buffered game-file reads, and native implementations of selected iOS-side media and compression routines. These are implementation details, not a promise of a particular frame rate in every scene or configuration.

---

## Install or update

### Requirements

- A jailbroken PS5 that can launch homebrew titles.
- The latest PS5_GTALCS release archive.
- Your own Android or iOS copy of the game, with its corresponding original files.
- A way to copy files to the console.

### Install

1. Download the [latest release](https://github.com/Press5elect/LCS/releases/latest) and extract the ZIP.
2. Copy the `PPSA99253` folder to `/data/homebrew/` on the PS5. The resulting path should be `/data/homebrew/PPSA99253/`.
3. Create or use `/data/homebrew/PPSA99253/game/` and place **one** of the following sets of files there:
   - **Android:** the version `2.4` APK and its matching `main.*.obb` and `patch.*.obb` files, beside the APK. The APK may have any filename ending in `.apk`.
   - **iOS:** the version `2.4.152` IPA, or the extracted `Payload/lcs.app` directory from that IPA.
4. Launch PS5_GTALCS using the same homebrew launcher you use for other titles.

On the first iOS start, the title unpacks `Payload/lcs.app` from the IPA into its data area. This takes about **1.9 GB**; progress is shown on screen. If unpacking is interrupted, it resumes on the next start.

If both Android and iOS files are present, iOS starts by default. To use Android, select it in **Options → Game Settings → Game**, or set `game=android` in `settings.txt`; restart the title for the change to take effect.

### Update

Copy the new `PPSA99253` folder over the existing title folder. This preserves the `game/` directory. Avoid deleting the whole title folder before updating unless you have backed up the files you placed there.

Saves and settings are stored separately from the title:

| Version | Data directory | Contents |
| --- | --- | --- |
| Android | `/data/lcs/` | `files/`, `saves/`, `settings.txt`, `boot.log` |
| iOS | `/data/lcs-ios/` | `home/`, `settings.txt`, `boot.log` |

The title can also find the older `lcs/` and `lcs-ios/` data folders on supported USB storage (`/mnt/usb0/`, `/mnt/usb1/`) or extended storage (`/mnt/ext0/`). The current recommended location for the game files is the title's own `game/` directory.

---

## Controls

The following table describes the default mapping between the DualSense and the game's controller layout.

| DualSense | In-game action |
| --- | --- |
| Cross / Circle / Square / Triangle | A / B / X / Y |
| L1 / R1 | L1 / R1 |
| L2 / R2 | Left / right triggers |
| L3 / R3, sticks and D-pad | Same as the corresponding gamepad controls |
| Options | Start / pause |
| Touch pad press | Back (Android version) |
| Options + touch pad press | Open the PS5_GTALCS settings panel |

The **Button Mapping** page can remap Cross, Circle, Square, Triangle, L1, R1, L2, R2, L3 and R3 to another supported face/shoulder/stick button or to `none`. The D-pad, Options and touch pad remain fixed so that the menus and settings panel are always reachable.

---

## Settings

Settings can be changed in three places. They all write to the same per-version `settings.txt` file:

1. **The game's Options menu** — Display → Enhancements, Game Settings, Controls and More Settings.
2. **The PS5_GTALCS settings panel** — press Options and the touch pad together. Use up/down to select, left/right or Cross to change, and Circle to close and save.
3. **`settings.txt`** — one `key=value` entry per line in the Android or iOS data directory.

Some changes apply immediately. Settings that need a restart are marked in the game menu; the settings panel highlights them in amber.

### Picture settings

| Setting | Function |
| --- | --- |
| `render_scale=F` | 3D scene resolution as a multiple of display resolution. `1` is native; `2` renders twice the width and height. Default: `1`. |
| `msaa=N` | MSAA sample count: `2`, `4` or `8`. Default: `0` (off). |
| `smaa=1` | Enables SMAA on the finished image, including menus and HUD. Default: `0` (off). |
| `anisotropy=N` | Anisotropic filtering level. Default: `16`; `1` disables it. |
| `draw_distance=F` | Scales the distance at which the scene is drawn. `1` uses the game's own setting; values above `1` draw farther. |
| `detail_distance=F` | Detailed building/object distance multiplier: `1.5`, `2` or `3`. Default: `0` (game default). Pedestrian and vehicle spawning distances are unchanged. |
| `texture_upscale=N` | RTE texture-upscaling factor: `2`, `4` or `6`. Default: `0` (off). Zink renderer only. |
| `texture_filter=NAME` | RTE filter: `edge-lanczos2` (default), `lanczos3`, `easu`, `easu-rcas`, `fsrcnn`, `esr` (Real-ESRGAN) or `xbrz`. |
| `texture_memory=N` | RTE texture cache limit in MiB: `1024`, `2048`, `3072`, `4096`, or `0` (automatic, 1–4 GiB depending on available memory). Default: `1024`. |
| `renderer=NAME` | `zink` (default) or `vulkan`. The Vulkan path does not currently support RTE texture upscaling or Mesa glthread. |
| `fps=N` | Frame-rate cap. Default: `60`; `0` disables pacing. The game was made for 60 FPS on mobile, so unpaced mode can affect timing and audio/video synchronisation. |

### Optional 60 FPS fixes

All are disabled by default (`0`). Enable them individually after checking the result in-game.

| Setting | Function |
| --- | --- |
| `rolling_fix=1` | Adjusts vehicle and bike rolling resistance, which otherwise applies once per frame. |
| `particle_fix=1` | Corrects the time-dependent behaviour of smoke, sparks, dust, splashes and other particle effects. Continuous-emitter throttling applies to Android only. |
| `radio_fix=1` | Corrects the playback rate of radio stations that are not currently selected. |

### Controller settings

| Setting | Function |
| --- | --- |
| `vibration=F` | Game-generated vibration level routed to the DualSense: `0`, `0.5` or `1`. Default: `0`. |
| `swap_sticks=1` | Swaps the left and right stick roles. |
| `map_cross=B` … `map_r3=B` | Maps each supported button to another supported button or `none`. |

### Title and diagnostics settings

| Setting | Function |
| --- | --- |
| `game=ios` / `game=android` | Selects which mobile release starts when both are present. |
| `cheats=0` | Hides the Cheats entry in the pause menu. |
| `menu_settings=0` | Hides settings rows that do not fit in the game's own Options menu. |
| `glthread=0` | Disables Mesa glthread (Zink only); game OpenGL calls then run without Mesa's separate GL thread. |
| `thread_layout=0` | Disables the custom thread placement and leaves placement to the console. |
| `profile=1` | Writes per-thread timing information every 600 frames. |
| `profile=2` | iOS only: also samples individual frames longer than 25 ms and writes `frame-samples.txt` when the title exits. |
| `fast_poll=0` | Android only: uses the 1 ms waits requested by the game instead of the shorter 100 μs polling waits. |
| `unsafe_fp=0` | Selects Dynarmic's exact floating-point behaviour instead of faster unsafe optimisations. The default differs between Android and iOS. |
| `skip_tap=0` | Makes the title screen wait for Cross at “Tap To Continue” instead of automatically pressing it. |
| `resolution=WxH` | Sets the iOS game's render resolution, for example `1920x1080`. |

The boot log includes frame-time summaries every 600 frames (minimum, average, maximum and late frames) and identifies frames that take more than two frame intervals.

---

## Status and known limitations

The v1.0.0 release was tested on a PS5 connected to a 3840×2160 display at 60 Hz. These are short verification sessions, not compatibility guarantees or performance promises for every area of the game.

| Configuration | Reported console test |
| --- | --- |
| iOS 2.4.152, Vulkan renderer, 2× 3D render scale and 4× MSAA | 7.5 minutes of gameplay at 60 FPS; reported frame time was 16.7 ms with no late frames, and the game thread took about 10 ms per frame. |
| Android 2.4, Zink renderer | Two sessions of 16 and 17.5 minutes. Menus ran at 100–117 FPS; gameplay varied between 45 and 70 FPS across the reported runs. |

The following items were **not yet tested on a PS5** for the v1.0.0 release:

- Android version with the Vulkan renderer.
- SMAA and RTE texture upscaling.
- Particle and radio timing fixes.
- Draw-distance and detail-distance overrides.
- Button Mapping, Swap Sticks and the More Settings page.
- The Vulkan-renderer fix for characters previously shaded with black-and-white patches was checked on PC, but had not yet been confirmed on console.

**Video playback is not implemented yet.** The loader tells the game that the intro has ended rather than playing the original video.

---

## How it works

| Component | Implementation |
| --- | --- |
| Android CPU | Dynarmic A32 JIT translates the game's ARMv7 code. |
| iOS CPU | Dynarmic A64 JIT translates the game's arm64 code. |
| Android environment | Loader implementations for the Android interfaces used by the game, including bionic libc, pthreads, JNI, EGL/OpenGL ES, assets, logging and audio. |
| iOS environment | Mach-O loading and the required runtime/framework interfaces, including libSystem, libc++, Objective-C runtime, Foundation, UIKit, GLKit, OpenGL ES and GameController. |
| Memory | Guest address space backed by a reserved host range and a guest heap. |
| Graphics | Mesa Zink on RADV, or the title's own Vulkan 1.4 renderer. |
| Audio | OpenAL Soft integration with the PS5 title's audio output. |
| PS5 integration | Native title, display, controller, audio, clock, thread layout and boot logging under `ps5/`. |

The Android and iOS releases remain the original game executables. The project supplies the surrounding compatibility environment and platform integration; it does not include the game's code or assets.

---

## Building from source

### PS5 build

The PS5 build expects sibling checkouts of `PS5_Vulkan`, `PS5_Mesa` and `PS5_PayloadSDK`. Set up the native dependencies and RADV toolchain in `PS5_Vulkan` before building.

```bash
# Check the pinned third-party revisions against upstream.
tools/fetch-deps.sh --check

# Build RADV, Zink and ps5gl from the pinned PS5_Mesa tree and local patches.
ps5/tools/build-mesa.sh

# Build the PS5 title. Output: dist/PPSA99253/
ps5/tools/build.sh

# Verify staged third-party notices.
python3 ps5/tools/stage-notices.py --check dist/PPSA99253

# Create a release archive and SHA-256 manifest.
ps5/tools/make-release-zip.sh vX.Y.Z
```

The pinned PS5_Mesa revision is recorded in `ps5/tools/build-mesa.sh`; the payload SDK is set up by `ps5/tools/setup-sdk.sh`. Other dependencies, including Dynarmic, OpenAL Soft, miniz, RTE, glslang, Vulkan Memory Allocator and libmpg123, are fetched by `tools/fetch-deps.sh`. Console-specific changes are kept under `ps5/patches/`.

### PC test builds

The host programs run the same loader and HLE code off-screen with Mesa. They are development/test tools, not substitutes for the PS5 title.

```bash
tools/fetch-deps.sh
cmake -S . -B build/host -G Ninja \
  -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++
ninja -C build/host gtalcs-host gtalcs-ios-host
```

Example Android test run:

```bash
build/host/gtalcs-host \
  --apk /path/to/your/GTALCS.apk \
  --obb /path/to/folder/with/main.and.patch.obb \
  --data /tmp/lcs-data \
  --frames 3600 --step-ms 16.667 \
  --shot-every 600 --press 600:0:6
```

Example iOS test run:

```bash
build/host/gtalcs-ios-host \
  --bundle /path/to/your/Payload/lcs.app \
  --data /tmp/lcs-ios-data \
  --renderer vulkan \
  --frames 3600 --press A:1300-1306 --shot-at 3000
```

The host programs read `settings.txt` from their `--data` directory. Logs are written to `<data>/boot.log`, screenshots to `<data>/shots/`, and `LCS_WAV=file.wav` can be used to record audio. The Android host also supports scripted button presses with `--press FRAME:BUTTON[:FRAMES]`; the iOS host accepts named button ranges such as `A:1300-1306`.

### Private iOS code-recompilation experiments

The repository contains `tools/recomp64` for experiments that translate functions from a user's own iOS executable into C ahead of time. The generated output contains code from the game and must remain outside the repository. **Builds containing that generated game code must never be published or redistributed.** This path is not part of the public release and has not been tested on a PS5.

---

## Source tree

| Path | Purpose |
| --- | --- |
| `src/core/` | Guest CPU, memory, ELF loading, options and shared loader code. |
| `src/hle/` | Android interfaces implemented by the loader. |
| `src/game/` | Game-facing activity/controller integration and DualSense glyphs. |
| `src/ios/` | iOS Mach-O loading, runtime interfaces and iOS-specific code. |
| `src/gfx/` | Graphics paths, SMAA, RTE integration and renderer support. |
| `src/host/` | PC-side Android test host. |
| `ps5/src/` | Native PS5 title integration. |
| `ps5/patches/` | PS5-specific changes to third-party components. |
| `tests/` | Unit, graphics, translation and host-side tests. |
| `tools/` | Dependency fetching, asset generation and development utilities. |

## Reporting a problem

Before opening an issue:

1. Check whether the problem is already listed in the known limitations above or in the [existing issues](https://github.com/Press5elect/LCS/issues).
2. State whether you are using the Android or iOS release, the renderer (`zink` or `vulkan`), and any relevant non-default settings.
3. Attach the matching `boot.log` and `settings.txt`:
   - Android: `/data/lcs/boot.log` and `/data/lcs/settings.txt`.
   - iOS: `/data/lcs-ios/boot.log` and `/data/lcs-ios/settings.txt`.
4. Copy the log **before starting the title again**, because a later start can replace it.
5. Include the steps that reproduce the problem and, where useful, the approximate in-game location or action.

Do not attach game files, app packages, OBB files, decrypted executables, saves, firmware or keys. Issues should contain enough information to diagnose the loader without sharing copyrighted material.

## Credits and licensing

PS5_GTALCS is based on the work of several projects and authors, including Dynarmic, OpenAL Soft, miniz, libmpg123, Mesa/Zink, glslang, Vulkan Memory Allocator, SMAA and RTE. Their revisions and licence terms are recorded in `NOTICE`, `LICENSE` and the relevant component notices.

The project is licensed under **GPL-3.0-or-later with an additional attribution term**. Anyone conveying Press5elect-authored parts, or a work based on or containing them, must retain the credit **“PS5_GTALCS by Press5elect”** in the locations specified by `NOTICE`. RTE and reused OGBox/Crux2 parts have their own attribution requirements; see the corresponding notices.

The game, its name, trademarks, executable files and assets belong to their respective rights holders. They are not part of this repository or its release archives.

---

**PS5_GTALCS by Press5elect**
