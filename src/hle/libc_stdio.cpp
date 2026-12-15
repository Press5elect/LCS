// PS5_GTALCS - bionic's stdio and file descriptors, guest printf/scanf, and the path mapping.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/stream_stats.h"
#include "hle/hle.h"

#include "core/elf.h"
#include "hle/fs.h"

#include <cerrno>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace lcs::hle {

// ---- errno ------------------------------------------------------------------------------------------
int guest_errno(int host) {
    switch (host) {  // Linux/ARM numbering; the common values are the same on FreeBSD
    case 0: return 0;
    case EPERM: return 1;
    case ENOENT: return 2;
    case EINTR: return 4;
    case EIO: return 5;
    case EBADF: return 9;
    case EAGAIN: return 11;
    case ENOMEM: return 12;
    case EACCES: return 13;
    case EFAULT: return 14;
    case EBUSY: return 16;
    case EEXIST: return 17;
    case ENOTDIR: return 20;
    case EISDIR: return 21;
    case EINVAL: return 22;
    case ENFILE: return 23;
    case EMFILE: return 24;
    case ENOSPC: return 28;
    case ESPIPE: return 29;
    case EROFS: return 30;
    case ERANGE: return 34;
    case ENAMETOOLONG: return 36;
    case ENOSYS: return 38;
    case ENOTEMPTY: return 39;
    case ETIMEDOUT: return 110;
    default: return 5;  // EIO
    }
}
void set_errno_from_host() { cpu::set_guest_errno(u32(guest_errno(errno))); }

// ---- guest printf ---------------------------------------------------------------------------------
std::string format(const char* fmt, ArgCursor& args) {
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
            if (width < 0) {  // a negative width from the arguments: left-justified
                if (flags.find('-') == std::string::npos) flags += '-';
                width = width == INT32_MIN ? -1 : -width;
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
                ++p;
            } else {
                while (*p >= '0' && *p <= '9') prec = prec * 10 + (*p++ - '0');
            }
        }
        int longs = 0;  // 'l' is 32-bit on ARM; 'll', 'q', 'j' are 64-bit
        int half = 0;   // 'h': short, 'hh': char
        bool ldouble = false;
        for (;; ++p) {
            if (*p == 'l') ++longs;
            else if (*p == 'h') ++half;
            else if (*p == 'q' || *p == 'j') longs = 2;
            else if (*p == 'L') ldouble = true;  // long double is a double on ARM
            else if (*p == 'z' || *p == 't') {}
            else break;
        }
        char conv = *p ? *p++ : 0;
        std::string base = "%" + flags;
        if (width >= 0) base += std::to_string(width);
        if (prec >= 0) base += "." + std::to_string(prec);
        (void)ldouble;
        switch (conv) {
        case 'd':
        case 'i': {
            long long v = longs >= 2 ? (long long)s64(args.u64v()) : (long long)s32(args.u32v());
            if (longs < 2 && half >= 2) v = s8(v);
            else if (longs < 2 && half == 1) v = s16(v);
            std::snprintf(spec, sizeof spec, "%sll%c", base.c_str(), conv);
            std::snprintf(buf, sizeof buf, spec, v);
            out += buf;
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            unsigned long long v = longs >= 2 ? args.u64v() : args.u32v();
            if (longs < 2 && half >= 2) v = u8(v);
            else if (longs < 2 && half == 1) v = u16(v);
            std::snprintf(spec, sizeof spec, "%sll%c", base.c_str(), conv);
            std::snprintf(buf, sizeof buf, spec, v);
            out += buf;
            break;
        }
        case 'c': {
            u32 v = args.u32v();
            if (longs) {  // %lc: a wide character, written as UTF-8
                // the "C" locale, as the game's wcrtomb (libc_string.cpp): one byte up to 0xFF
                if (v <= 0xFF) out += char(v);
            } else {
                std::snprintf(spec, sizeof spec, "%sc", base.c_str());
                std::snprintf(buf, sizeof buf, spec, int(v));
                out += buf;
            }
            break;
        }
        case 's':
        case 'S': {
            gaddr s = args.u32v();
            std::string val;
            if (!s) {
                val = "(null)";
            } else if (longs || conv == 'S') {
                for (gaddr w = s;; w += 4) {
                    u32 ch = mem::read<u32>(w);
                    if (!ch || (prec >= 0 && val.size() >= size_t(prec))) break;
                    if (ch <= 0xFF) val += char(ch);
                }
            } else {
                const char* hs = mem::str(s);
                val = prec >= 0 ? std::string(hs, strnlen(hs, size_t(prec))) : std::string(hs);
            }
            if (width > 0 && val.size() < size_t(width)) {
                std::string pad(size_t(width) - val.size(), ' ');
                val = flags.find('-') != std::string::npos ? val + pad : pad + val;
            }
            out += val;
            break;
        }
        case 'p': {
            std::snprintf(buf, sizeof buf, "0x%x", args.u32v());
            out += buf;
            break;
        }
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
            gaddr dst = args.u32v();
            if (dst) mem::write<u32>(dst, u32(out.size()));
            break;
        }
        default:
            out.append(start, size_t(p - start));  // unknown: print as written
            break;
        }
    }
    return out;
}

