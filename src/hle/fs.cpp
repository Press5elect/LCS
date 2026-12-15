// PS5_GTALCS - the path mapping.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/fs.h"

#include "core/log.h"
#include "hle/hle.h"

#include <algorithm>
#include <mutex>
#include <vector>

namespace lcs::fs {

namespace {
std::mutex g_lock;
std::vector<std::pair<std::string, std::string>> g_mounts;  // longest prefix first
}  // namespace

void mount(const std::string& guest_prefix, const std::string& host_dir) {
    std::lock_guard lk(g_lock);
    g_mounts.emplace_back(guest_prefix, host_dir);
    std::sort(g_mounts.begin(), g_mounts.end(),
              [](auto& a, auto& b) { return a.first.size() > b.first.size(); });
    LOGI("fs: %s -> %s", guest_prefix.c_str(), host_dir.c_str());
}

std::string to_host(const char* guest) {
    if (!guest) return {};
    std::string g = guest;
    std::lock_guard lk(g_lock);
    for (auto& [prefix, dir] : g_mounts) {
        if (g.compare(0, prefix.size(), prefix) == 0) {
            std::string rest = g.substr(prefix.size());
            if (!rest.empty() && rest[0] == '/') rest.erase(0, 1);
            if (rest.find("..") != std::string::npos) break;  // nothing leaves its mount
            std::string out = dir;
            if (!out.empty() && out.back() != '/' && !rest.empty()) out += '/';
            return out + rest;
        }
    }
    return {};
}

}  // namespace lcs::fs

namespace lcs::hle {

std::string host_path(const char* guest) {
    std::string h = fs::to_host(guest);
    if (h.empty()) {
        LOGW("fs: no mount for %s", guest ? guest : "(null)");
        return "/nonexistent-guest-path/unmounted";  // inside a folder that is not there: ENOENT, never a shared file
    }
    return h;
}

}  // namespace lcs::hle
