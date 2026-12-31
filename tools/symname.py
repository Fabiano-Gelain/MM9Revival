"""Name addresses inside our own DLL with every symbol of its PDB (private functions included), via dbghelp.

Usage:
  py -3 tools/symname.py <dll> <hexrva>...        e.g. build/bin/Release/dinput.dll 3d7f0 400b0
  py -3 tools/symname.py <dll> --log <file> [--prefix cpu_profile:]   names every "DINPUT.dll+rva" in matching lines

tools/pdbsyms.py reads only public symbols (enough for Microsoft DLLs); our code lives mostly in static and
anonymous-namespace functions, which only the full PDB names. The PDB must sit next to the DLL.
"""
import ctypes
import ctypes.wintypes as wt
import os
import re
import sys

MAX_NAME = 512


class SYMBOL_INFOW(ctypes.Structure):
    _fields_ = [('SizeOfStruct', wt.ULONG), ('TypeIndex', wt.ULONG), ('Reserved', ctypes.c_ulonglong * 2),
                ('Index', wt.ULONG), ('Size', wt.ULONG), ('ModBase', ctypes.c_ulonglong), ('Flags', wt.ULONG),
                ('Value', ctypes.c_ulonglong), ('Address', ctypes.c_ulonglong), ('Register', wt.ULONG),
                ('Scope', wt.ULONG), ('Tag', wt.ULONG), ('NameLen', wt.ULONG), ('MaxNameLen', wt.ULONG),
                ('Name', wt.WCHAR * MAX_NAME)]


class Namer:
    BASE = 0x10000000

    def __init__(self, dll):
        self.h = ctypes.windll.dbghelp
        self.proc = wt.HANDLE(0x4d39)  # any unique value: no real process
        self.h.SymSetOptions(0x2 | 0x4)  # UNDNAME | DEFERRED_LOADS
        d = os.path.dirname(os.path.abspath(dll))
        if not self.h.SymInitializeW(self.proc, ctypes.c_wchar_p(d), False):
            raise SystemExit('SymInitialize failed')
        self.h.SymLoadModuleExW.restype = ctypes.c_ulonglong
        self.h.SymLoadModuleExW.argtypes = [wt.HANDLE, wt.HANDLE, ctypes.c_wchar_p, ctypes.c_wchar_p,
                                            ctypes.c_ulonglong, wt.DWORD, ctypes.c_void_p, wt.DWORD]
        size = os.path.getsize(dll)
        if not self.h.SymLoadModuleExW(self.proc, None, os.path.abspath(dll), None, self.BASE, size, None, 0):
            raise SystemExit('SymLoadModuleEx failed')
        self.h.SymFromAddrW.argtypes = [wt.HANDLE, ctypes.c_ulonglong, ctypes.POINTER(ctypes.c_ulonglong),
                                        ctypes.POINTER(SYMBOL_INFOW)]

    def name(self, rva):
        si = SYMBOL_INFOW()
        si.SizeOfStruct = 88  # SYMBOL_INFOW without the name buffer (dbghelp checks it exactly)
        si.MaxNameLen = MAX_NAME
        disp = ctypes.c_ulonglong(0)
        if not self.h.SymFromAddrW(self.proc, self.BASE + rva, ctypes.byref(disp), ctypes.byref(si)):
            return '?'
        return '%s+0x%x' % (si.Name, disp.value)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    n = Namer(argv[1])
    if argv[2] == '--log':
        prefix = argv[argv.index('--prefix') + 1] if '--prefix' in argv else ''
        pat = re.compile(r'DINPUT\.dll\+([0-9a-f]+)', re.I)
        for line in open(argv[3], encoding='utf-8', errors='replace'):
            if prefix and prefix not in line:
                continue
            print(pat.sub(lambda m: m.group(0) + ' [' + n.name(int(m.group(1), 16)) + ']', line.rstrip()))
        return 0
    for a in argv[2:]:
        print('%06x -> %s' % (int(a, 16), n.name(int(a, 16))))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
