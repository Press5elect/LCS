// PS5_GTALCS - texture upscaling by RTE through Zink's texture hooks (see rte_zink.h).
//
// Zink tells this file of every 2D colour texture written (an upload, a copy, a mipmap blit), of
// textures freed or drawn into (never upscaled), of each draw's sampled textures, and of each
// frame's end, outside any render pass, with the batch's command buffer. RTE's scheduler gets the
// same events (defined, released, touched, frameEnd) and its Vulkan backend records the images
// into that command buffer, on Zink's own device; a sampled texture with an image is sampled
// through the image's view instead (all its levels: the game's level 0 is the image's level
// `shift`, so the GPU's level of detail picks the right one). Handles RTE retires are destroyed
// once Zink's batch of that frame has finished on the GPU.
//
// Every hook but released comes from Zink's driver thread; released from whichever thread frees
// the texture. One lock keeps RTE's one-thread rule.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
// RTE's image making and schedule come from OGBox: "OGBox by Press5elect" (see NOTICE).
#include "gfx/rte_zink.h"

#include "core/log.h"

#include <ps5gl.h>
extern "C" {
#include <zink_public.h>  // (a C header without extern "C")
}

#include <vulkan/vulkan.h>

#include "rte/config.h"
#include "rte/scheduler.h"
#include "rte/vk.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace lcs::gfx::rte_zink {

