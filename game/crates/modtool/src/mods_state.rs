//! What the game's next start makes of a profile's mods, read by the game's own loader without the game: `mod
//! installed`, `mod resolve`, `mod settings` and `mod build-state` all read it here, so a launcher shows what the game
//! will do and keeps no copy of its rules (the manifest's reader, the resolver, the trust, the builds' lists).
//!
//! [`read`] runs [`api::loader::Loader::offline`]'s scan, the game's start's finding part, over:
//!
//! - the files as the game reads them: the system's, with the builder's mod store laid over them
//!   ([`api::store_disk::StoreDisk`]), behind a disk that writes nothing ([`ReadOnly`]);
//! - the game folder the profile's next start plays ([`Places`]): `builds/<stamp>` of the version folder for the
//!   profile's code mods' stamp (`game_files::code_mods::mods_stamp`, the builder's play's own rule), else `builds/default`; its `system_mods/`,
//!   `mod_sites.txt`, `exefs_patches.txt` and `exefs_modules.txt` are what the last build of that folder left;
//! - the profile (`--profile`): its `profile.json`, `mods/` and `trust.json`, and its `settings.ini` (the options
//!   file: a system mod's old switch);
//! - this Longshot's built-in mods: the Rust ones ([`crate::native`]) and the build's table of the script ones.
//!
//! What the game knows only when it runs is not decided here: the API features its build has (`requires` is not
//! checked), its game build (`game.builds` is not), and a release it does not know (`longshot_version.txt` missing:
//! a mod's need of a release is not checked).

use std::cell::RefCell;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, PoisonError};

use api::disk::{Disk, DiskError, Entry, EntryKind, OsDisk};
use api::loader::{Loader, LoaderConfig};
use api::manifest::Version;
use api::settings::OptionsFile;

use game_files::code_mods;

use crate::cx::BuilderCx;

/// The files a profile's next start reads.
#[derive(Debug, Clone)]
pub(crate) struct Places {
    /// The profile (`--profile`), when there is one.
    pub(crate) profile: Option<PathBuf>,
    /// The version folder, when the builder knows one.
    pub(crate) version_dir: Option<PathBuf>,
    /// The game folder read (`builds/<stamp>`, else `builds/default`; a folder that is not there when there is no
    /// version folder).
    pub(crate) game_dir: PathBuf,
    /// The profile's code mods' stamp, the game folder's name (`None`: no code mod is taken, `builds/default`).
    pub(crate) stamp: Option<String>,
    /// The game folder of the stamp is there: a build was made for the profile's code mods as they are now.
    pub(crate) built: bool,
    /// The profile names its game files (its `profile.json`'s `"game"`), or there is no profile: `false` for a profile
    /// not set up yet, which nothing has been built for.
    pub(crate) game_named: bool,
    /// The builder's mod store (`<cache>/mods`).
    pub(crate) store: PathBuf,
    /// The options file the game reads (the profile's `settings.ini`, else the game folder's
    /// `longshot_options.ini`).
    pub(crate) options: PathBuf,
}

impl Places {
    /// The places of the builder's context, for the profile at `profile` (`None`: no profile, the system mods alone).
    pub(crate) fn of(cx: &BuilderCx<'_>, profile: Option<PathBuf>) -> Self {
        let stamp = profile.as_deref().and_then(code_mods::mods_stamp);
        let (game_dir, built) = match &cx.version_dir {
            Some(v) => {
                let want = code_mods::game_folder(v, stamp.as_deref());
                if want.is_dir() { (want, true) } else { (code_mods::game_folder(v, None), false) }
            }
            None => (cx.cache_dir.join("no-game-folder"), false),
        };
        let options = match &profile {
            Some(p) => p.join(profile_mods::SETTINGS),
            None => game_dir.join("longshot_options.ini"),
        };
        let game_named = profile.as_deref().is_none_or(names_game);
        Places {
            profile,
            version_dir: cx.version_dir.clone(),
            game_dir,
            stamp,
            built,
            game_named,
            store: mod_store::Store::in_cache(&cx.cache_dir).root().to_path_buf(),
            options,
        }
    }

