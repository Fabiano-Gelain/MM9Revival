"""Builds site/img: the launcher's look, the launcher's pages and the before/after pictures (F7.1a, D603, D604).

py -3 tools/site_images.py [--game <dir>] [--only art,launcher,pairs]
Sources: the installed game's art (ART.REZ, LOCALART.REZ), build/bin/Release/MM9Revival.exe with the shipped ini, and the
captures of tools/site_shots.ps1 in re/captures/site (lossless BMP, not in Git). Run it again after new captures or a
new version. Every picture gets a page size (<name>.webp) and, when larger, the full capture (<name>_full.webp).
"""
import argparse
import io
import os
import shutil
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rez import Rez  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'site', 'img')
CAP = os.path.join(ROOT, 're', 'captures', 'site')
GAME = r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'
PAGE_W = 1280

# name: (original renderer, mod)
PAIRS = {
    'isle': ('original/auto/gog_Site1_w00300', 'rock/mod/auto/ourswide_Site1_w00300_hi'),
    'street': ('original/auto/gog_Site2_w00300', 'mod/auto/ourswide_Site2_w00300_hi'),
    'ship': ('original/auto/gog_Site4_w00300', 'mod/auto/ourswide_Site4_w00300_hi'),
    'fountain': ('original/auto/gog_Site5_w00300', 'mod/auto/ourswide_Site5_w00300_hi'),
    'sewer': ('original/auto/gog_Site6_w00300', 'mod/auto/ourswide_Site6_w00300_hi'),
    'tavern': ('original/auto/gog_Site7_w00300', 'mod/auto/ourswide_Site7_w00300_hi'),
    'torchlight': ('original/auto/gog_Tocha_w00300', 'mod/auto/ourswide_Tocha_w00300_hi'),
    'loot': ('loot2/original/auto/gog_Loot_w00200', 'loot/mod/auto/ourswide_Loot_w00200_hi'),
    'map': ('map/original/auto/gog_quicksave_w00200', 'map/mod/auto/ourswide_quicksave_w00200_hi'),
    'saves': ('saves/original/auto/gog_@menu_w00120', 'saves/mod/auto/ourswide_@menu_w00120_hi'),
    'inventory': ('inventory/original/auto/gog_quicksave_w00200', 'inventory/mod/auto/ourswide_quicksave_w00200_hi'),
}
# Same frame, cut at the capture's own pixels: point textures without MSAA, then filtered with MSAA.
DETAIL = ('raw/auto/ourswide_Site2_w00300_hi', 'mod/auto/ourswide_Site2_w00300_hi', (1080, 330, 2180, 950))


