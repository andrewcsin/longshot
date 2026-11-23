//! `mods-trust.json`: what the player said yes to that would let a mod's code run as the player, kept where the
//! confined game cannot write it (`docs/dev/reference/mods.md#the-trust-file`).
//!
//! ```json
//! { "mods": [ { "id": "<the mod's id>", "accepted": "sha256:<64 hex>", "granted": ["memory.write"] }, ... ] }
//! ```
//!
//! `"accepted"` is the hash of the mod's code the player accepted, and `"granted"` the permissions of the unsafe tier
//! the player granted it ([`UNSAFE`]). `mods.json`, which the confined game writes, keeps the order, the switches and
//! the other grants; an `"accepted"` or an unsafe `"granted"` there counts for nothing. Its shape is `mods.json`'s
//! ([`ModsList`]) without the switches. Written in place (never a new file moved over it), so the sandbox's read rule,
//! made on the file at the start, holds for the whole run.
//!
//! The broker's side (a confined game's request to take a grant back) stays with the host's broker.

use super::list::{ListError, ListMod, ModsList};
use crate::json::{self, Kind, Rules};

/// What the trust file's name ends with, beside the list's.
pub const SUFFIX: &str = "-trust.json";

/// The permissions whose grant the trust file keeps: the unsafe tier's that a player's mod may hold. (`native` stays,
/// so an old file's grant of it stays where it is; it grants nothing now.)
pub const UNSAFE: [&str; 5] = ["memory.read", "memory.write", "hooks.unsafe", "native", "exefs"];

/// Why an edit of the trust file is refused. Its code is stable.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum TrustError {
    /// The id is not one the file may name.
    #[error("not a mod's id")]
    Id,
    /// The value is not one the key takes.
    #[error("the value is not one the key takes")]
    Value,
    /// The file's text is not a list.
    #[error("{0}")]
    NotAList(#[from] ListError),
}

impl TrustError {
    /// The stable code: 1 the id, 2 the value, 3 the file.
    #[must_use]
    pub fn code(&self) -> u16 {
        match self {
            TrustError::Id => 1,
            TrustError::Value => 2,
            TrustError::NotAList(_) => 3,
        }
    }
}

fn sep(c: char) -> bool {
    c == '/' || c == '\\'
}

/// Whether `a` and `b` name one folder, separators alike and trailing ones aside (on Windows, any case).
fn same_path(a: &str, b: &str) -> bool {
    let a = a.trim_end_matches(sep);
    let b = b.trim_end_matches(sep);
    a.len() == b.len()
        && a.chars().zip(b.chars()).all(|(x, y)| {
            let (x, y) = if cfg!(windows) { (x.to_ascii_lowercase(), y.to_ascii_lowercase()) } else { (x, y) };
            x == y || (sep(x) && sep(y))
        })
}

/// The trust file of the list at `list_path`: its name without `.json` (when it has it), then [`SUFFIX`], beside it;
/// in `game_dir` (the game folder) when the list is in the game folder's `user/` folder, which the sandbox lets the
/// game write. `None` for no list.
#[must_use]
pub fn path(list_path: &str, game_dir: Option<&str>) -> Option<String> {
    if list_path.is_empty() {
        return None;
    }
    let base = list_path.rfind(sep).map_or(0, |i| i + 1);
    let name = &list_path[base..];
    let stem = if name.len() > 5 && name.ends_with(".json") { &name[..name.len() - 5] } else { name };
    if let Some(game) = game_dir.filter(|g| !g.is_empty())
        && base >= 6
    {
        let dir = &list_path[..base - 1];
        let parent_end = dir.rfind(sep).map_or(0, |i| i + 1);
        if &dir[parent_end..] == "user" && parent_end > 0 && same_path(&list_path[..parent_end - 1], game) {
            let sepc = &list_path[base - 1..base];
            return Some(format!("{}{sepc}{stem}{SUFFIX}", game.trim_end_matches(sep)));
        }
    }
    Some(format!("{}{stem}{SUFFIX}", &list_path[..base]))
}

/// Whether a permission's grant is the trust file's.
#[must_use]
pub fn is_unsafe(permission: &str) -> bool {
    UNSAFE.contains(&permission)
}

/// A mod's id the file may name: UTF-8 text of 1 to 600 bytes, no control character.
#[must_use]
pub fn id_ok(id: &str) -> bool {
    !id.is_empty() && id.len() <= 600 && !id.bytes().any(|c| c < 0x20 || c == 0x7f)
}

/// Whether `value` is one `key` takes: `"accepted"` `sha256:` and 64 lower-case hex digits; `"granted"` a JSON array
/// of names of [`UNSAFE`], each at most once (`[]` none).
#[must_use]
pub fn value_ok(key: &str, value: &str) -> bool {
    match key {
        "accepted" => {
            value.len() == 71
                && value.starts_with("sha256:")
                && value[7..].bytes().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c))
        }
        "granted" => {
            let Ok(v) = json::parse(value, Rules::MANIFEST) else { return false };
            let Kind::Array(items) = &v.kind else { return false };
            let mut seen = Vec::new();
            items.iter().all(|e| match e.as_str() {
                Some(s) if is_unsafe(s) && !seen.contains(&s) => {
                    seen.push(s);
                    true
                }
                _ => false,
            })
        }
        _ => false,
    }
}

