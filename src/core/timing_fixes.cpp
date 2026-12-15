// PS5_GTALCS - see timing_fixes.h.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/timing_fixes.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace lcs::timing_fixes {

float ps2_share(float time_step) {
    if (!(time_step > 0.0f) || time_step >= kPs2Step) return 1.0f;
    return time_step / kPs2Step;
}

namespace {
double g_radio_frames = 0.0;  // PS2 frames not yet given to the counts (one music manager)
}

u32 radio_frames(float time_step) {
    if (!g_radio.load(std::memory_order_relaxed)) {
        g_radio_frames = 0.0;
        return 1;
    }
    if (!std::isfinite(time_step)) return 1;
    g_radio_frames += std::clamp(double(time_step) / kPs2Step, 0.0, 1.0);
    const u32 add = u32(g_radio_frames);
    g_radio_frames -= add;
    static std::atomic<bool> s_noted{false};
    if (!s_noted.exchange(true))
        LOGI("timing fixes: the radio off the air advances on the time step (step %.3f)", time_step);
    return add;
}

namespace {

std::mutex g_lock;  // the game's main thread is the only caller; the lock is for safety
u32 g_frame = 0;    // Update calls so far

// ---- the particles' rates ----------------------------------------------------------------------
constexpr u32 kRates[3] = {0x38, 0x3A, 0x3E};  // brightness fade, alpha fade, rotation (s16)

struct Slot {
    u32 destroy = 0;                 // +0x20: the particle's end time; a new particle has another
    s16 orig[3] = {}, wrote[3] = {}; // the game's rates, what was written
    float carry[3] = {};
    float orig_rate = 0, wrote_rate = 0;  // the size rate +0x34
    u32 seen = 0;
};
std::unordered_map<gaddr, Slot> g_slots;

struct Period {
    bool valid = false;
    u16 orig = 0, wrote = 0;
};
std::vector<Period> g_periods;
bool g_was_scaling = false;

s16 dither(s16 orig, float k, float& carry) {
    if (k >= 1.0f) {
        carry = 0;
        return orig;
    }
    const float want = float(orig) * k + carry;
    const float whole = std::trunc(want);
    carry = want - whole;
    return s16(whole);
}

gaddr read_ptr(gaddr a, bool ptr64) { return ptr64 ? gaddr(mem::read<u64>(a)) : mem::read<u32>(a); }

void scale_particle(gaddr p, u32 type, float k, float step) {
    Slot& s = g_slots[p];
    const u32 destroy = mem::read<u32>(p + 0x20);
    s16 cur[3];
    for (int i = 0; i < 3; ++i) cur[i] = mem::read<s16>(p + kRates[i]);
    const float rate = mem::read<float>(p + 0x34);
    bool fresh = s.seen == 0 || s.destroy != destroy || rate != s.wrote_rate;
    for (int i = 0; i < 3 && !fresh; ++i) fresh = cur[i] != s.wrote[i];
    if (fresh) {
        s.destroy = destroy;
        for (int i = 0; i < 3; ++i) s.orig[i] = cur[i], s.carry[i] = 0;
        s.orig_rate = rate;
    }
    s.seen = g_frame;
    for (int i = 0; i < 3; ++i) {
        s.wrote[i] = dither(s.orig[i], k, s.carry[i]);
        mem::write<s16>(p + kRates[i], s.wrote[i]);
    }
    // Size: Update adds rate x (speed x step + 1) a frame; the PS2 added rate x (speed x 5/3 + 1)
    // per 1/30 s. Shrinking rates are only scaled.
    float r = s.orig_rate;
    if (k < 1.0f && r != 0.0f) {
        const float vx = mem::read<float>(p + 0x10), vy = mem::read<float>(p + 0x14), vz = mem::read<float>(p + 0x18);
        float speed = std::sqrt(vx * vx + vy * vy + vz * vz);
        if (type == 0x21 || type == 0x41) speed *= 2.0f;  // Update doubles it for these
        r = r > 0.0f ? r * k * (speed * kPs2Step + 1.0f) / (speed * step + 1.0f) : r * k;
    }
    s.wrote_rate = r;
    mem::write<float>(p + 0x34, r);
}

// ---- the emitters -------------------------------------------------------------------------------
struct Emitter {
    float sum = 1.0f;  // a first call passes
    u32 frame = 0;
};
std::unordered_map<u64, Emitter> g_emitters;
std::unordered_map<u64, u32> g_calls_this_frame;
u32 g_calls_frame = ~0u;
std::atomic<u64> g_calls{0}, g_skipped{0};

}  // namespace

