// PS5_GTALCS - bionic's pthreads and semaphores on host threads.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/thread_hook.h"
#include "hle/hle.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <semaphore>
#include <thread>
#include <unordered_map>

#if defined(__PROSPERO__)
#include <ps5platform/fp.h>
#endif

namespace lcs::hle {

namespace {

// Bionic's mutex, cond and sem are one 32-bit word each. On first use the word is replaced with
// kTag | index of a host object, so later calls find it without a lookup. Words the game
// initialises statically (0, or 0x4000 for PTHREAD_RECURSIVE_MUTEX_INITIALIZER) are claimed on
// first use with a compare-and-swap, so two threads racing get the same object.
constexpr u32 kTag = 0x80000000u;

template <class T> class Registry {
public:
    T& get(gaddr word) {
        u32 v = __atomic_load_n(mem::ptr<u32>(word), __ATOMIC_ACQUIRE);
        if (v & kTag) return at(v & ~kTag);
        u32 idx = make();
        u32 expected = v;
        if (__atomic_compare_exchange_n(mem::ptr<u32>(word), &expected, kTag | idx, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE))
            return at(idx);
        return at(expected & ~kTag);  // another thread claimed it; ours stays unused
    }
    void reset(gaddr word) { __atomic_store_n(mem::ptr<u32>(word), 0u, __ATOMIC_RELEASE); }

private:
    // Objects live in fixed chunks that never move, so a lookup needs no lock.
    static constexpr u32 kChunk = 1024, kChunks = 1024;
    u32 make() {
        u32 i = next_.fetch_add(1);
        u32 ci = i / kChunk;
        if (ci >= kChunks) {
            LOGE("thread: out of synchronisation objects");
            std::abort();
        }
        if (!chunks_[ci].load(std::memory_order_acquire)) {
            std::lock_guard lk(lock_);
            if (!chunks_[ci].load(std::memory_order_relaxed)) chunks_[ci].store(new T[kChunk], std::memory_order_release);
        }
        return i;
    }
    T& at(u32 i) { return chunks_[i / kChunk].load(std::memory_order_acquire)[i % kChunk]; }
    std::mutex lock_;
    std::atomic<T*> chunks_[kChunks] = {};
    std::atomic<u32> next_{0};
};

// Every guest mutex is recursive on the host: a relock that would deadlock bionic's normal mutex
// is let through instead. Correct programs behave the same.
Registry<std::recursive_mutex> g_mutexes;
Registry<std::condition_variable_any> g_conds;

struct Sem {
    std::mutex m;
    std::condition_variable cv;
    u32 count = 0;
};
Registry<Sem> g_sems;

// ---- threads ----------------------------------------------------------------------------------------
struct Thread {
    std::thread host;
    u32 result = 0;
    bool detached = false;
};
std::mutex g_threads_lock;
std::unordered_map<u32, Thread*> g_threads;
std::atomic<u32> g_next_tid{2};  // 1 is the main thread

// pthread keys: per-thread values, destructors not run (threads end with the title).
constexpr u32 kMaxKeys = 256;
std::atomic<u32> g_next_key{1};
thread_local u32 t_keys[kMaxKeys] = {};

timespec abs_deadline(gaddr ts) {
    return {mem::read<s32>(ts), mem::read<s32>(ts + 4)};
}

std::chrono::system_clock::time_point to_tp(const timespec& t) {
    return std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::seconds(t.tv_sec) +
                                                                        std::chrono::nanoseconds(t.tv_nsec)));
}

}  // namespace

void name_main_thread() {
    Cpu& c = Cpu::current();
    c.thread_id = 1;
    c.name = "main";
}

// pthread_attr_t (24 bytes): flags, stack_base, stack_size, guard_size, sched_policy, sched_priority
HLE(pthread_attr_init) {
    gaddr a = A(c, 0);
    std::memset(mem::g2h(a), 0, 24);
    mem::write<u32>(a + 8, 1 << 20);
    c.ret(0);
}
HLE(pthread_attr_destroy) { c.ret(0); }
HLE(pthread_attr_setstacksize) {
    mem::write<u32>(A(c, 0) + 8, A(c, 1));
    c.ret(0);
}
HLE(pthread_attr_setdetachstate) {
    u32 flags = mem::read<u32>(A(c, 0));
    mem::write<u32>(A(c, 0), A(c, 1) ? (flags | 1) : (flags & ~1u));
    c.ret(0);
}

