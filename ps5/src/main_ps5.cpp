// PS5_GTALCS - the Android game in the console title (main_title.cpp picks it): finds the player's
// APK and OBB files, starts the game on OpenGL ES through Zink and RADV (ps5gl) or the title's own
// renderer on Vulkan 1.4, and feeds it the pad every frame.
//
// The player's files go in one folder, the first of these that has an APK:
//   the title's game/ folder  /data/lcs/  /mnt/usb0/lcs/  /mnt/usb1/lcs/  /mnt/ext0/lcs/
// holding the game's APK (any *.apk) and its two OBB files (main.*.obb, patch.*.obb). The game's
// own files and saves are kept in /data/lcs/files and /data/lcs/saves, the boot log is
// /data/lcs/boot.log.
//
// /data/lcs/settings.txt (optional), one key=value a line:
//   glthread=0      Mesa's glthread off (on: the game's OpenGL calls go to a second thread)
//   fast_poll=0     the main thread's 1 ms polling sleeps as the game asks (on: 100 us)
//   unsafe_fp=0     Dynarmic's exact floating point (on: its unsafe FP optimisations)
//   skip_tap=0      the title screen's "Tap To Continue" waits for the player (on: it continues by itself)
//   fps=N           frames a second the game runs at (default 60, what it was made for; 0: unpaced, as fast as
//                   the display allows)
//   anisotropy=N    anisotropic texture filtering, 1 to 16 (default 16; 0 or 1: the game's own filtering)
//   render_scale=F  the 3D scene's resolution as a share of the display's (default 1: the display's full
//                   resolution; 2: twice the width and height, supersampled; the game alone drew it at a quarter)
//   draw_distance=F the game's draw distance (default: its own, 1.0 on High detail; above 1 draws farther)
//   detail_distance=F how far detailed models are drawn before the far (LOD) ones, a factor (default 0: the game's)
//   msaa=N          multisample anti-aliasing on the 3D scene, 2, 4 or 8 samples (default 0: off; untested on
//                   a console)
//   cheats=0        no Cheats entry in the pause menu (default: there, leading to the game's own cheats page)
//   smaa=1          SMAA (preset high) on the finished frame (default 0: off; untested on a console)
//   profile=1       every 600 frames, where each thread's frame time goes (the game's code, each import)
//   texture_upscale=N    the game's textures remade at 2x, 4x or 6x on the GPU by RTE (RTE by Press5elect;
//                        default 0: off; untested on a console)
//   texture_filter=NAME  RTE's filter: edge-lanczos2 (default), lanczos3, easu, easu-rcas, fsrcnn, esr, xbrz
//   texture_memory=N     the most RTE's images may hold, in MiB: 1024 (default), 2048, 3072, 4096, or 0 (Auto:
//                        half the direct memory free at start less 4 GiB, within 1 to 4 GiB)
//   menu_settings=0      these settings not in the game's own Options menu (default 1: Display > Enhancements
//                        and rows of Game Settings); the panel stays either way
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/cpu.h"
#include "gfx/rte_zink.h"
#include "core/gfx.h"
#include "core/options.h"
#include "core/options_items.h"
#include "pad_map.h"
#include "gfx/smaa.h"
#include "hle/gl_msaa.h"
#include "core/log.h"
#include "hle/gles.h"
#include "pacer.h"
#include "core/memory.h"
#include "game/app.h"
#include "platform.h"
#include "ps5_clock.h"
#include "thread_layout.h"
#include "core/thread_hook.h"

#include <ps5platform/fp.h>
#include "memory_report.h"

#include <dirent.h>
#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

extern "C" void catchReturnFromMain(int status);
extern bool lcs_both_games;  // main_title.cpp

using namespace lcs;

#ifndef LCS_VERSION
#define LCS_VERSION "test"
#endif