namespace {

// ---- FILE ---------------------------------------------------------------------------------------------
constexpr u32 kFileSize = 84;  // sizeof(FILE) in 32-bit bionic
gaddr g_sF = 0;
std::mutex g_files_lock;
std::unordered_map<gaddr, std::FILE*> g_files;

std::FILE* host_file(gaddr f) {
    if (g_sF && f >= g_sF && f < g_sF + 3 * kFileSize) {
        switch ((f - g_sF) / kFileSize) {
        case 0: return stdin;
        case 1: return stdout;
        default: return stderr;
        }
    }
    std::lock_guard lk(g_files_lock);
    auto it = g_files.find(f);
    return it == g_files.end() ? nullptr : it->second;
}

gaddr wrap_file(std::FILE* hf) {
    if (!hf) return 0;
    gaddr g = mem::heap_calloc(1, kFileSize);
    std::lock_guard lk(g_files_lock);
    g_files[g] = hf;
    return g;
}

int open_flags(u32 g) {  // Linux/ARM O_* -> host
    int f = 0;
    switch (g & 3) {
    case 0: f = O_RDONLY; break;
    case 1: f = O_WRONLY; break;
    default: f = O_RDWR; break;
    }
    if (g & 0100) f |= O_CREAT;
    if (g & 0200) f |= O_EXCL;
    if (g & 01000) f |= O_TRUNC;
    if (g & 02000) f |= O_APPEND;
    if (g & 04000) f |= O_NONBLOCK;
    return f;
}

void write_stat(gaddr st, const struct stat& hs) {
    // 32-bit bionic struct stat (the kernel's stat64 layout), 104 bytes.
    std::memset(mem::g2h(st), 0, 104);
    mem::write<u64>(st + 0, u64(hs.st_dev));
    mem::write<u32>(st + 12, u32(hs.st_ino));
    u32 mode = hs.st_mode & 0777;
    if (S_ISDIR(hs.st_mode)) mode |= 0040000;
    else if (S_ISREG(hs.st_mode)) mode |= 0100000;
    mem::write<u32>(st + 16, mode);
    mem::write<u32>(st + 20, u32(hs.st_nlink));
    mem::write<s64>(st + 48, s64(hs.st_size));
    mem::write<u32>(st + 56, 4096);
    mem::write<u64>(st + 64, u64(hs.st_blocks));
    mem::write<u32>(st + 72, u32(hs.st_atime));
    mem::write<u32>(st + 80, u32(hs.st_mtime));
    mem::write<u32>(st + 88, u32(hs.st_ctime));
    mem::write<u64>(st + 96, u64(hs.st_ino));
}

}  // namespace

void install_stdio_data() {
    g_sF = mem::data_alloc(3 * kFileSize);
    elf::provide_data("__sF", g_sF);
}

// ---- printf family ------------------------------------------------------------------------------
namespace {
u32 put_bounded(gaddr dst, u32 size, const std::string& s) {
    if (size) {
        u32 n = u32(s.size()) < size - 1 ? u32(s.size()) : size - 1;
        std::memcpy(mem::g2h(dst), s.data(), n);
        mem::write<u8>(dst + n, 0);
    }
    return u32(s.size());
}
}  // namespace

