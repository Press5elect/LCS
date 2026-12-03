// PS5_GTALCS - where the game's paths land on the host.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <string>

namespace lcs::fs {

// The game sees Android paths (the ones the Java side hands it). Each mount maps a guest prefix
// to a host folder; the longest matching prefix wins. A path no mount covers is refused.
void mount(const std::string& guest_prefix, const std::string& host_dir);
std::string to_host(const char* guest);  // "" if no mount covers it

// The folders the Android side would tell the game about. They are given as the storage's real
// location under /data/: the game reads a path from disk only when it starts with "/data/" and
// looks anything else up among the APK's assets.
constexpr const char* kGameFiles = "/data/media/0/Android/data/com.rockstargames.gtalcs/files/";
constexpr const char* kPrivateFiles = "/data/data/com.rockstargames.gtalcs/files/";
constexpr const char* kObbDir = "/data/media/0/Android/obb/com.rockstargames.gtalcs/";

}  // namespace lcs::fs