    /// What a command says of them: `{profile, version_dir, folder, stamp, built}`, or `null` when the profile names
    /// no game files yet ([`Places::game_named`]).
    pub(crate) fn json(&self) -> serde_json::Value {
        if !self.game_named {
            return serde_json::Value::Null;
        }
        let s = |p: &Path| p.to_string_lossy().into_owned();
        serde_json::json!({
            "profile": self.profile.as_deref().map(s),
            "version_dir": self.version_dir.as_deref().map(s),
            "folder": self.version_dir.is_some().then(|| s(&self.game_dir)),
            "stamp": self.stamp,
            "built": self.built,
        })
    }
}

/// Whether the profile at `dir` names its game files: its `profile.json` reads and has a `"game"` (a launcher's Easy
/// Setup, or a play with `--game`, writes it).
fn names_game(dir: &Path) -> bool {
    launcher_profile::Profile::read(&dir.join(launcher_profile::FILE))
        .ok()
        .and_then(|p| p.game())
        .is_some_and(|g| !g.is_empty())
}

/// A profile's mods as the game's next start makes them.
pub(crate) struct ModsState {
    /// Where they were read.
    pub(crate) places: Places,
    /// The loader, scanned.
    pub(crate) loader: Loader,
    /// The files as the loader read them (read-only).
    pub(crate) disk: Arc<dyn Disk>,
}

impl std::fmt::Debug for ModsState {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("ModsState").field("places", &self.places).finish_non_exhaustive()
    }
}

thread_local! {
    /// The environment switches the loader's scan asks for, set for its run on this thread ([`switch`]).
    static SWITCHES: RefCell<Vec<(String, String)>> = const { RefCell::new(Vec::new()) };
}

/// The loader's switches: the mod store's folder alone (`LONGSHOT_MOD_STORE`, as the builder starts the game with
/// it); every other switch is not set.
fn switch(name: &str) -> Option<String> {
    SWITCHES.with(|s| s.borrow().iter().find(|(k, _)| k == name).map(|(_, v)| v.clone()))
}

/// Reads the profile's mods (`--profile`) as the game's next start would: the loader's scan, writing nothing.
pub(crate) fn read(cx: &BuilderCx<'_>) -> ModsState {
    read_with(cx, cx.profile_dir.clone(), &[])
}

/// [`read`] for the profile at `profile`, as if each mod of `switched` were switched as it says (`mod resolve --on
/// --off`: its `profile.json` read with those switches, an entry `{"id", "on"}` added for a mod it does not name; the
/// file itself is never written).
pub(crate) fn read_with(cx: &BuilderCx<'_>, profile: Option<PathBuf>, switched: &[(String, bool)]) -> ModsState {
    let places = Places::of(cx, profile);
    let os: Arc<dyn Disk> = Arc::new(OsDisk);
    let mut base: Arc<dyn Disk> = Arc::new(api::store_disk::StoreDisk::new(os, &places.store));
    if let Some(p) = places.profile.as_deref().filter(|_| !switched.is_empty()) {
        let path = p.join(profile_mods::FILE);
        let text = std::fs::read(&path).ok();
        if let Some(bytes) = switched_list(text.as_deref(), switched) {
            base = Arc::new(Overlay { inner: base, path, bytes });
        }
    }
    let disk: Arc<dyn Disk> = Arc::new(ReadOnly(base));
    let kept = Arc::clone(&disk);
    let release = places.version_dir.as_deref().and_then(crate::handle::resolve::longshot_release);
    let cfg = LoaderConfig {
        disk,
        packages: Arc::new(api::loader::ArchivePackages),
        options: Arc::new(IniFile::open(&places.options)),
        game_dir: places.game_dir.clone(),
        profile: places.profile.clone(),
        dev_mods: Vec::new(),
        cache_dir: places.game_dir.join("modcache"),
        // (not known: the highest, so no mod's need of a release refuses it)
        longshot: Some(release.unwrap_or_else(|| Version::new(65_535, 65_535, 65_535))),
        api: crate::handle::resolve::api_version(),
        game_build: None,
        features: Vec::new(),
        system_table: api::system::table(),
        native: crate::native::registry(),
        safe_start: false,
        switch,
        confined: || true,
        held_why: String::new,
        // (the launcher's own prompt accepts a mod's code: the warning is the one the Mods tab shows when it can)
        sandboxed: || false,
        trust_request: None,
    };
    let store = places.store.to_string_lossy().into_owned();
    SWITCHES.with(|s| *s.borrow_mut() = vec![(api::store_disk::SWITCH.to_owned(), store)]);
    let mut loader = Loader::offline(cfg);
    loader.scan();
    SWITCHES.with(|s| s.borrow_mut().clear());
    ModsState { places, loader, disk: kept }
}

