// PS5_GTALCS - the runtime of the iOS game's statically recompiled code (tools/recomp64): the
// register file the generated C works on, guest memory, and the calls it makes into the title
// (code that was not recompiled runs on Dynarmic, imports run as HLE).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef union {
    uint8_t b[16];
    int8_t sb[16];
    uint16_t h[8];
    int16_t sh[8];
    uint32_t s[4];
    int32_t ss[4];
    uint64_t d[2];
    int64_t sd[2];
    float f[4];
    double fd[2];
} rc_v;

typedef struct { uint8_t n, z, c, vf; } rc_flags;  // NZCV, one per byte

// A guest thread's registers while it runs recompiled code (x[31] is sp; the zero register is
// never stored). A generated function copies them into locals at its start and back around each
// call out, so the compiler keeps them in host registers: guest memory is reached through byte
// pointers, which may alias anything whose address escapes.
typedef struct rc_ctx {
    uint64_t x[32];
    rc_v v[32];
    rc_flags fl;
    uint32_t fpcr, fpsr;
    uint64_t excl_addr, excl_val, excl_val2;  // the exclusive monitor of LDAXR / STLXR
    int excl_size;
    void* cpu;  // the thread's lcs::ios::Cpu64
} rc_ctx;

typedef void (*rc_fn)(rc_ctx*);

extern uint8_t* rc_base;  // host address of guest address 0 (the 4 GiB window)
#define RC_M(a) (rc_base + (uint32_t)(a))

static inline uint64_t rc_ld64(uint64_t a) { uint64_t v; memcpy(&v, RC_M(a), 8); return v; }
static inline uint32_t rc_ld32(uint64_t a) { uint32_t v; memcpy(&v, RC_M(a), 4); return v; }
static inline uint16_t rc_ld16(uint64_t a) { uint16_t v; memcpy(&v, RC_M(a), 2); return v; }
static inline uint8_t rc_ld8(uint64_t a) { return *RC_M(a); }
static inline void rc_st64(uint64_t a, uint64_t v) { memcpy(RC_M(a), &v, 8); }
static inline void rc_st32(uint64_t a, uint32_t v) { memcpy(RC_M(a), &v, 4); }
static inline void rc_st16(uint64_t a, uint16_t v) { memcpy(RC_M(a), &v, 2); }
static inline void rc_st8(uint64_t a, uint8_t v) { *RC_M(a) = v; }
static inline void rc_ldv(rc_v* r, uint64_t a, int n) { memcpy(r, RC_M(a), (size_t)n); }
static inline void rc_stv(const rc_v* r, uint64_t a, int n) { memcpy(RC_M(a), r, (size_t)n); }

// Calls out of recompiled code (ret: the guest return address, for code that reads x30).
void rc_call(rc_ctx* c, uint64_t target);       // a direct call to code that was not recompiled
void rc_call_ind(rc_ctx* c, uint64_t target);   // BLR / a tail call through a register
void rc_tail(rc_ctx* c, uint64_t target, uint64_t func_lo, uint64_t func_hi);  // BR leaving the function
void rc_bad_return(rc_ctx* c, uint64_t func, uint64_t to, uint64_t expected);
void rc_brk(rc_ctx* c, uint64_t pc, uint32_t imm);
void rc_off_end(rc_ctx* c, uint64_t func, uint64_t pc);

// --- integer helpers ---------------------------------------------------------------------
static inline uint64_t rc_ror64(uint64_t v, unsigned s) { s &= 63; return s ? (v >> s) | (v << (64 - s)) : v; }
static inline uint32_t rc_ror32(uint32_t v, unsigned s) { s &= 31; return s ? (v >> s) | (v << (32 - s)) : v; }

#define RC_ADDS64(res, a, b, cin, fl)                                                         \
    do {                                                                                    \
        uint64_t _a = (a), _b = (b), _ci = (cin);                                           \
        unsigned __int128 _u = (unsigned __int128)_a + _b + _ci;                            \
        uint64_t _r = (uint64_t)_u;                                                         \
        (fl)->n = (uint8_t)(_r >> 63); (fl)->z = _r == 0; (fl)->c = (uint8_t)(_u >> 64);       \
        (fl)->vf = (uint8_t)((~(_a ^ _b) & (_a ^ _r)) >> 63);                                \
        res = _r;                                                                           \
    } while (0)
