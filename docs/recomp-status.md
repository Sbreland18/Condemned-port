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

## Remaining recompiler errors
- **2,514 "switch case jumps outside function" errors across 95 switch tables.** The
  function boundaries are wrong for functions that contain jump tables (a known XenonAnalyse
  limitation). Fix: manual `functions = [...]` entries in config.toml, or teach the analyzer
  to use switch_tables.toml when sizing functions.
- 31 "unable to decode" in .xedata (0x82172C04-0x82172C98). That section is export data
  that is flagged executable, so these are harmless.

## Resolved: sub_0 entries
.pdata (0x82116A00, virtual size 0x51F18) has 41,955 entries. The first 38,119 are sorted,
unique, real functions. The last 3,836 (from 0x82161138) are all-zero padding. Upstream turned
each one into a size-0 function at address 0, which meant 3,836 duplicate
`PPC_FUNC_IMPL(__imp__sub_0)` definitions. Fixed in the fork (cb1c0a1).
