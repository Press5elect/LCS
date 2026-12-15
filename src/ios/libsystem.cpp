// PS5_GTALCS - the iOS build's libSystem: the C library, threads, locks, time, files and
// dispatch, as the game's arm64 code calls them (Darwin's ABI and structure layouts).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/thread_hook.h"
#include "ios/foundation.h"
#include "ios/hle64.h"
#include "core/stream_stats.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace lcs::ios::hle {

using foundation::host_bundle_dir;
using foundation::host_home_dir;

// ---- errno and paths -------------------------------------------------------------------------------
int darwin_errno(int e) {
    switch (e) {
    case EAGAIN: return 35;
    case EINPROGRESS: return 36;
    case EALREADY: return 37;
    case ENOTSOCK: return 38;
    case ENOTSUP: return 45;
    case EADDRINUSE: return 48;
    case ENETDOWN: return 50;
    case ENETUNREACH: return 51;
    case ECONNRESET: return 54;
    case ENOTCONN: return 57;
    case ETIMEDOUT: return 60;
    case ECONNREFUSED: return 61;
    case ENAMETOOLONG: return 63;
    case EHOSTUNREACH: return 65;
    case ENOTEMPTY: return 66;
    case ENOSYS: return 78;
    case EOVERFLOW: return 84;
    default: return e <= 34 ? e : 22;
    }
}
void set_errno_from_host() { cpu64::set_guest_errno(darwin_errno(errno)); }

std::string host_path(const char* g) {
    if (!g) return "";
    std::string p = g;
    auto under = [&](const char* prefix, const std::string& host) -> bool {
        size_t n = std::strlen(prefix);
        if (p.compare(0, n, prefix) == 0 && (p.size() == n || p[n] == '/')) {
            p = host + p.substr(n);
            return true;
        }
        return false;
    };
    if (under(foundation::kBundlePath, host_bundle_dir())) return p;
    if (under(foundation::kHomePath, host_home_dir())) return p;
    if (!p.empty() && p[0] != '/') return host_bundle_dir() + "/" + p;  // relative: the bundle
    return p;
}

// ---- formatting ---------------------------------------------------------------------------------------
std::string format(const char* fmt, VaCursor& args) {
    std::string out;
    if (!fmt) return "(null)";
    char spec[64], buf[512];
    for (const char* p = fmt; *p;) {
        if (*p != '%') {
            const char* q = std::strchr(p, '%');
            size_t n = q ? size_t(q - p) : std::strlen(p);
            out.append(p, n);
            p += n;
            continue;
        }
        const char* start = p++;
        if (*p == '%') {
            out += '%';
            ++p;
            continue;
        }
        std::string flags;
        while (*p && std::strchr("-+ #0'", *p)) flags += *p++;
        int width = -1, prec = -1;
        if (*p == '*') {
            width = s32(args.u32v());
            if (width < 0) {  // a negative '*' width means left-justified
                flags += '-';
                width = width == INT32_MIN ? INT32_MAX : -width;
            }
            ++p;
        } else {
            while (*p >= '0' && *p <= '9') width = (width < 0 ? 0 : width * 10) + (*p++ - '0');
        }
        if (*p == '.') {
            ++p;
            prec = 0;
            if (*p == '*') {
                prec = s32(args.u32v());
                if (prec < 0) prec = -1;  // a negative '*' precision is taken as omitted
                ++p;
            } else {
                while (*p >= '0' && *p <= '9') prec = prec * 10 + (*p++ - '0');
            }
        }
        int longs = 0;  // 'l', 'll', 'q', 'j', 'z', 't' are 64-bit on arm64
        bool half = false, hh = false;
        for (;; ++p) {
            if (*p == 'l' || *p == 'q' || *p == 'j' || *p == 'z' || *p == 't') ++longs;
            else if (*p == 'h') { hh = half; half = true; }
            else if (*p == 'L') {}
            else break;
        }
        char conv = *p ? *p++ : 0;
        auto padded = [&](std::string val) {
            if (width > 0 && val.size() < size_t(width)) {
                std::string pad(size_t(width) - val.size(), ' ');
                val = flags.find('-') != std::string::npos ? val + pad : pad + val;
            }
            return val;
        };
        std::string base = "%" + flags;
        if (width >= 0) base += std::to_string(width);
        if (prec >= 0) base += "." + std::to_string(prec);
        switch (conv) {
        case 'd':
        case 'i':
        case 'D': {
            u64 raw = args.u64v();
            long long v = longs ? (long long)s64(raw) : hh ? (long long)s8(raw) : half ? (long long)s16(raw) : (long long)s32(raw);
            std::snprintf(spec, sizeof spec, "%sll%c", base.c_str(), conv == 'D' ? 'd' : conv);
            std::snprintf(buf, sizeof buf, spec, v);
            out += buf;
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o':
        case 'U':
        case 'O': {
            u64 raw = args.u64v();
            unsigned long long v = longs ? raw : hh ? u8(raw) : half ? u16(raw) : u32(raw);
            char k = conv == 'U' ? 'u' : conv == 'O' ? 'o' : conv;
            std::snprintf(spec, sizeof spec, "%sll%c", base.c_str(), k);
            std::snprintf(buf, sizeof buf, spec, v);
            out += buf;
            break;
        }
        case 'c':
        case 'C': {
            u32 v = args.u32v();
            std::string ch;
            if (v < 0x80) ch += char(v);
            else if (v < 0x800) { ch += char(0xC0 | v >> 6); ch += char(0x80 | (v & 0x3F)); }
            else { ch += char(0xE0 | v >> 12); ch += char(0x80 | ((v >> 6) & 0x3F)); ch += char(0x80 | (v & 0x3F)); }
            out += padded(ch);
            break;
        }
        case 's':
        case 'S':
        case '@': {
            gaddr s = args.ptr();
            std::string val;
            if (conv == '@') {
                val = foundation::describe(s);
            } else if (!s) {
                val = "(null)";
            } else if (longs || conv == 'S') {
                for (gaddr w = s;; w += 4) {  // wchar_t is 32-bit on Darwin
                    u32 ch = mem::read<u32>(w);
                    if (!ch || (prec >= 0 && val.size() >= size_t(prec))) break;
                    if (ch <= 0xFF) val += char(ch);
                }
            } else {
                const char* hs = mem::str(s);
                val = prec >= 0 ? std::string(hs, strnlen(hs, size_t(prec))) : std::string(hs);
            }
            out += padded(val);
            break;
        }
        case 'p':
            std::snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)args.u64v());
            out += padded(buf);
            break;
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
            double v = args.f64();
            std::snprintf(spec, sizeof spec, "%s%c", base.c_str(), conv);
            std::snprintf(buf, sizeof buf, spec, v);
            out += buf;
            break;
        }
        case 'n': {
            gaddr dst = args.ptr();
            if (!dst) break;
            if (hh) mem::write<u8>(dst, u8(out.size()));
            else if (half) mem::write<u16>(dst, u16(out.size()));
            else if (longs) mem::write<u64>(dst, u64(out.size()));
            else mem::write<u32>(dst, u32(out.size()));
            break;
        }
        default:
            out.append(start, size_t(p - start));
            break;
        }
    }
    return out;
}

int scan(const char* in, const char* fmt, VaCursor& a) {
    // The format split into one-conversion pieces, each run on the host with its pointer
    // translated; the pieces chain through %n.
    int total = 0;
    size_t off = 0, inlen = std::strlen(in);
    std::string pend;
    for (const char* p = fmt; *p;) {
        if (*p != '%') {
            pend += *p++;
            continue;
        }
        std::string piece = pend + *p++;
        pend.clear();
        if (*p == '%') {
            pend = piece + *p++;
            continue;
        }
        bool suppress = false;
        if (*p == '*') {
            suppress = true;
            piece += *p++;
        }
        while (*p >= '0' && *p <= '9') piece += *p++;
        int longs = 0;
        std::string len;
        for (;; ++p) {
            if (*p == 'l' || *p == 'q' || *p == 'j' || *p == 'z' || *p == 't') ++longs;
            else if (*p == 'h') len += 'h';
            else if (*p == 'L') longs = 2;
            else break;
        }
        char conv = *p;
        if (!conv) break;
        if (conv == 'n') {
            // %n stores the count of input consumed so far, at the width its length modifier gives;
            // only the literal text before it is matched here
            ++p;
            int used = -1;
            std::string lit = piece.substr(0, piece.rfind('%'));
            lit += "%n";
            if (off > inlen) break;
            std::sscanf(in + off, lit.c_str(), &used);
            if (used < 0) break;
            off += size_t(used);
            if (!suppress) {
                gaddr d = a.ptr();
                if (len == "hh") mem::write<u8>(d, u8(off));
                else if (len == "h") mem::write<u16>(d, u16(off));
                else if (longs) mem::write<u64>(d, u64(off));
                else mem::write<u32>(d, u32(off));
            }
            continue;
        }
        if (conv == '[') {
            piece += len;
            while (*p && *p != ']') piece += *p++;
            if (*p) piece += *p++;
        } else {
            if (std::strchr("eEfgGaA", conv)) len = longs ? "l" : "";
            else if (std::strchr("cs", conv)) len = "";
            else if (longs) len = "ll";
            piece += len;
            piece += conv;
            ++p;
        }
        piece += "%n";
        int used = -1;
        int r;
        void* dst = suppress ? nullptr : mem::g2h(a.ptr());
        if (off > inlen) break;
        if (suppress) r = std::sscanf(in + off, piece.c_str(), &used);
        else r = std::sscanf(in + off, piece.c_str(), dst, &used);
        if (r == EOF) return total ? total : EOF;
        if (used < 0) break;
        if (!suppress && conv != 'n') total += r;
        off += size_t(used);
    }
    return total;
}

