// PS5_GTALCS - the statically recompiled game code (tools/recomp64) in the iOS title: each
// recompiled function's first instruction becomes svc #(kSvcBase + i), and Dynarmic hands the
// call to the C function. Code that was not recompiled keeps running on Dynarmic.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once
#include "core/memory.h"

namespace lcs::ios {
class Cpu64;
namespace macho { struct Image; }
namespace recomp {
constexpr u32 kSvcBase = 0x4000;
// Whether this build carries recompiled code (a private build made from the player's own copy).
bool built_in();
// Checks the code against the game that was loaded and patches the function entries; false (and
// nothing changed) when the code is not the game's, or the build carries none.
bool init(const macho::Image& game);
void enter(u32 index, Cpu64& cpu);
}  // namespace recomp
}  // namespace lcs::ios
