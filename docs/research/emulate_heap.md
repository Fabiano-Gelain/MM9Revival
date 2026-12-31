# GOG EmulateHeap shim (Windows AppCompat)

Subsystem: the Windows 9x heap emulation GOG applies to lithtech.exe, its locking, and how to turn its allocation
side off from inside the process (F5.5 freezes). Sources: SysWOW64 AcGenral.dll 10.0.26100.9818 disassembled with
its public PDB (`tools/pdbsyms.py` + capstone), hang meter samples of every thread. Meters: `hang` (render thread +
other threads), `stall`, log line `startup: AcGenral.dll ... loaded`.

Status: partial (switch built and measured in automatic runs; long play not measured).

## Who applies it
- GOG installs a custom shim database for lithtech.exe: HKLM AppCompatFlags Custom + InstalledSDB "GOG.com Might &
  Magic IX", copy goggame.sdb (680 bytes) in the game folder; its only shim is EmulateHeap (sdb strings, 2026-12-09)
- A renamed copy of lithtech.exe does not match the entry: AcGenral.dll not loaded (run f55_heap_*, 2026-12-09)

## How it works (AcGenral NS_EmulateHeap, public PDB names)
- Hooked: GetProcessHeap, HeapCreate/Destroy/Free/Lock/Unlock/Validate/Walk/Compact, RtlAllocate/Free/ReAllocate/
  SizeHeap, Local*, Global*, GetProcAddress (2026-12-09)
- GetProcessHeap returns the emulated process heap (`*ppdbCur`), not the PEB heap (APIHook_GetProcessHeap, rva 727e0)
- HeapCreate always makes an emulated heap (__HeapCreate); LocalAlloc and GlobalAlloc always allocate from it
  (__LocalAlloc) (rva 72fa0, 733e0, 72840)
- An emulated heap is marked by the word 0x4948 at +0x6a (__IsOurHeap); RtlAllocateHeap goes emulated only for such a
  handle, any other handle goes to the real function (rva 73a80)
- Frees route by handle and pointer: an emulated handle -> __HeapFree; the PEB heap handle -> __HeapFree when the
  pointer lies in the emulated process heap (VerifyOnHeap, a walk of its segment list), else HeapValidate then the
  real free (InternalFreeHeap 7434e, ValidateNTHeap 74471); LocalFree / LocalReAlloc route by pointer
  (__IsOurLocalHeap) (2026-12-09)
- Lock: one critical section per emulated heap (+0x4c), taken by hpTakeSem unless the heap is no-serialize (+0x68
  bit 0); hpTakeSem checks the pointer lies in the heap with a valid header (0xa0000000) and otherwise fails with
  error 87 and frees nothing (no corruption) (rva b56e8, 2026-12-09)
- Every user of GetProcessHeap (d3d11.dll, DINPUT, DSOUND, the game) shares the emulated process heap and its one
  lock: the F5.5 freezes are the render thread waiting there (hang samples, 2026-12-09)

## Turning the allocation side off in process (D212, core/heap_shim)
- Our dinput.dll is a static import of lithtech.exe: its DllMain runs before the exe's CRT creates its heap
- Redirecting the 4 allocation-side hooks (GetProcessHeap, HeapCreate, LocalAlloc, GlobalAlloc) to the real
  functions makes new memory real; every free/size/realloc hook stays and still routes old emulated memory by handle
  or pointer; real memory freed with a cached emulated handle fails safely (hpTakeSem check: a leak, no corruption)
- Hook addresses can be found from an IAT slot that points into AcGenral (no fixed RVA); each starts with the
  hot-patch prologue 8b ff 55 8b ec except GetProcessHeap (80 3d ...); real targets from export tables (GetProcAddress
  is hooked)
- ? Cost left per free of real memory through the hooks (VerifyOnHeap walk + HeapValidate) not measured; our own
  new/delete skip it (ntdll RtlAllocateHeap/RtlFreeHeap on the PEB heap from the export table)