// ---- memory and strings --------------------------------------------------------------------------------
// posix_memalign above the heap's 16: the aligned pointer handed out, mapped to the block it lies in,
// so free/realloc/malloc_size find the block's header again
std::mutex g_aligned_lock;
std::unordered_map<gaddr, gaddr> g_aligned;
std::atomic<u32> g_aligned_count{0};
gaddr heap_block(gaddr p, bool take) {
    if (!p || !g_aligned_count.load(std::memory_order_relaxed)) return p;
    std::lock_guard lk(g_aligned_lock);
    auto it = g_aligned.find(p);
    if (it == g_aligned.end()) return p;
    gaddr b = it->second;
    if (take) {
        g_aligned.erase(it);
        g_aligned_count.fetch_sub(1, std::memory_order_relaxed);
    }
    return b;
}

HLE(_malloc) { c.ret(c.x(0) >> 32 ? 0 : mem::heap_alloc(u32(c.x(0)))); }  // over 4 GiB: NULL, never a small block
HLE(_calloc) {
    const u64 n = c.x(0), size = c.x(1);
    if (n >> 32 || size >> 32 || n * size >> 32) return c.ret(0);
    c.ret(mem::heap_calloc(u32(n), u32(size)));
}
HLE(_realloc) {
    gaddr p = c.g(0);
    gaddr b = heap_block(p, false);
    if (b == p) {
        c.ret(mem::heap_realloc(p, u32(c.x(1))));
        return;
    }
    // an over-aligned block: a new plain one, the data copied from the aligned start
    u32 n = u32(c.x(1));
    u32 have = mem::heap_usable(b) - u32(p - b);
    gaddr q = mem::heap_alloc(n);
    if (!q) {
        c.ret(0);
        return;
    }
    std::memcpy(mem::g2h(q), mem::g2h(p), have < n ? have : n);
    heap_block(p, true);
    mem::heap_free(b);
    c.ret(q);
}
HLE(_free) { mem::heap_free(heap_block(c.g(0), true)); }
HLE(_malloc_size) {
    gaddr p = c.g(0);
    gaddr b = heap_block(p, false);
    c.ret(b == p ? mem::heap_usable(p) : mem::heap_usable(b) - u32(p - b));
}
HLE(_posix_memalign) {
    u64 al = c.x(1), n = c.x(2);
    if (al < 8 || (al & (al - 1))) {
        c.ret(22);  // EINVAL
        return;
    }
    if (n + al > 0xF0000000ull) {
        c.ret(12);  // ENOMEM
        return;
    }
    gaddr p = mem::heap_alloc(u32(al <= 16 ? n : n + al));
    if (!p) {
        c.ret(12);
        return;
    }
    gaddr a = gaddr((u64(p) + al - 1) & ~(al - 1));
    if (a != p) {
        std::lock_guard lk(g_aligned_lock);
        g_aligned[a] = p;
        g_aligned_count.fetch_add(1, std::memory_order_relaxed);
    }
    mem::write<u64>(c.g(0), a);
    c.ret(0);
}
HLE(_memcpy) { std::memcpy(mem::g2h(c.g(0)), mem::g2h(c.g(1)), size_t(c.x(2))); }
HLE(_memmove) { std::memmove(mem::g2h(c.g(0)), mem::g2h(c.g(1)), size_t(c.x(2))); }
HLE(_memset) { std::memset(mem::g2h(c.g(0)), int(c.x(1)), size_t(c.x(2))); }
HLE(___memcpy_chk) { std::memmove(mem::g2h(c.g(0)), mem::g2h(c.g(1)), size_t(c.x(2))); }
HLE(___memmove_chk) { std::memmove(mem::g2h(c.g(0)), mem::g2h(c.g(1)), size_t(c.x(2))); }
HLE(___memset_chk) { std::memset(mem::g2h(c.g(0)), int(c.x(1)), size_t(c.x(2))); }
HLE(_bzero) { std::memset(mem::g2h(c.g(0)), 0, size_t(c.x(1))); }
HLE(_memset_pattern16) {
    u8* d = mem::ptr<u8>(c.g(0));
    const u8* pat = mem::ptr<u8>(c.g(1));
    size_t n = size_t(c.x(2));
    for (size_t i = 0; i < n; ++i) d[i] = pat[i & 15];
}
HLE(_memcmp) { c.ret(u64(s64(std::memcmp(mem::g2h(c.g(0)), mem::g2h(c.g(1)), size_t(c.x(2)))))); }
HLE(_memchr) {
    gaddr s = c.g(0);
    auto* r = static_cast<const u8*>(std::memchr(mem::g2h(s), int(c.x(1)), size_t(c.x(2))));
    c.ret(r ? mem::h2g(r) : 0);
}
HLE(_strlen) { c.ret(std::strlen(c.str(0))); }
HLE(_strnlen) { c.ret(strnlen(c.str(0), size_t(c.x(1)))); }
HLE(_strcmp) { c.ret(u64(s64(std::strcmp(c.str(0), c.str(1))))); }
HLE(_strncmp) { c.ret(u64(s64(std::strncmp(c.str(0), c.str(1), size_t(c.x(2)))))); }
HLE(_strcasecmp) { c.ret(u64(s64(strcasecmp(c.str(0), c.str(1))))); }
HLE(_strncasecmp) { c.ret(u64(s64(strncasecmp(c.str(0), c.str(1), size_t(c.x(2)))))); }
HLE(_strcpy) { std::strcpy(mem::ptr<char>(c.g(0)), c.str(1)); }
HLE(___strcpy_chk) { std::strcpy(mem::ptr<char>(c.g(0)), c.str(1)); }
HLE(_strncpy) { std::strncpy(mem::ptr<char>(c.g(0)), c.str(1), size_t(c.x(2))); }
HLE(___strncpy_chk) { std::strncpy(mem::ptr<char>(c.g(0)), c.str(1), size_t(c.x(2))); }
HLE(_strcat) { std::strcat(mem::ptr<char>(c.g(0)), c.str(1)); }
HLE(___strcat_chk) { std::strcat(mem::ptr<char>(c.g(0)), c.str(1)); }
HLE(_strncat) { std::strncat(mem::ptr<char>(c.g(0)), c.str(1), size_t(c.x(2))); }
HLE(_strlcpy) {
    const char* src = c.str(1);
    size_t n = size_t(c.x(2)), len = std::strlen(src);
    if (n) {
        size_t k = std::min(len, n - 1);
        std::memcpy(mem::g2h(c.g(0)), src, k);
        mem::write<u8>(gaddr(c.g(0) + k), 0);
    }
    c.ret(len);
}
HLE(_strchr) {
    const char* r = std::strchr(c.str(0), int(c.x(1)));
    c.ret(r ? mem::h2g(r) : 0);
}
HLE(_strrchr) {
    const char* r = std::strrchr(c.str(0), int(c.x(1)));
    c.ret(r ? mem::h2g(r) : 0);
}
HLE(_strstr) {
    const char* r = std::strstr(c.str(0), c.str(1));
    c.ret(r ? mem::h2g(r) : 0);
}
HLE(_strdup) {  // from the heap, as Darwin's: free, realloc and malloc_size work on it
    const std::string v = c.str(0);
    const gaddr p = mem::heap_alloc(u32(v.size() + 1));
    if (p) std::memcpy(mem::ptr<char>(p), v.c_str(), v.size() + 1);
    c.ret(p);
}
HLE(_strtok) {
    thread_local gaddr t_next = 0;
    gaddr s = c.g(0) ? c.g(0) : t_next;
    if (!s) return c.ret(0);
    const char* delim = c.str(1);
    char* h = mem::ptr<char>(s);
    h += std::strspn(h, delim);
    if (!*h) {
        t_next = 0;
        return c.ret(0);
    }
    char* e = h + std::strcspn(h, delim);
    if (*e) {
        *e = 0;
        t_next = mem::h2g(e + 1);
    } else {
        t_next = 0;
    }
    c.ret(mem::h2g(h));
}
HLE(_strtoul) {
    char* end = nullptr;
    unsigned long long v = std::strtoull(c.str(0), &end, int(c.x(2)));
    if (c.g(1)) mem::write<u64>(c.g(1), mem::h2g(end));
    c.ret(v);
}
HLE(_strtol) {
    char* end = nullptr;
    long long v = std::strtoll(c.str(0), &end, int(c.x(2)));
    if (c.g(1)) mem::write<u64>(c.g(1), mem::h2g(end));
    c.ret(u64(v));
}
HLE(_strtod) {
    char* end = nullptr;
    double v = std::strtod(c.str(0), &end);
    if (c.g(1)) mem::write<u64>(c.g(1), mem::h2g(end));
    c.retd(v);
}
HLE(_strtof) {
    char* end = nullptr;
    float v = std::strtof(c.str(0), &end);
    if (c.g(1)) mem::write<u64>(c.g(1), mem::h2g(end));
    c.retf(v);
}
HLE(_atoi) { c.ret(u64(s64(std::atoi(c.str(0))))); }
HLE(_atol) { c.ret(u64(s64(std::atol(c.str(0))))); }
HLE(_atof) { c.retd(std::atof(c.str(0))); }
HLE(_strerror) {
    static std::mutex m;
    static std::unordered_map<int, gaddr> made;
    std::lock_guard lk(m);
    int e = int(c.x(0));
    auto it = made.find(e);
    if (it == made.end()) it = made.emplace(e, mem::data_strdup("error " + std::to_string(e))).first;
    c.ret(it->second);
}

