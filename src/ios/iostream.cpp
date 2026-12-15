// PS5_GTALCS - the iOS build's libc++ streams: the parts of <ios>, <istream>, <ostream>,
// <streambuf> and <locale> the game imports. The game instantiates std::stringstream and
// std::filebuf itself (their code and vtables are in its binary) and calls into libc++ for the
// base classes, so these follow libc++'s object layouts on arm64 Darwin exactly:
//   ios_base:   vptr, fmtflags +8, precision +0x10, width +0x18, rdstate +0x20 (u32),
//               exceptions +0x24, rdbuf +0x28, locale +0x30, callbacks and arrays +0x38..+0x88
//   basic_ios:  ios_base, tie +0x88, fill +0x90 (int, -1 = not set)
//   streambuf:  vptr, locale +8, eback/gptr/egptr +0x10/+0x18/+0x20, pbase/pptr/epptr +0x28..+0x38
// The streams' virtual base (basic_ios) is found through the vtable's virtual-base offset
// (vptr - 24). A locale is one pointer; every locale is the classic "C" one.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/hle64.h"
#include "ios/libcxx.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace lcs::ios::hle {

namespace {

constexpr s32 kEof = -1;

// fmtflags (libc++)
constexpr u32 kBoolalpha = 0x1, kDec = 0x2, kFixed = 0x4, kHex = 0x8, kInternal = 0x10, kLeft = 0x20,
              kOct = 0x40, kRight = 0x80, kShowbase = 0x200, kShowpos = 0x800, kSkipws = 0x1000,
              kUnitbuf = 0x2000, kUppercase = 0x4000;
constexpr u32 kBasefield = kDec | kOct | kHex, kAdjustfield = kLeft | kRight | kInternal;
// iostate
constexpr u32 kBad = 1, kEofBit = 2, kFail = 4;

// ios_base / basic_ios fields
constexpr u32 kIosFlags = 0x08, kIosPrecision = 0x10, kIosWidth = 0x18, kIosState = 0x20,
              kIosExceptions = 0x24, kIosRdbuf = 0x28, kIosLoc = 0x30, kIosTie = 0x88, kIosFill = 0x90;
// basic_streambuf fields
constexpr u32 kSbLoc = 0x08, kSbEback = 0x10, kSbGptr = 0x18, kSbEgptr = 0x20, kSbPbase = 0x28,
              kSbPptr = 0x30, kSbEpptr = 0x38;
// basic_streambuf vtable slots (after the two destructors)
constexpr u32 kVtSync = 6, kVtXsgetn = 8, kVtUnderflow = 9, kVtUflow = 10, kVtXsputn = 12,
              kVtOverflow = 13;

// ---- the locale: the classic one, with the ctype<char> and codecvt<char, char> facets -----------
// A facet: vptr, the shared count (long); ctype<char> adds the classification table and its
// delete flag. Their vtables: two destructors, __on_zero_shared, then the do_ functions.
gaddr g_locale_imp = 0;  // what a locale object points to
gaddr g_ctype = 0, g_codecvt = 0;
gaddr g_ctype_id = 0, g_codecvt_id = 0;  // the facets' std::locale::id objects (data imports)
std::once_flag g_once;

gaddr make_facet(u32 size, std::initializer_list<const char*> fns) {
    gaddr vt = mem::data_alloc(u32(16 + 8 * fns.size()), 16);  // offset-to-top, type_info, slots
    u32 i = 0;
    for (const char* f : fns) mem::write<u64>(vt + 16 + 8 * i++, thunk_for(f));
    gaddr obj = mem::data_alloc(size, 16);
    mem::write<u64>(obj, vt + 16);
    mem::write<u64>(obj + 8, ~u64(0));  // shared count: never released
    return obj;
}

void init_locale() {
    std::call_once(g_once, [] {
        g_locale_imp = mem::data_alloc(64, 16);
        g_ctype = make_facet(32, {"$crux_facet_dtor", "$crux_facet_dtor", "$crux_facet_nop",
                                  "$ctype_toupper", "$ctype_toupper_r", "$ctype_tolower",
                                  "$ctype_tolower_r", "$ctype_widen", "$ctype_widen_r",
                                  "$ctype_narrow", "$ctype_narrow_r"});
        gaddr rune = data_for("__DefaultRuneLocale");
        mem::write<u64>(g_ctype + 16, rune ? rune + 60 : 0);  // __tab_: Darwin's rune types
        g_codecvt = make_facet(16, {"$crux_facet_dtor", "$crux_facet_dtor", "$crux_facet_nop",
                                    "$codecvt_out", "$codecvt_in", "$codecvt_unshift",
                                    "$codecvt_encoding", "$codecvt_noconv", "$codecvt_length",
                                    "$codecvt_max_length"});
    });
}

gaddr locale_imp() {
    init_locale();
    return g_locale_imp;
}

// ---- helpers on guest streams --------------------------------------------------------------------
gaddr vfn(gaddr obj, u32 slot) { return gaddr(mem::read<u64>(gaddr(mem::read<u64>(obj)) + 8 * slot)); }

// The basic_ios of an istream, ostream or iostream (its virtual base).
gaddr ios_of(gaddr stream) {
    gaddr vt = gaddr(mem::read<u64>(stream));
    return gaddr(stream + mem::read<s64>(vt - 24));
}

u32 state(gaddr ios) { return mem::read<u32>(ios + kIosState); }
gaddr rdbuf(gaddr ios) { return gaddr(mem::read<u64>(ios + kIosRdbuf)); }

void set_state(gaddr ios, u32 s) {
    if (!rdbuf(ios)) s |= kBad;
    mem::write<u32>(ios + kIosState, s);
    if (s & mem::read<u32>(ios + kIosExceptions))
        LOGE("libc++: a stream's state 0x%x raises an exception the game asked for (not unwound)", s);
}

s32 to_int(u64 v) { return s32(u32(v)); }

// streambuf::sputn through the buffer's own xsputn
s64 sputn(Cpu64& c, gaddr sb, const char* p, u64 n) {
    gaddr tmp = mem::heap_alloc(u32(n ? n : 1));
    std::memcpy(mem::g2h(tmp), p, size_t(n));
    s64 r = s64(c.call(vfn(sb, kVtXsputn), {sb, tmp, n}));
    mem::heap_free(tmp);
    return r;
}

// streambuf::sgetc / sbumpc
s32 sgetc(Cpu64& c, gaddr sb) {
    gaddr g = gaddr(mem::read<u64>(sb + kSbGptr)), e = gaddr(mem::read<u64>(sb + kSbEgptr));
    if (g < e) return mem::read<u8>(g);
    return to_int(c.call(vfn(sb, kVtUnderflow), {sb}));
}
s32 sbumpc(Cpu64& c, gaddr sb) {
    gaddr g = gaddr(mem::read<u64>(sb + kSbGptr)), e = gaddr(mem::read<u64>(sb + kSbEgptr));
    if (g < e) {
        mem::write<u64>(sb + kSbGptr, g + 1);
        return mem::read<u8>(g);
    }
    return to_int(c.call(vfn(sb, kVtUflow), {sb}));
}

// The fill character (basic_ios::fill(), which widens ' ' the first time).
char fill_of(gaddr ios) {
    s32 f = mem::read<s32>(ios + kIosFill);
    if (f == kEof) {
        mem::write<s32>(ios + kIosFill, ' ');
        return ' ';
    }
    return char(f);
}

// Pads a formatted number as num_put does (width, fill, adjustfield; internal pads after the sign
// or base prefix) and writes it.
void put_formatted(Cpu64& c, gaddr os, std::string s, size_t prefix) {
    gaddr ios = ios_of(os);
    s64 width = mem::read<s64>(ios + kIosWidth);
    u32 flags = mem::read<u32>(ios + kIosFlags);
    if (width > 0 && size_t(width) > s.size()) {
        std::string pad(size_t(width) - s.size(), fill_of(ios));
        u32 adj = flags & kAdjustfield;
        if (adj == kLeft) s += pad;
        else if (adj == kInternal) s.insert(prefix, pad);
        else s.insert(0, pad);
    }
    mem::write<s64>(ios + kIosWidth, 0);
    gaddr sb = rdbuf(ios);
    if (!sb || sputn(c, sb, s.data(), s.size()) != s64(s.size())) set_state(ios, state(ios) | kBad);
}

}  // namespace

