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
    // The word's object; a word not claimed yet is claimed, and init(object, the word's old value)
    // runs on the new object before it is published.
    template <class Init> T& get(gaddr word, Init init) {
        u32 v = __atomic_load_n(mem::ptr<u32>(word), __ATOMIC_ACQUIRE);
        if (v & kTag) return at(v & ~kTag);
        u32 idx = make();
        init(at(idx), v);
        owner(idx).store(word, std::memory_order_release);
        u32 expected = v;
        if (__atomic_compare_exchange_n(mem::ptr<u32>(word), &expected, kTag | idx, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE))
            return at(idx);
        return at(expected & ~kTag);  // another thread claimed it; ours stays unused
    }
    T& get(gaddr word) { return get(word, [](T&, u32) {}); }
    // pthread_*_init: the object this word made before (an earlier life at the same address) is
    // used again, so init after init does not use up objects; otherwise a new one. A word holding
    // something else (memory never initialised, a copied object) is not trusted.
    template <class Init> T& reinit(gaddr word, Init init) {
        const u32 v = __atomic_load_n(mem::ptr<u32>(word), __ATOMIC_ACQUIRE);
        if (v & kTag) {
            const u32 i = v & ~kTag;
            if (i < next_.load() && i / kChunk < kChunks && chunks_[i / kChunk].load(std::memory_order_acquire) &&
                owner(i).load(std::memory_order_acquire) == word) {
                init(at(i), 0u);
                return at(i);
            }
        }
        const u32 idx = make();
        init(at(idx), 0u);
        owner(idx).store(word, std::memory_order_release);
        __atomic_store_n(mem::ptr<u32>(word), kTag | idx, __ATOMIC_RELEASE);
        return at(idx);
    }

private:
    // Objects live in fixed chunks that never move, so a lookup needs no lock.
    static constexpr u32 kChunk = 1024, kChunks = 1024;
    struct Slot {
        T obj;
        std::atomic<gaddr> word{0};  // the guest word that made it
    };
    std::atomic<gaddr>& owner(u32 i) { return chunks_[i / kChunk].load(std::memory_order_acquire)[i % kChunk].word; }
    u32 make() {
        u32 i = next_.fetch_add(1);
        u32 ci = i / kChunk;
        if (ci >= kChunks) {
            LOGE("thread: out of synchronisation objects");
            std::abort();
        }
        if (!chunks_[ci].load(std::memory_order_acquire)) {
            std::lock_guard lk(lock_);
            if (!chunks_[ci].load(std::memory_order_relaxed)) chunks_[ci].store(new Slot[kChunk], std::memory_order_release);
        }
        return i;
    }
    T& at(u32 i) { return chunks_[i / kChunk].load(std::memory_order_acquire)[i % kChunk].obj; }
    std::mutex lock_;
    std::atomic<Slot*> chunks_[kChunks] = {};
    std::atomic<u32> next_{0};
};

// A guest mutex, of bionic's types: normal (0), recursive (1), errorcheck (2). A normal mutex has
// no owner check, as bionic's: another thread may unlock it (the game may use one as an event). A
// relock of a normal mutex by the thread that holds it, which would deadlock bionic's, is let
// through as a recursive one (logged once) rather than hang the title.
constexpr u32 kNormal = 0, kRecursive = 1, kErrorCheck = 2;
constexpr int kEperm = 1, kEdeadlk = 35;  // Linux/ARM

struct Mutex {
    std::mutex m;
    std::condition_variable cv;
    std::atomic<u32> type{kNormal};
    bool held = false;
    std::thread::id owner;
    u32 depth = 0;

    int lock() {
        const auto self = std::this_thread::get_id();
        std::unique_lock lk(m);
        if (held && owner == self) {
            const u32 t = type.load(std::memory_order_relaxed);
            if (t == kErrorCheck) return kEdeadlk;
            if (t == kNormal) {
                static std::atomic<bool> warned{false};
                if (!warned.exchange(true)) LOGW("thread: a normal mutex relocked by its owner (let through)");
            }
            ++depth;
            return 0;
        }
        cv.wait(lk, [&] { return !held; });
        held = true;
        owner = self;
        depth = 1;
        return 0;
    }
    int unlock() {
        std::unique_lock lk(m);
        const u32 t = type.load(std::memory_order_relaxed);
        if (!held) return t == kNormal ? 0 : kEperm;
        if (t != kNormal && owner != std::this_thread::get_id()) return kEperm;
        if (--depth > 0) return 0;
        held = false;
        owner = {};
        lk.unlock();
        cv.notify_one();
        return 0;
    }
};
// What a condition variable waits with: unlock and lock of the guest mutex
struct MutexLock {
    Mutex* mx;
    void lock() { mx->lock(); }
    void unlock() { mx->unlock(); }
};
// The type a statically initialised word stands for (bionic: 0x4000 recursive, 0x8000 errorcheck)
u32 static_type(u32 word) {
    switch (word & 0xC000) {
    case 0x4000: return kRecursive;
    case 0x8000: return kErrorCheck;
    default: return kNormal;
    }
}

