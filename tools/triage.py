"""Summarizes the last session of our layer: build stamp, hooks, meters, startup, faults, dumps, memory.

py -3 tools/triage.py [--dir <folder with mm9revival.log>] [--prev]
Default folder: <game>\\mm9revival (game path from docs/PROJECT.md). --prev reads mm9revival.prev.log
(the session before the last one, e.g. the crash before a restart).
Exit code 1 when something needs attention (skipped hook, fault, fatal exception, dump, unknown build,
no clean end, address space near the 2 GB limit); 0 when the session is clean.
"""
import argparse
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dmp  # noqa: E402
import presentmon  # noqa: E402

GAME_DIR = r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'
VIRTUAL_WARN_MB = 1800  # of 2048 for a 32-bit process without large-address-aware

UI2D_SCENES_SHOW = 8
STALL_SHOW = 8
MARK_WINDOW_MS = 3000
LINE = re.compile(r'^\[\s*(\d+)\] (.*)$')


def triage(text, folder, log_mtime=None):
    """Returns (report lines, attention reasons). log_mtime (log file time, s): files written before the session
    began (log time minus its last timestamp) belong to another session and are skipped."""
    out, attention = [], []
    entries = []
    for raw in text.splitlines():
        m = LINE.match(raw)
        if m:
            entries.append((int(m.group(1)), m.group(2)))
        elif entries:  # continuation lines are part of the entry above
            entries[-1] = (entries[-1][0], entries[-1][1] + '\n' + raw)
    if not entries:
        return ['log is empty'], ['empty log']

    first = entries[0][1]
    out.append('stamp: ' + first)
    if 'MM9Revival' not in first:
        attention.append('first line is not the build stamp')
    if 'UNKNOWN build' in first:
        attention.append('unknown game build')

    hooks_ok = [e for _, e in entries if re.match(r'(hook|patch|iat): .* (installed|applied)$', e)]
    hooks_skip = [e for _, e in entries if re.match(r'(hook|patch|iat): .* skipped', e)]
    out.append('hooks: %d installed, %d skipped' % (len(hooks_ok), len(hooks_skip)))
    for e in hooks_skip:
        out.append('  ' + e)
        attention.append('skipped hook')

    meters = [e for _, e in entries if e.startswith('meter: ')]
    profile = next((e for _, e in entries if e.startswith('meters: ')), 'meters: ?')
    out.append('%s; on: %s' % (profile, ', '.join(e.split()[1] for e in meters if re.search(r'\b(light|heavy) on\b', e))))

    for t, e in entries:
        if e.startswith('startup: ') or e.startswith('dinput: '):
            out.append('%7d ms %s' % (t, e))

    # Stall meter (docs/research/performance.md): world loads, the worst stalled frames, session totals.
    for t, e in entries:
        if e.startswith('load: '):
            out.append('%7d ms %s' % (t, e))
    stalls = []
    for t, e in entries:
        m = re.match(r'stall: frame \d+ took (\d+) ms', e)
        if m:
            stalls.append((int(m.group(1)), t, e))
    if stalls:
        out.append('stalls: %d frame(s) >= threshold; worst %d:' % (len(stalls), min(len(stalls), STALL_SHOW)))
        for _, t, e in sorted(stalls, reverse=True)[:STALL_SHOW]:
            out.append('%7d ms %s' % (t, e))
    for t, e in entries:
        if e.startswith('stall totals: '):
            out.append('  ' + e)

    # hang meter: per hang, the most frequent location (eip + first 3 return addresses) and the last sample.
    hang_starts = [(t, e) for t, e in entries if re.match(r'hang: frame \d+: no swap', e)]
    if hang_starts:
        out.append('hangs: %d (no frame for >= 1 s)' % len(hang_starts))
        for t, e in hang_starts[:8]:
            frame = re.match(r'hang: frame (\d+)', e).group(1)
            samples = [x for _, x in entries if x.startswith('hang: frame %s +' % frame)]
            ended = [x for _, x in entries if x.startswith('hang: frame %s ended' % frame)]
            out.append('%7d ms %s; %d samples%s' % (t, e, len(samples), '' if ended else ', never ended'))
            keys = collections.Counter(' '.join(x.split(' at ', 1)[1].split(' | ')[0:2])[:300] for x in samples)
            for k, n in keys.most_common(2):
                out.append('    %dx at %s' % (n, k))
            if samples and ' | render11 ' in samples[-1]:
                out.append('    last: ' + samples[-1].split(' | render11 ', 1)[1])

    # 2D layout meter (docs/research/hud_ui.md, camera.md): distinct draws, camera FOV changes, clicks.
    draws = [e for _, e in entries if re.match(r'ui2d: (blit|warp|parts) frame ', e)]
    scenes = [(t, e) for t, e in entries if e.startswith('ui2d: scene ')]
    clicks = [e for _, e in entries if e.startswith('ui2d: click ')]
    seen = [e for _, e in entries if e.startswith('ui2d: game sees ')]
    if draws or scenes or clicks:
        out.append('ui2d: %d distinct draws logged, %d scene changes, %d clicks' % (len(draws), len(scenes), len(clicks)))
        if seen:
            out.append('  ui2d: %d clicks seen by the game code; first: %s' % (len(seen), seen[0]))
        no_caller = sum(1 for e in draws if '(no game-code frame)' in e)
        if no_caller:
            out.append('  ui2d: %d draws without a game-code caller' % no_caller)
        for t, e in scenes[:UI2D_SCENES_SHOW]:
            out.append('%7d ms %s' % (t, e))
    for t, e in entries:
        if e.startswith('ui2d totals: '):
            out.append('  ' + e)

    # ddraw_api meter: totals, methods per interface, surface kinds (full lists stay in the log).
    d3d = [e for _, e in entries if e.startswith('d3d7 totals: ')]
    if d3d:
        methods = collections.Counter(m.group(1) for _, e in entries
                                      for m in [re.match(r'd3d7 method (\w+)::\w+: (\d+) calls', e)]
                                      if m and int(m.group(2)) > 0)
        kinds = sum(1 for _, e in entries if re.match(r'd3d7 surface kind \d+: \d+ created', e))
        out.append(d3d[-1])
        out.append('  methods used: %s; surface kinds %d' %
                   (', '.join('%s %d' % kv for kv in sorted(methods.items())), kinds))
    elif any(e.startswith('d3d7 DirectDrawCreateEx') for _, e in entries):
        attention.append('ddraw_api: no totals (session did not end cleanly?)')

    # Our renderer: presentation, failures, DirectDraw v1 listing cost (F3.2c).
    for _, e in entries:
        if e.startswith('render11 totals: ') or e.startswith('render11 present: '):
            out.append(e)
            m = re.search(r'present failures (\d+)', e)
            if m and int(m.group(1)) > 0:
                attention.append('render11: %s present failures' % m.group(1))
    v1 = [float(m.group(1)) for _, e in entries for m in [re.search(r'DirectDrawCreate \(v1\) -> \w+ in ([\d.]+) ms', e)] if m]
    if v1:
        out.append('DirectDrawCreate v1: %d calls, %.1f ms total, max %.1f ms; kept objects: %d' %
                   (len(v1), sum(v1), max(v1), sum(1 for _, e in entries if 'DirectDraw v1 object kept' in e)))
    pm = os.path.join(folder, 'presentmon.csv')
    start = log_mtime - entries[-1][0] / 1000.0 - 5.0 if log_mtime is not None else None
    if os.path.exists(pm) and start is not None and os.path.getmtime(pm) < start:
        out.append('presentmon.csv older than this session: skipped')
    elif os.path.exists(pm):
        try:
            for line in presentmon.summarize(pm):
                out.append('  ' + line)
        except (OSError, ValueError) as err:
            out.append('presentmon csv unreadable: %s' % err)

    # Mark key: what the player saw, lined up with the stalls around it (+-MARK_WINDOW_MS).
    marks = [(t, e) for t, e in entries if re.match(r'mark \d+: ', e)]
    if marks:
        out.append('marks: %d' % len(marks))
    for t, e in marks:
        out.append('%7d ms %s' % (t, e))
        for _, st, se in sorted(stalls, key=lambda x: x[1]):
            if abs(st - t) <= MARK_WINDOW_MS:
                out.append('      %+6d ms %s' % (st - t, se))

    faults = [(t, e) for t, e in entries if e.startswith('fault: ')]
    for t, e in faults:
        out.append('%7d ms %s' % (t, e))
    if faults:
        attention.append('%d fault site(s)' % len(faults))

    for t, e in entries:
        if e.startswith('fatal: ') or e.startswith('minidump ') or e.startswith('snapshot key'):
            out.append('%7d ms %s' % (t, e))
        if e.startswith('fatal: '):
            attention.append('fatal exception')
        if e.startswith('minidump failed'):
            attention.append('minidump failed')
        m = re.match(r'minidump written \([\w-]+\) in \d+ ms: (.*)$', e)
        if m:
            path = m.group(1).strip()
            if not os.path.exists(path):
                path = os.path.join(folder, os.path.basename(path))
            if os.path.exists(path):
                try:
                    s = dmp.Dump(path).summary()
                    x = s['exception']
                    out.append('    dump: %s' % ('exception %08x (%s) at %s' % (x['code'], x['name'], x['where'])
                                                 if x else 'snapshot, no exception'))
                except (OSError, ValueError) as err:
                    out.append('    dump unreadable: %s' % err)
            if 'snap_' not in os.path.basename(path):
                attention.append('crash dump')

    peak = next((e for _, e in reversed(entries) if e.startswith('mem peak: ')), None)
    mems = [e for _, e in entries if e.startswith('mem: ')]
    if peak:
        out.append(peak)
    elif mems:
        out.append('last ' + mems[-1])
    vmax = 0
    for e in mems + ([peak] if peak else []):
        m = re.search(r'virtual=(\d+) MB', e)
        if m:
            vmax = max(vmax, int(m.group(1)))
    if vmax >= VIRTUAL_WARN_MB:
        attention.append('address space %d MB (limit 2048)' % vmax)

    last_t, last = entries[-1]
    if not last.startswith('session end'):
        out.append('no clean end: last line at %d ms: %s' % (last_t, last.splitlines()[0][:160]))
        attention.append('session did not end cleanly')
    else:
        out.append('%s at %d ms' % (last, last_t))
    return out, attention


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dir', default=os.path.join(GAME_DIR, 'mm9revival'))
    ap.add_argument('--prev', action='store_true')
    a = ap.parse_args(argv)
    path = os.path.join(a.dir, 'mm9revival.prev.log' if a.prev else 'mm9revival.log')
    if not os.path.exists(path):
        print('no log: %s' % path)
        return 1
    with open(path, encoding='utf-8', errors='replace') as f:
        text = f.read()
    print('log: %s (modified %s)' % (path, __import__('time').ctime(os.path.getmtime(path))))
    report, attention = triage(text, a.dir, os.path.getmtime(path))
    for line in report:
        print(line)
    if attention:
        print('ATTENTION: ' + '; '.join(sorted(set(attention))))
        return 1
    print('clean')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