void before_particle_update(const ParticleLayout& l, float step) {
    std::lock_guard lk(g_lock);
    ++g_frame;
    const bool on = g_particles.load(std::memory_order_relaxed);
    float k = on ? ps2_share(step) : 1.0f;
    const bool scaling = k < 1.0f;
    // Off, or at 30 frames a second and below: one walk at 1 puts the game's rates back
    if (!scaling && !g_was_scaling) return;
    g_was_scaling = scaling;
    if (!l.systems_var) return;
    const gaddr systems = read_ptr(l.systems_var, l.ptr64);
    if (!systems) return;
    if (g_periods.size() != l.count) g_periods.assign(l.count, {});
    static std::atomic<bool> s_noted{false};
    if (scaling && !s_noted.exchange(true))
        LOGI("timing fixes: particles on the time step (step %.3f, rates x%.3f)", step, k);
    for (u32 t = 0; t < l.count; ++t) {
        const gaddr sys = systems + t * l.stride;
        // The picture lasts period + 2 frames (the counter counts to it, then resets the frame after)
        Period& per = g_periods[t];
        const u16 cur = mem::read<u16>(sys + 0x42);
        if (!per.valid || cur != per.wrote) per = {true, cur, cur};
        if (per.orig) {
            const float frames = (per.orig + 2.0f) / k - 2.0f;
            per.wrote = k >= 1.0f ? per.orig : u16(std::clamp(std::lround(frames), 1l, 0xFFFFl));
            mem::write<u16>(sys + 0x42, per.wrote);
        }
        const u32 type = mem::read<u32>(sys);
        gaddr p = read_ptr(sys + l.list, l.ptr64);
        for (u32 n = 0; p && n < 4096; ++n) {
            scale_particle(p, type, k, step);
            p = read_ptr(p + l.next, l.ptr64);
        }
    }
    // Particles no longer on any list were freed by the last Update
    for (auto it = g_slots.begin(); it != g_slots.end();)
        it = it->second.seen != g_frame ? g_slots.erase(it) : std::next(it);
}

bool emitter_passes(u32 site, u32 entity, float step) {
    g_calls.fetch_add(1, std::memory_order_relaxed);
    if (!g_particles.load(std::memory_order_relaxed)) return true;
    const float k = ps2_share(step);
    if (k >= 1.0f) return true;
    std::lock_guard lk(g_lock);
    if (g_frame != g_calls_frame) {
        g_calls_frame = g_frame;
        g_calls_this_frame.clear();
        if ((g_frame & 0x3FF) == 0)  // forget emitters not seen for a while
            for (auto it = g_emitters.begin(); it != g_emitters.end();)
                it = g_frame - it->second.frame > 600 ? g_emitters.erase(it) : std::next(it);
    }
    // One emitter: the call site, the entity, and which of that pair's calls this frame it is
    const u64 key = u64(site) << 32 | entity;
    const u32 nth = g_calls_this_frame[key]++;
    Emitter& e = g_emitters[key ^ (u64(nth) * 0x9E3779B97F4A7C15ull)];
    if (g_frame - e.frame > 30) e.sum = 1.0f;  // one that stopped starts again as on the PS2
    e.frame = g_frame;
    e.sum += k;
    if (e.sum < 1.0f + 1e-4f) {
        g_skipped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    e.sum = std::min(e.sum - 1.0f, 1.0f);
    return true;
}

u64 emitter_calls() { return g_calls.load(std::memory_order_relaxed); }
u64 emitter_skipped() { return g_skipped.load(std::memory_order_relaxed); }

}  // namespace lcs::timing_fixes
