# Phase 7: the Condemned launcher, local builder and installer

CLAUDE.md §5.6 and §10 (Phase 7). This page is the plan and the record. Each milestone adds
its section below.

## The stack

* **Rust 1.100.1** (stable, 2026-11-25), pinned in `launcher/rust-toolchain.toml`.
  * It was installed with `rustup-init.exe` 1.29.3 from static.rust-lang.org, its SHA-256
    checked against the published one, for this user only (`%USERPROFILE%\.cargo`,
    `%USERPROFILE%\.rustup`).
  * The options were `--no-modify-path --profile minimal`. No admin rights were used, PATH
    was not changed, and nothing else on the system was touched. Cargo runs by its full path.
  * Spencer approved rustup for Phase 7.
* **Slint 1.19.1** for the interface, under the **Slint Royalty-free Desktop License 2.0**.
  The condition I meet is §2(a): the `AboutSlint` widget sits on the launcher's About screen,
  which the top-level menu reaches. Slint is also offered under GPL-3.0, which is not the
  licence used here.
* Every crate is pinned exactly in `launcher/Cargo.toml`, and `launcher/Cargo.lock` is
  committed. Cargo checks each download against the lock file's checksums.
* The crates' licences are listed in docs/third-party-licenses.md, "Launcher".
* Build: `cargo build --release` in `launcher/`. The launcher is a Windows program first, as
  CLAUDE.md asks, and is kept portable where that is cheap.

## What the launcher does, and what it never does

* It works only on the player's own dump: a GOD package (`534507D2`), an `.iso`, or an
  extracted folder with `default.xex`. It checks the dump with SHA-256 against the hashes in
  docs/phase0.md. It never downloads, ships or uploads game files.
* It builds the port on the player's PC from this source tree, in the steps Phase 0 used:
  1. GOD to ISO (`tools/god2iso.py`)
  2. extract (`tools/gdf_extract.py`)
  3. `xextool -e u -c u`
  4. XenonRecomp
  5. the CMake build
  6. the first-run pipeline cache

  Each step has a progress bar and a log.
* The build tools it needs (Python, CMake, Ninja, LLVM, the Visual Studio C++ tools and
  Windows SDK, XexTool) are checked, not installed. A missing tool is named, with where to
  get it. No step asks for admin rights.

## Milestones

| | What | Done when |
|---|---|---|
| M0 | Toolchain and this plan | rustc and cargo run, pinned; this page |
| M1 | The window: SCU theme (charcoal, cyan, amber, crimson; Bahnschrift condensed and Consolas, both Windows fonts, not shipped), film grain and scanlines with a Reduced Motion / High Contrast switch, the three intake steps, the About screen with `AboutSlint`. **1. Hardware Diagnostic**: GPU, VRAM, RAM, Windows version, D3D12 feature level, shader model, DXR tier, and the rendering tier the game would choose (the rules of runtime/gpu/render_caps.h). Mouse, keyboard and controller (XInput) navigation | It builds without warnings and a screenshot shows the diagnostic of this PC |
| M2 | **2. Locate Evidence**: scans Downloads, Desktop and Documents, or the player browses. GOD, ISO or folder detected; SHA-256 of `default.xex` (and of the GOD/ISO) against the known hashes, with progress; free disk space for the build | The owner's dump is found and verified; a wrong file is refused |
| M3 | Install modes: **Install** (to `%LOCALAPPDATA%\CondemnedLauncher`, with Start Menu and Desktop shortcuts in the user's own folders, no UAC) or **Run Portable** (everything next to the launcher). **Profiles**: each with its own saves, achievements, graphics.ini, bindings.ini and mod list, passed to the game by its config and save folders | Both modes tried in scratch folders; two profiles keep apart |
| M4 | **3. Reconstruct & Launch**: the build pipeline above with step progress, cancel, and the log; the first-run pipeline-cache build with its own progress; Launch | A clean build from the dump in a scratch folder, and the game starts from the launcher |
| M5 | Modules: checkboxes for DLSS / Streamline, FSR, XeSS (their DLLs placed beside the game when on, removed when off), and the DLSS 5 own-files slot. **Mods** tab: drag and drop into `/mods/`, load order. **Add to Steam** (a non-Steam shortcut in the user's `shortcuts.vdf`, with a backup, only when Steam is closed). **Save All Logs** (one `.zip`) | Each tried in scratch folders. Steam is tried only on a copy of `shortcuts.vdf` unless Spencer says otherwise |
| M6 | Update channels Stable / Nightly (from git tags and branches of this repository, with the changelog shown); the static download page (plain HTML/CSS in `launcher/web/`, OS-aware buttons, SHA256SUMS block, unsigned-binary guidance, "bring your own copy" notice, Slint badge); the wrap-up | Page renders; wrap-up page |

Anything outside this machine, such as publishing the web page, signing binaries or making
releases, is left for Spencer.

## M1: the window and the hardware diagnostic (done)

`launcher/ui/app.slint` holds the window and `launcher/src/main.rs` the wiring. The diagnostic
is `launcher/src/diag.rs`.

* **Theme.** CLAUDE.md's palette:
  * charcoal `#0D0F10` / `#181B1D`, cyan `#6FA3B0` for the active step, amber `#C88A32`
    for warnings, crimson `#8C2626` for the header rule and errors;
  * Bahnschrift for headings, Consolas for values (both Windows fonts, nothing shipped);
  * film grain (a fixed noise tile, moved 12 times a second) and 1-in-3-pixel scanlines;
  * **Reduced motion** stops the grain. **High contrast** switches to black, white, cyan
    and yellow, with no grain or scanlines.
* **The steps.** The intake has three steps: 01 Hardware Diagnostic, 02 Locate Evidence,
  03 Reconstruct & Launch. Steps 2 and 3 say which milestone brings them.
* **Navigation:**
  * Mouse.
  * Keyboard: ← → or 1-3 pick the step, F1 About, Esc back, F5 re-check.
  * Controller, through XInput polled every 50 ms: D-pad ← →, Y About, B back, X re-check.
    The header shows how many controllers are connected.
* **The diagnostic.** It uses DXGI (the high-performance adapter) and a D3D12 device on it,
  and reports:
  * GPU and vendor, dedicated video memory, RAM;
  * Windows: name, version and build, read from the registry. Windows 11 is told apart by
    build number, because ProductName still says Windows 10;
  * the D3D12 feature level, the highest shader model and the DXR tier.
* **Limits of the diagnostic:**
  * The shader model is Windows's own runtime's answer. The game ships Agility SDK 1.621,
    which can raise it.
  * SM 6.10 LinAlg needs that SDK, so the row says the game checks it at start.
* **The tier** follows `Rhi::ChooseTier`:
  * 1, full path tracing: an RTX 50 GPU, by name, with DXR 1.1 or newer;
  * 2, ray traced: any other GPU with DXR 1.1 or newer;
  * 3, raster: no DXR 1.1;
  * without D3D12 the game cannot run.
* **About.** Version, the "your own copy, no game files" line, and the `AboutSlint` badge.
* **Test switches:** `--step N`, `--about`, `--high-contrast`, and `--snapshot FILE`, which
  writes the window to a BMP with Slint's `take_snapshot` and quits.

**Verified** with `cargo build --release` (no warnings) and snapshots on this PC:

* RTX 3080 Ti, 11.8 GB, 127.9 GB RAM, Windows 11 25H2 (build 26200);
* feature level 12_2, shader model 6.8 (Windows's runtime), DXR 1.2;
* tier 2, ray traced, which matches the game's log;
* the About screen, High Contrast, and step 2.