- Our C runtime takes its heap before DllMain and d3d11.dll / D3DCOMPILER_47.dll were static imports (initialized
  before us): both moved off the shim (own new/delete, /DELAYLOAD) (build 6b19eebb, 2026-12-09)
- In game (build 6b19eebb): 4 of 4 hooks redirected, the exe's GetProcessHeap import pointed into the shim; Teste Sol
  / Vacas 1100-frame camera turn: 0 play stalls (only the load frames 2, 62, 64), 0 faults, same as the no-shim copy
  (shim whole: 3 / 9 play stalls) (runs f55_heapoff_*, 2026-12-09)

## Crash with the allocation side off (D212 -> D219)
- Play test (build after D212, Sturmford, ~300 s, talking to an NPC): access violation in ntdll writing 02940694,
  just past the cshell CRT heap 02930000 (CRes.dll mapped at 02940000); call: cshell free (+ae815) ->
  HeapFree(02930000, 0, 0293e7e0) at cshell+ae855 <- cshell+8d747 (list node removal) -> AcGenral -> ntdll
  (mm9revival.log fault lines + dump stack words, 2026-12-09)
- That heap was made by cshell's own CRT HeapCreate after our redirect: a real NT heap; the game damaged it (overrun or
  double free) and the real heap faulted where the emulated heap tolerated it (dump, 2026-12-09)
- Game modules with a static CRT call HeapCreate / GetProcessHeap / LocalAlloc / GlobalAlloc themselves; none imports
  msvcrt (lithtech.exe, cshell.dll, object.lto, d3d.ren, ltmsg, MSS32, BINKW32, CDAUDIO, ... import tables, 2026-12-09)
- Play test (build 6b21dd78, D219 in place, WaterMirror=1, Sturmford ~460 s, talking to a child NPC in a house of children; pig steps heard):
  access violation inside the emulated heap, AcGenral+b53ea writing 0a637294; same call path as the D219 crash:
  cshell free (+ae815) -> HeapFree at +ae855 <- +8d747 (cshell debug allocator FUN_1008d6b0: checks the pointer,
  prints "Bad Pointer" by OutputDebugStringA, unlinks the node, frees) (mm9revival.log fault lines, ctx.py, decompile,
  2026-12-15)

## Cause of the NPC talk crash (F2.6, D354)
- Stock bug in the text table loader (cshell FUN_10055e40, object.lto FUN_10057390): the file is read into a buffer of
  exactly its size, no zero at the end; the row counter (cshell+55bc0) stops only at a zero, so it walks past the
  buffer, counts each 0a on the way as a row, and the cell pass (cshell+55c80) writes 00 over the separator it finds
  (disassembly, 2026-12-16)
- The count runs twice: before the index block exists (size of the allocation) and after; the index block lies right
  behind the text, so its own heap header is read the second time (disassembly + dump, 2026-12-16)
- Dump 20261215_215409: text block of 0abe bytes = RUDE/NPC49.RUDE (30 columns, 20 rows), table says 21 rows; the
  index block header a0000a9x became a000009x (0a -> 00); its free then walked a wrong size and wrote outside the
  heap (AcGenral+b53ea) (2026-12-16)
- Index size = (columns + 1) * (rows + 1) * 4 + 0x18 + 0x48 (debug allocator); its second byte is 0a in 5 of 466
  tables: NPC 7 Hjarrand Fixer, 49 Itlor Oord, 129 Gray Slemnir, 257 Moenach A'Tryht, 337 Fre (file scan, 2026-12-16)
- The D212 crash (dump 20261209_233753) freed a text block of the same loader (source line 17a, 065d bytes)
  (2026-12-16); ? same cause, its damaged header not read
- Fix: the loader's text allocation (cshell+55e88, object.lto+573ce) gets 4 more bytes, zeroed; patched through the
  ntdll loader notification, before either module reads a table; the game's own code on NPC49: stock 1 header damaged
  and 21 rows, fixed 0 and 20 rows, both modules (text_table_tests, 2026-12-16)
- ? Not yet seen in the game (log lines `text_table: ... first table text terminated`)
