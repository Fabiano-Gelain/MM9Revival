"""Read the world geometry (world models: planes, surfaces, polygons, points) of extracted world .DAT files.

Usage: py -3 tools/wgeom.py <dir with *.DAT or one .DAT>                 (summary per world, exit 1 on a parse error)
       py -3 tools/wgeom.py --runtime <world_lm_<n>.bin> <WORLD.DAT>   (reader against a world_lm dump; exit 0 = equal)
Layout (F5.6f, lithtech.exe world loader 0x41f499 header / 0x41fbe9 world / 0x41ff70 per model, world version 66):
  file: dword 66, dword objects offset, dword light animation offset, 8 dwords 0, dword info length + info text,
  dword grid (LMGridSize, float), vec3 box min, vec3 box max, world tree (0x46d8b5: recursive, not parsed here),
  dword model count, then per model: dword file offset of the next model, model block.
  model block (0x41ff70): 8 dwords, dword flags, dword ?, word length + name, then counts: points, planes, surfaces,
  user portals, polygons, leaves, ?, leaf list bytes, leaf lists, nodes, sections, ?; vec3 min, max, translation;
  dword texture name bytes, dword texture count, NUL-ended names; per polygon byte vertex count + byte extra count;
  leaves; planes (vec3 normal, float dist); surfaces; polygons; nodes; user portals; points (vec3 + vec3); then
  data the reader skips by the next-model offset.
Strings are word length + text. Vectors are 3 floats.
"""
import glob
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wlight  # noqa: E402


class R:
    def __init__(self, d, o=0):
        self.d = d
        self.o = o

    def u8(self):
        self.o += 1
        return self.d[self.o - 1]

    def u16(self):
        self.o += 2
        return struct.unpack_from('<H', self.d, self.o - 2)[0]

    def u32(self):
        self.o += 4
        return struct.unpack_from('<I', self.d, self.o - 4)[0]

    def f32(self):
        self.o += 4
        return struct.unpack_from('<f', self.d, self.o - 4)[0]

    def vec(self):
        self.o += 12
        return struct.unpack_from('<3f', self.d, self.o - 12)

    def string(self):
        n = self.u16()
        self.o += n
        return self.d[self.o - n:self.o].decode('latin1')


def find_models(d):
    """Model count and the offset of the first next-model dword: the world tree has no length, so the model
    list is found as the first offset whose chain of next-model offsets walks forward and ends before the
    objects section (dword 1 of the header)."""
    objects = struct.unpack_from('<I', d, 4)[0]
    start = 48 + struct.unpack_from('<I', d, 44)[0] + 4 + 24
    for p in range(start, objects - 8):
        n = struct.unpack_from('<I', d, p)[0]
        if not 1 <= n <= 4096:
            continue
        pos = p + 4
        ok = True
        for _ in range(n):
            nxt = struct.unpack_from('<I', d, pos)[0]
            if not pos + 4 + 64 < nxt <= objects:
                ok = False
                break
            pos = nxt
        if ok and pos == objects:
            return n, p + 8
    raise ValueError('model list not found')


def read_model(d, o):
    """One model block at o (after its next-model dword); returns a dict and the offset reached."""
    r = R(d, o)
    hdr = [r.u32() for _ in range(8)]
    m = {'hdr': hdr, 'flags': r.u32(), 'unk_dc': r.u32(), 'name': r.string()}
    keys = ('points', 'planes', 'surfaces', 'uportals', 'polies', 'leaves', 'unk98', 'leafbytes', 'leaflists',
            'nodes', 'sections', 'unk6c')
    c = {k: r.u32() for k in keys}
    m['counts'] = c
    m['min'], m['max'], m['translation'] = r.vec(), r.vec(), r.vec()
    _tbytes = r.u32()
    ntex = r.u32()
    tex = []
    for _ in range(ntex):
        e = d.index(b'\0', r.o)
        tex.append(d[r.o:e].decode('latin1'))
        r.o = e + 1
    m['textures'] = tex
    vc = [(r.u8(), r.u8()) for _ in range(c['polies'])]
    m['leaves'] = []  # per leaf: [(user portal index, packed visible-leaf bits)]; list 0 is always drawn
    for _ in range(c['leaves']):
        n = r.u16()
        if n == 0xffff:
            m['leaves'].append(m['leaves'][r.u16()])
        else:
            lists = []
            for _ in range(n):
                portal, sz = r.u16(), r.u16()
                lists.append((portal, d[r.o:r.o + sz]))
                r.o += sz
            m['leaves'].append(lists)
        k = r.u32()
        r.o += 4 * k
        r.u32()
    m['planes'] = []
    for _ in range(c['planes']):
        m['planes'].append(r.vec() + (r.f32(),))
    m['surfaces'] = []
    for _ in range(c['surfaces']):
        s = {'O': r.vec(), 'P': r.vec(), 'Q': r.vec(), 'tex': r.u16(), 'plane': r.u32(), 'flags': r.u32(),
             'b44': r.u8(), 'b46': r.u8(), 'b45': r.u8(), 'b47': r.u8()}
        if r.u8() == 1:
            s['effect'] = (r.string(), r.string())
        s['w3c'] = r.u16()
        m['surfaces'].append(s)
    m['polies'] = []
    for i in range(c['polies']):
        p = {'O': r.vec(), 'w': r.u16(), 'h': r.u16()}
        na = r.u16()
        p['anims'] = [(r.u16(), r.u16()) for _ in range(na)]
        p['surface'] = r.u32()
        a, b = vc[i]
        p['nv'] = a
        p['verts'] = []
        for _ in range(a + b):
            pt = r.u16()
            p['verts'].append((pt, r.u8(), r.u8(), r.u8()))
        m['polies'].append(p)
    m['nodes'] = []
    for _ in range(c['nodes']):
        m['nodes'].append((r.u32(), r.u16(), r.u32(), r.u32()))
    m['uportals'] = []
    for _ in range(c['uportals']):
        m['uportals'].append({'name': r.string(), 'unk4': r.u32(), 'index': r.u16(), 'center': r.vec(),
                              'half': r.vec()})
    m['points'] = []
    for _ in range(c['points']):
        m['points'].append((r.vec(), r.vec()))
    return m, r.o


