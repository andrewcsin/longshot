//! Where a profile's mod's files come from: each entry of `profile.json`'s `"mods"` is one of two kinds
//! (docs/dev/reference/profiles.md's "Mods"), and the loader reads either through [`ModFiles`]:
//!
//! - a **manual mod**, `{ "id", "path": "mods/<name>", "on" }`: a folder the player put in the profile's `mods/`
//!   ([`Entry::Manual`]; its files [`Folder`]'s, read from `<profile>/mods/<name>`);
//! - a **source mod**, `{ "id", "version", "hash", "on" }`: a version the builder installed into the mod store, in its
//!   cache's `mods/` ([`Entry::Source`]; its files the store's, [`ModStore`]). The mod store's reader comes with the
//!   modtool's `mod-store` crate, which implements [`ModStore`]; until then the game has [`NoStore`], and a source mod
//!   is said in the log to be not readable yet and left out.
//!
//! Any other key of an entry is kept as it is written (`super::list`).

use std::path::{Path, PathBuf};
use std::sync::Arc;

use super::list::ListMod;
use crate::disk::{Disk, EntryKind};

/// The most bytes of one file of a source mod unpacked.
pub const FILE_MAX: usize = 256 << 20;

/// The files of one mod, wherever they are kept.
pub trait ModFiles {
    /// Its files' names (`/` between parts; folders left out), sorted.
    fn names(&self) -> Vec<String>;
    /// One file of it, at most `limit` bytes.
    ///
    /// # Errors
    /// Why it cannot be read.
    fn read(&self, name: &str, limit: usize) -> Result<Vec<u8>, String>;
}

/// The mod store: a source mod's files by its id, version and hash.
pub trait ModStore: Send + Sync {
    /// The files of `id` at `version`, whose record's hash is `hash`.
    ///
    /// # Errors
    /// Why they cannot be read (not installed, the hash not the record's, the store not there).
    fn open(&self, id: &str, version: &str, hash: &str) -> Result<Box<dyn ModFiles>, String>;
}

/// No mod store in this build: every source mod cannot be read yet.
#[derive(Debug, Default, Clone, Copy)]
pub struct NoStore;

impl ModStore for NoStore {
    fn open(&self, _id: &str, _version: &str, _hash: &str) -> Result<Box<dyn ModFiles>, String> {
        Err("source mods (the mod store's) cannot be read by this build yet".into())
    }
}

/// What a profile's entry stands for.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Entry {
    /// A manual mod: the folder `<profile>/mods/<name>`.
    Manual {
        /// The folder's name in `mods/`.
        name: String,
    },
    /// A source mod in the mod store.
    Source {
        /// Its version.
        version: String,
        /// Its record's hash.
        hash: String,
    },
    /// Neither: why (said in the log; the entry is kept).
    Bad(&'static str),
}

impl Entry {
    /// The kind of `m`: a `"path"` makes it a manual mod (`mods/<one plain name>`, nothing else), else a `"version"`
    /// and a `"hash"` a source mod.
    #[must_use]
    pub fn of(m: &ListMod) -> Entry {
        if let Some(path) = m.string("path") {
            let Some(path) = path else { return Entry::Bad("its \"path\" is not a string") };
            let name = path.strip_prefix("mods/").unwrap_or_default();
            if name.is_empty() || name.contains(['/', '\\']) || !crate::disk::part_ok(name) {
                return Entry::Bad("its \"path\" is not mods/<a folder's name>");
            }
            return Entry::Manual { name: name.to_owned() };
        }
        match (m.string("version"), m.string("hash")) {
            (Some(Some(version)), Some(Some(hash))) if !version.is_empty() && !hash.is_empty() => {
                Entry::Source { version, hash }
            }
            (None, None) => Entry::Bad("it has neither a \"path\" nor a \"version\" and a \"hash\""),
            _ => Entry::Bad("its \"version\" or \"hash\" is not a string"),
        }
    }
}

/// A manual mod's files: a folder.
pub struct Folder {
    disk: Arc<dyn Disk>,
    root: PathBuf,
}

/// How deep a manual mod's files are looked for.
const FOLDER_DEPTH: usize = 16;

impl Folder {
    /// The folder `root`'s files, through `disk`.
    #[must_use]
    pub fn new(disk: Arc<dyn Disk>, root: impl Into<PathBuf>) -> Folder {
        Folder { disk, root: root.into() }
    }

    /// The manual mod `name` of the profile in `profile`: `<profile>/mods/<name>`.
    #[must_use]
    pub fn manual(disk: Arc<dyn Disk>, profile: &Path, name: &str) -> Folder {
        Folder::new(disk, profile.join(profile_mods::MODS).join(name))
    }

    /// The folder.
    #[must_use]
    pub fn root(&self) -> &Path {
        &self.root
    }

    fn walk(&self, dir: &Path, rel: &str, depth: usize, out: &mut Vec<String>) {
        let Some(entries) = self.disk.list(dir) else { return };
        for e in entries {
            let Some(name) = e.name else { continue };
            let sub = if rel.is_empty() { name.clone() } else { format!("{rel}/{name}") };
            match e.kind {
                EntryKind::File => out.push(sub),
                EntryKind::Dir if depth < FOLDER_DEPTH => self.walk(&dir.join(&name), &sub, depth + 1, out),
                _ => {}
            }
        }
    }
}

