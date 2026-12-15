// PS5_GTALCS - the guest CPU.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/cpu.h"

#include "core/log.h"

#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/config.h>
#include <dynarmic/interface/A32/coprocessor.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <x86intrin.h>

namespace lcs {

namespace {

constexpr size_t kMaxProcessors = 256;  // guest threads x nesting depth, for the exclusive monitor
constexpr u32 kArmSvc = 0xEF000000;
constexpr u32 kArmBxLr = 0xE12FFF1E;
constexpr u32 kCpsrUser = 0x10;
constexpr u32 kCpsrThumb = 0x20;
constexpr u32 kDefaultFpscr = 0;  // what a Linux/Android ARM process starts with: IEEE, round to nearest

Dynarmic::ExclusiveMonitor* g_monitor = nullptr;
std::atomic<size_t> g_next_processor{0};
unsigned g_cache_main_mb = 64, g_cache_nested_mb = 8;

// ---- import table ----------------------------------------------------------------------------
struct Entry {
    std::string name;
    HleFn fn;
    bool warned = false;
};
std::mutex g_table_lock;
constexpr u32 kProfiled = layout::kThunkSize / 8;  // every svc number there can be
bool g_unsafe_fp = false;
bool g_profiling = false;
std::deque<Entry> g_entries;  // index = svc number; a deque keeps entries in place as it grows
// Each import's entry, by svc number, for dispatch to read without the table lock (an entry, once
// made, never moves or changes; the deque's own index may move as it grows).
std::atomic<Entry*> g_entry_at[kProfiled];
// HLE files register from their static constructors, which can run before this file's globals
// exist: the registry is built on first use.
std::unordered_map<std::string, HleFn>& registered() {
    static std::unordered_map<std::string, HleFn> m;
    return m;
}
std::mutex& register_lock() {
    static std::mutex m;
    return m;
}
std::unordered_map<std::string, gaddr> g_thunk_by_name;
std::vector<std::string> g_missing_called;

gaddr make_thunk(const std::string& name, HleFn fn) {
    u32 index = u32(g_entries.size());
    if ((index + 1) * 8 > layout::kThunkSize) {
        LOGE("hle: out of thunk space at %s", name.c_str());
        std::abort();
    }
    g_entries.push_back({name, fn});
    g_entry_at[index].store(&g_entries.back(), std::memory_order_release);
    gaddr at = layout::kThunkBase + index * 8;
    mem::write<u32>(at, kArmSvc | index);
    mem::write<u32>(at + 4, kArmBxLr);
    return at;
}

}  // namespace

// ---- Dynarmic glue -------------------------------------------------------------------------------
struct Cpu::Level {
    std::unique_ptr<struct CpuCallbacks> cb;
    std::unique_ptr<Dynarmic::A32::Jit> jit;
    size_t processor = 0;  // its id in the exclusive monitor
    bool returned = false;
};

namespace {
// Exclusive-monitor processor ids: a released CPU's ids are used again (cpu::release_thread)
std::mutex g_processor_lock;
std::vector<size_t> g_free_processors;

size_t take_processor() {
    std::lock_guard lk(g_processor_lock);
    if (!g_free_processors.empty()) {
        const size_t id = g_free_processors.back();
        g_free_processors.pop_back();
        return id;
    }
    return g_next_processor.fetch_add(1);
}

void give_processor(size_t id) {
    if (g_monitor) g_monitor->ClearProcessor(id);
    std::lock_guard lk(g_processor_lock);
    g_free_processors.push_back(id);
}
}  // namespace

class Cp15 final : public Dynarmic::A32::Coprocessor {
public:
    explicit Cp15(Cpu* cpu) : cpu_(cpu) {}
    using CoprocReg = Dynarmic::A32::CoprocReg;

