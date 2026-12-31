"""Compiled-shader cache files (ddraw11 set_shader_cache, T1): prime a game cache from the build's full list.

Format: magic 'MM9RSC1\\0', then records [u32 key size][key][u32 size][bytes]; key = entry|target|macros|source.
A damaged tail is ignored (as the renderer does).

py -3 tools/shader_cache.py prime <full list> <game cache>
  The game cache becomes: every record of the list (build\\bin\\Release\\shaders.bin, made by
  MM9Revival.exe --shaders) + the game records whose source is one of the list's (variants only the game asked for); records of older sources
  are dropped. Run right after the tests (check.ps1 -Deploy), so the list matches the deployed build.
py -3 tools/shader_cache.py info <cache>
"""
import os
import struct
import sys

MAGIC = b'MM9RSC1\0'


def read(path):
    """Records in file order as (key, bytes); a missing file is empty."""
    if not os.path.exists(path):
        return []
    with open(path, 'rb') as f:
        b = f.read()
    if b[:8] != MAGIC:
        return []
    o, recs = 8, []
    while o + 4 <= len(b):
        ks, = struct.unpack_from('<I', b, o)
        if o + 4 + ks + 4 > len(b):
            break
        key = b[o + 4:o + 4 + ks]
        o += 4 + ks
        bs, = struct.unpack_from('<I', b, o)
        if o + 4 + bs > len(b):
            break
        recs.append((key, b[o + 4:o + 4 + bs]))
        o += 4 + bs
    return recs


def write(path, recs):
    tmp = path + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(MAGIC)
        for k, v in recs:
            f.write(struct.pack('<I', len(k)) + k + struct.pack('<I', len(v)) + v)
    os.replace(tmp, path)


def source(key):
    parts = key.split(b'|', 3)
    return parts[3] if len(parts) == 4 else b''


def prime(test_recs, game_recs):
    """(records, kept game-only count, dropped count)."""
    out = dict(test_recs)
    srcs = {source(k) for k, _ in test_recs}
    kept = dropped = 0
    for k, v in game_recs:
        if k in out:
            continue
        if source(k) in srcs:
            out[k] = v
            kept += 1
        else:
            dropped += 1
    return list(out.items()), kept, dropped


def main(argv):
    if len(argv) == 3 and argv[0] == 'prime':
        test = read(argv[1])
        if not test:
            print('shader_cache: no shader list %s, game cache left as is' % argv[1])
            return 1
        game = read(argv[2])
        recs, kept, dropped = prime(test, game)
        write(argv[2], recs)
        print('shader_cache: %d records (%d from the list, %d game-only kept, %d of older sources dropped), %d bytes'
              % (len(recs), len(test), kept, dropped, os.path.getsize(argv[2])))
        return 0
    if len(argv) == 2 and argv[0] == 'info':
        recs = read(argv[1])
        print('shader_cache: %d records, %d sources' % (len(recs), len({source(k) for k, _ in recs})))
        return 0
    print(__doc__)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
