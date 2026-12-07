# Phase 1: headless boot log

## Runner

`build/runtime/CondemnedHeadless.exe [default_unpacked.xex] [--log file] [--timeout s]`

What it does, in order:

1. Reserves and commits 4 GB of guest memory (`runtime/kernel/guest_memory.cpp`).
2. Loads `default_unpacked.xex` at 0x82000000. The file uses basic compression with 6 blocks.
3. Fills the indirect-call table:
   - Every code slot first points to a trap that logs `ctr`/`lr` and exits.
   - Then each of the 91,356 recompiled functions is installed over its own slot.
4. Points the 10 kernel variable imports at zeroed placeholder blocks (each one is logged).
5. Runs `_xstart` (0x821740A8) on a host thread with a 256 MB stack, using:
   - a 1 MB guest stack;
   - r13 pointing at a zeroed 0x2000 placeholder. The PCR layout is not modelled yet.
6. Exits on its own in each of these cases, with the code shown:

   | Exit code | Cause | What is logged |
   |---|---|---|
   | 2 | Crash, caught by a vectored exception handler | Guest or host fault address, the last import called, main ctx registers |
   | 3 | Unmapped indirect call | `ctr`/`lr` |
   | 4 | Watchdog timeout | — |

Imports: all 338 function imports (177 xboxkrnl, 161 xam) are stubs, generated from `import_table.inc`.

- Each stub logs `lib!Name`, the ordinal, r3–r8 and `lr`, then returns 0.
- Each import's first 8 calls are logged, then every 10,000th.
- None are implemented yet.

## First boot (2026-12-07)

Command: `CondemnedHeadless.exe source\default_unpacked.xex --log build\boot1.log --timeout 20`

The boot stopped after about 0.08 s with exit code 2. It got through the CRT startup and into static initialisers, and called 13 distinct imports.

Imports, in the order they were first hit:

| # | Import | Ordinal | Caller lr | Note |
|---|--------|---------|-----------|------|
| 1 | NtAllocateVirtualMemory | 0x0CC | 82176FE0 | r5 = 0x60002000, r6 = 4. Needs a real allocator that writes `*base` / `*size`. |
| 2 | KeGetCurrentProcessType | 0x066 | 82177130 | |
| 3 | RtlInitializeCriticalSection | 0x12E | 8217717C | Called thousands of times by static constructors. |
| 4 | HalReturnToFirmware | 0x028 | 82174E90 | r3 = 1. The CRT gives up early, probably because NtAllocateVirtualMemory failed silently. |
| 5 | RtlEnterCriticalSection | 0x125 | 82174BA8 | |
| 6 | RtlLeaveCriticalSection | 0x130 | 82174BE0 | |
| 7 | KeTlsAlloc | 0x152 | 825CD4FC | |
| 8 | KeTlsSetValue | 0x155 | 825CD534 | |
| 9 | KeTlsFree | 0x153 | 825CD248 | |
| 10 | RtlInitAnsiString | 0x12C | 826BCDA0 | |
| 11 | KeBugCheck | 0x052 | 825CE980 | Called repeatedly. Returning from a bugcheck is not valid, so this must trap once implemented. |
| 12 | KeQuerySystemTime | 0x084 | 825D2884 | |
| 13 | KeQueryPerformanceFrequency | 0x083 | 826BBC80 | |

The crash was a read access violation at a host address below the guest base, which means a negative guest offset.

- Main ctx at the fault: lr = 82182D44, r3 = 000015E4, r31 = 000015D8.
- These small values look like offsets from a NULL heap pointer. The likely root cause is that the NtAllocateVirtualMemory stub returns success without writing the allocated base.

## Second boot (2026-12-07): first real kernel imports

Implemented in `runtime/kernel/kernel_core.cpp`:

- NtAllocateVirtualMemory / NtFreeVirtualMemory, backed by a first-fit guest heap in 0x40000000–0x7F000000.
- Critical sections (Rtl Initialize/Enter/TryEnter/Leave) using host recursive mutexes. The guest's 0x1C-byte struct fields are kept updated.
- KeTls Alloc/Free/Get/SetValue.
- KeQuerySystemTime.
- KeQueryPerformanceFrequency: returns the measured host TSC rate, because the recompiled `mftb` is `__rdtsc()`.
- RtlInitAnsiString.
- KeGetCurrentProcessType: returns 1.
- KeBugCheck, KeBugCheckEx and HalReturnToFirmware now log the call and exit with code 5.

Implemented in `runtime/kernel/kernel_io.cpp`:

- NtCreateFile, NtOpenFile and NtQueryFullAttributesFile log the guest path and return STATUS_OBJECT_NAME_NOT_FOUND. There is no VFS yet.
- DbgPrint logs its format string and arguments.

