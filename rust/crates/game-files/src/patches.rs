//! The mods' ExeFS patches: IPS, IPS32 and IPSwitch (`.pchtxt`) files for the game's main, applied when the game is
//! built.
//!
//! Longshot compiles the game's code ahead of time, so a patch to its instructions cannot be applied when the game
//! runs: the patch files of the mods that are on are read at the build, and the image ([`apply`]) writes them into
//! main before it relocates it, as emulators and Atmosphere apply a patch file before the dynamic linker runs. The code
//! is then translated from the patched instructions, and the image holds the patched data. The game lists what was
//! applied in the Insert menu's Mods tab (host/mods.c reads `exefs_patches.txt`: [`write_list`]).
//!
//! The mods are those host/mods.c finds: `<mods>/<name>/exefs/*.ips` and `*.pchtxt`, `<mods>` the game folder's `mods`
//! (or `HOS_MODS`), a mod any folder up to four deep holding `romfs`, `exefs` or `cheats`, folders starting with `.`,
//! `-` or `_` left out; in the order and with the switches of `mods.json` ([`list_file`]), the rest after them by name
//! and on. Where two files write one byte the later wins. A file is for the game when its build id is main's: an IPS
//! file's name, a pchtxt's `@nsobid` (trailing zeros may be left out). IPS offsets count the NSO header (0x100 bytes)
//! before main's image; a pchtxt offset adds its `@flag offset_shift` first; a pchtxt line applies between `@enabled`
//! and `@disabled`, and `@stop` ends the file.
//!
//! A file is unsupported as a whole when a write falls outside main or into the dynamic linker's tables or a function
//! pointer it binds. Bytes into a word the dynamic linker fills with an explicit addend change nothing (the relocation
//! writes over them, as on the console). A write into the padding after the code (a code cave) makes that padding
//! code. A file that would stop one of the game's hook sites resolving is refused, naming the site ([`refuse_clashes`]).
//!
//! The formats' parse follows valentderah/totk-pc-recomp's tools/exefs_patches.py (MIT, Copyright (c) 2026 Valiantsin
//! Dzerakh), through Longshot's earlier Python builder.

use crate::nso::{Nso, RelocKind};
use build_core::{Error, IoContext, Result};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

/// The bytes before main's image an IPS offset counts.
pub const NSO_HEADER: i64 = 0x100;

/// FNV-1a, 32 bits: a patch file's fingerprint in the list.
pub fn fnv32(data: &[u8]) -> u32 {
    data.iter().fold(0x811C_9DC5u32, |h, &b| (h ^ u32::from(b)).wrapping_mul(0x0100_0193))
}

// ---- the mods, as host/mods.c finds and orders them

/// Where the mods are, and how the game is started: what decides which list of mods is read.
#[derive(Clone, Debug, Default)]
pub struct Context {
    /// The game folder.
    pub game: PathBuf,
    /// `HOS_MODS`: the mods' folder instead of the game folder's `mods`.
    pub mods: Option<PathBuf>,
    /// `HOS_OPTIONS_FILE`: a settings file of the run's own (its folder has mods.json).
    pub options_file: Option<PathBuf>,
    /// The user folder the game is started with (the launcher's `--user`; relative: to the game folder).
    pub user: Option<PathBuf>,
}

impl Context {
    /// The game folder's, the game's `HOS_MODS` and `HOS_OPTIONS_FILE` as `get` gives them (the caller's environment:
    /// the driver reads it, this crate reads none).
    pub fn new(game: &Path, user: Option<&Path>, get: impl Fn(&str) -> Option<String>) -> Context {
        let var = |k| get(k).filter(|v| !v.is_empty()).map(PathBuf::from);
        Context {
            game: game.to_path_buf(),
            mods: var("HOS_MODS"),
            options_file: var("HOS_OPTIONS_FILE"),
            user: user.map(Path::to_path_buf),
        }
    }

    fn mods_root(&self) -> PathBuf {
        self.mods.clone().unwrap_or_else(|| self.game.join("mods"))
    }
}

/// The mod folders under `root` as (name, path): a folder holding `romfs`, `exefs` or `cheats`, up to four deep; those
/// starting with `.`, `-` or `_` left out. Names are the folders from `root`, "/" between.
pub fn find_mods(root: &Path) -> Vec<(String, PathBuf)> {
    fn walk(d: &Path, name: &str, depth: usize, out: &mut Vec<(String, PathBuf)>) {
        if depth > 0 && ["romfs", "exefs", "cheats"].iter().any(|p| d.join(p).is_dir()) {
            out.push((name.to_string(), d.to_path_buf()));
            return;
        }
        if depth >= 4 {
            return;
        }
        let Ok(listing) = std::fs::read_dir(d) else { return };
        let mut entries: Vec<String> =
            listing.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
        entries.sort();
        for e in entries {
            if e.starts_with(['.', '-', '_']) || !d.join(&e).is_dir() {
                continue;
            }
            let n = if name.is_empty() { e.clone() } else { format!("{name}/{e}") };
            walk(&d.join(&e), &n, depth + 1, out);
        }
    }
    let mut out = Vec::new();
    if root.is_dir() {
        walk(root, "", 0, &mut out);
    }
    out
}

/// The list's name.
pub const LIST_NAME: &str = "mods.json";
/// The list of builds before mods.json, in the game folder: read while there is no mods.json.
pub const OLD_LIST_NAME: &str = "longshot_mods.txt";
/// Where the game noted it last read its list (host/mods.c note_state_file), in the game folder.
pub const LIST_NOTE: &str = "modcache/mods_json.txt";
/// A file of this many bytes or more is no list (host/mods_list.h MODS_LIST_MAX).
pub const LIST_MAX: usize = 1 << 20;
/// Arrays and objects at most this deep (host/mods_list.h MODS_LIST_DEPTH).
pub const LIST_DEPTH: usize = 64;

fn absolute(p: &str) -> bool {
    if cfg!(windows) { p.starts_with(['/', '\\']) || p.as_bytes().get(1) == Some(&b':') } else { p.starts_with('/') }
}

