"""Automatic tests: no game, no window. Exit 0 = all passed.

py -3 tests/run_tests.py [--config Release]
1. core_tests.exe: hooks (byte check), log, INI, meters, hotkeys, memory sample.
2. proxy host: our dinput.dll loaded through a static import like the game exe:
   - plain process: pure forwarder (no folder, no log), DirectInputCreateA(0x700) succeeds;
   - MM9R_HOST=test: stamped log, meters listed, hooks listed, call forwarded to the system DLL;
   - crash: a null write after the host sets its own filter -> fault logged, minidump written and readable,
     the host's filter still reached (chained).
3. triage on synthetic logs (clean -> 0, faults/skips/no end -> 1).
4. deploy/restore round trip on fake game folders (with and without an original dinput.dll).
5. ddraw11 (our DDraw7/D3D7 on D3D11) on WARP: the renderer's 2D/movie call sequence, pixels compared.
"""
import argparse
import hashlib
import os
import random
import re
import shutil
import struct
import subprocess
import time
import sys
import zipfile
from concurrent.futures import ProcessPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import dmp  # noqa: E402
import rez  # noqa: E402
import presentmon  # noqa: E402
import triage  # noqa: E402
import ui2d_report  # noqa: E402
import abdiff  # noqa: E402
import still_diff  # noqa: E402
import drops  # noqa: E402
import profile_diff  # noqa: E402
import hud_edges_check  # noqa: E402
import reproj_check  # noqa: E402
import sun_check  # noqa: E402
import wlight  # noqa: E402
import wgeom  # noqa: E402
import wbake  # noqa: E402
import shader_cache  # noqa: E402
import shader_time  # noqa: E402
import saves  # noqa: E402
import package  # noqa: E402

OUT = os.path.join(ROOT, 'tests', 'output')
failed = []


def check(cond, what):
    print('  %s %s' % ('ok  ' if cond else 'FAIL', what))
    if not cond:
        failed.append(what)


def read(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return f.read()


def fresh(path):
    shutil.rmtree(path, ignore_errors=True)
    os.makedirs(path)
    return path


def run(args, env=None, cwd=None, timeout=120):
    e = dict(os.environ)
    e.pop('MM9R_HOST', None)
    if env:
        e.update(env)
    return subprocess.run(args, env=e, cwd=cwd, capture_output=True, text=True, timeout=timeout)


def test_core(bin_dir):
    print('== core_tests')
    r = run([os.path.join(bin_dir, 'core_tests.exe'), fresh(os.path.join(OUT, 'core'))])
    print('  ' + r.stdout.strip().replace('\n', '\n  '))
    check(r.returncode == 0, 'core_tests exit 0')


def warm_shaders():
    """After a shader edit every WARP process compiled the same main pixel shader variants (12 at once, over 2 minutes):
    compiled here once, one process per variant, with the renderer's own compiler call, and given to every cache."""
    main_cache = os.path.join(OUT, 'shaders_test.bin')
    recs = shader_cache.read(main_cache)
    src = shader_time.ps_source(shader_time.DEVICE).encode()
    vs = shader_time.variants(main_cache)
    have = {k for k, _ in recs}
    keys = {}
    for target, macros in vs:
        head = b'ps|' + target.encode() + b'|' + b''.join(('%s=%s;' % m).encode() for m in macros)
        # The key as the renderer wrote it for the older source (an unknown layout warms nothing).
        if any(k.startswith(head + b'|') for k in have) and head + b'|' + src not in have:
            keys[head + b'|' + src] = (target, macros)
    if not keys:
        return
    with ProcessPoolExecutor(max_workers=min(9, os.cpu_count() or 4)) as ex:
        res = list(ex.map(shader_time.compile_one, [src.decode()] * len(keys), [t for t, _ in keys.values()],
                          [m for _, m in keys.values()]))
    new = [(k, r[1]) for k, r in zip(keys, res) if r[1]]  # one that fails is left to the tests, which report it
    paths = [main_cache] + [os.path.join(OUT, 'shaders_%s.bin' % part_name(*p)[8:]) for p in WARP_PARTS]
    for p in paths:
        old = shader_cache.read(p)
        if old:
            shader_cache.write(p, old + [r for r in new if r[0] not in {k for k, _ in old}])
    print('== shaders compiled once for every WARP test: %d of %d' % (len(new), len(keys)))


def start_ddraw11(bin_dir):
    """Starts the WARP tests (the longest group) so the other groups run meanwhile (T1); test_ddraw11 collects them."""
    e = dict(os.environ)
    e.pop('MM9R_HOST', None)
    # The shader cache lives beside the output folder, kept across runs (T1; compacted by the test).
    # Output to a file, not a pipe: a full unread pipe blocks the child until the end (~60 KB of lines).
    d = fresh(os.path.join(OUT, 'ddraw11'))
    out = open(os.path.join(OUT, 'ddraw11_stdout.txt'), 'w', encoding='utf-8')
    exe = os.path.join(bin_dir, 'ddraw11_tests.exe')
    low = subprocess.BELOW_NORMAL_PRIORITY_CLASS  # 12 processes: the PC stays usable, the timed tests keep their time
    proc = subprocess.Popen([exe, d, os.path.join(OUT, 'shaders_test.bin'), '--no-parts'],
                            env=e, stdout=out, stderr=subprocess.STDOUT, creationflags=low)
    proc.out_file = out
    proc.parts = []
    for part in WARP_PARTS:  # each in its own process: own output folder, log and shader cache
        name = part_name(*part)
        cache = os.path.join(OUT, 'shaders_%s.bin' % name[8:])
        if not os.path.exists(cache) and os.path.exists(os.path.join(OUT, 'shaders_test.bin')):
            shutil.copyfile(os.path.join(OUT, 'shaders_test.bin'), cache)
        pout = open(os.path.join(OUT, name + '_stdout.txt'), 'w', encoding='utf-8')
        p = subprocess.Popen([exe, fresh(os.path.join(OUT, name)), cache,
                              '--' + part[0], *part[1:]], env=e, stdout=pout, stderr=subprocess.STDOUT, creationflags=low)
        p.out_file = pout
        proc.parts.append(p)
    return proc


# The water, draw batch and shadow map tests: most of the time of a single run.
WARP_PARTS = [('water', '0', '2.4', '1'), ('water', '0', '2.4', '2'), ('water', '0', '2.4', '3'),
              ('water', '4', '3.2', '1'), ('water', '4', '3.2', '2'), ('water', '4', '3.2', '3'), ('batch', '0', '1.0'), ('batch', '4', '2.4'),
              ('water', '0', '1.0'), ('water', '4', '1.0'), ('sun', '0', '1.0')]


def part_name(kind, msaa, scale, section=''):
    x1 = 'x1' if kind == 'water' and scale == '1.0' else ''
    return 'ddraw11_%s%s%s%s' % (kind, msaa, x1, '_' + section if section else '')


def merge_part_caches():
    """shaders_test.bin gets the shaders only the part processes compiled: the deploy primes the game from it (T1)."""
    main_cache = os.path.join(OUT, 'shaders_test.bin')
    recs = shader_cache.read(main_cache)
    have = {k for k, _ in recs}
    for part in WARP_PARTS:
        for k, v in shader_cache.read(os.path.join(OUT, 'shaders_%s.bin' % part_name(*part)[8:])):
            if k not in have:
                have.add(k)
                recs.append((k, v))
    shader_cache.write(main_cache, recs)


def test_ddraw11(proc):
    print('== ddraw11 (WARP, no window)')
    text = ''
    for p in [proc] + proc.parts:
        p.wait(timeout=600)
        p.out_file.close()
        text += read(p.out_file.name) + '\n'
    for p, part in zip(proc.parts, WARP_PARTS):
        check(p.returncode == 0, 'ddraw11_tests --%s exit 0' % ' '.join(part))
    merge_part_caches()
    r = subprocess.CompletedProcess(proc.args, proc.returncode, text, '')
    for line in r.stdout.splitlines():
        t = line.strip()
        if t.startswith('ok '):
            check(True, 'ddraw11: ' + t[3:].strip())
        elif t.startswith('FAIL '):
            check(False, 'ddraw11: ' + t[5:].strip())
        elif t:
            print('    ' + t)
    check(r.returncode == 0, 'ddraw11_tests exit 0')
    log = read(os.path.join(OUT, 'ddraw11', 'ddraw11.log'))
    picks = [l for l in log.splitlines() if 'render11 pick: (15,445) draw' in l]
    check(len(picks) == 1 and ' in d 0.000 ' in picks[0] and 'pixel ff00ff00' in picks[0].lower(),
          'pick meter: the covering draw logged once with the green pixel after it')
    check(any('render11 pick: frame end, 4 draws, 1 lines' in l for l in log.splitlines()),
          'pick meter: the next present ends the pick frame (its draw + 3 census draws)')
    cen = [l for l in log.splitlines() if 'render11 census: g' in l and ' first ' in l]
    cenv = [l for l in log.splitlines() if 'render11 census: g' in l and ' xyzw ' in l]
    cenm = [l for l in log.splitlines() if 'render11 census: proj ' in l or 'render11 census: viewport ' in l]
    check(any('render11 census: frame end, 3 draws, 2 groups' in l for l in log.splitlines()) and len(cen) == 2
          and ' draws 2 verts 8 ' in cen[0] and 'blend 0 ' in cen[0] and ' draws 1 verts 4 ' in cen[1]
          and 'blend 1 ' in cen[1], 'frame census: 3 draws in 2 groups (state change), draw order kept')
    check(len(cenv) == 8 and len(cenm) == 2, 'frame census: 4 sample vertices per group, viewport and projection logged')
    check(all(' diffuse ' in l for l in cenv), 'frame census: each sample vertex carries its diffuse (F5.6b1)')


def host_dir(bin_dir, name, helper=True):
    d = fresh(os.path.join(OUT, name))
    for f in ('proxy_host.exe', 'dinput.dll'):
        shutil.copy(os.path.join(bin_dir, f), d)
    if helper:
        os.makedirs(os.path.join(d, 'mm9revival'))
        shutil.copy(os.path.join(bin_dir, 'crashdump.exe'), os.path.join(d, 'mm9revival'))
        with open(os.path.join(d, 'mm9revival', 'mm9revival.ini'), 'w') as f:
            f.write('[Debug]\nCrashReport=2\n')  # the crash report without its message box
    return d


def test_host(bin_dir):
    print('== proxy host: plain process (forwarder only)')
    d = host_dir(bin_dir, 'host_plain', helper=False)
    r = run([os.path.join(d, 'proxy_host.exe')], cwd=d)
    check(r.returncode == 0, 'DirectInputCreateA(0x700) succeeds through the proxy: ' + r.stdout.strip())
    check(not os.path.exists(os.path.join(d, 'mm9revival')), 'no mm9revival folder in a non-game process')

    print('== proxy host: MM9R_HOST=test')
    d = host_dir(bin_dir, 'host_test')
    cfg = os.path.join(d, 'autoexec.cfg')
    factory = b'"MouseSensitivity" "0.004625"\r\nscale "##mouse" "##x-axis" 0.011991\r\nscale "##mouse" "##y-axis" 0.011991\r\n'
    with open(cfg, 'wb') as fh:
        fh.write(factory)
    r = run([os.path.join(d, 'proxy_host.exe')], env={'MM9R_HOST': 'test'}, cwd=d)
    with open(cfg, 'rb') as fh:
        got = fh.read()
    check(got == factory.replace(b'0.004625', b'0.002970').replace(b'0.011991', b'0.002970') and not os.path.exists(cfg + '.mm9r'),
          'factory mouse speed replaced in autoexec.cfg (D598)')
    check(r.returncode == 0, 'DirectInputCreateA(0x700) succeeds: ' + r.stdout.strip())
    log_path = os.path.join(d, 'mm9revival', 'mm9revival.log')
    check(os.path.exists(log_path), 'log written in mm9revival\\')
    log = read(log_path) if os.path.exists(log_path) else ''
    lines = log.splitlines()
    check(bool(lines) and 'MM9Revival' in lines[0] and 'dinput.dll stamp' in lines[0], 'first line is the build stamp')
    check('hook: SetUnhandledExceptionFilter' in log and 'installed' in log, 'crash filter hook installed')
    check('hook: input_init (observer) at 004306da skipped' in log, 'game hook skipped outside the game exe')
    wide_on = 'wide: monitor ' in log and 'logical ' in log  # widescreen only on a monitor wider than 4:3
    check(('hooks: 2 installed, 19 skipped' if wide_on else 'hooks: 2 installed, 18 skipped') in log, 'hook summary line (light grid fill + 3 stall + 1 pace + 1 frame cap + 2 anim ms + game clock + clamp compare patch + GetObjectColor + 4 sound + widescreen config save (wide monitor) + 2 mouse look skip outside the game; wndproc meter API hook installs)')
    check('wide: off' in log or 'hook: engine config save (widescreen ScreenWidth restore) at 0040f1eb skipped' in log, 'widescreen: off, or its engine hook skipped outside the game exe')
    check('timing: [Timing] MinStep=0.001 AnimCarry=0 Clock=qpc ColorCarry=0 -> min step 0.0100 s (stock clamp), anim carry off (anim feeds stock), clock stock' in log, 'high-fps defaults (D78) fall back to stock timing outside the game')
    check('hook: frame_limiter (frame cap) at 0040e105 skipped' in log, 'frame cap hook skipped outside the game exe')
    check('limiter: [Timing] Limiter=precise MaxFps=auto -> start precise auto ' in log and 'hook skipped: stock limiter' in log,
          'frame cap defaults logged, stock limiter kept when the hook skips')
    check('hook: server_update (pace) at 0045bd2c skipped' in log, 'pace hook skipped outside the game exe')
    check('hook: render_attached at 0040ce90 skipped' in log, 'render_attached hook skipped outside the game exe')
    check(sum(1 for l in lines if '] meter: ' in l) == 52, '52 meters listed')
    check(any('] meter: ddraw_api' in l and 'heavy off' in l for l in lines), 'ddraw_api meter off outside the test profile (F5.6h)')
    check('render: [Render] Backend=revival -> revival' in log, 'renderer backend defaults to revival (D63)')
    check('stall totals: 0 frames' in log, 'stall totals at session end')
    check('ui2d totals: 0 blits' in log, 'ui2d totals at session end')
    check('hid_guard: on ([Fixes] HidGuard)' in log, 'hid guard on by default')
    check('hook: HidP_GetCaps (hid guard) at' in log, 'hid guard hooked before DirectInputCreateA is forwarded')
    check('meters: test profile off' in log, 'test profile off by default')
    check('dinput: system dinput.dll loaded' in log, 'system dinput.dll loaded by full path')
    check('startup: DirectInputCreateA(version 0x700) from proxy_host.exe+' in log and '-> hr 00000000' in log,
          'startup meter logs the call, its caller and hr')
    check('mem: private=' in log and 'mem peak: ' in log, 'memory meter sample and peak')
    check(lines and 'session end (process exit)' in lines[-1], 'clean session end line')

    print('== proxy host: crash')
    for i in range(7):  # old dumps and reports: only the newest 5 of each stay; a full-memory one is never deleted
        for f in ('mm9revival_2020010%d_000000.dmp' % (i + 1), 'crash_reports/mm9revival_2020010%d_000000.zip' % (i + 1)):
            p = os.path.join(d, 'mm9revival', f)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'wb') as fh:
                fh.write(b'old')
    big = os.path.join(d, 'mm9revival', 'mm9revival_20190101_000000.dmp')
    with open(big, 'wb') as fh:
        fh.truncate((200 << 20) + 1)
    r = run([os.path.join(d, 'proxy_host.exe'), 'crash'], env={'MM9R_HOST': 'test'}, cwd=d)
    check(r.returncode == 42 and 'own filter reached' in r.stdout, "host's own filter still reached (exit 42)")
    log = read(log_path)
    check('crash: unhandled-exception filter set by proxy_host.exe+' in log, 'later filter chained below ours')
    check('fault: access violation at proxy_host.exe+' in log and 'write 00000000' in log, 'fault line with module+offset')
    check('  regs eax=' in log and '  ebp chain:' in log and '  stack refs:' in log, 'registers and stack lines')
    check('fatal: unhandled exception c0000005' in log, 'fatal line')
    check('crash: dump helper started (pid' in log, 'dump helper process started')
    check('minidump written (helper) in' in log, 'minidump written by the helper process')
    reports = os.path.join(d, 'mm9revival', 'crash_reports')
    end = time.time() + 20  # the helper makes the report after the process ended
    zips = []
    while time.time() < end and not zips:
        time.sleep(0.1)
        zips = [f for f in os.listdir(reports) if not f.startswith('mm9revival_2020')]
    while time.time() < end and len(os.listdir(os.path.join(d, 'mm9revival'))) > 10:
        time.sleep(0.1)
    time.sleep(0.3)
    dumps = [f for f in os.listdir(os.path.join(d, 'mm9revival')) if f.endswith('.dmp')]
    check(os.path.exists(big) and len(dumps) == 6 and len(os.listdir(reports)) == 5,
          'newest 5 dumps and reports kept, full-memory dump kept (%d, %d)' % (len(dumps), len(os.listdir(reports))))
    os.remove(big)
    for f in dumps:
        if f.startswith('mm9revival_2020'):
            os.remove(os.path.join(d, 'mm9revival', f))
    dumps = [f for f in dumps if f[:15] not in ('mm9revival_2020', 'mm9revival_2019')]
    if zips and dumps:
        with zipfile.ZipFile(os.path.join(reports, zips[0])) as z:
            check(z.testzip() is None and z.namelist() == ['crash.dmp', 'mm9revival.log', 'mm9revival.ini'],
                  'crash report zip whole: %s' % z.namelist())
            with open(os.path.join(d, 'mm9revival', dumps[0]), 'rb') as fh:
                check(z.read('crash.dmp') == fh.read(), 'the report holds the dump')
            check(b'minidump written' in z.read('mm9revival.log'), "the report's log goes to the end of the session")
    else:
        check(False, 'crash report written')
    print('== crash report zip')
    rd = fresh(os.path.join(OUT, 'report'))
    rnd = random.Random(1)
    noise = bytes(rnd.randrange(256) for _ in range(70000))
    # zeros, runs, text, every distance up to and past the window, incompressible, tiny, empty
    for i, data in enumerate((b'\0' * 3000000, b'abc' * 90000 + b'x', noise, noise[:32768] * 3, noise[:32769] * 3,
                              b''.join(noise[:k] for k in range(1, 700)), bytes(range(256)) * 300, b'a', b'abcd', b'')):
        p = os.path.join(rd, 'mm9revival_30000101_00000%d.dmp' % i)
        with open(p, 'wb') as fh:
            fh.write(data)
        r = run([os.path.join(bin_dir, 'crashdump.exe'), '--report', p])
        with zipfile.ZipFile(os.path.join(rd, 'crash_reports', os.path.basename(p)[:-4] + '.zip')) as z:
            size = z.getinfo('crash.dmp').compress_size
            check(r.returncode == 0 and z.testzip() is None and z.read('crash.dmp') == data,
                  'case %d: %d bytes in %d, read back equal' % (i, len(data), size))
    check(len(dumps) == 1, 'one .dmp file: %s' % dumps)
    if dumps:
        s = dmp.Dump(os.path.join(d, 'mm9revival', dumps[0])).summary()
        x = s['exception']
        check(x and x['code'] == 0xC0000005 and x['where'].startswith('proxy_host.exe+'),
              'dmp.py reads the exception: %s' % (x and x['where']))
    rep, att = triage.triage(log, os.path.join(d, 'mm9revival'))
    check(any('dump: exception c0000005' in l for l in rep), 'triage symbolizes the dump')
    check('fatal exception' in att and 'crash dump' in att, 'triage flags the crash')

    print('== proxy host: crash without the helper (in-process fallback)')
    d = host_dir(bin_dir, 'host_nohelper', helper=False)
    r = run([os.path.join(d, 'proxy_host.exe'), 'crash'], env={'MM9R_HOST': 'test'}, cwd=d)
    log = read(os.path.join(d, 'mm9revival', 'mm9revival.log'))
    check(r.returncode == 42, 'exit 42')
    check('crash: dump helper missing: dumps in-process' in log, 'missing helper logged')
    check('minidump written (in-process) in' in log, 'in-process fallback dump written')


