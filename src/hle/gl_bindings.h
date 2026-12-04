// PS5_GTALCS - the buffer bindings the GL layers need, kept here instead of asked of the driver.
//
// The layers need two bindings: GL_ARRAY_BUFFER's (is a vertex pointer an offset or an address?)
// and GL_ELEMENT_ARRAY_BUFFER's (the same for every glDrawElements). glthread answers the first
// from its own records but not the second: asking it made the game's thread wait for the driver
// to carry out every queued call, at every draw (hundreds a frame). The game's own glBindBuffer,
// glBindVertexArrayOES and deletions pass through the layers, so the bindings are followed here:
// the element array buffer per vertex array object (it is part of the VAO's state), and both per
// thread (each thread has its own context current).
// With LCS_CHECK_BINDINGS set (the PC test builds), every answer is compared with the driver's.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/log.h"

#include <cstdlib>
#include <unordered_map>

namespace lcs::gl_bindings {

constexpr unsigned kArrayBuffer = 0x8892, kElementArrayBuffer = 0x8893;
constexpr unsigned kArrayBufferBinding = 0x8894, kElementArrayBufferBinding = 0x8895;

struct State {
    unsigned array = 0, vao = 0;
    int unpack_alignment = 4;  // GL_UNPACK_ALIGNMENT (glPixelStorei), for the layers' own uploads
    std::unordered_map<unsigned, unsigned> element;  // VAO (0: the default one) -> element array buffer
};
inline State& state() {
    thread_local State s;
    return s;
}

inline void bind_buffer(unsigned target, unsigned buffer) {
    State& s = state();
    if (target == kArrayBuffer) s.array = buffer;
    else if (target == kElementArrayBuffer) s.element[s.vao] = buffer;
}
inline void pixel_store(unsigned pname, int value) {
    if (pname == 0x0CF5) state().unpack_alignment = value;  // GL_UNPACK_ALIGNMENT
}
inline int unpack_alignment() { return state().unpack_alignment; }
inline void bind_vertex_array(unsigned vao) { state().vao = vao; }
// A deleted buffer is unbound from GL_ARRAY_BUFFER and from the bound VAO (the GLES rule)
inline void delete_buffers(int n, const unsigned* buffers) {
    if (!buffers) return;
    State& s = state();
    for (int i = 0; i < n; ++i) {
        if (!buffers[i]) continue;
        if (s.array == buffers[i]) s.array = 0;
        auto it = s.element.find(s.vao);
        if (it != s.element.end() && it->second == buffers[i]) it->second = 0;
    }
}
inline void delete_vertex_arrays(int n, const unsigned* vaos) {
    if (!vaos) return;
    State& s = state();
    for (int i = 0; i < n; ++i) {
        if (!vaos[i]) continue;
        s.element.erase(vaos[i]);
        if (s.vao == vaos[i]) s.vao = 0;
    }
}

// binding: GL_ARRAY_BUFFER_BINDING or GL_ELEMENT_ARRAY_BUFFER_BINDING. ask: the driver's
// glGetIntegerv, used only for the check.
template <class Ask>
unsigned bound(unsigned binding, Ask ask) {
    State& s = state();
    unsigned v = 0;
    if (binding == kArrayBufferBinding) {
        v = s.array;
    } else {
        auto it = s.element.find(s.vao);
        v = it == s.element.end() ? 0 : it->second;
    }
    static const bool check = std::getenv("LCS_CHECK_BINDINGS") != nullptr;
    if (check) {
        const unsigned driver = ask(binding);
        if (driver != v) LOGE("gl: binding 0x%x followed as %u, the driver has %u", binding, v, driver);
    }
    return v;
}

}  // namespace lcs::gl_bindings