def save(im, name, **kw):
    path = os.path.join(OUT, name)
    im.save(path, method=6, **kw)
    print('  %-26s %dx%d %d KB' % (name, im.width, im.height, os.path.getsize(path) // 1024))


def capture(path):
    return Image.open(os.path.join(CAP, *(path + '.bmp').split('/'))).convert('RGB')


def pairs():
    for name, (before, after) in PAIRS.items():
        save(capture(before), name + '_before.webp', quality=95)
        im = capture(after)
        save(im.resize((PAGE_W, PAGE_W * im.height // im.width), Image.LANCZOS), name + '_after.webp', quality=88)
        save(im, name + '_after_full.webp', quality=90)
    for path, name in zip(DETAIL, ('detail_before.webp', 'detail_after.webp')):
        save(capture(path).crop(DETAIL[2]), name, quality=93)


def read_art(archive, end):
    rz = Rez(archive)
    e = [e for e in rz.entries if e[0].upper().endswith(end)][0]
    a = np.array(Image.open(io.BytesIO(rz.read(e))).convert('RGBA'))
    rz.close()
    a[(a[..., 0] < 40) & (a[..., 1] > 215) & (a[..., 2] > 215)] = 0  # the key color
    return Image.fromarray(a)


def glyphs(sheet):
    """Columns with ink, one run per glyph; full columns are separators."""
    al = np.array(sheet)[..., 3] > 0
    e = np.flatnonzero(np.diff(np.r_[0, (al.any(0) & ~al.all(0)).astype(int), 0]))
    return list(zip(e[::2], e[1::2]))


def text(sheet, indices, space):
    runs = glyphs(sheet)
    parts = [sheet.crop((int(runs[i][0]), 0, int(runs[i][1]), sheet.height)) if i is not None else None for i in indices]
    im = Image.new('RGBA', (sum(p.width + 1 if p else space for p in parts), sheet.height), 0)
    x = 0
    for p in parts:
        if p:
            im.alpha_composite(p, (x, 0))
        x += p.width + 1 if p else space
    return im.crop(im.getbbox())


def halo(im, r, k, off):
    pad = 4 * r
    g = Image.new('L', (im.width + 2 * pad, im.height + 2 * pad), 0)
    g.paste(im.getchannel('A'), (pad, pad))
    g = g.filter(ImageFilter.GaussianBlur(r)).point(lambda v: min(235, int(v * k)))
    dark = Image.new('RGBA', g.size, (20, 10, 4, 0))
    dark.putalpha(g)
    out = Image.new('RGBA', g.size, 0)
    out.alpha_composite(dark)
    out.alpha_composite(dark.crop((0, 0, g.width - off, g.height - off)), (off, off))
    out.alpha_composite(im, (pad, pad))
    return out


def title(name_sheet, light_sheet, k=2.4):
    """The launcher's title: 'Revival' in the name font, the game's name above its lowercase letters."""
    big = text(name_sheet, [31 + ord('R') - 65] + [62 + ord(c) - 97 for c in 'evival'], 22)
    a = np.array(big).astype(float)
    light = (a[..., :3].mean(2) > 90)[..., None]
    a[..., :3] = np.where(light, a[..., :3] * .35 + np.array([250, 232, 190]) * .65, a[..., :3])
    big = Image.fromarray(a.clip(0, 255).astype('uint8'))
    cap = glyphs(name_sheet)[31 + ord('R') - 65]
    cap_w = int((cap[1] - cap[0] + 1) * k)
    big = big.resize((int(big.width * k), int(big.height * k)), Image.LANCZOS)
    small = text(light_sheet, [None if c == ' ' else ord(c) - 33 for c in 'Might and Magic IX'], 5)
    small = small.resize((int(small.width * k * .87), int(small.height * k * .87)), Image.LANCZOS)
    big, small = halo(big, 6, 2.6, 5), halo(small, 4, 2.6, 2)
    out = Image.new('RGBA', (max(big.width, cap_w + small.width), big.height + 10), 0)
    out.alpha_composite(big, (0, 10))
    out.alpha_composite(small, (cap_w + 8, 0))
    return out.crop(out.getbbox())


def seamless(im, m):
    """Tile whose last m columns and rows fade into the ones before its start."""
    a = np.array(im).astype(float)
    for _ in range(2):
        t = np.linspace(0, 1, m)[:, None, None]
        n = len(a) - m
        a = np.concatenate([a[n:] * (1 - t) + a[:m] * t, a[m:n]]).swapaxes(0, 1)
    return Image.fromarray(a.clip(0, 255).astype('uint8'))


def art(game):
    data = os.path.join(game, 'data')
    page = read_art(os.path.join(data, 'ART.REZ'), '/NOTEPAGEBG.PCX').convert('RGB')
    menu = read_art(os.path.join(data, 'LOCALART.REZ'), '/MAINMENUBG.PCX').convert('RGB')
    save(seamless(page.crop((56, 150, 744, 566)), 60), 'parchment.webp', quality=88)
    # Frame for CSS border-image: corners as they are, edges doubled with their mirror so that they repeat with no seam.
    # The lines of the page's own divider (y 131-145) stay out; the middle is never drawn, so it is left flat.
    a = np.array(page)
    mid = a[160:564, :]
    a = np.concatenate([a[:31], mid, mid[::-1], a[574:]])
    mid = a[:, 60:740]
    a = np.concatenate([a[:, :53], mid, mid[:, ::-1], a[:, 747:]], 1)
    a[31:-26, 53:-53] = (208, 174, 116)
    save(Image.fromarray(a), 'frame.webp', quality=90)
    save(menu.crop((250, 205, 730, 274)).resize((1920, 276), Image.LANCZOS), 'header.webp', quality=88)
    fonts = [read_art(os.path.join(data, 'ART.REZ'), '/' + n) for n in ('NAMEFONTA-128.PCX', 'MAINTEXTLIGHT128.PCX')]
    t = title(*fonts)
    save(t, 'title.webp', quality=92)
    cap = text(fonts[0], [31 + ord('R') - 65], 0)
    side = max(cap.size)
    icon = Image.new('RGBA', (side, side), 0)
    icon.alpha_composite(cap, ((side - cap.width) // 2, (side - cap.height) // 2))
    icon.resize((64, 64), Image.LANCZOS).save(os.path.join(OUT, 'icon.png'))


def launcher(game):
    """The launcher's tabs with the shipped settings: run on a small copy, so the player's own ini is not read."""
    tmp = tempfile.mkdtemp(prefix='mm9r_site_')
    try:
        for d in ('data', 'mm9revival'):
            os.makedirs(os.path.join(tmp, d))
        for n in ('ART.REZ', 'LOCALART.REZ'):
            shutil.copy(os.path.join(game, 'data', n), os.path.join(tmp, 'data', n))
        shutil.copy(os.path.join(ROOT, 'config', 'mm9revival.ini'), os.path.join(tmp, 'mm9revival', 'mm9revival.ini'))
        exe = os.path.join(ROOT, 'build', 'bin', 'Release', 'MM9Revival.exe')
        subprocess.run([exe, '--game', tmp, '--pages', tmp], check=True, timeout=30)
        for i, n in enumerate(('graphics', 'effects', 'gameplay')):
            save(Image.open(os.path.join(tmp, 'page%d.bmp' % i)), 'launcher_%s.webp' % n, quality=94)
    finally:
        shutil.rmtree(tmp)


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument('--game', default=os.environ.get('MM9_GAME', GAME))
    ap.add_argument('--only', default='art,launcher,pairs')
    a = ap.parse_args(argv)
    os.makedirs(OUT, exist_ok=True)
    for part in a.only.split(','):
        print(part)
        {'art': lambda: art(a.game), 'launcher': lambda: launcher(a.game), 'pairs': pairs}[part]()
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
