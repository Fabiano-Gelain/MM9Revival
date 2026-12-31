"""A/B screenshot comparison between renderer backends (F3.3a, D55).

py -3 tools/abdiff.py <shots dir> [--out DIR] [--tol 8] [--grid 10x10] [--a gog] [--b ours] [--mask gog2]
    [--grow 2] [--limit 1.5] [--mask-max 20]
Pairs <a>_<tag>.bmp with <b>_<tag>.bmp (shot meter files). Per pair: mean absolute difference per channel,
share of pixels whose largest channel difference exceeds --tol, mean luminance of each side, and the worst
grid cells (cell = image / grid). Writes <out>/<tag>_diff.png (difference x4, red where > tol) and
<out>/<tag>_ab.png (A | B | diff side by side), and <out>/report.txt (same lines as stdout).
Animation mask (F3.3b): with --mask, <mask>_<tag>.bmp is a second run of backend A; pixels that differ between the
two A runs (> tol, grown by --grow pixels) move by themselves (animation, sway) and are left out of the
"outside animation" share; they show blue in the diff image. --limit: exit 1 when a pair's outside-animation
share (or plain share without a mask) is above it, or when the mask covers more than --mask-max % of the image
(the two A runs show different scenes, e.g. a camera moved by stray mouse input: run again).
Exit 0 when at least one pair was compared (and all within --limit), 1 over the limit, 2 when none.
"""
import argparse
import glob
import os
import sys

import numpy as np
from PIL import Image


def load(path):
    return np.asarray(Image.open(path).convert('RGB'), dtype=np.int16)


def grow(m, r):
    """Boolean mask m dilated by r pixels (square)."""
    out = m.copy()
    h, w = m.shape
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            ys, yd = (slice(dy, h), slice(0, h - dy)) if dy >= 0 else (slice(0, h + dy), slice(-dy, h))
            xs, xd = (slice(dx, w), slice(0, w - dx)) if dx >= 0 else (slice(0, w + dx), slice(-dx, w))
            out[yd, xd] |= m[ys, xs]
    return out


def anim_mask(a, a2, tol=8, r=2):
    """Pixels that differ between two runs of the same backend, grown by r. None when sizes differ."""
    if a2 is None or a.shape != a2.shape:
        return None
    return grow(np.abs(a - a2).max(axis=2) > tol, r)


def compare(a, b, tol=8, grid=(10, 10), mask=None):
    """Numbers for one pair of equal-size RGB arrays (int16). Returns a dict."""
    if a.shape != b.shape:
        return {'error': 'size %s vs %s' % (a.shape[1::-1], b.shape[1::-1])}
    d = np.abs(a - b)
    dmax = d.max(axis=2)
    h, w = dmax.shape
    gx, gy = grid
    cells = []
    for j in range(gy):
        for i in range(gx):
            y0, y1 = j * h // gy, (j + 1) * h // gy
            x0, x1 = i * w // gx, (i + 1) * w // gx
            c = dmax[y0:y1, x0:x1]
            cells.append(((c > tol).mean() * 100.0, float(d[y0:y1, x0:x1].mean()), x0, y0, x1, y1))
    cells.sort(reverse=True)
    lum = np.array([0.299, 0.587, 0.114])
    over_static = None
    if mask is not None:
        static = ~mask
        over_static = float(((dmax > tol) & static).sum() * 100.0 / max(1, static.sum()))
    return {
        'over_static': over_static,
        'mask_share': None if mask is None else float(mask.mean() * 100.0),
        'mask': mask,
        'mean': [float(d[..., k].mean()) for k in range(3)],
        'over': float((dmax > tol).mean() * 100.0),
        'max': int(dmax.max()),
        'lum_a': float((a * lum).sum(axis=2).mean()),
        'lum_b': float((b * lum).sum(axis=2).mean()),
        'cells': cells,
        'dmax': dmax,
    }


def diff_image(dmax, tol, mask=None):
    v = np.clip(dmax * 4, 0, 255).astype(np.uint8)
    rgb = np.stack([v, v, v], axis=2)
    rgb[dmax > tol] = [255, 0, 0]
    if mask is not None:
        rgb[mask & (dmax > tol)] = [0, 96, 255]
    return Image.fromarray(rgb)


