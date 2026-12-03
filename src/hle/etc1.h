// PS5_GTALCS - ETC1 texture decoding (Khronos OES_compressed_ETC1_RGB8_texture).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstddef>
#include <cstdint>

namespace lcs::etc1 {

// Bytes of ETC1 data for a width x height image (whole 4x4 blocks, 8 bytes each).
constexpr size_t size(int width, int height) {
    return size_t((width + 3) / 4) * size_t((height + 3) / 4) * 8;
}

// Decodes ETC1 data into tightly packed RGB8 rows (width * 3 bytes each). Pixels of the last
// blocks that fall outside the image are dropped.
void decode(const std::uint8_t* src, int width, int height, std::uint8_t* rgb);

}  // namespace lcs::etc1