def overrun_devices():
    r = run([sys.executable, os.path.join(ROOT, 'tools', 'hidscan.py')])
    return [l for l in r.stdout.splitlines() if l.startswith('OVERRUN ')]


def probe_dir(bin_dir, name, ini=None):
    d = fresh(os.path.join(OUT, name))
    for f in ('diprobe.exe', 'dinput.dll'):
        shutil.copy(os.path.join(bin_dir, f), d)
    os.makedirs(os.path.join(d, 'mm9revival'))
    shutil.copy(os.path.join(bin_dir, 'crashdump.exe'), os.path.join(d, 'mm9revival'))
    if ini:
        with open(os.path.join(d, 'mm9revival', 'mm9revival.ini'), 'w') as f:
            f.write(ini)
    return d


def test_hid_guard(bin_dir):
    # The game's first EnumDevices (DI7, all devices, attached only) through our proxy, with the real devices
    # plugged into this machine (docs/research/crashes_guards.md).
    print('== hid guard: diprobe enum7 through our dinput.dll')
    bad = overrun_devices()
    if not bad:
        print('  skipped: no overrunning HID device plugged (hidscan); plug the G533 dongle to run it')
        return
    print('  hidscan: %d overrunning collection(s)' % len(bad))
    for i in range(3):
        d = probe_dir(bin_dir, 'probe_guard%d' % (i + 1))
        r = run([os.path.join(d, 'diprobe.exe'), 'enum7'], env={'MM9R_HOST': 'test'}, cwd=d)
        log = read(os.path.join(d, 'mm9revival', 'mm9revival.log'))
        # dinput.dll asks for the caps more than once per collection: count distinct collections.
        rej_lines = [l.split('] ', 1)[1] for l in log.splitlines() if '] hid_guard: collection page' in l]
        rejected = len(set(rej_lines))
        devices = sum(1 for l in r.stdout.splitlines() if l.lstrip()[:1].isdigit() and ' type=' in l)
        check(r.returncode == 0, 'run %d: enum7 exits 0 with the guard (exit %#x)' % (i + 1, r.returncode & 0xffffffff))
        # Two units of one device give identical lines (same text) in both: compare distinct texts (8BitDo Ultimate 2
        # pair, 2026-12-08).
        kinds = len(set(b.split(' top ', 1)[1] for b in bad))
        check(rejected == kinds, 'run %d: guard rejected %d kind(s) of collection, hidscan finds %d (%d collections)'
              % (i + 1, rejected, kinds, len(bad)))
        check('fault:' not in log, 'run %d: no fault in the log' % (i + 1))
        print('  run %d: exit %d, %d devices listed, %d collections rejected (%d calls)'
              % (i + 1, r.returncode, devices, rejected, len(rej_lines)))
    print('== hid guard off ([Fixes] HidGuard=0): the stock crash must come back')
    d = probe_dir(bin_dir, 'probe_noguard', ini='[Fixes]\nHidGuard=0\n')
    r = run([os.path.join(d, 'diprobe.exe'), 'enum7'], env={'MM9R_HOST': 'test'}, cwd=d)
    log = read(os.path.join(d, 'mm9revival', 'mm9revival.log'))
    check('hid_guard: OFF' in log and 'HidP_GetCaps' not in log, 'switch off: no guard hook')
    check(r.returncode != 0, 'without the guard enum7 crashes (exit %#x)' % (r.returncode & 0xffffffff))


