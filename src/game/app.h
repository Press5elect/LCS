// PS5_GTALCS - what the Android activity did: load the game, hand it its folders and screen, and
// call it once per frame.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <functional>
#include <string>

namespace lcs::app {

struct Config {
    std::string apk;        // the player's APK
    std::string obb_dir;    // folder holding main.*.obb and patch.*.obb
    std::string files_dir;  // the game's external files folder (downloaded data, settings)
    std::string saves_dir;  // its private folder (saves)
    int width = 1920, height = 1080;
    std::function<void()> quit;  // the game's Quit (the menu's): close the program; empty: ignored
    bool fast_poll = false;      // the main thread's short polling sleeps at 100 us (libc_misc.cpp)
    bool unsafe_fp = false;      // Dynarmic's unsafe floating-point optimisations (cpu::set_unsafe_fp)
    bool skip_tap_to_continue = true;  // the title screen's "Tap To Continue" answered with a press of A
};

// The game's own gamepad numbering (what its Java side passed to onJoyButtonDown/Up after mapping
// Android key codes; read from GTAGLview.getJoypadButtonFromKeyCode in the APK).
enum Button : unsigned {
    kA = 0, kB = 1, kX = 2, kY = 3, kStart = 4, kL1 = 6, kR1 = 7,
    kUp = 8, kDown = 9, kLeft = 10, kRight = 11, kL3 = 12, kR3 = 13, kBack = 14, kMenu = 15,
};
// Axes as the Java side passed them to setJoyAxis: sticks -1..1 (down and right positive),
// triggers 0..1.
enum Axis : unsigned { kLX = 0, kLY = 1, kRX = 2, kRY = 3, kLT = 4, kRT = 5 };
struct Pad {
    unsigned buttons = 0;  // bit n = Button n
    float axes[6] = {};
};

bool boot(const Config& cfg);  // on the render thread, with the GL context current
void frame(float ms);          // one viewOnDrawFrame; ms: time since the last frame
void set_pad(const Pad& pad);  // the pad's state for the next frame (changes are sent as events)
void pause();
void resume();

}  // namespace lcs::app
