// PS5_GTALCS - the options panel's drawing (see options_draw.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/options_draw.h"

#include "core/log.h"
#include "core/options.h"

#include <GLES3/gl31.h>

#include <algorithm>
#include <string>
#include <vector>

namespace lcs::gfx::options_draw {

namespace {

#include "gfx/font.inc"

struct Gl {
#define OD_FUNCS(X)                                                  \
    X(glGetIntegerv, PFNGLGETINTEGERVPROC)                           \
    X(glGetBooleanv, PFNGLGETBOOLEANVPROC)                           \
    X(glIsEnabled, PFNGLISENABLEDPROC)                               \
    X(glEnable, PFNGLENABLEPROC)                                     \
    X(glDisable, PFNGLDISABLEPROC)                                   \
    X(glBlendFuncSeparate, PFNGLBLENDFUNCSEPARATEPROC)               \
    X(glBlendEquationSeparate, PFNGLBLENDEQUATIONSEPARATEPROC)       \
    X(glColorMask, PFNGLCOLORMASKPROC)                               \
    X(glViewport, PFNGLVIEWPORTPROC)                                 \
    X(glUseProgram, PFNGLUSEPROGRAMPROC)                             \
    X(glGenVertexArrays, PFNGLGENVERTEXARRAYSPROC)                   \
    X(glBindVertexArray, PFNGLBINDVERTEXARRAYPROC)                   \
    X(glGenBuffers, PFNGLGENBUFFERSPROC)                             \
    X(glBindBuffer, PFNGLBINDBUFFERPROC)                             \
    X(glBufferData, PFNGLBUFFERDATAPROC)                             \
    X(glEnableVertexAttribArray, PFNGLENABLEVERTEXATTRIBARRAYPROC)   \
    X(glVertexAttribPointer, PFNGLVERTEXATTRIBPOINTERPROC)           \
    X(glActiveTexture, PFNGLACTIVETEXTUREPROC)                       \
    X(glBindTexture, PFNGLBINDTEXTUREPROC)                           \
    X(glBindSampler, PFNGLBINDSAMPLERPROC)                           \
    X(glBindFramebuffer, PFNGLBINDFRAMEBUFFERPROC)                   \
    X(glGenTextures, PFNGLGENTEXTURESPROC)                           \
    X(glTexStorage2D, PFNGLTEXSTORAGE2DPROC)                         \
    X(glTexSubImage2D, PFNGLTEXSUBIMAGE2DPROC)                       \
    X(glTexParameteri, PFNGLTEXPARAMETERIPROC)                       \
    X(glPixelStorei, PFNGLPIXELSTOREIPROC)                           \
    X(glCreateShader, PFNGLCREATESHADERPROC)                         \
    X(glShaderSource, PFNGLSHADERSOURCEPROC)                         \
    X(glCompileShader, PFNGLCOMPILESHADERPROC)                       \
    X(glGetShaderiv, PFNGLGETSHADERIVPROC)                           \
    X(glGetShaderInfoLog, PFNGLGETSHADERINFOLOGPROC)                 \
    X(glDeleteShader, PFNGLDELETESHADERPROC)                         \
    X(glCreateProgram, PFNGLCREATEPROGRAMPROC)                       \
    X(glAttachShader, PFNGLATTACHSHADERPROC)                         \
    X(glLinkProgram, PFNGLLINKPROGRAMPROC)                           \
    X(glGetProgramiv, PFNGLGETPROGRAMIVPROC)                         \
    X(glGetUniformLocation, PFNGLGETUNIFORMLOCATIONPROC)             \
    X(glUniform1i, PFNGLUNIFORM1IPROC)                               \
    X(glUniform2f, PFNGLUNIFORM2FPROC)                               \
    X(glDrawArrays, PFNGLDRAWARRAYSPROC)
#define OD_FN(name, type) type name = nullptr;
    OD_FUNCS(OD_FN)
} gl;

bool g_ready = false, g_failed = false;
GLuint g_program = 0, g_vao = 0, g_vbo = 0, g_atlas = 0;
GLint g_screen = -1;

// One vertex: position in pixels, atlas coordinates, colour, and whether it samples the atlas
struct Vertex {
    float x, y, u, v;
    float r, g, b, a;
    float textured;
};
std::vector<Vertex> g_verts;

const char* const kVs = R"(#version 300 es
precision highp float;
layout(location = 0) in vec4 a_pos_uv;
layout(location = 1) in vec4 a_color;
layout(location = 2) in float a_textured;
uniform vec2 u_screen;
out vec2 v_uv;
out vec4 v_color;
out float v_textured;
void main() {
    v_uv = a_pos_uv.zw;
    v_color = a_color;
    v_textured = a_textured;
    vec2 p = a_pos_uv.xy / u_screen * 2.0 - 1.0;
    gl_Position = vec4(p.x, -p.y, 0.0, 1.0);
})";

const char* const kFs = R"(#version 300 es
precision mediump float;
uniform sampler2D u_atlas;
in vec2 v_uv;
in vec4 v_color;
in float v_textured;
out vec4 o_color;
void main() {
    float cover = v_textured > 0.5 ? texture(u_atlas, v_uv).r : 1.0;
    o_color = vec4(v_color.rgb, v_color.a * cover);
})";

