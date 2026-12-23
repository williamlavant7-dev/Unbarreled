#!/usr/bin/env python3
"""Bakes the controller pictures for DKCR's Controller Selection (runtime/nvn/pad_art.h).

The game shows each player's Switch controller there, a copy per control scheme with the controls it uses lit (one
atlas), and a bigger one with lines to its controls on the Details page (two more). texpatch.c draws ours into their
free space and points each picture at the one for the controller that player is on. The sources are art/controllers/{xbox360,xbox_series,dualsense,keyboard_mouse}.png:
our own artwork, white shells, transparent backgrounds, the controllers at one scale (the keyboard and mouse is fitted
on its own). This script fits them to the size of the Details page's picture (texpatch.c shrinks them for the other) with a black outline like the game's and writes
them as C arrays, so the game needs no image reader. The lit controls are drawn by texpatch.c. Run it after changing
the artwork; it needs Pillow, NumPy and SciPy.

    python3 tools/dkcr_pad_art.py
"""
import os

import numpy as np
from PIL import Image
from scipy import ndimage

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
NAMES = ["xbox360", "xbox_series", "dualsense"]  # (the order of k_pad_art)
SOLO = ["keyboard_mouse"]  # (after them, at its own scale)
W, H, SS = 454, 321, 4  # the Details page's picture's size; drawn at 4x, then shrunk
K = 2.34  # (Tropical Freeze's layout, tools/tf_pad_art.py, this much bigger: texpatch.c's part positions are in it)
FIT_W, FIT_H = 186 * K, 112 * K  # the controller itself, outline left out
OUTLINE, INK = 3.6, (12, 12, 14)  # how far the black outline reaches out from the controller, in pixels


def load(name):
    a = Image.open(os.path.join(ROOT, "art", "controllers", name + ".png")).convert("RGBA")
    return a.crop(a.getbbox())


def bake(img, scale):
    w, h = round(img.width * scale * SS), round(img.height * scale * SS)
    big = np.zeros((H * SS, W * SS, 4), np.float32)
    x0, y0 = (W * SS - w) // 2, (H * SS - h) // 2
    big[y0:y0 + h, x0:x0 + w] = np.asarray(img.resize((w, h), Image.LANCZOS)).astype(np.float32)
    inside = big[..., 3] > 128
    dist = ndimage.distance_transform_edt(~inside) / SS  # (pixels out from the controller)
    out = np.zeros_like(big)
    cov = np.clip((OUTLINE - dist) * SS / 1.5, 0, 1)[..., None]
    out[..., :3] = np.array(INK, np.float32) * cov
    out[..., 3:] = 255 * cov
    a = big[..., 3:] / 255
    out[..., :3] = out[..., :3] * (1 - a) + big[..., :3] * a  # the controller on top
    out[..., 3:] = out[..., 3:] * (1 - a) + 255 * a
    # shrink: average the samples, colours weighted by coverage
    out = out.reshape(H, SS, W, SS, 4).astype(np.float64)
    al = out[..., 3].mean(axis=(1, 3))
    rgb = (out[..., :3] * out[..., 3:]).sum(axis=(1, 3)) / np.maximum(out[..., 3].sum(axis=(1, 3)), 1e-6)[..., None]
    return np.dstack([rgb, al]).round().clip(0, 255).astype(np.uint8)


def main():
    imgs = [load(n) for n in NAMES]
    # one scale for all, so they keep their sizes next to each other
    scale = min(min(FIT_W / i.width, FIT_H / i.height) for i in imgs)
    scales = [scale] * len(imgs)
    for n in SOLO:
        i = load(n)
        imgs.append(i), scales.append(min(FIT_W / i.width, FIT_H / i.height))
    lines = ["// Made by tools/dkcr_pad_art.py from art/controllers/*.png - do not edit.",
             "// Controller Selection pictures (texpatch.c): %dx%d RGBA, top row first, one 0xAABBGGRR per pixel." % (W, H),
             "#pragma once", "#include <stdint.h>", "",
             "enum { PAD_ART_W = %d, PAD_ART_H = %d, PAD_ART_X360 = 0, PAD_ART_XBOX = 1, PAD_ART_DUALSENSE = 2, PAD_ART_KEYBOARD = 3 };" % (W, H),
             "#define PAD_ART_K %gf  // (Tropical Freeze's 208x132 layout, centred, this much bigger)" % K,
             "static const uint32_t k_pad_art[%d][%d] = {" % (len(imgs), W * H)]
    for name, img, sc in zip(NAMES + SOLO, imgs, scales):
        px = bake(img, sc).astype(np.uint32)
        v = (px[..., 3] << 24 | px[..., 2] << 16 | px[..., 1] << 8 | px[..., 0]).ravel()
        lines.append("    {  // " + name)
        for i in range(0, len(v), 16):
            lines.append("        " + ",".join("0x%x" % x if x else "0" for x in v[i:i + 16]) + ",")
        lines.append("    },")
        if os.path.isdir(os.path.join(ROOT, "build")):
            Image.fromarray(px.astype(np.uint8), "RGBA").save(os.path.join(ROOT, "build", "pad_art_" + name + ".png"))
    lines.append("};")
    with open(os.path.join(ROOT, "runtime", "nvn", "pad_art.h"), "w", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("wrote runtime/nvn/pad_art.h (scale %.3f)" % scale)


if __name__ == "__main__":
    main()
