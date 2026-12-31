"""Read the baked lightmaps (light animations) of extracted world .DAT files (world version 66).

Usage: py -3 tools/wlight.py <dir with *.DAT or one .DAT>
       py -3 tools/wlight.py --runtime <world_lm_<n>.bin> <WORLD.DAT>   (exit 0 = every texel matches)
Layout (F5.6a, BOOTCAMP.DAT bytes + d3d.ren 0x100607d0 / 0x1005f8a0 / 0x1005dff0):
  header dword 1 = file offset of the light animation section; at that offset: dword polygons with lightmaps
  (total over animations), dword animation count, dword data size, then per animation: word name length, name,
  dword ?, dword frames, dword polygons, then polygons x (word world model, word polygon), then per frame and per
  polygon: dword size + RLE bytes. RLE (d3d.ren 0x1005dff0): word w; bit 15 set -> run of the next byte's count of
  w & 0x7fff, else one texel w; texels are X1R5G5B5, at most 1024 (32 x 32) per polygon.
"""
import glob
import os
import struct
import sys


def rle_decode(b):
    out = []
    i = 0
    while i < len(b):
        w = struct.unpack_from('<H', b, i)[0]
        i += 2
        if w & 0x8000:
            out.extend([w & 0x7fff] * b[i])
            i += 1
        else:
            out.append(w)
        if len(out) > 1024:
            raise ValueError('RLE run past 1024 texels')
    return out


def read_light_anims(d):
    """Return (header, anims); anim = dict(name, unk, polys [(model, poly)], frames [[bytes per poly]])."""
    o = struct.unpack_from('<I', d, 8)[0]
    total, count, size = struct.unpack_from('<3I', d, o)
    o += 12
    anims = []
    for _ in range(count):
        pre_polys, pre_frames = struct.unpack_from('<2I', d, o)
        o += 8
        n = struct.unpack_from('<H', d, o)[0]
        name = d[o + 2:o + 2 + n].decode('latin1')
        o += 2 + n
        unk, nframes, npolys = struct.unpack_from('<3I', d, o)
        if (npolys, nframes) != (pre_polys, pre_frames):
            raise ValueError('anim header mismatch %s' % ((pre_polys, pre_frames, npolys, nframes),))
        o += 12
        polys = [struct.unpack_from('<2H', d, o + 4 * i) for i in range(npolys)]
        o += 4 * npolys
        frames = []
        for _f in range(nframes):
            fr = []
            for _p in range(npolys):
                sz = struct.unpack_from('<I', d, o)[0]
                fr.append(d[o + 4:o + 4 + sz])
                o += 4 + sz
            frames.append(fr)
        anims.append({'name': name, 'unk': unk, 'polys': polys, 'frames': frames})
    return (total, count, size), anims, o


