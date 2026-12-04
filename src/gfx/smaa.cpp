// PS5_GTALCS - SMAA on the finished frame (see smaa.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/smaa.h"

#include "core/log.h"

#include <GLES3/gl31.h>

#include <string>
#include <vector>

namespace lcs::gfx::smaa {

namespace {

#include "gfx/smaa/AreaTex.h"
#include "gfx/smaa/SearchTex.h"

const char* const kSmaaHlsl =
#include "gfx/smaa/smaa_hlsl.inc"
    ;

bool g_enabled = false, g_failed = false, g_ready = false;

struct Gl {
#define GL_FN(name, type) type name = nullptr;
#define GL_FUNCS(X)                                                                  \
    X(glGetIntegerv, PFNGLGETINTEGERVPROC)                                           \
    X(glGetBooleanv, PFNGLGETBOOLEANVPROC)                                           \
    X(glGetFloatv, PFNGLGETFLOATVPROC)                                               \
    X(glIsEnabled, PFNGLISENABLEDPROC)                                               \
    X(glEnable, PFNGLENABLEPROC)                                                     \
    X(glDisable, PFNGLDISABLEPROC)                                                   \
    X(glUseProgram, PFNGLUSEPROGRAMPROC)                                             \
    X(glGenVertexArrays, PFNGLGENVERTEXARRAYSPROC)                                   \
    X(glBindVertexArray, PFNGLBINDVERTEXARRAYPROC)                                   \
    X(glActiveTexture, PFNGLACTIVETEXTUREPROC)                                       \
    X(glBindTexture, PFNGLBINDTEXTUREPROC)                                           \
    X(glBindSampler, PFNGLBINDSAMPLERPROC)                                           \
    X(glBindFramebuffer, PFNGLBINDFRAMEBUFFERPROC)                                   \
    X(glViewport, PFNGLVIEWPORTPROC)                                                 \
    X(glColorMask, PFNGLCOLORMASKPROC)                                               \
    X(glClearColor, PFNGLCLEARCOLORPROC)                                             \
    X(glClear, PFNGLCLEARPROC)                                                       \
    X(glBlitFramebuffer, PFNGLBLITFRAMEBUFFERPROC)                                   \
    X(glGenTextures, PFNGLGENTEXTURESPROC)                                           \
    X(glDeleteTextures, PFNGLDELETETEXTURESPROC)                                     \
    X(glTexStorage2D, PFNGLTEXSTORAGE2DPROC)                                         \
    X(glTexSubImage2D, PFNGLTEXSUBIMAGE2DPROC)                                       \
    X(glTexParameteri, PFNGLTEXPARAMETERIPROC)                                       \
    X(glPixelStorei, PFNGLPIXELSTOREIPROC)                                           \
    X(glGenFramebuffers, PFNGLGENFRAMEBUFFERSPROC)                                   \
    X(glDeleteFramebuffers, PFNGLDELETEFRAMEBUFFERSPROC)                             \
    X(glFramebufferTexture2D, PFNGLFRAMEBUFFERTEXTURE2DPROC)                         \
    X(glCheckFramebufferStatus, PFNGLCHECKFRAMEBUFFERSTATUSPROC)                     \
    X(glCreateShader, PFNGLCREATESHADERPROC)                                         \
    X(glShaderSource, PFNGLSHADERSOURCEPROC)                                         \
    X(glCompileShader, PFNGLCOMPILESHADERPROC)                                       \
    X(glGetShaderiv, PFNGLGETSHADERIVPROC)                                           \
    X(glGetShaderInfoLog, PFNGLGETSHADERINFOLOGPROC)                                 \
    X(glDeleteShader, PFNGLDELETESHADERPROC)                                         \
    X(glCreateProgram, PFNGLCREATEPROGRAMPROC)                                       \
    X(glAttachShader, PFNGLATTACHSHADERPROC)                                         \
    X(glLinkProgram, PFNGLLINKPROGRAMPROC)                                           \
    X(glGetProgramiv, PFNGLGETPROGRAMIVPROC)                                         \
    X(glGetProgramInfoLog, PFNGLGETPROGRAMINFOLOGPROC)                               \
    X(glGetUniformLocation, PFNGLGETUNIFORMLOCATIONPROC)                             \
    X(glUniform1i, PFNGLUNIFORM1IPROC)                                               \
    X(glUniform4f, PFNGLUNIFORM4FPROC)                                               \
    X(glDrawArrays, PFNGLDRAWARRAYSPROC)
    GL_FUNCS(GL_FN)
} gl;

struct Pass {
    GLuint program = 0;
    GLint metrics = -1;
};
Pass g_edges, g_weights, g_blend;
GLuint g_vao = 0, g_area = 0, g_search = 0;
// The frame's copy, the edges, the blending weights, and a framebuffer for each
GLuint g_color = 0, g_edges_tex = 0, g_weights_tex = 0, g_color_fb = 0, g_edges_fb = 0, g_weights_fb = 0;
int g_w = 0, g_h = 0;

GLuint compile(GLenum type, const std::string& src, const char* what) {
    GLuint s = gl.glCreateShader(type);
    const char* p = src.c_str();
    gl.glShaderSource(s, 1, &p, nullptr);
    gl.glCompileShader(s);
    GLint ok = 0;
    gl.glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        gl.glGetShaderInfoLog(s, sizeof log, nullptr, log);
        LOGE("smaa: the %s shader did not compile: %s", what, log);
        gl.glDeleteShader(s);
        return 0;
    }
    return s;
}

// One pass: SMAA.hlsl with the stage's part included, and the pass's own main()
bool make_pass(Pass& p, const char* name, const char* vs_main, const char* fs_main, std::initializer_list<const char*> samplers) {
    const std::string head =
        "#version 300 es\n"
        "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
        "#define SMAA_GLSL_3 1\n#define SMAA_PRESET_HIGH 1\n#define SMAA_RT_METRICS u_metrics\n"
        "uniform highp vec4 u_metrics;\n";
    const std::string vs = head + "#define SMAA_INCLUDE_VS 1\n#define SMAA_INCLUDE_PS 0\n" + kSmaaHlsl +
                           "\n// a triangle over the whole frame\n"
                           "out vec2 v_tex;\n" + vs_main;
    const std::string fs = head + "#define SMAA_INCLUDE_VS 0\n#define SMAA_INCLUDE_PS 1\n" + kSmaaHlsl + "\nin vec2 v_tex;\nout vec4 o_color;\n" + fs_main;
    GLuint v = compile(GL_VERTEX_SHADER, vs, name), f = compile(GL_FRAGMENT_SHADER, fs, name);
    if (!v || !f) return false;
    p.program = gl.glCreateProgram();
    gl.glAttachShader(p.program, v);
    gl.glAttachShader(p.program, f);
    gl.glLinkProgram(p.program);
    gl.glDeleteShader(v);
    gl.glDeleteShader(f);
    GLint ok = 0;
    gl.glGetProgramiv(p.program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        gl.glGetProgramInfoLog(p.program, sizeof log, nullptr, log);
        LOGE("smaa: the %s pass did not link: %s", name, log);
        return false;
    }
    p.metrics = gl.glGetUniformLocation(p.program, "u_metrics");
    gl.glUseProgram(p.program);
    int unit = 0;
    for (const char* s : samplers) gl.glUniform1i(gl.glGetUniformLocation(p.program, s), unit++);
    return true;
}

#define VS_TRIANGLE                                                                   \
    "void main() {\n"                                                                 \
    "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"    \
    "    v_tex = p;\n"                                                                \
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"

GLuint make_texture(GLenum format, int w, int h, GLenum filter) {
    GLuint t = 0;
    gl.glGenTextures(1, &t);
    gl.glBindTexture(GL_TEXTURE_2D, t);
    gl.glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GLint(filter));
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GLint(filter));
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

