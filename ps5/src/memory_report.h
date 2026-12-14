// PS5_GTALCS - the console's memory, for the boot log and for sizing RTE's image budget.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <ps5platform/memory.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

namespace lcs::ps5mem {

// "memory: direct 11937 MiB free of 12288 (largest range 11800), flexible 412 MiB free", or "" when
// the console does not say
inline std::string line() {
    ps5_memory_stats s{};
    if (!ps5_memory_query(&s)) return "";
    char b[160];
    std::snprintf(b, sizeof b, "memory: direct %llu MiB free of %llu (largest range %llu, %u ranges), flexible %llu MiB free",
                  (unsigned long long)(s.free_bytes >> 20), (unsigned long long)(s.total_bytes >> 20),
                  (unsigned long long)(s.largest_bytes >> 20), s.free_ranges, (unsigned long long)(s.flexible_bytes >> 20));
    return b;
}

// RTE's image budget in MiB from the setting texture_memory: 1024 (the default), 2048, 3072, 4096, or 0
// (Auto: half of the direct memory free when RTE starts, less 4 GiB kept for the game, its render
// targets and the driver, within 1 to 4 GiB, in steps of 256 MiB)
inline unsigned texture_budget_mib(const std::map<std::string, std::string>& settings) {
    auto it = settings.find("texture_memory");
    const int v = it != settings.end() ? std::atoi(it->second.c_str()) : 1024;
    if (v >= 1024 && v <= 4096) return unsigned(v);
    if (v != 0) return 1024;
    ps5_memory_stats s{};
    if (!ps5_memory_query(&s)) return 1024;
    const unsigned long long free_mib = s.free_bytes >> 20;
    const unsigned long long half = free_mib > 4096 ? (free_mib - 4096) / 2 : 0;
    return unsigned(std::clamp<unsigned long long>(half / 256 * 256, 1024, 4096));
}

}  // namespace lcs::ps5mem
