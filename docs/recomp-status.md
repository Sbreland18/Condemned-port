# XenonRecomp status (updated 2026-12-07)

## Toolchain
- clang 23.1.5 (clang-cl, lld-link) from `C:\Program Files\LLVM\bin`
- CMake 4.4.4, Ninja 1.13.2, Git 2.56.1
- MSVC 14.44.35207 headers/libs and Windows SDK 10.0.26100.0 (VS 2022 Build Tools)
- XenonRecomp: private mirror `Sbreland18/XenonRecomp`, branch `condemned`, forked from
  upstream ddd128b (2025-08-04). Built Release to `build/xenonrecomp/`.

`tools/recomp.ps1` rebuilds the fork, regenerates `recomp/generated/`, and prints a summary.
To configure from scratch: in a shell with `vcvars64.bat` loaded and LLVM first on PATH, run
`cmake -S tools/XenonRecomp -B build/xenonrecomp -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link`

## XenonAnalyse
`switch_tables.toml`: 553 jump tables (389 absolute, 116 offseted, 48 computed).

## config.toml
All 10 required addresses were found and verified (see the comments in `tools/config.toml`).
`invalid_instructions` marks zero padding. .text contains a genuine 3.1 MB zero run at
0x82DCF54C-0x830E7310. Without that entry, the first run produced 964k one-word "functions".

## Unsupported-instruction burn-down

| Step | Fork commit | Unsupported (total / distinct) | sub_0 entries |
|---|---|---|---|
| Upstream ddd128b | | 2,221 / 25 | 3,836 |
| Skip zero .pdata entries | cb1c0a1 | 2,221 / 25 | 0 |
| bso, bns, bsolr, bnslr | 2b21239 | 748 / 21 | 0 |
| vslh, vsrh, vsrah, vsrb, vsrab, vslo, vspltish | 4cddcbc | 183 / 14 | 0 |
| vaddsbs, vaddsws, vsubshs, vsububm, vmaxsh, vminsh, vandc, vsel128, vpkshss, vpkswss, vctuxs, stfsu, mulhd, mulhdu | a69d5c9 | **0 / 0** | 0 |

The fork builds with no compiler warnings in recompiler.cpp. Every run: exit 0, 92,901
functions, about 5 s.

Notes on semantics:
- bso/bns: in Condemned these follow `fcmpu` (checks for NaN/unordered). `PPCCRRegister::so`
  shares a union with `un`, so the existing fcmpu handler already sets it. Integer compares
  copy XER[SO]. vcmp*. sets CR6[3] to 0, which matches the VMX spec.
- XenonRecomp stores VMX registers fully byte-reversed. Element-wise ops are unaffected.
  Packs put vB in the host's low half, like the existing vpkshus. vslo reads the shift count
  from host byte 0 and shifts toward higher host bytes.
- mulhd/mulhdu first emitted `unsigned __int128(x)`, which does not compile (4 errors in one
  translation unit). Fixed with C-style casts in e48a7e2.

## Static library (spec Phase 0)
`recomp/CMakeLists.txt` builds `CondemnedRecomp`: 362 generated translation units plus
`ppc_func_mapping.cpp`, with clang-cl RelWithDebInfo, `-fno-strict-aliasing /fp:strict /arch:AVX`,
and a PCH of `ppc_recomp_shared.h`.

    cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=RelWithDebInfo
    cmake --build build --target CondemnedRecomp

Result with fork e48a7e2: **0 errors, 0 warnings**. `build/recomp/CondemnedRecomp.lib` is
233,005,352 bytes, built in about 1 minute on 20 cores. Nothing links against it yet. Unresolved
symbols (the kernel/xam import thunks and the `__imp__` overrides) will only show up once
Phase 1 links a runtime against it.

## Switch tables jumping outside their function: burn-down

`tools/switch_report.py` classifies these errors. Inputs are the xex, the run log, the mapping and
switch_tables.toml. For each failing switch it reports the containing function, .pdata coverage,
the label range, and the analyzed function starts that the labels cross.

