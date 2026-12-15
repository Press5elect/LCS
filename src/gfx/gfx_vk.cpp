// PS5_GTALCS - graphics through the Vulkan renderer (renderer=vulkan): the game's OpenGL ES calls
// carried out on Vulkan 1.4 in the title itself (src/gfx/vk), with no GL driver underneath. On the
// console Vulkan is RADV linked into the title and the picture goes to the display through
// VK_KHR_display; on the PC it is the system's Vulkan and the picture stays off screen.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/gfx_backends.h"

#include "core/log.h"
#include "gfx/options_draw.h"
#include "gfx/smaa.h"
#include "gfx/vk/gl_vk.h"
#include "gfx/vk/vk_dev.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <vector>

#if defined(__PROSPERO__)
extern "C" void* vk_icdGetInstanceProcAddr(void* instance, const char* name);
#endif

namespace lcs::gfx::vulkan {

using vkr::vk;

namespace {

int g_w = 0, g_h = 0;
SwapTimes g_times;

#if defined(__PROSPERO__)
// ---- the display (VK_KHR_display on VideoOut) -------------------------------------------------
struct Display {
    PFN_vkGetPhysicalDeviceDisplayPropertiesKHR props = nullptr;
    PFN_vkGetDisplayModePropertiesKHR modes = nullptr;
    PFN_vkCreateDisplayPlaneSurfaceKHR surface_create = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR caps = nullptr;
    PFN_vkCreateSwapchainKHR swapchain_create = nullptr;
    PFN_vkGetSwapchainImagesKHR images_get = nullptr;
    PFN_vkAcquireNextImageKHR acquire = nullptr;
    PFN_vkQueuePresentKHR present = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR formats = nullptr;
    PFN_vkDestroySwapchainKHR swapchain_destroy = nullptr;
    PFN_vkDestroySurfaceKHR surface_destroy = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> images;
    VkExtent2D extent{};
    VkSemaphore acquired[vkr::kFrames + 1] = {};
    std::vector<VkSemaphore> rendered;  // per swapchain image
    unsigned frame = 0;
} g_disp;

bool display_init() {
    Display& d = g_disp;
    auto gi = [](const char* n) { return vk.vkGetInstanceProcAddr(vkr::g.instance, n); };
    auto gd = [](const char* n) { return vk.vkGetDeviceProcAddr(vkr::g.dev, n); };
    d.props = reinterpret_cast<PFN_vkGetPhysicalDeviceDisplayPropertiesKHR>(gi("vkGetPhysicalDeviceDisplayPropertiesKHR"));
    d.modes = reinterpret_cast<PFN_vkGetDisplayModePropertiesKHR>(gi("vkGetDisplayModePropertiesKHR"));
    d.surface_create = reinterpret_cast<PFN_vkCreateDisplayPlaneSurfaceKHR>(gi("vkCreateDisplayPlaneSurfaceKHR"));
    d.caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(gi("vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    d.swapchain_create = reinterpret_cast<PFN_vkCreateSwapchainKHR>(gd("vkCreateSwapchainKHR"));
    d.images_get = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(gd("vkGetSwapchainImagesKHR"));
    d.acquire = reinterpret_cast<PFN_vkAcquireNextImageKHR>(gd("vkAcquireNextImageKHR"));
    d.present = reinterpret_cast<PFN_vkQueuePresentKHR>(gd("vkQueuePresentKHR"));
    d.formats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(gi("vkGetPhysicalDeviceSurfaceFormatsKHR"));
    d.swapchain_destroy = reinterpret_cast<PFN_vkDestroySwapchainKHR>(gd("vkDestroySwapchainKHR"));
    d.surface_destroy = reinterpret_cast<PFN_vkDestroySurfaceKHR>(gi("vkDestroySurfaceKHR"));
    if (!d.props || !d.modes || !d.surface_create || !d.caps || !d.swapchain_create || !d.images_get || !d.acquire || !d.present) {
        LOGE("gfx: the display commands are missing");
        return false;
    }
    VkDisplayPropertiesKHR disp;
    std::uint32_t n = 1;
    const VkResult pr = d.props(vkr::g.phys, &n, &disp);  // the first display (VK_INCOMPLETE: there are more)
    if ((pr != VK_SUCCESS && pr != VK_INCOMPLETE) || n < 1) {
        LOGE("gfx: no display (%d)", int(pr));
        return false;
    }
    std::uint32_t nm = 0;
    d.modes(vkr::g.phys, disp.display, &nm, nullptr);
    std::vector<VkDisplayModePropertiesKHR> modes(nm);
    d.modes(vkr::g.phys, disp.display, &nm, modes.data());
    if (!nm) {
        LOGE("gfx: the display has no modes");
        return false;
    }
    // The mode nearest 60 Hz: the game was made for 30 and 60 frames a second
    std::size_t best = 0;
    for (std::size_t i = 1; i < nm; ++i)
        if (std::abs(int(modes[i].parameters.refreshRate) - 60000) < std::abs(int(modes[best].parameters.refreshRate) - 60000))
            best = i;
    const auto& m = modes[best];
    VkDisplaySurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR};
    si.displayMode = m.displayMode;
    si.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    si.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
    si.imageExtent = m.parameters.visibleRegion;
    if (d.surface_create(vkr::g.instance, &si, nullptr, &d.surface) != VK_SUCCESS) {
        LOGE("gfx: the display surface could not be made");
        return false;
    }
    d.extent = m.parameters.visibleRegion;
    // what the surface allows: image count, size, transfer use and a format the blit can write
    VkSurfaceCapabilitiesKHR caps{};
    if (d.caps(vkr::g.phys, d.surface, &caps) != VK_SUCCESS) {
        LOGE("gfx: the display surface's capabilities could not be read");
        return false;
    }
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        LOGE("gfx: the display's images can't be written by a transfer");
        return false;
    }
    std::uint32_t count = std::max(3u, caps.minImageCount);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    if (caps.currentExtent.width != 0xFFFFFFFFu) d.extent = caps.currentExtent;
    VkSurfaceFormatKHR fmt{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    std::uint32_t nf = 0;
    if (d.formats && d.formats(vkr::g.phys, d.surface, &nf, nullptr) == VK_SUCCESS && nf) {
        std::vector<VkSurfaceFormatKHR> fs(nf);
        d.formats(vkr::g.phys, d.surface, &nf, fs.data());
        fmt = fs[0];
        for (const auto& f : fs)
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
                fmt = f;
                break;
            }
    }
    VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sc.surface = d.surface;
    sc.minImageCount = count;
    sc.imageFormat = fmt.format;
    sc.imageColorSpace = fmt.colorSpace;
    sc.imageExtent = d.extent;
    sc.imageArrayLayers = 1;
    sc.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sc.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sc.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sc.clipped = VK_TRUE;
    if (d.swapchain_create(vkr::g.dev, &sc, nullptr, &d.swapchain) != VK_SUCCESS) {
        LOGE("gfx: the display's swapchain could not be made");
        return false;
    }
    std::uint32_t ni = 0;
    d.images_get(vkr::g.dev, d.swapchain, &ni, nullptr);
    d.images.resize(ni);
    d.images_get(vkr::g.dev, d.swapchain, &ni, d.images.data());
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : d.acquired) vk.vkCreateSemaphore(vkr::g.dev, &sci, nullptr, &s);
    d.rendered.assign(ni, VK_NULL_HANDLE);
    for (auto& s : d.rendered) vk.vkCreateSemaphore(vkr::g.dev, &sci, nullptr, &s);
    LOGI("gfx: display %ux%u at %.3f Hz, %u images (format %d)", d.extent.width, d.extent.height,
         m.parameters.refreshRate / 1000.0, ni, int(fmt.format));
    return true;
}

void display_destroy() {  // after the device is idle
    Display& d = g_disp;
    for (auto& s : d.acquired) {
        if (s) vk.vkDestroySemaphore(vkr::g.dev, s, nullptr);
        s = VK_NULL_HANDLE;
    }
    for (auto& s : d.rendered)
        if (s) vk.vkDestroySemaphore(vkr::g.dev, s, nullptr);
    d.rendered.clear();
    if (d.swapchain && d.swapchain_destroy) d.swapchain_destroy(vkr::g.dev, d.swapchain, nullptr);
    d.swapchain = VK_NULL_HANDLE;
    if (d.surface && d.surface_destroy) d.surface_destroy(vkr::g.instance, d.surface, nullptr);
    d.surface = VK_NULL_HANDLE;
    d.images.clear();
}
#endif

}  // namespace

