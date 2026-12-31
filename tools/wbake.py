"""Predict a world's baked lightmaps from its geometry and light objects, and compare with the file (F5.6f).

Usage: py -3 tools/wbake.py <WORLD.DAT> [--falloff d3d|linear|quartic] [--no-shadow] [--no-sun] [--extrude U]
                            [--quant floor|round] [--skip Prefix,...]
                            [--ndl] [--inside] [--only Prefix,...] [--scale K] [--curve] [--sun ndl|flat|bias]
Defaults = the best measured MM9 model (world_light.md): linear, no N.L, texel centres as is, world BSP blockers.
Model under test (LithTech preprocessor, rohit-n/lithtech tools/PreProcessor/LightMapMaker.cpp, see
docs/research/world_light.md): texel = AmbientLight + sum over lights of color x |BrightScale| x falloff x max(N.L, 0)
(spot: x linear cone in cosine; sun: InnerColor x BrightScale x max(-dir.N, 0) when the ray toward the sun first hits
a sky polygon); point lights culled at LightRadius and shadowed by one ray to the light (ClipLight); clamp 255, then
8 -> 5 bits. Texel (i, j) sits at O + (i P + j Q) grid / |P|^2 (d3d.ren 0x10060378), P, Q from the engine axis table.
Output: per light kind and overall, the error in 5-bit steps (median, mean |e|, share within 1) on texels a light
reaches unblocked ("lit"), on texels no light reaches ("ambient"), and on all texels.
"""
import math
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wgeom  # noqa: E402
import wlight  # noqa: E402
import wprops  # noqa: E402

SURF_SKY = 0x10       # SkyMarker surfaces (BOOTCAMP census, F5.6f)
SURF_INVISIBLE = 0x4  # Invisible / soundonly surfaces
SURF_LIGHTMAP = 0x80  # d3d.ren 0x100607d0

# Engine axis table (lithtech.exe 0x49d850, world_light.md): (axis normal, up)
AXES = [((0, 1, 0), (0, 0, -1)), ((0, -1, 0), (0, 0, 1)), ((0, 0, 1), (0, 1, 0)), ((0, 0, -1), (0, -1, 0)),
        ((1, 0, 0), (0, -1, 0)), ((-1, 0, 0), (0, -1, 0))]


def lm_axes(n):
    """P, Q of a lightmap plane (lithtech.exe 0x4351bc / 0x435208): P = up x N, Q = N x P."""
    n = np.asarray(n, float)
    k = max(range(6), key=lambda i: float(np.dot(n, AXES[i][0])))
    up = np.asarray(AXES[k][1], float)
    p = np.cross(up, n)
    return p, np.cross(n, p)


def objects(d, cls):
    key = struct.pack('<H', len(cls)) + cls.encode()
    out = []
    i = d.find(key)
    while i >= 0:
        p = wprops.read_props(d, i + len(key))
        if p and 'Name' in p:
            out.append(p)
        i = d.find(key, i + 1)
    return out


def forward(rot):
    """LithTech euler (pitch, yaw, roll) -> forward; pitch 90 deg = straight down (BOOTCAMP sun, sun_lighting.md)."""
    pitch, yaw = rot[0], rot[1]
    return np.array([math.sin(yaw) * math.cos(pitch), -math.sin(pitch), math.cos(yaw) * math.cos(pitch)])


def ambient_of(info):
    t = info.split('AmbientLight')
    if len(t) < 2:
        return np.zeros(3)
    v = t[1].replace(';', ' ').split()[:3]
    return np.array([float(x) for x in v])


NON_BLOCKERS = ('AITrk', 'AIBarrier', 'PerceptionBrush', 'InvisibleBrush', 'VisBSP')


