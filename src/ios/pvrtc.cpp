// PS5_GTALCS - PVRTC1 decoding (4 and 2 bits per pixel), following PowerVR's definition of the
// format: each 64-bit word holds a modulation word (low 32 bits) and two colours (high 32 bits);
// colours A and B live at the centres of the words and are bilinearly upscaled over the image
// (wrapping at the edges); each pixel blends its upscaled A and B by its modulation value.
// Words are stored in Morton order. Images are powers of two; small ones are padded to 2x2 words.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/pvrtc.h"

#include <algorithm>
#include <array>
#include <thread>
#include <vector>

namespace lcs::ios::pvrtc {

namespace {

struct C4 { int r, g, b, a; };  // colour A or B at reduced precision: RGB 5 bits, alpha 4 bits

C4 color_a(std::uint32_t cd) {  // the low 16 bits of the colour word (bit 0 is the mode)
    if (cd & 0x8000)
        return {int((cd & 0x7c00) >> 10), int((cd & 0x3e0) >> 5), int((cd & 0x1e) | ((cd & 0x1e) >> 4)), 0xf};
    return {int(((cd & 0xf00) >> 7) | ((cd & 0xf00) >> 11)), int(((cd & 0xf0) >> 3) | ((cd & 0xf0) >> 7)),
            int(((cd & 0xe) << 1) | ((cd & 0xe) >> 2)), int((cd & 0x7000) >> 11)};
}
C4 color_b(std::uint32_t cd) {  // the high 16 bits
    if (cd & 0x80000000u)
        return {int((cd & 0x7c000000) >> 26), int((cd & 0x3e00000) >> 21), int((cd & 0x1f0000) >> 16), 0xf};
    return {int(((cd & 0xf000000) >> 23) | ((cd & 0xf000000) >> 27)),
            int(((cd & 0xf00000) >> 19) | ((cd & 0xf00000) >> 23)),
            int(((cd & 0xf0000) >> 15) | ((cd & 0xf0000) >> 19)), int((cd & 0x70000000) >> 27)};
}

std::uint32_t twiddle(std::uint32_t xsize, std::uint32_t ysize, std::uint32_t x, std::uint32_t y) {
    std::uint32_t min_dim = xsize, max_val = y, out = 0, src = 1, dst = 1;
    int shift = 0;
    if (ysize < xsize) {
        min_dim = ysize;
        max_val = x;
    }
    while (src < min_dim) {
        if (y & src) out |= dst;
        if (x & src) out |= dst << 1;
        src <<= 1;
        dst <<= 2;
        ++shift;
    }
    return out | ((max_val >> shift) << (2 * shift));
}

constexpr int kRep[4] = {0, 3, 5, 8};
// Images of at least 256x256 are decoded on 4 threads (the console's game threads mostly sleep)
constexpr std::size_t kThreadedPixels = 256 * 256;
constexpr int kThreads = 4;

}  // namespace

bool is_pvrtc(unsigned f) { return f >= 0x8C00 && f <= 0x8C03; }

static bool two_bpp(unsigned f) { return f == 0x8C01 || f == 0x8C03; }

std::size_t size(unsigned f, int w, int h) {
    if (two_bpp(f)) return std::size_t(std::max(w, 16)) * std::size_t(std::max(h, 8)) / 4;
    return std::size_t(std::max(w, 8)) * std::size_t(std::max(h, 8)) / 2;
}

void decode(unsigned f, const std::uint8_t* data, int w, int h, std::uint8_t* rgba) {
    const bool bpp2 = two_bpp(f);
    const int bw = bpp2 ? 8 : 4, bh = 4;  // pixels per word
    const int pw = std::max(w, bpp2 ? 16 : 8), ph = std::max(h, 8);  // padded size
    const int nx = pw / bw, ny = ph / bh;  // words across and down

    // the words, unpacked: colours, mode, per-pixel modulation
    std::vector<C4> ca(std::size_t(nx) * ny), cb(ca.size());
    std::vector<std::uint8_t> mode(ca.size());
    // modulation per pixel: an index into kRep (stored), or 0xFF (to interpolate), with the
    // word's interpolation mode alongside (2bpp: 1 both, 2 horizontal, 3 vertical)
    std::vector<std::uint8_t> mod(std::size_t(pw) * ph), imode(mod.size(), 0), punch(mod.size(), 0);

    for (int by = 0; by < ny; ++by)
        for (int bx = 0; bx < nx; ++bx) {
            const std::uint8_t* wp = data + std::size_t(twiddle(std::uint32_t(nx), std::uint32_t(ny), std::uint32_t(bx), std::uint32_t(by))) * 8;
            std::uint32_t m = std::uint32_t(wp[0]) | std::uint32_t(wp[1]) << 8 | std::uint32_t(wp[2]) << 16 | std::uint32_t(wp[3]) << 24;
            std::uint32_t cd = std::uint32_t(wp[4]) | std::uint32_t(wp[5]) << 8 | std::uint32_t(wp[6]) << 16 | std::uint32_t(wp[7]) << 24;
            std::size_t wi = std::size_t(by) * nx + bx;
            ca[wi] = color_a(cd);
            cb[wi] = color_b(cd);
            bool mflag = cd & 1;
            mode[wi] = mflag;
            for (int y = 0; y < bh; ++y)
                for (int x = 0; x < bw; ++x) {
                    std::size_t pi = std::size_t(by * bh + y) * pw + std::size_t(bx * bw + x);
                    if (!bpp2) {
                        int v = int((m >> (2 * (y * 4 + x))) & 3);
                        if (mflag) {  // punch-through: 0, 4, 4 with alpha 0, 8
                            mod[pi] = std::uint8_t(v == 0 ? 0 : v == 3 ? 8 : 4);
                            punch[pi] = v == 2;
                        } else {
                            mod[pi] = std::uint8_t(kRep[v]);
                        }
                    }
                }
            if (!bpp2) continue;
            if (!mflag) {  // one bit per pixel: 0 or 8
                for (int y = 0; y < bh; ++y)
                    for (int x = 0; x < bw; ++x) {
                        std::size_t pi = std::size_t(by * bh + y) * pw + std::size_t(bx * bw + x);
                        mod[pi] = ((m >> (y * 8 + x)) & 1) ? 3 : 0;  // indices into kRep
                    }
                continue;
            }
            // interpolated: half the pixels (a checkerboard) stored with two bits each
            std::uint8_t im = 1;
            if (m & 1) {
                im = (m & (1u << 20)) ? 3 : 2;
                if (m & (1u << 21)) m |= 1u << 20;
                else m &= ~(1u << 20);
            }
            if (m & 2) m |= 1;
            else m &= ~1u;
            for (int y = 0; y < bh; ++y)
                for (int x = 0; x < bw; ++x) {
                    std::size_t pi = std::size_t(by * bh + y) * pw + std::size_t(bx * bw + x);
                    imode[pi] = im;
                    if (((x ^ y) & 1) == 0) {
                        mod[pi] = std::uint8_t(m & 3);
                        m >>= 2;
                    } else {
                        mod[pi] = 0xFF;
                    }
                }
        }

    auto rep_at = [&](int x, int y) {  // a stored 2bpp value, wrapping around the image
        x = (x + pw) % pw;
        y = (y + ph) % ph;
        return kRep[mod[std::size_t(y) * pw + x] & 3];
    };

    // Each word's two colours as one row of 8 (A's r g b a, B's r g b a), so the upscaling reads
    // four rows instead of following member pointers
    std::vector<std::array<int, 8>> col(ca.size());
    for (std::size_t i = 0; i < ca.size(); ++i)
        col[i] = {ca[i].r, ca[i].g, ca[i].b, ca[i].a, cb[i].r, cb[i].g, cb[i].b, cb[i].a};

    const int cx = bw / 2, cy = bh / 2;  // the colours sit at the words' centres
    const int shift_rgb_hi = bpp2 ? 7 : 6, shift_rgb_lo = bpp2 ? 2 : 1;
    const int shift_a_hi = bpp2 ? 5 : 4, shift_a_lo = bpp2 ? 1 : 0;
    auto wrapx = [&](int v) { return v < 0 ? v + nx : v >= nx ? v - nx : v; };
    auto wrapy = [&](int v) { return v < 0 ? v + ny : v >= ny ? v - ny : v; };

    // The pixels in cells between four word centres share those four words: walk the cells (the
    // first row and column start half a word before the image), then the pixels in each, so no
    // pixel divides or wraps
    auto cells = [&](int wy_first, int wy_end) {
    for (int wy0 = wy_first; wy0 < wy_end; ++wy0) {
        const int y0 = wy0 * bh + cy;
        if (y0 >= h) break;
        const std::size_t r0 = std::size_t(wrapy(wy0)) * nx, r1 = std::size_t(wrapy(wy0 + 1)) * nx;
        for (int wx0 = -1; wx0 < nx; ++wx0) {
            const int x0 = wx0 * bw + cx;
            if (x0 >= w) break;
            const int c0 = wrapx(wx0), c1 = wrapx(wx0 + 1);
            const std::array<int, 8>&P = col[r0 + c0], &Q = col[r0 + c1], &R = col[r1 + c0], &S = col[r1 + c1];
            for (int fy = 0; fy < bh; ++fy) {
                const int y = y0 + fy;
                if (y < 0) continue;
                if (y >= h) break;
                // along the row the upscaled colour is linear in x: v = bw*left + fx*(right - left)
                const int fx0 = x0 < 0 ? -x0 : 0, fx1 = std::min(bw, w - x0);
                int v[8], d[8];
                for (int i = 0; i < 8; ++i) {
                    const int left = (bh - fy) * P[i] + fy * R[i], right = (bh - fy) * Q[i] + fy * S[i];
                    d[i] = right - left;
                    v[i] = bw * left + fx0 * d[i];
                }
                for (int fx = fx0; fx < fx1; ++fx) {
                    const int x = x0 + fx;
                    int u[8];
                    for (int i = 0; i < 8; ++i) {
                        u[i] = (i & 3) == 3 ? (v[i] >> shift_a_hi) + (v[i] >> shift_a_lo) : (v[i] >> shift_rgb_hi) + (v[i] >> shift_rgb_lo);
                        v[i] += d[i];
                    }

                    const std::size_t pi = std::size_t(y) * pw + x;
                    int mv;
                    bool pt = false;
                    if (!bpp2) {
                        mv = mod[pi];
                        pt = punch[pi];
                    } else if (imode[pi] == 0 || mod[pi] != 0xFF) {
                        mv = kRep[mod[pi]];
                    } else if (imode[pi] == 1) {
                        mv = (rep_at(x, y - 1) + rep_at(x, y + 1) + rep_at(x - 1, y) + rep_at(x + 1, y) + 2) / 4;
                    } else if (imode[pi] == 2) {
                        mv = (rep_at(x - 1, y) + rep_at(x + 1, y) + 1) / 2;
                    } else {
                        mv = (rep_at(x, y - 1) + rep_at(x, y + 1) + 1) / 2;
                    }
                    std::uint8_t* o = rgba + (std::size_t(y) * w + x) * 4;
                    for (int i = 0; i < 4; ++i) o[i] = std::uint8_t((u[i] * (8 - mv) + u[i + 4] * mv) / 8);
                    if (pt) o[3] = 0;
                }
            }
        }
    }
    };  // cells

    // Large images: rows of cells on several threads (each row writes its own pixel rows)
    const int threads = std::size_t(w) * h >= kThreadedPixels ? kThreads : 1;
    if (threads == 1) {
        cells(-1, ny);
        return;
    }
    std::vector<std::thread> pool;
    const int rows = ny + 1, per = (rows + threads - 1) / threads;
    for (int t = 1; t < threads; ++t) {
        const int first = -1 + t * per;
        if (first < ny) pool.emplace_back(cells, first, std::min(ny, first + per));
    }
    cells(-1, std::min(ny, -1 + per));
    for (auto& t : pool) t.join();
}

}  // namespace lcs::ios::pvrtc
