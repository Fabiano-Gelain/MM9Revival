"""Top-level windows of a process (default lithtech.exe): handle, class, title, rect, visible, iconic,
topmost, foreground. Outside meter for window-state questions (minimize, z-order).

Usage: py -3 tools/winstate.py [exe-name]
"""
import ctypes
import ctypes.wintypes as wt
import sys

user32 = ctypes.WinDLL('user32', use_last_error=True)
kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
WS_EX_TOPMOST = 0x8
GWL_STYLE, GWL_EXSTYLE = -16, -20


def pids_of(name):
    import subprocess
    out = subprocess.run(['tasklist', '/FO', 'CSV', '/NH', '/FI', 'IMAGENAME eq %s' % name],
                         capture_output=True, text=True).stdout
    return {int(l.split('","')[1]) for l in out.splitlines() if l.startswith('"')}


def windows(pids):
    found = []
    fg = user32.GetForegroundWindow()

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(h, _):
        pid = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(pid))
        if pid.value in pids:
            cls = ctypes.create_unicode_buffer(128)
            title = ctypes.create_unicode_buffer(128)
            user32.GetClassNameW(h, cls, 128)
            user32.GetWindowTextW(h, title, 128)
            r = wt.RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            ex = user32.GetWindowLongW(h, GWL_EXSTYLE) & 0xffffffff
            st = user32.GetWindowLongW(h, GWL_STYLE) & 0xffffffff
            found.append('%08x class=%s title=%r rect=(%d,%d,%d,%d) visible=%d iconic=%d topmost=%d fg=%d style=%08x ex=%08x' % (
                h or 0, cls.value, title.value, r.left, r.top, r.right, r.bottom, user32.IsWindowVisible(h),
                user32.IsIconic(h), 1 if ex & WS_EX_TOPMOST else 0, 1 if h == fg else 0, st, ex))
        return True

    user32.EnumWindows(cb, 0)
    return found


def main():
    name = sys.argv[1] if len(sys.argv) > 1 else 'lithtech.exe'
    pids = pids_of(name)
    if not pids:
        print('%s: not running' % name)
        return 1
    for line in windows(pids):
        print(line)
    return 0


if __name__ == '__main__':
    sys.exit(main())
