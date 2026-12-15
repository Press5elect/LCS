// PS5_GTALCS - the Vulkan renderer's device (see vk_dev.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/vk/vk_dev.h"

#include "core/log.h"

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>

#if !defined(__PROSPERO__)
#include <dlfcn.h>
#endif

namespace lcs::vkr {

Api vk;
Device g;

namespace {

struct Chunk {
    Buf b;
    VkDeviceSize used = 0;
};

struct Frame {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    std::uint64_t serial = 0;  // what it holds; 0: nothing submitted
    bool submitted = false;
    std::vector<std::function<void()>> deferred;
    std::vector<Chunk> chunks;
    size_t chunk = 0;
};

Frame g_frames[kFrames];
int g_cur = 0;
std::uint64_t g_serial = 1, g_completed = 0;
constexpr VkDeviceSize kChunk = 8u << 20;

bool has_ext(const std::vector<VkExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts)
        if (!std::strcmp(e.extensionName, name)) return true;
    return false;
}

void begin(Frame& f) {
    vk.vkResetCommandPool(g.dev, f.pool, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk.vkBeginCommandBuffer(f.cb, &bi);
    for (auto& c : f.chunks) c.used = 0;
    f.chunk = 0;
}

void retire(Frame& f) {
    if (!f.submitted) return;
    vk.vkWaitForFences(g.dev, 1, &f.fence, VK_TRUE, UINT64_MAX);
    vk.vkResetFences(g.dev, 1, &f.fence);
    g_completed = std::max(g_completed, f.serial);
    for (auto& fn : f.deferred) fn();
    f.deferred.clear();
    f.submitted = false;
}

bool submit(Frame& f, VkSemaphore wait = VK_NULL_HANDLE, VkPipelineStageFlags2 wait_stage = 0,
            VkSemaphore signal = VK_NULL_HANDLE) {
    vk.vkEndCommandBuffer(f.cb);
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = f.cb;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    VkSemaphoreSubmitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, sgi{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    if (wait) {
        wi.semaphore = wait;
        wi.stageMask = wait_stage;
        si.waitSemaphoreInfoCount = 1;
        si.pWaitSemaphoreInfos = &wi;
    }
    if (signal) {
        sgi.semaphore = signal;
        sgi.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &sgi;
    }
    VkResult r = vk.vkQueueSubmit2(g.queue, 1, &si, f.fence);
    if (r != VK_SUCCESS) {
        LOGE("vk: queue submit failed (%d)", int(r));
        return false;
    }
    f.serial = g_serial;
    f.submitted = true;
    return true;
}

}  // namespace

bool create(PFN_vkGetInstanceProcAddr gipa, const std::vector<const char*>& instance_exts, std::string& why) {
#if !defined(__PROSPERO__)
    if (!gipa) {
        void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!lib) {
            why = "no Vulkan loader (libvulkan.so.1)";
            return false;
        }
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
    }
#endif
    if (!gipa) {
        why = "no vkGetInstanceProcAddr";
        return false;
    }
    vk.vkGetInstanceProcAddr = gipa;
    auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "PS5_GTALCS";
    app.pEngineName = "LCS Vulkan renderer";
    app.apiVersion = VK_API_VERSION_1_4;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = std::uint32_t(instance_exts.size());
    ici.ppEnabledExtensionNames = instance_exts.data();
    if (!create_instance || create_instance(&ici, nullptr, &g.instance) != VK_SUCCESS) {
        why = "vkCreateInstance failed";
        return false;
    }
#define LCS_VK_LOAD_I(n) vk.n = reinterpret_cast<PFN_##n>(gipa(g.instance, #n));
    LCS_VK_INSTANCE_FNS(LCS_VK_LOAD_I)
#undef LCS_VK_LOAD_I
    std::uint32_t n = 0;
    vk.vkEnumeratePhysicalDevices(g.instance, &n, nullptr);
    if (!n) {
        why = "no Vulkan device";
        return false;
    }
    std::vector<VkPhysicalDevice> devs(n);
    vk.vkEnumeratePhysicalDevices(g.instance, &n, devs.data());
    g.phys = devs[0];

    VkPhysicalDeviceVulkan14Properties p14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p14};
    vk.vkGetPhysicalDeviceProperties2(g.phys, &props);
    g.caps.name = props.properties.deviceName;
    g.caps.api = props.properties.apiVersion;
    g.caps.driver = props.properties.driverVersion;
    g.caps.ubo_align = std::max<VkDeviceSize>(props.properties.limits.minUniformBufferOffsetAlignment, 16);
    g.caps.max_anisotropy = props.properties.limits.maxSamplerAnisotropy;
    g.caps.line_width_max = props.properties.limits.lineWidthRange[1];
    if (VK_API_VERSION_MINOR(g.caps.api) < 4 && VK_API_VERSION_MAJOR(g.caps.api) == 1) {
        why = "the device offers Vulkan " + std::to_string(VK_API_VERSION_MINOR(g.caps.api)) + ", 1.4 is needed";
        return false;
    }

    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT e3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, &vi};
    VkPhysicalDeviceVulkan14Features f14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES, &e3};
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &f14};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    vk.vkGetPhysicalDeviceFeatures2(g.phys, &f);
    std::uint32_t ne = 0;
    vk.vkEnumerateDeviceExtensionProperties(g.phys, nullptr, &ne, nullptr);
    std::vector<VkExtensionProperties> exts(ne);
    vk.vkEnumerateDeviceExtensionProperties(g.phys, nullptr, &ne, exts.data());
    std::string missing;
    if (!f13.dynamicRendering) missing += " dynamicRendering";
    if (!f13.synchronization2) missing += " synchronization2";
    if (!f14.pushDescriptor) missing += " pushDescriptor";
    if (!has_ext(exts, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME) || !e3.extendedDynamicState3ColorBlendEnable ||
        !e3.extendedDynamicState3ColorBlendEquation || !e3.extendedDynamicState3ColorWriteMask)
        missing += " extendedDynamicState3(blend)";
    if (!has_ext(exts, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME) || !vi.vertexInputDynamicState)
        missing += " vertexInputDynamicState";
    if (!missing.empty()) {
        why = "the device lacks:" + missing;
        return false;
    }
    g.caps.index_u8 = f14.indexTypeUint8;
    g.caps.instance_divisor = f14.vertexAttributeInstanceRateDivisor;
    g.caps.wide_lines = f.features.wideLines;
    g.caps.anisotropy = f.features.samplerAnisotropy;

    // only what is used
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT on_vi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    on_vi.vertexInputDynamicState = VK_TRUE;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT on_e3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, &on_vi};
    on_e3.extendedDynamicState3ColorBlendEnable = on_e3.extendedDynamicState3ColorBlendEquation =
        on_e3.extendedDynamicState3ColorWriteMask = VK_TRUE;
    VkPhysicalDeviceVulkan14Features on14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES, &on_e3};
    on14.pushDescriptor = VK_TRUE;
    on14.indexTypeUint8 = f14.indexTypeUint8;
    on14.vertexAttributeInstanceRateDivisor = f14.vertexAttributeInstanceRateDivisor;
    VkPhysicalDeviceVulkan13Features on13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &on14};
    on13.dynamicRendering = on13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceFeatures2 on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &on13};
    on.features.wideLines = f.features.wideLines;
    on.features.samplerAnisotropy = f.features.samplerAnisotropy;

    std::uint32_t nq = 0;
    vk.vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nq, nullptr);
    std::vector<VkQueueFamilyProperties> qf(nq);
    vk.vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nq, qf.data());
    g.family = UINT32_MAX;
    for (std::uint32_t i = 0; i < nq; ++i)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            g.family = i;
            break;
        }
    if (g.family == UINT32_MAX) {
        why = "no graphics queue";
        return false;
    }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    std::vector<const char*> dexts = {VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME,
                                      VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME};
    if (has_ext(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) dexts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &on};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = std::uint32_t(dexts.size());
    dci.ppEnabledExtensionNames = dexts.data();
    if (VkResult r = vk.vkCreateDevice(g.phys, &dci, nullptr, &g.dev); r != VK_SUCCESS) {
        why = "vkCreateDevice failed (" + std::to_string(int(r)) + ")";
        return false;
    }
