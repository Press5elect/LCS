// PS5_GTALCS - the Vulkan renderer's contexts and fixed-function state, queries, vertex arrays,
// the default framebuffer and the entry point table (see gl_vk.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/vk/gl_vk_int.h"

#include "core/log.h"

#include <algorithm>
#include <set>

namespace lcs::glvk {

#define GLVK_LOCK std::lock_guard<std::recursive_mutex> glvk_lk(g_lock)

std::recursive_mutex g_lock;
Shared g_shared;

namespace {
thread_local Context* t_cur = nullptr;
Context* g_main = nullptr;
std::set<Context*> g_contexts;
std::string g_extensions, g_renderer;
}  // namespace

Context::Context() {
    s.vao = &default_vao;
    for (auto& g : s.generic) {
        g[0] = g[1] = g[2] = 0.0f;
        g[3] = 1.0f;
    }
    s.viewport[2] = s.scissor[2] = g_default.w;
    s.viewport[3] = s.scissor[3] = g_default.h;
}

Context& ctx() {
    if (t_cur) return *t_cur;
    static Context none;  // GL calls without a current context: GL ignores them
    return none;
}

void set_error(GLenum e) {
    State& s = ctx().s;
    if (s.error == GL_NO_ERROR) s.error = e;
}

namespace {

bool* cap(State& s, GLenum c) {
    switch (c) {
    case GL_BLEND: return &s.blend;
    case GL_DEPTH_TEST: return &s.depth_test;
    case GL_STENCIL_TEST: return &s.stencil_test;
    case GL_SCISSOR_TEST: return &s.scissor_test;
    case GL_CULL_FACE: return &s.cull;
    case GL_DITHER: return &s.dither;
    case GL_POLYGON_OFFSET_FILL: return &s.poly_offset;
    case GL_SAMPLE_ALPHA_TO_COVERAGE: return &s.a2c;
    case GL_SAMPLE_COVERAGE: return &s.sample_coverage;
    case GL_RASTERIZER_DISCARD: return &s.rasterizer_discard;
    case GL_PRIMITIVE_RESTART_FIXED_INDEX: return &s.primitive_restart;
    default: return nullptr;
    }
}

VertexArray* vao_get(Context& c, GLuint n) {
    if (!n) return &c.default_vao;
    auto it = c.vaos.find(n);
    return it == c.vaos.end() ? nullptr : it->second.get();
}

// Numeric state for glGet*: false if pname is unknown
bool get_values(GLenum pname, double* v, int& n) {
    State& s = ctx().s;
    n = 1;
    auto name = [](const auto& p) { return p ? double(p->name) : 0.0; };
    auto unit_tex = [&](bool cube) {
        const Unit& u = s.units[s.active_unit];
        return name(cube ? u.cube : u.tex2d);
    };
    switch (pname) {
    case GL_MAX_TEXTURE_SIZE: case GL_MAX_CUBE_MAP_TEXTURE_SIZE: case GL_MAX_RENDERBUFFER_SIZE: v[0] = 16384; return true;
    case GL_MAX_VIEWPORT_DIMS: v[0] = v[1] = 16384; n = 2; return true;
    case GL_MAX_VERTEX_ATTRIBS: v[0] = kMaxAttribs; return true;
    case GL_MAX_TEXTURE_IMAGE_UNITS: case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: v[0] = glsl_vk::kMaxSamplers; return true;
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: v[0] = kMaxUnits; return true;
    case GL_MAX_VERTEX_UNIFORM_VECTORS: case GL_MAX_FRAGMENT_UNIFORM_VECTORS: v[0] = 1024; return true;
    case GL_MAX_VERTEX_UNIFORM_COMPONENTS: case GL_MAX_FRAGMENT_UNIFORM_COMPONENTS: v[0] = 4096; return true;
    case GL_MAX_VARYING_VECTORS: v[0] = 15; return true;
    case GL_MAX_VARYING_COMPONENTS: v[0] = 60; return true;
    case GL_MAX_SAMPLES: v[0] = 8; return true;  // also GL_MAX_SAMPLES_EXT (same value)
    case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT: v[0] = vkr::g.caps.anisotropy ? vkr::g.caps.max_anisotropy : 1.0; return true;
    case GL_MAX_TEXTURE_LOD_BIAS: v[0] = 16; return true;
    case GL_MAX_ELEMENT_INDEX: v[0] = 4294967295.0; return true;
    case GL_MAX_ELEMENTS_INDICES: case GL_MAX_ELEMENTS_VERTICES: v[0] = 1 << 24; return true;
    case GL_ALIASED_LINE_WIDTH_RANGE: v[0] = 1; v[1] = vkr::g.caps.wide_lines ? vkr::g.caps.line_width_max : 1; n = 2; return true;
    case GL_ALIASED_POINT_SIZE_RANGE: v[0] = 1; v[1] = 1; n = 2; return true;
    case GL_SUBPIXEL_BITS: v[0] = 8; return true;
    case GL_NUM_COMPRESSED_TEXTURE_FORMATS: case GL_COMPRESSED_TEXTURE_FORMATS: {
        // the S3TC formats when they are offered (GL_EXT_texture_compression_s3tc)
        const bool s3tc = g_extensions.find("GL_EXT_texture_compression_s3tc") != std::string::npos;
        if (pname == GL_NUM_COMPRESSED_TEXTURE_FORMATS) {
            v[0] = s3tc ? 4 : 0;
            return true;
        }
        n = 0;
        if (s3tc) {
            static const GLenum f[4] = {GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0x83F2, 0x83F3};
            for (GLenum e : f) v[n++] = e;
        }
        return true;
    }
    case GL_NUM_SHADER_BINARY_FORMATS: case GL_NUM_PROGRAM_BINARY_FORMATS: v[0] = 0; return true;
    case GL_SHADER_COMPILER: v[0] = 1; return true;
    case GL_MAJOR_VERSION: v[0] = 3; return true;
    case GL_MINOR_VERSION: v[0] = 0; return true;
    case GL_NUM_EXTENSIONS: v[0] = double(std::count(g_extensions.begin(), g_extensions.end(), ' ') + 1); return true;
    case GL_IMPLEMENTATION_COLOR_READ_FORMAT: v[0] = GL_RGBA; return true;
    case GL_IMPLEMENTATION_COLOR_READ_TYPE: v[0] = GL_UNSIGNED_BYTE; return true;
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: v[0] = 8; return true;
    case GL_DEPTH_BITS: v[0] = 24; return true;
    case GL_STENCIL_BITS: v[0] = 8; return true;
    case GL_SAMPLE_BUFFERS: v[0] = 0; return true;
    case GL_SAMPLES: v[0] = 0; return true;
    case GL_ARRAY_BUFFER_BINDING: v[0] = name(s.array_buffer); return true;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING: v[0] = name(s.vao->elements); return true;
    case GL_COPY_READ_BUFFER_BINDING: v[0] = name(s.copy_read); return true;
    case GL_COPY_WRITE_BUFFER_BINDING: v[0] = name(s.copy_write); return true;
    case GL_PIXEL_PACK_BUFFER_BINDING: v[0] = name(s.pixel_pack); return true;
    case GL_PIXEL_UNPACK_BUFFER_BINDING: v[0] = name(s.pixel_unpack); return true;
    case GL_UNIFORM_BUFFER_BINDING: v[0] = name(s.uniform_buffer); return true;
    case GL_VERTEX_ARRAY_BINDING: v[0] = s.vao->name; return true;
    case GL_CURRENT_PROGRAM: v[0] = name(s.program); return true;
    case GL_FRAMEBUFFER_BINDING: v[0] = name(s.draw_fb); return true;  // also DRAW_FRAMEBUFFER_BINDING
    case GL_READ_FRAMEBUFFER_BINDING: v[0] = name(s.read_fb); return true;
    case GL_RENDERBUFFER_BINDING: v[0] = name(s.renderbuffer); return true;
    case GL_TEXTURE_BINDING_2D: v[0] = unit_tex(false); return true;
    case GL_TEXTURE_BINDING_CUBE_MAP: v[0] = unit_tex(true); return true;
    case GL_SAMPLER_BINDING: v[0] = 0; return true;
    case GL_ACTIVE_TEXTURE: v[0] = GL_TEXTURE0 + s.active_unit; return true;
    case GL_VIEWPORT: for (int i = 0; i < 4; ++i) v[i] = s.viewport[i]; n = 4; return true;
    case GL_SCISSOR_BOX: for (int i = 0; i < 4; ++i) v[i] = s.scissor[i]; n = 4; return true;
    case GL_DEPTH_RANGE: v[0] = s.depth_near; v[1] = s.depth_far; n = 2; return true;
    case GL_COLOR_CLEAR_VALUE: for (int i = 0; i < 4; ++i) v[i] = s.clear_color[i]; n = 4; return true;
    case GL_DEPTH_CLEAR_VALUE: v[0] = s.clear_depth; return true;
    case GL_STENCIL_CLEAR_VALUE: v[0] = s.clear_stencil; return true;
    case GL_COLOR_WRITEMASK: for (int i = 0; i < 4; ++i) v[i] = s.color_mask[i]; n = 4; return true;
    case GL_DEPTH_WRITEMASK: v[0] = s.depth_mask; return true;
    case GL_DEPTH_FUNC: v[0] = s.depth_func; return true;
    case GL_BLEND_SRC_RGB: v[0] = s.blend_src_rgb; return true;
    case GL_BLEND_DST_RGB: v[0] = s.blend_dst_rgb; return true;
    case GL_BLEND_SRC_ALPHA: v[0] = s.blend_src_a; return true;
    case GL_BLEND_DST_ALPHA: v[0] = s.blend_dst_a; return true;
    case GL_BLEND_EQUATION_RGB: v[0] = s.blend_eq_rgb; return true;
    case GL_BLEND_EQUATION_ALPHA: v[0] = s.blend_eq_a; return true;
    case GL_BLEND_COLOR: for (int i = 0; i < 4; ++i) v[i] = s.blend_color[i]; n = 4; return true;
    case GL_CULL_FACE_MODE: v[0] = s.cull_mode; return true;
    case GL_FRONT_FACE: v[0] = s.front_face; return true;
    case GL_LINE_WIDTH: v[0] = s.line_width; return true;
    case GL_POLYGON_OFFSET_FACTOR: v[0] = s.poly_factor; return true;
    case GL_POLYGON_OFFSET_UNITS: v[0] = s.poly_units; return true;
    case GL_STENCIL_FUNC: v[0] = s.front.func; return true;
    case GL_STENCIL_REF: v[0] = s.front.ref; return true;
    case GL_STENCIL_VALUE_MASK: v[0] = s.front.mask; return true;
    case GL_STENCIL_WRITEMASK: v[0] = s.front.write; return true;
    case GL_STENCIL_FAIL: v[0] = s.front.fail; return true;
    case GL_STENCIL_PASS_DEPTH_FAIL: v[0] = s.front.zfail; return true;
    case GL_STENCIL_PASS_DEPTH_PASS: v[0] = s.front.zpass; return true;
    case GL_STENCIL_BACK_FUNC: v[0] = s.back.func; return true;
    case GL_STENCIL_BACK_REF: v[0] = s.back.ref; return true;
    case GL_STENCIL_BACK_VALUE_MASK: v[0] = s.back.mask; return true;
    case GL_STENCIL_BACK_WRITEMASK: v[0] = s.back.write; return true;
    case GL_STENCIL_BACK_FAIL: v[0] = s.back.fail; return true;
    case GL_STENCIL_BACK_PASS_DEPTH_FAIL: v[0] = s.back.zfail; return true;
    case GL_STENCIL_BACK_PASS_DEPTH_PASS: v[0] = s.back.zpass; return true;
    case GL_UNPACK_ALIGNMENT: v[0] = s.unpack_alignment; return true;
    case GL_PACK_ALIGNMENT: v[0] = s.pack_alignment; return true;
    case GL_UNPACK_ROW_LENGTH: v[0] = s.unpack_row_length; return true;
    case GL_GENERATE_MIPMAP_HINT: v[0] = s.generate_mipmap_hint; return true;
    case GL_FRAGMENT_SHADER_DERIVATIVE_HINT: v[0] = s.derivative_hint; return true;
    case GL_SAMPLE_COVERAGE_VALUE: v[0] = s.sample_coverage_value; return true;
    case GL_SAMPLE_COVERAGE_INVERT: v[0] = s.sample_coverage_invert; return true;
    case GL_READ_BUFFER: v[0] = s.read_buffer; return true;
    case GL_MAX_DRAW_BUFFERS: case GL_MAX_COLOR_ATTACHMENTS: v[0] = 1; return true;
    case GL_DRAW_BUFFER0: v[0] = s.draw_fb ? GL_COLOR_ATTACHMENT0 : GL_BACK; return true;
    default: {
        bool* c = cap(s, pname);
        if (c) {
            v[0] = *c;
            return true;
        }
        return false;
    }
    }
}

}  // namespace

extern "C" {

static void GL_APIENTRY vk_glEnable(GLenum c) {
    GLVK_LOCK;
    bool* p = cap(ctx().s, c);
    if (p) *p = true;
    else set_error(GL_INVALID_ENUM);
}
static void GL_APIENTRY vk_glDisable(GLenum c) {
    GLVK_LOCK;
    bool* p = cap(ctx().s, c);
    if (p) *p = false;
    else set_error(GL_INVALID_ENUM);
}
static GLboolean GL_APIENTRY vk_glIsEnabled(GLenum c) {
    GLVK_LOCK;
    bool* p = cap(ctx().s, c);
    if (!p) set_error(GL_INVALID_ENUM);
    return p && *p ? GL_TRUE : GL_FALSE;
}

static void GL_APIENTRY vk_glBlendFunc(GLenum s, GLenum d) {
    GLVK_LOCK;
    State& st = ctx().s;
    st.blend_src_rgb = st.blend_src_a = s;
    st.blend_dst_rgb = st.blend_dst_a = d;
}
static void GL_APIENTRY vk_glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) {
    GLVK_LOCK;
    State& st = ctx().s;
    st.blend_src_rgb = sr;
    st.blend_dst_rgb = dr;
    st.blend_src_a = sa;
    st.blend_dst_a = da;
}
static void GL_APIENTRY vk_glBlendEquation(GLenum e) {
    GLVK_LOCK;
    ctx().s.blend_eq_rgb = ctx().s.blend_eq_a = e;
}
static void GL_APIENTRY vk_glBlendEquationSeparate(GLenum rgb, GLenum a) {
    GLVK_LOCK;
    ctx().s.blend_eq_rgb = rgb;
    ctx().s.blend_eq_a = a;
}
static void GL_APIENTRY vk_glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    GLVK_LOCK;
    float* c = ctx().s.blend_color;
    c[0] = r; c[1] = g; c[2] = b; c[3] = a;
}
static void GL_APIENTRY vk_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    GLVK_LOCK;
    bool* m = ctx().s.color_mask;
    m[0] = r; m[1] = g; m[2] = b; m[3] = a;
}
static void GL_APIENTRY vk_glDepthFunc(GLenum f) { GLVK_LOCK; ctx().s.depth_func = f; }
static void GL_APIENTRY vk_glDepthMask(GLboolean m) { GLVK_LOCK; ctx().s.depth_mask = m; }
static void GL_APIENTRY vk_glDepthRangef(GLfloat n, GLfloat f) {
    GLVK_LOCK;
    ctx().s.depth_near = std::clamp(n, 0.0f, 1.0f);
    ctx().s.depth_far = std::clamp(f, 0.0f, 1.0f);
}
static void GL_APIENTRY vk_glStencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask) {
    GLVK_LOCK;
    State& s = ctx().s;
    for (State::Face* f : {&s.front, &s.back})
        if ((f == &s.front && face != GL_BACK) || (f == &s.back && face != GL_FRONT)) {
            f->func = func;
            f->ref = ref;
            f->mask = mask;
        }
}
static void GL_APIENTRY vk_glStencilFunc(GLenum func, GLint ref, GLuint mask) { vk_glStencilFuncSeparate(GL_FRONT_AND_BACK, func, ref, mask); }
static void GL_APIENTRY vk_glStencilMaskSeparate(GLenum face, GLuint mask) {
    GLVK_LOCK;
    State& s = ctx().s;
    if (face != GL_BACK) s.front.write = mask;
    if (face != GL_FRONT) s.back.write = mask;
}
static void GL_APIENTRY vk_glStencilMask(GLuint mask) { vk_glStencilMaskSeparate(GL_FRONT_AND_BACK, mask); }
static void GL_APIENTRY vk_glStencilOpSeparate(GLenum face, GLenum fail, GLenum zfail, GLenum zpass) {
    GLVK_LOCK;
    State& s = ctx().s;
    for (State::Face* f : {&s.front, &s.back})
        if ((f == &s.front && face != GL_BACK) || (f == &s.back && face != GL_FRONT)) {
            f->fail = fail;
            f->zfail = zfail;
            f->zpass = zpass;
        }
}
static void GL_APIENTRY vk_glStencilOp(GLenum fail, GLenum zfail, GLenum zpass) { vk_glStencilOpSeparate(GL_FRONT_AND_BACK, fail, zfail, zpass); }
static void GL_APIENTRY vk_glCullFace(GLenum m) { GLVK_LOCK; ctx().s.cull_mode = m; }
static void GL_APIENTRY vk_glFrontFace(GLenum m) { GLVK_LOCK; ctx().s.front_face = m; }
static void GL_APIENTRY vk_glPolygonOffset(GLfloat factor, GLfloat units) {
    GLVK_LOCK;
    ctx().s.poly_factor = factor;
    ctx().s.poly_units = units;
}
static void GL_APIENTRY vk_glLineWidth(GLfloat w) { GLVK_LOCK; ctx().s.line_width = w; }
static void GL_APIENTRY vk_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    GLVK_LOCK;
    GLint* v = ctx().s.viewport;
    v[0] = x; v[1] = y; v[2] = std::min(w, 16384); v[3] = std::min(h, 16384);
}
static void GL_APIENTRY vk_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    GLVK_LOCK;
    GLint* v = ctx().s.scissor;
    v[0] = x; v[1] = y; v[2] = w; v[3] = h;
}
static void GL_APIENTRY vk_glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    GLVK_LOCK;
    float* c = ctx().s.clear_color;
    c[0] = r; c[1] = g; c[2] = b; c[3] = a;
}
static void GL_APIENTRY vk_glClearDepthf(GLfloat d) { GLVK_LOCK; ctx().s.clear_depth = d; }
static void GL_APIENTRY vk_glClearStencil(GLint s) { GLVK_LOCK; ctx().s.clear_stencil = s; }
static void GL_APIENTRY vk_glPixelStorei(GLenum p, GLint v) {
    GLVK_LOCK;
    State& s = ctx().s;
    switch (p) {
    case GL_UNPACK_ALIGNMENT: s.unpack_alignment = v; break;
    case GL_PACK_ALIGNMENT: s.pack_alignment = v; break;
    case GL_UNPACK_ROW_LENGTH: s.unpack_row_length = v; break;
    default: break;
    }
}
static void GL_APIENTRY vk_glHint(GLenum t, GLenum m) {
    GLVK_LOCK;
    if (t == GL_GENERATE_MIPMAP_HINT) ctx().s.generate_mipmap_hint = m;
    else if (t == GL_FRAGMENT_SHADER_DERIVATIVE_HINT) ctx().s.derivative_hint = m;
}
static void GL_APIENTRY vk_glSampleCoverage(GLfloat v, GLboolean inv) {
    GLVK_LOCK;
    ctx().s.sample_coverage_value = v;
    ctx().s.sample_coverage_invert = inv;
}
static void GL_APIENTRY vk_glActiveTexture(GLenum t) {
    GLVK_LOCK;
    const int u = int(t) - GL_TEXTURE0;
    if (u < 0 || u >= kMaxUnits) return set_error(GL_INVALID_ENUM);
    ctx().s.active_unit = u;
}
static void GL_APIENTRY vk_glBindSampler(GLuint, GLuint sampler) {
    GLVK_LOCK;
    if (sampler) {
        static int warned = 0;
        if (warned++ < 2) LOGW("vk: sampler objects are not carried out (the texture's own parameters are used)");
    }
}
static void GL_APIENTRY vk_glReadBuffer(GLenum b) { GLVK_LOCK; ctx().s.read_buffer = b; }

