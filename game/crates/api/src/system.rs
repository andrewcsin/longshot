//! System mods (`docs/modding/system-mods.md`): the mods that ship with Longshot, loaded before the player's,
//! under the ids `"system/<name>"`. They hold what no mod the player installs can: no permission prompt, and the
//! system-only permissions (`mods.inspect`, `mods.control`, `ipc`).
//!
//! Two kinds, both through the API alone:
//!
//! - **native**: a Rust crate implementing [`Mod`](crate::mods::Mod), registered at compile time (the registry of
//!   [`NativeMod`](crate::mods::NativeMod)s the loader is given, made from `game/mods/*`). Trusted by being in the
//!   binary.
//! - **script**: a folder of the game folder's `system_mods/<name>/`, installed by the build. Trust is never the
//!   manifest's own claim: a folder is a system mod only when its name is in the build's [`SystemTable`] and its files,
//!   every one of them, hash to that table's entry ([`tree_hash`]: sha256 over `"<rel>\n<sha256 of the file>\n"` for
//!   each file, sorted bytewise; a file added, changed or left out, a link, a folder copied in by hand, fails it). The
//!   hash is checked again before each start of the mod ([`verify`]), so files changed while the game runs are not run
//!   with its trust.
//!
//! With no mod of the player's and no system mod that loads without one (`always`), nothing here reads a file.
//! `HOS_SYSTEM_MODS_OFF` names system mods not looked at this run (`*`: none).
//!
//! `HOS_SYSTEM_MODS_DIR=<dir>` (development only, environment only: `longshot_env.txt` takes no `_DIR` switch) reads
//! the script system mods from `<dir>/<name>/` (a checkout's `game/mods`) instead of `system_mods/`: their sources as
//! they are, not hashed against the build's table (the table still says which names are system mods), and reloaded
//! by hot reload as a folder mod is ([`crate::watch`]). Native mods are compiled in and not changed by it.

/// The build's table of its system mods' folders (`SYSTEM_MODS`, `SYSTEM_IPC`), made by `build.rs` from `game/mods`
/// with the schema crate.
#[allow(missing_docs, clippy::all, clippy::pedantic)]
pub mod built {
    include!(concat!(env!("OUT_DIR"), "/system_mods.rs"));
}

use std::borrow::Cow;
use std::path::{Path, PathBuf};

use crate::disk::{Disk, EntryKind};

/// Files of one system mod, at most.
pub const FILES_MAX: usize = 256;
/// Folders deep, at most.
pub const DEPTH_MAX: usize = 8;
/// A file's bytes, at most.
pub const FILE_MAX: usize = 4 << 20;

/// One script system mod of the build, as the schema crate generates its entry from `game/mods/<name>/`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SystemEntry {
    /// Its folder's name: its id is `"system/<name>"`, installed as `<game>/system_mods/<name>`.
    pub name: Cow<'static, str>,
    /// Its shipped files' tree hash, 64 lower-case hex digits.
    pub sha256: Cow<'static, str>,
    /// On unless the player switched it off (its manifest's default).
    pub on: bool,
    /// Loads with no mod of the player's too (`"enabled": "always"`); else only beside one.
    pub always: bool,
    /// The player cannot switch it off.
    pub required: bool,
}

/// The build's table of script system mods, and the local endpoints they declare (the only ones the network engine
/// opens, whoever asks).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct SystemTable {
    /// Each script system mod.
    pub mods: Cow<'static, [SystemEntry]>,
    /// Every `"ipc"` pattern the system mods declare.
    pub ipc: Cow<'static, [Cow<'static, str>]>,
}

