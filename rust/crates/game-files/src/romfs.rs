//! The game's romfs read in place from the player's .nup: the index the builder writes into the game folder, in place
//! of the 26 GB the old builder unpacked there.
//!
//! The game (host/romfs_index.c) and the builder's own later stages ([`Index`]) read the romfs's files through it:
//! each file the .nup stores as it is (185,926 of OoT's 186,592, 24.3 GB) straight from the .nup at its offset; the few
//! it keeps as zstd frames (666, 0.15 GB, none over 64 MB) are unpacked once by the builder into the game folder
//! (`longshot_romfs_unpacked/`), so the game never reads into a frame. The build reads the first bytes of each `.zs`
//! file (to find the damaged ones) where the old one wrote all 24 GB (more than the 23.3 GB .nup: files share data
//! there), and the game folder holds ~150 MB where it held the romfs.
//!
//! Read in place, not packed again: the .nup is already one file with every romfs file whole (some zstd-framed), so a
//! pack would be a second 26 GB. The index names the .nup by its path and identifies it by its size and its TOC's
//! SHA-256 (the .nup's header holds that hash, so the check reads 128 bytes): a .nup moved, deleted or replaced is
//! said as that when the game starts, and building again (from the .nup where it now is) writes a new index.
//!
//! # The index (`longshot_romfs.idx`, version 1, little-endian)
//!
//! ```text
//! 0x00  "LSRI"
//! 0x04  u32 version (1)
//! 0x08  u32 entries
//! 0x0c  u32 flags (0)
//! 0x10  u64 the .nup's size
//! 0x18  [32] the .nup's TOC SHA-256 (its header's, at +0x18)
//! 0x38  u32 the .nup's path's length in bytes
//! 0x3c  u32 the names' size in bytes
//! 0x40  the .nup's path (UTF-8, absolute), then zeros to a multiple of 8
//! then  entries, 32 bytes each, sorted by name (byte order):
//!         u64 offset of the data in the .nup, u64 the file's size, u64 the data's size in the .nup,
//!         u32 name offset (in the names), u16 name length, u8 where (0: in the .nup at the offset, as it is;
//!         1: unpacked, `longshot_romfs_unpacked/<name>` beside the index; offset and data size 0), u8 0
//! then  the names: each file's path under the romfs, "/" between its parts, UTF-8, not 0-terminated
//! ```
//!
//! Folders are not listed: a folder is the common start of the names under it (sorted, they are together). An
//! incomplete dump's damaged files point at their stand-ins' data ([`stand_ins`]).

use crate::nup::{Nup, Part, Title, read_at};
use crate::zstd::starts_as_zstd;
use build_core::{Error, IoContext, Result};
use std::fs::File;
use std::path::{Path, PathBuf};

/// The index's file in the game folder.
pub const INDEX_FILE: &str = "longshot_romfs.idx";
/// The folder beside the index the zstd-stored files are unpacked into.
pub const UNPACKED_DIR: &str = "longshot_romfs_unpacked";
const MAGIC: &[u8; 4] = b"LSRI";
const VERSION: u32 = 1;
const HEADER: usize = 0x40;
const ENTRY: usize = 32;

/// One file of the romfs.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// Its path under the romfs ("/").
    pub name: String,
    /// Where its data is in the .nup.
    pub offset: u64,
    /// The file's size.
    pub size: u64,
    /// The data's size in the .nup.
    pub stored: u64,
    /// 0: in the .nup as it is; 1: a zstd frame there (in [`entries`]), unpacked beside the index (in an index).
    pub codec: u8,
}

/// An incomplete dump's damaged file and what is read in its place.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StandIn {
    /// The damaged file (under the romfs).
    pub damaged: String,
    /// The whole file of the same kind read in its place, if one was found.
    pub with: Option<String>,
}

/// More damaged files than this and the dump is damaged throughout: none is given a stand-in, and the build stops at
/// once rather than search for hours (an incomplete dump has a few: three textures in the 23.3 GB dumps).
pub const MOST_STAND_INS: usize = 100;

