"""Character creation check (F4.3b) over a tools/create_run.ps1 output folder.

For each backend log (<dir>/<backend>/<backend>_@menu.log) it checks, from the create meter and wide totals:
  - the four face hotspots were sized (create_fix) and each face click became its select command:
    face 2 -> id 0x3fe, char 0 -> 1; face 3 -> id 0x3ff, char 1 -> 2; key 4 -> id 0x400, char 2 -> 3;
  - the session totals count >= 2 selects made by face clicks (so a long session proves it past the line budget);
  - wide backends (ourswide, ourswide21): screen fills (the name caret) were moved with the UI (> 0).
Usage: py -3 tools/create_check.py <create_run dir>
Exit 1 when any backend fails a check; one line per check on stdout.
"""
import os
import re
import sys

EXPECT = [('0x3fe', 0, 1), ('0x3ff', 1, 2), ('0x400', 2, 3)]
WIDE = ('ourswide', 'ourswide21')


def check_log(be, path):
    out = []
    if not os.path.exists(path):
        return [(False, '%s: no log' % be)]
    text = open(path, encoding='utf-8', errors='replace').read()
    m = re.search(r'create_fix: creation screen \S+: (\d+) face hotspots sized', text)
    out.append((bool(m) and m.group(1) == '4', '%s: 4 face hotspots sized (%s)' % (be, m.group(1) if m else 'none')))
    cmds = re.findall(r'create: cmd frame \d+ id (0x[0-9a-f]+) .*? char (\d+) -> (\d+), result 1', text)
    got = [(i, int(a), int(b)) for i, a, b in cmds]
    for want in EXPECT:
        out.append((want in got, '%s: command %s selects char %d -> %d' % (be, want[0], want[1], want[2])))
    m = re.search(r'create totals: \d+ commands \(character selects 1-4: [\d ]+, (\d+) by face clicks\)', text)
    n = int(m.group(1)) if m else -1
    out.append((n >= 2, '%s: totals count the face-click selects (%d)' % (be, n)))
    if be in WIDE:
        m = re.search(r'(\d+) screen fills moved', text)
        n = int(m.group(1)) if m else 0
        out.append((n > 0, '%s: screen fills moved with the UI (%d)' % (be, n)))
    return out


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    root = sys.argv[1]
    bad = 0
    for be in sorted(os.listdir(root)):
        d = os.path.join(root, be)
        if not os.path.isdir(d):
            continue
        for ok, line in check_log(be, os.path.join(d, '%s_@menu.log' % be)):
            print(('ok   ' if ok else 'FAIL ') + line)
            bad += 0 if ok else 1
    print('result: %s' % ('ok' if not bad else 'FAILED (%d)' % bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
