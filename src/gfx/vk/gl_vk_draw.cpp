// PS5_GTALCS - the Vulkan renderer's drawing: render passes (dynamic rendering, begun when the
// first draw or clear needs one), pipelines (one per program and attachment formats; every other
// state dynamic), vertex input, uniforms and textures (push descriptors), clears, reads and copies.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/vk/gl_vk_int.h"

#include "core/log.h"

#include <algorithm>
#include <climits>

namespace lcs::glvk {

#define GLVK_LOCK std::lock_guard<std::recursive_mutex> glvk_lk(g_lock)

Default g_default;
Dummy g_dummy;
VkDescriptorSetLayout g_set_layout = VK_NULL_HANDLE;
VkPipelineLayout g_pipeline_layout = VK_NULL_HANDLE;
VkPipelineCache g_pipeline_cache = VK_NULL_HANDLE;
Stats g_stats;

namespace {

vkr::Buf g_null_vb;  // binds the gaps between vertex bindings

// ---- the render pass --------------------------------------------------------------------------

struct Pass {
    bool open = false;
    const Framebuffer* fb = nullptr;  // null: the default framebuffer
    std::uint32_t version = 0;
    Image *color = nullptr, *resolve = nullptr, *depth = nullptr;
    VkImageView color_view = VK_NULL_HANDLE, resolve_view = VK_NULL_HANDLE, depth_view = VK_NULL_HANDLE;
    int w = 0, h = 0;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    bool has_stencil = false;
} g_pass;

// The dynamic state last set on the command buffer
struct Dyn {
    bool valid = false;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkViewport vp{};
    VkRect2D sc{};
    float line_width = -1;
    float bias[3] = {-1, -1, -1};
    float blend_const[4] = {-1, -1, -1, -1};
    std::uint32_t cmp_mask[2] = {}, write_mask[2] = {}, ref[2] = {};
    VkCullModeFlags cull = 0xFF;
    VkFrontFace front = VK_FRONT_FACE_MAX_ENUM;
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    int depth_test = -1, depth_write = -1, stencil_test = -1, bias_enable = -1;
    VkCompareOp depth_op = VK_COMPARE_OP_MAX_ENUM;
    VkStencilOp sop[2][3] = {};
    VkCompareOp sfunc[2] = {};
    int blend_enable = -1;
    VkColorBlendEquationEXT eq{};
    VkColorComponentFlags wmask = 0xFF;
    std::vector<VkVertexInputBindingDescription2EXT> vb;
    std::vector<VkVertexInputAttributeDescription2EXT> va;
} g_dyn;

}  // namespace

void cb_reset() {
    g_dyn = Dyn{};
}

bool in_pass() { return g_pass.open; }

void end_pass() {
    if (!g_pass.open) return;
    VkCommandBuffer cb = vkr::cmd();
    vk.vkCmdEndRendering(cb);
    g_pass.open = false;
    for (Image* i : {g_pass.color, g_pass.resolve, g_pass.depth})
        if (i && i->layout != i->rest) {
            vkr::image_barrier(cb, i->img.img, i->aspect, i->layout, i->rest);
            i->layout = i->rest;
        }
    g_pass = Pass{};
}

void invalidate_pass_if_uses(const Image* img) {
    if (g_pass.open && (g_pass.color == img || g_pass.resolve == img || g_pass.depth == img)) end_pass();
}

namespace {

struct ClearReq {
    GLbitfield mask = 0;
    float color[4] = {};
    float depth = 1;
    std::uint32_t stencil = 0;
};

// The render pass for the current draw framebuffer: the open one, or a new one (with `clear` as
// its load operations when given)
bool ensure_pass(const ClearReq* clear = nullptr) {
    State& s = ctx().s;
    const Framebuffer* fb = s.draw_fb.get();
    const std::uint32_t version = fb ? fb->version : 0;
    if (g_pass.open && g_pass.fb == fb && g_pass.version == version && !clear) return true;
    end_pass();
    settle();
    Pass p;
    p.fb = fb;
    p.version = version;
    fb_attachments(s.draw_fb, p.color, p.color_view, p.resolve, p.resolve_view, p.depth, p.depth_view, p.w, p.h);
    if (!p.color && !p.depth) return false;
    if (p.w <= 0 || p.h <= 0) return false;
    p.samples = p.color ? p.color->samples : p.depth->samples;
    p.has_stencil = p.depth && (p.depth->aspect & VK_IMAGE_ASPECT_STENCIL_BIT);
    VkCommandBuffer cb = vkr::cmd();
    auto to = [&](Image* i, VkImageLayout l) {
        if (i && i->layout != l) {
            vkr::image_barrier(cb, i->img.img, i->aspect, i->layout, l);
            i->layout = l;
        }
    };
    to(p.color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    to(p.resolve, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    to(p.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo sa{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {std::uint32_t(p.w), std::uint32_t(p.h)}};
    ri.layerCount = 1;
    if (p.color) {
        ca.imageView = p.color_view;
        ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = clear && (clear->mask & GL_COLOR_BUFFER_BIT) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (clear) std::memcpy(ca.clearValue.color.float32, clear->color, 16);
        if (p.resolve) {
            ca.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            ca.resolveImageView = p.resolve_view;
            ca.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
    }
    if (p.depth) {
        if (p.depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) {
            da.imageView = p.depth_view;
            da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            da.loadOp = clear && (clear->mask & GL_DEPTH_BUFFER_BIT) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            if (clear) da.clearValue.depthStencil.depth = clear->depth;
            ri.pDepthAttachment = &da;
        }
        if (p.has_stencil) {
            sa.imageView = p.depth_view;
            sa.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            sa.loadOp = clear && (clear->mask & GL_STENCIL_BUFFER_BIT) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            sa.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            if (clear) sa.clearValue.depthStencil.stencil = clear->stencil;
            ri.pStencilAttachment = &sa;
        }
    }
    vk.vkCmdBeginRendering(cb, &ri);
    p.open = true;
    g_pass = p;
    ++g_stats.passes;
    return true;
}

// ---- conversions ------------------------------------------------------------------------------

VkBlendFactor blend_factor(GLenum f) {
    switch (f) {
    case GL_ZERO: return VK_BLEND_FACTOR_ZERO;
    case GL_ONE: return VK_BLEND_FACTOR_ONE;
    case GL_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
    case GL_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case GL_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
    case GL_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case GL_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case GL_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
    case GL_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case GL_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case GL_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case GL_CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case GL_ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    case GL_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    default: return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp blend_op(GLenum e) {
    switch (e) {
    case GL_FUNC_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
    case GL_FUNC_REVERSE_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case GL_MIN: return VK_BLEND_OP_MIN;
    case GL_MAX: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

VkStencilOp stencil_op(GLenum o) {
    switch (o) {
    case GL_ZERO: return VK_STENCIL_OP_ZERO;
    case GL_REPLACE: return VK_STENCIL_OP_REPLACE;
    case GL_INCR: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case GL_DECR: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case GL_INVERT: return VK_STENCIL_OP_INVERT;
    case GL_INCR_WRAP: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case GL_DECR_WRAP: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}

VkCompareOp compare_op(GLenum f) { return f >= GL_NEVER && f <= GL_ALWAYS ? VkCompareOp(f - GL_NEVER) : VK_COMPARE_OP_ALWAYS; }

int topology_class(GLenum mode) {
    switch (mode) {
    case GL_POINTS: return 0;
    case GL_LINES: case GL_LINE_STRIP: case GL_LINE_LOOP: return 1;
    default: return 2;
    }
}

VkPrimitiveTopology topology(GLenum mode) {
    switch (mode) {
    case GL_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case GL_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case GL_LINE_STRIP: case GL_LINE_LOOP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case GL_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case GL_TRIANGLE_FAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

int type_size(GLenum t) {
    switch (t) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: case GL_HALF_FLOAT_OES: return 2;
    default: return 4;
    }
}

}  // namespace

VkFormat vertex_format(GLint size, GLenum type, bool norm, bool integer) {
    static const VkFormat f32[] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
    static const VkFormat u8n[] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
    static const VkFormat u8s[] = {VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8A8_USCALED};
    static const VkFormat u8i[] = {VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT};
    static const VkFormat s8n[] = {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8A8_SNORM};
    static const VkFormat s8s[] = {VK_FORMAT_R8_SSCALED, VK_FORMAT_R8G8_SSCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R8G8B8A8_SSCALED};
    static const VkFormat s8i[] = {VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT};
    static const VkFormat u16n[] = {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM};
    static const VkFormat u16s[] = {VK_FORMAT_R16_USCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16A16_USCALED};
    static const VkFormat u16i[] = {VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT};
    static const VkFormat s16n[] = {VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16A16_SNORM};
    static const VkFormat s16s[] = {VK_FORMAT_R16_SSCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED};
    static const VkFormat s16i[] = {VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT};
    static const VkFormat f16[] = {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT};
    static const VkFormat u32i[] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT};
    static const VkFormat s32i[] = {VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32A32_SINT};
    if (size < 1 || size > 4) return VK_FORMAT_UNDEFINED;
    const int i = size - 1;
    switch (type) {
    case GL_FLOAT: return f32[i];
    case GL_UNSIGNED_BYTE: return integer ? u8i[i] : norm ? u8n[i] : u8s[i];
    case GL_BYTE: return integer ? s8i[i] : norm ? s8n[i] : s8s[i];
    case GL_UNSIGNED_SHORT: return integer ? u16i[i] : norm ? u16n[i] : u16s[i];
    case GL_SHORT: return integer ? s16i[i] : norm ? s16n[i] : s16s[i];
    case GL_HALF_FLOAT: case GL_HALF_FLOAT_OES: return f16[i];
    case GL_UNSIGNED_INT: return integer ? u32i[i] : VK_FORMAT_UNDEFINED;
    case GL_INT: return integer ? s32i[i] : VK_FORMAT_UNDEFINED;
    default: return VK_FORMAT_UNDEFINED;
    }
}

namespace {

// ---- pipelines --------------------------------------------------------------------------------

VkPipeline pipeline_for(Program& p, const PipelineKey& k) {
    for (auto& [key, pl] : p.pipelines)
        if (key == k) return pl;
    VkPipelineShaderStageCreateInfo st[2]{};
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = p.vs;
    st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = p.fs;
    st[1].pName = "main";
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = k.topology_class == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
                  : k.topology_class == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VkSampleCountFlagBits(k.samples);
    ms.alphaToCoverageEnable = k.alpha_to_coverage;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = k.color ? 1 : 0;
    cb.pAttachments = &cba;
    static const VkDynamicState dyn[] = {
        VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT, VK_DYNAMIC_STATE_LINE_WIDTH,
        VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE,
        VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
        VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT,
        VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT, VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT,
        VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = std::uint32_t(std::size(dyn));
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rci{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rci.colorAttachmentCount = k.color ? 1 : 0;
    rci.pColorAttachmentFormats = &k.color;
    rci.depthAttachmentFormat = k.depth;
    rci.stencilAttachmentFormat = k.has_stencil ? k.depth : VK_FORMAT_UNDEFINED;
    if (k.depth == VK_FORMAT_S8_UINT) rci.depthAttachmentFormat = VK_FORMAT_UNDEFINED;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci};
    gp.stageCount = 2;
    gp.pStages = st;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pDepthStencilState = &ds;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dy;
    gp.layout = g_pipeline_layout;
    VkPipeline pl = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateGraphicsPipelines(vkr::g.dev, g_pipeline_cache, 1, &gp, nullptr, &pl);
    if (r != VK_SUCCESS) {
        LOGE("vk: a pipeline for program %u could not be made (%d)", p.name, int(r));
        return VK_NULL_HANDLE;
    }
    p.pipelines.push_back({k, pl});
    ++g_stats.pipelines;
    return pl;
}

// ---- dynamic state ----------------------------------------------------------------------------

void apply_state(VkCommandBuffer cb, const State& s, GLenum mode) {
    Dyn& d = g_dyn;
    const bool all = !d.valid;
    d.valid = true;
    VkViewport vp{float(s.viewport[0]), float(s.viewport[1]), float(s.viewport[2]), float(s.viewport[3]),
                  s.depth_near, s.depth_far};
    if (all || std::memcmp(&vp, &d.vp, sizeof vp)) {
        vk.vkCmdSetViewportWithCount(cb, 1, &vp);
        d.vp = vp;
    }
    VkRect2D sc{{0, 0}, {std::uint32_t(g_pass.w), std::uint32_t(g_pass.h)}};
    if (s.scissor_test) {
        int x0 = std::max(0, s.scissor[0]), y0 = std::max(0, s.scissor[1]);
        int x1 = std::min(g_pass.w, s.scissor[0] + s.scissor[2]), y1 = std::min(g_pass.h, s.scissor[1] + s.scissor[3]);
        sc = {{x0, y0}, {std::uint32_t(std::max(0, x1 - x0)), std::uint32_t(std::max(0, y1 - y0))}};
    }
    if (all || std::memcmp(&sc, &d.sc, sizeof sc)) {
        vk.vkCmdSetScissorWithCount(cb, 1, &sc);
        d.sc = sc;
    }
    const float lw = vkr::g.caps.wide_lines ? std::clamp(s.line_width, 1.0f, vkr::g.caps.line_width_max) : 1.0f;
    if (all || lw != d.line_width) {
        vk.vkCmdSetLineWidth(cb, lw);
        d.line_width = lw;
    }
    const int bias_on = s.poly_offset && topology_class(mode) == 2;
    if (all || bias_on != d.bias_enable) {
        vk.vkCmdSetDepthBiasEnable(cb, bias_on);
        d.bias_enable = bias_on;
    }
    if (bias_on && (all || d.bias[0] != s.poly_units || d.bias[2] != s.poly_factor)) {
        vk.vkCmdSetDepthBias(cb, s.poly_units, 0.0f, s.poly_factor);
        d.bias[0] = s.poly_units;
        d.bias[2] = s.poly_factor;
    }
    if (all || std::memcmp(d.blend_const, s.blend_color, 16)) {
        vk.vkCmdSetBlendConstants(cb, s.blend_color);
        std::memcpy(d.blend_const, s.blend_color, 16);
    }
    const bool has_depth = g_pass.depth && (g_pass.depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT);
    const int dt = s.depth_test && has_depth, dw = dt && s.depth_mask;
    if (all || dt != d.depth_test) { vk.vkCmdSetDepthTestEnable(cb, dt); d.depth_test = dt; }
    if (all || dw != d.depth_write) { vk.vkCmdSetDepthWriteEnable(cb, dw); d.depth_write = dw; }
    const VkCompareOp dop = compare_op(s.depth_func);
    if (all || dop != d.depth_op) { vk.vkCmdSetDepthCompareOp(cb, dop); d.depth_op = dop; }
    if (all) {
        vk.vkCmdSetDepthBoundsTestEnable(cb, VK_FALSE);
        vk.vkCmdSetRasterizerDiscardEnable(cb, VK_FALSE);
        vk.vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
    }
    const int st = s.stencil_test && g_pass.has_stencil;
    if (all || st != d.stencil_test) { vk.vkCmdSetStencilTestEnable(cb, st); d.stencil_test = st; }
    if (st) {
        const State::Face* f[2] = {&s.front, &s.back};
        const VkStencilFaceFlags flag[2] = {VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_FACE_BACK_BIT};
        for (int i = 0; i < 2; ++i) {
            if (all || d.cmp_mask[i] != f[i]->mask) { vk.vkCmdSetStencilCompareMask(cb, flag[i], f[i]->mask); d.cmp_mask[i] = f[i]->mask; }
            if (all || d.write_mask[i] != f[i]->write) { vk.vkCmdSetStencilWriteMask(cb, flag[i], f[i]->write); d.write_mask[i] = f[i]->write; }
            if (all || d.ref[i] != std::uint32_t(f[i]->ref)) { vk.vkCmdSetStencilReference(cb, flag[i], std::uint32_t(f[i]->ref)); d.ref[i] = std::uint32_t(f[i]->ref); }
            VkStencilOp o[3] = {stencil_op(f[i]->fail), stencil_op(f[i]->zpass), stencil_op(f[i]->zfail)};
            VkCompareOp fn = compare_op(f[i]->func);
            if (all || std::memcmp(o, d.sop[i], sizeof o) || fn != d.sfunc[i]) {
                vk.vkCmdSetStencilOp(cb, flag[i], o[0], o[1], o[2], fn);
                std::memcpy(d.sop[i], o, sizeof o);
                d.sfunc[i] = fn;
            }
        }
    }
    // GL's front face in window coordinates; rows are not turned over here, so the winding is
    VkCullModeFlags cull = VK_CULL_MODE_NONE;
    if (s.cull) cull = s.cull_mode == GL_FRONT ? VK_CULL_MODE_FRONT_BIT : s.cull_mode == GL_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_AND_BACK;
    if (all || cull != d.cull) { vk.vkCmdSetCullMode(cb, cull); d.cull = cull; }
    const VkFrontFace ff = s.front_face == GL_CCW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    if (all || ff != d.front) { vk.vkCmdSetFrontFace(cb, ff); d.front = ff; }
    const VkPrimitiveTopology topo = topology(mode);
    if (all || topo != d.topology) { vk.vkCmdSetPrimitiveTopology(cb, topo); d.topology = topo; }
    if (g_pass.color) {
        const int be = s.blend;
        if (all || be != d.blend_enable) {
            VkBool32 v = VkBool32(be);
            vk.vkCmdSetColorBlendEnableEXT(cb, 0, 1, &v);
            d.blend_enable = be;
        }
        VkColorBlendEquationEXT eq{blend_factor(s.blend_src_rgb), blend_factor(s.blend_dst_rgb), blend_op(s.blend_eq_rgb),
                                   blend_factor(s.blend_src_a), blend_factor(s.blend_dst_a), blend_op(s.blend_eq_a)};
        if (s.blend_eq_rgb == GL_MIN || s.blend_eq_rgb == GL_MAX) eq.srcColorBlendFactor = eq.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        if (s.blend_eq_a == GL_MIN || s.blend_eq_a == GL_MAX) eq.srcAlphaBlendFactor = eq.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        if (all || std::memcmp(&eq, &d.eq, sizeof eq)) {
            vk.vkCmdSetColorBlendEquationEXT(cb, 0, 1, &eq);
            d.eq = eq;
        }
        VkColorComponentFlags wm = (s.color_mask[0] ? VK_COLOR_COMPONENT_R_BIT : 0) | (s.color_mask[1] ? VK_COLOR_COMPONENT_G_BIT : 0) |
                                   (s.color_mask[2] ? VK_COLOR_COMPONENT_B_BIT : 0) | (s.color_mask[3] ? VK_COLOR_COMPONENT_A_BIT : 0);
        if (all || wm != d.wmask) {
            vk.vkCmdSetColorWriteMaskEXT(cb, 0, 1, &wm);
            d.wmask = wm;
        }
    }
}

// ---- draws ------------------------------------------------------------------------------------

struct IndexInfo {
    bool indexed = false;
    GLenum type = 0;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkIndexType vk_type = VK_INDEX_TYPE_UINT16;
    std::uint32_t count = 0;
    std::uint32_t min = 0, max = 0;  // when needed (client arrays)
};

std::uint32_t read_index(const void* p, GLenum type, std::size_t i) {
    switch (type) {
    case GL_UNSIGNED_BYTE: return static_cast<const std::uint8_t*>(p)[i];
    case GL_UNSIGNED_SHORT: { std::uint16_t v; std::memcpy(&v, static_cast<const std::uint8_t*>(p) + i * 2, 2); return v; }
    default: { std::uint32_t v; std::memcpy(&v, static_cast<const std::uint8_t*>(p) + i * 4, 4); return v; }
    }
}

// The index data as the CPU can read it (client memory, a shadow, or the mapped buffer)
const void* index_bytes(const State& s, const void* indices) {
    Buffer* eb = s.vao->elements.get();
    if (!eb) return indices;
    const std::size_t off = reinterpret_cast<std::uintptr_t>(indices);
    if (!eb->shadow.empty()) return eb->shadow.data() + off;
    return eb->b.ptr ? eb->b.ptr + off : nullptr;
}

void draw(GLenum mode, GLint first, GLsizei count, GLenum itype, const void* indices, GLsizei instances) {
    State& s = ctx().s;
    if (count <= 0 || instances <= 0) return;
    Program* p = s.program.get();
    if (!p || !p->linked) return;
    if (s.viewport[2] <= 0 || s.viewport[3] <= 0) return;
    if (!ensure_pass()) return;
    VkCommandBuffer cb = vkr::cmd();

    // pipeline
    PipelineKey k;
    k.color = g_pass.color ? g_pass.color->format : VK_FORMAT_UNDEFINED;
    k.depth = g_pass.depth ? g_pass.depth->format : VK_FORMAT_UNDEFINED;
    k.has_stencil = g_pass.has_stencil;
    k.samples = std::uint8_t(g_pass.samples);
    k.topology_class = std::uint8_t(topology_class(mode));
    k.alpha_to_coverage = s.a2c && g_pass.samples > 1;
    VkPipeline pl = pipeline_for(*p, k);
    if (!pl) return;

    // what the draw reads, before anything is recorded (an upload ends the pass)
    const bool indexed = itype != 0;
    const bool line_loop = mode == GL_LINE_LOOP;
    std::uint32_t lo = 0, hi = 0;  // the vertices client arrays must hold
    bool client = false;
    for (int a = 0; a < kMaxAttribs; ++a)
        if ((p->attrib_mask & (1u << a)) && s.vao->attribs[a].enabled && !s.vao->attribs[a].buffer) client = true;
    IndexInfo ix;
    std::vector<std::uint32_t> loop;  // LINE_LOOP indices
    if (indexed) {
        const void* src = index_bytes(s, indices);
        if ((client || line_loop || (itype == GL_UNSIGNED_BYTE && !vkr::g.caps.index_u8)) && !src) return;
        if (client && src) {
            lo = UINT32_MAX;
            for (GLsizei i = 0; i < count; ++i) {
                std::uint32_t v = read_index(src, itype, std::size_t(i));
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        }
        if (line_loop) {
            for (GLsizei i = 0; i < count; ++i) loop.push_back(read_index(src, itype, std::size_t(i)));
            loop.push_back(loop.front());
        }
    } else {
        lo = std::uint32_t(first);
        hi = std::uint32_t(first + count - 1);
        if (line_loop) {
            for (GLsizei i = 0; i < count; ++i) loop.push_back(std::uint32_t(first + i));
            loop.push_back(std::uint32_t(first));
        }
    }
    const std::uint32_t base = client ? lo : 0;  // client arrays start at vertex `base`

    // vertex input
    VkVertexInputBindingDescription2EXT vb[kMaxAttribs];
    VkVertexInputAttributeDescription2EXT va[kMaxAttribs];
    VkBuffer bufs[kMaxAttribs];
    VkDeviceSize offs[kMaxAttribs];
    std::uint32_t nva = 0, nbind = 0;
    for (int a = 0; a < kMaxAttribs; ++a) {
        bufs[a] = g_null_vb.buf;
        offs[a] = 0;
        if (!(p->attrib_mask & (1u << a))) continue;
        const VertexAttrib& at = s.vao->attribs[a];
        VkVertexInputBindingDescription2EXT& b = vb[nva];
        VkVertexInputAttributeDescription2EXT& d = va[nva];
        b = {VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT};
        d = {VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT};
        b.binding = std::uint32_t(a);
        b.inputRate = at.divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
        b.divisor = std::max<std::uint32_t>(at.divisor, 1);
        d.location = std::uint32_t(a);
        d.binding = std::uint32_t(a);
        VkFormat f = at.enabled ? vertex_format(at.size, at.type, at.normalized, at.integer) : VK_FORMAT_UNDEFINED;
        if (at.enabled && f != VK_FORMAT_UNDEFINED) {
            const std::uint32_t elem = std::uint32_t(at.size * type_size(at.type));
            const std::uint32_t stride = at.stride ? std::uint32_t(at.stride) : elem;
            b.stride = stride;
            d.format = f;
            if (at.buffer) {
                bufs[a] = at.buffer->b.buf;
                offs[a] = reinterpret_cast<std::uintptr_t>(at.pointer) + VkDeviceSize(base) * stride;
                at.buffer->last_use = vkr::serial();
            } else {
                const std::size_t bytes = std::size_t(hi - base) * stride + elem;
                vkr::Slice sl = vkr::stream(bytes, 16);
                std::memcpy(sl.ptr, static_cast<const std::uint8_t*>(at.pointer) + std::size_t(base) * stride, bytes);
                bufs[a] = sl.buf;
                offs[a] = sl.offset;
            }
        } else {  // the generic value, as a stride-0 buffer
            vkr::Slice sl = vkr::stream(16, 16);
            std::memcpy(sl.ptr, s.generic[a], 16);
            b.stride = 0;
            b.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
            b.divisor = 1;
            d.format = VK_FORMAT_R32G32B32A32_SFLOAT;
            bufs[a] = sl.buf;
            offs[a] = sl.offset;
        }
        ++nva;
        nbind = std::uint32_t(a + 1);
    }

    // indices
    if (indexed || line_loop) {
        ix.indexed = true;
        if (line_loop) {
            vkr::Slice sl = vkr::stream(loop.size() * 4, 4);
            for (std::size_t i = 0; i < loop.size(); ++i) {
                std::uint32_t v = loop[i] - base;
                std::memcpy(sl.ptr + i * 4, &v, 4);
            }
            ix.buf = sl.buf;
            ix.offset = sl.offset;
            ix.vk_type = VK_INDEX_TYPE_UINT32;
            ix.count = std::uint32_t(loop.size());
        } else {
            ix.count = std::uint32_t(count);
            Buffer* eb = s.vao->elements.get();
            if (itype == GL_UNSIGNED_BYTE && !vkr::g.caps.index_u8) {
                const void* src = index_bytes(s, indices);
                vkr::Slice sl = vkr::stream(std::size_t(count) * 2, 4);
                for (GLsizei i = 0; i < count; ++i) {
                    std::uint16_t v = std::uint16_t(read_index(src, itype, std::size_t(i)));
                    std::memcpy(sl.ptr + i * 2, &v, 2);
                }
                ix.buf = sl.buf;
                ix.offset = sl.offset;
                ix.vk_type = VK_INDEX_TYPE_UINT16;
            } else {
                ix.vk_type = itype == GL_UNSIGNED_BYTE ? VK_INDEX_TYPE_UINT8 : itype == GL_UNSIGNED_SHORT ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
                if (eb) {
                    ix.buf = eb->b.buf;
                    ix.offset = reinterpret_cast<std::uintptr_t>(indices);
                    eb->last_use = vkr::serial();
                } else {
                    const std::size_t bytes = std::size_t(count) * std::size_t(type_size(itype));
                    vkr::Slice sl = vkr::stream(bytes, 4);
                    std::memcpy(sl.ptr, indices, bytes);
                    ix.buf = sl.buf;
                    ix.offset = sl.offset;
                }
            }
        }
    }

    // uniforms
    vkr::Slice ub{};
    if (!p->blob.empty()) {
        if (p->blob_dirty || p->blob_serial != vkr::serial()) {
            p->blob_slice = vkr::stream(p->blob.size(), vkr::g.caps.ubo_align);
            std::memcpy(p->blob_slice.ptr, p->blob.data(), p->blob.size());
            p->blob_serial = vkr::serial();
            p->blob_dirty = false;
        }
        ub = p->blob_slice;
    }

    // textures: anything that would end the pass is done now (settle and views)
    VkDescriptorImageInfo images[glsl_vk::kMaxSamplers];
    std::uint32_t bindings[glsl_vk::kMaxSamplers];
    std::uint32_t nimg = 0;
    for (std::size_t i = 0; i < p->p.uniforms.size() && nimg < glsl_vk::kMaxSamplers; ++i) {
        const auto& u = p->p.uniforms[i];
        if (!u.sampler) continue;
        const int unit = std::clamp(p->sampler_unit[i], 0, kMaxUnits - 1);
        Texture* t = (u.cube ? s.units[unit].cube : s.units[unit].tex2d).get();
        VkDescriptorImageInfo& di = images[nimg];
        di.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (t && texture_complete(*t) && t->image.get() != g_pass.color && t->image.get() != g_pass.resolve &&
            t->image.get() != g_pass.depth) {
            di.imageView = texture_view(*t);
            di.sampler = sampler_for(*t);
        } else {
            di.imageView = u.cube ? g_dummy.viewcube : g_dummy.view2d;
            Texture def;
            def.min_filter = GL_NEAREST;
            def.mag_filter = GL_NEAREST;
            di.sampler = sampler_for(def);
        }
        bindings[nimg++] = u.binding;
    }
    if (!g_pass.open && !ensure_pass()) return;  // (only if something above ended it)

    if (g_dyn.pipeline != pl || !g_dyn.valid) {
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl);
    }
    apply_state(cb, s, mode);
    g_dyn.pipeline = pl;

    VkWriteDescriptorSet w[1 + glsl_vk::kMaxSamplers];
    std::uint32_t nw = 0;
    VkDescriptorBufferInfo bi{ub.buf, ub.offset, p->blob.size()};
    if (ub.buf) {
        w[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[nw].dstBinding = 0;
        w[nw].descriptorCount = 1;
        w[nw].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w[nw].pBufferInfo = &bi;
        ++nw;
    }
    for (std::uint32_t i = 0; i < nimg; ++i) {
        w[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[nw].dstBinding = bindings[i];
        w[nw].descriptorCount = 1;
        w[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[nw].pImageInfo = &images[i];
        ++nw;
    }
    if (nw) vk.vkCmdPushDescriptorSet(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipeline_layout, 0, nw, w);

    // vertex input, when it changed
    bool vin_changed = g_dyn.vb.size() != nva || g_dyn.va.size() != nva;
    for (std::uint32_t i = 0; !vin_changed && i < nva; ++i)
        vin_changed = std::memcmp(&vb[i].binding, &g_dyn.vb[i].binding, sizeof(vb[i]) - offsetof(VkVertexInputBindingDescription2EXT, binding)) ||
                      std::memcmp(&va[i].location, &g_dyn.va[i].location, sizeof(va[i]) - offsetof(VkVertexInputAttributeDescription2EXT, location));
    if (vin_changed) {
        vk.vkCmdSetVertexInputEXT(cb, nva, vb, nva, va);
        g_dyn.vb.assign(vb, vb + nva);
        g_dyn.va.assign(va, va + nva);
    }
    if (nbind) vk.vkCmdBindVertexBuffers2(cb, 0, nbind, bufs, offs, nullptr, nullptr);

    if (ix.indexed) {
        vk.vkCmdBindIndexBuffer(cb, ix.buf, ix.offset, ix.vk_type);
        const std::int32_t voff = line_loop ? 0 : -std::int32_t(base);
        vk.vkCmdDrawIndexed(cb, ix.count, std::uint32_t(instances), 0, voff, 0);
    } else {
        vk.vkCmdDraw(cb, std::uint32_t(count), std::uint32_t(instances), std::uint32_t(first) - base, 0);
    }
    ++g_stats.draws;
}

}  // namespace

// ---- read framebuffer -------------------------------------------------------------------------

Image* read_color(int& w, int& h) {
    State& s = ctx().s;
    Image *color, *resolve, *depth;
    VkImageView cv, rv, dv;
    fb_attachments(s.read_fb, color, cv, resolve, rv, depth, dv, w, h);
    if (resolve) color = resolve;  // MSRTT: the texture holds the resolved picture after the pass
    if (!color) return nullptr;
    end_pass();
    settle();
    if (color->samples != VK_SAMPLE_COUNT_1_BIT) {
        LOGW("vk: reading a multisampled framebuffer is not carried out");
        return nullptr;
    }
    to_layout(*color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    return color;
}

extern "C" {

static void GL_APIENTRY vk_glClear(GLbitfield mask) {
    GLVK_LOCK;
    State& s = ctx().s;
    if (!s.depth_mask) mask &= ~GLbitfield(GL_DEPTH_BUFFER_BIT);
    if (!(s.front.write & 0xFF)) mask &= ~GLbitfield(GL_STENCIL_BUFFER_BIT);
    const bool any_color = s.color_mask[0] || s.color_mask[1] || s.color_mask[2] || s.color_mask[3];
    const bool full_color = s.color_mask[0] && s.color_mask[1] && s.color_mask[2] && s.color_mask[3];
    if (!any_color) mask &= ~GLbitfield(GL_COLOR_BUFFER_BIT);
    if (!mask) return;
    if ((mask & GL_COLOR_BUFFER_BIT) && !full_color) {
        static int warned = 0;
        if (warned++ < 2) LOGW("vk: a clear with some colour channels masked clears them all");
    }
    ClearReq c;
    c.mask = mask;
    std::memcpy(c.color, s.clear_color, 16);
    c.depth = std::clamp(s.clear_depth, 0.0f, 1.0f);
    c.stencil = std::uint32_t(s.clear_stencil);
    // the whole framebuffer, at the start of a pass: the pass's load operation
    Image *col, *res, *dep;
    VkImageView cv, rv, dv;
    int w = 0, h = 0;
    fb_attachments(s.draw_fb, col, cv, res, rv, dep, dv, w, h);
    const bool whole = !s.scissor_test || (s.scissor[0] <= 0 && s.scissor[1] <= 0 && s.scissor[0] + s.scissor[2] >= w &&
                                           s.scissor[1] + s.scissor[3] >= h);
    const Framebuffer* fb = s.draw_fb.get();
    const bool same = g_pass.open && g_pass.fb == fb && g_pass.version == (fb ? fb->version : 0);
    if (whole && !same) {
        ensure_pass(&c);
        return;
    }
    if (!ensure_pass()) return;
    VkClearAttachment at[2];
    std::uint32_t n = 0;
    if ((mask & GL_COLOR_BUFFER_BIT) && g_pass.color) {
        at[n] = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
        std::memcpy(at[n].clearValue.color.float32, c.color, 16);
        ++n;
    }
    VkImageAspectFlags da = 0;
    if ((mask & GL_DEPTH_BUFFER_BIT) && g_pass.depth && (g_pass.depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) da |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if ((mask & GL_STENCIL_BUFFER_BIT) && g_pass.has_stencil) da |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (da) {
        at[n] = {da, 0, {}};
        at[n].clearValue.depthStencil = {c.depth, c.stencil};
        ++n;
    }
    if (!n) return;
    VkClearRect r{};
    r.rect = {{0, 0}, {std::uint32_t(g_pass.w), std::uint32_t(g_pass.h)}};
    if (s.scissor_test) {
        int x0 = std::max(0, s.scissor[0]), y0 = std::max(0, s.scissor[1]);
        int x1 = std::min(g_pass.w, s.scissor[0] + s.scissor[2]), y1 = std::min(g_pass.h, s.scissor[1] + s.scissor[3]);
        if (x1 <= x0 || y1 <= y0) return;
        r.rect = {{x0, y0}, {std::uint32_t(x1 - x0), std::uint32_t(y1 - y0)}};
    }
    r.layerCount = 1;
    vk.vkCmdClearAttachments(vkr::cmd(), n, at, 1, &r);
}

static void GL_APIENTRY vk_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    GLVK_LOCK;
    draw(mode, first, count, 0, nullptr, 1);
}

static void GL_APIENTRY vk_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    GLVK_LOCK;
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT) return set_error(GL_INVALID_ENUM);
    draw(mode, 0, count, type, indices, 1);
}

static void GL_APIENTRY vk_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei n) {
    GLVK_LOCK;
    draw(mode, first, count, 0, nullptr, n);
}

static void GL_APIENTRY vk_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei n) {
    GLVK_LOCK;
    draw(mode, 0, count, type, indices, n);
}

static void GL_APIENTRY vk_glDrawRangeElements(GLenum mode, GLuint, GLuint, GLsizei count, GLenum type, const void* indices) {
    GLVK_LOCK;
    draw(mode, 0, count, type, indices, 1);
}

static void GL_APIENTRY vk_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* out) {
    GLVK_LOCK;
    State& s = ctx().s;
    int fw, fh;
    Image* img = read_color(fw, fh);
    if (!img) return set_error(GL_INVALID_OPERATION);
    const int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(fw, x + w), y1 = std::min(fh, y + h);
    if (x1 <= x0 || y1 <= y0) {
        to_layout(*img, img->rest);
        return;
    }
    const int px = img->format == VK_FORMAT_R8_UNORM ? 1 : img->format == VK_FORMAT_R8G8_UNORM ? 2
                   : (img->format == VK_FORMAT_R5G6B5_UNORM_PACK16 || img->format == VK_FORMAT_R4G4B4A4_UNORM_PACK16 ||
                      img->format == VK_FORMAT_R5G5B5A1_UNORM_PACK16) ? 2 : 4;
    const std::size_t bytes = std::size_t(x1 - x0) * (y1 - y0) * px;
    vkr::Buf rb = vkr::buffer_create(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageOffset = {x0, y0, 0};
    r.imageExtent = {std::uint32_t(x1 - x0), std::uint32_t(y1 - y0), 1};
    vk.vkCmdCopyImageToBuffer(vkr::cmd(), img->img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, &r);
    to_layout(*img, img->rest);
    vkr::submit_and_wait();
    cb_reset();
    // to RGBA8 (or what was asked), rows as GL numbers them (the image's rows already are)
    const int out_px = format == GL_RGB ? 3 : 4;
    std::size_t row = std::size_t(w) * out_px;
    const std::size_t a = std::size_t(std::max(1, s.pack_alignment));
    row = (row + a - 1) / a * a;
    auto* dst = static_cast<std::uint8_t*>(out);
    for (int yy = y0; yy < y1; ++yy) {
        const std::uint8_t* src = rb.ptr + std::size_t(yy - y0) * (x1 - x0) * px;
        std::uint8_t* d = dst + std::size_t(yy - y) * row + std::size_t(x0 - x) * out_px;
        for (int xx = x0; xx < x1; ++xx, src += px, d += out_px) {
            std::uint8_t c[4] = {0, 0, 0, 255};
            switch (img->format) {
            case VK_FORMAT_B8G8R8A8_UNORM: c[0] = src[2]; c[1] = src[1]; c[2] = src[0]; c[3] = src[3]; break;
            case VK_FORMAT_R8_UNORM: c[0] = src[0]; break;
            case VK_FORMAT_R8G8_UNORM: c[0] = src[0]; c[1] = src[1]; break;
            case VK_FORMAT_R5G6B5_UNORM_PACK16: {
                unsigned v = src[0] | (src[1] << 8);
                c[0] = std::uint8_t(((v >> 11) & 31) * 255 / 31); c[1] = std::uint8_t(((v >> 5) & 63) * 255 / 63); c[2] = std::uint8_t((v & 31) * 255 / 31);
                break;
            }
            default: std::memcpy(c, src, 4); break;
            }
            if (format == GL_BGRA_EXT) std::swap(c[0], c[2]);
            std::memcpy(d, c, std::size_t(out_px));
        }
    }
    (void)type;
    vkr::buffer_destroy(rb);
}

static void GL_APIENTRY vk_glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1,
                                             GLint dy1, GLbitfield mask, GLenum filter) {
    GLVK_LOCK;
    State& s = ctx().s;
    if (!(mask & GL_COLOR_BUFFER_BIT)) {
        static int warned = 0;
        if (mask && warned++ < 2) LOGW("vk: depth/stencil blits are not carried out");
        return;
    }
    Image *dc, *dr, *dd;
    VkImageView v1, v2, v3;
    int dw, dh;
    fb_attachments(s.draw_fb, dc, v1, dr, v2, dd, v3, dw, dh);
    if (dr) dc = dr;
    int sw, sh;
    Image* src = read_color(sw, sh);
    if (!src || !dc) return set_error(GL_INVALID_OPERATION);
    if (src == dc) {
        to_layout(*src, src->rest);
        return set_error(GL_INVALID_OPERATION);
    }
    to_layout(*dc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b{};
    b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.dstSubresource = b.srcSubresource;
    b.srcOffsets[0] = {sx0, sy0, 0};
    b.srcOffsets[1] = {sx1, sy1, 1};
    b.dstOffsets[0] = {dx0, dy0, 0};
    b.dstOffsets[1] = {dx1, dy1, 1};
    vk.vkCmdBlitImage(vkr::cmd(), src->img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dc->img.img,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    to_layout(*src, src->rest);
    to_layout(*dc, dc->rest);
}

static void GL_APIENTRY vk_glFlush() {}

static void GL_APIENTRY vk_glFinish() {
    GLVK_LOCK;
    end_pass();
    settle();
    vkr::submit_and_wait();
    cb_reset();
}

static void GL_APIENTRY vk_glDiscardFramebufferEXT(GLenum, GLsizei, const GLenum*) {}
static void GL_APIENTRY vk_glInvalidateFramebuffer(GLenum, GLsizei, const GLenum*) {}

}  // extern "C"

void* draw_proc(const char* name) {
#define GLVK_P(n) if (!std::strcmp(name, #n)) return reinterpret_cast<void*>(&vk_##n);
    GLVK_P(glClear) GLVK_P(glDrawArrays) GLVK_P(glDrawElements) GLVK_P(glDrawArraysInstanced)
    GLVK_P(glDrawElementsInstanced) GLVK_P(glDrawRangeElements) GLVK_P(glReadPixels) GLVK_P(glBlitFramebuffer)
    GLVK_P(glFlush) GLVK_P(glFinish) GLVK_P(glDiscardFramebufferEXT) GLVK_P(glInvalidateFramebuffer)
#undef GLVK_P
    return nullptr;
}

// ---- device objects ---------------------------------------------------------------------------

bool device_objects_init() {
    VkDescriptorSetLayoutBinding b[1 + glsl_vk::kMaxSamplers]{};
    b[0].binding = 0;
    b[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    b[0].descriptorCount = 1;
    b[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    for (unsigned i = 1; i <= glsl_vk::kMaxSamplers; ++i) {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
    dl.bindingCount = 1 + glsl_vk::kMaxSamplers;
    dl.pBindings = b;
    if (vk.vkCreateDescriptorSetLayout(vkr::g.dev, &dl, nullptr, &g_set_layout) != VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &g_set_layout;
    if (vk.vkCreatePipelineLayout(vkr::g.dev, &pl, nullptr, &g_pipeline_layout) != VK_SUCCESS) return false;
    VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    vk.vkCreatePipelineCache(vkr::g.dev, &pc, nullptr, &g_pipeline_cache);
    g_null_vb = vkr::buffer_create(64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true);
    if (g_null_vb.ptr) std::memset(g_null_vb.ptr, 0, 64);

    // incomplete textures read (0, 0, 0, 1)
    const VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    g_dummy.img2d = image_new(VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, false, VK_SAMPLE_COUNT_1_BIT, u);
    g_dummy.cube = image_new(VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, true, VK_SAMPLE_COUNT_1_BIT, u);
    if (!g_dummy.img2d || !g_dummy.cube) return false;
    for (Image* i : {g_dummy.img2d.get(), g_dummy.cube.get()}) {
        to_layout(*i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue black{};
        black.float32[3] = 1.0f;
        VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, std::uint32_t(i->layers)};
        vk.vkCmdClearColorImage(vkr::cmd(), i->img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &r);
        to_layout(*i, i->rest);
    }
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = g_dummy.img2d->img.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk.vkCreateImageView(vkr::g.dev, &vi, nullptr, &g_dummy.view2d);
    vi.image = g_dummy.cube->img.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
    vi.subresourceRange.layerCount = 6;
    vk.vkCreateImageView(vkr::g.dev, &vi, nullptr, &g_dummy.viewcube);
    return true;
}

void device_objects_destroy() {
    end_pass();
    VkDevice d = vkr::g.dev;
    vk.vkDeviceWaitIdle(d);
    if (g_dummy.view2d) vk.vkDestroyImageView(d, g_dummy.view2d, nullptr);
    if (g_dummy.viewcube) vk.vkDestroyImageView(d, g_dummy.viewcube, nullptr);
    g_dummy = Dummy{};
    vkr::buffer_destroy(g_null_vb);
    if (g_pipeline_cache) vk.vkDestroyPipelineCache(d, g_pipeline_cache, nullptr);
    if (g_pipeline_layout) vk.vkDestroyPipelineLayout(d, g_pipeline_layout, nullptr);
    if (g_set_layout) vk.vkDestroyDescriptorSetLayout(d, g_set_layout, nullptr);
    g_pipeline_cache = VK_NULL_HANDLE;
    g_pipeline_layout = VK_NULL_HANDLE;
    g_set_layout = VK_NULL_HANDLE;
}

}  // namespace lcs::glvk