def triangles(world, skip_flags=SURF_INVISIBLE, skip_models=NON_BLOCKERS, only=()):
    """Fan triangles of every polygon of the blocking models: (a, b, c arrays, sky flag per triangle)."""
    A, B, C, sky = [], [], [], []
    for m in world['models']:
        if m['name'].startswith(skip_models) or (only and not m['name'].startswith(only)):
            continue
        pts = [q[0] for q in m['points']]
        for p in m['polies']:
            s = m['surfaces'][p['surface']]
            if s['flags'] & skip_flags and not s['flags'] & SURF_SKY:
                continue
            v = [pts[x[0]] for x in p['verts'][:p['nv']]]
            for k in range(1, len(v) - 1):
                A.append(v[0])
                B.append(v[k])
                C.append(v[k + 1])
                sky.append(bool(s['flags'] & SURF_SKY))
    return np.array(A), np.array(B), np.array(C), np.array(sky)


def first_hit(orig, dirs, tmax, tri, chunk=4_000_000):
    """For each ray (orig[i], dirs[i], 0 < t < tmax[i]) the parameter and triangle of its first hit (inf, -1 if
    none); Moller-Trumbore, both faces."""
    A, B, C = tri[:3]
    e1, e2 = B - A, C - A
    n = len(orig)
    best = np.full(n, np.inf)
    who = np.full(n, -1)
    if len(A) == 0 or n == 0:
        return best, who
    step = max(1, chunk // len(A))
    for s in range(0, n, step):
        o = orig[s:s + step, None, :]
        dd = dirs[s:s + step, None, :]
        pv = np.cross(dd, e2[None])
        det = np.einsum('ijk,ijk->ij', np.broadcast_to(e1[None], pv.shape), pv)
        ok = np.abs(det) > 1e-9
        inv = np.where(ok, 1.0 / np.where(ok, det, 1), 0)
        tv = o - A[None]
        u = np.einsum('ijk,ijk->ij', tv, pv) * inv
        qv = np.cross(tv, np.broadcast_to(e1[None], tv.shape))
        v = np.einsum('ijk,ijk->ij', np.broadcast_to(dd, qv.shape), qv) * inv
        t = np.einsum('ijk,ijk->ij', np.broadcast_to(e2[None], qv.shape), qv) * inv
        hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t > 1e-3) & (t < tmax[s:s + step, None])
        t = np.where(hit, t, np.inf)
        k = np.argmin(t, axis=1)
        tb = t[np.arange(len(k)), k]
        best[s:s + step] = tb
        who[s:s + step] = np.where(np.isfinite(tb), k, -1)
    return best, who


def parallel_hits(orig, d, tri, cell=128.0):
    """First triangle hit by rays orig[i] + t d (0 < t < 1), all with the same direction: triangles and ray origins
    are bucketed in a 2D grid of the plane normal to d, each ray tests only its cell (-1 = no hit)."""
    u = np.cross(d, [0.0, 1.0, 0.0] if abs(d[1]) < 0.9 * np.linalg.norm(d) else [1.0, 0.0, 0.0])
    u /= np.linalg.norm(u)
    v = np.cross(d / np.linalg.norm(d), u)
    pu = np.stack([tri[k] @ u for k in range(3)], 1)
    pv = np.stack([tri[k] @ v for k in range(3)], 1)
    c0u, c1u = np.floor(pu.min(1) / cell).astype(int), np.floor(pu.max(1) / cell).astype(int)
    c0v, c1v = np.floor(pv.min(1) / cell).astype(int), np.floor(pv.max(1) / cell).astype(int)
    cells = {}
    for k in range(len(pu)):
        for a in range(c0u[k], c1u[k] + 1):
            for b in range(c0v[k], c1v[k] + 1):
                cells.setdefault((a, b), []).append(k)
    ru = np.floor(orig @ u / cell).astype(int)
    rv = np.floor(orig @ v / cell).astype(int)
    who = np.full(len(orig), -1)
    key = ru.astype(np.int64) * 1_000_003 + rv
    order = np.argsort(key, kind='stable')
    ks = key[order]
    bounds = np.nonzero(np.diff(ks))[0] + 1
    for grp in np.split(order, bounds):
        ids = cells.get((int(ru[grp[0]]), int(rv[grp[0]])))
        if not ids:
            continue
        ids = np.array(ids)
        sub = tuple(x[ids] for x in tri[:3])
        _t, w = first_hit(orig[grp], np.broadcast_to(d, (len(grp), 3)).copy(), np.full(len(grp), 1.0), sub)
        who[grp] = np.where(w >= 0, ids[np.maximum(w, 0)], -1)
    return who


