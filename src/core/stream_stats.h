// PS5_GTALCS - what the game's streaming costs: the time spent decoding textures on upload and
// reading files, counted on every thread and reported with the frame times (report()), so a boot
// log shows whether a slow stretch of frames came with texture decoding or file reads.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <x86intrin.h>

namespace lcs::stream_stats {

struct Counter {
    std::atomic<std::uint64_t> calls{0}, bytes{0}, ns{0}, max_ns{0};
    std::atomic<std::uint64_t> total_ns{0};  // never reset: a frame's share is the difference
    void add(std::uint64_t b, std::uint64_t t) {
        total_ns.fetch_add(t, std::memory_order_relaxed);
        calls.fetch_add(1, std::memory_order_relaxed);
        bytes.fetch_add(b, std::memory_order_relaxed);
        ns.fetch_add(t, std::memory_order_relaxed);
        std::uint64_t m = max_ns.load(std::memory_order_relaxed);
        while (t > m && !max_ns.compare_exchange_weak(m, t, std::memory_order_relaxed)) {}
    }
    // "N calls, X MB, Y ms (longest Z ms)", then zeroes the counter
    std::string take(const char* what) {
        const std::uint64_t c = calls.exchange(0), b = bytes.exchange(0), t = ns.exchange(0), m = max_ns.exchange(0);
        char s[160];
        std::snprintf(s, sizeof s, "%s %llu, %.1f MB, %.1f ms (longest %.1f ms)", what, (unsigned long long)c, b / 1048576.0,
                      t / 1e6, m / 1e6);
        return s;
    }
};

inline Counter& textures() { static Counter c; return c; }  // compressed textures decoded on upload
inline Counter& reads() { static Counter c; return c; }     // file reads (fread, read, pread)

// Nanoseconds per TSC tick, measured once (2 ms). The TSC is read instead of the clock because a
// timer runs around every file read, two million of them in the game's first load, and a clock read
// costs several times a TSC read (on the console a clock read can be a system call).
inline double ns_per_tick() {
    static const double r = [] {
        using clock = std::chrono::steady_clock;
        const auto t0 = clock::now();
        const std::uint64_t c0 = __rdtsc();
        while (clock::now() - t0 < std::chrono::milliseconds(2)) {}
        const double ns = std::chrono::duration<double, std::nano>(clock::now() - t0).count();
        return ns / double(__rdtsc() - c0);
    }();
    return r;
}

// Times a scope and adds it to a counter
class Timer {
public:
    Timer(Counter& c, std::uint64_t bytes) : c_(c), bytes_(bytes), t0_(__rdtsc()) {}
    void set_bytes(std::uint64_t b) { bytes_ = b; }
    ~Timer() { c_.add(bytes_, std::uint64_t(double(__rdtsc() - t0_) * ns_per_tick())); }

private:
    Counter& c_;
    std::uint64_t bytes_;
    std::uint64_t t0_;
};

// For the frame report: the interval's texture decoding and file reading
inline std::string report() { return textures().take("textures decoded") + "; " + reads().take("file reads"); }

}  // namespace lcs::stream_stats
