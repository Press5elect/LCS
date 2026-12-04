// PS5_GTALCS - glCheckFramebufferStatus answered without stalling the driver.
//
// The game asks for its framebuffers' status several times a frame (4 in a gameplay frame of the
// iOS build). glCheckFramebufferStatus returns a value, so with glthread on the game's thread
// waits until every GL call queued before it has been carried out by the driver: four times a
// frame the game and the driver stop running side by side. A framebuffer's completeness changes
// only when what is attached to it changes, or the storage of a renderbuffer does; both pass
// through the GL layers, which report them here. A framebuffer the driver called complete is
// answered from here until then; anything else goes to the driver.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

namespace lcs::gl_fbstatus {

void on_bind(unsigned target, unsigned fbo);
void on_attach(unsigned target, unsigned attachment, unsigned name);  // a texture or renderbuffer, 0: detached
void on_storage();                               // a renderbuffer's storage changed
void on_delete(int n, const unsigned* fbos);
// The status of the framebuffer bound to target: from the cache, or from check (the driver's
// glCheckFramebufferStatus), remembered when it is complete.
unsigned status(unsigned target, unsigned (*check)(unsigned target));

}  // namespace lcs::gl_fbstatus
