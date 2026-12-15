// PS5_GTALCS - where a long frame's time goes on the console, for the iOS title (profile=2).
//
// Each frame that takes longer than kAfterMs is sampled: a thread of its own interrupts the game's
// main thread every millisecond (SIGUSR2), and the handler keeps the instruction it was at. At
// quit, everything goes to one file, <data>/frame-samples.txt, written once:
//   "base ADDR"           where on_signal is loaded, to name the title's own code offline
//   "S FRAME RIP"         a sample
//   "F FRAME MS CPU_MS"   a sampled frame's time, and the main thread's CPU time in it
//   "M START SIZE NAME"   each block Dynarmic compiled (a64_<guest PC>_...), to name game code
// Off unless asked for: an interrupted system call on the main thread returns early, which the
// game's own calls already allow for (usleep, reads), but it is a change in behaviour.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/log.h"

#include <ps5platform/context.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <pthread.h>
#include <string>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

extern "C" void dynarmic_perf_map_enable(bool on);
extern "C" void dynarmic_perf_map_each(void (*fn)(const void* start, std::size_t size, const char* name, void* user),
                                       void* user);

namespace lcs::frame_probe {

// The calling thread's CPU time in milliseconds (-1: the console does not tell)
inline double thread_cpu_ms() {
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return -1;
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

namespace detail {
constexpr double kAfterMs = 25;         // a frame is sampled once it has run this long
constexpr std::size_t kMax = 1u << 20;  // samples kept (8 MiB of addresses)
inline std::vector<unsigned long> g_rips;
inline std::vector<int> g_frames;
inline std::atomic<std::size_t> g_n{0};
inline std::atomic<int> g_frame{0};
inline std::atomic<bool> g_in_frame{false}, g_on{false};
inline std::atomic<long long> g_frame_t0{0};  // steady_clock nanoseconds
inline pthread_t g_main;
struct FrameRow { int frame; float ms, cpu_ms; };
inline std::vector<FrameRow> g_rows;     // main thread only
inline std::size_t g_n_at_begin = 0;     // main thread only

inline void on_signal(int, siginfo_t*, void* uc) {
    const std::size_t i = g_n.fetch_add(1, std::memory_order_relaxed);
    if (i >= kMax) return;
    g_rips[i] = static_cast<unsigned long>(static_cast<ucontext_t*>(uc)->uc_mcontext.mc_rip);
    g_frames[i] = g_frame.load(std::memory_order_relaxed);
}

inline long long now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace detail

// From the main thread, before the first frame
inline void start() {
    using namespace detail;
    g_rips.assign(kMax, 0);
    g_frames.assign(kMax, 0);
    g_main = pthread_self();
    struct sigaction sa {};
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGUSR2, &sa, nullptr) != 0) {
        LOGW("probe: no signal handler (%d); frames are not sampled", errno);
        return;
    }
    dynarmic_perf_map_enable(true);
    g_on = true;
    std::thread([] {
        int failures = 0;
        for (;;) {
            usleep(1000);
            if (!g_in_frame.load(std::memory_order_acquire)) continue;
            if ((now_ns() - g_frame_t0.load(std::memory_order_relaxed)) / 1e6 < kAfterMs) continue;
            if (pthread_kill(g_main, SIGUSR2) != 0 && ++failures == 1) LOGW("probe: the main thread could not be signalled");
        }
    }).detach();
    LOGI("probe: frames over %.0f ms are sampled every millisecond; %s at quit", kAfterMs, "frame-samples.txt");
}

inline bool on() { return detail::g_on.load(); }

// Around the game's part of each frame, on the main thread; cpu_ms from thread_cpu_ms()
inline void frame_begin(int frame) {
    using namespace detail;
    g_n_at_begin = g_n.load();
    g_frame = frame;
    g_frame_t0 = now_ns();
    g_in_frame.store(true, std::memory_order_release);
}
inline void frame_end(int frame, float ms, float cpu_ms) {
    using namespace detail;
    g_in_frame.store(false, std::memory_order_release);
    if (g_n.load() != g_n_at_begin) g_rows.push_back({frame, ms, cpu_ms});
}

// At quit: the one file
inline void write(const std::string& path) {
    using namespace detail;
    if (!g_on) return;
    g_on = false;
    // Quit comes from inside a frame: the sampling thread stops signalling before the file is written
    g_in_frame.store(false, std::memory_order_release);
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (!f) {
        LOGW("probe: %s could not be written", path.c_str());
        return;
    }
    std::vector<char> buf(1 << 20);
    std::setvbuf(f, buf.data(), _IOFBF, buf.size());
    std::fprintf(f, "base %lx\n", reinterpret_cast<unsigned long>(&on_signal));
    const std::size_t n = std::min(g_n.load(), kMax);
    for (std::size_t i = 0; i < n; ++i) std::fprintf(f, "S %d %lx\n", g_frames[i], g_rips[i]);
    for (const auto& r : g_rows) std::fprintf(f, "F %d %.2f %.2f\n", r.frame, r.ms, r.cpu_ms);
    dynarmic_perf_map_each(
        [](const void* start, std::size_t size, const char* name, void* user) {
            std::fprintf(static_cast<std::FILE*>(user), "M %lx %zx %s\n", reinterpret_cast<unsigned long>(start), size, name);
        },
        f);
    std::fclose(f);
    LOGI("probe: %zu samples in %zu frames written to %s", n, g_rows.size(), path.c_str());
}

}  // namespace lcs::frame_probe
