//! The launcher's save slot: `HOS_START_SLOT=<n>` starts this run on the save in `slot_<nn>` instead of the newest.
//!
//! The launcher's save picker sets it for one run; unset, the skip is as before (the newest save, while the row is on).
//! An explicit slot is followed with the Skip title row off too, and never changes the row. A slot that has no save
//! (no `progress.sav`, or an empty one), or a value that is no slot, leaves the title screen's file list for the
//! player, with a log line: the skip never starts a new game, nor loads another slot, on a choice it cannot follow.
//!
//! How the slot is reached: the file list opens on the newest save; the skip takes it to list the profile's saved
//! slots in their numbers' order, and moves the list's cursor by the slots between the newest and the chosen one
//! (d-pad down for a later slot, up for an earlier one) before its A. That order is an assumption no run has
//! confirmed yet: a run on a profile of several saved slots is what checks it.

use std::path::Path;

/// The switch the launcher sets.
pub const SWITCH: &str = "HOS_START_SLOT";
/// The highest slot number (`slot_00` to `slot_99`).
pub const SLOT_MAX: u32 = 99;

/// What a run starts on.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub enum Start {
    /// No slot asked for: the newest save, while the Skip title row is on (as before).
    #[default]
    Newest,
    /// The slot asked for has a save: `moves` presses on the file list from the newest (down when positive).
    Slot {
        /// The slot's number.
        slot: u32,
        /// The cursor's moves on the list from the newest save to it.
        moves: i32,
    },
    /// A choice the skip cannot follow: the title screen's file list is left for the player.
    List {
        /// The switch's text, as set.
        asked: String,
        /// Why, for the log.
        why: String,
    },
}

impl Start {
    /// Whether the run's start was chosen by the switch (the launcher's), whatever the row says.
    #[must_use]
    pub fn explicit(&self) -> bool {
        !matches!(self, Start::Newest)
    }
}

/// The switch's value as a slot number: `Ok(None)` unset or empty, `Err` for anything but a whole number from 0 to
/// [`SLOT_MAX`].
pub fn parse(value: Option<&str>) -> Result<Option<u32>, String> {
    let Some(v) = value.map(str::trim).filter(|v| !v.is_empty()) else { return Ok(None) };
    match v.parse::<u32>() {
        Ok(n) if n <= SLOT_MAX && v.bytes().all(|b| b.is_ascii_digit()) => Ok(Some(n)),
        _ => Err(format!("{v:?} is no slot (0 to {SLOT_MAX})")),
    }
}

/// A slot folder's number: `slot_<digits>` (any case on Windows, as its file search matches).
fn slot_number(name: &str) -> Option<u32> {
    let head = name.get(..5)?;
    let ok = if cfg!(windows) { head.eq_ignore_ascii_case("slot_") } else { head == "slot_" };
    let digits = &name[5..];
    (ok && !digits.is_empty() && digits.bytes().all(|b| b.is_ascii_digit())).then(|| digits.parse().ok()).flatten()
}

/// Whether a slot folder holds a save: a `progress.sav` that is not empty.
fn saved(slot: &Path) -> bool {
    std::fs::metadata(slot.join("progress.sav")).is_ok_and(|m| m.is_file() && m.len() > 0)
}

/// The run's start: the switch's `value` against the newest save found (`.../save/<profile>/slot_NN/progress.sav`,
/// the one the file list opens on). The chosen slot is looked for in that save's profile.
#[must_use]
pub fn resolve(value: Option<&str>, newest: Option<&Path>) -> Start {
    let slot = match parse(value) {
        Ok(None) => return Start::Newest,
        Ok(Some(n)) => n,
        Err(why) => return Start::List { asked: value.unwrap_or_default().trim().to_owned(), why },
    };
    let asked = slot.to_string();
    let list = |why: String| Start::List { asked: asked.clone(), why };
    let Some(newest_slot) = newest.and_then(Path::parent) else { return list("there is no saved game".into()) };
    let (Some(profile), Some(newest_n)) =
        (newest_slot.parent(), newest_slot.file_name().and_then(|n| n.to_str()).and_then(slot_number))
    else {
        return list("the newest save is not in a slot folder".into());
    };
    let Ok(rd) = std::fs::read_dir(profile) else { return list("the save folder cannot be read".into()) };
    let mut saved_slots: Vec<u32> = rd
        .filter_map(Result::ok)
        .filter(|e| e.path().is_dir() && saved(&e.path()))
        .filter_map(|e| e.file_name().into_string().ok().as_deref().and_then(slot_number))
        .collect();
    saved_slots.sort_unstable();
    saved_slots.dedup();
    let (Some(to), Some(from)) =
        (saved_slots.iter().position(|&s| s == slot), saved_slots.iter().position(|&s| s == newest_n))
    else {
        return list(format!("slot_{slot:02} has no save"));
    };
    let moves = i32::try_from(to).unwrap_or(0) - i32::try_from(from).unwrap_or(0);
    Start::Slot { slot, moves }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;

    fn profile(name: &str, slots: &[(&str, usize)]) -> PathBuf {
        let d = std::env::temp_dir().join(format!("skip-title-slot-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        let p = d.join("save").join("0123");
        for (slot, size) in slots {
            std::fs::create_dir_all(p.join(slot)).unwrap();
            std::fs::write(p.join(slot).join("progress.sav"), vec![1u8; *size]).unwrap();
        }
        p
    }

    #[test]
    fn unset_is_the_newest_as_before() {
        assert_eq!(resolve(None, None), Start::Newest);
        assert_eq!(resolve(Some("  "), None), Start::Newest);
        assert!(!Start::Newest.explicit());
    }

    #[test]
    fn a_saved_slot_is_reached_by_moves_from_the_newest() {
        let p = profile("moves", &[("slot_00", 8), ("slot_02", 8), ("slot_05", 8), ("slot_07", 0)]);
        let newest = p.join("slot_05").join("progress.sav");
        assert_eq!(resolve(Some("2"), Some(&newest)), Start::Slot { slot: 2, moves: -1 });
        assert_eq!(resolve(Some("0"), Some(&newest)), Start::Slot { slot: 0, moves: -2 });
        assert_eq!(resolve(Some("05"), Some(&newest)), Start::Slot { slot: 5, moves: 0 });
        let older = p.join("slot_00").join("progress.sav");
        assert_eq!(resolve(Some("5"), Some(&older)), Start::Slot { slot: 5, moves: 2 });
        assert!(resolve(Some("5"), Some(&older)).explicit());
        let _ = std::fs::remove_dir_all(p.parent().unwrap().parent().unwrap());
    }

    #[test]
    fn a_missing_or_empty_slot_or_no_slot_leaves_the_list() {
        let p = profile("missing", &[("slot_00", 8), ("slot_07", 0)]);
        let newest = p.join("slot_00").join("progress.sav");
        let list = |v: &str| matches!(resolve(Some(v), Some(&newest)), Start::List { .. });
        assert!(list("3"), "a slot that is not there");
        assert!(list("7"), "an empty save");
        assert!(list("100") && list("-1") && list("x") && list("1.5"), "no slot");
        match resolve(Some("3"), Some(&newest)) {
            Start::List { asked, why } => assert_eq!((asked.as_str(), why.as_str()), ("3", "slot_03 has no save")),
            other => panic!("{other:?}"),
        }
        assert!(matches!(resolve(Some("0"), None), Start::List { .. }), "no saved game at all: never a new game");
        let _ = std::fs::remove_dir_all(p.parent().unwrap().parent().unwrap());
    }
}
