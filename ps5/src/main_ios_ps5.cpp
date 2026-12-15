// PS5_GTALCS - the iOS game in the console title (main_title.cpp picks it): finds the player's iOS app (lcs.app from their IPA),
// runs its arm64 executable on Dynarmic's A64 frontend with OpenGL ES through Zink and RADV
// (ps5gl), and gives the game the DualSense as an extended gamepad (GameController).
//
// The player's files go in one folder, the first of these that has the app or an IPA:
//   the title's game/ folder  /data/lcs-ios/  /mnt/usb0/lcs-ios/  /mnt/usb1/lcs-ios/  /mnt/ext0/lcs-ios/
// holding lcs.app (the folder inside the IPA's Payload/), Payload/lcs.app, or the IPA itself
// (any *.ipa): an IPA is unpacked once, beside itself (on a USB drive, onto that drive). The
// game's own files and saves are kept in /data/lcs-ios/home, the boot log is
// /data/lcs-ios/boot.log.
//
// /data/lcs-ios/settings.txt (optional), one key=value a line:
//   glthread=0           Mesa's glthread off (on: the game's OpenGL calls go to a second thread)
//   unsafe_fp=1          Dynarmic's unsafe FP optimisations (off by default: untested here)
//   skip_tap=0           the title screen's "Tap To Continue" waits for Cross (on: it continues by itself)
//   resolution=WxH       the display size asked for (default 1920x1080)
//   fps=N                frames a second (default: what the game asks for, 60; 0: unpaced, as fast as the
//                        display allows)
//   anisotropy=N         anisotropic texture filtering, 1 to 16 (default 16; 0 or 1: the game's own filtering)
//   render_scale=F       the 3D scene's resolution as a share of the display's (default 1: full; 2: supersampled)
//   msaa=N               multisample anti-aliasing on the 3D scene, 2, 4 or 8 samples (default 0: off;
//                        untested on a console)
//   cheats=0             no Cheats entry in the pause menu (default: there, leading to the game's own
//                        cheats page)
//   smaa=1               SMAA (preset high) on the finished frame (default 0: off; untested on a console)
//   profile=1            every 600 frames, where each thread's frame time goes (the game's code, each import)
//   profile=2            the same, and long frames sampled to <data>/frame-samples.txt at quit (frame_probe.h)
//   texture_upscale=N    the game's textures remade at 2x, 4x or 6x on the GPU by RTE (RTE by Press5elect;
//                        default 0: off; untested on a console)
//   texture_filter=NAME  RTE's filter: edge-lanczos2 (default), lanczos3, easu, easu-rcas, fsrcnn, esr, xbrz
//   texture_memory=N     the most RTE's images may hold, in MiB: 1024 (default), 2048, 3072, 4096, or 0 (Auto:
//                        half the direct memory free at start less 4 GiB, within 1 to 4 GiB)
//   menu_settings=0      these settings not in the game's own Options menu (default 1: Display > Enhancements
//                        and rows of Game Settings); the panel stays either way
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/gfx.h"
#include "gfx/rte_zink.h"
#include "core/options.h"
#include "core/game_fixes.h"
#include "core/options_items.h"
#include "pad_map.h"
#include "ios/recomp/runtime.h"
#include "gfx/smaa.h"
#include "hle/gl_msaa.h"
#include "core/log.h"
#include "core/status_screen.h"
#include "ios/app_ios.h"
#include "ios/cpu64.h"
#include "ios/gamecontroller.h"
#include "ios/ipa.h"
#include "ios/gles64.h"
#include "pacer.h"
#include "core/stream_stats.h"
#include "frame_probe.h"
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
#include <cstdio>
#include <cstdlib>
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
bool is_file(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// The app bundle in dir (lcs.app or Payload/lcs.app), or "".
std::string find_bundle(const std::string& dir) {
    for (const char* sub : {"/lcs.app", "/Payload/lcs.app"})
        if (is_file(dir + sub + "/lcs")) return dir + sub;
    return "";
}

std::string find_ipa(const std::string& dir) {
    std::string found;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 4 && (n.compare(n.size() - 4, 4, ".ipa") == 0 || n.compare(n.size() - 4, 4, ".IPA") == 0)) {
                found = dir + "/" + n;
                break;
            }
        }
        closedir(d);
    }
    return found;
}

