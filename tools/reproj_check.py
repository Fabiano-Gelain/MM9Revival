"""F5.2 reprojection check on a game log (ab_run -Census with model_light=1).

For every census frame: the model group (d3d.ren call site 82863) has its vertices rebuilt in world space from
screen x, y, rhw (render11 census "world center ... box ..." line, core/reproject.h). The model_light meter gives
the model's own world position (origin at its feet). Pass when:
  - in every census frame where a model is drawn, the model origin lies inside a rebuilt model box (5 units
    slack), horizontally near its center (within half the box's horizontal size); at least one such frame
    (frames with no model drawn, e.g. after the camera turned away, are skipped), and
  - in every frame every group's screen round trip (world -> screen) is under 0.01 px.

Usage: py -3 tools/reproj_check.py <log> [--model PeasantM2]
Exit 0 = pass, 1 = fail or nothing to check.
"""
import argparse
import math
import re
import sys

MODEL_SITE = '82863'
RE_ML = re.compile(r'model_light: scene \d+ obj \w+ "([^"]+)" pos (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)')
RE_GROUP = re.compile(r'render11 census: g(\d+) first \d+ draws (\d+) verts (\d+) .* sites ([0-9a-f ]+?) \|')
RE_WORLD = re.compile(r'render11 census: g(\d+) world center (\S+) (\S+) (\S+) box (\S+) (\S+) (\S+) \.\. (\S+) (\S+) (\S+) '
                      r'\((\d+) vertices\) round trip (\S+) px')
RE_VP = re.compile(r'render11 census: viewport (\d+) (\d+) (\d+)x(\d+)')


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--model', default='PeasantM2')
    a = ap.parse_args(argv)
    lines = open(a.log, encoding='utf-8', errors='replace').read().splitlines()

    model_pos = None
    frames = []  # one dict per census frame
    cur = None
    for l in lines:
        m = RE_ML.search(l)
        if m and a.model.lower() in m.group(1).lower():
            model_pos = tuple(float(m.group(k)) for k in (2, 3, 4))
            continue
        if 'render11 census: frame end' in l:
            cur = {'model_pos': model_pos, 'groups': {}, 'world': {}, 'vp': None}
            frames.append(cur)
            continue
        if cur is None:
            continue
        m = RE_VP.search(l)
        if m:
            cur['vp'] = '%sx%s' % (m.group(3), m.group(4))
            continue
        m = RE_GROUP.search(l)
        if m:
            cur['groups'][int(m.group(1))] = m.group(4).split()
            continue
        m = RE_WORLD.search(l)
        if m:
            v = [float(x) for x in m.groups()[1:10]]
            cur['world'][int(m.group(1))] = {'center': v[0:3], 'lo': v[3:6], 'hi': v[6:9],
                                             'n': int(m.group(11)), 'rt': float(m.group(12))}

    if not frames:
        print('reproj_check: no census frame in the log')
        return 1
    ok = True
    matched = 0
    for i, f in enumerate(frames):
        rt = max((w['rt'] for w in f['world'].values()), default=None)
        groups = [g for g, sites in f['groups'].items() if sites and sites[0] == MODEL_SITE and g in f['world']]
        print('frame %d: viewport %s, %d groups rebuilt, worst round trip %s px' %
              (i + 1, f['vp'], len(f['world']), 'n/a' if rt is None else '%.4f' % rt))
        if rt is None or rt >= 0.01:
            ok = False
            print('  FAIL round trip')
        if not f['model_pos']:
            ok = False
            print('  FAIL no %s position (model_light)' % a.model)
            continue
        if not groups:
            print('  skip: no model drawn (site %s) in this frame' % MODEL_SITE)
            continue
        p = f['model_pos']
        # The model group of the frame holds every model drawn; the one around p is the first box containing it.
        hit = None
        for g in groups:
            w = f['world'][g]
            inside = all(w['lo'][k] - 5 <= p[k] <= w['hi'][k] + 5 for k in range(3))
            half = 0.5 * max(w['hi'][0] - w['lo'][0], w['hi'][2] - w['lo'][2])
            dh = math.hypot(w['center'][0] - p[0], w['center'][2] - p[2])
            print('  g%d: %d vertices, center %.1f %.1f %.1f, box %s .. %s, size %.1f x %.1f x %.1f' %
                  (g, w['n'], *w['center'], ' '.join('%.1f' % x for x in w['lo']),
                   ' '.join('%.1f' % x for x in w['hi']), *(w['hi'][k] - w['lo'][k] for k in range(3))))
            print('      %s at %.1f %.1f %.1f: inside box %s, horizontal distance to center %.1f (limit %.1f)' %
                  (a.model, *p, inside, dh, half))
            if inside and dh <= half:
                hit = g
        if hit is None:
            ok = False
            print('  FAIL %s position not matched by a rebuilt model box' % a.model)
        else:
            matched += 1
    if matched == 0:
        ok = False
        print('  FAIL no frame with %s drawn' % a.model)
    print('reproj_check: %s' % ('PASS' if ok else 'FAIL'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
