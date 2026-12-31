"""F5.3a check on a game log (ab_run -Census with sun=1, world_geo=1, caster_class=1).

Pass when:
  - sun: the first world-start `sun:` line has the engine sun direction and color expected for the map
    (default BOOTCAMP / save Start: StaticSunLight pitch 90 = (0, -1, 0), InnerColor 255 255 206; tolerance 0.02 / 1),
    and a game clock line follows it;
  - world_geo: every `world_geo: world` total has 0 unreadable reads and more than 0 triangles, and every census
    world group (lightmap pass through d3d.ren call site 664ad, not a model group) has its rebuilt world box inside
    the walked world's box (8 units slack): the walked geometry is the world the camera draws;
  - caster_class: the character model (default PeasantM2) has nodes > 1 and animations > 1;
  - object_list (with --objects, F5.3a2): a listing with layout ok, the character listed as `char`, more than 0 props,
    no model under props/ classed as char, and props whose model never shows in a caster_class line (listed without being drawn: camera-independent);
  - no `crash: first fault` line.
With --sunmap (F5.3b1, [Debug] SunObjects=1 run, no census needed) only the sun line and the two-layer map:
  - `sun_map: world` lines: more than 0 triangles, 0 unreadable;
  - `sun_map: layers`: world texels > 0;
  - `sun_map: coherence`: characters inside the map > 0, found >= 80% of them (the engine may skip a model) with the
    nearest character texel within 2 map px of the origin projected by the pass camera, vertex z = PROJ z (z_err
    < 1e-4), world triangles drawn, and every character the light reaches (`lit`) has world below it.

Usage: py -3 tools/sun_check.py <log> [--dir 0,-1,0] [--color 255,255,206] [--character PeasantM2] [--objects]
       py -3 tools/sun_check.py <log> --sunmap --dir 0.388,-0.866,0.315 --color 255,255,255
Exit 0 = pass, 1 = fail.
"""
import argparse
import re
import sys

WORLD_SITE = '664ad'
MODEL_SITE = '82863'
NUM = r'(-?[\d.]+)'
RE_SUN = re.compile(r'sun: scene \d+ \(world start\) engine dir ' + ' '.join([NUM] * 3) + ' color ' + ' '.join([NUM] * 3))
RE_CLOCK = re.compile(r'sun:   clock raw (-?\d+) (-?\d+) (-?\d+)')
RE_WG = re.compile(r'world_geo: world \S+ models (\d+) polys (\d+) verts (\d+) tris (\d+) unreadable (\d+) box '
                   + ' '.join([NUM] * 3) + r' \.\. ' + ' '.join([NUM] * 3))
RE_GROUP = re.compile(r'render11 census: g(\d+) first \d+ draws \d+ verts \d+ .* sites ([0-9a-f ]+?) \|')
RE_WORLD = re.compile(r'render11 census: g(\d+) world center \S+ \S+ \S+ box ' + ' '.join([NUM] * 3) + r' \.\. '
                      + ' '.join([NUM] * 3))
RE_FRAME = re.compile(r'render11 census: frame end')
RE_OL = re.compile(r'object_list: scene \d+ .* models (\d+) chars (\d+) props (\d+) layout (\w+)')
RE_OBJ = re.compile(r'object_list:   id \d+ obj \S+ flags \S+ pos .* "([^"]+)" nodes .* class (\w+)')
RE_SMW = re.compile(r'sun_map: world \S+ models \d+ polygons kept \d+ triangles (\d+) .* unreadable (\d+)')
RE_SML = re.compile(r'sun_map: layers \d+x\d+ empty \d+ world (\d+) caster_lit (\d+) caster_hidden (\d+)')
RE_SMC = re.compile(r'sun_map: coherence chars (\d+) inside (\d+) found (\d+) \(worst ([\d.]+) px\) lit (\d+) '
                    r'world_below (\d+) z_err ([\d.]+) top (-?\d+) cut (-?\d+) world tris (\d+)')
RE_SMCH = re.compile(r'sun_map:   char \d+ "([^"]+)" .*: (found|NOT FOUND) .*?( lit)?( world-below)?$')
RE_CC = re.compile(r'caster_class: "([^"]+)" .* nodes (\d+) pieces (\d+) verts (\d+) anims (\d+) children (\d+)')


