// PS5_GTALCS - the console title: finds the player's APK and OBB files, starts the game on
// OpenGL ES through Zink and RADV (ps5gl), and feeds it the pad every frame.
//
// The player's files go in one folder, the first of these that has an APK:
//   /data/lcs/  /mnt/usb0/lcs/  /mnt/usb1/lcs/  /mnt/ext0/lcs/
// holding the game's APK (any *.apk) and its two OBB files (main.*.obb, patch.*.obb). The game's
// own files and saves are kept in /data/lcs/files and /data/lcs/saves, the boot log is
// /data/lcs/boot.log.
//
// /data/lcs/settings.txt (optional), one key=value a line:
//   glthread=1   Mesa's glthread: the game's OpenGL calls are handed to a second thread (off by
//                default until a console run shows it helps)
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/cpu.h"
#include "core/gfx.h"
#include "core/log.h"
#include "core/memory.h"
#include "game/app.h"
#include "platform.h"

#include <ps5platform/fp.h>

#include <dirent.h>
#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <thread>

extern "C" void catchReturnFromMain(int status);

using namespace lcs;

#ifndef LCS_VERSION
#define LCS_VERSION "test"
#endif

namespace {

bool is_dir(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// The first *.apk in dir, or "".
std::string find_apk(const std::string& dir) {
    std::string found;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 4 && n.compare(n.size() - 4, 4, ".apk") == 0) {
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
            if (s.size() > 4 && s.compare(s.size() - 4, 4, ".obb") == 0) ++n;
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

// Frame times over a stretch of frames, for the boot log: where each frame went (the game's own
// work on this thread, flushing, waiting for the GPU, presenting) and how long frames were apart.
struct FrameStats {
    int frames = 0;
    double game = 0, game_max = 0, flush = 0, gpu = 0, gpu_max = 0, present = 0, present_max = 0;
    double interval_max = 0;
    int at120 = 0, at60 = 0, at40 = 0, slower = 0;  // frame intervals by the display cadence they made
    void add(double interval, double game_ms, const gfx::SwapTimes& t) {
        ++frames;
        game += game_ms;
        game_max = std::max(game_max, game_ms);
        flush += t.flush_ms;
        gpu += t.gpu_ms;
        gpu_max = std::max(gpu_max, t.gpu_ms);
        present += t.present_ms;
        present_max = std::max(present_max, t.present_ms);
        interval_max = std::max(interval_max, interval);
        if (interval < 10.0) ++at120;
        else if (interval < 18.5) ++at60;
        else if (interval < 26.5) ++at40;
        else ++slower;
    }
    void log_and_reset(int frame, double seconds) {
        if (!frames) return;
        double n = frames;
        LOGI("frames %d: %.1f fps; intervals <=8.3 ms %d, <=16.7 %d, <=25 %d, longer %d (max %.1f ms); "
             "game %.2f ms (max %.2f), flush %.2f, GPU wait %.2f (max %.2f), present %.2f (max %.2f)",
             frame, frames / seconds, at120, at60, at40, slower, interval_max, game / n, game_max,
             flush / n, gpu / n, gpu_max, present / n, present_max);
        *this = FrameStats{};
    }
};

[[noreturn]] void stay(const char* why) {
    // Nothing to run: say why and wait for the player to close the title (the PS button).
    LOGE("%s", why);
    log::flush();
    for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}

}  // namespace

int main() {
    platform_init("LCS");
    ps5_fp_ieee();

    const char* roots[] = {"/data/lcs", "/mnt/usb0/lcs", "/mnt/usb1/lcs", "/mnt/ext0/lcs"};
    std::string folder, apk;
    for (const char* r : roots) {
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
    LOGI("PS5_GTALCS %s: OpenGL ES on Zink on RADV", LCS_VERSION);
    if (apk.empty())
        stay("no APK found: put the game's APK and its two OBB files in /data/lcs/ (or lcs/ on a USB drive)");
    LOGI("files: %s (APK %s, %d OBB files)", folder.c_str(), apk.c_str(), count_obbs(folder));
    if (count_obbs(folder) < 2) LOGW("files: expected main.*.obb and patch.*.obb beside the APK");

    auto settings = read_settings(data + "/settings.txt");
    const bool glthread = settings["glthread"] == "1";
    LOGI("settings: glthread=%d", glthread ? 1 : 0);

    if (!gfx::init(1920, 1080)) stay("graphics did not start (see the lines above)");
    if (glthread) LOGI("gfx: glthread %s", gfx::enable_glthread() ? "on" : "not available");
    app::Config cfg;
    cfg.apk = apk;
    cfg.obb_dir = folder;
    cfg.files_dir = data + "/files";
    cfg.saves_dir = data + "/saves";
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

    using clock = std::chrono::steady_clock;
    auto ms_between = [](clock::time_point a, clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    auto t0 = clock::now();
    auto last = t0, last_flush = t0, stats_start = t0;
    FrameStats stats;
    for (int f = 1;; ++f) {
        auto now = clock::now();
        float ms = float(ms_between(last, now));
        last = now;
        pad p{};
        pad_poll(&p);
        s_frame.store(f);
        app::set_pad(to_game(p));
        app::frame(ms > 100.f ? 100.f : ms);
        auto drawn = clock::now();
        gfx::present();  // waits for the display's vertical blank
        gfx::SwapTimes swap;
        gfx::swap_times(swap);
        if (f > 1) stats.add(ms, ms_between(now, drawn), swap);
        if (f % 600 == 0) {
            auto end = clock::now();
            int counted = stats.frames;
            stats.log_and_reset(f, ms_between(stats_start, end) / 1000.0);
            cpu::report_profile(counted);
            stats_start = end;
        }
        if (now - last_flush > std::chrono::seconds(2)) {
            log::flush();
            last_flush = now;
        }
    }
}
