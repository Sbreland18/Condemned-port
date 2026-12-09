# tools

- `XenonRecomp/`: git submodule (hedge-dev/XenonRecomp): XenonAnalyse + XenonRecomp.
- `XenosRecomp/`: git submodule (hedge-dev/XenosRecomp): Xenos shader microcode → HLSL → DXIL.
  Built on its own (it ships Microsoft-signed DXC 1.8.2407 binaries in `thirdparty/dxc-bin`):
  `cmake -S tools/XenosRecomp -B build/xenosrecomp -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=Release`
  then `cmake --build build/xenosrecomp`. Condemned's shader containers use an older
  header (flags 0x102A0E0x) than the one XenosRecomp scans for (0x102A11xx); see
  docs/phase2-render.md.
- `fetch_sdks.py`: downloads the pinned upscaler SDK files (headers, signed DLLs) into
  git-ignored folders under `runtime/thirdparty/`, checking each file's SHA-256
  (`py tools/fetch_sdks.py`; `--check` only reports). NVIDIA Streamline's files come from
  its 276 MB release archive, downloaded once, checked, and deleted afterwards. Versions and licences:
  `docs/third-party-licenses.md`.
- `config.toml`: XenonRecomp config for default_unpacked.xex.
- `switch_tables.toml`: jump tables found by XenonAnalyse (addresses only).
- `god2iso.py`, `gdf_extract.py`, `xex_info.py`: Phase 0 extraction helpers.
- `find_helpers.py`: byte-pattern search for the PPC save/restore helpers.

extract-xiso and XexTool are downloaded into `tools/extract-xiso/` and `tools/xextool/`; both folders are git-ignored.
