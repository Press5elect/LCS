// PS5_GTALCS - the Vulkan renderer's GL objects: images, textures, buffers, renderbuffers,
// framebuffers, shaders, programs and uniforms (see gl_vk_int.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/vk/gl_vk_int.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>

namespace lcs::glvk {

#define GLVK_LOCK std::lock_guard<std::recursive_mutex> glvk_lk(g_lock)

std::vector<Image*> g_unsettled;  // images left in a transfer layout (settle() puts them back)

// ---- images -----------------------------------------------------------------------------------

Image::~Image() {
    auto it = std::find(g_unsettled.begin(), g_unsettled.end(), this);
    if (it != g_unsettled.end()) g_unsettled.erase(it);
    invalidate_pass_if_uses(this);
    vkr::Img i = img;
    std::vector<VkImageView> views;
    for (VkImageView v : attach_view)
        if (v) views.push_back(v);
    for (const auto& level : attach_face)
        for (VkImageView v : level)
            if (v) views.push_back(v);
    vkr::defer([i, views]() mutable {
        for (VkImageView v : views) vk.vkDestroyImageView(vkr::g.dev, v, nullptr);
        vkr::image_destroy(i);
    });
}

VkImageView Image::attachment(int level, int face) {
    const int l = std::clamp(level, 0, 15);
    VkImageView& v = cube ? attach_face[l][std::clamp(face, 0, 5)] : attach_view[l];
    if (v) return v;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = {aspect, std::uint32_t(level), 1, std::uint32_t(cube ? face : 0), 1};
    vk.vkCreateImageView(vkr::g.dev, &vi, nullptr, &v);
    return v;
}

void to_layout(Image& i, VkImageLayout to) {
    if (i.layout == to) return;
    end_pass();
    vkr::image_barrier(vkr::cmd(), i.img.img, i.aspect, i.layout, to);
    i.layout = to;
}

std::shared_ptr<Image> image_new(VkFormat f, int w, int h, int levels, bool cube, VkSampleCountFlagBits samples,
                                 VkImageUsageFlags usage) {
    static std::uint64_t next_id = 1;
    auto i = std::make_shared<Image>();
    i->id = next_id++;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = f;
    ci.extent = {std::uint32_t(std::max(w, 1)), std::uint32_t(std::max(h, 1)), 1};
    ci.mipLevels = std::uint32_t(levels);
    ci.arrayLayers = cube ? 6 : 1;
    ci.samples = samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    i->img = vkr::image_create(ci);
    if (!i->img.img) return nullptr;
    i->format = f;
    i->w = w;
    i->h = h;
    i->levels = levels;
    i->layers = int(ci.arrayLayers);
    i->cube = cube;
    i->samples = samples;
    const bool ds = f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32 ||
                    f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_S8_UINT;
    if (ds) {
        i->aspect = 0;
        if (f != VK_FORMAT_S8_UINT) i->aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
        if (f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_S8_UINT)
            i->aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    if (usage & VK_IMAGE_USAGE_SAMPLED_BIT)
        i->rest = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    else
        i->rest = ds ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    to_layout(*i, i->rest);
    return i;
}

namespace {

struct FormatCaps {
    VkFormatFeatureFlags optimal = 0, buffer = 0;
};
FormatCaps format_caps(VkFormat f) {
    static std::unordered_map<int, FormatCaps> cache;
    auto it = cache.find(int(f));
    if (it != cache.end()) return it->second;
    VkFormatProperties p{};
    vk.vkGetPhysicalDeviceFormatProperties(vkr::g.phys, f, &p);
    FormatCaps c{p.optimalTilingFeatures, p.bufferFeatures};
    cache[int(f)] = c;
    return c;
}

VkImageUsageFlags texture_usage(VkFormat f, bool depth) {
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    FormatCaps c = format_caps(f);
    if (depth && (c.optimal & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
        u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (!depth && (c.optimal & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    return u;
}

int full_levels(int w, int h) {
    int n = 1;
    for (int m = std::max(w, h); m > 1; m >>= 1) ++n;
    return n;
}

constexpr VkComponentMapping kIdentity{VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                       VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};

bool swizzle_eq(const VkComponentMapping& a, const VkComponentMapping& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

}  // namespace

// ---- texel formats ----------------------------------------------------------------------------

bool pixel_format(GLenum internal, GLenum format, GLenum type, PixelFormat& o) {
    o = PixelFormat{};
    o.swizzle = kIdentity;
    auto native16 = [&](VkFormat f, int conv) {
        o.src_bytes = 2;
        if (format_caps(f).optimal & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) {
            o.vk = f;
            o.dst_bytes = 2;
        } else {
            o.vk = VK_FORMAT_R8G8B8A8_UNORM;
            o.dst_bytes = 4;
            o.convert = conv;
        }
    };
    // sRGB textures: sampling decodes them, rendering encodes (as GL)
    const bool srgb = internal == GL_SRGB8_ALPHA8 || internal == GL_SRGB8;
    // sized ES3 formats first
    switch (internal) {
    case GL_RGBA8: case GL_SRGB8_ALPHA8: format = GL_RGBA; type = GL_UNSIGNED_BYTE; break;
    case GL_SRGB8: format = GL_RGB; type = GL_UNSIGNED_BYTE; break;
    case GL_RGB8: format = GL_RGB; type = type == GL_UNSIGNED_SHORT_5_6_5 ? type : GL_UNSIGNED_BYTE; break;
    case GL_RGB565: if (!type || type == GL_UNSIGNED_SHORT_5_6_5) { format = GL_RGB; type = GL_UNSIGNED_SHORT_5_6_5; } break;
    case GL_RGBA4: if (!type || type == GL_UNSIGNED_SHORT_4_4_4_4) { format = GL_RGBA; type = GL_UNSIGNED_SHORT_4_4_4_4; } break;
    case GL_RGB5_A1: if (!type || type == GL_UNSIGNED_SHORT_5_5_5_1) { format = GL_RGBA; type = GL_UNSIGNED_SHORT_5_5_5_1; } break;
    case GL_R8: format = GL_RED; type = GL_UNSIGNED_BYTE; break;
    case GL_RG8: format = GL_RG; type = GL_UNSIGNED_BYTE; break;
    case GL_DEPTH_COMPONENT16: format = GL_DEPTH_COMPONENT; type = GL_UNSIGNED_SHORT; break;
    case GL_DEPTH_COMPONENT24: format = GL_DEPTH_COMPONENT; type = GL_UNSIGNED_INT; break;
    case GL_DEPTH24_STENCIL8: format = GL_DEPTH_STENCIL; type = GL_UNSIGNED_INT_24_8; break;
    default: break;
    }
    switch (format) {
    case GL_RGBA:
        if (type == GL_UNSIGNED_BYTE) { o.vk = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; return true; }
        if (type == GL_UNSIGNED_SHORT_4_4_4_4) { native16(VK_FORMAT_R4G4B4A4_UNORM_PACK16, 2); return true; }
        if (type == GL_UNSIGNED_SHORT_5_5_5_1) { native16(VK_FORMAT_R5G5B5A1_UNORM_PACK16, 3); return true; }
        if (type == GL_FLOAT) { o.vk = VK_FORMAT_R32G32B32A32_SFLOAT; o.src_bytes = o.dst_bytes = 16; return true; }
        if (type == GL_HALF_FLOAT || type == GL_HALF_FLOAT_OES) { o.vk = VK_FORMAT_R16G16B16A16_SFLOAT; o.src_bytes = o.dst_bytes = 8; return true; }
        return false;
    case GL_BGRA_EXT:
        if (type == GL_UNSIGNED_BYTE) { o.vk = VK_FORMAT_B8G8R8A8_UNORM; return true; }
        return false;
    case GL_RGB:
        if (type == GL_UNSIGNED_BYTE) {
            o.vk = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; o.src_bytes = 3; o.convert = 1;
            // alpha 1 when sampled, whatever a clear or a draw into it left there (an RGB texture has none)
            o.swizzle = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                         VK_COMPONENT_SWIZZLE_ONE};
            return true;
        }
        if (type == GL_UNSIGNED_SHORT_5_6_5) { native16(VK_FORMAT_R5G6B5_UNORM_PACK16, 4); return true; }
        return false;
    case GL_LUMINANCE:
        if (type != GL_UNSIGNED_BYTE) return false;
        o.vk = VK_FORMAT_R8_UNORM; o.src_bytes = o.dst_bytes = 1;
        o.swizzle = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE};
        return true;
    case GL_ALPHA:
        if (type != GL_UNSIGNED_BYTE) return false;
        o.vk = VK_FORMAT_R8_UNORM; o.src_bytes = o.dst_bytes = 1;
        o.swizzle = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_R};
        return true;
    case GL_LUMINANCE_ALPHA:
        if (type != GL_UNSIGNED_BYTE) return false;
        o.vk = VK_FORMAT_R8G8_UNORM; o.src_bytes = o.dst_bytes = 2;
        o.swizzle = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G};
        return true;
    case GL_RED:
        if (type != GL_UNSIGNED_BYTE) return false;
        o.vk = VK_FORMAT_R8_UNORM; o.src_bytes = o.dst_bytes = 1; return true;
    case GL_RG:
        if (type != GL_UNSIGNED_BYTE) return false;
        o.vk = VK_FORMAT_R8G8_UNORM; o.src_bytes = o.dst_bytes = 2; return true;
    case GL_DEPTH_COMPONENT:
        o.depth = true;
        if (type == GL_UNSIGNED_SHORT) { o.vk = VK_FORMAT_D16_UNORM; o.src_bytes = o.dst_bytes = 2; return true; }
        if (type == GL_UNSIGNED_INT || type == GL_FLOAT) { o.vk = VK_FORMAT_D32_SFLOAT; o.src_bytes = o.dst_bytes = 4; o.convert = type == GL_UNSIGNED_INT ? 5 : 0; return true; }
        return false;
    case GL_DEPTH_STENCIL:
        o.depth = o.stencil = true;
        o.vk = vkr::g.caps.depth_stencil; o.src_bytes = 4; o.dst_bytes = 0;  // no uploads (game data never has them)
        return true;
    default:
        return false;
    }
}

namespace {

bool compressed_format(GLenum internal, PixelFormat& o) {
    o = PixelFormat{};
    o.swizzle = kIdentity;
    o.compressed = true;
    o.block = 4;
    switch (internal) {
    case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: o.vk = VK_FORMAT_BC1_RGB_UNORM_BLOCK; o.block_bytes = 8; break;
    case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: o.vk = VK_FORMAT_BC1_RGBA_UNORM_BLOCK; o.block_bytes = 8; break;
    case 0x83F2 /* DXT3 */: o.vk = VK_FORMAT_BC2_UNORM_BLOCK; o.block_bytes = 16; break;
    case 0x83F3 /* DXT5 */: o.vk = VK_FORMAT_BC3_UNORM_BLOCK; o.block_bytes = 16; break;
    default: return false;
    }
    return (format_caps(o.vk).optimal & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

void convert_row(const PixelFormat& pf, const std::uint8_t* s, std::uint8_t* d, int w) {
    switch (pf.convert) {
    case 0: std::memcpy(d, s, size_t(w) * pf.dst_bytes); break;
    case 1:
        for (int x = 0; x < w; ++x, s += 3, d += 4) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; }
        break;
    case 2:
        for (int x = 0; x < w; ++x, s += 2, d += 4) {
            unsigned v = s[0] | (s[1] << 8);
            d[0] = std::uint8_t(((v >> 12) & 15) * 17); d[1] = std::uint8_t(((v >> 8) & 15) * 17);
            d[2] = std::uint8_t(((v >> 4) & 15) * 17); d[3] = std::uint8_t((v & 15) * 17);
        }
        break;
    case 3:
        for (int x = 0; x < w; ++x, s += 2, d += 4) {
            unsigned v = s[0] | (s[1] << 8);
            d[0] = std::uint8_t(((v >> 11) & 31) * 255 / 31); d[1] = std::uint8_t(((v >> 6) & 31) * 255 / 31);
            d[2] = std::uint8_t(((v >> 1) & 31) * 255 / 31); d[3] = (v & 1) ? 255 : 0;
        }
        break;
    case 4:
        for (int x = 0; x < w; ++x, s += 2, d += 4) {
            unsigned v = s[0] | (s[1] << 8);
            d[0] = std::uint8_t(((v >> 11) & 31) * 255 / 31); d[1] = std::uint8_t(((v >> 5) & 63) * 255 / 63);
            d[2] = std::uint8_t((v & 31) * 255 / 31); d[3] = 255;
        }
        break;
    case 6:  // RGBA8 -> 4444
        for (int x = 0; x < w; ++x, s += 4, d += 2) {
            const unsigned v = unsigned(s[0] >> 4) << 12 | unsigned(s[1] >> 4) << 8 | unsigned(s[2] >> 4) << 4 | unsigned(s[3] >> 4);
            d[0] = std::uint8_t(v); d[1] = std::uint8_t(v >> 8);
        }
        break;
    case 7:  // RGBA8 -> 5551
        for (int x = 0; x < w; ++x, s += 4, d += 2) {
            const unsigned v = unsigned(s[0] >> 3) << 11 | unsigned(s[1] >> 3) << 6 | unsigned(s[2] >> 3) << 1 | unsigned(s[3] >> 7);
            d[0] = std::uint8_t(v); d[1] = std::uint8_t(v >> 8);
        }
        break;
    case 8:  // RGB8 -> 565
        for (int x = 0; x < w; ++x, s += 3, d += 2) {
            const unsigned v = unsigned(s[0] >> 3) << 11 | unsigned(s[1] >> 2) << 5 | unsigned(s[2] >> 3);
            d[0] = std::uint8_t(v); d[1] = std::uint8_t(v >> 8);
        }
        break;
    case 5:
        for (int x = 0; x < w; ++x, s += 4, d += 4) {
            std::uint32_t v;
            std::memcpy(&v, s, 4);
            float f = float(double(v) / 4294967295.0);
            std::memcpy(d, &f, 4);
        }
        break;
    }
}

}  // namespace

// ---- textures ---------------------------------------------------------------------------------

Texture::~Texture() { destroy_view(view); }

void destroy_view(VkImageView v) {
    if (!v) return;
    vkr::defer([v] { vk.vkDestroyImageView(vkr::g.dev, v, nullptr); });
}

std::shared_ptr<Texture> texture_for(GLenum target, bool) {
    State& s = ctx().s;
    Unit& u = s.units[s.active_unit];
    if (target == GL_TEXTURE_CUBE_MAP || (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z))
        return u.cube;
    if (target == GL_TEXTURE_2D) return u.tex2d;
    return nullptr;
}

namespace {

int face_of(GLenum target) {
    return target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
               ? int(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
}

bool mip_filter(GLenum f) { return f != GL_NEAREST && f != GL_LINEAR; }

// The image for a texture whose level `level` will be (w x h) in format f: the one it has if
// that fits, a larger one (with the levels it had copied over), or a new one.
bool ensure_image(Texture& t, VkFormat f, bool depth, int level, int w, int h) {
    const int w0 = std::max(1, w << level), h0 = std::max(1, h << level);
    Image* cur = t.image.get();
    if (cur && cur->format == f && (level == 0 ? (cur->w == w && cur->h == h)
                                                : ((std::max(1, cur->w >> level) == w) && (std::max(1, cur->h >> level) == h)))) {
        if (level < cur->levels) return true;
        // more levels: a new image with the whole chain, the old levels copied over
        auto n = image_new(f, cur->w, cur->h, full_levels(cur->w, cur->h), t.target == GL_TEXTURE_CUBE_MAP,
                           VK_SAMPLE_COUNT_1_BIT, texture_usage(f, depth));
        if (!n) return false;
        n->aspect = cur->aspect;
        to_layout(*cur, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        to_layout(*n, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        std::vector<VkImageCopy> regions;
        for (int l = 0; l < cur->levels; ++l)
            if (t.defined & (1u << l)) {
                VkImageCopy r{};
                r.srcSubresource = {cur->aspect, std::uint32_t(l), 0, std::uint32_t(cur->layers)};
                r.dstSubresource = r.srcSubresource;
                r.extent = {std::uint32_t(std::max(1, cur->w >> l)), std::uint32_t(std::max(1, cur->h >> l)), 1};
                regions.push_back(r);
            }
        if (!regions.empty())
            vk.vkCmdCopyImage(vkr::cmd(), cur->img.img, cur->layout, n->img.img, n->layout, std::uint32_t(regions.size()),
                              regions.data());
        to_layout(*cur, cur->rest);
        to_layout(*n, n->rest);
        t.image = n;
        return true;
    }
    if (level != 0 && cur) {
        // a level that doesn't match level 0: GL keeps it (the texture is incomplete); not kept here
        return false;
    }
    const bool cube = t.target == GL_TEXTURE_CUBE_MAP;
    int levels = 1;
    if (level > 0) levels = full_levels(w0, h0);
    auto n = image_new(f, w0, h0, levels, cube, VK_SAMPLE_COUNT_1_BIT, texture_usage(f, depth));
    if (!n) return false;
    t.image = n;
    t.defined = 0;
    return true;
}

void settle_one(Image& i) {
    if (i.layout != i.rest) {
        to_layout(i, i.rest);
    }
}

}  // namespace

// Images that uploads left in TRANSFER_DST go back to their resting layout (one barrier each)
void settle() {
    for (Image* i : g_unsettled) settle_one(*i);
    g_unsettled.clear();
}

namespace {

void upload(Texture& t, const PixelFormat& pf, int level, int face, int x, int y, int w, int h, const void* pixels,
            std::size_t compressed_size = 0) {
    if (!pixels || w <= 0 || h <= 0 || !t.image) return;
    if (level < 0 || level >= t.image->levels || x < 0 || y < 0 || x + w > std::max(1, t.image->w >> level) ||
        y + h > std::max(1, t.image->h >> level))
        return set_error(GL_INVALID_VALUE);  // outside the level: no copy (Vulkan would write out of bounds)
    const State& s = ctx().s;
    std::size_t bytes;
    if (pf.compressed) {
        bytes = compressed_size;
    } else {
        bytes = std::size_t(w) * h * pf.dst_bytes;
    }
    vkr::Slice sl = vkr::stream(bytes, 16);
    if (pf.compressed) {
        std::memcpy(sl.ptr, pixels, bytes);
    } else {
        const int row_px = s.unpack_row_length > 0 ? s.unpack_row_length : w;
        std::size_t src_row = std::size_t(row_px) * pf.src_bytes;
        const std::size_t a = std::size_t(std::max(1, s.unpack_alignment));
        src_row = (src_row + a - 1) / a * a;
        const auto* src = static_cast<const std::uint8_t*>(pixels);
        for (int r = 0; r < h; ++r) convert_row(pf, src + r * src_row, sl.ptr + std::size_t(r) * w * pf.dst_bytes, w);
    }
    Image& img = *t.image;
    if (img.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
        vkr::memory_barrier(vkr::cmd());  // two copies into one image: in order
    to_layout(img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (std::find(g_unsettled.begin(), g_unsettled.end(), &img) == g_unsettled.end()) g_unsettled.push_back(&img);
    VkBufferImageCopy r{};
    r.bufferOffset = sl.offset;
    r.imageSubresource = {img.aspect & VK_IMAGE_ASPECT_STENCIL_BIT ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : img.aspect,
                          std::uint32_t(level), std::uint32_t(face), 1};
    r.imageOffset = {x, y, 0};
    r.imageExtent = {std::uint32_t(w), std::uint32_t(h), 1};
    vk.vkCmdCopyBufferToImage(vkr::cmd(), sl.buf, img.img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    ++g_stats.uploads;
}

void tex_image(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, const PixelFormat& pf,
               const void* pixels, std::size_t compressed_size) {
    auto t = texture_for(target);
    if (!t) return set_error(GL_INVALID_OPERATION);
    if (t->immutable) return set_error(GL_INVALID_OPERATION);
    if (level < 0 || level > 15 || w < 0 || h < 0) return set_error(GL_INVALID_VALUE);
    if (!ensure_image(*t, pf.vk, pf.depth, level, std::max(w, 1), std::max(h, 1))) {
        if (!t->image) return set_error(GL_OUT_OF_MEMORY);
        static int warned = 0;
        if (warned++ < 4) LOGW("vk: texture %u level %d (%dx%d) doesn't match its level 0: not kept", t->name, level, w, h);
        return;
    }
    if (level == 0) {
        t->w = w;
        t->h = h;
        t->internal = internal;
        if (!swizzle_eq(t->swizzle, pf.swizzle)) t->view_levels = -1;  // the view is made again
        t->swizzle = pf.swizzle;
    }
    t->defined |= 1u << level;
    upload(*t, pf, level, face_of(target), 0, 0, w, h, pixels, compressed_size);
}

}  // namespace

bool texture_complete(Texture& t) {
    if (!t.image || !(t.defined & 1u)) return false;
    if (!mip_filter(t.min_filter)) return true;
    if (t.immutable) return true;
    const int last = std::min(full_levels(t.w, t.h) - 1, t.max_level);
    for (int l = t.base_level; l <= last; ++l)
        if (!(t.defined & (1u << l))) return false;
    return true;
}

VkImageView texture_view(Texture& t) {
    Image& img = *t.image;
    int levels = 1;
    if (mip_filter(t.min_filter)) {
        const int last = std::min({img.levels - 1, t.max_level, 15});
        levels = 0;
        for (int l = t.base_level; l <= last && (t.immutable || (t.defined & (1u << l))); ++l) ++levels;
        levels = std::max(levels, 1);
    }
    if (t.view && t.view_levels == levels && t.view_image == img.id) return t.view;
    destroy_view(t.view);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img.img.img;
    vi.viewType = img.cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = img.format;
    vi.components = t.swizzle;
    VkImageAspectFlags aspect = img.aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : img.aspect;
    vi.subresourceRange = {aspect, std::uint32_t(std::min(t.base_level, img.levels - 1)), std::uint32_t(levels), 0,
                           std::uint32_t(img.layers)};
    vk.vkCreateImageView(vkr::g.dev, &vi, nullptr, &t.view);
    t.view_levels = levels;
    t.view_image = img.id;
    return t.view;
}

VkSampler sampler_for(const Texture& t) {
    struct Key {
        std::uint32_t min, mag, mip, ws, wt, wr, cmp, func;
        float aniso, min_lod, max_lod;
        bool operator==(const Key& o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
    };
    struct Hash {
        size_t operator()(const Key& k) const {
            size_t h = 1469598103934665603ull;
            const auto* p = reinterpret_cast<const unsigned char*>(&k);
            for (size_t i = 0; i < sizeof(k); ++i) h = (h ^ p[i]) * 1099511628211ull;
            return h;
        }
    };
    static std::unordered_map<Key, VkSampler, Hash> cache;
    auto filt = [](GLenum f) { return f == GL_NEAREST || f == GL_NEAREST_MIPMAP_NEAREST || f == GL_NEAREST_MIPMAP_LINEAR ? VK_FILTER_NEAREST : VK_FILTER_LINEAR; };
    auto wrap = [](GLenum w) {
        switch (w) {
        case GL_CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case GL_MIRRORED_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    };
    Key k{};
    k.min = filt(t.min_filter);
    k.mag = filt(t.mag_filter);
    const bool mips = mip_filter(t.min_filter);
    k.mip = (t.min_filter == GL_NEAREST_MIPMAP_LINEAR || t.min_filter == GL_LINEAR_MIPMAP_LINEAR) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    k.ws = wrap(t.wrap_s);
    k.wt = wrap(t.wrap_t);
    k.wr = wrap(t.wrap_r);
    k.cmp = t.compare_mode == GL_COMPARE_REF_TO_TEXTURE;
    k.func = t.compare_func;
    k.aniso = vkr::g.caps.anisotropy && mips ? std::min(t.anisotropy, vkr::g.caps.max_anisotropy) : 1.0f;
    k.min_lod = mips ? std::max(0.0f, t.min_lod) : 0.0f;
    k.max_lod = mips ? t.max_lod : 0.25f;
    auto it = cache.find(k);
    if (it != cache.end()) return it->second;
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VkFilter(k.mag);
    si.minFilter = VkFilter(k.min);
    si.mipmapMode = VkSamplerMipmapMode(k.mip);
    si.addressModeU = VkSamplerAddressMode(k.ws);
    si.addressModeV = VkSamplerAddressMode(k.wt);
    si.addressModeW = VkSamplerAddressMode(k.wr);
    si.anisotropyEnable = k.aniso > 1.0f;
    si.maxAnisotropy = k.aniso;
    si.compareEnable = k.cmp;
    si.compareOp = VkCompareOp(k.func - GL_NEVER);
    si.minLod = k.min_lod;
    si.maxLod = k.max_lod;
    VkSampler smp = VK_NULL_HANDLE;
    vk.vkCreateSampler(vkr::g.dev, &si, nullptr, &smp);
    cache[k] = smp;
    return smp;
}

// ---- buffers ----------------------------------------------------------------------------------

namespace {

constexpr VkBufferUsageFlags kBufUsage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT;

std::unordered_map<VkDeviceSize, std::vector<vkr::Buf>> g_buf_pool;

VkDeviceSize pool_size(std::size_t n) { return (VkDeviceSize(std::max<std::size_t>(n, 16)) + 255) & ~VkDeviceSize(255); }

vkr::Buf buf_get(std::size_t n) {
    VkDeviceSize sz = pool_size(n);
    auto& v = g_buf_pool[sz];
    if (!v.empty()) {
        vkr::Buf b = v.back();
        v.pop_back();
        return b;
    }
    return vkr::buffer_create(sz, kBufUsage, true);
}

void buf_put_later(vkr::Buf b) {
    if (!b.buf) return;
    vkr::defer([b] {
        auto& v = g_buf_pool[b.size];
        if (v.size() < 64) v.push_back(b);
        else {
            vkr::Buf x = b;
            vkr::buffer_destroy(x);
        }
    });
}

bool in_flight(const Buffer& b) { return b.last_use > vkr::completed_serial(); }

}  // namespace

Buffer::~Buffer() { buf_put_later(b); }

void buffer_write(Buffer& b, std::size_t off, const void* data, std::size_t n) {
    if (!n || off + n > b.size) return;
    if (!b.shadow.empty()) std::memcpy(b.shadow.data() + off, data, n);
    if (!in_flight(b)) {
        std::memcpy(b.b.ptr + off, data, n);
        return;
    }
    if (!b.shadow.empty()) {  // a new buffer with the new contents; the old one lives until the GPU is done
        vkr::Buf nb = buf_get(b.size);
        if (!nb.buf) return;
        std::memcpy(nb.ptr, b.shadow.data(), b.size);
        buf_put_later(b.b);
        b.b = nb;
        b.last_use = b.last_write = 0;
        ++g_stats.renames;
        return;
    }
    // large and in use: copied in the command stream
    vkr::Slice sl = vkr::stream(n, 16);
    std::memcpy(sl.ptr, data, n);
    end_pass();
    vkr::memory_barrier(vkr::cmd());
    VkBufferCopy c{sl.offset, off, n};
    vk.vkCmdCopyBuffer(vkr::cmd(), sl.buf, b.b.buf, 1, &c);
    vkr::memory_barrier(vkr::cmd());
    b.last_use = b.last_write = vkr::serial();  // the GPU writes it: no CPU access until this frame is done
    ++g_stats.splits;
}

namespace {

std::shared_ptr<Buffer>* buffer_binding(GLenum target) {
    State& s = ctx().s;
    switch (target) {
    case GL_ARRAY_BUFFER: return &s.array_buffer;
    case GL_ELEMENT_ARRAY_BUFFER: return &s.vao->elements;
    case GL_COPY_READ_BUFFER: return &s.copy_read;
    case GL_COPY_WRITE_BUFFER: return &s.copy_write;
    case GL_PIXEL_PACK_BUFFER: return &s.pixel_pack;
    case GL_PIXEL_UNPACK_BUFFER: return &s.pixel_unpack;
    case GL_UNIFORM_BUFFER: return &s.uniform_buffer;
    default: return nullptr;
    }
}

}  // namespace

// ---- GL: textures -----------------------------------------------------------------------------

extern "C" {

static void GL_APIENTRY vk_glGenTextures(GLsizei n, GLuint* t) {
    GLVK_LOCK;
    for (GLsizei i = 0; i < n; ++i) t[i] = g_shared.textures.gen();
}

static void GL_APIENTRY vk_glDeleteTextures(GLsizei n, const GLuint* t) {
    GLVK_LOCK;
    State& s = ctx().s;
    for (GLsizei i = 0; i < n; ++i) {
        if (!t[i]) continue;
        auto tex = g_shared.textures.get(t[i]);
        if (tex) {
            for (Unit& u : s.units) {
                if (u.tex2d == tex) u.tex2d = nullptr;
                if (u.cube == tex) u.cube = nullptr;
            }
            for (auto* fbp : {&s.draw_fb, &s.read_fb})  // attached to a bound framebuffer: detached first
                if (*fbp)
                    for (Attachment* a : {&(*fbp)->color, &(*fbp)->depth, &(*fbp)->stencil})
                        if (a->tex == tex) {
                            *a = Attachment{};
                            (*fbp)->version = next_fb_version();
                        }
        }
        g_shared.textures.map.erase(t[i]);
    }
}

static void GL_APIENTRY vk_glBindTexture(GLenum target, GLuint name) {
    GLVK_LOCK;
    State& s = ctx().s;
    Unit& u = s.units[s.active_unit];
    std::shared_ptr<Texture> t;
    if (name) {
        auto& slot = g_shared.textures.map[name];
        if (!slot) {
            slot = std::make_shared<Texture>();
            slot->name = name;
            slot->target = target;
            if (target == GL_TEXTURE_CUBE_MAP) slot->wrap_s = slot->wrap_t = slot->wrap_r = GL_REPEAT;
        }
        if (slot->target != target) return set_error(GL_INVALID_OPERATION);
        t = slot;
    }
    if (target == GL_TEXTURE_2D) u.tex2d = t;
    else if (target == GL_TEXTURE_CUBE_MAP) u.cube = t;
    else set_error(GL_INVALID_ENUM);
}

static GLboolean GL_APIENTRY vk_glIsTexture(GLuint name) {
    GLVK_LOCK;
    return g_shared.textures.get(name) ? GL_TRUE : GL_FALSE;
}

static void GL_APIENTRY vk_glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border,
                                        GLenum format, GLenum type, const void* pixels) {
    GLVK_LOCK;
    (void)border;
    PixelFormat pf;
    if (!pixel_format(GLenum(internal), format, type, pf)) {
        static int warned = 0;
        if (warned++ < 8) LOGW("vk: glTexImage2D format 0x%x/0x%x/0x%x not carried out", internal, format, type);
        return set_error(GL_INVALID_ENUM);
    }
    tex_image(target, level, GLenum(internal), w, h, pf, pixels, 0);
}

static void GL_APIENTRY vk_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                                           GLenum format, GLenum type, const void* pixels) {
    GLVK_LOCK;
    if (level < 0 || level > 15) return set_error(GL_INVALID_VALUE);
    auto t = texture_for(target);
    if (!t || !t->image || !(t->defined & (1u << level))) return set_error(GL_INVALID_OPERATION);
    PixelFormat pf;
    // the texture's own format decides the image; the given format/type the source texels
    if (!pixel_format(t->internal, format, type, pf) || pf.vk != t->image->format) {
        PixelFormat own;
        bool ok = pixel_format(GL_NONE, format, type, pf) && pixel_format(t->internal, GL_NONE, GL_NONE, own);
        if (ok && pf.vk != t->image->format) {
            // 8-bit texels into a packed 16-bit image (ES 3: RGB565, RGBA4 and RGB5_A1 take GL_UNSIGNED_BYTE)
            const VkFormat img = t->image->format;
            int conv = 0;
            if (type == GL_UNSIGNED_BYTE && format == GL_RGBA && img == VK_FORMAT_R4G4B4A4_UNORM_PACK16) conv = 6;
            else if (type == GL_UNSIGNED_BYTE && format == GL_RGBA && img == VK_FORMAT_R5G5B5A1_UNORM_PACK16) conv = 7;
            else if (type == GL_UNSIGNED_BYTE && format == GL_RGB && img == VK_FORMAT_R5G6B5_UNORM_PACK16) conv = 8;
            if (conv) {
                pf.vk = img;
                pf.convert = conv;
                pf.src_bytes = conv == 8 ? 3 : 4;
                pf.dst_bytes = 2;
            } else {
                ok = false;
            }
        }
        if (!ok) {
            static int warned = 0;
            if (warned++ < 8)
                LOGW("vk: glTexSubImage2D 0x%x/0x%x into a 0x%x texture not carried out", format, type, t->internal);
            return set_error(GL_INVALID_OPERATION);
        }
    }
    upload(*t, pf, level, face_of(target), x, y, w, h, pixels);
}

static void GL_APIENTRY vk_glCompressedTexImage2D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h,
                                                  GLint, GLsizei size, const void* data) {
    GLVK_LOCK;
    PixelFormat pf;
    if (!compressed_format(internal, pf)) {
        static int warned = 0;
        if (warned++ < 8) LOGW("vk: compressed format 0x%x not carried out", internal);
        return set_error(GL_INVALID_ENUM);
    }
    tex_image(target, level, internal, w, h, pf, data, std::size_t(size));
}

static void GL_APIENTRY vk_glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                                                     GLenum format, GLsizei size, const void* data) {
    GLVK_LOCK;
    auto t = texture_for(target);
    PixelFormat pf;
    if (!t || !t->image || !compressed_format(format, pf) || pf.vk != t->image->format)
        return set_error(GL_INVALID_OPERATION);
    upload(*t, pf, level, face_of(target), x, y, w, h, data, std::size_t(size));
}

static void GL_APIENTRY vk_glTexStorage2D(GLenum target, GLsizei levels, GLenum internal, GLsizei w, GLsizei h) {
    GLVK_LOCK;
    auto t = texture_for(target);
    PixelFormat pf;
    if (!t || t->immutable) return set_error(GL_INVALID_OPERATION);
    if (!pixel_format(internal, GL_NONE, GL_NONE, pf)) return set_error(GL_INVALID_ENUM);
    if (levels < 1 || w < 1 || h < 1) return set_error(GL_INVALID_VALUE);
    if (levels > full_levels(w, h)) return set_error(GL_INVALID_OPERATION);
    auto n = image_new(pf.vk, w, h, levels, target == GL_TEXTURE_CUBE_MAP, VK_SAMPLE_COUNT_1_BIT, texture_usage(pf.vk, pf.depth));
    if (!n) return set_error(GL_OUT_OF_MEMORY);
    t->image = n;
    t->immutable = true;
    t->immutable_levels = levels;
    t->w = w;
    t->h = h;
    t->internal = internal;
    t->swizzle = pf.swizzle;
    t->defined = levels >= 32 ? ~0u : ((1u << levels) - 1);
}

static void tex_param(GLenum target, GLenum pname, float f, GLint i) {
    auto t = texture_for(target);
    if (!t) return set_error(GL_INVALID_OPERATION);
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER:
        if (mip_filter(GLenum(i)) != mip_filter(t->min_filter)) t->view_levels = -1;
        t->min_filter = GLenum(i);
        break;
    case GL_TEXTURE_MAG_FILTER: t->mag_filter = GLenum(i); break;
    case GL_TEXTURE_WRAP_S: t->wrap_s = GLenum(i); break;
    case GL_TEXTURE_WRAP_T: t->wrap_t = GLenum(i); break;
    case GL_TEXTURE_WRAP_R: t->wrap_r = GLenum(i); break;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT: t->anisotropy = std::max(1.0f, f); break;
    case GL_TEXTURE_MIN_LOD: t->min_lod = f; break;
    case GL_TEXTURE_MAX_LOD: t->max_lod = f; break;
    case GL_TEXTURE_BASE_LEVEL: t->base_level = std::clamp(i, 0, 15); t->view_levels = -1; break;
    case GL_TEXTURE_MAX_LEVEL: t->max_level = std::max(i, 0); t->view_levels = -1; break;
    case GL_TEXTURE_COMPARE_MODE: t->compare_mode = GLenum(i); break;
    case GL_TEXTURE_COMPARE_FUNC: t->compare_func = GLenum(i); break;
    default: break;
    }
}

static void GL_APIENTRY vk_glTexParameteri(GLenum target, GLenum pname, GLint v) { GLVK_LOCK; tex_param(target, pname, float(v), v); }
static void GL_APIENTRY vk_glTexParameterf(GLenum target, GLenum pname, GLfloat v) { GLVK_LOCK; tex_param(target, pname, v, GLint(v)); }
static void GL_APIENTRY vk_glTexParameteriv(GLenum target, GLenum pname, const GLint* v) { GLVK_LOCK; tex_param(target, pname, float(v[0]), v[0]); }
static void GL_APIENTRY vk_glTexParameterfv(GLenum target, GLenum pname, const GLfloat* v) { GLVK_LOCK; tex_param(target, pname, v[0], GLint(v[0])); }

static void get_tex_param(GLenum target, GLenum pname, float* f, GLint* i) {
    auto t = texture_for(target);
    if (!t) return set_error(GL_INVALID_OPERATION);
    double v = 0;
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: v = t->min_filter; break;
    case GL_TEXTURE_MAG_FILTER: v = t->mag_filter; break;
    case GL_TEXTURE_WRAP_S: v = t->wrap_s; break;
    case GL_TEXTURE_WRAP_T: v = t->wrap_t; break;
    case GL_TEXTURE_WRAP_R: v = t->wrap_r; break;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT: v = t->anisotropy; break;
    case GL_TEXTURE_IMMUTABLE_FORMAT: v = t->immutable; break;
    case GL_TEXTURE_IMMUTABLE_LEVELS: v = t->immutable_levels; break;
    case GL_TEXTURE_BASE_LEVEL: v = t->base_level; break;
    case GL_TEXTURE_MAX_LEVEL: v = t->max_level; break;
    default: return set_error(GL_INVALID_ENUM);
    }
    if (f) *f = float(v);
    if (i) *i = GLint(v);
}
static void GL_APIENTRY vk_glGetTexParameteriv(GLenum target, GLenum pname, GLint* v) { GLVK_LOCK; get_tex_param(target, pname, nullptr, v); }
static void GL_APIENTRY vk_glGetTexParameterfv(GLenum target, GLenum pname, GLfloat* v) { GLVK_LOCK; get_tex_param(target, pname, v, nullptr); }

static void GL_APIENTRY vk_glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint* v) {
    GLVK_LOCK;
    auto t = texture_for(target);
    if (!t) return set_error(GL_INVALID_OPERATION);
    if (level < 0 || level > 15) return set_error(GL_INVALID_VALUE);
    const bool has = t->image && (t->defined & (1u << level));
    switch (pname) {
    case GL_TEXTURE_WIDTH: *v = has ? std::max(1, t->w >> level) : 0; break;
    case GL_TEXTURE_HEIGHT: *v = has ? std::max(1, t->h >> level) : 0; break;
    case GL_TEXTURE_INTERNAL_FORMAT: *v = has ? GLint(t->internal) : GL_RGBA; break;
    case GL_TEXTURE_SAMPLES: *v = 0; break;
    default: *v = 0; break;
    }
}

static void GL_APIENTRY vk_glGenerateMipmap(GLenum target) {
    GLVK_LOCK;
    auto t = texture_for(target);
    if (!t || !t->image || !(t->defined & 1u)) return set_error(GL_INVALID_OPERATION);
    const int n = full_levels(t->w, t->h);
    if (t->image->levels < n && !ensure_image(*t, t->image->format, t->image->aspect != VK_IMAGE_ASPECT_COLOR_BIT, n - 1, std::max(1, t->w >> (n - 1)),
                                               std::max(1, t->h >> (n - 1))))
        return set_error(GL_OUT_OF_MEMORY);
    Image& img = *t->image;
    const int levels = t->immutable ? img.levels : n;
    to_layout(img, VK_IMAGE_LAYOUT_GENERAL);
    for (int l = 1; l < levels; ++l) {
        VkImageBlit b{};
        b.srcSubresource = {img.aspect, std::uint32_t(l - 1), 0, std::uint32_t(img.layers)};
        b.dstSubresource = {img.aspect, std::uint32_t(l), 0, std::uint32_t(img.layers)};
        b.srcOffsets[1] = {std::max(1, img.w >> (l - 1)), std::max(1, img.h >> (l - 1)), 1};
        b.dstOffsets[1] = {std::max(1, img.w >> l), std::max(1, img.h >> l), 1};
        vk.vkCmdBlitImage(vkr::cmd(), img.img.img, VK_IMAGE_LAYOUT_GENERAL, img.img.img, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                          VK_FILTER_LINEAR);
        vkr::memory_barrier(vkr::cmd());
    }
    to_layout(img, img.rest);
    t->defined |= (levels >= 32 ? ~0u : ((1u << levels) - 1));
    t->view_levels = -1;
}

// ---- GL: buffers ------------------------------------------------------------------------------

static void GL_APIENTRY vk_glGenBuffers(GLsizei n, GLuint* b) {
    GLVK_LOCK;
    for (GLsizei i = 0; i < n; ++i) b[i] = g_shared.buffers.gen();
}

static void GL_APIENTRY vk_glDeleteBuffers(GLsizei n, const GLuint* b) {
    GLVK_LOCK;
    Context& c = ctx();
    State& s = c.s;
    for (GLsizei i = 0; i < n; ++i) {
        auto buf = g_shared.buffers.get(b[i]);
        if (!buf) {
            g_shared.buffers.map.erase(b[i]);
            continue;
        }
        for (auto* p : {&s.array_buffer, &s.copy_read, &s.copy_write, &s.pixel_pack, &s.pixel_unpack, &s.uniform_buffer})
            if (*p == buf) *p = nullptr;
        auto unbind = [&](VertexArray& v) {
            if (v.elements == buf) v.elements = nullptr;
            for (auto& a : v.attribs)
                if (a.buffer == buf) a.buffer = nullptr;
        };
        unbind(*s.vao);
        g_shared.buffers.map.erase(b[i]);
    }
}

static void GL_APIENTRY vk_glBindBuffer(GLenum target, GLuint name) {
    GLVK_LOCK;
    auto* slot = buffer_binding(target);
    if (!slot) return set_error(GL_INVALID_ENUM);
    if (!name) {
        *slot = nullptr;
        return;
    }
    auto& b = g_shared.buffers.map[name];
    if (!b) {
        b = std::make_shared<Buffer>();
        b->name = name;
    }
    *slot = b;
}

static GLboolean GL_APIENTRY vk_glIsBuffer(GLuint name) {
    GLVK_LOCK;
    return g_shared.buffers.get(name) ? GL_TRUE : GL_FALSE;
}

static void GL_APIENTRY vk_glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    GLVK_LOCK;
    auto* slot = buffer_binding(target);
    if (!slot) return set_error(GL_INVALID_ENUM);
    if (!*slot) return set_error(GL_INVALID_OPERATION);
    if (size < 0) return set_error(GL_INVALID_VALUE);
    Buffer& b = **slot;
    const std::size_t n = std::size_t(size);
    // a buffer the GPU may still read is replaced; one it doesn't is reused when its size fits
    if (!b.b.buf || in_flight(b) || pool_size(n) != b.b.size) {
        buf_put_later(b.b);
        b.b = buf_get(n);
        b.last_use = b.last_write = 0;
        if (!b.b.buf) {
            b.size = 0;
            return set_error(GL_OUT_OF_MEMORY);
        }
    }
    b.size = n;
    b.usage = usage;
    if (n <= kShadowMax) b.shadow.assign(n, 0);
    else b.shadow.clear();
    if (data) {
        std::memcpy(b.b.ptr, data, n);
        if (!b.shadow.empty()) std::memcpy(b.shadow.data(), data, n);
    }
}

static void GL_APIENTRY vk_glBufferSubData(GLenum target, GLintptr off, GLsizeiptr size, const void* data) {
    GLVK_LOCK;
    auto* slot = buffer_binding(target);
    if (!slot || !*slot) return set_error(GL_INVALID_OPERATION);
    if (off < 0 || size < 0 || std::size_t(off + size) > (*slot)->size) return set_error(GL_INVALID_VALUE);
    if (data) buffer_write(**slot, std::size_t(off), data, std::size_t(size));
}

static void GL_APIENTRY vk_glGetBufferParameteriv(GLenum target, GLenum pname, GLint* v) {
    GLVK_LOCK;
    auto* slot = buffer_binding(target);
    if (!slot || !*slot) return set_error(GL_INVALID_OPERATION);
    switch (pname) {
    case GL_BUFFER_SIZE: *v = GLint((*slot)->size); break;
    case GL_BUFFER_USAGE: *v = GLint((*slot)->usage); break;
    case GL_BUFFER_MAPPED: *v = (*slot)->mapped; break;
    case GL_BUFFER_ACCESS_FLAGS: *v = GLint((*slot)->map_access); break;
    default: set_error(GL_INVALID_ENUM);
    }
}

static void* GL_APIENTRY vk_glMapBufferRange(GLenum target, GLintptr off, GLsizeiptr len, GLbitfield access) {
    GLVK_LOCK;
    auto* slot = buffer_binding(target);
    if (!slot || !*slot || (*slot)->mapped) {
        set_error(GL_INVALID_OPERATION);
        return nullptr;
    }
    Buffer& b = **slot;
    if (off < 0 || len < 0 || std::size_t(off + len) > b.size) {
        set_error(GL_INVALID_VALUE);
        return nullptr;
    }
    b.mapped = true;
    b.map_access = access;
    b.map_offset = std::size_t(off);
    b.map_length = std::size_t(len);
    b.map_copy.resize(b.map_length);
    // the current contents: read, or kept where the game doesn't write (unless it invalidates)
    if ((access & GL_MAP_READ_BIT) || !(access & (GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT))) {
        if (!b.shadow.empty()) {
            std::memcpy(b.map_copy.data(), b.shadow.data() + off, b.map_length);
        } else {
            // the GPU only reads buffers, except the copies buffer_write records
            const bool wait = (access & GL_MAP_READ_BIT) ? in_flight(b) : b.last_write > vkr::completed_serial();
            if (wait) {
                end_pass();
                vkr::submit_and_wait();
                cb_reset();
            }
            std::memcpy(b.map_copy.data(), b.b.ptr + off, b.map_length);
        }
    }
    return b.map_copy.data();
}

static void GL_APIENTRY vk_glFlushMappedBufferRange(GLenum target, GLintptr off, GLsizeiptr len) {
    GLVK_LOCK;
    auto* slot = buffer_binding(target);
    if (!slot || !*slot || !(*slot)->mapped) return set_error(GL_INVALID_OPERATION);
    Buffer& b = **slot;
    if (off < 0 || len < 0 || std::size_t(off + len) > b.map_length) return set_error(GL_INVALID_VALUE);
    buffer_write(b, b.map_offset + std::size_t(off), b.map_copy.data() + off, std::size_t(len));
}

static GLboolean GL_APIENTRY vk_glUnmapBuffer(GLenum target) {
    GLVK_LOCK;
    auto* slot = buffer_binding(target);
    if (!slot || !*slot || !(*slot)->mapped) {
        set_error(GL_INVALID_OPERATION);
        return GL_FALSE;
    }
    Buffer& b = **slot;
    if ((b.map_access & GL_MAP_WRITE_BIT) && !(b.map_access & GL_MAP_FLUSH_EXPLICIT_BIT))
        buffer_write(b, b.map_offset, b.map_copy.data(), b.map_length);
    b.mapped = false;
    b.map_access = 0;
    std::vector<std::uint8_t>().swap(b.map_copy);
    return GL_TRUE;
}

static void* GL_APIENTRY vk_glMapBufferOES(GLenum target, GLenum) {
    std::size_t size;
    {
        GLVK_LOCK;
        auto* slot = buffer_binding(target);
        if (!slot || !*slot) {
            set_error(GL_INVALID_OPERATION);
            return nullptr;
        }
        size = (*slot)->size;
    }
    return vk_glMapBufferRange(target, 0, GLsizeiptr(size), GL_MAP_WRITE_BIT);
}

// ---- GL: renderbuffers ------------------------------------------------------------------------

static void GL_APIENTRY vk_glGenRenderbuffers(GLsizei n, GLuint* r) {
    GLVK_LOCK;
    for (GLsizei i = 0; i < n; ++i) r[i] = g_shared.renderbuffers.gen();
}

static void GL_APIENTRY vk_glDeleteRenderbuffers(GLsizei n, const GLuint* r) {
    GLVK_LOCK;
    State& s = ctx().s;
    for (GLsizei i = 0; i < n; ++i) {
        auto rb = g_shared.renderbuffers.get(r[i]);
        if (rb && s.renderbuffer == rb) s.renderbuffer = nullptr;
        if (rb)
            for (auto* fbp : {&s.draw_fb, &s.read_fb})
                if (*fbp)
                    for (Attachment* a : {&(*fbp)->color, &(*fbp)->depth, &(*fbp)->stencil})
                        if (a->rb == rb) {
                            *a = Attachment{};
                            (*fbp)->version = next_fb_version();
                        }
        g_shared.renderbuffers.map.erase(r[i]);
    }
}

static void GL_APIENTRY vk_glBindRenderbuffer(GLenum, GLuint name) {
    GLVK_LOCK;
    State& s = ctx().s;
    if (!name) {
        s.renderbuffer = nullptr;
        return;
    }
    auto& rb = g_shared.renderbuffers.map[name];
    if (!rb) {
        rb = std::make_shared<Renderbuffer>();
        rb->name = name;
    }
    s.renderbuffer = rb;
}

static GLboolean GL_APIENTRY vk_glIsRenderbuffer(GLuint name) {
    GLVK_LOCK;
    return g_shared.renderbuffers.get(name) ? GL_TRUE : GL_FALSE;
}

}  // extern "C"

bool renderbuffer_format(GLenum internal, VkFormat& f, VkImageAspectFlags& aspect) {
    aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    switch (internal) {
    case GL_RGBA4: case GL_RGB5_A1: case GL_RGB565: case GL_RGBA8: case GL_RGB8: case GL_RGBA: case GL_RGB:
        f = VK_FORMAT_R8G8B8A8_UNORM;
        return true;
    case GL_SRGB8_ALPHA8: f = VK_FORMAT_R8G8B8A8_SRGB; return true;
    case GL_R8: f = VK_FORMAT_R8_UNORM; return true;
    case GL_RG8: f = VK_FORMAT_R8G8_UNORM; return true;
    case GL_DEPTH_COMPONENT16: case GL_DEPTH_COMPONENT24: case GL_DEPTH_COMPONENT32F: case GL_DEPTH_COMPONENT:
    case GL_DEPTH24_STENCIL8: case GL_DEPTH32F_STENCIL8: case GL_STENCIL_INDEX8:
        // one combined depth/stencil format: a framebuffer's depth and stencil are one image in Vulkan
        f = vkr::g.caps.depth_stencil;
        aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        return true;
    default: return false;
    }
}

extern "C" {

static void rb_storage(GLsizei samples, GLenum internal, GLsizei w, GLsizei h) {
    State& s = ctx().s;
    if (!s.renderbuffer) return set_error(GL_INVALID_OPERATION);
    VkFormat f;
    VkImageAspectFlags aspect;
    if (!renderbuffer_format(internal, f, aspect)) return set_error(GL_INVALID_ENUM);
    Renderbuffer& rb = *s.renderbuffer;
    VkSampleCountFlagBits sc = VK_SAMPLE_COUNT_1_BIT;
    if (samples > 1) sc = samples >= 8 ? VK_SAMPLE_COUNT_8_BIT : samples >= 4 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_2_BIT;
    const bool ds = aspect != VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              (ds ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    rb.image = image_new(f, w, h, 1, false, sc, usage);
    if (!rb.image) return set_error(GL_OUT_OF_MEMORY);
    rb.internal = internal;
    rb.w = w;
    rb.h = h;
    rb.samples = samples > 1 ? int(sc) : 0;
    // framebuffers using it see the change
    for (auto& [n, fb] : g_shared.framebuffers.map)
        if (fb)
            for (Attachment* a : {&fb->color, &fb->depth, &fb->stencil})
                if (a->rb.get() == &rb) fb->version = next_fb_version();
}

static void GL_APIENTRY vk_glRenderbufferStorage(GLenum, GLenum internal, GLsizei w, GLsizei h) {
    GLVK_LOCK;
    rb_storage(0, internal, w, h);
}

static void GL_APIENTRY vk_glRenderbufferStorageMultisample(GLenum, GLsizei samples, GLenum internal, GLsizei w, GLsizei h) {
    GLVK_LOCK;
    rb_storage(samples, internal, w, h);
}

static void GL_APIENTRY vk_glGetRenderbufferParameteriv(GLenum, GLenum pname, GLint* v) {
    GLVK_LOCK;
    State& s = ctx().s;
    if (!s.renderbuffer) return set_error(GL_INVALID_OPERATION);
    Renderbuffer& rb = *s.renderbuffer;
    switch (pname) {
    case GL_RENDERBUFFER_WIDTH: *v = rb.w; break;
    case GL_RENDERBUFFER_HEIGHT: *v = rb.h; break;
    case GL_RENDERBUFFER_INTERNAL_FORMAT: *v = GLint(rb.internal); break;
    case GL_RENDERBUFFER_SAMPLES: *v = rb.samples; break;
    case GL_RENDERBUFFER_RED_SIZE: case GL_RENDERBUFFER_GREEN_SIZE: case GL_RENDERBUFFER_BLUE_SIZE:
    case GL_RENDERBUFFER_ALPHA_SIZE:
        *v = rb.image && rb.image->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? 8 : 0;
        break;
    case GL_RENDERBUFFER_DEPTH_SIZE: *v = rb.image && (rb.image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? 24 : 0; break;
    case GL_RENDERBUFFER_STENCIL_SIZE: *v = rb.image && (rb.image->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? 8 : 0; break;
    default: set_error(GL_INVALID_ENUM);
    }
}

// ---- GL: framebuffers -------------------------------------------------------------------------

static void GL_APIENTRY vk_glGenFramebuffers(GLsizei n, GLuint* f) {
    GLVK_LOCK;
    for (GLsizei i = 0; i < n; ++i) f[i] = g_shared.framebuffers.gen();
}

static void GL_APIENTRY vk_glDeleteFramebuffers(GLsizei n, const GLuint* f) {
    GLVK_LOCK;
    State& s = ctx().s;
    for (GLsizei i = 0; i < n; ++i) {
        auto fb = g_shared.framebuffers.get(f[i]);
        if (fb && s.draw_fb == fb) s.draw_fb = nullptr;
        if (fb && s.read_fb == fb) s.read_fb = nullptr;
        g_shared.framebuffers.map.erase(f[i]);
    }
}

static void GL_APIENTRY vk_glBindFramebuffer(GLenum target, GLuint name) {
    GLVK_LOCK;
    State& s = ctx().s;
    std::shared_ptr<Framebuffer> fb;
    if (name) {
        auto& slot = g_shared.framebuffers.map[name];
        if (!slot) {
            slot = std::make_shared<Framebuffer>();
            slot->name = name;
        }
        fb = slot;
    }
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) s.draw_fb = fb;
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) s.read_fb = fb;
}

static GLboolean GL_APIENTRY vk_glIsFramebuffer(GLuint name) {
    GLVK_LOCK;
    return g_shared.framebuffers.get(name) ? GL_TRUE : GL_FALSE;
}

static Framebuffer* fb_target(GLenum target) {
    State& s = ctx().s;
    return (target == GL_READ_FRAMEBUFFER ? s.read_fb : s.draw_fb).get();
}

static void attach(GLenum target, GLenum point, const Attachment& a) {
    Framebuffer* fb = fb_target(target);
    if (!fb) return set_error(GL_INVALID_OPERATION);
    switch (point) {
    case GL_COLOR_ATTACHMENT0: fb->color = a; break;
    case GL_DEPTH_ATTACHMENT: fb->depth = a; break;
    case GL_STENCIL_ATTACHMENT: fb->stencil = a; break;
    case GL_DEPTH_STENCIL_ATTACHMENT: fb->depth = fb->stencil = a; break;
    default: return set_error(GL_INVALID_ENUM);
    }
    fb->version = next_fb_version();
}

static void fb_texture(GLenum target, GLenum point, GLenum textarget, GLuint tex, GLint level, GLsizei samples) {
    Attachment a;
    if (tex) {
        auto t = g_shared.textures.get(tex);
        if (!t) return set_error(GL_INVALID_OPERATION);
        a.type = GL_TEXTURE;
        a.tex = t;
        a.level = level;
        a.face = face_of(textarget);
        a.samples = samples > 1 ? (samples >= 8 ? 8 : samples >= 4 ? 4 : 2) : 0;
    }
    attach(target, point, a);
}

static void GL_APIENTRY vk_glFramebufferTexture2D(GLenum target, GLenum point, GLenum textarget, GLuint tex, GLint level) {
    GLVK_LOCK;
    fb_texture(target, point, textarget, tex, level, 0);
}

static void GL_APIENTRY vk_glFramebufferTexture2DMultisampleEXT(GLenum target, GLenum point, GLenum textarget, GLuint tex,
                                                                GLint level, GLsizei samples) {
    GLVK_LOCK;
    fb_texture(target, point, textarget, tex, level, samples);
}

static void GL_APIENTRY vk_glFramebufferRenderbuffer(GLenum target, GLenum point, GLenum, GLuint rb) {
    GLVK_LOCK;
    Attachment a;
    if (rb) {
        auto r = g_shared.renderbuffers.get(rb);
        if (!r) return set_error(GL_INVALID_OPERATION);
        a.type = GL_RENDERBUFFER;
        a.rb = r;
    }
    attach(target, point, a);
}

static GLenum fb_status(Framebuffer* fb) {
    if (!fb) return GL_FRAMEBUFFER_COMPLETE;
    if (!fb->color.any() && !fb->depth.any() && !fb->stencil.any()) return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
    int w = -1, h = -1;
    for (Attachment* a : {&fb->color, &fb->depth, &fb->stencil}) {
        if (!a->any()) continue;
        int aw, ah;
        if (a->tex) {
            if (!a->tex->image || !(a->tex->defined & (1u << a->level))) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
            aw = std::max(1, a->tex->w >> a->level);
            ah = std::max(1, a->tex->h >> a->level);
            const bool ds = a != &fb->color;
            const VkImageUsageFlags need = ds ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (!(texture_usage(a->tex->image->format, ds) & need)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        } else {
            if (!a->rb->image) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
            aw = a->rb->w;
            ah = a->rb->h;
        }
        if (w < 0) {
            w = aw;
            h = ah;
        } else if (w != aw || h != ah) {
            return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS;
        }
    }
    return GL_FRAMEBUFFER_COMPLETE;
}

static GLenum GL_APIENTRY vk_glCheckFramebufferStatus(GLenum target) {
    GLVK_LOCK;
    return fb_status(fb_target(target));
}

static void GL_APIENTRY vk_glGetFramebufferAttachmentParameteriv(GLenum target, GLenum point, GLenum pname, GLint* v) {
    GLVK_LOCK;
    Framebuffer* fb = fb_target(target);
    if (!fb) {  // the default framebuffer
        *v = pname == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE ? GL_FRAMEBUFFER_DEFAULT : 0;
        return;
    }
    Attachment* a = point == GL_COLOR_ATTACHMENT0 ? &fb->color : point == GL_DEPTH_ATTACHMENT ? &fb->depth : &fb->stencil;
    switch (pname) {
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE: *v = a->any() ? GLint(a->type) : GL_NONE; break;
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME: *v = a->tex ? GLint(a->tex->name) : a->rb ? GLint(a->rb->name) : 0; break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL: *v = a->level; break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE: *v = a->tex && a->tex->target == GL_TEXTURE_CUBE_MAP ? GLint(GL_TEXTURE_CUBE_MAP_POSITIVE_X + a->face) : 0; break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_SAMPLES_EXT: *v = a->samples; break;
    default: *v = 0;
    }
}

}  // extern "C"

// The images a framebuffer draws to; for MSRTT textures the multisampled image, made on use, and
// the texture as the resolve target.
void fb_attachments(const std::shared_ptr<Framebuffer>& fb, Image*& color, VkImageView& color_view, Image*& resolve,
                    VkImageView& resolve_view, Image*& depth, VkImageView& depth_view, int& w, int& h) {
    color = resolve = depth = nullptr;
    color_view = resolve_view = depth_view = VK_NULL_HANDLE;
    if (!fb) {
        color = g_default.color.get();
        color_view = color->attachment(0, 0);
        depth = g_default.depth.get();
        depth_view = depth ? depth->attachment(0, 0) : VK_NULL_HANDLE;
        w = g_default.w;
        h = g_default.h;
        return;
    }
    w = h = 0;
    Attachment& c = fb->color;
    int samples = 0;
    if (c.tex && c.tex->image) {
        Image& ti = *c.tex->image;
        w = std::max(1, c.tex->w >> c.level);
        h = std::max(1, c.tex->h >> c.level);
        if (c.samples > 1) {
            if (!c.ms || c.ms->w != w || c.ms->h != h || c.ms->format != ti.format || int(c.ms->samples) != c.samples)
                c.ms = image_new(ti.format, w, h, 1, false, VkSampleCountFlagBits(c.samples),
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT * 0 |
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
            if (c.ms) {
                color = c.ms.get();
                color_view = color->attachment(0, 0);
                resolve = &ti;
                resolve_view = ti.attachment(c.level, c.face);
                samples = c.samples;
            }
        }
        if (!color) {
            color = &ti;
            color_view = ti.attachment(c.level, c.face);
        }
    } else if (c.rb && c.rb->image) {
        color = c.rb->image.get();
        color_view = color->attachment(0, 0);
        w = c.rb->w;
        h = c.rb->h;
        samples = c.rb->samples;
    }
    Attachment& d = fb->depth.any() ? fb->depth : fb->stencil;
    if (d.rb && d.rb->image) {
        depth = d.rb->image.get();
        if (!w) {
            w = d.rb->w;
            h = d.rb->h;
        }
    } else if (d.tex && d.tex->image) {
        depth = d.tex->image.get();
        if (!w) {
            w = std::max(1, d.tex->w >> d.level);
            h = std::max(1, d.tex->h >> d.level);
        }
    }
    // a single-sampled depth buffer beside a multisampled colour buffer (MSRTT): its own
    // multisampled image, kept with the attachment
    if (depth && samples > 1 && int(depth->samples) != samples) {
        if (!d.ms || d.ms->w != depth->w || d.ms->h != depth->h || int(d.ms->samples) != samples)
            d.ms = image_new(depth->format, depth->w, depth->h, 1, false, VkSampleCountFlagBits(samples),
                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        depth = d.ms.get();
    }
    const bool own = depth && depth != d.ms.get() && d.tex;  // the texture's level and face (the MS image has one)
    if (depth) depth_view = depth->attachment(own ? d.level : 0, own ? d.face : 0);
}

// ---- shaders and programs ---------------------------------------------------------------------

Program::~Program() { program_release(*this); }

void program_release(Program& p) {
    VkShaderModule vs = p.vs, fs = p.fs;
    std::vector<VkPipeline> pipes;
    for (auto& [k, pl] : p.pipelines) pipes.push_back(pl);
    p.pipelines.clear();
    p.vs = p.fs = VK_NULL_HANDLE;
    if (!vs && !fs && pipes.empty()) return;
    vkr::defer([vs, fs, pipes] {
        for (VkPipeline pl : pipes) vk.vkDestroyPipeline(vkr::g.dev, pl, nullptr);
        if (vs) vk.vkDestroyShaderModule(vkr::g.dev, vs, nullptr);
        if (fs) vk.vkDestroyShaderModule(vkr::g.dev, fs, nullptr);
    });
}

namespace {

std::shared_ptr<Shader> shader_get(GLuint n) {
    auto it = g_shared.shaders.find(n);
    return it == g_shared.shaders.end() ? nullptr : it->second;
}
std::shared_ptr<Program> program_get(GLuint n) {
    auto it = g_shared.programs.find(n);
    return it == g_shared.programs.end() ? nullptr : it->second;
}

void copy_log(const std::string& log, GLsizei max, GLsizei* len, GLchar* out) {
    GLsizei n = 0;
    if (max > 0 && out) {
        n = GLsizei(std::min<std::size_t>(log.size(), std::size_t(max - 1)));
        std::memcpy(out, log.data(), std::size_t(n));
        out[n] = 0;
    }
    if (len) *len = n;
}

int attrib_slots(unsigned type) {
    switch (type) {
    case GL_FLOAT_MAT2: return 2;
    case GL_FLOAT_MAT3: return 3;
    case GL_FLOAT_MAT4: return 4;
    default: return 1;
    }
}

bool is_sampler_type(unsigned t) { return t == GL_SAMPLER_2D || t == GL_SAMPLER_CUBE || t == GL_SAMPLER_2D_SHADOW; }

int components(unsigned t) {
    switch (t) {
    case GL_FLOAT: case GL_INT: case GL_BOOL: return 1;
    case GL_FLOAT_VEC2: case GL_INT_VEC2: case GL_BOOL_VEC2: return 2;
    case GL_FLOAT_VEC3: case GL_INT_VEC3: case GL_BOOL_VEC3: return 3;
    case GL_FLOAT_VEC4: case GL_INT_VEC4: case GL_BOOL_VEC4: return 4;
    case GL_FLOAT_MAT2: return 4;
    case GL_FLOAT_MAT3: return 9;
    case GL_FLOAT_MAT4: return 16;
    default: return 1;
    }
}

}  // namespace

extern "C" {

static GLuint GL_APIENTRY vk_glCreateShader(GLenum type) {
    GLVK_LOCK;
    if (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER) {
        set_error(GL_INVALID_ENUM);
        return 0;
    }
    GLuint n = g_shared.next_shader_program++;
    auto s = std::make_shared<Shader>();
    s->name = n;
    s->type = type;
    g_shared.shaders[n] = s;
    return n;
}

static void GL_APIENTRY vk_glDeleteShader(GLuint n) {
    GLVK_LOCK;
    g_shared.shaders.erase(n);  // programs keep the ones attached to them
}

static GLboolean GL_APIENTRY vk_glIsShader(GLuint n) {
    GLVK_LOCK;
    return shader_get(n) ? GL_TRUE : GL_FALSE;
}

static void GL_APIENTRY vk_glShaderSource(GLuint n, GLsizei count, const GLchar* const* str, const GLint* len) {
    GLVK_LOCK;
    auto s = shader_get(n);
    if (!s) return set_error(GL_INVALID_VALUE);
    s->source.clear();
    for (GLsizei i = 0; i < count; ++i) {
        if (!str[i]) continue;
        if (len && len[i] >= 0) s->source.append(str[i], std::size_t(len[i]));
        else s->source.append(str[i]);
    }
}

static void GL_APIENTRY vk_glCompileShader(GLuint n) {
    GLVK_LOCK;
    auto s = shader_get(n);
    if (!s) return set_error(GL_INVALID_VALUE);
    s->compiled = glsl_vk::compile_check(s->type == GL_VERTEX_SHADER, s->source, s->log);
    if (!s->compiled) LOGW("vk: a %s shader didn't compile: %s", s->type == GL_VERTEX_SHADER ? "vertex" : "fragment", s->log.c_str());
}

static void GL_APIENTRY vk_glGetShaderiv(GLuint n, GLenum pname, GLint* v) {
    GLVK_LOCK;
    auto s = shader_get(n);
    if (!s) return set_error(GL_INVALID_VALUE);
    switch (pname) {
    case GL_SHADER_TYPE: *v = GLint(s->type); break;
    case GL_DELETE_STATUS: *v = GL_FALSE; break;
    case GL_COMPILE_STATUS: *v = s->compiled; break;
    case GL_INFO_LOG_LENGTH: *v = s->log.empty() ? 0 : GLint(s->log.size() + 1); break;
    case GL_SHADER_SOURCE_LENGTH: *v = s->source.empty() ? 0 : GLint(s->source.size() + 1); break;
    default: set_error(GL_INVALID_ENUM);
    }
}

static void GL_APIENTRY vk_glGetShaderInfoLog(GLuint n, GLsizei max, GLsizei* len, GLchar* out) {
    GLVK_LOCK;
    auto s = shader_get(n);
    if (!s) return set_error(GL_INVALID_VALUE);
    copy_log(s->log, max, len, out);
}

static void GL_APIENTRY vk_glGetShaderSource(GLuint n, GLsizei max, GLsizei* len, GLchar* out) {
    GLVK_LOCK;
    auto s = shader_get(n);
    if (!s) return set_error(GL_INVALID_VALUE);
    copy_log(s->source, max, len, out);
}

static void GL_APIENTRY vk_glGetShaderPrecisionFormat(GLenum, GLenum prec, GLint* range, GLint* precision) {
    if (prec == GL_LOW_INT || prec == GL_MEDIUM_INT || prec == GL_HIGH_INT) {
        range[0] = 31;
        range[1] = 30;
        *precision = 0;
    } else {
        range[0] = 127;
        range[1] = 127;
        *precision = 23;
    }
}

static void GL_APIENTRY vk_glReleaseShaderCompiler() {}
static void GL_APIENTRY vk_glShaderBinary(GLsizei, const GLuint*, GLenum, const void*, GLsizei) { GLVK_LOCK; set_error(GL_INVALID_ENUM); }

static GLuint GL_APIENTRY vk_glCreateProgram() {
    GLVK_LOCK;
    GLuint n = g_shared.next_shader_program++;
    auto p = std::make_shared<Program>();
    p->name = n;
    g_shared.programs[n] = p;
    return n;
}

static void GL_APIENTRY vk_glDeleteProgram(GLuint n) {
    GLVK_LOCK;
    g_shared.programs.erase(n);  // the current one lives on in the context
}

static GLboolean GL_APIENTRY vk_glIsProgram(GLuint n) {
    GLVK_LOCK;
    return program_get(n) ? GL_TRUE : GL_FALSE;
}

static void GL_APIENTRY vk_glAttachShader(GLuint prog, GLuint sh) {
    GLVK_LOCK;
    auto p = program_get(prog);
    auto s = shader_get(sh);
    if (!p || !s) return set_error(GL_INVALID_VALUE);
    for (auto& x : p->shaders)
        if (x == s) return set_error(GL_INVALID_OPERATION);
    p->shaders.push_back(s);
}

static void GL_APIENTRY vk_glDetachShader(GLuint prog, GLuint sh) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p) return set_error(GL_INVALID_VALUE);
    p->shaders.erase(std::remove_if(p->shaders.begin(), p->shaders.end(), [&](auto& s) { return s->name == sh; }),
                     p->shaders.end());
}

static void GL_APIENTRY vk_glGetAttachedShaders(GLuint prog, GLsizei max, GLsizei* count, GLuint* out) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p) return set_error(GL_INVALID_VALUE);
    GLsizei n = 0;
    for (auto& s : p->shaders)
        if (n < max) out[n++] = s->name;
    if (count) *count = n;
}

static void GL_APIENTRY vk_glBindAttribLocation(GLuint prog, GLuint index, const GLchar* name) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p) return set_error(GL_INVALID_VALUE);
    if (index >= GLuint(kMaxAttribs)) return set_error(GL_INVALID_VALUE);
    p->bound_attribs[name] = int(index);
}

static void GL_APIENTRY vk_glLinkProgram(GLuint prog) {
    GLVK_LOCK;
    auto pp = program_get(prog);
    if (!pp) return set_error(GL_INVALID_VALUE);
    Program& p = *pp;
    std::string vs, fs;
    for (auto& s : p.shaders) (s->type == GL_VERTEX_SHADER ? vs : fs) = s->source;
    glsl_vk::Program out;
    p.linked = false;
    if (vs.empty() || fs.empty()) {
        p.log = "a program needs a vertex and a fragment shader";
        return;
    }
    if (!glsl_vk::link(vs, fs, p.bound_attribs, out)) {
        p.log = out.log;
        LOGW("vk: program %u didn't link: %s", prog, p.log.c_str());
        return;
    }
    program_release(p);
    auto module = [](const std::vector<std::uint32_t>& code) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = code.size() * 4;
        ci.pCode = code.data();
        VkShaderModule m = VK_NULL_HANDLE;
        vk.vkCreateShaderModule(vkr::g.dev, &ci, nullptr, &m);
        return m;
    };
    p.vs = module(out.vs);
    p.fs = module(out.fs);
    p.p = std::move(out);
    p.log = p.p.log;
    p.blob.assign(p.p.block_size, 0);
    p.blob_dirty = true;
    p.blob_serial = 0;
    p.locations.clear();
    p.location_of.clear();
    for (std::size_t i = 0; i < p.p.uniforms.size(); ++i) {
        const auto& u = p.p.uniforms[i];
        for (int e = 0; e < u.array; ++e) {
            const std::size_t loc = std::size_t(u.location + e);
            if (p.locations.size() <= loc) p.locations.resize(loc + 1, {-1, 0});
            p.locations[loc] = {int(i), e};
        }
        p.location_of[u.name] = u.location;
        if (u.array > 1 || true) p.location_of[u.name + "[0]"] = u.location;
    }
    p.sampler_unit.assign(p.locations.size(), 0);
    p.attrib_mask = 0;
    for (const auto& a : p.p.attributes)
        for (int k = 0; k < attrib_slots(a.gl_type); ++k)
            if (a.location + k < kMaxAttribs) p.attrib_mask |= 1u << (a.location + k);
    p.linked = true;
    p.runnable = true;
}

static void GL_APIENTRY vk_glValidateProgram(GLuint prog) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p) return set_error(GL_INVALID_VALUE);
    p->validated = p->linked;
}