def lines_for(tag, r, worst=6):
    if 'error' in r:
        return ['%s: %s' % (tag, r['error'])]
    out = ['%s: %.2f%% pixels differ > tol, max %d, mean diff r %.2f g %.2f b %.2f, luminance a %.1f b %.1f'
           % (tag, r['over'], r['max'], r['mean'][0], r['mean'][1], r['mean'][2], r['lum_a'], r['lum_b'])]
    if r.get('over_static') is not None:
        out[0] += '; outside animation %.2f%% (animation mask %.1f%%)' % (r['over_static'], r['mask_share'])
    for over, mean, x0, y0, x1, y1 in r['cells'][:worst]:
        out.append('  cell (%d,%d)-(%d,%d): %.1f%% differ, mean %.2f' % (x0, y0, x1, y1, over, mean))
    return out


def pairs(shots, a='gog', b='ours'):
    res = []
    for pa in sorted(glob.glob(os.path.join(shots, a + '_*.bmp'))):
        tag = os.path.basename(pa)[len(a) + 1:-4]
        pb = os.path.join(shots, '%s_%s.bmp' % (b, tag))
        if os.path.exists(pb):
            res.append((tag, pa, pb))
    return res


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('shots')
    ap.add_argument('--out')
    ap.add_argument('--tol', type=int, default=8)
    ap.add_argument('--grid', default='10x10')
    ap.add_argument('--a', default='gog')
    ap.add_argument('--b', default='ours')
    ap.add_argument('--mask', help='second run of backend A (file prefix) for the animation mask')
    ap.add_argument('--grow', type=int, default=2)
    ap.add_argument('--limit', type=float)
    ap.add_argument('--mask-max', type=float, default=20.0, help='largest valid animation mask, %% of pixels')
    o = ap.parse_args(argv)
    out = o.out or os.path.join(o.shots, 'abdiff')
    os.makedirs(out, exist_ok=True)
    gx, gy = (int(v) for v in o.grid.split('x'))
    report = []
    over_limit = []
    found = pairs(o.shots, o.a, o.b)
    for tag, pa, pb in found:
        A, B = load(pa), load(pb)
        mask = None
        if o.mask:
            pm = os.path.join(o.shots, '%s_%s.bmp' % (o.mask, tag))
            mask = anim_mask(A, load(pm), o.tol, o.grow) if os.path.exists(pm) else None
        r = compare(A, B, o.tol, (gx, gy), mask)
        report += lines_for(tag, r)
        if 'error' in r:
            over_limit.append(tag)
            continue
        share = r['over_static'] if r['over_static'] is not None else r['over']
        if r['mask_share'] is not None and r['mask_share'] > o.mask_max:
            # The two A runs show different scenes (camera moved by stray input, wrong save): no valid mask.
            report.append('  mask invalid: the two %s runs differ in %.1f%% of pixels (> %.0f%%); run again'
                          % (o.a, r['mask_share'], o.mask_max))
            over_limit.append(tag)
        elif o.limit is not None and share > o.limit:
            over_limit.append(tag)
        di = diff_image(r['dmax'], o.tol, mask)
        di.save(os.path.join(out, tag + '_diff.png'))
        h, w = r['dmax'].shape
        sheet = Image.new('RGB', (w * 3, h))
        sheet.paste(Image.fromarray(A.astype(np.uint8)), (0, 0))
        sheet.paste(Image.fromarray(B.astype(np.uint8)), (w, 0))
        sheet.paste(di, (w * 2, 0))
        sheet.save(os.path.join(out, tag + '_ab.png'))
    if not found:
        report.append('abdiff: no %s_*.bmp / %s_*.bmp pairs in %s' % (o.a, o.b, o.shots))
    elif o.limit is not None:
        report.append('abdiff: %d pairs, %d over the %.2f%% limit%s' % (
            len(found), len(over_limit), o.limit, (': ' + ', '.join(over_limit)) if over_limit else ''))
    with open(os.path.join(out, 'report.txt'), 'w', encoding='utf-8') as f:
        f.write('\n'.join(report) + '\n')
    print('\n'.join(report))
    if not found:
        return 2
    return 1 if over_limit and o.limit is not None else 0


if __name__ == '__main__':
    sys.exit(main())