#define RC_ADDS32(res, a, b, cin, fl)                                                         \
    do {                                                                                    \
        uint32_t _a = (uint32_t)(a), _b = (uint32_t)(b), _ci = (uint32_t)(cin);             \
        uint64_t _u = (uint64_t)_a + _b + _ci;                                              \
        uint32_t _r = (uint32_t)_u;                                                         \
        (fl)->n = (uint8_t)(_r >> 31); (fl)->z = _r == 0; (fl)->c = (uint8_t)(_u >> 32);       \
        (fl)->vf = (uint8_t)((~(_a ^ _b) & (_a ^ _r)) >> 31);                                \
        res = _r;                                                                           \
    } while (0)

static inline int rc_cond(const rc_flags* c, int cond) {
    int r;
    switch (cond >> 1) {
    case 0: r = c->z; break;                              // EQ
    case 1: r = c->c; break;                              // CS
    case 2: r = c->n; break;                              // MI
    case 3: r = c->vf; break;                             // VS
    case 4: r = c->c && !c->z; break;                     // HI
    case 5: r = c->n == c->vf; break;                     // GE
    case 6: r = c->n == c->vf && !c->z; break;            // GT
    default: r = 1; break;                                // AL
    }
    if ((cond & 1) && cond != 15) r = !r;
    return r;
}
static inline void rc_nzcv(rc_flags* c, unsigned v) { c->n = (v >> 3) & 1; c->z = (v >> 2) & 1; c->c = (v >> 1) & 1; c->vf = v & 1; }

static inline uint64_t rc_clz64(uint64_t v) { return v ? (uint64_t)__builtin_clzll(v) : 64; }
static inline uint64_t rc_clz32(uint32_t v) { return v ? (uint64_t)__builtin_clz(v) : 32; }
static inline uint64_t rc_sdiv64(int64_t a, int64_t b) { if (!b) return 0; if (a == INT64_MIN && b == -1) return (uint64_t)a; return (uint64_t)(a / b); }
static inline uint32_t rc_sdiv32(int32_t a, int32_t b) { if (!b) return 0; if (a == INT32_MIN && b == -1) return (uint32_t)a; return (uint32_t)(a / b); }
static inline uint64_t rc_udiv64(uint64_t a, uint64_t b) { return b ? a / b : 0; }
static inline uint32_t rc_udiv32(uint32_t a, uint32_t b) { return b ? a / b : 0; }

