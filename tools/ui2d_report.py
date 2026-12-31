"""Groups the ui2d meter's lines into screens: draws first seen in the same burst of frames form a group
(a screen opening or a HUD panel appearing); clicks and scene changes are listed where they happened.

py -3 tools/ui2d_report.py [--log <mm9revival.log>] [--gap N]
Default log: <game>\\mm9revival\\mm9revival.log. A new group starts when a draw is first seen more than N frames
(default 30) after the previous new draw. Each draw: destination (x,y) size, surface size, game-code caller.
"""
import argparse
import os
import re
import sys

GAME_LOG = r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9\mm9revival\mm9revival.log'
DRAW = re.compile(r'ui2d: (blit|warp) frame (\d+) surf (\d+)x(\d+) src \(([-\d,]+)\) dst \((-?\d+),(-?\d+),(-?\d+),(-?\d+)\) '
                  r'size (-?\d+)x(-?\d+) flags \w+ \w+ from (.*)$')
PARTS = re.compile(r'ui2d: parts frame (\d+) surf (\d+)x(\d+) count (\d+) box \((-?\d+),(-?\d+),(-?\d+),(-?\d+)\) '
                   r'size (-?\d+)x(-?\d+) from (.*)$')
SEES = re.compile(r'ui2d: game sees (\w+) at \((-?\d+),(-?\d+)\) frame (\d+), client (\d+)x(\d+)')
CLICK = re.compile(r'ui2d: click (\w+) frame (\d+) .*client \((-?\d+),(-?\d+)\) of (\d+)x(\d+)')
SCENE = re.compile(r'ui2d: scene frame (\d+) (.*)$')


def entries(text):
    for line in text.splitlines():
        m = re.match(r'\[\s*(\d+)\] (.*)$', line)
        if m:
            yield int(m.group(1)), m.group(2)


def report(text, gap=30):
    events = []  # (frame, order, kind, text)
    for i, (_, e) in enumerate(entries(text)):
        m = DRAW.match(e)
        if m:
            kind, frame, sw, sh = m.group(1), int(m.group(2)), m.group(3), m.group(4)
            x, y, w, h = int(m.group(6)), int(m.group(7)), int(m.group(10)), int(m.group(11))
            events.append((frame, i, 'draw', '  %s (%d,%d) %dx%d surf %sx%s src (%s) %s' % (
                kind, x, y, w, h, sw, sh, m.group(5), m.group(12))))
            continue
        m = PARTS.match(e)
        if m:
            frame = int(m.group(1))
            events.append((frame, i, 'draw', '  parts (%s,%s) %sx%s surf %sx%s x%s %s' % (
                m.group(5), m.group(6), m.group(9), m.group(10), m.group(2), m.group(3), m.group(4), m.group(11))))
            continue
        m = SEES.match(e)
        if m:
            events.append((int(m.group(4)), i, 'click', '  game sees %s at (%s,%s) of client %sx%s' % (
                m.group(1), m.group(2), m.group(3), m.group(5), m.group(6))))
            continue
        m = CLICK.match(e)
        if m:
            events.append((int(m.group(2)), i, 'click', '  click %s frame %s at client (%s,%s) of %sx%s' % (
                m.group(1), m.group(2), m.group(3), m.group(4), m.group(5), m.group(6))))
            continue
        m = SCENE.match(e)
        if m:
            events.append((int(m.group(1)), i, 'scene', '  scene frame %s %s' % (m.group(1), m.group(2))))
    out = []
    group, last_new = 0, None
    for frame, _, kind, line in sorted(events):
        if kind == 'draw':
            if last_new is None or frame - last_new > gap:
                group += 1
                out.append('group %d: frame %d' % (group, frame))
            last_new = frame
        out.append(line)
    return out


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--log', default=GAME_LOG)
    ap.add_argument('--gap', type=int, default=30)
    a = ap.parse_args(argv)
    if not os.path.exists(a.log):
        print('no log: ' + a.log)
        return 1
    with open(a.log, encoding='utf-8', errors='replace') as f:
        for line in report(f.read(), a.gap):
            print(line)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
