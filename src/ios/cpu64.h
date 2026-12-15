// PS5_GTALCS - the iOS build's guest CPU: Dynarmic running the game's arm64 code, one CPU per
// guest thread. Guest memory is the same 4 GiB window as the Android build's (core/memory.h): the
// game's 64-bit pointers all point below 4 GiB, so a guest address still fits a gaddr.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/memory.h"

#include <atomic>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

struct rc_ctx;  // src/ios/recomp/rt.h: the register file of the recompiled code

namespace lcs::ios {

class Cpu64;
using HleFn = void (*)(Cpu64&);

// The import table. Each HLE function gets a thunk in guest memory (svc #index; ret). The svc
// lands in the host function with the caller's registers; it returns through x30, or the function
// sends the CPU elsewhere with Cpu64::jump (objc_msgSend's tail call into a guest method).
namespace hle {
void register_fn(const char* name, HleFn fn);
// A data import (a class object, a constant, a global): its guest address, made on first use.
using DataFn = gaddr (*)();
void register_data(const char* name, DataFn fn);
gaddr thunk_for(const std::string& name);        // registered fn, or a logging stub
gaddr thunk_for_fn(const char* name, HleFn fn);  // an anonymous thunk (callbacks, host methods)
bool has_fn(const std::string& name);
gaddr data_for(const std::string& name);          // 0 when nothing provides it
void dispatch(u32 index, Cpu64& cpu);
void report_missing();
std::string name_of_thunk(gaddr a);               // "" if a is not a thunk
}  // namespace hle

class Cpu64 {
public:
    static Cpu64& current();

    // General registers of the call the HLE function was entered from (x31 = sp).
    u64 x(int i);
    void set_x(int i, u64 v);
    u64 sp();
    u64 lr() { return x(30); }
    u64 pc();
    void jump(u64 target);  // continue at target instead of returning (a tail call)
    // Floating-point registers (the low lanes of v0-v31).
    double d(int i);
    float s(int i);
    void set_d(int i, double v);
    void set_s(int i, float v);
    void set_v(int i, u64 lo, u64 hi);
    void get_v(int i, u64& lo, u64& hi);

    // The Darwin arm64 ABI: integer arguments in x0-x7, then the stack (8-byte slots, natural
    // alignment for non-variadic arguments); floating-point in v0-v7. Variadic arguments always
    // go on the stack, one 8-byte slot each.
    u64 arg(int i) { return i < 8 ? x(i) : stack_arg(i - 8); }
    u64 stack_arg(int slot);
    gaddr g(int i);  // pointer argument i, checked to fall inside the window
    const char* str(int i) { return mem::str(g(i)); }
    void ret(u64 v) { set_x(0, v); }
    void retf(float v) { set_s(0, v); }
    void retd(double v) { set_d(0, v); }

    // Calls guest code at `fn` with integer arguments in x0-x7 (and more on the stack) and
    // optional double arguments in d0-d7. Safe from inside an HLE function: nested calls get their
    // own Jit. Returns x0; the float result is in last_d0().
    u64 call(u64 fn, std::initializer_list<u64> args, std::initializer_list<double> fargs = {});
    u64 call(u64 fn, const std::vector<u64>& args, const std::vector<double>& fargs = {});
    double last_d0() const { return last_d0_; }
    // Thread entry: runs fn(arg) on a fresh stack of `stack_size` bytes.
    u64 run_thread(u64 fn, u64 arg, u32 stack_size);

    // Per-thread guest state.
    gaddr errno_addr = 0;   // what __error() returns
    gaddr tsd = 0;          // TPIDRRO_EL0: the thread's TSD slots (Darwin's pthread_getspecific)
    u64 tpidrro = 0, tpidr = 0;
    u64 thread_id = 0;      // the guest pthread_t
    std::string name;

    std::atomic<u32> last_svc{0};
    std::atomic<bool> in_hle{false};
    std::atomic<u64> hle_calls{0};
    std::atomic<u64> hle_cycles{0};  // TSC cycles spent in imports (the profile)
    std::unique_ptr<std::atomic<u64>[]> import_cycles;  // the same, per import (svc number)
    std::unique_ptr<std::atomic<u64>[]> import_calls;   // calls per import while profiling
    u64 reported_cycles = 0;         // hle_cycles at the last profile report
    // This frame's imports (every import is timed; take_frame_imports reads and clears them)
    u64 frame_cycles = 0, frame_longest = 0;
    u32 frame_longest_svc = 0;
    // This frame's imports one by one (cycles and calls by svc number; the numbers touched, to clear them)
    std::unique_ptr<u64[]> frame_import_cycles;
    std::unique_ptr<u32[]> frame_import_calls;
    std::vector<u32> frame_touched;
    // Sampled timing of quick imports (see hle::dispatch): 1 in 2^shift calls timed
    std::unique_ptr<u8[]> import_shift;
    std::unique_ptr<u8[]> import_blocks;  // 1: a call of it once took over 50 us (never sampled)
    std::unique_ptr<u16[]> import_timed;
    std::unique_ptr<u64[]> import_timed_cycles;

    void dump(const char* why);
    void trap_return();

    // For the recompiled code (src/ios/recomp/runtime.cpp): the current level's registers to and
    // from a register file, its pc, and a nested Dynarmic run of guest code from a whole register
    // file (returning when that code returns; x30 comes back as it went in).
    void save_ctx(rc_ctx& c);
    void load_ctx(const rc_ctx& c);
    u64 jit_pc();
    void run_ctx(rc_ctx& c, u64 pc);
    // Runs import `index` on recompiled code's registers; returns where it continues (`stay`:
    // back to the caller, otherwise the import's tail call)
    u64 hle_from_ctx(u32 index, rc_ctx& c, u64 stay);
    int depth() const { return depth_; }
    ~Cpu64();

private:
    Cpu64();
    struct Level;
    std::vector<std::unique_ptr<Level>> levels_;
    int depth_ = -1;
    gaddr stack_base_ = 0, stack_top_ = 0;
    double last_d0_ = 0;

    Level& level(int depth);
    u64 run(u64 fn, const u64* args, size_t n, const double* fargs, size_t nf, u64 sp);
    friend struct Cpu64Callbacks;
};

namespace cpu64 {
void init();
void set_code_cache_mb(unsigned main_mb, unsigned nested_mb);
void set_unsafe_fp(bool on);
void set_guest_errno(int value);  // the calling thread's guest errno (Darwin values)
// The end of a guest thread the title made: its CPU (Jits, stack, TSD, errno) is freed and its
// processor ids recycled. Does nothing on the main thread or while guest code still runs.
void release_thread();
void report_threads();
// The profile: time in each import, per thread (set_profiling(true) first). report_profile logs,
// for each thread that called imports since the last report, a frame's time split between the
// game's code and the imports, and the `top` costliest imports.
void set_profiling(bool on);
void report_profile(int frames, int top = 8);
// The import the calling thread is in (0: none); safe in a signal handler on that thread
u32 import_in_progress();
std::string import_name(u32 svc);
// The calling thread's imports since the last call: "imports X ms (longest NAME Y ms)" when
// describe is set; the counts start again either way
std::string take_frame_imports(bool describe);
}  // namespace cpu64

// A guest pointer from a 64-bit register value (0 stays 0). Values at or above 4 GiB are not
// guest addresses: they abort with the caller's state in the log.
gaddr to_g(u64 v, const char* what = "pointer");

}  // namespace lcs::ios