// --- floating point: the AArch64 results where x86's differ -----------------------------
// NaNs: AArch64 (FPCR.DN = 0) returns the first signalling NaN operand quieted, else the first
// quiet NaN operand; an invalid operation with no NaN operand gives the default NaN (positive).
static inline uint32_t rc_fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float rc_bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint64_t rc_dbits(double f) { uint64_t u; memcpy(&u, &f, 8); return u; }
static inline double rc_bitsd(uint64_t u) { double f; memcpy(&f, &u, 8); return f; }
static inline int rc_snanf(float f) { uint32_t u = rc_fbits(f); return (u & 0x7F800000u) == 0x7F800000u && (u & 0x7FFFFFu) && !(u & 0x400000u); }
static inline int rc_snand(double f) { uint64_t u = rc_dbits(f); return (u & 0x7FF0000000000000ull) == 0x7FF0000000000000ull && (u & 0xFFFFFFFFFFFFFull) && !(u & 0x8000000000000ull); }
static inline float rc_nan2f(float a, float b) {
    if (rc_snanf(a)) return rc_bitsf(rc_fbits(a) | 0x400000u);
    if (rc_snanf(b)) return rc_bitsf(rc_fbits(b) | 0x400000u);
    if (a != a) return a;
    if (b != b) return b;
    return rc_bitsf(0x7FC00000u);
}
static inline double rc_nan2d(double a, double b) {
    if (rc_snand(a)) return rc_bitsd(rc_dbits(a) | 0x8000000000000ull);
    if (rc_snand(b)) return rc_bitsd(rc_dbits(b) | 0x8000000000000ull);
    if (a != a) return a;
    if (b != b) return b;
    return rc_bitsd(0x7FF8000000000000ull);
}
static inline float rc_nan3f(float a, float b, float c3) {  // FMADD's order: the addend first
    if (rc_snanf(c3)) return rc_bitsf(rc_fbits(c3) | 0x400000u);
    if (rc_snanf(a)) return rc_bitsf(rc_fbits(a) | 0x400000u);
    if (rc_snanf(b)) return rc_bitsf(rc_fbits(b) | 0x400000u);
    if (c3 != c3) return c3;
    if (a != a) return a;
    if (b != b) return b;
    return rc_bitsf(0x7FC00000u);
}
static inline double rc_nan3d(double a, double b, double c3) {
    if (rc_snand(c3)) return rc_bitsd(rc_dbits(c3) | 0x8000000000000ull);
    if (rc_snand(a)) return rc_bitsd(rc_dbits(a) | 0x8000000000000ull);
    if (rc_snand(b)) return rc_bitsd(rc_dbits(b) | 0x8000000000000ull);
    if (c3 != c3) return c3;
    if (a != a) return a;
    if (b != b) return b;
    return rc_bitsd(0x7FF8000000000000ull);
}
#define RC_F2(T, sfx, expr, a, b) ({ T _a = (a), _b = (b); T _r = (expr); (_r != _r) ? rc_nan2##sfx(_a, _b) : _r; })
static inline float rc_fadd(float a, float b) { return RC_F2(float, f, _a + _b, a, b); }
static inline float rc_fsub(float a, float b) { return RC_F2(float, f, _a - _b, a, b); }
static inline float rc_fmul(float a, float b) { return RC_F2(float, f, _a * _b, a, b); }
static inline float rc_fdiv(float a, float b) { return RC_F2(float, f, _a / _b, a, b); }
static inline double rc_dadd(double a, double b) { return RC_F2(double, d, _a + _b, a, b); }
static inline double rc_dsub(double a, double b) { return RC_F2(double, d, _a - _b, a, b); }
static inline double rc_dmul(double a, double b) { return RC_F2(double, d, _a * _b, a, b); }
static inline double rc_ddiv(double a, double b) { return RC_F2(double, d, _a / _b, a, b); }
static inline float rc_fsqrt(float a) { if (a != a) return rc_nan2f(a, a); return a < 0 ? rc_bitsf(0x7FC00000u) : sqrtf(a); }
static inline double rc_dsqrt(double a) { if (a != a) return rc_nan2d(a, a); return a < 0 ? rc_bitsd(0x7FF8000000000000ull) : sqrt(a); }
static inline float rc_ffma(float a, float b, float c3) {  // c3 + a*b, fused
    // a quiet NaN addend with infinity times zero gives the default NaN (FPMulAdd)
    if (c3 != c3 && !rc_snanf(c3) && ((isinf(a) && b == 0) || (a == 0 && isinf(b)))) return rc_bitsf(0x7FC00000u);
    if (a != a || b != b || c3 != c3) return rc_nan3f(a, b, c3);
    float r = fmaf(a, b, c3);
    return r != r ? rc_bitsf(0x7FC00000u) : r;
}
static inline double rc_dfma(double a, double b, double c3) {
    if (c3 != c3 && !rc_snand(c3) && ((isinf(a) && b == 0) || (a == 0 && isinf(b)))) return rc_bitsd(0x7FF8000000000000ull);
    if (a != a || b != b || c3 != c3) return rc_nan3d(a, b, c3);
    double r = fma(a, b, c3);
    return r != r ? rc_bitsd(0x7FF8000000000000ull) : r;
}
static inline float rc_fnegs(float a) { return rc_bitsf(rc_fbits(a) ^ 0x80000000u); }
static inline double rc_fnegd(double a) { return rc_bitsd(rc_dbits(a) ^ 0x8000000000000000ull); }
static inline float rc_fabss(float a) { return rc_bitsf(rc_fbits(a) & 0x7FFFFFFFu); }
static inline double rc_fabsd(double a) { return rc_bitsd(rc_dbits(a) & 0x7FFFFFFFFFFFFFFFull); }
static inline float rc_fabd(float a, float b) { return rc_fabss(rc_fsub(a, b)); }  // FPAbs clears a NaN's sign too
// FMIN / FMAX: a NaN operand gives the NaN rule; -0 is below +0
static inline float rc_fmin(float a, float b) {
    if (a != a || b != b) return rc_nan2f(a, b);
    if (a == 0 && b == 0) return rc_bitsf(rc_fbits(a) | rc_fbits(b));
    return a < b ? a : b;
}
static inline float rc_fmax(float a, float b) {
    if (a != a || b != b) return rc_nan2f(a, b);
    if (a == 0 && b == 0) return rc_bitsf(rc_fbits(a) & rc_fbits(b));
    return a > b ? a : b;
}
static inline double rc_dmin(double a, double b) {
    if (a != a || b != b) return rc_nan2d(a, b);
    if (a == 0 && b == 0) return rc_bitsd(rc_dbits(a) | rc_dbits(b));
    return a < b ? a : b;
}
static inline double rc_dmax(double a, double b) {
    if (a != a || b != b) return rc_nan2d(a, b);
    if (a == 0 && b == 0) return rc_bitsd(rc_dbits(a) & rc_dbits(b));
    return a > b ? a : b;
}
// FMINNM / FMAXNM: a quiet NaN against a number gives the number; two quiet NaNs give the first
static inline float rc_fminnm(float a, float b) {
    if (rc_snanf(a) || rc_snanf(b)) return rc_nan2f(a, b);
    if (a != a) return b != b ? a : b;  // two quiet NaNs: the first (FPProcessNaNs)
    if (b != b) return a;
    return rc_fmin(a, b);
}
static inline float rc_fmaxnm(float a, float b) {
    if (rc_snanf(a) || rc_snanf(b)) return rc_nan2f(a, b);
    if (a != a) return b != b ? a : b;  // two quiet NaNs: the first (FPProcessNaNs)
    if (b != b) return a;
    return rc_fmax(a, b);
}
static inline double rc_dmaxnm(double a, double b) {
    if (rc_snand(a) || rc_snand(b)) return rc_nan2d(a, b);
    if (a != a) return b != b ? a : b;  // two quiet NaNs: the first (FPProcessNaNs)
    if (b != b) return a;
    return rc_dmax(a, b);
}
// FCMP: NZCV
static inline unsigned rc_fcmp(double a, double b) {
    if (a != a || b != b) return 3;
    if (a == b) return 6;
    return a < b ? 8 : 2;
}
// Float to integer: saturating, NaN to 0, with the rounding the instruction names
#define RC_CVT(name, T, F, lo, hi, round)                                         \
    static inline T name(F f) {                                                   \
        if (f != f) return 0;                                                     \
        F r = round(f);                                                           \
        if (r <= (F)(lo)) return (T)(lo);                                         \
        if (r >= (F)(hi)) return (T)(hi);                                         \
        return (T)r;                                                              \
    }