def into_poly(x, v, n, inset=0.1):
    """Texel points outside the (convex) polygon v moved to its nearest boundary point, inset toward the centre
    (MovePointIntoPoly in the reference baker)."""
    out = np.zeros(len(x), bool)
    k = len(v)
    for e in range(k):
        a, b = v[e], v[(e + 1) % k]
        en = np.cross(b - a, n)  # outward or inward depending on winding; fixed below by the centroid
        c = v.mean(0)
        if np.dot(c - a, en) > 0:
            en = -en
        out |= (x - a) @ en > 1e-6
    if not out.any():
        return x
    y = x[out]
    best = None
    for e in range(k):
        a, b = v[e], v[(e + 1) % k]
        ab = b - a
        t = np.clip(((y - a) @ ab) / max(float(ab @ ab), 1e-9), 0, 1)
        q = a + t[:, None] * ab
        dd = np.linalg.norm(y - q, axis=1)
        best = (dd, q) if best is None else (np.where(dd < best[0], dd, best[0]),
                                             np.where((dd < best[0])[:, None], q, best[1]))
    q = best[1]
    c = v.mean(0)
    dirc = c - q
    dirc /= np.maximum(np.linalg.norm(dirc, axis=1, keepdims=True), 1e-9)
    x = x.copy()
    x[out] = q + dirc * inset
    return x


def texels(world, dat, inside=True):
    """Every file lightmap texel: positions (N, 3), normals (N, 3), file values (N, 3) 0..31, polygon ids."""
    _h, anims, _e = wlight.read_light_anims(dat)
    grid = world['grid']
    pos, nrm, val, pid = [], [], [], []
    a = anims[0]
    for (mi, pi), b in zip(a['polys'], a['frames'][0]):
        m = world['models'][mi]
        p = m['polies'][pi]
        s = m['surfaces'][p['surface']]
        pl = m['planes'][s['plane']]
        n = np.array(pl[:3])
        P, Q = lm_axes(n)
        w, h = p['w'] & 0xff, p['h'] & 0xff
        tex = wlight.rle_decode(b)
        if w * h == 0 or len(tex) != w * h:
            continue
        O = np.array(p['O'])
        j, i = np.divmod(np.arange(w * h), w)
        x = O + (i[:, None] * P + j[:, None] * Q) * grid / np.dot(P, P)
        if inside:
            x = into_poly(x, np.array(wgeom.poly_positions(m, p)), n)
        pos.append(x)
        nrm.append(np.broadcast_to(n, x.shape))
        t = np.array(tex) & 0x7fff
        val.append(np.stack([(t >> 10) & 31, (t >> 5) & 31, t & 31], 1))
        pid.append(np.full(w * h, len(pid)))
    return np.concatenate(pos), np.concatenate(nrm), np.concatenate(val).astype(float), np.concatenate(pid)


def falloff(kind, d, r):
    x = d / r
    if kind == 'linear':
        return np.clip(1 - x, 0, 1)
    if kind == 'quartic':
        return np.clip(1 - x * x, 0, 1) ** 2
    return 1.0 / (1.0 + 19.0 * x * x)


