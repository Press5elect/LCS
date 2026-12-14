// PS5_GTALCS - differential test of the static recompiler (tools/recomp64): each case is one
// instruction (or a small branch), run on Dynarmic and as generated C from the same random
// registers and memory; every register, the flags and the memory around the pointers must match.
// The cases are generated from the game by tools/recomp64/difftest.py into a folder outside the
// repository and linked with this file; nothing of the game is in this file.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <sys/mman.h>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "rt.h"

extern "C" {
uint8_t* rc_base;
struct rc_case { uint64_t pc; uint32_t words[4]; unsigned nwords; rc_fn fn; const char* text; };
extern const rc_case rc_cases[];
extern const unsigned rc_ncases;

static int g_out_call;
void rc_call(rc_ctx*, uint64_t) { g_out_call = 1; }
void rc_call_ind(rc_ctx*, uint64_t) { g_out_call = 1; }
void rc_tail(rc_ctx*, uint64_t, uint64_t, uint64_t) { g_out_call = 1; }
void rc_bad_return(rc_ctx*, uint64_t, uint64_t, uint64_t) { g_out_call = 2; }
void rc_brk(rc_ctx*, uint64_t, uint32_t) { g_out_call = 3; }
void rc_off_end(rc_ctx*, uint64_t, uint64_t) { g_out_call = 4; }
}

