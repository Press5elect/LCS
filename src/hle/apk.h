// PS5_GTALCS - reads the player's own APK: the game's libraries and its assets/ folder.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lcs::apk {

bool open(const std::string& path);
bool read(const std::string& entry, std::vector<std::uint8_t>& out);  // e.g. "lib/armeabi-v7a/libGTALcs.so"
bool exists(const std::string& entry);
// An entry the title supplies itself (not in the APK), found before the APK's own.
void add_own(const std::string& entry, const std::uint8_t* data, std::size_t size);
std::string version_name();  // from the file name the player gave, e.g. "2.4" (for the boot log)

}  // namespace lcs::apk