def predict(dat, opt):
    world = wgeom.read_world(dat)
    pos, nrm, val, pid = texels(world, dat, opt['inside'])
    tri = triangles(world, skip_models=opt['skip'], only=opt['only'])
    amb = ambient_of(world['info'])
    acc = np.zeros_like(val) + amb
    lit = np.zeros(len(pos), bool)
    nvis = np.zeros(len(pos), int)
    cx = np.zeros(len(pos))
    cb = np.zeros(len(pos))
    cn = np.zeros(len(pos))
    reach = np.zeros(len(pos), bool)
    stats = {'lights': 0, 'texels': len(pos), 'tris': len(tri[0])}
    pos_e = pos + nrm * opt['extrude']
    lights = [(o, False) for o in objects(dat, 'Light')] + [(o, True) for o in objects(dat, 'DirLight')]
    lo, hi = np.minimum(np.minimum(tri[0], tri[1]), tri[2]), np.maximum(np.maximum(tri[0], tri[1]), tri[2])
    for o, spot in lights:
        L = np.array(o.get('Pos', (0, 0, 0)))
        R = float(o.get('LightRadius', 0) or 0)
        if R <= 0:
            continue
        col = np.array(o.get('InnerColor' if spot else 'LightColor', o.get('LightColor', (0, 0, 0))))
        col = col * abs(float(o.get('BrightScale', 1.0)))
        dv = L - pos_e
        d = np.linalg.norm(dv, axis=1)
        sel = np.nonzero((d < R) & (d > 1e-3))[0]
        if len(sel) == 0:
            continue
        ldir = dv[sel] / d[sel, None]
        ndl = np.einsum('ij,ij->i', ldir, nrm[sel])
        keep = ndl > 0
        sel, ldir, ndl = sel[keep], ldir[keep], ndl[keep]
        f = falloff(opt['falloff'], d[sel], R) * (ndl if opt['ndl'] else 1.0) * opt['scale']
        if spot:
            fd = forward(o.get('Rotation', (0, 0, 0)))
            cosf = math.cos(math.radians(float(o.get('FOV', 90))) / 2)
            c = np.einsum('ij,j->i', -ldir, fd)
            f = f * np.clip((c - cosf) / (1 - cosf), 0, None) * (c >= cosf)
        reach[sel] = True
        if opt['shadow'] and o.get('ClipLight', 1):
            box = np.all((hi >= L - R) & (lo <= L + R), axis=1)
            sub = tuple(x[box] for x in tri[:3])
            t, _ = first_hit(pos_e[sel], L - pos_e[sel], np.full(len(sel), 0.999), sub)
            vis = ~np.isfinite(t)
        else:
            vis = np.ones(len(sel), bool)
        acc[sel[vis]] += f[vis, None] * col
        one = sel[vis]
        nvis[one] += 1
        cx[one] = d[one] / R
        cb[one] = (ndl[vis] * col.sum())
        cn[one] = ndl[vis]
        lit[sel[vis][f[vis] > 0]] = True
        stats['lights'] += 1
    suns = objects(dat, 'StaticSunLight')
    if suns and opt['sun']:
        s = suns[0]
        sd = forward(s.get('Rotation', (0, 0, 0)))
        col = np.array(s.get('InnerColor', (0, 0, 0))) * float(s.get('BrightScale', 1.0))
        ndl = -np.einsum('ij,j->i', nrm, sd)
        if opt['sunmode'] == 'flat':
            ndl = np.ones_like(ndl)
        elif opt['sunmode'] == 'bias':
            ndl = np.clip(ndl + float(s.get('Bias', 0.0)), 0, 1)
        sel = np.nonzero(ndl > 0)[0]
        span = float(np.linalg.norm(hi.max(0) - lo.min(0))) + 1
        who = parallel_hits(pos_e[sel], -sd * span, tri)
        vis = (who >= 0) & tri[3][np.maximum(who, 0)]
        stats['sun_escape'] = int((who < 0).sum())
        acc[sel[vis]] += ndl[sel[vis], None] * col
        lit[sel[vis]] = True
        reach[sel] = True
        nvis[sel[vis]] += 100
        stats['sun'] = int(vis.sum())
    acc = np.clip(acc, 0, 255)
    pred = np.floor(acc / 8) if opt['quant'] == 'floor' else np.round(acc * 31 / 255)
    stats['curve'] = (nvis, cx, cb, amb, cn)
    return pred, val, lit, reach, stats


