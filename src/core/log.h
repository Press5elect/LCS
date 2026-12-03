// PS5_GTALCS - the boot log. Every line goes to stderr and to the boot log file.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstdarg>

namespace lcs::log {

enum class Level { Trace, Info, Warn, Error };

void open(const char* path);  // the boot log file; may be called again to move it
void close();
void flush();  // what is buffered, to the file (the main loop calls it every few seconds)
void set_trace(bool on);
bool trace_enabled();
void write(Level lv, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void vwrite(Level lv, const char* fmt, va_list ap);

}  // namespace lcs::log

#define LOGT(...) do { if (::lcs::log::trace_enabled()) ::lcs::log::write(::lcs::log::Level::Trace, __VA_ARGS__); } while (0)
#define LOGI(...) ::lcs::log::write(::lcs::log::Level::Info, __VA_ARGS__)
#define LOGW(...) ::lcs::log::write(::lcs::log::Level::Warn, __VA_ARGS__)
#define LOGE(...) ::lcs::log::write(::lcs::log::Level::Error, __VA_ARGS__)
