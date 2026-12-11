//! Save All Logs (CLAUDE.md §5.6): one `.zip` for a bug report.
//!
//! It holds the launcher's build logs and game logs (`<data>\logs`), each profile's settings
//! files (graphics.ini, bindings.ini, audio.ini; never saves), crash dumps the game left
//! beside itself (`*.dmp`), and `diagnostic.txt`: the hardware diagnostic, the mode, the
//! profiles, the modules and the active mods. Nothing from the game's files goes in.

use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use zip::write::SimpleFileOptions;

fn add_file(zip: &mut zip::ZipWriter<fs::File>, name: &str, path: &Path) -> io::Result<()> {
    zip.start_file(name, SimpleFileOptions::default()).map_err(io::Error::other)?;
    io::copy(&mut fs::File::open(path)?, zip)?;
    Ok(())
}

/// Writes the bundle to `out`; returns how many files went in.
pub fn bundle(out: &Path, root: &Path, game_dir: Option<&Path>, diagnostic: &str) -> io::Result<usize> {
    let mut zip = zip::ZipWriter::new(fs::File::create(out)?);
    let mut n = 0;
    zip.start_file("diagnostic.txt", SimpleFileOptions::default()).map_err(io::Error::other)?;
    zip.write_all(diagnostic.as_bytes())?;
    n += 1;
    if let Ok(entries) = fs::read_dir(root.join("logs")) {
        for e in entries.flatten() {
            let name = e.file_name().to_string_lossy().to_string();
            if e.path().is_file() && (name.ends_with(".log") || name.ends_with(".txt")) {
                add_file(&mut zip, &format!("logs/{name}"), &e.path())?;
                n += 1;
            }
        }
    }
    if let Ok(profiles) = fs::read_dir(root.join("profiles")) {
        for p in profiles.flatten() {
            let profile = p.file_name().to_string_lossy().to_string();
            for ini in ["graphics.ini", "bindings.ini", "audio.ini"] {
                let path = p.path().join("config").join(ini);
                if path.is_file() {
                    add_file(&mut zip, &format!("profiles/{profile}/{ini}"), &path)?;
                    n += 1;
                }
            }
            let mods = p.path().join("mods.txt");
            if mods.is_file() {
                add_file(&mut zip, &format!("profiles/{profile}/mods.txt"), &mods)?;
                n += 1;
            }
        }
    }
    if let Some(dir) = game_dir.and_then(|d| fs::read_dir(d).ok()) {
        for e in dir.flatten() {
            let name = e.file_name().to_string_lossy().to_string();
            if name.to_ascii_lowercase().ends_with(".dmp") {
                add_file(&mut zip, &format!("crash/{name}"), &e.path())?;
                n += 1;
            }
        }
    }
    zip.finish().map_err(io::Error::other)?;
    Ok(n)
}

/// Where the bundle goes: the user's Desktop, else the data folder.
pub fn default_target(root: &Path) -> PathBuf {
    let stamp = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs());
    let name = format!("Condemned-logs-{stamp}.zip");
    std::env::var_os("USERPROFILE").map(|h| PathBuf::from(h).join("Desktop")).filter(|d| d.is_dir()).unwrap_or_else(|| root.to_path_buf()).join(name)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bundle_has_logs_and_settings_but_no_saves() {
        let root = std::env::temp_dir().join("condemned_launcher_logs");
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("logs")).unwrap();
        fs::write(root.join("logs").join("build-1.log"), b"build").unwrap();
        let p = root.join("profiles").join("Default");
        fs::create_dir_all(p.join("config")).unwrap();
        fs::create_dir_all(p.join("saves")).unwrap();
        fs::write(p.join("config").join("graphics.ini"), b"Preset = high").unwrap();
        fs::write(p.join("saves").join("slot1.sav"), b"secret progress").unwrap();
        let game = root.join("game");
        fs::create_dir_all(&game).unwrap();
        fs::write(game.join("Condemned-crash.dmp"), b"dump").unwrap();
        let out = root.join("bundle.zip");
        assert_eq!(bundle(&out, &root, Some(&game), "GPU: test").unwrap(), 4);
        let mut z = zip::ZipArchive::new(fs::File::open(&out).unwrap()).unwrap();
        let names: Vec<String> = (0..z.len()).map(|i| z.by_index(i).unwrap().name().unwrap().to_string()).collect();
        assert!(names.contains(&"diagnostic.txt".to_string()));
        assert!(names.contains(&"logs/build-1.log".to_string()));
        assert!(names.contains(&"profiles/Default/graphics.ini".to_string()));
        assert!(names.contains(&"crash/Condemned-crash.dmp".to_string()));
        assert!(!names.iter().any(|n| n.contains("sav")), "{names:?}");
    }
}
