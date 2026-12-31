"""Disassembly context printer for 32-bit PE files.

Usage:
  py -3 tools/ctx.py <pe> rva <hex> [--before N] [--after N]   disassemble around an RVA
  py -3 tools/ctx.py <pe> func <hex>                           linear disasm from a function start until ret/int3 run
  py -3 tools/ctx.py <pe> imports [filter]                     list imports with IAT VA
  py -3 tools/ctx.py <pe> exports [filter]                     list exports with RVA
  py -3 tools/ctx.py <pe> xref <hexVA>                         find code referencing a VA (call/jmp/push/mov imm)
  py -3 tools/ctx.py <pe> str <text>                           find ASCII/UTF-16 strings and code pushing their VA

Calls through the IAT and to exports are annotated with the symbol name.
"""
import sys
import struct
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_32


def load(path):
    pe = pefile.PE(path)
    base = pe.OPTIONAL_HEADER.ImageBase
    syms = {}
    if hasattr(pe, "DIRECTORY_ENTRY_IMPORT"):
        for d in pe.DIRECTORY_ENTRY_IMPORT:
            for i in d.imports:
                name = i.name.decode() if i.name else f"#{i.ordinal}"
                syms[i.address] = f"{d.dll.decode()}!{name}"
    if hasattr(pe, "DIRECTORY_ENTRY_EXPORT"):
        for e in pe.DIRECTORY_ENTRY_EXPORT.symbols:
            name = e.name.decode() if e.name else f"#{e.ordinal}"
            syms[base + e.address] = name
    return pe, base, syms


def code_bytes(pe, rva, size):
    return pe.get_data(rva, size)


def annotate(ins, syms):
    note = ""
    for tok in ins.op_str.replace("[", " ").replace("]", " ").replace(",", " ").split():
        if tok.startswith("0x"):
            v = int(tok, 16)
            if v in syms:
                note = f"  ; {syms[v]}"
    return note


def disasm(pe, base, syms, start_rva, size, mark=None):
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    data = code_bytes(pe, start_rva, size)
    for ins in md.disasm(data, base + start_rva):
        flag = ">>" if mark is not None and ins.address == base + mark else "  "
        print(f"{flag} {ins.address:08x} (rva {ins.address - base:06x}) {ins.bytes.hex():<20} {ins.mnemonic} {ins.op_str}{annotate(ins, syms)}")
        yield ins


def find_sync(pe, base, target_rva, before):
    """Pick a start address before target so that linear disassembly lands on target."""
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    for back in range(before, before + 16):
        start = target_rva - back
        data = code_bytes(pe, start, back + 16)
        for ins in md.disasm(data, base + start):
            if ins.address == base + target_rva:
                return start
            if ins.address > base + target_rva:
                break
    return target_rva


def code_sections(pe):
    for s in pe.sections:
        if s.Characteristics & 0x20000000:
            yield s


def main():
    path, cmd = sys.argv[1], sys.argv[2]
    pe, base, syms = load(path)
    args = sys.argv[3:]
    opt = {"--before": 0x40, "--after": 0x40}
    for k in list(opt):
        if k in args:
            opt[k] = int(args[args.index(k) + 1], 0)
    if cmd == "rva":
        rva = int(args[0], 16)
        start = find_sync(pe, base, rva, opt["--before"])
        for _ in disasm(pe, base, syms, start, rva - start + opt["--after"], mark=rva):
            pass
    elif cmd == "func":
        rva = int(args[0], 16)
        limit = int(args[1], 16) if len(args) > 1 else 0x800
        for ins in disasm(pe, base, syms, rva, limit):
            if ins.mnemonic == "int3":
                break
    elif cmd == "imports":
        flt = args[0].lower() if args else ""
        for va, n in sorted(syms.items()):
            if "!" in n and flt in n.lower():
                print(f"{va:08x} {n}")
    elif cmd == "exports":
        flt = args[0].lower() if args else ""
        for va, n in sorted(syms.items()):
            if "!" not in n and flt in n.lower():
                print(f"rva {va - base:06x} {n}")
    elif cmd == "xref":
        target = int(args[0], 16)
        md = Cs(CS_ARCH_X86, CS_MODE_32)
        needle = struct.pack("<I", target)
        for s in code_sections(pe):
            data = s.get_data()
            pos = data.find(needle)
            while pos >= 0:
                rva = s.VirtualAddress + pos
                # report the instruction containing the immediate/displacement
                for back in range(7, 0, -1):  # longest first: "ff 15 imm" beats "15 imm" (adc)
                    hit = None
                    for ins in md.disasm(data[pos - back: pos - back + 16], base + rva - back):
                        if (ins.address == base + rva - back and ins.size >= back + 4
                                and f"0x{target:x}" in ins.op_str):
                            hit = ins
                        break
                    if hit:
                        print(f"{hit.address:08x} (rva {hit.address - base:06x}) {hit.mnemonic} {hit.op_str}")
                        break
                pos = data.find(needle, pos + 1)
    elif cmd == "str":
        text = " ".join(args).encode()
        for enc, needle in (("a", text), ("w", text.decode().encode("utf-16-le"))):
            for s in pe.sections:
                data = s.get_data()
                pos = data.find(needle)
                while pos >= 0:
                    va = base + s.VirtualAddress + pos
                    print(f"{enc} {va:08x} {s.Name.rstrip(b'\0').decode()}")
                    pos = data.find(needle, pos + 1)
    else:
        print(__doc__)


if __name__ == "__main__":
    main()
