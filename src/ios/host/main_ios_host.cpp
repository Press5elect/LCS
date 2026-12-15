// PS5_GTALCS - the iOS build's PC test program: runs the game off screen, writes the boot log and
// screenshots.
//   gtalcs-ios-host --ipa <file.ipa> --data <dir> [--shot-every N]: unpacks the IPA into <dir> with the
//     status screen (a screenshot every N screen updates), then stops
//   gtalcs-ios-host --bundle <Payload/lcs.app> --data <dir> [--frames N] [--fps N] [--press BUTTON:FIRST-LAST]... [--shot-every N] [--trace]
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/gfx.h"
#include "core/options.h"
#include "core/game_fixes.h"
#include "core/options_items.h"
#include "ios/gles64.h"
#include "gfx/smaa.h"
#ifdef LCS_RTE
#include "gfx/rte_zink.h"
#endif
#include "hle/gl_msaa.h"
#include "core/log.h"
#include "core/stream_stats.h"
#include "core/memory.h"
#include "ios/app_ios.h"
#include "ios/cpu64.h"
#include "ios/gamecontroller.h"
#include "ios/ipa.h"
#include "core/status_screen.h"

#include <miniz.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <dlfcn.h>
#include <execinfo.h>
#include <string>
#include <thread>
#include <vector>

#include <csignal>
#include <ctime>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