/// The file's text (`None` or empty: none yet) with `id`'s `key` set to `value` (`"accepted"`: the hash, written as
/// a JSON string; `"granted"`: the JSON array as it is), as the new text.
pub fn edit(text: Option<&[u8]>, id: &str, key: &str, value: &str) -> Result<String, TrustError> {
    if !id_ok(id) {
        return Err(TrustError::Id);
    }
    if !value_ok(key, value) {
        return Err(TrustError::Value);
    }
    let mut list = match text {
        Some(t) if !t.is_empty() => ModsList::parse(t)?,
        _ => ModsList::default(),
    };
    // (an id twice: its first entry counts)
    if list.entry(id).is_none() {
        list.mods.push(ListMod::new(id, true));
    }
    let e = list.entry_mut(id).expect("the entry was just made");
    if key == "accepted" {
        e.set_string(key, value);
    } else {
        e.set_raw(key, value);
    }
    Ok(list.write_trust())
}

/// Two `"granted"` arrays as one (JSON text each, `None` none): `listed`'s names that are not the trust file's
/// (`mods.json`'s), then `trusted`'s that are, each once. A name that is not plain (a quote, a backslash, a control
/// character) is left out. `None` when both are `None`.
#[must_use]
pub fn granted(listed: Option<&str>, trusted: Option<&str>) -> Option<String> {
    if listed.is_none() && trusted.is_none() {
        return None;
    }
    let mut names: Vec<String> = Vec::new();
    for (json, want) in [(listed, false), (trusted, true)] {
        let Some(Ok(v)) = json.map(|j| json::parse(j, Rules::LIST)) else { continue };
        let Kind::Array(items) = v.kind else { continue };
        for e in &items {
            let Some(s) = e.as_str() else { continue };
            let plain = !s.is_empty() && s.bytes().all(|c| c >= 0x20 && c != b'"' && c != b'\\' && c != 0x7f);
            if is_unsafe(s) != want || !plain || s.len() + 2 >= 1024 || names.iter().any(|n| n == s) {
                continue;
            }
            names.push(s.to_owned());
        }
    }
    let quoted: Vec<String> = names.iter().map(|n| format!("\"{n}\"")).collect();
    Some(format!("[{}]", quoted.join(",")))
}

/// The names of a `"granted"` JSON array (non-strings and anything not an array: none).
#[must_use]
pub fn names(json: &str) -> Vec<String> {
    match json::parse(json, Rules::LIST) {
        Ok(v) => match v.kind {
            Kind::Array(items) => items.iter().filter_map(|e| e.as_str().map(str::to_owned)).collect(),
            _ => Vec::new(),
        },
        Err(_) => Vec::new(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn its_place() {
        assert_eq!(path("/g/user/mods.json", Some("/g/")).as_deref(), Some("/g/mods-trust.json"));
        assert_eq!(path("/home/p/.config/l/mods.json", Some("/g")).as_deref(), Some("/home/p/.config/l/mods-trust.json"));
        assert_eq!(path("/x/inst.json", None).as_deref(), Some("/x/inst-trust.json"));
        assert_eq!(path("list", None).as_deref(), Some("list-trust.json"));
        assert_eq!(path("", None), None);
    }

    #[test]
    fn edits_keep_the_file_and_check_the_value() {
        let hash = format!("sha256:{}", "a".repeat(64));
        let one = edit(None, "a/b", "accepted", &hash).unwrap();
        let two = edit(Some(one.as_bytes()), "a/b", "granted", "[\"memory.read\"]").unwrap();
        let l = ModsList::parse(two.as_bytes()).unwrap();
        assert_eq!(l.mods.len(), 1);
        assert_eq!(l.mods[0].raw("granted"), Some("[\"memory.read\"]"));
        assert_eq!(edit(None, "a/b", "granted", "[\"state.read\"]"), Err(TrustError::Value));
        assert_eq!(edit(None, "a/b", "granted", "[\"memory.read\",\"memory.read\"]"), Err(TrustError::Value));
        assert_eq!(edit(None, "", "accepted", &hash), Err(TrustError::Id));
    }

    #[test]
    fn granted_lists_join() {
        let g = granted(Some("[\"storage\",\"memory.read\"]"), Some("[\"memory.write\",\"storage\"]"));
        assert_eq!(g.as_deref(), Some("[\"storage\",\"memory.write\"]"));
        assert_eq!(granted(None, None), None);
        assert_eq!(granted(Some("[]"), None).as_deref(), Some("[]"));
    }
}
