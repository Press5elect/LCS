// PS5_GTALCS - the statically recompiled game code in the iOS title (see runtime.h, rt.h and
// tools/recomp64). The recompiled functions run on the guest thread's host stack inside the svc
// callback of the Dynarmic level that called them; calls out of them go to other recompiled
// functions directly, to imports through the HLE table, and to the rest through a nested level.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/recomp/runtime.h"

#include "core/log.h"
#include "ios/cpu64.h"
#include "ios/macho.h"
#include "ios/recomp/rt.h"

#include <xmmintrin.h>
#include <cstdlib>
#include <unordered_map>

extern "C" {
uint8_t* rc_base;
#ifdef LCS_RECOMP
struct rc_entry { uint64_t vm; rc_fn fn; };
extern const rc_entry rc_table[];
extern const unsigned rc_table_size;
extern const int64_t rc_module_slide;
extern const uint64_t rc_text_vm, rc_text_size, rc_text_hash;
#endif
}

namespace lcs::ios::recomp {
namespace {

constexpr u32 kMxcsrIeee = 0x1F80;  // AArch64 with FPCR = 0: round to nearest, no flush to zero
thread_local u32 t_host_mxcsr = 0;
std::unordered_map<u32, rc_fn> g_by_addr;
gaddr g_text_lo = 0, g_text_hi = 0;

// HLE code and Dynarmic run with the title's own floating-point mode
struct HostFp {
    u32 saved;
    HostFp() : saved(_mm_getcsr()) { _mm_setcsr(t_host_mxcsr); }
    ~HostFp() { _mm_setcsr(saved); }
};

[[noreturn]] void fail(rc_ctx* c, const char* what, u64 a, u64 b) {
    LOGE("recomp: %s (0x%llx, 0x%llx), sp 0x%llx lr 0x%llx", what, (unsigned long long)a, (unsigned long long)b,
         (unsigned long long)c->x[31], (unsigned long long)c->x[30]);
    _mm_setcsr(t_host_mxcsr);
    static_cast<Cpu64*>(c->cpu)->dump(what);
    std::abort();
}

// An import stub (adrp x16, page; ldr x16, [x16, off]; br x16): the pointer it jumps through
bool stub_target(u64 a, u64& to, u64& x16) {
    const u32 w0 = mem::read<u32>(gaddr(a)), w1 = mem::read<u32>(gaddr(a + 4)), w2 = mem::read<u32>(gaddr(a + 8));
    if ((w0 & 0x9F00001F) != 0x90000010 || (w1 & 0xFFC003FF) != 0xF9400210 || w2 != 0xD61F0200) return false;
    s64 pages = s64(((w0 >> 29) & 3) | (((w0 >> 5) & 0x7FFFF) << 2));
    if (pages & (1 << 20)) pages -= 1 << 21;
    const u64 page = (a & ~u64(0xFFF)) + u64(pages << 12);
    to = mem::read<u64>(gaddr(page + ((w1 >> 10) & 0xFFF) * 8));
    x16 = to;
    return true;
}

void call_any(rc_ctx* c, u64 target) {
    Cpu64& cpu = *static_cast<Cpu64*>(c->cpu);
    for (int hops = 0; hops < 8; ++hops) {
        if (target >= layout::kThunkBase && target < layout::kThunkBase + layout::kThunkSize) {
            const u32 index = u32(target - layout::kThunkBase) / 8;
            if (index == 0) fail(c, "a call to the return trap", target, 0);
            constexpr u64 kStay = 0xFFFFFFF0;
            u64 pc;
            {
                HostFp fp;
                // imports continue elsewhere with Cpu64::jump (objc_msgSend's tail call)
                pc = cpu.hle_from_ctx(index, *c, kStay);
            }
            if (pc == kStay) return;
            if (hle::name_of_thunk(gaddr(target)).find("longjmp") != std::string::npos)
                fail(c, "longjmp out of recompiled code", target, pc);
            target = pc;  // the import's tail call: same return address
            continue;
        }
        if (auto it = g_by_addr.find(u32(target)); it != g_by_addr.end() && !(target >> 32)) {
            it->second(c);
            return;
        }
        u64 to, x16;
        if (stub_target(target, to, x16)) {
            c->x[16] = x16;
            target = to;
            continue;
        }
        HostFp fp;
        cpu.run_ctx(*c, target);  // not recompiled: Dynarmic
        return;
    }
    fail(c, "too many hops resolving a call", target, 0);
}

}  // namespace

#ifdef LCS_RECOMP
bool built_in() { return rc_table_size != 0; }

bool init(const macho::Image& game) {
    if (game.slide != rc_module_slide) {
        LOGW("recomp: the game was loaded at slide %lld, the recompiled code expects %lld: not used",
             (long long)game.slide, (long long)rc_module_slide);
        return false;
    }
    const gaddr lo = game.to_guest(rc_text_vm);
    u64 h = 0xcbf29ce484222325ull;
    for (u64 i = 0; i < rc_text_size; ++i) h = (h ^ mem::read<u8>(gaddr(lo + i))) * 0x100000001b3ull;
    if (h != rc_text_hash) {
        LOGW("recomp: the recompiled code was made from another build of the game: not used");
        return false;
    }
    rc_base = mem::base;
    g_text_lo = lo;
    g_text_hi = gaddr(lo + rc_text_size);
    g_by_addr.reserve(rc_table_size);
    for (unsigned i = 0; i < rc_table_size; ++i) {
        const gaddr a = game.to_guest(rc_table[i].vm);
        g_by_addr[a] = rc_table[i].fn;
        mem::write<u32>(a, 0xD4000001u | ((kSvcBase + i) << 5));  // svc #(kSvcBase + i)
    }
    // (the marker: ps5/tools/stage-notices.py --check refuses an eboot.bin that holds it)
    LOGI("recomp: %u functions run as recompiled code (%s)", rc_table_size, "LCS_RECOMP_PRIVATE_BUILD: never publish");
    return true;
}

void enter(u32 index, Cpu64& cpu) {
    if (index >= rc_table_size) {
        LOGE("recomp: svc for function %u of %u", index, rc_table_size);
        cpu.dump("bad recompiled entry");
        std::abort();
    }
    rc_ctx c;
    cpu.save_ctx(c);
    c.cpu = &cpu;
    c.excl_addr = ~0ull;
    c.excl_size = 0;
    const u64 ret = c.x[30];
    const u32 host = _mm_getcsr();
    const u32 outer = t_host_mxcsr;
    t_host_mxcsr = host;
    _mm_setcsr(kMxcsrIeee);
    rc_table[index].fn(&c);
    _mm_setcsr(host);
    t_host_mxcsr = outer;
    cpu.load_ctx(c);
    cpu.jump(ret);
}
#else
bool built_in() { return false; }
bool init(const macho::Image&) { return false; }
void enter(u32 index, Cpu64& cpu) {
    LOGE("recomp: svc for function %u in a build without recompiled code", index);
    cpu.dump("bad svc");
    std::abort();
}
#endif

}  // namespace lcs::ios::recomp

// ---- what the generated code calls ------------------------------------------------------------
using lcs::ios::recomp::call_any;
using lcs::ios::recomp::fail;
extern "C" {
void rc_call(rc_ctx* c, uint64_t target) { call_any(c, target); }
void rc_call_ind(rc_ctx* c, uint64_t target) { call_any(c, target); }
void rc_tail(rc_ctx* c, uint64_t target, uint64_t lo, uint64_t hi) {
    if (target >= lo && target < hi) fail(c, "a computed jump inside a recompiled function", target, lo);
    call_any(c, target);
}
void rc_bad_return(rc_ctx* c, uint64_t func, uint64_t to, uint64_t expected) {
    (void)expected;
    fail(c, "a recompiled function returned somewhere other than its caller", func, to);
}
void rc_brk(rc_ctx* c, uint64_t pc, uint32_t imm) { fail(c, "brk (the game's own trap)", pc, imm); }
void rc_off_end(rc_ctx* c, uint64_t func, uint64_t pc) { fail(c, "ran off the end of a function", func, pc); }
}