namespace {
using Vector = Dynarmic::A64::Vector;
using Dynarmic::A64::VAddr;
constexpr uint64_t kHalt = 0x00F00000;    // svc #0 here ends a run
constexpr uint64_t kData = 0x20000000;    // the random data block registers point into
constexpr uint64_t kDataSize = 0x10000;

template <class T> T rd(uint64_t a) { T v; memcpy(&v, rc_base + uint32_t(a), sizeof v); return v; }
template <class T> void wr(uint64_t a, T v) { memcpy(rc_base + uint32_t(a), &v, sizeof v); }

struct CB final : Dynarmic::A64::UserCallbacks {
    Dynarmic::A64::Jit* jit = nullptr;
    int exc = 0;
    std::optional<std::uint32_t> MemoryReadCode(VAddr a) override { return rd<uint32_t>(a); }
    std::uint8_t MemoryRead8(VAddr a) override { return rd<uint8_t>(a); }
    std::uint16_t MemoryRead16(VAddr a) override { return rd<uint16_t>(a); }
    std::uint32_t MemoryRead32(VAddr a) override { return rd<uint32_t>(a); }
    std::uint64_t MemoryRead64(VAddr a) override { return rd<uint64_t>(a); }
    Vector MemoryRead128(VAddr a) override { return {rd<uint64_t>(a), rd<uint64_t>(a + 8)}; }
    void MemoryWrite8(VAddr a, std::uint8_t v) override { wr(a, v); }
    void MemoryWrite16(VAddr a, std::uint16_t v) override { wr(a, v); }
    void MemoryWrite32(VAddr a, std::uint32_t v) override { wr(a, v); }
    void MemoryWrite64(VAddr a, std::uint64_t v) override { wr(a, v); }
    void MemoryWrite128(VAddr a, Vector v) override { wr(a, v[0]); wr(a + 8, v[1]); }
    template <class T> bool cas(VAddr a, T v, T e) {
        return __atomic_compare_exchange_n(reinterpret_cast<T*>(rc_base + uint32_t(a)), &e, v, false,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    bool MemoryWriteExclusive8(VAddr a, std::uint8_t v, std::uint8_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive16(VAddr a, std::uint16_t v, std::uint16_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive32(VAddr a, std::uint32_t v, std::uint32_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive64(VAddr a, std::uint64_t v, std::uint64_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive128(VAddr a, Vector v, Vector e) override {
        unsigned __int128 ev = (unsigned __int128)e[1] << 64 | e[0], nv = (unsigned __int128)v[1] << 64 | v[0];
        return __sync_bool_compare_and_swap(reinterpret_cast<unsigned __int128*>(rc_base + uint32_t(a)), ev, nv);
    }
    void InterpreterFallback(VAddr, size_t) override { exc = 2; jit->HaltExecution(); }
    void CallSVC(std::uint32_t) override { jit->HaltExecution(); }
    void ExceptionRaised(VAddr, Dynarmic::A64::Exception) override { exc = 1; jit->HaltExecution(); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1000; }
    std::uint64_t GetCNTPCT() override { return 0; }
};

struct State {
    uint64_t x[32];  // x[31]: sp
    Vector v[32];
    uint32_t nzcv;
};

uint32_t pick_f32(std::mt19937_64& r) {
    static const uint32_t sp[] = {0, 0x80000000, 0x3F800000, 0xBF800000, 0x3F000000, 0x7F800000, 0xFF800000,
                                  0x7FC00000, 0xFFC00000, 0x7F800001, 0x7FA00000, 0x7FC12345, 0x00000001,
                                  0x807FFFFF, 0x7F7FFFFF, 0x4F000000, 0xCF000000, 0x4F800000, 0x5F000000,
                                  0x3EFFFFFF, 0x3FC00000, 0x40200000, 0xBFC00000, 0x00800000};
    switch (r() % 6) {
    case 0: return sp[r() % (sizeof sp / sizeof sp[0])];
    case 1: return uint32_t(r());
    case 2: { float f = float(int(r() % 2001) - 1000) * 0.25f; uint32_t u; memcpy(&u, &f, 4); return u; }
    default: {  // a normal number of moderate size
        uint32_t e = 127 - 20 + uint32_t(r() % 40);
        return uint32_t(r() & 0x807FFFFF) | (e << 23);
    }
    }
}
uint64_t pick_f64(std::mt19937_64& r) {
    static const uint64_t sp[] = {0, 0x8000000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull,
                                  0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull,
                                  0x7FF0000000000001ull, 0x7FF4000000000000ull, 0x0000000000000001ull,
                                  0x41E0000000000000ull, 0xC1E0000000000000ull, 0x43E0000000000000ull,
                                  0x3FE0000000000000ull, 0x3FF8000000000000ull, 0x36A0000000000000ull};
    switch (r() % 6) {
    case 0: return sp[r() % (sizeof sp / sizeof sp[0])];
    case 1: return r();
    case 2: { double f = double(int64_t(r() % 20001) - 10000) * 0.125; uint64_t u; memcpy(&u, &f, 8); return u; }
    default: {
        uint64_t e = 1023 - 30 + r() % 60;
        return (r() & 0x800FFFFFFFFFFFFFull) | (e << 52);
    }
    }
}

State random_state(std::mt19937_64& r) {
    State s{};
    for (int i = 0; i < 32; i++) {
        switch (r() % 6) {
        case 0: case 1: s.x[i] = kData + 0x4000 + (r() % 0x8000) * 16; break;  // a pointer, aligned
        case 2: s.x[i] = r() % 300 - 20; break;
        case 3: s.x[i] = r(); break;
        case 4: s.x[i] = uint32_t(r()); break;
        default: s.x[i] = r() % 64; break;
        }
    }
    s.x[31] = kData + 0x8000 + (r() % 0x100) * 16;  // sp: 16-aligned, in the block
    for (int i = 0; i < 32; i++) {
        for (int h = 0; h < 2; h++) {
            switch (r() % 3) {
            case 0: s.v[i][h] = uint64_t(pick_f32(r)) | uint64_t(pick_f32(r)) << 32; break;
            case 1: s.v[i][h] = pick_f64(r); break;
            default: s.v[i][h] = r() % 4 == 0 ? r() % 256 : r(); break;
            }
        }
    }
    s.nzcv = uint32_t(r() % 16);
    return s;
}

struct Window { uint64_t a; uint32_t n; };

std::vector<Window> windows_for(const State& s) {
    std::vector<Window> w{{kData, uint32_t(kDataSize)}};
    for (int i = 0; i < 32; i++) {
        uint32_t a = uint32_t(s.x[i]);
        if (a >= kData && a < kData + kDataSize) continue;
        uint32_t lo = a > 4096 ? a - 4096 : 0;
        if (uint64_t(lo) + 8192 > (1ull << 32)) lo = uint32_t((1ull << 32) - 8192);
        w.push_back({lo, 8192});
    }
    return w;
}
std::vector<uint8_t> snap(const std::vector<Window>& w) {
    std::vector<uint8_t> out;
    for (auto& x : w) out.insert(out.end(), rc_base + x.a, rc_base + x.a + x.n);
    return out;
}
void restore(const std::vector<Window>& w, const std::vector<uint8_t>& d) {
    size_t p = 0;
    for (auto& x : w) { memcpy(rc_base + x.a, d.data() + p, x.n); p += x.n; }
}
}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int runs = argc > 1 ? atoi(argv[1]) : 200;
    const char* only = argc > 2 ? argv[2] : nullptr;
    void* m = mmap(nullptr, (1ull << 32) + 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); return 1; }
    rc_base = static_cast<uint8_t*>(m);
    wr<uint32_t>(kHalt, 0xD4000001);  // svc #0

    CB cb;
    Dynarmic::ExclusiveMonitor monitor(1);
    Dynarmic::A64::UserConfig conf{};
    conf.callbacks = &cb;
    conf.processor_id = 0;
    conf.global_monitor = &monitor;
    conf.fastmem_pointer = reinterpret_cast<uintptr_t>(rc_base);
    conf.fastmem_address_space_bits = 32;
    conf.silently_mirror_fastmem = true;
    conf.fastmem_exclusive_access = true;
    conf.enable_cycle_counting = false;
    conf.define_unpredictable_behaviour = true;
    uint64_t tpidr = 0, tpidrro = 0;
    conf.tpidr_el0 = &tpidr;
    conf.tpidrro_el0 = &tpidrro;
    conf.dczid_el0 = 4;
    conf.ctr_el0 = 0x8444c004;
    Dynarmic::A64::Jit jit(conf);
    cb.jit = &jit;

    std::mt19937_64 rng(12345);
    unsigned failed_cases = 0, total_fail = 0, skipped = 0;
    std::vector<uint8_t> data(kDataSize);
    for (unsigned k = 0; k < rc_ncases; k++) {
        const rc_case& t = rc_cases[k];
        if (only && !strstr(t.text, only)) continue;
        for (unsigned j = 0; j < t.nwords; j++) wr<uint32_t>(t.pc + 4 * j, t.words[j]);
        jit.ClearCache();
        if (getenv("DT_TRACE")) { fprintf(stderr, "case %u %s\n", k, t.text); fflush(stderr); }
        int fails = 0;
        for (int run = 0; run < runs; run++) {
            State s = random_state(rng);
            s.x[30] = kHalt;
            for (auto& b : data) b = uint8_t(rng());
            memcpy(rc_base + kData, data.data(), kDataSize);
            auto w = windows_for(s);
            auto orig = snap(w);

            // Dynarmic
            for (int i = 0; i < 31; i++) jit.SetRegister(size_t(i), s.x[i]);
            jit.SetSP(s.x[31]);
            for (int i = 0; i < 32; i++) jit.SetVector(size_t(i), s.v[i]);
            jit.SetPstate(s.nzcv << 28);
            jit.SetFpcr(0);
            jit.SetFpsr(0);
            jit.ClearExclusiveState();
            jit.SetPC(t.pc);
            cb.exc = 0;
            jit.Run();
            jit.ClearHalt();
            if (cb.exc || jit.GetPC() != kHalt + 4) { skipped++; restore(w, orig); break; }
            State d{};
            for (int i = 0; i < 31; i++) d.x[i] = jit.GetRegister(size_t(i));
            d.x[31] = jit.GetSP();
            for (int i = 0; i < 32; i++) d.v[i] = jit.GetVector(size_t(i));
            d.nzcv = jit.GetPstate() >> 28;
            auto dmem = snap(w);
            restore(w, orig);

            // generated C
            rc_ctx c{};
            memcpy(c.x, s.x, sizeof c.x);
            for (int i = 0; i < 32; i++) { c.v[i].d[0] = s.v[i][0]; c.v[i].d[1] = s.v[i][1]; }
            rc_nzcv(&c.fl, s.nzcv);
            c.excl_addr = ~0ull;
            g_out_call = 0;
            t.fn(&c);
            auto cmem = snap(w);
            restore(w, orig);

            std::string why;
            char b[256];
            for (int i = 0; i < 32; i++)
                if (c.x[i] != d.x[i]) { snprintf(b, sizeof b, " x%d=%016" PRIx64 "/%016" PRIx64, i, c.x[i], d.x[i]); why += b; }
            for (int i = 0; i < 32; i++)
                if (c.v[i].d[0] != d.v[i][0] || c.v[i].d[1] != d.v[i][1]) {
                    snprintf(b, sizeof b, " v%d=%016" PRIx64 ":%016" PRIx64 "/%016" PRIx64 ":%016" PRIx64, i,
                             c.v[i].d[1], c.v[i].d[0], d.v[i][1], d.v[i][0]);
                    why += b;
                }
            unsigned cn = unsigned(c.fl.n) << 3 | unsigned(c.fl.z) << 2 | unsigned(c.fl.c) << 1 | c.fl.vf;
            if (cn != d.nzcv) { snprintf(b, sizeof b, " nzcv=%x/%x", cn, d.nzcv); why += b; }
            if (cmem != dmem) why += " memory";
            if (g_out_call) { snprintf(b, sizeof b, " out-call %d", g_out_call); why += b; }
            if (!why.empty()) {
                if (fails < 3) {
                    printf("FAIL %08" PRIx64 " %-40s:%s\n", t.pc, t.text, why.c_str());
                    if (fails == 0) {
                        printf("     in:");
                        for (int i = 0; i < 32; i++) printf(" x%d=%" PRIx64, i, s.x[i]);
                        printf(" nzcv=%x\n", s.nzcv);
                    }
                }
                fails++;
            }
        }
        if (fails) { failed_cases++; total_fail += fails; }
    }
    printf("%u cases, %u failed (%u failing runs), %u not runnable on Dynarmic\n", rc_ncases, failed_cases,
           total_fail, skipped);
    return failed_cases ? 1 : 0;
}