RC_CVT(rc_cvt_s32, int32_t, double, INT32_MIN, INT32_MAX, trunc)
RC_CVT(rc_cvt_u32, uint32_t, double, 0, UINT32_MAX, trunc)
RC_CVT(rc_cvt_s32m, int32_t, double, INT32_MIN, INT32_MAX, floor)
RC_CVT(rc_cvt_u32m, uint32_t, double, 0, UINT32_MAX, floor)
RC_CVT(rc_cvt_s32p, int32_t, double, INT32_MIN, INT32_MAX, ceil)
RC_CVT(rc_cvt_u32p, uint32_t, double, 0, UINT32_MAX, ceil)
static inline int64_t rc_cvt_s64(double f) {
    if (f != f) return 0;
    double r = trunc(f);
    if (r <= -9223372036854775808.0) return INT64_MIN;
    if (r >= 9223372036854775808.0) return INT64_MAX;
    return (int64_t)r;
}
static inline uint64_t rc_cvt_u64(double f) {
    if (f != f || f <= 0) return 0;
    double r = trunc(f);
    if (r >= 18446744073709551616.0) return UINT64_MAX;
    return (uint64_t)r;
}
static inline float rc_frintm(float a) { return a != a ? rc_nan2f(a, a) : floorf(a); }
static inline float rc_frintp(float a) { return a != a ? rc_nan2f(a, a) : ceilf(a); }
static inline double rc_frintmd(double a) { return a != a ? rc_nan2d(a, a) : floor(a); }
// FCVT between sizes: a signalling NaN comes out quiet, keeping its payload's top bits
static inline double rc_f2d(float f) { if (f != f) { uint32_t u = rc_fbits(f) | 0x400000u; return rc_bitsd(((uint64_t)(u >> 31) << 63) | 0x7FF0000000000000ull | ((uint64_t)(u & 0x7FFFFFu) << 29)); } return (double)f; }
static inline float rc_d2f(double d) { if (d != d) { uint64_t u = rc_dbits(d) | 0x8000000000000ull; return rc_bitsf((uint32_t)((u >> 63) << 31) | 0x7F800000u | (uint32_t)((u >> 29) & 0x7FFFFFu)); } return (float)d; }

static inline double rc_dminnm(double a, double b) {
    if (rc_snand(a) || rc_snand(b)) return rc_nan2d(a, b);
    if (a != a) return b != b ? a : b;  // two quiet NaNs: the first (FPProcessNaNs)
    if (b != b) return a;
    return rc_dmin(a, b);
}
static inline double rc_dabd(double a, double b) { return rc_fabsd(rc_dsub(a, b)); }
static inline float rc_frintmf(float a) { return rc_frintm(a); }
static inline double rc_frintpd(double a) { return a != a ? rc_nan2d(a, a) : ceil(a); }
// FCMEQ / FCMGT / FCMGE as lane masks
#define RC_FCM(a, op, b) (((a) op (b)) ? ~0u : 0u)
#define RC_DCM(a, op, b) (((a) op (b)) ? ~0ull : 0ull)

