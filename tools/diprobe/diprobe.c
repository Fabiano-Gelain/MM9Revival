/* diprobe: 32-bit DirectInput probe. Reproduces the lithtech.exe input calls outside the game.
 *
 *   diprobe enum7            DirectInputCreateA(0x700) + EnumDevices(0, ATTACHEDONLY), like lithtech.exe 0x4306da
 *   diprobe enum8            DirectInput8Create + EnumDevices(DI8DEVCLASS_ALL, ATTACHEDONLY)
 *   diprobe create7 <i>      CreateDevice on the i-th DI7 device; an access violation is caught and reported
 *   diprobe create8 <i>      same with DirectInput 8
 *   diprobe all7 | all8      run create7/create8 for every device, each in a child process (heap damage stays there)
 *   ... guard               (last argument) hook hid.dll!HidP_GetCaps first: overrunning collections are rejected
 *
 * Exit code of create*: 0 created, 1 CreateDevice failed, 2 access violation, 3 bad index.
 * Loads the system DLLs by name, so a dinput.dll placed next to diprobe.exe is what gets tested.
 */
#define DIRECTINPUT_VERSION 0x0700
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <dinput.h>

typedef HRESULT(WINAPI *PFN_DICreateA)(HINSTANCE, DWORD, LPDIRECTINPUTA *, LPUNKNOWN);
typedef HRESULT(WINAPI *PFN_DI8Create)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);

/* IID_IDirectInput8A, defined here so the probe builds with DIRECTINPUT_VERSION 0x0700 headers. */
static const GUID kIID_IDirectInput8A = {0xBF798030, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};

#define MAX_DEV 64
static GUID g_guid[MAX_DEV];
static int g_count;
static int g_print;
static int g_guard; /* "guard" argument: install the HidP_GetCaps guard first */

/* DI7 and DI8 device instances share the leading layout we read (dwSize, guids, type, names). */
static BOOL CALLBACK enum_cb(LPCDIDEVICEINSTANCEA d, LPVOID ref)
{
    (void)ref;
    if (g_count < MAX_DEV) {
        g_guid[g_count] = d->guidInstance;
        if (g_print)
            printf("%2d type=%08lx inst='%s' prod='%s' product=%08lx-%04x\n", g_count, d->dwDevType,
                   d->tszInstanceName, d->tszProductName, d->guidProduct.Data1, d->guidProduct.Data2);
        g_count++;
    }
    return DIENUM_CONTINUE;
}

/* Vtable layouts: IDirectInputA and IDirectInput8A share QI/AddRef/Release/CreateDevice/EnumDevices slots,
 * but EnumDevices differs in the meaning of dwDevType (DI8 uses device classes). */
typedef struct {
    void *qi, *addref;
    ULONG(STDMETHODCALLTYPE *release)(void *);
    HRESULT(STDMETHODCALLTYPE *create)(void *, REFGUID, void **, LPUNKNOWN);
    HRESULT(STDMETHODCALLTYPE *enumdev)(void *, DWORD, LPDIENUMDEVICESCALLBACKA, LPVOID, DWORD);
} DIVtbl;

static void *open_di(int ver)
{
    void *di = NULL;
    HRESULT hr;
    if (ver == 7) {
        HMODULE m = LoadLibraryA("dinput.dll");
        PFN_DICreateA f = m ? (PFN_DICreateA)GetProcAddress(m, "DirectInputCreateA") : NULL;
        if (!f) { printf("dinput.dll/DirectInputCreateA not found\n"); exit(10); }
        hr = f(GetModuleHandleA(NULL), 0x700, (LPDIRECTINPUTA *)&di, NULL);
    } else {
        HMODULE m = LoadLibraryA("dinput8.dll");
        PFN_DI8Create f = m ? (PFN_DI8Create)GetProcAddress(m, "DirectInput8Create") : NULL;
        if (!f) { printf("dinput8.dll/DirectInput8Create not found\n"); exit(10); }
        hr = f(GetModuleHandleA(NULL), 0x800, &kIID_IDirectInput8A, &di, NULL);
    }
    if (FAILED(hr) || !di) { printf("create DirectInput %d failed hr=%08lx\n", ver, hr); exit(10); }
    return di;
}

