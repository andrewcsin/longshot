//! The kept lift: a player's update lets the lifted code go once the game folder is ready (1.5 GB), but keeps its
//! objects and this list, `<gen>/lifted_objects.json`: each lifted file's content hash, size and largest function. A
//! build of the same lift then needs no lifted file: each unit's key is made from the recorded hash
//! ([`crate::plan::KeptFile`]), and its object is taken from the store. When one is missing (the store cleaned, the
//! flags or the compiler changed) the compile stops before compiling anything with
//! [`crate::Outcome::KeptLiftStale`], and the driver lifts again.
//!
//! The list names the lift it was written for (`<gen>/.lift_key`'s first word): a list another lift left is no list.

use crate::plan::KeptFile;
use build_core::{Error, Result, fsx};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::Path;

/// The list's file in the lift's folder.
pub const FILE: &str = "lifted_objects.json";
/// Its format.
const FORMAT: u32 = 1;

#[derive(Serialize, Deserialize)]
struct Entry {
    sha1: String,
    size: u64,
    largest: u64,
}

#[derive(Serialize, Deserialize)]
struct List {
    format: u32,
    lift: String,
    files: BTreeMap<String, Entry>,
}

/// The key of the lift in `gen` (`.lift_key`'s first word), or `-` without one.
pub fn lift_key(lift_dir: &Path) -> String {
    std::fs::read_to_string(lift_dir.join(".lift_key"))
        .ok()
        .and_then(|t| t.split_whitespace().next().map(String::from))
        .unwrap_or_else(|| "-".into())
}

/// The list's files, or none when it is not this lift's or not of this format.
pub fn read(lift_dir: &Path) -> BTreeMap<String, KeptFile> {
    let Ok(bytes) = std::fs::read(lift_dir.join(FILE)) else { return BTreeMap::new() };
    let Ok(list) = serde_json::from_slice::<List>(&bytes) else { return BTreeMap::new() };
    if list.format != FORMAT || list.lift != lift_key(lift_dir) {
        return BTreeMap::new();
    }
    list.files.into_iter().map(|(n, e)| (n, KeptFile { sha1: e.sha1, size: e.size, largest: e.largest })).collect()
}

/// The list for the lifted files of a build that compiled every one.
pub fn write(lift_dir: &Path, files: &BTreeMap<String, KeptFile>) -> Result<()> {
    let list = List {
        format: FORMAT,
        lift: lift_key(lift_dir),
        files: files
            .iter()
            .map(|(n, k)| (n.clone(), Entry { sha1: k.sha1.clone(), size: k.size, largest: k.largest }))
            .collect(),
    };
    let bytes = serde_json::to_vec_pretty(&list).map_err(|e| Error::format("kept list", e.to_string()))?;
    fsx::write_atomic(&lift_dir.join(FILE), &bytes)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_list_is_this_lift_s_only() {
        let d = crate::testdir("kept");
        std::fs::write(d.join(".lift_key"), "abc kept\n").unwrap();
        let mut files = BTreeMap::new();
        files.insert("code_000.c".to_string(), KeptFile { sha1: "s".into(), size: 3, largest: 2 });
        write(&d, &files).unwrap();
        assert_eq!(read(&d), files);
        std::fs::write(d.join(".lift_key"), "other\n").unwrap();
        assert!(read(&d).is_empty());
    }
}
