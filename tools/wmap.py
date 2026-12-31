"""Map screen geometry check (docs/research/map_screen.md): the game's world -> map image transform, offline.

py -3 tools/wmap.py limits <worlds dir> <maps dir>                      box, image size, world units per pixel
py -3 tools/wmap.py overlay <worlds dir> <maps dir> <WORLD> <IMAGE> <out.png> [ylo yhi]
    the image beside itself with the world's walls projected on it in red; ylo/yhi = one floor only
Extract first: tools/rez.py extract WORLDS.REZ (--grep .DAT) and ART.REZ (--grep MAPSCREENS).
"""
import os
import struct
import sys

from PIL import Image, ImageDraw

import wgeom

# Worlds whose map image has both axes flipped (cshell 0x10020210).
FLIPPED = {'STURMFORD', 'DRANGHEIM', 'GUBERLAND', 'ISLEOFASHES', 'THJORGARD', 'FROSGARD', 'THRONHEIM', 'LINDISFARNE',
           'YORWICK', 'DRANGHEIMCITY', 'FROSGARDCITY', 'STURMFORDCITY', 'THRONHEIMCITY'}


def world_box(d):
    """Min and max corner from the world file header (after the info string and the lightmap grid size)."""
    n = struct.unpack_from('<I', d, 44)[0]
    return struct.unpack_from('<6f', d, 48 + n + 4)


def limits(box):
    """What the server sends in message 0x86: min x, max x, min z, max z, 100 units inside the box, as ints."""
    return int(box[0]) + 100, int(box[3]) - 100, int(box[2]) + 100, int(box[5]) - 100


def to_pixel(x, z, lim, size, flipped):
    mnx, mxx, mnz, mxz = lim
    u = int((x + abs(mnx)) * (size[0] / (abs(mnx) + mxx)))
    v = int((z + abs(mnz)) * (size[1] / (abs(mnz) + mxz)))
    return (size[0] - u, v) if flipped else (u, size[1] - v)


def cmd_limits(worlds, maps):
    images = {f[:-4].upper(): f for f in os.listdir(maps)}
    for f in sorted(os.listdir(worlds)):
        if not f.upper().endswith('.DAT'):
            continue
        w = f[:-4].upper()
        with open(os.path.join(worlds, f), 'rb') as h:
            lim = limits(world_box(h.read(8192)))
        img = images.get(w) or images.get(w + 'A')
        if not img:
            print(f'{w} {lim} no map image')
            continue
        size = Image.open(os.path.join(maps, img)).size
        ux, uz = (abs(lim[0]) + lim[1]) / size[0], (abs(lim[2]) + lim[3]) / size[1]
        print(f'{w} {lim} {size[0]}x{size[1]} units/px {ux:.1f} {uz:.1f}{" flipped" if w in FLIPPED else ""}')


def cmd_overlay(worlds, maps, world, image, out, lo=-1e9, hi=1e9):
    with open(os.path.join(worlds, world + '.DAT'), 'rb') as h:
        d = h.read()
    lim = limits(world_box(d))
    im = Image.open(os.path.join(maps, image + '.PCX')).convert('RGB')
    over = im.copy()
    dr = ImageDraw.Draw(over)
    for m in wgeom.read_world(d)['models']:
        if m['name'].lower().startswith(('vis', 'sky')):
            continue
        for p in m['polies']:
            if abs(m['planes'][m['surfaces'][p['surface']]['plane']][1]) > 0.3:
                continue  # walls only
            v = wgeom.poly_positions(m, p)
            if max(q[1] for q in v) < lo or min(q[1] for q in v) > hi:
                continue
            dr.line([to_pixel(q[0], q[2], lim, im.size, world.upper() in FLIPPED) for q in v], fill=(255, 0, 0))
    pair = Image.new('RGB', (2 * im.width, im.height))
    pair.paste(im, (0, 0))
    pair.paste(over, (im.width, 0))
    pair.save(out)


if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == 'limits':
        cmd_limits(*a[1:])
    elif len(a) in (6, 8) and a[0] == 'overlay':
        cmd_overlay(*a[1:6], *(float(v) for v in a[6:]))
    else:
        sys.exit(__doc__)
