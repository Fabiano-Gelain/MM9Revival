"""Flicker check for a still-camera run (F5.6b2f): consecutive shots of one run compared inside a region.

py -3 tools/still_diff.py <run dir> [--glob '*_w*.bmp'] [--box x0,y0,x1,y1] [--tol 4] [--limit 50]
Takes the shot files matching --glob (the *_hi.bmp copies are left out), sorted by name (world frame), and compares
each with the one before it inside --box (pixels, x1/y1 exclusive; default the whole image). A pixel counts as
changed when its largest channel difference is above --tol (levels): the sun-step light blend moves pixels by
1-2 levels per frame and stays under the default. Prints one line per pair: changed pixels, largest difference and
the box around them. Exit 1 when a pair has more than --limit changed pixels, 0 otherwise, 2 when fewer than two
shots were found.
"""
import argparse
import glob
import os
import sys

import numpy as np
from PIL import Image


def load(path):
    return np.asarray(Image.open(path).convert('RGB'), dtype=np.int16)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('dir')
    ap.add_argument('--glob', default='*_w*.bmp')
    ap.add_argument('--box', default='')
    ap.add_argument('--tol', type=int, default=4)
    ap.add_argument('--limit', type=int, default=50)
    a = ap.parse_args(argv)
    files = sorted(f for f in glob.glob(os.path.join(a.dir, a.glob)) if not f.endswith('_hi.bmp'))
    if len(files) < 2:
        print('still_diff: fewer than two shots in %s (%s)' % (a.dir, a.glob))
        return 2
    prev = load(files[0])
    h, w = prev.shape[:2]
    x0, y0, x1, y1 = (int(v) for v in a.box.split(',')) if a.box else (0, 0, w, h)
    worst = 0
    over = 0
    for f in files[1:]:
        cur = load(f)
        d = np.abs(cur - prev).max(axis=2)[y0:y1, x0:x1]
        m = d > a.tol
        n = int(m.sum())
        line = '%s: changed %d px' % (os.path.basename(f), n)
        if n:
            ys, xs = np.nonzero(m)
            line += ', max %d, box %d,%d-%d,%d' % (int(d.max()), xs.min() + x0, ys.min() + y0, xs.max() + x0, ys.max() + y0)
        if n > a.limit:
            line += '  OVER'
            over += 1
        print(line)
        worst = max(worst, n)
        prev = cur
    print('still_diff: %d pairs, worst %d px, %d over %d (tol %d, box %d,%d-%d,%d)'
          % (len(files) - 1, worst, over, a.limit, a.tol, x0, y0, x1, y1))
    return 1 if over else 0


if __name__ == '__main__':
    sys.exit(main())