HLE(snprintf) {
    ArgCursor a(c, 3);
    c.ret(put_bounded(A(c, 0), A(c, 1), format(S(c, 2), a)));
}
HLE(vsnprintf) {
    ArgCursor a(A(c, 3));
    c.ret(put_bounded(A(c, 0), A(c, 1), format(S(c, 2), a)));
}
HLE(sprintf) {
    ArgCursor a(c, 2);
    std::string s = format(S(c, 1), a);
    std::memcpy(P<char>(c, 0), s.c_str(), s.size() + 1);
    c.ret(u32(s.size()));
}
HLE(vsprintf) {
    ArgCursor a(A(c, 2));
    std::string s = format(S(c, 1), a);
    std::memcpy(P<char>(c, 0), s.c_str(), s.size() + 1);
    c.ret(u32(s.size()));
}
HLE(printf) {
    ArgCursor a(c, 1);
    std::string s = format(S(c, 0), a);
    while (!s.empty() && s.back() == '\n') s.pop_back();
    LOGI("game: %s", s.c_str());
    c.ret(u32(s.size()));
}
HLE(puts) {
    LOGI("game: %s", S(c, 0));
    c.ret(1);
}
HLE(fprintf) {
    ArgCursor a(c, 2);
    std::string s = format(S(c, 1), a);
    std::FILE* f = host_file(A(c, 0));
    if (f == stdout || f == stderr) {
        std::string t = s;
        while (!t.empty() && t.back() == '\n') t.pop_back();
        LOGI("game: %s", t.c_str());
    } else if (f) {
        std::fwrite(s.data(), 1, s.size(), f);
    }
    c.ret(u32(s.size()));
}

// ---- scanf ----------------------------------------------------------------------------------------
// The format is split into pieces (literal text plus one conversion), each rewritten for the host
// ('l' on an int conversion is 32-bit on ARM) with its guest pointer translated. The host's sscanf
// then runs the pieces in batches, each ending in %n so the next batch starts where it stopped:
// a format of any length works (the game's time-cycle lines hold about fifty conversions).
namespace {
struct ScanPiece {
    std::string fmt;
    void* ptr = nullptr;  // nullptr: the piece assigns nothing (literal, %*x, %%)
    bool counts = false;  // counts toward sscanf's result
    bool count_n = false;  // a %n (an int): the host counts from its batch's start, not the input's
};

int guest_sscanf(const char* in, const char* fmt, ArgCursor& a) {
    std::vector<ScanPiece> pieces;
    ScanPiece cur;
    for (const char* p = fmt; *p;) {
        if (*p != '%') {
            cur.fmt += *p++;
            continue;
        }
        cur.fmt += *p++;
        if (*p == '%') {
            cur.fmt += *p++;
            continue;
        }
        bool suppress = false;
        if (*p == '*') {
            suppress = true;
            cur.fmt += *p++;
        }
        while (*p >= '0' && *p <= '9') cur.fmt += *p++;
        int longs = 0;
        std::string len;
        for (;; ++p) {
            if (*p == 'l') ++longs;
            else if (*p == 'h') len += 'h';
            else if (*p == 'L' || *p == 'q' || *p == 'j') longs = 2;
            else if (*p == 'z' || *p == 't') {}
            else break;
        }
        char conv = *p;
        if (!conv) break;
        if (conv == '[') {
            cur.fmt += len;
            while (*p && *p != ']') cur.fmt += *p++;
            if (*p) cur.fmt += *p++;
        } else {
            if (std::strchr("eEfgGaA", conv)) len = longs ? "l" : "";  // %lf is a double on both
            else if (std::strchr("cs", conv)) len = longs ? "l" : "";
            else if (longs >= 2) len = "ll";                           // 'l' alone is 32-bit on ARM
            if (conv == 'p') len = "";  // a guest pointer is 32-bit: read as %x (which takes "0x")
            cur.fmt += len;
            cur.fmt += conv == 'p' ? 'x' : conv;
            ++p;
        }
        if (!suppress) {
            cur.ptr = mem::g2h(a.u32v());
            cur.counts = conv != 'n';
            cur.count_n = conv == 'n' && len.empty();
        }
        pieces.push_back(std::move(cur));
        cur = ScanPiece{};
    }
    if (!cur.fmt.empty()) pieces.push_back(std::move(cur));

    constexpr size_t kBatch = 16;
    int total = 0;
    size_t off = 0, inlen = std::strlen(in);
    for (size_t i = 0; i < pieces.size();) {
        std::string f;
        void* ptrs[kBatch + 1] = {};
        size_t n = 0, expect = 0;
        size_t j = i;
        for (; j < pieces.size() && n < kBatch; ++j) {
            f += pieces[j].fmt;
            if (pieces[j].ptr) ptrs[n++] = pieces[j].ptr;
            if (pieces[j].counts) ++expect;
        }
        int consumed = -1;
        f += "%n";
        ptrs[n] = &consumed;
        const char* src = in + off;
        int r = std::sscanf(src, f.c_str(), ptrs[0], ptrs[1], ptrs[2], ptrs[3], ptrs[4], ptrs[5], ptrs[6], ptrs[7],
                            ptrs[8], ptrs[9], ptrs[10], ptrs[11], ptrs[12], ptrs[13], ptrs[14], ptrs[15], ptrs[16]);
        if (r == EOF) return total ? total : EOF;
        total += r;
        if (consumed < 0 || size_t(r) < expect) break;  // a matching failure inside this batch
        if (off)  // each %n of the batch was counted from the batch's start
            for (size_t k = i; k < j; ++k)
                if (pieces[k].count_n && pieces[k].ptr) {
                    s32 v;
                    std::memcpy(&v, pieces[k].ptr, 4);
                    v += s32(off);
                    std::memcpy(pieces[k].ptr, &v, 4);
                }
        off += size_t(consumed);
        if (off > inlen) break;
        i = j;
    }
    return total;
}
}  // namespace

