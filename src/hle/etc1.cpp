// PS5_GTALCS - ETC1 texture decoding, written from the Khronos OES_compressed_ETC1_RGB8_texture
// specification (section 3.9.2, "ETC Compressed Texture Image Formats").
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/etc1.h"

namespace lcs::etc1 {

namespace {

// The spec's intensity modifier table: per codeword, the values for pixel indices 0..3
// (index = MSB << 1 | LSB).
constexpr int kModifiers[8][4] = {
    {2, 8, -2, -8},     {5, 17, -5, -17},   {9, 29, -9, -29},     {13, 42, -13, -42},
    {18, 60, -18, -60}, {24, 80, -24, -80}, {33, 106, -33, -106}, {47, 183, -47, -183},
};

inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
inline int extend4(int v) { return v << 4 | v; }
inline int extend5(int v) { return v << 3 | v >> 2; }

void decode_block(const std::uint8_t* b, std::uint8_t out[4][4][3]) {  // out[y][x][c]
    // The block is a 64-bit big-endian word: the high 32 bits hold colours, codewords and the
    // diff and flip bits; the low 32 bits hold the pixel indices.
    std::uint32_t hi = std::uint32_t(b[0]) << 24 | std::uint32_t(b[1]) << 16 | std::uint32_t(b[2]) << 8 | b[3];
    std::uint32_t lo = std::uint32_t(b[4]) << 24 | std::uint32_t(b[5]) << 16 | std::uint32_t(b[6]) << 8 | b[7];
    bool diff = hi >> 1 & 1, flip = hi & 1;
    int base[2][3];
    if (diff) {
        for (int c = 0; c < 3; ++c) {
            int shift = 27 - c * 8;  // R: bits 63..59, G: 55..51, B: 47..43
            int v = int(hi >> shift & 31);
            int d = int(hi >> (shift - 3) & 7);
            if (d >= 4) d -= 8;  // 3-bit two's complement
            base[0][c] = extend5(v);
            base[1][c] = extend5((v + d) & 31);  // the spec leaves overflow undefined; encoders avoid it
        }
    } else {
        for (int c = 0; c < 3; ++c) {
            int shift = 28 - c * 8;  // R1: bits 63..60, R2: 59..56, and so on
            base[0][c] = extend4(int(hi >> shift & 15));
            base[1][c] = extend4(int(hi >> (shift - 4) & 15));
        }
    }
    int table[2] = {int(hi >> 5 & 7), int(hi >> 2 & 7)};
    for (int x = 0; x < 4; ++x) {
        for (int y = 0; y < 4; ++y) {
            int i = x * 4 + y;  // pixels are numbered down the columns
            int idx = int((lo >> (16 + i) & 1) << 1 | (lo >> i & 1));
            int sub = flip ? (y >= 2) : (x >= 2);
            int m = kModifiers[table[sub]][idx];
            for (int c = 0; c < 3; ++c) out[y][x][c] = std::uint8_t(clamp255(base[sub][c] + m));
        }
    }
}

}  // namespace

void decode(const std::uint8_t* src, int width, int height, std::uint8_t* rgb) {
    int bw = (width + 3) / 4, bh = (height + 3) / 4;
    std::uint8_t block[4][4][3];
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx, src += 8) {
            decode_block(src, block);
            for (int y = 0; y < 4 && by * 4 + y < height; ++y) {
                for (int x = 0; x < 4 && bx * 4 + x < width; ++x) {
                    std::uint8_t* p = rgb + (size_t(by * 4 + y) * size_t(width) + size_t(bx * 4 + x)) * 3;
                    p[0] = block[y][x][0];
                    p[1] = block[y][x][1];
                    p[2] = block[y][x][2];
                }
            }
        }
    }
}

}  // namespace lcs::etc1
