#!/usr/bin/env python3
"""Builds the pixel idle frames from poses/home.png (298x595) by moving its own pixels.

blink.png: irises painted skin-white, a 2 px lid curve drawn over each eye.
sway_a.png / sway_b.png: rows below the knee shifted sideways, 0 px at the knee
and +-12 px at the bottom, so the legs swing without being redrawn.
Run from this folder: python3 pixel_frames.py
"""
import numpy as np
from PIL import Image

src = np.array(Image.open("../poses/home.png").convert("RGBA"))


def blink():
    b = src.copy()
    for x0, y0, x1, y1 in [(143, 89, 157, 98), (172, 82, 190, 93)]:  # iris boxes
        sub = b[y0:y1 + 1, x0:x1 + 1]
        sub[sub[..., :3].mean(2) < 128, :3] = 255

    def lid(x0, x1, ya, yb, dip):
        for x in range(x0, x1 + 1):
            t = (x - x0) / (x1 - x0)
            y = int(round(ya + (yb - ya) * t + dip * 4 * t * (1 - t)))
            b[y:y + 2, x, :3] = 0
            b[y:y + 2, x, 3] = 255

    lid(142, 157, 90, 92, 2.5)
    lid(171, 190, 82, 80, 2.5)
    return b


def sway(shift, knee=380):
    b = src.copy()
    h, w = b.shape[:2]
    for y in range(knee, h):
        d = int(round(shift * ((y - knee) / (h - knee)) ** 1.3))
        b[y] = 0
        if d >= 0:
            b[y, d:] = src[y, :w - d]
        else:
            b[y, :w + d] = src[y, -d:]
    return b


Image.fromarray(blink(), "RGBA").save("pixel/blink.png")
Image.fromarray(sway(-12), "RGBA").save("pixel/sway_a.png")
Image.fromarray(sway(12), "RGBA").save("pixel/sway_b.png")
