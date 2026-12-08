//! `save_progress` and `save_progress_mark`: the Progress catalogue (the crate `progress`) against a save slot of the
//! profile, for the launcher's Progress page (docs/dev/reference/mod-ops.md, "A save's progress"). Not from the game: its
//! own window, `system/progress`, reads the live game.
//!
//! A mark writes the save while nothing plays the profile: its save lock (`.longshot-save-transfer.lock`, build_core's
//! SaveLock, which the builder's play holds for the game's run and the launcher for its own save changes) is taken for
//! the write, so neither the game nor a launcher transfer runs in the middle of it; the save is copied to
//! `saves/progress-backups/` first, then replaced whole through a temporary file.

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use serde_json::{Value, json};

use crate::ops::{OpError, SaveProgressArgs, SaveProgressMarkArgs};

/// The highest slot a profile has (`slot_00` to `slot_99`).
const SLOT_MAX: u8 = 99;

fn failed(text: impl Into<String>) -> OpError {
    OpError::new("failed", text)
}

fn catalogue() -> Result<&'static progress::Catalogue, OpError> {
    progress::CATALOGUE.as_ref().map_err(|e| failed(format!("the Progress catalogue: {e}")))
}

/// The slot's save: `<profile>/saves/save/<uid>/slot_NN/progress.sav`, the newest when there are several uids.
pub(crate) fn save_file(profile: &Path, slot: u8) -> Result<PathBuf, OpError> {
    if slot > SLOT_MAX {
        return Err(OpError::new("bad_args", format!("slot {slot}: 0 to {SLOT_MAX}")));
    }
    let slot_dir = format!("slot_{slot:02}");
    let saves = profile.join("saves").join("save");
    let newest = fs::read_dir(&saves)
        .into_iter()
        .flatten()
        .flatten()
        .map(|uid| uid.path().join(&slot_dir).join("progress.sav"))
        .filter_map(|f| Some((fs::metadata(&f).ok()?.modified().ok()?, f)))
        .max_by_key(|(when, _)| *when);
    newest
        .map(|(_, f)| f)
        .ok_or_else(|| OpError::new("not_found", format!("no save in slot {slot} of {}", profile.display())))
}

fn pair(p: [&str; 2]) -> Value {
    json!([p[0], p[1]])
}

/// Every line of the catalogue, its texts and its state in the slot's save.
pub(crate) fn save_progress(profile: &Path, a: &SaveProgressArgs) -> Result<Value, OpError> {
    let c = catalogue()?;
    let file = save_file(profile, a.slot)?;
    let d = fs::read(&file).map_err(|e| failed(format!("{}: {e}", file.display())))?;
    let s = progress::Save::read(&d).ok_or_else(|| failed(format!("{} is not a save this reads", file.display())))?;
    let lines: Vec<Value> = c
        .items
        .iter()
        .map(|i| {
            json!({
                "chapter": i.chapter, "place": i.place, "area": i.area, "kind": i.kind,
                "reward": progress::REWARDS[i.reward].0,
                "name": pair([i.name(false), i.name(true)]),
                "note": pair([i.note(false), i.note(true)]),
                "done": i.done(&s), "feasible": i.feasible(&s), "can_mark": i.can_mark(),
            })
        })
        .collect();
    let places: serde_json::Map<String, Value> =
        c.places.iter().map(|(k, v)| (k.clone(), pair([v[0].as_str(), v[1].as_str()]))).collect();
    Ok(json!({
        "file": file.display().to_string(),
        "chapters": c.chapters.iter().map(|ch| pair([ch[0].as_str(), ch[1].as_str()])).collect::<Vec<_>>(),
        "places": places,
        "lines": lines,
    }))
}

