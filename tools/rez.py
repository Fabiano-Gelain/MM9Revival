"""Reads LithTech REZ archives (RezMgr version 1): list, summarize, extract; also writes one (for tests).

py -3 tools/rez.py list <file.rez> [--grep RE]          path, size, type per resource
py -3 tools/rez.py summary <file.rez>                   counts and bytes per type and per top folder
py -3 tools/rez.py dtx <file.rez> [--grep RE]           DTX header per texture: size, mips, bpp code, flags
py -3 tools/rez.py pcx <file.rez> [--grep RE]           PCX size, bits x planes per image
py -3 tools/rez.py extract <file.rez> <out_dir> [--grep RE]

Layout (read from the files, F0.5): header = CR LF, 60-char file type, CR LF, 60-char user title, CR LF, 0x1A,
then 10 dwords (version, root dir pos, root dir size, root dir time, next write pos, time, largest key array,
largest dir name, largest rez name, largest comment) and one byte IsSorted. A directory block is a list of
entries: dword kind (1 = directory, 0 = resource), pos, size, time; a directory adds its name (zero-terminated,
its block is at pos/size); a resource adds id, 4-byte type (extension reversed, zero padded), key count, name,
comment, then key count dwords. Resource path = folders + name + '.' + type.
"""
import argparse
import os
import re
import struct
import sys

HDR_TEXT = (b'RezMgr Version 1 Copyright (C) 1995 MONOLITH INC.'.ljust(60),
            b'LithTech Resource File'.ljust(60))
HDR_FMT = '<10IB'
HDR_SIZE = 2 + 60 + 2 + 60 + 2 + 1 + struct.calcsize(HDR_FMT)


def _cstr(buf, off):
    end = buf.index(b'\0', off)
    return buf[off:end].decode('latin-1'), end + 1


def _type_str(raw):
    return raw[::-1].strip(b'\0').decode('latin-1')


class Rez:
    def __init__(self, path):
        self.path = path
        self.f = open(path, 'rb')
        head = self.f.read(HDR_SIZE)
        if len(head) < HDR_SIZE or not head[2:8] == b'RezMgr' or head[126] != 0x1A:
            raise ValueError('%s: not a RezMgr file' % path)
        v = struct.unpack_from(HDR_FMT, head, 127)
        self.version, self.root_pos, self.root_size = v[0], v[1], v[2]
        self.sorted = v[10]
        if self.version != 1:
            raise ValueError('%s: RezMgr version %d' % (path, self.version))
        self.entries = []  # (path, pos, size, time, id, type)
        self._walk(self.root_pos, self.root_size, '')

    def _walk(self, pos, size, prefix):
        self.f.seek(pos)
        buf = self.f.read(size)
        off = 0
        while off < len(buf):
            kind, epos, esize, etime = struct.unpack_from('<4I', buf, off)
            off += 16
            if kind == 1:
                name, off = _cstr(buf, off)
                self._walk(epos, esize, prefix + name + '/')
                self.f.seek(0)
            elif kind == 0:
                rid, rtype, nkeys = struct.unpack_from('<I4sI', buf, off)
                off += 12
                name, off = _cstr(buf, off)
                _comment, off = _cstr(buf, off)
                off += 4 * nkeys
                t = _type_str(rtype)
                self.entries.append((prefix + name + ('.' + t if t else ''), epos, esize, etime, rid, t))
            else:
                raise ValueError('%s: bad entry kind %d at dir %#x+%#x' % (self.path, kind, pos, off - 16))

    def read(self, entry):
        self.f.seek(entry[1])
        return self.f.read(entry[2])

    def close(self):
        self.f.close()


