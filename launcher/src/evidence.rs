//! Step 2, Locate Evidence: finds the player's own copy of Condemned and checks it against
//! the manifest (manifest.rs) with SHA-256. Reads three kinds of copy:
//!
//! * a Games on Demand package: `534507D2\00007000\<header>` plus `<header>.data\Data0000...`.
//!   It is read in place: the data files hold the disc's game partition in 0xCC000-byte runs
//!   between 0x1000-byte hash blocks, the layout tools/god2iso.py turns into an image;
//! * a disc image (`.iso`): the bare game partition as god2iso.py writes it, or a full
//!   XGD1/2/3 disc with the partition further in;
//! * an extracted folder holding `default.xex` and the archives.
//!
//! Nothing is written: the copy is only read. Nothing leaves the PC.

use crate::manifest::{self, DumpFile};
use sha2::{Digest, Sha256};
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

pub const TITLE_ID: &str = "534507D2";
const SECTOR: u64 = 2048;
const GDF_MAGIC: &[u8; 20] = b"MICROSOFT*XBOX*MEDIA";
/// Where the game partition may start: god2iso's bare partition, then XGD2, XGD1, XGD3 discs.
const PARTITION_STARTS: [u64; 4] = [0, 0xFD9_0000, 0x1830_0000, 0x208_0000];
const GOD_GROUP: u64 = 0xCC000;
const GOD_HASH_BLOCK: u64 = 0x1000;
const GOD_FIRST: u64 = 0x2000;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    God,
    Iso,
    Folder,
}

impl Kind {
    pub fn name(self) -> &'static str {
        match self {
            Kind::God => "GOD package",
            Kind::Iso => "disc image",
            Kind::Folder => "extracted folder",
        }
    }
}

#[derive(Clone, Debug)]
pub struct Candidate {
    pub kind: Kind,
    /// GOD: the header file; ISO: the image; folder: the folder.
    pub path: PathBuf,
    pub size: u64,
}

/// What a path the player picked is, if it is a copy at all.
pub fn classify(path: &Path) -> Option<Candidate> {
    if path.is_dir() {
        if path.join(manifest::XEX).is_file() {
            return Some(Candidate { kind: Kind::Folder, path: path.into(), size: dir_size(path) });
        }
        // 534507D2, its 00007000, or the .data folder: find the header next to the data.
        let mut dirs = vec![path.to_path_buf(), path.join("00007000"), path.join(TITLE_ID).join("00007000")];
        if let (Some(parent), Some(name)) = (path.parent(), path.file_name().and_then(|n| n.to_str())) {
            if let Some(header) = name.strip_suffix(".data") {
                return classify(&parent.join(header));
            }
        }
        dirs.retain(|d| d.is_dir());
        for dir in dirs {
            for entry in std::fs::read_dir(&dir).ok()?.flatten() {
                let p = entry.path();
                if p.is_file() && god_data_dir(&p).is_dir() {
                    return classify(&p);
                }
            }
        }
        return None;
    }
    if !path.is_file() {
        return None;
    }
    if god_data_dir(path).is_dir() {
        let size = god_parts(path).iter().filter_map(|p| p.metadata().ok()).map(|m| m.len()).sum();
        return Some(Candidate { kind: Kind::God, path: path.into(), size });
    }
    let is_iso = path.extension().and_then(|e| e.to_str()).is_some_and(|e| e.eq_ignore_ascii_case("iso"));
    if is_iso {
        let size = path.metadata().ok()?.len();
        return Some(Candidate { kind: Kind::Iso, path: path.into(), size });
    }
    None
}

fn xex_size() -> u64 {
    manifest::FILES.iter().find(|f| f.path == manifest::XEX).map_or(0, |f| f.size)
}

fn god_data_dir(header: &Path) -> PathBuf {
    let mut name = header.file_name().unwrap_or_default().to_os_string();
    name.push(".data");
    header.with_file_name(name)
}

fn god_parts(header: &Path) -> Vec<PathBuf> {
    let dir = god_data_dir(header);
    (0..)
        .map(|n| dir.join(format!("Data{n:04}")))
        .take_while(|p| p.is_file())
        .collect()
}

fn dir_size(dir: &Path) -> u64 {
    let Ok(entries) = std::fs::read_dir(dir) else { return 0 };
    entries
        .flatten()
        .map(|e| {
            let p = e.path();
            if p.is_dir() { dir_size(&p) } else { e.metadata().map(|m| m.len()).unwrap_or(0) }
        })
        .sum()
}

