// PS5_GTALCS - frame pacing: the game's frames start at the rate it was made for (60 a second),
// not as fast as the display allows. Both games time their cutscenes, animation and sound for
// that rate; unpaced, they ran anywhere from 60 to 120 frames a second (the boot logs of
// test-5c2e188: averages from 61 to 114 fps). A frame that runs late is not caught up: the next
// one starts a full period after it.
//
// Each report gives the time between frame starts over the last interval (min / average / max)
// and how many frames took over 1.5 periods, so a log shows how even the frame rate was.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <chrono>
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

}  // namespace lcs