static void GL_APIENTRY vk_glGetProgramiv(GLuint prog, GLenum pname, GLint* v) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p) return set_error(GL_INVALID_VALUE);
    switch (pname) {
    case GL_DELETE_STATUS: *v = GL_FALSE; break;
    case GL_LINK_STATUS: *v = p->linked; break;
    case GL_VALIDATE_STATUS: *v = p->validated; break;
    case GL_INFO_LOG_LENGTH: *v = p->log.empty() ? 0 : GLint(p->log.size() + 1); break;
    case GL_ATTACHED_SHADERS: *v = GLint(p->shaders.size()); break;
    case GL_ACTIVE_ATTRIBUTES: *v = GLint(p->p.attributes.size()); break;
    case GL_ACTIVE_UNIFORMS: *v = GLint(p->p.uniforms.size()); break;
    case GL_ACTIVE_ATTRIBUTE_MAX_LENGTH: {
        std::size_t m = 0;
        for (auto& a : p->p.attributes) m = std::max(m, a.name.size() + 1);
        *v = GLint(m);
        break;
    }
    case GL_ACTIVE_UNIFORM_MAX_LENGTH: {
        std::size_t m = 0;
        for (auto& u : p->p.uniforms) m = std::max(m, u.name.size() + 4);
        *v = GLint(m);
        break;
    }
    case GL_ACTIVE_UNIFORM_BLOCKS: *v = 0; break;
    case GL_PROGRAM_BINARY_LENGTH: *v = 0; break;
    default: set_error(GL_INVALID_ENUM);
    }
}

