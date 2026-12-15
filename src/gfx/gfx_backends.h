// PS5_GTALCS - the graphics backends behind core/gfx.h: zink (OpenGL ES on Zink, gfx_ps5gl.cpp)
// and vulkan (the title's own OpenGL ES on Vulkan 1.4, gfx_vk.cpp). gfx_select.cpp sends each
// gfx:: call to the one chosen before gfx::init (settings.txt: renderer=zink|vulkan).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/gfx.h"

#define LCS_GFX_BACKEND_DECL                                                       \
    bool init(int width, int height);                                              \
    void shutdown();                                                               \
    int width();                                                                   \
    int height();                                                                  \
    Context main_context();                                                        \
    Context create_shared_context();                                               \
    bool make_current(Context ctx);                                                \
    void* get_proc(const char* name);                                              \
    void present();                                                                \
    bool read_frame(std::vector<std::uint8_t>& rgba);                              \
    bool swap_times(SwapTimes& t);                                                 \
    bool enable_glthread();

namespace lcs::gfx::zink {
LCS_GFX_BACKEND_DECL
}
namespace lcs::gfx::vulkan {
LCS_GFX_BACKEND_DECL
}
