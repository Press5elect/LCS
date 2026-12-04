// PS5_GTALCS - the iOS build's OpenGL ES layer.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

namespace lcs::ios::gl {
bool load();
void set_anisotropy(int level);  // 0/1: the game's own filtering; up to 16 (the GPU's maximum)  // fills the entry point table from gfx::get_proc; call with the main context current
}  // namespace lcs::ios::gl
