// PS5_GTALCS - the game's EGL and GLES2 calls, carried out on the platform's GL.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/hle.h"

#include "core/gfx.h"
#include "hle/etc1.h"
#include "hle/gles.h"
#include "hle/gl_bindings.h"
#include "hle/gl_fbstatus.h"
#include "hle/gl_msaa.h"

#include "core/stream_stats.h"

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace lcs::gl {

struct Api {
#define GLES_GEN_TABLE
#include "hle/gles_gen.inc"
#undef GLES_GEN_TABLE
    // GLES3 / OES_vertex_array_object
    void (*glGenVertexArrays)(GLsizei, GLuint*);
    void (*glBindVertexArray)(GLuint);
    void (*glDeleteVertexArrays)(GLsizei, const GLuint*);
    GLboolean (*glIsVertexArray)(GLuint);
};
Api api{};

namespace {
std::string g_extensions;  // what the game is told the driver supports
}
float g_aniso = 16.0f, g_aniso_max = 1.0f;  // asked for; what the GPU allows
void set_anisotropy(int level) { g_aniso = float(level); }

bool load() {
    auto get_proc = [](const char* n) { return gfx::get_proc(n); };
#define GLES_GEN_LOAD
#include "hle/gles_gen.inc"
#undef GLES_GEN_LOAD
    if (!api.glGetString || !api.glDrawElements) {
        LOGE("gl: the platform's GL is missing core entry points");
        return false;
    }
    api.glGenVertexArrays = reinterpret_cast<decltype(api.glGenVertexArrays)>(get_proc("glGenVertexArrays"));
    api.glBindVertexArray = reinterpret_cast<decltype(api.glBindVertexArray)>(get_proc("glBindVertexArray"));
    api.glDeleteVertexArrays = reinterpret_cast<decltype(api.glDeleteVertexArrays)>(get_proc("glDeleteVertexArrays"));
    api.glIsVertexArray = reinterpret_cast<decltype(api.glIsVertexArray)>(get_proc("glIsVertexArray"));

    const char* host = reinterpret_cast<const char*>(api.glGetString(GL_EXTENSIONS));
    std::string have = host ? host : "";
    LOGI("gl: %s / %s / %s", api.glGetString(GL_VENDOR), api.glGetString(GL_RENDERER), api.glGetString(GL_VERSION));

    // Only what the HLE carries out faithfully is advertised. S3TC (BCn) is the texture
    // compression the console's GPU decodes natively; ETC1 is decoded on upload (above);
    // PVRTC is not offered.
    auto host_has = [&](const char* e) { return (" " + have + " ").find(std::string(" ") + e + " ") != std::string::npos; };
    std::ostringstream ext;
    if (host_has("GL_EXT_texture_compression_s3tc") || host_has("GL_EXT_texture_compression_dxt1"))
        ext << "GL_EXT_texture_compression_s3tc GL_EXT_texture_compression_dxt1 ";
    ext << "GL_OES_compressed_ETC1_RGB8_texture ";
    if (api.glGenVertexArrays) ext << "GL_OES_vertex_array_object ";
    for (const char* e : {"GL_OES_depth_texture", "GL_OES_texture_float", "GL_OES_texture_half_float",
                          "GL_EXT_texture_filter_anisotropic", "GL_OES_packed_depth_stencil",
                          "GL_OES_depth24", "GL_OES_rgb8_rgba8", "GL_OES_element_index_uint",
                          "GL_OES_standard_derivatives"})
        if (host_has(e)) ext << e << ' ';
    g_extensions = ext.str();
    if (!g_extensions.empty()) g_extensions.pop_back();
    if (host_has("GL_EXT_texture_filter_anisotropic")) api.glGetFloatv(0x84FF, &g_aniso_max);  // MAX_TEXTURE_MAX_ANISOTROPY
    LOGI("gl: anisotropic filtering %.0fx (the GPU allows %.0fx)", g_aniso > g_aniso_max ? g_aniso_max : (g_aniso < 1 ? 1.0f : g_aniso), g_aniso_max);
    lcs::gl_msaa::init(+[](const char* n) -> void* { return reinterpret_cast<void*>(gfx::get_proc(n)); });
    LOGI("gl: advertised to the game: %s", g_extensions.c_str());
    return true;
}

}  // namespace lcs::gl

