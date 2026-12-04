// PS5_GTALCS - the iOS build's MP3 decoding: the game's calls into its bundled libmpg123 (the "feed"
// interface: the game hands over the file's bytes and reads back 16-bit samples) answered by a native
// libmpg123 of our own, so the game's ARM copy never runs under Dynarmic. On the console that ARM
// decode took about a sixth of the time of the long frames (frame-samples.txt, 1bdef7f).
// Arguments follow the arm64 Apple ABI: integers and pointers in x0-x7, the double of mpg123_param in d0.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/hle64.h"

#include <mpg123.h>

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace lcs::ios::hle {

namespace {
using i32 = std::int32_t;
using i64 = std::int64_t;
std::mutex g_mu;
std::unordered_map<u64, mpg123_handle*> g_handles;  // the guest's handle (a small guest block) -> ours

mpg123_handle* H(Cpu64& c) {
    std::lock_guard lk(g_mu);
    auto it = g_handles.find(c.x(0));
    return it == g_handles.end() ? nullptr : it->second;
}
template <class T> T* P(Cpu64& c, int i) { return c.x(i) ? static_cast<T*>(mem::g2h(to_g(c.x(i)))) : nullptr; }
u64 R(int v) { return u64(i64(v)); }  // an int result, sign-extended as the guest reads w0/x0
}  // namespace

HLE(_mpg123_init) {
    static bool logged = false;
    if (!logged) LOGI("audio: MP3 decoding by the title's own libmpg123 %s", mpg123_distversion(nullptr, nullptr, nullptr));
    logged = true;
    c.ret(R(MPG123_OK));
}

HLE(_mpg123_new) {
    int err = MPG123_OK;
    mpg123_handle* mh = mpg123_new(nullptr, &err);  // the game's decoder name means its ARM build's
    if (int* e = P<int>(c, 1)) *e = err;
    if (!mh) return c.ret(0);
    const gaddr g = mem::heap_alloc(16);
    std::lock_guard lk(g_mu);
    g_handles[g] = mh;
    c.ret(g);
}

HLE(_mpg123_delete) {
    mpg123_handle* mh = nullptr;
    {
        std::lock_guard lk(g_mu);
        auto it = g_handles.find(c.x(0));
        if (it == g_handles.end()) return;
        mh = it->second;
        g_handles.erase(it);
    }
    mpg123_delete(mh);
    mem::heap_free(gaddr(c.x(0)));
}

HLE(_mpg123_param) {
    mpg123_handle* mh = H(c);
    if (!mh) return c.ret(R(MPG123_BAD_HANDLE));
    const int type = int(u32(c.x(1)));
    const long value = long(c.x(2));
    const double fvalue = c.d(0);
    static int logged = 0;
    if (logged++ < 8) LOGI("audio: mpg123_param %d %ld %g", type, value, fvalue);
    c.ret(R(mpg123_param(mh, mpg123_parms(type), value, fvalue)));
}

HLE(_mpg123_format_all) {
    mpg123_handle* mh = H(c);
    c.ret(R(mh ? mpg123_format_all(mh) : MPG123_BAD_HANDLE));
}

HLE(_mpg123_open_feed) {
    mpg123_handle* mh = H(c);
    c.ret(R(mh ? mpg123_open_feed(mh) : MPG123_BAD_HANDLE));
}

HLE(_mpg123_feed) {
    mpg123_handle* mh = H(c);
    if (!mh) return c.ret(R(MPG123_BAD_HANDLE));
    c.ret(R(mpg123_feed(mh, P<const unsigned char>(c, 1), size_t(c.x(2)))));
}

HLE(_mpg123_read) {
    mpg123_handle* mh = H(c);
    size_t done = 0;
    const int r = mh ? mpg123_read(mh, P<unsigned char>(c, 1), size_t(c.x(2)), &done) : MPG123_BAD_HANDLE;
    if (u64* d = P<u64>(c, 3)) *d = done;
    c.ret(R(r));
}

HLE(_mpg123_feedseek) {
    mpg123_handle* mh = H(c);
    off_t in_off = 0;
    const off_t r = mh ? mpg123_feedseek(mh, off_t(i64(c.x(1))), int(u32(c.x(2))), &in_off) : MPG123_BAD_HANDLE;
    if (i64* o = P<i64>(c, 3)) *o = i64(in_off);
    c.ret(u64(i64(r)));
}

HLE(_mpg123_getformat) {
    mpg123_handle* mh = H(c);
    long rate = 0;
    int ch = 0, enc = 0;
    const int r = mh ? mpg123_getformat(mh, &rate, &ch, &enc) : MPG123_BAD_HANDLE;
    if (i64* p = P<i64>(c, 1)) *p = rate;  // long is 64-bit on Darwin arm64
    if (i32* p = P<i32>(c, 2)) *p = ch;
    if (i32* p = P<i32>(c, 3)) *p = enc;
    c.ret(R(r));
}

// struct mpg123_frameinfo on Darwin arm64: ints and enums of 4 bytes, rate a long of 8 at offset 8
HLE(_mpg123_info) {
    mpg123_handle* mh = H(c);
    mpg123_frameinfo fi{};
    const int r = mh ? mpg123_info(mh, &fi) : MPG123_BAD_HANDLE;
    if (u8* g = P<u8>(c, 1); g && r == MPG123_OK) {
        auto put32 = [g](int off, i32 v) { std::memcpy(g + off, &v, 4); };
        const i64 rate = fi.rate;
        put32(0, fi.version);
        put32(4, fi.layer);
        std::memcpy(g + 8, &rate, 8);
        put32(16, fi.mode);
        put32(20, fi.mode_ext);
        put32(24, fi.framesize);
        put32(28, fi.flags);
        put32(32, fi.emphasis);
        put32(36, fi.bitrate);
        put32(40, fi.abr_rate);
        put32(44, fi.vbr);
    }
    c.ret(R(r));
}

HLE(_mpg123_outblock) {
    mpg123_handle* mh = H(c);
    c.ret(mh ? u64(mpg123_outblock(mh)) : 0);
}

}  // namespace lcs::ios::hle
