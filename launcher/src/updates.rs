//! Stable / Nightly update channels (CLAUDE.md §5.6).
//!
//! Updates are to the port's source, which the launcher builds (step 3); no binaries are
//! downloaded. The launcher keeps its own clone in `<data>\source`:
//! * **Nightly** is the remote's `main` branch.
//! * **Stable** is the highest `v*` release tag.
//! The changelog shown is the list of commits between the current source and the channel's
//! target. Update checks the target out (with submodules), fetches the pinned SDKs
//! (tools/fetch_sdks.py), and leaves Rebuild to the player.
//!
//! A source tree that is not the launcher's own clone (a developer's checkout, launcher.ini
//! `Source`) can be checked but is never changed: update it with git.

use std::path::{Path, PathBuf};
use std::process::Command;

pub const DEFAULT_REMOTE: &str = "https://github.com/Sbreland18/Condemned-port.git";

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Channel {
    Stable,
    Nightly,
}

impl Channel {
    pub fn parse(text: &str) -> Channel {
        if text.eq_ignore_ascii_case("nightly") { Channel::Nightly } else { Channel::Stable }
    }
    pub fn name(self) -> &'static str {
        match self {
            Channel::Stable => "Stable",
            Channel::Nightly => "Nightly",
        }
    }
}

pub fn managed_source(root: &Path) -> PathBuf {
    root.join("source")
}

pub fn remote(root: &Path) -> String {
    crate::setup::read_setting(root, "Remote").unwrap_or_else(|| DEFAULT_REMOTE.to_string())
}

#[cfg(windows)]
fn hide(cmd: &mut Command) {
    use std::os::windows::process::CommandExt;
    cmd.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
}
#[cfg(not(windows))]
fn hide(_: &mut Command) {}

/// Runs git in `dir`; Ok(stdout) or Err(stderr).
pub fn git(dir: &Path, args: &[&str]) -> Result<String, String> {
    let mut cmd = Command::new("git");
    cmd.arg("-C").arg(dir).args(args);
    hide(&mut cmd);
    let out = cmd.output().map_err(|e| format!("git could not be started ({e}); updates need Git for Windows"))?;
    if out.status.success() {
        Ok(String::from_utf8_lossy(&out.stdout).trim().to_string())
    } else {
        Err(format!("git {}: {}", args.join(" "), String::from_utf8_lossy(&out.stderr).trim()))
    }
}

#[derive(Debug, Clone)]
pub struct Check {
    /// The source's commit: short hash and subject.
    pub current: String,
    /// The channel's target (tag or branch name) and its commit, if there is one.
    pub target: Option<(String, String)>,
    /// Commits between them, newest first ("hash subject").
    pub changelog: Vec<String>,
}

impl Check {
    pub fn up_to_date(&self) -> bool {
        self.target.is_some() && self.changelog.is_empty()
    }
}

/// Fetches and compares the source with the channel's target.
pub fn check(source: &Path, channel: Channel) -> Result<Check, String> {
    git(source, &["fetch", "--tags", "--force", "--quiet", "origin"])?;
    let current = git(source, &["log", "-1", "--format=%h %s"])?;
    let target = match channel {
        Channel::Nightly => Some("origin/main".to_string()),
        Channel::Stable => newest_release_tag(source)?,
    };
    let Some(target) = target else { return Ok(Check { current, target: None, changelog: Vec::new() }) };
    let hash = git(source, &["rev-parse", "--short", &format!("{target}^{{commit}}")])?;
    let range = format!("HEAD..{target}");
    let log = git(source, &["log", "--format=%h %s", "--max-count=200", &range])?;
    Ok(Check { current, target: Some((target, hash)), changelog: log.lines().map(str::to_string).collect() })
}

/// Whether `source` is the launcher's own clone (the only kind Update changes).
pub fn is_managed(root: &Path, source: &Path) -> bool {
    match (managed_source(root).canonicalize(), source.canonicalize()) {
        (Ok(a), Ok(b)) => a == b,
        _ => false,
    }
}

/// Clones the remote into `<data>\source` with its submodules. Returns git's output.
pub fn get_source(root: &Path, remote: &str) -> Result<String, String> {
    let dest = managed_source(root);
    if dest.join(".git").exists() {
        return Err(format!("{} already exists", dest.display()));
    }
    let dest_text = dest.to_string_lossy().to_string();
    let mut out = git(root, &["clone", "--recurse-submodules", "--shallow-submodules", remote, &dest_text])?;
    crate::setup::write_setting(root, "Source", &dest_text).map_err(|e| e.to_string())?;
    // A clone starts on the default branch (Nightly). On Stable, move to the newest release tag.
    let channel = Channel::parse(&crate::setup::read_setting(root, "Channel").unwrap_or_default());
    if channel == Channel::Stable {
        if let Some(tag) = newest_release_tag(&dest)? {
            apply(root, &dest, &tag)?;
            out = format!("{out}\nchecked out {tag} (Stable)");
        }
    }
    Ok(out)
}

