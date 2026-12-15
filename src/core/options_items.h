// PS5_GTALCS - the rows of the options panel (core/options.h), the same in both titles: what each
// setting of settings.txt offers, its default, and how a live one is applied.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/controls.h"
#include "core/game_fixes.h"
#include "core/timing_fixes.h"
#include "core/options.h"

#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace lcs::options {

struct Live {
    std::function<void(bool)> smaa;
    std::function<void(float)> draw_distance;  // empty: the row is left out
    std::function<void(int)> anisotropy;
    std::function<void(int)> fps;
    int default_fps = 60;  // the iOS title: -1, the rate the game asks for
    bool recomp = false;   // the build carries the game's code recompiled (iOS, private builds)
    bool both_games = false;  // the console title found both the iOS and the Android game: the Game row
    const char* game = "ios";  // the version running: what the Game row shows
};

// settings: settings.txt as read at start
inline std::vector<Item> standard_items(const std::map<std::string, std::string>& settings, const Live& live) {
    auto get = [&](const char* key, const char* def) {
        auto it = settings.find(key);
        return it == settings.end() ? std::string(def) : it->second;
    };
    // A number in the file matches a choice by value ("1.0" is the choice "1")
    auto match = [](Item& it) {
        char* end = nullptr;
        const double v = std::strtod(it.value.c_str(), &end);
        if (end == it.value.c_str()) return;
        for (const auto& c : it.choices)
            if (std::strtod(c.value.c_str(), nullptr) == v) it.value = c.value;
    };
    std::vector<Item> items;
    auto add = [&](Item it) {
        match(it);
        items.push_back(std::move(it));
    };
    const std::vector<Choice> on_off = {{"0", "Off"}, {"1", "On"}};

    add({"smaa", "SMAA anti-aliasing", "Smooths jagged edges on the whole picture (preset High).", on_off,
         get("smaa", "0"), true, [f = live.smaa](const std::string& v) { if (f) f(v != "0"); }});
    add({"msaa", "MSAA anti-aliasing", "Multisampling on the 3D scene.",
         {{"0", "Off"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"}}, get("msaa", "0"), false, {}});
    add({"render_scale", "3D resolution", "The 3D scene's resolution as a share of the display's (above 100%: supersampled).",
         {{"0.5", "50%"}, {"0.75", "75%"}, {"1", "100%"}, {"1.5", "150%"}, {"2", "200%"}}, get("render_scale", "1"), false, {}});
    if (live.draw_distance)
        add({"draw_distance", "Draw distance", "How far the game draws (Game: its own, from the detail level).",
             {{"0", "Game"}, {"1", "100%"}, {"1.25", "125%"}, {"1.5", "150%"}, {"2", "200%"}}, get("draw_distance", "0"), true,
             [f = live.draw_distance](const std::string& v) { f(std::strtof(v.c_str(), nullptr)); }});
    if (live.draw_distance) items.back().apply(items.back().value);  // from the start too
    add({"detail_distance", "Detail distance",
         "How far detailed buildings and objects are drawn before the simple far ones replace them (Game: the "
         "detail level's own).",
         {{"0", "Game"}, {"1.5", "150%"}, {"2", "200%"}, {"3", "300%"}}, get("detail_distance", "0"), true,
         [](const std::string& v) { game_fixes::g_detail_distance.store(std::strtof(v.c_str(), nullptr)); }});
    items.back().apply(items.back().value);
    add({"anisotropy", "Texture filtering", "Anisotropic filtering, for textures loaded from now on.",
         {{"1", "Off"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"}, {"16", "16x"}}, get("anisotropy", "16"), true,
         [f = live.anisotropy](const std::string& v) { if (f) f(std::atoi(v.c_str())); }});
    add({"texture_upscale", "Texture upscaling", "RTE by Press5elect: the game's textures remade at 2x, 4x or 6x on the GPU.",
         {{"0", "Off"}, {"2", "2x"}, {"4", "4x"}, {"6", "6x"}}, get("texture_upscale", "0"), false, {}});
    add({"texture_filter", "Upscaling filter", "How RTE remakes the textures (Texture upscaling on).",
         {{"edge-lanczos2", "Edge Lanczos-2", "Edge L2"}, {"lanczos3", "Lanczos-3"}, {"easu", "FSR1 EASU", "EASU"},
          {"easu-rcas", "FSR1 EASU + RCAS", "EASU+RCAS"}, {"fsrcnn", "FSRCNN"}, {"esr", "Real-ESRGAN", "ESRGAN"},
          {"xbrz", "xBRZ (pixel art)", "xBRZ"}},
         get("texture_filter", "edge-lanczos2"), false, {}});
    add({"texture_memory", "Upscaling memory", "The most RTE's images may hold (6x needs more than 1 GiB; Auto: from the memory free).",
         {{"1024", "1 GiB"}, {"2048", "2 GiB"}, {"3072", "3 GiB"}, {"4096", "4 GiB"}, {"0", "Auto"}}, get("texture_memory", "1024"),
         false, {}});
    std::vector<Choice> rates = {{"30", "30"}, {"60", "60"}, {"0", "Unlimited"}};
    if (live.default_fps < 0) rates.insert(rates.begin(), {"-1", "Game"});
    add({"fps", "Frame rate", "Frames a second the game runs at (60: what it was made for).", rates,
         get("fps", std::to_string(live.default_fps).c_str()), true,
         [f = live.fps](const std::string& v) { if (f) f(std::atoi(v.c_str())); }});
    // The controller (core/controls.h): applied at once, and from the start
    auto live_add = [&](Item it) {
        match(it);
        bool known = false;
        for (const auto& c : it.choices) known = known || c.value == it.value;
        if (it.apply) it.apply(known ? it.value : it.choices.front().value);
        items.push_back(std::move(it));
    };
    live_add({"vibration", "Vibration", "The game's shakes (crashes, explosions, gunfire, trains) on the DualSense's motors.",
              {{"0", "Off"}, {"0.5", "50%"}, {"1", "100%"}}, get("vibration", "0"), true,
              [](const std::string& v) { controls::set_vibration(std::strtof(v.c_str(), nullptr)); }});
    live_add({"swap_sticks", "Swap sticks", "The left stick moves the camera, the right one walks and steers.", on_off,
              get("swap_sticks", "0"), true, [](const std::string& v) { controls::set_swap_sticks(v != "0"); }});
    for (int b = 0; b < controls::kButtons; ++b) {
        std::vector<Choice> as;
        for (int t = 0; t < controls::kButtons; ++t) as.push_back({controls::key_of(t), controls::name_of(t)});
        as.push_back({"none", "Nothing"});
        const std::string key = std::string("map_") + controls::key_of(b);
        live_add({key, std::string(controls::name_of(b)) + " button",
                  std::string("What ") + controls::name_of(b) + " does in the game: the job of the button chosen (or nothing).",
                  as, get(key.c_str(), controls::key_of(b)), true,
                  [b](const std::string& v) { controls::set_map(b, controls::button_of(v)); }});
    }
    live_add({"rolling_fix", "60 fps car physics fix", "Coasting cars and bikes slow down as at 30 fps whatever the frame rate (the game's brake had no time step).",
              on_off, get("rolling_fix", "0"), true,
              [](const std::string& v) { game_fixes::g_rolling_resistance = v != "0"; }});
    live_add({"particle_fix", "60 fps particle fix", "Smoke, sparks and splashes fade, grow and appear at the 30 fps rate whatever the frame rate (the game counted frames).",
              on_off, get("particle_fix", "0"), true,
              [](const std::string& v) { timing_fixes::g_particles = v != "0"; }});
    live_add({"radio_fix", "60 fps radio fix", "Stations you are not listening to play on in real time, not twice as fast at 60 fps (the game counted frames).",
              on_off, get("radio_fix", "0"), true,
              [](const std::string& v) { timing_fixes::g_radio = v != "0"; }});
    add({"cheats", "Cheats in the pause menu", "A Cheats entry after Resume, leading to the game's own cheats page.",
         on_off, get("cheats", "1"), false, {}});
    add({"menu_settings", "Settings in the game's menu", "These settings also in the game's Options menu: Display > Enhancements, and Game Settings.",
         on_off, get("menu_settings", "1"), false, {}});
    if (live.both_games)
        add({"game", "Game", "Which version of the game the title starts when it has both (from the next start).",
             {{"ios", "iOS"}, {"android", "Android"}}, std::string(live.game), false, {}});
    add({"renderer", "Renderer", "How the game's OpenGL ES is drawn: Mesa's GL on Zink, or the title's own on Vulkan 1.4 (testing).",
         {{"zink", "Zink"}, {"vulkan", "Vulkan 1.4"}}, get("renderer", "zink"), false, {}});
    add({"glthread", "GL on its own thread", "Mesa's glthread: the game's GL calls run beside the game.", on_off,
         get("glthread", "1"), false, {}});
    add({"thread_layout", "Game thread on its own core", "The game's main thread alone on core 0, its other threads elsewhere (as OGBox and Crux2 do).",
         on_off, get("thread_layout", "1"), false, {}});
    if (live.recomp)
        add({"recomp", "Recompiled game code", "The game's code as native code made ahead of time, instead of translated while it runs (testing).",
             on_off, get("recomp", "0"), false, {}});
    add({"profile", "Performance log", "Every 600 frames, where each thread's time goes, in the boot log.", on_off,
         get("profile", "0"), false, {}});
    return items;
}

}  // namespace lcs::options
