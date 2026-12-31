"""Shadow pop check for a walk run (F5.5e, D294-D295): does a static cascade redraw change the image more than walking?

py -3 tools/walk_pops.py <run dir> [--glob '*_w*.bmp'] [--limit 1.2] [--cascades 1,2]
Shots (shadow-only view, one every few world frames) sorted by name; change of a shot = mean absolute channel
difference from the shot before it. The log in the run dir (*.log, the auto_load run's) gives the time of each shot
("shot: frame ... -> <file>") and of each cascade redraw ("static_layer: cascade C drawn (why)"); a redraw belongs to
the first shot taken after it. Ratio of a shot = its change / the mean change of its two neighbours (walking alone
gives ~1.0). Prints every shot with a redraw (cascade, reason, ratio) and the ratio spread over the other shots.
Exit 1 when a redraw of a listed cascade has a ratio above --limit, 0 otherwise, 2 when shots or log are missing.
"""
import argparse
import glob
import os
import re
import sys

import numpy as np
from PIL import Image

SHOT = re.compile(r'^\[\s*(\d+)\] shot: frame \d+ .*?-> .*[\\/]([^\\/;]+\.bmp);')
DRAWN = re.compile(r'^\[\s*(\d+)\] static_layer: cascade (\d) drawn \((\w+)\)')


def load(path):
    return np.asarray(Image.open(path).convert('RGB'), dtype=np.int16)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('dir')
    ap.add_argument('--glob', default='*_w*.bmp')
    ap.add_argument('--limit', type=float, default=1.2)
    ap.add_argument('--cascades', default='1,2')
    a = ap.parse_args(argv)
    watch = {int(v) for v in a.cascades.split(',') if v}
    files = sorted(f for f in glob.glob(os.path.join(a.dir, a.glob)) if not f.endswith('_hi.bmp'))
    logs = sorted(glob.glob(os.path.join(a.dir, '*.log')))
    if len(files) < 3 or not logs:
        print('walk_pops: need 3+ shots and a log in %s' % a.dir)
        return 2
    shot_ms, redraws = {}, []
    with open(logs[0], encoding='utf-8', errors='replace') as f:
        for line in f:
            m = SHOT.match(line)
            if m:
                shot_ms[m.group(2)] = int(m.group(1))
                continue
            m = DRAWN.match(line)
            if m and m.group(3) != 'first':
                redraws.append((int(m.group(1)), int(m.group(2)), m.group(3)))
    names = [os.path.basename(p) for p in files]
    times = [shot_ms.get(n) for n in names]
    if any(t is None for t in times):
        print('walk_pops: %d shots without a log line' % sum(t is None for t in times))
        return 2
    change = [0.0]
    prev = load(files[0])
    for p in files[1:]:
        cur = load(p)
        change.append(float(np.abs(cur - prev).mean()))
        prev = cur
    ratio = [0.0] * len(files)
    for i in range(1, len(files) - 1):
        base = (change[i - 1] + change[i + 1]) / 2 if i > 1 else change[i + 1]
        ratio[i] = change[i] / base if base > 1e-6 else (1.0 if change[i] < 1e-6 else 99.0)
    at = {}
    for t, c, why in redraws:
        k = next((i for i, s in enumerate(times) if s >= t), None)
        if k is not None and 1 <= k < len(files) - 1:
            at.setdefault(k, []).append((c, why))
    worst, bad = 0.0, 0
    for k in sorted(at):
        cs = at[k]
        flag = any(c in watch for c, _ in cs)
        over = flag and ratio[k] > a.limit
        bad += over
        if flag:
            worst = max(worst, ratio[k])
        print('walk_pops: %s redraw %s change %.3f ratio %.2f%s' % (
            names[k], ' '.join('c%d(%s)' % cw for cw in cs), change[k], ratio[k], '  OVER' if over else ''))
    rest = sorted(ratio[i] for i in range(2, len(files) - 1) if i not in at)
    if rest:
        print('walk_pops: other shots %d: ratio median %.2f, 95%% %.2f, max %.2f' % (
            len(rest), rest[len(rest) // 2], rest[int(len(rest) * 0.95)], rest[-1]))
    print('walk_pops: %d redraw shots of cascades %s, worst ratio %.2f, %d over %.2f' % (
        sum(1 for k in at if any(c in watch for c, _ in at[k])), sorted(watch), worst, bad, a.limit))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
