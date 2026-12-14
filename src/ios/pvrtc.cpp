// PS5_GTALCS - PVRTC1 decoding (4 and 2 bits per pixel), following PowerVR's definition of the
// format: each 64-bit word holds a modulation word (low 32 bits) and two colours (high 32 bits);
// colours A and B live at the centres of the words and are bilinearly upscaled over the image
// (wrapping at the edges); each pixel blends its upscaled A and B by its modulation value.
// Words are stored in Morton order. Images are powers of two; small ones are padded to 2x2 words.
//
// The image is walked in cells: the pixels between four word centres share those four words'
// colours, and each quarter of a cell lies in one of the four words, so a pixel's modulation is
// read straight from its word. Large images are split into rows of cells over a few threads that
// stay up for the title's life.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/thread_hook.h"
#include "ios/pvrtc.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace lcs::ios::pvrtc {

namespace {

using Col = std::array<int, 8>;  // a word's colours A (r g b a) and B (r g b a) at reduced precision

void color_a(std::uint32_t cd, int* o) {  // the low 16 bits of the colour word (bit 0 is the mode)
    if (cd & 0x8000) {
        o[0] = int((cd & 0x7c00) >> 10), o[1] = int((cd & 0x3e0) >> 5), o[2] = int((cd & 0x1e) | ((cd & 0x1e) >> 4)), o[3] = 0xf;
        return;
    }
    o[0] = int(((cd & 0xf00) >> 7) | ((cd & 0xf00) >> 11)), o[1] = int(((cd & 0xf0) >> 3) | ((cd & 0xf0) >> 7));
    o[2] = int(((cd & 0xe) << 1) | ((cd & 0xe) >> 2)), o[3] = int((cd & 0x7000) >> 11);
}
void color_b(std::uint32_t cd, int* o) {  // the high 16 bits
    if (cd & 0x80000000u) {
        o[0] = int((cd & 0x7c000000) >> 26), o[1] = int((cd & 0x3e00000) >> 21), o[2] = int((cd & 0x1f0000) >> 16), o[3] = 0xf;
        return;
    }
    o[0] = int(((cd & 0xf000000) >> 23) | ((cd & 0xf000000) >> 27)), o[1] = int(((cd & 0xf00000) >> 19) | ((cd & 0xf00000) >> 23));
    o[2] = int(((cd & 0xf0000) >> 15) | ((cd & 0xf0000) >> 19)), o[3] = int((cd & 0x70000000) >> 27);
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

std::uint32_t le32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
}

constexpr int kRep[4] = {0, 3, 5, 8};

// (Only used inside this file, so no calling convention depends on AVX being on: the console has it,
// a PC build without -march just runs the same code in two halves)
#pragma GCC diagnostic ignored "-Wpsabi"  // (clang reads the GCC form too)
// Eight lanes for a word pair's colours (A r g b a, B r g b a), four for one pixel
typedef int I8 __attribute__((vector_size(32)));
typedef int I4 __attribute__((vector_size(16)));
typedef std::uint8_t U4 __attribute__((vector_size(4)));
I8 load8(const std::array<int, 8>& c) {
    I8 v;
    std::memcpy(&v, c.data(), sizeof v);
    return v;
}
// 4bpp colours to 8 bits: (v >> hi) + (v >> lo), RGB from 5 bits, alpha from 4
constexpr I8 kHi4 = {6, 6, 6, 4, 6, 6, 6, 4}, kLo4 = {1, 1, 1, 0, 1, 1, 1, 0};
// 4bpp modulation by (mode << 2 | stored value): the weight of B in eighths; in punch-through mode
// (mode 1) value 2 also makes the pixel transparent
constexpr int kMod4[8] = {0, 3, 5, 8, 0, 4, 4, 8};

// Images of at least 128x128 are decoded on 4 threads (the console's game threads mostly sleep)
constexpr std::size_t kThreadedPixels = 128 * 128;
constexpr int kThreads = 4;

// Helper threads that stay up: run(n, fn) calls fn(0..n-1), part 0 on the caller
class Pool {
public:
    void run(int n, const std::function<void(int)>& fn) {
        std::unique_lock lk(mu_);
        start(n - 1);
        fn_ = &fn;
        next_ = 1;
        parts_ = n;
        left_ = n - 1;
        ++gen_;
        cv_.notify_all();
        lk.unlock();
        fn(0);
        lk.lock();
        done_.wait(lk, [&] { return left_ == 0; });
        fn_ = nullptr;
    }

private:
    void start(int want) {
        while (int(threads_.size()) < want)
            threads_.emplace_back([this] {
                threads::started();
                unsigned seen = 0;
                std::unique_lock lk(mu_);
                for (;;) {
                    cv_.wait(lk, [&] { return gen_ != seen && next_ < parts_; });
                    seen = gen_;
                    while (next_ < parts_) {
                        const int part = next_++;
                        const auto* fn = fn_;
                        lk.unlock();
                        (*fn)(part);
                        lk.lock();
                        if (--left_ == 0) done_.notify_one();
                    }
                }
            });
    }
    std::mutex mu_;
    std::condition_variable cv_, done_;
    std::vector<std::thread> threads_;
    const std::function<void(int)>* fn_ = nullptr;
    unsigned gen_ = 0;
    int next_ = 0, parts_ = 0, left_ = 0;
};

Pool& pool() {
    static Pool* p = new Pool;  // never destroyed: its threads live as long as the title
    return *p;
}
std::mutex g_pool_user;  // one image at a time on the pool; others decode on their own thread

// rows of cells [first, end) of an image split over threads; one thread when small or busy
void split_rows(std::size_t pixels, int ny, const std::function<void(int, int)>& rows) {
    std::unique_lock busy(g_pool_user, std::defer_lock);
    if (pixels < kThreadedPixels || !busy.try_lock()) {
        rows(-1, ny);
        return;
    }
    const int total = ny + 1, per = (total + kThreads - 1) / kThreads;
    const int parts = (total + per - 1) / per;
    pool().run(parts, [&](int t) {
        const int first = -1 + t * per;
        rows(first, std::min(ny, first + per));
    });
}

// ---- 4 bits per pixel ------------------------------------------------------------------------------

void decode4(const std::uint8_t* data, int w, int h, std::uint8_t* rgba) {
    const int pw = std::max(w, 8), ph = std::max(h, 8);
    const int nx = pw / 4, ny = ph / 4;
    thread_local std::vector<Col> col;
    thread_local std::vector<std::uint32_t> mw;  // modulation words
    thread_local std::vector<std::uint8_t> mf;   // their mode (1: punch-through)
    col.resize(std::size_t(nx) * ny);
    mw.resize(col.size());
    mf.resize(col.size());
    for (int by = 0; by < ny; ++by)
        for (int bx = 0; bx < nx; ++bx) {
            const std::uint8_t* wp = data + std::size_t(twiddle(std::uint32_t(nx), std::uint32_t(ny), std::uint32_t(bx), std::uint32_t(by))) * 8;
            const std::uint32_t cd = le32(wp + 4);
            const std::size_t wi = std::size_t(by) * nx + bx;
            color_a(cd, col[wi].data());
            color_b(cd, col[wi].data() + 4);
            mw[wi] = le32(wp);
            mf[wi] = std::uint8_t(cd & 1);
        }
    const Col* colp = col.data();
    const std::uint32_t* mwp = mw.data();
    const std::uint8_t* mfp = mf.data();

    auto rows = [=](int wy_first, int wy_end) {
        for (int wy0 = wy_first; wy0 < wy_end; ++wy0) {
            const int y0 = wy0 * 4 + 2;
            if (y0 >= h) break;
            const int ry0 = wy0 < 0 ? wy0 + ny : wy0, ry1 = wy0 + 1 >= ny ? wy0 + 1 - ny : wy0 + 1;
            const std::size_t r0 = std::size_t(ry0) * nx, r1 = std::size_t(ry1) * nx;
            for (int wx0 = -1; wx0 < nx; ++wx0) {
                const int x0 = wx0 * 4 + 2;
                if (x0 >= w) break;
                const int c0 = wx0 < 0 ? wx0 + nx : wx0, c1 = wx0 + 1 >= nx ? wx0 + 1 - nx : wx0 + 1;
                const std::size_t wi[4] = {r0 + c0, r0 + c1, r1 + c0, r1 + c1};  // P Q R S
                const Col &P = colp[wi[0]], &Q = colp[wi[1]], &R = colp[wi[2]], &S = colp[wi[3]];
                const int fx0 = x0 < 0 ? -x0 : 0, fx1 = std::min(4, w - x0);
                for (int fy = 0; fy < 4; ++fy) {
                    const int y = y0 + fy;
                    if (y < 0) continue;
                    if (y >= h) break;
                    // the row's quarter of the cell: words P/Q above the centre line, R/S below
                    const int wl = fy < 2 ? 0 : 2;
                    const int yy = (2 + fy) & 3;  // the row inside those words
                    const std::uint32_t mrow[2] = {(mwp[wi[wl]] >> (8 * yy)) & 0xff, (mwp[wi[wl + 1]] >> (8 * yy)) & 0xff};
                    const int mode[2] = {mfp[wi[wl]] << 2, mfp[wi[wl + 1]] << 2};
                    // along the row the upscaled colour is linear in x: v = 4*left + fx*(right - left)
                    const I8 left = (4 - fy) * load8(P) + fy * load8(R), right = (4 - fy) * load8(Q) + fy * load8(S);
                    const I8 d = right - left;
                    I8 v = 4 * left + fx0 * d;
                    std::uint8_t* o = rgba + (std::size_t(y) * w + std::size_t(x0 + fx0)) * 4;
                    for (int fx = fx0; fx < fx1; ++fx, o += 4) {
                        const int side = fx < 2 ? 0 : 1;  // the left or right word
                        const int xx = (2 + fx) & 3;
                        const int val = int((mrow[side] >> (2 * xx)) & 3);
                        const int mv = kMod4[mode[side] | val];
                        const I8 u = (v >> kHi4) + (v >> kLo4);  // to 8 bits: RGB from 5, alpha from 4
                        v += d;
                        const I4 a = __builtin_shufflevector(u, u, 0, 1, 2, 3), b = __builtin_shufflevector(u, u, 4, 5, 6, 7);
                        const U4 px = __builtin_convertvector((a * (8 - mv) + b * mv) >> 3, U4);
                        std::memcpy(o, &px, 4);
                        if (mode[side] && val == 2) o[3] = 0;
                    }
                }
            }
        }
    };
    split_rows(std::size_t(w) * h, ny, rows);
}

// ---- 2 bits per pixel ------------------------------------------------------------------------------

void decode2(const std::uint8_t* data, int w, int h, std::uint8_t* rgba) {
    const int bw = 8, bh = 4;  // pixels per word
    const int pw = std::max(w, 16), ph = std::max(h, 8);  // padded size
    const int nx = pw / bw, ny = ph / bh;  // words across and down

    std::vector<Col> col(std::size_t(nx) * ny);
    // modulation per pixel: an index into kRep (stored), or 0xFF (to interpolate), with the
    // word's interpolation mode alongside (1 both, 2 horizontal, 3 vertical)
    std::vector<std::uint8_t> mod(std::size_t(pw) * ph), imode(mod.size(), 0);

    for (int by = 0; by < ny; ++by)
        for (int bx = 0; bx < nx; ++bx) {
            const std::uint8_t* wp = data + std::size_t(twiddle(std::uint32_t(nx), std::uint32_t(ny), std::uint32_t(bx), std::uint32_t(by))) * 8;
            std::uint32_t m = le32(wp);
            const std::uint32_t cd = le32(wp + 4);
            const std::size_t wi = std::size_t(by) * nx + bx;
            color_a(cd, col[wi].data());
            color_b(cd, col[wi].data() + 4);
            if (!(cd & 1)) {  // one bit per pixel: 0 or 8
                for (int y = 0; y < bh; ++y)
                    for (int x = 0; x < bw; ++x) {
                        const std::size_t pi = std::size_t(by * bh + y) * pw + std::size_t(bx * bw + x);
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
                    const std::size_t pi = std::size_t(by * bh + y) * pw + std::size_t(bx * bw + x);
                    imode[pi] = im;
                    if (((x ^ y) & 1) == 0) {
                        mod[pi] = std::uint8_t(m & 3);
                        m >>= 2;
                    } else {
                        mod[pi] = 0xFF;
                    }
                }
        }

    auto rep_at = [&](int x, int y) {  // a stored value, wrapping around the image
        x = (x + pw) % pw;
        y = (y + ph) % ph;
        return kRep[mod[std::size_t(y) * pw + x] & 3];
    };
    auto wrapx = [&](int v) { return v < 0 ? v + nx : v >= nx ? v - nx : v; };
    auto wrapy = [&](int v) { return v < 0 ? v + ny : v >= ny ? v - ny : v; };
    const int cx = bw / 2, cy = bh / 2;  // the colours sit at the words' centres

    auto rows = [&](int wy_first, int wy_end) {
        for (int wy0 = wy_first; wy0 < wy_end; ++wy0) {
            const int y0 = wy0 * bh + cy;
            if (y0 >= h) break;
            const std::size_t r0 = std::size_t(wrapy(wy0)) * nx, r1 = std::size_t(wrapy(wy0 + 1)) * nx;
            for (int wx0 = -1; wx0 < nx; ++wx0) {
                const int x0 = wx0 * bw + cx;
                if (x0 >= w) break;
                const int c0 = wrapx(wx0), c1 = wrapx(wx0 + 1);
                const Col &P = col[r0 + c0], &Q = col[r0 + c1], &R = col[r1 + c0], &S = col[r1 + c1];
                for (int fy = 0; fy < bh; ++fy) {
                    const int y = y0 + fy;
                    if (y < 0) continue;
                    if (y >= h) break;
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
                            u[i] = (i & 3) == 3 ? (v[i] >> 5) + (v[i] >> 1) : (v[i] >> 7) + (v[i] >> 2);
                            v[i] += d[i];
                        }
                        const std::size_t pi = std::size_t(y) * pw + x;
                        int mv;
                        if (imode[pi] == 0 || mod[pi] != 0xFF) {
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
                    }
                }
            }
        }
    };
    split_rows(std::size_t(w) * h, ny, rows);
}

}  // namespace

bool is_pvrtc(unsigned f) { return f >= 0x8C00 && f <= 0x8C03; }

static bool two_bpp(unsigned f) { return f == 0x8C01 || f == 0x8C03; }

std::size_t size(unsigned f, int w, int h) {
    if (two_bpp(f)) return std::size_t(std::max(w, 16)) * std::size_t(std::max(h, 8)) / 4;
    return std::size_t(std::max(w, 8)) * std::size_t(std::max(h, 8)) / 2;
}

void decode(unsigned f, const std::uint8_t* data, int w, int h, std::uint8_t* rgba) {
    if (two_bpp(f)) decode2(data, w, h, rgba);
    else decode4(data, w, h, rgba);
}

}  // namespace lcs::ios::pvrtc