CLEAN = """[        0] MM9Revival 0.1.0-dev | dinput.dll stamp 1 | host lithtech.exe stamp 3c7bfcd1 size 1 (known build)
[        1] hook: SetUnhandledExceptionFilter at 75000000 installed
[        1] hook: input_init (observer) at 004306da installed
[        1] hooks: 2 installed, 0 skipped
[        1] meters: test profile off, 1 registered
[        1] meter: hooks            light on  | q
[      900] startup: input Init (0x4306da) entered 900 ms after attach
[      950] load: server world 'Worlds/Town' 2300 ms (result 0, thread render)
[      960] stall: frame 12 took 2400 ms; server_load 1 calls 2300.0 ms; other 100.0 ms
[      970] stall: frame 40 took 300 ms; optimize_retile 2 calls 250.0 ms (960000); other 50.0 ms
[      900] mem: private=100 MB virtual=500 MB largest_free=900 MB
[     5000] mem peak: private=100 MB virtual=600 MB smallest largest_free=800 MB
[     4999] stall totals: 100 frames, 2 stalls (2700 ms in stalls), worst frame 2400 ms
[     5000] session end (process exit)
"""

UI2D_LINES = """[     1000] ui2d: renderer attached, screen 800x600
[     1100] ui2d: blit frame 3 surf 30x20 src (0,0,30,20) dst (17,542,47,562) size 30x20 flags 00000000 00000000 from cshell.dll+0x1a2b3
[     1101] ui2d: blit frame 3 surf 800x600 src (0,0,800,600) dst (0,0,800,600) size 800x600 flags 00000000 00000000 from lithtech.exe+0xb000 (no game-code frame)
[     1101] ui2d: parts frame 3 surf 1375x24 count 12 box (308,194,420,218) size 112x24 from cshell.dll+0x1b000 <- cshell.dll+0x1c000
[     1102] ui2d: frame 3: 150 draws, 3 new
[     1200] ui2d: scene frame 4 mode 2 rect (0,0,800,600) fov x 90.00 y 67.50 deg, vertical stretch 1.122
[     1300] ui2d: click left frame 5 screen (100,200) client (100,200) of 800x600
[     1301] ui2d: game sees left at (31,83) frame 5, client 2560x1440
[     4998] ui2d totals: 10 blits, 0 warps, 1 scenes; 2 distinct draws (2 logged, 0 dropped), 1 scene lines, 1 clicks
"""


def test_presentmon():
    print('== presentmon summary on a synthetic CSV')
    path = os.path.join(OUT, 'presentmon_synth.csv')
    os.makedirs(OUT, exist_ok=True)
    head = 'Application,ProcessID,SwapChainAddress,Runtime,SyncInterval,PresentFlags,AllowsTearing,PresentMode,' \
           'Dropped,TimeInSeconds,msBetweenPresents,msBetweenDisplayChange,msInPresentAPI,msUntilDisplayed'
    rows = [head]
    for i in range(100):
        ms = 50.0 if i == 50 else 16.667
        rows.append('lithtech.exe,1,0x1,DXGI,1,0,0,Hardware: Independent Flip,%d,%f,%f,%f,0.1,2.0'
                    % (1 if i == 70 else 0, i / 60.0, ms, 0.0 if i == 70 else ms))
    rows.append('other.exe,2,0x2,DXGI,0,512,1,Composed: Flip,0,0,5,5,0.1,1')
    with open(path, 'w', newline='', encoding='utf-8-sig') as f:
        f.write('\n'.join(rows) + '\n')
    out = presentmon.summarize(path)
    check(out[0] == 'presentmon: lithtech.exe, 100 presents', 'only the game rows counted')
    check('present mode: Hardware: Independent Flip 100' in out, 'present mode counted')
    check('allows tearing: 0 100' in out and 'sync interval: 1 100' in out, 'tearing and sync interval counted')
    b = [l for l in out if l.startswith('between presents:')]
    check(b and 'max 50.00' in b[0] and '> 20 ms: 1' in b[0], 'hitch found in present intervals')
    check('dropped (never shown): 1' in out, 'dropped frame counted')


def test_abdiff():
    print('== abdiff on synthetic shots')
    import numpy as np
    from PIL import Image
    d = fresh(os.path.join(OUT, 'abdiff'))
    a = np.full((60, 80, 3), 100, np.uint8)
    b = a.copy()
    b[0:6, 0:8] = [140, 100, 100]   # one grid cell (8x6 of a 10x10 grid) differs by 40 in red
    b[30, 40] = [103, 100, 100]     # under the tolerance
    Image.fromarray(a).save(os.path.join(d, 'gog_s_w00180.bmp'))
    Image.fromarray(b).save(os.path.join(d, 'ours_s_w00180.bmp'))
    Image.fromarray(a).save(os.path.join(d, 'gog_lonely.bmp'))
    rc = abdiff.main([d, '--tol', '8'])
    rep = read(os.path.join(d, 'abdiff', 'report.txt')).splitlines()
    check(rc == 0 and len([l for l in rep if not l.startswith(' ')]) == 1, 'one pair found, lonely shot skipped')
    check(rep and rep[0].startswith('s_w00180: 1.00% pixels differ > tol, max 40'), 'share and max of the difference')
    check(len(rep) > 1 and rep[1].startswith('  cell (0,0)-(8,6): 100.0% differ'), 'worst cell located')
    check(os.path.exists(os.path.join(d, 'abdiff', 's_w00180_ab.png')), 'side-by-side sheet written')
    check(abdiff.main([fresh(os.path.join(OUT, 'abdiff_empty'))]) == 2, 'no pairs -> exit 2')
    # Animation mask: the second A run moves the same cell, so outside animation nothing differs.
    d2 = fresh(os.path.join(OUT, 'abdiff_mask'))
    a2 = a.copy()
    a2[0:6, 0:8] = [60, 100, 100]
    c = b.copy()
    c[50, 70] = [100, 100, 160]     # one static pixel differs
    Image.fromarray(a).save(os.path.join(d2, 'gog_m.bmp'))
    Image.fromarray(a2).save(os.path.join(d2, 'gog2_m.bmp'))
    Image.fromarray(c).save(os.path.join(d2, 'ours_m.bmp'))
    rc = abdiff.main([d2, '--mask', 'gog2', '--grow', '1', '--limit', '0.5'])
    rep = read(os.path.join(d2, 'abdiff', 'report.txt')).splitlines()
    m = rep[0] if rep else ''
    check('outside animation 0.0' in m and 'animation mask' in m, 'animated cell left out: %s' % m[-60:])
    check(rc == 0 and rep[-1].startswith('abdiff: 1 pairs, 0 over'), 'within limit -> exit 0')
    check(abdiff.main([d2, '--limit', '0.5']) == 1, 'no mask, 1.2% over 0.5% limit -> exit 1')
    # A second A run of another scene (camera moved by stray input) makes the mask invalid.
    a3 = a.copy()
    a3[:, :40] = [0, 0, 0]
    Image.fromarray(a3).save(os.path.join(d2, 'gog2_m.bmp'))
    rc = abdiff.main([d2, '--mask', 'gog2', '--limit', '1.5'])
    rep = read(os.path.join(d2, 'abdiff', 'report.txt'))
    check(rc == 1 and 'mask invalid' in rep, 'mask over 20% of the image -> invalid, exit 1')


def test_still_diff():
    print('== still_diff on synthetic consecutive shots')
    import numpy as np
    from PIL import Image
    d = fresh(os.path.join(OUT, 'still_diff'))
    a = np.full((60, 80, 3), 100, np.uint8)
    b = a.copy()
    b[10:20, 10:20] = [102, 100, 100]  # light blend: 2 levels, under the tolerance
    c = b.copy()
    c[40:50, 30:40] = [10, 10, 10]     # a flicker: 100 pixels change by 92
    for i, im in enumerate((a, b, c, b)):
        Image.fromarray(im).save(os.path.join(d, 'r_w%05d.bmp' % (300 + i)))
    Image.fromarray(c).save(os.path.join(d, 'r_w00301_hi.bmp'))  # high-res copies are left out
    check(still_diff.main([d, '--limit', '50']) == 1, 'flicker of 100 px over a 50 px limit -> exit 1')
    check(still_diff.main([d, '--box', '0,0,80,30']) == 0, 'box above the flicker: only the blend, under tol -> 0')
    check(still_diff.main([d, '--tol', '1', '--limit', '150']) == 0, 'blend counted with tol 1, still within 150')
    check(still_diff.main([d, '--glob', 'none_*.bmp']) == 2, 'no shots -> exit 2')


def test_drops():
    print('== drops on a synthetic fps track')
    d = fresh(os.path.join(OUT, 'drops'))
    p = os.path.join(d, 'track.csv')
    head = 't_s,world,x,y,z,yaw,fps,worst_ms,draws,sw_sun,sw_lamps,sw_water,drop,' + ','.join(drops.PARTS)
    good = '1,w,100,0,100,0,180,6,1000,1,1,0,0,0,.2,.5,1,1,.1,.1,.1,.1,1,1,3,5,2'
    slow = '2,w,5000,0,100,90,125,9,3000,1,1,0,1,0,.4,2.5,2,2,.1,.1,.1,.1,.1,.1,4,7,3'
    with open(p, 'w') as f:
        f.write('\n'.join([head] + [good] * 30 + [slow] * 10 + ['3,w,5']))  # the last row is cut
    rows = drops.load(p)
    out = drops.report(rows, 160, 3)
    names = head.split(',')
    check(len(set(names)) == len(names) and any(l.startswith('sun 1 lamps 1 water 0') for l in out),
          'drops: no column name twice, switches read')
    check(len(rows) == 40 and '(25%)' in out[0], 'drops: cut row left out, 25% of the time under the limit')
    check(drops.growth(rows[30:], rows[:30])[0][0] == 'light', 'drops: the part that grew most comes first')
    check(any(l.startswith('place w x 5000') and 'light +2.00' in l for l in out), 'drops: the slow place is listed')
    check(any('fixed calculation 3.00 vs 2.00' in l for l in out), 'drops: core speed, slow vs good rows')
    gpu = [dict(r, g_scene=4.0 if r['fps'] < 160 else 1.0, clk=1200.0 if r['fps'] < 160 else 2500.0) for r in rows]
    gpu = [dict({k: 0.0 for k in drops.GPU + drops.CLOCK}, **r) for r in gpu]
    out = drops.report(gpu, 160, 3)
    check(any(l.startswith('GPU, slow rows (10)') and 'scene 4.00' in l and 'clk 1200' in l for l in out)
          and any(l.startswith('GPU, good rows (30)') and 'clk 2500' in l for l in out), 'drops: GPU passes and clock')
    core = [dict(r, engine=2.0, our_draws=2.0, draws=2000.0, wide_us=2.0, moves=0.0, sibling=5.0) for r in rows]
    core[20].update(engine=3.2, our_draws=3.2, sibling=80.0)
    out = drops.report(core, 160, 3)
    check(any('bursts (1 rows)' in l and 'sibling 80.00' in l for l in out), 'drops: one slowdown of the whole frame found')
    check(drops.main([os.path.join(d, 'none.csv')]) == 2, 'drops: no file -> exit 2')


def test_profile_diff():
    print('== profile_diff on synthetic csv files')
    d = fresh(os.path.join(OUT, 'profile_diff'))
    p = os.path.join(d, 'a.csv')
    with open(p, 'w') as f:
        f.write('samples,100,waiting,10,frames,20,frame_ms,5.0\nours,10,0,20\nours,20,0,10\n'
                '8230000,100,10,40\n8230000,200,0,15\n77cf0000,50,20,5\n')
    t, h = profile_diff.load(p, lambda r: 'mm9r::f+0x%x' % r if r < 0x20 else 'g+0x0')
    check(h['frames'] == 20 and abs(t['f'] - 1.0) < 1e-9 and abs(t['g'] - 0.5) < 1e-9,
          'profile_diff: ms per frame = share of the samples x frame ms')
    check(abs(t['engine <- f'] - 2.0) < 1e-9 and abs(t['engine <- -'] - 0.75) < 1e-9 and abs(t['outside <- g'] - 0.25) < 1e-9,
          'profile_diff: code outside our DLL under the caller of ours')
    check(profile_diff.report(t, type(t)({'g': 9.0}), 1)[0].endswith(' g'), 'profile_diff: largest difference first')
    # Module rows name the renderer even when another module has more samples; engine code goes to its function.
    with open(p, 'w') as f:
        f.write('samples,10,waiting,0,frames,5,frame_ms,10.0\nmodule,a0000,d3d.ren\nmodule,b0000,nv.dll\n'
                'a0000,1040,10,2\na0000,1ff0,10,1\nb0000,50,10,5\n')
    t, h = profile_diff.load(p, lambda r: 'f', [0x1000, 0x1ff8])
    check(t['engine 0x10001000'] == 2 and t['engine 0x10001ff8'] == 1 and t['nv.dll <- f'] == 5,
          'profile_diff: engine functions by start address, other modules by name')


