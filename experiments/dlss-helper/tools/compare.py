#!/usr/bin/env python3
"""Frame generation pictures against the true in-between picture, only where the picture moves.
   compare.py PREFIX...   reads PREFIX-real0.ppm, -real1.ppm, -genN.ppm and -truthN.ppm"""
import os
import sys

import numpy as np
from PIL import Image

def load(name):
    return np.asarray(Image.open(name).convert("RGB")).astype(float)

for prefix in sys.argv[1:]:
    before, after = load(f"{prefix}-real0.ppm"), load(f"{prefix}-real1.ppm")
    count = 1
    while os.path.exists(f"{prefix}-gen{count + 1}.ppm"):
        count += 1
    for n in range(1, count + 1):
        made, truth = load(f"{prefix}-gen{n}.ppm"), load(f"{prefix}-truth{n}.ppm")
        moved = (abs(before - after).max(2) > 8) | (abs(truth - before).max(2) > 8)
        def psnr(picture):
            return 10 * np.log10(255**2 / ((picture - truth)[moved] ** 2).mean())
        t = n / (count + 1)
        print(f"{prefix} {n}/{count}: {100 * moved.mean():.1f}% moved, generated {psnr(made):.2f} dB, "
              f"previous frame {psnr(before):.2f}, blend {psnr(before * (1 - t) + after * t):.2f}")