Registry<Mutex> g_mutexes;
Registry<std::condition_variable_any> g_conds;

Mutex& mutex_of(gaddr word) {
    return g_mutexes.get(word, [](Mutex& mx, u32 old) { mx.type.store(static_type(old)); });
}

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
    mem::write<u32>(out, tid);
    LOGI("thread: %u starts at 0x%08x (stack %u KiB)", tid, start, stack / 1024);
    // The record is made whole under the lock before anyone can find it: a joiner sees its host
    // thread, and a detached thread that ends at once waits here before taking its record out
    std::lock_guard threads_lk(g_threads_lock);
    std::thread host([t, tid, start, arg, stack, detached] {
        threads::started();
#if defined(__PROSPERO__)
        ps5_fp_ieee();  // a console thread starts flushing denormals; Android's do not
#endif
        cpu::set_identity(tid, "t" + std::to_string(tid));
        Cpu& cpu = Cpu::current();
        const u32 result = cpu.run_thread(start, arg, stack);
        LOGI("thread: %u ended", tid);
        // Its guest code has ended: the guest CPU (Jits, stack, errno word) is released
        cpu::release_thread();
        if (detached) {  // nobody joins it: its record goes now
            std::lock_guard lk(g_threads_lock);
            g_threads.erase(tid);
            delete t;
        } else {
            t->result = result;  // read by pthread_join after the host thread has ended
        }
    });
    if (detached) host.detach();
    else t->host = std::move(host);
    g_threads[tid] = t;
    c.ret(0);
}
HLE(pthread_join) {
    u32 tid = A(c, 0);
    if (tid == c.thread_id) return c.ret(35);  // EDEADLK
    Thread* t = nullptr;
    {
        // Taken out of the table: a second join (or one racing this) finds nothing
        std::lock_guard lk(g_threads_lock);
        auto it = g_threads.find(tid);
        if (it == g_threads.end()) return c.ret(3);  // ESRCH
        if (it->second->detached) return c.ret(22);  // EINVAL
        t = it->second;
        g_threads.erase(it);
    }
    t->host.join();
    if (A(c, 1)) mem::write<u32>(A(c, 1), t->result);
    delete t;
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
    // pthread_mutexattr_t holds the type (pthread_mutexattr_settype); no attributes: normal
    const gaddr attr = A(c, 1);
    const u32 t = attr ? (mem::read<u32>(attr) & 0xF) : kNormal;
    const u32 type = t <= kErrorCheck ? t : kNormal;
    g_mutexes.reinit(A(c, 0), [type](Mutex& mx, u32) {  // a new life: unlocked, whatever the last one left
        {
            std::lock_guard lk(mx.m);
            mx.held = false;
            mx.owner = std::thread::id();
            mx.depth = 0;
        }
        mx.cv.notify_all();
        mx.type.store(type);
    });
    c.ret(0);
}
HLE(pthread_mutex_destroy) { c.ret(0); }  // the host object is kept: cheap, and safe on reuse
HLE(pthread_mutex_lock) { c.ret(u32(mutex_of(A(c, 0)).lock())); }
HLE(pthread_mutex_unlock) { c.ret(u32(mutex_of(A(c, 0)).unlock())); }

// ---- condition variables ------------------------------------------------------------------------------
HLE(pthread_cond_init) {
    g_conds.reinit(A(c, 0), [](std::condition_variable_any&, u32) {});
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
    MutexLock m{&mutex_of(A(c, 1))};
    cv.wait(m);
    c.ret(0);
}
HLE(pthread_cond_timedwait) {
    auto& cv = g_conds.get(A(c, 0));
    MutexLock m{&mutex_of(A(c, 1))};
    auto r = cv.wait_until(m, to_tp(abs_deadline(A(c, 2))));
    c.ret(r == std::cv_status::timeout ? 110 : 0);  // ETIMEDOUT
}

// ---- semaphores ------------------------------------------------------------------------------------
HLE(sem_init) {
    const u32 value = A(c, 2);
    g_sems.reinit(A(c, 0), [value](Sem& s, u32) {
        std::lock_guard lk(s.m);
        s.count = value;
    });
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