/// Where mods.json is, by the game's rule (beside the player's settings file): `HOS_OPTIONS_FILE`'s folder; else the
/// user folder the game is started with; else where the game itself last read it (its note, followed only when it
/// holds a whole path to a file that is there); else the game folder. What a note says, and why it is not followed,
/// goes to `log`.
pub fn list_file(cx: &Context, log: &mut dyn FnMut(String)) -> PathBuf {
    if let Some(own) = &cx.options_file {
        return std::path::absolute(own)
            .unwrap_or_else(|_| own.clone())
            .parent()
            .unwrap_or(Path::new(""))
            .join(LIST_NAME);
    }
    if let Some(user) = &cx.user {
        return std::path::absolute(cx.game.join(user)).unwrap_or_else(|_| cx.game.join(user)).join(LIST_NAME);
    }
    let (beside, note) = (cx.game.join(LIST_NAME), cx.game.join(LIST_NOTE));
    let Ok(raw) = std::fs::read(&note) else { return beside };
    let raw = &raw[..raw.len().min(1 << 16)];
    let noted = std::str::from_utf8(raw).ok().and_then(|t| t.lines().next()).map(str::trim).unwrap_or_default();
    if !absolute(noted) {
        log(format!(
            "exefs: warning: {} does not hold a whole path ({:?}): not followed, the mods' list is the game folder's",
            note.display(),
            noted.chars().take(200).collect::<String>()
        ));
        return beside;
    }
    if !Path::new(noted).exists() {
        log(format!(
            "exefs: warning: {} names {noted}, which is not there: not followed, the mods' list is the game folder's (start \
             the game once, or tell the build the user folder)",
            note.display()
        ));
        return beside;
    }
    log(format!("exefs: the mods' list is where the game last read it ({} names it)", note.display()));
    PathBuf::from(noted)
}

/// JSON as host/mods_list.c reads it: an object's members in their order, a key twice seen.
#[derive(Debug, Clone)]
enum Json {
    Null,
    Bool(bool),
    Number,
    Str(String),
    Array(Vec<Json>),
    Object(Vec<(String, Json)>),
}

impl<'de> Deserialize<'de> for Json {
    fn deserialize<D: serde::Deserializer<'de>>(d: D) -> std::result::Result<Json, D::Error> {
        struct V;
        impl<'de> serde::de::Visitor<'de> for V {
            type Value = Json;
            fn expecting(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
                f.write_str("JSON")
            }
            fn visit_unit<E>(self) -> std::result::Result<Json, E> {
                Ok(Json::Null)
            }
            fn visit_bool<E>(self, b: bool) -> std::result::Result<Json, E> {
                Ok(Json::Bool(b))
            }
            fn visit_i64<E>(self, _: i64) -> std::result::Result<Json, E> {
                Ok(Json::Number)
            }
            fn visit_u64<E>(self, _: u64) -> std::result::Result<Json, E> {
                Ok(Json::Number)
            }
            fn visit_f64<E>(self, _: f64) -> std::result::Result<Json, E> {
                Ok(Json::Number)
            }
            fn visit_str<E>(self, s: &str) -> std::result::Result<Json, E> {
                Ok(Json::Str(s.to_string()))
            }
            fn visit_seq<A: serde::de::SeqAccess<'de>>(self, mut a: A) -> std::result::Result<Json, A::Error> {
                let mut v = Vec::new();
                while let Some(x) = a.next_element()? {
                    v.push(x);
                }
                Ok(Json::Array(v))
            }
            fn visit_map<A: serde::de::MapAccess<'de>>(self, mut a: A) -> std::result::Result<Json, A::Error> {
                let mut v = Vec::new();
                while let Some(kv) = a.next_entry()? {
                    v.push(kv);
                }
                Ok(Json::Object(v))
            }
        }
        d.deserialize_any(V)
    }
}

/// What the game's parser refuses that serde's takes: a NUL in a string, arrays and objects nested past the limit.
/// Whether `s` is a JSON number, by the grammar alone (RFC 8259: `-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?`).
fn json_number(s: &[u8]) -> bool {
    let digits = |s: &[u8], at: usize| at + s[at..].iter().take_while(|c| c.is_ascii_digit()).count();
    let mut i = usize::from(s.first() == Some(&b'-'));
    match s.get(i) {
        Some(b'0') => i += 1,
        Some(b'1'..=b'9') => i = digits(s, i),
        _ => return false,
    }
    if s.get(i) == Some(&b'.') {
        let j = digits(s, i + 1);
        if j == i + 1 {
            return false;
        }
        i = j;
    }
    if matches!(s.get(i), Some(b'e' | b'E')) {
        i += 1;
        if matches!(s.get(i), Some(b'+' | b'-')) {
            i += 1;
        }
        let j = digits(s, i);
        if j == i {
            return false;
        }
        i = j;
    }
    i == s.len()
}

/// `text` with every number outside a string that the grammar takes written `0`: the game takes a number of any size
/// (host/mods_list.c keeps its digits), serde_json refuses one past f64's range, and a list's numbers say nothing of
/// its mods. What the grammar refuses is left as it is, for the parse to refuse.
fn numbers_as_zero(text: &str) -> std::borrow::Cow<'_, str> {
    let b = text.as_bytes();
    let number_byte = |c: u8| c.is_ascii_digit() || matches!(c, b'-' | b'+' | b'.' | b'e' | b'E');
    let (mut out, mut last, mut i, mut in_string) = (String::new(), 0, 0, false);
    while i < b.len() {
        let c = b[i];
        if in_string {
            match c {
                b'\\' => i += 1,
                b'"' => in_string = false,
                _ => {}
            }
            i += 1;
        } else if c == b'"' {
            in_string = true;
            i += 1;
        } else if c == b'-' || c.is_ascii_digit() {
            let end = i + b[i..].iter().take_while(|&&c| number_byte(c)).count();
            if json_number(&b[i..end]) && end - i > 1 {
                out.push_str(&text[last..i]);
                out.push('0');
                last = end;
            }
            i = end;
        } else {
            i += 1;
        }
    }
    if last == 0 {
        return std::borrow::Cow::Borrowed(text);
    }
    out.push_str(&text[last..]);
    std::borrow::Cow::Owned(out)
}

fn strict(v: &Json, depth: usize) -> std::result::Result<(), String> {
    match v {
        Json::Str(s) if s.contains('\0') => Err("a NUL in a string".into()),
        Json::Array(_) | Json::Object(_) if depth > LIST_DEPTH => {
            Err("arrays and objects too deep inside each other".into())
        }
        Json::Array(items) => items.iter().try_for_each(|x| strict(x, depth + 1)),
        Json::Object(m) => {
            m.iter().try_for_each(|(k, x)| strict(&Json::Str(k.clone()), depth).and_then(|()| strict(x, depth + 1)))
        }
        _ => Ok(()),
    }
}

