"""2D filter contact sheet (F4.1c, D83, D85).

Reads the internal-resolution shots of an ab_run with the oursui_<mode> variants
(<dir>/oursui_<mode>_<save>_w<frame>_hi.bmp) and writes, per shot frame, one PNG: a row per crop, a column per
2D filter mode, each crop enlarged with nearest neighbour so the filter's own pixels stay visible.
Crops are given in logical pixels of the shot (600 high: 1067x600 at 16:9; the HUD is anchored to the screen width,
menus sit in the centered 800 block at x 133), scaled to the internal image; name@frame limits a crop to one frame.
Prints per crop and mode: mean gradient (sharpness: higher = crisper) and the share of pixels that differ from
bilinear by more than 8 levels.

Usage: py -3 tools/ui_filter_sheet.py <ab_run dir> [--crop name[@frame]:x,y,w,h ...] [--zoom 2] [--out <dir>]
Output: <out or dir>/ui_filter_sheet_w<frame>.png; stdout numbers.
"""
import argparse
import glob
import os
import re
import sys

from PIL import Image, ImageDraw, ImageChops, ImageStat

MODES = ["point", "bilinear", "sharp", "bicubic", "lanczos"]


def canvas_box(img, x, y, w, h):
    """Logical rect (600 high) -> internal image pixel box."""
    k = img.size[1] / 600.0
    return (round(x * k), round(y * k), round((x + w) * k), round((y + h) * k))


def sharpness(img):
    g = img.convert("L")
    dx = ImageChops.difference(g, g.transform(g.size, Image.AFFINE, (1, 0, 1, 0, 1, 0)))
    dy = ImageChops.difference(g, g.transform(g.size, Image.AFFINE, (1, 0, 0, 0, 1, 1)))
    return (ImageStat.Stat(dx).mean[0] + ImageStat.Stat(dy).mean[0]) / 2.0


def differ_share(a, b, tol=8):
    d = ImageChops.difference(a.convert("RGB"), b.convert("RGB")).convert("L")
    hist = d.histogram()
    n = sum(hist)
    return 100.0 * sum(hist[tol + 1:]) / n if n else 0.0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--crop", action="append", default=[], help="name[@frame]:x,y,w,h, logical pixels")
    ap.add_argument("--zoom", type=int, default=2)
    ap.add_argument("--out", default="")
    a = ap.parse_args()
    crops = []
    for c in a.crop or ["full:0,0,800,600"]:
        name, _, r = c.partition(":")
        name, _, fr = name.partition("@")
        crops.append((name, int(fr) if fr else None, [int(v) for v in r.split(",")]))
    shots = {}
    for p in glob.glob(os.path.join(a.dir, "oursui_*_hi.bmp")):
        m = re.match(r"oursui_([a-z]+)_(.+)_w(\d+)_hi\.bmp$", os.path.basename(p))
        if m and m.group(1) in MODES:
            shots.setdefault((m.group(2), int(m.group(3))), {})[m.group(1)] = p
    if not shots:
        print("no oursui_<mode>_*_hi.bmp shots in", a.dir)
        return 1
    out = a.out or a.dir
    os.makedirs(out, exist_ok=True)
    for (save, frame), by_mode in sorted(shots.items()):
        modes = [m for m in MODES if m in by_mode]
        imgs = {m: Image.open(by_mode[m]).convert("RGB") for m in modes}
        tiles = []
        for name, only, (x, y, w, h) in crops:
            if only is not None and only != frame:
                continue
            row = {}
            for m in modes:
                full = name == "full"
                box = canvas_box(imgs[m], x, y, w, h) if not full else (0, 0) + imgs[m].size
                t = imgs[m].crop(box)
                row[m] = t
            base = row.get("bilinear")
            for m in modes:
                d = differ_share(row[m], base) if base is not None else 0.0
                print(f"{save} w{frame} {name:12s} {m:9s} sharpness {sharpness(row[m]):6.2f}  differs from bilinear {d:5.1f}%")
            tiles.append((name, row))
        # Sheet: full images shrunk to 640 wide; crops zoomed.
        cells = []
        for name, row in tiles:
            cr = []
            for m in modes:
                t = row[m]
                if name == "full":
                    t = t.resize((640, round(640 * t.height / t.width)), Image.LANCZOS)
                else:
                    t = t.resize((t.width * a.zoom, t.height * a.zoom), Image.NEAREST)
                cr.append(t)
            cells.append(cr)
        pad, head = 8, 22
        col_w = [max(cells[r][c].width for r in range(len(cells))) for c in range(len(modes))]
        row_h = [max(t.height for t in r) for r in cells]
        W = sum(col_w) + pad * (len(modes) + 1)
        H = sum(row_h) + (head + pad) * len(cells) + pad
        sheet = Image.new("RGB", (W, H), (40, 40, 40))
        dr = ImageDraw.Draw(sheet)
        yy = pad
        for r, (name, _) in enumerate(tiles):
            xx = pad
            for c, m in enumerate(modes):
                dr.text((xx, yy + 4), f"{m}  ({name})", fill=(255, 255, 160))
                sheet.paste(cells[r][c], (xx, yy + head))
                xx += col_w[c] + pad
            yy += head + row_h[r] + pad
        path = os.path.join(out, f"ui_filter_sheet_{re.sub(r'[^A-Za-z0-9]', '_', save)}_w{frame}.png")
        sheet.save(path)
        print("sheet:", path, sheet.size)
    return 0


if __name__ == "__main__":
    sys.exit(main())
