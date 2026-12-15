// PS5_GTALCS - graphics through ps5gl: OpenGL ES on Zink, on Vulkan. On the console Vulkan is
// RADV linked into the title and the surface is the display (VK_KHR_display); on the PC it is
// the system's Vulkan and a headless surface, the same code path short of the display.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/gfx_backends.h"

#include "core/log.h"
#include "gfx/options_draw.h"
#include "gfx/smaa.h"

#include <ps5gl.h>

#include <GLES3/gl3.h>

#include <algorithm>
#include <mutex>

#if defined(__PROSPERO__)
extern "C" void* vk_icdGetInstanceProcAddr(void* instance, const char* name);
#endif

namespace lcs::gfx::zink {

namespace {
ps5gl_surface* g_surface = nullptr;
ps5gl_context* g_main = nullptr;
int g_w = 0, g_h = 0;
std::mutex g_lock;
PFNGLREADPIXELSPROC g_read_pixels = nullptr;
PFNGLBINDFRAMEBUFFERPROC g_bind_framebuffer = nullptr;
}  // namespace

bool init(int w, int h) {
#if defined(__PROSPERO__)
    void* gipa = reinterpret_cast<void*>(&vk_icdGetInstanceProcAddr);
    // The display mode nearest 60 Hz: the game was made for 30 and 60 frames a second.
    const ps5gl_surface_desc desc{PS5GL_SURFACE_DISPLAY, unsigned(w), unsigned(h), 60000, 1};
#else
    void* gipa = nullptr;
    const ps5gl_surface_desc desc{PS5GL_SURFACE_HEADLESS, unsigned(w), unsigned(h), 0, 0};
#endif
    if (!ps5gl_init(gipa)) {
        LOGE("gfx: ps5gl could not start (no Vulkan device for Zink)");
        return false;
    }
    g_surface = ps5gl_create_surface(&desc);
    g_main = ps5gl_create_context(3, 0, nullptr);
    if (!g_surface || !g_main || !ps5gl_make_current(g_main, g_surface)) {
        LOGE("gfx: could not create the main context and surface");
        return false;
    }
    unsigned sw = 0, sh = 0;
    ps5gl_surface_size(g_surface, &sw, &sh);
    g_w = int(sw);
    g_h = int(sh);
    g_read_pixels = reinterpret_cast<PFNGLREADPIXELSPROC>(ps5gl_get_proc_address("glReadPixels"));
    g_bind_framebuffer = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(ps5gl_get_proc_address("glBindFramebuffer"));
    LOGI("gfx: ps5gl (OpenGL ES on Zink on Vulkan), %dx%d", g_w, g_h);
    LOGI("gfx: Zink pipelines: %s", ps5gl_pipeline_mode());
    return true;
}

void shutdown() {
    ps5gl_make_current(nullptr, nullptr);
    ps5gl_destroy_context(g_main);
    ps5gl_destroy_surface(g_surface);
    ps5gl_shutdown();
    g_main = nullptr;
    g_surface = nullptr;
}

int width() { return g_w; }
int height() { return g_h; }
Context main_context() { return g_main; }

Context create_shared_context() {
    std::lock_guard lk(g_lock);
    return ps5gl_create_context(3, 0, g_main);
}

bool make_current(Context ctx) {
    if (!ctx) return ps5gl_make_current(nullptr, nullptr);
    // Every context draws to the one surface; only the main one presents.
    return ps5gl_make_current(static_cast<ps5gl_context*>(ctx), g_surface);
}

void* get_proc(const char* name) { return ps5gl_get_proc_address(name); }

void present() {
    smaa::apply(g_w, g_h, get_proc);
    options_draw::draw(g_w, g_h, get_proc);  // over the smoothed frame: its text stays sharp
    if (!ps5gl_swap_buffers(g_surface)) LOGW("gfx: present failed");
}

bool read_frame(std::vector<std::uint8_t>& rgba) {
    if (!g_read_pixels || !g_bind_framebuffer) return false;
    rgba.resize(size_t(g_w) * g_h * 4);
    g_bind_framebuffer(GL_FRAMEBUFFER, 0);
    g_read_pixels(0, 0, g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    std::vector<std::uint8_t> row(size_t(g_w) * 4);
    for (int y = 0; y < g_h / 2; ++y) {  // GL's rows start at the bottom
        auto* a = rgba.data() + size_t(y) * g_w * 4;
        auto* b = rgba.data() + size_t(g_h - 1 - y) * g_w * 4;
        std::copy(a, a + row.size(), row.data());
        std::copy(b, b + row.size(), a);
        std::copy(row.data(), row.data() + row.size(), b);
    }
    return true;
}

bool swap_times(SwapTimes& t) {
    ps5gl_swap_times st{};
    ps5gl_last_swap_times(g_surface, &st);
    t.flush_ms = st.flush_ns / 1e6;
    t.gpu_ms = st.gpu_wait_ns / 1e6;
    t.present_ms = st.present_ns / 1e6;
    return true;
}

bool enable_glthread() { return ps5gl_enable_glthread(g_main); }

}  // namespace lcs::gfx::zink