bool init(int w, int h) {
    std::vector<const char*> exts;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
#if defined(__PROSPERO__)
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(&vk_icdGetInstanceProcAddr);
    exts = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_DISPLAY_EXTENSION_NAME};
#endif
    std::string why;
    if (!vkr::create(gipa, exts, why)) {
        LOGE("gfx: Vulkan could not start: %s", why.c_str());
        return false;
    }
#if defined(__PROSPERO__)
    if (!display_init()) return false;
#endif
    g_w = w;
    g_h = h;
    if (!glvk::init(w, h)) return false;
    LOGI("gfx: the Vulkan renderer (OpenGL ES carried out on Vulkan 1.4), %dx%d", g_w, g_h);
    return true;
}

void shutdown() {
    glvk::shutdown();  // waits for the device to be idle
#if defined(__PROSPERO__)
    if (vkr::g.dev) display_destroy();
#endif
    vkr::destroy();
}

int width() { return g_w; }
int height() { return g_h; }
Context main_context() { return glvk::main_context(); }
Context create_shared_context() { return glvk::create_context(); }
bool make_current(Context ctx) { return glvk::make_current(ctx); }
void* get_proc(const char* name) { return glvk::get_proc(name); }

void present() {
    using clock = std::chrono::steady_clock;
    smaa::apply(g_w, g_h, get_proc);
    options_draw::draw(g_w, g_h, get_proc);  // over the smoothed frame: its text stays sharp
    const auto t0 = clock::now();
    glvk::Frame f = glvk::acquire_frame();
#if defined(__PROSPERO__)
    Display& d = g_disp;
    VkSemaphore acq = d.acquired[d.frame % (vkr::kFrames + 1)];
    std::uint32_t index = 0;
    VkResult r = d.acquire(vkr::g.dev, d.swapchain, UINT64_MAX, acq, VK_NULL_HANDLE, &index);
    const auto t1 = clock::now();
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        LOGW("gfx: the display's acquire failed (%d)", int(r));
        glvk::submit_frame(VK_NULL_HANDLE, 0, VK_NULL_HANDLE);
        return;
    }
    VkCommandBuffer cb = vkr::cmd();
    VkImage dst = d.images[index];
    vkr::image_barrier(cb, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    // the frame scaled to the display and turned the right way up (its row 0 is the bottom)
    VkImageBlit b{};
    b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.dstSubresource = b.srcSubresource;
    b.srcOffsets[0] = {0, f.h, 0};
    b.srcOffsets[1] = {f.w, 0, 1};
    b.dstOffsets[1] = {int(d.extent.width), int(d.extent.height), 1};
    vk.vkCmdBlitImage(cb, f.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b,
                      VK_FILTER_LINEAR);
    vkr::image_barrier(cb, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    VkSemaphore done = d.rendered[index];
    glvk::submit_frame(acq, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, done);
    const auto t2 = clock::now();
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &done;
    pi.swapchainCount = 1;
    pi.pSwapchains = &d.swapchain;
    pi.pImageIndices = &index;
    r = d.present(vkr::g.queue, &pi);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) LOGW("gfx: present failed (%d)", int(r));
    ++d.frame;
    const auto t3 = clock::now();
    // submit_frame waits for the frame two back (the GPU); acquiring and presenting wait for the display
    g_times.flush_ms = 0;
    g_times.gpu_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    g_times.present_ms = std::chrono::duration<double, std::milli>((t1 - t0) + (t3 - t2)).count();
#else
    (void)f;
    glvk::submit_frame(VK_NULL_HANDLE, 0, VK_NULL_HANDLE);  // waits for the frame two back
    const auto t1 = clock::now();
    g_times.gpu_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    g_times.flush_ms = g_times.present_ms = 0;
#endif
    static int frames = 0;
    if (++frames % 600 == 0) {
        glvk::Stats s = glvk::take_stats();
        LOGI("vk: the last 600 frames: %u draws, %u passes, %u new pipelines, %u uploads, %u buffer renames, %u in-pass copies",
             s.draws, s.passes, s.pipelines, s.uploads, s.renames, s.splits);
    }
}

bool read_frame(std::vector<std::uint8_t>& rgba) { return glvk::read_default(rgba); }

bool swap_times(SwapTimes& t) {
    t = g_times;
    return true;
}

bool enable_glthread() { return false; }

}  // namespace lcs::gfx::vulkan