static GLenum GL_APIENTRY vk_glGetError() {
    GLVK_LOCK;
    State& s = ctx().s;
    GLenum e = s.error;
    s.error = GL_NO_ERROR;
    return e;
}

static const GLubyte* GL_APIENTRY vk_glGetString(GLenum n) {
    switch (n) {
    case GL_VENDOR: return reinterpret_cast<const GLubyte*>("Press5elect");
    case GL_RENDERER: return reinterpret_cast<const GLubyte*>(g_renderer.c_str());
    case GL_VERSION: return reinterpret_cast<const GLubyte*>("OpenGL ES 3.0 (GLES on Vulkan 1.4)");
    case GL_SHADING_LANGUAGE_VERSION: return reinterpret_cast<const GLubyte*>("OpenGL ES GLSL ES 3.00");
    case GL_EXTENSIONS: return reinterpret_cast<const GLubyte*>(g_extensions.c_str());
    default: {
        GLVK_LOCK;
        set_error(GL_INVALID_ENUM);
        return nullptr;
    }
    }
}

static const GLubyte* GL_APIENTRY vk_glGetStringi(GLenum n, GLuint i) {
    GLVK_LOCK;  // the list is built on first use, possibly from more than one thread
    static std::vector<std::string> list;
    if (list.empty()) {
        std::string cur;
        for (char c : g_extensions + " ")
            if (c == ' ') {
                if (!cur.empty()) list.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
    }
    if (n != GL_EXTENSIONS || i >= list.size()) {
        set_error(GL_INVALID_VALUE);
        return nullptr;
    }
    return reinterpret_cast<const GLubyte*>(list[i].c_str());
}

static void GL_APIENTRY vk_glGetIntegerv(GLenum p, GLint* out) {
    GLVK_LOCK;
    double v[16];
    int n;
    if (!get_values(p, v, n)) {
        static std::set<GLenum> warned;
        if (warned.insert(p).second) LOGW("vk: glGetIntegerv(0x%x) not carried out", p);
        return set_error(GL_INVALID_ENUM);
    }
    const bool color_like = p == GL_COLOR_CLEAR_VALUE || p == GL_BLEND_COLOR || p == GL_DEPTH_RANGE ||
                            p == GL_DEPTH_CLEAR_VALUE;
    for (int i = 0; i < n; ++i) {
        if (color_like) out[i] = GLint(std::clamp(v[i], -1.0, 1.0) * 2147483647.0);
        else out[i] = v[i] > 2147483647.0 ? GLint(2147483647) : GLint(v[i]);
    }
}

static void GL_APIENTRY vk_glGetFloatv(GLenum p, GLfloat* out) {
    GLVK_LOCK;
    double v[16];
    int n;
    if (!get_values(p, v, n)) {
        static std::set<GLenum> warned;
        if (warned.insert(p).second) LOGW("vk: glGetFloatv(0x%x) not carried out", p);
        return set_error(GL_INVALID_ENUM);
    }
    for (int i = 0; i < n; ++i) out[i] = GLfloat(v[i]);
}

static void GL_APIENTRY vk_glGetBooleanv(GLenum p, GLboolean* out) {
    GLVK_LOCK;
    double v[16];
    int n;
    if (!get_values(p, v, n)) return set_error(GL_INVALID_ENUM);
    for (int i = 0; i < n; ++i) out[i] = v[i] != 0.0 ? GL_TRUE : GL_FALSE;
}

// ---- vertex arrays ----------------------------------------------------------------------------

static void GL_APIENTRY vk_glVertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride,
                                                 const void* ptr) {
    GLVK_LOCK;
    State& s = ctx().s;
    if (i >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    VertexAttrib& a = s.vao->attribs[i];
    a.size = size == GL_BGRA_EXT ? 4 : size;
    a.type = type;
    a.normalized = norm;
    a.integer = false;
    a.stride = stride;
    a.pointer = ptr;
    a.buffer = s.array_buffer;
    const bool converted = type == GL_FIXED || type == GL_INT || type == GL_UNSIGNED_INT ||
                           type == GL_INT_2_10_10_10_REV || type == GL_UNSIGNED_INT_2_10_10_10_REV;  // on the CPU at draws
    if (!converted && vertex_format(a.size, type, norm, false) == VK_FORMAT_UNDEFINED) {
        static std::set<GLenum> warned;
        if (warned.insert(type).second) LOGW("vk: vertex attribute type 0x%x size %d not carried out", type, size);
    }
}

static void GL_APIENTRY vk_glVertexAttribIPointer(GLuint i, GLint size, GLenum type, GLsizei stride, const void* ptr) {
    GLVK_LOCK;
    State& s = ctx().s;
    if (i >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    VertexAttrib& a = s.vao->attribs[i];
    a.size = size;
    a.type = type;
    a.normalized = false;
    a.integer = true;
    a.stride = stride;
    a.pointer = ptr;
    a.buffer = s.array_buffer;
}

static void GL_APIENTRY vk_glEnableVertexAttribArray(GLuint i) {
    GLVK_LOCK;
    if (i >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    ctx().s.vao->attribs[i].enabled = true;
}
static void GL_APIENTRY vk_glDisableVertexAttribArray(GLuint i) {
    GLVK_LOCK;
    if (i >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    ctx().s.vao->attribs[i].enabled = false;
}
static void GL_APIENTRY vk_glVertexAttribDivisor(GLuint i, GLuint d) {
    GLVK_LOCK;
    if (i >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    ctx().s.vao->attribs[i].divisor = d;
}

static void generic(GLuint i, float x, float y, float z, float w) {
    if (i >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    float* g = ctx().s.generic[i];
    g[0] = x; g[1] = y; g[2] = z; g[3] = w;
}
static void GL_APIENTRY vk_glVertexAttrib1f(GLuint i, GLfloat x) { GLVK_LOCK; generic(i, x, 0, 0, 1); }
static void GL_APIENTRY vk_glVertexAttrib2f(GLuint i, GLfloat x, GLfloat y) { GLVK_LOCK; generic(i, x, y, 0, 1); }
static void GL_APIENTRY vk_glVertexAttrib3f(GLuint i, GLfloat x, GLfloat y, GLfloat z) { GLVK_LOCK; generic(i, x, y, z, 1); }
static void GL_APIENTRY vk_glVertexAttrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { GLVK_LOCK; generic(i, x, y, z, w); }
static void GL_APIENTRY vk_glVertexAttrib1fv(GLuint i, const GLfloat* v) { GLVK_LOCK; generic(i, v[0], 0, 0, 1); }
static void GL_APIENTRY vk_glVertexAttrib2fv(GLuint i, const GLfloat* v) { GLVK_LOCK; generic(i, v[0], v[1], 0, 1); }
static void GL_APIENTRY vk_glVertexAttrib3fv(GLuint i, const GLfloat* v) { GLVK_LOCK; generic(i, v[0], v[1], v[2], 1); }
static void GL_APIENTRY vk_glVertexAttrib4fv(GLuint i, const GLfloat* v) { GLVK_LOCK; generic(i, v[0], v[1], v[2], v[3]); }

static void get_attrib(GLuint i, GLenum p, double* v) {
    State& s = ctx().s;
    if (i >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    const VertexAttrib& a = s.vao->attribs[i];
    switch (p) {
    case GL_VERTEX_ATTRIB_ARRAY_ENABLED: v[0] = a.enabled; break;
    case GL_VERTEX_ATTRIB_ARRAY_SIZE: v[0] = a.size; break;
    case GL_VERTEX_ATTRIB_ARRAY_STRIDE: v[0] = a.stride; break;
    case GL_VERTEX_ATTRIB_ARRAY_TYPE: v[0] = a.type; break;
    case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED: v[0] = a.normalized; break;
    case GL_VERTEX_ATTRIB_ARRAY_INTEGER: v[0] = a.integer; break;
    case GL_VERTEX_ATTRIB_ARRAY_DIVISOR: v[0] = a.divisor; break;
    case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: v[0] = a.buffer ? a.buffer->name : 0; break;
    case GL_CURRENT_VERTEX_ATTRIB: for (int k = 0; k < 4; ++k) v[k] = s.generic[i][k]; break;
    default: set_error(GL_INVALID_ENUM);
    }
}
static void GL_APIENTRY vk_glGetVertexAttribfv(GLuint i, GLenum p, GLfloat* out) {
    GLVK_LOCK;
    double v[4] = {};
    get_attrib(i, p, v);
    for (int k = 0; k < (p == GL_CURRENT_VERTEX_ATTRIB ? 4 : 1); ++k) out[k] = GLfloat(v[k]);
}
static void GL_APIENTRY vk_glGetVertexAttribiv(GLuint i, GLenum p, GLint* out) {
    GLVK_LOCK;
    double v[4] = {};
    get_attrib(i, p, v);
    for (int k = 0; k < (p == GL_CURRENT_VERTEX_ATTRIB ? 4 : 1); ++k) out[k] = GLint(v[k]);
}
static void GL_APIENTRY vk_glGetVertexAttribPointerv(GLuint i, GLenum, void** out) {
    GLVK_LOCK;
    if (i >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    *out = const_cast<void*>(ctx().s.vao->attribs[i].pointer);
}

static void GL_APIENTRY vk_glGenVertexArrays(GLsizei n, GLuint* out) {
    GLVK_LOCK;
    Context& c = ctx();
    for (GLsizei i = 0; i < n; ++i) {
        while (c.vaos.count(c.next_vao)) ++c.next_vao;
        auto v = std::make_unique<VertexArray>();
        v->name = c.next_vao;
        out[i] = c.next_vao;
        c.vaos[c.next_vao++] = std::move(v);
    }
}
static void GL_APIENTRY vk_glDeleteVertexArrays(GLsizei n, const GLuint* names) {
    GLVK_LOCK;
    Context& c = ctx();
    for (GLsizei i = 0; i < n; ++i) {
        if (!names[i]) continue;
        auto it = c.vaos.find(names[i]);
        if (it == c.vaos.end()) continue;
        if (c.s.vao == it->second.get()) c.s.vao = &c.default_vao;
        c.vaos.erase(it);
    }
}
static void GL_APIENTRY vk_glBindVertexArray(GLuint n) {
    GLVK_LOCK;
    Context& c = ctx();
    VertexArray* v = vao_get(c, n);
    if (!v) return set_error(GL_INVALID_OPERATION);
    c.s.vao = v;
}
static GLboolean GL_APIENTRY vk_glIsVertexArray(GLuint n) {
    GLVK_LOCK;
    return n && vao_get(ctx(), n) ? GL_TRUE : GL_FALSE;
}

}  // extern "C"

void* state_proc(const char* name) {
#define GLVK_P(n) if (!std::strcmp(name, #n)) return reinterpret_cast<void*>(&vk_##n);
    GLVK_P(glEnable) GLVK_P(glDisable) GLVK_P(glIsEnabled) GLVK_P(glBlendFunc) GLVK_P(glBlendFuncSeparate)
    GLVK_P(glBlendEquation) GLVK_P(glBlendEquationSeparate) GLVK_P(glBlendColor) GLVK_P(glColorMask)
    GLVK_P(glDepthFunc) GLVK_P(glDepthMask) GLVK_P(glDepthRangef) GLVK_P(glStencilFunc) GLVK_P(glStencilFuncSeparate)
    GLVK_P(glStencilMask) GLVK_P(glStencilMaskSeparate) GLVK_P(glStencilOp) GLVK_P(glStencilOpSeparate)
    GLVK_P(glCullFace) GLVK_P(glFrontFace) GLVK_P(glPolygonOffset) GLVK_P(glLineWidth) GLVK_P(glViewport)
    GLVK_P(glScissor) GLVK_P(glClearColor) GLVK_P(glClearDepthf) GLVK_P(glClearStencil) GLVK_P(glPixelStorei)
    GLVK_P(glHint) GLVK_P(glSampleCoverage) GLVK_P(glActiveTexture) GLVK_P(glBindSampler) GLVK_P(glReadBuffer)
    GLVK_P(glGetError) GLVK_P(glGetString) GLVK_P(glGetStringi) GLVK_P(glGetIntegerv) GLVK_P(glGetFloatv)
    GLVK_P(glGetBooleanv) GLVK_P(glVertexAttribPointer) GLVK_P(glVertexAttribIPointer)
    GLVK_P(glEnableVertexAttribArray) GLVK_P(glDisableVertexAttribArray) GLVK_P(glVertexAttribDivisor)
    GLVK_P(glVertexAttrib1f) GLVK_P(glVertexAttrib2f) GLVK_P(glVertexAttrib3f) GLVK_P(glVertexAttrib4f)
    GLVK_P(glVertexAttrib1fv) GLVK_P(glVertexAttrib2fv) GLVK_P(glVertexAttrib3fv) GLVK_P(glVertexAttrib4fv)
    GLVK_P(glGetVertexAttribfv) GLVK_P(glGetVertexAttribiv) GLVK_P(glGetVertexAttribPointerv)
    GLVK_P(glGenVertexArrays) GLVK_P(glDeleteVertexArrays) GLVK_P(glBindVertexArray) GLVK_P(glIsVertexArray)
#undef GLVK_P
    if (!std::strcmp(name, "glGenVertexArraysOES")) return reinterpret_cast<void*>(&vk_glGenVertexArrays);
    if (!std::strcmp(name, "glDeleteVertexArraysOES")) return reinterpret_cast<void*>(&vk_glDeleteVertexArrays);
    if (!std::strcmp(name, "glBindVertexArrayOES")) return reinterpret_cast<void*>(&vk_glBindVertexArray);
    if (!std::strcmp(name, "glIsVertexArrayOES")) return reinterpret_cast<void*>(&vk_glIsVertexArray);
    return nullptr;
}

// ---- the renderer -----------------------------------------------------------------------------

bool init(int w, int h) {
    GLVK_LOCK;
    if (!device_objects_init()) {
        LOGE("vk: the renderer's device objects could not be made");
        return false;
    }
    g_default.w = w;
    g_default.h = h;
    g_default.color = image_new(VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, false, VK_SAMPLE_COUNT_1_BIT,
                                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    g_default.depth = image_new(vkr::g.caps.depth_stencil, w, h, 1, false, VK_SAMPLE_COUNT_1_BIT,
                                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    if (!g_default.color || !g_default.depth) return false;
    g_renderer = "GLES on Vulkan 1.4 (" + vkr::g.caps.name + ")";
    std::string e =
        "GL_OES_vertex_array_object GL_OES_mapbuffer GL_EXT_map_buffer_range GL_OES_depth_texture "
        "GL_OES_packed_depth_stencil GL_OES_depth24 GL_OES_rgb8_rgba8 GL_OES_element_index_uint "
        "GL_OES_standard_derivatives GL_OES_texture_npot GL_EXT_texture_format_BGRA8888 "
        "GL_APPLE_texture_format_BGRA8888 GL_EXT_discard_framebuffer GL_EXT_multisampled_render_to_texture "
        "GL_EXT_texture_storage";
    if (vkr::g.caps.anisotropy) e += " GL_EXT_texture_filter_anisotropic";
    VkFormatProperties fp{};
    vk.vkGetPhysicalDeviceFormatProperties(vkr::g.phys, VK_FORMAT_BC3_UNORM_BLOCK, &fp);
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)
        e += " GL_EXT_texture_compression_s3tc GL_EXT_texture_compression_dxt1";
    g_extensions = e;
    g_main = new Context();
    g_contexts.insert(g_main);
    t_cur = g_main;
    // the clears and the dummy textures, before anything else
    vkr::submit_and_wait();
    cb_reset();
    LOGI("vk: GLES on Vulkan, %dx%d", w, h);
    return true;
}

void shutdown() {
    GLVK_LOCK;
    end_pass();
    vk.vkDeviceWaitIdle(vkr::g.dev);
    for (Context* c : g_contexts) delete c;
    g_contexts.clear();
    g_main = nullptr;
    t_cur = nullptr;
    g_shared.textures.map.clear();
    g_shared.buffers.map.clear();
    g_shared.renderbuffers.map.clear();
    g_shared.framebuffers.map.clear();
    g_shared.shaders.clear();
    g_shared.programs.clear();
    g_default = Default{};
    device_objects_destroy();
}

void* get_proc(const char* name) {
    if (!name) return nullptr;
    if (void* p = state_proc(name)) return p;
    if (void* p = obj_proc(name)) return p;
    if (void* p = draw_proc(name)) return p;
    static std::set<std::string> missing;
    GLVK_LOCK;
    if (missing.insert(name).second) LOGI("vk: no %s", name);
    return nullptr;
}

void* main_context() { return g_main; }

void* create_context() {
    GLVK_LOCK;
    auto* c = new Context();
    g_contexts.insert(c);
    return c;
}

bool make_current(void* c) {
    GLVK_LOCK;
    if (!c) {
        t_cur = nullptr;
        return true;
    }
    if (!g_contexts.count(static_cast<Context*>(c))) return false;
    t_cur = static_cast<Context*>(c);
    return true;
}

Frame acquire_frame() {
    g_lock.lock();  // held until submit_frame
    end_pass();
    settle();
    to_layout(*g_default.color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    return {g_default.color->img.img, g_default.color->format, g_default.w, g_default.h};
}

void submit_frame(VkSemaphore wait, VkPipelineStageFlags2 wait_stage, VkSemaphore signal) {
    to_layout(*g_default.color, g_default.color->rest);
    vkr::submit_frame(wait, wait_stage, signal);
    cb_reset();
    vkr::poll();
    g_lock.unlock();
}

bool read_default(std::vector<std::uint8_t>& rgba) {
    GLVK_LOCK;
    end_pass();
    settle();
    Image& img = *g_default.color;
    const int w = g_default.w, h = g_default.h;
    vkr::Buf rb = vkr::buffer_create(VkDeviceSize(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true);
    if (!rb.ptr) return false;
    to_layout(img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageExtent = {std::uint32_t(w), std::uint32_t(h), 1};
    vk.vkCmdCopyImageToBuffer(vkr::cmd(), img.img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, &r);
    vkr::host_read_barrier(vkr::cmd());
    to_layout(img, img.rest);
    vkr::submit_and_wait();
    cb_reset();
    vkr::buffer_invalidate(rb);
    rgba.resize(std::size_t(w) * h * 4);
    for (int y = 0; y < h; ++y)  // row 0 of the image is the bottom of the picture
        std::memcpy(rgba.data() + std::size_t(y) * w * 4, rb.ptr + std::size_t(h - 1 - y) * w * 4, std::size_t(w) * 4);
    vkr::buffer_destroy(rb);
    return true;
}

Stats take_stats() {
    GLVK_LOCK;
    Stats s = g_stats;
    g_stats = Stats{};
    return s;
}

}  // namespace lcs::glvk
