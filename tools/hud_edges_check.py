"""Widescreen HUD edge check (F4.2, D88): every side-group HUD control is drawn at its screen edge.

py -3 tools/hud_edges_check.py <wide log> [--verbose]
The log comes from a wide run with the ui2d and wide meters on (e.g. tools\\ab_run.ps1 -Saves Start
-Backends ourswide). For each "hud: added/draw control ... rect (x,y WxH) -> left|right" line the ui2d blits of
that size whose destination starts at y are looked up: ok = one at the edge (left: x, right: x + 2 dx, plus dx for
the canvas offset already in the blit), bad = one at the centered place (x + dx) and none at the edge. Controls
never drawn are listed as not drawn. Exit 1 when any control is bad or no side control was drawn.
"""
import argparse
import re
import sys

CTL = re.compile(r"hud: (?:added|draw) control (\S+) vt \S+ draw \S+ rect \((-?\d+),(-?\d+) (\d+)x(\d+)\) -> (left|right)")
BLIT = re.compile(r"ui2d: blit frame \d+ surf \d+x\d+ src \([-\d,]+\) dst \((-?\d+),(-?\d+),(-?\d+),(-?\d+)\)")
WIDTH = re.compile(r"ui2d: renderer attached, screen (\d+)x600")


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--verbose', action='store_true')
    a = ap.parse_args(argv)
    width = 0
    ctls = {}
    blits = set()
    with open(a.log, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = WIDTH.search(line)
            if m:
                width = int(m.group(1))
                continue
            m = CTL.search(line)
            if m:
                x, y, w, h = (int(v) for v in m.group(2, 3, 4, 5))
                ctls[(x, y, w, h)] = m.group(6)
                continue
            m = BLIT.search(line)
            if m:
                l, t, r, b = (int(v) for v in m.groups())
                blits.add((l, t, r - l, b - t))
    if width <= 800:
        print('hud_edges_check: no wide screen in the log')
        return 1
    dx = (width - 800) // 2
    ok = bad = never = 0
    for (x, y, w, h), g in sorted(ctls.items()):
        edge = x + (0 if g == 'left' else 2 * dx)
        center = x + dx
        at_edge = any(bx == edge and by == y and bw == w for bx, by, bw, bh in blits)
        at_center = any(bx == center and by == y and bw == w for bx, by, bw, bh in blits)
        if at_edge:
            ok += 1
            state = 'ok'
        elif at_center:
            bad += 1
            state = 'BAD (drawn centered)'
        else:
            never += 1
            state = 'not drawn whole (clipped, animated or hidden)'
        if a.verbose or state.startswith('BAD'):
            print(f'{g:5} ({x},{y} {w}x{h}) edge x {edge}: {state}')
    print(f'hud_edges_check: screen {width} wide, dx {dx}: {ok} side controls at the edge, {bad} centered, '
          f'{never} not drawn whole')
    return 1 if bad or not ok else 0


if __name__ == '__main__':
    sys.exit(main())
