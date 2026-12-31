"""Widescreen menu side art check (F4.3, D91-D92) over a menu sweep (tools/menu_sweep.ps1).

py -3 tools/side_art_check.py <sweep dir> [--menus Esc,F,I,J,M,N,Q,R] [--world B,H,Tab,Z]

For each wide run (<key>/ourswide*_<save>.log + its _hi shots): the side-art state at each shot frame from the
log ("side: on/off at frame N" lines come before that frame's "shot:" line), then in the internal shot:
menu keys need art on (shots after --at), parchment-colored sides (R > G > B, mid brightness) and a darker seam (rule + shadow)
than further out; world keys need art off. Also every run must log "side: on:" (texture loaded) and no failed
draws. Exit 1 on any miss.
"""
import argparse
import os
import re
import sys

from PIL import Image

SHOT = re.compile(r'shot: frame (\d+) \(.*?\) -> (\S+?\.bmp)')
SIDE = re.compile(r'side: (on|off)\b.* at frame (\d+)')
TOTALS = re.compile(r'side totals: (\d+) frames with art, (\d+) without, (\d+) switches, (\d+) draws failed')


def mean(img, x0, x1, y0, y1):
    r = g = b = n = 0
    for y in range(y0, y1, 4):
        for x in range(x0, x1):
            p = img.getpixel((x, y))
            r += p[0]
            g += p[1]
            b += p[2]
            n += 1
    return (r / n, g / n, b / n) if n else (0, 0, 0)


def check_image(path):
    img = Image.open(path).convert('RGB')
    w, h = img.size
    dx = (w - round(h * 4 / 3)) // 2
    if dx < 20:
        return False, 'not wide (%dx%d)' % (w, h)
    y0, y1 = h // 5, h * 4 // 5
    out = []
    ok = True
    for side, far, near in (('left', (dx // 5, dx * 3 // 5), (dx - 3, dx)),
                            ('right', (w - dx * 3 // 5, w - dx // 5), (w - dx, w - dx + 3))):
        fr = mean(img, far[0], far[1], y0, y1)
        nr = mean(img, near[0], near[1], y0, y1)
        parch = fr[0] > fr[1] > fr[2] and 70 <= fr[0] <= 235 and fr[0] - fr[2] >= 25
        seam = sum(nr) < sum(fr) - 30
        ok &= parch and seam
        out.append('%s far (%.0f,%.0f,%.0f)%s seam (%.0f,%.0f,%.0f)%s' % (
            side, fr[0], fr[1], fr[2], '' if parch else ' NOT PARCHMENT', nr[0], nr[1], nr[2],
            '' if seam else ' NOT DARKER'))
    return ok, '; '.join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('sweep')
    ap.add_argument('--menus', default='Esc,F,I,J,M,N,Q,R')
    ap.add_argument('--world', default='B,H,Tab,Z')
    ap.add_argument('--at', type=int, default=200, help='world frame of the key press (shots before it: world)')
    a = ap.parse_args()
    menus, world = a.menus.split(','), a.world.split(',')
    bad = 0
    runs = 0
    for key in menus + world:
        d = os.path.join(a.sweep, key)
        if not os.path.isdir(d):
            continue
        for log in sorted(f for f in os.listdir(d) if f.startswith('ourswide') and f.endswith('.log')):
            runs += 1
            text = open(os.path.join(d, log), encoding='utf-8', errors='replace').read().splitlines()
            state, loaded, totals = 'off', False, None
            shots = []
            for line in text:
                if 'side: on:' in line:
                    loaded = True
                m = SIDE.search(line)
                if m:
                    state = m.group(1)
                m = SHOT.search(line)
                if m:
                    shots.append((int(m.group(1)), m.group(2), state))
                m = TOTALS.search(line)
                if m:
                    totals = tuple(int(x) for x in m.groups())
            head = '%s %s:' % (key, log)
            if not loaded:
                print(head, 'FAIL side art not loaded')
                bad += 1
                continue
            if totals and totals[3]:
                print(head, 'FAIL %d side draws failed' % totals[3])
                bad += 1
            print(head, 'totals on %s off %s switches %s' % totals[:3] if totals else 'no totals line')
            for frame, path, st in shots:
                wf = re.search(r'_w(\d+)\.bmp$', path)
                before_key = wf is not None and int(wf.group(1)) < a.at
                want = 'on' if key in menus and not before_key else 'off'
                hi = os.path.join(d, os.path.basename(path)[:-4] + '_hi.bmp')
                line = '  frame %d: side %s (want %s)' % (frame, st, want)
                ok = st == want
                if ok and want == 'on':
                    if os.path.exists(hi):
                        iok, msg = check_image(hi)
                        ok &= iok
                        line += '; ' + msg
                    else:
                        ok = False
                        line += '; no internal shot ' + os.path.basename(hi)
                print(line, '' if ok else 'FAIL')
                bad += 0 if ok else 1
    print('side_art_check: %d runs, %d problems' % (runs, bad))
    return 1 if bad or not runs else 0


if __name__ == '__main__':
    sys.exit(main())
