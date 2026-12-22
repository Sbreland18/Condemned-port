//! Step 3, Reconstruct: builds the port on this PC from the player's verified copy and this
//! source tree, in the steps of docs/phase0.md and the README (CLAUDE.md §5.6, "One-Click
//! Local Build & Shader Prep"):
//!
//!  1. Pre-flight: the build tools are found (never installed) and the disk has room.
//!  2. Game files: read straight out of the GOD package or disc image (what God2ISO and
//!     extract-xiso do, without the intermediate image) or copied from the folder.
//!  3. XEX: `XexTool -e u -c u`, then the SHA-256 of default_unpacked.xex is checked.
//!  4. XenonRecomp, the recompiler, is built from its submodule.
//!  5. The PowerPC code is recompiled to C++ (shaders are translated by XenosRecomp inside
//!     the game, at run time).
//!  6. The port is configured with CMake, pointed at this build's data and generated code.
//!  7. The port is compiled (Ninja's [n/m] gives the progress).
//!  8. Shader prep: `Condemned --prebuild-shaders` fills the shader cache.
//!
//! Every step writes to one log in `<data>\logs`. A step whose result is already there is
//! skipped, so a cancelled or failed build resumes where it stopped.

use crate::evidence::{Candidate, Kind, Partition};
use crate::modules::{self, MODULES};
use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::fs::{self, File};
use std::io::{self, BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

/// SHA-256 of default_unpacked.xex (docs/phase0.md).
pub const UNPACKED_XEX_SHA256: &str = "82339F91B1708C2502639699C057EEB8A3AB3F167E5BC6BC720FC3E707D435F2";

pub const STEPS: [&str; 8] = [
    "Pre-flight checks",
    "Game files",
    "Unpack default.xex",
    "Build XenonRecomp",
    "Recompile the PowerPC code",
    "Configure the port",
    "Compile the port",
    "Shader prep",
];
/// Rough share of the whole build each step takes, for the overall bar.
const WEIGHTS: [f32; 8] = [1.0, 4.0, 1.0, 4.0, 8.0, 6.0, 70.0, 6.0];

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum StepState {
    Running,
    Done,
    Skipped,
    Failed,
}

/// What the pipeline reports to whoever shows it.
pub trait Report: Send {
    fn step(&mut self, index: usize, state: StepState, note: &str);
    fn progress(&mut self, index: usize, fraction: f32);
    fn line(&mut self, text: &str);
}

pub fn overall(step: usize, fraction: f32) -> f32 {
    let total: f32 = WEIGHTS.iter().sum();
    let before: f32 = WEIGHTS[..step].iter().sum();
    (before + WEIGHTS[step] * fraction.clamp(0.0, 1.0)) / total
}

pub struct Paths {
    /// The port's source tree (a checkout of this repository, with its submodules).
    pub source: PathBuf,
    /// This build's folder: `<data>\builds\current`.
    pub work: PathBuf,
    /// The profile whose config and save folders the shader prep uses.
    pub profile: PathBuf,
    pub logs: PathBuf,
    /// The launcher's data folder, when `source` is its own clone (`<data>\source`). Then
    /// Reconstruct gets the clone itself if it is missing, and fetches the pinned SDKs and
    /// XexTool. None for a source tree the launcher does not own, which it never changes.
    pub fetch: Option<PathBuf>,
}

impl Paths {
    pub fn data(&self) -> PathBuf {
        self.work.join("data")
    }
    pub fn game_dir(&self) -> PathBuf {
        self.data().join("extracted")
    }
    pub fn xex(&self) -> PathBuf {
        self.data().join("default_unpacked.xex")
    }
    pub fn recomp(&self) -> PathBuf {
        self.work.join("recomp")
    }
    pub fn port(&self) -> PathBuf {
        self.work.join("port")
    }
    pub fn game_exe(&self) -> PathBuf {
        self.port().join("runtime").join(format!("Condemned{}", std::env::consts::EXE_SUFFIX))
    }
    pub fn xenonrecomp_exe(&self) -> PathBuf {
        self.work.join("xenonrecomp").join("XenonRecomp").join(format!("XenonRecomp{}", std::env::consts::EXE_SUFFIX))
    }
    pub fn xextool(&self) -> PathBuf {
        self.source.join("tools").join("xextool").join("XexTool-windows-x64").join("XexTool.exe")
    }
    /// Whether a finished build is here.
    pub fn built(&self) -> bool {
        self.game_exe().is_file() && self.work.join("build.ok").is_file()
    }
}

/// The build tools, as found.
#[derive(Default, Debug)]
pub struct Tools {
    pub env: HashMap<String, String>,
    pub cmake: Option<PathBuf>,
    pub ninja: Option<PathBuf>,
    pub clang_cl: Option<PathBuf>,
    pub vcvars: Option<PathBuf>,
    pub python: Option<PathBuf>,
    pub problems: Vec<String>,
    pub warnings: Vec<String>,
}

fn find_on_path(env: &HashMap<String, String>, exe: &str) -> Option<PathBuf> {
    let path = env.iter().find(|(k, _)| k.eq_ignore_ascii_case("PATH")).map(|(_, v)| v.clone())?;
    std::env::split_paths(&path).map(|d| d.join(exe)).find(|p| p.is_file())
}

/// Finds Visual Studio's C++ tools (vswhere), takes their environment (vcvars64), and looks
/// for LLVM's clang-cl, CMake, Ninja and Python. Nothing is installed.
pub fn find_tools(source: &Path) -> Tools {
    let mut tools = Tools::default();
    if !cfg!(windows) {
        // XexTool (step 3) and the port's recompiled build are Windows-only so far; the Linux
        // launcher manages profiles and mods and launches a build (docs/phase7-launcher.md).
        tools.problems.push("the one-click build runs on Windows for now (XexTool is Windows-only)".into());
        tools.env = std::env::vars().collect();
        return tools;
    }
    let vswhere = PathBuf::from(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe");
    let install = Command::new(&vswhere)
        .args(["-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"])
        .output()
        .ok()
        .and_then(|o| String::from_utf8(o.stdout).ok())
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());
    let vcvars = install.map(|i| PathBuf::from(i).join(r"VC\Auxiliary\Build\vcvars64.bat")).filter(|p| p.is_file());
    match &vcvars {
        Some(v) => {
            // `set` after vcvars64: the environment MSVC's tools need (cl, link, the Windows SDK).
            // raw_arg: cmd.exe needs the quotes as written, not escaped the C runtime's way.
            let mut c = Command::new("cmd");
            #[cfg(windows)]
            {
                use std::os::windows::process::CommandExt;
                c.raw_arg(format!("/d /c \"call \"{}\" >nul && set\"", v.display()));
            }
            let out = c.output();
            if let Ok(out) = out {
                for line in String::from_utf8_lossy(&out.stdout).lines() {
                    if let Some((k, v)) = line.split_once('=') {
                        tools.env.insert(k.to_string(), v.to_string());
                    }
                }
            }
            if tools.env.is_empty() {
                tools.problems.push(format!("{} did not run", v.display()));
            }
        }
        None => tools.problems.push(
            "Visual Studio's C++ build tools (\"Desktop development with C++\", with a Windows SDK) were not found: install Visual Studio Build Tools 2022".into(),
        ),
    }
    tools.vcvars = vcvars;
    if tools.env.is_empty() {
        tools.env = std::env::vars().collect();
    }
    // LLVM first on PATH, as the README's build does.
    let llvm = PathBuf::from(r"C:\Program Files\LLVM\bin");
    if llvm.join("clang-cl.exe").is_file() {
        let key = tools.env.keys().find(|k| k.eq_ignore_ascii_case("PATH")).cloned().unwrap_or_else(|| "PATH".into());
        let old = tools.env.get(&key).cloned().unwrap_or_default();
        tools.env.insert(key, format!("{};{old}", llvm.display()));
    }
    tools.clang_cl = find_on_path(&tools.env, "clang-cl.exe");
    tools.cmake = find_on_path(&tools.env, "cmake.exe");
    tools.ninja = find_on_path(&tools.env, "ninja.exe");
    tools.python = find_on_path(&tools.env, "py.exe").or_else(|| find_on_path(&tools.env, "python.exe"));
    if tools.clang_cl.is_none() {
        tools.problems.push("LLVM's clang-cl (18 or newer) was not found: install LLVM for Windows".into());
    }
    if tools.cmake.is_none() {
        tools.problems.push("CMake (3.20 or newer) was not found".into());
    }
    if tools.ninja.is_none() {
        tools.problems.push("Ninja was not found".into());
    }
    if tools.python.is_none() {
        tools.warnings.push("Python 3 was not found: the PC Settings page will be missing from the game's menu".into());
    }
    for sub in ["tools/XenonRecomp/CMakeLists.txt", "tools/XenosRecomp/CMakeLists.txt", "runtime/thirdparty/SDL/CMakeLists.txt", "runtime/thirdparty/zlib/CMakeLists.txt", "runtime/thirdparty/imgui/imgui.h"] {
        if !source.join(sub).is_file() {
            tools.problems.push(format!("the source tree has no {sub}: its submodules are missing (git submodule update --init --recursive)"));
        }
    }
    if !source.join("tools").join("config.toml").is_file() {
        tools.problems.push(format!("{} is not the port's source tree (no tools\\config.toml)", source.display()));
    }
    tools
}

struct Runner<'a> {
    report: &'a mut dyn Report,
    log: File,
    cancel: Arc<AtomicBool>,
    child: Arc<Mutex<Option<Child>>>,
}