void make_dirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); ++i)
        if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0777);
}

ios::gamecontroller::Pad to_game(const pad& p) {
    ios::gamecontroller::Pad g;
    g.connected = true;
    g.a = p.held & PAD_CROSS;
    g.b = p.held & PAD_CIRCLE;
    g.x = p.held & PAD_SQUARE;
    g.y = p.held & PAD_TRIANGLE;
    g.l1 = p.held & PAD_L1;
    g.r1 = p.held & PAD_R1;
    g.up = p.held & PAD_UP;
    g.down = p.held & PAD_DOWN;
    g.left = p.held & PAD_LEFT;
    g.right = p.held & PAD_RIGHT;
    g.menu = p.held & PAD_OPTIONS;
    g.l2 = p.l2;
    g.r2 = p.r2;
    g.lx = p.left_x;
    g.ly = -p.left_y;  // the console's y is down-positive, Apple's up-positive
    g.rx = p.right_x;
    g.ry = -p.right_y;
    return g;
}

// The pad through the options panel (core/options.h): Options + the touch pad open it, and while it
// is open the game gets an idle pad
ios::gamecontroller::Pad through_options(const pad& p) {
    options::Buttons b;
    b.options = p.held & PAD_OPTIONS;
    b.touchpad = p.held & PAD_TOUCH_PAD;
    b.up = p.held & PAD_UP;
    b.down = p.held & PAD_DOWN;
    b.left = p.held & PAD_LEFT;
    b.right = p.held & PAD_RIGHT;
    b.cross = p.held & PAD_CROSS;
    b.circle = p.held & PAD_CIRCLE;
    ios::gamecontroller::Pad g;
    g.connected = true;
    switch (options::update(b)) {
    case options::Pass::All: return to_game(pad_map::apply(p));  // the player's mapping; the panel reads the pad as it is
    case options::Pass::OptionsOnly: g.menu = true; return g;
    case options::Pass::None: break;
    }
    return g;
}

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

bool g_screen = false;  // graphics are up: messages go on the screen too

