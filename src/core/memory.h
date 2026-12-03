// PS5_GTALCS - guest memory: one 4 GiB window holding the 32-bit Android address space.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace lcs {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;
using s64 = std::int64_t;
using gaddr = u32;  // a guest (ARM) address

// The guest's address map. Everything the game sees lives inside one host reservation of 4 GiB,
// so a guest address is an offset from mem::base and Dynarmic's fastmem can use it directly.
namespace layout {
constexpr gaddr kThunkBase = 0x00010000;   // svc #n; bx lr pairs, one per HLE import
constexpr gaddr kThunkSize = 0x00010000;   // 8 KiB entries of 8 bytes
constexpr gaddr kDataBase = 0x00100000;    // HLE-owned data (ctype tables, __sF, JNI tables)
constexpr gaddr kDataSize = 0x00F00000;
constexpr gaddr kImageBase = 0x01000000;   // libGTALcs.so and the other libraries
constexpr gaddr kImageSize = 0x03000000;
constexpr gaddr kHeapBase = 0x04000000;    // malloc, thread stacks
constexpr gaddr kHeapEnd = 0xF0000000;
}  // namespace layout

namespace mem {

extern u8* base;  // host address of guest address 0

bool init();
void shutdown();

inline void* g2h(gaddr a) { return a ? base + a : nullptr; }
template <class T> inline T* ptr(gaddr a) { return reinterpret_cast<T*>(g2h(a)); }
inline gaddr h2g(const void* p) {
    return p ? static_cast<gaddr>(reinterpret_cast<const u8*>(p) - base) : 0;
}
inline bool is_guest(const void* p) {
    auto d = reinterpret_cast<const u8*>(p) - base;
    return p && d >= 0 && d < (s64(1) << 32);
}

template <class T> inline T read(gaddr a) { T v; std::memcpy(&v, base + a, sizeof v); return v; }
template <class T> inline void write(gaddr a, T v) { std::memcpy(base + a, &v, sizeof v); }
inline const char* str(gaddr a) { return a ? reinterpret_cast<const char*>(base + a) : nullptr; }

// HLE data area: permanent, bump-allocated, zeroed.
gaddr data_alloc(u32 size, u32 align = 16);
gaddr data_strdup(const std::string& s);

// The guest heap (what the game's malloc/free/realloc get). 16-byte aligned, thread-safe.
gaddr heap_alloc(u32 size);
gaddr heap_calloc(u32 n, u32 size);
gaddr heap_realloc(gaddr p, u32 size);
void heap_free(gaddr p);
u32 heap_usable(gaddr p);
u64 heap_in_use();

}  // namespace mem
}  // namespace lcs