/// A title's romfs as entries: each file's extent in the .nup, and how it is stored. A file kept as an unmarked frame
/// (older dumpers) is decoded once here to find its frame's end. `progress(done, total)`.
pub fn entries(nup: &Nup, t: &Title, progress: &mut dyn FnMut(usize, usize)) -> Result<Vec<Entry>> {
    let mut files = nup.part(t, Part::Romfs);
    // (probed in the .nup's order: each file's first bytes, read one after the other, not all over the disk)
    files.sort_by_key(|(_, i)| nup.files[*i].offset);
    let mut out = Vec::with_capacity(files.len());
    for (k, (name, i)) in files.iter().enumerate() {
        let r = &nup.files[*i];
        let (codec, stored) = if r.size == 0 {
            (0, 0)
        } else if r.codec == 1 {
            (1, r.stored)
        } else if nup.is_packed(r, name)? {
            (1, nup.frame_length(*i)?)
        } else {
            (0, r.size)
        };
        out.push(Entry { name: name.clone(), offset: r.offset, size: r.size, stored, codec });
        progress(k + 1, files.len());
    }
    out.sort_by(|a, b| a.name.cmp(&b.name));
    Ok(out)
}

/// The `.zs` files among `entries` that do not start as zstd data (the 23.3 GB dumps have three that start with zeros,
/// and the game leaves out every model that uses one: the Water Temple's walls and floors). Each file's first bytes
/// only are read, in the .nup's order. `progress(done, total)`.
pub fn damaged(nup: &Nup, entries: &[Entry], progress: &mut dyn FnMut(usize, usize)) -> Result<Vec<String>> {
    let mut zs: Vec<&Entry> = entries.iter().filter(|e| e.name.ends_with(".zs")).collect();
    zs.sort_by_key(|e| e.offset);
    let mut out = Vec::new();
    for (k, e) in zs.iter().enumerate() {
        if !starts_as_zstd(&head(nup, e, 4)?) {
            out.push(e.name.clone());
        }
        progress(k + 1, zs.len());
    }
    out.sort();
    Ok(out)
}

/// The first `n` bytes of an entry's file.
fn head(nup: &Nup, e: &Entry, n: usize) -> Result<Vec<u8>> {
    if e.codec == 0 {
        let mut b = vec![0u8; n.min(e.size as usize)];
        let got = read_at(nup.file(), &mut b, e.offset)
            .map_err(|err| crate::nup::unreadable(nup.path(), e.offset, Some(nup.len), &err))?;
        b.truncate(got);
        return Ok(b);
    }
    nup.frame_head(e.offset, e.stored, n)
}

/// The suffix a stand-in must share: the last `_Kind` part and the extension (`_Nrm.bntx.zs`: a normal map for a
/// normal map).
fn kind_suffix(name: &str) -> &str {
    // (_[A-Za-z]+\d*)?(\.[^_]*)$: the extension is from the first dot after the last underscore
    let ext_at = name.rfind('_').unwrap_or(0);
    let Some(dot) = name[ext_at..].find('.').map(|d| d + ext_at) else { return "" };
    if name[dot..].contains('_') {
        return &name[name.len()..];
    }
    let before = &name[..dot];
    if let Some(u) = before.rfind('_') {
        let part = &before[u + 1..];
        let letters = part.trim_end_matches(|c: char| c.is_ascii_digit());
        if !letters.is_empty() && letters.chars().all(|c| c.is_ascii_alphabetic()) {
            return &name[u..];
        }
    }
    &name[dot..]
}

fn common_prefix(a: &str, b: &str) -> usize {
    a.chars().zip(b.chars()).take_while(|(x, y)| x == y).count()
}

/// The ranking of a folder's files as stand-ins for `name` (of `size` bytes): the same kind (its suffix), the
/// longest common start of the name, then the nearest size; ties to the first in the listing. Never one of `damaged`.
pub fn rank_stand_ins<'a>(
    name: &str,
    size: u64,
    listing: &'a [(String, u64)],
    damaged: &dyn Fn(&str) -> bool,
) -> Vec<&'a str> {
    let suffix = kind_suffix(name);
    let mut ranked: Vec<(usize, u64, usize, &str)> = listing
        .iter()
        .enumerate()
        .filter(|(_, (o, _))| o != name && o.ends_with(suffix) && !damaged(o))
        .map(|(i, (o, s))| (usize::MAX - common_prefix(name, o), s.abs_diff(size), i, o.as_str()))
        .collect();
    ranked.sort();
    ranked.into_iter().map(|r| r.3).collect()
}

