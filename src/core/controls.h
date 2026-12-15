// PS5_GTALCS - the controller as the player set it up, the same in both versions:
//
// - Button mapping: what each of the DualSense's face buttons, shoulder buttons, triggers and stick
//   buttons does in the game, as the function of another of them (or nothing). The D-pad, Options
//   and the touch pad stay as they are: the menus and the settings panel need them.
// - Swap sticks: the left stick moves the camera and the right one walks and steers.
// - Vibration: the game's own shakes, which the phone versions still make but do nothing with
//   (CPad::StartShake, StartShake_Distance, StartShake_Train and StopShaking are empty there),
//   sent to the DualSense's motors with the III engine's rules (re3, pad.cpp): a shake lasts
//   `duration` milliseconds at strength `freq` (0..255), a longer one replaces a shorter one, a
//   distant one (explosions, gunfire) only within 70 units of the camera, a train's by its
//   distance.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <string>

namespace lcs::controls {

// The buttons that can be mapped, in the order of their rows
enum Button : int { kCross, kCircle, kSquare, kTriangle, kL1, kR1, kL2, kR2, kL3, kR3, kButtons };
constexpr int kNone = -1;

const char* key_of(int b);    // "cross" ... ("none" for kNone); the settings' values
const char* name_of(int b);   // "Cross" ... ("Nothing" for kNone)
int button_of(const std::string& key);  // kNone when it is none of them

// Physical button b acts as button `as` (kNone: does nothing)
void set_map(int b, int as);
void set_swap_sticks(bool on);
bool swap_sticks();

// One reading: each button 0..1 (the triggers analogue, the others 0 or 1)
struct State {
    float v[kButtons] = {};
};
// The reading as the game should see it: each mapped button's value goes to the button it acts
// as (the larger where two meet)
State apply(const State& in);
// A trigger counts as pressed for a digital button from here (XInput's
// XINPUT_GAMEPAD_TRIGGER_THRESHOLD, 30 of 255)
constexpr float kPressed = 30.0f / 255.0f;

// ---- Vibration ------------------------------------------------------------------------------------
void set_vibration(float strength);  // 0: off, 1: as the game asks
// The game's calls (any thread)
void shake(int duration_ms, int freq);
void shake_at(int duration_ms, int freq, float dx, float dy, float dz);  // d: from the camera
void shake_train(float dx, float dy);                                    // d: from the camera, 2D
void stop_shaking();
// Once a frame, from the loop that reads the pad: ms since the last call; the large motor's
// strength now (0..1). The small motor is not used, as on the PS2.
float rumble(float ms);
// Shakes started so far (the PC hosts log it)
unsigned shakes();

}  // namespace lcs::controls
