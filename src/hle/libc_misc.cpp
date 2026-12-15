// PS5_GTALCS - bionic's malloc, math, EABI helpers, time, setjmp, process, locale, sockets and
// the odd syscall.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/hle.h"

#include "core/elf.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>

namespace lcs::hle {

// ---- malloc ------------------------------------------------------------------------------------------
HLE(malloc) { c.ret(mem::heap_alloc(A(c, 0))); }
HLE(calloc) { c.ret(mem::heap_calloc(A(c, 0), A(c, 1))); }
HLE(realloc) { c.ret(mem::heap_realloc(A(c, 0), A(c, 1))); }
HLE(free) { mem::heap_free(A(c, 0)); }

// ---- math (soft-float: a float in one register, a double in a pair) ---------------------------------
#define MATH_F1(n) HLE(n) { c.retf(::n(F(c, 0))); }
#define MATH_D1(n) HLE(n) { c.retd(::n(D(c, 0))); }
MATH_F1(acosf)
MATH_F1(asinf)
MATH_F1(atanf)
MATH_F1(ceilf)
MATH_F1(cosf)
MATH_F1(expf)
MATH_F1(floorf)
MATH_F1(logf)
MATH_F1(sinf)
MATH_F1(tanf)
MATH_D1(acos)
MATH_D1(atan)
MATH_D1(ceil)
MATH_D1(cos)
MATH_D1(floor)
MATH_D1(log)
MATH_D1(sin)
MATH_D1(sqrt)
MATH_D1(tan)
HLE(atan2f) { c.retf(std::atan2(F(c, 0), F(c, 1))); }
HLE(fmodf) { c.retf(std::fmod(F(c, 0), F(c, 1))); }
HLE(powf) { c.retf(std::pow(F(c, 0), F(c, 1))); }
HLE(pow) { c.retd(std::pow(D(c, 0), D(c, 2))); }
HLE(frexp) {
    int e = 0;
    double m = std::frexp(D(c, 0), &e);
    mem::write<s32>(A(c, 2), e);
    c.retd(m);
}
HLE(modf) {
    double ip = 0;
    double f = std::modf(D(c, 0), &ip);
    mem::write<u64>(A(c, 2), bits(ip));
    c.retd(f);
}

// ---- ARM EABI run-time helpers ---------------------------------------------------------------------
HLE(__aeabi_idiv) {
    s32 a = s32(A(c, 0)), b = s32(A(c, 1));
    c.ret(b == 0 ? 0 : (a == INT32_MIN && b == -1) ? u32(a) : u32(a / b));
}
HLE(__aeabi_idivmod) {
    s32 a = s32(A(c, 0)), b = s32(A(c, 1));
    if (b == 0) return c.ret64(0);
    if (a == INT32_MIN && b == -1) return c.ret64(u32(a));
    c.r(0) = u32(a / b);
    c.r(1) = u32(a % b);
}
HLE(__aeabi_uidiv) {
    u32 b = A(c, 1);
    c.ret(b ? A(c, 0) / b : 0);
}
HLE(__aeabi_uidivmod) {
    u32 a = A(c, 0), b = A(c, 1);
    if (!b) return c.ret64(0);
    c.r(0) = a / b;
    c.r(1) = a % b;
}
HLE(__aeabi_uldivmod) {
    u64 a = u64(c.r(0)) | (u64(c.r(1)) << 32), b = u64(c.r(2)) | (u64(c.r(3)) << 32);
    u64 q = b ? a / b : 0, r = b ? a % b : 0;
    c.r(0) = u32(q);
    c.r(1) = u32(q >> 32);
    c.r(2) = u32(r);
    c.r(3) = u32(r >> 32);
}
HLE(__aeabi_d2ulz) {
    double d = D(c, 0);
    c.ret64(d <= 0 || std::isnan(d) ? 0 : d >= 18446744073709551616.0 ? ~0ull : u64(d));
}
HLE(__aeabi_l2f) { c.retf(float(s64(u64(c.r(0)) | (u64(c.r(1)) << 32)))); }
HLE(__aeabi_ul2f) { c.retf(float(u64(c.r(0)) | (u64(c.r(1)) << 32))); }
HLE(__aeabi_ul2d) { c.retd(double(u64(c.r(0)) | (u64(c.r(1)) << 32))); }

// ---- setjmp/longjmp ---------------------------------------------------------------------------------
// jmp_buf (ours; bionic's is opaque to the game): r4-r11, sp, lr, then d8-d15.
HLE(setjmp) {
    gaddr env = A(c, 0);
    for (int i = 4; i <= 11; ++i) mem::write<u32>(env + (i - 4) * 4, c.r(i));
    mem::write<u32>(env + 32, c.r(13));
    mem::write<u32>(env + 36, c.r(14));
    for (int i = 16; i < 32; ++i) mem::write<u32>(env + 40 + (i - 16) * 4, c.ext(i));  // s16-s31 = d8-d15
    c.ret(0);
}
HLE(longjmp) {
    gaddr env = A(c, 0);
    u32 val = A(c, 1);
    for (int i = 4; i <= 11; ++i) c.r(i) = mem::read<u32>(env + (i - 4) * 4);
    c.r(13) = mem::read<u32>(env + 32);
    c.r(14) = mem::read<u32>(env + 36);  // the thunk's "bx lr" returns from setjmp again
    for (int i = 16; i < 32; ++i) c.ext(i) = mem::read<u32>(env + 40 + (i - 16) * 4);
    c.ret(val ? val : 1);
}

// ---- searching ------------------------------------------------------------------------------------
HLE(bsearch) {
    gaddr key = A(c, 0), base = A(c, 1);
    u32 n = A(c, 2), size = A(c, 3);
    gaddr cmp = A(c, 4);
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        gaddr el = base + mid * size;
        s32 r = s32(c.call(cmp, {key, el}));
        if (r == 0) return c.ret(el);
        if (r < 0) hi = mid;
        else lo = mid + 1;
    }
    c.ret(0);
}

