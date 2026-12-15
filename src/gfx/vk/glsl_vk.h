// PS5_GTALCS - OpenGL ES shaders (GLSL ES 1.00 and 3.00) made into Vulkan SPIR-V for the Vulkan
// renderer. A program's two stages are rewritten together into GLSL 4.50: the loose uniforms go
// into one std140 block (set 0, binding 0) shared by both stages, the samplers take bindings 1..,
// attributes the locations GL gave them, varyings matching locations by name. glslang compiles
// the result. Nothing here knows about Vulkan objects: it gives SPIR-V and the program's layout.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace lcs::glsl_vk {

constexpr unsigned kMaxSamplers = 16;  // bindings 1..16

// A uniform as GL reports it (glGetActiveUniform) and where its value lives
struct Uniform {
    std::string name;   // without [0]
    unsigned gl_type;   // GL_FLOAT_VEC4, GL_SAMPLER_2D, ...
    int array = 1;      // elements (1: not an array)
    int location = 0;   // the first element's location; element i is location + i
    // non-samplers: in the std140 block
    unsigned offset = 0, stride = 0;  // stride: one array element
    int columns = 1, rows = 1;        // matrices: columns of `rows` floats, 16 bytes apart
    bool is_int = false;              // int/bool (stored as 32-bit integers)
    // samplers
    bool sampler = false, cube = false;
    unsigned binding = 0;
};

struct Attribute {
    std::string name;
    unsigned gl_type;
    int location;
};

struct Program {
    std::vector<std::uint32_t> vs, fs;  // SPIR-V
    std::vector<Uniform> uniforms;      // in location order
    std::vector<Attribute> attributes;  // active ones (declared by the vertex shader)
    unsigned block_size = 0;            // the uniform block's size (0: no block)
    std::string log;                    // the link log (errors and warnings)
};

// Compiles and links a program. `bound` are the glBindAttribLocation names. False: `out.log`
// says why.
bool link(const std::string& vs_source, const std::string& fs_source, const std::map<std::string, int>& bound,
          Program& out);

// Checks one stage on its own (glCompileShader): GLSL ES syntax only.
bool compile_check(bool vertex, const std::string& source, std::string& log);

// GL type enum names for tests and logs
const char* type_name(unsigned gl_type);

}  // namespace lcs::glsl_vk