// --sample FROM-TO FILE: samples the game thread's host instruction pointer every millisecond of its
// CPU time during those frames and writes them to FILE (one hex address a line); with
// PERF_BUILDID_DIR set, Dynarmic's perf map names the guest code at each address
namespace sampler {
constexpr size_t kMax = 1 << 22;
std::vector<unsigned long> g_rips(kMax);
std::vector<int> g_frames(kMax);
std::vector<unsigned> g_svcs(kMax);
std::vector<std::pair<int, float>> g_frame_ms;  // each sampled frame's game time
std::atomic<size_t> g_n{0};
std::atomic<bool> g_on{false};
std::atomic<int> g_frame{0};
timer_t g_timer;
// LCS_SAMPLE_WALL=1: wall-clock samples with the host call stack, to see where the thread waits
bool g_wall = false;
constexpr int kDepth = 14;
std::vector<void*> g_stacks;
void on_prof(int, siginfo_t*, void* uc) {
    if (!g_on.load(std::memory_order_relaxed)) return;
    size_t i = g_n.fetch_add(1, std::memory_order_relaxed);
    if (i < kMax) {
        g_rips[i] = static_cast<unsigned long>(static_cast<ucontext_t*>(uc)->uc_mcontext.gregs[REG_RIP]);
        g_frames[i] = g_frame.load(std::memory_order_relaxed);
        g_svcs[i] = lcs::ios::cpu64::import_in_progress();
        if (g_wall && i < g_stacks.size() / kDepth) backtrace(&g_stacks[i * kDepth], kDepth);
    }
}
void start_on_this_thread() {
    if (const char* w = std::getenv("LCS_SAMPLE_WALL"); w && *w == '1') {
        g_wall = true;
        g_stacks.assign((size_t(1) << 18) * kDepth, nullptr);
        void* warm[4];
        backtrace(warm, 4);  // loads the unwinder before the first signal
    }
    struct sigaction sa {};
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, nullptr);
    sigevent ev{};
    ev.sigev_notify = SIGEV_THREAD_ID;
    ev.sigev_signo = SIGPROF;
    ev._sigev_un._tid = int(syscall(SYS_gettid));
    timer_create(g_wall ? CLOCK_MONOTONIC : CLOCK_THREAD_CPUTIME_ID, &ev, &g_timer);
    itimerspec its{};
    its.it_interval.tv_nsec = its.it_value.tv_nsec = 1000000;
    timer_settime(g_timer, 0, &its, nullptr);
}
// "base ADDR" (the executable's load address, for naming host code), then "S frame rip" for each
// sample and "F frame ms" for each sampled frame's game time
void write(const std::string& file) {
    std::FILE* f = std::fopen(file.c_str(), "w");
    if (!f) return;
    Dl_info info{};
    dladdr(reinterpret_cast<void*>(&write), &info);
    std::fprintf(f, "base %lx\n", reinterpret_cast<unsigned long>(info.dli_fbase));
    const size_t n = std::min(g_n.load(), kMax);
    for (size_t i = 0; i < n; ++i) {
        std::fprintf(f, "S %d %lx%s%s\n", g_frames[i], g_rips[i], g_svcs[i] ? " " : "",
                     g_svcs[i] ? lcs::ios::cpu64::import_name(g_svcs[i]).c_str() : "");
        if (g_wall && i < g_stacks.size() / kDepth) {
            std::fprintf(f, "B");
            for (int d = 0; d < kDepth && g_stacks[i * kDepth + d]; ++d)
                std::fprintf(f, " %lx", reinterpret_cast<unsigned long>(g_stacks[i * kDepth + d]));
            std::fprintf(f, "\n");
        }
    }
    for (const auto& [fr, ms] : g_frame_ms) std::fprintf(f, "F %d %.2f\n", fr, ms);
    std::fclose(f);
}
}  // namespace sampler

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
    ios::app::Config cfg;
    std::string data = "./lcs-ios-data";
    std::set<int> shot_at;
    int frames = 600, shot_every = 0, msaa = 0, smaa = 0, sample_first = 0, sample_last = -1, test_shake = 0;
    std::string rte, renderer = "zink";  // --rte
    std::string sample_file;
    int pace_fps = 0;
    int trace_first = 0, trace_last = -1;  // --trace-frames FIRST-LAST: the import trace for those frames only
    std::vector<unsigned long long> peeks;
    struct Press { std::string button; int first, last; };
    std::string ipa_file;
    std::vector<Press> presses;  // scripted controller input (testing)  // the game's file addresses (0x1xxxxxxxx) to print at the end
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--bundle") cfg.bundle_dir = next();
        else if (a == "--ipa") ipa_file = next();
        else if (a == "--data") data = next();
        else if (a == "--frames") frames = std::atoi(next().c_str());
        else if (a == "--test-shake") test_shake = std::atoi(next().c_str());  // at that frame: the game's StartShake reaches the pad
        else if (a == "--shot-every") shot_every = std::atoi(next().c_str());
        else if (a == "--shot-at") shot_at.insert(std::atoi(next().c_str()));
        else if (a == "--size") std::sscanf(next().c_str(), "%dx%d", &cfg.width, &cfg.height);
        else if (a == "--scale") cfg.scale = std::atof(next().c_str());
        else if (a == "--peek") peeks.push_back(std::strtoull(next().c_str(), nullptr, 0));
        else if (a == "--press") {  // BUTTON:FIRST-LAST (frames), e.g. A:2500-2510; a controller is connected
            char b[16] = {};
            Press pr{};
            if (std::sscanf(next().c_str(), "%15[^:]:%d-%d", b, &pr.first, &pr.last) == 3) {
                pr.button = b;
                presses.push_back(pr);
            }
        }
        else if (a == "--fps") pace_fps = std::atoi(next().c_str());
        else if (a == "--trace") log::set_trace(true);
        else if (a == "--trace-frames") std::sscanf(next().c_str(), "%d-%d", &trace_first, &trace_last);
        else if (a == "--unsafe-fp") cfg.unsafe_fp = true;
        else if (a == "--recomp") cfg.recomp = true;  // the recompiled code, when the build carries it
        else if (a == "--no-native") cfg.native_fns = false;          // the game's zlib and libpng code under Dynarmic
        else if (a == "--native-verify") cfg.native_verify = true;  // each native call checked against the game's code
        else if (a == "--profile") ios::cpu64::set_profiling(true);
        else if (a == "--sample") {
            std::sscanf(next().c_str(), "%d-%d", &sample_first, &sample_last);
            sample_file = next();
        }
        else if (a == "--msaa") msaa = std::atoi(next().c_str());
        else if (a == "--smaa") smaa = 1;
        else if (a == "--rte") rte = next();  // FACTOR[:FILTER], e.g. 4:easu (the ps5gl build)
        else if (a == "--renderer") renderer = next();  // zink or vulkan (the ps5gl build)
        else if (a == "--render-scale") cfg.render_scale = std::strtof(next().c_str(), nullptr);
        else if (a == "--no-cheats") cfg.cheats = false;
        else if (a == "--menu-settings") cfg.settings_in_menu = true;  // the settings as pages of the game's menu
        else if (a == "--no-skip-tap") cfg.skip_tap_to_continue = false;  // "Tap To Continue" waits
        else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }
    std::filesystem::create_directories(data + "/shots");
    cfg.home_dir = data + "/home";
    log::open((data + "/boot.log").c_str());
    LOGI("PS5_GTALCS iOS host build, %dx%d", cfg.width, cfg.height);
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
    {
        // The panel's rows: the data folder's settings.txt, as the console title reads it, then the host's flags
        std::map<std::string, std::string> settings;
        {
            std::ifstream in(data + "/settings.txt");
            std::string line;
            while (std::getline(in, line)) {
                line = line.substr(0, line.find('#'));
                const auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                auto trim = [](std::string v) {
                    v.erase(0, v.find_first_not_of(" \t\r"));
                    v.erase(v.find_last_not_of(" \t\r") + 1);
                    return v;
                };
                settings[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
            }
        }
        settings["smaa"] = smaa ? "1" : "0";
        settings["msaa"] = std::to_string(msaa);
        options::Live live;
        live.smaa = [](bool on) { gfx::smaa::set_enabled(on); };
        live.anisotropy = [](int a) { ios::gl::set_anisotropy(a); };
        live.draw_distance = [](float d) { game_fixes::g_draw_distance.store(d); };
        live.default_fps = -1;
        options::init(data + "/settings.txt", options::standard_items(settings, live));
    }
    if (!ipa_file.empty()) {  // the console title's first start: unpacking with the status screen
        int updates = 0;
        bool ok = ios::ipa::unpack(ipa_file, data, [&](const ios::ipa::Progress& p) {
            status::show("UNPACKING THE GAME", ios::ipa::fraction(p), ios::ipa::describe(p));
            if (shot_every && ++updates % shot_every == 0)
                screenshot(data + "/shots/unpack" + std::to_string(updates) + ".png");
        });
        status::show(ok ? "STARTING" : "CANNOT START", -1, {ok ? "LOADING THE GAME" : "THE IPA DID NOT UNPACK"});
        screenshot(data + "/shots/unpack-end.png");
        log::close();
        return ok ? 0 : 1;
    }
    if (!ios::app::boot(cfg)) {
        LOGE("host: boot failed");
        log::close();
        return 1;
    }
    ios::app::add_settings_rows();
    static std::atomic<int> s_frame{0};
    std::thread([] {
        int seen = -1, reported = -1;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            int f = s_frame.load();
            if (f == seen && f != reported) {
                LOGW("host: frame %d is taking over a second", f);
                ios::cpu64::report_threads();
                reported = f;
            }
            seen = f;
        }
    }).detach();
    auto t0 = std::chrono::steady_clock::now();
    auto next_frame = t0;
    if (!sample_file.empty()) sampler::start_on_this_thread();
    for (int f = 1; f <= frames; ++f) {
        if (!sample_file.empty()) {
            sampler::g_on = f >= sample_first && f <= sample_last;
            sampler::g_frame = f;
            if (f == sample_last + 1 || f == frames) sampler::write(sample_file);
        }
        if (pace_fps > 0) {  // real time: the game's timers and timed screens run as on a device
            next_frame += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1.0 / pace_fps));
            std::this_thread::sleep_until(next_frame);
        }
        s_frame.store(f);
        if (f == test_shake) LOGI("host: test shake: %s", ios::app::test_shake() ? "the game's two shakes reached the pad" : "FAILED");
        if (f == trace_first) { LOGI("host: trace on at frame %d", f); log::set_trace(true); }
        if (f == trace_last + 1) { log::set_trace(false); LOGI("host: trace off at frame %d", f); }
        if (!presses.empty()) {
            ios::gamecontroller::Pad p;
            p.connected = true;
            bool touch = false;  // the touch pad: only the options panel reads it
            for (const auto& pr : presses) {
                if (f < pr.first || f > pr.last) continue;
                const std::string& b = pr.button;
                if (b == "A") p.a = true;
                else if (b == "B") p.b = true;
                else if (b == "X") p.x = true;
                else if (b == "Y") p.y = true;
                else if (b == "UP") p.up = true;
                else if (b == "DOWN") p.down = true;
                else if (b == "LEFT") p.left = true;
                else if (b == "RIGHT") p.right = true;
                else if (b == "MENU") p.menu = true;
                else if (b == "TOUCH") touch = true;
                else if (b == "LUP") p.ly = 1;
                else if (b == "R2") p.r2 = 1;
                else if (b == "RLEFT") p.rx = -1;  // the camera
                else if (b == "RRIGHT") p.rx = 1;
                else if (b == "RUP") p.ry = 1;
                else if (b == "RDOWN") p.ry = -1;
            }
            options::Buttons ob;  // the pad through the options panel, as on the console
            ob.options = p.menu;
            ob.touchpad = touch;
            ob.up = p.up;
            ob.down = p.down;
            ob.left = p.left;
            ob.right = p.right;
            ob.cross = p.a;
            ob.circle = p.b;
            switch (options::update(ob)) {
            case options::Pass::All: break;
            case options::Pass::OptionsOnly: p = {}; p.connected = true; p.menu = true; break;
            case options::Pass::None: p = {}; p.connected = true; break;
            }
            ios::gamecontroller::set_pad(p);
        }
        const auto game_t0 = std::chrono::steady_clock::now();
        ios::app::frame();
        if (sampler::g_on)
            sampler::g_frame_ms.push_back({f, std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - game_t0).count()});
        const bool shot = (shot_every && f % shot_every == 0) || shot_at.count(f);
        if (shot && smaa) screenshot(data + "/shots/frame" + std::to_string(f) + "-before-smaa.png");
        gfx::present();
        // after present: SMAA runs in it, and the off-screen surface keeps its contents
        if (shot) screenshot(data + "/shots/frame" + std::to_string(f) + ".png");
        if (f % 60 == 0) {
            double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            LOGI("host: %d frames, %.1f fps average", f, f / s);
        }
        if (f % 600 == 0) {
            LOGI("host: %d frames: %s", f, stream_stats::report().c_str());
            ios::cpu64::report_profile(600);
        }
    }
    ios::cpu64::report_threads();
    for (auto a : peeks) {  // debugging: the game's globals, by their address in the file
        lcs::gaddr g = lcs::gaddr(a - 0x100000000ull + ios::app::game_slide());
        LOGI("host: [0x%llx] = %08x %08x %08x %08x", a, lcs::mem::read<lcs::u32>(g), lcs::mem::read<lcs::u32>(g + 4),
             lcs::mem::read<lcs::u32>(g + 8), lcs::mem::read<lcs::u32>(g + 12));
    }
    LOGI("host: done");
    log::close();
    std::_Exit(0);
}
