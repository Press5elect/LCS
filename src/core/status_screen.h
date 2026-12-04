// PS5_GTALCS - a plain status screen drawn before the game runs (unpacking the IPA, a missing app,
// an error): a title, an optional progress bar and a few lines of text, in a built-in 5x7 block
// font, drawn with scissored clears only (no shaders, no textures, no files), then presented.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <string>
#include <vector>

namespace lcs::status {

// Draws one frame on the current GL context's default framebuffer and presents it.
// progress < 0: no bar; otherwise 0..1. Text is shown in capitals; characters the font lacks are
// left blank.
void show(const std::string& title, double progress, const std::vector<std::string>& lines);

}  // namespace lcs::status
