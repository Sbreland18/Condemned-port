# XenonRecomp status (2026-12-07)

## Toolchain
- clang 23.1.5 (clang-cl, lld-link) from `C:\Program Files\LLVM\bin`
- CMake 4.4.4, Ninja 1.13.2, Git 2.56.1
- MSVC 14.44.35207 headers/libs and Windows SDK 10.0.26100.0 (VS 2022 Build Tools)
- XenonRecomp at ddd128b (2025-08-04), built Release to `build/xenonrecomp/`

To build: open a shell with `vcvars64.bat` loaded, put LLVM first on PATH, then
`cmake -S tools/XenonRecomp -B build/xenonrecomp -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link`

## XenonAnalyse
`switch_tables.toml`: 553 jump tables (389 absolute, 116 offseted, 48 computed).

## config.toml
All 10 required addresses were found and verified (see comments in `tools/config.toml`).
`invalid_instructions` marks zero padding. .text contains a genuine 3.1 MB zero run at
0x82DCF54C-0x830E7310. Without that entry, the first run produced 964k one-word "functions".

## XenonRecomp run 2 (exit 0, about 5 s)
- 92,901 functions mapped. .pdata lists 38,119; the rest come from bl targets and gap analysis.
  381 output files (229 MB) in `recomp/generated/` (git-ignored).
- 3,836 mapping entries are `sub_0` (address 0). **Cause found:** .pdata (0x82116A00,
  virtual size 0x51F18) has 41,955 entries. The first 38,119 are sorted, unique, real
  functions. The last 3,836 (starting at 0x82161138) are all-zero padding.
  `Recompiler::Analyse` (recompiler.cpp, the .pdata loop) adds a function for each one,
  with BeginAddress 0 and size 0. This produces 3,836 identical `PPC_FUNC_IMPL(__imp__sub_0)`
  definitions, which will be redefinition errors when the output is compiled.
  Fix (fork): skip .pdata entries whose BeginAddress is 0.
- **2,514 "switch case jumps outside function" errors across 95 switch tables.** The
  function boundaries are wrong for functions that contain jump tables (a known XenonAnalyse
  limitation). Fix: manual `functions = [...]` entries, or extend the analyzer to use
  switch_tables.toml.
- **2,221 unrecognized instructions, 25 mnemonics.** XenonRecomp has no C++ emitters for them yet:
  bso 1165, vslh 313, bns 297, vsrah 133, vspltish 75, vaddsws 45, vpkswss 34,
  vsel128 25, vslo 15, vsrb 14, vaddsbs 12, vandc 11, vsubshs 11, vsrh 9, vminsh 8,
  vmaxsh 8, stfsu 8, bnslr 8, vsrab 6, vpkshss 6, vsububm 6, vctuxs 4, mulhd 4,
  bsolr 3, mulhdu 1.
  Most are simple to add in `XenonRecomp/recompiler.cpp`. bso/bns/bsolr/bnslr are CR "so"
  branches, which appear mostly after vcmp*. with CR6 and need the SO bit modelled.
  Adding these needs a fork of XenonRecomp (or patches kept in this repo).
- 31 "unable to decode" in .xedata (0x82172C04-0x82172C98). That section is export data
  that is flagged executable, so these are harmless.
