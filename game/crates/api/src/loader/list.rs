//! `mods.json`, the one list of which mods are on and in which order: its text read and written, no files (the
//! loader has those; the game's build reads the same file by the same rules).
//!
//! ```json
//! { "mods":   [ { "id": "owner/name", "enabled": true }, ... ],
//!   "cheats": { "<a cheat's key>": true, ... } }
//! ```
//!
//! The array's order is the list's order: a mod lower in it wins a file two mods have. The launcher writes this file
//! too, so what this code does not know is kept exactly as it is written, in its place: other keys beside `"mods"` and
//! `"cheats"`, other keys in a mod's object (`"version"`, `"granted"`), entries of mods that are not there, a cheat
//! whose value is not `true` or `false`.
//!
//! A launcher profile's `profile.json` is the same list with each mod's switch under `"on"` ([`SwitchKey`]; the
//! profile's other keys, its name, its game, are kept as above): docs/dev/reference/profiles.md.
//!
//! `"cheats"` is read only to be kept: the cheats' switches are the cheats mod's own storage now, which takes an older
//! list's switches once (`api::services::native`'s `legacy_cheats`). A profile never gets one.
//!
//! Read strictly: the text is one JSON object (RFC 8259) in UTF-8, a byte order mark before it allowed; `"mods"` an
//! array of objects, each with one `"id"` that is a string and at most one `"enabled"` that is `true` or `false`
//! (none: on); `"cheats"` an object; `"mods"` and `"cheats"` at most once. Anything else is not a list, and nothing of
//! it is used. An id twice: its first entry is the mod's. A cheat's key twice: the later one counts, and both are kept.

use crate::json::{self, Kind, Node, Rules};

/// A file of this many bytes or more is not a list (a thousand mods are about 60 KB).
pub const LIST_MAX: usize = 1 << 20;

/// Why a text is not a list. Its code is stable (the control bridge and the tests compare it).
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum ListError {
    /// The text is not JSON by the list's rules.
    #[error("{0}")]
    Json(#[from] json::JsonError),
    /// It is JSON, and not a list: what is wrong.
    #[error("{0}")]
    Shape(&'static str),
}

impl ListError {
    /// The stable code: 1 not JSON, 2 not a list's shape.
    #[must_use]
    pub fn code(&self) -> u16 {
        match self {
            ListError::Json(_) => 1,
            ListError::Shape(_) => 2,
        }
    }
}

/// The key of a mod's switch in its entry.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum SwitchKey {
    /// `"enabled"`: `mods.json`.
    #[default]
    Enabled,
    /// `"on"`: a launcher profile's `profile.json`.
    On,
}

impl SwitchKey {
    /// The key's name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            SwitchKey::Enabled => "enabled",
            SwitchKey::On => "on",
        }
    }

    /// The list file's key: `"on"` for a file named `profile.json` (a launcher profile's), else `"enabled"`.
    #[must_use]
    pub fn of_path(path: &std::path::Path) -> SwitchKey {
        if path.file_name().is_some_and(|n| n == profile_mods::FILE) { SwitchKey::On } else { SwitchKey::Enabled }
    }
}

/// A key this code does not know, and its value's JSON text exactly as the file has it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Extra {
    /// The key, decoded.
    pub key: String,
    /// The value's JSON text, as written.
    pub raw: String,
}

/// One entry of `"mods"`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ListMod {
    /// The mod's id (`"owner/name"`, or `"local/<its folder>"` for a mod without a manifest).
    pub id: String,
    /// Its switch (none in the file: on).
    pub enabled: bool,
    /// Its other keys, in the file's order.
    pub extra: Vec<Extra>,
}

impl ListMod {
    /// A new entry, on, with nothing else.
    #[must_use]
    pub fn new(id: impl Into<String>, enabled: bool) -> Self {
        Self { id: id.into(), enabled, extra: Vec::new() }
    }