    std::optional<Callback> CompileInternalOperation(bool, unsigned, CoprocReg, CoprocReg, CoprocReg, unsigned) override {
        return std::nullopt;
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned opc1, CoprocReg CRn, CoprocReg, unsigned) override {
        // mcr p15, 0, rX, c7, c10/c5, n: the ARMv6 barrier forms. Nothing to do on a host CPU
        // with a coherent memory model beyond what the compiled code already orders.
        if (!two && opc1 == 0 && CRn == CoprocReg::C7)
            return Callback{&Cp15::nop, std::nullopt};
        return std::monostate{};
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, CoprocReg) override { return std::monostate{}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned opc1, CoprocReg CRn, CoprocReg CRm, unsigned opc2) override {
        // mrc p15, 0, rX, c13, c0, 3: TPIDRURO, the thread pointer bionic keeps its TLS in.
        if (!two && opc1 == 0 && CRn == CoprocReg::C13 && CRm == CoprocReg::C0 && opc2 == 3)
            return &cpu_->tls_value;
        return std::monostate{};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, CoprocReg) override { return std::monostate{}; }
    std::optional<Callback> CompileLoadWords(bool, bool, CoprocReg, std::optional<std::uint8_t>) override { return std::nullopt; }
    std::optional<Callback> CompileStoreWords(bool, bool, CoprocReg, std::optional<std::uint8_t>) override { return std::nullopt; }

private:
    static std::uint64_t nop(void*, std::uint32_t, std::uint32_t) { return 0; }
    Cpu* cpu_;
};

struct CpuCallbacks final : public Dynarmic::A32::UserCallbacks {
    Cpu* cpu = nullptr;
    Dynarmic::A32::Jit* jit = nullptr;

    [[noreturn]] void bad_access(const char* what, u32 vaddr) {
        LOGE("cpu: %s at guest 0x%08x (pc 0x%08x)", what, vaddr, jit->Regs()[15]);
        cpu->dump("bad memory access");
        std::abort();
    }
    void check(u32 vaddr, u32 size, const char* what) {
        if (vaddr < layout::kThunkBase || u64(vaddr) + size > layout::kHeapEnd) bad_access(what, vaddr);
    }

    std::optional<std::uint32_t> MemoryReadCode(u32 vaddr) override {
        if (vaddr < layout::kThunkBase || vaddr >= layout::kHeapEnd) return std::nullopt;
        return mem::read<u32>(vaddr);
    }
    std::uint8_t MemoryRead8(u32 a) override { check(a, 1, "read8"); return mem::read<u8>(a); }
    std::uint16_t MemoryRead16(u32 a) override { check(a, 2, "read16"); return mem::read<u16>(a); }
    std::uint32_t MemoryRead32(u32 a) override { check(a, 4, "read32"); return mem::read<u32>(a); }
    std::uint64_t MemoryRead64(u32 a) override { check(a, 8, "read64"); return mem::read<u64>(a); }
    void MemoryWrite8(u32 a, std::uint8_t v) override { check(a, 1, "write8"); mem::write(a, v); }
    void MemoryWrite16(u32 a, std::uint16_t v) override { check(a, 2, "write16"); mem::write(a, v); }
    void MemoryWrite32(u32 a, std::uint32_t v) override { check(a, 4, "write32"); mem::write(a, v); }
    void MemoryWrite64(u32 a, std::uint64_t v) override { check(a, 8, "write64"); mem::write(a, v); }

