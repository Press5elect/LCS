// PS5_GTALCS - the Vulkan renderer's GL objects and state, shared by its source files (gl_vk*.cpp).
// Every GL entry point takes the one lock (g_lock) and works on the calling thread's current
// context. Objects (textures, buffers, renderbuffers, shaders, programs, framebuffers) are shared
// by every context, as the titles' shared contexts expect; vertex arrays belong to a context.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "gfx/vk/gl_vk.h"
#include "gfx/vk/glsl_vk.h"
#include "gfx/vk/vk_dev.h"

#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace lcs::glvk {

using vkr::vk;

constexpr int kMaxAttribs = 16;
constexpr int kMaxUnits = 32;

extern std::recursive_mutex g_lock;

// ---- objects ----------------------------------------------------------------------------------

struct Image {  // a VkImage and what GL needs to know of it
    vkr::Img img;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    int w = 0, h = 0, levels = 1, layers = 1;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageLayout rest = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;  // between uses
    std::uint64_t id = 0;  // unique for the process (views remember what they were made from)
    bool cube = false;
    VkImageView attach_view[16] = {};     // per level, layer 0
    VkImageView attach_face[16][6] = {};  // cube maps: per level and face
    ~Image();
    VkImageView attachment(int level, int face);
};

void to_layout(Image& i, VkImageLayout to);  // outside a render pass
std::shared_ptr<Image> image_new(VkFormat f, int w, int h, int levels, bool cube, VkSampleCountFlagBits samples,
                                 VkImageUsageFlags usage);

struct Texture {
    GLuint name = 0;
    GLenum target = 0;  // GL_TEXTURE_2D or GL_TEXTURE_CUBE_MAP, from the first bind
    std::shared_ptr<Image> image;
    GLenum internal = 0;          // the GL format the game gave (for queries)
    VkComponentMapping swizzle{};  // LUMINANCE, ALPHA, ...
    int w = 0, h = 0;             // level 0
    std::uint32_t defined = 0;    // levels given data or storage (bit per level, cube: all faces)
    bool immutable = false;
    int immutable_levels = 0;
    // sampling
    GLenum min_filter = GL_NEAREST_MIPMAP_LINEAR, mag_filter = GL_LINEAR;
    GLenum wrap_s = GL_REPEAT, wrap_t = GL_REPEAT, wrap_r = GL_REPEAT;
    float anisotropy = 1.0f, min_lod = -1000.0f, max_lod = 1000.0f;
    int base_level = 0, max_level = 1000;
    GLenum compare_mode = GL_NONE, compare_func = GL_LEQUAL;
    VkImageView view = VK_NULL_HANDLE;  // for sampling; made again when the image or swizzle changes
    int view_levels = 0;
    std::uint64_t view_image = 0;
    ~Texture();
};

struct Renderbuffer {
    GLuint name = 0;
    GLenum internal = 0;
    int w = 0, h = 0, samples = 0;
    std::shared_ptr<Image> image;
};

struct Buffer {
    GLuint name = 0;
    vkr::Buf b;
    std::size_t size = 0;
    GLenum usage = GL_STATIC_DRAW;
    std::uint64_t last_use = 0;  // the serial of the last frame that read it
    std::uint64_t last_write = 0;  // the serial of the last frame that copied into it on the GPU
    std::vector<std::uint8_t> shadow;  // a copy of the contents (buffers up to kShadowMax)
    // glMapBufferRange
    bool mapped = false;
    GLbitfield map_access = 0;
    std::size_t map_offset = 0, map_length = 0;
    std::vector<std::uint8_t> map_copy;
    ~Buffer();
};
constexpr std::size_t kShadowMax = 1u << 20;

struct Attachment {
    GLenum type = GL_NONE;  // GL_TEXTURE or GL_RENDERBUFFER
    std::shared_ptr<Texture> tex;
    std::shared_ptr<Renderbuffer> rb;
    int level = 0, face = 0;
    int samples = 0;  // EXT_multisampled_render_to_texture
    std::shared_ptr<Image> ms;  // its multisampled image (made on use)
    bool any() const { return tex || rb; }
};

// Framebuffer versions from one counter: a new framebuffer made where a deleted one was never
// matches the deleted one's open render pass
inline std::uint32_t next_fb_version() {
    static std::atomic<std::uint32_t> n{0};
    return ++n;
}

