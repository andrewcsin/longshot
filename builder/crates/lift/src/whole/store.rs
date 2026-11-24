//! Lifts kept for other work folders: `<store>/<key>/` holds a gen/ folder's files, hard-linked (or copied where links
//! cannot be made), and `complete` last, so a lift that stopped half way is never taken. The lift writes every file
//! by a rename ([`build_core::fsx::write_atomic`]), so a link shared with the store is never changed in place.
//!
//! The store keeps lifts by their last use (`complete`'s time, made new when a lift is taken), as the object store
//! keeps its objects: every lift used in the last [`WINDOW`] (two weeks), within a size cap ([`cap`], 1 GB: a lift is
//! about 26 MB), the least recently used let go first, and always the newest and every lift a build is using now
//! ([`in_use`]). Profiles whose code mods differ and a version switched back to keep their lifts, where a fixed count
//! made each switch a lift again (5 s, and the units that changed compiled again).
//!
//! The store is shared by every work folder, so two builds of two game folders can save, prune and restore at once:
//! each does it holding the store's lock (`<store>/.lock`, waited for), and writes a lift being saved under a name of
//! its own (`<key>.<pid>.part`). What a save stopped part way left (another `.part`: under the lock, no one else is
//! writing one) goes at the next save. A build holds `<store>/<key>.use` (shared) for the lift it takes or makes, from
//! its key on, so another build's prune between its look and its take leaves it.

use build_core::{IoContext, Result, fsx};
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

/// How long a lift no build used is kept: the object store's two weeks.
pub const WINDOW: Duration = Duration::from_secs(14 * 86_400);
/// How many megabytes of lifts the store keeps, unless `LONGSHOT_LIFT_STORE_MB` says another size ([`cap`]).
pub const CAP_MB: u64 = 1024;
const COMPLETE: &str = "complete";
const LOCK: &str = ".lock";
const USE: &str = ".use";

/// How many bytes of lifts the store keeps: `LONGSHOT_LIFT_STORE_MB` (a whole number of MB: a developer's A/B keeps
/// more; 0 keeps only the newest and those in use), else [`CAP_MB`].
pub fn cap() -> u64 {
    cap_of(std::env::var("LONGSHOT_LIFT_STORE_MB").ok().as_deref())
}

fn cap_of(value: Option<&str>) -> u64 {
    value.and_then(|v| v.trim().parse::<u64>().ok()).unwrap_or(CAP_MB).saturating_mul(1 << 20)
}

/// The store held until the file is dropped, waiting for another build that holds it.
fn held(store: &Path) -> Result<std::fs::File> {
    std::fs::create_dir_all(store).at(store)?;
    let path = store.join(LOCK);
    let file = std::fs::OpenOptions::new().create(true).append(true).open(&path).at(&path)?;
    file.lock().at(&path)?;
    Ok(file)
}

fn use_file(store: &Path, key: &str) -> PathBuf {
    store.join(format!("{key}{USE}"))
}

/// The lift of `key` in use by this build until this is dropped: no prune lets it go meanwhile.
#[derive(Debug)]
pub struct InUse {
    _file: std::fs::File,
}

/// The lift of `key` marked in use (`<store>/<key>.use`, held shared: every build using it holds it).
pub fn in_use(store: &Path, key: &str) -> Result<InUse> {
    std::fs::create_dir_all(store).at(store)?;
    let path = use_file(store, key);
    let file = std::fs::OpenOptions::new().create(true).append(true).open(&path).at(&path)?;
    file.lock_shared().at(&path)?;
    Ok(InUse { _file: file })
}

/// Whether a build holds the lift of `key` ([`in_use`]); a mark no one holds is taken out with its lift.
fn used_now(store: &Path, key: &str) -> bool {
    let Ok(file) = std::fs::OpenOptions::new().append(true).open(use_file(store, key)) else { return false };
    matches!(file.try_lock(), Err(std::fs::TryLockError::WouldBlock))
}

