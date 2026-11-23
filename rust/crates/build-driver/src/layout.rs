//! Where a build reads and writes: the builder's tree, the work folder, the stores.
//!
//! ```text
//! <cache>/                         the per-user cache (LONGSHOT_CACHE; else %LOCALAPPDATA%\Longshot\Build on
//!                                  Windows, $XDG_CACHE_HOME/longshot-build or ~/.cache/longshot-build elsewhere)
//!   work/<game folder's id>/       a game folder's work folder (--work names another)
//!     longshot-build.lock          one build at a time (build_core::lock)
//!     exefs/                       the game's code modules as read (made again by every build)
//!     image/                       image.bin, image.json, exefs_patches.json: the read stage's
//!     gen/                         the lift's (rust/README.md, "The gen/ folder")
//!     build/                       the compile's: objects, the executable, the renderer, compile_state.json
//!     build_times.json             the builds' times
//!     build.log                    the last build's log
//!   store/                         shared by every work folder (--store or LONGSHOT_STORE names another)
//!     compile/objects, manifests   the object store (build_compile::store), by key
//!     lifts/<key>/                 whole lifts by key, hard-linked (the lift's own store)
//! ```
//!
//! The stores live outside the builder's install folder and every work folder, so a new builder release finds them
//! and reuses what its keys still match (each key is of exactly what made its object or unit, never of a path, the
//! builder's version or the build's options as a whole); and a game folder of its own per work folder, so two game
//! folders never wait on each other's lock or undo each other's lift.

use build_core::{Error, Result};
use std::path::{Path, PathBuf};

/// The per-user cache: `LONGSHOT_CACHE`, else the system's cache folder's `longshot-build`.
pub fn cache_root(get: impl Fn(&str) -> Option<String>) -> PathBuf {
    let set = |k: &str| get(k).map(|v| v.trim().to_string()).filter(|v| !v.is_empty()).map(PathBuf::from);
    if let Some(p) = set("LONGSHOT_CACHE") {
        return p;
    }
    if cfg!(windows) {
        let base = set("LOCALAPPDATA").or_else(|| set("USERPROFILE").map(|h| h.join("AppData").join("Local")));
        return base.unwrap_or_else(|| PathBuf::from(".")).join("Longshot").join("Build");
    }
    set("XDG_CACHE_HOME")
        .or_else(|| set("HOME").map(|h| h.join(".cache")))
        .unwrap_or_else(|| PathBuf::from("."))
        .join("longshot-build")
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
/// program is under `rust/target/<profile>/`).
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
        return Ok(crate::sources::unpack(carried, &cache_root(&get))?.dir);
    }
    let exe = std::env::current_exe().ok().and_then(|e| std::fs::canonicalize(e).ok());
    if let Some(found) = exe.as_deref().and_then(|e| e.ancestors().skip(1).find(|d| is_tree(d))) {
        return Ok(found.to_path_buf());
    }
    Err(Error::player(
        "tools_incomplete",
        "This longshot-build carries no sources (a developer's build): name a checkout of Longshot with --root or \
         LONGSHOT_ROOT, or get a release's longshot-build.",
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_work_folder_per_game_folder_and_the_stores_beside_them() {
        let env = |k: &str| (k == "HOME").then(|| "/home/p".to_string());
        let cache = cache_root(env);
        if !cfg!(windows) {
            assert_eq!(cache, Path::new("/home/p/.cache/longshot-build"));
        }
        let a = default_work(&cache, Path::new("/games/Longshot"));
        let b = default_work(&cache, Path::new("/games/Longshot2"));
        assert_ne!(a, b);
        assert_eq!(a, default_work(&cache, Path::new("/games/Longshot/")));
        assert!(a.starts_with(cache.join("work")) && a.file_name().unwrap().to_string_lossy().starts_with("Longshot-"));
        assert_eq!(store_root(None, &cache, |_| None), cache.join("store"));
        assert_eq!(store_root(None, &cache, |_| Some("/s".into())), Path::new("/s"));
        assert_eq!(cache_root(|k| (k == "LONGSHOT_CACHE").then(|| "/c".into())), Path::new("/c"));
    }
}