/// The highest `v*` tag, in version order.
fn newest_release_tag(source: &Path) -> Result<Option<String>, String> {
    Ok(git(source, &["tag", "--list", "v*", "--sort=-v:refname"])?.lines().next().map(str::to_string))
}

/// Checks out the channel's target in the launcher's own clone, with submodules.
pub fn apply(root: &Path, source: &Path, target: &str) -> Result<(), String> {
    if !is_managed(root, source) {
        return Err("this source is a developer checkout; update it with git".into());
    }
    if !git(source, &["status", "--porcelain", "--untracked-files=no"])?.is_empty() {
        return Err("the source has local changes; nothing was changed".into());
    }
    git(source, &["checkout", "--quiet", "--detach", target])?;
    git(source, &["submodule", "update", "--init", "--recursive", "--quiet"])?;
    Ok(())
}

/// On Stable, moves the launcher's own clone up to the newest release tag, so a new launcher does
/// not rebuild an old release. Returns the tag it moved to, or None when there was nothing to do
/// (Nightly, already there, or ahead of it). Local changes are an error, as in `apply`.
pub fn move_to_release(root: &Path, source: &Path) -> Result<Option<String>, String> {
    if Channel::parse(&crate::setup::read_setting(root, "Channel").unwrap_or_default()) != Channel::Stable {
        return Ok(None);
    }
    let found = check(source, Channel::Stable)?;
    if found.changelog.is_empty() {
        return Ok(None);
    }
    let Some((tag, _)) = found.target else { return Ok(None) };
    apply(root, source, &tag)?;
    Ok(Some(tag))
}