    /// The raw JSON of a key it keeps as written (`"granted"`, `"version"`).
    #[must_use]
    pub fn raw(&self, key: &str) -> Option<&str> {
        self.extra.iter().find(|e| e.key == key).map(|e| e.raw.as_str())
    }

    /// A kept key read as a string: `None` when the entry has no such key, `Some(None)` when its value is not a string.
    #[must_use]
    pub fn string(&self, key: &str) -> Option<Option<String>> {
        let raw = self.raw(key)?;
        Some(json::parse(raw, Rules::LIST).ok().and_then(|n| n.as_str().map(str::to_owned)))
    }

    /// The key's value set to the JSON string of `value` (after its other keys when it has none).
    pub fn set_string(&mut self, key: &str, value: &str) {
        self.set_raw(key, json::string(value));
    }

    /// The key's value set to JSON text the caller checked, kept as it is.
    pub fn set_raw(&mut self, key: &str, raw: impl Into<String>) {
        let raw = raw.into();
        match self.extra.iter_mut().find(|e| e.key == key) {
            Some(e) => e.raw = raw,
            None => self.extra.push(Extra { key: key.to_owned(), raw }),
        }
    }
}

/// One cheat's entry of `"cheats"`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Cheat {
    /// Its key.
    pub key: String,
    /// Its switch.
    pub on: bool,
    /// `None` for a switch; else what the file has, kept (the cheat has no switch then).
    pub raw: Option<String>,
}

/// The list as the file has it.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct ModsList {
    /// `"mods"`, in order.
    pub mods: Vec<ListMod>,
    /// `"cheats"`, in order (a key twice kept twice).
    pub cheats: Vec<Cheat>,
    /// The file has `"cheats"`, also when it holds nothing.
    pub has_cheats: bool,
    /// The other top-level keys, in order.
    pub extra: Vec<Extra>,
    /// How many of [`ModsList::extra`] come before `"mods"` (`"cheats"` follows it): `None` when the file has no
    /// `"mods"` (written first in `mods.json`, last in a profile's file).
    pub mods_at: Option<usize>,
    /// The key of a mod's switch.
    pub switch_key: SwitchKey,
}

impl ModsList {
    /// An empty list whose mods' switches are under `switch_key`.
    #[must_use]
    pub fn empty(switch_key: SwitchKey) -> ModsList {
        ModsList { switch_key, ..ModsList::default() }
    }

    /// The list of a `mods.json`'s text, or why it is not one.
    pub fn parse(text: &[u8]) -> Result<ModsList, ListError> {
        ModsList::parse_as(text, SwitchKey::Enabled)
    }

