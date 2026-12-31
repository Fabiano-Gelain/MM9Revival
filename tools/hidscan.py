"""HID device scanner: finds devices that overflow legacy DirectInput (dinput.dll) HID parsing.

Usage: py -3 tools/hidscan.py [--all]

For every present HID interface prints VID/PID, product string, top-level usage, and the input value caps:
NumberInputValueCaps (what dinput.dll CHid_AllocObjectMemory sizes its 0x74-byte axis pool by) versus the
number of input value usages (what CHid_InitAxisClass consumes, one record per usage of each range).
usages > caps marks a device that overruns the pool (docs/research/crashes_guards.md). --all also prints
devices without an overrun.
"""
import sys
import ctypes
from ctypes import wintypes as W

hid = ctypes.WinDLL("hid.dll")
setupapi = ctypes.WinDLL("setupapi.dll")
k32 = ctypes.WinDLL("kernel32.dll", use_last_error=True)


class GUID(ctypes.Structure):
    _fields_ = [("a", W.DWORD), ("b", W.WORD), ("c", W.WORD), ("d", ctypes.c_ubyte * 8)]


class SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
    _fields_ = [("cbSize", W.DWORD), ("guid", GUID), ("flags", W.DWORD), ("res", ctypes.c_size_t)]


class HIDD_ATTRIBUTES(ctypes.Structure):
    _fields_ = [("Size", W.ULONG), ("VendorID", W.USHORT), ("ProductID", W.USHORT), ("Version", W.USHORT)]


class HIDP_CAPS(ctypes.Structure):
    _fields_ = [("Usage", W.USHORT), ("UsagePage", W.USHORT), ("InputLen", W.USHORT), ("OutputLen", W.USHORT),
                ("FeatureLen", W.USHORT), ("Reserved", W.USHORT * 17), ("NumberLinkCollectionNodes", W.USHORT),
                ("NumberInputButtonCaps", W.USHORT), ("NumberInputValueCaps", W.USHORT),
                ("NumberInputDataIndices", W.USHORT), ("NumberOutputButtonCaps", W.USHORT),
                ("NumberOutputValueCaps", W.USHORT), ("NumberOutputDataIndices", W.USHORT),
                ("NumberFeatureButtonCaps", W.USHORT), ("NumberFeatureValueCaps", W.USHORT),
                ("NumberFeatureDataIndices", W.USHORT)]


class HIDP_VALUE_CAPS(ctypes.Structure):
    # 72 bytes (0x48), matches the stride dinput.dll uses.
    _fields_ = [("UsagePage", W.USHORT), ("ReportID", ctypes.c_ubyte), ("IsAlias", ctypes.c_ubyte),
                ("BitField", W.USHORT), ("LinkCollection", W.USHORT), ("LinkUsage", W.USHORT),
                ("LinkUsagePage", W.USHORT), ("IsRange", ctypes.c_ubyte), ("IsStringRange", ctypes.c_ubyte),
                ("IsDesignatorRange", ctypes.c_ubyte), ("IsAbsolute", ctypes.c_ubyte), ("HasNull", ctypes.c_ubyte),
                ("Reserved", ctypes.c_ubyte), ("BitSize", W.USHORT), ("ReportCount", W.USHORT),
                ("Reserved2", W.USHORT * 5), ("UnitsExp", W.ULONG), ("Units", W.ULONG),
                ("LogicalMin", W.LONG), ("LogicalMax", W.LONG), ("PhysicalMin", W.LONG), ("PhysicalMax", W.LONG),
                ("UsageMin", W.USHORT), ("UsageMax", W.USHORT), ("StringMin", W.USHORT), ("StringMax", W.USHORT),
                ("DesignatorMin", W.USHORT), ("DesignatorMax", W.USHORT), ("DataIndexMin", W.USHORT),
                ("DataIndexMax", W.USHORT)]


assert ctypes.sizeof(HIDP_VALUE_CAPS) == 0x48

setupapi.SetupDiGetClassDevsW.restype = ctypes.c_void_p
setupapi.SetupDiGetClassDevsW.argtypes = [ctypes.POINTER(GUID), W.LPCWSTR, W.HWND, W.DWORD]
setupapi.SetupDiEnumDeviceInterfaces.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(GUID), W.DWORD,
                                                 ctypes.POINTER(SP_DEVICE_INTERFACE_DATA)]
setupapi.SetupDiGetDeviceInterfaceDetailW.argtypes = [ctypes.c_void_p, ctypes.POINTER(SP_DEVICE_INTERFACE_DATA),
                                                      ctypes.c_void_p, W.DWORD, ctypes.POINTER(W.DWORD),
                                                      ctypes.c_void_p]