/// The build's table of its script system mods, from [`built`]: what the loader is given (the game's, and the tools'
/// reading of what the game will do).
#[must_use]
pub fn table() -> SystemTable {
    use built::{SYSTEM_ALWAYS, SYSTEM_IPC, SYSTEM_MODS, SYSTEM_ON, SYSTEM_REQUIRED};
    let mods: Vec<SystemEntry> = SYSTEM_MODS
        .iter()
        .map(|m| SystemEntry {
            name: m.name.into(),
            sha256: m.sha256.into(),
            on: m.flags & SYSTEM_ON != 0,
            always: m.flags & SYSTEM_ALWAYS != 0,
            required: m.flags & SYSTEM_REQUIRED != 0,
        })
        .collect();
    SystemTable { mods: mods.into(), ipc: SYSTEM_IPC.iter().map(|&p| p.into()).collect::<Vec<_>>().into() }
}

/// A built-in Rust mod's manifest from its embedded `mod.toml` ([`built::NATIVE_MANIFESTS`]): the reader's
/// ([`crate::manifest::native::parse`]); one it refuses (the game's build fails on it) is an empty manifest of its id,
/// which [`native_ok`] leaves out.
#[must_use]
pub fn native_manifest(name: &str, json: &str) -> crate::mods::Manifest {
    crate::manifest::native::parse(json).map_or_else(
        |_| crate::mods::Manifest {
            id: format!("system/{name}").into(),
            name: name.to_owned().into(),
            version: "0.0.0".into(),
            permissions: (&[][..]).into(),
            sites: (&[][..]).into(),
            settings: Vec::new().into(),
            enabled: crate::mods::Enabled::WithMods,
            required: false,
        },
        |n| n.manifest,
    )
}

/// Each built-in Rust mod whose `mod.toml` the reader takes: its folder's name, its `mod.toml` and that parsed.
pub fn native_ok()
-> impl Iterator<Item = (&'static str, &'static str, &'static std::sync::LazyLock<crate::mods::Manifest>)> {
    built::NATIVE_JSON
        .iter()
        .zip(built::NATIVE_MANIFESTS.iter())
        .filter(|((_, json), _)| crate::manifest::native::parse(json).is_ok())
        .map(|(&(name, json), parsed)| (name, json, parsed))
}

impl SystemTable {
    /// The entry of `name`.
    #[must_use]
    pub fn entry(&self, name: &str) -> Option<&SystemEntry> {
        self.mods.iter().find(|e| e.name == name)
    }
}

/// Why a folder is not the system mod it would be. Its code is stable.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SystemError {
    /// The name is not in the build's table.
    NotInTable,
    /// Its files cannot be hashed as shipped (why).
    Unreadable(String),
    /// Its files hash to another tree than the build's.
    Changed {
        /// The hash found.
        found: String,
        /// The build's.
        want: String,
    },
}

impl std::fmt::Display for SystemError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let head = |h: &str| h.chars().take(16).collect::<String>();
        match self {
            SystemError::NotInTable => f.write_str("it is not one of this Longshot's built-in mods"),
            SystemError::Unreadable(why) => {
                write!(f, "its files are not the ones this Longshot's build installed ({why})")
            }
            SystemError::Changed { found, want } => write!(
                f,
                "its files are not the ones this Longshot's build installed (their hash is {}, the build's {}): a file \
                 was changed, added or removed since",
                head(found),
                head(want)
            ),
        }
    }
}

impl std::error::Error for SystemError {}

impl SystemError {
    /// The stable code: 1 not in the table, 2 unreadable, 3 changed.
    #[must_use]
    pub fn code(&self) -> u16 {
        match self {
            SystemError::NotInTable => 1,
            SystemError::Unreadable(_) => 2,
            SystemError::Changed { .. } => 3,
        }
    }
}

/// A file of a folder as [`tree_hash`] read it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Kept {
    /// Its path in the folder, `/` between parts.
    pub rel: String,
    /// Its bytes.
    pub data: Vec<u8>,
}