/// (id, on) of mods.json's bytes, in the list's order; why not, when it is not a list (host/mods_list.c: one JSON
/// object in UTF-8, "mods" an array of objects with one "id", a string, and at most one "enabled", true or false;
/// "cheats" an object; each of the two at most once).
pub fn parse_list(raw: &[u8]) -> std::result::Result<Vec<(String, bool)>, String> {
    if raw.len() >= LIST_MAX {
        return Err("it is too large".into());
    }
    let text = std::str::from_utf8(raw).map_err(|_| "it is not UTF-8".to_string())?;
    let text = text.strip_prefix('\u{feff}').unwrap_or(text);
    let text = numbers_as_zero(text);
    let mut de = serde_json::Deserializer::from_str(&text);
    // (serde_json stops past 128 levels itself; the game's limit is checked below)
    let top = Json::deserialize(&mut de).map_err(|e| e.to_string())?;
    de.end().map_err(|e| e.to_string())?;
    strict(&top, 1)?;
    let Json::Object(members) = top else { return Err("it is not a JSON object".into()) };
    let count = |m: &[(String, Json)], k: &str| m.iter().filter(|(n, _)| n == k).count();
    if count(&members, "mods") > 1 || count(&members, "cheats") > 1 {
        return Err("\"mods\" or \"cheats\" twice".into());
    }
    let get = |m: &'_ [(String, Json)], k: &str| m.iter().find(|(n, _)| n == k).map(|(_, v)| v.clone());
    if get(&members, "cheats").is_some_and(|c| !matches!(c, Json::Object(_))) {
        return Err("\"cheats\" is not an object".into());
    }
    let mods = match get(&members, "mods") {
        None => Vec::new(),
        Some(Json::Array(a)) => a,
        Some(_) => return Err("\"mods\" is not an array".into()),
    };
    let mut out = Vec::new();
    for entry in mods {
        let Json::Object(fields) = entry else { return Err("an entry of \"mods\" is not an object".into()) };
        let Some(Json::Str(id)) = get(&fields, "id").filter(|_| count(&fields, "id") == 1) else {
            return Err("an entry of \"mods\" without one \"id\" that is a string".into());
        };
        let on = match get(&fields, "enabled") {
            None => true,
            Some(Json::Bool(b)) if count(&fields, "enabled") == 1 => b,
            _ => return Err("a mod's \"enabled\" is not true or false, once".into()),
        };
        out.push((id, on));
    }
    Ok(out)
}

/// (id, on) of longshot_mods.txt's lines, `on <name>` and `off <name>` (lines end at CR and LF).
pub fn old_list(text: &str) -> Vec<(String, bool)> {
    text.split(['\r', '\n'])
        .filter_map(|line| {
            line.strip_prefix("on ").map(|n| (n, true)).or_else(|| line.strip_prefix("off ").map(|n| (n, false)))
        })
        .map(|(n, on)| (format!("local/{n}"), on))
        .collect()
}

/// A mod's name as host/mods.c sorts the mods no list names (by bytes, A to Z as a to z, nothing else changed).
pub fn name_key(name: &str) -> Vec<u8> {
    name.bytes().map(|c| c.to_ascii_lowercase()).collect()
}

/// (name, path, on) in the list's order: those the list names, with its switches, then the rest by name, on (an id
/// twice: its first entry counts). With no list at `state`: the game folder's (`beside`, which the game copies to the
/// user folder at its next start), when it is a list; else the old list. What was read goes to `log`.
pub fn ordered(
    mods: Vec<(String, PathBuf)>,
    state: &Path,
    old: Option<&Path>,
    beside: Option<&Path>,
    log: &mut dyn FnMut(String),
) -> Vec<(String, PathBuf, bool)> {
    let mut mods = mods;
    mods.sort_by_key(|m| name_key(&m.0));
    let read = |p: &Path| -> std::result::Result<Vec<(String, bool)>, String> {
        let raw = std::fs::read(p).map_err(|e| e.to_string())?;
        parse_list(&raw)
    };
    let (mut named, mut source) = (Vec::new(), None);
    if state.exists() {
        source = Some(state.to_path_buf());
        match read(state) {
            Ok(n) => named = n,
            Err(e) => log(format!(
                "exefs: {} is not a list of mods ({e}): every mod is on, in the order of the folders' names, as in the game",
                state.display()
            )),
        }
    } else {
        if let Some(b) = beside.filter(|b| b.exists()) {
            match read(b) {
                Ok(n) => (named, source) = (n, Some(b.to_path_buf())),
                Err(e) => log(format!(
                    "exefs: {} is not a list of mods ({e}): not read, as the game does not copy it to {}",
                    b.display(),
                    state.display()
                )),
            }
        }
        if source.is_none()
            && let Some(o) = old.filter(|o| o.exists())
            && let Ok(raw) = std::fs::read(o)
        {
            (named, source) = (old_list(&String::from_utf8_lossy(&raw)), Some(o.to_path_buf()));
        }
    }
    log(format!(
        "exefs: the mods' order and switches: {}",
        source.map_or("no list (every mod on, by name)".to_string(), |s| s.display().to_string())
    ));
    let mut out = Vec::new();
    let mut placed = std::collections::HashSet::new();
    for (id, on) in named {
        if let Some((n, p)) = mods.iter().find(|(n, _)| format!("local/{n}") == id)
            && placed.insert(id.clone())
        {
            out.push((n.clone(), p.clone(), on));
        }
    }
    out.extend(mods.into_iter().filter(|(n, _)| !placed.contains(&format!("local/{n}"))).map(|(n, p)| (n, p, true)));
    out
}

/// The `.ips` and `.pchtxt` files of a mod's exefs folder, by name.
pub fn patch_files(mod_path: &Path) -> Vec<String> {
    let d = mod_path.join("exefs");
    let Ok(listing) = std::fs::read_dir(&d) else { return Vec::new() };
    let mut names: Vec<String> = listing
        .flatten()
        .filter(|e| e.path().is_file())
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .filter(|n| {
            let l = n.to_lowercase();
            l.ends_with(".ips") || l.ends_with(".pchtxt")
        })
        .collect();
    names.sort();
    names
}

// ---- the formats: offset in main's image -> byte

/// Writes: offset in main's image (may be negative or past it: refused later) to byte.
pub type Writes = BTreeMap<i64, u8>;

/// Whether `name` (hex, any case, trailing zeros left out or not) is main's build id.
pub fn same_build(name: &str, build_id: &str) -> bool {
    let n = name.trim().to_lowercase();
    !n.is_empty() && n.len() <= 64 && n.bytes().all(|c| c.is_ascii_hexdigit()) && {
        let pad = |s: &str| format!("{s:0<64}");
        pad(&n) == pad(&build_id.to_lowercase())
    }
}

/// The largest patch file read (an IPS or pchtxt of a mod is a few KB): a larger one is not a patch of main's.
pub const MAX_PATCH_FILE: u64 = 4 << 20;
/// The most bytes one file may write, runs and repeats counted (an IPS run of 64 KB is 3 bytes of the file).
pub const MAX_WRITTEN: usize = 1 << 20;

/// A file's writes, each inside main's image of `size` bytes: the first outside it, or past [`MAX_WRITTEN`], stops the
/// file (an offset or a run nothing in main could mean: a damaged or hostile file, not a patch).
struct Bounded {
    writes: Writes,
    size: u64,
    written: usize,
}

impl Bounded {
    fn new(size: u64) -> Bounded {
        Bounded { writes: Writes::new(), size, written: 0 }
    }

    fn put(&mut self, at: i64, bytes: &[u8]) -> std::result::Result<(), String> {
        let end = at.checked_add(bytes.len() as i64);
        if at < 0 || end.is_none_or(|e| e as u64 > self.size) {
            return Err(format!("a write at {at:#x} is outside main ({:#x} bytes)", self.size));
        }
        self.written += bytes.len();
        if self.written > MAX_WRITTEN {
            return Err(format!("it writes more than {} MB", MAX_WRITTEN >> 20));
        }
        for (i, &b) in bytes.iter().enumerate() {
            self.writes.insert(at + i as i64, b);
        }
        Ok(())
    }
}

