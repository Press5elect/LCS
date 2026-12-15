// PS5_GTALCS - core/gfx.h's calls, sent to the backend chosen before gfx::init (gfx_backends.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/gfx_backends.h"

namespace lcs::gfx {

namespace {
Backend g_backend = Backend::zink;
}

void select_backend(Backend b) { g_backend = b; }
Backend backend() { return g_backend; }

#define LCS_GFX_CALL(fn, ...) (g_backend == Backend::vulkan ? vulkan::fn(__VA_ARGS__) : zink::fn(__VA_ARGS__))

bool init(int w, int h) { return LCS_GFX_CALL(init, w, h); }
void shutdown() { LCS_GFX_CALL(shutdown); }
int width() { return LCS_GFX_CALL(width); }
int height() { return LCS_GFX_CALL(height); }
Context main_context() { return LCS_GFX_CALL(main_context); }
Context create_shared_context() { return LCS_GFX_CALL(create_shared_context); }
bool make_current(Context ctx) { return LCS_GFX_CALL(make_current, ctx); }
void* get_proc(const char* name) { return LCS_GFX_CALL(get_proc, name); }
void present() { LCS_GFX_CALL(present); }
bool read_frame(std::vector<std::uint8_t>& rgba) { return LCS_GFX_CALL(read_frame, rgba); }
bool swap_times(SwapTimes& t) { return LCS_GFX_CALL(swap_times, t); }
bool enable_glthread() { return LCS_GFX_CALL(enable_glthread); }

}  // namespace lcs::gfx