// ctype: Darwin's _RuneLocale (the inline isxxx() read its __runetype table)
namespace {
constexpr u32 CA = 0x100, CC = 0x200, CD = 0x400, CG = 0x800, CL = 0x1000, CP = 0x2000, CS = 0x4000, CU = 0x8000,
              CX = 0x10000, CB = 0x20000, CR = 0x40000;
u32 rune_type(int ch) {
    if (ch < 0 || ch > 127) return 0;
    u32 t = 0;
    if (std::isalpha(ch)) t |= CA;
    if (std::iscntrl(ch)) t |= CC;
    if (std::isdigit(ch)) t |= CD | (u32(ch - '0') & 0xFF);
    if (std::isgraph(ch)) t |= CG;
    if (std::islower(ch)) t |= CL;
    if (std::ispunct(ch)) t |= CP;
    if (std::isspace(ch)) t |= CS;
    if (std::isupper(ch)) t |= CU;
    if (std::isxdigit(ch)) t |= CX;
    if (ch == ' ' || ch == '\t') t |= CB;
    if (std::isprint(ch)) t |= CR;
    return t;
}
}  // namespace
HLE_DATA("__DefaultRuneLocale", rune_locale) {
    gaddr r = mem::data_alloc(0x1000, 16);
    std::memcpy(mem::g2h(r), "RuneMagA", 8);
    std::memcpy(mem::g2h(r + 8), "NONE", 4);
    for (int i = 0; i < 256; ++i) {
        mem::write<u32>(r + 60 + i * 4, rune_type(i));
        mem::write<s32>(r + 1084 + i * 4, i < 128 ? std::tolower(i) : i);
        mem::write<s32>(r + 2108 + i * 4, i < 128 ? std::toupper(i) : i);
    }
    return r;
}
HLE(___maskrune) { c.ret(rune_type(int(c.x(0))) & u32(c.x(1))); }
HLE(___tolower) { int ch = int(c.x(0)); c.ret(u64(s64(ch >= 0 && ch < 128 ? std::tolower(ch) : ch))); }
HLE(___toupper) { int ch = int(c.x(0)); c.ret(u64(s64(ch >= 0 && ch < 128 ? std::toupper(ch) : ch))); }
HLE(_tolower) { int ch = int(c.x(0)); c.ret(u64(s64(ch >= 0 && ch < 128 ? std::tolower(ch) : ch))); }
HLE(_toupper) { int ch = int(c.x(0)); c.ret(u64(s64(ch >= 0 && ch < 128 ? std::toupper(ch) : ch))); }

// ---- maths ------------------------------------------------------------------------------------------------
#define MATHF1(n) HLE(_##n) { c.retf(::n(c.s(0))); }
#define MATHD1(n) HLE(_##n) { c.retd(::n(c.d(0))); }
MATHF1(sinf) MATHF1(cosf) MATHF1(tanf) MATHF1(asinf) MATHF1(acosf) MATHF1(atanf) MATHF1(logf) MATHF1(exp2f)
MATHF1(sqrtf) MATHF1(expf) MATHF1(floorf) MATHF1(ceilf) MATHF1(log10f) MATHF1(roundf) MATHF1(truncf) MATHF1(log2f)
MATHD1(sin) MATHD1(cos) MATHD1(tan) MATHD1(sqrt) MATHD1(floor) MATHD1(ceil) MATHD1(log) MATHD1(exp) MATHD1(atan)
MATHD1(log10) MATHD1(round) MATHD1(asin) MATHD1(acos) MATHD1(log2) MATHD1(exp2) MATHD1(trunc)
HLE(_atan2f) { c.retf(std::atan2(c.s(0), c.s(1))); }
HLE(_atan2) { c.retd(std::atan2(c.d(0), c.d(1))); }
HLE(_fmodf) { c.retf(std::fmod(c.s(0), c.s(1))); }
HLE(_fmod) { c.retd(std::fmod(c.d(0), c.d(1))); }
HLE(_powf) { c.retf(std::pow(c.s(0), c.s(1))); }
HLE(___exp10) { c.retd(std::pow(10.0, c.d(0))); }
HLE(_pow) { c.retd(std::pow(c.d(0), c.d(1))); }
HLE(___sincosf_stret) {
    float x = c.s(0);
    c.set_s(0, std::sin(x));
    c.set_s(1, std::cos(x));
}
HLE(___sincos_stret) {
    double x = c.d(0);
    c.set_d(0, std::sin(x));
    c.set_d(1, std::cos(x));
}
HLE(_rand) { c.ret(u64(std::rand() & 0x7FFFFFFF)); }
HLE(_srand) { std::srand(unsigned(c.x(0))); }
HLE(_random) { c.ret(u64(std::rand() & 0x7FFFFFFF)); }
HLE(_srandom) { std::srand(unsigned(c.x(0))); }
HLE(_arc4random) { c.ret(u32(std::rand()) ^ (u32(std::rand()) << 16)); }
HLE(_arc4random_uniform) {
    u32 n = u32(c.x(0));
    c.ret(n ? (u32(std::rand()) ^ (u32(std::rand()) << 16)) % n : 0);
}
HLE(_abs) { c.ret(u64(s64(std::abs(s32(c.x(0)))))); }

// qsort / bsearch with the game's comparator
HLE(_qsort) {
    gaddr base = c.g(0);
    u64 n = c.x(1), sz = c.x(2), cmp = c.x(3);
    if (n < 2) return;
    std::vector<u8> tmp(size_t(n * sz));
    std::memcpy(tmp.data(), mem::g2h(base), tmp.size());
    std::vector<u64> idx(static_cast<size_t>(n));
    for (u64 i = 0; i < n; ++i) idx[i] = i;
    // compare elements in a scratch copy so the guest sees stable addresses
    gaddr scratch = mem::heap_alloc(u32(n * sz));
    std::memcpy(mem::g2h(scratch), tmp.data(), tmp.size());
    Cpu64& cc = c;
    std::stable_sort(idx.begin(), idx.end(), [&](u64 a, u64 b) {
        return s32(cc.call(cmp, {scratch + a * sz, scratch + b * sz})) < 0;
    });
    for (u64 i = 0; i < n; ++i) std::memcpy(mem::g2h(gaddr(base + i * sz)), tmp.data() + idx[i] * sz, size_t(sz));
    mem::heap_free(scratch);
}
HLE(_bsearch) {
    u64 key = c.x(0), base = c.x(1), n = c.x(2), sz = c.x(3), cmp = c.x(4);
    u64 lo = 0, hi = n;
    Cpu64& cc = c;
    while (lo < hi) {
        u64 mid = (lo + hi) / 2;
        s32 r = s32(cc.call(cmp, {key, base + mid * sz}));
        if (r == 0) return c.ret(base + mid * sz);
        if (r < 0) hi = mid;
        else lo = mid + 1;
    }
    c.ret(0);
}

