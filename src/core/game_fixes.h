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
//
// Draw distance and detail distance (both default: the game's own):
// - draw distance: the camera's far clip, the weather's (CTimeCycle, up to 2000 units) times the
//   setting. The Android build has its own multiplier for it (CMenuManager::m_PrefsDrawDistance,
//   which RslCameraBeginUpdate applies); the iOS build has none, so the title scales the far clip
//   where the game sets it each frame.
// - detail distance: how far detailed models are drawn before the far (LOD) ones replace them:
//   the camera's LODDistMultiplier, 70 / field of view times the detail level's scale (3 on High)
//   times CRenderer::ms_lodDistScale (1), times the setting. The spawning distance beside it
//   (GenerationDistMultiplier) stays the game's.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/log.h"

#include <atomic>

namespace lcs::game_fixes {

inline std::atomic<bool> g_rolling_resistance{false};
inline std::atomic<float> g_draw_distance{0.0f};    // 0: the game's own
inline std::atomic<float> g_detail_distance{0.0f};  // 0: the game's own

// The factor on the game's far clip (iOS) or LOD multiplier (both), and a note the first time
inline float distance_factor(const std::atomic<float>& setting, const char* what) {
    const float f = setting.load(std::memory_order_relaxed);
    if (!(f > 0.0f)) return 1.0f;
    static std::atomic<int> s_noted{0};
    const int bit = &setting == &g_draw_distance ? 1 : 2;
    if (!(s_noted.fetch_or(bit) & bit)) LOGI("game fixes: %s x%.2f", what, f);
    return f;
}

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
