#!/usr/bin/env python3
"""Border meter (F3.5b): does the 3D image reach every border of our internal shots (*_hi.bmp)?

For each side: the share of the outer line's pixels that differ from the line 4 pixels in by more than 24 of 255, and
the same for a reference pair 4 pixels further in (the scene's own change over that distance). A side is BAD when
its outer line is one flat color over 95% of its length and differs from the scene on more than 30% of it.
HUD or menu art on a side is not flat, so it does not count.

Usage: py -3 tools/border_check.py <shot or folder> [...]     exit 1 = a BAD side
"""
import glob
import os
import sys

import numpy as np
from PIL import Image


def sides(a):
    """Per side: lines from the border inwards."""
    t = a.transpose(1, 0, 2)
    return {"top": a, "bottom": a[::-1], "left": t, "right": t[::-1]}


def side_state(s):
    outer = s[0]
    diff = float((np.abs(outer - s[4]).max(1) > 24).mean())
    ref = float((np.abs(s[4] - s[8]).max(1) > 24).mean())
    colors, n = np.unique(outer, axis=0, return_counts=True)
    i = int(n.argmax())
    flat = float(n[i] / len(outer))
    return diff, ref, flat, tuple(int(c) for c in colors[i]), flat > 0.95 and diff > 0.3


def main(args):
    files = []
    for p in args:
        files += sorted(glob.glob(os.path.join(p, "*_hi.bmp"))) if os.path.isdir(p) else [p]
    if not files:
        print("no shots")
        return 1
    bad = 0
    for f in files:
        a = np.asarray(Image.open(f).convert("RGB")).astype(int)
        out = []
        for name, s in sides(a).items():
            diff, ref, flat, color, is_bad = side_state(s)
            bad += is_bad
            out.append("%s %s %.0f%%/%.0f%% flat %.0f%% %02x%02x%02x" % (
                name, "BAD" if is_bad else "ok", diff * 100, ref * 100, flat * 100, *color))
        print("%s %dx%d: %s" % (os.path.basename(f), a.shape[1], a.shape[0], " | ".join(out)))
    print("border_check: %d shots, %d BAD sides" % (len(files), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]) if len(sys.argv) > 1 else print(__doc__))