// ---- time ---------------------------------------------------------------------------------------------------
namespace {
u64 now_ns() {
    using namespace std::chrono;
    return u64(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}
}  // namespace
HLE(_mach_absolute_time) { c.ret(now_ns()); }
HLE(_mach_continuous_time) { c.ret(now_ns()); }
HLE(_mach_timebase_info) {
    mem::write<u32>(c.g(0), 1);
    mem::write<u32>(c.g(0) + 4, 1);
    c.ret(0);
}
HLE(_mach_host_self) { c.ret(0x103); }
HLE(_mach_task_self) { c.ret(0x203); }
HLE(_host_page_size) {
    mem::write<u64>(c.g(1), 16384);
    c.ret(0);
}
HLE(_host_statistics) {
    // vm statistics: free pages generous, so the game sees memory to spare
    gaddr info = c.g(2);
    u32 cnt = c.g(3) ? mem::read<u32>(c.g(3)) : 0;
    for (u32 i = 0; i < cnt; ++i) mem::write<u32>(info + i * 4, 0);
    if (cnt) mem::write<u32>(info, (2u << 30) / 16384);  // free_count
    c.ret(0);
}
HLE(_gettimeofday) {
    timeval tv;
    ::gettimeofday(&tv, nullptr);
    if (c.g(0)) {
        mem::write<s64>(c.g(0), tv.tv_sec);
        mem::write<s32>(c.g(0) + 8, s32(tv.tv_usec));
    }
    c.ret(0);
}
HLE(_time) {
    s64 t = s64(std::time(nullptr));
    if (c.g(0)) mem::write<s64>(c.g(0), t);
    c.ret(u64(t));
}
// struct tm is the same on Darwin as on glibc for the fields the game uses (9 ints, gmtoff, zone)
HLE(_mktime) {
    std::tm t{};
    std::memcpy(&t, mem::g2h(c.g(0)), 36);
    const std::time_t r = std::mktime(&t);
    if (r != std::time_t(-1)) std::memcpy(mem::g2h(c.g(0)), &t, 36);  // the fields normalised, wday and yday set
    c.ret(u64(s64(r)));
}
HLE(_localtime) {
    static gaddr out = mem::data_alloc(64, 8);
    std::time_t t = std::time_t(mem::read<s64>(c.g(0)));
    std::tm* r = std::localtime(&t);
    std::memcpy(mem::g2h(out), r, 36);
    c.ret(out);
}
HLE(_localtime_r) {
    std::time_t t = std::time_t(mem::read<s64>(c.g(0)));
    std::tm r{};
    localtime_r(&t, &r);
    std::memcpy(mem::g2h(c.g(1)), &r, 36);
    c.ret(c.g(1));
}
HLE(_usleep) {
    std::this_thread::sleep_for(std::chrono::microseconds(u32(c.x(0))));
    c.ret(0);
}
HLE(_nanosleep) {
    gaddr ts = c.g(0);
    std::this_thread::sleep_for(std::chrono::seconds(mem::read<s64>(ts)) + std::chrono::nanoseconds(mem::read<s64>(ts + 8)));
    c.ret(0);
}
HLE(_sleep) {
    std::this_thread::sleep_for(std::chrono::seconds(u32(c.x(0))));
    c.ret(0);
}
HLE(_getpid) { c.ret(4242); }
HLE(_kill) { c.ret(0); }
HLE(_uname) {
    gaddr u = c.g(0);
    const char* f[5] = {"Darwin", "iPhone", "23.5.0", "Darwin Kernel Version 23.5.0", "iPhone15,2"};
    for (int i = 0; i < 5; ++i) {
        std::memset(mem::g2h(u + i * 256), 0, 256);
        std::strcpy(mem::ptr<char>(u + i * 256), f[i]);
    }
    c.ret(0);
}
HLE(_sysctlbyname) {
    std::string n = c.str(0);
    gaddr out = c.g(1), lenp = c.g(2);
    if (n == "hw.machine" || n == "hw.model") {
        const char* v = "iPhone15,2";
        const u64 need = std::strlen(v) + 1;
        if (out) {  // Darwin: ENOMEM when the buffer is too small, nothing written past it
            if (!lenp || mem::read<u64>(lenp) < need) {
                cpu64::set_guest_errno(12);  // ENOMEM
                return c.ret(u64(-1));
            }
            std::memcpy(mem::ptr<char>(out), v, need);
        }
        if (lenp) mem::write<u64>(lenp, need);
        return c.ret(0);
    }
    c.ret(u64(-1));
}
HLE(_dlsym) { c.ret(0); }
HLE(_dlopen) { c.ret(0); }
HLE(_abort) {
    LOGE("libc: the game called abort()");
    c.dump("abort");
    std::abort();
}
HLE(___stack_chk_fail) {
    LOGE("libc: stack protector tripped");
    c.dump("__stack_chk_fail");
    std::abort();
}
HLE_DATA("___stack_chk_guard", stack_guard) {
    gaddr g = mem::data_alloc(8, 8);
    mem::write<u64>(g, 0x00C0FFEE5A5A1234ull);
    return g;
}
HLE(___chkstk_darwin) {}
HLE(___cxa_atexit) { c.ret(0); }
HLE(_atexit) { c.ret(0); }
HLE(___darwin_check_fd_set_overflow) { c.ret(1); }
HLE(___availability_version_check) { c.ret(1); }
HLE(_os_release) {}
HLE(_os_retain) {}
HLE(_voucher_adopt) { c.ret(0); }
HLE(_os_log_create) { c.ret(0); }
HLE(___error) { c.ret(c.errno_addr); }
HLE(_issetugid) { c.ret(0); }

// setjmp / longjmp: the callee-saved registers, sp and the return address in the game's jmp_buf
HLE(_setjmp) {
    gaddr b = c.g(0);
    for (int i = 19; i <= 30; ++i) mem::write<u64>(b + (i - 19) * 8, c.x(i));
    mem::write<u64>(b + 96, c.sp());
    for (int i = 8; i <= 15; ++i) {
        u64 lo, hi;
        c.get_v(i, lo, hi);
        mem::write<u64>(b + 104 + (i - 8) * 8, lo);
    }
    c.ret(0);
}
HLE_ALIAS(__setjmp, _setjmp);
HLE_ALIAS(_sigsetjmp, _setjmp);
HLE(_longjmp) {
    gaddr b = c.g(0);
    u64 v = c.x(1) ? c.x(1) : 1;
    for (int i = 19; i <= 30; ++i) c.set_x(i, mem::read<u64>(b + (i - 19) * 8));
    c.set_x(31, mem::read<u64>(b + 96));
    for (int i = 8; i <= 15; ++i) c.set_v(i, mem::read<u64>(b + 104 + (i - 8) * 8), 0);
    c.ret(v);
    c.jump(c.x(30));
}
HLE_ALIAS(__longjmp, _longjmp);
HLE_ALIAS(_siglongjmp, _longjmp);

// ---- atomics and locks -------------------------------------------------------------------------------------
HLE(_OSAtomicAdd32) {
    auto* p = mem::ptr<s32>(c.g(1));
    c.ret(u64(s64(__atomic_add_fetch(p, s32(c.x(0)), __ATOMIC_SEQ_CST))));
}
HLE_ALIAS(_OSAtomicAdd32Barrier, _OSAtomicAdd32);
HLE(_OSAtomicCompareAndSwap32) {
    auto* p = mem::ptr<s32>(c.g(2));
    s32 expected = s32(c.x(0));
    c.ret(__atomic_compare_exchange_n(p, &expected, s32(c.x(1)), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}
HLE_ALIAS(_OSAtomicCompareAndSwap32Barrier, _OSAtomicCompareAndSwap32);
HLE_ALIAS(_OSAtomicCompareAndSwapIntBarrier, _OSAtomicCompareAndSwap32);
HLE(_os_unfair_lock_lock) {
    auto* p = mem::ptr<u32>(c.g(0));
    for (int spin = 0;; ++spin) {
        u32 z = 0;
        if (__atomic_compare_exchange_n(p, &z, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        if (spin > 64) std::this_thread::yield();
    }
}
HLE(_os_unfair_lock_trylock) {
    u32 z = 0;
    c.ret(__atomic_compare_exchange_n(mem::ptr<u32>(c.g(0)), &z, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED));
}
HLE(_os_unfair_lock_unlock) { __atomic_store_n(mem::ptr<u32>(c.g(0)), 0, __ATOMIC_RELEASE); }

// ---- pthreads ----------------------------------------------------------------------------------------------
namespace {

// Host objects behind the game's pthread structures, keyed by the structure's guest address. A
// structure made with the static initialiser is met for the first time at its first use.
// The mutex types as the game sets them: PTHREAD_MUTEX_NORMAL (Darwin's default), ERRORCHECK and
// RECURSIVE. A normal mutex locked again by its owner is let through as a recursive one (logged once),
// as this layer always did, rather than hang the thread; an error-checking one returns EDEADLK.
struct HostMutex {
    enum { kNormal = 0, kErrorCheck = 1, kRecursive = 2 };
    std::mutex lk;
    std::condition_variable cv;
    std::thread::id owner;
    u32 count = 0;
    int type = kNormal;

    int lock() {
        std::unique_lock g(lk);
        const auto me = std::this_thread::get_id();
        if (count && owner == me) {
            if (type == kErrorCheck) return 11;  // EDEADLK
            if (type == kNormal) {  // would hang on Darwin: let through as before, logged once
                static std::atomic<bool> warned{false};
                if (!warned.exchange(true)) LOGW("thread: a normal mutex relocked by its owner (let through)");
            }
            ++count;
            return 0;
        }
        cv.wait(g, [this] { return count == 0; });
        owner = me;
        count = 1;
        return 0;
    }
    int trylock() {
        std::lock_guard g(lk);
        const auto me = std::this_thread::get_id();
        if (count) {
            if (owner == me && type == kRecursive) {
                ++count;
                return 0;
            }
            return 16;  // EBUSY
        }
        owner = me;
        count = 1;
        return 0;
    }
    int unlock() {
        {
            std::lock_guard g(lk);
            if (!count) return 1;  // EPERM
            if (owner != std::this_thread::get_id()) {
                if (type != kNormal) return 1;  // EPERM: not the owner
                count = 1;                      // Darwin lets another thread unlock a normal mutex
            }
            if (--count) return 0;
            owner = std::thread::id();
        }
        cv.notify_one();
        return 0;
    }
    // for a condition wait: the whole hold given up and taken back (a recursive mutex's count too)
    u32 release_all() {
        u32 n;
        {
            std::lock_guard g(lk);
            n = count;
            count = 0;
            owner = std::thread::id();
        }
        cv.notify_one();
        return n;
    }
    void reacquire(u32 n) {
        std::unique_lock g(lk);
        cv.wait(g, [this] { return count == 0; });
        owner = std::this_thread::get_id();
        count = n ? n : 1;
    }
};
// What std::condition_variable_any waits with: the mutex released whole and taken back whole.
struct CondHold {
    HostMutex& m;
    u32 n = 0;
    void unlock() { n = m.release_all(); }
    void lock() { m.reacquire(n); }
};
struct HostCond {
    std::condition_variable_any cv;
};
std::shared_mutex g_sync_lock;
std::unordered_map<gaddr, HostMutex*> g_mutexes;
std::unordered_map<gaddr, HostCond*> g_conds;
std::unordered_map<gaddr, int> g_mutexattr_type;
std::unordered_map<gaddr, u64> g_attr_stack;
std::unordered_map<gaddr, bool> g_attr_detached;

constexpr u32 kMutexSigRecursive = 0x32AAABA2;   // PTHREAD_RECURSIVE_MUTEX_INITIALIZER's signature
constexpr u32 kMutexSigErrorCheck = 0x32AAABA1;  // PTHREAD_ERRORCHECK_MUTEX_INITIALIZER's

HostMutex* mutex_at(gaddr a) {
    {
        std::shared_lock lk(g_sync_lock);
        auto it = g_mutexes.find(a);
        if (it != g_mutexes.end()) return it->second;
    }
    std::unique_lock lk(g_sync_lock);
    auto& m = g_mutexes[a];
    if (!m) {
        m = new HostMutex();
        const u32 sig = mem::read<u32>(a);
        m->type = sig == kMutexSigRecursive ? HostMutex::kRecursive
                  : sig == kMutexSigErrorCheck ? HostMutex::kErrorCheck
                                               : HostMutex::kNormal;
    }
    return m;
}
HostCond* cond_at(gaddr a) {
    {
        std::shared_lock lk(g_sync_lock);
        auto it = g_conds.find(a);
        if (it != g_conds.end()) return it->second;
    }
    std::unique_lock lk(g_sync_lock);
    auto& cv = g_conds[a];
    if (!cv) cv = new HostCond();
    return cv;
}

// TSD keys: per-thread values, host side
std::atomic<u32> g_next_key{1};
thread_local std::unordered_map<u64, u64> t_tsd;
std::atomic<u64> g_next_thread_id{2};

// The threads pthread_create made, until joined (or, detached, until they end): pthread_join waits
// on the record and takes the thread's return value from it.
struct ThreadRec {
    std::mutex m;
    std::condition_variable cv;
    bool done = false, detached = false;
    u64 value = 0;
};
std::mutex g_threads_lock;
std::unordered_map<u64, std::shared_ptr<ThreadRec>> g_threads;

struct Semaphore {
    std::mutex m;
    std::condition_variable cv;
    s64 count = 0;
};
std::mutex g_sem_lock;
std::map<std::string, gaddr> g_named_sems;
std::unordered_map<gaddr, Semaphore*> g_sems;

Semaphore* sem_at(gaddr a) {
    std::lock_guard lk(g_sem_lock);
    auto& s = g_sems[a];
    if (!s) s = new Semaphore();
    return s;
}

}  // namespace

HLE(_pthread_mutexattr_init) {
    std::unique_lock lk(g_sync_lock);
    g_mutexattr_type[c.g(0)] = 0;
    c.ret(0);
}
HLE(_pthread_mutexattr_settype) {
    std::unique_lock lk(g_sync_lock);
    int type = int(c.x(1));
    if (type < 0 || type > 2) return c.ret(22);  // EINVAL
    g_mutexattr_type[c.g(0)] = type;
    c.ret(0);
}
HLE(_pthread_mutexattr_destroy) { c.ret(0); }
HLE(_pthread_mutex_init) {
    gaddr a = c.g(0);
    std::unique_lock lk(g_sync_lock);
    auto& m = g_mutexes[a];
    if (!m) m = new HostMutex();
    gaddr at = c.g(1);
    int type = HostMutex::kNormal;
    if (at) {
        auto it = g_mutexattr_type.find(at);
        if (it != g_mutexattr_type.end() && it->second >= 0 && it->second <= 2) type = it->second;
    }
    m->type = type;
    c.ret(0);
}
HLE(_pthread_mutex_destroy) { c.ret(0); }
HLE(_pthread_mutex_lock) { c.ret(mutex_at(c.g(0))->lock()); }
HLE(_pthread_mutex_trylock) { c.ret(mutex_at(c.g(0))->trylock()); }
HLE(_pthread_mutex_unlock) { c.ret(mutex_at(c.g(0))->unlock()); }
HLE(_pthread_cond_init) {
    cond_at(c.g(0));
    c.ret(0);
}
HLE(_pthread_cond_destroy) { c.ret(0); }
HLE(_pthread_cond_wait) {
    HostCond* cv = cond_at(c.g(0));
    HostMutex* m = mutex_at(c.g(1));
    CondHold hold{*m};
    cv->cv.wait(hold);
    c.ret(0);
}
HLE(_pthread_cond_timedwait) {
    HostCond* cv = cond_at(c.g(0));
    HostMutex* m = mutex_at(c.g(1));
    gaddr ts = c.g(2);
    // system_clock's period differs between libc++ builds (the console's is microseconds)
    auto until = std::chrono::system_clock::time_point(std::chrono::duration_cast<std::chrono::system_clock::duration>(
        std::chrono::seconds(mem::read<s64>(ts)) + std::chrono::nanoseconds(mem::read<s64>(ts + 8))));
    CondHold hold{*m};
    bool ok = cv->cv.wait_until(hold, until) == std::cv_status::no_timeout;
    c.ret(ok ? 0 : 60);  // ETIMEDOUT
}
HLE(_pthread_cond_signal) {
    cond_at(c.g(0))->cv.notify_one();
    c.ret(0);
}
HLE(_pthread_cond_broadcast) {
    cond_at(c.g(0))->cv.notify_all();
    c.ret(0);
}
HLE(_pthread_attr_init) {
    std::unique_lock lk(g_sync_lock);
    g_attr_stack[c.g(0)] = 512 * 1024;
    g_attr_detached.erase(c.g(0));  // joinable, whatever an earlier attr at this address said
    c.ret(0);
}
HLE(_pthread_attr_destroy) { c.ret(0); }
HLE(_pthread_attr_setdetachstate) {
    std::unique_lock lk(g_sync_lock);
    g_attr_detached[c.g(0)] = c.x(1) == 2;  // PTHREAD_CREATE_DETACHED
    c.ret(0);
}
HLE(_pthread_attr_setstacksize) {
    std::unique_lock lk(g_sync_lock);
    g_attr_stack[c.g(0)] = c.x(1);
    c.ret(0);
}
HLE(_pthread_attr_setschedparam) { c.ret(0); }
HLE(_pthread_attr_getschedparam) { c.ret(0); }
HLE(_pthread_create) {
    gaddr out = c.g(0), attr = c.g(1);
    u64 fn = c.x(2), arg = c.x(3);
    u64 stack = 512 * 1024;
    bool detached = false;
    if (attr) {
        std::shared_lock lk(g_sync_lock);
        auto it = g_attr_stack.find(attr);
        if (it != g_attr_stack.end()) stack = it->second;
        auto d = g_attr_detached.find(attr);
        if (d != g_attr_detached.end()) detached = d->second;
    }
    u64 id = g_next_thread_id.fetch_add(1);
    auto rec = std::make_shared<ThreadRec>();
    rec->detached = detached;
    {
        std::lock_guard lk(g_threads_lock);
        g_threads[id] = rec;
    }
    if (out) mem::write<u64>(out, id);
    std::thread([fn, arg, stack, id, rec] {
        threads::started();
        Cpu64& t = Cpu64::current();
        t.thread_id = id;
        t.name = "t" + std::to_string(id);
        LOGI("thread: %s started at 0x%llx", t.name.c_str(), (unsigned long long)fn);
        u64 v = t.run_thread(fn, arg, u32(std::max<u64>(stack, 256 * 1024)));
        LOGI("thread: %s ended", t.name.c_str());
        {
            std::lock_guard tl(g_threads_lock);
            std::lock_guard rl(rec->m);
            rec->value = v;
            rec->done = true;
            if (rec->detached) g_threads.erase(id);
        }
        rec->cv.notify_all();
        cpu64::release_thread();  // the thread's guest CPU: nothing of the thread runs on it any more
    }).detach();
    c.ret(0);
}
HLE(_pthread_detach) {
    std::lock_guard tl(g_threads_lock);
    auto it = g_threads.find(c.x(0));
    if (it == g_threads.end()) return c.ret(3);  // ESRCH
    std::lock_guard rl(it->second->m);
    if (it->second->done) g_threads.erase(it);
    else it->second->detached = true;
    c.ret(0);
}
HLE(_pthread_join) {
    u64 id = c.x(0);
    gaddr value_ptr = c.g(1);
    if (id == c.thread_id) return c.ret(11);  // EDEADLK
    std::shared_ptr<ThreadRec> rec;
    {
        std::lock_guard tl(g_threads_lock);
        auto it = g_threads.find(id);
        if (it == g_threads.end()) return c.ret(3);  // ESRCH
        rec = it->second;
        std::lock_guard rl(rec->m);
        if (rec->detached) return c.ret(22);  // EINVAL
        rec->detached = true;                  // a second join of it fails, as on Darwin
    }
    u64 v;
    {
        std::unique_lock rl(rec->m);
        rec->cv.wait(rl, [&] { return rec->done; });
        v = rec->value;
    }
    {
        std::lock_guard tl(g_threads_lock);
        g_threads.erase(id);
    }
    if (value_ptr) mem::write<u64>(value_ptr, v);
    c.ret(0);
}
HLE(_pthread_self) {
    if (!c.thread_id) c.thread_id = g_next_thread_id.fetch_add(1);  // a thread the title made (main is 1)
    c.ret(c.thread_id);
}
HLE(_pthread_mach_thread_np) { c.ret(c.x(0) ? c.x(0) : 1); }  // the port of the pthread_t given: its id
HLE(_pthread_setname_np) {
    if (c.str(0)) c.name = c.str(0);
    c.ret(0);
}
HLE(_pthread_key_create) {
    mem::write<u64>(c.g(0), g_next_key.fetch_add(1));
    c.ret(0);
}
HLE(_pthread_getspecific) {
    auto it = t_tsd.find(c.x(0));
    c.ret(it != t_tsd.end() ? it->second : 0);
}
HLE(_pthread_setspecific) {
    t_tsd[c.x(0)] = c.x(1);
    c.ret(0);
}
// pthread_once and dispatch_once: the first caller runs the initialiser; the others wait until it
// has finished (not merely started). Each once is its own: one initialiser waiting on another
// thread's does not hold up the rest. A call from the initialiser itself (on its own once) returns
// at once rather than hanging the thread.
namespace {
std::mutex g_once_lock;
std::condition_variable g_once_cv;
std::unordered_map<gaddr, std::thread::id> g_once_runner;  // the onces being run, and by whom
using OnceDone = bool (*)(gaddr);
using OnceMark = void (*)(gaddr);
// true: the caller runs the initialiser and then calls once_end
bool once_begin(gaddr key, OnceDone done) {
    if (done(key)) return false;
    std::unique_lock lk(g_once_lock);
    for (;;) {
        if (done(key)) return false;
        auto it = g_once_runner.find(key);
        if (it == g_once_runner.end()) break;
        if (it->second == std::this_thread::get_id()) return false;
        g_once_cv.wait(lk);
    }
    g_once_runner[key] = std::this_thread::get_id();
    return true;
}
void once_end(gaddr key, OnceMark mark) {
    {
        std::lock_guard lk(g_once_lock);
        mark(key);
        g_once_runner.erase(key);
    }
    g_once_cv.notify_all();
}
// pthread_once_t: {sig, state}; the state word at +8 is 1 once run
bool pthread_once_done(gaddr o) { return __atomic_load_n(mem::ptr<u32>(o + 8), __ATOMIC_ACQUIRE) == 1; }
void pthread_once_mark(gaddr o) { __atomic_store_n(mem::ptr<u32>(o + 8), 1u, __ATOMIC_RELEASE); }
// dispatch_once_t: a long, ~0 once run (what the inline check in the game's code tests)
bool dispatch_once_done(gaddr p) { return __atomic_load_n(mem::ptr<s64>(p), __ATOMIC_ACQUIRE) == -1; }
void dispatch_once_mark(gaddr p) { __atomic_store_n(mem::ptr<s64>(p), s64(-1), __ATOMIC_RELEASE); }
}  // namespace

HLE(_pthread_once) {
    gaddr once = c.g(0);
    if (once_begin(once, pthread_once_done)) {
        c.call(c.x(1), {});
        once_end(once, pthread_once_mark);
    }
    c.ret(0);
}
HLE(_sched_yield) {
    std::this_thread::yield();
    c.ret(0);
}

// named semaphores: sem_open(name, oflag, ...mode, value) -> a handle
HLE(_sem_open) {
    std::string n = c.str(0);
    u64 oflag = c.x(1);
    u64 value = 0;
    if (oflag & 0x200) {  // O_CREAT: mode and value follow, variadic (on the stack)
        VaCursor va(c.sp());
        va.u64v();
        value = va.u64v();
    }
    gaddr h;
    bool made = false;
    {
        std::lock_guard lk(g_sem_lock);
        auto it = g_named_sems.find(n);
        if (it != g_named_sems.end()) {
            if ((oflag & 0xA00) == 0xA00) {  // O_CREAT | O_EXCL on one that exists
                cpu64::set_guest_errno(17);  // EEXIST
                return c.ret(u64(-1));       // SEM_FAILED
            }
            h = it->second;
        } else {
            // (without O_CREAT Darwin fails with ENOENT; made here as before, at count 0)
            h = mem::data_alloc(16, 8);
            g_named_sems[n] = h;
            made = true;
        }
    }
    Semaphore* s = sem_at(h);
    if (made) {  // the value only sets a new semaphore: opening one again keeps its count
        std::lock_guard lk(s->m);
        s->count = s64(u32(value));
    }
    c.ret(h);
}
HLE(_sem_close) { c.ret(0); }
HLE(_sem_unlink) {
    // the name goes; semaphores already open stay usable, and the next O_CREAT makes a new one
    std::lock_guard lk(g_sem_lock);
    if (!g_named_sems.erase(c.str(0) ? c.str(0) : "")) {
        cpu64::set_guest_errno(2);  // ENOENT
        return c.ret(u64(-1));
    }
    c.ret(0);
}
HLE(_sem_post) {
    Semaphore* s = sem_at(c.g(0));
    {
        std::lock_guard lk(s->m);
        ++s->count;
    }
    s->cv.notify_one();
    c.ret(0);
}
HLE(_sem_wait) {
    Semaphore* s = sem_at(c.g(0));
    std::unique_lock lk(s->m);
    s->cv.wait(lk, [s] { return s->count > 0; });
    --s->count;
    c.ret(0);
}
HLE(_sem_trywait) {
    Semaphore* s = sem_at(c.g(0));
    std::lock_guard lk(s->m);
    if (s->count <= 0) {
        cpu64::set_guest_errno(35);
        return c.ret(u64(-1));
    }
    --s->count;
    c.ret(0);
}

// ---- dispatch ---------------------------------------------------------------------------------------------
namespace {
gaddr g_main_queue_obj = 0;

// A serial queue (dispatch_queue_create without an attribute): its blocks run one at a time, in
// the order they came, on one worker thread that lives while the queue has work. dispatch_sync on
// it waits its turn and runs the block on the calling thread.
struct SyncTurn {
    std::mutex m;
    std::condition_variable cv;
    bool go = false, finished = false;
};
struct QueueItem {
    gaddr block = 0;
    std::shared_ptr<SyncTurn> sync;  // set for dispatch_sync: the caller runs the block itself
};
struct SerialQueue {
    std::mutex m;
    std::deque<QueueItem> items;
    bool busy = false;  // a worker, or a dispatch_sync caller, holds the queue
};
std::mutex g_serial_lock;
std::unordered_map<gaddr, SerialQueue*> g_serial;

SerialQueue* serial_at(gaddr q) {
    std::lock_guard lk(g_serial_lock);
    auto it = g_serial.find(q);
    return it != g_serial.end() ? it->second : nullptr;
}

void serial_worker(SerialQueue* sq) {
    std::thread([sq] {
        threads::started();
        Cpu64::current().name = "dispatch";
        for (;;) {
            QueueItem it;
            {
                std::lock_guard lk(sq->m);
                if (sq->items.empty()) {
                    sq->busy = false;
                    break;
                }
                it = std::move(sq->items.front());
                sq->items.pop_front();
            }
            if (it.sync) {
                // the caller's turn: it runs the block; the queue waits for it
                std::unique_lock lk(it.sync->m);
                it.sync->go = true;
                it.sync->cv.notify_all();
                it.sync->cv.wait(lk, [&] { return it.sync->finished; });
            } else {
                objc::call_block(it.block);
            }
        }
        cpu64::release_thread();
    }).detach();
}
}
HLE_DATA("__dispatch_main_q", main_q) {
    g_main_queue_obj = objc::alloc_named("OS_dispatch_queue_main");
    return g_main_queue_obj;
}
HLE(_dispatch_get_main_queue) { c.ret(data_for("__dispatch_main_q")); }
HLE(_dispatch_get_global_queue) {
    // one object for every priority: what the game gets back can be compared
    static const gaddr q = objc::alloc_named("OS_dispatch_queue_global");
    c.ret(q);
}
HLE(_dispatch_queue_create) {
    // no attribute (DISPATCH_QUEUE_SERIAL) makes a serial queue; an attribute
    // (DISPATCH_QUEUE_CONCURRENT) a concurrent one, run like the global queue
    if (c.x(1)) return c.ret(objc::alloc_named("OS_dispatch_queue_concurrent"));
    gaddr q = objc::alloc_named("OS_dispatch_queue_serial");
    std::lock_guard lk(g_serial_lock);
    g_serial[q] = new SerialQueue();
    c.ret(q);
}
HLE(_dispatch_once_f) {
    gaddr pred = c.g(0);
    if (!once_begin(pred, dispatch_once_done)) return;
    c.call(c.x(2), {c.x(1)});
    once_end(pred, dispatch_once_mark);
}
HLE(_dispatch_once) {
    gaddr pred = c.g(0);
    if (!once_begin(pred, dispatch_once_done)) return;
    objc::call_block(c.g(1));
    once_end(pred, dispatch_once_mark);
}
HLE(_dispatch_async) {
    gaddr q = c.g(0), blk = objc::block_copy(c, c.g(1));
    if (q == g_main_queue_obj || !q) {
        foundation::post_main([blk] { objc::call_block(blk); });
        return;
    }
    if (SerialQueue* sq = serial_at(q)) {
        bool start;
        {
            std::lock_guard lk(sq->m);
            sq->items.push_back({blk, nullptr});
            start = !sq->busy;
            sq->busy = true;
        }
        if (start) serial_worker(sq);
        return;
    }
    std::thread([blk] {
        threads::started();
        Cpu64::current().name = "dispatch";
        objc::call_block(blk);
        cpu64::release_thread();
    }).detach();
}
HLE(_dispatch_after) {
    // dispatch_after(when, queue, block): run on the main loop once `when` has passed
    u64 when = c.x(0);
    gaddr blk = objc::block_copy(c, c.g(2));
    struct Later {
        static void again(u64 when, gaddr blk) {
            foundation::post_main([when, blk] {
                if (now_ns() >= when) objc::call_block(blk);
                else again(when, blk);
            });
        }
    };
    Later::again(when, blk);
}
HLE(_dispatch_time) {
    u64 base = c.x(0) == 0 ? now_ns() : c.x(0);
    c.ret(base + u64(s64(c.x(1))));
}
HLE(_dispatch_sync) {
    gaddr blk = c.g(1);
    SerialQueue* sq = serial_at(c.g(0));
    if (!sq) {
        objc::call_block(blk);
        return;
    }
    std::shared_ptr<SyncTurn> turn;
    {
        std::lock_guard lk(sq->m);
        if (!sq->busy) {
            sq->busy = true;  // an idle queue: run it here, holding the queue
        } else {
            turn = std::make_shared<SyncTurn>();
            sq->items.push_back({0, turn});
        }
    }
    if (turn) {
        std::unique_lock lk(turn->m);
        turn->cv.wait(lk, [&] { return turn->go; });
    }
    objc::call_block(blk);
    if (turn) {
        {
            std::lock_guard lk(turn->m);
            turn->finished = true;
        }
        turn->cv.notify_all();
        return;
    }
    // what came in meanwhile goes to a worker
    bool start;
    {
        std::lock_guard lk(sq->m);
        start = !sq->items.empty();
        if (!start) sq->busy = false;
    }
    if (start) serial_worker(sq);
}

// ---- files (stdio) -----------------------------------------------------------------------------------------
namespace {
// A guest FILE is a small block holding the index of the host FILE.
constexpr u32 kFileMagic = 0x46494C45;
std::mutex g_file_lock;
std::vector<std::FILE*> g_files{nullptr};

// The title's own files (add_own_file), and the open ones: an index in g_files whose FILE is null
struct OwnFile { const u8* data; size_t size; };
std::map<std::string, OwnFile> g_own;  // bundle-relative path -> bytes

// A file the game opens for reading: the title's own bytes in memory, or a file read with pread
// through a buffer of the title's own. The game reads its archives a few dozen bytes at a time
// (two million freads, as many ftells, in its first load): through the console's stdio each costs
// about 0.45 us; here ftell and fseek are a field and most freads a memcpy.
// Refills start at 4 KiB after a jump and double up to 256 KiB while the reads run on: over the first
// load on the PC this read 95 MB from disk in about 7,000 preads (a fixed 256 KiB buffer read 1 GB, a
// fixed 4 KiB one took 16,000 preads).
constexpr size_t kReadBuffer = 256 * 1024, kReadFirst = 4 * 1024;
struct MemFile {
    const u8* data = nullptr;  // the title's own file (fd < 0)
    size_t size = 0, pos = 0;
    bool eof = false, error = false;
    int fd = -1;
    std::vector<u8> buf;  // [buf_off, buf_off + buf_len) of the file
    size_t buf_off = 0, buf_len = 0;
    size_t refill = 0;  // the next refill's size: grows while the reads run on, drops after a jump
    std::mutex m;  // one call at a time, as stdio locks a FILE
};
std::map<u32, std::unique_ptr<MemFile>> g_mem;

// Reads up to n bytes at the file's position (call with m.m held)
size_t mf_read(MemFile& m, u8* dst, size_t n) {
    if (m.fd < 0) {
        const size_t k = m.pos < m.size ? std::min(n, m.size - m.pos) : 0;
        std::memcpy(dst, m.data + m.pos, k);
        m.pos += k;
        if (k < n) m.eof = true;
        return k;
    }
    size_t done = 0;
    while (done < n) {
        if (m.pos >= m.buf_off && m.pos < m.buf_off + m.buf_len) {
            const size_t k = std::min(n - done, m.buf_off + m.buf_len - m.pos);
            std::memcpy(dst + done, m.buf.data() + (m.pos - m.buf_off), k);
            m.pos += k;
            done += k;
            continue;
        }
        const bool direct = n - done >= kReadBuffer;  // a large read goes straight to the game's memory
        if (!direct && m.buf.empty()) m.buf.resize(kReadBuffer);
        // the game jumps about its archives reading a few dozen bytes at each place: a refill after a
        // jump is small, and doubles (to the whole buffer) while the reads carry on from the last one
        if (!direct) m.refill = m.buf_len && m.pos == m.buf_off + m.buf_len ? std::min(kReadBuffer, std::max(kReadFirst, m.refill * 2)) : kReadFirst;
        ssize_t r;
        do r = ::pread(m.fd, direct ? dst + done : m.buf.data(), direct ? n - done : m.refill, off_t(m.pos));
        while (r < 0 && errno == EINTR);
        if (r <= 0) {
            if (r < 0) m.error = true;
            break;
        }
        if (direct) {
            m.pos += size_t(r);
            done += size_t(r);
        } else {
            m.buf_off = m.pos;
            m.buf_len = size_t(r);
        }
    }
    if (done < n && !m.error) m.eof = true;
    return done;
}

gaddr wrap(std::FILE* f, std::unique_ptr<MemFile> m = nullptr) {
    std::lock_guard lk(g_file_lock);
    gaddr g = mem::heap_calloc(1, 152);  // sizeof(FILE) on Darwin
    mem::write<u32>(g, kFileMagic);
    mem::write<u32>(g + 4, u32(g_files.size()));
    if (m) g_mem[u32(g_files.size())] = std::move(m);
    g_files.push_back(f);
    return g;
}
std::FILE* host_file(gaddr g) {
    if (!g || mem::read<u32>(g) != kFileMagic) return nullptr;
    std::lock_guard lk(g_file_lock);
    u32 i = mem::read<u32>(g + 4);
    return i < g_files.size() ? g_files[i] : nullptr;
}
// The guest FILE's memory file or host FILE, under one lock (fread, ftell and fseek run millions of
// times in a load)
struct Open { MemFile* mem = nullptr; std::FILE* f = nullptr; };
Open open_file(gaddr g) {
    if (!g || mem::read<u32>(g) != kFileMagic) return {};
    const u32 i = mem::read<u32>(g + 4);
    std::lock_guard lk(g_file_lock);
    if (!g_mem.empty()) {
        auto it = g_mem.find(i);
        if (it != g_mem.end()) return {it->second.get(), nullptr};
    }
    return {nullptr, i < g_files.size() ? g_files[i] : nullptr};
}
gaddr g_stdout = 0, g_stderr = 0;
}  // namespace

HLE_DATA("___stderrp", stderrp) {
    if (!g_stderr) g_stderr = wrap(stderr);
    gaddr s = mem::data_alloc(8, 8);
    mem::write<u64>(s, g_stderr);
    return s;
}
HLE_DATA("___stdoutp", stdoutp) {
    if (!g_stdout) g_stdout = wrap(stdout);
    gaddr s = mem::data_alloc(8, 8);
    mem::write<u64>(s, g_stdout);
    return s;
}

void add_own_file(const std::string& rel, const void* data, size_t size) {
    std::lock_guard lk(g_file_lock);
    g_own[rel] = {static_cast<const u8*>(data), size};
}

HLE(_fopen) {
    std::string p = host_path(c.str(0));
    std::string mode = c.str(1);
    if (mode.find_first_of("wa+") == std::string::npos) {
        const std::string bundle = host_bundle_dir() + "/";
        if (p.compare(0, bundle.size(), bundle) == 0) {
            OwnFile own{};
            {
                std::lock_guard lk(g_file_lock);
                auto it = g_own.find(p.substr(bundle.size()));
                if (it != g_own.end()) own = it->second;
            }
            if (own.data) {
                LOGT("libc: fopen(%s, %s) -> the title's own (%zu bytes)", c.str(0), mode.c_str(), own.size);
                auto m = std::make_unique<MemFile>();
                m->data = own.data;
                m->size = own.size;
                return c.ret(wrap(nullptr, std::move(m)));
            }
        }
        // a regular file opened for reading: the title's own reader (MemFile)
        const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            LOGT("libc: fopen(%s, %s) -> fail", c.str(0), mode.c_str());
            set_errno_from_host();
            return c.ret(0);
        }
        struct stat st {};
        if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
            LOGT("libc: fopen(%s, %s) -> ok (%lld bytes)", c.str(0), mode.c_str(), (long long)st.st_size);
            auto m = std::make_unique<MemFile>();
            m->fd = fd;
            m->size = size_t(st.st_size);
            return c.ret(wrap(nullptr, std::move(m)));
        }
        ::close(fd);  // not a regular file: the host's stdio
    }
    std::FILE* f = std::fopen(p.c_str(), mode.c_str());
    if (!f && mode.find_first_of("wa") != std::string::npos) {
        // the game's save folders: made on first write
        std::string dir = p.substr(0, p.rfind('/'));
        std::string cmd;
        for (size_t i = 1; i <= dir.size(); ++i)
            if (i == dir.size() || dir[i] == '/') ::mkdir(dir.substr(0, i).c_str(), 0755);
        f = std::fopen(p.c_str(), mode.c_str());
    }
    LOGT("libc: fopen(%s, %s) -> %s", c.str(0), mode.c_str(), f ? "ok" : "fail");
    if (!f) {
        set_errno_from_host();
        return c.ret(0);
    }
    c.ret(wrap(f));
}
HLE(_fclose) {
    std::FILE* f = host_file(c.g(0));
    if (f && f != stderr && f != stdout) std::fclose(f);
    std::lock_guard lk(g_file_lock);
    if (c.g(0) && mem::read<u32>(c.g(0)) == kFileMagic) {
        const u32 i = mem::read<u32>(c.g(0) + 4);
        if (i < g_files.size()) g_files[i] = nullptr;
        auto it = g_mem.find(i);
        if (it != g_mem.end()) {
            if (it->second->fd >= 0) ::close(it->second->fd);
            g_mem.erase(it);
        }
    }
    c.ret(0);
}
HLE(_fread) {
    const Open o = open_file(c.g(3));
    if (MemFile* m = o.mem) {
        const size_t sz = size_t(c.x(1)), n = size_t(c.x(2));
        if (!sz || !n) return c.ret(0);
        std::lock_guard fl(m->m);
        if (m->fd < 0) return c.ret(mf_read(*m, mem::ptr<u8>(c.g(0)), sz * n) / sz);
        stream_stats::Timer timer(stream_stats::reads(), 0);
        const size_t got = mf_read(*m, mem::ptr<u8>(c.g(0)), sz * n);
        timer.set_bytes(got);
        return c.ret(got / sz);
    }
    std::FILE* f = o.f;
    stream_stats::Timer timer(stream_stats::reads(), 0);
    const size_t n = f ? std::fread(mem::g2h(c.g(0)), size_t(c.x(1)), size_t(c.x(2)), f) : 0;
    timer.set_bytes(n * size_t(c.x(1)));
    c.ret(n);
}
HLE(_fwrite) {
    std::FILE* f = host_file(c.g(3));
    c.ret(f ? std::fwrite(mem::g2h(c.g(0)), size_t(c.x(1)), size_t(c.x(2)), f) : 0);
}
HLE(_fseek) {
    const Open o = open_file(c.g(0));
    if (MemFile* m = o.mem) {
        std::lock_guard fl(m->m);
        s64 base = c.x(2) == 1 ? s64(m->pos) : c.x(2) == 2 ? s64(m->size) : 0;
        s64 to = base + s64(c.x(1));
        if (to < 0) return c.ret(u64(-1));
        m->pos = std::min(size_t(to), m->size);
        m->eof = false;
        return c.ret(0);
    }
    std::FILE* f = o.f;
    c.ret(f ? u64(s64(fseeko(f, off_t(s64(c.x(1))), int(c.x(2))))) : u64(-1));
}
HLE_ALIAS(_fseeko, _fseek);
HLE(_ftell) {
    const Open o = open_file(c.g(0));
    if (MemFile* m = o.mem) {
        std::lock_guard fl(m->m);
        return c.ret(m->pos);
    }
    std::FILE* f = o.f;
    c.ret(f ? u64(s64(ftello(f))) : u64(-1));
}
HLE_ALIAS(_ftello, _ftell);
HLE(_rewind) {
    const Open o = open_file(c.g(0));
    if (MemFile* m = o.mem) {
        std::lock_guard fl(m->m);
        m->pos = 0;
        m->eof = m->error = false;
        return;
    }
    if (o.f) std::rewind(o.f);
}
HLE(_fflush) {
    if (std::FILE* f = host_file(c.g(0))) std::fflush(f);
    c.ret(0);
}
HLE(_feof) {
    const Open o = open_file(c.g(0));
    if (MemFile* m = o.mem) {
        std::lock_guard fl(m->m);
        return c.ret(m->eof ? 1 : 0);
    }
    std::FILE* f = o.f;
    c.ret(f ? std::feof(f) != 0 : 1);
}
HLE(_ferror) {
    const Open o = open_file(c.g(0));
    if (MemFile* m = o.mem) {
        std::lock_guard fl(m->m);
        return c.ret(m->error ? 1 : 0);
    }
    std::FILE* f = o.f;
    c.ret(f ? std::ferror(f) != 0 : 1);
}
HLE(_fgetc) {
    const Open o = open_file(c.g(0));
    if (MemFile* m = o.mem) {
        std::lock_guard fl(m->m);
        u8 b;
        return c.ret(mf_read(*m, &b, 1) ? u64(b) : u64(s64(EOF)));
    }
    std::FILE* f = o.f;
    c.ret(u64(s64(f ? std::fgetc(f) : EOF)));
}
HLE(_fgets) {
    const Open o = open_file(c.g(2));
    if (MemFile* m = o.mem) {
        // up to n - 1 bytes, through the first newline, then a terminator; null at the end of the file
        const s64 n = s64(s32(c.x(1)));
        if (n <= 0) return c.ret(0);
        std::lock_guard fl(m->m);
        u8* out = mem::ptr<u8>(c.g(0));
        s64 k = 0;
        u8 b;
        while (k < n - 1 && mf_read(*m, &b, 1)) {
            out[k++] = b;
            if (b == '\n') break;
        }
        if (k == 0 && n > 1) return c.ret(0);
        out[k] = 0;
        return c.ret(c.g(0));
    }
    std::FILE* f = o.f;
    char* r = f ? std::fgets(mem::ptr<char>(c.g(0)), int(c.x(1)), f) : nullptr;
    c.ret(r ? c.g(0) : 0);
}
HLE(_fputc) {
    std::FILE* f = host_file(c.g(1));
    c.ret(u64(s64(f ? std::fputc(int(c.x(0)), f) : EOF)));
}
HLE(_fputs) {
    std::FILE* f = host_file(c.g(1));
    if (f == stderr || f == stdout) {
        LOGI("game: %s", c.str(0));
        return c.ret(0);
    }
    c.ret(u64(s64(f ? std::fputs(c.str(0), f) : EOF)));
}
HLE(_puts) {
    LOGI("game: %s", c.str(0));
    c.ret(0);
}
HLE(_printf) {
    VaCursor va(c.sp());
    std::string s = format(c.str(0), va);
    LOGI("game: %s", s.c_str());
    c.ret(s.size());
}
HLE(_fprintf) {
    VaCursor va(c.sp());
    std::string s = format(c.str(1), va);
    std::FILE* f = host_file(c.g(0));
    if (!f || f == stderr || f == stdout) LOGI("game: %s", s.c_str());
    else std::fwrite(s.data(), 1, s.size(), f);
    c.ret(s.size());
}
HLE(_vfprintf) {
    VaCursor va(c.x(2));
    std::string s = format(c.str(1), va);
    std::FILE* f = host_file(c.g(0));
    if (!f || f == stderr || f == stdout) LOGI("game: %s", s.c_str());
    else std::fwrite(s.data(), 1, s.size(), f);
    c.ret(s.size());
}
HLE(_vprintf) {
    VaCursor va(c.x(1));
    std::string s = format(c.str(0), va);
    LOGI("game: %s", s.c_str());
    c.ret(s.size());
}
namespace {
u64 put_bounded(gaddr dst, u64 size, const std::string& s) {
    if (dst && size) {
        size_t n = std::min<size_t>(s.size(), size_t(size - 1));
        std::memcpy(mem::g2h(dst), s.data(), n);
        mem::write<u8>(gaddr(dst + n), 0);
    }
    return s.size();
}
}  // namespace
HLE(_sprintf) {
    VaCursor va(c.sp());
    c.ret(put_bounded(c.g(0), ~u64(0) >> 1, format(c.str(1), va)));
}
HLE(_snprintf) {
    VaCursor va(c.sp());
    c.ret(put_bounded(c.g(0), c.x(1), format(c.str(2), va)));
}
HLE(_vsprintf) {
    VaCursor va(c.x(2));
    c.ret(put_bounded(c.g(0), ~u64(0) >> 1, format(c.str(1), va)));
}
HLE(_vsnprintf) {
    VaCursor va(c.x(3));
    c.ret(put_bounded(c.g(0), c.x(1), format(c.str(2), va)));
}
// __sprintf_chk(str, flag, len, fmt, ...)
HLE(___sprintf_chk) {
    VaCursor va(c.sp());
    c.ret(put_bounded(c.g(0), c.x(2), format(c.str(3), va)));
}
HLE(___snprintf_chk) {
    VaCursor va(c.sp());
    c.ret(put_bounded(c.g(0), c.x(1), format(c.str(4), va)));
}
HLE(___vsnprintf_chk) {
    VaCursor va(c.x(5));
    c.ret(put_bounded(c.g(0), c.x(1), format(c.str(4), va)));
}
HLE(___vsprintf_chk) {
    VaCursor va(c.x(4));
    c.ret(put_bounded(c.g(0), c.x(2), format(c.str(3), va)));
}
HLE(_sscanf) {
    VaCursor va(c.sp());
    c.ret(u64(s64(scan(c.str(0), c.str(1), va))));
}
HLE(_vsscanf) {
    VaCursor va(c.x(2));
    c.ret(u64(s64(scan(c.str(0), c.str(1), va))));
}
HLE(_remove) {
    int r = std::remove(host_path(c.str(0)).c_str());
    if (r) set_errno_from_host();
    c.ret(u64(s64(r)));
}
HLE(_unlink) {
    int r = ::unlink(host_path(c.str(0)).c_str());
    if (r) set_errno_from_host();
    c.ret(u64(s64(r)));
}
HLE(_rename) {
    int r = std::rename(host_path(c.str(0)).c_str(), host_path(c.str(1)).c_str());
    if (r) set_errno_from_host();
    c.ret(u64(s64(r)));
}
HLE(_mkdir) {
    int r = ::mkdir(host_path(c.str(0)).c_str(), 0755);
    if (r) set_errno_from_host();
    c.ret(u64(s64(r)));
}
HLE(_access) {
    int r = ::access(host_path(c.str(0)).c_str(), int(c.x(1)));
    if (r) set_errno_from_host();
    c.ret(u64(s64(r)));
}
// Darwin's struct stat (arm64): st_size at 96, st_mode (u16) at 4
HLE(_stat) {
    struct stat st;
    int r = ::stat(host_path(c.str(0)).c_str(), &st);
    if (r) {
        set_errno_from_host();
        return c.ret(u64(-1));
    }
    gaddr o = c.g(1);
    std::memset(mem::g2h(o), 0, 144);
    mem::write<u16>(o + 4, u16(st.st_mode));
    mem::write<u16>(o + 6, 1);
    mem::write<s64>(o + 96, s64(st.st_size));
    mem::write<s64>(o + 48, s64(st.st_mtime));
    c.ret(0);
}
HLE(_fcntl) { c.ret(0); }

// File descriptors: the host's own, for the files the game opens (its data archives are read
// with open/lseek/read). Darwin's open flags differ from the host's.
namespace {
std::mutex g_fd_lock;
std::set<int> g_fds;
}  // namespace
HLE(_open) {  // (path, flags, mode on the stack: variadic)
    u32 df = u32(c.x(1));
    int flags = (df & 3) == 1 ? O_WRONLY : (df & 3) == 2 ? O_RDWR : O_RDONLY;
    if (df & 0x8) flags |= O_APPEND;
    if (df & 0x200) flags |= O_CREAT;
    if (df & 0x400) flags |= O_TRUNC;
    if (df & 0x800) flags |= O_EXCL;
    unsigned mode = (df & 0x200) ? unsigned(mem::read<u64>(to_g(c.sp()))) & 0777 : 0;
    int fd = ::open(host_path(c.str(0)).c_str(), flags | O_CLOEXEC, mode);
    if (fd < 0) {
        set_errno_from_host();
        return c.ret(u64(-1));
    }
    std::lock_guard lk(g_fd_lock);
    g_fds.insert(fd);
    c.ret(u64(s64(fd)));
}
HLE(_read) {
    stream_stats::Timer timer(stream_stats::reads(), 0);
    ssize_t r = ::read(int(s32(u32(c.x(0)))), mem::g2h(c.g(1)), size_t(c.x(2)));
    timer.set_bytes(r > 0 ? u64(r) : 0);
    if (r < 0) set_errno_from_host();
    c.ret(u64(s64(r)));
}
HLE(_write) {
    int fd = int(s32(u32(c.x(0))));
    if (fd == 1 || fd == 2) {
        std::string s(static_cast<const char*>(mem::g2h(c.g(1))), size_t(c.x(2)));
        while (!s.empty() && s.back() == '\n') s.pop_back();
        LOGI("game: %s", s.c_str());
        return c.ret(c.x(2));
    }
    ssize_t r = ::write(fd, mem::g2h(c.g(1)), size_t(c.x(2)));
    if (r < 0) set_errno_from_host();
    c.ret(u64(s64(r)));
}
HLE(_lseek) {
    off_t r = ::lseek(int(s32(u32(c.x(0)))), off_t(s64(c.x(1))), int(c.x(2)));
    if (r < 0) set_errno_from_host();
    c.ret(u64(s64(r)));
}
HLE(_close) {
    int fd = int(s32(u32(c.x(0))));
    std::lock_guard lk(g_fd_lock);
    if (g_fds.erase(fd)) ::close(fd);
    c.ret(0);
}

// ---- networking: the title is offline -----------------------------------------------------------------------
HLE(_socket) {
    cpu64::set_guest_errno(50);  // ENETDOWN
    c.ret(u64(-1));
}
#define NET_FAIL(n) HLE(_##n) { cpu64::set_guest_errno(50); c.ret(u64(-1)); }
NET_FAIL(connect) NET_FAIL(bind) NET_FAIL(listen) NET_FAIL(accept) NET_FAIL(send) NET_FAIL(recv)
NET_FAIL(setsockopt) NET_FAIL(shutdown)
HLE(_select) { c.ret(0); }
HLE(_getaddrinfo) { c.ret(8); }  // EAI_NONAME
HLE(_freeaddrinfo) {}

// ---- C++ ABI pieces that come from libSystem ------------------------------------------------------------------
HLE(__Unwind_Resume) {
    LOGE("libc: a C++ exception was thrown and is being unwound: the iOS build does not carry exceptions");
    c.dump("_Unwind_Resume");
    std::abort();
}

}  // namespace lcs::ios::hle
