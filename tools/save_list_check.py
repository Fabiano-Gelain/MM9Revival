"""G1b1 check: the save_list meter's rows and scroll lines against the save files on disk.

Usage: py -3 tools/save_list_check.py <log> [<game dir>]
Expected list (D412, core/save_list.h): rows 0-1 = quicksave, autosave by name (case ignored); rows 2-9 = every other
.HDR newest first (last write time; ties by name), at the scroll offset; slot = .HDR +0x50.
Checks the last "save_list: fill" block (load mode) and every "save_list: scroll" line after it.
Exit 0 = all match, 1 = a mismatch or nothing to check.
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import saves  # noqa: E402

ROWS, FIXED = 10, 2


def expected(game):
    files = []
    for s in saves.scan(game)[0]:
        p = os.path.join(game, 'SaveGames', s['name'] + '.HDR')
        files.append((s['name'], s['slot'], os.stat(p).st_mtime_ns))
    fixed = [None, None]
    rest = []
    for f in files:
        low = f[0].lower()
        if low == 'quicksave':
            fixed[0] = f
        elif low == 'autosave':
            fixed[1] = f
        else:
            rest.append(f)
    rest.sort(key=lambda f: (-f[2], f[0]))
    return fixed, rest


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    log = sys.argv[1]
    game = sys.argv[2] if len(sys.argv) > 2 else saves.GAME
    lines = open(log, encoding='utf-8', errors='replace').read().splitlines()
    start = max((i for i, l in enumerate(lines) if 'save_list: fill:' in l), default=-1)
    if start < 0:
        print('FAIL no "save_list: fill" line in', log)
        return 1
    fixed, rest = expected(game)
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(('ok   ' if ok else 'FAIL ') + what)
        if not ok:
            fails += 1

    head = re.search(r'fill: (\d+) saves, (\w+) mode, scroll (\d+) of (\d+)', lines[start])
    check(head is not None, 'fill line parsed: ' + lines[start].split('save_list: ', 1)[-1])
    if head:
        check(int(head.group(1)) == len(rest) + sum(1 for f in fixed if f),
              f'{head.group(1)} saves listed, {len(rest) + sum(1 for f in fixed if f)} .HDR on disk')
        check(head.group(2) == 'load', 'load mode')
        check(int(head.group(3)) == len(rest), f'scroll list {head.group(3)} = {len(rest)} other saves')
        check(int(head.group(4)) == max(0, len(rest) - (ROWS - FIXED)), f'max offset {head.group(4)}')
    rows = {}
    for l in lines[start + 1:start + 1 + ROWS]:
        m = re.search(r'save_list:\s+row (\d+) (?:"(.*)" slot (-?\d+)|\((\w+))', l)
        if m:
            rows[int(m.group(1))] = (m.group(2), int(m.group(3))) if m.group(2) is not None else None
    for r in range(ROWS):
        want = fixed[r] if r < FIXED else (rest[r - FIXED] if r - FIXED < len(rest) else None)
        want = (want[0], want[1]) if want else None
        check(rows.get(r, 'missing') == want, f'row {r}: log {rows.get(r, "missing")} disk {want}')
    n_scroll = 0
    for l in lines[start:]:
        m = re.search(r'save_list: scroll ([+-]\d+) -> offset (\d+) of (\d+); row 2 "(.*)"', l)
        if not m:
            continue
        n_scroll += 1
        off = int(m.group(2))
        want = rest[off][0] if off < len(rest) else '(new save)'
        check(m.group(4) == want, f'scroll {m.group(1)} offset {off}: row 2 "{m.group(4)}" disk "{want}"')
    print(f'{n_scroll} scroll lines checked')
    print('result:', 'ok' if fails == 0 else f'FAILED ({fails})')
    return 0 if fails == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