def test_reproj_check():
    print('== reproj_check on synthetic logs')
    nl = chr(10)
    def log(name, center, rt):
        path = os.path.join(OUT, name)
        with open(path, 'w') as f:
            f.write(nl.join([
                '[1] model_light: scene 2 obj 0333cf8c "models\PeasantM2.abc" pos 10144 538 -2752 cam_dist 130',
                '[2] render11 census: frame end, 688 draws, 37 groups',
                '[2] render11 census: viewport 0 0 800x600 z 0.000..1.000',
                '[2] render11 census: g17 first 356 draws 11 verts 1128 z 0.9416..0.9489 sites 82863 82ac4 82af5 | type 4',
                '[2] render11 census: g17 world center %s box 10120.0 530.0 -2775.0 .. 10170.0 610.0 -2730.0 '
                '(1128 vertices) round trip %s px' % (center, rt), '']))
        return path
    check(reproj_check.main([log('reproj_good.log', '10145.0 570.0 -2751.0', '0.0004')]) == 0,
          'old man inside his rebuilt box, round trip < 0.01 px -> exit 0')
    check(reproj_check.main([log('reproj_far.log', '10400.0 570.0 -2751.0', '0.0004')]) == 1,
          'rebuilt center far from model_light -> exit 1')
    check(reproj_check.main([log('reproj_rt.log', '10145.0 570.0 -2751.0', '0.5000')]) == 1,
          'round trip 0.5 px -> exit 1')


def test_sun_check():
    print('== sun_check on synthetic logs')
    nl = chr(10)
    def log(name, sun_dir, unreadable, gbox, nodes):
        path = os.path.join(OUT, name)
        with open(path, 'w') as f:
            f.write(nl.join([
                '[1] world_geo: world 03717864 models 168 polys 16450 verts 63259 tris 30359 unreadable %d '
                'box 4608 -320 -4352 .. 25024 2048 12224 walk 53.08 ms' % unreadable,
                '[2] sun: scene 1 (world start) engine dir %s color 255.000 255.000 206.000 extra 0.000 | x' % sun_dir,
                '[2] sun:   clock raw 20 11 11 0 0 0 0 (sec min hour day month year pm?)',
                '[3] caster_class: "models\PeasantM2.abc" model 19b4b424 obj 0372c788 flags 00003083 nodes %d '
                'pieces 2 verts 357 anims 62 children 3 obj84 0 obj8c 0 obj90 0' % nodes,
                '[4] render11 census: frame end, 428 draws, 29 groups',
                '[4] render11 census: g3 first 26 draws 25 verts 166 z 0.97..0.98 sites 3f99e 664ad 8259d | type 6',
                '[4] render11 census: g3 world center 9924.5 696.8 -3022.4 box %s (166 vertices) round trip 0.0 px'
                % gbox, '']))
        return path
    inside = '9632.1 488.1 -3104.0 .. 10522.2 861.5 -2839.3'
    check(sun_check.main([log('sun_good.log', '-0.000 -1.000 0.000', 0, inside, 45)]) == 0,
          'Start sun, clean walk, world group inside, old man skeleton -> exit 0')
    check(sun_check.main([log('sun_dir.log', '0.500 -0.866 0.000', 0, inside, 45)]) == 1,
          'sun tilted vs the map StaticSunLight -> exit 1')
    check(sun_check.main([log('sun_walk.log', '-0.000 -1.000 0.000', 3, inside, 45)]) == 1,
          'unreadable world reads -> exit 1')
    check(sun_check.main([log('sun_box.log', '-0.000 -1.000 0.000', 0, '9632.1 488.1 -3104.0 .. 30000.0 861.5 -2839.3',
                                  45)]) == 1, 'world group outside the walked world -> exit 1')
    check(sun_check.main([log('sun_nodes.log', '-0.000 -1.000 0.000', 0, inside, 0)]) == 1,
          'character with no nodes -> exit 1')
    # object_list (F5.3a2): listing ok, old man as char, a prop listed but never drawn.
    def objlog(name, layout, man_class, barrel_drawn):
        base = log(name, '-0.000 -1.000 0.000', 0, inside, 45)
        extra = ['[5] object_list:   id 12 obj 03ffc740 flags 00003083 pos 9900 500 -3000 "models\\PeasantM2.abc" '
                 'nodes 45 pieces 2 verts 357 anims 62 children 3 class %s' % man_class,
                 '[5] object_list:   id 13 obj 03ffb798 flags 00003001 pos 9800 480 -3100 "models\\props\\barrel.abc" '
                 'nodes 2 pieces 1 verts 174 anims 1 children 1 class prop',
                 '[5] object_list: scene 240 client manager 0170a000 walked/count per type 0..10: 3/3 2/2 0/0 0/0 0/0 '
                 '1/1 0/0 0/0 0/0 0/0 0/0 models 2 chars 1 props 1 layout %s' % layout]
        if barrel_drawn:
            extra.append('[6] caster_class: "models\\props\\barrel.abc" model 1 obj 2 flags 00003001 nodes 2 pieces 1 '
                         'verts 174 anims 1 children 1 obj84 0 obj8c 0 obj90 0')
        with open(base, 'a') as f:
            f.write(nl.join(extra) + nl)
        return base
    check(sun_check.main([objlog('obj_good.log', 'ok', 'char', False), '--objects']) == 0,
          'object list: old man char, barrel listed but not drawn -> exit 0')
    check(sun_check.main([objlog('obj_layout.log', 'MISMATCH', 'char', False), '--objects']) == 1,
          'object list layout mismatch -> exit 1')
    check(sun_check.main([objlog('obj_class.log', 'ok', 'prop', False), '--objects']) == 1,
          'old man classed as prop -> exit 1')
    check(sun_check.main([objlog('obj_drawn.log', 'ok', 'char', True), '--objects']) == 1,
          'every prop also drawn (no camera independence shown) -> exit 1')
    chest = objlog('obj_chest.log', 'ok', 'char', False)
    with open(chest, 'a') as f:
        f.write('[7] object_list:   id 14 obj 03ffb800 flags 00003001 pos 1 2 3 "models\\Props\\Chest1.ABC" nodes 4 '
                'pieces 3 verts 90 anims 3 children 1 class char' + nl)
    check(sun_check.main([chest, '--objects']) == 1, 'a props\\ model classed as char -> exit 1')


def test_hud_edges_check():
    print('== hud_edges_check on synthetic logs')
    nl = chr(10)
    head = nl.join([
        '[1] ui2d: renderer attached, screen 1067x600',
        '[2] hud: added control 0A vt cshell.dll+c1dcc draw cshell.dll+308d0 rect (47,32 60x80) -> left',
        '[2] hud: added control 0B vt cshell.dll+c1dcc draw cshell.dll+308d0 rect (662,8 134x149) -> right', ''])
    good = os.path.join(OUT, 'hud_edges_good.log')
    with open(good, 'w') as f:
        f.write(head + nl.join([
            '[3] ui2d: blit frame 5 surf 60x80 src (0,0,60,80) dst (47,32,107,112) size 60x80',
            '[3] ui2d: blit frame 5 surf 134x149 src (0,0,134,149) dst (928,8,1062,157) size 134x149', '']))
    bad = os.path.join(OUT, 'hud_edges_bad.log')
    with open(bad, 'w') as f:
        f.write(head + '[3] ui2d: blit frame 5 surf 60x80 src (0,0,60,80) dst (180,32,240,112) size 60x80' + nl)
    check(hud_edges_check.main([good]) == 0, 'side controls at the screen edges -> exit 0')
    check(hud_edges_check.main([bad]) == 1, 'a side control drawn centered -> exit 1')


