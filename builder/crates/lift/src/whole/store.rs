//! Lifts kept for other work folders: `<store>/<key>/` holds a gen/ folder's files, hard-linked (or copied where links
//! cannot be made), and `complete` last, so a lift that stopped half way is never taken. The lift writes every file
//! by a rename ([`build_core::fsx::write_atomic`]), so a link shared with the store is never changed in place. The
//! newest [`KEEP`] are kept.

use build_core::{IoContext, Result, fsx};
use std::path::Path;

/// How many lifts the store keeps.
pub const KEEP: usize = 3;
const COMPLETE: &str = "complete";

/// The lift of `key` into `gen` from the store, if it has it whole: whether it did.
pub fn restore(store: &Path, key: &str, gen_dir: &Path) -> Result<bool> {
    let dir = store.join(key);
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

/// The lift in `gen` (of `key`) kept, and the oldest beyond [`KEEP`] let go.
pub fn save(store: &Path, key: &str, gen_dir: &Path) -> Result<()> {
    let dir = store.join(key);
    if dir.join(COMPLETE).is_file() {
        return Ok(());
    }
    let part = store.join(format!("{key}.part"));
    fsx::remove_tree(&part)?;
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
    for (_, old) in kept.into_iter().skip(KEEP) {
        fsx::remove_tree(&old)?;
    }
    Ok(())
}
