// PS5_GTALCS - multisample anti-aliasing for the game's 3D scene, in both titles' GL layers.
//
// The game draws its scene into a framebuffer of its own (a colour texture and a depth/stencil
// renderbuffer), and a later pass reads that texture to put it on the screen. MSAA goes there:
// a framebuffer whose colour attachment is a texture covering at least a fifth of the screen gets
// the texture attached with glFramebufferTexture2DMultisampleEXT (EXT_multisampled_render_to_texture:
// the driver draws into a multisampled copy and resolves it into the texture when the game reads
// it), and every renderbuffer attached beside it is stored multisampled with the same sample
// count. Small framebuffers (the 400x400 reflection) stay as they are.
//
// The GL layers call the on_* functions in place of the game's calls; each returns true when it
// made the call itself. Everything is a pass-through while MSAA is off (samples < 2) or the driver
// lacks the extension.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

namespace lcs::gl_msaa {

// The setting, before the GL layer loads: samples 0 or 1 off, else 2, 4 or 8 (lowered to what the
// driver allows); screen_w/h: the size the game draws to.
void request(int samples, int screen_w, int screen_h);
// From the GL layer's load(), with the context current: get_proc gives the host GL's entry points.
// Logs what it did.
void init(void* (*get_proc)(const char*));
int samples();  // 0 when off

void on_bind_framebuffer(unsigned target, unsigned fbo);
void on_bind_renderbuffer(unsigned target, unsigned rb);
bool on_framebuffer_texture2d(unsigned target, unsigned attachment, unsigned textarget, unsigned tex, int level);
bool on_framebuffer_renderbuffer(unsigned target, unsigned attachment, unsigned rbtarget, unsigned rb);
bool on_renderbuffer_storage(unsigned target, unsigned internalformat, int w, int h);
void on_delete_framebuffers(int n, const unsigned* fbos);
void on_delete_renderbuffers(int n, const unsigned* rbs);

}  // namespace lcs::gl_msaa
