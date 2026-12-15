// PS5_GTALCS - the guest CPU: Dynarmic running the game's ARMv7 code, one CPU per guest thread.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/memory.h"

#include <array>
#include <atomic>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

namespace lcs {

class Cpu;
using HleFn = void (*)(Cpu&);

// The import table. Each HLE function gets a thunk in guest memory (svc #index; bx lr); the
// game's relocations point at the thunk, and the svc lands in the registered host function.
namespace hle {
void register_fn(const char* name, HleFn fn);    // before the libraries are loaded
gaddr thunk_for(const std::string& name);       // registered fn, or a logging stub
gaddr thunk_for_fn(const char* name, HleFn fn);  // an anonymous thunk (JNI tables, callbacks)
bool has(const std::string& name);
void dispatch(u32 index, Cpu& cpu);
void report_missing();                          // the names the game called that have no fn
}  // namespace hle

class Cpu {
public:
    // The CPU for the calling host thread, created on first use.
    static Cpu& current();

    // Registers of the call the HLE function was entered from.
    u32& r(int i);
    u32 sp() { return r(13); }
    double d(int i);  // VFP registers (only for diagnostics; the ABI is soft-float)
    u32& ext(int i);  // VFP/NEON register file as 64 words (s0-s31, then d16-d31)

    // AAPCS argument i (0-based) as a 32-bit word: r0-r3, then the stack.
    u32 arg(int i);
    void ret(u32 v) { r(0) = v; }
    void ret64(u64 v) { r(0) = u32(v); r(1) = u32(v >> 32); }
    void retf(float v);
    void retd(double v);

    // Calls guest code at `fn` (bit 0 set: Thumb) with up to any number of 32-bit arguments,
    // following AAPCS. Safe from inside an HLE function: nested calls get their own Jit.
    u64 call(gaddr fn, std::initializer_list<u32> args);
    u64 call(gaddr fn, const std::vector<u32>& args);

    // Thread entry: runs fn(arg) on a fresh stack of `stack_size` bytes, returns r0.
    u32 run_thread(gaddr fn, u32 arg, u32 stack_size);

    // Per-thread guest state the HLE layer keeps.
    gaddr errno_addr = 0;   // what __errno() returns
    u32 tls_value = 0;      // CP15 TPIDRURO
    u32 thread_id = 0;      // the guest pthread_t
    std::string name;

    // For the thread report: the import this thread called last, and whether it is inside it.
    std::atomic<u32> last_svc{0};
    std::atomic<bool> in_hle{false};
    std::atomic<u64> hle_calls{0};
    std::atomic<u64> hle_cycles{0};  // TSC cycles spent in imports (the profile)
    std::unique_ptr<std::atomic<u64>[]> import_cycles;  // the same, per import (svc number)
    u64 reported_cycles = 0;         // hle_cycles at the last profile report

    void dump(const char* why);  // registers and a short stack dump to the boot log
    void trap_return();          // internal: the return trap (thunk 0) ends the innermost call
    int depth() const { return depth_; }

    ~Cpu();

private:
    Cpu();
    struct Level;
    std::vector<std::unique_ptr<Level>> levels_;
    int depth_ = -1;
    gaddr stack_base_ = 0, stack_top_ = 0;

    Level& level(int depth);
    u64 run(gaddr fn, const u32* args, size_t n, gaddr sp);

    friend struct CpuCallbacks;
};

namespace cpu {
void init();
void set_code_cache_mb(unsigned main_mb, unsigned nested_mb);
void set_guest_errno(u32 value);  // sets the calling thread's guest errno
void report_threads();            // every guest thread's state, to the boot log
// The profile since the last call, to the boot log, a line per guest thread: its time a frame in
// the game's own code and in imports (calls into OpenGL ES, libc, threads), and the imports that
// took the most of it; then reset.
void report_profile(int frames, int top = 5);
// Dynarmic's unsafe floating-point optimisations (FMA unfused, reduced-error estimates, NaNs not
// made exact), as other emulators offer them; set before any guest code runs.
void set_unsafe_fp(bool on);
void set_profiling(bool on);  // the import profile (report_profile); off: imports are not timed
// The calling thread's guest CPU, released once its guest code has ended for good (a guest thread's
// last act): its Jits, guest stack and errno word, its processor ids back to the free list. Never
// for the main thread, nor from inside guest code.
void release_thread();
// The calling thread's id and name, set under the lock the thread reports read them under
void set_identity(u32 thread_id, const std::string& name);
}  // namespace cpu

}  // namespace lcs
