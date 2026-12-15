// PS5_GTALCS - the Vulkan renderer's device: instance, device and queue, memory (VMA), frames in
// flight, a streaming ring for per-draw data and deferred deletion. Vulkan 1.4 with dynamic
// rendering, push descriptors, extended dynamic state 3 and dynamic vertex input.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct VmaAllocator_T;
struct VmaAllocation_T;
typedef VmaAllocator_T* VmaAllocator;
typedef VmaAllocation_T* VmaAllocation;

namespace lcs::vkr {

#define LCS_VK_INSTANCE_FNS(X)                                                                                   \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties2)                       \
    X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkCreateDevice)              \
    X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceFormatProperties) X(vkEnumerateDeviceExtensionProperties)       \
    X(vkGetPhysicalDeviceMemoryProperties)

#define LCS_VK_DEVICE_FNS(X)                                                                                     \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueSubmit2) X(vkQueueWaitIdle)            \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkResetCommandPool) X(vkAllocateCommandBuffers)          \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences)       \
    X(vkResetFences) X(vkGetFenceStatus) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler)        \
    X(vkDestroySampler) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateGraphicsPipelines)         \
    X(vkDestroyPipeline) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout)                                 \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineCache)                   \
    X(vkDestroyPipelineCache) X(vkCmdPipelineBarrier2) X(vkCmdBeginRendering) X(vkCmdEndRendering)            \
    X(vkCmdBindPipeline) X(vkCmdBindVertexBuffers2) X(vkCmdBindIndexBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed)  \
    X(vkCmdPushDescriptorSet) X(vkCmdSetViewportWithCount) X(vkCmdSetScissorWithCount) X(vkCmdSetLineWidth)  \
    X(vkCmdSetDepthBias) X(vkCmdSetBlendConstants) X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask)  \
    X(vkCmdSetStencilReference) X(vkCmdSetCullMode) X(vkCmdSetFrontFace) X(vkCmdSetPrimitiveTopology)         \
    X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) X(vkCmdSetDepthCompareOp)                          \
    X(vkCmdSetDepthBoundsTestEnable) X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilOp)                        \
    X(vkCmdSetRasterizerDiscardEnable) X(vkCmdSetDepthBiasEnable) X(vkCmdSetPrimitiveRestartEnable)           \
    X(vkCmdSetVertexInputEXT) X(vkCmdSetColorBlendEnableEXT) X(vkCmdSetColorBlendEquationEXT)                 \
    X(vkCmdSetColorWriteMaskEXT) X(vkCmdClearAttachments) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdCopyBuffer) X(vkCmdBlitImage) X(vkCmdCopyImage) X(vkCmdClearColorImage)                            \
    X(vkCmdClearDepthStencilImage) X(vkCmdResolveImage) X(vkCreateSemaphore) X(vkDestroySemaphore)

struct Api {
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
#define LCS_VK_DECL(n) PFN_##n n = nullptr;
    LCS_VK_INSTANCE_FNS(LCS_VK_DECL)
    LCS_VK_DEVICE_FNS(LCS_VK_DECL)
#undef LCS_VK_DECL
};
extern Api vk;

// What the device offers beyond the required features
struct Caps {
    bool index_u8 = false, wide_lines = false, anisotropy = false;
    bool instance_divisor = false;  // vertex attribute divisors above 1
    float max_anisotropy = 1.0f;
    float line_width_max = 1.0f;
    VkFormat depth_stencil = VK_FORMAT_D32_SFLOAT_S8_UINT;  // D24S8 where it is offered
    VkDeviceSize ubo_align = 256;
    std::string name;
    std::uint32_t api = 0, driver = 0;
};

struct Device {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::uint32_t family = 0;
    VmaAllocator vma = nullptr;
    Caps caps;
};
extern Device g;

// Creates the device. `gipa`: the driver's vkGetInstanceProcAddr (RADV's on the console), or
// nullptr to load the system's Vulkan loader. `instance_exts`: for presenting (the display).
bool create(PFN_vkGetInstanceProcAddr gipa, const std::vector<const char*>& instance_exts, std::string& why);
void destroy();

// ---- memory -----------------------------------------------------------------------------------
struct Buf {
    VkBuffer buf = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    std::uint8_t* ptr = nullptr;  // mapped (host-visible buffers)
    VkDeviceSize size = 0;
};
// `readback`: host-visible memory the CPU reads (cached where offered)
Buf buffer_create(VkDeviceSize size, VkBufferUsageFlags usage, bool host_visible, bool readback = false);
void buffer_destroy(Buf& b);
// Makes the GPU's writes to a host-visible buffer visible to the CPU (after the work is waited for)
void buffer_invalidate(const Buf& b);

struct Img {
    VkImage img = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
};
Img image_create(const VkImageCreateInfo& ci);
void image_destroy(Img& i);

// ---- frames -----------------------------------------------------------------------------------
constexpr int kFrames = 2;

struct Slice {  // a piece of the streaming ring
    VkBuffer buf;
    VkDeviceSize offset;
    std::uint8_t* ptr;
};

// The command buffer being recorded; its serial (1, 2, ...) names what it holds. A frame can
// hold more than one serial: submit_and_wait() starts a new one in the same frame.
VkCommandBuffer cmd();
std::uint64_t serial();            // the serial being recorded (never one the GPU has finished)
std::uint64_t completed_serial();  // the newest serial the GPU has finished
// Memory for this frame's per-draw data (uniforms, client arrays, indices, uploads)
Slice stream(VkDeviceSize size, VkDeviceSize align);
// Runs `fn` once the GPU has finished with the frame being recorded
void defer(std::function<void()> fn);
// Ends and submits the frame and starts the next one, waiting for the frame that used its slot.
// `wait`/`signal`: binary semaphores for presenting (either may be null).
void submit_frame(VkSemaphore wait = VK_NULL_HANDLE, VkPipelineStageFlags2 wait_stage = 0,
                  VkSemaphore signal = VK_NULL_HANDLE);
// Submits what is recorded and waits for it, then goes on recording in the same frame
void submit_and_wait();
// Runs completed frames' deferred work
void poll();

// A barrier for one image's layout change, all subresources (coarse stages: correct first)
void image_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from,
                   VkImageLayout to, std::uint32_t levels = VK_REMAINING_MIP_LEVELS,
                   std::uint32_t layers = VK_REMAINING_ARRAY_LAYERS);
void memory_barrier(VkCommandBuffer cb);
// Transfer writes made visible to host reads (before reading a readback buffer)
void host_read_barrier(VkCommandBuffer cb);

}  // namespace lcs::vkr
