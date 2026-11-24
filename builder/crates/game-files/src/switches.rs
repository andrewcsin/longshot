//! The mods' ExeFS patches switched at a start without a build (the Modding API spec's 8.4, "switching does not need
//! a build"): which mods' patches the build takes behind a switch, and the table the game sets them from
//! (`exefs_switch.txt` in the game folder, read by `api::loader::switch` at the game's start).
//!
//! A patch file is written into main before the lift, so a mod's code is fixed when the game is built. A mod whose
//! patches write only main's **data** (no instruction) changes nothing the lift translates: the build takes it
//! whether it is on or off, writes its bytes into the image as with every switch on, and lists for every byte a
//! switch writes first the game's own byte and then each switched mod's, in the list's order. The game, before any of
//! its code runs, writes the bytes of the mods that are on at that start and the game's own for the others: such a
//! mod is switched like a mod of files, at the next start.
//!
//! What is not a switch, and built in as before (on: applied; off: left out until a build): a mod whose patches
//! write code (that needs its functions translated both ways, which the lift does not do yet), and a mod whose bytes
//! another mod that is no switch writes too (its byte's place in the order would be the build's). At most
//! [`SWITCH_MAX`] switches.

use crate::nso::Nso;
use crate::patches::{Kind, PatchFile};
use std::collections::{BTreeMap, BTreeSet};

/// The table's name, in the game folder.
pub const FILE: &str = "exefs_switch.txt";
/// The most switches (`api::loader::switch::SWITCH_MAX`).
pub const SWITCH_MAX: usize = 254;
/// The most bytes the table lists (a data mod writes a few: past this, no mod is a switch).
pub const WRITES_MAX: usize = 1 << 20;

/// The files of mod `m`.
fn of<'a>(files: &'a [PatchFile], m: &'a str) -> impl Iterator<Item = &'a PatchFile> + 'a {
    files.iter().filter(move |f| f.mod_name == m)
}

/// Each mod with patches made a switch or not: a switch's files get its number ([`PatchFile::switch`]) and are applied
/// whether it is on or off; a mod that is off and is no switch has its files left out as before (kind `off`). `files`
/// are [`crate::patches::collect`]'s, every file classified, its mod on or off. How many switches there are.
pub fn plan(files: &mut [PatchFile]) -> usize {
    let mut mods: Vec<&str> = Vec::new();
    for f in files.iter() {
        if !mods.contains(&f.mod_name.as_str()) {
            mods.push(&f.mod_name);
        }
    }
    let candidate: BTreeSet<String> = mods
        .iter()
        .filter(|m| of(files, m).any(|f| f.kind == Kind::Data) && !of(files, m).any(|f| f.kind == Kind::Code))
        .map(|m| (*m).to_string())
        .collect();
    // (the bytes the mods that are no switch write: a switch must not share one)
    let fixed: BTreeSet<u64> = files
        .iter()
        .filter(|f| f.on && f.kind.applies() && !candidate.contains(&f.mod_name))
        .flat_map(|f| f.writes.iter().map(|w| w.0))
        .collect();
    let mut numbers: BTreeMap<String, u8> = BTreeMap::new();
    let mut listed = 0usize;
    for m in mods.iter().filter(|m| candidate.contains(**m)) {
        let bytes: usize = of(files, m).filter(|f| f.kind == Kind::Data).map(|f| f.writes.len()).sum();
        let shares = of(files, m).any(|f| f.writes.iter().any(|w| fixed.contains(&w.0)));
        if shares || numbers.len() >= SWITCH_MAX || listed + bytes > WRITES_MAX {
            continue;
        }
        listed += bytes;
        numbers.insert((*m).to_string(), numbers.len() as u8);
    }
    for f in files.iter_mut() {
        match numbers.get(&f.mod_name) {
            Some(&n) if f.kind == Kind::Data => f.switch = Some(n),
            Some(_) => {}
            None if !f.on => {
                f.kind = Kind::Off;
                f.note.clear();
                f.writes.clear();
            }
            None => {}
        }
    }
    numbers.len()
}