fn walk(disk: &dyn Disk, dir: &Path, rel: &str, depth: usize, out: &mut Vec<String>) -> Result<(), String> {
    if depth > DEPTH_MAX {
        return Err(format!("it has more than {FILES_MAX} files or {DEPTH_MAX} folders deep"));
    }
    let Some(entries) = disk.list(dir) else { return Err("it holds a link, or a name too long to read".into()) };
    for e in entries {
        // (a link, a device, a name that cannot be read: it fails the hash; a dot file counts too: not shipped)
        let Some(name) = e.name.filter(|_| e.kind != EntryKind::Other) else {
            return Err("it holds a link, or a name too long to read".into());
        };
        let sub = if rel.is_empty() { name.clone() } else { format!("{rel}/{name}") };
        if e.kind == EntryKind::Dir {
            walk(disk, &dir.join(&name), &sub, depth + 1, out)?;
            continue;
        }
        if out.len() >= FILES_MAX {
            return Err(format!("it has more than {FILES_MAX} files or {DEPTH_MAX} folders deep"));
        }
        out.push(sub);
    }
    Ok(())
}

/// The tree hash of a folder's files (`nx2/system_mods.py` `tree_hash`), and each file's bytes as hashed when `keep`.
pub fn tree_hash(disk: &dyn Disk, folder: &Path, keep: bool) -> Result<(String, Vec<Kept>), String> {
    let mut rels = Vec::new();
    walk(disk, folder, "", 0, &mut rels)?;
    if rels.is_empty() {
        return Err("its folder is empty, or cannot be read".into());
    }
    rels.sort_unstable_by(|a, b| a.as_bytes().cmp(b.as_bytes()));
    let mut kept = Vec::with_capacity(rels.len());
    for rel in rels {
        // (read as a mod's module is read: inside its folder, never through a link, at every part of the path)
        let data = disk.read_inside(folder, &rel, FILE_MAX).map_err(|e| format!("{rel}: {e}"))?;
        kept.push(Kept { rel, data });
    }
    let hash = mods_stamp::tree_hash(kept.iter().map(|k| (k.rel.as_str(), k.data.as_slice())));
    if !keep {
        kept.clear();
    }
    Ok((hash, kept))
}

/// Whether `folder` is the system mod `name` of this build.
pub fn verify(disk: &dyn Disk, table: &SystemTable, folder: &Path, name: &str) -> Result<(), SystemError> {
    let e = table.entry(name).ok_or(SystemError::NotInTable)?;
    let (found, _) = tree_hash(disk, folder, false).map_err(SystemError::Unreadable)?;
    if found != e.sha256 {
        return Err(SystemError::Changed { found, want: e.sha256.to_string() });
    }
    Ok(())
}

/// The files of `folder` that hash to the build's entry for `name` (what a start runs with its trust: the
/// TypeScript compiled ahead from them), or none.
#[must_use]
pub fn trusted_files(disk: &dyn Disk, table: &SystemTable, folder: &Path, name: &str) -> Vec<Kept> {
    let Some(e) = table.entry(name) else { return Vec::new() };
    match tree_hash(disk, folder, true) {
        Ok((h, kept)) if h == e.sha256 => kept,
        _ => Vec::new(),
    }
}

/// Whether system mod `name` is switched off for this run: `HOS_SYSTEM_MODS_OFF` names it (or is `*`).
#[must_use]
pub fn switched_off(entry: &SystemEntry, switch: &dyn Fn(&str) -> Option<String>) -> bool {
    let Some(v) = switch("HOS_SYSTEM_MODS_OFF") else { return false };
    v.split([',', ' ']).filter(|p| !p.is_empty()).any(|p| p == "*" || p == entry.name)
}

/// One script system mod the scan looked at.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Scanned {
    /// Its id, `"system/<name>"`.
    pub id: String,
    /// Its folder.
    pub folder: PathBuf,
    /// Its table entry.
    pub entry: SystemEntry,
    /// Why it is refused, `None` when its files are the build's.
    pub refused: Option<String>,
}

/// The switch that reads the script system mods from a folder of sources (a checkout's `game/mods`).
pub const DIR_SWITCH: &str = "HOS_SYSTEM_MODS_DIR";