/// IPS (`PATCH` ... `EOF`, 3-byte offsets) or IPS32 (`IPS32` ... `EEOF`, 4-byte offsets), writing main's image of
/// `size` bytes.
pub fn parse_ips(data: &[u8], size: u64) -> std::result::Result<Writes, String> {
    let (width, end): (usize, &[u8]) = match data.get(..5) {
        Some(b"PATCH") => (3, b"EOF"),
        Some(b"IPS32") => (4, b"EEOF"),
        _ => return Err("not an IPS or IPS32 file".into()),
    };
    let be = |b: &[u8]| b.iter().fold(0u64, |v, &x| v << 8 | u64::from(x));
    let mut writes = Bounded::new(size);
    let mut at = 5;
    loop {
        // (the end marker, and at most a 3-byte truncation record after it)
        if data.get(at..at + end.len()) == Some(end) && at + end.len() + 3 >= data.len() {
            return Ok(writes.writes);
        }
        let cut = || "the IPS file is cut short".to_string();
        let off = be(data.get(at..at + width).ok_or_else(cut)?) as i64;
        let size = be(data.get(at + width..at + width + 2).ok_or_else(cut)?) as usize;
        at += width + 2;
        let body: Vec<u8> = if size > 0 {
            let b = data.get(at..at + size).ok_or_else(cut)?.to_vec();
            at += size;
            b
        } else {
            // (a run: 2-byte length, 1 byte)
            let run = be(data.get(at..at + 2).ok_or_else(cut)?) as usize;
            let b = *data.get(at + 2).ok_or_else(cut)?;
            at += 3;
            vec![b; run]
        };
        writes.put(off - NSO_HEADER, &body)?;
    }
}

/// Python's `int(text, 0)`: decimal, or 0x/0o/0b with digits; underscores between digits.
fn int0(text: &str) -> Option<i64> {
    let (neg, t) = match text.strip_prefix('-') {
        Some(t) => (true, t),
        None => (false, text.strip_prefix('+').unwrap_or(text)),
    };
    let lower = t.to_lowercase();
    let (radix, digits) = match lower.get(..2) {
        Some("0x") => (16, &lower[2..]),
        Some("0o") => (8, &lower[2..]),
        Some("0b") => (2, &lower[2..]),
        _ => (10, lower.as_str()),
    };
    if digits.is_empty() || digits.starts_with('_') || digits.ends_with('_') || digits.contains("__") {
        return None;
    }
    if radix == 10 && digits.len() > 1 && digits.starts_with('0') && !digits.trim_start_matches(['0', '_']).is_empty() {
        return None;
    }
    let v = i64::from_str_radix(&digits.replace('_', ""), radix).ok()?;
    Some(if neg { -v } else { v })
}

/// A pchtxt value's bytes: hex digits in byte order, or a quoted string with C escapes.
pub fn pchtxt_value(token: &str) -> std::result::Result<Vec<u8>, String> {
    if let Some(rest) = token.strip_prefix('"') {
        let body = rest
            .strip_suffix('"')
            .filter(|_| token.len() >= 2)
            .ok_or_else(|| format!("a string without its closing quote: {token}"))?;
        let mut out = Vec::new();
        let mut chars = body.chars().peekable();
        while let Some(c) = chars.next() {
            if c != '\\' {
                let mut b = [0u8; 4];
                // (Python's unicode_escape reads the UTF-8 bytes as Latin-1: a letter past ASCII is its UTF-8 bytes)
                out.extend_from_slice(c.encode_utf8(&mut b).as_bytes());
                continue;
            }
            let Some(e) = chars.next() else { return Err("a string ending in a backslash".into()) };
            match e {
                'n' => out.push(b'\n'),
                't' => out.push(b'\t'),
                'r' => out.push(b'\r'),
                '0'..='7' => {
                    let mut v = e.to_digit(8).unwrap_or(0);
                    for _ in 0..2 {
                        match chars.peek().and_then(|c| c.to_digit(8)) {
                            Some(d) => {
                                v = v * 8 + d;
                                chars.next();
                            }
                            None => break,
                        }
                    }
                    out.push(u8::try_from(v).map_err(|_| "an octal escape past 255".to_string())?);
                }
                'x' => {
                    let h: String = chars.by_ref().take(2).collect();
                    out.push(u8::from_str_radix(&h, 16).map_err(|_| format!("a bad \\x escape in {token}"))?);
                }
                'a' => out.push(7),
                'b' => out.push(8),
                'f' => out.push(12),
                'v' => out.push(11),
                '\\' | '\'' | '"' => out.push(e as u8),
                '\n' => {}
                other => {
                    out.push(b'\\');
                    let mut b = [0u8; 4];
                    out.extend_from_slice(other.encode_utf8(&mut b).as_bytes());
                }
            }
        }
        return Ok(out);
    }
    if !token.len().is_multiple_of(2) || token.is_empty() || !token.bytes().all(|c| c.is_ascii_hexdigit()) {
        return Err(format!("not a hex value: {token}"));
    }
    Ok((0..token.len()).step_by(2).map(|i| u8::from_str_radix(&token[i..i + 2], 16).unwrap_or(0)).collect())
}

/// An IPSwitch file's build id (if it names one) and writes, into main's image of `size` bytes.
pub fn parse_pchtxt(text: &str, size: u64) -> std::result::Result<(Option<String>, Writes), String> {
    let (mut bid, mut shift, mut enabled, mut writes) = (None, 0i64, false, Bounded::new(size));
    for raw in text.lines() {
        let line = raw.split("//").next().unwrap_or_default().trim();
        if line.is_empty() {
            continue;
        }
        if line.starts_with("@stop") {
            break;
        }
        if let Some(b) = line.strip_prefix("@nsobid-") {
            bid = Some(b.trim().to_string());
        } else if line.starts_with("@enabled") {
            enabled = true;
        } else if line.starts_with("@disabled") {
            enabled = false;
        } else if line.starts_with("@flag") {
            let f: Vec<&str> = line.split_whitespace().collect();
            if f.len() >= 3 && f[1] == "offset_shift" {
                shift = int0(f[2]).ok_or_else(|| format!("a bad offset_shift: {}", f[2]))?;
            }
        } else if line.starts_with('@') || !enabled {
            continue;
        } else {
            // ([0-9A-Fa-f]+)\s+(".*"|\S+), the whole line: else a title in brackets or a line of text
            let hex_end = line.find(|c: char| !c.is_ascii_hexdigit()).unwrap_or(line.len());
            let rest = &line[hex_end..];
            let value = rest.trim_start();
            if hex_end == 0 || rest.len() == value.len() || value.is_empty() {
                continue;
            }
            let is_value = (value.starts_with('"') && value.len() >= 2 && value.ends_with('"'))
                || !value.contains(char::is_whitespace);
            if !is_value {
                continue;
            }
            let off = i64::from_str_radix(&line[..hex_end], 16)
                .ok()
                .and_then(|o| o.checked_add(shift)?.checked_sub(NSO_HEADER))
                .ok_or_else(|| format!("an offset past any module: {line}"))?;
            writes.put(off, &pchtxt_value(value)?)?;
        }
    }
    Ok((bid, writes.writes))
}