fn split(path: &str) -> (&str, &str) {
    path.rsplit_once('/').unwrap_or(("", path))
}

/// Each damaged file given the best whole file of its kind in its folder (opened in rank order until one starts as
/// zstd): its entry then points at that file's data. More than [`MOST_STAND_INS`]: none is given one.
pub fn stand_ins(nup: &Nup, entries: &mut [Entry], damaged: &[String]) -> Result<Vec<StandIn>> {
    if damaged.len() > MOST_STAND_INS {
        return Ok(damaged.iter().map(|d| StandIn { damaged: d.clone(), with: None }).collect());
    }
    let is_damaged = |n: &str| damaged.iter().any(|d| d == n);
    let mut out = Vec::new();
    for d in damaged {
        let (folder, name) = split(d);
        let listing: Vec<(String, u64)> = entries
            .iter()
            .filter(|e| split(&e.name).0 == folder)
            .map(|e| (split(&e.name).1.to_string(), e.size))
            .collect();
        let size = entries.iter().find(|e| &e.name == d).map_or(0, |e| e.size);
        let full = |n: &str| if folder.is_empty() { n.to_string() } else { format!("{folder}/{n}") };
        let mut with = None;
        for other in rank_stand_ins(name, size, &listing, &|n| is_damaged(&full(n))) {
            let o = full(other);
            let e = entries.iter().find(|e| e.name == o).cloned();
            if let Some(e) = e
                && starts_as_zstd(&head(nup, &e, 4)?)
            {
                if let Some(target) = entries.iter_mut().find(|t| &t.name == d) {
                    (target.offset, target.size, target.stored, target.codec) = (e.offset, e.size, e.stored, e.codec);
                }
                with = Some(o);
                break;
            }
        }
        out.push(StandIn { damaged: d.clone(), with });
    }
    Ok(out)
}

/// The index's bytes for these entries (sorted by name) of the .nup at `nup_path`.
pub fn encode(nup: &Nup, nup_path: &Path, entries: &[Entry]) -> Result<Vec<u8>> {
    let path = nup_path.to_str().ok_or_else(|| {
        Error::player(
            "nup_path_not_unicode",
            format!(
                "The .nup's path {} is not valid Unicode: move it to a folder with a plain name.",
                nup_path.display()
            ),
        )
    })?;
    let mut names = Vec::new();
    let mut table = Vec::with_capacity(entries.len() * ENTRY);
    for e in entries {
        let len =
            u16::try_from(e.name.len()).map_err(|_| Error::format("romfs", format!("a path too long: {}", e.name)))?;
        table.extend_from_slice(&e.offset.to_le_bytes());
        table.extend_from_slice(&e.size.to_le_bytes());
        table.extend_from_slice(&e.stored.to_le_bytes());
        table.extend_from_slice(&(names.len() as u32).to_le_bytes());
        table.extend_from_slice(&len.to_le_bytes());
        table.extend_from_slice(&[e.codec, 0]);
        names.extend_from_slice(e.name.as_bytes());
    }
    let mut out = Vec::with_capacity(HEADER + path.len() + 8 + table.len() + names.len());
    out.extend_from_slice(MAGIC);
    out.extend_from_slice(&VERSION.to_le_bytes());
    out.extend_from_slice(&(entries.len() as u32).to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes());
    out.extend_from_slice(&nup.len.to_le_bytes());
    out.extend_from_slice(&nup.toc_sha256);
    out.extend_from_slice(&(path.len() as u32).to_le_bytes());
    out.extend_from_slice(&(names.len() as u32).to_le_bytes());
    out.extend_from_slice(path.as_bytes());
    out.resize(out.len().div_ceil(8) * 8, 0);
    out.extend_from_slice(&table);
    out.extend_from_slice(&names);
    Ok(out)
}

/// What [`index`] made.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Indexed {
    /// The files.
    pub entries: usize,
    /// Their bytes.
    pub bytes: u64,
    /// The damaged files and their stand-ins.
    pub stand_ins: Vec<StandIn>,
}