GLuint compile(GLenum type, const char* src) {
    GLuint s = gl.glCreateShader(type);
    gl.glShaderSource(s, 1, &src, nullptr);
    gl.glCompileShader(s);
    GLint ok = 0;
    gl.glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        gl.glGetShaderInfoLog(s, sizeof log, nullptr, log);
        LOGE("options: a panel shader did not compile: %s", log);
        gl.glDeleteShader(s);
        return 0;
    }
    return s;
}

bool setup() {
    GLuint v = compile(GL_VERTEX_SHADER, kVs), f = compile(GL_FRAGMENT_SHADER, kFs);
    if (!v || !f) return false;
    g_program = gl.glCreateProgram();
    gl.glAttachShader(g_program, v);
    gl.glAttachShader(g_program, f);
    gl.glLinkProgram(g_program);
    gl.glDeleteShader(v);
    gl.glDeleteShader(f);
    GLint ok = 0;
    gl.glGetProgramiv(g_program, GL_LINK_STATUS, &ok);
    if (!ok) {
        LOGE("options: the panel's program did not link");
        return false;
    }
    g_screen = gl.glGetUniformLocation(g_program, "u_screen");
    gl.glUseProgram(g_program);
    gl.glUniform1i(gl.glGetUniformLocation(g_program, "u_atlas"), 0);

    gl.glGenVertexArrays(1, &g_vao);
    gl.glGenBuffers(1, &g_vbo);
    gl.glBindVertexArray(g_vao);
    gl.glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    gl.glEnableVertexAttribArray(0);
    gl.glEnableVertexAttribArray(1);
    gl.glEnableVertexAttribArray(2);
    gl.glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(0));
    gl.glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(16));
    gl.glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(32));

    gl.glGenTextures(1, &g_atlas);
    gl.glActiveTexture(GL_TEXTURE0);
    gl.glBindTexture(GL_TEXTURE_2D, g_atlas);
    gl.glTexStorage2D(GL_TEXTURE_2D, 1, GL_R8, kFontAtlasW, kFontAtlasH);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kFontAtlasW, kFontAtlasH, GL_RED, GL_UNSIGNED_BYTE, kFontAtlas);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    LOGI("options: the panel is ready");
    return true;
}

struct Color {
    float r, g, b, a;
};

