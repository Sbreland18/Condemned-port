# tools

- `XenonRecomp/`: git submodule (hedge-dev/XenonRecomp): XenonAnalyse + XenonRecomp.
- `config.toml`: XenonRecomp config for default_unpacked.xex.
- `switch_tables.toml`: jump tables found by XenonAnalyse (addresses only).
- `god2iso.py`, `gdf_extract.py`, `xex_info.py`: Phase 0 extraction helpers.
- `find_helpers.py`: byte-pattern search for the PPC save/restore helpers.

extract-xiso and XexTool are downloaded into `tools/extract-xiso/` and `tools/xextool/`; both folders are git-ignored.