/// A `profile.json`'s text with each of `switched`'s mods switched as it says (an entry `{"id", "on"}` added for one it
/// does not name). `None` when it is not a JSON object (the game reads it as it is: nothing is previewed).
fn switched_list(text: Option<&[u8]>, switched: &[(String, bool)]) -> Option<Vec<u8>> {
    let mut v: serde_json::Value = match text {
        Some(t) => serde_json::from_slice(t.strip_prefix(b"\xEF\xBB\xBF").unwrap_or(t)).ok()?,
        None => serde_json::json!({"v": 1}),
    };
    let o = v.as_object_mut()?;
    let mods = o.entry("mods").or_insert_with(|| serde_json::json!([]));
    let list = mods.as_array_mut()?;
    for (id, on) in switched {
        match list.iter_mut().find(|e| e["id"] == id.as_str()) {
            Some(e) => e["on"] = (*on).into(),
            None => list.push(serde_json::json!({"id": id, "on": on})),
        }
    }
    serde_json::to_vec(&v).ok()
}

/// A disk with one file's bytes in place of what the disk has (a previewed `profile.json`).
struct Overlay {
    inner: Arc<dyn Disk>,
    path: PathBuf,
    bytes: Vec<u8>,
}

impl Disk for Overlay {
    fn read(&self, path: &Path, limit: usize) -> Result<Vec<u8>, DiskError> {
        if path == self.path {
            return if self.bytes.len() > limit { Err(DiskError::TooLarge(limit)) } else { Ok(self.bytes.clone()) };
        }
        self.inner.read(path, limit)
    }
    fn read_inside(&self, root: &Path, rel: &str, limit: usize) -> Result<Vec<u8>, DiskError> {
        if root.join(rel) == self.path {
            return self.read(&self.path, limit);
        }
        self.inner.read_inside(root, rel, limit)
    }
    fn list(&self, dir: &Path) -> Option<Vec<Entry>> {
        self.inner.list(dir)
    }
    fn kind(&self, path: &Path) -> Option<EntryKind> {
        if path == self.path { Some(EntryKind::File) } else { self.inner.kind(path) }
    }
    fn meta(&self, path: &Path) -> Option<(u64, u64)> {
        self.inner.meta(path)
    }
    fn host_path(&self, path: &Path) -> PathBuf {
        self.inner.host_path(path)
    }
    fn write_atomic(&self, _path: &Path, _data: &[u8]) -> bool {
        false
    }
    fn write_in_place(&self, _path: &Path, _data: &[u8]) -> bool {
        false
    }
    fn rename(&self, _from: &Path, _to: &Path) -> bool {
        false
    }
    fn remove_file(&self, _path: &Path) -> bool {
        false
    }
    fn remove_dir(&self, _path: &Path) -> bool {
        false
    }
    fn make_dirs(&self, _path: &Path) -> bool {
        false
    }
}

/// The system's files, a whole-file write made on the disk itself (`build_core::fsx::write_atomic`): the tools run on
/// the stand-in host (`host-sys`'s `fake`), whose own whole-file write keeps the bytes in memory.
pub(crate) struct FileDisk(pub(crate) Arc<dyn Disk>);

