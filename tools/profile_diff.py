"""CPU time per function from cpu_profile.csv (written by the cpu_profile meter at exit), alone or against a second run.

py -3 tools/profile_diff.py <a.csv> [b.csv] [--dll build/bin/Release/dinput.dll] [--engine re/exports/d3dren.c] [--top 40]
Prints ms per frame by function: our own code by name; code outside our DLL as "module <- our function that called it".
With two files: a, b and a - b, sorted by the difference. The DLL and its PDB must be the ones that ran. Sampling error:
one sample in N is about frame_ms / N; differences below ~0.03 ms are noise in a 25 s run. Exit 2 = no samples.
"""
import argparse
import bisect
import collections
import functools
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))


def short(name):
    name = re.sub(r'\+0x[0-9a-f]+$', '', name)
    return name.replace("`anonymous namespace'::", '').replace('mm9r::', '')


def engine_functions(path):
    """Sorted function start RVAs (image base 0x10000000) of a Ghidra C export."""
    with open(path, encoding='latin1') as f:
        return sorted({int(m, 16) - 0x10000000 for m in re.findall(r'\bFUN_(1[0-9a-f]{7})\b', f.read())})


def load(path, name, starts=None):
    """({function: ms per frame}, header). name(rva) -> symbol text; starts: engine functions named by start RVA."""
    out = collections.Counter()
    with open(path, encoding='latin1') as f:
        h = f.readline().strip().split(',')
        head = {h[i]: float(h[i + 1]) for i in range(0, len(h) - 1, 2)}
        lines = [r.strip().split(',') for r in f]
    rows = [r for r in lines if len(r) == 4]
    ren = [r[1] for r in lines if r[0] == 'module' and r[2].lower().endswith('d3d.ren')]
    mods = {r[1]: r[2] for r in lines if r[0] == 'module'}
    outside = collections.Counter()
    for b, _, _, n in rows:
        if b != 'ours':
            outside[b] += int(n)
    big = outside.most_common(1)[0][0] if outside else ''  # the game's renderer: loaded at a new base each run
    big = ren[0] if ren else big
    k = head['frame_ms'] / head['samples'] if head.get('samples') else 0
    for b, rva, caller, n in rows:
        if b == 'ours':
            fn = short(name(int(rva, 16)))
        elif b == big and starts:
            i = bisect.bisect_right(starts, int(rva, 16) + 15) - 1
            fn = 'engine 0x%08x' % (0x10000000 + starts[i]) if i >= 0 else 'engine ?'
        else:
            fn = '%s <- %s' % ('engine' if b == big else mods.get(b, 'outside'), short(name(int(caller, 16))) if caller != '0' else '-')
        out[fn] += int(n) * k
    return out, head


def report(a, b, top):
    keys = sorted(set(a) | set(b), key=lambda f: -abs(a[f] - b[f])) if b is not None else [f for f, _ in a.most_common()]
    lines = []
    for f in keys[:top]:
        lines.append('%7.3f %7.3f %+7.3f  %s' % (a[f], b[f], a[f] - b[f], f) if b is not None else '%7.3f  %s' % (a[f], f))
    return lines


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('a')
    ap.add_argument('b', nargs='?')
    ap.add_argument('--dll', default='build/bin/Release/dinput.dll')
    ap.add_argument('--engine', help='Ghidra C export (re/exports/d3dren.c): name engine functions by start address')
    ap.add_argument('--top', type=int, default=40)
    o = ap.parse_args(argv)
    import symname
    namer = symname.Namer(o.dll)
    name = functools.lru_cache(None)(namer.name)
    starts = engine_functions(o.engine) if o.engine else None
    a, ha = load(o.a, name, starts)
    b, hb = load(o.b, name, starts) if o.b else (None, None)
    if not a:
        print('no samples in %s' % o.a)
        return 2
    print('frame ms %.3f%s, frames %d' % (ha['frame_ms'], ' vs %.3f' % hb['frame_ms'] if hb else '', ha['frames']))
    print('\n'.join(report(a, b, o.top)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
