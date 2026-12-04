// PS5_GTALCS - helpers shared by the iOS build's HLE (host implementations of the game's iOS
// imports: libSystem, libc++, the Objective-C runtime, Foundation, UIKit, OpenGL ES, OpenAL).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/log.h"
#include "core/memory.h"
#include "ios/cpu64.h"

#include <cstring>
#include <string>

namespace lcs::ios::hle {

struct Registrar {
    Registrar(const char* name, HleFn fn) { register_fn(name, fn); }
};
struct DataRegistrar {
    DataRegistrar(const char* name, DataFn fn) { register_data(name, fn); }
};

#define IOS_CAT2(a, b) a##b
#define IOS_CAT(a, b) IOS_CAT2(a, b)
// HLE(_name) { ... } defines the host implementation of the guest import `_name` (the Mach-O
// name, with its leading underscore).
#define HLE(sym)                                                                          \
    static void IOS_CAT(hle_, sym)(::lcs::ios::Cpu64 & c);                                \
    static ::lcs::ios::hle::Registrar IOS_CAT(reg_, sym)(#sym, &IOS_CAT(hle_, sym));      \
    static void IOS_CAT(hle_, sym)([[maybe_unused]] ::lcs::ios::Cpu64 & c)
#define HLE_ALIAS(sym, impl) static ::lcs::ios::hle::Registrar IOS_CAT(reg_, sym)(#sym, &IOS_CAT(hle_, impl))
// HLE_NAMED("name", id) for names that are not C identifiers (C++ mangled names hold '$').
#define HLE_NAMED(str, id)                                                                \
    static void IOS_CAT(hle_, id)(::lcs::ios::Cpu64 & c);                                 \
    static ::lcs::ios::hle::Registrar IOS_CAT(reg_, id)(str, &IOS_CAT(hle_, id));         \
    static void IOS_CAT(hle_, id)([[maybe_unused]] ::lcs::ios::Cpu64 & c)
// DATA("name") { return guest address; } provides a data import.
#define HLE_DATA(str, id)                                                                 \
    static ::lcs::gaddr IOS_CAT(data_, id)();                                             \
    static ::lcs::ios::hle::DataRegistrar IOS_CAT(dreg_, id)(str, &IOS_CAT(data_, id));   \
    static ::lcs::gaddr IOS_CAT(data_, id)()

// Variadic arguments on Darwin arm64: every one in its own 8-byte stack slot, starting at sp for a
// call (printf) or at the va_list pointer (vprintf). Integers, pointers and doubles alike.
class VaCursor {
public:
    explicit VaCursor(u64 at) : at_(to_g(at, "va_list")) {}
    u64 u64v() { u64 v = mem::read<u64>(at_); at_ += 8; return v; }
    u32 u32v() { return u32(u64v()); }
    double f64() { double d; u64 b = u64v(); std::memcpy(&d, &b, 8); return d; }
    gaddr ptr() { return to_g(u64v()); }
private:
    gaddr at_;
};

// printf-style formatting of guest arguments ('l' and pointers are 64-bit; %@ an Objective-C
// object's description).
std::string format(const char* fmt, VaCursor& args);
int scan(const char* in, const char* fmt, VaCursor& args);

// Darwin errno values from the host's.
int darwin_errno(int host);
void set_errno_from_host();

// Guest path -> host path (the app bundle, Documents, Library, tmp).
std::string host_path(const char* guest);
// A file of the title's own, read-only, served from memory at a path inside the app bundle
// (relative to it, e.g. "Textures_Shared/touch_fe/x.png"): fopen finds it before the bundle's files.
void add_own_file(const std::string& bundle_relative, const void* data, size_t size);

inline float as_float(u32 v) { float f; std::memcpy(&f, &v, 4); return f; }

}  // namespace lcs::ios::hle