impl Disk for FileDisk {
    fn read(&self, path: &Path, limit: usize) -> Result<Vec<u8>, DiskError> {
        self.0.read(path, limit)
    }
    fn read_inside(&self, root: &Path, rel: &str, limit: usize) -> Result<Vec<u8>, DiskError> {
        self.0.read_inside(root, rel, limit)
    }
    fn list(&self, dir: &Path) -> Option<Vec<Entry>> {
        self.0.list(dir)
    }
    fn kind(&self, path: &Path) -> Option<EntryKind> {
        self.0.kind(path)
    }
    fn meta(&self, path: &Path) -> Option<(u64, u64)> {
        self.0.meta(path)
    }
    fn host_path(&self, path: &Path) -> PathBuf {
        self.0.host_path(path)
    }
    fn write_atomic(&self, path: &Path, data: &[u8]) -> bool {
        build_core::fsx::write_atomic(path, data).is_ok()
    }
    fn write_in_place(&self, path: &Path, data: &[u8]) -> bool {
        self.0.write_in_place(path, data)
    }
    fn rename(&self, from: &Path, to: &Path) -> bool {
        self.0.rename(from, to)
    }
    fn remove_file(&self, path: &Path) -> bool {
        self.0.remove_file(path)
    }
    fn remove_dir(&self, path: &Path) -> bool {
        self.0.remove_dir(path)
    }
    fn make_dirs(&self, path: &Path) -> bool {
        self.0.make_dirs(path)
    }
}

/// A disk that reads and never writes: every write answers that it was not made.
pub(crate) struct ReadOnly(pub(crate) Arc<dyn Disk>);

impl Disk for ReadOnly {
    fn read(&self, path: &Path, limit: usize) -> Result<Vec<u8>, DiskError> {
        self.0.read(path, limit)
    }
    fn read_inside(&self, root: &Path, rel: &str, limit: usize) -> Result<Vec<u8>, DiskError> {
        self.0.read_inside(root, rel, limit)
    }
    fn list(&self, dir: &Path) -> Option<Vec<Entry>> {
        self.0.list(dir)
    }
    fn kind(&self, path: &Path) -> Option<EntryKind> {
        self.0.kind(path)
    }
    fn meta(&self, path: &Path) -> Option<(u64, u64)> {
        self.0.meta(path)
    }
    fn host_path(&self, path: &Path) -> PathBuf {
        self.0.host_path(path)
    }
    fn write_atomic(&self, _path: &Path, _data: &[u8]) -> bool {
        false
    }
    fn write_in_place(&self, _path: &Path, _data: &[u8]) -> bool {
        false
    }
    fn rename(&self, _from: &Path, _to: &Path) -> bool {
        false
    }
    fn remove_file(&self, _path: &Path) -> bool {
        false
    }
    fn remove_dir(&self, _path: &Path) -> bool {
        false
    }
    fn make_dirs(&self, _path: &Path) -> bool {
        false
    }
}

/// One line of an options file: a key's (`key=text`), or one kept as it is (no `=`: a comment, a blank).
#[derive(Debug, Clone, PartialEq, Eq)]
enum Line {
    Key(String, String),
    Other(String),
}

/// The options file (`longshot_options.ini`'s lines, the profile's `settings.ini`), as the renderer reads and writes
/// it: a key, `=`, its text, a line each; a line without `=` kept as it is. [`IniFile::save`] writes it back whole,
/// in place, every line in its order and a new key last, so the renderer's own lines stay as they are.
#[derive(Debug)]
pub(crate) struct IniFile {
    path: PathBuf,
    lines: Mutex<Vec<Line>>,
    crlf: bool,
    changed: Mutex<bool>,
}

