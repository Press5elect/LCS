// PS5_GTALCS - SMAA (Enhanced Subpixel Morphological Antialiasing, Jimenez et al., MIT licence;
// src/gfx/smaa/) on the finished frame, before it is presented.
//
// The frame in the default framebuffer is copied to a texture, and SMAA's three passes run on it:
// luma edge detection, blending weight calculation (with SMAA's area and search textures) and
// neighbourhood blending, which writes the result back into the default framebuffer. Preset HIGH.
// Every piece of GL state the passes change is put back as the game left it (the game caches its
// GL state). The HUD is in the frame at that point and is smoothed with it.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

namespace lcs::gfx::smaa {

void set_enabled(bool on);  // before the first present
bool enabled();
// From present(), with the game's context current: w x h is the default framebuffer.
// get_proc: the GL's entry points. Logs once whether it runs.
void apply(int w, int h, void* (*get_proc)(const char*));

}  // namespace lcs::gfx::smaa