def test_cshell_rect_inits():
    # F4.4: the two cshell camera-rect initializers widescreen.cpp checks before widening (code at the RVAs, with
    # the rect addresses at image base 0x10000000). Runs against the installed game's DLL; skipped without it.
    path = os.path.join(os.environ.get('MM9_GAME', r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'), 'data', 'cshell.dll')
    print('== cshell camera rect initializers')
    if not os.path.exists(path):
        print('  skipped (no game cshell.dll)')
        return
    d = open(path, 'rb').read()
    f, b = 0x100df7c0, 0x100df7b0
    full = bytes.fromhex('33c0c705') + struct.pack('<I', f + 8) + bytes.fromhex('20030000a3') + struct.pack('<I', f) + \
        bytes.fromhex('a3') + struct.pack('<I', f + 4) + bytes.fromhex('c705') + struct.pack('<I', f + 12) + bytes.fromhex('58020000c3')
    box = b''.join(bytes.fromhex('c705') + struct.pack('<I', b + 4 * i) + struct.pack('<i', v)
                  for i, v in enumerate((0, 100, 800, 400))) + bytes.fromhex('c3')
    # .text has file offset = RVA in this build (raw 0x1000 = virtual 0x1000).
    check(d[0x90b80:0x90b80 + len(full)] == full, 'cshell full-screen rect initializer at 0x10090b80 {0,0,800,600}')
    check(d[0x90bc0:0x90bc0 + len(box)] == box, 'cshell letterbox rect initializer at 0x10090bc0 {0,100,800,400}')


def test_triage():
    print('== triage on synthetic logs')
    rep, att = triage.triage(CLEAN, OUT)
    check(att == [], 'clean log -> no attention (%s)' % att)
    # A presentmon.csv older than the session (another day's capture) is not summarized as this session's.
    dpm = fresh(os.path.join(OUT, 'triage_pm'))
    pm = os.path.join(dpm, 'presentmon.csv')
    shutil.copy(os.path.join(OUT, 'presentmon_synth.csv'), pm)
    os.utime(pm, (1_000_000_000, 1_000_000_000))
    rep, _ = triage.triage(CLEAN, dpm, 2_000_000_000)
    check('presentmon.csv older than this session: skipped' in rep, 'stale presentmon capture skipped')
    rep, _ = triage.triage(CLEAN, dpm, 1_000_000_001)
    check(any(l.startswith('  presentmon: ') for l in rep), 'capture from this session summarized')
    check(any('stalls: 2 frame(s)' in l for l in rep), 'stall frames summarized')
    check(rep.index(next(l for l in rep if 'took 2400 ms' in l)) < rep.index(next(l for l in rep if 'took 300 ms' in l)),
          'worst stall first')
    check(any(l.strip().startswith('950 ms load: server world') for l in rep), 'load lines reported')
    marked = CLEAN.replace('[     5000] session end', '[      972] mark 1: frame 41; private=100 MB virtual=500 MB largest_free=900 MB\n'
                            '[     5000] session end')
    rep, att = triage.triage(marked, OUT)
    check(att == [] and 'marks: 1' in rep, 'mark listed, not an attention item')
    i = rep.index(next(l for l in rep if 'mark 1: frame 41' in l))
    check('-2 ms stall: frame 40' in rep[i + 2] and 'frame 12' in rep[i + 1], 'stalls within 3 s listed under the mark')
    hang = CLEAN.replace('[     5000] session end',
                         '[     2000] hang: frame 90: no swap for 1000 ms (hang 1)\n'
                         '[     2000] hang: frame 90 +1000 ms at cshell.dll+1234 | d3d.ren+10 lithtech.exe+20 | render11 +draws 0 +uploads 5 (10 KB) +readbacks 900 (800 ms) +writebacks 0 +presents 0\n'
                         '[     2250] hang: frame 90 +1250 ms at cshell.dll+1234 | d3d.ren+10 lithtech.exe+20 | render11 +draws 0 +uploads 5 (10 KB) +readbacks 1200 (1000 ms) +writebacks 0 +presents 0\n'
                         '[     2300] hang: frame 90 ended (swap after the hang); 2 samples logged\n[     5000] session end')
    rep, att = triage.triage(hang, OUT)
    check('hangs: 1 (no frame for >= 1 s)' in rep and any('2x at cshell.dll+1234 d3d.ren+10' in l for l in rep)
          and any('readbacks 1200' in l for l in rep), 'hang summarized: count, top location, last render11 counters')
    ui = CLEAN.replace('[     5000] session end', UI2D_LINES + '[     5000] session end')
    rep, att = triage.triage(ui, OUT)
    check(att == [] and 'ui2d: 3 distinct draws logged, 1 scene changes, 1 clicks' in rep, 'ui2d summarized, no attention')
    check(any('ui2d: 1 draws without a game-code caller' in l for l in rep), 'ui2d draws without caller counted')
    check(any('fov x 90.00 y 67.50' in l for l in rep) and any(l.startswith('  ui2d totals') for l in rep),
          'ui2d scene and totals listed')
    r = ui2d_report.report(ui)
    check(any(l.startswith('group 1: frame 3') for l in r) and any('(17,542) 30x20' in l for l in r) and
          any('click left frame 5' in l for l in r) and any('parts (308,194) 112x24 surf 1375x24 x12' in l for l in r)
          and any('game sees left at (31,83)' in l for l in r), 'ui2d_report groups draws, parts and clicks')
    check(any('1 clicks seen by the game code' in l for l in rep), 'ui2d game-seen clicks summarized')
    d3 = CLEAN.replace('[     5000] session end', '[      100] d3d7 DirectDrawCreateEx(guid primary) from d3d.ren+1234 -> 00000000\n'
                       '[     4990] d3d7 totals: 5 vtables, 900 calls, 10 frames, 50 draws, 7 surfaces, 1 threads\n'
                       '[     4990] d3d7 method IDirect3DDevice7::SetRenderState: 400 calls (internal 0)\n'
                       '[     4990] d3d7 method IDirect3DDevice7::GetInfo: 0 calls (internal 2)\n'
                       '[     4990] d3d7 method IDirectDraw7::CreateSurface: 7 calls (internal 0)\n'
                       '[     4990] d3d7 surface kind 1: 7 created, caps 00000840/00000000 pf 00000040\n'
                       '[     5000] session end')
    rep, att = triage.triage(d3, OUT)
    check(att == [] and any('d3d7 totals: 5 vtables' in l for l in rep) and
          any('methods used: IDirect3DDevice7 1, IDirectDraw7 1; surface kinds 1' in l for l in rep),
          'ddraw_api totals and methods summarized')
    d3 = d3.replace('[     4990] d3d7 totals:', '[     4990] d3d7 xtotals:')
    check(any(a.startswith('ddraw_api: no totals') for a in triage.triage(d3, OUT)[1]), 'ddraw_api missing totals flagged')
    bad = CLEAN.replace('input_init (observer) at 004306da installed', 'input_init (observer) at 004306da skipped: unexpected code')
    check('skipped hook' in triage.triage(bad, OUT)[1], 'skipped hook flagged')
    bad = CLEAN.replace('[     5000] session end (process exit)\n', '')
    check('session did not end cleanly' in triage.triage(bad, OUT)[1], 'missing end flagged')
    bad = CLEAN.replace('virtual=600 MB', 'virtual=1900 MB')
    check(any(a.startswith('address space') for a in triage.triage(bad, OUT)[1]), 'address space near limit flagged')
    bad = CLEAN.replace('(known build)', '(UNKNOWN build: hooks will skip)')
    check('unknown game build' in triage.triage(bad, OUT)[1], 'unknown build flagged')


def tree_hashes(d, skip='mm9revival'):
    out = {}
    for base, dirs, files in os.walk(d):
        if skip:
            dirs[:] = [x for x in dirs if not (base == d and x == skip)]
        for f in files:
            p = os.path.join(base, f)
            with open(p, 'rb') as fh:
                out[os.path.relpath(p, d)] = hashlib.sha1(fh.read()).hexdigest()
    return out


def deploy(game, *extra):
    return subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File',
                           os.path.join(ROOT, 'tools', 'deploy.ps1'), '-GameDir', game, *extra],
                          capture_output=True, text=True, timeout=120)


def test_deploy(bin_dir):
    ours = hashlib.sha1(open(os.path.join(bin_dir, 'dinput.dll'), 'rb').read()).hexdigest()
    for case, original in (('no original', None), ('with original', b'original dinput bytes')):
        print('== deploy round trip: ' + case)
        game = fresh(os.path.join(OUT, 'fakegame_' + case.replace(' ', '_')))
        with open(os.path.join(game, 'lithtech.exe'), 'wb') as f:
            f.write(b'fake exe')
        if original:
            with open(os.path.join(game, 'dinput.dll'), 'wb') as f:
                f.write(original)
        before = tree_hashes(game, skip=None)
        r1 = deploy(game)
        r2 = deploy(game)  # a second deploy must not back up our own DLL as the "original"
        check(r1.returncode == 0 and r2.returncode == 0, 'two deploys succeed' + ('' if r1.returncode == 0 else ': ' + r1.stderr[-300:]))
        check(tree_hashes(game).get('dinput.dll') == ours, 'deployed dinput.dll is our build')
        check(os.path.exists(os.path.join(game, 'mm9revival', 'crashdump.exe')), 'dump helper deployed')
        check(os.path.exists(os.path.join(game, 'MM9Revival.exe')), 'launcher deployed to the game root (D486)')
        check(os.path.exists(os.path.join(game, 'mm9revival', 'mm9revival.ini')), 'default INI deployed')
        check('stamp ' in r1.stdout and 'written ' in r1.stdout, 'deploy prints stamp and write time')
        with open(os.path.join(game, 'mm9revival', 'mm9revival.ini'), 'a') as f:
            f.write('; user edit\n')
        deploy(game)
        check(read(os.path.join(game, 'mm9revival', 'mm9revival.ini')).endswith('; user edit\n'), 'user INI kept on redeploy')
        r = deploy(game, '-Restore')
        check(r.returncode == 0 and tree_hashes(game) == before, 'restore returns the original files')
        check(os.path.exists(os.path.join(game, 'mm9revival', 'mm9revival.ini')), 'restore keeps settings/logs folder')
        check(not os.path.exists(os.path.join(game, 'mm9revival', 'crashdump.exe')), 'restore removes our binaries')
        check(not os.path.exists(os.path.join(game, 'MM9Revival.exe')), 'restore removes the launcher')
        deploy(game)
        r = deploy(game, '-Restore', '-Purge')
        check(r.returncode == 0 and tree_hashes(game, skip=None) == before, 'restore -Purge leaves exactly the original tree')


