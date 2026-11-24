//! How a build reads a game folder's mods, for tests/test_mods_list.py to compare with the game's own reading:
//!
//! ```text
//! cargo run -p game-files --example mods -- order <game folder> [--user <folder>]   (HOS_MODS, HOS_OPTIONS_FILE read)
//! cargo run -p game-files --example mods -- parse <file> ...
//! cargo run -p game-files --example mods -- exefs-list <mod> <patch file> <kind> <note> ...
//! ```
//!
//! `order` prints one JSON object: `{"list": <the list file>, "mods": [[name, on], ...], "log": [lines]}`. `parse`
//! prints a line of JSON for each file: `{"mods": [[id, on], ...]}`, or `{"error": why}` when it is not a list.
//! `exefs-list` prints the `exefs_patches.txt` a build writes for these files, four words each: its mod, its path, its
//! kind (the list's word: code, data, other, ...) and its note ("" for none), its mod on: for tests/test_mods_sizes.py,
//! whose game reads it.

use game_files::patches::{Context, Kind, PatchFile, fnv32, list_text, mod_order, parse_list};
use std::path::{Path, PathBuf};
use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("order") if args.len() >= 2 => {
            let user = match &args[2..] {
                [] => None,
                [flag, u] if flag == "--user" => Some(PathBuf::from(u)),
                _ => return usage(),
            };
            let cx = Context::new(Path::new(&args[1]), user.as_deref(), |k| std::env::var(k).ok());
            let mut log = Vec::new();
            let (list, mods) = mod_order(&cx, &mut |l| log.push(l));
            let mods: Vec<(String, bool)> = mods.into_iter().map(|(n, _, on)| (n, on)).collect();
            let out = serde_json::json!({"list": list.display().to_string(), "mods": mods, "log": log});
            println!("{out}");
            ExitCode::SUCCESS
        }
        Some("parse") => {
            for f in &args[1..] {
                let line = match std::fs::read(f).map_err(|e| e.to_string()).and_then(|raw| parse_list(&raw)) {
                    Ok(mods) => serde_json::json!({ "mods": mods }),
                    Err(why) => serde_json::json!({ "error": why }),
                };
                println!("{line}");
            }
            ExitCode::SUCCESS
        }
        Some("exefs-list") if args.len() % 4 == 1 => {
            let mut files = Vec::new();
            for f in args[1..].chunks(4) {
                let path = Path::new(&f[1]);
                let Ok(kind) = serde_json::from_value::<Kind>(serde_json::json!(f[2])) else { return usage() };
                let Ok(raw) = std::fs::read(path) else { return usage() };
                files.push(PatchFile {
                    mod_name: f[0].clone(),
                    file: path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default(),
                    hash: format!("{:08x}", fnv32(&raw)),
                    kind,
                    note: f[3].clone(),
                    on: true,
                    writes: Vec::new(),
                });
            }
            print!("{}", list_text(&files));
            ExitCode::SUCCESS
        }
        _ => usage(),
    }
}

fn usage() -> ExitCode {
    eprintln!(
        "usage: mods order <game folder> [--user <folder>] | mods parse <file> ... | mods exefs-list <mod> <file> <kind> \
         <note> ..."
    );
    ExitCode::from(2)
}