/// Line `a.line` marked done in the slot's save, the profile's save lock held throughout.
pub(crate) fn save_progress_mark(profile: &Path, a: &SaveProgressMarkArgs) -> Result<Value, OpError> {
    let c = catalogue()?;
    let item = c.items.get(a.line).ok_or_else(|| OpError::new("bad_args", format!("no line {}", a.line)))?;
    let file = save_file(profile, a.slot)?;
    let Some(_saves) = build_core::lock::SaveLock::take(profile).map_err(|e| failed(e.to_string()))? else {
        return Err(OpError::refused(
            "Close the game first: it is playing this profile, or the launcher is changing its saves.",
        ));
    };
    // (a save the game left half written is put back by the game from its journal at its next start, over a mark)
    if pending_journal(profile) {
        return Err(OpError::refused("Start the game once and quit it: it has a save to finish first."));
    }
    let before = fs::read(&file).map_err(|e| failed(format!("{}: {e}", file.display())))?;
    let after = progress::complete(&before, item).map_err(|e| OpError::refused(e.to_string()))?;
    let backup = new_backup(&profile.join("saves").join("progress-backups"), a.slot, &before)?;
    let temporary = file.with_extension("sav.progress");
    let written = write_synced(&temporary, &after).and_then(|()| fs::rename(&temporary, &file));
    if let Err(e) = written {
        let _ = fs::remove_file(&temporary);
        return Err(failed(format!("{}: {e}", file.display())));
    }
    Ok(json!({ "backup": backup.display().to_string() }))
}

/// `d` written as a new file in `dir`, never over an earlier backup: `<ms>-slot_NN-progress.sav`, `-2`… then.
fn new_backup(dir: &Path, slot: u8, d: &[u8]) -> Result<PathBuf, OpError> {
    fs::create_dir_all(dir).map_err(|e| failed(format!("{}: {e}", dir.display())))?;
    let when = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |t| t.as_millis());
    for n in 1..100 {
        let p = dir.join(if n == 1 {
            format!("{when}-slot_{slot:02}-progress.sav")
        } else {
            format!("{when}-slot_{slot:02}-{n}-progress.sav")
        });
        match fs::OpenOptions::new().write(true).create_new(true).open(&p) {
            Ok(mut f) => {
                return f.write_all(d).and_then(|()| f.sync_all()).map(|()| p).map_err(|e| failed(e.to_string()));
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(failed(format!("{}: {e}", p.display()))),
        }
    }
    Err(failed("too many backups at once"))
}

/// `d` written to `path` and flushed to the disk before the rename that puts it in place.
fn write_synced(path: &Path, d: &[u8]) -> std::io::Result<()> {
    let mut f = fs::File::create(path)?;
    f.write_all(d)?;
    f.sync_all()
}