def summary(err):
    if len(err) == 0:
        return 'n 0'
    a = np.abs(err)
    return 'n %d median %.2f mean %.2f within1 %.1f%% bias %+.2f' % (len(a), np.median(a), a.mean(),
                                                                       100 * (a <= 1).mean(), err.mean())


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    opt = {'falloff': 'linear', 'shadow': True, 'sun': True, 'extrude': 1.0, 'quant': 'floor', 'skip': NON_BLOCKERS,
           'ndl': False, 'scale': 1.0, 'sunmode': 'ndl', 'inside': False, 'only': ('PhysicsBSP',)}
    i = 1
    while i < len(args):
        a = args[i]
        if a == '--falloff':
            opt['falloff'] = args[i + 1]
            i += 1
        elif a == '--extrude':
            opt['extrude'] = float(args[i + 1])
            i += 1
        elif a == '--quant':
            opt['quant'] = args[i + 1]
            i += 1
        elif a == '--skip':
            opt['skip'] = tuple(x for x in args[i + 1].split(',') if x)
            i += 1
        elif a == '--sun':
            opt['sunmode'] = args[i + 1]
            i += 1
        elif a == '--only':
            opt['only'] = tuple(x for x in args[i + 1].split(',') if x)
            i += 1
        elif a == '--inside':
            opt['inside'] = True
        elif a == '--ndl':
            opt['ndl'] = True
        elif a == '--scale':
            opt['scale'] = float(args[i + 1])
            i += 1
        elif a == '--no-shadow':
            opt['shadow'] = False
        elif a == '--no-sun':
            opt['sun'] = False
        i += 1
    dat = open(args[0], 'rb').read()
    pred, val, lit, reach, st = predict(dat, opt)
    err = (pred - val).ravel()
    print('%s %s | %s' % (os.path.basename(args[0]), opt, {k: v for k, v in st.items() if k != 'curve'}))
    print('  lit      ', summary((pred - val)[lit].ravel()))
    print('  ambient  ', summary((pred - val)[~reach].ravel()))
    print('  all      ', summary(err))
    nvis = st['curve'][0]
    e3 = pred - val
    for name, m in (('sun only', nvis == 100), ('sun + lights', nvis > 100), ('one light', nvis == 1),
                    ('2+ lights', (nvis > 1) & (nvis < 100)), ('reached, shadowed', reach & (nvis == 0))):
        print('  %-18s' % name, summary(e3[m].ravel()))
    if '--curve' in args:
        nvis, cx, cb, amb, cn = st['curve']
        one = (nvis == 1) & (val.max(1) < 31)
        k = (val[one].sum(1) * 8 + 4 - amb.sum()) / cb[one]
        x = cx[one]
        print('  curve: texels lit by one light, no sun, not saturated: %d' % one.sum())
        for a in np.arange(0, 1, 0.1):
            m = (x >= a) & (x < a + 0.1)
            if m.sum():
                print('    d/R %.1f-%.1f n %5d  k median %.3f  [d3d %.3f linear %.3f quartic %.3f]' % (
                    a, a + 0.1, m.sum(), np.median(k[m]), falloff('d3d', a + 0.05, 1), falloff('linear', a + 0.05, 1),
                    falloff('quartic', a + 0.05, 1)))
        lin = k / np.clip(1 - x, 1e-3, None)
        print('  k / (1 - d/R) by N.L (constant = N.L is applied; rising with 1/N.L = it is not):')
        for a in np.arange(0, 1, 0.2):
            m = (cn[one] >= a) & (cn[one] < a + 0.2) & (x < 0.9)
            if m.sum():
                print('    N.L %.1f-%.1f n %5d  median %.3f  x N.L %.3f' % (a, a + 0.2, m.sum(), np.median(lin[m]),
                                                                     np.median(lin[m] * cn[one][m])))
    return 0


if __name__ == '__main__':
    sys.exit(main())