static void GL_APIENTRY vk_glGetProgramInfoLog(GLuint prog, GLsizei max, GLsizei* len, GLchar* out) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p) return set_error(GL_INVALID_VALUE);
    copy_log(p->log, max, len, out);
}

static void GL_APIENTRY vk_glUseProgram(GLuint prog) {
    GLVK_LOCK;
    State& s = ctx().s;
    if (!prog) {
        s.program = nullptr;
        return;
    }
    auto p = program_get(prog);
    if (!p) return set_error(GL_INVALID_VALUE);
    if (!p->linked) return set_error(GL_INVALID_OPERATION);
    s.program = p;
}

static void GL_APIENTRY vk_glGetActiveAttrib(GLuint prog, GLuint i, GLsizei max, GLsizei* len, GLint* size, GLenum* type,
                                             GLchar* name) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p || i >= p->p.attributes.size()) return set_error(GL_INVALID_VALUE);
    const auto& a = p->p.attributes[i];
    copy_log(a.name, max, len, name);
    if (size) *size = 1;
    if (type) *type = a.gl_type;
}

static GLint GL_APIENTRY vk_glGetAttribLocation(GLuint prog, const GLchar* name) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p || !p->linked) return -1;
    for (const auto& a : p->p.attributes)
        if (a.name == name) return a.location;
    return -1;
}