/// The lift of `key` into `gen` from the store, if it has it whole: whether it did.
pub fn restore(store: &Path, key: &str, gen_dir: &Path) -> Result<bool> {
    let dir = store.join(key);
    if !dir.join(COMPLETE).is_file() {
        return Ok(false);
    }
    let _held = held(store)?;
    // (again, held: a prune may have taken it meanwhile)
    if !dir.join(COMPLETE).is_file() {
        return Ok(false);
    }
    for entry in std::fs::read_dir(gen_dir).at(gen_dir)? {
        let name = entry.at(gen_dir)?.file_name().to_string_lossy().into_owned();
        if name.starts_with("lifted_") && name.ends_with(".ll") {
            fsx::remove_file(&gen_dir.join(&name))?;
        }
    }
    for rel in fsx::files_under(&dir)? {
        if rel.as_os_str() != COMPLETE {
            fsx::link_or_copy(&dir.join(&rel), &gen_dir.join(&rel))?;
        }
    }
    // (touched: kept by last use)
    fsx::write_atomic(&dir.join(COMPLETE), key.as_bytes())?;
    Ok(true)
}

/// The lift in `gen` (of `key`) kept, and the store pruned to [`WINDOW`] and [`cap`] ([`prune`]).
pub fn save(store: &Path, key: &str, gen_dir: &Path) -> Result<()> {
    save_within(store, key, gen_dir, cap())
}

fn save_within(store: &Path, key: &str, gen_dir: &Path, cap: u64) -> Result<()> {
    let dir = store.join(key);
    let _held = held(store)?;
    if dir.join(COMPLETE).is_file() {
        // (lifted again, forced: its use is now)
        fsx::write_atomic(&dir.join(COMPLETE), key.as_bytes())?;
        return Ok(());
    }
    // (every .part is a save that stopped: no one else writes one while the lock is held)
    for e in std::fs::read_dir(store).at(store)?.flatten() {
        if e.file_name().to_string_lossy().ends_with(".part") {
            fsx::remove_tree(&e.path())?;
        }
    }
    let part = store.join(format!("{key}.{}.part", std::process::id()));
    fsx::link_tree(gen_dir, &part)?;
    fsx::write_atomic(&part.join(COMPLETE), key.as_bytes())?;
    fsx::remove_tree(&dir)?;
    std::fs::rename(&part, &dir).at(&dir)?;
    prune(store, key, SystemTime::now(), WINDOW, cap)?;
    Ok(())
}

/// A lift in the store: its key, its folder, its last use, and the bytes it alone holds.
struct Kept {
    key: String,
    dir: PathBuf,
    used: SystemTime,
    bytes: u64,
}

/// The store's lifts, the most recently used first, each with the bytes no lift used after it shares (the files a
/// lift kept unchanged are links of one file: letting the older go frees nothing of them).
fn listed(store: &Path) -> Result<Vec<Kept>> {
    let mut kept: Vec<Kept> = std::fs::read_dir(store)
        .at(store)?
        .filter_map(|e| e.ok())
        .filter_map(|e| {
            let used = std::fs::metadata(e.path().join(COMPLETE)).and_then(|m| m.modified()).ok()?;
            let key = e.file_name().to_string_lossy().into_owned();
            Some(Kept { key, dir: e.path(), used, bytes: 0 })
        })
        .collect();
    kept.sort_by(|a, b| b.used.cmp(&a.used).then_with(|| a.key.cmp(&b.key)));
    let mut seen = std::collections::HashSet::new();
    for k in &mut kept {
        for rel in fsx::files_under(&k.dir)? {
            let Ok(m) = std::fs::symlink_metadata(k.dir.join(&rel)) else { continue };
            #[cfg(unix)]
            let first = seen.insert((std::os::unix::fs::MetadataExt::dev(&m), std::os::unix::fs::MetadataExt::ino(&m)));
            #[cfg(not(unix))]
            let first = seen.insert((k.key.clone(), rel));
            if first {
                k.bytes += m.len();
            }
        }
    }
    Ok(kept)
}

