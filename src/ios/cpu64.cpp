// PS5_GTALCS - the iOS build's guest CPU (Dynarmic A64).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/cpu64.h"

#include <x86intrin.h>

#include "core/log.h"
#include "ios/recomp/rt.h"
#include "ios/recomp/runtime.h"

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace lcs::ios {

namespace {

constexpr size_t kMaxProcessors = 256;
constexpr u32 kSvc = 0xD4000001;  // svc #imm16 (imm16 << 5)
constexpr u32 kRet = 0xD65F03C0;  // ret
constexpr u32 kThunks = layout::kThunkSize / 8;
constexpr u64 kCntFrq = 24000000;  // what an iPhone reports (24 MHz)

Dynarmic::ExclusiveMonitor* g_monitor = nullptr;
std::atomic<size_t> g_next_processor{0};
// processor ids of released Jits, given out again before new ones
std::mutex g_proc_lock;
std::vector<size_t> g_free_procs;

size_t take_processor() {
    {
        std::lock_guard lk(g_proc_lock);
        if (!g_free_procs.empty()) {
            size_t id = g_free_procs.back();
            g_free_procs.pop_back();
            return id;
        }
    }
    return g_next_processor.fetch_add(1);
}
void give_processor(size_t id) {
    std::lock_guard lk(g_proc_lock);
    g_free_procs.push_back(id);
}
unsigned g_cache_main_mb = 128, g_cache_nested_mb = 16;
bool g_unsafe_fp = false;

struct Entry {
    std::string name;
    HleFn fn;
    bool warned = false;
};
std::mutex g_table_lock;
std::deque<Entry> g_entries;
std::atomic<Entry*> g_entry_at[kThunks];
std::unordered_map<std::string, gaddr> g_thunk_by_name;
std::vector<std::string> g_missing_called;

std::unordered_map<std::string, HleFn>& registered() {
    static std::unordered_map<std::string, HleFn> m;
    return m;
}
std::unordered_map<std::string, hle::DataFn>& registered_data() {
    static std::unordered_map<std::string, hle::DataFn> m;
    return m;
}
std::mutex& register_lock() {
    static std::mutex m;
    return m;
}

gaddr make_thunk(const std::string& name, HleFn fn) {
    u32 index = u32(g_entries.size());
    if (index >= kThunks || index > 0xFFFF) {
        LOGE("hle: out of thunk space at %s", name.c_str());
        std::abort();
    }
    g_entries.push_back({name, fn});
    g_entry_at[index].store(&g_entries.back(), std::memory_order_release);
    gaddr at = layout::kThunkBase + index * 8;
    mem::write<u32>(at, kSvc | (index << 5));
    mem::write<u32>(at + 4, kRet);
    return at;
}

u64 host_ticks() {
    using namespace std::chrono;
    static const auto t0 = steady_clock::now();
    auto ns = duration_cast<nanoseconds>(steady_clock::now() - t0).count();
    // split so the product cannot overflow (u64(ns) * 24 MHz would after about 12.8 minutes)
    const u64 n = u64(ns);
    return n / 1000000000ull * kCntFrq + n % 1000000000ull * kCntFrq / 1000000000ull;
}

}  // namespace

gaddr to_g(u64 v, const char* what) {
    if (v >> 32) {
        LOGE("cpu: %s 0x%016llx is outside guest memory", what, (unsigned long long)v);
        Cpu64::current().dump("bad pointer");
        std::abort();
    }
    return gaddr(v);
}

// ---- Dynarmic glue -------------------------------------------------------------------------------
struct Cpu64::Level {
    std::unique_ptr<struct Cpu64Callbacks> cb;
    std::unique_ptr<Dynarmic::A64::Jit> jit;
    bool returned = false;
    rc_ctx* ctx = nullptr;  // recompiled code's registers while it calls an import (hle_from_ctx)
    u64 ctx_pc = 0;
    size_t proc = SIZE_MAX;  // the Jit's processor id, recycled when the level goes
    ~Level();
};

struct Cpu64Callbacks final : public Dynarmic::A64::UserCallbacks {
    using VAddr = Dynarmic::A64::VAddr;
    using Vector = Dynarmic::A64::Vector;
    Cpu64* cpu = nullptr;
    Dynarmic::A64::Jit* jit = nullptr;

    [[noreturn]] void bad_access(const char* what, VAddr a) {
        LOGE("cpu: %s at guest 0x%llx (pc 0x%llx)", what, (unsigned long long)a, (unsigned long long)jit->GetPC());
        cpu->dump("bad memory access");
        std::abort();
    }
    void check(VAddr a, u32 size, const char* what) {
        if (a < layout::kThunkBase || a + size > layout::kHeapEnd) bad_access(what, a);
    }
    std::optional<std::uint32_t> MemoryReadCode(VAddr a) override {
        if (a < layout::kThunkBase || a >= layout::kHeapEnd) return std::nullopt;
        return mem::read<u32>(gaddr(a));
    }
    std::uint8_t MemoryRead8(VAddr a) override { check(a, 1, "read8"); return mem::read<u8>(gaddr(a)); }
    std::uint16_t MemoryRead16(VAddr a) override { check(a, 2, "read16"); return mem::read<u16>(gaddr(a)); }
    std::uint32_t MemoryRead32(VAddr a) override { check(a, 4, "read32"); return mem::read<u32>(gaddr(a)); }
    std::uint64_t MemoryRead64(VAddr a) override { check(a, 8, "read64"); return mem::read<u64>(gaddr(a)); }
    Vector MemoryRead128(VAddr a) override {
        check(a, 16, "read128");
        return {mem::read<u64>(gaddr(a)), mem::read<u64>(gaddr(a + 8))};
    }
    void MemoryWrite8(VAddr a, std::uint8_t v) override { check(a, 1, "write8"); mem::write(gaddr(a), v); }
    void MemoryWrite16(VAddr a, std::uint16_t v) override { check(a, 2, "write16"); mem::write(gaddr(a), v); }
    void MemoryWrite32(VAddr a, std::uint32_t v) override { check(a, 4, "write32"); mem::write(gaddr(a), v); }
    void MemoryWrite64(VAddr a, std::uint64_t v) override { check(a, 8, "write64"); mem::write(gaddr(a), v); }
    void MemoryWrite128(VAddr a, Vector v) override {
        check(a, 16, "write128");
        mem::write(gaddr(a), v[0]);
        mem::write(gaddr(a + 8), v[1]);
    }
    template <class T> bool cas(VAddr a, T v, T expected) {
        check(a, sizeof(T), "exclusive write");
        auto* p = reinterpret_cast<T*>(mem::base + gaddr(a));
        return __atomic_compare_exchange_n(p, &expected, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    bool MemoryWriteExclusive8(VAddr a, std::uint8_t v, std::uint8_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive16(VAddr a, std::uint16_t v, std::uint16_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive32(VAddr a, std::uint32_t v, std::uint32_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive64(VAddr a, std::uint64_t v, std::uint64_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive128(VAddr a, Vector v, Vector e) override {
        check(a, 16, "exclusive write128");
        // rare (ldxp/stxp pairs): a lock rather than cmpxchg16b
        static std::mutex m;
        std::lock_guard lk(m);
        if (mem::read<u64>(gaddr(a)) != e[0] || mem::read<u64>(gaddr(a + 8)) != e[1]) return false;
        mem::write(gaddr(a), v[0]);
        mem::write(gaddr(a + 8), v[1]);
        return true;
    }

    void InterpreterFallback(VAddr pc, size_t n) override {
        LOGE("cpu: no translation for %zu instruction(s) at 0x%llx (%08x)", n, (unsigned long long)pc,
             pc < layout::kHeapEnd ? mem::read<u32>(gaddr(pc)) : 0u);
        cpu->dump("unsupported instruction");
        std::abort();
    }
    void CallSVC(std::uint32_t swi) override {
        if (swi >= recomp::kSvcBase) recomp::enter(swi - recomp::kSvcBase, *cpu);
        else hle::dispatch(swi, *cpu);
    }
    void ExceptionRaised(VAddr pc, Dynarmic::A64::Exception e) override {
        using E = Dynarmic::A64::Exception;
        switch (e) {
        case E::Yield:
        case E::WaitForEvent:
        case E::WaitForInterrupt:
            std::this_thread::yield();
            [[fallthrough]];
        case E::SendEvent:
        case E::SendEventLocal:
            jit->SetPC(pc + 4);
            return;
        case E::Breakpoint:
            LOGE("cpu: brk at 0x%llx (the game trapped: an assertion or __builtin_trap)", (unsigned long long)pc);
            cpu->dump("brk");
            std::abort();
        default:
            LOGE("cpu: exception %d at 0x%llx (%08x)", int(e), (unsigned long long)pc,
                 pc < layout::kHeapEnd ? mem::read<u32>(gaddr(pc)) : 0u);
            cpu->dump("guest exception");
            std::abort();
        }
    }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1u << 30; }
    std::uint64_t GetCNTPCT() override { return host_ticks(); }
};

Cpu64::Level::~Level() {
    jit.reset();
    if (proc != SIZE_MAX) {
        g_monitor->ClearProcessor(proc);
        give_processor(proc);
    }
}

namespace {
thread_local Cpu64* t_cpu = nullptr;
std::mutex g_all_lock;
std::vector<Cpu64*> g_all;
std::atomic<bool> g_profiling{false};
}  // namespace

Cpu64& Cpu64::current() {
    if (!t_cpu) {
        t_cpu = new Cpu64();
        std::lock_guard lk(g_all_lock);
        g_all.push_back(t_cpu);
    }
    return *t_cpu;
}

Cpu64::Cpu64() {
    import_cycles.reset(new std::atomic<u64>[kThunks]());
    import_calls.reset(new std::atomic<u64>[kThunks]());
    frame_import_cycles.reset(new u64[kThunks]());
    frame_import_calls.reset(new u32[kThunks]());
    import_shift.reset(new u8[kThunks]());
    import_blocks.reset(new u8[kThunks]());
    import_timed.reset(new u16[kThunks]());
    import_timed_cycles.reset(new u64[kThunks]());
    errno_addr = mem::heap_calloc(1, 16);
    // Darwin's TSD: TPIDRRO_EL0 points at the slots; slot 0 is the thread itself.
    tsd = mem::heap_calloc(1, 1024 * 8);
    tpidrro = tsd;
}

// Only for a finished thread (cpu64::release_thread): no guest code of it runs any more.
Cpu64::~Cpu64() {
    levels_.clear();
    if (stack_base_) mem::heap_free(stack_base_);
    if (tsd) mem::heap_free(tsd);
    if (errno_addr) mem::heap_free(errno_addr);
}

Cpu64::Level& Cpu64::level(int depth) {
    while (int(levels_.size()) <= depth) {
        auto lv = std::make_unique<Level>();
        lv->cb = std::make_unique<Cpu64Callbacks>();
        lv->cb->cpu = this;
        Dynarmic::A64::UserConfig conf{};
        conf.callbacks = lv->cb.get();
        conf.processor_id = take_processor();
        if (conf.processor_id >= kMaxProcessors) {
            LOGE("cpu: more than %zu guest CPUs", kMaxProcessors);
            std::abort();
        }
        lv->proc = conf.processor_id;
        conf.global_monitor = g_monitor;
        conf.fastmem_pointer = reinterpret_cast<uintptr_t>(mem::base);
        conf.fastmem_address_space_bits = 32;
        conf.silently_mirror_fastmem = true;
        conf.fastmem_exclusive_access = true;
        conf.page_table = nullptr;
        conf.enable_cycle_counting = false;
        conf.tpidrro_el0 = &tpidrro;
        conf.tpidr_el0 = &tpidr;
        conf.cntfrq_el0 = u32(kCntFrq);
        conf.dczid_el0 = 4;       // dc zva clears 64 bytes
        conf.ctr_el0 = 0x8444c004;
        conf.define_unpredictable_behaviour = true;
        if (g_unsafe_fp)
            conf.optimizations |= Dynarmic::OptimizationFlag::Unsafe_UnfuseFMA |
                                  Dynarmic::OptimizationFlag::Unsafe_ReducedErrorFP |
                                  Dynarmic::OptimizationFlag::Unsafe_InaccurateNaN;
        conf.code_cache_size = size_t(levels_.empty() ? g_cache_main_mb : g_cache_nested_mb) << 20;
        lv->jit = std::make_unique<Dynarmic::A64::Jit>(conf);
        lv->cb->jit = lv->jit.get();
        levels_.push_back(std::move(lv));
    }
    return *levels_[depth];
}

// While an import runs for recompiled code (hle_from_ctx), the level's registers are that code's
// register file, not the Jit's.
u64 Cpu64::x(int i) {
    Level& lv = *levels_[depth_];
    if (lv.ctx) return lv.ctx->x[i];
    return i == 31 ? lv.jit->GetSP() : lv.jit->GetRegister(size_t(i));
}
void Cpu64::set_x(int i, u64 v) {
    Level& lv = *levels_[depth_];
    if (lv.ctx) lv.ctx->x[i] = v;
    else if (i == 31) lv.jit->SetSP(v);
    else lv.jit->SetRegister(size_t(i), v);
}
u64 Cpu64::sp() { return x(31); }
u64 Cpu64::pc() {
    Level& lv = *levels_[depth_];
    return lv.ctx ? lv.ctx_pc : lv.jit->GetPC();
}
void Cpu64::jump(u64 target) {
    Level& lv = *levels_[depth_];
    if (lv.ctx) lv.ctx_pc = target;
    else lv.jit->SetPC(target);
}

void Cpu64::get_v(int i, u64& lo, u64& hi) {
    Level& lv = *levels_[depth_];
    if (lv.ctx) {
        lo = lv.ctx->v[i].d[0];
        hi = lv.ctx->v[i].d[1];
        return;
    }
    auto v = lv.jit->GetVector(size_t(i));
    lo = v[0];
    hi = v[1];
}
void Cpu64::set_v(int i, u64 lo, u64 hi) {
    Level& lv = *levels_[depth_];
    if (lv.ctx) {
        lv.ctx->v[i].d[0] = lo;
        lv.ctx->v[i].d[1] = hi;
    } else {
        lv.jit->SetVector(size_t(i), {lo, hi});
    }
}
double Cpu64::d(int i) {
    u64 lo, hi;
    get_v(i, lo, hi);
    double v;
    std::memcpy(&v, &lo, 8);
    return v;
}
float Cpu64::s(int i) {
    u64 lo, hi;
    get_v(i, lo, hi);
    const u32 b = u32(lo);
    float v;
    std::memcpy(&v, &b, 4);
    return v;
}
void Cpu64::set_d(int i, double v) {
    u64 b;
    std::memcpy(&b, &v, 8);
    set_v(i, b, 0);
}
void Cpu64::set_s(int i, float v) {
    u32 b;
    std::memcpy(&b, &v, 4);
    set_v(i, b, 0);
}

u64 Cpu64::hle_from_ctx(u32 index, rc_ctx& c, u64 stay) {
    Level& lv = *levels_[depth_];
    rc_ctx* outer = lv.ctx;
    const u64 outer_pc = lv.ctx_pc;
    lv.ctx = &c;
    lv.ctx_pc = stay;
    hle::dispatch(index, *this);
    const u64 pc = lv.ctx_pc;
    lv.ctx = outer;
    lv.ctx_pc = outer_pc;
    return pc;
}

u64 Cpu64::stack_arg(int slot) { return mem::read<u64>(to_g(sp() + u64(slot) * 8, "stack")); }

gaddr Cpu64::g(int i) { return to_g(arg(i)); }

u64 Cpu64::run(u64 fn, const u64* args, size_t n, const double* fargs, size_t nf, u64 sp) {
    int depth = ++depth_;
    Level& lv = level(depth);
    auto& j = *lv.jit;
    std::array<std::uint64_t, 31> regs{};
    size_t on_stack = n > 8 ? n - 8 : 0;
    sp = (sp - on_stack * 8) & ~u64(15);
    for (size_t i = 0; i < n; ++i) {
        if (i < 8) regs[i] = args[i];
        else mem::write<u64>(gaddr(sp + (i - 8) * 8), args[i]);
    }
    regs[30] = layout::kThunkBase;  // thunk 0: the return trap
    j.SetRegisters(regs);
    for (size_t i = 0; i < 8; ++i) {
        double v = i < nf ? fargs[i] : 0.0;
        u64 b;
        std::memcpy(&b, &v, 8);
        j.SetVector(i, {b, 0});
    }
    j.SetSP(sp);
    j.SetPC(fn);
    j.SetPstate(0);
    j.SetFpcr(0);  // Darwin: IEEE, round to nearest, no flush to zero
    lv.returned = false;
    while (!lv.returned) {
        j.ClearHalt();
        j.Run();
    }
    u64 result = j.GetRegister(0);
    u64 d0 = j.GetVector(0)[0];
    std::memcpy(&last_d0_, &d0, 8);
    --depth_;
    return result;
}

u64 Cpu64::call(u64 fn, std::initializer_list<u64> args, std::initializer_list<double> fargs) {
    return call(fn, std::vector<u64>(args), std::vector<double>(fargs));
}

u64 Cpu64::call(u64 fn, const std::vector<u64>& args, const std::vector<double>& fargs) {
    u64 sp;
    if (depth_ >= 0) {
        sp = (this->sp() - 1024) & ~u64(15);  // below the caller's frame
    } else {
        if (!stack_top_) {
            stack_base_ = mem::heap_alloc(1 << 20);
            stack_top_ = stack_base_ + (1 << 20);
        }
        sp = stack_top_;
    }
    return run(fn, args.data(), args.size(), fargs.begin() == fargs.end() ? nullptr : fargs.data(), fargs.size(), sp);
}

u64 Cpu64::run_thread(u64 fn, u64 arg, u32 stack_size) {
    if (stack_size < 256 * 1024) stack_size = 256 * 1024;
    if (stack_base_ && depth_ < 0) mem::heap_free(stack_base_);  // a call() stack made before the thread's entry
    stack_base_ = mem::heap_alloc(stack_size);
    stack_top_ = stack_base_ + stack_size;
    u64 a[1] = {arg};
    return run(fn, a, 1, nullptr, 0, stack_top_);
}

void Cpu64::dump(const char* why) {
    if (depth_ < 0) {
        LOGE("cpu[%s]: %s (not in guest code)", name.c_str(), why);
        return;
    }
    auto& j = *levels_[depth_]->jit;
    LOGE("cpu[%s] %s, depth %d, pc %llx", name.c_str(), why, depth_, (unsigned long long)j.GetPC());
    auto r = j.GetRegisters();
    for (int i = 0; i < 31; i += 4) {
        char line[256];
        int o = 0;
        for (int k = i; k < i + 4 && k < 31; ++k)
            o += std::snprintf(line + o, sizeof line - o, " x%-2d %016llx", k, (unsigned long long)r[k]);
        LOGE(" %s", line);
    }
    u64 s = j.GetSP();
    LOGE("  sp %016llx", (unsigned long long)s);
    // the frame-pointer chain: the return addresses up the stack
    u64 fp = r[29];
    std::string chain;
    for (int k = 0; k < 16 && fp >= layout::kHeapBase && fp < layout::kHeapEnd - 16; ++k) {
        char b[24];
        std::snprintf(b, sizeof b, " %llx", (unsigned long long)mem::read<u64>(gaddr(fp + 8)));
        chain += b;
        u64 next = mem::read<u64>(gaddr(fp));
        if (next <= fp) break;
        fp = next;
    }
    LOGE("  lr %llx, frames:%s", (unsigned long long)r[30], chain.c_str());
}

void Cpu64::save_ctx(rc_ctx& c) {
    auto& j = *levels_[depth_]->jit;
    auto r = j.GetRegisters();
    std::memcpy(c.x, r.data(), 31 * 8);
    c.x[31] = j.GetSP();
    for (size_t i = 0; i < 32; ++i) {
        auto v = j.GetVector(i);
        c.v[i].d[0] = v[0];
        c.v[i].d[1] = v[1];
    }
    rc_nzcv(&c.fl, j.GetPstate() >> 28);
    c.fpcr = j.GetFpcr();
    c.fpsr = j.GetFpsr();
}

void Cpu64::load_ctx(const rc_ctx& c) {
    auto& j = *levels_[depth_]->jit;
    std::array<std::uint64_t, 31> r;
    std::memcpy(r.data(), c.x, 31 * 8);
    j.SetRegisters(r);
    j.SetSP(c.x[31]);
    for (size_t i = 0; i < 32; ++i) j.SetVector(i, {c.v[i].d[0], c.v[i].d[1]});
    j.SetPstate(u32(c.fl.n) << 31 | u32(c.fl.z) << 30 | u32(c.fl.c) << 29 | u32(c.fl.vf) << 28);
    j.SetFpcr(c.fpcr);
    j.SetFpsr(c.fpsr);
}

u64 Cpu64::jit_pc() { return levels_[depth_]->jit->GetPC(); }

void Cpu64::run_ctx(rc_ctx& c, u64 pc) {
    const u64 ret = c.x[30];
    int depth = ++depth_;
    Level& lv = level(depth);
    rc_ctx in = c;
    in.x[30] = layout::kThunkBase;  // thunk 0: the return trap
    load_ctx(in);
    lv.jit->SetPC(pc);
    lv.jit->ClearExclusiveState();
    lv.returned = false;
    while (!lv.returned) {
        lv.jit->ClearHalt();
        lv.jit->Run();
    }
    save_ctx(c);
    c.x[30] = ret;
    --depth_;
}

void Cpu64::trap_return() {
    Level& lv = *levels_[depth_];
    lv.returned = true;
    lv.jit->HaltExecution();
}

// ---- the import table -----------------------------------------------------------------------------
namespace hle {

void register_fn(const char* name, HleFn fn) {
    std::lock_guard lk(register_lock());
    registered()[name] = fn;
}

void register_data(const char* name, DataFn fn) {
    std::lock_guard lk(register_lock());
    registered_data()[name] = fn;
}

bool has_fn(const std::string& name) {
    std::lock_guard lk(register_lock());
    return registered().count(name) != 0;
}

gaddr data_for(const std::string& name) {
    DataFn fn = nullptr;
    {
        std::lock_guard lk(register_lock());
        auto it = registered_data().find(name);
        if (it != registered_data().end()) fn = it->second;
    }
    if (!fn) return 0;
    static std::mutex m;
    static std::unordered_map<std::string, gaddr> made;
    std::lock_guard lk(m);
    auto it = made.find(name);
    if (it != made.end()) return it->second;
    gaddr a = fn();
    made[name] = a;
    return a;
}

gaddr thunk_for(const std::string& name) {
    std::lock_guard lk(g_table_lock);
    if (g_entries.empty()) make_thunk("<return>", nullptr);
    if (auto it = g_thunk_by_name.find(name); it != g_thunk_by_name.end()) return it->second;
    HleFn fn = nullptr;
    {
        std::lock_guard rk(register_lock());
        auto reg = registered().find(name);
        if (reg != registered().end()) fn = reg->second;
    }
    gaddr a = make_thunk(name, fn);
    g_thunk_by_name[name] = a;
    return a;
}

gaddr thunk_for_fn(const char* name, HleFn fn) {
    std::lock_guard lk(g_table_lock);
    if (g_entries.empty()) make_thunk("<return>", nullptr);
    return make_thunk(name, fn);
}

std::string name_of_thunk(gaddr a) {
    if (a < layout::kThunkBase || a >= layout::kThunkBase + layout::kThunkSize) return "";
    u32 i = (a - layout::kThunkBase) / 8;
    Entry* e = i < kThunks ? g_entry_at[i].load(std::memory_order_acquire) : nullptr;
    return e ? e->name : "";
}

// TSC cycles in a microsecond: an import whose calls average less is "quick" (measured once)
static u64 quick_import_cycles() {
    static const u64 c = [] {
        using clock = std::chrono::steady_clock;
        const auto t0 = clock::now();
        const u64 c0 = __rdtsc();
        while (clock::now() - t0 < std::chrono::milliseconds(2)) {
        }
        const double us = std::chrono::duration<double, std::micro>(clock::now() - t0).count();
        return u64(double(__rdtsc() - c0) / us);
    }();
    return c;
}

void dispatch(u32 index, Cpu64& cpu) {
    if (index == 0) {
        cpu.trap_return();
        return;
    }
    Entry* e = index < kThunks ? g_entry_at[index].load(std::memory_order_acquire) : nullptr;
    if (!e) {
        LOGE("hle: svc #%u has no import", index);
        cpu.dump("bad svc");
        std::abort();
    }
    cpu.last_svc.store(index, std::memory_order_relaxed);
    cpu.hle_calls.store(cpu.hle_calls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);  // one writer
    if (e->fn) {
        LOGT("hle: %s(%llx, %llx, %llx, %llx) from %llx", e->name.c_str(), (unsigned long long)cpu.x(0),
             (unsigned long long)cpu.x(1), (unsigned long long)cpu.x(2), (unsigned long long)cpu.x(3),
             (unsigned long long)cpu.lr());
        cpu.in_hle.store(true, std::memory_order_relaxed);
        if (!cpu.frame_import_calls[index]++) cpu.frame_touched.push_back(index);
        // Timing costs two TSC reads, which in an import called millions of times (memcpy, strcasecmp,
        // pthread_self) cost more than the import: one that has proven quick is timed one call in 64 and
        // counted for all 64 (a stretch of 1024 timed calls decides, again and again). An import sampled
        // this way can still hide one long call until its next stretch decides; the time it reports
        // is an estimate.
        u8& shift = cpu.import_shift[index];
        if (shift && (cpu.frame_import_calls[index] & ((1u << shift) - 1))) {
            e->fn(cpu);
            cpu.in_hle.store(false, std::memory_order_relaxed);
            return;
        }
        const u64 t0 = __rdtsc();
        e->fn(cpu);
        const u64 measured = __rdtsc() - t0;
        const u8 sampled = shift;
        const u64 dt = measured << sampled;
        // an import that ever blocked (a call over 50 us: a contended lock, a wait) is always timed, so
        // that the frame's longest import is never missed
        if (measured > 50 * quick_import_cycles()) cpu.import_blocks[index] = 1;
        if (++cpu.import_timed[index] == 1024) {
            shift = !cpu.import_blocks[index] && cpu.import_timed_cycles[index] + measured < 1024 * quick_import_cycles() ? 6 : 0;
            cpu.import_timed[index] = 0;
            cpu.import_timed_cycles[index] = 0;
        } else {
            cpu.import_timed_cycles[index] += measured;
        }
        cpu.frame_cycles += dt;
        cpu.frame_import_cycles[index] += dt;
        if (measured > cpu.frame_longest) {
            cpu.frame_longest = measured;
            cpu.frame_longest_svc = index;
        }
        if (g_profiling) {
            cpu.hle_cycles.fetch_add(dt, std::memory_order_relaxed);
            cpu.import_cycles[index].fetch_add(dt, std::memory_order_relaxed);
            cpu.import_calls[index].fetch_add(u64(1) << sampled, std::memory_order_relaxed);
        }
        cpu.in_hle.store(false, std::memory_order_relaxed);
        return;
    }
    if (!e->warned) {
        e->warned = true;
        std::lock_guard lk(g_table_lock);
        g_missing_called.push_back(e->name);
        LOGW("hle: %s is not implemented (returns 0); called from 0x%llx", e->name.c_str(), (unsigned long long)cpu.lr());
    }
    cpu.ret(0);
    cpu.set_d(0, 0.0);
}

void report_missing() {
    std::lock_guard lk(g_table_lock);
    std::string names;
    size_t n = 0;
    for (auto& e : g_entries)
        if (!e.fn && e.name != "<return>") {
            names += e.name + " ";
            ++n;
        }
    LOGI("hle: %zu imports, %zu without an implementation: %s", g_entries.size() - 1, n, names.c_str());
}

}  // namespace hle

namespace cpu64 {

void init() {
    if (!g_monitor) g_monitor = new Dynarmic::ExclusiveMonitor(kMaxProcessors);
    std::lock_guard lk(g_table_lock);
    if (g_entries.empty()) make_thunk("<return>", nullptr);
}

void set_code_cache_mb(unsigned main_mb, unsigned nested_mb) {
    g_cache_main_mb = main_mb;
    g_cache_nested_mb = nested_mb;
}

void set_unsafe_fp(bool on) { g_unsafe_fp = on; }

void set_guest_errno(int value) { mem::write<s32>(Cpu64::current().errno_addr, value); }

void release_thread() {
    Cpu64* c = t_cpu;
    if (!c || c->thread_id == 1 || c->depth() >= 0) return;  // the main thread, or still in guest code
    {
        std::lock_guard lk(g_all_lock);
        g_all.erase(std::remove(g_all.begin(), g_all.end(), c), g_all.end());
    }
    t_cpu = nullptr;
    delete c;
}

void report_threads() {
    std::lock_guard lk(g_all_lock);
    for (Cpu64* c : g_all) {
        u32 svc = c->last_svc.load();
        std::string n;
        {
            std::lock_guard tl(g_table_lock);
            n = svc < g_entries.size() ? g_entries[svc].name : "?";
        }
        LOGI("thread %-6s id %-4llu %s %s, %llu imports called", c->name.c_str(), (unsigned long long)c->thread_id,
             c->in_hle ? "blocked in" : "running guest code, last called", n.c_str(),
             (unsigned long long)c->hle_calls.load());
    }
}

void set_profiling(bool on) { g_profiling = on; }

u32 import_in_progress() {
    const Cpu64* c = t_cpu;
    return c && c->in_hle.load(std::memory_order_relaxed) ? c->last_svc.load(std::memory_order_relaxed) : 0;
}

std::string take_frame_imports(bool describe) {
    // TSC cycles per millisecond, over the time since the first call
    using clock = std::chrono::steady_clock;
    static const clock::time_point s_t0 = clock::now();
    static const u64 s_tsc0 = __rdtsc();
    Cpu64& c = Cpu64::current();
    std::string out;
    const double ms = std::chrono::duration<double, std::milli>(clock::now() - s_t0).count();
    if (describe && ms > 100) {
        const double per_ms = double(__rdtsc() - s_tsc0) / ms;
        char b[200];
        std::snprintf(b, sizeof b, "imports %.1f ms (longest %s %.1f ms", c.frame_cycles / per_ms,
                      c.frame_longest_svc ? import_name(c.frame_longest_svc).c_str() : "-", c.frame_longest / per_ms);
        out = b;
        // the imports that took the most time in the frame, with their call counts
        std::vector<u32> by_time = c.frame_touched;
        std::sort(by_time.begin(), by_time.end(),
                  [&c](u32 a, u32 b) { return c.frame_import_cycles[a] > c.frame_import_cycles[b]; });
        for (size_t i = 0; i < by_time.size() && i < 5; ++i) {
            const u32 n = by_time[i];
            std::snprintf(b, sizeof b, "%s%s %.1f ms x%u", i ? ", " : "; most: ", import_name(n).c_str(),
                          c.frame_import_cycles[n] / per_ms, c.frame_import_calls[n]);
            out += b;
        }
        out += ")";
    }
    for (u32 n : c.frame_touched) {
        c.frame_import_cycles[n] = 0;
        c.frame_import_calls[n] = 0;
    }
    c.frame_touched.clear();
    c.frame_cycles = c.frame_longest = 0;
    c.frame_longest_svc = 0;
    return out;
}

std::string import_name(u32 svc) {
    std::lock_guard lk(g_table_lock);
    Entry* e = svc < kThunks ? g_entry_at[svc].load(std::memory_order_acquire) : nullptr;
    return e ? e->name : "?";
}


void report_profile(int frames, int top) {
    // TSC cycles per millisecond, from the time since the last report
    using clock = std::chrono::steady_clock;
    static clock::time_point s_t = clock::now();
    static u64 s_tsc = __rdtsc();
    const auto now = clock::now();
    const u64 tsc = __rdtsc();
    const double ms = std::chrono::duration<double, std::milli>(now - s_t).count();
    if (ms <= 0 || frames <= 0) return;
    const double per_ms = double(tsc - s_tsc) / ms;
    s_t = now;
    s_tsc = tsc;
    const double frame_ms = ms / frames;
    // under the lock throughout: a finished thread's CPU is deleted once it leaves g_all
    std::lock_guard all_lk(g_all_lock);
    for (Cpu64* c : g_all) {
        const u64 total = c->hle_cycles.load();
        const double imports = double(total - c->reported_cycles) / per_ms / frames;
        c->reported_cycles = total;
        std::vector<std::pair<u64, u32>> rows;
        std::vector<u64> calls(kThunks);
        for (u32 i = 1; i < kThunks; ++i) {
            calls[i] = c->import_calls[i].exchange(0, std::memory_order_relaxed);
            if (u64 cy = c->import_cycles[i].exchange(0, std::memory_order_relaxed)) rows.push_back({cy, i});
        }
        if (rows.empty()) continue;  // a thread that called nothing in this stretch
        std::sort(rows.rbegin(), rows.rend());
        std::string list;
        for (int i = 0; i < top && i < int(rows.size()); ++i) {
            std::string name;
            {
                std::lock_guard lk(g_table_lock);
                Entry* e = g_entry_at[rows[i].second].load(std::memory_order_acquire);
                name = e ? e->name : "?";
            }
            char buf[160];
            std::snprintf(buf, sizeof buf, "%s%s %.2f x%llu", i ? ", " : "", name.c_str(),
                          double(rows[i].first) / per_ms / frames, (unsigned long long)calls[rows[i].second]);
            list += buf;
        }
        LOGI("profile %-6s: a frame (%.2f ms): game code %.2f ms, imports %.2f ms (%s)", c->name.c_str(), frame_ms,
             std::max(0.0, frame_ms - imports), imports, list.c_str());
        std::vector<std::pair<u64, u32>> by_calls;
        u64 all_calls = 0;
        for (u32 i = 1; i < kThunks; ++i)
            if (calls[i]) {
                by_calls.push_back({calls[i], i});
                all_calls += calls[i];
            }
        std::sort(by_calls.rbegin(), by_calls.rend());
        std::string most;
        for (int i = 0; i < top && i < int(by_calls.size()); ++i) {
            std::string name;
            {
                std::lock_guard lk(g_table_lock);
                Entry* e = g_entry_at[by_calls[i].second].load(std::memory_order_acquire);
                name = e ? e->name : "?";
            }
            most += (i ? ", " : "") + name + " " + std::to_string(by_calls[i].first);
        }
        LOGI("profile %-6s: %llu import calls (%s)", c->name.c_str(), (unsigned long long)all_calls, most.c_str());
    }
}

}  // namespace cpu64
}  // namespace lcs::ios
