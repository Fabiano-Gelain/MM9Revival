"""Summarize a PresentMon CSV: how the game's frames reached the screen.

Usage: py -3 tools/presentmon.py <capture.csv> [--process lithtech.exe]

Answers: present mode (Hardware: Independent Flip = no compositor; Composed = DWM copies the frame),
tearing allowed, sync interval, frame-to-frame time (between presents) and display-to-display time
(between frames shown), with avg/p50/p99/max, and dropped (never shown) frames. Works with the
PresentMon 1.x column names and the 2.x ones (MsBetweenPresents / FrameTime, MsBetweenDisplayChange /
DisplayedTime, MsUntilDisplayed / DisplayLatency).
"""
import csv
import sys
from collections import Counter


def pick(header, *names):
    # PresentMon 2.x writes msBetweenPresents, 1.x MsBetweenPresents: match without case.
    lower = {h.lower(): h for h in header}
    for n in names:
        if n.lower() in lower:
            return lower[n.lower()]
    return None


def stats(values):
    v = sorted(x for x in values if x > 0)
    if not v:
        return None
    n = len(v)
    return {
        'n': n,
        'avg': sum(v) / n,
        'p50': v[n // 2],
        'p99': v[min(n - 1, int(0.99 * (n - 1) + 0.5))],
        'max': v[-1],
        'over_20': sum(1 for x in v if x > 20.0),
    }


def fmt(s):
    if not s:
        return 'none'
    return ('%d frames, avg %.2f ms (%.2f fps), p50 %.2f, p99 %.2f, max %.2f, > 20 ms: %d'
            % (s['n'], s['avg'], 1000.0 / s['avg'], s['p50'], s['p99'], s['max'], s['over_20']))


def num(x):
    try:
        return float(x)
    except (TypeError, ValueError):
        return 0.0


def summarize(path, process='lithtech.exe'):
    with open(path, newline='', encoding='utf-8-sig', errors='replace') as f:
        rows = list(csv.DictReader(f))
    if not rows:
        return ['presentmon: no rows']
    header = rows[0].keys()
    app = pick(header, 'Application', 'ProcessName')
    if app:
        rows = [r for r in rows if r[app].lower() == process.lower()]
    if not rows:
        return ['presentmon: no rows for %s' % process]
    mode = pick(header, 'PresentMode')
    tear = pick(header, 'AllowsTearing')
    sync = pick(header, 'SyncInterval')
    runtime = pick(header, 'PresentRuntime', 'Runtime')
    between = pick(header, 'MsBetweenPresents', 'FrameTime')
    display = pick(header, 'MsBetweenDisplayChange', 'DisplayedTime')
    latency = pick(header, 'MsUntilDisplayed', 'DisplayLatency')
    dropped = pick(header, 'Dropped')
    out = ['presentmon: %s, %d presents' % (process, len(rows))]
    for name, col in (('present mode', mode), ('allows tearing', tear), ('sync interval', sync),
                      ('runtime', runtime)):
        if col:
            c = Counter(r[col] for r in rows)
            out.append('%s: %s' % (name, ', '.join('%s %d' % (k, v) for k, v in c.most_common())))
    if between:
        out.append('between presents: ' + fmt(stats(num(r[between]) for r in rows)))
    if display:
        out.append('between displayed frames: ' + fmt(stats(num(r[display]) for r in rows)))
    if latency:
        s = stats(num(r[latency]) for r in rows)
        if s:
            out.append('present to display: avg %.2f ms, p99 %.2f, max %.2f' % (s['avg'], s['p99'], s['max']))
    if dropped:
        out.append('dropped (never shown): %d' % sum(1 for r in rows if r[dropped].strip() in ('1', 'True')))
    elif display:
        out.append('not displayed: %d' % sum(1 for r in rows if num(r[display]) <= 0))
    return out


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    process = 'lithtech.exe'
    if '--process' in sys.argv:
        process = sys.argv[sys.argv.index('--process') + 1]
    for line in summarize(sys.argv[1], process):
        print(line)
    return 0


if __name__ == '__main__':
    sys.exit(main())
