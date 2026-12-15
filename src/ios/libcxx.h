// PS5_GTALCS - the iOS build's libc++ pieces other files use.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "ios/cpu64.h"

#include <string>

namespace lcs::ios::hle {
// The game's own global operator new / delete (guest addresses), for strings the HLE grows.
void libcxx_set_allocator(u64 op_new, u64 op_delete);
// Constructs a std::string holding v at s (uninitialised memory).
void libcxx_write_string(Cpu64& c, gaddr s, const std::string& v);
// Frees p with the game's global operator delete (the heap's free before the game set one).
void libcxx_delete(Cpu64& c, gaddr p);
}  // namespace lcs::ios::hle