static void GL_APIENTRY vk_glGetActiveUniform(GLuint prog, GLuint i, GLsizei max, GLsizei* len, GLint* size, GLenum* type,
                                              GLchar* name) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p || i >= p->p.uniforms.size()) return set_error(GL_INVALID_VALUE);
    const auto& u = p->p.uniforms[i];
    copy_log(u.array > 1 ? u.name + "[0]" : u.name, max, len, name);
    if (size) *size = u.array;
    if (type) *type = u.gl_type;
}

static GLint GL_APIENTRY vk_glGetUniformLocation(GLuint prog, const GLchar* name) {
    GLVK_LOCK;
    auto p = program_get(prog);
    if (!p || !p->linked) {
        set_error(GL_INVALID_OPERATION);
        return -1;
    }
    auto it = p->location_of.find(name);
    if (it != p->location_of.end()) return it->second;
    // name[i]
    std::string n = name;
    if (!n.empty() && n.back() == ']') {
        auto lb = n.rfind('[');
        if (lb != std::string::npos) {
            int idx = std::atoi(n.c_str() + lb + 1);
            auto base = p->location_of.find(n.substr(0, lb));
            if (base != p->location_of.end() && idx >= 0) {
                const auto& loc = p->locations[std::size_t(base->second)];
                if (loc.first >= 0 && idx < p->p.uniforms[std::size_t(loc.first)].array) return base->second + idx;
            }
        }
    }
    return -1;
}

}  // extern "C"

