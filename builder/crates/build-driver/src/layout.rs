//! Where a build reads and writes: the builder's tree, the work folder, the stores.
//!
//! ```text
//! <cache>/                         the per-user cache (LONGSHOT_CACHE; else %LOCALAPPDATA%\Longshot\Builder on
//!                                  Windows, $XDG_CACHE_HOME/longshot-builder or ~/.cache/longshot-builder elsewhere)
//!   work/<game folder's id>/       a game folder's work folder (--work names another)
//!     longshot-builder.lock          one build at a time (build_core::lock)
//!     exefs/                       the game's code modules as read (made again by every build)
//!     image/                       image.bin, image.json: the read stage's
//!     gen/                         the lift's (builder/README.md, "The gen/ folder")
//!     build/                       the compile's: objects, the executable, the renderer, compile_state.json
//!     build_times.json             the builds' times
//!     build.log                    the last build's log
//!     game_folder.txt              the game folder it builds: a work folder whose game folder is gone is let go
//!   store/                         shared by every work folder (--store or LONGSHOT_STORE names another)
//!     compile/v1/objects, manifests  the object store (build_compile::store, its layout's version), by key
//!     lifts/<key>/                 whole lifts by key, hard-linked (the lift's own store)
//!   sources/<hash>/                a release's carried tree, unpacked (crate::sources), its tools linked in
//!   tools/<name>-<hash>/           each carried tool once, for every release that carries it
//!   runtimes/                      the upscalers' vendor files, by their SHA-256 (crate::runtimes)
//! ```
//!
//! The stores live outside the builder's install folder and every work folder, so a new builder release finds them
//! and reuses what its keys still match (each key is of exactly what made its object or unit, never of a path, the
//! builder's version or the build's options as a whole); and a game folder of its own per work folder, so two game
//! folders never wait on each other's lock or undo each other's lift.

use build_core::{Error, Result};
use std::path::{Path, PathBuf};

/// The per-user cache: `LONGSHOT_CACHE`, else the system's cache folder's `longshot-builder`. `get` gives each
/// variable as the system has it ([`crate::env_os`]: a home folder whose name is not Unicode is still one).
pub fn cache_root<S: Into<std::ffi::OsString>>(get: impl Fn(&str) -> Option<S>) -> PathBuf {
    let set = |k: &str| {
        let v: std::ffi::OsString = get(k)?.into();
        let v = match v.to_str() {
            Some(s) => s.trim().into(),
            None => v,
        };
        (!v.is_empty()).then(|| PathBuf::from(v))
    };
    if let Some(p) = set("LONGSHOT_CACHE") {
        return p;
    }
    if cfg!(windows) {
        let base = set("LOCALAPPDATA").or_else(|| set("USERPROFILE").map(|h| h.join("AppData").join("Local")));
        return base.unwrap_or_else(|| PathBuf::from(".")).join("Longshot").join("Builder");
    }
    set("XDG_CACHE_HOME")
        .or_else(|| set("HOME").map(|h| h.join(".cache")))
        .unwrap_or_else(|| PathBuf::from("."))
        .join("longshot-builder")
}

/// The work folder of game folder `out` in the cache: named by a hash of its absolute path, so each game folder keeps
/// its own lift and objects, and finds them at its next build.
pub fn default_work(cache: &Path, out: &Path) -> PathBuf {
    let abs = std::path::absolute(out).unwrap_or_else(|_| out.to_path_buf());
    let mut text = abs.to_string_lossy().replace('\\', "/");
    if cfg!(windows) {
        text = text.to_lowercase(); // (one folder, however its case is typed)
    }
    let id = build_core::key::fingerprint(text.trim_end_matches('/').as_bytes());
    let name: String = abs
        .file_name()
        .map(|n| n.to_string_lossy().chars().filter(|c| c.is_ascii_alphanumeric() || *c == '-').take(24).collect())
        .unwrap_or_default();
    cache.join("work").join(if name.is_empty() { id } else { format!("{name}-{id}") })
}

/// The note in a work folder of the game folder it builds.
pub const GAME_NOTE: &str = "game_folder.txt";

/// How long a work folder whose game folder is gone is kept (it may be a build in progress into a new folder).
pub const ORPHAN_AFTER: std::time::Duration = std::time::Duration::from_secs(86_400);

