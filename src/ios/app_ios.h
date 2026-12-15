// PS5_GTALCS - the iOS build's start: what UIKit and the app delegate did. Loads the game's
// executable (and its own mpg123 framework), runs its initialisers, launches AppDelegateBase (the
// Objective-C base of the app delegate, whose Rockstar-online calls are empty), and drives
// GLKit's frame loop.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <functional>
#include <string>

namespace lcs::ios::app {

struct Config {
    std::string bundle_dir;  // the app bundle on the host (Payload/lcs.app from the player's IPA)
    std::string home_dir;    // the app's sandbox on the host (Documents, Library: saves, settings)
    int width = 1920, height = 1080;
    double scale = 2.0;      // pixels per point the game is told (its interface scales with it)
    bool unsafe_fp = false;
    bool skip_tap_to_continue = true;  // the title screen's "Tap To Continue" answered with a press of A
    std::function<void()> quit;  // the menu's Quit Game, Yes: close the program; empty: logged only
    // The 3D scene's resolution as a share of the display's (1: full, 2: supersampled); the game
    // itself caps the scene at 1920 pixels wide.
    float render_scale = 1.0f;
    // A Cheats entry in the pause menus, leading to the game's own cheats page
    bool cheats = true;
    // The title's settings as pages of the game's own Options menu (add_settings_rows, once the
    // settings are read); the quick-settings panel stays
    bool settings_in_menu = false;
    // The game's code as statically recompiled C (a private build that carries it: ios/recomp)
    bool recomp = false;
    bool native_fns = true;   // zlib's inflate_fast and libpng's Paeth filter as native code
    bool native_verify = false;  // ...each call checked against the game's code (the PC host)
};

bool boot(const Config& cfg);  // on the render thread, with the GL context current
void frame();                  // one GLKit frame: the run loop's work, -update, -glkView:drawInRect:
int preferred_fps();
// Where the game's executable was loaded: its file address 0x100000000 + a is at guest a + slide.
unsigned game_slide();
// The settings panel's rows (core/options) as pages of the game's menu, with settings_in_menu;
// once, after options::init
void add_settings_rows();
// PC hosts' check: calls the game's own CPad::StartShake (pad 0, 300 ms, 150) and
// StartShake_Distance at the camera; true when both reached core/controls
bool test_shake();

}  // namespace lcs::ios::app
