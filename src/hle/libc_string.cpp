// PS5_GTALCS - bionic's string, memory, ctype, wide-character and number-conversion functions.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/hle.h"

#include "core/elf.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <strings.h>

namespace lcs::hle {

// The game's wchar_t is 32-bit; the host's may not be (the console's is 16-bit), so the wide
// functions work on u32 and never on the host's wchar_t.

namespace {

// Translates a host pointer that points into a guest string back to a guest address.
u32 back(const void* p, gaddr fallback_base, const void* host_base) {
    if (!p) return 0;
    return fallback_base + u32(static_cast<const char*>(p) - static_cast<const char*>(host_base));
}

}  // namespace

// ---- memory ---------------------------------------------------------------------------------------
HLE(memcpy) { std::memcpy(P<u8>(c, 0), P<u8>(c, 1), A(c, 2)); }  // r0 is already dest
HLE(memmove) { std::memmove(P<u8>(c, 0), P<u8>(c, 1), A(c, 2)); }
HLE(memset) { std::memset(P<u8>(c, 0), int(A(c, 1)), A(c, 2)); }
HLE(memcmp) { c.ret(u32(std::memcmp(P<u8>(c, 0), P<u8>(c, 1), A(c, 2)))); }
HLE(memchr) {
    gaddr s = A(c, 0);
    auto* r = std::memchr(mem::g2h(s), int(A(c, 1)), A(c, 2));
    c.ret(back(r, s, mem::g2h(s)));
}

// ---- strings --------------------------------------------------------------------------------------
HLE(strlen) { c.ret(u32(std::strlen(S(c, 0)))); }
HLE(strcmp) { c.ret(u32(std::strcmp(S(c, 0), S(c, 1)))); }
HLE(strncmp) { c.ret(u32(std::strncmp(S(c, 0), S(c, 1), A(c, 2)))); }
HLE(strcasecmp) { c.ret(u32(::strcasecmp(S(c, 0), S(c, 1)))); }
HLE(strncasecmp) { c.ret(u32(::strncasecmp(S(c, 0), S(c, 1), A(c, 2)))); }
HLE(strcoll) { c.ret(u32(std::strcmp(S(c, 0), S(c, 1)))); }  // the "C" locale
HLE(strxfrm) {
    // "C" locale: a copy. Returns the length of the source.
    const char* src = S(c, 1);
    u32 n = A(c, 2), len = u32(std::strlen(src));
    if (n) {
        u32 k = len < n - 1 ? len : n - 1;
        std::memcpy(P<char>(c, 0), src, k);
        P<char>(c, 0)[k] = 0;
    }
    c.ret(len);
}
HLE(strcpy) { std::strcpy(P<char>(c, 0), S(c, 1)); }
HLE(strncpy) { std::strncpy(P<char>(c, 0), S(c, 1), A(c, 2)); }
HLE(strcat) { std::strcat(P<char>(c, 0), S(c, 1)); }
HLE(strchr) {
    gaddr s = A(c, 0);
    c.ret(back(std::strchr(mem::str(s), int(A(c, 1))), s, mem::g2h(s)));
}
HLE(strrchr) {
    gaddr s = A(c, 0);
    c.ret(back(std::strrchr(mem::str(s), int(A(c, 1))), s, mem::g2h(s)));
}
HLE(strstr) {
    gaddr s = A(c, 0);
    c.ret(back(std::strstr(mem::str(s), S(c, 1)), s, mem::g2h(s)));
}
HLE(strdup) {
    const char* s = S(c, 0);
    u32 n = u32(std::strlen(s)) + 1;
    gaddr d = mem::heap_alloc(n);
    if (d) std::memcpy(mem::g2h(d), s, n);
    c.ret(d);
}
HLE(strtok) {
    // strtok keeps its position per thread in bionic; the game's uses are single-threaded parsers.
    static thread_local gaddr save = 0;
    gaddr s = A(c, 0) ? A(c, 0) : save;
    const char* delim = S(c, 1);
    if (!s) return c.ret(0);
    char* p = mem::ptr<char>(s);
    p += std::strspn(p, delim);
    if (!*p) {
        save = 0;
        return c.ret(0);
    }
    char* end = p + std::strcspn(p, delim);
    if (*end) {
        *end = 0;
        save = mem::h2g(end + 1);
    } else {
        save = 0;
    }
    c.ret(mem::h2g(p));
}
HLE(strerror) {
    static gaddr buf = mem::data_alloc(128);
    std::snprintf(mem::ptr<char>(buf), 128, "error %d", s32(A(c, 0)));
    c.ret(buf);
}

// ---- conversions ---------------------------------------------------------------------------------
HLE(atoi) { c.ret(u32(std::atoi(S(c, 0)))); }
HLE(strtod) {
    const char* s = S(c, 0);
    char* end = nullptr;
    double v = std::strtod(s, &end);
    if (A(c, 1)) mem::write<u32>(A(c, 1), A(c, 0) + u32(end - s));
    c.retd(v);
}
HLE(strtoul) {
    const char* s = S(c, 0);
    char* end = nullptr;
    unsigned long long v = std::strtoull(s, &end, int(A(c, 2)));
    if (A(c, 1)) mem::write<u32>(A(c, 1), A(c, 0) + u32(end - s));
    if (v > 0xFFFFFFFFull && !(s[std::strspn(s, " \t\n")] == '-')) v = 0xFFFFFFFFull;
    c.ret(u32(v));
}

// ---- ctype ---------------------------------------------------------------------------------------
HLE(isalnum) { c.ret(std::isalnum(int(A(c, 0)) & 0xFF) ? 1 : 0); }
HLE(isalpha) { c.ret(std::isalpha(int(A(c, 0)) & 0xFF) ? 1 : 0); }
HLE(isspace) { c.ret(std::isspace(int(A(c, 0)) & 0xFF) ? 1 : 0); }
HLE(tolower) { s32 v = s32(A(c, 0)); c.ret(u32(v >= 'A' && v <= 'Z' ? v + 32 : v)); }

// ---- wide characters (the "C" locale; the game's wchar_t is UTF-32) -------------------------------
HLE(wcslen) {
    const u32* s = P<u32>(c, 0);
    u32 n = 0;
    while (s[n]) ++n;
    c.ret(n);
}
HLE(wmemcpy) { std::memcpy(P<u8>(c, 0), P<u8>(c, 1), size_t(A(c, 2)) * 4); }
HLE(wmemmove) { std::memmove(P<u8>(c, 0), P<u8>(c, 1), size_t(A(c, 2)) * 4); }
HLE(wmemset) {
    u32* d = P<u32>(c, 0);
    u32 v = A(c, 1), n = A(c, 2);
    for (u32 i = 0; i < n; ++i) d[i] = v;
}
HLE(wmemcmp) {
    const u32* a = P<u32>(c, 0);
    const u32* b = P<u32>(c, 1);
    u32 n = A(c, 2), r = 0;
    for (u32 i = 0; i < n; ++i)
        if (a[i] != b[i]) {
            r = a[i] < b[i] ? u32(-1) : 1;
            break;
        }
    c.ret(r);
}
HLE(wmemchr) {
    gaddr s = A(c, 0);
    u32 ch = A(c, 1), n = A(c, 2);
    for (u32 i = 0; i < n; ++i)
        if (mem::read<u32>(s + i * 4) == ch) return c.ret(s + i * 4);
    c.ret(0);
}
HLE(wcscoll) {
    const u32* a = P<u32>(c, 0);
    const u32* b = P<u32>(c, 1);
    while (*a && *a == *b) ++a, ++b;
    c.ret(*a < *b ? u32(-1) : *a > *b ? 1 : 0);
}
HLE(wcsxfrm) {
    const u32* src = P<u32>(c, 1);
    u32 n = A(c, 2), len = 0;
    while (src[len]) ++len;
    if (n) {
        u32 k = len < n - 1 ? len : n - 1;
        std::memcpy(P<u32>(c, 0), src, k * 4);
        P<u32>(c, 0)[k] = 0;
    }
    c.ret(len);
}
HLE(towlower) { c.ret(u32(std::towlower(wint_t(A(c, 0))))); }
HLE(towupper) { c.ret(u32(std::towupper(wint_t(A(c, 0))))); }
HLE(btowc) { s32 v = s32(A(c, 0)); c.ret(v >= 0 && v < 0x80 ? u32(v) : 0xFFFFFFFF); }  // WEOF
HLE(wctob) { u32 v = A(c, 0); c.ret(v < 0x80 ? v : 0xFFFFFFFF); }
HLE(mbrtowc) {
    // "C" locale: one byte is one character.
    gaddr pwc = A(c, 0), s = A(c, 1);
    u32 n = A(c, 2);
    if (!s) return c.ret(0);
    if (!n) return c.ret(u32(-2));
    u8 b = mem::read<u8>(s);
    if (pwc) mem::write<u32>(pwc, b);
    c.ret(b ? 1 : 0);
}
HLE(wcrtomb) {
    gaddr s = A(c, 0);
    u32 wc = A(c, 1);
    if (!s) return c.ret(1);
    if (wc > 0xFF) {
        cpu::set_guest_errno(84);  // EILSEQ
        return c.ret(u32(-1));
    }
    mem::write<u8>(s, u8(wc));
    c.ret(1);
}

// wctype()/iswctype(): bionic's property numbers (wctype_t) are the order of this table.
namespace {
const char* const kWcTypes[] = {"", "alnum", "alpha", "blank", "cntrl", "digit", "graph",
                                "lower", "print", "punct", "space", "upper", "xdigit"};
}
HLE(wctype) {
    const char* n = S(c, 0);
    for (u32 i = 1; i < sizeof(kWcTypes) / sizeof(kWcTypes[0]); ++i)
        if (!std::strcmp(n, kWcTypes[i])) return c.ret(i);
    c.ret(0);
}
HLE(iswctype) {
    wint_t ch = wint_t(A(c, 0));
    bool r = false;
    switch (A(c, 1)) {
    case 1: r = std::iswalnum(ch); break;
    case 2: r = std::iswalpha(ch); break;
    case 3: r = std::iswblank(ch); break;
    case 4: r = std::iswcntrl(ch); break;
    case 5: r = std::iswdigit(ch); break;
    case 6: r = std::iswgraph(ch); break;
    case 7: r = std::iswlower(ch); break;
    case 8: r = std::iswprint(ch); break;
    case 9: r = std::iswpunct(ch); break;
    case 10: r = std::iswspace(ch); break;
    case 11: r = std::iswupper(ch); break;
    case 12: r = std::iswxdigit(ch); break;
    default: break;
    }
    c.ret(r ? 1 : 0);
}

// ---- bionic's data objects ------------------------------------------------------------------------
// Old bionic exports these as pointers to tables (ctype.h indexes (_ctype_ + 1)[c]).
void install_ctype_data() {
    enum { U = 0x01, L = 0x02, N = 0x04, Sp = 0x08, Pu = 0x10, C = 0x20, X = 0x40, B = 0x80 };
    gaddr ctab = mem::data_alloc(1 + 256);
    u8* t = mem::ptr<u8>(ctab);
    for (int ch = 0; ch < 128; ++ch) {
        u8 f = 0;
        if (std::isupper(ch)) f |= U;
        if (std::islower(ch)) f |= L;
        if (std::isdigit(ch)) f |= N;
        if (std::isspace(ch)) f |= Sp;
        if (std::ispunct(ch)) f |= Pu;
        if (std::iscntrl(ch)) f |= C;
        if (std::isxdigit(ch) && !std::isdigit(ch)) f |= X;
        if (ch == ' ') f |= B;
        t[1 + ch] = f;
    }
    gaddr ctype_ptr = mem::data_alloc(4);
    mem::write<u32>(ctype_ptr, ctab);
    elf::provide_data("_ctype_", ctype_ptr);

    gaddr lower = mem::data_alloc(2 * 257), upper = mem::data_alloc(2 * 257);
    for (int ch = -1; ch < 256; ++ch) {
        int lo = (ch >= 'A' && ch <= 'Z') ? ch + 32 : ch;
        int up = (ch >= 'a' && ch <= 'z') ? ch - 32 : ch;
        mem::write<s16>(lower + 2 * (ch + 1), s16(lo));
        mem::write<s16>(upper + 2 * (ch + 1), s16(up));
    }
    gaddr lp = mem::data_alloc(4), up = mem::data_alloc(4);
    mem::write<u32>(lp, lower);
    mem::write<u32>(up, upper);
    elf::provide_data("_tolower_tab_", lp);
    elf::provide_data("_toupper_tab_", up);
}

}  // namespace lcs::hle