/// The work folders of `works` (the cache's `work/`; bar `current`) whose game folder is gone (no build record in it), none used for
/// a day and none held by a build: removed, their names said. A work folder holds the lift and the build of a game
/// folder (gigabytes) and has no use without it. Nothing here stops a build.
pub fn prune_work(works: &Path, current: &Path, record: &str) -> Vec<String> {
    let mut gone = Vec::new();
    let Ok(entries) = std::fs::read_dir(works) else { return gone };
    let now = std::time::SystemTime::now();
    for e in entries.flatten() {
        let dir = e.path();
        if dir == current || !dir.is_dir() || e.file_name().to_string_lossy().starts_with(GONE) {
            continue;
        }
        let Ok(out) = std::fs::read_to_string(dir.join(GAME_NOTE)) else { continue };
        let out = PathBuf::from(out.trim());
        let used = ["build.log", GAME_NOTE]
            .iter()
            .filter_map(|f| std::fs::metadata(dir.join(f)).and_then(|m| m.modified()).ok())
            .max();
        let old = used.and_then(|t| now.duration_since(t).ok()).is_some_and(|a| a > ORPHAN_AFTER);
        // (gone: its record missing in a folder whose parent is there; a drive not plugged in, or a parent folder
        // moved, says nothing of the game folder)
        let parent_there = out.parent().is_some_and(|p| !p.as_os_str().is_empty() && p.is_dir());
        if out.as_os_str().is_empty() || !parent_there || out.join(record).is_file() || !old {
            continue;
        }
        // (moved aside while it is held, so a build starting in it meanwhile waits on the lock and then finds no
        // folder, which it makes again, never one being removed under it; then removed at leisure. Windows refuses
        // to move a folder with the lock's file open in it: there it is emptied while held, and moved aside once let
        // go, which fails, so nothing is removed, if a build took it in the moment between)
        let Ok(lock) = build_core::lock::WorkLock::take(&dir) else { continue };
        let aside = works.join(format!("{GONE}{}-{}", e.file_name().to_string_lossy(), std::process::id()));
        let moved = std::fs::rename(&dir, &aside).is_ok();
        let emptied = moved
            || std::fs::read_dir(&dir).is_ok_and(|entries| {
                entries.flatten().filter(|e| e.file_name() != build_core::lock::FILE).all(|e| {
                    let p = e.path();
                    if p.is_dir() && !p.is_symlink() {
                        build_core::fsx::remove_tree(&p).is_ok()
                    } else {
                        std::fs::remove_file(&p).is_ok()
                    }
                })
            });
        drop(lock);
        let aside_now = moved || (emptied && std::fs::rename(&dir, &aside).is_ok());
        if aside_now && build_core::fsx::remove_tree(&aside).is_ok() {
            gone.push(e.file_name().to_string_lossy().into_owned());
        }
    }
    // (what a removal stopped part way left aside)
    for e in std::fs::read_dir(works).into_iter().flatten().flatten() {
        if e.file_name().to_string_lossy().starts_with(GONE) {
            let _ = build_core::fsx::remove_tree(&e.path());
        }
    }
    gone
}

/// The start of a work folder's name while it is removed ([`prune_work`]).
const GONE: &str = ".gone-";

/// The stores' folder: `given`, else `LONGSHOT_STORE`, else the cache's `store/`.
pub fn store_root(given: Option<&Path>, cache: &Path, get: impl Fn(&str) -> Option<String>) -> PathBuf {
    given
        .map(Path::to_path_buf)
        .or_else(|| get("LONGSHOT_STORE").map(|v| v.trim().to_string()).filter(|v| !v.is_empty()).map(PathBuf::from))
        .unwrap_or_else(|| cache.join("store"))
}

/// A work folder's places.
#[derive(Clone, Debug)]
pub struct Work {
    /// The work folder.
    pub dir: PathBuf,
    /// The game's code modules as read.
    pub exefs: PathBuf,
    /// The image (the read stage's output, the lift's input).
    pub image: PathBuf,
    /// The lift's output.
    pub gen_dir: PathBuf,
    /// The compile's folder.
    pub build: PathBuf,
}

impl Work {
    /// The places of work folder `dir`.
    pub fn at(dir: impl Into<PathBuf>) -> Work {
        let dir = dir.into();
        Work {
            exefs: dir.join("exefs"),
            image: dir.join("image"),
            gen_dir: dir.join("gen"),
            build: dir.join("build"),
            dir,
        }
    }

    /// The builds' times.
    pub fn times(&self) -> PathBuf {
        self.dir.join("build_times.json")
    }

    /// The last build's log.
    pub fn log(&self) -> PathBuf {
        self.dir.join("build.log")
    }

    /// The finish's assets as made, laid out as the game folder (the finish puts them in).
    pub fn finish(&self) -> PathBuf {
        self.dir.join("finish")
    }
}

/// The stores' places.
#[derive(Clone, Debug)]
pub struct Stores {
    /// The stores' folder.
    pub root: PathBuf,
}

impl Stores {
    /// The object store's folder (build_compile's `Options::store`).
    pub fn compile(&self) -> PathBuf {
        self.root.join("compile")
    }

    /// The lifts' store (lift's `LiftOptions::store`).
    pub fn lifts(&self) -> PathBuf {
        self.root.join("lifts")
    }
}

