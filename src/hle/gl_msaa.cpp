// PS5_GTALCS - MSAA for the game's 3D scene (see gl_msaa.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/gl_msaa.h"
#include "hle/gl_fbstatus.h"

#include "core/log.h"

#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace lcs::gl_msaa {

namespace {

struct Api {
    PFNGLBINDFRAMEBUFFERPROC bind_fb = nullptr;
    PFNGLBINDRENDERBUFFERPROC bind_rb = nullptr;
    PFNGLFRAMEBUFFERTEXTURE2DPROC fb_tex = nullptr;
    PFNGLFRAMEBUFFERRENDERBUFFERPROC fb_rb = nullptr;
    PFNGLRENDERBUFFERSTORAGEPROC rb_storage = nullptr;
    PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC fb_tex_ms = nullptr;
    PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC rb_storage_ms = nullptr;
    PFNGLGETINTEGERVPROC get_integerv = nullptr;
    PFNGLBINDTEXTUREPROC bind_tex = nullptr;
    PFNGLGETTEXLEVELPARAMETERIVPROC tex_level_param = nullptr;
} api;

struct Renderbuffer {
    GLenum format = 0;
    int w = 0, h = 0;
    bool ms = false;  // stored multisampled
};
struct Framebuffer {
    GLuint color_tex = 0;  // the colour attachment, when it is a texture
    GLenum textarget = 0;
    int level = 0;
    std::map<GLenum, GLuint> rbs;  // attachment point -> the renderbuffer attached there
    bool ms = false;               // its colour texture attached multisampled
};

std::mutex g_lock;
int g_samples = 0;
long g_min_area = 0;  // a fifth of the screen
// Framebuffers belong to a context and each of the game's threads has its own current: the
// bindings and the framebuffers are followed per thread. Renderbuffers are shared between the
// contexts, so they are followed for all.
thread_local GLuint g_fbo = 0, g_rb = 0;  // this thread's bindings
std::map<GLuint, Renderbuffer> g_rbs;
thread_local std::map<GLuint, Framebuffer> g_fbs;

// The size of a texture's level 0 (binds it for the query, then puts the game's binding back)
bool texture_size(GLenum textarget, GLuint tex, int& w, int& h) {
    if (!api.tex_level_param || textarget != GL_TEXTURE_2D) return false;
    GLint old = 0;
    api.get_integerv(GL_TEXTURE_BINDING_2D, &old);
    api.bind_tex(GL_TEXTURE_2D, tex);
    api.tex_level_param(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    api.tex_level_param(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
    api.bind_tex(GL_TEXTURE_2D, GLuint(old));
    return w > 0 && h > 0;
}

// Re-stores a renderbuffer multisampled (its contents are the game's to draw again)
void make_rb_ms(GLuint rb, Renderbuffer& r) {
    if (r.ms || !r.w || !r.h) return;
    r.ms = true;
    api.bind_rb(GL_RENDERBUFFER, rb);
    api.rb_storage_ms(GL_RENDERBUFFER, g_samples, r.format, r.w, r.h);
    api.bind_rb(GL_RENDERBUFFER, g_rb);
    gl_fbstatus::on_storage();
}

// The current framebuffer, made multisampled: its colour texture and its renderbuffers
void make_fb_ms(GLuint fbo, Framebuffer& fb, GLenum target) {
    if (!fb.ms) {
        fb.ms = true;
        api.fb_tex_ms(target, GL_COLOR_ATTACHMENT0, fb.textarget, fb.color_tex, fb.level, g_samples);
        static std::set<GLuint> logged;
        if (logged.insert(fbo).second) LOGI("gl: MSAA %dx on the game's framebuffer %u", g_samples, fbo);
    }
    for (const auto& [attachment, rb] : fb.rbs) make_rb_ms(rb, g_rbs[rb]);
}

bool large(GLenum textarget, GLuint tex) {
    int w = 0, h = 0;
    return texture_size(textarget, tex, w, h) && long(w) * h >= g_min_area;
}

}  // namespace

namespace {
int g_requested = 0, g_screen_w = 0, g_screen_h = 0;
}

void request(int samples, int screen_w, int screen_h) {
    g_requested = samples;
    g_screen_w = screen_w;
    g_screen_h = screen_h;
}

void init(void* (*get_proc)(const char*)) {
    std::lock_guard lk(g_lock);
    g_samples = 0;
    const int samples = g_requested;
    if (samples < 2) {
        LOGI("gl: MSAA off");
        return;
    }
    api.bind_fb = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(get_proc("glBindFramebuffer"));
    api.bind_rb = reinterpret_cast<PFNGLBINDRENDERBUFFERPROC>(get_proc("glBindRenderbuffer"));
    api.fb_tex = reinterpret_cast<PFNGLFRAMEBUFFERTEXTURE2DPROC>(get_proc("glFramebufferTexture2D"));
    api.fb_rb = reinterpret_cast<PFNGLFRAMEBUFFERRENDERBUFFERPROC>(get_proc("glFramebufferRenderbuffer"));
    api.rb_storage = reinterpret_cast<PFNGLRENDERBUFFERSTORAGEPROC>(get_proc("glRenderbufferStorage"));
    api.fb_tex_ms = reinterpret_cast<PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC>(get_proc("glFramebufferTexture2DMultisampleEXT"));
    api.rb_storage_ms = reinterpret_cast<PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC>(get_proc("glRenderbufferStorageMultisampleEXT"));
    api.get_integerv = reinterpret_cast<PFNGLGETINTEGERVPROC>(get_proc("glGetIntegerv"));
    api.bind_tex = reinterpret_cast<PFNGLBINDTEXTUREPROC>(get_proc("glBindTexture"));
    api.tex_level_param = reinterpret_cast<PFNGLGETTEXLEVELPARAMETERIVPROC>(get_proc("glGetTexLevelParameteriv"));
    auto get_string = reinterpret_cast<PFNGLGETSTRINGPROC>(get_proc("glGetString"));
    const char* ext = get_string ? reinterpret_cast<const char*>(get_string(GL_EXTENSIONS)) : nullptr;
    if (!ext || !std::strstr(ext, "GL_EXT_multisampled_render_to_texture") || !api.fb_tex_ms || !api.rb_storage_ms ||
        !api.tex_level_param || !api.get_integerv || !api.bind_tex) {
        LOGW("gl: MSAA off: the driver has no EXT_multisampled_render_to_texture");
        return;
    }
    GLint max = 0;
    api.get_integerv(GL_MAX_SAMPLES_EXT, &max);
    g_samples = std::min(samples, int(max));
    if (g_samples < 2) {
        g_samples = 0;
        LOGW("gl: MSAA off: the driver allows %d samples", int(max));
        return;
    }
    g_min_area = long(g_screen_w) * g_screen_h / 5;
    LOGI("gl: MSAA %dx on the game's 3D scene (the driver allows %d)", g_samples, int(max));
}

int samples() { return g_samples; }

void on_bind_framebuffer(unsigned, unsigned fbo) {
    if (!g_samples) return;
    std::lock_guard lk(g_lock);
    g_fbo = fbo;
}

void on_bind_renderbuffer(unsigned, unsigned rb) {
    if (!g_samples) return;
    std::lock_guard lk(g_lock);
    g_rb = rb;
}

bool on_framebuffer_texture2d(unsigned target, unsigned attachment, unsigned textarget, unsigned tex, int level) {
    if (!g_samples || !g_fbo) return false;
    std::lock_guard lk(g_lock);
    if (attachment != GL_COLOR_ATTACHMENT0) {  // a texture there: no renderbuffer there any more
        if (auto it = g_fbs.find(g_fbo); it != g_fbs.end()) it->second.rbs.erase(attachment);
        return false;
    }
    Framebuffer& fb = g_fbs[g_fbo];
    fb.color_tex = tex;
    fb.textarget = textarget;
    fb.level = level;
    fb.ms = false;
    bool has_ms_rb = false;
    for (const auto& [attachment, rb] : fb.rbs) has_ms_rb = has_ms_rb || g_rbs[rb].ms;
    if (tex && level == 0 && (large(textarget, tex) || has_ms_rb)) {
        make_fb_ms(g_fbo, fb, target);
        return true;
    }
    return false;
}

bool on_framebuffer_renderbuffer(unsigned target, unsigned attachment, unsigned rbtarget, unsigned rb) {
    if (!g_samples || !g_fbo) return false;
    std::lock_guard lk(g_lock);
    Framebuffer& fb = g_fbs[g_fbo];
    // the game re-attaches the same renderbuffer at every bind: nothing to change then. A detach
    // or another renderbuffer in its place leaves the old one out of this framebuffer.
    if (rb) fb.rbs[attachment] = rb;
    else fb.rbs.erase(attachment);
    api.fb_rb(target, attachment, rbtarget, rb);
    if (!rb) return true;
    Renderbuffer& r = g_rbs[rb];
    if (fb.ms) {
        make_rb_ms(rb, r);
    } else if (r.ms && fb.color_tex) {
        make_fb_ms(g_fbo, fb, target);  // a multisampled renderbuffer needs a multisampled colour beside it
    }
    return true;
}

bool on_renderbuffer_storage(unsigned target, unsigned internalformat, int w, int h) {
    if (!g_samples || !g_rb) return false;
    std::lock_guard lk(g_lock);
    Renderbuffer& r = g_rbs[g_rb];
    r.format = internalformat;
    r.w = w;
    r.h = h;
    if (!r.ms) return false;
    api.rb_storage_ms(target, g_samples, internalformat, w, h);
    return true;
}

void on_delete_framebuffers(int n, const unsigned* fbos) {
    if (!g_samples || !fbos) return;
    std::lock_guard lk(g_lock);
    for (int i = 0; i < n; ++i) {
        g_fbs.erase(fbos[i]);
        if (fbos[i] == g_fbo) g_fbo = 0;
    }
}

void on_delete_renderbuffers(int n, const unsigned* rbs) {
    if (!g_samples || !rbs) return;
    std::lock_guard lk(g_lock);
    for (int i = 0; i < n; ++i) {
        g_rbs.erase(rbs[i]);
        for (auto& [id, fb] : g_fbs)
            for (auto it = fb.rbs.begin(); it != fb.rbs.end();)
                it = it->second == rbs[i] ? fb.rbs.erase(it) : std::next(it);
        if (rbs[i] == g_rb) g_rb = 0;
    }
}

}  // namespace lcs::gl_msaa