GLuint make_framebuffer(GLuint tex) {
    GLuint fb = 0;
    gl.glGenFramebuffers(1, &fb);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, fb);
    gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    return fb;
}

// Shaders, the lookup textures and the empty vertex array: once
bool setup(void* (*get_proc)(const char*)) {
#define GL_LOAD(name, type) gl.name = reinterpret_cast<type>(get_proc(#name)); if (!gl.name) { LOGE("smaa: no " #name); return false; }
    GL_FUNCS(GL_LOAD)
    if (!make_pass(g_edges, "edge detection",
                   "out vec4 v_off[3];\n" VS_TRIANGLE
                   "    vec4 off[3];\n    SMAAEdgeDetectionVS(v_tex, off);\n"
                   "    v_off[0] = off[0]; v_off[1] = off[1]; v_off[2] = off[2];\n}\n",
                   "in vec4 v_off[3];\nuniform sampler2D colorTex;\n"
                   "void main() {\n    vec4 off[3] = vec4[3](v_off[0], v_off[1], v_off[2]);\n"
                   "    o_color = vec4(SMAALumaEdgeDetectionPS(v_tex, off, colorTex), 0.0, 0.0);\n}\n",
                   {"colorTex"}) ||
        !make_pass(g_weights, "blending weight",
                   "out vec2 v_pix;\nout vec4 v_off[3];\n" VS_TRIANGLE
                   "    vec4 off[3];\n    vec2 pix;\n    SMAABlendingWeightCalculationVS(v_tex, pix, off);\n"
                   "    v_pix = pix; v_off[0] = off[0]; v_off[1] = off[1]; v_off[2] = off[2];\n}\n",
                   "in vec2 v_pix;\nin vec4 v_off[3];\nuniform sampler2D edgesTex;\nuniform sampler2D areaTex;\nuniform sampler2D searchTex;\n"
                   "void main() {\n    vec4 off[3] = vec4[3](v_off[0], v_off[1], v_off[2]);\n"
                   "    o_color = SMAABlendingWeightCalculationPS(v_tex, v_pix, off, edgesTex, areaTex, searchTex, vec4(0.0));\n}\n",
                   {"edgesTex", "areaTex", "searchTex"}) ||
        !make_pass(g_blend, "neighbourhood blending",
                   "out vec4 v_off;\n" VS_TRIANGLE "    vec4 off;\n    SMAANeighborhoodBlendingVS(v_tex, off);\n    v_off = off;\n}\n",
                   "in vec4 v_off;\nuniform sampler2D colorTex;\nuniform sampler2D blendTex;\n"
                   "void main() {\n    o_color = SMAANeighborhoodBlendingPS(v_tex, v_off, colorTex, blendTex);\n}\n",
                   {"colorTex", "blendTex"}))
        return false;
    gl.glGenVertexArrays(1, &g_vao);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    g_area = make_texture(GL_RG8, AREATEX_WIDTH, AREATEX_HEIGHT, GL_LINEAR);
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, AREATEX_WIDTH, AREATEX_HEIGHT, GL_RG, GL_UNSIGNED_BYTE, areaTexBytes);
    g_search = make_texture(GL_R8, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, GL_NEAREST);
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, GL_RED, GL_UNSIGNED_BYTE, searchTexBytes);
    return true;
}

