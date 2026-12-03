// PS5_GTALCS - the APK reader.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/apk.h"

#include "core/log.h"

#include <miniz.h>

#include <mutex>
#include <unordered_map>

namespace lcs::apk {

namespace {
std::mutex g_lock;
mz_zip_archive g_zip{};
bool g_open = false;
std::string g_path;
std::unordered_map<std::string, std::vector<std::uint8_t>> g_own;
}  // namespace

bool open(const std::string& path) {
    std::lock_guard lk(g_lock);
    if (g_open) mz_zip_reader_end(&g_zip);
    g_zip = {};
    g_open = mz_zip_reader_init_file(&g_zip, path.c_str(), 0);
    g_path = path;
    if (!g_open) LOGE("apk: cannot open %s", path.c_str());
    else LOGI("apk: %s (%u entries)", path.c_str(), mz_zip_reader_get_num_files(&g_zip));
    return g_open;
}

bool read(const std::string& entry, std::vector<std::uint8_t>& out) {
    std::lock_guard lk(g_lock);
    if (auto it = g_own.find(entry); it != g_own.end()) {
        out = it->second;
        return true;
    }
    if (!g_open) return false;
    int idx = mz_zip_reader_locate_file(&g_zip, entry.c_str(), nullptr, 0);
    if (idx < 0) return false;
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(&g_zip, mz_uint(idx), &st)) return false;
    out.resize(size_t(st.m_uncomp_size));
    return mz_zip_reader_extract_to_mem(&g_zip, mz_uint(idx), out.data(), out.size(), 0);
}

bool exists(const std::string& entry) {
    std::lock_guard lk(g_lock);
    if (g_own.count(entry)) return true;
    return g_open && mz_zip_reader_locate_file(&g_zip, entry.c_str(), nullptr, 0) >= 0;
}

void add_own(const std::string& entry, const std::uint8_t* data, std::size_t size) {
    std::lock_guard lk(g_lock);
    g_own[entry].assign(data, data + size);
}

std::string version_name() {
    auto p = g_path.rfind("_v");
    if (p == std::string::npos) return "unknown";
    auto e = g_path.find(".apk", p);
    return g_path.substr(p + 2, e == std::string::npos ? std::string::npos : e - p - 2);
}

}  // namespace lcs::apk