// ---- uniforms ---------------------------------------------------------------------------------

namespace {

// Writes `count` elements from location `loc` of the current program: `comps` values each,
// floats or ints. Matrices: `cols` columns of `rows` floats.
void set_uniform(GLint loc, GLsizei count, int comps, const float* f, const GLint* iv, int cols = 0, int rows = 0) {
    if (count < 0) return set_error(GL_INVALID_VALUE);
    if (loc < 0) return;
    State& s = ctx().s;
    Program* p = s.program.get();
    if (!p) return set_error(GL_INVALID_OPERATION);
    if (std::size_t(loc) >= p->locations.size() || p->locations[std::size_t(loc)].first < 0)
        return set_error(GL_INVALID_OPERATION);
    const auto [ui, e0] = p->locations[std::size_t(loc)];
    const glsl_vk::Uniform& u = p->p.uniforms[std::size_t(ui)];
    if (count > 1 && u.array == 1) return set_error(GL_INVALID_OPERATION);
    // the call must fit the uniform's type; GL writes nothing otherwise (INVALID_OPERATION)
    const bool is_bool = u.gl_type >= GL_BOOL && u.gl_type <= GL_BOOL_VEC4;
    bool fits;
    if (u.sampler) fits = iv && comps == 1 && !cols;
    else if (cols) fits = !u.is_int && u.columns == cols && u.rows == rows;
    else fits = u.columns == 1 && u.rows == comps && (iv ? u.is_int : (!u.is_int || is_bool));
    if (!fits) {
        static int warned = 0;
        if (warned++ < 8)
            LOGW("vk: glUniform (%d values%s) for %s (%s) not carried out: the type differs", cols ? cols * rows : comps,
                 iv ? ", int" : "", u.name.c_str(), glsl_vk::type_name(u.gl_type));
        return set_error(GL_INVALID_OPERATION);
    }
    const int n = std::min<int>(count, u.array - e0);
    if (u.sampler) {  // one unit per element
        for (int e = 0; e < n; ++e) p->sampler_unit[std::size_t(loc + e)] = iv[e];
        return;
    }
    for (int e = 0; e < n; ++e) {
        std::uint8_t* dst = p->blob.data() + u.offset + std::size_t(e0 + e) * u.stride;
        if (cols) {
            for (int c = 0; c < cols; ++c)
                std::memcpy(dst + c * 16, f + std::size_t(e) * cols * rows + c * rows, std::size_t(rows) * 4);
        } else if (u.is_int) {
            for (int k = 0; k < comps; ++k) {
                std::int32_t v = iv ? iv[e * comps + k] : std::int32_t(f[e * comps + k] != 0.0f ? 1 : 0);
                if (!iv && (u.gl_type == GL_INT || u.gl_type == GL_INT_VEC2 || u.gl_type == GL_INT_VEC3 || u.gl_type == GL_INT_VEC4))
                    v = std::int32_t(f[e * comps + k]);
                std::memcpy(dst + k * 4, &v, 4);
            }
        } else {
            for (int k = 0; k < comps; ++k) {
                float v = f ? f[e * comps + k] : float(iv[e * comps + k]);
                std::memcpy(dst + k * 4, &v, 4);
            }
        }
    }
    p->blob_dirty = true;
}

}  // namespace