// The frame-sized textures and framebuffers, again when the size changes
bool resize(int w, int h) {
    if (w == g_w && h == g_h) return true;
    if (g_color) {
        GLuint t[] = {g_color, g_edges_tex, g_weights_tex}, f[] = {g_color_fb, g_edges_fb, g_weights_fb};
        gl.glDeleteTextures(3, t);
        gl.glDeleteFramebuffers(3, f);
    }
    g_color = make_texture(GL_RGBA8, w, h, GL_LINEAR);
    g_edges_tex = make_texture(GL_RGBA8, w, h, GL_LINEAR);
    g_weights_tex = make_texture(GL_RGBA8, w, h, GL_LINEAR);
    g_color_fb = make_framebuffer(g_color);
    g_edges_fb = make_framebuffer(g_edges_tex);
    g_weights_fb = make_framebuffer(g_weights_tex);
    for (GLuint fb : {g_color_fb, g_edges_fb, g_weights_fb}) {
        gl.glBindFramebuffer(GL_FRAMEBUFFER, fb);
        if (gl.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            LOGE("smaa: a %dx%d framebuffer is incomplete", w, h);
            return false;
        }
    }
    g_w = w;
    g_h = h;
    LOGI("smaa: on, preset high, %dx%d", w, h);
    return true;
}

// The GL state the passes change, as the game left it
struct Saved {
    GLint program, vao, array_buffer, active, tex[3], sampler[3], draw_fb, read_fb, viewport[4], unpack;
    GLboolean mask[4], blend, depth, stencil, scissor, cull, a2c, poffset;
    GLfloat clear[4];
};

void save(Saved& s) {
    gl.glGetIntegerv(GL_CURRENT_PROGRAM, &s.program);
    gl.glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &s.vao);
    gl.glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &s.array_buffer);
    gl.glGetIntegerv(GL_ACTIVE_TEXTURE, &s.active);
    for (int i = 0; i < 3; ++i) {
        gl.glActiveTexture(GLenum(GL_TEXTURE0 + i));
        gl.glGetIntegerv(GL_TEXTURE_BINDING_2D, &s.tex[i]);
        gl.glGetIntegerv(GL_SAMPLER_BINDING, &s.sampler[i]);
    }
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &s.draw_fb);
    gl.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &s.read_fb);
    gl.glGetIntegerv(GL_VIEWPORT, s.viewport);
    gl.glGetIntegerv(GL_UNPACK_ALIGNMENT, &s.unpack);
    gl.glGetBooleanv(GL_COLOR_WRITEMASK, s.mask);
    gl.glGetFloatv(GL_COLOR_CLEAR_VALUE, s.clear);
    s.blend = gl.glIsEnabled(GL_BLEND);
    s.depth = gl.glIsEnabled(GL_DEPTH_TEST);
    s.stencil = gl.glIsEnabled(GL_STENCIL_TEST);
    s.scissor = gl.glIsEnabled(GL_SCISSOR_TEST);
    s.cull = gl.glIsEnabled(GL_CULL_FACE);
    s.a2c = gl.glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
    s.poffset = gl.glIsEnabled(GL_POLYGON_OFFSET_FILL);
}