def test_rez():
    print('== rez')
    path = os.path.join(fresh(os.path.join(OUT, 'rez')), 'test.rez')
    files = [('ART/HUD/A.PCX', bytes([0x0A, 5, 1, 8]) + struct.pack('<4H', 0, 0, 799, 599) + bytes(116)),
             ('ART/HUD/B.TXT', b'hello'), ('DATA/X.DTX', bytes(40)), ('TOP.RUDE', b'r')]
    rez.write_rez(path, files)
    rz = rez.Rez(path)
    got = {e[0]: rz.read(e) for e in rz.entries}
    check(got == dict(files), 'rez round trip: 4 files with folders and types back intact')
    h = rez.pcx_header(got['ART/HUD/A.PCX'])
    check(h and (h['w'], h['h']) == (800, 600), 'pcx header size 800x600')
    rz.close()
    real = os.path.join(r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9', 'data', 'DATA.REZ')
    if os.path.isfile(real):
        rz = rez.Rez(real)
        check(len(rz.entries) == 57 and all(e[0].startswith('DATA/') for e in rz.entries), 'game DATA.REZ: 57 files')
        rz.close()


def test_wlight():
    print('== wlight (baked lightmaps, F5.6a)')
    check(wlight.rle_decode(struct.pack('<HB', 0x8000 | 0x1234, 3) + struct.pack('<H', 0x0042)) ==
          [0x1234] * 3 + [0x42], 'RLE: run of 3 then one literal')
    check(wlight.engine_convert((12 << 10) | (31 << 5) | 10) == (11 << 10) | (31 << 5) | 9,
          'engine pixel converter: 12 -> 11, 31 -> 31, 10 -> 9 (d3d.ren LUTs)')
    # Synthetic world: two lightmapped polygons (model 1 poly 0: 2x2, model 1 poly 2: 3x1).
    lm = {(1, 0): [0x7fff, 0x7fff, 0x0421, 0x0421], (1, 2): [0x1111, 0x2222, 0x3333]}
    rle = {(1, 0): struct.pack('<HBHB', 0xffff, 2, 0x8421, 2), (1, 2): struct.pack('<3H', 0x1111, 0x2222, 0x3333)}
    keys = sorted(lm)
    name = b'LightAnim_BASE'
    body = struct.pack('<2I', len(keys), 1) + struct.pack('<H', len(name)) + name + struct.pack('<3I', 0, 1, len(keys))
    body += b''.join(struct.pack('<2H', *k) for k in keys)
    body += b''.join(struct.pack('<I', len(rle[k])) + rle[k] for k in keys)
    dat = struct.pack('<3I', 66, 0, 12) + struct.pack('<3I', len(keys), 1, sum(len(v) for v in rle.values())) + body
    hdr, anims, end = wlight.read_light_anims(dat)
    check(end == len(dat) and anims[0]['name'] == 'LightAnim_BASE', 'world file: section parsed to the end')

    def dump(tex_override=None, skip=None):
        out = b'WLM1' + struct.pack('<If', 1, 64.0)
        for k in keys:
            if k == skip:
                continue
            w, h = (2, 2) if k == (1, 0) else (3, 1)
            tex = (tex_override or {}).get(k, lm[k])
            out += struct.pack('<4HI', k[0], k[1], 1, 3, 0x80) + struct.pack('<4f', 0, 1, 0, 0)
            out += struct.pack('<3f', 0, 0, 0) + bytes([w, h, 0, 0]) + struct.pack('<2I', 1, 1) + struct.pack('<2H', 0, 0)
            out += struct.pack('<9f', *([0.0] * 9)) + struct.pack('<%dH' % len(tex), *[wlight.engine_convert(t) | 0x8000 for t in tex])
        out += struct.pack('<4HI', 0, 5, 1, 0, 0) + struct.pack('<4f', 0, 0, 1, 0) + struct.pack('<3f', 0, 0, 0)
        out += bytes(4) + struct.pack('<2I', 0, 0)
        return out
    r = wlight.compare_runtime(dump(), dat)
    check(r['lm'] == 2 and r['match'] == 2 and r['polys'] == 3 and not r['file_only'],
          'runtime dump: 2 of 2 lightmaps match (alpha bit ignored), unlit polygon kept')
    r = wlight.compare_runtime(dump({(1, 2): [0x1111, 0x2223, 0x3333]}), dat)
    check(r['texel_diff'] == 1 and r['match'] == 1, 'runtime dump: one changed texel -> texel_diff 1')
    r = wlight.compare_runtime(dump(skip=(1, 0)), dat)
    check(r['file_only'] == 1, 'runtime dump: a file lightmap the dump lacks -> file_only 1')


def test_saves():
    print('== saves (slots on disk, G1a)')
    game = fresh(os.path.join(OUT, 'saves'))
    os.makedirs(os.path.join(game, 'SaveGames'))
    os.makedirs(os.path.join(game, 'Minisaves'))

    def hdr(name, slot, world=b'worlds\\bootcamp', size=saves.HDR_LIST_BYTES):
        b = world.ljust(saves.SLOT_OFF, b'\0') + struct.pack('<i', slot)
        with open(os.path.join(game, 'SaveGames', name + '.HDR'), 'wb') as f:
            f.write(b.ljust(size, b'\0'))
        open(os.path.join(game, 'SaveGames', name + '.MM9'), 'wb').close()
    hdr('quicksave', 0)
    hdr('autosave', 1)
    hdr('beta', 5)
    hdr('Alpha', 5)
    hdr('far', 40)
    hdr('short', 2, size=100)
    for n in ('bootcamp_0.5', 'bootcamp_1.5', 'bootcamp_0.min'):
        open(os.path.join(game, 'Minisaves', n), 'wb').close()
    sv, mini = saves.scan(game)
    check([s['name'] for s in sv] == ['Alpha', 'autosave', 'beta', 'far', 'quicksave', 'short'],
          'saves listed in case-insensitive name order')
    shown, shared, hidden, bad = saves.analyse(sv)
    check(shown == {0: 'quicksave', 1: 'autosave', 5: 'beta'}, 'menu shows the last save per slot (%s)' % shown)
    check(shared == {5: ['Alpha', 'beta']} and hidden == ['Alpha'], 'shared slot 5 hides Alpha')
    check(bad == ['short'] and mini == {5: 2}, 'short header unreadable; slot 40 accepted; 2 minisaves in slot 5')
    hdr('neg', 200 - 256)
    check(saves.analyse(saves.scan(game)[0])[3] == ['neg', 'short'], 'negative slot out of range')


def wgeom_world(tail=b'\x07\x00\x00'):
    """Synthetic version 66 world: odd-length world tree, one model with one triangle (3 points, 1 plane,
    1 surface with an effect string, 1 node, one leaf), then data the reader skips (tail)."""
    s16 = lambda t: struct.pack('<H', len(t)) + t  # noqa: E731
    m = struct.pack('<8I', *([0] * 8)) + struct.pack('<2I', 2, 10) + s16(b'Tri')
    m += struct.pack('<12I', 3, 1, 1, 0, 1, 1, 0, 0, 0, 1, 0, 0) + struct.pack('<9f', 0, 0, 0, 64, 0, 64, 0, 0, 0)
    m += struct.pack('<2I', 6, 1) + b'A.dtx\0' + bytes([3, 0])
    m += struct.pack('<H', 1) + struct.pack('<2H', 7, 2) + b'xy' + struct.pack('<I', 1) + struct.pack('<2H', 0, 0)
    m += struct.pack('<I', 0)                                                   # leaf
    m += struct.pack('<4f', 0, 1, 0, 0)                                         # plane
    m += struct.pack('<9f', *([0.0] * 9)) + struct.pack('<HII', 0, 0, 0x80) + bytes(4) + b'\x01' + s16(b'fx') + s16(b'') + bytes(2)
    m += struct.pack('<3f', 1, 2, 3) + struct.pack('<3H', 2, 1, 0) + struct.pack('<I', 0)
    m += b''.join(struct.pack('<H', k) + b'\xff\xff\xff' for k in range(3))     # polygon
    m += struct.pack('<IH2I', 0, 0, 0xffffffff, 0xffffffff)                      # node
    pts = [(0, 0, 0), (64, 0, 0), (0, 0, 64)]
    m += b''.join(struct.pack('<6f', *p, 0, 1, 0) for p in pts) + tail
    info = b'AmbientLight 80 80 80'
    head_len = 44 + 4 + len(info) + 4 + 24 + 5
    objects = head_len + 8 + len(m)
    d = struct.pack('<3I', 66, objects, objects) + bytes(32) + struct.pack('<I', len(info)) + info
    d += struct.pack('<f', 64.0) + struct.pack('<6f', 0, 0, 0, 64, 64, 64) + b'\x01\x02\x03\x04\x05'
    return d + struct.pack('<2I', 1, objects) + m


def test_wgeom():
    print('== wgeom (world geometry reader, F5.6f)')
    w = wgeom.read_world(wgeom_world())
    m = w['models'][0]
    p = m['polies'][0]
    check(w['grid'] == 64.0 and len(w['models']) == 1 and m['name'] == 'Tri' and m['textures'] == ['A.dtx'],
          'world: grid, model list found after an odd-length tree, name, texture')
    check(m['end'] <= m['next'] and p['w'] == 2 and p['h'] == 1 and p['O'] == (1, 2, 3) and
          m['surfaces'][0]['effect'] == ('fx', '') and m['planes'][0] == (0, 1, 0, 0),
          'model: leaf skipped, plane, surface with effect, polygon lightmap size and origin')
    check(wgeom.poly_positions(m, p) == [(0, 0, 0), (64, 0, 0), (0, 0, 64)], 'polygon vertices from the points')
    dump = b'WLM1' + struct.pack('<If', 1, 64.0) + struct.pack('<4HI', 0, 0, 0, 3, 0x80)
    dump += struct.pack('<4f', 0, 1, 0, 0) + struct.pack('<3f', 1, 2, 3) + bytes([2, 1, 0, 0]) + struct.pack('<2I', 0, 0)
    good = dump + struct.pack('<9f', 0, 0, 0, 64, 0, 0, 0, 0, 64)
    r = wgeom.compare_runtime(good, wgeom_world())
    check(r['equal'] == 1 and r['polys'] == 1, 'runtime dump: the polygon equals the reader')
    r = wgeom.compare_runtime(dump + struct.pack('<9f', 0, 0, 0, 64, 0, 0, 0, 0, 65), wgeom_world())
    check(r['equal'] == 0 and r['diff'] == {'verts': 1}, 'runtime dump: one moved vertex -> verts diff')


def test_wbake():
    print('== wbake (bake model kernels, F5.6f)')
    import numpy as np
    P, Q = wbake.lm_axes((0.0, 1.0, 0.0))
    check(np.allclose(P, (1, 0, 0)) and np.allclose(Q, (0, 0, -1)), 'floor lightmap axes: up (0,0,-1), P = up x N, Q = N x P')
    check(abs(wbake.falloff('linear', 250.0, 1000.0) - 0.75) < 1e-9 and wbake.falloff('linear', 1200.0, 1000.0) == 0,
          'linear falloff: 0.75 at d/R 0.25, 0 past the radius')
    tri = (np.array([[-10.0, 5, -10]]), np.array([[10.0, 5, -10]]), np.array([[0.0, 5, 10]]))
    o = np.array([[0.0, 0, 0], [50.0, 0, 0]])
    t, who = wbake.first_hit(o, np.array([[0.0, 10, 0], [0.0, 10, 0]]), np.array([1.0, 1.0]), tri)
    check(abs(t[0] - 0.5) < 1e-9 and who[0] == 0 and who[1] == -1, 'ray hits the triangle half way, the other misses')
    w = wbake.parallel_hits(o, np.array([0.0, 100, 0]), tri)
    check(list(w) == [0, -1], 'parallel rays bucketed by cell: same answer as brute force')


# DirectInput scan codes (DIK_*) of the key names parse_hotkey accepts: the game reads keys by scan code and
# ignores Ctrl/Shift/Alt, so a hotkey whose main key is bound in the game also fires the game action
# (F3.6b: Ctrl+Shift+F9 = the game's QuickLoad, crash).
def test_shader_cache():
    print('== shader_cache (prime the game cache from the test cache, T1)')
    d = fresh(os.path.join(OUT, 'shader_cache'))
    t, g = os.path.join(d, 'test.bin'), os.path.join(d, 'game.bin')
    shader_cache.write(t, [(b'ps|ps_4_0|A=;|NEW', b'DXBC1'), (b'vs|vs_4_0||NEW', b'DXBC2')])
    shader_cache.write(g, [(b'ps|ps_4_0|A=;|OLD', b'DXBCo'), (b'ps|ps_4_0|B=;|NEW', b'DXBCg'),
                           (b'vs|vs_4_0||NEW', b'DXBCstale')])
    with open(g, 'ab') as f:
        f.write(b'\x05\x00\x00')  # damaged tail: ignored
    rc = shader_cache.main(['prime', t, g])
    recs = dict(shader_cache.read(g))
    check(rc == 0 and set(recs) == {b'ps|ps_4_0|A=;|NEW', b'vs|vs_4_0||NEW', b'ps|ps_4_0|B=;|NEW'},
          'prime: test records + game-only variant of a current source; older source dropped')
    check(recs.get(b'vs|vs_4_0||NEW') == b'DXBC2', 'prime: the test record wins over the game record of a key')
    check(shader_cache.main(['prime', os.path.join(d, 'none.bin'), g]) == 1 and len(shader_cache.read(g)) == 3,
          'prime without a test cache leaves the game cache as is')


def test_shader_time():
    """T2: the compile-time tool measures the shader the renderer compiles (run after the WARP tests filled the cache)."""
    print('== shader_time (main pixel shader source and variants, T2)')
    cache = os.path.join(OUT, 'shaders_test.bin')
    src = shader_time.ps_source(shader_time.DEVICE).encode()
    vs = shader_time.variants(cache)
    check(src in {shader_cache.source(k) for k, _ in shader_cache.read(cache)},
          'kFilter2dHlsl + kPsHlsl from the sources = the main pixel shader the WARP tests compiled')
    check(any(t == 'ps_4_0' and ('SHADOW', '1') in m for t, m in vs) and len(vs) >= 5,
          'variants of the main pixel shader read from the cache (%d)' % len(vs))


def hotkey_dik(name):
    k = name.split('+')[-1] if not name.endswith('+') else ''
    if name.lower().startswith('num') or '+num' in name.lower():
        k = name[name.lower().rfind('num'):]
    k = k.strip().lower()
    num = {'num7': 71, 'num8': 72, 'num9': 73, 'num-': 74, 'num4': 75, 'num5': 76, 'num6': 77, 'num1': 79,
           'num2': 80, 'num3': 81, 'num0': 82, 'num.': 83, 'num/': 181, 'num*': 55}
    if k in num:
        return num[k]
    if k.startswith('f') and k[1:].isdigit():
        f = int(k[1:])
        return 58 + f if f <= 10 else {11: 87, 12: 88}.get(f, 0x64 + f - 13)
    rows = ['1234567890', 'qwertyuiop', 'asdfghjkl', 'zxcvbnm']
    first = [2, 16, 30, 44]
    for row, base in zip(rows, first):
        if len(k) == 1 and k in row:
            return base + row.index(k)
    return None


def test_hotkeys():
    import re
    src = ''
    for d, _, fs in os.walk(os.path.join(ROOT, 'src')):
        for f in fs:
            if f.endswith(('.cpp', '.h')):
                src += read(os.path.join(d, f))
    defaults = dict(re.findall(r'get_str\("Debug", "(\w+Key)", "([^"]+)"\)', src))
    tests = dict(re.findall(r'test_key\("(\w+Key)", "([^"]+)"\)', src))
    ini = dict(re.findall(r'^(\w+Key)=(.*)$', read(os.path.join(ROOT, 'config', 'mm9revival.ini')), re.M))
    check(ini == {k: defaults.get(k) for k in ('OverlayKey', 'ShotKey')},
          'hotkeys: the shipped ini holds the two player keys only (D593): %s' % ini)
    defaults.update(tests)
    check(len(defaults) == 22 and len(tests) == 13, 'hotkeys: 22 defaults in code, 13 of them test keys (%s)'
          % ', '.join('%s=%s' % kv for kv in sorted(defaults.items())))
    diks = {k: hotkey_dik(v) for k, v in defaults.items()}
    check(all(diks.values()) and len(set(diks.values())) == len(diks), 'hotkeys: each default has its own key')
    check(hotkey_dik('Ctrl+Shift+F9') == 67 and hotkey_dik('Num/') == 181 and hotkey_dik('Num1') == 79,
          'hotkeys: scan code table (F9 67, Num/ 181, Num1 79)')
    cfg = os.path.join(r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9', 'autoexec.cfg')
    if os.path.isfile(cfg):
        bound = {int(n): a for n, a in re.findall(r'rangebind "##keyboard" "##(\d+)" \S+ \S+ "(\w+)"', read(cfg))}
        hit = ['%s=%s (game %s)' % (k, defaults[k], bound[d]) for k, d in sorted(diks.items()) if d in bound]
        check(len(bound) > 20 and not hit, 'hotkeys: no default on a key the game binds (%d game keys)%s'
              % (len(bound), ': ' + ', '.join(hit) if hit else ''))


def test_text_tables(bin_dir):
    # F2.6: the game's own loaders on the table of the crash dump (RUDE/NPC49.RUDE, 20 rows). Needs the installed game.
    data = os.path.join(os.environ.get('MM9_GAME', r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'), 'data')
    print('== text tables (cshell.dll, object.lto loaders)')
    if not all(os.path.exists(os.path.join(data, f)) for f in ('cshell.dll', 'object.lto', 'RUDE.REZ')):
        print('  skipped (no game files)')
        return
    z = rez.Rez(os.path.join(data, 'RUDE.REZ'))
    table = z.read(next(e for e in z.entries if e[0].upper() == 'RUDE/NPC49.RUDE'))
    z.close()
    path = os.path.join(fresh(os.path.join(OUT, 'text_tables')), 'npc49.rude')
    with open(path, 'wb') as f:
        f.write(table)
    r = run([os.path.join(bin_dir, 'text_table_tests.exe'), os.path.join(data, 'cshell.dll'),
             os.path.join(data, 'object.lto'), path, str(table.count(b'\n'))])
    os.remove(path)
    print('  ' + r.stdout.strip().replace('\n', '\n  '))
    check(r.returncode == 0, 'text_table_tests exit 0')


def test_item_rule(bin_dir):
    # G3a: the Identify Item rule against the game's own function. Needs the installed game.
    dll = os.path.join(os.environ.get('MM9_GAME', r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'), 'data', 'cshell.dll')
    print('== item rule (cshell.dll identify)')
    if not os.path.exists(dll):
        print('  skipped (no game files)')
        return
    r = run([os.path.join(bin_dir, 'item_rule_tests.exe'), dll])
    print('  ' + r.stdout.strip().replace('\n', '\n  '))
    check(r.returncode == 0, 'item_rule_tests exit 0')


def test_model_verts(bin_dir):
    # F5.5ib5b: model vertex positions against the renderer's own function. Needs the installed game.
    ren = os.path.join(os.environ.get('MM9_GAME', r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'), 'd3d.ren')
    print('== model vertices (d3d.ren vertex light)')
    if not os.path.exists(ren):
        print('  skipped (no game files)')
        return
    r = run([os.path.join(bin_dir, 'model_vert_tests.exe'), ren])
    print('  ' + r.stdout.strip().replace('\n', '\n  '))
    check(r.returncode == 0, 'model_vert_tests exit 0')


def test_world_cull(bin_dir):
    # F5.5ib3a: world polygon walk and vertex fog against the renderer's own code. Needs the installed game.
    ren = os.path.join(os.environ.get('MM9_GAME', r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'), 'd3d.ren')
    print('== world polygon walk and vertex fog (d3d.ren)')
    if not os.path.exists(ren):
        print('  skipped (no game files)')
        return
    r = run([os.path.join(bin_dir, 'world_cull_tests.exe'), ren])
    print('  ' + r.stdout.strip().replace('\n', '\n  '))
    check(r.returncode == 0, 'world_cull_tests exit 0')


def make_link(path, target, args=''):
    ps = ('$l=(New-Object -ComObject WScript.Shell).CreateShortcut("%s");$l.TargetPath="%s";$l.Arguments=\'%s\';$l.Save()'
          % (path, target, args))
    subprocess.run(['powershell', '-NoProfile', '-Command', ps], check=True, timeout=60)


def test_shader_list(bin_dir, path, out):
    # F6d: the zip holds every shader; a file lacking some, or damaged, is noticed and brought back to the same bytes.
    whole = os.path.join(bin_dir, 'shaders.bin')
    good = open(whole, 'rb').read()
    recs = shader_cache.read(whole)
    small = [r for r in recs if r[0].startswith(b'vs|')]  # compile in milliseconds
    lack = os.path.join(out, 'lack.bin')
    shader_cache.write(lack, [r for r in recs if r != small[0]])
    bad_zip = os.path.join(out, 'lack.zip')
    with zipfile.ZipFile(path) as a, zipfile.ZipFile(bad_zip, 'w') as b:
        for n in a.namelist():
            b.writestr(n, open(lack, 'rb').read() if n == package.SHADERS else a.read(n))
    check(any('shaders.bin' in p for p in package.problems(bad_zip, package.version())), 'a package lacking one shader is refused')
    exe = os.path.join(bin_dir, 'MM9Revival.exe')
    shader_cache.write(lack, [r for r in recs if r != small[0]] + [(b'ps|ps_4_0||older source', small[0][1])])
    hurt = bytearray(good)
    k = good.index(small[-1][0]) + len(small[-1][0]) + 4
    hurt[k:k + 4] = b'????'  # not a compiled shader any more: this record and all after it are dropped
    after = [r for r in recs[recs.index(small[-1]):] if not r[0].startswith(b'vs|')]
    check(not after, 'the damaged record is near the end (%d long compiles after it)' % len(after))
    for name, data in (('lacking one, an older source', open(lack, 'rb').read()), ('cut in the last record', good[:-9]),
                       ('damaged tail', good + b'\x05\x00\x00'), ('damaged record', bytes(hurt))):
        p = os.path.join(out, 'case.bin')
        with open(p, 'wb') as f:
            f.write(data)
        r = run([exe, '--shaders', p])
        check(r.returncode == 0 and open(p, 'rb').read() == good, 'shader file %s: made whole again' % name)


def test_shaders_asked(bin_dir):
    """Every shader the WARP tests made the renderer ask for is in the list the launcher and the package use."""
    print('== shader list (F6d)')
    have = {k for k, _ in shader_cache.read(os.path.join(bin_dir, 'shaders.bin'))}
    asked = {k for k, _ in shader_cache.read(os.path.join(OUT, 'shaders_test.bin'))}
    lack = [k.split(b'|', 3)[:3] for k in asked - have]
    check(len(asked) >= 25 and not lack, 'the %d shaders asked for are in the list of %d %s' % (len(asked), len(have), lack or ''))


def read_slot(game, name):
    with open(os.path.join(game, 'SaveGames', name + '.HDR'), 'rb') as fh:
        return struct.unpack_from('<i', fh.read(), 0x50)[0]


def test_install(bin_dir):
    # F6c: the zip extracted into fake game folders, the launcher's first start, the uninstaller; whole trees compared.
    print('== package, install, uninstall')
    out = fresh(os.path.join(OUT, 'package'))
    path, sym, bad = package.build(bin_dir, out)
    check(not bad, 'package good (%s)' % (bad or os.path.basename(path)))
    check(len(os.listdir(sym)) == 8, 'symbols of the 4 binaries kept')
    broken = os.path.join(out, 'broken.zip')
    shutil.copy(path, broken)
    with zipfile.ZipFile(broken, 'a') as z:
        z.writestr('data/ART.REZ', b'x')
    check(any('ART.REZ' in b for b in package.problems(broken, package.version())), 'a package with another file is refused')
    ours = hashlib.sha1(open(os.path.join(bin_dir, 'dinput.dll'), 'rb').read()).hexdigest()
    test_shader_list(bin_dir, path, out)
    galaxy = os.path.join(out, 'galaxy.lnk')
    make_link(galaxy, r'C:\Program Files\GOG Galaxy\GalaxyClient.exe', '/command=runGame /gameId=1207658978 /path="C:\\x"')
    other = os.path.join(out, 'other.lnk')
    make_link(other, r'C:\Program Files\GOG Galaxy\GalaxyClient.exe', '/command=runGame /gameId=1')
    READY, INSTALLED, REPLACED, MISSING, BLOCKED = range(5)
    NOTHING, REPLACE, AGAIN, CREATE = range(4)
    for case in ('plain', 'other dll and Galaxy shortcut', 'keep data'):
        print('  -- ' + case)
        top = fresh(os.path.join(OUT, 'install_' + case.split()[0]))
        game, desk = os.path.join(top, 'Jogo \u00e7 \u0416'), os.path.join(top, 'desk')  # names outside the code page
        os.makedirs(os.path.join(game, 'SaveGames'))
        os.makedirs(desk)
        for f, d in (('lithtech.exe', b'fake'), ('SaveGames/a.hdr', b'save')):
            with open(os.path.join(game, f), 'wb') as fh:
                fh.write(d)
        full = case.startswith('other')
        if full:
            with open(os.path.join(game, 'dinput.dll'), 'wb') as fh:
                fh.write(b'another mod')
            shutil.copy(galaxy, os.path.join(desk, 'Might and Magic 9.lnk'))
        shutil.copy(other, desk)
        before, desk_before = tree_hashes(game, skip=None), tree_hashes(desk, skip=None)

        def extract():
            with zipfile.ZipFile(path) as z:
                z.extractall(game)

        def start(answer):
            r = run([os.path.join(game, 'MM9Revival.exe'), '--game', game, '--install', desk, answer], cwd=game)
            return divmod(r.returncode, 10)

        extract()
        check({k: v for k, v in tree_hashes(game, skip=None).items() if k in before} == before, 'the zip overwrites no game file')
        got = start('yes')
        check(got == ((REPLACED, REPLACE) if full else (INSTALLED, CREATE)), 'first start: %s' % (got,))
        now = tree_hashes(game)
        check(now.get('dinput.dll') == ours and ('dinput_original.dll' in now) == full, 'hook DLL in place, unknown one kept')
        ini = os.path.join(game, 'mm9revival', 'mm9revival.ini')
        check(os.path.exists(ini), 'settings file made')
        want = {'MM9 Revival.lnk', 'other.lnk'}
        check(set(os.listdir(desk)) == want, 'desktop: ours, Galaxy one gone, others kept: %s' % sorted(os.listdir(desk)))
        check(start('yes') == (READY, NOTHING), 'second start does and asks nothing')
        with open(ini, 'a') as fh:
            fh.write('; mine\n')
        with open(os.path.join(game, 'dinput.dll'), 'ab') as fh:
            fh.write(b'old build')  # an older version of ours
        extract()
        check(start('no') == (INSTALLED, NOTHING) and read(ini).endswith('; mine\n') and tree_hashes(game)['dinput.dll'] == ours,
              'update: our DLL replaced, settings kept')
        if full:
            shutil.copy(galaxy, os.path.join(desk, 'Might and Magic 9.lnk'))
            check(start('yes') == (READY, AGAIN) and set(os.listdir(desk)) == want, 'Galaxy made it again: asked and replaced')
            shutil.copy(galaxy, os.path.join(desk, 'Might and Magic 9.lnk'))
            check(start('never') == (READY, AGAIN) and start('yes') == (READY, NOTHING), "don't ask again is kept")
            os.remove(os.path.join(desk, 'Might and Magic 9.lnk'))
        for f in ('maps/a.bin', 'shots/a.bmp', 'crash_reports/a.zip', 'mm9revival.log'):
            p = os.path.join(game, 'mm9revival', f)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            open(p, 'wb').close()
        # Saves over the ten stock slots (a stock Load Game crashes on them) go away with the mod and come back with it.
        def put(rel, data):
            p = os.path.join(game, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'wb') as fh:
                fh.write(data)

        def save(name, slot):
            put('SaveGames/%s.HDR' % name, b'w' * 0x50 + struct.pack('<i', slot) + name.encode())
            put('SaveGames/%s.MM9' % name, b'body ' + name.encode())

        for n, s in (('quicksave', 0), ('Nine', 9), ('Ten', 10), ('Ten b', 10), ('Last', 127)):
            save(n, s)
        for m in ('A_time.1', 'A_time.9', 'A_time.10', 'B.10', 'A_time.127', 'A_time.min', 'A_time.12'):
            put('Minisaves/' + m, m.encode())
        saved = {k.replace('\\', '/'): v for k, v in tree_hashes(game, skip=None).items() if k.startswith(('SaveGames', 'Minisaves'))}

        def saves_now():
            return {k.replace('\\', '/'): v for k, v in tree_hashes(game, skip=None).items() if k.startswith(('SaveGames', 'Minisaves'))}

        away = {'SaveGames/%s%s' % (n, e) for n in ('Ten', 'Ten b', 'Last') for e in ('.HDR', '.MM9')}
        away |= {'Minisaves/A_time.10', 'Minisaves/B.10', 'Minisaves/A_time.127'}
        stashed = {(k.replace('SaveGames/', 'SaveGames/MM9Revival/') if k[0] == 'S' else 'SaveGames/MM9Revival/' + k)
                   if k in away else k: v for k, v in saved.items()}
        un = os.path.join(out, 'Uninstall.exe')  # a copy outside the folder, as the real one restarts itself
        shutil.copy(os.path.join(game, 'mm9revival', 'Uninstall.exe'), un)
        keep = case == 'keep data'
        with open(os.path.join(game, 'SaveGames', 'Last.HDR'), 'rb'):  # held open: cannot be moved
            r = run([un, '--game', game, '--quiet', 'keep'], cwd=out)
        check(r.returncode == 1 and tree_hashes(game).get('dinput.dll') == ours and
              os.path.exists(os.path.join(game, 'SaveGames', 'Last.HDR')), 'a save in use: uninstall stops, the mod stays')
        check(saves_now() == saved, 'and every save is back in its place')
        os.makedirs(os.path.join(game, 'SaveGames', 'MM9Revival', 'Minisaves'))  # stopped halfway (power cut)
        for f, to in (('SaveGames/Last.MM9', ''), ('Minisaves/A_time.127', 'Minisaves')):
            shutil.move(os.path.join(game, f), os.path.join(game, 'SaveGames', 'MM9Revival', to))
        check(start('no')[0] == READY and saves_now() == saved, 'the launcher undoes a half move')
        r = run([un, '--game', game, '--quiet', 'keep'], cwd=out)
        check(r.returncode == 0 and saves_now() == stashed, 'uninstall: saves over slot 9 and their minisaves set apart')
        save('Ten', 3)  # made in the stock game, same name
        extract()
        start('no')
        want_saves = dict(saved, **{'SaveGames/Ten (2)' + e: saved['SaveGames/Ten' + e] for e in ('.HDR', '.MM9')})
        for e in ('.HDR', '.MM9'):
            want_saves['SaveGames/Ten' + e] = saves_now()['SaveGames/Ten' + e]
        check(saves_now() == want_saves and read_slot(game, 'Ten') == 3 and read_slot(game, 'Ten (2)') == 10,
              'install again: saves back, a taken name gets (2)')
        for k in saves_now():
            if k != 'SaveGames/a.hdr':
                os.remove(os.path.join(game, k))
        os.rmdir(os.path.join(game, 'Minisaves'))
        r = run([un, '--game', game, '--quiet', 'keep' if keep else 'all'], cwd=out)
        after = tree_hashes(game, skip=None)
        left = {k.replace('\\', '/') for k in after if k not in before}
        check(r.returncode == 0 and {k: after.get(k) for k in before} == before, 'uninstall: every game file as before')
        check(left == ({'mm9revival/mm9revival.ini', 'mm9revival/maps/a.bin', 'mm9revival/shots/a.bmp'} if keep else set()),
              'uninstall leaves %s' % (sorted(left) or 'nothing'))
        check(tree_hashes(desk, skip=None) == desk_before, 'desktop as before')
    # Refusals: nothing of ours in place and no package copy; a DLL that cannot be replaced (held open, as by the game).
    os.makedirs(os.path.join(game, 'mm9revival'), exist_ok=True)
    exe = os.path.join(bin_dir, 'MM9Revival.exe')
    check(run([exe, '--game', game, '--install', desk, 'no']).returncode // 10 == MISSING, 'missing package DLL reported')
    shutil.copy(os.path.join(bin_dir, 'dinput.dll'), os.path.join(game, 'mm9revival'))
    held = os.path.join(game, 'dinput.dll')
    with open(held, 'wb') as fh:
        fh.write(b'another mod')
        fh.flush()
        got = run([exe, '--game', game, '--install', desk, 'no']).returncode // 10
    check(got == BLOCKED and sorted(f for f in os.listdir(game) if 'dinput' in f) == ['dinput.dll'] and
          read(held) == 'another mod', 'DLL in use: reported, nothing changed')


def test_site():
    # F7.1a: the page's own files exist and are all used, anchors resolve, one version everywhere, no game file in site/.
    print('== site (GitHub Pages)')
    site = os.path.join(ROOT, 'site')
    text = {n: open(os.path.join(site, n), encoding='utf-8').read() for n in ('index.html', 'style.css', 'site.js')}
    page = text['index.html']
    refs = set(re.findall(r'(?:src|href|data-full)="([^"]+)"', page)) | set(re.findall(r'url\("([^"]+)"\)', text['style.css']))
    local = {r for r in refs if not r.startswith(('http', '#'))}
    files = {os.path.relpath(os.path.join(d, f), site).replace(os.sep, '/') for d, _, n in os.walk(site) for f in n}
    check(local <= files, 'site: every file it uses exists %s' % sorted(local - files))
    check(files - {'index.html'} <= local, 'site: no unused file %s' % sorted(files - {'index.html'} - local))
    ids = re.findall(r'\bid="([^"]+)"', page)
    check(len(ids) == len(set(ids)) and {r[1:] for r in refs if r[0] == '#'} <= set(ids), 'site: anchors resolve')
    check(all(f.endswith(('.html', '.css', '.js', '.webp', '.png')) for f in files), 'site: only page files, no game file')
    from PIL import Image
    imgs = re.findall(r'<img [^>]*?src="([^"]+)"([^>]*)>', page)
    bad = []
    for src, rest in imgs:
        m = re.search(r'width="(\d+)" height="(\d+)"', rest)
        if not m or not re.search(r'alt="[^"]+"', rest) or Image.open(os.path.join(site, src)).size != tuple(map(int, m.groups())):
            bad.append(src)
    check(imgs and not bad, 'site: %d pictures with a description and their real size %s' % (len(imgs), bad))
    vers = set(re.findall(r'\b(\d+\.\d+\.\d+)\b', page))
    notes = {n[:-3] for n in os.listdir(os.path.join(ROOT, 'docs', 'releases')) if re.match(r'\d', n)}
    check(len(vers) == 1 and vers <= notes, 'site: one version, with release notes %s' % sorted(vers))
    code = re.search(r'MM9R_VERSION "([^"]+)"', open(os.path.join(ROOT, 'src', 'game', 'version.h'), encoding='utf-8').read())[1]
    check(code.endswith('-dev') or {code} == vers, 'site: version of the code (%s)' % code)


def test_launcher(bin_dir):
    # F6b: rows write the ini keys (comments kept), Custom, the game's reading; page drawn from the game's art = mock v8.
    print('== launcher (MM9Revival.exe)')
    out = fresh(os.path.join(OUT, 'launcher'))
    r = run([os.path.join(bin_dir, 'launcher_tests.exe'), os.path.join(ROOT, 'config', 'mm9revival.ini'), out])
    print('  ' + r.stdout.strip().replace('\n', '\n  '))
    check(r.returncode == 0, 'launcher_tests exit 0')
    game = os.environ.get('MM9_GAME', r'C:\Program Files\GOG Galaxy\Games\Might and Magic 9')
    if not os.path.exists(os.path.join(game, 'data', 'ART.REZ')):
        print('  page: skipped (no game files)')
        return
    r = run([os.path.join(bin_dir, 'MM9Revival.exe'), '--game', game, '--shot', out])
    check(r.returncode == 0, 'launcher --shot exit 0')
    from PIL import Image
    import numpy as np
    mock = os.path.join(ROOT, 're', 'captures', 'f6a_launcher')
    for n in ('graphics', 'effects', 'gameplay', 'firststart'):
        path = os.path.join(out, n + '.bmp')
        if not os.path.exists(path):
            check(False, 'launcher shot %s written' % n)
            continue
        a = np.asarray(Image.open(path).convert('RGB')).astype(int)
        check(a.shape == (600, 800, 3) and a.std() > 10, 'launcher shot %s 800x600, not blank' % n)
        ref = os.path.join(mock, 'v8_%s.png' % n)
        if not os.path.exists(ref):  # mockups hold game art: not in git
            print('  %s: mock v8 missing, compare skipped' % n)
            continue
        d = np.abs(a - np.asarray(Image.open(ref).convert('RGB')).astype(int)).max(2)
        # The selected row's arrows changed after mock v8 (value stays in place, user 2026-12-21): left out.
        sel = {'graphics': 2, 'effects': 0}.get(n)
        if sel is not None:
            d[216 + 24 * sel - 6:216 + 24 * sel + 20, :] = 0
        # Quit moved from beside Play to the foot, left (D491): both places left out.
        d[165:195, 440:580] = 0
        d[536:562, 84:140] = 0
        far = int((d > 16).sum())
        print('  %s vs mock v8: mean %.3f, %d px over 16' % (n, d.mean(), far))
        check(d.mean() < 0.5 and far < 500, 'launcher %s = mock v8 (mean %.3f, %d px over 16)' % (n, d.mean(), far))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--config', default='Release')
    ap.add_argument('--group', choices=['host', 'hid', 'rest', 'install'], help='internal: one group, started by the full run')
    a = ap.parse_args()
    bin_dir = os.path.join(ROOT, 'build', 'bin', a.config)
    os.makedirs(OUT, exist_ok=True)
    if a.group == 'host':
        test_host(bin_dir)
    elif a.group == 'hid':
        test_hid_guard(bin_dir)
    elif a.group == 'install':
        test_install(bin_dir)
    elif a.group == 'rest':
        test_presentmon()
        test_abdiff()
        test_still_diff()
        test_drops()
        test_profile_diff()
        test_hud_edges_check()
        test_reproj_check()
        test_sun_check()
        test_cshell_rect_inits()
        test_text_tables(bin_dir)
        test_item_rule(bin_dir)
        test_model_verts(bin_dir)
        test_world_cull(bin_dir)
        test_launcher(bin_dir)
        test_site()
        test_triage()
        test_rez()
        test_wlight()
        test_saves()
        test_wgeom()
        test_wbake()
        test_hotkeys()
        test_shader_cache()
        test_deploy(bin_dir)
    else:
        test_core(bin_dir)  # alone first: its frame-pacing check measures real time and fails under load
        groups = []  # separate processes beside the WARP tests: they share no output folder
        for g in ('host', 'hid', 'rest', 'install'):
            out = open(os.path.join(OUT, 'group_%s_stdout.txt' % g), 'w', encoding='utf-8')
            groups.append((g, out, subprocess.Popen([sys.executable, os.path.abspath(__file__), '--config', a.config, '--group', g],
                                                    stdout=out, stderr=subprocess.STDOUT,
                                                    env=dict(os.environ, PYTHONIOENCODING='utf-8'))))
        warm_shaders()
        warp = start_ddraw11(bin_dir)
        test_ddraw11(warp)
        test_shader_time()
        for g, out, p in groups:
            p.wait(timeout=600)
            out.close()
            lines = read(out.name).splitlines()
            print('\n'.join(l for l in lines if not l.startswith('result: ')))
            last = [l for l in lines if l.startswith('result: ')]
            if p.returncode != 0 or last != ['result: ok']:
                failed.append('group %s: %s' % (g, last[0][8:] if last else 'no result line, exit %d' % p.returncode))
        test_shaders_asked(bin_dir)
    print('result: %s' % ('FAILED (%d): %s' % (len(failed), '; '.join(failed)) if failed else 'ok'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