def write_rez(path, files):
    """files: list of (path 'A/B/name.ext', bytes). Writes a RezMgr v1 file (directory blocks after the data)."""
    tree = {}
    for p, data in files:
        parts = p.split('/')
        node = tree
        for d in parts[:-1]:
            node = node.setdefault(d + '/', {})
        node[parts[-1]] = data
    out = bytearray(HDR_SIZE)
    rid = [0]

    def emit(node):
        block = bytearray()
        for key in sorted(node):
            val = node[key]
            if key.endswith('/'):
                pos, size = emit(val)
                block += struct.pack('<4I', 1, pos, size, 0) + key[:-1].encode('latin-1') + b'\0'
            else:
                pos = len(out)
                out.extend(val)
                name, _, ext = key.rpartition('.')
                rid[0] += 1
                block += struct.pack('<4I', 0, pos, len(val), 0)
                block += struct.pack('<I4sI', rid[0], ext.encode('latin-1')[::-1].ljust(4, b'\0'), 0)
                block += name.encode('latin-1') + b'\0' + b'\0'
        pos = len(out)
        out.extend(block)
        return pos, len(block)

    root_pos, root_size = emit(tree)
    head = b'\r\n' + HDR_TEXT[0] + b'\r\n' + HDR_TEXT[1] + b'\r\n\x1a'
    head += struct.pack(HDR_FMT, 1, root_pos, root_size, 0, len(out), 0, 0, 0, 0, 0, 1)
    out[:HDR_SIZE] = head
    with open(path, 'wb') as f:
        f.write(out)


def dtx_header(data):
    """LithTech DTX: dword res type, int version, word width, height, mip count, light flag; dword flags,
    user flags; then extra bytes (texture group, mips to use, bpp code, ...). Returns a dict or None."""
    if len(data) < 28:
        return None
    rtype, ver, w, h, mips, light, flags, uflags = struct.unpack_from('<Ii4H2I', data, 0)
    extra = data[24:36]
    return {'type': rtype, 'version': ver, 'w': w, 'h': h, 'mips': mips, 'flags': flags,
            'bpp': extra[2] if len(extra) > 2 else None, 'extra': extra.hex()}


def pcx_header(data):
    """ZSoft PCX: byte 0x0A, version, encoding, bits per plane; words xmin, ymin, xmax, ymax; planes at 65."""
    if len(data) < 128 or data[0] != 0x0A:
        return None
    bits = data[3]
    x0, y0, x1, y1 = struct.unpack_from('<4H', data, 4)
    return {'w': x1 - x0 + 1, 'h': y1 - y0 + 1, 'bits': bits, 'planes': data[65]}


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument('cmd', choices=['list', 'summary', 'dtx', 'pcx', 'extract'])
    ap.add_argument('rez')
    ap.add_argument('out', nargs='?')
    ap.add_argument('--grep')
    a = ap.parse_args(argv)
    rz = Rez(a.rez)
    rx = re.compile(a.grep, re.I) if a.grep else None
    ents = [e for e in rz.entries if not rx or rx.search(e[0])]
    if a.cmd == 'list':
        for e in ents:
            print('%10d  %-4s %s' % (e[2], e[5], e[0]))
    elif a.cmd == 'summary':
        print('%s: %d resources, %d bytes' % (a.rez, len(ents), sum(e[2] for e in ents)))
        for title, key in (('type', lambda e: e[5]), ('folder', lambda e: e[0].split('/')[0] if '/' in e[0] else '.')):
            agg = {}
            for e in ents:
                k = key(e)
                n, b = agg.get(k, (0, 0))
                agg[k] = (n + 1, b + e[2])
            print('by %s:' % title)
            for k, (n, b) in sorted(agg.items(), key=lambda kv: -kv[1][1]):
                print('  %-24s %6d files %12d bytes' % (k, n, b))
    elif a.cmd == 'dtx':
        for e in ents:
            if e[5].upper() != 'DTX':
                continue
            h = dtx_header(rz.read(e))
            if h:
                print('%4dx%-4d mips %d ver %d bpp %s flags %#x  %s' % (h['w'], h['h'], h['mips'], h['version'],
                                                                     h['bpp'], h['flags'], e[0]))
    elif a.cmd == 'pcx':
        for e in ents:
            if e[5].upper() != 'PCX':
                continue
            rz.f.seek(e[1])
            h = pcx_header(rz.f.read(128))
            if h:
                print('%4dx%-4d %dx%d  %s' % (h['w'], h['h'], h['bits'], h['planes'], e[0]))
    elif a.cmd == 'extract':
        if not a.out:
            ap.error('extract needs an output folder')
        for e in ents:
            dst = os.path.join(a.out, *e[0].split('/'))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, 'wb') as f:
                f.write(rz.read(e))
        print('extracted %d files to %s' % (len(ents), a.out))
    rz.close()
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