// USHL / SSHL: shift by the signed low byte of the second operand (negative: right)
static inline uint64_t rc_ushl(uint64_t a, int64_t s, int bits) {
    int8_t n = (int8_t)s;
    if (n >= bits || n <= -bits) return 0;
    uint64_t m = bits == 64 ? ~0ull : ((1ull << bits) - 1);
    return (n >= 0 ? (a << n) : (a >> -n)) & m;
}
static inline uint64_t rc_sshl(int64_t a, int64_t s, int bits) {
    int8_t n = (int8_t)s;
    uint64_t m = bits == 64 ? ~0ull : ((1ull << bits) - 1);
    if (n >= bits) return 0;
    if (n <= -bits) return (uint64_t)(a < 0 ? -1 : 0) & m;
    return (uint64_t)(n >= 0 ? (int64_t)((uint64_t)a << n) : (a >> -n)) & m;
}

// Scalar writes to a SIMD&FP register clear the rest of it
#define RC_WV(V, field, e) do { __typeof__((V).field[0]) _t = (e); (V).d[0] = 0; (V).d[1] = 0; (V).field[0] = _t; } while (0)

// Exclusive monitor (a compare-and-swap against the value LDAXR saw)
static inline int rc_stx64(rc_ctx* c, uint64_t a, uint64_t v) {
    if (c->excl_addr != (uint32_t)a || c->excl_size != 8) { c->excl_addr = ~0ull; return 1; }
    c->excl_addr = ~0ull;
    uint64_t exp = c->excl_val;
    return __atomic_compare_exchange_n((uint64_t*)RC_M(a), &exp, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? 0 : 1;
}
static inline int rc_stx32(rc_ctx* c, uint64_t a, uint32_t v) {
    if (c->excl_addr != (uint32_t)a || c->excl_size != 4) { c->excl_addr = ~0ull; return 1; }
    c->excl_addr = ~0ull;
    uint32_t exp = (uint32_t)c->excl_val;
    return __atomic_compare_exchange_n((uint32_t*)RC_M(a), &exp, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? 0 : 1;
}
static inline int rc_stxp64(rc_ctx* c, uint64_t a, uint64_t lo, uint64_t hi) {
    if (c->excl_addr != (uint32_t)a || c->excl_size != 16) { c->excl_addr = ~0ull; return 1; }
    c->excl_addr = ~0ull;
    unsigned __int128 exp = ((unsigned __int128)c->excl_val2 << 64) | c->excl_val;
    unsigned __int128 nv = ((unsigned __int128)hi << 64) | lo;
    if ((uint32_t)a & 15) {  // the guest faults here; keep the host from faulting
        unsigned __int128 cur; memcpy(&cur, RC_M(a), 16);
        if (cur != exp) return 1;
        memcpy(RC_M(a), &nv, 16); return 0;
    }
    return __sync_bool_compare_and_swap((unsigned __int128*)RC_M(a), exp, nv) ? 0 : 1;
}
static inline uint64_t rc_ldx64(rc_ctx* c, uint64_t a) {
    uint64_t v = __atomic_load_n((uint64_t*)RC_M(a), __ATOMIC_SEQ_CST);
    c->excl_addr = (uint32_t)a; c->excl_size = 8; c->excl_val = v;
    return v;
}
static inline uint32_t rc_ldx32(rc_ctx* c, uint64_t a) {
    uint32_t v = __atomic_load_n((uint32_t*)RC_M(a), __ATOMIC_SEQ_CST);
    c->excl_addr = (uint32_t)a; c->excl_size = 4; c->excl_val = v;
    return v;
}
static inline void rc_ldxp64(rc_ctx* c, uint64_t a, uint64_t* lo, uint64_t* hi) {
    unsigned __int128 v;
    if ((uint32_t)a & 15) memcpy(&v, RC_M(a), 16); else v = __sync_val_compare_and_swap((unsigned __int128*)RC_M(a), (unsigned __int128)0, (unsigned __int128)0);
    *lo = (uint64_t)v; *hi = (uint64_t)(v >> 64);
    c->excl_addr = (uint32_t)a; c->excl_size = 16; c->excl_val = *lo; c->excl_val2 = *hi;
}

#ifdef __cplusplus
}
#endif