#define LCS_VK_LOAD_D(n) vk.n = reinterpret_cast<PFN_##n>(vk.vkGetDeviceProcAddr(g.dev, #n));
    LCS_VK_DEVICE_FNS(LCS_VK_LOAD_D)
#undef LCS_VK_LOAD_D
    vk.vkGetDeviceQueue(g.dev, g.family, 0, &g.queue);

    VkFormatProperties fp{};
    vk.vkGetPhysicalDeviceFormatProperties(g.phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
    g.caps.depth_stencil = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
                               ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;

    VmaVulkanFunctions vf{};
    vf.vkGetInstanceProcAddr = gipa;
    vf.vkGetDeviceProcAddr = vk.vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo aci{};
    aci.vulkanApiVersion = VK_API_VERSION_1_3;
    aci.physicalDevice = g.phys;
    aci.device = g.dev;
    aci.instance = g.instance;
    aci.pVulkanFunctions = &vf;
    if (vmaCreateAllocator(&aci, &g.vma) != VK_SUCCESS) {
        why = "the memory allocator could not start";
        return false;
    }

    for (Frame& fr : g_frames) {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pci.queueFamilyIndex = g.family;
        vk.vkCreateCommandPool(g.dev, &pci, nullptr, &fr.pool);
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = fr.pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        vk.vkAllocateCommandBuffers(g.dev, &cai, &fr.cb);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vk.vkCreateFence(g.dev, &fci, nullptr, &fr.fence);
    }
    g_cur = 0;
    begin(g_frames[g_cur]);
    LOGI("vk: %s, Vulkan %u.%u.%u; uint8 indices %s, anisotropy %.0fx, depth/stencil %s", g.caps.name.c_str(),
         VK_API_VERSION_MAJOR(g.caps.api), VK_API_VERSION_MINOR(g.caps.api), VK_API_VERSION_PATCH(g.caps.api),
         g.caps.index_u8 ? "yes" : "no", g.caps.anisotropy ? double(g.caps.max_anisotropy) : 1.0,
         g.caps.depth_stencil == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : "D32S8");
    return true;
}

