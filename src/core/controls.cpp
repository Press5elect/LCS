// PS5_GTALCS - the controller as the player set it up (see controls.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/controls.h"

#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace lcs::controls {

namespace {

const char* const kKeys[kButtons] = {"cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "l3", "r3"};
const char* const kNames[kButtons] = {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "L3", "R3"};

std::atomic<int> g_map[kButtons] = {kCross, kCircle, kSquare, kTriangle, kL1, kR1, kL2, kR2, kL3, kR3};
std::atomic<bool> g_swap{false};

std::mutex g_shake_lock;
float g_strength = 0;   // the setting
float g_left_ms = 0;    // the shake under way: what is left of it
int g_freq = 0;         // and its strength, 0..255
std::atomic<unsigned> g_shakes{0};

// The first shakes in the boot log, whatever the setting (the hooks are seen to work)
void note(const char* what, int duration_ms, int freq) {
    if (++g_shakes <= 8) LOGI("controls: the game shakes the pad (%s): %d ms at %d%s", what, duration_ms, freq, g_strength > 0 ? "" : " (vibration off)");
}

// re3's rule: a longer shake replaces the one under way; a strength of 0 stops it
void start(int duration_ms, int freq, const char* what) {
    std::lock_guard<std::mutex> lock(g_shake_lock);
    note(what, duration_ms, freq);
    if (g_strength <= 0) return;
    if (freq <= 0) {
        g_left_ms = 0;
        g_freq = 0;
        return;
    }
    if (float(duration_ms) > g_left_ms) {
        g_left_ms = float(duration_ms);
        g_freq = std::min(freq, 255);
    }
}

}  // namespace

const char* key_of(int b) { return b >= 0 && b < kButtons ? kKeys[b] : "none"; }
const char* name_of(int b) { return b >= 0 && b < kButtons ? kNames[b] : "Nothing"; }
int button_of(const std::string& key) {
    for (int b = 0; b < kButtons; ++b)
        if (key == kKeys[b]) return b;
    return kNone;
}

void set_map(int b, int as) {
    if (b < 0 || b >= kButtons) return;
    g_map[b] = as >= 0 && as < kButtons ? as : kNone;
}
void set_swap_sticks(bool on) { g_swap = on; }
bool swap_sticks() { return g_swap; }

State apply(const State& in) {
    State out;
    for (int b = 0; b < kButtons; ++b) {
        const int as = g_map[b];
        if (as != kNone) out.v[as] = std::max(out.v[as], in.v[b]);
    }
    return out;
}

void set_vibration(float strength) {
    std::lock_guard<std::mutex> lock(g_shake_lock);
    g_strength = std::clamp(strength, 0.0f, 1.0f);
    if (g_strength <= 0) {
        g_left_ms = 0;
        g_freq = 0;
    }
}

void shake(int duration_ms, int freq) { start(duration_ms, freq, "near"); }

void shake_at(int duration_ms, int freq, float dx, float dy, float dz) {
    if (std::sqrt(dx * dx + dy * dy + dz * dz) < 70.0f) start(duration_ms, freq, "at a distance");
}

void shake_train(float dx, float dy) {
    const float d = std::sqrt(dx * dx + dy * dy);
    if (d >= 70.0f) return;
    std::lock_guard<std::mutex> lock(g_shake_lock);
    note("a train", 100, int((70.0f - d) + 30.0f));
    if (g_strength <= 0) return;
    if (g_left_ms < 100) {
        g_left_ms = 100;
        g_freq = std::min(int((70.0f - d) + 30.0f), 255);
    }
}

void stop_shaking() {
    std::lock_guard<std::mutex> lock(g_shake_lock);
    g_left_ms = 0;
    g_freq = 0;
}

float rumble(float ms) {
    std::lock_guard<std::mutex> lock(g_shake_lock);
    if (g_left_ms <= 0) return 0;
    const float v = g_strength * float(g_freq) / 255.0f;
    g_left_ms = std::max(0.0f, g_left_ms - std::max(ms, 0.0f));
    if (g_left_ms <= 0) g_freq = 0;
    return v;
}

unsigned shakes() { return g_shakes; }

}  // namespace lcs::controls