    /// The list of a file's text whose mods' switches are under `switch_key`, or why it is not one.
    pub fn parse_as(text: &[u8], switch_key: SwitchKey) -> Result<ModsList, ListError> {
        let root = json::parse_bytes(text, Rules::LIST)?;
        // (the tree's spans are into the bytes; every value's text is UTF-8, as the scan checked)
        let raw = |n: &Node| String::from_utf8_lossy(&text[n.start..n.end]).into_owned();
        let Kind::Object(top) = &root.kind else { return Err(ListError::Shape("it is not a JSON object")) };
        let mut list = ModsList::empty(switch_key);
        let (mut had_mods, mut had_cheats) = (false, false);
        let (twice, not_bool) = match switch_key {
            SwitchKey::Enabled => {
                ("an entry of \"mods\" has \"enabled\" twice", "a mod's \"enabled\" is not true or false")
            }
            SwitchKey::On => ("an entry of \"mods\" has \"on\" twice", "a mod's \"on\" is not true or false"),
        };
        for (key, v) in top {
            match key.as_str() {
                "mods" => {
                    if had_mods {
                        return Err(ListError::Shape("\"mods\" twice"));
                    }
                    had_mods = true;
                    list.mods_at = Some(list.extra.len());
                    let Kind::Array(entries) = &v.kind else {
                        return Err(ListError::Shape("\"mods\" is not an array"));
                    };
                    for e in entries {
                        let Kind::Object(fields) = &e.kind else {
                            return Err(ListError::Shape("an entry of \"mods\" is not an object"));
                        };
                        let mut m = ListMod::new(String::new(), true);
                        let (mut ids, mut switches) = (0, 0);
                        for (k, f) in fields {
                            match k.as_str() {
                                "id" => {
                                    ids += 1;
                                    if ids > 1 {
                                        return Err(ListError::Shape("an entry of \"mods\" has \"id\" twice"));
                                    }
                                    let Kind::String(s) = &f.kind else {
                                        return Err(ListError::Shape("a mod's \"id\" is not a string"));
                                    };
                                    m.id.clone_from(s);
                                }
                                k if k == switch_key.name() => {
                                    switches += 1;
                                    if switches > 1 {
                                        return Err(ListError::Shape(twice));
                                    }
                                    let Kind::Bool(on) = f.kind else { return Err(ListError::Shape(not_bool)) };
                                    m.enabled = on;
                                }
                                _ => m.extra.push(Extra { key: k.clone(), raw: raw(f) }),
                            }
                        }
                        if ids == 0 {
                            return Err(ListError::Shape("an entry of \"mods\" has no \"id\""));
                        }
                        list.mods.push(m);
                    }
                }
                "cheats" => {
                    if had_cheats {
                        return Err(ListError::Shape("\"cheats\" twice"));
                    }
                    had_cheats = true;
                    let Kind::Object(cheats) = &v.kind else {
                        return Err(ListError::Shape("\"cheats\" is not an object"));
                    };
                    list.has_cheats = true;
                    for (k, c) in cheats {
                        // (not a switch: kept as it is written, and the cheat has none)
                        let (on, raw) = match c.kind {
                            Kind::Bool(on) => (on, None),
                            _ => (false, Some(raw(c))),
                        };
                        list.cheats.push(Cheat { key: k.clone(), on, raw });
                    }
                }
                _ => list.extra.push(Extra { key: key.clone(), raw: raw(v) }),
            }
        }
        Ok(list)
    }

    /// The first entry of `id`.
    #[must_use]
    pub fn entry(&self, id: &str) -> Option<&ListMod> {
        self.mods.iter().find(|m| m.id == id)
    }

    /// The first entry of `id`, to change.
    pub fn entry_mut(&mut self, id: &str) -> Option<&mut ListMod> {
        self.mods.iter_mut().find(|m| m.id == id)
    }

    /// A cheat's switch: the list's (the last entry of the key) when it has one, else `otherwise`.
    #[must_use]
    pub fn cheat(&self, key: &str, otherwise: bool) -> bool {
        match self.cheats.iter().rev().find(|c| c.key == key) {
            Some(c) if c.raw.is_none() => c.on,
            _ => otherwise,
        }
    }

    /// A cheat's switch set (its last entry, or a new one after the others).
    pub fn set_cheat(&mut self, key: &str, on: bool) {
        match self.cheats.iter_mut().rev().find(|c| c.key == key) {
            Some(c) => {
                c.on = on;
                c.raw = None;
            }
            None => self.cheats.push(Cheat { key: key.to_owned(), on, raw: None }),
        }
    }

    /// The list as the file's text: a line a mod, what was not known after what is.
    #[must_use]
    pub fn write(&self) -> String {
        self.write_with(true)
    }

    /// The list as the trust file's text (`mods-trust.json`): the same, without an entry's `"enabled"` or the
    /// `"cheats"`.
    #[must_use]
    pub fn write_trust(&self) -> String {
        self.write_with(false)
    }