// ---- std::locale ---------------------------------------------------------------------------------
HLE_DATA("__ZNSt3__15ctypeIcE2idE", ctype_id) { return g_ctype_id = mem::data_alloc(16, 8); }
HLE_DATA("__ZNSt3__17codecvtIcc11__mbstate_tE2idE", codecvt_id) { return g_codecvt_id = mem::data_alloc(16, 8); }

HLE_NAMED("__ZNSt3__16localeC1ERKS0_", locale_copy) { mem::write<u64>(c.g(0), mem::read<u64>(c.g(1))); c.ret(c.x(0)); }
HLE_NAMED("__ZNSt3__16localeD1Ev", locale_dtor) {}
HLE_NAMED("__ZNKSt3__16locale9has_facetERNS0_2idE", locale_has_facet) {
    gaddr id = c.g(1);
    c.ret(id == g_ctype_id || id == g_codecvt_id);
}
HLE_NAMED("__ZNKSt3__16locale9use_facetERNS0_2idE", locale_use_facet) {
    init_locale();
    gaddr id = c.g(1);
    if (id == g_ctype_id) return c.ret(g_ctype);
    if (id == g_codecvt_id) return c.ret(g_codecvt);
    LOGE("libc++: use_facet of an unknown facet (id 0x%x): the title cannot continue", id);
    std::abort();
}
HLE_NAMED("__ZNKSt3__18ios_base6getlocEv", ios_getloc) {  // returns the locale through x8
    gaddr loc = mem::read<u64>(c.g(0) + kIosLoc) ? gaddr(mem::read<u64>(c.g(0) + kIosLoc)) : locale_imp();
    mem::write<u64>(to_g(c.x(8)), loc);
}