// ---- what a write meets in main

/// A patch file's kind.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Kind {
    /// It writes main's code (or both code and data).
    Code,
    /// It writes main's data only.
    Data,
    /// Every byte it writes is main's already, or is relocated over.
    Empty,
    /// For another version of the game.
    Other,
    /// Not supported as a whole (the note says why).
    Unsupported,
    /// It would stop a hook site (the note names it).
    Refused,
    /// Its mod is off.
    Off,
}

impl Kind {
    fn word(self) -> &'static str {
        match self {
            Kind::Code => "code",
            Kind::Data => "data",
            Kind::Empty => "empty",
            Kind::Other => "other",
            Kind::Unsupported => "unsupported",
            Kind::Refused => "refused",
            Kind::Off => "off",
        }
    }

    /// Whether its writes are applied.
    pub fn applies(self) -> bool {
        matches!(self, Kind::Code | Kind::Data)
    }
}

/// main as the patches meet it: its image as loaded (before relocation), the dynamic linker's tables and the words it
/// binds.
pub struct Main<'a> {
    nso: &'a Nso,
    code_end: u64,
    tables: Vec<(u64, u64)>,
    bound: BTreeMap<u64, RelocKind>,
}

impl<'a> Main<'a> {
    /// main's tables, from its module.
    pub fn new(nso: &'a Nso) -> Main<'a> {
        let d = |t| nso.dyn_value(t);
        let mut tables = Vec::new();
        let rel =
            u32::from_le_bytes(nso.image[nso.mod0 as usize + 4..nso.mod0 as usize + 8].try_into().unwrap_or_default())
                as i32;
        let start = nso.mod0.wrapping_add_signed(i64::from(rel));
        let mut end = start;
        while nso.image.get(end as usize..end as usize + 8).is_some_and(|b| b != [0; 8]) {
            end += 16;
        }
        tables.push((start, end + 16));
        use crate::nso::{
            DT_JMPREL, DT_PLTRELSZ, DT_RELA, DT_RELASZ, DT_RELR, DT_RELRSZ, DT_STRSZ, DT_STRTAB, DT_SYMTAB,
        };
        for (s, n) in [(DT_RELA, DT_RELASZ), (DT_JMPREL, DT_PLTRELSZ), (DT_RELR, DT_RELRSZ)] {
            if d(s) != 0 && d(n) != 0 {
                tables.push((d(s), d(s) + d(n)));
            }
        }
        if d(DT_SYMTAB) != 0 && d(DT_STRTAB) > d(DT_SYMTAB) {
            tables.push((d(DT_SYMTAB), d(DT_STRTAB)));
        }
        if d(DT_STRTAB) != 0 && d(DT_STRSZ) != 0 {
            tables.push((d(DT_STRTAB), d(DT_STRTAB) + d(DT_STRSZ)));
        }
        Main {
            nso,
            code_end: nso.segments[1].offset,
            tables,
            bound: nso.relocs.iter().map(|r| (r.offset, r.kind)).collect(),
        }
    }

    /// One file's writes: (kind, note, the writes kept: bytes that differ from main's).
    pub fn classify(&self, writes: &Writes) -> (Kind, String, Writes) {
        let size = self.nso.image.len() as i64;
        let mut keep = Writes::new();
        let mut relocated = 0;
        for (&off, &b) in writes {
            if !(0..size).contains(&off) {
                return (
                    Kind::Unsupported,
                    format!("it writes outside the game's code module at main+{off:X}"),
                    Writes::new(),
                );
            }
            let o = off as u64;
            if self.tables.iter().any(|&(a, e)| a <= o && o < e) {
                return (
                    Kind::Unsupported,
                    format!("it writes the dynamic linker's tables at main+{o:X}"),
                    Writes::new(),
                );
            }
            let word = (o.saturating_sub(7)..=o).find(|w| self.bound.contains_key(w));
            if let Some(w) = word {
                if self.bound[&w] == RelocKind::JumpSlot {
                    return (
                        Kind::Unsupported,
                        format!("it writes a function pointer the dynamic linker binds at main+{w:X}"),
                        Writes::new(),
                    );
                }
                // (a word the linker relocates: left out. With an explicit addend the linker writes over it, as on the
                // console; a DT_RELR word's addend was read from the module before the patch, and the image relocates
                // from that)
                relocated += usize::from(self.nso.image[o as usize] != b);
                continue;
            }
            if self.nso.image[o as usize] != b {
                keep.insert(off, b);
            }
        }
        let note = if relocated > 0 {
            format!(
                "{relocated} byte{} in words the dynamic linker relocates left out",
                if relocated == 1 { "" } else { "s" }
            )
        } else {
            String::new()
        };
        if keep.is_empty() {
            return (Kind::Empty, note, keep);
        }
        let kind = if keep.keys().any(|&o| (o as u64) < self.code_end) { Kind::Code } else { Kind::Data };
        (kind, note, keep)
    }

    /// One patch file (its name, its bytes): (kind, note, writes).
    pub fn classify_file(&self, name: &str, raw: &[u8]) -> (Kind, String, Writes) {
        let parsed = if name.to_lowercase().ends_with(".ips") {
            let stem = Path::new(name).file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
            if !same_build(&stem, &self.nso.build_id) {
                return (Kind::Other, String::new(), Writes::new());
            }
            parse_ips(raw, self.nso.image.len() as u64)
        } else {
            let text = String::from_utf8_lossy(raw);
            match parse_pchtxt(text.strip_prefix('\u{feff}').unwrap_or(&text), self.nso.image.len() as u64) {
                Ok((Some(bid), w)) if same_build(&bid, &self.nso.build_id) => Ok(w),
                Ok(_) => return (Kind::Other, String::new(), Writes::new()),
                Err(e) => Err(e),
            }
        };
        match parsed {
            Ok(w) => self.classify(&w),
            Err(e) => (Kind::Unsupported, e, Writes::new()),
        }
    }
}

/// One patch file, as the lift and the list see it.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PatchFile {
    /// Its mod's name.
    #[serde(rename = "mod")]
    pub mod_name: String,
    /// The file's name in the mod's exefs folder.
    pub file: String,
    /// FNV-1a of its bytes, 8 hex digits.
    pub hash: String,
    /// What it is.
    pub kind: Kind,
    /// Why, for a file not applied as it is.
    pub note: String,
    /// Whether its mod is on.
    pub on: bool,
    /// Its writes, (offset in main's image, byte), by offset.
    pub writes: Vec<(u64, u8)>,
}