/// The folder `HOS_SYSTEM_MODS_DIR` names (set and not empty), else `None`: the installed `system_mods/`.
#[must_use]
pub fn source_dir(switch: &dyn Fn(&str) -> Option<String>) -> Option<PathBuf> {
    switch(DIR_SWITCH).filter(|v| !v.is_empty()).map(PathBuf::from)
}

/// What a scan of `system_mods/` found.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Scan {
    /// The table's mods looked at this start that are installed, in the table's order.
    pub found: Vec<Scanned>,
    /// The table's mods looked at and missing (their folder is not there).
    pub missing: Vec<String>,
    /// Folders there that are in no build's table: never read.
    pub strangers: Vec<String>,
    /// Read from `HOS_SYSTEM_MODS_DIR`'s folder of sources, unhashed ([`source_dir`]).
    pub dev: bool,
}

/// The script system mods of this start: with a mod of the player's (`player_mods`), every one of the table's; with
/// none (or Safe start's `always_only`), the ones that load without (`always`). Nothing is read when none is.
#[must_use]
pub fn scan(
    disk: &dyn Disk,
    table: &SystemTable,
    game_dir: &Path,
    player_mods: bool,
    always_only: bool,
    switch: &dyn Fn(&str) -> Option<String>,
) -> Scan {
    let looked = |e: &SystemEntry| !switched_off(e, switch) && (player_mods || e.always) && (!always_only || e.always);
    let mut out = Scan::default();
    if !table.mods.iter().any(looked) {
        return out; // (a game with no mods of the player's: nothing is read)
    }
    let dev = source_dir(switch);
    out.dev = dev.is_some();
    let base = dev.unwrap_or_else(|| game_dir.join("system_mods"));
    // (a folder of sources holds the native mods' folders too: only the installed folder has strangers)
    if !always_only && !out.dev && disk.kind(&base) == Some(EntryKind::Dir) {
        for e in disk.list(&base).unwrap_or_default() {
            let name = e.name.unwrap_or_default();
            if table.entry(&name).is_none() {
                out.strangers.push(name);
            }
        }
    }
    for e in table.mods.iter().filter(|&e| looked(e)) {
        let folder = base.join(e.name.as_ref());
        if disk.kind(&folder) != Some(EntryKind::Dir) {
            out.missing.push(e.name.to_string());
            continue;
        }
        let refused = if out.dev { None } else { verify(disk, table, &folder, &e.name).err().map(|x| x.to_string()) };
        out.found.push(Scanned { id: format!("system/{}", e.name), folder, entry: e.clone(), refused });
    }
    out
}

/// SHA-256 and lower-case hex, shared with the builder through `mods-stamp` (the mods' stamp hashes with them).
pub use mods_stamp::{hex, sha256};

#[cfg(test)]
mod tests {
    use super::*;
    use crate::disk::MemDisk;

