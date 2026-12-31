"""Builds the player's zip from build\\bin\\Release (F6c, D478) and checks it.

py -3 tools/package.py [--out dist] [--bin build/bin/Release]
Writes <out>/MM9Revival-<version>.zip (extract into the game folder, start MM9Revival.exe) and keeps the symbols in
<out>/symbols/<version>_<dinput stamp>/ (needed to read players' crash reports, D596: never delete those of a release).
Checks: only the files listed here (no game data), 32-bit, no Visual C++ redistributable, the version inside the DLL and
the launcher, player settings, every shader compiled (shaders.bin, D477). Exit 0 = package good.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARIES = {'MM9Revival.exe': 'MM9Revival.exe', 'mm9revival/dinput.dll': 'dinput.dll',
            'mm9revival/crashdump.exe': 'crashdump.exe', 'mm9revival/Uninstall.exe': 'Uninstall.exe'}
TEXTS = {'mm9revival/mm9revival.default.ini': 'config/mm9revival.ini', 'mm9revival/README.txt': 'config/README.txt',
         'mm9revival/LICENSES.txt': 'config/LICENSES.txt'}
SHADERS = 'mm9revival/shaders.bin'  # made by the launcher being packed: the players' first start compiles nothing (F6d)
PLAYER = {'TestProfile': '0', 'TestKeys': '0', 'CrashDump': '1', 'CrashReport': '1', 'Backend': 'revival',
          'ShotFrames': '', 'QuitAfterFrames': '0', 'LampShadows': '1', 'UiFilter': 'bicubic'}


def version():
    return re.search(r'MM9R_VERSION "([^"]+)"', open(os.path.join(ROOT, 'src/game/version.h'), encoding='utf-8').read())[1]


def pe_info(d):
    """machine, link time stamp, imported DLL names (delay-loaded ones not included)."""
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    machine, nsec, stamp = struct.unpack_from('<HHI', d, pe + 4)
    opt_size = struct.unpack_from('<H', d, pe + 20)[0]
    secs = [struct.unpack_from('<IIII', d, pe + 24 + opt_size + 40 * i + 8) for i in range(nsec)]

    def off(rva):
        return next(raw + rva - va for vs, va, rs, raw in secs if va <= rva < va + max(vs, rs))
    names = []
    i = off(struct.unpack_from('<I', d, pe + 24 + 96 + 8)[0])
    while True:
        name = struct.unpack_from('<I', d, i + 12)[0]
        if not name:
            break
        o = off(name)
        names.append(d[o:d.index(b'\0', o)].decode('ascii'))
        i += 20
    return machine, stamp, names


def make_shaders(launcher, path):
    """The launcher brings the file to exactly the renderer's shaders (seconds when many are new). False = some failed."""
    return subprocess.run([os.path.abspath(launcher), '--shaders', os.path.abspath(path)], timeout=300).returncode == 0


def shaders_whole(z):
    """The packed launcher finds nothing to add to or drop from the packed shaders."""
    with tempfile.TemporaryDirectory() as d:
        exe, path = os.path.join(d, 'MM9Revival.exe'), os.path.join(d, 'shaders.bin')
        for p, n in ((exe, 'MM9Revival.exe'), (path, SHADERS)):
            with open(p, 'wb') as f:
                f.write(z.read(n))
        ok = make_shaders(exe, path)
        with open(path, 'rb') as f:
            return ok and f.read() == z.read(SHADERS)


def problems(zip_path, ver):
    out = []
    with zipfile.ZipFile(zip_path) as z:
        if z.testzip():
            out.append('zip damaged')
        want = set(BINARIES) | set(TEXTS) | {SHADERS}
        if set(z.namelist()) != want or len(z.namelist()) != len(want):
            out.append('files differ from the list: %s' % sorted(set(z.namelist()) ^ want))
            return out
        if not shaders_whole(z):
            out.append('shaders.bin is not the full list of this build')
        for n in BINARIES:
            d = z.read(n)
            machine, _, imports = pe_info(d)
            if machine != 0x14c:
                out.append(n + ' is not 32-bit')
            bad = [i for i in imports if re.match(r'(?i)(vcruntime|msvcp|ucrtbase|api-ms-win-crt)', i)]
            if bad:
                out.append('%s needs the Visual C++ redistributable: %s' % (n, bad))
        for n in ('MM9Revival.exe', 'mm9revival/dinput.dll'):
            if ver.encode() not in z.read(n):
                out.append('%s does not hold version %s (old build?)' % (n, ver))
        keys = re.findall(r'(?m)^(\w+)=([^\r\n]*)', z.read('mm9revival/mm9revival.default.ini').decode('utf-8'))
        for k, v in PLAYER.items():
            if [b for a, b in keys if a == k] != [v]:
                out.append('settings: %s must be %r once' % (k, v))
        if ver not in z.read('mm9revival/README.txt').decode('utf-8'):
            out.append('README.txt without the version')
    return out


def build(bin_dir, out_dir):
    ver = version()
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, 'MM9Revival-%s.zip' % ver)
    shaders = os.path.join(bin_dir, 'shaders.bin')  # kept: only what changed compiles again
    if not make_shaders(os.path.join(bin_dir, 'MM9Revival.exe'), shaders):
        return path, '', ['shaders.bin could not be made (a shader failed)']
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name, src in BINARIES.items():
            z.write(os.path.join(bin_dir, src), name)
        z.write(shaders, SHADERS)
        for name, src in TEXTS.items():
            t = open(os.path.join(ROOT, src), encoding='utf-8').read().replace('@VERSION@', ver)
            z.writestr(name, t.replace('\n', '\r\n').encode('utf-8'), zipfile.ZIP_DEFLATED)
    with open(os.path.join(bin_dir, 'dinput.dll'), 'rb') as f:
        stamp = pe_info(f.read())[1]
    sym = os.path.join(out_dir, 'symbols', '%s_%08x' % (ver, stamp))
    os.makedirs(sym, exist_ok=True)
    for src in BINARIES.values():
        for f in (src, os.path.splitext(src)[0] + '.pdb'):
            shutil.copy2(os.path.join(bin_dir, f), sym)
    return path, sym, problems(path, ver)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=os.path.join(ROOT, 'dist'))
    ap.add_argument('--bin', default=os.path.join(ROOT, 'build', 'bin', 'Release'))
    a = ap.parse_args()
    path, sym, bad = build(a.bin, a.out)
    print('package: %s (%.1f MB)\nsymbols: %s' % (path, os.path.getsize(path) / 1e6, sym))
    for b in bad:
        print('PROBLEM ' + b)
    print('result: %s' % ('FAILED' if bad else 'ok'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
