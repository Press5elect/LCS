// PS5_GTALCS - the PC test build: runs the game off screen, writes the boot log and screenshots.
//   gtalcs-host --apk GTALCS.apk --obb <dir> --data <dir> [--frames N] [--shot-every N] [--trace]
//               [--press FRAME:BUTTON[:FRAMES]]...
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/cpu.h"
#include "core/gfx.h"
#include "gfx/smaa.h"
#ifdef LCS_RTE
#include "gfx/rte_zink.h"
#endif
#include "hle/gl_msaa.h"
#include "core/memory.h"
#include "core/log.h"
#include "game/app.h"
#include "core/options.h"
#include "core/options_items.h"

#include <miniz.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace lcs;

namespace {

void screenshot(const std::string& path) {
    std::vector<std::uint8_t> rgba;
    if (!gfx::read_frame(rgba)) return;
    size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(rgba.data(), gfx::width(), gfx::height(), 4, &len);
    if (!png) return;
    if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(png, 1, len, f);
        std::fclose(f);
        LOGI("host: screenshot %s", path.c_str());
    }
    mz_free(png);
}

}  // namespace

int main(int argc, char** argv) {
    app::Config cfg;
    std::string data = "./lcs-data";
    std::set<int> shot_at;
    int frames = 600, shot_every = 0, msaa = 0, smaa = 0, test_shake = 0;
    std::string rte, renderer = "zink";  // --rte
    bool glthread = false;  // --glthread: Mesa's glthread (the ps5gl build)
    bool profile = false;   // --profile: a line a thread every 600 frames (cpu::report_profile)
    float step_ms = 0;   // --step-ms: a fixed frame time passed to the game (and slept), 0 = real time
    // --press F:B[:N]: hold button B (the game's numbering, app::Button) from frame F for N frames.
    struct Press { int frame, button, length; };
    std::vector<Press> presses;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--apk") cfg.apk = next();
        else if (a == "--obb") cfg.obb_dir = next();
        else if (a == "--data") data = next();
        else if (a == "--frames") frames = std::atoi(next().c_str());
        else if (a == "--test-shake") test_shake = std::atoi(next().c_str());  // at that frame: the game's StartShake reaches the pad
        else if (a == "--shot-every") shot_every = std::atoi(next().c_str());
        else if (a == "--shot-at") shot_at.insert(std::atoi(next().c_str()));
        else if (a == "--size") std::sscanf(next().c_str(), "%dx%d", &cfg.width, &cfg.height);
        else if (a == "--trace") log::set_trace(true);
        else if (a == "--glthread") glthread = true;
        else if (a == "--fast-poll") cfg.fast_poll = true;
        else if (a == "--unsafe-fp") cfg.unsafe_fp = true;
        else if (a == "--no-cheats") cfg.cheats = false;
        else if (a == "--menu-settings") cfg.settings_in_menu = true;  // the settings as pages of the game's menu
        else if (a == "--no-skip-tap") cfg.skip_tap_to_continue = false;  // "Tap To Continue" waits
        else if (a == "--profile") profile = true;
        else if (a == "--msaa") msaa = std::atoi(next().c_str());
        else if (a == "--smaa") smaa = 1;
        else if (a == "--rte") rte = next();  // FACTOR[:FILTER], e.g. 4:easu (the ps5gl build)
        else if (a == "--renderer") renderer = next();  // zink or vulkan (the ps5gl build)
        else if (a == "--render-scale") cfg.render_scale = std::strtof(next().c_str(), nullptr);
        else if (a == "--draw-distance") cfg.draw_distance = std::strtof(next().c_str(), nullptr);
        else if (a == "--cpu-khz") cfg.cpu_max_khz = unsigned(std::strtoul(next().c_str(), nullptr, 10));
        else if (a == "--step-ms") step_ms = std::strtof(next().c_str(), nullptr);
        else if (a == "--press") {
            Press p{0, 0, 6};
            std::sscanf(next().c_str(), "%d:%d:%d", &p.frame, &p.button, &p.length);
            presses.push_back(p);
        }
        else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }
    std::filesystem::create_directories(data + "/files");
    std::filesystem::create_directories(data + "/saves");
    std::filesystem::create_directories(data + "/shots");
    cfg.files_dir = data + "/files";
    cfg.saves_dir = data + "/saves";
    log::open((data + "/boot.log").c_str());
    LOGI("PS5_GTALCS host build, %dx%d", cfg.width, cfg.height);

    cpu::set_profiling(profile);
    gfx::select_backend(renderer == "vulkan" ? gfx::Backend::vulkan : gfx::Backend::zink);
    if (!gfx::init(cfg.width, cfg.height)) return 1;
    gl_msaa::request(msaa, gfx::width(), gfx::height());
    gfx::smaa::set_enabled(smaa != 0);
