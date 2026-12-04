// PS5_GTALCS - the status screen (see status_screen.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/status_screen.h"

#include "core/gfx.h"

#include <cctype>
#include <cstring>

namespace lcs::status {

namespace {

// 5x7 glyphs, rows top to bottom
struct Glyph { char c; const char* rows[7]; };
const Glyph kFont[] = {
    {'A', {".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"}},
    {'B', {"####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."}},
    {'C', {".###.", "#...#", "#....", "#....", "#....", "#...#", ".###."}},
    {'D', {"####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."}},
    {'E', {"#####", "#....", "#....", "####.", "#....", "#....", "#####"}},
    {'F', {"#####", "#....", "#....", "####.", "#....", "#....", "#...."}},
    {'G', {".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".####"}},
    {'H', {"#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"}},
    {'I', {".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."}},
    {'J', {"..###", "...#.", "...#.", "...#.", "...#.", "#..#.", ".##.."}},
    {'K', {"#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"}},
    {'L', {"#....", "#....", "#....", "#....", "#....", "#....", "#####"}},
    {'M', {"#...#", "##.##", "#.#.#", "#.#.#", "#...#", "#...#", "#...#"}},
    {'N', {"#...#", "#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#"}},
    {'O', {".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."}},
    {'P', {"####.", "#...#", "#...#", "####.", "#....", "#....", "#...."}},
    {'Q', {".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"}},
    {'R', {"####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"}},
    {'S', {".####", "#....", "#....", ".###.", "....#", "....#", "####."}},
    {'T', {"#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."}},
    {'U', {"#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."}},
    {'V', {"#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."}},
    {'W', {"#...#", "#...#", "#...#", "#.#.#", "#.#.#", "#.#.#", ".#.#."}},
    {'X', {"#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"}},
    {'Y', {"#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."}},
    {'Z', {"#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"}},
    {'0', {".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###."}},
    {'1', {"..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."}},
    {'2', {".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"}},
    {'3', {"####.", "....#", "....#", ".###.", "....#", "....#", "####."}},
    {'4', {"...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."}},
    {'5', {"#####", "#....", "####.", "....#", "....#", "#...#", ".###."}},
    {'6', {"..##.", ".#...", "#....", "####.", "#...#", "#...#", ".###."}},
    {'7', {"#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..."}},
    {'8', {".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."}},
    {'9', {".###.", "#...#", "#...#", ".####", "....#", "...#.", ".##.."}},
    {'%', {"##..#", "##..#", "...#.", "..#..", ".#...", "#..##", "#..##"}},
    {'/', {"....#", "....#", "...#.", "..#..", ".#...", "#....", "#...."}},
    {'.', {".....", ".....", ".....", ".....", ".....", ".##..", ".##.."}},
    {',', {".....", ".....", ".....", ".....", ".##..", "..#..", ".#..."}},
    {':', {".....", ".##..", ".##..", ".....", ".##..", ".##..", "....."}},
    {'-', {".....", ".....", ".....", "#####", ".....", ".....", "....."}},
    {'_', {".....", ".....", ".....", ".....", ".....", ".....", "#####"}},
    {'(', {"...#.", "..#..", ".#...", ".#...", ".#...", "..#..", "...#."}},
    {')', {".#...", "..#..", "...#.", "...#.", "...#.", "..#..", ".#..."}},
    {'\'', {"..#..", "..#..", ".#...", ".....", ".....", ".....", "....."}},
};

const Glyph* glyph(char c) {
    c = char(std::toupper(static_cast<unsigned char>(c)));
    for (const Glyph& g : kFont)
        if (g.c == c) return &g;
    return nullptr;
}

using ClearColorFn = void (*)(float, float, float, float);
using ClearFn = void (*)(unsigned);
using ScissorFn = void (*)(int, int, int, int);
using EnableFn = void (*)(unsigned);
using ViewportFn = void (*)(int, int, int, int);
constexpr unsigned kColorBufferBit = 0x4000, kScissorTest = 0x0C11;

struct Gl {
    ClearColorFn clear_color = nullptr;
    ClearFn clear = nullptr;
    ScissorFn scissor = nullptr;
    EnableFn enable = nullptr, disable = nullptr;
    ViewportFn viewport = nullptr;
    bool ok = false;
};

const Gl& gl() {
    static Gl g = [] {
        Gl r;
        r.clear_color = reinterpret_cast<ClearColorFn>(gfx::get_proc("glClearColor"));
        r.clear = reinterpret_cast<ClearFn>(gfx::get_proc("glClear"));
        r.scissor = reinterpret_cast<ScissorFn>(gfx::get_proc("glScissor"));
        r.enable = reinterpret_cast<EnableFn>(gfx::get_proc("glEnable"));
        r.disable = reinterpret_cast<EnableFn>(gfx::get_proc("glDisable"));
        r.viewport = reinterpret_cast<ViewportFn>(gfx::get_proc("glViewport"));
        r.ok = r.clear_color && r.clear && r.scissor && r.enable && r.disable && r.viewport;
        return r;
    }();
    return g;
}

int g_h = 0;  // the framebuffer's height (GL's y runs up)

// A filled rectangle, top-left origin
void rect(int x, int y, int w, int h, float r, float g, float b) {
    if (w <= 0 || h <= 0) return;
    gl().scissor(x, g_h - y - h, w, h);
    gl().clear_color(r, g, b, 1.0f);
    gl().clear(kColorBufferBit);
}

int text_width(const std::string& s, int px) { return s.empty() ? 0 : int(s.size()) * 6 * px - px; }

// One line of text, centred on cx, top at y; px = the size of one font pixel
void text(const std::string& s, int cx, int y, int px, float r, float g, float b) {
    int x = cx - text_width(s, px) / 2;
    for (char c : s) {
        if (const Glyph* gl = glyph(c)) {
            for (int row = 0; row < 7; ++row) {
                const char* bits = gl->rows[row];
                for (int col = 0; col < 5;) {  // horizontal runs as one rectangle each
                    if (bits[col] != '#') {
                        ++col;
                        continue;
                    }
                    int end = col;
                    while (end < 5 && bits[end] == '#') ++end;
                    rect(x + col * px, y + row * px, (end - col) * px, px, r, g, b);
                    col = end;
                }
            }
        }
        x += 6 * px;
    }
}

}  // namespace

void show(const std::string& title, double progress, const std::vector<std::string>& lines) {
    if (!gl().ok) return;
    const int w = gfx::width(), h = gfx::height();
    g_h = h;
    gl().viewport(0, 0, w, h);
    gl().disable(kScissorTest);
    gl().clear_color(0.07f, 0.07f, 0.07f, 1.0f);
    gl().clear(kColorBufferBit);
    gl().enable(kScissorTest);

    const int px = h / 180 > 0 ? h / 180 : 1;  // 6 at 1080p, 12 at 2160p
    int big = px * 2;
    while (big > px && text_width(title, big) > w * 9 / 10) --big;
    int small = px;
    for (const auto& l : lines)
        while (small > 1 && text_width(l, small) > w * 9 / 10) --small;
    const int cx = w / 2;
    int y = h * 30 / 100;
    text(title, cx, y, big, 1.0f, 1.0f, 1.0f);
    y += 7 * big + 10 * px;
    if (progress >= 0) {
        if (progress > 1) progress = 1;
        const int bw = w * 6 / 10, bh = 5 * px, bx = (w - bw) / 2, border = px > 2 ? px / 2 : 1;
        rect(bx, y, bw, bh, 0.45f, 0.45f, 0.45f);
        rect(bx + border, y + border, bw - 2 * border, bh - 2 * border, 0.12f, 0.12f, 0.12f);
        rect(bx + border, y + border, int((bw - 2 * border) * progress), bh - 2 * border, 0.78f, 0.08f, 0.08f);
        y += bh + 8 * px;
    }
    for (const auto& l : lines) {
        text(l, cx, y, small, 0.85f, 0.85f, 0.85f);
        y += 7 * small + 5 * small;
    }
    gl().disable(kScissorTest);
    gfx::present();
}

}  // namespace lcs::status