impl Runner<'_> {
    fn line(&mut self, text: &str) {
        let _ = writeln!(self.log, "{text}");
        self.report.line(text);
    }

    fn cancelled(&self) -> bool {
        self.cancel.load(Ordering::Relaxed)
    }

    /// Runs a command, logging every line. `parse` turns a line into the step's progress.
    fn run(&mut self, step: usize, cmd: &mut Command, parse: &dyn Fn(&str) -> Option<f32>) -> io::Result<()> {
        self.line(&format!("> {:?}", cmd));
        let mut child = cmd.stdout(Stdio::piped()).stderr(Stdio::piped()).stdin(Stdio::null()).spawn()?;
        let (tx, rx) = std::sync::mpsc::channel::<String>();
        let mut readers = Vec::new();
        for pipe in [child.stdout.take().map(|p| Box::new(p) as Box<dyn io::Read + Send>), child.stderr.take().map(|p| Box::new(p) as Box<dyn io::Read + Send>)].into_iter().flatten() {
            let tx = tx.clone();
            readers.push(std::thread::spawn(move || {
                for line in BufReader::new(pipe).split(b'\n').map_while(Result::ok) {
                    let _ = tx.send(String::from_utf8_lossy(&line).trim_end().to_string());
                }
            }));
        }
        drop(tx);
        *self.child.lock().unwrap() = Some(child);
        for line in rx {
            if let Some(f) = parse(&line) {
                self.report.progress(step, f);
            }
            self.line(&line);
        }
        for r in readers {
            let _ = r.join();
        }
        let status = self.child.lock().unwrap().take().map(|mut c| c.wait()).transpose()?;
        if self.cancelled() {
            return Err(io::Error::other("cancelled"));
        }
        match status {
            Some(s) if s.success() => Ok(()),
            Some(s) => Err(io::Error::other(format!("exited with {s}"))),
            None => Err(io::Error::other("the process was stopped")),
        }
    }
}

