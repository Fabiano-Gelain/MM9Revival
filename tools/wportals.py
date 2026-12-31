"""Door portals of extracted world .DAT files: where a room behind a door can vanish (F5.8, visibility.md).

Usage: py -3 tools/wportals.py <dir with *.DAT or one .DAT>          one line per world: portals, leaf lists behind them
       py -3 tools/wportals.py <WORLD.DAT> --cam x,y,z [--dir x,y,z]  the camera's leaf and the portals it depends on;
           with a view direction, "LOST" = the whole box is nearer than the near plane (7), the stock game drops the room
"""
import argparse
import glob
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wgeom  # noqa: E402

NEAR = 7.0
NO_LEAF = 0xffff


def vis_model(world):
    return next((m for m in world['models'] if m['leaves']), None)


def find_leaf(m, p):
    """lithtech.exe 0x44b26e: the last leaf index met going down the tree."""
    children = {c for n in m['nodes'] for c in n[2:]}
    i = next(i for i in range(len(m['nodes'])) if i not in children)
    leaf = NO_LEAF
    while i < 0x80000000:  # -1 / -2 = the empty nodes
        poly, at, back, front = m['nodes'][i]
        if at != NO_LEAF:
            leaf = at
        n = m['planes'][m['surfaces'][m['polies'][poly]['surface']]['plane']]
        i = front if sum(a * b for a, b in zip(p, n)) - n[3] >= 0 else back
    return leaf


def box_distance(p, box):
    return sum(max(0.0, abs(p[k] - box['center'][k]) - box['half'][k]) ** 2 for k in range(3)) ** 0.5


def far_depth(p, d, box):
    """Depth of the box corner farthest along the view direction."""
    return sum(d[k] * (box['center'][k] - p[k]) + abs(d[k]) * box['half'][k] for k in range(3))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('path')
    ap.add_argument('--cam')
    ap.add_argument('--dir')
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.path, '*.DAT'))) if os.path.isdir(a.path) else [a.path]
    if not files:
        print('no .DAT files')
        return 1
    total = worlds = 0
    for f in files:
        with open(f, 'rb') as h:
            m = vis_model(wgeom.read_world(h.read()))
        name = os.path.splitext(os.path.basename(f))[0]
        if not m:
            print('%-20s no visibility data' % name)
            continue
        if not a.cam:
            behind = sum(1 for x in m['leaves'] if len(x) > 1)
            print('%-20s portals %3d  leaves %5d, seeing through a portal %5d' % (
                name, len(m['uportals']), len(m['leaves']), behind))
            total += len(m['uportals'])
            worlds += bool(m['uportals'])
            continue
        cam = tuple(float(x) for x in a.cam.split(','))
        view = tuple(float(x) for x in a.dir.split(',')) if a.dir else None
        leaf = find_leaf(m, cam)
        print('%s leaf %s' % (name, leaf if leaf != NO_LEAF else 'none (everything drawn)'))
        for portal, bits in (m['leaves'][leaf][1:] if leaf != NO_LEAF else []):
            box = m['uportals'][portal]
            line = '  %-24s center %s half %s distance %.1f, %u bits' % (
                box['name'], box['center'], box['half'], box_distance(cam, box), sum(bin(b).count('1') for b in bits))
            if view:
                far = far_depth(cam, view, box)
                line += ', far depth %.1f%s' % (far, ' LOST' if 0 < far < NEAR else '')
            print(line)
    if not a.cam:
        print('total: %d portals in %d worlds' % (total, worlds))
    return 0


if __name__ == '__main__':
    sys.exit(main())
