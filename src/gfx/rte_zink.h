// PS5_GTALCS - texture upscaling by RTE (Runtime Texture Enhancement, RTE by Press5elect) on the
// game's own textures, through Zink's texture hooks (ps5/patches/mesa/0005): each texture whose
// texels stay the same for a second gets an image made on the GPU at 2x, 4x or 6x by the chosen
// filter, and the game's draws sample that image instead. Off unless settings.txt asks for it.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
// RTE's image making and schedule come from OGBox: "OGBox by Press5elect" (see NOTICE).
#pragma once

#include <string>

namespace lcs::gfx::rte_zink {

// After gfx::init, before the game's textures: factor 2, 4 or 6 (anything else: off), filter one
// of RTE's names (edge-lanczos2, lanczos3, easu, easu-rcas, fsrcnn, esr, xbrz). False: off (the
// reason is in the boot log).
bool start(int factor, const std::string& filter);

// Before gfx::shutdown: the hooks go (the images are left to the process's end)
void stop();

}  // namespace lcs::gfx::rte_zink