HLE(sscanf) {
    ArgCursor a(c, 2);
    c.ret(u32(guest_sscanf(S(c, 0), S(c, 1), a)));
}

// ---- FILE functions --------------------------------------------------------------------------------
HLE(fopen) {
    std::string path = host_path(S(c, 0));
    std::FILE* f = std::fopen(path.c_str(), S(c, 1));
    if (!f) set_errno_from_host();
    LOGT("fs: fopen(%s, %s) -> %s", S(c, 0), S(c, 1), f ? "ok" : "failed");
    c.ret(wrap_file(f));
}
HLE(fdopen) { c.ret(wrap_file(::fdopen(int(A(c, 0)), S(c, 1)))); }
HLE(fclose) {
    gaddr g = A(c, 0);
    std::FILE* f = host_file(g);
    int r = EOF;
    if (f && f != stdin && f != stdout && f != stderr) {
        r = std::fclose(f);
        std::lock_guard lk(g_files_lock);
        g_files.erase(g);
        mem::heap_free(g);
    }
    c.ret(u32(r));
}
HLE(fread) {
    std::FILE* f = host_file(A(c, 3));
    stream_stats::Timer timer(stream_stats::reads(), 0);
    const u32 n = f ? u32(std::fread(P<u8>(c, 0), A(c, 1), A(c, 2), f)) : 0;
    timer.set_bytes(u64(n) * A(c, 1));
    c.ret(n);
}
HLE(fwrite) {
    std::FILE* f = host_file(A(c, 3));
    if (f == stdout || f == stderr) {
        std::string s(P<char>(c, 0), size_t(A(c, 1)) * A(c, 2));
        while (!s.empty() && s.back() == '\n') s.pop_back();
        if (!s.empty()) LOGI("game: %s", s.c_str());
        return c.ret(A(c, 2));
    }
    c.ret(f ? u32(std::fwrite(P<u8>(c, 0), A(c, 1), A(c, 2), f)) : 0);
}
HLE(fseek) {
    std::FILE* f = host_file(A(c, 0));
    c.ret(f ? u32(std::fseek(f, long(s32(A(c, 1))), int(A(c, 2)))) : u32(-1));
}
HLE(ftell) {
    std::FILE* f = host_file(A(c, 0));
    c.ret(f ? u32(std::ftell(f)) : u32(-1));
}
HLE(rewind) {
    if (std::FILE* f = host_file(A(c, 0))) std::rewind(f);
}
HLE(fflush) {
    gaddr g = A(c, 0);
    std::FILE* f = g ? host_file(g) : nullptr;
    c.ret(u32(f ? std::fflush(f) : 0));
}
HLE(setvbuf) { c.ret(0); }
HLE(fputc) {
    std::FILE* f = host_file(A(c, 1));
    c.ret(f ? u32(std::fputc(int(A(c, 0)), f)) : u32(EOF));
}
HLE_ALIAS(putc, fputc);
HLE(fputs) {
    std::FILE* f = host_file(A(c, 1));
    if (f == stdout || f == stderr) {
        LOGI("game: %s", S(c, 0));
        return c.ret(1);
    }
    c.ret(f ? u32(std::fputs(S(c, 0), f)) : u32(EOF));
}
HLE(getc) {
    std::FILE* f = host_file(A(c, 0));
    c.ret(f ? u32(std::getc(f)) : u32(EOF));
}
HLE(ungetc) {
    std::FILE* f = host_file(A(c, 1));
    c.ret(f ? u32(std::ungetc(int(A(c, 0)), f)) : u32(EOF));
}
HLE(getwc) {
    std::FILE* f = host_file(A(c, 0));
    int ch = f ? std::getc(f) : EOF;
    c.ret(ch == EOF ? 0xFFFFFFFF : u32(ch));
}
HLE(putwc) {
    std::FILE* f = host_file(A(c, 1));
    u32 ch = A(c, 0);
    c.ret(f && ch < 0x100 && std::fputc(int(ch), f) != EOF ? ch : 0xFFFFFFFF);
}
HLE(ungetwc) {
    std::FILE* f = host_file(A(c, 1));
    u32 ch = A(c, 0);
    c.ret(f && ch < 0x100 && std::ungetc(int(ch), f) != EOF ? ch : 0xFFFFFFFF);
}
HLE(remove) {
    int r = std::remove(host_path(S(c, 0)).c_str());
    if (r) set_errno_from_host();
    c.ret(u32(r));
}
HLE(rename) {
    int r = std::rename(host_path(S(c, 0)).c_str(), host_path(S(c, 1)).c_str());
    if (r) set_errno_from_host();
    c.ret(u32(r));
}