/// The game folder's mods as the build reads them, by the game's rule: the list file it reads ([`list_file`]), and
/// (name, path, on) in that list's order ([`ordered`]: the game folder's list while the user folder has none, the old
/// list while there is no mods.json). Every line said goes to `log`.
pub fn mod_order(cx: &Context, log: &mut dyn FnMut(String)) -> (PathBuf, Vec<(String, PathBuf, bool)>) {
    let listed = list_file(cx, log);
    let (mut old, mut beside) = (Some(cx.game.join(OLD_LIST_NAME)), Some(cx.game.join(LIST_NAME)));
    if cx.options_file.is_some() {
        // (a settings file of the run's own: the game folder's lists are the player's, not read)
        (old, beside) = (None, None);
    } else if beside.as_ref().map(|b| std::path::absolute(b).ok()) == Some(std::path::absolute(&listed).ok()) {
        beside = None;
    }
    let mods = ordered(find_mods(&cx.mods_root()), &listed, old.as_deref(), beside.as_deref(), log);
    (listed, mods)
}

/// The patch files of the mods, each classified, in the list's order. `tables`: the hook sites' tables, for the clash
/// check. Every line said goes to `log`.
pub fn collect(
    main: &Nso,
    cx: &Context,
    tables: Option<&sites::Tables>,
    log: &mut dyn FnMut(String),
) -> Result<Vec<PatchFile>> {
    let mut said = Vec::new();
    let (_, mods) = mod_order(cx, &mut |l| said.push(l));
    let files: Vec<(String, PathBuf, bool, String)> = mods
        .into_iter()
        .flat_map(|(n, p, on)| patch_files(&p).into_iter().map(move |f| (n.clone(), p.clone(), on, f)))
        .collect();
    if files.is_empty() {
        return Ok(Vec::new());
    }
    said.into_iter().for_each(&mut *log);
    let m = Main::new(main);
    let mut out = Vec::new();
    for (name, path, on, f) in files {
        let p = path.join("exefs").join(&f);
        let len = std::fs::metadata(&p).at(&p)?.len();
        let raw = if len > MAX_PATCH_FILE { Vec::new() } else { std::fs::read(&p).at(&p)? };
        let (kind, note, writes) = if !on {
            (Kind::Off, String::new(), Writes::new())
        } else if len > MAX_PATCH_FILE {
            (Kind::Unsupported, format!("{} MB: larger than any patch file", len >> 20), Writes::new())
        } else {
            m.classify_file(&f, &raw)
        };
        let shown = if !note.is_empty() {
            format!(" ({note})")
        } else if !writes.is_empty() {
            format!(" ({} bytes)", writes.len())
        } else {
            String::new()
        };
        log(format!("exefs: {:<11} {name}/exefs/{f}{shown}", kind.word()));
        out.push(PatchFile {
            mod_name: name,
            file: f,
            hash: format!("{:08x}", fnv32(&raw)),
            kind,
            note,
            on,
            writes: writes.into_iter().map(|(o, b)| (o as u64, b)).collect(),
        });
    }
    if let Some(tables) = tables {
        refuse_clashes(main, tables, &mut out)?;
    }
    Ok(out)
}

/// A site placed in main's shipped code: the site, its code site, its signature's word index (none for a site in
/// another's function), its function's entry (word index), and the words it needs as they are.
type Placed<'a> = (&'a sites::Site, &'a sites::CodeSite, Option<usize>, i64, std::collections::BTreeSet<i64>);

/// The forms whose hook goes at an instruction inside the function (its offset counts).
fn at_offset(form: sites::Form) -> bool {
    use sites::Form::*;
    matches!(form, After | Before | Replace | Branch | Allow | Jump)
}

/// A code or data file that changes the code a hook site is found by or hooked at, or makes its signature match a
/// second place, is refused, its note naming the site: the site is the engine's, and without this the lift would stop.
/// Each file is checked on its own against main as it ships. Returns the refused files' indexes.
pub fn refuse_clashes(main: &Nso, tables: &sites::Tables, files: &mut [PatchFile]) -> Result<Vec<usize>> {
    let host = tables.host().map_err(|e| Error::format("hooks", e.to_string()))?;
    let Some(sites) =
        sites::load(tables, &main.build_id, host.as_ref()).map_err(|e| Error::format("hooks", e.to_string()))?
    else {
        return Ok(Vec::new());
    };
    let text_end = (main.segments[0].offset + main.segments[0].size) as usize;
    let words: Vec<u32> = main.image[..text_end.min(main.image.len())]
        .as_chunks::<4>()
        .0
        .iter()
        .map(|c| u32::from_le_bytes(*c))
        .collect();
    let n = words.len();
    let code: Vec<(&sites::Site, &sites::CodeSite)> = sites.iter().filter_map(|s| s.code().map(|c| (s, c))).collect();
    // (site, signature at (word index), entry, the words it needs as they are)
    let mut placed: Vec<Placed> = Vec::new();
    let mut entries = BTreeMap::new();
    let guarded = |c: &sites::CodeSite, at: Option<usize>, entry: i64| {
        let mut out = std::collections::BTreeSet::new();
        if let (Some(at), Some(sig)) = (at, &c.signature) {
            out.extend((at as i64)..(at + sig.len()) as i64);
        }
        if let Some(off) = c.offset {
            out.insert(entry + if at_offset(c.form) { (off / 4) as i64 } else { 0 });
        }
        for g in &c.guards {
            let start = entry + (g.offset / 4) as i64;
            out.extend(start..start + g.signature.len() as i64);
        }
        if c.form == sites::Form::Jump
            && let Some(to) = c.to
        {
            out.insert(entry + (to / 4) as i64);
        }
        out
    };
    for &(s, c) in &code {
        let Some(sig) = &c.signature else { continue };
        let hits = sig.find(&words, 0, 2);
        if hits.len() == 1 {
            let at = (hits[0] / 4) as usize;
            let entry = at as i64 - c.signature_offset / 4;
            entries.insert(s.name.clone(), entry);
            placed.push((s, c, Some(at), entry, guarded(c, Some(at), entry)));
        }
    }
    for &(s, c) in &code {
        if let Some(inside) = &c.inside
            && let Some(&e) = entries.get(inside)
        {
            placed.push((s, c, None, e, guarded(c, None, e)));
        }
    }
    let mut refused = std::collections::BTreeSet::new();
    for (i, f) in files.iter_mut().enumerate() {
        if !f.kind.applies() {
            continue;
        }
        let mut new: BTreeMap<i64, u32> = BTreeMap::new();
        for &(off, byte) in &f.writes {
            let k = off as usize;
            if k < 4 * n {
                let w = new.get(&((k / 4) as i64)).copied().unwrap_or(words[k / 4]);
                let shift = 8 * (k % 4);
                new.insert((k / 4) as i64, (w & !(0xff << shift)) | (u32::from(byte) << shift));
            }
        }
        new.retain(|&k, w| *w != words[k as usize]);
        if new.is_empty() {
            continue;
        }
        let word_at = |t: usize| new.get(&(t as i64)).copied().unwrap_or(words[t]);
        let mut why = None;
        for (s, c, at, e, need) in &placed {
            if let Some(hit) = need.iter().find(|k| new.contains_key(k)) {
                why = Some(format!(
                    "it changes f_{:x}+{:#x}, the code the site is found by or hooked at: it would stop the game's hook site {} \
                     (docs/dev/reference/hooks.md)",
                    c.function,
                    4 * (hit - e),
                    s.name
                ));
                break;
            }
            let (Some(at), Some(sig)) = (at, &c.signature) else { continue };
            let starts: std::collections::BTreeSet<i64> =
                new.keys().flat_map(|&k| (0..sig.len() as i64).map(move |j| k - j)).collect();
            let second = starts.iter().any(|&t| {
                t >= 0
                    && t as usize != *at
                    && t as usize + sig.len() <= n
                    && sig.words().iter().enumerate().all(|(j, m)| m.matches(word_at(t as usize + j)))
            });
            if second {
                why = Some(format!(
                    "it makes the site's signature match a second place, so the site cannot be found: it would stop the game's \
                     hook site {} (docs/dev/reference/hooks.md)",
                    s.name
                ));
                break;
            }
        }
        if let Some(note) = why {
            f.kind = Kind::Refused;
            f.note = note;
            refused.insert(i);
        }
    }
    Ok(refused.into_iter().collect())
}

