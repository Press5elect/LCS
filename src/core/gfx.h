// PS5_GTALCS - what the platform provides for graphics: GL contexts, entry points, presenting.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstdint>
#include <vector>

namespace lcs::gfx {

using Context = void*;

// Which renderer carries out the game's OpenGL ES (chosen before init; the PC's EGL build has one):
// zink: Mesa's GL on Zink on Vulkan; vulkan: the title's own GLES on Vulkan 1.4 (src/gfx/vk).
enum class Backend { zink, vulkan };
void select_backend(Backend b);
Backend backend();

// Creates the main context and the default framebuffer (width x height), current on the caller.
bool init(int width, int height);
void shutdown();
int width();
int height();

Context main_context();
Context create_shared_context();  // shares objects with the main context
bool make_current(Context ctx);   // nullptr: release the calling thread's context
void* get_proc(const char* name);

void present();  // the frame the game just drew is finished
bool read_frame(std::vector<std::uint8_t>& rgba);  // the default framebuffer, top row first

// Where the last present() spent its time, in milliseconds (false where the backend can't say):
// flushing the frame, waiting for the GPU to finish the frame before it, presenting it.
struct SwapTimes { double flush_ms = 0, gpu_ms = 0, present_ms = 0; };
bool swap_times(SwapTimes& t);
// Mesa's glthread on the calling thread's current context (false where it is not available).
bool enable_glthread();

}  // namespace lcs::gfx
