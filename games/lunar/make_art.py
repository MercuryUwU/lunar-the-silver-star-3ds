#!/usr/bin/env python3
"""Menu art. make_art.py COVER TITLE_FRAME OUT_DIR

COVER: the US box, 512 px wide (libretro-thumbnails, Sega CD, "Lunar - The Silver Star (USA)").
TITLE_FRAME: a 320x224 shot of the logo from the PC test build (frame 660).
Writes icon.png (48x48, the cover's logo above Luna and Alex) and banner.png (256x128,
the title screen's logo cut out, with an outline, depth and a shadow)."""
import sys
import numpy as np
from PIL import Image, ImageFilter
from scipy import ndimage as nd

cover, frame, out = sys.argv[1:4]

# Icon: two parts of the cover, the logo above Luna and Alex.
c = Image.open(cover).convert("RGB")
ic = Image.new("RGB", (384, 384))
ic.paste(c.crop((114, 32, 496, 134)).point(lambda v: min(255, int(v * 1.5))).resize((384, 112), Image.LANCZOS), (0, 2))
ic.paste(c.crop((280, 335, 462, 462)).resize((384, 268), Image.LANCZOS), (0, 116))
ic.resize((48, 48), Image.LANCZOS).filter(ImageFilter.UnsharpMask(0.7, 80, 0)).save(f"{out}/icon.png")

# Logo: everything that is not black in the title's box, without the (TM).
a = np.asarray(Image.open(frame).convert("RGB")).copy()[40:180, 40:258]
mask = a.max(2) > 24
lab, n = nd.label(mask, np.ones((3, 3)))
size = np.bincount(lab.ravel()); mask &= size[lab] > 12
y0, x1 = np.nonzero(mask)[0].min(), np.nonzero(mask)[1].max()
mask[y0:y0 + 22, x1 - 13:] = 0                # the (TM)
a[y0 + 62:] = np.minimum(255, a[y0 + 62:] * 1.45)   # the small line is dim
mask = nd.binary_closing(np.pad(mask, 4), iterations=1)[4:-4, 4:-4]
ys, xs = np.nonzero(mask); box = (xs.min(), ys.min(), xs.max() + 1, ys.max() + 1)
face = Image.fromarray(a).crop(box); solid = Image.fromarray((mask * 255).astype("uint8")).crop(box)

# Drawn at 4x: an outline, a side running down and right, the face, a shadow.
S, W, H = 4, 1024, 512
k = min(112 * S / face.height, 236 * S / face.width)
size = (round(face.width * k), round(face.height * k))
face = face.resize(size, Image.LANCZOS).convert("RGBA")
solid = solid.resize(size, Image.LANCZOS).filter(ImageFilter.GaussianBlur(1.6)).point(lambda v: max(0, min(255, (v - 95) * 4)))
face.putalpha(solid)
x, y, depth = (W - size[0]) // 2 - 6, (H - size[1]) // 2 - 8, 14
canvas = Image.new("RGBA", (W, H))
shadow = Image.new("L", (W, H)); shadow.paste(solid.point(lambda v: v * 170 // 255), (x + depth + 6, y + depth + 8))
canvas.putalpha(shadow.filter(ImageFilter.GaussianBlur(8)))
fat = Image.new("L", (size[0] + 16, size[1] + 16)); fat.paste(solid, (8, 8)); fat = fat.filter(ImageFilter.MaxFilter(9))
for d in range(depth, -1, -1):
    canvas.paste(Image.new("RGBA", fat.size, (24, 26, 46, 255)), (x + d - 8, y + d - 8), fat)
for d in range(depth, 0, -1):
    t = 1 - d / depth
    canvas.paste(Image.new("RGBA", size, (int(70 + 50 * t), int(76 + 50 * t), int(120 + 60 * t), 255)), (x + d, y + d), solid)
canvas.alpha_composite(face, (x, y))
canvas.resize((256, 128), Image.LANCZOS).save(f"{out}/banner.png")
