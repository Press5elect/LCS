// PS5_GTALCS - unpacking the player's IPA (a ZIP): its Payload/ only, with progress.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lcs::ios::ipa {

struct Progress {
    std::uint64_t bytes_done = 0, bytes_total = 0;
    std::uint32_t files_done = 0, files_total = 0;
    double seconds = 0;  // since the unpacking started
};

// Unpacks the IPA's Payload/ into dir/Payload/. The app's executable (Payload/<name>.app/<name>,
// the file the title looks for) is written last, so an interrupted unpack is not taken for a
// finished one; a file already there at its full size (from an interrupted unpack) is kept, not
// written again. progress is called about ten times a second and once at the end.
bool unpack(const std::string& ipa, const std::string& dir, const std::function<void(const Progress&)>& progress);

// The lines the status screen shows under the bar: per cent and MB, files, time left.
std::vector<std::string> describe(const Progress& p);
double fraction(const Progress& p);

}  // namespace lcs::ios::ipa