k32.CreateFileW.restype = W.HANDLE
k32.CreateFileW.argtypes = [W.LPCWSTR, W.DWORD, W.DWORD, ctypes.c_void_p, W.DWORD, W.DWORD, W.HANDLE]
hid.HidD_GetPreparsedData.argtypes = [W.HANDLE, ctypes.POINTER(ctypes.c_void_p)]
hid.HidD_FreePreparsedData.argtypes = [ctypes.c_void_p]
hid.HidP_GetCaps.argtypes = [ctypes.c_void_p, ctypes.POINTER(HIDP_CAPS)]
hid.HidP_GetValueCaps.argtypes = [ctypes.c_int, ctypes.POINTER(HIDP_VALUE_CAPS), ctypes.POINTER(W.USHORT),
                                  ctypes.c_void_p]
hid.HidD_GetProductString.argtypes = [W.HANDLE, ctypes.c_void_p, W.ULONG]
hid.HidD_GetAttributes.argtypes = [W.HANDLE, ctypes.POINTER(HIDD_ATTRIBUTES)]


def paths():
    g = GUID()
    hid.HidD_GetHidGuid(ctypes.byref(g))
    h = setupapi.SetupDiGetClassDevsW(ctypes.byref(g), None, None, 0x12)  # PRESENT | DEVICEINTERFACE
    i = 0
    while True:
        d = SP_DEVICE_INTERFACE_DATA()
        d.cbSize = ctypes.sizeof(d)
        if not setupapi.SetupDiEnumDeviceInterfaces(h, None, ctypes.byref(g), i, ctypes.byref(d)):
            break
        need = W.DWORD()
        setupapi.SetupDiGetDeviceInterfaceDetailW(h, ctypes.byref(d), None, 0, ctypes.byref(need), None)
        buf = ctypes.create_string_buffer(need.value)
        ctypes.cast(buf, ctypes.POINTER(W.DWORD))[0] = 6 if ctypes.sizeof(ctypes.c_void_p) == 4 else 8
        if setupapi.SetupDiGetDeviceInterfaceDetailW(h, ctypes.byref(d), buf, need, None, None):
            yield ctypes.wstring_at(ctypes.addressof(buf) + 4)
        i += 1


def scan(show_all):
    for p in paths():
        # Access 0 is enough for attributes and preparsed data (works for keyboards/mice too).
        h = k32.CreateFileW(p, 0, 3, None, 3, 0, None)
        if h in (None, W.HANDLE(-1).value):
            print(f"open failed {ctypes.get_last_error()}: {p}")
            continue
        a = HIDD_ATTRIBUTES()
        a.Size = ctypes.sizeof(a)
        hid.HidD_GetAttributes(h, ctypes.byref(a))
        name = ctypes.create_unicode_buffer(128)
        hid.HidD_GetProductString(h, name, ctypes.sizeof(name))
        pp = ctypes.c_void_p()
        if not hid.HidD_GetPreparsedData(h, ctypes.byref(pp)):
            k32.CloseHandle(h)
            continue
        caps = HIDP_CAPS()
        hid.HidP_GetCaps(pp, ctypes.byref(caps))
        n = W.USHORT(caps.NumberInputValueCaps)
        vc = (HIDP_VALUE_CAPS * max(1, n.value))()
        usages = 0
        lines = []
        if n.value:
            hid.HidP_GetValueCaps(0, vc, ctypes.byref(n), pp)
            for c in vc[:n.value]:
                cnt = (c.UsageMax - c.UsageMin + 1) if c.IsRange else 1
                usages += cnt
                lines.append(f"    page {c.UsagePage:04x} usage {c.UsageMin:04x}-{c.UsageMax:04x} range={c.IsRange} "
                             f"count={c.ReportCount} bits={c.BitSize} -> {cnt} usage(s)")
        over = usages > caps.NumberInputValueCaps
        if over or show_all:
            tag = "OVERRUN" if over else "ok"
            print(f"{tag} {a.VendorID:04x}:{a.ProductID:04x} '{name.value}' top {caps.UsagePage:04x}/{caps.Usage:04x} "
                  f"InputValueCaps={caps.NumberInputValueCaps} input value usages={usages}")
            print(f"    {p}")
            for line in lines:
                print(line)
        hid.HidD_FreePreparsedData(pp)
        k32.CloseHandle(h)


if __name__ == "__main__":
    scan("--all" in sys.argv)
