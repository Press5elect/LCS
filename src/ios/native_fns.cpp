// PS5_GTALCS - a few of the game's own library functions run as native code (see native_fns.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
//
// inflate_fast below follows zlib's inffast.c (Copyright (C) 1995-2017 Mark Adler; zlib licence,
// see NOTICE), for the zlib 1.2.8 built into the game: its inflate_state layout and mode numbers.
// paeth_multibyte follows libpng 1.6's png_read_filter_row_paeth_multibyte_pixel (libpng licence).
#include "ios/native_fns.h"

#include "core/log.h"
#include "core/memory.h"
#include "ios/cpu64.h"
#include "ios/macho.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace lcs::ios::native {
namespace {

// ---- zlib 1.2.8 inflate_fast ------------------------------------------------------------------------------
// z_stream (LP64): next_in 0x00, avail_in 0x08, next_out 0x18, avail_out 0x20, state 0x38.
// inflate_state (1.2.8, LP64; checked against the game's code): mode 0x00, wsize 0x34, whave 0x38,
// wnext 0x3c, window 0x40, hold 0x48, bits 0x50, lencode 0x60, distcode 0x68, lenbits 0x70,
// distbits 0x74, sane 0x1be0 (the state is 0x1be8 bytes). Pointers in them are guest addresses.
constexpr u32 kModeType = 11;  // TYPE in 1.2.8's inflate_mode
struct Code { u8 op, bits; u16 val; };

// Returns false, having changed nothing but bytes of the output past next_out, where zlib would report
// an error (a damaged stream): the game's own code then runs and reports it.
bool inflate_fast(gaddr strm, u32 start) {
    const gaddr st = mem::read<u64>(strm + 0x38);
    const u8* in = mem::ptr<u8>(mem::read<u64>(strm + 0x00));
    const u8* last = in + (mem::read<u32>(strm + 0x08) - 5);
    u8* out = mem::ptr<u8>(mem::read<u64>(strm + 0x18));
    const u32 avail_out = mem::read<u32>(strm + 0x20);
    u8* const beg = out - (start - avail_out);
    u8* const end = out + (avail_out - 257);
    const u32 wsize = mem::read<u32>(st + 0x34), whave = mem::read<u32>(st + 0x38), wnext = mem::read<u32>(st + 0x3c);
    const u8* const window = mem::ptr<u8>(mem::read<u64>(st + 0x40));
    u64 hold = mem::read<u64>(st + 0x48);
    u32 bits = mem::read<u32>(st + 0x50);
    const Code* const lcode = mem::ptr<Code>(mem::read<u64>(st + 0x60));
    const Code* const dcode = mem::ptr<Code>(mem::read<u64>(st + 0x68));
    const u32 lmask = (1u << mem::read<u32>(st + 0x70)) - 1;
    const u32 dmask = (1u << mem::read<u32>(st + 0x74)) - 1;
    bool end_of_block = false;
    const Code* here;
    u32 op, len, dist;
    const u8* from;
    do {
        if (bits < 15) {
            hold += u64(*in++) << bits;
            bits += 8;
            hold += u64(*in++) << bits;
            bits += 8;
        }
        here = lcode + (hold & lmask);
    dolen:
        op = here->bits;
        hold >>= op;
        bits -= op;
        op = here->op;
        if (op == 0) {
            *out++ = u8(here->val);
        } else if (op & 16) {
            len = here->val;
            op &= 15;
            if (op) {
                if (bits < op) {
                    hold += u64(*in++) << bits;
                    bits += 8;
                }
                len += u32(hold) & ((1u << op) - 1);
                hold >>= op;
                bits -= op;
            }
            if (bits < 15) {
                hold += u64(*in++) << bits;
                bits += 8;
                hold += u64(*in++) << bits;
                bits += 8;
            }
            here = dcode + (hold & dmask);
        dodist:
            op = here->bits;
            hold >>= op;
            bits -= op;
            op = here->op;
            if (op & 16) {
                dist = here->val;
                op &= 15;
                if (bits < op) {
                    hold += u64(*in++) << bits;
                    bits += 8;
                    if (bits < op) {
                        hold += u64(*in++) << bits;
                        bits += 8;
                    }
                }
                dist += u32(hold) & ((1u << op) - 1);
                hold >>= op;
                bits -= op;
                op = u32(out - beg);
                if (dist > op) {
                    op = dist - op;
                    // "invalid distance too far back" (or, with sane cleared, 1.2.8 reads outside its
                    // window): the game's code handles it
                    if (op > whave) return false;
                    from = window;
                    if (wnext == 0) {
                        from += wsize - op;
                        if (op < len) {
                            len -= op;
                            do *out++ = *from++;
                            while (--op);
                            from = out - dist;
                        }
                    } else if (wnext < op) {
                        from += wsize + wnext - op;
                        op -= wnext;
                        if (op < len) {
                            len -= op;
                            do *out++ = *from++;
                            while (--op);
                            from = window;
                            if (wnext < len) {
                                op = wnext;
                                len -= op;
                                do *out++ = *from++;
                                while (--op);
                                from = out - dist;
                            }
                        }
                    } else {
                        from += wnext - op;
                        if (op < len) {
                            len -= op;
                            do *out++ = *from++;
                            while (--op);
                            from = out - dist;
                        }
                    }
                    while (len > 2) {
                        *out++ = *from++;
                        *out++ = *from++;
                        *out++ = *from++;
                        len -= 3;
                    }
                    if (len) {
                        *out++ = *from++;
                        if (len > 1) *out++ = *from++;
                    }
                } else {
                    from = out - dist;
                    do {
                        *out++ = *from++;
                        *out++ = *from++;
                        *out++ = *from++;
                        len -= 3;
                    } while (len > 2);
                    if (len) {
                        *out++ = *from++;
                        if (len > 1) *out++ = *from++;
                    }
                }
            } else if ((op & 64) == 0) {
                here = dcode + here->val + (hold & ((1u << op) - 1));
                goto dodist;
            } else {
                return false;  // "invalid distance code"
            }
        } else if ((op & 64) == 0) {
            here = lcode + here->val + (hold & ((1u << op) - 1));
            goto dolen;
        } else if (op & 32) {
            end_of_block = true;
            break;
        } else {
            return false;  // "invalid literal/length code"
        }
    } while (in < last && out < end);
    len = bits >> 3;
    in -= len;
    bits -= len << 3;
    hold &= (1u << bits) - 1;
    if (end_of_block) mem::write<u32>(st + 0x00, kModeType);
    mem::write<u64>(strm + 0x00, mem::h2g(in));
    mem::write<u64>(strm + 0x18, mem::h2g(out));
    mem::write<u32>(strm + 0x08, u32(in < last ? 5 + (last - in) : 5 - (in - last)));
    mem::write<u32>(strm + 0x20, u32(out < end ? 257 + (end - out) : 257 - (out - end)));
    mem::write<u64>(st + 0x48, hold);
    mem::write<u32>(st + 0x50, bits);
    return true;
}

// ---- libpng 1.6 png_read_filter_row_paeth_multibyte_pixel -------------------------------------------------
// png_row_info: rowbytes at 0x08, pixel_depth at 0x13.
void paeth_multibyte(gaddr row_info, gaddr row_g, gaddr prev_g) {
    const size_t bpp = (mem::read<u8>(row_info + 0x13) + 7) >> 3;
    const size_t rowbytes = mem::read<u64>(row_info + 0x08);
    u8* row = mem::ptr<u8>(row_g);
    const u8* prev = mem::ptr<u8>(prev_g);
    u8* rp_end = row + bpp;
    while (row < rp_end) {
        *row = u8(*row + *prev++);
        ++row;
    }
    rp_end = rp_end + (rowbytes - bpp);
    while (row < rp_end) {
        const int c = *(prev - bpp), a = *(row - bpp), b = *prev++;
        int p = b - c, pc = a - c;
        int pa = p < 0 ? -p : p, pb = pc < 0 ? -pc : pc;
        pc = (p + pc) < 0 ? -(p + pc) : p + pc;
        int pred = a, best = pa;
        if (pb < best) {
            best = pb;
            pred = b;
        }
        if (pc < best) pred = c;
        *row = u8(*row + pred);
        ++row;
    }
}

// ---- installing ---------------------------------------------------------------------------------------------
struct Fn {
    const char* name;
    u64 vm, end;  // the function's code in the game's file (vmaddr), and the hash of those bytes
    u64 hash;
    HleFn native;
    HleFn verify;  // runs both versions and compares (the verify mode)
    gaddr original = 0;  // with verify: the game's version, reached through a trampoline
};

constexpr u32 kSvc = 0xD4000001, kRet = 0xD65F03C0;
bool g_verify = false;
u64 g_mismatches = 0, g_checked = 0, g_fallbacks = 0;

void native_inflate_fast(Cpu64& c);
void verify_inflate_fast(Cpu64& c);
void native_paeth(Cpu64& c);
void verify_paeth(Cpu64& c);

Fn g_fns[] = {
    {"zlib inflate_fast", 0x100065748, 0x10006631c, 0xa88d49b968c58bae, native_inflate_fast, verify_inflate_fast},
    {"libpng paeth filter", 0x100043c10, 0x100043fc8, 0x063a38ba9182608d, native_paeth, verify_paeth},
};

// The game's version of a function, run as guest code: its first two instructions (position-free in
// both functions), then a jump back into the function (x16 is free at a call, by the ABI)
gaddr make_original(gaddr entry, u32 w0, u32 w1) {
    const gaddr t = mem::heap_calloc(1, 32);
    mem::write<u32>(t + 0, w0);
    mem::write<u32>(t + 4, w1);
    mem::write<u32>(t + 8, 0x58000050);   // ldr x16, #8
    mem::write<u32>(t + 12, 0xD61F0200);  // br x16
    mem::write<u64>(t + 16, u64(entry) + 8);
    return t;
}

void native_inflate_fast(Cpu64& c) {
    if (!inflate_fast(c.g(0), u32(c.x(1)))) {
        ++g_fallbacks;
        c.call(g_fns[0].original, {c.x(0), c.x(1)});
    }
}
void native_paeth(Cpu64& c) { paeth_multibyte(c.g(0), c.g(1), c.g(2)); }

// The verify mode: the native version, then the game's version from the same starting memory; every
// byte either may write is compared, and the game's results are the ones kept.
void report(const char* name, bool same) {
    ++g_checked;
    if (!same && ++g_mismatches <= 20) LOGE("native: %s differs from the game's code (call %llu)", name, (unsigned long long)g_checked);
    if ((g_checked & (g_checked - 1)) == 0)
        LOGI("native: %llu calls checked, %llu differ, %llu handed to the game's code", (unsigned long long)g_checked,
             (unsigned long long)g_mismatches, (unsigned long long)g_fallbacks);
}

void verify_inflate_fast(Cpu64& c) {
    const gaddr strm = c.g(0), st = mem::read<u64>(strm + 0x38);
    const u32 start = u32(c.x(1));
    const gaddr out = mem::read<u64>(strm + 0x18);
    const u32 avail_out = mem::read<u32>(strm + 0x20);
    std::vector<u8> s0(0x70), t0(0x1be8), o0(avail_out);
    std::memcpy(s0.data(), mem::g2h(strm), s0.size());
    std::memcpy(t0.data(), mem::g2h(st), t0.size());
    std::memcpy(o0.data(), mem::g2h(out), o0.size());
    const bool ok = inflate_fast(strm, start);
    std::vector<u8> s1(s0.size()), t1(t0.size()), o1(o0.size());
    std::memcpy(s1.data(), mem::g2h(strm), s1.size());
    std::memcpy(t1.data(), mem::g2h(st), t1.size());
    std::memcpy(o1.data(), mem::g2h(out), o1.size());
    std::memcpy(mem::g2h(strm), s0.data(), s0.size());
    std::memcpy(mem::g2h(st), t0.data(), t0.size());
    std::memcpy(mem::g2h(out), o0.data(), o0.size());
    c.call(g_fns[0].original, {strm, start});
    if (!ok) {
        ++g_fallbacks;
        return report("zlib inflate_fast", true);
    }
    // the output up to the new next_out (bytes past it are scratch to both)
    const size_t written = size_t(mem::read<u64>(strm + 0x18) - out);
    const bool same = std::memcmp(s1.data(), mem::g2h(strm), s1.size()) == 0 &&
                      std::memcmp(t1.data(), mem::g2h(st), t1.size()) == 0 &&
                      written <= o1.size() && std::memcmp(o1.data(), mem::g2h(out), written) == 0;
    report("zlib inflate_fast", same);
}

void verify_paeth(Cpu64& c) {
    const gaddr info = c.g(0), row = c.g(1), prev = c.g(2);
    const size_t n = mem::read<u64>(info + 0x08);
    std::vector<u8> r0(n), r1(n);
    std::memcpy(r0.data(), mem::g2h(row), n);
    paeth_multibyte(info, row, prev);
    std::memcpy(r1.data(), mem::g2h(row), n);
    std::memcpy(mem::g2h(row), r0.data(), n);
    c.call(g_fns[1].original, {info, row, prev});
    report("libpng paeth filter", std::memcmp(r1.data(), mem::g2h(row), n) == 0);
}

}  // namespace

void install(const macho::Image& game, bool verify) {
    g_verify = verify;
    std::string done;
    for (Fn& f : g_fns) {
        const gaddr lo = game.to_guest(f.vm), hi = game.to_guest(f.end);
        u64 h = 0xcbf29ce484222325ull;
        for (gaddr a = lo; a < hi; ++a) h = (h ^ mem::read<u8>(a)) * 0x100000001b3ull;
        if (h != f.hash) {
            LOGI("native: %s is not the expected code in this build of the game: left as it is", f.name);
            continue;
        }
        const u32 w0 = mem::read<u32>(lo), w1 = mem::read<u32>(lo + 4);
        f.original = make_original(lo, w0, w1);
        const gaddr thunk = hle::thunk_for_fn(f.name, verify ? f.verify : f.native);
        const u32 index = (thunk - layout::kThunkBase) / 8;
        mem::write<u32>(lo, kSvc | (index << 5));
        mem::write<u32>(lo + 4, kRet);
        done += std::string(done.empty() ? "" : ", ") + f.name;
    }
    if (!done.empty()) LOGI("native: %s run as native code%s", done.c_str(), verify ? " (checked against the game's code)" : "");
}

}  // namespace lcs::ios::native