/// The switch table (`exefs_switch.txt`): a line a switch (`switch`, its number, its mod), then a line a byte
/// (`write`, its offset from main's start in hex, the byte in hex, and `game` for the game's own or the switch's
/// number): for every byte a switch writes, the game's own first, then each switch's in the list's order. `None` when
/// no mod is a switch.
pub fn table_text(main: &Nso, files: &[PatchFile]) -> Option<String> {
    let switched: Vec<&PatchFile> = files.iter().filter(|f| f.switch.is_some()).collect();
    if switched.is_empty() {
        return None;
    }
    let mut out = String::from(
        "# exefs_switch.txt 1: the mods' ExeFS patches the game sets at its start (longshot-builder): switch <n> <mod>; \
         write <offset from main> <byte> <game or n>\n",
    );
    let mut said = BTreeSet::new();
    for f in &switched {
        let n = f.switch.unwrap_or_default();
        if said.insert(n) {
            out.push_str(&format!("switch\t{n}\t{}\n", f.mod_name.replace(['\t', '\r', '\n'], " ")));
        }
    }
    let mut places: BTreeMap<u64, Vec<(u8, u8)>> = BTreeMap::new();
    for f in &switched {
        for &(off, b) in &f.writes {
            places.entry(off).or_default().push((b, f.switch.unwrap_or_default()));
        }
    }
    for (off, writers) in places {
        let game = main.image.get(off as usize).copied().unwrap_or_default();
        out.push_str(&format!("write\t{off:x}\t{game:02x}\tgame\n"));
        for (b, n) in writers {
            out.push_str(&format!("write\t{off:x}\t{b:02x}\t{n}\n"));
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn file(m: &str, kind: Kind, on: bool, writes: &[(u64, u8)]) -> PatchFile {
        PatchFile {
            mod_name: m.into(),
            file: format!("{m}.ips"),
            hash: "0".into(),
            kind,
            note: String::new(),
            on,
            writes: writes.to_vec(),
            switch: None,
        }
    }

    #[test]
    fn data_mods_are_switches_and_code_mods_are_built_as_before() {
        let mut files = vec![
            file("data", Kind::Data, false, &[(0x330, 7)]),
            file("code", Kind::Code, false, &[(0x40, 0)]),
            file("both", Kind::Data, true, &[(0x331, 1)]),
            file("both", Kind::Code, true, &[(0x44, 1)]),
            file("shares", Kind::Data, true, &[(0x332, 2)]),
            file("fixed", Kind::Code, true, &[(0x40, 1), (0x332, 3)]),
            file("later", Kind::Data, true, &[(0x330, 9)]),
        ];
        assert_eq!(plan(&mut files), 2);
        let got: Vec<(&str, Kind, Option<u8>)> =
            files.iter().map(|f| (f.mod_name.as_str(), f.kind, f.switch)).collect();
        assert_eq!(
            got,
            [
                ("data", Kind::Data, Some(0)),
                ("code", Kind::Off, None),
                ("both", Kind::Data, None),
                ("both", Kind::Code, None),
                ("shares", Kind::Data, None),
                ("fixed", Kind::Code, None),
                ("later", Kind::Data, Some(1)),
            ],
            "an off mod with code is left out; a mod sharing a byte with one that is no switch is built in as before"
        );
        let n = Nso::parse("main".into(), &crate::nso::tests::synthetic(0xe0, false)).unwrap();
        let t = table_text(&n, &files).unwrap();
        let lines: Vec<&str> = t.lines().skip(1).collect();
        let game = n.image[0x330];
        assert_eq!(
            lines,
            [
                "switch\t0\tdata".to_string(),
                "switch\t1\tlater".to_string(),
                format!("write\t330\t{game:02x}\tgame"),
                "write\t330\t07\t0".to_string(),
                "write\t330\t09\t1".to_string(),
            ]
        );
        assert_eq!(table_text(&n, &files[1..2]), None);
    }
}