void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, Color c, float textured) {
    const Vertex a{x0, y0, u0, v0, c.r, c.g, c.b, c.a, textured}, b{x1, y0, u1, v0, c.r, c.g, c.b, c.a, textured},
        d{x0, y1, u0, v1, c.r, c.g, c.b, c.a, textured}, e{x1, y1, u1, v1, c.r, c.g, c.b, c.a, textured};
    g_verts.insert(g_verts.end(), {a, b, d, b, e, d});
}

void box(float x0, float y0, float x1, float y1, Color c) { quad(x0, y0, x1, y1, 0, 0, 0, 0, c, 0); }

float text_width(const std::string& s, float px) {
    const float k = px / kFontSize;
    float w = 0;
    for (unsigned char ch : s)
        if (ch >= 32 && ch < 127) w += kFontGlyphs[ch - 32][6] * k;
    return w;
}

// Text with its top at y, px pixels high
void text(const std::string& s, float x, float y, float px, Color c) {
    const float k = px / kFontSize;
    for (unsigned char ch : s) {
        if (ch < 32 || ch >= 127) continue;
        const short* g = kFontGlyphs[ch - 32];
        if (g[2] > 0 && g[3] > 0) {
            const float gx = x + g[4] * k, gy = y + g[5] * k;
            quad(gx, gy, gx + g[2] * k, gy + g[3] * k, float(g[0]) / kFontAtlasW, float(g[1]) / kFontAtlasH,
                 float(g[0] + g[2]) / kFontAtlasW, float(g[1] + g[3]) / kFontAtlasH, c, 1);
        }
        x += g[6] * k;
    }
}

// `str` in lines no wider than `w` at size `px` (words kept whole; a word wider than `w` alone on its line)
std::vector<std::string> wrap(const std::string& str, float w, float px) {
    std::vector<std::string> lines;
    std::string line, word;
    auto put = [&] {
        if (word.empty()) return;
        const std::string longer = line.empty() ? word : line + " " + word;
        if (!line.empty() && text_width(longer, px) > w) {
            lines.push_back(line);
            line = word;
        } else {
            line = longer;
        }
        word.clear();
    };
    for (char ch : str) {
        if (ch == ' ') put();
        else word += ch;
    }
    put();
    if (!line.empty()) lines.push_back(line);
    return lines;
}

