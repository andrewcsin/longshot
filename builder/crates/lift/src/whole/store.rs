//! Lifts kept for other work folders: `<store>/<key>/` holds a gen/ folder's files, hard-linked (or copied where links
//! cannot be made), and `complete` last, so a lift that stopped half way is never taken. The lift writes every file
//! by a rename ([`build_core::fsx::write_atomic`]), so a link shared with the store is never changed in place. The
//! newest [`keep`] are kept.
//!
//! The store is shared by every work folder, so two builds of two game folders can save, prune and restore at once:
//! each does it holding the store's lock (`<store>/.lock`, waited for), and writes a lift being saved under a name of
//! its own (`<key>.<pid>.part`). What a save stopped part way left (another `.part`: under the lock, no one else is
//! writing one) goes at the next save.

use build_core::{IoContext, Result, fsx};
use std::path::Path;

/// How many lifts the store keeps, unless `LONGSHOT_LIFT_STORE_KEEP` says another number ([`keep`]).
pub const KEEP: usize = 3;
const COMPLETE: &str = "complete";
const LOCK: &str = ".lock";

/// How many lifts the store keeps: `LONGSHOT_LIFT_STORE_KEEP` (1 or more: a developer's A/B keeps more), else [`KEEP`].
pub fn keep() -> usize {
    keep_of(std::env::var("LONGSHOT_LIFT_STORE_KEEP").ok().as_deref())
}

fn keep_of(value: Option<&str>) -> usize {
    value.and_then(|v| v.trim().parse::<usize>().ok()).filter(|&n| n > 0).unwrap_or(KEEP)
}

/// The store held until the file is dropped, waiting for another build that holds it.
fn held(store: &Path) -> Result<std::fs::File> {
    std::fs::create_dir_all(store).at(store)?;
    let path = store.join(LOCK);
    let file = std::fs::OpenOptions::new().create(true).append(true).open(&path).at(&path)?;
    file.lock().at(&path)?;
    Ok(file)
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
    // (touched: the newest kept by last use)
    fsx::write_atomic(&dir.join(COMPLETE), key.as_bytes())?;
    Ok(true)
}

/// The lift in `gen` (of `key`) kept, and the oldest beyond [`keep`] let go.
pub fn save(store: &Path, key: &str, gen_dir: &Path) -> Result<()> {
    save_keeping(store, key, gen_dir, keep())
}

fn save_keeping(store: &Path, key: &str, gen_dir: &Path, keep: usize) -> Result<()> {
    let dir = store.join(key);
    if dir.join(COMPLETE).is_file() {
        return Ok(());
    }
    let _held = held(store)?;
    if dir.join(COMPLETE).is_file() {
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
    let mut kept: Vec<(std::time::SystemTime, std::path::PathBuf)> = std::fs::read_dir(store)
        .at(store)?
        .filter_map(|e| e.ok())
        .filter_map(|e| {
            let t = std::fs::metadata(e.path().join(COMPLETE)).and_then(|m| m.modified()).ok()?;
            Some((t, e.path()))
        })
        .collect();
    kept.sort_by_key(|a| std::cmp::Reverse(a.0));
    for (_, old) in kept.into_iter().skip(keep) {
        fsx::remove_tree(&old)?;
    }
    Ok(())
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

    #[test]
    fn the_keep_count_is_the_variable_s_when_it_is_one_or_more() {
        assert_eq!(keep_of(None), KEEP);
        assert_eq!(keep_of(Some("6")), 6);
        assert_eq!(keep_of(Some("0")), KEEP);
        assert_eq!(keep_of(Some("x")), KEEP);
    }

    #[test]
    fn a_save_keeps_the_newest_and_sweeps_what_a_stopped_save_left() {
        let d = scratch("save");
        let (store, gen_dir) = (d.join("store"), d.join("gen"));
        std::fs::create_dir_all(&gen_dir).unwrap();
        std::fs::write(gen_dir.join("lifted_0.ll"), b"a").unwrap();
        // (a save another process stopped part way)
        std::fs::create_dir_all(store.join("k0.99999.part")).unwrap();
        for k in ["k1", "k2", "k3"] {
            save_keeping(&store, k, &gen_dir, 2).unwrap();
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        let mut left: Vec<String> =
            std::fs::read_dir(&store).unwrap().map(|e| e.unwrap().file_name().to_string_lossy().into_owned()).collect();
        left.sort();
        assert_eq!(left, [".lock", "k2", "k3"]);
        std::fs::remove_file(gen_dir.join("lifted_0.ll")).unwrap();
        assert!(restore(&store, "k3", &gen_dir).unwrap());
        assert_eq!(std::fs::read(gen_dir.join("lifted_0.ll")).unwrap(), b"a");
        assert!(!restore(&store, "k1", &gen_dir).unwrap());
        let _ = std::fs::remove_dir_all(&d);
    }
}
