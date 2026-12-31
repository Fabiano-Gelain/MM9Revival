"""Minimal PDB (MSF 7.00) public-symbol reader.

Usage:
  py -3 tools/pdbsyms.py <pdb> <pe> [filter]        list public symbols as RVA name (sorted)
  py -3 tools/pdbsyms.py <pdb> <pe> at <hexrva>...  name the function containing each RVA

Reads the DBI stream to find the symbol-record stream and prints S_PUB32 records, mapped to RVAs with the
PE section table (segment n = section n). Enough to name functions in Microsoft system DLLs.
"""
import sys
import struct
import bisect
import pefile


def read_msf(path):
    data = open(path, "rb").read()
    assert data.startswith(b"Microsoft C/C++ MSF 7.00\r\n\x1aDS\0\0\0"), "not an MSF 7 PDB"
    bs, _fpm, nblocks, dir_bytes, _unk, dir_map = struct.unpack_from("<6I", data, 32)

    def block(i):
        return data[i * bs:(i + 1) * bs]

    ndir = (dir_bytes + bs - 1) // bs
    # BlockMapAddr names one block holding the directory's block indices.
    dir_ids = struct.unpack_from(f"<{ndir}I", data, dir_map * bs)
    d = b"".join(block(i) for i in dir_ids)[:dir_bytes]
    nstreams = struct.unpack_from("<I", d)[0]
    sizes = struct.unpack_from(f"<{nstreams}I", d, 4)
    pos = 4 + 4 * nstreams
    streams = []
    for sz in sizes:
        if sz == 0xFFFFFFFF:
            streams.append(b"")
            continue
        n = (sz + bs - 1) // bs
        ids = struct.unpack_from(f"<{n}I", d, pos)
        pos += 4 * n
        streams.append(b"".join(block(i) for i in ids)[:sz])
    return streams


def publics(pdb, pe_path):
    streams = read_msf(pdb)
    dbi = streams[3]
    sym_stream = struct.unpack_from("<H", dbi, 20)[0]
    recs = streams[sym_stream]
    pe = pefile.PE(pe_path, fast_load=True)
    secs = [s.VirtualAddress for s in pe.sections]
    out = []
    pos = 0
    while pos + 4 <= len(recs):
        reclen, kind = struct.unpack_from("<HH", recs, pos)
        if kind == 0x110E:  # S_PUB32
            _flags, off, seg = struct.unpack_from("<IIH", recs, pos + 4)
            name = recs[pos + 14:recs.index(b"\0", pos + 14)].decode("latin-1")
            if 1 <= seg <= len(secs):
                out.append((secs[seg - 1] + off, name))
        pos += reclen + 2
    out.sort()
    return out


def main():
    pdb, pe_path = sys.argv[1], sys.argv[2]
    syms = publics(pdb, pe_path)
    rest = sys.argv[3:]
    if rest and rest[0] == "at":
        keys = [r for r, _ in syms]
        for a in rest[1:]:
            rva = int(a, 16)
            i = bisect.bisect_right(keys, rva) - 1
            print(f"{rva:06x} -> {syms[i][1]} + 0x{rva - syms[i][0]:x} (start rva {syms[i][0]:06x})")
    else:
        flt = rest[0].lower() if rest else ""
        for rva, n in syms:
            if flt in n.lower():
                print(f"{rva:06x} {n}")


if __name__ == "__main__":
    main()
