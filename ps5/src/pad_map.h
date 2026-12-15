// PS5_GTALCS - the DualSense through the player's controller settings (core/controls.h), the same
// for both versions: the button mapping and the swapped sticks before the pad goes to the game, and
// the game's shakes on the motors.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/controls.h"
#include "core/options.h"
#include "platform.h"

#include <cmath>
#include <cstdint>

namespace lcs::pad_map {

// The pad as the game should see it: the sticks swapped if the player chose so, and the mapped
// buttons in `held` and the triggers (L2 and R2 only through l2 and r2, as the game reads them)
inline pad apply(pad p) {
    if (controls::swap_sticks()) {
        std::swap(p.left_x, p.right_x);
        std::swap(p.left_y, p.right_y);
    }
    static const std::uint32_t kBits[controls::kButtons] = {PAD_CROSS, PAD_CIRCLE, PAD_SQUARE, PAD_TRIANGLE, PAD_L1,
                                                            PAD_R1,    0,          0,          PAD_L3,       PAD_R3};
    controls::State in;
    for (int b = 0; b < controls::kButtons; ++b) in.v[b] = (p.held & kBits[b]) ? 1.0f : 0.0f;
    in.v[controls::kL2] = p.l2;
    in.v[controls::kR2] = p.r2;
    const controls::State out = controls::apply(in);
    std::uint32_t mask = 0;
    for (std::uint32_t bit : kBits) mask |= bit;
    p.held &= ~mask;
    for (int b = 0; b < controls::kButtons; ++b)
        if (kBits[b] && out.v[b] >= controls::kPressed) p.held |= kBits[b];
    p.l2 = out.v[controls::kL2];
    p.r2 = out.v[controls::kR2];
    return p;
}

// Once a frame: the game's shakes on the large motor (nothing while the settings panel is open)
inline void rumble(float ms) {
    static float s_last = 0;
    float v = controls::rumble(ms);
    if (options::is_open()) v = 0;
    if (std::fabs(v - s_last) < 1e-3f) return;
    s_last = v;
    pad_vibrate(v, 0);
}

}  // namespace lcs::pad_map
