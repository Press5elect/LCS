// PS5_GTALCS - unpacking the player's IPA (see ipa.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/ipa.h"

#include "core/log.h"

#include <miniz.h>

#include <sys/stat.h>

#include <chrono>
#include <cstdio>
#include <vector>

namespace lcs::ios::ipa {

namespace {

void make_dirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); ++i)
        if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0777);
}

// Payload/<x>.app/<x>: the app's executable
bool is_executable(const std::string& name) {
    const std::string p = "Payload/";
    size_t app = name.find(".app/", p.size());
    if (app == std::string::npos || name.find('/', app + 5) != std::string::npos) return false;
    return name.compare(p.size(), app - p.size(), name, app + 5, std::string::npos) == 0;
}

struct Writer {
    std::FILE* f = nullptr;
    Progress* p = nullptr;
    const std::function<void(const Progress&)>* cb = nullptr;
    std::chrono::steady_clock::time_point t0, last;
    bool failed = false;

    void tick(bool force) {
        auto now = std::chrono::steady_clock::now();
        if (!force && now - last < std::chrono::milliseconds(100)) return;
        last = now;
        p->seconds = std::chrono::duration<double>(now - t0).count();
        if (*cb) (*cb)(*p);
    }
};

size_t write_cb(void* opaque, mz_uint64, const void* buf, size_t n) {
    auto* w = static_cast<Writer*>(opaque);
    if (std::fwrite(buf, 1, n, w->f) != n) {
        w->failed = true;
        return 0;
    }
    w->p->bytes_done += n;
    w->tick(false);
    return n;
}

}  // namespace

bool unpack(const std::string& ipa, const std::string& dir, const std::function<void(const Progress&)>& progress) {
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip, ipa.c_str(), 0)) {
        LOGE("ipa: %s is not a readable ZIP", ipa.c_str());
        return false;
    }
    const mz_uint n = mz_zip_reader_get_num_files(&zip);
    struct Entry { mz_uint index; std::string name; std::uint64_t size; };
    std::vector<Entry> files;
    Entry exe{};
    bool have_exe = false;
    Progress p;
    for (mz_uint i = 0; i < n; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        std::string name = st.m_filename;
        if (name.rfind("Payload/", 0) != 0 || name.find("..") != std::string::npos) continue;
        if (st.m_is_directory) {
            make_dirs(dir + "/" + name);
            continue;
        }
        Entry e{i, name, std::uint64_t(st.m_uncomp_size)};
        p.bytes_total += e.size;
        if (!have_exe && is_executable(name)) {
            exe = e;
            have_exe = true;
        } else {
            files.push_back(e);
        }
    }
    if (have_exe) files.push_back(exe);  // last: its presence means the unpack finished
    p.files_total = std::uint32_t(files.size());
    LOGI("ipa: unpacking %s (%u files, %llu MB) into %s/Payload", ipa.c_str(), p.files_total,
         (unsigned long long)(p.bytes_total >> 20), dir.c_str());
    log::flush();

    Writer w;
    w.p = &p;
    w.cb = &progress;
    w.t0 = w.last = std::chrono::steady_clock::now();
    w.tick(true);
    std::vector<char> buffer(1 << 20);
    std::uint32_t kept = 0;
    bool ok = true;
    for (const Entry& e : files) {
        const std::string out = dir + "/" + e.name;
        struct stat have;
        if (stat(out.c_str(), &have) == 0 && S_ISREG(have.st_mode) && std::uint64_t(have.st_size) == e.size) {
            p.bytes_done += e.size;  // written whole by an earlier, interrupted unpack
            ++p.files_done;
            ++kept;
            w.tick(false);
            continue;
        }
        make_dirs(out.substr(0, out.rfind('/')));
        w.f = std::fopen(out.c_str(), "wb");
        if (!w.f) {
            LOGE("ipa: cannot write %s", out.c_str());
            ok = false;
            break;
        }
        std::setvbuf(w.f, buffer.data(), _IOFBF, buffer.size());
        w.failed = false;
        const std::uint64_t before = p.bytes_done;
        bool good = mz_zip_reader_extract_to_callback(&zip, e.index, write_cb, &w, 0) && !w.failed;
        good = (std::fclose(w.f) == 0) && good;
        w.f = nullptr;
        if (!good) {
            LOGE("ipa: %s did not unpack%s", e.name.c_str(), w.failed ? " (writing failed: is the drive full?)" : "");
            std::remove(out.c_str());
            p.bytes_done = before;
            ok = false;
            break;
        }
        ++p.files_done;
    }
    mz_zip_reader_end(&zip);
    w.tick(true);
    LOGI("ipa: %u of %u files (%u already there), %llu MB, %.1f s", p.files_done, p.files_total, kept,
         (unsigned long long)(p.bytes_done >> 20), p.seconds);
    return ok;
}

double fraction(const Progress& p) { return p.bytes_total ? double(p.bytes_done) / double(p.bytes_total) : 0.0; }

std::vector<std::string> describe(const Progress& p) {
    char a[96], b[96], c[96];
    std::snprintf(a, sizeof a, "%d%%   %llu OF %llu MB", int(fraction(p) * 100.0), (unsigned long long)(p.bytes_done >> 20),
                  (unsigned long long)(p.bytes_total >> 20));
    std::snprintf(b, sizeof b, "FILE %u OF %u", p.files_done, p.files_total);
    std::vector<std::string> out{a, b};
    if (p.seconds >= 3 && p.bytes_done > 0 && p.bytes_done < p.bytes_total) {
        const double left = p.seconds * double(p.bytes_total - p.bytes_done) / double(p.bytes_done);
        if (left < 60)
            std::snprintf(c, sizeof c, "LESS THAN A MINUTE LEFT");
        else
            std::snprintf(c, sizeof c, "ABOUT %d MIN LEFT", int(left / 60.0 + 0.5));
        out.push_back(c);
    } else {
        out.push_back(" ");
    }
    out.push_back("ONLY ON THE FIRST START");
    return out;
}

}  // namespace lcs::ios::ipa
