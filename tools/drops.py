"""Frame-rate drops of a play session (F5.5ic): reads fps_track.csv (one row per 0.25 s, written by the fps_drops meter).

py -3 tools/drops.py [csv] [--limit 160] [--top 8]     default csv: <game>\\mm9revival\\fps_track.csv
Prints the time under the limit, what grew in the slow rows against the good rows of the same world (ms per frame), the
same split by effect switches, and the worst places (cell of 512 units, 45 degree view direction) by time lost.
present and rest shrink in a drop (the limiter stops waiting); present high in a slow row = the GPU is behind;
gpu_span includes idle gaps, so it is no load figure.
g_* = GPU ms by pass, clk/mem_clk/pstate/gpu_load = the GPU's own state (NVIDIA only, else 0).
run = ms the render thread really ran; probe_us = a fixed calculation (higher = the core itself was slower). Exit 2 = no rows.
"""
import argparse
import collections
import csv
import os
import sys

GAME_DIR = r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'
PARTS = ['mirror', 'visible', 'light', 'our_draws', 'engine', 'sun_tiles', 'lamps', 'far', 'static', 'present', 'rest', 'gpu_span',
         'run', 'probe_us']
WORK = PARTS[:9]
# GPU ms by pass (F5.5ib4), g_idle = the GPU waits for commands or the display; then clocks (MHz), P-state, load (%).
GPU = ['g_sun', 'g_static', 'g_far', 'g_lamps', 'g_mirror', 'g_scene', 'g_water', 'g_ui', 'g_out', 'g_idle']
CLOCK = ['clk', 'mem_clk', 'pstate', 'gpu_load']
CORE = ['wide_us', 'moves', 'sibling']  # cpu_core: sibling = % busy of the other half of the render thread's core


def load(path):
    rows = []
    with open(path, newline='', encoding='latin1') as f:
        for r in csv.DictReader(f):
            try:
                rows.append({k: (v if k == 'world' else float(v)) for k, v in r.items()})
            except (TypeError, ValueError):
                continue  # a row cut by a crash
    return rows


def mean(rows, key):
    return sum(r[key] for r in rows) / len(rows) if rows else 0.0


def growth(slow, good):
    """[(part, ms in slow, ms more than in good)], most grown first."""
    return sorted(((p, mean(slow, p), mean(slow, p) - mean(good, p)) for p in WORK), key=lambda x: -x[2])