// ---- random -------------------------------------------------------------------------------------------
namespace {
std::mutex g_rand_lock;
u64 g_rand48 = 0x1234ABCD330Eull;
}  // namespace
HLE(srand48) {
    std::lock_guard lk(g_rand_lock);
    g_rand48 = (u64(A(c, 0)) << 16) | 0x330E;
}
HLE(lrand48) {
    std::lock_guard lk(g_rand_lock);
    g_rand48 = (g_rand48 * 0x5DEECE66Dull + 0xB) & ((1ull << 48) - 1);
    c.ret(u32(g_rand48 >> 17));
}

// ---- time ----------------------------------------------------------------------------------------------
namespace {
void put_tm(gaddr t, const std::tm& h) {
    s32 v[9] = {h.tm_sec, h.tm_min, h.tm_hour, h.tm_mday, h.tm_mon, h.tm_year, h.tm_wday, h.tm_yday, h.tm_isdst};
    for (int i = 0; i < 9; ++i) mem::write<s32>(t + i * 4, v[i]);
    mem::write<s32>(t + 36, 0);  // tm_gmtoff
    mem::write<u32>(t + 40, 0);  // tm_zone
}
std::tm get_tm(gaddr t) {
    std::tm h{};
    h.tm_sec = mem::read<s32>(t);
    h.tm_min = mem::read<s32>(t + 4);
    h.tm_hour = mem::read<s32>(t + 8);
    h.tm_mday = mem::read<s32>(t + 12);
    h.tm_mon = mem::read<s32>(t + 16);
    h.tm_year = mem::read<s32>(t + 20);
    h.tm_wday = mem::read<s32>(t + 24);
    h.tm_yday = mem::read<s32>(t + 28);
    h.tm_isdst = mem::read<s32>(t + 32);
    return h;
}
}  // namespace

HLE(clock_gettime) {
    // Linux's clock ids: 0 realtime, 5 realtime (coarse), 2 and 3 the process's and the thread's
    // CPU time; the others (1, 4, 6, 7: monotonic, raw, coarse, boot time) monotonic
    clockid_t id = CLOCK_MONOTONIC;
    switch (A(c, 0)) {
    case 0:
    case 5: id = CLOCK_REALTIME; break;
#if defined(CLOCK_PROCESS_CPUTIME_ID) && defined(CLOCK_THREAD_CPUTIME_ID)
    case 2: id = CLOCK_PROCESS_CPUTIME_ID; break;
    case 3: id = CLOCK_THREAD_CPUTIME_ID; break;
#endif
    default: break;
    }
    struct timespec ts;
    ::clock_gettime(id, &ts);
    mem::write<s32>(A(c, 1), s32(ts.tv_sec));
    mem::write<s32>(A(c, 1) + 4, s32(ts.tv_nsec));
    c.ret(0);
}
HLE(gettimeofday) {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
    if (A(c, 0)) {
        mem::write<s32>(A(c, 0), s32(us / 1000000));
        mem::write<s32>(A(c, 0) + 4, s32(us % 1000000));
    }
    c.ret(0);
}
HLE(time) {
    s32 t = s32(std::time(nullptr));
    if (A(c, 0)) mem::write<s32>(A(c, 0), t);
    c.ret(u32(t));
}
HLE(nanosleep) {
    gaddr req = A(c, 0);
    auto d = std::chrono::seconds(mem::read<s32>(req)) + std::chrono::nanoseconds(mem::read<s32>(req + 4));
    std::this_thread::sleep_for(d);
    c.ret(0);
}
// The game's main (render) thread waits for its other threads by polling: usleep(1000) between
// looks (lglSleep(1), in lglRenderQueue::flushCommandsAndResources and the loaders). Each wait then
// ends up to a whole poll late, plus however much the host oversleeps. With fast polling the main
// thread looks every 100 microseconds instead; other threads, and longer sleeps, are unchanged.
namespace {
std::atomic<bool> g_fast_poll{false};
}
void set_fast_poll(bool on) { g_fast_poll = on; }

