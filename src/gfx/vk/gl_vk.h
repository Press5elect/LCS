// PS5_GTALCS - OpenGL ES 2.0 (and the parts of 3.0 and the extensions the titles use) carried out
// on Vulkan 1.4: the Vulkan renderer. Every GL call the game, the settings overlay, SMAA and the
// MSAA layer make reaches it through get_proc(). GL's conventions are kept in memory: row 0 of
// every image is GL's bottom row, so render-to-texture and sampling need no flips; only the
// presented picture is turned over.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "gfx/vk/vk_dev.h"

#include <cstdint>
#include <vector>

namespace lcs::glvk {

// The default framebuffer (w x h) on the device vkr::create made
bool init(int w, int h);
void shutdown();

void* get_proc(const char* name);
void* main_context();
void* create_context();  // shares objects with the main one
bool make_current(void* ctx);

// The finished frame for presenting: rendering ended, the default framebuffer's color image in
// TRANSFER_SRC_OPTIMAL (row 0 = the bottom of the picture). The caller records its copy into
// vkr::cmd(), then submit_frame() ends the frame (waiting on `wait`, signalling `signal` when the
// frame is done, either may be null) and starts the next.
struct Frame {
    VkImage image;
    VkFormat format;
    int w, h;
};
Frame acquire_frame();
void submit_frame(VkSemaphore wait, VkPipelineStageFlags2 wait_stage, VkSemaphore signal);

// The default framebuffer, top row first, RGBA8
bool read_default(std::vector<std::uint8_t>& rgba);

// Counters for the frame report (reset by take_stats)
struct Stats {
    unsigned draws = 0, passes = 0, pipelines = 0, uploads = 0, renames = 0, splits = 0;
};
Stats take_stats();

}  // namespace lcs::glvk
