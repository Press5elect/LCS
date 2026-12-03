#!/usr/bin/env python3
# PS5_GTALCS - the DualSense button glyphs the title shows in place of the game's own controller
# icons (an Android pad's A/B/X/Y, Back and Start).
#
#   tools/make-glyphs.py [PREVIEW_DIR]   -> src/game/glyphs.inc (PNG files as byte arrays)
#
# Drawn here from plain shapes (circles, lines, a triangle, a square, rounded boxes) and DejaVu Sans
# Bold for the labels: nothing is taken from the game or from anyone's artwork. Each glyph is a dark
# disc or pill with a light rim and a white symbol, 256 pixels high (sharp at 2160p).
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.

import io
import math
import os
import sys

from PIL import Image, ImageDraw, ImageFont

S = 256            # glyph height
SS = 4             # supersampling
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
FILL = (24, 24, 28, 225)
RIM = (235, 235, 240, 255)
INK = (250, 250, 250, 255)


def canvas(width=S):
    img = Image.new("RGBA", (width * SS, S * SS), (0, 0, 0, 0))
    return img, ImageDraw.Draw(img)


def finish(img):
    return img.resize((img.width // SS, img.height // SS), Image.LANCZOS)


def disc(d, w=S):
    k = SS
    d.ellipse([6 * k, 6 * k, (w - 6) * k, (S - 6) * k], fill=FILL, outline=RIM, width=8 * k)


def pill(d, w):
    k = SS
    d.rounded_rectangle([6 * k, 30 * k, (w - 6) * k, (S - 30) * k], radius=(S - 60) // 2 * k,
                        fill=FILL, outline=RIM, width=8 * k)


def label(d, text, w=S, size=110):
    font = ImageFont.truetype(FONT, size * SS)
    box = d.textbbox((0, 0), text, font=font)
    x = (w * SS - (box[2] - box[0])) / 2 - box[0]
    y = (S * SS - (box[3] - box[1])) / 2 - box[1]
    d.text((x, y), text, font=font, fill=INK)


def face(symbol):
    img, d = canvas()
    disc(d)
    k, c, r, t = SS, S / 2 * SS, 62 * SS, 14 * SS
    if symbol == "cross":
        a = r * 0.78
        d.line([c - a, c - a, c + a, c + a], fill=INK, width=t)
        d.line([c - a, c + a, c + a, c - a], fill=INK, width=t)
    elif symbol == "circle":
        d.ellipse([c - r * 0.82, c - r * 0.82, c + r * 0.82, c + r * 0.82], outline=INK, width=t)
    elif symbol == "square":
        a = r * 0.7
        d.rectangle([c - a, c - a, c + a, c + a], outline=INK, width=t)
    elif symbol == "triangle":
        a = r * 0.95
        pts = [(c + a * math.sin(math.radians(ang)), c + 8 * k - a * math.cos(math.radians(ang)))
               for ang in (0, 120, 240)]
        d.line(pts + [pts[0], pts[1]], fill=INK, width=t, joint="curve")
    return finish(img)


def shoulder(text):
    img, d = canvas()
    disc(d)
    label(d, text, size=100)
    return finish(img)


def stick(text):
    img, d = canvas()
    disc(d)
    k, c = SS, S / 2 * SS
    d.ellipse([c - 70 * k, c - 70 * k, c + 70 * k, c + 70 * k], outline=INK, width=6 * k)
    label(d, text, size=92)
    return finish(img)


def dpad(direction):
    img, d = canvas()
    disc(d)
    k, c = SS, S / 2 * SS
    arm, half = 78 * k, 26 * k
    # the cross outline, the pressed arm filled
    d.rectangle([c - half, c - arm, c + half, c + arm], outline=INK, width=6 * k)
    d.rectangle([c - arm, c - half, c + arm, c + half], outline=INK, width=6 * k)
    d.rectangle([c - half + 6 * k, c - half + 6 * k, c + half - 6 * k, c + half - 6 * k], fill=FILL)
    box = {"up": [c - half, c - arm, c + half, c - half], "down": [c - half, c + half, c + half, c + arm],
           "left": [c - arm, c - half, c - half, c + half], "right": [c + half, c - half, c + arm, c + half]}
    d.rectangle(box[direction], fill=INK)
    return finish(img)


def options():
    # The OPTIONS button: three short lines, as on the pad
    img, d = canvas()
    disc(d)
    k, c = SS, S / 2 * SS
    for dy in (-34, 0, 34):
        d.line([c - 50 * k, c + dy * k, c + 50 * k, c + dy * k], fill=INK, width=14 * k)
    return finish(img)


def touchpad():
    img, d = canvas()
    disc(d)
    k, c = SS, S / 2 * SS
    d.rounded_rectangle([c - 80 * k, c - 46 * k, c + 80 * k, c + 46 * k], radius=18 * k, outline=INK,
                        width=12 * k)
    return finish(img)


# The game's names (Touchscreen::Initialize, GetSpriteForString) -> the glyph that replaces each.
# The pad maps Cross to the game's A, Circle to B, Square to X, Triangle to Y, OPTIONS to Start and
# the touch pad's click to Back (ps5/src/main_ps5.cpp).
GLYPHS = {
    "AButton": lambda: face("cross"), "BButton": lambda: face("circle"),
    "XButton": lambda: face("square"), "YButton": lambda: face("triangle"),
    "AButtonLarge": lambda: face("cross"), "BButtonLarge": lambda: face("circle"),
    "XButtonLarge": lambda: face("square"), "YButtonLarge": lambda: face("triangle"),
    "L1": lambda: shoulder("L1"), "L2": lambda: shoulder("L2"),
    "R1": lambda: shoulder("R1"), "R2": lambda: shoulder("R2"),
    "LeftStick": lambda: stick("L"), "RightStick": lambda: stick("R"),
    "DUp": lambda: dpad("up"), "DDown": lambda: dpad("down"),
    "DLeft": lambda: dpad("left"), "DRight": lambda: dpad("right"),
    "Start": options, "Back": touchpad,
}


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    preview = sys.argv[1] if len(sys.argv) > 1 else None
    out = ["// Generated by tools/make-glyphs.py: the DualSense glyphs (PNG). Do not edit.", ""]
    names = []
    for i, (name, make) in enumerate(GLYPHS.items()):
        img = make()
        buf = io.BytesIO()
        img.save(buf, "PNG", optimize=True)
        data = buf.getvalue()
        if preview:
            os.makedirs(preview, exist_ok=True)
            img.save(os.path.join(preview, f"{name}.png"))
        out.append(f"static const unsigned char kGlyph{i}[] = {{")
        for j in range(0, len(data), 20):
            out.append("    " + ", ".join(str(b) for b in data[j:j + 20]) + ",")
        out.append("};")
        names.append((name, i, len(data)))
    out.append("static const struct { const char* name; const unsigned char* png; unsigned size; } kGlyphs[] = {")
    for name, i, n in names:
        out.append(f'    {{"{name}", kGlyph{i}, {n}u}},')
    out.append("};")
    with open(os.path.join(root, "src", "game", "glyphs.inc"), "w") as f:
        f.write("\n".join(out) + "\n")
    print(f"{len(names)} glyphs -> src/game/glyphs.inc")


if __name__ == "__main__":
    main()