// The panel, laid out on a 1920x1080 frame, scaled to fit the display (w x h) and centred on it. Opaque,
// over a dark shade, and every line of its footer wrapped inside it: the game's menu showed through and
// long lines ran past its edge.
void build(const options::View& v, float scale, float w, float h) {
    const Color shade{0, 0, 0, 0.72f}, panel{0.06f, 0.07f, 0.09f, 1.0f}, chosen{0.16f, 0.36f, 0.78f, 1.0f},
        white{1, 1, 1, 1}, grey{0.78f, 0.80f, 0.84f, 1}, amber{1.0f, 0.75f, 0.25f, 1};
    const float s = scale;
    const float pw = 1240 * s, title = 88 * s, small = 26 * s, line = 36 * s;
    float row = 54 * s;
    const float W = w, H = h;  // (16:9: 1920 * s by 1080 * s)
    const float px = (W - pw) / 2, inner = pw - 80 * s;
    std::vector<std::pair<std::string, Color>> foot;
    for (const auto& l : wrap(v.help, inner, small)) foot.push_back({l, grey});
    const std::string when = v.restart ? "Changes in amber take effect at the next start." : "Changes take effect at once.";
    for (const auto& l : wrap(when, inner, small)) foot.push_back({l, v.restart ? amber : grey});
    for (const auto& l : wrap("Up/Down: choose. Left/Right or Cross: change. Circle: close and save.", inner, small))
        foot.push_back({l, grey});
    // RTE's attribution terms (its NOTICE): the title's legal notices and this panel name it
    for (const auto& l : wrap("Texture upscaling: RTE by Press5elect, with parts from OGBox by Press5elect", inner, small))
        foot.push_back({l, grey});
    // Many rows (both games found, recompiled code): the rows shrink so the footer (the controls and
    // RTE's attribution) stays on the screen
    // More rows than fit even then (the controller's): the panel shows a window of them that follows
    // the chosen row, and says which rows it shows
    const float fixed = title + 18 * s + line * float(foot.size()) + 24 * s;
    size_t first = 0, shown = v.rows.size();
    if (!v.rows.empty() && fixed + row * float(v.rows.size()) > H - 20 * s) {
        row = std::max(38 * s, (H - 20 * s - fixed) / float(v.rows.size()));
        const size_t fit = std::max<size_t>(1, size_t((H - 20 * s - fixed) / row));
        if (fit < v.rows.size()) {
            shown = fit;
            const size_t sel = size_t(std::max(0, v.selected));
            first = sel >= fit / 2 ? std::min(sel - fit / 2, v.rows.size() - fit) : 0;
        }
    }
    const float fs = std::min(34 * s, row - 12 * s);  // the rows' text
    const float ph = fixed + row * float(shown);
    const float py = std::max(10 * s, (H - ph) / 2);
    box(0, 0, W, H, shade);
    box(px, py, px + pw, py + ph, panel);
    text("Settings", px + 40 * s, py + 26 * s, 46 * s, white);
    const std::string brand = "PS5_GTALCS by Press5elect";
    text(brand, px + pw - 40 * s - text_width(brand, small), py + 40 * s, small, grey);
    if (shown < v.rows.size()) {
        const std::string where = "Rows " + std::to_string(first + 1) + "-" + std::to_string(first + shown) + " of " +
                                  std::to_string(v.rows.size());
        text(where, px + 300 * s, py + 40 * s, small, grey);
    }
    float y = py + title;
    for (size_t i = first; i < first + shown; ++i) {
        const auto& r = v.rows[i];
        if (int(i) == v.selected) box(px + 16 * s, y, px + pw - 16 * s, y + row, chosen);
        const float ty = y + (row - fs) / 2 - 4 * s;
        text(r.label, px + 40 * s, ty, fs, white);
        const std::string val = (r.can_left ? "<  " : "   ") + r.value + (r.can_right ? "  >" : "   ");
        const float vx = px + pw - 40 * s - text_width(val, fs);
        text(val, vx, ty, fs, r.pending ? amber : white);
        y += row;
    }
    y += 18 * s;
    for (const auto& [l, c] : foot) {
        text(l, px + 40 * s, y, small, c);
        y += line;
    }
}

struct Saved {
    GLint program, vao, array_buffer, active, tex0, sampler0, draw_fb, viewport[4], unpack;
    GLint blend_src_rgb, blend_dst_rgb, blend_src_a, blend_dst_a, blend_eq_rgb, blend_eq_a;
    GLboolean mask[4], blend, depth, stencil, scissor, cull;
};

void save(Saved& s) {
    gl.glGetIntegerv(GL_CURRENT_PROGRAM, &s.program);
    gl.glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &s.vao);
    gl.glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &s.array_buffer);
    gl.glGetIntegerv(GL_ACTIVE_TEXTURE, &s.active);
    gl.glActiveTexture(GL_TEXTURE0);
    gl.glGetIntegerv(GL_TEXTURE_BINDING_2D, &s.tex0);
    gl.glGetIntegerv(GL_SAMPLER_BINDING, &s.sampler0);
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &s.draw_fb);
    gl.glGetIntegerv(GL_VIEWPORT, s.viewport);
    gl.glGetIntegerv(GL_UNPACK_ALIGNMENT, &s.unpack);
    gl.glGetIntegerv(GL_BLEND_SRC_RGB, &s.blend_src_rgb);
    gl.glGetIntegerv(GL_BLEND_DST_RGB, &s.blend_dst_rgb);
    gl.glGetIntegerv(GL_BLEND_SRC_ALPHA, &s.blend_src_a);
    gl.glGetIntegerv(GL_BLEND_DST_ALPHA, &s.blend_dst_a);
    gl.glGetIntegerv(GL_BLEND_EQUATION_RGB, &s.blend_eq_rgb);
    gl.glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &s.blend_eq_a);
    gl.glGetBooleanv(GL_COLOR_WRITEMASK, s.mask);
    s.blend = gl.glIsEnabled(GL_BLEND);
    s.depth = gl.glIsEnabled(GL_DEPTH_TEST);
    s.stencil = gl.glIsEnabled(GL_STENCIL_TEST);
    s.scissor = gl.glIsEnabled(GL_SCISSOR_TEST);
    s.cull = gl.glIsEnabled(GL_CULL_FACE);
}