/// `exefs_patches.txt` in the game folder: what the build applied, a line a file (host/mods.c exefs_status).
pub fn list_text(files: &[PatchFile]) -> String {
    let mut lines = vec![
        "# The mods' ExeFS patch files this game was built with (longshot-build): mod, file, FNV-1a of its bytes, kind, note"
            .to_string(),
    ];
    lines.extend(
        files.iter().filter(|f| f.on).map(|f| {
            format!("{}\t{}\t{}\t{}\t{}", f.mod_name, f.file, f.hash, f.kind.word(), f.note.replace('\t', " "))
        }),
    );
    lines.join("\n") + "\n"
}

/// The list written (only when it changed).
pub fn write_list(files: &[PatchFile], path: &Path) -> Result<()> {
    build_core::fsx::write_if_changed(path, list_text(files).as_bytes()).map(|_| ())
}

/// The applied files as the JSON the lift's key and the image read (the code and data files only: the rest change
/// nothing in the game).
pub fn to_json(files: &[PatchFile]) -> Vec<u8> {
    let applied: Vec<&PatchFile> = files.iter().filter(|f| f.kind.applies()).collect();
    serde_json::to_vec(&applied).unwrap_or_default()
}

/// The files of [`to_json`]'s JSON.
pub fn from_json(bytes: &[u8]) -> Result<Vec<PatchFile>> {
    serde_json::from_slice(bytes).map_err(|e| Error::format("exefs patches", e.to_string()))
}

/// What [`apply`] did.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Applied {
    /// Bytes written.
    pub bytes: usize,
    /// Files applied.
    pub files: usize,
    /// Where main's code ends now, when a code cave made the padding after it code.
    pub cave_end: Option<u64>,
}