namespace {

constexpr std::uint32_t kObjects = 1u << 16;  // ids (0 is none)

struct Tex {
    void* res = nullptr;
    std::uint32_t w = 0, h = 0, levels = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;          // the image's
    bool sampled = false;                           // view_format and swizzle are known
    VkFormat view_format = VK_FORMAT_UNDEFINED;     // as the game's draws sample it
    VkComponentMapping swizzle{};
    bool live = false;
};

struct Device {
    VkDevice device = VK_NULL_HANDLE;
    PFN_vkCreateImageView create_view = nullptr;
    PFN_vkDestroyImageView destroy_view = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkDestroyBuffer destroy_buffer = nullptr;
    PFN_vkFreeMemory free_memory = nullptr;
    PFN_vkDestroyDescriptorPool destroy_pool = nullptr;
};

struct State {
    std::mutex lock;
    rte::Config cfg;
    std::unique_ptr<rte::TextureScheduler> sched;
    std::unique_ptr<rte::vk::Backend> backend;
    Device dev;
    std::vector<Tex> tex = std::vector<Tex>(kObjects);
    std::vector<std::uint32_t> free_ids;
    std::uint32_t next_id = 1;
    std::vector<VkImageView> entry_view;            // by cache entry: the view to sample, or none
    std::vector<rte::vk::Retired> retired;          // to destroy after this frame's batch
    std::uint64_t key = 0;
    pipe_context* ctx = nullptr;                    // during frame
    std::uint64_t frames = 0;
    std::uint32_t logged_made = 0;
    std::uint64_t substituted = 0;                  // texture bindings given an image (the log line)
};

State* g = nullptr;

// The texture formats offered: unsigned normalized colour (what RTE's filters read as colour)
bool offered_format(std::uint32_t f) {
    switch (VkFormat(f)) {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
    case VK_FORMAT_R8G8B8_UNORM:
    case VK_FORMAT_B8G8R8_UNORM:
    case VK_FORMAT_R5G6B5_UNORM_PACK16:
    case VK_FORMAT_B5G6R5_UNORM_PACK16:
    case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
    case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
    case VK_FORMAT_A4R4G4B4_UNORM_PACK16:
    case VK_FORMAT_A4B4G4R4_UNORM_PACK16:
    case VK_FORMAT_R5G5B5A1_UNORM_PACK16:
    case VK_FORMAT_B5G5R5A1_UNORM_PACK16:
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R8G8_UNORM:
        return true;
    default:
        return false;
    }
}

// A view the images can stand in for: not sRGB (the images hold the texels as read, unconverted)
bool offered_view(std::uint32_t f) { return offered_format(f); }

void retire_now(const Device& d, const rte::vk::Retired& r) {
    if (r.view) d.destroy_view(d.device, r.view, nullptr);
    if (r.image) d.destroy_image(d.device, r.image, nullptr);
    if (r.buffer) d.destroy_buffer(d.device, r.buffer, nullptr);
    if (r.memory) d.free_memory(d.device, r.memory, nullptr);
    if (r.pool) d.destroy_pool(d.device, r.pool, nullptr);
}

struct Deferred {
    Device dev;
    std::vector<rte::vk::Retired> list;
};

// From Zink once the batch has finished on the GPU (any thread: touches no shared state)
void run_deferred(void* arg) {
    auto* d = static_cast<Deferred*>(arg);
    for (const auto& r : d->list) retire_now(d->dev, r);
    delete d;
}

// ---- Zink's hooks -------------------------------------------------------------------------------

std::uint32_t on_written(void*, const zink_texture_hook_desc* d) {
    std::lock_guard lk(g->lock);
    if (!offered_format(d->format)) return 0;
    std::uint32_t id = d->id;
    if (!id) {
        if (!g->free_ids.empty()) {
            id = g->free_ids.back();
            g->free_ids.pop_back();
        } else if (g->next_id < kObjects) {
            id = g->next_id++;
        } else {
            return 0;  // every id in use: this texture is left as it is
        }
    }
    Tex& t = g->tex[id];
    t.res = d->res;
    t.w = d->width;
    t.h = d->height;
    t.levels = d->levels;
    t.format = VkFormat(d->format);
    t.live = true;
    rte::TextureDesc desc;
    desc.w = d->width;
    desc.h = d->height;
    desc.levels = d->levels;
    desc.fmt = rte::Format::RGBA8;
    g->sched->defined(id, ++g->key, desc);  // a new key each time: new texels
    return id;
}

void on_released(void*, std::uint32_t id) {
    std::lock_guard lk(g->lock);
    if (id >= kObjects || !g->tex[id].live) return;
    g->sched->released(id);
    g->tex[id] = Tex{};
    g->free_ids.push_back(id);
}

std::uint64_t on_sample(void*, std::uint32_t id, const zink_texture_hook_view* v) {
    std::lock_guard lk(g->lock);
    if (id >= kObjects || !g->tex[id].live || !offered_view(v->format)) return 0;
    Tex& t = g->tex[id];
    t.sampled = true;
    t.view_format = VkFormat(v->format);
    t.swizzle = {VkComponentSwizzle(v->swizzle[0]), VkComponentSwizzle(v->swizzle[1]),
                 VkComponentSwizzle(v->swizzle[2]), VkComponentSwizzle(v->swizzle[3])};
    const int e = g->sched->touched(id, v->clamp);
    if (e < 0 || std::size_t(e) >= g->entry_view.size() || !g->entry_view[std::size_t(e)]) return 0;
    ++g->substituted;
    return std::uint64_t(reinterpret_cast<std::uintptr_t>(g->entry_view[std::size_t(e)]));
}

// ---- RTE's executor hooks (during on_frame, the lock held) --------------------------------------

bool source(void*, std::uint32_t id, rte::vk::Source* out) {
    if (id >= kObjects) return false;
    const Tex& t = g->tex[id];
    if (!t.live || !t.sampled) return false;
    struct zink_texture_hook_source s{};
    if (!zink_texture_hook_source(g->ctx, t.res, &s)) return false;
    VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ci.image = reinterpret_cast<VkImage>(std::uintptr_t(s.image));
    ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ci.format = t.view_format;
    ci.components = t.swizzle;
    ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, s.levels, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (g->dev.create_view(g->dev.device, &ci, nullptr, &view) != VK_SUCCESS) return false;
    rte::vk::Retired r;
    r.view = view;
    g->retired.push_back(r);  // used by this frame's commands only
    out->image = ci.image;
    out->view = view;
    out->format = VkFormat(s.format);
    out->w = s.width;
    out->h = s.height;
    out->levels = s.levels;
    out->layout = VkImageLayout(s.layout);
    return true;
}

void made(void*, std::uint32_t entry, const rte::vk::EntryImage& img) {
    if (entry < g->entry_view.size()) g->entry_view[entry] = img.view;
}

void evicted(void*, std::uint32_t entry) {
    if (entry < g->entry_view.size()) g->entry_view[entry] = VK_NULL_HANDLE;
}

void retire(void*, const rte::vk::Retired* r) { g->retired.push_back(*r); }

void log_line(void*, const char* line) { LOGI("%s", line); }  // (RTE's lines begin "rte:")

bool on_frame(void*, pipe_context* ctx, void* cmdbuf) {
    std::lock_guard lk(g->lock);
    auto cb = static_cast<VkCommandBuffer>(cmdbuf);
    g->ctx = ctx;
    rte::vk::BackendExecutor::Hooks h;
    h.source = &source;
    h.made = &made;
    h.evicted = &evicted;
    rte::vk::BackendExecutor ex(*g->backend, cb, h);
    g->sched->frameEnd(ex);
    g->backend->finishFrame(cb);
    if (!g->retired.empty()) {
        auto* d = new Deferred{g->dev, std::move(g->retired)};
        g->retired.clear();
        zink_texture_hook_defer(ctx, &run_deferred, d);
    }
    g->ctx = nullptr;
    // Every 600 frames that made images: what was made, for the boot log
    if (++g->frames % 600 == 0) {
        const rte::Stats& st = g->sched->stats();
        if (st.made != g->logged_made) {
            g->logged_made = st.made;
            LOGI("rte: %u images made (%.1f Mtexels), %u reused, %u evicted, %u failed, %.0f MiB held, %llu texture "
                 "bindings given an image, GPU %.2f ms in the last measured frame",
                 st.made, st.madePx / 1e6, st.reused, st.evicted, st.failed, g->backend->bytesHeld() / 1048576.0,
                 static_cast<unsigned long long>(g->substituted), g->backend->gpuMs());
        }
    }
    return true;
}

}  // namespace