// Stops here with the reason in the log and, once graphics are up, on the screen
[[noreturn]] void stay(const char* why, const std::vector<std::string>& screen = {}) {
    LOGE("%s", why);
    log::flush();
    for (;;) {
        if (g_screen) status::show("CANNOT START", -1, screen.empty() ? std::vector<std::string>{"SEE /DATA/LCS-IOS/BOOT.LOG"} : screen);
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

}  // namespace

// game_dir: the title's game/ folder (main_title.cpp), looked in first; note: why this game was picked
int lcs_ios_main(const std::string& game_dir, const std::string& note) {
    const std::string data = "/data/lcs-ios";
    make_dirs(data + "/home");
    log::open((data + "/boot.log").c_str());
    LOGI("PS5_GTALCS %s: the iOS game on Dynarmic A64", LCS_VERSION);
    if (!note.empty()) LOGI("title: %s", note.c_str());

    // Graphics first, so the search for the app and the IPA's unpacking are shown on the screen
    auto settings = read_settings(data + "/settings.txt");
    auto flag = [&](const char* key, bool def) { return settings.count(key) ? settings[key] != "0" : def; };
    const bool glthread = flag("glthread", true);
    const bool unsafe_fp = flag("unsafe_fp", false);
    const bool skip_tap = flag("skip_tap", true);
    auto num = [&](const char* key, int def) { return settings.count(key) ? std::atoi(settings[key].c_str()) : def; };
    const int fps = num("fps", -1), anisotropy = num("anisotropy", 16), msaa = num("msaa", 0), smaa = num("smaa", 0);  // fps -1: what the game asks for
    const bool profile = flag("profile", false);
    // Where the threads run (thread_layout=0: the console's own placement): the game's threads off
    // core 0 from their start; the main thread moves onto core 0 alone before the first frame.
    const bool thread_layout = flag("thread_layout", true);
    if (thread_layout) threads::g_start_hook.store(&lcs_pin_other);
    const bool probe = num("profile", 0) == 2;  // profile=2: also sample the long frames (frame_probe.h)
    if (probe) frame_probe::start();
    const float render_scale = settings.count("render_scale") ? std::strtof(settings["render_scale"].c_str(), nullptr) : 1.0f;
    int w = 1920, h = 1080;
    if (settings.count("resolution")) std::sscanf(settings["resolution"].c_str(), "%dx%d", &w, &h);
    LOGI("settings: glthread=%d unsafe_fp=%d skip_tap=%d cheats=%d resolution=%dx%d fps=%s anisotropy=%d render_scale=%.2f msaa=%d "
         "smaa=%d profile=%d",
         glthread, unsafe_fp, skip_tap, flag("cheats", true), w, h, fps < 0 ? "game" : std::to_string(fps).c_str(), anisotropy, render_scale,
         msaa, smaa, profile);
    ios::gl::set_anisotropy(anisotropy);

    // renderer=vulkan: the title's own OpenGL ES on Vulkan 1.4 (untested on the console: off by default)
    const bool vulkan = settings.count("renderer") && settings["renderer"] == "vulkan";
    gfx::select_backend(vulkan ? gfx::Backend::vulkan : gfx::Backend::zink);
    LOGI("settings: renderer=%s", vulkan ? "vulkan" : "zink");
    if (!gfx::init(w, h)) stay("graphics did not start (see the lines above)");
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
    g_screen = true;
    status::show("STARTING", -1, {"LOOKING FOR THE GAME"});

    std::vector<std::string> roots = {"/data/lcs-ios", "/mnt/usb0/lcs-ios", "/mnt/usb1/lcs-ios", "/mnt/ext0/lcs-ios"};
    if (!game_dir.empty()) roots.insert(roots.begin(), game_dir);
    std::string bundle;
    for (const std::string& r : roots) {
        if (!is_dir(r)) continue;
        bundle = find_bundle(r);
        if (bundle.empty()) {
            std::string ipa = find_ipa(r);
            if (ipa.empty()) continue;
            const std::string title = "UNPACKING THE GAME";
            status::show(title, 0, {"OPENING " + ipa.substr(ipa.rfind('/') + 1)});
            bool ok = ios::ipa::unpack(ipa, r, [&](const ios::ipa::Progress& p) {
                status::show(title, ios::ipa::fraction(p), ios::ipa::describe(p));
            });
            if (!ok)
                stay("ipa: the IPA did not unpack (see the lines above)",
                     {"THE IPA DID NOT UNPACK", ipa, "IS THE DRIVE FULL? SEE /DATA/LCS-IOS/BOOT.LOG"});
            bundle = find_bundle(r);
        }
        if (!bundle.empty()) break;
    }
    if (bundle.empty())
        stay("no game found: put the game's IPA, or its APK and two OBB files, in the title's game/ folder "
             "(/data/homebrew/PPSA99253/game/)",
             {"NO GAME FOUND", "PUT THE IPA, OR THE APK AND ITS TWO OBB FILES,", "IN /DATA/HOMEBREW/PPSA99253/GAME/",
              "THEN START THE TITLE AGAIN"});
    LOGI("files: app bundle %s", bundle.c_str());
    status::show("STARTING", -1, {"LOADING THE GAME"});

    ios::app::Config cfg;
    cfg.bundle_dir = bundle;
    cfg.home_dir = data + "/home";
    cfg.width = gfx::width();
    cfg.height = gfx::height();
    cfg.scale = cfg.height >= 2160 ? 4.0 : 2.0;
    cfg.unsafe_fp = unsafe_fp;
    cfg.skip_tap_to_continue = skip_tap;
    cfg.cheats = flag("cheats", true);
    cfg.settings_in_menu = flag("menu_settings", true);
    cfg.render_scale = render_scale;
    cfg.recomp = flag("recomp", false) && ios::recomp::built_in();
    // Quit Game, Yes: the shell closes the title (never exit(): see platform.c)
    cfg.quit = [data] {
        frame_probe::write(data + "/frame-samples.txt");
        log::flush();
        catchReturnFromMain(0);
    };
    LOGI("display: %dx%d, scale %.0f", cfg.width, cfg.height, cfg.scale);
    if (!pad_open()) LOGW("pad: no controller yet (it is looked for again every second)");

    if (!ios::app::boot(cfg)) stay("the game did not start (see the lines above)");
    LOGI("app: the game asks for %d fps", ios::app::preferred_fps());
    log::flush();

    static std::atomic<int> s_frame{0};
    std::thread([] {
        int seen = -1, reported = -1;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            int f = s_frame.load();
            if (f == seen && f != reported && f > 0) {
                LOGW("frame %d is taking over 2 s", f);
                ios::cpu64::report_threads();
                log::flush();
                reported = f;
            }
            seen = f;
        }
    }).detach();

    if (profile) ios::cpu64::set_profiling(true);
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
        live.anisotropy = [](int a) { ios::gl::set_anisotropy(a); };
        live.draw_distance = [](float d) { game_fixes::g_draw_distance.store(d); };
        live.fps = [](int n) { s_fps.store(n); };
        live.default_fps = -1;
        live.both_games = lcs_both_games;
        live.game = "ios";
        live.recomp = ios::recomp::built_in();
        options::init(data + "/settings.txt", options::standard_items(settings, live));
        if (lcs_both_games) options::mirror("game", "/data/lcs/settings.txt");  // the other version's file too
        ios::app::add_settings_rows();
    }
    if (thread_layout) {
        const int e = lcs_pin_current(LCS_GAME_CPUS);
        if (e) LOGI("threads: the game's main thread could not be kept to processors 0x%llx (errno %d)", LCS_GAME_CPUS, e);
        else LOGI("threads: the game's main thread on processors 0x%llx (core 0 alone), its other threads on 0x%llx",
                  LCS_GAME_CPUS, LCS_OTHER_CPUS);
    }
    FramePacer pacer;
    SlowFrames slow;
    double frame_cpu_ms = 0;  // the main thread's CPU time in the game's part of the frame (-1: unknown)
    slow.detail = [&frame_cpu_ms](bool describe) {
        std::string s = ios::cpu64::take_frame_imports(describe);
        if (describe && frame_cpu_ms >= 0) {
            char b[64];
            std::snprintf(b, sizeof b, ", main thread CPU %.1f ms", frame_cpu_ms);
            s += b;
        }
        return s;
    };
    auto t0 = std::chrono::steady_clock::now();
    auto last_flush = t0;
    for (int f = 1;; ++f) {
        const int want = s_fps.load();
        pacer.set_fps(want < 0 ? ios::app::preferred_fps() : want);
        pacer.wait();
        slow.begin();
        const double cpu0 = frame_probe::thread_cpu_ms();
        const auto game_t0 = std::chrono::steady_clock::now();
        if (probe) frame_probe::frame_begin(f);
        pad p{};
        pad_poll(&p);
        s_frame.store(f);
        ios::gamecontroller::set_pad(through_options(p));
        {
            static auto s_last = game_t0;
            pad_map::rumble(std::chrono::duration<float, std::milli>(game_t0 - s_last).count());
            s_last = game_t0;
        }
        ios::app::frame();
        slow.game_done();
        const double cpu1 = frame_probe::thread_cpu_ms();
        frame_cpu_ms = cpu0 >= 0 && cpu1 >= 0 ? cpu1 - cpu0 : -1;
        if (probe)
            frame_probe::frame_end(f, std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - game_t0).count(),
                                   float(frame_cpu_ms));
        gfx::present();
        slow.end(f, pacer.period_ms());
        auto now = std::chrono::steady_clock::now();
        if (f % 600 == 0) {
            if (f % 6000 == 0) {
                char clock[256];
                ps5px_clock_line(clock, sizeof(clock));
                if (clock[0]) LOGI("%s", clock);
            }
            double s = std::chrono::duration<double>(now - t0).count();
            gfx::SwapTimes st;
            if (gfx::swap_times(st))
                LOGI("%d frames, %.1f fps average; %s (last swap: flush %.2f ms, gpu %.2f ms, present %.2f ms)", f,
                     f / s, pacer.report().c_str(), st.flush_ms, st.gpu_ms, st.present_ms);
            else
                LOGI("%d frames, %.1f fps average; %s", f, f / s, pacer.report().c_str());
            LOGI("%d frames: game %s; %s", f, slow.report().c_str(), stream_stats::report().c_str());
            if (const std::string m = ps5mem::line(); !m.empty()) LOGI("%s", m.c_str());
            if (profile) ios::cpu64::report_profile(600);
        }
        if (now - last_flush > std::chrono::seconds(2)) {
            log::flush();
            last_flush = now;
        }
    }
}
