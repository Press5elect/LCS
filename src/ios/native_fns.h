// PS5_GTALCS - a few of the game's own library functions run as native code: leaf functions from the
// libraries built into the game (zlib's inflate_fast, libpng's Paeth row filter) that take most of the
// time when the game unpacks PNG images (the pause menu opens with a third of a second of it).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

namespace lcs::ios::macho { struct Image; }

namespace lcs::ios::native {

// Patches each function's entry to call its native version, after checking the function's first
// instructions are the ones expected (another build of the game is left alone). With `verify`, every
// call runs both versions and compares what they wrote (slow: for testing on the PC).
void install(const macho::Image& game, bool verify);

}  // namespace lcs::ios::native