| Step | Where | Errors (labels / tables) | Functions |
|---|---|---|---|
| Before | | 2,514 / 95 | 92,901 |
| Skip frame-handler words before exception-flagged functions | config.toml `invalid_instructions` | 2,027 / 88 | 92,204 |
| Analyzer follows known jump tables when sizing functions | fork 00a8c1f | 1 / 1 | 91,356 |
| Remove a false-positive table at 0x82204B44 | switch_tables.toml (commented) | **0 / 0** | 91,356 |

1. **Frame-handler words (7 tables, all inside .pdata functions).** 492 .pdata entries carry
   the exception flag, and each of those functions is preceded by 8 bytes,
   `[handler][handler data]`. The gap analysis treated those 8 bytes as code. It started a fake
   function at `start - 8`, ran into the real function, and split it at its case labels.
   488 of the 492 use one of two handlers: 0x82B0C008 (in-image, 382 uses) or 0x821700B0
   (the xboxkrnl `__C_specific_handler` thunk, ordinal 0x1A5, 106 uses). Each value occurs in
   .text exactly as often as it is used. Both are now `invalid_instructions` with size 8,
   the same technique UnleashedRecomp uses.
2. **Leaf functions with switches (87 tables, not in .pdata).** `Function::Analyze` ended
   every bctr, so the case blocks after it became separate "functions". The fork now passes a
   bctr → labels map (built from switch_tables.toml) into the analyzer. It continues at each
   label, and it covers inline table data between the bctr and the first label so the blocks
   stay contiguous. This general fix is better than 87 hand-written `functions` entries,
   because it also stays correct if switch_tables.toml is regenerated.
3. **0x82204B44 is not a switch.** It is a tail call through a function-pointer table in
   .data at 0x831A7D48 (`lis r11,-31974; addi r11,r11,32072`), which is all zeros in the image.
   XenonAnalyse read one label, 0x0. Removing the entry, with a comment left in the toml,
   makes the bctr an indirect call.

After all three: XenonRecomp exits 0 with 91,356 functions, 0 unsupported instructions and
0 switch errors. CondemnedRecomp (356 translation units) builds with **0 errors and 0 warnings**.
The library is 229,062,556 bytes and builds in about 45 s.

## Remaining recompiler messages
- 31 "unable to decode" in .xedata (0x82172C04-0x82172C98). That section is export data
  that is flagged executable, so these are harmless.

## Resolved: sub_0 entries
.pdata (0x82116A00, virtual size 0x51F18) has 41,955 entries. The first 38,119 are sorted,
unique, real functions. The last 3,836 (from 0x82161138) are all-zero padding. Upstream turned
each one into a size-0 function at address 0, which meant 3,836 duplicate
`PPC_FUNC_IMPL(__imp__sub_0)` definitions. Fixed in the fork (cb1c0a1).

## Functions cut short (split tails)
`tools/find_split_functions.py <xex> recomp/generated tools/switch_tables.toml` lists code that
the analysis gave to a "function" of its own although the function before it reaches it, by
fallthrough or by a branch. The recompiled function then returns where it should continue.
- **Counter-conditional returns.** `Function::Analyze` treated a bclr/bcctr as unconditional
  when BO 0x10 (ignore the condition) was set, but `bdzlr`/`bdnzlr` set 0x10 and still test the
  counter (BO 0x04 clear). It ended the CRT memset (0x825CD5A0) at its first tail-byte
  `bdzlr`, so memset stored at most one tail byte and broke the WMV9 intro movies. Fixed in the
  fork: unconditional only when BO & 0x14 == 0x14. memset is the only function in the image
  with such an instruction, and the output with the fix and no config entry is identical to
  the earlier config-entry workaround.
- **Shared tail.** 0x826D1F18 ends in `b 0x826D1F38`, into the middle of 0x826D1F28; it was
  emitted as a bare return (the only `// ERROR` in the output). Two `functions` entries in
  config.toml give both functions the shared tail. Neither address is referenced from the image,
  so both may be dead code.
- After both: 0 splits, 0 `// ERROR` lines. 3 hits are left for review and are benign: a call
  to 0x82CE5380 (an error path that ends in longjmp and never returns) followed by an unrelated
  leaf function (0x82D27910, 0x82D38030, 0x82D39E98).