/// Whether `dir` is the builder's tree: the game's sources the compile reads.
pub fn is_tree(dir: &Path) -> bool {
    ["host", "gpu/vk", "third_party", "assets"].iter().all(|d| dir.join(d).is_dir())
}

/// The builder's tree: `given`, else `LONGSHOT_ROOT`, else the sources the program carries, unpacked into the cache
/// (a release's: crate::sources), else the first folder at or above the program's own that is one (a checkout's
/// program is under `target/<profile>/`).
pub fn tree_root(given: Option<&Path>, get: impl Fn(&str) -> Option<String>) -> Result<PathBuf> {
    let named = given
        .map(Path::to_path_buf)
        .or_else(|| get("LONGSHOT_ROOT").map(|v| v.trim().to_string()).filter(|v| !v.is_empty()).map(PathBuf::from));
    if let Some(dir) = named {
        if is_tree(&dir) {
            return Ok(std::path::absolute(&dir).unwrap_or(dir));
        }
        return Err(Error::player(
            "tools_incomplete",
            format!("{} is not Longshot's tools (no host/, gpu/vk/, third_party/ and assets/ in it).", dir.display()),
        ));
    }
    let carried = crate::sources::embedded();
    if !carried.is_empty() {
        return Ok(crate::sources::unpack(carried, &cache_root(crate::env_os))?.dir);
    }
    let exe = std::env::current_exe().ok().and_then(|e| std::fs::canonicalize(e).ok());
    if let Some(found) = exe.as_deref().and_then(|e| e.ancestors().skip(1).find(|d| is_tree(d))) {
        return Ok(found.to_path_buf());
    }
    Err(Error::player(
        "tools_incomplete",
        "This longshot-builder carries no sources (a developer's build): name a checkout of Longshot with --root or \
         LONGSHOT_ROOT, or get a release's longshot-builder.",
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_work_folder_whose_game_folder_is_gone_goes_after_a_day() {
        let d = crate::scratch("layout-prune");
        let work = |name: &str, out: &Path, days: u64| {
            let w = d.join("work").join(name);
            std::fs::create_dir_all(&w).unwrap();
            std::fs::write(w.join(GAME_NOTE), out.display().to_string()).unwrap();
            let when = std::time::SystemTime::now() - std::time::Duration::from_secs(days * 86_400);
            std::fs::File::options().write(true).open(w.join(GAME_NOTE)).unwrap().set_modified(when).unwrap();
            w
        };
        let kept_game = d.join("Longshot");
        std::fs::create_dir_all(&kept_game).unwrap();
        std::fs::write(kept_game.join("longshot_builder.json"), "{}").unwrap();
        let (a, b, c) = (work("a", &d.join("gone"), 3), work("b", &kept_game, 3), work("c", &d.join("gone2"), 0));
        // (a game folder on a drive not there now: its parent is missing, so it is not called gone)
        let unplugged = work("unplugged", &d.join("no-such-drive/Longshot"), 3);
        let current = work("current", &d.join("gone3"), 3);
        assert_eq!(prune_work(&d.join("work"), &current, "longshot_builder.json"), ["a"]);
        assert!(!a.exists() && b.exists() && c.exists() && current.exists() && unplugged.exists());
        // (one a build holds is kept)
        let held = work("held", &d.join("gone4"), 3);
        let lock = build_core::lock::WorkLock::take(&held).unwrap();
        assert!(prune_work(&d.join("work"), &current, "longshot_builder.json").is_empty());
        drop(lock);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_work_folder_per_game_folder_and_the_stores_beside_them() {
        let env = |k: &str| (k == "HOME").then(|| "/home/p".to_string());
        let cache = cache_root(env);
        if !cfg!(windows) {
            assert_eq!(cache, Path::new("/home/p/.cache/longshot-builder"));
        }
        let a = default_work(&cache, Path::new("/games/Longshot"));
        let b = default_work(&cache, Path::new("/games/Longshot2"));
        assert_ne!(a, b);
        assert_eq!(a, default_work(&cache, Path::new("/games/Longshot/")));
        assert!(a.starts_with(cache.join("work")) && a.file_name().unwrap().to_string_lossy().starts_with("Longshot-"));
        assert_eq!(store_root(None, &cache, |_| None), cache.join("store"));
        assert_eq!(store_root(None, &cache, |_| Some("/s".into())), Path::new("/s"));
        assert_eq!(cache_root(|k| (k == "LONGSHOT_CACHE").then(|| "/c".to_string())), Path::new("/c"));
        #[cfg(unix)]
        {
            use std::os::unix::ffi::OsStringExt;
            // (a home folder whose name is not UTF-8: still the cache's place)
            let home = std::ffi::OsString::from_vec(b"/home/\xffp".to_vec());
            let cache = cache_root(|k| (k == "HOME").then(|| home.clone()));
            assert_eq!(cache, Path::new(&home).join(".cache/longshot-builder"));
        }
    }
}
