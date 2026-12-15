// PS5_GTALCS - fixes to the game's own code, the same in both versions, each behind a setting.
//
// Rolling resistance at any frame rate: CVehicle::ProcessWheel brakes a wheel that rolls with no
// gas by fWheelFriction / mass (0.1x, 0.2x or 0.6x / (mass + 200) for some vehicles) every frame,
// without the time step that scales the tyres' grip beside it (re3 fixes the same line under
// FIX_BUGS). The PS2 game ran at 30 frames a second, so at 60 a coasting car slowed twice as fast.
// The fix scales that brake by the time step against 30 frames a second's: the game's time step is
// the frame's milliseconds / 20 (1 at 50 frames a second; CTimer::Update), 5/3 at 30, so the factor
// is time step / (5/3) (1 at 30 frames a second, 0.5 at 60). CVehicle::ProcessBikeWheel has the same
// brakes and gets the same fix.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/log.h"

#include <atomic>

namespace lcs::game_fixes {

inline std::atomic<bool> g_rolling_resistance{false};

inline float rolling_resistance_scale(float time_step) {
    if (!g_rolling_resistance.load(std::memory_order_relaxed)) return 1.0f;
    // Only frames shorter than the PS2's are scaled; at 30 frames a second and below the game's own
    // (as gta-stories-recompiled's vcs_physics_timing.cpp does for the PS2 game)
    constexpr float kPs2Step = 50.0f / 30.0f;
    if (!(time_step >= 0.0f) || time_step >= kPs2Step) return 1.0f;
    const float k = time_step / kPs2Step;
    static std::atomic<bool> s_noted{false};
    if (!s_noted.exchange(true)) LOGI("game fixes: rolling resistance: the first brake scaled by %.3f (time step %.3f)", k, time_step);
    return k;
}

}  // namespace lcs::game_fixes