/// Looks through `roots` (a few levels deep) for copies: GOD packages, `.iso` files of a
/// disc's size, and folders with `default.xex`.
pub fn scan(roots: &[PathBuf], depth: u32) -> Vec<Candidate> {
    let mut found = Vec::new();
    for root in roots {
        scan_dir(root, depth, &mut found);
    }
    found.sort_by(|a, b| a.path.cmp(&b.path));
    found.dedup_by(|a, b| a.path == b.path);
    found
}

fn scan_dir(dir: &Path, depth: u32, found: &mut Vec<Candidate>) {
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    for entry in entries.flatten() {
        let p = entry.path();
        let name = entry.file_name().to_string_lossy().to_lowercase();
        let Ok(kind) = entry.file_type() else { continue };
        if kind.is_symlink() {
            continue;
        }
        if kind.is_dir() {
            if name.starts_with('.') || name == "node_modules" || name == "target" {
                continue;
            }
            // Another game's extracted folder has a default.xex too: the search lists only
            // folders whose default.xex has Condemned's size (Browse takes any).
            let xex = p.join(manifest::XEX);
            let condemned_xex = xex.metadata().is_ok_and(|m| m.len() == xex_size());
            if name.eq_ignore_ascii_case(TITLE_ID) || condemned_xex {
                if let Some(c) = classify(&p) {
                    found.push(c);
                    continue;
                }
            }
            if depth > 0 {
                scan_dir(&p, depth - 1, found);
            }
        } else if name.ends_with(".iso") && entry.metadata().is_ok_and(|m| m.len() >= 1 << 30) {
            if let Some(c) = classify(&p) {
                found.push(c);
            }
        }
    }
}

// ---- reading the game partition ----

trait ReadAt: Send {
    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> io::Result<()>;
}

struct PlainFile(File);

impl ReadAt for PlainFile {
    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> io::Result<()> {
        self.0.seek(SeekFrom::Start(offset))?;
        self.0.read_exact(buf)
    }
}

/// The data files of a GOD package, seen as one image.
struct GodImage {
    files: Vec<File>,
    /// (file index, offset in the file, length, offset in the image), in image order.
    runs: Vec<(usize, u64, u64, u64)>,
}

impl GodImage {
    fn open(header: &Path) -> io::Result<GodImage> {
        let parts = god_parts(header);
        if parts.is_empty() {
            return Err(io::Error::other("the package has no Data0000"));
        }
        let mut files = Vec::new();
        let mut runs = Vec::new();
        let mut image = 0u64;
        for (index, part) in parts.iter().enumerate() {
            let file = File::open(part)?;
            let len = file.metadata()?.len();
            let mut at = GOD_FIRST;
            while at < len {
                let run = GOD_GROUP.min(len - at);
                runs.push((index, at, run, image));
                image += run;
                at += GOD_GROUP + GOD_HASH_BLOCK;
            }
            files.push(file);
        }
        Ok(GodImage { files, runs })
    }
}

impl ReadAt for GodImage {
    fn read_at(&mut self, mut offset: u64, mut buf: &mut [u8]) -> io::Result<()> {
        while !buf.is_empty() {
            let i = self.runs.partition_point(|r| r.3 + r.2 <= offset);
            let &(file, file_at, len, image_at) =
                self.runs.get(i).ok_or_else(|| io::Error::new(io::ErrorKind::UnexpectedEof, "past the package's end"))?;
            let inside = offset - image_at;
            let n = ((len - inside) as usize).min(buf.len());
            let f = &mut self.files[file];
            f.seek(SeekFrom::Start(file_at + inside))?;
            f.read_exact(&mut buf[..n])?;
            offset += n as u64;
            buf = &mut buf[n..];
        }
        Ok(())
    }
}

/// A file inside the game partition.
#[derive(Clone, Debug)]
pub struct Entry {
    pub path: String,
    pub offset: u64,
    pub size: u64,
}

/// An opened GOD package or disc image: its GDF game partition.
pub struct Partition {
    source: Box<dyn ReadAt>,
    base: u64,
    /// GOD packages with the sector-offset flag store sectors this much too high.
    sector_shift: u64,
}

impl Partition {
    pub fn open(candidate: &Candidate) -> io::Result<Partition> {
        let (source, shift): (Box<dyn ReadAt>, u64) = match candidate.kind {
            Kind::God => (Box::new(GodImage::open(&candidate.path)?), god_sector_shift(&candidate.path)?),
            Kind::Iso => (Box::new(PlainFile(File::open(&candidate.path)?)), 0),
            Kind::Folder => return Err(io::Error::other("a folder has no partition")),
        };
        let mut partition = Partition { source, base: 0, sector_shift: shift };
        for base in PARTITION_STARTS {
            let mut magic = [0u8; 20];
            if partition.source.read_at(base + 0x10000, &mut magic).is_ok() && &magic == GDF_MAGIC {
                partition.base = base;
                return Ok(partition);
            }
        }
        Err(io::Error::other("no Xbox 360 game partition found (not an Xbox 360 disc or package)"))
    }

