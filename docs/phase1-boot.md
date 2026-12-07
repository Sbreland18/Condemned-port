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

## Next steps

These follow from the log, in this order:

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
