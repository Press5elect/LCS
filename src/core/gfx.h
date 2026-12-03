// PS5_GTALCS - what the platform provides for graphics: GL contexts, entry points, presenting.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstdint>
#include <vector>

namespace lcs::gfx {

using Context = void*;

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

}  // namespace lcs::gfx