    fn write_with(&self, switches: bool) -> String {
        // (each top-level member's text, in the file's order: the other keys around "mods" where the file had them)
        let mut mods = String::with_capacity(512);
        mods.push_str(if self.mods.is_empty() { "\"mods\": [" } else { "\"mods\": [\n" });
        for (i, m) in self.mods.iter().enumerate() {
            mods.push_str("    { \"id\": ");
            json::push_string(&mut mods, &m.id);
            if switches {
                mods.push_str(", \"");
                mods.push_str(self.switch_key.name());
                mods.push_str(if m.enabled { "\": true" } else { "\": false" });
            }
            for e in &m.extra {
                mods.push_str(", ");
                put_extra(&mut mods, e);
            }
            mods.push_str(if i + 1 < self.mods.len() { " },\n" } else { " }\n" });
        }
        mods.push_str(if self.mods.is_empty() { "]" } else { "  ]" });
        let mut members = vec![mods];
        if switches && (!self.cheats.is_empty() || self.has_cheats) {
            let mut t = String::from(if self.cheats.is_empty() { "\"cheats\": {" } else { "\"cheats\": {\n" });
            for (i, c) in self.cheats.iter().enumerate() {
                t.push_str("    ");
                json::push_string(&mut t, &c.key);
                t.push_str(": ");
                t.push_str(c.raw.as_deref().unwrap_or(if c.on { "true" } else { "false" }));
                t.push_str(if i + 1 < self.cheats.len() { ",\n" } else { "\n" });
            }
            t.push_str(if self.cheats.is_empty() { "}" } else { "  }" });
            members.push(t);
        }
        let extra = |e: &Extra| {
            let mut t = String::new();
            put_extra(&mut t, e);
            t
        };
        let at = match self.mods_at {
            Some(at) => at.min(self.extra.len()),
            None if self.switch_key == SwitchKey::On => self.extra.len(),
            None => 0,
        };
        let all: Vec<String> =
            self.extra[..at].iter().map(extra).chain(members).chain(self.extra[at..].iter().map(extra)).collect();
        format!("{{\n  {}\n}}\n", all.join(",\n  "))
    }
}

fn put_extra(t: &mut String, e: &Extra) {
    json::push_string(t, &e.key);
    t.push_str(": ");
    t.push_str(&e.raw);
}