void destroy() {
    if (!g.dev) return;
    vk.vkDeviceWaitIdle(g.dev);
    for (Frame& f : g_frames) {
        for (auto& fn : f.deferred) fn();
        f.deferred.clear();
        for (auto& c : f.chunks) buffer_destroy(c.b);
        f.chunks.clear();
        vk.vkDestroyFence(g.dev, f.fence, nullptr);
        vk.vkDestroyCommandPool(g.dev, f.pool, nullptr);
    }
    vmaDestroyAllocator(g.vma);
    vk.vkDestroyDevice(g.dev, nullptr);
    vk.vkDestroyInstance(g.instance, nullptr);
    g = Device{};
}

Buf buffer_create(VkDeviceSize size, VkBufferUsageFlags usage, bool host_visible, bool readback) {
    Buf b;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = std::max<VkDeviceSize>(size, 16);
    bci.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    VmaAllocationInfo info{};
    if (readback)
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    else if (host_visible)
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    if (vmaCreateBuffer(g.vma, &bci, &aci, &b.buf, &b.alloc, &info) != VK_SUCCESS) {
        LOGE("vk: a buffer of %llu bytes could not be made", (unsigned long long)size);
        return Buf{};
    }
    b.ptr = static_cast<std::uint8_t*>(info.pMappedData);
    b.size = bci.size;
    return b;
}

void buffer_destroy(Buf& b) {
    if (b.buf) vmaDestroyBuffer(g.vma, b.buf, b.alloc);
    b = Buf{};
}