/// Runs tools/fetch_sdks.py in the source (pinned, checksummed SDK downloads).
pub fn fetch_sdks(source: &Path) -> Result<String, String> {
    let script = source.join("tools").join("fetch_sdks.py");
    if !script.is_file() {
        return Ok("no tools/fetch_sdks.py in this source".into());
    }
    let mut last = String::new();
    for py in ["py", "python"] {
        let mut cmd = Command::new(py);
        cmd.arg("-I").arg(&script).current_dir(source);
        hide(&mut cmd);
        match cmd.output() {
            Ok(out) if out.status.success() => return Ok(String::from_utf8_lossy(&out.stdout).to_string()),
            Ok(out) => {
                // REFUSED lines go to stdout; keep them with any error.
                let said = format!("{}\n{}", String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr));
                let keep: Vec<&str> = said.lines().filter(|l| !l.trim_start().starts_with("ok ") && !l.trim().is_empty()).collect();
                return Err(format!("fetch_sdks.py failed: {}", keep.join("; ")));
            }
            Err(e) => last = e.to_string(),
        }
    }
    Err(format!("Python could not be started ({last})"))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    fn commit(repo: &Path, file: &str, message: &str) {
        fs::write(repo.join(file), message).unwrap();
        git(repo, &["add", file]).unwrap();
        git(repo, &["-c", "user.name=t", "-c", "user.email=t@t", "commit", "--quiet", "-m", message]).unwrap();
    }

    /// The real thing against the real remote (network; by hand): CONDEMNED_UPDATE_TEST_DIR is
    /// an empty scratch folder. Clones with submodules, steps back two commits, checks
    /// Nightly and updates to it. No SDK downloads.
    #[test]
    #[ignore]
    fn real_remote() {
        let Some(dir) = std::env::var_os("CONDEMNED_UPDATE_TEST_DIR") else { return };
        let root = PathBuf::from(dir);
        let started = std::time::Instant::now();
        get_source(&root, DEFAULT_REMOTE).unwrap();
        println!("clone with submodules: {:.0} s", started.elapsed().as_secs_f32());
        let source = managed_source(&root);
        for sub in ["tools/XenonRecomp", "tools/XenosRecomp", "runtime/thirdparty/SDL"] {
            assert!(source.join(sub).join(".git").exists(), "{sub} not checked out");
        }
        git(&source, &["checkout", "--quiet", "--detach", "HEAD~2"]).unwrap();
        let c = check(&source, Channel::Nightly).unwrap();
        println!("{c:?}");
        assert_eq!(c.changelog.len(), 2);
        let stable = check(&source, Channel::Stable).unwrap();
        println!("stable: {:?}", stable.target);
        let started = std::time::Instant::now();
        apply(&root, &source, "origin/main").unwrap();
        println!("apply with submodules: {:.0} s", started.elapsed().as_secs_f32());
        assert!(check(&source, Channel::Nightly).unwrap().up_to_date());
    }

    #[test]
    fn channels_changelog_and_apply() {
        let t = std::env::temp_dir().join("condemned_launcher_updates");
        let _ = fs::remove_dir_all(&t);
        let upstream = t.join("upstream");
        fs::create_dir_all(&upstream).unwrap();
        git(&upstream, &["init", "--quiet", "--initial-branch=main"]).unwrap();
        commit(&upstream, "a.txt", "first");

        // The launcher's own clone, made while upstream has one commit.
        let root = t.join("data");
        fs::create_dir_all(&root).unwrap();
        get_source(&root, &upstream.to_string_lossy()).unwrap();
        let source = managed_source(&root);
        assert!(is_managed(&root, &source));
        assert_eq!(crate::setup::read_setting(&root, "Source").as_deref(), Some(source.to_string_lossy().as_ref()));

        // No release yet: Stable has no target.
        assert!(check(&source, Channel::Stable).unwrap().target.is_none());

        commit(&upstream, "a.txt", "second");
        git(&upstream, &["tag", "v0.2.0"]).unwrap();
        commit(&upstream, "a.txt", "third");
        git(&upstream, &["tag", "v0.10.0"]).unwrap();
        commit(&upstream, "a.txt", "fourth, nightly only");

        let stable = check(&source, Channel::Stable).unwrap();
        assert_eq!(stable.target.as_ref().unwrap().0, "v0.10.0", "version order, not text order");
        assert_eq!(stable.changelog.len(), 2);
        let nightly = check(&source, Channel::Nightly).unwrap();
        assert_eq!(nightly.changelog.len(), 3);
        assert!(nightly.changelog[0].ends_with("fourth, nightly only"));

        apply(&root, &source, "v0.10.0").unwrap();
        assert_eq!(fs::read_to_string(source.join("a.txt")).unwrap(), "third");
        assert!(check(&source, Channel::Stable).unwrap().up_to_date());

        // Local changes, or a checkout that is not the launcher's own, are left alone.
        fs::write(source.join("a.txt"), "edited").unwrap();
        assert!(apply(&root, &source, "origin/main").is_err());
        assert!(apply(&root, &upstream, "v0.2.0").is_err());
        assert_eq!(fs::read_to_string(upstream.join("a.txt")).unwrap(), "fourth, nightly only");

        // A fresh clone on Stable starts at the newest release, not at the default branch.
        let root2 = t.join("data2");
        fs::create_dir_all(&root2).unwrap();
        get_source(&root2, &upstream.to_string_lossy()).unwrap();
        assert_eq!(fs::read_to_string(managed_source(&root2).join("a.txt")).unwrap(), "third");
        // Reconstruct moves an older clone up to a newer release, once, and leaves local changes.
        let source2 = managed_source(&root2);
        assert_eq!(move_to_release(&root2, &source2).unwrap(), None);
        commit(&upstream, "a.txt", "fifth");
        git(&upstream, &["tag", "v0.11.0"]).unwrap();
        fs::write(source2.join("a.txt"), "edited").unwrap();
        assert!(move_to_release(&root2, &source2).is_err());
        assert_eq!(fs::read_to_string(source2.join("a.txt")).unwrap(), "edited");
        git(&source2, &["checkout", "--quiet", "--", "a.txt"]).unwrap();
        assert_eq!(move_to_release(&root2, &source2).unwrap().as_deref(), Some("v0.11.0"));
        assert_eq!(fs::read_to_string(source2.join("a.txt")).unwrap(), "fifth");
        assert_eq!(move_to_release(&root2, &source2).unwrap(), None);
        // On Nightly it stays on the default branch.
        let root3 = t.join("data3");
        fs::create_dir_all(&root3).unwrap();
        crate::setup::write_setting(&root3, "Channel", "nightly").unwrap();
        get_source(&root3, &upstream.to_string_lossy()).unwrap();
        assert_eq!(fs::read_to_string(managed_source(&root3).join("a.txt")).unwrap(), "fifth");
        assert_eq!(move_to_release(&root3, &managed_source(&root3)).unwrap(), None);
    }
}
