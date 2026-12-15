// PS5_GTALCS - the game's particles and radio on the time step, the same in both versions, each
// behind a setting (default off until a console run proves them).
//
// The game's time step is the frame's milliseconds / 20 (CTimer::ms_fTimeStep: 1 at 50 frames a
// second, 5/3 at the PS2's 30). Three things in it count frames instead (checked in both builds'
// code; gta-stories-recompiled finds and fixes the same three in the PS2 game, and these follow its
// approach, re-implemented for the phone builds' code):
//
// 1. CParticle::Update moves a particle by its speed times the time step, and ends it at a time in
//    milliseconds, but changes its brightness (+0x38 against +0x2C), alpha (+0x3A against +0x2D),
//    rotation (+0x3E into +0x40) and size (+0x30 += rate +0x34 x (speed + 1)) by a fixed amount a
//    frame, and steps its picture when the counter +0x3C passes its system's period (+0x42). At 60
//    frames a second smoke and sparks faded and grew twice as fast as on the PS2 and vanished early.
//    Before each Update the rates are scaled by the frame's share of a PS2 frame, with what the
//    integer rates lose carried to the next frame, and the periods lengthened to match.
// 2. The continuous emitters (engine smoke, tyre smoke, wheel dirt, exhaust, splashes, rain,
//    fountains, rotor dust...) call AddParticle once a frame: twice as many particles at 60. Those
//    calls pass at the PS2's rate per emitter, the rest are skipped (as with the pool full).
// 3. cMusicManager::UpdateTrackTimers adds 1 a frame to every station's count, and a station tuned
//    back in starts at count x 33 ms on: at 60 frames a second the radio off the air ran twice as
//    fast as time. It gets whole PS2 frames of the time step instead.
//
// At 30 frames a second and below everything is the game's own.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/memory.h"

#include <atomic>

namespace lcs::timing_fixes {

inline std::atomic<bool> g_particles{false};
inline std::atomic<bool> g_radio{false};

constexpr float kPs2Step = 50.0f / 30.0f;

// The frame's share of a PS2 frame: time step / (5/3) for shorter frames, else 1
float ps2_share(float time_step);

// The radio: how many PS2 frames to add to the stations' counts this frame (1: the game's own)
u32 radio_frames(float time_step);

// Where the particle systems are: a variable holding a pointer to `count` systems of `stride`
// bytes; a system's type at +0, its picture period (u16) at +0x42, its first particle at `list`;
// a particle's next at `next`. Pointers are 8 bytes in the iOS build.
struct ParticleLayout {
    gaddr systems_var = 0;
    bool ptr64 = false;
    u32 count = 82, stride = 0x94, list = 0x90, next = 0x48;
};

// Called just before CParticle::Update, once a frame
void before_particle_update(const ParticleLayout& l, float time_step);

// Whether a continuous emitter's AddParticle call at `site` for `entity` adds its particle
bool emitter_passes(u32 site, u32 entity, float time_step);

// For the log: emitter calls seen and skipped so far
u64 emitter_calls();
u64 emitter_skipped();

}  // namespace lcs::timing_fixes