bool start(int factor, const std::string& filter, unsigned budget_mib) {
    if (factor != 2 && factor != 4 && factor != 6) return false;
    pipe_screen* screen = ps5gl_screen();
    if (!screen || g) return false;
    auto st = std::make_unique<State>();
    st->cfg.factor = unsigned(factor);
    if (!filter.empty() && !rte::config_set(st->cfg, "algo", filter.c_str()))
        LOGW("rte: no filter \"%s\": %s", filter.c_str(), "the default (edge-lanczos2)");
    // The networks (FSRCNN, Real-ESRGAN) spread over frames, as OGBox (its default) and Crux2 run
    // them on the console: each texture gets the edge filter's image at once, the network's later
    // in its place within spreadMs (2 ms) of GPU time a frame, and a first image too large for a
    // frame is made in row bands. Unspread, a console log (test-a797850, 4x Real-ESRGAN) measured
    // 85 to 230 ms of RTE's GPU time in a frame.
    if (st->cfg.algo == rte::Algo::Fsrcnn || st->cfg.algo == rte::Algo::Esr) st->cfg.spread = true;
    // A console log at 6x (72924522: 4,389 images made and 4,312 evicted by 551 s at 1024 MiB, none
    // reused) shows 6x's images do not fit RTE's default budget: the setting can give it more.
    if (budget_mib) st->cfg.budget = std::uint64_t(budget_mib) << 20;
    if (!rte::config_valid(st->cfg)) {
        LOGE("rte: the configuration is not valid: off");
        return false;
    }

    struct zink_texture_hook_device d{};
    zink_texture_hook_device(screen, &d);
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(d.get_instance_proc_addr);
    auto instance = static_cast<VkInstance>(d.instance);
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
    if (!gipa || !gdpa) {
        LOGE("rte: no vkGetDeviceProcAddr: off");
        return false;
    }
    st->dev.device = static_cast<VkDevice>(d.device);
    auto get = [&](const char* name) { return gdpa(st->dev.device, name); };
    st->dev.create_view = reinterpret_cast<PFN_vkCreateImageView>(get("vkCreateImageView"));
    st->dev.destroy_view = reinterpret_cast<PFN_vkDestroyImageView>(get("vkDestroyImageView"));
    st->dev.destroy_image = reinterpret_cast<PFN_vkDestroyImage>(get("vkDestroyImage"));
    st->dev.destroy_buffer = reinterpret_cast<PFN_vkDestroyBuffer>(get("vkDestroyBuffer"));
    st->dev.free_memory = reinterpret_cast<PFN_vkFreeMemory>(get("vkFreeMemory"));
    st->dev.destroy_pool = reinterpret_cast<PFN_vkDestroyDescriptorPool>(get("vkDestroyDescriptorPool"));
    if (!st->dev.create_view || !st->dev.destroy_view || !st->dev.destroy_image || !st->dev.destroy_buffer ||
        !st->dev.free_memory || !st->dev.destroy_pool) {
        LOGE("rte: a device function is missing: off");
        return false;
    }

    rte::vk::Host host;
    host.getInstanceProcAddr = gipa;
    host.instance = instance;
    host.physicalDevice = static_cast<VkPhysicalDevice>(d.physical_device);
    host.device = st->dev.device;
    host.queueFamily = d.queue_family;
    host.retire = &retire;
    host.log = &log_line;
    host.float16 = false;  // FSRCNN in 32 bits, as RTE's reference
    std::string why;
    g = st.get();  // (retire and log may be called while the backend is made)
    st->backend = rte::vk::Backend::create(host, st->cfg.entries, st->cfg.sharpnessStops, &why);
    if (!st->backend) {
        g = nullptr;
        LOGE("rte: the Vulkan backend could not start (%s): off", why.c_str());
        return false;
    }
    st->backend->logCaps();
    st->sched = std::make_unique<rte::TextureScheduler>(st->cfg, kObjects);
    st->entry_view.assign(st->cfg.entries, VK_NULL_HANDLE);
    st->retired.clear();  // (nothing the GPU used yet)

    static const zink_texture_hooks hooks = {nullptr, &on_written, &on_released, &on_sample, &on_frame};
    g = st.release();
    zink_set_texture_hooks(&hooks);
    LOGI("rte: RTE by Press5elect on, %dx, filter %s, budget %llu MiB, %s", factor,
         filter.empty() ? "edge-lanczos2" : filter.c_str(), static_cast<unsigned long long>(g->cfg.budget >> 20),
         g->cfg.spread ? "spread over frames (edge filter first, the network within 2 ms of GPU time a frame)" : "one recording");
    return true;
}

void stop() {
    if (!g) return;
    zink_set_texture_hooks(nullptr);
    // The state stays: textures may still sample its views until the process ends.
}

}  // namespace lcs::gfx::rte_zink
