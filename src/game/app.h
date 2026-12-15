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
    // The 3D scene's resolution, as a share of the display's: 1 draws it at the display's full
    // resolution, 2 at twice the width and height (supersampling). The game itself caps the scene
    // at 1920 pixels wide and lowers it again on its Low and Medium detail levels.
    float render_scale = 1.0f;
    // The game's draw distance multiplier (m_PrefsDrawDistance: 0.5 Low, 0.75 Medium, 1.0 High);
    // 0 leaves it to the game.
    float draw_distance = 0.0f;
    // The CPU's maximum clock the game is told (kHz), which sets its device class and so its
    // default detail level: the console's 3.5 GHz makes it AndroidVeryHigh (High detail).
    unsigned cpu_max_khz = 3500000;
    // A Cheats entry in the pause menus, leading to the game's own cheats page
    bool cheats = true;
    // The title's settings as pages of the game's own Options menu (add_settings_rows, once the
    // settings are read); the options panel stays
    bool settings_in_menu = false;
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
void set_pad(const Pad& pad);
// The game's draw distance from now on (0: the game's own again, from its next detail change)
void set_draw_distance(float d);  // the pad's state for the next frame (changes are sent as events)
// The settings panel's rows (core/options) as pages of the game's menu, with settings_in_menu;
// after options::init
void add_settings_rows();
// PC hosts' check: calls the game's own CPad::StartShake(pad 0, 300 ms, 150) and StartShake_Distance
// at the camera; true when both reached core/controls
bool test_shake();
void pause();
void resume();

}  // namespace lcs::app