    fn sector_offset(&self, sector: u32) -> u64 {
        self.base + (sector as u64).saturating_sub(self.sector_shift) * SECTOR
    }

    /// Every file in the partition, with its path ("StartupAssets/x.wmv").
    pub fn entries(&mut self) -> io::Result<Vec<Entry>> {
        let mut vd = [0u8; 28];
        self.source.read_at(self.base + 0x10000, &mut vd)?;
        let root_sector = u32::from_le_bytes(vd[20..24].try_into().unwrap());
        let root_size = u32::from_le_bytes(vd[24..28].try_into().unwrap());
        let mut out = Vec::new();
        self.walk(root_sector, root_size, "", 0, &mut out)?;
        Ok(out)
    }

    fn walk(&mut self, sector: u32, size: u32, prefix: &str, depth: u32, out: &mut Vec<Entry>) -> io::Result<()> {
        if size == 0 || depth > 16 || size > 16 << 20 {
            return Ok(());
        }
        let mut table = vec![0u8; size as usize];
        self.source.read_at(self.sector_offset(sector), &mut table)?;
        let mut stack = vec![0usize];
        let mut seen = std::collections::HashSet::new();
        while let Some(at) = stack.pop() {
            if !seen.insert(at) || at + 14 > table.len() {
                continue;
            }
            let u16_at = |o: usize| u16::from_le_bytes([table[o], table[o + 1]]);
            let u32_at = |o: usize| u32::from_le_bytes(table[o..o + 4].try_into().unwrap());
            let (left, right, e_sector, e_size) = (u16_at(at), u16_at(at + 2), u32_at(at + 4), u32_at(at + 8));
            let (attr, name_len) = (table[at + 12], table[at + 13] as usize);
            if left == 0xFFFF && right == 0xFFFF && e_sector == 0xFFFF_FFFF {
                continue;
            }
            if left != 0 {
                stack.push(left as usize * 4);
            }
            if right != 0 {
                stack.push(right as usize * 4);
            }
            let Some(raw) = table.get(at + 14..at + 14 + name_len) else { continue };
            let name: String = raw.iter().map(|&b| b as char).collect();
            if name.is_empty() || name == "." || name == ".." || name.contains(['/', '\\', ':']) {
                continue;
            }
            let path = if prefix.is_empty() { name } else { format!("{prefix}/{name}") };
            if attr & 0x10 != 0 {
                self.walk(e_sector, e_size, &path, depth + 1, out)?;
            } else {
                out.push(Entry { path, offset: self.sector_offset(e_sector), size: e_size as u64 });
            }
        }
        Ok(())
    }

    /// Reads `len` bytes of a file at `offset` (an Entry's), in pieces, into `sink`.
    pub fn read_file(&mut self, entry: &Entry, mut sink: impl FnMut(&[u8]) -> bool) -> io::Result<bool> {
        let mut buf = vec![0u8; 4 << 20];
        let mut done = 0u64;
        while done < entry.size {
            let n = ((entry.size - done) as usize).min(buf.len());
            self.source.read_at(entry.offset + done, &mut buf[..n])?;
            if !sink(&buf[..n]) {
                return Ok(false);
            }
            done += n as u64;
        }
        Ok(true)
    }
}

fn god_sector_shift(header: &Path) -> io::Result<u64> {
    let mut head = vec![0u8; 0x400];
    File::open(header)?.read_exact(&mut head)?;
    if head[0x391] & 0x40 == 0 {
        return Ok(0);
    }
    let offset = i32::from_le_bytes(head[0x395..0x399].try_into().unwrap());
    Ok(if offset == 0 { 0 } else { (offset as i64 * 2 - 34).max(0) as u64 })
}

// ---- verification ----

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FileState {
    Match,
    Missing,
    WrongSize,
    WrongHash,
}

#[derive(Clone, Debug)]
pub struct FileResult {
    pub path: &'static str,
    pub state: FileState,
}

#[derive(Clone, Debug, Default)]
pub struct Verdict {
    pub files: Vec<FileResult>,
    pub error: Option<String>,
    pub cancelled: bool,
}

impl Verdict {
    pub fn ok(&self) -> bool {
        self.error.is_none() && !self.cancelled && self.files.len() == manifest::FILES.len() && self.files.iter().all(|f| f.state == FileState::Match)
    }
}