    /// The builder installs a script system mod's shipped files (the schema crate's pick, build-driver's
    /// system_mod_files) and the table was hashed by the schema crate; the game hashes the installed folder with its
    /// own code here. The two must agree on every system mod of the tree, or the game refuses its own mods.
    #[test]
    fn the_games_hash_of_an_installed_system_mod_is_the_tables() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..");
        let out = Path::new(env!("OUT_DIR")).join("system-mods-installed");
        let _ = std::fs::remove_dir_all(&out);
        let folders = schema::system_mods::folders(&root).unwrap();
        for m in built::SYSTEM_MODS.iter() {
            let f = folders.iter().find(|f| f.name == m.name).expect("a folder of the table's");
            let dst = out.join(m.name);
            // (the files the builder installs: the folder's and its compiled effects, gen/shaders/mods)
            for (rel, from) in schema::system_mods::shipped(f).unwrap() {
                let to = rel.split('/').fold(dst.clone(), |p, part| p.join(part));
                std::fs::create_dir_all(to.parent().unwrap()).unwrap();
                std::fs::copy(from, &to).unwrap();
            }
            let (got, _) = tree_hash(&crate::disk::OsDisk, &dst, false).unwrap();
            assert_eq!(got, m.sha256, "system_mods/{}: the game's hash of the installed files", m.name);
        }
        let _ = std::fs::remove_dir_all(&out);
    }

    #[test]
    fn sha256_vectors() {
        assert_eq!(hex(&sha256(b"")), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        assert_eq!(hex(&sha256(b"abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        let long = vec![b'a'; 1000];
        assert_eq!(hex(&sha256(&long)), "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
    }

    fn table(sha: String) -> SystemTable {
        SystemTable {
            mods: vec![SystemEntry {
                name: "inspector".into(),
                sha256: sha.into(),
                on: true,
                always: false,
                required: false,
            }]
            .into(),
            ipc: Vec::new().into(),
        }
    }

    #[test]
    fn trusted_only_when_the_tree_is_the_builds() {
        let d = MemDisk::new();
        d.put("/g/system_mods/inspector/mod.toml", "api = \"0.1\"\n");
        d.put("/g/system_mods/inspector/src/main.ts", "x");
        d.put("/g/system_mods/stranger/mod.toml", "api = \"0.1\"\n");
        let folder = Path::new("/g/system_mods/inspector");
        // (the hash by its definition: each file's path and hash, sorted)
        let list = format!("mod.toml\n{}\nsrc/main.ts\n{}\n", hex(&sha256(b"api = \"0.1\"\n")), hex(&sha256(b"x")));
        let want = hex(&sha256(list.as_bytes()));
        assert_eq!(tree_hash(&d, folder, false).unwrap().0, want);
        let t = table(want);
        let none = |_: &str| None;
        let s = scan(&d, &t, Path::new("/g"), true, false, &none);
        assert_eq!(s.found.len(), 1);
        assert_eq!(s.found[0].refused, None);
        assert_eq!(s.strangers, ["stranger"]);
        assert!(scan(&d, &t, Path::new("/g"), false, false, &none).found.is_empty(), "with-mods: not without one");
        d.put("/g/system_mods/inspector/src/extra.ts", "y");
        assert_eq!(verify(&d, &t, folder, "inspector").unwrap_err().code(), 3);
        d.put_link("/g/system_mods/inspector/src/link.ts");
        assert_eq!(verify(&d, &t, folder, "inspector").unwrap_err().code(), 2);
        let off = |k: &str| (k == "HOS_SYSTEM_MODS_OFF").then(|| "discord,inspector".to_owned());
        assert!(scan(&d, &t, Path::new("/g"), true, false, &off).found.is_empty(), "HOS_SYSTEM_MODS_OFF names it");
    }

    #[test]
    fn the_dir_switch_reads_the_sources_unhashed() {
        let d = MemDisk::new();
        d.put("/g/system_mods/inspector/mod.toml", "api = \"0.1\"\n");
        d.put("/src/mods/inspector/mod.toml", "api = \"0.1\"\n");
        d.put("/src/mods/inspector/src/main.ts", "edited");
        d.put("/src/mods/crt/mod.toml", "api = \"0.1\"\n");
        let t = table("0".repeat(64));
        let dir = |k: &str| (k == DIR_SWITCH).then(|| "/src/mods".to_owned());
        let s = scan(&d, &t, Path::new("/g"), true, false, &dir);
        assert!(s.dev);
        assert_eq!(s.found.len(), 1);
        assert_eq!(s.found[0].folder, Path::new("/src/mods/inspector"), "the switch's folder, not system_mods/");
        assert_eq!(s.found[0].refused, None, "its sources are not hashed against the build's");
        assert!(s.strangers.is_empty(), "the native mods' folders beside it are no strangers");
        let empty = |k: &str| (k == DIR_SWITCH).then(String::new);
        assert!(!scan(&d, &t, Path::new("/g"), true, false, &empty).dev, "empty: the installed copies");
    }
}