HLE(usleep) {
    u32 us = A(c, 0);
    if (us > 100 && us <= 2000 && c.thread_id == 1 && g_fast_poll.load(std::memory_order_relaxed)) us = 100;
    std::this_thread::sleep_for(std::chrono::microseconds(us));
    c.ret(0);
}
HLE(gmtime) {
    static thread_local gaddr buf = 0;
    if (!buf) buf = mem::heap_calloc(1, 44);
    std::time_t t = mem::read<s32>(A(c, 0));
    std::tm h{};
    ::gmtime_r(&t, &h);
    put_tm(buf, h);
    c.ret(buf);
}
HLE(mktime) {
    std::tm h = get_tm(A(c, 0));
    std::time_t t = std::mktime(&h);
    put_tm(A(c, 0), h);
    c.ret(u32(s32(t)));
}
HLE(strftime) {
    std::tm h = get_tm(A(c, 3));
    c.ret(u32(std::strftime(P<char>(c, 0), A(c, 1), S(c, 2), &h)));
}
HLE(wcsftime) {
    std::string fmt;
    for (gaddr w = A(c, 2); mem::read<u32>(w); w += 4) fmt += char(mem::read<u32>(w));
    std::tm h = get_tm(A(c, 3));
    char tmp[512];
    size_t n = std::strftime(tmp, sizeof tmp, fmt.c_str(), &h);
    u32 max = A(c, 1);
    if (n + 1 > max) return c.ret(0);
    for (size_t i = 0; i <= n; ++i) mem::write<u32>(A(c, 0) + u32(i) * 4, u8(tmp[i]));
    c.ret(u32(n));
}

// ---- process ---------------------------------------------------------------------------------------
HLE(getpid) { c.ret(1000); }
HLE(abort) {
    LOGE("game: abort() from 0x%08x", c.r(14));
    c.dump("abort");
    log::close();
    std::_Exit(134);
}
HLE(_exit) {
    LOGI("game: _exit(%d)", s32(A(c, 0)));
    log::close();
    std::_Exit(int(A(c, 0)));
}
HLE(__stack_chk_fail) {
    LOGE("game: stack protector tripped (from 0x%08x)", c.r(14));
    c.dump("stack check");
    log::close();
    std::_Exit(134);
}
HLE(__assert2) {
    LOGE("game: assertion failed: %s at %s:%d (%s)", S(c, 3), S(c, 0), s32(A(c, 1)), S(c, 2));
    c.dump("assert");
    log::close();
    std::_Exit(134);
}
HLE(__errno) { c.ret(c.errno_addr); }
HLE(__cxa_atexit) { c.ret(0); }  // nothing runs at exit: the title leaves through the shell
HLE(__cxa_finalize) {}
HLE(sysconf) {
    switch (A(c, 0)) {
    case 0x0006: return c.ret(100);       // _SC_CLK_TCK
    case 0x0027: return c.ret(4096);      // _SC_PAGESIZE
    case 0x0060:                          // _SC_NPROCESSORS_CONF
    case 0x0061: return c.ret(4);         // _SC_NPROCESSORS_ONLN: what a phone of its day had
    default:
        LOGW("libc: sysconf(%u)", A(c, 0));
        return c.ret(u32(-1));
    }
}
HLE(uname) {
    gaddr u = A(c, 0);
    const char* f[6] = {"Linux", "localhost", "3.4.0", "#1 SMP", "armv7l", "localdomain"};
    std::memset(mem::g2h(u), 0, 65 * 6);
    for (int i = 0; i < 6; ++i) std::strncpy(mem::ptr<char>(u + i * 65), f[i], 64);
    c.ret(0);
}
HLE(setlocale) {
    static gaddr cname = mem::data_strdup("C");
    c.ret(cname);
}
HLE(sigaction) { c.ret(0); }
HLE(sigprocmask) { c.ret(0); }

