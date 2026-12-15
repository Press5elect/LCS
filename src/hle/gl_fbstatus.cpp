// PS5_GTALCS - glCheckFramebufferStatus answered without stalling the driver (see gl_fbstatus.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/gl_fbstatus.h"

#include "core/log.h"

#include <cstdint>
#include <map>
#include <mutex>

namespace lcs::gl_fbstatus {

namespace {

constexpr unsigned kFramebuffer = 0x8D40, kComplete = 0x8CD5;

struct Fb {
    std::map<unsigned, unsigned> attached;  // attachment point -> object
    std::uint64_t complete_at = 0;          // the storage generation it was found complete in; 0: not known
};

// Framebuffer objects belong to a context, and each thread of the game has its own context current
// (the loaders' shared contexts): the binding and the framebuffers are followed per thread.
// Renderbuffers are shared between the contexts, so a storage change counts for every thread.
std::mutex g_lock;
thread_local unsigned g_bound = 0;          // this thread's GL_FRAMEBUFFER binding
std::uint64_t g_generation = 1;             // bumped when any renderbuffer's storage changes
thread_local std::map<unsigned, Fb> g_fbs;  // this thread's framebuffers
std::uint64_t g_answered = 0, g_asked = 0;

}  // namespace

void on_bind(unsigned target, unsigned fbo) {
    if (target != kFramebuffer) return;  // the game is GLES2: GL_FRAMEBUFFER only
    std::lock_guard lk(g_lock);
    g_bound = fbo;
}

void on_attach(unsigned target, unsigned attachment, unsigned name) {
    std::lock_guard lk(g_lock);
    if (target != kFramebuffer) {  // not followed: nothing cached stays trusted
        g_fbs.clear();
        return;
    }
    Fb& fb = g_fbs[g_bound];
    auto it = fb.attached.find(attachment);
    const unsigned old = it == fb.attached.end() ? 0 : it->second;
    if (old == name) return;  // the game re-attaches the same objects at every bind
    fb.attached[attachment] = name;
    fb.complete_at = 0;
}

void on_storage() {
    std::lock_guard lk(g_lock);
    ++g_generation;
}

void on_delete(int n, const unsigned* fbos) {
    if (!fbos) return;
    std::lock_guard lk(g_lock);
    for (int i = 0; i < n; ++i) g_fbs.erase(fbos[i]);
}

unsigned status(unsigned target, unsigned (*check)(unsigned)) {
    unsigned fbo;
    {
        std::lock_guard lk(g_lock);
        fbo = g_bound;
        auto it = g_fbs.find(fbo);
        if (target == kFramebuffer && it != g_fbs.end() && it->second.complete_at == g_generation) {
            if (++g_answered == 1)
                LOGI("gl: framebuffer status answered without waiting for the driver (framebuffer %u)", fbo);
            return kComplete;
        }
    }
    const unsigned s = check(target);
    std::lock_guard lk(g_lock);
    ++g_asked;
    if (target == kFramebuffer && s == kComplete && fbo == g_bound) g_fbs[fbo].complete_at = g_generation;
    return s;
}

}  // namespace lcs::gl_fbstatus
