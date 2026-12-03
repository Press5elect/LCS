// PS5_GTALCS - PVRTC1 decoding (4 and 2 bits per pixel), following PowerVR's definition of the
// format: each 64-bit word holds a modulation word (low 32 bits) and two colours (high 32 bits);
// colours A and B live at the centres of the words and are bilinearly upscaled over the image
// (wrapping at the edges); each pixel blends its upscaled A and B by its modulation value.
// Words are stored in Morton order. Images are powers of two; small ones are padded to 2x2 words.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/pvrtc.h"

#include <algorithm>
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

    const int cx = bw / 2, cy = bh / 2;  // the colours sit at the words' centres
    const int shift_rgb_hi = bpp2 ? 7 : 6, shift_rgb_lo = bpp2 ? 2 : 1;
    const int shift_a_hi = bpp2 ? 5 : 4, shift_a_lo = bpp2 ? 1 : 0;

    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            // the four words around the pixel and its position between their centres
            int px = x - cx, py = y - cy;
            int wx0 = (px >= 0 ? px / bw : (px - bw + 1) / bw), wy0 = (py >= 0 ? py / bh : (py - bh + 1) / bh);
            int fx = px - wx0 * bw, fy = py - wy0 * bh;
            int wx1 = wx0 + 1, wy1 = wy0 + 1;
            auto wrapx = [&](int v) { return (v % nx + nx) % nx; };
            auto wrapy = [&](int v) { return (v % ny + ny) % ny; };
            std::size_t p = std::size_t(wrapy(wy0)) * nx + wrapx(wx0), q = std::size_t(wrapy(wy0)) * nx + wrapx(wx1);
            std::size_t r = std::size_t(wrapy(wy1)) * nx + wrapx(wx0), s = std::size_t(wrapy(wy1)) * nx + wrapx(wx1);
            int w00 = (bw - fx) * (bh - fy), w10 = fx * (bh - fy), w01 = (bw - fx) * fy, w11 = fx * fy;
            auto up = [&](const std::vector<C4>& col, int C4::*ch) {
                return w00 * (col[p].*ch) + w10 * (col[q].*ch) + w01 * (col[r].*ch) + w11 * (col[s].*ch);
            };
            auto ex_rgb = [&](int v) { return (v >> shift_rgb_hi) + (v >> shift_rgb_lo); };
            auto ex_a = [&](int v) { return (v >> shift_a_hi) + (v >> shift_a_lo); };
            int ua[4] = {ex_rgb(up(ca, &C4::r)), ex_rgb(up(ca, &C4::g)), ex_rgb(up(ca, &C4::b)), ex_a(up(ca, &C4::a))};
            int ub[4] = {ex_rgb(up(cb, &C4::r)), ex_rgb(up(cb, &C4::g)), ex_rgb(up(cb, &C4::b)), ex_a(up(cb, &C4::a))};

            std::size_t pi = std::size_t(y) * pw + x;
            int mv;
            bool pt = false;
            if (!bpp2) {
                mv = mod[pi];
                pt = punch[pi];
            } else if (imode[pi] == 0) {
                mv = kRep[mod[pi]];
            } else if (mod[pi] != 0xFF) {
                mv = kRep[mod[pi]];
            } else if (imode[pi] == 1) {
                mv = (rep_at(x, y - 1) + rep_at(x, y + 1) + rep_at(x - 1, y) + rep_at(x + 1, y) + 2) / 4;
            } else if (imode[pi] == 2) {
                mv = (rep_at(x - 1, y) + rep_at(x + 1, y) + 1) / 2;
            } else {
                mv = (rep_at(x, y - 1) + rep_at(x, y + 1) + 1) / 2;
            }
            std::uint8_t* o = rgba + (std::size_t(y) * w + x) * 4;
            for (int i = 0; i < 4; ++i) o[i] = std::uint8_t((ua[i] * (8 - mv) + ub[i] * mv) / 8);
            if (pt) o[3] = 0;
        }
}

}  // namespace lcs::ios::pvrtc