/// Ninja's "[12/345] ..." lines.
fn ninja_progress(line: &str) -> Option<f32> {
    let rest = line.strip_prefix('[')?;
    let (pair, _) = rest.split_once(']')?;
    let (n, m) = pair.split_once('/')?;
    let (n, m) = (n.trim().parse::<f32>().ok()?, m.trim().parse::<f32>().ok()?);
    (m > 0.0).then(|| n / m)
}

/// The game's "Shader prebuild progress: N of M" lines.
fn prebuild_progress(line: &str) -> Option<f32> {
    let at = line.find("Shader prebuild progress: ")?;
    let rest = &line[at + 26..];
    let (n, m) = rest.split_once(" of ")?;
    let (n, m) = (n.trim().parse::<f32>().ok()?, m.trim().parse::<f32>().ok()?);
    (m > 0.0).then(|| n / m)
}

fn hex(digest: &[u8]) -> String {
    digest.iter().map(|b| format!("{b:02X}")).collect()
}

fn sha256_file(path: &Path) -> io::Result<String> {
    let mut f = File::open(path)?;
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let n = io::Read::read(&mut f, &mut buf)?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
    }
    Ok(hex(&h.finalize()))
}

fn extract(r: &mut Runner, paths: &Paths, copy: &Candidate) -> io::Result<bool> {
    let dest = paths.game_dir();
    fs::create_dir_all(&dest)?;
    let total = crate::manifest::total_size();
    let mut done = 0u64;
    let mut wrote = false;
    let out_path = |rel: &str| -> io::Result<PathBuf> {
        // Paths come from the manifest only, so nothing can land outside `dest`.
        let p = dest.join(rel.replace('/', "\\"));
        if let Some(parent) = p.parent() {
            fs::create_dir_all(parent)?;
        }
        Ok(p)
    };
    let mut partition = match copy.kind {
        Kind::Folder => None,
        _ => Some(Partition::open(copy)?),
    };
    let entries = match &mut partition {
        Some(p) => p.entries()?,
        None => Vec::new(),
    };
    for want in crate::manifest::FILES.iter() {
        let target = out_path(want.path)?;
        if target.metadata().is_ok_and(|m| m.len() == want.size) {
            done += want.size;
            continue;
        }
        r.line(&format!("writing {}", want.path));
        wrote = true;
        let tmp = target.with_extension("partial");
        {
            let mut out = io::BufWriter::new(File::create(&tmp)?);
            match &mut partition {
                Some(p) => {
                    let entry = entries
                        .iter()
                        .find(|e| e.path.eq_ignore_ascii_case(want.path))
                        .ok_or_else(|| io::Error::other(format!("{} is not in the copy", want.path)))?;
                    let mut error = None;
                    let cancel = r.cancel.clone();
                    let ok = p.read_file(entry, |bytes| {
                        if let Err(e) = out.write_all(bytes) {
                            error = Some(e);
                            return false;
                        }
                        done += bytes.len() as u64;
                        r.report.progress(1, done as f32 / total as f32);
                        !cancel.load(Ordering::Relaxed)
                    })?;
                    if let Some(e) = error {
                        return Err(e);
                    }
                    if !ok {
                        return Err(io::Error::other("cancelled"));
                    }
                }
                None => {
                    let mut src = File::open(copy.path.join(want.path))?;
                    io::copy(&mut src, &mut out)?;
                    done += want.size;
                    r.report.progress(1, done as f32 / total as f32);
                }
            }
            out.flush()?;
        }
        fs::rename(&tmp, &target)?;
    }
    Ok(wrote)
}

