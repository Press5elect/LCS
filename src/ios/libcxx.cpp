// PS5_GTALCS - the iOS build's libc++ and C++ ABI imports: std::string (libc++'s alternate layout,
// which Apple's arm64 ABI uses), the static-initialisation guards, dynamic_cast, and what is left of
// exceptions (the title does not unwind them: a throw is logged and stops the title).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/hle64.h"
#include "ios/libcxx.h"

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace lcs::ios::hle {

namespace {

// The game replaces the global operator new/delete (its own memory manager); strings the HLE
// grows must come from there, since the game's inline code frees them.
u64 g_new = 0, g_delete = 0;

gaddr guest_new(Cpu64& c, u64 n) {
    if (g_new) return to_g(c.call(g_new, {n}));
    return mem::heap_alloc(u32(n));
}
void guest_delete(Cpu64& c, gaddr p) {
    if (!p) return;
    if (g_delete) c.call(g_delete, {p});
    else mem::heap_free(p);
}

// libc++ (alternate layout, little-endian):
//   long:  char* data; size_t size; size_t cap | (1 << 63)
//   short: char data[23]; u8 size (top bit clear)
constexpr u64 kLongFlag = u64(1) << 63;
constexpr u64 kMinCap = 23;

bool is_long(gaddr s) { return mem::read<u8>(s + 23) & 0x80; }
gaddr data_of(gaddr s) { return is_long(s) ? gaddr(mem::read<u64>(s)) : s; }
u64 size_of(gaddr s) { return is_long(s) ? mem::read<u64>(s + 8) : mem::read<u8>(s + 23); }
u64 cap_of(gaddr s) { return is_long(s) ? (mem::read<u64>(s + 16) & ~kLongFlag) - 1 : kMinCap - 1; }

std::string read(gaddr s) { return std::string(mem::str(data_of(s)), size_t(size_of(s))); }

u64 recommend(u64 n) { return n < kMinCap ? kMinCap - 1 : ((n + 16) & ~u64(15)) - 1; }

// Makes the string hold v, reusing its buffer when it is big enough.
void write(Cpu64& c, gaddr s, const std::string& v) {
    u64 n = v.size();
    if (n <= cap_of(s)) {
        gaddr d = data_of(s);
        std::memmove(mem::g2h(d), v.data(), size_t(n));
        mem::write<u8>(gaddr(d + n), 0);
        if (is_long(s)) mem::write<u64>(s + 8, n);
        else mem::write<u8>(s + 23, u8(n));
        return;
    }
    u64 cap = recommend(n);
    gaddr p = guest_new(c, cap + 1);
    std::memcpy(mem::g2h(p), v.data(), size_t(n));
    mem::write<u8>(gaddr(p + n), 0);
    if (is_long(s)) guest_delete(c, data_of(s));
    mem::write<u64>(s, p);
    mem::write<u64>(s + 8, n);
    mem::write<u64>(s + 16, (cap + 1) | kLongFlag);
}

void init_empty(gaddr s) {
    for (u32 i = 0; i < 24; i += 8) mem::write<u64>(s + i, 0);
}

}  // namespace

void libcxx_delete(Cpu64& c, gaddr p) { guest_delete(c, p); }

void libcxx_set_allocator(u64 op_new, u64 op_delete) {
    g_new = op_new;
    g_delete = op_delete;
}

void libcxx_write_string(Cpu64& c, gaddr s, const std::string& v) {
    init_empty(s);
    write(c, s, v);
}

#define STR "__ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE"
HLE_NAMED(STR "6appendEPKc", str_append) {
    gaddr s = c.g(0);
    write(c, s, read(s) + c.str(1));
    c.ret(s);
}
HLE_NAMED(STR "6appendEPKcm", str_append_n) {
    gaddr s = c.g(0);
    write(c, s, read(s) + std::string(c.str(1), size_t(c.x(2))));
    c.ret(s);
}
HLE_NAMED(STR "6assignEPKc", str_assign) {
    gaddr s = c.g(0);
    write(c, s, c.str(1));
    c.ret(s);
}
HLE_NAMED(STR "6assignEPKcm", str_assign_n) {
    gaddr s = c.g(0);
    write(c, s, std::string(c.str(1), size_t(c.x(2))));
    c.ret(s);
}
HLE_NAMED(STR "6insertEmPKc", str_insert) {
    gaddr s = c.g(0);
    std::string v = read(s);
    v.insert(std::min<size_t>(size_t(c.x(1)), v.size()), c.str(2));
    write(c, s, v);
    c.ret(s);
}
HLE_NAMED(STR "6insertEmPKcm", str_insert_n) {
    gaddr s = c.g(0);
    std::string v = read(s);
    v.insert(std::min<size_t>(size_t(c.x(1)), v.size()), std::string(c.str(2), size_t(c.x(3))));
    write(c, s, v);
    c.ret(s);
}
HLE_NAMED(STR "6resizeEmc", str_resize) {
    gaddr s = c.g(0);
    std::string v = read(s);
    v.resize(size_t(c.x(1)), char(c.x(2)));
    write(c, s, v);
}
HLE_NAMED(STR "7replaceEmmPKc", str_replace) {
    gaddr s = c.g(0);
    std::string v = read(s);
    size_t pos = std::min<size_t>(size_t(c.x(1)), v.size());
    v.replace(pos, size_t(c.x(2)), c.str(3));
    write(c, s, v);
    c.ret(s);
}
HLE_NAMED(STR "9push_backEc", str_push_back) {
    gaddr s = c.g(0);
    write(c, s, read(s) + char(c.x(1)));
}
HLE_NAMED(STR "D1Ev", str_dtor) {
    gaddr s = c.g(0);
    if (is_long(s)) guest_delete(c, data_of(s));
    init_empty(s);
}
HLE_NAMED(STR "aSERKS5_", str_copy_assign) {
    gaddr s = c.g(0), o = c.g(1);
    if (s != o) write(c, s, read(o));
    c.ret(s);
}
// __grow_by(old_cap, delta_cap, old_sz, n_copy, n_del, n_add): a bigger buffer with the head and
// tail kept and a hole of n_add for the caller to fill; the caller sets the size.
HLE_NAMED(STR "9__grow_byEmmmmmm", str_grow_by) {
    gaddr s = c.g(0);
    u64 old_cap = c.x(1), delta = c.x(2), old_sz = c.x(3), n_copy = c.x(4), n_del = c.x(5), n_add = c.x(6);
    gaddr old = data_of(s);
    u64 cap = recommend(std::max(old_cap + delta, 2 * old_cap));
    gaddr p = guest_new(c, cap + 1);
    if (n_copy) std::memcpy(mem::g2h(p), mem::g2h(old), size_t(n_copy));
    u64 tail = old_sz - n_del - n_copy;
    if (tail) std::memcpy(mem::g2h(gaddr(p + n_copy + n_add)), mem::g2h(gaddr(old + n_copy + n_del)), size_t(tail));
    if (is_long(s)) guest_delete(c, old);
    mem::write<u64>(s, p);
    mem::write<u64>(s + 16, (cap + 1) | kLongFlag);
}
// std::operator+(const char*, const string&) -> a new string through x8
HLE_NAMED("__ZNSt3__1plIcNS_11char_traitsIcEENS_9allocatorIcEEEENS_12basic_stringIT_T0_T1_EEPKS6_RKS9_", str_plus) {
    gaddr out = to_g(c.x(8));
    std::string v = std::string(c.str(0)) + read(c.g(1));
    libcxx_write_string(c, out, v);
}
HLE_NAMED("__ZNSt3__19to_stringEi", to_string_i) {
    libcxx_write_string(c, to_g(c.x(8)), std::to_string(s32(c.x(0))));
}
#undef STR

// ---- static-initialisation guards (64-bit; byte 0 set once initialised) ----------------------------------
namespace {
std::recursive_mutex g_guard_lock;
std::condition_variable_any g_guard_cv;
}
HLE(___cxa_guard_acquire) {
    gaddr g = c.g(0);
    std::unique_lock lk(g_guard_lock);
    for (;;) {
        if (mem::read<u8>(g) & 1) return c.ret(0);
        if (!(mem::read<u8>(g + 1) & 1)) break;  // nobody is initialising it
        g_guard_cv.wait(lk);
    }
    mem::write<u8>(g + 1, 1);
    c.ret(1);
}
HLE(___cxa_guard_release) {
    gaddr g = c.g(0);
    std::lock_guard lk(g_guard_lock);
    mem::write<u8>(g, 1);
    mem::write<u8>(g + 1, 0);
    g_guard_cv.notify_all();
}
HLE(___cxa_guard_abort) {
    std::lock_guard lk(g_guard_lock);
    mem::write<u8>(c.g(0) + 1, 0);
    g_guard_cv.notify_all();
}

// ---- RTTI and dynamic_cast ---------------------------------------------------------------------------------
namespace {
gaddr g_class_ti_vt = 0, g_si_ti_vt = 0, g_vmi_ti_vt = 0;

gaddr make_vtable_block() {
    gaddr b = mem::data_alloc(64, 16);
    return b;
}

std::string type_name(gaddr ti) {
    u64 n = mem::read<u64>(ti + 8) & ~(u64(1) << 63);  // the top bit marks a name that is not unique
    return n ? mem::str(gaddr(n)) : "";
}
bool same_type(gaddr a, gaddr b) { return a == b || (a && b && type_name(a) == type_name(b)); }

enum class Kind { Class, Single, Multi, Other };
Kind kind_of(gaddr ti) {
    gaddr vp = gaddr(mem::read<u64>(ti));
    if (vp == g_class_ti_vt + 16) return Kind::Class;
    if (vp == g_si_ti_vt + 16) return Kind::Single;
    if (vp == g_vmi_ti_vt + 16) return Kind::Multi;
    return Kind::Other;
}

// Searches the type `ti` of the object at `obj` (the complete object or a base of it) for the
// public base `want`; returns its address or 0.
gaddr find_base(gaddr ti, gaddr obj, gaddr want, int depth = 0) {
    if (depth > 32) return 0;
    if (same_type(ti, want)) return obj;
    switch (kind_of(ti)) {
    case Kind::Single:
        return find_base(gaddr(mem::read<u64>(ti + 16)), obj, want, depth + 1);
    case Kind::Multi: {
        u32 n = mem::read<u32>(ti + 20);
        for (u32 i = 0; i < n; ++i) {
            gaddr e = ti + 24 + i * 16;
            gaddr base_ti = gaddr(mem::read<u64>(e));
            s64 of = mem::read<s64>(e + 8);
            if (!(of & 2)) continue;  // not public
            s64 offset = of >> 8;
            gaddr sub;
            if (of & 1) {  // virtual: the offset is read from the vtable
                gaddr vp = gaddr(mem::read<u64>(obj));
                sub = gaddr(s64(obj) + mem::read<s64>(gaddr(s64(vp) + offset)));
            } else {
                sub = gaddr(s64(obj) + offset);
            }
            if (gaddr r = find_base(base_ti, sub, want, depth + 1)) return r;
        }
        return 0;
    }
    default:
        return 0;
    }
}
}  // namespace

HLE_DATA("__ZTVN10__cxxabiv117__class_type_infoE", vt_class) { return g_class_ti_vt = make_vtable_block(); }
HLE_DATA("__ZTVN10__cxxabiv120__si_class_type_infoE", vt_si) { return g_si_ti_vt = make_vtable_block(); }
HLE_DATA("__ZTVN10__cxxabiv121__vmi_class_type_infoE", vt_vmi) { return g_vmi_ti_vt = make_vtable_block(); }

// __dynamic_cast(src, src_type, dst_type, src2dst_hint)
HLE(___dynamic_cast) {
    gaddr src = c.g(0), dst_ti = c.g(2);
    if (!src) return c.ret(0);
    gaddr vp = gaddr(mem::read<u64>(src));
    s64 to_top = mem::read<s64>(vp - 16);
    gaddr whole = gaddr(s64(src) + to_top);
    gaddr dyn_ti = gaddr(mem::read<u64>(vp - 8));
    c.ret(find_base(dyn_ti, whole, dst_ti));
}

// ---- exceptions: not carried; a throw stops the title with its type in the log -------------------------------
HLE(___cxa_allocate_exception) { c.ret(mem::heap_calloc(1, u32(c.x(0) + 128)) + 128); }
HLE(___cxa_free_exception) {}
HLE(___cxa_throw) {
    LOGE("c++: the game threw an exception of type %s", c.g(1) ? type_name(c.g(1)).c_str() : "?");
    c.dump("__cxa_throw");
    std::abort();
}
HLE(___cxa_rethrow) {
    LOGE("c++: the game rethrew an exception");
    c.dump("__cxa_rethrow");
    std::abort();
}
HLE(___cxa_begin_catch) { c.ret(c.x(0)); }
HLE(___cxa_end_catch) {}
HLE(___cxa_call_unexpected) {
    LOGE("c++: std::unexpected");
    std::abort();
}
HLE(___cxa_pure_virtual) {
    LOGE("c++: a pure virtual function was called");
    c.dump("__cxa_pure_virtual");
    std::abort();
}
HLE(__ZSt9terminatev) {
    LOGE("c++: std::terminate");
    c.dump("terminate");
    std::abort();
}
HLE(___gxx_personality_v0) { c.ret(0); }

}  // namespace lcs::ios::hle
