// PS5_GTALCS - the GLES2/EGL layer.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/memory.h"

#include <string>

namespace lcs::gl {
bool load();  // fills the entry point table from gfx::get_proc; call with the main context current
const std::string& extensions();
void set_anisotropy(int level);  // 0/1: the game's own filtering; up to 16 (the GPU's maximum)
}  // namespace lcs::gl

namespace lcs::hle {
lcs::u32 egl_main_context_handle();
void egl_set_current_main();  // the render thread: the main context is the game's current one
}  // namespace lcs::hle