/// tools\config.toml for this build, in the build folder. XenonRecomp joins every path in it
/// to the config's own folder as text (directoryPath + path), so the paths must be relative to
/// it: the switch tables are copied in beside it, and the xex and the output are inside it.
fn write_recomp_config(paths: &Paths) -> io::Result<PathBuf> {
    let text = fs::read_to_string(paths.source.join("tools").join("config.toml"))?;
    fs::copy(paths.source.join("tools").join("switch_tables.toml"), paths.work.join("switch_tables.toml"))?;
    let mut out = String::new();
    for line in text.lines() {
        let key = line.split('=').next().unwrap_or("").trim();
        let line = match key {
            "file_path" => "file_path = \"data/default_unpacked.xex\"".to_string(),
            "out_directory_path" => "out_directory_path = \"recomp.new\"".to_string(),
            "switch_table_file_path" => "switch_table_file_path = \"switch_tables.toml\"".to_string(),
            _ => line.to_string(),
        };
        out.push_str(&line);
        out.push('\n');
    }
    let config = paths.work.join("config.toml");
    fs::write(&config, out)?;
    Ok(config)
}

fn same_path(a: &Path, b: &Path) -> bool {
    match (fs::canonicalize(a), fs::canonicalize(b)) {
        (Ok(a), Ok(b)) => a == b,
        _ => false,
    }
}

/// Whether CMake would refuse to configure `dir` for `source`: its cache was made for another
/// source folder (an older launcher built from a checkout), or in another place (a portable
/// launcher's folder was moved).
fn stale_cmake_dir(dir: &Path, source: &Path) -> bool {
    let Ok(cache) = fs::read(dir.join("CMakeCache.txt")) else { return false };
    let cache = String::from_utf8_lossy(&cache);
    let value = |key: &str| cache.lines().find_map(|l| l.strip_prefix(key)?.strip_prefix(":INTERNAL=")).map(|v| PathBuf::from(v.trim()));
    let is = |key: &str, want: &Path| value(key).is_none_or(|v| same_path(&v, want));
    !(is("CMAKE_HOME_DIRECTORY", source) && is("CMAKE_CACHEFILE_DIR", dir))
}

/// Takes a build folder CMake would refuse out of the way, so the step makes a new one. The
/// rename comes first: it moves everything or nothing, so a file in use (the game is running)
/// leaves the folder whole.
fn clear_if_stale(r: &mut Runner, dir: &Path, source: &Path) -> io::Result<()> {
    if !stale_cmake_dir(dir, source) {
        return Ok(());
    }
    r.line(&format!("{} was made for another source folder; building it again", dir.display()));
    let old = dir.with_extension("stale");
    if old.exists() {
        fs::remove_dir_all(&old)?;
    }
    fs::rename(dir, &old).map_err(|e| io::Error::other(format!("the old build folder is in use ({e}); close the game and try again")))?;
    if let Err(e) = fs::remove_dir_all(&old) {
        r.line(&format!("warning: {} was not removed: {e}", old.display()));
    }
    Ok(())
}

/// Clears a stale port folder, first keeping what the player chose in it: their DLSS 5 files
/// and which upscaler modules are off. `restore_choices` puts them back after the build, also
/// when that build is a later try.
fn clear_stale_port(r: &mut Runner, paths: &Paths) -> io::Result<()> {
    if !stale_cmake_dir(&paths.port(), &paths.source) {
        return Ok(());
    }
    let game = paths.port().join("runtime");
    if paths.game_exe().is_file() {
        let off: Vec<&str> =
            MODULES.iter().filter(|m| modules::available(&paths.work, m) && !modules::present(&game, m)).map(|m| m.id).collect();
        fs::write(paths.work.join("modules.off"), off.join("\n"))?;
    }
    if modules::dlss5_count(&game) > 0 {
        // The whole folder: it may hold more than the .dll files.
        modules::clear_dlss5(&paths.work)?;
        fs::rename(modules::dlss5_dir(&game), modules::dlss5_dir(&paths.work))?;
    }
    clear_if_stale(r, &paths.port(), &paths.source)
}

fn restore_choices(paths: &Paths) -> io::Result<()> {
    let game = paths.port().join("runtime");
    let list = paths.work.join("modules.off");
    if let Ok(off) = fs::read_to_string(&list) {
        for m in MODULES.iter().filter(|m| off.lines().any(|id| id == m.id)) {
            modules::set(&game, &paths.work, m, false)?;
        }
        fs::remove_file(&list)?;
    }
    if modules::dlss5_count(&paths.work) > 0 && modules::dlss5_count(&game) == 0 {
        modules::clear_dlss5(&game)?;
        fs::rename(modules::dlss5_dir(&paths.work), modules::dlss5_dir(&game))?;
    }
    Ok(())
}

fn ppc_context(paths: &Paths) -> PathBuf {
    paths.source.join("tools").join("XenonRecomp").join("XenonUtils").join("ppc_context.h")
}