def engine_convert(t):
    """d3d.ren pixel converter (0x1006ee40, LUTs 0x100739e0): 5 bits -> floor(v*255/31) -> floor(e*31/255) per
    channel; the page holds this, one step darker than the file for 1..30 (run f56a_lm)."""
    out = 0
    for sh in (10, 5, 0):
        v = (t >> sh) & 31
        out |= ((v * 255 // 31) * 31 // 255) << sh
    return out


def read_runtime(d):
    """Parse a world_lm dump (src/game/world_lm.cpp): (grid, models, [poly dict])."""
    if d[:4] != b'WLM1':
        raise ValueError('not a world_lm dump')
    models, grid = struct.unpack_from('<If', d, 4)
    o = 12
    polys = []
    while o < len(d):
        m, i, pflags, nv, sflags = struct.unpack_from('<4HI', d, o)
        o += 12
        plane = struct.unpack_from('<4f', d, o)
        o += 16
        origin = struct.unpack_from('<3f', d, o)
        o += 12
        w, h, px, py = d[o:o + 4]
        o += 4
        page, nanim = struct.unpack_from('<2I', d, o)
        o += 8
        anims = [struct.unpack_from('<2H', d, o + 4 * k) for k in range(nanim)]
        o += 4 * nanim
        verts = [struct.unpack_from('<3f', d, o + 12 * k) for k in range(nv)]
        o += 12 * nv
        texels = None
        if page:
            texels = list(struct.unpack_from('<%dH' % (w * h), d, o))
            o += 2 * w * h
        polys.append({'model': m, 'index': i, 'flags': pflags, 'sflags': sflags, 'plane': plane, 'origin': origin,
                      'w': w, 'h': h, 'px': px, 'py': py, 'page': page, 'anims': anims, 'verts': verts,
                      'texels': texels})
    return grid, models, polys


def compare_runtime(dump, dat):
    """Every lightmapped polygon of the dump against the world file's BASE frame; returns a summary dict."""
    grid, models, polys = read_runtime(dump)
    _hdr, anims, _end = read_light_anims(dat)
    base = {}
    for a in anims[:1]:
        for (m, i), b in zip(a['polys'], a['frames'][0]):
            base[(m, i)] = rle_decode(b)
    r = {'grid': grid, 'polys': len(polys), 'lm': 0, 'match': 0, 'size_diff': 0, 'texel_diff': 0, 'missing': 0,
         'unread': 0, 'empty': 0, 'file_polys': len(base), 'first_diff': None}
    seen = set()
    for p in polys:
        if p['texels'] is None:
            continue
        if p['w'] * p['h'] == 0:
            r['empty'] += 1
            continue
        r['lm'] += 1
        key = (p['model'], p['index'])
        seen.add(key)
        f = base.get(key)
        if f is None:
            r['missing'] += 1
            continue
        if any(t == 0xffff for t in p['texels']) and all(t == 0xffff for t in p['texels']):
            r['unread'] += 1
            continue
        if len(f) != p['w'] * p['h']:
            r['size_diff'] += 1
            continue
        diff = sum(1 for a, b in zip(f, p['texels']) if engine_convert(a & 0x7fff) != (b & 0x7fff))
        if diff:
            r['texel_diff'] += 1
            if r['first_diff'] is None:
                r['first_diff'] = (key, f[:8], p['texels'][:8])
        else:
            r['match'] += 1
    r['file_only'] = len(set(base) - seen)
    return r


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    if sys.argv[1] == '--runtime':
        r = compare_runtime(open(sys.argv[2], 'rb').read(), open(sys.argv[3], 'rb').read())
        print('runtime grid %.1f polys %u lightmapped %u | file polys %u | match %u size_diff %u texel_diff %u '
              'missing %u unread %u file_only %u empty (0x0) %u' % (r['grid'], r['polys'], r['lm'], r['file_polys'], r['match'],
                                                     r['size_diff'], r['texel_diff'], r['missing'], r['unread'],
                                                     r['file_only'], r['empty']))
        if r['first_diff']:
            print('first diff', r['first_diff'])
        ok = r['lm'] and r['match'] == r['lm'] and not r['file_only']
        return 0 if ok else 1
    p = sys.argv[1]
    files = [p] if os.path.isfile(p) else sorted(glob.glob(os.path.join(p, '*.DAT')))
    for fn in files:
        d = open(fn, 'rb').read()
        hdr, anims, end = read_light_anims(d)
        texels = 0
        bad = 0
        for a in anims:
            for fr in a['frames']:
                for b in fr:
                    try:
                        texels += len(rle_decode(b))
                    except (ValueError, IndexError, struct.error):
                        bad += 1
        print('%s polys %u anims %u size %u | end %u of %u | texels %u bad %u | %s' % (
            os.path.basename(fn), hdr[0], hdr[1], hdr[2], end, len(d), texels, bad,
            ', '.join('%s(f%u p%u u%u)' % (a['name'], len(a['frames']), len(a['polys']), a['unk']) for a in anims)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
