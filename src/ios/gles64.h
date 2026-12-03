// PS5_GTALCS - the iOS build's OpenGL ES layer.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

namespace lcs::ios::gl {
bool load();  // fills the entry point table from gfx::get_proc; call with the main context current
}  // namespace lcs::ios::gl
