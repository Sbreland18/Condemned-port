# Phase 0: extraction (2026-12-07)

All game data stays in `source/` (git-ignored). This file records only facts and hashes.

## Pipeline

1. GOD container `534507D2\00007000\7BDB0BB6DDFF052DCB00` (+ Data0000–Data0021,
   3,651,850,240 bytes) copied from the owner's Google Drive.
2. GOD → raw GDF partition image with `tools/god2iso.py`, a Python port of the God2Iso v1.0.5
   algorithm. The sector-offset flag was clear, so no fix-up was applied.
   ISO size: 3,633,901,568 bytes.
3. Extracted with `tools/gdf_extract.py`, 27 files totalling 3,633,799,676 bytes.
   (extract-xiso was downloaded but this machine's permission check blocked running it.)
4. `XexTool v7.0 -e u -c u -o default_unpacked.xex default.xex`
   (Team-Resurgent/XexTool, GPLv3 release of xorloser's xextool).

## Hashes (sha256)

| File | Size | sha256 |
|---|---|---|
| default.xex | 19,841,024 | 9D2DBD7A709B68F587E59564819315F3955585B91A533DDAE241CC832DA59FCF |
| default_unpacked.xex | 15,515,648 | 82339F91B1708C2502639699C057EEB8A3AB3F167E5BC6BC720FC3E707D435F2 |

## XEX facts

- Title ID 534507D2, version 0.0.0.2, retail, XGD2 only, all regions
- Build timestamp 2005-10-15 16:20:01
- Load address 0x82000000, entry point 0x821740A8, image size 0x1440000, page size 0x10000
- Export table 0x82172C00, default stack 0x40000, 64 TLS slots
- Imports: xam.xex (322 records), xboxkrnl.exe (364 records), both v2.0.2099.0, minimum v2.0.1861.0
- Static libs (XDK 2.0.2099): XAPILIB, XRTLLIB, XBOXKRNL, LIBCMT, D3D9, D3DX9, XNET,
  XMEDIA, XGRAPHC, XAUD, XACT, X3DAUD, XUIRUN, XUIRNDR, XONLINE, XUIVIDE, XMP

## Disc contents

autoexec.cfg, default.archcfg, default.xex, Layer0.Arch00 (1.45 GB), Layer1.Arch00 (1.38 GB),
StartupAssets/ (21 .wmv files + ESRBNotice.jpg, about 804 MB).
