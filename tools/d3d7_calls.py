"""Static list of DirectDraw 7 / Direct3D 7 calls in a Ghidra C export (tools/ghidra/decomp.cmd).

Ghidra prints a COM call as (**(code **)(*RECV + OFF))(RECV, args...). Receivers whose interface is known
(globals holding the objects) are given with --recv NAME=Interface; every call through them is named with
the method tables of src/core/d3d7_names.h (the same names the runtime meter logs). For SetRenderState,
SetTextureStageState, DrawPrimitive-family, Lock, Blt and Flip the constant arguments are listed.

  py -3 tools/d3d7_calls.py re/exports/d3dren.c --recv DAT_10095cf8=IDirect3DDevice7 ... [--sites] [--values]

Names for the numbers of the runtime meter (d3d7 renderstate / stagestate lines of a log), read from the
Windows SDK d3dtypes.h (never typed by hand):

  py -3 tools/d3d7_calls.py --annotate <game>/mm9revival/mm9revival.log
"""
import argparse
import collections
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAMES_H = os.path.join(ROOT, 'src', 'core', 'd3d7_names.h')


def load_tables(path=NAMES_H):
    text = open(path, encoding='utf-8').read()
    tables = {}
    for m in re.finditer(r'// BEGIN_TABLE (\w+)\n(.*?)// END_TABLE', text, re.S):
        tables[m.group(1)] = re.findall(r'"(\w+)"', m.group(2))
    return tables


CALL = re.compile(r'\(\*\*\(code \*\*\)\(\*(?:\(int \*\))?(\w+) \+ (0x[0-9a-f]+|\d+)\)\)\(([^;]*)\)')
FUNC = re.compile(r'^//== ([0-9a-f]+)')

# Methods whose constant arguments are worth listing: name -> index of the first interesting argument
# (after the receiver) and how many.
ARGS = {
    'SetRenderState': (0, 2), 'SetTextureStageState': (0, 3), 'GetRenderState': (0, 1),
    'GetTextureStageState': (0, 2), 'DrawPrimitive': (0, 2), 'DrawIndexedPrimitive': (0, 2),
    'DrawPrimitiveVB': (0, 1), 'DrawIndexedPrimitiveVB': (0, 1), 'Lock': (2, 1), 'Blt': (3, 1),
    'BltFast': (4, 1), 'Flip': (1, 1), 'SetCooperativeLevel': (1, 1), 'Clear': (2, 1), 'SetTransform': (0, 1),
    'SetColorKey': (0, 1), 'SetTexture': (0, 1), 'CreateDevice': (0, 1), 'SetDisplayMode': (0, 5),
}


def split_args(s):
    out, depth, cur = [], 0, ''
    for ch in s:
        if ch == ',' and depth == 0:
            out.append(cur.strip())
            cur = ''
            continue
        depth += ch in '(['
        depth -= ch in ')]'
        cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def scan(path, recv, tables):
    calls = collections.Counter()
    sites = collections.defaultdict(set)
    values = collections.defaultdict(collections.Counter)
    unnamed = collections.Counter()
    fn = None
    for line in open(path, encoding='utf-8', errors='replace'):
        m = FUNC.match(line)
        if m:
            fn = m.group(1)
            continue
        for c in CALL.finditer(line):
            r, off, args = c.group(1), int(c.group(2), 0), c.group(3)
            iface = recv.get(r)
            if not iface:
                unnamed[r] += 1
                continue
            slot = off // 4
            meth = tables[iface][slot] if slot < len(tables[iface]) else f'slot{slot}?'
            key = f'{iface}::{meth}'
            calls[key] += 1
            sites[key].add(fn)
            if meth in ARGS:
                a = split_args(args)[1:]
                first, n = ARGS[meth]
                vals = a[first:first + n]
                if vals:
                    values[key][', '.join(vals)] += 1
    return calls, sites, values, unnamed


def sdk_enums():
    """{prefix: {value: name}} for D3DRENDERSTATE_ and D3DTSS_ from the newest Windows SDK d3dtypes.h."""
    heads = sorted(glob.glob(r'C:/Program Files (x86)/Windows Kits/10/Include/*/um/d3dtypes.h'))
    if not heads:
        sys.exit('d3dtypes.h not found in the Windows SDK')
    text = open(heads[-1], encoding='latin-1').read()
    out = {}
    for prefix in ('D3DRENDERSTATE_', 'D3DTSS_'):
        names = {}
        for m in re.finditer(r'\b' + prefix + r'(\w+)\s*=\s*(\d+)', text):
            names.setdefault(int(m.group(2)), m.group(1))  # first name wins (D3D7 names come first)
        out[prefix] = names
    return out


def annotate(path):
    e = sdk_enums()
    rs, tss = e['D3DRENDERSTATE_'], e['D3DTSS_']
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.rstrip('\r\n')
        m = re.search(r'd3d7 renderstate (\d+):', line)
        if m:
            line = line.replace(m.group(0), 'd3d7 renderstate %s %s:' % (m.group(1), rs.get(int(m.group(1)), '?')))
        m = re.search(r'd3d7 stagestate (\d+)/(\d+):', line)
        if m:
            line = line.replace(m.group(0), 'd3d7 stagestate %s/%s %s:' % (m.group(1), m.group(2),
                                                                           tss.get(int(m.group(2)), '?')))
        if ' d3d7 ' in line:
            print(line)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '--annotate':
        annotate(sys.argv[2])
        return
    ap = argparse.ArgumentParser()
    ap.add_argument('export')
    ap.add_argument('--recv', action='append', default=[], help='NAME=Interface')
    ap.add_argument('--sites', action='store_true', help='list the functions calling each method')
    ap.add_argument('--values', action='store_true', help='list the constant arguments')
    a = ap.parse_args()
    tables = load_tables()
    recv = {}
    for r in a.recv:
        name, iface = r.split('=')
        if iface not in tables:
            sys.exit(f'unknown interface {iface}; known: {", ".join(tables)}')
        recv[name] = iface
    calls, sites, values, unnamed = scan(a.export, recv, tables)
    for key in sorted(calls):
        line = f'{key}: {calls[key]} call sites in {len(sites[key])} functions'
        if a.sites:
            line += ' (' + ' '.join(sorted(sites[key])) + ')'
        print(line)
        if a.values and key in values:
            for v, n in sorted(values[key].items()):
                print(f'    {v}  x{n}')
    print(f'# {sum(unnamed.values())} calls through receivers not given with --recv '
          f'({len(unnamed)} distinct; locals and C++ objects included)')


if __name__ == '__main__':
    main()