/// The store's clean-up, under its lock: a lift no build used within `window` goes, then the least recently used
/// while the lifts come to more than `cap` bytes; never the newest, `current` (the lift just saved), nor one a build
/// holds ([`in_use`]). The keys let go.
fn prune(store: &Path, current: &str, now: SystemTime, window: Duration, cap: u64) -> Result<Vec<String>> {
    let kept = listed(store)?;
    let newest = kept.first().map(|k| k.key.clone());
    let kept_now = |k: &Kept| Some(&k.key) == newest.as_ref() || k.key == current || used_now(store, &k.key);
    let mut total: u64 = kept.iter().map(|k| k.bytes).sum();
    let mut gone = Vec::new();
    // (oldest first: past the window, or over the cap)
    for k in kept.iter().rev() {
        let old = now.duration_since(k.used).unwrap_or_default() > window;
        if !(old || total > cap) || kept_now(k) {
            continue;
        }
        fsx::remove_tree(&k.dir)?;
        let _ = std::fs::remove_file(use_file(store, &k.key));
        total -= k.bytes;
        gone.push(k.key.clone());
    }
    // (the marks of lifts gone that no build holds)
    for e in std::fs::read_dir(store).at(store)?.flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        if let Some(key) = name.strip_suffix(USE)
            && !key.is_empty()
            && !store.join(key).is_dir()
            && !used_now(store, key)
        {
            let _ = std::fs::remove_file(e.path());
        }
    }
    Ok(gone)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> std::path::PathBuf {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..");
        let target = std::env::var_os("CARGO_TARGET_DIR").map_or_else(|| root.join("target"), |t| root.join(t));
        let d = target.join("test-scratch").join(format!("lift-store-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    /// A store of lifts (key, a gen/ folder of 997 bytes, its last use that many days ago), all saved before any
    /// is aged (a save prunes).
    fn store_of(d: &Path, lifts: &[(&str, u64)]) -> PathBuf {
        let store = d.join("store");
        for (key, _) in lifts {
            let gen_dir = d.join(format!("gen-{key}"));
            std::fs::create_dir_all(&gen_dir).unwrap();
            std::fs::write(gen_dir.join("lifted_0.ll"), vec![b'x'; 997]).unwrap();
            save_within(&store, key, &gen_dir, u64::MAX).unwrap();
        }
        for (key, days) in lifts {
            aged(&store, key, *days);
        }
        store
    }

    fn aged(store: &Path, key: &str, days_ago: u64) {
        let t = SystemTime::now() - Duration::from_secs(days_ago * 86_400);
        std::fs::File::options().append(true).open(store.join(key).join(COMPLETE)).unwrap().set_modified(t).unwrap();
    }

    fn lifts(store: &Path) -> Vec<String> {
        let mut left: Vec<String> = std::fs::read_dir(store)
            .unwrap()
            .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
            .filter(|n| store.join(n).is_dir())
            .collect();
        left.sort();
        left
    }

    #[test]
    fn the_cap_is_the_variable_s_in_mb() {
        assert_eq!(cap_of(None), CAP_MB << 20);
        assert_eq!(cap_of(Some("6000")), 6000 << 20);
        assert_eq!(cap_of(Some("0")), 0);
        assert_eq!(cap_of(Some("x")), CAP_MB << 20);
    }

    #[test]
    fn a_save_sweeps_what_a_stopped_save_left_and_a_restore_takes_it_whole() {
        let d = scratch("save");
        let (store, gen_dir) = (d.join("store"), d.join("gen"));
        std::fs::create_dir_all(&gen_dir).unwrap();
        std::fs::write(gen_dir.join("lifted_0.ll"), b"a").unwrap();
        // (a save another process stopped part way)
        std::fs::create_dir_all(store.join("k0.99999.part")).unwrap();
        save_within(&store, "k1", &gen_dir, u64::MAX).unwrap();
        assert_eq!(lifts(&store), ["k1"]);
        std::fs::remove_file(gen_dir.join("lifted_0.ll")).unwrap();
        assert!(restore(&store, "k1", &gen_dir).unwrap());
        assert_eq!(std::fs::read(gen_dir.join("lifted_0.ll")).unwrap(), b"a");
        assert!(!restore(&store, "k9", &gen_dir).unwrap());
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn lifts_used_within_the_window_stay_and_older_ones_go() {
        let d = scratch("window");
        // (many more than the three a fixed count kept: every profile's and version's lift used lately)
        let store =
            store_of(&d, &[("k0", 20), ("k1", 15), ("k2", 13), ("k3", 9), ("k4", 5), ("k5", 2), ("k6", 1), ("k7", 0)]);
        let gone = prune(&store, "k7", SystemTime::now(), WINDOW, 1 << 30).unwrap();
        assert_eq!(gone, ["k0", "k1"]);
        assert_eq!(lifts(&store), ["k2", "k3", "k4", "k5", "k6", "k7"]);
        // (the newest stays whatever its age)
        let d2 = scratch("window-newest");
        let store2 = store_of(&d2, &[("only", 40)]);
        assert!(prune(&store2, "x", SystemTime::now(), WINDOW, 1 << 30).unwrap().is_empty());
        let _ = std::fs::remove_dir_all(&d);
        let _ = std::fs::remove_dir_all(&d2);
    }

    #[test]
    fn over_the_cap_the_least_recently_used_go_first() {
        let d = scratch("cap");
        // (each 998 bytes: 997 of lifted_0.ll, 1 of `complete`)
        let store = store_of(&d, &[("a", 3), ("b", 1), ("c", 4), ("d", 2), ("e", 0)]);
        // (taken again: its use is now)
        let gen_dir = d.join("gen-restore");
        std::fs::create_dir_all(&gen_dir).unwrap();
        assert!(restore(&store, "c", &gen_dir).unwrap());
        // (room for three: the two least recently used, a then d, go)
        let gone = prune(&store, "e", SystemTime::now(), WINDOW, 3000).unwrap();
        assert_eq!(gone, ["a", "d"]);
        assert_eq!(lifts(&store), ["b", "c", "e"]);
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn the_newest_and_the_lifts_in_use_stay_over_the_cap_and_past_the_window() {
        let d = scratch("in-use");
        let store = store_of(&d, &[("old", 30), ("held", 20), ("mid", 1), ("new", 0)]);
        let held = in_use(&store, "held").unwrap();
        let gone = prune(&store, "x", SystemTime::now(), WINDOW, 0).unwrap();
        assert_eq!(gone, ["old", "mid"]);
        assert_eq!(lifts(&store), ["held", "new"]);
        drop(held);
        // (a lock is an open file description: a test running beside this one that forks (the compiler tests) gives a
        // child a copy of it for the moments before its exec, so the lock lets go a few microseconds after the drop,
        // not at it: tried again until then)
        let mut gone = Vec::new();
        for _ in 0..200 {
            gone = prune(&store, "x", SystemTime::now(), WINDOW, 0).unwrap();
            if !gone.is_empty() {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        assert_eq!(gone, ["held"]);
        assert!(!store.join("held.use").exists(), "its mark goes with it");
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_file_two_lifts_share_counts_once() {
        let d = scratch("shared");
        let store = d.join("store");
        let gen_dir = d.join("gen");
        std::fs::create_dir_all(&gen_dir).unwrap();
        std::fs::write(gen_dir.join("big.c"), vec![b'x'; 5000]).unwrap();
        std::fs::write(gen_dir.join("lifted_0.ll"), b"1").unwrap();
        save_within(&store, "one", &gen_dir, u64::MAX).unwrap();
        aged(&store, "one", 1);
        // (the next lift writes only what changed: big.c stays one file, linked into both)
        fsx::write_atomic(&gen_dir.join("lifted_0.ll"), b"2").unwrap();
        save_within(&store, "two", &gen_dir, u64::MAX).unwrap();
        let kept = listed(&store).unwrap();
        let bytes: Vec<(&str, u64)> = kept.iter().map(|k| (k.key.as_str(), k.bytes)).collect();
        if cfg!(unix) {
            assert_eq!(bytes, [("two", 5000 + 1 + 3), ("one", 1 + 3)]);
            // (both fit in a cap that counted the shared file once)
            assert!(prune(&store, "two", SystemTime::now(), WINDOW, 5100).unwrap().is_empty());
        }
        let _ = std::fs::remove_dir_all(&d);
    }
}