#ifdef LCS_RTE
    if (!rte.empty() && renderer != "vulkan") {
        const auto colon = rte.find(':');
        gfx::rte_zink::start(std::atoi(rte.c_str()), colon == std::string::npos ? "" : rte.substr(colon + 1));
    }
#endif
    if (glthread) LOGI("host: glthread %s", gfx::enable_glthread() ? "on" : "not available");
    if (!app::boot(cfg)) {
        LOGE("host: boot failed");
        log::close();
        return 1;
    }
    if (cfg.settings_in_menu) {  // the console's rows, from <data>/settings.txt (nothing live on the PC)
        std::map<std::string, std::string> settings;
        if (std::FILE* f = std::fopen((data + "/settings.txt").c_str(), "r")) {
            char line[256];
            while (std::fgets(line, sizeof line, f)) {
                std::string l(line);
                l = l.substr(0, l.find('#'));  // a comment, as options::save keeps them after a value
                const auto eq = l.find('=');
                if (eq == std::string::npos) continue;
                auto trim = [](std::string v) {
                    v.erase(0, v.find_first_not_of(" \t\r\n"));
                    v.erase(v.find_last_not_of(" \t\r\n") + 1);
                    return v;
                };
                settings[trim(l.substr(0, eq))] = trim(l.substr(eq + 1));
            }
            std::fclose(f);
        }
        options::init(data + "/settings.txt", options::standard_items(settings, options::Live{}));
        app::add_settings_rows();
    }
    // Watchdog: when a frame takes over 400 ms, report what every guest thread is doing.
    static std::atomic<int> s_frame{0};
    std::thread([] {
        int seen = -1, reported = -1;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            int f = s_frame.load();
            if (f == seen && f != reported && f > 0) {
                LOGW("host: frame %d is taking over 400 ms", f);
                cpu::report_threads();
                reported = f;
            }
            seen = f;
        }
    }).detach();
    auto t0 = std::chrono::steady_clock::now();
    auto last = t0;
    for (int f = 1; f <= frames; ++f) {
        float ms;
        if (step_ms > 0) {
            // Paced like a display at that rate, so the game's own clocks agree with the frame time
            // (a frame that ran late is not made up for).
            auto due = last + std::chrono::microseconds(int(step_ms * 1000));
            std::this_thread::sleep_until(due);
            auto now = std::chrono::steady_clock::now();
            last = now > due + std::chrono::milliseconds(100) ? now : due;
            ms = step_ms;
        } else {
            auto now = std::chrono::steady_clock::now();
            ms = std::chrono::duration<float, std::milli>(now - last).count();
            last = now;
        }
        app::Pad pad;
        for (const Press& p : presses)
            if (f >= p.frame && f < p.frame + p.length) pad.buttons |= 1u << p.button;
        s_frame.store(f);
        if (f == test_shake) LOGI("host: test shake: %s", app::test_shake() ? "the game's two shakes reached the pad" : "FAILED");
        app::set_pad(pad);
        app::frame(ms > 100.f ? 100.f : ms);
        // The picture is read before it is presented: after a swap a swapchain's next image holds
        // nothing yet.
        const bool shot = (shot_every && f % shot_every == 0) || shot_at.count(f);
        if (shot && smaa) screenshot(data + "/shots/frame" + std::to_string(f) + "-before-smaa.png");
        gfx::present();
        // after present: SMAA runs in it, and the off-screen surface keeps its contents
        if (shot) screenshot(data + "/shots/frame" + std::to_string(f) + ".png");
        if (f % 60 == 0) {
            double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            LOGI("host: %d frames, %.1f fps average", f, f / s);
            if (profile && f % 600 == 0) cpu::report_profile(600);
        }
        if (f % 600 == 0 || f == frames) cpu::report_threads();
        // LCS_PEEK=off,off,...: bytes of the game image (offsets from its load address), for diagnosis.
        if (const char* pk = std::getenv("LCS_PEEK"); pk && (f <= 3 || f % 100 == 0)) {
            std::string line;
            for (const char* p = pk; *p;) {
                char* end;
                unsigned long off = std::strtoul(p, &end, 16);
                char b[32];
                std::snprintf(b, sizeof b, " %lx=%02x", off, *mem::ptr<u8>(layout::kImageBase + u32(off)));
                line += b;
                p = *end ? end + 1 : end;
            }
            LOGI("peek f%d:%s", f, line.c_str());
        }
    }
    LOGI("host: done");
    log::close();
    std::_Exit(0);  // guest threads are still running; the title ends as the shell would end it
}
