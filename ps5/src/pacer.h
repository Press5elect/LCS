// PS5_GTALCS - frame pacing: the game's frames start at the rate it was made for (60 a second),
// not as fast as the display allows. Both games time their cutscenes, animation and sound for
// that rate; unpaced, they ran anywhere from 60 to 120 frames a second (the boot logs of
// test-5c2e188: averages from 61 to 114 fps). A frame that starts up to one period late keeps the
// schedule (the next one starts at its own time, less than a period later); one that starts more
// than a period late is not caught up: the schedule starts afresh from it, a full period on.
//
// Each report gives the time between frame starts over the last interval (min / average / max)
// and how many frames took over 1.5 periods, so a log shows how even the frame rate was.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/log.h"
#include "core/stream_stats.h"

#include <chrono>
#include <functional>
#include <cstdio>
#include <string>
#include <thread>

namespace lcs {

class FramePacer {
public:
    using clock = std::chrono::steady_clock;

    // fps <= 0: unpaced
    void set_fps(int fps) {
        if (fps == fps_) return;
        fps_ = fps;
        period_ = fps > 0 ? std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / fps))
                          : clock::duration::zero();
        next_ = clock::time_point{};
    }
    int fps() const { return fps_; }
    double period_ms() const { return fps_ > 0 ? 1000.0 / fps_ : 1000.0 / 60; }

    // Before a frame: waits for its start time, then records the time since the last start
    void wait() {
        if (period_ > clock::duration::zero()) {
            auto now = clock::now();
            if (next_ == clock::time_point{} || now - next_ > period_) next_ = now;  // late: start afresh
            if (now < next_) {
                // sleep most of the way, then the last stretch exactly
                if (next_ - now > std::chrono::milliseconds(2)) std::this_thread::sleep_until(next_ - std::chrono::milliseconds(2));
                while (clock::now() < next_) std::this_thread::yield();
            }
            next_ += period_;
        }
        auto start = clock::now();
        if (last_ != clock::time_point{}) {
            double ms = std::chrono::duration<double, std::milli>(start - last_).count();
            if (ms < min_) min_ = ms;
            if (ms > max_) max_ = ms;
            sum_ += ms;
            ++count_;
            if (period_ > clock::duration::zero() && ms > 1.5 * std::chrono::duration<double, std::milli>(period_).count())
                ++late_;
        }
        last_ = start;
    }

    // The interval's frame times, then starts a new interval
    std::string report() {
        char b[160];
        if (!count_) return "no frames";
        std::snprintf(b, sizeof b, "frame time %.1f / %.1f / %.1f ms (min / average / max), %d of %d frames late%s",
                      min_, sum_ / count_, max_, late_, count_, fps_ > 0 ? "" : " (unpaced)");
        min_ = 1e9;
        max_ = sum_ = 0;
        count_ = late_ = 0;
        return b;
    }

private:
    int fps_ = 0;
    clock::duration period_{};
    clock::time_point next_{}, last_{};
    double min_ = 1e9, max_ = 0, sum_ = 0;
    int count_ = 0, late_ = 0;
};

// Where each frame's time went: the game's frame (its code and the calls it makes) and the
// present. A frame over twice the period gets a line of its own (at most ten per 600 frames),
// with the time spent in that frame decoding textures and reading files (stream_stats.h): the
// evidence for what a hitch was.
class SlowFrames {
public:
    using clock = std::chrono::steady_clock;
    // Called at each frame's end on the game's thread: more for a logged slow frame's line (its
    // argument set), and the frame's own counts started again
    std::function<std::string(bool)> detail;
    void begin() {
        t0_ = clock::now();
        tex0_ = stream_stats::textures().total_ns.load();
        rd0_ = stream_stats::reads().total_ns.load();
    }
    void game_done() { t1_ = clock::now(); }
    void end(int frame, double period_ms) {
        const auto t2 = clock::now();
        const double game = std::chrono::duration<double, std::milli>(t1_ - t0_).count();
        const double present = std::chrono::duration<double, std::milli>(t2 - t1_).count();
        game_sum_ += game;
        present_sum_ += present;
        if (game > game_max_) game_max_ = game;
        if (present > present_max_) present_max_ = present;
        ++n_;
        const bool log = game + present > 2 * period_ms && logged_ < 10;
        const std::string more = detail ? detail(log) : std::string();
        if (log) {
            ++logged_;
            const double tex = (stream_stats::textures().total_ns.load() - tex0_) / 1e6;
            const double rd = (stream_stats::reads().total_ns.load() - rd0_) / 1e6;
            LOGI("slow frame %d: %.1f ms (game %.1f, present %.1f); in it: textures decoded %.1f ms, file reads %.1f ms%s%s",
                 frame, game + present, game, present, tex, rd, more.empty() ? "" : ", ", more.c_str());
        }
    }
    // "X / Y ms (average / max), present X / Y ms", then starts a new interval
    std::string report() {
        char b[160];
        std::snprintf(b, sizeof b, "%.1f / %.1f ms (average / max), present %.1f / %.1f ms, %d slow frames logged",
                      n_ ? game_sum_ / n_ : 0.0, game_max_, n_ ? present_sum_ / n_ : 0.0, present_max_, logged_);
        game_sum_ = present_sum_ = game_max_ = present_max_ = 0;
        n_ = logged_ = 0;
        return b;
    }

private:
    clock::time_point t0_{}, t1_{};
    std::uint64_t tex0_ = 0, rd0_ = 0;
    double game_sum_ = 0, present_sum_ = 0, game_max_ = 0, present_max_ = 0;
    int n_ = 0, logged_ = 0;
};

}  // namespace lcs