def bursts(rows, ratio=1.25):
    """(burst rows, plain rows): windows whose engine + our_draws ms per draw is ratio x the median of their neighbours
    (1 s before and after, same world, about as many draws), against those that are not (F5.5ib4)."""
    cost = lambda r: (r['engine'] + r['our_draws']) / r['draws']
    hit, plain = [], []
    for i, r in enumerate(rows):
        if r['draws'] < 600:
            continue
        near = sorted(cost(x) for x in rows[max(0, i - 4):i + 5]
                      if x is not r and x['world'] == r['world'] and x['draws'] > 0
                      and abs(x['draws'] - r['draws']) < 0.12 * r['draws'] + 20)
        if len(near) >= 3:
            (hit if cost(r) > ratio * near[len(near) // 2] else plain).append(r)
    return hit, plain


def report(rows, limit, top):
    out = []
    slow = [r for r in rows if r['fps'] < limit]
    out.append('%.0f s recorded, %.0f s under %.0f fps (%.0f%%); fps good %.0f slow %.0f' % (
        len(rows) / 4, len(slow) / 4, limit, 100.0 * len(slow) / len(rows),
        mean([r for r in rows if r['fps'] >= limit], 'fps'), mean(slow, 'fps')))
    for w in sorted({r['world'] for r in slow}):
        s = [r for r in slow if r['world'] == w]
        g = [r for r in rows if r['world'] == w and r['fps'] >= limit]
        out.append('world %s: slow %.0f s, good %.0f s, draws %.0f vs %.0f, waits in Present (GPU behind) in %.0f%%'
                   % (w, len(s) / 4, len(g) / 4, mean(s, 'draws'), mean(g, 'draws'),
                      100.0 * sum(r['present'] > 0.15 * 1000 / r['fps'] for r in s) / len(s)))
        for p, v, d in growth(s, g):
            out.append('  %-10s %6.2f ms  %+6.2f' % (p, v, d))
    if slow and 'probe_us' in rows[0]:
        good = [r for r in rows if r['fps'] >= limit]
        out.append('render thread: ran %.2f of %.2f ms in slow rows, %.2f of %.2f in good ones; fixed calculation %.2f vs '
                   '%.2f us' % (mean(slow, 'run'), sum(1000 / r['fps'] for r in slow) / len(slow), mean(good, 'run'),
                                sum(1000 / r['fps'] for r in good) / max(len(good), 1), mean(slow, 'probe_us'),
                                mean(good, 'probe_us')))
    if slow and 'g_scene' in rows[0]:
        good = [r for r in rows if r['fps'] >= limit]
        short = [r for r in slow if r['present'] > 1.5 and r['run'] < 4.5]  # little CPU work, long wait in Present
        for name, s in (('slow', slow), ('slow with little CPU work', short), ('good', good)):
            if s:
                out.append('GPU, %s rows (%d): %s; %s' % (
                    name, len(s), ' '.join('%s %.2f' % (p[2:], mean(s, p)) for p in GPU),
                    ' '.join('%s %.0f' % (p, mean(s, p)) for p in CLOCK)))
    if 'sibling' in rows[0]:
        hit, plain = bursts(rows)
        for name, s in (('bursts', hit), ('others', plain)):
            if s:
                out.append('whole-frame slowdowns, %s (%d rows): fps %.0f, ms per 1000 draws %.2f, probe %.2f us, %s' % (
                    name, len(s), mean(s, 'fps'), sum(1000 * (r['engine'] + r['our_draws']) / r['draws'] for r in s) / len(s),
                    mean(s, 'probe_us'), ' '.join('%s %.2f' % (p, mean(s, p)) for p in CORE)))
    by = collections.defaultdict(list)
    for r in rows:
        by['sun %d lamps %d water %d' % (r['sw_sun'], r['sw_lamps'], r['sw_water'])].append(r)
    for k, v in sorted(by.items()):
        out.append('%s: %.0f s, %.0f%% under the limit' % (k, len(v) / 4, 100.0 * sum(r['fps'] < limit for r in v) / len(v)))
    cells = collections.defaultdict(list)
    for r in slow:
        cells[(r['world'], int(r['x'] // 512), int(r['z'] // 512), int(((r['yaw'] + 382.5) % 360) // 45))].append(r)
    lost = lambda v: sum(1 - r['fps'] / 180.0 for r in v)
    for k, v in sorted(cells.items(), key=lambda kv: -lost(kv[1]))[:top]:
        g = [r for r in rows if r['world'] == k[0] and r['fps'] >= limit]
        out.append('place %s x %.0f y %.0f z %.0f yaw %.0f: %.1f s at %.0f fps, draws %.0f; grew: %s' % (
            k[0], mean(v, 'x'), mean(v, 'y'), mean(v, 'z'), v[0]['yaw'], len(v) / 4, mean(v, 'fps'), mean(v, 'draws'),
            ', '.join('%s %+.2f' % (p, d) for p, _, d in growth(v, g)[:3])))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('csv', nargs='?', default=os.path.join(GAME_DIR, 'mm9revival', 'fps_track.csv'))
    ap.add_argument('--limit', type=float, default=160)
    ap.add_argument('--top', type=int, default=8)
    a = ap.parse_args(argv)
    rows = load(a.csv) if os.path.exists(a.csv) else []
    if not rows:
        print('no rows in %s' % a.csv)
        return 2
    print('\n'.join(report(rows, a.limit, a.top)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