struct Framebuffer {
    GLuint name = 0;
    Attachment color, depth, stencil;
    std::uint32_t version = next_fb_version();  // changes with every attachment change
};

struct Shader {
    GLuint name = 0;
    GLenum type = 0;
    std::string source;
    bool compiled = false;
    std::string log;
    bool delete_pending = false;
    int attached = 0;
};

struct PipelineKey {
    VkFormat color = VK_FORMAT_UNDEFINED, depth = VK_FORMAT_UNDEFINED;
    std::uint8_t samples = 1, topology_class = 0, alpha_to_coverage = 0, has_stencil = 0;
    bool operator==(const PipelineKey& o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
};

struct Program {
    GLuint name = 0;
    std::vector<std::shared_ptr<Shader>> shaders;
    std::map<std::string, int> bound_attribs;
    bool linked = false, validated = false;
    bool runnable = false;  // an executable from the last link that worked (GL keeps it through a failed relink)
    std::string log;
    glsl_vk::Program p;
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    std::vector<std::uint8_t> blob;  // the uniform block
    bool blob_dirty = true;
    vkr::Slice blob_slice{};
    std::uint64_t blob_serial = 0;
    std::vector<int> sampler_unit;  // per location (sampler elements): the texture unit
    std::vector<std::pair<int, int>> locations;  // location -> (uniform index, element)
    std::unordered_map<std::string, int> location_of;
    std::vector<std::pair<PipelineKey, VkPipeline>> pipelines;
    std::uint32_t attrib_mask = 0;  // locations the vertex shader reads
    bool delete_pending = false;
    int users = 0;
    ~Program();
};

struct VertexAttrib {
    bool enabled = false;
    GLint size = 4;
    GLenum type = GL_FLOAT;
    bool normalized = false, integer = false;
    GLsizei stride = 0;
    const void* pointer = nullptr;  // an offset when buffer is set
    std::shared_ptr<Buffer> buffer;
    GLuint divisor = 0;
};

struct VertexArray {
    GLuint name = 0;
    VertexAttrib attribs[kMaxAttribs];
    std::shared_ptr<Buffer> elements;
};

// ---- the context ------------------------------------------------------------------------------

struct Unit {
    std::shared_ptr<Texture> tex2d, cube;
};

struct State {
    // bindings
    std::shared_ptr<Buffer> array_buffer;
    std::shared_ptr<Buffer> copy_read, copy_write, pixel_pack, pixel_unpack, uniform_buffer;
    std::shared_ptr<Program> program;
    std::shared_ptr<Framebuffer> draw_fb, read_fb;  // null: the default framebuffer
    std::shared_ptr<Renderbuffer> renderbuffer;
    VertexArray* vao = nullptr;
    Unit units[kMaxUnits];
    int active_unit = 0;
    // fixed functions
    bool blend = false, depth_test = false, stencil_test = false, scissor_test = false, cull = false;
    bool dither = true, poly_offset = false, a2c = false, sample_coverage = false, rasterizer_discard = false;
    bool primitive_restart = false;
    GLenum blend_src_rgb = GL_ONE, blend_dst_rgb = GL_ZERO, blend_src_a = GL_ONE, blend_dst_a = GL_ZERO;
    GLenum blend_eq_rgb = GL_FUNC_ADD, blend_eq_a = GL_FUNC_ADD;
    float blend_color[4] = {0, 0, 0, 0};
    bool color_mask[4] = {true, true, true, true};
    bool depth_mask = true;
    GLenum depth_func = GL_LESS;
    float depth_near = 0, depth_far = 1;
    struct Face {
        GLenum func = GL_ALWAYS;
        GLint ref = 0;
        GLuint mask = ~0u, write = ~0u;
        GLenum fail = GL_KEEP, zfail = GL_KEEP, zpass = GL_KEEP;
    } front, back;
    GLenum cull_mode = GL_BACK, front_face = GL_CCW;
    float poly_factor = 0, poly_units = 0, line_width = 1;
    GLint viewport[4] = {0, 0, 0, 0};
    GLint scissor[4] = {0, 0, 0, 0};
    float clear_color[4] = {0, 0, 0, 0};
    float clear_depth = 1;
    GLint clear_stencil = 0;
    GLint pack_alignment = 4, unpack_alignment = 4, unpack_row_length = 0;
    float generic[kMaxAttribs][4];
    GLenum generate_mipmap_hint = GL_DONT_CARE, derivative_hint = GL_DONT_CARE;
    GLenum error = GL_NO_ERROR;
    float sample_coverage_value = 1;
    bool sample_coverage_invert = false;
    GLenum read_buffer = GL_BACK;
};

struct Context {
    State s;
    VertexArray default_vao;
    std::unordered_map<GLuint, std::unique_ptr<VertexArray>> vaos;
    GLuint next_vao = 1;
    Context();
};

Context& ctx();  // the current context (a dummy that records errors when none is current)
void set_error(GLenum e);

// ---- shared names -----------------------------------------------------------------------------

template <typename T>
struct Names {
    std::unordered_map<GLuint, std::shared_ptr<T>> map;
    GLuint next = 1;
    GLuint gen() {
        while (map.count(next) || next == 0) ++next;
        map[next];  // reserved, made on first bind
        return next++;
    }
    std::shared_ptr<T> get(GLuint n) const {
        auto it = map.find(n);
        return it == map.end() ? nullptr : it->second;
    }
    bool known(GLuint n) const { return map.count(n) != 0; }
};

struct Shared {
    Names<Texture> textures;
    Names<Buffer> buffers;
    Names<Renderbuffer> renderbuffers;
    Names<Framebuffer> framebuffers;
    std::unordered_map<GLuint, std::shared_ptr<Shader>> shaders;
    std::unordered_map<GLuint, std::shared_ptr<Program>> programs;
    GLuint next_shader_program = 1;
};
extern Shared g_shared;

// ---- the device side --------------------------------------------------------------------------

struct Default {  // the default framebuffer
    std::shared_ptr<Image> color, depth;
    int w = 0, h = 0;
};
extern Default g_default;

struct Dummy {  // what incomplete textures read: (0, 0, 0, 1)
    std::shared_ptr<Image> img2d, cube;
    VkImageView view2d = VK_NULL_HANDLE, viewcube = VK_NULL_HANDLE;
};
extern Dummy g_dummy;

extern VkDescriptorSetLayout g_set_layout;
extern VkPipelineLayout g_pipeline_layout;
extern VkPipelineCache g_pipeline_cache;
extern Stats g_stats;

void end_pass();  // ends the open render pass, if any
bool in_pass();
void invalidate_pass_if_uses(const Image* img);  // a write outside the pass to an image it uses
VkSampler sampler_for(const Texture& t);
bool texture_complete(Texture& t);
VkImageView texture_view(Texture& t);
std::shared_ptr<Texture> texture_for(GLenum target, bool create = true);
VkFormat vertex_format(GLint size, GLenum type, bool normalized, bool integer);
void buffer_write(Buffer& b, std::size_t off, const void* data, std::size_t n);
void destroy_view(VkImageView v);
void program_release(Program& p);
void fb_attachments(const std::shared_ptr<Framebuffer>& fb, Image*& color, VkImageView& color_view,
                    Image*& resolve, VkImageView& resolve_view, Image*& depth, VkImageView& depth_view,
                    int& w, int& h);
// Texel formats
struct PixelFormat {
    VkFormat vk = VK_FORMAT_UNDEFINED;
    VkComponentMapping swizzle{};
    int src_bytes = 4;   // per pixel as the game gives it
    int dst_bytes = 4;   // per pixel in the image
    int convert = 0;     // 0: copy; 1: RGB8 -> RGBA8; 2: 4444 -> RGBA8; 3: 5551 -> RGBA8; 4: 565 -> RGBA8;
                         // 5: depth uint -> float; 6: RGBA8 -> 4444; 7: RGBA8 -> 5551; 8: RGB8 -> 565
    bool depth = false, stencil = false, compressed = false;
    int block = 1, block_bytes = 0;  // compressed
};
bool pixel_format(GLenum internal, GLenum format, GLenum type, PixelFormat& out);
bool renderbuffer_format(GLenum internal, VkFormat& f, VkImageAspectFlags& aspect);

void settle();         // images uploads left in TRANSFER_DST back to their resting layout
void cb_reset();       // the command buffer was submitted: dynamic state is unknown again
// The read framebuffer's colour image (resolved when multisampled), in TRANSFER_SRC; to_layout(rest) after
Image* read_color(int& w, int& h);
void* obj_proc(const char* name);
void* draw_proc(const char* name);
void* state_proc(const char* name);
bool device_objects_init();
void device_objects_destroy();

}  // namespace lcs::glvk