/// The title's romfs indexed into `game/longshot_romfs.idx` (written whole: an index is complete or not there), its
/// zstd-stored files unpacked beside it. A damaged file with no stand-in is the caller's to refuse (the index is still
/// written: the game reads the stand-ins it has). `progress(0..1)`.
pub fn index(nup: &Nup, t: &Title, game: &Path, progress: &mut dyn FnMut(f64)) -> Result<Indexed> {
    let mut list = entries(nup, t, &mut |d, n| progress(0.4 * d as f64 / n.max(1) as f64))?;
    let bad = damaged(nup, &list, &mut |d, n| progress(0.4 + 0.4 * d as f64 / n.max(1) as f64))?;
    let found = stand_ins(nup, &mut list, &bad)?;
    let unpacked = game.join(UNPACKED_DIR);
    let replaced: std::collections::HashSet<&str> =
        found.iter().filter(|s| s.with.is_some()).map(|s| s.damaged.as_str()).collect();
    let packed: Vec<usize> = (0..list.len()).filter(|&i| list[i].codec == 1).collect();
    for (k, &i) in packed.iter().enumerate() {
        let e = &mut list[i];
        let mut dst = unpacked.clone();
        dst.extend(crate::nup::package_parts(&e.name)?);
        // (kept when it is there whole: an index made again after a builder update unpacks nothing new; a damaged
        // file's stand-in is always written, over what an earlier index left there)
        if replaced.contains(e.name.as_str()) || std::fs::metadata(&dst).map(|m| m.len()).ok() != Some(e.size) {
            let bytes = nup.frame_bytes(e.offset, e.stored, e.size)?;
            build_core::fsx::write_atomic(&dst, &bytes)?;
        }
        (e.offset, e.stored) = (0, 0);
        progress(0.8 + 0.2 * (k + 1) as f64 / packed.len() as f64);
    }
    let path = std::path::absolute(nup.path()).at(nup.path())?;
    build_core::fsx::write_atomic(&game.join(INDEX_FILE), &encode(nup, &path, &list)?)?;
    Ok(Indexed { entries: list.len(), bytes: list.iter().map(|e| e.size).sum(), stand_ins: found })
}

/// An index read back: the builder's later stages read the romfs through it.
#[derive(Debug)]
pub struct Index {
    nup: PathBuf,
    unpacked: PathBuf,
    file: File,
    entries: Vec<Entry>,
}

impl Index {
    /// The index at `path`, its .nup opened and checked to be the one it was made from.
    pub fn open(path: &Path) -> Result<Index> {
        let raw = std::fs::read(path).at(path)?;
        let bad = || Error::format(path.display().to_string(), "not a romfs index of this builder");
        if raw.len() < HEADER || &raw[..4] != MAGIC || le32(&raw, 4) != VERSION {
            return Err(bad());
        }
        let (count, path_len, names_len) =
            (le32(&raw, 8) as usize, le32(&raw, 0x38) as usize, le32(&raw, 0x3c) as usize);
        let table_at = (HEADER + path_len).div_ceil(8) * 8;
        let names_at = table_at + count * ENTRY;
        if raw.len() != names_at + names_len {
            return Err(bad());
        }
        let nup = PathBuf::from(std::str::from_utf8(&raw[HEADER..HEADER + path_len]).map_err(|_| bad())?);
        let mut entries = Vec::with_capacity(count);
        for k in 0..count {
            let e = &raw[table_at + k * ENTRY..table_at + (k + 1) * ENTRY];
            let (no, nl) = (le32(e, 24) as usize, u16::from_le_bytes([e[28], e[29]]) as usize);
            let name =
                raw.get(names_at + no..names_at + no + nl).and_then(|n| std::str::from_utf8(n).ok()).ok_or_else(bad)?;
            entries.push(Entry {
                name: name.into(),
                offset: le64(e, 0),
                size: le64(e, 8),
                stored: le64(e, 16),
                codec: e[30],
            });
        }
        let gone = |why: String| {
            Error::player(
                "nup_moved",
                format!(
                    "The game reads its files from your .nup {}, which {why}. Build again from the .nup where it is now.",
                    nup.display()
                ),
            )
        };
        let file = File::open(&nup).map_err(|_| gone("is not there".into()))?;
        let mut head = [0u8; 0x80];
        let n = read_at(&file, &mut head, 0).at(&nup)?;
        let len = file.metadata().at(&nup)?.len();
        if n < 0x80 || len != le64(&raw, 0x10) || head[24..56] != raw[0x18..0x38] {
            return Err(gone("is not the one the game was built from".into()));
        }
        let unpacked = path.parent().unwrap_or(Path::new(".")).join(UNPACKED_DIR);
        Ok(Index { nup, unpacked, file, entries })
    }