/// What the recompiled code is made from. File times can't tell: a new clone's files are newer
/// or older than the output whatever is in them.
fn recomp_inputs(paths: &Paths) -> io::Result<String> {
    let tools = paths.source.join("tools");
    let mut out = String::new();
    for file in [paths.xenonrecomp_exe(), tools.join("config.toml"), tools.join("switch_tables.toml"), ppc_context(paths), paths.xex()] {
        out.push_str(&sha256_file(&file)?);
        out.push('\n');
    }
    Ok(out)
}

/// Makes `to` hold exactly the files of `from` (flat folders), leaving files that are already
/// the same untouched, so the compile step only redoes what changed. Returns how many changed.
fn sync_dir(from: &Path, to: &Path) -> io::Result<usize> {
    fs::create_dir_all(to)?;
    let mut changed = 0;
    for entry in fs::read_dir(to)? {
        let entry = entry?;
        if entry.path().is_file() && !from.join(entry.file_name()).is_file() {
            fs::remove_file(entry.path())?;
            changed += 1;
        }
    }
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        let target = to.join(entry.file_name());
        if !target.is_file() || fs::read(entry.path())? != fs::read(&target)? {
            fs::copy(entry.path(), &target)?;
            changed += 1;
        }
    }
    Ok(changed)
}

/// Pre-flight, for the launcher's own clone: clones it if it is missing (on Stable, at the newest
/// release tag, with its submodules) or moves an older one up to that tag, then runs tools/fetch_sdks.py, which fetches the pinned SDKs
/// and XexTool and keeps what is already there and good. So a first Reconstruct needs no Get
/// source.
fn own_source(r: &mut Runner, root: &Path, source: &Path) -> io::Result<()> {
    let remote = crate::updates::remote(root);
    if !source.exists() {
        r.line(&format!("getting the source: cloning {remote} with its submodules into {} (a few minutes)", source.display()));
        r.report.progress(0, 0.05);
        let out = crate::updates::get_source(root, &remote).map_err(io::Error::other)?;
        for line in out.lines() {
            r.line(line);
        }
    } else if !source.join(".git").exists() {
        return Err(io::Error::other(format!("{} is not a git clone (an interrupted download?); delete it and press Reconstruct again", source.display())));
    } else {
        // An older release's clone would build the old game (and lacks this release's fetches).
        match crate::updates::move_to_release(root, source) {
            Ok(Some(tag)) => r.line(&format!("source moved to {tag}, the newest release")),
            Ok(None) => {}
            Err(e) => r.line(&format!("warning: the source was not updated to the newest release, building it as it is: {e}")),
        }
    }
    r.report.progress(0, 0.5);
    r.line("fetching the pinned SDKs and XexTool (tools/fetch_sdks.py; what is there is kept)");
    let out = crate::updates::fetch_sdks(source).map_err(io::Error::other)?;
    for line in out.lines().filter(|l| !l.trim_start().starts_with("ok ")) {
        r.line(line);
    }
    Ok(())
}