static void enum_all(void *di, int ver)
{
    DIVtbl *v = *(DIVtbl **)di;
    /* 0 is "all devices" for DI7 (DIDEVTYPE filter) and DI8DEVCLASS_ALL for DI8. */
    HRESULT hr = v->enumdev(di, 0, enum_cb, NULL, DIEDFL_ATTACHEDONLY);
    if (g_print) printf("EnumDevices(DI%d) hr=%08lx count=%d\n", ver, hr, g_count);
}

static int create_one(int ver, int idx)
{
    void *di = open_di(ver), *dev = NULL;
    DIVtbl *v = *(DIVtbl **)di;
    HRESULT hr = E_FAIL;
    enum_all(di, ver);
    if (idx < 0 || idx >= g_count) return 3;
    __try {
        hr = v->create(di, &g_guid[idx], &dev, NULL);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        printf("device %d: ACCESS VIOLATION in CreateDevice\n", idx);
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 2); /* the heap is damaged: do not unwind normally */
    }
    printf("device %d: CreateDevice hr=%08lx\n", idx, hr);
    if (dev) {
        /* IDirectInputDevice slot 5 = GetProperty; DIPROP_GUIDANDPATH gives the HID path (collection). */
        typedef HRESULT(STDMETHODCALLTYPE * PFN_GetProp)(void *, REFGUID, LPDIPROPHEADER);
        DIPROPGUIDANDPATH p;
        memset(&p, 0, sizeof(p));
        p.diph.dwSize = sizeof(p);
        p.diph.dwHeaderSize = sizeof(DIPROPHEADER);
        p.diph.dwHow = DIPH_DEVICE;
        if (SUCCEEDED(((PFN_GetProp)(*(void ***)dev)[5])(dev, DIPROP_GUIDANDPATH, &p.diph)))
            printf("device %d: path %ls\n", idx, p.wszPath);
        (*(DIVtbl **)dev)->release(dev);
    }
    return SUCCEEDED(hr) ? 0 : 1;
}

static int run_all(int ver, const char *self)
{
    int i, n;
    void *di = open_di(ver);
    g_print = 1;
    enum_all(di, ver);
    n = g_count;
    for (i = 0; i < n; i++) {
        char cmd[MAX_PATH + 32];
        STARTUPINFOA si = {sizeof(si)};
        PROCESS_INFORMATION pi;
        DWORD code = 99;
        snprintf(cmd, sizeof(cmd), "\"%s\" create%d %d%s", self, ver, i, g_guard ? " guard" : "");
        fflush(stdout);
        if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 20000);
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
        printf("   -> device %d exit=%lu (%s)\n", i, code,
               code == 0 ? "created" : code == 1 ? "create failed" : code == 2 ? "ACCESS VIOLATION" : "other");
    }
    return 0;
}

/* ---- guard experiment: hid.dll!HidP_GetCaps fails for collections that overrun dinput's axis pool ----
 * dinput.dll CHid_AllocObjectMemory sizes its axis pool by HIDP_CAPS.NumberInputValueCaps, CHid_InitAxisClass
 * writes one record per usage of each range (docs/research/crashes_guards.md). Reporting such a collection as
 * invalid makes CHid_Init fail, so DirectInput skips it instead of corrupting the heap. */
typedef LONG(WINAPI *PFN_GetCaps)(void *pp, USHORT *caps);
typedef LONG(WINAPI *PFN_GetValueCaps)(int type, BYTE *vc, USHORT *len, void *pp);
static PFN_GetCaps g_caps_orig;          /* trampoline: moved prologue + jmp back into HidP_GetCaps */
static PFN_GetValueCaps g_valuecaps;
static int g_guard_hits;

static LONG WINAPI guarded_getcaps(void *pp, USHORT *caps)
{
    LONG st = g_caps_orig(pp, caps);
    /* HIDP_CAPS words: [24] NumberInputValueCaps. HIDP_VALUE_CAPS is 0x48 bytes: IsRange at +0x0c,
     * UsageMin/UsageMax at +0x38/+0x3a. */
    if (st >= 0 && caps[24]) {
        USHORT n = caps[24], i;
        BYTE *vc = (BYTE *)calloc(n, 0x48);
        unsigned usages = 0;
        if (vc && g_valuecaps(0 /* HidP_Input */, vc, &n, pp) >= 0) {
            for (i = 0; i < n; i++) {
                BYTE *c = vc + i * 0x48;
                usages += c[0x0c] ? (unsigned)(*(USHORT *)(c + 0x3a) - *(USHORT *)(c + 0x38) + 1) : 1u;
            }
            if (usages > caps[24]) {
                g_guard_hits++;
                printf("guard: collection page %04x usage %04x has %u input value usages for %u caps -> rejected\n",
                       caps[1], caps[0], usages, caps[24]);
                st = (LONG)0xC0110001; /* HIDP_STATUS_INVALID_PREPARSED_DATA */
            }
        }
        free(vc);
    }
    return st;
}