extern "C" {

#define GLVK_U_F(n, c)                                                                                    \
    static void GL_APIENTRY vk_glUniform##n##fv(GLint l, GLsizei cnt, const GLfloat* v) {                 \
        GLVK_LOCK;                                                                                         \
        set_uniform(l, cnt, c, v, nullptr);                                                                \
    }                                                                                                      \
    static void GL_APIENTRY vk_glUniform##n##iv(GLint l, GLsizei cnt, const GLint* v) {                   \
        GLVK_LOCK;                                                                                         \
        set_uniform(l, cnt, c, nullptr, v);                                                                \
    }
GLVK_U_F(1, 1)
GLVK_U_F(2, 2)
GLVK_U_F(3, 3)
GLVK_U_F(4, 4)
#undef GLVK_U_F

static void GL_APIENTRY vk_glUniform1f(GLint l, GLfloat a) { GLVK_LOCK; float v[] = {a}; set_uniform(l, 1, 1, v, nullptr); }
static void GL_APIENTRY vk_glUniform2f(GLint l, GLfloat a, GLfloat b) { GLVK_LOCK; float v[] = {a, b}; set_uniform(l, 1, 2, v, nullptr); }
static void GL_APIENTRY vk_glUniform3f(GLint l, GLfloat a, GLfloat b, GLfloat c) { GLVK_LOCK; float v[] = {a, b, c}; set_uniform(l, 1, 3, v, nullptr); }
static void GL_APIENTRY vk_glUniform4f(GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { GLVK_LOCK; float v[] = {a, b, c, d}; set_uniform(l, 1, 4, v, nullptr); }
static void GL_APIENTRY vk_glUniform1i(GLint l, GLint a) { GLVK_LOCK; GLint v[] = {a}; set_uniform(l, 1, 1, nullptr, v); }
static void GL_APIENTRY vk_glUniform2i(GLint l, GLint a, GLint b) { GLVK_LOCK; GLint v[] = {a, b}; set_uniform(l, 1, 2, nullptr, v); }
static void GL_APIENTRY vk_glUniform3i(GLint l, GLint a, GLint b, GLint c) { GLVK_LOCK; GLint v[] = {a, b, c}; set_uniform(l, 1, 3, nullptr, v); }
static void GL_APIENTRY vk_glUniform4i(GLint l, GLint a, GLint b, GLint c, GLint d) { GLVK_LOCK; GLint v[] = {a, b, c, d}; set_uniform(l, 1, 4, nullptr, v); }
static void GL_APIENTRY vk_glUniformMatrix2fv(GLint l, GLsizei n, GLboolean, const GLfloat* v) { GLVK_LOCK; set_uniform(l, n, 4, v, nullptr, 2, 2); }
static void GL_APIENTRY vk_glUniformMatrix3fv(GLint l, GLsizei n, GLboolean, const GLfloat* v) { GLVK_LOCK; set_uniform(l, n, 9, v, nullptr, 3, 3); }
static void GL_APIENTRY vk_glUniformMatrix4fv(GLint l, GLsizei n, GLboolean, const GLfloat* v) { GLVK_LOCK; set_uniform(l, n, 16, v, nullptr, 4, 4); }

static void get_uniform(GLuint prog, GLint loc, float* f, GLint* iv) {
    auto p = program_get(prog);
    if (!p || loc < 0 || std::size_t(loc) >= p->locations.size() || p->locations[std::size_t(loc)].first < 0)
        return set_error(GL_INVALID_OPERATION);
    const auto [ui, e] = p->locations[std::size_t(loc)];
    const auto& u = p->p.uniforms[std::size_t(ui)];
    if (u.sampler) {
        if (f) *f = float(p->sampler_unit[std::size_t(loc)]);
        if (iv) *iv = p->sampler_unit[std::size_t(loc)];
        return;
    }
    const std::uint8_t* src = p->blob.data() + u.offset + std::size_t(e) * u.stride;
    const int n = components(u.gl_type);
    const int cols = u.columns > 1 ? u.columns : 1, rows = u.columns > 1 ? u.rows : n;
    int k = 0;
    for (int c = 0; c < cols; ++c)
        for (int r = 0; r < rows; ++r, ++k) {
            const std::uint8_t* q = src + c * 16 + r * 4;
            if (u.is_int) {
                std::int32_t v;
                std::memcpy(&v, q, 4);
                if (f) f[k] = float(v);
                if (iv) iv[k] = v;
            } else {
                float v;
                std::memcpy(&v, q, 4);
                if (f) f[k] = v;
                if (iv) iv[k] = GLint(v);
            }
        }
}

static void GL_APIENTRY vk_glGetUniformfv(GLuint prog, GLint loc, GLfloat* v) { GLVK_LOCK; get_uniform(prog, loc, v, nullptr); }
static void GL_APIENTRY vk_glGetUniformiv(GLuint prog, GLint loc, GLint* v) { GLVK_LOCK; get_uniform(prog, loc, nullptr, v); }

}  // extern "C"