    /// The .nup it reads.
    pub fn nup(&self) -> &Path {
        &self.nup
    }

    /// Every file, by name.
    pub fn entries(&self) -> &[Entry] {
        &self.entries
    }

    /// The file `rel` names, if there is one.
    pub fn find(&self, rel: &str) -> Option<&Entry> {
        self.entries.binary_search_by(|e| e.name.as_str().cmp(rel)).ok().map(|i| &self.entries[i])
    }

    /// Whether `rel` is a folder of the romfs.
    pub fn is_dir(&self, rel: &str) -> bool {
        let prefix = format!("{}/", rel.trim_end_matches('/'));
        let i = self.entries.partition_point(|e| e.name.as_str() < prefix.as_str());
        rel.is_empty() || self.entries.get(i).is_some_and(|e| e.name.starts_with(&prefix))
    }

    /// A whole file's bytes.
    pub fn read(&self, rel: &str) -> Result<Vec<u8>> {
        let e = self.find(rel).ok_or_else(|| Error::format("romfs", format!("no file {rel}")))?;
        if e.codec == 1 {
            let mut p = self.unpacked.clone();
            p.extend(e.name.split('/'));
            return std::fs::read(&p).at(&p);
        }
        let mut data = vec![0u8; e.size as usize];
        let n = read_at(&self.file, &mut data, e.offset).at(&self.nup)?;
        if n != data.len() {
            return Err(Error::format(self.nup.display().to_string(), format!("{rel} is cut short")));
        }
        Ok(data)
    }
}

fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(b[at..at + 4].try_into().unwrap_or_default())
}