void buffer_invalidate(const Buf& b) {
    if (b.alloc) vmaInvalidateAllocation(g.vma, b.alloc, 0, VK_WHOLE_SIZE);
}

Img image_create(const VkImageCreateInfo& ci) {
    Img i;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(g.vma, &ci, &aci, &i.img, &i.alloc, nullptr) != VK_SUCCESS) {
        LOGE("vk: an image %ux%u (format %d) could not be made", ci.extent.width, ci.extent.height, int(ci.format));
        return Img{};
    }
    return i;
}

void image_destroy(Img& i) {
    if (i.img) vmaDestroyImage(g.vma, i.img, i.alloc);
    i = Img{};
}

VkCommandBuffer cmd() { return g_frames[g_cur].cb; }
std::uint64_t serial() { return g_serial; }
std::uint64_t completed_serial() { return g_completed; }

Slice stream(VkDeviceSize size, VkDeviceSize align) {
    Frame& f = g_frames[g_cur];
    for (;;) {
        if (f.chunk < f.chunks.size()) {
            Chunk& c = f.chunks[f.chunk];
            VkDeviceSize off = (c.used + align - 1) / align * align;
            if (off + size <= c.b.size) {
                c.used = off + size;
                return {c.b.buf, off, c.b.ptr + off};
            }
            ++f.chunk;
            continue;
        }
        Chunk c;
        c.b = buffer_create(std::max(kChunk, size + align),
                            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            true);
        if (!c.b.buf || !c.b.ptr) {  // nothing to hand out: stop here rather than loop or write through null
            LOGE("vk: the stream ring could not grow by %llu bytes; stopping", (unsigned long long)(size + align));
            std::abort();
        }
        f.chunks.push_back(c);
        f.chunk = f.chunks.size() - 1;
    }
}

void defer(std::function<void()> fn) { g_frames[g_cur].deferred.push_back(std::move(fn)); }

void submit_frame(VkSemaphore wait, VkPipelineStageFlags2 wait_stage, VkSemaphore signal) {
    Frame& f = g_frames[g_cur];
    submit(f, wait, wait_stage, signal);
    ++g_serial;
    g_cur = (g_cur + 1) % kFrames;
    retire(g_frames[g_cur]);
    begin(g_frames[g_cur]);
}

void submit_and_wait() {
    Frame& f = g_frames[g_cur];
    // keep this frame's ring: what is already written stays valid until the frame is reused
    std::vector<Chunk> keep;
    keep.swap(f.chunks);
    size_t chunk = f.chunk;
    std::vector<VkDeviceSize> used;
    for (auto& c : keep) used.push_back(c.used);
    submit(f);
    // what is recorded from here on is a new serial: the one just waited for is complete, and
    // buffers read after this point must not count as finished with (in_flight compares serials)
    ++g_serial;
    retire(f);
    for (int i = 0; i < kFrames; ++i)
        if (i != g_cur) retire(g_frames[i]);
    vk.vkResetCommandPool(g.dev, f.pool, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk.vkBeginCommandBuffer(f.cb, &bi);
    f.chunks.swap(keep);
    f.chunk = chunk;
    for (size_t i = 0; i < f.chunks.size(); ++i) f.chunks[i].used = used[i];
}

void poll() {
    for (Frame& f : g_frames) {
        if (!f.submitted || &f == &g_frames[g_cur]) continue;
        if (vk.vkGetFenceStatus(g.dev, f.fence) == VK_SUCCESS) retire(f);
    }
}

void image_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                   std::uint32_t levels, std::uint32_t layers) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {aspect, 0, levels, 0, layers};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vk.vkCmdPipelineBarrier2(cb, &di);
}

void host_read_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    b.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &b;
    vk.vkCmdPipelineBarrier2(cb, &di);
}

void memory_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &b;
    vk.vkCmdPipelineBarrier2(cb, &di);
}

}  // namespace lcs::vkr
