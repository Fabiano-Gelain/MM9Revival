"""Dump objects of given classes (and their properties) from extracted world .DAT files (world version 66).

Usage: py -3 tools/wprops.py <dir with *.DAT> <Class[,Class...]> [--all]
Extract the worlds first: py -3 tools/rez.py --grep .DAT extract <game>/data/WORLDS.REZ <out>.
Object property record (read from BOOTCAMP.DAT, F5.3 study): word name length, name, byte type, dword flags,
word data size, data. Types: 0 string (word length + text), 1 vector, 2 color (3 floats), 3 real, 5 bool,
7 rotation (pitch, yaw, roll radians + 1 unused float). Without --all only the light-related properties print.
"""
import glob
import math
import os
import struct
import sys

LIGHT_KEYS = ('Pos', 'Rotation', 'LightScale', 'NightLightScale', 'InnerColor', 'OuterColor', 'BrightScale',
              'Bias', 'EnableFog', 'FogColor', 'PlayerLightOn')


def read_props(d, i):
    n = struct.unpack_from('<I', d, i)[0]
    i += 4
    if n > 200:
        return None
    out = {}
    for _ in range(n):
        ln = struct.unpack_from('<H', d, i)[0]
        name = d[i + 2:i + 2 + ln].decode('latin1')
        i += 2 + ln
        t = d[i]
        i += 5
        sz = struct.unpack_from('<H', d, i)[0]
        i += 2
        v = d[i:i + sz]
        i += sz
        if t == 0:
            val = v[2:].split(b'\0')[0].decode('latin1') if len(v) > 2 else ''
        elif t in (1, 2) and sz == 12:
            val = struct.unpack('<3f', v)
        elif t == 3 and sz == 4:
            val = struct.unpack('<f', v)[0]
        elif t == 7 and sz == 16:
            val = struct.unpack('<3f', v[:12])
        elif t == 5 and sz >= 1:
            val = v[0]
        else:
            val = v.hex()
        out[name] = val
    return out


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    classes = sys.argv[2].split(',')
    show_all = '--all' in sys.argv
    for fn in sorted(glob.glob(os.path.join(sys.argv[1], '*.DAT'))):
        d = open(fn, 'rb').read()
        for c in classes:
            key = struct.pack('<H', len(c)) + c.encode()
            i = d.find(key)
            while i >= 0:
                p = read_props(d, i + len(key))
                if p and 'Name' in p:
                    shown = {k: v for k, v in p.items() if show_all or k in LIGHT_KEYS}
                    txt = ' '.join('%s=%s' % (k, ('(%s)' % ','.join('%.4g' % x for x in v)) if isinstance(v, tuple)
                                              else ('%.4g' % v if isinstance(v, float) else v)) for k, v in shown.items())
                    extra = ''
                    if c == 'StaticSunLight' and isinstance(p.get('Rotation'), tuple):
                        pitch, yaw = p['Rotation'][0], p['Rotation'][1]
                        extra = ' | pitch %.0f deg yaw %.0f deg' % (math.degrees(pitch), math.degrees(yaw))
                    print('%s %s %s%s' % (os.path.basename(fn), c, txt, extra))
                i = d.find(key, i + 1)
    return 0


if __name__ == '__main__':
    sys.exit(main())