/// Whether `s` is text a JSON string can hold as it is (no NUL).
#[must_use]
pub fn utf8_ok(s: &str) -> bool {
    !s.contains('\0')
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn what_is_not_known_is_kept_byte_for_byte() {
        let text = "\u{feff}{\"mods\":[{\"id\":\"a/b\",\"version\":  \"1.0.0\",\"enabled\":false},{\"id\":\"gone/x\"}],\
                    \"cheats\":{\"inf\":true,\"odd\":[1, 2],\"inf\":false},\"later\":{ \"x\" : 1 }}";
        let mut l = ModsList::parse(text.as_bytes()).unwrap();
        assert_eq!(l.mods[0].raw("version"), Some("\"1.0.0\""));
        assert!(!l.mods[0].enabled && l.mods[1].enabled);
        assert!(!l.cheat("inf", true), "the later key counts");
        assert!(l.cheat("odd", true), "a value that is no switch is none");
        l.set_cheat("new", true);
        let out = l.write();
        assert_eq!(
            out,
            "{\n  \"mods\": [\n    { \"id\": \"a/b\", \"enabled\": false, \"version\": \"1.0.0\" },\n    { \"id\": \
             \"gone/x\", \"enabled\": true }\n  ],\n  \"cheats\": {\n    \"inf\": true,\n    \"odd\": [1, 2],\n    \
             \"inf\": false,\n    \"new\": true\n  },\n  \"later\": { \"x\" : 1 }\n}\n"
        );
        assert_eq!(ModsList::parse(out.as_bytes()).unwrap().write(), out, "written again: the same");
    }

    #[test]
    fn a_profiles_list_is_on_and_keeps_its_keys_in_place() {
        let text = "{\"v\": 1, \"name\": \"Ana\", \"mods\": [{\"id\": \"a/b\", \"on\": false, \"granted\": []}], \"game\": \"/g.nup\"}";
        let mut l = ModsList::parse_as(text.as_bytes(), SwitchKey::On).unwrap();
        assert!(!l.mods[0].enabled);
        assert_eq!(l.mods_at, Some(2));
        l.mods.push(ListMod::new("c/d", true));
        let out = l.write();
        assert_eq!(
            out,
            "{\n  \"v\": 1,\n  \"name\": \"Ana\",\n  \"mods\": [\n    { \"id\": \"a/b\", \"on\": false, \"granted\": [] },\n    \
             { \"id\": \"c/d\", \"on\": true }\n  ],\n  \"game\": \"/g.nup\"\n}\n"
        );
        assert_eq!(ModsList::parse_as(out.as_bytes(), SwitchKey::On).unwrap().write(), out, "written again: the same");
        // (no "mods" yet: after the profile's keys; "enabled" is no switch of a profile's)
        let mut l = ModsList::parse_as(b"{\"v\": 1, \"name\": \"A\"}", SwitchKey::On).unwrap();
        l.mods.push(ListMod::new("a/b", false));
        assert_eq!(
            l.write(),
            "{\n  \"v\": 1,\n  \"name\": \"A\",\n  \"mods\": [\n    { \"id\": \"a/b\", \"on\": false }\n  ]\n}\n"
        );
        let l = ModsList::parse_as(b"{\"mods\": [{\"id\": \"a\", \"enabled\": false}]}", SwitchKey::On).unwrap();
        assert!(l.mods[0].enabled && l.mods[0].raw("enabled") == Some("false"));
        assert_eq!(
            ModsList::parse_as(b"{\"mods\": [{\"id\": \"a\", \"on\": 1}]}", SwitchKey::On),
            Err(ListError::Shape("a mod's \"on\" is not true or false"))
        );
        assert_eq!(SwitchKey::of_path(std::path::Path::new("/p/profile.json")), SwitchKey::On);
        assert_eq!(SwitchKey::of_path(std::path::Path::new("/u/mods.json")), SwitchKey::Enabled);
        // (mods.json: "mods" where the file has it, too)
        let l = ModsList::parse(b"{\"keep\": 1, \"mods\": []}").unwrap();
        assert_eq!(l.write(), "{\n  \"keep\": 1,\n  \"mods\": []\n}\n");
    }

    #[test]
    fn not_a_list() {
        for (t, why) in [
            ("[]", "it is not a JSON object"),
            ("{\"mods\":{}}", "\"mods\" is not an array"),
            ("{\"mods\":[1]}", "an entry of \"mods\" is not an object"),
            ("{\"mods\":[{}]}", "an entry of \"mods\" has no \"id\""),
            ("{\"mods\":[{\"id\":\"a\",\"id\":\"b\"}]}", "an entry of \"mods\" has \"id\" twice"),
            ("{\"mods\":[{\"id\":\"a\",\"enabled\":1}]}", "a mod's \"enabled\" is not true or false"),
            ("{\"mods\":[],\"mods\":[]}", "\"mods\" twice"),
            ("{\"cheats\":[]}", "\"cheats\" is not an object"),
        ] {
            assert_eq!(ModsList::parse(t.as_bytes()), Err(ListError::Shape(why)), "{t}");
        }
        assert_eq!(ModsList::parse(b"{\"mods\":[}").unwrap_err().code(), 1);
    }

    #[test]
    fn empty_lists_and_the_trust_form() {
        let l = ModsList::parse(b"{}").unwrap();
        assert_eq!(l.write(), "{\n  \"mods\": []\n}\n");
        let mut t = ModsList::default();
        t.mods.push(ListMod::new("a/b", true));
        t.mods[0].set_string("accepted", "sha256:00");
        assert_eq!(t.write_trust(), "{\n  \"mods\": [\n    { \"id\": \"a/b\", \"accepted\": \"sha256:00\" }\n  ]\n}\n");
        assert_eq!(t.mods[0].string("accepted"), Some(Some("sha256:00".into())));
        assert_eq!(t.mods[0].string("nope"), None);
    }
}