static int install_guard(void)
{
    /* mov edi,edi / push ebp / mov ebp,esp: three whole instructions, no relative operands, safe to move.
     * (The 5 bytes before the function are 00, not CC padding, so the hot-patch slot is not used.) */
    static const BYTE expect[5] = {0x8B, 0xFF, 0x55, 0x8B, 0xEC};
    HMODULE h = LoadLibraryA("hid.dll");
    BYTE *f = h ? (BYTE *)GetProcAddress(h, "HidP_GetCaps") : NULL;
    BYTE *tramp;
    DWORD old;
    g_valuecaps = h ? (PFN_GetValueCaps)GetProcAddress(h, "HidP_GetValueCaps") : NULL;
    if (!f || !g_valuecaps || memcmp(f, expect, 5)) { printf("guard: HidP_GetCaps bytes not as expected\n"); return 0; }
    tramp = (BYTE *)VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return 0;
    memcpy(tramp, f, 5);
    tramp[5] = 0xE9;
    *(DWORD *)(tramp + 6) = (DWORD)((f + 5) - (tramp + 10));
    g_caps_orig = (PFN_GetCaps)tramp;
    VirtualProtect(f, 5, PAGE_EXECUTE_READWRITE, &old);
    f[0] = 0xE9;
    *(DWORD *)(f + 1) = (DWORD)((BYTE *)guarded_getcaps - (f + 5));
    VirtualProtect(f, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f, 5);
    return 1;
}

/* Prints module+RVA for an address (for tools/pdbsyms.py "at"). */
static void print_addr(const char *tag, DWORD a)
{
    HMODULE m = NULL;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(DWORD_PTR)a, &m)) {
        GetModuleFileNameA(m, name, MAX_PATH);
        printf("  %s %08lx %s+%lx\n", tag, a, strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name,
               a - (DWORD)(DWORD_PTR)m);
    } else {
        printf("  %s %08lx ?\n", tag, a);
    }
}

/* First-chance handler: report the faulting site and an EBP-chain stack, then let the exception go on. */
static LONG CALLBACK veh(PEXCEPTION_POINTERS e)
{
    DWORD code = e->ExceptionRecord->ExceptionCode, *fp, i;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != 0xC0000374) return EXCEPTION_CONTINUE_SEARCH;
    printf("exception %08lx\n", code);
    print_addr("at", (DWORD)(DWORD_PTR)e->ExceptionRecord->ExceptionAddress);
    fp = (DWORD *)(DWORD_PTR)e->ContextRecord->Ebp;
    for (i = 0; i < 24 && fp && !IsBadReadPtr(fp, 8); i++) {
        print_addr("ret", fp[1]);
        fp = (DWORD *)(DWORD_PTR)fp[0];
    }
    fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char **argv)
{
    char self[MAX_PATH];
    GetModuleFileNameA(NULL, self, MAX_PATH);
    AddVectoredExceptionHandler(1, veh);
    g_guard = argc >= 2 && !strcmp(argv[argc - 1], "guard");
    if (g_guard && !install_guard()) return 11;
    if (argc >= 2 && !strcmp(argv[1], "enum7")) { g_print = 1; enum_all(open_di(7), 7); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "enum8")) { g_print = 1; enum_all(open_di(8), 8); return 0; }
    if (argc >= 3 && !strcmp(argv[1], "create7")) return create_one(7, atoi(argv[2]));
    if (argc >= 3 && !strcmp(argv[1], "create8")) return create_one(8, atoi(argv[2]));
    if (argc >= 2 && !strcmp(argv[1], "all7")) return run_all(7, self);
    if (argc >= 2 && !strcmp(argv[1], "all8")) return run_all(8, self);
    printf("usage: diprobe enum7|enum8|all7|all8|create7 <i>|create8 <i>\n");
    return 9;
}
