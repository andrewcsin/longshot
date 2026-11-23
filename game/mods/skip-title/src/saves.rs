//! The most recent save: the newest `progress.sav` of any profile's slots (the game writes a new save to a slot of its
//! own choosing, so the file's time is the save's). Only to know that there is one: the game loads its own.

use std::path::{Path, PathBuf};
use std::time::SystemTime;

/// The newest `<user>/save/<profile>/slot_*/progress.sav`, `None` when there is none.
#[must_use]
pub fn newest(user_dir: &Path) -> Option<PathBuf> {
    let mut best: Option<(SystemTime, PathBuf)> = None;
    for profile in std::fs::read_dir(user_dir.join("save")).ok()?.flatten() {
        if profile.file_name().to_string_lossy().starts_with('.') {
            continue;
        }
        let Ok(slots) = std::fs::read_dir(profile.path()) else { continue };
        for slot in slots.flatten() {
            let name = slot.file_name();
            if !name.to_string_lossy().starts_with("slot_") || !slot.path().is_dir() {
                continue;
            }
            let p = slot.path().join("progress.sav");
            let Ok(t) = std::fs::metadata(&p).and_then(|m| m.modified()) else { continue };
            if best.as_ref().is_none_or(|(b, _)| t > *b) {
                best = Some((t, p));
            }
        }
    }
    best.map(|(_, p)| p)
}