/// Progress: (bytes hashed, bytes in all, the file being hashed). Return false to stop.
pub type Progress<'a> = dyn FnMut(u64, u64, &str) -> bool + 'a;

/// Checks every file of the manifest: present, the right size, the right SHA-256.
/// `default.xex` goes first, so a wrong game is refused in a moment.
pub fn verify(candidate: &Candidate, progress: &mut Progress) -> Verdict {
    let mut verdict = Verdict::default();
    let total = manifest::total_size();
    let mut done = 0u64;
    let order: Vec<&DumpFile> = manifest::FILES
        .iter()
        .filter(|f| f.path == manifest::XEX)
        .chain(manifest::FILES.iter().filter(|f| f.path != manifest::XEX))
        .collect();

    let mut partition = None;
    let mut entries = Vec::new();
    if candidate.kind != Kind::Folder {
        match Partition::open(candidate).and_then(|mut p| p.entries().map(|e| (p, e))) {
            Ok((p, e)) => (partition, entries) = (Some(p), e),
            Err(e) => {
                verdict.error = Some(e.to_string());
                return verdict;
            }
        }
    }

    for (n, want) in order.into_iter().enumerate() {
        let mut hasher = Sha256::new();
        let mut keep_going = true;
        let mut sink = |bytes: &[u8]| {
            hasher.update(bytes);
            done += bytes.len() as u64;
            keep_going = progress(done, total, want.path);
            keep_going
        };
        let state = match &mut partition {
            Some(p) => match entries.iter().find(|e| e.path.eq_ignore_ascii_case(want.path)) {
                None => FileState::Missing,
                Some(e) if e.size != want.size => FileState::WrongSize,
                Some(e) => match p.read_file(e, &mut sink) {
                    Ok(_) => FileState::Match,
                    Err(e) => {
                        verdict.error = Some(format!("{}: {e}", want.path));
                        return verdict;
                    }
                },
            },
            None => {
                let path = candidate.path.join(want.path);
                match path.metadata() {
                    Err(_) => FileState::Missing,
                    Ok(m) if m.len() != want.size => FileState::WrongSize,
                    Ok(_) => match hash_file(&path, &mut sink) {
                        Ok(()) => FileState::Match,
                        Err(e) => {
                            verdict.error = Some(format!("{}: {e}", want.path));
                            return verdict;
                        }
                    },
                }
            }
        };
        if !keep_going {
            verdict.cancelled = true;
            return verdict;
        }
        let state = if state == FileState::Match && !hex_eq(&hasher.finalize(), want.sha256) { FileState::WrongHash } else { state };
        verdict.files.push(FileResult { path: want.path, state });
        if n == 0 && state != FileState::Match {
            verdict.error = Some(match state {
                FileState::Missing => "no default.xex: this is not Condemned".into(),
                _ => "default.xex does not match Condemned's (title 534507D2, the retail release)".into(),
            });
            return verdict;
        }
    }
    verdict
}

fn hash_file(path: &Path, sink: &mut impl FnMut(&[u8]) -> bool) -> io::Result<()> {
    let mut f = File::open(path)?;
    let mut buf = vec![0u8; 4 << 20];
    loop {
        let n = f.read(&mut buf)?;
        if n == 0 || !sink(&buf[..n]) {
            return Ok(());
        }
    }
}

