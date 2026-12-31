"""Contact sheets of the water preview (F5.7g): old look over new look, one column per heading, per pitch.

build\\bin\\Release\\ddraw11_tests.exe <dir> --water-preview [texture.bgra]   writes <dir>\\water_*.bgra (800 x 600)
py -3 tools/water_sheet.py <dir> [--full p25_h090]   writes <dir>\\sheet_p<pitch>.png, prints spread per heading
Spread = standard deviation of the water's luminance (the relief one sees); highlight = share of pixels >= 170.
"""
import glob
import os
import sys

import numpy as np
from PIL import Image


def load(path):
    a = np.fromfile(path, np.uint8).reshape(600, 800, 4)
    return a[:, :, 2::-1]


def main(argv):
    d = argv[0]
    if '--full' in argv:
        k = argv[argv.index('--full') + 1]
        both = [load(os.path.join(d, f'water_{s}_{k}.bgra')) for s in ('old', 'new')]
        Image.fromarray(np.hstack(both)).save(os.path.join(d, f'full_{k}.png'))
        return 0
    pitches = sorted({os.path.basename(p).split('_')[2] for p in glob.glob(os.path.join(d, 'water_new_*.bgra'))})
    for p in pitches:
        rows = []
        for s in ('old', 'new'):
            row, stats = [], []
            for f in sorted(glob.glob(os.path.join(d, f'water_{s}_{p}_h*.bgra'))):
                a = load(f)
                lum = a[320:].astype(float) @ (0.299, 0.587, 0.114)
                stats.append(f'{lum.mean():.0f}/{lum.std():.1f}/{100 * (lum >= 170).mean():.1f}%')
                row.append(np.asarray(Image.fromarray(a).resize((400, 300), Image.LANCZOS)))
            rows += [np.hstack(row[:4]), np.hstack(row[4:])]
            print(p, s, 'mean/spread/highlight:', ' '.join(stats))
        Image.fromarray(np.vstack(rows)).save(os.path.join(d, f'sheet_{p}.png'))
    return 0 if pitches else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