def read_world(d):
    """All models of a world file: {'grid', 'info', 'models': [model dict]}."""
    if struct.unpack_from('<I', d, 0)[0] != 66:
        raise ValueError('not a version 66 world')
    r = R(d, 44)
    n = r.u32()
    info = d[r.o:r.o + n].decode('latin1')
    r.o += n
    grid = r.f32()
    count, o = find_models(d)
    models = []
    for _ in range(count):
        nxt = struct.unpack_from('<I', d, o - 4)[0]
        m, end = read_model(d, o)
        m['end'], m['next'] = end, nxt
        models.append(m)
        o = nxt + 4
    return {'grid': grid, 'info': info, 'models': models}


def poly_positions(m, p):
    """World positions of the polygon's own vertices (the extra ones are skipped as the engine draws them)."""
    return [m['points'][v[0]][0] for v in p['verts'][:p['nv']]]


def compare_runtime(dump, dat, tol=1e-3):
    """Every polygon of a world_lm dump against the reader: plane, lightmap origin, size, vertices, surface flags."""
    _grid, _models, polys = wlight.read_runtime(dump)
    w = read_world(dat)
    r = {'polys': len(polys), 'equal': 0, 'missing': 0, 'first_diff': None, 'diff': {}}

    def near(a, b):
        return len(a) == len(b) and all(abs(x - y) <= tol * max(1.0, abs(x)) for x, y in zip(a, b))

    for q in polys:
        if q['model'] >= len(w['models']) or q['index'] >= len(w['models'][q['model']]['polies']):
            r['missing'] += 1
            continue
        m = w['models'][q['model']]
        p = m['polies'][q['index']]
        s = m['surfaces'][p['surface']]
        bad = []
        if not near(m['planes'][s['plane']], q['plane']):
            bad.append('plane')
        if not near(p['O'], q['origin']):
            bad.append('origin')
        if (p['w'] & 0xff, p['h'] & 0xff) != (q['w'], q['h']):
            bad.append('size')
        pos = poly_positions(m, p)
        if len(pos) != len(q['verts']) or not all(near(a, b) for a, b in zip(pos, q['verts'])):
            bad.append('verts')
        if (s['flags'] & 0x1fffffff) != (q['sflags'] & 0x1fffffff):
            bad.append('sflags')
        if bad:
            for b in bad:
                r['diff'][b] = r['diff'].get(b, 0) + 1
            if r['first_diff'] is None:
                r['first_diff'] = ((q['model'], q['index']), bad)
        else:
            r['equal'] += 1
    return r


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    if sys.argv[1] == '--runtime':
        r = compare_runtime(open(sys.argv[2], 'rb').read(), open(sys.argv[3], 'rb').read())
        print('wgeom runtime polys %u equal %u missing %u diff %s first %s' % (
            r['polys'], r['equal'], r['missing'], r['diff'], r['first_diff']))
        return 0 if r['polys'] and r['equal'] == r['polys'] else 1
    p = sys.argv[1]
    files = [p] if os.path.isfile(p) else sorted(glob.glob(os.path.join(p, '*.DAT')))
    bad = 0
    for fn in files:
        try:
            w = read_world(open(fn, 'rb').read())
        except (ValueError, IndexError, struct.error) as e:
            print('%s ERROR %s' % (os.path.basename(fn), e))
            bad += 1
            continue
        ms = w['models']
        print('%s grid %.0f models %u polies %u points %u surfaces %u overrun %u' % (
            os.path.basename(fn), w['grid'], len(ms), sum(len(m['polies']) for m in ms),
            sum(len(m['points']) for m in ms), sum(len(m['surfaces']) for m in ms),
            sum(1 for m in ms if m['end'] > m['next'])))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