impl ModFiles for Folder {
    fn names(&self) -> Vec<String> {
        let mut out = Vec::new();
        self.walk(&self.root, "", 0, &mut out);
        out.sort();
        out
    }

    fn read(&self, name: &str, limit: usize) -> Result<Vec<u8>, String> {
        self.disk.read_inside(&self.root, name, limit).map_err(|e| e.to_string())
    }
}

/// The folder a source mod's files are put in to be loaded like a folder: `<cache>/sources/<hash, its plain
/// characters>`; `None` for a hash with none.
#[must_use]
pub fn unpacked_dir(cache: &Path, hash: &str) -> Option<PathBuf> {
    let plain: String = hash.chars().filter(char::is_ascii_alphanumeric).take(80).collect();
    (!plain.is_empty()).then(|| cache.join("sources").join(plain))
}

/// `files` written under `to` (once: a folder already there is the same hash's, and is kept), through `disk`.
///
/// # Errors
/// What could not be read or written.
pub fn unpack(disk: &dyn Disk, files: &dyn ModFiles, to: &Path, limit: usize) -> Result<(), String> {
    if disk.kind(&to.join("mod.json")) == Some(EntryKind::File) {
        return Ok(());
    }
    for name in files.names() {
        let parts = crate::disk::rel_ok(&name).map_err(|e| format!("{name}: {e}"))?;
        let data = files.read(&name, limit)?;
        let path = parts.iter().fold(to.to_path_buf(), |p, part| p.join(part));
        if let Some(dir) = path.parent()
            && !disk.make_dirs(dir)
        {
            return Err(format!("{} cannot be made", dir.display()));
        }
        if !disk.write_atomic(&path, &data) {
            return Err(format!("{} cannot be written", path.display()));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::disk::MemDisk;

    fn entry(json: &str) -> Entry {
        let l = super::super::list::ModsList::parse(format!("{{\"mods\":[{json}]}}").as_bytes()).unwrap();
        Entry::of(&l.mods[0])
    }

    #[test]
    fn an_entry_is_a_manual_mod_or_a_source_mod() {
        assert_eq!(entry(r#"{"id":"a/b","path":"mods/b","on":true}"#), Entry::Manual { name: "b".into() });
        assert_eq!(
            entry(r#"{"id":"a/b","version":"1.2.0","hash":"sha256:00","on":true}"#),
            Entry::Source { version: "1.2.0".into(), hash: "sha256:00".into() }
        );
        for bad in [
            r#"{"id":"a/b","path":"elsewhere/b"}"#,
            r#"{"id":"a/b","path":"mods/x/y"}"#,
            r#"{"id":"a/b","path":"mods/.."}"#,
            r#"{"id":"a/b","path":"mods/"}"#,
            r#"{"id":"a/b","path":1}"#,
            r#"{"id":"a/b"}"#,
            r#"{"id":"a/b","version":"1.0.0"}"#,
            r#"{"id":"a/b","version":1,"hash":"h"}"#,
        ] {
            assert!(matches!(entry(bad), Entry::Bad(_)), "{bad}");
        }
    }

    #[test]
    fn a_manual_mods_files_are_its_folders() {
        let disk = Arc::new(MemDisk::new());
        disk.put("/p/mods/b/mod.json", "{}");
        disk.put("/p/mods/b/romfs/x.bin", "x");
        disk.put("/p/mods/other/mod.json", "{}");
        let f = Folder::manual(disk.clone(), Path::new("/p"), "b");
        assert_eq!(f.root(), Path::new("/p/mods/b"));
        assert_eq!(f.names(), ["mod.json", "romfs/x.bin"]);
        assert_eq!(f.read("romfs/x.bin", 16).unwrap(), b"x");
        assert!(f.read("../other/mod.json", 16).is_err(), "only inside its folder");
    }

    #[test]
    fn no_store_reads_no_source_mod() {
        let why = NoStore.open("a/b", "1.0.0", "sha256:00").err().unwrap();
        assert!(why.contains("cannot be read by this build yet"), "{why}");
    }

    #[test]
    fn a_source_mods_files_are_unpacked_once() {
        let store = Arc::new(MemDisk::new());
        store.put("/s/mod.json", "{\"id\":\"a/b\"}");
        store.put("/s/romfs/x.bin", "x");
        let files = Folder::new(store, "/s");
        let disk = MemDisk::new();
        let to = unpacked_dir(Path::new("/g/modcache"), "sha256:AB/..").unwrap();
        assert_eq!(to, Path::new("/g/modcache/sources/sha256AB"));
        unpack(&disk, &files, &to, 1 << 20).unwrap();
        assert_eq!(disk.text(to.join("romfs/x.bin")).as_deref(), Some("x"));
        disk.put(to.join("romfs/x.bin"), "kept");
        unpack(&disk, &files, &to, 1 << 20).unwrap();
        assert_eq!(disk.text(to.join("romfs/x.bin")).as_deref(), Some("kept"), "the same hash: kept");
        assert_eq!(unpacked_dir(Path::new("/c"), "::"), None);
    }
}