// ---- copies from the read framebuffer ---------------------------------------------------------

namespace {

void copy_to_texture(Texture& t, int level, int face, int dx, int dy, int x, int y, int w, int h) {
    int fw, fh;
    Image* src = read_color(fw, fh);
    if (!src) return set_error(GL_INVALID_OPERATION);
    // the part of the rectangle inside the framebuffer (outside: undefined in GL)
    const int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(fw, x + w), y1 = std::min(fh, y + h);
    // the read framebuffer's level and cube face (a texture attachment's)
    int src_level = 0, src_face = 0;
    if (const auto& rfb = ctx().s.read_fb; rfb && rfb->color.tex) {
        src_level = rfb->color.level;
        src_face = rfb->color.face;
    }
    Image& dst = *t.image;
    const bool same = &dst == src;  // another level or face of the image read: both in GENERAL
    if (x1 > x0 && y1 > y0 && !(same && src_level == level && src_face == face)) {
        const VkImageLayout sl = same ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const VkImageLayout dl = same ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_layout(dst, dl);
        VkImageBlit b{};
        b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, std::uint32_t(src_level), std::uint32_t(src_face), 1};
        b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, std::uint32_t(level), std::uint32_t(face), 1};
        b.srcOffsets[0] = {x0, y0, 0};
        b.srcOffsets[1] = {x1, y1, 1};
        b.dstOffsets[0] = {dx + (x0 - x), dy + (y0 - y), 0};
        b.dstOffsets[1] = {dx + (x1 - x), dy + (y1 - y), 1};
        vk.vkCmdBlitImage(vkr::cmd(), src->img.img, sl, dst.img.img, dl, 1, &b, VK_FILTER_NEAREST);
        to_layout(dst, dst.rest);
    }
    to_layout(*src, src->rest);
}

}  // namespace

