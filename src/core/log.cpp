// PS5_GTALCS - the boot log.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>

namespace lcs::log {

namespace {
std::mutex g_lock;
std::FILE* g_file = nullptr;
std::atomic<bool> g_trace{false};
const auto g_start = std::chrono::steady_clock::now();

const char* tag(Level lv) {
    switch (lv) {
    case Level::Trace: return "T";
    case Level::Info: return "I";
    case Level::Warn: return "W";
    case Level::Error: return "E";
    }
    return "?";
}
}  // namespace

void open(const char* path) {
    std::lock_guard lk(g_lock);
    if (g_file) std::fclose(g_file);
    g_file = std::fopen(path, "w");
}

void close() {
    std::lock_guard lk(g_lock);
    if (g_file) std::fclose(g_file);
    g_file = nullptr;
}

void set_trace(bool on) { g_trace = on; }
bool trace_enabled() { return g_trace.load(std::memory_order_relaxed); }

void vwrite(Level lv, const char* fmt, va_list ap) {
    char msg[2048];
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    std::lock_guard lk(g_lock);
    std::fprintf(stderr, "[%9.3f] %s %s\n", t, tag(lv), msg);
    if (g_file) {
        std::fprintf(g_file, "[%9.3f] %s %s\n", t, tag(lv), msg);
        // Errors are flushed at once so a crash leaves them in the file; the rest is buffered to
        // spare the console's storage.
        if (lv == Level::Error) std::fflush(g_file);
    }
}

void write(Level lv, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vwrite(lv, fmt, ap);
    va_end(ap);
}

}  // namespace lcs::log
