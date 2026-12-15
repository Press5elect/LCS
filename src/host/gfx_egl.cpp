// PS5_GTALCS - the PC test build's graphics: Mesa through EGL, off screen (no window needed).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/gfx.h"

#include "core/log.h"
#include "gfx/options_draw.h"
#include "gfx/smaa.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

#include <mutex>

namespace lcs::gfx {

namespace {
EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLConfig g_cfg = nullptr;
EGLContext g_main = EGL_NO_CONTEXT;
EGLSurface g_surface = EGL_NO_SURFACE;
int g_w = 0, g_h = 0;
std::mutex g_lock;
}  // namespace

bool init(int w, int h) {
    g_w = w;
    g_h = h;
    auto get_platform_display =
        reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (get_platform_display) g_dpy = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    if (g_dpy == EGL_NO_DISPLAY) g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0;
    if (!eglInitialize(g_dpy, &major, &minor)) {
        LOGE("gfx: eglInitialize failed (0x%x)", eglGetError());
        return false;
    }
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint attribs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                              EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                              EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(g_dpy, attribs, &g_cfg, 1, &n) || n < 1) {
        LOGE("gfx: no EGL config with a pbuffer, RGBA8 and depth/stencil");
        return false;
    }
    const EGLint ctx_attribs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
    g_main = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, ctx_attribs);
    const EGLint pb[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE};
    g_surface = eglCreatePbufferSurface(g_dpy, g_cfg, pb);
    if (g_main == EGL_NO_CONTEXT || g_surface == EGL_NO_SURFACE || !eglMakeCurrent(g_dpy, g_surface, g_surface, g_main)) {
        LOGE("gfx: could not create the main context (0x%x)", eglGetError());
        return false;
    }
    LOGI("gfx: EGL %d.%d off screen, %dx%d", major, minor, w, h);
    return true;
}

void shutdown() {
    if (g_dpy != EGL_NO_DISPLAY) eglTerminate(g_dpy);
    g_dpy = EGL_NO_DISPLAY;
}

int width() { return g_w; }
int height() { return g_h; }
Context main_context() { return g_main; }

Context create_shared_context() {
    std::lock_guard lk(g_lock);
    const EGLint ctx_attribs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
    EGLContext c = eglCreateContext(g_dpy, g_cfg, g_main, ctx_attribs);
    return c == EGL_NO_CONTEXT ? nullptr : c;
}

bool make_current(Context ctx) {
    if (!ctx) return eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    // Every context draws to the one off-screen surface; only the main one presents.
    return eglMakeCurrent(g_dpy, g_surface, g_surface, static_cast<EGLContext>(ctx));
}

void* get_proc(const char* name) { return reinterpret_cast<void*>(eglGetProcAddress(name)); }

void present() {
    smaa::apply(g_w, g_h, get_proc);
    options_draw::draw(g_w, g_h, get_proc);  // over the smoothed frame: its text stays sharp
    eglSwapBuffers(g_dpy, g_surface);
}

bool read_frame(std::vector<std::uint8_t>& rgba) {
    rgba.resize(size_t(g_w) * g_h * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glReadPixels(0, 0, g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    // GL's rows start at the bottom.
    std::vector<std::uint8_t> row(size_t(g_w) * 4);
    for (int y = 0; y < g_h / 2; ++y) {
        auto* a = rgba.data() + size_t(y) * g_w * 4;
        auto* b = rgba.data() + size_t(g_h - 1 - y) * g_w * 4;
        std::copy(a, a + row.size(), row.data());
        std::copy(b, b + row.size(), a);
        std::copy(row.data(), row.data() + row.size(), b);
    }
    return true;
}

bool swap_times(SwapTimes&) { return false; }
bool enable_glthread() { return false; }

// one renderer here
void select_backend(Backend) {}
Backend backend() { return Backend::zink; }

}  // namespace lcs::gfx