    template <class T> bool cas(u32 a, T v, T expected) {
        check(a, sizeof(T), "exclusive write");
        auto* p = reinterpret_cast<T*>(mem::base + a);
        return __atomic_compare_exchange_n(p, &expected, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    bool MemoryWriteExclusive8(u32 a, std::uint8_t v, std::uint8_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive16(u32 a, std::uint16_t v, std::uint16_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive32(u32 a, std::uint32_t v, std::uint32_t e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive64(u32 a, std::uint64_t v, std::uint64_t e) override { return cas(a, v, e); }

    void InterpreterFallback(u32 pc, size_t n) override {
        LOGE("cpu: no translation for %zu instruction(s) at 0x%08x (%s)", n, pc,
             (jit->Cpsr() & kCpsrThumb) ? "Thumb" : "ARM");
        cpu->dump("unsupported instruction");
        std::abort();
    }
    void CallSVC(std::uint32_t swi) override { hle::dispatch(swi, *cpu); }
    void ExceptionRaised(u32 pc, Dynarmic::A32::Exception e) override {
        using E = Dynarmic::A32::Exception;
        switch (e) {
        case E::Yield:
        case E::WaitForEvent:
        case E::WaitForInterrupt:
            std::this_thread::yield();
            [[fallthrough]];
        case E::SendEvent:
        case E::SendEventLocal:
        case E::PreloadData:
        case E::PreloadDataWithIntentToWrite:
        case E::PreloadInstruction:
            // Hints: carry on with the next instruction.
            jit->Regs()[15] = pc + ((jit->Cpsr() & kCpsrThumb) ? 2 : 4);
            return;
        default:
            LOGE("cpu: exception %d at 0x%08x", int(e), pc);
            cpu->dump("guest exception");
            std::abort();
        }
    }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1u << 30; }
};

// ---- Cpu -------------------------------------------------------------------------------------------
namespace {
thread_local Cpu* t_cpu = nullptr;
}

std::mutex g_all_lock;
std::vector<Cpu*> g_all;

Cpu& Cpu::current() {
    if (!t_cpu) {
        t_cpu = new Cpu();  // lives as long as the thread; guest threads end with the title
        std::lock_guard lk(g_all_lock);
        g_all.push_back(t_cpu);
    }
    return *t_cpu;
}

Cpu::Cpu() {
    errno_addr = mem::heap_calloc(1, 4);
    import_cycles.reset(new std::atomic<u64>[kProfiled]());
}

Cpu::~Cpu() {
    std::vector<size_t> ids;
    for (auto& lv : levels_) ids.push_back(lv->processor);
    levels_.clear();  // the Jits first, then their ids go back
    for (size_t id : ids) give_processor(id);
    if (stack_base_) mem::heap_free(stack_base_);
    if (errno_addr) mem::heap_free(errno_addr);
}

Cpu::Level& Cpu::level(int depth) {
    while (int(levels_.size()) <= depth) {
        auto lv = std::make_unique<Level>();
        lv->cb = std::make_unique<CpuCallbacks>();
        lv->cb->cpu = this;
        Dynarmic::A32::UserConfig conf{};
        conf.callbacks = lv->cb.get();
        conf.processor_id = take_processor();
        if (conf.processor_id >= kMaxProcessors) {
            LOGE("cpu: more than %zu guest CPUs", kMaxProcessors);
            std::abort();
        }
        lv->processor = conf.processor_id;
        conf.global_monitor = g_monitor;
        conf.arch_version = Dynarmic::A32::ArchVersion::v7;
        conf.fastmem_pointer = reinterpret_cast<uintptr_t>(mem::base);
        conf.fastmem_exclusive_access = true;
        conf.enable_cycle_counting = false;
        if (g_unsafe_fp)
            conf.optimizations |= Dynarmic::OptimizationFlag::Unsafe_UnfuseFMA |
                                  Dynarmic::OptimizationFlag::Unsafe_ReducedErrorFP |
                                  Dynarmic::OptimizationFlag::Unsafe_InaccurateNaN;
        conf.define_unpredictable_behaviour = true;
        conf.code_cache_size = size_t(levels_.empty() ? g_cache_main_mb : g_cache_nested_mb) << 20;
        conf.coprocessors[15] = std::make_shared<Cp15>(this);
        lv->jit = std::make_unique<Dynarmic::A32::Jit>(conf);
        lv->cb->jit = lv->jit.get();
        levels_.push_back(std::move(lv));
    }
    return *levels_[depth];
}

u32& Cpu::r(int i) { return levels_[depth_]->jit->Regs()[i]; }

double Cpu::d(int i) {
    auto& x = levels_[depth_]->jit->ExtRegs();
    u64 v = u64(x[i * 2]) | (u64(x[i * 2 + 1]) << 32);
    double out;
    std::memcpy(&out, &v, 8);
    return out;
}

u32& Cpu::ext(int i) { return levels_[depth_]->jit->ExtRegs()[i]; }

u32 Cpu::arg(int i) { return i < 4 ? r(i) : mem::read<u32>(sp() + (i - 4) * 4); }

void Cpu::retf(float v) {
    u32 b;
    std::memcpy(&b, &v, 4);
    r(0) = b;
}

void Cpu::retd(double v) {
    u64 b;
    std::memcpy(&b, &v, 8);
    ret64(b);
}

u64 Cpu::run(gaddr fn, const u32* args, size_t n, gaddr sp) {
    int depth = ++depth_;
    Level& lv = level(depth);
    auto& regs = lv.jit->Regs();
    regs.fill(0);
    size_t on_stack = n > 4 ? n - 4 : 0;
    sp = (sp - u32(on_stack * 4)) & ~7u;
    for (size_t i = 0; i < n; ++i) {
        if (i < 4) regs[i] = args[i];
        else mem::write<u32>(sp + u32((i - 4) * 4), args[i]);
    }
    regs[13] = sp;
    regs[14] = layout::kThunkBase;  // thunk 0: the return trap
    regs[15] = fn & ~1u;
    lv.jit->SetCpsr(kCpsrUser | ((fn & 1) ? kCpsrThumb : 0));
    lv.jit->SetFpscr(kDefaultFpscr);
    lv.returned = false;
    while (!lv.returned) lv.jit->Run();
    u64 result = u64(regs[0]) | (u64(regs[1]) << 32);
    --depth_;
    return result;
}

u64 Cpu::call(gaddr fn, std::initializer_list<u32> args) {
    return call(fn, std::vector<u32>(args));
}

u64 Cpu::call(gaddr fn, const std::vector<u32>& args) {
    gaddr sp;
    if (depth_ >= 0) {
        sp = (r(13) - 512) & ~7u;  // below the caller's frame, past any red zone
    } else {
        if (!stack_top_) {  // a host thread calling into the game for the first time
            stack_base_ = mem::heap_alloc(1 << 20);
            stack_top_ = stack_base_ + (1 << 20);
        }
        sp = stack_top_;
    }
    return run(fn, args.data(), args.size(), sp);
}

u32 Cpu::run_thread(gaddr fn, u32 arg, u32 stack_size) {
    if (stack_size < 64 * 1024) stack_size = 64 * 1024;
    stack_base_ = mem::heap_alloc(stack_size);
    stack_top_ = stack_base_ + stack_size;
    u32 a[1] = {arg};
    return u32(run(fn, a, 1, stack_top_));
}

void Cpu::dump(const char* why) {
    if (depth_ < 0) {
        LOGE("cpu[%s]: %s (not in guest code)", name.c_str(), why);
        return;
    }
    auto& g = levels_[depth_]->jit->Regs();
    LOGE("cpu[%s] %s, depth %d, cpsr %08x", name.c_str(), why, depth_, levels_[depth_]->jit->Cpsr());
    for (int i = 0; i < 16; i += 4)
        LOGE("  r%-2d %08x  r%-2d %08x  r%-2d %08x  r%-2d %08x", i, g[i], i + 1, g[i + 1], i + 2, g[i + 2], i + 3, g[i + 3]);
    u32 s = g[13];
    if (s >= layout::kHeapBase && s < layout::kHeapEnd - 64)
        for (int i = 0; i < 16; i += 4)
            LOGE("  [sp+%02x] %08x %08x %08x %08x", i * 4, mem::read<u32>(s + i * 4), mem::read<u32>(s + i * 4 + 4),
                 mem::read<u32>(s + i * 4 + 8), mem::read<u32>(s + i * 4 + 12));
}

void Cpu::trap_return() {
    // Thunk 0 ends a call made with Cpu::run: halt the Jit that is running it.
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

bool has(const std::string& name) {
    std::lock_guard lk(register_lock());
    return registered().count(name) != 0;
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

void dispatch(u32 index, Cpu& cpu) {
    if (index == 0) {
        cpu.trap_return();
        return;
    }
    Entry* e = index < kProfiled ? g_entry_at[index].load(std::memory_order_acquire) : nullptr;
    if (!e) {
        LOGE("hle: svc #%u has no import", index);
        cpu.dump("bad svc");
        std::abort();
    }
    if (e->fn) {
        LOGT("hle: %s(%08x, %08x, %08x, %08x)", e->name.c_str(), cpu.r(0), cpu.r(1), cpu.r(2), cpu.r(3));
        cpu.last_svc.store(index, std::memory_order_relaxed);
        cpu.hle_calls.fetch_add(1, std::memory_order_relaxed);
        cpu.in_hle.store(true, std::memory_order_relaxed);
        if (g_profiling) {
            u64 t0 = __rdtsc();
            e->fn(cpu);
            u64 dt = __rdtsc() - t0;
            cpu.hle_cycles.fetch_add(dt, std::memory_order_relaxed);
            cpu.import_cycles[index].fetch_add(dt, std::memory_order_relaxed);
        } else {
            e->fn(cpu);
        }
        cpu.in_hle.store(false, std::memory_order_relaxed);
        return;
    }
    if (!e->warned) {
        e->warned = true;
        std::lock_guard lk(g_table_lock);
        g_missing_called.push_back(e->name);
        LOGW("hle: %s is not implemented (returns 0); called from 0x%08x", e->name.c_str(), cpu.r(14));
    }
    cpu.ret64(0);
}

void report_missing() {
    std::lock_guard lk(g_table_lock);
    std::string names;
    for (auto& e : g_entries)
        if (!e.fn && e.name != "<return>") names += e.name + " ";
    LOGI("hle: %zu imports, %zu without an implementation: %s", g_entries.size() - 1,
         size_t(std::count(names.begin(), names.end(), ' ')), names.c_str());
}

}  // namespace hle

namespace cpu {

void init() {
    if (!g_monitor) g_monitor = new Dynarmic::ExclusiveMonitor(kMaxProcessors);
    std::lock_guard lk(g_table_lock);
    if (g_entries.empty()) make_thunk("<return>", nullptr);  // thunk 0: the return trap
}

void set_code_cache_mb(unsigned main_mb, unsigned nested_mb) {
    g_cache_main_mb = main_mb;
    g_cache_nested_mb = nested_mb;
}

void report_threads() {
    std::lock_guard lk(g_all_lock);
    for (Cpu* c : g_all) {
        u32 svc = c->last_svc.load();
        std::string n;
        {
            std::lock_guard tl(g_table_lock);
            n = svc < g_entries.size() ? g_entries[svc].name : "?";
        }
        LOGI("thread %-5s id %-3u %s %s, %llu imports called", c->name.c_str(), c->thread_id,
             c->in_hle ? "blocked in" : "running guest code, last called", n.c_str(),
             static_cast<unsigned long long>(c->hle_calls.load()));
    }
}

void report_profile(int frames, int top) {
    // TSC cycles per millisecond, from the time since the last report
    using clock = std::chrono::steady_clock;
    static clock::time_point s_t = clock::now();
    static u64 s_tsc = __rdtsc();
    auto now = clock::now();
    u64 tsc = __rdtsc();
    double ms = std::chrono::duration<double, std::milli>(now - s_t).count();
    if (ms <= 0 || frames <= 0) return;
    double per_ms = double(tsc - s_tsc) / ms;
    s_t = now;
    s_tsc = tsc;
    double frame_ms = ms / frames;

    // Held throughout: a thread that ends releases its Cpu (release_thread) only outside this
    std::lock_guard all_lk(g_all_lock);
    const std::vector<Cpu*>& all = g_all;
    u32 n;
    {
        std::lock_guard lk(g_table_lock);
        n = std::min<u32>(u32(g_entries.size()), kProfiled);
    }
    for (Cpu* c : all) {
        u64 total = c->hle_cycles.load();
        double imports = double(total - c->reported_cycles) / per_ms / frames;
        c->reported_cycles = total;
        std::vector<std::pair<u64, u32>> rows;
        for (u32 i = 1; i < n; ++i)
            if (u64 cy = c->import_cycles[i].exchange(0, std::memory_order_relaxed)) rows.push_back({cy, i});
        if (rows.empty()) continue;  // a thread that called nothing in this stretch
        std::sort(rows.rbegin(), rows.rend());
        std::string list;
        for (int i = 0; i < top && i < int(rows.size()); ++i) {
            std::string name;
            {
                std::lock_guard lk(g_table_lock);
                name = g_entries[rows[i].second].name;
            }
            char buf[96];
            std::snprintf(buf, sizeof buf, "%s%s %.2f", i ? ", " : "", name.c_str(), double(rows[i].first) / per_ms / frames);
            list += buf;
        }
        LOGI("profile %-5s: a frame (%.2f ms): game code %.2f ms, imports %.2f ms (%s)", c->name.c_str(), frame_ms,
             std::max(0.0, frame_ms - imports), imports, list.c_str());
    }
}

void set_unsafe_fp(bool on) { g_unsafe_fp = on; }
void set_profiling(bool on) { g_profiling = on; }

void set_guest_errno(u32 value) {
    Cpu& c = Cpu::current();
    mem::write<u32>(c.errno_addr, value);
}

void set_identity(u32 thread_id, const std::string& name) {
    Cpu& c = Cpu::current();  // first: it takes g_all_lock itself when it makes the thread's Cpu
    std::lock_guard lk(g_all_lock);  // report_threads reads them under it
    c.thread_id = thread_id;
    c.name = name;
}

void release_thread() {
    Cpu* c = t_cpu;
    if (!c || c->thread_id == 1 || c->depth() >= 0) return;  // the main thread, or still in guest code
    {
        std::lock_guard lk(g_all_lock);
        g_all.erase(std::remove(g_all.begin(), g_all.end(), c), g_all.end());
    }
    t_cpu = nullptr;
    delete c;
}

}  // namespace cpu
}  // namespace lcs