fn le64(b: &[u8], at: usize) -> u64 {
    u64::from_le_bytes(b[at..at + 8].try_into().unwrap_or_default())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::nup::tests::{sample, scratch};

    #[test]
    fn a_kind_is_its_last_part_and_extension() {
        assert_eq!(kind_suffix("Wall_Alb.bntx.zs"), "_Alb.bntx.zs");
        assert_eq!(kind_suffix("Rock01_Nrm2.bntx.zs"), "_Nrm2.bntx.zs");
        assert_eq!(kind_suffix("plain.bntx.zs"), ".bntx.zs");
        assert_eq!(kind_suffix("x_1.zs"), ".zs");
        assert_eq!(kind_suffix("noext"), "");
    }

    #[test]
    fn stand_ins_rank_by_name_then_size() {
        let listing: Vec<(String, u64)> =
            [("Wall_Alb.bntx.zs", 10), ("Wall2_Alb.bntx.zs", 50), ("Wallx_Alb.bntx.zs", 12), ("Wall_Nrm.bntx.zs", 10)]
                .iter()
                .map(|(n, s)| (n.to_string(), *s))
                .collect();
        assert_eq!(
            rank_stand_ins("Wall_Alb.bntx.zs", 10, &listing, &|_| false),
            ["Wallx_Alb.bntx.zs", "Wall2_Alb.bntx.zs"]
        );
        assert_eq!(
            rank_stand_ins("Wall_Alb.bntx.zs", 10, &listing, &|n| n == "Wallx_Alb.bntx.zs"),
            ["Wall2_Alb.bntx.zs"]
        );
    }

    #[test]
    fn an_index_reads_the_romfs_from_the_package() {
        let d = scratch("romfs-index");
        let p = d.join("game.nup");
        std::fs::write(&p, sample().build()).unwrap();
        let nup = Nup::open(&p).unwrap();
        let t = nup.pick_title(None).unwrap().clone();
        let made = index(&nup, &t, &d, &mut |_| {}).unwrap();
        assert_eq!(
            made.stand_ins,
            [StandIn { damaged: "Model/Wall_Alb.bntx.zs".into(), with: Some("Model/Wall2_Alb.bntx.zs".into()) }]
        );
        let idx = Index::open(&d.join(INDEX_FILE)).unwrap();
        assert!(idx.read("big.bin").unwrap() == crate::testdata::text(), "a zstd-stored file decoded");
        assert_eq!(idx.read("Pack/ZsDic.pack.zs").unwrap()[..4], crate::zstd::MAGIC);
        assert_eq!(idx.read("Model/Wall_Alb.bntx.zs").unwrap(), idx.read("Model/Wall2_Alb.bntx.zs").unwrap());
        assert!(idx.is_dir("Pack") && idx.is_dir("System/Resource") && !idx.is_dir("Pac") && !idx.is_dir("big.bin"));
        assert_eq!(idx.read("System/Resource/empty.txt").unwrap().len(), 0);
        // another package at that path: said, not read
        let mut other = sample();
        other.titles[1].3.pop();
        std::fs::write(&p, other.build()).unwrap();
        assert!(matches!(Index::open(&d.join(INDEX_FILE)), Err(Error::Player { code: "nup_moved", .. })));
        std::fs::remove_file(&p).unwrap();
        assert!(matches!(Index::open(&d.join(INDEX_FILE)), Err(Error::Player { code: "nup_moved", .. })));
        std::fs::remove_dir_all(&d).unwrap();
    }

    /// host/romfs_index.c, built with the C compiler on the PATH (`cc`, or `CC`), reads the same bytes as the folder an
    /// extraction makes, from four threads (tests/romfs_index_test.c). Left out where there is no compiler.
    #[cfg(unix)]
    #[test]
    fn the_host_s_reader() {
        let cc = std::env::var("CC").unwrap_or_else(|_| "cc".into());
        if std::process::Command::new(&cc).arg("--version").output().is_err() {
            eprintln!("the_host_s_reader: no C compiler ({cc}): left out");
            return;
        }
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..");
        let d = scratch("romfs-host");
        let p = d.join("game.nup");
        std::fs::write(&p, sample().build()).unwrap();
        let nup = Nup::open(&p).unwrap();
        let t = nup.pick_title(None).unwrap().clone();
        let game = d.join("game");
        std::fs::create_dir_all(&game).unwrap();
        index(&nup, &t, &game, &mut |_| {}).unwrap();
        let reference = d.join("x");
        let got = crate::nup::extract(&nup, &t, &reference, Some(Part::Romfs), &mut |_| {}).unwrap();
        crate::checks::stand_in_folder(&reference, &reference.join("romfs"), &got.damaged).unwrap();
        let names: Vec<String> =
            Index::open(&game.join(INDEX_FILE)).unwrap().entries().iter().map(|e| e.name.clone()).collect();
        std::fs::write(d.join("list.txt"), names.join("\n") + "\n").unwrap();
        let exe = d.join("romfs_index_test");
        let built = std::process::Command::new(&cc)
            .args(["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread"])
            .arg(repo.join("tests/romfs_index_test.c"))
            .arg(repo.join("host/romfs_index.c"))
            .arg("-o")
            .arg(&exe)
            .status()
            .unwrap();
        assert!(built.success(), "the C reader builds");
        let run = std::process::Command::new(&exe)
            .arg(game.join(INDEX_FILE))
            .arg(reference.join("romfs"))
            .arg(d.join("list.txt"))
            .output()
            .unwrap();
        let out = String::from_utf8_lossy(&run.stdout);
        assert!(run.status.success(), "{out}{}", String::from_utf8_lossy(&run.stderr));
        assert!(
            out.contains(&format!("ok {} files", names.len()))
                && out.contains("  Pack/\n")
                && out.contains("  big.bin\n"),
            "{out}"
        );
        // another .nup where the index's was: refused with its code
        let mut other = sample();
        other.titles[1].3.pop();
        std::fs::write(&p, other.build()).unwrap();
        let run = std::process::Command::new(&exe)
            .arg(game.join(INDEX_FILE))
            .arg(reference.join("romfs"))
            .arg(d.join("list.txt"))
            .output()
            .unwrap();
        assert!(!run.status.success() && String::from_utf8_lossy(&run.stderr).contains("nup_moved:"));
        std::fs::remove_dir_all(&d).unwrap();
    }
}