def vec(text):
    return [float(v) for v in text.split(',')]


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--dir', default='0,-1,0')
    ap.add_argument('--color', default='255,255,206')
    ap.add_argument('--character', default='PeasantM2')
    ap.add_argument('--objects', action='store_true')
    ap.add_argument('--sunmap', action='store_true')
    a = ap.parse_args(argv)
    want_dir, want_color = vec(a.dir), vec(a.color)
    with open(a.log, encoding='utf-8', errors='replace') as f:
        lines = f.read().splitlines()

    fails = []

    def check(ok, what):
        print('  %s %s' % ('ok  ' if ok else 'FAIL', what))
        if not ok:
            fails.append(what)

    # sun
    sun_at = next((i for i, l in enumerate(lines) if RE_SUN.search(l)), None)
    check(sun_at is not None, 'a world-start sun line')
    if sun_at is not None:
        v = [float(x) for x in RE_SUN.search(lines[sun_at]).groups()]
        d, c = v[:3], v[3:]
        check(all(abs(d[i] - want_dir[i]) <= 0.02 for i in range(3)), 'engine sun dir %s ~ %s' % (d, want_dir))
        check(all(abs(c[i] - want_color[i]) <= 1 for i in range(3)), 'engine sun color %s ~ %s' % (c, want_color))
        check(sun_at + 1 < len(lines) and RE_CLOCK.search(lines[sun_at + 1]) is not None, 'game clock read')

    if a.sunmap:
        w = [m for m in (RE_SMW.search(l) for l in lines) if m]
        check(len(w) > 0 and all(int(m.group(1)) > 0 and int(m.group(2)) == 0 for m in w),
              'sun map world: %s' % [(m.group(1), m.group(2)) for m in w])
        lay = [m for m in (RE_SML.search(l) for l in lines) if m]
        check(len(lay) > 0 and int(lay[-1].group(1)) > 0, 'layers line with world texels')
        coh = [m for m in (RE_SMC.search(l) for l in lines) if m]
        check(len(coh) > 0, 'coherence line')
        if coh:
            g = coh[-1].groups()
            inside, found, worst, zerr, tris = int(g[1]), int(g[2]), float(g[3]), float(g[6]), int(g[9])
            check(inside > 0 and found >= 0.8 * inside, 'characters found %d of %d inside' % (found, inside))
            check(worst <= 2.0, 'nearest character texel within 2 px (worst %.1f)' % worst)
            check(zerr < 1e-4, 'vertex z = PROJ z (err %g)' % zerr)
            check(tris > 0, 'world layer triangles %d' % tris)
        chs = [m for m in (RE_SMCH.search(l) for l in lines) if m]
        bad = [m.group(1) for m in chs if m.group(3) and not m.group(4)]
        check(not bad, 'every lit character has world below %s' % bad[:3])
        faults = [l for l in lines if 'crash: first fault' in l]
        check(not faults, 'no faults (%d)' % len(faults))
        print('sun_check: %s' % ('PASS' if not fails else 'FAIL'))
        return 0 if not fails else 1

    # world_geo
    totals = [RE_WG.search(l) for l in lines]
    totals = [m for m in totals if m]
    check(len(totals) > 0, 'world_geo totals present')
    box = None
    for m in totals:
        g = m.groups()
        check(int(g[4]) == 0 and int(g[3]) > 0, 'world walk: %s polys %s tris, unreadable %s' % (g[1], g[3], g[4]))
        box = [float(x) for x in g[5:11]]
    sites, inside, outside = {}, 0, []
    for l in lines:
        if RE_FRAME.search(l):
            sites = {}
        m = RE_GROUP.search(l)
        if m:
            sites[m.group(1)] = m.group(2).split()
            continue
        m = RE_WORLD.search(l)
        if m and box:
            s = sites.get(m.group(1), [])
            if WORLD_SITE not in s or (s and s[0] == MODEL_SITE):
                continue
            b = [float(x) for x in m.groups()[1:]]
            ok = all(b[i] >= box[i] - 8 for i in range(3)) and all(b[3 + i] <= box[3 + i] + 8 for i in range(3))
            if ok:
                inside += 1
            else:
                outside.append('g%s %s' % (m.group(1), b))
    check(inside > 0 and not outside, 'census world groups inside the walked world box: %d in, %d out %s'
          % (inside, len(outside), outside[:3]))

    # caster_class
    cc_all = [m for m in (RE_CC.search(l) for l in lines) if m]
    cc = [m for m in cc_all if a.character.lower() in m.group(1).lower()]
    check(len(cc) > 0, 'caster_class line for %s' % a.character)
    if cc:
        nodes, anims = int(cc[0].group(2)), int(cc[0].group(5))
        check(nodes > 1 and anims > 1, '%s nodes %d anims %d (skeleton + animations)' % (a.character, nodes, anims))

    # object_list
    if a.objects:
        heads = [m for m in (RE_OL.search(l) for l in lines) if m]
        check(len(heads) > 0, 'object_list listings present (%d)' % len(heads))
        check(all(m.group(4) == 'ok' for m in heads), 'object_list layout ok in every listing')
        objs = [m for m in (RE_OBJ.search(l) for l in lines) if m]
        chars = {m.group(1).lower() for m in objs if m.group(2) == 'char'}
        props = {m.group(1).lower() for m in objs if m.group(2) == 'prop'}
        check(any(a.character.lower() in c for c in chars), '%s listed as char' % a.character)
        check(not any(a.character.lower() in p for p in props), '%s never listed as prop' % a.character)
        prop_chars = sorted(c for c in chars if 'props' in re.split(r'[/\\]', c))
        check(not prop_chars, 'no props/ model classed as char %s' % prop_chars[:4])
        drawn = {m.group(1).lower() for m in cc_all}
        undrawn = sorted(props - drawn)
        check(len(props) > 0 and len(undrawn) > 0, 'props listed %d, never drawn %d %s'
              % (len(props), len(undrawn), undrawn[:4]))
        print('  info chars: %s' % sorted(chars))

    faults = [l for l in lines if 'crash: first fault' in l]
    check(not faults, 'no faults (%d)' % len(faults))

    print('sun_check: %s' % ('PASS' if not fails else 'FAIL'))
    return 0 if not fails else 1


if __name__ == '__main__':
    sys.exit(main())