namespace lcs::hle {

using gl::api;

#define GLES_GEN_HLE
#include "hle/gles_gen.inc"
#undef GLES_GEN_HLE

namespace {

constexpr GLenum kEtc1 = 0x8D64;  // GL_ETC1_RGB8_OES

GLint bound(GLenum binding) {
    return GLint(gl_bindings::bound(binding, [](unsigned b) {
        GLint v = 0;
        api.glGetIntegerv(b, &v);
        return unsigned(v);
    }));
}

}  // namespace

HLE(glGetString) {
    static std::mutex lock;
    static std::unordered_map<u32, gaddr> cache;
    u32 name = A(c, 0);
    std::lock_guard lk(lock);
    if (auto it = cache.find(name); it != cache.end()) return c.ret(it->second);
    std::string s;
    switch (name) {
    case GL_VENDOR: s = "Press5elect"; break;
    case GL_RENDERER: s = "PS5_GTALCS"; break;
    case GL_VERSION: s = "OpenGL ES 2.0"; break;
    case GL_SHADING_LANGUAGE_VERSION: s = "OpenGL ES GLSL ES 1.00"; break;
    case GL_EXTENSIONS: s = gl::extensions(); break;
    default: return c.ret(0);
    }
    gaddr g = mem::data_strdup(s);
    cache[name] = g;
    c.ret(g);
}

HLE(glVertexAttribPointer) {
    gaddr p = A(c, 5);
    const void* ptr = bound(GL_ARRAY_BUFFER_BINDING) ? reinterpret_cast<const void*>(uintptr_t(p)) : mem::g2h(p);
    api.glVertexAttribPointer(A(c, 0), s32(A(c, 1)), A(c, 2), GLboolean(A(c, 3)), s32(A(c, 4)), ptr);
}

HLE(glDrawElements) {
    gaddr p = A(c, 3);
    const void* idx = bound(GL_ELEMENT_ARRAY_BUFFER_BINDING) ? reinterpret_cast<const void*>(uintptr_t(p)) : mem::g2h(p);
    api.glDrawElements(A(c, 0), s32(A(c, 1)), A(c, 2), idx);
}

HLE(glShaderSource) {
    u32 shader = A(c, 0);
    s32 count = s32(A(c, 1));
    gaddr strs = A(c, 2), lens = A(c, 3);
    std::vector<const GLchar*> s(size_t(count > 0 ? count : 0));
    std::vector<GLint> l(s.size());
    for (s32 i = 0; i < count; ++i) {
        s[size_t(i)] = mem::str(mem::read<u32>(strs + u32(i) * 4));
        l[size_t(i)] = lens ? mem::read<s32>(lens + u32(i) * 4) : -1;
    }
    api.glShaderSource(shader, count, s.data(), l.data());
}

HLE(glGetVertexAttribPointerv) { mem::write<u32>(A(c, 2), 0); }

// Anisotropic filtering: the game's textures are mipmapped, filtered as the game asks, and
// with anisotropic filtering added (the player's setting, 16x by default) wherever the game picks a
// mipmapped minification filter. Sharper textures at a glancing angle (roads, walls, the ground
// ahead); nothing else changes. 0 or 1 leaves the game's filtering exactly as it was.
namespace {
bool mipmapped(GLint f) { return f >= GL_NEAREST_MIPMAP_NEAREST && f <= GL_LINEAR_MIPMAP_LINEAR; }
void add_anisotropy(GLenum target, GLenum pname, GLint value) {
    if (pname != GL_TEXTURE_MIN_FILTER || gl::g_aniso <= 1.0f || gl::g_aniso_max <= 1.0f) return;
    api.glTexParameterf(target, 0x84FE, mipmapped(value) ? std::min(gl::g_aniso, gl::g_aniso_max) : 1.0f);  // MAX_ANISOTROPY
}
}  // namespace

HLE(glTexParameteri) {
    GLenum target = A(c, 0), pname = A(c, 1);
    GLint value = s32(A(c, 2));
    if (pname == 0x84FE && gl::g_aniso > 1.0f) return;  // the player's setting stands
    api.glTexParameteri(target, pname, value);
    add_anisotropy(target, pname, value);
}
HLE(glTexParameterf) {
    GLenum target = A(c, 0), pname = A(c, 1);
    float value = F(c, 2);
    if (pname == 0x84FE && gl::g_aniso > 1.0f) return;
    api.glTexParameterf(target, pname, value);
    add_anisotropy(target, pname, GLint(value));
}

// Framebuffers and renderbuffers, followed for MSAA on the game's scene (gl_msaa.h)
HLE(glBindFramebuffer) {
    GLenum target = A(c, 0);
    GLuint fbo = A(c, 1);
    gl_msaa::on_bind_framebuffer(target, fbo);
    gl_fbstatus::on_bind(target, fbo);
    api.glBindFramebuffer(target, fbo);
}
HLE(glBindRenderbuffer) {
    GLenum target = A(c, 0);
    GLuint rb = A(c, 1);
    gl_msaa::on_bind_renderbuffer(target, rb);
    api.glBindRenderbuffer(target, rb);
}
HLE(glFramebufferTexture2D) {
    GLenum target = A(c, 0), attachment = A(c, 1), textarget = A(c, 2);
    GLuint tex = A(c, 3);
    GLint level = s32(A(c, 4));
    gl_fbstatus::on_attach(target, attachment, tex);
    if (!gl_msaa::on_framebuffer_texture2d(target, attachment, textarget, tex, level))
        api.glFramebufferTexture2D(target, attachment, textarget, tex, level);
}
HLE(glFramebufferRenderbuffer) {
    GLenum target = A(c, 0), attachment = A(c, 1), rbtarget = A(c, 2);
    GLuint rb = A(c, 3);
    gl_fbstatus::on_attach(target, attachment, rb);
    if (!gl_msaa::on_framebuffer_renderbuffer(target, attachment, rbtarget, rb))
        api.glFramebufferRenderbuffer(target, attachment, rbtarget, rb);
}
HLE(glRenderbufferStorage) {
    GLenum target = A(c, 0), format = A(c, 1);
    GLsizei w = s32(A(c, 2)), h = s32(A(c, 3));
    gl_fbstatus::on_storage();
    if (!gl_msaa::on_renderbuffer_storage(target, format, w, h)) api.glRenderbufferStorage(target, format, w, h);
}
HLE(glDeleteFramebuffers) {
    GLsizei n = s32(A(c, 0));
    const GLuint* ids = reinterpret_cast<const GLuint*>(mem::g2h(A(c, 1)));
    gl_msaa::on_delete_framebuffers(n, ids);
    gl_fbstatus::on_delete(n, ids);
    api.glDeleteFramebuffers(n, ids);
}
HLE(glDeleteRenderbuffers) {
    GLsizei n = s32(A(c, 0));
    const GLuint* ids = reinterpret_cast<const GLuint*>(mem::g2h(A(c, 1)));
    gl_msaa::on_delete_renderbuffers(n, ids);
    gl_fbstatus::on_storage();
    api.glDeleteRenderbuffers(n, ids);
}
HLE(glCheckFramebufferStatus) {  // answered from the cache when it can be (gl_fbstatus.h)
    c.ret(gl_fbstatus::status(A(c, 0), [](unsigned t) { return unsigned(api.glCheckFramebufferStatus(t)); }));
}

// Compressed textures. The game's textures are ETC1 (its Textures_ETC sets); the console's GPU has
// no ETC decoder, so ETC1 is decoded to RGB8 here, the same on every platform. The decode is
// exact: ETC1 defines one RGB value per pixel. Other formats go to the driver as they are.
HLE(glCompressedTexImage2D) {
    GLenum target = A(c, 0), format = A(c, 2);
    GLint level = s32(A(c, 1)), border = s32(A(c, 5));
    GLsizei w = s32(A(c, 3)), h = s32(A(c, 4)), size = s32(A(c, 6));
    const u8* data = P<const u8>(c, 7);
    {
        static std::mutex lock;
        static std::set<GLenum> seen;
        std::lock_guard lk(lock);
        if (seen.insert(format).second) LOGI("gl: the game uploads compressed format 0x%04x", format);
    }
    if (format == kEtc1) {
        if (w <= 0 || h <= 0 || size_t(size) < etc1::size(w, h) || !data) {
            LOGW("gl: ETC1 upload %dx%d with %d bytes refused", w, h, size);
            return;
        }
        stream_stats::Timer timer(stream_stats::textures(), u64(size));
        thread_local std::vector<u8> rgb;
        rgb.resize(size_t(w) * size_t(h) * 3);
        etc1::decode(data, w, h, rgb.data());
        GLint align = 4;
        align = gl_bindings::unpack_alignment();  // followed: asking glthread would wait for the driver
        api.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        api.glTexImage2D(target, level, GL_RGB, w, h, border, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
        api.glPixelStorei(GL_UNPACK_ALIGNMENT, align);
        return;
    }
    api.glCompressedTexImage2D(target, level, format, w, h, border, size, data);
}

// OES_vertex_array_object, carried out with GLES3's vertex arrays.
HLE(glGenVertexArraysOES) { api.glGenVertexArrays(s32(A(c, 0)), P<GLuint>(c, 1)); }
HLE(glBindVertexArrayOES) {
    gl_bindings::bind_vertex_array(A(c, 0));
    api.glBindVertexArray(A(c, 0));
}
HLE(glDeleteVertexArraysOES) {
    gl_bindings::delete_vertex_arrays(s32(A(c, 0)), P<const GLuint>(c, 1));
    api.glDeleteVertexArrays(s32(A(c, 0)), P<const GLuint>(c, 1));
}
HLE(glPixelStorei) {
    gl_bindings::pixel_store(A(c, 0), s32(A(c, 1)));
    api.glPixelStorei(A(c, 0), s32(A(c, 1)));
}
HLE(glBindBuffer) {
    gl_bindings::bind_buffer(A(c, 0), A(c, 1));
    api.glBindBuffer(A(c, 0), A(c, 1));
}
HLE(glDeleteBuffers) {
    gl_bindings::delete_buffers(s32(A(c, 0)), P<const GLuint>(c, 1));
    api.glDeleteBuffers(s32(A(c, 0)), P<const GLuint>(c, 1));
}
HLE(glIsVertexArrayOES) { c.ret(api.glIsVertexArray(A(c, 0))); }

// ---- EGL: the game makes its own contexts for loading on other threads ------------------------------
namespace {
constexpr u32 kDisplay = 0xE6100001, kConfig = 0xE6100002, kPbuffer = 0xE6100003;
std::mutex g_ctx_lock;
std::unordered_map<u32, gfx::Context> g_contexts;  // guest handle -> platform context
u32 g_next_ctx = 0xE6200000;
thread_local u32 t_current = 0;
}  // namespace

u32 egl_main_context_handle() {
    std::lock_guard lk(g_ctx_lock);
    for (auto& [h, ctx] : g_contexts)
        if (ctx == gfx::main_context()) return h;
    u32 h = ++g_next_ctx;
    g_contexts[h] = gfx::main_context();
    return h;
}

void egl_set_current_main() { t_current = egl_main_context_handle(); }

HLE(eglGetDisplay) { c.ret(kDisplay); }
HLE(eglInitialize) {
    if (A(c, 1)) mem::write<s32>(A(c, 1), 1);
    if (A(c, 2)) mem::write<s32>(A(c, 2), 4);
    c.ret(1);
}
HLE(eglBindAPI) { c.ret(1); }
HLE(eglGetConfigs) {
    if (A(c, 1) && s32(A(c, 2)) > 0) mem::write<u32>(A(c, 1), kConfig);
    if (A(c, 3)) mem::write<s32>(A(c, 3), 1);
    c.ret(1);
}
HLE(eglChooseConfig) {
    if (A(c, 2) && s32(A(c, 3)) > 0) mem::write<u32>(A(c, 2), kConfig);
    if (A(c, 4)) mem::write<s32>(A(c, 4), 1);
    c.ret(1);
}
HLE(eglGetConfigAttrib) {
    s32 v = 0;
    switch (A(c, 2)) {
    case 0x3020: v = 32; break;  // EGL_BUFFER_SIZE
    case 0x3021:                 // EGL_ALPHA_SIZE
    case 0x3022:                 // EGL_BLUE_SIZE
    case 0x3023:                 // EGL_GREEN_SIZE
    case 0x3024: v = 8; break;   // EGL_RED_SIZE
    case 0x3025: v = 24; break;  // EGL_DEPTH_SIZE
    case 0x3026: v = 8; break;   // EGL_STENCIL_SIZE
    case 0x3033: v = 0x5; break; // EGL_SURFACE_TYPE: window | pbuffer
    case 0x3040: v = 0x4; break; // EGL_RENDERABLE_TYPE: ES2
    default: break;
    }
    mem::write<s32>(A(c, 3), v);
    c.ret(1);
}
HLE(eglCreateContext) {
    gfx::Context ctx = gfx::create_shared_context();
    if (!ctx) return c.ret(0);
    std::lock_guard lk(g_ctx_lock);
    u32 h = ++g_next_ctx;
    g_contexts[h] = ctx;
    LOGI("egl: context 0x%08x created (shares with the main one)", h);
    c.ret(h);
}
HLE(eglCreatePbufferSurface) { c.ret(kPbuffer); }
HLE(eglMakeCurrent) {
    u32 h = A(c, 3);
    gfx::Context ctx = nullptr;
    if (h) {
        std::lock_guard lk(g_ctx_lock);
        auto it = g_contexts.find(h);
        if (it == g_contexts.end()) return c.ret(0);
        ctx = it->second;
    }
    bool ok = gfx::make_current(ctx);
    if (ok) t_current = h;
    c.ret(ok ? 1 : 0);
}
HLE(eglGetCurrentContext) { c.ret(t_current); }
HLE(eglQueryContext) {
    if (A(c, 3)) mem::write<s32>(A(c, 3), A(c, 2) == 0x3098 ? 2 : 0);  // EGL_CONTEXT_CLIENT_VERSION
    c.ret(1);
}
HLE(eglGetProcAddress) {
    std::string n = S(c, 0);
    gaddr a = hle::has(n) ? hle::thunk_for(n) : 0;
    LOGI("egl: eglGetProcAddress(%s) -> %s", n.c_str(), a ? "provided" : "not provided");
    c.ret(a);
}

}  // namespace lcs::hle

namespace lcs::gl {
const std::string& extensions() { return g_extensions; }
}  // namespace lcs::gl