namespace {

bool is_dir(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// Whether name ends in ext (lower case, e.g. ".apk"), in any case: main_title.cpp accepts .APK too
bool ends_with_ci(const std::string& name, const char* ext) {
    const size_t k = std::strlen(ext);
    if (name.size() <= k) return false;
    for (size_t i = 0; i < k; ++i)
        if (std::tolower(static_cast<unsigned char>(name[name.size() - k + i])) != ext[i]) return false;
    return true;
}

// The first *.apk (any case) in dir, or "".
std::string find_apk(const std::string& dir) {
    std::string found;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (ends_with_ci(n, ".apk")) {
                found = dir + "/" + n;
                break;
            }
        }
        closedir(d);
    }
    return found;
}

int count_obbs(const std::string& dir) {
    int n = 0;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string s = e->d_name;
            if (ends_with_ci(s, ".obb")) ++n;
        }
        closedir(d);
    }
    return n;
}

// The console's pad, in the game's numbering (app::Button, app::Axis).
app::Pad to_game(const pad& p) {
    app::Pad g;
    struct { uint32_t ps5; unsigned game; } const map[] = {
        {PAD_CROSS, app::kA},     {PAD_CIRCLE, app::kB},  {PAD_SQUARE, app::kX},
        {PAD_TRIANGLE, app::kY},  {PAD_OPTIONS, app::kStart},
        {PAD_L1, app::kL1},       {PAD_R1, app::kR1},     {PAD_L3, app::kL3},
        {PAD_R3, app::kR3},       {PAD_UP, app::kUp},     {PAD_DOWN, app::kDown},
        {PAD_LEFT, app::kLeft},   {PAD_RIGHT, app::kRight}, {PAD_TOUCH_PAD, app::kBack},
    };
    for (const auto& m : map)
        if (p.held & m.ps5) g.buttons |= 1u << m.game;
    g.axes[app::kLX] = p.left_x;
    g.axes[app::kLY] = p.left_y;
    g.axes[app::kRX] = p.right_x;
    g.axes[app::kRY] = p.right_y;
    g.axes[app::kLT] = p.l2;
    g.axes[app::kRT] = p.r2;
    return g;
}

// The pad through the options panel (core/options.h): Options + the touch pad open it, and while it
// is open the game gets an idle pad
app::Pad through_options(const pad& p) {
    options::Buttons b;
    b.options = p.held & PAD_OPTIONS;
    b.touchpad = p.held & PAD_TOUCH_PAD;
    b.up = p.held & PAD_UP;
    b.down = p.held & PAD_DOWN;
    b.left = p.held & PAD_LEFT;
    b.right = p.held & PAD_RIGHT;
    b.cross = p.held & PAD_CROSS;
    b.circle = p.held & PAD_CIRCLE;
    switch (options::update(b)) {
    case options::Pass::All: return to_game(pad_map::apply(p));  // the player's mapping; the panel reads the pad as it is
    case options::Pass::OptionsOnly: {
        app::Pad g;
        g.buttons = 1u << app::kStart;
        return g;
    }
    case options::Pass::None: break;
    }
    return app::Pad{};
}

// settings.txt: key=value lines; # starts a comment.
std::map<std::string, std::string> read_settings(const std::string& path) {
    std::map<std::string, std::string> out;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        line = line.substr(0, line.find('#'));
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string v) {
            v.erase(0, v.find_first_not_of(" \t\r"));
            v.erase(v.find_last_not_of(" \t\r") + 1);
            return v;
        };
        out[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return out;
}

[[noreturn]] void stay(const char* why) {
    // Nothing to run: say why and wait for the player to close the title (the PS button).
    LOGE("%s", why);
    log::flush();
    for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}

}  // namespace

