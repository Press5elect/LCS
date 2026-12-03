// PS5_GTALCS - liblog, libandroid's asset manager, and the vibration library.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/hle.h"

#include "hle/apk.h"

#include <mutex>
#include <unordered_map>
#include <vector>

namespace lcs::hle {

// ---- liblog ---------------------------------------------------------------------------------------------
namespace {
void android_log(int prio, const char* tag, const std::string& msg) {
    std::string m = msg;
    while (!m.empty() && (m.back() == '\n' || m.back() == '\r')) m.pop_back();
    const char* t = tag ? tag : "";
    if (prio >= 6) LOGE("game[%s]: %s", t, m.c_str());       // ERROR, FATAL
    else if (prio == 5) LOGW("game[%s]: %s", t, m.c_str());  // WARN
    else LOGI("game[%s]: %s", t, m.c_str());
}
}  // namespace

HLE(__android_log_print) {
    ArgCursor a(c, 3);
    android_log(int(A(c, 0)), S(c, 1), format(S(c, 2), a));
    c.ret(1);
}
HLE(__android_log_vprint) {
    ArgCursor a(A(c, 3));
    android_log(int(A(c, 0)), S(c, 1), format(S(c, 2), a));
    c.ret(1);
}
HLE(__android_log_write) {
    android_log(int(A(c, 0)), S(c, 1), S(c, 2) ? S(c, 2) : "");
    c.ret(1);
}
HLE(__android_log_assert) {
    ArgCursor a(c, 3);
    LOGE("game[%s]: assertion %s: %s", S(c, 1), S(c, 0) ? S(c, 0) : "", format(S(c, 2), a).c_str());
    c.dump("android assert");
    log::close();
    std::_Exit(134);
}

// ---- AAssetManager: the APK's assets/ folder -------------------------------------------------------------
namespace {
struct Asset {
    std::vector<u8> data;
    u32 pos = 0;
};
std::mutex g_assets_lock;
std::unordered_map<gaddr, Asset> g_assets;  // guest handle -> contents
}  // namespace

HLE(AAssetManager_fromJava) { c.ret(0xA55E7000); }  // any non-null token
HLE(AAssetManager_open) {
    std::string name = std::string("assets/") + S(c, 1);
    Asset a;
    if (!apk::read(name, a.data)) {
        LOGW("asset: %s not found", name.c_str());
        return c.ret(0);
    }
    gaddr h = mem::heap_calloc(1, 16);
    LOGT("asset: %s (%zu bytes)", name.c_str(), a.data.size());
    std::lock_guard lk(g_assets_lock);
    g_assets.emplace(h, std::move(a));
    c.ret(h);
}
HLE(AAsset_close) {
    gaddr h = A(c, 0);
    std::lock_guard lk(g_assets_lock);
    if (g_assets.erase(h)) mem::heap_free(h);
}
HLE(AAsset_getLength) {
    std::lock_guard lk(g_assets_lock);
    auto it = g_assets.find(A(c, 0));
    c.ret(it == g_assets.end() ? 0 : u32(it->second.data.size()));
}
HLE(AAsset_getRemainingLength) {
    std::lock_guard lk(g_assets_lock);
    auto it = g_assets.find(A(c, 0));
    c.ret(it == g_assets.end() ? 0 : u32(it->second.data.size()) - it->second.pos);
}
HLE(AAsset_read) {
    std::lock_guard lk(g_assets_lock);
    auto it = g_assets.find(A(c, 0));
    if (it == g_assets.end()) return c.ret(u32(-1));
    Asset& a = it->second;
    u32 n = std::min<u32>(A(c, 2), u32(a.data.size()) - a.pos);
    std::memcpy(P<u8>(c, 1), a.data.data() + a.pos, n);
    a.pos += n;
    c.ret(n);
}
HLE(AAsset_seek) {
    std::lock_guard lk(g_assets_lock);
    auto it = g_assets.find(A(c, 0));
    if (it == g_assets.end()) return c.ret(u32(-1));
    Asset& a = it->second;
    s64 off = s32(A(c, 1)), base = 0;
    switch (A(c, 2)) {
    case 1: base = a.pos; break;
    case 2: base = s64(a.data.size()); break;
    default: break;
    }
    s64 np = base + off;
    if (np < 0 || np > s64(a.data.size())) return c.ret(u32(-1));
    a.pos = u32(np);
    c.ret(a.pos);
}

// ---- Immersion's vibration library: the pad's rumble takes its place later -------------------------------
HLE(ImmVibeInitialize2) { c.ret(0); }
HLE(ImmVibeTerminate) { c.ret(0); }
HLE(ImmVibeOpenDevice) {
    if (A(c, 1)) mem::write<u32>(A(c, 1), 1);
    c.ret(0);
}
HLE(ImmVibeCloseDevice) { c.ret(0); }
HLE(ImmVibePlayUHLEffect) {
    if (A(c, 2)) mem::write<u32>(A(c, 2), 1);
    c.ret(0);
}
HLE(ImmVibeStopPlayingEffect) { c.ret(0); }
HLE(ImmVibeGetEffectState) {
    if (A(c, 2)) mem::write<u32>(A(c, 2), 0);
    c.ret(0);
}

}  // namespace lcs::hle
