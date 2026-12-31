"""Reads a 32-bit Windows minidump: exception, faulting module+offset, modules, memory by address.

py -3 tools/dmp.py <dump>                 summary: exception code, address as module+offset, thread, modules
py -3 tools/dmp.py <dump> 0x49d058 ...    dwords at virtual addresses (if the dump holds that memory)
As a module: Dump(path).summary() -> dict, .u32(va), .read(va, n), .where(va).
"""
import mmap
import struct
import sys

STREAM_THREADS, STREAM_MODULES, STREAM_MEMORY, STREAM_EXCEPTION, STREAM_MEMORY64 = 3, 4, 5, 6, 9

CODES = {
    0xC0000005: 'access violation',
    0xC0000374: 'heap corruption',
    0xC0000409: 'stack buffer overrun',
    0xC00000FD: 'stack overflow',
    0xC000001D: 'illegal instruction',
    0xC0000094: 'integer divide by zero',
    0xE06D7363: 'C++ exception',
}


class Dump:
    def __init__(self, path):
        self.f = open(path, 'rb')
        self.m = mmap.mmap(self.f.fileno(), 0, access=mmap.ACCESS_READ)
        sig, _, n, rva = struct.unpack_from('<4sIII', self.m, 0)
        if sig != b'MDMP':
            raise ValueError('not a minidump: %s' % path)
        self.streams = {}
        for i in range(n):
            t, size, r = struct.unpack_from('<III', self.m, rva + i * 12)
            self.streams[t] = (size, r)
        self.modules = self._modules()
        self.ranges = self._ranges()

    def _string(self, rva):
        n = struct.unpack_from('<I', self.m, rva)[0]
        return self.m[rva + 4:rva + 4 + n].decode('utf-16-le', 'replace')

    def _modules(self):
        out = []
        if STREAM_MODULES not in self.streams:
            return out
        _, r = self.streams[STREAM_MODULES]
        count = struct.unpack_from('<I', self.m, r)[0]
        for i in range(count):
            base, size, _, ts, name_rva = struct.unpack_from('<QIIII', self.m, r + 4 + i * 108)
            name = self._string(name_rva).replace('/', '\\').rsplit('\\', 1)[-1]
            out.append((base, size, ts, name))
        return sorted(out)

    def _ranges(self):
        out = []  # (va, size, file offset)
        if STREAM_MEMORY64 in self.streams:
            _, r = self.streams[STREAM_MEMORY64]
            cnt, off = struct.unpack_from('<QQ', self.m, r)
            for j in range(cnt):
                va, sz = struct.unpack_from('<QQ', self.m, r + 16 + j * 16)
                out.append((va, sz, off))
                off += sz
        if STREAM_MEMORY in self.streams:
            _, r = self.streams[STREAM_MEMORY]
            cnt = struct.unpack_from('<I', self.m, r)[0]
            for j in range(cnt):
                va, sz, loc = struct.unpack_from('<QII', self.m, r + 4 + j * 16)
                out.append((va, sz, loc))
        return sorted(out)

    def where(self, va):
        for base, size, _, name in self.modules:
            if base <= va < base + size:
                return '%s+%x' % (name, va - base)
        return '%08x' % va

    def read(self, va, n):
        for base, size, off in self.ranges:
            if base <= va and va + n <= base + size:
                return self.m[off + va - base:off + va - base + n]
        return None

    def u32(self, va):
        b = self.read(va, 4)
        return None if b is None else struct.unpack('<I', b)[0]

    def summary(self):
        s = {'modules': len(self.modules), 'exception': None}
        if STREAM_EXCEPTION in self.streams:
            _, r = self.streams[STREAM_EXCEPTION]
            tid, _, code, _, _, addr, nparams, _ = struct.unpack_from('<IIIIQQII', self.m, r)
            params = struct.unpack_from('<%dQ' % min(nparams, 15), self.m, r + 40)
            s['exception'] = {'thread': tid, 'code': code, 'name': CODES.get(code, '?'), 'address': addr,
                              'where': self.where(addr), 'params': list(params)}
        return s


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    d = Dump(argv[1])
    if len(argv) > 2:
        for a in argv[2:]:
            va = int(a, 0)
            v = d.u32(va)
            print('%08x: %s' % (va, 'not in dump' if v is None else '%08x' % v))
        return 0
    s = d.summary()
    e = s['exception']
    if e:
        print('exception %08x (%s) at %s, thread %d, params %s' % (
            e['code'], e['name'], e['where'], e['thread'], ' '.join('%x' % p for p in e['params'])))
    else:
        print('no exception stream (on-demand snapshot)')
    print('%d modules, %d memory ranges' % (s['modules'], len(d.ranges)))
    for base, size, ts, name in d.modules:
        print('  %08x %08x ts %08x %s' % (base, size, ts, name))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