void restore(const Saved& s) {
    auto set = [](GLenum cap, GLboolean on) { on ? gl.glEnable(cap) : gl.glDisable(cap); };
    set(GL_BLEND, s.blend);
    set(GL_DEPTH_TEST, s.depth);
    set(GL_STENCIL_TEST, s.stencil);
    set(GL_SCISSOR_TEST, s.scissor);
    set(GL_CULL_FACE, s.cull);
    set(GL_SAMPLE_ALPHA_TO_COVERAGE, s.a2c);
    set(GL_POLYGON_OFFSET_FILL, s.poffset);
    gl.glColorMask(s.mask[0], s.mask[1], s.mask[2], s.mask[3]);
    gl.glClearColor(s.clear[0], s.clear[1], s.clear[2], s.clear[3]);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, s.unpack);
    gl.glViewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(s.draw_fb));
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(s.read_fb));
    for (int i = 0; i < 3; ++i) {
        gl.glActiveTexture(GLenum(GL_TEXTURE0 + i));
        gl.glBindTexture(GL_TEXTURE_2D, GLuint(s.tex[i]));
        gl.glBindSampler(GLuint(i), GLuint(s.sampler[i]));
    }
    gl.glActiveTexture(GLenum(s.active));
    gl.glBindVertexArray(GLuint(s.vao));
    gl.glUseProgram(GLuint(s.program));
    (void)s.array_buffer;  // not changed: the passes draw without buffers
}

void bind(int unit, GLuint tex) {
    gl.glActiveTexture(GLenum(GL_TEXTURE0 + unit));
    gl.glBindTexture(GL_TEXTURE_2D, tex);
    gl.glBindSampler(GLuint(unit), 0);
}

void run(Pass& p, GLuint target_fb) {
    gl.glBindFramebuffer(GL_FRAMEBUFFER, target_fb);
    gl.glUseProgram(p.program);
    gl.glUniform4f(p.metrics, 1.0f / float(g_w), 1.0f / float(g_h), float(g_w), float(g_h));
    gl.glDrawArrays(GL_TRIANGLES, 0, 3);
}

}  // namespace

void set_enabled(bool on) { g_enabled = on; }
bool enabled() { return g_enabled && !g_failed; }

void apply(int w, int h, void* (*get_proc)(const char*)) {
    if (!g_enabled || g_failed || w <= 0 || h <= 0) return;
    Saved s{};
    if (!g_ready) {
        // setup() changes GL state too: it runs inside the same save and restore as a frame
#define GL_LOAD_QUIET(name, type) gl.name = reinterpret_cast<type>(get_proc(#name));
        GL_FUNCS(GL_LOAD_QUIET)
        if (!gl.glGetIntegerv || !gl.glGetBooleanv || !gl.glGetFloatv || !gl.glIsEnabled || !gl.glActiveTexture) {
            g_failed = true;
            LOGW("smaa: off: the GL lacks the calls it needs");
            return;
        }
        save(s);
        g_ready = setup(get_proc);
        if (!g_ready) {
            g_failed = true;
            LOGW("smaa: off (see above)");
            restore(s);
            return;
        }
    } else {
        save(s);
    }
    if (!resize(w, h)) {
        g_failed = true;
        restore(s);
        return;
    }

    gl.glDisable(GL_BLEND);
    gl.glDisable(GL_DEPTH_TEST);
    gl.glDisable(GL_STENCIL_TEST);
    gl.glDisable(GL_SCISSOR_TEST);
    gl.glDisable(GL_CULL_FACE);
    gl.glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    gl.glDisable(GL_POLYGON_OFFSET_FILL);
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.glViewport(0, 0, w, h);
    gl.glBindVertexArray(g_vao);

    // The frame, copied out of the default framebuffer
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_color_fb);
    gl.glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    // 1: edges (cleared first: the pass discards pixels without edges)
    gl.glBindFramebuffer(GL_FRAMEBUFFER, g_edges_fb);
    gl.glClearColor(0, 0, 0, 0);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    bind(0, g_color);
    run(g_edges, g_edges_fb);
    // 2: blending weights
    gl.glBindFramebuffer(GL_FRAMEBUFFER, g_weights_fb);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    bind(0, g_edges_tex);
    bind(1, g_area);
    bind(2, g_search);
    run(g_weights, g_weights_fb);
    // 3: the blended frame, back into the default framebuffer
    bind(0, g_color);
    bind(1, g_weights_tex);
    run(g_blend, 0);

    restore(s);
}

}  // namespace lcs::gfx::smaa