fn hex_eq(digest: &[u8], hex: &str) -> bool {
    hex.len() == digest.len() * 2 && digest.iter().zip(hex.as_bytes().chunks(2)).all(|(b, h)| format!("{b:02X}").as_bytes() == h)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("condemned_launcher_test_{name}"));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn hex_compare() {
        assert!(hex_eq(&[0xAB, 0x01], "AB01"));
        assert!(!hex_eq(&[0xAB, 0x01], "AB02"));
        assert!(!hex_eq(&[0xAB], "AB01"));
    }

    #[test]
    fn manifest_matches_phase0() {
        // docs/phase0.md: 27 files, 3,633,799,676 bytes; default.xex 9D2DBD7A...
        assert_eq!(manifest::FILES.len(), 27);
        assert_eq!(manifest::total_size(), 3_633_799_676);
        let xex = manifest::FILES.iter().find(|f| f.path == manifest::XEX).unwrap();
        assert!(xex.sha256.starts_with("9D2DBD7A709B68F5"));
    }

    #[test]
    fn small_iso_is_not_a_game() {
        let dir = temp("small_iso");
        let iso = dir.join("x.iso");
        std::fs::write(&iso, vec![0u8; 0x20000]).unwrap();
        let c = classify(&iso).unwrap();
        assert_eq!(c.kind, Kind::Iso);
        let v = verify(&c, &mut |_, _, _| true);
        assert!(!v.ok() && v.error.unwrap().contains("no Xbox 360 game partition"));
    }

    #[test]
    fn folder_with_a_wrong_xex_is_refused_at_once() {
        let dir = temp("wrong_folder");
        std::fs::write(dir.join("default.xex"), b"not the game").unwrap();
        let c = classify(&dir).unwrap();
        assert_eq!(c.kind, Kind::Folder);
        let v = verify(&c, &mut |_, _, _| true);
        assert_eq!(v.files.len(), 1);
        assert_eq!(v.files[0].state, FileState::WrongSize);
        assert!(!v.ok());
        // The search leaves another game's folder out.
        assert!(scan(&[dir.parent().unwrap().join("condemned_launcher_test_wrong_folder")], 1).is_empty());
        let outer = temp("scan_other_game");
        std::fs::create_dir_all(outer.join("other")).unwrap();
        std::fs::write(outer.join("other").join("default.xex"), b"another game").unwrap();
        assert!(scan(&[outer], 2).is_empty());
    }

    #[test]
    fn god_layout_is_found_from_any_of_its_folders() {
        let dir = temp("god_layout");
        let content = dir.join(TITLE_ID).join("00007000");
        std::fs::create_dir_all(content.join("ABCDEF.data")).unwrap();
        std::fs::write(content.join("ABCDEF"), vec![0u8; 0x400]).unwrap();
        std::fs::write(content.join("ABCDEF.data").join("Data0000"), vec![0u8; 0x3000]).unwrap();
        for p in [dir.join(TITLE_ID), content.clone(), content.join("ABCDEF.data"), content.join("ABCDEF")] {
            let c = classify(&p).unwrap_or_else(|| panic!("{p:?}"));
            assert_eq!(c.kind, Kind::God);
            assert_eq!(c.path, content.join("ABCDEF"));
            assert_eq!(c.size, 0x3000);
        }
        assert_eq!(scan(&[dir.clone()], 2).len(), 1);
    }

    #[test]
    fn god_runs_skip_the_hash_blocks() {
        // Data0000: 0x2000 of hashes, a run of 0xCC000, a hash block, then 0x10 bytes.
        let dir = temp("god_runs");
        let header = dir.join("H");
        std::fs::create_dir_all(dir.join("H.data")).unwrap();
        std::fs::write(&header, vec![0u8; 0x400]).unwrap();
        let mut data = vec![0xEEu8; 0x2000];
        data.extend((0..GOD_GROUP).map(|i| (i % 251) as u8));
        data.extend(vec![0xEEu8; GOD_HASH_BLOCK as usize]);
        data.extend(vec![0x42u8; 0x10]);
        std::fs::write(dir.join("H.data").join("Data0000"), &data).unwrap();
        let mut image = GodImage::open(&header).unwrap();
        let mut buf = [0u8; 8];
        image.read_at(GOD_GROUP - 4, &mut buf).unwrap();
        let tail: Vec<u8> = ((GOD_GROUP - 4)..GOD_GROUP).map(|i| (i % 251) as u8).collect();
        assert_eq!(&buf[..4], &tail[..]);
        assert_eq!(&buf[4..], &[0x42; 4]);
        assert!(image.read_at(GOD_GROUP + 0x0C, &mut buf).is_err());
    }

    /// The owner's real copies, when CONDEMNED_DUMP_DIR names the repository's source/ folder
    /// (git-ignored): the GOD package, god2iso's image and the extracted files all pass.
    #[test]
    fn owners_copies_verify() {
        let Ok(dir) = std::env::var("CONDEMNED_DUMP_DIR") else {
            eprintln!("CONDEMNED_DUMP_DIR not set: skipped");
            return;
        };
        let dir = PathBuf::from(dir);
        for (path, kind) in [(dir.join("god"), Kind::God), (dir.join("iso").join("Condemned.iso"), Kind::Iso), (dir.join("extracted"), Kind::Folder)] {
            let c = scan(&[path.clone()], 3).into_iter().next().or_else(|| classify(&path)).unwrap_or_else(|| panic!("{path:?}"));
            assert_eq!(c.kind, kind);
            let start = std::time::Instant::now();
            let v = verify(&c, &mut |_, _, _| true);
            eprintln!("{:?} {:?}: {:?} in {:.1} s", kind, c.path, v.error, start.elapsed().as_secs_f64());
            assert!(v.ok(), "{v:?}");
        }
    }
}