/// Whether the game left a save journal to replay (`saves/save-work/*.journal`): it writes its saves through one and
/// puts them in place again from it at its next start. A `save-work` that is there but can't be read counts as one,
/// as build_core's user folder counts it.
fn pending_journal(profile: &Path) -> bool {
    match fs::read_dir(profile.join("saves").join("save-work")) {
        Ok(rd) => rd.flatten().any(|e| e.path().extension().is_some_and(|x| x == "journal")),
        Err(e) => e.kind() != std::io::ErrorKind::NotFound,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testing::Scratch;

    /// Every flag and enum value the catalogue names, at 0: a save that has a place for whatever a line writes.
    fn every_value() -> Vec<(u32, u32)> {
        let text = include_str!("../../../mods/progress/data/catalogue.tsv");
        let mut seen = std::collections::BTreeSet::new();
        for l in text.lines().filter(|l| !l.starts_with('#')) {
            let col: Vec<&str> = l.split('\t').collect();
            for c in [4, 5, 10].into_iter().filter_map(|i| col.get(i)) {
                for t in c.split([' ', '/', ';', '|', ',', ':', '=']) {
                    if !t.is_empty() && !t.bytes().all(|b| b.is_ascii_digit()) {
                        seen.insert(progress::hash(t.as_bytes()));
                    }
                }
            }
        }
        seen.into_iter().map(|h| (h, 0)).collect()
    }

    /// The line `english` names, by its index.
    fn line(english: &str) -> usize {
        let c = progress::CATALOGUE.as_ref().unwrap();
        c.items.iter().position(|i| i.name(true) == english).expect(english)
    }

    #[test]
    fn a_slot_reads_from_the_newest_save_and_a_slot_without_one_is_not_found() {
        let s = Scratch::new("progress-read");
        let chest = progress::hash(b"IsTreasureBoxOpen.15856256242099990922");
        s.write("saves/save/old/slot_01/progress.sav", progress::blank_save(&[(chest, 0)], &[]));
        std::thread::sleep(std::time::Duration::from_millis(50));
        s.write("saves/save/new/slot_01/progress.sav", progress::blank_save(&[(chest, 1)], &[]));
        let r = save_progress(s.path(), &SaveProgressArgs { slot: 1 }).unwrap();
        assert!(r["file"].as_str().unwrap().contains("new"));
        let lines = r["lines"].as_array().unwrap();
        assert_eq!(lines.len(), progress::CATALOGUE.as_ref().unwrap().items.len());
        assert_eq!(lines[line("Piece of Heart: Cliff Chest")]["done"], true);
        assert_eq!(lines[line("Piece of Heart: Cliff Chest")]["name"][0], "Fragment de cœur : le coffre de la falaise");
        assert_eq!(save_progress(s.path(), &SaveProgressArgs { slot: 2 }).unwrap_err().code, "not_found");
        assert_eq!(save_progress(s.path(), &SaveProgressArgs { slot: 100 }).unwrap_err().code, "bad_args");
    }

    #[test]
    fn a_mark_writes_the_line_done_after_a_backup_and_never_twice() {
        let s = Scratch::new("progress-mark");
        let file = s.write("saves/save/u/slot_00/progress.sav", progress::blank_save(&every_value(), &[]));
        let before = fs::read(&file).unwrap();
        let a = SaveProgressMarkArgs { slot: 0, line: line("Piece of Heart: Cliff Chest") };
        let r = save_progress_mark(s.path(), &a).unwrap();
        assert_eq!(fs::read(r["backup"].as_str().unwrap()).unwrap(), before, "the save before, kept");
        let after = save_progress(s.path(), &SaveProgressArgs { slot: 0 }).unwrap();
        assert_eq!(after["lines"][a.line]["done"], true);
        assert_eq!(save_progress_mark(s.path(), &a).unwrap_err().code, "refused", "done already");
        assert!(!s.path().join("saves/save/u/slot_00/progress.sav.progress").exists(), "no temporary file left");
    }

    #[test]
    fn a_mark_is_refused_while_the_game_has_a_save_journal_to_replay() {
        let s = Scratch::new("progress-journal");
        let file = s.write("saves/save/u/slot_00/progress.sav", progress::blank_save(&every_value(), &[]));
        s.write("saves/save-work/u.journal", b"pending");
        let before = fs::read(&file).unwrap();
        let a = SaveProgressMarkArgs { slot: 0, line: line("Piece of Heart: Cliff Chest") };
        assert_eq!(save_progress_mark(s.path(), &a).unwrap_err().code, "refused");
        assert_eq!(fs::read(&file).unwrap(), before, "the save untouched");
    }

    #[test]
    fn a_mark_is_refused_while_the_save_journal_cannot_be_read() {
        let s = Scratch::new("progress-journal-unread");
        let file = s.write("saves/save/u/slot_00/progress.sav", progress::blank_save(&every_value(), &[]));
        // (a file where the folder should be: read_dir fails, and what it holds is not known)
        s.write("saves/save-work", b"not a folder");
        let before = fs::read(&file).unwrap();
        let a = SaveProgressMarkArgs { slot: 0, line: line("Piece of Heart: Cliff Chest") };
        assert_eq!(save_progress_mark(s.path(), &a).unwrap_err().code, "refused");
        assert_eq!(fs::read(&file).unwrap(), before, "the save untouched");
    }

    #[test]
    fn a_mark_is_refused_while_the_profiles_saves_are_held() {
        let s = Scratch::new("progress-playing");
        let file = s.write("saves/save/u/slot_00/progress.sav", progress::blank_save(&every_value(), &[]));
        let before = fs::read(&file).unwrap();
        // (the game's run holds it from the builder's play, and the launcher's import, copy or mark holds it too)
        let playing = build_core::lock::SaveLock::take(s.path()).unwrap().expect("the lock");
        let a = SaveProgressMarkArgs { slot: 0, line: line("Piece of Heart: Cliff Chest") };
        let e = save_progress_mark(s.path(), &a).unwrap_err();
        assert_eq!(e.code, "refused");
        assert_eq!(fs::read(&file).unwrap(), before, "the save untouched");
        drop(playing);
        assert!(save_progress_mark(s.path(), &a).is_ok(), "the game closed, it is written");
    }
}
