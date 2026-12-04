#!/usr/bin/env python3
# PS5_GTALCS - the font of the title's own options panel (src/gfx/options_draw.cpp).
#
#   tools/make-font.py   -> src/gfx/font.inc
#
# Printable ASCII in DejaVu Sans Bold (the DejaVu fonts' licence: free use, including rendering
# text into images), rendered at 48 pixels into one 8-bit coverage atlas, with each character's
# place in the atlas, its offset from the pen and its advance.
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.

import sys
from PIL import Image, ImageDraw, ImageFont

FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
SIZE = 48
W = 1024
PAD = 2

font = ImageFont.truetype(FONT, SIZE)
ascent, descent = font.getmetrics()
chars = [chr(c) for c in range(32, 127)]
boxes = {}
x = y = 0
row_h = 0
for ch in chars:
    l, t, r, b = font.getbbox(ch)
    w, h = max(r - l, 0), max(b - t, 0)
    if x + w + PAD > W:
        x, y = 0, y + row_h + PAD
        row_h = 0
    boxes[ch] = (x, y, w, h, l, t)
    x += w + PAD
    row_h = max(row_h, h)
H = y + row_h + PAD
H = 1 << (H - 1).bit_length()
img = Image.new("L", (W, H), 0)
d = ImageDraw.Draw(img)
for ch in chars:
    x, y, w, h, l, t = boxes[ch]
    if w and h:
        d.text((x - l, y - t), ch, font=font, fill=255)

out = ["// Made by tools/make-font.py: DejaVu Sans Bold, 48 px, printable ASCII. Do not edit.",
       f"constexpr int kFontAtlasW = {W}, kFontAtlasH = {H}, kFontSize = {SIZE}, kFontAscent = {ascent}, kFontDescent = {descent};",
       "// x, y, w, h in the atlas; xoff, yoff from the pen (top of the line); advance",
       "constexpr short kFontGlyphs[95][7] = {"]
for ch in chars:
    x, y, w, h, l, t = boxes[ch]
    adv = round(font.getlength(ch))
    out.append(f"    {{{x}, {y}, {w}, {h}, {l}, {t}, {adv}}},  // {ch!r}")
out.append("};")
data = img.tobytes()
out.append(f"const unsigned char kFontAtlas[{len(data)}] = {{")
for i in range(0, len(data), 32):
    out.append("    " + ",".join(str(v) for v in data[i:i + 32]) + ",")
out.append("};")
open("src/gfx/font.inc", "w").write("\n".join(out) + "\n")
print(f"src/gfx/font.inc: atlas {W}x{H}")