`tools/gen_import_stubs.py` now marks any import that a kernel `.cpp` file defines with `PPC_FUNC(__imp__Name)` as CONDEMNED_IMPORT_IMPL. Only the remaining imports get generated stubs.

Result: there is no crash any more, and the process exits with code 0.

- The CRT starts up and makes 26 heap allocations.
- The game reads `d:\cmdline.txt`, which is optional, then checks for `d:\default.archcfg`.
- `default.archcfg` exists in the extracted disc. Because the lookup fails, the game's `main` returns 0 (`[XAPI RETURN VALUE] 0`) and calls XamLoaderTerminateTitle.
- `_xstart` then returns cleanly.

The next blocker is the VFS: mapping `d:\` (root handle 0xFFFFFFFD) to `source/extracted`.

## Third boot (2026-12-07): VFS and file calls

What was added:

- **`runtime/kernel/vfs.*`:** maps `d:\`, `game:\` and `\Device\Cdrom0\` to `source/extracted`, case-insensitively. Use `--game-dir` to change the folder. Paths containing `..` are refused, and so are unknown devices (each is logged once).
- **`runtime/kernel/kernel_io.cpp`:** file handles backed by host files, read-only. These calls are implemented:
  - NtCreateFile and NtOpenFile;
  - NtReadFile, which completes synchronously (events and APCs are logged but not signalled yet);
  - NtQueryInformationFile, for FileNetworkOpen, FileStandard and FilePosition;
  - NtSetInformationFile, for FilePosition;
  - NtQueryFullAttributesFile;
  - NtQueryDirectoryFile, with wildcard patterns, one entry per call;
  - NtClose. Handles that aren't files are logged and reported as closed.
- **Two missed jump tables:** XenonAnalyse did not detect the tables at 0x828D02B4 (in sub_828D0130) and 0x8280D294 (in sub_8280CE10). Both are inline tables reached through `lis/addi/rlwinm/lwzx/mtctr/bctr`, and both bounds checks sit away from the table jump. `tools/find_missed_tables.py` scans the image for this pattern. It only emits a table when the number of entries equals the `cmplwi` bound + 1 and every target lies inside the function. Both entries were added to `switch_tables.toml`. The other 9 `bctr` instructions recompiled as indirect calls are dispatches through function-pointer tables, which is correct.
- **`--watch ADDR`:** a debug option that logs every change to a guest u32, checked at each import call. I used it to find the corruption described below.

Fixes found along the way:

- The first VFS boot jumped to 0x831A0000. `--watch 831E2314` showed that the CRT's KeTlsGetValue pointer was overwritten after an NtQueryDirectoryFile stub returned success without filling its output buffer.
- The game then walked uninitialised directory entries. Implementing NtQueryDirectoryFile fixed it.

Result: there is no crash, and the process exits with code 0 after about 0.2 s.

1. The game reads `default.archcfg` and opens `Layer0.arch00` and `Layer1.arch00` five times each. It reads archive data, then reads `autoexec.cfg`. `display.cfg` and `settings.cfg` are not on the disc.
2. It probes `D:\Save` and tries to create it (disposition 2), which is refused because the disc is read-only.
3. It reaches graphics init:
   - VdInitializeEngines;
   - VdSetGraphicsInterruptCallback;
   - VdSetSystemCommandBufferGpuIdentifierAddress;
   - MmAllocatePhysicalMemoryEx, which the stub answers with 0 (allocation failed).
4. It retries graphics init 4 times, calls VdShutdownEngines, and the game's main returns 0.

Next blockers, from this log:

- MmAllocatePhysicalMemoryEx / MmFreePhysicalMemory. The requests are 0x8000 and 0x300000 bytes with protect 0x404 / 0x20000404.
- The Vd* entry points needed for a headless GPU init.
- Kernel objects: NtCreateEvent/Set/Clear/Wait and ExCreateThread. A worker thread is created at lr 826BD998 and never runs.
- A writable save location for `D:\Save`.

## Next steps

These were the next steps after the first boot, in order. Steps 1–3 are done (see above):

1. Implement NtAllocateVirtualMemory and NtFreeVirtualMemory:
   - a real guest virtual allocator;
   - write the out-params.
2. Implement HalReturnToFirmware and KeBugCheck as fatal traps (log, then stop) instead of returning.
3. Implement real versions of these:
   - critical sections, mapped to host primitives keyed by guest address;
   - TLS (KeTlsAlloc/Get/Set/Free);
   - KeQuerySystemTime and KeQueryPerformanceFrequency/Counter;
   - RtlInitAnsiString;
   - KeGetCurrentProcessType.
4. Verify the PCR/r13 fields the CRT reads, from disassembly around the first r13 loads, before modelling them.