HLE(pthread_create) {
    gaddr out = A(c, 0), attr = A(c, 1), start = A(c, 2), arg = A(c, 3);
    u32 stack = attr ? mem::read<u32>(attr + 8) : (1 << 20);
    bool detached = attr && (mem::read<u32>(attr) & 1);
    u32 tid = g_next_tid++;
    auto* t = new Thread();
    t->detached = detached;
    {
        std::lock_guard lk(g_threads_lock);
        g_threads[tid] = t;
    }
    mem::write<u32>(out, tid);
    LOGI("thread: %u starts at 0x%08x (stack %u KiB)", tid, start, stack / 1024);
    t->host = std::thread([t, tid, start, arg, stack] {
        threads::started();
#if defined(__PROSPERO__)
        ps5_fp_ieee();  // a console thread starts flushing denormals; Android's do not
#endif
        Cpu& cpu = Cpu::current();
        cpu.thread_id = tid;
        cpu.name = "t" + std::to_string(tid);
        t->result = cpu.run_thread(start, arg, stack);
        LOGI("thread: %u ended", tid);
    });
    if (detached) t->host.detach();
    c.ret(0);
}
HLE(pthread_join) {
    u32 tid = A(c, 0);
    Thread* t = nullptr;
    {
        std::lock_guard lk(g_threads_lock);
        auto it = g_threads.find(tid);
        if (it != g_threads.end()) t = it->second;
    }
    if (!t || t->detached) return c.ret(3);  // ESRCH
    t->host.join();
    if (A(c, 1)) mem::write<u32>(A(c, 1), t->result);
    c.ret(0);
}
HLE(pthread_self) { c.ret(c.thread_id); }

HLE(pthread_key_create) {
    u32 k = g_next_key++;
    if (k >= kMaxKeys) return c.ret(11);  // EAGAIN
    mem::write<u32>(A(c, 0), k);
    c.ret(0);
}
HLE(pthread_key_delete) { c.ret(0); }
HLE(pthread_getspecific) {
    u32 k = A(c, 0);
    c.ret(k < kMaxKeys ? t_keys[k] : 0);
}
HLE(pthread_setspecific) {
    u32 k = A(c, 0);
    if (k >= kMaxKeys) return c.ret(22);
    t_keys[k] = A(c, 1);
    c.ret(0);
}
HLE(pthread_once) {
    // once_control: 0 = not run, 1 = running, 2 = done.
    gaddr ctl = A(c, 0);
    gaddr fn = A(c, 1);
    u32* p = mem::ptr<u32>(ctl);
    u32 expected = 0;
    if (__atomic_compare_exchange_n(p, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        c.call(fn, {});
        __atomic_store_n(p, 2u, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(p, __ATOMIC_ACQUIRE) != 2) std::this_thread::yield();
    }
    c.ret(0);
}

// ---- mutexes ------------------------------------------------------------------------------------------
HLE(pthread_mutexattr_init) {
    mem::write<u32>(A(c, 0), 0);
    c.ret(0);
}
HLE(pthread_mutexattr_settype) {
    mem::write<u32>(A(c, 0), A(c, 1));
    c.ret(0);
}
HLE(pthread_mutex_init) {
    g_mutexes.reset(A(c, 0));
    c.ret(0);
}
HLE(pthread_mutex_destroy) { c.ret(0); }  // the host object is kept: cheap, and safe on reuse
HLE(pthread_mutex_lock) {
    g_mutexes.get(A(c, 0)).lock();
    c.ret(0);
}
HLE(pthread_mutex_unlock) {
    g_mutexes.get(A(c, 0)).unlock();
    c.ret(0);
}

// ---- condition variables ------------------------------------------------------------------------------
HLE(pthread_cond_init) {
    g_conds.reset(A(c, 0));
    c.ret(0);
}
HLE(pthread_cond_destroy) { c.ret(0); }
HLE(pthread_cond_signal) {
    g_conds.get(A(c, 0)).notify_one();
    c.ret(0);
}
HLE(pthread_cond_broadcast) {
    g_conds.get(A(c, 0)).notify_all();
    c.ret(0);
}
HLE(pthread_cond_wait) {
    auto& cv = g_conds.get(A(c, 0));
    auto& m = g_mutexes.get(A(c, 1));
    cv.wait(m);
    c.ret(0);
}
HLE(pthread_cond_timedwait) {
    auto& cv = g_conds.get(A(c, 0));
    auto& m = g_mutexes.get(A(c, 1));
    auto r = cv.wait_until(m, to_tp(abs_deadline(A(c, 2))));
    c.ret(r == std::cv_status::timeout ? 110 : 0);  // ETIMEDOUT
}

// ---- semaphores ------------------------------------------------------------------------------------
HLE(sem_init) {
    gaddr s = A(c, 0);
    g_sems.reset(s);
    g_sems.get(s).count = A(c, 2);
    c.ret(0);
}
HLE(sem_post) {
    Sem& s = g_sems.get(A(c, 0));
    {
        std::lock_guard lk(s.m);
        ++s.count;
    }
    s.cv.notify_one();
    c.ret(0);
}
HLE(sem_wait) {
    Sem& s = g_sems.get(A(c, 0));
    std::unique_lock lk(s.m);
    s.cv.wait(lk, [&] { return s.count > 0; });
    --s.count;
    c.ret(0);
}
// Named semaphores: one process, so a name is just a semaphore of its own.
HLE(sem_open) {
    gaddr s = mem::heap_calloc(1, 4);
    u32 oflag = A(c, 1);
    u32 value = (oflag & 0100) ? A(c, 3) : 0;  // O_CREAT: mode, value follow
    g_sems.get(s).count = value;
    c.ret(s);
}
HLE(sem_close) { c.ret(0); }
HLE(sem_unlink) { c.ret(0); }

}  // namespace lcs::hle
