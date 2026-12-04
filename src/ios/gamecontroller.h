// PS5_GTALCS - the iOS build's GameController framework: one extended gamepad (an MFi-style
// controller), fed from the console's DualSense, which the game reads through its own controller
// support (GCController.controllers, extendedGamepad, elements' values, the pause handler).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstdint>

namespace lcs::ios::gamecontroller {

// The pad in Apple's terms: buttons by position (A bottom, B right, X left, Y top).
struct Pad {
    bool connected = false;
    bool a = false, b = false, x = false, y = false;
    bool l1 = false, r1 = false, up = false, down = false, left = false, right = false;
    bool menu = false;           // Options: the controller's pause handler
    float l2 = 0, r2 = 0;        // 0..1
    float lx = 0, ly = 0;        // -1..1, y up
    float rx = 0, ry = 0;
};

void init();
// Any thread; the game reads it on its own (the main thread). The pause handler runs on the
// main queue when menu goes down.
void set_pad(const Pad& p);
// A held down by the title itself (the controller shows as connected meanwhile), whatever the pad
void force_a(bool down);

}  // namespace lcs::ios::gamecontroller