// facet virtuals
HLE_NAMED("$crux_facet_dtor", facet_dtor) {}
HLE_NAMED("$crux_facet_nop", facet_nop) {}
HLE_NAMED("$ctype_toupper", ctype_toupper) { int ch = int(s8(c.x(1))); c.ret(u64(u8(ch >= 'a' && ch <= 'z' ? ch - 32 : ch))); }
HLE_NAMED("$ctype_tolower", ctype_tolower) { int ch = int(s8(c.x(1))); c.ret(u64(u8(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch))); }
HLE_NAMED("$ctype_toupper_r", ctype_toupper_r) {
    for (gaddr p = c.g(1), e = c.g(2); p < e; ++p) {
        u8 ch = mem::read<u8>(p);
        if (ch >= 'a' && ch <= 'z') mem::write<u8>(p, u8(ch - 32));
    }
    c.ret(c.x(2));
}
HLE_NAMED("$ctype_tolower_r", ctype_tolower_r) {
    for (gaddr p = c.g(1), e = c.g(2); p < e; ++p) {
        u8 ch = mem::read<u8>(p);
        if (ch >= 'A' && ch <= 'Z') mem::write<u8>(p, u8(ch + 32));
    }
    c.ret(c.x(2));
}
HLE_NAMED("$ctype_widen", ctype_widen) { c.ret(u8(c.x(1))); }
HLE_NAMED("$ctype_widen_r", ctype_widen_r) {  // (lo, hi, to) -> hi
    gaddr lo = c.g(1), hi = c.g(2);
    if (hi > lo) std::memmove(mem::g2h(c.g(3)), mem::g2h(lo), hi - lo);
    c.ret(c.x(2));
}
HLE_NAMED("$ctype_narrow", ctype_narrow) { c.ret(u8(c.x(1))); }
HLE_NAMED("$ctype_narrow_r", ctype_narrow_r) {  // (lo, hi, dfault, to) -> hi
    gaddr lo = c.g(1), hi = c.g(2);
    if (hi > lo) std::memmove(mem::g2h(c.g(4)), mem::g2h(lo), hi - lo);
    c.ret(c.x(2));
}
// codecvt<char, char>: no conversion (always_noconv), so filebuf copies bytes as they are
HLE_NAMED("$codecvt_out", codecvt_out) { c.ret(3); }  // noconv
HLE_NAMED("$codecvt_in", codecvt_in) { c.ret(3); }
HLE_NAMED("$codecvt_unshift", codecvt_unshift) { c.ret(3); }
HLE_NAMED("$codecvt_encoding", codecvt_encoding) { c.ret(1); }
HLE_NAMED("$codecvt_noconv", codecvt_noconv) { c.ret(1); }
HLE_NAMED("$codecvt_length", codecvt_length) {  // (state, from, end, max)
    u64 n = c.g(3) - c.g(2), mx = c.x(4);
    c.ret(n < mx ? n : mx);
}
HLE_NAMED("$codecvt_max_length", codecvt_max_length) { c.ret(1); }

