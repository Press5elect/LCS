// PS5_GTALCS - PVRTC1 (GL_IMG_texture_compression_pvrtc) decoding: the iOS build's texture sets
// are PVRTC, which the console's GPU cannot sample, so they are decoded to RGBA8 on upload.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstddef>
#include <cstdint>

namespace lcs::ios::pvrtc {

bool is_pvrtc(unsigned format);  // GL_COMPRESSED_{RGB,RGBA}_PVRTC_{4,2}BPPV1_IMG
std::size_t size(unsigned format, int w, int h);
// w x h RGBA8 pixels, top row first (the order the data is uploaded in).
void decode(unsigned format, const std::uint8_t* data, int w, int h, std::uint8_t* rgba);

}  // namespace lcs::ios::pvrtc