/// Runs the whole pipeline. Returns the log's path; Err holds the failing step and why.
pub fn build(paths: &Paths, copy: &Candidate, report: &mut dyn Report, cancel: Arc<AtomicBool>, child: Arc<Mutex<Option<Child>>>) -> Result<PathBuf, (usize, String)> {
    fs::create_dir_all(&paths.work).map_err(|e| (0, e.to_string()))?;
    fs::create_dir_all(&paths.logs).map_err(|e| (0, e.to_string()))?;
    let stamp = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs());
    let log_path = paths.logs.join(format!("build-{stamp}.log"));
    let log = File::create(&log_path).map_err(|e| (0, e.to_string()))?;
    let _ = fs::remove_file(paths.work.join("build.ok"));
    let mut r = Runner { report, log, cancel, child };
    r.line(&format!("Condemned launcher build: source {}, copy {} ({})", paths.source.display(), copy.path.display(), copy.kind.name()));

    macro_rules! step {
        ($i:expr, $body:expr) => {{
            if r.cancelled() {
                return Err(($i, "cancelled".into()));
            }
            r.report.step($i, StepState::Running, "");
            r.line(&format!("== {}", STEPS[$i]));
            let result: io::Result<Option<String>> = $body;
            match result {
                Ok(Some(skip)) => r.report.step($i, StepState::Skipped, &skip),
                Ok(None) => {
                    r.report.progress($i, 1.0);
                    r.report.step($i, StepState::Done, "")
                }
                Err(e) => {
                    let why = e.to_string();
                    r.line(&format!("FAILED: {why}"));
                    r.report.step($i, StepState::Failed, &why);
                    return Err(($i, why));
                }
            }
        }};
    }

    let mut found: Option<Tools> = None;
    step!(0, (|| -> io::Result<Option<String>> {
        if let Some(root) = &paths.fetch {
            own_source(&mut r, root, &paths.source)?;
        }
        let tools = found.insert(find_tools(&paths.source));
        for w in &tools.warnings {
            r.line(&format!("warning: {w}"));
        }
        // CMake keeps object paths under 250 characters; a deep build folder runs out of room
        // (seen at 150 characters: XenonRecomp's xxHash objects).
        let depth = paths.work.as_os_str().len();
        if depth > 110 {
            tools.problems.push(format!(
                "the build folder's path is {depth} characters long ({}); keep it under 110 (install, or put the portable launcher in a shorter folder)",
                paths.work.display()
            ));
        }
        if !paths.xextool().is_file() {
            tools.problems.push(format!("XexTool was not found at {}", paths.xextool().display()));
        }
        let free = crate::diag::free_space(&paths.work).unwrap_or(u64::MAX);
        if free < crate::step2::BUILD_SPACE / 2 && !paths.port().is_dir() {
            tools.problems.push(format!("only {} GB free on the build drive", free >> 30));
        }
        if tools.problems.is_empty() { Ok(None) } else { Err(io::Error::other(tools.problems.join("; "))) }
    })());
    let tools = found.unwrap_or_else(|| find_tools(&paths.source));
    let env = tools.env.clone();
    let cmake = tools.cmake.clone().unwrap_or_default();
    let cmd = |exe: &Path| {
        let mut c = Command::new(exe);
        c.env_clear().envs(&env);
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            c.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
        }
        c
    };

    step!(1, extract(&mut r, paths, copy).map(|wrote| (!wrote).then(|| "already there".to_string())));

    step!(2, {
        if paths.xex().is_file() && sha256_file(&paths.xex()).ok().as_deref() == Some(UNPACKED_XEX_SHA256) {
            Ok(Some("already there".into()))
        } else {
            let xex_in = paths.game_dir().join("default.xex");
            r.run(2, cmd(&paths.xextool()).args(["-e", "u", "-c", "u", "-o"]).arg(paths.xex()).arg(&xex_in), &|_| None)
                .and_then(|_| sha256_file(&paths.xex()))
                .and_then(|h| if h == UNPACKED_XEX_SHA256 { Ok(None) } else { Err(io::Error::other(format!("default_unpacked.xex has SHA-256 {h}, not phase0's"))) })
        }
    });

    step!(3, {
        // Always run: Ninja does nothing when the recompiler is up to date, and an update that
        // changes the recompiler is not missed.
        let dir = paths.work.join("xenonrecomp");
        let source = paths.source.join("tools").join("XenonRecomp");
        clear_if_stale(&mut r, &dir, &source)
            .and_then(|_| {
                r.run(
                    3,
                    cmd(&cmake)
                        .arg("-S")
                        .arg(&source)
                        .arg("-B")
                        .arg(&dir)
                        .args(["-G", "Ninja", "-DCMAKE_C_COMPILER=clang-cl", "-DCMAKE_CXX_COMPILER=clang-cl", "-DCMAKE_BUILD_TYPE=Release"]),
                    &|_| None,
                )
            })
            .and_then(|_| r.run(3, cmd(&cmake).arg("--build").arg(&dir).args(["--target", "XenonRecomp"]), &ninja_progress))
            .map(|_| None)
    });

    step!(4, {
        let stamp = paths.work.join("recomp.inputs");
        recomp_inputs(paths).and_then(|inputs| {
            if paths.recomp().join("ppc_func_mapping.cpp").is_file() && fs::read_to_string(&stamp).ok().as_deref() == Some(inputs.as_str()) {
                return Ok(Some("already recompiled".into()));
            }
            // Written beside the current code and then synced into it.
            let new = paths.work.join("recomp.new");
            let _ = fs::remove_dir_all(&new);
            fs::create_dir_all(&new)?;
            let config = write_recomp_config(paths)?;
            r.run(4, cmd(&paths.xenonrecomp_exe()).arg(&config).arg(ppc_context(paths)).current_dir(paths.source.join("tools")), &|_| None)?;
            if !new.join("ppc_func_mapping.cpp").is_file() {
                return Err(io::Error::other("XenonRecomp wrote no ppc_func_mapping.cpp"));
            }
            let changed = sync_dir(&new, &paths.recomp())?;
            r.line(&format!("{changed} recompiled files changed"));
            fs::remove_dir_all(&new)?;
            fs::write(&stamp, inputs)?;
            Ok(None)
        })
    });

    step!(5, {
        let slash = |p: &Path| p.display().to_string().replace('\\', "/");
        clear_stale_port(&mut r, paths).and_then(|_| r.run(
            5,
            cmd(&cmake).arg("-S").arg(&paths.source).arg("-B").arg(paths.port()).args([
                "-G",
                "Ninja",
                "-DCMAKE_C_COMPILER=clang-cl",
                "-DCMAKE_CXX_COMPILER=clang-cl",
                "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
                &format!("-DCONDEMNED_DATA_DIR={}", slash(&paths.data())),
                &format!("-DCONDEMNED_RECOMP_DIR={}", slash(&paths.recomp())),
            ]),
            &|_| None,
        ))
        .map(|_| None)
    });

    step!(6, r.run(6, cmd(&cmake).arg("--build").arg(paths.port()), &ninja_progress).map(|_| None));

    step!(7, {
        fs::create_dir_all(paths.profile.join("config")).and_then(|_| fs::create_dir_all(paths.profile.join("saves"))).and_then(|_| {
            r.run(
                7,
                cmd(&paths.game_exe())
                    .arg(paths.xex())
                    .arg("--game-dir")
                    .arg(paths.game_dir())
                    .arg("--config-dir")
                    .arg(paths.profile.join("config"))
                    .arg("--save-dir")
                    .arg(paths.profile.join("saves"))
                    .args(["--mute", "--prebuild-shaders"])
                    .current_dir(paths.port().join("runtime")),
                &prebuild_progress,
            )
            .map(|_| None)
        })
    });

    // The upscaler modules' files, kept so the Tools page can take them away and put them back.
    if let Err(e) = modules::capture(&paths.port().join("runtime"), &paths.work).and_then(|_| restore_choices(paths)) {
        r.line(&format!("warning: modules not kept: {e}"));
    }
    let _ = fs::write(paths.work.join("build.ok"), format!("source = {}\ncopy = {}\nfinished = {stamp}\n", paths.source.display(), copy.path.display()));
    r.line("Build finished.");
    Ok(log_path)
}