// ---- ios_base / basic_ios ------------------------------------------------------------------------
HLE_NAMED("__ZNSt3__18ios_base4initEPv", ios_init) {
    gaddr ios = c.g(0);
    gaddr sb = gaddr(c.x(1));
    mem::write<u64>(ios + kIosRdbuf, sb);
    mem::write<u32>(ios + kIosState, sb ? 0 : kBad);
    mem::write<u32>(ios + kIosExceptions, 0);
    mem::write<u32>(ios + kIosFlags, kSkipws | kDec);
    mem::write<s64>(ios + kIosPrecision, 6);
    mem::write<s64>(ios + kIosWidth, 0);
    mem::write<u64>(ios + kIosLoc, locale_imp());
    for (u32 o = 0x38; o < 0x88; o += 8) mem::write<u64>(ios + o, 0);  // callbacks, iword/pword
}
HLE_NAMED("__ZNSt3__18ios_base5clearEj", ios_clear) { set_state(c.g(0), u32(c.x(1))); }
HLE_NAMED("__ZNSt3__18ios_base33__set_badbit_and_consider_rethrowEv", ios_set_badbit) {
    gaddr ios = c.g(0);
    mem::write<u32>(ios + kIosState, state(ios) | kBad);
}
HLE_NAMED("__ZNSt3__19basic_iosIcNS_11char_traitsIcEEED2Ev", basic_ios_dtor) {}

// ---- basic_streambuf: the base class's members and default virtuals ----------------------------
#define SB "__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE"
HLE_NAMED(SB "C2Ev", sb_ctor) {
    gaddr sb = c.g(0);
    mem::write<u64>(sb + kSbLoc, locale_imp());
    for (u32 o = kSbEback; o <= kSbEpptr; o += 8) mem::write<u64>(sb + o, 0);
}
HLE_NAMED(SB "D2Ev", sb_dtor) {}
HLE_NAMED(SB "5imbueERKNS_6localeE", sb_imbue) {}
HLE_NAMED(SB "6setbufEPcl", sb_setbuf) { c.ret(c.x(0)); }
HLE_NAMED(SB "4syncEv", sb_sync) { c.ret(0); }
HLE_NAMED(SB "9showmanycEv", sb_showmanyc) { c.ret(0); }
HLE_NAMED(SB "5uflowEv", sb_uflow) {
    gaddr sb = c.g(0);
    s32 ch = to_int(c.call(vfn(sb, kVtUnderflow), {sb}));
    if (ch == kEof) return c.ret(u64(u32(kEof)));
    gaddr g = gaddr(mem::read<u64>(sb + kSbGptr));
    mem::write<u64>(sb + kSbGptr, g + 1);
    c.ret(mem::read<u8>(g));
}
HLE_NAMED(SB "6xsgetnEPcl", sb_xsgetn) {
    gaddr sb = c.g(0), to = gaddr(c.x(1));
    s64 n = s64(c.x(2)), done = 0;
    while (done < n) {
        gaddr g = gaddr(mem::read<u64>(sb + kSbGptr)), e = gaddr(mem::read<u64>(sb + kSbEgptr));
        if (g < e) {
            s64 k = std::min<s64>(n - done, s64(e - g));
            std::memmove(mem::g2h(gaddr(to + done)), mem::g2h(g), size_t(k));
            mem::write<u64>(sb + kSbGptr, g + k);
            done += k;
            continue;
        }
        s32 ch = to_int(c.call(vfn(sb, kVtUflow), {sb}));
        if (ch == kEof) break;
        mem::write<u8>(gaddr(to + done++), u8(ch));
    }
    c.ret(u64(done));
}
HLE_NAMED(SB "6xsputnEPKcl", sb_xsputn) {
    gaddr sb = c.g(0), from = gaddr(c.x(1));
    s64 n = s64(c.x(2)), done = 0;
    while (done < n) {
        gaddr p = gaddr(mem::read<u64>(sb + kSbPptr)), e = gaddr(mem::read<u64>(sb + kSbEpptr));
        if (p < e) {
            s64 k = std::min<s64>(n - done, s64(e - p));
            std::memmove(mem::g2h(p), mem::g2h(gaddr(from + done)), size_t(k));
            mem::write<u64>(sb + kSbPptr, p + k);
            done += k;
            continue;
        }
        u8 ch = mem::read<u8>(gaddr(from + done));
        if (to_int(c.call(vfn(sb, kVtOverflow), {sb, ch})) == kEof) break;
        ++done;
    }
    c.ret(u64(done));
}
#undef SB

// ---- istream / ostream / iostream ----------------------------------------------------------------
// The destructors have nothing to release (the base subobjects own no memory here); the deleting
// ones (D0) free the object with the game's operator delete (it was made with its operator new).
HLE_NAMED("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEED2Ev", is_d2) {}
HLE_NAMED("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEED1Ev", is_d1) {}
HLE_NAMED("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEED0Ev", is_d0) { libcxx_delete(c, c.g(0)); }
HLE_NAMED("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEED2Ev", os_d2) {}
HLE_NAMED("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEED1Ev", os_d1) {}
HLE_NAMED("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEED0Ev", os_d0) { libcxx_delete(c, c.g(0)); }
HLE_NAMED("__ZNSt3__114basic_iostreamIcNS_11char_traitsIcEEED2Ev", ios_d2) {}
HLE_NAMED("__ZNSt3__114basic_iostreamIcNS_11char_traitsIcEEED1Ev", ios_d1) {}
HLE_NAMED("__ZNSt3__114basic_iostreamIcNS_11char_traitsIcEEED0Ev", ios_d0) { libcxx_delete(c, c.g(0)); }

