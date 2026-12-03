// PS5_GTALCS - the iOS build's UIKit, GLKit, OpenGL ES's EAGLContext, AVFoundation's audio
// session: the host classes the game's view controller sits on.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "ios/objc.h"

namespace lcs::ios::uikit {

using objc::id;

// The screen: its size in pixels, and the scale (pixels per point) the game is told.
void init(int width_px, int height_px, double scale);

id application();            // UIApplication.sharedApplication
id key_window();
// The GLKViewController the game pushed (nullptr until it has).
id glk_view_controller();
// One frame of GLKit's display loop: the controller's -update, then its view's drawing
// (-glkView:drawInRect:) into the default framebuffer.
void glk_frame();
int preferred_fps();

}  // namespace lcs::ios::uikit
