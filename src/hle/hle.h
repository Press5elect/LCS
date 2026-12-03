// PS5_GTALCS - helpers shared by the HLE (host implementations of the game's Android imports).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/cpu.h"
#include "core/log.h"
#include "core/memory.h"

#include <cstring>
#include <string>

namespace lcs::hle {

// Registers an HLE function at static-initialisation time.
struct Registrar {
    Registrar(const char* name, HleFn fn) { register_fn(name, fn); }
};

#define HLE_CAT2(a, b) a##b
#define HLE_CAT(a, b) HLE_CAT2(a, b)
// HLE(name) { ... } defines the host implementation of the guest import `name`.
#define HLE(sym)                                                                     \
    static void HLE_CAT(hle_, sym)(::lcs::Cpu & c);                                  \
    static ::lcs::hle::Registrar HLE_CAT(reg_, sym)(#sym, &HLE_CAT(hle_, sym));      \
    static void HLE_CAT(hle_, sym)([[maybe_unused]] ::lcs::Cpu & c)
// HLE_ALIAS(name, other) makes `name` share `other`'s implementation.
#define HLE_ALIAS(sym, impl) static ::lcs::hle::Registrar HLE_CAT(reg_, sym)(#sym, &HLE_CAT(hle_, impl))

inline float as_float(u32 v) { float f; std::memcpy(&f, &v, 4); return f; }
inline double as_double(u64 v) { double d; std::memcpy(&d, &v, 8); return d; }
inline u32 bits(float f) { u32 v; std::memcpy(&v, &f, 4); return v; }
inline u64 bits(double d) { u64 v; std::memcpy(&v, &d, 8); return v; }

// Walks AAPCS (soft-float) arguments in order: r0-r3 then the stack, 64-bit values in even
// register pairs or 8-aligned stack slots. Also walks a va_list (a pointer into the stack).
class ArgCursor {
public:
    // Starts after `fixed` 32-bit words of fixed arguments.
    ArgCursor(Cpu& c, int fixed) : c_(&c), reg_(fixed), stack_(c.sp()) {
        if (reg_ > 4) {
            stack_ += (reg_ - 4) * 4;
            reg_ = 4;
        }
    }
    // A va_list: arguments are read from guest memory at `ap`.
    explicit ArgCursor(gaddr ap) : reg_(4), stack_(ap) {}

    u32 u32v() {
        if (reg_ < 4) return c_->r(reg_++);
        u32 v = mem::read<u32>(stack_);
        stack_ += 4;
        return v;
    }
    u64 u64v() {
        if (reg_ < 4) {
            reg_ = (reg_ + 1) & ~1;
            if (reg_ < 4) {
                u64 v = u64(c_->r(reg_)) | (u64(c_->r(reg_ + 1)) << 32);
                reg_ += 2;
                return v;
            }
        }
        stack_ = (stack_ + 7) & ~7u;
        u64 v = mem::read<u64>(stack_);
        stack_ += 8;
        return v;
    }
    s32 s32v() { return s32(u32v()); }
    float f32() { return as_float(u32v()); }
    double f64() { return as_double(u64v()); }
    const char* str() { return mem::str(u32v()); }
    template <class T> T* ptr() { return mem::ptr<T>(u32v()); }

private:
    Cpu* c_ = nullptr;
    int reg_;
    gaddr stack_;
};

// Arguments of a non-variadic call, by index of 32-bit word.
inline u32 A(Cpu& c, int i) { return c.arg(i); }
inline const char* S(Cpu& c, int i) { return mem::str(c.arg(i)); }
template <class T> inline T* P(Cpu& c, int i) { return mem::ptr<T>(c.arg(i)); }
inline float F(Cpu& c, int i) { return as_float(c.arg(i)); }
inline double D(Cpu& c, int i) { return as_double(u64(c.arg(i)) | (u64(c.arg(i + 1)) << 32)); }

// printf-style formatting of guest arguments (implemented in libc_stdio.cpp).
std::string format(const char* fmt, ArgCursor& args);

// Host errno -> the Linux/ARM value the game expects.
int guest_errno(int host);
void set_errno_from_host();

// Guest path -> host path (implemented in fs.cpp).
std::string host_path(const char* guest);

}  // namespace lcs::hle