// game_dir: the title's game/ folder (main_title.cpp), looked in first; note: why this game was picked
int lcs_android_main(const std::string& game_dir, const std::string& note) {
    std::vector<std::string> roots = {"/data/lcs", "/mnt/usb0/lcs", "/mnt/usb1/lcs", "/mnt/ext0/lcs"};
    if (!game_dir.empty()) roots.insert(roots.begin(), game_dir);
    std::string folder, apk;
    for (const std::string& r : roots) {
        apk = find_apk(r);
        if (!apk.empty()) {
            folder = r;
            break;
        }
    }
    const std::string data = "/data/lcs";
    mkdir(data.c_str(), 0777);
    mkdir((data + "/files").c_str(), 0777);
    mkdir((data + "/saves").c_str(), 0777);
    log::open((data + "/boot.log").c_str());
    LOGI("PS5_GTALCS %s: the Android game on Dynarmic A32", LCS_VERSION);
    if (!note.empty()) LOGI("title: %s", note.c_str());
    if (apk.empty())
        stay("no APK found: put the game's APK and its two OBB files in the title's game/ folder or /data/lcs/ "
             "(or lcs/ on a USB drive)");
    LOGI("files: %s (APK %s, %d OBB files)", folder.c_str(), apk.c_str(), count_obbs(folder));
    if (count_obbs(folder) < 2) LOGW("files: expected main.*.obb and patch.*.obb beside the APK");

    auto settings = read_settings(data + "/settings.txt");
    auto on = [&](const char* key) { return settings.count(key) ? settings[key] != "0" : true; };
    auto num = [&](const char* key, int def) { return settings.count(key) ? std::atoi(settings[key].c_str()) : def; };
    const bool glthread = on("glthread");
    auto real = [&](const char* key, float def) { return settings.count(key) ? std::strtof(settings[key].c_str(), nullptr) : def; };
    const int fps = num("fps", 60), anisotropy = num("anisotropy", 16), msaa = num("msaa", 0), smaa = num("smaa", 0);
    const bool profile = settings.count("profile") && settings["profile"] != "0";
    // Where the threads run (thread_layout=0: the console's own placement): the game's threads off
    // core 0 from their start; the main thread moves onto core 0 alone before the first frame.
    const bool thread_layout = on("thread_layout");
    if (thread_layout) threads::g_start_hook.store(&lcs_pin_other);
    const float render_scale = real("render_scale", 1.0f), draw_distance = real("draw_distance", 0.0f);
    LOGI("settings: glthread=%d fast_poll=%d unsafe_fp=%d skip_tap=%d cheats=%d fps=%d anisotropy=%d render_scale=%.2f "
         "draw_distance=%.2f msaa=%d smaa=%d profile=%d",
         glthread, on("fast_poll"), on("unsafe_fp"), on("skip_tap"), on("cheats"), fps, anisotropy, render_scale, draw_distance, msaa, smaa,
         profile);
    gl::set_anisotropy(anisotropy);

    // renderer=vulkan: the title's own OpenGL ES on Vulkan 1.4 (untested on the console: off by default)
    const bool vulkan = settings.count("renderer") && settings["renderer"] == "vulkan";
    gfx::select_backend(vulkan ? gfx::Backend::vulkan : gfx::Backend::zink);
    LOGI("settings: renderer=%s", vulkan ? "vulkan" : "zink");
    if (!gfx::init(1920, 1080)) stay("graphics did not start (see the lines above)");
    if (glthread) LOGI("gfx: glthread %s", gfx::enable_glthread() ? "on" : "not available");
    gl_msaa::request(msaa, gfx::width(), gfx::height());
    gfx::smaa::set_enabled(smaa != 0);
    {
        const int up = num("texture_upscale", 0);
        const std::string filter = settings.count("texture_filter") ? settings["texture_filter"] : "edge-lanczos2";
        const unsigned budget = up ? ps5mem::texture_budget_mib(settings) : 0;
        LOGI("settings: texture_upscale=%d texture_filter=%s texture_memory=%u MiB", up, filter.c_str(), budget);
        if (const std::string m = ps5mem::line(); !m.empty()) LOGI("%s", m.c_str());
        if (up && vulkan) LOGW("rte: not yet on the Vulkan renderer: texture upscaling off");
        else if (up) gfx::rte_zink::start(up, filter, budget);
    }
    app::Config cfg;
    cfg.apk = apk;
    cfg.obb_dir = folder;
    cfg.files_dir = data + "/files";
    cfg.saves_dir = data + "/saves";
    cfg.fast_poll = on("fast_poll");
    cfg.unsafe_fp = on("unsafe_fp");
    cfg.skip_tap_to_continue = on("skip_tap");
    cfg.cheats = on("cheats");
    cfg.settings_in_menu = !settings.count("menu_settings") || settings["menu_settings"] != "0";
    cfg.render_scale = render_scale;
    cfg.draw_distance = draw_distance;
    cfg.width = gfx::width();
    cfg.height = gfx::height();
    // The game's Quit: the shell closes the title (never exit(): see platform.c)
    cfg.quit = [] {
        log::flush();
        catchReturnFromMain(0);
    };
    LOGI("display: %dx%d", cfg.width, cfg.height);
    if (!pad_open()) LOGW("pad: no controller yet (it is looked for again every second)");

    if (!app::boot(cfg)) stay("the game did not start (see the lines above)");

    // Watchdog: a frame that takes over two seconds gets every guest thread's state in the log.
    static std::atomic<int> s_frame{0};
    std::thread([] {
        int seen = -1, reported = -1;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            int f = s_frame.load();
            if (f == seen && f != reported && f > 0) {
                LOGW("frame %d is taking over 2 s", f);
                cpu::report_threads();
                log::flush();
                reported = f;
            }
            seen = f;
        }
    }).detach();

    if (profile) cpu::set_profiling(true);
    static std::atomic<int> s_fps{fps};
    {
        // What the clocks cost on this console (Crux2's probe): clock_gettime(CLOCK_MONOTONIC) is
        // answered from the processor's counter (src/ps5_clock.c, the link wraps it).
        char line[192];
        uint64_t thread_cpu_ns = 0;
        ps5px_clock_probe_line(line, sizeof(line), 200, &thread_cpu_ns);
        if (line[0]) LOGI("%s", line);
    }
    {
        options::Live live;
        live.smaa = [](bool on) { gfx::smaa::set_enabled(on); };
        live.draw_distance = [](float d) { app::set_draw_distance(d); };
        live.anisotropy = [](int a) { gl::set_anisotropy(a); };
        live.fps = [](int n) { s_fps.store(n); };
        live.default_fps = 60;
        live.both_games = lcs_both_games;
        live.game = "android";
        options::init(data + "/settings.txt", options::standard_items(settings, live));
        if (lcs_both_games) options::mirror("game", "/data/lcs-ios/settings.txt");  // the other version's file too
        app::add_settings_rows();
    }
    if (thread_layout) {
        const int e = lcs_pin_current(LCS_GAME_CPUS);
        if (e) LOGI("threads: the game's main thread could not be kept to processors 0x%llx (errno %d)", LCS_GAME_CPUS, e);
        else LOGI("threads: the game's main thread on processors 0x%llx (core 0 alone), its other threads on 0x%llx",
                  LCS_GAME_CPUS, LCS_OTHER_CPUS);
    }
    FramePacer pacer;
    SlowFrames slow;
    auto t0 = std::chrono::steady_clock::now();
    auto last = t0, last_flush = t0;
    for (int f = 1;; ++f) {
        pacer.set_fps(s_fps.load());
        pacer.wait();
        slow.begin();
        auto now = std::chrono::steady_clock::now();
        float ms = std::chrono::duration<float, std::milli>(now - last).count();
        last = now;
        pad p{};
        pad_poll(&p);
        s_frame.store(f);
        app::set_pad(through_options(p));
        pad_map::rumble(ms);
        app::frame(ms > 100.f ? 100.f : ms);
        slow.game_done();
        gfx::present();
        slow.end(f, pacer.period_ms());
        if (f % 600 == 0) {
            if (f % 6000 == 0) {
                char clock[256];
                ps5px_clock_line(clock, sizeof(clock));
                if (clock[0]) LOGI("%s", clock);
            }
            double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            LOGI("%d frames, %.1f fps average; %s", f, f / s, pacer.report().c_str());
            LOGI("%d frames: game %s; %s", f, slow.report().c_str(), stream_stats::report().c_str());
            if (const std::string m = ps5mem::line(); !m.empty()) LOGI("%s", m.c_str());
            if (profile) cpu::report_profile(600, 8);
        }
        if (now - last_flush > std::chrono::seconds(2)) {
            log::flush();
            last_flush = now;
        }
    }
}