// ---- file descriptors -------------------------------------------------------------------------------
HLE(open) {
    std::string path = host_path(S(c, 0));
    int fd = ::open(path.c_str(), open_flags(A(c, 1)), mode_t(A(c, 2) & 0777));
    if (fd < 0) set_errno_from_host();
    LOGT("fs: open(%s) -> %d", S(c, 0), fd);
    c.ret(u32(fd));
}
HLE(close) { c.ret(u32(::close(int(A(c, 0))))); }
HLE(read) {
    stream_stats::Timer timer(stream_stats::reads(), 0);
    ssize_t n = ::read(int(A(c, 0)), P<u8>(c, 1), A(c, 2));
    timer.set_bytes(n > 0 ? u64(n) : 0);
    if (n < 0) set_errno_from_host();
    c.ret(u32(n));
}
HLE(write) {
    int fd = int(A(c, 0));
    if (fd == 1 || fd == 2) {
        std::string s(P<char>(c, 1), A(c, 2));
        while (!s.empty() && s.back() == '\n') s.pop_back();
        LOGI("game: %s", s.c_str());
        return c.ret(A(c, 2));
    }
    ssize_t n = ::write(fd, P<u8>(c, 1), A(c, 2));
    if (n < 0) set_errno_from_host();
    c.ret(u32(n));
}
HLE(writev) {
    int fd = int(A(c, 0));
    gaddr iov = A(c, 1);
    u32 cnt = A(c, 2), total = 0;
    for (u32 i = 0; i < cnt; ++i) {
        gaddr b = mem::read<u32>(iov + i * 8);
        u32 l = mem::read<u32>(iov + i * 8 + 4);
        if (fd == 1 || fd == 2) {
            std::string s(mem::str(b), l);
            while (!s.empty() && s.back() == '\n') s.pop_back();
            if (!s.empty()) LOGI("game: %s", s.c_str());
        } else if (::write(fd, mem::g2h(b), l) < 0) {
            set_errno_from_host();
            return c.ret(u32(-1));
        }
        total += l;
    }
    c.ret(total);
}
HLE(lseek) {
    off_t r = ::lseek(int(A(c, 0)), off_t(s32(A(c, 1))), int(A(c, 2)));
    if (r < 0) set_errno_from_host();
    c.ret(u32(r));
}
HLE(ftruncate) { c.ret(u32(::ftruncate(int(A(c, 0)), off_t(s32(A(c, 1)))))); }
HLE(fstat) {
    struct stat hs;
    int r = ::fstat(int(A(c, 0)), &hs);
    if (r == 0) write_stat(A(c, 1), hs);
    else set_errno_from_host();
    c.ret(u32(r));
}
HLE(fcntl) {
    // F_GETFL/F_SETFL for non-blocking sockets is all the game asks for; files need nothing.
    c.ret(0);
}
HLE(ioctl) {
    cpu::set_guest_errno(25);  // ENOTTY
    c.ret(u32(-1));
}
HLE(poll) { c.ret(0); }

}  // namespace lcs::hle