/// The build's own mods folder (the PC Settings menu package).
pub fn built_mods(paths: &Paths) -> PathBuf {
    paths.port().join("runtime").join("mods")
}

/// Starts the game with a profile's folders (setup::game_args), logging to `log`. The caller
/// assembles the profile's active-mods folder first (mods::assemble).
pub fn launch(paths: &Paths, profile_args: &[String], log: &Path) -> io::Result<Child> {
    Command::new(paths.game_exe())
        .arg(paths.xex())
        .arg("--game-dir")
        .arg(paths.game_dir())
        .args(profile_args)
        .arg("--log")
        .arg(log)
        .current_dir(paths.port().join("runtime"))
        .spawn()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn progress_lines() {
        assert_eq!(ninja_progress("[12/48] Building CXX object x.obj"), Some(0.25));
        assert_eq!(ninja_progress("[not a count]"), None);
        assert_eq!(ninja_progress("-- Configuring done"), None);
        assert_eq!(prebuild_progress("[   3.2238] [GPU   ] INFO  Shader prebuild progress: 106 of 424"), Some(0.25));
        assert_eq!(prebuild_progress("Shader prebuild: 108 pixel shaders"), None);
    }

    #[test]
    fn hashes_are_whole() {
        // docs/phase0.md, default_unpacked.xex
        assert_eq!(UNPACKED_XEX_SHA256.len(), 64);
        assert!(UNPACKED_XEX_SHA256.starts_with("82339F91B1708C25026396"));
        for f in crate::manifest::FILES.iter() {
            assert_eq!(f.sha256.len(), 64, "{}", f.path);
        }
    }

    #[test]
    fn overall_share() {
        assert_eq!(overall(0, 0.0), 0.0);
        assert!((overall(7, 1.0) - 1.0).abs() < 1e-6);
        assert!(overall(6, 0.5) > overall(5, 1.0));
    }

    #[test]
    fn recomp_config_gets_absolute_paths() {
        let source = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("..");
        let work = std::env::temp_dir().join("condemned_launcher_pipeline_config");
        let _ = fs::remove_dir_all(&work);
        fs::create_dir_all(&work).unwrap();
        let paths = Paths { source: source.clone(), work: work.clone(), profile: work.join("p"), logs: work.join("logs"), fetch: None };
        let config = write_recomp_config(&paths).unwrap();
        let text = fs::read_to_string(config).unwrap();
        assert!(text.contains("file_path = \"data/default_unpacked.xex\""));
        assert!(text.contains("out_directory_path = \"recomp.new\""));
        assert!(text.contains("switch_table_file_path = \"switch_tables.toml\""));
        assert!(work.join("switch_tables.toml").is_file());
        assert!(paths.xex().starts_with(&work) && paths.recomp().starts_with(&work), "both inside the config's folder");
        assert!(!text.contains("../source"), "no path into the repository's own source folder");
        // Everything else is kept.
        let original = fs::read_to_string(source.join("tools").join("config.toml")).unwrap();
        assert_eq!(text.lines().count(), original.lines().count());
    }

    struct Quiet;
    impl Report for Quiet {
        fn step(&mut self, _: usize, _: StepState, _: &str) {}
        fn progress(&mut self, _: usize, _: f32) {}
        fn line(&mut self, _: &str) {}
    }

    fn scratch(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(name);
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    /// The v0.1.2 failure: a build made from a checkout, then Reconstruct from another source.
    #[test]
    fn a_build_from_another_source_is_made_again() {
        let root = scratch("condemned_launcher_stale_build");
        let (old, new, work) = (root.join("checkout"), root.join("source"), root.join("work"));
        for dir in [&old, &new, &work] {
            fs::create_dir_all(dir).unwrap();
        }
        let paths = Paths { source: new.clone(), work: work.clone(), profile: root.join("p"), logs: root.join("logs"), fetch: None };
        let game = paths.port().join("runtime");
        let cache = |source: &Path, dir: &Path| {
            let text = format!("CMAKE_CACHEFILE_DIR:INTERNAL={}\nCMAKE_HOME_DIRECTORY:INTERNAL={}\n", dir.display(), source.display());
            fs::write(paths.port().join("CMakeCache.txt"), text.replace('\\', "/")).unwrap();
        };
        // FSR is on, XeSS was turned off, and the player filled the DLSS 5 slot.
        fs::create_dir_all(game.join("dlss5")).unwrap();
        fs::write(paths.game_exe(), b"old").unwrap();
        fs::write(game.join("amd_fidelityfx_dx12.dll"), b"x").unwrap();
        fs::write(game.join("libxess.dll"), b"x").unwrap();
        fs::write(game.join("dlss5").join("weights.bin"), b"mine").unwrap();
        modules::capture(&game, &work).unwrap();
        modules::set(&game, &work, &MODULES[2], false).unwrap();
        fs::create_dir_all(paths.data()).unwrap();
        fs::write(paths.xex(), b"xex").unwrap();

        let mut quiet = Quiet;
        let mut r = Runner { report: &mut quiet, log: File::create(root.join("log")).unwrap(), cancel: Default::default(), child: Default::default() };
        cache(&new, &paths.port());
        clear_stale_port(&mut r, &paths).unwrap();
        assert!(paths.game_exe().is_file(), "a build from this source is kept");

        cache(&new, &root.join("moved"));
        assert!(stale_cmake_dir(&paths.port(), &new), "a moved build folder is stale");

        cache(&old, &paths.port());
        clear_stale_port(&mut r, &paths).unwrap();
        assert!(!paths.port().exists() && !work.join("port.stale").exists());
        assert!(paths.xex().is_file(), "the game files stay");

        // The new build has every module; the player's choices come back.
        fs::create_dir_all(&game).unwrap();
        fs::write(game.join("amd_fidelityfx_dx12.dll"), b"y").unwrap();
        fs::write(game.join("libxess.dll"), b"y").unwrap();
        modules::capture(&game, &work).unwrap();
        restore_choices(&paths).unwrap();
        assert!(modules::present(&game, &MODULES[1]) && !modules::present(&game, &MODULES[2]));
        assert!(modules::available(&work, &MODULES[2]));
        assert_eq!(fs::read(game.join("dlss5").join("weights.bin")).unwrap(), b"mine");
        assert!(!work.join("modules.off").exists() && !work.join("dlss5").exists());
    }

    /// The same with CMake itself, which decides what it refuses.
    #[test]
    fn cmake_takes_the_cleared_folder() {
        let cmake = |source: &Path, dir: &Path| Command::new("cmake").arg("-S").arg(source).arg("-B").arg(dir).output();
        let root = scratch("condemned_launcher_stale_cmake");
        let (old, new, dir) = (root.join("checkout"), root.join("source"), root.join("port"));
        for source in [&old, &new] {
            fs::create_dir_all(source).unwrap();
            fs::write(source.join("CMakeLists.txt"), "cmake_minimum_required(VERSION 3.20)\nproject(t NONE)\n").unwrap();
        }
        match cmake(&old, &dir) {
            Ok(out) => assert!(out.status.success(), "{out:?}"),
            Err(e) => return eprintln!("skipped, no cmake: {e}"),
        }
        assert!(!cmake(&new, &dir).unwrap().status.success(), "CMake refuses another source");
        let mut quiet = Quiet;
        let mut r = Runner { report: &mut quiet, log: File::create(root.join("log")).unwrap(), cancel: Default::default(), child: Default::default() };
        clear_if_stale(&mut r, &dir, &new).unwrap();
        assert!(cmake(&new, &dir).unwrap().status.success());
        assert!(!stale_cmake_dir(&dir, &new), "a second Reconstruct keeps the folder");
    }

    #[test]
    fn sync_touches_only_what_changed() {
        let root = scratch("condemned_launcher_sync");
        let (from, to) = (root.join("new"), root.join("recomp"));
        fs::create_dir_all(&from).unwrap();
        fs::create_dir_all(&to).unwrap();
        for (name, new, old) in [("same", Some("1"), Some("1")), ("changed", Some("2"), Some("1")), ("added", Some("3"), None), ("gone", None, Some("4"))] {
            new.map(|t| fs::write(from.join(name), t).unwrap());
            old.map(|t| fs::write(to.join(name), t).unwrap());
        }
        let before = to.join("same").metadata().unwrap().modified().unwrap();
        assert_eq!(sync_dir(&from, &to).unwrap(), 3);
        assert_eq!(to.join("same").metadata().unwrap().modified().unwrap(), before);
        assert_eq!(fs::read_to_string(to.join("changed")).unwrap(), "2");
        assert!(to.join("added").is_file() && !to.join("gone").exists());
        assert_eq!(sync_dir(&from, &to).unwrap(), 0);
    }

    #[test]
    fn this_pc_has_the_tools() {
        let source = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("..");
        let tools = find_tools(&source);
        eprintln!("{:?} {:?} {:?} {:?} {:?} problems {:?}", tools.vcvars, tools.clang_cl, tools.cmake, tools.ninja, tools.python, tools.problems);
        if std::env::var_os("CONDEMNED_DUMP_DIR").is_some() {
            assert!(tools.problems.is_empty(), "{:?}", tools.problems);
        }
    }
}
