// PS5_GTALCS - draws the options panel (core/options.h) over the finished frame, at present.
// Text in DejaVu Sans Bold (gfx/font.inc, tools/make-font.py); every piece of GL state it changes
// is put back as the game left it.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

namespace lcs::gfx::options_draw {

// w x h: the default framebuffer; draws only while the panel is open
void draw(int w, int h, void* (*get_proc)(const char*));

}  // namespace lcs::gfx::options_draw