void restore(const Saved& s) {
    auto set = [](GLenum cap, GLboolean on) { on ? gl.glEnable(cap) : gl.glDisable(cap); };
    set(GL_BLEND, s.blend);
    set(GL_DEPTH_TEST, s.depth);
    set(GL_STENCIL_TEST, s.stencil);
    set(GL_SCISSOR_TEST, s.scissor);
    set(GL_CULL_FACE, s.cull);
    gl.glBlendFuncSeparate(GLenum(s.blend_src_rgb), GLenum(s.blend_dst_rgb), GLenum(s.blend_src_a), GLenum(s.blend_dst_a));
    gl.glBlendEquationSeparate(GLenum(s.blend_eq_rgb), GLenum(s.blend_eq_a));
    gl.glColorMask(s.mask[0], s.mask[1], s.mask[2], s.mask[3]);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, s.unpack);
    gl.glViewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(s.draw_fb));
    gl.glActiveTexture(GL_TEXTURE0);
    gl.glBindTexture(GL_TEXTURE_2D, GLuint(s.tex0));
    gl.glBindSampler(0, GLuint(s.sampler0));
    gl.glActiveTexture(GLenum(s.active));
    gl.glBindVertexArray(GLuint(s.vao));
    gl.glBindBuffer(GL_ARRAY_BUFFER, GLuint(s.array_buffer));
    gl.glUseProgram(GLuint(s.program));
}

}  // namespace

void draw(int w, int h, void* (*get_proc)(const char*)) {
    if (g_failed || w <= 0 || h <= 0 || !options::is_open()) return;
    if (!gl.glGetIntegerv) {
#define OD_LOAD(name, type) gl.name = reinterpret_cast<type>(get_proc(#name)); if (!gl.name) { LOGE("options: no " #name); g_failed = true; return; }
        OD_FUNCS(OD_LOAD)
    }
    Saved s{};
    save(s);
    if (!g_ready) {
        g_ready = setup();
        if (!g_ready) {
            g_failed = true;
            restore(s);
            return;
        }
    }
    g_verts.clear();
    build(options::view(), std::min(float(w) / 1920.0f, float(h) / 1080.0f), float(w), float(h));

    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    gl.glViewport(0, 0, w, h);
    gl.glDisable(GL_DEPTH_TEST);
    gl.glDisable(GL_STENCIL_TEST);
    gl.glDisable(GL_SCISSOR_TEST);
    gl.glDisable(GL_CULL_FACE);
    gl.glEnable(GL_BLEND);
    gl.glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl.glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.glUseProgram(g_program);
    gl.glUniform2f(g_screen, float(w), float(h));
    gl.glActiveTexture(GL_TEXTURE0);
    gl.glBindTexture(GL_TEXTURE_2D, g_atlas);
    gl.glBindSampler(0, 0);
    gl.glBindVertexArray(g_vao);
    gl.glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    gl.glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(g_verts.size() * sizeof(Vertex)), g_verts.data(), GL_STREAM_DRAW);
    gl.glDrawArrays(GL_TRIANGLES, 0, GLsizei(g_verts.size()));
    restore(s);
}

}  // namespace lcs::gfx::options_draw
