// PS5_GTALCS - checks the ETC1 decoder against the GL driver's ETC2 decoder (ETC2 decodes every
// valid ETC1 block the same way). Random blocks; differential blocks whose second colour would
// overflow are skipped, as those are ETC2's extra modes and not valid ETC1.
//   etc1-check [blocks]   (needs an EGL driver with ES 3.0, e.g. Mesa surfaceless)
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/etc1.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <cstdio>
#include <cstdlib>
#include <random>
#include <utility>
#include <vector>

namespace {

bool valid_etc1(const unsigned char* b) {
    if (!(b[3] & 2)) return true;  // individual mode
    for (int c = 0; c < 3; ++c) {
        int v = b[c] >> 3, d = b[c] & 7;
        if (d >= 4) d -= 8;
        if (v + d < 0 || v + d > 31) return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    int blocks_side = argc > 1 ? std::atoi(argv[1]) : 64;
    EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    if (!eglInitialize(dpy, nullptr, nullptr)) return std::puts("no EGL display"), 2;
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint cfg_attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n);
    const EGLint ctx_attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, n ? cfg : EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctx_attr);
    if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) return std::puts("no context"), 2;

    int w = blocks_side * 4, h = blocks_side * 4;
    std::vector<unsigned char> data(lcs::etc1::size(w, h));
    std::mt19937 rng(1234);
    for (size_t i = 0; i < data.size(); i += 8) {
        do {
            for (int k = 0; k < 8; ++k) data[i + k] = static_cast<unsigned char>(rng());
        } while (!valid_etc1(&data[i]));
    }
    std::vector<unsigned char> mine(size_t(w) * h * 3);
    lcs::etc1::decode(data.data(), w, h, mine.data());

    GLuint tex, fbo;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB8_ETC2, w, h, 0, GLsizei(data.size()), data.data());
    if (glGetError()) return std::puts("the driver refused the ETC2 upload"), 2;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    // Draw the texture 1:1 into an RGBA8 target and read that back.
    GLuint target;
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return std::puts("no framebuffer"), 2;
    const char* vs = "#version 300 es\nvoid main(){vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1)*4.0-1.0;gl_Position=vec4(p,0,1);}";
    const char* fs = "#version 300 es\nprecision highp float;uniform sampler2D t;out vec4 o;"
                     "void main(){o=texelFetch(t,ivec2(gl_FragCoord.xy),0);}";
    GLuint prog = glCreateProgram();
    for (auto [type, src] : {std::pair{GL_VERTEX_SHADER, vs}, std::pair{GL_FRAGMENT_SHADER, fs}}) {
        GLuint sh = glCreateShader(type);
        glShaderSource(sh, 1, &src, nullptr);
        glCompileShader(sh);
        glAttachShader(prog, sh);
    }
    glLinkProgram(prog);
    glUseProgram(prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glViewport(0, 0, w, h);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    std::vector<unsigned char> ref(size_t(w) * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, ref.data());
    size_t bad = 0;
    for (size_t p = 0; p < size_t(w) * h; ++p)
        for (int c = 0; c < 3; ++c)
            if (mine[p * 3 + c] != ref[p * 4 + c] && bad++ < 5)
                std::printf("pixel %zu channel %d: mine %d, driver %d\n", p, c, mine[p * 3 + c], ref[p * 4 + c]);
    std::printf("%d blocks, %zu channel values differ\n", blocks_side * blocks_side, bad);
    return bad ? 1 : 0;
}