/// The code and data files' writes into main's image, before it is relocated (the later file wins); the padding
/// after main's code that a cave was written into becomes code (its `.text` reaches the last word written).
pub fn apply(main: &mut Nso, files: &[PatchFile]) -> Result<Applied> {
    let (text_off, text_size) = (main.segments[0].offset, main.segments[0].size);
    let rodata = main.segments[1].offset;
    let mut done = Applied::default();
    let mut cave_end = 0u64;
    for f in files.iter().filter(|f| f.kind.applies()) {
        for &(off, b) in &f.writes {
            let slot = main.image.get_mut(off as usize).ok_or_else(|| {
                Error::player(
                    "exefs_patch_past_main",
                    format!("The mod {}'s {} writes past main's image: turn it off.", f.mod_name, f.file),
                )
            })?;
            *slot = b;
            done.bytes += 1;
            if (text_off + text_size..rodata).contains(&off) {
                cave_end = cave_end.max((off + 4) & !3);
            }
        }
        done.files += 1;
    }
    if cave_end != 0 {
        main.segments[0].size = cave_end - text_off;
        done.cave_end = Some(cave_end);
    }
    Ok(done)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ips(records: &[(u32, &[u8])]) -> Vec<u8> {
        let mut out = b"PATCH".to_vec();
        for (off, body) in records {
            out.extend_from_slice(&off.to_be_bytes()[1..]);
            out.extend_from_slice(&(body.len() as u16).to_be_bytes());
            out.extend_from_slice(body);
        }
        out.extend_from_slice(b"EOF");
        out
    }

    #[test]
    fn ips_and_ips32() {
        let w = parse_ips(&ips(&[(0x140, &[1, 2])]), 0x1000).unwrap();
        assert_eq!(w.into_iter().collect::<Vec<_>>(), [(0x40, 1), (0x41, 2)]);
        let mut run = b"IPS32".to_vec();
        run.extend_from_slice(&[0, 0, 1, 0, 0, 0, 0, 3, 9]);
        run.extend_from_slice(b"EEOF");
        assert_eq!(parse_ips(&run, 0x1000).unwrap().len(), 3);
        assert!(parse_ips(b"PATCH\x00\x01", 0x1000).is_err());
        assert!(parse_ips(b"NOPE!", 0x1000).is_err());
    }

    #[test]
    fn a_write_outside_main_or_a_bomb_of_runs_stops_the_file() {
        assert!(parse_ips(&ips(&[(0x100 + 0xfff, &[1, 2])]), 0x1000).is_err(), "one byte past main's end");
        assert!(parse_ips(&ips(&[(0x10, &[1])]), 0x1000).is_err(), "inside the NSO header, before main's image");
        // (runs of 64 KB, each 8 bytes of the file: 20 of them write 1.3 MB)
        let mut bomb = b"PATCH".to_vec();
        for i in 0..20u32 {
            bomb.extend_from_slice(&(0x100 + (i % 16) * 0x10000).to_be_bytes()[1..]);
            bomb.extend_from_slice(&[0, 0, 0xff, 0xff, 7]);
        }
        bomb.extend_from_slice(b"EOF");
        let e = parse_ips(&bomb, 1 << 22).unwrap_err();
        assert!(e.contains("more than"), "{e}");
        assert!(parse_pchtxt("@enabled\n7fffffffffffffff 00\n", 0x1000).is_err(), "an offset that overflows");
        assert!(parse_pchtxt("@flag offset_shift 0x7fffffffffffffff\n@enabled\n10 00\n", 0x1000).is_err());
        assert!(parse_pchtxt("@enabled\n10ff 0000\n", 0x1000).is_err(), "past main");
        assert!(parse_pchtxt("@enabled\n10fe 0000\n", 0x1000).is_ok(), "main's last two bytes");
    }

    #[test]
    fn pchtxt() {
        let text = "@nsobid-E0\n@flag offset_shift 0x100\n// a comment\n[a title]\n@enabled\n00000040 1F2003D5 // nop\n44 \"A\\n\"\n@disabled\n48 FF\n@enabled\n@stop\n4c FF\n";
        let (bid, w) = parse_pchtxt(text, 0x1000).unwrap();
        assert_eq!(bid.as_deref(), Some("E0"));
        assert_eq!(
            w.into_iter().collect::<Vec<_>>(),
            [(0x40, 0x1f), (0x41, 0x20), (0x42, 0x03), (0x43, 0xd5), (0x44, b'A'), (0x45, b'\n')]
        );
        assert!(pchtxt_value("ABC").is_err() && pchtxt_value("\"open").is_err());
        assert_eq!(int0("0x10"), Some(16));
        assert_eq!(int0("-8"), Some(-8));
        assert_eq!(int0("1_000"), Some(1000));
        assert_eq!(int0("08"), None);
    }

    #[test]
    fn builds_match_with_zeros_left_off() {
        assert!(same_build("E0F3", "e0f3000000"));
        assert!(!same_build("e0f4", "e0f3"));
        assert!(!same_build("", "e0f3") && !same_build("xyz", "e0f3"));
    }

    #[test]
    fn the_list_s_rules() {
        assert_eq!(
            parse_list(br#"{"mods":[{"id":"local/a","enabled":false},{"id":"local/b"}],"cheats":{}}"#).unwrap(),
            [("local/a".to_string(), false), ("local/b".to_string(), true)]
        );
        for bad in [
            &br#"{"mods":[],"mods":[]}"#[..],
            br#"{"mods":[{"id":"a","id":"b"}]}"#,
            br#"{"mods":[{"id":1}]}"#,
            br#"{"mods":[{"id":"a","enabled":1}]}"#,
            br#"{"cheats":[]}"#,
            br#"[1]"#,
            br#"{"mods":[{"id":"a\u0000"}]}"#,
            br#"{"mods":{}}"#,
        ] {
            assert!(parse_list(bad).is_err(), "{}", String::from_utf8_lossy(bad));
        }
        let deep = format!("{{\"x\":{}{}}}", "[".repeat(70), "]".repeat(70));
        assert!(parse_list(deep.as_bytes()).is_err());
        // (a number of any size is a number, as in the game; the grammar's refusals stay refused, in a string or not)
        let big =
            format!(r#"{{"n":[{}, 1e999, -0.5E+3],"mods":[{{"id":"local/a","enabled":false}}]}}"#, "9".repeat(5000));
        assert_eq!(parse_list(big.as_bytes()).unwrap(), [("local/a".to_string(), false)]);
        for bad in ["01", "1.", ".5", "+1", "1e", "-", "1-2", "0x10"] {
            assert!(parse_list(format!(r#"{{"n":{bad}}}"#).as_bytes()).is_err(), "{bad}");
        }
        assert_eq!(parse_list(br#"{"mods":[{"id":"local/12345"}],"s":"9\"99 1e999"}"#).unwrap()[0].0, "local/12345");
        assert_eq!(old_list("on a\r\noff b\nnope"), [("local/a".to_string(), true), ("local/b".to_string(), false)]);
    }

    #[test]
    fn mods_are_found_and_ordered() {
        let d = crate::nup::tests::scratch("patches-mods");
        for m in ["mods/Zed/exefs", "mods/alpha/romfs", "mods/pack/inner/exefs", "mods/_off/exefs", "mods/Beta/cheats"]
        {
            std::fs::create_dir_all(d.join(m)).unwrap();
        }
        let found = find_mods(&d.join("mods"));
        let names: Vec<&str> = found.iter().map(|f| f.0.as_str()).collect();
        assert_eq!(names, ["Beta", "Zed", "alpha", "pack/inner"]);
        std::fs::write(
            d.join(LIST_NAME),
            br#"{"mods":[{"id":"local/pack/inner","enabled":false},{"id":"local/Zed"}]}"#,
        )
        .unwrap();
        let order = ordered(found, &d.join(LIST_NAME), None, None, &mut |_| {});
        let got: Vec<(&str, bool)> = order.iter().map(|o| (o.0.as_str(), o.2)).collect();
        assert_eq!(got, [("pack/inner", false), ("Zed", true), ("alpha", true), ("Beta", true)]);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn writes_are_classified_against_main() {
        let n = Nso::parse("main".into(), &crate::nso::tests::synthetic(0xe0, false)).unwrap();
        let m = Main::new(&n);
        let w = |v: &[(i64, u8)]| v.iter().copied().collect::<Writes>();
        assert_eq!(m.classify(&w(&[(0x40, 0)])).0, Kind::Code);
        assert_eq!(m.classify(&w(&[(0x330, 7)])).0, Kind::Data);
        assert_eq!(m.classify(&w(&[(0x40, 0x1f)])).0, Kind::Empty, "the byte is main's already");
        assert_eq!(m.classify(&w(&[(-1, 0)])).0, Kind::Unsupported);
        assert_eq!(m.classify(&w(&[(0x200, 1)])).0, Kind::Unsupported, "the dynamic section");
        assert_eq!(m.classify(&w(&[(0x309, 1)])).0, Kind::Unsupported, "a bound function pointer");
        let (k, note, _) = m.classify(&w(&[(0x301, 9)]));
        assert_eq!((k, note.as_str()), (Kind::Empty, "1 byte in words the dynamic linker relocates left out"));
        assert_eq!(m.classify_file("E0.ips", &ips(&[(0x140, &[0])])).0, Kind::Code);
        assert_eq!(m.classify_file("E1.ips", &ips(&[(0x140, &[0])])).0, Kind::Other);
    }

    #[test]
    fn a_cave_after_the_code_becomes_code() {
        let mut n = Nso::parse("main".into(), &crate::nso::tests::synthetic(0xe0, false)).unwrap();
        // (.text is 0..0x100 and .rodata starts at 0x100 here: shrink .text to make padding)
        n.segments[0].size = 0xf0;
        let files = vec![PatchFile {
            mod_name: "m".into(),
            file: "E0.ips".into(),
            hash: "0".into(),
            kind: Kind::Code,
            note: String::new(),
            on: true,
            writes: vec![(0xf4, 0xaa)],
        }];
        let done = apply(&mut n, &files).unwrap();
        assert_eq!(done, Applied { bytes: 1, files: 1, cave_end: Some(0xf8) });
        assert_eq!((n.image[0xf4], n.segments[0].size), (0xaa, 0xf8));
        assert_eq!(from_json(&to_json(&files)).unwrap(), files);
        assert!(list_text(&files).ends_with("m\tE0.ips\t0\tcode\t\n"));
    }
}