// istream::sentry(istream&, bool noskipws): the object is one bool (ok)
HLE_NAMED("__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEE6sentryC1ERS3_b", is_sentry) {
    gaddr self = c.g(0), ios = ios_of(c.g(1));
    bool noskipws = c.x(2) & 1;
    mem::write<u8>(self, 0);
    if (state(ios) != 0) {
        set_state(ios, state(ios) | kFail);
        return;
    }
    if (gaddr tie = gaddr(mem::read<u64>(ios + kIosTie)))
        if (gaddr tsb = rdbuf(ios_of(tie))) c.call(vfn(tsb, kVtSync), {tsb});
    if (!noskipws && (mem::read<u32>(ios + kIosFlags) & kSkipws)) {
        gaddr sb = rdbuf(ios);
        for (;;) {
            s32 ch = sgetc(c, sb);
            if (ch == kEof) {
                set_state(ios, state(ios) | kEofBit | kFail);
                break;
            }
            if (!(ch == ' ' || (ch >= '\t' && ch <= '\r'))) break;
            sbumpc(c, sb);
        }
    }
    mem::write<u8>(self, state(ios) == 0);
}

// ostream::sentry: bool ok, then the stream
HLE_NAMED("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE6sentryC1ERS3_", os_sentry) {
    gaddr self = c.g(0), os = c.g(1), ios = ios_of(os);
    mem::write<u8>(self, 0);
    mem::write<u64>(self + 8, os);
    if (state(ios) != 0) return;
    if (gaddr tie = gaddr(mem::read<u64>(ios + kIosTie)))
        if (gaddr tsb = rdbuf(ios_of(tie))) c.call(vfn(tsb, kVtSync), {tsb});
    mem::write<u8>(self, 1);
}
HLE_NAMED("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE6sentryD1Ev", os_sentry_dtor) {
    gaddr os = gaddr(mem::read<u64>(c.g(0) + 8)), ios = ios_of(os);
    gaddr sb = rdbuf(ios);
    if (sb && state(ios) == 0 && (mem::read<u32>(ios + kIosFlags) & kUnitbuf))
        if (to_int(c.call(vfn(sb, kVtSync), {sb})) == -1) set_state(ios, state(ios) | kBad);
}

// ostream << int, formatted as num_put<char> does in the "C" locale
HLE_NAMED("__ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEElsEi", os_put_int) {
    gaddr os = c.g(0), ios = ios_of(os);
    c.ret(os);
    if (state(ios) != 0) return;
    if (gaddr tie = gaddr(mem::read<u64>(ios + kIosTie)))
        if (gaddr tsb = rdbuf(ios_of(tie))) c.call(vfn(tsb, kVtSync), {tsb});
    s32 v = s32(u32(c.x(1)));
    u32 flags = mem::read<u32>(ios + kIosFlags);
    u32 base = flags & kBasefield;
    std::string s;
    size_t prefix = 0;
    char buf[32];
    if (base == kOct || base == kHex) {  // printed as unsigned, as libc++ does for int
        u32 u = u32(v);
        if (base == kHex) {
            std::snprintf(buf, sizeof buf, (flags & kUppercase) ? "%X" : "%x", u);
            if ((flags & kShowbase) && u) s = (flags & kUppercase) ? "0X" : "0x";
        } else {
            std::snprintf(buf, sizeof buf, "%o", u);
            if ((flags & kShowbase) && u) s = "0";
        }
        prefix = s.size();
        s += buf;
    } else {
        if (v < 0) s = "-";
        else if (flags & kShowpos) s = "+";
        prefix = s.size();
        std::snprintf(buf, sizeof buf, "%u", v < 0 ? 0u - u32(v) : u32(v));
        s += buf;
    }
    (void)kBoolalpha;
    (void)kFixed;
    (void)kRight;
    put_formatted(c, os, s, prefix);
    if ((flags & kUnitbuf) && state(ios) == 0)
        if (gaddr sb = rdbuf(ios))
            if (to_int(c.call(vfn(sb, kVtSync), {sb})) == -1) set_state(ios, state(ios) | kBad);
}

}  // namespace lcs::ios::hle
