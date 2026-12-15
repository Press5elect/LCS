// PS5_GTALCS - the iOS build's OpenGL ES 2 calls (arm64 Apple ABI), carried out on the platform's
// GL. The plain entry points are generated (tools/gen-gles.py, GLES_GEN_HLE64); these are the
// ones that need more: strings returned into guest memory, client-side arrays, guest pointer
// arrays, compressed textures, the OES/EXT extensions the game uses (vertex array objects, buffer
// mapping).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/gles64.h"

#include "core/stream_stats.h"

#include "core/gfx.h"
#include "hle/etc1.h"
#include "ios/hle64.h"
#include "ios/pvrtc.h"
#include "hle/gl_bindings.h"
#include "hle/gl_fbstatus.h"
#include "hle/gl_msaa.h"

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace lcs::ios::gl {

struct Api {
#define GLES_GEN_TABLE
#include "hle/gles_gen.inc"
#undef GLES_GEN_TABLE
    void (*glGenVertexArrays)(GLsizei, GLuint*);
    void (*glBindVertexArray)(GLuint);
    void (*glDeleteVertexArrays)(GLsizei, const GLuint*);
};
Api api{};

namespace {
std::string g_extensions;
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

    const char* host = reinterpret_cast<const char*>(api.glGetString(GL_EXTENSIONS));
    std::string have = host ? host : "";
    LOGI("gl: %s / %s / %s", api.glGetString(GL_VENDOR), api.glGetString(GL_RENDERER), api.glGetString(GL_VERSION));
    auto host_has = [&](const char* e) { return (" " + have + " ").find(std::string(" ") + e + " ") != std::string::npos; };

    // What the game is told: only what is carried out faithfully. PVRTC is decoded on upload
    // (pvrtc.cpp), so the game keeps its own PVR texture sets, as on an iPhone.
    std::ostringstream ext;
    ext << "GL_IMG_texture_compression_pvrtc GL_OES_mapbuffer GL_EXT_map_buffer_range ";
    if (api.glGenVertexArrays) ext << "GL_OES_vertex_array_object ";
    for (const char* e : {"GL_OES_depth_texture", "GL_OES_texture_float", "GL_OES_texture_half_float",
                          "GL_EXT_texture_filter_anisotropic", "GL_OES_packed_depth_stencil",
                          "GL_OES_depth24", "GL_OES_rgb8_rgba8", "GL_OES_element_index_uint",
                          "GL_OES_standard_derivatives"})
        if (host_has(e)) ext << e << ' ';
    g_extensions = ext.str();
    g_extensions.pop_back();
    LOGI("gl: advertised to the game: %s", g_extensions.c_str());
    if (host_has("GL_EXT_texture_filter_anisotropic")) api.glGetFloatv(0x84FF, &g_aniso_max);  // MAX_TEXTURE_MAX_ANISOTROPY
    LOGI("gl: anisotropic filtering %.0fx (the GPU allows %.0fx)", g_aniso > g_aniso_max ? g_aniso_max : (g_aniso < 1 ? 1.0f : g_aniso), g_aniso_max);
    lcs::gl_msaa::init(+[](const char* n) -> void* { return reinterpret_cast<void*>(gfx::get_proc(n)); });
    return true;
}

}  // namespace lcs::ios::gl