extern "C" {

static void GL_APIENTRY vk_glCopyTexImage2D(GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w,
                                            GLsizei h, GLint) {
    GLVK_LOCK;
    PixelFormat pf;
    GLenum fmt = internal == GL_RGBA8 ? GL_RGBA : internal == GL_RGB8 ? GL_RGB : internal;
    if (!pixel_format(internal, fmt, GL_UNSIGNED_BYTE, pf) || pf.depth) return set_error(GL_INVALID_ENUM);
    const bool rgb = pf.convert == 1;
    if (rgb) pf.convert = 0;  // RGB: alpha 1 from the swizzle below
    if (fmt == GL_ALPHA || fmt == GL_LUMINANCE_ALPHA) {
        // a blit can't move alpha into the red channel: the colour image whole, read through a swizzle
        const VkComponentSwizzle l = fmt == GL_ALPHA ? VK_COMPONENT_SWIZZLE_ZERO : VK_COMPONENT_SWIZZLE_R;
        pf.vk = VK_FORMAT_R8G8B8A8_UNORM;
        pf.src_bytes = pf.dst_bytes = 4;
        pf.swizzle = {l, l, l, VK_COMPONENT_SWIZZLE_A};
    }
    tex_image(target, level, internal, w, h, pf, nullptr, 0);
    auto t = texture_for(target);
    if (!t || !t->image) return;
    if (rgb) {
        t->swizzle = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                      VK_COMPONENT_SWIZZLE_ONE};
        t->view_levels = -1;
    }
    copy_to_texture(*t, level, face_of(target), 0, 0, x, y, w, h);
}

static void GL_APIENTRY vk_glCopyTexSubImage2D(GLenum target, GLint level, GLint dx, GLint dy, GLint x, GLint y, GLsizei w,
                                               GLsizei h) {
    GLVK_LOCK;
    if (level < 0 || level > 15) return set_error(GL_INVALID_VALUE);
    auto t = texture_for(target);
    if (!t || !t->image || !(t->defined & (1u << level))) return set_error(GL_INVALID_OPERATION);
    copy_to_texture(*t, level, face_of(target), dx, dy, x, y, w, h);
}

}  // extern "C"

// The entry points defined here, for get_proc
#define GLVK_OBJ_PROCS(X)                                                                                     \
    X(glGenTextures) X(glDeleteTextures) X(glBindTexture) X(glIsTexture) X(glTexImage2D) X(glTexSubImage2D)   \
    X(glCompressedTexImage2D) X(glCompressedTexSubImage2D) X(glTexStorage2D) X(glTexParameteri)              \
    X(glTexParameterf) X(glTexParameteriv) X(glTexParameterfv) X(glGetTexParameteriv) X(glGetTexParameterfv)  \
    X(glGetTexLevelParameteriv) X(glGenerateMipmap) X(glGenBuffers) X(glDeleteBuffers) X(glBindBuffer)        \
    X(glIsBuffer) X(glBufferData) X(glBufferSubData) X(glGetBufferParameteriv) X(glMapBufferRange)           \
    X(glFlushMappedBufferRange) X(glUnmapBuffer) X(glGenRenderbuffers) X(glDeleteRenderbuffers)              \
    X(glBindRenderbuffer) X(glIsRenderbuffer) X(glRenderbufferStorage) X(glRenderbufferStorageMultisample)   \
    X(glGetRenderbufferParameteriv) X(glGenFramebuffers) X(glDeleteFramebuffers) X(glBindFramebuffer)        \
    X(glIsFramebuffer) X(glFramebufferTexture2D) X(glFramebufferTexture2DMultisampleEXT)                    \
    X(glFramebufferRenderbuffer) X(glCheckFramebufferStatus) X(glGetFramebufferAttachmentParameteriv)        \
    X(glCreateShader) X(glDeleteShader) X(glIsShader) X(glShaderSource) X(glCompileShader) X(glGetShaderiv)  \
    X(glGetShaderInfoLog) X(glGetShaderSource) X(glGetShaderPrecisionFormat) X(glReleaseShaderCompiler)      \
    X(glShaderBinary) X(glCreateProgram) X(glDeleteProgram) X(glIsProgram) X(glAttachShader)                \
    X(glDetachShader) X(glGetAttachedShaders) X(glBindAttribLocation) X(glLinkProgram) X(glValidateProgram)  \
    X(glGetProgramiv) X(glGetProgramInfoLog) X(glUseProgram) X(glGetActiveAttrib) X(glGetAttribLocation)     \
    X(glGetActiveUniform) X(glGetUniformLocation) X(glUniform1f) X(glUniform2f) X(glUniform3f) X(glUniform4f) \
    X(glUniform1i) X(glUniform2i) X(glUniform3i) X(glUniform4i) X(glUniform1fv) X(glUniform2fv)              \
    X(glUniform3fv) X(glUniform4fv) X(glUniform1iv) X(glUniform2iv) X(glUniform3iv) X(glUniform4iv)          \
    X(glUniformMatrix2fv) X(glUniformMatrix3fv) X(glUniformMatrix4fv) X(glGetUniformfv) X(glGetUniformiv)

void* obj_proc(const char* name) {
#define GLVK_P(n) if (!std::strcmp(name, #n)) return reinterpret_cast<void*>(&vk_##n);
    GLVK_OBJ_PROCS(GLVK_P)
    GLVK_P(glCopyTexImage2D) GLVK_P(glCopyTexSubImage2D)
#undef GLVK_P
    if (!std::strcmp(name, "glRenderbufferStorageMultisampleEXT")) return reinterpret_cast<void*>(&vk_glRenderbufferStorageMultisample);
    if (!std::strcmp(name, "glMapBufferRangeEXT")) return reinterpret_cast<void*>(&vk_glMapBufferRange);
    if (!std::strcmp(name, "glFlushMappedBufferRangeEXT")) return reinterpret_cast<void*>(&vk_glFlushMappedBufferRange);
    if (!std::strcmp(name, "glMapBufferOES")) return reinterpret_cast<void*>(&vk_glMapBufferOES);
    if (!std::strcmp(name, "glUnmapBufferOES")) return reinterpret_cast<void*>(&vk_glUnmapBuffer);
    if (!std::strcmp(name, "glTexStorage2DEXT")) return reinterpret_cast<void*>(&vk_glTexStorage2D);
    return nullptr;
}

}  // namespace lcs::glvk
