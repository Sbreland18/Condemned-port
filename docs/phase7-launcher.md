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

## M2: Locate Evidence (done)

The reading and checking live in `launcher/src/evidence.rs`. The page's wiring is
`launcher/src/step2.rs`, and the list of files is `launcher/src/manifest.rs`.

**The manifest.** It holds the 27 files of the game partition, each with its path, size and
SHA-256: 3,633,799,676 bytes in all, as docs/phase0.md records, with `default.xex` at
9D2DBD7A... These are facts only; no game data is in the repository.

**Three kinds of copy are read in place.** Nothing is converted, copied or written:

* **GOD package.** `534507D2\00007000\<header>` with `<header>.data\Data0000...`. Its data
  files are read as one image: 0xCC000-byte runs after the first 0x2000 bytes, with every
  0x1000-byte hash block skipped. This is the layout `tools/god2iso.py` writes out. The header's
  sector-offset flag is honoured; it is clear for this package.
* **Disc image (`.iso`).** The GDF game partition is looked for in four places: at the start
  (god2iso's image), or where XGD2, XGD1 and XGD3 discs put it.
* **Extracted folder.** A folder with `default.xex`.

**Finding it.** The search covers Downloads, Desktop and Documents, plus OneDrive's Desktop and
Documents, five levels deep. It runs on a worker thread at start and again on Scan again. It
lists:

* `534507D2` folders;
* `.iso` files of 1 GB or more;
* folders whose `default.xex` has Condemned's size. Another game's extracted folder is left
  out, but Browse accepts anything.

Browse folder / Browse .iso can point at the 534507D2 folder, its `00007000`, the header,
the `.data` folder, an image or a folder.

**The check:**

* `default.xex` comes first. A different game, or a different version, is refused at once.
* Then every file: it must be present, the right size, and have the right SHA-256.
* An amber progress bar shows the file being read, and the check can be cancelled.
* Each file gets its own line, and the result is either "all 27 files match" or how many
  do not.

**Disk space.** The page shows the free space on the build drive
(`%LOCALAPPDATA%\CondemnedLauncher` until M3 sets the folder) against 12 GB. M4 will refine
that figure from a measured build.

**Verified:**

* `cargo test --release` passes 7 tests:
  * the manifest against phase0's totals;
  * GOD runs skip the hash blocks;
  * the GOD layout is found from any of its folders;
  * a small `.iso` is not a game;
  * a wrong `default.xex` is refused at once, and the search leaves out another game's folder;
  * with `CONDEMNED_DUMP_DIR=source`, the owner's GOD package, god2iso's image and the
    extracted folder all pass, at 2.2 to 2.7 s each (the files were in Windows's cache).
* Snapshots: `--verify-path` with the image shows all 27 files matching, and a non-game
  `.iso` is refused with "no Xbox 360 game partition found".
* `cargo build --release` gives no warnings.

M4 will read the game files straight from the GOD package or the image, so there is no ISO
or extract step on disk unless the player wants one.

## M3: install modes and profiles (done)

The logic is in `launcher/src/setup.rs`. The window's part (the choice and the profile
controls) is in `launcher/src/setup_ui.rs`.

**Modes.** The mode follows from where the launcher runs:

* **Installed:** it runs from `%LOCALAPPDATA%\CondemnedLauncher`.
* **Portable:** its folder holds `CondemnedLauncher.portable`.
* **Undecided:** anywhere else. A first start shows "CASE FILE // INSTALLATION" with two
  choices:
  * **Install (recommended)** copies the exe into `%LOCALAPPDATA%\CondemnedLauncher`. It adds
    `Condemned Launcher.lnk` (an `IShellLinkW` shortcut) to the user's own Start Menu
    Programs and Desktop folders, then starts the installed copy. This is per-user only:
    no admin rights, no UAC, no registry.
  * **Run Portable** marks the launcher's folder. Profiles, builds, mods and logs stay
    beside the exe from the next start on.
  * **Not now** keeps the data where Install would put it.

**The data root** holds `profiles\`, `builds\`, `mods\` (the mod library, M5), `logs\` and
`launcher.ini` (the active profile).

**Profiles.** Each profile is `profiles\<name>\` with:

* `config\`: graphics.ini, bindings.ini and audio.ini;
* `saves\`: saves and achievement progress;
* `mods.txt`: its mods, in load order.

The game is started with `--config-dir`, `--save-dir` and `--mods-dir` pointing at that
profile's folders (the launch itself is M4). The sidebar has a profile picker, New profile
and Delete:

* Names may use letters, digits, space, - and _, up to 32 characters.
* Delete asks first. It moves the profile to `trash\`, so nothing is erased, and the last
  profile is kept.

**Not done.** Uninstall, which would remove the shortcuts and folder, is planned for M6.

**Verified:**

* `cargo test --release` passes 10 tests, 3 of them new:
  * modes follow the launcher's folder;
  * Install copies the exe and makes both shortcuts, whose targets are read back through
    `IShellLinkW`, and installing again only refreshes the shortcuts;
  * profiles keep apart: their config, saves and mods arguments differ, a bad name is
    refused, a deleted profile's saves are found in trash, and the last profile stays.
* In scratch folders, with `--local-appdata`, `--shortcut-dir` and `--choose`:
  * the first start shows the choice;
  * Install made the copy, both `.lnk` files and the data tree, and the installed copy
    starts as "Installed";
  * Portable wrote the marker and the tree beside the exe, and the next start is
    "Portable";
  * nothing in the real Start Menu, Desktop or `%LOCALAPPDATA%` was touched.
* `cargo build --release` gives no warnings.

## M4: Reconstruct & Launch (done)

The steps are in `launcher/src/pipeline.rs` and the page's wiring in `launcher/src/step3.rs`.
The game gained `--prebuild-shaders` for the last step (commit b29ee8e).

| # | Step | What it runs | Skipped when |
|---|---|---|---|
| 1 | Pre-flight checks | See below | Never |
| 2 | Game files | The 27 manifest files, read from the GOD package or image with the step 2 reader (no ISO on disk), or copied from the folder, into `builds\current\data\extracted` | Every file is there at its size |
| 3 | Unpack default.xex | `XexTool -e u -c u`, then the SHA-256 of `default_unpacked.xex` against docs/phase0.md | The hash already matches |
| 4 | Build XenonRecomp | CMake + Ninja + clang-cl (Release) on the submodule | Its exe exists |
| 5 | Recompile the PowerPC code | XenonRecomp, with a copy of `tools\config.toml` in the build folder | Its output is newer than the config, the switch tables and the xex |
| 6 | Configure the port | CMake: Ninja, clang-cl, RelWithDebInfo, `-DCONDEMNED_DATA_DIR` and `-DCONDEMNED_RECOMP_DIR` pointing into the build folder | Never (fast) |
| 7 | Compile the port | `cmake --build`; the bar follows Ninja's `[n/m]` | Ninja skips what is up to date |
| 8 | Shader prep | `Condemned --prebuild-shaders` with the profile's folders; the bar follows "Shader prebuild progress: N of M" | The game skips cached shaders |

**Pre-flight checks:**

* It finds Visual Studio's C++ tools with `vswhere` and takes their environment from
  `vcvars64.bat`. LLVM's clang-cl goes first on PATH, as in the README.
* With the launcher's own clone as the source (the default of a packaged launcher), it first
  gets that clone if it is missing (as **Get source** does: on Stable, the newest `v*` tag,
  with submodules) and runs `tools/fetch_sdks.py`, which fetches the pinned SDKs and XexTool
  and keeps what is there. A first Reconstruct needs nothing else (launcher 0.1.2).
* It looks for CMake, Ninja, Python (a warning only: without it the PC Settings page is
  missing), XexTool, the submodules, and `tools\config.toml`.
* It checks the free space on the build drive and the build folder's path length (under 110
  characters).
* Nothing is installed. A missing tool is named.

**Changes to the port's own build:**

* `CONDEMNED_DATA_DIR` and `CONDEMNED_RECOMP_DIR` are now CMake cache settings. Their defaults
  are the repository's own `source\` and `recomp\generated`, so the existing build is
  unchanged.

**Two things found by running it:**

* XenonRecomp joins every path in its config to the config's folder as text
  (`directoryPath + path`), so absolute paths fail.
  * The config copy uses relative paths: `data/default_unpacked.xex`, `recomp` and
    `switch_tables.toml`, which is copied in beside it.
  * The first attempt stopped with 0xC0000409 and printed nothing.
* Deep build folders break the build: at 150 characters, CMake warned that XenonRecomp's
  object paths would pass 250. Pre-flight now refuses paths over 110 characters. The
  installed launcher's folder, `%LOCALAPPDATA%\CondemnedLauncher\builds\current`, is about 60.

**The page:**

* It shows the copy (the one step 2 verified, remembered in `launcher.ini`) and the source
  tree (launcher.ini `Source`; the default is the checkout the launcher was built from).
* The overall bar, then the eight steps, each with a mark, a bar, and its note ("skipped:
  already there", or why it failed).
* The last 14 log lines, and Reconstruct / Rebuild, Cancel (stops the running tool) and
  LAUNCH.
* Launch starts the game with the profile's `--config-dir`, `--save-dir` and `--mods-dir`.
  The profile's `active-mods` folder first gets the build's own mods folder (the PC Settings
  menu package).
* The full log is `<data>\logs\build-<time>.log`.

**Verified** with a full build from the owner's GOD package, in a scratch folder
(`%TEMP%\cm4`, short for the path-length reason above), using `--build-headless`:

* Steps 1 to 3 ran on the first attempts, then stopped at step 3 on a mistyped hash
  constant in the launcher. The check worked: it refused a hash that differed from
  phase0's. The constant is fixed and a test now checks the hash lengths.
* Then the two problems above, and the `\\?\` path prefix that canonicalize adds, which
  broke include searches.
* The final run, from step 4 on: XenonRecomp, recompilation, configure, 983 build steps
  and shader prep, done in 184 s on this PC.
  * Shader prep compiled 412 shaders cold, with the 12 known failures.
  * The build folder is 5.4 GB: game files 3.4, port 1.7, generated code 0.2. The disk
    check now asks for 8 GB.
  * The menu package was built.
* The built game, booted with the scratch profile's folders, presented 600 swaps and exited
  with 0.
* With the DLSS, FSR and XeSS files removed, it booted too. It logged that each was missing
  and drew the scene without an upscaler; this is the M5 module switch.
* From the window (`--verify-path`, then `--start-build`): steps 2 to 5 showed "skipped",
  configure, compile and shader prep ran, and the bars, notes and log tail updated.
* `cargo test --release` passes 15 tests, `cargo build` gives no warnings, and ctest
  passes 14 of 14.

**Not done:**

* The source tree has to be a checkout with its submodules and SDK downloads. M6's update
  channels will fetch it.
* The headless build does not record the copy as checked; only step 2 does.

## M5: Case Tools: modules, mods, Steam, logs (done)

A fourth page, **04 CASE TOOLS** (`launcher/src/tools_ui.rs`):

* **Upscaler modules** (`modules.rs`): checkboxes for DLSS 4.5 / Streamline (with Reflex),
  FSR 4.1 and XeSS 2.
  * At the end of each build, the launcher keeps a copy of each module's runtime files in
    `builds\current\modules\<id>`.
  * Off removes the files from beside the game; on copies them back. The choice is saved
    (launcher.ini `Module_<id>`) and applied again after a rebuild.
  * The game handles a missing runtime itself. M4 showed it boots, logs the missing file and
    draws without that upscaler.
  * The launcher downloads nothing: the files come from the build's pinned SDK downloads.
* **DLSS 5 slot:** "Add my own files..." copies the `.dll` files of a folder the player picks
  into `dlss5` beside the game, the folder runtime/gpu/dlss5_slot.h reads. "Empty" removes
  it. None are supplied.
* **Mods** (`mods.rs`):
  * The library is `<data>\mods\<name>`. A folder or `.zip` dropped on the window, or added
    with the buttons, is copied in.
    * Zip entries that would leave the folder are skipped.
    * A zip with one top folder uses that folder's contents.
  * Checkboxes and ▲/▼ set each profile's `mods.txt` (load order, first wins). Remove moves a
    mod to `<data>\trash`.
  * At launch, the profile's `active-mods` folder is rebuilt: the build's menu package, then
    the mods from last to first, so the first mod's files win. Files are hard links where the
    drive allows, otherwise copies.
* **Add to Steam** (`steam.rs`): adds a non-Steam shortcut named "Condemned" to each
  account's `userdata\<id>\config\shortcuts.vdf`.
  * The shortcut runs the launcher with `--launch`.
  * The file is a binary key-value list; the parser keeps other shortcuts byte for byte.
  * An existing "Condemned" entry is replaced. The old file is kept as
    `shortcuts.vdf.condemned-backup-<time>`.
  * It refuses while Steam is running, because Steam rewrites the list when it exits.
  * `--steam-vdf FILE` points it at another file, for tests.
* **Save All Logs** (`logs.rs`): writes a `.zip` to the Desktop with:
  * `diagnostic.txt`: the hardware diagnostic, profiles, modules and mod order;
  * `<data>\logs`;
  * each profile's graphics, bindings and audio ini and mods.txt;
  * crash dumps beside the game.

  Saves and game files are left out.
* **`--launch`** assembles the profile's mods and starts the game with its folders and a log
  in `<data>\logs\game-<time>.log`, then exits. If nothing is built, it opens the window
  instead. The LAUNCH button does the same.

**Verified:**

* `cargo test --release` passes 20 tests, plus one ignored test run by hand. The new ones:
  * modules on/off;
  * the DLSS 5 slot refuses a folder without `.dll` files;
  * mod add from a folder and a zip, including an escaping entry;
  * load order wins both ways, with the library untouched;
  * shortcuts.vdf round trip, add, replace and new file;
  * the CRC-32 check value;
  * the log bundle has no saves.
* Add to Steam on a **copy** of the owner's real shortcuts.vdf (ignored test `real_copy`):
  it parsed, round-tripped byte for byte, and one shortcut was added. The SHA-256 of the
  original was checked before and after, and it was unchanged. Steam's own file was never
  written.
* The scratch rebuild kept all 14 module files (8 DLSS, 5 FSR, 1 XeSS).
* `--launch` on the scratch build assembled the profile's active-mods and the game mounted
  it ("2 files override the disc"). The menu package was served from it. I then stopped the
  game.
* The Tools page snapshot shows the modules, the slot and the mod list. No warnings.

## M6: updates, download page, uninstall, licences (done)

* **Stable / Nightly** (`launcher/src/updates.rs`, the UPDATES row on Case Tools). Updates
  change the port's *source*, which the launcher then builds. No game or port binaries are
  downloaded.
  * The launcher keeps its own clone in `<data>\source`. **Get source** clones launcher.ini
    `Remote` (default: this repository) with its submodules, runs `tools/fetch_sdks.py` (the
    SDKs and XexTool), and points `Source` at the clone. Reconstruct does the same by itself
    when the clone is missing.
  * **Nightly** is `origin/main`. **Stable** is the highest `v*` tag, in version order, so
    v0.10 comes after v0.2. Until a tag exists, Stable says "no release yet".
  * **Check** fetches, then shows the in-app changelog: the commits between the source and the
    channel's target, newest first.
  * **Update to …** checks the target out with its submodules and fetches the SDKs. Rebuild in
    step 3 then builds it.
  * It refuses if the clone has local changes.
  * A source tree that is not the launcher's own clone, such as a developer checkout, is
    checked but never changed.
  * Git is needed for updates: Git for Windows, or the copy Visual Studio installs.
* **Uninstall** (installed mode only) is a two-press button.
  * It removes the Start Menu and Desktop shortcuts that point at the installed launcher;
    another shortcut with the same name pointing elsewhere is left alone.
  * It removes `builds`, `logs`, `trash` and `source`. Profiles (saves, settings), the mod
    library and launcher.ini go too unless "keep profiles & mods" stays ticked (the default).
  * The exe removes itself a few seconds after the launcher closes.
  * A portable launcher is removed by deleting its folder.
* **Download page** (`launcher/web/index.html`): plain HTML, CSS and a little JavaScript, no
  build step and no web fonts.
  * It uses the case-file theme: charcoal, cyan, amber and rust, with grain and scanlines.
    These turn off with `prefers-reduced-motion`, `prefers-contrast` or the page's own
    toggle.
  * The "Bring your own copy. No game files included." notice.
  * A Stable / Nightly toggle and OS-aware buttons. Windows gets the `.exe`. The Linux
    `.AppImage` button is shown disabled: v0.1.0 has no Linux build. The site is the `gh-pages` branch.
  * The channel's `SHA256SUMS`, with how to check the file in PowerShell or sha256sum.
  * Guidance on SmartScreen, antivirus and unsigned files, the three intake steps, and a
    "Made with Slint" text badge.
  * Downloads point at GitHub Releases: `releases/latest/download/` for Stable, and a rolling
    `nightly` tag.
* **Packaging** (`launcher/tools/package.py`, standard library only) writes
  `launcher/dist/<channel>/`, which is git-ignored:
  * the exe;
  * `THIRD-PARTY-LICENSES.txt`;
  * `CHANGELOG.txt`;
  * `SHA256SUMS`;
  * a copy of the page, with the sums beside it.

  The licence file lists every crate compiled into the exe (318; build-only crates are left
  out) with its licence, authors and source, followed by the licence and notice files each
  ships.
  * 31 crates ship no licence file. For them the standard texts of what they declare are
    appended: MIT and Apache-2.0 (as shipped by adler2) and BSL-1.0 (as shipped by
    error-code), plus a pointer to Slint's Royalty-free 2.0 terms.
  * It publishes nothing. Uploading releases, creating the tags, hosting the page and any
    signing are left to the owner.

**Verified:**

* `cargo test --release` passes 22 tests, plus the ignored `real_copy`. The new ones:
  * channels against a scratch upstream repo: no release yet, version-order tags, changelog
    counts, apply, refusal with local changes, a non-launcher checkout left untouched;
  * uninstall keeping and removing profiles, with a foreign shortcut kept and portable
    refused.
* The update screen, on a scratch clone four commits behind this repository, showed
  "Nightly: 4 new commits" with the four commit subjects and an Update button.
* `package.py` built the nightly folder. The page, served locally from `dist/web`, showed the
  channel toggle. Nightly showed the three checksums, and Stable showed "no release
  published yet".
* No warnings.

**Not exercised end to end:**

* Pressing Uninstall in a real install. Its file work is covered by the test, in scratch
  folders. The exe's self-removal after exit was not run.
* Update's submodule step against GitHub. It would download the submodules.

## Phase 7 wrap-up

| Spec item (§5.6) | Where | State |
|---|---|---|
| Install (per-user, no UAC) / Run Portable, shortcuts | M3 `setup.rs` | Done, tested in scratch folders |
| Profiles: saves, achievements, configs, mod lists | M3 + M5 | Done |
| Auto-scan Downloads/Desktop/Documents; browse to GOD, `.iso`, folder | M2 | Done |
| SHA-256 of the dump, disk space, hardware diagnostic (GPU, VRAM, RAM, DXR, SM) | M1, M2 | Done |
| Opt-in DLSS 4.5 / FSR 4.1 / XeSS 2 modules; DLSS 5 own-files slot | M5 | Done; files come from the build's pinned SDKs |
| One-click build with per-step progress, PSO/shader prep | M4 | Done; full build from the GOD package verified |
| Stable / Nightly with in-app changelog | M6 | Done (source updates); Stable needs a first `v*` tag |
| Mods tab: drag and drop, load order | M5 | Done |
| Add to Steam, Save All Logs | M5 | Done; Steam tested on a copy only |
| Case-file theme, intake steps, Reduced Motion / High Contrast, keyboard and controller | M1 onwards | Done; UI sounds not added |
| Companion page: OS-aware, Stable/Nightly, SHA256SUMS, unsigned guidance, BYO notice | M6 | Done; hosting left to the owner |

**Left for the owner:** pushing; tagging a first `v*` release and uploading
`dist/<channel>` files to GitHub Releases (and a rolling `nightly` release); hosting
`dist/web`; code signing, if wanted.

**Known gaps:**

* No Linux launcher (with Phase 6's Vulkan backend).
* No muteable UI click sounds; I chose not to ship audio assets.
* The launcher does not update its own exe: the page and releases do that.
* Update relies on Git being installed.

## Follow-up: the Condemned icon

The game and the launcher now share one icon, made for the port: an SCU evidence badge.
It is a charcoal tile with a dried-rust border, a sodium-amber "C" that doubles as a case-file
ring, and a forensic-cyan evidence marker in its opening. Larger sizes add scratches, a lens
rim and crosshair, and faint scanlines. It is drawn from geometry in `tools/icon/make_icon.py`
(standard library only). Nothing comes from the game or its publishers' artwork.

* **Files.** `make_icon.py` writes all of these; re-run it after changing the design.
  * `tools/icon/condemned.ico`: 16, 20, 24, 32, 40, 48, 64 and 128 px as classic DIB
    entries, and 256 px as PNG.
  * `condemned-256.png` and `condemned.svg`.
  * `launcher/web/favicon.svg`.
  * `runtime/gpu/window_icon_pixels.inc`: 64×64 RGBA.
* **Game.** `runtime/CMakeLists.txt` adds a one-line `.rc` to `Condemned.exe`. SDL gives its
  window class the exe's first icon, so the window, taskbar and Alt-Tab use it at every size.
  Off Windows (Vulkan/Linux), `Presenter` calls `SDL_SetWindowIcon` with the 64 px pixels.
* **Launcher.**
  * `launcher/build.rs` compiles the same `.ico` with `llvm-rc` (or `rc.exe`) and links it
    into the exe. If neither is found it warns and builds without the icon.
  * The Slint window's `icon` is `condemned-256.png`.
  * The Start Menu, Desktop and Steam shortcuts point at the exe, so they show the icon too.
* **Download page:** `favicon.svg`.

**Verified** (screenshots in the report):

* The icons extracted from both built exes show the badge.
* With the game and the launcher both open, the taskbar shows two badge buttons, and both
  title bars show the badge.
* The SVG renders in a browser.
* Game build clean; ctest passes 14 of 14. The launcher builds with no warnings.

## Follow-up: the launcher's loose ends

* **UI sounds** (`launcher/src/sounds.rs`). There are two short sounds, synthesised at start,
  with no audio files.
  * A relay click: a 3 ms bright-noise burst over a fast-decaying 2.3 kHz ping, 35 ms long.
    It plays for each left-button press, and for A/B/X/Y on a controller.
  * A case-file-drawer thud, 160 ms: a 90 to 55 Hz body with a short rattle. It plays when
    the page changes.
  * Both peak below 0.35 of full scale and fade at their ends.
  * They play from memory through `PlaySoundW`. **UI sounds** in the sidebar turns them off
    (launcher.ini `UiSounds = off`). They are silent outside Windows for now.
* **Uninstall, for real.** On a scratch install (`--local-appdata`, `--shortcut-dir`, then
  `--uninstall MS` from the installed copy):
  * Profiles kept: the shortcuts, builds, logs and source were removed, saves and settings
    stayed, and the exe deleted itself after the launcher closed.
  * `--remove-profiles`: everything went, including the install folder.
  * The first run found a bug: the exe stayed behind. The cleanup was a timed `cmd` started
    with DETACHED_PROCESS, and it never removed the file.
    * It is now a hidden PowerShell that waits for the launcher's process id and then
      deletes the exe.
    * A failure to schedule it is shown to the player, with the folder to delete.
  * Off Windows, the running file is unlinked directly.
* **Update against GitHub, for real** (ignored test `real_remote`, scratch folder, no SDK
  downloads):
  * Get source cloned this repository with all its submodules in 65 s (785 MB).
  * Two commits back, Check found the two newest commits on Nightly. Stable has no `v*` tag
    yet.
  * Update returned to `origin/main`, submodules included, in 3 s.
* **Linux.** The launcher's own code is now OS-aware.
  * Data goes in `$XDG_DATA_HOME` (else `~/.local/share`) in place of `%LOCALAPPDATA%`.
  * Executable names have no `.exe`.
  * Pre-flight says the one-click build runs on Windows for now, because XexTool is
    Windows-only. The Linux launcher manages profiles and mods and launches a build.
  * Shortcut and diagnostic code already had non-Windows halves. The shortcut test runs on
    Windows only.
  * Type-checked here with `cargo check --target x86_64-unknown-linux-gnu --all-targets`: no
    errors or warnings. A stand-in `pkg-config` (`PKG_CONFIG`) let the system-library crates
    configure without linking.
  * The real compile, link and AppImage are for a Linux machine. It needs fontconfig and
    the usual X11/Wayland development packages.
  * No `.desktop` shortcut yet.

## Linux polish (after the first Linux build check)

The coordinator's cloud check of 00b0caa (Ubuntu 24.04) built it with no warnings and
passed the tests. It also found three things that still behaved as on Windows. All three
are now fixed:

* **Install adds an application-menu entry.** Instead of `.lnk` files, Install writes
  `condemned-launcher.desktop` to `$XDG_DATA_HOME/applications` (else
  `~/.local/share/applications`). The entry sets `Exec`, `Path`, `Icon` and
  `StartupWMClass=CondemnedLauncher`. Its icon, `condemned.png`, is written beside the
  installed launcher. Uninstall finds the entry by its `Exec=` target, as it does with the
  Windows shortcuts, and removes the icon too. The install dialog's text names the menu entry
  and says no root is needed.
* **The hardware page checks Vulkan.** It loads `libvulkan.so.1` at run time through `ash`,
  which was already in the lock file through Slint. The rows show:
  * the discrete GPU's name, vendor and device-local memory;
  * its Vulkan version, which the game needs to be 1.3;
  * ray queries (`VK_KHR_ray_query` plus `VK_KHR_acceleration_structure`);
  * RAM from `/proc/meminfo`, and the distribution from `/etc/os-release`.

  The tiers are: Vulkan 1.3 with ray queries is Tier 2 (no upscalers on Linux yet). Without
  ray queries it is Tier 3. CANNOT RUN appears only with no Vulkan 1.3 device.
* **"Error watching for xdg desktop settings"** comes from Slint's winit backend when there is
  no session bus, as under Xvfb as root. It isn't ours and does no harm, so it is left alone.

**AppImage.** `launcher/packaging/linux/make-appimage.sh` builds an AppDir from a release build
(binary, `.desktop` file, icon, `AppRun`). It then runs appimagetool and writes
`dist/CondemnedLauncher-x86_64.AppImage` and its `.sha256`. It does not download appimagetool:
put it on PATH or set `APPIMAGETOOL`.

**Checked here.**
* Windows: builds with no warnings, and tests pass 23 with 3 ignored.
* `cargo check --all-targets` for x86_64-unknown-linux-gnu has no warnings. That includes
  the Linux-only test `desktop_entry_round_trips`, which writes an entry for a path with
  quotes and `$` and reads the same target back.
* The script passes `sh -n`.
* Running the Linux tests and the AppImage needs the cloud Linux machine.
