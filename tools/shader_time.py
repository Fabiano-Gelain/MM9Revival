"""Compile time of every main pixel shader variant (T2, D405): one cold D3DCompile per variant, as the renderer does.

The source is kPsHlsl taken from src/ddraw11/device_hlsl.h as it is now (no build needed); the variant list (macros,
target) is the one a shader cache holds for its main pixel shader (the game cache by default: test + game-only
variants). Each variant compiles in its own process, all at once (as the game's cold start would on several cores);
the sum is the CPU time a source edit costs.

py -3 tools/shader_time.py [--cache <shaders.bin>] [--src <device_hlsl.h>] [--only <macro substring>] [--jobs N]
  [--save <file>]   write the compiled bytecode per variant (compare two sources: --diff a b)
py -3 tools/shader_time.py --diff <saved a> <saved b>
Exit 1 when a variant fails to compile.
"""
import ctypes
import json
import os
import re
import sys
import time
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import shader_cache  # noqa: E402

GAME_CACHE = r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9\mm9revival\shaders.bin'
DEVICE = os.path.join(ROOT, 'src', 'ddraw11', 'device_hlsl.h')
O3 = 1 << 15  # D3DCOMPILE_OPTIMIZATION_LEVEL3, as gpu.cpp


def raw_const(path, decl):
    """A C++ string constant made of raw strings: from its declaration to the closing ';'."""
    with open(path, encoding='utf-8') as f:
        text = f.read()
    start = text.index(decl)
    end = text.index(')";', start) + 3
    return ''.join(re.findall(r'R"\((.*?)\)"', text[start:end], re.S))


def ps_source(path):
    """The main pixel shader as device.cpp builds it: kFilter2dHlsl + kPsHlsl."""
    f2d = os.path.join(os.path.dirname(path), 'filter2d_hlsl.h')
    return raw_const(f2d, 'const char kFilter2dHlsl[] =') + raw_const(path, 'const char kPsHlsl[] =')


def variants(cache):
    """[(target, [(name, value)])] of the cache's main pixel shader (its longest ps source)."""
    recs = [k.split(b'|', 3) for k, _ in shader_cache.read(cache)]
    ps = [r for r in recs if len(r) == 4 and r[0] == b'ps']
    if not ps:
        return []
    longest = max(len(r[3]) for r in ps)
    out = []
    for r in ps:
        if len(r[3]) != longest:
            continue
        macros = [tuple(m.decode().split('=', 1)) for m in r[2].split(b';') if m]
        out.append((r[1].decode(), macros))
    return sorted(out)


class Blob(ctypes.c_void_p):
    pass


def _blob_bytes(p):
    vt = ctypes.cast(ctypes.cast(p, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vt[3])(p)
    size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vt[4])(p)
    data = ctypes.string_at(ptr, size)
    ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vt[2])(p)
    return data


def compile_one(src, target, macros):
    """(ms, bytecode or None, error text)."""
    lib = ctypes.WinDLL('d3dcompiler_47.dll')

    class Macro(ctypes.Structure):
        _fields_ = [('Name', ctypes.c_char_p), ('Definition', ctypes.c_char_p)]

    arr = (Macro * (len(macros) + 1))(*[Macro(n.encode(), v.encode()) for n, v in macros], Macro(None, None))
    code, err = ctypes.c_void_p(), ctypes.c_void_p()
    b = src.encode()
    t0 = time.perf_counter()
    hr = lib.D3DCompile(b, ctypes.c_size_t(len(b)), b'ddraw11', arr, None, b'ps', target.encode(), O3, 0,
                        ctypes.byref(code), ctypes.byref(err))
    ms = (time.perf_counter() - t0) * 1000.0
    etext = _blob_bytes(err).decode(errors='replace') if err.value else ''
    data = _blob_bytes(code) if code.value else None
    return ms, (data if hr == 0 else None), etext


def name(target, macros):
    return '%s [%s]' % (target, ' '.join(n for n, _ in macros) or '-')


def main(argv):
    if argv[:1] == ['--diff'] and len(argv) == 3:
        a, b = (json.load(open(p)) for p in argv[1:])
        for k in sorted(set(a) | set(b)):
            print('%-40s %s' % (k, 'same' if a.get(k) == b.get(k) else 'DIFFERENT'))
        return 0
    opts = {'--cache': GAME_CACHE, '--src': DEVICE, '--only': '', '--jobs': '9', '--save': ''}
    i = 0
    while i < len(argv):
        if argv[i] not in opts or i + 1 >= len(argv):
            print(__doc__)
            return 2
        opts[argv[i]] = argv[i + 1]
        i += 2
    src = ps_source(opts['--src'])
    vs = [v for v in variants(opts['--cache']) if opts['--only'] in ' '.join(n for n, _ in v[1])]
    if not vs:
        print('shader_time: no main pixel shader variants in %s' % opts['--cache'])
        return 1
    t0 = time.perf_counter()
    with ProcessPoolExecutor(max_workers=int(opts['--jobs'])) as ex:
        res = list(ex.map(compile_one, [src] * len(vs), [t for t, _ in vs], [m for _, m in vs]))
    wall = time.perf_counter() - t0
    failed, saved = 0, {}
    for (t, m), (ms, data, err) in sorted(zip(vs, res), key=lambda x: -x[1][0]):
        print('%-40s %8.0f ms %8s bytes' % (name(t, m), ms, len(data) if data else 'FAILED'))
        if data is None:
            failed += 1
            print(err[:2000])
        else:
            saved[name(t, m)] = data.hex()
    print('shader_time: %d variants, sum %.1f s, wall %.1f s (%d jobs), source %d chars'
          % (len(vs), sum(r[0] for r in res) / 1000.0, wall, int(opts['--jobs']), len(src)))
    if opts['--save']:
        with open(opts['--save'], 'w') as f:
            json.dump(saved, f)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
