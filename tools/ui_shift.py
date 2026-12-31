"""Widescreen UI check (F4.1): which 2D draws did not move by the expected offset.

py -3 tools/ui_shift.py <log 4:3> <log wide> [--dx 133] [--from-frame 2] [--by-rect [--limit 60]]
py -3 tools/ui_shift.py <log wide> --dx 133: draws outside the centered 800x600 canvas (a played session)
Both logs come from the same scene with the ui2d meter on (e.g. tools/ab_run.ps1 -Backends ourslight,ourswide
-Keys 200:23). Draws are matched by kind, surface size, source rect and the two game-code callers; for each pair
the most common (dx, dy) of their destination rects is taken. ok = moved by (dx, 0); none = not moved; other =
moved by something else (e.g. twice). Exit 1 when any matched draw is not ok.
"""
import argparse
import collections
import re
import sys

PAT = re.compile(r"ui2d: (blit|parts|warp) frame (\d+) surf (\d+x\d+) (?:src \(([-\d,]+)\) dst \(([-\d,]+)\)|"
                 r"count \d+ box \(([-\d,]+)\)).*?from (\S+)(?: <- (\S+))?")


def load_sets(path, min_frame):
    """Draws keyed by kind, surface and source rect only (callers left out: hooks change the stack scan)."""
    out = collections.defaultdict(set)
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = PAT.search(line)
            if not m:
                continue
            kind, frame, surf, src, dst, box, c1, c2 = m.groups()
            if int(frame) < min_frame:
                continue
            out[(kind, surf, src or '')].add(tuple(int(v) for v in (dst or box).split(',')))
    return out


def by_rect(a):
    """--by-rect: every 4:3 rect must appear in the wide run moved by (dx, 0); lists the ones that do not."""
    s, w = load_sets(a.stock, a.from_frame), load_sets(a.wide, a.from_frame)
    ok = bad = 0
    lines = []
    for k in sorted(s):
        for r in sorted(s[k]):
            want = (r[0] + a.dx, r[1], r[2] + a.dx, r[3])
            if want in w.get(k, ()):
                ok += 1
                continue
            bad += 1
            near = sorted(w.get(k, ()), key=lambda q: abs(q[1] - r[1]) + abs(q[0] - want[0]))[:1]
            lines.append('  bad %-5s %-9s src %-16s 4:3 %s wide %s' % (k[0], k[1], k[2], list(r),
                                                                      list(near[0]) if near else None))
    print('ui_shift: %d ok, %d not at +dx (expected dx %d, by rect)' % (ok, bad, a.dx))
    for l in lines[:a.limit]:
        print(l)
    return 1 if bad else 0


def outside(a):
    """--canvas: one wide log; every 2D draw that leaves the centered canvas [dx, dx + 800) x [0, 600)."""
    w = load_sets(a.stock, a.from_frame)
    n = bad = 0
    lines = []
    for k in sorted(w):
        for r in sorted(w[k]):
            n += 1
            if r[0] < a.dx or r[2] > a.dx + 800 or r[1] < 0 or r[3] > 600:
                bad += 1
                lines.append('  out %-5s %-9s src %-16s %s' % (k[0], k[1], k[2], list(r)))
    print('ui_shift canvas: %d draws, %d outside [%d, %d) (dx %d)' % (n, bad, a.dx, a.dx + 800, a.dx))
    for l in lines[:a.limit]:
        print(l)
    return 1 if bad else 0


def load(path, min_frame):
    out = collections.defaultdict(list)
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = PAT.search(line)
            if not m:
                continue
            kind, frame, surf, src, dst, box, c1, c2 = m.groups()
            if int(frame) < min_frame:
                continue
            out[(kind, surf, src or '', c1, c2 or '')].append([int(v) for v in (dst or box).split(',')])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('stock')
    ap.add_argument('wide', nargs='?')
    ap.add_argument('--dx', type=int, default=133)
    ap.add_argument('--from-frame', type=int, default=2)
    ap.add_argument('--by-rect', action='store_true', help='match by surface + source rect, not callers')
    ap.add_argument('--limit', type=int, default=60)
    a = ap.parse_args()
    ap_canvas = a.wide is None
    if ap_canvas:
        return outside(a)
    if a.by_rect:
        return by_rect(a)
    s, w = load(a.stock, a.from_frame), load(a.wide, a.from_frame)
    counts = collections.Counter()
    lines = []
    for k, rs in s.items():
        if k not in w:
            lines.append(('only 4:3', k, rs[0], None))
            continue
        shifts = collections.Counter((y[0] - x[0], y[1] - x[1]) for x, y in zip(sorted(rs), sorted(w[k])))
        d = shifts.most_common(1)[0][0]
        tag = 'ok' if d == (a.dx, 0) else ('none' if d == (0, 0) else 'other')
        counts[tag] += 1
        if tag != 'ok':
            lines.append((tag, k, sorted(rs)[0], sorted(w[k])[0]))
    for k, rs in w.items():
        if k not in s:
            lines.append(('only wide', k, None, rs[0]))
    print('ui_shift: %d ok, %d not moved, %d moved otherwise (expected dx %d)' %
          (counts['ok'], counts['none'], counts['other'], a.dx))
    for tag, k, r4, rw in lines:
        print('  %-9s %-5s %-8s %-28s 4:3 %s wide %s' % (tag, k[0], k[1], k[3] + ' <- ' + k[4], r4, rw))
    return 1 if counts['none'] or counts['other'] else 0


if __name__ == '__main__':
    sys.exit(main())