// ---- dynamic linking -------------------------------------------------------------------------------
HLE(dlsym) {
    std::string name = S(c, 1);
    gaddr a = 0;
    for (auto* m : elf::modules())
        if ((a = m->find(name))) break;
    if (!a && hle::has(name)) a = hle::thunk_for(name);
    LOGI("libc: dlsym(%s) -> 0x%08x", name.c_str(), a);
    c.ret(a);
}

// ---- C++ exceptions ---------------------------------------------------------------------------------
// The game's code is built with exceptions but should not throw in normal play. If it does, the
// throw is reported with its call site: unwinding through translated code is not supported yet.
HLE(_Unwind_RaiseException) {
    LOGE("game: a C++ exception was thrown (from 0x%08x); unwinding is not supported", c.r(14));
    c.dump("C++ throw");
    log::close();
    std::_Exit(134);
}
HLE_ALIAS(_Unwind_Resume, _Unwind_RaiseException);
HLE_ALIAS(_Unwind_Resume_or_Rethrow, _Unwind_RaiseException);

// ---- networking: offline ------------------------------------------------------------------------------
// The only network users are Rockstar Social Club and its web views. The title runs offline.
#define NET_FAIL(n) HLE(n) { cpu::set_guest_errno(101); c.ret(u32(-1)); }  // ENETUNREACH
NET_FAIL(socket)
NET_FAIL(connect)
NET_FAIL(bind)
NET_FAIL(listen)
NET_FAIL(accept)
NET_FAIL(send)
NET_FAIL(recv)
NET_FAIL(sendto)
NET_FAIL(recvfrom)
NET_FAIL(setsockopt)
NET_FAIL(shutdown)
HLE(getaddrinfo) { c.ret(u32(-2)); }  // EAI_NONAME... the host is unreachable either way
HLE(inet_pton) { c.ret(0); }
HLE(inet_ntop) { c.ret(0); }

// ---- syscall ---------------------------------------------------------------------------------------
namespace {
std::mutex g_futex_lock;
std::unordered_map<gaddr, std::condition_variable*> g_futex;
std::condition_variable& futex_cv(gaddr a) {
    auto& cv = g_futex[a];
    if (!cv) cv = new std::condition_variable();
    return *cv;
}
}  // namespace

HLE(syscall) {
    u32 n = A(c, 0);
    switch (n) {
    case 224:  // gettid
        return c.ret(c.thread_id);
    case 240: {  // futex(addr, op, val, timeout)
        gaddr addr = A(c, 1);
        u32 op = A(c, 2) & 0x7F, val = A(c, 3);
        gaddr timeout = A(c, 4);
        std::unique_lock lk(g_futex_lock);
        if (op == 0) {  // FUTEX_WAIT
            if (__atomic_load_n(mem::ptr<u32>(addr), __ATOMIC_SEQ_CST) != val) {
                cpu::set_guest_errno(11);
                return c.ret(u32(-1));
            }
            auto& cv = futex_cv(addr);
            if (timeout) {
                auto d = std::chrono::seconds(mem::read<s32>(timeout)) +
                         std::chrono::nanoseconds(mem::read<s32>(timeout + 4));
                if (cv.wait_for(lk, d) == std::cv_status::timeout) {
                    cpu::set_guest_errno(110);
                    return c.ret(u32(-1));
                }
            } else {
                cv.wait(lk);
            }
            return c.ret(0);
        }
        if (op == 1) {  // FUTEX_WAKE
            auto& cv = futex_cv(addr);
            if (val == 1) cv.notify_one();
            else cv.notify_all();
            return c.ret(val);
        }
        LOGW("libc: futex op %u", op);
        return c.ret(u32(-1));
    }
    default:
        LOGW("libc: syscall(%u) is not handled", n);
        cpu::set_guest_errno(38);
        return c.ret(u32(-1));
    }
}

// ---- data objects -----------------------------------------------------------------------------------
void install_misc_data() {
    gaddr guard = mem::data_alloc(4);
    std::random_device rd;
    mem::write<u32>(guard, rd() & 0xFFFFFF00u);  // a zero low byte, as bionic does
    elf::provide_data("__stack_chk_guard", guard);
    gaddr page = mem::data_alloc(4);
    mem::write<u32>(page, 4096);
    elf::provide_data("__page_size", page);
}

}  // namespace lcs::hle