impl IniFile {
    /// The file at `path` (none there: no lines).
    pub(crate) fn open(path: &Path) -> Self {
        let text = std::fs::read(path).map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default();
        let crlf = text.contains("\r\n");
        let body = text.strip_suffix('\n').unwrap_or(&text);
        let lines = if text.is_empty() {
            Vec::new()
        } else {
            body.split('\n')
                .map(|l| l.strip_suffix('\r').unwrap_or(l))
                .map(|l| match l.split_once('=') {
                    Some((k, v)) if !k.trim().is_empty() => Line::Key(k.trim().to_owned(), v.to_owned()),
                    _ => Line::Other(l.to_owned()),
                })
                .collect()
        };
        IniFile { path: path.to_path_buf(), lines: Mutex::new(lines), crlf, changed: Mutex::new(false) }
    }

    /// The file's text as it is now.
    fn text(&self) -> String {
        let nl = if self.crlf { "\r\n" } else { "\n" };
        let lines = self.lines.lock().unwrap_or_else(PoisonError::into_inner);
        let mut out = String::new();
        for l in lines.iter() {
            match l {
                Line::Key(k, v) => out.push_str(&format!("{k}={v}")),
                Line::Other(t) => out.push_str(t),
            }
            out.push_str(nl);
        }
        out
    }

    /// The file written again when a line changed, in place (a file the sandbox's rule names: a move over it would
    /// lose the rule).
    pub(crate) fn save(&self) -> std::io::Result<bool> {
        if !*self.changed.lock().unwrap_or_else(PoisonError::into_inner) {
            return Ok(false);
        }
        if let Some(dir) = self.path.parent() {
            std::fs::create_dir_all(dir)?;
        }
        launcher_profile::write_in_place(&self.path, self.text().as_bytes())?;
        Ok(true)
    }
}

impl OptionsFile for IniFile {
    fn line(&self, key: &str) -> Option<String> {
        let lines = self.lines.lock().unwrap_or_else(PoisonError::into_inner);
        // (a key twice: the renderer's reader keeps the last)
        lines.iter().rev().find_map(|l| match l {
            Line::Key(k, v) if k == key => Some(v.clone()),
            _ => None,
        })
    }

    fn set_line(&self, key: &str, text: &str) {
        let mut lines = self.lines.lock().unwrap_or_else(PoisonError::into_inner);
        let at = lines.iter().rposition(|l| matches!(l, Line::Key(k, _) if k == key));
        let changed = match at {
            Some(i) => {
                let was = std::mem::replace(&mut lines[i], Line::Key(key.to_owned(), text.to_owned()));
                was != lines[i]
            }
            None => {
                lines.push(Line::Key(key.to_owned(), text.to_owned()));
                true
            }
        };
        if changed {
            *self.changed.lock().unwrap_or_else(PoisonError::into_inner) = true;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testing::Scratch;

    #[test]
    fn the_options_file_keeps_every_other_line() {
        let s = Scratch::new("ini-keep");
        let p = s.write("settings.ini", "# mine\r\nfov=100\r\nvsync=1\r\n");
        let f = IniFile::open(&p);
        assert_eq!(f.line("fov").as_deref(), Some("100"));
        assert_eq!(f.line("nope"), None);
        assert!(!f.save().unwrap(), "nothing changed: not written");
        f.set_line("fov", "120");
        f.set_line("new_key", "1");
        assert!(f.save().unwrap());
        assert_eq!(std::fs::read_to_string(&p).unwrap(), "# mine\r\nfov=120\r\nvsync=1\r\nnew_key=1\r\n");
    }

    #[test]
    fn an_options_file_that_is_not_there_is_made() {
        let s = Scratch::new("ini-new");
        let p = s.path().join("p/settings.ini");
        let f = IniFile::open(&p);
        f.set_line("a", "1");
        assert!(f.save().unwrap());
        assert_eq!(std::fs::read_to_string(&p).unwrap(), "a=1\n");
    }

    #[test]
    fn a_read_only_disk_writes_nothing() {
        let s = Scratch::new("ro-disk");
        let d = ReadOnly(Arc::new(OsDisk));
        let p = s.path().join("x.txt");
        assert!(!d.write_atomic(&p, b"x"));
        assert!(!d.make_dirs(&s.path().join("d")));
        assert!(!p.exists());
    }
}