namespace lcs::ios::hle {

using gl::api;

#define GLES_GEN_HLE64
#include "hle/gles_gen.inc"
#undef GLES_GEN_HLE64

namespace {

GLint bound(GLenum binding) {
    return GLint(gl_bindings::bound(binding, [](unsigned b) {
        GLint v = 0;
        api.glGetIntegerv(b, &v);
        return unsigned(v);
    }));
}
GLenum binding_of(GLenum target) {
    return target == GL_ELEMENT_ARRAY_BUFFER ? GL_ELEMENT_ARRAY_BUFFER_BINDING : GL_ARRAY_BUFFER_BINDING;
}
const void* gptr(u64 v) { return mem::g2h(to_g(v)); }

// Buffer mapping (OES_mapbuffer, EXT_map_buffer_range): the game writes through a guest pointer,
// so a mapping is a guest copy of the buffer, written to the GL buffer when flushed or unmapped.
struct Shadow {
    u64 size = 0;    // the buffer's size (glBufferData)
    gaddr copy = 0;  // guest memory of `size` bytes, made at the first map
    u32 cap = 0;
    bool mapped = false, explicit_flush = false;
    bool valid = false;  // `copy` holds the buffer's contents (kept so by BufferData and BufferSubData)
    u64 map_offset = 0, map_length = 0;
};
std::mutex g_buf_lock;
std::unordered_map<GLuint, Shadow> g_bufs;

Shadow* shadow_for(GLenum target) {
    GLuint name = GLuint(bound(binding_of(target)));
    if (!name) return nullptr;
    return &g_bufs[name];
}

gaddr map(Cpu64& c, GLenum target, u64 offset, u64 length, u32 access) {
    (void)c;
    std::lock_guard lk(g_buf_lock);
    Shadow* s = shadow_for(target);
    if (!s || offset + length > s->size) {
        LOGW("gl: map of %llu bytes at %llu outside the buffer refused", (unsigned long long)length,
             (unsigned long long)offset);
        return 0;
    }
    if (s->cap < s->size || !s->copy) {
        if (s->copy) mem::heap_free(s->copy);
        s->copy = mem::heap_alloc(u32(s->size ? s->size : 1));
        s->cap = u32(s->size);
        s->valid = false;
        if (!s->copy) {
            s->cap = 0;
            return 0;
        }
    }
    constexpr u32 kRead = 0x1, kInvalidate = 0x4 | 0x8, kFlushExplicit = 0x10;
    // A mapping keeps the buffer's contents (what the game does not write is written back as it
    // was): the first map of a buffer reads all of it once through the host's mapping; BufferData
    // and BufferSubData keep the copy current from then on.
    if ((access & kRead) || (!s->valid && !(access & kInvalidate))) {
        // the buffer's contents: read back through the host's mapping
        using MapRange = void* (*)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
        using Unmap = GLboolean (*)(GLenum);
        static auto host_map = reinterpret_cast<MapRange>(gfx::get_proc("glMapBufferRange"));
        static auto host_unmap = reinterpret_cast<Unmap>(gfx::get_proc("glUnmapBuffer"));
        if (host_map && host_unmap) {
            const bool whole = !s->valid && !(access & kInvalidate);
            const u64 ro = whole ? 0 : offset, rl = whole ? s->size : length;
            if (void* p = rl ? host_map(target, GLintptr(ro), GLsizeiptr(rl), kRead) : nullptr) {
                std::memcpy(mem::g2h(gaddr(s->copy + ro)), p, size_t(rl));
                host_unmap(target);
                if (whole) s->valid = true;
            }
        }
    }
    s->mapped = true;
    s->explicit_flush = access & kFlushExplicit;
    s->map_offset = offset;
    s->map_length = length;
    return gaddr(s->copy + offset);
}

}  // namespace

HLE(_glGetString) {
    static std::mutex lock;
    static std::unordered_map<u32, gaddr> cache;
    u32 name = u32(c.x(0));
    std::lock_guard lk(lock);
    if (auto it = cache.find(name); it != cache.end()) return c.ret(it->second);
    std::string s;
    switch (name) {
    case GL_VENDOR: s = "Press5elect"; break;
    case GL_RENDERER: s = "PS5_GTALCS"; break;
    case GL_VERSION: s = "OpenGL ES 2.0"; break;
    case GL_SHADING_LANGUAGE_VERSION: s = "OpenGL ES GLSL ES 1.00"; break;
    case GL_EXTENSIONS: s = gl::g_extensions; break;
    default: return c.ret(0);
    }
    gaddr g = mem::data_strdup(s);
    cache[name] = g;
    c.ret(g);
}

HLE(_glVertexAttribPointer) {
    u64 p = c.x(5);
    const void* ptr = bound(GL_ARRAY_BUFFER_BINDING) ? reinterpret_cast<const void*>(uintptr_t(p)) : gptr(p);
    api.glVertexAttribPointer(u32(c.x(0)), s32(u32(c.x(1))), u32(c.x(2)), GLboolean(c.x(3) & 0xFF),
                              s32(u32(c.x(4))), ptr);
}

HLE(_glDrawElements) {
    u64 p = c.x(3);
    const void* idx = bound(GL_ELEMENT_ARRAY_BUFFER_BINDING) ? reinterpret_cast<const void*>(uintptr_t(p)) : gptr(p);
    api.glDrawElements(u32(c.x(0)), s32(u32(c.x(1))), u32(c.x(2)), idx);
}

HLE(_glShaderSource) {
    u32 shader = u32(c.x(0));
    s32 count = s32(u32(c.x(1)));
    u64 strs = c.x(2), lens = c.x(3);
    std::vector<const GLchar*> s(size_t(count > 0 ? count : 0));
    std::vector<GLint> l(s.size());
    for (s32 i = 0; i < count; ++i) {
        s[size_t(i)] = mem::str(to_g(mem::read<u64>(to_g(strs + u64(i) * 8))));
        l[size_t(i)] = lens ? mem::read<s32>(to_g(lens + u64(i) * 4)) : -1;
    }
    api.glShaderSource(shader, count, s.data(), l.data());
}

HLE(_glGetVertexAttribPointerv) { mem::write<u64>(to_g(c.x(2)), 0); }

// Anisotropic filtering: the game's textures are filtered as the game asks, with anisotropic
// filtering added (the player's setting, 16x by default) wherever the game picks a mipmapped
// minification filter. Sharper textures at a glancing angle (roads, walls, the ground ahead);
// nothing else changes. 0 or 1 leaves the game's filtering exactly as it was.
namespace {
bool mipmapped(GLint f) { return f >= GL_NEAREST_MIPMAP_NEAREST && f <= GL_LINEAR_MIPMAP_LINEAR; }
void add_anisotropy(GLenum target, GLenum pname, GLint value) {
    if (pname != GL_TEXTURE_MIN_FILTER || gl::g_aniso <= 1.0f || gl::g_aniso_max <= 1.0f) return;
    api.glTexParameterf(target, 0x84FE, mipmapped(value) ? std::min(gl::g_aniso, gl::g_aniso_max) : 1.0f);  // MAX_ANISOTROPY
}
}  // namespace

HLE(_glTexParameteri) {
    GLenum target = u32(c.x(0)), pname = u32(c.x(1));
    GLint value = s32(u32(c.x(2)));
    if (pname == 0x84FE && gl::g_aniso > 1.0f) return;  // the player's setting stands
    api.glTexParameteri(target, pname, value);
    add_anisotropy(target, pname, value);
}
HLE(_glTexParameterf) {
    GLenum target = u32(c.x(0)), pname = u32(c.x(1));
    float value = c.s(0);
    if (pname == 0x84FE && gl::g_aniso > 1.0f) return;
    api.glTexParameterf(target, pname, value);
    add_anisotropy(target, pname, GLint(value));
}

// Framebuffers and renderbuffers, followed for MSAA on the game's scene (gl_msaa.h)
HLE(_glBindFramebuffer) {
    GLenum target = u32(c.x(0));
    GLuint fbo = u32(c.x(1));
    gl_msaa::on_bind_framebuffer(target, fbo);
    gl_fbstatus::on_bind(target, fbo);
    api.glBindFramebuffer(target, fbo);
}
HLE(_glBindRenderbuffer) {
    GLenum target = u32(c.x(0));
    GLuint rb = u32(c.x(1));
    gl_msaa::on_bind_renderbuffer(target, rb);
    api.glBindRenderbuffer(target, rb);
}
HLE(_glFramebufferTexture2D) {
    GLenum target = u32(c.x(0)), attachment = u32(c.x(1)), textarget = u32(c.x(2));
    GLuint tex = u32(c.x(3));
    GLint level = s32(u32(c.x(4)));
    gl_fbstatus::on_attach(target, attachment, tex);
    if (!gl_msaa::on_framebuffer_texture2d(target, attachment, textarget, tex, level))
        api.glFramebufferTexture2D(target, attachment, textarget, tex, level);
}
HLE(_glFramebufferRenderbuffer) {
    GLenum target = u32(c.x(0)), attachment = u32(c.x(1)), rbtarget = u32(c.x(2));
    GLuint rb = u32(c.x(3));
    gl_fbstatus::on_attach(target, attachment, rb);
    if (!gl_msaa::on_framebuffer_renderbuffer(target, attachment, rbtarget, rb))
        api.glFramebufferRenderbuffer(target, attachment, rbtarget, rb);
}
HLE(_glRenderbufferStorage) {
    GLenum target = u32(c.x(0)), format = u32(c.x(1));
    GLsizei w = s32(u32(c.x(2))), h = s32(u32(c.x(3)));
    gl_fbstatus::on_storage();
    if (!gl_msaa::on_renderbuffer_storage(target, format, w, h)) api.glRenderbufferStorage(target, format, w, h);
}
HLE(_glDeleteFramebuffers) {
    GLsizei n = s32(u32(c.x(0)));
    const GLuint* ids = reinterpret_cast<const GLuint*>(mem::g2h(to_g(c.x(1))));
    gl_msaa::on_delete_framebuffers(n, ids);
    gl_fbstatus::on_delete(n, ids);
    api.glDeleteFramebuffers(n, ids);
}
HLE(_glDeleteRenderbuffers) {
    GLsizei n = s32(u32(c.x(0)));
    const GLuint* ids = reinterpret_cast<const GLuint*>(mem::g2h(to_g(c.x(1))));
    gl_msaa::on_delete_renderbuffers(n, ids);
    gl_fbstatus::on_storage();
    api.glDeleteRenderbuffers(n, ids);
}
HLE(_glCheckFramebufferStatus) {  // answered from the cache when it can be (gl_fbstatus.h)
    c.ret(u64(gl_fbstatus::status(u32(c.x(0)), [](unsigned t) { return unsigned(api.glCheckFramebufferStatus(t)); })));
}

HLE(_glBufferData) {
    GLenum target = u32(c.x(0));
    u64 size = c.x(1);
    api.glBufferData(target, GLsizeiptr(s64(size)), c.x(2) ? gptr(c.x(2)) : nullptr, u32(c.x(3)));
    std::lock_guard lk(g_buf_lock);
    if (Shadow* s = shadow_for(target)) {
        s->size = size;
        // the mapping copy follows the new contents (made at the first map otherwise)
        if (s->copy) {
            if (size > s->cap) {
                mem::heap_free(s->copy);
                s->copy = mem::heap_alloc(u32(size));
                s->cap = u32(size);
            }
            // no data: the contents are undefined, so the copy as it is will do
            if (c.x(2) && s->copy) std::memcpy(mem::g2h(s->copy), gptr(c.x(2)), size_t(size));
            s->valid = s->copy != 0;
        }
    }
}
HLE(_glBufferSubData) {
    GLenum target = u32(c.x(0));
    u64 off = c.x(1), len = c.x(2);
    api.glBufferSubData(target, GLintptr(s64(off)), GLsizeiptr(s64(len)), gptr(c.x(3)));
    std::lock_guard lk(g_buf_lock);
    if (Shadow* s = shadow_for(target); s && s->copy && s->valid) {
        if (off + len <= s->size) std::memcpy(mem::g2h(gaddr(s->copy + off)), gptr(c.x(3)), size_t(len));
        else s->valid = false;
    }
}
HLE(_glDeleteBuffers) {
    s32 n = s32(u32(c.x(0)));
    gaddr names = to_g(c.x(1));
    {
        std::lock_guard lk(g_buf_lock);
        for (s32 i = 0; i < n; ++i) {
            auto it = g_bufs.find(mem::read<u32>(names + u32(i) * 4));
            if (it == g_bufs.end()) continue;
            if (it->second.copy) mem::heap_free(it->second.copy);
            g_bufs.erase(it);
        }
    }
    gl_bindings::delete_buffers(n, static_cast<const GLuint*>(mem::g2h(names)));
    api.glDeleteBuffers(n, static_cast<const GLuint*>(mem::g2h(names)));
}

HLE(_glMapBufferOES) {  // (target, access): the whole buffer, written back at unmap
    GLenum target = u32(c.x(0));
    u64 size = 0;
    {
        std::lock_guard lk(g_buf_lock);
        if (Shadow* s = shadow_for(target)) size = s->size;
    }
    c.ret(map(c, target, 0, size, 0x2));
}
HLE(_glMapBufferRangeEXT) {  // (target, offset, length, access)
    c.ret(map(c, u32(c.x(0)), c.x(1), c.x(2), u32(c.x(3))));
}
HLE(_glFlushMappedBufferRangeEXT) {  // (target, offset in the mapping, length)
    GLenum target = u32(c.x(0));
    std::lock_guard lk(g_buf_lock);
    Shadow* s = shadow_for(target);
    if (!s || !s->mapped) return;
    u64 off = s->map_offset + c.x(1), len = c.x(2);
    if (off + len <= s->size) api.glBufferSubData(target, GLintptr(off), GLsizeiptr(len), mem::g2h(gaddr(s->copy + off)));
}
HLE(_glUnmapBufferOES) {
    GLenum target = u32(c.x(0));
    std::lock_guard lk(g_buf_lock);
    Shadow* s = shadow_for(target);
    if (!s || !s->mapped) return c.ret(0);
    if (!s->explicit_flush && s->map_length)
        api.glBufferSubData(target, GLintptr(s->map_offset), GLsizeiptr(s->map_length),
                            mem::g2h(gaddr(s->copy + s->map_offset)));
    s->mapped = false;
    c.ret(1);
}

// Compressed textures: PVRTC (the iOS texture sets) and ETC1 are decoded to RGBA8/RGB8 on
// upload, exactly (each format defines one colour per pixel); others go to the driver.
namespace {
void log_format(GLenum format) {
    static std::mutex lock;
    static std::set<GLenum> seen;
    std::lock_guard lk(lock);
    if (seen.insert(format).second) LOGI("gl: the game uploads compressed format 0x%04x", format);
}

void upload_rgba(bool sub, GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt,
                 const void* px) {
    GLint align = 4;
    align = gl_bindings::unpack_alignment();  // followed: asking glthread would wait for the driver
    api.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (sub) api.glTexSubImage2D(target, level, x, y, w, h, fmt, GL_UNSIGNED_BYTE, px);
    else api.glTexImage2D(target, level, GLint(fmt), w, h, 0, fmt, GL_UNSIGNED_BYTE, px);
    api.glPixelStorei(GL_UNPACK_ALIGNMENT, align);
}

// true when the format was decoded here
bool decode_upload(bool sub, GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                   GLsizei size, const u8* data) {
    thread_local std::vector<u8> out;
    if (!pvrtc::is_pvrtc(format) && format != 0x8D64) return false;
    stream_stats::Timer timer(stream_stats::textures(), u64(size > 0 ? size : 0));
    if (pvrtc::is_pvrtc(format)) {
        if (w <= 0 || h <= 0 || !data || size_t(size) < pvrtc::size(format, w, h)) {
            LOGW("gl: PVRTC upload %dx%d with %d bytes refused", w, h, size);
            return true;
        }
        out.resize(size_t(w) * size_t(h) * 4);
        pvrtc::decode(format, data, w, h, out.data());
        upload_rgba(sub, target, level, x, y, w, h, GL_RGBA, out.data());
        return true;
    }
    if (format == 0x8D64) {  // GL_ETC1_RGB8_OES
        if (w <= 0 || h <= 0 || !data || size_t(size) < etc1::size(w, h)) {
            LOGW("gl: ETC1 upload %dx%d with %d bytes refused", w, h, size);
            return true;
        }
        out.resize(size_t(w) * size_t(h) * 3);
        etc1::decode(data, w, h, out.data());
        upload_rgba(sub, target, level, x, y, w, h, GL_RGB, out.data());
        return true;
    }
    return false;
}
}  // namespace

HLE(_glCompressedTexImage2D) {  // target, level, internalformat, w, h, border, size, data
    GLenum target = u32(c.x(0)), format = u32(c.x(2));
    GLint level = s32(u32(c.x(1)));
    GLsizei w = s32(u32(c.x(3))), h = s32(u32(c.x(4))), size = s32(u32(c.x(6)));
    const u8* data = static_cast<const u8*>(c.x(7) ? gptr(c.x(7)) : nullptr);
    log_format(format);
    if (decode_upload(false, target, level, 0, 0, w, h, format, size, data)) return;
    api.glCompressedTexImage2D(target, level, format, w, h, s32(u32(c.x(5))), size, data);
}
HLE(_glCompressedTexSubImage2D) {  // target, level, x, y, w, h, format, size; data on the stack
    GLenum target = u32(c.x(0)), format = u32(c.x(6));
    GLint level = s32(u32(c.x(1))), x = s32(u32(c.x(2))), y = s32(u32(c.x(3)));
    GLsizei w = s32(u32(c.x(4))), h = s32(u32(c.x(5))), size = s32(u32(c.x(7)));
    u64 p = mem::read<u64>(to_g(c.sp()));
    const u8* data = static_cast<const u8*>(p ? gptr(p) : nullptr);
    log_format(format);
    if (decode_upload(true, target, level, x, y, w, h, format, size, data)) return;
    api.glCompressedTexSubImage2D(target, level, x, y, w, h, format, size, data);
}

HLE(_glGenVertexArraysOES) { api.glGenVertexArrays(s32(u32(c.x(0))), static_cast<GLuint*>(mem::g2h(to_g(c.x(1))))); }
HLE(_glBindVertexArrayOES) {
    gl_bindings::bind_vertex_array(u32(c.x(0)));
    api.glBindVertexArray(u32(c.x(0)));
}
HLE(_glDeleteVertexArraysOES) {
    gl_bindings::delete_vertex_arrays(s32(u32(c.x(0))), static_cast<const GLuint*>(mem::g2h(to_g(c.x(1)))));
    api.glDeleteVertexArrays(s32(u32(c.x(0))), static_cast<const GLuint*>(mem::g2h(to_g(c.x(1)))));
}
HLE(_glPixelStorei) {
    gl_bindings::pixel_store(u32(c.x(0)), s32(u32(c.x(1))));
    api.glPixelStorei(u32(c.x(0)), s32(u32(c.x(1))));
}
HLE(_glBindBuffer) {
    gl_bindings::bind_buffer(u32(c.x(0)), u32(c.x(1)));
    api.glBindBuffer(u32(c.x(0)), u32(c.x(1)));
}

}  // namespace lcs::ios::hle
