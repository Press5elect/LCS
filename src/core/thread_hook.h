// The game's threads, as they start: a hook the console's frontend sets (ps5/src/thread_layout.c,
// the thread layout); nothing on the PC.
// SPDX-FileCopyrightText: 2026 Press5elect
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>

namespace threads {
using StartHook = void (*)();
inline std::atomic<StartHook> g_start_hook{nullptr};
// Called first thing on every thread the title makes for the game (its pthreads, dispatch
// queues, background selectors, the PVRTC pool).
inline void started() {
    if (StartHook h = g_start_hook.load(std::memory_order_acquire)) h();
}
}  // namespace threads
